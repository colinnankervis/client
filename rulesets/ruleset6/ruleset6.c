/* ruleset6. A 9 by 9 viewport. The actor is at local (4,4).
 * A cell shows terrain unless an entity stands on it. Water
 * draws ~, coast draws ., plains draws ,, forest draws ;,
 * and mountain draws ^. Terrain 0 draws a space. A player's
 * letter is fixed by account id: account 1 is a and account
 * 26 is z. Any other account is @. An agent body, agent_mark 1
 * with actor_id at
 * or above PROTO_AGENT_ACTOR_BASE, is A through Z from the raw
 * id, and @ when that raw id is 0 or above 26. Designation 10
 * is &, designation 20 is #, and designation 11 is {. Anything
 * else is ?. Command characters come from the client config.
 * The only exported symbol is client_ruleset6_export.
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

static int is_player(const struct proto_map_object *obj)
{
	return obj->object_id >= PROTO_PLAYER_OBJECT_BASE;
}

static char player_glyph(uint64_t object_id)
{
	uint64_t account;

	if (object_id < PROTO_PLAYER_OBJECT_BASE)
		return '@';
	account = object_id - PROTO_PLAYER_OBJECT_BASE;
	if (account < 1u || account > 26u)
		return '@';
	return (char)('a' + (int)(account - 1u));
}

static int glyph_rank(char glyph, char first)
{
	if (glyph >= first && glyph <= (char)(first + 25))
		return (int)(glyph - first);
	return 26;
}

static int is_agent_body(const struct proto_map_object *obj)
{
	return obj->agent_mark == 1 &&
	       obj->actor_id >= PROTO_AGENT_ACTOR_BASE &&
	       obj->actor_id < PROTO_PLAYER_OBJECT_BASE;
}

static char agent_glyph(uint64_t actor_id)
{
	uint64_t raw;

	if (actor_id < PROTO_AGENT_ACTOR_BASE)
		return '@';
	raw = actor_id - PROTO_AGENT_ACTOR_BASE;
	if (raw < 1u || raw > 26u)
		return '@';
	return (char)('A' + (int)(raw - 1u));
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

/* A player letter covers the cell. An agent letter is next. Then
 * a deer, a hall, meat, and any other object. The earliest letter
 * of each alphabet wins. x and y are world coordinates.
 */
static char ruleset6_glyph(const struct view_image *view, int32_t x, int32_t y)
{
	char best_player = 0;
	char best_agent = 0;
	int deer = 0;
	int hall = 0;
	int meat = 0;
	int other = 0;
	uint32_t i;

	for (i = 0; i < view->object_count; i++) {
		const struct proto_map_object *obj = &view->objects[i];
		char glyph;

		if (obj->x != x || obj->y != y)
			continue;
		if (is_agent_body(obj)) {
			glyph = agent_glyph(obj->actor_id);
			if (best_agent == 0 ||
			    glyph_rank(glyph, 'A') < glyph_rank(best_agent, 'A'))
				best_agent = glyph;
			continue;
		}
		if (is_player(obj)) {
			glyph = player_glyph(obj->object_id);
			if (best_player == 0 ||
			    glyph_rank(glyph, 'a') < glyph_rank(best_player, 'a'))
				best_player = glyph;
			continue;
		}
		if (obj->designation_id == RULESET6_KIND_DEER)
			deer = 1;
		else if (obj->designation_id == RULESET6_KIND_HALL)
			hall = 1;
		else if (obj->designation_id == RULESET6_KIND_MEAT)
			meat = 1;
		else
			other = 1;
	}
	if (best_player != 0)
		return best_player;
	if (best_agent != 0)
		return best_agent;
	if (deer)
		return '&';
	if (hall)
		return '#';
	if (meat)
		return '{';
	if (other)
		return '?';
	return terrain_at(view, x, y);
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
