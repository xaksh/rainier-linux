// SPDX-License-Identifier: GPL-2.0-only
/*
 * rainier_cam - BlackBerry Q5 (SQR100-3, R094) cameras: power, sensor ID and
 * single raw frames.
 *
 * A bring-up tool, not a V4L2 driver: a module that does nothing until it is
 * told to through debugfs, powers a camera only for the length of one command
 * and puts every pin, clock and supply back as it was found.
 *
 *   /sys/kernel/debug/rainier_cam/ctl     "state"
 *                                         "probe front|rear"
 *                                         "grab front|rear|rear-half [bars]"
 *                                         "grab CAMERA LINES GAIN [FOCUS]"
 *   /sys/kernel/debug/rainier_cam/live    a running camera: open it, write
 *                                         "start CAMERA LINES GAIN [FOCUS]",
 *                                         read whole frames, write "set LINES
 *                                         GAIN [FOCUS]" or another "start";
 *                                         closing it switches the camera off
 *     LINES: exposure in sensor lines (front 24.8 us, rear 16.9 us), up to
 *     20000; GAIN in 1/256; FOCUS: rear lens position, 0 (far) to 1023
 *   /sys/kernel/debug/rainier_cam/report  what the last command did
 *   /sys/kernel/debug/rainier_cam/frame   the last frame (QCOM-packed RAW10,
 *                                         6 pixels in 64 bits)
 *
 * The receiver set-up (clocks, VFE power domain, CSID, CSIPHY, ISPIF, VFE
 * CAMIF raw output to write master 0), its stop order and the A2030 tables
 * come from the bb2droid port to the BlackBerry Classic, same SoC and same
 * front sensor (kernel/msm8960 patches 0100, 0111, 0112, 0122), which in turn
 * follow msm_vfe32.c, msm_ispif.c, clock-8960.c and footswitch-8x60.c of the
 * CodeAurora msm tree.
 *
 * The rear sensor's register values are what BB10's own driver on the phone
 * (libOsprey_VB6955_5M_Bayer.so) writes.  The sensor also takes a firmware
 * patch from that file; it is ST's, so it is not in here but loaded from
 * /lib/firmware/rainier-vb6955.bin (scripts/extract-vb6955-patch.py).
 *
 * What differs on the Q5 comes from BB10's own files on the phone
 * (libcamera_config-r092, npa r094):
 *   TLMM 2, 3   power switches, high while a camera is on (Classic: TLMM 22)
 *   TLMM 54/76  front/rear reset, active low
 *   TLMM 5      CAMCLK0, 16 MHz, for both cameras
 *   TLMM 20/21  sensor I2C (GSBI4 in BB10; bit-banged here)
 *   L16 2.80 V, L29 1.80 V  supplies of both cameras (Classic: L16 2.825 V, no L29)
 * VERIFIED by reading pins, clocks, PMIC and RPM request words on the phone
 * while BB10's Camera app ran each camera (2026-12-26).
 *
 * Register access to a camera block whose clocks are off stalls the bus and
 * resets the phone.  cam_ready() checks clocks, power and resets in the clock
 * controller, which always answers, before a block is touched.
 */

#define pr_fmt(fmt) "rainier-cam: " fmt

#include <linux/debugfs.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/firmware.h>
#include <linux/io.h>
#include <linux/ktime.h>
#include <linux/mfd/qcom_rpm.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/sizes.h>
#include <linux/uaccess.h>
#include <linux/unaligned.h>
#include <linux/vmalloc.h>
#include <dt-bindings/mfd/qcom-rpm.h>

/* ---- report ---------------------------------------------------------------- */

static DEFINE_MUTEX(cam_lock);
static char cam_report[SZ_16K];
static size_t cam_report_len;

/* To the report and to the kernel log, which survives a reset in ramoops. */
static __printf(1, 2) void note(const char *fmt, ...)
{
	char line[256];
	va_list ap;

	va_start(ap, fmt);
	vscnprintf(line, sizeof(line), fmt, ap);
	va_end(ap);
	pr_info("%s\n", line);
	cam_report_len += scnprintf(cam_report + cam_report_len,
				    sizeof(cam_report) - cam_report_len, "%s\n", line);
}

/* ---- blocks ---------------------------------------------------------------- */

static struct regmap *mmcc, *pmic;	/* the clock and PMIC drivers' own, with their locks */
static struct qcom_rpm *rpm;
static struct platform_device *cam_pdev;
static void __iomem *tlmm, *pll8_status, *rpm_ram;
static void __iomem *vfe, *ispif, *smmu, *csid[2], *phy[2];

/* ---- pins ------------------------------------------------------------------ */

#define PIN_PWR_A	2
#define PIN_PWR_B	3
#define PIN_MCLK	5
#define PIN_SDA		20
#define PIN_SCL		21
#define PIN_RST_FRONT	54
#define PIN_RST_REAR	76

#define PIN_CFG(n)	(tlmm + 0x1000 + 0x10 * (n))
#define PIN_IO(n)	(tlmm + 0x1004 + 0x10 * (n))
#define CFG_OE		BIT(9)
#define CFG_MCLK	0x284	/* function 1 (CAMCLK0), BB10's drive strength, no pull */
#define IO_OUT		BIT(1)

static const struct {
	u8 pin;
	u16 closed;		/* GPIO_CFG with the cameras closed in BB10 (VERIFIED on the phone) */
	const char *name;
} cam_pins[] = {
	{ PIN_PWR_A,	 0x200, "power A" },
	{ PIN_PWR_B,	 0x200, "power B" },
	{ PIN_MCLK,	 0x001, "CAMCLK0" },
	{ PIN_SDA,	 0x204, "SDA" },
	{ PIN_SCL,	 0x204, "SCL" },
	{ PIN_RST_FRONT, 0x001, "front reset" },
	{ PIN_RST_REAR,	 0x001, "rear reset" },
};
static u32 pin_cfg_found[ARRAY_SIZE(cam_pins)], pin_io_found[ARRAY_SIZE(cam_pins)];

static void pin_set(int pin, bool high)
{
	writel(high ? IO_OUT : 0, PIN_IO(pin));
	readl(PIN_IO(pin));
}

static void pin_cfg(int pin, u32 cfg)
{
	writel(cfg, PIN_CFG(pin));
	readl(PIN_CFG(pin));
}

/* ---- I2C on two pins, open drain: low is driven, high is let go ------------- */

static void bus_let(int pin)
{
	pin_cfg(pin, 0);
}

static void bus_low(int pin)
{
	pin_cfg(pin, CFG_OE);
}

static bool bus_get(int pin)
{
	return readl(PIN_IO(pin)) & BIT(0);
}

#define I2C_T()		udelay(4)

static int scl_high(void)
{
	int i;

	bus_let(PIN_SCL);
	for (i = 0; i < 1000; i++) {
		if (bus_get(PIN_SCL))
			return 0;
		udelay(1);
	}
	return -ETIMEDOUT;
}

static int i2c_begin(void)
{
	int rc;

	bus_let(PIN_SDA);
	I2C_T();
	rc = scl_high();
	if (rc)
		return rc;
	I2C_T();
	if (!bus_get(PIN_SDA))
		return -EBUSY;
	bus_low(PIN_SDA);
	I2C_T();
	bus_low(PIN_SCL);
	return 0;
}

static void i2c_end(void)
{
	bus_low(PIN_SDA);
	I2C_T();
	scl_high();
	I2C_T();
	bus_let(PIN_SDA);
	I2C_T();
}

static int i2c_put(u8 v)
{
	int i, rc;
	bool nak;

	for (i = 7; i >= 0; i--) {
		if (v & BIT(i))
			bus_let(PIN_SDA);
		else
			bus_low(PIN_SDA);
		I2C_T();
		rc = scl_high();
		if (rc)
			return rc;
		I2C_T();
		bus_low(PIN_SCL);
	}
	bus_let(PIN_SDA);
	I2C_T();
	rc = scl_high();
	if (rc)
		return rc;
	nak = bus_get(PIN_SDA);
	I2C_T();
	bus_low(PIN_SCL);
	return nak ? -ENXIO : 0;
}

static int i2c_get(u8 *v, bool ack)
{
	int i, rc;

	bus_let(PIN_SDA);
	for (i = 7, *v = 0; i >= 0; i--) {
		I2C_T();
		rc = scl_high();
		if (rc)
			return rc;
		if (bus_get(PIN_SDA))
			*v |= BIT(i);
		I2C_T();
		bus_low(PIN_SCL);
	}
	if (ack)
		bus_low(PIN_SDA);
	I2C_T();
	rc = scl_high();
	if (rc)
		return rc;
	I2C_T();
	bus_low(PIN_SCL);
	return 0;
}

static void i2c_open(void)
{
	pin_set(PIN_SDA, 0);
	pin_set(PIN_SCL, 0);
	bus_let(PIN_SDA);
	bus_let(PIN_SCL);
	udelay(20);
}

/* @reg8: the register address is one byte (the rear lens driver) */
static int bus_write(u8 addr, bool reg8, u16 reg, u16 val, int bytes)
{
	int rc = i2c_begin();

	rc = rc ?: i2c_put(addr << 1);
	if (!reg8)
		rc = rc ?: i2c_put(reg >> 8);
	rc = rc ?: i2c_put(reg);
	if (bytes == 2)
		rc = rc ?: i2c_put(val >> 8);
	rc = rc ?: i2c_put(val);
	i2c_end();
	return rc;
}

static int bus_write_block(u8 addr, u16 reg, const u8 *data, int len)
{
	int rc = i2c_begin(), i;

	rc = rc ?: i2c_put(addr << 1);
	rc = rc ?: i2c_put(reg >> 8);
	rc = rc ?: i2c_put(reg);
	for (i = 0; i < len; i++)
		rc = rc ?: i2c_put(data[i]);
	i2c_end();
	return rc;
}

static int sensor_read16(u8 addr, u16 reg, u16 *val)
{
	u8 hi = 0, lo = 0;
	int rc = i2c_begin();

	rc = rc ?: i2c_put(addr << 1);
	rc = rc ?: i2c_put(reg >> 8);
	rc = rc ?: i2c_put(reg);
	rc = rc ?: i2c_begin();		/* repeated start */
	rc = rc ?: i2c_put(addr << 1 | 1);
	rc = rc ?: i2c_get(&hi, true);
	rc = rc ?: i2c_get(&lo, false);
	i2c_end();
	*val = hi << 8 | lo;
	return rc;
}

/* ---- sensor tables ----------------------------------- */

struct cam_reg {
	u16 reg, val;
	u8 op;			/* 1, 2: bytes to write; 0: wait val us; OP_LENS: lens driver */
};
#define W8(r, v)	{ (r), (v), 1 }
#define W16(r, v)	{ (r), (v), 2 }
#define WAIT(us)	{ 0, (us), 0 }
#define OP_LENS		0x11
#define LENS(r, v)	{ (r), (v), OP_LENS }
#define LENS_ADDR	0x0E		/* DRV201 class voice coil driver */

