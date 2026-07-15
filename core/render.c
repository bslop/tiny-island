/*
 * render.c - flat shaded polygon pipeline
 *
 * Pipeline per frame:
 *   r_poly()  - transform world -> view space, queue with depth key
 *   r_flush() - painter sort (far to near), near-plane clip, project,
 *               screen-winding backface cull, convex scanline fill
 *
 * Everything is 16.16 fixed point. This is a pure 68000 implementation;
 * the plan of record is to move spans to the Blitter and transforms to
 * the GPU once the game logic is proven.
 */
#include "fixed.h"
#include "render.h"

#define SCREEN_W RENDER_W
#define SCREEN_H RENDER_H

#ifndef MAX_POLYS
#define MAX_POLYS 3072              /* a voxel scene queues far more
                                     * faces than a wall renderer's ~50 walls.
                                     * Overridable (-DMAX_POLYS=...) for the
                                     * OFFLINE orbit pre-renderer only, which
                                     * views the whole island from outside;
                                     * game builds keep 3072. */
#endif
#define NEAR_Z    R_NEAR_Z
#define FOCAL     160               /* 90 degree horizontal FOV at 320px */
#define CENTER_X  160
#define CENTER_Y  120

/* Vertical look: a screen-space horizon shear. True perspective pitch
 * would need reworking the projection and the lateral clip; shifting
 * the projected horizon by a pixel offset is exact for the pipeline
 * (it only moves where y=0 lands on screen) and is enough to aim up
 * and down at blocks. HUD/screen-space paths keep pitch 0. */
static int pitch_px;

void r_set_pitch(int px)
{
    pitch_px = px;
}

int r_view_pitch(void)
{
    return pitch_px;
}

typedef struct {
    fix v[4][3];        /* view-space verts */
    fix depth;          /* sort key: max view z */
    fix cdx, cdz;       /* battlement teeth: per-cell step along the top */
    const uint16_t (*tex)[4];   /* baked tile, or NULL */
    uint16_t color;
    uint16_t color2;    /* two-tone partner, valid if twotone */
    uint8_t n;
    uint8_t ncells;     /* tooth-pairs to draw after the face (0 = none) */
    uint8_t twotone;
} RPoly;

static RPoly polys[MAX_POLYS];
static uint16_t order[MAX_POLYS];
static int npolys;

static uint16_t *fb;

static fix cam_x, cam_y, cam_z;
static fix cam_cos, cam_sin;
static uint8_t cam_yaw;
fix cam_fwd_x, cam_fwd_z, cam_right_x, cam_right_z;

uint8_t r_view_yaw(void)
{
    return cam_yaw;
}

/* world point -> view-space x/z (camera basis transform) */
void r_view_origin(fix x, fix z, fix *vx, fix *vz)
{
    fix rx = x - cam_x;
    fix rz = z - cam_z;
    *vx = fmul(rx, cam_right_x) + fmul(rz, cam_right_z);
    *vz = fmul(rx, cam_fwd_x) + fmul(rz, cam_fwd_z);
}

/* Project a WORLD point to screen pixels + view depth via the current camera
 * (r_set_camera) and pitch (r_set_pitch). Returns 0 if it is behind the near
 * plane. The Stage-2 GPU path draws only the static world, so entities (mobs,
 * selection box) are projected here on the 68000 and drawn as screen-space
 * sprites AFTER gpu_sync - re-set the game camera first, since draw_hud resets
 * it to the origin. Matches the poly path's projection exactly. */
int r_project(fix wx, fix wy, fix wz, int *sx, int *sy, fix *depth)
{
    fix rx = wx - cam_x, rz = wz - cam_z, ry = wy - cam_y;
    fix vx = fmul(rx, cam_right_x) + fmul(rz, cam_right_z);
    fix vz = fmul(rx, cam_fwd_x)   + fmul(rz, cam_fwd_z);
    fix inv, rxr, ryr;
    if (vz < NEAR_Z)
        return 0;
    inv = frecip(vz);
    rxr = fmul(vx, inv);
    ryr = fmul(ry, inv);
    if (rxr >  INT2FIX(16)) rxr =  INT2FIX(16);
    if (rxr < -INT2FIX(16)) rxr = -INT2FIX(16);
    if (ryr >  INT2FIX(16)) ryr =  INT2FIX(16);
    if (ryr < -INT2FIX(16)) ryr = -INT2FIX(16);
    *sx = CENTER_X + FIX2INT(rxr * FOCAL);
    *sy = CENTER_Y + pitch_px - FIX2INT(ryr * FOCAL);
    if (depth) *depth = vz;
    return 1;
}

void r_begin(uint16_t *framebuffer)
{
    fb = framebuffer;
    npolys = 0;
}

void r_set_camera(fix x, fix y, fix z, uint8_t yaw)
{
    cam_x = x;
    cam_y = y;
    cam_z = z;
    cam_yaw = yaw;
    cam_sin = fsin(yaw);
    cam_cos = fcos(yaw);
    /* yaw 0 faces north (-z); right hand points east (+x) */
    cam_fwd_x = cam_sin;
    cam_fwd_z = -cam_cos;
    cam_right_x = cam_cos;
    cam_right_z = cam_sin;
}

/* Sky window mode: while on, x-ranged rect/dither calls carry RING
 * coordinates on the 1280px sky ring instead of screen x. The hook
 * owner (the GPU) stores them as-is - its kernel places each rect in
 * the current yaw window per frame, so retained sky blocks replay at
 * any heading. The C reference translates at draw time with the same
 * wrap + clamp, and anchors dither lanes to the rect's left edge
 * (the kernel can't know absolute parity at emit time). */
