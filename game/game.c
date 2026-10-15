/* Lab login.
 *
 * The website checks the password and returns the game list and the
 * key. A missing origin, username, or password is one line from the
 * terminal. The password is shown as asterisks. Without --game the
 * person picks a line from POST /games.php. The join response is
 * three text lines, not a proto_frame. The game port is still the
 * session library: LGN1, then the daemon's view HELLO. A game name
 * is not placed on that frame. After the account line this process
 * reads the first snapshot and its action list and prints the text
 * map. Later snapshots arrive when the map generation changes. A
 * snapshot is applied only when its generation is newer. On a
 * terminal, l and r send RIGHT or LEFT when that id is in the latest
 * action list. q prints "end program" and exits. A heartbeat goes
 * out on its own; a move does not refresh the server expiry.
 */

#include "session/session.h"
#include "login/login.h"
#include "view/view.h"
#include "queue/queue.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netdb.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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

/* Right and left are the only commands this text client sends.
 * ENTER and LEAVE are the daemon's. A heartbeat is not a command.
 * The server drops a connection that has been silent for 600 seconds,
 * and a move does not move that deadline. 60 seconds is inside it.
 */
enum {
	GAME_ACTION_RIGHT = 1,
	GAME_ACTION_LEFT = 2,
	GAME_HEARTBEAT_MS = 60000
};

struct view_image {
	struct proto_map_cell cells[PROTO_VIEW_MAX_CELLS];
	struct proto_map_object objects[PROTO_VIEW_MAX_OBJECTS];
	uint16_t actions[PROTO_VIEW_MAX_ACTIONS];
	uint32_t cell_count;
	uint32_t object_count;
	uint32_t action_count;
	uint64_t generation;
	int have_generation;
};

/* A player body is PROTO_PLAYER_OBJECT_BASE plus the account.
 * Scenery ids from a map file stay below that base.
 */
static int is_body(const struct proto_map_object *obj)
{
	return obj->object_id >= PROTO_PLAYER_OBJECT_BASE;
}

static uint64_t body_id(uint64_t account)
{
	if (account == 0 || account >= PROTO_PLAYER_OBJECT_BASE)
		return 0;
	return PROTO_PLAYER_OBJECT_BASE + account;
}

/* A drawn cell is one digit wide. A body may share a cell. A wider
 * scenery id or coordinate is refused.
 */
static int view_fits(const struct view_image *view)
{
	uint32_t i;
	uint32_t j;

	for (i = 0; i < view->cell_count; i++) {
		if (view->cells[i].x < 0 || view->cells[i].x > 9 ||
		    view->cells[i].y < 0 || view->cells[i].y > 9 ||
		    view->cells[i].material_id > 9)
			return 0;
	}
	for (i = 0; i < view->object_count; i++) {
		if (view->objects[i].x < 0 || view->objects[i].x > 9 ||
		    view->objects[i].y < 0 || view->objects[i].y > 9)
			return 0;
		if (is_body(&view->objects[i]))
			continue;
		if (view->objects[i].object_id > 9)
			return 0;
		for (j = 0; j < i; j++) {
			if (is_body(&view->objects[j]))
				continue;
			if (view->objects[i].x == view->objects[j].x &&
			    view->objects[i].y == view->objects[j].y)
				return 0;
		}
	}
	return 1;
}

/* Cells, objects, then the action list. 0 stored a drawable view.
 * -1 is a bad view, including an id or coordinate past one digit.
 * The action ids are consumed even when this generation is not applied.
 */
static int read_snapshot_body(int fd, const struct proto_view_snapshot *snap,
			      struct view_image *view)
{
	struct proto_view_actions acts;
	size_t id_bytes;
	size_t pad;
	uint16_t ignore;

	memset(view, 0, sizeof *view);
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
	if (!view_fits(view))
		return -1;
	return 0;
}

/* 1 the generation was newer and is now stored. 0 the frame was
 * older or the same and was discarded. -1 is a bad frame.
 */
static int take_snapshot(int fd, const struct proto_view_snapshot *snap,
			 struct view_image *live)
{
	struct view_image next;

	if (read_snapshot_body(fd, snap, &next) != 0)
		return -1;
	if (live->have_generation && snap->generation <= live->generation)
		return 0;
	*live = next;
	live->have_generation = 1;
	return 1;
}

