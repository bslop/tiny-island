/*
 * game.c - the voxel game: player physics, look, block interaction, HUD.
 *
 * Pure portable fixed-point C shared by every platform. The world is a
 * 64x64x32 block array (core/world.c); each visible cube face is one
 * flat quad through the shared polygon renderer (core/render.c). The
 * 68000 never touches pixels - it queues faces and the raster backend
 * (Blitter on the Jaguar) fills them.
 */
#include "fixed.h"
#include "render.h"
#include "text.h"
#include "block.h"
#include "world.h"
#include "game.h"
#include "cry.h"

/* Sky/ground band + HUD white, converted to CRY once at init (game_init).
 * The whole framebuffer is CRY16 so the Blitter's Gouraud path is native. */
static uint16_t sky_cry, ground_cry, hud_white;
/* submerged view: a deep blue-green wash + animated caustic scanlines */
static uint16_t water_deep_cry, water_caustic_cry;
static int      g_underwater;

/* --- player / camera state ----------------------------------------- */

static fix  px, py, pz;          /* feet position (py = bottom of AABB) */
static fix  vel_y;
static uint8_t yaw;
static int  pitch;               /* horizon shear in pixels, +up        */
static int  on_ground;

/* view-feel: a walk-cycle head bob and a downward kick on hard landings,
 * both cosmetic and applied only to the render camera's eye height */
static uint8_t bob_phase;
static fix  bob_amp;             /* eases in while walking, out when still */
static fix  land_kick;           /* decays back to 0 after a landing      */

/* dynamic view distance ("LOD in time"): while the camera is moving we render
 * a tighter radius (far faces you can't focus on anyway) for a smoother frame
 * rate; standing still, it opens back up for the full vista. */
static int  move_timer;
static int  cur_radius = 8;       /* eased toward the target, no edge pop */
#define STILL_RADIUS 8
#define MOVE_RADIUS  4

/* survival: hit points, a red damage-flash timer, cached heart colors */
static int  health;
static int  damage_flash;
static int  spawn_invuln;        /* post-respawn i-frames (escape the cluster) */
static int  g_mode = GM_SURVIVAL;/* GM_BUILDER (creative) or GM_SURVIVAL */
static uint16_t heart_full, heart_half, heart_empty, hurt_tint;
/* HUD chrome: dark slot wells + a light hotbar frame */
static uint16_t hud_slot, hud_frame;
static uint16_t title_col;       /* TINY ISLAND logo gold */
static uint16_t sel_dim;         /* select screen: unlit dots/arrows */

static uint8_t held;             /* selected block type                 */
static unsigned prev_pad;
static uint32_t ticks;
static int  paused;

/* raycast target */
static int  tgt_hit;
static int  tgt_x, tgt_y, tgt_z;         /* solid cell aimed at         */
static int  place_x, place_y, place_z;   /* empty cell in front of it   */

/* body dimensions and motion, all 16.16 */
#define EYE_HEIGHT (FIX_ONE * 162 / 100)
#define HALF_W     (FIX_ONE * 3 / 10)
#define BODY_H     (FIX_ONE * 18 / 10)
#define MOVE_SPD   (FIX_ONE * 7 / 100)
#define TURN_SPD   2
#define PITCH_STEP 3
#define PITCH_MAX  96
#define GRAVITY    (FIX_ONE * 16 / 1000)
#define JUMP_VEL   (FIX_ONE * 23 / 100)
#define MAX_FALL   (FIX_ONE * 9 / 10)
#define MAX_HP     20
#define SAFE_FALL  (FIX_ONE * 38 / 100)  /* impact speed below this = no dmg */

/* reach raycast */
#define REACH_STEP (FIX_ONE / 16)
#define REACH_STEPS 96                   /* 6 blocks                    */

/* the blocks the player can place, cycled with OPTION */
static const uint8_t palette[] = {
    BLK_GRASS, BLK_DIRT, BLK_STONE, BLK_COBBLE, BLK_SAND,
    BLK_WOOD, BLK_LEAVES, BLK_PLANK, BLK_BRICK, BLK_GLASS,
    BLK_SNOW, BLK_GRAVEL, BLK_OBSIDIAN, BLK_GRANITE, BLK_MOSSY,
    BLK_WOOL_RED, BLK_WOOL_BLUE, BLK_WOOL_YEL, BLK_WOOL_WHITE,
    BLK_COAL, BLK_IRON, BLK_GOLD, BLK_DIAMOND, BLK_REDSTONE,
    BLK_STONEBRICK, BLK_CRAFT_TABLE, BLK_FURNACE
};
#define PALETTE_N ((int)(sizeof(palette) / sizeof(palette[0])))
static int pal_i;

/* survival inventory: how many of each block type the player is carrying.
 * Breaking a block drops it in; placing consumes it. Start empty - you mine
 * to build. */
static int16_t inv[BLK_COUNT];
#define STACK_MAX 999

/* what a broken block yields (grass->dirt, stone->cobble, some drop nothing) */
static uint8_t block_drop(uint8_t t)
{
    switch (t) {
    case BLK_GRASS:  return BLK_DIRT;
    case BLK_STONE:  return BLK_COBBLE;
    case BLK_LEAVES:
    case BLK_GLASS:
    case BLK_WATER:
    case BLK_AIR:    return BLK_AIR;      /* nothing */
    default:         return t;            /* drops itself */
    }
}

/* --- crafting: block recipes, opened with PAUSE (inventory screen) ------
 * a/an + optional b/bn ingredients -> outn of `out`. */
typedef struct { uint8_t a, an, b, bn, out, outn; } Recipe;
static const Recipe recipes[] = {
    { BLK_WOOD,   1, 0, 0, BLK_PLANK,       4 },   /* log -> planks    */
    { BLK_PLANK,  4, 0, 0, BLK_CRAFT_TABLE, 1 },   /* planks -> table  */
    { BLK_COBBLE, 4, 0, 0, BLK_STONEBRICK,  4 },   /* cobble -> bricks */
    { BLK_COBBLE, 6, 0, 0, BLK_FURNACE,     1 },   /* cobble -> furnace*/
    { BLK_SAND,   4, 0, 0, BLK_GLASS,       1 },   /* sand -> glass    */
};
#define NRECIPES ((int)(sizeof(recipes) / sizeof(recipes[0])))
static int craft_sel;

static int can_craft(const Recipe *r)
{
    if (inv[r->a] < r->an) return 0;
    if (r->b && inv[r->b] < r->bn) return 0;
    return 1;
}
static void do_craft(void)
{
    const Recipe *r = &recipes[craft_sel];
    if (!can_craft(r) || inv[r->out] > STACK_MAX - r->outn)
        return;
    inv[r->a] -= r->an;
    if (r->b) inv[r->b] -= r->bn;
    inv[r->out] += r->outn;
}

/* --- collision ----------------------------------------------------- */

/* does the player AABB centered at feet (x,y,z) hit any solid block? */
static int box_hits(fix x, fix y, fix z)
{
    int x0 = FIX2INT(x - HALF_W), x1 = FIX2INT(x + HALF_W);
    int y0 = FIX2INT(y),          y1 = FIX2INT(y + BODY_H - 1);
    int z0 = FIX2INT(z - HALF_W), z1 = FIX2INT(z + HALF_W);
    int ix, iy, iz;

    for (iy = y0; iy <= y1; iy++)
        for (iz = z0; iz <= z1; iz++)
            for (ix = x0; ix <= x1; ix++)
                if (block_solid(world_get(ix, iy, iz)))
                    return 1;
    return 0;
}

static int player_occupies(int cx, int cy, int cz)
{
    int x0 = FIX2INT(px - HALF_W), x1 = FIX2INT(px + HALF_W);
    int y0 = FIX2INT(py),          y1 = FIX2INT(py + BODY_H - 1);
    int z0 = FIX2INT(pz - HALF_W), z1 = FIX2INT(pz + HALF_W);
    return cx >= x0 && cx <= x1 && cy >= y0 && cy <= y1 &&
           cz >= z0 && cz <= z1;
}

/* --- look ray ------------------------------------------------------ */

/* view direction: unit horizontal from yaw, vertical from the pitch
 * shear (slope = pitch/FOCAL, FOCAL == 160) */
static void look_dir(fix *dx, fix *dy, fix *dz)
{
    *dx = fsin(yaw);
    *dz = -fcos(yaw);
    *dy = (fix)pitch * (FIX_ONE / 160);
}

static void raycast(void)
{
    fix dx, dy, dz;
    fix ox = px, oy = py + EYE_HEIGHT, oz = pz;
    fix sx, sy, sz, wx, wy, wz;
    int px_ = FIX2INT(ox), py_ = FIX2INT(oy), pz_ = FIX2INT(oz);
    int i;

    tgt_hit = 0;
    look_dir(&dx, &dy, &dz);
    sx = fmul(dx, REACH_STEP);
    sy = fmul(dy, REACH_STEP);
    sz = fmul(dz, REACH_STEP);
    wx = ox; wy = oy; wz = oz;

    for (i = 0; i < REACH_STEPS; i++) {
        int cx, cy, cz;
        wx += sx; wy += sy; wz += sz;
        cx = FIX2INT(wx); cy = FIX2INT(wy); cz = FIX2INT(wz);
        if (cx == px_ && cy == py_ && cz == pz_)
            continue;                    /* still in the same cell      */
        if (block_solid(world_get(cx, cy, cz))) {
            tgt_hit = 1;
            tgt_x = cx; tgt_y = cy; tgt_z = cz;
            place_x = px_; place_y = py_; place_z = pz_;  /* last empty */
            return;
        }
        px_ = cx; py_ = cy; pz_ = cz;    /* remember the last air cell  */
    }
}

