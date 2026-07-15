/*
 * world.c - voxel storage, terrain generation, exposed-face emission
 */
#include "world.h"
#include "render.h"

uint8_t world_blocks[WORLD_N];

/* per-column terrain surface height, filled at gen. Lets world_render
 * scan only the exposed shell (this column's top down to its lowest
 * neighbour, plus trees above and water) instead of all 32 Y levels -
 * buried cells can never show a face, and the 68000 pays for every one
 * it visits. Updated on block edits via world_bump_height(). */
uint8_t world_hmap[WORLD_X * WORLD_Z];

/*
 * Precomputed exposed-face pool. The set of exposed faces depends ONLY on
 * the world (immutable except edits), not the camera - so we derive it
 * ONCE (at gen and on each edit) instead of re-walking the 6 neighbours
 * of every shell cell every frame. Per frame the renderer just streams a
 * column's records, back-face-culls (one compare) and emits. Each record
 * packs y (bits 19-23), face id (bits 16-18) and the shaded color (bits
 * 0-15). col_start[c] .. col_start[c+1] is column c's slice of the pool.
 */
#define VOX_FACE_POOL_MAX 45000
uint32_t world_face_pool[VOX_FACE_POOL_MAX];
uint32_t world_col_start[WORLD_X * WORLD_Z + 1];
void world_build_faces(void);

/* --- generation ---------------------------------------------------- */

/* progress hook (see world.h): fired at coarse milestones so the shell
 * can show a "GENERATING WORLD" screen + stamp per-phase timings. */
static world_progress_fn progress_fn;
void world_set_progress(world_progress_fn fn) { progress_fn = fn; }
void world_progress(int phase, int done, int total)
{
    if (progress_fn)
        progress_fn(phase, done, total);
}

#define SNOW_LINE   24
#define STONE_LINE  19

/* world-type generation parameters, set by world_gen() from the chosen type.
 * Defaults = the mixed "Random" world. */
static int g_snow_line   = SNOW_LINE;   /* surface height >= this -> snow    */
static int g_cave_thresh = 2;           /* is_cave: (hash & 15) < this (0-16)*/
static int g_tree_mask   = 31;          /* (hash & mask)==0 plants a tree    */
static int g_no_desert   = 0;           /* 1 = never generate desert biomes  */
static int g_symbol      = 0;           /* 1 = symbol island: a raised "?"    */
                                        /*     marker on mixed terrain, sea   */
                                        /*     around (the RANDOM preview)    */

/* Preview-only: the tool renders the RANDOM slot as a "?" island (a fun
 * mystery marker on the select screen). The GAME never sets this, so the
 * actual RANDOM world stays the normal mixed world. */
static int g_qmark_preview;
void world_qmark_preview(int on) { g_qmark_preview = on; }

static uint32_t hash2(int x, int z, uint32_t seed);   /* defined below */

/* "?" footprint (RANDOM preview): a hooked arc over a short stem + a dot -
 * a question mark laid flat, read from the looking-down preview. */
static int qmark(int x, int z)
{
    int ax = x - 32, az = z - 23, a2 = ax * ax + az * az;
    if (a2 >= 5 * 5 && a2 <= 8 * 8) return 1;                 /* loop (ring) */
    if (x >= 30 && x <= 34 && z >= 31 && z <= 39) return 1;   /* stem */
    if (x >= 30 && x <= 34 && z >= 43 && z <= 46) return 1;   /* dot  */
    return 0;
}

/* the symbol this island carries - a "?" marker (the RANDOM select preview) -
 * the raised, coloured formation the fill loop builds */
static int symbol_at(int x, int z)
{
    return qmark(x, z);
}

/* a mosaic of every terrain type, in coarse 4x4 patches, under the symbol -
 * a varied "all the biomes at once" look from above (the RANDOM preview) */
static uint8_t mix_surface(int x, int z)
{
    static const uint8_t pal[8] = {
        BLK_GRASS, BLK_SNOW, BLK_SAND, BLK_STONE,
        BLK_COBBLE, BLK_GRAVEL, BLK_MOSSY, BLK_DIRT
    };
    return pal[hash2(x >> 2, z >> 2, 0xA7A1u) & 7];
}

/* Symbol island: gently rolling MIXED-terrain relief (island_falloff makes
 * it an island; the fill loop paints mix_surface + a RAISED coloured symbol
 * on top). The rolling relief + raised blocks fill the looking-down preview
 * with sides (no grazing banding); the symbol lies flat (horizontal) but
 * stands a few blocks proud so it reads clearly from above. */
#define SYMBOL_RAISE 5
static int symbol_height(int x, int z)
{
    int h = 15 + (int)(sintab[(x * 9) & 255] >> 14)      /* -4..4 hills      */
              + (int)(sintab[(z * 9 + 50) & 255] >> 14)
              + (int)(sintab[((x + z) * 14) & 255] >> 15); /* -2..2 detail   */
    if (symbol_at(x, z)) h += SYMBOL_RAISE;              /* raised formation */
    return h < WATER_LEVEL + 2 ? WATER_LEVEL + 2 : h;
}

/* low-frequency biome field: >6 = mountains, <-6 = desert, else plains.
 * Integer + deterministic, so both platforms generate the same world. */
static int biome_of(int x, int z)
{
    return (int)(sintab[(x * 3 + 7) & 255] >> 13)      /* -8..8 */
         + (int)(sintab[(z * 3 + 90) & 255] >> 13);    /* -8..8 */
}

