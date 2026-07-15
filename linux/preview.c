/*
 * preview.c - headless render gate. Drives the shared core with a
 * scripted input track (no SDL, no window), dumps a few frames as PPMs
 * for eyeballing, and fails the build if the renderer produced a blank
 * or uniform frame. This is the Linux build's correctness gate and the
 * agent's "look at it" channel when no display is attached.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../core/render.h"
#include "../core/game.h"
#include "../core/world.h"
#include "../core/cry.h"

static uint16_t fb[RENDER_W * RENDER_H];

static void write_ppm(const char *path)
{
    FILE *f = fopen(path, "wb");
    int i;
    if (!f) { perror(path); return; }
    fprintf(f, "P6\n%d %d\n255\n", RENDER_W, RENDER_H);
    for (i = 0; i < RENDER_W * RENDER_H; i++) {
        uint32_t c = cry_to_rgb(fb[i]);   /* framebuffer is CRY16 */
        unsigned char rgb[3];
        rgb[0] = (unsigned char)(c >> 16);
        rgb[1] = (unsigned char)(c >> 8);
        rgb[2] = (unsigned char)c;
        fwrite(rgb, 1, 3, f);
    }
    fclose(f);
}

/* run n ticks with a fixed pad, then render one frame to a PPM */
static void scene(unsigned pad, int n, const char *path)
{
    int i;
    for (i = 0; i < n; i++)
        game_tick(pad);
    game_render(fb);
    game_mobs(fb);
    game_hud(fb);
    write_ppm(path);
}

static int frame_ok(const char *tag)
{
    int i, non_sky = 0;
    uint16_t first = fb[0];
    int distinct = 0;

    for (i = 0; i < RENDER_W * RENDER_H; i++) {
        if (fb[i] != first) distinct = 1;
        /* count pixels that are not the flat sky/ground bands */
        if (i > RENDER_W * 20 && i < RENDER_W * 220) non_sky++;
    }
    if (!distinct) {
        fprintf(stderr, "GATE FAIL (%s): frame is a single flat color\n", tag);
        return 0;
    }
    (void)non_sky;
    return 1;
}

int main(void)
{
    int ok = 1;

    game_init(WT_RANDOM, GM_SURVIVAL);

    /* settle one tick so gravity seats the player on the ground */
    scene(0, 2, "build/linux/preview_spawn.ppm");
    ok &= frame_ok("spawn");
    printf("spawn:  polys(hud)=%d\n", r_dbg_npolys());

    /* look down at the ground to check top faces + winding */
    scene(PAD_LOOK_DOWN, 12, "build/linux/preview_down.ppm");
    ok &= frame_ok("look-down");

    /* turn to sweep the scene */
    scene(PAD_RIGHT, 40, "build/linux/preview_turn.ppm");
    ok &= frame_ok("turn");

    /* walk forward a while */
    scene(PAD_UP, 60, "build/linux/preview_walk.ppm");
    ok &= frame_ok("walk");

    /* look up at the sky/treetops */
    scene(PAD_LOOK_UP, 24, "build/linux/preview_up.ppm");
    ok &= frame_ok("look-up");

    /* title panorama: build the 4-view strip, compose one attract frame
     * (window blit straddling a seam + static logo band) - the same code
     * the Jaguar attract runs, minus the Blitter hook */
    {
        int k;
        for (k = 0; k < game_title_vista_views(); k++) {
            game_title_vista_view(fb, k);
            game_title_vista_capture(fb, k);
        }
        game_title_strip_frame(fb, 300);     /* window across seam 0->1 */
        game_title_overlay(fb, 0);
        write_ppm("build/linux/preview_title.ppm");
        ok &= frame_ok("title");
    }

    /* Menu flow: ATTRACT -> MODE MENU -> FREEFORM world select (diorama
     * fallback path, no SELECT.STR stream) and the MISSION select. */
    {
        game_title_input(0);                 /* seed the edge detector */
        game_title_input(PAD_PAUSE);         /* attract -> mode menu */
        game_title_input(0);
        game_title_menu(fb, 16);
        write_ppm("build/linux/preview_modemenu.ppm");
        ok &= frame_ok("mode-menu");

        game_title_input(PAD_PAUSE);         /* FREEFORM -> world select */
        game_title_input(0);
        game_title_menu(fb, 16);
        write_ppm("build/linux/preview_select.ppm");
        ok &= frame_ok("select");
    }

    printf(ok ? "GATE PASS\n" : "GATE FAIL\n");
    return ok ? 0 : 1;
}
