/*
 * orbit.c - stream the pre-rendered orbiting title attract from the
 * GameDrive SD card (ORBIT.STR), plus the GD_FRead throughput bench that
 * sized it (make GDBENCH=1).
 *
 * Two stream formats (20-byte headers, all BIG-endian: magic, u16 frames, u16
 * band_top, u16 rows, u16 flip_ticks, u32 bytes/frame, u16 loop_start, u16
 * reserved, then raw BE CRY16). loop_start = the frame the player loops BACK
 * to at end-of-stream: the one-time pull-back reveal is frames [0,loop_start),
 * the repeating wide orbit is [loop_start,frames); 0 = loop the whole file.
 *   "ORB2" ORBITH.STR - HALF-RES 160-wide rows: the shipped mode, because
 *     the GameDrive link sustains only ~250 KB/s (22,080 B/frame @ 8
 *     vblanks = 165.6 KB/s of the measured 248 with music). Each frame is
 *     read into a stream buffer and expanded 2x2 into the BACKBUFFER's
 *     band rows (orbit_expand: 68000 doubles horizontally, Blitter doubles
 *     vertically - see that comment for why NOT an OP scaled object); the
 *     triple-buffered flip makes every frame a whole-screen swap.
 *   "ORB1" ORBIT.STR - full-band 320-wide rows read zero-copy into the
 *     backbuffer's band rows (video_flip guarantees that buffer is neither
 *     displayed nor pending). Kept for a future fast transport; on the CPU
 *     transport its cadence is REFUSED (slideshow guard) -> strip attract.
 * All GD_FRead destinations are word-aligned (the GD BIOS faults on odd).
 * Static chrome above the band is painted once per buffer at attract entry.
 *
 * Coexists with the music stream: two open GD handles (MUSIC.RAW +
 * ORBIT.STR), reads interleaved by the title loop - main.c services the
 * audio ring FIRST each frame (it only drains ~10934 B/s against a 64 KB
 * ring, so a ~90 KB blocking video read between services is harmless).
 *
 * Any GD failure mid-stream just turns the orbit off (orbit_active() -> 0)
 * and the title falls back to the panorama strip attract, which is why the
 * strip is still built at boot even when the orbit opens.
 */
#include "jaguar.h"
#include "video.h"
#include "render.h"
#include "audio.h"
#include "orbit.h"

#ifndef NO_GAMEDRIVE
/* GD BIOS trampolines (gdbios_bindings.s) - same bridge audio.c uses. */
extern uint16_t GD_FOpen(const char *name, uint16_t mode)                asm("_GD_FOpen");
extern uint16_t GD_FRead(uint16_t h, void *buf, uint32_t n, uint16_t fl) asm("_GD_FRead");
extern uint16_t GD_FSeek(uint16_t h, uint16_t fl, int32_t off)           asm("_GD_FSeek");
extern uint16_t GD_FClose(uint16_t h)                                    asm("_GD_FClose");
extern uint32_t GD_FSize(uint16_t h)                                     asm("_GD_FSize");
extern uint16_t GD_FInfo(const char *name, void *buf, uint16_t fl)       asm("_GD_FInfo");
extern void GD_InitGPURead(void *buffer, uint16_t flags)                 asm("_GD_InitGPURead");
extern void GD_FAsyncWait(void)                                          asm("_GD_FAsyncWait");
#define GD_FOPEN_READ  0x01u
#define GD_FREAD_CPU   0u
#define GD_FREAD_GPU   1u
#define GD_FREAD_GPU_ASYNC 2u
#define GD_FSEEK_SET   0u
#define GD_FINFO_SHORT 0u
#define GD_GPU_READ_PRESERVE 0u
#define GD_GPU_READ_FAST     1u

/* Playback read path: 0 = 68000 CPU reads, 1 = the GD BIOS GPU-read blob
 * (installed over the voxel kernel at orbit_start; the title loop's owner
 * must gpu_init() after orbit_stop() to restore the kernel). Flipped only
 * on a measured GPU number that carries the baked cadence with headroom. */
#ifndef ORBIT_GPU_READ
#define ORBIT_GPU_READ 0
#endif
#if ORBIT_GPU_READ
#include "gpu.h"
#endif
#endif

#define ORB_HDR 20u

