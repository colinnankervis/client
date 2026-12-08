/* In-memory belief map. One 800 by 800 world cache.
 * belief_cache_load and belief_cache_save are the map cache file
 * <root>/<game>/map_cache/store/store.str. docs/architecture/ruleset6.md
 */
#ifndef CLIENT_BELIEF_H
#define CLIENT_BELIEF_H

#include "view/view.h"

#include <stdint.h>

#define BELIEF_LEAF_SIDE 200u
#define BELIEF_LEAVES_WIDE 4u
#define BELIEF_WORLD_SIDE (BELIEF_LEAF_SIDE * BELIEF_LEAVES_WIDE)

struct belief_cache;

struct belief_cache *belief_cache_new(void);
void belief_cache_free(struct belief_cache *map);

/* <root>/<game>/map_cache/store/store.str. A NULL or empty root is ".".
 * 0 the path fits. -1 game is empty, contains '/', or the path does not fit.
 */
int map_cache_file(char *dst, size_t cap, const char *root, const char *game);

/* 0 the file replaced the square and known_gen came from the file.
 * 1 the file is missing. -1 the path is unusable or the file is present
 * and rejected. A rejected load leaves the square empty.
 */
int belief_cache_load(struct belief_cache *map, const char *path);

/* Write the square to a temporary file, fsync it, and rename it onto path.
 * Creates missing parent directories mode 0700. The file is mode 0600.
 * 0 written. -1 not written. An existing file stays when the rename does not run.
 */
int belief_cache_save(const struct belief_cache *map, const char *path);

int belief_cache_ready(const struct belief_cache *map);
uint32_t belief_cache_width(const struct belief_cache *map);
uint32_t belief_cache_height(const struct belief_cache *map);
uint64_t belief_cache_world_gen(const struct belief_cache *map);
uint64_t belief_cache_watermark(const struct belief_cache *map);

/* Copy one ruleset-6 viewport by world coordinate. Coordinates wrap
 * into 0..799. The first stamp records world_gen, and 0 is a valid
 * generation. Once a non-zero generation is known, world_gen 0
 * returns without clearing or writing. A different non-zero
 * generation clears the cache and stamps this window. Terrain 0
 * does not replace a stored non-zero terrain or drop its objects.
 * An empty cell may be stored as terrain 0. Cells outside the
 * window stay. Names may be NULL.
 * 0 the window was stored, or a generation-0 window was ignored.
 * -1 map is NULL, or cells are missing.
 */
int belief_cache_merge(struct belief_cache *map, int32_t origin_x, int32_t origin_y,
		       uint64_t world_gen, const struct proto_map6_cell *cells,
		       uint32_t ncells, const struct proto_map_object *objs, uint32_t nobjs,
		       const char *const *names);

/* Apply one MAP_DELTA. Coordinates wrap into 0..799. The first
 * stamp records world_gen, and 0 is a valid generation. Once a
 * non-zero generation is known, world_gen 0 returns without
 * clearing or writing. A different non-zero generation clears the
 * cache and applies these ops. Terrain 0 does not replace a stored
 * non-zero terrain or drop its objects. A cell replace drops
 * objects on that cell that this payload has not replaced.
 * 0 applied, or a generation-0 window was ignored.
 * -1 the payload is unusable.
 */
int belief_cache_delta(struct belief_cache *map, const void *payload, uint32_t nbytes);

/* The rectangle is the smaller of the map and the terminal. */
void belief_cache_span(const struct belief_cache *map, uint32_t term_cols, uint32_t term_rows,
		       uint32_t *view_w, uint32_t *view_h);

/* view_x and view_y are the world cell at the left column and the
 * bottom row. The player is placed on the center cell when
 * have_player is set. Otherwise the window opens on seen terrain
 * and objects. The origin then wraps into the square, so a window
 * may draw 799 beside 0. An empty map stays at (0, 0).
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

/* Fold the origin into 0..width-1 and 0..height-1. The window may
 * cross an edge. An unusable size stays at (0, 0).
 */
void belief_cache_clamp(const struct belief_cache *map, uint32_t view_w, uint32_t view_h,
			int32_t *view_x, int32_t *view_y);

/* Scroll by one step and wrap the origin the same way. 1 when the
 * origin moved.
 */
int belief_cache_nudge(const struct belief_cache *map, uint32_t view_w, uint32_t view_h,
		       int dx, int dy, int32_t *view_x, int32_t *view_y);

/* Row 0 is the top of the screen, which is the highest world y.
 * dim is 0 inside the live 9x9 and 1 for every other drawn cell.
 * The view origin may sit outside 0..799. Each sample wraps into
 * that square, so 799 is drawn beside 0. Terrain 0 with no object
 * is a space. chars and dim are view_h by view_w. A player glyph
 * replaces the wrapped world cell.
 */
int belief_cache_paint(const struct belief_cache *map, int32_t view_x, int32_t view_y,
		       uint32_t view_w, uint32_t view_h, int have_live, int32_t live_x,
		       int32_t live_y, int have_player, int32_t player_x, int32_t player_y,
		       char player_glyph, char *chars, uint8_t *dim);

char belief_player_glyph(uint64_t object_id);

/* side 200 and width 4. map may be NULL. */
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
