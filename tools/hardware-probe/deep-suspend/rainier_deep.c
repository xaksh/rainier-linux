// SPDX-License-Identifier: GPL-2.0-only
/*
 * BlackBerry Q5 (Rainier, MSM8960): test module for deeper suspend. Each step
 * is a module parameter, off by default, used at the next suspend.
 *
 *   gpu=1        GPU power block off (nothing uses it; it stays off if it was)
 *   mmfab_khz=N  multimedia fabric at N kHz (needs panel_off, no scanout)
 *   l2=1         L2 logic off, contents kept (GDHS), without telling the RPM
 *   rpm=1        the same, and tell the RPM (07): it applies the sleep set
 *   sleep_bus=N  kHz for the fabrics and EBI1 in the sleep set (0: off, which
 *                stops the DDR clock; needs the panel off). Default 133000
 *
 *   mpm=1        with rpm=1: the MPM watches the PMIC interrupt (TLMM 104 = MPM
 *                pin 5, level low). Needed once the GIC has no clock
 *   xo=N         with sleep_bus=0, sets mpm: bit 0 PXO off, bit 1 CXO off in
 *                the sleep set. xo=3 works, now in kernel/rainier_sleep.c
 *   timed=N      the RPM leaves the sleep set by itself after N/32768 s
 *
 * The HFPLLs lose their lock without the crystals: the first xo=3 runs did wake
 * and hung when the CPUs went back to full speed (VERIFIED from the notes: stage
 * 0x200; the PLLs INFERRED). They are switched off before and started again right
 * after the wake, only if both cores and the L2 run from PLL8 at that time.
 *
 * Notes for a run that does not come back are left at NOTES (BB10 keeps that
 * RAM over a reset): magic, stage, MPM pending 0/1 and L2 status after the wake,
 * runs, settings.
 *
 * Sleep set: every supply BB10 asked for is repeated unchanged (read back from
 * the RPM's request area) and both crystals stay on (unless xo=1), so the GIC sees the wake
 * interrupt and no MPM setup is needed (CAF level "ON, GDHS, MAX, ACTIVE").
 *
 * L2: the SPM sequence is the one BB10 left (CAF board-8960.c
 * l2_spm_gdhs_cmd_sequence), with 03 (wait) in place of 07 (wait, with the RPM
 * handshake). Set the CPUs to 384 MHz first: CAF moves the L2 off its HFPLL too.
 */
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/io.h>
#include <linux/mfd/qcom_rpm.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/sizes.h>
#include <linux/spinlock.h>
#include <linux/suspend.h>
#include <dt-bindings/mfd/qcom-rpm.h>
#include <asm/krait-l2-accessors.h>

extern int (*rainier_pc_suspend_hook)(unsigned int cpu);
int rainier_pc_collapse(void);

#define L2_SAW		0x02012000
#define SAW0		0x02089000
#define SAW1		0x02099000
#define SPM_CTL		0x20
#define SPM_SEQ		0x80
#define L2_SEQ1_BB10	0x07486434
#define L2_SEQ1_LOCAL	0x03486434
#define CTL(idx)	((idx) << 4 | 1)
#define GFX3D_GFS	0x04000188

#define L2_SEQ1_RPM	L2_SEQ1_BB10
#define RPM_IDX		24	/* free space behind the kernel's sequences */

/* CAF board-8960.c spm_power_collapse_with_rpm */
static const u32 seq_rpm[] = { 0x10542400, 0x0b010709, 0x0c305410, 0x000f3024 };

/* CAF devices-8960.c msm8960_mpm_dev_data; two registers of each kind */
#define MPM_REQ		0x9d8	/* enable, detect_ctl, polarity, clear */
#define MPM_PENDING	0xdf8
#define MPM_PMIC	BIT(5)
#define APCS_IPC	0x02011008
#define IPC_MPM		BIT(1)

#define NOTES		0xbff3a000	/* below ramoops, bb2droid_trace */