/* --- survival ------------------------------------------------------ */

/* reset the player to a fresh spawn (used by game_init and on death) */
static void respawn(void)
{
    int sx, sz;
    world_find_spawn(&sx, &sz);
    px = INT2FIX(sx) + FIX_HALF;
    pz = INT2FIX(sz) + FIX_HALF;
    py = INT2FIX(world_surface(sx, sz));
    vel_y = 0;
    pitch = 0;
    health = MAX_HP;
    damage_flash = 10;               /* brief flash on (re)spawn */
    spawn_invuln = 90;               /* ~1.5s to flee the mobs (MOVE > MOB_SPD) */
}

static void hurt(int dmg)
{
    if (dmg <= 0 || health <= 0 || spawn_invuln > 0 || g_mode == GM_BUILDER)
        return;                      /* Builder mode is invincible */
    health -= dmg;
    damage_flash = 8;
    if (health <= 0) {               /* death -> instant respawn */
        health = 0;
        respawn();
    }
}

/* --- movement ------------------------------------------------------ */

static void move_and_collide(unsigned pad)
{
    fix fwd_x = fsin(yaw), fwd_z = -fcos(yaw);
    fix rgt_x = fcos(yaw), rgt_z = fsin(yaw);
    fix dx = 0, dz = 0;
    fix nx, nz, ny;

    if (pad & PAD_UP)   { dx += fmul(fwd_x, MOVE_SPD); dz += fmul(fwd_z, MOVE_SPD); }
    if (pad & PAD_DOWN) { dx -= fmul(fwd_x, MOVE_SPD); dz -= fmul(fwd_z, MOVE_SPD); }
    if (pad & PAD_STRAFE_R) { dx += fmul(rgt_x, MOVE_SPD); dz += fmul(rgt_z, MOVE_SPD); }
    if (pad & PAD_STRAFE_L) { dx -= fmul(rgt_x, MOVE_SPD); dz -= fmul(rgt_z, MOVE_SPD); }

    /* horizontal, one axis at a time so we slide along walls */
    nx = px + dx;
    if (!box_hits(nx, py, pz)) px = nx;
    nz = pz + dz;
    if (!box_hits(px, py, nz)) pz = nz;

    /* world border: clamp to the island so you can't walk off the edge into
     * the void (an invisible wall at the map bounds) */
    if (px < HALF_W)                          px = HALF_W;
    else if (px > INT2FIX(WORLD_X) - HALF_W)  px = INT2FIX(WORLD_X) - HALF_W;
    if (pz < HALF_W)                          pz = HALF_W;
    else if (pz > INT2FIX(WORLD_Z) - HALF_W)  pz = INT2FIX(WORLD_Z) - HALF_W;

    /* vertical: gravity, then resolve */
    vel_y -= GRAVITY;
    if (vel_y < -MAX_FALL) vel_y = -MAX_FALL;
    ny = py + vel_y;
    if (vel_y <= 0) {
        if (box_hits(px, ny, pz)) {
            fix impact = -vel_y;             /* landing speed */
            py = INT2FIX(FIX2INT(ny) + 1);   /* land on the cell top    */
            vel_y = 0;
            if (impact > FIX_ONE / 4) {      /* hard landing -> view kick */
                land_kick = impact;
                if (land_kick > FIX_ONE / 3) land_kick = FIX_ONE / 3;
            }
            if (impact > SAFE_FALL)          /* fall damage (may respawn) */
                hurt((int)(((impact - SAFE_FALL) * 40) >> 16));
        } else {
            py = ny;
        }
    } else {
        if (box_hits(px, ny, pz))
            vel_y = 0;                       /* bonk head, no rise      */
        else
            py = ny;
    }

    on_ground = box_hits(px, py - FIX_ONE / 8, pz);
    if (on_ground && vel_y <= 0 && (pad & PAD_A))
        vel_y = JUMP_VEL;

    /* view-bob: advance + ease the walk cycle while moving on the ground */
    if (on_ground && (dx || dz)) {
        bob_phase += 11;
        bob_amp += FIX_ONE / 200;
        if (bob_amp > FIX_ONE / 20) bob_amp = FIX_ONE / 20;
    } else if (bob_amp > 0) {
        bob_amp -= FIX_ONE / 120;
        if (bob_amp < 0) bob_amp = 0;
    }
    if (land_kick > 0) {                     /* decay the landing kick   */
        land_kick -= (land_kick >> 3) + FIX_ONE / 400;
        if (land_kick < 0) land_kick = 0;
    }
}

/* --- day/night sky cycle ------------------------------------------- */
/* The sky + ground-haze bands cycle through a day. Colors are authored as
 * RGB keyframes, interpolated and converted to CRY once at init into a
 * lookup ring; game_render just indexes it by tick. FREE on Tom - the band
 * colors already ride the GPU param block, no kernel change. (Darkening the
 * terrain itself at night is a later milestone - it needs a kernel ambient
 * term and there are only ~4 free SRAM bytes.) */
#define SKY_STEPS      48
#define DAY_TICKS      1536            /* one full cycle (~3 min at 8 fps)  */
#define DAY_START_STEP 18              /* spawn in daylight, not midnight   */
static uint16_t sky_cycle[SKY_STEPS], gnd_cycle[SKY_STEPS];

static const struct {
    int p;                              /* cycle phase, 0..256               */
    uint8_t sr, sg, sb, gr, gg, gb;     /* sky RGB, then ground-haze RGB     */
} sky_keys[] = {
    {   0,  14, 18, 46,  18, 24, 22 },  /* midnight  */
    {  58,  34, 34, 74,  30, 34, 30 },  /* pre-dawn  */
    {  70, 234,152,120,  98, 94, 74 },  /* sunrise   */
    {  90, 122,172,236,  96,132, 92 },  /* morning   */
    { 168, 122,172,236,  96,132, 92 },  /* afternoon */
    { 188, 240,132, 82, 104, 88, 66 },  /* sunset    */
    { 208,  64, 52, 92,  42, 44, 38 },  /* dusk      */
    { 256,  14, 18, 46,  18, 24, 22 },  /* midnight (wrap) */
};

static void build_sky_cycle(void)
{
    int i;
    uint32_t prev_s = 0xffffffffu, prev_g = 0xffffffffu; /* rgb_to_cry memo */
    for (i = 0; i < SKY_STEPS; i++) {
        int p = i * 256 / SKY_STEPS, k = 0, span, t;
        int sr, sg, sb, gr, gg, gb;
        uint32_t ks, kg;
        while (sky_keys[k + 1].p < p) k++;
        span = sky_keys[k + 1].p - sky_keys[k].p;
        if (span < 1) span = 1;
        t = (p - sky_keys[k].p) * 256 / span;      /* 0..256 within segment */
#define KLERP(fld) (sky_keys[k].fld + (((int)sky_keys[k+1].fld - sky_keys[k].fld) * t >> 8))
        sr = KLERP(sr); sg = KLERP(sg); sb = KLERP(sb);
        gr = KLERP(gr); gg = KLERP(gg); gb = KLERP(gb);
#undef KLERP
        /* flat stretches (e.g. all afternoon) lerp to identical colors -
         * reuse the previous step's conversion instead of 2 more 256-way
         * searches (each is ~0.1 s of 68000 boot time) */
        ks = ((uint32_t)sr << 16) | ((uint32_t)sg << 8) | (uint32_t)sb;
        kg = ((uint32_t)gr << 16) | ((uint32_t)gg << 8) | (uint32_t)gb;
        if (i > 0 && ks == prev_s && kg == prev_g) {
            sky_cycle[i] = sky_cycle[i - 1];
            gnd_cycle[i] = gnd_cycle[i - 1];
            continue;
        }
        prev_s = ks; prev_g = kg;
        sky_cycle[i] = rgb_to_cry((uint8_t)sr, (uint8_t)sg, (uint8_t)sb);
        gnd_cycle[i] = rgb_to_cry((uint8_t)gr, (uint8_t)gg, (uint8_t)gb);
    }
}

/* --- mobs: wandering creepers, drawn as depth-scaled billboards ------
 * The Stage-2 GPU path draws only the static world pool, so entities are
 * projected on the 68000 (r_project) and drawn as screen-space sprites AFTER
 * gpu_sync (on top of Tom's finished world), like the HUD. No kernel work. */

#define MAX_MOBS   6
#define MOB_SPD    (FIX_ONE * 55 / 1000)   /* a touch slower than the player */
#define MOB_AGGRO  12                    /* chase range, blocks */
typedef struct {
    fix     x, y, z;      /* feet position (y snaps to the surface) */
    uint8_t yaw;          /* wander heading                         */
    uint8_t alive;
    int8_t  hp;
    int16_t wander;       /* ticks until the next heading change    */
    int16_t hurt_cd;      /* cooldown between hits on the player     */
} Mob;
static Mob mobs[MAX_MOBS];
static uint16_t creeper_body, creeper_head, creeper_face;

static uint32_t mob_rng = 0x9E3779B9u;
static uint32_t mrand(void)
{
    mob_rng = mob_rng * 1664525u + 1013904223u;
    return mob_rng >> 8;
}

static void mob_place(Mob *m, int bx, int bz)
{
    if (bx < 1) bx = 1; if (bx > WORLD_X - 2) bx = WORLD_X - 2;
    if (bz < 1) bz = 1; if (bz > WORLD_Z - 2) bz = WORLD_Z - 2;
    m->x = INT2FIX(bx) + FIX_HALF;
    m->z = INT2FIX(bz) + FIX_HALF;
    m->y = INT2FIX(world_surface(bx, bz));
    m->yaw = (uint8_t)mrand();
    m->alive = 1;
    m->hp = 4;
    m->wander = 20 + (int)(mrand() % 60);
    m->hurt_cd = 0;
}