/* Radial island: full terrain within the core radius, a shelving beach out
 * to the shore, open sea beyond - so EVERY world is one large island in the
 * sea (not land to the map edges). The looking-down select camera orbits at
 * radius 30, just outside this shore, so each preview reads as an island.
 * Cheap for the 68000: compile-time squared-radius compares + a single
 * dx*dx+dz*dz per column (no per-column sqrt). */
static int island_falloff(int x, int z, int h)
{
    int dx = x - 32, dz = z - 32, d2 = dx * dx + dz * dz;
    if      (d2 >= 28 * 28) return 3;        /* open sea                    */
    else if (d2 >= 27 * 27) h -= 22;         /* shore cliff / deep shelf    */
    else if (d2 >= 26 * 26) h -= 15;
    else if (d2 >= 25 * 25) h -= 10;
    else if (d2 >= 24 * 24) h -= 7;
    else if (d2 >= 23 * 23) h -= 4;
    else if (d2 >= 22 * 22) h -= 2;
    return h;
}

/* terrain height: rolling hills everywhere, with tall peaks layered in
 * wherever the biome field is high (mountains) - blocky voxel relief */
static int col_height(int x, int z)
{
    int b, h;
    if (g_symbol) {
        h = symbol_height(x, z);             /* the raised "?" symbol island */
    } else {
        b = biome_of(x, z);
        h = 13;
        h += (int)(sintab[(x * 9) & 255] >> 14);           /* -4..4  hills */
        h += (int)(sintab[(z * 9 + 50) & 255] >> 14);
        h += (int)(sintab[((x + z) * 14) & 255] >> 15);    /* -2..2  detail */
        if (b > 6) {                                       /* mountain biome */
            int m = b - 6;                                 /* 1..10 */
            int peak = (int)(sintab[(x * 5 + z * 3) & 255] >> 13) + 8; /* 0..16 */
            h += (m * peak) >> 3;                          /* up to ~+20 */
        }
    }
    h = island_falloff(x, z, h);             /* one large island in the sea */
    if (h < 3) h = 3;
    if (h > WORLD_Y - 3) h = WORLD_Y - 3;
    return h;
}

/* sparse ore veins in deep stone (3D-ish spatial hash). The three
 * per-coordinate multiplies are hoisted into tables filled at gen start
 * (ore_xk/yk/zk below): the 68000 has no 32-bit multiply, so the original
 * per-deep-cell x*K1^y*K2^z*K3 was three __mulsi3 calls per cell. The
 * caller passes hh = ore_xk[x]^ore_yk[y]^ore_zk[z] - identical value. */
static uint8_t ore_from_hash(uint32_t hh, int y)
{
    int r;
    hh ^= hh >> 15;
    r = (int)(hh & 63);
    if (y <= 3) {                       /* deepest: rare gems */
        if (r == 0) return BLK_DIAMOND;
        if (r == 1) return BLK_REDSTONE;
        if (r == 2) return BLK_GOLD;
    } else if (y <= 7) {                /* deep: gold + iron */
        if (r == 0) return BLK_GOLD;
        if ((r & 15) == 1) return BLK_IRON;
    } else if (y <= 12) {               /* mid: iron + coal */
        if ((r & 15) == 1) return BLK_IRON;
        if ((r & 7) == 2) return BLK_COAL;
    } else if ((r & 7) == 2) {          /* shallow: coal */
        return BLK_COAL;
    }
    if ((r & 31) == 5) return BLK_GRAVEL;
    return BLK_STONE;
}

/* spatial-hash coefficient tables (filled by world_gen; see ore_from_hash) */
static uint32_t ore_xk[WORLD_X], ore_yk[WORLD_Y], ore_zk[WORLD_Z];
static uint32_t cav_xk[WORLD_X / 2], cav_yk[6], cav_zk[WORLD_Z / 2];

/* Winding underground caves: carve air in coarse 2x2x2 blobs (y 2..11),
 * kept below the surface and above bedrock so the world keeps a solid
 * shell + floor. The blob field lives on a (x>>1, y>>1, z>>1) grid, so
 * one 5-bit mask per (xh,zh) covers 2x2 columns x 10 cells; world_gen
 * computes a 32-entry mask row once per two z rows instead of hashing
 * every deep cell (the hash's variable multiply is a __mulsi3 call).
 * Bit yh-1 of the mask = cave at cells y = 2*yh .. 2*yh+1. */
static void cave_mask_row(int zh, uint8_t *mask)
{
    int xh, yh;
    for (xh = 0; xh < WORLD_X / 2; xh++) {
        uint32_t base = cav_xk[xh] ^ cav_zk[zh];
        uint8_t m = 0;
        for (yh = 1; yh <= 5; yh++) {
            uint32_t h = base ^ cav_yk[yh];
            h ^= h >> 13; h *= 0x1B873593u; h ^= h >> 15;
            if ((int)(h & 15) < g_cave_thresh)
                m |= (uint8_t)(1 << (yh - 1));
        }
        mask[xh] = m;
    }
}

/* Lowest carved/pocketed-air y per column (255 = none), tracked at gen
 * and on edits. The mesher's scan-down only needs to go below the first
 * fully-buried cell where cave air, a dug shaft, or an air pocket under
 * a floating opaque block could still expose faces - the min over a
 * column + its 4 neighbours bounds that exactly. */