static int gpu, l2, rpm, xo, mpm;
static unsigned int timed;
static unsigned int mmfab_khz, sleep_bus = 133000;
module_param(rpm, int, 0644);
module_param(xo, int, 0644);
module_param(mpm, int, 0644);
module_param(timed, uint, 0644);
module_param(sleep_bus, uint, 0644);
static unsigned int n_rpm;
module_param(n_rpm, uint, 0444);
module_param(gpu, int, 0644);
module_param(l2, int, 0644);
module_param(mmfab_khz, uint, 0644);
static unsigned int n_l2, n_done, n_abort, l2_sts;
module_param(n_l2, uint, 0444);
module_param(n_done, uint, 0444);
module_param(n_abort, uint, 0444);
module_param(l2_sts, uint, 0444);

static void __iomem *l2saw, *saw[2], *gfs, *rpm_status, *ipc, *notes, *hfpll;
static DEFINE_RAW_SPINLOCK(lock);
static int (*old_hook)(unsigned int cpu);
static int asleep;
static bool pll_off;
static unsigned int n_busy;
module_param(n_busy, uint, 0444);
static bool l2_now, rpm_now, mpm_now;
static u32 saved_mmfab, saved_gfs;

static void mpm_set(u32 enable)
{
	static const u32 bb10[] = { 0xdfffffdf, 0x01ff9fef, 0xffffffdd, 0xfffebfed };
	int i;

	writel_relaxed(enable, rpm_status + MPM_REQ);
	writel_relaxed(0, rpm_status + MPM_REQ + 4);
	for (i = 0; i < 4; i++)	/* detect_ctl, polarity as BB10 left them */
		writel_relaxed(bb10[i], rpm_status + MPM_REQ + 8 + 4 * i);
	writel_relaxed(~0, rpm_status + MPM_REQ + 24);
	writel_relaxed(~0, rpm_status + MPM_REQ + 28);
	mb();
	writel_relaxed(IPC_MPM, ipc);
	mb();
}

/* CAF acpuclock-8960.c, hfpll_enable() */
static bool hfpll_idle(void)
{
	return !((krait_get_l2_indirect_reg(0x4501) | krait_get_l2_indirect_reg(0x5501) |
		  krait_get_l2_indirect_reg(0x0500)) & 3);
}

static void hfpll_mode(u32 mode)
{
	int i;

	for (i = 0; i < 3; i++)
		writel_relaxed(mode, hfpll + 0x100 * i);
	mb();
}

static void note(int i, u32 v)
{
	writel_relaxed(v, notes + 4 * i);
	mb();
}

/* CAF msm_rpmrs_aggregate_sclk(); not in the kernel's resource table */
static void sleep_timer(u32 sclk)
{
	int i;

	writel_relaxed(0, rpm_status + 0x600 + 16 * 4);
	writel_relaxed(sclk, rpm_status + 0x600 + 17 * 4);
	for (i = 0; i < 4; i++)
		writel_relaxed(i ? 0 : BIT(2), rpm_status + 0x400 + (11 + i) * 4);
	writel_relaxed(BIT(QCOM_RPM_SLEEP_STATE), rpm_status + 0x400 + 3 * 4);
	mb();
	writel_relaxed(BIT(2), ipc);	/* the RPM driver's interrupt takes the ack */
	mb();
	msleep(20);
}

static int deep_hook(unsigned int cpu)
{
	int ret;

	if (!l2_now || cpu > 1)
		return -EINVAL;		/* the normal collapse */
	/* only the core itself may touch its table, see kernel/rainier_sleep.c */
	for (ret = 0; rpm_now && ret < ARRAY_SIZE(seq_rpm); ret++)
		writel_relaxed(seq_rpm[ret], saw[cpu] + SPM_SEQ + RPM_IDX + 4 * ret);
	raw_spin_lock(&lock);
	if (++asleep == 2 && !hfpll_idle()) {
		n_busy++;	/* L2 stays on, so the RPM does not switch over */
	} else if (asleep == 2) {
		hfpll_mode(0);
		pll_off = true;
		if (mpm_now)
			mpm_set(MPM_PMIC);
		writel_relaxed(rpm_now ? L2_SEQ1_RPM : L2_SEQ1_LOCAL, l2saw + SPM_SEQ + 4);
		mb();
		writel_relaxed(CTL(2), l2saw + SPM_CTL);
		n_l2++;
		n_rpm += rpm_now;
	}
	note(1, asleep);
	raw_spin_unlock(&lock);
	/*
	 * The RPM waits for all three (both cores and the L2) before it applies
	 * the sleep set (VERIFIED from its log), so both cores use 07.
	 */
	writel_relaxed(CTL(rpm_now ? RPM_IDX : 2), saw[cpu] + SPM_CTL);
	mb();
	readl_relaxed(saw[cpu] + SPM_CTL);
	ret = rainier_pc_collapse();
	writel_relaxed(CTL(0), saw[cpu] + SPM_CTL);
	raw_spin_lock(&lock);
	note(1, 0x10 + cpu);
	if (pll_off) {
		pll_off = false;
		hfpll_mode(2);
		udelay(10);
		hfpll_mode(6);
		udelay(60);
		hfpll_mode(7);
	}
	if (asleep-- == 2) {
		note(2, readl_relaxed(rpm_status + MPM_PENDING));
		note(3, readl_relaxed(rpm_status + MPM_PENDING + 4));
		note(4, readl_relaxed(l2saw + 0x0c));
		l2_sts = readl_relaxed(l2saw + 0x0c);
		writel_relaxed(0, l2saw + SPM_CTL);
		mb();
	}
	if (ret)
		n_abort++;
	else
		n_done++;
	raw_spin_unlock(&lock);
	return 0;
}

