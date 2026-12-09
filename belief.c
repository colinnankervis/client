#include "belief.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

_Static_assert(BELIEF_WORLD_SIDE == 800u, "belief world side");
_Static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "map cache is little-endian");

struct belief_leaf {
	struct proto_map6_cell *cells;
	struct proto_map_object objects[PROTO_MAP6_OBJECT_CAP];
	uint16_t name_len[PROTO_MAP6_OBJECT_CAP];
	char name[PROTO_MAP6_OBJECT_CAP][PROTO_VIEW_NAME_MAX + 1];
	uint32_t object_count;
	int dirty;
};

struct belief_cache {
	pthread_mutex_t mu;
	struct belief_leaf **slots;
	uint8_t *drop;
	char root[PATH_MAX];
	char game[64];
	char leaf_dir[PATH_MAX];
	uint16_t side;
	uint16_t leaves_wide;
	uint16_t leaf_count;
	uint32_t width;
	uint32_t height;
	uint64_t world_gen;
	uint64_t watermark;
	int prepared;
	int ready;
	int known_gen;
	int have_grid;
};

#define TOUCH_CAP 160

struct touch_set {
	uint32_t id[TOUCH_CAP];
	int n;
	int overflow;
};

/* 28 bytes, little-endian, no padding. Not a MAP6 file. */
struct __attribute__((packed)) map_cache_hdr {
	char magic[4];
	uint32_t index;
	uint32_t side;
	uint32_t leaves_wide;
	uint32_t object_count;
	uint64_t world_gen;
};

/* 40-byte object, name_len, zero, 32 name bytes. */
struct __attribute__((packed)) map_cache_obj {
	struct proto_map_object obj;
	uint16_t name_len;
	uint16_t reserved;
	char name[PROTO_VIEW_NAME_MAX];
};

_Static_assert(sizeof(struct map_cache_hdr) == 28u, "map cache header");
_Static_assert(sizeof(struct map_cache_obj) == 76u, "map cache object");
_Static_assert(PROTO_VIEW_NAME_MAX == 32u, "map cache name");

static int32_t wrap_axis(int32_t v, int32_t world)
{
	if (world <= 0)
		return v;
	v %= world;
	if (v < 0)
		v += world;
	return v;
}

static int on_map(const struct belief_cache *map, int32_t x, int32_t y)
{
	return x >= 0 && y >= 0 && (uint32_t)x < map->width && (uint32_t)y < map->height;
}

/* dx and dy are the wrapped distance east and north of the origin.
 * A window that crosses the world edge still matches.
 */
static int in_window(int32_t x, int32_t y, int32_t origin_x, int32_t origin_y, int32_t world)
{
	int32_t dx = wrap_axis(x - origin_x, world);
	int32_t dy = wrap_axis(y - origin_y, world);

	return dx >= 0 && dx < (int32_t)PROTO_VIEW6_SIDE && dy >= 0 &&
	       dy < (int32_t)PROTO_VIEW6_SIDE;
}

static int split_cell(const struct belief_cache *map, int32_t x, int32_t y, int32_t *wx,
		      int32_t *wy, uint32_t *index, uint32_t *lx, uint32_t *ly)
{
	int32_t sx;
	int32_t sy;

	if (map->side == 0 || map->width == 0 || map->height == 0)
		return -1;
	sx = wrap_axis(x, (int32_t)map->width);
	sy = wrap_axis(y, (int32_t)map->height);
	if (wx != NULL)
		*wx = sx;
	if (wy != NULL)
		*wy = sy;
	if (lx != NULL)
		*lx = (uint32_t)(sx % (int32_t)map->side);
	if (ly != NULL)
		*ly = (uint32_t)(sy % (int32_t)map->side);
	if (index != NULL) {
		*index = (uint32_t)(sy / (int32_t)map->side) * map->leaves_wide +
			 (uint32_t)(sx / (int32_t)map->side);
		if (*index >= map->leaf_count)
			return -1;
	}
	return 0;
}

static struct proto_map6_cell *cell_ptr(struct belief_cache *map, int32_t x, int32_t y)
{
	int32_t wx;
	int32_t wy;
	uint32_t index;
	uint32_t lx;
	uint32_t ly;
	struct belief_leaf *leaf;

	if (split_cell(map, x, y, &wx, &wy, &index, &lx, &ly) != 0)
		return NULL;
	leaf = map->slots[index];
	if (leaf == NULL)
		return NULL;
	return &leaf->cells[(size_t)ly * map->side + lx];
}

static void free_leaf(struct belief_leaf *leaf)
{
	if (leaf == NULL)
		return;
	free(leaf->cells);
	free(leaf);
}

static struct belief_leaf *ensure_leaf(struct belief_cache *map, uint32_t index)
{
	struct belief_leaf *leaf;
	size_t n;

	if (index >= map->leaf_count)
		return NULL;
	if (map->slots[index] != NULL) {
		map->drop[index] = 0;
		return map->slots[index];
	}
	leaf = calloc(1, sizeof *leaf);
	if (leaf == NULL)
		return NULL;
	n = (size_t)map->side * (size_t)map->side;
	leaf->cells = calloc(n, sizeof *leaf->cells);
	if (leaf->cells == NULL) {
		free(leaf);
		return NULL;
	}
	map->slots[index] = leaf;
	map->drop[index] = 0;
	return leaf;
}

static void abandon_grid(struct belief_cache *map)
{
	uint32_t i;

	if (map->slots != NULL) {
		for (i = 0; i < map->leaf_count; i++)
			free_leaf(map->slots[i]);
	}
	free(map->slots);
	free(map->drop);
	map->slots = NULL;
	map->drop = NULL;
	map->leaf_count = 0;
	map->side = 0;
	map->leaves_wide = 0;
	map->width = 0;
	map->height = 0;
	map->world_gen = 0;
	map->watermark = 0;
	map->known_gen = 0;
	map->ready = 0;
	map->have_grid = 0;
	map->leaf_dir[0] = '\0';
}

static void note_touch(struct touch_set *set, uint32_t index)
{
	int i;

	if (set == NULL || set->overflow)
		return;
	for (i = 0; i < set->n; i++) {
		if (set->id[i] == index)
			return;
	}
	if (set->n >= TOUCH_CAP) {
		set->overflow = 1;
		return;
	}
	set->id[set->n++] = index;
}

static int leaf_blank(const struct belief_leaf *leaf, uint16_t side)
{
	size_t n;
	size_t i;

	if (leaf->object_count != 0)
		return 0;
	n = (size_t)side * (size_t)side;
	for (i = 0; i < n; i++) {
		if (leaf->cells[i].terrain_id != 0)
			return 0;
	}
	return 1;
}

static void release_if_blank(struct belief_cache *map, uint32_t index)
{
	struct belief_leaf *leaf;

	if (map->slots == NULL || index >= map->leaf_count)
		return;
	leaf = map->slots[index];
	if (leaf == NULL || !leaf_blank(leaf, map->side))
		return;
	free_leaf(leaf);
	map->slots[index] = NULL;
	map->drop[index] = 1;
}

