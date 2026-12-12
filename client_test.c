/* Program test for the lab login. No master, no communication daemon,
 * and no Apache. A local peer speaks one HELLO and a view stream.
 * A play peer pushes a later generation, or a rejection. The website
 * peer is another local socket.
 */

#include "login/login.h"
#include "view/view.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

static int failures;
static char game_bin[PATH_MAX];

static void check(int cond, const char *what)
{
	if (!cond) {
		fprintf(stderr, "fail: %s\n", what);
		failures++;
	}
}

struct captured {
	int status;
	char out[2048];
	char err[1024];
	size_t out_n;
	size_t err_n;
};

struct child {
	pid_t pid;
	int out_fd;
	int err_fd;
};

static void set_game_bin(const char *argv0)
{
	const char *slash = strrchr(argv0, '/');
	int n;

	if (slash == NULL)
		n = snprintf(game_bin, sizeof game_bin, "client");
	else
		n = snprintf(game_bin, sizeof game_bin, "%.*s/client",
			     (int)(slash - argv0), argv0);
	if (n < 0 || (size_t)n >= sizeof game_bin) {
		fprintf(stderr, "fail: client path\n");
		exit(1);
	}
}

/* in_fd < 0 gives the child /dev/null on stdin, so a terminal running
 * the test cannot answer a prompt. A pty slave is passed for the
 * interactive cases.
 */
static int start_child_in(char *const av[], struct child *child, int in_fd, int out_fd)
{
	int outp[2];
	int errp[2];
	int devnull = -1;
	pid_t pid;

	if (pipe(outp) != 0 || pipe(errp) != 0)
		return -1;
	pid = fork();
	if (pid < 0)
		return -1;
	if (pid == 0) {
		if (in_fd < 0) {
			devnull = open("/dev/null", O_RDONLY | O_CLOEXEC);
			if (devnull < 0)
				_exit(127);
			in_fd = devnull;
		}
		if (out_fd < 0)
			out_fd = outp[1];
		if (dup2(in_fd, STDIN_FILENO) < 0 ||
		    dup2(out_fd, STDOUT_FILENO) < 0 ||
		    dup2(errp[1], STDERR_FILENO) < 0)
			_exit(127);
		if (in_fd != STDIN_FILENO)
			close(in_fd);
		close(outp[0]);
		close(outp[1]);
		close(errp[0]);
		close(errp[1]);
		execv(game_bin, av);
		_exit(127);
	}
	close(outp[1]);
	close(errp[1]);
	child->pid = pid;
	child->out_fd = outp[0];
	child->err_fd = errp[0];
	return 0;
}

static int start_child(char *const av[], struct child *child)
{
	return start_child_in(av, child, -1, -1);
}

