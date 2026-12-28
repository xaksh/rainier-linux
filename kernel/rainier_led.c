// SPDX-License-Identifier: GPL-2.0-only
/*
 * rainier_led - the notification LED of the BlackBerry Q5.
 *
 * Red, green and blue hang off the RGB outputs of the PM8922.  Each is fed by
 * one bank of the PMIC's light pulse generator (LPG) and has a gate bit.  They
 * appear as /sys/class/leds/{red,green,blue}:status, brightness 0-255.
 *
 * The register use follows bb2droid's driver for the Classic (board-q20-led.c,
 * GPL-2.0-only, The bb2droid Authors).  Two of its findings matter here:
 *
 *   - After the handoff a bank only makes light on the 32 kHz clock (0x140 =
 *     0x40).  BB10's own 19.2 MHz setting (0x6A) leaves the LED dark.
 *   - The PWM value (0x13F) counts only when written while the bank runs, so
 *     the bank is started first and the gate opened last.
 *
 * Seen on the Q5: red set up and lit, with green set up 0.16 ms later, stayed
 * dark although red had been set to full.  The LPG runs from a slow clock,
 * so it presumably had not taken the value yet when the next bank was
 * selected (INFERRED).  rled_settle() therefore waits after the start of a
 * bank and after its value, before anything else is selected.
 *
 * Nothing but the bits named below is written: no regulator, no charger, and
 * not the LPG banks 0-2 or the keyboard light (0x270-0x27F).
 */
#define pr_fmt(fmt) "rainier-led: " fmt

#include <linux/delay.h>
#include <linux/leds.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/ssbi.h>

#define PM_MODEL		0x0E8
#define PM_MODEL_PM8922		0x0A

#define RGB_CNTL1		0x12D	/* the gates: b2 red, b1 green, b0 blue */
#define RGB_CNTL2		0x12E	/* only read */
#define LPG_BANK_EN_LO		0x130	/* bit n: bank n */
#define LPG_CTL0		0x13C	/* b3 output, b2 PWM, b1:0 ramp */
#define LPG_CTL0_MASK		0x0F
#define LPG_CTL0_RUN		0x0C
#define LPG_CTL1		0x13D
#define LPG_CTL1_BYPASS_LUT	0x40	/* value from LPG_VALUE, not the table */
#define LPG_VALUE		0x13F
#define LPG_CLK			0x140
#define LPG_CLK_32K		0x40
#define LPG_BANK_SEL		0x143	/* bank that 0x13C-0x142, 0x14D show */
#define LPG_BANK_EN_HI		0x144	/* bit n: bank n */
#define LPG_MODE		0x14D	/* name unknown; BB10 sets b3:2 */
#define LPG_MODE_BITS		0x0C

struct rled {
	struct led_classdev cdev;
	u8 bank;
	u8 gate;
	u8 full;	/* PWM value at brightness 255; all three: white, judged by eye */
	bool ready;
};

static struct rled rleds[] = {
	{ .cdev.name = "red:status",   .bank = 5, .gate = BIT(2), .full = 0x36 },
	{ .cdev.name = "green:status", .bank = 4, .gate = BIT(1), .full = 0x20 },
	{ .cdev.name = "blue:status",  .bank = 3, .gate = BIT(0), .full = 0x19 },
};

static bool probe_only;
module_param(probe_only, bool, 0444);
MODULE_PARM_DESC(probe_only, "Log the LED registers, write nothing, register nothing");

static DEFINE_MUTEX(rled_lock);		/* the selected bank */
static struct device *rled_ssbi;

static int rled_rd(u16 reg, u8 *val)
{
	return ssbi_read(rled_ssbi, reg, val, 1);
}

static int rled_wr(u16 reg, u8 val)
{
	return ssbi_write(rled_ssbi, reg, &val, 1);
}

static int rled_rmw(u16 reg, u8 mask, u8 bits)
{
	u8 old, val;
	int rc = rled_rd(reg, &old);

	if (rc)
		return rc;
	val = (old & ~mask) | bits;
	return val == old ? 0 : rled_wr(reg, val);
}

/* Some PWM periods: 64 ticks of 32 kHz are 2 ms. */
static void rled_settle(void)
{
	usleep_range(5000, 6000);
}

/* Log the bank that is selected now. */
static void rled_log_bank(const char *what)
{
	u8 v[7] = {}, sel = 0, mode = 0;
	int i;

	rled_rd(LPG_BANK_SEL, &sel);
	for (i = 0; i < ARRAY_SIZE(v); i++)
		rled_rd(LPG_CTL0 + i, &v[i]);
	rled_rd(LPG_MODE, &mode);
	pr_info("%s: bank %u: 13c-142 %*ph, 14d %02x\n", what, sel, 7, v, mode);
}

