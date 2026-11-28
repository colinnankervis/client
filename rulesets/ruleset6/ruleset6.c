/* ruleset6. A 9 by 9 viewport. The actor is at local (4,4).
 * A cell shows terrain unless an entity stands on it. Water
 * draws ~, desert (terrain 2) draws ., plains draws ,, forest
 * draws ;, and mountain draws ^. Terrain 0 draws a space.
 * An entity glyph comes from its designation. Kind 30 uses the
 * login account: 1 through 9 draw that digit, and any other
 * kind-30 body draws P. Command characters come from the client
 * config. The only exported symbol is client_ruleset6_export.
 */

#include "rulesets/ruleset6/ruleset6.h"
#include "rulesets/ruleset6.h"
#include "client_config.h"

#include <string.h>

#define GRID 9

struct text_buf {
	char *data;
	size_t len;
	size_t cap;
};

static void text_putc(struct text_buf *b, char c)
{
	if (b->len + 1 < b->cap)
		b->data[b->len++] = c;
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
	if (kind == 30u) {
		uint64_t account;

		if (object_id >= PROTO_PLAYER_OBJECT_BASE) {
			account = object_id - PROTO_PLAYER_OBJECT_BASE;
			if (account >= 1u && account <= 9u)
				return (char)('0' + (int)account);
		}
		return 'P';
	}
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

/* Every local pair once. World coordinate is origin plus local.
 * Terrain is 0 or 1..5. An object must sit inside the window.
 */
static int ruleset6_fits(const struct view_image *view)
{
	unsigned char seen[GRID * GRID];
	uint32_t i;

	if (!view->have_window || view->cell_count != (uint32_t)(GRID * GRID))
		return 0;
	memset(seen, 0, sizeof seen);
	for (i = 0; i < view->cell_count; i++) {
		int32_t x = view->cells[i].x - view->origin_x;
		int32_t y = view->cells[i].y - view->origin_y;
		uint32_t terrain = view->cells[i].material_id;
		unsigned slot;

		if (x < 0 || y < 0 || x >= GRID || y >= GRID)
			return 0;
		if (terrain != 0 &&
		    (terrain < PROTO_TERRAIN_WATER || terrain > PROTO_TERRAIN_MOUNTAIN))
			return 0;
		slot = (unsigned)y * (unsigned)GRID + (unsigned)x;
		if (seen[slot])
			return 0;
		seen[slot] = 1;
	}
	for (i = 0; i < view->object_count; i++) {
		int32_t x = view->objects[i].x - view->origin_x;
		int32_t y = view->objects[i].y - view->origin_y;

		if (x < 0 || y < 0 || x >= GRID || y >= GRID)
			return 0;
	}
	return 1;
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

static char terrain_at(const struct view_image *view, int32_t x, int32_t y)
{
	uint32_t i;

	for (i = 0; i < view->cell_count; i++) {
		if (view->cells[i].x == x && view->cells[i].y == y)
			return terrain_glyph(view->cells[i].material_id);
	}
	return ' ';
}

/* Kind 30 covers the cell. Otherwise the lowest living letter
 * wins, then the lowest corpse letter, then a bag, a hall, and
 * meat. A named glyph beats ?. x and y are world coordinates.
 */
static char ruleset6_glyph(const struct view_image *view, int32_t x, int32_t y)
{
	int have = 0;
	int best_class = 7;
	uint32_t best_kind = 0;
	char best = 0;
	uint32_t i;

	for (i = 0; i < view->object_count; i++) {
		const struct proto_map_object *obj = &view->objects[i];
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
		return terrain_at(view, x, y);
	return best;
}

/* Up is +y, so local y 8 is the first row. World is origin plus local. */
static int ruleset6_draw(char *dst, size_t cap, const struct view_image *view,
			 uint64_t account)
{
	struct text_buf b;
	int y;
	int x;

	(void)account;
	b.data = dst;
	b.len = 0;
	b.cap = cap;
	for (y = GRID - 1; y >= 0; y--) {
		for (x = 0; x < GRID; x++)
			text_putc(&b, ruleset6_glyph(view, view->origin_x + x,
						     view->origin_y + y));
		text_putc(&b, '\n');
	}
	if (b.len + 1 >= b.cap)
		return -1;
	dst[b.len] = '\0';
	return 0;
}

static int ruleset6_map_key(unsigned char key, uint16_t *action_id)
{
	uint16_t id;

	for (id = 1; id < CLIENT_BIND_COUNT; id++) {
		if (client_binds.by_action[id].byte == 0)
			continue;
		if (client_binds.by_action[id].byte != key)
			continue;
		*action_id = id;
		return 1;
	}
	return 0;
}

static const struct ruleset_client ruleset6_export = {
	CLIENT_RULESET_VERSION,
	"ruleset6",
	6,
	ruleset6_draw,
	ruleset6_map_key,
	ruleset6_fits
};

const struct ruleset_client *client_ruleset6_export(void)
{
	return &ruleset6_export;
}
