/*
 * main.c - Jaguar platform shell for the voxel game.
 *
 * The 68000 is a pure manager: bring up video, the Blitter (bands/HUD
 * fallback) and the GPU voxel kernel, then each frame tick the sim,
 * collect this frame's face/band/rect packets (no graphics math on the
 * CPU), sync the PREVIOUS frame Tom drew, show it, and kick the next -
 * the 68000 builds frame N while Tom draws N-1, and never busy-waits in
 * the render path beyond the one unavoidable sync.
 *
 * If the GPU self-test fails, gpu_* are no-ops and game_render falls
 * back to the C rasterizer over Blitter fills (still correct, just slow).
 *
 * Debug block at $3F00 (words 0-2 owned by video.c's ISR: magic, frame
 * count, front framebuffer):
 *   [3] frames rendered   [4] last joypad read   [9] gpu status
 */
#include "jaguar.h"
#include "video.h"
#include "joypad.h"
#include "blit.h"
#include "gpu.h"
#include "audio.h"
#include "orbit.h"
#include "select_stream.h"
#include "save.h"
#include "game.h"
#include "world.h"      /* WT_* world types for the boot backdrop */
#include "render.h"     /* progress screen: r_rect_screen + text   */
#include "text.h"
#include "cry.h"
#include "skunkdbg.h"   /* NOGD builds: boot milestones on `jcp -c` */

#define DBG ((volatile uint32_t *)0x3F00)

/* --- "GENERATING WORLD" progress screen + per-phase console stamps -----
 * world_gen/world_build_faces take seconds on the 68000; without this the
 * user stares at black (boot) or a frozen select screen (post-select
 * regen). The hook draws a bar via the CPU span path (Tom is idle during
 * init) and, on skunk builds, stamps each phase's start vblank so the gen
 * cost has a per-phase breakdown. Installed only around game_init calls -
 * world_build_faces also runs as an in-game edit fallback. */
static int wp_last_phase = -1;

/* cumulative bar % at each phase start (coarse; from measured splits) */
static const uint8_t wp_base[WP_DONE + 1] = {
    0, 4, 58, 62, 68, 96, 98, 100
};

static void progress_draw2(const char *label, int pct)
{
    static uint16_t white;
    uint16_t *fb = video_backbuffer();
    int bx = 76, by = 132, bw = 168, bh = 10;

    if (!white)
        white = rgb_to_cry(255, 255, 255);
    r_begin(fb);
    r_set_camera(0, 0, 0, 0);
    r_set_pitch(0);
    /* panel: black band behind text + bar (buffers may hold stale frames) */
    r_rect_screen(0, INT2FIX(100), INT2FIX(RENDER_W), INT2FIX(150), 0, 0);
    {
        int tw = text_width(label, 2);
        text_draw((RENDER_W - tw) / 2, 108, 2, label, white, 0);
    }
    r_rect_screen(INT2FIX(bx - 2), INT2FIX(by - 2),
                  INT2FIX(bx + bw + 2), INT2FIX(by + bh + 2), white, 0);
    r_rect_screen(INT2FIX(bx), INT2FIX(by),
                  INT2FIX(bx + bw), INT2FIX(by + bh), 0, 0);
    if (pct > 0)
        r_rect_screen(INT2FIX(bx), INT2FIX(by),
                      INT2FIX(bx + (bw * pct) / 100), INT2FIX(by + bh),
                      white, 0);
    r_flush();
    video_flip(0);
}

static void progress_draw(int pct)
{
    progress_draw2("GENERATING WORLD", pct);
}

/* Boot/regen progress: the GENERATING WORLD bar covers the gen - straight
 * to the bar, then the title (no branding splash). */
static void boot_progress(int phase, int done, int total)
{
    int pct;
#ifdef SKUNK_CONSOLE
    static const char *const wp_lbl[WP_DONE + 1] = {
        "ti:  palette vbl", "ti:  terrain vbl", "ti:  trees vbl",
        "ti:  hmap vbl",    "ti:  mesh vbl",    "ti:  water vbl",
        "ti:  spawn vbl",   "ti:  gen done vbl"
    };
    if (phase != wp_last_phase && phase <= WP_DONE)
        dbg_kv(wp_lbl[phase], frame_count);
#endif
    wp_last_phase = phase;
    if (phase >= WP_DONE) {
        pct = 100;
    } else {
        int lo = wp_base[phase], hi = wp_base[phase + 1];
        pct = lo;
        if (total > 0 && done > 0)
            pct += (int)((hi - lo) * done / total);
    }
    progress_draw(pct);
}

