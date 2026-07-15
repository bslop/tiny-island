#ifndef CORE_RENDER_H
#define CORE_RENDER_H

#include <stdint.h>
#include "fixed.h"

/*
 * Flat-shaded polygon renderer - the reference implementation.
 *
 * Pure portable C, shared by every target. The Linux harness runs it
 * as-is; the Jaguar replaces the raster backend (Blitter spans, then
 * GPU transforms) but consumes identical geometry, so this renderer
 * defines correct output for all of them.
 *
 * World space: x east, y up, z south. One maze cell = 1.0 (FIX_ONE).
 * Submit convex world-space polygons (3 or 4 verts, CCW seen from the
 * front); they are transformed immediately and queued, then depth
 * sorted and rasterized by r_flush().
 */

#define RENDER_W 320
#define RENDER_H 240

/*
 * Framebuffer pixels are Jaguar 16bpp RGB ("RBG" ordering) on every
 * platform - the Linux harness converts on present, never the core:
 *   bits 15-11 = red, bits 10-6 = blue, bits 5-0 = green
 */
#define JRGB(r, g, b) \
    ((uint16_t)((((r) & 0x1F) << 11) | (((b) & 0x1F) << 6) | ((g) & 0x3F)))
#define JRGB8(r, g, b) JRGB((r) >> 3, (g) >> 2, (b) >> 3)

void r_begin(uint16_t *framebuffer);
void r_set_camera(fix x, fix y, fix z, uint8_t yaw);

/* Vertical look (screen-space horizon shear): shift the projected
 * horizon by px screen pixels. 0 = level. Positive looks down. Reset
 * to 0 before drawing HUD/screen-space geometry. */
void r_set_pitch(int px);

/*
 * Raster backend hooks. Arguments arrive clipped to the framebuffer;
 * span fills [x0,x1] inclusive on line y, band fills rows [y0,y1).
 * Replacements (Jaguar: Blitter) must write the same pixels as the
 * built-in C fills - the parity boot test enforces it. Passing NULL
 * restores a default.
 */
typedef void (*r_span_fn)(uint16_t *fb, int y, int x0, int x1,
                          uint16_t color);
typedef void (*r_band_fn)(uint16_t *fb, int y0, int y1, uint16_t color);
void r_set_backend(r_span_fn span, r_band_fn band);

/* View-polygon hook: called once per accepted polygon AT QUEUE TIME
 * (emission order, not painter order), view space, BEFORE near-clip/
 * projection/winding - and before the camera height is subtracted
 * from y (the hook owner does that too; the Jaguar kernel gets cam_y
 * in the frame header). The order hook below delivers the painter
 * order at flush. Install both or neither; the pair must produce the
 * same pixels as the built-in C pipeline (parity-checked). NULL
 * restores the C path. */
typedef void (*r_vpoly_fn)(const fix (*v)[3], int n, uint16_t color,
                           uint32_t tt, const uint16_t (*tex)[4]);
void r_set_vpoly(r_vpoly_fn fn);

/* queue-time hook for r_poly_wall (teeth metadata rides the packet) */
typedef void (*r_vwall_fn)(const fix (*v)[3], uint16_t color,
                           int ncells, fix cdx, fix cdz, uint32_t tt,
                           const uint16_t (*tex)[4]);
void r_set_vwall(r_vwall_fn fn);
/* fused-wall hook: scalar corners straight to the packet writer */
typedef void (*r_vwall2_fn)(fix ax, fix az, fix bx, fix bz,
                            fix ylo, fix yhi, uint16_t color,
                            int ncells, fix cdx, fix cdz,
                            uint32_t tt, const uint16_t (*tex)[4]);
void r_set_vwall2(r_vwall2_fn fn);

/* Two-tone textured fills: while enabled, queued polys rasterize as
 * an absolute (x^y) checkerboard of their color and a derived second
 * tone, fog applied to both. Mode 1 = stone (6/8-darkened partner,
 * walls); mode 2 = metal (partner pushed toward white - polished
 * sparkle, model path included); 0 = off. Costs the GPU two SRAM
 * slot writes per poly and a phase pick per span - no per-pixel
 * work. tt at the hooks = 0x10000 | colorB when on, 0 when off. */
void r_set_two_tone(int mode);

/* Textured walls: while registered, queued wall/world polys whose
 * (pre-fog) color matches ca/cb render from the baked tile ida/idb
 * at the fog level of their depth - REAL texels, no per-pixel math
 * (the Blitter paints tile rows; see r_tex_bake). id 0 clears. */
void r_set_textures(int ida, uint16_t ca, int idb, uint16_t cb);

/* queue-time hook for r_poly_model: verts are MODEL space, the
 * transform rides the packet and the GPU applies it (4 fmuls per
 * vertex it does for free while the 68k builds the next frame) */
