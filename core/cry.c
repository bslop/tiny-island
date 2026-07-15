/*
 * cry.c - RGB <-> Jaguar CRY16 conversion (see cry.h).
 *
 * Uses the authentic Atari tga2cry CRY->RGB base table (core/crypal_tables.h):
 * a chroma code C (the high byte, = (cyan<<4)|red) selects a base RGB, and the
 * pixel color is (Y * base) >> 8. This is exactly what Tom does, so the Linux
 * decode matches real hardware. rgb_to_cry/jrgb_to_cry run once at init.
 */
#include "cry.h"
#include "crypal_tables.h"

/* Per-chroma reciprocal of |base|^2, computed once on first use: replaces
 * the per-candidate 32-bit software division (the 68000 has none - each
 * __divsi3 on a >16-bit divisor is a ~1000-cycle bit loop, and this loop
 * ran 256 divisions per conversion = ~26 s of the original 53 s boot).
 * y = 256*dot/den becomes ((dot>>2) * inv31[i]) >> 21 with
 * inv31 = floor(2^31/den); den >= 65025 (every base has a 255 component)
 * so inv31 fits 16 bits and the multiply is one hardware mulu.w. The
 * approximation can move Y by at most 1 count vs the exact floor -
 * invisible, and the chosen chroma is still (near-)least-error. */
static uint16_t cry_inv31[256];
static int cry_inv_ready;

/* GCC's value-range pass proves the 16-bit truncations below are no-ops
 * and keeps the operands in 32-bit registers, which stops the m68k
 * backend matching its 16x16 mulu.w pattern - every product then calls
 * __mulsi3 (~5x slower). This empty asm hides the range so the operand
 * stays a real 16-bit value. No-op for other targets/compilers. */
#if defined(__GNUC__) && defined(__mc68000__)
#define CRY_OPAQUE16(v) __asm__("" : "+d"(v))
#else
#define CRY_OPAQUE16(v) ((void)0)
#endif

uint16_t rgb_to_cry(uint8_t r, uint8_t g, uint8_t b)
{
    int i, bestc = 0, bestY = 0;
    uint32_t bestd = 0xffffffffu;

    if (!cry_inv_ready) {
        for (i = 0; i < 256; i++) {
            uint32_t br = cry_base_rgb[i][0], bg = cry_base_rgb[i][1],
                     bb = cry_base_rgb[i][2];
            uint32_t den = br * br + bg * bg + bb * bb;
            cry_inv31[i] = den ? (uint16_t)(0x80000000u / den) : 0;
        }
        cry_inv_ready = 1;
    }
    for (i = 0; i < 256; i++) {
        /* all products are named-16-bit x 16-bit -> one mulu.w/muls.w
         * each on the 68000 (SImode operands would call __mulsi3) */
        uint16_t br = cry_base_rgb[i][0], bg = cry_base_rgb[i][1],
                 bb = cry_base_rgb[i][2];
        uint32_t dot = (uint32_t)r * br + (uint32_t)g * bg + (uint32_t)b * bb;
        uint16_t d16, y16;
        uint32_t y, d;
        int16_t dr, dg, db;
        if (!cry_inv31[i]) continue;                 /* black base */
        d16 = (uint16_t)(dot >> 2);
        CRY_OPAQUE16(d16);
        y = ((uint32_t)d16 * cry_inv31[i]) >> 21;    /* ~256*dot/den */
        if (y > 255) y = 255;
        y16 = (uint16_t)y;
        CRY_OPAQUE16(y16);
        dr = (int16_t)(r - (((uint32_t)y16 * br) >> 8));
        dg = (int16_t)(g - (((uint32_t)y16 * bg) >> 8));
        db = (int16_t)(b - (((uint32_t)y16 * bb) >> 8));
        d = (uint32_t)((int32_t)dr * dr + (int32_t)dg * dg + (int32_t)db * db);
        if (d < bestd) { bestd = d; bestc = i; bestY = (int)y; }
    }
    return (uint16_t)((bestc << 8) | bestY);
}

uint16_t jrgb_to_cry(uint16_t j)
{
    /* JRGB is RBG16: bits 15-11 = R5, 10-6 = B5, 5-0 = G6 */
    int r = ((j >> 11) & 31) << 3;
    int b = ((j >> 6) & 31) << 3;
    int g = (j & 63) << 2;
    return rgb_to_cry((uint8_t)r, (uint8_t)g, (uint8_t)b);
}

uint32_t cry_to_rgb(uint16_t cry)
{
    int c = (cry >> 8) & 0xFF, y = cry & 0xFF;
    int r = (y * cry_base_rgb[c][0]) >> 8;
    int g = (y * cry_base_rgb[c][1]) >> 8;
    int b = (y * cry_base_rgb[c][2]) >> 8;
    return ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}