/* 1 applied a newer snapshot. 2 is REJECT NOT_ALLOWED.
 * 0 is a snapshot that was not newer. -1 closes the view:
 * a short read, a bad frame, or a rejection that drops the socket.
 */
static int take_frame(int fd, struct view_image *view)
{
	struct proto_frame frame;
	struct proto_view_snapshot snap;
	struct proto_view_rejection rej;

	memset(&frame, 0, sizeof frame);
	if (view_read(fd, &frame, sizeof frame) != 0)
		return -1;
	if (frame.magic != PROTO_VIEW_MAGIC ||
	    frame.version != (uint16_t)PROTO_LAYOUT_VERSION ||
	    frame.reserved != 0)
		return -1;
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
	return take_snapshot(fd, &snap, view);
}

static int read_view(int fd, struct view_image *view)
{
	if (take_frame(fd, view) != 1)
		return -1;
	return 0;
}

static int send_command(int fd, uint64_t actor, uint16_t action_id)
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
	cmd.action.target_id = 1;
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

/* Scenery on this cell, as one digit. -1 when the cell has none. */
static int scenery_digit(const struct view_image *view, int32_t x, int32_t y)
{
	uint32_t i;

	for (i = 0; i < view->object_count; i++) {
		if (is_body(&view->objects[i]))
			continue;
		if (view->objects[i].x == x && view->objects[i].y == y)
			return (int)view->objects[i].object_id;
	}
	return -1;
}

static int self_here(const struct view_image *view, uint64_t account,
		     int32_t x, int32_t y)
{
	uint64_t self = body_id(account);
	uint32_t i;

	if (self == 0)
		return 0;
	for (i = 0; i < view->object_count; i++) {
		if (view->objects[i].object_id == self &&
		    view->objects[i].x == x && view->objects[i].y == y)
			return 1;
	}
	return 0;
}

static int other_body(const struct view_image *view, uint64_t account,
		      int32_t x, int32_t y)
{
	uint64_t self = body_id(account);
	uint32_t i;

	for (i = 0; i < view->object_count; i++) {
		if (!is_body(&view->objects[i]))
			continue;
		if (view->objects[i].object_id == self)
			continue;
		if (view->objects[i].x == x && view->objects[i].y == y)
			return 1;
	}
	return 0;
}

static void print_rule(uint32_t ncells)
{
	uint32_t i;

	fputc('+', stdout);
	for (i = 0; i < ncells; i++)
		fputs("---+", stdout);
	fputc('\n', stdout);
}

/* The middle object line is scenery. '@' on the bottom line is this
 * account's body. '*' on the top line is some other body. Several
 * bodies may share a cell; the mark is presence, not a count.
 */