static int sleep_set(void)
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
	struct device *dev = bus_find_device_by_name(&platform_bus_type, NULL, "108000.rpm");
	struct qcom_rpm *r = dev ? dev_get_drvdata(dev) : NULL;
	u32 v[2], pxo = !(xo & 1), cxo = !(xo & 2);
	int i, rc = r ? 0 : -ENODEV;

	for (i = 0; !rc && i < ARRAY_SIZE(vreg); i++) {
		v[0] = readl_relaxed(rpm_status + 0x600 + vreg[i].req * 4);
		v[1] = readl_relaxed(rpm_status + 0x604 + vreg[i].req * 4);
		if (!(v[0] & 0x7fffff) && vreg[i].res == QCOM_RPM_PM8921_SMPS3)
			rc = -EINVAL;
		else
			rc = qcom_rpm_write(r, QCOM_RPM_SLEEP_STATE, vreg[i].res, v, 2);
	}
	if (!rc)
		rc = qcom_rpm_write(r, QCOM_RPM_SLEEP_STATE, QCOM_RPM_CXO_CLK, &cxo, 1);
	if (!rc)
		rc = qcom_rpm_write(r, QCOM_RPM_SLEEP_STATE, QCOM_RPM_PXO_CLK, &pxo, 1);
	for (i = 0; !rc && i < ARRAY_SIZE(bus); i++) {
		v[0] = sleep_bus;
		rc = qcom_rpm_write(r, QCOM_RPM_SLEEP_STATE, bus[i], v, 1);
	}
	if (!rc)
		sleep_timer(timed);
	put_device(dev);
	pr_info("rainier-deep: sleep set, buses %u kHz, PXO %u, CXO %u, timer %u: %d\n",
		sleep_bus, pxo, cxo, timed, rc);
	return rc;
}

static int mmfab_vote(u32 khz)
{
	struct device *dev = bus_find_device_by_name(&platform_bus_type, NULL, "108000.rpm");
	struct qcom_rpm *rpm = dev ? dev_get_drvdata(dev) : NULL;
	int rc = rpm ? qcom_rpm_write(rpm, QCOM_RPM_ACTIVE_STATE,
				      QCOM_RPM_MM_FABRIC_CLK, &khz, 1) : -ENODEV;

	put_device(dev);
	pr_info("rainier-deep: MM fabric %u kHz: %d, now %u\n", khz, rc,
		readl_relaxed(rpm_status + 13 * 4));
	return rc;
}