static uint8_t world_cave_lo[WORLD_X * WORLD_Z];

/* record an air pocket that ends up UNDER an opaque block (overhangs,
 * player-placed floating blocks): walk down from y to the pocket floor
 * and lower this column's scan bound to it. */
static void mark_air_gap(int x, int z, int y)
{
    int ci;
    if ((unsigned)x >= WORLD_X || (unsigned)z >= WORLD_Z)
        return;
    ci = z * WORLD_X + x;
    while (y > 0 &&
           world_blocks[((unsigned)y << 12) | (unsigned)ci] == BLK_AIR)
        y--;
    y++;                                    /* lowest air cell of the pocket */
    if (y < WORLD_Y && y < world_cave_lo[ci] &&
        world_blocks[((unsigned)y << 12) | (unsigned)ci] == BLK_AIR)
        world_cave_lo[ci] = (uint8_t)y;
}

/* cheap deterministic spatial hash for scattering trees */
static uint32_t hash2(int x, int z, uint32_t seed)
{
    uint32_t h = (uint32_t)x * 0x1B873593u ^ (uint32_t)z * 0xCC9E2D51u ^ seed;
    h ^= h >> 15;
    h *= 0x85EBCA6Bu;
    h ^= h >> 13;
    return h;
}

/* per-column terrain height + biome, computed once per gen (col_height
 * used to run 5x per column for the steepness test, then again for the
 * tree pass - on the 68000 that was a fifth of the boot). gen_top tracks
 * the topmost solid written per column (terrain, then raised by trees)
 * so world_hmap needs no scan at all. */
static uint8_t gen_h[WORLD_X * WORLD_Z];
static int8_t  gen_b[WORLD_X * WORLD_Z];
static uint8_t gen_top[WORLD_X * WORLD_Z];

static void gen_bump_top(int x, int z, int y)
{
    if ((unsigned)x < WORLD_X && (unsigned)z < WORLD_Z && (unsigned)y < WORLD_Y
        && y > gen_top[z * WORLD_X + x])
        gen_top[z * WORLD_X + x] = (uint8_t)y;
}

static void plant_tree(int x, int z, int ground, uint32_t seed)
{
    int trunk = 4 + (int)(hash2(x, z, seed ^ 0x5A5Au) & 1);
    int top = ground + trunk;
    int dx, dy, dz;

    for (dy = 1; dy <= trunk; dy++)
        world_set(x, ground + dy, z, BLK_WOOD);
    gen_bump_top(x, z, top);

    /* canopy: a fat 5x5 disc just under the top, a 3x3 cap above */
    for (dy = -2; dy <= 1; dy++) {
        int r = (dy <= -1) ? 2 : 1;
        int y = top + dy;
        for (dz = -r; dz <= r; dz++)
            for (dx = -r; dx <= r; dx++) {
                if (dx == 0 && dz == 0 && dy <= 0)
                    continue;               /* keep the trunk clear */
                if (r == 2 && (dx * dx + dz * dz) > 5)
                    continue;               /* round the corners off */
                if (world_get(x + dx, y, z + dz) == BLK_AIR) {
                    world_set(x + dx, y, z + dz, BLK_LEAVES);
                    gen_bump_top(x + dx, z + dz, y);
                }
            }
    }
}

