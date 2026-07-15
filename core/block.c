/*
 * block.c - block palette + one-time face-shade bake
 */
#include "block.h"
#include "cry.h"

/* JRGB8 takes 8-bit r,g,b. Colors picked to read as blocky voxel
 * materials on the Jaguar's 5-6-5-ish RBG16. */
const BlockDef block_defs[BLK_COUNT] = {
    /*                top              side             bottom          sol op */
    [BLK_AIR]    = { 0,               0,               0,               0, 0 },
    [BLK_GRASS]  = { JRGB8( 96,164, 72), JRGB8(134,102, 64), JRGB8(134,102, 64), 1, 1 },
    [BLK_DIRT]   = { JRGB8(134,102, 64), JRGB8(134,102, 64), JRGB8(134,102, 64), 1, 1 },
    [BLK_STONE]  = { JRGB8(129,129,133), JRGB8(129,129,133), JRGB8(129,129,133), 1, 1 },
    [BLK_COBBLE] = { JRGB8(112,112,116), JRGB8(108,108,112), JRGB8(104,104,108), 1, 1 },
    [BLK_SAND]   = { JRGB8(220,208,152), JRGB8(214,202,146), JRGB8(210,198,142), 1, 1 },
    [BLK_WOOD]   = { JRGB8(166,134, 84), JRGB8(112, 86, 52), JRGB8(166,134, 84), 1, 1 },
    [BLK_LEAVES] = { JRGB8( 66,124, 54), JRGB8( 58,112, 48), JRGB8( 50,100, 42), 1, 0 },
    [BLK_PLANK]  = { JRGB8(170,138, 88), JRGB8(160,128, 80), JRGB8(150,120, 74), 1, 1 },
    [BLK_BRICK]  = { JRGB8(154, 74, 58), JRGB8(148, 70, 54), JRGB8(140, 66, 50), 1, 1 },
    [BLK_WATER]  = { JRGB8( 52, 96,190), JRGB8( 46, 88,180), JRGB8( 42, 82,172), 0, 0 },
    [BLK_GLASS]  = { JRGB8(196,210,220), JRGB8(190,205,216), JRGB8(184,200,212), 1, 0 },
    [BLK_SNOW]   = { JRGB8(238,240,248), JRGB8(224,228,240), JRGB8(210,215,228), 1, 1 },
    [BLK_COAL]   = { JRGB8( 66, 64, 70), JRGB8( 62, 60, 66), JRGB8( 58, 56, 62), 1, 1 },
    [BLK_IRON]   = { JRGB8(158,130,104), JRGB8(150,124, 98), JRGB8(142,118, 92), 1, 1 },
    [BLK_GRAVEL] = { JRGB8(118,114,110), JRGB8(112,108,104), JRGB8(106,102, 98), 1, 1 },
    [BLK_OBSIDIAN]  = { JRGB8( 28, 24, 40), JRGB8( 24, 20, 36), JRGB8( 20, 16, 30), 1, 1 },
    [BLK_GRANITE]   = { JRGB8(156,116,104), JRGB8(150,110, 98), JRGB8(142,104, 92), 1, 1 },
    [BLK_MOSSY]     = { JRGB8( 92,108, 82), JRGB8( 86,100, 78), JRGB8( 80, 94, 72), 1, 1 },
    [BLK_WOOL_RED]  = { JRGB8(176, 64, 58), JRGB8(168, 60, 54), JRGB8(158, 56, 50), 1, 1 },
    [BLK_WOOL_BLUE] = { JRGB8( 58, 84,176), JRGB8( 54, 78,168), JRGB8( 50, 72,158), 1, 1 },
    [BLK_WOOL_YEL]  = { JRGB8(214,196, 72), JRGB8(206,188, 66), JRGB8(196,178, 60), 1, 1 },
    [BLK_WOOL_WHITE]= { JRGB8(226,228,224), JRGB8(216,218,214), JRGB8(206,208,204), 1, 1 },
    [BLK_GOLD]      = { JRGB8(158,142, 96), JRGB8(150,134, 90), JRGB8(142,126, 84), 1, 1 },
    [BLK_DIAMOND]   = { JRGB8(120,196,198), JRGB8(112,186,188), JRGB8(104,176,178), 1, 1 },
    [BLK_REDSTONE]  = { JRGB8(150, 92, 88), JRGB8(142, 86, 82), JRGB8(134, 80, 76), 1, 1 },
    [BLK_STONEBRICK]= { JRGB8(122,122,126), JRGB8(116,116,120), JRGB8(110,110,114), 1, 1 },
    [BLK_CRAFT_TABLE]={ JRGB8(150,110, 62), JRGB8(120, 84, 48), JRGB8(110, 78, 44), 1, 1 },
    [BLK_FURNACE]   = { JRGB8(104,104,108), JRGB8( 92, 92, 96), JRGB8( 88, 88, 92), 1, 1 },
};

uint16_t block_face_color[BLK_COUNT][FACE_COUNT];

/* directional shading (num/8 brightness) - top lit, bottom shadowed,
 * sides between. A common trick for ambient cube shading. */
static const uint8_t face_bright[FACE_COUNT] = {
    [FACE_TOP]    = 8,
    [FACE_BOTTOM] = 4,
    [FACE_EAST]   = 6,
    [FACE_WEST]   = 6,
    [FACE_SOUTH]  = 5,
    [FACE_NORTH]  = 5,
};

uint32_t block_vis_mask[BLK_COUNT];

void block_init(void)
{
    int t, f, nb;
    for (t = 0; t < BLK_COUNT; t++) {
        const BlockDef *d = &block_defs[t];
        uint16_t base[FACE_COUNT];
        /* Author in RGB, store CRY: convert each UNIQUE base hue once
         * (the four sides share one, and most blocks reuse a hue across
         * top/side/bottom - rgb_to_cry's 256-chroma search is the most
         * expensive init step on the 68000), then the per-face
         * directional shade is just a Y (luminance) scale. */
        uint16_t top_c  = jrgb_to_cry(d->top);
        uint16_t side_c = (d->side == d->top) ? top_c : jrgb_to_cry(d->side);
        uint16_t bot_c  = (d->bottom == d->side) ? side_c
                        : (d->bottom == d->top)  ? top_c
                                                 : jrgb_to_cry(d->bottom);
        base[FACE_TOP]    = top_c;
        base[FACE_BOTTOM] = bot_c;
        base[FACE_EAST]   = side_c;
        base[FACE_WEST]   = side_c;
        base[FACE_SOUTH]  = side_c;
        base[FACE_NORTH]  = side_c;
        for (f = 0; f < FACE_COUNT; f++)
            block_face_color[t][f] =
                r_color_scale(base[f], face_bright[f]);
        /* face-visibility bitmask for the mesher: bit nb set = a face of
         * type t against neighbour nb is drawn (air, or a different
         * non-opaque type). One shift+and replaces a branchy call in
         * world_build_faces' 6-neighbour inner loop. */
        block_vis_mask[t] = 0;
        for (nb = 0; nb < BLK_COUNT; nb++) {
            int v = (nb == BLK_AIR) ? 1
                  : block_defs[nb].opaque ? 0 : (nb != t);
            if (v)
                block_vis_mask[t] |= 1u << nb;
        }
    }
}
