/*
 * orbit.h - GameDrive-streamed ORBITING title attract (68000 side).
 *
 * The true orbit (camera circling the island - real parallax) cannot come
 * from the rotation-only panorama strip, so it is PRE-RENDERED on the Linux
 * twin (tools/render_orbit.c) and streamed from ORBIT.STR on the SD card at
 * playback, like FMV. The world is static during the attract, so the
 * pre-render is exact. Each frame is a raw CRY16 band (rows band_top..239)
 * that GD_FRead lands DIRECTLY in the backbuffer - zero copies, no pixels
 * touched by the 68000; rows above the band are the static sky + logo chrome
 * painted once at attract entry (game_title_overlay).
 *
 * Strictly a GameDrive-build feature: without a GD, or without ORBIT.STR on
 * the card, orbit_start() returns 0 and the title falls back to the existing
 * panorama strip attract (which is why the strip is still built at boot).
 */
#ifndef PLATFORM_JAG_ORBIT_H
#define PLATFORM_JAG_ORBIT_H

#include <stdint.h>

int  orbit_start(void);            /* open+parse ORBIT.STR; 1 = streaming on */
int  orbit_active(void);           /* still healthy? (0 after a read error)  */
void orbit_frame(uint16_t *fb);    /* blocking-read the next band into fb    */
unsigned orbit_ticks(void);        /* vblanks per frame (pacing, from header)*/
void orbit_stop(void);             /* stop stream+display, NO GD calls (PAUSE:
                                    * a GD_FClose here soured the SPI state and
                                    * froze SELECT input - see orbit.c)       */
void orbit_close(void);            /* the real GD_FClose - title exit only   */
int  orbit_used_gpu(void);         /* GD GPU-read blob clobbered the voxel
                                    * kernel: gpu_init() again at title exit */

#ifdef GD_BENCH
void orbit_bench(void);            /* Phase-1 GD_FRead throughput screen     */
#endif

#endif /* PLATFORM_JAG_ORBIT_H */
