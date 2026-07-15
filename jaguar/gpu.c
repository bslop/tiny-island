/*
 * gpu.c - voxel GPU driver (68000 side). The 68000 renders NOTHING.
 *
 * Each frame the 68000 only fills a small SCALAR param block (camera
 * basis, camera block, radius, pool pointers, band colors) and kicks
 * Tom. Tom draws the sky/ground bands, WALKS the exposed-face pool
 * itself (world.c world_face_pool / world_col_start), transforms,
 * clips, projects, winding-culls, edge-walks, fills, and draws the HUD.
 * No packet list, no per-face 68000 work.
 *
 * BigPEmu facts honoured (per the shared Jaguar porting notes): GPU on its own host thread -
 * handshake via a DRAM mailbox; a store to G_CTRL doesn't halt it under
 * BigPEmu, so restart G_PC every frame; poll the mailbox sparsely with a
 * register-only delay so a tight DRAM poll doesn't starve Tom's thread.
 */
#include "jaguar.h"
#include "render.h"
#include "world.h"
#include "game.h"
#include "gpu.h"

#define G_PC     REG32(0xF02110)
#define G_CTRL   REG32(0xF02114)
#define G_SRAM   0xF03000u
#define G_PARAMS 0xF03F00u             /* matches PARAMS in gpu_span.gas */

#define MAGIC_DONE  0x7151D05Eu
/* Tom<->68000 "frame done" mailbox. Kept in BSS (HIGH DRAM) rather than the old
 * fixed 0x3F40: that address sits in the GameDrive BIOS's low-DRAM scratch band
 * (~$2000-$3FFF), which the title-music SD streaming (GD_FRead) disturbs -> the
 * handshake was corrupted, gpu_sync timed out, and Tom's world render went black
 * the moment audio ran. Tom gets this address dynamically (G_PARAMS+4), so
 * relocating it is transparent to the kernel. */
static volatile uint32_t g_mailbox[4] __attribute__((aligned(16)));
#define MAILBOX g_mailbox

#ifndef VOX_RADIUS
#define VOX_RADIUS 6
#endif

/* param block layout (see gpu_span.gas) */
#define P_WORDS 20
static uint32_t param[2][P_WORDS] __attribute__((aligned(16)));
static int pk_cur;
static int gpu_ok;
static uint16_t timeouts, last_spans;

/* stashed per-frame scalars (the 68000's only render-related output) */
static uint32_t h_camx, h_camz, h_camy, h_rgx, h_rgz, h_fwx, h_fwz, h_centy;
static int cam_bx, cam_bz;
static uint32_t sky_c32, gnd_c32;
static int horizon_y;

extern const uint8_t gpu_kernel[], gpu_kernel_end[];

static void gpu_upload(void)
{
    const uint32_t *src = (const uint32_t *)gpu_kernel;
    uint32_t n = (uint32_t)(gpu_kernel_end - gpu_kernel) / 4;
    volatile uint32_t *dst = (volatile uint32_t *)G_SRAM;
    uint32_t i;

    G_CTRL = 0;
    for (i = 0; i < n; i++)
        dst[i] = src[i];
    *(volatile uint32_t *)(G_PARAMS + 4) = (uint32_t)MAILBOX;
}

static void gpu_start(uint32_t *buf)
{
    G_CTRL = 0;
    *(volatile uint32_t *)G_PARAMS = (uint32_t)buf;
    MAILBOX[0] = 0;
    MAILBOX[1] = 0;
    G_PC = G_SRAM;
    G_CTRL = 1;
}

/* wait WITHOUT busy-polling DRAM (register-only delay between reads) */
static int gpu_wait_done(uint32_t rounds)
{
    uint32_t r;
    for (r = 0; r < rounds; r++) {
        uint32_t d = 120;
        if (MAILBOX[0] == MAGIC_DONE)
            return 1;
        __asm__ volatile ("1: subq.l #1,%0; bne 1b" : "+d"(d) : : "cc");
    }
    G_CTRL = 0;
    timeouts++;
    return 0;
}

/* ---- hooks: the 68000 only STASHES scalars, never draws ---------- */

/* sky/ground bands arrive as r_hband -> backend_band. First (y0==0) is
 * the sky (its y1 is the horizon); the second is the ground. */
static void gpu_emit_band(uint16_t *fb, int y0, int y1, uint16_t color)
{
    uint32_t c = ((uint32_t)color << 16) | color;
    (void)fb;
    if (y0 == 0) {
        sky_c32 = c;
        horizon_y = y1;
    } else {
        gnd_c32 = c;
    }
}

/* world_render hands us the eye position; snapshot the player camera
 * (draw_hud resets it to the origin afterwards) for Tom's frame header. */
