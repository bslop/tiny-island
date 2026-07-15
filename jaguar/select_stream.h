/*
 * select_stream.h - carousel WORLD SELECT preview (68000 side).
 *
 * The select screen shows ONE large window of a slowly rotating turntable of
 * THE island each world type generates. Each type's turntable is pre-rendered
 * on the Linux twin (tools/render_select.c) from the exact seed+generator the
 * Jaguar uses at game start, so the island the player watches is the island
 * they get. All five types live in one file (SELECT.STR) on the GameDrive SD;
 * LEFT/RIGHT seeks between the per-type frame blocks on ONE open handle
 * (seeks are cheap + proven safe - unlike a mid-title GD_FClose, which sours
 * the cart SPI). The window is 224x112 CRY16, read 1:1 into a scratch buffer
 * and Blitter-copied into the select-screen well each redraw.
 *
 * GameDrive-only: without a GD or the file, select_stream_open() returns 0 and
 * the select screen shows the mini diorama art fallback (core game_title_select
 * world_mini). Coexists with the music stream (its own handle); the select
 * loop services the audio ring alongside the video reads.
 */
#ifndef PLATFORM_JAG_SELECT_STREAM_H
#define PLATFORM_JAG_SELECT_STREAM_H

#include <stdint.h>

int  select_stream_open(void);          /* open+parse SELECT.STR; 1 = streaming */
int  select_stream_active(void);        /* 0 after a read error -> diorama       */
void select_stream_seek(int type);      /* L/R: jump to a type block, load fr 0  */
void select_stream_advance(void);       /* blocking-read the next turntable frame */
void select_stream_blit(uint16_t *fb);  /* Blitter the current frame into the well */
unsigned select_stream_ticks(void);     /* vblanks per frame (pacing, from header)*/
void select_stream_close(void);         /* the real GD_FClose - title exit only  */

#endif /* PLATFORM_JAG_SELECT_STREAM_H */
