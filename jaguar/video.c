/*
 * video.c - display setup, object list, double buffering
 *
 * Video timing and OP object construction are ported from the standard Jaguar
 * display-setup code
 * - proven on BigPEmu and real hardware. Key facts inherited from
 * there (do not "fix" without retesting):
 *   - CONFIG bit 4 selects NTSC (1) / PAL (0) timing
 *   - HDE = (width/2 - 1) | $400, HDB1/2 = hmid - width/2 + 4
 *   - VDE is programmed $FFFF; the computed vde is only for layout
 *   - VI fires at vdb-2, BEFORE the display, so the ISR can rebuild
 *     the object list (the OP destroys it) ahead of the YPOS line
 *   - bitmap HEIGHT field is in lines, YPOS in half-lines (BASE_Y*2)
 *   - OLP is written with its 16-bit halves swapped
 *
 * Display: 320x240 16bpp Jaguar RGB (VMODE $6C7), double buffered.
 *
 * A small debug block at $3F00 (magic, frame count, front buffer
 * address) is refreshed every vblank so the BigPEmu verify script
 * can locate and dump the displayed framebuffer from outside.
 */
#include "jaguar.h"
#include "render.h"
#include "video.h"

/* NTSC/PAL timing constants (jaguar.inc) */
#define NTSC_WIDTH  1409
#define NTSC_HMID   823
#define NTSC_HEIGHT 241
#define NTSC_VMID   266
#define PAL_WIDTH   1381
#define PAL_HMID    843
#define PAL_HEIGHT  287
#define PAL_VMID    322

/* Display window origin. A 160x180 screen would use 7/24;
 * 16/16 centers 320 pixels in the ~352-slot PWIDTH=4 window and keeps
 * 240 lines (480 half-lines from YPOS 32) inside the NTSC field. */
#define BASE_X 16
#define BASE_Y 16

#define SCREEN_PWIDTH ((RENDER_W * 2) / 8)   /* phrases per line: 80 */

/* Three framebuffers, phrase (8-byte) aligned. 320*240*2 = 150KB
 * each. TRIPLE buffered: with two buffers video_flip had to block
 * until the ISR latched the swap, costing the 68k a dead vsync every
 * frame (the pacing loop exits right after an edge, so the latch is
 * a full vsync away). A third buffer means there is always a target
 * that is neither displayed nor pending - the flip never blocks and
 * the GPU kicks immediately. */
static uint16_t fb0[RENDER_W * RENDER_H] __attribute__((aligned(16)));
static uint16_t fb1[RENDER_W * RENDER_H] __attribute__((aligned(16)));
static uint16_t fb2[RENDER_W * RENDER_H] __attribute__((aligned(16)));

/* for startup.S's crash beacon: on a 68k exception the handler paints
 * the crash scratch as bit-bars into every buffer, so hardware
 * crashes decode from a camera capture (the GameDrive USB link has
 * no memory readback) */
uint16_t *const crash_fbs[3] = { fb0, fb1, fb2 };

/* OP list: bitmap object (2 phrases) + stop object (1 phrase), built
 * as longword pairs.
 * NOTE (2026-07-07): do NOT add a scaled (TYPE 1) band object here for
 * the half-res orbit stream - two hardware-proven facts forbid it
 * (per the shared Jaguar porting notes): a scaled object CHOKES THE OP TO
 * BLACK when reached via another object's LINK (fb + scaled band cannot
 * share a list), and the H-scaler starves the shared bus ~15-20x, which
 * would crush the very GameDrive SPI reads the stream depends on. The
 * orbit's 2x doubling is done into the framebuffer instead (orbit.c). */
static uint32_t op_list[8] __attribute__((aligned(16)));

volatile uint32_t frame_count;