static void read_pipe(int fd, char *dst, size_t dst_sz, size_t *n)
{
	while (*n + 1 < dst_sz) {
		ssize_t got = read(fd, dst + *n, dst_sz - 1 - *n);

		if (got < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (got == 0)
			break;
		*n += (size_t)got;
	}
	dst[*n] = '\0';
}

static int finish_child(struct child *child, struct captured *cap, int timeout_ms)
{
	int waited = 0;
	int status = 0;

	for (;;) {
		pid_t got = waitpid(child->pid, &status, WNOHANG);

		if (got == child->pid)
			break;
		if (got < 0)
			return -1;
		if (waited >= timeout_ms) {
			kill(child->pid, SIGKILL);
			waitpid(child->pid, &status, 0);
			cap->status = -1;
			read_pipe(child->out_fd, cap->out, sizeof cap->out, &cap->out_n);
			read_pipe(child->err_fd, cap->err, sizeof cap->err, &cap->err_n);
			close(child->out_fd);
			close(child->err_fd);
			return -1;
		}
		poll(NULL, 0, 20);
		waited += 20;
	}
	read_pipe(child->out_fd, cap->out, sizeof cap->out, &cap->out_n);
	read_pipe(child->err_fd, cap->err, sizeof cap->err, &cap->err_n);
	close(child->out_fd);
	close(child->err_fd);
	if (!WIFEXITED(status)) {
		cap->status = -1;
		return 0;
	}
	cap->status = WEXITSTATUS(status);
	return 0;
}

static void run_args(char *const av[], struct captured *cap)
{
	struct child child;

	memset(cap, 0, sizeof *cap);
	if (start_child(av, &child) != 0) {
		check(0, "fork");
		cap->status = -1;
		return;
	}
	if (finish_child(&child, cap, 2000) != 0)
		check(0, "child timed out");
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
	setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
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

static int wait_fd(int fd, short events, int timeout_ms)
{
	struct pollfd pfd;

	pfd.fd = fd;
	pfd.events = events;
	for (;;) {
		int rc = poll(&pfd, 1, timeout_ms);

		if (rc < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		return rc;
	}
}

static int read_some(int fd, uint8_t *buf, size_t want, size_t *got_out)
{
	size_t got = 0;

	while (got < want) {
		ssize_t n;

		if (wait_fd(fd, POLLIN, 2000) <= 0)
			return -1;
		n = recv(fd, buf + got, want - got, 0);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (n == 0)
			return -1;
		got += (size_t)n;
	}
	*got_out = got;
	return 0;
}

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

static void fill_key(uint8_t key[PROTO_TOKEN_BYTES], uint8_t seed)
{
	size_t i;

	for (i = 0; i < PROTO_TOKEN_BYTES; i++)
		key[i] = (uint8_t)(seed + i);
}

static void put_hex(const uint8_t key[PROTO_TOKEN_BYTES], char text[64], int upper)
{
	static const char lower[] = "0123456789abcdef";
	static const char upper_d[] = "0123456789ABCDEF";
	const char *digits = upper ? upper_d : lower;
	size_t i;

	for (i = 0; i < PROTO_TOKEN_BYTES; i++) {
		text[i * 2] = digits[key[i] >> 4];
		text[i * 2 + 1] = digits[key[i] & 0x0f];
	}
}

static void check_login_frame(const uint8_t *msg, size_t n, const uint8_t *key)
{
	struct proto_frame frame;
	struct proto_login_key body;

	check(n == sizeof frame + sizeof body, "login length");
	if (n < sizeof frame + sizeof body)
		return;
	memcpy(&frame, msg, sizeof frame);
	memcpy(&body, msg + sizeof frame, sizeof body);
	check(msg[0] == 'L' && msg[1] == 'G' && msg[2] == 'N' && msg[3] == '1',
	      "LGN1 bytes");
	check(frame.magic == PROTO_LOGIN_MAGIC, "login magic");
	check(frame.version == PROTO_LAYOUT_VERSION, "login version");
	check(frame.type == PROTO_LOGIN_KEY, "login type");
	check(frame.nbytes == 32, "login nbytes");
	check(frame.reserved == 0, "login reserved");
	check(memcmp(body.key, key, PROTO_TOKEN_BYTES) == 0, "login key bytes");
}

static void write_hello_kind(int fd, uint64_t account, uint64_t game, int dirty,
			     uint16_t kind)
{
	struct proto_frame frame;
	struct proto_view_hello hello;
	uint8_t msg[sizeof frame + sizeof hello];

	memset(&frame, 0, sizeof frame);
	memset(&hello, 0, sizeof hello);
	frame.magic = PROTO_VIEW_MAGIC;
	frame.version = (uint16_t)PROTO_LAYOUT_VERSION;
	frame.type = PROTO_VIEW_HELLO;
	frame.nbytes = (uint32_t)sizeof hello;
	hello.token.account_id = account;
	hello.token.kind = kind;
	hello.token.expires_unix = 1700000000;
	hello.game_id = game;
	if (dirty)
		hello.token.bytes[0] = 1;
	memcpy(msg, &frame, sizeof frame);
	memcpy(msg + sizeof frame, &hello, sizeof hello);
	check(write_all(fd, msg, sizeof msg) == 0, "write hello");
}

static void write_hello(int fd, uint64_t account, uint64_t game, int dirty)
{
	write_hello_kind(fd, account, game, dirty, PROTO_ACCOUNT_PLAYER);
}

static void write_hello_named(int fd, uint64_t account, uint64_t game, const char *name)
{
	struct proto_frame frame;
	struct proto_view_hello hello;
	uint8_t msg[sizeof frame + sizeof hello];
	size_t n;

	memset(&frame, 0, sizeof frame);
	memset(&hello, 0, sizeof hello);
	frame.magic = PROTO_VIEW_MAGIC;
	frame.version = (uint16_t)PROTO_LAYOUT_VERSION;
	frame.type = PROTO_VIEW_HELLO;
	frame.nbytes = (uint32_t)sizeof hello;
	hello.token.account_id = account;
	hello.token.kind = PROTO_ACCOUNT_PLAYER;
	hello.token.expires_unix = 1700000000;
	hello.game_id = game;
	n = strlen(name);
	hello.name_len = (uint16_t)n;
	memcpy(hello.name, name, n);
	memcpy(msg, &frame, sizeof frame);
	memcpy(msg + sizeof frame, &hello, sizeof hello);
	check(write_all(fd, msg, sizeof msg) == 0, "write hello");
}

static void write_view_msg(int fd, uint16_t type, uint32_t magic,
			   const void *payload, size_t n)
{
	struct proto_frame frame;
	/* Scan text is the largest view body this peer writes. */
	uint8_t msg[sizeof frame + sizeof(struct proto_scan_text)];

	if (n > sizeof msg - sizeof frame) {
		check(0, "view payload fits");
		return;
	}
	memset(&frame, 0, sizeof frame);
	memset(msg, 0, sizeof msg);
	frame.magic = magic;
	frame.version = (uint16_t)PROTO_LAYOUT_VERSION;
	frame.type = type;
	frame.nbytes = (uint32_t)n;
	memcpy(msg, &frame, sizeof frame);
	if (n > 0)
		memcpy(msg + sizeof frame, payload, n);
	check(write_all(fd, msg, sizeof frame + n) == 0, "write view");
}

/* team_map is 1 for a login that keeps a map. name NULL sends
 * team_len 0. short_body keeps team_len and sends only the 8-byte
 * struct. team_map 0 with team_len 0 is not a frame.
 */
static void write_account(int fd, uint8_t team_map, const char *name, int short_body)
{
	struct proto_view_account body;
	uint8_t raw[sizeof body + PROTO_TEAM_NAME_MAX];
	size_t nlen = 0;
	uint32_t nbytes;

	memset(&body, 0, sizeof body);
	memset(raw, 0, sizeof raw);
	body.team_map = team_map;
	if (name != NULL) {
		nlen = strlen(name);
		if (nlen > PROTO_TEAM_NAME_MAX)
			nlen = PROTO_TEAM_NAME_MAX;
		body.team_len = (uint8_t)nlen;
		memcpy(raw + sizeof body, name, nlen);
	}
	memcpy(raw, &body, sizeof body);
	nbytes = (uint32_t)sizeof body;
	if (!short_body)
		nbytes += (uint32_t)nlen;
	write_view_msg(fd, (uint16_t)PROTO_VIEW_ACCOUNT, PROTO_VIEW_MAGIC, raw, nbytes);
}

static void write_scan_text(int fd, const char *text)
{
	struct proto_scan_text body;
	size_t n;

	memset(&body, 0, sizeof body);
	n = strlen(text);
	if (n > PROTO_SCAN_MAX)
		n = PROTO_SCAN_MAX;
	memcpy(body.bytes, text, n);
	body.nbytes = (uint32_t)n;
	body.seq = 1;
	write_view_msg(fd, (uint16_t)PROTO_VIEW_TEXT, PROTO_VIEW_MAGIC, &body, sizeof body);
}

/* One row of a plains pipe grid. Nine glyphs and a newline.
 * A plains cell is ','. Account 8 at (px, py) is 8. Scenery
 * at (sx, 0) is ?. The player covers the scenery. A negative
 * coordinate omits that object.
 */
static void plains_row(char *row, int y, int px, int py, int sx)
{
	int x;

	for (x = 0; x < 9; x++) {
		char glyph = ',';

		if (sx == x && y == 0)
			glyph = '?';
		if (px == x && py == y)
			glyph = '8';
		row[x] = glyph;
	}
	row[9] = '\n';
	row[10] = '\0';
}

/* In-window plains steps from the body. A missing body is the
 * window center. A step that leaves 0..8 is omitted. 0 wrote
 * the column, or none when nothing is walkable.
 */
static int plains_column(char *dst, size_t cap, int px, int py)
{
	static const struct {
		const char *compass;
		int dx;
		int dy;
	} dirs[4] = {
		{ "N", 0, 1 },
		{ "E", 1, 0 },
		{ "S", 0, -1 },
		{ "W", -1, 0 },
	};
	int bx = px >= 0 ? px : 4;
	int by = py >= 0 ? py : 4;
	size_t n = 0;
	int i;

	if (cap == 0)
		return -1;
	dst[0] = '\0';
	for (i = 0; i < 4; i++) {
		int x = bx + dirs[i].dx;
		int y = by + dirs[i].dy;
		int k;

		if (x < 0 || y < 0 || x > 8 || y > 8)
			continue;
		k = snprintf(dst + n, cap - n, "%s -> (%d,%d)\n", dirs[i].compass, x, y);
		if (k < 0 || n + (size_t)k >= cap)
			return -1;
		n += (size_t)k;
	}
	if (n == 0) {
		if (cap < 6)
			return -1;
		memcpy(dst, "none\n", 6);
	}
	return 0;
}

/* 1 when afford is none or only published compass lines. The screen
 * lists every in-window plains step, published or not.
 */
static int compass_column(const char *afford)
{
	const char *p;

	if (afford == NULL || strcmp(afford, "none\n") == 0)
		return 1;
	p = afford;
	while (*p != '\0') {
		const char *nl;

		if ((*p != 'N' && *p != 'E' && *p != 'S' && *p != 'W') ||
		    strncmp(p + 1, " -> (", 5) != 0)
			return 0;
		nl = strchr(p, '\n');
		if (nl == NULL)
			return 0;
		p = nl + 1;
	}
	return 1;
}

/* One ruleset6 pipe screen. afford is the published column and
 * includes its trailing newline. A compass-only column is replaced
 * by the plains steps. The leaf line follows the tick. status NULL
 * omits that line. 0 appended the screen.
 */
static int append_screen(char *dst, size_t cap, size_t *used,
			 unsigned tick, int px, int py, int sx,
			 const char *status, const char *afford)
{
	char row[16];
	char moves[96];
	const char *shown = afford;
	size_t n = *used;
	int y;
	int k;
	int bx = px >= 0 ? px : 4;
	int by = py >= 0 ? py : 4;

	if (n >= cap)
		return -1;
	k = snprintf(dst + n, cap - n, "tick %u\n", tick);
	if (k < 0 || n + (size_t)k >= cap)
		return -1;
	n += (size_t)k;
	k = snprintf(dst + n, cap - n, "leaf 0 (%d,%d)\n", bx, by);
	if (k < 0 || n + (size_t)k >= cap)
		return -1;
	n += (size_t)k;
	if (compass_column(afford)) {
		if (plains_column(moves, sizeof moves, px, py) != 0)
			return -1;
		shown = moves;
	}
	if (status != NULL && status[0] != '\0') {
		k = snprintf(dst + n, cap - n, "%s\n", status);
		if (k < 0 || n + (size_t)k >= cap)
			return -1;
		n += (size_t)k;
	}
	for (y = 8; y >= 0; y--) {
		plains_row(row, y, px, py, sx);
		if (n + 10 >= cap)
			return -1;
		memcpy(dst + n, row, 10);
		n += 10;
	}
	k = snprintf(dst + n, cap - n,
		     "affordances\n"
		     "%s"
		     "results\n"
		     "cargo:\n"
		     "empty\n",
		     shown);
	if (k < 0 || n + (size_t)k >= cap)
		return -1;
	*used = n + (size_t)k;
	dst[*used] = '\0';
	return 0;
}

/* Same screen as append_screen, with the afford column printed as
 * given. A paused snapshot's "none" stays none.
 */
static int append_fixed_screen(char *dst, size_t cap, size_t *used,
			       unsigned tick, int px, int py, int sx,
			       const char *afford)
{
	char row[16];
	size_t n = *used;
	int y;
	int k;
	int bx = px >= 0 ? px : 4;
	int by = py >= 0 ? py : 4;

	if (n >= cap || afford == NULL)
		return -1;
	k = snprintf(dst + n, cap - n, "tick %u\n", tick);
	if (k < 0 || n + (size_t)k >= cap)
		return -1;
	n += (size_t)k;
	k = snprintf(dst + n, cap - n, "leaf 0 (%d,%d)\n", bx, by);
	if (k < 0 || n + (size_t)k >= cap)
		return -1;
	n += (size_t)k;
	for (y = 8; y >= 0; y--) {
		plains_row(row, y, px, py, sx);
		if (n + 10 >= cap)
			return -1;
		memcpy(dst + n, row, 10);
		n += 10;
	}
	k = snprintf(dst + n, cap - n,
		     "affordances\n"
		     "%s"
		     "results\n"
		     "cargo:\n"
		     "empty\n",
		     afford);
	if (k < 0 || n + (size_t)k >= cap)
		return -1;
	*used = n + (size_t)k;
	dst[*used] = '\0';
	return 0;
}

static void write_plains(int fd, uint64_t generation, uint64_t sim_tick,
			 int player_x, int player_y, int scenery_x,
			 const uint16_t *ids, uint32_t nids);

static void check_account_out(const struct captured *cap, int quit, const char *what)
{
	char expect[512];
	size_t n = 0;
	int k;

	k = snprintf(expect, sizeof expect, "account 8 game 16\n");
	check(k > 0, "account expect");
	if (k <= 0)
		return;
	n = (size_t)k;
	if (append_screen(expect, sizeof expect, &n, 1, -1, -1, -1, NULL,
			  "none\n") != 0) {
		check(0, "account screen");
		return;
	}
	if (quit) {
		k = snprintf(expect + n, sizeof expect - n, "end program\n");
		check(k > 0 && n + (size_t)k < sizeof expect, "account quit");
		if (k <= 0 || n + (size_t)k >= sizeof expect)
			return;
	}
	check(strcmp(cap->out, expect) == 0, what);
}

static void write_name_record(int fd, uint64_t object_id, const char *text)
{
	struct proto_view_name name;
	unsigned char pad[4];
	size_t len;
	size_t pad_n;

	memset(&name, 0, sizeof name);
	memset(pad, 0, sizeof pad);
	len = strlen(text);
	name.object_id = object_id;
	name.len = (uint16_t)len;
	check(write_all(fd, &name, sizeof name) == 0, "write name");
	if (len != 0)
		check(write_all(fd, text, len) == 0, "write name bytes");
	pad_n = (4u - (len % 4u)) % 4u;
	if (pad_n != 0)
		check(write_all(fd, pad, pad_n) == 0, "write name pad");
}

static void write_name_table(int fd, const uint64_t *ids, const char *const *texts,
			     uint32_t count)
{
	struct proto_view_names hdr;
	uint32_t i;

	memset(&hdr, 0, sizeof hdr);
	hdr.count = count;
	check(write_all(fd, &hdr, sizeof hdr) == 0, "write name table");
	for (i = 0; i < count; i++)
		write_name_record(fd, ids[i], texts[i]);
}

/* One published target with a zero id. The client prints the word. */
static int bare_action(uint16_t id)
{
	return id == (uint16_t)PROTO_ACTION_PAUSE ||
	       id == (uint16_t)PROTO_ACTION_UNPAUSE ||
	       id == (uint16_t)PROTO_ACTION_KICK ||
	       id == (uint16_t)PROTO_ACTION_DESTROY ||
	       id == (uint16_t)PROTO_ACTION_DEATH ||
	       id == (uint16_t)PROTO_ACTION_SCAN ||
	       id == (uint16_t)PROTO_ACTION_TRACE_MODE ||
	       id == (uint16_t)PROTO_ACTION_TRACE_TARGET;
}

static int afford_delta(uint16_t id, int32_t *dx, int32_t *dy)
{
	if (id == (uint16_t)PROTO_ACTION_W) {
		*dx = 0;
		*dy = 1;
		return 1;
	}
	if (id == (uint16_t)PROTO_ACTION_D) {
		*dx = 1;
		*dy = 0;
		return 1;
	}
	if (id == (uint16_t)PROTO_ACTION_S) {
		*dx = 0;
		*dy = -1;
		return 1;
	}
	if (id == (uint16_t)PROTO_ACTION_A) {
		*dx = -1;
		*dy = 0;
		return 1;
	}
	return 0;
}

/* One carried item in a ruleset6 cargo section. The deposit
 * affordance names these ids. The hall cell is only the display
 * coordinate.
 */
struct test_item {
	uint64_t object_id;
	uint32_t kind;
	int32_t quantity;
	const char *name;
};

/* 1 found a hall (designation 20) that is not a player. x and y
 * may be NULL when only the presence matters.
 */
static int find_hall(const struct proto_map_object *objects, uint32_t nobj,
		     int32_t *x, int32_t *y)
{
	uint32_t i;

	if (objects == NULL)
		return 0;
	for (i = 0; i < nobj; i++) {
		if (objects[i].object_id >= PROTO_PLAYER_OBJECT_BASE)
			continue;
		if (objects[i].designation_id != 20u)
			continue;
		if (x != NULL)
			*x = objects[i].x;
		if (y != NULL)
			*y = objects[i].y;
		return 1;
	}
	return 0;
}

/* Deposit is one action when the pack has an item and a hall is
 * on the map. Otherwise the action is omitted.
 */
static int deposit_offered(const struct proto_map_object *objects, uint32_t nobj,
			   const struct test_item *cargo, uint32_t ncargo)
{
	if (cargo == NULL || ncargo == 0)
		return 0;
	return find_hall(objects, nobj, NULL, NULL);
}

/* Account 8, cap 8. Count 0 is the header and no items. Name bytes
 * follow each item, then pad to 4.
 */
static void write_cargo(int fd, const struct test_item *items, uint32_t count)
{
	struct proto_view_cargo hdr;
	uint32_t i;

	memset(&hdr, 0, sizeof hdr);
	hdr.account_id = 8;
	hdr.count = count;
	hdr.cap = PROTO_MAP6_CARGO_CAP;
	check(write_all(fd, &hdr, sizeof hdr) == 0, "write cargo");
	if (items == NULL || count == 0)
		return;
	for (i = 0; i < count; i++) {
		struct proto_view_cargo_item item;
		unsigned char pad[4];
		size_t len;
		size_t pad_n;

		memset(&item, 0, sizeof item);
		memset(pad, 0, sizeof pad);
		len = items[i].name == NULL ? 0 : strlen(items[i].name);
		item.object_id = items[i].object_id;
		item.designation_id = items[i].kind;
		item.quantity = items[i].quantity;
		item.name_len = (uint16_t)len;
		check(write_all(fd, &item, sizeof item) == 0, "write cargo item");
		if (len != 0)
			check(write_all(fd, items[i].name, len) == 0, "write cargo name");
		pad_n = (4u - (len % 4u)) % 4u;
		if (pad_n != 0)
			check(write_all(fd, pad, pad_n) == 0, "write cargo pad");
	}
}

/* After the observer pack. count 0 is the header and no packs. */
static void write_containers(int fd)
{
	struct proto_view_containers hdr;

	memset(&hdr, 0, sizeof hdr);
	check(write_all(fd, &hdr, sizeof hdr) == 0, "write containers");
}

/* Create and terrain publish typed ids, not map objects.
 * 1 when this action is one of those. *n is the target count.
 */
static int choice_ids(uint16_t id, uint64_t *out, uint32_t cap, uint32_t *n)
{
	uint32_t i;

	*n = 0;
	if (id == (uint16_t)PROTO_ACTION_CREATE) {
		if (cap < 2)
			return 0;
		out[0] = 51;
		out[1] = 20;
		*n = 2;
		return 1;
	}
	if (id == (uint16_t)PROTO_ACTION_MODIFY_TERRAIN) {
		if (cap < 5)
			return 0;
		for (i = PROTO_TERRAIN_WATER; i <= PROTO_TERRAIN_MOUNTAIN; i++)
			out[(*n)++] = i;
		return 1;
	}
	return 0;
}

/* One published target, or 0 when this id has none. Movement is
 * the player's cell plus the delta and entity 0. Harvest is every
 * deer, written by deer_targets. Deposit is a cargo list.
 */
static int afford_target_for(uint16_t id, const struct proto_map_object *player,
			     const struct proto_map_object *objects, uint32_t nobj,
			     struct proto_afford_target *target)
{
	int32_t dx;
	int32_t dy;

	(void)objects;
	(void)nobj;
	memset(target, 0, sizeof *target);
	if (!afford_delta(id, &dx, &dy))
		return 0;
	target->x = player->x + dx;
	target->y = player->y + dy;
	return 1;
}

/* Every designation-51 object that is not a player, up to cap. */
static uint32_t deer_targets(const struct proto_map_object *objects, uint32_t nobj,
			     struct proto_afford_target *out, uint32_t cap)
{
	uint32_t i;
	uint32_t n = 0;

	if (objects == NULL)
		return 0;
	for (i = 0; i < nobj && n < cap; i++) {
		if (objects[i].object_id >= PROTO_PLAYER_OBJECT_BASE)
			continue;
		if (objects[i].designation_id != 51u)
			continue;
		if (out != NULL) {
			memset(&out[n], 0, sizeof out[n]);
			out[n].entity_id = objects[i].object_id;
			out[n].x = objects[i].x;
			out[n].y = objects[i].y;
		}
		n++;
	}
	return n;
}

static int chebyshev1(int32_t ax, int32_t ay, int32_t bx, int32_t by)
{
	int32_t dx = ax > bx ? ax - bx : bx - ax;
	int32_t dy = ay > by ? ay - by : by - ay;

	return dx <= 1 && dy <= 1;
}

static int wire_living(const struct proto_map_object *obj)
{
	uint32_t kind;

	if (obj->agent_mark == 0)
		return 0;
	kind = obj->designation_id;
	return kind >= 30u && (kind & 1u) == 0u;
}

/* Every other living body within Chebyshev 1, up to cap. */
static uint32_t living_targets(const struct proto_map_object *player,
			       const struct proto_map_object *objects, uint32_t nobj,
			       struct proto_afford_target *out, uint32_t cap)
{
	uint32_t i;
	uint32_t n = 0;

	if (player == NULL || objects == NULL)
		return 0;
	for (i = 0; i < nobj && n < cap; i++) {
		if (objects[i].object_id == player->object_id)
			continue;
		if ((objects[i].flags & (uint32_t)PROTO_OBJECT_CARRIED) != 0)
			continue;
		if (!chebyshev1(player->x, player->y, objects[i].x, objects[i].y))
			continue;
		if (!wire_living(&objects[i]))
			continue;
		if (out != NULL) {
			memset(&out[n], 0, sizeof out[n]);
			out[n].entity_id = objects[i].object_id;
			out[n].x = objects[i].x;
			out[n].y = objects[i].y;
		}
		n++;
	}
	return n;
}

static uint32_t afford_action_count(const struct proto_map_object *player,
				    const struct proto_map_object *objects,
				    uint32_t nobj, const uint16_t *ids, uint32_t nids,
				    const struct test_item *cargo, uint32_t ncargo)
{
	uint32_t n = 0;
	uint32_t k;

	for (k = 0; k < nids; k++) {
		struct proto_afford_target target;
		uint64_t choices[8];
		uint32_t cn;

		if (choice_ids(ids[k], choices, 8, &cn)) {
			n++;
			continue;
		}
		if (ids[k] == (uint16_t)PROTO_ACTION_DEPOSIT) {
			if (deposit_offered(objects, nobj, cargo, ncargo))
				n++;
			continue;
		}
		if (ids[k] == (uint16_t)PROTO_ACTION_HARVEST) {
			if (deer_targets(objects, nobj, NULL, 8) > 0)
				n++;
			continue;
		}
		if (ids[k] == (uint16_t)PROTO_ACTION_ATTACK) {
			if (living_targets(player, objects, nobj, NULL, 8) > 0)
				n++;
			continue;
		}
		if (ids[k] == (uint16_t)PROTO_ACTION_WITHDRAW) {
			if (cargo != NULL && ncargo > 0)
				n++;
			continue;
		}
		if (bare_action(ids[k]) ||
		    (ids[k] == (uint16_t)PROTO_ACTION_DROP &&
		     cargo != NULL && ncargo > 0)) {
			n++;
			continue;
		}
		if (afford_target_for(ids[k], player, objects, nobj, &target))
			n++;
	}
	return n;
}

/* Affordance sets follow the name table. actor_id is the account.
 * Each id in the action list that has a target is one record.
 * Deposit is one record whose targets are the cargo item ids at
 * the hall cell. An actor with no such id is omitted.
 */
static void write_affords(int fd, const struct proto_map_object *objects,
			  uint32_t nobj, const uint16_t *ids, uint32_t nids,
			  const struct test_item *cargo, uint32_t ncargo)
{
	struct proto_view_affords hdr;
	uint32_t players = 0;
	uint32_t i;

	for (i = 0; i < nobj; i++) {
		if (objects[i].object_id < PROTO_PLAYER_OBJECT_BASE)
			continue;
		if (afford_action_count(&objects[i], objects, nobj, ids, nids,
					cargo, ncargo) > 0)
			players++;
	}
	memset(&hdr, 0, sizeof hdr);
	hdr.actor_count = players;
	check(write_all(fd, &hdr, sizeof hdr) == 0, "write affords");
	for (i = 0; i < nobj; i++) {
		struct proto_view_afford_actor actor;
		uint32_t nacts;
		uint32_t k;

		if (objects[i].object_id < PROTO_PLAYER_OBJECT_BASE)
			continue;
		nacts = afford_action_count(&objects[i], objects, nobj, ids, nids,
					    cargo, ncargo);
		if (nacts == 0)
			continue;
		memset(&actor, 0, sizeof actor);
		actor.actor_id = objects[i].object_id - PROTO_PLAYER_OBJECT_BASE;
		actor.action_count = (uint16_t)nacts;
		check(write_all(fd, &actor, sizeof actor) == 0, "write afford actor");
		for (k = 0; k < nids; k++) {
			struct proto_view_afford_action act;
			struct proto_afford_target target;
			uint64_t choices[8];
			uint32_t cn;
			uint32_t t;

			if (choice_ids(ids[k], choices, 8, &cn)) {
				memset(&act, 0, sizeof act);
				act.action_id = ids[k];
				act.target_count = (uint16_t)cn;
				check(write_all(fd, &act, sizeof act) == 0,
				      "write afford action");
				for (t = 0; t < cn; t++) {
					memset(&target, 0, sizeof target);
					target.entity_id = choices[t];
					check(write_all(fd, &target, sizeof target) == 0,
					      "write afford target");
				}
				continue;
			}
			if (ids[k] == (uint16_t)PROTO_ACTION_HARVEST) {
				struct proto_afford_target deer[8];
				uint32_t tn;

				tn = deer_targets(objects, nobj, deer, 8);
				if (tn == 0)
					continue;
				memset(&act, 0, sizeof act);
				act.action_id = ids[k];
				act.target_count = (uint16_t)tn;
				check(write_all(fd, &act, sizeof act) == 0,
				      "write afford action");
				for (t = 0; t < tn; t++)
					check(write_all(fd, &deer[t], sizeof deer[t]) == 0,
					      "write afford target");
				continue;
			}
			if (ids[k] == (uint16_t)PROTO_ACTION_ATTACK) {
				struct proto_afford_target bodies[8];
				uint32_t tn;

				tn = living_targets(&objects[i], objects, nobj, bodies, 8);
				if (tn == 0)
					continue;
				memset(&act, 0, sizeof act);
				act.action_id = ids[k];
				act.target_count = (uint16_t)tn;
				check(write_all(fd, &act, sizeof act) == 0,
				      "write afford action");
				for (t = 0; t < tn; t++)
					check(write_all(fd, &bodies[t], sizeof bodies[t]) == 0,
					      "write afford target");
				continue;
			}
			if (bare_action(ids[k]) ||
			    (ids[k] == (uint16_t)PROTO_ACTION_DROP &&
			     cargo != NULL && ncargo > 0)) {
				memset(&act, 0, sizeof act);
				memset(&target, 0, sizeof target);
				act.action_id = ids[k];
				act.target_count = 1;
				if (ids[k] == (uint16_t)PROTO_ACTION_DROP)
					target.entity_id = cargo[0].object_id;
				check(write_all(fd, &act, sizeof act) == 0,
				      "write afford action");
				check(write_all(fd, &target, sizeof target) == 0,
				      "write afford target");
				continue;
			}
			if (ids[k] == (uint16_t)PROTO_ACTION_DEPOSIT) {
				int32_t hx = 0;
				int32_t hy = 0;

				if (!deposit_offered(objects, nobj, cargo, ncargo))
					continue;
				find_hall(objects, nobj, &hx, &hy);
				memset(&act, 0, sizeof act);
				act.action_id = ids[k];
				act.target_count = (uint16_t)ncargo;
				check(write_all(fd, &act, sizeof act) == 0,
				      "write afford action");
				for (t = 0; t < ncargo; t++) {
					memset(&target, 0, sizeof target);
					target.entity_id = cargo[t].object_id;
					target.x = hx;
					target.y = hy;
					check(write_all(fd, &target, sizeof target) == 0,
					      "write afford target");
				}
				continue;
			}
			if (ids[k] == (uint16_t)PROTO_ACTION_WITHDRAW) {
				if (cargo == NULL || ncargo == 0)
					continue;
				memset(&act, 0, sizeof act);
				memset(&target, 0, sizeof target);
				act.action_id = ids[k];
				act.target_count = 1;
				target.entity_id = cargo[0].object_id;
				target.x = 2;
				target.y = 3;
				check(write_all(fd, &act, sizeof act) == 0,
				      "write afford action");
				check(write_all(fd, &target, sizeof target) == 0,
				      "write afford target");
				continue;
			}
			if (!afford_target_for(ids[k], &objects[i], objects, nobj, &target))
				continue;
			memset(&act, 0, sizeof act);
			act.action_id = ids[k];
			act.target_count = 1;
			check(write_all(fd, &act, sizeof act) == 0, "write afford action");
			check(write_all(fd, &target, sizeof target) == 0,
			      "write afford target");
		}
	}
}

/* One ruleset6 observation: the window, 81 MAP6 cells, objects,
 * the name table, the affordance sets, the cargo section, then
 * actions. The snapshot frame nbytes stays the header. terrain[y][x]
 * is the cell's terrain id. y is the outer index. A cell's world
 * coordinate is origin plus that local pair. cargo NULL and
 * count 0 is the empty pack header. snap_flags is the snapshot
 * flags word.
 */
static void write_ruleset6_at(int fd, uint64_t generation, uint64_t sim_tick,
			      const uint32_t terrain[9][9],
			      const struct proto_map_object *objects, uint32_t nobj,
			      const uint16_t *ids, uint32_t nids,
			      const uint64_t *name_ids, const char *const *names,
			      uint32_t nnames, const struct test_item *cargo,
			      uint32_t ncargo, uint32_t snap_flags,
			      int32_t origin_x, int32_t origin_y, uint64_t world_gen)
{
	struct proto_view_snapshot snap;
	struct proto_view6_window win;
	struct proto_view_actions acts;
	struct proto_map6_cell cells[81];
	uint16_t pad = 0;
	size_t id_bytes;
	size_t pad_n;
	int x;
	int y;
	uint32_t i;

	memset(&snap, 0, sizeof snap);
	memset(&win, 0, sizeof win);
	memset(&acts, 0, sizeof acts);
	memset(cells, 0, sizeof cells);
	snap.flags = snap_flags;
	snap.generation = generation;
	snap.ruleset_id = 6;
	snap.sim_tick = sim_tick;
	snap.cell_count = 81;
	snap.object_count = nobj;
	win.origin_x = origin_x;
	win.origin_y = origin_y;
	win.world_gen = world_gen;
	i = 0;
	for (y = 0; y < 9; y++) {
		for (x = 0; x < 9; x++) {
			cells[i].x = origin_x + x;
			cells[i].y = origin_y + y;
			cells[i].terrain_id = terrain[y][x];
			i++;
		}
	}
	acts.count = nids;
	write_view_msg(fd, PROTO_VIEW_SNAPSHOT, PROTO_VIEW_MAGIC, &snap, sizeof snap);
	check(write_all(fd, &win, sizeof win) == 0, "write ruleset6 window");
	check(write_all(fd, cells, sizeof cells) == 0, "write ruleset6 cells");
	if (nobj != 0)
		check(write_all(fd, objects, (size_t)nobj * sizeof objects[0]) == 0,
		      "write ruleset6 objects");
	write_name_table(fd, name_ids, names, nnames);
	write_affords(fd, objects, nobj, ids, nids, cargo, ncargo);
	write_cargo(fd, cargo, ncargo);
	write_containers(fd);
	write_view_msg(fd, PROTO_VIEW_ACTIONS, PROTO_VIEW_MAGIC, &acts, sizeof acts);
	if (nids == 0)
		return;
	id_bytes = (size_t)nids * sizeof ids[0];
	check(write_all(fd, ids, id_bytes) == 0, "write ruleset6 action ids");
	pad_n = (4u - (id_bytes % 4u)) % 4u;
	if (pad_n != 0)
		check(write_all(fd, &pad, pad_n) == 0, "write ruleset6 action pad");
}

static void write_ruleset6(int fd, uint64_t generation, uint64_t sim_tick,
			   const uint32_t terrain[9][9],
			   const struct proto_map_object *objects, uint32_t nobj,
			   const uint16_t *ids, uint32_t nids,
			   const uint64_t *name_ids, const char *const *names,
			   uint32_t nnames, const struct test_item *cargo,
			   uint32_t ncargo, uint32_t snap_flags)
{
	write_ruleset6_at(fd, generation, sim_tick, terrain, objects, nobj, ids, nids,
			  name_ids, names, nnames, cargo, ncargo, snap_flags, 0, 0, 0);
}

static void write_result_frame_id(int fd, uint16_t action_id, uint16_t code,
				  uint32_t detail, uint64_t target)
{
	struct proto_view_result body;

	memset(&body, 0, sizeof body);
	body.actor_id = 8;
	body.action_id = action_id;
	body.result_code = code;
	body.detail = detail;
	body.target_id = target;
	write_view_msg(fd, PROTO_VIEW_RESULT, PROTO_VIEW_MAGIC, &body, sizeof body);
}

static void write_result_frame(int fd, uint16_t action_id, uint16_t code,
			       uint32_t detail)
{
	write_result_frame_id(fd, action_id, code, detail, 1);
}

/* Birth OK. detail is the caste. The designation is the last two
 * token bytes, after the same player: prefix the client sends.
 */
static void write_result_birth(int fd, uint32_t caste, uint16_t designation, uint64_t target)
{
	struct proto_view_result body;
	static const char prefix[] = "player:1";
	uint16_t n;

	memset(&body, 0, sizeof body);
	body.actor_id = 8;
	body.action_id = (uint16_t)PROTO_ACTION_SPAWNUNIT;
	body.result_code = (uint16_t)PROTO_RESULT_OK;
	body.detail = caste;
	body.target_id = target;
	n = (uint16_t)strlen(prefix);
	memcpy(body.resume_token, prefix, n);
	body.resume_token[n] = (uint8_t)(designation & 0xffu);
	body.resume_token[n + 1u] = (uint8_t)((designation >> 8) & 0xffu);
	body.token_len = (uint16_t)(n + 2u);
	write_view_msg(fd, PROTO_VIEW_RESULT, PROTO_VIEW_MAGIC, &body, sizeof body);
}

static void write_chat_frame(int fd, uint64_t account, uint8_t scope, uint64_t target,
			    const char *name, const char *text)
{
	struct proto_chat body;
	uint8_t raw[sizeof body + PROTO_CHAT_MAX];
	size_t n;
	size_t name_n = 0;

	memset(&body, 0, sizeof body);
	memset(raw, 0, sizeof raw);
	n = strlen(text);
	if (n > PROTO_CHAT_MAX)
		n = PROTO_CHAT_MAX;
	if (name != NULL)
		name_n = strlen(name);
	if (name_n > PROTO_USERNAME_MAX)
		name_n = PROTO_USERNAME_MAX;
	body.from_account = account;
	body.scope = scope;
	body.target = target;
	body.name_len = (uint8_t)name_n;
	if (name_n > 0)
		memcpy(body.name, name, name_n);
	body.text_len = (uint16_t)n;
	memcpy(raw, &body, sizeof body);
	memcpy(raw + sizeof body, text, n);
	write_view_msg(fd, (uint16_t)PROTO_VIEW_CHAT, PROTO_VIEW_MAGIC, raw,
		       (uint32_t)(sizeof body + n));
}

static void check_desire(const uint8_t *msg, size_t n, uint64_t from, uint64_t actor,
			 uint8_t compulsion, const char *token, const char *goal,
			 const char *sym)
{
	struct proto_frame frame;
	struct proto_desire_view view;
	const uint8_t *bytes = NULL;
	uint16_t len = 0;
	size_t token_n;
	size_t goal_n;
	size_t sym_n;

	token_n = strlen(token);
	goal_n = strlen(goal);
	sym_n = sym == NULL ? 0 : strlen(sym);
	check(n >= sizeof frame, "desire frame");
	if (n < sizeof frame)
		return;
	memcpy(&frame, msg, sizeof frame);
	check(frame.magic == PROTO_VIEW_MAGIC, "desire magic");
	check(frame.version == (uint16_t)PROTO_LAYOUT_VERSION, "desire version");
	check(frame.type == (uint16_t)PROTO_VIEW_DESIRE, "desire type");
	check(frame.reserved == 0, "desire reserved");
	check(n == sizeof frame + frame.nbytes, "desire length");
	check(proto_desire_open(msg + sizeof frame, frame.nbytes, &view) == 1, "desire open");
	check(view.from_account == from, "desire account");
	check(view.to_actor_id == actor, "desire actor");
	check(view.compulsion == compulsion, "desire compulsion");
	check(view.token_len == token_n && memcmp(view.token, token, token_n) == 0, "desire token");
	check(view.goal_len == goal_n && memcmp(view.goal, goal, goal_n) == 0, "desire goal");
	if (sym == NULL) {
		check(view.constraint_n == 0, "desire constraints");
		return;
	}
	check(view.constraint_n == 1, "desire constraints");
	check(proto_desire_symbol(&view, 0, &bytes, &len) == 1, "desire symbol");
	check(len == sym_n && bytes != NULL && memcmp(bytes, sym, sym_n) == 0, "desire symbol bytes");
}

static void write_inspect_frame(int fd, uint64_t actor, uint64_t account, uint8_t kind,
				const void *token, uint16_t token_len, const void *body,
				uint16_t body_len)
{
	uint8_t raw[64];
	uint32_t n = 0;

	if ((uint32_t)token_len + (uint32_t)body_len + 21u > sizeof raw) {
		check(0, "inspect fits");
		return;
	}
	memset(raw, 0, sizeof raw);
	memcpy(raw + n, &actor, 8);
	n += 8;
	memcpy(raw + n, &account, 8);
	n += 8;
	raw[n++] = kind;
	memcpy(raw + n, &token_len, 2);
	n += 2;
	if (token_len > 0 && token != NULL) {
		memcpy(raw + n, token, token_len);
		n += token_len;
	}
	memcpy(raw + n, &body_len, 2);
	n += 2;
	if (body_len > 0 && body != NULL) {
		memcpy(raw + n, body, body_len);
		n += body_len;
	}
	write_view_msg(fd, (uint16_t)PROTO_VIEW_INSPECT, PROTO_VIEW_MAGIC, raw, n);
}

static void fill_plains(uint32_t terrain[9][9])
{
	int x;
	int y;

	for (y = 0; y < 9; y++) {
		for (x = 0; x < 9; x++)
			terrain[y][x] = PROTO_TERRAIN_PLAINS;
	}
}

static void put_entity(struct proto_map_object *obj, uint64_t id, int32_t x,
		       int32_t y, uint32_t designation)
{
	memset(obj, 0, sizeof *obj);
	obj->object_id = id;
	obj->x = x;
	obj->y = y;
	obj->designation_id = designation;
}

/* Account 8 on plains. player_x < 0 omits the body. scenery_x < 0
 * omits object 1. The name table is empty. Movement ids in the
 * action list become affordance targets.
 */
static void write_plains(int fd, uint64_t generation, uint64_t sim_tick,
			 int player_x, int player_y, int scenery_x,
			 const uint16_t *ids, uint32_t nids)
{
	struct proto_map_object objs[2];
	uint32_t terrain[9][9];
	uint32_t nobj = 0;

	fill_plains(terrain);
	memset(objs, 0, sizeof objs);
	if (scenery_x >= 0)
		put_entity(&objs[nobj++], 1, scenery_x, 0, 99);
	if (player_x >= 0)
		put_entity(&objs[nobj++], PROTO_PLAYER_OBJECT_BASE + 8,
			   player_x, player_y, 30);
	write_ruleset6(fd, generation, sim_tick, terrain, objs, nobj, ids, nids,
		       NULL, NULL, 0, NULL, 0, 0);
}

/* The snapshot is centered on a hall and omits the player. The
 * caller has already sent the account frame. No leaf image is sent.
 */
static int write_carried_belief(int fd)
{
	struct proto_map_object hall;
	uint32_t terrain[9][9];
	const int32_t hall_x = 4;
	const int32_t hall_y = 24;

	fill_plains(terrain);
	put_entity(&hall, 20, hall_x, hall_y, 20);
	write_ruleset6_at(fd, 1, 1, terrain, &hall, 1, NULL, 0, NULL, NULL, 0, NULL, 0, 0,
			  hall_x - (int32_t)PROTO_VIEW6_CENTER,
			  hall_y - (int32_t)PROTO_VIEW6_CENTER, 1);
	return 0;
}

static int read_closed(int fd, uint8_t *dst, size_t cap, size_t *n)
{
	*n = 0;
	while (*n < cap) {
		ssize_t got = recv(fd, dst + *n, cap - *n, 0);

		if (got < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (got == 0)
			return 0;
		*n += (size_t)got;
	}
	return -1;
}

/* write_ruleset6 emits a snapshot frame and an actions frame.
 * A bundle entry keeps the bytes between them and the action
 * record, and drops both frame headers.
 */
static int snapshot_payload(uint8_t *buf, size_t n, size_t *out)
{
	size_t i;

	if (n < sizeof(struct proto_frame) + sizeof(struct proto_view_snapshot))
		return -1;
	for (i = sizeof(struct proto_frame); i + sizeof(struct proto_frame) <= n; i++) {
		struct proto_frame fr;

		memcpy(&fr, buf + i, sizeof fr);
		if (fr.magic != PROTO_VIEW_MAGIC ||
		    fr.version != (uint16_t)PROTO_LAYOUT_VERSION ||
		    fr.type != (uint16_t)PROTO_VIEW_ACTIONS || fr.reserved != 0 ||
		    fr.nbytes != sizeof(struct proto_view_actions))
			continue;
		memmove(buf + i, buf + i + sizeof fr, n - (i + sizeof fr));
		n -= sizeof fr;
		memmove(buf, buf + sizeof(struct proto_frame), n - sizeof(struct proto_frame));
		*out = n - sizeof(struct proto_frame);
		return 0;
	}
	return -1;
}

static void write_bundle_frame(int fd, uint32_t count, uint64_t actor, uint16_t kind,
			       uint64_t generation, const void *payload, uint32_t nbytes)
{
	struct proto_frame frame;
	struct proto_view_bundle bundle;
	struct proto_view_bundle_entry ent;
	uint8_t *msg;
	size_t n;

	memset(&frame, 0, sizeof frame);
	memset(&bundle, 0, sizeof bundle);
	memset(&ent, 0, sizeof ent);
	bundle.generation = generation;
	bundle.count = count;
	frame.magic = PROTO_VIEW_MAGIC;
	frame.version = (uint16_t)PROTO_LAYOUT_VERSION;
	frame.type = (uint16_t)PROTO_VIEW_BUNDLE;
	frame.reserved = 0;
	if (count == 1) {
		ent.actor_id = actor;
		ent.kind = kind;
		ent.nbytes = nbytes;
		frame.nbytes = (uint32_t)(sizeof bundle + sizeof ent + nbytes);
	} else {
		frame.nbytes = (uint32_t)sizeof bundle;
		nbytes = 0;
	}
	n = sizeof frame + frame.nbytes;
	msg = malloc(n);
	check(msg != NULL, "bundle buffer");
	if (msg == NULL)
		return;
	memcpy(msg, &frame, sizeof frame);
	memcpy(msg + sizeof frame, &bundle, sizeof bundle);
	if (count == 1) {
		memcpy(msg + sizeof frame + sizeof bundle, &ent, sizeof ent);
		if (nbytes != 0 && payload != NULL)
			memcpy(msg + sizeof frame + sizeof bundle + sizeof ent, payload, nbytes);
	}
	check(write_all(fd, msg, n) == 0, "write bundle");
	free(msg);
}

static void write_plains_bundle(int fd, uint64_t account, uint64_t generation, int player_x,
				int player_y, const uint16_t *ids, uint32_t nids)
{
	int sv[2];
	uint8_t raw[65536];
	size_t n = 0;
	size_t payload_n = 0;
	struct proto_view_snapshot snap;

	check(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0, "bundle pair");
	if (sv[0] < 0)
		return;
	write_plains(sv[0], generation, generation, player_x, player_y, -1, ids, nids);
	shutdown(sv[0], SHUT_WR);
	check(read_closed(sv[1], raw, sizeof raw, &n) == 0, "bundle capture");
	close(sv[0]);
	close(sv[1]);
	if (snapshot_payload(raw, n, &payload_n) != 0 || payload_n < sizeof snap) {
		check(0, "bundle payload");
		return;
	}
	memcpy(&snap, raw, sizeof snap);
	write_bundle_frame(fd, 1, account, (uint16_t)PROTO_VIEW_SNAPSHOT, snap.generation, raw,
			   (uint32_t)payload_n);
}

static void write_empty_delta_bundle(int fd, uint64_t account, uint64_t generation)
{
	struct proto_view_delta delta;
	struct proto_view6_window win;
	uint8_t payload[sizeof delta + sizeof win];

	memset(&delta, 0, sizeof delta);
	memset(&win, 0, sizeof win);
	memset(payload, 0, sizeof payload);
	delta.generation = generation;
	delta.ruleset_id = 6;
	delta.sim_tick = generation;
	memcpy(payload, &delta, sizeof delta);
	memcpy(payload + sizeof delta, &win, sizeof win);
	write_bundle_frame(fd, 1, account, (uint16_t)PROTO_VIEW_DELTA, generation, payload,
			   (uint32_t)sizeof payload);
}

static void write_bad_bundle(int fd, uint64_t generation)
{
	write_bundle_frame(fd, 2, 0, 0, generation, NULL, 0);
}

static void write_plains_cells(int fd, int spoil)
{
	struct proto_view_snapshot snap;
	struct proto_view6_window win;
	struct proto_map6_cell cells[81];
	int x;
	int y;
	uint32_t i;

	memset(&snap, 0, sizeof snap);
	memset(&win, 0, sizeof win);
	memset(cells, 0, sizeof cells);
	snap.generation = 1;
	snap.ruleset_id = 6;
	snap.sim_tick = 1;
	snap.cell_count = 81;
	i = 0;
	for (y = 0; y < 9; y++) {
		for (x = 0; x < 9; x++) {
			cells[i].x = x;
			cells[i].y = y;
			cells[i].terrain_id = PROTO_TERRAIN_PLAINS;
			i++;
		}
	}
	if (spoil)
		cells[0].x = 9;
	write_view_msg(fd, PROTO_VIEW_SNAPSHOT, PROTO_VIEW_MAGIC, &snap, sizeof snap);
	check(write_all(fd, &win, sizeof win) == 0, "write plains window");
	check(write_all(fd, cells, sizeof cells) == 0, "write plains cells");
}

static void write_empty_tail(int fd, uint32_t action_count)
{
	struct proto_view_actions acts;

	memset(&acts, 0, sizeof acts);
	acts.count = action_count;
	write_name_table(fd, NULL, NULL, 0);
	write_affords(fd, NULL, 0, NULL, 0, NULL, 0);
	write_cargo(fd, NULL, 0);
	write_containers(fd);
	write_view_msg(fd, PROTO_VIEW_ACTIONS, PROTO_VIEW_MAGIC, &acts, sizeof acts);
}

/* A cell at x 9. The observation is otherwise an empty plains grid. */
static void write_off_grid(int fd)
{
	write_plains_cells(fd, 1);
	write_empty_tail(fd, 0);
}

/* Action count above the maximum, after a readable ruleset6 prefix. */
static void write_too_many_actions(int fd)
{
	write_plains_cells(fd, 0);
	write_empty_tail(fd, PROTO_VIEW_MAX_ACTIONS + 1);
}

static void check_aimed(const uint8_t *msg, size_t n, uint64_t actor,
			uint16_t action_id, int32_t x, int32_t y, uint64_t target)
{
	struct proto_frame frame;
	struct proto_view_command cmd;

	check(n == sizeof frame + sizeof cmd, "command length");
	if (n < sizeof frame + sizeof cmd)
		return;
	memcpy(&frame, msg, sizeof frame);
	memcpy(&cmd, msg + sizeof frame, sizeof cmd);
	check(frame.magic == PROTO_VIEW_MAGIC, "command magic");
	check(frame.version == PROTO_LAYOUT_VERSION, "command version");
	check(frame.type == PROTO_VIEW_COMMAND, "command type");
	check(frame.nbytes == sizeof cmd, "command nbytes");
	check(frame.reserved == 0, "command reserved");
	check(cmd.action.seq == 0, "command seq");
	check(cmd.action.actor_id == actor, "command actor");
	check(cmd.action.action_id == action_id, "command action");
	check(cmd.action.token_len >= 8 && cmd.action.token_len <= PROTO_RESUME_TOKEN_MAX,
	      "command token len");
	check(memcmp(cmd.action.resume_token, "player:", 7) == 0, "command token prefix");
	check(cmd.action.token_len < PROTO_RESUME_TOKEN_MAX &&
		      cmd.action.resume_token[cmd.action.token_len] == 0,
	      "command token tail");
	check(cmd.action.reserved1 == 0, "command reserved1");
	check(cmd.action.x == x, "command x");
	check(cmd.action.y == y, "command y");
	check(cmd.action.target_id == target, "command target");
}

/* The designation is the last two resume-token bytes, little-endian. */
static void check_designation(const uint8_t *msg, size_t n, uint16_t kind)
{
	struct proto_frame frame;
	struct proto_view_command cmd;
	uint16_t len;
	uint16_t got;

	if (n < sizeof frame + sizeof cmd)
		return;
	memcpy(&cmd, msg + sizeof frame, sizeof cmd);
	len = cmd.action.token_len;
	check(len >= 2, "birth token has kind");
	if (len < 2)
		return;
	got = (uint16_t)(cmd.action.resume_token[len - 2u] |
			 ((unsigned)cmd.action.resume_token[len - 1u] << 8));
	check(got == kind, "birth designation");
}

static void check_command(const uint8_t *msg, size_t n, uint64_t actor,
			  uint16_t action_id, uint64_t target)
{
	check_aimed(msg, n, actor, action_id, 0, 0, target);
}

static void check_name_field(const char *field, uint8_t n, const char *expect, const char *what)
{
	char pad[PROTO_USERNAME_MAX];
	size_t elen = expect == NULL ? 0 : strlen(expect);

	memset(pad, 0, sizeof pad);
	if (elen > 0 && elen <= sizeof pad)
		memcpy(pad, expect, elen);
	check(n == elen && memcmp(field, pad, sizeof pad) == 0, what);
}

static void check_chat(const uint8_t *msg, size_t n, uint64_t from, uint8_t scope,
		      uint64_t target, const char *text, const char *name,
		      const char *target_name)
{
	struct proto_frame frame;
	struct proto_chat body;
	size_t len;
	uint8_t i;

	len = strlen(text);
	check(n == sizeof frame + sizeof body + len, "chat length");
	if (n < sizeof frame + sizeof body)
		return;
	memcpy(&frame, msg, sizeof frame);
	memcpy(&body, msg + sizeof frame, sizeof body);
	check(frame.magic == PROTO_VIEW_MAGIC, "chat magic");
	check(frame.version == PROTO_LAYOUT_VERSION, "chat version");
	check(frame.type == (uint16_t)PROTO_VIEW_CHAT, "chat type");
	check(frame.nbytes == sizeof body + len, "chat nbytes");
	check(frame.reserved == 0, "chat frame reserved");
	check(body.from_account == from, "chat account");
	check(body.scope == scope, "chat scope");
	check(body.target == target, "chat target");
	check(body.text_len == len, "chat text_len");
	check(body.reserved1 == 0 && body.reserved2 == 0, "chat reserved");
	for (i = 0; i < sizeof body.reserved0; i++)
		check(body.reserved0[i] == 0, "chat pad");
	check_name_field(body.name, body.name_len, name, "chat name");
	check_name_field(body.target_name, body.target_len, target_name, "chat target name");
	check(memcmp(msg + sizeof frame + sizeof body, text, len) == 0, "chat text");
}

static void write_reject(int fd, uint16_t reason, uint32_t action_id)
{
	struct proto_frame frame;
	struct proto_view_rejection rej;
	uint8_t msg[sizeof frame + sizeof rej];

	memset(&frame, 0, sizeof frame);
	memset(&rej, 0, sizeof rej);
	frame.magic = PROTO_VIEW_MAGIC;
	frame.version = (uint16_t)PROTO_LAYOUT_VERSION;
	frame.type = PROTO_VIEW_REJECT;
	frame.nbytes = (uint32_t)sizeof rej;
	frame.reserved = 0;
	rej.reason = reason;
	rej.token_len = 0;
	rej.action_id = action_id;
	memcpy(msg, &frame, sizeof frame);
	memcpy(msg + sizeof frame, &rej, sizeof rej);
	check(write_all(fd, msg, sizeof msg) == 0, "write reject");
}

static void remove_tree(const char *home, uint64_t account)
{
	char path[PATH_MAX];

	snprintf(path, sizeof path, "%s/accounts/%llu/session", home,
		 (unsigned long long)account);
	unlink(path);
	snprintf(path, sizeof path, "%s/accounts/%llu", home,
		 (unsigned long long)account);
	rmdir(path);
	snprintf(path, sizeof path, "%s/accounts", home);
	rmdir(path);
	rmdir(home);
}

static void check_session_file(const char *home, uint64_t account, const uint8_t *key)
{
	char path[PATH_MAX];
	uint8_t got[PROTO_TOKEN_BYTES];
	struct stat st;
	int fd;
	ssize_t n;

	snprintf(path, sizeof path, "%s/accounts/%llu/session", home,
		 (unsigned long long)account);
	check(lstat(path, &st) == 0 && S_ISREG(st.st_mode), "session file remains");
	check((st.st_mode & 0777) == 0600, "session mode 0600");
	fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	check(fd >= 0, "open stored session");
	if (fd < 0)
		return;
	n = read(fd, got, sizeof got);
	close(fd);
	check(n == (ssize_t)sizeof got && memcmp(got, key, sizeof got) == 0,
	      "stored key");
}

static void with_home(char *home)
{
	if (mkdtemp(home) == NULL) {
		check(0, "mkdtemp");
		home[0] = '\0';
	}
}

static void test_flags(void)
{
	struct captured cap;
	char *help[] = {game_bin, "--help", NULL};
	char *version[] = {game_bin, "--version", NULL};
	char *none[] = {game_bin, NULL};
	char *unknown[] = {game_bin, "--fog", NULL};
	char *missing[] = {game_bin, "--web", NULL};
	char *no_arg[] = {game_bin, "--password", NULL};
	char *cmd_missing[] = {game_bin, "--command", NULL};
	char *cmd_bad[] = {game_bin, "--web", "http://127.0.0.1", "--username", "alice",
			   "--password", "pw", "--game", "alpha", "--command", "nope",
			   NULL};
	char *old[] = {game_bin, "--host", "127.0.0.1", "--port", "9",
		       "--key-file", "k", NULL};
	char *operand[] = {game_bin, "--", "extra", NULL};

	run_args(help, &cap);
	check(cap.status == 0, "--help exits 0");
	check(strcmp(cap.out,
		     "usage: client\n"
		     "   or: game --web ORIGIN\n"
		     "   or: game --web ORIGIN --username NAME\n"
		     "   or: game --web ORIGIN --username NAME --password PASS\n"
		     "   or: game --web ORIGIN --username NAME --game NAME\n"
		     "   or: game --web ORIGIN --username NAME --password PASS "
		     "--game NAME\n"
		     "Key file: --config FILE, else CLIENT_CONFIG, else "
		     "./client.conf.\n"
		     "Map cache: --map-cache DIR, else MAP_CACHE, else "
		     "./<game>/map_cache/<store>/leaf/<n>.str.\n") == 0,
	      "--help usage");
	check(cap.err_n == 0, "--help stderr empty");

	run_args(version, &cap);
	check(cap.status == 0, "--version exits 0");
	check(strcmp(cap.out, "game\n") == 0, "--version line");

	run_args(none, &cap);
	check(cap.status == 2, "no flags exit 2");
	check(cap.out_n == 0, "no flags stdout empty");

	run_args(unknown, &cap);
	check(cap.status == 2, "unknown flag exits 2");

	run_args(missing, &cap);
	check(cap.status == 2, "missing web argument exits 2");

	run_args(no_arg, &cap);
	check(cap.status == 2, "missing argument exits 2");

	run_args(cmd_missing, &cap);
	check(cap.status == 2, "missing command id exits 2");
	check(cap.out_n == 0, "missing command id stdout empty");

	run_args(cmd_bad, &cap);
	check(cap.status == 2, "non-numeric command id exits 2");
	check(cap.out_n == 0, "non-numeric command id stdout empty");

	run_args(old, &cap);
	check(cap.status == 2, "old key-file flags exit 2");

	run_args(operand, &cap);
	check(cap.status == 2, "operand exits 2");
}

/* The chosen key file is required. --help does not open it.
 * A usage error exits 2 before the file is opened.
 */
static void test_config(void)
{
	struct captured cap;
	char path[] = "/tmp/client-conf-XXXXXX";
	char bad_err[160];
	char *help[] = {game_bin, "--help", NULL};
	char *none[] = {game_bin, NULL};
	char *no_arg[] = {game_bin, "--config", NULL};
	char *missing[] = {game_bin, "--web", "http://127.0.0.1:9",
			   "--username", "alice", "--password", "pw",
			   "--game", "alpha", "--config",
			   "/no/such/client.conf", NULL};
	char *env_missing[] = {game_bin, "--web", "http://127.0.0.1:9",
			       "--username", "alice", "--password", "pw",
			       "--game", "alpha", NULL};
	char *bad_av[12];
	const char *body =
		"PROTO_ACTION_W=w\n"
		"PROTO_ACTION_A=a\n"
		"PROTO_ACTION_S=s\n"
		"PROTO_ACTION_D=d\n"
		"PROTO_ACTION_HARVEST=h\n"
		"PROTO_ACTION_DEPOSIT=j\n";
	int fd;
	size_t n;
	ssize_t wrote;

	setenv("CLIENT_CONFIG", "/no/such/client.conf", 1);
	run_args(help, &cap);
	unsetenv("CLIENT_CONFIG");
	check(cap.status == 0, "--help skips a missing key file");
	check(cap.err_n == 0, "--help key file stderr empty");

	setenv("CLIENT_CONFIG", "/no/such/client.conf", 1);
	run_args(none, &cap);
	unsetenv("CLIENT_CONFIG");
	check(cap.status == 2, "usage exits before the key file");

	run_args(no_arg, &cap);
	check(cap.status == 2, "missing --config argument exits 2");

	run_args(missing, &cap);
	check(cap.status == 1, "missing --config file exits 1");
	check(strcmp(cap.err, "client: cannot read config /no/such/client.conf\n") == 0,
	      "missing --config file message");
	check(cap.out_n == 0, "missing --config file stdout empty");

	setenv("CLIENT_CONFIG", "/no/such/client.conf", 1);
	run_args(env_missing, &cap);
	unsetenv("CLIENT_CONFIG");
	check(cap.status == 1, "missing CLIENT_CONFIG file exits 1");
	check(strcmp(cap.err, "client: cannot read config /no/such/client.conf\n") == 0,
	      "missing CLIENT_CONFIG file message");
	check(cap.out_n == 0, "missing CLIENT_CONFIG stdout empty");

	fd = mkstemp(path);
	check(fd >= 0, "key file temp");
	if (fd < 0)
		return;
	n = strlen(body);
	wrote = write(fd, body, n);
	if (wrote < 0 || (size_t)wrote != n) {
		close(fd);
		unlink(path);
		check(0, "write key file");
		return;
	}
	if (close(fd) != 0) {
		unlink(path);
		check(0, "write key file");
		return;
	}
	bad_av[0] = game_bin;
	bad_av[1] = "--web";
	bad_av[2] = "http://127.0.0.1:9";
	bad_av[3] = "--username";
	bad_av[4] = "alice";
	bad_av[5] = "--password";
	bad_av[6] = "pw";
	bad_av[7] = "--game";
	bad_av[8] = "alpha";
	bad_av[9] = "--config";
	bad_av[10] = path;
	bad_av[11] = NULL;
	setenv("CLIENT_CONFIG", "/no/such/client.conf", 1);
	run_args(bad_av, &cap);
	unsetenv("CLIENT_CONFIG");
	unlink(path);
	snprintf(bad_err, sizeof bad_err, "client: bad config %s\n", path);
	check(cap.status == 1, "incomplete key file exits 1");
	check(strcmp(cap.err, bad_err) == 0, "incomplete key file message");
	check(cap.out_n == 0, "incomplete key file stdout empty");

	{
		const char *need =
			"PROTO_ACTION_W=w\n"
			"PROTO_ACTION_A=a\n"
			"PROTO_ACTION_S=s\n"
			"PROTO_ACTION_D=d\n"
			"PROTO_ACTION_HARVEST=h\n"
			"PROTO_ACTION_DEPOSIT=j\n"
			"QUIT=q\n";
		const char *good_named =
			"PROTO_ACTION_W=w\n"
			"PROTO_ACTION_A=a\n"
			"PROTO_ACTION_S=s\n"
			"PROTO_ACTION_D=d\n"
			"PROTO_ACTION_HARVEST=h\n"
			"PROTO_ACTION_DEPOSIT=j\n"
			"QUIT=q\n"
			"PROTO_ACTION_KICK=F1\n";
		const char *bad_f13 =
			"PROTO_ACTION_W=w\n"
			"PROTO_ACTION_A=a\n"
			"PROTO_ACTION_S=s\n"
			"PROTO_ACTION_D=d\n"
			"PROTO_ACTION_HARVEST=h\n"
			"PROTO_ACTION_DEPOSIT=j\n"
			"QUIT=q\n"
			"PROTO_ACTION_KICK=F13\n";
		const char *bad_up =
			"PROTO_ACTION_W=w\n"
			"PROTO_ACTION_A=a\n"
			"PROTO_ACTION_S=s\n"
			"PROTO_ACTION_D=d\n"
			"PROTO_ACTION_HARVEST=h\n"
			"PROTO_ACTION_DEPOSIT=j\n"
			"QUIT=q\n"
			"PROTO_ACTION_KICK=up\n";
		const char *bad_twice =
			"PROTO_ACTION_W=w\n"
			"PROTO_ACTION_A=a\n"
			"PROTO_ACTION_S=s\n"
			"PROTO_ACTION_D=d\n"
			"PROTO_ACTION_HARVEST=h\n"
			"PROTO_ACTION_DEPOSIT=j\n"
			"QUIT=q\n"
			"PROTO_ACTION_KICK=UP\n"
			"PROTO_ACTION_DESTROY=UP\n";
		const char *good_trace =
			"PROTO_ACTION_W=w\n"
			"PROTO_ACTION_A=a\n"
			"PROTO_ACTION_S=s\n"
			"PROTO_ACTION_D=d\n"
			"PROTO_ACTION_HARVEST=h\n"
			"PROTO_ACTION_DEPOSIT=j\n"
			"QUIT=q\n"
			"PROTO_ACTION_TRACE_MODE=F1\n"
			"PROTO_ACTION_TRACE_TARGET=F2\n";
		const char *bad_trace_key =
			"PROTO_ACTION_W=w\n"
			"PROTO_ACTION_A=a\n"
			"PROTO_ACTION_S=s\n"
			"PROTO_ACTION_D=d\n"
			"PROTO_ACTION_HARVEST=h\n"
			"PROTO_ACTION_DEPOSIT=j\n"
			"QUIT=q\n"
			"PROTO_ACTION_KICK=F1\n"
			"PROTO_ACTION_TRACE_MODE=F1\n";
		const char *samples[3];
		const char *bads[4];
		const char *good_what[3];
		const char *bad_what[4];
		int s;

		samples[0] = need;
		samples[1] = good_named;
		samples[2] = good_trace;
		good_what[0] = "file without CURSOR_* loads";
		good_what[1] = "config value F1 loads";
		good_what[2] = "trace binds load";
		bads[0] = bad_f13;
		bads[1] = bad_up;
		bads[2] = bad_twice;
		bads[3] = bad_trace_key;
		bad_what[0] = "F13 is bad config";
		bad_what[1] = "up is bad config";
		bad_what[2] = "repeated UP is bad config";
		bad_what[3] = "trace and kick on F1 is bad config";
		for (s = 0; s < 3; s++) {
			char good_path[] = "/tmp/client-conf-XXXXXX";
			char *av[12];
			int gfd;

			gfd = mkstemp(good_path);
			check(gfd >= 0, "named key file temp");
			if (gfd < 0)
				return;
			n = strlen(samples[s]);
			wrote = write(gfd, samples[s], n);
			if (wrote < 0 || (size_t)wrote != n) {
				close(gfd);
				unlink(good_path);
				check(0, "write named key file");
				return;
			}
			if (close(gfd) != 0) {
				unlink(good_path);
				check(0, "write named key file");
				return;
			}
			av[0] = game_bin;
			av[1] = "--web";
			av[2] = "http://127.0.0.1:9";
			av[3] = "--username";
			av[4] = "alice";
			av[5] = "--password";
			av[6] = "pw";
			av[7] = "--game";
			av[8] = "alpha";
			av[9] = "--config";
			av[10] = good_path;
			av[11] = NULL;
			run_args(av, &cap);
			unlink(good_path);
			check(cap.status == 1, good_what[s]);
			check(strstr(cap.err, "bad config") == NULL, good_what[s]);
			check(strstr(cap.err, "cannot read config") == NULL, good_what[s]);
		}
		for (s = 0; s < 4; s++) {
			char bad_path[] = "/tmp/client-conf-XXXXXX";
			char err[160];
			char *av[12];
			int bfd;

			bfd = mkstemp(bad_path);
			check(bfd >= 0, "bad named key file temp");
			if (bfd < 0)
				return;
			n = strlen(bads[s]);
			wrote = write(bfd, bads[s], n);
			if (wrote < 0 || (size_t)wrote != n) {
				close(bfd);
				unlink(bad_path);
				check(0, "write bad named key file");
				return;
			}
			if (close(bfd) != 0) {
				unlink(bad_path);
				check(0, "write bad named key file");
				return;
			}
			av[0] = game_bin;
			av[1] = "--web";
			av[2] = "http://127.0.0.1:9";
			av[3] = "--username";
			av[4] = "alice";
			av[5] = "--password";
			av[6] = "pw";
			av[7] = "--game";
			av[8] = "alpha";
			av[9] = "--config";
			av[10] = bad_path;
			av[11] = NULL;
			run_args(av, &cap);
			unlink(bad_path);
			snprintf(err, sizeof err, "client: bad config %s\n", bad_path);
			check(cap.status == 1, bad_what[s]);
			check(strcmp(cap.err, err) == 0, bad_what[s]);
		}
	}
}


static void check_hidden(const struct captured *cap, const char *secret);

static void test_home(void)
{
	char *av[] = {game_bin, "--web", "http://127.0.0.1", "--username", "alice",
		      "--password", "secret", "--game", "alpha", NULL};
	struct captured cap;
	char *saved = getenv("HOME");
	char saved_copy[PATH_MAX];

	saved_copy[0] = '\0';
	if (saved != NULL)
		snprintf(saved_copy, sizeof saved_copy, "%s", saved);
	unsetenv("HOME");
	setenv("GAME_HOME", "/tmp", 1);
	run_args(av, &cap);
	check(cap.status == 1, "missing HOME exits 1");
	check(cap.out_n == 0, "missing HOME stdout empty");
	check_hidden(&cap, "secret");
	unsetenv("GAME_HOME");
	if (saved_copy[0] != '\0')
		setenv("HOME", saved_copy, 1);
	setenv("GAME_HOME", "relative", 1);
	run_args(av, &cap);
	check(cap.status == 1, "relative GAME_HOME exits 1");
	check_hidden(&cap, "secret");
	unsetenv("GAME_HOME");
}


static void check_hidden(const struct captured *cap, const char *secret)
{
	check(strstr(cap->out, secret) == NULL, "secret on stdout");
	check(strstr(cap->err, secret) == NULL, "secret on stderr");
}

static size_t header_end(const char *buf, size_t n)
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

static int request_length(const char *buf, size_t hdr_len, size_t *clen)
{
	const char *p = strstr(buf, "Content-Length:");
	char *end = NULL;
	unsigned long v;

	if (p == NULL || (size_t)(p - buf) >= hdr_len)
		return -1;
	p += strlen("Content-Length:");
	while (*p == ' ' || *p == '\t')
		p++;
	errno = 0;
	v = strtoul(p, &end, 10);
	if (errno != 0 || end == p || *end != '\r')
		return -1;
	*clen = (size_t)v;
	return 0;
}

static int read_http_request(int fd, char *buf, size_t cap, size_t *n_out)
{
	size_t n = 0;

	for (;;) {
		size_t hdr;
		size_t clen = 0;
		ssize_t got;

		if (n + 1 >= cap)
			return -1;
		if (wait_fd(fd, POLLIN, 2000) <= 0)
			return -1;
		got = recv(fd, buf + n, cap - 1 - n, 0);
		if (got < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (got == 0)
			return -1;
		n += (size_t)got;
		buf[n] = '\0';
		hdr = header_end(buf, n);
		if (hdr == 0)
			continue;
		if (request_length(buf, hdr, &clen) != 0)
			return -1;
		if (hdr + clen >= cap)
			return -1;
		if (n < hdr + clen)
			continue;
		if (n != hdr + clen)
			return -1;
		*n_out = n;
		return 0;
	}
}

static int write_http(int fd, int code, const char *reason, const char *body)
{
	char hdr[1024];
	size_t body_n = strlen(body);
	int n;

	n = snprintf(hdr, sizeof hdr,
		     "HTTP/1.1 %d %s\r\n"
		     "Content-Type: text/plain; charset=utf-8\r\n"
		     "Content-Length: %zu\r\n"
		     "Connection: close\r\n"
		     "\r\n",
		     code, reason, body_n);
	if (n < 0 || (size_t)n >= sizeof hdr)
		return -1;
	if (write_all(fd, hdr, (size_t)n) != 0)
		return -1;
	if (body_n > 0 && write_all(fd, body, body_n) != 0)
		return -1;
	return 0;
}

static void check_post(const char *req, unsigned http_port, const char *path,
		      const char *expect_body)
{
	char post_line[80];
	char host_line[64];
	char length_line[64];
	const char *sep;
	const char *body;
	int n;

	n = snprintf(post_line, sizeof post_line, "POST %s HTTP/1.1\r\n", path);
	check(n > 0 && (size_t)n < sizeof post_line &&
	      strncmp(req, post_line, (size_t)n) == 0, "POST target");
	snprintf(host_line, sizeof host_line, "Host: 127.0.0.1:%u\r\n", http_port);
	check(strstr(req, host_line) != NULL, "Host header");
	check(strstr(req, "Connection: close\r\n") != NULL, "Connection: close");
	check(strstr(req, "Content-Type: application/x-www-form-urlencoded\r\n") != NULL,
	      "form content type");
	check(strstr(req, "Cookie") == NULL && strstr(req, "cookie") == NULL,
	      "no cookie");
	sep = strstr(req, "\r\n\r\n");
	check(sep != NULL, "request header end");
	if (sep == NULL)
		return;
	body = sep + 4;
	check(strcmp(body, expect_body) == 0, "form body");
	snprintf(length_line, sizeof length_line, "Content-Length: %zu\r\n",
		 strlen(expect_body));
	check(strstr(req, length_line) != NULL, "form content length");
	check(strstr(req, "a&b") == NULL, "raw password not on the wire");
}

static void check_join_request(const char *req, unsigned http_port)
{
	check_post(req, http_port, "/join.php",
		   "username=alice&password=a%26b&catalog_id=16");
}

/* Accept POST /games.php and answer with list_body. Leaves the fd open. */
static int serve_list(int listen_fd, unsigned http_port, const char *list_body,
		      int *fd_out)
{
	char req[2048];
	size_t req_n = 0;
	int fd;

	*fd_out = -1;
	if (wait_fd(listen_fd, POLLIN, 2000) <= 0)
		return -1;
	fd = accept(listen_fd, NULL, NULL);
	if (fd < 0 || read_http_request(fd, req, sizeof req, &req_n) != 0) {
		if (fd >= 0)
			close(fd);
		return -1;
	}
	check_post(req, http_port, "/games.php", "username=alice&password=a%26b");
	if (write_http(fd, 200, "OK", list_body) != 0) {
		close(fd);
		return -1;
	}
	*fd_out = fd;
	return 0;
}

static void check_http_closed(int http_fd)
{
	char b;
	ssize_t n;

	if (wait_fd(http_fd, POLLIN, 200) <= 0) {
		check(0, "website connection closed before the game port");
		return;
	}
	n = recv(http_fd, &b, 1, MSG_DONTWAIT);
	check(n == 0, "website connection closed before the game port");
}

static void check_no_connect(int listen_fd)
{
	if (listen_fd < 0)
		return;
	if (wait_fd(listen_fd, POLLIN, 50) > 0)
		check(0, "game port was contacted");
}

static void test_web_usage(void)
{
	struct captured cap;
	char *https[] = {game_bin, "--web", "https://127.0.0.1", "--username", "alice",
			 "--password", "pw", "--game", "alpha", NULL};
	char *path[] = {game_bin, "--web", "http://127.0.0.1/join.php", "--username",
			"alice", "--password", "pw", "--game", "alpha", NULL};
	char *slash[] = {game_bin, "--web", "http://127.0.0.1/", "--username", "alice",
			 "--password", "pw", "--game", "alpha", NULL};
	char *oport[] = {game_bin, "--web", "http://127.0.0.1:0", "--username", "alice",
			 "--password", "pw", "--game", "alpha", NULL};
	char *user[] = {game_bin, "--web", "http://127.0.0.1", "--username", "alice!",
			"--password", "pw", "--game", "alpha", NULL};
	char *dash[] = {game_bin, "--web", "http://127.0.0.1", "--username", "alice",
			"--password", "pw", "--game", "has-dash", NULL};
	char *nopass[] = {game_bin, "--web", "http://127.0.0.1", "--username", "alice",
			  "--game", "alpha", NULL};
	char *nouser[] = {game_bin, "--web", "http://127.0.0.1", "--password", "pw",
			  "--game", "alpha", NULL};
	char *old[] = {game_bin, "--catalog-id", "16", NULL};
	char **cases[] = {https, path, slash, oport, user, dash, nopass, nouser, old};
	const char *names[] = {"https origin", "origin path", "origin slash",
			       "origin port 0", "bad username", "game name has-dash",
			       "missing password", "missing username",
			       "old catalog flag"};
	size_t i;

	for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
		run_args(cases[i], &cap);
		check(cap.status == 2, names[i]);
		check(cap.out_n == 0, names[i]);
	}
}

static void test_web_password(void)
{
	char home[] = "/tmp/game-lab.XXXXXX";
	char origin[64];
	char long_pw[22];
	struct captured cap;
	uint16_t port = 0;
	int listen_fd;
	char *av[10];

	with_home(home);
	if (home[0] == '\0')
		return;
	listen_fd = listen_local(&port);
	check(listen_fd >= 0 && port != 0 && port != 80, "password listen");
	if (listen_fd < 0) {
		rmdir(home);
		return;
	}
	memset(long_pw, 'a', 21);
	long_pw[21] = '\0';
	snprintf(origin, sizeof origin, "http://127.0.0.1:%u", (unsigned)port);
	av[0] = game_bin;
	av[1] = "--web";
	av[2] = origin;
	av[3] = "--username";
	av[4] = "alice";
	av[5] = "--password";
	av[6] = long_pw;
	av[7] = "--game";
	av[8] = "alpha";
	av[9] = NULL;
	setenv("GAME_HOME", home, 1);
	run_args(av, &cap);
	check(cap.status == 2, "long password exits 2");
	check(cap.out_n == 0, "long password stdout");
	check_hidden(&cap, long_pw);
	check_no_connect(listen_fd);
	unsetenv("GAME_HOME");
	close(listen_fd);
	rmdir(home);
}

static void test_web_down(void)
{
	char home[] = "/tmp/game-lab.XXXXXX";
	char origin[64];
	struct captured cap;
	uint16_t port = 0;
	int listen_fd;
	char *av[10];

	with_home(home);
	if (home[0] == '\0')
		return;
	listen_fd = listen_local(&port);
	check(listen_fd >= 0 && port != 80, "down listen");
	if (listen_fd >= 0)
		close(listen_fd);
	snprintf(origin, sizeof origin, "http://127.0.0.1:%u", (unsigned)port);
	av[0] = game_bin;
	av[1] = "--web";
	av[2] = origin;
	av[3] = "--username";
	av[4] = "alice";
	av[5] = "--password";
	av[6] = "a&b";
	av[7] = "--game";
	av[8] = "alpha";
	av[9] = NULL;
	setenv("GAME_HOME", home, 1);
	run_args(av, &cap);
	unsetenv("GAME_HOME");
	check(cap.status == 1, "website down exits 1");
	check(cap.out_n == 0, "website down stdout");
	check(strcmp(cap.err, "client: join failed\n") == 0, "website down reason");
	check_hidden(&cap, "a&b");
	rmdir(home);
}

static void test_web_status(int code, const char *body, const char *expect_err)
{
	char home[] = "/tmp/game-lab.XXXXXX";
	char origin[64];
	char req[2048];
	struct child child;
	struct captured cap;
	uint16_t http_port = 0;
	uint16_t game_port = 0;
	int http_l = -1;
	int game_l = -1;
	int list_fd = -1;
	int http_fd = -1;
	int started = 0;
	int finished = 0;
	size_t req_n = 0;
	char *av[10];

	with_home(home);
	if (home[0] == '\0')
		return;
	http_l = listen_local(&http_port);
	game_l = listen_local(&game_port);
	check(http_l >= 0 && game_l >= 0 && http_port != 80 && game_port != 80,
	      "status listen");
	if (http_l < 0 || game_l < 0)
		goto done;
	snprintf(origin, sizeof origin, "http://127.0.0.1:%u", (unsigned)http_port);
	av[0] = game_bin;
	av[1] = "--web";
	av[2] = origin;
	av[3] = "--username";
	av[4] = "alice";
	av[5] = "--password";
	av[6] = "a&b";
	av[7] = "--game";
	av[8] = "alpha";
	av[9] = NULL;
	setenv("GAME_HOME", home, 1);
	memset(&cap, 0, sizeof cap);
	if (start_child(av, &child) != 0) {
		check(0, "status start");
		goto done;
	}
	started = 1;
	if (serve_list(http_l, http_port, "id 16 name alpha\n", &list_fd) != 0) {
		check(0, "status game list");
		goto done;
	}
	if (wait_fd(http_l, POLLIN, 2000) <= 0) {
		check(0, "status accept timed out");
		goto done;
	}
	http_fd = accept(http_l, NULL, NULL);
	check(http_fd >= 0, "status accept");
	if (http_fd < 0)
		goto done;
	check_http_closed(list_fd);
	if (read_http_request(http_fd, req, sizeof req, &req_n) != 0) {
		check(0, "status read request");
		goto done;
	}
	check_join_request(req, http_port);
	if (write_http(http_fd, code, code == 403 ? "Forbidden" : "Bad Request",
		       body) != 0) {
		check(0, "status write");
		goto done;
	}
	if (finish_child(&child, &cap, 2000) != 0)
		check(0, "status child");
	finished = 1;
	check(cap.status == 1, "http error exits 1");
	check(cap.out_n == 0, "http error stdout empty");
	check(strcmp(cap.err, expect_err) == 0, "http error line");
	check_hidden(&cap, "a&b");
	check_no_connect(game_l);
done:
	if (started && !finished)
		finish_child(&child, &cap, 200);
	if (http_fd >= 0)
		close(http_fd);
	if (list_fd >= 0)
		close(list_fd);
	if (http_l >= 0)
		close(http_l);
	if (game_l >= 0)
		close(game_l);
	unsetenv("GAME_HOME");
	rmdir(home);
}

static void test_web_bad_body(int kind)
{
	char home[] = "/tmp/game-lab.XXXXXX";
	char origin[64];
	char body[256];
	char hex[65];
	char req[2048];
	uint8_t key[PROTO_TOKEN_BYTES];
	struct child child;
	struct captured cap;
	uint16_t http_port = 0;
	uint16_t game_port = 0;
	int http_l = -1;
	int game_l = -1;
	int list_fd = -1;
	int http_fd = -1;
	int started = 0;
	int finished = 0;
	size_t req_n = 0;
	unsigned published;
	char *av[10];

	with_home(home);
	if (home[0] == '\0')
		return;
	fill_key(key, 0x5c);
	put_hex(key, hex, kind == 0);
	hex[64] = '\0';
	http_l = listen_local(&http_port);
	game_l = listen_local(&game_port);
	check(http_l >= 0 && game_l >= 0 && http_port != 80, "bad body listen");
	if (http_l < 0 || game_l < 0)
		goto done;
	published = kind == 2 ? 0u : (unsigned)game_port;
	if (kind == 1) {
		snprintf(body, sizeof body,
			 "key %s\nhost 127.0.0.1\nport %u\nextra\n", hex, published);
	} else {
		snprintf(body, sizeof body,
			 "key %s\nhost 127.0.0.1\nport %u\n", hex, published);
	}
	snprintf(origin, sizeof origin, "http://127.0.0.1:%u", (unsigned)http_port);
	av[0] = game_bin;
	av[1] = "--web";
	av[2] = origin;
	av[3] = "--username";
	av[4] = "alice";
	av[5] = "--password";
	av[6] = "a&b";
	av[7] = "--game";
	av[8] = "alpha";
	av[9] = NULL;
	setenv("GAME_HOME", home, 1);
	memset(&cap, 0, sizeof cap);
	if (start_child(av, &child) != 0) {
		check(0, "bad body start");
		goto done;
	}
	started = 1;
	if (serve_list(http_l, http_port, "id 16 name alpha\n", &list_fd) != 0) {
		check(0, "bad body game list");
		goto done;
	}
	if (wait_fd(http_l, POLLIN, 2000) <= 0) {
		check(0, "bad body accept timed out");
		goto done;
	}
	http_fd = accept(http_l, NULL, NULL);
	if (http_fd < 0 ||
	    read_http_request(http_fd, req, sizeof req, &req_n) != 0) {
		check(0, "bad body http");
		goto done;
	}
	check_http_closed(list_fd);
	check_join_request(req, http_port);
	if (write_http(http_fd, 200, "OK", body) != 0) {
		check(0, "bad body http");
		goto done;
	}
	if (finish_child(&child, &cap, 2000) != 0)
		check(0, "bad body child");
	finished = 1;
	check(cap.status == 1, "bad body exits 1");
	check(cap.out_n == 0, "bad body stdout empty");
	check(strcmp(cap.err, "client: bad join response\n") == 0, "bad body reason");
	check_hidden(&cap, hex);
	check_hidden(&cap, "a&b");
	check_no_connect(game_l);
done:
	if (started && !finished)
		finish_child(&child, &cap, 200);
	if (http_fd >= 0)
		close(http_fd);
	if (list_fd >= 0)
		close(list_fd);
	if (http_l >= 0)
		close(http_l);
	if (game_l >= 0)
		close(game_l);
	unsetenv("GAME_HOME");
	rmdir(home);
}

static int write_fd_all(int fd, const char *text)
{
	size_t n = strlen(text);

	while (n > 0) {
		ssize_t put = write(fd, text, n);

		if (put < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (put == 0)
			return -1;
		text += (size_t)put;
		n -= (size_t)put;
	}
	return 0;
}

static int open_pty(int *master, int *slave)
{
	int m;
	int s;
	char *name;

	m = posix_openpt(O_RDWR | O_NOCTTY);
	if (m < 0)
		return -1;
	if (grantpt(m) != 0 || unlockpt(m) != 0) {
		close(m);
		return -1;
	}
	fcntl(m, F_SETFD, FD_CLOEXEC);
	name = ptsname(m);
	if (name == NULL) {
		close(m);
		return -1;
	}
	s = open(name, O_RDWR | O_NOCTTY | O_CLOEXEC);
	if (s < 0) {
		close(m);
		return -1;
	}
	{
		struct termios t;

		if (tcgetattr(s, &t) != 0) {
			close(s);
			close(m);
			return -1;
		}
		t.c_cc[VERASE] = 0x7f;
		if (tcsetattr(s, TCSANOW, &t) != 0) {
			close(s);
			close(m);
			return -1;
		}
	}
	*master = m;
	*slave = s;
	return 0;
}

static int pull_err(int fd, struct captured *cap)
{
	ssize_t got;

	if (cap->err_n + 1 >= sizeof cap->err)
		return -1;
	if (wait_fd(fd, POLLIN, 2000) <= 0)
		return -1;
	got = read(fd, cap->err + cap->err_n, sizeof cap->err - 1 - cap->err_n);
	if (got < 0) {
		if (errno == EINTR)
			return 0;
		return -1;
	}
	if (got == 0)
		return -1;
	cap->err_n += (size_t)got;
	cap->err[cap->err_n] = '\0';
	return 0;
}

static int wait_prompt(int err_fd, struct captured *cap, const char *prompt)
{
	int i;

	for (i = 0; i < 20; i++) {
		if (strstr(cap->err, prompt) != NULL)
			return 0;
		if (pull_err(err_fd, cap) != 0)
			return -1;
	}
	return -1;
}

static void test_web_prompt_reject(const char *user_line, const char *pass_line,
				   const char *expect_err)
{
	char home[] = "/tmp/game-lab.XXXXXX";
	char origin[64];
	struct child child;
	struct captured cap;
	uint16_t http_port = 0;
	int http_l = -1;
	int master = -1;
	int slave = -1;
	int started = 0;
	int finished = 0;
	char *av[8];

	with_home(home);
	if (home[0] == '\0')
		return;
	http_l = listen_local(&http_port);
	check(http_l >= 0 && http_port != 80, "prompt reject listen");
	if (http_l < 0 || open_pty(&master, &slave) != 0) {
		check(0, "prompt reject pty");
		goto done;
	}
	snprintf(origin, sizeof origin, "http://127.0.0.1:%u", (unsigned)http_port);
	av[0] = game_bin;
	av[1] = "--web";
	av[2] = origin;
	av[3] = NULL;
	setenv("GAME_HOME", home, 1);
	memset(&cap, 0, sizeof cap);
	if (start_child_in(av, &child, slave, -1) != 0) {
		check(0, "prompt reject start");
		goto done;
	}
	started = 1;
	close(slave);
	slave = -1;
	if (wait_prompt(child.err_fd, &cap, "username: ") != 0 ||
	    write_fd_all(master, user_line) != 0) {
		check(0, "prompt reject username");
		goto done;
	}
	if (pass_line != NULL) {
		if (wait_prompt(child.err_fd, &cap, "password: ") != 0 ||
		    write_fd_all(master, pass_line) != 0) {
			check(0, "prompt reject password");
			goto done;
		}
	}
	if (finish_child(&child, &cap, 2000) != 0)
		check(0, "prompt reject child");
	finished = 1;
	check(cap.status == 1, "prompt reject exits 1");
	check(cap.out_n == 0, "prompt reject stdout empty");
	check(strstr(cap.err, expect_err) != NULL, "prompt reject reason");
	check_hidden(&cap, "a&b");
	if (pass_line == NULL)
		check(strstr(cap.err, "password: ") == NULL, "no password prompt");
	check_no_connect(http_l);
done:
	if (started && !finished)
		finish_child(&child, &cap, 200);
	if (slave >= 0)
		close(slave);
	if (master >= 0)
		close(master);
	if (http_l >= 0)
		close(http_l);
	unsetenv("GAME_HOME");
	rmdir(home);
}

static void test_web_prompt_login(void)
{
	char home[] = "/tmp/game-lab.XXXXXX";
	char origin[64];
	char body[256];
	char hex[65];
	char req[2048];
	uint8_t key[PROTO_TOKEN_BYTES];
	uint8_t msg[128];
	struct child child;
	struct captured cap;
	uint16_t http_port = 0;
	uint16_t game_port = 0;
	int http_l = -1;
	int game_l = -1;
	int list_fd = -1;
	int http_fd = -1;
	int game_fd = -1;
	int master = -1;
	int slave = -1;
	int started = 0;
	int finished = 0;
	size_t req_n = 0;
	size_t n = 0;
	const uint64_t account = 8;
	const uint64_t game = 16;
	char *av[8];

	with_home(home);
	if (home[0] == '\0')
		return;
	fill_key(key, 0x5a);
	put_hex(key, hex, 0);
	hex[64] = '\0';
	http_l = listen_local(&http_port);
	game_l = listen_local(&game_port);
	check(http_l >= 0 && game_l >= 0 && http_port != 80 && game_port != 80,
	      "prompt listen");
	if (http_l < 0 || game_l < 0 || open_pty(&master, &slave) != 0) {
		check(0, "prompt pty");
		goto done;
	}
	snprintf(body, sizeof body, "key %s\nhost 127.0.0.1\nport %u\n", hex,
		 (unsigned)game_port);
	snprintf(origin, sizeof origin, "http://127.0.0.1:%u", (unsigned)http_port);
	av[0] = game_bin;
	av[1] = "--web";
	av[2] = origin;
	av[3] = "--username";
	av[4] = "alice";
	av[5] = "--game";
	av[6] = "alpha";
	av[7] = NULL;
	setenv("GAME_HOME", home, 1);
	memset(&cap, 0, sizeof cap);
	if (start_child_in(av, &child, slave, -1) != 0) {
		check(0, "prompt start");
		goto done;
	}
	started = 1;
	close(slave);
	slave = -1;
	if (wait_prompt(child.err_fd, &cap, "password: ") != 0 ||
	    write_fd_all(master, "x\177a&b\n") != 0) {
		check(0, "prompt lines");
		goto done;
	}
	if (serve_list(http_l, http_port, "id 16 name alpha\n", &list_fd) != 0) {
		check(0, "prompt game list");
		goto done;
	}
	if (wait_fd(http_l, POLLIN, 2000) <= 0) {
		check(0, "prompt http timed out");
		goto done;
	}
	http_fd = accept(http_l, NULL, NULL);
	if (http_fd < 0 ||
	    read_http_request(http_fd, req, sizeof req, &req_n) != 0) {
		check(0, "prompt read request");
		goto done;
	}
	check_http_closed(list_fd);
	check_join_request(req, http_port);
	if (write_http(http_fd, 200, "OK", body) != 0) {
		check(0, "prompt write join");
		goto done;
	}
	if (wait_fd(game_l, POLLIN, 2000) <= 0) {
		check(0, "prompt game port timed out");
		goto done;
	}
	game_fd = accept(game_l, NULL, NULL);
	check(game_fd >= 0, "prompt game accept");
	if (game_fd < 0)
		goto done;
	check_http_closed(http_fd);
	if (read_some(game_fd, msg,
		      sizeof(struct proto_frame) + sizeof(struct proto_login_key),
		      &n) != 0) {
		check(0, "prompt read login");
		goto done;
	}
	check_login_frame(msg, n, key);
	write_hello(game_fd, account, game, 0);
	write_plains(game_fd, 1, 1, -1, -1, -1, NULL, 0);
	if (write_fd_all(master, "q\n") != 0)
		check(0, "prompt quit");
	close(game_fd);
	game_fd = -1;
	if (finish_child(&child, &cap, 2000) != 0)
		check(0, "prompt child");
	finished = 1;
	check(cap.status == 0, "prompt hello exits 0");
	check_account_out(&cap, 1, "prompt account line");
	check(strstr(cap.err, "username: ") == NULL, "no username prompt");
	check(strstr(cap.err, "password: *\b \b***\n") != NULL, "password asterisks");
	check(strstr(cap.err, "account 8\n") != NULL, "prompt stderr account");
	check_hidden(&cap, "a&b");
	check_hidden(&cap, hex);
	check_session_file(home, account, key);
done:
	if (started && !finished)
		finish_child(&child, &cap, 200);
	if (game_fd >= 0)
		close(game_fd);
	if (http_fd >= 0)
		close(http_fd);
	if (list_fd >= 0)
		close(list_fd);
	if (http_l >= 0)
		close(http_l);
	if (game_l >= 0)
		close(game_l);
	if (slave >= 0)
		close(slave);
	if (master >= 0)
		close(master);
	unsetenv("GAME_HOME");
	remove_tree(home, account);
}

/* 0 is an empty ruleset6 plains snapshot. 1 closes before HELLO.
 * 2 is a short read. 3 is a wrong magic. 4 is a wrong type.
 * 5 and 6 are counts above the maximum. 8 is a coordinate outside
 * the 9 by 9 grid. 12 is ruleset id 0. 13 is a non-zero snapshot
 * reserved field. 16 is the ruleset6 glyph grid. 17 keeps pause
 * and unpause after drop. 18 sets PROTO_VIEW_PAUSE_GM and puts
 * those two words after kick.
 */
static void test_web_session(int kind)
{
	char home[] = "/tmp/game-lab.XXXXXX";
	char origin[64];
	char body[256];
	char hex[65];
	char req[2048];
	uint8_t key[PROTO_TOKEN_BYTES];
	uint8_t msg[128];
	struct child child;
	struct captured cap;
	uint16_t http_port = 0;
	uint16_t game_port = 0;
	int http_l = -1;
	int game_l = -1;
	int list_fd = -1;
	int http_fd = -1;
	int game_fd = -1;
	int started = 0;
	int finished = 0;
	size_t req_n = 0;
	size_t n = 0;
	const uint64_t account = 8;
	const uint64_t game = 16;
	char *av[12];

	with_home(home);
	if (home[0] == '\0')
		return;
	fill_key(key, 0x5a);
	put_hex(key, hex, 0);
	hex[64] = '\0';
	http_l = listen_local(&http_port);
	game_l = listen_local(&game_port);
	check(http_l >= 0 && game_l >= 0 && http_port != 80 && game_port != 80,
	      "web listen");
	if (http_l < 0 || game_l < 0)
		goto done;
	snprintf(body, sizeof body, "key %s\nhost 127.0.0.1\nport %u\n", hex,
		 (unsigned)game_port);
	snprintf(origin, sizeof origin, "http://127.0.0.1:%u", (unsigned)http_port);
	av[0] = game_bin;
	av[1] = "--web";
	av[2] = origin;
	av[3] = "--username";
	av[4] = "alice";
	av[5] = "--password";
	av[6] = "a&b";
	av[7] = "--game";
	av[8] = "alpha";
	av[9] = NULL;
	setenv("GAME_HOME", home, 1);
	memset(&cap, 0, sizeof cap);
	if (start_child(av, &child) != 0) {
		check(0, "web start");
		goto done;
	}
	started = 1;
	if (serve_list(http_l, http_port, "id 16 name alpha\n", &list_fd) != 0) {
		check(0, "web game list");
		goto done;
	}
	if (wait_fd(http_l, POLLIN, 2000) <= 0) {
		check(0, "web accept timed out");
		goto done;
	}
	http_fd = accept(http_l, NULL, NULL);
	if (http_fd < 0 ||
	    read_http_request(http_fd, req, sizeof req, &req_n) != 0) {
		check(0, "web read request");
		goto done;
	}
	check_http_closed(list_fd);
	check_join_request(req, http_port);
	if (write_http(http_fd, 200, "OK", body) != 0) {
		check(0, "web write join");
		goto done;
	}
	if (wait_fd(game_l, POLLIN, 2000) <= 0) {
		check(0, "game port timed out");
		goto done;
	}
	game_fd = accept(game_l, NULL, NULL);
	check(game_fd >= 0, "game accept");
	if (game_fd < 0)
		goto done;
	check_http_closed(http_fd);
	if (kind == 1) {
		close(game_fd);
		game_fd = -1;
		if (finish_child(&child, &cap, 2000) != 0)
			check(0, "web refused child");
		finished = 1;
		check(cap.status == 1, "web refusal exits 1");
		check(cap.out_n == 0, "web refusal stdout empty");
		check(strcmp(cap.err, "login refused\n") == 0, "web login refused");
		check_hidden(&cap, "a&b");
		check_hidden(&cap, hex);
		goto done;
	}
	if (read_some(game_fd, msg,
		      sizeof(struct proto_frame) + sizeof(struct proto_login_key),
		      &n) != 0) {
		check(0, "web read login");
		goto done;
	}
	check_login_frame(msg, n, key);
	{
		uint8_t extra;

		if (recv(game_fd, &extra, 1, MSG_DONTWAIT) > 0)
			check(0, "bytes after the web key");
	}
	write_hello(game_fd, account, game, 0);
	if (kind == 2) {
		close(game_fd);
		game_fd = -1;
	} else if (kind == 3) {
		struct proto_view_snapshot snap;

		memset(&snap, 0, sizeof snap);
		write_view_msg(game_fd, PROTO_VIEW_SNAPSHOT,
			       PROTO_FOURCC('C', 'T', 'L', '1'), &snap, sizeof snap);
	} else if (kind == 4) {
		uint8_t body[sizeof(struct proto_view_snapshot)];

		memset(body, 0, sizeof body);
		write_view_msg(game_fd, PROTO_VIEW_HINT, PROTO_VIEW_MAGIC, body,
			       sizeof body);
	} else if (kind == 5) {
		struct proto_view_snapshot snap;

		memset(&snap, 0, sizeof snap);
		snap.ruleset_id = 6;
		snap.cell_count = PROTO_VIEW_MAX_CELLS + 1;
		write_view_msg(game_fd, PROTO_VIEW_SNAPSHOT, PROTO_VIEW_MAGIC,
			       &snap, sizeof snap);
	} else if (kind == 6) {
		write_too_many_actions(game_fd);
	} else if (kind == 8) {
		write_off_grid(game_fd);
	} else if (kind == 12 || kind == 13) {
		struct proto_view_snapshot snap;
		struct proto_view_actions acts;

		memset(&snap, 0, sizeof snap);
		memset(&acts, 0, sizeof acts);
		if (kind == 13) {
			snap.ruleset_id = 6;
			snap.reserved = 1;
		}
		write_view_msg(game_fd, PROTO_VIEW_SNAPSHOT, PROTO_VIEW_MAGIC,
			       &snap, sizeof snap);
		write_view_msg(game_fd, PROTO_VIEW_ACTIONS, PROTO_VIEW_MAGIC,
			       &acts, sizeof acts);
	} else if (kind == 16) {
		struct proto_map_object objs[20];
		uint32_t terrain[9][9];
		uint16_t ids[8];
		uint64_t name_ids[2];
		const char *name_text[2];
		uint32_t i;

		ids[0] = (uint16_t)PROTO_ACTION_W;
		ids[1] = (uint16_t)PROTO_ACTION_A;
		ids[2] = (uint16_t)PROTO_ACTION_S;
		ids[3] = (uint16_t)PROTO_ACTION_D;
		ids[4] = (uint16_t)PROTO_ACTION_CREATE;
		ids[5] = (uint16_t)PROTO_ACTION_MODIFY_TERRAIN;
		ids[6] = (uint16_t)PROTO_ACTION_TRACE_MODE;
		ids[7] = (uint16_t)PROTO_ACTION_TRACE_TARGET;
		fill_plains(terrain);
		terrain[0][0] = PROTO_TERRAIN_WATER;
		terrain[0][1] = PROTO_TERRAIN_COAST;
		terrain[0][3] = PROTO_TERRAIN_FOREST;
		terrain[0][4] = PROTO_TERRAIN_MOUNTAIN;
		put_entity(&objs[0], 1, 5, 0, 99);
		put_entity(&objs[1], 2, 6, 0, 20);
		put_entity(&objs[2], 3, 7, 0, 4);
		for (i = 0; i < 10; i++) {
			int32_t px = (int32_t)i;
			int32_t py = 1;

			if (i == 9) {
				px = 8;
				py = 8;
			}
			put_entity(&objs[3 + i], PROTO_PLAYER_OBJECT_BASE + (i + 1), px, py, 30);
			objs[3 + i].agent_mark = 1;
			objs[3 + i].actor_id = (uint64_t)(i + 1);
		}
		put_entity(&objs[13], PROTO_PLAYER_OBJECT_BASE + PROTO_AGENT_ACTOR_BASE + 1,
			   0, 2, 30);
		objs[13].agent_mark = 1;
		objs[13].actor_id = PROTO_AGENT_ACTOR_BASE + 1;
		put_entity(&objs[14], 11, 1, 2, 30);
		objs[14].agent_mark = 1;
		objs[14].actor_id = PROTO_AGENT_ACTOR_BASE + 26;
		put_entity(&objs[15], 12, 2, 2, 30);
		objs[15].agent_mark = 1;
		objs[15].actor_id = PROTO_AGENT_ACTOR_BASE;
		put_entity(&objs[16], 13, 3, 2, 30);
		objs[16].agent_mark = 1;
		objs[16].actor_id = PROTO_AGENT_ACTOR_BASE + 27;
		put_entity(&objs[17], 14, 4, 2, 51);
		objs[17].agent_mark = 1;
		objs[17].actor_id = PROTO_AGENT_ACTOR_BASE + 2;
		put_entity(&objs[18], 15, 5, 2, 51);
		objs[18].actor_id = PROTO_AGENT_ACTOR_BASE + 1;
		put_entity(&objs[19], 16, 6, 2, 11);
		name_ids[0] = 1;
		name_ids[1] = 3;
		name_text[0] = "deer";
		name_text[1] = "stone";
		write_ruleset6(game_fd, 1, 42, terrain, objs, 20, ids, 8,
			       name_ids, name_text, 2, NULL, 0, 0);
	} else if (kind == 17 || kind == 18) {
		struct proto_map_object objs[1];
		uint32_t terrain[9][9];
		uint16_t ids[5];
		uint64_t name_id;
		const char *name_text;
		struct test_item held;
		uint32_t flags = 0;

		ids[0] = (uint16_t)PROTO_ACTION_WITHDRAW;
		ids[1] = (uint16_t)PROTO_ACTION_KICK;
		ids[2] = (uint16_t)PROTO_ACTION_DROP;
		ids[3] = (uint16_t)PROTO_ACTION_PAUSE;
		ids[4] = (uint16_t)PROTO_ACTION_UNPAUSE;
		fill_plains(terrain);
		put_entity(&objs[0], PROTO_PLAYER_OBJECT_BASE + 8, 0, 0, 30);
		held.object_id = 1000;
		held.kind = 11;
		held.quantity = 1;
		held.name = "meat";
		name_id = 1000;
		name_text = "meat";
		if (kind == 18)
			flags = (uint32_t)PROTO_VIEW_PAUSE_GM;
		write_ruleset6(game_fd, 1, (uint64_t)kind, terrain, objs, 1, ids, 5,
			       &name_id, &name_text, 1, &held, 1, flags);
	} else {
		write_plains(game_fd, 1, 1, -1, -1, -1, NULL, 0);
	}
	if (kind == 0 || kind == 16 || kind == 17 || kind == 18) {
		uint8_t sink;
		ssize_t got;

		if (wait_fd(game_fd, POLLIN, 2000) <= 0)
			check(0, "web client did not close");
		else {
			got = recv(game_fd, &sink, 1, 0);
			check(got == 0, "web client closed its end");
		}
	}
	if (finish_child(&child, &cap, 2000) != 0)
		check(0, "web child");
	finished = 1;
	if (kind == 0) {
		check(cap.status == 0, "web hello exits 0");
		check_account_out(&cap, 0, "web account line");
		check(strcmp(cap.err, "account 8\n") == 0, "web stderr account");
	} else if (kind == 16) {
		char expect[1024];
		char row[16];
		char glyphs[9];
		size_t n = 0;
		int y;
		int k;

		k = snprintf(expect, sizeof expect,
			     "account 8 game 16\ntick 42\nleaf 0 (7,1)\n");
		check(k > 0, "ruleset6 expect head");
		n = (size_t)k;
		for (y = 8; y >= 0; y--) {
			memset(glyphs, ',', sizeof glyphs);
			if (y == 8)
				glyphs[8] = 'P';
			if (y == 1)
				memcpy(glyphs, "123456789", 9);
			if (y == 2) {
				glyphs[0] = 'P';
				glyphs[1] = 'P';
				glyphs[2] = 'P';
				glyphs[3] = 'P';
				glyphs[4] = 'd';
				glyphs[5] = 'd';
				glyphs[6] = '{';
			}
			if (y == 0) {
				glyphs[0] = '~';
				glyphs[1] = '.';
				glyphs[3] = ';';
				glyphs[4] = '^';
				glyphs[5] = '?';
				glyphs[6] = '#';
				glyphs[7] = '?';
			}
			memcpy(row, glyphs, 9);
			row[9] = '\n';
			row[10] = '\0';
			check(n + 10 < sizeof expect, "ruleset6 expect room");
			memcpy(expect + n, row, 10);
			n += 10;
		}
		k = snprintf(expect + n, sizeof expect - n,
			     "affordances\n"
			     "N -> (7,2)\n"
			     "E -> (8,1)\n"
			     "S -> (7,0)\n"
			     "W -> (6,1)\n"
			     "F1 trace\n"
			     "F2 target\n"
			     "results\ncargo:\nempty\n");
		check(k > 0 && n + (size_t)k < sizeof expect, "ruleset6 expect tail");
		n += (size_t)k;
		expect[n] = '\0';
		check(cap.status == 0, "ruleset6 exits 0");
		if (strcmp(cap.out, expect) != 0) {
			fprintf(stderr, "got (%zu):\n%s\nwant:\n%s\n", cap.out_n,
				cap.out, expect);
			check(0, "ruleset6 grid");
		} else {
			check(1, "ruleset6 grid");
		}
		check(strcmp(cap.err, "account 8\n") == 0, "ruleset6 stderr");
	} else if (kind == 17 || kind == 18) {
		char expect[512];
		char row[16];
		const char *afford;
		size_t n = 0;
		int y;
		int k;

		afford = kind == 18
			? "affordances\n"
			  "N -> (0,1)\n"
			  "E -> (1,0)\n"
			  "l meat (2,3)\n"
			  "k kick\n"
			  "p pause\n"
			  "u unpause\n"
			  "o meat\n"
			: "affordances\n"
			  "N -> (0,1)\n"
			  "E -> (1,0)\n"
			  "l meat (2,3)\n"
			  "k kick\n"
			  "o meat\n"
			  "p pause\n"
			  "u unpause\n";
		k = snprintf(expect, sizeof expect,
			     "account 8 game 16\ntick %d\nleaf 0 (0,0)\n", kind);
		check(k > 0, "pause place expect head");
		n = (size_t)k;
		for (y = 8; y >= 0; y--) {
			memset(row, ',', 9);
			if (y == 0)
				row[0] = '8';
			row[9] = '\n';
			row[10] = '\0';
			check(n + 10 < sizeof expect, "pause place expect room");
			memcpy(expect + n, row, 10);
			n += 10;
		}
		k = snprintf(expect + n, sizeof expect - n,
			     "%s"
			     "results\n"
			     "cargo:\n"
			     "> meat kind 11 qty 1 id 1000\n",
			     afford);
		check(k > 0 && n + (size_t)k < sizeof expect, "pause place expect tail");
		n += (size_t)k;
		expect[n] = '\0';
		check(cap.status == 0, "pause place exits 0");
		if (strcmp(cap.out, expect) != 0) {
			fprintf(stderr, "got (%zu):\n%s\nwant:\n%s\n", cap.out_n,
				cap.out, expect);
			check(0, kind == 18 ? "pause on gm list" : "pause in field list");
		} else {
			check(1, kind == 18 ? "pause on gm list" : "pause in field list");
		}
		check(strcmp(cap.err, "account 8\n") == 0, "pause place stderr");
	} else {
		check(cap.status == 1, "view failure exits 1");
		check(strcmp(cap.out, "account 8 game 16\n") == 0, "view failure account");
		check(strcmp(cap.err, "account 8\nclient: view failed\n") == 0,
		      "view failure reason");
	}
	check_hidden(&cap, "a&b");
	check_hidden(&cap, hex);
	check_session_file(home, account, key);
done:
	if (started && !finished)
		finish_child(&child, &cap, 200);
	if (game_fd >= 0)
		close(game_fd);
	if (http_fd >= 0)
		close(http_fd);
	if (list_fd >= 0)
		close(list_fd);
	if (http_l >= 0)
		close(http_l);
	if (game_l >= 0)
		close(game_l);
	unsetenv("GAME_HOME");
	remove_tree(home, account);
}

static void test_game_usage(void)
{
	char home[] = "/tmp/game-lab.XXXXXX";
	char origin[64];
	char long_pw[22];
	struct captured cap;
	uint16_t port = 0;
	int listen_fd;
	char *pick[8];
	char *dash[10];
	char *nopass[8];
	char *toolong[10];
	char **cases[4];
	const char *names[] = {"pick list is not a tty", "game name has-dash",
			       "missing password", "long password"};
	size_t i;

	with_home(home);
	if (home[0] == '\0')
		return;
	listen_fd = listen_local(&port);
	check(listen_fd >= 0 && port != 0 && port != 80, "game usage listen");
	if (listen_fd < 0) {
		rmdir(home);
		return;
	}
	memset(long_pw, 'b', 21);
	long_pw[21] = '\0';
	snprintf(origin, sizeof origin, "http://127.0.0.1:%u", (unsigned)port);
	pick[0] = game_bin;
	pick[1] = "--web";
	pick[2] = origin;
	pick[3] = "--username";
	pick[4] = "alice";
	pick[5] = "--password";
	pick[6] = "a&b";
	pick[7] = NULL;
	dash[0] = game_bin;
	dash[1] = "--web";
	dash[2] = origin;
	dash[3] = "--username";
	dash[4] = "alice";
	dash[5] = "--password";
	dash[6] = "pw";
	dash[7] = "--game";
	dash[8] = "has-dash";
	dash[9] = NULL;
	nopass[0] = game_bin;
	nopass[1] = "--web";
	nopass[2] = origin;
	nopass[3] = "--username";
	nopass[4] = "alice";
	nopass[5] = "--game";
	nopass[6] = "alpha";
	nopass[7] = NULL;
	toolong[0] = game_bin;
	toolong[1] = "--web";
	toolong[2] = origin;
	toolong[3] = "--username";
	toolong[4] = "alice";
	toolong[5] = "--password";
	toolong[6] = long_pw;
	toolong[7] = "--game";
	toolong[8] = "alpha";
	toolong[9] = NULL;
	cases[0] = pick;
	cases[1] = dash;
	cases[2] = nopass;
	cases[3] = toolong;
	for (i = 0; i < 4; i++) {
		run_args(cases[i], &cap);
		check(cap.status == 2, names[i]);
		check(cap.out_n == 0, names[i]);
		check_hidden(&cap, "a&b");
		check_hidden(&cap, long_pw);
		check_no_connect(listen_fd);
	}
	close(listen_fd);
	rmdir(home);
}

static const char *list_body(int kind)
{
	switch (kind) {
	case 0:
		return "id 4 name beta\nid 16 name alpha\nid 20 name gamma\n";
	case 2:
		return "id 4 name beta\nid 20 name gamma\n";
	case 3:
		return "id 4 name alpha\nid 16 name alpha\n";
	case 4:
		return "id 16 name alpha\n";
	case 7:
		return "id 016 name alpha\n";
	case 8:
		return "id 20 name alpha\nid 4 name beta\n";
	default:
		return "";
	}
}

static const char *list_err(int kind)
{
	switch (kind) {
	case 1:
	case 2:
	case 4:
		return "client: no such game\n";
	case 3:
		return "client: game name is not unique\n";
	case 5:
		return "join denied\n";
	case 6:
		return "bad request\n";
	default:
		return "client: bad game list\n";
	}
}

/* kind 0 joins the one alpha row. Other kinds stop after /games.php. */
static void test_web_game(int kind)
{
	char home[] = "/tmp/game-lab.XXXXXX";
	char origin[64];
	char body[256];
	char hex[65];
	char req[2048];
	char what[64];
	uint8_t key[PROTO_TOKEN_BYTES];
	uint8_t msg[128];
	struct child child;
	struct captured cap;
	uint16_t http_port = 0;
	uint16_t game_port = 0;
	int http_l = -1;
	int game_l = -1;
	int games_fd = -1;
	int join_fd = -1;
	int game_fd = -1;
	int started = 0;
	int finished = 0;
	size_t req_n = 0;
	size_t n = 0;
	int http_status = 200;
	const char *http_reason = "OK";
	const char *http_body;
	const uint64_t account = 8;
	const uint64_t game = 16;
	char *av[10];

	with_home(home);
	if (home[0] == '\0')
		return;
	fill_key(key, 0x5a);
	put_hex(key, hex, 0);
	hex[64] = '\0';
	http_l = listen_local(&http_port);
	game_l = listen_local(&game_port);
	snprintf(what, sizeof what, "list %d listen", kind);
	check(http_l >= 0 && game_l >= 0 && http_port != 80 && game_port != 80, what);
	if (http_l < 0 || game_l < 0)
		goto done;
	snprintf(origin, sizeof origin, "http://127.0.0.1:%u", (unsigned)http_port);
	av[0] = game_bin;
	av[1] = "--web";
	av[2] = origin;
	av[3] = "--username";
	av[4] = "alice";
	av[5] = "--password";
	av[6] = "a&b";
	av[7] = "--game";
	av[8] = kind == 4 ? "Alpha" : "alpha";
	av[9] = NULL;
	setenv("GAME_HOME", home, 1);
	memset(&cap, 0, sizeof cap);
	if (start_child(av, &child) != 0) {
		snprintf(what, sizeof what, "list %d start", kind);
		check(0, what);
		goto done;
	}
	started = 1;
	if (wait_fd(http_l, POLLIN, 2000) <= 0) {
		snprintf(what, sizeof what, "list %d http timed out", kind);
		check(0, what);
		goto done;
	}
	games_fd = accept(http_l, NULL, NULL);
	if (games_fd < 0 ||
	    read_http_request(games_fd, req, sizeof req, &req_n) != 0) {
		snprintf(what, sizeof what, "list %d read games", kind);
		check(0, what);
		goto done;
	}
	check_post(req, http_port, "/games.php", "username=alice&password=a%26b");
	http_body = list_body(kind);
	if (kind == 5) {
		http_status = 403;
		http_reason = "Forbidden";
		http_body = "denied\n";
	} else if (kind == 6) {
		http_status = 400;
		http_reason = "Bad Request";
		http_body = "nope\n";
	}
	if (write_http(games_fd, http_status, http_reason, http_body) != 0) {
		snprintf(what, sizeof what, "list %d write games", kind);
		check(0, what);
		goto done;
	}
	if (kind != 0) {
		if (finish_child(&child, &cap, 2000) != 0) {
			snprintf(what, sizeof what, "list %d child", kind);
			check(0, what);
		}
		finished = 1;
		snprintf(what, sizeof what, "list %d exits 1", kind);
		check(cap.status == 1, what);
		snprintf(what, sizeof what, "list %d stdout empty", kind);
		check(cap.out_n == 0, what);
		snprintf(what, sizeof what, "list %d reason", kind);
		check(strcmp(cap.err, list_err(kind)) == 0, what);
		check_hidden(&cap, "a&b");
		check_no_connect(http_l);
		check_no_connect(game_l);
		goto done;
	}
	if (wait_fd(http_l, POLLIN, 2000) <= 0) {
		check(0, "list join timed out");
		goto done;
	}
	join_fd = accept(http_l, NULL, NULL);
	if (join_fd < 0) {
		check(0, "list join accept");
		goto done;
	}
	check_http_closed(games_fd);
	if (read_http_request(join_fd, req, sizeof req, &req_n) != 0) {
		check(0, "list read join");
		goto done;
	}
	check_join_request(req, http_port);
	snprintf(body, sizeof body, "key %s\nhost 127.0.0.1\nport %u\n", hex,
		 (unsigned)game_port);
	if (write_http(join_fd, 200, "OK", body) != 0) {
		check(0, "list write join");
		goto done;
	}
	if (wait_fd(game_l, POLLIN, 2000) <= 0) {
		check(0, "list game port timed out");
		goto done;
	}
	game_fd = accept(game_l, NULL, NULL);
	check(game_fd >= 0, "list game accept");
	if (game_fd < 0)
		goto done;
	check_http_closed(join_fd);
	if (read_some(game_fd, msg,
		      sizeof(struct proto_frame) + sizeof(struct proto_login_key),
		      &n) != 0) {
		check(0, "list read login");
		goto done;
	}
	check_login_frame(msg, n, key);
	write_hello(game_fd, account, game, 0);
	write_plains(game_fd, 1, 1, -1, -1, -1, NULL, 0);
	close(game_fd);
	game_fd = -1;
	if (finish_child(&child, &cap, 2000) != 0)
		check(0, "list child");
	finished = 1;
	check(cap.status == 0, "list hello exits 0");
	check_account_out(&cap, 0, "list account line");
	check(strcmp(cap.err, "account 8\n") == 0, "list stderr account");
	check_hidden(&cap, "a&b");
	check_hidden(&cap, hex);
	check_session_file(home, account, key);
done:
	if (started && !finished)
		finish_child(&child, &cap, 200);
	if (game_fd >= 0)
		close(game_fd);
	if (join_fd >= 0)
		close(join_fd);
	if (games_fd >= 0)
		close(games_fd);
	if (http_l >= 0)
		close(http_l);
	if (game_l >= 0)
		close(game_l);
	unsetenv("GAME_HOME");
	remove_tree(home, account);
}

/* kind 0 picks from a prompted list. kind 1 is an empty list.
 * kind 2 types a pick that is not a row number.
 */
static void test_web_pick(int kind)
{
	char home[] = "/tmp/game-lab.XXXXXX";
	char origin[64];
	char typed[80];
	char body[256];
	char hex[65];
	char req[2048];
	char what[64];
	uint8_t key[PROTO_TOKEN_BYTES];
	uint8_t msg[128];
	struct child child;
	struct captured cap;
	uint16_t http_port = 0;
	uint16_t game_port = 0;
	int http_l = -1;
	int game_l = -1;
	int list_fd = -1;
	int join_fd = -1;
	int game_fd = -1;
	int master = -1;
	int slave = -1;
	int started = 0;
	int finished = 0;
	size_t req_n = 0;
	size_t n = 0;
	const char *list = "id 4 name beta\nid 16 name alpha\nid 20 name gamma\n";
	const uint64_t account = 8;
	const uint64_t game = 16;
	char *av[8];

	with_home(home);
	if (home[0] == '\0')
		return;
	fill_key(key, 0x5a);
	put_hex(key, hex, 0);
	hex[64] = '\0';
	http_l = listen_local(&http_port);
	game_l = listen_local(&game_port);
	snprintf(what, sizeof what, "pick %d listen", kind);
	check(http_l >= 0 && game_l >= 0 && http_port != 80 && game_port != 80, what);
	if (http_l < 0 || game_l < 0 || open_pty(&master, &slave) != 0) {
		snprintf(what, sizeof what, "pick %d pty", kind);
		check(0, what);
		goto done;
	}
	snprintf(origin, sizeof origin, "http://127.0.0.1:%u", (unsigned)http_port);
	av[0] = game_bin;
	if (kind == 0) {
		av[1] = NULL;
	} else {
		av[1] = "--web";
		av[2] = origin;
		av[3] = "--username";
		av[4] = "alice";
		av[5] = "--password";
		av[6] = "a&b";
		av[7] = NULL;
	}
	setenv("GAME_HOME", home, 1);
	memset(&cap, 0, sizeof cap);
	if (start_child_in(av, &child, slave, -1) != 0) {
		snprintf(what, sizeof what, "pick %d start", kind);
		check(0, what);
		goto done;
	}
	started = 1;
	close(slave);
	slave = -1;
	if (kind == 0) {
		snprintf(typed, sizeof typed, "http://127.0.0.1:%u\n",
			 (unsigned)http_port);
		if (wait_prompt(child.err_fd, &cap, "origin: ") != 0 ||
		    write_fd_all(master, typed) != 0 ||
		    wait_prompt(child.err_fd, &cap, "username: ") != 0 ||
		    write_fd_all(master, "alice\n") != 0 ||
		    wait_prompt(child.err_fd, &cap, "password: ") != 0 ||
		    write_fd_all(master, "x\177a&b\n") != 0) {
			check(0, "pick prompts");
			goto done;
		}
	}
	if (serve_list(http_l, http_port, kind == 1 ? "" : list, &list_fd) != 0) {
		snprintf(what, sizeof what, "pick %d game list", kind);
		check(0, what);
		goto done;
	}
	if (kind == 1) {
		if (finish_child(&child, &cap, 2000) != 0)
			check(0, "pick empty child");
		finished = 1;
		check(cap.status == 1, "empty list exits 1");
		check(cap.out_n == 0, "empty list stdout");
		check(strcmp(cap.err, "client: no games\n") == 0, "empty list reason");
		check_hidden(&cap, "a&b");
		check_no_connect(http_l);
		check_no_connect(game_l);
		goto done;
	}
	if (wait_prompt(child.err_fd, &cap, "pick: ") != 0 ||
	    write_fd_all(master, kind == 0 ? "2\n" : "nope\n") != 0) {
		snprintf(what, sizeof what, "pick %d line", kind);
		check(0, what);
		goto done;
	}
	if (kind == 2) {
		if (finish_child(&child, &cap, 2000) != 0)
			check(0, "pick bad child");
		finished = 1;
		check(cap.status == 1, "bad pick exits 1");
		check(cap.out_n == 0, "bad pick stdout");
		check(strcmp(cap.err,
			     "1 id 4 name beta\n"
			     "2 id 16 name alpha\n"
			     "3 id 20 name gamma\n"
			     "pick: client: pick a game from the list\n") == 0,
		      "bad pick reason");
		check_hidden(&cap, "a&b");
		check_no_connect(http_l);
		check_no_connect(game_l);
		goto done;
	}
	if (wait_fd(http_l, POLLIN, 2000) <= 0) {
		check(0, "pick join timed out");
		goto done;
	}
	join_fd = accept(http_l, NULL, NULL);
	if (join_fd < 0) {
		check(0, "pick join accept");
		goto done;
	}
	check_http_closed(list_fd);
	if (read_http_request(join_fd, req, sizeof req, &req_n) != 0) {
		check(0, "pick read join");
		goto done;
	}
	check_join_request(req, http_port);
	snprintf(body, sizeof body, "key %s\nhost 127.0.0.1\nport %u\n", hex,
		 (unsigned)game_port);
	if (write_http(join_fd, 200, "OK", body) != 0) {
		check(0, "pick write join");
		goto done;
	}
	if (wait_fd(game_l, POLLIN, 2000) <= 0) {
		check(0, "pick game port timed out");
		goto done;
	}
	game_fd = accept(game_l, NULL, NULL);
	check(game_fd >= 0, "pick game accept");
	if (game_fd < 0)
		goto done;
	check_http_closed(join_fd);
	if (read_some(game_fd, msg,
		      sizeof(struct proto_frame) + sizeof(struct proto_login_key),
		      &n) != 0) {
		check(0, "pick read login");
		goto done;
	}
	check_login_frame(msg, n, key);
	write_hello(game_fd, account, game, 0);
	write_plains(game_fd, 1, 1, -1, -1, -1, NULL, 0);
	if (write_fd_all(master, "q\n") != 0)
		check(0, "pick quit");
	close(game_fd);
	game_fd = -1;
	if (finish_child(&child, &cap, 2000) != 0)
		check(0, "pick child");
	finished = 1;
	check(cap.status == 0, "pick hello exits 0");
	check_account_out(&cap, 1, "pick account line");
	check(strstr(cap.err, "origin: ") != NULL, "origin prompt");
	check(strstr(cap.err, "username: ") != NULL, "username prompt");
	check(strstr(cap.err, "password: *\b \b***\n") != NULL, "pick asterisks");
	check(strstr(cap.err,
		     "1 id 4 name beta\n"
		     "2 id 16 name alpha\n"
		     "3 id 20 name gamma\n"
		     "pick: ") != NULL, "pick menu");
	check(strstr(cap.err, "account 8\n") != NULL, "pick stderr account");
	check_hidden(&cap, "a&b");
	check_hidden(&cap, hex);
	check_session_file(home, account, key);
done:
	if (started && !finished)
		finish_child(&child, &cap, 200);
	if (game_fd >= 0)
		close(game_fd);
	if (join_fd >= 0)
		close(join_fd);
	if (list_fd >= 0)
		close(list_fd);
	if (http_l >= 0)
		close(http_l);
	if (game_l >= 0)
		close(game_l);
	if (slave >= 0)
		close(slave);
	if (master >= 0)
		close(master);
	unsetenv("GAME_HOME");
	remove_tree(home, account);
}

static int count_of(const char *hay, const char *needle)
{
	int n = 0;
	size_t len = strlen(needle);
	const char *p = hay;

	if (len == 0)
		return 0;
	while ((p = strstr(p, needle)) != NULL) {
		n++;
		p += len;
	}
	return n;
}

static void drain_fd(int fd)
{
	char buf[256];
	struct pollfd pfd;

	if (fd < 0)
		return;
	pfd.fd = fd;
	pfd.events = POLLIN;
	while (poll(&pfd, 1, 0) > 0) {
		if (read(fd, buf, sizeof buf) <= 0)
			break;
	}
}

/* Drain the pty until it stays quiet. A redraw that already
 * finished is still success.
 */
static void tty_settle(int master)
{
	int idle = 0;
	int i;

	for (i = 0; i < 50 && idle < 3; i++) {
		struct pollfd pfd;
		char buf[512];

		pfd.fd = master;
		pfd.events = POLLIN;
		pfd.revents = 0;
		if (poll(&pfd, 1, 20) > 0) {
			if (read(master, buf, sizeof buf) <= 0)
				return;
			idle = 0;
			continue;
		}
		idle++;
	}
}

/* Keep pty bytes until needle shows up. Escapes stay in the buffer. */
static int read_tty_text(int master, char *dst, size_t cap, const char *needle)
{
	size_t n = 0;
	int i;

	dst[0] = '\0';
	for (i = 0; i < 80; i++) {
		struct pollfd pfd;
		ssize_t got;

		if (strstr(dst, needle) != NULL)
			return 0;
		pfd.fd = master;
		pfd.events = POLLIN;
		pfd.revents = 0;
		if (poll(&pfd, 1, 50) <= 0)
			continue;
		if (n + 1 >= cap)
			return -1;
		got = read(master, dst + n, cap - 1 - n);
		if (got < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (got == 0)
			return -1;
		n += (size_t)got;
		dst[n] = '\0';
	}
	return strstr(dst, needle) == NULL ? -1 : 0;
}

/* The scan hold is painted on the pty. Wait until that paint
 * goes quiet so the input thread is past its first drain.
 */
static int wait_tty(int master)
{
	int saw = 0;
	int idle = 0;
	int i;

	for (i = 0; i < 100; i++) {
		struct pollfd pfd;
		char buf[512];

		pfd.fd = master;
		pfd.events = POLLIN;
		pfd.revents = 0;
		if (poll(&pfd, 1, 20) > 0) {
			if (read(master, buf, sizeof buf) > 0)
				saw = 1;
			idle = 0;
			continue;
		}
		if (!saw)
			continue;
		if (++idle >= 3)
			return 0;
	}
	return -1;
}

static int wait_marks(int err_fd, int master, struct captured *cap, int want)
{
	int i;

	for (i = 0; i < 40; i++) {
		drain_fd(master);
		if (count_of(cap->err, "> ") >= want)
			return 0;
		if (pull_err(err_fd, cap) != 0)
			return -1;
	}
	return -1;
}

/* Stdout is the text map. Read what the child has already flushed. */
static void drain_out(int fd, char *dst, size_t cap, size_t *n)
{
	for (;;) {
		struct pollfd pfd;
		ssize_t got;

		if (*n + 1 >= cap)
			return;
		pfd.fd = fd;
		pfd.events = POLLIN;
		pfd.revents = 0;
		if (poll(&pfd, 1, 40) <= 0)
			return;
		got = read(fd, dst + *n, cap - 1 - *n);
		if (got < 0) {
			if (errno == EINTR)
				continue;
			return;
		}
		if (got == 0)
			return;
		*n += (size_t)got;
		dst[*n] = '\0';
	}
}

static int socket_quiet(int fd)
{
	uint8_t sink;
	ssize_t got;

	got = recv(fd, &sink, 1, MSG_DONTWAIT);
	if (got < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
		return 1;
	return 0;
}

/* Read stderr until it stays idle, so a later prompt is new. */
static int settle_err(int fd, struct captured *cap)
{
	for (;;) {
		struct pollfd pfd;
		ssize_t got;
		int rc;

		pfd.fd = fd;
		pfd.events = POLLIN;
		pfd.revents = 0;
		rc = poll(&pfd, 1, 150);
		if (rc == 0)
			return 0;
		if (rc < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (cap->err_n + 1 >= sizeof cap->err)
			return -1;
		got = read(fd, cap->err + cap->err_n, sizeof cap->err - 1 - cap->err_n);
		if (got < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (got == 0)
			return -1;
		cap->err_n += (size_t)got;
		cap->err[cap->err_n] = '\0';
	}
}

/* Keys that are not afforded must not become a command. Give the
 * input thread time to read them before checking the socket.
 */
static int stayed_quiet(int fd, int ms)
{
	int waited = 0;

	while (waited < ms) {
		if (!socket_quiet(fd))
			return 0;
		poll(NULL, 0, 20);
		waited += 20;
	}
	return socket_quiet(fd);
}

static void check_transcript(const struct captured *cap, const char *body,
			     const char *what)
{
	char expect[2048];
	int n;

	n = snprintf(expect, sizeof expect, "account 8 game 16\n%s", body);
	if (n < 0 || (size_t)n >= sizeof expect || strcmp(cap->out, expect) != 0) {
		fprintf(stderr, "got (%zu):\n%s\nwant:\n%s\n", cap->out_n, cap->out,
			expect);
		check(0, what);
		return;
	}
	check(1, what);
}

static void fill_delta_head(struct proto_view_delta *delta, uint64_t generation,
			    uint64_t sim_tick, uint64_t base, uint64_t world,
			    uint64_t agent_version)
{
	memset(delta, 0, sizeof *delta);
	delta->generation = generation;
	delta->op_count = 1;
	delta->ruleset_id = 6;
	delta->sim_tick = sim_tick;
	delta->base_world_version = base;
	delta->world_version = world;
	delta->agent_version = agent_version;
}

/* The window follows the delta header on a ruleset6 frame. */
static size_t put_delta(uint8_t *payload, const struct proto_view_delta *delta)
{
	struct proto_view6_window win;

	memset(&win, 0, sizeof win);
	memcpy(payload, delta, sizeof *delta);
	memcpy(payload + sizeof *delta, &win, sizeof win);
	return sizeof *delta + sizeof win;
}

static void write_object_replace(int fd, uint64_t generation, uint64_t sim_tick,
				 uint64_t base, uint64_t world, uint64_t agent_version,
				 const struct proto_map_object *obj)
{
	uint8_t payload[sizeof(struct proto_view_delta) + sizeof(struct proto_view6_window) +
			sizeof(struct proto_delta_op) + sizeof(struct proto_map_object) + 4u];
	struct proto_view_delta delta;
	struct proto_delta_op op;
	uint16_t name_len = 0;
	uint16_t name_reserved = 0;
	size_t n = 0;

	memset(payload, 0, sizeof payload);
	fill_delta_head(&delta, generation, sim_tick, base, world, agent_version);
	memset(&op, 0, sizeof op);
	op.code = (uint16_t)PROTO_DELTA_OBJECT_REPLACE;
	op.nbytes = (uint32_t)(sizeof *obj + 4u);
	n = put_delta(payload, &delta);
	memcpy(payload + n, &op, sizeof op);
	n += sizeof op;
	memcpy(payload + n, obj, sizeof *obj);
	n += sizeof *obj;
	memcpy(payload + n, &name_len, sizeof name_len);
	n += sizeof name_len;
	memcpy(payload + n, &name_reserved, sizeof name_reserved);
	n += sizeof name_reserved;
	write_view_msg(fd, (uint16_t)PROTO_VIEW_DELTA, PROTO_VIEW_MAGIC, payload, n);
}

static void write_object_remove(int fd, uint64_t generation, uint64_t sim_tick,
				uint64_t base, uint64_t world, uint64_t agent_version,
				uint64_t object_id)
{
	uint8_t payload[sizeof(struct proto_view_delta) + sizeof(struct proto_view6_window) +
			sizeof(struct proto_delta_op) + sizeof object_id];
	struct proto_view_delta delta;
	struct proto_delta_op op;
	size_t n = 0;

	memset(payload, 0, sizeof payload);
	fill_delta_head(&delta, generation, sim_tick, base, world, agent_version);
	memset(&op, 0, sizeof op);
	op.code = (uint16_t)PROTO_DELTA_OBJECT_REMOVE;
	op.nbytes = (uint32_t)sizeof object_id;
	n = put_delta(payload, &delta);
	memcpy(payload + n, &op, sizeof op);
	n += sizeof op;
	memcpy(payload + n, &object_id, sizeof object_id);
	n += sizeof object_id;
	write_view_msg(fd, (uint16_t)PROTO_VIEW_DELTA, PROTO_VIEW_MAGIC, payload, n);
}

static void write_empty_delta(int fd, uint64_t generation)
{
	struct proto_view_delta delta;
	uint8_t payload[sizeof delta + sizeof(struct proto_view6_window)];

	fill_delta_head(&delta, generation, generation, 0, 0, 0);
	delta.op_count = 0;
	memset(payload, 0, sizeof payload);
	put_delta(payload, &delta);
	write_view_msg(fd, (uint16_t)PROTO_VIEW_DELTA, PROTO_VIEW_MAGIC, payload, sizeof payload);
}

static void write_afford_add(int fd, uint64_t generation, uint64_t sim_tick,
			     uint64_t base, uint64_t world, uint64_t agent_version,
			     uint64_t actor, uint16_t action,
			     const struct proto_afford_target *target)
{
	uint8_t payload[sizeof(struct proto_view_delta) + sizeof(struct proto_view6_window) +
			sizeof(struct proto_delta_op) + 16u + sizeof(struct proto_afford_target)];
	struct proto_view_delta delta;
	struct proto_delta_op op;
	uint16_t target_count = 1;
	uint32_t reserved = 0;
	size_t n = 0;

	memset(payload, 0, sizeof payload);
	fill_delta_head(&delta, generation, sim_tick, base, world, agent_version);
	memset(&op, 0, sizeof op);
	op.code = (uint16_t)PROTO_DELTA_AFFORD_ADD;
	op.nbytes = 16u + (uint32_t)sizeof *target;
	n = put_delta(payload, &delta);
	memcpy(payload + n, &op, sizeof op);
	n += sizeof op;
	memcpy(payload + n, &actor, sizeof actor);
	n += sizeof actor;
	memcpy(payload + n, &action, sizeof action);
	n += sizeof action;
	memcpy(payload + n, &target_count, sizeof target_count);
	n += sizeof target_count;
	memcpy(payload + n, &reserved, sizeof reserved);
	n += sizeof reserved;
	memcpy(payload + n, target, sizeof *target);
	n += sizeof *target;
	write_view_msg(fd, (uint16_t)PROTO_VIEW_DELTA, PROTO_VIEW_MAGIC, payload, n);
}

static void write_object_replace_name(int fd, uint64_t generation, uint64_t sim_tick,
				      uint64_t base, uint64_t world, uint64_t agent_version,
				      const struct proto_map_object *obj, const char *name)
{
	uint8_t payload[sizeof(struct proto_view_delta) + sizeof(struct proto_view6_window) +
			sizeof(struct proto_delta_op) + sizeof(struct proto_map_object) + 4u +
			PROTO_MAP6_NAME_MAX + 4u];
	struct proto_view_delta delta;
	struct proto_delta_op op;
	uint16_t name_len = 0;
	uint16_t name_reserved = 0;
	uint32_t pad = 0;
	size_t pad_n;
	size_t n = 0;

	if (name != NULL)
		name_len = (uint16_t)strlen(name);
	pad_n = (4u - ((size_t)name_len % 4u)) % 4u;
	memset(payload, 0, sizeof payload);
	fill_delta_head(&delta, generation, sim_tick, base, world, agent_version);
	memset(&op, 0, sizeof op);
	op.code = (uint16_t)PROTO_DELTA_OBJECT_REPLACE;
	op.nbytes = (uint32_t)(sizeof *obj + 4u + name_len + pad_n);
	n = put_delta(payload, &delta);
	memcpy(payload + n, &op, sizeof op);
	n += sizeof op;
	memcpy(payload + n, obj, sizeof *obj);
	n += sizeof *obj;
	memcpy(payload + n, &name_len, sizeof name_len);
	n += sizeof name_len;
	memcpy(payload + n, &name_reserved, sizeof name_reserved);
	n += sizeof name_reserved;
	if (name_len != 0) {
		memcpy(payload + n, name, name_len);
		n += name_len;
	}
	if (pad_n != 0) {
		memcpy(payload + n, &pad, pad_n);
		n += pad_n;
	}
	write_view_msg(fd, (uint16_t)PROTO_VIEW_DELTA, PROTO_VIEW_MAGIC, payload, n);
}

/* Bottom row of a plains grid. Account 8 is 8. A deer is d.
 * A negative column omits that glyph. 8 is drawn over the deer.
 */
static void y0_row(char *row, int hx, int deer)
{
	int x;

	for (x = 0; x < 9; x++)
		row[x] = ',';
	if (deer >= 0 && deer < 9)
		row[deer] = 'd';
	if (hx >= 0 && hx < 9)
		row[hx] = '8';
	row[9] = '\n';
	row[10] = '\0';
}

static int take_request_full(int fd, const char *what)
{
	struct proto_frame req;
	uint8_t buf[sizeof req];
	size_t got = 0;

	if (read_some(fd, buf, sizeof buf, &got) != 0) {
		check(0, what);
		return -1;
	}
	memcpy(&req, buf, sizeof req);
	check(req.magic == PROTO_VIEW_MAGIC && req.version == (uint16_t)PROTO_LAYOUT_VERSION &&
		      req.type == (uint16_t)PROTO_VIEW_REQUEST_FULL && req.nbytes == 0 &&
		      req.reserved == 0,
	      what);
	return 0;
}

/* Every play kind is a ruleset6 plains grid, except kind 9, which
 * is the water and harvest picture. 0 plays w, B, h, j, and an
 * up arrow while no command is waiting, then d, w, and q.
 * Keys that are not afforded send nothing and do not
 * redraw. A newer generation redraws the map. 1 is NOT_ALLOWED,
 * then q. 2 sends d and gets silence, then q. 3 is a pushed
 * generation with no command. 4 repeats generation 1, which is
 * ignored, then applies generation 2. 5 is QUEUE_FULL, which ends
 * the view. 6 moves the body and leaves the scenery where it is.
 * The sample binds SAY to ENTER, so a newline opens that line
 * and the next keys are text. These strings omit that newline
 * except where Enter is the command. 9: r, A, and j send nothing,
 * a into water is rejected, h harvests the published deer, and
 * the glyph stays on its cell. The affordance lines name the four
 * destinations and the deer. The next snapshot lists the hall and
 * two carried items. w, h, and a digit past the pack send nothing.
 * Digit 2 selects the second item and redraws. j deposits that
 * item id. The following snapshot keeps both items. Full and not
 * afforded stay in the result block. A chat frame from account 42
 * named Ada is printed as "Ada: hello". Enter, hello, Enter sends
 * that text to world, the starting scope, with display name bob.
 * /team go sends "go" as team and leaves that scope. A later line
 * is team again. /whisper bob hi carries the display name bob and
 * leaves the account for communication to fill. /world hi sends
 * "hi" to world without a leading Enter. /nope sends nothing and
 * notes "unknown slash command".
 * 10 binds kick to F5. The function key sends nothing. Up and
 * Enter then send kick for the cell above the player. 11 has two
 * deer. h sends nothing. Up and Enter send harvest for that cell.
 * 19 binds trace mode to F1 and trace target to F2. The first
 * snapshot is paused and lists both. F1 alone sends nothing.
 * F1, a digit 0, 1, or 2, and Enter send trace mode with x 0,
 * y 0, and that value. F1 and 3, F1 and Enter, and F2 and 0
 * send nothing. F2 and 1001 send trace target. A later snapshot
 * that omits both, then F1 and 1 and Enter, sends nothing.
 * 20 is a game master. The config still binds create to c and
 * terrain to t. Those keys send nothing. :create 51 opens the
 * cursor and sends nothing. Enter sends create for the player
 * cell, designation 51. :terrain 3 does the same for terrain.
 * :spawn notes "bad gm command" and sends nothing.
 * :terrain 9 notes "terrain 9 unknown" and sends nothing.
 * :spawn 50 opens the cursor and sends nothing. Enter sends
 * action 26, target 50, at the player cell. :spawn 90 then
 * Enter sends target 90. :spawn 50 103 is a bad line.
 * :spawn 50 103 103 sends action 26 at that world cell and
 * does not open the cursor. Create and terrain do the same.
 * :terrain 9 8 8 notes "terrain 9 unknown". :death opens the
 * cursor. Enter sends death at the player cell. :death 108 108
 * sends death there. Kick, destroy, and scan send the same
 * way with coordinates. A spawn result prints "spawn ok 50 1012".
 * A create result prints "create ok 51 1014". A refused spawn
 * prints no number. Birth prints "birth ok 40 4 1013". Kick and
 * destroy print the account when the row has one.
 * 21 sends a delta whose base is not the snapshot world_version.
 * The client asks for one full snapshot and leaves the player
 * on the snapshot cell. 22 applies a matching move and a matching
 * deer removal. A remove of an id that is not in the window is
 * ignored and does not ask for a snapshot. A stale base asks for
 * one full snapshot and leaves the map as it was. d still moves.
 * 23 omits the scan bind. The default fills i. i and up send
 * nothing. Enter sends scan for the cell above the player.
 * 24 puts stdout on the pty so the scan hold stays up. A text
 * frame, then w, sends nothing. The next w moves. A second text
 * frame and an up arrow send nothing. The next w moves.
 * 25 binds w to i and omits scan. i sends w at once.
 * 26 sends a delta before any snapshot. The client asks for one
 * full snapshot and draws only the snapshot that follows.
 * 27 affords only east, then a harvest add for another actor,
 * which does not arm h. A harvest add for this account does,
 * and h sends harvest for the deer.
 * 28 replaces the deer with the name deer, then removes it.
 * The harvest label follows the name and drops it with the object.
 * 33 is a game master. :desire with compulsion 9 notes
 * "bad gm command" and sends nothing. :desire 1001 2 go harvest near
 * sends PROTO_VIEW_DESIRE for actor 1001. A kind-9 inspect is
 * consumed. The next inspect is "inspect 1 go b.y".
 * 34 is a game master. :inspect with kind 9 notes
 * "bad gm command" and sends nothing. :inspect 1001 0 token1
 * sends PROTO_VIEW_INSPECT_REQUEST for actor 1001.
 * 35 is a pipe. An account frame with team_map 1 and the name
 * wolves is accepted. Stdout has results and does not contain
 * wolves. 36 draws curses on the pty. The top bar contains
 * [wolves] after alice. 37 sends team_len 3 in an 8-byte body
 * and no snapshot. The client exits with view failed.
 * 38 is a carried player. The snapshot omits the player and is
 * centered on a hall. The hall's plains row is on the screen.
 * 39 is a pipe. The first snapshot is paused, the player is at
 * (1,0), and no move is listed. d sends nothing and the column
 * stays none.
 * 40 lists one living neighbor. f sends attack for that body.
 * The next snapshot lists two. f arms the cursor, and Enter on
 * the northern body sends that id. A corpse is not a line. The next snapshot is not paused. d sends east.
 */
static void test_play(int kind)
{
	char home[] = "/tmp/game-lab.XXXXXX";
	char origin[64];
	char body[256];
	char hex[65];
	char req[2048];
	char transcript[4096];
	uint8_t key[PROTO_TOKEN_BYTES];
	uint8_t msg[128];
	uint8_t cmd[sizeof(struct proto_frame) + sizeof(struct proto_view_command)];
	struct child child;
	struct captured cap;
	uint16_t http_port = 0;
	uint16_t game_port = 0;
	uint16_t east_only[1];
	uint16_t north_only[1];
	int http_l = -1;
	int game_l = -1;
	int list_fd = -1;
	int http_fd = -1;
	int game_fd = -1;
	int master = -1;
	int slave = -1;
	int started = 0;
	int finished = 0;
	int marks = 1;
	size_t req_n = 0;
	size_t n = 0;
	size_t cmd_n = 0;
	const uint64_t account = 8;
	const uint64_t game = 16;
	char conf_path[] = "/tmp/client-aim-XXXXXX";
	int conf_made = 0;
	char *av[10];

	east_only[0] = (uint16_t)PROTO_ACTION_D;
	north_only[0] = (uint16_t)PROTO_ACTION_W;
	with_home(home);
	if (home[0] == '\0')
		return;
	fill_key(key, 0x5a);
	put_hex(key, hex, 0);
	hex[64] = '\0';
	http_l = listen_local(&http_port);
	game_l = listen_local(&game_port);
	check(http_l >= 0 && game_l >= 0 && http_port != 80 && game_port != 80,
	      "play listen");
	if (http_l < 0 || game_l < 0 || open_pty(&master, &slave) != 0) {
		check(0, "play pty");
		goto done;
	}
	snprintf(body, sizeof body, "key %s\nhost 127.0.0.1\nport %u\n", hex,
		 (unsigned)game_port);
	snprintf(origin, sizeof origin, "http://127.0.0.1:%u", (unsigned)http_port);
	av[0] = game_bin;
	av[1] = "--web";
	av[2] = origin;
	av[3] = "--username";
	av[4] = "alice";
	av[5] = "--password";
	av[6] = "a&b";
	av[7] = "--game";
	av[8] = "alpha";
	av[9] = NULL;
	setenv("GAME_HOME", home, 1);
	if (kind == 10 || kind == 19 || kind == 20 || kind == 23 || kind == 24 ||
	    kind == 25) {
		const char *conf = kind == 10
			? "PROTO_ACTION_W=w\n"
			  "PROTO_ACTION_A=a\n"
			  "PROTO_ACTION_S=s\n"
			  "PROTO_ACTION_D=d\n"
			  "PROTO_ACTION_HARVEST=h\n"
			  "PROTO_ACTION_DEPOSIT=j\n"
			  "QUIT=q\n"
			  "PROTO_ACTION_KICK=F5\n"
			  "SAY=m\n"
			: kind == 19
			? "PROTO_ACTION_W=w\n"
			  "PROTO_ACTION_A=a\n"
			  "PROTO_ACTION_S=s\n"
			  "PROTO_ACTION_D=d\n"
			  "PROTO_ACTION_HARVEST=h\n"
			  "PROTO_ACTION_DEPOSIT=j\n"
			  "QUIT=q\n"
			  "PROTO_ACTION_TRACE_MODE=F1\n"
			  "PROTO_ACTION_TRACE_TARGET=F2\n"
			  "SAY=m\n"
			: kind == 20
			? "PROTO_ACTION_W=w\n"
			  "PROTO_ACTION_A=a\n"
			  "PROTO_ACTION_S=s\n"
			  "PROTO_ACTION_D=d\n"
			  "PROTO_ACTION_HARVEST=h\n"
			  "PROTO_ACTION_DEPOSIT=j\n"
			  "QUIT=q\n"
			  "PROTO_ACTION_CREATE=c\n"
			  "PROTO_ACTION_MODIFY_TERRAIN=t\n"
			  "SAY=m\n"
			: kind == 25
			? "PROTO_ACTION_W=i\n"
			  "PROTO_ACTION_A=a\n"
			  "PROTO_ACTION_S=s\n"
			  "PROTO_ACTION_D=d\n"
			  "PROTO_ACTION_HARVEST=h\n"
			  "PROTO_ACTION_DEPOSIT=j\n"
			  "QUIT=q\n"
			  "SAY=m\n"
			: "PROTO_ACTION_W=w\n"
			  "PROTO_ACTION_A=a\n"
			  "PROTO_ACTION_S=s\n"
			  "PROTO_ACTION_D=d\n"
			  "PROTO_ACTION_HARVEST=h\n"
			  "PROTO_ACTION_DEPOSIT=j\n"
			  "QUIT=q\n"
			  "SAY=m\n";
		int cfd = mkstemp(conf_path);
		ssize_t wrote;

		if (cfd < 0) {
			check(0, "aim config");
			goto done;
		}
		wrote = write(cfd, conf, strlen(conf));
		if (wrote < 0 || (size_t)wrote != strlen(conf)) {
			close(cfd);
			unlink(conf_path);
			check(0, "aim config write");
			goto done;
		}
		if (close(cfd) != 0) {
			unlink(conf_path);
			check(0, "aim config write");
			goto done;
		}
		setenv("CLIENT_CONFIG", conf_path, 1);
		conf_made = 1;
	}
	memset(&cap, 0, sizeof cap);
	if (kind == 24 || kind == 36 || kind == 38) {
		struct winsize ws;

		memset(&ws, 0, sizeof ws);
		ws.ws_row = 24;
		ws.ws_col = 80;
		if (ioctl(slave, TIOCSWINSZ, &ws) != 0) {
			check(0, "play scan window");
			goto done;
		}
		setenv("TERM", "xterm", 1);
	}
	if (start_child_in(av, &child, slave,
			   (kind == 24 || kind == 36 || kind == 38) ? slave : -1) != 0) {
		check(0, "play start");
		goto done;
	}
	started = 1;
	close(slave);
	slave = -1;
	if (serve_list(http_l, http_port, "id 16 name alpha\n", &list_fd) != 0) {
		check(0, "play game list");
		goto done;
	}
	if (wait_fd(http_l, POLLIN, 2000) <= 0) {
		check(0, "play accept timed out");
		goto done;
	}
	http_fd = accept(http_l, NULL, NULL);
	if (http_fd < 0 ||
	    read_http_request(http_fd, req, sizeof req, &req_n) != 0) {
		check(0, "play read request");
		goto done;
	}
	check_http_closed(list_fd);
	check_join_request(req, http_port);
	if (write_http(http_fd, 200, "OK", body) != 0) {
		check(0, "play write join");
		goto done;
	}
	if (wait_fd(game_l, POLLIN, 2000) <= 0) {
		check(0, "play game port timed out");
		goto done;
	}
	game_fd = accept(game_l, NULL, NULL);
	check(game_fd >= 0, "play game accept");
	if (game_fd < 0)
		goto done;
	check_http_closed(http_fd);
	if (read_some(game_fd, msg,
		      sizeof(struct proto_frame) + sizeof(struct proto_login_key),
		      &n) != 0) {
		check(0, "play read login");
		goto done;
	}
	check_login_frame(msg, n, key);
	if (kind == 9)
		write_hello_named(game_fd, account, game, "bob");
	else if (kind == 20 || kind == 33 || kind == 34)
		write_hello_kind(game_fd, account, game, 0,
				 (uint16_t)PROTO_ACCOUNT_GAME_MASTER);
	else
		write_hello(game_fd, account, game, 0);
	if (kind == 35 || kind == 36)
		write_account(game_fd, 1, "wolves", 0);
	if (kind == 38)
		write_account(game_fd, 1, NULL, 0);
	if (kind == 37) {
		write_account(game_fd, 0, "wol", 1);
		if (finish_child(&child, &cap, 2000) != 0)
			check(0, "team account child");
		finished = 1;
		check(cap.status != 0, "team account exits");
		check(strstr(cap.err, "client: view failed\n") != NULL, "team account refused");
		goto done;
	}
	if (kind == 6) {
		write_plains(game_fd, 1, 1, 0, 0, 0, east_only, 1);
	} else if (kind == 9) {
		struct proto_map_object objs[2];
		uint32_t terrain[9][9];
		uint16_t ids[5];
		uint64_t name_id;
		const char *name_text;

		ids[0] = (uint16_t)PROTO_ACTION_W;
		ids[1] = (uint16_t)PROTO_ACTION_A;
		ids[2] = (uint16_t)PROTO_ACTION_S;
		ids[3] = (uint16_t)PROTO_ACTION_D;
		ids[4] = (uint16_t)PROTO_ACTION_HARVEST;
		fill_plains(terrain);
		terrain[0][0] = PROTO_TERRAIN_WATER;
		terrain[0][2] = PROTO_TERRAIN_MOUNTAIN;
		put_entity(&objs[0], 1, 1, 0, 51);
		put_entity(&objs[1], PROTO_PLAYER_OBJECT_BASE + account, 1, 0, 30);
		name_id = 1;
		name_text = "deer";
		write_ruleset6(game_fd, 1, 7, terrain, objs, 2, ids, 5, &name_id,
			       &name_text, 1, NULL, 0, 0);
	} else if (kind == 10) {
		uint16_t ids[1];

		ids[0] = (uint16_t)PROTO_ACTION_KICK;
		write_plains(game_fd, 1, 1, 1, 0, -1, ids, 1);
	} else if (kind == 19) {
		struct proto_map_object objs[1];
		uint32_t terrain[9][9];
		uint16_t ids[2];

		fill_plains(terrain);
		put_entity(&objs[0], PROTO_PLAYER_OBJECT_BASE + account, 1, 0, 30);
		ids[0] = (uint16_t)PROTO_ACTION_TRACE_MODE;
		ids[1] = (uint16_t)PROTO_ACTION_TRACE_TARGET;
		write_ruleset6(game_fd, 1, 1, terrain, objs, 1, ids, 2, NULL, NULL, 0,
			       NULL, 0, (uint32_t)PROTO_VIEW_PAUSED);
	} else if (kind == 20 || kind == 33 || kind == 34) {
		uint16_t ids[1];

		ids[0] = (uint16_t)PROTO_ACTION_W;
		write_plains(game_fd, 1, 1, 3, 4, -1, ids, 1);
	} else if (kind == 23) {
		uint16_t ids[1];

		ids[0] = (uint16_t)PROTO_ACTION_SCAN;
		write_plains(game_fd, 1, 1, 1, 0, -1, ids, 1);
	} else if (kind == 24 || kind == 25) {
		uint16_t ids[2];

		ids[0] = (uint16_t)PROTO_ACTION_W;
		ids[1] = (uint16_t)PROTO_ACTION_SCAN;
		write_plains(game_fd, 1, 1, 1, 0, -1, ids, 2);
	} else if (kind == 11) {
		struct proto_map_object objs[3];
		uint32_t terrain[9][9];
		uint16_t ids[1];

		fill_plains(terrain);
		put_entity(&objs[0], 1, 1, 0, 51);
		put_entity(&objs[1], 2, 1, 1, 51);
		put_entity(&objs[2], PROTO_PLAYER_OBJECT_BASE + account, 1, 0, 30);
		ids[0] = (uint16_t)PROTO_ACTION_HARVEST;
		write_ruleset6(game_fd, 1, 1, terrain, objs, 3, ids, 1, NULL, NULL, 0,
			       NULL, 0, 0);
	} else if (kind == 22) {
		struct proto_map_object objs[2];
		uint32_t terrain[9][9];

		fill_plains(terrain);
		put_entity(&objs[0], 1, 4, 0, 51);
		put_entity(&objs[1], PROTO_PLAYER_OBJECT_BASE + account, 1, 0, 30);
		write_ruleset6(game_fd, 1, 1, terrain, objs, 2, east_only, 1, NULL, NULL, 0,
			       NULL, 0, 0);
	} else if (kind == 26) {
		write_empty_delta(game_fd, 1);
	} else if (kind == 27) {
		struct proto_map_object objs[2];
		uint32_t terrain[9][9];

		fill_plains(terrain);
		put_entity(&objs[0], 1, 4, 0, 51);
		put_entity(&objs[1], PROTO_PLAYER_OBJECT_BASE + account, 1, 0, 30);
		write_ruleset6(game_fd, 1, 1, terrain, objs, 2, east_only, 1, NULL, NULL, 0,
			       NULL, 0, 0);
	} else if (kind == 28) {
		struct proto_map_object objs[2];
		uint32_t terrain[9][9];
		uint16_t ids[2];

		fill_plains(terrain);
		put_entity(&objs[0], 1, 4, 0, 51);
		put_entity(&objs[1], PROTO_PLAYER_OBJECT_BASE + account, 1, 0, 30);
		ids[0] = (uint16_t)PROTO_ACTION_D;
		ids[1] = (uint16_t)PROTO_ACTION_HARVEST;
		write_ruleset6(game_fd, 1, 1, terrain, objs, 2, ids, 2, NULL, NULL, 0,
			       NULL, 0, 0);
	} else if (kind == 29) {
		write_plains_bundle(game_fd, account, 1, 1, 0, east_only, 1);
	} else if (kind == 30) {
		write_bad_bundle(game_fd, 1);
	} else if (kind == 38) {
		if (write_carried_belief(game_fd) != 0)
			goto done;
	} else if (kind == 39) {
		struct proto_map_object objs[1];
		uint32_t terrain[9][9];

		fill_plains(terrain);
		put_entity(&objs[0], PROTO_PLAYER_OBJECT_BASE + account, 1, 0, 30);
		write_ruleset6(game_fd, 1, 1, terrain, objs, 1, NULL, 0, NULL, NULL, 0, NULL, 0,
			       (uint32_t)PROTO_VIEW_PAUSED);
	} else if (kind == 40) {
		struct proto_map_object objs[4];
		uint32_t terrain[9][9];
		uint16_t ids[1];

		fill_plains(terrain);
		put_entity(&objs[0], PROTO_PLAYER_OBJECT_BASE + account, 1, 0, 30);
		objs[0].agent_mark = 1;
		put_entity(&objs[1], 7, 2, 0, 50);
		objs[1].agent_mark = 1;
		put_entity(&objs[2], 9, 0, 0, 51);
		put_entity(&objs[3], 20, 0, 1, 20);
		ids[0] = (uint16_t)PROTO_ACTION_ATTACK;
		write_ruleset6(game_fd, 1, 1, terrain, objs, 4, ids, 1, NULL, NULL, 0, NULL, 0, 0);
	} else {
		write_plains(game_fd, 1, 1, 1, 0, -1, east_only, 1);
	}
	if (kind == 30) {
		if (finish_child(&child, &cap, 2000) != 0)
			check(0, "bundle count child");
		finished = 1;
		check(cap.status != 0, "bundle count exits");
		check(strstr(cap.err, "client: view failed\n") != NULL, "bundle count refused");
		goto done;
	}
	if (kind == 26) {
		if (take_request_full(game_fd,
				      "play delta before snapshot asks for a full snapshot") != 0 ||
		    !socket_quiet(game_fd)) {
			check(0, "play delta before snapshot");
			goto done;
		}
		write_plains(game_fd, 1, 1, 1, 0, -1, east_only, 1);
	}
	if (kind == 35) {
		uint8_t sink;
		ssize_t closed;

		if (wait_marks(child.err_fd, master, &cap, marks) != 0 ||
		    write_fd_all(master, "q\n") != 0) {
			check(0, "team pipe quit");
			goto done;
		}
		if (wait_fd(game_fd, POLLIN, 2000) <= 0)
			check(0, "team pipe client did not close");
		else {
			closed = recv(game_fd, &sink, 1, 0);
			check(closed == 0, "team pipe closed");
		}
		if (finish_child(&child, &cap, 2000) != 0)
			check(0, "team pipe child");
		finished = 1;
		check(cap.status == 0, "team pipe exits 0");
		check(strstr(cap.err, "client: view failed\n") == NULL, "team pipe stays up");
		check(strstr(cap.out, "results\n") != NULL, "team pipe prints results");
		check(strstr(cap.out, "wolves") == NULL, "team pipe hides the name");
		goto done;
	}
	if (kind == 36) {
		char screen[16384];
		uint8_t sink;
		ssize_t closed;

		if (read_tty_text(master, screen, sizeof screen, "[wolves]") != 0) {
			check(0, "team name on the bar");
			goto done;
		}
		check(strstr(screen, "alice [wolves]") != NULL, "team name after the user");
		if (write_fd_all(master, "q\n") != 0) {
			check(0, "team bar quit");
			goto done;
		}
		if (wait_fd(game_fd, POLLIN, 2000) <= 0)
			check(0, "team bar client did not close");
		else {
			closed = recv(game_fd, &sink, 1, 0);
			check(closed == 0, "team bar closed");
		}
		drain_fd(master);
		if (finish_child(&child, &cap, 2000) != 0)
			check(0, "team bar child");
		finished = 1;
		check(cap.status == 0, "team bar exits 0");
		check(strstr(cap.err, "client: view failed\n") == NULL, "team bar stays up");
		goto done;
	}
	if (kind == 38) {
		char screen[16384];
		uint8_t sink;
		ssize_t closed;

		if (read_tty_text(master, screen, sizeof screen, ",,,,#,,,,") != 0) {
			check(0, "carried hall on screen");
			goto done;
		}
		if (write_fd_all(master, "q\n") != 0) {
			check(0, "carried hall quit");
			goto done;
		}
		if (wait_fd(game_fd, POLLIN, 2000) <= 0)
			check(0, "carried hall client did not close");
		else {
			closed = recv(game_fd, &sink, 1, 0);
			check(closed == 0, "carried hall closed");
		}
		drain_fd(master);
		if (finish_child(&child, &cap, 2000) != 0)
			check(0, "carried hall child");
		finished = 1;
		check(cap.status == 0, "carried hall exits 0");
		check(strstr(cap.err, "client: view failed\n") == NULL, "carried hall stays up");
		check(strstr(cap.err, "belief map load failed\n") == NULL,
		      "carried hall image loads");
		goto done;
	}
	if (kind == 24) {
		if (wait_tty(master) != 0) {
			check(0, "play scan screen");
			goto done;
		}
	} else if (wait_marks(child.err_fd, master, &cap, marks) != 0) {
		check(0, "play first prompt");
		goto done;
	}
	if (kind == 40) {
		struct proto_map_object objs[4];
		uint32_t terrain[9][9];
		uint16_t ids[1];
		uint8_t sink;
		ssize_t closed;

		if (write_fd_all(master, "f") != 0 ||
		    read_some(game_fd, cmd, sizeof cmd, &cmd_n) != 0) {
			check(0, "play attack one");
			goto done;
		}
		check_command(cmd, cmd_n, account, (uint16_t)PROTO_ACTION_ATTACK, 7);
		fill_plains(terrain);
		put_entity(&objs[0], PROTO_PLAYER_OBJECT_BASE + account, 1, 0, 30);
		objs[0].agent_mark = 1;
		put_entity(&objs[1], 7, 1, 1, 50);
		objs[1].agent_mark = 1;
		put_entity(&objs[2], 8, 2, 0, 40);
		objs[2].agent_mark = 1;
		put_entity(&objs[3], 9, 0, 0, 51);
		ids[0] = (uint16_t)PROTO_ACTION_ATTACK;
		write_ruleset6(game_fd, 2, 2, terrain, objs, 4, ids, 1, NULL, NULL, 0, NULL, 0, 0);
		if (wait_marks(child.err_fd, master, &cap, ++marks) != 0 ||
		    write_fd_all(master, "f") != 0 || !stayed_quiet(game_fd, 120) ||
		    write_fd_all(master, "\033[A") != 0 || !stayed_quiet(game_fd, 120) ||
		    write_fd_all(master, "\n") != 0 ||
		    read_some(game_fd, cmd, sizeof cmd, &cmd_n) != 0) {
			check(0, "play attack aim");
			goto done;
		}
		check_aimed(cmd, cmd_n, account, (uint16_t)PROTO_ACTION_ATTACK, 1, 1, 7);
		if (write_fd_all(master, "q\n") != 0) {
			check(0, "play attack quit");
			goto done;
		}
		if (wait_fd(game_fd, POLLIN, 2000) <= 0)
			check(0, "play attack client did not close");
		else {
			closed = recv(game_fd, &sink, 1, 0);
			check(closed == 0, "play attack closed");
		}
		if (finish_child(&child, &cap, 2000) != 0)
			check(0, "play attack child");
		finished = 1;
		check(cap.status == 0, "play attack exits 0");
		check(strstr(cap.err, "client: view failed\n") == NULL, "play attack stays up");
		check(strstr(cap.out, "f 7 (2,0)\n") != NULL, "play attack one label");
		check(strstr(cap.out, "f 7 (1,1)\n") != NULL, "play attack north label");
		check(strstr(cap.out, "f 8 (2,0)\n") != NULL, "play attack east label");
		check(strstr(cap.out, "f 9 ") == NULL, "play attack omits the corpse");
		goto done;
	}
	if (kind == 29 || kind == 31 || kind == 32) {
		uint8_t sink;
		ssize_t closed;
		char row[16];

		if (kind == 32) {
			write_empty_delta_bundle(game_fd, account, 2);
			if (wait_marks(child.err_fd, master, &cap, ++marks) != 0) {
				check(0, "bundle delta redraw");
				goto done;
			}
		}
		if (kind == 31)
			write_reject(game_fd, (uint16_t)PROTO_VIEW_REJECT_BUSY,
				     (uint16_t)PROTO_ACTION_D);
		if ((kind == 31 && !socket_quiet(game_fd)) || write_fd_all(master, "q\n") != 0) {
			check(0, "bundle quit");
			goto done;
		}
		if (wait_fd(game_fd, POLLIN, 2000) <= 0)
			check(0, "bundle client did not close");
		else {
			closed = recv(game_fd, &sink, 1, 0);
			check(closed == 0, "bundle closed");
		}
		if (finish_child(&child, &cap, 2000) != 0)
			check(0, "bundle child");
		finished = 1;
		check(cap.status == 0, "bundle exits 0");
		check(strstr(cap.err, "client: view failed\n") == NULL, "bundle stays up");
		if (kind == 29) {
			check(strstr(cap.out, "E -> (2,0)\n") != NULL, "bundle snapshot actions");
			y0_row(row, 1, -1);
			check(strstr(cap.out, row) != NULL, "bundle snapshot draws the player");
		}
		if (kind == 31)
			check(strstr(cap.out, "command refused\n") == NULL, "busy is not a refusal");
		if (kind == 32)
			check(count_of(cap.out, "E -> (2,0)\n") == 2, "bundle delta redraws");
		goto done;
	}
	if (kind == 21) {
		uint8_t payload[sizeof(struct proto_view_delta) + sizeof(struct proto_view6_window) +
				sizeof(struct proto_delta_op) + sizeof(struct proto_map_object) + 4u];
		struct proto_view_delta delta;
		struct proto_delta_op op;
		struct proto_map_object obj;
		struct proto_frame req;
		uint16_t name_len = 0;
		uint16_t name_reserved = 0;
		uint8_t req_buf[sizeof req];
		size_t req_got = 0;
		uint8_t sink;
		ssize_t closed;

		memset(payload, 0, sizeof payload);
		memset(&delta, 0, sizeof delta);
		delta.generation = 2;
		delta.op_count = 1;
		delta.ruleset_id = 6;
		delta.sim_tick = 2;
		delta.base_world_version = 9;
		delta.world_version = 1;
		delta.agent_version = 1;
		memset(&op, 0, sizeof op);
		op.code = (uint16_t)PROTO_DELTA_OBJECT_REPLACE;
		op.nbytes = (uint32_t)(sizeof obj + 4u);
		put_entity(&obj, PROTO_PLAYER_OBJECT_BASE + account, 3, 0, 30);
		{
			struct proto_view6_window win;
			size_t at = 0;

			memset(&win, 0, sizeof win);
			memcpy(payload + at, &delta, sizeof delta);
			at += sizeof delta;
			memcpy(payload + at, &win, sizeof win);
			at += sizeof win;
			memcpy(payload + at, &op, sizeof op);
			at += sizeof op;
			memcpy(payload + at, &obj, sizeof obj);
			at += sizeof obj;
			memcpy(payload + at, &name_len, sizeof name_len);
			at += sizeof name_len;
			memcpy(payload + at, &name_reserved, sizeof name_reserved);
		}
		write_view_msg(game_fd, (uint16_t)PROTO_VIEW_DELTA, PROTO_VIEW_MAGIC, payload,
			       sizeof payload);
		if (read_some(game_fd, req_buf, sizeof req_buf, &req_got) != 0) {
			check(0, "play delta request");
			goto done;
		}
		memcpy(&req, req_buf, sizeof req);
		check(req.magic == PROTO_VIEW_MAGIC && req.version == (uint16_t)PROTO_LAYOUT_VERSION &&
			      req.type == (uint16_t)PROTO_VIEW_REQUEST_FULL && req.nbytes == 0 &&
			      req.reserved == 0,
		      "play delta asks for a full snapshot");
		write_plains(game_fd, 2, 2, 1, 0, -1, east_only, 1);
		if (wait_marks(child.err_fd, master, &cap, ++marks) != 0 ||
		    write_fd_all(master, "d") != 0 ||
		    read_some(game_fd, cmd, sizeof cmd, &cmd_n) != 0) {
			check(0, "play delta move");
			goto done;
		}
		check_command(cmd, cmd_n, account, (uint16_t)PROTO_ACTION_D, 1);
		if (write_fd_all(master, "q\n") != 0) {
			check(0, "play delta quit");
			goto done;
		}
		if (wait_fd(game_fd, POLLIN, 2000) <= 0)
			check(0, "play delta client did not close");
		else {
			closed = recv(game_fd, &sink, 1, 0);
			check(closed == 0, "play delta closed");
		}
		if (finish_child(&child, &cap, 2000) != 0)
			check(0, "play delta child");
		finished = 1;
		check(cap.status == 0, "play delta exits 0");
		check(strstr(cap.err, "client: view failed\n") == NULL, "play delta stays up");
		check(strstr(cap.out, ",,,8,,,,,\n") == NULL, "play delta leaves the player");
		goto done;
	}
	if (kind == 22) {
		struct proto_map_object moved;
		struct proto_map_object ahead;
		char row[12];
		uint8_t sink;
		ssize_t closed;

		put_entity(&moved, PROTO_PLAYER_OBJECT_BASE + account, 3, 0, 30);
		put_entity(&ahead, PROTO_PLAYER_OBJECT_BASE + account, 5, 0, 30);
		write_object_replace(game_fd, 2, 2, 0, 0, 1, &moved);
		if (wait_marks(child.err_fd, master, &cap, ++marks) != 0 ||
		    !socket_quiet(game_fd)) {
			check(0, "play apply move");
			goto done;
		}
		write_object_remove(game_fd, 3, 3, 0, 0, 2, 99);
		if (wait_marks(child.err_fd, master, &cap, ++marks) != 0 ||
		    !socket_quiet(game_fd)) {
			check(0, "play missing object");
			goto done;
		}
		write_object_remove(game_fd, 4, 4, 0, 0, 3, 1);
		if (wait_marks(child.err_fd, master, &cap, ++marks) != 0 ||
		    !socket_quiet(game_fd)) {
			check(0, "play apply destroy");
			goto done;
		}
		write_object_replace(game_fd, 5, 5, 9, 9, 4, &ahead);
		if (take_request_full(game_fd, "play stale base asks for a full snapshot") != 0 ||
		    !socket_quiet(game_fd)) {
			check(0, "play stale base");
			goto done;
		}
		{
			const char cap_body[] = "(:capability-request)";

			write_view_msg(game_fd, (uint16_t)PROTO_VIEW_CAPABILITY, PROTO_VIEW_MAGIC,
				       cap_body, sizeof cap_body - 1u);
			if (!socket_quiet(game_fd)) {
				check(0, "play capability ignored");
				goto done;
			}
		}
		if (write_fd_all(master, "d") != 0 ||
		    read_some(game_fd, cmd, sizeof cmd, &cmd_n) != 0) {
			check(0, "play apply command");
			goto done;
		}
		check_command(cmd, cmd_n, account, (uint16_t)PROTO_ACTION_D, 1);
		if (write_fd_all(master, "q\n") != 0) {
			check(0, "play apply quit");
			goto done;
		}
		if (wait_fd(game_fd, POLLIN, 2000) <= 0)
			check(0, "play apply client did not close");
		else {
			closed = recv(game_fd, &sink, 1, 0);
			check(closed == 0, "play apply closed");
		}
		if (finish_child(&child, &cap, 2000) != 0)
			check(0, "play apply child");
		finished = 1;
		check(cap.status == 0, "play apply exits 0");
		check(strstr(cap.err, "client: view failed\n") == NULL, "play apply stays up");
		y0_row(row, 1, 4);
		check(count_of(cap.out, row) == 1, "play apply keeps the opening row");
		y0_row(row, 3, 4);
		check(count_of(cap.out, row) == 2, "play apply moves the player");
		y0_row(row, 3, -1);
		check(count_of(cap.out, row) == 1, "play apply removes the deer");
		y0_row(row, 5, -1);
		check(count_of(cap.out, row) == 0, "play apply ignores the stale cell");
		check(strstr(cap.out, "tick 3\n") != NULL, "play apply draws the ignored remove");
		check(strstr(cap.out, "tick 5\n") == NULL, "play apply does not draw a stale delta");
		goto done;
	}
	if (kind == 26) {
		char row[12];
		uint8_t sink;
		ssize_t closed;

		if (write_fd_all(master, "q\n") != 0) {
			check(0, "play early delta quit");
			goto done;
		}
		if (wait_fd(game_fd, POLLIN, 2000) <= 0)
			check(0, "play early delta client did not close");
		else {
			closed = recv(game_fd, &sink, 1, 0);
			check(closed == 0, "play early delta closed");
		}
		if (finish_child(&child, &cap, 2000) != 0)
			check(0, "play early delta child");
		finished = 1;
		check(cap.status == 0, "play early delta exits 0");
		check(strstr(cap.err, "client: view failed\n") == NULL, "play early delta stays up");
		check(strstr(cap.out, "????") == NULL, "play early delta draws no empty map");
		y0_row(row, 1, -1);
		check(count_of(cap.out, row) == 1, "play early delta draws the snapshot");
		goto done;
	}
	if (kind == 27) {
		struct proto_afford_target target;
		uint8_t sink;
		ssize_t closed;

		memset(&target, 0, sizeof target);
		target.entity_id = 1;
		target.x = 4;
		target.y = 0;
		if (write_fd_all(master, "h") != 0 || !stayed_quiet(game_fd, 120)) {
			check(0, "play afford harvest starts unafforded");
			goto done;
		}
		write_afford_add(game_fd, 2, 2, 0, 1, 1, 99,
				 (uint16_t)PROTO_ACTION_HARVEST, &target);
		if (wait_marks(child.err_fd, master, &cap, ++marks) != 0 ||
		    !socket_quiet(game_fd) ||
		    write_fd_all(master, "h") != 0 || !stayed_quiet(game_fd, 120)) {
			check(0, "play afford other actor");
			goto done;
		}
		write_afford_add(game_fd, 3, 3, 1, 2, 2, account,
				 (uint16_t)PROTO_ACTION_HARVEST, &target);
		if (wait_marks(child.err_fd, master, &cap, ++marks) != 0 ||
		    write_fd_all(master, "h") != 0 ||
		    read_some(game_fd, cmd, sizeof cmd, &cmd_n) != 0) {
			check(0, "play afford own harvest");
			goto done;
		}
		check_command(cmd, cmd_n, account, (uint16_t)PROTO_ACTION_HARVEST, 1);
		if (write_fd_all(master, "q\n") != 0) {
			check(0, "play afford quit");
			goto done;
		}
		if (wait_fd(game_fd, POLLIN, 2000) <= 0)
			check(0, "play afford client did not close");
		else {
			closed = recv(game_fd, &sink, 1, 0);
			check(closed == 0, "play afford closed");
		}
		if (finish_child(&child, &cap, 2000) != 0)
			check(0, "play afford child");
		finished = 1;
		check(cap.status == 0, "play afford exits 0");
		check(strstr(cap.err, "client: view failed\n") == NULL, "play afford stays up");
		check(strstr(cap.out, "h 1 (4,0)\n") != NULL, "play afford own harvest label");
		check(count_of(cap.out, "h 1 (4,0)\n") == 1,
		      "play afford other actor shows no harvest");
		goto done;
	}
	if (kind == 28) {
		struct proto_map_object named;
		uint8_t sink;
		ssize_t closed;

		put_entity(&named, 1, 4, 0, 51);
		write_object_replace_name(game_fd, 2, 2, 0, 1, 1, &named, "deer");
		if (wait_marks(child.err_fd, master, &cap, ++marks) != 0 ||
		    !socket_quiet(game_fd)) {
			check(0, "play name replace");
			goto done;
		}
		write_object_remove(game_fd, 3, 3, 1, 2, 2, 1);
		if (wait_marks(child.err_fd, master, &cap, ++marks) != 0 ||
		    !socket_quiet(game_fd)) {
			check(0, "play name remove");
			goto done;
		}
		if (write_fd_all(master, "q\n") != 0) {
			check(0, "play name quit");
			goto done;
		}
		if (wait_fd(game_fd, POLLIN, 2000) <= 0)
			check(0, "play name client did not close");
		else {
			closed = recv(game_fd, &sink, 1, 0);
			check(closed == 0, "play name closed");
		}
		if (finish_child(&child, &cap, 2000) != 0)
			check(0, "play name child");
		finished = 1;
		check(cap.status == 0, "play name exits 0");
		check(strstr(cap.err, "client: view failed\n") == NULL, "play name stays up");
		check(strstr(cap.out, "h deer (4,0)\n") != NULL, "play name labels the deer");
		check(count_of(cap.out, "h deer (4,0)\n") == 1, "play name drops with the object");
		check(count_of(cap.out, "h 1 (4,0)\n") == 2, "play name falls back to the id");
		goto done;
	}
	if (kind == 0) {
		/* South leaves the window. North and west are plains. */
		if (write_fd_all(master, "sBhj\033[A") != 0 ||
		    !stayed_quiet(game_fd, 120)) {
			check(0, "play local refuse");
			goto done;
		}
	}
	if (kind == 10 || kind == 11) {
		const char *first = kind == 10 ? "\033[15~" : "h";
		uint16_t action = kind == 10 ? (uint16_t)PROTO_ACTION_KICK
					     : (uint16_t)PROTO_ACTION_HARVEST;
		uint64_t target = kind == 10 ? 0 : 2;

		if (write_fd_all(master, first) != 0 ||
		    !stayed_quiet(game_fd, 120) ||
		    write_fd_all(master, "\033[A") != 0 ||
		    !stayed_quiet(game_fd, 120) ||
		    write_fd_all(master, "\n") != 0 ||
		    read_some(game_fd, cmd, sizeof cmd, &cmd_n) != 0) {
			check(0, "play aim");
			goto done;
		}
		check_aimed(cmd, cmd_n, account, action, 1, 1, target);
		if (write_fd_all(master, "q\n") != 0) {
			check(0, "play aim quit");
			goto done;
		}
		if (wait_fd(game_fd, POLLIN, 2000) <= 0)
			check(0, "play aim client did not close");
		else {
			uint8_t sink;
			ssize_t got = recv(game_fd, &sink, 1, 0);

			check(got == 0, "play aim closed");
		}
		if (finish_child(&child, &cap, 2000) != 0)
			check(0, "play aim child");
		finished = 1;
		check(cap.status == 0, "play aim exits 0");
		check(strstr(cap.err, "client: view failed\n") == NULL, "play aim stays up");
		goto done;
	}
	if (kind == 23) {
		if (write_fd_all(master, "i") != 0 ||
		    !stayed_quiet(game_fd, 120) ||
		    write_fd_all(master, "\033[A") != 0 ||
		    !stayed_quiet(game_fd, 120) ||
		    write_fd_all(master, "\n") != 0 ||
		    read_some(game_fd, cmd, sizeof cmd, &cmd_n) != 0) {
			check(0, "play scan aim");
			goto done;
		}
		check_aimed(cmd, cmd_n, account, (uint16_t)PROTO_ACTION_SCAN, 1, 1, 0);
		{
			struct proto_map_object objs[1];
			uint32_t terrain[9][9];
			uint16_t ids[1];
			uint64_t name_id = 1000;
			const char *name_text = "meat";
			struct test_item held;
			int prompts;

			if (settle_err(child.err_fd, &cap) != 0) {
				check(0, "play withdraw settle");
				goto done;
			}
			prompts = count_of(cap.err, "> ");
			fill_plains(terrain);
			put_entity(&objs[0], PROTO_PLAYER_OBJECT_BASE + account, 1, 0, 30);
			ids[0] = (uint16_t)PROTO_ACTION_WITHDRAW;
			held.object_id = 1000;
			held.kind = 11;
			held.quantity = 1;
			held.name = "meat";
			write_ruleset6(game_fd, 2, 2, terrain, objs, 1, ids, 1, &name_id,
				       &name_text, 1, &held, 1, 0);
			if (wait_marks(child.err_fd, master, &cap, prompts + 1) != 0 ||
			    write_fd_all(master, "l") != 0 ||
			    read_some(game_fd, cmd, sizeof cmd, &cmd_n) != 0) {
				check(0, "play withdraw default");
				goto done;
			}
			check_command(cmd, cmd_n, account, (uint16_t)PROTO_ACTION_WITHDRAW, 1000);
		}
		if (write_fd_all(master, "q\n") != 0) {
			check(0, "play scan quit");
			goto done;
		}
		if (wait_fd(game_fd, POLLIN, 2000) <= 0)
			check(0, "play scan client did not close");
		else {
			uint8_t sink;
			ssize_t got = recv(game_fd, &sink, 1, 0);

			check(got == 0, "play scan closed");
		}
		if (finish_child(&child, &cap, 2000) != 0)
			check(0, "play scan child");
		finished = 1;
		check(cap.status == 0, "play scan exits 0");
		check(strstr(cap.err, "client: view failed\n") == NULL, "play scan stays up");
		goto done;
	}
	if (kind == 24) {
		write_scan_text(game_fd, "scan 1 0\nunit 3\n");
		if (wait_tty(master) != 0 ||
		    write_fd_all(master, "w") != 0 ||
		    !stayed_quiet(game_fd, 120) ||
		    write_fd_all(master, "w") != 0 ||
		    read_some(game_fd, cmd, sizeof cmd, &cmd_n) != 0) {
			check(0, "play scan dismiss");
			goto done;
		}
		check_command(cmd, cmd_n, account, (uint16_t)PROTO_ACTION_W, 1);
		/* The dismiss repaints the map. Drain that before the
		 * next text, then wait for the new hold. An early
		 * return would let the arrow dismiss a hold that is
		 * not up yet, and the following w would be swallowed.
		 */
		tty_settle(master);
		write_scan_text(game_fd, "scan 1 1\n");
		if (wait_tty(master) != 0) {
			check(0, "play scan second hold");
			goto done;
		}
		if (write_fd_all(master, "\033[A") != 0 || !stayed_quiet(game_fd, 200)) {
			check(0, "play scan arrow");
			goto done;
		}
		if (write_fd_all(master, "w") != 0 ||
		    read_some(game_fd, cmd, sizeof cmd, &cmd_n) != 0) {
			check(0, "play scan arrow command");
			goto done;
		}
		check_command(cmd, cmd_n, account, (uint16_t)PROTO_ACTION_W, 1);
		if (write_fd_all(master, "q\n") != 0) {
			check(0, "play scan hold quit");
			goto done;
		}
		drain_fd(master);
		if (wait_fd(game_fd, POLLIN, 2000) <= 0)
			check(0, "play scan hold client did not close");
		else {
			uint8_t sink;
			ssize_t got = recv(game_fd, &sink, 1, 0);

			check(got == 0, "play scan hold closed");
		}
		drain_fd(master);
		if (finish_child(&child, &cap, 2000) != 0)
			check(0, "play scan hold child");
		finished = 1;
		check(cap.status == 0, "play scan hold exits 0");
		check(strstr(cap.err, "client: view failed\n") == NULL, "play scan hold stays up");
		goto done;
	}
	if (kind == 25) {
		if (write_fd_all(master, "i") != 0 ||
		    read_some(game_fd, cmd, sizeof cmd, &cmd_n) != 0) {
			check(0, "play scan bind taken");
			goto done;
		}
		check_command(cmd, cmd_n, account, (uint16_t)PROTO_ACTION_W, 1);
		if (write_fd_all(master, "q\n") != 0) {
			check(0, "play scan bind quit");
			goto done;
		}
		if (wait_fd(game_fd, POLLIN, 2000) <= 0)
			check(0, "play scan bind client did not close");
		else {
			uint8_t sink;
			ssize_t got = recv(game_fd, &sink, 1, 0);

			check(got == 0, "play scan bind closed");
		}
		if (finish_child(&child, &cap, 2000) != 0)
			check(0, "play scan bind child");
		finished = 1;
		check(cap.status == 0, "play scan bind exits 0");
		check(strstr(cap.err, "client: view failed\n") == NULL, "play scan bind stays up");
		goto done;
	}
	if (kind == 19) {
		int prompts;

		if (write_fd_all(master, "\033OP") != 0 || !stayed_quiet(game_fd, 120)) {
			check(0, "play trace F1 alone");
			goto done;
		}
		if (write_fd_all(master, "\033OP0\n") != 0 ||
		    read_some(game_fd, cmd, sizeof cmd, &cmd_n) != 0) {
			check(0, "play trace mode 0");
			goto done;
		}
		check_command(cmd, cmd_n, account, (uint16_t)PROTO_ACTION_TRACE_MODE, 0);
		if (write_fd_all(master, "\033OP1\n") != 0 ||
		    read_some(game_fd, cmd, sizeof cmd, &cmd_n) != 0) {
			check(0, "play trace mode 1");
			goto done;
		}
		check_command(cmd, cmd_n, account, (uint16_t)PROTO_ACTION_TRACE_MODE, 1);
		if (write_fd_all(master, "\033OP2\n") != 0 ||
		    read_some(game_fd, cmd, sizeof cmd, &cmd_n) != 0) {
			check(0, "play trace mode 2");
			goto done;
		}
		check_command(cmd, cmd_n, account, (uint16_t)PROTO_ACTION_TRACE_MODE, 2);
		if (write_fd_all(master, "\033OP3\n") != 0 || !stayed_quiet(game_fd, 120) ||
		    write_fd_all(master, "\033OP\n") != 0 || !stayed_quiet(game_fd, 120) ||
		    write_fd_all(master, "\033OQ0\n") != 0 || !stayed_quiet(game_fd, 120)) {
			check(0, "play trace rejects");
			goto done;
		}
		if (write_fd_all(master, "\033OQ1001\n") != 0 ||
		    read_some(game_fd, cmd, sizeof cmd, &cmd_n) != 0) {
			check(0, "play trace target");
			goto done;
		}
		check_command(cmd, cmd_n, account, (uint16_t)PROTO_ACTION_TRACE_TARGET, 1001);
		if (settle_err(child.err_fd, &cap) != 0) {
			check(0, "play trace settle");
			goto done;
		}
		prompts = count_of(cap.err, "> ");
		write_plains(game_fd, 2, 2, 1, 0, -1, NULL, 0);
		if (wait_marks(child.err_fd, master, &cap, prompts + 1) != 0 ||
		    write_fd_all(master, "\033OP1\n") != 0 || !stayed_quiet(game_fd, 120)) {
			check(0, "play trace absent");
			goto done;
		}
		if (write_fd_all(master, "q\n") != 0) {
			check(0, "play trace quit");
			goto done;
		}
		if (wait_fd(game_fd, POLLIN, 2000) <= 0)
			check(0, "play trace client did not close");
		else {
			uint8_t sink;
			ssize_t got = recv(game_fd, &sink, 1, 0);

			check(got == 0, "play trace closed");
		}
		if (finish_child(&child, &cap, 2000) != 0)
			check(0, "play trace child");
		finished = 1;
		check(cap.status == 0, "play trace exits 0");
		check(strstr(cap.err, "client: view failed\n") == NULL, "play trace stays up");
		goto done;
	}
	if (kind == 20) {
		int prompts;
		uint16_t ids[6];
		char screen[65536];
		size_t screen_n = 0;

		screen[0] = '\0';

		if (settle_err(child.err_fd, &cap) != 0) {
			check(0, "play edit settle");
			goto done;
		}
		prompts = count_of(cap.err, "> ");
		if (write_fd_all(master, "c") != 0 ||
		    settle_err(child.err_fd, &cap) != 0 ||
		    count_of(cap.err, "> ") != prompts ||
		    !stayed_quiet(game_fd, 120) ||
		    write_fd_all(master, "t") != 0 ||
		    settle_err(child.err_fd, &cap) != 0 ||
		    count_of(cap.err, "> ") != prompts ||
		    !stayed_quiet(game_fd, 120)) {
			check(0, "play edit absent");
			goto done;
		}
		ids[0] = (uint16_t)PROTO_ACTION_CREATE;
		ids[1] = (uint16_t)PROTO_ACTION_MODIFY_TERRAIN;
		ids[2] = (uint16_t)PROTO_ACTION_KICK;
		ids[3] = (uint16_t)PROTO_ACTION_DESTROY;
		ids[4] = (uint16_t)PROTO_ACTION_DEATH;
		ids[5] = (uint16_t)PROTO_ACTION_SCAN;
		write_plains(game_fd, 2, 2, 3, 4, -1, ids, 6);
		if (wait_marks(child.err_fd, master, &cap, prompts + 1) != 0) {
			check(0, "play edit offered");
			goto done;
		}
		prompts = count_of(cap.err, "> ");
		if (write_fd_all(master, "c") != 0 ||
		    settle_err(child.err_fd, &cap) != 0 ||
		    count_of(cap.err, "> ") != prompts ||
		    !stayed_quiet(game_fd, 120) ||
		    write_fd_all(master, "t") != 0 ||
		    settle_err(child.err_fd, &cap) != 0 ||
		    count_of(cap.err, "> ") != prompts ||
		    !stayed_quiet(game_fd, 120)) {
			check(0, "play edit key inert");
			goto done;
		}
		if (write_fd_all(master, ":spawn\n") != 0 ||
		    wait_marks(child.err_fd, master, &cap, prompts + 1) != 0 ||
		    !stayed_quiet(game_fd, 120)) {
			check(0, "play spawn bare");
			goto done;
		}
		if (settle_err(child.err_fd, &cap) != 0) {
			check(0, "play spawn bare settle");
			goto done;
		}
		prompts = count_of(cap.err, "> ");
		if (write_fd_all(master, ":terrain 9\n") != 0 ||
		    wait_marks(child.err_fd, master, &cap, prompts + 1) != 0 ||
		    !stayed_quiet(game_fd, 120)) {
			check(0, "play terrain unknown");
			goto done;
		}
		prompts = count_of(cap.err, "> ");
		if (write_fd_all(master, ":spawn 50\n") != 0 ||
		    wait_marks(child.err_fd, master, &cap, prompts + 1) != 0 ||
		    !stayed_quiet(game_fd, 120) ||
		    write_fd_all(master, "\n") != 0 ||
		    read_some(game_fd, cmd, sizeof cmd, &cmd_n) != 0) {
			check(0, "play spawn");
			goto done;
		}
		check_aimed(cmd, cmd_n, account, (uint16_t)PROTO_ACTION_SPAWN, 3, 4, 50);
		if (settle_err(child.err_fd, &cap) != 0) {
			check(0, "play spawn settle");
			goto done;
		}
		prompts = count_of(cap.err, "> ");
		if (write_fd_all(master, ":spawn 90\n") != 0 ||
		    wait_marks(child.err_fd, master, &cap, prompts + 1) != 0 ||
		    !stayed_quiet(game_fd, 120) ||
		    write_fd_all(master, "\n") != 0 ||
		    read_some(game_fd, cmd, sizeof cmd, &cmd_n) != 0) {
			check(0, "play spawn kind");
			goto done;
		}
		check_aimed(cmd, cmd_n, account, (uint16_t)PROTO_ACTION_SPAWN, 3, 4, 90);
		if (settle_err(child.err_fd, &cap) != 0) {
			check(0, "play spawn kind settle");
			goto done;
		}
		prompts = count_of(cap.err, "> ");
		if (write_fd_all(master, ":create 51\n") != 0 ||
		    wait_marks(child.err_fd, master, &cap, prompts + 1) != 0 ||
		    !stayed_quiet(game_fd, 120) ||
		    write_fd_all(master, "\n") != 0 ||
		    read_some(game_fd, cmd, sizeof cmd, &cmd_n) != 0) {
			check(0, "play create");
			goto done;
		}
		check_aimed(cmd, cmd_n, account, (uint16_t)PROTO_ACTION_CREATE, 3, 4, 51);
		if (settle_err(child.err_fd, &cap) != 0) {
			check(0, "play create settle");
			goto done;
		}
		prompts = count_of(cap.err, "> ");
		if (write_fd_all(master, ":create 11\n") != 0 ||
		    wait_marks(child.err_fd, master, &cap, prompts + 1) != 0 ||
		    !stayed_quiet(game_fd, 120) ||
		    write_fd_all(master, "\n") != 0 ||
		    read_some(game_fd, cmd, sizeof cmd, &cmd_n) != 0) {
			check(0, "play create bare");
			goto done;
		}
		check_aimed(cmd, cmd_n, account, (uint16_t)PROTO_ACTION_CREATE, 3, 4, 11);
		if (settle_err(child.err_fd, &cap) != 0) {
			check(0, "play create bare settle");
			goto done;
		}
		prompts = count_of(cap.err, "> ");
		if (write_fd_all(master, ":terrain 3\n") != 0 ||
		    wait_marks(child.err_fd, master, &cap, prompts + 1) != 0 ||
		    !stayed_quiet(game_fd, 120) ||
		    write_fd_all(master, "\n") != 0 ||
		    read_some(game_fd, cmd, sizeof cmd, &cmd_n) != 0) {
			check(0, "play terrain");
			goto done;
		}
		check_aimed(cmd, cmd_n, account,
			    (uint16_t)PROTO_ACTION_MODIFY_TERRAIN, 3, 4, 3);
		if (settle_err(child.err_fd, &cap) != 0) {
			check(0, "play terrain settle");
			goto done;
		}
		prompts = count_of(cap.err, "> ");
		if (write_fd_all(master, ":spawn 50 103\n") != 0 ||
		    wait_marks(child.err_fd, master, &cap, prompts + 1) != 0 ||
		    !stayed_quiet(game_fd, 120)) {
			check(0, "play spawn short");
			goto done;
		}
		if (write_fd_all(master, ":spawn 50 103 103\n") != 0 ||
		    read_some(game_fd, cmd, sizeof cmd, &cmd_n) != 0) {
			check(0, "play spawn cell");
			goto done;
		}
		check_aimed(cmd, cmd_n, account, (uint16_t)PROTO_ACTION_SPAWN, 103, 103, 50);
		if (settle_err(child.err_fd, &cap) != 0) {
			check(0, "play spawn cell settle");
			goto done;
		}
		prompts = count_of(cap.err, "> ");
		if (write_fd_all(master, ":create 51 12 13\n") != 0 ||
		    read_some(game_fd, cmd, sizeof cmd, &cmd_n) != 0) {
			check(0, "play create cell");
			goto done;
		}
		check_aimed(cmd, cmd_n, account, (uint16_t)PROTO_ACTION_CREATE, 12, 13, 51);
		if (settle_err(child.err_fd, &cap) != 0) {
			check(0, "play create cell settle");
			goto done;
		}
		prompts = count_of(cap.err, "> ");
		if (write_fd_all(master, ":terrain 3 10 11\n") != 0 ||
		    read_some(game_fd, cmd, sizeof cmd, &cmd_n) != 0) {
			check(0, "play terrain cell");
			goto done;
		}
		check_aimed(cmd, cmd_n, account, (uint16_t)PROTO_ACTION_MODIFY_TERRAIN, 10, 11,
			    3);
		if (settle_err(child.err_fd, &cap) != 0) {
			check(0, "play terrain cell settle");
			goto done;
		}
		prompts = count_of(cap.err, "> ");
		if (write_fd_all(master, ":terrain 9 8 8\n") != 0 ||
		    wait_marks(child.err_fd, master, &cap, prompts + 1) != 0 ||
		    !stayed_quiet(game_fd, 120)) {
			check(0, "play terrain cell unknown");
			goto done;
		}
		prompts = count_of(cap.err, "> ");
		if (write_fd_all(master, ":death\n") != 0 ||
		    wait_marks(child.err_fd, master, &cap, prompts + 1) != 0 ||
		    !stayed_quiet(game_fd, 120) ||
		    write_fd_all(master, "\n") != 0 ||
		    read_some(game_fd, cmd, sizeof cmd, &cmd_n) != 0) {
			check(0, "play death cursor");
			goto done;
		}
		check_aimed(cmd, cmd_n, account, (uint16_t)PROTO_ACTION_DEATH, 3, 4, 0);
		if (settle_err(child.err_fd, &cap) != 0) {
			check(0, "play death cursor settle");
			goto done;
		}
		prompts = count_of(cap.err, "> ");
		if (write_fd_all(master, ":death 108 108\n") != 0 ||
		    read_some(game_fd, cmd, sizeof cmd, &cmd_n) != 0) {
			check(0, "play death cell");
			goto done;
		}
		check_aimed(cmd, cmd_n, account, (uint16_t)PROTO_ACTION_DEATH, 108, 108, 0);
		if (write_fd_all(master, ":kick 7 8\n") != 0 ||
		    read_some(game_fd, cmd, sizeof cmd, &cmd_n) != 0) {
			check(0, "play kick cell");
			goto done;
		}
		check_aimed(cmd, cmd_n, account, (uint16_t)PROTO_ACTION_KICK, 7, 8, 0);
		if (write_fd_all(master, ":destroy 7 9\n") != 0 ||
		    read_some(game_fd, cmd, sizeof cmd, &cmd_n) != 0) {
			check(0, "play destroy cell");
			goto done;
		}
		check_aimed(cmd, cmd_n, account, (uint16_t)PROTO_ACTION_DESTROY, 7, 9, 0);
		if (write_fd_all(master, ":scan 7 10\n") != 0 ||
		    read_some(game_fd, cmd, sizeof cmd, &cmd_n) != 0) {
			check(0, "play scan cell");
			goto done;
		}
		check_aimed(cmd, cmd_n, account, (uint16_t)PROTO_ACTION_SCAN, 7, 10, 0);
		if (settle_err(child.err_fd, &cap) != 0) {
			check(0, "play aim settle");
			goto done;
		}
		prompts = count_of(cap.err, "> ");
		write_result_frame_id(game_fd, (uint16_t)PROTO_ACTION_CREATE,
				      (uint16_t)PROTO_RESULT_OK, 51, 1014);
		write_result_frame_id(game_fd, (uint16_t)PROTO_ACTION_SPAWN,
				      (uint16_t)PROTO_RESULT_OK, 50, 1012);
		write_result_frame_id(game_fd, (uint16_t)PROTO_ACTION_SPAWN,
				      (uint16_t)PROTO_RESULT_NOT_AFFORDED, 50, 50);
		write_result_birth(game_fd, 4, 40, 1013);
		write_result_frame_id(game_fd, (uint16_t)PROTO_ACTION_KICK,
				      (uint16_t)PROTO_RESULT_OK, 0, 42);
		write_result_frame_id(game_fd, (uint16_t)PROTO_ACTION_DESTROY,
				      (uint16_t)PROTO_RESULT_OK, 0, 0);
		write_result_frame_id(game_fd, (uint16_t)PROTO_ACTION_DESTROY,
				      (uint16_t)PROTO_RESULT_OK, 0, 8);
		if (wait_marks(child.err_fd, master, &cap, prompts + 1) != 0) {
			check(0, "play result id");
			goto done;
		}
		/* The play capture keeps the first 2048 stdout bytes.
		 * This transcript is longer, so read the result screen
		 * here, before quit appends another frame.
		 */
		drain_out(child.out_fd, screen, sizeof screen, &screen_n);
		if (screen_n + 1 >= sizeof screen) {
			check(0, "play result transcript fits");
			goto done;
		}
		if (write_fd_all(master, "q\n") != 0) {
			check(0, "play edit quit");
			goto done;
		}
		if (wait_fd(game_fd, POLLIN, 2000) <= 0)
			check(0, "play edit client did not close");
		else {
			uint8_t sink;
			ssize_t got = recv(game_fd, &sink, 1, 0);

			check(got == 0, "play edit closed");
		}
		if (finish_child(&child, &cap, 2000) != 0)
			check(0, "play edit child");
		finished = 1;
		check(cap.status == 0, "play edit exits 0");
		check(strstr(screen, "terrain 9 unknown\n") != NULL, "play terrain unknown note");
		check(strstr(screen, "bad gm command\n") != NULL, "play spawn bare note");
		check(strstr(screen, "create ok 51 1014\n") != NULL, "play create id");
		check(strstr(screen, "spawn ok 50 1012\n") != NULL, "play spawn id");
		check(strstr(screen, "spawn ok 1012\n") == NULL, "play spawn id keeps the kind");
		check(strstr(screen, "spawn not afforded\n") != NULL, "play spawn refused");
		check(strstr(screen, "spawn not afforded 50\n") == NULL, "play spawn refused has no id");
		check(strstr(screen, "birth ok 40 4 1013\n") != NULL, "play birth id");
		check(strstr(screen, "birth ok 1013\n") == NULL, "play birth id keeps the caste");
		check(strstr(screen, "kick ok 42\n") != NULL, "play kick id");
		check(strstr(screen, "destroy ok\n") != NULL, "play destroy bare");
		check(strstr(screen, "destroy ok 8\n") != NULL, "play destroy account");
		check(strstr(cap.err, "client: view failed\n") == NULL, "play edit stays up");
		goto done;
	}
	if (kind == 33) {
		int prompts;
		uint8_t said[sizeof(struct proto_frame) + 256];
		struct proto_frame frame;
		size_t said_n = 0;
		uint8_t body[3];

		if (settle_err(child.err_fd, &cap) != 0) {
			check(0, "play desire settle");
			goto done;
		}
		prompts = count_of(cap.err, "> ");
		if (write_fd_all(master, ":desire 1001 9 go harvest\n") != 0 ||
		    wait_marks(child.err_fd, master, &cap, prompts + 1) != 0 ||
		    !stayed_quiet(game_fd, 120)) {
			check(0, "play desire refused");
			goto done;
		}
		if (write_fd_all(master, ":desire 1001 2 go harvest near\n") != 0 ||
		    read_some(game_fd, said, sizeof frame, &said_n) != 0) {
			check(0, "play desire send");
			goto done;
		}
		memcpy(&frame, said, sizeof frame);
		if (frame.nbytes > sizeof said - sizeof frame ||
		    read_some(game_fd, said + sizeof frame, frame.nbytes, &said_n) != 0) {
			check(0, "play desire payload");
			goto done;
		}
		check_desire(said, sizeof frame + frame.nbytes, account, 1001, 2, "go",
			     "harvest", "near");
		if (!stayed_quiet(game_fd, 120)) {
			check(0, "play desire one frame");
			goto done;
		}
		body[0] = 'b';
		body[1] = 0x01;
		body[2] = 'y';
		write_inspect_frame(game_fd, 1001, account, 9, NULL, 0, NULL, 0);
		write_inspect_frame(game_fd, 1001, account, 1, "go", 2, body, 3);
		prompts = count_of(cap.err, "> ");
		if (wait_marks(child.err_fd, master, &cap, prompts + 1) != 0) {
			check(0, "play inspect");
			goto done;
		}
		if (write_fd_all(master, "q\n") != 0) {
			check(0, "play desire quit");
			goto done;
		}
		if (wait_fd(game_fd, POLLIN, 2000) <= 0)
			check(0, "play desire client did not close");
		else {
			uint8_t sink;
			ssize_t got = recv(game_fd, &sink, 1, 0);

			check(got == 0, "play desire closed");
		}
		if (finish_child(&child, &cap, 2000) != 0)
			check(0, "play desire child");
		finished = 1;
		check(cap.status == 0, "play desire exits 0");
		check(strstr(cap.out, "bad gm command\n") != NULL, "play desire bad line");
		check(strstr(cap.out, "inspect 1 go b.y\n") != NULL, "play inspect line");
		check(strstr(cap.err, "client: view failed\n") == NULL, "play desire stays up");
		goto done;
	}
	if (kind == 34) {
		int prompts;
		uint8_t said[sizeof(struct proto_frame) + 256];
		struct proto_frame frame;
		size_t said_n = 0;
		uint64_t from_account = 0;
		uint64_t actor_id = 0;
		uint16_t token_n = 0;

		if (settle_err(child.err_fd, &cap) != 0) {
			check(0, "play request settle");
			goto done;
		}
		prompts = count_of(cap.err, "> ");
		if (write_fd_all(master, ":inspect 1001 9 token1\n") != 0 ||
		    wait_marks(child.err_fd, master, &cap, prompts + 1) != 0 ||
		    !stayed_quiet(game_fd, 120)) {
			check(0, "play request refused");
			goto done;
		}
		if (write_fd_all(master, ":inspect 1001 0 token1\n") != 0 ||
		    read_some(game_fd, said, sizeof frame, &said_n) != 0) {
			check(0, "play request send");
			goto done;
		}
		memcpy(&frame, said, sizeof frame);
		if (frame.nbytes > sizeof said - sizeof frame ||
		    read_some(game_fd, said + sizeof frame, frame.nbytes, &said_n) != 0) {
			check(0, "play request payload");
			goto done;
		}
		check(frame.magic == PROTO_VIEW_MAGIC, "request magic");
		check(frame.type == (uint16_t)PROTO_VIEW_INSPECT_REQUEST, "request type");
		check(frame.reserved == 0, "request reserved");
		check(proto_inspect_request_ok(said + sizeof frame, frame.nbytes) == 1,
		      "request ok");
		check(proto_inspect_request_ids(said + sizeof frame, frame.nbytes, &from_account,
						&actor_id) == 1,
		      "request ids");
		check(from_account == account, "request account");
		check(actor_id == 1001, "request actor");
		check(said[sizeof frame + 16] == 0, "request kind");
		memcpy(&token_n, said + sizeof frame + 17, 2);
		check(token_n == 6 && memcmp(said + sizeof frame + 19, "token1", 6) == 0,
		      "request token");
		if (!stayed_quiet(game_fd, 120)) {
			check(0, "play request one frame");
			goto done;
		}
		if (write_fd_all(master, "q\n") != 0) {
			check(0, "play request quit");
			goto done;
		}
		if (wait_fd(game_fd, POLLIN, 2000) <= 0)
			check(0, "play request client did not close");
		else {
			uint8_t sink;
			ssize_t got = recv(game_fd, &sink, 1, 0);

			check(got == 0, "play request closed");
		}
		if (finish_child(&child, &cap, 2000) != 0)
			check(0, "play request child");
		finished = 1;
		check(cap.status == 0, "play request exits 0");
		check(strstr(cap.out, "bad gm command\n") != NULL, "play request bad line");
		check(strstr(cap.err, "client: view failed\n") == NULL, "play request stays up");
		goto done;
	}
	if (kind == 9) {
		struct proto_map_object objs[2];
		uint32_t terrain[9][9];
		uint16_t ids[5];
		uint64_t name_id;
		const char *name_text;
		struct test_item held[2];
		char grid[256];
		char hall_grid[256];
		char *hall_row;
		uint8_t said[sizeof(struct proto_frame) + sizeof(struct proto_chat) + PROTO_CHAT_MAX];
		size_t said_n = 0;
		size_t gn;
		int y;

		held[0].object_id = 1000;
		held[0].kind = 11;
		held[0].quantity = 1;
		held[0].name = "meat";
		held[1].object_id = 1001;
		held[1].kind = 12;
		held[1].quantity = 1;
		held[1].name = "hide";

		ids[0] = (uint16_t)PROTO_ACTION_W;
		ids[1] = (uint16_t)PROTO_ACTION_A;
		ids[2] = (uint16_t)PROTO_ACTION_S;
		ids[3] = (uint16_t)PROTO_ACTION_D;
		ids[4] = (uint16_t)PROTO_ACTION_HARVEST;
		fill_plains(terrain);
		terrain[0][0] = PROTO_TERRAIN_WATER;
		terrain[0][2] = PROTO_TERRAIN_MOUNTAIN;
		gn = 0;
		for (y = 8; y >= 0; y--) {
			char glyphs[9];
			int i;

			memset(glyphs, ',', sizeof glyphs);
			if (y == 0) {
				glyphs[0] = '~';
				glyphs[1] = '8';
				glyphs[2] = '^';
			}
			for (i = 0; i < 9; i++)
				grid[gn++] = glyphs[i];
			grid[gn++] = '\n';
		}
		grid[gn] = '\0';
		memcpy(hall_grid, grid, gn + 1);
		hall_row = strstr(hall_grid, "~8^");
		check(hall_row != NULL, "play ruleset6 hall row");
		if (hall_row != NULL)
			hall_row[2] = '#';
		if (write_fd_all(master, "rAj") != 0 ||
		    !stayed_quiet(game_fd, 120) ||
		    write_fd_all(master, "a") != 0 ||
		    read_some(game_fd, cmd, sizeof cmd, &cmd_n) != 0) {
			check(0, "play ruleset6 water");
			goto done;
		}
		check_command(cmd, cmd_n, account, (uint16_t)PROTO_ACTION_A, 1);
		write_result_frame(game_fd, (uint16_t)PROTO_ACTION_A,
				   (uint16_t)PROTO_RESULT_REJECTED, PROTO_TERRAIN_WATER);
		put_entity(&objs[0], 1, 1, 0, 51);
		put_entity(&objs[1], PROTO_PLAYER_OBJECT_BASE + account, 1, 0, 30);
		name_id = 1;
		name_text = "deer";
		write_ruleset6(game_fd, 2, 8, terrain, objs, 2, ids, 5, &name_id,
			       &name_text, 1, NULL, 0, 0);
		if (wait_marks(child.err_fd, master, &cap, ++marks) != 0 ||
		    write_fd_all(master, "h") != 0 ||
		    read_some(game_fd, cmd, sizeof cmd, &cmd_n) != 0) {
			check(0, "play ruleset6 harvest");
			goto done;
		}
		check_command(cmd, cmd_n, account, (uint16_t)PROTO_ACTION_HARVEST, 1);
		write_result_frame(game_fd, (uint16_t)PROTO_ACTION_HARVEST,
				   (uint16_t)PROTO_RESULT_OK, 0);
		put_entity(&objs[0], 2, 2, 0, 20);
		put_entity(&objs[1], PROTO_PLAYER_OBJECT_BASE + account, 1, 0, 30);
		name_id = 2;
		name_text = "hall";
		ids[0] = (uint16_t)PROTO_ACTION_DEPOSIT;
		write_ruleset6(game_fd, 3, 9, terrain, objs, 2, ids, 1, &name_id,
			       &name_text, 1, held, 2, 0);
		if (wait_marks(child.err_fd, master, &cap, ++marks) != 0) {
			check(0, "play ruleset6 redraw");
			goto done;
		}
		/* South leaves the window. North is plains and would send. */
		if (write_fd_all(master, "sh3") != 0 ||
		    !stayed_quiet(game_fd, 120)) {
			check(0, "play ruleset6 unafforded move");
			goto done;
		}
		if (write_fd_all(master, "2") != 0 ||
		    wait_marks(child.err_fd, master, &cap, ++marks) != 0) {
			check(0, "play ruleset6 select");
			goto done;
		}
		if (write_fd_all(master, "b") != 0 ||
		    read_some(game_fd, cmd, sizeof cmd, &cmd_n) != 0) {
			check(0, "play ruleset6 deposit");
			goto done;
		}
		check_command(cmd, cmd_n, account, (uint16_t)PROTO_ACTION_DEPOSIT, 1001);
		write_result_frame(game_fd, (uint16_t)PROTO_ACTION_DEPOSIT,
				   (uint16_t)PROTO_RESULT_OK, 0);
		write_result_frame(game_fd, (uint16_t)PROTO_ACTION_HARVEST,
				   (uint16_t)PROTO_RESULT_FULL, 0);
		write_result_frame(game_fd, (uint16_t)PROTO_ACTION_DEPOSIT,
				   (uint16_t)PROTO_RESULT_NOT_AFFORDED, 0);
		write_ruleset6(game_fd, 4, 10, terrain, objs, 2, ids, 1, &name_id,
			       &name_text, 1, held, 2, 0);
		if (wait_marks(child.err_fd, master, &cap, ++marks) != 0) {
			check(0, "play ruleset6 deposit redraw");
			goto done;
		}
		write_chat_frame(game_fd, 42, PROTO_CHAT_WORLD, 0, "Ada", "hello");
		if (wait_marks(child.err_fd, master, &cap, ++marks) != 0) {
			check(0, "play ruleset6 chat");
			goto done;
		}
		if (write_fd_all(master, "\nhello\n") != 0 ||
		    read_some(game_fd, said,
			      sizeof(struct proto_frame) + sizeof(struct proto_chat) + 5,
			      &said_n) != 0) {
			check(0, "play ruleset6 world send");
			goto done;
		}
		check_chat(said, said_n, account, PROTO_CHAT_WORLD, 0, "hello", "bob", NULL);
		if (write_fd_all(master, "\n/team go\n") != 0 ||
		    read_some(game_fd, said,
			      sizeof(struct proto_frame) + sizeof(struct proto_chat) + 2,
			      &said_n) != 0) {
			check(0, "play ruleset6 team send");
			goto done;
		}
		check_chat(said, said_n, account, PROTO_CHAT_TEAM, 0, "go", "bob", NULL);
		if (write_fd_all(master, "\nagain\n") != 0 ||
		    read_some(game_fd, said,
			      sizeof(struct proto_frame) + sizeof(struct proto_chat) + 5,
			      &said_n) != 0) {
			check(0, "play ruleset6 team again");
			goto done;
		}
		check_chat(said, said_n, account, PROTO_CHAT_TEAM, 0, "again", "bob", NULL);
		if (write_fd_all(master, "\n/whisper bob hi\n") != 0 ||
		    read_some(game_fd, said,
			      sizeof(struct proto_frame) + sizeof(struct proto_chat) + 2,
			      &said_n) != 0) {
			check(0, "play ruleset6 whisper");
			goto done;
		}
		check_chat(said, said_n, account, PROTO_CHAT_WHISPER, 0, "hi", "bob", "bob");
		if (write_fd_all(master, "/world hi\n") != 0 ||
		    read_some(game_fd, said,
			      sizeof(struct proto_frame) + sizeof(struct proto_chat) + 2,
			      &said_n) != 0) {
			check(0, "play ruleset6 slash world");
			goto done;
		}
		check_chat(said, said_n, account, PROTO_CHAT_WORLD, 0, "hi", "bob", NULL);
		if (write_fd_all(master, "/nope\n") != 0 ||
		    wait_marks(child.err_fd, master, &cap, ++marks) != 0 ||
		    !stayed_quiet(game_fd, 120)) {
			check(0, "play ruleset6 unknown slash");
			goto done;
		}
		if (write_fd_all(master, "q\n") != 0) {
			check(0, "play ruleset6 quit");
			goto done;
		}
		if (wait_fd(game_fd, POLLIN, 2000) <= 0)
			check(0, "play ruleset6 client did not close");
		else {
			uint8_t sink;
			ssize_t got = recv(game_fd, &sink, 1, 0);

			check(got == 0, "play ruleset6 closed");
		}
		if (finish_child(&child, &cap, 2000) != 0)
			check(0, "play ruleset6 child");
		finished = 1;
		if (snprintf(transcript, sizeof transcript,
			     "tick 7\nleaf 0 (1,0)\n%s"
			     "affordances\n"
			     "N -> (1,1)\n"
			     "E -> (2,0)\n"
			     "S -> (1,-1)\n"
			     "W -> (0,0)\n"
			     "h deer (1,0)\n"
			     "results\ncargo:\nempty\n"
			     "\ntick 8\nleaf 0 (1,0)\n%s"
			     "affordances\n"
			     "N -> (1,1)\n"
			     "E -> (2,0)\n"
			     "S -> (1,-1)\n"
			     "W -> (0,0)\n"
			     "h deer (1,0)\n"
			     "results\nA rejected water\ncargo:\nempty\n"
			     "\ntick 9\nleaf 0 (1,0)\n%s"
			     "affordances\n"
			     "N -> (1,1)\n"
			     "b meat (2,0)\n"
			     "b hide (2,0)\n"
			     "results\nA rejected water\nharvest ok\n"
			     "cargo:\n"
			     "> meat kind 11 qty 1 id 1000\n"
			     "  hide kind 12 qty 1 id 1001\n"
			     "\ntick 9\nleaf 0 (1,0)\n%s"
			     "affordances\n"
			     "N -> (1,1)\n"
			     "b meat (2,0)\n"
			     "b hide (2,0)\n"
			     "results\nA rejected water\nharvest ok\n"
			     "cargo:\n"
			     "  meat kind 11 qty 1 id 1000\n"
			     "> hide kind 12 qty 1 id 1001\n"
			     "\ntick 10\nleaf 0 (1,0)\n%s"
			     "affordances\n"
			     "N -> (1,1)\n"
			     "b meat (2,0)\n"
			     "b hide (2,0)\n"
			     "results\nA rejected water\nharvest ok\n"
			     "deposit ok\nharvest full\ndeposit not afforded\n"
			     "cargo:\n"
			     "  meat kind 11 qty 1 id 1000\n"
			     "> hide kind 12 qty 1 id 1001\n"
			     "\ntick 10\nleaf 0 (1,0)\n%s"
			     "affordances\n"
			     "N -> (1,1)\n"
			     "b meat (2,0)\n"
			     "b hide (2,0)\n"
			     "results\nA rejected water\nharvest ok\n"
			     "deposit ok\nharvest full\ndeposit not afforded\n"
			     "Ada: hello\n"
			     "cargo:\n"
			     "  meat kind 11 qty 1 id 1000\n"
			     "> hide kind 12 qty 1 id 1001\n"
			     "\ntick 10\nleaf 0 (1,0)\n%s"
			     "affordances\n"
			     "N -> (1,1)\n"
			     "b meat (2,0)\n"
			     "b hide (2,0)\n"
			     "results\nA rejected water\nharvest ok\n"
			     "deposit ok\nharvest full\ndeposit not afforded\n"
			     "Ada: hello\n"
			     "unknown slash command\n"
			     "cargo:\n"
			     "  meat kind 11 qty 1 id 1000\n"
			     "> hide kind 12 qty 1 id 1001\n"
			     "end program\n",
			     grid, grid, hall_grid, hall_grid, hall_grid, hall_grid, hall_grid) >= (int)sizeof transcript)
			check(0, "play ruleset6 transcript fits");
		check(cap.status == 0, "play ruleset6 exits 0");
		check_transcript(&cap, transcript, "play ruleset6 transcript");
		check(strstr(cap.out, "~8^") != NULL, "play ruleset6 glyph stayed");
		check(strstr(cap.out, "~8#") != NULL, "play ruleset6 hall glyph");
		check(strstr(cap.err, "client: view failed\n") == NULL,
		      "play ruleset6 stays up");
		goto done;
	}
	if (kind == 3 || kind == 4) {
		size_t tn = 0;
		int px2 = kind == 4 ? 1 : 2;
		const char *afford2 = kind == 4 ? "E -> (2,0)\n" : "E -> (3,0)\n";
		int k;

		if (kind == 4)
			write_plains(game_fd, 1, 99, 2, 0, -1, east_only, 1);
		write_plains(game_fd, 2, 2, px2, 0, -1, east_only, 1);
		if (wait_marks(child.err_fd, master, &cap, ++marks) != 0 ||
		    !socket_quiet(game_fd) ||
		    write_fd_all(master, "q\n") != 0) {
			check(0, "play push");
			goto done;
		}
		if (wait_fd(game_fd, POLLIN, 2000) <= 0)
			check(0, "play push client did not close");
		else {
			uint8_t sink;
			ssize_t got = recv(game_fd, &sink, 1, 0);

			check(got == 0, "play push closed");
		}
		if (finish_child(&child, &cap, 2000) != 0)
			check(0, "play push child");
		finished = 1;
		if (append_screen(transcript, sizeof transcript, &tn, 1, 1, 0, -1,
				  NULL, "E -> (2,0)\n") != 0 ||
		    tn + 1 >= sizeof transcript) {
			check(0, "play push screen");
		} else {
			transcript[tn++] = '\n';
			transcript[tn] = '\0';
			k = 0;
			if (append_screen(transcript, sizeof transcript, &tn, 2, px2, 0,
					  -1, NULL, afford2) != 0)
				check(0, "play push next");
			else
				k = snprintf(transcript + tn, sizeof transcript - tn,
					     "end program\n");
			if (k < 0 || tn + (size_t)k >= sizeof transcript)
				check(0, "play push end");
		}
		check(cap.status == 0, "play push exits 0");
		check_transcript(&cap, transcript, "play push transcript");
		check(strstr(cap.err, "client: view failed\n") == NULL,
		      "play push stays up");
		goto done;
	}
	if (kind == 39) {
		struct proto_map_object objs[1];
		uint32_t terrain[9][9];
		size_t tn = 0;
		int k = 0;
		uint8_t sink;
		ssize_t got;

		if (write_fd_all(master, "d") != 0 || !stayed_quiet(game_fd, 120)) {
			check(0, "paused step stays quiet");
			goto done;
		}
		fill_plains(terrain);
		put_entity(&objs[0], PROTO_PLAYER_OBJECT_BASE + account, 1, 0, 30);
		write_ruleset6(game_fd, 2, 2, terrain, objs, 1, NULL, 0, NULL, NULL, 0, NULL, 0, 0);
		if (wait_marks(child.err_fd, master, &cap, ++marks) != 0 ||
		    write_fd_all(master, "d") != 0 ||
		    read_some(game_fd, cmd, sizeof cmd, &cmd_n) != 0) {
			check(0, "unpaused step");
			goto done;
		}
		check_command(cmd, cmd_n, account, (uint16_t)PROTO_ACTION_D, 1);
		if (write_fd_all(master, "q\n") != 0) {
			check(0, "pause step quit");
			goto done;
		}
		if (wait_fd(game_fd, POLLIN, 2000) <= 0)
			check(0, "pause step client did not close");
		else {
			got = recv(game_fd, &sink, 1, 0);
			check(got == 0, "pause step closed");
		}
		if (finish_child(&child, &cap, 2000) != 0)
			check(0, "pause step child");
		finished = 1;
		if (append_fixed_screen(transcript, sizeof transcript, &tn, 1, 1, 0, -1,
					"none\n") != 0 ||
		    tn + 1 >= sizeof transcript) {
			check(0, "paused step screen");
		} else {
			transcript[tn++] = '\n';
			transcript[tn] = '\0';
			if (append_screen(transcript, sizeof transcript, &tn, 2, 1, 0, -1, NULL,
					  "none\n") != 0)
				check(0, "unpaused step screen");
			else
				k = snprintf(transcript + tn, sizeof transcript - tn,
					     "end program\n");
			if (k < 0 || tn + (size_t)k >= sizeof transcript)
				check(0, "pause step end");
		}
		check(cap.status == 0, "pause step exits 0");
		check_transcript(&cap, transcript, "pause step transcript");
		goto done;
	}
	if (write_fd_all(master, "d") != 0 ||
	    read_some(game_fd, cmd, sizeof cmd, &cmd_n) != 0) {
		check(0, "play read east");
		goto done;
	}
	check_command(cmd, cmd_n, account, (uint16_t)PROTO_ACTION_D, 1);
	if (kind == 2) {
		size_t tn = 0;
		int k;
		uint8_t sink;
		ssize_t got;

		if (write_fd_all(master, "q\n") != 0) {
			check(0, "play silence quit");
			goto done;
		}
		if (wait_fd(game_fd, POLLIN, 2000) <= 0)
			check(0, "play silence client did not close");
		else {
			got = recv(game_fd, &sink, 1, 0);
			check(got == 0, "play silence closed");
		}
		if (finish_child(&child, &cap, 2000) != 0)
			check(0, "play silence child");
		finished = 1;
		if (append_screen(transcript, sizeof transcript, &tn, 1, 1, 0, -1,
				  NULL, "E -> (2,0)\n") != 0)
			check(0, "play silence screen");
		k = snprintf(transcript + tn, sizeof transcript - tn, "end program\n");
		if (k < 0 || tn + (size_t)k >= sizeof transcript)
			check(0, "play silence end");
		check(cap.status == 0, "play silence exits 0");
		check_transcript(&cap, transcript, "play silence transcript");
		check(strstr(cap.err, "client: view failed\n") == NULL,
		      "play silence is not a failure");
		goto done;
	}
	if (kind == 5) {
		size_t tn = 0;

		write_reject(game_fd, PROTO_VIEW_REJECT_QUEUE_FULL,
			     (uint16_t)PROTO_ACTION_D);
		if (finish_child(&child, &cap, 2000) != 0)
			check(0, "play full child");
		finished = 1;
		if (append_screen(transcript, sizeof transcript, &tn, 1, 1, 0, -1,
				  NULL, "E -> (2,0)\n") != 0)
			check(0, "play full screen");
		check(cap.status == 1, "play full exits 1");
		check_transcript(&cap, transcript, "play full transcript");
		check(strstr(cap.out, "command refused\n") == NULL,
		      "play full is not a refusal");
		check(strstr(cap.err, "client: view failed\n") != NULL,
		      "play full reason");
		goto done;
	}
	if (kind == 1) {
		size_t tn = 0;
		int k = 0;
		uint8_t sink;
		ssize_t got;

		write_reject(game_fd, PROTO_VIEW_REJECT_NOT_ALLOWED,
			     (uint16_t)PROTO_ACTION_D);
		if (wait_marks(child.err_fd, master, &cap, ++marks) != 0 ||
		    !socket_quiet(game_fd) ||
		    write_fd_all(master, "q\n") != 0) {
			check(0, "play reject continue");
			goto done;
		}
		if (wait_fd(game_fd, POLLIN, 2000) <= 0)
			check(0, "play reject client did not close");
		else {
			got = recv(game_fd, &sink, 1, 0);
			check(got == 0, "play reject closed");
		}
		if (finish_child(&child, &cap, 2000) != 0)
			check(0, "play reject child");
		finished = 1;
		if (append_screen(transcript, sizeof transcript, &tn, 1, 1, 0, -1,
				  NULL, "E -> (2,0)\n") != 0 ||
		    tn + 1 >= sizeof transcript) {
			check(0, "play reject screen");
		} else {
			transcript[tn++] = '\n';
			transcript[tn] = '\0';
			if (append_screen(transcript, sizeof transcript, &tn, 1, 1, 0,
					  -1, "command refused", "E -> (2,0)\n") != 0)
				check(0, "play reject status");
			else
				k = snprintf(transcript + tn, sizeof transcript - tn,
					     "end program\n");
			if (k < 0 || tn + (size_t)k >= sizeof transcript)
				check(0, "play reject end");
		}
		check(cap.status == 0, "play reject exits 0");
		check_transcript(&cap, transcript, "play reject transcript");
		check(strstr(cap.err, "client: command refused\n") == NULL,
		      "play reject stays on stdout");
		goto done;
	}
	if (kind == 6) {
		size_t tn = 0;
		int k = 0;

		write_plains(game_fd, 2, 2, 1, 0, 0, east_only, 1);
		if (wait_marks(child.err_fd, master, &cap, ++marks) != 0 ||
		    write_fd_all(master, "q\n") != 0) {
			check(0, "play body quit");
			goto done;
		}
		if (wait_fd(game_fd, POLLIN, 2000) <= 0)
			check(0, "play body client did not close");
		else {
			uint8_t sink;
			ssize_t got = recv(game_fd, &sink, 1, 0);

			check(got == 0, "play body closed");
		}
		if (finish_child(&child, &cap, 2000) != 0)
			check(0, "play body child");
		finished = 1;
		if (append_screen(transcript, sizeof transcript, &tn, 1, 0, 0, 0,
				  NULL, "E -> (1,0)\n") != 0 ||
		    tn + 1 >= sizeof transcript) {
			check(0, "play body screen");
		} else {
			transcript[tn++] = '\n';
			transcript[tn] = '\0';
			if (append_screen(transcript, sizeof transcript, &tn, 2, 1, 0, 0,
					  NULL, "E -> (2,0)\n") != 0)
				check(0, "play body next");
			else
				k = snprintf(transcript + tn, sizeof transcript - tn,
					     "end program\n");
			if (k < 0 || tn + (size_t)k >= sizeof transcript)
				check(0, "play body end");
		}
		check(cap.status == 0, "play body exits 0");
		check_transcript(&cap, transcript, "play body transcript");
		goto done;
	}
	write_plains(game_fd, 2, 2, 2, 0, -1, north_only, 1);
	if (wait_marks(child.err_fd, master, &cap, ++marks) != 0 ||
	    write_fd_all(master, "w") != 0 ||
	    read_some(game_fd, cmd, sizeof cmd, &cmd_n) != 0) {
		check(0, "play read north");
		goto done;
	}
	check_command(cmd, cmd_n, account, (uint16_t)PROTO_ACTION_W, 1);
	write_plains(game_fd, 3, 3, 1, 0, -1, east_only, 1);
	if (wait_marks(child.err_fd, master, &cap, ++marks) != 0 ||
	    write_fd_all(master, "q\n") != 0) {
		check(0, "play quit");
		goto done;
	}
	{
		uint8_t sink;
		ssize_t got;

		if (wait_fd(game_fd, POLLIN, 2000) <= 0)
			check(0, "play client did not close");
		else {
			got = recv(game_fd, &sink, 1, 0);
			check(got == 0, "play closed");
		}
	}
	if (finish_child(&child, &cap, 2000) != 0)
		check(0, "play child");
	finished = 1;
	{
		size_t tn = 0;
		int k = 0;

		if (append_screen(transcript, sizeof transcript, &tn, 1, 1, 0, -1,
				  NULL, "E -> (2,0)\n") != 0 ||
		    tn + 1 >= sizeof transcript) {
			check(0, "play screen");
		} else {
			transcript[tn++] = '\n';
			transcript[tn] = '\0';
			if (append_screen(transcript, sizeof transcript, &tn, 2, 2, 0,
					  -1, NULL, "N -> (2,1)\n") != 0 ||
			    tn + 1 >= sizeof transcript) {
				check(0, "play north screen");
			} else {
				transcript[tn++] = '\n';
				transcript[tn] = '\0';
				if (append_screen(transcript, sizeof transcript, &tn, 3,
						  1, 0, -1, NULL, "E -> (2,0)\n") != 0)
					check(0, "play last screen");
				else
					k = snprintf(transcript + tn,
						     sizeof transcript - tn,
						     "end program\n");
				if (k < 0 || tn + (size_t)k >= sizeof transcript)
					check(0, "play end");
			}
		}
	}
	check(cap.status == 0, "play exits 0");
	check_transcript(&cap, transcript, "play transcript");
	check(strstr(cap.err, "account 8\n") != NULL, "play stderr account");
	check_hidden(&cap, "a&b");
	check_hidden(&cap, hex);
	check_session_file(home, account, key);
done:
	if (started && !finished)
		finish_child(&child, &cap, 200);
	if (game_fd >= 0)
		close(game_fd);
	if (http_fd >= 0)
		close(http_fd);
	if (list_fd >= 0)
		close(list_fd);
	if (http_l >= 0)
		close(http_l);
	if (game_l >= 0)
		close(game_l);
	if (slave >= 0)
		close(slave);
	if (master >= 0)
		close(master);
	unsetenv("GAME_HOME");
	if (conf_made) {
		unsetenv("CLIENT_CONFIG");
		unlink(conf_path);
	}
	remove_tree(home, account);
}

static void test_gm_admin_ok(void)
{
	struct proto_gm_admin row;

	memset(&row, 0, sizeof row);
	row.op = (uint16_t)PROTO_GM_SLOTS;
	row.worker_len = 7;
	memcpy(row.worker, "worker1", 7);
	check(proto_gm_admin_ok(&row), "slots admin ok");
	row.key_len = 1;
	row.key[0] = 'a';
	check(!proto_gm_admin_ok(&row), "slots key rejected");
	memset(&row, 0, sizeof row);
	row.op = (uint16_t)PROTO_GM_UNLOAD;
	row.worker_len = 7;
	memcpy(row.worker, "worker1", 7);
	check(!proto_gm_admin_ok(&row), "unload worker rejected");
	memset(&row, 0, sizeof row);
	row.op = (uint16_t)PROTO_GM_UNLOAD;
	row.key_len = 10;
	memcpy(row.key, "testagent1", 10);
	row.script_len = 13;
	memcpy(row.script, "soldier-elite", 13);
	row.ordinal = 0;
	check(!proto_gm_admin_ok(&row), "unload ordinal rejected");
	row.ordinal = 12;
	check(proto_gm_admin_ok(&row), "unload ok");
	row.kind = 2;
	check(!proto_gm_admin_ok(&row), "unload kind rejected");
	memset(&row, 0, sizeof row);
	row.op = (uint16_t)PROTO_GM_LOAD;
	row.key_len = 10;
	memcpy(row.key, "testagent1", 10);
	row.script_len = 7;
	memcpy(row.script, "harvest", 7);
	check(!proto_gm_admin_ok(&row), "load rate rejected");
	row.reserved1 = 20;
	check(proto_gm_admin_ok(&row), "load ok");
	row.reserved1 = 100;
	check(proto_gm_admin_ok(&row), "load fast ok");
	row.reserved1 = 101;
	check(!proto_gm_admin_ok(&row), "load rate high rejected");
	row.reserved1 = 20;
	row.kind = 2;
	check(!proto_gm_admin_ok(&row), "load kind rejected");
	row.kind = 0;
	row.op = (uint16_t)PROTO_GM_LOAD_NEW;
	check(proto_gm_admin_ok(&row), "load new ok");
	row.ordinal = 1;
	check(!proto_gm_admin_ok(&row), "load new ordinal rejected");
	row.ordinal = 0;
	row.op = (uint16_t)PROTO_GM_LOAD;
	row.reserved1 = 0;
	check(!proto_gm_admin_ok(&row), "load reserved rejected");
	row.reserved1 = 20;
	row.worker_len = 7;
	memcpy(row.worker, "worker1", 7);
	check(!proto_gm_admin_ok(&row), "load worker rejected");
	row.worker_len = 0;
	memset(row.worker, 0, sizeof row.worker);
	row.script[3] = ' ';
	check(!proto_gm_admin_ok(&row), "load script rejected");
}

static void write_gm_reply(int fd, const char *text)
{
	struct proto_gm_reply body;
	size_t n;

	memset(&body, 0, sizeof body);
	n = strlen(text);
	if (n > PROTO_GM_TEXT_MAX)
		n = PROTO_GM_TEXT_MAX;
	body.op = (uint16_t)PROTO_GM_SLOTS;
	body.status = 0;
	body.text_len = (uint16_t)n;
	memcpy(body.text, text, n);
	write_view_msg(fd, (uint16_t)PROTO_VIEW_GM_REPLY, PROTO_VIEW_MAGIC, &body,
		       sizeof body);
}

static void check_gm_name(const uint8_t *bytes, uint8_t len, const char *expect, const char *label)
{
	size_t n;

	if (expect == NULL || expect[0] == '\0') {
		check(len == 0, label);
		return;
	}
	n = strlen(expect);
	check(len == n && memcmp(bytes, expect, n) == 0, label);
}

static void check_gm_admin(const uint8_t *msg, size_t n, uint16_t op, uint8_t kind,
			   uint8_t rate, uint32_t ordinal, const char *worker,
			   const char *key, const char *script)
{
	struct proto_frame frame;
	struct proto_gm_admin body;

	check(n == sizeof frame + sizeof body, "gm length");
	if (n < sizeof frame + sizeof body)
		return;
	memcpy(&frame, msg, sizeof frame);
	memcpy(&body, msg + sizeof frame, sizeof body);
	check(frame.magic == PROTO_VIEW_MAGIC, "gm magic");
	check(frame.version == (uint16_t)PROTO_LAYOUT_VERSION, "gm version");
	check(frame.type == (uint16_t)PROTO_VIEW_GM, "gm type");
	check(frame.nbytes == sizeof body, "gm nbytes");
	check(frame.reserved == 0, "gm reserved");
	check(proto_gm_admin_ok(&body), "gm admin ok");
	check(body.op == op, "gm op");
	check(body.kind == kind, "gm kind");
	check(body.reserved1 == rate, "gm rate");
	check(body.ordinal == ordinal, "gm ordinal");
	check_gm_name(body.worker, body.worker_len, worker, "gm worker");
	check_gm_name(body.key, body.key_len, key, "gm key");
	check_gm_name(body.script, body.script_len, script, "gm script");
}

/* kind 0 prints a slots reply and a local bad line. kind 1 sends
 * slots, unload, and load. kind 2 is a player: ':' does not open
 * the line, and q still quits. kind 3 spawns by display name.
 * kind 4 is an ambiguous name. kind 5 sends the four-token form.
 * kind 6 learns the name from a load reply.
 */
static void test_gm_session(int kind)
{
	static const char conf[] =
		"PROTO_ACTION_W=w\n"
		"PROTO_ACTION_A=a\n"
		"PROTO_ACTION_S=s\n"
		"PROTO_ACTION_D=d\n"
		"PROTO_ACTION_HARVEST=h\n"
		"PROTO_ACTION_DEPOSIT=j\n"
		"QUIT=q\n"
		"SAY=m\n";
	char home[] = "/tmp/game-lab.XXXXXX";
	char conf_path[] = "/tmp/client-gm-XXXXXX";
	char origin[64];
	char body[256];
	char hex[65];
	char req[2048];
	uint8_t key[PROTO_TOKEN_BYTES];
	uint8_t msg[128];
	uint8_t frame[sizeof(struct proto_frame) + sizeof(struct proto_gm_admin)];
	struct child child;
	struct captured cap;
	uint16_t http_port = 0;
	uint16_t game_port = 0;
	uint16_t east_only[1];
	int http_l = -1;
	int game_l = -1;
	int list_fd = -1;
	int http_fd = -1;
	int game_fd = -1;
	int master = -1;
	int slave = -1;
	int started = 0;
	int finished = 0;
	int conf_made = 0;
	int marks = 1;
	int cfd;
	size_t req_n = 0;
	size_t n = 0;
	size_t frame_n = 0;
	const uint64_t account = 8;
	const uint64_t game = 16;
	uint16_t hello_kind = kind == 2 ? (uint16_t)PROTO_ACCOUNT_PLAYER
				       : (uint16_t)PROTO_ACCOUNT_GAME_MASTER;
	char *av[10];
	ssize_t wrote;

	east_only[0] = (uint16_t)PROTO_ACTION_D;
	with_home(home);
	if (home[0] == '\0')
		return;
	fill_key(key, 0x5a);
	put_hex(key, hex, 0);
	hex[64] = '\0';
	http_l = listen_local(&http_port);
	game_l = listen_local(&game_port);
	check(http_l >= 0 && game_l >= 0, "gm listen");
	if (http_l < 0 || game_l < 0 || open_pty(&master, &slave) != 0) {
		check(0, "gm pty");
		goto done;
	}
	cfd = mkstemp(conf_path);
	if (cfd < 0) {
		check(0, "gm config");
		goto done;
	}
	wrote = write(cfd, conf, sizeof conf - 1);
	if (wrote < 0 || (size_t)wrote != sizeof conf - 1) {
		close(cfd);
		unlink(conf_path);
		check(0, "gm config write");
		goto done;
	}
	if (close(cfd) != 0) {
		unlink(conf_path);
		check(0, "gm config write");
		goto done;
	}
	setenv("CLIENT_CONFIG", conf_path, 1);
	conf_made = 1;
	snprintf(body, sizeof body, "key %s\nhost 127.0.0.1\nport %u\n", hex,
		 (unsigned)game_port);
	snprintf(origin, sizeof origin, "http://127.0.0.1:%u", (unsigned)http_port);
	av[0] = game_bin;
	av[1] = "--web";
	av[2] = origin;
	av[3] = "--username";
	av[4] = "alice";
	av[5] = "--password";
	av[6] = "a&b";
	av[7] = "--game";
	av[8] = "alpha";
	av[9] = NULL;
	setenv("GAME_HOME", home, 1);
	memset(&cap, 0, sizeof cap);
	if (start_child_in(av, &child, slave, -1) != 0) {
		check(0, "gm start");
		goto done;
	}
	started = 1;
	close(slave);
	slave = -1;
	if (serve_list(http_l, http_port, "id 16 name alpha\n", &list_fd) != 0) {
		check(0, "gm game list");
		goto done;
	}
	if (wait_fd(http_l, POLLIN, 2000) <= 0) {
		check(0, "gm accept timed out");
		goto done;
	}
	http_fd = accept(http_l, NULL, NULL);
	if (http_fd < 0 || read_http_request(http_fd, req, sizeof req, &req_n) != 0) {
		check(0, "gm read request");
		goto done;
	}
	check_http_closed(list_fd);
	check_join_request(req, http_port);
	if (write_http(http_fd, 200, "OK", body) != 0) {
		check(0, "gm write join");
		goto done;
	}
	if (wait_fd(game_l, POLLIN, 2000) <= 0) {
		check(0, "gm game port timed out");
		goto done;
	}
	game_fd = accept(game_l, NULL, NULL);
	if (game_fd < 0) {
		check(0, "gm game accept");
		goto done;
	}
	check_http_closed(http_fd);
	if (read_some(game_fd, msg,
		      sizeof(struct proto_frame) + sizeof(struct proto_login_key),
		      &n) != 0) {
		check(0, "gm read login");
		goto done;
	}
	check_login_frame(msg, n, key);
	write_hello_kind(game_fd, account, game, 0, hello_kind);
	write_plains(game_fd, 1, 1, 1, 0, -1, east_only, 1);
	if (wait_marks(child.err_fd, master, &cap, marks) != 0) {
		check(0, "gm first prompt");
		goto done;
	}
	if (kind == 2) {
		uint8_t sink;
		ssize_t got;

		if (write_fd_all(master, ":") != 0 || !stayed_quiet(game_fd, 150)) {
			check(0, "gm player colon");
			goto done;
		}
		if (write_fd_all(master, "q\n") != 0) {
			check(0, "gm player quit");
			goto done;
		}
		if (wait_fd(game_fd, POLLIN, 2000) <= 0) {
			check(0, "gm player did not close");
			goto done;
		}
		got = recv(game_fd, &sink, 1, 0);
		check(got == 0, "gm player closed");
		if (finish_child(&child, &cap, 2000) != 0)
			check(0, "gm player child");
		finished = 1;
		check(cap.status == 0, "gm player exits 0");
		check(strstr(cap.out, "bad gm command\n") == NULL, "gm player no editor");
		goto done;
	}
	if (kind == 0) {
		write_gm_reply(game_fd, "0 empty\n1 testagent1 harvest-1 harvest id 4 ready\n");
		if (wait_marks(child.err_fd, master, &cap, ++marks) != 0) {
			check(0, "gm reply prompt");
			goto done;
		}
		if (write_fd_all(master, ":nope\n") != 0 || !stayed_quiet(game_fd, 200)) {
			check(0, "gm bad line sent nothing");
			goto done;
		}
		if (write_fd_all(master, "q\n") != 0) {
			check(0, "gm show quit");
			goto done;
		}
		if (wait_fd(game_fd, POLLIN, 2000) <= 0) {
			check(0, "gm show did not close");
			goto done;
		}
		{
			uint8_t sink;
			ssize_t got = recv(game_fd, &sink, 1, 0);

			check(got == 0, "gm show closed");
		}
		if (finish_child(&child, &cap, 2000) != 0)
			check(0, "gm show child");
		finished = 1;
		check(cap.status == 0, "gm show exits 0");
		check(strstr(cap.out, "results\n0 empty\n1 testagent1 harvest-1 harvest id 4 ready\n") != NULL,
		      "gm reply lines");
		check(strstr(cap.out, "bad gm command\n") != NULL, "gm bad command");
		goto done;
	}
	if (kind == 3 || kind == 4 || kind == 5 || kind == 6) {
		char screen[8192];
		size_t screen_n = 0;
		size_t held = 0;
		size_t cmd_len = sizeof(struct proto_frame) + sizeof(struct proto_view_command);

		screen[0] = '\0';
		if (kind == 3 || kind == 4) {
			const char *grid = kind == 3
				? "1 testagent1 harvest-1 harvest id 4 ready\n"
				: "1 testagent1 harvest-1 harvest id 4 ready\n"
				  "2 testagent2 harvest-1 harvest id 9 ready\n";

			write_gm_reply(game_fd, grid);
			if (wait_marks(child.err_fd, master, &cap, ++marks) != 0) {
				check(0, "spawn grid prompt");
				goto done;
			}
		}
		if (kind == 6) {
			write_gm_reply(game_fd,
				       "load testagent1 haul worker1 slot 0 haul-2 id 9 status 0\n");
			if (wait_marks(child.err_fd, master, &cap, ++marks) != 0) {
				check(0, "spawn load prompt");
				goto done;
			}
		}
		if (kind == 5) {
			if (write_fd_all(master, ":birth 4 40 3 4\n") != 0 ||
			    read_some(game_fd, frame, cmd_len, &frame_n) != 0) {
				check(0, "spawn immediate");
				goto done;
			}
			check_aimed(frame, frame_n, account, (uint16_t)PROTO_ACTION_SPAWNUNIT,
				    3, 4, 4);
			check_designation(frame, frame_n, 40);
			if (write_fd_all(master, ":birth 4\n") != 0 ||
			    !stayed_quiet(game_fd, 200) ||
			    wait_marks(child.err_fd, master, &cap, ++marks) != 0 ||
			    write_fd_all(master, ":birth foo\n") != 0 ||
			    !stayed_quiet(game_fd, 200) ||
			    wait_marks(child.err_fd, master, &cap, ++marks) != 0) {
				check(0, "spawn bare name");
				goto done;
			}
			drain_out(child.out_fd, screen, sizeof screen, &screen_n);
			check(count_of(screen, "bad gm command\n") >= 2, "spawn bare stays bad");
		} else if (kind == 4) {
			if (write_fd_all(master, ":birth harvest-1 40\n") != 0 ||
			    !stayed_quiet(game_fd, 200) ||
			    wait_marks(child.err_fd, master, &cap, ++marks) != 0) {
				check(0, "spawn ambiguous line");
				goto done;
			}
			drain_out(child.out_fd, screen, sizeof screen, &screen_n);
			check(strstr(screen, "birth harvest-1 ambiguous\n") != NULL,
			      "spawn ambiguous");
			check(strstr(screen, "\n(1,0)\n") == NULL,
			      "spawn ambiguous has no cursor");
		} else {
			const char *typed = kind == 6 ? ":birth haul-2 50\n"
						      : ":birth harvest-1 40\n";
			uint16_t designation = kind == 6 ? 50 : 40;
			uint64_t target = kind == 6 ? 9 : 4;

			if (write_fd_all(master, typed) != 0 || !stayed_quiet(game_fd, 200) ||
			    wait_marks(child.err_fd, master, &cap, ++marks) != 0) {
				check(0, "spawn name quiet");
				goto done;
			}
			drain_out(child.out_fd, screen, sizeof screen, &screen_n);
			check(strstr(screen, "\n(1,0)\n") != NULL, "spawn cursor");
			if (kind == 3) {
				held = screen_n;
				write_plains(game_fd, 2, 2, 1, 0, -1, east_only, 1);
				if (wait_marks(child.err_fd, master, &cap, ++marks) != 0 ||
				    !stayed_quiet(game_fd, 200)) {
					check(0, "spawn snapshot quiet");
					goto done;
				}
				drain_out(child.out_fd, screen, sizeof screen, &screen_n);
				check(held < screen_n && strstr(screen + held, "\n(1,0)\n") != NULL,
				      "spawn cursor held");
			}
			if (write_fd_all(master, "\n") != 0 ||
			    read_some(game_fd, frame, cmd_len, &frame_n) != 0) {
				check(0, "spawn place");
				goto done;
			}
			check_aimed(frame, frame_n, account, (uint16_t)PROTO_ACTION_SPAWNUNIT,
				    1, 0, target);
			check_designation(frame, frame_n, designation);
			if (kind == 3) {
				if (wait_marks(child.err_fd, master, &cap, ++marks) != 0) {
					check(0, "spawn placed prompt");
					goto done;
				}
				if (write_fd_all(master, ":birth harvest-1 40 104 104\n") != 0 ||
				    read_some(game_fd, frame, cmd_len, &frame_n) != 0) {
					check(0, "birth name cell");
					goto done;
				}
				check_aimed(frame, frame_n, account, (uint16_t)PROTO_ACTION_SPAWNUNIT,
					    104, 104, 4);
				check_designation(frame, frame_n, 40);
				if (write_fd_all(master, ":birth 11 50\n") != 0 ||
				    !stayed_quiet(game_fd, 200) ||
				    wait_marks(child.err_fd, master, &cap, ++marks) != 0) {
					check(0, "birth id cursor");
					goto done;
				}
				drain_out(child.out_fd, screen, sizeof screen, &screen_n);
				check(strstr(screen, "\n(1,0)\n") != NULL, "birth id cursor mark");
				if (write_fd_all(master, ":birth 11 50 104 104\n") != 0 ||
				    read_some(game_fd, frame, cmd_len, &frame_n) != 0) {
					check(0, "birth id cell");
					goto done;
				}
				check_aimed(frame, frame_n, account, (uint16_t)PROTO_ACTION_SPAWNUNIT,
					    104, 104, 11);
				check_designation(frame, frame_n, 50);
				if (write_fd_all(master, ":birth 11 50 104\n") != 0 ||
				    !stayed_quiet(game_fd, 200) ||
				    wait_marks(child.err_fd, master, &cap, ++marks) != 0) {
					check(0, "birth short");
					goto done;
				}
				drain_out(child.out_fd, screen, sizeof screen, &screen_n);
				check(strstr(screen, "bad gm command\n") != NULL, "birth short note");
				write_gm_reply(game_fd,
					       "unload testagent1 harvest-1 id 4 status 0\n");
				if (wait_marks(child.err_fd, master, &cap, ++marks) != 0 ||
				    write_fd_all(master, ":birth harvest-1 40\n") != 0 ||
				    !stayed_quiet(game_fd, 200) ||
				    wait_marks(child.err_fd, master, &cap, ++marks) != 0) {
					check(0, "spawn after unload");
					goto done;
				}
				drain_out(child.out_fd, screen, sizeof screen, &screen_n);
				check(strstr(screen, "birth harvest-1 unknown\n") != NULL,
				      "spawn unknown");
			}
		}
		if (write_fd_all(master, "q\n") != 0) {
			check(0, "spawn quit");
			goto done;
		}
		if (wait_fd(game_fd, POLLIN, 2000) <= 0) {
			check(0, "spawn did not close");
			goto done;
		}
		{
			uint8_t sink;
			ssize_t got = recv(game_fd, &sink, 1, 0);

			check(got == 0, "spawn closed");
		}
		if (finish_child(&child, &cap, 2000) != 0)
			check(0, "spawn child");
		finished = 1;
		check(cap.status == 0, "spawn exits 0");
		goto done;
	}
	if (write_fd_all(master, ":slots worker1\n") != 0 ||
	    read_some(game_fd, frame, sizeof frame, &frame_n) != 0) {
		check(0, "gm slots send");
		goto done;
	}
	check_gm_admin(frame, frame_n, (uint16_t)PROTO_GM_SLOTS, 0, 0, 0, "worker1", "", "");
	if (write_fd_all(master, ":unload testagent1 soldier-elite-12\n") != 0 ||
	    read_some(game_fd, frame, sizeof frame, &frame_n) != 0) {
		check(0, "gm unload send");
		goto done;
	}
	check_gm_admin(frame, frame_n, (uint16_t)PROTO_GM_UNLOAD, 0, 0, 12, "",
		       "testagent1", "soldier-elite");
	if (write_fd_all(master, ":load 20 testagent1 harvest\n") != 0 ||
	    read_some(game_fd, frame, sizeof frame, &frame_n) != 0) {
		check(0, "gm load send");
		goto done;
	}
	check_gm_admin(frame, frame_n, (uint16_t)PROTO_GM_LOAD, 0, 20, 0, "",
		       "testagent1", "harvest");
	if (write_fd_all(master, ":load 20 testagent1 harvest new\n") != 0 ||
	    read_some(game_fd, frame, sizeof frame, &frame_n) != 0) {
		check(0, "gm load new send");
		goto done;
	}
	check_gm_admin(frame, frame_n, (uint16_t)PROTO_GM_LOAD_NEW, 0, 20, 0, "",
		       "testagent1", "harvest");
	if (write_fd_all(master, ":load 1 testagent1 harvest 3\n") != 0 ||
	    read_some(game_fd, frame, sizeof frame, &frame_n) != 0) {
		check(0, "gm load ordinal send");
		goto done;
	}
	check_gm_admin(frame, frame_n, (uint16_t)PROTO_GM_LOAD, 0, 1, 3, "",
		       "testagent1", "harvest");
	if (write_fd_all(master, ":load testagent1 harvest\n") != 0 ||
	    !stayed_quiet(game_fd, 200)) {
		check(0, "gm load without rate sent nothing");
		goto done;
	}
	if (write_fd_all(master, ":load 101 testagent1 harvest\n") != 0 ||
	    !stayed_quiet(game_fd, 200)) {
		check(0, "gm load high rate sent nothing");
		goto done;
	}
	if (write_fd_all(master, ":unloadagent testagent1\n") != 0 ||
	    !stayed_quiet(game_fd, 200)) {
		check(0, "gm unloadagent sent nothing");
		goto done;
	}
	if (write_fd_all(master, ":loadagent testagent1 harvest\n") != 0 ||
	    !stayed_quiet(game_fd, 200)) {
		check(0, "gm loadagent sent nothing");
		goto done;
	}
	if (write_fd_all(master, ":loadfamily testagent1 soldier\n") != 0 ||
	    !stayed_quiet(game_fd, 200)) {
		check(0, "gm loadfamily sent nothing");
		goto done;
	}
	if (write_fd_all(master, ":unloadfamily soldier-elite-12\n") != 0 ||
	    !stayed_quiet(game_fd, 200)) {
		check(0, "gm unloadfamily sent nothing");
		goto done;
	}
	if (write_fd_all(master, ":load worker1 0 testagent1 1\n") != 0 ||
	    !stayed_quiet(game_fd, 200)) {
		check(0, "gm old load sent nothing");
		goto done;
	}
	if (write_fd_all(master, ":load testagent1 harvest extra\n") != 0 ||
	    !stayed_quiet(game_fd, 200)) {
		check(0, "gm extra token sent nothing");
		goto done;
	}
	if (write_fd_all(master, "q\n") != 0) {
		check(0, "gm send quit");
		goto done;
	}
	if (wait_fd(game_fd, POLLIN, 2000) <= 0) {
		check(0, "gm send did not close");
		goto done;
	}
	{
		uint8_t sink;
		ssize_t got = recv(game_fd, &sink, 1, 0);

		check(got == 0, "gm send closed");
	}
	if (finish_child(&child, &cap, 2000) != 0)
		check(0, "gm send child");
	finished = 1;
	check(cap.status == 0, "gm send exits 0");
done:
	if (started && !finished)
		finish_child(&child, &cap, 200);
	if (game_fd >= 0)
		close(game_fd);
	if (http_fd >= 0)
		close(http_fd);
	if (list_fd >= 0)
		close(list_fd);
	if (http_l >= 0)
		close(http_l);
	if (game_l >= 0)
		close(game_l);
	if (slave >= 0)
		close(slave);
	if (master >= 0)
		close(master);
	unsetenv("GAME_HOME");
	if (conf_made) {
		unsetenv("CLIENT_CONFIG");
		unlink(conf_path);
	}
	remove_tree(home, account);
}

static void test_gm(void)
{
	test_gm_admin_ok();
	test_gm_session(0);
	test_gm_session(1);
	test_gm_session(2);
	test_gm_session(3);
	test_gm_session(4);
	test_gm_session(5);
	test_gm_session(6);
}

int main(int argc, char **argv)
{
	(void)argc;
	set_game_bin(argv[0]);
	unsetenv("CLIENT_CONFIG");
	test_flags();
	test_config();
	test_home();
	test_web_usage();
	test_web_password();
	test_web_down();
	test_web_status(403, "denied\n", "join denied\n");
	test_web_status(400, "nope\n", "bad request\n");
	test_web_bad_body(0);
	test_web_bad_body(1);
	test_web_bad_body(2);
	test_web_session(0);
	test_web_session(1);
	test_web_session(2);
	test_web_session(3);
	test_web_session(4);
	test_web_session(5);
	test_web_session(6);
	test_web_session(8);
	test_web_session(12);
	test_web_session(13);
	test_web_session(16);
	test_web_session(17);
	test_web_session(18);
	test_gm();
	test_play(0);
	test_play(1);
	test_play(2);
	test_play(3);
	test_play(4);
	test_play(5);
	test_play(6);
	test_play(9);
	test_play(10);
	test_play(11);
	test_play(19);
	test_play(20);
	test_play(21);
	test_play(22);
	test_play(23);
	test_play(24);
	test_play(25);
	test_play(26);
	test_play(27);
	test_play(28);
	test_play(29);
	test_play(30);
	test_play(31);
	test_play(32);
	test_play(33);
	test_play(34);
	test_play(35);
	test_play(36);
	test_play(37);
	test_play(38);
	test_play(39);
	test_play(40);
	test_game_usage();
	test_web_game(0);
	test_web_game(1);
	test_web_game(2);
	test_web_game(3);
	test_web_game(4);
	test_web_game(5);
	test_web_game(6);
	test_web_game(7);
	test_web_game(8);
	test_web_pick(0);
	test_web_pick(1);
	test_web_pick(2);
	test_web_prompt_login();
	test_web_prompt_reject("alice!\n", NULL,
			       "client: username must be 1 to 20 letters or digits\n");
	test_web_prompt_reject("alice\n", "\n", "client: password is required\n");
	{
		char long_pass[24];

		memset(long_pass, 'a', 21);
		long_pass[21] = '\n';
		long_pass[22] = '\0';
		test_web_prompt_reject("alice\n", long_pass,
				       "client: password must be one line of 1 to 20 bytes\n");
	}
	if (failures != 0) {
		fprintf(stderr, "%d check%s failed\n", failures,
			failures == 1 ? "" : "s");
		return 1;
	}
	return 0;
}