void world_gen(uint32_t seed, int type)
{
    int x, z, y;
    uint8_t cave_mask[WORLD_X / 2];
    int cave_zh = -1;

    g_symbol = 0;
    switch (type) {                  /* per-world-type generation parameters */
    case WT_GREEN:                   /* lush: no snow, dense forest, few caves */
        g_snow_line = 99; g_cave_thresh = 1; g_tree_mask = 15; g_no_desert = 1;
        break;
    case WT_SNOWY:                   /* snow blankets the surface, sparse trees */
        g_snow_line = WATER_LEVEL + 2; g_cave_thresh = 1;
        g_tree_mask = 127; g_no_desert = 1;
        break;
    case WT_CAVES:                   /* honeycombed with caverns */
        g_snow_line = SNOW_LINE; g_cave_thresh = 4;
        g_tree_mask = 63; g_no_desert = 0;
        break;
    default:                         /* WT_RANDOM: the mixed world */
        g_snow_line = SNOW_LINE; g_cave_thresh = 2;
        g_tree_mask = 31; g_no_desert = 0;
        if (g_qmark_preview) {       /* PREVIEW ONLY: a "?" symbol island   */
            g_symbol = 1; g_cave_thresh = 0;
            g_snow_line = 99; g_no_desert = 1;
        }
        break;
    }

    world_progress(WP_TERRAIN, 0, WORLD_Z);

    {   /* clear as longwords (BLK_AIR == 0); a byte loop over 128KB is
         * ~4x slower on the 68000 */
        uint32_t *wp = (uint32_t *)world_blocks;
        uint32_t i;
        for (i = 0; i < WORLD_N / 4; i++)
            wp[i] = 0;
    }

    /* spatial-hash coefficient tables (identical hashes, no per-cell
     * multiplies - see ore_from_hash/cave_mask_row) */
    for (x = 0; x < WORLD_X; x++)     ore_xk[x] = (uint32_t)x * 0x9E3779B1u;
    for (y = 0; y < WORLD_Y; y++)     ore_yk[y] = (uint32_t)y * 0x85EBCA77u;
    for (z = 0; z < WORLD_Z; z++)     ore_zk[z] = (uint32_t)z * 0xC2B2AE3Du;
    for (x = 0; x < WORLD_X / 2; x++) cav_xk[x] = (uint32_t)x * 0x9E3779B1u;
    for (y = 0; y < 6; y++)           cav_yk[y] = (uint32_t)y * 0x85EBCA77u;
    for (z = 0; z < WORLD_Z / 2; z++) cav_zk[z] = (uint32_t)z * 0xC2B2AE3Du;

    /* per-column height + biome, once */
    for (z = 0; z < WORLD_Z; z++)
        for (x = 0; x < WORLD_X; x++) {
            gen_h[z * WORLD_X + x] = (uint8_t)col_height(x, z);
            gen_b[z * WORLD_X + x] = (int8_t)biome_of(x, z);
        }

    for (z = 0; z < WORLD_Z; z++) {
        if ((z & 7) == 0)
            world_progress(WP_TERRAIN, z, WORLD_Z);
        if ((z >> 1) != cave_zh) {              /* new 2-row cave stripe */
            cave_zh = z >> 1;
            cave_mask_row(cave_zh, cave_mask);
        }
        for (x = 0; x < WORLD_X; x++) {
            int ci = z * WORLD_X + x;
            int h = gen_h[ci];
            int b = gen_b[ci];
            int desert = !g_no_desert && (b < -6);
            int beach = (h <= WATER_LEVEL + 1);
            /* steepness: how far this column stands above its lowest
             * neighbour - steep faces stay bare rock (cliffs) */
            int lo = h, hn;
            hn = gen_h[ci - (x > 0)];                       if (hn < lo) lo = hn;
            hn = gen_h[ci + (x < WORLD_X - 1)];             if (hn < lo) lo = hn;
            hn = gen_h[ci - (z > 0 ? WORLD_X : 0)];         if (hn < lo) lo = hn;
            hn = gen_h[ci + (z < WORLD_Z - 1 ? WORLD_X : 0)]; if (hn < lo) lo = hn;
            {
                int steep = !g_symbol && (h - lo) > 2; /* symbol island stays flat */
                uint8_t *colp = &world_blocks[((unsigned)z << 6) | (unsigned)x];
                uint32_t oxz = ore_xk[x] ^ ore_zk[z];
                unsigned cmask = cave_mask[x >> 1];
                int clo = 255;                  /* lowest carved y here */
                for (y = 0; y <= h; y++) {
                    uint8_t t;
                    if (g_symbol) {                     /* symbol island       */
                        if (!beach && symbol_at(x, z) && y > h - SYMBOL_RAISE)
                            t = BLK_WOOL_RED;           /* raised red symbol   */
                        else if (y == h)
                            t = beach ? BLK_SAND : mix_surface(x, z); /* mosaic */
                        else if (y >= h - 3)
                            t = BLK_DIRT;
                        else
                            t = ore_from_hash(oxz ^ ore_yk[y], y);
                    } else if (y == h) {                /* surface block */
                        if (h >= g_snow_line)
                            t = BLK_SNOW;
                        else if (desert)
                            t = BLK_SAND;
                        else if (h >= STONE_LINE || steep)
                            t = BLK_STONE;              /* bare mountain */
                        else if (beach)
                            t = BLK_SAND;
                        else
                            t = BLK_GRASS;
                    } else if (y >= h - 3 && !steep && h < STONE_LINE) {
                        t = desert ? BLK_SAND : BLK_DIRT;
                    } else {
                        t = ore_from_hash(oxz ^ ore_yk[y], y); /* stone + ore */
                        if (y >= 2 && y <= 11 &&
                            (cmask >> ((y >> 1) - 1)) & 1) {
                            t = BLK_AIR;                /* hollow out caves */
                            if (y < clo) clo = y;
                        }
                    }
                    colp[(unsigned)y << 12] = t;
                }
                /* flood the low ground up to sea level */
                for (y = h + 1; y <= WATER_LEVEL; y++)
                    colp[(unsigned)y << 12] = BLK_WATER;
                world_cave_lo[ci] = (uint8_t)clo;
                gen_top[ci] = (uint8_t)h;   /* raised by trees */
            }
        }
    }

    world_progress(WP_TREES, 0, 1);
    /* scatter trees on grassy plains only (not desert, mountains, beach) */
    for (z = 3; z < WORLD_Z - 3; z++)
        for (x = 3; x < WORLD_X - 3; x++) {
            int h = gen_h[z * WORLD_X + x];
            int b = gen_b[z * WORLD_X + x];
            if (g_symbol || h <= WATER_LEVEL + 1 || h >= STONE_LINE || b < -6)
                continue;                       /* symbol island stays a clean canvas */
            if ((hash2(x, z, seed) & g_tree_mask) != 0)   /* density by type */
                continue;
            plant_tree(x, z, h, seed);
        }

    world_progress(WP_HMAP, 0, 1);
    /* each column's topmost solid block, tracked exactly during gen
     * (terrain top, raised by tree writes) - no scan at all,
     * same value the old per-column world_surface() sweep produced */
    for (z = 0; z < WORLD_X * WORLD_Z; z++)
        world_hmap[z] = gen_top[z];

    world_build_faces();
}

static void bump_height(int x, int z)
{
    if ((unsigned)x < WORLD_X && (unsigned)z < WORLD_Z)
        world_hmap[z * WORLD_X + x] = (uint8_t)(world_surface(x, z) - 1);
}