static int sky_win_on;
static void (*skymode_hook)(int on);

void r_set_skymode(void (*fn)(int on))
{
    skymode_hook = fn;
}

void r_sky_window(int on)
{
    sky_win_on = on;
    if (skymode_hook)
        skymode_hook(on);
}

static int sky_ring_to_screen(int rx)
{
    int off = 800 - (int)cam_yaw * 5;
    if (off < 0)
        off += 1280;
    if (rx < 0)
        rx += 1280;
    else if (rx >= 1280)
        rx -= 1280;
    rx += off - 640;
    if (rx >= 640)
        rx -= 1280;
    return rx;
}


static int fog_on;
static int dim_on;

static r_vpoly_fn vpoly_hook;
static r_vwall_fn vwall_hook;
static r_order_fn order_hook;

void r_set_vpoly(r_vpoly_fn fn)
{
    vpoly_hook = fn;
}

void r_set_vwall(r_vwall_fn fn)
{
    vwall_hook = fn;
}

static r_vwall2_fn vwall2_hook;

void r_set_vwall2(r_vwall2_fn fn)
{
    vwall2_hook = fn;
}

static r_vmodel_fn vmodel_hook;

void r_set_vmodel(r_vmodel_fn fn)
{
    vmodel_hook = fn;
}

static fix model_c, model_s, model_ox, model_oz;

void r_model_begin(fix c, fix s, fix ox, fix oz)
{
    model_c = c;
    model_s = s;
    model_ox = ox;
    model_oz = oz;
}

void r_set_order(r_order_fn fn)
{
    order_hook = fn;
}

fix r_view_cam_y(void)
{
    return cam_y;
}

fix r_view_cam_x(void)
{
    return cam_x;
}

fix r_view_cam_z(void)
{
    return cam_z;
}

static r_voxface_fn voxface_hook;

void r_set_voxface(r_voxface_fn fn)
{
    voxface_hook = fn;
}

/* Voxel face: hand the block coord + face id to the GPU hook, which
 * expands + transforms + orders it (distance-binned - the generic
 * painter sort degrades to O(k^2) on the many equal-depth faces a voxel
 * scene emits). Returns 1 if consumed; 0 means render on the CPU. */
int r_voxface(int bx, int by, int bz, int face, uint16_t color, fix depth)
{
    if (!voxface_hook)
        return 0;
    voxface_hook(bx, by, bz, face, color, depth);
    return 1;
}

static r_voxwalk_fn voxwalk_hook;

void r_set_voxwalk(r_voxwalk_fn fn)
{
    voxwalk_hook = fn;
}

int r_voxwalk(fix ex, fix ey, fix ez)
{
    if (!voxwalk_hook)
        return 0;
    voxwalk_hook(ex, ey, ez);
    return 1;
}

void r_set_dim(int on)
{
    dim_on = on;
}

/* channel-delta scale via one mulu.w: gcc -m68000 turns every 32-bit
 * product into a __mulsi3 call - this lerp runs per fogged poly and
 * per matcap face, and the calls alone cost ~0.3 vsyncs a frame */
static int lerp_step(int d, uint16_t k)
{
    return d >= 0 ? (int)(mul16((uint16_t)d, k) >> 8)
                  : -(int)(mul16((uint16_t)-d, k) >> 8);
}

uint16_t r_color_lerp(uint16_t a, uint16_t b, int k)
{
    /* CRY: lerp the chroma code and the Y byte toward b. */
    int ca = (a >> 8) & 0xFF, ya = a & 0xFF;
    ca += lerp_step(((b >> 8) & 0xFF) - ca, (uint16_t)k);
    ya += lerp_step((b & 0xFF) - ya, (uint16_t)k);
    return (uint16_t)((ca << 8) | ya);
}

static int two_tone_on;

void r_set_two_tone(int mode)
{
    two_tone_on = mode;
}

static int tex_ida, tex_idb;
static uint16_t tex_ca, tex_cb;

void r_set_textures(int ida, uint16_t ca, int idb, uint16_t cb)
{
    tex_ida = ida;
    tex_ca = ca;
    tex_idb = idb;
    tex_cb = cb;
}

static int fog_band(fix z)
{
    int b = (int)((z - INT2FIX(4)) >> 15);
    if (b < 0) b = 0;
    if (b >= R_TEX_LEVELS) b = R_TEX_LEVELS - 1;
    return b;
}

/* textured-wall pick: match the pre-fog color against the registered
 * pair, bake level from the painter depth */
static const uint16_t (*tex_for(uint16_t color, fix maxz))[4]
{
    int id = 0;
    if (tex_ida && color == tex_ca)
        id = tex_ida;
    else if (tex_idb && color == tex_cb)
        id = tex_idb;
    if (!id)
        return 0;
    return r_tex_data[id][fog_on ? fog_band(maxz) : 0];
}

/* derived second tone: stone = darker partner, metal = toward white */
static uint32_t tt_for(uint16_t color)
{
    if (two_tone_on == 1)
        return 0x10000u | r_color_scale(color, 6);
    if (two_tone_on == 2)
        return 0x10000u | r_color_lerp(color, JRGB8(0xF8, 0xF8, 0xF0), 96);
    return 0;
}

uint16_t r_color_scale(uint16_t c, int num8)
{
    /* CRY: brightness is the low (Y) byte; the chroma high byte is left
     * untouched - the canonical Jaguar darken/shade op. */
    uint16_t y = (uint16_t)(mul16(c & 0xFF, (uint16_t)num8) >> 3);
    if (y > 0xFF) y = 0xFF;
    return (uint16_t)((c & 0xFF00) | y);
}

void r_set_fog(int on)
{
    fog_on = on;
}

