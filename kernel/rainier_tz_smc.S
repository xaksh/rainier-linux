/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * BlackBerry Q5 (Rainier): TrustZone watchdog pet SMC trampoline.
 * u32 rainier_tz_smc(u32 cmd_pa, u32 most, u32 *used)
 */
#include <linux/linkage.h>

	.arch_extension sec
	.text

SYM_FUNC_START(rainier_tz_smc)
	stmfd	sp!, {r4-r12, lr}
	mov	r4, r1
	mov	r5, r2
	mov	r6, #0
	mov	r2, r0
	mov	r0, #1
	mov	r1, sp
	mcr	p15, 0, r0, c7, c5, 6		@ BPIALL
	isb
1:	add	r6, r6, #1
	smc	#0
	teq	r0, #1
	bne	2f
	cmp	r6, r4
	blo	1b
2:	mcr	p15, 0, r0, c7, c5, 6		@ BPIALL
	str	r6, [r5]
	ldmfd	sp!, {r4-r12, lr}
	bx	lr
SYM_FUNC_END(rainier_tz_smc)