/* Once per colour, before its first light; the bank is selected. */
static int rled_setup(struct rled *led)
{
	int rc;

	rled_log_bank(led->cdev.name);
	rc = rled_rmw(LPG_CTL0, LPG_CTL0_MASK, 0);
	if (!rc)
		rc = rled_rmw(LPG_MODE, LPG_MODE_BITS, LPG_MODE_BITS);
	if (!rc)
		rc = rled_rmw(LPG_CTL1, LPG_CTL1_BYPASS_LUT, LPG_CTL1_BYPASS_LUT);
	if (!rc)
		rc = rled_wr(LPG_CLK, LPG_CLK_32K);
	if (!rc)
		rc = rled_wr(LPG_VALUE, 0);
	if (!rc)
		rc = rled_rmw(LPG_BANK_EN_LO, BIT(led->bank), BIT(led->bank));
	if (!rc)
		rc = rled_rmw(LPG_BANK_EN_HI, BIT(led->bank), BIT(led->bank));
	led->ready = !rc;
	return rc;
}

static int rled_set(struct led_classdev *cdev, enum led_brightness brightness)
{
	struct rled *led = container_of(cdev, struct rled, cdev);
	u8 value = DIV_ROUND_UP(brightness * led->full, 255);
	int rc = 0;

	mutex_lock(&rled_lock);
	if (!value) {
		rc = rled_rmw(RGB_CNTL1, led->gate, 0);
		if (!led->ready)
			goto out;	/* never lit by us: leave its bank alone */
	}
	if (!rc)
		rc = rled_wr(LPG_BANK_SEL, led->bank);
	if (!rc && !led->ready) {
		rc = rled_rmw(RGB_CNTL1, led->gate, 0);
		if (!rc)
			rc = rled_setup(led);
	}
	if (!rc && value) {
		rc = rled_rmw(LPG_CTL0, LPG_CTL0_MASK, LPG_CTL0_RUN);
		rled_settle();
	}
	if (!rc)
		rc = rled_wr(LPG_VALUE, value);
	if (value)
		rled_settle();
	if (!rc)
		rc = value ? rled_rmw(RGB_CNTL1, led->gate, led->gate) :
			     rled_rmw(LPG_CTL0, LPG_CTL0_MASK, 0);
out:
	mutex_unlock(&rled_lock);
	return rc;
}

static int __init rled_init(void)
{
	struct device_node *np;
	struct platform_device *pdev;
	u8 model = 0, c1 = 0, c2 = 0, en_lo = 0, en_hi = 0;
	int i, rc;

	if (!of_machine_is_compatible("blackberry,rainier"))
		return -ENODEV;
	np = of_find_compatible_node(NULL, NULL, "qcom,ssbi");
	pdev = np ? of_find_device_by_node(np) : NULL;
	of_node_put(np);
	if (!pdev)
		return -ENODEV;
	rled_ssbi = &pdev->dev;
	rc = -EPROBE_DEFER;
	if (!dev_get_drvdata(rled_ssbi))
		goto put;

	rc = rled_rd(PM_MODEL, &model);
	if (!rc && model != PM_MODEL_PM8922)
		rc = -ENODEV;
	if (rc) {
		pr_err("no PM8922 (0x%02x): %d\n", model, rc);
		goto put;
	}
	rled_rd(RGB_CNTL1, &c1);
	rled_rd(RGB_CNTL2, &c2);
	rled_rd(LPG_BANK_EN_LO, &en_lo);
	rled_rd(LPG_BANK_EN_HI, &en_hi);
	pr_info("as found: 12d %02x, 12e %02x, 130 %02x, 144 %02x\n",
		c1, c2, en_lo, en_hi);
	if (probe_only) {
		rled_log_bank("as found");
		return 0;
	}

	for (i = 0; i < ARRAY_SIZE(rleds); i++) {
		rleds[i].cdev.max_brightness = 255;
		rleds[i].cdev.brightness_set_blocking = rled_set;
		rleds[i].cdev.flags = LED_CORE_SUSPENDRESUME;
		rc = led_classdev_register(rled_ssbi, &rleds[i].cdev);
		if (rc)
			goto unregister;
	}
	return 0;

unregister:
	while (--i >= 0)
		led_classdev_unregister(&rleds[i].cdev);
put:
	put_device(rled_ssbi);
	return rc;
}

static void __exit rled_exit(void)
{
	int i;

	/* Unregistering switches a light off. */
	for (i = 0; !probe_only && i < ARRAY_SIZE(rleds); i++)
		led_classdev_unregister(&rleds[i].cdev);
	put_device(rled_ssbi);
}

module_init(rled_init);
module_exit(rled_exit);
MODULE_DESCRIPTION("BlackBerry Q5 notification LED (PM8922 RGB outputs)");
MODULE_LICENSE("GPL");