static int deep_pm(struct notifier_block *nb, unsigned long event, void *unused)
{
	switch (event) {
	case PM_SUSPEND_PREPARE:
		saved_gfs = saved_mmfab = 0;
		if (gpu && readl_relaxed(gfs) == 0x11f) {
			saved_gfs = 0x11f;
			writel_relaxed(0x13f, gfs);	/* clamp, then off */
			mb();
			udelay(5);
			writel_relaxed(0x03f, gfs);
		}
		if (mmfab_khz >= 64000) {
			saved_mmfab = readl_relaxed(rpm_status + 13 * 4);
			mmfab_vote(mmfab_khz);
		}
		rpm_now = rpm && !sleep_set();
		l2_now = l2 || rpm_now;
		mpm_now = rpm_now && (xo || mpm);
		note(0, 0x50454544);
		note(1, 0x100);
		note(5, n_l2);
		note(6, xo << 8 | mpm << 4 | rpm);
		break;
	case PM_POST_SUSPEND:
		note(1, 0x200);
		if (mpm_now) {
			pr_info("rainier-deep: MPM pending %x %x\n",
				readl_relaxed(rpm_status + MPM_PENDING),
				readl_relaxed(rpm_status + MPM_PENDING + 4));
			mpm_set(0);
		}
		l2_now = rpm_now = mpm_now = false;
		if (saved_mmfab)
			mmfab_vote(saved_mmfab);
		if (saved_gfs) {
			writel_relaxed(0x13f, gfs);
			mb();
			udelay(5);
			writel_relaxed(saved_gfs, gfs);
		}
		break;
	}
	return NOTIFY_DONE;
}

static struct notifier_block deep_nb = { .notifier_call = deep_pm };

static int __init deep_init(void)
{
	u32 s;
	int i;

	if (!of_machine_is_compatible("blackberry,rainier"))
		return -ENODEV;
	l2saw = ioremap(L2_SAW, 0x100);
	saw[0] = ioremap(SAW0, 0x100);
	saw[1] = ioremap(SAW1, 0x100);
	gfs = ioremap(GFX3D_GFS, 4);
	rpm_status = ioremap(0x00108000, SZ_4K);
	ipc = ioremap(APCS_IPC, 4);
	notes = ioremap(NOTES, 0x100);
	hfpll = ioremap(0x00903200, 0x300);
	if (!hfpll || !notes || !ipc || !l2saw || !saw[0] || !saw[1] || !gfs || !rpm_status)
		return -ENOMEM;
	s = readl_relaxed(l2saw + SPM_SEQ + 4);
	pr_info("rainier-deep: L2 SPM ctl %x sts %x seq %08x %08x %08x %08x, core ctl %x %x\n",
		readl_relaxed(l2saw + SPM_CTL), readl_relaxed(l2saw + 0x0c),
		readl_relaxed(l2saw + SPM_SEQ), s, readl_relaxed(l2saw + SPM_SEQ + 8),
		readl_relaxed(l2saw + SPM_SEQ + 12),
		readl_relaxed(saw[0] + SPM_CTL), readl_relaxed(saw[1] + SPM_CTL));
	if (s != L2_SEQ1_BB10 && s != L2_SEQ1_LOCAL)
		return -EINVAL;
	writel_relaxed(L2_SEQ1_LOCAL, l2saw + SPM_SEQ + 4);
	writel_relaxed(0x02020204, l2saw + 0x24);	/* CAF msm_spm_l2_data */
	writel_relaxed(0x00a000ae, l2saw + 0x28);
	writel_relaxed(0x00a00020, l2saw + 0x2c);
	/* id[31:24]: number of sequence words */
	if (readl_relaxed(saw[0] + 0x04) >> 24 < RPM_IDX / 4 + ARRAY_SIZE(seq_rpm))
		return -EINVAL;
	for (i = 0; i < ARRAY_SIZE(seq_rpm); i++) {
		writel_relaxed(seq_rpm[i], saw[0] + SPM_SEQ + RPM_IDX + 4 * i);
		writel_relaxed(seq_rpm[i], saw[1] + SPM_SEQ + RPM_IDX + 4 * i);
	}
	mb();
	for (i = 0; i < 10; i++)
		pr_info("rainier-deep: core 0 seq %d: %08x\n", i, readl_relaxed(saw[0] + SPM_SEQ + 4 * i));
	pr_info("rainier-deep: L2 seq word now %08x\n", readl_relaxed(l2saw + SPM_SEQ + 4));
	old_hook = rainier_pc_suspend_hook;
	WRITE_ONCE(rainier_pc_suspend_hook, deep_hook);
	return register_pm_notifier(&deep_nb);
}

static void __exit deep_exit(void)
{
	unregister_pm_notifier(&deep_nb);
	WRITE_ONCE(rainier_pc_suspend_hook, old_hook);
	synchronize_rcu();
	writel_relaxed(L2_SEQ1_BB10, l2saw + SPM_SEQ + 4);
	mb();
}

module_init(deep_init);
module_exit(deep_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("BlackBerry Q5 deeper suspend, test module");
