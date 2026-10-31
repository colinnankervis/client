/* Presents one login frame and reads one view HELLO.
 *
 * Sizes come from the protocol headers. The four-character magic is
 * PROTO_LOGIN_MAGIC. A closed socket before that HELLO is a refusal.
 * There is no error body to read.
 */

#include "session.h"

#include "view/view.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netdb.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

_Static_assert(sizeof(struct proto_frame) == 16, "proto_frame");
_Static_assert(sizeof(struct proto_login_key) == 32, "login key");
_Static_assert(sizeof(struct proto_view_hello) == 104, "view hello");
_Static_assert(offsetof(struct proto_token, bytes) == 0, "token key");
_Static_assert(offsetof(struct proto_token, account_id) == 32, "token account");
_Static_assert(offsetof(struct proto_token, kind) == 40, "token kind");
_Static_assert(offsetof(struct proto_token, expires_unix) == 48, "token expiry");
_Static_assert(offsetof(struct proto_view_hello, game_id) == 56, "hello game");
_Static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "wire is little-endian");

static void session_clear(struct client_session *session)
{
	memset(session, 0, sizeof *session);
	session->fd = -1;
}

static int write_fd(int fd, const void *buf, size_t n)
{
	const uint8_t *p = buf;

	while (n > 0) {
		ssize_t put = write(fd, p, n);

		if (put < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (put == 0)
			return -1;
		p += (size_t)put;
		n -= (size_t)put;
	}
	return 0;
}

/* 0 written, 1 peer closed, -1 other error. */
static int write_socket(int fd, const void *buf, size_t n)
{
	const uint8_t *p = buf;

	while (n > 0) {
		ssize_t put = send(fd, p, n, MSG_NOSIGNAL);

		if (put < 0) {
			if (errno == EINTR)
				continue;
			if (errno == EPIPE || errno == ECONNRESET)
				return 1;
			return -1;
		}
		if (put == 0)
			return -1;
		p += (size_t)put;
		n -= (size_t)put;
	}
	return 0;
}

/* 0 complete, 1 closed before the buffer was full, -1 other error. */
static int read_full(int fd, void *buf, size_t n)
{
	uint8_t *p = buf;

	while (n > 0) {
		ssize_t got = recv(fd, p, n, 0);

		if (got < 0) {
			if (errno == EINTR)
				continue;
			if (errno == ECONNRESET)
				return 1;
			return -1;
		}
		if (got == 0)
			return 1;
		p += (size_t)got;
		n -= (size_t)got;
	}
	return 0;
}

static int send_key(int fd, const uint8_t key[PROTO_TOKEN_BYTES])
{
	struct proto_frame frame;
	uint8_t msg[sizeof frame + sizeof(struct proto_login_key)];

	memset(&frame, 0, sizeof frame);
	frame.magic = PROTO_LOGIN_MAGIC;
	frame.version = (uint16_t)PROTO_LAYOUT_VERSION;
	frame.type = PROTO_LOGIN_KEY;
	frame.nbytes = (uint32_t)sizeof(struct proto_login_key);
	frame.reserved = 0;
	memcpy(msg, &frame, sizeof frame);
	memcpy(msg + sizeof frame, key, PROTO_TOKEN_BYTES);
	return write_socket(fd, msg, sizeof msg);
}

static int key_is_zero(const uint8_t key[PROTO_TOKEN_BYTES])
{
	size_t i;

	for (i = 0; i < PROTO_TOKEN_BYTES; i++) {
		if (key[i] != 0)
			return 0;
	}
	return 1;
}

static int kind_from_membership(uint16_t kind)
{
	return kind == PROTO_ACCOUNT_GAME_MASTER || kind == PROTO_ACCOUNT_PLAYER;
}

/* 1 copy the name. 0 leave it empty and still accept. -1 refuse. */
static int hello_name(const struct proto_view_hello *hello, char *dst, size_t dst_n)
{
	uint16_t i;

	if (dst_n == 0)
		return -1;
	dst[0] = '\0';
	if (hello->name_reserved != 0 || hello->name_tail != 0 ||
	    hello->name_len > PROTO_USERNAME_MAX)
		return -1;
	for (i = hello->name_len; i < PROTO_USERNAME_MAX; i++) {
		if (hello->name[i] != 0)
			return -1;
	}
	if (hello->name_len == 0)
		return 0;
	if (!((hello->name[0] >= 'A' && hello->name[0] <= 'Z') ||
	      (hello->name[0] >= 'a' && hello->name[0] <= 'z')))
		return 0;
	for (i = 1; i < hello->name_len; i++) {
		uint8_t c = hello->name[i];

		if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
		    (c >= '0' && c <= '9') || c == '_')
			continue;
		return 0;
	}
	if ((size_t)hello->name_len >= dst_n)
		return -1;
	memcpy(dst, hello->name, hello->name_len);
	dst[hello->name_len] = '\0';
	return 1;
}

/* 0 accepted, 1 peer closed with no HELLO, -1 a body we will not use. */
static int read_hello(int fd, struct client_session *session)
{
	struct proto_frame frame;
	struct proto_view_hello hello;
	int rc;

	memset(&frame, 0, sizeof frame);
	rc = read_full(fd, &frame, sizeof frame);
	if (rc != 0)
		return rc;
	if (frame.magic != PROTO_VIEW_MAGIC ||
	    frame.version != (uint16_t)PROTO_LAYOUT_VERSION ||
	    frame.type != PROTO_VIEW_HELLO ||
	    frame.nbytes != sizeof hello || frame.reserved != 0)
		return -1;
	rc = read_full(fd, &hello, sizeof hello);
	if (rc != 0)
		return rc < 0 ? rc : -1;
	if (!key_is_zero(hello.token.bytes) || hello.token.account_id == 0 ||
	    !kind_from_membership(hello.token.kind) ||
	    hello.token.reserved0 != 0 || hello.token.reserved1 != 0 ||
	    hello.game_id == 0)
		return -1;
	if (hello_name(&hello, session->display_name, sizeof session->display_name) < 0)
		return -1;
	session->account_id = hello.token.account_id;
	session->kind = hello.token.kind;
	session->expires_unix = hello.token.expires_unix;
	session->game_id = hello.game_id;
	return 0;
}

