/*
 * render_select.c - OFFLINE pre-renderer for the Jaguar WORLD SELECT
 * screen: one slow rotating turntable of THE island each world type
 * generates, rendered here on the Linux twin and streamed on the console
 * from SELECT.STR on the GameDrive SD (jaguar/select_stream.c). A turntable
 * select: the select screen shows ONE large window of the
 * highlighted type; LEFT/RIGHT seeks between the five per-type frame
 * blocks in this one file.
 *
 * !!! SEED / GENERATOR PAIRING (do not break) !!!
 * Each preview MUST be the island the player actually gets. This tool
 * renders via game_init(type, GM_SURVIVAL), the EXACT call the Jaguar
 * makes in game_start_selected() -> game_init(sel_world, sel_mode), which
 * bakes the one seed constant (world_gen(19779u, type), core/game.c).
 * The pairing is therefore by construction: there is no seed in this
 * file to drift. What CAN desync is a STALE SELECT.STR on the SD after
 * the seed or the generator changes - re-run this tool and re-write the
 * card whenever core/world.c gen or the game.c seed changes. The tool
 * prints an FNV-1a fingerprint of each type's world_blocks so a future
 * session can prove whether the on-card previews still match the build.
 *
 * Output format (SELECT.STR, all multi-byte values BIG-endian):
 *   0  u8[4]  magic "SEL1"
 *   4  u16    types       (= WT_COUNT)
 *   6  u16    frames per type
 *   8  u16    window w    (must match core SELW_W; Blitter-encodable 224)
 *   10 u16    window h    (must match core SELW_H, 112)
 *   12 u16    cadence     (vblanks per frame @60Hz, e.g. 20 = 3 fps)
 *   14 u16    reserved 0
 *   16 u32    bytes per frame (w*h*2)
 *   20 ...    frames: type0 f0..fN-1, type1 f0..fN-1, ... raw BE CRY16
 * Seek offset of type t frame f = 20 + (t*frames + f)*bytes_per_frame.
 *
 * Bandwidth (hard GameDrive ceiling ~248 KB/s with music): 224x112x2 =
 * 50176 B/frame at cadence 20 (3 fps) = 147 KB/s video + ~11 KB/s music,
 * ~35% headroom. The tool warns if the chosen numbers exceed 160 KB/s.
 *
 * Camera: a miniature of the title orbit flyby - distant circling camera
 * over the sea, island filling the window, water shimmer advanced per
 * frame at the playback cadence. frames should divide 256 for an even
 * engine-yaw step and a seamless loop.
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

static int    nframes   = 32;     /* per type; divides 256 -> even yaw step */
static double orb_rad   = 44.0;   /* turntable radius, blocks from centre  */
static double orb_h     = 24.0;   /* camera height, blocks                 */
static double orb_cx    = 32.5;
static double orb_cz    = 32.5;
static int    orb_pitch = -14;    /* horizon shear px (negative looks down)*/
static int    cadence   = 20;     /* vblanks per frame (20 = 3 fps)        */
static int    win_w = 0, win_h = 0;   /* window size; 0 = ask the core     */
static int    crop_y_override = -1;   /* --top ROW: manual crop framing    */
static const char *out_path = "build/SELECT.STR";
static int    dump_all;           /* --dump: every frame as PPM            */

static const char *const type_names[WT_COUNT] =
    { "GREEN", "SNOWY", "CAVES", "RANDOM" };

