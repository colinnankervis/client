/* Byte image of one login, then one HELLO or a bare close.
 * No view parser. No daemon.
 */

#include "session.h"

#include "view/view.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

static int failures;

static void check(int cond, const char *what)
{
	if (!cond) {
		fprintf(stderr, "fail: %s\n", what);
		failures++;
	}
}

struct peer {
	int listen_fd;
	int respond;
	int dirty_key;
	int foreign;
	uint64_t account_id;
	uint16_t kind;
	uint64_t expires_unix;
	uint64_t game_id;
	char name[PROTO_USERNAME_MAX + 1u];
	uint16_t name_len;
	uint32_t name_tail;
	char expect_name[PROTO_USERNAME_MAX + 1u];
	uint8_t msg[64];
	size_t n;
	int extra;
};

static int write_all(int fd, const void *buf, size_t n)
{
	const uint8_t *p = buf;

	while (n > 0) {
		ssize_t put = send(fd, p, n, MSG_NOSIGNAL);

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

static void *peer_main(void *arg)
{
	struct peer *peer = arg;
	struct proto_frame frame;
	struct proto_view_hello hello;
	uint8_t reply[sizeof frame + sizeof hello];
	uint8_t extra_byte;
	int fd;
	int flags;

	fd = accept(peer->listen_fd, NULL, NULL);
	if (fd < 0)
		return NULL;
	peer->n = 0;
	while (peer->n < sizeof(struct proto_frame) + sizeof(struct proto_login_key)) {
		ssize_t got = recv(fd, peer->msg + peer->n,
				   sizeof peer->msg - peer->n, 0);

		if (got <= 0)
			break;
		peer->n += (size_t)got;
	}
	flags = fcntl(fd, F_GETFL);
	if (flags >= 0 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0) {
		ssize_t got = recv(fd, &extra_byte, 1, 0);

		if (got > 0)
			peer->extra = 1;
		fcntl(fd, F_SETFL, flags);
	}
	if (!peer->respond) {
		close(fd);
		return NULL;
	}
	memset(&frame, 0, sizeof frame);
	memset(&hello, 0, sizeof hello);
	frame.magic = peer->foreign ? PROTO_FOURCC('C', 'T', 'L', '1') : PROTO_VIEW_MAGIC;
	frame.version = (uint16_t)PROTO_LAYOUT_VERSION;
	frame.type = PROTO_VIEW_HELLO;
	frame.nbytes = peer->foreign ? 32u : (uint32_t)sizeof hello;
	if (peer->dirty_key)
		hello.token.bytes[0] = 1;
	hello.token.account_id = peer->account_id;
	hello.token.kind = peer->kind;
	hello.token.expires_unix = peer->expires_unix;
	hello.game_id = peer->game_id;
	hello.name_tail = peer->name_tail;
	if (peer->name_len > 0 && peer->name_len <= PROTO_USERNAME_MAX) {
		hello.name_len = peer->name_len;
		memcpy(hello.name, peer->name, peer->name_len);
	}
	memcpy(reply, &frame, sizeof frame);
	memcpy(reply + sizeof frame, &hello, sizeof hello);
	if (write_all(fd, reply, sizeof reply) != 0) {
		close(fd);
		return NULL;
	}
	close(fd);
	return NULL;
}

static int listen_local(uint16_t *port)
{
	struct sockaddr_in addr;
	socklen_t len = sizeof addr;
	int fd;
	int on = 1;

	fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return -1;
	if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on) != 0) {
		close(fd);
		return -1;
	}
	memset(&addr, 0, sizeof addr);
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	addr.sin_port = 0;
	if (bind(fd, (struct sockaddr *)&addr, sizeof addr) != 0 ||
	    listen(fd, 1) != 0 ||
	    getsockname(fd, (struct sockaddr *)&addr, &len) != 0) {
		close(fd);
		return -1;
	}
	*port = ntohs(addr.sin_port);
	return fd;
}

static void check_login_bytes(const struct peer *peer, const uint8_t *key)
{
	struct proto_frame frame;
	struct proto_login_key body;

	check(peer->n == sizeof frame + sizeof body, "login length is the frame plus 32");
	check(peer->extra == 0, "nothing follows the key");
	if (peer->n < sizeof frame + sizeof body)
		return;
	memcpy(&frame, peer->msg, sizeof frame);
	memcpy(&body, peer->msg + sizeof frame, sizeof body);
	check(peer->msg[0] == 'L' && peer->msg[1] == 'G' && peer->msg[2] == 'N' &&
		      peer->msg[3] == '1',
	      "magic bytes are LGN1");
	check(frame.magic == PROTO_LOGIN_MAGIC, "magic constant");
	check(frame.version == PROTO_LAYOUT_VERSION, "layout version");
	check(frame.type == 1, "type 1");
	check(frame.type == PROTO_LOGIN_KEY, "login key type");
	check(frame.nbytes == 32, "nbytes 32");
	check(frame.reserved == 0, "reserved 0");
	check(memcmp(body.key, key, PROTO_TOKEN_BYTES) == 0, "payload is the raw key");
	check(memcmp(peer->msg, "VEW1", 4) != 0, "first message is not VEW1");
	check(memcmp(peer->msg, "CTL1", 4) != 0, "first message is not CTL1");
}

