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
	char out[1024];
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
		n = snprintf(game_bin, sizeof game_bin, "game");
	else
		n = snprintf(game_bin, sizeof game_bin, "%.*s/game",
			     (int)(slash - argv0), argv0);
	if (n < 0 || (size_t)n >= sizeof game_bin) {
		fprintf(stderr, "fail: game path\n");
		exit(1);
	}
}

/* in_fd < 0 gives the child /dev/null on stdin, so a terminal running
 * the test cannot answer a prompt. A pty slave is passed for the
 * interactive cases.
 */
static int start_child_in(char *const av[], struct child *child, int in_fd)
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
		if (dup2(in_fd, STDIN_FILENO) < 0 ||
		    dup2(outp[1], STDOUT_FILENO) < 0 ||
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
	return start_child_in(av, child, -1);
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

static void write_hello(int fd, uint64_t account, uint64_t game, int dirty)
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
	hello.token.kind = PROTO_ACCOUNT_PLAYER;
	hello.token.expires_unix = 1700000000;
	hello.game_id = game;
	if (dirty)
		hello.token.bytes[0] = 1;
	memcpy(msg, &frame, sizeof frame);
	memcpy(msg + sizeof frame, &hello, sizeof hello);
	check(write_all(fd, msg, sizeof msg) == 0, "write hello");
}