void world_place(int x, int y, int z, uint8_t t)
{
    world_set(x, y, z, t);
    if (block_solid(t) && (unsigned)x < WORLD_X && (unsigned)z < WORLD_Z &&
        y > world_hmap[z * WORLD_X + x])
        world_hmap[z * WORLD_X + x] = (uint8_t)y;
    /* a block placed over air roofs a pocket: buried neighbours next to
     * it must stay scannable (see world_cave_lo / mark_air_gap) */
    if (block_opaque(t))
        mark_air_gap(x, z, y - 1);
    world_remesh_row(z);        /* only rows z-1..z+1 change - no full-world hitch */
}

void world_break(int x, int y, int z)
{
    world_set(x, y, z, BLK_AIR);
    /* dug-out air exposes faces like cave air does: keep the mesher's
     * scan-depth bound (world_cave_lo) conservative for this column */
    if ((unsigned)x < WORLD_X && (unsigned)z < WORLD_Z &&
        (unsigned)y < WORLD_Y && y < world_cave_lo[z * WORLD_X + x])
        world_cave_lo[z * WORLD_X + x] = (uint8_t)y;
    bump_height(x, z);
    world_remesh_row(z);
}

int world_surface(int x, int z)
{
    int y;
    for (y = WORLD_Y - 1; y > 0; y--)
        if (block_solid(world_get(x, y, z)))
            return y + 1;
    return 1;
}

void world_find_spawn(int *sx, int *sz)
{
    int cx = WORLD_X / 2, cz = WORLD_Z / 2;
    int r, dx, dz;

    for (r = 0; r < WORLD_X / 2; r++)
        for (dz = -r; dz <= r; dz++)
            for (dx = -r; dx <= r; dx++) {
                int x, z, top;
                if (dx > -r && dx < r && dz > -r && dz < r)
                    continue;               /* ring perimeter only     */
                x = cx + dx; z = cz + dz;
                if ((unsigned)x >= WORLD_X || (unsigned)z >= WORLD_Z)
                    continue;
                top = world_surface(x, z) - 1;
                if (world_get(x, top, z) == BLK_GRASS) {
                    *sx = x; *sz = z;
                    return;
                }
            }
    *sx = cx; *sz = cz;                      /* fallback: centre        */
}

/* --- face emission ------------------------------------------------- */

/* how far (Chebyshev, in blocks) faces are emitted around the camera.
 * Overridable per target: the Jaguar's 68000 software rasterizer wants
 * a smaller world on screen than the Linux dev host. */
#ifndef VOX_RADIUS
#define VOX_RADIUS 10
#endif

/* the four corners of each face, packed as bit codes
 * c = xbit | ybit<<1 | zbit<<2 (bit set => the +1 coordinate).
 * Ordered CCW as seen from outside (the renderer's front-facing
 * winding); derived and normal-checked in world.h's companion notes. */
static const uint8_t face_vtx[FACE_COUNT][4] = {
    { 2, 3, 7, 6 },   /* TOP    */
    { 4, 5, 1, 0 },   /* BOTTOM */
    { 7, 3, 1, 5 },   /* EAST   - reversed: the side winding was inverted, */
    { 2, 6, 4, 0 },   /* WEST     so every side face was back-face culled   */
    { 6, 7, 5, 4 },   /* SOUTH    and only the tops rendered                */
    { 3, 2, 0, 1 },   /* NORTH  */
};

/* face-visibility rule ("air, or a different non-opaque block") lives in
 * block_vis_mask (block.c) - one shift+and in the mesher's inner loop */

static void emit_face(int x, int y, int z, int face, uint16_t color, fix depth,
                      int w)
{
    fix cx[2], cy[2], cz[2];
    fix v[4 * 3];
    int i;

    /* GPU path: emit block coord + face id only; Tom builds the quad and
     * transforms it (the 68000 writes two words, no vertex math). */
    if (r_voxface(x, y, z, face, color, depth))
        return;

    /* CPU path (Linux / GPU-off): build the world-space quad. w is the greedy
     * run length along x (1 for a normal face), stretching a merged TOP run. */
    cx[0] = INT2FIX(x); cx[1] = INT2FIX(x + w);
    cy[0] = INT2FIX(y); cy[1] = INT2FIX(y + 1);
    cz[0] = INT2FIX(z); cz[1] = INT2FIX(z + 1);
    for (i = 0; i < 4; i++) {
        int c = face_vtx[face][i];
        v[i * 3 + 0] = cx[c & 1];
        v[i * 3 + 1] = cy[(c >> 1) & 1];
        v[i * 3 + 2] = cz[(c >> 2) & 1];
    }
    r_poly(v, 4, color);
}

/* Build the exposed-face pool: the once-per-world neighbour walk. Same
 * shell scan + visibility test the per-frame walk used to do every
 * frame; now done at gen/edit only. Camera-independent (no back-face
 * cull here - that stays per frame). */
