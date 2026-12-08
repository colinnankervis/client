#include "belief.h"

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

struct belief_cache {
	pthread_mutex_t mu;
	uint32_t width;
	uint32_t height;
	uint64_t world_gen;
	uint64_t watermark;
	int ready;
	int known_gen;
	struct proto_map6_cell *cells;
	struct proto_map_object objects[PROTO_MAP6_OBJECT_CAP];
	uint16_t name_len[PROTO_MAP6_OBJECT_CAP];
	char name[PROTO_MAP6_OBJECT_CAP][PROTO_VIEW_NAME_MAX + 1];
	uint32_t object_count;
};

static struct proto_map6_cell *cell_at(struct belief_cache *map, uint32_t x, uint32_t y)
{
	return &map->cells[(size_t)y * map->width + x];
}

static int on_map(const struct belief_cache *map, int32_t x, int32_t y)
{
	return x >= 0 && y >= 0 && (uint32_t)x < map->width && (uint32_t)y < map->height;
}

static int32_t wrap_axis(int32_t v, int32_t world)
{
	if (world <= 0)
		return v;
	v %= world;
	if (v < 0)
		v += world;
	return v;
}

/* dx and dy are the wrapped distance east and north of the origin.
 * A window that crosses 799 and 0 still matches.
 */
static int in_window(int32_t x, int32_t y, int32_t origin_x, int32_t origin_y)
{
	int32_t dx = wrap_axis(x - origin_x, (int32_t)BELIEF_WORLD_SIDE);
	int32_t dy = wrap_axis(y - origin_y, (int32_t)BELIEF_WORLD_SIDE);

	return dx >= 0 && dx < (int32_t)PROTO_VIEW6_SIDE && dy >= 0 &&
	       dy < (int32_t)PROTO_VIEW6_SIDE;
}

static void wipe_objects(struct belief_cache *map)
{
	memset(map->objects, 0, sizeof map->objects);
	memset(map->name_len, 0, sizeof map->name_len);
	memset(map->name, 0, sizeof map->name);
	map->object_count = 0;
}

static void clear_cells(struct belief_cache *map, uint64_t world_gen)
{
	memset(map->cells, 0, (size_t)map->width * (size_t)map->height * sizeof *map->cells);
	wipe_objects(map);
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
	map->cells = calloc((size_t)BELIEF_WORLD_SIDE * (size_t)BELIEF_WORLD_SIDE, sizeof *map->cells);
	if (map->cells == NULL) {
		free(map);
		return NULL;
	}
	if (pthread_mutex_init(&map->mu, NULL) != 0) {
		free(map->cells);
		free(map);
		return NULL;
	}
	map->width = BELIEF_WORLD_SIDE;
	map->height = BELIEF_WORLD_SIDE;
	map->ready = 1;
	return map;
}

void belief_cache_free(struct belief_cache *map)
{
	if (map == NULL)
		return;
	pthread_mutex_destroy(&map->mu);
	free(map->cells);
	free(map);
}

/* 36 bytes, little-endian, no padding. Not a MAP6 file. */
struct __attribute__((packed)) map_cache_hdr {
	char magic[4];
	uint32_t width;
	uint32_t height;
	uint32_t known_gen;
	uint32_t object_count;
	uint64_t world_gen;
	uint64_t watermark;
};

/* 40-byte object, name_len, zero, 32 name bytes. */
struct __attribute__((packed)) map_cache_obj {
	struct proto_map_object obj;
	uint16_t name_len;
	uint16_t reserved;
	char name[PROTO_VIEW_NAME_MAX];
};

_Static_assert(sizeof(struct map_cache_hdr) == 36u, "map cache header");
_Static_assert(sizeof(struct map_cache_obj) == 76u, "map cache object");
_Static_assert(PROTO_VIEW_NAME_MAX == 32u, "map cache name");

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

static int bytes_zero(const void *src, size_t n)
{
	const uint8_t *p = src;
	size_t i;

	for (i = 0; i < n; i++) {
		if (p[i] != 0)
			return 0;
	}
	return 1;
}

static void load_reset(struct belief_cache *map)
{
	size_t n = (size_t)BELIEF_WORLD_SIDE * (size_t)BELIEF_WORLD_SIDE * sizeof *map->cells;

	memset(map->cells, 0, n);
	wipe_objects(map);
	map->world_gen = 0;
	map->watermark = 0;
	map->known_gen = 0;
}

