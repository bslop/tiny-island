#ifndef CORE_CRY_H
#define CORE_CRY_H

#include <stdint.h>

/*
 * Jaguar CRY16 color. High byte = 8-bit chroma code (a Cyan/Red hue index),
 * low byte = Y (8-bit luminance/intensity). The whole game renders in CRY so
 * the Blitter's Gouraud path is native (it interpolates the Y byte per pixel;
 * darkening = scaling Y with the chroma untouched). Conversions use the
 * ground-truth Jaguar CRY palette (core/crypal_tables.h).
 */

/* 8-bit RGB -> CRY16. Chroma = nearest palette hue; Y normalised so that
 * cry_to_rgb() reconstructs the original brightness. */
uint16_t rgb_to_cry(uint8_t r, uint8_t g, uint8_t b);

/* An authored JRGB (RBG16) constant -> CRY16. */
uint16_t jrgb_to_cry(uint16_t jrgb);

/* CRY16 -> packed 0x00RRGGBB, for the Linux SDL / PPM display only
 * (the Jaguar decodes CRY in hardware). */
uint32_t cry_to_rgb(uint16_t cry);

#endif