static uint32_t mesh_z(int z0, int z1, uint32_t *out, uint32_t *cs,
                       uint32_t n, uint32_t cap)
{
    int x, z, y;

    for (z = z0; z < z1; z++) {
        /* 1D greedy meshing: merge adjacent same-y, same-colour TOP faces along
         * x into one wide quad (flat terrain is mostly co-planar tops). The run
         * length W is stored in bits 24-31 of the origin record; the renderer
         * (kernel expand / C emit_face) stretches the quad by W. Only TOP faces
         * merge (x is in-plane for them); every other record keeps W=1. */
        int run_k = -1, run_y = -1;
        uint16_t run_c = 0;
        int zs = (z < WORLD_Z - 1), zn = (z > 0);
        for (x = 0; x < WORLD_X; x++) {
            int ci = z * WORLD_X + x;
            int yhi = world_hmap[ci];
            int merged = 0;              /* did this column feed the top run? */
            int xe = (x < WORLD_X - 1), xw = (x > 0);
            const uint8_t *p;            /* cell pointer, y descending */
            int floor_y;                 /* keep scanning while y >= this */
            cs[ci] = n;
            /* Scan DOWN from the top; stop at the first fully-buried opaque
             * cell (no exposed face) - everything below it is buried too.
             * The old lower bound of min(neighbour hmap)-1 landed ABOVE a
             * tree trunk (its neighbours are the leaf columns, whose hmap is
             * the CANOPY top), so the lower trunk was never built and canopies
             * floated. Scanning down instead is just as tight on ordinary
             * terrain yet catches trunks, overhangs and dug holes. */
            if (yhi < WATER_LEVEL) yhi = WATER_LEVEL;
            if (yhi >= WORLD_Y) yhi = WORLD_Y - 1;
            /* Sub-surface faces only exist next to carved air (caves, dug
             * shafts - world_cave_lo tracks both). The lowest such cell in
             * this column or its 4 neighbours bounds how deep buried-opaque
             * cells must still be scanned: a cave at y=c exposes cells down
             * to c-1. No carved air nearby -> break at the first buried
             * opaque cell, like ordinary terrain. (The pool this builds is
             * identical - only provably-unexposed cells are skipped.) */
            {
                int cl = world_cave_lo[ci], cn;
                if (xw && (cn = world_cave_lo[ci - 1]) < cl)       cl = cn;
                if (xe && (cn = world_cave_lo[ci + 1]) < cl)       cl = cn;
                if (zn && (cn = world_cave_lo[ci - WORLD_X]) < cl) cl = cn;
                if (zs && (cn = world_cave_lo[ci + WORLD_X]) < cl) cl = cn;
                floor_y = cl;            /* buried + y < cl -> nothing below */
            }
            p = &world_blocks[((unsigned)yhi << 12) |
                              ((unsigned)z << 6) | (unsigned)x];
            for (y = yhi; y >= 0; y--, p -= 1 << 12) {
                uint8_t t = *p;
                uint32_t vm;
                uint8_t nb;
                int exposed = 0;
                if (t == BLK_AIR)
                    continue;
                vm = block_vis_mask[t];  /* bit nb = face shown against nb */

/* emit one face if the neighbour doesn't hide it; keeps the exact record
 * layout + greedy TOP-run behaviour of the generic loop it replaces */
#define MESH_FACE(F, NB)                                                    \
                nb = (NB);                                                  \
                if ((vm >> nb) & 1) {                                       \
                    uint16_t col = block_face_color[t][F];                  \
                    uint32_t wf = (t == BLK_WATER) ? 0x80000000u : 0;       \
                    exposed = 1;                                            \
                    if ((F) == FACE_TOP && !merged && t != BLK_WATER) {     \
                        merged = 1;                                         \
                        if (run_k >= 0 && run_y == y && run_c == col) {     \
                            out[run_k] += (1u << 24); /* W++ */             \
                            goto skip_##F;                                  \
                        }                                                   \
                        if (n >= cap) goto skip_##F;                        \
                        run_k = (int)n; run_y = y; run_c = col;             \
                    } else if (n >= cap) {                                  \
                        goto skip_##F;                                      \
                    }                                                       \
                    out[n++] = wf | (1u << 24)                              \
                        | ((uint32_t)y << 19) | ((uint32_t)(F) << 16) | col;\
                }                                                           \
                skip_##F:;

                /* face order must stay 0..5 (pool records are ordered) */
                MESH_FACE(FACE_TOP,    (y < WORLD_Y - 1) ? p[1 << 12] : BLK_AIR)
                MESH_FACE(FACE_BOTTOM, (y > 0) ? p[-(1 << 12)] : BLK_STONE)
                MESH_FACE(FACE_EAST,   xe ? p[1]  : BLK_AIR)
                MESH_FACE(FACE_WEST,   xw ? p[-1] : BLK_AIR)
                MESH_FACE(FACE_SOUTH,  zs ? p[WORLD_X]  : BLK_AIR)
                MESH_FACE(FACE_NORTH,  zn ? p[-WORLD_X] : BLK_AIR)
#undef MESH_FACE

                if (!exposed && block_opaque(t) && y < floor_y)
                    break;
            }
            if (!merged) run_k = -1;    /* no top this column -> break the run */
        }
    }
    return n;
}

/* Pool indices of every water face (bit-31 flagged), gathered after each
 * (re)build so the per-frame surface animation can find them cheaply. */
uint32_t world_water_idx[12000];
int      world_water_n;
static void collect_water(void)
{
    uint32_t i, total = world_col_start[WORLD_X * WORLD_Z];
    int cap = (int)(sizeof world_water_idx / sizeof world_water_idx[0]);
    world_water_n = 0;
    for (i = 0; i < total; i++)
        if ((world_face_pool[i] & 0x80000000u) && world_water_n < cap)
            world_water_idx[world_water_n++] = i;
}