int map_cache_file(char *dst, size_t cap, const char *root, const char *game)
{
	int n;

	if (dst == NULL || cap == 0 || game == NULL || game[0] == '\0' ||
	    strchr(game, '/') != NULL)
		return -1;
	if (root == NULL || root[0] == '\0')
		root = ".";
	n = snprintf(dst, cap, "%s/%s/map_cache/store/store.str", root, game);
	if (n < 0 || (size_t)n >= cap)
		return -1;
	return 0;
}

int belief_cache_load(struct belief_cache *map, const char *path)
{
	struct map_cache_hdr hdr;
	struct stat st;
	size_t cells_n;
	size_t expect;
	uint32_t i;
	int fd;

	if (map == NULL || path == NULL || path[0] == '\0')
		return -1;
	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return errno == ENOENT ? 1 : -1;
	if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
		close(fd);
		return -1;
	}
	if (read_full(fd, &hdr, sizeof hdr) != 0) {
		close(fd);
		return -1;
	}
	if (memcmp(hdr.magic, "MC01", 4) != 0 || hdr.width != BELIEF_WORLD_SIDE ||
	    hdr.height != BELIEF_WORLD_SIDE || (hdr.known_gen != 0 && hdr.known_gen != 1) ||
	    hdr.object_count > PROTO_MAP6_OBJECT_CAP) {
		close(fd);
		return -1;
	}
	cells_n = (size_t)BELIEF_WORLD_SIDE * (size_t)BELIEF_WORLD_SIDE * sizeof(struct proto_map6_cell);
	expect = sizeof hdr + cells_n + (size_t)hdr.object_count * sizeof(struct map_cache_obj);
	if (st.st_size < 0 || (uint64_t)st.st_size != (uint64_t)expect) {
		close(fd);
		return -1;
	}
	if (hdr.known_gen == 0 &&
	    (hdr.world_gen != 0 || hdr.watermark != 0 || hdr.object_count != 0)) {
		close(fd);
		return -1;
	}
	pthread_mutex_lock(&map->mu);
	if (read_full(fd, map->cells, cells_n) != 0) {
		load_reset(map);
		pthread_mutex_unlock(&map->mu);
		close(fd);
		return -1;
	}
	if (hdr.known_gen == 0 && !bytes_zero(map->cells, cells_n)) {
		load_reset(map);
		pthread_mutex_unlock(&map->mu);
		close(fd);
		return -1;
	}
	for (i = 0; i < hdr.object_count; i++) {
		struct map_cache_obj rec;

		if (read_full(fd, &rec, sizeof rec) != 0 || rec.reserved != 0 ||
		    rec.name_len > PROTO_VIEW_NAME_MAX || rec.obj.x < 0 || rec.obj.y < 0 ||
		    rec.obj.x >= (int32_t)BELIEF_WORLD_SIDE ||
		    rec.obj.y >= (int32_t)BELIEF_WORLD_SIDE) {
			load_reset(map);
			pthread_mutex_unlock(&map->mu);
			close(fd);
			return -1;
		}
		map->objects[i] = rec.obj;
		map->name_len[i] = rec.name_len;
		memset(map->name[i], 0, sizeof map->name[i]);
		if (rec.name_len != 0)
			memcpy(map->name[i], rec.name, rec.name_len);
	}
	map->object_count = hdr.object_count;
	map->world_gen = hdr.world_gen;
	map->watermark = hdr.watermark;
	map->known_gen = hdr.known_gen != 0;
	pthread_mutex_unlock(&map->mu);
	close(fd);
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

static int parent_dir(char *dir, size_t cap, const char *path)
{
	const char *slash;
	size_t n;

	slash = strrchr(path, '/');
	if (slash == NULL) {
		if (cap < 2)
			return -1;
		dir[0] = '.';
		dir[1] = '\0';
		return 0;
	}
	if (slash == path) {
		if (cap < 2)
			return -1;
		dir[0] = '/';
		dir[1] = '\0';
		return 0;
	}
	n = (size_t)(slash - path);
	if (n + 1 > cap)
		return -1;
	memcpy(dir, path, n);
	dir[n] = '\0';
	return 0;
}

