/* Lab login.
 *
 * The website checks the password and returns the game list and the
 * key. A missing origin, username, or password is one line from the
 * terminal. The password is shown as asterisks. Without --game the
 * person picks a line from POST /games.php. The join response is
 * three text lines, not a proto_frame. The game port is still the
 * session library: LGN1, then the daemon's view HELLO. A game name
 * is not placed on that frame. After the account line this process
 * reads the first snapshot and its action list. The snapshot's
 * ruleset id selects the drawing and the keys. Id 5 is ruleset5:
 * the 10 by 10 grid, terrain glyphs, a pane of the movement
 * affordances, and w a s d h g. An id with no linked presentation
 * fails the view. Later snapshots arrive when the map
 * generation changes and keep that same id. A snapshot is applied
 * only when its generation is newer. On a terminal, one thread draws
 * the view, one reads the keys, and one owns the socket. q prints
 * "end program" and exits. A heartbeat goes out on its own; a move
 * does not refresh the server expiry.
 */

#include "session/session.h"
#include "game/ruleset5.h"
#include "login/login.h"
#include "view/view.h"
#include "queue/queue.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <ncurses.h>
#include <netdb.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

_Static_assert(PROTO_TOKEN_BYTES == 32, "raw key is 32 bytes");
_Static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "wire is little-endian");

static const char usage_text[] =
	"usage: game\n"
	"   or: game --web ORIGIN\n"
	"   or: game --web ORIGIN --username NAME\n"
	"   or: game --web ORIGIN --username NAME --password PASS\n"
	"   or: game --web ORIGIN --username NAME --game NAME\n"
	"   or: game --web ORIGIN --username NAME --password PASS --game NAME\n";

static void write_usage(FILE *fp)
{
	fputs(usage_text, fp);
}

static void keep_stdio(void)
{
	int i;

	for (i = 0; i <= 2; i++) {
		int fd;

		if (fcntl(i, F_GETFD) >= 0)
			continue;
		fd = open("/dev/null", O_RDWR);
		if (fd < 0)
			continue;
		if (fd == i)
			continue;
		if (dup2(fd, i) < 0) {
			close(fd);
			continue;
		}
		close(fd);
	}
}

static int parse_port(const char *text, uint16_t *port)
{
	char *end = NULL;
	unsigned long n;

	if (text == NULL || text[0] < '0' || text[0] > '9')
		return -1;
	errno = 0;
	n = strtoul(text, &end, 10);
	if (errno != 0 || end == text || *end != '\0' || n > 65535ul)
		return -1;
	*port = (uint16_t)n;
	return 0;
}

static int resolve_home(char *dst, size_t dst_sz)
{
	const char *game_home = getenv("GAME_HOME");
	const char *home = getenv("HOME");
	int n;

	if (home == NULL || home[0] == '\0') {
		fprintf(stderr, "game: HOME is required\n");
		return -1;
	}
	if (game_home != NULL) {
		if (game_home[0] != '/') {
			fprintf(stderr, "game: GAME_HOME is not absolute\n");
			return -1;
		}
		n = snprintf(dst, dst_sz, "%s", game_home);
		if (n < 0 || (size_t)n >= dst_sz) {
			fprintf(stderr, "game: GAME_HOME is too long\n");
			return -1;
		}
		return 0;
	}
	n = snprintf(dst, dst_sz, "%s/.game.d", home);
	if (n < 0 || (size_t)n >= dst_sz || dst[0] != '/') {
		fprintf(stderr, "game: home is not absolute\n");
		return -1;
	}
	return 0;
}

/* Website key line: lowercase hex only. A-F is a bad join response. */
static int hex_lower(int c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	return -1;
}

static int host_char(unsigned char c)
{
	return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
	       (c >= '0' && c <= '9') || c == '.' || c == '-';
}

struct web_origin {
	char host[256];
	char host_header[300];
	uint16_t port;
};

static int set_host_header(struct web_origin *origin, int bracket)
{
	int n;

	if (origin->port == 80 && bracket)
		n = snprintf(origin->host_header, sizeof origin->host_header,
			     "[%s]", origin->host);
	else if (origin->port == 80)
		n = snprintf(origin->host_header, sizeof origin->host_header,
			     "%s", origin->host);
	else if (bracket)
		n = snprintf(origin->host_header, sizeof origin->host_header,
			     "[%s]:%u", origin->host, (unsigned)origin->port);
	else
		n = snprintf(origin->host_header, sizeof origin->host_header,
			     "%s:%u", origin->host, (unsigned)origin->port);
	if (n < 0 || (size_t)n >= sizeof origin->host_header)
		return -1;
	return 0;
}

/* http://host[:port] or http://[ipv6][:port]. No path, query, or user. */
static int parse_origin(const char *text, struct web_origin *origin)
{
	const char *p;
	const char *host_b;
	const char *host_e;
	int bracket = 0;
	uint16_t port = 80;
	size_t host_n;

	memset(origin, 0, sizeof *origin);
	if (strncmp(text, "http://", 7) != 0)
		return -1;
	p = text + 7;
	if (*p == '[') {
		const char *q;
		int colon = 0;

		bracket = 1;
		host_b = p + 1;
		host_e = strchr(host_b, ']');
		if (host_e == NULL || host_e == host_b)
			return -1;
		for (q = host_b; q < host_e; q++) {
			unsigned char c = (unsigned char)*q;

			if (c == ':')
				colon = 1;
			else if (!((c >= '0' && c <= '9') ||
				   (c >= 'a' && c <= 'f') ||
				   (c >= 'A' && c <= 'F') || c == '.'))
				return -1;
		}
		if (!colon)
			return -1;
		p = host_e + 1;
	} else {
		host_b = p;
		while (*p != '\0' && *p != ':' && *p != '/' && *p != '?' &&
		       *p != '#') {
			if (!host_char((unsigned char)*p))
				return -1;
			p++;
		}
		host_e = p;
		if (host_e == host_b)
			return -1;
	}
	if (*p == ':') {
		if (parse_port(p + 1, &port) != 0 || port == 0)
			return -1;
	} else if (*p != '\0') {
		return -1;
	}
	host_n = (size_t)(host_e - host_b);
	if (host_n >= sizeof origin->host)
		return -1;
	memcpy(origin->host, host_b, host_n);
	origin->host[host_n] = '\0';
	origin->port = port;
	return set_host_header(origin, bracket);
}

static int valid_username(const char *text)
{
	size_t n;
	size_t i;

	if (text == NULL)
		return 0;
	n = strlen(text);
	if (n < 1 || n > 20)
		return 0;
	for (i = 0; i < n; i++) {
		unsigned char c = (unsigned char)text[i];

		if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
		      (c >= '0' && c <= '9')))
			return 0;
	}
	return 1;
}

/* catalog.game_name: leading letter, then letters, digits, underscore. */
static int valid_game_name(const char *text, size_t n)
{
	size_t i;
	unsigned char c;

	if (text == NULL || n < 1 || n > 32)
		return 0;
	c = (unsigned char)text[0];
	if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')))
		return 0;
	for (i = 1; i < n; i++) {
		c = (unsigned char)text[i];
		if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
		      (c >= '0' && c <= '9') || c == '_'))
			return 0;
	}
	return 1;
}

static int parse_catalog(const char *text, uint64_t *id)
{
	unsigned long long n;
	char *end = NULL;
	size_t i;

	if (text == NULL || text[0] < '1' || text[0] > '9')
		return -1;
	for (i = 0; text[i] != '\0'; i++) {
		if (text[i] < '0' || text[i] > '9' || i >= 20)
			return -1;
	}
	errno = 0;
	n = strtoull(text, &end, 10);
	if (errno != 0 || end == text || *end != '\0' || n == 0)
		return -1;
	*id = (uint64_t)n;
	return 0;
}

static int append_bytes(char *dst, size_t cap, size_t *used, const void *src, size_t n)
{
	if (n > cap - *used)
		return -1;
	memcpy(dst + *used, src, n);
	*used += n;
	return 0;
}

static int append_encode(char *dst, size_t cap, size_t *used, const char *src, size_t n)
{
	static const char digits[] = "0123456789abcdef";
	size_t i;

	for (i = 0; i < n; i++) {
		unsigned char c = (unsigned char)src[i];
		int plain = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
			    (c >= '0' && c <= '9') || c == '-' || c == '.' ||
			    c == '_' || c == '~';
		char enc[3];

		if (plain) {
			enc[0] = (char)c;
			if (append_bytes(dst, cap, used, enc, 1) != 0)
				return -1;
			continue;
		}
		enc[0] = '%';
		enc[1] = digits[c >> 4];
		enc[2] = digits[c & 0x0f];
		if (append_bytes(dst, cap, used, enc, 3) != 0)
			return -1;
	}
	return 0;
}

static int dial_tcp(const char *host, uint16_t port)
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

static int send_all(int fd, const void *buf, size_t n)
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

static size_t header_block_end(const char *buf, size_t n)
{
	size_t i;

	if (n < 4)
		return 0;
	for (i = 0; i + 3 < n; i++) {
		if (buf[i] == '\r' && buf[i + 1] == '\n' &&
		    buf[i + 2] == '\r' && buf[i + 3] == '\n')
			return i + 4;
	}
	return 0;
}

static const char *find_crlf(const char *p, const char *end)
{
	while (p + 1 < end) {
		if (p[0] == '\r' && p[1] == '\n')
			return p;
		p++;
	}
	return NULL;
}

static int parse_status(const char *line, size_t n, int *status)
{
	if (n < 12 || memcmp(line, "HTTP/1.", 7) != 0)
		return -1;
	if (line[7] != '0' && line[7] != '1')
		return -1;
	if (line[8] != ' ')
		return -1;
	if (line[9] < '0' || line[9] > '9' || line[10] < '0' || line[10] > '9' ||
	    line[11] < '0' || line[11] > '9')
		return -1;
	if (n > 12 && line[12] != ' ' && line[12] != '\r')
		return -1;
	*status = (line[9] - '0') * 100 + (line[10] - '0') * 10 + (line[11] - '0');
	return 0;
}

static int header_is(const char *line, size_t n, const char *name,
		     const char **val, size_t *val_n)
{
	size_t name_n = strlen(name);
	size_t i;

	if (n < name_n + 1)
		return 0;
	for (i = 0; i < name_n; i++) {
		unsigned char c = (unsigned char)line[i];

		if (c >= 'A' && c <= 'Z')
			c = (unsigned char)(c - 'A' + 'a');
		if (c != (unsigned char)name[i])
			return 0;
	}
	if (line[name_n] != ':')
		return 0;
	*val = line + name_n + 1;
	*val_n = n - name_n - 1;
	return 1;
}

static int parse_u64_span(const char *s, size_t n, size_t *out)
{
	size_t i = 0;
	size_t v = 0;

	while (i < n && (s[i] == ' ' || s[i] == '\t'))
		i++;
	if (i >= n || s[i] < '0' || s[i] > '9')
		return -1;
	for (; i < n; i++) {
		size_t digit;

		if (s[i] == ' ' || s[i] == '\t')
			break;
		if (s[i] < '0' || s[i] > '9')
			return -1;
		digit = (size_t)(s[i] - '0');
		if (v > (SIZE_MAX - digit) / 10)
			return -1;
		v = v * 10 + digit;
	}
	while (i < n) {
		if (s[i] != ' ' && s[i] != '\t')
			return -1;
		i++;
	}
	*out = v;
	return 0;
}

