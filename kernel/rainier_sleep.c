// SPDX-License-Identifier: GPL-2.0-only
/*
 * BlackBerry Q5 (Rainier, MSM8960): the last step of suspend, beyond switching
 * off both cores (rainier_pc.c). VERIFIED 2026-12-27, see docs/SUSPEND.md.
 *
 *   /sys/module/rainier_sleep/parameters/level
 *	0  cores only
 *	1  and the L2's logic, contents kept (GDHS)
 *	2  and tell the RPM, which then applies the sleep set: fabrics and DDR
 *	   clock off while the display does not scan out, else at 133 MHz
 *	3  and both crystals off, only while the display does not scan out
 *	   (default)
 *   runs, told, dark   suspends that reached level 1, 2, 3
 *   busy         times a CPU clock still came from an HFPLL, or the display came
 *		  on after the sleep set was made without memory clock: L2 and
 *		  crystals stayed on
 *   bad          times a core did not take the sequence and slept on its own
 *
 * The SPM sequences are CAF msm-3.4's (board-8960.c, idle level "ON, GDHS, MAX,
 * ACTIVE"). The sleep set repeats every supply BB10 asked for, read back from
 * the RPM's request area.
 *
 * Without the crystals the GIC has no clock. The MPM then watches the PMIC's
 * interrupt (TLMM 104 = MPM pin 5, level low): RTC and power button. The HFPLLs
 * lose their lock (INFERRED: the phone hung when the CPUs went back to full
 * speed until they were restarted), so they are stopped before and started
 * again right after the wake. 28 of 28 suspends came back that way (VERIFIED
 * with tools/hardware-probe/deep-suspend).
 */
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/mfd/qcom_rpm.h>
#include <linux/moduleparam.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/sizes.h>
#include <linux/spinlock.h>
#include <linux/suspend.h>
#include <asm/krait-l2-accessors.h>
#include <dt-bindings/mfd/qcom-rpm.h>

#include "rainier_pc.h"

#define RPM_PHYS	0x00108000
#define RPM_REQ		0x600
#define L2_SAW_PHYS	0x02012000
#define SAW_PHYS(cpu)	(0x02089000 + (cpu) * 0x10000)
#define SAW_ID		0x04	/* [31:24] number of sequence words */
#define SAW_SPM_CTL	0x20
#define SAW_PMIC_DLY	0x24
#define SAW_PMIC_DATA_0	0x28
#define SAW_PMIC_DATA_1	0x2c
#define SAW_SEQ		0x80
#define CTL(idx)	((idx) << 4 | 1)
#define IDX_STBY	0
#define IDX_SPC		2	/* drivers/soc/qcom/spm.c */
#define IDX_RPM		24	/* free space behind that driver's sequences */
#define IDX_L2_GDHS	2	/* as BB10 left it */
#define L2_WORD1_RPM	0x07486434	/* 07: wait, with the RPM handshake */
#define L2_WORD1_LOCAL	0x03486434	/* 03: wait */
#define BUS_LIT_KHZ	133000

/* CAF devices-8960.c msm8960_mpm_dev_data; two registers of each kind */
#define MPM_REQ		0x9d8	/* enable, detect_ctl, polarity, clear */
#define MPM_PMIC	BIT(5)
#define APCS_IPC_PHYS	0x02011008
#define IPC_MPM		BIT(1)

#define HFPLL_PHYS	0x00903200	/* cores 0 and 1, L2; 0x100 apart */
#define HFPLL_ON	0x7

/* CAF board-8960.c spm_power_collapse_with_rpm */
static const u32 seq_rpm[] = { 0x10542400, 0x0b010709, 0x0c305410, 0x000f3024 };

static unsigned int level = 3;
module_param(level, uint, 0644);
static unsigned int runs, told, dark, bad, busy;
module_param(runs, uint, 0444);
module_param(told, uint, 0444);
module_param(dark, uint, 0444);
module_param(bad, uint, 0444);
module_param(busy, uint, 0444);

static void __iomem *l2saw, *saw[2], *rpm_ram, *hfpll, *ipc;
static DEFINE_RAW_SPINLOCK(lock);
static unsigned int now, asleep;
static u32 pll_mode[3];
static bool pll_off;
static bool bus_off;	/* the sleep set stops the memory clock */

/* rainier_fb.c */
bool rainier_fb_scanout_off(void);
bool __weak rainier_fb_scanout_off(void)
{
	return false;
}

static void mpm_set(u32 enable)
{
	/* detect_ctl and polarity as BB10 left them */
	static const u32 bb10[] = { 0xdfffffdf, 0x01ff9fef, 0xffffffdd, 0xfffebfed };
	int i;

	writel_relaxed(enable, rpm_ram + MPM_REQ);
	writel_relaxed(0, rpm_ram + MPM_REQ + 4);
	for (i = 0; i < 4; i++)
		writel_relaxed(bb10[i], rpm_ram + MPM_REQ + 8 + 4 * i);
	writel_relaxed(~0, rpm_ram + MPM_REQ + 24);
	writel_relaxed(~0, rpm_ram + MPM_REQ + 28);
	mb();
	writel_relaxed(IPC_MPM, ipc);
	mb();
}

