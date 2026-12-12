/* Presentation contract for a client ruleset.
 *
 * The simulation contract stays in protocol rulesets/ruleset_contract.h.
 * This header does not redefine struct sim_ruleset. A ruleset
 * includes this header. The UNIX framework does not define a
 * second copy. docs/architecture/ruleset.md.
 *
 * The snapshot carries ruleset_id, not the name. 0 names no
 * ruleset. 6 is ruleset6. Registration is the
 * explicit export. There is no constructor and no linker-only
 * table.
 *
 * The framework fills sim_tick, world_version, and agent_version
 * from the snapshot header. On ruleset 6 it also
 * fills the name table, the affordance sets, and the cargo
 * section that follow the objects. The sets kept are this
 * account's. The pack is that cargo section. A newer snapshot
 * replaces it. A matching delta advances world_version and
 * agent_version on that image. Result lines are session notes.
 * A later snapshot keeps them. A spoken line is one of those
 * notes.
 *
 * Ruleset 6 adds the viewport at the end of this image. origin
 * is the world coordinate of local (0,0). Cells stay in world
 * coordinates. cell_watermark[i] is the watermark of cells[i].
 * An image with no window leaves have_window at 0.
 */

#ifndef GAME_RULESET_CONTRACT_H
#define GAME_RULESET_CONTRACT_H

#include "view/view.h"

#include <stddef.h>
#include <stdint.h>

#define CLIENT_RULESET_VERSION 1u

/* Recent PROTO_VIEW_RESULT rows and spoken lines. The newest is
 * the last. say_account 0 is an action result. A spoken line
 * keeps the display name from the chat frame. A gm_note row prints
 * say_text with no action label and no "name:" prefix.
 */
#define VIEW_RESULT_CAP 8u

struct view_name {
	uint64_t object_id;
	char text[PROTO_VIEW_NAME_MAX + 1];
};

struct view_result {
	uint16_t action_id;
	uint16_t result_code;
	uint32_t detail;
	uint64_t target_id;
	uint16_t birth_type;
	uint64_t say_account;
	char say_text[PROTO_SAY_MAX + 1];
	char say_name[PROTO_USERNAME_MAX + 1];
	int gm_note;
};

/* One action from this account's published affordance set. */
struct view_afford {
	uint16_t action_id;
	uint16_t target_count;
	struct proto_afford_target targets[PROTO_MAP6_AFFORD_TARGETS];
};

/* One carried item from the cargo section. name is
 * NUL-terminated. An empty name means the wire sent name_len 0.
 */
struct view_cargo_item {
	uint64_t object_id;
	uint32_t designation_id;
	int32_t quantity;
	char name[PROTO_VIEW_NAME_MAX + 1];
};

/* One hall or bag pack from the container section. The cursor
 * draws this pack when its cell holds that one container.
 */
#define VIEW_CONTAINER_CAP 32u

struct view_container {
	uint64_t object_id;
	uint32_t count;
	uint32_t cap;
	struct view_cargo_item items[PROTO_MAP6_CARGO_CAP];
};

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
	uint32_t flags;
	uint64_t sim_tick;
	uint64_t world_version;
	uint64_t agent_version;
	struct view_name names[PROTO_VIEW_MAX_OBJECTS];
	uint32_t name_count;
	struct view_result results[VIEW_RESULT_CAP];
	uint32_t result_count;
	struct view_cargo_item cargo[PROTO_MAP6_CARGO_CAP];
	uint32_t cargo_count;
	uint32_t cargo_cap;
	uint64_t cargo_account;
	struct view_container containers[VIEW_CONTAINER_CAP];
	uint32_t container_count;
	struct view_afford affords[PROTO_MAP6_AFFORD_ACTIONS];
	uint32_t afford_count;
	int have_window;
	int32_t origin_x;
	int32_t origin_y;
	uint64_t publisher;
	uint64_t world_gen;
	uint64_t cell_watermark[PROTO_VIEW_MAX_CELLS];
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

#endif