static int parse_head(const char *buf, size_t hdr_len, int *status, int *have_len,
		      size_t *clen)
{
	const char *end = buf + hdr_len;
	const char *line = buf;
	const char *next;
	int saw_len = 0;

	next = find_crlf(line, end);
	if (next == NULL || parse_status(line, (size_t)(next - line), status) != 0)
		return -1;
	line = next + 2;
	while (line < end) {
		const char *val;
		size_t val_n;
		size_t line_n;

		if (line + 1 < end && line[0] == '\r' && line[1] == '\n') {
			*have_len = saw_len;
			return 0;
		}
		next = find_crlf(line, end);
		if (next == NULL)
			return -1;
		line_n = (size_t)(next - line);
		if (header_is(line, line_n, "content-length", &val, &val_n)) {
			size_t v;

			if (saw_len || parse_u64_span(val, val_n, &v) != 0)
				return -1;
			*clen = v;
			saw_len = 1;
		} else if (header_is(line, line_n, "transfer-encoding", &val, &val_n)) {
			return -1;
		}
		line = next + 2;
	}
	return -1;
}

enum { JOIN_RESPONSE_MAX = 4096 };

static int read_response(int fd, char *buf, size_t cap, int *status,
			 const char **body, size_t *body_n)
{
	size_t n = 0;
	size_t hdr_len = 0;
	size_t need = 0;
	size_t clen = 0;
	int have_len = 0;
	int saw_eof = 0;

	while (n < cap) {
		ssize_t got;

		if (hdr_len > 0 && have_len && n >= need)
			break;
		got = recv(fd, buf + n, cap - n, 0);
		if (got < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (got == 0) {
			saw_eof = 1;
			break;
		}
		n += (size_t)got;
		if (hdr_len == 0) {
			hdr_len = header_block_end(buf, n);
			if (hdr_len == 0)
				continue;
			if (parse_head(buf, hdr_len, status, &have_len, &clen) != 0)
				return -1;
			if (have_len) {
				if (clen > cap - hdr_len)
					return -1;
				need = hdr_len + clen;
				if (n > need)
					return -1;
			}
		} else if (have_len && n > need) {
			return -1;
		}
	}
	if (hdr_len == 0)
		return -1;
	if (have_len) {
		if (n != need)
			return -1;
	} else if (!saw_eof || n >= cap) {
		return -1;
	}
	*body = buf + hdr_len;
	*body_n = n - hdr_len;
	return 0;
}

static int take_line(const char **p, const char *end, const char **line, size_t *line_n)
{
	const char *nl;

	if (*p >= end)
		return -1;
	nl = memchr(*p, '\n', (size_t)(end - *p));
	if (nl == NULL)
		return -1;
	*line = *p;
	*line_n = (size_t)(nl - *p);
	*p = nl + 1;
	return 0;
}

static int address_byte(unsigned char c)
{
	return c > ' ' && c < 0x7f;
}

/* Three LF lines and nothing else. The key line is 32 raw bytes, not a hash. */
static int parse_join_body(const char *body, size_t n, uint8_t key[PROTO_TOKEN_BYTES],
			   char *host, size_t host_sz, uint16_t *port)
{
	const char *p = body;
	const char *end = body + n;
	const char *line;
	size_t line_n;
	size_t i;
	char port_text[8];

	if (take_line(&p, end, &line, &line_n) != 0 || line_n != 68 ||
	    memcmp(line, "key ", 4) != 0)
		return -1;
	for (i = 0; i < PROTO_TOKEN_BYTES; i++) {
		int hi = hex_lower(line[4 + i * 2]);
		int lo = hex_lower(line[4 + i * 2 + 1]);

		if (hi < 0 || lo < 0)
			return -1;
		key[i] = (uint8_t)((hi << 4) | lo);
	}
	if (take_line(&p, end, &line, &line_n) != 0 || line_n < 6 ||
	    memcmp(line, "host ", 5) != 0)
		return -1;
	line += 5;
	line_n -= 5;
	if (line_n < 1 || line_n >= host_sz)
		return -1;
	for (i = 0; i < line_n; i++) {
		if (!address_byte((unsigned char)line[i]))
			return -1;
	}
	memcpy(host, line, line_n);
	host[line_n] = '\0';
	if (take_line(&p, end, &line, &line_n) != 0 || line_n < 6 ||
	    memcmp(line, "port ", 5) != 0 || p != end)
		return -1;
	line += 5;
	line_n -= 5;
	if (line_n < 1 || line_n >= sizeof port_text)
		return -1;
	memcpy(port_text, line, line_n);
	port_text[line_n] = '\0';
	if (parse_port(port_text, port) != 0 || *port == 0)
		return -1;
	return 0;
}

static int body_is_denied(const char *body, size_t n)
{
	if (n == 6 && memcmp(body, "denied", 6) == 0)
		return 1;
	if (n == 7 && memcmp(body, "denied\n", 7) == 0)
		return 1;
	if (n == 8 && memcmp(body, "denied\r\n", 8) == 0)
		return 1;
	return 0;
}

/* 0 keeps going on HTTP 200. -1 already printed. */
static int report_status(int status, const char *body, size_t body_n)
{
	if (status == 400) {
		fprintf(stderr, "bad request\n");
		return -1;
	}
	if (status == 403) {
		if (body_is_denied(body, body_n))
			fprintf(stderr, "join denied\n");
		else
			fprintf(stderr, "game: join failed\n");
		return -1;
	}
	if (status != 200) {
		fprintf(stderr, "game: join failed\n");
		return -1;
	}
	return 0;
}

/* username and password, and catalog_id only when with_id is set. */
static int form_auth(char *form, size_t cap, size_t *used, const char *username,
		     const char *password, size_t password_len, int with_id,
		     uint64_t catalog_id)
{
	char id[32];
	int id_n;

	*used = 0;
	if (append_bytes(form, cap, used, "username=", 9) != 0 ||
	    append_encode(form, cap, used, username, strlen(username)) != 0 ||
	    append_bytes(form, cap, used, "&password=", 10) != 0 ||
	    append_encode(form, cap, used, password, password_len) != 0)
		return -1;
	if (!with_id)
		return 0;
	id_n = snprintf(id, sizeof id, "%llu", (unsigned long long)catalog_id);
	if (id_n < 0 || (size_t)id_n >= sizeof id ||
	    append_bytes(form, cap, used, "&catalog_id=", 12) != 0 ||
	    append_encode(form, cap, used, id, (size_t)id_n) != 0) {
		explicit_bzero(id, sizeof id);
		return -1;
	}
	explicit_bzero(id, sizeof id);
	return 0;
}

/* POST path, then close that socket. 0 left status and body in resp.
 * -1 is a transport failure. The request buffer is wiped here.
 */
static int http_exchange(const struct web_origin *origin, const char *path,
			 const char *form, size_t form_n, char *resp, size_t resp_cap,
			 int *status, const char **body, size_t *body_n)
{
	char req[1024];
	int req_n;
	int fd = -1;
	int ok = 0;

	memset(req, 0, sizeof req);
	req_n = snprintf(req, sizeof req,
			 "POST %s HTTP/1.1\r\n"
			 "Host: %s\r\n"
			 "Connection: close\r\n"
			 "Content-Type: application/x-www-form-urlencoded\r\n"
			 "Content-Length: %zu\r\n"
			 "\r\n",
			 path, origin->host_header, form_n);
	if (req_n < 0 || (size_t)req_n >= sizeof req ||
	    (size_t)req_n + form_n > sizeof req)
		goto out;
	memcpy(req + (size_t)req_n, form, form_n);
	fd = dial_tcp(origin->host, origin->port);
	if (fd < 0 || send_all(fd, req, (size_t)req_n + form_n) != 0 ||
	    read_response(fd, resp, resp_cap, status, body, body_n) != 0)
		goto out;
	ok = 1;
out:
	if (fd >= 0)
		close(fd);
	explicit_bzero(req, sizeof req);
	return ok ? 0 : -1;
}

/* One list line: id <catalog id> name <game_name>. */
static int parse_list_line(const char *line, size_t line_n, uint64_t *id, char *name)
{
	const char *p;
	const char *sp;
	char id_text[32];
	size_t id_n;
	size_t name_n;

	if (line_n < 4 || memcmp(line, "id ", 3) != 0)
		return -1;
	p = line + 3;
	sp = memchr(p, ' ', line_n - 3);
	if (sp == NULL)
		return -1;
	id_n = (size_t)(sp - p);
	if (id_n < 1 || id_n >= sizeof id_text)
		return -1;
	memcpy(id_text, p, id_n);
	id_text[id_n] = '\0';
	if (parse_catalog(id_text, id) != 0)
		return -1;
	p = sp + 1;
	if ((size_t)(line + line_n - p) < 5 || memcmp(p, "name ", 5) != 0)
		return -1;
	p += 5;
	name_n = (size_t)(line + line_n - p);
	if (!valid_game_name(p, name_n))
		return -1;
	memcpy(name, p, name_n);
	name[name_n] = '\0';
	return 0;
}

struct listed_game {
	uint64_t id;
	char name[33];
};

enum { LIST_MAX = 400 };

/* 0 stored every line. -1 is a bad body. -2 does not fit.
 * An empty body is zero games. A bad line wins over a later name.
 */
static int parse_list(const char *body, size_t n, struct listed_game *rows,
		      size_t cap, size_t *count)
{
	const char *p = body;
	const char *end = body + n;
	uint64_t prev = 0;
	int have_prev = 0;

	*count = 0;
	if (n == 0)
		return 0;
	while (p < end) {
		const char *line;
		char name[33];
		size_t line_n;
		uint64_t id = 0;

		if (take_line(&p, end, &line, &line_n) != 0 ||
		    parse_list_line(line, line_n, &id, name) != 0)
			return -1;
		if (have_prev && id <= prev)
			return -1;
		if (*count >= cap)
			return -2;
		prev = id;
		have_prev = 1;
		rows[*count].id = id;
		memcpy(rows[*count].name, name, strlen(name) + 1);
		(*count)++;
	}
	return 0;
}

/* POST /games.php. Does not wipe the caller's password: join still
 * needs it. 0 filled the rows. -1 already printed.
 */
static int fetch_list(const struct web_origin *origin, const char *username,
		      const char *password, size_t password_len,
		      struct listed_game *rows, size_t cap, size_t *count)
{
	char form[256];
	char resp[JOIN_RESPONSE_MAX];
	const char *body = NULL;
	size_t form_n = 0;
	size_t body_n = 0;
	int status = 0;
	int parsed;
	int ok = 0;

	memset(form, 0, sizeof form);
	memset(resp, 0, sizeof resp);
	*count = 0;
	if (form_auth(form, sizeof form, &form_n, username, password, password_len,
		      0, 0) != 0) {
		fprintf(stderr, "game: join failed\n");
		goto out;
	}
	if (http_exchange(origin, "/games.php", form, form_n, resp, sizeof resp,
			  &status, &body, &body_n) != 0) {
		fprintf(stderr, "game: join failed\n");
		goto out;
	}
	if (report_status(status, body, body_n) != 0)
		goto out;
	parsed = parse_list(body, body_n, rows, cap, count);
	if (parsed == -2)
		fprintf(stderr, "game: game list is too long\n");
	else if (parsed != 0)
		fprintf(stderr, "game: bad game list\n");
	else
		ok = 1;
out:
	explicit_bzero(form, sizeof form);
	explicit_bzero(resp, sizeof resp);
	return ok ? 0 : -1;
}

/* 0 wrote the one catalog id. -1 already printed. */
static int choose_named(const struct listed_game *rows, size_t count,
			const char *game_name, uint64_t *id_out)
{
	size_t i;
	size_t matches = 0;
	uint64_t found = 0;

	for (i = 0; i < count; i++) {
		if (strcmp(rows[i].name, game_name) == 0) {
			matches++;
			found = rows[i].id;
		}
	}
	if (matches == 0) {
		fprintf(stderr, "game: no such game\n");
		return -1;
	}
	if (matches > 1) {
		fprintf(stderr, "game: game name is not unique\n");
		return -1;
	}
	*id_out = found;
	return 0;
}

/* Posts /join.php and closes that socket before returning. The game
 * port is not opened here. 0 filled key, host, and port. -1 reported.
 * The caller's password is wiped here.
 */
static int fetch_join(const struct web_origin *origin, const char *username,
		      uint64_t catalog_id, char *password, size_t password_len,
		      uint8_t key[PROTO_TOKEN_BYTES], char *host, size_t host_sz,
		      uint16_t *game_port)
{
	char form[256];
	char resp[JOIN_RESPONSE_MAX];
	const char *body = NULL;
	size_t form_n = 0;
	size_t body_n = 0;
	int status = 0;
	int ok = 0;

	memset(form, 0, sizeof form);
	memset(resp, 0, sizeof resp);
	memset(key, 0, PROTO_TOKEN_BYTES);
	if (form_auth(form, sizeof form, &form_n, username, password, password_len,
		      1, catalog_id) != 0) {
		fprintf(stderr, "game: join failed\n");
		goto out;
	}
	if (http_exchange(origin, "/join.php", form, form_n, resp, sizeof resp,
			  &status, &body, &body_n) != 0) {
		fprintf(stderr, "game: join failed\n");
		goto out;
	}
	if (report_status(status, body, body_n) != 0)
		goto out;
	if (parse_join_body(body, body_n, key, host, host_sz, game_port) != 0) {
		fprintf(stderr, "game: bad join response\n");
		goto out;
	}
	ok = 1;
out:
	if (!ok)
		explicit_bzero(key, PROTO_TOKEN_BYTES);
	explicit_bzero(form, sizeof form);
	explicit_bzero(resp, sizeof resp);
	explicit_bzero(password, password_len);
	return ok ? 0 : -1;
}

enum {
	LINE_OK = 0,
	LINE_EOF = 1,
	LINE_BAD = 2,
	LINE_IO = 3,
	LINE_INT = 4
};

static struct termios mask_saved;
static struct sigaction mask_old_int;
static int mask_on;
static volatile sig_atomic_t mask_int;

static void on_mask_int(int signo)
{
	(void)signo;
	mask_int = 1;
}

static void mask_restore(void)
{
	if (!mask_on)
		return;
	tcsetattr(STDIN_FILENO, TCSANOW, &mask_saved);
	sigaction(SIGINT, &mask_old_int, NULL);
	mask_on = 0;
}

static int write_retry(const void *buf, size_t n)
{
	const char *p = buf;

	while (n > 0) {
		ssize_t put = write(STDERR_FILENO, p, n);

		if (put < 0) {
			if (errno == EINTR) {
				if (mask_int)
					return -2;
				continue;
			}
			return -1;
		}
		if (put == 0)
			return -1;
		p += (size_t)put;
		n -= (size_t)put;
	}
	return 0;
}

static int erase_byte(unsigned char c, cc_t verase)
{
	if (c == 0x7f || c == '\b')
		return 1;
	if (verase != 0 && c == (unsigned char)verase)
		return 1;
	return 0;
}

/* One line, at most max bytes, optional trailing newline. Does not
 * include the newline. Cooked mode: the terminal echoes the line.
 */
static int read_line(char *dst, size_t max, size_t *len_out)
{
	size_t n = 0;

	for (;;) {
		char c;
		ssize_t got = read(STDIN_FILENO, &c, 1);

		if (got < 0) {
			if (errno == EINTR)
				continue;
			return LINE_IO;
		}
		if (got == 0) {
			if (n == 0)
				return LINE_EOF;
			break;
		}
		if (c == '\n')
			break;
		if (c == '\r' || n >= max)
			return LINE_BAD;
		dst[n++] = c;
	}
	if (n == 0)
		return LINE_EOF;
	dst[n] = '\0';
	*len_out = n;
	return LINE_OK;
}

static int prompt_line(const char *prompt, char *dst, size_t max, size_t *len_out)
{
	if (fputs(prompt, stderr) == EOF || fflush(stderr) != 0)
		return LINE_IO;
	return read_line(dst, max, len_out);
}

/* Password prompt. Each accepted byte is one asterisk on stderr.
 * Termios is restored before this returns, including on Ctrl-C.
 */
static int prompt_password(char *dst, size_t max, size_t *len_out)
{
	struct termios raw;
	struct sigaction sa;
	cc_t verase;
	size_t n = 0;
	int rc = LINE_IO;
	int wr;

	if (tcgetattr(STDIN_FILENO, &mask_saved) != 0)
		return LINE_IO;
	verase = mask_saved.c_cc[VERASE];
	raw = mask_saved;
	raw.c_lflag &= ~(tcflag_t)(ECHO | ECHONL | ICANON);
	raw.c_cc[VMIN] = 1;
	raw.c_cc[VTIME] = 0;
	memset(&sa, 0, sizeof sa);
	sa.sa_handler = on_mask_int;
	sigemptyset(&sa.sa_mask);
	sa.sa_flags = 0;
	mask_int = 0;
	if (sigaction(SIGINT, &sa, &mask_old_int) != 0)
		return LINE_IO;
	if (tcsetattr(STDIN_FILENO, TCSANOW, &raw) != 0) {
		sigaction(SIGINT, &mask_old_int, NULL);
		return LINE_IO;
	}
	mask_on = 1;
	if (write_retry("password: ", 10) != 0) {
		rc = mask_int ? LINE_INT : LINE_IO;
		goto out;
	}
	for (;;) {
		char c;
		ssize_t got;

		if (mask_int) {
			rc = LINE_INT;
			break;
		}
		got = read(STDIN_FILENO, &c, 1);
		if (got < 0) {
			if (errno == EINTR) {
				if (mask_int) {
					rc = LINE_INT;
					break;
				}
				continue;
			}
			rc = LINE_IO;
			break;
		}
		if (got == 0 || c == '\x04') {
			rc = n == 0 ? LINE_EOF : LINE_OK;
			break;
		}
		if (c == '\n' || c == '\r') {
			rc = n == 0 ? LINE_EOF : LINE_OK;
			break;
		}
		if (erase_byte((unsigned char)c, verase)) {
			if (n == 0)
				continue;
			n--;
			dst[n] = '\0';
			wr = write_retry("\b \b", 3);
			if (wr != 0) {
				rc = (wr == -2 || mask_int) ? LINE_INT : LINE_IO;
				break;
			}
			continue;
		}
		if (n >= max) {
			rc = LINE_BAD;
			break;
		}
		dst[n++] = c;
		wr = write_retry("*", 1);
		if (wr != 0) {
			rc = (wr == -2 || mask_int) ? LINE_INT : LINE_IO;
			break;
		}
	}
	if (rc == LINE_OK) {
		dst[n] = '\0';
		*len_out = n;
	}
out:
	write_retry("\n", 1);
	if (mask_int)
		rc = LINE_INT;
	mask_restore();
	return rc;
}

/* 0 parsed the origin. -1 already printed. */
static int prompt_origin(struct web_origin *origin)
{
	char buf[300];
	size_t len = 0;
	int line;

	memset(buf, 0, sizeof buf);
	line = prompt_line("origin: ", buf, sizeof buf - 1, &len);
	if (line == LINE_OK && parse_origin(buf, origin) == 0) {
		explicit_bzero(buf, sizeof buf);
		return 0;
	}
	if (line == LINE_IO)
		fprintf(stderr, "game: could not read origin\n");
	else if (line == LINE_EOF)
		fprintf(stderr, "game: origin is required\n");
	else
		fprintf(stderr, "game: origin must be a scheme and host\n");
	explicit_bzero(buf, sizeof buf);
	return -1;
}

/* 0 stored a username. -1 already printed. */
static int prompt_user(char *dst)
{
	size_t len = 0;
	int line;

	line = prompt_line("username: ", dst, 20, &len);
	if (line == LINE_OK && valid_username(dst))
		return 0;
	if (line == LINE_IO)
		fprintf(stderr, "game: could not read username\n");
	else if (line == LINE_EOF)
		fprintf(stderr, "game: username is required\n");
	else
		fprintf(stderr, "game: username must be 1 to 20 letters or digits\n");
	return -1;
}

/* 0 stored the password. 1 is Ctrl-C. -1 already printed. */
static int prompt_secret(char *dst, size_t *len_out)
{
	int line;

	line = prompt_password(dst, 20, len_out);
	if (line == LINE_INT)
		return 1;
	if (line == LINE_OK)
		return 0;
	if (line == LINE_BAD)
		fprintf(stderr, "game: password must be one line of 1 to 20 bytes\n");
	else if (line == LINE_IO)
		fprintf(stderr, "game: could not read password\n");
	else
		fprintf(stderr, "game: password is required\n");
	return -1;
}

/* Numbers are 1-based in list order. 0 wrote the catalog id. -1 printed. */
static int prompt_pick(const struct listed_game *rows, size_t count, uint64_t *id_out)
{
	char buf[32];
	size_t i;
	size_t len = 0;
	int line;
	uint64_t pick = 0;

	if (count == 0) {
		fprintf(stderr, "game: no games\n");
		return -1;
	}
	for (i = 0; i < count; i++) {
		if (fprintf(stderr, "%zu id %llu name %s\n", i + 1,
			    (unsigned long long)rows[i].id, rows[i].name) < 0) {
			fprintf(stderr, "game: could not read a game\n");
			return -1;
		}
	}
	memset(buf, 0, sizeof buf);
	line = prompt_line("pick: ", buf, 20, &len);
	if (line == LINE_IO) {
		fprintf(stderr, "game: could not read a game\n");
		return -1;
	}
	if (line == LINE_EOF) {
		fprintf(stderr, "game: a game is required\n");
		return -1;
	}
	if (line != LINE_OK || parse_catalog(buf, &pick) != 0 || pick > count) {
		fprintf(stderr, "game: pick a game from the list\n");
		return -1;
	}
	*id_out = rows[pick - 1].id;
	return 0;
}

/* 0 filled buf. -1 is a short read or a socket error. */
static int view_read(int fd, void *buf, size_t n)
{
	uint8_t *p = buf;

	while (n > 0) {
		ssize_t got = recv(fd, p, n, 0);

		if (got < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (got == 0)
			return -1;
		p += (size_t)got;
		n -= (size_t)got;
	}
	return 0;
}

/* One VEW1 message whose payload is exactly payload_n bytes.
 * 0 left the payload in dst. -1 already consumed a bad header or
 * a short read.
 */
static int view_message(int fd, uint16_t type, void *dst, size_t payload_n)
{
	struct proto_frame frame;

	memset(&frame, 0, sizeof frame);
	if (view_read(fd, &frame, sizeof frame) != 0)
		return -1;
	if (frame.magic != PROTO_VIEW_MAGIC ||
	    frame.version != (uint16_t)PROTO_LAYOUT_VERSION ||
	    frame.type != type || frame.nbytes != payload_n ||
	    frame.reserved != 0)
		return -1;
	return view_read(fd, dst, payload_n);
}

/* Protocol action ids, checked against the header. ENTER and LEAVE
 * stay on the daemon. A heartbeat is not a command. The server drops
 * a connection that has been silent for 600 seconds, and a move does
 * not move that deadline. 60 seconds is inside it.
 */
enum {
	GAME_ACTION_RIGHT = 1,
	GAME_ACTION_LEFT = 2,
	GAME_HEARTBEAT_MS = 60000
};

_Static_assert(PROTO_ACTION_RIGHT == GAME_ACTION_RIGHT, "RIGHT id");
_Static_assert(PROTO_ACTION_LEFT == GAME_ACTION_LEFT, "LEFT id");

/* The linked libraries are named here. A library that is not linked
 * is not called, and its snapshot id has no presentation.
 */
static const struct ruleset_client *ruleset_for_id(uint32_t id)
{
	const struct ruleset_client *offer[] = {
		client_ruleset5_export()
	};
	int n = (int)(sizeof offer / sizeof offer[0]);
	int i;

	for (i = 0; i < n; i++) {
		const struct ruleset_client *rules = offer[i];

		if (rules == NULL || rules->version != CLIENT_RULESET_VERSION)
			continue;
		if (rules->name == NULL || rules->draw == NULL ||
		    rules->map_key == NULL || rules->fits == NULL)
			continue;
		if (rules->id == id)
			return rules;
	}
	return NULL;
}

/* ruleset5 only. count, then each name and its pad to 4 bytes.
 * The table is not a frame. 0 stored the names. -1 consumed a
 * short or oversized record.
 */
static int read_name_table(int fd, struct view_image *view)
{
	struct proto_view_names hdr;
	uint32_t i;

	memset(&hdr, 0, sizeof hdr);
	if (view_read(fd, &hdr, sizeof hdr) != 0)
		return -1;
	if (hdr.reserved != 0 || hdr.count > PROTO_VIEW_MAX_OBJECTS)
		return -1;
	for (i = 0; i < hdr.count; i++) {
		struct proto_view_name name;
		char text[PROTO_VIEW_NAME_MAX];
		unsigned char pad[4];
		size_t pad_n;

		memset(&name, 0, sizeof name);
		if (view_read(fd, &name, sizeof name) != 0)
			return -1;
		if (name.reserved != 0 || name.len > PROTO_VIEW_NAME_MAX)
			return -1;
		if (name.len != 0 && view_read(fd, text, name.len) != 0)
			return -1;
		pad_n = (4u - ((size_t)name.len % 4u)) % 4u;
		if (pad_n != 0 && view_read(fd, pad, pad_n) != 0)
			return -1;
		view->names[i].object_id = name.object_id;
		if (name.len != 0)
			memcpy(view->names[i].text, text, name.len);
		view->names[i].text[name.len] = '\0';
	}
	view->name_count = hdr.count;
	return 0;
}

/* ruleset5 only, after the name table. Every actor is consumed.
 * This account's actions are kept. 0 stored them. -1 is a bad set.
 */
static int read_affords(int fd, struct view_image *view, uint64_t account)
{
	struct proto_view_affords hdr;
	uint32_t a;

	memset(&hdr, 0, sizeof hdr);
	if (view_read(fd, &hdr, sizeof hdr) != 0)
		return -1;
	if (hdr.reserved != 0 || hdr.actor_count > PROTO_MAP5_AFFORD_ACTORS)
		return -1;
	for (a = 0; a < hdr.actor_count; a++) {
		struct proto_view_afford_actor actor;
		uint32_t i;
		int mine;

		memset(&actor, 0, sizeof actor);
		if (view_read(fd, &actor, sizeof actor) != 0)
			return -1;
		if (actor.reserved0 != 0 || actor.reserved1 != 0 ||
		    actor.action_count > PROTO_MAP5_AFFORD_ACTIONS)
			return -1;
		mine = account != 0 && actor.actor_id == account;
		for (i = 0; i < actor.action_count; i++) {
			struct proto_view_afford_action act;
			struct proto_afford_target targets[PROTO_MAP5_AFFORD_TARGETS];

			memset(&act, 0, sizeof act);
			memset(targets, 0, sizeof targets);
			if (view_read(fd, &act, sizeof act) != 0)
				return -1;
			if (act.reserved != 0 ||
			    act.target_count > PROTO_MAP5_AFFORD_TARGETS)
				return -1;
			if (act.target_count != 0 &&
			    view_read(fd, targets,
				      (size_t)act.target_count * sizeof targets[0]) != 0)
				return -1;
			if (!mine)
				continue;
			if (view->afford_count >= PROTO_MAP5_AFFORD_ACTIONS)
				return -1;
			view->affords[view->afford_count].action_id = act.action_id;
			view->affords[view->afford_count].target_count = act.target_count;
			if (act.target_count != 0) {
				memcpy(view->affords[view->afford_count].targets, targets,
				       (size_t)act.target_count * sizeof targets[0]);
			}
			view->afford_count++;
		}
	}
	return 0;
}

/* Cells, objects, a ruleset5 name table, that ruleset's affordance
 * sets, then the action list. 0 stored a drawable view. -1 is a
 * bad view, including an id or coordinate past one digit. The
 * action ids are consumed even when this generation is not applied.
 */
static int read_snapshot_body(int fd, const struct proto_view_snapshot *snap,
			      struct view_image *view, uint64_t account)
{
	struct proto_view_actions acts;
	const struct ruleset_client *rules;
	size_t id_bytes;
	size_t pad;
	uint16_t ignore;

	memset(view, 0, sizeof *view);
	if (snap->reserved != 0)
		return -1;
	rules = ruleset_for_id(snap->ruleset_id);
	if (rules == NULL)
		return -1;
	if (snap->cell_count > PROTO_VIEW_MAX_CELLS ||
	    snap->object_count > PROTO_VIEW_MAX_OBJECTS)
		return -1;
	if (snap->cell_count != 0 &&
	    view_read(fd, view->cells,
		      (size_t)snap->cell_count * sizeof view->cells[0]) != 0)
		return -1;
	if (snap->object_count != 0 &&
	    view_read(fd, view->objects,
		      (size_t)snap->object_count * sizeof view->objects[0]) != 0)
		return -1;
	view->cell_count = snap->cell_count;
	view->object_count = snap->object_count;
	view->generation = snap->generation;
	view->sim_tick = snap->sim_tick;
	if (snap->ruleset_id == 5u &&
	    (read_name_table(fd, view) != 0 || read_affords(fd, view, account) != 0))
		return -1;
	memset(&acts, 0, sizeof acts);
	if (view_message(fd, PROTO_VIEW_ACTIONS, &acts, sizeof acts) != 0)
		return -1;
	if (acts.count > PROTO_VIEW_MAX_ACTIONS)
		return -1;
	id_bytes = (size_t)acts.count * sizeof(uint16_t);
	pad = (4u - (id_bytes % 4u)) % 4u;
	if (acts.count != 0 && view_read(fd, view->actions, id_bytes) != 0)
		return -1;
	if (pad != 0) {
		ignore = 0;
		if (view_read(fd, &ignore, pad) != 0)
			return -1;
	}
	view->action_count = acts.count;
	if (rules->fits != NULL && !rules->fits(view))
		return -1;
	view->ruleset_id = snap->ruleset_id;
	return 0;
}

/* Harvest success means this body holds cargo. A deposit that
 * succeeds hands that item over. A deposit that finds nothing
 * means the body was already empty. Either result clears the flag.
 */
static void note_result(struct view_image *view, const struct proto_view_result *row)
{
	struct view_result kept;

	kept.action_id = row->action_id;
	kept.result_code = row->result_code;
	kept.detail = row->detail;
	if (view->result_count >= VIEW_RESULT_CAP) {
		memmove(view->results, view->results + 1,
			(VIEW_RESULT_CAP - 1u) * sizeof view->results[0]);
		view->result_count = VIEW_RESULT_CAP - 1u;
	}
	view->results[view->result_count++] = kept;
	if (row->action_id == PROTO_ACTION_HARVEST &&
	    row->result_code == PROTO_RESULT_OK)
		view->holding_cargo = 1;
	else if (row->action_id == PROTO_ACTION_DEPOSIT &&
		 (row->result_code == PROTO_RESULT_OK ||
		  row->result_code == PROTO_RESULT_EMPTY))
		view->holding_cargo = 0;
}

/* 1 the generation was newer and is now stored. 0 the frame was
 * older or the same and was discarded. -1 is a bad frame.
 */
static int take_snapshot(int fd, const struct proto_view_snapshot *snap,
			 struct view_image *live, uint64_t account)
{
	struct view_image next;
	struct view_result kept[VIEW_RESULT_CAP];
	uint32_t kept_n;
	int cargo;

	kept_n = live->result_count;
	if (kept_n > VIEW_RESULT_CAP)
		kept_n = VIEW_RESULT_CAP;
	memcpy(kept, live->results, (size_t)kept_n * sizeof kept[0]);
	cargo = live->holding_cargo;
	if (read_snapshot_body(fd, snap, &next, account) != 0)
		return -1;
	if (live->have_generation && snap->ruleset_id != live->ruleset_id)
		return -1;
	if (live->have_generation && snap->generation <= live->generation)
		return 0;
	*live = next;
	memcpy(live->results, kept, (size_t)kept_n * sizeof kept[0]);
	live->result_count = kept_n;
	live->holding_cargo = cargo;
	live->have_generation = 1;
	return 1;
}

/* 1 applied a newer snapshot. 2 is REJECT NOT_ALLOWED.
 * 3 stored a RESULT and left the map as it was.
 * 0 is a snapshot that was not newer. -1 closes the view:
 * a short read, a bad frame, or a rejection that drops the socket.
 */
static int take_frame(int fd, struct view_image *view, uint64_t account)
{
	struct proto_frame frame;
	struct proto_view_snapshot snap;
	struct proto_view_rejection rej;
	struct proto_view_result result;

	memset(&frame, 0, sizeof frame);
	if (view_read(fd, &frame, sizeof frame) != 0)
		return -1;
	if (frame.magic != PROTO_VIEW_MAGIC ||
	    frame.version != (uint16_t)PROTO_LAYOUT_VERSION ||
	    frame.reserved != 0)
		return -1;
	if (frame.type == PROTO_VIEW_RESULT && frame.nbytes == sizeof result) {
		memset(&result, 0, sizeof result);
		if (view_read(fd, &result, sizeof result) != 0)
			return -1;
		note_result(view, &result);
		return 3;
	}
	if (frame.type == PROTO_VIEW_REJECT && frame.nbytes == sizeof rej) {
		memset(&rej, 0, sizeof rej);
		if (view_read(fd, &rej, sizeof rej) != 0)
			return -1;
		if (rej.reason == PROTO_VIEW_REJECT_NOT_ALLOWED)
			return 2;
		return -1;
	}
	if (frame.type != PROTO_VIEW_SNAPSHOT || frame.nbytes != sizeof snap)
		return -1;
	memset(&snap, 0, sizeof snap);
	if (view_read(fd, &snap, sizeof snap) != 0)
		return -1;
	return take_snapshot(fd, &snap, view, account);
}

static int read_view(int fd, struct view_image *view, uint64_t account)
{
	memset(view, 0, sizeof *view);
	for (;;) {
		int got = take_frame(fd, view, account);

		if (got == 3)
			continue;
		if (got != 1)
			return -1;
		return 0;
	}
}

/* Movement keeps target 1. Harvest and deposit use the one
 * published entity. Zero targets, or more than one, are not a
 * command: this cut has no picker.
 */
static int one_entity(const struct view_image *view, uint16_t id, uint64_t *entity)
{
	uint32_t i;

	for (i = 0; i < view->afford_count; i++) {
		if (view->affords[i].action_id != id)
			continue;
		if (view->affords[i].target_count != 1)
			return 0;
		if (entity != NULL)
			*entity = view->affords[i].targets[0].entity_id;
		return 1;
	}
	return 0;
}

static uint64_t command_target(const struct view_image *view, uint16_t action_id)
{
	uint64_t entity = 0;

	if (action_id != PROTO_ACTION_HARVEST && action_id != PROTO_ACTION_DEPOSIT)
		return 1;
	if (!one_entity(view, action_id, &entity))
		return 0;
	return entity;
}

static int send_command(int fd, uint64_t actor, uint16_t action_id, uint64_t target)
{
	struct proto_frame frame;
	struct proto_view_command cmd;
	uint8_t msg[sizeof frame + sizeof cmd];

	memset(&frame, 0, sizeof frame);
	memset(&cmd, 0, sizeof cmd);
	memset(msg, 0, sizeof msg);
	frame.magic = PROTO_VIEW_MAGIC;
	frame.version = (uint16_t)PROTO_LAYOUT_VERSION;
	frame.type = PROTO_VIEW_COMMAND;
	frame.nbytes = (uint32_t)sizeof cmd;
	frame.reserved = 0;
	cmd.action.seq = 0;
	cmd.action.actor_id = actor;
	cmd.action.action_id = action_id;
	cmd.action.reserved0 = 0;
	cmd.action.reserved1 = 0;
	cmd.action.x = 0;
	cmd.action.y = 0;
	cmd.action.target_id = target;
	memcpy(msg, &frame, sizeof frame);
	memcpy(msg + sizeof frame, &cmd, sizeof cmd);
	return send_all(fd, msg, sizeof msg);
}

/* Empty frame. The daemon does not answer it. A snapshot that
 * arrives nearby is a map change.
 */
static int send_heartbeat(int fd)
{
	struct proto_frame frame;

	memset(&frame, 0, sizeof frame);
	frame.magic = PROTO_VIEW_MAGIC;
	frame.version = (uint16_t)PROTO_LAYOUT_VERSION;
	frame.type = PROTO_VIEW_HEARTBEAT;
	frame.nbytes = 0;
	frame.reserved = 0;
	return send_all(fd, &frame, sizeof frame);
}

static int64_t mono_ms(void)
{
	struct timespec now;

	if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
		return -1;
	return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

/* The first beat is 60 seconds out, or sooner when HELLO's expiry
 * is closer than that and still in the future. After a beat the
 * next one is 60 seconds later. The HELLO value is not rewritten.
 */
static int64_t heartbeat_deadline(uint64_t expires_unix)
{
	int64_t now;
	time_t wall;

	now = mono_ms();
	if (now < 0)
		return -1;
	wall = time(NULL);
	if (wall > 0 && expires_unix > (uint64_t)wall) {
		uint64_t remain = expires_unix - (uint64_t)wall;

		if (remain <= 60)
			return now;
		if (remain < 120)
			return now + (int64_t)(remain - 60) * 1000;
	}
	return now + GAME_HEARTBEAT_MS;
}

static int render_view(const struct ruleset_client *rules, char *dst, size_t cap,
		       const struct view_image *view, uint64_t account)
{
	if (rules == NULL || rules->draw == NULL)
		return -1;
	return rules->draw(dst, cap, view, account);
}

/* 0 wrote the ruleset's image. -1 the ruleset refused the buffer. */
static int print_map(const struct ruleset_client *rules,
		     const struct view_image *view, uint64_t account)
{
	char image[65536];

	if (render_view(rules, image, sizeof image, view, account) != 0)
		return -1;
	fputs(image, stdout);
	return 0;
}

static int afforded(const struct view_image *view, uint16_t id)
{
	uint32_t i;

	for (i = 0; i < view->action_count; i++) {
		if (view->actions[i] == id)
			return 1;
	}
	return 0;
}

/* Published targets. W is north, D east, S south, A west.
 * The cell on a movement line is that destination. Harvest and
 * deposit follow, one line per published entity: the key, the
 * name or the id, and the cell. AFFORD_CAP is the lines the pane
 * and the pipe keep. This cut is four moves plus one deer and
 * one hall.
 */
enum { MOVE_N = 4, AFFORD_CAP = 6, AFFORD_TEXT = 48 };

struct afford_move {
	uint16_t id;
	const char *compass;
};

static const struct afford_move afford_moves[MOVE_N] = {
	{ PROTO_ACTION_W, "N" },
	{ PROTO_ACTION_D, "E" },
	{ PROTO_ACTION_S, "S" },
	{ PROTO_ACTION_A, "W" }
};

static int is_move(uint16_t id)
{
	int i;

	for (i = 0; i < MOVE_N; i++) {
		if (afford_moves[i].id == id)
			return 1;
	}
	return 0;
}

static const struct view_afford *afford_row(const struct view_image *view, uint16_t id)
{
	uint32_t a;

	for (a = 0; a < view->afford_count; a++) {
		if (view->affords[a].action_id == id)
			return &view->affords[a];
	}
	return NULL;
}

/* Name from the snapshot table, otherwise the entity id. */
static void entity_label(const struct view_image *view, uint64_t id,
			 char *dst, size_t cap)
{
	uint32_t i;

	if (dst == NULL || cap == 0)
		return;
	for (i = 0; i < view->name_count; i++) {
		if (view->names[i].object_id != id || view->names[i].text[0] == '\0')
			continue;
		snprintf(dst, cap, "%s", view->names[i].text);
		return;
	}
	snprintf(dst, cap, "%llu", (unsigned long long)id);
}

static int append_entity_lines(const struct view_image *view, uint16_t id,
			       const char *key, char lines[][AFFORD_TEXT], int cap, int n)
{
	const struct view_afford *row;
	uint16_t t;

	row = afford_row(view, id);
	if (row == NULL)
		return n;
	for (t = 0; t < row->target_count && n < cap; t++) {
		char label[PROTO_VIEW_NAME_MAX + 1];

		entity_label(view, row->targets[t].entity_id, label, sizeof label);
		snprintf(lines[n], AFFORD_TEXT, "%s %s (%d,%d)", key, label,
			 (int)row->targets[t].x, (int)row->targets[t].y);
		n++;
	}
	return n;
}

/* Movement lines in compass order, then harvest, then deposit.
 * 0 means this account's set published nothing.
 */
static int format_affordances(const struct view_image *view,
			      char lines[][AFFORD_TEXT], int cap)
{
	int n = 0;
	int i;

	if (cap < 1)
		return 0;
	for (i = 0; i < MOVE_N && n < cap; i++) {
		const struct view_afford *row;
		uint16_t t;

		row = afford_row(view, afford_moves[i].id);
		if (row == NULL)
			continue;
		for (t = 0; t < row->target_count && n < cap; t++) {
			snprintf(lines[n], AFFORD_TEXT, "%s -> (%d,%d)",
				 afford_moves[i].compass, (int)row->targets[t].x,
				 (int)row->targets[t].y);
			n++;
		}
	}
	n = append_entity_lines(view, (uint16_t)PROTO_ACTION_HARVEST, "h",
				lines, cap, n);
	n = append_entity_lines(view, (uint16_t)PROTO_ACTION_DEPOSIT, "g",
				lines, cap, n);
	return n;
}

static int move_in_set(const struct view_image *view, uint16_t id)
{
	uint32_t i;

	for (i = 0; i < view->afford_count; i++) {
		if (view->affords[i].action_id == id && view->affords[i].target_count > 0)
			return 1;
	}
	return 0;
}

/* A ruleset5 move is sent only when that action has a target.
 * Harvest and deposit are sent only when the set names exactly
 * one entity. Zero targets send nothing.
 */
static int command_allowed(const struct view_image *view, uint16_t id)
{
	if (!afforded(view, id))
		return 0;
	if (id == PROTO_ACTION_HARVEST || id == PROTO_ACTION_DEPOSIT)
		return one_entity(view, id, NULL);
	if (view->ruleset_id == 5u && is_move(id))
		return move_in_set(view, id);
	return 1;
}

/* Clean quit replaces a view failure so a q typed as the peer
 * closes still exits 0. A failure does not replace a quit.
 */
enum {
	STOP_NONE = 0,
	STOP_QUIT = 1,
	STOP_EOF = 2,
	STOP_SIGNAL = 3,
	STOP_FAIL = 4
};

enum { PLAY_QCAP = 8 };

struct play_state {
	pthread_mutex_t mu;
	pthread_cond_t cv;
	int mu_ok;
	int cv_ok;
	pthread_t sig_thread;
	int have_sig;
	atomic_int stop;
	int wake_r;
	int wake_w;
	int fd;
	int *fd_owner;
	uint64_t account;
	uint64_t expires_unix;
	char username[21];
	char gamename[33];
	const struct ruleset_client *rules;
	struct view_image shown;
	char status[32];
	uint64_t tick;
	int resize;
	int suspend;
	int suspend_ready;
	int curses_ready;
	int termios_ready;
	int display_ready;
	int curses_started;
	uint16_t q[PLAY_QCAP];
	int qh;
	int qt;
	int qn;
	struct termios saved_termios;
	int termios_ok;
	sigset_t old_mask;
	int mask_set;
};

/* Non-canonical, one byte at a time, with ISIG left on so Ctrl-C
 * and Ctrl-Z still generate signals. cfmakeraw would clear ISIG.
 */
static void set_play_termios(const struct termios *saved)
{
	struct termios raw;

	raw = *saved;
	raw.c_lflag &= ~(tcflag_t)(ECHO | ECHONL | ICANON);
	raw.c_lflag |= (tcflag_t)ISIG;
	raw.c_cc[VMIN] = 1;
	raw.c_cc[VTIME] = 0;
	tcsetattr(STDIN_FILENO, TCSANOW, &raw);
}

static void wake_net(struct play_state *st)
{
	char byte = 1;

	if (st->wake_w < 0)
		return;
	while (write(st->wake_w, &byte, 1) < 0 && errno == EINTR)
		;
}

static void request_stop(struct play_state *st, int why)
{
	int cur;

	pthread_mutex_lock(&st->mu);
	cur = atomic_load(&st->stop);
	if (why == STOP_FAIL) {
		if (cur == STOP_NONE)
			atomic_store(&st->stop, STOP_FAIL);
	} else if (cur == STOP_NONE || cur == STOP_FAIL) {
		atomic_store(&st->stop, why);
	}
	pthread_cond_broadcast(&st->cv);
	pthread_mutex_unlock(&st->mu);
	wake_net(st);
	if (st->have_sig && !pthread_equal(pthread_self(), st->sig_thread))
		pthread_kill(st->sig_thread, SIGTERM);
}

static void drain_kick(void)
{
	sigset_t pend;
	sigset_t one;
	int sig;

	if (sigpending(&pend) != 0 || !sigismember(&pend, SIGTERM))
		return;
	sigemptyset(&one);
	sigaddset(&one, SIGTERM);
	sigwait(&one, &sig);
}

static void fit_window(void)
{
	struct winsize ws;

	memset(&ws, 0, sizeof ws);
	if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) != 0)
		return;
	if (ws.ws_row == 0 || ws.ws_col == 0)
		return;
	resizeterm((int)ws.ws_row, (int)ws.ws_col);
}

static const char *action_label(uint16_t id, char *tmp, size_t n)
{
	if (id == PROTO_ACTION_RIGHT)
		return "right";
	if (id == PROTO_ACTION_LEFT)
		return "left";
	if (id == PROTO_ACTION_W)
		return "W";
	if (id == PROTO_ACTION_A)
		return "A";
	if (id == PROTO_ACTION_S)
		return "S";
	if (id == PROTO_ACTION_D)
		return "D";
	if (id == PROTO_ACTION_HARVEST)
		return "harvest";
	if (id == PROTO_ACTION_DEPOSIT)
		return "deposit";
	snprintf(tmp, n, "action %u", (unsigned)id);
	return tmp;
}

static const char *result_label(uint16_t code)
{
	if (code == PROTO_RESULT_OK)
		return "ok";
	if (code == PROTO_RESULT_REJECTED)
		return "rejected";
	if (code == PROTO_RESULT_NO_TARGET)
		return "no target";
	if (code == PROTO_RESULT_EMPTY)
		return "empty";
	if (code == PROTO_RESULT_FULL)
		return "full";
	if (code == PROTO_RESULT_NO_ACTOR)
		return "no actor";
	if (code == PROTO_RESULT_OUT_OF_RANGE)
		return "out of range";
	if (code == PROTO_RESULT_NOT_AFFORDED)
		return "not afforded";
	return NULL;
}

static void format_result(char *dst, size_t cap, const struct view_result *row)
{
	char idbuf[32];
	const char *action;
	const char *word;
	int n;

	if (dst == NULL || cap == 0)
		return;
	dst[0] = '\0';
	action = action_label(row->action_id, idbuf, sizeof idbuf);
	word = result_label(row->result_code);
	if (row->result_code == PROTO_RESULT_REJECTED &&
	    row->detail == PROTO_TERRAIN_WATER)
		n = snprintf(dst, cap, "%s rejected water", action);
	else if (row->result_code == PROTO_RESULT_REJECTED &&
		 row->detail == PROTO_TERRAIN_MOUNTAIN)
		n = snprintf(dst, cap, "%s rejected mountain", action);
	else if (row->result_code == PROTO_RESULT_REJECTED && row->detail != 0)
		n = snprintf(dst, cap, "%s rejected %u", action, row->detail);
	else if (word != NULL)
		n = snprintf(dst, cap, "%s %s", action, word);
	else
		n = snprintf(dst, cap, "%s code %u", action, (unsigned)row->result_code);
	if (n < 0)
		dst[0] = '\0';
}

enum { RESULT_ROWS = 4 };

/* Fixed pane to the right of the 12-column map. Title plus the
 * movement, harvest, and deposit lines. The result block is
 * drawn after this pane.
 */
enum { AFFORD_COL = 14, AFFORD_WIDTH = 22, AFFORD_LINES = 7 };

static void write_affordance_text(const struct view_image *view)
{
	char lines[AFFORD_CAP][AFFORD_TEXT];
	int n;
	int i;

	n = format_affordances(view, lines, AFFORD_CAP);
	fputs("affordances\n", stdout);
	if (n == 0) {
		fputs("none\n", stdout);
		return;
	}
	for (i = 0; i < n; i++)
		printf("%s\n", lines[i]);
}

static void paint_affordance_pane(const struct view_image *view, int top, int limit,
				  int cols)
{
	char text[AFFORD_CAP][AFFORD_TEXT];
	int n;
	int i;
	int width;
	int rows;

	if (cols <= AFFORD_COL || top >= limit)
		return;
	width = AFFORD_WIDTH;
	if (AFFORD_COL + width > cols)
		width = cols - AFFORD_COL;
	rows = AFFORD_LINES;
	if (top + rows > limit)
		rows = limit - top;
	if (rows < 1 || width < 1)
		return;
	for (i = 0; i < rows; i++)
		mvhline(top + i, AFFORD_COL, ' ', width);
	attron(A_REVERSE);
	mvaddnstr(top, AFFORD_COL, " Affordances", width);
	attroff(A_REVERSE);
	if (rows < 2)
		return;
	n = format_affordances(view, text, AFFORD_CAP);
	if (n == 0) {
		mvaddnstr(top + 1, AFFORD_COL + 1, "none", width - 1);
		return;
	}
	for (i = 0; i < n && i + 1 < rows; i++)
		mvaddnstr(top + 1 + i, AFFORD_COL + 1, text[i], width - 1);
}

static void paint_lines(const char *image, int row, int row_end, int cols)
{
	const char *line = image;

	while (row < row_end && line != NULL && *line != '\0') {
		const char *nl = strchr(line, '\n');
		int n;

		if (nl == NULL) {
			mvaddnstr(row, 0, line, cols);
			break;
		}
		n = (int)(nl - line);
		if (n > cols)
			n = cols;
		mvaddnstr(row, 0, line, n);
		line = nl + 1;
		row++;
	}
}

static void draw_curses(const struct play_state *st,
			const struct view_image *view, const char *status)
{
	char image[65536];
	char top[128];
	char linebuf[96];
	int cols;
	int lines;
	int row_end;

	if (render_view(st->rules, image, sizeof image, view, st->account) != 0)
		return;
	cols = COLS;
	lines = LINES;
	if (cols < 1 || lines < 1)
		return;
	erase();
	if (view->ruleset_id == 5u) {
		snprintf(top, sizeof top, " %s  %s  tick %llu", st->username,
			 st->gamename, (unsigned long long)view->sim_tick);
	} else {
		snprintf(top, sizeof top, " %s  %s", st->username, st->gamename);
	}
	attron(A_REVERSE);
	mvhline(0, 0, ' ', cols);
	mvaddnstr(0, 0, top, cols);
	attroff(A_REVERSE);
	row_end = lines - 1;
	if (view->ruleset_id == 5u && lines >= 8) {
		int cargo_row = lines - 2;
		int result_top = cargo_row - RESULT_ROWS;
		uint32_t slots = (uint32_t)RESULT_ROWS - 1u;
		uint32_t start = 0;
		uint32_t i;
		int row;

		if (view->result_count > slots)
			start = view->result_count - slots;
		paint_lines(image, 1, result_top, cols);
		paint_affordance_pane(view, 1, result_top, cols);
		attron(A_REVERSE);
		for (row = result_top; row < cargo_row; row++)
			mvhline(row, 0, ' ', cols);
		mvaddnstr(result_top, 0, " results", cols);
		attroff(A_REVERSE);
		row = result_top + 1;
		for (i = start; i < view->result_count && row < cargo_row; i++) {
			format_result(linebuf, sizeof linebuf, &view->results[i]);
			mvaddnstr(row, 1, linebuf, cols > 1 ? cols - 1 : cols);
			row++;
		}
		snprintf(linebuf, sizeof linebuf, " cargo: %s",
			 view->holding_cargo ? "holding" : "empty");
		mvaddnstr(cargo_row, 0, linebuf, cols);
	} else {
		paint_lines(image, 1, row_end, cols);
		if (view->ruleset_id == 5u)
			paint_affordance_pane(view, 1, row_end, cols);
	}
	if (lines > 1) {
		mvhline(lines - 1, 0, ' ', cols);
		mvaddnstr(lines - 1, 0, ">", cols);
		if (status != NULL && status[0] != '\0' && cols > 2)
			mvaddnstr(lines - 1, 2, status, cols - 2);
	}
	refresh();
}

/* The text map is what a redirected stdout still shows. A terminal
 * uses the same characters inside ncurses.
 */
/* Pipe form of the ruleset5 screen. The same words as the curses
 * regions: the tick, the affordance lines, the result lines, and
 * whether cargo is held. 0 wrote them. -1 the map refused the buffer.
 */
static int write_ruleset5_text(const struct ruleset_client *rules,
			       const struct view_image *view, uint64_t account,
			       const char *status)
{
	uint32_t i;

	printf("tick %llu\n", (unsigned long long)view->sim_tick);
	if (status != NULL && status[0] != '\0')
		printf("%s\n", status);
	if (print_map(rules, view, account) != 0)
		return -1;
	write_affordance_text(view);
	fputs("results\n", stdout);
	for (i = 0; i < view->result_count; i++) {
		char line[96];

		format_result(line, sizeof line, &view->results[i]);
		printf("%s\n", line);
	}
	printf("cargo: %s\n", view->holding_cargo ? "holding" : "empty");
	return 0;
}

static void draw_text(const struct ruleset_client *rules,
		      const struct view_image *view, uint64_t account,
		      const char *status, int *text_first)
{
	if (view->ruleset_id == 5u) {
		if (!*text_first)
			printf("\n");
		write_ruleset5_text(rules, view, account, status);
	} else if (status != NULL && status[0] != '\0') {
		printf("%s\n\n", status);
		print_map(rules, view, account);
	} else {
		if (!*text_first)
			printf("\n");
		print_map(rules, view, account);
	}
	fflush(stdout);
	fputs("> ", stderr);
	fflush(stderr);
	*text_first = 0;
}

static void display_suspend(struct play_state *st, int curses_up)
{
	if (curses_up)
		endwin();
	if (st->termios_ok)
		tcsetattr(STDIN_FILENO, TCSANOW, &st->saved_termios);
	pthread_mutex_lock(&st->mu);
	st->suspend_ready = 1;
	pthread_cond_broadcast(&st->cv);
	while (st->suspend && atomic_load(&st->stop) == STOP_NONE)
		pthread_cond_wait(&st->cv, &st->mu);
	pthread_mutex_unlock(&st->mu);
	if (atomic_load(&st->stop) != STOP_NONE)
		return;
	if (curses_up) {
		reset_prog_mode();
		set_play_termios(&st->saved_termios);
	} else if (st->termios_ok) {
		set_play_termios(&st->saved_termios);
	}
}

static void *display_main(void *arg)
{
	struct play_state *st = arg;
	struct view_image snap;
	char status[32];
	uint64_t seen = 0;
	int text = !isatty(STDOUT_FILENO);
	int curses_up = 0;
	int text_first = 1;
	int ready_sent = 0;

	memset(&snap, 0, sizeof snap);
	memset(status, 0, sizeof status);
	if (!text) {
		if (initscr() == NULL) {
			text = 1;
		} else {
			cbreak();
			noecho();
			keypad(stdscr, TRUE);
			curs_set(0);
			curses_up = 1;
			st->curses_started = 1;
		}
	}
	pthread_mutex_lock(&st->mu);
	st->curses_ready = 1;
	pthread_cond_broadcast(&st->cv);
	while (!st->termios_ready && atomic_load(&st->stop) == STOP_NONE)
		pthread_cond_wait(&st->cv, &st->mu);
	pthread_mutex_unlock(&st->mu);

	while (atomic_load(&st->stop) == STOP_NONE) {
		int do_draw = 0;
		int resize = 0;
		int suspend = 0;

		pthread_mutex_lock(&st->mu);
		while (atomic_load(&st->stop) == STOP_NONE && !st->resize &&
		       !st->suspend && st->tick == seen)
			pthread_cond_wait(&st->cv, &st->mu);
		if (atomic_load(&st->stop) != STOP_NONE) {
			pthread_mutex_unlock(&st->mu);
			break;
		}
		suspend = st->suspend;
		resize = st->resize;
		st->resize = 0;
		snap = st->shown;
		memcpy(status, st->status, sizeof status);
		if (st->tick != seen) {
			seen = st->tick;
			do_draw = 1;
		}
		pthread_mutex_unlock(&st->mu);
		if (suspend) {
			display_suspend(st, curses_up);
			if (atomic_load(&st->stop) != STOP_NONE)
				break;
			seen = 0;
			continue;
		}
		if (resize && curses_up)
			fit_window();
		if (curses_up && (do_draw || resize))
			draw_curses(st, &snap, status);
		else if (!curses_up && do_draw)
			draw_text(st->rules, &snap, st->account, status,
				  &text_first);
		if (!ready_sent) {
			pthread_mutex_lock(&st->mu);
			st->display_ready = 1;
			pthread_cond_broadcast(&st->cv);
			pthread_mutex_unlock(&st->mu);
			ready_sent = 1;
		}
	}
	/* The peer can close before the first wait returns. The map
	 * still belongs on the screen, and on a redirected stdout.
	 */
	if (!ready_sent) {
		pthread_mutex_lock(&st->mu);
		snap = st->shown;
		memcpy(status, st->status, sizeof status);
		pthread_mutex_unlock(&st->mu);
		if (curses_up)
			draw_curses(st, &snap, status);
		else
			draw_text(st->rules, &snap, st->account, status,
				  &text_first);
	}
	if (curses_up)
		endwin();
	pthread_mutex_lock(&st->mu);
	st->curses_ready = 1;
	st->termios_ready = 1;
	st->display_ready = 1;
	pthread_cond_broadcast(&st->cv);
	pthread_mutex_unlock(&st->mu);
	return NULL;
}

/* 1 the thread should leave. 0 keep reading. A q replaces a
 * failure already stored, so a quit typed as the peer closes
 * still exits 0.
 */
static int handle_byte(struct play_state *st, unsigned char c)
{
	uint16_t id = 0;
	int queued = 0;

	if (c == 'q' || c == 'Q') {
		request_stop(st, STOP_QUIT);
		return 1;
	}
	if (st->rules == NULL || st->rules->map_key == NULL ||
	    !st->rules->map_key(c, &id))
		return 0;
	pthread_mutex_lock(&st->mu);
	if (command_allowed(&st->shown, id) && st->qn < PLAY_QCAP) {
		st->q[st->qt] = id;
		st->qt = (st->qt + 1) % PLAY_QCAP;
		st->qn++;
		queued = 1;
	}
	pthread_mutex_unlock(&st->mu);
	if (queued)
		wake_net(st);
	return 0;
}

/* Bytes already sitting in the terminal, without waiting. 1 means
 * the input thread should exit.
 */
static int drain_keys(struct play_state *st)
{
	for (;;) {
		struct pollfd pfd;
		unsigned char c;
		ssize_t n;
		int rc;

		pfd.fd = STDIN_FILENO;
		pfd.events = POLLIN;
		pfd.revents = 0;
		rc = poll(&pfd, 1, 0);
		if (rc < 0) {
			if (errno == EINTR)
				continue;
			request_stop(st, STOP_FAIL);
			return 1;
		}
		if (rc == 0)
			return 0;
		if (!(pfd.revents & POLLIN)) {
			if (pfd.revents & POLLHUP)
				request_stop(st, STOP_EOF);
			return 1;
		}
		n = read(STDIN_FILENO, &c, 1);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			request_stop(st, STOP_FAIL);
			return 1;
		}
		if (n == 0) {
			request_stop(st, STOP_EOF);
			return 1;
		}
		if (handle_byte(st, c))
			return 1;
	}
}