/* Both cores and the L2 run from PLL8 (opp-suspend) */
static bool hfpll_idle(void)
{
	return !((krait_get_l2_indirect_reg(0x4501) |
		  krait_get_l2_indirect_reg(0x5501) |
		  krait_get_l2_indirect_reg(0x0500)) & 3);
}

static void hfpll_stop(void)
{
	int i;

	for (i = 0; i < 3; i++) {
		pll_mode[i] = readl_relaxed(hfpll + 0x100 * i) & HFPLL_ON;
		writel_relaxed(0, hfpll + 0x100 * i);
	}
	mb();
	pll_off = true;
}

/* CAF acpuclock-krait.c hfpll_enable(); only those that were on */
static void hfpll_start(void)
{
	static const struct { u32 mode, us; } step[] = { { 2, 10 }, { 6, 60 }, { 7, 0 } };
	int i, k;

	for (k = 0; k < ARRAY_SIZE(step); k++) {
		for (i = 0; i < 3; i++)
			if (pll_mode[i] == HFPLL_ON)
				writel_relaxed(step[k].mode, hfpll + 0x100 * i);
		mb();
		udelay(step[k].us);
	}
	pll_off = false;
}

/*
 * Only the core itself may touch its sequence table: while it idles, reads from
 * the other core return shifted words (VERIFIED: 400 of 400 good from the core
 * itself, garbage from the other one; that writes suffer too is INFERRED). The
 * first version wrote both tables at boot and hung in its first suspend.
 */
static bool write_sequence(unsigned int cpu)
{
	void __iomem *seq = saw[cpu] + SAW_SEQ + IDX_RPM;
	int i;

	for (i = 0; i < ARRAY_SIZE(seq_rpm); i++)
		writel_relaxed(seq_rpm[i], seq + 4 * i);
	mb();
	for (i = 0; i < ARRAY_SIZE(seq_rpm); i++)
		if (readl_relaxed(seq + 4 * i) != seq_rpm[i])
			return false;
	return true;
}

static int sleep_hook(unsigned int cpu)
{
	if (!now || cpu > 1)
		return -EINVAL;		/* the core on its own */
	if (now > 1 && !write_sequence(cpu)) {
		bad++;
		return -EINVAL;
	}
	raw_spin_lock(&lock);
	if (++asleep == 2 && (!hfpll_idle() ||
			      (bus_off && !rainier_fb_scanout_off()))) {
		busy++;		/* the L2 stays on, so the RPM keeps the active set */
	} else if (asleep == 2) {
		if (now > 2) {
			hfpll_stop();
			mpm_set(MPM_PMIC);
			dark++;
		}
		writel_relaxed(now > 1 ? L2_WORD1_RPM : L2_WORD1_LOCAL,
			       l2saw + SAW_SEQ + 4);
		mb();
		writel_relaxed(CTL(IDX_L2_GDHS), l2saw + SAW_SPM_CTL);
		runs++;
		told += now > 1;
	}
	raw_spin_unlock(&lock);
	/*
	 * The RPM applies the sleep set once both cores and the L2 have told it
	 * (VERIFIED from its log), so both cores use the sequence with 07.
	 */
	writel_relaxed(CTL(now > 1 ? IDX_RPM : IDX_SPC), saw[cpu] + SAW_SPM_CTL);
	mb();
	readl_relaxed(saw[cpu] + SAW_SPM_CTL);
	rainier_pc_collapse();	/* nonzero: an interrupt was pending */
	writel_relaxed(CTL(IDX_STBY), saw[cpu] + SAW_SPM_CTL);
	raw_spin_lock(&lock);
	if (pll_off)
		hfpll_start();
	if (asleep-- == 2) {
		writel_relaxed(0, l2saw + SAW_SPM_CTL);
		mb();
	}
	raw_spin_unlock(&lock);
	return 0;
}

