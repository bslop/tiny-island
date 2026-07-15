/*
 * render_orbit.c - OFFLINE pre-renderer for the Jaguar title's TRUE ORBIT
 * attract: the camera circles the island from out over the sea, and every
 * frame is rendered here on the Linux twin (the same fixed-point core the
 * Jaguar's kernel reproduces), then streamed on the console from the
 * GameDrive SD card (ORBIT.STR) like FMV. The world is static during the
 * attract, so a pre-render is exact, not an approximation - and it buys
 * real parallax, which the old rotation-only panorama strip could never do.
 *
 * Output format (ORBIT.STR, all multi-byte values BIG-endian - the file is
 * DMA'd straight into the Jaguar framebuffer, no conversion on-console):
 *   0  u8[4]  magic "ORB1"
 *   4  u16    frame count
 *   6  u16    band_top   (first framebuffer row held in the file)
 *   8  u16    band_h     (rows per frame; frame bytes = 320*band_h*2)
 *   10 u16    flip_ticks (suggested vblanks per frame @60Hz, e.g. 4 = 15fps)
 *   12 u32    bytes per frame
 *   16 u16    loop_start (frame the player loops BACK to: the one-time
 *              pull-back reveal is frames [0,loop_start), the repeating wide
 *              orbit is [loop_start,frames) - see orbit.c)
 *   18 u16    reserved (0)
 *   20 ...    frames: raw CRY16 rows band_top..band_top+band_h-1
 * Rows above band_top are flat sky in every frame (checked here); the
 * Jaguar paints that region once with game_title_sky() + logo + prompt.
 *
 * 256 frames = one full turn (yaw = uint8_t(i) wraps at 256). A pull-back
 * title is 512: a reveal turn that dollies CLOSE->WIDE, then a wide turn
 * that loops. Both joins (255->256, 511->256) are seamless in yaw + framing.
 *
 * Build (see linux/Makefile): compiled with -DMAX_POLYS=32768 because the
 * whole island seen from outside queues ~6-15k faces - far beyond the
 * in-game 3072. Offline only; game builds are untouched.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../core/render.h"
#include "../core/game.h"
#include "../core/world.h"
#include "../core/cry.h"

#define W RENDER_W
#define H RENDER_H

static uint16_t fb[W * H];

/* defaults - tuned by eye on saved PNGs (see --help).
 * PULL-BACK REVEAL: frames [0,reveal) ease the camera from the CLOSE framing
 * (orb_rad/h/pitch) to the WIDE framing (wide_rad/h/pitch) over one full turn,
 * then frames [reveal,nframes) orbit at the fixed WIDE framing. The player
 * (orbit.c) plays 0..N-1 once then loops from frame `reveal` (loop_start), so
 * the dolly-back plays ONCE and only the wide turn repeats. 512 = one reveal
 * turn + one loop turn (both seamless: yaw = uint8_t(i) wraps every 256). */
static int    nframes   = 512;
static double orb_rad   = 42.0;   /* CLOSE circle radius, blocks from centre*/
static double orb_h     = 24.0;   /* CLOSE camera height, blocks           */
static double orb_cx    = 32.5;   /* orbit centre                          */
static double orb_cz    = 32.5;
static int    orb_pitch = -14;    /* CLOSE horizon shear px (neg looks down)*/
static double wide_rad   = 78.0;  /* WIDE (settled) framing: island small  */
static double wide_h     = 48.0;  /*   in the lower water, sky+sea around   */
static int    wide_pitch = -22;
static int    reveal     = -1;    /* reveal frames; -1 = nframes/2         */
static int    flipticks = 4;      /* vblanks/frame the player should use   */
static int    band_top_override = 0;
static const char *out_path = "build/ORBIT.STR";
static const char *ppm_dir  = NULL;   /* --dump DIR: every frame as PPM    */
static int    ppm_every = 32;         /* PNG-preview stride                */

static void write_ppm(const char *path, const uint16_t *f)
{
    FILE *o = fopen(path, "wb");
    int i;
    if (!o) { perror(path); exit(1); }
    fprintf(o, "P6\n%d %d\n255\n", W, H);
    for (i = 0; i < W * H; i++) {
        uint32_t c = cry_to_rgb(f[i]);
        unsigned char rgb[3] = { (unsigned char)(c >> 16),
                                 (unsigned char)(c >> 8),
                                 (unsigned char)c };
        fwrite(rgb, 1, 3, o);
    }
    fclose(o);
}