static void *input_main(void *arg)
{
	struct play_state *st = arg;

	pthread_mutex_lock(&st->mu);
	while (!st->curses_ready && atomic_load(&st->stop) == STOP_NONE)
		pthread_cond_wait(&st->cv, &st->mu);
	pthread_mutex_unlock(&st->mu);
	if (st->termios_ok)
		set_play_termios(&st->saved_termios);
	pthread_mutex_lock(&st->mu);
	st->termios_ready = 1;
	pthread_cond_broadcast(&st->cv);
	while (!st->display_ready && atomic_load(&st->stop) == STOP_NONE)
		pthread_cond_wait(&st->cv, &st->mu);
	pthread_mutex_unlock(&st->mu);
	if (drain_keys(st))
		goto done;

	while (atomic_load(&st->stop) == STOP_NONE) {
		struct pollfd pfd;
		unsigned char c;
		ssize_t n;
		int rc;

		pfd.fd = STDIN_FILENO;
		pfd.events = POLLIN;
		pfd.revents = 0;
		rc = poll(&pfd, 1, 100);
		if (rc < 0) {
			if (errno == EINTR)
				continue;
			request_stop(st, STOP_FAIL);
			break;
		}
		if (rc > 0 && (pfd.revents & POLLIN)) {
			n = read(STDIN_FILENO, &c, 1);
			if (n < 0) {
				if (errno == EINTR)
					continue;
				request_stop(st, STOP_FAIL);
				break;
			}
			if (n == 0) {
				request_stop(st, STOP_EOF);
				break;
			}
			if (handle_byte(st, c))
				break;
			continue;
		}
		if (atomic_load(&st->stop) != STOP_NONE)
			break;
		if (rc == 0)
			continue;
		if (pfd.revents & (POLLERR | POLLNVAL)) {
			request_stop(st, STOP_FAIL);
			break;
		}
		if (pfd.revents & POLLHUP) {
			request_stop(st, STOP_EOF);
			break;
		}
	}
	drain_keys(st);
done:
	pthread_mutex_lock(&st->mu);
	st->termios_ready = 1;
	st->display_ready = 1;
	pthread_cond_broadcast(&st->cv);
	pthread_mutex_unlock(&st->mu);
	return NULL;
}

