/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * BlackBerry Q5 (Rainier, MSM8960): CPU1 entry from handoff-loader's
 * park stub into mainline Linux 7.3.8 secondary_startup_arm.
 *
 * Entered in ARM state, MMU and D-cache off, A/I masked, r0 = entry PA,
 * r7 = park page PA. Adapted from bb2droid headsmp-q20.S.
 */
#include <linux/linkage.h>
#include <asm/assembler.h>
#include <asm/ptrace.h>

#include "rainier_smp.h"

	.text
	.arm
	.align	5
SYM_CODE_START(rainier_secondary_entry)
	mrs	r9, cpsr
	cpsid	aif, #SVC_MODE
	mov	r10, r0
	mov	r11, r7

	adr	r4, 3f
	ldmia	r4, {r5, r6}
	sub	r4, r4, r5			@ phys - virt
	add	r6, r6, r4			@ &rainier_smp_boot (PA)
	ldr	r8, [r6, #Q20B_TRACE_PA]	@ trace block (PA)

	mov	r1, #Q20S_ST_ENTERED
	str	r1, [r8, #Q20S_STAGE]
	str	r9, [r8, #Q20S_CPSR]
	mrc	p15, 0, r1, c1, c0, 0		@ SCTLR
	str	r1, [r8, #Q20S_SCTLR]
	mrc	p15, 0, r3, c0, c0, 5		@ MPIDR
	str	r3, [r8, #Q20S_MPIDR]
	str	r11, [r8, #Q20S_R7]
	str	r10, [r8, #Q20S_R0]
	mrc	p15, 0, r1, c1, c0, 1		@ ACTLR
	str	r1, [r8, #Q20S_ACTLR]
	mrc	p15, 0, r1, c2, c0, 2		@ TTBCR
	str	r1, [r8, #Q20S_TTBCR]
	ldr	r2, 4f				@ GICC PA
	ldr	r1, [r2, #0x00]			@ GICC_CTLR
	str	r1, [r8, #Q20S_GICC_CTLR]
	ldr	r1, [r2, #0x04]			@ GICC_PMR
	str	r1, [r8, #Q20S_GICC_PMR]

	and	r3, r3, #15
	cmp	r3, #1
	beq	1f
	mov	r1, #Q20S_ST_WRONG_CORE
	str	r1, [r8, #Q20S_STAGE]
	dsb
0:	wfe
	b	0b

1:	mov	r3, #0
	str	r3, [r8, #Q20S_PEN_LOOKS]
	mov	r1, #Q20S_ST_PEN
	str	r1, [r8, #Q20S_STAGE]
	dsb
	ldr	r2, 5f
2:	ldr	r1, [r6, #Q20B_GO]		@ D-cache off: read from RAM
	cmp	r1, r2
	beq	6f
	add	r3, r3, #1
	str	r3, [r8, #Q20S_PEN_LOOKS]
	wfe
	b	2b

6:	mov	r1, #Q20S_ST_GO
	str	r1, [r8, #Q20S_STAGE]
	dsb
	b	secondary_startup_arm
SYM_CODE_END(rainier_secondary_entry)

/*
 * The way back: CPU1 leaves Linux for the park stub, which handoff-loader left
 * in the park page and nothing overwrites (CPU hotplug, kexec). Entered from
 * _soft_restart() at its physical address, MMU and caches off, A/I/F masked.
 * The stub wants r7 = park page PA; its words were reset by cpu_die.
 */
	.align	5
SYM_CODE_START(rainier_secondary_repark)
	adr	r4, 3f
	ldmia	r4, {r5, r6}
	sub	r4, r4, r5			@ phys - virt
	add	r6, r6, r4			@ &rainier_smp_boot (PA)
	ldr	r7, [r6, #Q20B_TRACE_PA]
	sub	r7, r7, #Q20S_OFFSET		@ the park page
	mov	r0, #0
	mcr	p15, 0, r0, c8, c7, 0		@ TLBIALL
	mcr	p15, 0, r0, c7, c5, 0		@ ICIALLU
	mcr	p15, 0, r0, c7, c5, 6		@ BPIALL
	dsb
	isb
	bx	r7
SYM_CODE_END(rainier_secondary_repark)

	.align	2
3:	.long	.
	.long	rainier_smp_boot
4:	.long	Q20_GICC_PHYS
5:	.long	Q20B_GO_WORD
