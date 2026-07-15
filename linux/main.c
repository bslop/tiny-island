/*
 * Linux dev harness for the Jaguar voxel game. Plays through the shared
 * fixed-point core at the Jaguar's exact 320x240 resolution, so what
 * you see here is what the console renders.
 *
 * Controls:
 *   W/S or Up/Down     walk forward / back
 *   Left/Right or Q/E  turn
 *   A / D              strafe
 *   R / F              look up / down
 *   Space              jump
 *   Left mouse         break the targeted block
 *   Right mouse        place the held block
 *   Tab                cycle the held block
 *   P                  pause      Esc  quit
 */
#include <SDL2/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../core/render.h"
#include "../core/game.h"
#include "../core/world.h"
#include "../core/cry.h"

#define TICK_MS (1000.0 / 60.0)

static unsigned scan_pad(void)
{
    const Uint8 *k = SDL_GetKeyboardState(NULL);
    unsigned pad = 0;
    Uint32 mb = SDL_GetMouseState(NULL, NULL);

    if (k[SDL_SCANCODE_W] || k[SDL_SCANCODE_UP])    pad |= PAD_UP;
    if (k[SDL_SCANCODE_S] || k[SDL_SCANCODE_DOWN])  pad |= PAD_DOWN;
    if (k[SDL_SCANCODE_LEFT]  || k[SDL_SCANCODE_Q]) pad |= PAD_LEFT;
    if (k[SDL_SCANCODE_RIGHT] || k[SDL_SCANCODE_E]) pad |= PAD_RIGHT;
    if (k[SDL_SCANCODE_A]) pad |= PAD_STRAFE_L;
    if (k[SDL_SCANCODE_D]) pad |= PAD_STRAFE_R;
    if (k[SDL_SCANCODE_R]) pad |= PAD_LOOK_UP;
    if (k[SDL_SCANCODE_F]) pad |= PAD_LOOK_DOWN;
    if (k[SDL_SCANCODE_SPACE]) pad |= PAD_A;
    if (k[SDL_SCANCODE_TAB])   pad |= PAD_OPTION;
    if (k[SDL_SCANCODE_P])     pad |= PAD_PAUSE;
    if (mb & SDL_BUTTON(SDL_BUTTON_LEFT))  pad |= PAD_B;
    if (mb & SDL_BUTTON(SDL_BUTTON_RIGHT)) pad |= PAD_C;
    return pad;
}

/* Jaguar CRY16 -> ARGB8888 (framebuffer is CRY) */
static Uint32 rbg_to_argb(uint16_t p)
{
    return 0xFF000000u | cry_to_rgb(p);
}

int main(int argc, char **argv)
{
    static uint16_t fb[RENDER_W * RENDER_H];
    static Uint32 pixels[RENDER_W * RENDER_H];
    double tick_acc = 0.0;
    Uint32 last_ms, fps_ms;
    int fps_frames = 0, running = 1, scale = 3, i;

    for (i = 1; i < argc; i++)
        if (strcmp(argv[i], "--scale") == 0 && i + 1 < argc) {
            scale = atoi(argv[++i]);
            if (scale < 1) scale = 1;
            if (scale > 8) scale = 8;
        }

    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        SDL_Log("SDL_Init failed: %s", SDL_GetError());
        return 1;
    }
    SDL_Window *win = SDL_CreateWindow("Tiny Island",
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
        RENDER_W * scale, RENDER_H * scale, 0);
    SDL_Renderer *ren = SDL_CreateRenderer(win, -1,
        SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    SDL_RenderSetLogicalSize(ren, RENDER_W, RENDER_H);
    SDL_Texture *tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888,
        SDL_TEXTUREACCESS_STREAMING, RENDER_W, RENDER_H);

    game_init(WT_RANDOM, GM_SURVIVAL);
    last_ms = fps_ms = SDL_GetTicks();

    while (running) {
        SDL_Event ev;
        Uint32 now;
        unsigned pad;
        int steps;

        while (SDL_PollEvent(&ev))
            if (ev.type == SDL_QUIT ||
                (ev.type == SDL_KEYDOWN &&
                 ev.key.keysym.scancode == SDL_SCANCODE_ESCAPE))
                running = 0;

        now = SDL_GetTicks();
        tick_acc += now - last_ms;
        last_ms = now;
        steps = (int)(tick_acc / TICK_MS);
        if (steps > 0)
            tick_acc -= steps * TICK_MS;
        if (steps > 6)
            steps = 6;

        pad = scan_pad();
        while (steps--)
            game_tick(pad);

        game_render(fb);
        game_mobs(fb);          /* mobs over the world */
        game_hud(fb);           /* HUD on top (synchronous on Linux) */
        for (i = 0; i < RENDER_W * RENDER_H; i++)
            pixels[i] = rbg_to_argb(fb[i]);
        SDL_UpdateTexture(tex, NULL, pixels, RENDER_W * 4);
        SDL_RenderClear(ren);
        SDL_RenderCopy(ren, tex, NULL, NULL);
        SDL_RenderPresent(ren);

        if (++fps_frames, now - fps_ms >= 1000) {
            char t[64];
            snprintf(t, sizeof(t), "Tiny Island - %d fps", fps_frames);
            SDL_SetWindowTitle(win, t);
            fps_frames = 0;
            fps_ms = now;
        }
    }

    SDL_DestroyTexture(tex);
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    SDL_Quit();
    return 0;
}
