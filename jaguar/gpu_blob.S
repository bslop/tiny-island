/* Embed the assembled GPU span kernel (raw blob, origin $F03000).
 * Built by rmac from gpu_span.gas; see the Makefile rule. */
	.section .rodata
	.balign	4
	.globl	gpu_kernel
	.globl	gpu_kernel_end
gpu_kernel:
	.incbin	"../build/jaguar/gpu_span.bin"
gpu_kernel_end:

	.section .note.GNU-stack,"",%progbits
