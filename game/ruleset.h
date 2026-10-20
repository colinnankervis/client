/* Presentation contract for a client ruleset.
 *
 * The simulation contract stays in protocol rulesets/ruleset1.h.
 * This header does not redefine struct sim_ruleset. A ruleset
 * includes this header. The UNIX framework does not define a
 * second copy. docs/architecture/ruleset.md.
 *
 * The snapshot carries ruleset_id, not the name. 0 names no
 * ruleset. 1 is ruleset1. 3 is ruleset3. 4 is ruleset4.
 * Registration is the
 * explicit export. There is no constructor and no linker-only
 * table.
 */

#ifndef GAME_RULESET_H
#define GAME_RULESET_H

#include "view/view.h"

#include <stddef.h>
#include <stdint.h>

#define CLIENT_RULESET_VERSION 1u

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
	uint32_t version;
	const char *name;
	uint32_t id;
	ruleset_draw_fn draw;
	ruleset_map_fn map_key;
	ruleset_fits_fn fits;
};

const struct ruleset_client *client_ruleset1_export(void);

#endif