static void write_view_msg(int fd, uint16_t type, uint32_t magic,
			   const void *payload, size_t n)
{
	struct proto_frame frame;
	uint8_t msg[sizeof frame + sizeof(struct proto_view_snapshot)];

	if (n > sizeof(struct proto_view_snapshot)) {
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

static void write_zero_view(int fd)
{
	struct proto_view_snapshot snap;
	struct proto_view_actions acts;

	memset(&snap, 0, sizeof snap);
	memset(&acts, 0, sizeof acts);
	snap.ruleset_id = 1;
	write_view_msg(fd, PROTO_VIEW_SNAPSHOT, PROTO_VIEW_MAGIC, &snap, sizeof snap);
	write_view_msg(fd, PROTO_VIEW_ACTIONS, PROTO_VIEW_MAGIC, &acts, sizeof acts);
}

static const char zero_map[] =
	"\n"
	"+\n"
	"|\n"
	"+\n"
	"|\n"
	"|\n"
	"|\n"
	"+\n";

static const char left_map[] =
	"0,0 1,0\n"
	"+---+---+\n"
	"| 1 | 2 |\n"
	"+---+---+\n"
	"|   |   |\n"
	"| 1 |   |\n"
	"|   |   |\n"
	"+---+---+\n";

static const char right_map[] =
	"0,0 1,0\n"
	"+---+---+\n"
	"| 1 | 2 |\n"
	"+---+---+\n"
	"|   |   |\n"
	"|   | 1 |\n"
	"|   |   |\n"
	"+---+---+\n";

/* Scenery 1 and this account's body share (0,0). */
static const char home_map[] =
	"0,0 1,0\n"
	"+---+---+\n"
	"| 1 | 2 |\n"
	"+---+---+\n"
	"|   |   |\n"
	"| 1 |   |\n"
	"| @ |   |\n"
	"+---+---+\n";

/* The body stepped to (1,0). Scenery 1 stayed. */
static const char moved_map[] =
	"0,0 1,0\n"
	"+---+---+\n"
	"| 1 | 2 |\n"
	"+---+---+\n"
	"|   |   |\n"
	"| 1 |   |\n"
	"|   | @ |\n"
	"+---+---+\n";

/* Another body shares (0,0) with the scenery. This body is at (1,0). */
static const char crowd_map[] =
	"0,0 1,0\n"
	"+---+---+\n"
	"| 1 | 2 |\n"
	"+---+---+\n"
	"| * |   |\n"
	"| 1 |   |\n"
	"|   | @ |\n"
	"+---+---+\n";

static void check_account_out(const struct captured *cap, int quit, const char *what)
{
	char expect[256];
	int n;

	n = snprintf(expect, sizeof expect, "account 8 game 16\n%s%s", zero_map,
		     quit ? "end program\n" : "");
	check(n > 0 && (size_t)n < sizeof expect && strcmp(cap->out, expect) == 0,
	      what);
}

static void put_scenery(struct proto_map_object *obj, int32_t x)
{
	memset(obj, 0, sizeof *obj);
	obj->object_id = 1;
	obj->x = x;
	obj->y = 0;
}

static void put_body(struct proto_map_object *obj, uint64_t account, int32_t x)
{
	memset(obj, 0, sizeof *obj);
	obj->object_id = PROTO_PLAYER_OBJECT_BASE + account;
	obj->x = x;
	obj->y = 0;
	obj->designation_id = 10;
}

/* Two cells, (0,0) then (1,0), then objects in the given order, then
 * the action ids. generation is the snapshot's generation.
 * ruleset_id 1 is ruleset1.
 */
static void write_cast(int fd, uint64_t generation,
		       const struct proto_map_object *objects, uint32_t nobj,
		       const uint16_t *ids, uint32_t nids)
{
	struct proto_view_snapshot snap;
	struct proto_view_actions acts;
	struct proto_map_cell cells[2];
	uint16_t pad = 0;
	size_t id_bytes;
	size_t pad_n;

	memset(&snap, 0, sizeof snap);
	memset(&acts, 0, sizeof acts);
	memset(cells, 0, sizeof cells);
	snap.generation = generation;
	snap.ruleset_id = 1;
	snap.cell_count = 2;
	snap.object_count = nobj;
	cells[0].x = 0;
	cells[0].y = 0;
	cells[0].material_id = 1;
	cells[1].x = 1;
	cells[1].y = 0;
	cells[1].material_id = 2;
	acts.count = nids;
	write_view_msg(fd, PROTO_VIEW_SNAPSHOT, PROTO_VIEW_MAGIC, &snap, sizeof snap);
	check(write_all(fd, cells, sizeof cells) == 0, "write cells");
	if (nobj != 0)
		check(write_all(fd, objects, (size_t)nobj * sizeof objects[0]) == 0,
		      "write objects");
	write_view_msg(fd, PROTO_VIEW_ACTIONS, PROTO_VIEW_MAGIC, &acts, sizeof acts);
	if (nids == 0)
		return;
	id_bytes = (size_t)nids * sizeof ids[0];
	check(write_all(fd, ids, id_bytes) == 0, "write action ids");
	pad_n = (4u - (id_bytes % 4u)) % 4u;
	if (pad_n != 0)
		check(write_all(fd, &pad, pad_n) == 0, "write action pad");
}

/* Scenery object 1 at object_x, and the action ids. */
static void write_board(int fd, uint64_t generation, int32_t object_x,
			const uint16_t *ids, uint32_t nids)
{
	struct proto_map_object object;

	put_scenery(&object, object_x);
	write_cast(fd, generation, &object, 1, ids, nids);
}

/* The 100 cells (x, y) for x and y in 0..9, material 1.
 * y increases in the outer loop. The drawer places cells by coordinate.
 */
static void write_grid_as(int fd, uint64_t generation, uint32_t ruleset_id,
			  const struct proto_map_object *objects, uint32_t nobj,
			  const uint16_t *ids, uint32_t nids)
{
	struct proto_view_snapshot snap;
	struct proto_view_actions acts;
	struct proto_map_cell cells[100];
	uint16_t pad = 0;
	size_t id_bytes;
	size_t pad_n;
	int x;
	int y;
	uint32_t i;

	memset(&snap, 0, sizeof snap);
	memset(&acts, 0, sizeof acts);
	memset(cells, 0, sizeof cells);
	snap.generation = generation;
	snap.ruleset_id = ruleset_id;
	snap.cell_count = 100;
	snap.object_count = nobj;
	i = 0;
	for (y = 0; y < 10; y++) {
		for (x = 0; x < 10; x++) {
			cells[i].x = x;
			cells[i].y = y;
			cells[i].material_id = 1;
			i++;
		}
	}
	acts.count = nids;
	write_view_msg(fd, PROTO_VIEW_SNAPSHOT, PROTO_VIEW_MAGIC, &snap, sizeof snap);
	check(write_all(fd, cells, sizeof cells) == 0, "write 10x10 cells");
	if (nobj != 0)
		check(write_all(fd, objects, (size_t)nobj * sizeof objects[0]) == 0,
		      "write 10x10 objects");
	write_view_msg(fd, PROTO_VIEW_ACTIONS, PROTO_VIEW_MAGIC, &acts, sizeof acts);
	if (nids == 0)
		return;
	id_bytes = (size_t)nids * sizeof ids[0];
	check(write_all(fd, ids, id_bytes) == 0, "write 10x10 action ids");
	pad_n = (4u - (id_bytes % 4u)) % 4u;
	if (pad_n != 0)
		check(write_all(fd, &pad, pad_n) == 0, "write 10x10 action pad");
}

static void write_grid10(int fd, uint64_t generation,
			 const struct proto_map_object *objects, uint32_t nobj,
			 const uint16_t *ids, uint32_t nids)
{
	write_grid_as(fd, generation, 3, objects, nobj, ids, nids);
}

/* Material 1. This body is at (0,0). y 9 is the top row. */
static const char grid_home[] =
	"9 1111111111\n"
	"8 1111111111\n"
	"7 1111111111\n"
	"6 1111111111\n"
	"5 1111111111\n"
	"4 1111111111\n"
	"3 1111111111\n"
	"2 1111111111\n"
	"1 1111111111\n"
	"0 @111111111\n"
	"  0123456789\n";

/* The body stepped to (1,0). */
static const char grid_east[] =
	"9 1111111111\n"
	"8 1111111111\n"
	"7 1111111111\n"
	"6 1111111111\n"
	"5 1111111111\n"
	"4 1111111111\n"
	"3 1111111111\n"
	"2 1111111111\n"
	"1 1111111111\n"
	"0 1@11111111\n"
	"  0123456789\n";

static void check_command(const uint8_t *msg, size_t n, uint64_t actor,
			  uint16_t action_id)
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
	check(cmd.action.reserved0 == 0, "command reserved0");
	check(cmd.action.reserved1 == 0, "command reserved1");
	check(cmd.action.x == 0, "command x");
	check(cmd.action.y == 0, "command y");
	check(cmd.action.target_id == 1, "command target");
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
	rej.reserved = 0;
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
		     "usage: game\n"
		     "   or: game --web ORIGIN\n"
		     "   or: game --web ORIGIN --username NAME\n"
		     "   or: game --web ORIGIN --username NAME --password PASS\n"
		     "   or: game --web ORIGIN --username NAME --game NAME\n"
		     "   or: game --web ORIGIN --username NAME --password PASS "
		     "--game NAME\n") == 0,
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
	check(strcmp(cap.err, "game: join failed\n") == 0, "website down reason");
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
	check(strcmp(cap.err, "game: bad join response\n") == 0, "bad body reason");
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
	if (start_child_in(av, &child, slave) != 0) {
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
	if (start_child_in(av, &child, slave) != 0) {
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
	write_zero_view(game_fd);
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

/* 0 is a zero snapshot and a zero action list. 1 closes before HELLO.
 * 2 is a short read. 3 is a wrong magic. 4 is a wrong type.
 * 5 and 6 are counts above the maximum. 7 is the two-cell map and
 * closes without a command. 8 is a coordinate past one digit.
 * 9 and 10 are the body sharing (0,0) with scenery, in either order.
 * 11 adds another body on that cell. 12 is ruleset id 0. 13 is a
 * non-zero snapshot reserved field. 14 is ruleset id 3, the 10 by 10
 * grid. 15 is ruleset id 4, the same grid. Drawn ruleset1 maps
 * use ruleset id 1.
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
		snap.ruleset_id = 1;
		snap.cell_count = PROTO_VIEW_MAX_CELLS + 1;
		write_view_msg(game_fd, PROTO_VIEW_SNAPSHOT, PROTO_VIEW_MAGIC,
			       &snap, sizeof snap);
	} else if (kind == 6) {
		struct proto_view_snapshot snap;
		struct proto_view_actions acts;

		memset(&snap, 0, sizeof snap);
		memset(&acts, 0, sizeof acts);
		snap.ruleset_id = 1;
		acts.count = PROTO_VIEW_MAX_ACTIONS + 1;
		write_view_msg(game_fd, PROTO_VIEW_SNAPSHOT, PROTO_VIEW_MAGIC,
			       &snap, sizeof snap);
		write_view_msg(game_fd, PROTO_VIEW_ACTIONS, PROTO_VIEW_MAGIC,
			       &acts, sizeof acts);
	} else if (kind == 7) {
		uint16_t ids[2];

		ids[0] = 1;
		ids[1] = 2;
		write_board(game_fd, 1, 0, ids, 2);
	} else if (kind == 9 || kind == 10 || kind == 11) {
		struct proto_map_object objs[3];
		uint16_t ids[2];
		uint32_t nobj;

		ids[0] = 1;
		ids[1] = 2;
		if (kind == 11) {
			put_scenery(&objs[0], 0);
			put_body(&objs[1], account + 1, 0);
			put_body(&objs[2], account, 1);
			nobj = 3;
		} else if (kind == 9) {
			put_scenery(&objs[0], 0);
			put_body(&objs[1], account, 0);
			nobj = 2;
		} else {
			put_body(&objs[0], account, 0);
			put_scenery(&objs[1], 0);
			nobj = 2;
		}
		write_cast(game_fd, 1, objs, nobj, ids, 2);
	} else if (kind == 8) {
		struct proto_view_snapshot snap;
		struct proto_view_actions acts;
		struct proto_map_cell cell;

		memset(&snap, 0, sizeof snap);
		memset(&acts, 0, sizeof acts);
		memset(&cell, 0, sizeof cell);
		snap.ruleset_id = 1;
		snap.cell_count = 1;
		cell.x = 10;
		cell.y = 0;
		cell.material_id = 1;
		write_view_msg(game_fd, PROTO_VIEW_SNAPSHOT, PROTO_VIEW_MAGIC,
			       &snap, sizeof snap);
		check(write_all(game_fd, &cell, sizeof cell) == 0, "write wide cell");
		write_view_msg(game_fd, PROTO_VIEW_ACTIONS, PROTO_VIEW_MAGIC,
			       &acts, sizeof acts);
	} else if (kind == 12 || kind == 13) {
		struct proto_view_snapshot snap;
		struct proto_view_actions acts;

		memset(&snap, 0, sizeof snap);
		memset(&acts, 0, sizeof acts);
		if (kind == 13) {
			snap.ruleset_id = 1;
			snap.reserved = 1;
		}
		write_view_msg(game_fd, PROTO_VIEW_SNAPSHOT, PROTO_VIEW_MAGIC,
			       &snap, sizeof snap);
		write_view_msg(game_fd, PROTO_VIEW_ACTIONS, PROTO_VIEW_MAGIC,
			       &acts, sizeof acts);
	} else if (kind == 14) {
		struct proto_map_object body;
		uint16_t ids[4];

		ids[0] = (uint16_t)PROTO_ACTION_W;
		ids[1] = (uint16_t)PROTO_ACTION_A;
		ids[2] = (uint16_t)PROTO_ACTION_S;
		ids[3] = (uint16_t)PROTO_ACTION_D;
		put_body(&body, account, 0);
		write_grid10(game_fd, 1, &body, 1, ids, 4);
	} else if (kind == 15) {
		struct proto_map_object body;
		uint16_t ids[4];

		ids[0] = (uint16_t)PROTO_ACTION_W;
		ids[1] = (uint16_t)PROTO_ACTION_A;
		ids[2] = (uint16_t)PROTO_ACTION_S;
		ids[3] = (uint16_t)PROTO_ACTION_D;
		put_body(&body, account, 0);
		write_grid_as(game_fd, 1, 4, &body, 1, ids, 4);
	} else {
		write_zero_view(game_fd);
	}
	if (kind == 0 || kind == 7 || kind == 9 || kind == 10 || kind == 11 ||
	    kind == 14 || kind == 15) {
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
	} else if (kind == 7 || kind == 9 || kind == 10 || kind == 11) {
		const char *map = left_map;
		const char *what = "two-cell map";
		char expect[256];
		int n;

		if (kind == 9 || kind == 10) {
			map = home_map;
			what = kind == 9 ? "body shares the cell" :
					   "body order does not matter";
		} else if (kind == 11) {
			map = crowd_map;
			what = "other body is a star";
		}
		n = snprintf(expect, sizeof expect, "account 8 game 16\n%s", map);
		check(cap.status == 0, "map exits 0");
		check(n > 0 && (size_t)n < sizeof expect && strcmp(cap.out, expect) == 0,
		      what);
		check(strcmp(cap.err, "account 8\n") == 0, "map stderr account");
	} else if (kind == 14) {
		char expect[512];
		int n;

		n = snprintf(expect, sizeof expect, "account 8 game 16\n%s", grid_home);
		check(cap.status == 0, "ruleset3 exits 0");
		check(n > 0 && (size_t)n < sizeof expect && strcmp(cap.out, expect) == 0,
		      "ruleset3 grid");
		check(strcmp(cap.err, "account 8\n") == 0, "ruleset3 stderr");
	} else if (kind == 15) {
		char expect[512];
		int n;

		n = snprintf(expect, sizeof expect, "account 8 game 16\n%s", grid_home);
		check(cap.status == 0, "ruleset4 exits 0");
		check(n > 0 && (size_t)n < sizeof expect && strcmp(cap.out, expect) == 0,
		      "ruleset4 grid");
		check(strcmp(cap.err, "account 8\n") == 0, "ruleset4 stderr");
	} else {
		check(cap.status == 1, "view failure exits 1");
		check(strcmp(cap.out, "account 8 game 16\n") == 0, "view failure account");
		check(strcmp(cap.err, "account 8\ngame: view failed\n") == 0,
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
		return "game: no such game\n";
	case 3:
		return "game: game name is not unique\n";
	case 5:
		return "join denied\n";
	case 6:
		return "bad request\n";
	default:
		return "game: bad game list\n";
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
	write_zero_view(game_fd);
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
	if (start_child_in(av, &child, slave) != 0) {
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
		check(strcmp(cap.err, "game: no games\n") == 0, "empty list reason");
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
			     "pick: game: pick a game from the list\n") == 0,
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
	write_zero_view(game_fd);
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

static int socket_quiet(int fd)
{
	uint8_t sink;
	ssize_t got;

	got = recv(fd, &sink, 1, MSG_DONTWAIT);
	if (got < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
		return 1;
	return 0;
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
	char expect[1024];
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

/* 0 plays l, B, an empty line, R, l, and Q. Keys that are not
 * afforded send nothing and do not redraw. A newer generation
 * redraws the map. 1 is NOT_ALLOWED, then q. 2 sends R and gets
 * silence, then q. 3 is a pushed generation with no command.
 * 4 repeats generation 1, which is ignored, then applies generation 2.
 * 5 is QUEUE_FULL, which ends the view. 6 moves the body and leaves
 * scenery 1 where it is. 7 is ruleset3: r sends nothing, d steps
 * east, and the 10 by 10 grid is redrawn. 8 is the same play on
 * ruleset id 4.
 */
static void test_play(int kind)
{
	char home[] = "/tmp/game-lab.XXXXXX";
	char origin[64];
	char body[256];
	char hex[65];
	char req[2048];
	char transcript[1024];
	uint8_t key[PROTO_TOKEN_BYTES];
	uint8_t msg[128];
	uint8_t cmd[sizeof(struct proto_frame) + sizeof(struct proto_view_command)];
	struct child child;
	struct captured cap;
	uint16_t http_port = 0;
	uint16_t game_port = 0;
	uint16_t right_only[1];
	uint16_t both[2];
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
	char *av[10];

	right_only[0] = 1;
	both[0] = 1;
	both[1] = 2;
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
	memset(&cap, 0, sizeof cap);
	if (start_child_in(av, &child, slave) != 0) {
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
	write_hello(game_fd, account, game, 0);
	if (kind == 6) {
		struct proto_map_object objs[2];

		put_body(&objs[0], account, 0);
		put_scenery(&objs[1], 0);
		write_cast(game_fd, 1, objs, 2, both, 2);
	} else if (kind == 7) {
		struct proto_map_object body;
		uint16_t ids[4];

		ids[0] = (uint16_t)PROTO_ACTION_W;
		ids[1] = (uint16_t)PROTO_ACTION_A;
		ids[2] = (uint16_t)PROTO_ACTION_S;
		ids[3] = (uint16_t)PROTO_ACTION_D;
		put_body(&body, account, 0);
		write_grid10(game_fd, 1, &body, 1, ids, 4);
	} else if (kind == 8) {
		struct proto_map_object body;
		uint16_t ids[4];

		ids[0] = (uint16_t)PROTO_ACTION_W;
		ids[1] = (uint16_t)PROTO_ACTION_A;
		ids[2] = (uint16_t)PROTO_ACTION_S;
		ids[3] = (uint16_t)PROTO_ACTION_D;
		put_body(&body, account, 0);
		write_grid_as(game_fd, 1, 4, &body, 1, ids, 4);
	} else if (kind == 0) {
		write_board(game_fd, 1, 0, right_only, 1);
	} else {
		write_board(game_fd, 1, 0, both, 2);
	}
	if (wait_marks(child.err_fd, master, &cap, marks) != 0) {
		check(0, "play first prompt");
		goto done;
	}
	if (kind == 0) {
		if (write_fd_all(master, "l\nB\n\n") != 0 ||
		    !stayed_quiet(game_fd, 120)) {
			check(0, "play local refuse");
			goto done;
		}
	}
	if (kind == 7) {
		struct proto_map_object body;

		if (write_fd_all(master, "r\n") != 0 ||
		    !stayed_quiet(game_fd, 120) ||
		    write_fd_all(master, "d\n") != 0 ||
		    read_some(game_fd, cmd, sizeof cmd, &cmd_n) != 0) {
			check(0, "play ruleset3 east");
			goto done;
		}
		check_command(cmd, cmd_n, account, (uint16_t)PROTO_ACTION_D);
		put_body(&body, account, 1);
		write_grid10(game_fd, 2, &body, 1, NULL, 0);
		if (wait_marks(child.err_fd, master, &cap, ++marks) != 0 ||
		    write_fd_all(master, "q\n") != 0) {
			check(0, "play ruleset3 quit");
			goto done;
		}
		if (wait_fd(game_fd, POLLIN, 2000) <= 0)
			check(0, "play ruleset3 client did not close");
		else {
			uint8_t sink;
			ssize_t got = recv(game_fd, &sink, 1, 0);

			check(got == 0, "play ruleset3 closed");
		}
		if (finish_child(&child, &cap, 2000) != 0)
			check(0, "play ruleset3 child");
		finished = 1;
		snprintf(transcript, sizeof transcript, "%s\n%send program\n",
			 grid_home, grid_east);
		check(cap.status == 0, "play ruleset3 exits 0");
		check_transcript(&cap, transcript, "play ruleset3 transcript");
		check(strstr(cap.err, "game: view failed\n") == NULL,
		      "play ruleset3 stays up");
		goto done;
	}
	if (kind == 8) {
		struct proto_map_object body;

		if (write_fd_all(master, "r\n") != 0 ||
		    !stayed_quiet(game_fd, 120) ||
		    write_fd_all(master, "d\n") != 0 ||
		    read_some(game_fd, cmd, sizeof cmd, &cmd_n) != 0) {
			check(0, "play ruleset4 east");
			goto done;
		}
		check_command(cmd, cmd_n, account, (uint16_t)PROTO_ACTION_D);
		put_body(&body, account, 1);
		write_grid_as(game_fd, 2, 4, &body, 1, NULL, 0);
		if (wait_marks(child.err_fd, master, &cap, ++marks) != 0 ||
		    write_fd_all(master, "q\n") != 0) {
			check(0, "play ruleset4 quit");
			goto done;
		}
		if (wait_fd(game_fd, POLLIN, 2000) <= 0)
			check(0, "play ruleset4 client did not close");
		else {
			uint8_t sink;
			ssize_t got = recv(game_fd, &sink, 1, 0);

			check(got == 0, "play ruleset4 closed");
		}
		if (finish_child(&child, &cap, 2000) != 0)
			check(0, "play ruleset4 child");
		finished = 1;
		snprintf(transcript, sizeof transcript, "%s\n%send program\n",
			 grid_home, grid_east);
		check(cap.status == 0, "play ruleset4 exits 0");
		check_transcript(&cap, transcript, "play ruleset4 transcript");
		check(strstr(cap.err, "game: view failed\n") == NULL,
		      "play ruleset4 stays up");
		goto done;
	}
	if (kind == 3 || kind == 4) {
		if (kind == 4)
			write_board(game_fd, 1, 1, both, 2);
		write_board(game_fd, 2, kind == 4 ? 0 : 1, both, 2);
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
		snprintf(transcript, sizeof transcript, "%s\n%send program\n",
			 left_map, kind == 4 ? left_map : right_map);
		check(cap.status == 0, "play push exits 0");
		check_transcript(&cap, transcript, "play push transcript");
		check(strstr(cap.err, "game: view failed\n") == NULL,
		      "play push stays up");
		goto done;
	}
	if (write_fd_all(master, "R\n") != 0 ||
	    read_some(game_fd, cmd, sizeof cmd, &cmd_n) != 0) {
		check(0, "play read right");
		goto done;
	}
	check_command(cmd, cmd_n, account, 1);
	if (kind == 2) {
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
		snprintf(transcript, sizeof transcript, "%send program\n", left_map);
		check(cap.status == 0, "play silence exits 0");
		check_transcript(&cap, transcript, "play silence transcript");
		check(strstr(cap.err, "game: view failed\n") == NULL,
		      "play silence is not a failure");
		goto done;
	}
	if (kind == 5) {
		write_reject(game_fd, PROTO_VIEW_REJECT_QUEUE_FULL, 1);
		if (finish_child(&child, &cap, 2000) != 0)
			check(0, "play full child");
		finished = 1;
		check(cap.status == 1, "play full exits 1");
		check_transcript(&cap, left_map, "play full transcript");
		check(strstr(cap.out, "command refused\n") == NULL,
		      "play full is not a refusal");
		check(strstr(cap.err, "game: view failed\n") != NULL,
		      "play full reason");
		goto done;
	}
	if (kind == 1) {
		uint8_t sink;
		ssize_t got;

		write_reject(game_fd, PROTO_VIEW_REJECT_NOT_ALLOWED, 1);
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
		snprintf(transcript, sizeof transcript,
			 "%scommand refused\n\n%send program\n", left_map, left_map);
		check(cap.status == 0, "play reject exits 0");
		check_transcript(&cap, transcript, "play reject transcript");
		check(strstr(cap.err, "game: command refused\n") == NULL,
		      "play reject stays on stdout");
		goto done;
	}
	if (kind == 6) {
		struct proto_map_object objs[2];

		put_scenery(&objs[0], 0);
		put_body(&objs[1], account, 1);
		write_cast(game_fd, 2, objs, 2, both, 2);
		if (wait_marks(child.err_fd, master, &cap, ++marks) != 0 ||
		    write_fd_all(master, "Q\n") != 0) {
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
		snprintf(transcript, sizeof transcript, "%s\n%send program\n",
			 home_map, moved_map);
		check(cap.status == 0, "play body exits 0");
		check_transcript(&cap, transcript, "play body transcript");
		goto done;
	}
	write_board(game_fd, 2, 1, both, 2);
	if (wait_marks(child.err_fd, master, &cap, ++marks) != 0 ||
	    write_fd_all(master, "l\n") != 0 ||
	    read_some(game_fd, cmd, sizeof cmd, &cmd_n) != 0) {
		check(0, "play read left");
		goto done;
	}
	check_command(cmd, cmd_n, account, 2);
	write_board(game_fd, 3, 0, both, 2);
	if (wait_marks(child.err_fd, master, &cap, ++marks) != 0 ||
	    write_fd_all(master, "Q\n") != 0) {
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
	snprintf(transcript, sizeof transcript,
		 "%s"
		 "\n%s"
		 "\n%s"
		 "end program\n",
		 left_map, right_map, left_map);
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
	remove_tree(home, account);
}

int main(int argc, char **argv)
{
	(void)argc;
	set_game_bin(argv[0]);
	test_flags();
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
	test_web_session(7);
	test_web_session(8);
	test_web_session(9);
	test_web_session(10);
	test_web_session(11);
	test_web_session(12);
	test_web_session(13);
	test_web_session(14);
	test_web_session(15);
	test_play(0);
	test_play(1);
	test_play(2);
	test_play(3);
	test_play(4);
	test_play(5);
	test_play(6);
	test_play(7);
	test_play(8);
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
			       "game: username must be 1 to 20 letters or digits\n");
	test_web_prompt_reject("alice\n", "\n", "game: password is required\n");
	{
		char long_pass[24];

		memset(long_pass, 'a', 21);
		long_pass[21] = '\n';
		long_pass[22] = '\0';
		test_web_prompt_reject("alice\n", long_pass,
				       "game: password must be one line of 1 to 20 bytes\n");
	}
	if (failures != 0) {
		fprintf(stderr, "%d check%s failed\n", failures,
			failures == 1 ? "" : "s");
		return 1;
	}
	return 0;
}
