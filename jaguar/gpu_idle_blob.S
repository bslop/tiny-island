/* Embed the assembled GPU idle "interrupt host" (raw blob, origin $F03180)
 * for the GameDrive GPU-read path. Built by rmac from gpu_idle.gas. */
	.section .rodata
	.balign	4
	.globl	gpu_idle_kernel
	.globl	gpu_idle_kernel_end
gpu_idle_kernel:
	.incbin	"../build/jaguar/gpu_idle.bin"
gpu_idle_kernel_end:

	.section .note.GNU-stack,"",%progbits
