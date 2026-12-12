#include "belief.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int failed;

static void expect(int cond, const char *what)
{
	if (cond)
		return;
	fprintf(stderr, "fail: %s\n", what);
	failed = 1;
}

static void fill_window(struct proto_map6_cell *cells, int32_t ox, int32_t oy, uint32_t terrain)
{
	uint32_t i;

	for (i = 0; i < PROTO_VIEW6_CELLS; i++) {
		int32_t dx = (int32_t)(i % PROTO_VIEW6_SIDE);
		int32_t dy = (int32_t)(i / PROTO_VIEW6_SIDE);

		memset(&cells[i], 0, sizeof cells[i]);
		cells[i].x = ox + dx;
		cells[i].y = oy + dy;
		cells[i].terrain_id = terrain;
		cells[i].watermark = terrain == 0 ? 0 : 3;
	}
}

static void set_cell(struct proto_map6_cell *cells, int32_t x, int32_t y, uint32_t terrain)
{
	uint32_t i;

	for (i = 0; i < PROTO_VIEW6_CELLS; i++) {
		if (cells[i].x != x || cells[i].y != y)
			continue;
		cells[i].terrain_id = terrain;
		cells[i].watermark = terrain == 0 ? 0 : 5;
		return;
	}
}

static char painted(const char *chars, int32_t view_x, int32_t view_y, uint32_t view_w,
		    uint32_t view_h, int32_t x, int32_t y)
{
	uint32_t col = (uint32_t)(x - view_x);
	uint32_t row = (view_h - 1u) - (uint32_t)(y - view_y);

	return chars[(size_t)row * view_w + col];
}

static int stamp(struct belief_cache *map, int32_t ox, int32_t oy, uint64_t world_gen,
		 const struct proto_map6_cell *cells, const struct proto_map_object *obj)
{
	const char *names[1];

	names[0] = NULL;
	return belief_cache_merge(map, ox, oy, world_gen, cells, PROTO_VIEW6_CELLS, obj,
				  obj != NULL ? 1u : 0u, obj != NULL ? names : NULL);
}

static uint32_t begin_delta(uint8_t *payload, uint64_t world_gen, uint32_t op_count, int32_t ox,
			    int32_t oy)
{
	struct proto_view_map_delta hdr;
	struct proto_view6_window win;
	uint32_t at = 0;

	memset(&hdr, 0, sizeof hdr);
	memset(&win, 0, sizeof win);
	hdr.world_gen = world_gen;
	hdr.op_count = op_count;
	hdr.ruleset_id = 6u;
	win.world_gen = world_gen;
	win.origin_x = ox;
	win.origin_y = oy;
	memcpy(payload + at, &hdr, sizeof hdr);
	at += (uint32_t)sizeof hdr;
	memcpy(payload + at, &win, sizeof win);
	at += (uint32_t)sizeof win;
	return at;
}

static uint32_t add_cell_op(uint8_t *payload, uint32_t at, int32_t x, int32_t y, uint32_t terrain,
			    uint64_t watermark)
{
	struct proto_delta_op op;
	struct proto_map6_cell cell;

	memset(&op, 0, sizeof op);
	memset(&cell, 0, sizeof cell);
	op.code = (uint16_t)PROTO_DELTA_CELL_REPLACE;
	op.nbytes = (uint32_t)sizeof cell;
	cell.x = x;
	cell.y = y;
	cell.terrain_id = terrain;
	cell.watermark = watermark;
	memcpy(payload + at, &op, sizeof op);
	at += (uint32_t)sizeof op;
	memcpy(payload + at, &cell, sizeof cell);
	at += (uint32_t)sizeof cell;
	return at;
}

static uint32_t add_object_op(uint8_t *payload, uint32_t at, const struct proto_map_object *obj)
{
	struct proto_delta_op op;

	memset(&op, 0, sizeof op);
	op.code = (uint16_t)PROTO_DELTA_OBJECT_REPLACE;
	op.nbytes = (uint32_t)sizeof *obj + 4u;
	memcpy(payload + at, &op, sizeof op);
	at += (uint32_t)sizeof op;
	memcpy(payload + at, obj, sizeof *obj);
	at += (uint32_t)sizeof *obj;
	memset(payload + at, 0, 4);
	at += 4;
	return at;
}

static uint32_t add_cargo_remove(uint8_t *payload, uint32_t at)
{
	struct proto_delta_op op;

	memset(&op, 0, sizeof op);
	op.code = (uint16_t)PROTO_DELTA_CARGO_REMOVE;
	op.nbytes = 16u;
	memcpy(payload + at, &op, sizeof op);
	at += (uint32_t)sizeof op;
	memset(payload + at, 0, 16);
	at += 16u;
	return at;
}

struct __attribute__((packed)) synth_hdr {
	char magic[4];
	uint32_t index;
	uint32_t side;
	uint32_t leaves_wide;
	uint32_t object_count;
	uint64_t world_gen;
};

static int make_temp(char *dir, size_t n)
{
	if (n < 20)
		return -1;
	memcpy(dir, "/tmp/mapcacheXXXXXX", 20);
	return mkdtemp(dir) == NULL ? -1 : 0;
}

static int open_named(struct belief_cache *map, const char *root, const char *store,
		      uint16_t wide, uint16_t side, uint16_t count, uint64_t gen, char *bad,
		      size_t bad_n)
{
	if (belief_cache_prepare(map, root, "alpha") != 0)
		return -1;
	return belief_cache_open_grid(map, wide, side, count, 0, gen, (const uint8_t *)store,
				     (uint8_t)strlen(store), bad, bad_n);
}

static void leaf_file(char *dst, size_t cap, const char *root, const char *store, unsigned index)
{
	snprintf(dst, cap, "%s/alpha/map_cache/%s/leaf/%u.str", root, store, index);
}

static int read_at(const char *path, off_t at, void *dst, size_t n)
{
	int fd;

	fd = open(path, O_RDONLY);
	if (fd < 0)
		return -1;
	if (lseek(fd, at, SEEK_SET) < 0 || read(fd, dst, n) != (ssize_t)n) {
		close(fd);
		return -1;
	}
	close(fd);
	return 0;
}

static int ensure_dir(const char *path)
{
	if (mkdir(path, 0700) == 0 || errno == EEXIST)
		return 0;
	return -1;
}

static int ensure_leaf_dir(const char *root, const char *store)
{
	char path[4096];

	snprintf(path, sizeof path, "%s/alpha", root);
	if (ensure_dir(path) != 0)
		return -1;
	snprintf(path, sizeof path, "%s/alpha/map_cache", root);
	if (ensure_dir(path) != 0)
		return -1;
	snprintf(path, sizeof path, "%s/alpha/map_cache/%s", root, store);
	if (ensure_dir(path) != 0)
		return -1;
	snprintf(path, sizeof path, "%s/alpha/map_cache/%s/leaf", root, store);
	return ensure_dir(path);
}

static int write_empty_leaf(const char *path, uint32_t index, uint32_t side, uint32_t wide,
			    uint64_t gen, const char *magic)
{
	struct synth_hdr hdr;
	int fd;
	off_t n;

	memset(&hdr, 0, sizeof hdr);
	memcpy(hdr.magic, magic, 4);
	hdr.index = index;
	hdr.side = side;
	hdr.leaves_wide = wide;
	hdr.object_count = 0;
	hdr.world_gen = gen;
	fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	if (fd < 0)
		return -1;
	if (write(fd, &hdr, sizeof hdr) != (ssize_t)sizeof hdr) {
		close(fd);
		return -1;
	}
	n = (off_t)sizeof hdr + (off_t)side * (off_t)side * 24;
	if (ftruncate(fd, n) != 0) {
		close(fd);
		return -1;
	}
	close(fd);
	return 0;
}