int belief_cache_save(const struct belief_cache *map, const char *path)
{
	struct map_cache_hdr hdr;
	char dir[PATH_MAX];
	char tmp[PATH_MAX];
	struct belief_cache *live;
	size_t cells_n;
	uint32_t count;
	uint32_t i;
	int fd = -1;
	int dfd = -1;
	int rc = -1;

	if (map == NULL || path == NULL || path[0] == '\0')
		return -1;
	if (strlen(path) + 4 >= sizeof tmp)
		return -1;
	if (parent_dir(dir, sizeof dir, path) != 0 || mkdir_p(dir) != 0)
		return -1;
	memcpy(tmp, path, strlen(path) + 1);
	memcpy(tmp + strlen(path), ".tmp", 5);
	live = (struct belief_cache *)map;
	pthread_mutex_lock(&live->mu);
	memset(&hdr, 0, sizeof hdr);
	memcpy(hdr.magic, "MC01", 4);
	hdr.width = live->width;
	hdr.height = live->height;
	hdr.known_gen = live->known_gen ? 1u : 0u;
	hdr.object_count = live->object_count;
	hdr.world_gen = live->world_gen;
	hdr.watermark = live->watermark;
	if (hdr.width != BELIEF_WORLD_SIDE || hdr.height != BELIEF_WORLD_SIDE ||
	    hdr.object_count > PROTO_MAP6_OBJECT_CAP) {
		pthread_mutex_unlock(&live->mu);
		return -1;
	}
	fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	if (fd < 0) {
		pthread_mutex_unlock(&live->mu);
		return -1;
	}
	if (fchmod(fd, 0600) != 0)
		goto out;
	cells_n = (size_t)BELIEF_WORLD_SIDE * (size_t)BELIEF_WORLD_SIDE *
		  sizeof(struct proto_map6_cell);
	count = hdr.object_count;
	if (write_full(fd, &hdr, sizeof hdr) != 0 || write_full(fd, live->cells, cells_n) != 0)
		goto out;
	for (i = 0; i < count; i++) {
		struct map_cache_obj rec;

		memset(&rec, 0, sizeof rec);
		rec.obj = live->objects[i];
		rec.name_len = live->name_len[i];
		if (rec.name_len > PROTO_VIEW_NAME_MAX)
			goto out;
		if (rec.name_len != 0)
			memcpy(rec.name, live->name[i], rec.name_len);
		if (write_full(fd, &rec, sizeof rec) != 0)
			goto out;
	}
	if (fsync(fd) != 0)
		goto out;
	rc = 0;
out:
	if (fd >= 0)
		close(fd);
	pthread_mutex_unlock(&live->mu);
	if (rc != 0) {
		unlink(tmp);
		return -1;
	}
	if (rename(tmp, path) != 0) {
		unlink(tmp);
		return -1;
	}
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

static int upsert_object(struct belief_cache *map, const struct proto_map_object *obj,
			 const char *text, uint16_t text_n)
{
	uint32_t i;
	uint32_t slot;

	if (text_n > PROTO_VIEW_NAME_MAX)
		text_n = 0;
	for (i = 0; i < map->object_count; i++) {
		if (map->objects[i].object_id != obj->object_id)
			continue;
		map->objects[i] = *obj;
		map->name_len[i] = text_n;
		memset(map->name[i], 0, sizeof map->name[i]);
		if (text_n != 0 && text != NULL)
			memcpy(map->name[i], text, text_n);
		return 0;
	}
	if (map->object_count >= PROTO_MAP6_OBJECT_CAP)
		return 0;
	slot = map->object_count++;
	map->objects[slot] = *obj;
	map->name_len[slot] = text_n;
	memset(map->name[slot], 0, sizeof map->name[slot]);
	if (text_n != 0 && text != NULL)
		memcpy(map->name[slot], text, text_n);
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

	if (cells == NULL)
		return 0;
	for (i = 0; i < ncells; i++) {
		int32_t cx = wrap_axis(cells[i].x, (int32_t)BELIEF_WORLD_SIDE);
		int32_t cy = wrap_axis(cells[i].y, (int32_t)BELIEF_WORLD_SIDE);

		if (cx != x || cy != y)
			continue;
		saw = 1;
		terrain = cells[i].terrain_id;
	}
	if (!saw || terrain != 0 || !on_map(map, x, y))
		return 0;
	return map->cells[(size_t)y * map->width + (uint32_t)x].terrain_id != 0;
}

int belief_cache_merge(struct belief_cache *map, int32_t origin_x, int32_t origin_y,
		       uint64_t world_gen, const struct proto_map6_cell *cells, uint32_t ncells,
		       const struct proto_map_object *objs, uint32_t nobjs,
		       const char *const *names)
{
	uint32_t i;

	if (map == NULL || (ncells != 0 && cells == NULL))
		return -1;
	pthread_mutex_lock(&map->mu);
	if (!map->known_gen) {
		map->world_gen = world_gen;
		map->known_gen = 1;
	} else if (map->world_gen != 0 && world_gen == 0) {
		pthread_mutex_unlock(&map->mu);
		return 0;
	} else if (world_gen != map->world_gen) {
		clear_cells(map, world_gen);
	}
	for (i = 0; i < ncells; i++) {
		struct proto_map6_cell cell = cells[i];
		struct proto_map6_cell *slot;

		cell.x = wrap_axis(cell.x, (int32_t)BELIEF_WORLD_SIDE);
		cell.y = wrap_axis(cell.y, (int32_t)BELIEF_WORLD_SIDE);
		if (!on_map(map, cell.x, cell.y))
			continue;
		slot = cell_at(map, (uint32_t)cell.x, (uint32_t)cell.y);
		if (cell.terrain_id == 0 && slot->terrain_id != 0)
			continue;
		*slot = cell;
		if (cell.watermark > map->watermark)
			map->watermark = cell.watermark;
	}
	i = 0;
	while (i < map->object_count) {
		uint32_t o;
		int seen = 0;

		if (!in_window(map->objects[i].x, map->objects[i].y, origin_x, origin_y)) {
			i++;
			continue;
		}
		if (terrain_kept(map, cells, ncells, map->objects[i].x, map->objects[i].y)) {
			i++;
			continue;
		}
		for (o = 0; o < nobjs; o++) {
			if (objs != NULL && objs[o].object_id == map->objects[i].object_id) {
				seen = 1;
				break;
			}
		}
		if (seen) {
			i++;
			continue;
		}
		map->object_count--;
		map->objects[i] = map->objects[map->object_count];
		map->name_len[i] = map->name_len[map->object_count];
		memcpy(map->name[i], map->name[map->object_count], sizeof map->name[i]);
	}
	for (i = 0; i < nobjs; i++) {
		struct proto_map_object obj;
		uint16_t name_n = 0;

		if (objs == NULL)
			break;
		obj = objs[i];
		obj.x = wrap_axis(obj.x, (int32_t)BELIEF_WORLD_SIDE);
		obj.y = wrap_axis(obj.y, (int32_t)BELIEF_WORLD_SIDE);
		if (!in_window(obj.x, obj.y, origin_x, origin_y) || !on_map(map, obj.x, obj.y))
			continue;
		if (names != NULL && names[i] != NULL)
			name_n = (uint16_t)strlen(names[i]);
		upsert_object(map, &obj, names != NULL ? names[i] : NULL, name_n);
	}
	pthread_mutex_unlock(&map->mu);
	return 0;
}

static int take_bytes(const uint8_t **p, const uint8_t *end, void *dst, size_t n)
{
	if ((size_t)(end - *p) < n)
		return -1;
	memcpy(dst, *p, n);
	*p += n;
	return 0;
}

/* kept holds object ids this payload has already replaced. */
static void drop_at(struct belief_cache *map, int32_t x, int32_t y, const uint64_t *kept,
		    uint32_t nkept)
{
	uint32_t i = 0;

	while (i < map->object_count) {
		uint32_t k;
		int keep = 0;

		if (map->objects[i].x != x || map->objects[i].y != y) {
			i++;
			continue;
		}
		for (k = 0; k < nkept; k++) {
			if (kept[k] == map->objects[i].object_id) {
				keep = 1;
				break;
			}
		}
		if (keep) {
			i++;
			continue;
		}
		map->object_count--;
		map->objects[i] = map->objects[map->object_count];
		map->name_len[i] = map->name_len[map->object_count];
		memcpy(map->name[i], map->name[map->object_count], sizeof map->name[i]);
	}
}

int belief_cache_delta(struct belief_cache *map, const void *payload, uint32_t nbytes)
{
	const uint8_t *p;
	const uint8_t *end;
	struct proto_view_map_delta hdr;
	struct proto_view6_window win;
	uint64_t replaced[PROTO_MAP6_OBJECT_CAP];
	uint32_t nreplaced = 0;
	uint32_t i;
	int rc = 0;

	if (map == NULL || payload == NULL)
		return -1;
	pthread_mutex_lock(&map->mu);
	if (!map->ready) {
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
	if (!map->known_gen) {
		map->world_gen = hdr.world_gen;
		map->known_gen = 1;
	} else if (map->world_gen != 0 && hdr.world_gen == 0) {
		goto out;
	} else if (hdr.world_gen != map->world_gen) {
		clear_cells(map, hdr.world_gen);
	}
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
			struct proto_map6_cell *slot;

			if (op.nbytes != sizeof cell) {
				rc = -1;
				goto out;
			}
			memcpy(&cell, body, sizeof cell);
			cell.x = wrap_axis(cell.x, (int32_t)map->width);
			cell.y = wrap_axis(cell.y, (int32_t)map->height);
			if (!on_map(map, cell.x, cell.y)) {
				rc = -1;
				goto out;
			}
			slot = cell_at(map, (uint32_t)cell.x, (uint32_t)cell.y);
			/* Terrain 0 does not wipe a stored terrain or its objects. */
			if (cell.terrain_id == 0 && slot->terrain_id != 0)
				continue;
			*slot = cell;
			if (cell.watermark > map->watermark)
				map->watermark = cell.watermark;
			drop_at(map, cell.x, cell.y, replaced, nreplaced);
		} else if (op.code == (uint16_t)PROTO_DELTA_OBJECT_REPLACE) {
			struct proto_map_object obj;
			uint16_t name_n = 0;
			uint16_t reserved = 0;
			const uint8_t *text;
			uint32_t pad;
			uint32_t need;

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
			obj.x = wrap_axis(obj.x, (int32_t)map->width);
			obj.y = wrap_axis(obj.y, (int32_t)map->height);
			if (!on_map(map, obj.x, obj.y)) {
				rc = -1;
				goto out;
			}
			upsert_object(map, &obj, (const char *)text, name_n);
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
	pthread_mutex_unlock(&map->mu);
	return rc;
}

/* Fold the origin into the square. A window may cross the edge. */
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

static void include_seen(int *any, int32_t *min_x, int32_t *min_y, int32_t *max_x,
			 int32_t *max_y, int32_t x, int32_t y)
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
	uint32_t y;
	uint32_t x;
	uint32_t i;

	if (view_w == 0 || view_h == 0)
		return;
	for (y = 0; y < map->height; y++) {
		for (x = 0; x < map->width; x++) {
			const struct proto_map6_cell *cell = &map->cells[(size_t)y * map->width + x];

			if (cell->terrain_id == 0)
				continue;
			include_seen(&any, &min_x, &min_y, &max_x, &max_y, (int32_t)x,
				     (int32_t)y);
		}
	}
	for (i = 0; i < map->object_count; i++) {
		int32_t ox = map->objects[i].x;
		int32_t oy = map->objects[i].y;

		if (!on_map(map, ox, oy))
			continue;
		include_seen(&any, &min_x, &min_y, &max_x, &max_y, ox, oy);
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

/* Kind 30. Accounts 1 through 9 draw that digit. Any other body draws P. */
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
	int have = 0;
	int best_class = 7;
	uint32_t best_kind = 0;
	char best = 0;
	uint32_t i;

	for (i = 0; i < map->object_count; i++) {
		const struct proto_map_object *obj = &map->objects[i];
		int class;

		if (obj->x != x || obj->y != y)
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
			char glyph = ' ';
			int live = 0;

			if (on_map(map, sx, sy)) {
				char obj = object_glyph(map, sx, sy);

				if (obj != 0)
					glyph = obj;
				else
					glyph = terrain_glyph(cell_at((struct belief_cache *)map,
								      (uint32_t)sx, (uint32_t)sy)
								      ->terrain_id);
			}
			if (have_player && player_glyph != 0 &&
			    wrap_axis(x, (int32_t)map->width) ==
				    wrap_axis(player_x, (int32_t)map->width) &&
			    wrap_axis(y, (int32_t)map->height) ==
				    wrap_axis(player_y, (int32_t)map->height))
				glyph = player_glyph;
			if (have_live && in_window(x, y, live_x, live_y))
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
	(void)map;
	if (side != NULL)
		*side = (uint16_t)BELIEF_LEAF_SIDE;
	if (wide != NULL)
		*wide = (uint16_t)BELIEF_LEAVES_WIDE;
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
