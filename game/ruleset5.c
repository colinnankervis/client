/* ruleset5. A 10 by 10 grid. A cell shows terrain unless an
 * entity stands on it. The five terrain types stay distinct.
 * Water draws ~ and mountain draws ^. Coast, plains, and forest
 * draw a space for now. A player's letter is fixed
 * by account id: account 1 is a and account 26 is z. Any other
 * account is @. An agent body, agent_mark 1 with actor_id at
 * or above PROTO_AGENT_ACTOR_BASE, is A through Z from the raw
 * id, and @ when that raw id is 0 or above 26. Designation 10
 * is &, designation 20 is #, and designation 11 is {. Anything
 * else is ?. Command characters come from the client config.
 * The only exported symbol is client_ruleset5_export.
 * docs/architecture/ruleset.md.
 */

#include "game/ruleset5.h"
#include "game/client_config.h"

#include <string.h>

/* Kind values the ruleset5 simulation publishes. The glyph
 * follows the designation.
 */
#define RULESET5_KIND_DEER 10u
#define RULESET5_KIND_HALL 20u
#define RULESET5_KIND_MEAT 11u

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

/* Account 1 is a and account 26 is z. The object id is the player
 * base plus that account. The letter stays with the account.
 */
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

/* Earlier letters cover later ones. @ sits past Z or z, so a letter wins. */
static int glyph_rank(char glyph, char first)
{
	if (glyph >= first && glyph <= (char)(first + 25))
		return (int)(glyph - first);
	return 26;
}

/* Raw agent id 1 is A and raw id 26 is Z. The actor id is the
 * protocol base plus that raw id.
 */
static int is_agent_body(const struct proto_map_object *obj)
{
	return obj->agent_mark == 1 && obj->actor_id >= PROTO_AGENT_ACTOR_BASE;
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

/* Every pair (x, y) for x and y in 0..9, once each. Terrain is
 * 1..5. An object must sit on that grid.
 */
static int ruleset5_fits(const struct view_image *view)
{
	unsigned char seen[10 * 10];
	uint32_t i;

	if (view->cell_count != 100)
		return 0;
	memset(seen, 0, sizeof seen);
	for (i = 0; i < view->cell_count; i++) {
		int32_t x = view->cells[i].x;
		int32_t y = view->cells[i].y;
		uint32_t terrain = view->cells[i].material_id;
		unsigned slot;

		if (x < 0 || y < 0 || x >= 10 || y >= 10)
			return 0;
		if (terrain < PROTO_TERRAIN_WATER || terrain > PROTO_TERRAIN_MOUNTAIN)
			return 0;
		slot = (unsigned)y * 10u + (unsigned)x;
		if (seen[slot])
			return 0;
		seen[slot] = 1;
	}
	for (i = 0; i < view->object_count; i++) {
		int32_t x = view->objects[i].x;
		int32_t y = view->objects[i].y;

		if (x < 0 || y < 0 || x >= 10 || y >= 10)
			return 0;
	}
	return 1;
}

static char terrain_glyph(uint32_t terrain)
{
	if (terrain == PROTO_TERRAIN_WATER)
		return '~';
	if (terrain == PROTO_TERRAIN_COAST)
		return ' ';
	if (terrain == PROTO_TERRAIN_PLAINS)
		return ' ';
	if (terrain == PROTO_TERRAIN_FOREST)
		return ' ';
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
	return '?';
}

/* A player letter covers the cell. An agent letter is next. Then
 * a deer, a hall, meat, and any other object. The earliest letter
 * of each alphabet wins. Up is +y, so y 9 is the first row.
 * An agent entity id is the player base plus the actor id, so the
 * agent test comes before the player-base test.
 */
static char ruleset5_glyph(const struct view_image *view, int32_t x, int32_t y)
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
		if (obj->designation_id == RULESET5_KIND_DEER)
			deer = 1;
		else if (obj->designation_id == RULESET5_KIND_HALL)
			hall = 1;
		else if (obj->designation_id == RULESET5_KIND_MEAT)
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

static int ruleset5_draw(char *dst, size_t cap, const struct view_image *view,
			 uint64_t account)
{
	struct text_buf b;
	int y;
	int x;

	(void)account;
	b.data = dst;
	b.len = 0;
	b.cap = cap;
	for (y = 9; y >= 0; y--) {
		for (x = 0; x < 10; x++)
			text_putc(&b, ruleset5_glyph(view, x, y));
		text_putc(&b, '\n');
	}
	if (b.len + 1 >= b.cap)
		return -1;
	dst[b.len] = '\0';
	return 0;
}

/* A configured byte is the only match. A named word is resolved in
 * the input loop. A capital letter is a different key.
 */
static int ruleset5_map_key(unsigned char key, uint16_t *action_id)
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

static const struct ruleset_client ruleset5_export = {
	CLIENT_RULESET_VERSION,
	"ruleset5",
	5,
	ruleset5_draw,
	ruleset5_map_key,
	ruleset5_fits
};

const struct ruleset_client *client_ruleset5_export(void)
{
	return &ruleset5_export;
}
