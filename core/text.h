#ifndef CORE_TEXT_H
#define CORE_TEXT_H

#include <stdint.h>
#include "fixed.h"

/* Block-font text through the polygon pipeline (see text.c). The
 * camera must be parked at the origin (r_set_camera(0,0,0,0)). */
void text_draw(int x, int y, int scale, const char *s,
               uint16_t color, fix layer);
int text_width(const char *s, int scale);

#endif