int r_fog_active(void)
{
    return fog_on;
}

/* continuous depth fog: blend toward dark by 8 lerp steps per world
 * unit past z = 5 (capped near the old far band's 3/8) - per-poly
 * constant, but a smooth function of depth instead of four bins */
static uint16_t fog_color(uint16_t c, fix z)
{
    /* 2-entry memo: wall faces arrive as runs of the same color at
     * nearly the same depth (bright/dim alternate by orientation),
     * so the (color, k) pair repeats - the lerp is 3 multiplies and
     * this is called for every queued poly */
    static uint16_t memo_c[2], memo_out[2];
    static int memo_k[2] = { -1, -1 };
    int k, h;
    if (z < INT2FIX(5))
        return c;
    k = (int)((z - INT2FIX(5)) >> 13);
    if (k > 165)
        k = 165;
    h = (c >> 6) & 1;
    if (memo_c[h] == c && memo_k[h] == k)
        return memo_out[h];
    memo_c[h] = c;
    memo_k[h] = k;
    memo_out[h] = r_color_lerp(c, 0, k);
    return memo_out[h];
}

uint16_t r_fog_apply(uint16_t c, fix z)
{
    return fog_color(c, z);
}

void r_poly_view(const fix *verts, int n, uint16_t color)
{
    RPoly *p;
    int i;
    fix maxz = -INT2FIX(32767);

    if (npolys >= MAX_POLYS || n < 3 || n > 4)
        return;
    p = &polys[npolys];

    for (i = 0; i < n; i++) {
        fix vz = verts[i * 3 + 2];
        if (vz > maxz)
            maxz = vz;
    }
    if (maxz < NEAR_Z)
        return;                     /* entirely behind the camera */

    {
        const uint16_t (*tex)[4] = tex_for(color, maxz);
        uint32_t tt;
        if (fog_on)
            color = fog_color(color, maxz);
        if (dim_on)
            color = r_color_scale(color, 3);
        tt = tex ? 0 : tt_for(color);
        if (vpoly_hook) {
            /* queue-time emitter (GPU packets): the packet is written
             * once, here; r_flush only delivers the painter order. The
             * hook owner subtracts cam_y (stamped per frame), so the
             * verts pass through untouched - no second copy. */
            vpoly_hook((const fix (*)[3])verts, n, color, tt, tex);
        } else {
            for (i = 0; i < n; i++) {
                p->v[i][0] = verts[i * 3 + 0];
                p->v[i][1] = verts[i * 3 + 1] - cam_y;
                p->v[i][2] = verts[i * 3 + 2];
            }
            p->color = color;
            p->color2 = (uint16_t)tt;
            p->twotone = tt ? 1 : 0;
            p->tex = tex;
            p->n = (uint8_t)n;
            p->ncells = 0;
        }
    }
    p->depth = maxz;
    npolys++;
}

void r_poly_wall(const fix *verts, uint16_t color, int ncells,
                 fix cdx, fix cdz)
{
    RPoly *p;
    int i;
    fix maxz = -INT2FIX(32767);

    if (npolys >= MAX_POLYS)
        return;
    p = &polys[npolys];

    for (i = 0; i < 4; i++) {
        fix vz = verts[i * 3 + 2];
        if (vz > maxz)
            maxz = vz;
    }
    if (maxz < NEAR_Z)
        return;             /* face behind = its teeth are behind too */

    {
        const uint16_t (*tex)[4] = tex_for(color, maxz);
        uint32_t tt;
        if (fog_on)
            color = fog_color(color, maxz);
        if (dim_on)
            color = r_color_scale(color, 3);
        tt = tex ? 0 : tt_for(color);
        if (vwall_hook) {
            vwall_hook((const fix (*)[3])verts, color, ncells,
                       cdx, cdz, tt, tex);
        } else {
            for (i = 0; i < 4; i++) {
                p->v[i][0] = verts[i * 3 + 0];
                p->v[i][1] = verts[i * 3 + 1] - cam_y;
                p->v[i][2] = verts[i * 3 + 2];
            }
            p->color = color;
            p->color2 = (uint16_t)tt;
            p->twotone = tt ? 1 : 0;
            p->tex = tex;
            p->n = 4;
            p->ncells = (uint8_t)ncells;
            p->cdx = cdx;
            p->cdz = cdz;
        }
    }
    p->depth = maxz;
    npolys++;
}

void r_wall_quad(fix ax, fix az, fix bx, fix bz, fix ylo, fix yhi,
                 uint16_t color, int ncells, fix cdx, fix cdz)
{
    RPoly *p;
    fix maxz = az > bz ? az : bz;

    if (npolys >= MAX_POLYS)
        return;
    if (maxz < NEAR_Z)
        return;             /* face behind = its teeth are behind too */

    {
        const uint16_t (*tex)[4] = tex_for(color, maxz);
        uint32_t tt;
        if (fog_on)
            color = fog_color(color, maxz);
        if (dim_on)
            color = r_color_scale(color, 3);
        tt = tex ? 0 : tt_for(color);
        if (vwall2_hook) {
            vwall2_hook(ax, az, bx, bz, ylo, yhi, color, ncells,
                        cdx, cdz, tt, tex);
        } else {
            p = &polys[npolys];
            p->v[0][0] = ax; p->v[0][1] = ylo - cam_y; p->v[0][2] = az;
            p->v[1][0] = bx; p->v[1][1] = ylo - cam_y; p->v[1][2] = bz;
            p->v[2][0] = bx; p->v[2][1] = yhi - cam_y; p->v[2][2] = bz;
            p->v[3][0] = ax; p->v[3][1] = yhi - cam_y; p->v[3][2] = az;
            p->color = color;
            p->color2 = (uint16_t)tt;
            p->twotone = tt ? 1 : 0;
            p->tex = tex;
            p->n = 4;
            p->ncells = (uint8_t)ncells;
            p->cdx = cdx;
            p->cdz = cdz;
        }
    }
    polys[npolys].depth = maxz;
    npolys++;
}

