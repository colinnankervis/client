/* In-memory belief map. This process never opens a path.
 * docs/architecture/ruleset6.md
 */
#ifndef CLIENT_BELIEF_H
#define CLIENT_BELIEF_H

#include "view/view.h"

#include <stdint.h>

struct belief_cache;

struct belief_cache *belief_cache_new(void);
void belief_cache_free(struct belief_cache *map);

int belief_cache_ready(const struct belief_cache *map);
uint32_t belief_cache_width(const struct belief_cache *map);
uint32_t belief_cache_height(const struct belief_cache *map);
uint64_t belief_cache_world_gen(const struct belief_cache *map);
uint64_t belief_cache_watermark(const struct belief_cache *map);
uint32_t belief_cache_chunks(const struct belief_cache *map);

/* One MAP_IMAGE payload, without the frame header. 1 the image is
 * complete. 0 this chunk is stored and PROTO_VIEW_MORE is set.
 * -1 the bytes are not a chunk of this image.
 */
int belief_cache_image(struct belief_cache *map, const void *payload, uint32_t nbytes);

/* One MAP_DELTA payload. 0 applied. -1 there is no base, the
 * world_gen does not match, or the bytes are short.
 */
int belief_cache_delta(struct belief_cache *map, const void *payload, uint32_t nbytes);

/* Copy one ruleset-6 viewport by world coordinate. Names may be
 * NULL. 0 the window was stored. -1 world_gen does not match or
 * the image is not ready.
 */
int belief_cache_merge(struct belief_cache *map, int32_t origin_x, int32_t origin_y,
		       uint64_t world_gen, const struct proto_map6_cell *cells,
		       uint32_t ncells, const struct proto_map_object *objs, uint32_t nobjs,
		       const char *const *names);

/* The rectangle is the smaller of the map and the terminal. */
void belief_cache_span(const struct belief_cache *map, uint32_t term_cols, uint32_t term_rows,
		       uint32_t *view_w, uint32_t *view_h);

/* view_x and view_y are the world cell at the left column and the
 * bottom row. The player is brought on screen when have_player is set.
 */
void belief_cache_home(const struct belief_cache *map, uint32_t view_w, uint32_t view_h,
		       int have_player, int32_t player_x, int32_t player_y, int32_t *view_x,
		       int32_t *view_y);

/* Place the player on one screen cell. Row 0 is the top. The origin
 * may lie outside the map. player_col and player_row are clamped
 * into the view.
 */
void belief_cache_place(int32_t player_x, int32_t player_y, uint32_t view_w, uint32_t view_h,
			uint32_t player_col, uint32_t player_row, int32_t *view_x,
			int32_t *view_y);
void belief_cache_clamp(const struct belief_cache *map, uint32_t view_w, uint32_t view_h,
			int32_t *view_x, int32_t *view_y);
int belief_cache_nudge(const struct belief_cache *map, uint32_t view_w, uint32_t view_h,
		       int dx, int dy, int32_t *view_x, int32_t *view_y);

/* Row 0 is the top of the screen, which is the highest world y.
 * dim is 0 inside the live 9x9 and 1 for every other drawn cell.
 * Terrain 0 with no object is a space. chars and dim are view_h
 * by view_w. A player glyph replaces that world cell.
 */
int belief_cache_paint(const struct belief_cache *map, int32_t view_x, int32_t view_y,
		       uint32_t view_w, uint32_t view_h, int have_live, int32_t live_x,
		       int32_t live_y, int have_player, int32_t player_x, int32_t player_y,
		       char player_glyph, char *chars, uint8_t *dim);

char belief_player_glyph(uint64_t object_id);

#endif