static int      orb_on;
static int      orb_half;    /* 1 = ORB2 half-res stream shown by the OP  */
static int      orb_blob;    /* GD GPU-read blob installed over the kernel */
static uint16_t orb_handle;
static unsigned orb_frames, orb_top, orb_rows, orb_vbl;
static uint32_t orb_fbytes;
static unsigned orb_cur;
static unsigned orb_loop;    /* frame to loop back to (pull-back reveal
                              * plays once, then only [orb_loop,frames) repeats)*/

/* ORB2 half-res stream buffer. One buffer suffices: each frame is read
 * here (blocking), then expanded 2x2 into the current BACKBUFFER's band
 * before the flip - the triple-buffered display gives whole-frame swaps
 * (no tearing) for free. Word-aligned for the GD BIOS.
 * WHY expansion is CPU+Blitter and NOT an OP scaled object: two facts
 * hardware-proven on real Jaguar hardware -
 * a TYPE-1 scaled object chokes the OP to black when reached via a LINK
 * (so it cannot share the list with the framebuffer object), and the OP
 * H-scaler starves the shared bus ~15-20x, which would crush the very
 * GameDrive SPI reads this stream lives on. The 68000 doubles each
 * source pixel horizontally (one long write per pixel, ~13 ms/frame)
 * and the Blitter copies each even row to the odd row below (~12 ms,
 * the proven r_copyrect path) - ~19% of the 8-vblank cadence budget,
 * spent while the title is otherwise idle. */
#define ORB_HALF_W    160
#define ORB_HALF_MAXR 120           /* source rows; x2 = the full screen */
static uint16_t sband[ORB_HALF_W * ORB_HALF_MAXR]
    __attribute__((aligned(8)));

int orbit_start(void)
{
#ifdef NO_GAMEDRIVE
    return 0;
#else
    static uint8_t hdr[ORB_HDR] __attribute__((aligned(4)));
    uint32_t size;

    static const char *const names[2] = { "ORBITH.STR", "ORBIT.STR" };
    int n = 0;

    if (orb_on || !audio_gd_ok())
        return orb_on;
    /* Existence guard: GD_FOpen on a MISSING file was observed to hang the
     * 68000 inside the GD BIOS (SPI wait never returns; hardware
     * 2026-07-07), so ask GD_FInfo about each name first - it allocates no
     * handle and has a defined failure return. CAVEAT: whether FInfo
     * itself survives a missing name is UNVERIFIED on hardware (testing it
     * risks another power-cycle wedge); the shipping SD always carries the
     * stream, this guard is best-effort robustness for foreign cards.
     * ORBITH.STR (half-res ORB2, the shippable rate) is preferred; the
     * full-band ORBIT.STR (ORB1) stays for a future fast transport. */
    {
        static uint8_t finfo[32] __attribute__((aligned(4)));
        for (n = 0; n < 2; n++)
            if (GD_FInfo(names[n], finfo, GD_FINFO_SHORT) != 0xFFFFu)
                break;
        if (n == 2)
            return 0;
    }
    orb_handle = GD_FOpen(names[n], GD_FOPEN_READ);
    if (orb_handle == 0xFFFFu)
        return 0;
    size = GD_FSize(orb_handle);
    if (GD_FRead(orb_handle, hdr, ORB_HDR, GD_FREAD_CPU) != 0)
        goto bad;
    if (hdr[0] != 'O' || hdr[1] != 'R' || hdr[2] != 'B' ||
        (hdr[3] != '1' && hdr[3] != '2'))
        goto bad;
    orb_half   = (hdr[3] == '2');
    orb_frames = ((unsigned)hdr[4] << 8) | hdr[5];
    orb_top    = ((unsigned)hdr[6] << 8) | hdr[7];
    orb_rows   = ((unsigned)hdr[8] << 8) | hdr[9];
    orb_vbl    = ((unsigned)hdr[10] << 8) | hdr[11];
    orb_fbytes = ((uint32_t)hdr[12] << 24) | ((uint32_t)hdr[13] << 16)
               | ((uint32_t)hdr[14] << 8)  | hdr[15];
    orb_loop   = ((unsigned)hdr[16] << 8) | hdr[17];   /* pull-back loop start */
    if (orb_loop >= orb_frames)          /* absent/garbage -> loop whole file */
        orb_loop = 0;
    if (orb_frames == 0 || orb_vbl < 1 || orb_vbl > 30 ||
        size < ORB_HDR + orb_frames * orb_fbytes)
        goto bad;
    if (orb_half) {
        /* ORB2: 160-wide source rows, displayed 2x by the OP band */
        if (orb_rows > ORB_HALF_MAXR ||
            orb_top + 2u * orb_rows > (unsigned)RENDER_H ||
            orb_fbytes != (uint32_t)ORB_HALF_W * orb_rows * 2)
            goto bad;
    } else {
        /* ORB1: full-width band written into the framebuffer */
        if (orb_top + orb_rows > (unsigned)RENDER_H ||
            orb_fbytes != (uint32_t)RENDER_W * orb_rows * 2)
            goto bad;
    }
#if !ORBIT_GPU_READ
    /* The CPU transport sustains only ~250 KB/s (hardware-measured, music
     * interleaved) - refuse any stream whose baked cadence needs more than
     * ~200 KB/s, so a full-band file never plays as a slideshow orbit; the
     * title keeps the proven 30 fps panorama instead. (The GPU-transport
     * build is the one that carries the real frame rate.) */
    if (orb_fbytes * (60u / orb_vbl) > 204800u)
        goto bad;
#endif
#if ORBIT_GPU_READ
    /* Fast streaming: install the GD BIOS's interrupt-driven GPU read
     * handler at $F03080 and run the idle interrupt host (gpu_idle.gas).
     * GPU SRAM belongs to the GD until the title exits - the caller runs
     * gpu_gdread_stop() + gpu_init() then to restore the voxel kernel. */
    gpu_halt();
    GD_InitGPURead((void *)0xF03080u, GD_GPU_READ_FAST);
    gpu_gdread_start();
    orb_blob = 1;
#endif
    orb_cur = 0;
    orb_on = 1;
    return 1;
bad:
    GD_FClose(orb_handle);
    return 0;
#endif
}

