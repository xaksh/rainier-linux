// SPDX-License-Identifier: GPL-2.0-only
/*
 * Rainier (BlackBerry Q5, MSM8960): the MPM sleep-clock counter as a
 * clocksource that keeps running in SAW2 retention.
 *
 * The only clocksource, dg_timer (DGT), stops while a Krait core is in SAW2
 * retention (measured on Boot #34: the phone clock lost ~14 s in 20 s), which
 * is what makes cpuidle state1 unusable.  CAF msm-3.4 times low-power modes on
 * 8960 with the sleep clock counter of the RPM MPM block
 * (MSM8960_RPM_MPM_PHYS 0x00200000, MPM_SCLK_COUNT_VAL 0x24, 32765 Hz,
 * MSM_DIRECT_SCLK_ACCESS selected for ARCH_MSM8960), a free-running 32-bit
 * counter on the always-on sleep clock.
 *
 * Nothing is mapped or read at boot.  Writing 1 to
 * /sys/module/rainier_sclk/parameters/enable maps the counter, checks that it
 * counts and registers it as "mpm_sclk" at rating 100, below dg_timer (300),
 * so it is used only when selected:
 *
 *   echo mpm_sclk > /sys/devices/system/clocksource/clocksource0/current_clocksource
 *
 * and switched back the same way with dg_timer.
 */
#include <linux/clocksource.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/mutex.h>

#define MPM_PHYS		0x00200000
#define MPM_SCLK_COUNT_VAL	0x24
#define SCLK_HZ			32765	/* CAF timer.c sclk_hz for 8960 */

static void __iomem *mpm;
static DEFINE_MUTEX(sclk_lock);
static bool registered;

static u64 notrace sclk_read(struct clocksource *cs)
{
	u32 a, b;
	int i;

	/* CAF reads until two reads agree: the counter is not latched */
	a = readl_relaxed(mpm + MPM_SCLK_COUNT_VAL);
	for (i = 0; i < 8; i++) {
		b = readl_relaxed(mpm + MPM_SCLK_COUNT_VAL);
		if (a == b)
			break;
		a = b;
	}
	return a;
}

static struct clocksource sclk_cs = {
	.name	= "mpm_sclk",
	.rating	= 100,
	.read	= sclk_read,
	.mask	= CLOCKSOURCE_MASK(32),
	.flags	= CLOCK_SOURCE_IS_CONTINUOUS,
};

static int sclk_enable(void)
{
	u32 a, b;
	int rc;

	mutex_lock(&sclk_lock);
	if (registered) {
		mutex_unlock(&sclk_lock);
		return 0;
	}
	mpm = ioremap(MPM_PHYS, 0x1000);
	if (!mpm) {
		mutex_unlock(&sclk_lock);
		return -ENOMEM;
	}
	a = sclk_read(NULL);
	mdelay(3);
	b = sclk_read(NULL);
	pr_info("rainier-sclk: MPM sclk count 0x%08x -> 0x%08x in 3 ms\n", a, b);
	if (b - a < 50 || b - a > 200) {	/* ~98 ticks expected */
		pr_err("rainier-sclk: counter does not run at ~32 kHz, not registering\n");
		iounmap(mpm);
		mpm = NULL;
		mutex_unlock(&sclk_lock);
		return -ENODEV;
	}
	rc = clocksource_register_hz(&sclk_cs, SCLK_HZ);
	if (!rc)
		registered = true;
	mutex_unlock(&sclk_lock);
	pr_info("rainier-sclk: mpm_sclk registered (rc %d), rating %d\n", rc, sclk_cs.rating);
	return rc;
}

static int enable_set(const char *val, const struct kernel_param *kp)
{
	bool on;
	int rc = kstrtobool(val, &on);

	if (rc)
		return rc;
	if (!on)
		return registered ? -EBUSY : 0;	/* switch current_clocksource back instead */
	return sclk_enable();
}

static int enable_get(char *buf, const struct kernel_param *kp)
{
	return sysfs_emit(buf, "%d\n", registered);
}

static const struct kernel_param_ops enable_ops = {
	.set = enable_set,
	.get = enable_get,
};
module_param_cb(enable, &enable_ops, NULL, 0644);
MODULE_PARM_DESC(enable, "1: map the MPM sleep-clock counter and register the mpm_sclk clocksource");
