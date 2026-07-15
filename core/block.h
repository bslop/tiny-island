#ifndef CORE_BLOCK_H
#define CORE_BLOCK_H

#include <stdint.h>
#include "render.h"

/*
 * Block palette for the voxel world. Everything is authored as flat
 * RBG16 colors (the engine has no per-pixel lighting); cube depth cues
 * come from a fixed per-face brightness baked once at init, so a plain
 * grass block reads as a lit cube for free - top brightest, bottom
 * darkest, the four sides in between. No textures in v1: the flat
 * polygon pipeline draws each face as one solid quad.
 */

enum {
    BLK_AIR = 0,
    BLK_GRASS,
    BLK_DIRT,
    BLK_STONE,
    BLK_COBBLE,
    BLK_SAND,
    BLK_WOOD,       /* log */
    BLK_LEAVES,
    BLK_PLANK,
    BLK_BRICK,
    BLK_WATER,
    BLK_GLASS,
    BLK_SNOW,       /* mountain caps          */
    BLK_COAL,       /* coal ore (dark stone)  */
    BLK_IRON,       /* iron ore (tan stone)   */
    BLK_GRAVEL,
    BLK_OBSIDIAN,   /* near-black volcanic          */
    BLK_GRANITE,    /* warm pink-grey stone         */
    BLK_MOSSY,      /* mossy cobble                 */
    BLK_WOOL_RED,   /* bright building blocks       */
    BLK_WOOL_BLUE,
    BLK_WOOL_YEL,
    BLK_WOOL_WHITE,
    BLK_GOLD,       /* deep ores */
    BLK_DIAMOND,
    BLK_REDSTONE,
    BLK_STONEBRICK, /* crafted */
    BLK_CRAFT_TABLE,
    BLK_FURNACE,
    BLK_COUNT
};

/* Cube faces, in the order world.c emits them.
 * 0 top(+y) 1 bottom(-y) 2 east(+x) 3 west(-x) 4 south(+z) 5 north(-z) */
enum {
    FACE_TOP = 0, FACE_BOTTOM, FACE_EAST, FACE_WEST, FACE_SOUTH, FACE_NORTH,
    FACE_COUNT
};

typedef struct {
    uint16_t top, side, bottom;   /* authored base colors            */
    uint8_t  solid;               /* collides + stops the player     */
    uint8_t  opaque;              /* hides the neighbour face behind  */
} BlockDef;

extern const BlockDef block_defs[BLK_COUNT];

/* per-(type,face) shaded color, filled by block_init() */
extern uint16_t block_face_color[BLK_COUNT][FACE_COUNT];

/* face-visibility bitmask: (block_vis_mask[self] >> nb) & 1 == "a face of
 * self against neighbour nb is drawn" (air, or a different non-opaque
 * type). Filled by block_init(); the mesher's inner-loop fast path. */
extern uint32_t block_vis_mask[BLK_COUNT];

void block_init(void);

static inline int block_solid(uint8_t t)  { return block_defs[t].solid; }
static inline int block_opaque(uint8_t t) { return block_defs[t].opaque; }

#endif
