/*
 * audio.c - 68000 side of the GameDrive-streamed title music.
 *
 * Boot (audio_init): upload the DSP kernel into Jerry's local RAM, program the
 * I2S clock (SCLK) and framing (SMODE), un-mute the DAC, and install the
 * GameDrive BIOS. Play (music_start): open MUSIC.RAW on the SD card, prime a
 * low-DRAM ring with the first RINGSZ bytes, hand the DSP the ring bounds and
 * start it. The DSP then streams the ring to the DAC on its own I2S interrupt
 * and loops the ring forever; each title frame the 68000 reads how far the DSP
 * has drained (its published read pointer) and refills that many bytes from the
 * SD (music_service), looping the file at EOF. music_stop halts it.
 *
 * On BigPEmu (no GameDrive) GD_Install returns non-zero: gd_ok stays 0 and
 * every play call no-ops, so the game runs silently and the boot gate is
 * unaffected. The whole path is only reached from the title screen (main.c),
 * which the hardware-autostart boot-gate build compiles out entirely.
 *
 * The ring buffer + GD workspace MUST live in low DRAM (< 0x40000): Jerry has a
 * DRAM read boundary above ~0x40000. jaguar.ld places audio.o's .bss first in
 * the .bss region to guarantee this.
 */
#include "jaguar.h"
#include "audio.h"
#include "music_info.h"          /* generated: MUSIC_SCLK (the SCLK divider) */

#define AUDIO_VOL_FULL 256       /* DSP applies vol/256 to every sample */

/* The kernel is loaded at, and entered at, the base of DSP RAM ($F1B000): the
 * reset vector there trampolines to the player. The param block sits clear of
 * the (~250-byte) kernel, 2 KB into Jerry's 8 KB local RAM:
 *   [0] ring base  [1] ring end  [2] volume  [3] DSP-published read pointer. */
#define DSP_ENTRY  0xF1B000u
#define DSP_PARAMS ((volatile uint32_t *)0xF1B800u)

/* dsp_audio.gas, assembled by rmac and .incbin'd via dsp_blob.S. */
extern const uint8_t dsp_audio_kernel[], dsp_audio_kernel_end[];

/* GameDrive BIOS calls live in gdbios_bindings.s (rmac, ELF object). rmac keeps
 * the RetroHQ leading-underscore symbol convention; m68k-linux-gnu C symbols
 * have none, so bridge to the ELF names with asm() labels. See gdbios.h for the
 * full documented API and flag values. */
extern uint16_t GD_Install(void *buf)                                    asm("_GD_Install");
extern uint16_t GD_FOpen(const char *name, uint16_t mode)                asm("_GD_FOpen");
extern uint16_t GD_FRead(uint16_t h, void *buf, uint32_t n, uint16_t fl) asm("_GD_FRead");
extern uint16_t GD_FSeek(uint16_t h, uint16_t fl, int32_t off)           asm("_GD_FSeek");
extern uint16_t GD_FClose(uint16_t h)                                    asm("_GD_FClose");
extern uint32_t GD_FSize(uint16_t h)                                     asm("_GD_FSize");
#define GD_FOPEN_READ 0x01u      /* READ | OPEN_EXISTING */
#define GD_FREAD_CPU  0u         /* blocking 68000 read (NOT the GPU-SRAM path) */
#define GD_FSEEK_SET  0u         /* seek from start */

/* --- ring buffer + GD workspace, forced into low DRAM by jaguar.ld ---------
 * RINGSZ is a power of two so the write cursor wraps with a mask. 64 KB is ~3 s
 * of headroom at the ~22 kHz playback rate -- far more than a title frame's
 * drain, so the blocking SD refills never underrun. */
#define RINGSZ 0x10000u
/* Never refill more than this in one frame: bounds the blocking GD_FRead so a
 * bogus/stale read pointer can't stall the title loop with a giant read. Well
 * above the true per-frame drain (~10934 B/s / title fps) yet far below RINGSZ,
 * so normal streaming is unaffected and the ring keeps a large safety margin. */
#define MAX_REFILL 0x4000u
static uint32_t gd_buf[12288];   /* 48 KB long-aligned GD BIOS workspace -- holds
 * the downloaded JagGD BIOS plus ample FAT scratch for file ops (prior projects only ever
 * used GD_Install + GD_DebugString, so the file path is unproven; keep this
 * generous). NOTE: an earlier "the BIOS overflowed a 4 KB gd_buf into the ring"
 * theory was a MISREAD -- see the alignment fix in music_service below. */
/* The GD BIOS read requires a WORD-ALIGNED (even) destination buffer: it stores
 * SD data with word/long moves, and a store to an odd address is a 68000 ADDRESS
 * ERROR. So the ring must be even-aligned AND every GD_FRead offset into it must
 * be even (see music_service). aligned(4) guarantees the base is even. */
static uint8_t  ring[RINGSZ] __attribute__((aligned(4)));

static int      gd_ok;           /* GameDrive present + BIOS installed        */
static int      music_on;        /* a track is open and the DSP is streaming  */
static uint16_t handle;          /* open MUSIC.RAW file handle                */
static uint32_t file_size;       /* MUSIC.RAW size in bytes                    */
static uint32_t file_pos;        /* next byte to read from the file           */
static uint32_t write_pos;       /* producer cursor into the ring [0, RINGSZ) */

/* Copy a blob into DSP local RAM. Like GPU SRAM, it must be written 32 bits at
 * a time, so round the length up to a longword. */
