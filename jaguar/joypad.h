#ifndef JAG_JOYPAD_H
#define JAG_JOYPAD_H

#include <stdint.h>

/* Scan controller port 1, returns core PAD_* bits (core/game.h) */
uint32_t joypad_read(void);
extern uint32_t joypad_raw;

#endif
