/*
 * save.c - Tiny Island progression persistence on the GameDrive SD.
 *
 * File TINYISLE.SAV = 4-byte magic "TI01" + the caller's blob (the 3 per-slot
 * mission bitmask bytes). Boot calls save_load(); a mission completion calls
 * save_store(). All GD ops are guarded and benign:
 *  - Load FInfo-guards the FOpen (a missing-file FOpen(READ) HANGS the cart -
 *    hard-won, see CLAUDE.md), so a first run with no save just returns 0.
 *  - Store uses FOpen(WRITE) which creates/truncates the file. **GD_FWrite
 *    from the running game is UNVERIFIED on this hardware** - this is the one
 *    risky new path; every failure path here is benign (RAM-only), but the
 *    write itself must be validated on the real cart. If FOpen(WRITE) on a
 *    not-yet-existing name misbehaves on hardware, that is where to look.
 * NOGD builds compile every GD call out (progression stays RAM-only).
 */
#include "save.h"
#include <stdint.h>

#ifndef NO_GAMEDRIVE
extern uint16_t GD_FOpen(const char *name, uint16_t mode)                asm("_GD_FOpen");
extern uint16_t GD_FRead(uint16_t h, void *buf, uint32_t n, uint16_t fl) asm("_GD_FRead");
extern uint16_t GD_FWrite(uint16_t h, void *buf, uint32_t n)             asm("_GD_FWrite");
extern uint16_t GD_FClose(uint16_t h)                                    asm("_GD_FClose");
extern uint16_t GD_FInfo(const char *name, void *buf, uint16_t fl)       asm("_GD_FInfo");
extern int audio_gd_ok(void);
#define GD_FOPEN_READ  0x01u
#define GD_FOPEN_WRITE 0x02u
#define GD_FOPEN_CREATE_ALWAYS 0x08u   /* create new, or truncate existing   */
#define GD_FREAD_CPU   0u
#define GD_FINFO_SHORT 0u
#endif

#define SAVE_NAME "TINYISLE.SAV"

/* header + blob live here, word-aligned for the GD BIOS. 4 magic + blob. */
static uint8_t save_io[64] __attribute__((aligned(4)));

int save_load(void *buf, int n)
{
#ifdef NO_GAMEDRIVE
    (void)buf; (void)n;
    return 0;
#else
    static uint8_t finfo[32] __attribute__((aligned(4)));
    uint16_t h;
    int i;
    if (!audio_gd_ok() || n <= 0 || n > (int)sizeof(save_io) - 4)
        return 0;
    if (GD_FInfo(SAVE_NAME, finfo, GD_FINFO_SHORT) == 0xFFFFu)
        return 0;                                    /* no save yet - benign */
    h = GD_FOpen(SAVE_NAME, GD_FOPEN_READ);
    if (h == 0xFFFFu)
        return 0;
    if (GD_FRead(h, save_io, (uint32_t)(n + 4), GD_FREAD_CPU) != 0) {
        GD_FClose(h);
        return 0;
    }
    GD_FClose(h);
    if (save_io[0] != 'T' || save_io[1] != 'I' ||
        save_io[2] != '0' || save_io[3] != '1')
        return 0;
    for (i = 0; i < n; i++)
        ((uint8_t *)buf)[i] = save_io[4 + i];
    return 1;
#endif
}

void save_store(const void *buf, int n)
{
#ifdef NO_GAMEDRIVE
    (void)buf; (void)n;
#else
    uint16_t h;
    int i;
    if (!audio_gd_ok() || n <= 0 || n > (int)sizeof(save_io) - 4)
        return;
    save_io[0] = 'T'; save_io[1] = 'I'; save_io[2] = '0'; save_io[3] = '1';
    for (i = 0; i < n; i++)
        save_io[4 + i] = ((const uint8_t *)buf)[i];
    /* WRITE|CREATE_ALWAYS = create-new-or-truncate (DOS "w"): opens even when
     * the file does not exist yet, avoiding the missing-file FOpen hang. The
     * shipped SD is also pre-seeded with an empty TINYISLE.SAV as a backstop. */
    h = GD_FOpen(SAVE_NAME, GD_FOPEN_WRITE | GD_FOPEN_CREATE_ALWAYS);
    if (h == 0xFFFFu)
        return;                                      /* unwritable -> RAM only */
    GD_FWrite(h, save_io, (uint32_t)(n + 4));
    GD_FClose(h);
#endif
}