/* A2030: BB10's, from bb2droid */
static const struct cam_reg a2030_init[] = {
	W16(0x3064, 0x0805),
	W16(0x31be, 0xc007),
	W16(0x31b4, 0x0d66),
	W16(0x31b6, 0x0918),
	W16(0x31b8, 0x010c),
	W16(0x31ba, 0x050a),
	W16(0x31bc, 0x0a08),
	W16(0x3e00, 0x0430),
	W16(0x3e02, 0x3fff),
	W16(0x3e1e, 0x67ca),
	W16(0x3e2a, 0xca67),
	W16(0x3e2e, 0x8054),
	W16(0x3e30, 0x8255),
	W16(0x3e32, 0x8410),
	W16(0x3e36, 0x5fb0),
	W16(0x3e38, 0x4c82),
	W16(0x3e3a, 0x4db0),
	W16(0x3e3c, 0x5f82),
	W16(0x3e3e, 0x1170),
	W16(0x3e40, 0x8055),
	W16(0x3e42, 0x8061),
	W16(0x3e44, 0x68d8),
	W16(0x3e46, 0x6882),
	W16(0x3e48, 0x6182),
	W16(0x3e4a, 0x4d82),
	W16(0x3e4c, 0x4c82),
	W16(0x3e4e, 0x6368),
	W16(0x3e50, 0xd868),
	W16(0x3e52, 0x8263),
	W16(0x3e54, 0x824d),
	W16(0x3e56, 0x8203),
	W16(0x3e58, 0x9d66),
	W16(0x3e5a, 0x8045),
	W16(0x3e5c, 0x4e7c),
	W16(0x3e5e, 0x0970),
	W16(0x3e60, 0x8072),
	W16(0x3e62, 0x5484),
	W16(0x3e64, 0x2037),
	W16(0x3e66, 0x8216),
	W16(0x3e68, 0x0486),
	W16(0x3e6a, 0x1070),
	W16(0x3e6c, 0x825e),
	W16(0x3e6e, 0xee54),
	W16(0x3e70, 0x825e),
	W16(0x3e72, 0x8212),
	W16(0x3e74, 0x7086),
	W16(0x3e76, 0x1404),
	W16(0x3e78, 0x8220),
	W16(0x3e7a, 0x377c),
	W16(0x3e7c, 0x6170),
	W16(0x3e7e, 0x8082),
	W16(0x3e80, 0x4f82),
	W16(0x3e82, 0x4e82),
	W16(0x3e84, 0x5fca),
	W16(0x3e86, 0x5f82),
	W16(0x3e88, 0x4e82),
	W16(0x3e8a, 0x4f81),
	W16(0x3e8c, 0x7c7f),
	W16(0x3e8e, 0x7000),
	W16(0x30d4, 0xe200),
	W16(0x3174, 0x8000),
	W16(0x3eda, 0xd7f0),
	W16(0x3ee0, 0x0020),
	W16(0x3ee2, 0x0016),
	W16(0x3ee6, 0xa55d),
	W16(0x3f00, 0x0002),
	W16(0x3f02, 0x0028),
	W16(0x3f0a, 0x0300),
	W16(0x3f0c, 0x1008),
	W16(0x3f10, 0x0405),
	W16(0x3f12, 0x0101),
	W16(0x3f14, 0x0000),
	W16(0x1140, 0x0093),
	W16(0x114a, 0x0093),
};

/* 1612x1208, 29.76 frames/s, one lane RAW10 */
static const struct cam_reg a2030_mode0[] = {
	W8(0x0100, 0x00),
	W16(0x31ae, 0x0201),
	W16(0x0112, 0x0a0a),
	W16(0x0300, 0x0008),
	W16(0x0302, 0x0001),
	W16(0x0304, 0x0002),
	W16(0x0306, 0x005f),
	W16(0x0308, 0x000a),
	W16(0x030a, 0x0001),
	W16(0x301a, 0x0318),
	WAIT(1000),
	W16(0x0344, 0x0000),
	W16(0x0346, 0x0000),
	W16(0x0348, 0x064b),
	W16(0x034a, 0x04b7),
	W16(0x034c, 0x064c),
	W16(0x034e, 0x04b8),
	W16(0x3040, 0x0041),
	W16(0x3010, 0x0094),
	W16(0x0200, 0x05f0),
	W16(0x0202, 0x0532),
	W16(0x0340, 0x054b),
	W16(0x0342, 0x0934),
	W16(0x0400, 0x0000),
	W16(0x0404, 0x0010),
	W16(0x305e, 0x102e),
};

static const struct cam_reg a2030_bars[] = {
	W8(0x0104, 0x01),
	W16(0x3040, 0x0041),
	W16(0x3070, 0x0002),
	W8(0x0104, 0x00),
};

static const struct cam_reg stream_on[] = { W8(0x0100, 0x01), WAIT(1000) };
static const struct cam_reg stream_off[] = { W8(0x0100, 0x00) };

/* VB6955: what BB10's library writes, in its order; the patch goes in between */
static const struct cam_reg vb6955_init1[] = {
	W8(0x0100, 0x00), WAIT(100),
	W8(0x3002, 0x32), W8(0x3016, 0x46), W8(0x3017, 0x29), W8(0x3003, 0x03), W8(0x3045, 0x03),
};

static const struct cam_reg vb6955_init2[] = {
	W8(0x35ef, 0x22), W8(0x35f1, 0x23), W8(0x35f3, 0x22),
};

static const struct cam_reg vb6955_init3[] = {
	W8(0x35d2, 0x7f), W8(0x35d3, 0xff), W8(0x35d4, 0x70), W8(0x35d0, 0x01), W8(0x3e44, 0x01),
	W8(0x3570, 0x01), WAIT(100),
	W8(0x0111, 0x02), W8(0x0112, 0x0a), W8(0x0113, 0x0a), W8(0x0114, 0x01),
	W8(0x6006, 0x02), W8(0x6007, 0x02), W8(0x6008, 0x02), W16(0x2136, 0x1000),
	LENS(0x02, 0x02), LENS(0x06, 0x42), LENS(0x07, 0x54), LENS(0x04, 0x01),
};

/* 2600x1952, 30 frames/s, two lanes at 816 Mbit/s */
static const struct cam_reg vb6955_full[] = {
	W8(0x0900, 0x00),
	W16(0x0300, 0x000a), W16(0x0302, 0x0001), W16(0x0304, 0x0002), W16(0x0306, 0x00cc),
	W16(0x0308, 0x000a), W16(0x030a, 0x0001),
	W16(0x0340, 0x07ba), W16(0x034c, 0x0a28), W16(0x034e, 0x07a0), W16(0x040c, 0x0a28),
	W16(0x040e, 0x07a0), W16(0x0202, 0x07ad), W16(0x0204, 0x0000), WAIT(100),
};

/* 1304x976, 2x2 binned (BB10's binned mode, with a frame length for 30 frames/s) */
static const struct cam_reg vb6955_half[] = {
	W8(0x0900, 0x01), W8(0x0901, 0x22),
	W16(0x0300, 0x000a), W16(0x0302, 0x0001), W16(0x0304, 0x0002), W16(0x0306, 0x00cc),
	W16(0x0308, 0x000a), W16(0x030a, 0x0001),
	W16(0x0340, 0x07ba), W16(0x034c, 0x0518), W16(0x034e, 0x03d0), W16(0x040c, 0x0518),
	W16(0x040e, 0x03d0), W16(0x0202, 0x07ad), W16(0x0204, 0x0000), WAIT(100),
};

static const struct cam_reg vb6955_bars[] = { W8(0x2b05, 0x00), W8(0x0601, 0x02) };

/* ---- the cameras ------------------------------------------------------------- */

struct cam {
	const char *name, *sensor;
	bool rear;
	u8 addr;
	u16 id_reg, id;
	u8 rst_pin;
	u8 csi;			/* CSIPHY and CSID number */
	u32 csid_core;		/* lane count */
	u32 phy_pwr;		/* lanes switched on */
	u8 settle;		/* in 177.78 MHz clocks */
	u32 vfe_md, vfe_ns;
	u16 w, h;
	u16 frame_lines, line_ns;
	const struct cam_reg *mode, *bars;
	u8 nmode, nbars;
};

#define TAB(field, t)	.field = t, .n##field = ARRAY_SIZE(t)
#define CAM_FRONT								\
	.sensor = "A2030", .addr = 0x36, .id_reg = 0x3000, .id = 0x1501,	\
	.rst_pin = PIN_RST_FRONT, .csi = 1, .csid_core = 0x10003F90,		\
	.phy_pwr = 0x07, .settle = 14, .vfe_md = 0x000001FA, .vfe_ns = 0x00FB0002, \
	.line_ns = 24800
/* The VB6955 sends 8 columns more than its output size registers say */
#define CAM_REAR								\
	.sensor = "VB6955", .rear = true, .addr = 0x1B, .id_reg = 0x0000, .id = 0x03BB, \
	.rst_pin = PIN_RST_REAR, .csi = 0, .csid_core = 0x10003F91,		\
	.phy_pwr = 0x0F, .settle = 29, .vfe_md = 0x000001FD, .vfe_ns = 0x00FE0401, \
	.line_ns = 16850

static const struct cam cams[] = {
	{ .name = "front", CAM_FRONT, .w = 1612, .h = 1208, .frame_lines = 1355,
	  TAB(mode, a2030_mode0), TAB(bars, a2030_bars) },
	{ .name = "rear", CAM_REAR, .w = 2608, .h = 1952, .frame_lines = 1978,
	  TAB(mode, vb6955_full), TAB(bars, vb6955_bars) },
	{ .name = "rear-half", CAM_REAR, .w = 1312, .h = 976, .frame_lines = 1978,
	  TAB(mode, vb6955_half), TAB(bars, vb6955_bars) },
};
static const struct cam *cam;		/* of the command that runs; cam_lock held */

static u32 frame_stride(void)
{
	return ALIGN(DIV_ROUND_UP(cam->w, 6) * 8, 16);
}

static u32 frame_size(void)
{
	return frame_stride() * cam->h;
}
#define FRAME_SIZE_MAX	(3488 * 1952)

/* The lens driver does not answer for about 5 ms after its set-up: try again for a while */
static int lens_write(u8 reg, u8 val)
{
	int rc, n;

	for (n = 0; n < 20; n++) {
		rc = bus_write(LENS_ADDR, true, reg, val, 1);
		if (rc != -ENXIO)
			break;
		usleep_range(1000, 1100);
	}
	if (n)
		note("lens driver: register %u took %d tries (%d)", reg, n + 1, rc);
	return rc;
}

static int sensor_table(const char *what, const struct cam_reg *t, int n)
{
	int i, rc;

	for (i = 0; i < n; i++) {
		if (!t[i].op) {
			usleep_range(t[i].val, t[i].val + 200);
			continue;
		}
		if (t[i].op == OP_LENS)
			rc = lens_write(t[i].reg, t[i].val);
		else
			rc = bus_write(cam->addr, false, t[i].reg, t[i].val, t[i].op);
		if (rc) {
			note("sensor %s: write %d of %d (0x%04x) failed: %d", what, i + 1, n,
			     t[i].reg, rc);
			return rc;
		}
	}
	return 0;
}

