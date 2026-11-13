#include "belief.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failed;

static void expect(int cond, const char *what)
{
	if (cond)
		return;
	fprintf(stderr, "fail: %s\n", what);
	failed = 1;
}

static void put_cell(struct proto_map6_cell *cell, int32_t x, int32_t y, uint32_t terrain)
{
	memset(cell, 0, sizeof *cell);
	cell->x = x;
	cell->y = y;
	cell->terrain_id = terrain;
	cell->watermark = terrain == 0 ? 0 : 3;
}

static int load_world(struct belief_cache *map)
{
	uint8_t *buf;
	size_t cap = 64u * 1024u;
	size_t n = 0;
	struct proto_view_snapshot snap;
	struct proto_view6_window win;
	struct proto_view_names names;
	struct proto_map_object player;
	struct proto_view_name one;
	uint32_t y;
	uint32_t x;
	int rc;
	uint8_t pad[4];

	buf = calloc(1, cap);
	if (buf == NULL)
		return -1;
	memset(&snap, 0, sizeof snap);
	memset(&win, 0, sizeof win);
	memset(&names, 0, sizeof names);
	memset(&player, 0, sizeof player);
	memset(&one, 0, sizeof one);
	memset(pad, 0, sizeof pad);
	snap.cell_count = 16u * 12u;
	snap.object_count = 1;
	snap.ruleset_id = 6;
	win.world_gen = 4;
	player.object_id = PROTO_PLAYER_OBJECT_BASE + 1u;
	player.x = 12;
	player.y = 4;
	names.count = 1;
	one.object_id = player.object_id;
	one.len = 3;
	memcpy(buf + n, &snap, sizeof snap);
	n += sizeof snap;
	memcpy(buf + n, &win, sizeof win);
	n += sizeof win;
	for (y = 0; y < 12; y++) {
		for (x = 0; x < 16; x++) {
			struct proto_map6_cell cell;
			uint32_t terrain = PROTO_TERRAIN_COAST;

			if (x == 0 && y == 0)
				terrain = PROTO_TERRAIN_PLAINS;
			else if (x == 1 && y == 0)
				terrain = 0;
			else if (x == 7 && y == 1)
				terrain = PROTO_TERRAIN_MOUNTAIN;
			else if (x == 8 && y == 1)
				terrain = PROTO_TERRAIN_WATER;
			else if (x == 10 && y == 1)
				terrain = PROTO_TERRAIN_FOREST;
			put_cell(&cell, (int32_t)x, (int32_t)y, terrain);
			memcpy(buf + n, &cell, sizeof cell);
			n += sizeof cell;
		}
	}
	memcpy(buf + n, &player, sizeof player);
	n += sizeof player;
	memcpy(buf + n, &names, sizeof names);
	n += sizeof names;
	memcpy(buf + n, &one, sizeof one);
	n += sizeof one;
	memcpy(buf + n, "Ada", 3);
	n += 3;
	memcpy(buf + n, pad, 1);
	n += 1;
	rc = belief_cache_image(map, buf, (uint32_t)n);
	free(buf);
	return rc;
}

int main(void)
{
	struct belief_cache *map;
	char chars[8 * 8];
	uint8_t dim[8 * 8];
	int32_t vx = 0;
	int32_t vy = 0;
	uint32_t vw = 6;
	uint32_t vh = 4;

	map = belief_cache_new();
	expect(map != NULL, "allocate");
	expect(load_world(map) == 1, "one complete image");
	expect(belief_cache_ready(map), "ready");
	expect(belief_cache_width(map) == 16, "width");
	expect(belief_cache_height(map) == 12, "height");
	expect(belief_cache_world_gen(map) == 4, "world_gen");
	expect(belief_cache_paint(map, 0, 0, 4, 3, 1, 10, 0, 0, 0, 0, 0, chars, dim) == 0,
	       "corner paint");
	expect(chars[2 * 4 + 0] == ',', "plains glyph");
	expect(dim[2 * 4 + 0] == 1, "plains dim");
	expect(chars[2 * 4 + 1] == ' ', "unseen blank");
	belief_cache_home(map, vw, vh, 1, 12, 4, &vx, &vy);
	expect(vx == 7 && vy == 1, "player on screen");
	expect(belief_cache_paint(map, vx, vy, vw, vh, 1, 10, 0, 1, 12, 4, 'a', chars, dim) == 0,
	       "home paint");
	expect(chars[0 * vw + 5] == 'a', "player glyph");
	expect(dim[0 * vw + 5] == 0, "player full");
	expect(chars[3 * vw + 0] == '^', "mountain");
	expect(dim[3 * vw + 0] == 1, "mountain dim");
	expect(chars[3 * vw + 3] == ';', "forest");
	expect(dim[3 * vw + 3] == 0, "forest full");
	expect(belief_cache_nudge(map, vw, vh, 1, 0, &vx, &vy) == 1, "scroll");
	expect(vx == 8 && vy == 1, "scrolled origin");
	expect(belief_cache_paint(map, vx, vy, vw, vh, 1, 10, 0, 1, 12, 4, 'a', chars, dim) == 0,
	       "scrolled paint");
	expect(chars[3 * vw + 0] == '~', "window moved");
	expect(chars[0 * vw + 4] == 'a', "player followed the cell");
	belief_cache_free(map);
	if (failed)
		return 1;
	return 0;
}
