/*
 * select_stream.c - stream the rotating world-select island previews from
 * SELECT.STR on the GameDrive SD (see select_stream.h + tools/render_select.c).
 *
 * File format (SELECT.STR, all multi-byte BIG-endian; matches render_select.c):
 *   0  u8[4] "SEL1"   4 u16 types   6 u16 frames/type   8 u16 win_w
 *   10 u16 win_h      12 u16 cadence(vbl/frame)   14 u16 reserved
 *   16 u32 bytes/frame (= win_w*win_h*2)   20.. raw BE CRY16 frames,
 *   ordered type0 f0..fN-1, type1 f0..fN-1, ...
 * Seek offset of type t frame f = 20 + (t*frames + f)*bytes_per_frame.
 *
 * One frame buffer (word-aligned, borrowed from the now-dead attract strip):
 * a frame is blocking-read here at the file cadence, then r_copyrect'd 1:1
 * into the select-screen well every redraw. GD_FRead destinations MUST be
 * word-aligned (the GD BIOS faults on odd). Any GD error turns the stream off
 * (select_stream_active() -> 0) and the select screen reverts to the diorama
 * fallback. The handle is opened ONCE (at attract entry, alongside music +
 * orbit) and closed only at title exit (select_stream_close) - never at the
 * attract->select transition, where a GD_FClose would sour the SPI state.
 */
#include "jaguar.h"
#include "video.h"
#include "render.h"
#include "game.h"
#include "select_stream.h"

#ifndef NO_GAMEDRIVE
/* GD BIOS trampolines (gdbios_bindings.s) - the same bridge audio.c/orbit.c use. */
extern uint16_t GD_FOpen(const char *name, uint16_t mode)                asm("_GD_FOpen");
extern uint16_t GD_FRead(uint16_t h, void *buf, uint32_t n, uint16_t fl) asm("_GD_FRead");
extern uint16_t GD_FSeek(uint16_t h, uint16_t fl, int32_t off)           asm("_GD_FSeek");
extern uint16_t GD_FClose(uint16_t h)                                    asm("_GD_FClose");
extern uint32_t GD_FSize(uint16_t h)                                     asm("_GD_FSize");
extern uint16_t GD_FInfo(const char *name, void *buf, uint16_t fl)       asm("_GD_FInfo");
#define GD_FOPEN_READ  0x01u
#define GD_FREAD_CPU   0u
#define GD_FSEEK_SET   0u
#define GD_FINFO_SHORT 0u
extern int audio_gd_ok(void);
#endif

#define SEL_HDR 20u

static int      sel_on;
static uint16_t sel_handle;
static unsigned sel_types, sel_frames, sel_w, sel_h, sel_vbl;
static uint32_t sel_fbytes;
static int      sel_type;      /* current type block                        */
static unsigned sel_cur;       /* next frame index within the block          */
static uint16_t *sel_buf;      /* one frame, word-aligned (attract strip)    */

#ifndef NO_GAMEDRIVE
/* an error mid-stream: stop displaying + reading, NO GD calls (a GD_FClose
 * here would sour the SPI). The select-state flag flip makes the shell
 * repaint the diorama well next iteration. The handle is closed at title
 * exit like the healthy case. */
static void sel_fail(void)
{
    sel_on = 0;
    game_title_select_stream(0);
}

/* position the file at (type, frame) */
static void sel_seek_to(int type, unsigned frame)
{
    int32_t off = (int32_t)(SEL_HDR +
        ((uint32_t)type * sel_frames + frame) * sel_fbytes);
    if (GD_FSeek(sel_handle, GD_FSEEK_SET, off) != 0)
        sel_fail();
}
#endif