/* tentative decls of the surface-pool state (defined just below) so the
 * water animation can target whichever pool is active */
static uint32_t surf_pool[32000];
static uint32_t surf_water_idx[2048];
static int      surf_water_n;
static int      surf_active;

/* Ripple the water surface: modulate each water face's CRY luminance (the Y
 * byte) with a travelling sine wave (phase = pool index + time). The blue
 * chroma is preserved; only Y moves, so the lake shimmers with light. Both
 * render paths read the (now animated) pool, so Linux and Tom stay in sync.
 * Targets the ACTIVE pool (full or surface) so the title lake ripples too. */
void world_water_animate(uint32_t t)
{
    uint16_t base = block_face_color[BLK_WATER][FACE_TOP];
    int i, baseY = base & 0xFF;
    uint32_t chroma = (uint32_t)(base & 0xFF00);
    uint32_t *pool = surf_active ? surf_pool : world_face_pool;
    const uint32_t *idx = surf_active ? surf_water_idx : world_water_idx;
    int nn = surf_active ? surf_water_n : world_water_n;
    for (i = 0; i < nn; i++) {
        uint32_t k = idx[i];
        uint8_t ph = (uint8_t)(k * 5u + t * 6u);
        int Y = baseY + FIX2INT(fsin(ph) * 24);     /* +-24 travelling wave */
        if (Y < 20)  Y = 20;
        if (Y > 255) Y = 255;
        pool[k] = (pool[k] & 0xFFFF0000u) | chroma | (uint32_t)Y;
    }
}

/* --- surface-only pool (title vista) ---------------------------------------
 * The attract camera looks down from far above, where every deep cave face is
 * occluded yet still costs Tom a full transform (~28% of frame time). Columns
 * are built y-DESCENDING, so records with y >= SURF_MIN_Y are a per-column
 * PREFIX; copy them into a compact second pool and hand the renderer THOSE
 * pointers on the title. Zero kernel change. Falls back to the full pool on
 * overflow; goes stale on any edit and rebuilds on next activation. */
#define SURF_MIN_Y    9                 /* keep the water surface (y = 9)    */
#define SURF_POOL_MAX 32000
static uint32_t surf_pool[SURF_POOL_MAX];
static uint32_t surf_cols[WORLD_X * WORLD_Z + 1];
static uint32_t surf_water_idx[2048];
static int      surf_water_n;
static int      surf_active;
static int      surf_stale = 1;         /* 1 = rebuild needed, 2 = overflowed */

static void build_surf_pool(void)
{
    uint32_t n = 0, k;
    int ci;
    surf_water_n = 0;
    for (ci = 0; ci < WORLD_X * WORLD_Z; ci++) {
        surf_cols[ci] = n;
        for (k = world_col_start[ci]; k < world_col_start[ci + 1]; k++) {
            uint32_t rec = world_face_pool[k];
            if (((rec >> 19) & 31) < SURF_MIN_Y)
                break;                  /* y-descending: the rest are deeper */
            if (n >= SURF_POOL_MAX) {
                surf_stale = 2;         /* too big: keep using the full pool */
                return;
            }
            if ((rec & 0x80000000u) &&
                surf_water_n < (int)(sizeof surf_water_idx / 4))
                surf_water_idx[surf_water_n++] = n;
            surf_pool[n++] = rec;
        }
    }
    surf_cols[WORLD_X * WORLD_Z] = n;
    surf_stale = 0;
}

void world_set_surface_pool(int on)
{
    if (on && surf_stale == 1)
        build_surf_pool();
    surf_active = (on && surf_stale == 0);
}
uint32_t *world_active_pool(void) { return surf_active ? surf_pool : world_face_pool; }
uint32_t *world_active_cols(void) { return surf_active ? surf_cols : world_col_start; }

/* Build the whole exposed-face pool (at gen, and as a safe fallback).
 * Chunked by z so the progress hook can advance a bar (mesh_z's greedy
 * run state is per z-row, so chunk boundaries are free). */
void world_build_faces(void)
{
    uint32_t n = 0;
    int z;
    for (z = 0; z < WORLD_Z; z += 8) {
        world_progress(WP_MESH, z, WORLD_Z);
        n = mesh_z(z, z + 8, world_face_pool, world_col_start, n,
                   VOX_FACE_POOL_MAX);
    }
    world_col_start[WORLD_X * WORLD_Z] = n;
    world_progress(WP_WATER, 0, 1);
    collect_water();
    surf_stale = 1;
}

/* Incremental remesh after an edit in row z. Only rows z-1..z+1 can change (a
 * face's visibility depends on its 6 neighbours, and greedy TOP runs are
 * per-row), so re-mesh just those three rows and splice them into the flat
 * pool. ~20x less work than a full rebuild - this is what kills the per-edit
 * hitch (a full remesh scans all 64x64 columns + the whole cave zone). */