int orbit_active(void)
{
    return orb_on;
}

unsigned orbit_ticks(void)
{
    return orb_vbl ? orb_vbl : 4;
}

#ifndef NO_GAMEDRIVE
/* Expand the half-res frame 2x2 into fb's band rows: the 68000 doubles
 * horizontally (one long = two identical CRY pixels per source pixel,
 * even rows), then the Blitter copies each even row to the odd row below
 * (r_copyrect -> blit_copy, the proven strip-pan path). See the sband
 * comment for why this beats an OP scaled object on real hardware. */
static void orbit_expand(uint16_t *fb)
{
    const uint16_t *s = sband;
    unsigned y, x;
    for (y = 0; y < orb_rows; y++) {
        uint32_t *d = (uint32_t *)(fb + (orb_top + 2u * y) * (unsigned)RENDER_W);
        for (x = 0; x < ORB_HALF_W; x++) {
            uint32_t px = *s++;
            d[x] = (px << 16) | px;
        }
    }
    for (y = 0; y < orb_rows; y++)
        r_copyrect(fb, 0, (int)(orb_top + 2u * y + 1), fb, RENDER_W,
                   0, (int)(orb_top + 2u * y), RENDER_W, 1);
}
#endif

/* Blocking-read the next orbit frame. ORB2 (half-res): into the stream
 * buffer, then expanded 2x2 into fb's band rows (orbit_expand). ORB1
 * (full band): straight into fb's band rows. On any GD error the orbit
 * turns itself off and the caller falls back to the strip attract. */
void orbit_frame(uint16_t *fb)
{
#ifdef NO_GAMEDRIVE
    (void)fb;
#else
    uint16_t *dst;
    if (!orb_on)
        return;
    dst = orb_half ? sband : fb + orb_top * RENDER_W;
#if ORBIT_GPU_READ
    if (GD_FRead(orb_handle, dst, orb_fbytes, GD_FREAD_GPU) != 0) {
        orbit_stop();
        return;
    }
    GD_FAsyncWait();          /* frame must be complete before the flip */
#else
    if (GD_FRead(orb_handle, dst, orb_fbytes, GD_FREAD_CPU) != 0) {
        orbit_stop();
        return;
    }
#endif
    if (orb_half)
        orbit_expand(fb);
    if (++orb_cur >= orb_frames) {           /* end -> loop back to orb_loop */
        orb_cur = orb_loop;                  /* (the one-time reveal is skipped */
        if (GD_FSeek(orb_handle, GD_FSEEK_SET, /* on every loop but the first) */
                     (int32_t)(ORB_HDR + orb_loop * orb_fbytes)) != 0)
            orbit_stop();
    }
#endif
}