static void remove_tree(const char *root, const char *store)
{
	char path[4096];
	unsigned i;
	static const char *extra[] = { "03.str", "store.str", "1.str" };

	for (i = 0; i < 16; i++) {
		leaf_file(path, sizeof path, root, store, i);
		unlink(path);
		snprintf(path, sizeof path, "%s/alpha/map_cache/%s/leaf/%u.str.tmp", root, store, i);
		unlink(path);
	}
	for (i = 0; i < 3; i++) {
		snprintf(path, sizeof path, "%s/alpha/map_cache/%s/leaf/%s", root, store, extra[i]);
		unlink(path);
	}
	snprintf(path, sizeof path, "%s/alpha/map_cache/%s/leaf", root, store);
	rmdir(path);
	snprintf(path, sizeof path, "%s/alpha/map_cache/%s", root, store);
	rmdir(path);
	snprintf(path, sizeof path, "%s/alpha/map_cache", root);
	rmdir(path);
	snprintf(path, sizeof path, "%s/alpha", root);
	rmdir(path);
}

static void test_fields(void)
{
	struct belief_cache *map;
	char dir[] = "/tmp/mapcacheXXXXXX";
	const uint8_t name[] = { 'a', 'l', 'p', 'h', 'a' };
	const uint8_t dotdot[] = { '.', '.' };

	expect(belief_cache_prepare(NULL, ".", "alpha") == -1, "prepare NULL");
	expect(belief_cache_open_grid(NULL, 4, 200, 16, 0, 9, name, 5, NULL, 0) == 0,
	       "fields ok");
	expect(belief_cache_open_grid(NULL, 4, 200, 16, 1, 9, name, 5, NULL, 0) == -1,
	       "reserved");
	expect(belief_cache_open_grid(NULL, 4, 200, 15, 0, 9, name, 5, NULL, 0) == -1,
	       "leaf count");
	expect(belief_cache_open_grid(NULL, 4, 0, 16, 0, 9, name, 5, NULL, 0) == -1, "side 0");
	expect(belief_cache_open_grid(NULL, 4, 201, 16, 0, 9, name, 5, NULL, 0) == -1,
	       "side above max");
	expect(belief_cache_open_grid(NULL, 4, 200, 16, 0, 9, dotdot, 2, NULL, 0) == -1,
	       "dotdot name");
	expect(belief_cache_open_grid(NULL, 4, 200, 16, 0, 9, name, 0, NULL, 0) == -1,
	       "empty name");
	expect(belief_cache_open_grid(NULL, 17, 1, 289, 0, 1, name, 5, NULL, 0) == 0,
	       "leaf count above 16");

	map = belief_cache_new();
	expect(map != NULL, "prepare cache");
	expect(belief_cache_prepare(map, dir, "") == -1, "empty game");
	expect(belief_cache_prepare(map, dir, "a/b") == -1, "slash game");
	expect(belief_cache_prepare(map, dir, ".") == -1, "dot game");
	expect(belief_cache_prepare(map, dir, "..") == -1, "dotdot game");
	expect(belief_cache_prepare(map, NULL, "alpha") == 0, "NULL root");
	belief_cache_free(map);

	if (mkdtemp(dir) == NULL) {
		expect(0, "fields temp");
		return;
	}
	map = belief_cache_new();
	expect(belief_cache_open_grid(map, 4, 200, 16, 0, 9, name, 5, NULL, 0) == -1,
	       "grid before prepare");
	belief_cache_free(map);
	rmdir(dir);
}