#define LINES_MAX	20000

/* BB10's gain codes.  A2030: (b6:0) / 32, doubled by b7 and again by b8.  VB6955: 256 / (256 - code) */
static u16 gain_code(u32 g)
{
	if (cam->rear)
		return 256 - 65536 / g;
	if (g < 512)
		return 0x1000 | g / 8;
	if (g < 2032)
		return 0x1080 | g / 16;
	return 0x1180 | g / 32;
}

static bool gain_ok(u32 g)
{
	return cam->rear ? g >= 256 && g <= 4096 : g >= 368 && g <= 3680;
}

static int sensor_exposure(u32 lines, u32 gain)
{
	const struct cam_reg t[] = {
		W8(0x0104, 0x01),
		W16(0x0340, max_t(u32, cam->frame_lines, lines + 25)),
		W16(0x0202, lines),
		W16(cam->rear ? 0x0204 : 0x305e, gain_code(gain)),
		W8(0x0104, 0x00),
	};

	return sensor_table("exposure", t, ARRAY_SIZE(t));
}

/* One block after the other: register (big endian), length (big endian), data */
static int vb6955_patch(bool second)
{
	const struct firmware *fw;
	int rc, i, n = 0;

	rc = request_firmware(&fw, "rainier-vb6955.bin", &cam_pdev->dev);
	if (rc) {
		note("rear sensor patch /lib/firmware/rainier-vb6955.bin not found (%d)", rc);
		return rc;
	}
	/* blocks 0 and 1, then block 2 after vb6955_init2 */
	for (i = 0; !rc && i + 4 <= fw->size; n++) {
		u16 reg = get_unaligned_be16(fw->data + i), len = get_unaligned_be16(fw->data + i + 2);

		if (i + 4 + len > fw->size) {
			rc = -EINVAL;
			break;
		}
		if ((n == 2) == second)
			rc = bus_write_block(cam->addr, reg, fw->data + i + 4, len);
		i += 4 + len;
	}
	release_firmware(fw);
	if (!rc && n != 3)
		rc = -EINVAL;
	if (rc)
		note("rear sensor patch: block %d failed (%d)", n, rc);
	return rc;
}

#define SENSOR_TABLE(t)	sensor_table(#t, t, ARRAY_SIZE(t))

static int vb6955_init(void)
{
	static const u8 zero[40];
	int rc = SENSOR_TABLE(vb6955_init1);

	/* BB10: 40 zero bytes at 0xfbd7, its patch, then the start */
	rc = rc ?: bus_write_block(cam->addr, 0xfbd7, zero, sizeof(zero));
	rc = rc ?: bus_write(cam->addr, false, 0xfb00, 0x51, 1);
	rc = rc ?: vb6955_patch(false);
	rc = rc ?: SENSOR_TABLE(vb6955_init2);
	rc = rc ?: vb6955_patch(true);
	rc = rc ?: SENSOR_TABLE(vb6955_init3);
	return rc;
}

static int sensor_init(void)
{
	return cam->rear ? vb6955_init() : SENSOR_TABLE(a2030_init);
}

static int sensor_focus(int focus)
{
	const struct cam_reg t[] = { LENS(0x03, focus >> 8), LENS(0x04, focus & 0xff) };

	return SENSOR_TABLE(t);
}

static int sensor_mode(bool bars, u32 lines, u32 gain, int focus)
{
	int rc = sensor_table("mode", cam->mode, cam->nmode);

	if (bars)
		rc = rc ?: sensor_table("bars", cam->bars, cam->nbars);
	else if (lines)
		rc = rc ?: sensor_exposure(lines, gain);
	if (cam->rear && focus >= 0) {
		rc = rc ?: sensor_focus(focus);
		msleep(50);
	}
	return rc;
}

/* ---- multimedia clock controller --------------------------------------------- */

#define MM_AHB_EN	0x008	/* b7 csi_p, b13 vfe_p, b15 smmu_p */
#define MM_MAXI_EN	0x018	/* b18 vfe_axi */
#define MM_MISC_CC	0x058	/* csi_pix b26 (b25: from CSID1), csi_rdi b13 (b12: from CSID1) */
#define MM_VFE_CC	0x104	/* b0 branch, b2 root, b5 M/N, b12 csi_vfe */
#define MM_VFE_MD	0x108
#define MM_VFE_NS	0x10C
#define MM_CAM0_CC	0x140
#define MM_CAM0_MD	0x144
#define MM_CAM0_NS	0x148
#define MM_PHYT_CC	0x160	/* CSIPHY timer: b0 timer0, b9 timer1, b2 root, b5 M/N, b8 M/N reset */
#define MM_PHYT_MD	0x164
#define MM_PHYT_NS	0x168
#define MM_GFS_VFE	0x198	/* b5 clamp, b8 enable */
#define MM_VEC_B	0x1CC	/* halted: b6 vfe, b8 csi_vfe, b13 csi0, b14 csi1 */
#define MM_VEC_E	0x1D8	/* halted: b0 vfe_axi */
#define MM_VEC_F	0x1DC	/* halted: b14 vfe_p, b16 csi_p, b22 smmu_p */
#define MM_VEC_I	0x1E8	/* halted: b9/b10 csi0/1_phy, b15 camclk0, b17/b18 csi0/1phy_timer */
#define MM_RST_AXI	0x208	/* b9 vfe_axi */
#define MM_RST_AHB	0x20C	/* b0 vfe_p, b17 csi_p */
#define MM_RST_CORE	0x210	/* b15 vfe */
#define MM_RST_CORE2	0x214	/* b1 csi_rdi1, b0 csi_rdi2 */
#define MM_MISC_CC3	0x238	/* b10 csi_pix1, b6 csi_rdi2, b2 csi_rdi1 and their selects */
#define MM_VFE_CC2	0x23C	/* b31 retention */
#define MM_PLL2_MODE	0x31C
#define MM_PLL2_L	0x320
#define MM_PLL2_M	0x324
#define MM_PLL2_N	0x328
#define MM_PLL2_STATUS	0x334

#define CC_BRANCH	BIT(0)
#define CC_ROOT		BIT(2)
#define CC_MND		BIT(5)
#define CC_PHY		BIT(8)
#define CC_CSI_VFE	BIT(12)
#define NS_MND_RESET	BIT(7)
#define MISC_EN		(BIT(26) | BIT(13))
#define MISC_SEL1	(BIT(25) | BIT(12))
#define MISC3_EN	(BIT(10) | BIT(6) | BIT(2))
#define MISC3_SEL	(BIT(13) | BIT(12) | BIT(9) | BIT(8) | BIT(5) | BIT(4) | BIT(1) | BIT(0))
#define MISC3_SEL1	(BIT(8) | BIT(4) | BIT(0))
#define AHB_CAM		(BIT(7) | BIT(13) | BIT(15))
#define MAXI_VFE	BIT(18)
#define PLL2_LOCK	(BIT(0) | BIT(16))

#define MCLK_MD		0x000001F9	/* 16 MHz from PLL8, as BB10 leaves it */
#define MCLK_NS		0xFA00C002
#define CSI_MD		0x000002F6	/* 177.78 MHz: PLL2 x 2/9 */
#define CSI_NS		0xF8000001

static const struct {
	u16 cc, md, ns;
	u8 halt_core, halt_phy, halt_timer;
	u32 timer_en;
} csi_clk[2] = {
	{ 0x040, 0x044, 0x048, 13,  9, 17, BIT(0) },
	{ 0x024, 0x028, 0x010, 14, 10, 18, BIT(9) },
};

static u32 mm_r(u32 off)
{
	u32 v = 0;

	regmap_read(mmcc, off, &v);
	return v;
}

static void mm_w(u32 v, u32 off)
{
	regmap_write(mmcc, off, v);
	mb();
}

static void mm_mask(u32 off, u32 mask, u32 v)
{
	regmap_update_bits(mmcc, off, mask, v);
	mb();
}

static void mm_set(u32 off, u32 bits)
{
	mm_mask(off, bits, bits);
}

static void mm_clr(u32 off, u32 bits)
{
	mm_mask(off, bits, 0);
}

static bool mm_runs(u32 vec, int bit)
{
	int i;

	for (i = 0; i < 200; i++) {
		if (!(mm_r(vec) & BIT(bit)))
			return true;
		udelay(1);
	}
	return false;
}

static bool pll8_on(void)
{
	return readl(pll8_status) & BIT(16);
}

/* An M/N root that is off: reset, MD, dual-edge mode, NS, out of reset */
static void rcg_rate(u32 cc, u32 md, u32 ns, u32 md_val, u32 ns_val, bool reset_in_cc)
{
	if (reset_in_cc)
		mm_set(cc, BIT(8));
	else
		mm_set(ns, NS_MND_RESET);
	mm_w(md_val, md);
	mm_mask(cc, 0xC0, 0x80);
	if (reset_in_cc) {
		mm_w(ns_val, ns);
		mm_clr(cc, BIT(8));
	} else {
		mm_w(ns_val | NS_MND_RESET, ns);
		mm_clr(ns, NS_MND_RESET);
	}
}

static void rcg_on(u32 cc, u32 branch)
{
	mm_set(cc, CC_MND);
	mm_set(cc, CC_ROOT);
	mm_set(cc, branch);
}

static void rcg_off(u32 cc, u32 branch)
{
	mm_clr(cc, branch);
	mm_clr(cc, CC_ROOT);
	mm_clr(cc, CC_MND);
}

/* ---- supplies ------------------------------------------------------------------ */

#define PMIC_EN		BIT(7)

enum { RAIL_L16, RAIL_L29, NRAILS };
static const struct {
	const char *name;
	int rpm_id, req_word;	/* mainline resource; its first request word */
	u16 pmic;		/* control register of the regulator, b7 enable */
	u32 on[2], off[2];	/* BB10's words with a camera open and closed (VERIFIED) */
} cam_rails[NRAILS] = {
	[RAIL_L16] = { "L16", QCOM_RPM_PM8921_LDO16, 163, 0x0CC,
		       { 0x00AAB980, 0x0010012C }, { 0x00800000, 0x00100000 } },
	[RAIL_L29] = { "L29", QCOM_RPM_PM8921_LDO29, 189, 0x0E6,
		       { 0x009B7740, 0x00100096 }, { 0x00800000, 0x00100000 } },
};
static bool rail_asked[NRAILS];

static u32 rpm_req(int word)
{
	return readl(rpm_ram + 0x600 + 4 * word);
}

static int rail_enabled(int r)
{
	unsigned int v = 0;
	int rc = regmap_read(pmic, cam_rails[r].pmic, &v);

	return rc ? rc : !!(v & PMIC_EN);
}