static void mob_spawn(void)
{
    int i, cx = FIX2INT(px), cz = FIX2INT(pz);
    for (i = 0; i < MAX_MOBS; i++)
        mob_place(&mobs[i], cx + (int)(mrand() % 24) - 12,
                            cz + (int)(mrand() % 24) - 12);
}

static void mob_update(void)
{
    int i;
    for (i = 0; i < MAX_MOBS; i++) {
        Mob *m = &mobs[i];
        fix dx, dz, dist2, stepx, stepz;
        int cs, gs, nbx, nbz;
        if (!m->alive) continue;
        dx = px - m->x; dz = pz - m->z;
        dist2 = fmul(dx, dx) + fmul(dz, dz);
        if (dist2 < INT2FIX(MOB_AGGRO * MOB_AGGRO)) {
            /* chase: step toward the player (Manhattan-normalized) */
            fix md = (dx < 0 ? -dx : dx) + (dz < 0 ? -dz : dz);
            if (md < FIX_ONE / 8) md = FIX_ONE / 8;
            stepx = fmul(MOB_SPD, fmul(dx, frecip(md)));
            stepz = fmul(MOB_SPD, fmul(dz, frecip(md)));
        } else {
            if (--m->wander <= 0) {
                m->yaw = (uint8_t)mrand();
                m->wander = 20 + (int)(mrand() % 60);
            }
            stepx =  fmul(fsin(m->yaw), MOB_SPD);
            stepz = -fmul(fcos(m->yaw), MOB_SPD);
        }
        /* refuse to climb walls taller than one block or leave the map */
        cs  = world_surface(FIX2INT(m->x), FIX2INT(m->z));
        nbx = FIX2INT(m->x + stepx); nbz = FIX2INT(m->z + stepz);
        gs  = world_surface(nbx, nbz);
        if (gs - cs <= 1 && nbx >= 1 && nbx < WORLD_X - 1 &&
                            nbz >= 1 && nbz < WORLD_Z - 1) {
            m->x += stepx; m->z += stepz;
        } else {
            m->wander = 0;
        }
        m->y = INT2FIX(world_surface(FIX2INT(m->x), FIX2INT(m->z)));
        if (m->hurt_cd > 0) m->hurt_cd--;
        {   /* melee only if we're actually next to it - NOT through terrain
             * (mobs snap to the surface; guard the vertical gap too, or a
             * surface mob would hit the player standing in a cave below) */
            fix dyv = py - m->y;
            if (dyv < 0) dyv = -dyv;
            if (dist2 < INT2FIX(2) && dyv < INT2FIX(3) && m->hurt_cd == 0) {
                hurt(2);
                m->hurt_cd = 45;
            }
        }
    }
}

/* B in a mob's direction hits it instead of breaking a block */
static int mob_attack(void)
{
    int i, best = -1;
    fix bestd = INT2FIX(5 * 5);            /* reach ~5 blocks */
    fix fx = fsin(yaw), fz = -fcos(yaw);
    for (i = 0; i < MAX_MOBS; i++) {
        fix dx, dz, dist2, dot;
        fix dyv;
        if (!mobs[i].alive) continue;
        dyv = mobs[i].y - py; if (dyv < 0) dyv = -dyv;
        if (dyv > INT2FIX(4)) continue;                /* not at our level */
        dx = mobs[i].x - px; dz = mobs[i].z - pz;
        dist2 = fmul(dx, dx) + fmul(dz, dz);
        if (dist2 >= bestd) continue;
        dot = fmul(dx, fx) + fmul(dz, fz);
        if (dot <= 0) continue;                        /* behind us */
        if (fmul(dot, dot) < fmul(dist2, FIX_ONE * 7 / 10)) continue; /* out of cone */
        bestd = dist2; best = i;
    }
    if (best < 0) return 0;
    mobs[best].hp -= 2;
    if (mobs[best].hp <= 0) mobs[best].alive = 0;
    return 1;
}

static void draw_creeper(int cx, int syt, int syb)
{
    int h = syb - syt, w, L, R, hb;
    if (h > 240) h = 240;
    w = h * 6 / 10; if (w < 2) w = 2;
    L = cx - w / 2; R = cx + w / 2;
    hb = syt + h / 3;                       /* head bottom */
    r_rect_screen(INT2FIX(L), INT2FIX(hb), INT2FIX(R), INT2FIX(syb),
                  creeper_body, 0);         /* body */
    r_rect_screen(INT2FIX(L), INT2FIX(syt), INT2FIX(R), INT2FIX(hb),
                  creeper_head, 0);         /* head */
    if (h >= 18) {                          /* the iconic face, up close */
        int ew = w / 4, eh = h / 8, ey = syt + h / 9;
        int lex = cx - w / 3, rex = cx + w / 3 - ew;
        r_rect_screen(INT2FIX(lex), INT2FIX(ey), INT2FIX(lex + ew),
                      INT2FIX(ey + eh), creeper_face, 0);
        r_rect_screen(INT2FIX(rex), INT2FIX(ey), INT2FIX(rex + ew),
                      INT2FIX(ey + eh), creeper_face, 0);
        r_rect_screen(INT2FIX(cx - ew / 2), INT2FIX(ey + eh),
                      INT2FIX(cx + ew / 2), INT2FIX(hb), creeper_face, 0);
    }
}

/* draw all visible mobs over the finished world (call AFTER gpu_sync) */
void game_mobs(uint16_t *fb)
{
    fix eye = py + EYE_HEIGHT + fmul(fsin(bob_phase), bob_amp) - land_kick;
    int vsx[MAX_MOBS], vyt[MAX_MOBS], vyb[MAX_MOBS], nv = 0;
    fix vd[MAX_MOBS];
    int i, j;

    r_begin(fb);
    r_set_camera(px, eye, pz, yaw);        /* the game camera Tom used */
    r_set_pitch(pitch);
    for (i = 0; i < MAX_MOBS; i++) {
        int sxt, syt, sxb, syb; fix d;
        if (!mobs[i].alive) continue;
        if (!r_project(mobs[i].x, mobs[i].y + INT2FIX(2), mobs[i].z, &sxt, &syt, &d))
            continue;
        if (!r_project(mobs[i].x, mobs[i].y, mobs[i].z, &sxb, &syb, 0))
            continue;
        if (syb - syt < 2) continue;
        for (j = nv; j > 0 && vd[j - 1] < d; j--) {    /* insertion: far first */
            vd[j] = vd[j-1]; vsx[j] = vsx[j-1]; vyt[j] = vyt[j-1]; vyb[j] = vyb[j-1];
        }
        vd[j] = d; vsx[j] = sxt; vyt[j] = syt; vyb[j] = syb; nv++;
    }
    r_set_camera(0, 0, 0, 0);              /* screen-space for the sprites */
    r_set_pitch(0);
    for (i = 0; i < nv; i++)
        draw_creeper(vsx[i], vyt[i], vyb[i]);
    r_flush();
}

/* --- init ---------------------------------------------------------- */

/* what world type the block array currently holds, and whether it has
 * been edited since gen - lets game_start_selected REUSE the boot
 * backdrop world instead of paying the full gen+mesh a second time */
static int cur_world_type = -1;
static int world_edited;

/* player/mode state entry into an ALREADY-BUILT world (fresh boot gen or
 * the reuse path) - everything game_init does after world_gen */
/* --- missions -------------------------------------------------------------
 * Single Player - Mission: pick a mission, play the chosen world with a
 * tracked objective (game_hud shows progress; MISSION COMPLETE on success).
 * Objectives read existing game state (inventory, a placed-block counter,
 * the day/night tick), so tracking is a few lines in game_tick. */
enum { OBJ_GATHER, OBJ_PLACE, OBJ_SURVIVE };
typedef struct {
    const char *name;       /* menu title              */
    const char *desc;       /* objective line          */
    uint8_t world;          /* WT_*                    */
    uint8_t mode;           /* GM_* (survival mostly)  */
    uint8_t obj;            /* OBJ_*                   */
    uint8_t blk;            /* target block (GATHER)   */
    int16_t target;         /* count, or nights        */
} Mission;
static const Mission missions[] = {
    { "TIMBER",     "MINE 8 WOOD",       WT_GREEN, GM_SURVIVAL, OBJ_GATHER,  BLK_WOOD,    8 },
    { "PROSPECTOR", "FIND A DIAMOND",    WT_CAVES, GM_SURVIVAL, OBJ_GATHER,  BLK_DIAMOND, 1 },
    { "HOMESTEAD",  "PLACE 20 BLOCKS",   WT_GREEN, GM_SURVIVAL, OBJ_PLACE,   0,          20 },
    { "NIGHT WATCH","SURVIVE THE NIGHT", WT_GREEN, GM_SURVIVAL, OBJ_SURVIVE, 0,           1 },
};
#define NMISSIONS ((int)(sizeof(missions) / sizeof(missions[0])))

static int g_mission = -1;     /* -1 = freeform; else index into missions[]  */
static int mission_prog;       /* objective progress (gathered/placed count) */
static int mission_done;       /* 1 once the objective is met                */
static int mission_ret_timer;  /* ticks the COMPLETE banner shows, then return */
static int ret_requested;      /* 1 -> platform should return to the menu    */
#define MISSION_BANNER_TICKS 150   /* ~2.5 s of MISSION COMPLETE before return */

/* Progression saved per slot: bit m of slot_missions[s] = mission m done in
 * slot s. cur_slot is the active save slot chosen at the slot-select menu. */
static uint8_t slot_missions[3];
static int cur_slot;
static int progress_dirty;     /* set on a completion; platform saves + clears */