void r_poly_model(const fix *verts, int n, uint16_t color, fix maxz)
{
    RPoly *p;
    int i;

    if (npolys >= MAX_POLYS || n < 3 || n > 4)
        return;
    if (maxz < NEAR_Z)
        return;                     /* entirely behind the camera */

    if (vmodel_hook) {
        p = &polys[npolys];
        if (fog_on)
            color = fog_color(color, maxz);
        if (dim_on)
            color = r_color_scale(color, 3);
        vmodel_hook((const fix (*)[3])verts, n, color,
                    model_c, model_s, model_ox, model_oz,
                    tt_for(color));
        p->depth = maxz;
        npolys++;
    } else {
        /* C reference: apply the transform here, exactly as the GPU
         * will, and run the normal view-space path (which recomputes
         * the same maxz from the same vz values). Models are never
         * two-tone; callers scope r_set_two_tone around walls only. */
        fix vv[4 * 3];
        for (i = 0; i < n; i++) {
            fix px = verts[i * 3 + 0];
            fix py = verts[i * 3 + 1];
            fix pz = verts[i * 3 + 2];
            vv[i * 3 + 0] = model_ox + fmul(px, model_c) + fmul(pz, model_s);
            vv[i * 3 + 1] = py;
            vv[i * 3 + 2] = model_oz + fmul(px, model_s) - fmul(pz, model_c);
        }
        r_poly_view(vv, n, color);
    }
}

void r_poly(const fix *verts, int n, uint16_t color)
{
    fix vv[4 * 3];
    int i;

    if (n < 3 || n > 4)
        return;
    for (i = 0; i < n; i++) {
        fix rx = verts[i * 3 + 0] - cam_x;
        fix rz = verts[i * 3 + 2] - cam_z;
        vv[i * 3 + 0] = fmul(rx, cam_right_x) + fmul(rz, cam_right_z);
        vv[i * 3 + 1] = verts[i * 3 + 1];   /* y offset in r_poly_view */
        vv[i * 3 + 2] = fmul(rx, cam_fwd_x) + fmul(rz, cam_fwd_z);
    }
    r_poly_view(vv, n, color);
}

void r_poly_screen(const fix *xy, int n, uint16_t color, fix layer)
{
    fix v[4 * 3];
    int i;

    if (n < 3 || n > 4)
        return;
    for (i = 0; i < n; i++) {
        fix rx = xy[i * 2 + 0] - INT2FIX(CENTER_X);
        fix ry = INT2FIX(CENTER_Y) - xy[i * 2 + 1];
        /* inverse of the projection (sub-0.01px residual error from
         * frecip's 1-ulp slack - identical on every platform) */
        v[i * 3 + 0] = fmul(rx, layer) / FOCAL;
        v[i * 3 + 1] = fmul(ry, layer) / FOCAL;
        v[i * 3 + 2] = layer;
    }
    r_poly_view(v, n, color);
}

/* ---- rasterization ------------------------------------------------ */

/*
 * Raw fills, post-clip. These are the reference implementations and
 * what the Linux build ships; a platform may substitute its own (the
 * Jaguar installs Blitter versions) but the substitutes must write
 * identical pixels - the parity boot test holds them to it.
 */
static void span_c(uint16_t *dst, int y, int x0, int x1, uint16_t c)
{
    uint16_t *p = dst + y * SCREEN_W + x0;
    uint32_t cc;
    int n = x1 - x0 + 1;

    if (((uintptr_t)p & 2) && n) {
        *p++ = c;
        n--;
    }
    cc = ((uint32_t)c << 16) | c;
    while (n >= 8) {
        uint32_t *q = (uint32_t *)p;
        q[0] = cc; q[1] = cc; q[2] = cc; q[3] = cc;
        p += 8;
        n -= 8;
    }
    while (n >= 2) {
        *(uint32_t *)p = cc;
        p += 2;
        n -= 2;
    }
    if (n)
        *p = c;
}

static void band_c(uint16_t *dst, int y0, int y1, uint16_t c)
{
    int y;
    for (y = y0; y < y1; y++)
        span_c(dst, y, 0, SCREEN_W - 1, c);
}

static r_span_fn backend_span = span_c;
static r_band_fn backend_band = band_c;

void r_set_backend(r_span_fn span, r_band_fn band)
{
    backend_span = span ? span : span_c;
    backend_band = band ? band : band_c;
}

static r_rect_fn rect_hook;

void r_set_rect(r_rect_fn fn)
{
    rect_hook = fn;
}

/* rect copy from an off-screen CRY16 buffer (title panorama scroll):
 * platform hook = Blitter on the Jaguar; the C fallback copies rows.
 * Coordinates must be pre-clipped by the caller. */
static r_copy_fn copy_hook;

void r_set_copy(r_copy_fn fn)
{
    copy_hook = fn;
}

void r_copyrect(uint16_t *fb, int dx, int dy, const uint16_t *src,
                int spitch, int sx, int sy, int w, int h)
{
    int y, x;
    if (w <= 0 || h <= 0)
        return;
    if (copy_hook) {
        copy_hook(fb, dx, dy, src, spitch, sx, sy, w, h);
        return;
    }
    for (y = 0; y < h; y++) {
        uint16_t *d = fb + (dy + y) * SCREEN_W + dx;
        const uint16_t *s = src + (sy + y) * spitch + sx;
        for (x = 0; x < w; x++)
            d[x] = s[x];
    }
}

