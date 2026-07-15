//__BIGPEMU_SCRIPT_MODULE__
//__BIGPEMU_META_DESC__   "Tiny Island boot verifier: dumps live framebuffer via $3F00 debug block."
//__BIGPEMU_META_AUTHOR__ "bslop"

#include "bigpcrt.h"

/* video.c publishes {magic 'TINY', frame_count, front_fb} at $3F00,
 * refreshed every vblank, so this needs no hardcoded framebuffer layout.
 * The game boots straight into play (no title), so there is nothing to
 * poke - just wait a few seconds and capture. */
#define DBG_BLOCK  0x3F00u
#define DBG_MAGIC  0x54494E59u          /* 'TINY' */
#define FB_BYTES   (320u * 240u * 2u)
#define FIRE_FRAME 3600u                /* fallback ~60 s if no frame flips */
#define CHUNK      0x1000u

static int      sEmuFrameEh = -1;
static int      sDone = 0;
static int      sArmed = -1;
static uint32_t sLocalFrame = 0;
static uint8_t  sBuf[CHUNK];

static uint32_t rd32(uint32_t addr)
{
    uint8_t b[4];
    bigpemu_jag_sysmemread(b, addr, 4);
    return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) |
           ((uint32_t)b[2] << 8) | (uint32_t)b[3];
}

static void do_capture(void)
{
    uint32_t magic, ticks, fb, off, nonzero, n, pc, frames;
    uint64_t fh;
    char line[512];

    if (sDone)
        return;
    sDone = 1;

    magic  = rd32(DBG_BLOCK + 0);
    ticks  = rd32(DBG_BLOCK + 4);
    fb     = rd32(DBG_BLOCK + 8);
    frames = rd32(DBG_BLOCK + 12);      /* main-loop frames (DBG[3])   */
    pc     = bigpemu_jag_m68k_get_pc();

    nonzero = 0;
    if (magic == DBG_MAGIC && fb && fb < 0x200000u) {
        for (off = 0; off < FB_BYTES; off += CHUNK) {
            uint32_t i;
            n = FB_BYTES - off;
            if (n > CHUNK) n = CHUNK;
            bigpemu_jag_sysmemread(sBuf, fb + off, n);
            for (i = 0; i < n; i++)
                if (sBuf[i]) nonzero++;
        }
        fh = fs_open_user("ti_verify_fb.bin", 1);
        if (fh) {
            for (off = 0; off < FB_BYTES; off += CHUNK) {
                n = FB_BYTES - off;
                if (n > CHUNK) n = CHUNK;
                bigpemu_jag_sysmemread(sBuf, fb + off, n);
                fs_write(sBuf, n, fh);
            }
            fs_close(fh);
        }
    }

    /* crash scratch written by exc_catch in startup.S */
    bigpemu_jag_sysmemread(sBuf, 0x800u, 256u);
    fh = fs_open_user("ti_verify_scratch.bin", 1);
    if (fh) { fs_write(sBuf, 256u, fh); fs_close(fh); }

    fh = fs_open_user("ti_verify_result.txt", 1);
    if (fh) {
        sprintf(line,
                "local_frame=%u magic=0x%08x ticks=%u fb=0x%08x pc=0x%08x "
                "fb_nonzero=%u fb_total=%u frames=%u faces=%u crash=0x%08x\n",
                sLocalFrame, magic, ticks, fb, pc,
                nonzero, (uint32_t)FB_BYTES, frames,
                rd32(DBG_BLOCK + 32), rd32(0x820u));
        fs_write(line, strlen(line), fh);
        {
            uint32_t gs = rd32(DBG_BLOCK + 36);   /* DBG[9] gpu_status */
            sprintf(line, "gpu_timeouts=%u gpu_spans=%u geom_vbl=%u sync_vbl=%u\n",
                    gs >> 16, gs & 0xFFFFu,
                    rd32(DBG_BLOCK + 52), rd32(DBG_BLOCK + 56));
            fs_write(line, strlen(line), fh);
        }

        if (magic != DBG_MAGIC)
            fs_write("FAIL: debug block magic missing (vblank ISR never ran)\n", 55, fh);
        else if (rd32(0x820u) == 0xEEEE0000u)
            fs_write("FAIL: 68k exception caught (see scratch dump)\n", 45, fh);
        else if (nonzero > FB_BYTES / 64u)
            fs_write("PASS\n", 5, fh);
        else
            fs_write("FAIL: framebuffer mostly black\n", 31, fh);
        fs_close(fh);
    }
}

static uint32_t on_emu_frame(const int eventHandle, void *pEventData)
{
    (void)eventHandle; (void)pEventData;
    if (sDone)
        return 0;
    if (sArmed < 0) {
        uint64_t fh = fs_open_user("ti_verify_armed.txt", 0);
        sArmed = fh ? 1 : 0;
        if (fh)
            fs_close(fh);
    }
    if (!sArmed)
        return 0;
    sLocalFrame++;
    /* the 68000 software voxel render is slow - wait for the main loop
     * to publish at least one COMPLETED frame (DBG[3], still 0xFFFFFFFF
     * before the first flip), or give up after a long fallback. */
    {
        uint32_t frames = rd32(DBG_BLOCK + 12);
        /* >=3: the triple-buffered flip lags a frame, so wait until the
         * OP has certainly latched a game-rendered buffer for display */
        if ((frames >= 3u && frames < 0x0FFFFFFFu) || sLocalFrame >= FIRE_FRAME)
            do_capture();
    }
    return 0;
}

void bigp_init(void)
{
    void *pMod = bigpemu_get_module_handle();
    sDone = 0;
    sLocalFrame = 0;
    sArmed = -1;
    sEmuFrameEh = bigpemu_register_event_emu_thread_frame(pMod, on_emu_frame);
}

void bigp_shutdown(void)
{
    void *pMod = bigpemu_get_module_handle();
    if (sEmuFrameEh >= 0) {
        bigpemu_unregister_event(pMod, sEmuFrameEh);
        sEmuFrameEh = -1;
    }
}
