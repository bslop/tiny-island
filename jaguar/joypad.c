/*
 * joypad.c - Jaguar controller scan, port 1
 *
 * Four-strobe matrix scan per the stock shipped Jaguar controller routine (the
 * only lineage verified on hardware - do NOT trust one community isr.s,
 * its data mask reads the wrong half of the longword, which is why
 * that project needed a keyboard shim).
 *
 * Facts: a 32-bit read of $F14000 returns JOYSTICK in the high word,
 * JOYBUTS in the low word. Row data arrives active-low in JOYSTICK
 * bits 11:8 (longword bits 27:24), fire buttons in JOYBUTS bits 1:0.
 * Mask $F0FFFFFC passes exactly those; each strobe's nibble is then
 * rotated to its own bit range and AND-accumulated. After inversion
 * (active high):
 *
 *   strobe $81FE  ror 4:  bits 23:20 = R,L,D,U   bit 29 = A, 28 = Pause
 *   strobe $81FD  ror 8:  bits 19:16 = 7,4,1,*   bit 25 = B
 *   strobe $81FB  rol 12: bits  7:4  = 2,5,8,0   bit 13 = C
 *   strobe $81F7  rol 8:  bits  3:0  = 3,6,9,#   bit  9 = Option
 */
#include "jaguar.h"
#include "game.h"
#include "joypad.h"

#define JOY32 (*(volatile uint32_t *)0xF14000)

#define RAW_UP     (1u << 20)
#define RAW_DOWN   (1u << 21)
#define RAW_LEFT   (1u << 22)
#define RAW_RIGHT  (1u << 23)
#define RAW_PAUSE  (1u << 28)
#define RAW_A      (1u << 29)
#define RAW_B      (1u << 25)
#define RAW_C      (1u << 13)
#define RAW_OPTION (1u << 9)
/* numeric keypad, used for strafe (4/6) and vertical look (2/8) - see
 * the strobe/bit table above: kp4=bit18, kp6=bit2, kp2=bit7, kp8=bit5 */
#define RAW_KP4    (1u << 18)
#define RAW_KP6    (1u << 2)
#define RAW_KP2    (1u << 7)
#define RAW_KP8    (1u << 5)

static inline uint32_t ror32(uint32_t v, int n)
{
    return (v >> n) | (v << (32 - n));
}

static inline uint32_t strobe(uint16_t sel)
{
    JOYSTICK = sel;
    return JOY32 | 0xF0FFFFFCu;     /* pass rows 27:24 + buttons 1:0 */
}

/* last raw (active-high) matrix longword, for the $3F00 debug block */
uint32_t joypad_raw;

uint32_t joypad_read(void)
{
    uint32_t acc = 0xFFFFFFFFu;
    uint32_t raw, out = 0;

    acc &= ror32(strobe(0x81FE), 4);
    acc &= ror32(strobe(0x81FD), 8);
    acc &= ror32(strobe(0x81FB), 32 - 12);
    acc &= ror32(strobe(0x81F7), 32 - 8);
    raw = ~acc;                     /* active high */
    joypad_raw = raw;

    if (raw & RAW_UP)     out |= PAD_UP;
    if (raw & RAW_DOWN)   out |= PAD_DOWN;
    if (raw & RAW_LEFT)   out |= PAD_LEFT;
    if (raw & RAW_RIGHT)  out |= PAD_RIGHT;
    if (raw & RAW_A)      out |= PAD_A;
    if (raw & RAW_B)      out |= PAD_B;
    if (raw & RAW_C)      out |= PAD_C;
    if (raw & RAW_PAUSE)  out |= PAD_PAUSE;
    if (raw & RAW_OPTION) out |= PAD_OPTION;
    if (raw & RAW_KP4)    out |= PAD_STRAFE_L;
    if (raw & RAW_KP6)    out |= PAD_STRAFE_R;
    if (raw & RAW_KP2)    out |= PAD_LOOK_DOWN;
    if (raw & RAW_KP8)    out |= PAD_LOOK_UP;
    return out;
}