int game_mission(void) { return g_mission; }
int game_return_requested(void) { return ret_requested; }

/* progress blob for the platform save layer (jaguar/save.c). Kept tiny. */
void *game_progress_data(void) { return slot_missions; }
int   game_progress_size(void) { return (int)sizeof(slot_missions); }
/* read-and-clear: platform polls this in the game loop to persist on change */
int   game_progress_dirty(void) { int d = progress_dirty; progress_dirty = 0; return d; }

static void enter_world(int game_mode)
{
    int sx, sz;

    g_mode = game_mode;
    world_progress(WP_SPAWN, 0, 1);
    world_find_spawn(&sx, &sz);

    px = INT2FIX(sx) + FIX_HALF;
    pz = INT2FIX(sz) + FIX_HALF;
    py = INT2FIX(world_surface(sx, sz));
    vel_y = 0;
    yaw = 0;
    pitch = 0;
    held = palette[0];
    pal_i = 0;
    prev_pad = ~0u;          /* suppress first-frame edges from buttons still
                              * held at start (e.g. PAUSE used to leave the
                              * title would otherwise open the crafting menu) */
    ticks = 0;
    paused = 0;
    on_ground = 1;
    health = MAX_HP;
    damage_flash = 0;
    {   /* Creepers are OFF in Freeform (user request 2026-07-07), but a
         * SURVIVE mission re-enables them - that is the challenge. */
        int i;
        for (i = 0; i < MAX_MOBS; i++) mobs[i].alive = 0;
        if (g_mission >= 0 && missions[g_mission].obj == OBJ_SURVIVE)
            mob_spawn();
    }
    mission_prog = 0;                 /* fresh objective progress */
    mission_done = 0;
    mission_ret_timer = 0;
    ret_requested = 0;
    world_progress(WP_DONE, 0, 1);

#ifdef TESTCUBE
    /* diagnostic: a 3-tall pillar just ahead (north) and to the right, so
     * the player should see its SOUTH + WEST + TOP faces (3 faces). If the
     * GPU shows only one face, the winding/backface cull is dropping the
     * others. Camera tilted down a touch to expose the top. */
    {
        int gy = world_surface(sx, sz), y;   /* the PLAYER's surface */
        int tx = sx + 1, tz = sz - 2;         /* 2 ahead, 1 to the right */
        for (y = 0; y < 3; y++)
            world_place(tx, gy + 1 + y, tz, BLK_BRICK);  /* floating at eye level */
        world_edited = 1;
        pitch = 0;
    }
#endif
}

void game_init(int world_type, int game_mode)
{
    world_progress(WP_PALETTE, 0, 1);
    block_init();
    build_sky_cycle();
    hud_white   = rgb_to_cry(255, 255, 255);
    heart_full  = rgb_to_cry(216,  48,  48);
    heart_half  = rgb_to_cry(202,  98,  98);
    heart_empty = rgb_to_cry( 58,  26,  26);
    hurt_tint   = rgb_to_cry(190,  32,  28);   /* damage vignette */
    hud_slot    = rgb_to_cry( 46,  46,  52);   /* dark slot well   */
    hud_frame   = rgb_to_cry(134, 134, 140);   /* light hotbar frame */
    title_col   = rgb_to_cry(242, 212,  76);   /* TINY ISLAND gold */
    sel_dim     = rgb_to_cry( 96,  96, 104);   /* unlit select dots */
    creeper_body = rgb_to_cry( 78, 148,  62);   /* creeper green    */
    creeper_head = rgb_to_cry( 62, 122,  50);   /* darker crown     */
    creeper_face = rgb_to_cry( 22,  32,  22);   /* near-black face   */
    water_deep_cry    = rgb_to_cry( 74, 150, 224);  /* bright caustic ripple */
    water_caustic_cry = rgb_to_cry( 24,  86, 224);  /* vivid blue tint line  */
    world_gen(19779u, world_type);   /* fixed island seed */
    cur_world_type = world_type;
    world_edited = 0;
    enter_world(game_mode);
}

/* --- tick ---------------------------------------------------------- */

void game_tick(unsigned pad)
{
    unsigned edge = pad & ~prev_pad;
    prev_pad = pad;

    if (edge & PAD_PAUSE)
        paused = !paused;
    if (paused) {                        /* crafting / inventory screen */
        if (edge & PAD_UP)   craft_sel = (craft_sel + NRECIPES - 1) % NRECIPES;
        if (edge & PAD_DOWN) craft_sel = (craft_sel + 1) % NRECIPES;
        if (edge & (PAD_C | PAD_A)) do_craft();
        ticks++;
        return;
    }

    /* look */
    if (pad & PAD_LEFT)  yaw -= TURN_SPD;
    if (pad & PAD_RIGHT) yaw += TURN_SPD;
    if (pad & PAD_LOOK_UP)   pitch += PITCH_STEP;
    if (pad & PAD_LOOK_DOWN) pitch -= PITCH_STEP;
    if (pitch >  PITCH_MAX) pitch =  PITCH_MAX;
    if (pitch < -PITCH_MAX) pitch = -PITCH_MAX;

    move_and_collide(pad);
    raycast();

    /* cycle held block */
    if (edge & PAD_OPTION) {
        pal_i = (pal_i + 1) % PALETTE_N;
        held = palette[pal_i];
    }
    /* B: swing at a mob in front, else mine the aimed block (drop -> inv) */
    if (edge & PAD_B) {
        if (!mob_attack() && tgt_hit) {
            uint8_t drop = block_drop(world_get(tgt_x, tgt_y, tgt_z));
            world_break(tgt_x, tgt_y, tgt_z);
            world_edited = 1;
            if (drop != BLK_AIR && inv[drop] < STACK_MAX)
                inv[drop]++;
            if (g_mission >= 0 && missions[g_mission].obj == OBJ_GATHER &&
                drop == missions[g_mission].blk)
                mission_prog++;                  /* mined a target block */
        }
    }
    /* place: Builder has infinite blocks; Survival needs one in inventory and
     * consumes it. Only into empty space not occupied by the player. */
    if ((edge & PAD_C) && tgt_hit &&
        (g_mode == GM_BUILDER || inv[held] > 0) &&
        world_get(place_x, place_y, place_z) == BLK_AIR &&
        !player_occupies(place_x, place_y, place_z)) {
        world_place(place_x, place_y, place_z, held);
        world_edited = 1;
        if (g_mode == GM_SURVIVAL) inv[held]--;
        if (g_mission >= 0 && missions[g_mission].obj == OBJ_PLACE)
            mission_prog++;                      /* placed a block */
    }

    /* mission objective check (once complete it stays complete) */
    if (g_mission >= 0 && !mission_done) {
        const Mission *m = &missions[g_mission];
        int met = (m->obj == OBJ_SURVIVE)
                ? (ticks >= (uint32_t)m->target * DAY_TICKS)
                : (mission_prog >= m->target);
        if (met) {
            mission_done = 1;
            if (cur_slot >= 0 && cur_slot < 3) {          /* record + persist  */
                slot_missions[cur_slot] |= (uint8_t)(1u << g_mission);
                progress_dirty = 1;
            }
        }
    }
    /* after the COMPLETE banner has shown a beat, ask to return to the menu */
    if (mission_done && !ret_requested) {
        if (++mission_ret_timer >= MISSION_BANNER_TICKS)
            ret_requested = 1;
    }

    mob_update();                        /* wander / chase / melee */
    if (damage_flash > 0)
        damage_flash--;
    if (spawn_invuln > 0)
        spawn_invuln--;
    /* any view-changing input holds the tighter "moving" radius for a bit */
    if (pad & (PAD_UP | PAD_DOWN | PAD_STRAFE_L | PAD_STRAFE_R |
               PAD_LEFT | PAD_RIGHT | PAD_LOOK_UP | PAD_LOOK_DOWN))
        move_timer = 18;
    else if (move_timer > 0)
        move_timer--;
    ticks++;
}

/* --- render -------------------------------------------------------- */

/* sky_cry / ground_cry are authored at the top and set in game_init. The
 * band under the horizon fills the gap past the render radius; a hazy
 * grass-green keeps the cutoff from reading as a hard edge. */

/* draw a small unsigned number; returns its pixel width (scale 1) */
static int hud_num(int x, int y, int n, uint16_t c)
{
    char b[6], rev[6];
    int len = 0, j;
    if (n < 0) n = 0;
    do { rev[len++] = (char)('0' + n % 10); n /= 10; } while (n && len < 5);
    for (j = 0; j < len; j++) b[j] = rev[len - 1 - j];
    b[len] = 0;
    text_draw(x, y, 1, b, c, 0);
    return text_width(b, 1);
}

/* one recipe row of the crafting screen: [in]xN  >  [out]xM */
static void craft_row(int x, int y, const Recipe *r, uint16_t ink)
{
    x += 2;
    r_rect_screen(INT2FIX(x), INT2FIX(y), INT2FIX(x + 16), INT2FIX(y + 16),
                  block_face_color[r->a][FACE_TOP], 0);
    x += 20;
    x += hud_num(x, y + 5, r->an, ink) + 6;
    if (r->b) {                          /* second ingredient */
        text_draw(x, y + 5, 1, "+", ink, 0); x += 8;
        r_rect_screen(INT2FIX(x), INT2FIX(y), INT2FIX(x + 16), INT2FIX(y + 16),
                      block_face_color[r->b][FACE_TOP], 0);
        x += 20;
        x += hud_num(x, y + 5, r->bn, ink) + 6;
    }
    r_rect_screen(INT2FIX(x), INT2FIX(y + 7), INT2FIX(x + 12), INT2FIX(y + 9),
                  ink, 0);               /* arrow shaft -> */
    x += 18;
    r_rect_screen(INT2FIX(x), INT2FIX(y), INT2FIX(x + 16), INT2FIX(y + 16),
                  block_face_color[r->out][FACE_TOP], 0);
    x += 20;
    hud_num(x, y + 5, r->outn, ink);
}

