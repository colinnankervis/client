/* ruleset3. A 10 by 10 grid. A cell shows this body, another body,
 * a one-digit scenery id, or the cell's material id. w a s d map
 * to up, left, down, and right. The only exported symbol is
 * client_ruleset3_export. docs/architecture/ruleset.md.
 */

#include "game/ruleset3.h"

#include <stdio.h>
#include <string.h>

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

static int is_body(const struct proto_map_object *obj)
{
	return obj->object_id >= PROTO_PLAYER_OBJECT_BASE;
}

static uint64_t body_id(uint64_t account)
{
	if (account == 0 || account >= PROTO_PLAYER_OBJECT_BASE)
		return 0;
	return PROTO_PLAYER_OBJECT_BASE + account;
}

static int self_here(const struct view_image *view, uint64_t account,
		     int32_t x, int32_t y)
{
	uint64_t self = body_id(account);
	uint32_t i;

	if (self == 0)
		return 0;
	for (i = 0; i < view->object_count; i++) {
		if (view->objects[i].object_id == self &&
		    view->objects[i].x == x && view->objects[i].y == y)
			return 1;
	}
	return 0;
}

static int other_body(const struct view_image *view, uint64_t account,
		      int32_t x, int32_t y)
{
	uint64_t self = body_id(account);
	uint32_t i;

	for (i = 0; i < view->object_count; i++) {
		if (!is_body(&view->objects[i]))
			continue;
		if (view->objects[i].object_id == self)
			continue;
		if (view->objects[i].x == x && view->objects[i].y == y)
			return 1;
	}
	return 0;
}

static int scenery_digit(const struct view_image *view, int32_t x, int32_t y)
{
	uint32_t i;

	for (i = 0; i < view->object_count; i++) {
		if (is_body(&view->objects[i]))
			continue;
		if (view->objects[i].x == x && view->objects[i].y == y)
			return (int)view->objects[i].object_id;
	}
	return -1;
}

/* Every pair (x, y) for x and y in 0..9, once each. An object must
 * sit on that grid. The client does not apply the move.
 */
static int ruleset3_fits(const struct view_image *view)
{
	unsigned char seen[10 * 10];
	uint32_t i;

	if (view->cell_count != 100)
		return 0;
	memset(seen, 0, sizeof seen);
	for (i = 0; i < view->cell_count; i++) {
		int32_t x = view->cells[i].x;
		int32_t y = view->cells[i].y;
		unsigned slot;

		if (x < 0 || y < 0 || x >= 10 || y >= 10)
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

static int material_at(const struct view_image *view, int32_t x, int32_t y)
{
	uint32_t i;

	for (i = 0; i < view->cell_count; i++) {
		if (view->cells[i].x == x && view->cells[i].y == y)
			return (int)view->cells[i].material_id;
	}
	return -1;
}

/* One glyph. This body wins, then another body, then a one-digit
 * scenery id, then a one-digit material. Up is +y, so y 9 is the
 * first row.
 */
static char ruleset3_glyph(const struct view_image *view, uint64_t account,
			   int32_t x, int32_t y)
{
	int digit;
	int material;

	if (self_here(view, account, x, y))
		return '@';
	if (other_body(view, account, x, y))
		return '*';
	digit = scenery_digit(view, x, y);
	if (digit >= 0 && digit <= 9)
		return (char)('0' + digit);
	if (digit > 9)
		return '?';
	material = material_at(view, x, y);
	if (material >= 0 && material <= 9)
		return (char)('0' + material);
	return '?';
}

static int ruleset3_draw(char *dst, size_t cap, const struct view_image *view,
			 uint64_t account)
{
	struct text_buf b;
	int y;
	int x;

	b.data = dst;
	b.len = 0;
	b.cap = cap;
	for (y = 9; y >= 0; y--) {
		text_put_i32(&b, y);
		text_putc(&b, ' ');
		for (x = 0; x < 10; x++)
			text_putc(&b, ruleset3_glyph(view, account, x, y));
		text_putc(&b, '\n');
	}
	text_puts(&b, "  0123456789\n");
	if (b.len + 1 >= b.cap)
		return -1;
	dst[b.len] = '\0';
	return 0;
}

static int ruleset3_map_key(unsigned char key, uint16_t *action_id)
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
	return 0;
}

static const struct ruleset_client ruleset3_export = {
	CLIENT_RULESET_VERSION,
	"ruleset3",
	3,
	ruleset3_draw,
	ruleset3_map_key,
	ruleset3_fits
};

const struct ruleset_client *client_ruleset3_export(void)
{
	return &ruleset3_export;
}
