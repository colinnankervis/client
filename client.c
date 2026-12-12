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
 * ruleset id selects the drawing and the keys. Id 6 is ruleset6:
 * the belief map fills the terminal, the player stays centered,
 * a carried player stays centered on the holder, the live 9 by 9
 * is full intensity, and the movement affordances sit on the left. Key characters come from the config file. The sample
 * binds w a s d h f b, and q quits. f attacks. k, x, and i are edit keys.
 * i scans the cursor cell. g picks up and o drops. p pauses and
 * u unpauses when the server offers them. Create, spawn, and terrain
 * are not keys. A game master types the verb and a number on the
 * : line. Two tokens open the cursor on the player, and Enter sends
 * that cell. Four tokens send the two world coordinates and do not
 * open the cursor. Kick, destroy, death, and scan are one token
 * for the cursor, or the verb and two world coordinates. Birth is
 * a caste token and a designation, with the same optional pair.
 * F1 sets the trace mode and F2 sets the trace target.
 * Pause and unpause stay in the Affordances pane unless the snapshot
 * sets PROTO_VIEW_PAUSE_GM, which puts them on the game-master list.
 * Enter, from SAY in client.conf, edits a line on the > prompt.
 * The / key opens that same line with / already entered.
 * A slash command sets the chat scope. The scope starts as world.
 * Any other slash line notes "unknown slash command" and is not sent.
 * A bare line sends to that scope as PROTO_VIEW_CHAT. The result
 * pane shows an incoming line as the sender's display name.
 * The GM key edits a line on the : prompt.
 * desire <actor> <compulsion> <token> <goal> [constraint ...]
 * on that line sends PROTO_VIEW_DESIRE and does not wait.
 * inspect <actor> <kind> <token> sends PROTO_VIEW_INSPECT_REQUEST
 * and does not wait. An inbound PROTO_VIEW_INSPECT is a result line.
 * The top bar shows
 * the HELLO display name when the daemon sent one, and otherwise
 * that username. A team name on the account frame follows it in
 * brackets. Health, thirst, and hunger come from
 * this account's object when agent_mark is 1.
 * A bind is one byte or a word: UP, DOWN, LEFT, RIGHT, ENTER, or
 * F1 through F12. The highlight comes up after a command that
 * needs a cell, and it starts on the player. A colon line with
 * no coordinates does that. A colon line that names a world cell
 * sends that cell and leaves the highlight down. Trace mode and
 * trace target collect digits and leave the highlight down.
 * An id with no linked
 * presentation
 * fails the view. The account frame before that snapshot
 * loads an ephemeral in-memory cache and prints progress before ncurses
 * starts. Play draws that cache with the player centered.
 * Key m opens the whole map. Movement keys scroll it. Any
 * other key returns to the centered view and is not sent.
 * Later snapshots arrive when the map
 * generation changes and keep that same id. A snapshot is applied
 * only when its generation is newer. A delta is applied when its
 * base world_version matches and its generation is newer. A
 * mismatch asks for a full snapshot. On a terminal, one thread draws
 * the view, one reads the keys, and one owns the socket. The quit
 * key prints "end program" and exits. A heartbeat goes out on its
 * own; a move does not refresh the server expiry.
 */

#include "session/session.h"
#include "belief.h"
#include "client_config.h"
#include "rulesets/ruleset6/ruleset6.h"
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

struct client_binds client_binds;

_Static_assert(PROTO_TOKEN_BYTES == 32, "raw key is 32 bytes");
_Static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "wire is little-endian");
_Static_assert(PROTO_ACTION_ATTACK + 1u == CLIENT_BIND_COUNT,
	       "bind table covers actions through attack");
_Static_assert(CLIENT_KEY_F1 + 11 == CLIENT_KEY_F12,
	       "F1 through F12 are contiguous");

static const char usage_text[] =
	"usage: client\n"
	"   or: game --web ORIGIN\n"
	"   or: game --web ORIGIN --username NAME\n"
	"   or: game --web ORIGIN --username NAME --password PASS\n"
	"   or: game --web ORIGIN --username NAME --game NAME\n"
	"   or: game --web ORIGIN --username NAME --password PASS --game NAME\n"
	"Key file: --config FILE, else CLIENT_CONFIG, else ./client.conf.\n"
	"Map cache: --map-cache DIR, else MAP_CACHE, else ./<game>/map_cache/<store>/leaf/<n>.str.\n";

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
		fprintf(stderr, "client: HOME is required\n");
		return -1;
	}
	if (game_home != NULL) {
		if (game_home[0] != '/') {
			fprintf(stderr, "client: GAME_HOME is not absolute\n");
			return -1;
		}
		n = snprintf(dst, dst_sz, "%s", game_home);
		if (n < 0 || (size_t)n >= dst_sz) {
			fprintf(stderr, "client: GAME_HOME is too long\n");
			return -1;
		}
		return 0;
	}
	n = snprintf(dst, dst_sz, "%s/.game.d", home);
	if (n < 0 || (size_t)n >= dst_sz || dst[0] != '/') {
		fprintf(stderr, "client: home is not absolute\n");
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

/* HTTP header names match in either case. */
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
			fprintf(stderr, "client: join failed\n");
		return -1;
	}
	if (status != 200) {
		fprintf(stderr, "client: join failed\n");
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
		fprintf(stderr, "client: join failed\n");
		goto out;
	}
	if (http_exchange(origin, "/games.php", form, form_n, resp, sizeof resp,
			  &status, &body, &body_n) != 0) {
		fprintf(stderr, "client: join failed\n");
		goto out;
	}
	if (report_status(status, body, body_n) != 0)
		goto out;
	parsed = parse_list(body, body_n, rows, cap, count);
	if (parsed == -2)
		fprintf(stderr, "client: game list is too long\n");
	else if (parsed != 0)
		fprintf(stderr, "client: bad game list\n");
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
		fprintf(stderr, "client: no such game\n");
		return -1;
	}
	if (matches > 1) {
		fprintf(stderr, "client: game name is not unique\n");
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
		fprintf(stderr, "client: join failed\n");
		goto out;
	}
	if (http_exchange(origin, "/join.php", form, form_n, resp, sizeof resp,
			  &status, &body, &body_n) != 0) {
		fprintf(stderr, "client: join failed\n");
		goto out;
	}
	if (report_status(status, body, body_n) != 0)
		goto out;
	if (parse_join_body(body, body_n, key, host, host_sz, game_port) != 0) {
		fprintf(stderr, "client: bad join response\n");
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
		fprintf(stderr, "client: could not read origin\n");
	else if (line == LINE_EOF)
		fprintf(stderr, "client: origin is required\n");
	else
		fprintf(stderr, "client: origin must be a scheme and host\n");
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
		fprintf(stderr, "client: could not read username\n");
	else if (line == LINE_EOF)
		fprintf(stderr, "client: username is required\n");
	else
		fprintf(stderr, "client: username must be 1 to 20 letters or digits\n");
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
		fprintf(stderr, "client: password must be one line of 1 to 20 bytes\n");
	else if (line == LINE_IO)
		fprintf(stderr, "client: could not read password\n");
	else
		fprintf(stderr, "client: password is required\n");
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
		fprintf(stderr, "client: no games\n");
		return -1;
	}
	for (i = 0; i < count; i++) {
		if (fprintf(stderr, "%zu id %llu name %s\n", i + 1,
			    (unsigned long long)rows[i].id, rows[i].name) < 0) {
			fprintf(stderr, "client: could not read a game\n");
			return -1;
		}
	}
	memset(buf, 0, sizeof buf);
	line = prompt_line("pick: ", buf, 20, &len);
	if (line == LINE_IO) {
		fprintf(stderr, "client: could not read a game\n");
		return -1;
	}
	if (line == LINE_EOF) {
		fprintf(stderr, "client: a game is required\n");
		return -1;
	}
	if (line != LINE_OK || parse_catalog(buf, &pick) != 0 || pick > count) {
		fprintf(stderr, "client: pick a game from the list\n");
		return -1;
	}
	*id_out = rows[pick - 1].id;
	return 0;
}

/* A bundle entry is parsed with the same readers. While this is set,
 * view_read takes bytes from the entry instead of the socket. Inline
 * actions are the record and its ids, not a PROTO_VIEW_ACTIONS frame.
 */
static const uint8_t *view_mem;
static const uint8_t *view_mem_end;
static int view_actions_inline;

