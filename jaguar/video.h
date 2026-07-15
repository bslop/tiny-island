#ifndef VIDEO_H
#define VIDEO_H

#include <stdint.h>

void video_init(void);
uint16_t *video_backbuffer(void);   /* buffer to render into            */
void video_flip(uint32_t ticks);    /* queue back buffer for next vbl;
                                       ticks = the sim tick it was
                                       rendered at (the ISR publishes
                                       it with the buffer). Triple
                                       buffered: never blocks. */
void video_wait_vblank(void);       /* block until the next vblank      */
extern volatile uint32_t frame_count;

#endif