void game_hud(uint16_t *fb)
{
    int cxp = RENDER_W / 2, cyp = RENDER_H / 2;

    (void)fb;
    r_begin(fb);                         /* reset the poly queue        */
    r_set_camera(0, 0, 0, 0);
    r_set_pitch(0);

    /* underwater: a 50%-coverage blue tint via alternating scanlines (no alpha
     * on the Blitter, so this is the cheap "translucent wash" - every other row
     * is water-blue, the terrain shows through the gaps), plus a few brighter
     * caustic bands drifting down. Reads as a submerged blue murk. */
    if (g_underwater) {
        int y, off = (int)(ticks & 1);
        for (y = off; y < RENDER_H; y += 2)
            r_rect_screen(0, INT2FIX(y), INT2FIX(RENDER_W), INT2FIX(y + 1),
                          water_caustic_cry, 0);
        for (y = (int)(ticks % 20); y < RENDER_H; y += 20)   /* bright ripples */
            r_rect_screen(0, INT2FIX(y), INT2FIX(RENDER_W), INT2FIX(y + 1),
                          water_deep_cry, 0);
    }

    /* crosshair */
    r_rect_screen(INT2FIX(cxp - 5), INT2FIX(cyp - 1),
                  INT2FIX(cxp + 5), INT2FIX(cyp + 1), hud_white, 0);
    r_rect_screen(INT2FIX(cxp - 1), INT2FIX(cyp - 5),
                  INT2FIX(cxp + 1), INT2FIX(cyp + 5), hud_white, 0);

    /* Mission objective banner + progress (Mission mode only) */
    if (g_mission >= 0) {
        const Mission *m = &missions[g_mission];
        int x = 6;
        text_draw(x, 6, 1, m->desc, hud_white, 0);
        if (m->obj == OBJ_SURVIVE) {              /* time-through-the-night % */
            uint32_t pct = ticks * 100u / ((uint32_t)m->target * DAY_TICKS);
            if (pct > 100) pct = 100;
            x += hud_num(x, 16, (int)pct, title_col);
            text_draw(x, 16, 1, "%", title_col, 0);
        } else {                                  /* count / target */
            x += hud_num(x, 16, mission_prog, title_col) + 3;
            text_draw(x, 16, 1, "/", hud_white, 0);
            x += text_width("/", 1) + 3;
            hud_num(x, 16, m->target, hud_white);
        }
        if (mission_done) {
            int tw = text_width("MISSION COMPLETE", 2);
            text_draw((RENDER_W - tw) / 2, cyp - 40, 2,
                      "MISSION COMPLETE", title_col, 0);
        }
    }

    /* damage vignette: red screen edges briefly after taking a hit */
    if (damage_flash > 0) {
        r_rect_screen(0, 0, INT2FIX(RENDER_W), INT2FIX(4), hurt_tint, 0);
        r_rect_screen(0, INT2FIX(RENDER_H - 4),
                      INT2FIX(RENDER_W), INT2FIX(RENDER_H), hurt_tint, 0);
        r_rect_screen(0, 0, INT2FIX(4), INT2FIX(RENDER_H), hurt_tint, 0);
        r_rect_screen(INT2FIX(RENDER_W - 4), 0,
                      INT2FIX(RENDER_W), INT2FIX(RENDER_H), hurt_tint, 0);
    }

    /* --- hotbar: 9 wells, the held block centred and highlighted. The row
     *     is a sliding window over the palette so every block is reachable. */
    {
        const int NS = 9, SW = 20, PIT = 22;
        int i, x0 = (RENDER_W - NS * PIT) / 2, hy = RENDER_H - 26;
        r_rect_screen(INT2FIX(x0 - 3), INT2FIX(hy - 3),
                      INT2FIX(x0 + NS * PIT + 1), INT2FIX(hy + SW + 3),
                      hud_frame, 0);
        for (i = 0; i < NS; i++) {
            int b  = palette[(pal_i + i - 4 + PALETTE_N * 2) % PALETTE_N];
            int sx = x0 + i * PIT;
            if (i == 4)                      /* selection cursor */
                r_rect_screen(INT2FIX(sx - 2), INT2FIX(hy - 2),
                              INT2FIX(sx + SW + 2), INT2FIX(hy + SW + 2),
                              hud_white, 0);
            r_rect_screen(INT2FIX(sx), INT2FIX(hy),
                          INT2FIX(sx + SW), INT2FIX(hy + SW), hud_slot, 0);
            r_rect_screen(INT2FIX(sx + 2), INT2FIX(hy + 2),
                          INT2FIX(sx + SW - 2), INT2FIX(hy + SW - 2),
                          block_face_color[b][FACE_TOP], 0);
            if (inv[b] > 0) {            /* stack count, bottom-right of slot */
                char cbuf[5];
                int c = inv[b], len = 0, j;
                char rev[5];
                do { rev[len++] = (char)('0' + c % 10); c /= 10; }
                while (c && len < 4);
                for (j = 0; j < len; j++) cbuf[j] = rev[len - 1 - j];
                cbuf[len] = 0;
                text_draw(sx + SW - 1 - text_width(cbuf, 1), hy + SW - 8, 1,
                          cbuf, hud_white, 0);
            }
        }
    }

    /* --- hearts, a row just above the hotbar (each heart = 2 HP). Builder
     *     mode is invincible, so it shows no health bar. --- */
    if (g_mode == GM_SURVIVAL) {
        int i, hy = RENDER_H - 38, x0 = (RENDER_W - 9 * 22) / 2;
        for (i = 0; i < 10; i++) {
            int hp = health - i * 2;
            uint16_t hc = hp >= 2 ? heart_full
                        : hp == 1 ? heart_half : heart_empty;
            int hx = x0 + i * 9;
            r_rect_screen(INT2FIX(hx), INT2FIX(hy),
                          INT2FIX(hx + 7), INT2FIX(hy + 7), hc, 0);
        }
    }

    if (paused) {                            /* crafting / inventory screen */
        int i, x0 = 30, y0 = 24, w = RENDER_W - 60;
        int ph = 30 + NRECIPES * 26 + 14;
        r_rect_screen(INT2FIX(x0), INT2FIX(y0), INT2FIX(x0 + w),
                      INT2FIX(y0 + ph), hud_slot, 0);
        r_rect_screen(INT2FIX(x0), INT2FIX(y0), INT2FIX(x0 + w),
                      INT2FIX(y0 + 2), hud_frame, 0);
        text_draw(x0 + w / 2 - text_width("CRAFTING", 2) / 2, y0 + 6, 2,
                  "CRAFTING", hud_white, 0);
        for (i = 0; i < NRECIPES; i++) {
            const Recipe *r = &recipes[i];
            int ry = y0 + 30 + i * 26;
            uint16_t ink = can_craft(r) ? hud_white : heart_empty;
            if (i == craft_sel)
                r_rect_screen(INT2FIX(x0 + 4), INT2FIX(ry - 3),
                              INT2FIX(x0 + w - 4), INT2FIX(ry + 19), hud_frame, 0);
            craft_row(x0 + 12, ry, r, ink);
        }
        text_draw(x0 + 12, y0 + 30 + NRECIPES * 26, 1,
                  "UP/DN PICK   A CRAFT   PAUSE CLOSE", hud_white, 0);
    }

    /* per-frame blink bar (top-right), toggled every rendered frame so a
     * timed capture clip yields the real hardware framerate: transitions
     * per second == frames per second. Drawn by the 68000 via the CPU span
     * path (span_c) like the rest of the HUD - cost rounds to 0 (geom_vbl=0). */
    {
        static uint32_t rframe;
        uint16_t bc = (rframe++ & 1) ? hud_white : JRGB8(0, 0, 0);
        r_rect_screen(INT2FIX(RENDER_W - 16), INT2FIX(2),
                      INT2FIX(RENDER_W - 2), INT2FIX(16), bc, 0);
    }

    r_flush();
}

void game_render(uint16_t *fb)
{
    int hy = RENDER_H / 2 + pitch;       /* horizon after the shear     */
    int idx = (int)((ticks / (DAY_TICKS / SKY_STEPS) + DAY_START_STEP)
                    % SKY_STEPS);        /* point in the day/night cycle */
    fix eye = py + EYE_HEIGHT + fmul(fsin(bob_phase), bob_amp) - land_kick;
    int under = (world_get(FIX2INT(px), FIX2INT(eye), FIX2INT(pz)) == BLK_WATER);

    world_set_surface_pool(0);           /* gameplay needs the full pool     */
    world_water_animate(ticks);          /* ripple the lake before rendering */

    sky_cry    = sky_cycle[idx];
    ground_cry = gnd_cycle[idx];
    /* LOD in time: tight radius while moving (smooth fps), wide when still.
     * Ease one step/frame toward the target so the far edge doesn't pop.
     * Underwater the view is murky, so the radius closes right down. */
    {
        int target = move_timer > 0 ? MOVE_RADIUS : STILL_RADIUS;
        if (under) target = 4;
        if (cur_radius < target)      cur_radius++;
        else if (cur_radius > target) cur_radius--;
        world_set_radius(cur_radius);
    }
    g_underwater = under;                /* game_hud adds the caustic overlay */
    if (under) {                         /* one deep blue-green band fills all */
        sky_cry = ground_cry = water_deep_cry;
        hy = 0;
    }

    r_begin(fb);

    /* sky above the horizon, ground haze below - fills the gaps the
     * voxel faces do not cover */
    if (hy > 0)
        r_hband(0, hy, sky_cry);
    if (hy < RENDER_H)
        r_hband(hy, RENDER_H, ground_cry);

    r_set_camera(px, eye, pz, yaw);
    r_set_pitch(pitch);
    world_render(px, eye, pz);
    r_flush();
    /* NOTE: the HUD is drawn by game_hud(), called AFTER gpu_sync() by the
     * platform loop, so it lands on top of Tom's finished world instead of
     * being overwritten by the async GPU render. */
}

