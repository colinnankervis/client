/* ruleset5. A 10 by 10 grid. A cell shows terrain unless an
 * entity stands on it. Players sort by object id and take the
 * letters a through z; a later player is @. A deer is D and a
 * hall is H. w a s d move. h harvests and g deposits. The only
 * exported symbol is client_ruleset5_export.
 * docs/architecture/ruleset.md.
 */

#include "game/ruleset5.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Kind values the ruleset5 simulation publishes. A name of
 * "deer" or "hall" selects the same glyph.
 */
#define RULESET5_KIND_DEER 10u
#define RULESET5_KIND_HALL 20u

struct text_buf {
	char *data;
	size_t len;
	size_t cap;
};

struct player_rank {
	uint64_t id;
	char glyph;
};

static void text_putc(struct text_buf *b, char c)
{
	if (b->len + 1 < b->cap)
		b->data[b->len++] = c;
}

static void text_puts(struct text_buf *b, const char *s)
{
	while (*s != '\0')
		text_putc(b, *s++);
}

static void text_put_dec(struct text_buf *b, int sign, unsigned mag)
{
	char tmp[16];
	int k;

	if (sign)
		k = snprintf(tmp, sizeof tmp, "-%u", mag);
	else
		k = snprintf(tmp, sizeof tmp, "%u", mag);
	if (k > 0)
		text_puts(b, tmp);
}

static void text_put_i32(struct text_buf *b, int32_t n)
{
	if (n < 0)
		text_put_dec(b, 1, (unsigned)(-(int64_t)n));
	else
		text_put_dec(b, 0, (unsigned)n);
}

static int cmp_u64(const void *a, const void *b)
{
	uint64_t x = *(const uint64_t *)a;
	uint64_t y = *(const uint64_t *)b;

	if (x < y)
		return -1;
	if (x > y)
		return 1;
	return 0;
}

static const char *name_of(const struct view_image *view, uint64_t object_id)
{
	uint32_t i;

	for (i = 0; i < view->name_count; i++) {
		if (view->names[i].object_id == object_id)
			return view->names[i].text;
	}
	return NULL;
}

static int is_player(const struct proto_map_object *obj)
{
	return obj->object_id >= PROTO_PLAYER_OBJECT_BASE;
}

/* Letters follow sorted object id. The same set of players keeps
 * the same letters. Past the twenty-sixth player the glyph is @.
 */
static uint32_t rank_players(const struct view_image *view,
			     struct player_rank *out, uint32_t cap)
{
	uint64_t ids[PROTO_VIEW_MAX_OBJECTS];
	uint32_t n = 0;
	uint32_t i;
	uint32_t j;

	for (i = 0; i < view->object_count; i++) {
		uint64_t id = view->objects[i].object_id;

		if (id < PROTO_PLAYER_OBJECT_BASE)
			continue;
		for (j = 0; j < n; j++) {
			if (ids[j] == id)
				break;
		}
		if (j < n || n >= PROTO_VIEW_MAX_OBJECTS)
			continue;
		ids[n++] = id;
	}
	if (n > 1)
		qsort(ids, n, sizeof ids[0], cmp_u64);
	if (n > cap)
		n = cap;
	for (i = 0; i < n; i++) {
		out[i].id = ids[i];
		out[i].glyph = (i < 26u) ? (char)('a' + i) : '@';
	}
	return n;
}

static char player_glyph(const struct player_rank *ranks, uint32_t nrank,
			 uint64_t object_id)
{
	uint32_t i;

	for (i = 0; i < nrank; i++) {
		if (ranks[i].id == object_id)
			return ranks[i].glyph;
	}
	return '@';
}

/* Earlier letters cover later ones. @ is past z, so it loses to a letter. */
static int glyph_rank(char glyph)
{
	if (glyph >= 'a' && glyph <= 'z')
		return (int)(glyph - 'a');
	return 26;
}

static int named_deer(const struct view_image *view,
		      const struct proto_map_object *obj)
{
	const char *name = name_of(view, obj->object_id);

	if (name != NULL && strcmp(name, "deer") == 0)
		return 1;
	if (name != NULL && strcmp(name, "hall") == 0)
		return 0;
	return obj->designation_id == RULESET5_KIND_DEER;
}

static int named_hall(const struct view_image *view,
		      const struct proto_map_object *obj)
{
	const char *name = name_of(view, obj->object_id);

	if (name != NULL && strcmp(name, "hall") == 0)
		return 1;
	if (name != NULL && strcmp(name, "deer") == 0)
		return 0;
	return obj->designation_id == RULESET5_KIND_HALL;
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
		return '.';
	if (terrain == PROTO_TERRAIN_PLAINS)
		return ' ';
	if (terrain == PROTO_TERRAIN_FOREST)
		return ':';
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

/* A player covers a deer, a hall, and anything else. The earliest
 * letter on the cell wins. Up is +y, so y 9 is the first row.
 */
static char ruleset5_glyph(const struct view_image *view,
			   const struct player_rank *ranks, uint32_t nrank,
			   int32_t x, int32_t y)
{
	char best = 0;
	int deer = 0;
	int hall = 0;
	int other = 0;
	uint32_t i;

	for (i = 0; i < view->object_count; i++) {
		const struct proto_map_object *obj = &view->objects[i];
		char glyph;

		if (obj->x != x || obj->y != y)
			continue;
		if (is_player(obj)) {
			glyph = player_glyph(ranks, nrank, obj->object_id);
			if (best == 0 || glyph_rank(glyph) < glyph_rank(best))
				best = glyph;
			continue;
		}
		if (named_deer(view, obj))
			deer = 1;
		else if (named_hall(view, obj))
			hall = 1;
		else
			other = 1;
	}
	if (best != 0)
		return best;
	if (deer)
		return 'D';
	if (hall)
		return 'H';
	if (other)
		return '?';
	return terrain_at(view, x, y);
}

static int ruleset5_draw(char *dst, size_t cap, const struct view_image *view,
			 uint64_t account)
{
	struct player_rank ranks[PROTO_VIEW_MAX_OBJECTS];
	struct text_buf b;
	uint32_t nrank;
	int y;
	int x;

	(void)account;
	nrank = rank_players(view, ranks, PROTO_VIEW_MAX_OBJECTS);
	b.data = dst;
	b.len = 0;
	b.cap = cap;
	for (y = 9; y >= 0; y--) {
		text_put_i32(&b, y);
		text_putc(&b, ' ');
		for (x = 0; x < 10; x++)
			text_putc(&b, ruleset5_glyph(view, ranks, nrank, x, y));
		text_putc(&b, '\n');
	}
	text_puts(&b, "  0123456789\n");
	if (b.len + 1 >= b.cap)
		return -1;
	dst[b.len] = '\0';
	return 0;
}

static int ruleset5_map_key(unsigned char key, uint16_t *action_id)
{
	if (key == 'w' || key == 'W') {
		*action_id = (uint16_t)PROTO_ACTION_W;
		return 1;
	}
	if (key == 'a' || key == 'A') {
		*action_id = (uint16_t)PROTO_ACTION_A;
		return 1;
	}
	if (key == 's' || key == 'S') {
		*action_id = (uint16_t)PROTO_ACTION_S;
		return 1;
	}
	if (key == 'd' || key == 'D') {
		*action_id = (uint16_t)PROTO_ACTION_D;
		return 1;
	}
	if (key == 'h' || key == 'H') {
		*action_id = (uint16_t)PROTO_ACTION_HARVEST;
		return 1;
	}
	if (key == 'g' || key == 'G') {
		*action_id = (uint16_t)PROTO_ACTION_DEPOSIT;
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
