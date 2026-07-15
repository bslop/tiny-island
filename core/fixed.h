/*
 * fixed.h - 16.16 fixed point math
 *
 * The 68000 has no FPU, no 32x32 hardware multiply and no divide, so
 * none of this may touch 64-bit intermediates: libgcc's __muldi3 /
 * __divdi3 cost thousands of cycles each and made the first Jaguar
 * frame take seconds (measured on BigPEmu). Both platforms compile
 * with -fwrapv so the wraparound these routines rely on is defined
 * and identical everywhere - parity is the point.
 */
#ifndef FIXED_H
#define FIXED_H

#include <stdint.h>

typedef int32_t fix;

#define FIX_ONE   0x10000
#define FIX_HALF  0x08000

#define INT2FIX(x) ((fix)(x) << 16)
#define FIX2INT(x) ((int)((x) >> 16))

/*
 * 16.16 multiply without a 64-bit intermediate. Decompose so every
 * partial product is exact in 32 bits:
 *   (a*b)>>16 = a*bh + ah*bl + (al*bl)>>16        (mod 2^32)
 * Equal to the int64 formulation for every in-range result. Beware
 * the tempting 2-term version (a*bh + (a*bl)>>16): a*bl overflows for
 * |a| >= 1.0, e.g. 10.0 * 0.5 comes out 0 (a common two-term fixed_mul has
 * this bug). Two implementations below, identical mod 2^32: the
 * portable C reference, and a 68000 inline-asm path (four mulu.w
 * with sign corrections) because gcc -m68000 emits __mulsi3 calls
 * for every 32-bit product.
 */
#if defined(__mc68000__) && !defined(__mc68020__)
/*
 * 68000 fast path: gcc -m68000 turns every 32-bit multiply into a
 * __mulsi3 call (it will not pattern-match 16x16 from C), so spell
 * out the four mulu.w directly. Computes exactly ((a*b)>>16) mod 2^32
 * like the portable version below - the parity boot test holds the
 * two to byte-identical output.
 */
static inline uint32_t fmul_u16(uint16_t x, uint16_t y)
{
    uint32_t r = x;
    __asm__("mulu.w %1,%0" : "+d"(r) : "d"((uint32_t)y));
    return r;
}

static inline fix fmul(fix a, fix b)
{
    uint16_t al = (uint16_t)a, bl = (uint16_t)b;
    uint16_t ah = (uint16_t)((uint32_t)a >> 16);
    uint16_t bh = (uint16_t)((uint32_t)b >> 16);
    uint32_t acc = (fmul_u16(ah, bh) << 16)
                 + fmul_u16(ah, bl) + fmul_u16(al, bh)
                 + (fmul_u16(al, bl) >> 16);
    if (a < 0)
        acc -= (uint32_t)bl << 16;
    if (b < 0)
        acc -= (uint32_t)al << 16;
    return (fix)acc;
}
#else
static inline fix fmul(fix a, fix b)
{
    uint32_t al = (uint32_t)a & 0xFFFF;
    uint32_t bl = (uint32_t)b & 0xFFFF;
    return a * (b >> 16) + (fix)(a >> 16) * (fix)bl
         + (fix)((al * bl) >> 16);
}
#endif

/*
 * 16x16 -> 32 unsigned multiply: gcc -m68000 calls __mulsi3 for ANY
 * 32-bit product (it will not pattern-match the 16x16 case), so hot
 * index math (cell = z*w + x) uses this instead - one mulu.w on the
 * 68000, a plain multiply elsewhere.
 */
#if defined(__mc68000__) && !defined(__mc68020__)
static inline uint32_t mul16(uint16_t x, uint16_t y)
{
    return fmul_u16(x, y);
}
#else
static inline uint32_t mul16(uint16_t x, uint16_t y)
{
    return (uint32_t)x * y;
}
#endif

/* Exact (a<<16)/b via 48/32 restoring division - see fixed.c. */
fix fdiv(fix a, fix b);

/*
 * Reciprocal for perspective division: valid for z >= FIX_ONE/4
 * (result <= 4.0 fits 16.16 comfortably). One 32-bit divide; pair
 * with fmul instead of calling fdiv per component.
 */
static inline fix frecip(fix z)
{
    return (fix)(0xFFFFFFFFu / (uint32_t)z);
}

/*
 * Angles are 0..255 for a full turn (one byte), which makes the sin
 * table tiny and wraparound free.
 */
#define ANG_90  64
#define ANG_180 128
#define ANG_270 192

extern const fix sintab[256];

static inline fix fsin(uint8_t angle) { return sintab[angle]; }
static inline fix fcos(uint8_t angle) { return sintab[(uint8_t)(angle + 64)]; }

#endif