static int rail_switch(int r, bool on)
{
	u32 w[2];
	int rc, i, st = 0;

	memcpy(w, on ? cam_rails[r].on : cam_rails[r].off, sizeof(w));
	if (on)
		rail_asked[r] = true;
	rc = qcom_rpm_write(rpm, QCOM_RPM_ACTIVE_STATE, cam_rails[r].rpm_id, w, 2);
	for (i = 0; !rc && i < 20; i++) {
		st = rail_enabled(r);
		if (st < 0 || st == on)
			break;
		usleep_range(1000, 1100);
	}
	if (!rc)
		rc = st < 0 ? st : st == on ? 0 : -ETIMEDOUT;
	if (!on && !rc)
		rail_asked[r] = false;
	note("%s %s: words 0x%08x 0x%08x, PMIC says %s (%d)", cam_rails[r].name,
	     on ? "on" : "off", w[0], w[1], st > 0 ? "on" : "off", rc);
	return rc;
}

/* ---- sensor power ---------------------------------------------------------------- */

static void report_state(void)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(cam_pins); i++)
		note("TLMM %u (%s): cfg 0x%x io 0x%x", cam_pins[i].pin, cam_pins[i].name,
		     readl(PIN_CFG(cam_pins[i].pin)), readl(PIN_IO(cam_pins[i].pin)));
	for (i = 0; i < NRAILS; i++)
		note("%s: request 0x%08x 0x%08x, enabled %d", cam_rails[i].name,
		     rpm_req(cam_rails[i].req_word), rpm_req(cam_rails[i].req_word + 1),
		     rail_enabled(i));
	note("CAMCLK0 CC 0x%x MD 0x%x NS 0x%x; PLL8 %s; PLL2 MODE 0x%x L %u M %u N %u STATUS 0x%x",
	     mm_r(MM_CAM0_CC), mm_r(MM_CAM0_MD), mm_r(MM_CAM0_NS), pll8_on() ? "on" : "OFF",
	     mm_r(MM_PLL2_MODE), mm_r(MM_PLL2_L), mm_r(MM_PLL2_M), mm_r(MM_PLL2_N),
	     mm_r(MM_PLL2_STATUS));
	note("VFE CC 0x%x GFS 0x%x; CSI0 CC 0x%x CSI1 CC 0x%x; timer CC 0x%x; MISC 0x%x 0x%x",
	     mm_r(MM_VFE_CC), mm_r(MM_GFS_VFE), mm_r(csi_clk[0].cc), mm_r(csi_clk[1].cc),
	     mm_r(MM_PHYT_CC), mm_r(MM_MISC_CC), mm_r(MM_MISC_CC3));
	note("halted: B 0x%08x E 0x%08x F 0x%08x I 0x%08x; MM fabric ports halted 0x%x (VFE b7)",
	     mm_r(MM_VEC_B), mm_r(MM_VEC_E), mm_r(MM_VEC_F), mm_r(MM_VEC_I),
	     readl(rpm_ram + 4 * 27));
}

/* Only from the state BB10 leaves: anything else means somebody uses the camera. */
static int power_check(void)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(cam_pins); i++) {
		pin_cfg_found[i] = readl(PIN_CFG(cam_pins[i].pin));
		pin_io_found[i] = readl(PIN_IO(cam_pins[i].pin));
		if (pin_cfg_found[i] != cam_pins[i].closed) {
			note("refused: TLMM %u (%s) cfg 0x%x, not 0x%x", cam_pins[i].pin,
			     cam_pins[i].name, pin_cfg_found[i], cam_pins[i].closed);
			return -EBUSY;
		}
	}
	if ((pin_io_found[0] | pin_io_found[1]) & IO_OUT) {
		note("refused: a camera power switch is already on");
		return -EBUSY;
	}
	for (i = 0; i < NRAILS; i++) {
		if (rail_enabled(i)) {
			note("refused: %s is on or its state is unknown", cam_rails[i].name);
			return -EBUSY;
		}
	}
	if ((mm_r(MM_CAM0_CC) & (CC_BRANCH | CC_ROOT)) || mm_r(MM_CAM0_MD) != MCLK_MD ||
	    mm_r(MM_CAM0_NS) != MCLK_NS || !pll8_on()) {
		note("refused: CAMCLK0 is running or not set to BB10's 16 MHz, or PLL8 is off");
		return -EBUSY;
	}
	return 0;
}

static int sensor_power_off(void)
{
	int i, rc = 0;

	pin_set(cam->rst_pin, 0);
	usleep_range(5000, 5500);
	for (i = NRAILS - 1; i >= 0; i--)
		if (rail_asked[i] && rail_switch(i, false))
			rc = -EIO;
	rcg_off(MM_CAM0_CC, CC_BRANCH);
	pin_set(PIN_PWR_B, 0);
	pin_set(PIN_PWR_A, 0);
	for (i = ARRAY_SIZE(cam_pins) - 1; i >= 0; i--) {
		pin_set(cam_pins[i].pin, pin_io_found[i] & IO_OUT);
		pin_cfg(cam_pins[i].pin, pin_cfg_found[i]);
	}
	note("camera power off%s", rc ? ": A SUPPLY DID NOT GO OFF, restart the phone" : ", pins as found");
	return rc;
}

/* BB10's order: resets low, switches, supplies, MCLK, reset (the A2030 gets a pulse first) */
static int sensor_power_on(void)
{
	int i, rc = power_check();

	if (rc)
		return rc;
	pin_set(PIN_RST_REAR, 0);
	pin_cfg(PIN_RST_REAR, CFG_OE);
	pin_set(PIN_RST_FRONT, 0);
	pin_cfg(PIN_RST_FRONT, CFG_OE);
	usleep_range(1000, 1100);
	note("power switches TLMM 2 and 3 high");
	pin_set(PIN_PWR_A, 1);
	pin_set(PIN_PWR_B, 1);
	for (i = 0; i < NRAILS; i++) {
		rc = rail_switch(i, true);
		if (rc)
			goto off;
	}
	pin_cfg(PIN_MCLK, CFG_MCLK);
	rcg_on(MM_CAM0_CC, CC_BRANCH);
	if (!mm_runs(MM_VEC_I, 15)) {
		note("CAMCLK0 does not run");
		rc = -EIO;
		goto off;
	}
	if (!cam->rear) {
		pin_set(cam->rst_pin, 1);
		usleep_range(1000, 1100);
		pin_set(cam->rst_pin, 0);
		usleep_range(2000, 2200);
	}
	pin_set(cam->rst_pin, 1);
	usleep_range(5000, 5500);
	i2c_open();
	note("%s camera powered: bus SDA %d SCL %d", cam->name, bus_get(PIN_SDA), bus_get(PIN_SCL));
	return 0;
off:
	sensor_power_off();
	return rc;
}

static int sensor_id(void)
{
	u16 id = 0;
	int rc = sensor_read16(cam->addr, cam->id_reg, &id);

	if (rc) {
		note("%s sensor: no answer at 0x%02x (%d)", cam->name, cam->addr, rc);
		return rc;
	}
	note("%s sensor: ID 0x%04x, %sthe %s (0x%04x)", cam->name, id, id == cam->id ? "" : "NOT ",
	     cam->sensor, cam->id);
	return id == cam->id ? 0 : -ENODEV;
}

/* ---- receiver: clocks and power ----------------------------------------------------- */

/* Where the shared bits were; the camera's own registers are saved whole. */
static const u16 fe_saved_regs[] = {
	MM_VFE_MD, MM_VFE_NS, MM_VFE_CC, MM_PHYT_MD, MM_PHYT_NS, MM_PHYT_CC,
	0x044, 0x048, 0x040, 0x028, 0x010, 0x024, MM_MISC_CC3, MM_MISC_CC,
};
static u32 fe_saved[ARRAY_SIZE(fe_saved_regs)];
static u32 fe_ahb, fe_maxi, fe_rst_axi, fe_rst_ahb, fe_rst_core, fe_rst_core2, fe_cc2;
static bool fe_is_on, pll2_started;

enum { BLK_VFE, BLK_CSID, BLK_PHY, BLK_ISPIF, BLK_SMMU };
static const char * const blk_name[] = { "VFE", "CSID", "CSIPHY", "ISPIF", "SMMU" };

/* Is it safe to touch a register of @blk?  Reads the clock controller only. */
static bool cam_ready(int blk, int n)
{
	u32 vb = mm_r(MM_VEC_B), ve = mm_r(MM_VEC_E), vf = mm_r(MM_VEC_F), vi = mm_r(MM_VEC_I);
	u32 rax = mm_r(MM_RST_AXI), rah = mm_r(MM_RST_AHB), rco = mm_r(MM_RST_CORE);
	u32 gfs = mm_r(MM_GFS_VFE);
	bool ok = false;

	switch (blk) {
	case BLK_VFE:
		ok = (gfs & BIT(8)) && !(gfs & BIT(5)) && !(vf & BIT(14)) && !(vb & (BIT(6) | BIT(8))) &&
		     !(ve & BIT(0)) && !(rco & (BIT(15) | BIT(24))) && !(rah & BIT(0)) && !(rax & BIT(9));
		break;
	case BLK_CSID:
		ok = !(vf & BIT(16)) && !(vb & BIT(csi_clk[n].halt_core)) && !(rah & BIT(17)) &&
		     !(rco & BIT(n ? 18 : 8));
		break;
	case BLK_PHY:
		ok = !(vf & BIT(16)) && !(vi & (BIT(csi_clk[n].halt_phy) | BIT(csi_clk[n].halt_timer))) &&
		     !(rco & BIT(n ? 28 : 29));
		break;
	case BLK_ISPIF:
		ok = !(vf & BIT(16)) && (mm_r(MM_MISC_CC) & MISC_EN) == MISC_EN &&
		     (mm_r(MM_MISC_CC3) & MISC3_EN) == MISC3_EN &&
		     !(rco & (BIT(26) | BIT(27) | BIT(30))) && !(mm_r(MM_RST_CORE2) & 0x3) &&
		     !(vb & (cam->csi ? BIT(13) | BIT(14) : BIT(13)));
		break;
	case BLK_SMMU:
		ok = !(vf & BIT(22)) && !(ve & BIT(0));
		break;
	}
	if (!ok)
		note("%s%d not ready, not touched: halted B 0x%08x E 0x%08x F 0x%08x I 0x%08x, reset AXI 0x%x AHB 0x%x CORE 0x%x, GFS 0x%x",
		     blk_name[blk], n, vb, ve, vf, vi, rax, rah, rco, gfs);
	return ok;
}

/*
 * PLL2 at BB10's 800 MHz (L 29, M 17, N 27).  Found running after some
 * hand-offs: then it is used as it is and left on.  Otherwise it is started in
 * the order of the 8960 tree (clock-pll.c sr_pll_clk_enable()): out of reset,
 * then bypass off.  In the generic order, bypass first, it does not lock again
 * once it has been stopped; bb2droid found this (kernel/msm8960 patch 0122).
 */
