/* In-memory belief map. One slot per scaffold leaf.
 * Files are <root>/<game>/map_cache/<store>/leaf/<n>.str.
 * docs/architecture/ruleset6.md
 */
#ifndef CLIENT_BELIEF_H
#define CLIENT_BELIEF_H

#include "view/view.h"

#include <stddef.h>
#include <stdint.h>

#define BELIEF_LEAF_SIDE 200u
#define BELIEF_LEAVES_WIDE 4u
#define BELIEF_WORLD_SIDE (BELIEF_LEAF_SIDE * BELIEF_LEAVES_WIDE)

struct belief_cache;

struct belief_cache *belief_cache_new(void);
void belief_cache_free(struct belief_cache *map);

/* Store the cache root and the game name. A NULL or empty root is ".".
 * 0 stored. -1 game is empty, ".", "..", contains '/', or does not fit.
 */
int belief_cache_prepare(struct belief_cache *map, const char *root, const char *game);

/* Apply one grid and load the leaf directory.
 * map NULL checks the fields only and opens nothing.
 * 0 the grid is stored, or the fields are usable when map is NULL.
 * -1 the fields are bad, the cache was not prepared, or this cache
 *    already has a grid. An existing grid is left in place.
 * -2 a leaf file is unusable. bad_path receives that path.
 * -3 the slot table could not be allocated.
 * A missing leaf directory is an empty grid. ready does not require a leaf.
 */
int belief_cache_open_grid(struct belief_cache *map, uint16_t leaves_wide, uint16_t side,
			   uint16_t leaf_count, uint16_t reserved, uint64_t world_gen,
			   const uint8_t *name, uint8_t name_len, char *bad_path, size_t bad_cap);

/* Write dirty leaves, then unlink same-generation drops.
 * Prints client: map cache <path> was not written and leaves the
 * previous file. 0 written, or there was nothing to write.
 * -1 a write or unlink failed. No grid writes nothing.
 */
int belief_cache_save(struct belief_cache *map);

int belief_cache_ready(const struct belief_cache *map);
uint32_t belief_cache_width(const struct belief_cache *map);
uint32_t belief_cache_height(const struct belief_cache *map);
uint64_t belief_cache_world_gen(const struct belief_cache *map);
uint64_t belief_cache_watermark(const struct belief_cache *map);

/* Copy one ruleset-6 viewport by world coordinate. Coordinates wrap
 * into the grid. Before a grid this returns 0 and writes nothing.
 * The grid's generation is already known. Once that generation is
 * non-zero, world_gen 0 returns without clearing or writing. A
 * different non-zero generation frees every leaf, keeps the shape,
 * and stamps this window. A leaf is allocated only when the piece
 * has non-zero terrain or an object. Terrain 0 is not stored and
 * does not drop objects. An object stays until a stamp views its
 * cell with non-zero terrain and omits it. A leaf that
 * is left with only terrain 0 and no objects is dropped.
 * 0 the window was stored, ignored, or there is no grid yet.
 * -1 map is NULL, cells are missing, or a leaf could not be allocated.
 */
int belief_cache_merge(struct belief_cache *map, int32_t origin_x, int32_t origin_y,
		       uint64_t world_gen, const struct proto_map6_cell *cells,
		       uint32_t ncells, const struct proto_map_object *objs, uint32_t nobjs,
		       const char *const *names);

/* Apply one MAP_DELTA. Before a grid this returns 0 and writes nothing.
 * Generation and terrain rules match belief_cache_merge. A non-zero
 * terrain replace drops objects on that cell that this payload has
 * not replaced. Terrain 0 does not. Cargo ops are checked and ignored.
 * 0 applied, ignored, or there is no grid yet.
 * -1 the payload is unusable.
 */
int belief_cache_delta(struct belief_cache *map, const void *payload, uint32_t nbytes);

/* The rectangle is the smaller of the map and the terminal.
 * Before a grid the span is zero.
 */
void belief_cache_span(const struct belief_cache *map, uint32_t term_cols, uint32_t term_rows,
		       uint32_t *view_w, uint32_t *view_h);

/* view_x and view_y are the world cell at the left column and the
 * bottom row. The player is placed on the center cell when
 * have_player is set. Otherwise the window opens on seen terrain
 * and objects. The origin then wraps into the grid. An empty map
 * stays at (0, 0).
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

/* Fold the origin into the grid. The window may cross an edge.
 * An unusable size stays at (0, 0).
 */
void belief_cache_clamp(const struct belief_cache *map, uint32_t view_w, uint32_t view_h,
			int32_t *view_x, int32_t *view_y);

/* Scroll by one step and wrap the origin the same way. Scrolling
 * does not allocate a leaf. 1 when the origin moved.
 */
int belief_cache_nudge(const struct belief_cache *map, uint32_t view_w, uint32_t view_h,
		       int dx, int dy, int32_t *view_x, int32_t *view_y);

/* Row 0 is the top of the screen, which is the highest world y.
 * dim is 0 inside the live 9x9 and 1 for every other drawn cell.
 * Each sample wraps into the grid. A missing leaf is a space.
 * Terrain 0 with no object is a space. chars and dim are view_h
 * by view_w. A player glyph replaces the wrapped world cell.
 * -1 when the cache has no grid.
 */
int belief_cache_paint(const struct belief_cache *map, int32_t view_x, int32_t view_y,
		       uint32_t view_w, uint32_t view_h, int have_live, int32_t live_x,
		       int32_t live_y, int have_player, int32_t player_x, int32_t player_y,
		       char player_glyph, char *chars, uint8_t *dim);

char belief_player_glyph(uint64_t object_id);

/* Before a grid, side 200 and width 4. After a grid, the frame's
 * side and leaves_wide. map may be NULL.
 */
void belief_cache_axes(const struct belief_cache *map, uint16_t *side, uint16_t *wide);

/* Coast, plains, and forest. */
int belief_walkable(uint32_t terrain);
int32_t belief_wrap(int32_t v, uint16_t side, uint16_t wide);
int belief_leaf_index(int32_t x, int32_t y, uint16_t side, uint16_t wide, uint32_t *index);
/* "leaf N (x,y)" with both coordinates wrapped. 0 wrote the text. */
int belief_body_text(char *dst, size_t cap, int32_t x, int32_t y, uint16_t side, uint16_t wide);
/* 1 when the window cell at body+(dx,dy) is walkable. *dest is wrapped. */
int belief_cardinal(const struct proto_map_cell *cells, uint32_t n, int32_t body_x, int32_t body_y,
		    int dx, int dy, uint16_t side, uint16_t wide, int32_t *dest_x, int32_t *dest_y);

#endif
