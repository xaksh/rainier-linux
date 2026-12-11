// SPDX-License-Identifier: GPL-2.0-only
/*
 * Rainier (BlackBerry Q5 / R094) PM8922 TFT ("thermal") watchdog pet over SSBI.
 *
 * BB10 runs the PM8922 TFT watchdog at SSBI register 0x2B1 = 0xC6:
 *   bit 7     enable
 *   bit 6     mode (BB10: 1)
 *   bit 4     force (never written)
 *   bits 3:2  delay (BB10: 1)
 *   bits 1:0  pet (BB10: 2; writing bits 1:0 = 2 is the kick)
 *
 * Unkicked, the PM8922 resets the phone 53-54 s after hand-off (reason 0x565).
 * This driver binds to the mainline qcom,ssbi controller at 0x00500000, verifies
 * PMIC model 0x0E8 == 0x0A (PM8922), and pets 0x2B1 every 20 s pinned to CPU 0.
 *
 * Command-line options:
 *   rainier.tft=pet    (default) kick immediately and every 20 s
 *   rainier.tft=leave  read and log 0x002/0x0E8/0x2B1 only, write nothing
 *   rainier.tft=off    clear enable bit 7 on 0x2B1
 */
#include <linux/backlight.h>
#include <linux/delay.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/moduleparam.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/sched/debug.h>
#include <linux/ssbi.h>
#include <linux/string.h>
#include <linux/workqueue.h>

#define RAINIER_AP_WDT_BASE	0x0208a000
#define RAINIER_AP_WDT_RST	0x38
#define RAINIER_AP_WDT_EN	0x40
#define RAINIER_AP_WDT_BARK	0x4c
#define RAINIER_AP_WDT_BITE	0x5c

#define RAINIER_PM_REG_REV	0x002
#define RAINIER_PM_REG_MODEL	0x0E8
#define RAINIER_PM_MODEL_PM8922	0x0A
#define RAINIER_PM_REG_L6	0x0B8
#define RAINIER_PM_REG_L7	0x0BA
#define RAINIER_PM_REG_TFT	0x2B1

#define RAINIER_WLED_MOD_CTRL	0x25A
#define RAINIER_WLED_SYNC	0x25E
#define RAINIER_WLED_BRIGHT0_L	0x25F
#define RAINIER_WLED_BRIGHT0_H	0x260
#define RAINIER_WLED_BRIGHT1_L	0x261
#define RAINIER_WLED_BRIGHT1_H	0x262
#define RAINIER_WLED_BRIGHT2_L	0x263
#define RAINIER_WLED_BRIGHT2_H	0x264
#define RAINIER_WLED_CURR_SINK	0x269

#define RAINIER_TFT_ENABLE	0x80
#define RAINIER_TFT_PET_MASK	0x03
#define RAINIER_TFT_PET_VAL	0x02
#define RAINIER_TFT_PERIOD_S	20

enum { RTFT_PET, RTFT_LEAVE, RTFT_OFF };

static int rainier_tft_mode = RTFT_PET;
static struct device *rainier_ssbi_dev;
static struct delayed_work rainier_tft_work;
static unsigned int rainier_tft_kicks;
static unsigned int rainier_tft_errs;
static unsigned int max_s = 100;
module_param(max_s, uint, 0644);
MODULE_PARM_DESC(max_s, "Auto warm-reset via AP WDT after N seconds (0=disable; echo 0 > /sys/module/rainier_tft/parameters/max_s once SSH is up)");

static int __init rainier_tft_setup(char *s)
{
	if (!strcmp(s, "leave"))
		rainier_tft_mode = RTFT_LEAVE;
	else if (!strcmp(s, "off"))
		rainier_tft_mode = RTFT_OFF;
	else
		rainier_tft_mode = RTFT_PET;
	return 1;
}
__setup("rainier.tft=", rainier_tft_setup);

static int rainier_tft_kick_once(void)
{
	u8 val = 0;
	int ret;

	ret = ssbi_read(rainier_ssbi_dev, RAINIER_PM_REG_TFT, &val, 1);
	if (ret)
		return ret;

	val = (val & ~RAINIER_TFT_PET_MASK) | RAINIER_TFT_PET_VAL;
	return ssbi_write(rainier_ssbi_dev, RAINIER_PM_REG_TFT, &val, 1);
}