static void put16(FILE *o, unsigned v)
{
    fputc((v >> 8) & 0xFF, o); fputc(v & 0xFF, o);
}
static void put32(FILE *o, unsigned long v)
{
    put16(o, (unsigned)(v >> 16)); put16(o, (unsigned)(v & 0xFFFF));
}

int main(int argc, char **argv)
{
    int i, y, x;
    uint16_t sky, ocean;
    uint16_t *frames;
    int min_row = H;          /* topmost non-sky row across ALL frames */
    int min_hband = H;        /* highest (lowest-row) sea line across frames */
    int band_top, band_h;
    int maxpolys = 0;
    FILE *o;

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--frames") && i + 1 < argc) nframes = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--radius") && i + 1 < argc) orb_rad = atof(argv[++i]);
        else if (!strcmp(argv[i], "--height") && i + 1 < argc) orb_h = atof(argv[++i]);
        else if (!strcmp(argv[i], "--pitch") && i + 1 < argc) orb_pitch = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--wradius") && i + 1 < argc) wide_rad = atof(argv[++i]);
        else if (!strcmp(argv[i], "--wheight") && i + 1 < argc) wide_h = atof(argv[++i]);
        else if (!strcmp(argv[i], "--wpitch") && i + 1 < argc) wide_pitch = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--reveal") && i + 1 < argc) reveal = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--ticks") && i + 1 < argc) flipticks = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--top") && i + 1 < argc) band_top_override = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--out") && i + 1 < argc) out_path = argv[++i];
        else if (!strcmp(argv[i], "--dump") && i + 1 < argc) ppm_dir = argv[++i];
        else if (!strcmp(argv[i], "--every") && i + 1 < argc) ppm_every = atoi(argv[++i]);
        else {
            fprintf(stderr,
    "usage: render_orbit [--frames N] [--radius B] [--height B] [--pitch PX]\n"
    "                    [--wradius B] [--wheight B] [--wpitch PX] [--reveal N]\n"
    "                    [--ticks VBL] [--top ROW] [--out F] [--dump DIR] [--every K]\n");
            return 2;
        }
    }
    if (nframes < 1 || nframes > 4096) { fprintf(stderr, "bad --frames\n"); return 2; }
    if (256 % nframes != 0 && nframes % 256 != 0)
        fprintf(stderr, "WARNING: %d frames does not divide the 256-step yaw "
                        "circle evenly - the orbit step will be uneven\n", nframes);

    /* the exact world the Jaguar title shows (boot backdrop, fixed seed) */
    game_init(WT_RANDOM, GM_SURVIVAL);
    world_set_radius(96);            /* cover the whole island from outside */
    world_set_surface_pool(0);       /* FULL pool: cave mouths on cliffs are
                                      * visible from sea level - a feature  */

    sky   = game_title_sky();
    ocean = rgb_to_cry(38, 84, 168); /* same open-sea blue as the vista band */

    if (reveal < 0) reveal = nframes / 2;
    if (reveal > nframes) reveal = nframes;

    frames = malloc((size_t)nframes * W * H * 2);
    if (!frames) { fprintf(stderr, "out of memory\n"); return 1; }

    for (i = 0; i < nframes; i++) {
        /* yaw: one FULL turn per 256 frames (uint8_t wraps) - so the
         * reveal->loop join (255->256) and the loop wrap (511->256) are both
         * seamless in angle. */
        uint8_t a = (uint8_t)i;
        /* pull-back ease: CLOSE framing over frames [0,reveal), smoothstep'd
         * to the WIDE framing, then held WIDE for the looping turn. */
        double s = 1.0;
        if (i < reveal) {
            double t = (double)i / (double)(reveal ? reveal : 1);
            s = t * t * (3.0 - 2.0 * t);           /* smoothstep 0..1 */
        }
        double rad = orb_rad + (wide_rad - orb_rad) * s;
        double hh  = orb_h   + (wide_h   - orb_h)   * s;
        double pv  = orb_pitch + (wide_pitch - orb_pitch) * s;
        int    pit = (int)(pv < 0 ? pv - 0.5 : pv + 0.5);
        int    hband = 120 + pit + 8;              /* per-frame sky/ocean split */
        fix R  = (fix)(rad * 65536.0);
        fix px = (fix)(orb_cx * 65536.0) + fmul(R, fsin(a));
        fix pz = (fix)(orb_cz * 65536.0) - fmul(R, fcos(a));
        fix py = (fix)(hh * 65536.0);
        uint8_t yaw = (uint8_t)(a + 128);        /* face the island centre */
        int np;

        if (hband < min_hband) min_hband = hband;

        /* the sea ACTUALLY ripples: advance the shimmer by the playback
         * tick rate so it runs at the in-game speed */
        world_water_animate((uint32_t)i * (uint32_t)flipticks);

        r_begin(fb);
        r_hband(0, hband, sky);
        r_hband(hband, H, ocean);
        r_set_camera(px, py, pz, yaw);
        r_set_pitch(pit);
        world_render(px, py, pz);
        r_flush();
        r_set_pitch(0);

        np = r_dbg_npolys();
        if (np > maxpolys) maxpolys = np;

        memcpy(frames + (size_t)i * W * H, fb, W * H * 2);

        /* topmost row that is not pure sky (island silhouette top) */
        for (y = 0; y < min_row; y++) {
            const uint16_t *row = fb + y * W;
            for (x = 0; x < W; x++)
                if (row[x] != sky) { min_row = y; break; }
            if (min_row == y) break;
        }

        if (ppm_dir) {
            char p[512];
            snprintf(p, sizeof p, "%s/orbit_%03d.ppm", ppm_dir, i);
            write_ppm(p, fb);
        } else if (ppm_every > 0 && i % ppm_every == 0) {
            char p[512];
            snprintf(p, sizeof p, "build/orbit_f%03d.ppm", i);
            write_ppm(p, fb);
        }
    }

    band_top = min_row - 4;              /* margin above the tallest peak */
    if (band_top > min_hband) band_top = min_hband; /* band must include the sea
                                                     * in EVERY frame (widest
                                                     * sea = wide framing)     */
    if (band_top < 0) band_top = 0;
    band_top &= ~1;                      /* even row (keeps offsets tidy)  */
    if (band_top_override > 0) {
        if (band_top_override > band_top)
            fprintf(stderr, "WARNING: --top %d clips terrain (needs <= %d)\n",
                    band_top_override, band_top);
        band_top = band_top_override & ~1;
    }
    band_h = H - band_top;

    printf("orbit: %d frames  close r%.0f h%.0f p%d -> wide r%.0f h%.0f p%d  "
           "reveal %d\n", nframes, orb_rad, orb_h, orb_pitch,
           wide_rad, wide_h, wide_pitch, reveal);
    printf("       max polys/frame %d (cap %d)\n", maxpolys, 32768);
    printf("       min terrain row %d, min hband %d -> band_top %d, band_h %d "
           "(%d bytes/frame)\n", min_row, min_hband, band_top, band_h,
           W * band_h * 2);
    if (band_top < 80)
        printf("WARNING: band_top %d is above the logo region (~80) - the "
               "island overlaps the static TINY ISLAND chrome\n", band_top);

    /* 20-byte header: the old 16 + u16 loop_start (frame the player loops to,
     * so the reveal plays once) + u16 reserved. */
    o = fopen(out_path, "wb");
    if (!o) { perror(out_path); return 1; }
    fputc('O', o); fputc('R', o); fputc('B', o); fputc('1', o);
    put16(o, (unsigned)nframes);
    put16(o, (unsigned)band_top);
    put16(o, (unsigned)band_h);
    put16(o, (unsigned)flipticks);
    put32(o, (unsigned long)(W * band_h * 2));
    put16(o, (unsigned)reveal);          /* loop_start */
    put16(o, 0);                          /* reserved   */
    for (i = 0; i < nframes; i++) {
        const uint16_t *f = frames + (size_t)i * W * H + band_top * W;
        for (y = 0; y < band_h * W; y++)
            put16(o, f[y]);            /* BE pixels, Jaguar-native */
    }
    fclose(o);
    printf("wrote %s (%lu bytes, %.1f MB, loop_start %d)\n", out_path,
           20ul + (unsigned long)nframes * W * band_h * 2,
           (20.0 + (double)nframes * W * band_h * 2) / 1048576.0, reveal);
    free(frames);
    return 0;
}