void r_rect_screen(fix x0, fix y0, fix x1, fix y1,
                   uint16_t color, fix layer)
{
    int xa = FIX2INT(x0), ya = FIX2INT(y0);
    int xb = FIX2INT(x1), yb = FIX2INT(y1);
    int y;

    (void)layer;
    if (ya < 0) ya = 0;
    if (yb > RENDER_H) yb = RENDER_H;
    if (!sky_win_on) {
        if (xa < 0) xa = 0;
        if (xb > RENDER_W) xb = RENDER_W;
    }
    if (xa >= xb || ya >= yb)
        return;
    if (dim_on)
        color = r_color_scale(color, 3);
    if (rect_hook) {
        rect_hook(xa, ya, xb, yb, color);
        return;
    }
    if (sky_win_on) {
        int wdt = xb - xa;
        xa = sky_ring_to_screen(xa);
        xb = xa + wdt;
        if (xa < 0) xa = 0;
        if (xb > RENDER_W) xb = RENDER_W;
        if (xa >= xb)
            return;
    }
    for (y = ya; y < yb; y++)
        backend_span(fb, y, xa, xb - 1, color);
}


uint16_t r_tex_data[R_TEX_IDS][R_TEX_LEVELS][8][4];

static r_texbake_fn texbake_hook;

void r_set_texbake(r_texbake_fn fn)
{
    texbake_hook = fn;
}

void r_tex_bake(int id, uint16_t base, const int8_t (*lum)[4])
{
    int lv, r, c;

    for (r = 0; r < 8; r++)
        for (c = 0; c < 4; c++) {
            int d = lum[r][c];
            uint16_t t = d >= 0
                ? r_color_lerp(base, JRGB8(0xF8, 0xF8, 0xF0), d * 2)
                : r_color_lerp(base, 0, -d * 2);
            for (lv = 0; lv < R_TEX_LEVELS; lv++)
                r_tex_data[id][lv][r][c] =
                    r_color_lerp(t, 0, lv * 22);
        }
    if (texbake_hook)
        texbake_hook(id);
}

static r_texband_fn texband_hook;

void r_set_texband(r_texband_fn fn)
{
    texband_hook = fn;
}

void r_hband_tex(int y0, int y1, const uint16_t (*tex)[4])
{
    int x, y;

    if (y0 < 0) y0 = 0;
    if (y1 > RENDER_H) y1 = RENDER_H;
    if (y0 >= y1)
        return;
    /* dim (pause) is handled by the caller passing a dimmer level */
    if (texband_hook) {
        texband_hook(y0, y1, tex);
        return;
    }
    for (y = y0; y < y1; y++) {
        uint16_t *row = fb + y * SCREEN_W;
        const uint16_t *tr = tex[y & 7];
        for (x = 0; x < SCREEN_W; x++)
            row[x] = tr[x & 3];
    }
}

/* blend band: two tiles row-interleaved by screen-row parity - the
 * turf pattern repeats every 8 rows and 8 is even, so each pattern
 * row keeps one parity and the stride-8 fill structure is unchanged.
 * Reads as a 50% mix of adjacent shades: the floor's gradient bands
 * use it to shift gradually instead of stepping (user asked). */
static r_texband2_fn texband2_hook;

void r_set_texband2(r_texband2_fn fn)
{
    texband2_hook = fn;
}

void r_hband_tex2(int y0, int y1, const uint16_t (*ta)[4],
                  const uint16_t (*tb)[4])
{
    int x, y;

    if (y0 < 0) y0 = 0;
    if (y1 > RENDER_H) y1 = RENDER_H;
    if (y0 >= y1)
        return;
    if (texband2_hook) {
        texband2_hook(y0, y1, ta, tb);
        return;
    }
    for (y = y0; y < y1; y++) {
        uint16_t *row = fb + y * SCREEN_W;
        const uint16_t *tr = ((y & 1) ? tb : ta)[y & 7];
        for (x = 0; x < SCREEN_W; x++)
            row[x] = tr[x & 3];
    }
}

static r_retained_fn retained_hook;
static r_retained_end_fn retained_end_hook;

void r_set_retained(r_retained_fn fn, r_retained_end_fn endfn)
{
    retained_hook = fn;
    retained_end_hook = endfn;
}

int r_retained(int id, int dirty)
{
    return retained_hook ? retained_hook(id, dirty) : 1;
}

void r_retained_end(void)
{
    if (retained_end_hook)
        retained_end_hook();
}

/* Retained model-packet groups: like r_retained, but for queued
 * polygons whose view-space geometry is bit-stable across frames
 * (the carried item). The hook owner (jaguar/gpu.c) keeps the
 * packets in a persistent pool and appends their pointers on
 * replay; this side mirrors that by replaying the saved painter
 * depths, so the global sort sees the group exactly as if it had
 * been emitted. The C reference path has no hook and just re-emits
 * (identical pixels by construction - the pose is constant). */
static r_retained_fn mgroup_hook;
static r_retained_end_fn mgroup_end_hook;
static fix mg_depth[R_MG_SLOTS][R_MG_MAX];
static uint16_t mg_count[R_MG_SLOTS];
static int mg_active = -1;
static int mg_start;

void r_set_mgroup(r_retained_fn fn, r_retained_end_fn endfn)
{
    mgroup_hook = fn;
    mgroup_end_hook = endfn;
}