static int dial(const char *host, uint16_t port)
{
	char service[8];
	struct addrinfo hints;
	struct addrinfo *list = NULL;
	struct addrinfo *ai;
	int fd = -1;

	snprintf(service, sizeof service, "%u", (unsigned)port);
	memset(&hints, 0, sizeof hints);
	hints.ai_family = AF_UNSPEC;
	hints.ai_socktype = SOCK_STREAM;
	if (getaddrinfo(host, service, &hints, &list) != 0)
		return -1;
	for (ai = list; ai != NULL; ai = ai->ai_next) {
		fd = socket(ai->ai_family, ai->ai_socktype | SOCK_CLOEXEC,
			    ai->ai_protocol);
		if (fd < 0)
			continue;
		if (connect(fd, ai->ai_addr, ai->ai_addrlen) == 0)
			break;
		close(fd);
		fd = -1;
	}
	freeaddrinfo(list);
	return fd;
}

static int mkdir_dir(const char *path)
{
	struct stat st;

	if (mkdir(path, 0700) == 0) {
		if (chmod(path, 0700) != 0)
			return -1;
		return 0;
	}
	if (errno != EEXIST)
		return -1;
	if (lstat(path, &st) != 0)
		return -1;
	if (!S_ISDIR(st.st_mode))
		return -1;
	return 0;
}

static int join_path(char *dst, size_t dst_sz, const char *dir, const char *name)
{
	int n = snprintf(dst, dst_sz, "%s/%s", dir, name);

	if (n < 0 || (size_t)n >= dst_sz)
		return -1;
	return 0;
}

static int store_key(const char *game_home, uint64_t account_id,
		     const uint8_t key[PROTO_TOKEN_BYTES])
{
	char id[32];
	char accounts[PATH_MAX];
	char dir[PATH_MAX];
	char final_path[PATH_MAX];
	char tmp[PATH_MAX];
	int fd = -1;
	int dirfd = -1;
	int n;

	n = snprintf(id, sizeof id, "%llu", (unsigned long long)account_id);
	if (n <= 0 || (size_t)n >= sizeof id || strchr(id, '/') != NULL)
		return -1;
	if (strcmp(id, ".") == 0 || strcmp(id, "..") == 0)
		return -1;
	if (join_path(accounts, sizeof accounts, game_home, "accounts") != 0)
		return -1;
	if (join_path(dir, sizeof dir, accounts, id) != 0)
		return -1;
	if (join_path(final_path, sizeof final_path, dir, "session") != 0)
		return -1;
	if (snprintf(tmp, sizeof tmp, "%s/session.XXXXXX", dir) >= (int)sizeof tmp)
		return -1;
	if (mkdir_dir(game_home) != 0 || mkdir_dir(accounts) != 0 ||
	    mkdir_dir(dir) != 0)
		return -1;
	fd = mkstemp(tmp);
	if (fd < 0)
		return -1;
	if (fcntl(fd, F_SETFD, FD_CLOEXEC) != 0 || fchmod(fd, 0600) != 0 ||
	    write_fd(fd, key, PROTO_TOKEN_BYTES) != 0 || fsync(fd) != 0) {
		close(fd);
		unlink(tmp);
		return -1;
	}
	if (close(fd) != 0) {
		unlink(tmp);
		return -1;
	}
	if (rename(tmp, final_path) != 0) {
		unlink(tmp);
		return -1;
	}
	dirfd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (dirfd < 0)
		return -1;
	if (fsync(dirfd) != 0) {
		close(dirfd);
		return -1;
	}
	if (close(dirfd) != 0)
		return -1;
	return 0;
}

int client_session_open(struct client_session *session, const char *host,
			 uint16_t port, const uint8_t key[PROTO_TOKEN_BYTES],
			 const char *game_home)
{
	int fd;
	int rc;

	if (session == NULL)
		return CLIENT_SESSION_FAILED;
	session_clear(session);
	if (host == NULL || host[0] == '\0' || port == 0 || key == NULL ||
	    game_home == NULL || game_home[0] != '/')
		return CLIENT_SESSION_FAILED;
	fd = dial(host, port);
	if (fd < 0)
		return CLIENT_SESSION_FAILED;
	rc = send_key(fd, key);
	if (rc != 0) {
		close(fd);
		return rc < 0 ? CLIENT_SESSION_FAILED : CLIENT_SESSION_REFUSED;
	}
	rc = read_hello(fd, session);
	if (rc != 0) {
		close(fd);
		session_clear(session);
		return rc < 0 ? CLIENT_SESSION_FAILED : CLIENT_SESSION_REFUSED;
	}
	if (store_key(game_home, session->account_id, key) != 0) {
		close(fd);
		session_clear(session);
		return CLIENT_SESSION_FAILED;
	}
	session->fd = fd;
	return CLIENT_SESSION_OK;
}

void client_session_close(struct client_session *session)
{
	if (session == NULL)
		return;
	if (session->fd >= 0)
		close(session->fd);
	session->fd = -1;
}