static void finish_stamp(struct belief_cache *map, const struct touch_set *set)
{
	uint32_t i;

	if (set->overflow) {
		for (i = 0; i < map->leaf_count; i++)
			release_if_blank(map, i);
		return;
	}
	for (i = 0; i < (uint32_t)set->n; i++)
		release_if_blank(map, set->id[i]);
}

static void clear_leaves(struct belief_cache *map, uint64_t world_gen)
{
	uint32_t i;

	for (i = 0; i < map->leaf_count; i++) {
		free_leaf(map->slots[i]);
		map->slots[i] = NULL;
		map->drop[i] = 0;
	}
	map->watermark = 0;
	map->world_gen = world_gen;
	map->known_gen = 1;
}

struct belief_cache *belief_cache_new(void)
{
	struct belief_cache *map;

	map = calloc(1, sizeof *map);
	if (map == NULL)
		return NULL;
	if (pthread_mutex_init(&map->mu, NULL) != 0) {
		free(map);
		return NULL;
	}
	return map;
}

void belief_cache_free(struct belief_cache *map)
{
	if (map == NULL)
		return;
	abandon_grid(map);
	pthread_mutex_destroy(&map->mu);
	free(map);
}

int belief_cache_prepare(struct belief_cache *map, const char *root, const char *game)
{
	if (map == NULL || game == NULL || game[0] == '\0' || strchr(game, '/') != NULL ||
	    strcmp(game, ".") == 0 || strcmp(game, "..") == 0)
		return -1;
	if (strlen(game) >= sizeof map->game)
		return -1;
	if (root == NULL || root[0] == '\0')
		root = ".";
	if (strlen(root) >= sizeof map->root)
		return -1;
	pthread_mutex_lock(&map->mu);
	if (map->have_grid) {
		pthread_mutex_unlock(&map->mu);
		return -1;
	}
	memcpy(map->root, root, strlen(root) + 1);
	memcpy(map->game, game, strlen(game) + 1);
	map->prepared = 1;
	pthread_mutex_unlock(&map->mu);
	return 0;
}

static int grid_fields_ok(uint16_t leaves_wide, uint16_t side, uint16_t leaf_count,
			  uint16_t reserved, const uint8_t *name, uint8_t name_len)
{
	uint32_t wide;
	uint64_t world;

	if (reserved != 0 || side == 0 || side > PROTO_MAP6_SIDE_MAX || leaves_wide == 0)
		return 0;
	wide = leaves_wide;
	if ((uint64_t)wide * (uint64_t)wide != (uint64_t)leaf_count)
		return 0;
	world = (uint64_t)side * (uint64_t)wide;
	if (world == 0 || world > (uint64_t)INT32_MAX)
		return 0;
	return proto_store_name_ok(name, name_len);
}

static void copy_path(char *dst, size_t cap, const char *src)
{
	size_t n;

	if (dst == NULL || cap == 0)
		return;
	if (src == NULL) {
		dst[0] = '\0';
		return;
	}
	n = strlen(src);
	if (n >= cap)
		n = cap - 1;
	memcpy(dst, src, n);
	dst[n] = '\0';
}