static int accounts_absent(const char *home)
{
	char path[512];
	struct stat st;

	snprintf(path, sizeof path, "%s/accounts", home);
	return stat(path, &st) != 0 && errno == ENOENT;
}

static void remove_account(const char *home, uint64_t account_id)
{
	char path[512];

	snprintf(path, sizeof path, "%s/accounts/%llu/session", home,
		 (unsigned long long)account_id);
	unlink(path);
	snprintf(path, sizeof path, "%s/accounts/%llu", home,
		 (unsigned long long)account_id);
	rmdir(path);
	snprintf(path, sizeof path, "%s/accounts", home);
	rmdir(path);
	rmdir(home);
}

static void check_mode(const char *path, mode_t kind, mode_t mode, const char *what)
{
	struct stat st;

	if (lstat(path, &st) != 0 || (st.st_mode & S_IFMT) != kind) {
		check(0, what);
		return;
	}
	check((st.st_mode & 0777) == mode, what);
	if (kind == S_IFREG)
		check(st.st_size == (off_t)PROTO_TOKEN_BYTES, "session is 32 bytes");
}

static void check_stored(const char *home, uint64_t account_id, const uint8_t *key)
{
	char path[512];
	uint8_t got[PROTO_TOKEN_BYTES];
	int fd;
	ssize_t n;

	snprintf(path, sizeof path, "%s/accounts", home);
	check_mode(path, S_IFDIR, 0700, "accounts directory mode 0700");
	snprintf(path, sizeof path, "%s/accounts/%llu", home,
		 (unsigned long long)account_id);
	check_mode(path, S_IFDIR, 0700, "account directory mode 0700");
	snprintf(path, sizeof path, "%s/accounts/%llu/session", home,
		 (unsigned long long)account_id);
	check_mode(path, S_IFREG, 0600, "session file mode 0600");
	fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	check(fd >= 0, "open session");
	if (fd < 0)
		return;
	n = read(fd, got, sizeof got);
	close(fd);
	check(n == (ssize_t)sizeof got && memcmp(got, key, sizeof got) == 0,
	      "stored key matches");
}

static void exchange(const struct peer *plan, const uint8_t *key, int want,
		     uint64_t want_account)
{
	struct peer peer = *plan;
	struct client_session session;
	pthread_t thread;
	char home[] = "/tmp/client-session.XXXXXX";
	uint16_t port = 0;
	int status;

	if (mkdtemp(home) == NULL) {
		check(0, "mkdtemp");
		return;
	}
	peer.listen_fd = listen_local(&port);
	check(peer.listen_fd >= 0 && port != 0, "listen");
	if (peer.listen_fd < 0) {
		rmdir(home);
		return;
	}
	if (pthread_create(&thread, NULL, peer_main, &peer) != 0) {
		check(0, "thread");
		close(peer.listen_fd);
		rmdir(home);
		return;
	}
	status = client_session_open(&session, "127.0.0.1", port, key, home);
	pthread_join(thread, NULL);
	close(peer.listen_fd);
	check(status == want, want == CLIENT_SESSION_OK ? "accepted" : "not accepted");
	check_login_bytes(&peer, key);
	if (want == CLIENT_SESSION_OK) {
		check(session.account_id == want_account, "account id from HELLO");
		check(session.kind == peer.kind, "kind from HELLO");
		check(session.expires_unix == peer.expires_unix, "expiry from HELLO");
		check(session.game_id == peer.game_id, "game id from HELLO");
		check(strcmp(session.display_name, peer.expect_name) == 0,
		      "display name from HELLO");
		check(session.fd >= 0, "socket stays open");
		check_stored(home, want_account, key);
		client_session_close(&session);
		check(session.fd < 0, "close drops the socket");
	} else {
		check(session.fd < 0, "no socket kept");
		check(session.account_id == 0, "no account id on failure");
		check(accounts_absent(home), "no account directory before acceptance");
	}
	remove_account(home, want_account);
}

