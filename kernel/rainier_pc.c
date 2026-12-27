// SPDX-License-Identifier: GPL-2.0-only
/*
 * BlackBerry Q5 (Rainier, MSM8960): power collapse of a Krait core through
 * BB10's TrustZone.
 *
 * TrustZone accepts the usual Qualcomm calls (VERIFIED 2026-12-27, see
 * docs/SUSPEND.md): SCM_BOOT_ADDR as a legacy buffer command, and the register
 * call BB10 itself uses to end a core's power (rainier_pc_smc.S). The steps
 * around it follow CAF msm-3.4 pm-8x60.c / idle-v7.S and BB10's own code.
 */
#include <linux/dma-mapping.h>
#include <linux/err.h>
#include <linux/export.h>
#include <linux/io.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/smp.h>

#include <asm/cputype.h>
#include <asm/suspend.h>

#include "rainier_pc.h"

#define SCM_SVC_BOOT		1
#define SCM_BOOT_ADDR		1
#define SCM_WARMBOOT_CPU1	0x02
#define SCM_WARMBOOT_CPU0	0x04

asmlinkage u32 rainier_tz_smc(u32 cmd_pa, u32 most, u32 *used);
int rainier_pc_smc(unsigned long l2_off);

/*
 * Left NULL in normal use. A test module may take over the last step of
 * suspend (deeper modes) without a new kernel. Called with interrupts off and
 * cpu_pm_enter() done; negative = use the normal collapse instead.
 */
int (*rainier_pc_suspend_hook)(unsigned int cpu);
EXPORT_SYMBOL_GPL(rainier_pc_suspend_hook);

static bool fix_c15_0_2 __ro_after_init;

struct pc_addr_call {
	u32 pa, r0, used;
};

static void pc_addr_smc(void *p)
{
	struct pc_addr_call *c = p;

	c->r0 = rainier_tz_smc(c->pa, 4096, &c->used);
}

int rainier_pc_init(void)
{
	struct platform_device *pdev;
	struct pc_addr_call c = {};
	dma_addr_t pa;
	int ret = -EIO;
	u32 *b;

	if (!of_machine_is_compatible("blackberry,rainier"))
		return -ENODEV;
	pdev = platform_device_register_simple("rainier-pc", -1, NULL, 0);
	if (IS_ERR(pdev))
		return PTR_ERR(pdev);
	ret = dma_coerce_mask_and_coherent(&pdev->dev, DMA_BIT_MASK(32));
	if (ret)
		return ret;
	b = dma_alloc_coherent(&pdev->dev, PAGE_SIZE, &pa, GFP_KERNEL);
	if (!b)
		return -ENOMEM;

	/* legacy SCM: header, {flags, address}, response header */
	b[0] = 0x24;
	b[1] = 0x10;
	b[2] = 0x18;
	b[3] = SCM_SVC_BOOT << 10 | SCM_BOOT_ADDR;
	b[4] = SCM_WARMBOOT_CPU0 | SCM_WARMBOOT_CPU1;
	b[5] = __pa_symbol(cpu_resume_arm);
	mb();
	c.pa = pa;
	smp_call_function_single(0, pc_addr_smc, &c, true);
	ret = !c.r0 && b[8] == 1 ? 0 : -EIO;
	pr_info("rainier-pc: warm-boot address 0x%08x: r0 %d, response %x/%x/%x, %s\n",
		b[5], (int)c.r0, b[6], b[7], b[8], ret ? "REFUSED" : "accepted");
	dma_free_coherent(&pdev->dev, PAGE_SIZE, b, pa);

	/* CAF idle-v7.S: bit 10 is cleared after a collapse on 0x51xx04xx */
	fix_c15_0_2 = (read_cpuid_id() & 0xff00fc00) == 0x51000400;
	return ret;
}

int rainier_pc_collapse(void)
{
	u32 avs, v;
	int ret;

	/* adaptive voltage off while the rail goes down, as CAF and BB10 do */
	asm volatile("mrc p15, 7, %0, c15, c1, 7" : "=r" (avs));
	asm volatile("mcr p15, 7, %0, c15, c1, 7\n\tisb" : : "r" (0));
	ret = cpu_suspend(0, rainier_pc_smc);
	if (!ret && fix_c15_0_2) {
		asm volatile("mrc p15, 7, %0, c15, c0, 2" : "=r" (v));
		asm volatile("mcr p15, 7, %0, c15, c0, 2\n\tisb" : : "r" (v & ~0x400));
	}
	asm volatile("mcr p15, 7, %0, c15, c1, 7\n\tisb" : : "r" (avs));
	return ret;
}
EXPORT_SYMBOL_GPL(rainier_pc_collapse);
