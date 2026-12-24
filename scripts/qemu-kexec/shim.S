/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Stands in for BB10's handoff-loader on QEMU's "virt" machine: put the park
 * stub into the park page, start CPU1 in it, then enter zImage on CPU0.
 */
	.syntax	unified
	.arch	armv7-a
	.arch_extension virt
	.arm
	.global	_start
_start:
	ldr	r4, =0xbff7b000
	adr	r5, stub
	mov	r6, #0
1:	ldr	r0, [r5, r6]
	str	r0, [r4, r6]
	add	r6, r6, #4
	cmp	r6, #0x200
	blo	1b
	mov	r0, #0
2:	str	r0, [r4, r6]
	add	r6, r6, #4
	cmp	r6, #0x1000
	blo	2b
	ldr	r0, =0x4b303251
	str	r0, [r4, #0x200]
	dsb
	ldr	r0, =0x84000003			@ PSCI CPU_ON
	mov	r1, #1
	adr	r2, cpu1
	mov	r3, #0
	hvc	#0
	ldr	r1, =0x4b500001
3:	ldr	r0, [r4, #0x20c]
	cmp	r0, r1
	bne	3b
	mov	r0, #0
	mvn	r1, #0
	ldr	r2, =0x91ff9000
	ldr	r3, =0x92000000
	bx	r3
cpu1:	ldr	r7, =0xbff7b000
	bx	r7
	.ltorg
	.balign	64
stub:	.incbin	"stub.bin"
	.balign	4
	.space	0x200