/* Display/stream teardown (PAUSE -> SELECT): stop reading + displaying,
 * but make ZERO GameDrive calls - a GD_FClose at the transition proved to
 * sour the cart's SPI state so badly that the music handle's subsequent
 * reads crawled and the SELECT menu went unresponsive (user playtest,
 * 2026-07-07). The handle is left open and harmless (no further reads);
 * orbit_close() finishes it at title exit, where the world-regen hitch
 * hides any BIOS sulk. One-way by design: there is no re-arm path. */
void orbit_stop(void)
{
    orb_on = 0;                 /* no more reads, no more band expands */
}

/* Real close (title exit / game start), safely away from menu input. */
void orbit_close(void)
{
#ifndef NO_GAMEDRIVE
    if (orb_handle) {
        GD_FClose(orb_handle);
        orb_handle = 0;
    }
#endif
}

/* Did orbit_start install the GD GPU-read blob (clobbering the voxel
 * kernel)? Stays set after orbit_stop - the title exit path must call
 * gpu_init() to restore the kernel before any world render. */
int orbit_used_gpu(void)
{
    return orb_blob;
}

/* --- Phase-1 instrumentation: sustained GD_FRead bandwidth ----------------
 * make GDBENCH=1. Reads all of MUSIC.RAW (the file already on the card) into
 * the backbuffer (word-aligned, and the SD noise on screen is proof of life)
 * at three chunk sizes, then once more with the music PLAYING and its ring
 * serviced between chunks (the exact interleave the orbit streamer uses,
 * plus the two-open-handles case). Results stay on screen ~15 s for the
 * CamLink capture. No GameDrive (BigPEmu): returns immediately - boot gate
 * unaffected. */
#ifdef GD_BENCH
#include "text.h"
#include "cry.h"
#include "gpu.h"

#ifndef NO_GAMEDRIVE
/* GPU-read probe: the GD BIOS can pump SD data with a blob it installs in
 * GPU SRAM (GD_InitGPURead + GD_FRead flags=GPU) - the 68000 SPI byte-poll
 * path measured only ~265 KB/s (2026-07-07), far too slow for full-band
 * FMV, so this path decides whether the orbit can stream at a real frame
 * rate. The blob OVERWRITES the voxel kernel; gpu_init() re-uploads it
 * afterwards. */
extern void GD_InitGPURead(void *buffer, uint16_t flags) asm("_GD_InitGPURead");
extern void GD_FAsyncWait(void)                          asm("_GD_FAsyncWait");
#define GD_GPU_READ_PRESERVE 0u
#define GD_GPU_READ_FAST     1u
#define GD_FREAD_GPU         1u
#endif

static void bench_u32(char *p, uint32_t v)
{
    char tmp[12];
    int n = 0;
    do { tmp[n++] = (char)('0' + v % 10u); v /= 10u; } while (v);
    while (n)
        *p++ = tmp[--n];
    *p = 0;
}

/* append a string BYTE BY BYTE and return the new end. Do NOT open-code
 * consecutive `*p++ = 'X';` literals here: gcc merges those into a single
 * move.l of the packed characters, and p is frequently ODD - a 68000
 * ADDRESS ERROR (this exact crash cost the first bench deploy; decoded
 * from the beacon as an address error inside orbit_bench). A loop copy
 * from an unknown-length string cannot be merged. */
static char *bench_cat(char *p, const char *s)
{
    while (*s)
        *p++ = *s++;
    *p = 0;
    return p;
}

static void bench_screen(const char *l[], int n)
{
    uint16_t *fb = video_backbuffer();
    uint16_t white = rgb_to_cry(255, 255, 255);
    int i;
    r_begin(fb);
    r_set_camera(0, 0, 0, 0);
    r_set_pitch(0);
    r_rect_screen(0, 0, INT2FIX(RENDER_W), INT2FIX(RENDER_H), 0, 0);
    for (i = 0; i < n; i++)
        text_draw(24, 24 + i * 16, 2, l[i], white, 0);
    r_flush();
    video_flip(0);
}

#ifndef NO_GAMEDRIVE
/* one timed streaming pass over the whole open file: `flags` selects the
 * CPU or GPU read path, music_service() keeps the ring fed if playing.
 * Returns KB/s (60 Hz vblank-timed). */
