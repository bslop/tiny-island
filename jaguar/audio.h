/*
 * audio.h - Jaguar title-screen music (68000 side).
 *
 * The song is 8-bit signed mono PCM streamed from the GameDrive SD card
 * (MUSIC.RAW) into a low-DRAM ring; a tiny DSP kernel (dsp_audio.gas) feeds the
 * ring to the I2S DAC one sample per serial interrupt and loops the ring. The
 * 68000 tops the ring up each title frame (music_service) and never touches the
 * DAC. On BigPEmu (no GameDrive) GD_Install fails and every call no-ops, so the
 * game runs silently -- the boot gate is unaffected.
 */
#ifndef PLATFORM_JAG_AUDIO_H
#define PLATFORM_JAG_AUDIO_H

void audio_init(void);      /* upload the DSP kernel, program I2S, probe GameDrive (once, boot) */
void music_start(void);     /* open MUSIC.RAW, prime the ring, start the DSP (title enter) */
void music_service(void);   /* refill the ring from SD; loop the file at EOF (per title frame) */
void music_stop(void);      /* halt the DSP, silence the DAC, close the file (title exit) */
int  audio_gd_ok(void);     /* GameDrive present + BIOS installed (shared with orbit.c) */

#endif /* PLATFORM_JAG_AUDIO_H */