static void drain_wake(int fd)
{
	char sink[64];

	for (;;) {
		ssize_t n = read(fd, sink, sizeof sink);

		if (n < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (n == 0)
			break;
	}
}

static void copy_notes(struct view_image *dst, const struct view_image *src)
{
	uint32_t n = src->result_count;

	if (n > VIEW_RESULT_CAP)
		n = VIEW_RESULT_CAP;
	memcpy(dst->results, src->results, (size_t)n * sizeof dst->results[0]);
	dst->result_count = n;
	dst->holding_cargo = src->holding_cargo;
}

static void publish_view(struct play_state *st, const struct view_image *live,
			 int got)
{
	pthread_mutex_lock(&st->mu);
	if (got == 1) {
		st->shown = *live;
		st->status[0] = '\0';
	} else if (got == 2) {
		copy_notes(&st->shown, live);
		snprintf(st->status, sizeof st->status, "command refused");
	} else {
		copy_notes(&st->shown, live);
	}
	st->tick++;
	pthread_cond_signal(&st->cv);
	pthread_mutex_unlock(&st->mu);
}

static void close_play_fd(struct play_state *st)
{
	if (st->fd < 0)
		return;
	close(st->fd);
	st->fd = -1;
	if (st->fd_owner != NULL)
		*st->fd_owner = -1;
}

/* The socket, COMMAND frames, and HEARTBEAT frames belong to this
 * thread. A snapshot is published only when take_snapshot kept it.
 */
static void *network_main(void *arg)
{
	struct play_state *st = arg;
	struct view_image live;
	int64_t next_hb;

	live = st->shown;
	next_hb = heartbeat_deadline(st->expires_unix);
	if (next_hb < 0) {
		request_stop(st, STOP_FAIL);
		close_play_fd(st);
		return NULL;
	}
	while (atomic_load(&st->stop) == STOP_NONE) {
		struct pollfd pfd[2];
		int64_t now;
		int64_t left;
		int wait_ms;
		int rc;
		uint16_t cmd = 0;
		int have_cmd = 0;

		now = mono_ms();
		if (now < 0) {
			request_stop(st, STOP_FAIL);
			break;
		}
		if (now >= next_hb) {
			if (send_heartbeat(st->fd) != 0) {
				request_stop(st, STOP_FAIL);
				break;
			}
			next_hb = now + GAME_HEARTBEAT_MS;
			continue;
		}
		pthread_mutex_lock(&st->mu);
		if (st->qn > 0) {
			cmd = st->q[st->qh];
			st->qh = (st->qh + 1) % PLAY_QCAP;
			st->qn--;
			have_cmd = 1;
		}
		pthread_mutex_unlock(&st->mu);
		if (have_cmd) {
			uint64_t target = command_target(&live, cmd);

			if (command_allowed(&live, cmd) &&
			    send_command(st->fd, st->account, cmd, target) != 0) {
				request_stop(st, STOP_FAIL);
				break;
			}
			continue;
		}
		left = next_hb - now;
		if (left > 200)
			left = 200;
		if (left < 1)
			left = 1;
		wait_ms = (int)left;
		pfd[0].fd = st->fd;
		pfd[0].events = POLLIN;
		pfd[0].revents = 0;
		pfd[1].fd = st->wake_r;
		pfd[1].events = POLLIN;
		pfd[1].revents = 0;
		rc = poll(pfd, 2, wait_ms);
		if (atomic_load(&st->stop) != STOP_NONE)
			break;
		if (rc < 0) {
			if (errno == EINTR)
				continue;
			request_stop(st, STOP_FAIL);
			break;
		}
		if (rc == 0)
			continue;
		if (pfd[1].revents & POLLIN)
			drain_wake(st->wake_r);
		if (pfd[0].revents & (POLLERR | POLLNVAL)) {
			request_stop(st, STOP_FAIL);
			break;
		}
		if (pfd[0].revents & (POLLIN | POLLHUP)) {
			int got = take_frame(st->fd, &live, st->account);
			int noted = 0;

			if (got < 0) {
				request_stop(st, STOP_FAIL);
				break;
			}
			/* A tick's results sit in front of its snapshot.
			 * Read what is already buffered and draw once.
			 */
			while (got == 3) {
				struct pollfd more;

				noted = 1;
				more.fd = st->fd;
				more.events = POLLIN;
				more.revents = 0;
				rc = poll(&more, 1, 50);
				if (rc < 0) {
					if (errno == EINTR)
						continue;
					request_stop(st, STOP_FAIL);
					got = -1;
					break;
				}
				if (rc == 0 || !(more.revents & POLLIN))
					break;
				if (more.revents & (POLLERR | POLLNVAL)) {
					request_stop(st, STOP_FAIL);
					got = -1;
					break;
				}
				got = take_frame(st->fd, &live, st->account);
				if (got < 0) {
					request_stop(st, STOP_FAIL);
					break;
				}
			}
			if (got < 0)
				break;
			if (got == 0) {
				if (noted)
					publish_view(st, &live, 3);
				continue;
			}
			publish_view(st, &live, got);
		}
	}
	close_play_fd(st);
	return NULL;
}

static void handle_tstp(struct play_state *st)
{
	sigset_t tstp;

	pthread_mutex_lock(&st->mu);
	if (atomic_load(&st->stop) != STOP_NONE) {
		pthread_mutex_unlock(&st->mu);
		return;
	}
	st->suspend = 1;
	st->suspend_ready = 0;
	pthread_cond_broadcast(&st->cv);
	while (!st->suspend_ready && atomic_load(&st->stop) == STOP_NONE)
		pthread_cond_wait(&st->cv, &st->mu);
	pthread_mutex_unlock(&st->mu);
	if (atomic_load(&st->stop) != STOP_NONE)
		return;
	sigemptyset(&tstp);
	sigaddset(&tstp, SIGTSTP);
	pthread_sigmask(SIG_UNBLOCK, &tstp, NULL);
	raise(SIGTSTP);
	pthread_sigmask(SIG_BLOCK, &tstp, NULL);
	if (st->termios_ok)
		set_play_termios(&st->saved_termios);
	pthread_mutex_lock(&st->mu);
	st->suspend = 0;
	st->resize = 1;
	pthread_cond_broadcast(&st->cv);
	pthread_mutex_unlock(&st->mu);
}

static void *signal_main(void *arg)
{
	struct play_state *st = arg;
	sigset_t set;

	sigemptyset(&set);
	sigaddset(&set, SIGINT);
	sigaddset(&set, SIGTERM);
	sigaddset(&set, SIGHUP);
	sigaddset(&set, SIGWINCH);
	sigaddset(&set, SIGTSTP);
	while (atomic_load(&st->stop) == STOP_NONE) {
		int sig = 0;

		if (sigwait(&set, &sig) != 0) {
			request_stop(st, STOP_FAIL);
			break;
		}
		if (atomic_load(&st->stop) != STOP_NONE)
			break;
		if (sig == SIGWINCH) {
			pthread_mutex_lock(&st->mu);
			st->resize = 1;
			pthread_cond_signal(&st->cv);
			pthread_mutex_unlock(&st->mu);
			continue;
		}
		if (sig == SIGTSTP) {
			handle_tstp(st);
			continue;
		}
		request_stop(st, STOP_SIGNAL);
		break;
	}
	drain_kick();
	return NULL;
}

static void play_state_finish(struct play_state *st)
{
	if (st == NULL)
		return;
	if (st->curses_started && !isendwin())
		endwin();
	if (st->termios_ok)
		tcsetattr(STDIN_FILENO, TCSANOW, &st->saved_termios);
	if (st->mask_set)
		pthread_sigmask(SIG_SETMASK, &st->old_mask, NULL);
	if (st->wake_r >= 0)
		close(st->wake_r);
	if (st->wake_w >= 0)
		close(st->wake_w);
	if (st->cv_ok)
		pthread_cond_destroy(&st->cv);
	if (st->mu_ok)
		pthread_mutex_destroy(&st->mu);
	free(st);
}

/* 0 the player quit or stdin is not a terminal. -1 the view failed.
 * Login has already applied the first snapshot. A terminal then
 * starts the signal, display, input, and network threads. A
 * redirected stdout keeps the text map; a terminal draws it with
 * ncurses. Silence is a quiet world, not a failed command.
 */
static int play(int *fd_io, uint64_t account, uint64_t expires_unix,
		const struct view_image *view, const char *username,
		const char *gamename)
{
	const struct ruleset_client *rules;
	struct play_state *st;
	pthread_t sig_thread;
	pthread_t disp_thread;
	pthread_t input_thread;
	pthread_t net_thread;
	sigset_t block;
	int wake[2];
	int have_sig = 0;
	int have_disp = 0;
	int have_input = 0;
	int have_net = 0;
	int started = 0;
	int why;
	int rc;

	rules = ruleset_for_id(view->ruleset_id);
	if (rules == NULL || rules->draw == NULL || rules->map_key == NULL)
		return -1;
	if (!isatty(STDIN_FILENO)) {
		if (view->ruleset_id == 5u) {
			if (write_ruleset5_text(rules, view, account, NULL) != 0)
				return -1;
		} else if (print_map(rules, view, account) != 0) {
			return -1;
		}
		fflush(stdout);
		return 0;
	}
	st = calloc(1, sizeof *st);
	if (st == NULL)
		return -1;
	st->wake_r = -1;
	st->wake_w = -1;
	st->fd = *fd_io;
	st->fd_owner = fd_io;
	st->account = account;
	st->expires_unix = expires_unix;
	st->shown = *view;
	st->rules = rules;
	st->tick = 1;
	atomic_init(&st->stop, STOP_NONE);
	if (username == NULL)
		username = "";
	if (gamename == NULL)
		gamename = "";
	snprintf(st->username, sizeof st->username, "%s", username);
	snprintf(st->gamename, sizeof st->gamename, "%s", gamename);
	if (pthread_mutex_init(&st->mu, NULL) != 0) {
		free(st);
		return -1;
	}
	st->mu_ok = 1;
	if (pthread_cond_init(&st->cv, NULL) != 0) {
		play_state_finish(st);
		return -1;
	}
	st->cv_ok = 1;
	if (pipe2(wake, O_CLOEXEC | O_NONBLOCK) != 0) {
		play_state_finish(st);
		return -1;
	}
	st->wake_r = wake[0];
	st->wake_w = wake[1];
	if (tcgetattr(STDIN_FILENO, &st->saved_termios) != 0) {
		play_state_finish(st);
		return -1;
	}
	st->termios_ok = 1;
	sigemptyset(&block);
	sigaddset(&block, SIGINT);
	sigaddset(&block, SIGTERM);
	sigaddset(&block, SIGHUP);
	sigaddset(&block, SIGWINCH);
	sigaddset(&block, SIGTSTP);
	if (pthread_sigmask(SIG_BLOCK, &block, &st->old_mask) != 0) {
		play_state_finish(st);
		return -1;
	}
	st->mask_set = 1;
	if (pthread_create(&sig_thread, NULL, signal_main, st) == 0) {
		st->sig_thread = sig_thread;
		st->have_sig = 1;
		have_sig = 1;
		if (pthread_create(&disp_thread, NULL, display_main, st) == 0) {
			have_disp = 1;
			if (pthread_create(&input_thread, NULL, input_main,
					   st) == 0) {
				have_input = 1;
				if (pthread_create(&net_thread, NULL,
						   network_main, st) == 0) {
					have_net = 1;
					started = 1;
				}
			}
		}
	}
	if (!started)
		request_stop(st, STOP_FAIL);
	if (have_input)
		pthread_join(input_thread, NULL);
	if (have_net)
		pthread_join(net_thread, NULL);
	if (have_disp)
		pthread_join(disp_thread, NULL);
	if (have_sig)
		pthread_join(sig_thread, NULL);
	why = atomic_load(&st->stop);
	if (started && why == STOP_QUIT) {
		rc = 0;
	} else if (started && (why == STOP_EOF || why == STOP_SIGNAL)) {
		rc = 0;
	} else {
		rc = -1;
	}
	play_state_finish(st);
	if (rc == 0 && why == STOP_QUIT) {
		printf("end program\n");
		fflush(stdout);
	}
	return rc;
}

static int password_text_ok(const char *text)
{
	size_t n;
	size_t i;

	if (text == NULL)
		return 0;
	n = strlen(text);
	if (n < 1 || n > 20)
		return 0;
	for (i = 0; i < n; i++) {
		if (text[i] == '\n' || text[i] == '\r')
			return 0;
	}
	return 1;
}

int main(int argc, char **argv)
{
	const char *origin_text = NULL;
	const char *username = NULL;
	const char *game_name = NULL;
	struct web_origin origin;
	struct listed_game *rows = NULL;
	char home[PATH_MAX];
	char password[21];
	char username_buf[21];
	char shown_user[21];
	char shown_game[33];
	char game_host[256];
	uint8_t key[PROTO_TOKEN_BYTES];
	struct client_session session;
	struct view_image view;
	uint64_t catalog_id = 0;
	uint16_t game_port = 0;
	int have_password = 0;
	int password_bad = 0;
	int status;
	int secret;
	int i;
	int tty;
	size_t password_len = 0;
	size_t list_n = 0;

	memset(password, 0, sizeof password);
	memset(username_buf, 0, sizeof username_buf);
	memset(key, 0, sizeof key);
	memset(game_host, 0, sizeof game_host);
	memset(&origin, 0, sizeof origin);
	keep_stdio();
	if (geteuid() == 0) {
		fprintf(stderr, "game: refusing to run as root\n");
		explicit_bzero(password, sizeof password);
		explicit_bzero(key, sizeof key);
		return 1;
	}
	for (i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--help") == 0) {
			fputs(usage_text, stdout);
			explicit_bzero(password, sizeof password);
			explicit_bzero(key, sizeof key);
			return 0;
		}
		if (strcmp(argv[i], "--version") == 0) {
			printf("game\n");
			explicit_bzero(password, sizeof password);
			explicit_bzero(key, sizeof key);
			return 0;
		}
		if (strcmp(argv[i], "--") == 0) {
			if (i + 1 != argc) {
				write_usage(stderr);
				explicit_bzero(password, sizeof password);
				explicit_bzero(key, sizeof key);
				return 2;
			}
			break;
		}
		if (strcmp(argv[i], "--web") == 0 ||
		    strcmp(argv[i], "--username") == 0 ||
		    strcmp(argv[i], "--password") == 0 ||
		    strcmp(argv[i], "--game") == 0) {
			char *arg;
			size_t arg_n;

			if (i + 1 >= argc || argv[i + 1][0] == '\0') {
				write_usage(stderr);
				explicit_bzero(password, sizeof password);
				explicit_bzero(key, sizeof key);
				return 2;
			}
			arg = argv[++i];
			if (strcmp(argv[i - 1], "--web") == 0) {
				origin_text = arg;
				continue;
			}
			if (strcmp(argv[i - 1], "--username") == 0) {
				username = arg;
				continue;
			}
			if (strcmp(argv[i - 1], "--game") == 0) {
				game_name = arg;
				continue;
			}
			arg_n = strlen(arg);
			explicit_bzero(password, sizeof password);
			password_len = 0;
			have_password = 0;
			if (password_text_ok(arg)) {
				memcpy(password, arg, arg_n);
				password[arg_n] = '\0';
				password_len = arg_n;
				have_password = 1;
				password_bad = 0;
			} else {
				password_bad = 1;
			}
			explicit_bzero(arg, arg_n);
			continue;
		}
		write_usage(stderr);
		explicit_bzero(password, sizeof password);
		explicit_bzero(key, sizeof key);
		return 2;
	}
	tty = isatty(STDIN_FILENO);
	if (password_bad ||
	    (origin_text != NULL && parse_origin(origin_text, &origin) != 0) ||
	    (username != NULL && !valid_username(username)) ||
	    (game_name != NULL &&
	     !valid_game_name(game_name, strlen(game_name))) ||
	    (!tty && (origin_text == NULL || username == NULL ||
		      !have_password || game_name == NULL))) {
		write_usage(stderr);
		explicit_bzero(password, sizeof password);
		explicit_bzero(key, sizeof key);
		return 2;
	}
	if (resolve_home(home, sizeof home) != 0) {
		explicit_bzero(password, sizeof password);
		explicit_bzero(key, sizeof key);
		return 1;
	}
	if (origin_text == NULL && prompt_origin(&origin) != 0) {
		explicit_bzero(password, sizeof password);
		explicit_bzero(username_buf, sizeof username_buf);
		explicit_bzero(key, sizeof key);
		return 1;
	}
	if (username == NULL) {
		if (prompt_user(username_buf) != 0) {
			explicit_bzero(password, sizeof password);
			explicit_bzero(username_buf, sizeof username_buf);
			explicit_bzero(key, sizeof key);
			return 1;
		}
		username = username_buf;
	}
	if (!have_password) {
		secret = prompt_secret(password, &password_len);
		if (secret != 0) {
			explicit_bzero(password, sizeof password);
			explicit_bzero(username_buf, sizeof username_buf);
			explicit_bzero(key, sizeof key);
			return secret < 0 ? 1 : 0;
		}
	}
	rows = calloc(LIST_MAX, sizeof *rows);
	if (rows == NULL)
		fprintf(stderr, "game: join failed\n");
	if (rows == NULL ||
	    fetch_list(&origin, username, password, password_len, rows, LIST_MAX,
		       &list_n) != 0 ||
	    (game_name != NULL
	     ? choose_named(rows, list_n, game_name, &catalog_id)
	     : prompt_pick(rows, list_n, &catalog_id)) != 0 ||
	    fetch_join(&origin, username, catalog_id, password, password_len,
		       key, game_host, sizeof game_host, &game_port) != 0) {
		free(rows);
		explicit_bzero(password, sizeof password);
		explicit_bzero(username_buf, sizeof username_buf);
		explicit_bzero(key, sizeof key);
		return 1;
	}
	memset(shown_user, 0, sizeof shown_user);
	memset(shown_game, 0, sizeof shown_game);
	if (username != NULL)
		snprintf(shown_user, sizeof shown_user, "%s", username);
	if (rows != NULL) {
		size_t gi;

		for (gi = 0; gi < list_n; gi++) {
			if (rows[gi].id == catalog_id) {
				snprintf(shown_game, sizeof shown_game, "%s",
					 rows[gi].name);
				break;
			}
		}
	}
	free(rows);
	explicit_bzero(username_buf, sizeof username_buf);
	status = client_session_open(&session, game_host, game_port, key, home);
	explicit_bzero(key, sizeof key);
	explicit_bzero(password, sizeof password);
	if (status == CLIENT_SESSION_REFUSED) {
		fprintf(stderr, "login refused\n");
		return 1;
	}
	if (status != CLIENT_SESSION_OK) {
		fprintf(stderr, "game: login failed\n");
		return 1;
	}
	printf("account %llu game %llu\n",
	       (unsigned long long)session.account_id,
	       (unsigned long long)session.game_id);
	fprintf(stderr, "account %llu\n",
		(unsigned long long)session.account_id);
	fflush(stdout);
	fflush(stderr);
	if (read_view(session.fd, &view, session.account_id) != 0 ||
	    play(&session.fd, session.account_id, session.expires_unix,
		 &view, shown_user, shown_game) != 0) {
		fprintf(stderr, "game: view failed\n");
		client_session_close(&session);
		return 1;
	}
	client_session_close(&session);
	return 0;
}