static void test_success(uint16_t kind)
{
	uint8_t key[PROTO_TOKEN_BYTES];
	struct peer plan;
	size_t i;

	for (i = 0; i < sizeof key; i++)
		key[i] = (uint8_t)(0xA0 + i);
	memset(&plan, 0, sizeof plan);
	plan.respond = 1;
	plan.account_id = 42;
	plan.kind = kind;
	plan.expires_unix = 1700000000;
	plan.game_id = 7;
	exchange(&plan, key, CLIENT_SESSION_OK, 42);
}

static void test_refused(void)
{
	uint8_t key[PROTO_TOKEN_BYTES];
	struct peer plan;

	memset(key, 0x5a, sizeof key);
	memset(&plan, 0, sizeof plan);
	exchange(&plan, key, CLIENT_SESSION_REFUSED, 0);
}

static void test_bad_hello(int dirty_key, uint16_t kind, uint64_t account,
			   uint64_t game)
{
	uint8_t key[PROTO_TOKEN_BYTES];
	struct peer plan;

	memset(key, 0x3c, sizeof key);
	memset(&plan, 0, sizeof plan);
	plan.respond = 1;
	plan.dirty_key = dirty_key;
	plan.account_id = account;
	plan.kind = kind;
	plan.expires_unix = 99;
	plan.game_id = game;
	exchange(&plan, key, CLIENT_SESSION_FAILED, account);
}

static void test_bad_args(void)
{
	struct client_session session;
	struct stat st;
	uint8_t key[PROTO_TOKEN_BYTES];

	memset(key, 1, sizeof key);
	memset(&session, 0, sizeof session);
	session.fd = -1;
	check(client_session_open(NULL, "127.0.0.1", 1, key, "/tmp") ==
		      CLIENT_SESSION_FAILED,
	      "null session");
	check(client_session_open(&session, "127.0.0.1", 0, key, "/tmp") ==
		      CLIENT_SESSION_FAILED,
	      "port 0");
	check(session.fd < 0, "port 0 leaves no socket");
	check(client_session_open(&session, "", 9, key, "/tmp") ==
		      CLIENT_SESSION_FAILED,
	      "empty host");
	check(client_session_open(&session, "127.0.0.1", 9, key, "relative") ==
		      CLIENT_SESSION_FAILED,
	      "relative home");
	check(stat("relative", &st) != 0, "relative home is not created");
}

int main(void)
{
	test_success(PROTO_ACCOUNT_GAME_MASTER);
	test_success(PROTO_ACCOUNT_PLAYER);
	test_refused();
	test_bad_hello(1, PROTO_ACCOUNT_PLAYER, 42, 7);
	test_bad_hello(0, PROTO_ACCOUNT_DBA, 42, 7);
	test_bad_hello(0, PROTO_ACCOUNT_PLAYER, 0, 7);
	test_bad_hello(0, PROTO_ACCOUNT_PLAYER, 42, 0);
	test_bad_hello(0, PROTO_ACCOUNT_AGENT, 42, 7);
	test_bad_hello(0, PROTO_ACCOUNT_FAMILY, 42, 7);
	{
		uint8_t key[PROTO_TOKEN_BYTES];
		struct peer plan;

		memset(key, 0x21, sizeof key);
		memset(&plan, 0, sizeof plan);
		plan.respond = 1;
		plan.account_id = 42;
		plan.kind = PROTO_ACCOUNT_PLAYER;
		plan.expires_unix = 1700000000;
		plan.game_id = 7;
		plan.name_len = 5;
		memcpy(plan.name, "Red_1", 5);
		memcpy(plan.expect_name, "Red_1", 5);
		exchange(&plan, key, CLIENT_SESSION_OK, 42);
		plan.name_len = 4;
		memcpy(plan.name, "1bad", 4);
		memset(plan.expect_name, 0, sizeof plan.expect_name);
		exchange(&plan, key, CLIENT_SESSION_OK, 42);
		plan.name_len = 0;
		plan.name_tail = 1;
		exchange(&plan, key, CLIENT_SESSION_FAILED, 42);
	}
	{
		uint8_t key[PROTO_TOKEN_BYTES];
		struct peer plan;

		memset(key, 0x11, sizeof key);
		memset(&plan, 0, sizeof plan);
		plan.respond = 1;
		plan.foreign = 1;
		plan.account_id = 42;
		plan.kind = PROTO_ACCOUNT_PLAYER;
		plan.game_id = 7;
		exchange(&plan, key, CLIENT_SESSION_FAILED, 42);
	}
	test_bad_args();
	if (failures != 0) {
		fprintf(stderr, "%d check%s failed\n", failures,
			failures == 1 ? "" : "s");
		return 1;
	}
	return 0;
}
