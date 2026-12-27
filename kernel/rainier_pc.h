/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __RAINIER_PC_H
#define __RAINIER_PC_H

/* Give TrustZone the warm-boot address of both cores. 0 = accepted. */
int rainier_pc_init(void);

/*
 * Switch this core off until an interrupt. Interrupts off, cpu_pm_enter()
 * done, the core's SAW2 set to a power-collapse sequence by the caller.
 * 0 = the core was off and came back, else TrustZone returned at once.
 */
int rainier_pc_collapse(void);

/* Test hook: replaces the collapse of a core during suspend, see rainier_pc.c */
extern int (*rainier_pc_suspend_hook)(unsigned int cpu);

#endif
