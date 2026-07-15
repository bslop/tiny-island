/*
 * fixed.c - exact 16.16 division
 *
 * (a<<16)/b without __divdi3: the dividend is 48 bits, so when the
 * high part is nonzero we run a 32-step restoring division. Hot paths
 * should prefer frecip() + fmul() (one hardware-assisted divide); this
 * is for slopes and clips where exactness matters.
 */
#include "fixed.h"

fix fdiv(fix a, fix b)
{
    uint32_t ua, ub, hi, lo, q;
    int i;
    int neg = (a ^ b) < 0;

    if (b == 0)
        return (a >= 0) ? 0x7FFFFFFF : -0x7FFFFFFF;

    ua = (a < 0) ? (uint32_t)-a : (uint32_t)a;
    ub = (b < 0) ? (uint32_t)-b : (uint32_t)b;

    hi = ua >> 16;
    lo = ua << 16;

    if (hi == 0) {
        q = lo / ub;
    } else if (hi >= ub) {
        q = 0x7FFFFFFF;                 /* quotient overflows: saturate */
    } else {
        q = 0;
        for (i = 0; i < 32; i++) {
            hi = (hi << 1) | (lo >> 31);
            lo <<= 1;
            q <<= 1;
            if (hi >= ub) {
                hi -= ub;
                q |= 1;
            }
        }
    }
    return neg ? -(fix)q : (fix)q;
}
