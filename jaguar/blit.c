/*
 * blit.c - Tom Blitter raster backend
 *
 * Replaces the core renderer's C span/band fills with Blitter solid
 * fills (the first step of ground rule #4: the 68k never touches
 * pixels at 60fps). Setup uses a standard Blitter solid-fill sequence, which is
 * proven on BigPEmu: pixel-addressing mode (XPIX), LFU set to pass
 * B_SRCD straight through, A1_STEP rewinding one line per outer pass.
 *
 * The Blitter writes exactly the pixels the C fill would, so the
 * byte-parity boot test keeps holding the two builds together.
 *
 * Synchronization: wait-for-idle before touching the registers, never
 * after starting - the Blitter runs while the 68k transforms the next
 * polygon. video_flip() only changes which buffer the OP shows next
 * vblank, and the painter order is preserved because every new fill
 * waits for the previous one.
 *
 * Short spans stay on the CPU: eight register writes plus the idle
 * poll cost more than a dozen word writes.
 */
#include "jaguar.h"
#include "render.h"
#include "blit.h"

#define SPAN_CPU_LIMIT 12

static void blit_wait(void)
{
    while (!(B_CMD & BLIT_IDLE))
        ;
}

static void blit_span(uint16_t *fb, int y, int x0, int x1, uint16_t c)
{
    int n = x1 - x0 + 1;
    uint32_t cc;

    if (n <= SPAN_CPU_LIMIT) {
        uint16_t *p = fb + y * RENDER_W + x0;
        blit_wait();                 /* the Blitter may still own this row */
        while (n--)
            *p++ = c;
        return;
    }

    cc = ((uint32_t)c << 16) | c;
    blit_wait();
    A1_BASE  = (uint32_t)fb;
    A1_FLAGS = BLIT_PIX16 | BLIT_WID320 | BLIT_XPIX;
    A1_PIXEL = ((uint32_t)y << 16) | (uint32_t)x0;
    B_SRCD   = cc;
    B_SRCD1  = cc;
    B_COUNT  = (1u << 16) | (uint32_t)n;
    B_CMD    = BLIT_LFU_REP;
}

static void blit_band(uint16_t *fb, int y0, int y1, uint16_t c)
{
    uint32_t cc = ((uint32_t)c << 16) | c;

    blit_wait();
    A1_BASE  = (uint32_t)fb;
    A1_FLAGS = BLIT_PIX16 | BLIT_WID320 | BLIT_XPIX;
    A1_PIXEL = ((uint32_t)y0 << 16);
    A1_STEP  = (1u << 16) | ((uint32_t)-RENDER_W & 0xFFFFu);
    B_SRCD   = cc;
    B_SRCD1  = cc;
    B_COUNT  = ((uint32_t)(y1 - y0) << 16) | RENDER_W;
    B_CMD    = BLIT_UPDA1 | BLIT_LFU_REP;
}

/* Rect copy from an off-screen CRY16 buffer (the title panorama strip)
 * into the framebuffer: A2 source window (SRCEN) -> A1 dest, LFU pass-
 * through, pixel addressing both sides so arbitrary x offsets work. The
 * strip is 1280 wide (WID1280); a same-width copy (320) is also handled
 * so the hook stays generic. Unknown pitches fall back to the 68000
 * (correctness first - nothing uses them today). */
static void blit_copy(uint16_t *fb, int dx, int dy, const uint16_t *src,
                      int spitch, int sx, int sy, int w, int h)
{
    uint32_t sflags;

    if (spitch == 1280)
        sflags = BLIT_PIX16 | BLIT_WID1280 | BLIT_XPIX;
    else if (spitch == RENDER_W)
        sflags = BLIT_PIX16 | BLIT_WID320 | BLIT_XPIX;
    else {
        int y, x;
        blit_wait();
        for (y = 0; y < h; y++) {
            uint16_t *d = fb + (dy + y) * RENDER_W + dx;
            const uint16_t *s = src + (sy + y) * spitch + sx;
            for (x = 0; x < w; x++)
                d[x] = s[x];
        }
        return;
    }
    blit_wait();
    A1_BASE  = (uint32_t)fb;
    A1_FLAGS = BLIT_PIX16 | BLIT_WID320 | BLIT_XPIX;
    A1_PIXEL = ((uint32_t)dy << 16) | (uint32_t)dx;
    A1_STEP  = (1u << 16) | ((uint32_t)-w & 0xFFFFu);
    A2_BASE  = (uint32_t)src;
    A2_FLAGS = sflags;
    A2_PIXEL = ((uint32_t)sy << 16) | (uint32_t)sx;
    A2_STEP  = (1u << 16) | ((uint32_t)-w & 0xFFFFu);
    B_COUNT  = ((uint32_t)h << 16) | (uint32_t)w;
    B_CMD    = BLIT_SRCEN | BLIT_UPDA1 | BLIT_UPDA2 | BLIT_LFU_REP;
}

void blit_init(void)
{
    r_set_backend(blit_span, blit_band);
    r_set_copy(blit_copy);
}