int select_stream_open(void)
{
#ifdef NO_GAMEDRIVE
    return 0;
#else
    static uint8_t hdr[SEL_HDR]  __attribute__((aligned(4)));
    static uint8_t finfo[32]     __attribute__((aligned(4)));
    uint32_t size, scratch_bytes;
    int wx, wy, ww, wh;

    if (sel_on || !audio_gd_ok())
        return sel_on;
    /* Existence guard: GD_FOpen on a missing file hangs the cart (see orbit.c).
     * FInfo allocates no handle and has a defined failure return. */
    if (GD_FInfo("SELECT.STR", finfo, GD_FINFO_SHORT) == 0xFFFFu)
        return 0;
    sel_handle = GD_FOpen("SELECT.STR", GD_FOPEN_READ);
    if (sel_handle == 0xFFFFu)
        return 0;
    size = GD_FSize(sel_handle);
    if (GD_FRead(sel_handle, hdr, SEL_HDR, GD_FREAD_CPU) != 0)
        goto bad;
    if (hdr[0] != 'S' || hdr[1] != 'E' || hdr[2] != 'L' || hdr[3] != '1')
        goto bad;
    sel_types  = ((unsigned)hdr[4]  << 8) | hdr[5];
    sel_frames = ((unsigned)hdr[6]  << 8) | hdr[7];
    sel_w      = ((unsigned)hdr[8]  << 8) | hdr[9];
    sel_h      = ((unsigned)hdr[10] << 8) | hdr[11];
    sel_vbl    = ((unsigned)hdr[12] << 8) | hdr[13];
    sel_fbytes = ((uint32_t)hdr[16] << 24) | ((uint32_t)hdr[17] << 16)
               | ((uint32_t)hdr[18] << 8)  | hdr[19];

    /* the window geometry is owned by the core select layout, so the file
     * can never disagree with the well the shell blits into */
    game_title_select_window(&wx, &wy, &ww, &wh);
    if (sel_types == 0 || sel_frames == 0 || sel_vbl < 1 || sel_vbl > 60 ||
        sel_w != (unsigned)ww || sel_h != (unsigned)wh ||
        sel_fbytes != (uint32_t)sel_w * sel_h * 2u ||
        size < SEL_HDR + (uint32_t)sel_types * sel_frames * sel_fbytes)
        goto bad;

    /* one frame buffer from the dead attract strip (348 KB, 8-aligned) */
    sel_buf = game_title_strip_scratch(&scratch_bytes);
    if (!sel_buf || scratch_bytes < sel_fbytes)
        goto bad;

    sel_type = 0;
    sel_cur = 0;
    sel_on = 1;
    game_title_select_stream(1);   /* core draws the well empty; the shell fills it */
    return 1;
bad:
    GD_FClose(sel_handle);
    sel_handle = 0;
    return 0;
#endif
}

int select_stream_active(void) { return sel_on; }

unsigned select_stream_ticks(void) { return sel_vbl ? sel_vbl : 20; }

void select_stream_advance(void)
{
#ifndef NO_GAMEDRIVE
    if (!sel_on)
        return;
    if (GD_FRead(sel_handle, sel_buf, sel_fbytes, GD_FREAD_CPU) != 0) {
        sel_fail();
        return;
    }
    if (++sel_cur >= sel_frames) {   /* seamless loop within the type block */
        sel_cur = 0;
        sel_seek_to(sel_type, 0);
    }
#endif
}

void select_stream_seek(int type)
{
#ifndef NO_GAMEDRIVE
    if (!sel_on)
        return;
    if (type < 0)
        type = (int)sel_types - 1;
    else if (type >= (int)sel_types)
        type = 0;
    sel_type = type;
    /* Keep the turntable ANGLE across the switch (don't reset to frame 0):
     * the new island appears already spinning at the same angle, so L/R
     * reads as a smooth swap of islands rather than a rotation snap. */
    if (sel_cur >= sel_frames)
        sel_cur = 0;
    sel_seek_to(type, sel_cur);
    select_stream_advance();         /* load that frame of the new island now */
#else
    (void)type;
#endif
}

void select_stream_blit(uint16_t *fb)
{
#ifndef NO_GAMEDRIVE
    int wx, wy, ww, wh;
    if (!sel_on)
        return;
    game_title_select_window(&wx, &wy, &ww, &wh);
    r_copyrect(fb, wx, wy, sel_buf, (int)sel_w, 0, 0, (int)sel_w, (int)sel_h);
#else
    (void)fb;
#endif
}

void select_stream_close(void)
{
#ifndef NO_GAMEDRIVE
    if (sel_handle) {
        GD_FClose(sel_handle);
        sel_handle = 0;
    }
    sel_on = 0;
#endif
}