static int pll2_on(void)
{
	u32 mode = mm_r(MM_PLL2_MODE);
	int i, held = 0;

	if (mm_r(MM_PLL2_L) != 29 || mm_r(MM_PLL2_M) != 17 || mm_r(MM_PLL2_N) != 27) {
		note("PLL2 is not set to 800 MHz");
		return -EINVAL;
	}
	if ((mode & 7) == 7 && (mm_r(MM_PLL2_STATUS) & PLL2_LOCK)) {
		note("PLL2 already runs at 800 MHz: used and left on");
		return 0;
	}
	if (mode & 0xF) {
		note("PLL2 is half on (MODE 0x%x)", mode);
		return -EBUSY;
	}
	/* the lock bit lingers after a stop */
	for (i = 0; i < 2000 && (mm_r(MM_PLL2_STATUS) & PLL2_LOCK); i++)
		udelay(1);
	pll2_started = true;
	mm_set(MM_PLL2_MODE, BIT(2));
	udelay(10);
	mm_set(MM_PLL2_MODE, BIT(1));
	udelay(60);
	for (i = 0; i < 5000 && held < 50; i++) {
		held = (mm_r(MM_PLL2_STATUS) & PLL2_LOCK) ? held + 1 : 0;
		udelay(1);
	}
	if (held == 50)
		mm_set(MM_PLL2_MODE, BIT(0));
	udelay(10);
	if (held < 50 || !(mm_r(MM_PLL2_STATUS) & PLL2_LOCK)) {
		note("PLL2 does not lock (STATUS 0x%x)", mm_r(MM_PLL2_STATUS));
		return -ETIMEDOUT;
	}
	note("PLL2 started at 800 MHz (STATUS 0x%x)", mm_r(MM_PLL2_STATUS));
	return 0;
}

static void vfe_domain_on(void)
{
	mm_set(MM_RST_AXI, BIT(9));
	mm_set(MM_RST_AHB, BIT(0));
	mm_set(MM_RST_CORE, BIT(15));
	udelay(1);
	mm_set(MM_GFS_VFE, BIT(8));
	udelay(1);
	mm_clr(MM_GFS_VFE, BIT(5));
	mm_clr(MM_RST_CORE, BIT(15));
	mm_clr(MM_RST_AHB, BIT(0));
	mm_clr(MM_RST_AXI, BIT(9));
	mm_set(MM_VFE_CC2, BIT(31));
}

static void vfe_domain_off(void)
{
	mm_clr(MM_VFE_CC2, BIT(31));
	mm_set(MM_RST_AXI, BIT(9));
	mm_set(MM_RST_AHB, BIT(0));
	mm_set(MM_RST_CORE, BIT(15));
	udelay(1);
	mm_set(MM_GFS_VFE, BIT(5));
	udelay(1);
	mm_clr(MM_GFS_VFE, BIT(8));
	mm_mask(MM_RST_CORE, BIT(15), fe_rst_core);
	mm_mask(MM_RST_AHB, BIT(0), fe_rst_ahb);
	mm_mask(MM_RST_AXI, BIT(9), fe_rst_axi);
	mm_mask(MM_VFE_CC2, BIT(31), fe_cc2);
}

static u32 fe_found(u16 reg)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(fe_saved_regs); i++)
		if (fe_saved_regs[i] == reg)
			return fe_saved[i];
	return 0;
}

static void fe_put_back(u16 reg)
{
	mm_w(fe_found(reg), reg);
}

static void fe_off(void)
{
	int c;

	if (!fe_is_on)
		return;
	mm_clr(MM_VFE_CC, CC_CSI_VFE);
	mm_clr(MM_MISC_CC, MISC_EN);
	mm_clr(MM_MISC_CC3, MISC3_EN);
	mm_mask(MM_RST_CORE2, 0x3, fe_rst_core2);
	udelay(1);
	/* the muxes switch back while both CSI clocks still run */
	fe_put_back(MM_MISC_CC3);
	udelay(1);
	fe_put_back(MM_MISC_CC);
	udelay(1);
	rcg_off(MM_PHYT_CC, BIT(0) | BIT(9));
	fe_put_back(MM_PHYT_MD);
	fe_put_back(MM_PHYT_NS);
	fe_put_back(MM_PHYT_CC);
	for (c = 0; c < 2; c++) {
		rcg_off(csi_clk[c].cc, CC_BRANCH | CC_PHY);
		fe_put_back(csi_clk[c].md);
		fe_put_back(csi_clk[c].ns);
		fe_put_back(csi_clk[c].cc);
	}
	if (mm_r(MM_GFS_VFE) & BIT(8))
		vfe_domain_off();
	rcg_off(MM_VFE_CC, CC_BRANCH);
	fe_put_back(MM_VFE_MD);
	fe_put_back(MM_VFE_NS);
	fe_put_back(MM_VFE_CC);
	mm_mask(MM_MAXI_EN, MAXI_VFE, fe_maxi);
	mm_mask(MM_AHB_EN, AHB_CAM, fe_ahb);
	if (pll2_started) {
		mm_clr(MM_PLL2_MODE, 0xF);
		pll2_started = false;
	}
	fe_is_on = false;
	note("receiver clocks and power off");
}

/* ---- receiver: registers -------------------------------------------------------------- */

#define VFE_HW_VERSION		0x000
#define VFE_GLOBAL_RESET	0x004
#define VFE_CGC_OVERRIDE	0x00C
#define VFE_MODULE_CFG		0x010
#define VFE_CFG			0x014
#define VFE_IRQ_CMD		0x018
#define VFE_IRQ_MASK_0		0x01C
#define VFE_IRQ_MASK_1		0x020
#define VFE_IRQ_CLEAR_0		0x024
#define VFE_IRQ_CLEAR_1		0x028
#define VFE_IRQ_STATUS_0	0x02C
#define VFE_IRQ_STATUS_1	0x030
#define VFE_IRQ_COMP_MASK	0x034
#define VFE_BUS_CMD		0x038
#define VFE_BUS_CFG		0x03C
#define VFE_XBAR_CFG_0		0x040
#define VFE_BUS_WR_SKIP		0x048
#define VFE_WM0_CFG		0x04C
#define VFE_WM0_PING		0x050
#define VFE_WM0_PONG		0x054
#define VFE_WM0_UB		0x058
#define VFE_WM0_IMAGE_SIZE	0x05C
#define VFE_WM0_BUF_CFG		0x060
#define VFE_PINGPONG		0x180
#define VFE_BUS_PM_0		0x188
#define VFE_BUS_PM_1		0x18C
#define VFE_AXI_CMD		0x1D8
#define VFE_AXI_STATUS		0x1DC
#define VFE_CAMIF_CMD		0x1E0
#define VFE_CAMIF_CFG		0x1E4
#define VFE_CAMIF_EFS		0x1E8
#define VFE_CAMIF_FRAME		0x1EC
#define VFE_CAMIF_PIXELS	0x1F0
#define VFE_CAMIF_LINES		0x1F4
#define VFE_CAMIF_SKIP		0x1F8
#define VFE_CAMIF_IRQ_SUB	0x1FC
#define VFE_CAMIF_EPOCH		0x200
#define VFE_CAMIF_STATUS	0x204
#define VFE_REG_UPDATE		0x260
#define VFE_AXI_CFG		0x600
#define VFE_BUS_IO_FORMAT	0x6F8
#define VFE_PIXEL_IF_CFG	0x6FC
#define VFE_RDI1_CFG		0x734
#define VFE_RDI2_CFG		0x7A4
#define S0_CAMIF_SOF		BIT(0)
#define S0_REG_UPDATE		BIT(5)
#define S0_WM0_DONE		BIT(6)
#define S1_CAMIF_ERROR		BIT(0)
#define S1_VIOLATION		BIT(7)
#define S1_WM_OVERFLOW		0x00007F00
#define S1_AXI_ERROR		BIT(22)
#define S1_RESET_ACK		BIT(23)
#define S1_BAD			(S1_CAMIF_ERROR | S1_VIOLATION | S1_WM_OVERFLOW | S1_AXI_ERROR)

#define ISPIF_RST_CMD		0x000
#define ISPIF_INTF_CMD		0x004
#define ISPIF_INPUT_SEL		0x00C
#define ISPIF_PIX0_CID		0x010
#define ISPIF_PIX0_STATUS	0x024
#define ISPIF_INTF_CMD_1	0x030
#define ISPIF_IRQ_MASK		0x100
#define ISPIF_IRQ_CLEAR		0x104
#define ISPIF_IRQ_STATUS	0x108
#define ISPIF_IRQ_MASK_1	0x10C
#define ISPIF_IRQ_CLEAR_1	0x110
#define ISPIF_IRQ_STATUS_1	0x114
#define ISPIF_IRQ_MASK_2	0x118
#define ISPIF_GLOBAL_CLEAR	0x124
#define ISPIF_RESET_DONE	BIT(27)
#define ISPIF_PIX0_EVENTS	(0x249 | BIT(12))	/* starts of frame, overflow */
#define ISPIF_PIX0_RST		0x19
#define ISPIF_PIX0_GO		0xFFFFFFFD
#define ISPIF_PIX0_HALT		0xFFFFFFFE

#define SMMU_SCTLR(cb)		((cb) << 12)
#define SMMU_M			BIT(0)

static void vfe_w(u32 v, u32 off)
{
	writel_relaxed(v, vfe + off);
}

static u32 vfe_r(u32 off)
{
	return readl_relaxed(vfe + off);
}

static void vfe_irq_clear(void)
{
	vfe_w(0xFFFFFFFF, VFE_IRQ_CLEAR_0);
	vfe_w(0xFFFFFFFF, VFE_IRQ_CLEAR_1);
	vfe_w(1, VFE_IRQ_CMD);
	mb();
}

static bool vfe_reset(u32 bits)
{
	int i;

	vfe_w(0, VFE_IRQ_MASK_0);
	vfe_irq_clear();
	vfe_w(S1_RESET_ACK, VFE_IRQ_MASK_1);
	mb();
	vfe_w(bits, VFE_GLOBAL_RESET);
	mb();
	for (i = 0; i < 500; i++) {
		udelay(100);
		if (vfe_r(VFE_IRQ_STATUS_1) & S1_RESET_ACK) {
			vfe_irq_clear();
			vfe_w(0, VFE_IRQ_MASK_1);
			mb();
			return true;
		}
	}
	return false;
}

/* BB10's page tables would send the VFE's writes anywhere: translation off */
static int vfe_smmu_off(void)
{
	int cb;
	u32 s;

	for (cb = 0; cb < 2; cb++) {
		s = readl_relaxed(smmu + SMMU_SCTLR(cb));
		if (s & SMMU_M) {
			writel_relaxed(s & ~SMMU_M, smmu + SMMU_SCTLR(cb));
			mb();
			note("VFE SMMU context %d: translation was on (0x%x), now off", cb, s);
			if (readl_relaxed(smmu + SMMU_SCTLR(cb)) & SMMU_M)
				return -EIO;
		}
	}
	return 0;
}