int r_mgroup(int id, int dirty)
{
    int i;
    if (!mgroup_hook)
        return 1;
    if (mgroup_hook(id, dirty)) {       /* capturing this frame */
        mg_active = id;
        mg_start = npolys;
        return 1;
    }
    /* replay: the hook just appended the saved packet pointers;
     * append the matching depths so counts stay in lockstep */
    for (i = 0; i < mg_count[id] && npolys < MAX_POLYS; i++)
        polys[npolys++].depth = mg_depth[id][i];
    return 0;
}

void r_mgroup_end(void)
{
    if (mg_active >= 0) {
        int i, n = npolys - mg_start;
        if (n > R_MG_MAX)
            n = R_MG_MAX;
        for (i = 0; i < n; i++)
            mg_depth[mg_active][i] = polys[mg_start + i].depth;
        mg_count[mg_active] = (uint16_t)n;
        mg_active = -1;
        if (mgroup_end_hook)
            mgroup_end_hook();
    }
}

static r_texrect_fn texrect_hook;

void r_set_texrect(r_texrect_fn fn)
{
    texrect_hook = fn;
}

void r_rect_tex(int x0, int y0, int x1, int y1, const uint16_t (*tex)[4])
{
    int x, y;

    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > RENDER_W) x1 = RENDER_W;
    if (y1 > RENDER_H) y1 = RENDER_H;
    if (x0 >= x1 || y0 >= y1)
        return;
    if (texrect_hook) {
        texrect_hook(x0, y0, x1, y1, tex);
        return;
    }
    for (y = y0; y < y1; y++) {
        uint16_t *row = fb + y * SCREEN_W;
        const uint16_t *tr = tex[y & 7];
        for (x = x0; x < x1; x++)
            row[x] = tr[x & 3];
    }
}

static r_dither_fn dither_hook;

void r_set_dither(r_dither_fn fn)
{
    dither_hook = fn;
}

void r_rect_dither(int x0, int y0, int x1, int y1, uint16_t a, uint16_t b)
{
    int x, y;

    if (y0 < 0) y0 = 0;
    if (y1 > RENDER_H) y1 = RENDER_H;
    if (!sky_win_on) {
        if (x0 < 0) x0 = 0;
        if (x1 > RENDER_W) x1 = RENDER_W;
    }
    if (x0 >= x1 || y0 >= y1)
        return;
    if (dim_on) {
        a = r_color_scale(a, 3);
        b = r_color_scale(b, 3);
    }
    if (dither_hook) {
        dither_hook(x0, y0, x1, y1, a, b);
        return;
    }
    if (sky_win_on) {
        int wdt = x1 - x0;
        x0 = sky_ring_to_screen(x0);
        x1 = x0 + wdt;
        if (x0 < 0) x0 = 0;
        if (x1 > RENDER_W) x1 = RENDER_W;
        if (x0 >= x1)
            return;
        if (x0 & 1) {           /* left-edge lane anchoring */
            uint16_t t = a;
            a = b;
            b = t;
        }
    }
    /* reference checkerboard: b on odd (x^y) parity */
    for (y = y0; y < y1; y++) {
        uint16_t *row = fb + y * SCREEN_W;
        uint16_t ca = (y & 1) ? b : a;
        uint16_t cb = (y & 1) ? a : b;
        for (x = x0; x < x1; x++)
            row[x] = (x & 1) ? cb : ca;
    }
}

void r_hband_dither(int y0, int y1, uint16_t a, uint16_t b)
{
    r_rect_dither(0, y0, RENDER_W, y1, a, b);
}

static void hline(int y, int xa, int xb, uint16_t c)
{
    int t;

    if ((unsigned)y >= SCREEN_H)
        return;
    if (xa > xb) { t = xa; xa = xb; xb = t; }
    if (xb < 0 || xa >= SCREEN_W)
        return;
    if (xa < 0) xa = 0;
    if (xb >= SCREEN_W) xb = SCREEN_W - 1;
    backend_span(fb, y, xa, xb, c);
}

/* textured span: absolute screen-aligned 4x8 tile - the reference
 * for the Jaguar's per-span tile-row fetch */
static void hline_tex(int y, int xa, int xb, const uint16_t (*tex)[4])
{
    const uint16_t *tr;
    uint16_t *row;
    int t, x;

    if ((unsigned)y >= SCREEN_H)
        return;
    if (xa > xb) { t = xa; xa = xb; xb = t; }
    if (xb < 0 || xa >= SCREEN_W)
        return;
    if (xa < 0) xa = 0;
    if (xb >= SCREEN_W) xb = SCREEN_W - 1;
    tr = tex[y & 7];
    row = fb + y * SCREEN_W;
    for (x = xa; x <= xb; x++)
        row[x] = tr[x & 3];
}

/* two-tone span: absolute (x^y) checkerboard of a/b - the reference
 * for the Jaguar's per-span SRCD pattern pick */
static void hline2(int y, int xa, int xb, uint16_t a, uint16_t b)
{
    uint16_t *row;
    int t, x;

    if ((unsigned)y >= SCREEN_H)
        return;
    if (xa > xb) { t = xa; xa = xb; xb = t; }
    if (xb < 0 || xa >= SCREEN_W)
        return;
    if (xa < 0) xa = 0;
    if (xb >= SCREEN_W) xb = SCREEN_W - 1;
    row = fb + y * SCREEN_W;
    for (x = xa; x <= xb; x++)
        row[x] = ((x ^ y) & 1) ? b : a;
}

void r_hband(int y0, int y1, uint16_t color)
{
    if (y0 < 0) y0 = 0;
    if (y1 > SCREEN_H) y1 = SCREEN_H;
    if (y0 >= y1)
        return;
    if (dim_on)
        color = r_color_scale(color, 3);
    backend_band(fb, y0, y1, color);
}

/*
 * Fill a convex screen-space polygon (verts in 16.16). Walks the two
 * edge chains from the top vertex down, filling spans between them.
 */