static void test_round_trip(void)
{
	char dir[64];
	char path[4096];
	char bad[4096];
	char name[4];
	char chars[4];
	uint8_t dim[4];
	struct belief_cache *map;
	struct belief_cache *fresh;
	struct proto_map6_cell cells[PROTO_VIEW6_CELLS];
	struct proto_map_object deer;
	struct stat st;
	const char *names[1];
	uint64_t gen = 0;
	uint32_t objects = 99;
	ino_t ino;

	if (make_temp(dir, sizeof dir) != 0) {
		expect(0, "round temp");
		return;
	}
	map = belief_cache_new();
	expect(open_named(map, dir, "alpha", 4, 200, 16, 9, bad, sizeof bad) == 0, "open grid");
	fill_window(cells, 400, 200, PROTO_TERRAIN_FOREST);
	memset(&deer, 0, sizeof deer);
	deer.object_id = 40;
	deer.x = 404;
	deer.y = 204;
	deer.designation_id = 51;
	names[0] = "deer";
	expect(belief_cache_merge(map, 400, 200, 9, cells, PROTO_VIEW6_CELLS, &deer, 1, names) == 0,
	       "leaf 6 stamp");
	expect(belief_cache_save(map) == 0, "save leaf 6");
	leaf_file(path, sizeof path, dir, "alpha", 6);
	expect(stat(path, &st) == 0 && (st.st_mode & 0777) == 0600, "file mode");
	ino = st.st_ino;
	path[strlen(path) - strlen("/6.str")] = '\0';
	expect(stat(path, &st) == 0 && S_ISDIR(st.st_mode) && (st.st_mode & 0777) == 0700,
	       "directory mode");
	leaf_file(path, sizeof path, dir, "alpha", 6);
	expect(read_at(path, 20, &gen, sizeof gen) == 0 && gen == 9, "file generation");
	expect(read_at(path, 16, &objects, sizeof objects) == 0 && objects == 1, "one object");
	expect(read_at(path, (off_t)28 + (off_t)200 * 200 * 24 + 44, name, sizeof name) == 0 &&
		       memcmp(name, "deer", 4) == 0,
	       "stored name");

	fresh = belief_cache_new();
	expect(open_named(fresh, dir, "alpha", 4, 200, 16, 9, bad, sizeof bad) == 0, "reload");
	expect(belief_cache_world_gen(fresh) == 9, "loaded generation");
	expect(belief_cache_paint(fresh, 404, 204, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0,
	       "loaded deer paint");
	expect(chars[0] == 'd', "loaded deer");
	expect(belief_cache_paint(fresh, 400, 200, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0,
	       "loaded forest paint");
	expect(chars[0] == ';', "loaded forest");
	expect(belief_cache_save(fresh) == 0, "save a clean leaf");
	expect(stat(path, &st) == 0 && st.st_ino == ino, "clean leaf is not rewritten");
	fill_window(cells, 400, 200, 0);
	expect(stamp(fresh, 400, 200, 0, cells, NULL) == 0, "generation 0 after load");
	expect(belief_cache_world_gen(fresh) == 9, "generation 0 does not clear");
	expect(belief_cache_save(fresh) == 0, "generation 0 saves nothing");
	expect(stat(path, &st) == 0 && st.st_ino == ino, "generation 0 leaves the file");
	expect(belief_cache_paint(fresh, 404, 204, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0,
	       "deer after generation 0");
	expect(chars[0] == 'd', "deer stays");
	expect(stamp(fresh, 400, 200, 9, cells, NULL) == 0, "terrain 0 over forest");
	expect(belief_cache_paint(fresh, 400, 200, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0,
	       "forest after terrain 0");
	expect(chars[0] == ';', "terrain 0 keeps stored forest");
	expect(belief_cache_paint(fresh, 404, 204, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0,
	       "deer after terrain 0");
	expect(chars[0] == 'd', "terrain 0 keeps the deer");
	expect(belief_cache_save(fresh) == 0, "skipped terrain 0 saves nothing");
	expect(stat(path, &st) == 0 && st.st_ino == ino, "skipped terrain 0 is not rewritten");
	belief_cache_free(fresh);
	belief_cache_free(map);
	remove_tree(dir, "alpha");
	rmdir(dir);
}

static void test_no_file(void)
{
	char dir[64];
	char path[4096];
	char bad[64];
	char chars[4];
	uint8_t dim[4];
	struct belief_cache *map;
	struct proto_map6_cell cells[PROTO_VIEW6_CELLS];
	int32_t vx = 10;
	int32_t vy = 10;
	struct stat st;

	if (make_temp(dir, sizeof dir) != 0) {
		expect(0, "empty temp");
		return;
	}
	map = belief_cache_new();
	expect(open_named(map, dir, "alpha", 4, 200, 16, 9, bad, sizeof bad) == 0, "empty grid");
	fill_window(cells, 0, 0, 0);
	cells[0].watermark = 4;
	expect(stamp(map, 0, 0, 9, cells, NULL) == 0, "terrain 0 window");
	expect(belief_cache_watermark(map) == 0, "terrain 0 allocates nothing");
	expect(belief_cache_paint(map, 0, 0, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0,
	       "missing leaf paint");
	expect(chars[0] == ' ', "missing leaf is a space");
	expect(belief_cache_nudge(map, 6, 4, -1000, 0, &vx, &vy) == 1, "scroll");
	expect(belief_cache_save(map) == 0, "save allocates nothing");
	snprintf(path, sizeof path, "%s/alpha/map_cache/alpha/leaf", dir);
	expect(stat(path, &st) != 0 && errno == ENOENT, "no leaf directory");
	belief_cache_free(map);
	remove_tree(dir, "alpha");
	rmdir(dir);
}

static void test_four_leaves(void)
{
	char dir[64];
	char path[4096];
	char bad[64];
	char chars[4];
	uint8_t dim[4];
	struct belief_cache *map;
	struct belief_cache *fresh;
	struct proto_map6_cell cells[PROTO_VIEW6_CELLS];
	struct stat st;
	unsigned i;
	static const unsigned want[] = { 0, 3, 12, 15 };
	static const unsigned skip[] = { 1, 6 };

	if (make_temp(dir, sizeof dir) != 0) {
		expect(0, "wrap temp");
		return;
	}
	map = belief_cache_new();
	expect(open_named(map, dir, "alpha", 4, 200, 16, 9, bad, sizeof bad) == 0, "wrap grid");
	fill_window(cells, -4, -4, PROTO_TERRAIN_WATER);
	expect(stamp(map, -4, -4, 9, cells, NULL) == 0, "wrap stamp");
	expect(belief_cache_save(map) == 0, "save four leaves");
	for (i = 0; i < 4; i++) {
		leaf_file(path, sizeof path, dir, "alpha", want[i]);
		expect(stat(path, &st) == 0, "wrapped leaf file");
	}
	for (i = 0; i < 2; i++) {
		leaf_file(path, sizeof path, dir, "alpha", skip[i]);
		expect(stat(path, &st) != 0 && errno == ENOENT, "untouched leaf");
	}
	fresh = belief_cache_new();
	expect(open_named(fresh, dir, "alpha", 4, 200, 16, 9, bad, sizeof bad) == 0, "reload wrap");
	expect(belief_cache_paint(fresh, 0, 0, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0 &&
		       chars[0] == '~',
	       "leaf 0");
	expect(belief_cache_paint(fresh, 799, 0, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0 &&
		       chars[0] == '~',
	       "leaf 3");
	expect(belief_cache_paint(fresh, 0, 799, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0 &&
		       chars[0] == '~',
	       "leaf 12");
	expect(belief_cache_paint(fresh, 799, 799, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0 &&
		       chars[0] == '~',
	       "leaf 15");
	belief_cache_free(fresh);
	belief_cache_free(map);
	remove_tree(dir, "alpha");
	rmdir(dir);
}

static void test_generation_change(void)
{
	char dir[64];
	char path[4096];
	char bad[64];
	char chars[4];
	uint8_t dim[4];
	struct belief_cache *map;
	struct proto_map6_cell cells[PROTO_VIEW6_CELLS];
	struct stat st;
	uint16_t side = 0;
	uint16_t wide = 0;
	uint64_t gen = 0;
	ino_t ino;

	if (make_temp(dir, sizeof dir) != 0) {
		expect(0, "gen temp");
		return;
	}
	map = belief_cache_new();
	expect(open_named(map, dir, "alpha", 4, 200, 16, 9, bad, sizeof bad) == 0, "gen grid");
	fill_window(cells, 400, 200, PROTO_TERRAIN_FOREST);
	expect(stamp(map, 400, 200, 9, cells, NULL) == 0, "stamp leaf 6");
	expect(belief_cache_save(map) == 0, "save generation 9");
	leaf_file(path, sizeof path, dir, "alpha", 6);
	expect(stat(path, &st) == 0, "leaf 6 exists");
	ino = st.st_ino;
	expect(read_at(path, 20, &gen, sizeof gen) == 0 && gen == 9, "leaf 6 generation 9");
	fill_window(cells, 0, 0, PROTO_TERRAIN_PLAINS);
	expect(stamp(map, 0, 0, 11, cells, NULL) == 0, "new generation");
	expect(belief_cache_world_gen(map) == 11, "generation replaced");
	expect(belief_cache_width(map) == 800 && belief_cache_height(map) == 800, "shape stays");
	belief_cache_axes(map, &side, &wide);
	expect(side == 200 && wide == 4, "axes stay");
	expect(belief_cache_paint(map, 400, 200, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0 &&
		       chars[0] == ' ',
	       "old leaf freed");
	expect(belief_cache_paint(map, 0, 0, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0 &&
		       chars[0] == ',',
	       "new window stored");
	expect(belief_cache_save(map) == 0, "save generation 11");
	expect(stat(path, &st) == 0 && st.st_ino == ino, "old leaf file stays");
	expect(read_at(path, 20, &gen, sizeof gen) == 0 && gen == 9, "old file keeps generation 9");
	leaf_file(path, sizeof path, dir, "alpha", 0);
	expect(read_at(path, 20, &gen, sizeof gen) == 0 && gen == 11, "new leaf generation");
	belief_cache_free(map);
	remove_tree(dir, "alpha");
	rmdir(dir);
}

static void test_unlink_blank(void)
{
	char dir[64];
	char path[4096];
	char bad[64];
	char chars[4];
	uint8_t dim[4];
	struct belief_cache *map;
	struct proto_map6_cell cells[PROTO_VIEW6_CELLS];
	struct proto_map_object deer;
	struct stat st;
	ino_t kept;

	if (make_temp(dir, sizeof dir) != 0) {
		expect(0, "unlink temp");
		return;
	}
	map = belief_cache_new();
	expect(open_named(map, dir, "alpha", 4, 200, 16, 9, bad, sizeof bad) == 0, "unlink grid");
	fill_window(cells, 0, 0, 0);
	memset(&deer, 0, sizeof deer);
	deer.object_id = 40;
	deer.x = 4;
	deer.y = 4;
	deer.designation_id = 51;
	expect(stamp(map, 0, 0, 9, cells, &deer) == 0, "object on terrain 0");
	expect(belief_cache_paint(map, 4, 4, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0 &&
		       chars[0] == 'd',
	       "object stored");
	expect(belief_cache_save(map) == 0, "save object leaf");
	leaf_file(path, sizeof path, dir, "alpha", 0);
	expect(stat(path, &st) == 0, "object file");
	kept = st.st_ino;
	expect(stamp(map, 0, 0, 9, cells, NULL) == 0, "fog restamp");
	expect(belief_cache_paint(map, 4, 4, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0 &&
		       chars[0] == 'd',
	       "fog keeps the deer");
	expect(belief_cache_save(map) == 0, "fog restamp saves");
	expect(stat(path, &st) == 0 && st.st_ino == kept, "same-generation file stays");
	fill_window(cells, 200, 0, PROTO_TERRAIN_PLAINS);
	deer.x = 204;
	deer.y = 4;
	expect(stamp(map, 200, 0, 9, cells, &deer) == 0, "move the deer");
	expect(belief_cache_paint(map, 4, 4, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0 &&
		       chars[0] == ' ',
	       "old cell is empty");
	expect(belief_cache_save(map) == 0, "unlink blank leaf");
	expect(stat(path, &st) != 0 && errno == ENOENT, "same-generation file unlinked");
	expect(belief_cache_paint(map, 204, 4, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0 &&
		       chars[0] == 'd',
	       "deer moved");
	belief_cache_free(map);
	remove_tree(dir, "alpha");
	rmdir(dir);
}

static void test_other_generation(void)
{
	char dir[64];
	char path[4096];
	char bad[64];
	char chars[4];
	uint8_t dim[4];
	struct belief_cache *map;
	struct proto_map6_cell cells[PROTO_VIEW6_CELLS];
	struct stat before;
	struct stat after;
	uint64_t gen = 0;
	int fd;

	if (make_temp(dir, sizeof dir) != 0) {
		expect(0, "other temp");
		return;
	}
	expect(ensure_leaf_dir(dir, "alpha") == 0, "other directory");
	leaf_file(path, sizeof path, dir, "alpha", 6);
	expect(write_empty_leaf(path, 6, 200, 4, 3, "MC02") == 0, "other generation file");
	expect(stat(path, &before) == 0, "other file size");
	snprintf(path, sizeof path, "%s/alpha/map_cache/alpha/leaf/03.str", dir);
	fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	expect(fd >= 0 && write(fd, "nope", 4) == 4, "03.str");
	if (fd >= 0)
		close(fd);
	snprintf(path, sizeof path, "%s/alpha/map_cache/alpha/leaf/store.str", dir);
	fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	expect(fd >= 0 && write(fd, "nope", 4) == 4, "store.str");
	if (fd >= 0)
		close(fd);

	map = belief_cache_new();
	expect(open_named(map, dir, "alpha", 4, 200, 16, 9, bad, sizeof bad) == 0,
	       "skip other generation");
	expect(belief_cache_paint(map, 400, 200, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0 &&
		       chars[0] == ' ',
	       "skipped leaf is empty");
	fill_window(cells, 0, 0, PROTO_TERRAIN_PLAINS);
	expect(stamp(map, 0, 0, 9, cells, NULL) == 0, "stamp leaf 0");
	expect(belief_cache_save(map) == 0, "save beside the old file");
	leaf_file(path, sizeof path, dir, "alpha", 6);
	expect(stat(path, &after) == 0 && after.st_ino == before.st_ino &&
		       after.st_size == before.st_size,
	       "other generation stays");
	expect(read_at(path, 20, &gen, sizeof gen) == 0 && gen == 3, "other generation bytes");
	snprintf(path, sizeof path, "%s/alpha/map_cache/alpha/leaf/03.str", dir);
	expect(stat(path, &after) == 0, "03.str ignored");
	snprintf(path, sizeof path, "%s/alpha/map_cache/alpha/leaf/store.str", dir);
	expect(stat(path, &after) == 0, "store.str ignored");
	belief_cache_free(map);
	remove_tree(dir, "alpha");
	rmdir(dir);
}

static void test_bad_file(const char *what, int kind)
{
	char dir[64];
	char path[4096];
	char bad[4096];
	char magic[4];
	struct belief_cache *map;
	struct proto_map6_cell cells[PROTO_VIEW6_CELLS];
	struct stat before;
	struct stat after;
	ino_t good_ino = 0;
	int fd;

	if (make_temp(dir, sizeof dir) != 0) {
		expect(0, "bad temp");
		return;
	}
	map = belief_cache_new();
	expect(open_named(map, dir, "alpha", 4, 200, 16, 9, bad, sizeof bad) == 0, "bad grid");
	fill_window(cells, 0, 0, PROTO_TERRAIN_PLAINS);
	expect(stamp(map, 0, 0, 9, cells, NULL) == 0, "stamp before a bad file");
	expect(belief_cache_save(map) == 0, "save before a bad file");
	belief_cache_free(map);
	leaf_file(path, sizeof path, dir, "alpha", 0);
	expect(stat(path, &before) == 0, "good leaf before");
	good_ino = before.st_ino;

	if (kind == 0) {
		leaf_file(path, sizeof path, dir, "alpha", 1);
		expect(write_empty_leaf(path, 1, 200, 4, 9, "XXXX") == 0, "wrong magic");
	} else if (kind == 1) {
		leaf_file(path, sizeof path, dir, "alpha", 1);
		fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
		expect(fd >= 0 && write(fd, "XXXX", 4) == 4, "short file");
		if (fd >= 0)
			close(fd);
	} else {
		leaf_file(path, sizeof path, dir, "alpha", 0);
		fd = open(path, O_WRONLY | O_APPEND);
		expect(fd >= 0 && write(fd, "x", 1) == 1, "trailing byte");
		if (fd >= 0)
			close(fd);
		expect(stat(path, &before) == 0, "size after the extra byte");
	}
	expect(stat(path, &before) == 0, "bad file before load");

	map = belief_cache_new();
	bad[0] = '\0';
	expect(open_named(map, dir, "alpha", 4, 200, 16, 9, bad, sizeof bad) == -2, what);
	expect(strstr(bad, strrchr(path, '/') != NULL ? strrchr(path, '/') + 1 : path) != NULL,
	       "bad path names the leaf");
	expect(belief_cache_save(map) == 0, "failed load writes nothing");
	expect(stat(path, &after) == 0 && after.st_ino == before.st_ino &&
		       after.st_size == before.st_size,
	       "bad file unchanged");
	if (kind == 0) {
		expect(read_at(path, 0, magic, sizeof magic) == 0 && memcmp(magic, "XXXX", 4) == 0,
		       "magic stays");
	}
	leaf_file(path, sizeof path, dir, "alpha", 0);
	expect(stat(path, &after) == 0 && after.st_ino == good_ino, "good leaf is not rewritten");
	belief_cache_free(map);
	remove_tree(dir, "alpha");
	rmdir(dir);
}

static void test_second_grid(void)
{
	char dir[64];
	char bad[64];
	char chars[4];
	uint8_t dim[4];
	struct belief_cache *map;
	struct proto_map6_cell cells[PROTO_VIEW6_CELLS];
	uint16_t side = 0;
	uint16_t wide = 0;
	const uint8_t name[] = { 'a', 'l', 'p', 'h', 'a' };
	const uint8_t other[] = { 'b', 'e', 't', 'a' };

	if (make_temp(dir, sizeof dir) != 0) {
		expect(0, "second temp");
		return;
	}
	map = belief_cache_new();
	expect(open_named(map, dir, "alpha", 4, 200, 16, 9, bad, sizeof bad) == 0, "first grid");
	fill_window(cells, 0, 0, PROTO_TERRAIN_PLAINS);
	expect(stamp(map, 0, 0, 9, cells, NULL) == 0, "first stamp");
	expect(belief_cache_open_grid(map, 4, 200, 16, 1, 9, name, 5, bad, sizeof bad) == -1,
	       "bad second grid");
	expect(belief_cache_open_grid(map, 2, 100, 4, 0, 3, other, 4, bad, sizeof bad) == -1,
	       "second grid");
	expect(belief_cache_world_gen(map) == 9, "first generation stays");
	expect(belief_cache_width(map) == 800, "first width stays");
	belief_cache_axes(map, &side, &wide);
	expect(side == 200 && wide == 4, "first axes stay");
	expect(belief_cache_paint(map, 0, 0, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0 &&
		       chars[0] == ',',
	       "first grid stays");
	belief_cache_free(map);

	map = belief_cache_new();
	expect(open_named(map, dir, "wide", 2, 100, 4, 3, bad, sizeof bad) == 0, "small grid");
	expect(belief_cache_width(map) == 200 && belief_cache_height(map) == 200, "width 200");
	belief_cache_axes(map, &side, &wide);
	expect(side == 100 && wide == 2, "frame axes");
	expect(belief_cache_world_gen(map) == 3, "small generation");
	fill_window(cells, 0, 0, PROTO_TERRAIN_PLAINS);
	expect(stamp(map, 0, 0, 3, cells, NULL) == 0, "small stamp");
	expect(belief_cache_paint(map, 0, 0, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0 &&
		       chars[0] == ',',
	       "small paint");
	belief_cache_free(map);
	remove_tree(dir, "alpha");
	remove_tree(dir, "wide");
	rmdir(dir);
}

static void test_map_cache(void)
{
	test_fields();
	test_round_trip();
	test_no_file();
	test_four_leaves();
	test_generation_change();
	test_unlink_blank();
	test_other_generation();
	test_bad_file("wrong magic", 0);
	test_bad_file("short file", 1);
	test_bad_file("trailing byte", 2);
	test_second_grid();
}

int main(void)
{
	char dir[] = "/tmp/beliefmainXXXXXX";
	char bad[64];
	struct belief_cache *map;
	struct proto_map6_cell cells[PROTO_VIEW6_CELLS];
	struct proto_map_object body;
	struct proto_map_object deer;
	struct proto_map_cell step[4];
	char body_text[64];
	char chars[16];
	uint8_t dim[16];
	uint16_t side = 0;
	uint16_t wide = 0;
	int32_t vx = 0;
	int32_t vy = 0;
	int32_t dest_x = 0;
	int32_t dest_y = 0;
	const int32_t spawn_x = 396;
	const int32_t spawn_y = 196;

	belief_cache_axes(NULL, &side, &wide);
	expect(side == 200 && wide == 4, "flag-clear axes");
	expect(belief_body_text(body_text, sizeof body_text, 400, 200, 200, 4) == 0, "body text");
	expect(strcmp(body_text, "leaf 6 (400,200)") == 0, "leaf 6 (400,200)");
	expect(belief_wrap(-1, 200, 4) == 799, "wrap west");
	expect(belief_player_glyph(PROTO_PLAYER_OBJECT_BASE + 2u) == '2', "account glyph");
	memset(step, 0, sizeof step);
	step[0].x = 399;
	step[0].y = 200;
	step[0].material_id = PROTO_TERRAIN_COAST;
	step[1].x = -1;
	step[1].y = 0;
	step[1].material_id = PROTO_TERRAIN_PLAINS;
	step[2].x = 400;
	step[2].y = 201;
	step[2].material_id = PROTO_TERRAIN_WATER;
	step[3].x = 398;
	step[3].y = 200;
	step[3].material_id = 0;
	expect(belief_cardinal(step, 4, 400, 200, -1, 0, 200, 4, &dest_x, &dest_y) == 1,
	       "west coast");
	expect(dest_x == 399 && dest_y == 200, "west dest");
	expect(belief_cardinal(step, 4, 0, 0, -1, 0, 200, 4, &dest_x, &dest_y) == 1,
	       "west plains");
	expect(dest_x == 799 && dest_y == 0, "west wrapped dest");
	expect(belief_cardinal(step, 4, 400, 200, 0, 1, 200, 4, &dest_x, &dest_y) == 0,
	       "water is not a step");
	expect(belief_cardinal(step, 4, 399, 200, -1, 0, 200, 4, &dest_x, &dest_y) == 0,
	       "terrain 0 is not a step");

	if (mkdtemp(dir) == NULL) {
		expect(0, "main temp");
		return 1;
	}
	map = belief_cache_new();
	expect(map != NULL, "allocate");
	expect(!belief_cache_ready(map), "not ready at create");
	expect(belief_cache_width(map) == 0 && belief_cache_height(map) == 0, "no square yet");
	expect(belief_cache_world_gen(map) == 0, "gen unknown is 0");
	belief_cache_axes(map, &side, &wide);
	expect(side == 200 && wide == 4, "axes before a grid");
	expect(belief_cache_paint(map, 0, 0, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == -1,
	       "paint before the grid");
	expect(belief_cache_merge(map, 0, 0, 9, NULL, 0, NULL, 0, NULL) == 0, "merge before the grid");
	expect(belief_cache_delta(map, NULL, 0) == 0, "delta before the grid");
	expect(open_named(map, dir, "alpha", 4, 200, 16, 9, bad, sizeof bad) == 0, "open grid");
	expect(belief_cache_ready(map), "ready after the grid");
	expect(belief_cache_width(map) == BELIEF_WORLD_SIDE &&
		       belief_cache_height(map) == BELIEF_WORLD_SIDE,
	       "800 square");
	expect(belief_cache_world_gen(map) == 9, "grid generation");
	belief_cache_axes(map, &side, &wide);
	expect(side == 200 && wide == 4, "grid axes");
	expect(belief_cache_paint(map, 410, 200, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0,
	       "missing leaf paint");
	expect(chars[0] == ' ', "missing leaf is a space");

	fill_window(cells, 406, spawn_y, PROTO_TERRAIN_FOREST);
	expect(stamp(map, 406, spawn_y, 7, cells, NULL) == 0, "east stamp");
	expect(belief_cache_world_gen(map) == 7, "first gen");
	expect(belief_cache_watermark(map) == 3, "watermark");

	fill_window(cells, spawn_x, spawn_y, PROTO_TERRAIN_PLAINS);
	set_cell(cells, 399, 200, PROTO_TERRAIN_COAST);
	memset(&body, 0, sizeof body);
	body.object_id = PROTO_PLAYER_OBJECT_BASE + 2u;
	body.x = 400;
	body.y = 200;
	body.designation_id = 30;
	expect(stamp(map, spawn_x, spawn_y, 7, cells, &body) == 0, "spawn stamp");
	expect(belief_cache_paint(map, 398, 200, 4, 1, 1, spawn_x, spawn_y, 1, 400, 200, '2',
				  chars, dim) == 0,
	       "seam paint");
	expect(painted(chars, 398, 200, 4, 1, 398, 200) == ',', "plains on leaf 6");
	expect(painted(chars, 398, 200, 4, 1, 399, 200) == '.', "coast on leaf 5");
	expect(painted(chars, 398, 200, 4, 1, 400, 200) == '2', "body on the edge");
	expect(dim[2] == 0, "body cell is live");
	expect(belief_cache_paint(map, 410, 200, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0,
	       "far paint");
	expect(chars[0] == ';', "east forest kept");

	/* 391..399 stops on leaf 5, so leaf 6 at x 400 is left as it was. */
	fill_window(cells, 391, spawn_y, PROTO_TERRAIN_WATER);
	set_cell(cells, 399, 200, PROTO_TERRAIN_COAST);
	expect(stamp(map, 391, spawn_y, 7, cells, NULL) == 0, "west stamp");
	expect(belief_cache_paint(map, 398, 200, 3, 1, 1, 400, spawn_y, 0, 0, 0, 0, chars,
				  dim) == 0,
	       "west paint");
	expect(chars[0] == '~', "water west of the edge");
	expect(chars[1] == '.', "coast still on leaf 5");
	expect(chars[2] == '2', "body on leaf 6 stayed");
	expect(dim[0] == 1, "water is outside the live window");
	expect(dim[2] == 0, "body cell is still live");
	expect(belief_cache_paint(map, 410, 200, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0,
	       "far paint after west");
	expect(chars[0] == ';', "east forest still kept");

	fill_window(cells, -4, 0, PROTO_TERRAIN_WATER);
	expect(stamp(map, -4, 0, 7, cells, NULL) == 0, "wrap stamp");
	expect(belief_cache_paint(map, 795, 0, 1, 1, 1, -4, 0, 0, 0, 0, 0, chars, dim) == 0,
	       "outside wrap paint");
	expect(chars[0] == ' ' && dim[0] == 1, "795 was not in the wrapped window");
	expect(belief_cache_paint(map, 799, 0, 1, 1, 1, -4, 0, 0, 0, 0, 0, chars, dim) == 0,
	       "wrap paint");
	expect(chars[0] == '~' && dim[0] == 0, "x -1 is stored at 799 and is bright");
	expect(belief_cache_paint(map, 0, 0, 1, 1, 1, -4, 0, 0, 0, 0, 0, chars, dim) == 0,
	       "origin paint");
	expect(chars[0] == '~' && dim[0] == 0, "world 0 is inside a negative window");
	expect(belief_cache_paint(map, -2, 0, 4, 1, 1, -4, 0, 1, 0, 0, '2', chars, dim) == 0,
	       "wrap seam paint");
	expect(chars[0] == '~' && chars[1] == '~' && chars[2] == '2' && chars[3] == '~',
	       "799 is drawn beside 0");
	expect(dim[0] == 0 && dim[1] == 0 && dim[2] == 0 && dim[3] == 0,
	       "the live window stays bright across the seam");

	memset(&deer, 0, sizeof deer);
	deer.object_id = 40;
	deer.x = 410;
	deer.y = 200;
	deer.designation_id = 51;
	fill_window(cells, 406, spawn_y, PROTO_TERRAIN_FOREST);
	expect(stamp(map, 406, spawn_y, 7, cells, &deer) == 0, "deer stamp");
	expect(belief_cache_paint(map, 410, 200, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0,
	       "deer paint");
	expect(chars[0] == 'd', "deer on the east leaf");
	fill_window(cells, spawn_x, spawn_y, PROTO_TERRAIN_PLAINS);
	expect(stamp(map, spawn_x, spawn_y, 7, cells, NULL) == 0, "spawn again");
	expect(belief_cache_paint(map, 400, 200, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0,
	       "body cell after the body left the window");
	expect(chars[0] == ',', "body object left with the window");
	expect(belief_cache_paint(map, 410, 200, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0,
	       "deer paint after another window");
	expect(chars[0] == 'd', "deer outside the new window stays");
	expect(belief_cache_paint(map, 799, 0, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0,
	       "wrap cell after another window");
	expect(chars[0] == '~', "same generation keeps the far cell");

	fill_window(cells, spawn_x, spawn_y, PROTO_TERRAIN_PLAINS);
	expect(stamp(map, spawn_x, spawn_y, 8, cells, NULL) == 0, "new generation");
	expect(belief_cache_world_gen(map) == 8, "gen replaced");
	expect(belief_cache_paint(map, 410, 200, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0,
	       "cleared paint");
	expect(chars[0] == ' ', "other generation cleared the deer");
	expect(belief_cache_paint(map, 799, 0, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0,
	       "cleared wrap");
	expect(chars[0] == ' ', "other generation cleared the wrapped cell");
	expect(belief_cache_paint(map, 400, 200, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0,
	       "restamp paint");
	expect(chars[0] == ',', "new window is plains");

	{
		uint8_t payload[512];
		struct proto_view_map_delta hdr;
		struct proto_view6_window win;
		struct proto_delta_op op;
		struct proto_map6_cell cell;
		struct proto_map_object mate;
		uint32_t at;

		memset(&deer, 0, sizeof deer);
		deer.object_id = 40;
		deer.x = 410;
		deer.y = 200;
		deer.designation_id = 51;
		fill_window(cells, 406, spawn_y, PROTO_TERRAIN_FOREST);
		expect(stamp(map, 406, spawn_y, 8, cells, &deer) == 0, "deer again");

		memset(&hdr, 0, sizeof hdr);
		memset(&win, 0, sizeof win);
		memset(&cell, 0, sizeof cell);
		memset(&mate, 0, sizeof mate);
		hdr.world_gen = 8;
		hdr.op_count = 2;
		hdr.ruleset_id = 6u;
		win.world_gen = 8;
		win.origin_x = 96;
		win.origin_y = 96;
		cell.x = 100;
		cell.y = 100;
		cell.terrain_id = PROTO_TERRAIN_FOREST;
		cell.watermark = 9;
		mate.object_id = PROTO_PLAYER_OBJECT_BASE + 4u;
		mate.x = 100;
		mate.y = 100;
		mate.designation_id = 30;
		at = 0;
		memcpy(payload + at, &hdr, sizeof hdr);
		at += (uint32_t)sizeof hdr;
		memcpy(payload + at, &win, sizeof win);
		at += (uint32_t)sizeof win;
		memset(&op, 0, sizeof op);
		op.code = (uint16_t)PROTO_DELTA_CELL_REPLACE;
		op.nbytes = (uint32_t)sizeof cell;
		memcpy(payload + at, &op, sizeof op);
		at += (uint32_t)sizeof op;
		memcpy(payload + at, &cell, sizeof cell);
		at += (uint32_t)sizeof cell;
		memset(&op, 0, sizeof op);
		op.code = (uint16_t)PROTO_DELTA_OBJECT_REPLACE;
		op.nbytes = (uint32_t)sizeof mate + 4u;
		memcpy(payload + at, &op, sizeof op);
		at += (uint32_t)sizeof op;
		memcpy(payload + at, &mate, sizeof mate);
		at += (uint32_t)sizeof mate;
		memset(payload + at, 0, 4);
		at += 4;
		expect(belief_cache_delta(map, payload, at) == 0, "team delta");
		expect(belief_cache_paint(map, 100, 100, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0,
		       "mate paint");
		expect(chars[0] == '4', "teammate outside the live window");
		expect(belief_cache_paint(map, 410, 200, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0,
		       "deer after team delta");
		expect(chars[0] == 'd', "remembered deer stays");

		hdr.op_count = 3;
		cell.x = 100;
		cell.terrain_id = PROTO_TERRAIN_PLAINS;
		at = 0;
		memcpy(payload + at, &hdr, sizeof hdr);
		at += (uint32_t)sizeof hdr;
		memcpy(payload + at, &win, sizeof win);
		at += (uint32_t)sizeof win;
		memset(&op, 0, sizeof op);
		op.code = (uint16_t)PROTO_DELTA_CELL_REPLACE;
		op.nbytes = (uint32_t)sizeof cell;
		memcpy(payload + at, &op, sizeof op);
		at += (uint32_t)sizeof op;
		memcpy(payload + at, &cell, sizeof cell);
		at += (uint32_t)sizeof cell;
		cell.x = 101;
		cell.terrain_id = PROTO_TERRAIN_FOREST;
		memcpy(payload + at, &op, sizeof op);
		at += (uint32_t)sizeof op;
		memcpy(payload + at, &cell, sizeof cell);
		at += (uint32_t)sizeof cell;
		mate.x = 101;
		memset(&op, 0, sizeof op);
		op.code = (uint16_t)PROTO_DELTA_OBJECT_REPLACE;
		op.nbytes = (uint32_t)sizeof mate + 4u;
		memcpy(payload + at, &op, sizeof op);
		at += (uint32_t)sizeof op;
		memcpy(payload + at, &mate, sizeof mate);
		at += (uint32_t)sizeof mate;
		memset(payload + at, 0, 4);
		at += 4;
		expect(belief_cache_delta(map, payload, at) == 0, "mate stepped");
		expect(belief_cache_paint(map, 100, 100, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0,
		       "old mate cell");
		expect(chars[0] == ',', "teammate left that cell");
		expect(belief_cache_paint(map, 101, 100, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0,
		       "new mate cell");
		expect(chars[0] == '4', "teammate followed the step");

		hdr.op_count = 1;
		hdr.world_gen = 8;
		win.world_gen = 8;
		cell.x = -1;
		cell.y = 0;
		cell.terrain_id = PROTO_TERRAIN_WATER;
		cell.watermark = 4;
		at = 0;
		memcpy(payload + at, &hdr, sizeof hdr);
		at += (uint32_t)sizeof hdr;
		memcpy(payload + at, &win, sizeof win);
		at += (uint32_t)sizeof win;
		memset(&op, 0, sizeof op);
		op.code = (uint16_t)PROTO_DELTA_CELL_REPLACE;
		op.nbytes = (uint32_t)sizeof cell;
		memcpy(payload + at, &op, sizeof op);
		at += (uint32_t)sizeof op;
		memcpy(payload + at, &cell, sizeof cell);
		at += (uint32_t)sizeof cell;
		expect(belief_cache_delta(map, payload, at) == 0, "wrapped team cell");
		expect(belief_cache_paint(map, 799, 0, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0,
		       "wrapped team paint");
		expect(chars[0] == '~', "team cell x -1 is stored at 799");
		expect(belief_cache_paint(map, 101, 100, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0,
		       "mate after wrap");
		expect(chars[0] == '4', "teammate stays across a wrapped cell");

		expect(belief_cache_delta(map, payload, at - 1) == -1, "short team delta");
		expect(belief_cache_paint(map, 410, 200, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0,
		       "deer after a rejected delta");
		expect(chars[0] == 'd', "a bad delta leaves the cache");

		hdr.world_gen = 9;
		win.world_gen = 9;
		cell.x = 400;
		cell.y = 200;
		cell.terrain_id = PROTO_TERRAIN_PLAINS;
		at = 0;
		memcpy(payload + at, &hdr, sizeof hdr);
		at += (uint32_t)sizeof hdr;
		memcpy(payload + at, &win, sizeof win);
		at += (uint32_t)sizeof win;
		memset(&op, 0, sizeof op);
		op.code = (uint16_t)PROTO_DELTA_CELL_REPLACE;
		op.nbytes = (uint32_t)sizeof cell;
		memcpy(payload + at, &op, sizeof op);
		at += (uint32_t)sizeof op;
		memcpy(payload + at, &cell, sizeof cell);
		at += (uint32_t)sizeof cell;
		expect(belief_cache_delta(map, payload, at) == 0, "team generation");
		expect(belief_cache_world_gen(map) == 9, "team gen replaced");
		expect(belief_cache_paint(map, 410, 200, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0,
		       "cleared deer after team gen");
		expect(chars[0] == ' ', "other team generation cleared the deer");
		expect(belief_cache_paint(map, 101, 100, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0,
		       "cleared mate after team gen");
		expect(chars[0] == ' ', "other team generation cleared the teammate");
		expect(belief_cache_paint(map, 400, 200, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0,
		       "team gen paint");
		expect(chars[0] == ',', "team generation stamped plains");
	}

	belief_cache_home(map, 6, 4, 1, 400, 200, &vx, &vy);
	expect(vx == 397 && vy == 199, "player centered");
	expect(belief_cache_nudge(map, 6, 4, 1, 0, &vx, &vy) == 1, "scroll");
	expect(vx == 398 && vy == 199, "scrolled origin");
	expect(belief_cache_nudge(map, 6, 4, -1000, 0, &vx, &vy) == 1, "scroll wraps");
	expect(vx == 198 && vy == 199, "origin wrapped");
	belief_cache_home(map, 6, 1, 1, 0, 0, &vx, &vy);
	expect(vx == 797 && vy == 0, "edge player centers across the seam");
	expect(belief_cache_paint(map, vx, vy, 6, 1, 0, 0, 0, 1, 0, 0, '2', chars, dim) == 0,
	       "seam center paint");
	expect(chars[2] == ' ' && chars[3] == '2' && chars[4] == ' ',
	       "the player is the center cell");
	expect(belief_cache_nudge(map, 6, 1, 3, 0, &vx, &vy) == 1, "scroll across 0");
	expect(vx == 0 && vy == 0, "origin crossed onto 0");
	belief_cache_place(400, 200, 9, 9, 4, 4, &vx, &vy);
	expect(vx == 396 && vy == 196, "place origin");
	belief_cache_place(0, 0, 9, 9, 4, 4, &vx, &vy);
	expect(vx == -4 && vy == -4, "place off the map");

	{
		struct belief_cache *fresh;
		struct proto_map6_cell blank[PROTO_VIEW6_CELLS];

		fresh = belief_cache_new();
		expect(fresh != NULL, "fresh cache");
		expect(open_named(fresh, dir, "alpha", 4, 200, 16, 9, bad, sizeof bad) == 0,
		       "fresh grid");
		fill_window(blank, 0, 0, 0);
		blank[0].watermark = 4;
		expect(stamp(fresh, 0, 0, 9, blank, NULL) == 0, "terrain 0 stamp");
		expect(belief_cache_world_gen(fresh) == 9, "generation stays 9");
		expect(belief_cache_watermark(fresh) == 0, "terrain 0 allocates nothing");
		expect(belief_cache_paint(fresh, 0, 0, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0,
		       "zero paint");
		expect(chars[0] == ' ', "missing terrain 0 draws a space");
		fill_window(blank, 0, 0, PROTO_TERRAIN_PLAINS);
		expect(stamp(fresh, 0, 0, 9, blank, NULL) == 0, "plains over an empty leaf");
		expect(belief_cache_world_gen(fresh) == 9, "gen stays 9");
		expect(belief_cache_paint(fresh, 0, 0, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0,
		       "plains over empty paint");
		expect(chars[0] == ',', "an empty leaf accepts a later stamp");
		belief_cache_free(fresh);
	}

	fill_window(cells, 406, spawn_y, PROTO_TERRAIN_FOREST);
	memset(&deer, 0, sizeof deer);
	deer.object_id = 40;
	deer.x = 410;
	deer.y = 200;
	deer.designation_id = 51;
	expect(stamp(map, 406, spawn_y, 9, cells, &deer) == 0, "known forest");
	expect(belief_cache_world_gen(map) == 9, "known gen stays 9");

	fill_window(cells, 406, spawn_y, 0);
	memset(&body, 0, sizeof body);
	body.object_id = PROTO_PLAYER_OBJECT_BASE + 3u;
	body.x = 410;
	body.y = 200;
	body.designation_id = 30;
	expect(stamp(map, 406, spawn_y, 0, cells, &body) == 0, "gen 0 merge ignored");
	expect(belief_cache_world_gen(map) == 9, "gen 0 merge keeps the generation");
	expect(belief_cache_paint(map, 410, 200, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0,
	       "gen 0 merge paint");
	expect(chars[0] == 'd', "gen 0 merge keeps the deer");
	expect(belief_cache_paint(map, 406, 200, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0,
	       "gen 0 merge cell paint");
	expect(chars[0] == ';', "gen 0 merge writes no cell");
	expect(belief_cache_paint(map, 400, 200, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0,
	       "gen 0 merge far paint");
	expect(chars[0] == ',', "gen 0 merge does not clear");

	{
		uint8_t payload[1024];
		uint32_t at;
		struct proto_map_object hall;

		at = begin_delta(payload, 0, 2, 406, spawn_y);
		at = add_cell_op(payload, at, 410, 200, 0, 30);
		at = add_object_op(payload, at, &body);
		expect(belief_cache_delta(map, payload, at) == 0, "gen 0 delta ignored");
		expect(belief_cache_world_gen(map) == 9, "gen 0 delta keeps the generation");
		expect(belief_cache_paint(map, 410, 200, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0,
		       "gen 0 delta paint");
		expect(chars[0] == 'd', "gen 0 delta keeps the deer");
		expect(belief_cache_paint(map, 400, 200, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0,
		       "gen 0 delta far paint");
		expect(chars[0] == ',', "gen 0 delta does not clear");

		fill_window(cells, 406, spawn_y, 0);
		set_cell(cells, 406, 200, PROTO_TERRAIN_WATER);
		expect(stamp(map, 406, spawn_y, 9, cells, NULL) == 0, "terrain 0 merge");
		expect(belief_cache_paint(map, 410, 200, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0,
		       "terrain 0 deer paint");
		expect(chars[0] == 'd', "terrain 0 keeps the deer");
		expect(belief_cache_paint(map, 411, 200, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0,
		       "terrain 0 forest paint");
		expect(chars[0] == ';', "terrain 0 keeps stored forest");
		expect(belief_cache_paint(map, 406, 200, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0,
		       "real cell paint");
		expect(chars[0] == '~', "a non-zero cell in that window is stored");

		memset(&hall, 0, sizeof hall);
		hall.object_id = 80;
		hall.x = 412;
		hall.y = 200;
		hall.designation_id = 20;
		at = begin_delta(payload, 9, 3, 406, spawn_y);
		at = add_cell_op(payload, at, 410, 200, 0, 40);
		at = add_object_op(payload, at, &hall);
		at = add_cargo_remove(payload, at);
		expect(belief_cache_delta(map, payload, at) == 0, "terrain 0 delta");
		expect(belief_cache_paint(map, 410, 200, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0,
		       "terrain 0 delta deer paint");
		expect(chars[0] == 'd', "terrain 0 delta keeps the deer");
		expect(belief_cache_paint(map, 411, 200, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0,
		       "terrain 0 delta forest paint");
		expect(chars[0] == ';', "terrain 0 delta keeps stored forest");
		expect(belief_cache_paint(map, 412, 200, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0,
		       "hall paint");
		expect(chars[0] == '#', "a real-generation object op still applies");

		fill_window(cells, 96, 96, 0);
		memset(&body, 0, sizeof body);
		body.object_id = 77;
		body.x = 100;
		body.y = 100;
		body.designation_id = 51;
		expect(stamp(map, 96, 96, 9, cells, &body) == 0, "object on empty terrain");
		expect(belief_cache_paint(map, 100, 100, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0,
		       "empty terrain object paint");
		expect(chars[0] == 'd', "object stored on terrain 0");
		expect(stamp(map, 96, 96, 9, cells, NULL) == 0, "fog restamp");
		expect(belief_cache_paint(map, 100, 100, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0,
		       "fog restamp paint");
		expect(chars[0] == 'd', "fog keeps the object");
		expect(belief_cache_paint(map, 410, 200, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0,
		       "deer after fog restamp");
		expect(chars[0] == 'd', "a skipped cell's object stays");
		fill_window(cells, 96, 96, PROTO_TERRAIN_PLAINS);
		expect(stamp(map, 96, 96, 9, cells, NULL) == 0, "viewed plains");
		expect(belief_cache_paint(map, 100, 100, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0,
		       "viewed cell paint");
		expect(chars[0] == ',', "a viewed cell drops the object");
		expect(belief_cache_paint(map, 410, 200, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0,
		       "deer after the viewed cell");
		expect(chars[0] == 'd', "a skipped cell's object stays");

		body.x = 120;
		body.y = 120;
		body.object_id = 78;
		at = begin_delta(payload, 9, 1, 120, 120);
		at = add_object_op(payload, at, &body);
		expect(belief_cache_delta(map, payload, at) == 0, "object on an empty delta cell");
		expect(belief_cache_paint(map, 120, 120, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0,
		       "empty delta object paint");
		expect(chars[0] == 'd', "delta object stored on terrain 0");
		at = begin_delta(payload, 9, 1, 120, 120);
		at = add_cell_op(payload, at, 120, 120, 0, 20);
		expect(belief_cache_delta(map, payload, at) == 0, "terrain 0 does not write the cell");
		expect(belief_cache_watermark(map) == 5, "terrain 0 does not move the watermark");
		expect(belief_cache_paint(map, 120, 120, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0,
		       "fog delta paint");
		expect(chars[0] == 'd', "fog keeps the delta object");
		at = begin_delta(payload, 9, 1, 120, 120);
		at = add_cell_op(payload, at, 120, 120, PROTO_TERRAIN_PLAINS, 21);
		expect(belief_cache_delta(map, payload, at) == 0, "viewed plains delta");
		expect(belief_cache_watermark(map) == 21, "viewed terrain stores its watermark");
		expect(belief_cache_paint(map, 120, 120, 1, 1, 0, 0, 0, 0, 0, 0, 0, chars, dim) == 0,
		       "viewed delta paint");
		expect(chars[0] == ',', "a viewed cell drops the delta object");
	}

	belief_cache_free(map);
	rmdir(dir);
	test_map_cache();
	if (failed)
		return 1;
	return 0;
}