static void copy32(uint32_t dst, const uint8_t *src, const uint8_t *end)
{
    const uint32_t *s = (const uint32_t *)src;
    uint32_t n = (uint32_t)(end - src + 3) / 4, i;
    volatile uint32_t *d = (volatile uint32_t *)dst;
    for (i = 0; i < n; i++) d[i] = s[i];
}

/* Read `n` bytes from the file into the ring at write_pos, handling BOTH the
 * ring wrap and the file-EOF loop (each GD_FRead is bounded to one contiguous
 * span of each). Advances write_pos and file_pos; seeks back to 0 at EOF so the
 * song loops seamlessly. */
static void ring_fill(uint32_t n)
{
    while (n) {
        uint32_t ring_room = RINGSZ - write_pos;      /* until the ring wraps */
        uint32_t file_room = file_size - file_pos;    /* until file EOF       */
        uint32_t chunk = n;
        if (chunk > ring_room) chunk = ring_room;
        if (chunk > file_room) chunk = file_room;

        GD_FRead(handle, ring + write_pos, chunk, GD_FREAD_CPU);

        write_pos = (write_pos + chunk) & (RINGSZ - 1);
        file_pos += chunk;
        if (file_pos >= file_size) {                  /* EOF -> loop the track */
            GD_FSeek(handle, GD_FSEEK_SET, 0);
            file_pos = 0;
        }
        n -= chunk;
    }
}

void audio_init(void)
{
#ifdef NO_GAMEDRIVE
    /* Skunkboard build: GD_Install's SPI polls would spin forever on a cart
     * that isn't a GameDrive - never touch $F16002 here. No SD, no music. */
    gd_ok = 0;
    return;
#else
    D_CTRL  = 0;                 /* stop the DSP while we set it up            */
    D_FLAGS = 0;                 /* clear flags / disable + clear interrupts   */
    copy32(DSP_ENTRY, dsp_audio_kernel, dsp_audio_kernel_end);
    SCLK    = MUSIC_SCLK;        /* sample rate = SYSCLK / (64*(SCLK+1))       */
    SMODE   = SM_INTERNAL | SM_WSEN | SM_RISING;   /* 0x15: internal-clock I2S */
    JOYSTICK = JOY_UNMUTE;       /* take the DAC out of mute                   */

    /* Install the GameDrive BIOS into the low-DRAM workspace. Non-zero => no
     * GameDrive (e.g. BigPEmu): music stays a no-op. */
    gd_ok = (GD_Install(gd_buf) == 0);
#endif
}

void music_start(void)
{
    if (!gd_ok || music_on)
        return;

    handle = GD_FOpen("MUSIC.RAW", GD_FOPEN_READ);
    if (handle == 0xFFFFu)       /* GD_FOpen failure sentinel (u16 -1)         */
        return;
    file_size = GD_FSize(handle);
    if (file_size == 0 || file_size == 0xFFFFFFFFu) {
        GD_FClose(handle);
        return;
    }

    file_pos  = 0;
    write_pos = 0;
    ring_fill(RINGSZ);           /* prime the whole ring from file offset 0    */

    DSP_PARAMS[0] = (uint32_t)ring;             /* ring base                   */
    DSP_PARAMS[1] = (uint32_t)ring + RINGSZ;    /* ring end (one past)         */
    DSP_PARAMS[2] = AUDIO_VOL_FULL;             /* volume                      */
    DSP_PARAMS[3] = (uint32_t)ring;             /* initial read pointer        */
    D_PC   = DSP_ENTRY;          /* entry = reset trampoline at $F1B000        */
    D_CTRL = DC_DSPGO;           /* run: DSP enables I2S int + streams the ring */
    music_on = 1;
}

void music_service(void)
{
    if (!music_on)
        return;

    /* How far has the DSP drained since the last top-up? Its published read
     * pointer is an absolute address inside [ring, ring+RINGSZ). */
    uint32_t rp       = DSP_PARAMS[3];
    uint32_t read_off = (rp - (uint32_t)ring) & (RINGSZ - 1);
    uint32_t consumed = (read_off - write_pos) & (RINGSZ - 1);
    if (consumed > MAX_REFILL)
        consumed = MAX_REFILL;   /* clamp: bound the per-frame blocking read    */
    /* THE FIX: keep the refill an EVEN count so write_pos stays even and the
     * GD_FRead buffer (ring + write_pos) is always word-aligned. The DSP read
     * pointer advances one byte per sample, so read_off -- and hence consumed --
     * is frequently odd; an odd buffer made the GD BIOS store SD data to an odd
     * address = 68000 ADDRESS ERROR (was crashing the moment write_pos went
     * odd, right after the even-aligned prime fill). The deferred <=1 byte is
     * simply picked up on the next service. RINGSZ, the prime, and MUSIC.RAW's
     * size (converter pads to a multiple of 8) are all even, so every chunk in
     * ring_fill stays even too. */
    consumed &= ~1u;
    if (consumed)
        ring_fill(consumed);     /* refill the region the DSP already played   */
}

/* the orbit streamer (orbit.c) shares the installed GD BIOS */
int audio_gd_ok(void)
{
    return gd_ok;
}

void music_stop(void)
{
    D_CTRL  = 0;                 /* halt the player                            */
    D_FLAGS = 0;                 /* disable + clear the I2S interrupt          */
    LTXD = 0; RTXD = 0;          /* silence both channels                      */
    if (music_on) {
        GD_FClose(handle);
        music_on = 0;
    }
}