#define MAX_CLIP 8

static void fill_convex(const fix *sx, const fix *sy, int n,
                        uint16_t c, uint16_t c2, int twotone,
                        const uint16_t (*tex)[4])
{
    int i, itop = 0, ibot = 0;
    int yt, yb, y;
    int li, ri;                 /* current edge start, each chain */
    fix lx = 0, rx = 0, lstep = 0, rstep = 0;
    int lend = 0, rend = 0;     /* scanline where each edge expires */

    for (i = 1; i < n; i++) {
        if (sy[i] < sy[itop]) itop = i;
        if (sy[i] > sy[ibot]) ibot = i;
    }
    yt = FIX2INT(sy[itop] + 0xFFFF);    /* ceil */
    yb = FIX2INT(sy[ibot]);
    if (yt >= SCREEN_H || yb < 0 || yt > yb)
        return;
    /* walk visible rows only: near-clipped tall polys project
     * thousands of rows off screen and the walk paid for every one.
     * Bit-identical: entering an edge at row y uses the same frac
     * formula either way (fmul(a, b + k<<16) == fmul(a,b) + a*k
     * exactly, including wraparound), so on-screen spans match the
     * unclamped walk. The GPU kernel clamps identically. */
    if (yt < 0)
        yt = 0;
    if (yb >= SCREEN_H)
        yb = SCREEN_H - 1;

    li = ri = itop;
    lend = rend = yt;

    for (y = yt; y <= yb; y++) {
        while (y >= lend) {             /* advance left chain (indices -1) */
            int nx = (li + n - 1) % n;
            fix dy = sy[nx] - sy[li];
            if (li == ibot) return;
            lend = FIX2INT(sy[nx]);
            if (dy > 0) {
                /* the half-pixel sample point can sit up to 0.5px
                 * outside the edge; near-horizontal edges have huge
                 * (even fdiv-saturated) slopes, and an out-of-range
                 * frac then smears the span across the screen
                 * (user-reported streaks off wall caps and the key).
                 * Clamping frac to the edge bounds lx to its endpoint
                 * x-range with overflow-free arithmetic. */
                fix frac = INT2FIX(y) + FIX_HALF - sy[li];
                if (frac < 0) frac = 0;
                if (frac > dy) frac = dy;
                lstep = fdiv(sx[nx] - sx[li], dy);
                lx = sx[li] + fmul(lstep, frac);
            } else {
                lx = sx[nx];
                lstep = 0;
            }
            li = nx;
        }
        while (y >= rend) {             /* advance right chain (indices +1) */
            int nx = (ri + 1) % n;
            fix dy = sy[nx] - sy[ri];
            if (ri == ibot) return;
            rend = FIX2INT(sy[nx]);
            if (dy > 0) {
                fix frac = INT2FIX(y) + FIX_HALF - sy[ri];
                if (frac < 0) frac = 0;
                if (frac > dy) frac = dy;
                rstep = fdiv(sx[nx] - sx[ri], dy);
                rx = sx[ri] + fmul(rstep, frac);
            } else {
                rx = sx[nx];
                rstep = 0;
            }
            ri = nx;
        }
        {
            int xa = FIX2INT(lx), xb = FIX2INT(rx);
            /* CRY Gouraud (mirrors the GPU kernel): ramp the Y byte down the
             * face from baseY at the top toward the bottom, chroma preserved -
             * smooth vertical shading, no black edges. */
            int yy = (c & 0xFF) - ((y - yt) >> 2);
            uint16_t cc;
            if (yy < 0) yy = 0;
            cc = (uint16_t)((c & 0xFF00) | yy);
            if (tex)
                hline_tex(y, xa, xb, tex);
            else if (twotone)
                hline2(y, xa, xb, c, c2);
            else
                hline(y, xa, xb, cc);
        }
        lx += lstep;
        rx += rstep;
    }
}

/*
 * Sutherland-Hodgman clip against one frustum plane. Plane 0 is the
 * near plane (z >= NEAR), planes 1/2 are the lateral frustum edges
 * (vx >= -vz, vx <= vz - with FOCAL == CENTER_X those are exactly the
 * screen borders). Lateral clipping is required, not cosmetic: long
 * merged wall runs put endpoints far outside the view cone, and the
 * old projection clamp warped them into bowties at corners.
 */
static fix plane_d(const fix *v, int plane)
{
    if (plane == 0)
        return v[2] - NEAR_Z;
    if (plane == 1)
        return v[0] + v[2];
    return v[2] - v[0];
}

static int clip_plane(const fix in[][3], int n, fix out[][3], int plane)
{
    int i, m = 0;
    for (i = 0; i < n; i++) {
        const fix *a = in[i];
        const fix *b = in[(i + 1) % n];
        fix da = plane_d(a, plane);
        fix db = plane_d(b, plane);
        int ain = da >= 0;
        int bin = db >= 0;
        if (ain) {
            out[m][0] = a[0]; out[m][1] = a[1]; out[m][2] = a[2];
            m++;
        }
        if (ain != bin) {
            fix t = fdiv(da, da - db);
            out[m][0] = a[0] + fmul(t, b[0] - a[0]);
            out[m][1] = a[1] + fmul(t, b[1] - a[1]);
            out[m][2] = a[2] + fmul(t, b[2] - a[2]);
            m++;
        }
        /* bounds guard only: convex output is at most n+1 per pass
         * (max 7 here), so this never fires for valid input. The old
         * m >= MAX_CLIP-1 threshold truncated legitimate 7-vertex
         * results mid-loop - dropped corners on close-up walls you
         * could see straight through (user-reported, blue maze). */
        if (m >= MAX_CLIP)
            break;
    }
    return m;
}