static uint32_t bench_pass(uint16_t h, uint32_t size, uint32_t chunk,
                           uint16_t flags)
{
    uint32_t pos = 0, t0, vbl, kb = size >> 10;
    GD_FSeek(h, GD_FSEEK_SET, 0);
    t0 = frame_count;
    while (pos < size) {
        uint32_t n = size - pos;
        if (n > chunk)
            n = chunk;
        music_service();                    /* no-op unless music is on */
        GD_FRead(h, video_backbuffer(), n, flags);
        if (flags != GD_FREAD_CPU)
            GD_FAsyncWait();    /* if the GPU path is secretly async, the
                                 * numbers must still mean "data landed" */
        pos += n;
    }
    vbl = frame_count - t0;
    if (vbl == 0)
        vbl = 1;
    return kb * 60u / vbl;
}

static char ln[10][40];
static const char *lines[10];
static int li;

static void bench_kbs(const char *tag, uint32_t kbs)
{
    char *p = bench_cat(ln[li], tag);
    bench_u32(p, kbs);
    while (*p) p++;
    bench_cat(p, " KBS");
    lines[li] = ln[li];
    li++;
    bench_screen(lines, li);        /* on screen BEFORE the next risky step */
}
#endif

void orbit_bench(void)
{
#ifndef NO_GAMEDRIVE
    uint16_t h;
    uint32_t size;

    if (!audio_gd_ok())
        return;
    li = 0;
    lines[li++] = "GD BENCH2";

    h = GD_FOpen("MUSIC.RAW", GD_FOPEN_READ);
    if (h == 0xFFFFu) {
        uint32_t t0 = frame_count;
        lines[li++] = "OPEN FAIL";
        bench_screen(lines, li);
        while (frame_count - t0 < 600u) ;
        return;
    }
    size = GD_FSize(h);

    /* CPU (68000 SPI byte-poll) reference passes - measured 2026-07-07:
     * 265/267/269 KB/s at 16/32/64 KB chunks, 250 KB/s with music. Far
     * too slow for full-band FMV; the GPU path below is the decider. */
    bench_kbs("CPU32K ", bench_pass(h, size, 32768u, GD_FREAD_CPU));
    music_start();                          /* second handle + DSP running */
    bench_kbs("MUS32K ", bench_pass(h, size, 32768u, GD_FREAD_CPU));

    /* GPU read path, per the official JagGD README: the handler is
     * INTERRUPT-driven, so the 224-byte blob goes at $F03080 (clear of
     * the GPU vector table the BIOS patches) and the GPU must be RUNNING
     * an idle host with G_DSPENA set + Jerry's J_EXTENA gated through
     * (gpu_gdread_start). The first probe halted the GPU and put the blob
     * on the vector table - GD_FRead(GPU) hung forever. Each line is
     * flipped BEFORE the next step, so a frozen screen pinpoints the step
     * that hung. */
    gpu_halt();
    GD_InitGPURead((void *)0xF03080u, GD_GPU_READ_FAST);
    gpu_gdread_start();
    lines[li++] = "GINIT2 OK";
    bench_screen(lines, li);
    bench_kbs("GPU32K ", bench_pass(h, size, 32768u, GD_FREAD_GPU));
    bench_kbs("GPU88K ", bench_pass(h, size, 88320u, GD_FREAD_GPU));
    bench_kbs("ASY88K ", bench_pass(h, size, 88320u, GD_FREAD_GPU_ASYNC));
    /* CPU path still alive after GPU-mode use? (music needs it) */
    bench_kbs("CPU2 ", bench_pass(h, size, 32768u, GD_FREAD_CPU));
    GD_FClose(h);
    gpu_gdread_stop();

    /* restore the voxel kernel (vista build + gameplay need it) */
    {
        int ok = gpu_init();
        bench_u32(bench_cat(ln[li], "GPUOK "), (uint32_t)ok);
        lines[li] = ln[li];
        li++;
        bench_screen(lines, li);
    }

    /* hold ~12 s for the capture, keeping the music fed */
    {
        uint32_t t0 = frame_count;
        while (frame_count - t0 < 720u) {
            music_service();
            video_wait_vblank();
        }
    }
#endif
}
#endif /* GD_BENCH */