static void rainier_tft_work_fn(struct work_struct *work)
{
	int ret = rainier_tft_kick_once();

	if (ret) {
		rainier_tft_errs++;
		pr_warn_ratelimited("rainier-tft: 0x2B1 pet failed (%d, errs=%u)\n",
				    ret, rainier_tft_errs);
	} else {
		rainier_tft_kicks++;
	}

	if (max_s && rainier_tft_kicks * RAINIER_TFT_PERIOD_S >= max_s) {
		void __iomem *wdt = ioremap(RAINIER_AP_WDT_BASE, 0x1000);

		pr_warn("rainier-tft: boot timeout (%u s); dumping D-state tasks and resetting\n",
			max_s);
		show_state_filter(TASK_UNINTERRUPTIBLE);
		if (wdt) {
			writel(0, wdt + RAINIER_AP_WDT_EN);
			writel(1, wdt + RAINIER_AP_WDT_RST);
			writel(0x4000, wdt + RAINIER_AP_WDT_BARK);
			writel(0x2000, wdt + RAINIER_AP_WDT_BITE);
			writel(1, wdt + RAINIER_AP_WDT_EN);
			return;
		}
	}

	queue_delayed_work_on(0, system_percpu_wq, &rainier_tft_work,
			      RAINIER_TFT_PERIOD_S * HZ);
}

static int __init rainier_tft_init(void)
{
	struct device_node *np;
	struct platform_device *pdev;
	u8 rev = 0, model = 0, tft = 0, l6 = 0, l7 = 0;
	int ret;

	np = of_find_compatible_node(NULL, NULL, "qcom,ssbi");
	if (!np) {
		pr_info("rainier-tft: no qcom,ssbi node in DT; skipping\n");
		return 0;
	}

	pdev = of_find_device_by_node(np);
	of_node_put(np);
	if (!pdev || !dev_get_drvdata(&pdev->dev)) {
		pr_warn("rainier-tft: qcom,ssbi device not bound yet\n");
		return 0;
	}
	rainier_ssbi_dev = &pdev->dev;

	ret = ssbi_read(rainier_ssbi_dev, RAINIER_PM_REG_REV, &rev, 1);
	if (!ret)
		ret = ssbi_read(rainier_ssbi_dev, RAINIER_PM_REG_MODEL, &model, 1);
	if (!ret)
		ret = ssbi_read(rainier_ssbi_dev, RAINIER_PM_REG_TFT, &tft, 1);
	if (ret) {
		pr_err("rainier-tft: SSBI read failed (%d)\n", ret);
		return 0;
	}

	ssbi_read(rainier_ssbi_dev, RAINIER_PM_REG_L6, &l6, 1);
	ssbi_read(rainier_ssbi_dev, RAINIER_PM_REG_L7, &l7, 1);
	pr_info("rainier-tft: PMIC rev=0x%02x model=0x%02x 0x2B1=0x%02x (SD L6=0x%02x L7=0x%02x)\n",
		rev, model, tft, l6, l7);

	if (model != RAINIER_PM_MODEL_PM8922) {
		pr_err("rainier-tft: refusing writes (model 0x%02x != PM8922 0x0A)\n",
		       model);
		return 0;
	}

	if (rainier_tft_mode == RTFT_LEAVE) {
		pr_info("rainier-tft: mode=leave; no PMIC writes\n");
		return 0;
	}

	if (rainier_tft_mode == RTFT_OFF) {
		u8 off = tft & ~RAINIER_TFT_ENABLE;
		u8 rb = 0;

		ret = ssbi_write(rainier_ssbi_dev, RAINIER_PM_REG_TFT, &off, 1);
		ssbi_read(rainier_ssbi_dev, RAINIER_PM_REG_TFT, &rb, 1);
		pr_info("rainier-tft: mode=off wrote 0x%02x to 0x2B1 (ret=%d, readback=0x%02x)\n",
			off, ret, rb);
		return 0;
	}

	INIT_DELAYED_WORK(&rainier_tft_work, rainier_tft_work_fn);
	ret = rainier_tft_kick_once();
	if (ret) {
		rainier_tft_errs++;
		pr_err("rainier-tft: initial 0x2B1 pet failed (%d)\n", ret);
	} else {
		rainier_tft_kicks++;
		pr_info("rainier-tft: initial 0x2B1 pet OK; polling every %u s on CPU0\n",
			RAINIER_TFT_PERIOD_S);
	}
	queue_delayed_work_on(0, system_percpu_wq, &rainier_tft_work,
			      RAINIER_TFT_PERIOD_S * HZ);
	return 0;
}