static void draw_one(const fix (*v)[3], int nv,
                     uint16_t color, uint16_t c2, int twotone,
                     const uint16_t (*tex)[4])
{
    fix clipped[MAX_CLIP][3], clip2[MAX_CLIP][3];
    fix sx[MAX_CLIP], sy[MAX_CLIP];
    int i, n;
    fix area;

    n = clip_plane(v, nv, clipped, 0);
    if (n < 3)
        return;
    n = clip_plane((const fix (*)[3])clipped, n, clip2, 1);
    if (n < 3)
        return;
    n = clip_plane((const fix (*)[3])clip2, n, clipped, 2);
    if (n < 3)
        return;

    for (i = 0; i < n; i++) {
        /* one divide per vertex: 1/z then multiply (z >= NEAR_Z here) */
        fix inv = frecip(clipped[i][2]);
        fix rx = fmul(clipped[i][0], inv);
        fix ry = fmul(clipped[i][1], inv);
        /* pure overflow guards: lateral clip bounds |rx| <= 1, and
         * after the near clip |ry| <= maxheight/NEAR < 16 always */
        if (rx >  INT2FIX(16)) rx =  INT2FIX(16);
        if (rx < -INT2FIX(16)) rx = -INT2FIX(16);
        if (ry >  INT2FIX(16)) ry =  INT2FIX(16);
        if (ry < -INT2FIX(16)) ry = -INT2FIX(16);
        sx[i] = INT2FIX(CENTER_X) + rx * FOCAL;
        sy[i] = INT2FIX(CENTER_Y + pitch_px) - ry * FOCAL;
    }

    /* backface cull: signed area must be positive (CCW front, y down) */
    area = 0;
    for (i = 0; i < n; i++) {
        int j = (i + 1) % n;
        area += fmul(sx[i] >> 6, sy[j] >> 6) - fmul(sx[j] >> 6, sy[i] >> 6);
    }
    if (area <= 0)
        return;

    fill_convex(sx, sy, n, color, c2, twotone, tex);
}

static void draw_poly(const RPoly *p)
{
    draw_one((const fix (*)[3])p->v, p->n, p->color,
             p->color2, p->twotone, p->tex);

    if (p->ncells) {
        /* battlement teeth, generated at draw time from the face's
         * top edge - identical quads to the old per-tooth queueing
         * (same fmul interpolation), drawn right after their wall.
         * The GPU kernel reproduces this generation exactly. */
        fix cx0 = p->v[0][0], cz0 = p->v[0][2];
        fix yhi = p->v[2][1];
        fix ty = yhi + R_TOOTH_HEIGHT;
        fix t4[4][3];
        int cell, t;

        for (cell = 0; cell < p->ncells; cell++) {
            for (t = 0; t < 2; t++) {
                fix f0 = (FIX_ONE / 8) + t * (FIX_ONE / 2);
                fix f1 = f0 + (FIX_ONE / 4);
                fix x0 = cx0 + fmul(p->cdx, f0);
                fix z0 = cz0 + fmul(p->cdz, f0);
                fix x1 = cx0 + fmul(p->cdx, f1);
                fix z1 = cz0 + fmul(p->cdz, f1);
                t4[0][0] = x0; t4[0][1] = yhi; t4[0][2] = z0;
                t4[1][0] = x1; t4[1][1] = yhi; t4[1][2] = z1;
                t4[2][0] = x1; t4[2][1] = ty;  t4[2][2] = z1;
                t4[3][0] = x0; t4[3][1] = ty;  t4[3][2] = z0;
                draw_one((const fix (*)[3])t4, 4, p->color,
                         p->color2, p->twotone, p->tex);
            }
            cx0 += p->cdx;
            cz0 += p->cdz;
        }
    }
}

void r_flush(void)
{
    static uint32_t skey[MAX_POLYS];
    int i, j;

    /* bucketed painter sort on packed keys: depth (max ~58 units,
     * 22 bits, sign-free since depth >= NEAR) in the top bits, the
     * inverted queue index below so equal depths draw in queue
     * order. Chain into 128 quarter-unit depth buckets, then
     * insertion-sort each small bucket on the full key - the total
     * order is identical to a full descending sort, at a fraction
     * of the shell sort's compares. */
    {
        static int16_t bhead[128];
        static int16_t bnext[MAX_POLYS];
        int b;
        for (b = 0; b < 128; b++)
            bhead[b] = -1;
        for (i = 0; i < npolys; i++) {
            uint32_t key = ((uint32_t)polys[i].depth << 9)
                         | (uint32_t)(MAX_POLYS - 1 - i);
            skey[i] = key;
            b = (int)(key >> 24);
            if (b > 127)
                b = 127;
            bnext[i] = bhead[b];
            bhead[b] = (int16_t)i;
        }
        j = 0;
        for (b = 127; b >= 0; b--) {
            int e = bhead[b], start = j;
            for (; e >= 0; e = bnext[e]) {
                /* insertion by full key, descending */
                int k2 = j++;
                while (k2 > start &&
                       skey[order[k2 - 1]] < skey[e]) {
                    order[k2] = order[k2 - 1];
                    k2--;
                }
                order[k2] = (uint16_t)e;
            }
        }
    }
    if ((vpoly_hook || voxface_hook) && order_hook) {
        /* packets were written at queue time; hand over the order */
        order_hook(order, npolys);
        return;
    }
    for (i = 0; i < npolys; i++)
        draw_poly(&polys[order[i]]);
}

/* test probe: polys queued by the last frame (renderat-style rigs) */
int r_dbg_npolys(void)
{
    return npolys;
}