static void write_ppm(const char *path, const uint16_t *f, int fw, int fh)
{
    FILE *o = fopen(path, "wb");
    int i;
    if (!o) { perror(path); exit(1); }
    fprintf(o, "P6\n%d %d\n255\n", fw, fh);
    for (i = 0; i < fw * fh; i++) {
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

static uint32_t world_fingerprint(void)
{
    uint32_t h = 2166136261u;
    uint32_t i;
    for (i = 0; i < (uint32_t)WORLD_N; i++)
        h = (h ^ world_blocks[i]) * 16777619u;
    return h;
}

int main(int argc, char **argv)
{
    int i, t, y, x;
    uint16_t sky, ocean;
    uint16_t *frames;                 /* all types, full 320x240 frames */
    int min_row = H;                  /* topmost terrain row, ALL types  */
    int crop_y, crop_x;
    int hband;
    int maxpolys = 0;
    uint32_t fbytes;
    FILE *o;

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--frames") && i + 1 < argc) nframes = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--radius") && i + 1 < argc) orb_rad = atof(argv[++i]);
        else if (!strcmp(argv[i], "--height") && i + 1 < argc) orb_h = atof(argv[++i]);
        else if (!strcmp(argv[i], "--pitch") && i + 1 < argc) orb_pitch = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--ticks") && i + 1 < argc) cadence = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--top") && i + 1 < argc) crop_y_override = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--out") && i + 1 < argc) out_path = argv[++i];
        else if (!strcmp(argv[i], "--dump")) dump_all = 1;
        else {
            fprintf(stderr,
    "usage: render_select [--frames N] [--radius B] [--height B] [--pitch PX]\n"
    "                     [--ticks VBL] [--top ROW] [--out F] [--dump]\n");
            return 2;
        }
    }
    if (nframes < 1 || nframes > 256) { fprintf(stderr, "bad --frames\n"); return 2; }
    if (256 % nframes != 0)
        fprintf(stderr, "WARNING: %d frames does not divide the 256-step yaw "
                        "circle - the turntable step will be uneven\n", nframes);

    /* window size comes from the core's select-screen layout so the file
     * can never disagree with the well the shell blits into */
    {
        int wx, wy;
        game_title_select_window(&wx, &wy, &win_w, &win_h);
    }
    fbytes = (uint32_t)win_w * win_h * 2;
    if (fbytes & 7) {
        fprintf(stderr, "window %dx%d: bytes/frame %u not 8-byte aligned\n",
                win_w, win_h, fbytes);
        return 2;
    }
    {
        unsigned long bps = (unsigned long)fbytes * 60ul / (unsigned)cadence;
        printf("select: %d types x %d frames, window %dx%d, cadence %d vbl "
               "(%.2f fps)\n", WT_COUNT, nframes, win_w, win_h, cadence,
               60.0 / cadence);
        printf("        %u B/frame -> %lu B/s video", fbytes, bps);
        if (bps > 163840ul)
            printf("  ** OVER the 160 KB/s budget - shrink frames/cadence **");
        printf("\n");
    }

    hband = 120 + orb_pitch + 8;      /* flat far-sea line, vista-style */
    ocean = rgb_to_cry(38, 84, 168);  /* same open-sea blue as the vista */

    frames = malloc((size_t)WT_COUNT * nframes * W * H * 2);
    if (!frames) { fprintf(stderr, "out of memory\n"); return 1; }

    for (t = 0; t < WT_COUNT; t++) {
        /* THE island this type gives the player: the same game_init the
         * Jaguar runs at game start (seed baked in core/game.c). The RANDOM
         * slot is rendered as a fun "?" island - PREVIEW ONLY (the game's
         * RANDOM stays the normal mixed world). */
        world_qmark_preview(t == WT_RANDOM);
        game_init(t, GM_SURVIVAL);
        world_set_radius(96);         /* whole island from outside        */
        world_set_surface_pool(0);    /* cave mouths on cliffs stay visible */
        sky = game_title_sky();
        printf("  type %d %-6s world fnv1a %08lx\n",
               t, type_names[t], (unsigned long)world_fingerprint());

        for (i = 0; i < nframes; i++) {
            uint8_t a = (uint8_t)((i * 256) / nframes);
            fix R  = (fix)(orb_rad * 65536.0);
            fix px = (fix)(orb_cx * 65536.0) + fmul(R, fsin(a));
            fix pz = (fix)(orb_cz * 65536.0) - fmul(R, fcos(a));
            fix py = (fix)(orb_h * 65536.0);
            uint8_t yaw = (uint8_t)(a + 128);    /* face the island centre */
            int np;

            /* the sea ripples at the playback rate, like the title orbit */
            world_water_animate((uint32_t)i * (uint32_t)cadence);

            r_begin(fb);
            r_hband(0, hband, sky);
            r_hband(hband, H, ocean);
            r_set_camera(px, py, pz, yaw);
            r_set_pitch(orb_pitch);
            world_render(px, py, pz);
            r_flush();
            r_set_pitch(0);

            np = r_dbg_npolys();
            if (np > maxpolys) maxpolys = np;

            memcpy(frames + ((size_t)t * nframes + i) * W * H, fb, W * H * 2);

            /* topmost non-sky row (island silhouette top), across ALL
             * types so every preview shares one crop (steady horizon) */
            for (y = 0; y < min_row; y++) {
                const uint16_t *row = fb + y * W;
                for (x = 0; x < W; x++)
                    if (row[x] != sky) { min_row = y; break; }
                if (min_row == y) break;
            }

            if (dump_all) {
                char p[512];
                snprintf(p, sizeof p, "build/select_t%d_f%03d.ppm", t, i);
                write_ppm(p, fb, W, H);
            }
        }
    }

    /* one shared crop window: sky margin above the tallest peak of any
     * type, sea filling the bottom; identical for all five types so the
     * horizon does not jump when the player flips L/R */
    crop_x = (W - win_w) / 2;
    crop_y = min_row - 6;
    if (crop_y + win_h > H) crop_y = H - win_h;
    if (crop_y > hband - 24) crop_y = hband - 24;  /* keep sea in frame */
    if (crop_y < 0) crop_y = 0;
    crop_y &= ~1;
    if (crop_y_override >= 0) {
        if (crop_y_override > min_row - 2)
            fprintf(stderr, "WARNING: --top %d clips terrain (peak row %d)\n",
                    crop_y_override, min_row);
        crop_y = crop_y_override & ~1;
        if (crop_y + win_h > H) crop_y = (H - win_h) & ~1;
    }
    printf("        peak terrain row %d -> crop (%d,%d) %dx%d, max polys %d\n",
           min_row, crop_x, crop_y, win_w, win_h, maxpolys);
    if (min_row < crop_y)
        printf("WARNING: island peaks clip above the window\n");

    o = fopen(out_path, "wb");
    if (!o) { perror(out_path); return 1; }
    fputc('S', o); fputc('E', o); fputc('L', o); fputc('1', o);
    put16(o, WT_COUNT);
    put16(o, (unsigned)nframes);
    put16(o, (unsigned)win_w);
    put16(o, (unsigned)win_h);
    put16(o, (unsigned)cadence);
    put16(o, 0);
    put32(o, fbytes);
    for (t = 0; t < WT_COUNT; t++)
        for (i = 0; i < nframes; i++) {
            const uint16_t *f = frames + ((size_t)t * nframes + i) * W * H;
            for (y = 0; y < win_h; y++)
                for (x = 0; x < win_w; x++)
                    put16(o, f[(crop_y + y) * W + crop_x + x]);
        }
    fclose(o);
    printf("wrote %s (%lu bytes, %.1f MB)\n", out_path,
           20ul + (unsigned long)WT_COUNT * nframes * fbytes,
           (20.0 + (double)WT_COUNT * nframes * fbytes) / 1048576.0);

    /* SELECT.STR is complete above. The PPM previews below are dev-only
     * inspection artifacts (and the select-screen composition drives the
     * front-end, which the normal build has no reason to do) - skip them
     * unless --dump so `make dist` exits cleanly here. */
    if (!dump_all) { free(frames); return 0; }

    /* per-type preview: the cropped window content of frames 0 and N/2 */
    for (t = 0; t < WT_COUNT; t++) {
        static uint16_t crop[512 * 512];
        int f2;
        for (f2 = 0; f2 < 2; f2++) {
            const uint16_t *f = frames +
                ((size_t)t * nframes + (size_t)f2 * nframes / 2) * W * H;
            char p[512];
            for (y = 0; y < win_h; y++)
                for (x = 0; x < win_w; x++)
                    crop[y * win_w + x] = f[(crop_y + y) * W + crop_x + x];
            snprintf(p, sizeof p, "build/select_%s_%c.ppm",
                     type_names[t], f2 ? 'b' : 'a');
            write_ppm(p, crop, win_w, win_h);
        }
    }

    /* full select-screen composition per type: EXACTLY what the Jaguar
     * composes - core chrome with the stream flag on, frame 0's crop
     * blitted into the window (r_copyrect C fallback) */
    {
        int wx, wy, ww, wh;
        game_title_select_window(&wx, &wy, &ww, &wh);
        game_title_select_stream(1);
        game_title_input(0);              /* seed edge detector */
        game_title_input(PAD_PAUSE);      /* attract -> select */
        game_title_input(0);
        for (t = 0; t < WT_COUNT; t++) {
            char p[512];
            int guard = 0;
            /* navigate RIGHT until the highlighted type is t (bounded: a
             * front-end flow change must never spin this forever) */
            while (game_title_selected_world() != t && guard++ < WT_COUNT * 4) {
                game_title_input(PAD_RIGHT);
                game_title_input(0);
            }
            game_title_select(fb, 16);    /* prompt visible */
            {
                const uint16_t *f = frames + (size_t)t * nframes * W * H;
                static uint16_t crop[512 * 512];
                for (y = 0; y < wh; y++)
                    for (x = 0; x < ww; x++)
                        crop[y * ww + x] = f[(crop_y + y) * W + crop_x + x];
                r_copyrect(fb, wx, wy, crop, ww, 0, 0, ww, wh);
            }
            snprintf(p, sizeof p, "build/select_screen_%s.ppm", type_names[t]);
            write_ppm(p, fb, W, H);
        }
    }

    free(frames);
    return 0;
}
