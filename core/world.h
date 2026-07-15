#ifndef CORE_WORLD_H
#define CORE_WORLD_H

#include <stdint.h>
#include "fixed.h"
#include "block.h"

/*
 * The voxel world: a flat 64 x 64 x 32 block array, generated
 * deterministically from a seed so every platform builds the identical
 * world (parity, like precompiled maps). Dimensions are powers
 * of two so the linear index is shifts, not multiplies (the 68000 has
 * no fast multiply): idx = (y<<12) | (z<<6) | x.
 */
#define WORLD_X 64
#define WORLD_Z 64
#define WORLD_Y 32
#define WORLD_N (WORLD_X * WORLD_Z * WORLD_Y)

#define WATER_LEVEL 9

extern uint8_t world_blocks[WORLD_N];

/* Out of bounds: below the floor reads solid (bedrock, no faces there);
 * above the sky and beyond the horizontal edges reads air, so the world
 * rim shows as real cliffs. */
static inline uint8_t world_get(int x, int y, int z)
{
    if ((unsigned)x >= WORLD_X || (unsigned)z >= WORLD_Z)
        return BLK_AIR;
    if (y < 0)
        return BLK_STONE;
    if (y >= WORLD_Y)
        return BLK_AIR;
    return world_blocks[((unsigned)y << 12) | ((unsigned)z << 6) | (unsigned)x];
}

static inline void world_set(int x, int y, int z, uint8_t t)
{
    if ((unsigned)x >= WORLD_X || (unsigned)z >= WORLD_Z ||
        (unsigned)y >= WORLD_Y)
        return;
    world_blocks[((unsigned)y << 12) | ((unsigned)z << 6) | (unsigned)x] = t;
}

extern uint8_t world_hmap[WORLD_X * WORLD_Z];  /* topmost solid per column */

/* Precomputed exposed-face pool (built at gen/edit; camera-independent).
 * Record: y<<19 | face<<16 | color. col_start[c]..col_start[c+1] is
 * column c's slice. Streamed per frame instead of re-walking neighbours. */
extern uint32_t world_face_pool[];
extern uint32_t world_col_start[WORLD_X * WORLD_Z + 1];
void world_build_faces(void);
void world_remesh_row(int z);   /* incremental remesh of rows z-1..z+1 after an edit */
void world_water_animate(uint32_t t);   /* ripple the water surface (per frame) */

/* Surface-only pool: the title vista skips deep cave faces (occluded from
 * above but still transformed by Tom). Renderers read the ACTIVE pointers. */
void world_set_surface_pool(int on);
uint32_t *world_active_pool(void);
uint32_t *world_active_cols(void);

/* world types offered on the title screen */
enum { WT_GREEN, WT_SNOWY, WT_CAVES, WT_RANDOM };
#define WT_COUNT 4
void world_gen(uint32_t seed, int type);
/* preview-only: render the RANDOM slot as a "?" island (select screen fun);
 * the game never sets this, so the real RANDOM world stays the mixed world */
void world_qmark_preview(int on);

/* Gen/mesh progress hook: world_gen + world_build_faces take seconds on the
 * 68000, so the platform shell can install a callback (progress screen +
 * console stamps) fired at coarse milestones during game_init/regen. Phases
 * arrive in order; done/total are coarse progress within the phase. The
 * default (NULL) costs one test per milestone. Shells must uninstall it
 * before gameplay (world_build_faces also runs as an edit fallback). */
enum { WP_PALETTE, WP_TERRAIN, WP_TREES, WP_HMAP, WP_MESH, WP_WATER,
       WP_SPAWN, WP_DONE };
typedef void (*world_progress_fn)(int phase, int done, int total);
void world_set_progress(world_progress_fn fn);
void world_progress(int phase, int done, int total);   /* fire the hook */

/* edits that keep world_hmap current (use these, not world_set, at
 * runtime so the shell scan stays correct) */
void world_place(int x, int y, int z, uint8_t t);
void world_break(int x, int y, int z);

/* first empty cell above the terrain column (spawn / stand height) */
int world_surface(int x, int z);

/* pick a dry grass column near the map centre to spawn on (avoids
 * dropping the player into a lake); writes block coords to *sx,*sz */
void world_find_spawn(int *sx, int *sz);

/*
 * Emit every exposed face of every solid block within VOX_RADIUS of the
 * camera as a world-space quad through r_poly. The camera must already
 * be set (r_set_camera); columns clearly behind the view are skipped
 * with the renderer's forward vector, and back-facing faces are dropped
 * before transform. ex/ey/ez = eye position (16.16).
 */
void world_render(fix ex, fix ey, fix ez);

/* Runtime render distance (see world.c). Title widens it; game resets it.
 * g_render_radius is read directly by the Jaguar GPU driver (gpu.c). */
extern int g_render_radius;
void world_set_radius(int r);
int  world_base_radius(void);   /* the compiled VOX_RADIUS (game default) */

#endif