/* --- title: ATTRACT vista -> SLOT SELECT -> MODE MENU (Freeform / Mission)
 *     -> either the Freeform world select or the Mission select -> play. -- */
#define NSLOTS 3
static const char *const world_names[WT_COUNT] = { "GREEN", "SNOWY", "CAVES", "RANDOM" };
static const char *const mode_names[2]  = { "BUILDER", "SURVIVAL" };
static const char *const menu_names[2]  = { "FREEFORM", "MISSION" };
static int sel_world = WT_RANDOM, sel_mode = GM_SURVIVAL, sel_row;
static int sel_menu;                         /* 0 = Freeform, 1 = Mission   */
static int sel_mission;                      /* highlighted mission index   */
static int sel_slot;                         /* highlighted save slot       */
/* title_state: 0 attract, 1 slot select, 2 mode menu, 3 world select, 4 mission */
static int title_state;
static unsigned title_prev = ~0u;

/* drive the title. Returns 1 when a game should START (PAUSE on a leaf
 * select screen). Flow: ATTRACT -PAUSE-> SLOT SELECT -PAUSE-> MODE MENU
 * -PAUSE-> Freeform world select / Mission select -PAUSE-> start. */
int game_title_input(unsigned pad)
{
    unsigned edge = pad & ~title_prev;
    title_prev = pad;
    switch (title_state) {
    case 0:                                   /* ATTRACT: PAUSE -> slot select */
        if (edge & PAD_PAUSE) title_state = 1;
        return 0;
    case 1:                                   /* SLOT SELECT: pick a save slot */
        if (edge & PAD_DOWN) sel_slot = (sel_slot + 1) % NSLOTS;
        if (edge & PAD_UP)   sel_slot = (sel_slot + NSLOTS - 1) % NSLOTS;
        if (edge & PAD_PAUSE) { cur_slot = sel_slot; title_state = 2; }
        return 0;
    case 2:                                   /* MODE MENU: Freeform / Mission */
        if (edge & (PAD_UP | PAD_DOWN | PAD_LEFT | PAD_RIGHT))
            sel_menu ^= 1;
        if (edge & PAD_PAUSE)
            title_state = sel_menu ? 4 : 3;   /* -> mission / world select   */
        return 0;
    case 3:                                   /* FREEFORM world select */
        if (edge & (PAD_UP | PAD_DOWN))
            sel_row ^= 1;
        if (sel_row == 0) {
            if (edge & PAD_RIGHT) sel_world = (sel_world + 1) % WT_COUNT;
            if (edge & PAD_LEFT)  sel_world = (sel_world + WT_COUNT - 1) % WT_COUNT;
        } else if (edge & (PAD_LEFT | PAD_RIGHT))
            sel_mode ^= 1;
        if (edge & PAD_PAUSE) { g_mission = -1; return 1; }
        return 0;
    default:                                  /* case 4: MISSION select */
        if (edge & PAD_DOWN) sel_mission = (sel_mission + 1) % NMISSIONS;
        if (edge & PAD_UP)   sel_mission = (sel_mission + NMISSIONS - 1) % NMISSIONS;
        if (edge & PAD_PAUSE) { g_mission = sel_mission; return 1; }
        return 0;
    }
}

/* set the title back to the MISSION SELECT screen after a mission ends -
 * called by the platform when game_return_requested() fires. */
void game_after_return(void)
{
    title_state = 4;
    sel_mission = (g_mission >= 0) ? g_mission : 0;
    ret_requested = 0;
    g_mission = -1;              /* leave gameplay; not tracking until restart */
    title_prev = ~0u;           /* swallow the held-PAUSE edge */
}

/* 0 while the attract vista pans; nonzero on any menu screen (slot, mode,
 * world select, mission select) - the platform loop stops the orbit then. */
int game_title_in_select(void) { return title_state; }

/* 1 only on the Freeform world select (state 3): the platform streams the
 * rotating island preview into the window there, not on the other menus. */
int game_title_streaming(void) { return title_state == 3; }

/* generate the chosen world + mode and enter the game (called on START).
 * Freeform: the picked world+mode (reusing the pristine boot backdrop if it
 * matches and is unedited - skips the ~14 s regen). Mission: the mission's
 * world+mode, with g_mission set so game_tick tracks the objective. */
void game_start_selected(void)
{
    int world, mode;
    if (g_mission >= 0) {                     /* Mission: world+mode from table */
        world = missions[g_mission].world;
        mode  = missions[g_mission].mode;
    } else {                                  /* Freeform: the picked world+mode */
        world = sel_world;
        mode  = sel_mode;
        if (world == cur_world_type && !world_edited) {
            enter_world(mode);                /* reuse the pristine backdrop */
            return;
        }
    }
    game_init(world, mode);
}

/* --- panoramic attract vista ---------------------------------------------
 * The attract pan must be SMOOTH (title-screen smooth), which a live
 * radius-12 world render can never be on the Jaguar (~2 fps, Tom-bound on
 * face count). So the vista is rendered ONCE at boot: four views from a
 * fixed elevated point over the spawn at yaws 0/64/128/192. The engine
 * FOV is exactly 90 degrees (FOCAL 160 = half the screen width), so the
 * four frustums tile a full 360-degree cylinder; concatenating the four
 * 320-wide renders yields a seamless 1280-wide panorama strip. Each
 * attract frame is then just a 320-wide window copy from the strip at a
 * per-vblank pan offset (Blitter on the Jaguar via r_copyrect) - no
 * world render, no GPU kick, no 68000 pixel loops.
 * Rows above VISTA_TOP are flat sky in every view (the camera looks down;
 * verified empirically on the Linux twin), so only rows VISTA_TOP..239
 * are stored (1280x176x2 = 440 KB) and the platform paints the sky band +
 * logo + prompt ONCE per framebuffer at attract entry - the per-frame
 * work touches only the strip window. Water shimmer in the strip is
 * frozen at build time (acceptable for a vista). */
#define VISTA_W    1280
#define VISTA_TOP  104         /* rows above: flat sky + logo (static).
                                * Verified on the Linux twin: no terrain
                                * above row 116 in any view (fixed seed,
                                * radius 24) - 12 rows of margin. */
#define VISTA_H    (RENDER_H - VISTA_TOP)
#ifndef VISTA_RADIUS
#define VISTA_RADIUS 32        /* build-time only - reach the ISLAND COAST
                                * (land ends ~24-32 from centre now that the
                                * rim tapers into the sea) */
#endif
#ifndef VISTA_PITCH
#define VISTA_PITCH (-18)
#endif
static uint16_t vista_strip[VISTA_W * VISTA_H] __attribute__((aligned(8)));

/* Pre-blank the strip to flat daylight sky: cheap insurance so that if the
 * strip is never Tom-rendered (orbit attract active) but something falls
 * back to panning it (mid-stream orbit death), the pan shows clean sky
 * under the logo instead of stale DRAM garbage. */
void game_title_strip_blank(void)
{
    uint16_t sky = sky_cycle[DAY_START_STEP];
    uint32_t c32 = ((uint32_t)sky << 16) | sky;
    uint32_t *d = (uint32_t *)vista_strip;
    uint32_t i, n = (uint32_t)VISTA_W * VISTA_H / 2;
    for (i = 0; i < n; i++)
        d[i] = c32;
}

int game_title_vista_views(void) { return 4; }
int game_title_vista_top(void)   { return VISTA_TOP; }

/* render one of the four 90-degree vista views into fb; on the Jaguar
 * the platform then lets Tom finish (kick+sync) before calling capture */
void game_title_vista_view(uint16_t *fb, int k)
{
    static int scx = -1, scz;
    fix camx, camy, camz;
    int hy = RENDER_H / 2 - 4;

    if (scx < 0)
        world_find_spawn(&scx, &scz);            /* vista point, once */
    camx = INT2FIX(scx) + FIX_HALF;
    camz = INT2FIX(scz) + FIX_HALF;
    camy = INT2FIX(world_surface(scx, scz) + 14); /* high enough to see coast */

    sky_cry    = sky_cycle[DAY_START_STEP];       /* fixed daylight */
    /* beyond the island's coast there is only SEA: the band below the
     * horizon is ocean-blue, so the vista reads as an island in open water */
    ground_cry = rgb_to_cry(38, 84, 168);
    world_set_radius(VISTA_RADIUS);  /* wide vista (build-time, cost is fine) */
    world_set_surface_pool(1);   /* skip cave faces - occluded from up here */
    world_water_animate(0);      /* one frozen shimmer phase */

    r_begin(fb);
    if (hy > 0)        r_hband(0, hy, sky_cry);
    if (hy < RENDER_H) r_hband(hy, RENDER_H, ground_cry);
    r_set_camera(camx, camy, camz, (uint8_t)(k * 64));
    r_set_pitch(VISTA_PITCH);                     /* look down onto the vista */
    world_render(camx, camy, camz);
    r_flush();
}

