#ifndef JAG_GPU_H
#define JAG_GPU_H

#include <stdint.h>

/* Load and self-test the GPU voxel span kernel. Returns 1 if the GPU is
 * up (an empty batch round-trips) and installs the world-poly / order /
 * band / rect hooks; 0 leaves the C span path in place. */
int gpu_init(void);

/* Per frame: begin collection (double-buffered), emit via the hooks
 * during game_render, then sync the PREVIOUS batch, flip, and kick this
 * one - the 68000 builds frame N while Tom draws N-1, never waiting. */
void gpu_frame_begin(void);
void gpu_sync(void);
void gpu_kick(uint16_t *fb);

/* status word for the $3F00 debug block:
 * high16 = frames timed out, low16 = spans drawn last frame */
uint32_t gpu_status(void);
uint32_t gpu_faces(void);

/* Halt Tom (before the GameDrive BIOS installs its GPU-read blob over
 * the kernel); re-run gpu_init() to restore the voxel kernel after. */
void gpu_halt(void);

/* GameDrive GPU-read environment: upload + run the idle interrupt host
 * (gpu_idle.gas) with Jerry's external interrupt gated through - call
 * AFTER GD_InitGPURead($F03080, FAST). stop() gates the interrupt off;
 * follow it with gpu_init() to restore the voxel kernel. */
void gpu_gdread_start(void);
void gpu_gdread_stop(void);

#endif