/* Clocks, the VFE's power domain and its reset */
static int fe_on(void)
{
	const char *why;
	int i, c;
	u32 v;

	for (i = 0; i < ARRAY_SIZE(fe_saved_regs); i++)
		fe_saved[i] = mm_r(fe_saved_regs[i]);
	fe_ahb = mm_r(MM_AHB_EN);
	fe_maxi = mm_r(MM_MAXI_EN);
	fe_rst_axi = mm_r(MM_RST_AXI);
	fe_rst_ahb = mm_r(MM_RST_AHB);
	fe_rst_core = mm_r(MM_RST_CORE);
	fe_rst_core2 = mm_r(MM_RST_CORE2);
	fe_cc2 = mm_r(MM_VFE_CC2);

	if ((mm_r(MM_GFS_VFE) & BIT(8)) ||
	    (fe_found(MM_VFE_CC) & (CC_BRANCH | CC_ROOT | CC_CSI_VFE)) ||
	    ((fe_found(csi_clk[0].cc) | fe_found(csi_clk[1].cc)) & (CC_BRANCH | CC_ROOT | CC_PHY)) ||
	    (fe_found(MM_PHYT_CC) & (CC_ROOT | BIT(0) | BIT(9))) ||
	    (fe_found(MM_MISC_CC) & MISC_EN) || (fe_found(MM_MISC_CC3) & (MISC3_EN | MISC3_SEL)) ||
	    !pll8_on()) {
		note("receiver refused: a part of it is already on, or PLL8 is off (see state)");
		return -EBUSY;
	}
	if (readl(rpm_ram + 4 * 27) & BIT(7)) {
		note("receiver refused: the VFE's port on the multimedia bus is halted");
		return -EBUSY;
	}
	fe_is_on = true;	/* from here fe_off() undoes it */
	why = "PLL2";
	if (pll2_on())
		goto fail;

	why = "bus clocks do not run";
	mm_set(MM_AHB_EN, AHB_CAM);
	mm_set(MM_MAXI_EN, MAXI_VFE);
	if (!mm_runs(MM_VEC_F, 16) || !mm_runs(MM_VEC_F, 14) || !mm_runs(MM_VEC_F, 22) ||
	    !mm_runs(MM_VEC_E, 0))
		goto fail;

	why = "VFE clock does not run";
	rcg_rate(MM_VFE_CC, MM_VFE_MD, MM_VFE_NS, cam->vfe_md, cam->vfe_ns, false);
	rcg_on(MM_VFE_CC, CC_BRANCH);
	if (!mm_runs(MM_VEC_B, 6))
		goto fail;
	vfe_domain_on();

	/* with CSI1, CSI0 runs too: the pix/rdi muxes need both inputs to switch */
	why = "CSI clocks do not run";
	for (c = cam->csi; c >= 0; c--) {
		rcg_rate(csi_clk[c].cc, csi_clk[c].md, csi_clk[c].ns, CSI_MD, CSI_NS, false);
		rcg_on(csi_clk[c].cc, CC_BRANCH | (c == cam->csi ? CC_PHY : 0));
	}
	c = cam->csi;
	rcg_rate(MM_PHYT_CC, MM_PHYT_MD, MM_PHYT_NS, CSI_MD, CSI_NS, true);
	rcg_on(MM_PHYT_CC, csi_clk[c].timer_en);
	if (!mm_runs(MM_VEC_B, 13) || !mm_runs(MM_VEC_B, csi_clk[c].halt_core) ||
	    !mm_runs(MM_VEC_I, csi_clk[c].halt_phy) || !mm_runs(MM_VEC_I, csi_clk[c].halt_timer))
		goto fail;
	mm_mask(MM_MISC_CC3, MISC3_SEL, c ? MISC3_SEL1 : 0);
	udelay(1);
	mm_mask(MM_MISC_CC, MISC_SEL1, c ? MISC_SEL1 : 0);
	udelay(1);
	mm_set(MM_MISC_CC, MISC_EN);
	mm_set(MM_MISC_CC3, MISC3_EN);
	mm_clr(MM_RST_CORE2, 0x3);
	udelay(10);
	mm_set(MM_VFE_CC, CC_CSI_VFE);
	if (!mm_runs(MM_VEC_B, 8))
		goto fail;

	why = "VFE";
	if (!cam_ready(BLK_VFE, 0))
		goto fail;
	v = vfe_r(VFE_HW_VERSION);
	note("VFE version 0x%x", v);
	if (v != 0x3030B && v != 0x30408)
		goto fail;
	why = "VFE SMMU";
	if (!cam_ready(BLK_SMMU, 0) || vfe_smmu_off())
		goto fail;
	why = "VFE reset not acknowledged";
	if (!vfe_reset(0x3FF))
		goto fail;
	vfe_w(0x7FFF, VFE_BUS_CMD);
	mb();
	return 0;
fail:
	note("receiver start failed: %s", why);
	fe_off();
	return -EIO;
}

static void csid_reset(void)
{
	void __iomem *b = csid[cam->csi];

	writel_relaxed(0xFFFFFFFF, b + 0x008);
	mb();
	udelay(1);
	writel_relaxed(1, b + 0x008);
	mb();
}

static void phy_reset(void)
{
	void __iomem *b = phy[cam->csi];

	writel_relaxed(1, b + 0x140);
	mb();
	udelay(1);
	writel_relaxed(0, b + 0x140);
	mb();
}

static void ispif_cmd(u32 cmd)
{
	writel_relaxed(cmd, ispif + ISPIF_INTF_CMD);
	writel_relaxed(0x0000FFFF, ispif + ISPIF_INTF_CMD_1);
	mb();
}

static uint settle_try;
module_param(settle_try, uint, 0644);
MODULE_PARM_DESC(settle_try, "CSIPHY settle count to use instead of the camera's own (0: its own)");

/* CSIPHY -> CSID -> ISPIF PIX0 -> CAMIF raw output -> write master 0 */
static int rx_start(dma_addr_t a0, dma_addr_t a1)
{
	void __iomem *cb = csid[cam->csi], *pb = phy[cam->csi];
	u32 st = 0, off, settle = settle_try ?: cam->settle;
	int i, n;

	if (!cam_ready(BLK_CSID, cam->csi) || !cam_ready(BLK_PHY, cam->csi) || !cam_ready(BLK_ISPIF, cam->csi) ||
	    !cam_ready(BLK_VFE, 0))
		return -EIO;

	csid_reset();
	writel_relaxed(cam->csid_core, cb + 0x004);
	writel_relaxed(0x2B, cb + 0x00C);		/* CID 0 = RAW10 */
	for (off = 0x010; off <= 0x058; off += 4)
		writel_relaxed(off == 0x01C ? 0x21 : 0, cb + off);	/* CID 0: 10-bit decode */
	mb();

	phy_reset();
	note("CSIPHY%u settle %u, CSID core 0x%08x", cam->csi, settle, cam->csid_core);
	for (n = 0; n < 4; n++) {
		writel_relaxed(0x00, pb + 0x40 * n + 0x00);
		writel_relaxed(0x5F, pb + 0x40 * n + 0x04);
		writel_relaxed(settle, pb + 0x40 * n + 0x08);
		writel_relaxed(0x05, pb + 0x40 * n + 0x0C);
		writel_relaxed(0x22, pb + 0x40 * n + 0x10);
	}
	writel_relaxed(0x00, pb + 0x100);
	writel_relaxed(0x1F, pb + 0x104);
	writel_relaxed(settle, pb + 0x108);
	writel_relaxed(0xFF, pb + 0x10C);
	writel_relaxed(0x52, pb + 0x110);
	writel_relaxed(cam->phy_pwr, pb + 0x144);
	writel_relaxed(0x01, pb + 0x1E0);
	mb();

	writel_relaxed(ISPIF_RESET_DONE | ISPIF_PIX0_EVENTS, ispif + ISPIF_IRQ_MASK);
	writel_relaxed(0, ispif + ISPIF_IRQ_MASK_1);
	writel_relaxed(0, ispif + ISPIF_IRQ_MASK_2);
	writel_relaxed(ISPIF_PIX0_RST, ispif + ISPIF_RST_CMD);
	mb();
	for (i = 0; i < 100 && !(st & ISPIF_RESET_DONE); i++) {
		usleep_range(100, 120);
		st = readl_relaxed(ispif + ISPIF_IRQ_STATUS);
	}
	writel_relaxed(st, ispif + ISPIF_IRQ_CLEAR);
	writel_relaxed(readl_relaxed(ispif + ISPIF_IRQ_STATUS_1), ispif + ISPIF_IRQ_CLEAR_1);
	writel_relaxed(1, ispif + ISPIF_GLOBAL_CLEAR);
	mb();
	if (!(st & ISPIF_RESET_DONE)) {
		note("ISPIF reset not done (status 0x%08x)", st);
		return -EIO;
	}
	writel_relaxed((readl_relaxed(ispif + ISPIF_INPUT_SEL) & ~3) | cam->csi,
		       ispif + ISPIF_INPUT_SEL);
	writel_relaxed(1, ispif + ISPIF_PIX0_CID);
	mb();
	ispif_cmd(ISPIF_PIX0_GO);

	vfe_w(0x07FFFFFF, VFE_CGC_OVERRIDE);
	vfe_w(0, VFE_BUS_WR_SKIP);
	vfe_w(0x82AAA771, VFE_BUS_CFG);
	vfe_w(0x00001000, VFE_BUS_IO_FORMAT);	/* CAMIF raw, 10 bits */
	vfe_w(0x14, VFE_MODULE_CFG);
	vfe_w(0, VFE_CFG);
	vfe_w(0, VFE_CAMIF_EFS);
	vfe_w(cam->h << 16 | cam->w, VFE_CAMIF_FRAME);
	vfe_w(cam->w - 1, VFE_CAMIF_PIXELS);
	vfe_w(cam->h - 1, VFE_CAMIF_LINES);
	vfe_w(0xFFFFFFFF, VFE_CAMIF_SKIP);
	vfe_w(0, VFE_CAMIF_IRQ_SUB);
	vfe_w(0, VFE_CAMIF_EPOCH);
	vfe_w(0x80, VFE_CAMIF_CFG);		/* raw output on */
	vfe_w(0, VFE_IRQ_COMP_MASK);
	vfe_w(0x00000003, VFE_PIXEL_IF_CFG);
	vfe_w(0x30000000, VFE_RDI1_CFG);
	vfe_w(0x60000000, VFE_RDI2_CFG);
	vfe_w(0x80000000, VFE_AXI_CFG);
	vfe_w((vfe_r(VFE_XBAR_CFG_0) & ~0xFF) | 0x60, VFE_XBAR_CFG_0);
	vfe_w(0, VFE_WM0_CFG);
	vfe_w((u32)a0, VFE_WM0_PING);
	vfe_w((u32)a1, VFE_WM0_PONG);
	vfe_w(0x217, VFE_WM0_UB);
	vfe_w((DIV_ROUND_UP(cam->w, 12) - 1) << 16 | (cam->h - 1), VFE_WM0_IMAGE_SIZE);
	vfe_w((frame_stride() / 8) << 16 | (cam->h - 1) << 4 | 1, VFE_WM0_BUF_CFG);
	vfe_w(1, VFE_BUS_PM_1);
	vfe_w(1, VFE_BUS_PM_0);
	vfe_irq_clear();
	/* polled: the interrupt line is never requested, the masks only let the status bits show */
	vfe_w(S0_WM0_DONE | S0_CAMIF_SOF | S0_REG_UPDATE, VFE_IRQ_MASK_0);
	vfe_w(S1_RESET_ACK | S1_BAD, VFE_IRQ_MASK_1);
	mb();
	vfe_w(1, VFE_BUS_CMD);
	vfe_w(1, VFE_WM0_CFG);
	vfe_w(0xF, VFE_REG_UPDATE);
	vfe_w(1, VFE_CAMIF_CMD);
	mb();
	return 0;
}

