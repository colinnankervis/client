/* Client presentation for a ruleset.
 *
 * The snapshot carries ruleset_id, not the name. 0 names no ruleset.
 * 1 is the name "ruleset1". 3 is the name "ruleset3". This table
 * maps that name to a draw
 * function and a key-to-action mapper. It does not load a map, apply
 * a command, or decide which actions are legal. Those stay on the
 * server. The ACTIONS list is what the client may send.
 */

#ifndef GAME_RULESET_H
#define GAME_RULESET_H

#include "view/view.h"

#include <stddef.h>
#include <stdint.h>

struct view_image {
	struct proto_map_cell cells[PROTO_VIEW_MAX_CELLS];
	struct proto_map_object objects[PROTO_VIEW_MAX_OBJECTS];
	uint16_t actions[PROTO_VIEW_MAX_ACTIONS];
	uint32_t cell_count;
	uint32_t object_count;
	uint32_t action_count;
	uint64_t generation;
	int have_generation;
	uint32_t ruleset_id;
};

/* 0 wrote a NUL-terminated image. -1 the buffer was too small. */
typedef int (*ruleset_draw_fn)(char *dst, size_t cap,
			       const struct view_image *view,
			       uint64_t account);

/* 1 the key is a command and *action_id is set. 0 the key is not a
 * command for this ruleset. Quit is the client's, not a ruleset key.
 */
typedef int (*ruleset_map_fn)(unsigned char key, uint16_t *action_id);

/* 1 the snapshot can be drawn by this ruleset. */
typedef int (*ruleset_fits_fn)(const struct view_image *view);

struct ruleset_client {
	const char *name;
	uint32_t id;
	ruleset_draw_fn draw;
	ruleset_map_fn map_key;
	ruleset_fits_fn fits;
};

/* NULL when the id names no entry. */
const struct ruleset_client *ruleset_for_id(uint32_t id);

#endif