static void progress_begin(void)
{
    wp_last_phase = -1;
    world_set_progress(boot_progress);
    progress_draw(0);
}

static void progress_end(void)
{
    world_set_progress(0);
}

#ifdef HW_DEMO
/* Controller-less rig: drive a scripted camera so a capture shows the
 * blocky 3D world (tilt down off the flat spawn, then orbit + step). */
static unsigned demo_pad(void)
{
    static uint32_t t;
    unsigned p = 0;
    t++;
    if (t < 10)
        return PAD_LOOK_DOWN;               /* small tilt onto the terrain */
    if ((t & 127) < 70)
        p |= PAD_RIGHT;                      /* sweep the view around      */
    else
        p |= PAD_UP;                         /* walk into the world        */
    if ((t & 31) == 0)
        p |= PAD_A;                          /* JUMP often (hang repro)    */
    return p;
}
#endif

int main(void)
{
    uint32_t last_frame;
    uint32_t frames = 0;

    skunk_init();           /* NOGD: console up before the first print */
    dbg_str("ti: boot");
    video_init();
    blit_init();            /* Blitter backend (GPU-off fallback path) */
    gpu_init();             /* if Tom comes up, all graphics move to it */
    BG = 0;
    dbg_kx("ti: video+blit+gpu up, gpu_status", gpu_status());

    dbg_kv("ti: worldgen+mesh start, vbl", frame_count);
    progress_begin();         /* GENERATING WORLD bar over the gen */
    game_init(WT_RANDOM, GM_SURVIVAL);      /* backdrop world (matches default) */
    progress_end();
    dbg_kv("ti: world ready, vbl", frame_count);   /* boot-black length /60 = s */

#ifndef HW_AUTOSTART
    /* --- title: ATTRACT (a distant panning vista) until PAUSE, then a SELECT
     *     screen (mini models, NO world render so the pan stops) until PAUSE
     *     starts the chosen world. */
    {
        int k;
        audio_init();           /* upload DSP kernel + install GameDrive BIOS */
#ifdef GD_BENCH
        orbit_bench();          /* Phase-1 GD throughput screen (GD builds)   */
#endif
        music_start();          /* stream MUSIC.RAW from SD (no-op if no GD)   */

        /* TRUE ORBIT attract: probe FIRST - if the GD is up and the orbit
         * file is on the card, the panorama strip is never even built
         * (it is only the fallback backdrop, and Tom rendering its four
         * views cost ~5-8 s of boot + flashed half-built vistas on
         * screen). The strip is pre-blanked to flat sky so a mid-stream
         * orbit death still degrades to a clean sky + logo pan, never
         * garbage. */
        game_title_strip_blank();
        if (!orbit_start()) {
            /* No orbit: build the strip SILENTLY - Tom renders each view
             * into an undisplayed backbuffer and NOTHING flips, so the
             * screen keeps the finished progress bar until the attract
             * appears. (The old "BUILDING VISTA" flips exposed stale
             * half-rendered views sitting in the flipped buffers.) */
            dbg_kv("ti: vista build start, vbl", frame_count);
            for (k = 0; k < game_title_vista_views(); k++) {
                gpu_frame_begin();
                game_title_vista_view(video_backbuffer(), k);
                gpu_kick(video_backbuffer());
                gpu_sync();                      /* Tom finishes this view */
                game_title_vista_capture(video_backbuffer(), k);
            }
            dbg_kv("ti: vista ready, vbl", frame_count);
        }
        /* static chrome (flat sky + logo + prompt) into all THREE buffers:
         * the attract frame only re-blits the strip window below it (or,
         * on the orbit path, GD_FRead lands the streamed band below it) */
        for (k = 0; k < 3; k++) {
            game_title_overlay(video_backbuffer(), 0);
            video_flip(0);
            video_wait_vblank();
        }
        /* Open the world-select preview stream NOW (attract entry), NOT at
         * the attract->select transition: a GD_FOpen there is one more
         * blocking BIOS op at the exact moment menu input must stay snappy.
         * The handle sits idle through the attract (no reads) and the SELECT
         * screen reads from it. Fails cleanly to the diorama well if the
         * card lacks SELECT.STR. */
        select_stream_open();
        save_load(game_progress_data(), game_progress_size());  /* saved slots */
        dbg_kv("ti: title attract, vbl", frame_count);
    }
#endif

    /* OUTER loop: (menu ->) play -> a completed mission returns to the menu.
     * The one-time attract/audio setup above runs BEFORE this and is never
     * replayed; on a mission return title_state is already the mission-select
     * screen, so the title loop shows the menu (no orbit). */
    last_frame = frame_count;
    for (;;) {
#ifndef HW_AUTOSTART
      {
        uint32_t t = 0;
        for (;;) {              /* title / menu loop until a game starts */
            if (t == 2)         /* one full pan+flip cycle done */
                dbg_kv("ti: title visible, vbl", frame_count);
#ifdef HW_DEMO
            uint32_t pad = (t == 60 || t == 160) ? PAD_PAUSE : 0;
#else
            uint32_t pad = joypad_read();
#endif
            if (game_title_input(pad)) {            /* PAUSE in SELECT = start */
                music_stop();                       /* silence music, close file */
                orbit_stop();                       /* no-op (torn down at SELECT) */
                orbit_close();                      /* the deferred GD_FClose - any
                                                     * BIOS sulk hides in the regen */
                select_stream_close();              /* same: close the preview here */
                if (orbit_used_gpu()) {             /* GD blob owned GPU SRAM:  */
                    gpu_gdread_stop();              /* gate the cart EINT off,  */
                    gpu_init();                     /* restore the voxel kernel */
                }
                break;
            }
            /* PAUSE (attract -> SELECT): FULL orbit teardown - the stream
             * handle is closed and the display holds only plain
             * framebuffer pixels, so the menu is completely unaffected.
             * One-way (attract -> select -> game): no re-arm path.
             * Music keeps playing on its own handle. */
            if (game_title_in_select() && orbit_active())
                orbit_stop();
            if (!game_title_in_select() && orbit_active()) {
                /* ORBIT: read frame N+1 from SD - half-res (ORB2) into
                 * the stream buffer, expanded 2x2 into the backbuffer's
                 * band (68000 h-double + Blitter v-double); blink bar in
                 * the chrome; then flip on the file's vblank cadence for
                 * EVEN pacing. Audio ring is topped up FIRST (it drains
                 * ~180 B/frame; a ~22-90 KB blocking video read between
                 * services is well inside the 64 KB ring's ~6 s of
                 * headroom). */
                static uint32_t o_vbl;
                unsigned ot = orbit_ticks();
                music_service();
                orbit_frame(video_backbuffer());
                game_title_blink(video_backbuffer());
                if (frame_count - o_vbl >= 2u * ot) {
                    o_vbl = frame_count;            /* fell behind: resync */
                } else {
                    while (frame_count - o_vbl < ot)
                        ;
                    o_vbl += ot;                    /* strict, even cadence */
                }
                video_flip(0);
            } else if (!game_title_in_select()) {   /* ATTRACT: pan the strip */
                /* ROCK-SOLID 30: the Blitter window copy measures ~23 ms
                 * (pixel-mode src+dst DRAM page alternation - measured
                 * strip_vbl=717/512 frames), so 60 fps is out of reach;
                 * unpaced it free-runs at ~42 fps with an uneven 1-2 px
                 * cadence. Locking the flip to every SECOND vblank gives
                 * a perfectly even 2 px step at 30 Hz (the pan itself is
                 * vblank-timed, so real-time speed is unchanged). A true
                 * 60 needs zero-copy OP scrolling (FIRSTPIX) - noted as
                 * future work, the OP list code is proven-don't-touch. */
                static uint32_t last_vbl;
                game_title_strip_frame(video_backbuffer(), frame_count);
                while (frame_count - last_vbl < 2)
                    ;
                last_vbl = frame_count;
                video_flip(0);
#ifdef SKUNK_CONSOLE
                if (t && (t & 511) == 0) {   /* loop-rate probe: fps =
                                              * 60 * delta_t / delta_vbl */
                    dbg_kv("ti: attract t", (long)t);
                    dbg_kv("ti: attract vbl", frame_count);
                }
#endif
            } else {                                /* SELECT: rotating island-preview turntable */
                /* One large window of a rotating island turntable streamed
                 * from SELECT.STR (select_stream.c); LEFT/RIGHT seeks between
                 * the five per-type frame blocks. Full chrome (header, name,
                 * dots, MODE, arrows) is repainted only when the UI STATE
                 * changes - into all three display buffers - and every
                 * iteration just re-blits the window + the blinking prompt,
                 * so navigation stays snappy while the turntable turns. No GD
                 * -> game_title_select paints the diorama well instead. */
                static uint32_t sel_state = 0xFFFFFFFFu, sel_fvbl;
                static int sel_lastw = -1, sel_paint;
                uint32_t st;
                gpu_sync();                          /* drain any pending world render */
                st = game_title_select_state();
                if (st != sel_state) {               /* UI changed: repaint chrome 3x */
                    sel_state = st;
                    sel_paint = 3;
                }
                if (game_title_streaming() && select_stream_active()) {
                    int w = game_title_selected_world();
                    if (w != sel_lastw) {            /* new island: load frame 0 now */
                        select_stream_seek(w);
                        sel_lastw = w;
                        sel_fvbl = frame_count;
                    } else if (frame_count - sel_fvbl >= select_stream_ticks()) {
                        select_stream_advance();     /* next turntable frame (blocking) */
                        sel_fvbl = frame_count;
                    }
                }
                if (sel_paint > 0) {                 /* full menu into this buffer */
                    game_title_menu(video_backbuffer(), frame_count);
                    sel_paint--;
                }
                if (game_title_streaming())          /* island into the well */
                    select_stream_blit(video_backbuffer());
                game_title_select_pulse(video_backbuffer(), frame_count);
                video_flip(0);
            }
            /* Top up the DRAM ring from SD LAST: the blocking GD_FRead runs
             * while nothing else needs the bus (Tom is idle on the title).
             * In the diorama SELECT (no video stream) the loop is fast, so
             * throttle to every 4th iteration - fewer GD round-trips keeps
             * input snappy. With the preview streaming, the loop is paced by
             * the video reads, so service every iteration (the 64 KB ring
             * holds ~6 s - a blocking window read between services is safe). */
            if (!game_title_in_select() ||
                game_title_streaming() || (t & 3) == 0)
                music_service();
            t++;
        }
        dbg_kv("ti: start selected, vbl", frame_count);
        progress_begin();               /* regen wait: progress, not a frozen frame */
        game_start_selected();                      /* gen the chosen world + mode */
        progress_end();
        dbg_kv("ti: game world ready, vbl", frame_count);
      }
#endif

        last_frame = frame_count;
        for (;;) {              /* GAME loop (breaks on a mission return) */
        uint32_t now = frame_count;
        uint32_t ticks = now - last_frame;
#ifdef HW_DEMO
        uint32_t pad = demo_pad();
#else
        uint32_t pad = joypad_read();
#endif
        last_frame = now;

        if (ticks == 0)
            ticks = 1;
        if (ticks > 6)
            ticks = 6;              /* don't lurch after a slow frame */
        while (ticks--)
            game_tick(pad);

        /* collect frame N (packets only) while Tom draws N-1 ... */
        {
            static uint32_t geom_total, sync_total;
            uint32_t g0 = frame_count, g1, g2;
            gpu_frame_begin();
            game_render(video_backbuffer());
            g1 = frame_count;
            /* ... then finish N-1, show it, and kick N into a fresh buffer */
            gpu_sync();
            game_mobs(video_backbuffer());  /* mobs over Tom's world */
            game_hud(video_backbuffer());   /* HUD on top of Tom's finished world */
            g2 = frame_count;
            video_flip(0);
            gpu_kick(video_backbuffer());
            geom_total += g1 - g0;      /* 68k packet-build vblanks   */
            sync_total += g2 - g1;      /* GPU-wait vblanks           */
            DBG[13] = geom_total;
            DBG[14] = sync_total;
        }

        DBG[3] = ++frames;
        DBG[4] = pad;
        DBG[8] = gpu_faces();
        DBG[9] = gpu_status();
#ifndef HW_AUTOSTART
        if (game_progress_dirty())   /* a mission was completed -> persist */
            save_store(game_progress_data(), game_progress_size());
        if (game_return_requested())
            break;                   /* mission over -> back to the menu   */
#endif
        }                            /* GAME loop */
#ifndef HW_AUTOSTART
        game_after_return();         /* re-enter the mission-select screen  */
#else
        break;                       /* AUTOSTART: single game, then stop   */
#endif
    }                                /* OUTER loop */
    return 0;
}