typedef void (*r_vmodel_fn)(const fix (*v)[3], int n, uint16_t color,
                            fix c, fix s, fix ox, fix oz, uint32_t tt);
void r_set_vmodel(r_vmodel_fn fn);

/* Painter order for queue-time emitters: r_flush calls this once with
 * the depth-sorted indices (far to near) of the polygons it announced
 * through the vpoly hook this frame, instead of drawing them. */
typedef void (*r_order_fn)(const uint16_t *order, int n);
void r_set_order(r_order_fn fn);

/* camera height, for stamping into the GPU frame header */
fix r_view_cam_y(void);

/* verts = n * 3 fix values (x,y,z), world space, convex, CCW front */
void r_poly(const fix *verts, int n, uint16_t color);

/*
 * Voxel face path. When a voxel hook is installed (the Jaguar GPU), a
 * face is emitted as just its block coordinate + face id + color - the
 * GPU expands that to four world-space corners AND transforms them, so
 * the 68000 writes two words and never multiplies a vertex. `depth` is
 * the caller's integer painter key (the GPU owns ordering). Returns 1 if
 * the hook consumed it; 0 means the caller should render it on the CPU
 * (build the quad + r_poly - the Linux / GPU-off path). face ids match
 * core/block.h FACE_*.
 */
typedef void (*r_voxface_fn)(int bx, int by, int bz, int face,
                             uint16_t color, fix depth);
void r_set_voxface(r_voxface_fn fn);
int r_voxface(int bx, int by, int bz, int face, uint16_t color, fix depth);

/*
 * Whole-world voxel walk hook. When installed (the Jaguar GPU), the
 * 68000 does NOT walk the face pool at all - it just hands the eye
 * position to the hook, which stashes the camera for Tom; Tom itself
 * iterates the pool and rasterizes. Returns 1 if consumed (the caller
 * emits nothing), 0 if the caller should stream the pool on the CPU
 * (Linux / GPU-off).
 */
typedef void (*r_voxwalk_fn)(fix ex, fix ey, fix ez);
void r_set_voxwalk(r_voxwalk_fn fn);
int r_voxwalk(fix ex, fix ey, fix ez);

/* camera position + pitch, for stamping the GPU frame header */
fix r_view_cam_x(void);
fix r_view_cam_z(void);
int r_view_pitch(void);

/* Same, but x/z are already transformed to view space (e.g. via a
 * caller-side corner cache); y is still world height - the camera
 * height is subtracted here. Linear transforms preserve winding, so
 * vertex order rules are unchanged. */
void r_poly_view(const fix *verts, int n, uint16_t color);

/* A wall face (4 view-space verts like r_poly_view) that owns its
 * battlement teeth: ncells tooth-pairs are generated AT DRAW TIME,
 * right after the face, from the per-cell step (cdx,cdz) along the
 * top edge - one queue entry, one sort key, one packet for the whole
 * strip (the Jaguar kernel regenerates the teeth on the GPU; the C
 * reference draws the identical quads). ncells == 0 = no teeth. */
/* fused wall emitter: the quad IS (a,ylo)(b,ylo)(b,yhi)(a,yhi) with
 * corner view coords passed as scalars - no intermediate vertex
 * array, and the painter depth is just max(az, bz). ncells > 0 makes
 * it a battlement face (teeth payload). Replaces the v[12] round
 * trip wall_face used to build per face. */
void r_wall_quad(fix ax, fix az, fix bx, fix bz, fix ylo, fix yhi,
                 uint16_t color, int ncells, fix cdx, fix cdz);
void r_poly_wall(const fix *verts, uint16_t color, int ncells,
                 fix cdx, fix cdz);

/* the tooth rises this far above the wall top (shared with the GPU
 * kernel, which has its own equate - keep them equal) */
#define R_TOOTH_HEIGHT (FIX_ONE * 3 / 10)

/* Model-space polygon path: set the fused rotation (c = cos, s = sin
 * of model+camera yaw) and view-space origin once per model, then
 * submit polys in MODEL coordinates. The transform per vertex is
 *   vx = ox + fmul(px,c) + fmul(pz,s)
 *   vy = py                       (cam height subtracted downstream)
 *   vz = oz + fmul(px,s) - fmul(pz,c)
 * On the Jaguar the GPU applies it (the packet carries c,s,ox,oz);
 * the C reference applies it here, identically. maxz is the painter
 * key: the caller computes it with the vz formula above over the
 * poly's verts (models reuse per-vertex vz across flank/rim polys,
 * which is the whole point - half the 68k multiplies). */
void r_model_begin(fix c, fix s, fix ox, fix oz);
void r_poly_model(const fix *verts, int n, uint16_t color, fix maxz);

