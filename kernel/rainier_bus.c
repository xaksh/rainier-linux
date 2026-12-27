// SPDX-License-Identifier: GPL-2.0-only
/*
 * BlackBerry Q5 (Rainier, MSM8960): apps fabric and DDR clock in suspend.
 *
 * BB10 leaves both at 492 MHz and nothing in Linux votes for them, so they
 * stay there in suspend too.  Lower both votes (RPM active set) before a
 * suspend and put the old values back after it.
 *
 *   /sys/module/rainier_bus/parameters/suspend_khz  0 = leave them alone
 *   /sys/module/rainier_bus/parameters/khz          read: apps fabric, DDR as
 *                                    the RPM reports them; write: vote now
 */
#include <linux/init.h>
#include <linux/io.h>
#include <linux/mfd/qcom_rpm.h>
#include <linux/moduleparam.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/suspend.h>
#include <dt-bindings/mfd/qcom-rpm.h>

#define RPM_PHYS		0x00108000
#define STATUS_APPS_FABRIC	11	/* CAF rpm-8960.h */
#define STATUS_EBI1		18
#define BUS_MIN_KHZ		133000
#define BUS_MAX_KHZ		492000

static void __iomem *status;
static u32 saved_fabric, saved_ebi;

static unsigned int suspend_khz = BUS_MIN_KHZ;
module_param(suspend_khz, uint, 0644);

static int bus_vote(u32 fabric, u32 ebi)
{
	struct device *dev;
	struct qcom_rpm *rpm;
	int rc = -ENODEV;

	if (!status || fabric < BUS_MIN_KHZ || fabric > BUS_MAX_KHZ ||
	    ebi < BUS_MIN_KHZ || ebi > BUS_MAX_KHZ)
		return -EINVAL;
	dev = bus_find_device_by_name(&platform_bus_type, NULL, "108000.rpm");
	rpm = dev ? dev_get_drvdata(dev) : NULL;
	if (rpm) {
		rc = qcom_rpm_write(rpm, QCOM_RPM_ACTIVE_STATE,
				    QCOM_RPM_APPS_FABRIC_CLK, &fabric, 1);
		if (!rc)
			rc = qcom_rpm_write(rpm, QCOM_RPM_ACTIVE_STATE,
					    QCOM_RPM_EBI1_CLK, &ebi, 1);
	}
	put_device(dev);
	if (rc)
		pr_err("rainier-bus: vote %u/%u kHz: %d\n", fabric, ebi, rc);
	return rc;
}

static int khz_set(const char *val, const struct kernel_param *kp)
{
	u32 khz;
	int rc = kstrtou32(val, 0, &khz);

	return rc ?: bus_vote(khz, khz);
}

static int khz_get(char *buf, const struct kernel_param *kp)
{
	if (!status)
		return -ENODEV;
	return sysfs_emit(buf, "%u %u\n",
			  readl_relaxed(status + STATUS_APPS_FABRIC * 4),
			  readl_relaxed(status + STATUS_EBI1 * 4));
}

static const struct kernel_param_ops khz_ops = { .set = khz_set, .get = khz_get };
module_param_cb(khz, &khz_ops, NULL, 0600);

static int bus_pm(struct notifier_block *nb, unsigned long event, void *unused)
{
	u32 khz = READ_ONCE(suspend_khz);

	switch (event) {
	case PM_SUSPEND_PREPARE:
		saved_fabric = 0;
		if (!khz)
			break;
		saved_ebi = readl_relaxed(status + STATUS_EBI1 * 4);
		saved_fabric = readl_relaxed(status + STATUS_APPS_FABRIC * 4);
		bus_vote(khz, khz);
		break;
	case PM_POST_SUSPEND:
		if (saved_fabric)
			bus_vote(saved_fabric, saved_ebi);
		break;
	}
	return NOTIFY_DONE;
}

static struct notifier_block bus_pm_nb = { .notifier_call = bus_pm };

static int __init bus_init(void)
{
	if (!of_machine_is_compatible("blackberry,rainier"))
		return 0;
	status = ioremap(RPM_PHYS, 0x200);
	if (!status)
		return -ENOMEM;
	return register_pm_notifier(&bus_pm_nb);
}
late_initcall(bus_init);