static int rainier_wled_update_status(struct backlight_device *bd)
{
	int level = backlight_is_blank(bd) ? 0 : bd->props.brightness;
	u8 val, sync = 0, lsb, msb;
	u16 val12;
	int ret;

	if (!rainier_ssbi_dev)
		return -ENODEV;

	if (level <= 0) {
		ssbi_read(rainier_ssbi_dev, RAINIER_WLED_MOD_CTRL, &val, 1);
		val &= ~0x01;
		return ssbi_write(rainier_ssbi_dev, RAINIER_WLED_MOD_CTRL, &val, 1);
	}

	if (level > 255)
		level = 255;
	val12 = (level * 4095) / 255;
	lsb = val12 & 0xff;
	msb = (val12 >> 8) & 0x0f;

	ssbi_write(rainier_ssbi_dev, RAINIER_WLED_BRIGHT0_L, &lsb, 1);
	ssbi_write(rainier_ssbi_dev, RAINIER_WLED_BRIGHT0_H, &msb, 1);
	ssbi_write(rainier_ssbi_dev, RAINIER_WLED_BRIGHT1_L, &lsb, 1);
	ssbi_write(rainier_ssbi_dev, RAINIER_WLED_BRIGHT1_H, &msb, 1);
	ssbi_write(rainier_ssbi_dev, RAINIER_WLED_BRIGHT2_L, &lsb, 1);
	ssbi_write(rainier_ssbi_dev, RAINIER_WLED_BRIGHT2_H, &msb, 1);

	ssbi_read(rainier_ssbi_dev, RAINIER_WLED_SYNC, &sync, 1);
	val = sync | 0x07;
	ssbi_write(rainier_ssbi_dev, RAINIER_WLED_SYNC, &val, 1);
	udelay(20);
	val = sync & ~0x07;
	ssbi_write(rainier_ssbi_dev, RAINIER_WLED_SYNC, &val, 1);

	ssbi_read(rainier_ssbi_dev, RAINIER_WLED_MOD_CTRL, &val, 1);
	val |= 0x01;
	ret = ssbi_write(rainier_ssbi_dev, RAINIER_WLED_MOD_CTRL, &val, 1);
	return ret;
}

static const struct backlight_ops rainier_wled_ops = {
	.update_status = rainier_wled_update_status,
};

static int __init rainier_wled_register(void)
{
	struct backlight_properties props;
	struct backlight_device *bd;
	u8 r25a = 0, r25b = 0, r25e = 0, r25f = 0, r260 = 0, r269 = 0;

	if (!rainier_ssbi_dev)
		return 0;

	ssbi_read(rainier_ssbi_dev, RAINIER_WLED_MOD_CTRL, &r25a, 1);
	ssbi_read(rainier_ssbi_dev, 0x25B, &r25b, 1);
	ssbi_read(rainier_ssbi_dev, RAINIER_WLED_SYNC, &r25e, 1);
	ssbi_read(rainier_ssbi_dev, RAINIER_WLED_BRIGHT0_L, &r25f, 1);
	ssbi_read(rainier_ssbi_dev, RAINIER_WLED_BRIGHT0_H, &r260, 1);
	ssbi_read(rainier_ssbi_dev, RAINIER_WLED_CURR_SINK, &r269, 1);
	pr_info("rainier-wled: boot 25a=%02x 25b=%02x 25e=%02x 25f=%02x 260=%02x 269=%02x\n",
		r25a, r25b, r25e, r25f, r260, r269);

	memset(&props, 0, sizeof(props));
	props.type = BACKLIGHT_RAW;
	props.max_brightness = 255;
	props.brightness = 180;

	bd = backlight_device_register("rainier-wled", rainier_ssbi_dev, NULL,
				       &rainier_wled_ops, &props);
	if (IS_ERR(bd)) {
		pr_err("rainier-wled: register failed (%ld)\n", PTR_ERR(bd));
		return PTR_ERR(bd);
	}
	pr_info("rainier-wled: registered /sys/class/backlight/rainier-wled (inherited brightness, max=255)\n");
	return 0;
}
late_initcall(rainier_tft_init);
late_initcall_sync(rainier_wled_register);