static int read_full(int fd, void *dst, size_t n)
{
	uint8_t *p = dst;

	while (n > 0) {
		ssize_t got = read(fd, p, n);

		if (got < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (got == 0)
			return -1;
		p += got;
		n -= (size_t)got;
	}
	return 0;
}

static int write_full(int fd, const void *src, size_t n)
{
	const uint8_t *p = src;

	while (n > 0) {
		ssize_t put = write(fd, p, n);

		if (put < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (put == 0)
			return -1;
		p += put;
		n -= (size_t)put;
	}
	return 0;
}

static int mkdir_one(char *path)
{
	struct stat st;

	if (mkdir(path, 0700) == 0) {
		if (chmod(path, 0700) != 0)
			return -1;
		return 0;
	}
	if (errno != EEXIST)
		return -1;
	if (stat(path, &st) != 0 || !S_ISDIR(st.st_mode))
		return -1;
	return 0;
}

/* Create every directory in path. Existing directories stay as they are. */
static int mkdir_p(char *path)
{
	size_t n;
	size_t i;

	if (path == NULL || path[0] == '\0')
		return -1;
	n = strlen(path);
	for (i = 1; i < n; i++) {
		if (path[i] != '/')
			continue;
		path[i] = '\0';
		if (path[0] != '\0' && mkdir_one(path) != 0) {
			path[i] = '/';
			return -1;
		}
		path[i] = '/';
	}
	return mkdir_one(path);
}

static int fsync_dir(const char *dir)
{
	int dfd;

	dfd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (dfd < 0)
		return -1;
	if (fsync(dfd) != 0) {
		close(dfd);
		return -1;
	}
	close(dfd);
	return 0;
}

static int leaf_file_path(const struct belief_cache *map, uint32_t index, char *dst, size_t cap)
{
	int n;

	n = snprintf(dst, cap, "%s/%u.str", map->leaf_dir, index);
	if (n < 0 || (size_t)n >= cap)
		return -1;
	return 0;
}

/* 0 is "<n>.str" with no leading zeros. 0.str is the one exception. */
static int parse_leaf_name(const char *name, uint32_t *index)
{
	const char *p;
	uint32_t n = 0;

	if (name == NULL || index == NULL)
		return -1;
	if (name[0] == '0') {
		if (strcmp(name, "0.str") != 0)
			return -1;
		*index = 0;
		return 0;
	}
	if (name[0] < '1' || name[0] > '9')
		return -1;
	p = name;
	while (*p >= '0' && *p <= '9') {
		uint32_t digit = (uint32_t)(*p - '0');

		if (n > (UINT32_MAX - digit) / 10u)
			return -1;
		n = n * 10u + digit;
		p++;
	}
	if (strcmp(p, ".str") != 0)
		return -1;
	*index = n;
	return 0;
}

/* 0 loaded. 1 skipped because world_gen differs. -1 unusable. */
static int load_leaf_file(struct belief_cache *map, uint32_t index, const char *path,
			  char *bad_path, size_t bad_cap)
{
	struct map_cache_hdr hdr;
	struct stat st;
	struct belief_leaf *leaf = NULL;
	size_t cells_n;
	size_t expect;
	uint32_t i;
	int fd;

	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0 || fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
		if (fd >= 0)
			close(fd);
		copy_path(bad_path, bad_cap, path);
		return -1;
	}
	if (read_full(fd, &hdr, sizeof hdr) != 0 || memcmp(hdr.magic, "MC02", 4) != 0 ||
	    hdr.index != index || hdr.side != map->side || hdr.leaves_wide != map->leaves_wide ||
	    hdr.object_count > PROTO_MAP6_OBJECT_CAP) {
		close(fd);
		copy_path(bad_path, bad_cap, path);
		return -1;
	}
	cells_n = (size_t)map->side * (size_t)map->side * sizeof(struct proto_map6_cell);
	expect = sizeof hdr + cells_n + (size_t)hdr.object_count * sizeof(struct map_cache_obj);
	if (st.st_size < 0 || (uint64_t)st.st_size != (uint64_t)expect) {
		close(fd);
		copy_path(bad_path, bad_cap, path);
		return -1;
	}
	if (hdr.world_gen != map->world_gen) {
		close(fd);
		return 1;
	}
	leaf = calloc(1, sizeof *leaf);
	if (leaf == NULL) {
		close(fd);
		return -3;
	}
	leaf->cells = calloc((size_t)map->side * (size_t)map->side, sizeof *leaf->cells);
	if (leaf->cells == NULL) {
		free_leaf(leaf);
		close(fd);
		return -3;
	}
	if (read_full(fd, leaf->cells, cells_n) != 0) {
		free_leaf(leaf);
		close(fd);
		copy_path(bad_path, bad_cap, path);
		return -1;
	}
	for (i = 0; i < (uint32_t)(cells_n / sizeof(struct proto_map6_cell)); i++) {
		if (leaf->cells[i].watermark > map->watermark)
			map->watermark = leaf->cells[i].watermark;
	}
	for (i = 0; i < hdr.object_count; i++) {
		struct map_cache_obj rec;
		uint32_t got;

		if (read_full(fd, &rec, sizeof rec) != 0 || rec.reserved != 0 ||
		    rec.name_len > PROTO_VIEW_NAME_MAX ||
		    split_cell(map, rec.obj.x, rec.obj.y, NULL, NULL, &got, NULL, NULL) != 0 ||
		    got != index) {
			free_leaf(leaf);
			close(fd);
			copy_path(bad_path, bad_cap, path);
			return -1;
		}
		leaf->objects[i] = rec.obj;
		leaf->name_len[i] = rec.name_len;
		if (rec.name_len != 0)
			memcpy(leaf->name[i], rec.name, rec.name_len);
	}
	leaf->object_count = hdr.object_count;
	leaf->dirty = 0;
	close(fd);
	free_leaf(map->slots[index]);
	map->slots[index] = leaf;
	map->drop[index] = 0;
	return 0;
}

static int load_leaf_dir(struct belief_cache *map, char *bad_path, size_t bad_cap)
{
	DIR *dir;
	struct dirent *ent;

	dir = opendir(map->leaf_dir);
	if (dir == NULL) {
		if (errno == ENOENT)
			return 0;
		copy_path(bad_path, bad_cap, map->leaf_dir);
		return -1;
	}
	errno = 0;
	while ((ent = readdir(dir)) != NULL) {
		uint32_t index;
		char path[PATH_MAX];
		int n;

		if (parse_leaf_name(ent->d_name, &index) != 0 || index >= map->leaf_count)
			continue;
		n = snprintf(path, sizeof path, "%s/%s", map->leaf_dir, ent->d_name);
		if (n < 0 || (size_t)n >= sizeof path) {
			copy_path(bad_path, bad_cap, map->leaf_dir);
			closedir(dir);
			return -1;
		}
		n = load_leaf_file(map, index, path, bad_path, bad_cap);
		if (n == -3) {
			closedir(dir);
			return -3;
		}
		if (n < 0) {
			closedir(dir);
			return -1;
		}
		errno = 0;
	}
	if (errno != 0) {
		copy_path(bad_path, bad_cap, map->leaf_dir);
		closedir(dir);
		return -1;
	}
	closedir(dir);
	return 0;
}

int belief_cache_open_grid(struct belief_cache *map, uint16_t leaves_wide, uint16_t side,
			   uint16_t leaf_count, uint16_t reserved, uint64_t world_gen,
			   const uint8_t *name, uint8_t name_len, char *bad_path, size_t bad_cap)
{
	char dir[PATH_MAX];
	int n;
	int rc;

	if (!grid_fields_ok(leaves_wide, side, leaf_count, reserved, name, name_len))
		return -1;
	if (map == NULL)
		return 0;
	pthread_mutex_lock(&map->mu);
	if (map->have_grid || !map->prepared) {
		pthread_mutex_unlock(&map->mu);
		return -1;
	}
	n = snprintf(dir, sizeof dir, "%s/%s/map_cache/%.*s/leaf", map->root, map->game,
		     (int)name_len, (const char *)name);
	if (n < 0 || (size_t)n >= sizeof dir || (size_t)n + 16u >= sizeof dir) {
		pthread_mutex_unlock(&map->mu);
		return -1;
	}
	map->slots = calloc(leaf_count, sizeof *map->slots);
	map->drop = calloc(leaf_count, 1);
	if (map->slots == NULL || map->drop == NULL) {
		abandon_grid(map);
		pthread_mutex_unlock(&map->mu);
		return -3;
	}
	memcpy(map->leaf_dir, dir, (size_t)n + 1);
	map->side = side;
	map->leaves_wide = leaves_wide;
	map->leaf_count = leaf_count;
	map->width = (uint32_t)side * (uint32_t)leaves_wide;
	map->height = map->width;
	map->world_gen = world_gen;
	map->known_gen = 1;
	map->watermark = 0;
	rc = load_leaf_dir(map, bad_path, bad_cap);
	if (rc != 0) {
		abandon_grid(map);
		pthread_mutex_unlock(&map->mu);
		return rc == -3 ? -3 : -2;
	}
	map->have_grid = 1;
	map->ready = 1;
	pthread_mutex_unlock(&map->mu);
	return 0;
}

static int write_leaf(const struct belief_cache *map, uint32_t index,
		      const struct belief_leaf *leaf, const char *path)
{
	struct map_cache_hdr hdr;
	char tmp[PATH_MAX];
	size_t cells_n;
	uint32_t i;
	int fd = -1;
	int rc = -1;
	int n;

	n = snprintf(tmp, sizeof tmp, "%s.tmp", path);
	if (n < 0 || (size_t)n >= sizeof tmp)
		return -1;
	memset(&hdr, 0, sizeof hdr);
	memcpy(hdr.magic, "MC02", 4);
	hdr.index = index;
	hdr.side = map->side;
	hdr.leaves_wide = map->leaves_wide;
	hdr.object_count = leaf->object_count;
	hdr.world_gen = map->world_gen;
	if (hdr.object_count > PROTO_MAP6_OBJECT_CAP)
		return -1;
	fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	if (fd < 0)
		return -1;
	if (fchmod(fd, 0600) != 0)
		goto out;
	cells_n = (size_t)map->side * (size_t)map->side * sizeof(struct proto_map6_cell);
	if (write_full(fd, &hdr, sizeof hdr) != 0 || write_full(fd, leaf->cells, cells_n) != 0)
		goto out;
	for (i = 0; i < leaf->object_count; i++) {
		struct map_cache_obj rec;

		memset(&rec, 0, sizeof rec);
		rec.obj = leaf->objects[i];
		rec.name_len = leaf->name_len[i];
		if (rec.name_len > PROTO_VIEW_NAME_MAX)
			goto out;
		if (rec.name_len != 0)
			memcpy(rec.name, leaf->name[i], rec.name_len);
		if (write_full(fd, &rec, sizeof rec) != 0)
			goto out;
	}
	if (fsync(fd) != 0)
		goto out;
	rc = 0;
out:
	if (fd >= 0)
		close(fd);
	if (rc != 0) {
		unlink(tmp);
		return -1;
	}
	if (rename(tmp, path) != 0) {
		unlink(tmp);
		return -1;
	}
	if (fsync_dir(map->leaf_dir) != 0)
		return -1;
	return 0;
}

static void note_unwritten(const char *path)
{
	fprintf(stderr, "client: map cache %s was not written\n", path != NULL ? path : "");
}

int belief_cache_save(struct belief_cache *map)
{
	char path[PATH_MAX];
	char dir[PATH_MAX];
	uint32_t i;
	int dirty = 0;
	int dropping = 0;
	int rc = 0;

	if (map == NULL)
		return 0;
	pthread_mutex_lock(&map->mu);
	if (!map->have_grid) {
		pthread_mutex_unlock(&map->mu);
		return 0;
	}
	for (i = 0; i < map->leaf_count; i++) {
		if (map->slots[i] != NULL && map->slots[i]->dirty)
			dirty = 1;
		if (map->drop[i])
			dropping = 1;
	}
	if (!dirty && !dropping) {
		pthread_mutex_unlock(&map->mu);
		return 0;
	}
	if (dirty) {
		memcpy(dir, map->leaf_dir, strlen(map->leaf_dir) + 1);
		if (mkdir_p(dir) != 0) {
			for (i = 0; i < map->leaf_count; i++) {
				if (map->slots[i] == NULL || !map->slots[i]->dirty)
					continue;
				if (leaf_file_path(map, i, path, sizeof path) != 0)
					note_unwritten(map->leaf_dir);
				else
					note_unwritten(path);
			}
			pthread_mutex_unlock(&map->mu);
			return -1;
		}
		for (i = 0; i < map->leaf_count; i++) {
			const char *shown = map->leaf_dir;

			if (map->slots[i] == NULL || !map->slots[i]->dirty)
				continue;
			path[0] = '\0';
			if (leaf_file_path(map, i, path, sizeof path) == 0)
				shown = path;
			if (path[0] == '\0' || write_leaf(map, i, map->slots[i], path) != 0) {
				note_unwritten(shown);
				rc = -1;
				continue;
			}
			map->slots[i]->dirty = 0;
			map->drop[i] = 0;
		}
	}
	for (i = 0; i < map->leaf_count; i++) {
		if (!map->drop[i])
			continue;
		if (leaf_file_path(map, i, path, sizeof path) != 0) {
			note_unwritten(map->leaf_dir);
			rc = -1;
			continue;
		}
		if (unlink(path) != 0 && errno != ENOENT) {
			note_unwritten(path);
			rc = -1;
			continue;
		}
		map->drop[i] = 0;
	}
	if (dropping && fsync_dir(map->leaf_dir) != 0 && errno != ENOENT) {
		note_unwritten(map->leaf_dir);
		rc = -1;
	}
	pthread_mutex_unlock(&map->mu);
	return rc;
}

int belief_cache_ready(const struct belief_cache *map)
{
	int ready;

	if (map == NULL)
		return 0;
	pthread_mutex_lock((pthread_mutex_t *)&map->mu);
	ready = map->ready;
	pthread_mutex_unlock((pthread_mutex_t *)&map->mu);
	return ready;
}

uint32_t belief_cache_width(const struct belief_cache *map)
{
	uint32_t n;

	if (map == NULL)
		return 0;
	pthread_mutex_lock((pthread_mutex_t *)&map->mu);
	n = map->width;
	pthread_mutex_unlock((pthread_mutex_t *)&map->mu);
	return n;
}

uint32_t belief_cache_height(const struct belief_cache *map)
{
	uint32_t n;

	if (map == NULL)
		return 0;
	pthread_mutex_lock((pthread_mutex_t *)&map->mu);
	n = map->height;
	pthread_mutex_unlock((pthread_mutex_t *)&map->mu);
	return n;
}

uint64_t belief_cache_world_gen(const struct belief_cache *map)
{
	uint64_t n;

	if (map == NULL)
		return 0;
	pthread_mutex_lock((pthread_mutex_t *)&map->mu);
	n = map->world_gen;
	pthread_mutex_unlock((pthread_mutex_t *)&map->mu);
	return n;
}

uint64_t belief_cache_watermark(const struct belief_cache *map)
{
	uint64_t n;

	if (map == NULL)
		return 0;
	pthread_mutex_lock((pthread_mutex_t *)&map->mu);
	n = map->watermark;
	pthread_mutex_unlock((pthread_mutex_t *)&map->mu);
	return n;
}

static void remove_object(struct belief_leaf *leaf, uint32_t slot)
{
	uint32_t last;

	if (leaf == NULL || slot >= leaf->object_count)
		return;
	last = leaf->object_count - 1u;
	if (slot != last) {
		leaf->objects[slot] = leaf->objects[last];
		leaf->name_len[slot] = leaf->name_len[last];
		memcpy(leaf->name[slot], leaf->name[last], sizeof leaf->name[slot]);
	}
	leaf->object_count = last;
	leaf->dirty = 1;
}

static int locate_object(const struct belief_cache *map, uint64_t object_id, uint32_t *leaf_index,
			 uint32_t *slot)
{
	uint32_t i;
	uint32_t o;

	for (i = 0; i < map->leaf_count; i++) {
		struct belief_leaf *leaf = map->slots[i];

		if (leaf == NULL)
			continue;
		for (o = 0; o < leaf->object_count; o++) {
			if (leaf->objects[o].object_id != object_id)
				continue;
			if (leaf_index != NULL)
				*leaf_index = i;
			if (slot != NULL)
				*slot = o;
			return 1;
		}
	}
	return 0;
}

static void copy_name(struct belief_leaf *leaf, uint32_t slot, const char *text, uint16_t text_n)
{
	if (text_n > PROTO_VIEW_NAME_MAX)
		text_n = 0;
	leaf->name_len[slot] = text_n;
	memset(leaf->name[slot], 0, sizeof leaf->name[slot]);
	if (text_n != 0 && text != NULL)
		memcpy(leaf->name[slot], text, text_n);
}

/* 0 stored or left unstored at the leaf cap. -1 the leaf could not be allocated.
 * stored is 1 when this leaf changed. moved is 1 when an older leaf lost the id.
 */
static int place_object(struct belief_cache *map, const struct proto_map_object *obj,
			const char *text, uint16_t text_n, int *stored, uint32_t *index,
			int *moved, uint32_t *old_index)
{
	struct proto_map_object copy;
	struct belief_leaf *leaf;
	uint32_t dest;
	uint32_t found_leaf = 0;
	uint32_t found_slot = 0;
	int found;

	if (stored != NULL)
		*stored = 0;
	if (moved != NULL)
		*moved = 0;
	copy = *obj;
	if (split_cell(map, copy.x, copy.y, &copy.x, &copy.y, &dest, NULL, NULL) != 0)
		return -1;
	found = locate_object(map, copy.object_id, &found_leaf, &found_slot);
	if (found && found_leaf == dest) {
		leaf = map->slots[dest];
		leaf->objects[found_slot] = copy;
		copy_name(leaf, found_slot, text, text_n);
		leaf->dirty = 1;
		if (stored != NULL)
			*stored = 1;
		if (index != NULL)
			*index = dest;
		return 0;
	}
	leaf = map->slots[dest];
	if (leaf != NULL && leaf->object_count >= PROTO_MAP6_OBJECT_CAP)
		return 0;
	if (found) {
		remove_object(map->slots[found_leaf], found_slot);
		if (moved != NULL)
			*moved = 1;
		if (old_index != NULL)
			*old_index = found_leaf;
	}
	leaf = ensure_leaf(map, dest);
	if (leaf == NULL)
		return -1;
	copy_name(leaf, leaf->object_count, text, text_n);
	leaf->objects[leaf->object_count] = copy;
	leaf->object_count++;
	leaf->dirty = 1;
	if (stored != NULL)
		*stored = 1;
	if (index != NULL)
		*index = dest;
	return 0;
}

/* 0 stored or skipped. -1 a leaf could not be allocated.
 * wrote is 1 when the cell bytes were stored.
 */
static int store_cell(struct belief_cache *map, struct proto_map6_cell *cell, int *wrote,
		      uint32_t *index)
{
	struct belief_leaf *leaf;
	struct proto_map6_cell *slot;
	uint32_t at;
	uint32_t lx;
	uint32_t ly;
	int32_t x;
	int32_t y;

	if (wrote != NULL)
		*wrote = 0;
	if (split_cell(map, cell->x, cell->y, &x, &y, &at, &lx, &ly) != 0)
		return -1;
	cell->x = x;
	cell->y = y;
	leaf = map->slots[at];
	slot = leaf != NULL ? &leaf->cells[(size_t)ly * map->side + lx] : NULL;
	if (cell->terrain_id == 0 && (slot == NULL || slot->terrain_id != 0))
		return 0;
	if (leaf == NULL) {
		leaf = ensure_leaf(map, at);
		if (leaf == NULL)
			return -1;
		slot = &leaf->cells[(size_t)ly * map->side + lx];
	}
	*slot = *cell;
	if (cell->watermark > map->watermark)
		map->watermark = cell->watermark;
	leaf->dirty = 1;
	if (wrote != NULL)
		*wrote = 1;
	if (index != NULL)
		*index = at;
	return 0;
}

/* 1 when the last incoming cell here is terrain 0 and the stored
 * terrain is not. That stamp was skipped, so the objects stay.
 */
static int terrain_kept(const struct belief_cache *map, const struct proto_map6_cell *cells,
			uint32_t ncells, int32_t x, int32_t y)
{
	int saw = 0;
	uint32_t terrain = 0;
	uint32_t i;
	struct proto_map6_cell *slot;

	if (cells == NULL)
		return 0;
	for (i = 0; i < ncells; i++) {
		int32_t cx = wrap_axis(cells[i].x, (int32_t)map->width);
		int32_t cy = wrap_axis(cells[i].y, (int32_t)map->height);

		if (cx != x || cy != y)
			continue;
		saw = 1;
		terrain = cells[i].terrain_id;
	}
	if (!saw || terrain != 0)
		return 0;
	slot = cell_ptr((struct belief_cache *)map, x, y);
	return slot != NULL && slot->terrain_id != 0;
}

static int accept_gen(struct belief_cache *map, uint64_t world_gen)
{
	if (!map->known_gen) {
		map->world_gen = world_gen;
		map->known_gen = 1;
		return 1;
	}
	if (map->world_gen != 0 && world_gen == 0)
		return 0;
	if (world_gen != map->world_gen)
		clear_leaves(map, world_gen);
	return 1;
}

int belief_cache_merge(struct belief_cache *map, int32_t origin_x, int32_t origin_y,
		       uint64_t world_gen, const struct proto_map6_cell *cells, uint32_t ncells,
		       const struct proto_map_object *objs, uint32_t nobjs,
		       const char *const *names)
{
	struct touch_set touch;
	uint32_t i;
	int rc = 0;

	if (map == NULL || (ncells != 0 && cells == NULL))
		return -1;
	memset(&touch, 0, sizeof touch);
	pthread_mutex_lock(&map->mu);
	if (!map->ready)
		goto out;
	if (!accept_gen(map, world_gen))
		goto out;
	for (i = 0; i < ncells; i++) {
		struct proto_map6_cell cell = cells[i];
		uint32_t index = 0;
		int wrote = 0;

		if (store_cell(map, &cell, &wrote, &index) != 0) {
			rc = -1;
			goto out;
		}
		if (wrote)
			note_touch(&touch, index);
	}
	for (i = 0; i < map->leaf_count; i++) {
		struct belief_leaf *leaf = map->slots[i];
		uint32_t o;

		if (leaf == NULL)
			continue;
		o = 0;
		while (o < leaf->object_count) {
			uint32_t p;
			int seen = 0;

			if (!in_window(leaf->objects[o].x, leaf->objects[o].y, origin_x, origin_y,
				       (int32_t)map->width) ||
			    terrain_kept(map, cells, ncells, leaf->objects[o].x,
					 leaf->objects[o].y)) {
				o++;
				continue;
			}
			for (p = 0; p < nobjs; p++) {
				if (objs != NULL &&
				    objs[p].object_id == leaf->objects[o].object_id) {
					seen = 1;
					break;
				}
			}
			if (seen) {
				o++;
				continue;
			}
			remove_object(leaf, o);
			note_touch(&touch, i);
		}
	}
	for (i = 0; i < nobjs; i++) {
		struct proto_map_object obj;
		uint16_t name_n = 0;
		uint32_t index = 0;
		uint32_t old_index = 0;
		int stored = 0;
		int moved = 0;

		if (objs == NULL)
			break;
		obj = objs[i];
		if (split_cell(map, obj.x, obj.y, &obj.x, &obj.y, NULL, NULL, NULL) != 0)
			continue;
		if (!in_window(obj.x, obj.y, origin_x, origin_y, (int32_t)map->width))
			continue;
		if (names != NULL && names[i] != NULL)
			name_n = (uint16_t)strlen(names[i]);
		if (place_object(map, &obj, names != NULL ? names[i] : NULL, name_n, &stored,
				 &index, &moved, &old_index) != 0) {
			rc = -1;
			goto out;
		}
		if (stored)
			note_touch(&touch, index);
		if (moved)
			note_touch(&touch, old_index);
	}
out:
	if (map->ready)
		finish_stamp(map, &touch);
	pthread_mutex_unlock(&map->mu);
	return rc;
}

static int take_bytes(const uint8_t **p, const uint8_t *end, void *dst, size_t n)
{
	if ((size_t)(end - *p) < n)
		return -1;
	memcpy(dst, *p, n);
	*p += n;
	return 0;
}

static void drop_at(struct belief_leaf *leaf, int32_t x, int32_t y, const uint64_t *kept,
		    uint32_t nkept)
{
	uint32_t i = 0;

	if (leaf == NULL)
		return;
	while (i < leaf->object_count) {
		uint32_t k;
		int keep = 0;

		if (leaf->objects[i].x != x || leaf->objects[i].y != y) {
			i++;
			continue;
		}
		for (k = 0; k < nkept; k++) {
			if (kept[k] == leaf->objects[i].object_id) {
				keep = 1;
				break;
			}
		}
		if (keep) {
			i++;
			continue;
		}
		remove_object(leaf, i);
	}
}

int belief_cache_delta(struct belief_cache *map, const void *payload, uint32_t nbytes)
{
	const uint8_t *p;
	const uint8_t *end;
	struct proto_view_map_delta hdr;
	struct proto_view6_window win;
	struct touch_set touch;
	uint64_t replaced[PROTO_MAP6_OBJECT_CAP];
	uint32_t nreplaced = 0;
	uint32_t i;
	int rc = 0;

	if (map == NULL)
		return -1;
	memset(&touch, 0, sizeof touch);
	pthread_mutex_lock(&map->mu);
	if (!map->ready)
		goto out;
	if (payload == NULL) {
		rc = -1;
		goto out;
	}
	p = payload;
	end = p + nbytes;
	if (take_bytes(&p, end, &hdr, sizeof hdr) != 0 || hdr.reserved != 0 ||
	    hdr.ruleset_id != 6u || hdr.flags != 0) {
		rc = -1;
		goto out;
	}
	if (take_bytes(&p, end, &win, sizeof win) != 0 || win.reserved0 != 0 ||
	    win.reserved1 != 0 || win.world_gen != hdr.world_gen) {
		rc = -1;
		goto out;
	}
	if (!accept_gen(map, hdr.world_gen))
		goto out;
	for (i = 0; i < hdr.op_count; i++) {
		struct proto_delta_op op;
		const uint8_t *body;

		if (take_bytes(&p, end, &op, sizeof op) != 0 || op.reserved != 0 ||
		    (size_t)(end - p) < op.nbytes) {
			rc = -1;
			goto out;
		}
		body = p;
		p += op.nbytes;
		if (op.code == (uint16_t)PROTO_DELTA_CELL_REPLACE) {
			struct proto_map6_cell cell;
			uint32_t index = 0;
			int wrote = 0;

			if (op.nbytes != sizeof cell) {
				rc = -1;
				goto out;
			}
			memcpy(&cell, body, sizeof cell);
			if (store_cell(map, &cell, &wrote, &index) != 0) {
				rc = -1;
				goto out;
			}
			if (!wrote)
				continue;
			note_touch(&touch, index);
			drop_at(map->slots[index], cell.x, cell.y, replaced, nreplaced);
		} else if (op.code == (uint16_t)PROTO_DELTA_OBJECT_REPLACE) {
			struct proto_map_object obj;
			uint16_t name_n = 0;
			uint16_t reserved = 0;
			const uint8_t *text;
			uint32_t pad;
			uint32_t need;
			uint32_t index = 0;
			uint32_t old_index = 0;
			int stored = 0;
			int moved = 0;

			if (op.nbytes < sizeof obj + 4u) {
				rc = -1;
				goto out;
			}
			memcpy(&obj, body, sizeof obj);
			memcpy(&name_n, body + sizeof obj, sizeof name_n);
			memcpy(&reserved, body + sizeof obj + sizeof name_n, sizeof reserved);
			if (reserved != 0 || name_n > PROTO_VIEW_NAME_MAX) {
				rc = -1;
				goto out;
			}
			pad = (4u - ((uint32_t)name_n % 4u)) % 4u;
			need = (uint32_t)sizeof obj + 4u + name_n + pad;
			if (op.nbytes != need) {
				rc = -1;
				goto out;
			}
			text = body + sizeof obj + 4u;
			if (place_object(map, &obj, (const char *)text, name_n, &stored, &index,
					 &moved, &old_index) != 0) {
				rc = -1;
				goto out;
			}
			if (stored)
				note_touch(&touch, index);
			if (moved)
				note_touch(&touch, old_index);
			if (nreplaced < PROTO_MAP6_OBJECT_CAP)
				replaced[nreplaced++] = obj.object_id;
		} else if (op.code == (uint16_t)PROTO_DELTA_CARGO_REPLACE ||
			   op.code == (uint16_t)PROTO_DELTA_CARGO_ADD ||
			   op.code == (uint16_t)PROTO_DELTA_CARGO_REMOVE) {
			/* The cursor pack comes from the snapshot. These
			 * ops must not fail the team window.
			 */
			if (op.code == (uint16_t)PROTO_DELTA_CARGO_REMOVE) {
				if (op.nbytes != 16u) {
					rc = -1;
					goto out;
				}
			} else {
				uint16_t name_len;
				uint16_t reserved;
				uint32_t pad;

				if (op.nbytes < 28u) {
					rc = -1;
					goto out;
				}
				memcpy(&name_len, body + 24, sizeof name_len);
				memcpy(&reserved, body + 26, sizeof reserved);
				if (reserved != 0 || name_len > PROTO_VIEW_NAME_MAX) {
					rc = -1;
					goto out;
				}
				pad = (4u - ((uint32_t)name_len % 4u)) % 4u;
				if (op.nbytes != 28u + (uint32_t)name_len + pad) {
					rc = -1;
					goto out;
				}
			}
		} else {
			rc = -1;
			goto out;
		}
	}
	if (p != end)
		rc = -1;
out:
	if (map->ready)
		finish_stamp(map, &touch);
	pthread_mutex_unlock(&map->mu);
	return rc;
}

static void clamp_locked(const struct belief_cache *map, uint32_t view_w, uint32_t view_h,
			 int32_t *view_x, int32_t *view_y)
{
	if (!map->ready || view_w == 0 || view_h == 0 || view_w > map->width ||
	    view_h > map->height) {
		*view_x = 0;
		*view_y = 0;
		return;
	}
	*view_x = wrap_axis(*view_x, (int32_t)map->width);
	*view_y = wrap_axis(*view_y, (int32_t)map->height);
}

void belief_cache_span(const struct belief_cache *map, uint32_t term_cols, uint32_t term_rows,
		       uint32_t *view_w, uint32_t *view_h)
{
	uint32_t w = 0;
	uint32_t h = 0;

	if (map != NULL) {
		pthread_mutex_lock((pthread_mutex_t *)&map->mu);
		if (map->ready && term_cols > 0 && term_rows > 0) {
			w = map->width < term_cols ? map->width : term_cols;
			h = map->height < term_rows ? map->height : term_rows;
		}
		pthread_mutex_unlock((pthread_mutex_t *)&map->mu);
	}
	if (view_w != NULL)
		*view_w = w;
	if (view_h != NULL)
		*view_h = h;
}

void belief_cache_clamp(const struct belief_cache *map, uint32_t view_w, uint32_t view_h,
			int32_t *view_x, int32_t *view_y)
{
	if (view_x == NULL || view_y == NULL)
		return;
	if (map == NULL) {
		*view_x = 0;
		*view_y = 0;
		return;
	}
	pthread_mutex_lock((pthread_mutex_t *)&map->mu);
	clamp_locked(map, view_w, view_h, view_x, view_y);
	pthread_mutex_unlock((pthread_mutex_t *)&map->mu);
}

static void include_seen(int *any, int32_t *min_x, int32_t *min_y, int32_t *max_x, int32_t *max_y,
			 int32_t x, int32_t y)
{
	if (!*any) {
		*min_x = x;
		*max_x = x;
		*min_y = y;
		*max_y = y;
		*any = 1;
		return;
	}
	if (x < *min_x)
		*min_x = x;
	if (y < *min_y)
		*min_y = y;
	if (x > *max_x)
		*max_x = x;
	if (y > *max_y)
		*max_y = y;
}

/* Center the view on terrain and objects. An empty map stays put. */
static void seen_origin(const struct belief_cache *map, uint32_t view_w, uint32_t view_h,
			int32_t *view_x, int32_t *view_y)
{
	int any = 0;
	int32_t min_x = 0;
	int32_t min_y = 0;
	int32_t max_x = 0;
	int32_t max_y = 0;
	int32_t span_x;
	int32_t span_y;
	uint32_t i;

	if (view_w == 0 || view_h == 0 || map->side == 0)
		return;
	for (i = 0; i < map->leaf_count; i++) {
		const struct belief_leaf *leaf = map->slots[i];
		uint32_t ox;
		uint32_t oy;
		uint32_t lx;
		uint32_t ly;
		uint32_t o;

		if (leaf == NULL)
			continue;
		ox = (i % map->leaves_wide) * map->side;
		oy = (i / map->leaves_wide) * map->side;
		for (ly = 0; ly < map->side; ly++) {
			for (lx = 0; lx < map->side; lx++) {
				const struct proto_map6_cell *cell =
					&leaf->cells[(size_t)ly * map->side + lx];

				if (cell->terrain_id == 0)
					continue;
				include_seen(&any, &min_x, &min_y, &max_x, &max_y,
					     (int32_t)(ox + lx), (int32_t)(oy + ly));
			}
		}
		for (o = 0; o < leaf->object_count; o++) {
			if (!on_map(map, leaf->objects[o].x, leaf->objects[o].y))
				continue;
			include_seen(&any, &min_x, &min_y, &max_x, &max_y, leaf->objects[o].x,
				     leaf->objects[o].y);
		}
	}
	if (!any)
		return;
	span_x = max_x - min_x + 1;
	span_y = max_y - min_y + 1;
	if (span_x >= (int32_t)view_w)
		*view_x = min_x + (span_x - (int32_t)view_w) / 2;
	else
		*view_x = min_x - ((int32_t)view_w - span_x) / 2;
	if (span_y >= (int32_t)view_h)
		*view_y = min_y + (span_y - (int32_t)view_h) / 2;
	else
		*view_y = min_y - ((int32_t)view_h - span_y) / 2;
}

void belief_cache_home(const struct belief_cache *map, uint32_t view_w, uint32_t view_h,
		       int have_player, int32_t player_x, int32_t player_y, int32_t *view_x,
		       int32_t *view_y)
{
	int32_t x = 0;
	int32_t y = 0;

	if (view_x == NULL || view_y == NULL)
		return;
	if (map == NULL) {
		*view_x = 0;
		*view_y = 0;
		return;
	}
	pthread_mutex_lock((pthread_mutex_t *)&map->mu);
	if (have_player && view_w > 0 && view_h > 0) {
		uint32_t col = view_w / 2u;
		uint32_t row = view_h / 2u;

		x = player_x - (int32_t)col;
		y = player_y - (int32_t)((view_h - 1u) - row);
	} else {
		seen_origin(map, view_w, view_h, &x, &y);
	}
	clamp_locked(map, view_w, view_h, &x, &y);
	pthread_mutex_unlock((pthread_mutex_t *)&map->mu);
	*view_x = x;
	*view_y = y;
}

void belief_cache_place(int32_t player_x, int32_t player_y, uint32_t view_w, uint32_t view_h,
			uint32_t player_col, uint32_t player_row, int32_t *view_x,
			int32_t *view_y)
{
	if (view_x == NULL || view_y == NULL)
		return;
	if (view_w == 0 || view_h == 0) {
		*view_x = 0;
		*view_y = 0;
		return;
	}
	if (player_col >= view_w)
		player_col = view_w - 1u;
	if (player_row >= view_h)
		player_row = view_h - 1u;
	*view_x = player_x - (int32_t)player_col;
	*view_y = player_y - (int32_t)((view_h - 1u) - player_row);
}

int belief_cache_nudge(const struct belief_cache *map, uint32_t view_w, uint32_t view_h, int dx,
		       int dy, int32_t *view_x, int32_t *view_y)
{
	int32_t x;
	int32_t y;
	int moved;

	if (map == NULL || view_x == NULL || view_y == NULL)
		return 0;
	x = *view_x + dx;
	y = *view_y + dy;
	pthread_mutex_lock((pthread_mutex_t *)&map->mu);
	clamp_locked(map, view_w, view_h, &x, &y);
	moved = x != *view_x || y != *view_y;
	pthread_mutex_unlock((pthread_mutex_t *)&map->mu);
	*view_x = x;
	*view_y = y;
	return moved;
}

char belief_player_glyph(uint64_t object_id)
{
	uint64_t account;

	if (object_id < PROTO_PLAYER_OBJECT_BASE)
		return 'P';
	account = object_id - PROTO_PLAYER_OBJECT_BASE;
	if (account >= 1u && account <= 9u)
		return (char)('0' + (int)account);
	return 'P';
}

static char terrain_glyph(uint32_t terrain)
{
	if (terrain == 0)
		return ' ';
	if (terrain == PROTO_TERRAIN_WATER)
		return '~';
	if (terrain == PROTO_TERRAIN_COAST)
		return '.';
	if (terrain == PROTO_TERRAIN_PLAINS)
		return ',';
	if (terrain == PROTO_TERRAIN_FOREST)
		return ';';
	if (terrain == PROTO_TERRAIN_MOUNTAIN)
		return '^';
	return '?';
}

/* 0 is a login player and covers the cell. 1 is a living letter.
 * 2 is a corpse letter. Then a bag, a hall, meat, and anything else.
 */
static int glyph_class(uint32_t kind)
{
	if (kind == 30u)
		return 0;
	if (kind == 40u || kind == 50u || kind == 60u || kind == 70u || kind == 80u ||
	    kind == 90u)
		return 1;
	if (kind == 31u || kind == 41u || kind == 51u || kind == 61u || kind == 71u ||
	    kind == 81u || kind == 91u)
		return 2;
	if (kind == 22u)
		return 3;
	if (kind == 20u)
		return 4;
	if (kind == 11u)
		return 5;
	return 6;
}

static char kind_glyph(uint32_t kind, uint64_t object_id)
{
	if (kind == 30u)
		return belief_player_glyph(object_id);
	if (kind == 31u)
		return 'p';
	if (kind == 40u)
		return 'H';
	if (kind == 41u)
		return 'h';
	if (kind == 50u)
		return 'D';
	if (kind == 51u)
		return 'd';
	if (kind == 60u)
		return 'R';
	if (kind == 61u)
		return 'r';
	if (kind == 70u)
		return 'S';
	if (kind == 71u)
		return 's';
	if (kind == 80u)
		return 'L';
	if (kind == 81u)
		return 'l';
	if (kind == 90u)
		return 'B';
	if (kind == 91u)
		return 'b';
	if (kind == 22u)
		return '@';
	if (kind == 20u)
		return '#';
	if (kind == 11u)
		return '{';
	return '?';
}

/* Kind 30 covers the cell. Otherwise the lowest living letter
 * wins, then the lowest corpse letter, then a bag, a hall, and
 * meat. A named glyph beats ?. 0 means no object.
 */
static char object_glyph(const struct belief_cache *map, int32_t x, int32_t y)
{
	int32_t wx;
	int32_t wy;
	uint32_t index;
	struct belief_leaf *leaf;
	int have = 0;
	int best_class = 7;
	uint32_t best_kind = 0;
	char best = 0;
	uint32_t i;

	if (split_cell(map, x, y, &wx, &wy, &index, NULL, NULL) != 0)
		return 0;
	leaf = map->slots[index];
	if (leaf == NULL)
		return 0;
	for (i = 0; i < leaf->object_count; i++) {
		const struct proto_map_object *obj = &leaf->objects[i];
		int class;

		if (obj->x != wx || obj->y != wy)
			continue;
		class = glyph_class(obj->designation_id);
		if (have && class > best_class)
			continue;
		if (have && class == best_class &&
		    ((class != 1 && class != 2) || obj->designation_id >= best_kind))
			continue;
		have = 1;
		best_class = class;
		best_kind = obj->designation_id;
		best = kind_glyph(obj->designation_id, obj->object_id);
	}
	if (!have)
		return 0;
	return best;
}

int belief_cache_paint(const struct belief_cache *map, int32_t view_x, int32_t view_y,
		       uint32_t view_w, uint32_t view_h, int have_live, int32_t live_x,
		       int32_t live_y, int have_player, int32_t player_x, int32_t player_y,
		       char player_glyph, char *chars, uint8_t *dim)
{
	uint32_t row;
	uint32_t col;

	if (map == NULL || chars == NULL || dim == NULL || view_w == 0 || view_h == 0)
		return -1;
	pthread_mutex_lock((pthread_mutex_t *)&map->mu);
	if (!map->ready) {
		pthread_mutex_unlock((pthread_mutex_t *)&map->mu);
		return -1;
	}
	for (row = 0; row < view_h; row++) {
		int32_t y = view_y + (int32_t)view_h - 1 - (int32_t)row;

		for (col = 0; col < view_w; col++) {
			int32_t x = view_x + (int32_t)col;
			int32_t sx = wrap_axis(x, (int32_t)map->width);
			int32_t sy = wrap_axis(y, (int32_t)map->height);
			size_t at = (size_t)row * view_w + col;
			struct proto_map6_cell *slot;
			char glyph = ' ';
			char obj;
			int live = 0;

			obj = object_glyph(map, sx, sy);
			if (obj != 0)
				glyph = obj;
			else {
				slot = cell_ptr((struct belief_cache *)map, sx, sy);
				if (slot != NULL)
					glyph = terrain_glyph(slot->terrain_id);
			}
			if (have_player && player_glyph != 0 &&
			    wrap_axis(x, (int32_t)map->width) ==
				    wrap_axis(player_x, (int32_t)map->width) &&
			    wrap_axis(y, (int32_t)map->height) ==
				    wrap_axis(player_y, (int32_t)map->height))
				glyph = player_glyph;
			if (have_live &&
			    in_window(x, y, live_x, live_y, (int32_t)map->width))
				live = 1;
			chars[at] = glyph;
			dim[at] = (uint8_t)(live ? 0 : 1);
		}
	}
	pthread_mutex_unlock((pthread_mutex_t *)&map->mu);
	return 0;
}

void belief_cache_axes(const struct belief_cache *map, uint16_t *side, uint16_t *wide)
{
	uint16_t s = (uint16_t)BELIEF_LEAF_SIDE;
	uint16_t w = (uint16_t)BELIEF_LEAVES_WIDE;

	if (map != NULL) {
		pthread_mutex_lock((pthread_mutex_t *)&map->mu);
		if (map->have_grid) {
			s = map->side;
			w = map->leaves_wide;
		}
		pthread_mutex_unlock((pthread_mutex_t *)&map->mu);
	}
	if (side != NULL)
		*side = s;
	if (wide != NULL)
		*wide = w;
}

int belief_walkable(uint32_t terrain)
{
	return terrain == PROTO_TERRAIN_COAST || terrain == PROTO_TERRAIN_PLAINS ||
	       terrain == PROTO_TERRAIN_FOREST;
}

int32_t belief_wrap(int32_t v, uint16_t side, uint16_t wide)
{
	int32_t world;

	if (side == 0 || wide == 0)
		return v;
	world = (int32_t)side * (int32_t)wide;
	return wrap_axis(v, world);
}

int belief_leaf_index(int32_t x, int32_t y, uint16_t side, uint16_t wide, uint32_t *index)
{
	int32_t world;
	int32_t sx;
	int32_t sy;
	int32_t gx;
	int32_t gy;

	if (index == NULL || side == 0 || wide == 0)
		return -1;
	world = (int32_t)side * (int32_t)wide;
	sx = wrap_axis(x, world);
	sy = wrap_axis(y, world);
	gx = sx / (int32_t)side;
	gy = sy / (int32_t)side;
	*index = (uint32_t)gy * wide + (uint32_t)gx;
	return 0;
}

int belief_body_text(char *dst, size_t cap, int32_t x, int32_t y, uint16_t side, uint16_t wide)
{
	uint32_t index;
	int n;

	if (dst == NULL || cap == 0)
		return -1;
	dst[0] = '\0';
	if (belief_leaf_index(x, y, side, wide, &index) != 0)
		return -1;
	n = snprintf(dst, cap, "leaf %u (%d,%d)", index, (int)belief_wrap(x, side, wide),
		     (int)belief_wrap(y, side, wide));
	if (n < 0 || (size_t)n >= cap)
		return -1;
	return 0;
}

int belief_cardinal(const struct proto_map_cell *cells, uint32_t n, int32_t body_x, int32_t body_y,
		    int dx, int dy, uint16_t side, uint16_t wide, int32_t *dest_x, int32_t *dest_y)
{
	int32_t sx;
	int32_t sy;
	uint32_t i;

	if (n != 0 && cells == NULL)
		return 0;
	if (dx < -1 || dx > 1 || dy < -1 || dy > 1 || (dx == 0 && dy == 0))
		return 0;
	sx = body_x + dx;
	sy = body_y + dy;
	for (i = 0; i < n; i++) {
		if (cells[i].x != sx || cells[i].y != sy)
			continue;
		if (!belief_walkable(cells[i].material_id))
			return 0;
		if (dest_x != NULL)
			*dest_x = belief_wrap(sx, side, wide);
		if (dest_y != NULL)
			*dest_y = belief_wrap(sy, side, wide);
		return 1;
	}
	return 0;
}