/* true: the VFE has let go of memory */
static bool rx_stop(void)
{
	bool halted = false;
	int i;

	if (cam_ready(BLK_ISPIF, cam->csi)) {
		ispif_cmd(ISPIF_PIX0_HALT);
		for (i = 0; i < 50; i++) {
			if ((readl_relaxed(ispif + ISPIF_PIX0_STATUS) & 0xF) == 0xF)
				break;
			usleep_range(1000, 1100);
		}
	}
	if (cam_ready(BLK_VFE, 0)) {
		vfe_w(0, VFE_WM0_CFG);
		vfe_w(6, VFE_CAMIF_CMD);
		vfe_w(0xF, VFE_REG_UPDATE);
		mb();
		vfe_w(1, VFE_AXI_CMD);
		mb();
		for (i = 0; i < 500 && !halted; i++) {
			udelay(100);
			halted = vfe_r(VFE_AXI_STATUS) & BIT(0);
		}
		vfe_w(0, VFE_AXI_CMD);
		if (!vfe_reset(0x3EF)) {
			note("VFE reset at the stop not acknowledged");
			halted = false;
		}
	}
	if (cam_ready(BLK_PHY, cam->csi)) {
		phy_reset();
		writel_relaxed(0, phy[cam->csi] + 0x144);
		mb();
	}
	if (cam_ready(BLK_CSID, cam->csi))
		csid_reset();
	note("receiver stopped, bus %s", halted ? "halt acknowledged" : "HALT NOT ACKNOWLEDGED");
	return halted;
}

/* ---- a frame ------------------------------------------------------------------------------ */

#define FRAMES_SKIP	4
#define FRAME_FILL	0xA5

static void *frame;		/* vmalloc copy of the last one */
static size_t frame_len;
static bool frame_ok;

/* Waits for frames in ping/pong; the slot (0, 1) of a good one, or an error */
static int wait_frame(u32 frame_us)
{
	ktime_t end = ktime_add_ms(ktime_get(), 1000 + (FRAMES_SKIP + 4) * frame_us / 1000);
	u32 s0, s1, seen0 = 0, seen1 = 0, ispif_seen = 0;
	int done = 0, bad = 0, slot = -ETIMEDOUT;
	bool frame_bad = false;

	while (ktime_before(ktime_get(), end)) {
		usleep_range(300, 500);
		s0 = vfe_r(VFE_IRQ_STATUS_0);
		s1 = vfe_r(VFE_IRQ_STATUS_1);
		ispif_seen |= readl_relaxed(ispif + ISPIF_IRQ_STATUS);
		if (!s0 && !s1)
			continue;
		vfe_w(s0, VFE_IRQ_CLEAR_0);
		vfe_w(s1, VFE_IRQ_CLEAR_1);
		vfe_w(1, VFE_IRQ_CMD);
		mb();
		seen0 |= s0;
		seen1 |= s1;
		if (s1 & S1_BAD) {
			bad++;
			frame_bad = true;
		}
		if (!(s0 & S0_WM0_DONE))
			continue;
		done++;
		if (done > FRAMES_SKIP && !frame_bad) {
			slot = (vfe_r(VFE_PINGPONG) & BIT(0)) ? 0 : 1;
			break;
		}
		frame_bad = false;
	}
	note("%d frames written, %d polls with errors; VFE status seen 0x%08x 0x%08x, ISPIF 0x%08x, CAMIF 0x%08x",
	     done, bad, seen0, seen1, ispif_seen, vfe_r(VFE_CAMIF_STATUS));
	return slot;
}

static int grab(bool bars, u32 lines, u32 gain, int focus)
{
	u32 frame_us = max_t(u32, cam->frame_lines, lines + 25) * cam->line_ns / 1000;
	size_t size = PAGE_ALIGN(frame_size()), i, left = 0;
	bool released = true;
	dma_addr_t dma;
	int rc, slot;
	u8 *buf;

	frame_ok = false;
	if (!frame)
		frame = vmalloc(FRAME_SIZE_MAX);
	/* two frames, and room after each for a line count that is off */
	buf = dma_alloc_coherent(&cam_pdev->dev, 2 * size + SZ_64K, &dma, GFP_KERNEL);
	if (!frame || !buf) {
		note("no memory for a frame");
		rc = -ENOMEM;
		goto free;
	}
	memset(buf, FRAME_FILL, 2 * size + SZ_64K);
	rc = sensor_power_on();
	if (rc)
		goto free;
	if (lines)
		note("exposure %u lines (%u us), gain %u/256", lines, lines * cam->line_ns / 1000, gain);
	rc = sensor_id();
	rc = rc ?: sensor_init();
	rc = rc ?: sensor_mode(bars, lines, gain, focus);
	if (rc)
		goto power;
	rc = fe_on();
	if (rc)
		goto power;
	released = false;
	rc = rx_start(dma, dma + size);
	if (!rc) {
		usleep_range(1000, 1100);
		rc = SENSOR_TABLE(stream_on);
	}
	slot = rc ? rc : wait_frame(frame_us);
	SENSOR_TABLE(stream_off);
	fsleep(1000 + frame_us);	/* the frame in progress ends */
	released = rx_stop();
	fe_off();
	if (slot >= 0) {
		frame_len = frame_size();
		memcpy(frame, buf + slot * size, frame_len);
		for (i = 0; i < frame_len; i++)
			left += ((u8 *)frame)[i] == FRAME_FILL;
		frame_ok = true;
		note("frame: %ux%u, stride %u, %u bytes, %zu of them still the fill value",
		     cam->w, cam->h, frame_stride(), frame_size(), left);
	} else {
		rc = slot;
		note("no frame (%d)", rc);
	}
power:
	if (sensor_power_off() && !rc)
		rc = -EIO;
free:
	if (buf && released)
		dma_free_coherent(&cam_pdev->dev, 2 * size + SZ_64K, buf, dma);
	else if (buf)
		note("the frame memory is kept: the VFE may still write to it");
	return rc;
}

/* ---- debugfs --------------------------------------------------------------------------------- */

/* ---- live: the camera keeps running while the file is open --------------------------------- */

static struct {
	bool open;		/* one user at a time; "ctl" waits for it to close */
	const struct cam *cam;	/* powered and set up; NULL: off */
	bool running;		/* the receiver writes frames */
	bool lost;		/* a stop was not acknowledged: the VFE may still write */
	int focus;
	int skip;		/* frames still to drop */
	u32 lines;
	void *cookie;		/* of the DMA memory: two slots */
	dma_addr_t dma;
	void *buf;		/* the same memory, mapped cached: reading is much faster */
} live;

#define LIVE_SLOT	(PAGE_ALIGN(FRAME_SIZE_MAX) + SZ_64K)

#define LIVE_ATTRS	DMA_ATTR_NO_KERNEL_MAPPING

static void live_free(void)
{
	vunmap(live.buf);
	live.buf = NULL;
	if (live.cookie)
		dma_free_attrs(&cam_pdev->dev, 2 * LIVE_SLOT, live.cookie, live.dma, LIVE_ATTRS);
	live.cookie = NULL;
}

/* CMA is high memory here, which dma_alloc_noncoherent() does not take */
static int live_alloc(void)
{
	unsigned int i, n = 2 * LIVE_SLOT / PAGE_SIZE;
	struct page **pages;

	live.cookie = dma_alloc_attrs(&cam_pdev->dev, 2 * LIVE_SLOT, &live.dma, GFP_KERNEL, LIVE_ATTRS);
	pages = kvmalloc_array(n, sizeof(*pages), GFP_KERNEL);
	if (live.cookie && pages) {
		for (i = 0; i < n; i++)		/* no IOMMU: the bus address is the physical one */
			pages[i] = pfn_to_page(PHYS_PFN(live.dma) + i);
		live.buf = vmap(pages, n, VM_MAP, PAGE_KERNEL);
	}
	kvfree(pages);
	if (live.buf)
		return 0;
	live_free();
	return -ENOMEM;
}

static u32 live_frame_us(void)
{
	return max_t(u32, cam->frame_lines, live.lines + 25) * cam->line_ns / 1000;
}

static void live_stop(void)
{
	if (!live.running)
		return;
	SENSOR_TABLE(stream_off);
	fsleep(1000 + live_frame_us());
	live.lost |= !rx_stop();
	fe_off();
	live.running = false;
}

static void live_off(void)
{
	if (!live.cam)
		return;
	cam = live.cam;
	live_stop();
	sensor_power_off();
	live.cam = NULL;
}

static int live_start(const struct cam *c, u32 lines, u32 gain, int focus)
{
	int rc = 0;

	if (live.lost)
		return -EIO;
	if (live.cam) {
		cam = live.cam;
		live_stop();
		if (live.lost)
			return -EIO;
		if (c->rear != cam->rear)
			live_off();
	}
	cam = c;
	if (!live.cam) {
		rc = sensor_power_on();
		if (rc)
			return rc;
		live.cam = c;
		live.focus = -1;
		rc = sensor_id();
		rc = rc ?: sensor_init();
	}
	live.cam = c;
	live.lines = lines;
	rc = rc ?: sensor_mode(false, lines, gain, focus == live.focus ? -1 : focus);
	if (focus >= 0)
		live.focus = focus;
	rc = rc ?: fe_on();
	if (rc)
		goto off;
	live.running = true;
	live.skip = 1;
	rc = rx_start(live.dma, live.dma + LIVE_SLOT);
	if (!rc) {
		usleep_range(1000, 1100);
		rc = SENSOR_TABLE(stream_on);
	}
	if (!rc)
		return 0;
off:
	live_off();
	return rc;
}

static int live_set(u32 lines, u32 gain, int focus)
{
	int rc;

	if (!live.running)
		return -ENODATA;
	rc = sensor_exposure(lines, gain);
	if (!rc)
		live.lines = lines;
	if (!rc && cam->rear && focus >= 0 && focus != live.focus) {
		rc = sensor_focus(focus);
		live.focus = focus;
	}
	return rc;
}