/* copy the finished view k into the strip (boot-time 68k copy, ~0.1 s) */
void game_title_vista_capture(const uint16_t *fb, int k)
{
    int y, x;
    for (y = 0; y < VISTA_H; y++) {
        /* both row starts are 4-byte aligned (even pixel counts) */
        const uint32_t *s = (const uint32_t *)(fb + (VISTA_TOP + y) * RENDER_W);
        uint32_t *d = (uint32_t *)(vista_strip + (uint32_t)y * VISTA_W
                                   + (uint32_t)k * RENDER_W);
        for (x = 0; x < RENDER_W / 2; x++)
            d[x] = s[x];
    }
}

/* the attract's flat-sky color (the platform paints rows 0..VISTA_TOP) */
uint16_t game_title_sky(void)
{
    return sky_cycle[DAY_START_STEP];
}

/* one attract frame: pan the 320-wide window across the strip. t is in
 * vblanks; 1 px per vblank = a full 360 in ~21 s. Two copies when the
 * window straddles the strip's wrap seam. */
void game_title_strip_frame(uint16_t *fb, uint32_t t)
{
    int pan = (int)(t % VISTA_W);
    int w1 = VISTA_W - pan;
    if (w1 > RENDER_W) w1 = RENDER_W;
    r_copyrect(fb, 0, VISTA_TOP, vista_strip, VISTA_W, pan, 0, w1, VISTA_H);
    if (w1 < RENDER_W)
        r_copyrect(fb, w1, VISTA_TOP, vista_strip, VISTA_W, 0, 0,
                   RENDER_W - w1, VISTA_H);
    game_title_blink(fb);
}

/* per-frame fps blink bar (top-right): transitions/s in a timed hardware
 * capture = the real attract frame rate. Shared by the strip pan and the
 * GD orbit stream (the platform calls it after each streamed frame). */
void game_title_blink(uint16_t *fb)
{
    static uint32_t rframe;
    uint16_t bc = (rframe++ & 1) ? hud_white : 0;
    r_begin(fb);
    r_set_camera(0, 0, 0, 0);
    r_set_pitch(0);
    r_rect_screen(INT2FIX(RENDER_W - 16), INT2FIX(2),
                  INT2FIX(RENDER_W - 2), INT2FIX(16), bc, 0);
    r_flush();
}

/* ATTRACT static chrome - flat sky band, TINY ISLAND logo, PAUSE prompt -
 * everything above VISTA_TOP. Painted ONCE into each framebuffer at
 * attract entry (the per-frame path never touches those rows). */
void game_title_overlay(uint16_t *fb, uint32_t t)
{
    int tw = text_width("TINY ISLAND", 4);
    int tx = (RENDER_W - tw) / 2, ty = 28;
    (void)t;
    r_begin(fb);
    r_set_camera(0, 0, 0, 0);
    r_set_pitch(0);
    r_rect_screen(0, 0, INT2FIX(RENDER_W), INT2FIX(VISTA_TOP),
                  game_title_sky(), 0);
    text_draw(tx - 2, ty,     4, "TINY ISLAND", 0, 0);   /* dark 4-way outline */
    text_draw(tx + 2, ty,     4, "TINY ISLAND", 0, 0);
    text_draw(tx,     ty - 2, 4, "TINY ISLAND", 0, 0);
    text_draw(tx,     ty + 2, 4, "TINY ISLAND", 0, 0);
    text_draw(tx,     ty,     4, "TINY ISLAND", title_col, 0);
    {
        int pw = text_width("PRESS PAUSE", 1);
        text_draw((RENDER_W - pw) / 2, ty + 38, 1,
                  "PRESS PAUSE", hud_white, 0);
    }
    r_flush();
}

/* a tiny block diorama representing one world type (2D pixel scene, r_rect
 * only, so it costs nothing and needs no world render) */
static void world_mini(int type, int x, int y, int w, int h)
{
#define MR(a,b,c,d,col) r_rect_screen(INT2FIX(a),INT2FIX(b),INT2FIX(c),INT2FIX(d),(col),0)
    int gy = y + h * 45 / 100, cx = x + w / 2;
    uint16_t grass  = block_face_color[BLK_GRASS][FACE_TOP];
    uint16_t snow   = block_face_color[BLK_SNOW][FACE_TOP];
    uint16_t stone  = block_face_color[BLK_STONE][FACE_TOP];
    uint16_t sand   = block_face_color[BLK_SAND][FACE_TOP];
    uint16_t wood   = block_face_color[BLK_WOOD][FACE_SOUTH];
    uint16_t leaf   = block_face_color[BLK_LEAVES][FACE_TOP];
    uint16_t dark   = block_face_color[BLK_COAL][FACE_BOTTOM];
    MR(x, y, x + w, y + h, sky_cry);                 /* sky */
    switch (type) {
    case WT_GREEN:
        MR(x, gy, x + w, y + h, grass);
        MR(cx - 2, gy - 9, cx + 2, gy, wood);        /* trunk */
        MR(cx - 8, gy - 17, cx + 8, gy - 6, leaf);   /* canopy */
        break;
    case WT_SNOWY:
        MR(x, gy, x + w, y + h, snow);
        MR(cx - 8, gy - 7, cx + 8, gy, snow);        /* mound */
        MR(cx - 4, gy - 12, cx + 4, gy - 6, snow);
        break;
    case WT_CAVES:
        MR(x, y, x + w, y + h, dark);                /* dark cavern */
        MR(x, gy + 5, x + w, y + h, stone);          /* stone floor */
        MR(x + 6, gy - 1, x + 12, gy + 5, block_face_color[BLK_DIAMOND][FACE_TOP]);
        MR(x + w - 14, gy + 1, x + w - 8, gy + 6, block_face_color[BLK_GOLD][FACE_TOP]);
        break;
    default:                                         /* RANDOM: a mix */
        MR(x, gy, x + w / 3, y + h, grass);
        MR(x + w / 3, gy + 3, x + 2 * w / 3, y + h, sand);
        MR(x + 2 * w / 3, gy - 3, x + w, y + h, stone);
        MR(x + w / 6 - 2, gy - 7, x + w / 6 + 2, gy, wood);   /* a little tree */
        MR(x + w / 6 - 5, gy - 12, x + w / 6 + 5, gy - 5, leaf);
        break;
    }
#undef MR
}

/* SELECT screen - carousel-style world select: ONE large preview
 * window of the highlighted world type, LEFT/RIGHT flips between the five
 * types. On the Jaguar the window interior is a pre-rendered rotating
 * island turntable streamed from SELECT.STR on the GameDrive SD and
 * blitted by the shell (jaguar/select_stream.c) - so the core draws
 * everything EXCEPT the window interior when game_title_select_stream(1)
 * is set. Without a stream (Linux gate / BigPEmu / missing file) the well
 * shows the mini diorama art centred inside it - that IS the fallback. */
#define SELW_X ((RENDER_W - SELW_W) / 2)
#define SELW_Y 26
#define SELW_W 224          /* Blitter-encodable source width (1.75 x 2^7) */
#define SELW_H 112
static int sel_stream;      /* 1 = the platform streams the window interior */

void game_title_select_stream(int on) { sel_stream = on; }

/* the window rect the shell blits streamed preview frames into */
void game_title_select_window(int *x, int *y, int *w, int *h)
{
    *x = SELW_X; *y = SELW_Y; *w = SELW_W; *h = SELW_H;
}

/* the highlighted world type (drives the shell's stream seek on change) */
int game_title_selected_world(void) { return sel_world; }

/* packed UI state: the shell repaints the full menu only when this changes
 * (triple-buffered display -> paint 3x), and per-iteration only re-blits the
 * window + the blinking prompt. Includes title_state + every selection so a
 * move on ANY menu screen triggers a repaint. */
uint32_t game_title_select_state(void)
{
    return (uint32_t)sel_world | ((uint32_t)sel_mode << 4) |
           ((uint32_t)sel_row << 8) | ((uint32_t)(sel_stream & 1) << 12) |
           ((uint32_t)title_state << 13) | ((uint32_t)sel_menu << 16) |
           ((uint32_t)sel_mission << 17) | ((uint32_t)sel_slot << 20) |
           ((uint32_t)cur_slot << 22);
}

/* the blinking prompt region only - safe to repaint every iteration (it
 * repaints its own background). Text depends on the menu: the mode menu
 * drills into a sub-select, the leaf selects start the game. */
void game_title_select_pulse(uint16_t *fb, uint32_t t)
{
    const char *msg = (title_state <= 2) ? "PAUSE = SELECT" : "PAUSE = START";
    int w = text_width(msg, 1), py = RENDER_H - 26;
    r_begin(fb);
    r_set_camera(0, 0, 0, 0);
    r_set_pitch(0);
    r_rect_screen(INT2FIX((RENDER_W - w) / 2 - 2), INT2FIX(py - 1),
                  INT2FIX((RENDER_W + w) / 2 + 2), INT2FIX(py + 8),
                  hud_slot, 0);
    if ((t >> 4) & 1)
        text_draw((RENDER_W - w) / 2, py, 1, msg, title_col, 0);
    r_flush();
}