static uint32_t remesh_tmp[3 * WORLD_X * 64];
static uint32_t remesh_cs[WORLD_X * WORLD_Z];
void world_remesh_row(int z)
{
    int z0 = z - 1, z1 = z + 2, ci;
    uint32_t A, B, total, tn, i;
    int32_t delta;

    if (z0 < 0) z0 = 0;
    if (z1 > WORLD_Z) z1 = WORLD_Z;
    A = world_col_start[z0 * WORLD_X];
    B = world_col_start[z1 * WORLD_X];              /* one past the region */
    total = world_col_start[WORLD_X * WORLD_Z];
    {
        uint32_t cap = (uint32_t)(sizeof remesh_tmp / sizeof remesh_tmp[0]);
        tn = mesh_z(z0, z1, remesh_tmp, remesh_cs, 0, cap);
        if (tn >= cap) {                    /* temp buffer truncated the slice */
            world_build_faces();            /* safe fallback (no silent drop) */
            return;
        }
    }
    delta = (int32_t)tn - (int32_t)(B - A);
    if ((int32_t)total + delta > VOX_FACE_POOL_MAX) {
        world_build_faces();                        /* overflow: safe fallback */
        return;
    }
    if (delta > 0)                                  /* grow: shift back-to-front */
        for (i = total; i-- > B; )
            world_face_pool[i + delta] = world_face_pool[i];
    else if (delta < 0)                             /* shrink: front-to-back */
        for (i = B; i < total; i++)
            world_face_pool[i + delta] = world_face_pool[i];
    for (i = 0; i < tn; i++)                         /* drop the new rows in */
        world_face_pool[A + i] = remesh_tmp[i];
    for (ci = z0 * WORLD_X; ci < z1 * WORLD_X; ci++)
        world_col_start[ci] = A + remesh_cs[ci];
    for (ci = z1 * WORLD_X; ci <= WORLD_X * WORLD_Z; ci++)
        world_col_start[ci] = (uint32_t)((int32_t)world_col_start[ci] + delta);
    collect_water();               /* water indices shifted - refresh them */
    surf_stale = 1;                /* surface copy no longer matches       */
}

/* Voxel backface cull, done BEFORE any transform (the renderer culls
 * after projection - far too late for the 68000). An axis-aligned face
 * is only visible from the side its outward normal points to, so each
 * test is a single compare of the eye coordinate against the face
 * plane. Roughly halves the faces that reach the transform/raster. */
static int face_faces_eye(int x, int y, int z, int f, fix ex, fix ey, fix ez)
{
    switch (f) {
    case FACE_TOP:    return ey > INT2FIX(y + 1);
    case FACE_BOTTOM: return ey < INT2FIX(y);
    case FACE_EAST:   return ex > INT2FIX(x + 1);
    case FACE_WEST:   return ex < INT2FIX(x);
    case FACE_SOUTH:  return ez > INT2FIX(z + 1);
    default:          return ez < INT2FIX(z);      /* FACE_NORTH */
    }
}

/* Render distance is a RUNTIME value (not the VOX_RADIUS constant) so the
 * title screen can widen the view for a grander vista - it is not interactive,
 * so it can afford the slower render - while the game keeps the tight radius.
 * Read by both the C path (below) and the Jaguar GPU driver (gpu.c). */
int g_render_radius = VOX_RADIUS;
void world_set_radius(int r) { g_render_radius = r; }
int  world_base_radius(void) { return VOX_RADIUS; }

void world_render(fix ex, fix ey, fix ez)
{
    int cx = FIX2INT(ex), cz = FIX2INT(ez);
    int x, z, y, f;

    /* Jaguar GPU: Tom walks the pool itself - the 68000 emits nothing. */
    if (r_voxwalk(ex, ey, ez))
        return;

    int x0 = cx - g_render_radius, x1 = cx + g_render_radius;
    int z0 = cz - g_render_radius, z1 = cz + g_render_radius;

    if (x0 < 0) x0 = 0;
    if (z0 < 0) z0 = 0;
    if (x1 >= WORLD_X) x1 = WORLD_X - 1;
    if (z1 >= WORLD_Z) z1 = WORLD_Z - 1;

    (void)y; (void)f;
    for (z = z0; z <= z1; z++)
        for (x = x0; x <= x1; x++) {
            /* skip columns well behind the camera (forward-hemisphere
             * cull): dot(column - camera, forward) in world units */
            int dxv = x - cx, dzv = z - cz;
            fix rx, rz, base_depth;
            uint32_t ci, s, e, k;
            if (dxv * cam_fwd_x + dzv * cam_fwd_z < -INT2FIX(2))
                continue;
            /* painter key: view-z of the column centre (one dot per
             * column, not per face) - ordering only, not graphics */
            rx = INT2FIX(x) + FIX_HALF - ex;
            rz = INT2FIX(z) + FIX_HALF - ez;
            base_depth = fmul(rx, cam_fwd_x) + fmul(rz, cam_fwd_z);
            if (base_depth < 0)
                base_depth = 0;
            /* stream this column's PRECOMPUTED exposed faces - no
             * neighbour walk, no shell scan; just back-face-cull + emit */
            ci = (uint32_t)(z * WORLD_X + x);
            s = world_active_cols()[ci];
            e = world_active_cols()[ci + 1];
            for (k = s; k < e; k++) {
                uint32_t rec = world_active_pool()[k];
                int yy = (int)((rec >> 19) & 31);
                int ff = (int)((rec >> 16) & 7);
                int w  = (int)((rec >> 24) & 0x7F);   /* run length (bit31=water) */
                if (w < 1) w = 1;
                if (face_faces_eye(x, yy, z, ff, ex, ey, ez))
                    emit_face(x, yy, z, ff, (uint16_t)rec, base_depth, w);
            }
        }
}
