/* Embed the assembled DSP audio kernel (raw blob, origin $F1B000). The 68000
 * copies it into Jerry's local RAM at $F1B000 (audio.c copy32). Built by rmac
 * from dsp_audio.gas; see the Makefile rule, mirroring gpu_blob.S. */
	.section .rodata
	.balign	4
	.globl	dsp_audio_kernel
	.globl	dsp_audio_kernel_end
dsp_audio_kernel:
	.incbin	"../build/jaguar/dsp_audio.bin"
	.balign	4
dsp_audio_kernel_end:

	.section .note.GNU-stack,"",%progbits