void game_title_select(uint16_t *fb, uint32_t t)
{
    int i;
    r_begin(fb);
    r_set_camera(0, 0, 0, 0);
    r_set_pitch(0);
    r_rect_screen(0, 0, INT2FIX(RENDER_W), INT2FIX(RENDER_H), hud_slot, 0);
    {
        int w = text_width("CHOOSE YOUR WORLD", 2);
        text_draw((RENDER_W - w) / 2, 8, 2, "CHOOSE YOUR WORLD", title_col, 0);
    }
    /* preview window: light frame + dark well; the interior is either the
     * shell's streamed turntable or the diorama fallback */
    r_rect_screen(INT2FIX(SELW_X - 2), INT2FIX(SELW_Y - 2),
                  INT2FIX(SELW_X + SELW_W + 2), INT2FIX(SELW_Y + SELW_H + 2),
                  hud_frame, 0);
    r_rect_screen(INT2FIX(SELW_X), INT2FIX(SELW_Y),
                  INT2FIX(SELW_X + SELW_W), INT2FIX(SELW_Y + SELW_H), 0, 0);
    if (!sel_stream)
        world_mini(sel_world, SELW_X + (SELW_W - 96) / 2,
                   SELW_Y + (SELW_H - 72) / 2, 96, 72);
    {   /* LEFT/RIGHT arrows flanking the window (lit on the WORLD row) */
        uint16_t ac = sel_row == 0 ? hud_white : sel_dim;
        int ay = SELW_Y + SELW_H / 2 - 10;
        text_draw(SELW_X - 26, ay, 3, "<", ac, 0);
        text_draw(SELW_X + SELW_W + 10, ay, 3, ">", ac, 0);
    }
    {   /* the highlighted world's NAME under the window */
        int nw = text_width(world_names[sel_world], 2);
        text_draw((RENDER_W - nw) / 2, SELW_Y + SELW_H + 8, 2,
                  world_names[sel_world],
                  sel_row == 0 ? title_col : hud_white, 0);
    }
    {   /* five indicator dots, the highlighted type lit */
        int dx0 = (RENDER_W - (WT_COUNT * 6 + (WT_COUNT - 1) * 10)) / 2;
        int dy = SELW_Y + SELW_H + 28;
        for (i = 0; i < WT_COUNT; i++) {
            uint16_t dc = (i == sel_world) ? hud_white : sel_dim;
            int dx = dx0 + i * 16;
            r_rect_screen(INT2FIX(dx), INT2FIX(dy), INT2FIX(dx + 6),
                          INT2FIX(dy + 6), dc, 0);
        }
    }
    {   /* MODE row */
        int my2 = SELW_Y + SELW_H + 44, x = SELW_X, w;
        text_draw(x, my2, 1, "MODE", sel_row == 1 ? title_col : hud_white, 0);
        x += 44;
        for (i = 0; i < 2; i++) {
            int on = (sel_row == 1 && i == sel_mode);
            w = text_width(mode_names[i], 1);
            if (on)
                r_rect_screen(INT2FIX(x - 3), INT2FIX(my2 - 2), INT2FIX(x + w + 3),
                              INT2FIX(my2 + 9), hud_frame, 0);
            text_draw(x, my2, 1, mode_names[i], on ? 0 : hud_white, 0);
            x += w + 14;
        }
    }
    {
        int w = text_width("UP/DN ROW   L/R PICK", 1);
        text_draw((RENDER_W - w) / 2, SELW_Y + SELW_H + 60, 1,
                  "UP/DN ROW   L/R PICK", hud_white, 0);
    }
    r_flush();
    game_title_select_pulse(fb, t);
}

/* MODE MENU (state 1): SINGLE PLAYER - FREEFORM / MISSION */
static void game_title_mode_menu(uint16_t *fb, uint32_t t)
{
    int i;
    r_begin(fb);
    r_set_camera(0, 0, 0, 0);
    r_set_pitch(0);
    r_rect_screen(0, 0, INT2FIX(RENDER_W), INT2FIX(RENDER_H), hud_slot, 0);
    {
        int w = text_width("SINGLE PLAYER", 2);
        text_draw((RENDER_W - w) / 2, 40, 2, "SINGLE PLAYER", title_col, 0);
    }
    for (i = 0; i < 2; i++) {
        int on = (i == sel_menu);
        int w = text_width(menu_names[i], 3);
        int yy = 112 + i * 46;
        if (on)
            r_rect_screen(INT2FIX((RENDER_W - w) / 2 - 8), INT2FIX(yy - 4),
                          INT2FIX((RENDER_W + w) / 2 + 8), INT2FIX(yy + 22),
                          hud_frame, 0);
        text_draw((RENDER_W - w) / 2, yy, 3, menu_names[i], on ? 0 : hud_white, 0);
    }
    r_flush();
    game_title_select_pulse(fb, t);
}

/* MISSION SELECT (state 4): a list of missions, UP/DN to pick; completed
 * missions (this slot) get a DONE tag. */
static void game_title_mission_select(uint16_t *fb, uint32_t t)
{
    int i;
    uint8_t done = (cur_slot >= 0 && cur_slot < NSLOTS) ? slot_missions[cur_slot] : 0;
    r_begin(fb);
    r_set_camera(0, 0, 0, 0);
    r_set_pitch(0);
    r_rect_screen(0, 0, INT2FIX(RENDER_W), INT2FIX(RENDER_H), hud_slot, 0);
    {
        int w = text_width("MISSIONS", 2);
        text_draw((RENDER_W - w) / 2, 12, 2, "MISSIONS", title_col, 0);
    }
    for (i = 0; i < NMISSIONS; i++) {
        int on = (i == sel_mission);
        int yy = 46 + i * 40;
        if (on)
            r_rect_screen(INT2FIX(28), INT2FIX(yy - 4),
                          INT2FIX(RENDER_W - 28), INT2FIX(yy + 27), hud_frame, 0);
        text_draw(44, yy, 2, missions[i].name, on ? 0 : title_col, 0);
        text_draw(44, yy + 18, 1, missions[i].desc, on ? 0 : hud_white, 0);
        if (done & (1u << i)) {
            int dw = text_width("DONE", 1);
            text_draw(RENDER_W - 44 - dw, yy + 4, 1, "DONE",
                      on ? 0 : heart_full, 0);
        }
    }
    r_flush();
    game_title_select_pulse(fb, t);
}

/* SLOT SELECT (state 1, topmost): pick a save slot; each shows its
 * mission-completion count. cur_slot is set on PAUSE (game_title_input). */
static void game_title_slot_menu(uint16_t *fb, uint32_t t)
{
    int i;
    r_begin(fb);
    r_set_camera(0, 0, 0, 0);
    r_set_pitch(0);
    r_rect_screen(0, 0, INT2FIX(RENDER_W), INT2FIX(RENDER_H), hud_slot, 0);
    {
        int w = text_width("SELECT SAVE", 2);
        text_draw((RENDER_W - w) / 2, 20, 2, "SELECT SAVE", title_col, 0);
    }
    for (i = 0; i < NSLOTS; i++) {
        int on = (i == sel_slot), yy = 66 + i * 44, done = 0, b;
        char lbl[8];
        for (b = 0; b < NMISSIONS; b++)
            if (slot_missions[i] & (1u << b)) done++;
        if (on)
            r_rect_screen(INT2FIX(40), INT2FIX(yy - 6), INT2FIX(RENDER_W - 40),
                          INT2FIX(yy + 26), hud_frame, 0);
        lbl[0] = 'S'; lbl[1] = 'L'; lbl[2] = 'O'; lbl[3] = 'T';
        lbl[4] = ' '; lbl[5] = (char)('1' + i); lbl[6] = 0;
        text_draw(60, yy, 2, lbl, on ? 0 : title_col, 0);
        {   /* "N/4 MISSIONS" progress on the right */
            int x = RENDER_W - 150;
            x += hud_num(x, yy + 5, done, on ? 0 : hud_white);
            text_draw(x, yy + 5, 1, "/", on ? 0 : hud_white, 0);
            x += text_width("/", 1);
            x += hud_num(x, yy + 5, NMISSIONS, on ? 0 : hud_white);
            text_draw(x + 4, yy + 5, 1, "MISSIONS", on ? 0 : hud_white, 0);
        }
    }
    r_flush();
    game_title_select_pulse(fb, t);
}

/* draw whichever menu screen the title is on (the platform calls this for
 * every non-attract state; on the world-select state it also streams the
 * island into the well - see game_title_streaming) */
void game_title_menu(uint16_t *fb, uint32_t t)
{
    switch (title_state) {
    case 1:  game_title_slot_menu(fb, t);      break;   /* save slot select   */
    case 2:  game_title_mode_menu(fb, t);      break;   /* Freeform / Mission */
    case 4:  game_title_mission_select(fb, t); break;   /* mission list       */
    default: game_title_select(fb, t);         break;   /* state 3 world select */
    }
}

/* Scratch memory for the shell's SELECT.STR frame double-buffer: the
 * attract panorama strip is DEAD once the select screen is reached (the
 * title flow is one-way attract -> select -> game; the strip is only
 * panned in the attract), so its 348 KB is reused rather than growing
 * bss. 8-byte aligned (vista_strip is aligned(8)). */
uint16_t *game_title_strip_scratch(uint32_t *bytes)
{
    if (bytes)
        *bytes = (uint32_t)sizeof(vista_strip);
    return vista_strip;
}

int game_music(void)
{
    return MUSIC_NONE;
}

/* the held block's top color, for the platform's HUD swatch (so Tom can
 * draw the swatch without the 68000 touching pixels) */
int game_held_color(void)
{
    return block_face_color[held][FACE_TOP];
}

/* current hit points, 0..20 (for the platform HUD / debug) */
int game_health(void)
{
    return health;
}

/* carried count of a block type (debug/tests) */
void game_dbg_teleport(int x,int y,int z){px=INT2FIX(x)+FIX_HALF;py=INT2FIX(y);pz=INT2FIX(z)+FIX_HALF;}
/* test hook: force the active gather/place objective to its target so the next
 * game_tick completes it (headless mission-flow test; harmless in play). */
void game_dbg_win_mission(void){ if(g_mission>=0) mission_prog=missions[g_mission].target+999; }
int game_mob_count(void){int i,n=0;for(i=0;i<MAX_MOBS;i++)n+=mobs[i].alive;return n;}
int game_inv(int b)
{
    return (b >= 0 && b < BLK_COUNT) ? inv[b] : 0;
}