static int sleep_set(u32 khz, u32 crystals)
{
	/* resource, first request register (msm8960_rpm_resource_table) */
	static const struct { u8 res, req; } vreg[] = {
		{ QCOM_RPM_PM8921_SMPS3, 121 }, { QCOM_RPM_PM8921_SMPS8, 131 },
		{ QCOM_RPM_PM8921_LDO2, 135 }, { QCOM_RPM_PM8921_LDO3, 137 },
		{ QCOM_RPM_PM8921_LDO4, 139 }, { QCOM_RPM_PM8921_LDO6, 143 },
		{ QCOM_RPM_PM8921_LDO7, 145 }, { QCOM_RPM_PM8921_LDO8, 147 },
		{ QCOM_RPM_PM8921_LDO9, 149 }, { QCOM_RPM_PM8921_LDO10, 151 },
		{ QCOM_RPM_PM8921_LDO11, 153 }, { QCOM_RPM_PM8921_LDO17, 165 },
		{ QCOM_RPM_PM8921_LDO23, 177 }, { QCOM_RPM_PM8921_LDO25, 181 },
	};
	static const u8 bus[] = {
		QCOM_RPM_APPS_FABRIC_CLK, QCOM_RPM_SYS_FABRIC_CLK,
		QCOM_RPM_MM_FABRIC_CLK, QCOM_RPM_DAYTONA_FABRIC_CLK,
		QCOM_RPM_SFPB_CLK, QCOM_RPM_CFPB_CLK, QCOM_RPM_EBI1_CLK,
	};
	static const u8 xo[] = { QCOM_RPM_CXO_CLK, QCOM_RPM_PXO_CLK };
	struct device *dev = bus_find_device_by_name(&platform_bus_type, NULL, "108000.rpm");
	struct qcom_rpm *rpm = dev ? dev_get_drvdata(dev) : NULL;
	int i, rc = rpm ? 0 : -ENODEV;
	u32 v[2];

	/* S3 is the digital core: without BB10's value for it, do nothing */
	if (!rc && !(readl_relaxed(rpm_ram + RPM_REQ + 121 * 4) & 0x7fffff))
		rc = -EINVAL;
	for (i = 0; !rc && i < ARRAY_SIZE(vreg); i++) {
		v[0] = readl_relaxed(rpm_ram + RPM_REQ + vreg[i].req * 4);
		v[1] = readl_relaxed(rpm_ram + RPM_REQ + vreg[i].req * 4 + 4);
		rc = qcom_rpm_write(rpm, QCOM_RPM_SLEEP_STATE, vreg[i].res, v, 2);
	}
	for (i = 0; !rc && i < ARRAY_SIZE(xo); i++)
		rc = qcom_rpm_write(rpm, QCOM_RPM_SLEEP_STATE, xo[i], &crystals, 1);
	for (i = 0; !rc && i < ARRAY_SIZE(bus); i++)
		rc = qcom_rpm_write(rpm, QCOM_RPM_SLEEP_STATE, bus[i], &khz, 1);
	put_device(dev);
	if (rc)
		pr_err("rainier-sleep: sleep set, buses %u kHz: %d\n", khz, rc);
	return rc;
}

static int sleep_pm(struct notifier_block *nb, unsigned long event, void *unused)
{
	unsigned int l = min(READ_ONCE(level), 3u);
	bool off = rainier_fb_scanout_off();

	switch (event) {
	case PM_SUSPEND_PREPARE:
		if (l > 2 && !off)
			l = 2;
		bus_off = l > 1 && off;
		if (l > 1 && sleep_set(off ? 0 : BUS_LIT_KHZ, l < 3))
			l = 1;
		if (l) {
			/* CAF board-8960.c msm_spm_l2_data; BB10 leaves zeros */
			writel_relaxed(0x02020204, l2saw + SAW_PMIC_DLY);
			writel_relaxed(0x00a000ae, l2saw + SAW_PMIC_DATA_0);
			writel_relaxed(0x00a00020, l2saw + SAW_PMIC_DATA_1);
			mb();
		}
		WRITE_ONCE(now, l);
		break;
	case PM_POST_SUSPEND:
		if (now > 2)
			mpm_set(0);
		WRITE_ONCE(now, 0);
		break;
	}
	return NOTIFY_DONE;
}

static struct notifier_block sleep_nb = { .notifier_call = sleep_pm };

static int __init sleep_init(void)
{
	u32 word;

	if (!of_machine_is_compatible("blackberry,rainier"))
		return 0;
	l2saw = ioremap(L2_SAW_PHYS, 0x100);
	saw[0] = ioremap(SAW_PHYS(0), 0x100);
	saw[1] = ioremap(SAW_PHYS(1), 0x100);
	rpm_ram = ioremap(RPM_PHYS, SZ_4K);
	hfpll = ioremap(HFPLL_PHYS, 0x300);
	ipc = ioremap(APCS_IPC_PHYS, 4);
	if (!hfpll || !ipc || !l2saw || !saw[0] || !saw[1] || !rpm_ram)
		return -ENOMEM;

	word = readl_relaxed(l2saw + SAW_SEQ + 4);
	if ((word != L2_WORD1_RPM && word != L2_WORD1_LOCAL) ||
	    readl_relaxed(saw[0] + SAW_ID) >> 24 < IDX_RPM / 4 + ARRAY_SIZE(seq_rpm)) {
		pr_warn("rainier-sleep: unexpected L2 sequence 0x%08x or core SAW id 0x%08x: off\n",
			word, readl_relaxed(saw[0] + SAW_ID));
		return -ENODEV;
	}
	WRITE_ONCE(rainier_pc_suspend_hook, sleep_hook);
	return register_pm_notifier(&sleep_nb);
}
late_initcall_sync(sleep_init);
