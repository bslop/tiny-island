#ifndef CORE_GAME_H
#define CORE_GAME_H

#include <stdint.h>

/*
 * Platform-neutral game layer. Each platform shell maps its input
 * device to PAD_* bits, calls game_tick() once per 60Hz tick and
 * game_render() once per displayed frame. All simulation is fixed
 * point and tick-counted, so every platform plays identically.
 */

#define PAD_UP        0x0001   /* walk forward           */
#define PAD_DOWN      0x0002   /* walk back              */
#define PAD_LEFT      0x0004   /* turn left              */
#define PAD_RIGHT     0x0008   /* turn right             */
#define PAD_A         0x0010   /* jump                   */
#define PAD_B         0x0020   /* break the target block */
#define PAD_C         0x0040   /* place a block          */
#define PAD_PAUSE     0x0080
#define PAD_OPTION    0x0100   /* cycle the held block   */
#define PAD_LOOK_UP   0x0200
#define PAD_LOOK_DOWN 0x0400
#define PAD_STRAFE_L  0x0800
#define PAD_STRAFE_R  0x1000

#define MUSIC_NONE  0
#define MUSIC_TITLE 1          /* title-screen track (Jaguar shell -> music_start) */
int game_music(void);          /* MUSIC_TITLE on the title screen, else MUSIC_NONE */

/* game modes offered on the title screen */
enum { GM_BUILDER, GM_SURVIVAL };
void game_init(int world_type, int game_mode);
void game_tick(unsigned pad);
void game_render(uint16_t *framebuffer);   /* the world (queues Tom's frame) */
void game_mobs(uint16_t *framebuffer);     /* mob billboards - AFTER gpu_sync, before HUD */
void game_hud(uint16_t *framebuffer);      /* HUD overlay - call AFTER gpu_sync */

/* the held block's top color (RBG16), for a platform HUD swatch */
int game_held_color(void);
int game_health(void);         /* current hit points, 0..20 */
int game_inv(int b);
int game_mob_count(void);
void game_dbg_teleport(int x,int y,int z);
void game_dbg_win_mission(void);   /* test hook: force objective complete */
/* ATTRACT panorama: the vista is rendered once (4 x 90-degree views into
 * a 1280-wide strip), then each frame is a Blitter window copy - see
 * game.c. Platform flow: for each k in 0..views-1 render the view, let
 * the GPU finish, capture; paint the static top (overlay) once into each
 * framebuffer; then per frame call strip_frame + flip. */
void game_title_strip_blank(void);   /* pre-fill the strip with flat sky */
int  game_title_vista_views(void);
int  game_title_vista_top(void);
void game_title_vista_view(uint16_t *fb, int k);
void game_title_vista_capture(const uint16_t *fb, int k);
void game_title_strip_frame(uint16_t *fb, uint32_t t);
void game_title_blink(uint16_t *fb);                /* fps blink bar (top-right) */
uint16_t game_title_sky(void);
void game_title_overlay(uint16_t *fb, uint32_t t);  /* static sky+logo+prompt */
void game_title_select(uint16_t *fb, uint32_t t);   /* SELECT: full chrome redraw   */
void game_title_menu(uint16_t *fb, uint32_t t);     /* draw the current menu screen */
int  game_title_streaming(void);                    /* 1 = stream island into window*/
int  game_mission(void);                            /* -1 freeform, else mission idx*/
/* SELECT screen support for the shell's streamed island preview window
 * (jaguar/select_stream.c). The core draws everything EXCEPT the window
 * interior when the stream flag is on; without a stream the well shows
 * the mini diorama fallback. */
void game_title_select_stream(int on);              /* 1 = shell fills the window   */
void game_title_select_window(int *x, int *y, int *w, int *h);
int  game_title_selected_world(void);               /* highlighted type (seek key)  */
uint32_t game_title_select_state(void);             /* packed UI state (repaint key)*/
void game_title_select_pulse(uint16_t *fb, uint32_t t); /* blinking prompt only     */
/* the attract panorama strip's memory, reusable once SELECT is reached
 * (one-way flow) - holds the SELECT.STR frame double-buffer on the Jaguar */
uint16_t *game_title_strip_scratch(uint32_t *bytes);
int  game_title_input(unsigned pad);                /* drive title; 1 = start game  */
int  game_title_in_select(void);                    /* 0 attract (render world), 1 select */
void game_start_selected(void);                     /* gen the chosen world + enter */
/* mission return-to-menu: game_tick sets game_return_requested() a beat after
 * a mission completes; the platform then calls game_after_return() to drop
 * back to the mission-select screen. */
int  game_return_requested(void);
void game_after_return(void);
/* progression save blob (jaguar/save.c persists it to the GameDrive SD).
 * game_progress_dirty() read-clears: poll it in the game loop to save on
 * change; load into game_progress_data() at boot. */
void *game_progress_data(void);
int   game_progress_size(void);
int   game_progress_dirty(void);

#endif