/* Camera y, exposed so emission code can pre-cull in view space */
#define R_NEAR_Z (FIX_ONE / 4)

void r_flush(void);

/* Direct 2D fills, used for sky/floor bands */
void r_hband(int y0, int y1, uint16_t color);

/*
 * Queue a polygon given in SCREEN coordinates (16.16 pixels, vertex
 * order clockwise on screen), placed on a constant-depth layer.
 * Internally inverse-projected to view space so it flows through the
 * normal pipeline (and the Jaguar's GPU packets) - the title screen
 * and the 2D game mode are drawn entirely with these. Smaller layer
 * values paint later (nearer). Requires r_set_camera(0,0,0,0) first.
 */
void r_poly_screen(const fix *xy, int n, uint16_t color, fix layer);

/* Axis-aligned screen rectangle, drawn IMMEDIATELY (before queued
 * polygons) with exact integer fills - x in [x0>>16, x1>>16), y
 * likewise. Menus and 2D walls are made of these; routing them
 * through the polygon pipeline cost a full clip/project/walk per
 * rect and made the title menu crawl. The layer argument orders
 * rects only against other rects (they paint in call order). */
void r_rect_screen(fix x0, fix y0, fix x1, fix y1,
                   uint16_t color, fix layer);

/* Platform fast path for r_rect_screen (the Jaguar emits GPU rect
 * packets). Coordinates arrive clipped, x1/y1 exclusive. */
typedef void (*r_rect_fn)(int x0, int y0, int x1, int y1,
                          uint16_t color);
void r_set_rect(r_rect_fn fn);

/* Rect copy from an off-screen CRY16 buffer into the framebuffer (the
 * title panorama scroll). Platform hook (Jaguar: Blitter pixel-mode
 * copy); without one, C row copies. Caller pre-clips; w/h in pixels. */
typedef void (*r_copy_fn)(uint16_t *fb, int dx, int dy,
                          const uint16_t *src, int spitch,
                          int sx, int sy, int w, int h);
void r_set_copy(r_copy_fn fn);
void r_copyrect(uint16_t *fb, int dx, int dy, const uint16_t *src,
                int spitch, int sx, int sy, int w, int h);

/* Scale an RBG16 color to num/8 brightness (0..8). */
uint16_t r_color_scale(uint16_t c, int num8);

/* Blend two RBG16 colors, k = 0..256 toward b. */
uint16_t r_color_lerp(uint16_t a, uint16_t b, int k);

/*
 * Real (if small) textures: 4x8 texel tiles, screen-aligned - pixel
 * (x,y) shows texel [y&7][x&3]. Authored as signed luminance deltas
 * over a base color and baked per fog level (the Blitter paints them
 * from its 4-pixel pattern phrase, one row per scanline; the C fill
 * below is the reference). Eight levels ramp smoothly
 * from near/full (0) to far/darkest (7).
 */
#define R_TEX_IDS    5
#define R_TEX_LEVELS 8
#define R_TEX_GRASS   1
#define R_TEX_STONE_B 2
#define R_TEX_STONE_D 3
#define R_TEX_GRASS2  4         /* wind-bent blades variant */
extern uint16_t r_tex_data[R_TEX_IDS][R_TEX_LEVELS][8][4];
void r_tex_bake(int id, uint16_t base, const int8_t (*lum)[4]);
/* platform hook: called after a bake so the Jaguar can rebuild its
 * rotation-expanded Blitter copies */
typedef void (*r_texbake_fn)(int id);
void r_set_texbake(r_texbake_fn fn);

/* textured full-width band: rows y0..y1 painted from tex (one fog
 * level's 8x4 baked tile) */
void r_hband_tex(int y0, int y1, const uint16_t (*tex)[4]);
typedef void (*r_texband_fn)(int y0, int y1, const uint16_t (*tex)[4]);
void r_set_texband(r_texband_fn fn);
/* blend band: tiles row-interleaved by screen-row parity (50% mix of
 * adjacent shades - gradual floor gradients) */
void r_hband_tex2(int y0, int y1, const uint16_t (*ta)[4],
                  const uint16_t (*tb)[4]);
typedef void (*r_texband2_fn)(int y0, int y1, const uint16_t (*ta)[4],
                              const uint16_t (*tb)[4]);
void r_set_texband2(r_texband2_fn fn);

/* textured rect (cloud shadows: the same turf tile a level darker,
 * so the texture runs seamlessly under the shadow) */
void r_rect_tex(int x0, int y0, int x1, int y1,
                const uint16_t (*tex)[4]);
typedef void (*r_texrect_fn)(int x0, int y0, int x1, int y1,
                             const uint16_t (*tex)[4]);
void r_set_texrect(r_texrect_fn fn);