static void gpu_voxwalk(fix ex, fix ey, fix ez)
{
    h_camx = (uint32_t)r_view_cam_x();
    h_camz = (uint32_t)r_view_cam_z();
    h_camy = (uint32_t)r_view_cam_y();
    h_rgx  = (uint32_t)cam_right_x;
    h_rgz  = (uint32_t)cam_right_z;
    h_fwx  = (uint32_t)cam_fwd_x;
    h_fwz  = (uint32_t)cam_fwd_z;
    h_centy = (uint32_t)((120 + r_view_pitch()) << 16);
    cam_bx = (int)(ex >> 16);
    cam_bz = (int)(ez >> 16);
}

int gpu_init(void)
{
    uint32_t i;
    for (i = 0; i < P_WORDS; i++)
        param[0][i] = 0;                    /* radius 0 = empty selftest */
    gpu_upload();
    gpu_start(param[0]);
    gpu_ok = gpu_wait_done(100000);
    if (gpu_ok) {
        r_set_voxwalk(gpu_voxwalk);
        r_set_backend(0, gpu_emit_band);
    }
    return gpu_ok;
}

void gpu_frame_begin(void)
{
    if (!gpu_ok)
        return;
    pk_cur ^= 1;
}

void gpu_sync(void)
{
    if (!gpu_ok)
        return;
    if (gpu_wait_done(400000))
        last_spans = (uint16_t)MAILBOX[2];
}

void gpu_kick(uint16_t *fb)
{
    uint32_t *p;
    if (!gpu_ok)
        return;
    p = param[pk_cur];
    p[0]  = (uint32_t)fb;
    p[1]  = h_camx;
    p[2]  = h_camz;
    p[3]  = h_camy;
    p[4]  = h_rgx;
    p[5]  = h_rgz;
    p[6]  = h_fwx;
    p[7]  = h_fwz;
    p[8]  = h_centy;
    p[9]  = (uint32_t)cam_bx;
    p[10] = (uint32_t)cam_bz;
    p[11] = (uint32_t)g_render_radius;   /* runtime (world.c) - title widens it */
    p[12] = (uint32_t)world_active_pool();   /* full pool, or the title's   */
    p[13] = (uint32_t)world_active_cols();   /* cave-free surface copy      */
    p[14] = (uint32_t)horizon_y;
    p[15] = sky_c32;
    p[16] = gnd_c32;
    gpu_start(p);
}

uint32_t gpu_status(void)
{
    return ((uint32_t)timeouts << 16) | last_spans;
}

/* Halt Tom (title-time GD GPU-read path: the GameDrive BIOS installs its
 * own read blob over the voxel kernel; call gpu_init() afterwards to
 * re-upload the kernel + selftest before any world render). */
void gpu_halt(void)
{
    G_CTRL = 0;
}

/* --- GameDrive GPU-read environment (title streaming) --------------------
 * The JagGD BIOS GPU file path is INTERRUPT-driven (official README): the
 * BIOS installs a 224-byte handler in GPU RAM and patches the GPU
 * interrupt table; the cart then raises the external interrupt (Jerry
 * J_EXTENA -> Tom's "DSP" interrupt) and the handler moves 32 bytes per
 * interrupt. A HALTED GPU takes no interrupts - GD_FRead(GPU) then spins
 * forever (hardware-confirmed hang, 2026-07-07). So the GPU must run an
 * idle host with G_DSPENA set. Layout: vectors $F03000-$F0304F (BIOS
 * patches the DSP vector $F03010), handler blob at $F03080 (caller passes
 * that to GD_InitGPURead), idle host at $F03180 (gpu_idle.gas - selects
 * register bank 1 so the FAST handler owns the interrupt bank, sets
 * G_DSPENA, spins). Call order: gpu_halt() -> GD_InitGPURead($F03080,
 * FAST) -> gpu_gdread_start(). On title exit: gpu_gdread_stop() +
 * gpu_init(). */
extern const uint8_t gpu_idle_kernel[], gpu_idle_kernel_end[];
#define JINTCTRL  (*(volatile uint16_t *)0xF10020u)
#define J_EXTENA  0x0001u
#define IDLE_ORG  0xF03180u

void gpu_gdread_start(void)
{
    const uint32_t *src = (const uint32_t *)gpu_idle_kernel;
    uint32_t n = (uint32_t)(gpu_idle_kernel_end - gpu_idle_kernel + 3) / 4;
    volatile uint32_t *dst = (volatile uint32_t *)IDLE_ORG;
    uint32_t i;

    G_CTRL = 0;
    for (i = 0; i < n; i++)
        dst[i] = src[i];
    JINTCTRL = J_EXTENA;        /* Jerry: let the cart's EINT through   */
    G_PC = IDLE_ORG;
    G_CTRL = 1;                 /* host sets G_DSPENA | REGPAGE itself  */
}

void gpu_gdread_stop(void)
{
    JINTCTRL = 0;               /* gate the cart interrupt off again    */
    G_CTRL = 0;
}

uint32_t gpu_faces(void)
{
    return MAILBOX[3];                      /* faces walked (kernel) */
}