static void print_map(const struct view_image *view, uint64_t account)
{
	uint32_t i;
	int row;

	for (i = 0; i < view->cell_count; i++) {
		if (i != 0)
			fputc(' ', stdout);
		printf("%d,%d", view->cells[i].x, view->cells[i].y);
	}
	fputc('\n', stdout);
	print_rule(view->cell_count);
	fputc('|', stdout);
	for (i = 0; i < view->cell_count; i++)
		printf(" %u |", view->cells[i].material_id);
	fputc('\n', stdout);
	print_rule(view->cell_count);
	for (row = 0; row < 3; row++) {
		fputc('|', stdout);
		for (i = 0; i < view->cell_count; i++) {
			int32_t x = view->cells[i].x;
			int32_t y = view->cells[i].y;
			int digit = -1;
			int mark = 0;

			if (row == 0)
				mark = other_body(view, account, x, y);
			else if (row == 1)
				digit = scenery_digit(view, x, y);
			else
				mark = self_here(view, account, x, y);
			if (row == 1 && digit >= 0)
				printf(" %d |", digit);
			else if (row != 1 && mark)
				fputs(row == 0 ? " * |" : " @ |", stdout);
			else
				fputs("   |", stdout);
		}
		fputc('\n', stdout);
	}
	print_rule(view->cell_count);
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

/* 0 stored a line with CR and LF removed. 1 is EOF with no line.
 * -1 is a read error. A line that does not fit is not a command.
 */
static int read_command_line(char *buf, size_t cap)
{
	size_t n = 0;
	int too_long = 0;

	for (;;) {
		int c = fgetc(stdin);

		if (c == EOF) {
			if (ferror(stdin) && errno == EINTR) {
				clearerr(stdin);
				continue;
			}
			if (n == 0 && !too_long)
				return 1;
			break;
		}
		if (c == '\n')
			break;
		if (c == '\r')
			continue;
		if (n + 1 >= cap) {
			too_long = 1;
			continue;
		}
		buf[n++] = (char)c;
	}
	if (too_long) {
		buf[0] = ' ';
		buf[1] = '\0';
		return 0;
	}
	buf[n] = '\0';
	return 0;
}

static void show_refused(const struct view_image *view, uint64_t account)
{
	printf("command refused\n\n");
	print_map(view, account);
	fflush(stdout);
}

/* One typed line. 0 handled it and the caller prompts again.
 * 1 the command was sent; the caller waits for the stream.
 * 2 quit. -1 the view failed. 3 is EOF, which quits without a line.
 */
static int take_command_line(int fd, uint64_t account, struct view_image *view)
{
	char line[32];
	uint16_t id = 0;
	int got;

	got = read_command_line(line, sizeof line);
	if (got < 0)
		return -1;
	if (got > 0)
		return 3;
	if (strcmp(line, "q") == 0 || strcmp(line, "Q") == 0) {
		printf("end program\n");
		fflush(stdout);
		return 2;
	}
	if (strcmp(line, "r") == 0 || strcmp(line, "R") == 0)
		id = GAME_ACTION_RIGHT;
	else if (strcmp(line, "l") == 0 || strcmp(line, "L") == 0)
		id = GAME_ACTION_LEFT;
	if (id == 0 || !afforded(view, id)) {
		show_refused(view, account);
		return 0;
	}
	if (send_command(fd, account, id) != 0)
		return -1;
	return 1;
}

/* 0 the player quit or stdin is not a terminal. -1 the view failed.
 * A terminal reads the stream and the keyboard together. Silence
 * is a quiet world, not a failed command. A heartbeat has no reply.
 */
static int play(int fd, uint64_t account, uint64_t expires_unix,
		struct view_image *view)
{
	int64_t next_hb;
	int need_prompt = 1;

	print_map(view, account);
	fflush(stdout);
	if (!isatty(STDIN_FILENO))
		return 0;
	next_hb = heartbeat_deadline(expires_unix);
	if (next_hb < 0)
		return -1;
	for (;;) {
		struct pollfd pfd[2];
		int64_t now;
		int64_t left;
		int timeout;
		int rc;
		int got;

		if (need_prompt) {
			fputs("> ", stderr);
			fflush(stderr);
			need_prompt = 0;
		}
		now = mono_ms();
		if (now < 0)
			return -1;
		if (now >= next_hb) {
			if (send_heartbeat(fd) != 0)
				return -1;
			next_hb = now + GAME_HEARTBEAT_MS;
			continue;
		}
		left = next_hb - now;
		if (left > GAME_HEARTBEAT_MS)
			left = GAME_HEARTBEAT_MS;
		timeout = (int)left;
		pfd[0].fd = STDIN_FILENO;
		pfd[0].events = POLLIN;
		pfd[0].revents = 0;
		pfd[1].fd = fd;
		pfd[1].events = POLLIN;
		pfd[1].revents = 0;
		rc = poll(pfd, 2, timeout);
		if (rc < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (rc == 0)
			continue;
		/* A quit typed as the peer closes still exits 0. The
		 * socket is read after the line so that close is not
		 * reported as a failed view.
		 */
		if (pfd[0].revents & (POLLERR | POLLNVAL))
			return -1;
		if (pfd[0].revents & POLLIN) {
			got = take_command_line(fd, account, view);
			if (got < 0)
				return -1;
			if (got == 2 || got == 3)
				return 0;
			if (got == 0)
				need_prompt = 1;
		} else if (pfd[0].revents & POLLHUP) {
			return 0;
		}
		if (pfd[1].revents & (POLLERR | POLLNVAL))
			return -1;
		if (pfd[1].revents & (POLLIN | POLLHUP)) {
			got = take_frame(fd, view);
			if (got < 0)
				return -1;
			if (got == 2) {
				show_refused(view, account);
				need_prompt = 1;
			} else if (got == 1) {
				printf("\n");
				print_map(view, account);
				fflush(stdout);
				need_prompt = 1;
			}
		}
	}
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
	if (read_view(session.fd, &view) != 0 ||
	    play(session.fd, session.account_id, session.expires_unix,
		 &view) != 0) {
		fprintf(stderr, "game: view failed\n");
		client_session_close(&session);
		return 1;
	}
	client_session_close(&session);
	return 0;
}
