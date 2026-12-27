/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * int rainier_pc_smc(unsigned long l2_off)
 * Asks TrustZone to end this core's power, as BB10 does. The core comes back
 * at the warm-boot address; a return from here means an interrupt was pending.
 */
#include <linux/linkage.h>

	.arch_extension sec
	.text
ENTRY(rainier_pc_smc)
	stmfd	sp!, {r4-r12, lr}
	mov	r2, r0
	movw	r0, #0x2000
	movt	r0, #0x0040
	mov	r1, sp
	dsb
	isb
	smc	#0
	mov	r0, #1
	ldmfd	sp!, {r4-r12, lr}
	bx	lr
ENDPROC(rainier_pc_smc)
