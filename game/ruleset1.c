/* ruleset1. One row in wire order. r and l map to RIGHT and LEFT.
 * The only exported symbol is client_ruleset1_export.
 * docs/architecture/ruleset.md.
 */

#include "game/ruleset.h"

#include <stdio.h>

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

/* A drawn cell is one digit wide. A body may share a cell. A wider
 * scenery id or coordinate is refused.
 */
static int ruleset1_fits(const struct view_image *view)
{
	uint32_t i;
	uint32_t j;

	for (i = 0; i < view->cell_count; i++) {
		if (view->cells[i].x < 0 || view->cells[i].x > 9 ||
		    view->cells[i].y < 0 || view->cells[i].y > 9 ||
		    view->cells[i].material_id > 9)
			return 0;
	}
	for (i = 0; i < view->object_count; i++) {
		if (view->objects[i].x < 0 || view->objects[i].x > 9 ||
		    view->objects[i].y < 0 || view->objects[i].y > 9)
			return 0;
		if (is_body(&view->objects[i]))
			continue;
		if (view->objects[i].object_id > 9)
			return 0;
		for (j = 0; j < i; j++) {
			if (is_body(&view->objects[j]))
				continue;
			if (view->objects[i].x == view->objects[j].x &&
			    view->objects[i].y == view->objects[j].y)
				return 0;
		}
	}
	return 1;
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

static void format_rule(struct text_buf *b, uint32_t ncells)
{
	uint32_t i;

	text_putc(b, '+');
	for (i = 0; i < ncells; i++)
		text_puts(b, "---+");
	text_putc(b, '\n');
}

/* The middle object line is scenery. '@' on the bottom line is this
 * account's body. '*' on the top line is some other body. Several
 * bodies may share a cell; the mark is presence, not a count.
 */
static int ruleset1_draw(char *dst, size_t cap, const struct view_image *view,
			 uint64_t account)
{
	struct text_buf b;
	uint32_t i;
	int row;

	b.data = dst;
	b.len = 0;
	b.cap = cap;
	for (i = 0; i < view->cell_count; i++) {
		if (i != 0)
			text_putc(&b, ' ');
		text_put_i32(&b, view->cells[i].x);
		text_putc(&b, ',');
		text_put_i32(&b, view->cells[i].y);
	}
	text_putc(&b, '\n');
	format_rule(&b, view->cell_count);
	text_putc(&b, '|');
	for (i = 0; i < view->cell_count; i++) {
		text_putc(&b, ' ');
		text_put_dec(&b, 0, view->cells[i].material_id);
		text_puts(&b, " |");
	}
	text_putc(&b, '\n');
	format_rule(&b, view->cell_count);
	for (row = 0; row < 3; row++) {
		text_putc(&b, '|');
		for (i = 0; i < view->cell_count; i++) {
			int32_t x = view->cells[i].x;
			int32_t y = view->cells[i].y;
			int digit = -1;
			int mark = 0;

			if (row == 0)
				mark = other_body(view, account, x, y);
			else if (row == 1)
				digit = scenery_digit(view, x, y);
			else
				mark = self_here(view, account, x, y);
			if (row == 1 && digit >= 0) {
				text_putc(&b, ' ');
				text_put_i32(&b, digit);
				text_puts(&b, " |");
			} else if (row != 1 && mark) {
				text_puts(&b, row == 0 ? " * |" : " @ |");
			} else {
				text_puts(&b, "   |");
			}
		}
		text_putc(&b, '\n');
	}
	format_rule(&b, view->cell_count);
	if (b.len + 1 >= b.cap)
		return -1;
	dst[b.len] = '\0';
	return 0;
}

static int ruleset1_map_key(unsigned char key, uint16_t *action_id)
{
	if (key == 'l' || key == 'L') {
		*action_id = (uint16_t)PROTO_ACTION_LEFT;
		return 1;
	}
	if (key == 'r' || key == 'R') {
		*action_id = (uint16_t)PROTO_ACTION_RIGHT;
		return 1;
	}
	return 0;
}

static const struct ruleset_client ruleset1_export = {
	CLIENT_RULESET_VERSION,
	"ruleset1",
	1,
	ruleset1_draw,
	ruleset1_map_key,
	ruleset1_fits
};

const struct ruleset_client *client_ruleset1_export(void)
{
	return &ruleset1_export;
}
