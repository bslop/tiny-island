/*
 * text.c - minimal block font for menus
 *
 * An original 5x7 typeface covering only the glyphs the menus need.
 * Rows are 5-bit masks (bit 4 = leftmost); horizontal runs merge into
 * one rectangle each, drawn through r_poly_screen so the text rides
 * the normal polygon pipeline on every platform.
 */
#include "fixed.h"
#include "render.h"
#include "text.h"

#define GLYPH_W 5
#define GLYPH_H 7

static const uint8_t *glyph(char c)
{
    static const uint8_t gA[7] = {0x0E,0x11,0x11,0x1F,0x11,0x11,0x11};
    static const uint8_t gC[7] = {0x0F,0x10,0x10,0x10,0x10,0x10,0x0F};
    static const uint8_t gD[7] = {0x1E,0x11,0x11,0x11,0x11,0x11,0x1E};
    static const uint8_t gE[7] = {0x1F,0x10,0x1E,0x10,0x10,0x10,0x1F};
    static const uint8_t gG[7] = {0x0F,0x10,0x10,0x17,0x11,0x11,0x0F};
    static const uint8_t gH[7] = {0x11,0x11,0x1F,0x11,0x11,0x11,0x11};
    static const uint8_t gI[7] = {0x1F,0x04,0x04,0x04,0x04,0x04,0x1F};
    static const uint8_t gF[7] = {0x1F,0x10,0x10,0x1E,0x10,0x10,0x10};
    static const uint8_t gJ[7] = {0x07,0x02,0x02,0x02,0x12,0x12,0x0C};
    static const uint8_t gK[7] = {0x11,0x12,0x14,0x18,0x14,0x12,0x11};
    static const uint8_t gL[7] = {0x10,0x10,0x10,0x10,0x10,0x10,0x1F};
    static const uint8_t gN[7] = {0x11,0x19,0x15,0x13,0x11,0x11,0x11};
    static const uint8_t gO[7] = {0x0E,0x11,0x11,0x11,0x11,0x11,0x0E};
    static const uint8_t gR[7] = {0x1E,0x11,0x11,0x1E,0x14,0x12,0x11};
    static const uint8_t gT[7] = {0x1F,0x04,0x04,0x04,0x04,0x04,0x04};
    static const uint8_t gU[7] = {0x11,0x11,0x11,0x11,0x11,0x11,0x0E};
    static const uint8_t gV[7] = {0x11,0x11,0x11,0x11,0x0A,0x0A,0x04};
    static const uint8_t g3[7] = {0x1E,0x01,0x01,0x0E,0x01,0x01,0x1E};
    static const uint8_t gB[7] = {0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E};
    static const uint8_t gS[7] = {0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E};
    static const uint8_t gW[7] = {0x11,0x11,0x11,0x15,0x15,0x15,0x0A};
    static const uint8_t gP[7] = {0x1E,0x11,0x11,0x1E,0x10,0x10,0x10};
    static const uint8_t gM[7] = {0x11,0x1B,0x15,0x15,0x11,0x11,0x11};
    static const uint8_t gY[7] = {0x11,0x11,0x0A,0x04,0x04,0x04,0x04};
    static const uint8_t g0[7] = {0x0E,0x11,0x13,0x15,0x19,0x11,0x0E};
    static const uint8_t g1[7] = {0x04,0x0C,0x04,0x04,0x04,0x04,0x1F};
    static const uint8_t g2[7] = {0x0E,0x11,0x01,0x02,0x04,0x08,0x1F};
    static const uint8_t g4[7] = {0x02,0x06,0x0A,0x12,0x1F,0x02,0x02};
    static const uint8_t g5[7] = {0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E};
    static const uint8_t g6[7] = {0x06,0x08,0x10,0x1E,0x11,0x11,0x0E};
    static const uint8_t g7[7] = {0x1F,0x01,0x02,0x04,0x08,0x08,0x08};
    static const uint8_t g8[7] = {0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E};
    static const uint8_t g9[7] = {0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C};
    /* flanking arrows for the world-select preview window */
    static const uint8_t gLT[7] = {0x02,0x04,0x08,0x10,0x08,0x04,0x02};
    static const uint8_t gGT[7] = {0x08,0x04,0x02,0x01,0x02,0x04,0x08};
    static const uint8_t gSL[7] = {0x01,0x02,0x02,0x04,0x08,0x08,0x10}; /* '/' */
    static const uint8_t gPC[7] = {0x19,0x1A,0x02,0x04,0x08,0x0B,0x13}; /* '%' */

    switch (c) {
    case 'A': return gA;
    case 'B': return gB;
    case 'S': return gS;
    case 'W': return gW;
    case 'C': return gC;
    case 'D': return gD;
    case 'E': return gE;
    case 'F': return gF;
    case 'G': return gG;
    case 'H': return gH;
    case 'I': return gI;
    case 'J': return gJ;
    case 'K': return gK;
    case 'L': return gL;
    case 'M': return gM;
    case 'N': return gN;
    case 'Y': return gY;
    case 'O': return gO;
    case 'P': return gP;
    case 'R': return gR;
    case 'T': return gT;
    case 'U': return gU;
    case 'V': return gV;
    case '0': return g0;
    case '1': return g1;
    case '2': return g2;
    case '3': return g3;
    case '4': return g4;
    case '5': return g5;
    case '6': return g6;
    case '7': return g7;
    case '8': return g8;
    case '9': return g9;
    case '<': return gLT;
    case '>': return gGT;
    case '/': return gSL;
    case '%': return gPC;
    default:  return 0;
    }
}

static void rect(int x0, int y0, int x1, int y1, uint16_t color, fix layer)
{
    r_rect_screen(INT2FIX(x0), INT2FIX(y0),
                  INT2FIX(x1), INT2FIX(y1), color, layer);
}

void text_draw(int x, int y, int scale, const char *s,
               uint16_t color, fix layer)
{
    for (; *s; s++, x += (GLYPH_W + 1) * scale) {
        const uint8_t *g = glyph(*s);
        int row, col;
        if (!g)
            continue;                  /* unknown/space: advance only */
        for (row = 0; row < GLYPH_H; row++) {
            uint8_t bits = g[row];
            col = 0;
            while (col < GLYPH_W) {
                if (bits & (0x10 >> col)) {
                    int run = 0;
                    while (col + run < GLYPH_W &&
                           (bits & (0x10 >> (col + run))))
                        run++;
                    rect(x + col * scale, y + row * scale,
                         x + (col + run) * scale, y + (row + 1) * scale,
                         color, layer);
                    col += run;
                } else {
                    col++;
                }
            }
        }
    }
}

int text_width(const char *s, int scale)
{
    int n = 0;
    while (s[n])
        n++;
    return n * (GLYPH_W + 1) * scale - scale;
}