static uint16_t *draw_buf;            /* CPU renders here                    */
static uint32_t front_fb;             /* what the OP displays                */
static volatile uint32_t pending_fb;  /* buffer the ISR should show, 0=none  */
static volatile uint32_t pending_ticks; /* sim ticks of the pending frame    */
static uint32_t front_ticks;          /* sim ticks of the displayed frame    */

/* Debug block for the BigPEmu verify script (and anything else that
 * wants to find the live framebuffer from outside). */
#define DEBUG_BLOCK ((volatile uint32_t *)0x3F00)
#define DEBUG_MAGIC 0x54494E59u       /* 'TINY' */

static void build_object_list(uint32_t fb_addr)
{
    uint32_t link = ((uint32_t)&op_list[4]) >> 3;

    op_list[0] = (fb_addr << 8) | (link >> 8);
    op_list[1] = (link << 24)
               | ((uint32_t)RENDER_H << 14)
               | ((uint32_t)BASE_Y << 4);

    op_list[2] = SCREEN_PWIDTH >> 4;
    op_list[3] = ((uint32_t)SCREEN_PWIDTH << 28)
               | ((uint32_t)SCREEN_PWIDTH << 18)
               | (1u << 15)                       /* PITCH 1 */
               | (4u << 12)                       /* DEPTH 16bpp */
               | BASE_X;

    op_list[4] = 0;                               /* STOP */
    op_list[5] = 4;
}

static void point_op_at_list(void)
{
    uint32_t olp = (uint32_t)op_list;
    OLP = (olp >> 16) | (olp << 16);
    OBF = 0;
}

#ifdef HW_GPU_BEACON
/* ── diagnostic vitals (make HWGPUDBG=1) ────────────────────────────
 * Painted by the ISR every vblank into the displayed buffer's bottom
 * rows, camera-decodable (tools/decode_beacon.py finds any A5A5A5A5
 * calibration row): [cal, interrupted PC, DBG[3] main-loop frames,
 * DBG[4] last pad]. A stuck main loop = frozen DBG[3] + a stable PC
 * pointing at the spin; input death = advancing DBG[3] + pad stuck.
 * The 68k painting pixels breaks ground rule 4 - diagnostic builds
 * only, and only ~4 rows. */
static void diag_row(uint16_t *fb, int block, uint32_t val)
{
    int bit, y, x;
    uint16_t *base = fb + (196 + block * 10 + 2) * RENDER_W;
    for (bit = 0; bit < 32; bit++) {
        uint16_t c = (val & (0x80000000u >> bit)) ? 0xFFFF : 0x2104;
        for (y = 0; y < 7; y++)
            for (x = 0; x < 9; x++)
                base[y * RENDER_W + 2 + bit * 10 + x] = c;
    }
}

static void diag_paint(void)
{
    /* the interrupted-PC row changes EVERY vblank (a fresh sample each
     * time); repainting a changing value every 1/60s let the Cam
     * Link's own unsynced capture rate catch a torn, half-updated
     * block - decoded PCs came back scattered nonsensically across
     * the whole address space, including impossible values below the
     * program's load address (user-diagnosed alongside a hardware
     * hang, 2026-07-04). Latching the sample and only advancing it
     * twice a second means 31 of every 32 repaints are byte-identical
     * to the last, so a snapshot has a ~31/32 chance of landing on a
     * stable frame instead of a transition. */
    static uint32_t counter, latched_pc;
    uint16_t *fb = (uint16_t *)front_fb;

    if ((counter++ & 31) == 0)
        latched_pc = *(volatile uint32_t *)0x848;

    diag_row(fb, 0, 0xA5A5A5A5u);
    diag_row(fb, 1, latched_pc);                    /* interrupted PC */
    diag_row(fb, 2, DEBUG_BLOCK[3]);                /* main-loop frames */
    diag_row(fb, 3, DEBUG_BLOCK[4]);                /* last pad read  */
}
#endif

/* Called from the asm stub in startup.S at every vertical interrupt,
 * which fires just before the display field starts. */