/*
 * Retained fill blocks: sky strips, floor bands, sun, clouds - their
 * packets barely change frame to frame, so the Jaguar captures each
 * element's packets once and replays pointers until the caller says
 * it's dirty. Usage per element, in paint order:
 *   if (r_retained(id, dirty)) { ...draw the element... }
 *   r_retained_end();
 * The C reference always returns 1 (it just draws - no cache), so
 * parity also polices the dirty flags: a missed dependency renders
 * stale on the Jaguar and the boot gate lights up. Only pattern
 * fills (bands/rects/dithers/textures) may be retained - polys no.
 */
#define RB_STRIPS  0
#define RB_NIGHT   1
#define RB_SUN     2
#define RB_CLOUDS  3
#define RB_FLOOR   4
#define RB_SHADOWS 5
#define RB_STORM   6            /* black-castle cloud decks: its own
                                 * slot - reusing RB_STRIPS would
                                 * replay the day sky's stale capture
                                 * when the room changes under an
                                 * unchanged dirty signature */
#define RB_BROOMS  7            /* backrooms fluorescent ceiling */
#define RB_COUNT   8
int r_retained(int id, int dirty);
void r_retained_end(void);
typedef int (*r_retained_fn)(int id, int dirty);
typedef void (*r_retained_end_fn)(void);
void r_set_retained(r_retained_fn fn, r_retained_end_fn endfn);

/* Retained model-packet groups: r_retained's polygon cousin, for
 * models whose view-space geometry is bit-stable across frames (the
 * carried item rides the player, so its pose is a constant). Same
 * bracket pattern: if r_mgroup returns nonzero, emit the model; the
 * hook owner captures the packets and replays them on later frames
 * at zero emission cost. Pass dirty when the model's appearance
 * changes (kind, pause dim). No hook (Linux) = always emit. */
#define R_MG_HELD  0
#define R_MG_SLOTS 1
#define R_MG_MAX   48
int r_mgroup(int id, int dirty);
void r_mgroup_end(void);
void r_set_mgroup(r_retained_fn fn, r_retained_end_fn endfn);

/* Sky window: while on, r_rect_screen / r_rect_dither x coords are
 * RING coordinates on the 1280px sky ring; the renderer places them
 * in the current yaw window (GPU: per frame in the kernel, so
 * retained sky replays at any heading; C: at draw time). */
void r_sky_window(int on);
void r_set_skymode(void (*fn)(int on));

/* test/telemetry probe: polygons queued by the current frame */
int r_dbg_npolys(void);

/* Checkerboard-dithered fills (immediate, like r_rect_screen): pixel
 * (x,y) gets b when ((x ^ y) & 1) else a - absolute screen parity, so
 * adjacent dithered areas mesh. The Jaguar draws them as pairs of
 * 2-row-stride Blitter fills with a two-pixel pattern in B_SRCD; the
 * C fill below is the reference. Integer pixel coords, y1/x1
 * exclusive, clipped here. */
void r_rect_dither(int x0, int y0, int x1, int y1,
                   uint16_t a, uint16_t b);
void r_hband_dither(int y0, int y1, uint16_t a, uint16_t b);
typedef void (*r_dither_fn)(int x0, int y0, int x1, int y1,
                            uint16_t a, uint16_t b);
void r_set_dither(r_dither_fn fn);

/* Depth fog: when enabled, queued polygons darken with their view
 * depth (applied once per poly at queue time, so the raster path -
 * and the GPU packets - just see darker colors). The Enhanced mode's
 * signature look; set it per frame before drawing. */
void r_set_fog(int on);
/* fog introspection for emitters that hoist the per-poly fog lerp:
 * models pre-fog their palette ONCE at the model's depth and emit
 * with fog off (a model spans a fraction of a fog step, so per-poly
 * fog bought nothing but ~50 r_color_lerp calls a frame) */
int r_fog_active(void);
uint16_t r_fog_apply(uint16_t c, fix z);

/* Global dim (pause): scales every emitted color - polys, bands and
 * rects - to 3/8 brightness at the moment it is queued. Toggle off
 * before drawing overlay text so it stays bright. */
void r_set_dim(int on);

/* Camera forward/right vectors, exposed for movement code */
extern fix cam_fwd_x, cam_fwd_z, cam_right_x, cam_right_z;

/* camera yaw + world->view helper, for fused model transforms */
uint8_t r_view_yaw(void);
void r_view_origin(fix x, fix z, fix *vx, fix *vz);

/* Project a world point to screen pixels + view depth (for mobs / selection).
 * Returns 0 if behind the near plane. Uses the current r_set_camera/r_set_pitch. */
int r_project(fix wx, fix wy, fix wz, int *sx, int *sy, fix *depth);

#endif
