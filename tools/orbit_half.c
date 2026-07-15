/*
 * orbit_half.c - downsample a full-band ORBIT.STR (ORB1, 320-wide rows)
 * into the HALF-RESOLUTION stream ORBITH.STR (ORB2, 160-wide rows) the
 * Jaguar displays through an OP scaled bitmap object (2x both axes).
 *
 * Why half-res: the GameDrive file API sustains only ~250 KB/s on real
 * hardware (measured, every transport - CLAUDE.md), so the full band
 * (88,320 B/frame) can never stream at a watchable rate. 160x69 frames
 * are 22,080 B: at the ORB2 cadence of 8 vblanks (7.5 fps locked) the
 * stream needs 165.6 KB/s - ~29% headroom under the measured
 * with-music rate.
 *
 * Quality: 2x2 box filter through RGB space. CRY chroma bytes are
 * palette indices - averaging CRY values directly is meaningless; each
 * source pixel is decoded with the engine's own cry_to_rgb, the four
 * RGB values averaged, and the result re-encoded with the engine's
 * rgb_to_cry, so the stream uses exactly the colors the Jaguar shows.
 *
 * ORB2 layout (all BE): "ORB2", u16 frames, u16 band_top (DISPLAY row of
 * the doubled band), u16 rows (SOURCE rows per frame; displayed 2x),
 * u16 flip_ticks, u32 bytes/frame (= 160*rows*2), u16 loop_start (frame the
 * player loops back to - the pull-back reveal plays once), u16 reserved,
 * then raw BE CRY16 frames. Source rows are 160 pixels wide.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "../core/cry.h"

#define SRC_W 320
#define DST_W 160

static unsigned get16(const uint8_t *p) { return ((unsigned)p[0] << 8) | p[1]; }
static void put16(FILE *o, unsigned v) { fputc((v >> 8) & 0xFF, o); fputc(v & 0xFF, o); }
static void put32(FILE *o, unsigned long v) { put16(o, (unsigned)(v >> 16)); put16(o, (unsigned)(v & 0xFFFF)); }

int main(int argc, char **argv)
{
    const char *in_path  = argc > 1 ? argv[1] : "build/ORBIT.STR";
    const char *out_path = argc > 2 ? argv[2] : "build/ORBITH.STR";
    unsigned ticks_out   = argc > 3 ? (unsigned)atoi(argv[3]) : 8;
    FILE *in, *out;
    uint8_t hdr[20];
    unsigned frames, top, rows, drows, loop_start;
    unsigned long fbytes, i;
    uint8_t *src;
    uint16_t *dst;

    in = fopen(in_path, "rb");
    if (!in) { perror(in_path); return 1; }
    if (fread(hdr, 1, 20, in) != 20 || memcmp(hdr, "ORB1", 4) != 0) {
        fprintf(stderr, "%s: not an ORB1 stream\n", in_path);
        return 1;
    }
    frames = get16(hdr + 4);
    top    = get16(hdr + 6);
    rows   = get16(hdr + 8);
    fbytes = ((unsigned long)get16(hdr + 12) << 16) | get16(hdr + 14);
    loop_start = get16(hdr + 16);      /* carried through unchanged */
    if (fbytes != (unsigned long)SRC_W * rows * 2 || (rows & 1)) {
        fprintf(stderr, "unexpected geometry (rows %u, fbytes %lu)\n",
                rows, fbytes);
        return 1;
    }
    drows = rows / 2;

    src = malloc(fbytes);
    dst = malloc((size_t)DST_W * drows * 2);
    if (!src || !dst) { fprintf(stderr, "oom\n"); return 1; }

    out = fopen(out_path, "wb");
    if (!out) { perror(out_path); return 1; }
    fputc('O', out); fputc('R', out); fputc('B', out); fputc('2', out);
    put16(out, frames);
    put16(out, top);            /* display row of the doubled band */
    put16(out, drows);          /* SOURCE rows per frame           */
    put16(out, ticks_out);
    put32(out, (unsigned long)DST_W * drows * 2);
    put16(out, loop_start);     /* frame the player loops back to  */
    put16(out, 0);              /* reserved                        */

    for (i = 0; i < frames; i++) {
        unsigned x, y;
        if (fread(src, 1, fbytes, in) != fbytes) {
            fprintf(stderr, "short read at frame %lu\n", i);
            return 1;
        }
        for (y = 0; y < drows; y++)
            for (x = 0; x < DST_W; x++) {
                unsigned r = 0, g = 0, b = 0, k;
                for (k = 0; k < 4; k++) {
                    unsigned sx = 2 * x + (k & 1), sy = 2 * y + (k >> 1);
                    const uint8_t *p = src + (sy * SRC_W + sx) * 2;
                    uint32_t c = cry_to_rgb((uint16_t)get16(p));
                    r += (c >> 16) & 0xFF;
                    g += (c >> 8) & 0xFF;
                    b += c & 0xFF;
                }
                dst[y * DST_W + x] =
                    rgb_to_cry((uint8_t)(r / 4), (uint8_t)(g / 4),
                               (uint8_t)(b / 4));
            }
        for (y = 0; y < (unsigned)DST_W * drows; y++)
            put16(out, dst[y]);
    }
    fclose(in);
    fclose(out);
    printf("wrote %s: %u frames %ux%u @%u vbl (%lu B/frame, %.1f KB/s, "
           "%.1f MB)\n", out_path, frames, DST_W, drows, ticks_out,
           (unsigned long)DST_W * drows * 2,
           (double)DST_W * drows * 2 * 60.0 / ticks_out / 1024.0,
           (20.0 + (double)frames * DST_W * drows * 2) / 1048576.0);
    return 0;
}