void vblank_handler(void)
{
    uint32_t pf = pending_fb;
    if (pf) {
        front_fb = pf;
        front_ticks = pending_ticks;
        pending_fb = 0;
    }
    build_object_list(front_fb);
    point_op_at_list();
    frame_count++;

    DEBUG_BLOCK[0] = DEBUG_MAGIC;
    DEBUG_BLOCK[1] = frame_count;
    DEBUG_BLOCK[2] = front_fb;
    /* the displayed frame's sim tick, latched ATOMICALLY with the
     * buffer it describes - the parity harness renders the Linux
     * reference at this tick and byte-compares against [2]'s dump,
     * so the pair must never be observable out of step (the flip no
     * longer blocks, so main.c can't sequence this itself) */
    DEBUG_BLOCK[11] = front_ticks;
#ifdef HW_GPU_BEACON
    diag_paint();
#endif
}

void video_init(void)
{
    uint32_t i;
    int ntsc = (CONFIG & 0x10) != 0;
    uint16_t width  = ntsc ? NTSC_WIDTH  : PAL_WIDTH;
    uint16_t hmid   = ntsc ? NTSC_HMID   : PAL_HMID;
    uint16_t height = ntsc ? NTSC_HEIGHT : PAL_HEIGHT;
    uint16_t vmid   = ntsc ? NTSC_VMID   : PAL_VMID;
    uint16_t a_vdb;

    for (i = 0; i < RENDER_W * RENDER_H; i++) {
        fb0[i] = 0;
        fb1[i] = 0;
        fb2[i] = 0;
    }
    draw_buf = fb1;
    front_fb = (uint32_t)fb0;
    pending_fb = 0;
    frame_count = 0;

    build_object_list(front_fb);
    point_op_at_list();

    /* horizontal window (stock Jaguar reference math) */
    HDE  = (uint16_t)((width / 2 - 1) | 0x400);
    HDB1 = (uint16_t)(hmid - width / 2 + 4);
    HDB2 = (uint16_t)(hmid - width / 2 + 4);

    /* vertical window: program VDB, leave VDE wide open */
    a_vdb = (uint16_t)(vmid - height);
    VDB = a_vdb;
    VDE = 0xFFFF;

    BG    = 0;
    BORD1 = 0;
    BORD2 = 0;

    /* VI just before display start, ISR vector, unmask */
    {
        extern void vblank_stub(void);
        JAG_AUTOVEC = (uint32_t)vblank_stub;
    }
    VI = (uint16_t)(a_vdb - 2);
    INT1 = 0x0001;
    __asm__ volatile ("move.w #0x2000,%sr");

    /* CRY16, CSYNC, BGEN, VIDEN, PWIDTH=4 -> 320-wide (RGB bits cleared
     * from $6C7 to $6C1 so the framebuffer is CRY, native Gouraud). */
    VMODE = 0x06C1;
}

uint16_t *video_backbuffer(void)
{
    return draw_buf;
}

void video_flip(uint32_t ticks)
{
    uint16_t *done = draw_buf;
    uint32_t shown;

    /* a previous flip still unlatched can only happen if two flips
     * land inside one vsync - the pacing floor prevents it, but stay
     * safe (the rotation below must read a stable front_fb) */
    while (pending_fb)
        ;
    /* rotate to the buffer that is neither the one we are queueing
     * nor the one on screen - it always exists with three buffers,
     * so this never blocks and the GPU can be kicked immediately */
    shown = front_fb;
    if ((uint32_t)fb0 != (uint32_t)done && (uint32_t)fb0 != shown)
        draw_buf = fb0;
    else if ((uint32_t)fb1 != (uint32_t)done && (uint32_t)fb1 != shown)
        draw_buf = fb1;
    else
        draw_buf = fb2;
    pending_ticks = ticks;
    pending_fb = (uint32_t)done;
}

void video_wait_vblank(void)
{
    uint32_t f = frame_count;
    while (frame_count == f)
        ;
}