/* A frame ended since the last call?  1: yes, 0: no, negative: yes, but a bad one */
static int live_poll(void)
{
	u32 s0 = vfe_r(VFE_IRQ_STATUS_0), s1 = vfe_r(VFE_IRQ_STATUS_1);

	if (!s0 && !s1)
		return 0;
	vfe_w(s0, VFE_IRQ_CLEAR_0);
	vfe_w(s1, VFE_IRQ_CLEAR_1);
	vfe_w(1, VFE_IRQ_CMD);
	mb();
	if (s1 & S1_BAD) {
		live.skip = max(live.skip, 1);	/* the frame it belongs to ends later */
		return s0 & S0_WM0_DONE ? -EIO : 0;
	}
	return !!(s0 & S0_WM0_DONE);
}

/* The newest complete frame, one per call; waits for it */
static ssize_t live_read(struct file *f, char __user *u, size_t len, loff_t *pos)
{
	size_t size;
	ktime_t end;
	ssize_t rc;
	int slot;

	if (mutex_lock_interruptible(&cam_lock))
		return -ERESTARTSYS;
	rc = -ENODATA;
	if (!live.running)
		goto out;
	cam = live.cam;
	size = frame_size();
	rc = -EINVAL;
	if (len < size)
		goto out;
	end = ktime_add_us(ktime_get(), 500000 + 8 * live_frame_us());
	for (;;) {
		rc = -ETIMEDOUT;
		if (ktime_after(ktime_get(), end))
			break;
		rc = -ERESTARTSYS;
		if (signal_pending(current))
			break;
		rc = live_poll();
		if (rc <= 0) {
			usleep_range(500, 800);
			continue;
		}
		if (live.skip) {
			live.skip--;
			continue;
		}
		/* the VFE is on the other slot for the length of a frame */
		slot = (vfe_r(VFE_PINGPONG) & BIT(0)) ? 0 : 1;
		dma_sync_single_range_for_cpu(&cam_pdev->dev, live.dma, slot * LIVE_SLOT, size,
					      DMA_FROM_DEVICE);
		rc = copy_to_user(u, live.buf + slot * LIVE_SLOT, size) ? -EFAULT : size;
		dma_sync_single_range_for_device(&cam_pdev->dev, live.dma, slot * LIVE_SLOT, size,
						 DMA_FROM_DEVICE);
		if (rc < 0 || !(vfe_r(VFE_IRQ_STATUS_0) & S0_WM0_DONE))
			break;
		/* it came round to this slot during the copy: take the next one */
	}
out:
	mutex_unlock(&cam_lock);
	return rc;
}

static ssize_t live_write(struct file *f, const char __user *u, size_t len, loff_t *pos)
{
	char cmd[48] = "", name[12];
	int rc = -EINVAL, focus = -1, i;
	u32 lines, gain;

	if (len >= sizeof(cmd))
		return -EINVAL;
	if (copy_from_user(cmd, u, len))
		return -EFAULT;
	if (mutex_lock_interruptible(&cam_lock))
		return -ERESTARTSYS;
	cam_report_len = 0;
	cam_report[0] = 0;
	if (sscanf(cmd, "start %11s %u %u %d", name, &lines, &gain, &focus) >= 3) {
		for (i = 0; i < ARRAY_SIZE(cams); i++) {
			if (strcmp(name, cams[i].name))
				continue;
			cam = &cams[i];
			if (lines >= 1 && lines <= LINES_MAX && gain_ok(gain) && focus <= 1023)
				rc = live_start(&cams[i], lines, gain, focus);
		}
	} else if (sscanf(cmd, "set %u %u %d", &lines, &gain, &focus) >= 2) {
		if (live.cam)
			cam = live.cam;
		if (lines >= 1 && lines <= LINES_MAX && gain_ok(gain) && focus <= 1023)
			rc = live_set(lines, gain, focus);
	}
	mutex_unlock(&cam_lock);
	return rc ? rc : len;
}

static int live_open(struct inode *inode, struct file *f)
{
	int rc = 0;

	mutex_lock(&cam_lock);
	if (live.open || live.lost) {
		rc = -EBUSY;
	} else {
		rc = live_alloc();
		live.open = !rc;
	}
	mutex_unlock(&cam_lock);
	return rc;
}

static int live_release(struct inode *inode, struct file *f)
{
	mutex_lock(&cam_lock);
	live_off();
	if (live.lost)
		note("the frame memory is kept: the VFE may still write to it");
	else
		live_free();
	live.open = false;
	mutex_unlock(&cam_lock);
	return 0;
}

static ssize_t ctl_write(struct file *f, const char __user *u, size_t len, loff_t *pos)
{
	char cmd[48] = "", verb[8], name[12], bars[8] = "";
	u32 lines = 0, gain = 0;
	int rc = -EINVAL, focus = -1, i, n;

	if (len >= sizeof(cmd))
		return -EINVAL;
	if (copy_from_user(cmd, u, len))
		return -EFAULT;
	strim(cmd);
	mutex_lock(&cam_lock);
	if (live.open) {
		mutex_unlock(&cam_lock);
		return -EBUSY;
	}
	cam_report_len = 0;
	cam_report[0] = 0;
	cam = &cams[0];
	if (!strcmp(cmd, "state")) {
		report_state();
		rc = 0;
		goto out;
	}
	if (sscanf(cmd, "%7s %11s", verb, name) != 2)
		goto out;
	for (i = 0; i < ARRAY_SIZE(cams) && strcmp(name, cams[i].name); i++)
		;
	if (i == ARRAY_SIZE(cams))
		goto out;
	cam = &cams[i];
	n = sscanf(cmd, "%*s %*s %u %u %d", &lines, &gain, &focus);
	if (n <= 0)
		sscanf(cmd, "%*s %*s %7s", bars);
	if (!strcmp(verb, "probe") && n <= 0 && !bars[0]) {
		rc = sensor_power_on();
		if (!rc) {
			rc = sensor_id();
			if (sensor_power_off() && !rc)
				rc = -EIO;
		}
	} else if (!strcmp(verb, "grab")) {
		if (n >= 2 && lines >= 1 && lines <= LINES_MAX && gain_ok(gain) && focus <= 1023)
			rc = grab(false, lines, gain, focus);
		else if (n <= 0 && (!bars[0] || !strcmp(bars, "bars")))
			rc = grab(bars[0], 0, 0, -1);
	}
out:
	mutex_unlock(&cam_lock);
	return rc ? rc : len;
}

static ssize_t report_read(struct file *f, char __user *u, size_t len, loff_t *pos)
{
	ssize_t n;

	mutex_lock(&cam_lock);
	n = simple_read_from_buffer(u, len, pos, cam_report, cam_report_len);
	mutex_unlock(&cam_lock);
	return n;
}

static ssize_t frame_read(struct file *f, char __user *u, size_t len, loff_t *pos)
{
	ssize_t n = -ENODATA;

	mutex_lock(&cam_lock);
	if (frame_ok)
		n = simple_read_from_buffer(u, len, pos, frame, frame_len);
	mutex_unlock(&cam_lock);
	return n;
}

static const struct file_operations ctl_fops = { .owner = THIS_MODULE, .write = ctl_write };
static const struct file_operations report_fops = { .owner = THIS_MODULE, .read = report_read };
static const struct file_operations frame_fops = { .owner = THIS_MODULE, .read = frame_read };
static const struct file_operations live_fops = {
	.owner = THIS_MODULE, .open = live_open, .release = live_release,
	.read = live_read, .write = live_write,
};
static struct dentry *cam_dir;

/* ---- module ------------------------------------------------------------------------------------ */

static struct device *provider(const char *compatible)
{
	struct device_node *np = of_find_compatible_node(NULL, NULL, compatible);
	struct platform_device *pdev = np ? of_find_device_by_node(np) : NULL;

	of_node_put(np);
	return pdev ? &pdev->dev : NULL;
}

static struct device *dev_mmcc, *dev_pmic, *dev_rpm;

static void cam_unmap(void)
{
	void __iomem *m[] = { tlmm, pll8_status, rpm_ram, vfe, ispif, smmu,
			      csid[0], csid[1], phy[0], phy[1] };
	int i;

	for (i = 0; i < ARRAY_SIZE(m); i++)
		if (m[i])
			iounmap(m[i]);
	if (cam_pdev)
		platform_device_unregister(cam_pdev);
	put_device(dev_mmcc);
	put_device(dev_pmic);
	put_device(dev_rpm);
}

static int __init rainier_cam_init(void)
{
	int i, rc = -ENODEV;

	if (!of_machine_is_compatible("blackberry,rainier"))
		return -ENODEV;
	dev_mmcc = provider("qcom,mmcc-msm8960");
	dev_pmic = provider("qcom,pm8921");
	dev_rpm = provider("qcom,rpm-msm8960");
	mmcc = dev_mmcc ? dev_get_regmap(dev_mmcc, NULL) : NULL;
	pmic = dev_pmic ? dev_get_regmap(dev_pmic, NULL) : NULL;
	rpm = dev_rpm ? dev_get_drvdata(dev_rpm) : NULL;
	if (!mmcc || !pmic || !rpm) {
		pr_err("missing: clock controller %d, PMIC %d, RPM %d\n", !mmcc, !pmic, !rpm);
		goto fail;
	}
	rc = -ENOMEM;
	tlmm = ioremap(0x00800000, SZ_16K);
	pll8_status = ioremap(0x00903158, 4);
	rpm_ram = ioremap(0x00108000, SZ_4K);
	vfe = ioremap(0x04500000, SZ_4K);
	ispif = ioremap(0x04800800, SZ_1K);
	smmu = ioremap(0x07900000, SZ_1M);
	for (i = 0; i < 2; i++) {
		csid[i] = ioremap(0x04800000 + SZ_1K * i, SZ_1K);
		phy[i] = ioremap(0x04800C00 + SZ_1K * i, SZ_1K);
	}
	if (!tlmm || !pll8_status || !rpm_ram || !vfe || !ispif || !smmu || !csid[0] || !csid[1] ||
	    !phy[0] || !phy[1])
		goto fail;
	cam_pdev = platform_device_register_simple("rainier-cam", PLATFORM_DEVID_NONE, NULL, 0);
	if (IS_ERR(cam_pdev)) {
		rc = PTR_ERR(cam_pdev);
		cam_pdev = NULL;
		goto fail;
	}
	rc = dma_coerce_mask_and_coherent(&cam_pdev->dev, DMA_BIT_MASK(32));
	if (rc)
		goto fail;
	cam_dir = debugfs_create_dir("rainier_cam", NULL);
	debugfs_create_file("ctl", 0200, cam_dir, NULL, &ctl_fops);
	debugfs_create_file("report", 0400, cam_dir, NULL, &report_fops);
	debugfs_create_file("frame", 0400, cam_dir, NULL, &frame_fops);
	debugfs_create_file("live", 0600, cam_dir, NULL, &live_fops);
	pr_info("ready; nothing is powered until a command\n");
	return 0;
fail:
	cam_unmap();
	return rc;
}

static void __exit rainier_cam_exit(void)
{
	debugfs_remove_recursive(cam_dir);
	cam_unmap();
	vfree(frame);
}

module_init(rainier_cam_init);
module_exit(rainier_cam_exit);
MODULE_DESCRIPTION("BlackBerry Q5 camera bring-up: power, sensor ID, raw frames");
MODULE_LICENSE("GPL");
