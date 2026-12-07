#include "belief.h"

#include <stdio.h>
#include <string.h>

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

int main(void)
{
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

	map = belief_cache_new();
	expect(map != NULL, "allocate");
	expect(belief_cache_ready(map), "ready at create");
	expect(belief_cache_width(map) == BELIEF_WORLD_SIDE &&
		       belief_cache_height(map) == BELIEF_WORLD_SIDE,
	       "800 square");
	expect(belief_cache_world_gen(map) == 0, "gen unknown is 0");
	belief_cache_axes(map, &side, &wide);
	expect(side == 200 && wide == 4, "cache axes");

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

	belief_cache_free(map);
	if (failed)
		return 1;
	return 0;
}