/* 0 filled buf. -1 is a short read or a socket error. */
static int view_read(int fd, void *buf, size_t n)
{
	uint8_t *p = buf;

	if (view_mem != NULL) {
		if ((size_t)(view_mem_end - view_mem) < n)
			return -1;
		if (n != 0 && buf != NULL)
			memcpy(buf, view_mem, n);
		view_mem += n;
		return 0;
	}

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

	if (view_mem != NULL && view_actions_inline &&
	    type == (uint16_t)PROTO_VIEW_ACTIONS)
		return view_read(fd, dst, payload_n);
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

/* A heartbeat is not a command. The server drops a connection that
 * has been silent for 600 seconds, and a move does not move that
 * deadline. 60 seconds is inside it.
 */
enum {
	GAME_HEARTBEAT_MS = 60000
};

/* The linked libraries are named here. A library that is not linked
 * is not called, and its snapshot id has no presentation.
 */
static const struct ruleset_client *ruleset_for_id(uint32_t id)
{
	const struct ruleset_client *offer[] = {
		client_ruleset6_export()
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

/* Ruleset 6 draws the belief map, the affordance list, the
 * game-master list, four result rows, and the cargo list.
 */
static int ruleset_rich(uint32_t id)
{
	return id == 6u;
}

/* Name table. count, then each name and its pad to 4 bytes.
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

/* Ruleset 6, after the name table. Every actor is consumed.
 * This account's actions are kept. 0 stored them. -1 is a bad set.
 */
static int read_affords(int fd, struct view_image *view, uint64_t account)
{
	struct proto_view_affords hdr;
	uint32_t a;

	memset(&hdr, 0, sizeof hdr);
	if (view_read(fd, &hdr, sizeof hdr) != 0)
		return -1;
	if (hdr.reserved != 0 || hdr.actor_count > PROTO_MAP6_AFFORD_ACTORS)
		return -1;
	for (a = 0; a < hdr.actor_count; a++) {
		struct proto_view_afford_actor actor;
		uint32_t i;
		int mine;

		memset(&actor, 0, sizeof actor);
		if (view_read(fd, &actor, sizeof actor) != 0)
			return -1;
		if (actor.reserved0 != 0 || actor.reserved1 != 0 ||
		    actor.action_count > PROTO_MAP6_AFFORD_ACTIONS)
			return -1;
		mine = account != 0 && actor.actor_id == account;
		for (i = 0; i < actor.action_count; i++) {
			struct proto_view_afford_action act;
			struct proto_afford_target targets[PROTO_MAP6_AFFORD_TARGETS];

			memset(&act, 0, sizeof act);
			memset(targets, 0, sizeof targets);
			if (view_read(fd, &act, sizeof act) != 0)
				return -1;
			if (act.reserved != 0 ||
			    act.target_count > PROTO_MAP6_AFFORD_TARGETS)
				return -1;
			if (act.target_count != 0 &&
			    view_read(fd, targets,
				      (size_t)act.target_count * sizeof targets[0]) != 0)
				return -1;
			if (!mine)
				continue;
			if (view->afford_count >= PROTO_MAP6_AFFORD_ACTIONS)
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

/* Ruleset 6, after the affordance sets. The header is copied
 * into an aligned local, then each item header, then that item's
 * name and pad. 0 stored this account's pack. -1 fails the frame.
 */
static int read_cargo(int fd, struct view_image *view, uint64_t account)
{
	struct proto_view_cargo hdr;
	uint32_t i;

	memset(&hdr, 0, sizeof hdr);
	if (view_read(fd, &hdr, sizeof hdr) != 0)
		return -1;
	if (hdr.account_id == 0 || hdr.account_id != account)
		return -1;
	if (hdr.cap != PROTO_MAP6_CARGO_CAP || hdr.count > PROTO_MAP6_CARGO_CAP ||
	    hdr.count > hdr.cap)
		return -1;
	view->cargo_account = hdr.account_id;
	view->cargo_count = hdr.count;
	view->cargo_cap = hdr.cap;
	for (i = 0; i < hdr.count; i++) {
		struct proto_view_cargo_item item;
		char text[PROTO_VIEW_NAME_MAX];
		unsigned char pad[4];
		size_t pad_n;

		memset(&item, 0, sizeof item);
		if (view_read(fd, &item, sizeof item) != 0)
			return -1;
		if (item.reserved0 != 0 || item.reserved1 != 0 ||
		    item.name_len > PROTO_VIEW_NAME_MAX)
			return -1;
		if (item.name_len != 0 && view_read(fd, text, item.name_len) != 0)
			return -1;
		pad_n = (4u - ((size_t)item.name_len % 4u)) % 4u;
		if (pad_n != 0 && view_read(fd, pad, pad_n) != 0)
			return -1;
		view->cargo[i].object_id = item.object_id;
		view->cargo[i].designation_id = item.designation_id;
		view->cargo[i].quantity = item.quantity;
		if (item.name_len != 0)
			memcpy(view->cargo[i].name, text, item.name_len);
		view->cargo[i].name[item.name_len] = '\0';
	}
	return 0;
}

/* One container pack. 0 stored or discarded. -1 the bytes are bad.
 * store is 0 once the image already holds VIEW_CONTAINER_CAP packs.
 */
static int read_one_container(int fd, struct view_image *view, int store)
{
	struct proto_view_cargo hdr;
	struct view_container box;
	uint32_t i;

	memset(&hdr, 0, sizeof hdr);
	memset(&box, 0, sizeof box);
	if (view_read(fd, &hdr, sizeof hdr) != 0)
		return -1;
	if (hdr.account_id == 0 || hdr.cap != PROTO_MAP6_CARGO_CAP ||
	    hdr.count > PROTO_MAP6_CARGO_CAP || hdr.count > hdr.cap)
		return -1;
	box.object_id = hdr.account_id;
	box.count = hdr.count;
	box.cap = hdr.cap;
	for (i = 0; i < hdr.count; i++) {
		struct proto_view_cargo_item item;
		char text[PROTO_VIEW_NAME_MAX];
		unsigned char pad[4];
		size_t pad_n;

		memset(&item, 0, sizeof item);
		if (view_read(fd, &item, sizeof item) != 0)
			return -1;
		if (item.reserved0 != 0 || item.reserved1 != 0 ||
		    item.name_len > PROTO_VIEW_NAME_MAX)
			return -1;
		if (item.name_len != 0 && view_read(fd, text, item.name_len) != 0)
			return -1;
		pad_n = (4u - ((size_t)item.name_len % 4u)) % 4u;
		if (pad_n != 0 && view_read(fd, pad, pad_n) != 0)
			return -1;
		if (i >= PROTO_MAP6_CARGO_CAP)
			continue;
		box.items[i].object_id = item.object_id;
		box.items[i].designation_id = item.designation_id;
		box.items[i].quantity = item.quantity;
		if (item.name_len != 0)
			memcpy(box.items[i].name, text, item.name_len);
		box.items[i].name[item.name_len] = '\0';
	}
	if (store && view->container_count < VIEW_CONTAINER_CAP)
		view->containers[view->container_count++] = box;
	return 0;
}

/* After the observer pack. count 0 is the header and no packs.
 * A count past the store cap is still consumed.
 */
static int read_containers(int fd, struct view_image *view)
{
	struct proto_view_containers hdr;
	uint32_t i;

	memset(&hdr, 0, sizeof hdr);
	if (view_read(fd, &hdr, sizeof hdr) != 0)
		return -1;
	if (hdr.reserved != 0 || hdr.count > PROTO_VIEW_MAX_OBJECTS)
		return -1;
	view->container_count = 0;
	for (i = 0; i < hdr.count; i++) {
		if (read_one_container(fd, view, view->container_count < VIEW_CONTAINER_CAP) != 0)
			return -1;
	}
	return 0;
}

/* Ruleset 6 cells are 24-byte MAP6 records behind a viewport
 * window. The stored cell is the 16-byte record plus a watermark.
 */
static int read_view6_cells(int fd, struct view_image *view, uint32_t cell_count)
{
	struct proto_view6_window win;
	struct proto_map6_cell raw[PROTO_VIEW6_CELLS];
	uint32_t i;

	if (cell_count != PROTO_VIEW6_CELLS)
		return -1;
	if (view_read(fd, &win, sizeof win) != 0)
		return -1;
	if (win.reserved0 != 0 || win.reserved1 != 0)
		return -1;
	if (view_read(fd, raw, sizeof raw) != 0)
		return -1;
	for (i = 0; i < PROTO_VIEW6_CELLS; i++) {
		view->cells[i].x = raw[i].x;
		view->cells[i].y = raw[i].y;
		view->cells[i].material_id = raw[i].terrain_id;
		view->cells[i].flags = raw[i].flags;
		view->cell_watermark[i] = raw[i].watermark;
	}
	view->have_window = 1;
	view->origin_x = win.origin_x;
	view->origin_y = win.origin_y;
	view->publisher = win.publisher;
	view->world_gen = win.world_gen;
	return 0;
}

/* Cells, objects, a name table, affordance sets, the observer
 * cargo, container packs, then the action list. 0 stored a
 * drawable view. -1 is a bad view. The cargo sections and the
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
	if (snap->ruleset_id == 6u) {
		if (read_view6_cells(fd, view, snap->cell_count) != 0)
			return -1;
	} else if (snap->cell_count != 0 &&
		   view_read(fd, view->cells,
			     (size_t)snap->cell_count * sizeof view->cells[0]) != 0) {
		return -1;
	}
	if (snap->object_count != 0 &&
	    view_read(fd, view->objects,
		      (size_t)snap->object_count * sizeof view->objects[0]) != 0)
		return -1;
	view->cell_count = snap->cell_count;
	view->object_count = snap->object_count;
	view->generation = snap->generation;
	view->sim_tick = snap->sim_tick;
	view->world_version = snap->world_version;
	view->agent_version = snap->agent_version;
	view->flags = snap->flags;
	if (ruleset_rich(snap->ruleset_id) &&
	    (read_name_table(fd, view) != 0 || read_affords(fd, view, account) != 0 ||
	     read_cargo(fd, view, account) != 0 || read_containers(fd, view) != 0))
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

/* A result line is a session note. The pack is not one of them.
 * The next snapshot is what replaces it. A spoken line is the
 * same kind of note.
 */
static void push_result(struct view_image *view, const struct view_result *kept)
{
	if (view->result_count >= VIEW_RESULT_CAP) {
		memmove(view->results, view->results + 1,
			(VIEW_RESULT_CAP - 1u) * sizeof view->results[0]);
		view->result_count = VIEW_RESULT_CAP - 1u;
	}
	view->results[view->result_count++] = *kept;
}

/* Last two resume-token bytes, little-endian. Birth stores the
 * designation there. Length 2 is only the designation.
 */
static int result_birth_type(const struct proto_view_result *row, uint16_t *kind)
{
	uint16_t n;
	unsigned lo;
	unsigned hi;

	if (row->token_len < 2 || row->token_len > PROTO_RESUME_TOKEN_MAX)
		return 0;
	n = row->token_len;
	lo = row->resume_token[n - 2u];
	hi = row->resume_token[n - 1u];
	*kind = (uint16_t)(lo | (hi << 8));
	return *kind != 0;
}

static void note_result(struct view_image *view, const struct proto_view_result *row)
{
	struct view_result kept;
	uint16_t birth_type = 0;

	memset(&kept, 0, sizeof kept);
	kept.action_id = row->action_id;
	kept.result_code = row->result_code;
	kept.detail = row->detail;
	kept.target_id = row->target_id;
	if (row->action_id == (uint16_t)PROTO_ACTION_SPAWNUNIT &&
	    result_birth_type(row, &birth_type))
		kept.birth_type = birth_type;
	push_result(view, &kept);
}

static int chat_name_ok(const char *text, uint8_t n)
{
	uint8_t i;

	if (text == NULL || n == 0 || n > PROTO_USERNAME_MAX)
		return 0;
	if (!((text[0] >= 'A' && text[0] <= 'Z') || (text[0] >= 'a' && text[0] <= 'z')))
		return 0;
	for (i = 1; i < n; i++) {
		char c = text[i];

		if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
		    (c >= '0' && c <= '9') || c == '_')
			continue;
		return 0;
	}
	return 1;
}

static void note_chat(struct view_image *view, const struct proto_chat *row, const uint8_t *text)
{
	struct view_result kept;
	uint16_t n;

	if (row->from_account == 0 || row->text_len == 0 || text == NULL)
		return;
	memset(&kept, 0, sizeof kept);
	kept.say_account = row->from_account;
	n = row->text_len;
	if (n > PROTO_CHAT_MAX)
		n = PROTO_CHAT_MAX;
	memcpy(kept.say_text, text, n);
	kept.say_text[n] = '\0';
	if (chat_name_ok(row->name, row->name_len))
		memcpy(kept.say_name, row->name, row->name_len);
	push_result(view, &kept);
}

static void note_gm_line(struct view_image *view, const char *text)
{
	struct view_result kept;
	size_t n;

	memset(&kept, 0, sizeof kept);
	kept.gm_note = 1;
	n = text != NULL ? strlen(text) : 0;
	if (n > PROTO_SAY_MAX)
		n = PROTO_SAY_MAX;
	if (n > 0)
		memcpy(kept.say_text, text, n);
	kept.say_text[n] = '\0';
	push_result(view, &kept);
}

static void note_gm_text(struct view_image *view, const uint8_t *text, uint16_t len)
{
	uint16_t i = 0;

	while (i < len) {
		uint16_t start = i;
		char line[PROTO_SAY_MAX + 1];
		uint16_t n;

		while (i < len && text[i] != '\n')
			i++;
		n = (uint16_t)(i - start);
		if (n > PROTO_SAY_MAX)
			n = PROTO_SAY_MAX;
		if (n > 0) {
			memcpy(line, text + start, n);
			line[n] = '\0';
			note_gm_line(view, line);
		}
		if (i < len && text[i] == '\n')
			i++;
	}
}

/* A byte outside 0x20..0x7e is a dot. The pane keeps PROTO_SAY_MAX. */
static void append_show(char *dst, size_t cap, size_t *used, const uint8_t *bytes,
			uint16_t len)
{
	uint16_t i;

	for (i = 0; i < len; i++) {
		unsigned char c;

		if (*used + 1 >= cap)
			return;
		c = bytes == NULL ? (unsigned char)'.' : bytes[i];
		if (c < 0x20u || c > 0x7eu)
			c = (unsigned char)'.';
		dst[(*used)++] = (char)c;
		dst[*used] = '\0';
	}
}

/* inspect <kind> <body>, or inspect <kind> <token> <body> when the
 * token length is not 0.
 */
static void note_inspect(struct view_image *view, const struct proto_inspect_view *row)
{
	char line[PROTO_SAY_MAX + 1];
	size_t n;
	int wrote;

	wrote = snprintf(line, sizeof line, "inspect %u", (unsigned)row->kind);
	if (wrote < 0)
		return;
	n = (size_t)wrote;
	if (n >= sizeof line)
		n = sizeof line - 1u;
	if (row->token_len != 0 && n + 1u < sizeof line) {
		line[n++] = ' ';
		line[n] = '\0';
		append_show(line, sizeof line, &n, row->token, row->token_len);
	}
	if (n + 1u < sizeof line) {
		line[n++] = ' ';
		line[n] = '\0';
		append_show(line, sizeof line, &n, row->body, row->body_len);
	}
	note_gm_line(view, line);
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

	kept_n = live->result_count;
	if (kept_n > VIEW_RESULT_CAP)
		kept_n = VIEW_RESULT_CAP;
	memcpy(kept, live->results, (size_t)kept_n * sizeof kept[0]);
	if (read_snapshot_body(fd, snap, &next, account) != 0)
		return -1;
	if (live->have_generation && snap->ruleset_id != live->ruleset_id)
		return -1;
	if (live->have_generation && snap->generation <= live->generation)
		return 0;
	*live = next;
	memcpy(live->results, kept, (size_t)kept_n * sizeof kept[0]);
	live->result_count = kept_n;
	live->have_generation = 1;
	return 1;
}

static int send_request_full(int fd)
{
	struct proto_frame frame;

	memset(&frame, 0, sizeof frame);
	frame.magic = PROTO_VIEW_MAGIC;
	frame.version = (uint16_t)PROTO_LAYOUT_VERSION;
	frame.type = (uint16_t)PROTO_VIEW_REQUEST_FULL;
	frame.nbytes = 0;
	frame.reserved = 0;
	return send_all(fd, &frame, sizeof frame);
}

static uint32_t delta_name_pad(uint16_t len)
{
	return (4u - ((uint32_t)len % 4u)) % 4u;
}

static void drop_view_slot(void *base, size_t stride, uint32_t index, uint32_t count)
{
	uint8_t *bytes = base;

	if (index + 1u < count)
		memmove(bytes + (size_t)index * stride,
			bytes + ((size_t)index + 1u) * stride,
			((size_t)count - (size_t)index - 1u) * stride);
	memset(bytes + ((size_t)count - 1u) * stride, 0, stride);
}

static int find_cell(const struct view_image *view, int32_t x, int32_t y)
{
	uint32_t i;
	uint32_t n = view->cell_count;

	if (n > PROTO_VIEW_MAX_CELLS)
		n = PROTO_VIEW_MAX_CELLS;
	for (i = 0; i < n; i++) {
		if (view->cells[i].x == x && view->cells[i].y == y)
			return (int)i;
	}
	return -1;
}

static int find_object(const struct view_image *view, uint64_t object_id)
{
	uint32_t i;
	uint32_t n = view->object_count;

	if (n > PROTO_VIEW_MAX_OBJECTS)
		n = PROTO_VIEW_MAX_OBJECTS;
	for (i = 0; i < n; i++) {
		if (view->objects[i].object_id == object_id)
			return (int)i;
	}
	return -1;
}

static int find_afford(const struct view_image *view, uint16_t action_id)
{
	uint32_t i;
	uint32_t n = view->afford_count;

	if (n > PROTO_MAP6_AFFORD_ACTIONS)
		n = PROTO_MAP6_AFFORD_ACTIONS;
	for (i = 0; i < n; i++) {
		if (view->affords[i].action_id == action_id)
			return (int)i;
	}
	return -1;
}

static int find_cargo(const struct view_image *view, uint64_t object_id)
{
	uint32_t i;
	uint32_t n = view->cargo_count;

	if (n > PROTO_MAP6_CARGO_CAP)
		n = PROTO_MAP6_CARGO_CAP;
	for (i = 0; i < n; i++) {
		if (view->cargo[i].object_id == object_id)
			return (int)i;
	}
	return -1;
}

static int take_object_body(const uint8_t *body, uint32_t n, struct proto_map_object *obj,
			    uint16_t *name_len_out)
{
	uint16_t name_len;
	uint16_t reserved;

	if (n < sizeof *obj + 4u)
		return -1;
	memcpy(obj, body, sizeof *obj);
	memcpy(&name_len, body + sizeof *obj, sizeof name_len);
	memcpy(&reserved, body + sizeof *obj + sizeof name_len, sizeof reserved);
	if (reserved != 0 || name_len > PROTO_MAP6_NAME_MAX)
		return -1;
	if (n != (uint32_t)sizeof *obj + 4u + name_len + delta_name_pad(name_len))
		return -1;
	if (name_len_out != NULL)
		*name_len_out = name_len;
	return 0;
}

/* The name trailer rides on an object add or replace. An empty
 * name clears the label so the id is shown. A full table fails
 * the op.
 */
static int note_name(struct view_image *view, uint64_t object_id,
		     const uint8_t *text, uint16_t len)
{
	uint32_t i;
	int slot = -1;

	for (i = 0; i < view->name_count && i < PROTO_VIEW_MAX_OBJECTS; i++) {
		if (view->names[i].object_id == object_id) {
			slot = (int)i;
			break;
		}
	}
	if (slot < 0) {
		if (view->name_count >= PROTO_VIEW_MAX_OBJECTS)
			return -1;
		slot = (int)view->name_count;
		view->name_count++;
	}
	memset(&view->names[slot], 0, sizeof view->names[slot]);
	view->names[slot].object_id = object_id;
	if (len != 0 && text != NULL)
		memcpy(view->names[slot].text, text, len);
	view->names[slot].text[len] = '\0';
	return 0;
}

static void drop_name(struct view_image *view, uint64_t object_id)
{
	uint32_t i;

	for (i = 0; i < view->name_count; i++) {
		if (view->names[i].object_id != object_id)
			continue;
		drop_view_slot(view->names, sizeof view->names[0], i, view->name_count);
		view->name_count--;
		return;
	}
}

/* The actions frame arrives only with a snapshot. A delta leaves
 * that list stale unless it is rebuilt from afford rows that have
 * a target. The ruleset6 legal list uses the same rule.
 */
static void refresh_actions(struct view_image *view)
{
	uint16_t ids[PROTO_VIEW_MAX_ACTIONS];
	uint32_t n = 0;
	uint32_t i;
	uint32_t afford_n = view->afford_count;

	if (afford_n > PROTO_MAP6_AFFORD_ACTIONS)
		afford_n = PROTO_MAP6_AFFORD_ACTIONS;
	for (i = 0; i < afford_n; i++) {
		uint32_t j;
		uint16_t id = view->affords[i].action_id;
		int seen = 0;

		if (view->affords[i].target_count == 0)
			continue;
		for (j = 0; j < n; j++) {
			if (ids[j] == id) {
				seen = 1;
				break;
			}
		}
		if (seen || n >= PROTO_VIEW_MAX_ACTIONS)
			continue;
		ids[n++] = id;
	}
	memset(view->actions, 0, sizeof view->actions);
	if (n != 0)
		memcpy(view->actions, ids, (size_t)n * sizeof ids[0]);
	view->action_count = n;
}

/* 0 applied this op to the scratch. -1 rejects the whole delta.
 * Another account's afford or cargo row is skipped.
 */
static int apply_one(struct view_image *view, uint64_t account, uint16_t code,
		     const uint8_t *body, uint32_t n)
{
	if (code == PROTO_DELTA_CELL_REPLACE || code == PROTO_DELTA_CELL_ADD) {
		struct proto_map_cell cell;
		uint64_t wm = 0;
		int slot;
		int map6 = view->ruleset_id == 6u;

		memset(&cell, 0, sizeof cell);
		if (map6) {
			struct proto_map6_cell raw;

			if (n != sizeof raw)
				return -1;
			memcpy(&raw, body, sizeof raw);
			cell.x = raw.x;
			cell.y = raw.y;
			cell.material_id = raw.terrain_id;
			cell.flags = raw.flags;
			wm = raw.watermark;
		} else {
			if (n != sizeof cell)
				return -1;
			memcpy(&cell, body, sizeof cell);
		}
		slot = find_cell(view, cell.x, cell.y);
		if (code == PROTO_DELTA_CELL_REPLACE) {
			if (slot < 0)
				return -1;
			view->cells[slot] = cell;
			if (map6)
				view->cell_watermark[slot] = wm;
			return 0;
		}
		if (slot >= 0 || view->cell_count >= PROTO_VIEW_MAX_CELLS)
			return -1;
		view->cell_watermark[view->cell_count] = wm;
		view->cells[view->cell_count++] = cell;
		return 0;
	}
	if (code == PROTO_DELTA_CELL_REMOVE) {
		int32_t x;
		int32_t y;
		int slot;

		if (n != 8u)
			return -1;
		memcpy(&x, body, sizeof x);
		memcpy(&y, body + sizeof x, sizeof y);
		slot = find_cell(view, x, y);
		if (slot < 0 || view->cell_count == 0)
			return -1;
		if (view->ruleset_id == 6u)
			drop_view_slot(view->cell_watermark, sizeof view->cell_watermark[0],
				       (uint32_t)slot, view->cell_count);
		drop_view_slot(view->cells, sizeof view->cells[0], (uint32_t)slot,
			       view->cell_count);
		view->cell_count--;
		return 0;
	}
	if (code == PROTO_DELTA_OBJECT_REPLACE || code == PROTO_DELTA_OBJECT_ADD) {
		struct proto_map_object obj;
		uint16_t name_len = 0;
		int slot;

		if (take_object_body(body, n, &obj, &name_len) != 0)
			return -1;
		slot = find_object(view, obj.object_id);
		if (code == PROTO_DELTA_OBJECT_REPLACE && slot >= 0) {
			view->objects[slot] = obj;
		} else if (code == PROTO_DELTA_OBJECT_REPLACE && view->ruleset_id != 6u) {
			return -1;
		} else {
			/* Ruleset 6 replace of an id this window does not
			 * have is the body stepping back into view.
			 */
			if (slot >= 0 || view->object_count >= PROTO_VIEW_MAX_OBJECTS)
				return -1;
			view->objects[view->object_count++] = obj;
		}
		return note_name(view, obj.object_id,
				 name_len != 0 ? body + sizeof obj + 4u : NULL, name_len);
	}
	if (code == PROTO_DELTA_OBJECT_REMOVE) {
		uint64_t object_id;
		int slot;

		if (n != sizeof object_id)
			return -1;
		memcpy(&object_id, body, sizeof object_id);
		slot = find_object(view, object_id);
		if (slot < 0) {
			if (view->ruleset_id == 6u)
				return 0;
			return -1;
		}
		if (view->object_count == 0)
			return -1;
		drop_view_slot(view->objects, sizeof view->objects[0], (uint32_t)slot,
			       view->object_count);
		view->object_count--;
		drop_name(view, object_id);
		return 0;
	}
	if (code == PROTO_DELTA_AFFORD_REPLACE || code == PROTO_DELTA_AFFORD_ADD ||
	    code == PROTO_DELTA_AFFORD_REMOVE) {
		uint64_t actor_id;
		uint16_t action_id;
		uint16_t target_count = 0;
		uint16_t reserved0 = 0;
		uint32_t reserved = 0;
		int slot;

		if (code == PROTO_DELTA_AFFORD_REMOVE) {
			if (n != 16u)
				return -1;
			memcpy(&actor_id, body, sizeof actor_id);
			memcpy(&action_id, body + 8, sizeof action_id);
			memcpy(&reserved0, body + 10, sizeof reserved0);
			memcpy(&reserved, body + 12, sizeof reserved);
			if (reserved0 != 0 || reserved != 0)
				return -1;
		} else {
			if (n < 16u)
				return -1;
			memcpy(&actor_id, body, sizeof actor_id);
			memcpy(&action_id, body + 8, sizeof action_id);
			memcpy(&target_count, body + 10, sizeof target_count);
			memcpy(&reserved, body + 12, sizeof reserved);
			if (reserved != 0 || target_count > PROTO_MAP6_AFFORD_TARGETS)
				return -1;
			if (n != 16u + (uint32_t)target_count *
					       (uint32_t)sizeof(struct proto_afford_target))
				return -1;
		}
		if (actor_id != account)
			return 0;
		slot = find_afford(view, action_id);
		if (code == PROTO_DELTA_AFFORD_REMOVE) {
			if (slot < 0 || view->afford_count == 0)
				return -1;
			drop_view_slot(view->affords, sizeof view->affords[0], (uint32_t)slot,
				       view->afford_count);
			view->afford_count--;
			return 0;
		}
		if (code == PROTO_DELTA_AFFORD_REPLACE) {
			if (slot < 0)
				return -1;
		} else if (slot >= 0 || view->afford_count >= PROTO_MAP6_AFFORD_ACTIONS) {
			return -1;
		} else {
			slot = (int)view->afford_count;
			view->afford_count++;
		}
		memset(&view->affords[slot], 0, sizeof view->affords[slot]);
		view->affords[slot].action_id = action_id;
		view->affords[slot].target_count = target_count;
		if (target_count != 0)
			memcpy(view->affords[slot].targets, body + 16,
			       (size_t)target_count * sizeof(struct proto_afford_target));
		return 0;
	}
	if (code == PROTO_DELTA_CARGO_REPLACE || code == PROTO_DELTA_CARGO_ADD ||
	    code == PROTO_DELTA_CARGO_REMOVE) {
		uint64_t account_id;
		uint64_t object_id;
		uint32_t designation = 0;
		int32_t quantity = 0;
		uint16_t name_len = 0;
		uint16_t reserved = 0;
		int slot;

		if (code == PROTO_DELTA_CARGO_REMOVE) {
			if (n != 16u)
				return -1;
			memcpy(&account_id, body, sizeof account_id);
			memcpy(&object_id, body + 8, sizeof object_id);
		} else {
			if (n < 28u)
				return -1;
			memcpy(&account_id, body, sizeof account_id);
			memcpy(&object_id, body + 8, sizeof object_id);
			memcpy(&designation, body + 16, sizeof designation);
			memcpy(&quantity, body + 20, sizeof quantity);
			memcpy(&name_len, body + 24, sizeof name_len);
			memcpy(&reserved, body + 26, sizeof reserved);
			if (reserved != 0 || name_len > PROTO_MAP6_NAME_MAX)
				return -1;
			if (n != 28u + name_len + delta_name_pad(name_len))
				return -1;
		}
		if (account_id != account)
			return 0;
		slot = find_cargo(view, object_id);
		if (code == PROTO_DELTA_CARGO_REMOVE) {
			if (slot < 0 || view->cargo_count == 0)
				return -1;
			drop_view_slot(view->cargo, sizeof view->cargo[0], (uint32_t)slot,
				       view->cargo_count);
			view->cargo_count--;
			return 0;
		}
		if (code == PROTO_DELTA_CARGO_REPLACE) {
			if (slot < 0)
				return -1;
		} else if (slot >= 0 || view->cargo_count >= PROTO_MAP6_CARGO_CAP) {
			return -1;
		} else {
			slot = (int)view->cargo_count;
			memset(&view->cargo[slot], 0, sizeof view->cargo[slot]);
			view->cargo[slot].object_id = object_id;
			view->cargo_count++;
		}
		view->cargo[slot].designation_id = designation;
		view->cargo[slot].quantity = quantity;
		memset(view->cargo[slot].name, 0, sizeof view->cargo[slot].name);
		if (name_len != 0)
			memcpy(view->cargo[slot].name, body + 28, name_len);
		return 0;
	}
	return -1;
}

/* 4 when the delta was not applied and a full snapshot was
 * requested. The scratch stays local, so a failed op leaves
 * the caller's image unchanged.
 */
static int refuse_delta(int fd)
{
	if (send_request_full(fd) != 0)
		return -1;
	return 4;
}

/* 1 the scratch replaced the image. 4 the image was left as it
 * was. 0 a matching delta was not newer. -1 the ruleset changed
 * or the request could not be sent. The caller has already
 * checked that the frame bytes form a complete op list.
 */
static int apply_delta(int fd, struct view_image *view, uint64_t account,
		       const struct proto_view_delta *delta, const uint8_t *ops,
		       uint32_t op_bytes)
{
	struct view_image scratch;
	uint32_t off = 0;
	uint32_t i;

	if (!view->have_generation)
		return refuse_delta(fd);
	if (delta->ruleset_id != view->ruleset_id)
		return -1;
	if (delta->ruleset_id == 6u) {
		struct proto_view6_window win;

		if (op_bytes < sizeof win)
			return refuse_delta(fd);
		memcpy(&win, ops, sizeof win);
		ops += sizeof win;
		op_bytes -= (uint32_t)sizeof win;
		if (win.reserved0 != 0 || win.reserved1 != 0 || !view->have_window ||
		    win.origin_x != view->origin_x || win.origin_y != view->origin_y ||
		    win.world_gen != view->world_gen)
			return refuse_delta(fd);
	}
	if (delta->base_world_version != view->world_version ||
	    (delta->flags & (uint32_t)PROTO_VIEW_MORE) != 0)
		return refuse_delta(fd);
	if (delta->generation <= view->generation)
		return 0;
	scratch = *view;
	for (i = 0; i < delta->op_count; i++) {
		struct proto_delta_op op;

		if (off > op_bytes || sizeof op > op_bytes - off)
			return refuse_delta(fd);
		memcpy(&op, ops + off, sizeof op);
		off += (uint32_t)sizeof op;
		if (op.reserved != 0 || op.nbytes > op_bytes - off)
			return refuse_delta(fd);
		if (apply_one(&scratch, account, op.code, ops + off, op.nbytes) != 0)
			return refuse_delta(fd);
		off += op.nbytes;
	}
	if (off != op_bytes)
		return refuse_delta(fd);
	scratch.generation = delta->generation;
	scratch.sim_tick = delta->sim_tick;
	scratch.flags = delta->flags &
			((uint32_t)PROTO_VIEW_PAUSED | (uint32_t)PROTO_VIEW_PAUSE_GM);
	scratch.world_version = delta->world_version;
	scratch.agent_version = delta->agent_version;
	scratch.have_generation = 1;
	refresh_actions(&scratch);
	*view = scratch;
	return 1;
}

/* One actor. The payload is a snapshot or a delta. Count is 1.
 * The actor id is this account. Actions sit inside a snapshot
 * entry.  The same codes as take_snapshot and apply_delta.
 */
static int take_bundle(int fd, struct view_image *view, uint64_t account, uint32_t nbytes)
{
	uint8_t *buf;
	struct proto_view_bundle bundle;
	struct proto_view_bundle_entry ent;
	uint32_t off;
	int rc = -1;

	if (nbytes < sizeof bundle || nbytes > 1024u * 1024u)
		return -1;
	buf = malloc(nbytes);
	if (buf == NULL)
		return -1;
	if (view_read(fd, buf, nbytes) != 0)
		goto out;
	memcpy(&bundle, buf, sizeof bundle);
	if (bundle.reserved != 0 || bundle.count != 1)
		goto out;
	off = (uint32_t)sizeof bundle;
	if (nbytes - off < sizeof ent)
		goto out;
	memcpy(&ent, buf + off, sizeof ent);
	off += (uint32_t)sizeof ent;
	if (ent.reserved != 0 || ent.actor_id == 0 || ent.actor_id != account ||
	    ent.nbytes != nbytes - off)
		goto out;
	if (ent.kind == (uint16_t)PROTO_VIEW_SNAPSHOT) {
		struct proto_view_snapshot snap;

		if (ent.nbytes < sizeof snap)
			goto out;
		memcpy(&snap, buf + off, sizeof snap);
		if (snap.generation != bundle.generation ||
		    (snap.flags & (uint32_t)PROTO_VIEW_MORE) != 0)
			goto out;
		view_mem = buf + off + sizeof snap;
		view_mem_end = buf + off + ent.nbytes;
		view_actions_inline = 1;
		rc = take_snapshot(fd, &snap, view, account);
		if (rc >= 0 && view_mem != view_mem_end)
			rc = -1;
		view_mem = NULL;
		view_mem_end = NULL;
		view_actions_inline = 0;
	} else if (ent.kind == (uint16_t)PROTO_VIEW_DELTA) {
		struct proto_view_delta delta;

		if (ent.nbytes < sizeof delta)
			goto out;
		memcpy(&delta, buf + off, sizeof delta);
		if (delta.reserved != 0 || delta.generation != bundle.generation)
			goto out;
		rc = apply_delta(fd, view, account, &delta, buf + off + sizeof delta,
				 ent.nbytes - (uint32_t)sizeof delta);
	}
out:
	view_mem = NULL;
	view_mem_end = NULL;
	view_actions_inline = 0;
	free(buf);
	return rc;
}

/* 1 applied a newer snapshot or a matching delta. 2 is REJECT
 * NOT_ALLOWED. 3 stored a RESULT, a SAY, a GM reply, a scan
 * text, or an inspect and left the map as it was. 4 consumed a delta and left
 * the map as it was. No base, a mismatch, MORE, or a failed op
 * also asks for a full snapshot. 0 is a snapshot or a matching delta that
 * was not newer, or REJECT BUSY. BUSY leaves the socket up.
 * -1 closes the view: a short read, a bad frame, a bundle whose
 * count is not 1, or a rejection that drops the socket. A scan
 * with hold set copies the text there. A null hold still consumes
 * the frame.
 */
static int read_payload(int fd, uint32_t nbytes, uint8_t **out)
{
	uint8_t *buf;

	if (nbytes > 256u * 1024u)
		return -1;
	buf = malloc(nbytes == 0 ? 1u : nbytes);
	if (buf == NULL)
		return -1;
	if (nbytes != 0 && view_read(fd, buf, nbytes) != 0) {
		free(buf);
		return -1;
	}
	*out = buf;
	return 0;
}

/* Read and drop. A leaf image can be larger than the inspect cap. */
static int discard_payload(int fd, uint32_t nbytes)
{
	uint8_t buf[4096];

	while (nbytes != 0) {
		uint32_t n = nbytes > (uint32_t)sizeof buf ? (uint32_t)sizeof buf : nbytes;

		if (view_read(fd, buf, n) != 0)
			return -1;
		nbytes -= n;
	}
	return 0;
}

/* 5 open a cache. 3 a cache is already open. -1 the frame is not
 * an account record. team_map 0 with team_len 0 is rejected. Any
 * other well-formed frame allocates. team_name, when set, receives
 * the name and a trailing NUL. A play-loop account passes NULL and
 * leaves the stored name alone.
 */
static int take_account(int fd, uint32_t nbytes, struct belief_cache *belief,
			char *team_name)
{
	uint8_t raw[sizeof(struct proto_view_account) + PROTO_TEAM_NAME_MAX];
	struct proto_view_account body;
	uint32_t extra;

	if (nbytes < sizeof body || nbytes > sizeof raw ||
	    view_read(fd, raw, nbytes) != 0)
		return -1;
	memcpy(&body, raw, sizeof body);
	extra = nbytes - (uint32_t)sizeof body;
	if (body.reserved1 != 0 || body.reserved2 != 0 || body.team_len != extra ||
	    (body.team_map != 0 && body.team_map != 1) ||
	    (body.team_map == 0 && body.team_len == 0))
		return -1;
	if (body.team_len != 0 &&
	    !proto_team_name_ok(raw + sizeof body, body.team_len))
		return -1;
	if (team_name != NULL) {
		if (body.team_len != 0)
			memcpy(team_name, raw + sizeof body, body.team_len);
		team_name[body.team_len] = '\0';
	}
	return belief == NULL ? 5 : 3;
}

/* A MAP_DELTA is a teammate window and is stamped onto the cache.
 * A session with no cache yet drops that payload.
 */
static int take_map_delta(int fd, uint32_t nbytes, struct belief_cache *belief)
{
	uint8_t payload[sizeof(struct proto_view_map_delta) +
			sizeof(struct proto_view6_window) + PROTO_DELTA_MAX];
	uint32_t least = (uint32_t)sizeof(struct proto_view_map_delta) +
			 (uint32_t)sizeof(struct proto_view6_window);

	if (belief == NULL) {
		if (discard_payload(fd, nbytes) != 0)
			return -1;
		return 3;
	}
	if (nbytes < least || nbytes > (uint32_t)sizeof payload) {
		if (discard_payload(fd, nbytes) != 0)
			return -1;
		return -1;
	}
	if (view_read(fd, payload, nbytes) != 0)
		return -1;
	if (belief_cache_delta(belief, payload, nbytes) != 0)
		return -1;
	return 3;
}
/* 3 the grid was consumed. -1 the frame is bad. -2 a leaf file
 * was rejected, or the slot table could not be allocated, and the
 * line is already on stderr. A session with no cache yet consumes
 * a good frame and opens no directory.
 */
static int take_leaf_grid(int fd, uint32_t nbytes, struct belief_cache *belief)
{
	uint8_t raw[sizeof(struct proto_view_leaf_grid) + 1u + PROTO_TEAM_NAME_MAX];
	struct proto_view_leaf_grid grid;
	char bad[PATH_MAX];
	uint8_t name_len;
	int rc;

	if (nbytes < sizeof grid + 1u || nbytes > sizeof raw) {
		if (discard_payload(fd, nbytes) != 0)
			return -1;
		return -1;
	}
	if (view_read(fd, raw, nbytes) != 0)
		return -1;
	memcpy(&grid, raw, sizeof grid);
	name_len = raw[sizeof grid];
	if ((uint32_t)sizeof grid + 1u + (uint32_t)name_len != nbytes)
		return -1;
	bad[0] = '\0';
	rc = belief_cache_open_grid(belief, grid.leaves_wide, grid.side, grid.leaf_count,
				    grid.reserved, grid.world_gen, raw + sizeof grid + 1u, name_len,
				    bad, sizeof bad);
	if (rc == -2) {
		fprintf(stderr, "client: cannot read map cache %s\n", bad);
		return -2;
	}
	if (rc == -3) {
		fprintf(stderr, "belief map load failed\n");
		return -2;
	}
	if (rc != 0)
		return -1;
	return 3;
}

static int take_frame(int fd, struct view_image *view, uint64_t account,
		      char *hold, uint32_t *hold_n, struct proto_gm_reply *gm_out,
		      struct belief_cache *belief, char *team_name)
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
	if (frame.type == (uint16_t)PROTO_VIEW_ACCOUNT)
		return take_account(fd, frame.nbytes, belief, team_name);
	if (frame.type == (uint16_t)PROTO_VIEW_LEAF_GRID)
		return take_leaf_grid(fd, frame.nbytes, belief);
	if (frame.type == (uint16_t)PROTO_VIEW_MAP_DELTA)
		return take_map_delta(fd, frame.nbytes, belief);
	if (frame.type == PROTO_VIEW_RESULT && frame.nbytes == sizeof result) {
		memset(&result, 0, sizeof result);
		if (view_read(fd, &result, sizeof result) != 0)
			return -1;
		note_result(view, &result);
		return 3;
	}
	if (frame.type == (uint16_t)PROTO_VIEW_CHAT) {
		uint8_t raw[sizeof(struct proto_chat) + PROTO_CHAT_MAX];
		struct proto_chat chat;
		uint16_t i;

		if (frame.nbytes < sizeof chat || frame.nbytes > sizeof raw ||
		    view_read(fd, raw, frame.nbytes) != 0)
			return -1;
		memcpy(&chat, raw, sizeof chat);
		if (chat.reserved1 != 0 || chat.reserved2 != 0 ||
		    chat.name_len > PROTO_USERNAME_MAX ||
		    chat.target_len > PROTO_USERNAME_MAX ||
		    (uint32_t)sizeof chat + (uint32_t)chat.text_len != frame.nbytes)
			return -1;
		for (i = 0; i < sizeof chat.reserved0; i++) {
			if (chat.reserved0[i] != 0)
				return -1;
		}
		for (i = chat.name_len; i < sizeof chat.name; i++) {
			if (chat.name[i] != '\0')
				return -1;
		}
		for (i = chat.target_len; i < sizeof chat.target_name; i++) {
			if (chat.target_name[i] != '\0')
				return -1;
		}
		note_chat(view, &chat, raw + sizeof chat);
		return 3;
	}
	if (frame.type == (uint16_t)PROTO_VIEW_TEXT &&
	    frame.nbytes == sizeof(struct proto_scan_text)) {
		struct proto_scan_text text;

		memset(&text, 0, sizeof text);
		if (view_read(fd, &text, sizeof text) != 0)
			return -1;
		if (text.reserved != 0 || text.nbytes > PROTO_SCAN_MAX)
			return -1;
		if (hold != NULL && hold_n != NULL) {
			if (text.nbytes != 0)
				memcpy(hold, text.bytes, text.nbytes);
			hold[text.nbytes] = '\0';
			*hold_n = text.nbytes;
		}
		return 3;
	}
	if (frame.type == PROTO_VIEW_GM_REPLY &&
	    frame.nbytes == sizeof(struct proto_gm_reply)) {
		struct proto_gm_reply reply;

		memset(&reply, 0, sizeof reply);
		if (view_read(fd, &reply, sizeof reply) != 0)
			return -1;
		if (reply.reserved != 0 || reply.text_len > PROTO_GM_TEXT_MAX)
			return -1;
		note_gm_text(view, reply.text, reply.text_len);
		if (gm_out != NULL)
			*gm_out = reply;
		return 3;
	}
	if (frame.type == PROTO_VIEW_REJECT && frame.nbytes == sizeof rej) {
		memset(&rej, 0, sizeof rej);
		if (view_read(fd, &rej, sizeof rej) != 0)
			return -1;
		if (rej.reason == PROTO_VIEW_REJECT_NOT_ALLOWED)
			return 2;
		if (rej.reason == PROTO_VIEW_REJECT_BUSY)
			return 0;
		return -1;
	}
	if (frame.type == (uint16_t)PROTO_VIEW_BUNDLE)
		return take_bundle(fd, view, account, frame.nbytes);
	if (frame.type == PROTO_VIEW_DELTA) {
		uint8_t payload[sizeof(struct proto_view_delta) +
				sizeof(struct proto_view6_window) + PROTO_DELTA_MAX];
		struct proto_view_delta delta;
		uint32_t off;
		uint32_t i;

		if (frame.nbytes < sizeof delta ||
		    frame.nbytes > sizeof payload)
			return -1;
		if (view_read(fd, payload, frame.nbytes) != 0)
			return -1;
		memcpy(&delta, payload, sizeof delta);
		if (delta.reserved != 0)
			return -1;
		off = (uint32_t)sizeof delta;
		if (delta.ruleset_id == 6u) {
			struct proto_view6_window win;

			if (frame.nbytes - off < sizeof win)
				return -1;
			memcpy(&win, payload + off, sizeof win);
			if (win.reserved0 != 0 || win.reserved1 != 0)
				return -1;
			off += (uint32_t)sizeof win;
		}
		for (i = 0; i < delta.op_count; i++) {
			struct proto_delta_op op;

			if (off > frame.nbytes || sizeof op > frame.nbytes - off)
				return -1;
			memcpy(&op, payload + off, sizeof op);
			off += (uint32_t)sizeof op;
			if (op.reserved != 0 || op.nbytes > frame.nbytes - off)
				return -1;
			off += op.nbytes;
		}
		if (off != frame.nbytes)
			return -1;
		return apply_delta(fd, view, account, &delta, payload + sizeof delta,
				   frame.nbytes - (uint32_t)sizeof delta);
	}
	if (frame.type == PROTO_VIEW_CAPABILITY) {
		uint8_t body[PROTO_CAPABILITY_MAX];

		if (frame.nbytes == 0 || frame.nbytes > PROTO_CAPABILITY_MAX)
			return -1;
		if (view_read(fd, body, frame.nbytes) != 0)
			return -1;
		return 4;
	}
	if (frame.type == (uint16_t)PROTO_VIEW_INSPECT) {
		uint8_t *buf = NULL;
		struct proto_inspect_view opened;

		if (read_payload(fd, frame.nbytes, &buf) != 0)
			return -1;
		if (proto_inspect_open(buf, frame.nbytes, &opened))
			note_inspect(view, &opened);
		free(buf);
		return 3;
	}
	if (frame.type != PROTO_VIEW_SNAPSHOT || frame.nbytes != sizeof snap)
		return -1;
	memset(&snap, 0, sizeof snap);
	if (view_read(fd, &snap, sizeof snap) != 0)
		return -1;
	return take_snapshot(fd, &snap, view, account);
}

/* 0 the first snapshot is stored. -1 the view failed. -2 the
 * cache allocation failed, or a leaf file was rejected, and the
 * line is already on stderr.
 * Every account frame allocates the shell. The leaf directory is
 * named by LEAF_GRID, which is loaded before the snapshot that
 * follows it. A missing directory leaves every slot empty.
 * team_name, when set, holds a team name from the account frame.
 * It is PROTO_TEAM_NAME_MAX + 1 bytes. A missing game name fails
 * the session.
 */
static void release_cache(struct belief_cache *map, int save)
{
	if (save && map != NULL)
		(void)belief_cache_save(map);
	belief_cache_free(map);
}
static int player_cell(const struct view_image *view, uint64_t account, int32_t *x, int32_t *y);
static int merge_belief(struct belief_cache *map, const struct view_image *live);

static int read_opening(int fd, struct view_image *view, uint64_t account,
			struct belief_cache **belief_out, char *team_name,
			const char *cache_root, const char *game)
{
	struct belief_cache *map = NULL;
	int accepted = 0;

	if (belief_out != NULL)
		*belief_out = NULL;
	memset(view, 0, sizeof *view);
	for (;;) {
		int got = take_frame(fd, view, account, NULL, NULL, NULL, map, team_name);

		if (got == -2) {
			release_cache(map, 0);
			return -2;
		}
		if (got == 5) {
			if (map != NULL)
				continue;
			if (game == NULL || game[0] == '\0') {
				fprintf(stderr, "client: cannot read map cache\n");
				return -2;
			}
			map = belief_cache_new();
			if (map == NULL) {
				fprintf(stderr, "belief map load failed\n");
				return -2;
			}
			if (belief_cache_prepare(map, cache_root, game) != 0) {
				fprintf(stderr, "client: cannot read map cache\n");
				belief_cache_free(map);
				return -2;
			}
			accepted = 1;
			continue;
		}
		if (map == NULL) {
			if (got == 3 || got == 4 || got == 0)
				continue;
			if (got != 1)
				return -1;
			return 0;
		}
		if (got < 0 || got == 2) {
			release_cache(map, accepted);
			return -1;
		}
		if (got == 1) {
			if (merge_belief(map, view) < 0) {
				fprintf(stderr, "belief map load failed\n");
				release_cache(map, accepted);
				return -2;
			}
			if (belief_out != NULL)
				*belief_out = map;
			else
				release_cache(map, accepted);
			return 0;
		}
	}
}

/* Movement keeps target 1. Harvest, withdraw, and attack use
 * the one published entity. Deposit's target is the selected
 * cargo id, chosen when the command is sent.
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

	if (action_id != PROTO_ACTION_HARVEST && action_id != PROTO_ACTION_DEPOSIT &&
	    action_id != PROTO_ACTION_WITHDRAW && action_id != PROTO_ACTION_ATTACK)
		return 1;
	if (!one_entity(view, action_id, &entity))
		return 0;
	return entity;
}

static uint64_t player_seq;

static void fill_player_token(struct proto_action *action)
{
	char text[PROTO_RESUME_TOKEN_MAX];
	int n;

	player_seq++;
	n = snprintf(text, sizeof text, "player:%llu", (unsigned long long)player_seq);
	if (n < 1 || n >= (int)sizeof text)
		n = 0;
	action->token_len = (uint16_t)n;
	if (n > 0)
		memcpy(action->resume_token, text, (size_t)n);
}

/* Birth keeps the player: prefix and appends the designation as the
 * last two token bytes, little-endian. token_len counts both.
 */
static void append_designation(struct proto_action *action, uint16_t kind)
{
	uint16_t n = action->token_len;

	if ((uint32_t)n + 2u > PROTO_RESUME_TOKEN_MAX)
		return;
	action->resume_token[n] = (uint8_t)(kind & 0xffu);
	action->resume_token[n + 1u] = (uint8_t)((kind >> 8) & 0xffu);
	action->token_len = (uint16_t)(n + 2u);
}

static int send_command(int fd, uint64_t actor, uint16_t action_id, int32_t x, int32_t y,
			uint64_t target, uint16_t kind)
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
	cmd.action.reserved1 = 0;
	cmd.action.x = x;
	cmd.action.y = y;
	cmd.action.target_id = target;
	fill_player_token(&cmd.action);
	if (action_id == (uint16_t)PROTO_ACTION_SPAWNUNIT)
		append_designation(&cmd.action, kind);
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

/* The bytes after proto_chat are the text. They are not padded.
 * target stays 0. Communication fills a whisper account from target_name.
 */
static int send_chat(int fd, uint64_t from, uint8_t scope, const char *name,
		     const char *target_name, const char *text, uint16_t text_len)
{
	struct proto_frame frame;
	struct proto_chat body;
	uint8_t msg[sizeof frame + sizeof body + PROTO_CHAT_MAX];
	size_t name_n = 0;
	size_t target_n = 0;

	if (text == NULL || text_len == 0 || text_len > PROTO_CHAT_MAX)
		return -1;
	if (scope != PROTO_CHAT_TEAM && scope != PROTO_CHAT_WORLD &&
	    scope != PROTO_CHAT_WHISPER)
		return -1;
	if (name != NULL)
		name_n = strlen(name);
	if (name_n > PROTO_USERNAME_MAX ||
	    (name_n > 0 && !chat_name_ok(name, (uint8_t)name_n)))
		return -1;
	if (scope == PROTO_CHAT_WHISPER) {
		if (target_name == NULL)
			return -1;
		target_n = strlen(target_name);
		if (target_n > PROTO_USERNAME_MAX ||
		    !chat_name_ok(target_name, (uint8_t)target_n))
			return -1;
	}
	memset(&frame, 0, sizeof frame);
	memset(&body, 0, sizeof body);
	memset(msg, 0, sizeof msg);
	frame.magic = PROTO_VIEW_MAGIC;
	frame.version = (uint16_t)PROTO_LAYOUT_VERSION;
	frame.type = (uint16_t)PROTO_VIEW_CHAT;
	frame.nbytes = (uint32_t)sizeof body + text_len;
	frame.reserved = 0;
	body.from_account = from;
	body.scope = scope;
	body.target = 0;
	body.text_len = text_len;
	body.name_len = (uint8_t)name_n;
	if (name_n > 0)
		memcpy(body.name, name, name_n);
	body.target_len = (uint8_t)target_n;
	if (target_n > 0)
		memcpy(body.target_name, target_name, target_n);
	memcpy(msg, &frame, sizeof frame);
	memcpy(msg + sizeof frame, &body, sizeof body);
	memcpy(msg + sizeof frame + sizeof body, text, text_len);
	return send_all(fd, msg, sizeof frame + sizeof body + text_len);
}

static int send_gm(int fd, const struct proto_gm_admin *body)
{
	struct proto_frame frame;
	uint8_t msg[sizeof frame + sizeof *body];

	if (body == NULL || !proto_gm_admin_ok(body))
		return -1;
	memset(&frame, 0, sizeof frame);
	memset(msg, 0, sizeof msg);
	frame.magic = PROTO_VIEW_MAGIC;
	frame.version = (uint16_t)PROTO_LAYOUT_VERSION;
	frame.type = (uint16_t)PROTO_VIEW_GM;
	frame.nbytes = (uint32_t)sizeof *body;
	memcpy(msg, &frame, sizeof frame);
	memcpy(msg + sizeof frame, body, sizeof *body);
	return send_all(fd, msg, sizeof msg);
}

#define DESIRE_QCAP 4
#define DESIRE_PAY_MAX 256

/* Public desire record. Communication adds the ring address.
 * The client does not wait for a reply.
 */
static int send_desire(int fd, const uint8_t *payload, uint32_t nbytes)
{
	struct proto_frame frame;
	uint8_t msg[sizeof frame + DESIRE_PAY_MAX];

	if (payload == NULL || nbytes == 0 || nbytes > DESIRE_PAY_MAX ||
	    !proto_desire_ok(payload, nbytes))
		return -1;
	memset(&frame, 0, sizeof frame);
	memset(msg, 0, sizeof msg);
	frame.magic = PROTO_VIEW_MAGIC;
	frame.version = (uint16_t)PROTO_LAYOUT_VERSION;
	frame.type = (uint16_t)PROTO_VIEW_DESIRE;
	frame.nbytes = nbytes;
	frame.reserved = 0;
	memcpy(msg, &frame, sizeof frame);
	memcpy(msg + sizeof frame, payload, nbytes);
	return send_all(fd, msg, sizeof frame + nbytes);
}

static int send_inspect_request(int fd, const uint8_t *payload, uint32_t nbytes)
{
	struct proto_frame frame;
	uint8_t msg[sizeof frame + DESIRE_PAY_MAX];

	if (payload == NULL || nbytes == 0 || nbytes > DESIRE_PAY_MAX ||
	    !proto_inspect_request_ok(payload, nbytes))
		return -1;
	memset(&frame, 0, sizeof frame);
	memset(msg, 0, sizeof msg);
	frame.magic = PROTO_VIEW_MAGIC;
	frame.version = (uint16_t)PROTO_LAYOUT_VERSION;
	frame.type = (uint16_t)PROTO_VIEW_INSPECT_REQUEST;
	frame.nbytes = nbytes;
	frame.reserved = 0;
	memcpy(msg, &frame, sizeof frame);
	memcpy(msg + sizeof frame, payload, nbytes);
	return send_all(fd, msg, sizeof frame + nbytes);
}

static int gm_name_token(const char *text, uint8_t *dst, uint8_t *len_out)
{
	size_t n;

	if (text == NULL)
		return -1;
	n = strlen(text);
	if (n == 0 || n > 31)
		return -1;
	memset(dst, 0, 32);
	memcpy(dst, text, n);
	*len_out = (uint8_t)n;
	return 0;
}

/* Last '-' whose suffix is a decimal integer >= 1 with no leading zero.
 * The prefix must pass proto_gm_name_ok. soldier-elite-12 is type
 * soldier-elite, ordinal 12.
 */
static int gm_display_token(const char *text, uint8_t *script, uint8_t *script_len,
			    uint32_t *ordinal)
{
	const char *dash;
	const char *suf;
	char *end = NULL;
	unsigned long n;
	size_t pre;

	if (text == NULL)
		return -1;
	dash = strrchr(text, '-');
	if (dash == NULL || dash == text)
		return -1;
	suf = dash + 1;
	if (suf[0] < '1' || suf[0] > '9')
		return -1;
	errno = 0;
	n = strtoul(suf, &end, 10);
	if (errno != 0 || end == suf || *end != '\0' || n < 1ul || n > 4294967295ul)
		return -1;
	pre = (size_t)(dash - text);
	if (pre == 0 || pre > 31)
		return -1;
	memset(script, 0, 32);
	memcpy(script, text, pre);
	*script_len = (uint8_t)pre;
	if (!proto_gm_name_ok(script, *script_len, 32))
		return -1;
	*ordinal = (uint32_t)n;
	return 0;
}

/* A decimal integer >= 1 with no leading zero. */
static int gm_ordinal_token(const char *text, uint32_t *ordinal)
{
	char *end = NULL;
	unsigned long n;

	if (text == NULL || text[0] < '1' || text[0] > '9')
		return -1;
	errno = 0;
	n = strtoul(text, &end, 10);
	if (errno != 0 || end == text || *end != '\0' || n < 1ul || n > 4294967295ul)
		return -1;
	*ordinal = (uint32_t)n;
	return 0;
}

/* 0 filled a frame proto_gm_admin_ok accepts. -1 the line is not a command. */
static int parse_gm_line(const char *line, struct proto_gm_admin *out)
{
	char buf[PROTO_SAY_MAX + 1];
	char *tok[5];
	char *p;
	int nt = 0;

	memset(out, 0, sizeof *out);
	if (line == NULL)
		return -1;
	snprintf(buf, sizeof buf, "%s", line);
	p = buf;
	while (*p == ' ')
		p++;
	while (*p != '\0' && nt < 5) {
		tok[nt++] = p;
		while (*p != '\0' && *p != ' ')
			p++;
		if (*p == ' ') {
			*p++ = '\0';
			while (*p == ' ')
				p++;
		}
	}
	if (*p != '\0')
		return -1;
	if (nt == 2 && strcmp(tok[0], "slots") == 0) {
		out->op = (uint16_t)PROTO_GM_SLOTS;
		if (gm_name_token(tok[1], out->worker, &out->worker_len) != 0)
			return -1;
	} else if (nt == 3 && strcmp(tok[0], "unload") == 0) {
		out->op = (uint16_t)PROTO_GM_UNLOAD;
		if (gm_name_token(tok[1], out->key, &out->key_len) != 0 ||
		    gm_display_token(tok[2], out->script, &out->script_len,
				     &out->ordinal) != 0)
			return -1;
	} else if (nt == 3 && strcmp(tok[0], "drop") == 0) {
		out->op = (uint16_t)PROTO_GM_DROP;
		if (gm_name_token(tok[1], out->key, &out->key_len) != 0 ||
		    gm_display_token(tok[2], out->script, &out->script_len,
				     &out->ordinal) != 0)
			return -1;
	} else if ((nt == 4 || nt == 5) && strcmp(tok[0], "load") == 0) {
		uint32_t rate = 0;

		out->op = (uint16_t)PROTO_GM_LOAD;
		if (gm_ordinal_token(tok[1], &rate) != 0 || rate > PROTO_GM_RATE_MAX)
			return -1;
		out->reserved1 = (uint8_t)rate;
		if (gm_name_token(tok[2], out->key, &out->key_len) != 0 ||
		    gm_name_token(tok[3], out->script, &out->script_len) != 0)
			return -1;
		if (nt == 5) {
			if (strcmp(tok[4], "new") == 0) {
				out->op = (uint16_t)PROTO_GM_LOAD_NEW;
			} else if (gm_ordinal_token(tok[4], &out->ordinal) != 0) {
				return -1;
			}
		}
	} else {
		return -1;
	}
	return proto_gm_admin_ok(out) ? 0 : -1;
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
 * The cell on a movement line is that destination. Harvest
 * follows, then deposit, then the edit commands. AFFORD_CAP
 * holds four moves, eight harvest targets, eight carried
 * items, and the game-master and pickup lines.
 */
enum { MOVE_N = 4, AFFORD_CAP = 48, AFFORD_TEXT = 48 };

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

/* W north +y, D east +x, S south -y, A west -x. */
static int move_step(uint16_t id, int *dx, int *dy)
{
	*dx = 0;
	*dy = 0;
	if (id == (uint16_t)PROTO_ACTION_W) {
		*dy = 1;
		return 1;
	}
	if (id == (uint16_t)PROTO_ACTION_D) {
		*dx = 1;
		return 1;
	}
	if (id == (uint16_t)PROTO_ACTION_S) {
		*dy = -1;
		return 1;
	}
	if (id == (uint16_t)PROTO_ACTION_A) {
		*dx = -1;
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

/* Deposit names come from the cargo array. A missing id is decimal. */
static void cargo_label(const struct view_image *view, uint64_t id,
			char *dst, size_t cap)
{
	uint32_t i;

	if (dst == NULL || cap == 0)
		return;
	for (i = 0; i < view->cargo_count; i++) {
		if (view->cargo[i].object_id != id)
			continue;
		if (view->cargo[i].name[0] != '\0')
			snprintf(dst, cap, "%s", view->cargo[i].name);
		else
			snprintf(dst, cap, "%llu", (unsigned long long)id);
		return;
	}
	snprintf(dst, cap, "%llu", (unsigned long long)id);
}

/* Index matches CLIENT_KEY_*. 0 is unbound. */
static const char *key_word(unsigned char code)
{
	static const char *const words[] = {
		NULL,
		"UP", "DOWN", "LEFT", "RIGHT", "ENTER",
		"F1", "F2", "F3", "F4", "F5", "F6",
		"F7", "F8", "F9", "F10", "F11", "F12"
	};

	if (code == 0 || code >= sizeof words / sizeof words[0])
		return NULL;
	return words[code];
}

/* A trailing space when the bind has a prefix. Empty when it does not. */
static void key_prefix(struct client_key key, char *dst, size_t cap)
{
	const char *word;

	if (cap == 0)
		return;
	dst[0] = '\0';
	if (key.byte != 0) {
		snprintf(dst, cap, "%c ", key.byte);
		return;
	}
	word = key_word(key.code);
	if (word != NULL)
		snprintf(dst, cap, "%s ", word);
}

static int append_labeled_lines(const struct view_image *view, uint16_t id,
				struct client_key key, int from_cargo, int with_cell,
				char lines[][AFFORD_TEXT], int cap, int n)
{
	const struct view_afford *row;
	uint16_t t;

	row = afford_row(view, id);
	if (row == NULL)
		return n;
	for (t = 0; t < row->target_count && n < cap; t++) {
		char label[PROTO_VIEW_NAME_MAX + 1];
		char prefix[8];

		if (from_cargo)
			cargo_label(view, row->targets[t].entity_id, label, sizeof label);
		else
			entity_label(view, row->targets[t].entity_id, label, sizeof label);
		key_prefix(key, prefix, sizeof prefix);
		if (with_cell)
			snprintf(lines[n], AFFORD_TEXT, "%s%s (%d,%d)", prefix, label,
				 (int)row->targets[t].x, (int)row->targets[t].y);
		else if (prefix[0] != '\0')
			snprintf(lines[n], AFFORD_TEXT, "%s%s", prefix, label);
		else
			snprintf(lines[n], AFFORD_TEXT, "%s", label);
		n++;
	}
	return n;
}

static int append_word(struct client_key key, const char *word, char lines[][AFFORD_TEXT],
		       int cap, int n)
{
	char prefix[8];

	if (n >= cap || word == NULL)
		return n;
	key_prefix(key, prefix, sizeof prefix);
	if (prefix[0] != '\0')
		snprintf(lines[n], AFFORD_TEXT, "%s%s", prefix, word);
	else
		snprintf(lines[n], AFFORD_TEXT, "%s", word);
	return n + 1;
}

static int append_moves(const struct view_image *view, uint64_t account,
		       const struct belief_cache *belief, char lines[][AFFORD_TEXT], int cap,
		       int n)
{
	int i;
	int have = 0;
	int32_t bx = 0;
	int32_t by = 0;
	uint16_t side = 200;
	uint16_t wide = 4;

	belief_cache_axes(belief, &side, &wide);
	if (view != NULL && view->ruleset_id == 6u)
		have = player_cell(view, account, &bx, &by);
	for (i = 0; i < MOVE_N && n < cap; i++) {
		const struct view_afford *row;
		uint16_t t;
		int dx = 0;
		int dy = 0;
		int32_t dest_x = 0;
		int32_t dest_y = 0;

		row = afford_row(view, afford_moves[i].id);
		if (row != NULL) {
			for (t = 0; t < row->target_count && n < cap; t++) {
				snprintf(lines[n], AFFORD_TEXT, "%s -> (%d,%d)",
					 afford_moves[i].compass, (int)row->targets[t].x,
					 (int)row->targets[t].y);
				n++;
			}
			if (row->target_count > 0)
				continue;
		}
		if (view != NULL && (view->flags & (uint32_t)PROTO_VIEW_PAUSED) != 0)
			continue;
		if (!have || n >= cap || !move_step(afford_moves[i].id, &dx, &dy))
			continue;
		if (!belief_cardinal(view->cells, view->cell_count, bx, by, dx, dy, side, wide,
				     &dest_x, &dest_y))
			continue;
		snprintf(lines[n], AFFORD_TEXT, "%s -> (%d,%d)", afford_moves[i].compass,
			 (int)dest_x, (int)dest_y);
		n++;
	}
	return n;
}

static int pause_on_gm_list(const struct view_image *view)
{
	return view != NULL && (view->flags & (uint32_t)PROTO_VIEW_PAUSE_GM) != 0;
}

static int append_pause_lines(const struct view_image *view, char lines[][AFFORD_TEXT], int cap,
			      int n)
{
	if (afford_row(view, (uint16_t)PROTO_ACTION_PAUSE) != NULL)
		n = append_word(client_binds.by_action[PROTO_ACTION_PAUSE], "pause", lines, cap, n);
	if (afford_row(view, (uint16_t)PROTO_ACTION_UNPAUSE) != NULL)
		n = append_word(client_binds.by_action[PROTO_ACTION_UNPAUSE], "unpause", lines, cap,
				n);
	return n;
}

static int append_field_lines(const struct view_image *view, char lines[][AFFORD_TEXT], int cap,
			      int n)
{
	n = append_labeled_lines(view, (uint16_t)PROTO_ACTION_PICKUP,
				 client_binds.by_action[PROTO_ACTION_PICKUP], 0, 1, lines, cap, n);
	n = append_labeled_lines(view, (uint16_t)PROTO_ACTION_DROP,
				 client_binds.by_action[PROTO_ACTION_DROP], 1, 0, lines, cap, n);
	if (!pause_on_gm_list(view))
		n = append_pause_lines(view, lines, cap, n);
	return n;
}

/* Kick, destroy, death, scan, trace, and target. A game master
 * is the only account that receives these rows. Pause and unpause
 * join this list when the snapshot says the pause switch is gm.
 * Each of those is one word. Create and terrain stay colon
 * commands and are not listed. The marker target is not printed.
 */
static int format_gm_affordances(const struct view_image *view, char lines[][AFFORD_TEXT], int cap)
{
	int n = 0;

	if (cap < 1)
		return 0;
	if (afford_row(view, (uint16_t)PROTO_ACTION_KICK) != NULL)
		n = append_word(client_binds.by_action[PROTO_ACTION_KICK], "kick", lines, cap, n);
	if (afford_row(view, (uint16_t)PROTO_ACTION_DESTROY) != NULL)
		n = append_word(client_binds.by_action[PROTO_ACTION_DESTROY], "destroy", lines,
				cap, n);
	if (afford_row(view, (uint16_t)PROTO_ACTION_DEATH) != NULL)
		n = append_word(client_binds.by_action[PROTO_ACTION_DEATH], "death", lines, cap,
				n);
	if (afford_row(view, (uint16_t)PROTO_ACTION_SCAN) != NULL)
		n = append_word(client_binds.by_action[PROTO_ACTION_SCAN], "scan", lines, cap, n);
	if (afford_row(view, (uint16_t)PROTO_ACTION_TRACE_MODE) != NULL)
		n = append_word(client_binds.by_action[PROTO_ACTION_TRACE_MODE], "trace", lines,
				cap, n);
	if (afford_row(view, (uint16_t)PROTO_ACTION_TRACE_TARGET) != NULL)
		n = append_word(client_binds.by_action[PROTO_ACTION_TRACE_TARGET], "target",
				lines, cap, n);
	if (pause_on_gm_list(view))
		n = append_pause_lines(view, lines, cap, n);
	return n;
}

/* Movement, harvest, attack, withdraw, deposit, pickup, drop,
 * and pause. Attack names another living body and prints that
 * cell. Withdraw names an item in another pack and prints that
 * pack's cell. Pause leaves this list when the pause switch is gm.
 */
static int format_player_affordances(const struct view_image *view, uint64_t account,
				     const struct belief_cache *belief,
				     char lines[][AFFORD_TEXT], int cap)
{
	int n = 0;

	if (cap < 1)
		return 0;
	n = append_moves(view, account, belief, lines, cap, n);
	n = append_labeled_lines(view, (uint16_t)PROTO_ACTION_HARVEST,
				 client_binds.by_action[PROTO_ACTION_HARVEST], 0, 1, lines, cap, n);
	n = append_labeled_lines(view, (uint16_t)PROTO_ACTION_ATTACK,
				 client_binds.by_action[PROTO_ACTION_ATTACK], 0, 1, lines, cap, n);
	n = append_labeled_lines(view, (uint16_t)PROTO_ACTION_WITHDRAW,
				 client_binds.by_action[PROTO_ACTION_WITHDRAW], 0, 1, lines, cap,
				 n);
	n = append_labeled_lines(view, (uint16_t)PROTO_ACTION_DEPOSIT,
				 client_binds.by_action[PROTO_ACTION_DEPOSIT], 1, 1, lines, cap, n);
	return append_field_lines(view, lines, cap, n);
}

/* Pipe order. Movement, harvest, attack, withdraw, deposit, the
 * game-master rows, then pickup and drop. Pause follows drop,
 * or the game-master rows when the pause switch is gm.
 */
static int format_affordances(const struct view_image *view, uint64_t account,
			     const struct belief_cache *belief, char lines[][AFFORD_TEXT], int cap)
{
	int n = 0;

	if (cap < 1)
		return 0;
	n = append_moves(view, account, belief, lines, cap, n);
	n = append_labeled_lines(view, (uint16_t)PROTO_ACTION_HARVEST,
				 client_binds.by_action[PROTO_ACTION_HARVEST], 0, 1, lines, cap, n);
	n = append_labeled_lines(view, (uint16_t)PROTO_ACTION_ATTACK,
				 client_binds.by_action[PROTO_ACTION_ATTACK], 0, 1, lines, cap, n);
	n = append_labeled_lines(view, (uint16_t)PROTO_ACTION_WITHDRAW,
				 client_binds.by_action[PROTO_ACTION_WITHDRAW], 0, 1, lines, cap,
				 n);
	n = append_labeled_lines(view, (uint16_t)PROTO_ACTION_DEPOSIT,
				 client_binds.by_action[PROTO_ACTION_DEPOSIT], 1, 1, lines, cap, n);
	n = format_gm_affordances(view, lines + n, cap - n) + n;
	return append_field_lines(view, lines, cap, n);
}

static int view_has_cell(const struct view_image *view, int32_t x, int32_t y)
{
	uint32_t i;

	for (i = 0; i < view->cell_count; i++) {
		if (view->cells[i].x == x && view->cells[i].y == y)
			return 1;
	}
	return 0;
}

static const struct proto_map_object *own_object(const struct view_image *view,
						 uint64_t account)
{
	uint64_t id = PROTO_PLAYER_OBJECT_BASE + account;
	uint32_t i;

	if (view == NULL)
		return NULL;
	for (i = 0; i < view->object_count; i++) {
		if (view->objects[i].object_id == id)
			return &view->objects[i];
	}
	return NULL;
}

/* The positioned body when the wire still has it. A carried body
 * is omitted. The ruleset 6 window is already centered on the holder.
 */
static int player_cell(const struct view_image *view, uint64_t account, int32_t *x, int32_t *y)
{
	const struct proto_map_object *obj = own_object(view, account);

	if (obj != NULL) {
		*x = obj->x;
		*y = obj->y;
		return 1;
	}
	if (view != NULL && view->have_window && view->ruleset_id == 6u) {
		*x = view->origin_x + (int32_t)PROTO_VIEW6_CENTER;
		*y = view->origin_y + (int32_t)PROTO_VIEW6_CENTER;
		return 1;
	}
	return 0;
}

/* Harvest, attack, and pickup stay live only while several
 * targets are published. Kick, destroy, death, drop, trace, and
 * target stay live while the action id is still offered.
 * command_allowed is the wrong test for harvest and attack: it
 * is true only for one target.
 * Create, spawn, and terrain keep their cursor on place_wait.
 */
static int aim_still(const struct view_image *view, uint16_t id)
{
	const struct view_afford *row;

	if (!afforded(view, id))
		return 0;
	if (id == (uint16_t)PROTO_ACTION_HARVEST || id == (uint16_t)PROTO_ACTION_WITHDRAW ||
	    id == (uint16_t)PROTO_ACTION_ATTACK || id == (uint16_t)PROTO_ACTION_PICKUP) {
		row = afford_row(view, id);
		return row != NULL && row->target_count > 1;
	}
	return 1;
}

/* A listed entity. x and y are that target's cell, which is 0,0
 * when the id is a designation, a terrain, or a carried item.
 */
static int afford_entity(const struct view_image *view, uint16_t id, uint64_t entity,
			 int32_t *x, int32_t *y)
{
	const struct view_afford *row;
	uint16_t t;

	if (entity == 0)
		return 0;
	row = afford_row(view, id);
	if (row == NULL)
		return 0;
	for (t = 0; t < row->target_count; t++) {
		if (row->targets[t].entity_id != entity)
			continue;
		if (x != NULL)
			*x = row->targets[t].x;
		if (y != NULL)
			*y = row->targets[t].y;
		return 1;
	}
	return 0;
}

static int target_at(const struct view_image *view, uint16_t id, int32_t x, int32_t y,
		    uint64_t *entity)
{
	const struct view_afford *row;
	uint16_t t;

	row = afford_row(view, id);
	if (row == NULL)
		return 0;
	for (t = 0; t < row->target_count; t++) {
		if (row->targets[t].entity_id == 0 || row->targets[t].x != x ||
		    row->targets[t].y != y)
			continue;
		if (entity != NULL)
			*entity = row->targets[t].entity_id;
		return 1;
	}
	return 0;
}

static int deposit_has(const struct view_image *view, uint64_t id)
{
	const struct view_afford *row;
	uint16_t t;

	if (id == 0)
		return 0;
	row = afford_row(view, (uint16_t)PROTO_ACTION_DEPOSIT);
	if (row == NULL)
		return 0;
	for (t = 0; t < row->target_count; t++) {
		if (row->targets[t].entity_id == id)
			return 1;
	}
	return 0;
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

/* A ruleset6 move is sent when that action has a target, or when
 * the live window cell in that direction is coast, plains, or
 * forest. The second case is not written into the affordance list.
 * A paused snapshot does not invent that step. A published target
 * still sends. Harvest and attack are sent only when the set
 * names exactly one entity. Deposit is sent when the set names
 * at least one carried item.
 */
static int command_allowed(const struct view_image *view, uint64_t account,
			   const struct belief_cache *belief, uint16_t id)
{
	const struct view_afford *row;
	int dx = 0;
	int dy = 0;

	if (ruleset_rich(view->ruleset_id) && move_step(id, &dx, &dy)) {
		int32_t bx;
		int32_t by;
		int32_t dest_x;
		int32_t dest_y;
		uint16_t side;
		uint16_t wide;

		if (move_in_set(view, id))
			return 1;
		if ((view->flags & (uint32_t)PROTO_VIEW_PAUSED) != 0)
			return 0;
		if (!player_cell(view, account, &bx, &by))
			return 0;
		belief_cache_axes(belief, &side, &wide);
		return belief_cardinal(view->cells, view->cell_count, bx, by, dx, dy, side, wide,
				       &dest_x, &dest_y);
	}
	if (!afforded(view, id))
		return 0;
	if (id == PROTO_ACTION_HARVEST || id == PROTO_ACTION_WITHDRAW ||
	    id == PROTO_ACTION_ATTACK)
		return one_entity(view, id, NULL);
	if (id == PROTO_ACTION_DEPOSIT) {
		row = afford_row(view, id);
		return row != NULL && row->target_count >= 1;
	}
	if (ruleset_rich(view->ruleset_id) && is_move(id))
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

enum { PLAY_QCAP = 8, SAY_QCAP = 4, GM_QCAP = 4, KNOWN_CASTE_CAP = 128 };

struct known_caste {
	char key[32];
	char display[64];
	uint32_t id;
};

struct play_cmd {
	uint16_t id;
	uint16_t kind;
	uint64_t typed;
	int32_t x;
	int32_t y;
	int have_cell;
};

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
	char display_name[PROTO_USERNAME_MAX + 1u];
	char team_name[PROTO_TEAM_NAME_MAX + 1u];
	char gamename[33];
	int gm;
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
	struct play_cmd q[PLAY_QCAP];
	int qh;
	int qt;
	int qn;
	int32_t cursor_x;
	int32_t cursor_y;
	int cursor_live;
	int esc_state;
	int esc_n;
	unsigned char esc_buf[16];
	uint16_t aim_action;
	uint16_t arg_action;
	uint64_t arg_value;
	int arg_digits;
	int saying;
	int say_len;
	char say_text[PROTO_CHAT_MAX + 1];
	uint8_t chat_scope;
	char chat_target_name[PROTO_USERNAME_MAX + 1u];
	struct {
		uint8_t scope;
		char target_name[PROTO_USERNAME_MAX + 1u];
		uint16_t len;
		char text[PROTO_CHAT_MAX];
	} chat_q[SAY_QCAP];
	int say_qh;
	int say_qt;
	int say_qn;
	int gming;
	struct proto_gm_admin gm_q[GM_QCAP];
	int gm_qh;
	int gm_qt;
	int gm_qn;
	struct {
		uint32_t nbytes;
		uint8_t bytes[DESIRE_PAY_MAX];
	} desire_q[DESIRE_QCAP];
	int desire_qh;
	int desire_qt;
	int desire_qn;
	struct {
		uint32_t nbytes;
		uint8_t bytes[DESIRE_PAY_MAX];
	} request_q[DESIRE_QCAP];
	int request_qh;
	int request_qt;
	int request_qn;
	uint64_t selected_id;
	int hold;
	uint32_t hold_len;
	char hold_text[PROTO_SCAN_MAX + 1u];
	struct termios saved_termios;
	int termios_ok;
	sigset_t old_mask;
	int mask_set;
	struct known_caste known[KNOWN_CASTE_CAP];
	int known_n;
	int spawn_wait;
	uint32_t spawn_caste;
	uint16_t spawn_kind;
	int place_wait;
	uint16_t place_action;
	uint64_t place_value;
	struct belief_cache *belief;
	int map_open;
	int32_t map_x;
	int32_t map_y;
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
	if (id == PROTO_ACTION_ATTACK)
		return "attack";
	if (id == PROTO_ACTION_DEPOSIT)
		return "deposit";
	if (id == PROTO_ACTION_WITHDRAW)
		return "withdraw";
	if (id == PROTO_ACTION_KICK)
		return "kick";
	if (id == PROTO_ACTION_DESTROY)
		return "destroy";
	if (id == PROTO_ACTION_DEATH)
		return "death";
	if (id == PROTO_ACTION_SCAN)
		return "scan";
	if (id == PROTO_ACTION_CREATE)
		return "create";
	if (id == PROTO_ACTION_SPAWN)
		return "spawn";
	if (id == PROTO_ACTION_MODIFY_TERRAIN)
		return "terrain";
	if (id == PROTO_ACTION_SPAWNUNIT)
		return "birth";
	if (id == PROTO_ACTION_PICKUP)
		return "pickup";
	if (id == PROTO_ACTION_DROP)
		return "drop";
	if (id == PROTO_ACTION_TRACE_MODE)
		return "trace";
	if (id == PROTO_ACTION_TRACE_TARGET)
		return "target";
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

/* A success id is the minted object, the body that died, or the
 * account already stored for kick and destroy. Create and spawn
 * print the kind in front of that id. Birth prints the designation,
 * then the caste, then the id. Other verbs keep a target on the
 * row and do not print it. A refusal prints no number.
 */
static int result_names_body(uint16_t id)
{
	return id == (uint16_t)PROTO_ACTION_CREATE || id == (uint16_t)PROTO_ACTION_SPAWN ||
	       id == (uint16_t)PROTO_ACTION_SPAWNUNIT || id == (uint16_t)PROTO_ACTION_DEATH ||
	       id == (uint16_t)PROTO_ACTION_KICK || id == (uint16_t)PROTO_ACTION_DESTROY;
}

static void format_result(char *dst, size_t cap, const struct view_result *row)
{
	char idbuf[32];
	char who[PROTO_USERNAME_MAX + 1];
	const char *action;
	const char *word;
	int n;

	if (dst == NULL || cap == 0)
		return;
	dst[0] = '\0';
	if (row->gm_note) {
		n = snprintf(dst, cap, "%s", row->say_text);
		if (n < 0)
			dst[0] = '\0';
		return;
	}
	if (row->say_account != 0) {
		if (row->say_name[0] != '\0')
			snprintf(who, sizeof who, "%s", row->say_name);
		else
			snprintf(who, sizeof who, "%llu",
				 (unsigned long long)row->say_account);
		n = snprintf(dst, cap, "%s: %s", who, row->say_text);
		if (n < 0)
			dst[0] = '\0';
		return;
	}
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
	if (n < 0 || (size_t)n >= cap)
		dst[0] = '\0';
	else if (row->result_code == (uint16_t)PROTO_RESULT_OK && row->target_id != 0 &&
		 result_names_body(row->action_id)) {
		int m;

		if (row->action_id == (uint16_t)PROTO_ACTION_CREATE ||
		    row->action_id == (uint16_t)PROTO_ACTION_SPAWN)
			m = snprintf(dst + n, cap - (size_t)n, " %u %llu", row->detail,
				     (unsigned long long)row->target_id);
		else if (row->action_id == (uint16_t)PROTO_ACTION_SPAWNUNIT)
			m = snprintf(dst + n, cap - (size_t)n, " %u %u %llu",
				     (unsigned)row->birth_type, row->detail,
				     (unsigned long long)row->target_id);
		else
			m = snprintf(dst + n, cap - (size_t)n, " %llu",
				     (unsigned long long)row->target_id);
		if (m < 0)
			dst[0] = '\0';
	}
}

enum { RESULT_ROWS = 4 };

/* Player list on the left, under the title. The width is the
 * longest line, and it stops before the live 9x9. Cargo continues
 * under that list. Game-master rows stay on the right. Four result
 * rows sit above the prompt, with no heading.
 */
enum { AFFORD_WIDTH = 40 };

/* Columns the player affordance pane occupies. The right edge is
 * the longer of the title and the indented lines, and never past
 * AFFORD_WIDTH or max_cols.
 */
static int afford_pane_width(const struct view_image *view, uint64_t account,
			    const struct belief_cache *belief, int max_cols)
{
	char text[AFFORD_CAP][AFFORD_TEXT];
	int width = (int)strlen(" Affordances");
	int n;
	int i;

	if (max_cols < 1)
		return 0;
	n = format_player_affordances(view, account, belief, text, AFFORD_CAP);
	if (n == 0) {
		int line = 1 + (int)strlen("none");

		if (line > width)
			width = line;
	} else {
		for (i = 0; i < n; i++) {
			int line = 1 + (int)strlen(text[i]);

			if (line > width)
				width = line;
		}
	}
	if (width > AFFORD_WIDTH)
		width = AFFORD_WIDTH;
	if (width > max_cols)
		width = max_cols;
	return width;
}

static void write_affordance_text(const struct view_image *view, uint64_t account,
				 const struct belief_cache *belief)
{
	char lines[AFFORD_CAP][AFFORD_TEXT];
	int n;
	int i;

	n = format_affordances(view, account, belief, lines, AFFORD_CAP);
	fputs("affordances\n", stdout);
	if (n == 0) {
		fputs("none\n", stdout);
		return;
	}
	for (i = 0; i < n; i++)
		printf("%s\n", lines[i]);
}

/* Rows used, including the title. 0 when the pane does not fit.
 * Only those rows are cleared, so the map shows under a short list.
 */
static int paint_affordance_pane(const struct view_image *view, uint64_t account,
				 const struct belief_cache *belief, int top, int limit, int col,
				 int max_cols)
{
	char text[AFFORD_CAP][AFFORD_TEXT];
	int n;
	int i;
	int width;
	int rows;
	int text_col;
	int text_w;

	if (max_cols < 1 || top >= limit)
		return 0;
	width = afford_pane_width(view, account, belief, max_cols);
	n = format_player_affordances(view, account, belief, text, AFFORD_CAP);
	rows = 1 + (n == 0 ? 1 : n);
	if (top + rows > limit)
		rows = limit - top;
	if (rows < 1 || width < 1)
		return 0;
	for (i = 0; i < rows; i++)
		mvhline(top + i, col, ' ', width);
	attron(A_REVERSE);
	mvaddnstr(top, col, " Affordances", width);
	attroff(A_REVERSE);
	if (rows < 2)
		return rows;
	text_col = col + 1;
	text_w = width - 1;
	if (text_w < 1) {
		text_col = col;
		text_w = width;
	}
	if (n == 0) {
		mvaddnstr(top + 1, text_col, "none", text_w);
		return rows;
	}
	for (i = 0; i < n && i + 1 < rows; i++)
		mvaddnstr(top + 1 + i, text_col, text[i], text_w);
	return rows;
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

static void format_cargo_line(char *dst, size_t cap, const struct view_cargo_item *item,
			      int marked)
{
	char idname[32];
	const char *name;

	if (dst == NULL || cap == 0)
		return;
	if (item->name[0] != '\0')
		name = item->name;
	else {
		snprintf(idname, sizeof idname, "%llu", (unsigned long long)item->object_id);
		name = idname;
	}
	snprintf(dst, cap, "%s%s kind %u qty %d id %llu", marked ? "> " : "  ", name,
		 item->designation_id, item->quantity, (unsigned long long)item->object_id);
}

/* Title of the curses cargo pane. Empty, full, and a pack with a
 * free slot are three headings. Item lines stay under the heading.
 */
static const char *cargo_title(uint32_t count, uint32_t cap)
{
	if (count == 0)
		return "cargo: empty";
	if (cap != 0 && count >= cap)
		return "cargo: full";
	return "cargo:";
}

/* The cursor cell holds exactly one hall or bag, and that pack
 * was stored. Otherwise the observer pack stays on the pane.
 */
static const struct view_container *cursor_container(const struct view_image *view, int live,
						    int32_t x, int32_t y)
{
	const struct view_container *pack = NULL;
	uint32_t i;
	int hits = 0;

	if (!live || view == NULL)
		return NULL;
	for (i = 0; i < view->object_count && i < PROTO_VIEW_MAX_OBJECTS; i++) {
		const struct proto_map_object *obj = &view->objects[i];
		uint32_t k;

		if (obj->x != x || obj->y != y)
			continue;
		if (obj->designation_id != 20u && obj->designation_id != 22u)
			continue;
		if ((obj->flags & (uint32_t)PROTO_OBJECT_CARRIED) != 0)
			continue;
		hits++;
		if (hits > 1)
			return NULL;
		for (k = 0; k < view->container_count && k < VIEW_CONTAINER_CAP; k++) {
			if (view->containers[k].object_id == obj->object_id) {
				pack = &view->containers[k];
				break;
			}
		}
	}
	if (hits != 1)
		return NULL;
	return pack;
}

/* Game-master rows, flush to the right edge, on the row under the
 * status bar. No title. min_col is the first column the list may
 * use, so a long line does not cross the live 9x9. A short screen
 * clips the tail.
 */
static void paint_gm_table(const struct view_image *view, int top, int row_limit, int cols,
			   int min_col)
{
	char text[AFFORD_CAP][AFFORD_TEXT];
	int n;
	int rows;
	int i;

	if (cols < 1 || top >= row_limit || min_col >= cols)
		return;
	if (min_col < 0)
		min_col = 0;
	n = format_gm_affordances(view, text, AFFORD_CAP);
	if (n == 0)
		return;
	rows = n;
	if (top + rows > row_limit)
		rows = row_limit - top;
	for (i = 0; i < rows; i++) {
		int len = (int)strlen(text[i]);
		int x;
		int skip = 0;

		if (len > cols)
			len = cols;
		x = cols - len;
		if (x < min_col) {
			skip = min_col - x;
			if (skip >= len)
				continue;
			x = min_col;
		}
		mvaddnstr(top + i, x, text[i] + skip, len - skip);
	}
}

/* Cargo pane under the affordance list, in the same left column.
 * The heading is reverse video. Item lines are regular video and
 * run downward, one per carried item, until the result rows. A
 * short screen keeps the heading and clips the highest indexes.
 */
static void paint_cargo(const struct view_image *view, uint64_t selected,
			int top, int row_limit, int col, int max_cols, int cursor_live,
			int32_t cursor_x, int32_t cursor_y)
{
	char line[128];
	const char *title;
	const struct view_container *box;
	const struct view_cargo_item *items;
	uint32_t count;
	uint32_t cap;
	int width;
	int rows;
	int shown;
	int i;

	if (max_cols < 1 || top >= row_limit)
		return;
	box = cursor_container(view, cursor_live, cursor_x, cursor_y);
	if (box != NULL) {
		items = box->items;
		count = box->count;
		cap = box->cap;
	} else {
		items = view->cargo;
		count = view->cargo_count;
		cap = view->cargo_cap;
	}
	width = (int)strlen(cargo_title(count, cap));
	for (i = 0; i < (int)count; i++) {
		int line_w;

		format_cargo_line(line, sizeof line, &items[i], 0);
		line_w = (int)strlen(line);
		if (line_w > width)
			width = line_w;
	}
	if (width > max_cols)
		width = max_cols;
	if (width < 1)
		return;
	title = cargo_title(count, cap);
	rows = 1;
	if (count > 0)
		rows += (int)count;
	if (top + rows > row_limit)
		rows = row_limit - top;
	if (rows < 1)
		return;
	for (i = 0; i < rows; i++)
		mvhline(top + i, col, ' ', width);
	attron(A_REVERSE);
	mvaddnstr(top, col, title, width);
	attroff(A_REVERSE);
	if (rows < 2 || count == 0)
		return;
	shown = rows - 1;
	if (shown > (int)count)
		shown = (int)count;
	for (i = 0; i < shown; i++) {
		format_cargo_line(line, sizeof line, &items[i], items[i].object_id == selected);
		mvaddnstr(top + 1 + i, col, line, width);
	}
}

/* The left text stays on the left. A game master also gets GM
 * at the right edge. The kind is the HELLO token.
 */
static void paint_top_bar(const char *left, int gm, int cols)
{
	int room;

	if (cols < 1)
		return;
	attron(A_REVERSE);
	mvhline(0, 0, ' ', cols);
	room = cols;
	if (gm && cols >= 2) {
		room = cols - 3;
		if (room < 0)
			room = 0;
		mvaddnstr(0, cols - 2, "GM", 2);
	}
	if (room > 0 && left != NULL)
		mvaddnstr(0, 0, left, room);
	attroff(A_REVERSE);
}

static void draw_hold(const char *text, uint32_t n)
{
	int cols;
	int lines;
	int row = 0;
	uint32_t i = 0;

	cols = COLS;
	lines = LINES;
	if (cols < 1 || lines < 1)
		return;
	erase();
	while (i < n && row < lines) {
		uint32_t start = i;
		int len;

		while (i < n && text[i] != '\n')
			i++;
		len = (int)(i - start);
		if (len > cols)
			len = cols;
		if (len > 0)
			mvaddnstr(row, 0, text + start, len);
		if (i < n && text[i] == '\n')
			i++;
		row++;
	}
	refresh();
}

/* Redirected stdout prints the scan once, then the map. Clear the
 * hold only when no newer text arrived during the write, so a
 * second scan is not dropped.
 */
static void print_hold_text(struct play_state *st, const char *text, uint32_t n,
			    uint64_t seen)
{
	if (n > 0) {
		fwrite(text, 1, n, stdout);
		if (text[n - 1] != '\n')
			fputc('\n', stdout);
	}
	fflush(stdout);
	pthread_mutex_lock(&st->mu);
	if (st->tick == seen) {
		st->hold = 0;
		st->hold_len = 0;
		st->hold_text[0] = '\0';
	}
	pthread_mutex_unlock(&st->mu);
}

/* The player sits on the terminal center when the live 9x9 fits
 * between the title and the result rows. A short screen shifts
 * that cell so the 9x9 stays above the results. left_max is the
 * first column of the 9x9. gm_min is the first column after it.
 */
static void play_metrics(int lines, int cols, int *want_col, int *want_row,
			 int *result_top, int *result_h, int *left_max, int *gm_min)
{
	int body;
	int half;
	int top;
	int height;
	int row;
	int lo;
	int hi;

	*want_col = 0;
	*want_row = 0;
	*result_top = 1;
	*result_h = 0;
	*left_max = 0;
	*gm_min = cols > 0 ? cols : 0;
	if (lines < 2 || cols < 1)
		return;
	body = lines - 2;
	height = RESULT_ROWS;
	if (height > body)
		height = body;
	*result_h = height;
	top = lines - 1 - height;
	*result_top = top;
	*want_col = cols / 2;
	row = lines / 2;
	half = (int)(PROTO_VIEW6_SIDE / 2u);
	lo = 1 + half;
	hi = top - 1 - half;
	if (lo <= hi) {
		if (row < lo)
			row = lo;
		if (row > hi)
			row = hi;
	} else if (top > 1) {
		row = 1 + (top - 1) / 2;
	}
	*want_row = row;
	*left_max = *want_col - half;
	if (*left_max < 1)
		*left_max = 1;
	if (*left_max > cols)
		*left_max = cols;
	*gm_min = *want_col + half + 1;
	if (*gm_min < 0)
		*gm_min = 0;
	if (*gm_min > cols)
		*gm_min = cols;
}

/* Four result lines. The oldest of that window is the top row.
 * No heading. An empty row stays a reverse blank so the band
 * keeps its height.
 */
static void paint_results(const struct view_image *view, int top, int rows, int cols)
{
	uint32_t start = 0;
	uint32_t i;
	int row;
	int nlines = 0;

	if (rows < 1 || cols < 1)
		return;
	if (view->result_count > (uint32_t)rows)
		start = view->result_count - (uint32_t)rows;
	for (row = 0; row < rows; row++) {
		attron(A_REVERSE);
		mvhline(top + row, 0, ' ', cols);
		attroff(A_REVERSE);
	}
	for (i = start; i < view->result_count && nlines < rows; i++) {
		char linebuf[160];

		format_result(linebuf, sizeof linebuf, &view->results[i]);
		mvaddnstr(top + nlines, 1, linebuf, cols > 1 ? cols - 1 : cols);
		nlines++;
	}
}

/* Belief map across the whole terminal. A kind-30 body is on
 * (player_col, player_row) and its glyph replaces that cell.
 * A carried body is absent. The window center, the holder, is
 * placed on that same screen cell and the holder glyph stays.
 * Cells in the live 9x9 are full intensity, except a fogged cell
 * whose remembered glyph is dim. Every other drawn cell is dim.
 * 0 painted. -1 there is no ready cache.
 */
static int live_material(const struct view_image *view, int32_t x, int32_t y, uint32_t *out)
{
	uint32_t i;

	if (view == NULL || !view->have_window)
		return 0;
	for (i = 0; i < view->cell_count && i < PROTO_VIEW_MAX_CELLS; i++) {
		if (view->cells[i].x != x || view->cells[i].y != y)
			continue;
		if (out != NULL)
			*out = view->cells[i].material_id;
		return 1;
	}
	return 0;
}
static int paint_play_map(const struct play_state *st, const struct view_image *view,
			  int cols, int lines, int player_col, int player_row,
			  int cursor_live, int32_t cursor_x, int32_t cursor_y)
{
	uint32_t vw;
	uint32_t vh;
	char *chars;
	uint8_t *dim;
	const struct proto_map_object *self;
	int have_player = 0;
	int32_t px = 0;
	int32_t py = 0;
	char glyph = '@';
	int have_live = 0;
	int32_t live_x = 0;
	int32_t live_y = 0;
	int32_t view_x = 0;
	int32_t view_y = 0;
	uint32_t row;
	uint32_t col;

	if (st->belief == NULL || !belief_cache_ready(st->belief) || cols < 1 || lines < 1)
		return -1;
	if (player_col < 0 || player_row < 0)
		return -1;
	vw = (uint32_t)cols;
	vh = (uint32_t)lines;
	chars = malloc((size_t)vw * (size_t)vh);
	dim = malloc((size_t)vw * (size_t)vh);
	if (chars == NULL || dim == NULL) {
		free(chars);
		free(dim);
		return -1;
	}
	self = own_object(view, st->account);
	if (self != NULL && self->designation_id == 30u) {
		have_player = 1;
		px = self->x;
		py = self->y;
		glyph = belief_player_glyph(self->object_id);
	}
	{
		int32_t body_x = 0;
		int32_t body_y = 0;
		int have_body = player_cell(view, st->account, &body_x, &body_y);

		if (view->have_window && view->ruleset_id == 6u) {
			have_live = 1;
			live_x = view->origin_x;
			live_y = view->origin_y;
		}
		/* A standing corpse is still in the object list. Leave that
		 * camera where it was. Only a missing body uses the window.
		 */
		if (have_player || (self == NULL && have_body)) {
			int32_t place_x = have_player ? px : body_x;
			int32_t place_y = have_player ? py : body_y;

			belief_cache_place(place_x, place_y, vw, vh, (uint32_t)player_col,
					   (uint32_t)player_row, &view_x, &view_y);
		}
		if (belief_cache_paint(st->belief, view_x, view_y, vw, vh, have_live, live_x,
				       live_y, have_player, px, py, glyph, chars, dim) != 0) {
			free(chars);
			free(dim);
			return -1;
		}
	}
	for (row = 0; row < vh; row++) {
		for (col = 0; col < vw; col++) {
			size_t at = (size_t)row * vw + col;

			if (chars[at] == ' ')
				continue;
			if (have_live) {
				int32_t wx = view_x + (int32_t)col;
				int32_t wy = view_y + (int32_t)vh - 1 - (int32_t)row;
				uint32_t material = 0;

				if (live_material(view, wx, wy, &material) && material == 0)
					dim[at] = 1;
			}
			if (dim[at] != 0)
				attron(A_DIM);
			mvaddch((int)row, (int)col, (chtype)(unsigned char)chars[at]);
			if (dim[at] != 0)
				attroff(A_DIM);
		}
	}
	if (cursor_live) {
		int sc = (int)(cursor_x - view_x);
		int sr = (int)vh - 1 - (int)(cursor_y - view_y);

		if (sc >= 0 && sr >= 0 && sc < cols && sr < lines) {
			char ch = chars[(size_t)sr * vw + (size_t)sc];

			attron(A_REVERSE);
			mvaddch(sr, sc, (chtype)(unsigned char)ch);
			attroff(A_REVERSE);
		}
	}
	free(chars);
	free(dim);
	return 0;
}

/* The live 9x9, centered on the same screen cell. A space is fog.
 * It is not drawn, so a remembered glyph underneath stays. The
 * cursor cell is drawn in reverse when the live glyph is visible.
 */
static void paint_live_grid(const char *image, const struct view_image *view,
			    int cols, int lines, int want_col, int want_row,
			    int cursor_live, int32_t cursor_x, int32_t cursor_y)
{
	int side = (int)PROTO_VIEW6_SIDE;
	int stride = side + 1;
	int origin_col = want_col - side / 2;
	int origin_row = want_row - side / 2;
	int row;
	int col;

	for (row = 0; row < side; row++) {
		int sr = origin_row + row;

		if (sr < 0 || sr >= lines)
			continue;
		for (col = 0; col < side; col++) {
			int sc = origin_col + col;
			int off = row * stride + col;
			char ch;

			if (sc < 0 || sc >= cols)
				continue;
			ch = image[off];
			if (ch == '\0' || ch == '\n' || ch == ' ')
				continue;
			mvaddch(sr, sc, (chtype)(unsigned char)ch);
		}
	}
	if (!cursor_live || !view->have_window)
		return;
	{
		int lx = (int)(cursor_x - view->origin_x);
		int ly = (int)(cursor_y - view->origin_y);
		int grow;
		int off;
		int sr;
		int sc;

		if (lx < 0 || ly < 0 || lx >= side || ly >= side)
			return;
		grow = (side - 1) - ly;
		off = grow * stride + lx;
		sr = origin_row + grow;
		sc = origin_col + lx;
		if (sr < 0 || sr >= lines || sc < 0 || sc >= cols)
			return;
		if (image[off] == '\0' || image[off] == '\n' || image[off] == ' ')
			return;
		attron(A_REVERSE);
		mvaddch(sr, sc, (chtype)(unsigned char)image[off]);
		attroff(A_REVERSE);
	}
}

static void draw_curses(const struct play_state *st,
			const struct view_image *view, const char *status,
			uint64_t selected, int cursor_live, int entry,
			int32_t cursor_x, int32_t cursor_y, const char *prompt,
			int gm_line)
{
	char image[65536];
	char top[256];
	int cols;
	int lines;
	int rich;

	rich = ruleset_rich(view->ruleset_id);
	if (!rich && render_view(st->rules, image, sizeof image, view, st->account) != 0)
		return;
	cols = COLS;
	lines = LINES;
	if (cols < 1 || lines < 1)
		return;
	erase();
	{
		const char *name = st->display_name[0] != '\0' ? st->display_name
							       : st->username;
		const struct proto_map_object *self = own_object(view, st->account);
		char vitals[24];
		int n = 0;

		vitals[0] = '\0';
		if (self != NULL && self->agent_mark == 1)
			snprintf(vitals, sizeof vitals, "H%u T%u U%u", self->health,
				 self->thirst, self->hunger);
		if (rich) {
			if (st->team_name[0] != '\0')
				n = snprintf(top, sizeof top, " %s [%s]", name, st->team_name);
			else
				n = snprintf(top, sizeof top, " %s", name);
			if (n > 0 && (size_t)n < sizeof top && vitals[0] != '\0')
				n += snprintf(top + n, sizeof top - (size_t)n, "  %s",
					      vitals);
			if (n > 0 && (size_t)n < sizeof top)
				n += snprintf(top + n, sizeof top - (size_t)n,
					      "  %s  tick %llu", st->gamename,
					      (unsigned long long)view->sim_tick);
			if (n > 0 && (size_t)n < sizeof top) {
				int32_t bx;
				int32_t by;
				uint16_t side;
				uint16_t wide;
				char body[64];

				if (player_cell(view, st->account, &bx, &by)) {
					belief_cache_axes(st->belief, &side, &wide);
					if (belief_body_text(body, sizeof body, bx, by, side,
							     wide) == 0)
						n += snprintf(top + n, sizeof top - (size_t)n,
							      "  %s", body);
				}
			}
			if (n > 0 && (size_t)n < sizeof top && cursor_live)
				n += snprintf(top + n, sizeof top - (size_t)n,
					      "  (%d,%d)", (int)cursor_x, (int)cursor_y);
			if (n > 0 && (size_t)n < sizeof top &&
			    (view->flags & PROTO_VIEW_PAUSED) != 0)
				snprintf(top + n, sizeof top - (size_t)n, "  PAUSE");
		} else if (st->team_name[0] != '\0') {
			snprintf(top, sizeof top, " %s [%s]  %s", name, st->team_name,
				 st->gamename);
		} else {
			snprintf(top, sizeof top, " %s  %s", name, st->gamename);
		}
	}
	if (rich && lines >= 2) {
		int want_col = 0;
		int want_row = 0;
		int result_top = 1;
		int result_h = 0;
		int left_max = 0;
		int gm_min = cols;
		int used;

		play_metrics(lines, cols, &want_col, &want_row, &result_top, &result_h,
			     &left_max, &gm_min);
		{
			int painted = paint_play_map(st, view, cols, lines, want_col, want_row,
						     cursor_live, cursor_x, cursor_y);

			if (render_view(st->rules, image, sizeof image, view, st->account) == 0 &&
			    (painted != 0 || belief_cache_ready(st->belief)))
				paint_live_grid(image, view, cols, lines, want_col, want_row,
						cursor_live, cursor_x, cursor_y);
		}
		paint_top_bar(top, st->gm, cols);
		used = paint_affordance_pane(view, st->account, st->belief, 1, result_top, 0,
					     left_max);
		paint_cargo(view, selected, 1 + used, result_top, 0, left_max, cursor_live,
			    cursor_x, cursor_y);
		paint_gm_table(view, 1, result_top, cols, gm_min);
		paint_results(view, result_top, result_h, cols);
	} else {
		if (!rich)
			paint_lines(image, 1, lines > 1 ? lines - 1 : 1, cols);
		paint_top_bar(top, st->gm, cols);
	}
	if (lines > 1) {
		mvhline(lines - 1, 0, ' ', cols);
		if (entry) {
			mvaddnstr(lines - 1, 0, gm_line ? ":" : ">", cols);
			if (prompt != NULL && prompt[0] != '\0' && cols > 2)
				mvaddnstr(lines - 1, 2, prompt, cols - 2);
		} else if (status != NULL && status[0] != '\0') {
			mvaddnstr(lines - 1, 0, status, cols);
		}
	}
	refresh();
}

/* The rectangle is the terminal, or the map when the map is smaller.
 * view_x and view_y stay the bottom-left world cell, wrapped into
 * the square.
 */
static void clamp_open_map(struct play_state *st, struct belief_cache *map, int32_t *map_x,
			   int32_t *map_y)
{
	uint32_t vw = 0;
	uint32_t vh = 0;

	if (map == NULL || COLS < 1 || LINES < 1)
		return;
	belief_cache_span(map, (uint32_t)COLS, (uint32_t)LINES, &vw, &vh);
	belief_cache_clamp(map, vw, vh, map_x, map_y);
	pthread_mutex_lock(&st->mu);
	st->map_x = *map_x;
	st->map_y = *map_y;
	pthread_mutex_unlock(&st->mu);
}

/* Curses only. The live 9x9 is full intensity. Every other cell is dim.
 * Terrain 0 is a space. A paint that is not ready leaves the screen.
 */
static void draw_belief(const struct play_state *st, struct belief_cache *map,
			const struct view_image *view, int32_t view_x, int32_t view_y)
{
	uint32_t vw = 0;
	uint32_t vh = 0;
	char *chars;
	uint8_t *dim;
	const struct proto_map_object *self;
	int have_player = 0;
	int32_t px = 0;
	int32_t py = 0;
	char glyph = '@';
	int have_live = 0;
	int32_t live_x = 0;
	int32_t live_y = 0;
	uint32_t row;
	uint32_t col;

	if (map == NULL || COLS < 1 || LINES < 1)
		return;
	belief_cache_span(map, (uint32_t)COLS, (uint32_t)LINES, &vw, &vh);
	if (vw == 0 || vh == 0)
		return;
	belief_cache_clamp(map, vw, vh, &view_x, &view_y);
	chars = malloc((size_t)vw * (size_t)vh);
	dim = malloc((size_t)vw * (size_t)vh);
	if (chars == NULL || dim == NULL) {
		free(chars);
		free(dim);
		return;
	}
	self = own_object(view, st->account);
	if (self != NULL && self->designation_id == 30u) {
		have_player = 1;
		px = self->x;
		py = self->y;
		glyph = belief_player_glyph(self->object_id);
	}
	if (view->have_window && view->ruleset_id == 6u) {
		have_live = 1;
		live_x = view->origin_x;
		live_y = view->origin_y;
	}
	if (belief_cache_paint(map, view_x, view_y, vw, vh, have_live, live_x, live_y,
			       have_player, px, py, glyph, chars, dim) != 0) {
		free(chars);
		free(dim);
		return;
	}
	erase();
	for (row = 0; row < vh; row++) {
		for (col = 0; col < vw; col++) {
			size_t at = (size_t)row * vw + col;

			if (dim[at] != 0)
				attron(A_DIM);
			mvaddch((int)row, (int)col, (chtype)(unsigned char)chars[at]);
			if (dim[at] != 0)
				attroff(A_DIM);
		}
	}
	refresh();
	free(chars);
	free(dim);
}

/* The text map is what a redirected stdout still shows. A terminal
 * uses the same characters inside ncurses. The belief map is not
 * drawn on that path.
 */
static void write_cargo_text(const struct view_image *view, uint64_t selected, int cursor_live,
			     int32_t cursor_x, int32_t cursor_y)
{
	const struct view_container *box;
	const struct view_cargo_item *items;
	uint32_t count;
	uint32_t i;

	box = cursor_container(view, cursor_live, cursor_x, cursor_y);
	if (box != NULL) {
		items = box->items;
		count = box->count;
	} else {
		items = view->cargo;
		count = view->cargo_count;
	}
	fputs("cargo:\n", stdout);
	if (count == 0) {
		fputs("empty\n", stdout);
		return;
	}
	for (i = 0; i < count; i++) {
		char line[128];

		format_cargo_line(line, sizeof line, &items[i], items[i].object_id == selected);
		printf("%s\n", line);
	}
}

/* Pipe form of the ruleset6 screen. The same words as the curses
 * regions: the tick, the affordance lines, the result lines, and
 * every cargo line. 0 wrote them. -1 the map refused the buffer.
 */
static int write_ruleset_text(const struct ruleset_client *rules,
			       const struct view_image *view, uint64_t account,
			       const struct belief_cache *belief, const char *status,
			       uint64_t selected, int cursor_live, int32_t cursor_x,
			       int32_t cursor_y)
{
	uint32_t i;
	int32_t bx;
	int32_t by;
	uint16_t side;
	uint16_t wide;
	char body[64];

	printf("tick %llu\n", (unsigned long long)view->sim_tick);
	if (player_cell(view, account, &bx, &by)) {
		belief_cache_axes(belief, &side, &wide);
		if (belief_body_text(body, sizeof body, bx, by, side, wide) == 0)
			printf("%s\n", body);
	}
	if (status != NULL && status[0] != '\0')
		printf("%s\n", status);
	if (cursor_live)
		printf("(%d,%d)\n", (int)cursor_x, (int)cursor_y);
	if (print_map(rules, view, account) != 0)
		return -1;
	write_affordance_text(view, account, belief);
	fputs("results\n", stdout);
	for (i = 0; i < view->result_count; i++) {
		char line[160];

		format_result(line, sizeof line, &view->results[i]);
		printf("%s\n", line);
	}
	write_cargo_text(view, selected, cursor_live, cursor_x, cursor_y);
	return 0;
}

static void draw_text(const struct ruleset_client *rules,
		      const struct view_image *view, uint64_t account,
		      const struct belief_cache *belief, const char *status,
		      uint64_t selected, int *text_first, int cursor_live,
		      int32_t cursor_x, int32_t cursor_y)
{
	if (ruleset_rich(view->ruleset_id)) {
		if (!*text_first)
			printf("\n");
		write_ruleset_text(rules, view, account, belief, status, selected,
				    cursor_live, cursor_x, cursor_y);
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

static void format_prompt(char *dst, size_t cap, uint16_t action, uint64_t value, int digits,
			  int saying, const char *say_text)
{
	if (dst == NULL || cap == 0)
		return;
	dst[0] = '\0';
	if (saying) {
		if (say_text != NULL)
			snprintf(dst, cap, "%s", say_text);
		return;
	}
	if (action == (uint16_t)PROTO_ACTION_TRACE_MODE) {
		if (digits != 0)
			snprintf(dst, cap, "trace %llu", (unsigned long long)value);
		else
			snprintf(dst, cap, "trace");
	} else if (action == (uint16_t)PROTO_ACTION_TRACE_TARGET) {
		if (digits != 0)
			snprintf(dst, cap, "target %llu", (unsigned long long)value);
		else
			snprintf(dst, cap, "target");
	}
}

static void *display_main(void *arg)
{
	struct play_state *st = arg;
	struct view_image snap;
	char status[32];
	char prompt[PROTO_SAY_MAX + 1];
	char say_text[PROTO_SAY_MAX + 1];
	uint64_t selected = 0;
	uint64_t seen = 0;
	uint64_t arg_value = 0;
	uint16_t arg_action = 0;
	int arg_digits = 0;
	int saying = 0;
	int gming = 0;
	int cursor_live = 0;
	int32_t cursor_x = 0;
	int32_t cursor_y = 0;
	int text = !isatty(STDOUT_FILENO);
	int curses_up = 0;
	int text_first = 1;
	int ready_sent = 0;
	int hold = 0;
	uint32_t hold_len = 0;
	char hold_text[PROTO_SCAN_MAX + 1u];
	int map_open = 0;
	int32_t map_x = 0;
	int32_t map_y = 0;
	struct belief_cache *drawn = NULL;

	memset(&snap, 0, sizeof snap);
	memset(status, 0, sizeof status);
	if (!text) {
		if (initscr() == NULL) {
			text = 1;
		} else {
			cbreak();
			noecho();
			/* Input is raw bytes, not wgetch. keypad() would
			 * send smkx and turn arrows into SS3.
			 */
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
		selected = st->selected_id;
		cursor_live = st->cursor_live;
		cursor_x = st->cursor_x;
		cursor_y = st->cursor_y;
		arg_action = st->arg_action;
		arg_value = st->arg_value;
		arg_digits = st->arg_digits;
		saying = st->saying;
		gming = st->gming;
		memcpy(say_text, st->say_text, sizeof say_text);
		memcpy(status, st->status, sizeof status);
		hold = st->hold;
		hold_len = st->hold_len;
		if (hold_len > PROTO_SCAN_MAX)
			hold_len = PROTO_SCAN_MAX;
		memcpy(hold_text, st->hold_text, hold_len);
		hold_text[hold_len] = '\0';
		map_open = st->map_open;
		map_x = st->map_x;
		map_y = st->map_y;
		drawn = st->belief;
		if (st->tick != seen) {
			seen = st->tick;
			do_draw = 1;
		}
		pthread_mutex_unlock(&st->mu);
		format_prompt(prompt, sizeof prompt, arg_action, arg_value, arg_digits,
			      saying || gming, say_text);
		if (suspend) {
			display_suspend(st, curses_up);
			if (atomic_load(&st->stop) != STOP_NONE)
				break;
			seen = 0;
			continue;
		}
		if (resize && curses_up) {
			fit_window();
			if (map_open)
				clamp_open_map(st, drawn, &map_x, &map_y);
		}
		if (curses_up && (do_draw || resize)) {
			if (hold)
				draw_hold(hold_text, hold_len);
			else if (map_open)
				draw_belief(st, drawn, &snap, map_x, map_y);
			else
				draw_curses(st, &snap, status, selected, cursor_live,
					    saying || gming || arg_action != 0, cursor_x,
					    cursor_y, prompt, gming);
		} else if (!curses_up && do_draw) {
			if (hold)
				print_hold_text(st, hold_text, hold_len, seen);
			draw_text(st->rules, &snap, st->account, st->belief, status, selected,
				  &text_first, cursor_live, cursor_x, cursor_y);
		}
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
		selected = st->selected_id;
		cursor_live = st->cursor_live;
		cursor_x = st->cursor_x;
		cursor_y = st->cursor_y;
		arg_action = st->arg_action;
		arg_value = st->arg_value;
		arg_digits = st->arg_digits;
		saying = st->saying;
		gming = st->gming;
		memcpy(say_text, st->say_text, sizeof say_text);
		memcpy(status, st->status, sizeof status);
		hold = st->hold;
		hold_len = st->hold_len;
		if (hold_len > PROTO_SCAN_MAX)
			hold_len = PROTO_SCAN_MAX;
		memcpy(hold_text, st->hold_text, hold_len);
		hold_text[hold_len] = '\0';
		map_open = st->map_open;
		map_x = st->map_x;
		map_y = st->map_y;
		drawn = st->belief;
		seen = st->tick;
		pthread_mutex_unlock(&st->mu);
		format_prompt(prompt, sizeof prompt, arg_action, arg_value, arg_digits,
			      saying || gming, say_text);
		if (curses_up) {
			if (hold)
				draw_hold(hold_text, hold_len);
			else if (map_open)
				draw_belief(st, drawn, &snap, map_x, map_y);
			else
				draw_curses(st, &snap, status, selected, cursor_live,
					    saying || gming || arg_action != 0, cursor_x,
					    cursor_y, prompt, gming);
		} else {
			if (hold)
				print_hold_text(st, hold_text, hold_len, seen);
			draw_text(st->rules, &snap, st->account, st->belief, status, selected,
				  &text_first, cursor_live, cursor_x, cursor_y);
		}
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

static int queue_action(struct play_state *st, uint16_t id, uint64_t typed)
{
	if (st->qn >= PLAY_QCAP)
		return 0;
	st->q[st->qt].id = id;
	st->q[st->qt].kind = 0;
	st->q[st->qt].typed = typed;
	st->q[st->qt].x = 0;
	st->q[st->qt].y = 0;
	st->q[st->qt].have_cell = 0;
	st->qt = (st->qt + 1) % PLAY_QCAP;
	st->qn++;
	return 1;
}

/* have_cell freezes x and y. The network thread does not read the
 * live cursor. kind is the birth designation and is 0 otherwise.
 */
static int queue_frozen(struct play_state *st, uint16_t id, uint64_t typed, uint16_t kind,
			int32_t x, int32_t y)
{
	if (st->qn >= PLAY_QCAP)
		return 0;
	st->q[st->qt].id = id;
	st->q[st->qt].kind = kind;
	st->q[st->qt].typed = typed;
	st->q[st->qt].x = x;
	st->q[st->qt].y = y;
	st->q[st->qt].have_cell = 1;
	st->qt = (st->qt + 1) % PLAY_QCAP;
	st->qn++;
	return 1;
}

/* Birth keeps opcode 20. kind is the living designation. A wrapped
 * slot must not keep a previous designation.
 */
static int queue_birth(struct play_state *st, uint64_t caste, uint16_t kind, int32_t x, int32_t y)
{
	return queue_frozen(st, (uint16_t)PROTO_ACTION_SPAWNUNIT, caste, kind, x, y);
}

/* 1 when line is /team, /world, or /whisper. *rest is the
 * bytes after the command word and its one separating space.
 */
static int slash_scope(const char *line, uint8_t *scope, const char **rest)
{
	static const struct {
		const char *word;
		uint8_t scope;
	} words[] = {
		{"team", PROTO_CHAT_TEAM},
		{"world", PROTO_CHAT_WORLD},
		{"whisper", PROTO_CHAT_WHISPER},
	};
	uint8_t i;

	if (line == NULL || line[0] != '/')
		return 0;
	line++;
	for (i = 0; i < 3; i++) {
		size_t n = strlen(words[i].word);

		if (strncmp(line, words[i].word, n) != 0)
			continue;
		if (line[n] == '\0') {
			*scope = words[i].scope;
			*rest = line + n;
			return 1;
		}
		if (line[n] == ' ') {
			*scope = words[i].scope;
			*rest = line + n + 1;
			return 1;
		}
	}
	return 0;
}

static const char *skip_spaces(const char *text)
{
	if (text == NULL)
		return "";
	while (*text == ' ')
		text++;
	return text;
}

/* The caller holds st->mu. A known slash command sets the scope.
 * An empty message queues nothing. A full queue drops the line.
 * Any other line that starts with / is a local note.
 */
static int queue_say(struct play_state *st)
{
	uint8_t scope = 0;
	const char *rest = NULL;
	const char *text;
	size_t n;

	if (st->say_len <= 0 || st->say_len > (int)PROTO_CHAT_MAX)
		return 0;
	if (st->say_text[0] == '/' && !slash_scope(st->say_text, &scope, &rest)) {
		note_gm_line(&st->shown, "unknown slash command");
		st->tick++;
		pthread_cond_broadcast(&st->cv);
		return 0;
	}
	if (slash_scope(st->say_text, &scope, &rest)) {
		rest = skip_spaces(rest);
		if (scope == PROTO_CHAT_WHISPER) {
			const char *sp;
			char name[PROTO_USERNAME_MAX + 1u];
			size_t name_n;

			if (rest[0] == '\0')
				return 0;
			sp = strchr(rest, ' ');
			name_n = sp == NULL ? strlen(rest) : (size_t)(sp - rest);
			while (name_n > 0 && rest[name_n - 1] == ' ')
				name_n--;
			if (name_n == 0 || name_n > PROTO_USERNAME_MAX)
				return 0;
			memcpy(name, rest, name_n);
			name[name_n] = '\0';
			if (!chat_name_ok(name, (uint8_t)name_n))
				return 0;
			st->chat_scope = PROTO_CHAT_WHISPER;
			memset(st->chat_target_name, 0, sizeof st->chat_target_name);
			memcpy(st->chat_target_name, name, name_n);
			if (sp == NULL)
				return 0;
			text = skip_spaces(sp + 1);
			if (text[0] == '\0')
				return 0;
		} else {
			st->chat_scope = scope;
			memset(st->chat_target_name, 0, sizeof st->chat_target_name);
			if (rest[0] == '\0')
				return 0;
			text = rest;
		}
	} else {
		if (st->chat_scope == PROTO_CHAT_WHISPER && st->chat_target_name[0] == '\0')
			return 0;
		text = st->say_text;
	}
	if (st->say_qn >= SAY_QCAP)
		return 0;
	n = strlen(text);
	if (n == 0 || n > PROTO_CHAT_MAX)
		return 0;
	memset(&st->chat_q[st->say_qt], 0, sizeof st->chat_q[st->say_qt]);
	st->chat_q[st->say_qt].scope = st->chat_scope;
	if (st->chat_scope == PROTO_CHAT_WHISPER)
		memcpy(st->chat_q[st->say_qt].target_name, st->chat_target_name,
		       sizeof st->chat_q[st->say_qt].target_name);
	st->chat_q[st->say_qt].len = (uint16_t)n;
	memcpy(st->chat_q[st->say_qt].text, text, n);
	st->say_qt = (st->say_qt + 1) % SAY_QCAP;
	st->say_qn++;
	return 1;
}

/* A designation is 1..65535 with no leading zero. The ruleset
 * refuses a designation that is not a living body.
 */
static int parse_designation(const char *text, uint16_t *kind_out)
{
	char *end = NULL;
	unsigned long n;

	if (text == NULL || text[0] < '1' || text[0] > '9')
		return -1;
	errno = 0;
	n = strtoul(text, &end, 10);
	if (errno != 0 || end == text || *end != '\0' || n < 1ul || n > 65535ul)
		return -1;
	*kind_out = (uint16_t)n;
	return 0;
}

/* Full int32, including 0 and a leading minus. split_world wraps it. */
static int parse_world_xy(const char *xs, const char *ys, int32_t *x, int32_t *y)
{
	char *end = NULL;
	long cx;
	long cy;

	if (xs == NULL || ys == NULL || x == NULL || y == NULL)
		return -1;
	errno = 0;
	cx = strtol(xs, &end, 10);
	if (errno != 0 || end == xs || *end != '\0' || cx < (-2147483647L - 1) ||
	    cx > 2147483647L)
		return -1;
	errno = 0;
	cy = strtol(ys, &end, 10);
	if (errno != 0 || end == ys || *end != '\0' || cy < (-2147483647L - 1) ||
	    cy > 2147483647L)
		return -1;
	*x = (int32_t)cx;
	*y = (int32_t)cy;
	return 0;
}

/* 0 is birth <caste> <designation>, which opens the cursor.
 * 2 is the same line plus world x y, sent at once.
 * 1 is the word birth with any other shape.
 * -1 is some other line. caste_text is the raw second token.
 * The caller resolves a display name, then a decimal caste id.
 */
static int parse_birth_line(const char *line, char *caste_text, size_t cap, uint16_t *kind,
			    int32_t *x, int32_t *y)
{
	char buf[PROTO_SAY_MAX + 1];
	char *tok[6];
	char *p;
	int nt = 0;
	uint16_t designation = 0;
	size_t n;

	if (line == NULL || caste_text == NULL || cap < 2 || kind == NULL)
		return -1;
	snprintf(buf, sizeof buf, "%s", line);
	p = buf;
	while (*p == ' ')
		p++;
	while (*p != '\0' && nt < 6) {
		tok[nt++] = p;
		while (*p != '\0' && *p != ' ')
			p++;
		if (*p == ' ') {
			*p++ = '\0';
			while (*p == ' ')
				p++;
		}
	}
	if (nt == 0 || strcmp(tok[0], "birth") != 0)
		return -1;
	if (*p != '\0' || (nt != 3 && nt != 5))
		return 1;
	if (parse_designation(tok[2], &designation) != 0)
		return 1;
	n = strlen(tok[1]);
	if (n == 0 || n >= cap)
		return 1;
	memcpy(caste_text, tok[1], n);
	caste_text[n] = '\0';
	*kind = designation;
	if (nt == 3)
		return 0;
	if (parse_world_xy(tok[3], tok[4], x, y) != 0)
		return 1;
	return 2;
}

static void drop_wait(struct play_state *st);
static void raise_cursor(struct play_state *st, uint16_t id);

/* A decimal integer >= 1 with no leading zero, at most INT32_MAX. */
static int parse_caste_id(const char *text, uint32_t *id_out)
{
	char *end = NULL;
	unsigned long n;

	if (text == NULL || text[0] < '1' || text[0] > '9')
		return -1;
	errno = 0;
	n = strtoul(text, &end, 10);
	if (errno != 0 || end == text || *end != '\0' || n < 1ul ||
	    n > (unsigned long)INT32_MAX)
		return -1;
	*id_out = (uint32_t)n;
	return 0;
}

static void known_put(struct play_state *st, const char *key, const char *display,
		      uint32_t id)
{
	int i;

	if (key == NULL || display == NULL || key[0] == '\0' || display[0] == '\0' ||
	    id == 0)
		return;
	if (strlen(key) >= sizeof st->known[0].key ||
	    strlen(display) >= sizeof st->known[0].display)
		return;
	for (i = 0; i < st->known_n; i++) {
		if (st->known[i].id != id)
			continue;
		snprintf(st->known[i].key, sizeof st->known[i].key, "%s", key);
		snprintf(st->known[i].display, sizeof st->known[i].display, "%s", display);
		return;
	}
	if (st->known_n >= KNOWN_CASTE_CAP)
		return;
	i = st->known_n++;
	memset(&st->known[i], 0, sizeof st->known[i]);
	snprintf(st->known[i].key, sizeof st->known[i].key, "%s", key);
	snprintf(st->known[i].display, sizeof st->known[i].display, "%s", display);
	st->known[i].id = id;
}

static void known_drop_id(struct play_state *st, uint32_t id)
{
	int i;

	for (i = 0; i < st->known_n; i++) {
		if (st->known[i].id != id)
			continue;
		st->known[i] = st->known[st->known_n - 1];
		memset(&st->known[st->known_n - 1], 0, sizeof st->known[0]);
		st->known_n--;
		return;
	}
}

/* 0 none, 1 one id, 2 two or more. */
static int known_find(const struct play_state *st, const char *display, uint32_t *id_out)
{
	int i;
	int n = 0;
	uint32_t id = 0;

	for (i = 0; i < st->known_n; i++) {
		if (strcmp(st->known[i].display, display) != 0)
			continue;
		id = st->known[i].id;
		n++;
		if (n > 1)
			return 2;
	}
	if (n == 1 && id_out != NULL)
		*id_out = id;
	return n;
}

/* Status 0 load and slots lines insert. Status 0 unload and drop remove.
 * Other lines, including an empty slot, leave the table alone.
 */
static void remember_line(struct play_state *st, char *line)
{
	char *tok[16];
	char *p;
	int nt = 0;
	int i;
	uint32_t id = 0;

	p = line;
	while (*p == ' ')
		p++;
	while (*p != '\0' && nt < 16) {
		tok[nt++] = p;
		while (*p != '\0' && *p != ' ')
			p++;
		if (*p == ' ') {
			*p++ = '\0';
			while (*p == ' ')
				p++;
		}
	}
	if (*p != '\0' || nt < 2)
		return;
	if (strcmp(tok[nt - 2], "status") == 0 && strcmp(tok[nt - 1], "0") == 0) {
		if (nt == 11 && strcmp(tok[0], "load") == 0 && strcmp(tok[4], "slot") == 0 &&
		    strcmp(tok[7], "id") == 0 && parse_caste_id(tok[8], &id) == 0) {
			known_put(st, tok[1], tok[6], id);
			return;
		}
		if (strcmp(tok[0], "unload") == 0 || strcmp(tok[0], "drop") == 0) {
			for (i = 1; i + 1 < nt; i++) {
				if (strcmp(tok[i], "id") == 0 &&
				    parse_caste_id(tok[i + 1], &id) == 0) {
					known_drop_id(st, id);
					return;
				}
			}
		}
		return;
	}
	if (nt == 7 && strcmp(tok[4], "id") == 0 && strcmp(tok[0], "load") != 0 &&
	    strcmp(tok[0], "unload") != 0 && strcmp(tok[0], "drop") != 0 &&
	    parse_caste_id(tok[5], &id) == 0)
		known_put(st, tok[1], tok[2], id);
}

static void remember_castes(struct play_state *st, const uint8_t *text, uint16_t len)
{
	char buf[PROTO_GM_TEXT_MAX + 1];
	uint16_t i = 0;

	if (text == NULL)
		return;
	if (len > PROTO_GM_TEXT_MAX)
		len = PROTO_GM_TEXT_MAX;
	if (len > 0)
		memcpy(buf, text, len);
	buf[len] = '\0';
	while (i < len) {
		uint16_t start = i;
		char line[PROTO_GM_TEXT_MAX + 1];
		uint16_t n;

		while (i < len && buf[i] != '\n')
			i++;
		n = (uint16_t)(i - start);
		if (n > 0) {
			memcpy(line, buf + start, n);
			line[n] = '\0';
			remember_line(st, line);
		}
		if (i < len && buf[i] == '\n')
			i++;
	}
}

/* 0 is create, spawn, or terrain and one ordinal. The cursor opens.
 * 2 is that line plus world x y, sent at once. 1 is that verb with
 * a bad shape: no number, a leading zero, or any other count.
 * -1 is some other line. The ordinal stays a decimal >= 1 with no
 * leading zero.
 */
static int parse_place_line(const char *line, uint16_t *action, uint64_t *value, int32_t *x,
			    int32_t *y)
{
	char buf[PROTO_SAY_MAX + 1];
	char *tok[5];
	char *p;
	int nt = 0;
	uint32_t n = 0;

	if (line == NULL || action == NULL || value == NULL)
		return -1;
	snprintf(buf, sizeof buf, "%s", line);
	p = buf;
	while (*p == ' ')
		p++;
	while (*p != '\0' && nt < 5) {
		tok[nt++] = p;
		while (*p != '\0' && *p != ' ')
			p++;
		if (*p == ' ') {
			*p++ = '\0';
			while (*p == ' ')
				p++;
		}
	}
	if (nt == 0)
		return -1;
	if (strcmp(tok[0], "create") == 0)
		*action = (uint16_t)PROTO_ACTION_CREATE;
	else if (strcmp(tok[0], "spawn") == 0)
		*action = (uint16_t)PROTO_ACTION_SPAWN;
	else if (strcmp(tok[0], "terrain") == 0)
		*action = (uint16_t)PROTO_ACTION_MODIFY_TERRAIN;
	else
		return -1;
	if (*p != '\0' || (nt != 2 && nt != 4) || gm_ordinal_token(tok[1], &n) != 0)
		return 1;
	*value = n;
	if (nt == 2)
		return 0;
	if (parse_world_xy(tok[2], tok[3], x, y) != 0)
		return 1;
	return 2;
}

/* 0 is kick, destroy, death, or scan. The cursor opens. 2 is that
 * verb plus world x y, sent at once. 1 is that verb with any other
 * count. -1 is some other line.
 */
static int parse_aim_line(const char *line, uint16_t *action, int32_t *x, int32_t *y)
{
	char buf[PROTO_SAY_MAX + 1];
	char *tok[4];
	char *p;
	int nt = 0;

	if (line == NULL || action == NULL)
		return -1;
	snprintf(buf, sizeof buf, "%s", line);
	p = buf;
	while (*p == ' ')
		p++;
	while (*p != '\0' && nt < 4) {
		tok[nt++] = p;
		while (*p != '\0' && *p != ' ')
			p++;
		if (*p == ' ') {
			*p++ = '\0';
			while (*p == ' ')
				p++;
		}
	}
	if (nt == 0)
		return -1;
	if (strcmp(tok[0], "kick") == 0)
		*action = (uint16_t)PROTO_ACTION_KICK;
	else if (strcmp(tok[0], "destroy") == 0)
		*action = (uint16_t)PROTO_ACTION_DESTROY;
	else if (strcmp(tok[0], "death") == 0)
		*action = (uint16_t)PROTO_ACTION_DEATH;
	else if (strcmp(tok[0], "scan") == 0)
		*action = (uint16_t)PROTO_ACTION_SCAN;
	else
		return -1;
	if (*p != '\0' || (nt != 1 && nt != 3))
		return 1;
	if (nt == 1)
		return 0;
	if (parse_world_xy(tok[1], tok[2], x, y) != 0)
		return 1;
	return 2;
}

/* The caller holds st->mu. The highlight starts on the player.
 * Birth is not stored as an aim. kind is the living designation.
 */
static void open_spawn(struct play_state *st, uint32_t caste, uint16_t kind)
{
	int32_t x;
	int32_t y;

	drop_wait(st);
	st->spawn_caste = caste;
	st->spawn_kind = kind;
	st->spawn_wait = 1;
	st->cursor_live = 1;
	if (player_cell(&st->shown, st->account, &x, &y)) {
		st->cursor_x = x;
		st->cursor_y = y;
	}
	st->tick++;
	pthread_cond_broadcast(&st->cv);
}

/* The caller holds st->mu. The highlight starts on the player.
 * The action and the typed number wait for Enter.
 */
static void open_place(struct play_state *st, uint16_t action, uint64_t value)
{
	int32_t x;
	int32_t y;

	drop_wait(st);
	st->place_action = action;
	st->place_value = value;
	st->place_wait = 1;
	st->cursor_live = 1;
	if (player_cell(&st->shown, st->account, &x, &y)) {
		st->cursor_x = x;
		st->cursor_y = y;
	}
	st->tick++;
	pthread_cond_broadcast(&st->cv);
}

/* Decimal with no leading zero. 0 itself is a number. Message drops it. */
static int desire_id(const char *text, uint64_t *out)
{
	char *end = NULL;
	unsigned long long n;

	if (text == NULL || text[0] < '0' || text[0] > '9')
		return -1;
	if (text[0] == '0' && text[1] != '\0')
		return -1;
	errno = 0;
	n = strtoull(text, &end, 10);
	if (errno != 0 || end == text || *end != '\0')
		return -1;
	*out = (uint64_t)n;
	return 0;
}

static int put_mem(uint8_t *out, uint32_t cap, uint32_t *n, const void *src, uint32_t len)
{
	if (*n > cap || len > cap - *n)
		return -1;
	if (len > 0)
		memcpy(out + *n, src, len);
	*n += len;
	return 0;
}

/* 0 the payload is one desire. 1 the first word is desire and the
 * line is refused. -1 some other line. Token is one word of 1..64
 * bytes. Goal is one word. Each later word is one constraint.
 */
static int parse_desire_line(const char *line, uint64_t from, uint8_t *out, uint32_t cap,
			     uint32_t *nbytes)
{
	char buf[PROTO_CHAT_MAX + 1];
	char *tok[40];
	char *p;
	int nt = 0;
	uint64_t actor = 0;
	uint8_t compulsion;
	uint32_t n = 0;
	uint16_t count;
	int i;
	size_t token_n;
	size_t goal_n;

	if (line == NULL || out == NULL || nbytes == NULL)
		return -1;
	snprintf(buf, sizeof buf, "%s", line);
	p = buf;
	while (*p == ' ')
		p++;
	while (*p != '\0' && nt < 40) {
		tok[nt++] = p;
		while (*p != '\0' && *p != ' ')
			p++;
		if (*p == ' ') {
			*p++ = '\0';
			while (*p == ' ')
				p++;
		}
	}
	if (nt == 0 || strcmp(tok[0], "desire") != 0)
		return -1;
	if (*p != '\0' || nt < 5 || desire_id(tok[1], &actor) != 0)
		return 1;
	if (strcmp(tok[2], "0") == 0)
		compulsion = 0;
	else if (strcmp(tok[2], "1") == 0)
		compulsion = 1;
	else if (strcmp(tok[2], "2") == 0)
		compulsion = 2;
	else
		return 1;
	token_n = strlen(tok[3]);
	goal_n = strlen(tok[4]);
	if (token_n < 1u || token_n > PROTO_DESIRE_TOKEN_MAX || goal_n > 65535u)
		return 1;
	count = (uint16_t)(nt - 5);
	for (i = 5; i < nt; i++) {
		if (strlen(tok[i]) > 65535u)
			return 1;
	}
	if (put_mem(out, cap, &n, &from, 8) != 0 || put_mem(out, cap, &n, &actor, 8) != 0 ||
	    n >= cap)
		return 1;
	out[n++] = compulsion;
	if (put_mem(out, cap, &n, &(uint16_t){ (uint16_t)token_n }, 2) != 0 ||
	    put_mem(out, cap, &n, tok[3], (uint32_t)token_n) != 0 ||
	    put_mem(out, cap, &n, &(uint16_t){ (uint16_t)goal_n }, 2) != 0 ||
	    put_mem(out, cap, &n, tok[4], (uint32_t)goal_n) != 0 ||
	    put_mem(out, cap, &n, &count, 2) != 0)
		return 1;
	for (i = 5; i < nt; i++) {
		uint16_t sym_n = (uint16_t)strlen(tok[i]);

		if (put_mem(out, cap, &n, &sym_n, 2) != 0 ||
		    put_mem(out, cap, &n, tok[i], sym_n) != 0)
			return 1;
	}
	if (!proto_desire_ok(out, n))
		return 1;
	*nbytes = n;
	return 0;
}

/* 0 the payload is one inspect request. 1 the first word is inspect
 * and the line is refused. -1 some other line. Token is one word of
 * 1..64 bytes. Kind is 0, 1, 2, or 3.
 */
static int parse_inspect_request_line(const char *line, uint64_t from, uint8_t *out,
				      uint32_t cap, uint32_t *nbytes)
{
	char buf[PROTO_CHAT_MAX + 1];
	char *tok[8];
	char *p;
	int nt = 0;
	uint64_t actor = 0;
	uint8_t kind;
	uint32_t n = 0;
	size_t token_n;

	if (line == NULL || out == NULL || nbytes == NULL)
		return -1;
	snprintf(buf, sizeof buf, "%s", line);
	p = buf;
	while (*p == ' ')
		p++;
	while (*p != '\0' && nt < 8) {
		tok[nt++] = p;
		while (*p != '\0' && *p != ' ')
			p++;
		if (*p == ' ') {
			*p++ = '\0';
			while (*p == ' ')
				p++;
		}
	}
	if (nt == 0 || strcmp(tok[0], "inspect") != 0)
		return -1;
	if (*p != '\0' || nt != 4 || desire_id(tok[1], &actor) != 0)
		return 1;
	if (strcmp(tok[2], "0") == 0)
		kind = 0;
	else if (strcmp(tok[2], "1") == 0)
		kind = 1;
	else if (strcmp(tok[2], "2") == 0)
		kind = 2;
	else if (strcmp(tok[2], "3") == 0)
		kind = 3;
	else
		return 1;
	token_n = strlen(tok[3]);
	if (token_n < 1u || token_n > PROTO_INSPECT_TOKEN_MAX)
		return 1;
	if (put_mem(out, cap, &n, &from, 8) != 0 || put_mem(out, cap, &n, &actor, 8) != 0 ||
	    n >= cap)
		return 1;
	out[n++] = kind;
	if (put_mem(out, cap, &n, &(uint16_t){ (uint16_t)token_n }, 2) != 0 ||
	    put_mem(out, cap, &n, tok[3], (uint32_t)token_n) != 0)
		return 1;
	if (!proto_inspect_request_ok(out, n))
		return 1;
	*nbytes = n;
	return 0;
}

static int queue_gm(struct play_state *st)
{
	struct proto_gm_admin body;
	uint64_t place_value = 0;
	int32_t sx = 0;
	int32_t sy = 0;
	char display[64];
	char note[96];
	uint8_t script[32];
	uint8_t script_len = 0;
	uint32_t ordinal = 0;
	uint32_t found = 0;
	uint32_t caste_id = 0;
	uint16_t place_action = 0;
	uint16_t aim_action = 0;
	uint16_t kind = 0;
	int matches;
	int birth;
	int place;
	int aim;

	if (st->say_len > 0) {
		birth = parse_birth_line(st->say_text, display, sizeof display, &kind, &sx, &sy);
		if (birth == 0 || birth == 2) {
			note[0] = '\0';
			matches = known_find(st, display, &found);
			if (matches == 2)
				snprintf(note, sizeof note, "birth %s ambiguous", display);
			else if (matches == 1)
				caste_id = found;
			else if (parse_caste_id(display, &caste_id) == 0)
				matches = 1;
			else if (gm_display_token(display, script, &script_len, &ordinal) == 0)
				snprintf(note, sizeof note, "birth %s unknown", display);
			else
				matches = -1;
			if (matches != 1) {
				note_gm_line(&st->shown, matches < 0 ? "bad gm command" : note);
				st->tick++;
				pthread_cond_broadcast(&st->cv);
				return 0;
			}
			if (birth == 2) {
				drop_wait(st);
				return queue_birth(st, caste_id, kind, sx, sy);
			}
			open_spawn(st, caste_id, kind);
			return 0;
		}
		if (birth == 1) {
			note_gm_line(&st->shown, "bad gm command");
			st->tick++;
			pthread_cond_broadcast(&st->cv);
			return 0;
		}
	}
	if (st->say_len > 0) {
		place = parse_place_line(st->say_text, &place_action, &place_value, &sx, &sy);
		if (place == 0 || place == 2) {
			const char *word;

			if (place_action != (uint16_t)PROTO_ACTION_CREATE &&
			    place_action != (uint16_t)PROTO_ACTION_SPAWN &&
			    !afford_entity(&st->shown, place_action, place_value, NULL, NULL)) {
				word = "terrain";
				snprintf(note, sizeof note, "%s %llu unknown", word,
					 (unsigned long long)place_value);
				note_gm_line(&st->shown, note);
				st->tick++;
				pthread_cond_broadcast(&st->cv);
				return 0;
			}
			if (place == 2) {
				drop_wait(st);
				return queue_frozen(st, place_action, place_value, 0, sx, sy);
			}
			open_place(st, place_action, place_value);
			return 0;
		}
		if (place == 1) {
			note_gm_line(&st->shown, "bad gm command");
			st->tick++;
			pthread_cond_broadcast(&st->cv);
			return 0;
		}
	}
	if (st->say_len > 0) {
		aim = parse_aim_line(st->say_text, &aim_action, &sx, &sy);
		if (aim == 0 || aim == 2) {
			if (!command_allowed(&st->shown, st->account, st->belief, aim_action)) {
				drop_wait(st);
				return 0;
			}
			if (aim == 2) {
				drop_wait(st);
				return queue_frozen(st, aim_action, 0, 0, sx, sy);
			}
			drop_wait(st);
			raise_cursor(st, aim_action);
			return 0;
		}
		if (aim == 1) {
			note_gm_line(&st->shown, "bad gm command");
			st->tick++;
			pthread_cond_broadcast(&st->cv);
			return 0;
		}
	}
	if (st->say_len > 0) {
		uint8_t payload[DESIRE_PAY_MAX];
		uint32_t nbytes = 0;
		int request;

		request = parse_inspect_request_line(st->say_text, st->account, payload,
						     sizeof payload, &nbytes);
		if (request == 1) {
			note_gm_line(&st->shown, "bad gm command");
			st->tick++;
			pthread_cond_broadcast(&st->cv);
			return 0;
		}
		if (request == 0) {
			if (st->request_qn >= DESIRE_QCAP)
				return 0;
			memcpy(st->request_q[st->request_qt].bytes, payload, nbytes);
			st->request_q[st->request_qt].nbytes = nbytes;
			st->request_qt = (st->request_qt + 1) % DESIRE_QCAP;
			st->request_qn++;
			return 1;
		}
	}
	if (st->say_len > 0) {
		uint8_t payload[DESIRE_PAY_MAX];
		uint32_t nbytes = 0;
		int desire;

		desire = parse_desire_line(st->say_text, st->account, payload, sizeof payload,
					   &nbytes);
		if (desire == 1) {
			note_gm_line(&st->shown, "bad gm command");
			st->tick++;
			pthread_cond_broadcast(&st->cv);
			return 0;
		}
		if (desire == 0) {
			if (st->desire_qn >= DESIRE_QCAP)
				return 0;
			memcpy(st->desire_q[st->desire_qt].bytes, payload, nbytes);
			st->desire_q[st->desire_qt].nbytes = nbytes;
			st->desire_qt = (st->desire_qt + 1) % DESIRE_QCAP;
			st->desire_qn++;
			return 1;
		}
	}
	if (st->say_len <= 0 || parse_gm_line(st->say_text, &body) != 0) {
		note_gm_line(&st->shown, "bad gm command");
		st->tick++;
		pthread_cond_broadcast(&st->cv);
		return 0;
	}
	if (st->gm_qn >= GM_QCAP)
		return 0;
	st->gm_q[st->gm_qt] = body;
	st->gm_qt = (st->gm_qt + 1) % GM_QCAP;
	st->gm_qn++;
	return 1;
}

/* A typed character redraws the prompt on a terminal. A pipe keeps
 * the last map until a frame arrives.
 */
static void touch_prompt(struct play_state *st)
{
	if (!st->curses_started)
		return;
	st->tick++;
	pthread_cond_broadcast(&st->cv);
}

/* The caller holds st->mu. A redraw happens only when a wait was up. */
static void drop_wait(struct play_state *st)
{
	int live = st->cursor_live || st->aim_action != 0 || st->arg_action != 0 ||
		   st->arg_digits != 0 || st->spawn_wait || st->place_wait;

	st->aim_action = 0;
	st->cursor_live = 0;
	st->arg_action = 0;
	st->arg_value = 0;
	st->arg_digits = 0;
	st->spawn_wait = 0;
	st->spawn_caste = 0;
	st->spawn_kind = 0;
	st->place_wait = 0;
	st->place_action = 0;
	st->place_value = 0;
	if (!live)
		return;
	st->tick++;
	pthread_cond_broadcast(&st->cv);
}

/* The caller holds st->mu. The highlight starts on the player. */
static void raise_cursor(struct play_state *st, uint16_t id)
{
	int32_t x;
	int32_t y;

	st->aim_action = id;
	st->cursor_live = 1;
	if (player_cell(&st->shown, st->account, &x, &y)) {
		st->cursor_x = x;
		st->cursor_y = y;
	}
	st->tick++;
	pthread_cond_broadcast(&st->cv);
}

/* 1 when the command was queued. The caller holds st->mu.
 * A cell that is not a harvest or pickup target leaves the wait.
 */
static int confirm_aim(struct play_state *st)
{
	uint16_t id = st->aim_action;
	int queued = 0;

	if (id == 0)
		return 0;
	if (id == (uint16_t)PROTO_ACTION_HARVEST || id == (uint16_t)PROTO_ACTION_WITHDRAW ||
	    id == (uint16_t)PROTO_ACTION_ATTACK || id == (uint16_t)PROTO_ACTION_PICKUP) {
		if (!target_at(&st->shown, id, st->cursor_x, st->cursor_y, NULL))
			return 0;
		queued = queue_action(st, id, 0);
	} else if (id == (uint16_t)PROTO_ACTION_DROP) {
		if (!afford_entity(&st->shown, id, st->selected_id, NULL, NULL))
			return 0;
		queued = queue_action(st, id, 0);
	} else if (id == (uint16_t)PROTO_ACTION_KICK ||
		   id == (uint16_t)PROTO_ACTION_DESTROY ||
		   id == (uint16_t)PROTO_ACTION_DEATH ||
		   id == (uint16_t)PROTO_ACTION_SCAN) {
		if (!command_allowed(&st->shown, st->account, st->belief, id)) {
			drop_wait(st);
			return 0;
		}
		queued = queue_action(st, id, 0);
	} else {
		return 0;
	}
	if (queued)
		drop_wait(st);
	return queued;
}

/* TRACE_MODE accepts 0, 1, and 2. TRACE_TARGET accepts a nonzero id. */
static int trace_value_ok(uint16_t id, uint64_t value)
{
	if (id == (uint16_t)PROTO_ACTION_TRACE_MODE)
		return value <= 2ull;
	if (id == (uint16_t)PROTO_ACTION_TRACE_TARGET)
		return value != 0;
	return 0;
}

/* 1 when the command was queued. The caller holds st->mu.
 * The previous wait ends first. A command that needs a cell
 * raises the highlight on the player and sends nothing yet.
 * Trace mode and trace target collect digits and leave the
 * highlight down. Create and terrain are colon lines. A
 * leftover bind loads and does nothing.
 */
static int start_command(struct play_state *st, uint16_t id)
{
	const struct view_afford *row;
	uint64_t ignore = 0;

	if (id == (uint16_t)PROTO_ACTION_CREATE ||
	    id == (uint16_t)PROTO_ACTION_SPAWN ||
	    id == (uint16_t)PROTO_ACTION_MODIFY_TERRAIN)
		return 0;
	drop_wait(st);
	if (id == (uint16_t)PROTO_ACTION_TRACE_MODE ||
	    id == (uint16_t)PROTO_ACTION_TRACE_TARGET) {
		if (afford_row(&st->shown, id) == NULL)
			return 0;
		st->arg_action = id;
		st->arg_value = 0;
		st->arg_digits = 0;
		st->aim_action = 0;
		st->cursor_live = 0;
		st->tick++;
		pthread_cond_broadcast(&st->cv);
		return 0;
	}
	if (id == (uint16_t)PROTO_ACTION_DEPOSIT) {
		if (command_allowed(&st->shown, st->account, st->belief, id) &&
		    deposit_has(&st->shown, st->selected_id))
			return queue_action(st, id, 0);
		return 0;
	}
	if (id == (uint16_t)PROTO_ACTION_HARVEST || id == (uint16_t)PROTO_ACTION_WITHDRAW ||
	    id == (uint16_t)PROTO_ACTION_ATTACK) {
		if (command_allowed(&st->shown, st->account, st->belief, id))
			return queue_action(st, id, 0);
		row = afford_row(&st->shown, id);
		if (row != NULL && row->target_count > 1)
			raise_cursor(st, id);
		return 0;
	}
	if (id == (uint16_t)PROTO_ACTION_PICKUP) {
		if (one_entity(&st->shown, id, &ignore))
			return queue_action(st, id, 0);
		row = afford_row(&st->shown, id);
		if (row != NULL && row->target_count > 1)
			raise_cursor(st, id);
		return 0;
	}
	if (id == (uint16_t)PROTO_ACTION_DROP) {
		if (!afford_entity(&st->shown, id, st->selected_id, NULL, NULL))
			return 0;
		raise_cursor(st, id);
		return 0;
	}
	if (id == (uint16_t)PROTO_ACTION_KICK || id == (uint16_t)PROTO_ACTION_DESTROY ||
	    id == (uint16_t)PROTO_ACTION_DEATH || id == (uint16_t)PROTO_ACTION_SCAN) {
		if (!command_allowed(&st->shown, st->account, st->belief, id))
			return 0;
		raise_cursor(st, id);
		return 0;
	}
	if (command_allowed(&st->shown, st->account, st->belief, id))
		return queue_action(st, id, 0);
	return 0;
}

static int bind_hit(const struct client_key *key, unsigned char byte, unsigned char code)
{
	if (key->code != 0)
		return key->code == code;
	if (key->byte != 0)
		return code == 0 && key->byte == byte;
	return 0;
}

static int action_for_press(const struct ruleset_client *rules, unsigned char byte,
			    unsigned char code, uint16_t *id)
{
	uint16_t i;

	if (code != 0) {
		for (i = 1; i < CLIENT_BIND_COUNT; i++) {
			if (client_binds.by_action[i].code == code) {
				*id = i;
				return 1;
			}
		}
		return 0;
	}
	if (rules == NULL || rules->map_key == NULL)
		return 0;
	return rules->map_key(byte, id);
}

/* 1 when this press is a cursor key. The deltas are one cell. */
static int cursor_delta(unsigned char byte, unsigned char code, int *dx, int *dy)
{
	*dx = 0;
	*dy = 0;
	if (bind_hit(&client_binds.cursor_up, byte, code)) {
		*dy = 1;
		return 1;
	}
	if (bind_hit(&client_binds.cursor_down, byte, code)) {
		*dy = -1;
		return 1;
	}
	if (bind_hit(&client_binds.cursor_right, byte, code)) {
		*dx = 1;
		return 1;
	}
	if (bind_hit(&client_binds.cursor_left, byte, code)) {
		*dx = -1;
		return 1;
	}
	return 0;
}

/* The caller holds st->mu. A cursor that is not live consumes the key. */
static void step_cursor(struct play_state *st, int dx, int dy)
{
	int32_t x;
	int32_t y;

	if (!st->cursor_live)
		return;
	x = st->cursor_x + dx;
	y = st->cursor_y + dy;
	if (!view_has_cell(&st->shown, x, y))
		return;
	st->cursor_x = x;
	st->cursor_y = y;
	st->tick++;
	pthread_cond_broadcast(&st->cv);
}

static int csi_number(const unsigned char *buf, int n, int *out)
{
	int i = 0;
	int value = 0;

	if (n < 1 || buf[0] < '0' || buf[0] > '9')
		return 0;
	while (i < n && buf[i] >= '0' && buf[i] <= '9') {
		value = value * 10 + (buf[i] - '0');
		if (value > 1000)
			return 0;
		i++;
	}
	*out = value;
	return 1;
}

/* Arrows ignore the parameter bytes, so a modified arrow still
 * moves. A tilde final uses the first number: 11 through 15 and
 * 17 through 24, with the gaps the terminal leaves.
 */
static int csi_code(const unsigned char *buf, int n, unsigned char final, unsigned char *code)
{
	int num = 0;

	if (final == 'A') {
		*code = CLIENT_KEY_UP;
		return 1;
	}
	if (final == 'B') {
		*code = CLIENT_KEY_DOWN;
		return 1;
	}
	if (final == 'C') {
		*code = CLIENT_KEY_RIGHT;
		return 1;
	}
	if (final == 'D') {
		*code = CLIENT_KEY_LEFT;
		return 1;
	}
	if (final != '~' || !csi_number(buf, n, &num))
		return 0;
	if (num >= 11 && num <= 15) {
		*code = (unsigned char)(CLIENT_KEY_F1 + (num - 11));
		return 1;
	}
	if (num >= 17 && num <= 21) {
		*code = (unsigned char)(CLIENT_KEY_F1 + 5 + (num - 17));
		return 1;
	}
	if (num == 23) {
		*code = (unsigned char)(CLIENT_KEY_F1 + 10);
		return 1;
	}
	if (num == 24) {
		*code = CLIENT_KEY_F12;
		return 1;
	}
	return 0;
}

/* Up is +y, the same axis as a viewport move. */
static int scroll_delta(uint16_t id, int *dx, int *dy)
{
	*dx = 0;
	*dy = 0;
	if (id == (uint16_t)PROTO_ACTION_W) {
		*dy = 1;
		return 1;
	}
	if (id == (uint16_t)PROTO_ACTION_A) {
		*dx = -1;
		return 1;
	}
	if (id == (uint16_t)PROTO_ACTION_S) {
		*dy = -1;
		return 1;
	}
	if (id == (uint16_t)PROTO_ACTION_D) {
		*dx = 1;
		return 1;
	}
	return 0;
}

/* 1 when byte or code is a press to dispatch. 0 when this byte
 * only advanced an escape sequence. A lone ESC does not cancel.
 * The next byte, when it is not '[' or 'O', sets *cancel and is
 * dispatched. CSI state 4 drops a sequence that overflowed the
 * parameter buffer. SS3 is one final byte: arrows and F1 through F4.
 */
static int take_press(struct play_state *st, unsigned char c, unsigned char *byte,
		      unsigned char *code, int *cancel)
{
	*byte = 0;
	*code = 0;
	*cancel = 0;
	if (st->esc_state == 1) {
		st->esc_state = 0;
		if (c == '[') {
			st->esc_state = 2;
			st->esc_n = 0;
			return 0;
		}
		if (c == 'O') {
			st->esc_state = 3;
			return 0;
		}
		*cancel = 1;
		*byte = c;
		return 1;
	}
	if (st->esc_state == 2 || st->esc_state == 4) {
		int collecting = st->esc_state == 2;

		if (c < 0x20) {
			st->esc_state = 0;
			st->esc_n = 0;
			return 0;
		}
		if (c < 0x40) {
			if (collecting && st->esc_n < (int)sizeof st->esc_buf)
				st->esc_buf[st->esc_n++] = c;
			else
				st->esc_state = 4;
			return 0;
		}
		if (collecting && csi_code(st->esc_buf, st->esc_n, c, code)) {
			st->esc_state = 0;
			st->esc_n = 0;
			return 1;
		}
		st->esc_state = 0;
		st->esc_n = 0;
		return 0;
	}
	if (st->esc_state == 3) {
		st->esc_state = 0;
		if (c == 'A')
			*code = CLIENT_KEY_UP;
		else if (c == 'B')
			*code = CLIENT_KEY_DOWN;
		else if (c == 'C')
			*code = CLIENT_KEY_RIGHT;
		else if (c == 'D')
			*code = CLIENT_KEY_LEFT;
		else if (c == 'P')
			*code = CLIENT_KEY_F1;
		else if (c == 'Q')
			*code = (unsigned char)(CLIENT_KEY_F1 + 1);
		else if (c == 'R')
			*code = (unsigned char)(CLIENT_KEY_F1 + 2);
		else if (c == 'S')
			*code = (unsigned char)(CLIENT_KEY_F1 + 3);
		else
			return 0;
		return 1;
	}
	if (c == 0x1b) {
		st->esc_state = 1;
		return 0;
	}
	*byte = c;
	return 1;
}

/* 1 the thread should leave. 0 keep reading. The quit key replaces
 * a failure already stored, so a quit typed as the peer closes
 * still exits 0. SAY edits a line on the > prompt. / opens that
 * line with / already entered. The GM key edits a line on the :
 * prompt. Esc cancels it. Enter sends it when the line is not
 * empty. The quit key is a character while that line is open.
 *
 * A scan hold sits in front of the say line, the GM line, and
 * key dispatch. The next completed press clears it and is not
 * dispatched. A byte that only advances an escape sequence
 * leaves the hold up.
 *
 * Outside say mode, Enter is '\\n' and '\\r'. While trace or
 * target is collecting digits, those bytes finish the number.
 * While a cell is being chosen, including create and terrain
 * after the GM line, they send that cell. Otherwise they fire
 * the command bound to ENTER.
 *
 * Cursor keys do nothing until that wait is up. The highlight
 * starts on the player. Esc ends the wait when the next byte
 * shows it was not an arrow or a function key, and that byte is
 * then handled on its own.
 */
/* The caller holds st->mu. The player is placed on the center cell. */
static void home_map(struct play_state *st, struct belief_cache *map)
{
	int32_t px = 0;
	int32_t py = 0;
	int have = 0;
	uint32_t vw = 0;
	uint32_t vh = 0;
	int cols = COLS > 0 ? COLS : 1;
	int lines = LINES > 0 ? LINES : 1;

	if (map == NULL)
		return;
	have = player_cell(&st->shown, st->account, &px, &py);
	belief_cache_span(map, (uint32_t)cols, (uint32_t)lines, &vw, &vh);
	belief_cache_home(map, vw, vh, have, px, py, &st->map_x, &st->map_y);
}

static int handle_byte(struct play_state *st, unsigned char c)
{
	unsigned char byte = 0;
	unsigned char code = 0;
	uint16_t id = 0;
	int cancel = 0;
	int queued = 0;
	int dx = 0;
	int dy = 0;

	pthread_mutex_lock(&st->mu);
	if (st->hold) {
		pthread_mutex_unlock(&st->mu);
		if (!take_press(st, c, &byte, &code, &cancel))
			return 0;
		pthread_mutex_lock(&st->mu);
		st->hold = 0;
		st->hold_len = 0;
		st->hold_text[0] = '\0';
		st->tick++;
		pthread_cond_broadcast(&st->cv);
		pthread_mutex_unlock(&st->mu);
		return 0;
	}
	if (st->saying || st->gming) {
		int gm_line = st->gming;

		if (c == 0x1b) {
			st->saying = 0;
			st->gming = 0;
			st->say_len = 0;
			st->say_text[0] = '\0';
			touch_prompt(st);
			pthread_mutex_unlock(&st->mu);
			return 0;
		}
		if (c == '\n' || c == '\r') {
			if (st->say_len > 0)
				queued = gm_line ? queue_gm(st) : queue_say(st);
			st->saying = 0;
			st->gming = 0;
			st->say_len = 0;
			st->say_text[0] = '\0';
			touch_prompt(st);
			pthread_mutex_unlock(&st->mu);
			if (queued)
				wake_net(st);
			return 0;
		}
		if (c == 0x7f || c == '\b') {
			if (st->say_len > 0) {
				st->say_len--;
				st->say_text[st->say_len] = '\0';
				touch_prompt(st);
			}
			pthread_mutex_unlock(&st->mu);
			return 0;
		}
		if (c >= 0x20 && c <= 0x7e && st->say_len < (int)PROTO_CHAT_MAX) {
			st->say_text[st->say_len++] = (char)c;
			st->say_text[st->say_len] = '\0';
			touch_prompt(st);
		}
		pthread_mutex_unlock(&st->mu);
		return 0;
	}
	pthread_mutex_unlock(&st->mu);

	if (!take_press(st, c, &byte, &code, &cancel))
		return 0;
	if (code == 0 && (byte == '\n' || byte == '\r')) {
		byte = 0;
		code = CLIENT_KEY_ENTER;
	}

	pthread_mutex_lock(&st->mu);
	if (cancel)
		drop_wait(st);
	if (st->map_open) {
		int sdx = 0;
		int sdy = 0;
		int scroll = cursor_delta(byte, code, &sdx, &sdy);

		if (!scroll && action_for_press(st->rules, byte, code, &id) &&
		    scroll_delta(id, &sdx, &sdy))
			scroll = 1;
		if (scroll && st->belief != NULL && COLS > 0 && LINES > 0) {
			uint32_t vw = 0;
			uint32_t vh = 0;

			belief_cache_span(st->belief, (uint32_t)COLS, (uint32_t)LINES, &vw, &vh);
			if (vw > 0 && vh > 0)
				belief_cache_nudge(st->belief, vw, vh, sdx, sdy, &st->map_x,
						   &st->map_y);
			st->tick++;
			pthread_cond_broadcast(&st->cv);
			pthread_mutex_unlock(&st->mu);
			return 0;
		}
		st->map_open = 0;
		st->tick++;
		pthread_cond_broadcast(&st->cv);
		pthread_mutex_unlock(&st->mu);
		return 0;
	}
	if (bind_hit(&client_binds.quit, byte, code)) {
		pthread_mutex_unlock(&st->mu);
		request_stop(st, STOP_QUIT);
		return 1;
	}
	if (st->arg_action != 0 && code == 0 && byte >= '0' && byte <= '9') {
		if (st->arg_digits < 18 && st->arg_value <= (UINT64_MAX - 9ull) / 10ull) {
			st->arg_value = st->arg_value * 10ull + (uint64_t)(byte - '0');
			st->arg_digits++;
			st->tick++;
			pthread_cond_broadcast(&st->cv);
		}
		pthread_mutex_unlock(&st->mu);
		return 0;
	}
	if (st->arg_action != 0 && code == 0 && (byte == 0x7f || byte == '\b')) {
		if (st->arg_digits > 0) {
			st->arg_value /= 10ull;
			st->arg_digits--;
			st->tick++;
			pthread_cond_broadcast(&st->cv);
		}
		pthread_mutex_unlock(&st->mu);
		return 0;
	}
	if (st->arg_action != 0 && code == CLIENT_KEY_ENTER) {
		if (st->arg_action == (uint16_t)PROTO_ACTION_TRACE_MODE ||
		    st->arg_action == (uint16_t)PROTO_ACTION_TRACE_TARGET) {
			if (st->arg_digits > 0 &&
			    trace_value_ok(st->arg_action, st->arg_value) &&
			    afford_row(&st->shown, st->arg_action) != NULL)
				queued = queue_action(st, st->arg_action, st->arg_value);
		}
		drop_wait(st);
		pthread_mutex_unlock(&st->mu);
		if (queued)
			wake_net(st);
		return 0;
	}
	if (st->spawn_wait && code == CLIENT_KEY_ENTER) {
		queued = queue_birth(st, st->spawn_caste, st->spawn_kind, st->cursor_x,
				     st->cursor_y);
		if (queued)
			drop_wait(st);
		pthread_mutex_unlock(&st->mu);
		if (queued)
			wake_net(st);
		return 0;
	}
	if (st->place_wait && code == CLIENT_KEY_ENTER) {
		queued = 0;
		if (st->qn < PLAY_QCAP) {
			st->q[st->qt].id = st->place_action;
			st->q[st->qt].kind = 0;
			st->q[st->qt].typed = st->place_value;
			st->q[st->qt].x = st->cursor_x;
			st->q[st->qt].y = st->cursor_y;
			st->q[st->qt].have_cell = 1;
			st->qt = (st->qt + 1) % PLAY_QCAP;
			st->qn++;
			queued = 1;
		}
		if (queued)
			drop_wait(st);
		pthread_mutex_unlock(&st->mu);
		if (queued)
			wake_net(st);
		return 0;
	}
	if (st->aim_action != 0 && code == CLIENT_KEY_ENTER) {
		queued = confirm_aim(st);
		pthread_mutex_unlock(&st->mu);
		if (queued)
			wake_net(st);
		return 0;
	}
	if (cursor_delta(byte, code, &dx, &dy)) {
		step_cursor(st, dx, dy);
		pthread_mutex_unlock(&st->mu);
		return 0;
	}
	if (st->arg_action == 0 && bind_hit(&client_binds.say, byte, code)) {
		drop_wait(st);
		st->saying = 1;
		st->gming = 0;
		st->say_len = 0;
		st->say_text[0] = '\0';
		touch_prompt(st);
		pthread_mutex_unlock(&st->mu);
		return 0;
	}
	if (st->gm && st->arg_action == 0 && bind_hit(&client_binds.gm, byte, code)) {
		drop_wait(st);
		st->gming = 1;
		st->saying = 0;
		st->say_len = 0;
		st->say_text[0] = '\0';
		touch_prompt(st);
		pthread_mutex_unlock(&st->mu);
		return 0;
	}
	if (st->arg_action == 0 && code == 0 && byte == '/') {
		uint16_t slash_id = 0;

		if (!action_for_press(st->rules, byte, code, &slash_id)) {
			drop_wait(st);
			st->saying = 1;
			st->gming = 0;
			st->say_len = 1;
			st->say_text[0] = '/';
			st->say_text[1] = '\0';
			touch_prompt(st);
			pthread_mutex_unlock(&st->mu);
			return 0;
		}
	}
	if (code == 0 && byte == 'm') {
		if (st->belief != NULL && belief_cache_ready(st->belief)) {
			drop_wait(st);
			home_map(st, st->belief);
			st->map_open = 1;
			st->tick++;
			pthread_cond_broadcast(&st->cv);
		}
		pthread_mutex_unlock(&st->mu);
		return 0;
	}
	if (action_for_press(st->rules, byte, code, &id)) {
		if (st->aim_action != 0 && st->arg_action == 0 && id == st->aim_action)
			queued = confirm_aim(st);
		else
			queued = start_command(st, id);
		pthread_mutex_unlock(&st->mu);
		if (queued)
			wake_net(st);
		return 0;
	}
	pthread_mutex_unlock(&st->mu);
	if (code == 0 && byte >= '1' && byte <= '8') {
		unsigned line = (unsigned)(byte - '1');

		pthread_mutex_lock(&st->mu);
		if (line < st->shown.cargo_count) {
			st->selected_id = st->shown.cargo[line].object_id;
			st->tick++;
			pthread_cond_broadcast(&st->cv);
		}
		pthread_mutex_unlock(&st->mu);
	}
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
}

static int cargo_contains(const struct view_image *view, uint64_t id)
{
	uint32_t i;

	if (id == 0)
		return 0;
	for (i = 0; i < view->cargo_count; i++) {
		if (view->cargo[i].object_id == id)
			return 1;
	}
	return 0;
}

static void rebase_selection(struct play_state *st)
{
	if (cargo_contains(&st->shown, st->selected_id))
		return;
	if (st->shown.cargo_count > 0)
		st->selected_id = st->shown.cargo[0].object_id;
	else
		st->selected_id = 0;
}

static void publish_view(struct play_state *st, const struct view_image *live,
			 int got)
{
	pthread_mutex_lock(&st->mu);
	if (got == 1) {
		st->shown = *live;
		st->status[0] = '\0';
		rebase_selection(st);
		if (st->aim_action != 0 && !aim_still(&st->shown, st->aim_action))
			st->aim_action = 0;
		if (st->arg_action != 0 && !aim_still(&st->shown, st->arg_action)) {
			st->arg_action = 0;
			st->arg_value = 0;
			st->arg_digits = 0;
		}
		/* The spawn cursor and the create or terrain cursor
		 * stay up across a newer snapshot.
		 */
		if (st->aim_action == 0 && st->arg_action == 0 && !st->spawn_wait &&
		    !st->place_wait)
			st->cursor_live = 0;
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

/* 1 when this command should be written. Movement, a single
 * harvest, and deposit keep x and y at 0. The cursor cell is
 * the kick, destroy, death, scan, and drop cell. Create and terrain
 * with a frozen cell are sent before this function runs.
 * Trace mode and trace target keep x and y at 0 and put the
 * typed value in target_id.
 */
static int aim_command(const struct view_image *live, uint64_t account,
		      const struct belief_cache *belief, uint16_t id, uint64_t typed,
		      int32_t cx, int32_t cy, uint64_t selected, int32_t *x, int32_t *y,
		      uint64_t *target)
{
	uint64_t entity = 0;
	int32_t ix = 0;
	int32_t iy = 0;

	*x = 0;
	*y = 0;
	*target = 0;
	if (id == (uint16_t)PROTO_ACTION_DEPOSIT) {
		if (selected == 0 || !command_allowed(live, account, belief, id) ||
		    !deposit_has(live, selected))
			return 0;
		*target = selected;
		return 1;
	}
	if (id == (uint16_t)PROTO_ACTION_HARVEST || id == (uint16_t)PROTO_ACTION_WITHDRAW ||
	    id == (uint16_t)PROTO_ACTION_ATTACK) {
		if (one_entity(live, id, &entity) && command_allowed(live, account, belief, id)) {
			*target = entity;
			return 1;
		}
		if (target_at(live, id, cx, cy, &entity)) {
			*x = cx;
			*y = cy;
			*target = entity;
			return 1;
		}
		return 0;
	}
	if (id == (uint16_t)PROTO_ACTION_PICKUP) {
		if (one_entity(live, id, &entity) &&
		    afford_entity(live, id, entity, &ix, &iy)) {
			*x = ix;
			*y = iy;
			*target = entity;
			return 1;
		}
		if (target_at(live, id, cx, cy, &entity)) {
			*x = cx;
			*y = cy;
			*target = entity;
			return 1;
		}
		return 0;
	}
	if (id == (uint16_t)PROTO_ACTION_DROP) {
		if (!afford_entity(live, id, selected, NULL, NULL))
			return 0;
		*x = cx;
		*y = cy;
		*target = selected;
		return 1;
	}
	if (id == (uint16_t)PROTO_ACTION_CREATE) {
		if (typed == 0)
			return 0;
		*x = cx;
		*y = cy;
		*target = typed;
		return 1;
	}
	if (id == (uint16_t)PROTO_ACTION_MODIFY_TERRAIN) {
		if (!afford_entity(live, id, typed, NULL, NULL))
			return 0;
		*x = cx;
		*y = cy;
		*target = typed;
		return 1;
	}
	if (id == (uint16_t)PROTO_ACTION_PAUSE || id == (uint16_t)PROTO_ACTION_UNPAUSE) {
		if (!command_allowed(live, account, belief, id))
			return 0;
		return 1;
	}
	if (id == (uint16_t)PROTO_ACTION_TRACE_MODE ||
	    id == (uint16_t)PROTO_ACTION_TRACE_TARGET) {
		if (!command_allowed(live, account, belief, id) || !trace_value_ok(id, typed))
			return 0;
		*target = typed;
		return 1;
	}
	if (id == (uint16_t)PROTO_ACTION_KICK || id == (uint16_t)PROTO_ACTION_DESTROY ||
	    id == (uint16_t)PROTO_ACTION_DEATH || id == (uint16_t)PROTO_ACTION_SCAN) {
		if (!command_allowed(live, account, belief, id))
			return 0;
		*x = cx;
		*y = cy;
		return 1;
	}
	if (!command_allowed(live, account, belief, id))
		return 0;
	*target = command_target(live, id);
	return 1;
}

/* The socket, COMMAND frames, and HEARTBEAT frames belong to this
 * thread. A snapshot is published only when take_snapshot kept it.
 * A GM reply updates the caste table before the next read. The
 * mutex is not held across the socket.
 */
static int take_play_frame(struct play_state *st, struct view_image *live,
			   char *scan_text, uint32_t *scan_n)
{
	struct proto_gm_reply reply;
	int got;

	memset(&reply, 0, sizeof reply);
	got = take_frame(st->fd, live, st->account, scan_text, scan_n, &reply, st->belief,
			 NULL);
	if (got >= 0 && reply.op != 0) {
		pthread_mutex_lock(&st->mu);
		remember_castes(st, reply.text, reply.text_len);
		pthread_mutex_unlock(&st->mu);
	}
	return got;
}

/* 0 stored, or there was nothing to store. -1 the cache rejected
 * the window. A different non-zero world_gen clears the cache
 * inside the merge. Generation 0 does not clear a known one.
 */
static int merge_belief(struct belief_cache *map, const struct view_image *live)
{
	struct proto_map6_cell cells[PROTO_VIEW6_CELLS];
	const char *names[PROTO_VIEW_MAX_OBJECTS];
	char stored[PROTO_VIEW_MAX_OBJECTS][PROTO_VIEW_NAME_MAX + 1u];
	uint32_t i;
	uint32_t n;

	if (live->cell_count != (uint32_t)PROTO_VIEW6_CELLS)
		return 0;
	for (i = 0; i < (uint32_t)PROTO_VIEW6_CELLS; i++) {
		memset(&cells[i], 0, sizeof cells[i]);
		cells[i].x = live->cells[i].x;
		cells[i].y = live->cells[i].y;
		cells[i].terrain_id = live->cells[i].material_id;
		cells[i].flags = live->cells[i].flags;
		cells[i].watermark = live->cell_watermark[i];
	}
	n = live->object_count;
	if (n > PROTO_VIEW_MAX_OBJECTS)
		n = PROTO_VIEW_MAX_OBJECTS;
	for (i = 0; i < n; i++) {
		uint32_t k;

		stored[i][0] = '\0';
		names[i] = stored[i];
		for (k = 0; k < live->name_count; k++) {
			if (live->names[k].object_id != live->objects[i].object_id)
				continue;
			memcpy(stored[i], live->names[k].text, PROTO_VIEW_NAME_MAX);
			stored[i][PROTO_VIEW_NAME_MAX] = '\0';
			break;
		}
	}
	return belief_cache_merge(map, live->origin_x, live->origin_y, live->world_gen, cells,
				  (uint32_t)PROTO_VIEW6_CELLS, live->objects, n, names);
}

static int absorb_belief(struct play_state *st, const struct view_image *live)
{
	if (st->belief == NULL || live == NULL)
		return 0;
	if (live->ruleset_id != 6u || !live->have_window)
		return 0;
	if (merge_belief(st->belief, live) < 0)
		return -1;
	return 0;
}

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
		struct play_cmd cmd;
		int have_cmd = 0;

		memset(&cmd, 0, sizeof cmd);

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
			int32_t cx;
			int32_t cy;
			int32_t x;
			int32_t y;
			uint64_t sel;
			uint64_t target;

			pthread_mutex_lock(&st->mu);
			cx = st->cursor_x;
			cy = st->cursor_y;
			sel = st->selected_id;
			pthread_mutex_unlock(&st->mu);
			/* Birth, create, spawn, and terrain freeze the
			 * cell on the command. The live cursor is not read.
			 */
			if (cmd.have_cell) {
				if (send_command(st->fd, st->account, cmd.id, cmd.x, cmd.y,
						 cmd.typed, cmd.kind) != 0) {
					request_stop(st, STOP_FAIL);
					break;
				}
				continue;
			}
			if (aim_command(&live, st->account, st->belief, cmd.id, cmd.typed, cx, cy,
					sel, &x, &y, &target) &&
			    send_command(st->fd, st->account, cmd.id, x, y, target, 0) != 0) {
				request_stop(st, STOP_FAIL);
				break;
			}
			continue;
		}
		{
			uint8_t scope = 0;
			char said[PROTO_CHAT_MAX];
			char who[PROTO_USERNAME_MAX + 1u];
			char to[PROTO_USERNAME_MAX + 1u];
			uint16_t said_n = 0;
			int have_say = 0;

			memset(who, 0, sizeof who);
			memset(to, 0, sizeof to);
			pthread_mutex_lock(&st->mu);
			if (st->say_qn > 0) {
				scope = st->chat_q[st->say_qh].scope;
				said_n = st->chat_q[st->say_qh].len;
				if (said_n > PROTO_CHAT_MAX)
					said_n = PROTO_CHAT_MAX;
				memcpy(said, st->chat_q[st->say_qh].text, said_n);
				memcpy(to, st->chat_q[st->say_qh].target_name, sizeof to);
				to[PROTO_USERNAME_MAX] = '\0';
				if (st->display_name[0] != '\0')
					snprintf(who, sizeof who, "%s", st->display_name);
				else
					snprintf(who, sizeof who, "%s", st->username);
				st->say_qh = (st->say_qh + 1) % SAY_QCAP;
				st->say_qn--;
				have_say = 1;
			}
			pthread_mutex_unlock(&st->mu);
			if (have_say) {
				if (send_chat(st->fd, st->account, scope, who, to, said, said_n) != 0) {
					request_stop(st, STOP_FAIL);
					break;
				}
				continue;
			}
		}
		{
			uint8_t desire[DESIRE_PAY_MAX];
			uint32_t desire_n = 0;
			int have_desire = 0;

			pthread_mutex_lock(&st->mu);
			if (st->desire_qn > 0) {
				desire_n = st->desire_q[st->desire_qh].nbytes;
				if (desire_n > DESIRE_PAY_MAX)
					desire_n = DESIRE_PAY_MAX;
				memcpy(desire, st->desire_q[st->desire_qh].bytes, desire_n);
				st->desire_qh = (st->desire_qh + 1) % DESIRE_QCAP;
				st->desire_qn--;
				have_desire = 1;
			}
			pthread_mutex_unlock(&st->mu);
			if (have_desire) {
				if (send_desire(st->fd, desire, desire_n) != 0) {
					request_stop(st, STOP_FAIL);
					break;
				}
				continue;
			}
		}
		{
			uint8_t request[DESIRE_PAY_MAX];
			uint32_t request_n = 0;
			int have_request = 0;

			pthread_mutex_lock(&st->mu);
			if (st->request_qn > 0) {
				request_n = st->request_q[st->request_qh].nbytes;
				if (request_n > DESIRE_PAY_MAX)
					request_n = DESIRE_PAY_MAX;
				memcpy(request, st->request_q[st->request_qh].bytes, request_n);
				st->request_qh = (st->request_qh + 1) % DESIRE_QCAP;
				st->request_qn--;
				have_request = 1;
			}
			pthread_mutex_unlock(&st->mu);
			if (have_request) {
				if (send_inspect_request(st->fd, request, request_n) != 0) {
					request_stop(st, STOP_FAIL);
					break;
				}
				continue;
			}
		}
		{
			struct proto_gm_admin gm_body;
			int have_gm = 0;

			pthread_mutex_lock(&st->mu);
			if (st->gm_qn > 0) {
				gm_body = st->gm_q[st->gm_qh];
				st->gm_qh = (st->gm_qh + 1) % GM_QCAP;
				st->gm_qn--;
				have_gm = 1;
			}
			pthread_mutex_unlock(&st->mu);
			if (have_gm) {
				if (send_gm(st->fd, &gm_body) != 0) {
					request_stop(st, STOP_FAIL);
					break;
				}
				continue;
			}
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
			char scan_text[PROTO_SCAN_MAX + 1u];
			uint32_t scan_n = 0;
			int got = take_play_frame(st, &live, scan_text, &scan_n);
			int noted = 0;

			if (got < 0) {
				request_stop(st, STOP_FAIL);
				break;
			}
			/* A tick's results sit in front of its snapshot.
			 * Read what is already buffered and draw once.
			 * A second scan in this batch replaces the first.
			 */
			while (got == 3 || got == 4) {
				struct pollfd more;

				if (got == 4 && absorb_belief(st, &live) != 0) {
					request_stop(st, STOP_FAIL);
					got = -1;
					break;
				}
				if (got == 3)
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
				got = take_play_frame(st, &live, scan_text, &scan_n);
				if (got < 0) {
					request_stop(st, STOP_FAIL);
					break;
				}
			}
			if (got < 0)
				break;
			if ((got == 1 || got == 4) && absorb_belief(st, &live) != 0) {
				request_stop(st, STOP_FAIL);
				break;
			}
			if (scan_n > 0) {
				pthread_mutex_lock(&st->mu);
				memcpy(st->hold_text, scan_text, scan_n);
				st->hold_text[scan_n] = '\0';
				st->hold_len = scan_n;
				st->hold = 1;
				st->tick++;
				pthread_cond_broadcast(&st->cv);
				pthread_mutex_unlock(&st->mu);
			}
			if (got == 0 || got == 4) {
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
	release_cache(st->belief, 1);
	st->belief = NULL;
	free(st);
}

/* 0 the player quit or stdin is not a terminal. -1 the view failed.
 * Login has already applied the first snapshot. A terminal then
 * starts the signal, display, input, and network threads. A
 * redirected stdout keeps the text map; a terminal draws it with
 * ncurses. Silence is a quiet world, not a failed command.
 */
static int play(int *fd_io, uint64_t account, uint16_t kind, uint64_t expires_unix,
		const struct view_image *view, const char *username,
		const char *display_name, const char *gamename,
		struct belief_cache *belief, const char *team_name)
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
	if (rules == NULL || rules->draw == NULL || rules->map_key == NULL) {
		release_cache(belief, 1);
		return -1;
	}
	if (!isatty(STDIN_FILENO)) {
		int text_rc = 0;

		if (ruleset_rich(view->ruleset_id)) {
			uint64_t selected = 0;

			if (view->cargo_count > 0)
				selected = view->cargo[0].object_id;
			if (write_ruleset_text(rules, view, account, belief, NULL, selected, 0, 0,
						0) != 0)
				text_rc = -1;
		} else if (print_map(rules, view, account) != 0) {
			text_rc = -1;
		}
		if (text_rc == 0)
			fflush(stdout);
		release_cache(belief, 1);
		return text_rc;
	}
	st = calloc(1, sizeof *st);
	if (st == NULL) {
		release_cache(belief, 1);
		return -1;
	}
	st->wake_r = -1;
	st->wake_w = -1;
	st->belief = belief;
	st->fd = *fd_io;
	st->fd_owner = fd_io;
	st->account = account;
	st->chat_scope = PROTO_CHAT_WORLD;
	st->expires_unix = expires_unix;
	st->shown = *view;
	st->rules = rules;
	st->tick = 1;
	st->selected_id = 0;
	if (view->cargo_count > 0)
		st->selected_id = view->cargo[0].object_id;
	if (!player_cell(view, account, &st->cursor_x, &st->cursor_y)) {
		st->cursor_x = 0;
		st->cursor_y = 0;
	}
	atomic_init(&st->stop, STOP_NONE);
	if (username == NULL)
		username = "";
	if (gamename == NULL)
		gamename = "";
	snprintf(st->username, sizeof st->username, "%s", username);
	if (display_name != NULL && display_name[0] != '\0')
		snprintf(st->display_name, sizeof st->display_name, "%s", display_name);
	if (team_name != NULL && team_name[0] != '\0')
		snprintf(st->team_name, sizeof st->team_name, "%s", team_name);
	snprintf(st->gamename, sizeof st->gamename, "%s", gamename);
	st->gm = kind == (uint16_t)PROTO_ACCOUNT_GAME_MASTER;
	if (pthread_mutex_init(&st->mu, NULL) != 0) {
		play_state_finish(st);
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

/* Names are the protocol symbols. QUIT, SAY, and CURSOR_* are
 * this client's keys. ENTER and LEAVE may be omitted. A line
 * still named PROTO_ACTION_RIGHT or PROTO_ACTION_LEFT is ignored.
 * The six movement and cargo actions and QUIT are required. Kick,
 * destroy, death, create, terrain, pickup, drop, pause, unpause, trace
 * mode, trace target, scan, withdraw, and attack may be omitted. SAY, GM, and the cursor
 * names may be omitted. An omitted GM uses ':' when that byte is free.
 * An omitted scan uses 'i' when that byte is free. An omitted
 * withdraw uses 'l' when that byte is free. An omitted attack
 * uses 'f' when that byte is free. A
 * value is one byte or one of UP, DOWN, LEFT, RIGHT, ENTER, and
 * F1 through F12. A byte or a word used twice is a bad file.
 */
struct bind_spec {
	const char *name;
	int id;
	int required;
};

static const struct bind_spec bind_specs[] = {
	{ "PROTO_ACTION_ENTER", (int)PROTO_ACTION_ENTER, 0 },
	{ "PROTO_ACTION_LEAVE", (int)PROTO_ACTION_LEAVE, 0 },
	{ "PROTO_ACTION_W", (int)PROTO_ACTION_W, 1 },
	{ "PROTO_ACTION_A", (int)PROTO_ACTION_A, 1 },
	{ "PROTO_ACTION_S", (int)PROTO_ACTION_S, 1 },
	{ "PROTO_ACTION_D", (int)PROTO_ACTION_D, 1 },
	{ "PROTO_ACTION_HARVEST", (int)PROTO_ACTION_HARVEST, 1 },
	{ "PROTO_ACTION_ATTACK", (int)PROTO_ACTION_ATTACK, 0 },
	{ "PROTO_ACTION_DEPOSIT", (int)PROTO_ACTION_DEPOSIT, 1 },
	{ "PROTO_ACTION_KICK", (int)PROTO_ACTION_KICK, 0 },
	{ "PROTO_ACTION_DESTROY", (int)PROTO_ACTION_DESTROY, 0 },
	{ "PROTO_ACTION_DEATH", (int)PROTO_ACTION_DEATH, 0 },
	{ "PROTO_ACTION_CREATE", (int)PROTO_ACTION_CREATE, 0 },
	{ "PROTO_ACTION_MODIFY_TERRAIN", (int)PROTO_ACTION_MODIFY_TERRAIN, 0 },
	{ "PROTO_ACTION_PICKUP", (int)PROTO_ACTION_PICKUP, 0 },
	{ "PROTO_ACTION_DROP", (int)PROTO_ACTION_DROP, 0 },
	{ "PROTO_ACTION_PAUSE", (int)PROTO_ACTION_PAUSE, 0 },
	{ "PROTO_ACTION_UNPAUSE", (int)PROTO_ACTION_UNPAUSE, 0 },
	{ "PROTO_ACTION_TRACE_MODE", (int)PROTO_ACTION_TRACE_MODE, 0 },
	{ "PROTO_ACTION_TRACE_TARGET", (int)PROTO_ACTION_TRACE_TARGET, 0 },
	{ "PROTO_ACTION_SCAN", (int)PROTO_ACTION_SCAN, 0 },
	{ "PROTO_ACTION_WITHDRAW", (int)PROTO_ACTION_WITHDRAW, 0 },
	{ "QUIT", -1, 1 },
	{ "SAY", -2, 0 },
	{ "GM", -7, 0 },
	{ "CURSOR_UP", -3, 0 },
	{ "CURSOR_DOWN", -4, 0 },
	{ "CURSOR_LEFT", -5, 0 },
	{ "CURSOR_RIGHT", -6, 0 }
};

static char *trim_span(char *s)
{
	char *end;

	while (*s == ' ' || *s == '\t')
		s++;
	end = s + strlen(s);
	while (end > s && (end[-1] == ' ' || end[-1] == '\t' ||
			   end[-1] == '\n' || end[-1] == '\r'))
		end--;
	*end = '\0';
	return s;
}

static int named_code(const char *val, unsigned char *code)
{
	unsigned char i;

	for (i = 1; i <= CLIENT_KEY_F12; i++) {
		const char *word = key_word(i);

		if (word != NULL && strcmp(val, word) == 0) {
			*code = i;
			return 1;
		}
	}
	return 0;
}

static int parse_key_value(const char *val, struct client_key *out)
{
	memset(out, 0, sizeof *out);
	if (val[0] == '\0')
		return -1;
	if (val[1] == '\0') {
		out->byte = (unsigned char)val[0];
		return 0;
	}
	if (!named_code(val, &out->code))
		return -1;
	return 0;
}

static int same_key(const struct client_key *a, const struct client_key *b)
{
	if (a->code != 0 && a->code == b->code)
		return 1;
	if (a->byte != 0 && a->byte == b->byte)
		return 1;
	return 0;
}

static int key_taken(const struct client_binds *b, const struct client_key *key)
{
	int i;

	if (same_key(&b->quit, key) || same_key(&b->say, key) || same_key(&b->gm, key) ||
	    same_key(&b->cursor_up, key) || same_key(&b->cursor_down, key) ||
	    same_key(&b->cursor_left, key) || same_key(&b->cursor_right, key))
		return 1;
	for (i = 1; i < CLIENT_BIND_COUNT; i++) {
		if (same_key(&b->by_action[i], key))
			return 1;
	}
	return 0;
}

static struct client_key *cursor_slot(struct client_binds *b, int id)
{
	if (id == -3)
		return &b->cursor_up;
	if (id == -4)
		return &b->cursor_down;
	if (id == -5)
		return &b->cursor_left;
	if (id == -6)
		return &b->cursor_right;
	return NULL;
}

static int assign_bind(struct client_binds *b, int seen[], int *quit_seen,
		       int *say_seen, int id, const struct client_key *key)
{
	struct client_key *slot;

	if ((key->byte == 0 && key->code == 0) || key_taken(b, key))
		return -1;
	slot = cursor_slot(b, id);
	if (slot != NULL) {
		if (slot->byte != 0 || slot->code != 0)
			return -1;
		*slot = *key;
		return 0;
	}
	if (id == -2) {
		if (say_seen == NULL || *say_seen)
			return -1;
		b->say = *key;
		*say_seen = 1;
		return 0;
	}
	if (id == -7) {
		if (b->gm.byte != 0 || b->gm.code != 0)
			return -1;
		b->gm = *key;
		return 0;
	}
	if (id < 0) {
		if (*quit_seen)
			return -1;
		b->quit = *key;
		*quit_seen = 1;
		return 0;
	}
	if (id <= 0 || id >= CLIENT_BIND_COUNT || seen[id])
		return -1;
	b->by_action[id] = *key;
	seen[id] = 1;
	return 0;
}

static int parse_bind_line(char *line, struct client_binds *b, int seen[],
			   int *quit_seen, int *say_seen)
{
	char *name;
	char *val;
	char *eq;
	struct client_key key;
	size_t i;

	name = trim_span(line);
	if (name[0] == '\0' || name[0] == '#')
		return 0;
	eq = strchr(name, '=');
	if (eq == NULL)
		return -1;
	*eq = '\0';
	val = trim_span(eq + 1);
	name = trim_span(name);
	if (strcmp(name, "PROTO_ACTION_RIGHT") == 0 || strcmp(name, "PROTO_ACTION_LEFT") == 0)
		return 0;
	if (name[0] == '\0' || parse_key_value(val, &key) != 0)
		return -1;
	for (i = 0; i < sizeof bind_specs / sizeof bind_specs[0]; i++) {
		if (strcmp(name, bind_specs[i].name) != 0)
			continue;
		return assign_bind(b, seen, quit_seen, say_seen, bind_specs[i].id, &key);
	}
	return -1;
}

static int binds_complete(const struct client_binds *b, const int seen[],
			  int quit_seen)
{
	size_t i;

	for (i = 0; i < sizeof bind_specs / sizeof bind_specs[0]; i++) {
		if (!bind_specs[i].required)
			continue;
		if (bind_specs[i].id < 0) {
			if (!quit_seen || (b->quit.byte == 0 && b->quit.code == 0))
				return -1;
			continue;
		}
		if (!seen[bind_specs[i].id])
			return -1;
	}
	return 0;
}

/* An omitted cursor name keeps that arrow, unless the word is
 * already a command.
 */
static void fill_cursor_defaults(struct client_binds *b)
{
	struct client_key key;

	memset(&key, 0, sizeof key);
	if (b->cursor_up.byte == 0 && b->cursor_up.code == 0) {
		key.code = CLIENT_KEY_UP;
		if (!key_taken(b, &key))
			b->cursor_up = key;
	}
	if (b->cursor_down.byte == 0 && b->cursor_down.code == 0) {
		key.code = CLIENT_KEY_DOWN;
		if (!key_taken(b, &key))
			b->cursor_down = key;
	}
	if (b->cursor_left.byte == 0 && b->cursor_left.code == 0) {
		key.code = CLIENT_KEY_LEFT;
		if (!key_taken(b, &key))
			b->cursor_left = key;
	}
	if (b->cursor_right.byte == 0 && b->cursor_right.code == 0) {
		key.code = CLIENT_KEY_RIGHT;
		if (!key_taken(b, &key))
			b->cursor_right = key;
	}
}

/* An omitted scan name uses 'i', unless that byte is already a command. */
static void fill_scan_default(struct client_binds *b)
{
	struct client_key key;

	if (b->by_action[PROTO_ACTION_SCAN].byte != 0 ||
	    b->by_action[PROTO_ACTION_SCAN].code != 0)
		return;
	memset(&key, 0, sizeof key);
	key.byte = 'i';
	if (!key_taken(b, &key))
		b->by_action[PROTO_ACTION_SCAN] = key;
}

/* An omitted attack name uses 'f', unless that byte is already a command. */
static void fill_attack_default(struct client_binds *b)
{
	struct client_key key;

	if (b->by_action[PROTO_ACTION_ATTACK].byte != 0 ||
	    b->by_action[PROTO_ACTION_ATTACK].code != 0)
		return;
	memset(&key, 0, sizeof key);
	key.byte = 'f';
	if (!key_taken(b, &key))
		b->by_action[PROTO_ACTION_ATTACK] = key;
}

/* An omitted withdraw name uses 'l', unless that byte is already a command. */
static void fill_withdraw_default(struct client_binds *b)
{
	struct client_key key;

	if (b->by_action[PROTO_ACTION_WITHDRAW].byte != 0 ||
	    b->by_action[PROTO_ACTION_WITHDRAW].code != 0)
		return;
	memset(&key, 0, sizeof key);
	key.byte = 'l';
	if (!key_taken(b, &key))
		b->by_action[PROTO_ACTION_WITHDRAW] = key;
}

/* An omitted GM name uses ':', unless that byte is already a command. */
static void fill_gm_default(struct client_binds *b)
{
	struct client_key key;

	if (b->gm.byte != 0 || b->gm.code != 0)
		return;
	memset(&key, 0, sizeof key);
	key.byte = ':';
	if (!key_taken(b, &key))
		b->gm = key;
}

/* 0 loaded. -1 already reported. flag_path wins. Otherwise a
 * non-empty CLIENT_CONFIG. Otherwise ./client.conf. The chosen
 * path does not fall through to the next one.
 */
static int load_client_config(const char *flag_path)
{
	const char *path;
	const char *env;
	FILE *fp;
	struct client_binds next;
	int seen[CLIENT_BIND_COUNT];
	int quit_seen = 0;
	int say_seen = 0;
	char buf[512];

	if (flag_path != NULL)
		path = flag_path;
	else {
		env = getenv("CLIENT_CONFIG");
		if (env != NULL && env[0] != '\0')
			path = env;
		else
			path = "client.conf";
	}
	fp = fopen(path, "r");
	if (fp == NULL) {
		fprintf(stderr, "client: cannot read config %s\n", path);
		return -1;
	}
	memset(&next, 0, sizeof next);
	memset(seen, 0, sizeof seen);
	while (fgets(buf, sizeof buf, fp) != NULL) {
		size_t n = strlen(buf);

		if ((n + 1 == sizeof buf && buf[n - 1] != '\n') ||
		    parse_bind_line(buf, &next, seen, &quit_seen, &say_seen) != 0) {
			fclose(fp);
			fprintf(stderr, "client: bad config %s\n", path);
			return -1;
		}
	}
	if (ferror(fp)) {
		fclose(fp);
		fprintf(stderr, "client: cannot read config %s\n", path);
		return -1;
	}
	fclose(fp);
	if (binds_complete(&next, seen, quit_seen) != 0) {
		fprintf(stderr, "client: bad config %s\n", path);
		return -1;
	}
	fill_cursor_defaults(&next);
	fill_gm_default(&next);
	fill_scan_default(&next);
	fill_withdraw_default(&next);
	fill_attack_default(&next);
	client_binds = next;
	return 0;
}

int main(int argc, char **argv)
{
	const char *origin_text = NULL;
	const char *username = NULL;
	const char *game_name = NULL;
	const char *config_path = NULL;
	const char *cache_root = NULL;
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
		fprintf(stderr, "client: refusing to run as root\n");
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
		    strcmp(argv[i], "--game") == 0 ||
		    strcmp(argv[i], "--config") == 0 ||
		    strcmp(argv[i], "--map-cache") == 0) {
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
			if (strcmp(argv[i - 1], "--config") == 0) {
				config_path = arg;
				continue;
			}
			if (strcmp(argv[i - 1], "--map-cache") == 0) {
				cache_root = arg;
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
	if (cache_root == NULL) {
		const char *env = getenv("MAP_CACHE");

		if (env != NULL && env[0] != '\0')
			cache_root = env;
		else
			cache_root = ".";
	}
	if (load_client_config(config_path) != 0) {
		explicit_bzero(password, sizeof password);
		explicit_bzero(key, sizeof key);
		return 1;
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
		fprintf(stderr, "client: join failed\n");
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
		fprintf(stderr, "client: login failed\n");
		return 1;
	}
	printf("account %llu game %llu\n",
	       (unsigned long long)session.account_id,
	       (unsigned long long)session.game_id);
	fprintf(stderr, "account %llu\n",
		(unsigned long long)session.account_id);
	fflush(stdout);
	fflush(stderr);
	{
		struct belief_cache *belief = NULL;
		char team_name[PROTO_TEAM_NAME_MAX + 1u];
		int opened;

		team_name[0] = '\0';
		opened = read_opening(session.fd, &view, session.account_id, &belief,
				      team_name, cache_root,
				      shown_game[0] != '\0' ? shown_game : NULL);

		if (opened == -2) {
			client_session_close(&session);
			return 1;
		}
		if (opened != 0) {
			belief_cache_free(belief);
			fprintf(stderr, "client: view failed\n");
			client_session_close(&session);
			return 1;
		}
		if (play(&session.fd, session.account_id, session.kind, session.expires_unix,
			 &view, shown_user, session.display_name, shown_game, belief,
			 team_name) != 0) {
			fprintf(stderr, "client: view failed\n");
			client_session_close(&session);
			return 1;
		}
	}
	client_session_close(&session);
	return 0;
}
