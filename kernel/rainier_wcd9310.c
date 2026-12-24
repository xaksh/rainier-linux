// SPDX-License-Identifier: GPL-2.0-only
/*
 * Rainier (BlackBerry Q5 / SQR100-3) internal-audio codec driver: WCD9310
 * (Qualcomm "Tabla") - incremental mainline port, milestone M1.2c-4.
 *
 * The Q5's codec hangs off the MSM8960 SLIMbus manager.  There is no mainline
 * WCD9310 driver (only wcd9335+); the only reference is the ~14,500-line CAF
 * driver from the 3.4-era bb2droid / LineageOS tree, built on the removed
 * legacy snd_soc_codec API with zero regmap.  Rather than migrate that
 * verbatim, this is a clean 7.3.8 driver that
 *
 *   - binds to the WCD9310 as a SLIMbus client (struct slim_driver) using the
 *     enumeration address proven on-boot by M1.2c-1 (Boot #48):
 *     manf 0x0217, prod 0x0060, dev_index 1, instance 0;
 *   - exposes the codec registers through a regmap whose bus folds the CAF
 *     WCD9XXX_REGISTER_START_OFFSET (0x800) into every value-element address,
 *     so codec-relative register names keep working.  M1.2c-2 (Boot #49) proved
 *     a raw slim_readb of value element 0x804 returns chip-id byte 0;
 *   - registers as an ASoC component so the machine driver (M1.2c-5) can bind.
 *
 * The speaker path (M1.2c-7): SLIM RX1 -> RX5 mixer/interpolator -> LINEOUT2,
 * and RX5 inverted through the RX6 DSM mux -> LINEOUT4; the external amplifier
 * sits across the two.  Register values, widget order and events follow CAF
 * wcd9310.c; the control names and levels follow bb2droid's mixer_paths.xml
 * (used on a Q20 with the same codec).  UNKNOWN on the Q5 until heard.
 *
 * Q5 quirks carried from bb2droid: the codec has no regulators and no
 * interrupt (bb2droid patches 0085/0091), so nothing here touches regulators
 * or IRQs.
 *
 * Derived from Qualcomm CAF wcd9xxx / wcd9310 and bb2droid (GPL-2.0-only).
 */

#include <linux/delay.h>
#include <linux/module.h>
#include <linux/device.h>
#include <linux/err.h>
#include <linux/mutex.h>
#include <linux/workqueue.h>
#include <linux/slimbus.h>
#include <linux/regmap.h>
#include <linux/unaligned.h>
#include <linux/rainier-slim.h>
#include <sound/soc.h>
#include <sound/soc-component.h>
#include <sound/soc-dapm.h>
#include <sound/control.h>
#include <sound/pcm.h>
#include <sound/pcm_params.h>
#include <sound/tlv.h>

/*
 * The WCD9310's registers live in the SLIMbus value-element map at
 * WCD9XXX_REGISTER_START_OFFSET + reg (bb2droid's wcd9xxx-core.c).  M1.2c-2
 * read chip-id byte 0 from value element 0x804 = 0x800 + 0x04.
 */
#define RAINIER_WCD_REG_OFFSET		0x800

/* WCD9310 (Tabla) register space: 0x000..0x3FF (TABLA_NUM_REGISTERS 0x400). */
#define RAINIER_WCD_MAX_REGISTER	0x3ff

/* Chip identification, codec-relative (wcd9xxx_registers.h). */
#define WCD9310_CHIP_ID_BYTE_0		0x04
#define WCD9310_CHIP_VERSION		0x08

/* WCD9310 enumeration address on the Q5 SLIMbus (Boot #48 evidence). */
#define WCD9310_MANF_ID			0x0217
#define WCD9310_PROD_CODE		0x0060
#define WCD9310_DEV_INDEX		0x01
#define WCD9310_INSTANCE		0x00

/*
 * The interface device (CAF: slim_ifd / slim_slave), the second logical device
 * on the Tabla chip: dev_index 0 (217:60:0:0, logical address 0x01, Boot #46).
 * It holds the slave ports' REGISTERS only.  The ports themselves belong to
 * the PGD, which is the codec's own device (dev_index 1; CAF
 * wcd9xxx_slim_probe(): wcd9xxx_pgd_la = wcd9xxx->slim->laddr), so CONNECT and
 * DISCONNECT go to the codec's logical address.  Sent to the interface device
 * they are accepted and connect nothing: silence with every step reporting
 * success (2026-12-24).
 */
#define WCD9310_IFD_DEV_INDEX		0x00

/*
 * Speaker-path codec registers (wcd9310_registers.h), codec-relative (the
 * regmap bus folds RAINIER_WCD_REG_OFFSET in).
 */
#define TABLA_A_BIAS_CENTRAL_BG_CTL	0x0101	/* bandgap */
#define TABLA_A_CLK_BUFF_EN1		0x0108	/* clock buffer enable 1 */
#define TABLA_A_CLK_BUFF_EN2		0x0109	/* clock buffer enable 2 */
#define TABLA_A_LDO_H_MODE_1		0x0110	/* LDO_H mode 1 (bit 7 = on) */
#define TABLA_A_RX_COM_BIAS		0x01A2	/* RX common bias (bit 7) */
#define TABLA_A_RX_LINE_1_GAIN		0x01CD	/* LINEOUT1 gain (bit 6 = mute) */
#define TABLA_A_RX_LINE_2_GAIN		0x01D1	/* LINEOUT2 gain */
#define TABLA_A_RX_LINE_3_GAIN		0x01D5	/* LINEOUT3 gain */
#define TABLA_A_RX_LINE_4_GAIN		0x01D9	/* LINEOUT4 gain */
#define TABLA_A_RX_LINE_5_GAIN		0x01DD	/* LINEOUT5 gain */
#define TABLA_A_CDC_CLK_MCLK_CTL	0x030F	/* MCLK control */
#define TABLA_A_QFUSE_CTL		0x0048
#define TABLA_A_CDC_CTL			0x0080	/* digital core reset (bits 0, 1) */
#define TABLA_A_LEAKAGE_CTL		0x0088
#define TABLA_A_RX_COM_OCP_COUNT	0x01A0
#define TABLA_A_RX_LINE_CNP_EN		0x01CA	/* LINEOUT PA enables, bit n-1 */
#define TABLA_A_RX_LINE_2_DAC_CTL	0x01D3
#define TABLA_A_RX_LINE_4_DAC_CTL	0x01DB
#define TABLA_A_CDC_RX1_B5_CTL		0x02B4	/* RXn: + 8 * (n - 1) */
#define TABLA_A_CDC_RX1_B6_CTL		0x02B5	/* RXn: + 8 * (n - 1) */
#define TABLA_A_CDC_RX5_B5_CTL		0x02D4	/* bits 7:5 = sample rate */
#define TABLA_A_CDC_RX6_B6_CTL		0x02DD	/* bit 4 = DSM_INV */
#define TABLA_A_CDC_RX5_VOL_CTL_B2_CTL	0x02D7	/* RX5 digital gain, s8 dB */
#define TABLA_A_CDC_CLK_RX_RESET_CTL	0x0301
#define TABLA_A_CDC_CLK_RX_B1_CTL	0x030D	/* interpolator clocks, bit n-1 */
#define TABLA_A_CDC_CONN_RX5_B1_CTL	0x038B
#define TABLA_A_CDC_CONN_RX_SB_B1_CTL	0x03AE
#define TABLA_A_CDC_CONN_RX_SB_B2_CTL	0x03AF
#define TABLA_A_CDC_CONN_CLSG_CTL	0x03B0

/*
 * SLIMbus RX slave-port geometry (wcd9xxx-slimslave.h, Tabla): the DSP
 * requires channel numbers 128..255; the RX slave ports are 138..144 (7 of
 * them) behind slave port ids 10..16, and the PGD's slave-port registers
 * live at the 0x800 value-element offset like the codec's.
 */
#define RAINIER_WCD_BASE_CH_NUM		128
#define RAINIER_WCD_RX_PORT_OFFSET	10	/* TABLA_SB_PGD_OFFSET_OF_RX_SLAVE_DEV_PORTS */
#define RAINIER_WCD_NUM_RX_PORTS	7
#define RAINIER_WCD_RX_PORT_REG_BASE	(0x180 + RAINIER_WCD_RX_PORT_OFFSET * 4)
#define RAINIER_WCD_PORT_RX_CFG_BASE	(0x040 + RAINIER_WCD_RX_PORT_OFFSET)
#define RAINIER_WCD_SLAVE_PORT_WM	(2 << 1)	/* SLAVE_PORT_WATER_MARK_VALUE << SHIFT */
#define RAINIER_WCD_SLAVE_PORT_EN	1
/* TABLA_SLIM_PGD_PORT_INT_SOURCE0 + port: 1 overflow, 2 underflow, 4 closed */
#define RAINIER_WCD_PORT_INT_EN		(0x30 + RAINIER_WCD_RX_PORT_OFFSET / 8)
#define RAINIER_WCD_PORT_INT_CLR	(0x38 + RAINIER_WCD_RX_PORT_OFFSET / 8)
#define RAINIER_WCD_PORT_INT_BIT	(1 << (RAINIER_WCD_RX_PORT_OFFSET % 8))
#define RAINIER_WCD_PORT_INT_SOURCE	(0x60 + RAINIER_WCD_RX_PORT_OFFSET)

/* the speaker MCLK rate (msm8960.c TABLA_EXT_CLK_RATE) */
#define RAINIER_WCD_MCLK_HZ		12288000

struct rainier_wcd_dai_ch {
	unsigned int ch_num[8];	/* the SLIMbus channel numbers (138..144) */
	int	ch_tot;
	int	ch_act;
	u16	ch_h[8];	/* the channel handles */
	u32	sph[8];	/* the slave-port handles */
	u16	grph;
	u32	rate;
	bool	allocated;	/* the channel + port handles are looked up */
	bool	up;		/* channels defined, connected and active */
};

struct rainier_wcd9310 {
	struct slim_device *sdev;
	struct regmap *regmap;
	struct delayed_work diag;	/* wcd_diag_work() */
	struct slim_device *ifd;	/* the interface device: the ports' registers */
	bool	ifd_valid;

	/* the speaker audio path state (tabla_priv fields the port keeps) */
	bool	mclk_enabled;
	bool	clock_active;
	int	bandgap_type;		/* 0 = off, 1 = audio mode */
	int	rx_bias_count;
	int	ldo_h_count;
	struct rainier_wcd_dai_ch rx;	/* the tabla_rx1 (AIF1_PB) channels */
};

/*
 * regmap bus over SLIMbus.  Mirrors drivers/base/regmap/regmap-slimbus.c but
 * folds RAINIER_WCD_REG_OFFSET into the value-element address so the regmap
 * registers stay codec-relative.  The regmap core hands us the register in the
 * first reg_bits/8 (two) bytes of the buffer, little-endian.
 */
static int rainier_wcd_read(void *context, const void *reg, size_t reg_size,
			    void *val, size_t val_size)
{
	struct slim_device *sdev = context;
	u16 r = get_unaligned_le16(reg);

	return slim_read(sdev, RAINIER_WCD_REG_OFFSET + r, val_size, val);
}

static int rainier_wcd_write(void *context, const void *data, size_t count)
{
	struct slim_device *sdev = context;
	u16 r = get_unaligned_le16(data);

	return slim_write(sdev, RAINIER_WCD_REG_OFFSET + r, count - 2,
			  (u8 *)data + 2);
}

static const struct regmap_bus rainier_wcd_bus = {
	.read = rainier_wcd_read,
	.write = rainier_wcd_write,
	.reg_format_endian_default = REGMAP_ENDIAN_LITTLE,
	.val_format_endian_default = REGMAP_ENDIAN_LITTLE,
};

static const struct regmap_config rainier_wcd_regmap_config = {
	.reg_bits = 16,
	.val_bits = 8,
	.max_register = RAINIER_WCD_MAX_REGISTER,
	/*
	 * No register cache for this milestone: every access goes to the codec,
	 * which keeps the chip-id probe honest and sidesteps cache-coherency
	 * questions until DAPM/controls land.
	 */
	.cache_type = REGCACHE_NONE,
};

/* ---- the speaker audio path (M1.2c-5c), ported from CAF wcd9310.c ---------- */

/* the codec state behind a component (component->dev == &sl->dev, whose
 * drvdata the probe set with slim_set_devicedata) */
static struct rainier_wcd9310 *wcd_of(struct snd_soc_component *c)
{
	return dev_get_drvdata(c->dev);
}

/* the codec state behind a DAPM widget (7.3.8 widgets carry no component;
 * the dapm context maps back to it) */
static struct rainier_wcd9310 *wcd_of_widget(struct snd_soc_dapm_widget *w)
{
	return wcd_of(snd_soc_dapm_to_component(w->dapm));
}

int tabla_mclk_enable(struct snd_soc_component *component, int on, bool force);

static int wcd_update_bits(struct rainier_wcd9310 *wcd, unsigned int reg,
			   unsigned int mask, unsigned int val)
{
	return regmap_update_bits(wcd->regmap, reg, mask, val);
}

/*
 * Bandgap + clock block (tabla_codec_enable_audio_mode_bandgap /
 * enable_bandgap / disable_clock_block / enable_clock_block).  The speaker
 * MCLK path is: disable the clock block, bring the bandgap up in audio mode,
 * switch the clock block to the external MCLK.
 */
static void wcd_enable_audio_mode_bandgap(struct rainier_wcd9310 *wcd)
{
	wcd_update_bits(wcd, TABLA_A_BIAS_CENTRAL_BG_CTL, 0x80, 0x80);
	wcd_update_bits(wcd, TABLA_A_BIAS_CENTRAL_BG_CTL, 0x04, 0x04);
	wcd_update_bits(wcd, TABLA_A_BIAS_CENTRAL_BG_CTL, 0x01, 0x01);
	usleep_range(1000, 1000);
	wcd_update_bits(wcd, TABLA_A_BIAS_CENTRAL_BG_CTL, 0x80, 0x00);
}

static void wcd_enable_bandgap(struct rainier_wcd9310 *wcd, int choice)
{
	if (wcd->bandgap_type == choice)
		return;
	if (wcd->bandgap_type == 0 && choice == 1)
		wcd_enable_audio_mode_bandgap(wcd);
	else if (choice == 0)
		regmap_write(wcd->regmap, TABLA_A_BIAS_CENTRAL_BG_CTL, 0x50);
	wcd->bandgap_type = choice;
}

static void wcd_disable_clock_block(struct rainier_wcd9310 *wcd)
{
	wcd_update_bits(wcd, TABLA_A_CLK_BUFF_EN2, 0x04, 0x00);
	usleep_range(50, 50);
	wcd_update_bits(wcd, TABLA_A_CLK_BUFF_EN2, 0x02, 0x02);
	wcd_update_bits(wcd, TABLA_A_CLK_BUFF_EN1, 0x05, 0x00);
	usleep_range(50, 50);
	wcd->clock_active = false;
}

static int wcd_enable_clock_block(struct rainier_wcd9310 *wcd)
{
	/* switch to MCLK (config_mode 0, no polling on the Q5) */
	wcd_update_bits(wcd, TABLA_A_CLK_BUFF_EN1, 0x08, 0x00);
	wcd_update_bits(wcd, TABLA_A_CLK_BUFF_EN1, 0x01, 0x01);
	wcd_update_bits(wcd, TABLA_A_CLK_BUFF_EN2, 0x02, 0x00);
	wcd_update_bits(wcd, TABLA_A_CLK_BUFF_EN2, 0x04, 0x04);
	wcd_update_bits(wcd, TABLA_A_CDC_CLK_MCLK_CTL, 0x01, 0x01);
	usleep_range(50, 50);
	wcd->clock_active = true;
	return 0;
}

static void wcd_enable_rx_bias(struct rainier_wcd9310 *wcd, int enable)
{
	if (enable) {
		wcd->rx_bias_count++;
		if (wcd->rx_bias_count == 1)
			wcd_update_bits(wcd, TABLA_A_RX_COM_BIAS, 0x80, 0x80);
	} else {
		wcd->rx_bias_count--;
		if (wcd->rx_bias_count <= 0) {
			wcd->rx_bias_count = 0;
			wcd_update_bits(wcd, TABLA_A_RX_COM_BIAS, 0x80, 0x00);
		}
	}
}

static void wcd_enable_ldo_h(struct rainier_wcd9310 *wcd, int enable)
{
	if (enable) {
		wcd->ldo_h_count++;
		if (wcd->ldo_h_count == 1)
			wcd_update_bits(wcd, TABLA_A_LDO_H_MODE_1, 0x80, 0x80);
	} else {
		if (wcd->ldo_h_count > 0 && --wcd->ldo_h_count == 0)
			wcd_update_bits(wcd, TABLA_A_LDO_H_MODE_1, 0x80, 0x00);
	}
}

/*
 * tabla_mclk_enable (wcd9310.c): the machine driver's MCLK supply event
 * calls this.  On: disable the clock block, bandgap up in audio mode, clock
 * block switched to the external 12.288 MHz MCLK.  Off: the reverse.  The
 * osr_clk itself is the LPASS branch clock (rainier_q6_dai's provider); this
 * only programs the codec side.
 */
int tabla_mclk_enable(struct snd_soc_component *component, int on, bool force)
{
	struct rainier_wcd9310 *wcd = wcd_of(component);

	(void)force;
	if (!wcd)
		return -ENODEV;

	if (on) {
		if (wcd->mclk_enabled)
			return 0;
		wcd->mclk_enabled = true;
		wcd_disable_clock_block(wcd);
		wcd_enable_bandgap(wcd, 1);
		wcd_enable_clock_block(wcd);
		dev_info(&wcd->sdev->dev, "codec MCLK on (12.288 MHz)\n");
	} else {
		if (!wcd->mclk_enabled)
			return -EINVAL;
		wcd->mclk_enabled = false;
		wcd_disable_clock_block(wcd);
		wcd_enable_bandgap(wcd, 0);
		dev_info(&wcd->sdev->dev, "codec MCLK off\n");
	}
	return 0;
}

/* ---- DAPM widget events ---- */

/*
 * One line with the speaker path's registers as the codec holds them, once the
 * last PA of the path is up: it tells a silent boot's cause (reset, clock,
 * route, gain or PA) without another boot.
 */
static void wcd_log_path(struct rainier_wcd9310 *wcd)
{
	static const struct {
		const char *name;
		u16 reg;
	} r[] = {
		{ "cdc_ctl", TABLA_A_CDC_CTL },
		{ "bg", TABLA_A_BIAS_CENTRAL_BG_CTL },
		{ "clk1", TABLA_A_CLK_BUFF_EN1 },
		{ "clk2", TABLA_A_CLK_BUFF_EN2 },
		{ "mclk", TABLA_A_CDC_CLK_MCLK_CTL },
		{ "bias", TABLA_A_RX_COM_BIAS },
		{ "inp", TABLA_A_CDC_CONN_RX5_B1_CTL },
		{ "rxclk", TABLA_A_CDC_CLK_RX_B1_CTL },
		{ "fs", TABLA_A_CDC_RX5_B5_CTL },
		{ "vol", TABLA_A_CDC_RX5_VOL_CTL_B2_CTL },
		{ "dsm", TABLA_A_CDC_RX6_B6_CTL },
		{ "dac2", TABLA_A_RX_LINE_2_DAC_CTL },
		{ "dac4", TABLA_A_RX_LINE_4_DAC_CTL },
		{ "gain2", TABLA_A_RX_LINE_2_GAIN },
		{ "gain4", TABLA_A_RX_LINE_4_GAIN },
		{ "pa", TABLA_A_RX_LINE_CNP_EN },
	};
	char line[256];
	unsigned int val;
	int i, n = 0;

	for (i = 0; i < ARRAY_SIZE(r); i++) {
		if (regmap_read(wcd->regmap, r[i].reg, &val))
			n += scnprintf(line + n, sizeof(line) - n, " %s=??",
				       r[i].name);
		else
			n += scnprintf(line + n, sizeof(line) - n, " %s=%02x",
				       r[i].name, val);
	}
	dev_info(&wcd->sdev->dev, "speaker path up:%s\n", line);
}

/* the LINEOUT widgets: bit 6 of the RX LINE gain register is the mute. */
static int wcd_lineout_event(struct snd_soc_dapm_widget *w,
			     struct snd_kcontrol *kcontrol, int event)
{
	struct rainier_wcd9310 *wcd = wcd_of_widget(w);
	unsigned int reg;

	switch (w->shift) {
	case 0: reg = TABLA_A_RX_LINE_1_GAIN; break;
	case 1: reg = TABLA_A_RX_LINE_2_GAIN; break;
	case 2: reg = TABLA_A_RX_LINE_3_GAIN; break;
	case 3: reg = TABLA_A_RX_LINE_4_GAIN; break;
	case 4: reg = TABLA_A_RX_LINE_5_GAIN; break;
	default:
		return -EINVAL;
	}

	switch (event) {
	case SND_SOC_DAPM_PRE_PMU:
		wcd_update_bits(wcd, reg, 0x40, 0x40);
		break;
	case SND_SOC_DAPM_POST_PMU:
		usleep_range(16, 16);
		if (w->shift == 3)
			wcd_log_path(wcd);
		break;
	case SND_SOC_DAPM_PRE_PMD:
		/* the clocks still run here: an overflow now is a real one, one
		 * that first shows at the port's close is only the clocks' stop */
		if (w->shift == 3)
			dev_info(&wcd->sdev->dev,
				 "SLIMbus RX port status at the stream's end: %d\n",
				 slim_readb(wcd->ifd, RAINIER_WCD_REG_OFFSET +
					    RAINIER_WCD_PORT_INT_SOURCE));
		break;
	case SND_SOC_DAPM_POST_PMD:
		wcd_update_bits(wcd, reg, 0x40, 0x00);
		break;
	}
	return 0;
}

/* tabla_lineout_dac_event: bit 6 of the DAC's own register around its use. */
static int wcd_lineout_dac_event(struct snd_soc_dapm_widget *w,
				 struct snd_kcontrol *kcontrol, int event)
{
	struct rainier_wcd9310 *wcd = wcd_of_widget(w);

	switch (event) {
	case SND_SOC_DAPM_PRE_PMU:
		return wcd_update_bits(wcd, w->reg, 0x40, 0x40);
	case SND_SOC_DAPM_POST_PMD:
		return wcd_update_bits(wcd, w->reg, 0x40, 0x00);
	}
	return 0;
}

/*
 * tabla_codec_reset_interpolator: pulse the interpolator's reset before its
 * clock goes on; write RX5's digital gain again once it runs (the gain only
 * takes effect with the interpolator on).
 */
static int wcd_interpolator_event(struct snd_soc_dapm_widget *w,
				  struct snd_kcontrol *kcontrol, int event)
{
	struct rainier_wcd9310 *wcd = wcd_of_widget(w);
	unsigned int bit = 1 << w->shift, val;
	int rc;

	switch (event) {
	case SND_SOC_DAPM_PRE_PMU:
		rc = wcd_update_bits(wcd, TABLA_A_CDC_CLK_RX_RESET_CTL, bit, bit);
		if (!rc)
			rc = wcd_update_bits(wcd, TABLA_A_CDC_CLK_RX_RESET_CTL,
					     bit, 0);
		return rc;
	case SND_SOC_DAPM_POST_PMU:
		rc = regmap_read(wcd->regmap, TABLA_A_CDC_RX5_VOL_CTL_B2_CTL, &val);
		if (!rc)
			rc = regmap_write(wcd->regmap,
					  TABLA_A_CDC_RX5_VOL_CTL_B2_CTL, val);
		return rc;
	}
	return 0;
}

static int wcd_rx_bias_event(struct snd_soc_dapm_widget *w,
			     struct snd_kcontrol *kcontrol, int event)
{
	struct rainier_wcd9310 *wcd = wcd_of_widget(w);

	switch (event) {
	case SND_SOC_DAPM_PRE_PMU:
		wcd_enable_rx_bias(wcd, 1);
		break;
	case SND_SOC_DAPM_POST_PMD:
		wcd_enable_rx_bias(wcd, 0);
		break;
	}
	return 0;
}

static int wcd_ldo_h_event(struct snd_soc_dapm_widget *w,
			   struct snd_kcontrol *kcontrol, int event)
{
	struct rainier_wcd9310 *wcd = wcd_of_widget(w);

	switch (event) {
	case SND_SOC_DAPM_PRE_PMU:
		wcd_enable_ldo_h(wcd, 1);
		usleep_range(1000, 1000);
		break;
	case SND_SOC_DAPM_POST_PMD:
		wcd_enable_ldo_h(wcd, 0);
		usleep_range(1000, 1000);
		break;
	}
	return 0;
}

/*
 * The SLIMbus RX port setup (wcd9xxx-slimslave.c's cfg_slim_sch_rx /
 * close_slim_sch_rx), on the channel API rainier_slim_ctrl exports
 * (<linux/rainier-slim.h>).  The codec's RX slave ports are its own; the
 * DSP (the satellite) is the source.  Define the channels, connect the codec's
 * sink ports, activate - the reconfiguration sequence puts the schedule on
 * the bus.
 *
 * This path only runs when a stream opens, so it does not gate the card's
 * registration.
 */
static u32 wcd_rx_sph(u8 pgd_la, int slave_port_id)
{
	return RAINIER_SLIM_PORT_HDL(pgd_la, RAINIER_SLIM_SINK, slave_port_id);
}

static int wcd_ifd_lookup(struct rainier_wcd9310 *wcd)
{
	struct slim_eaddr ifd_eaddr = {
		.instance = 0,
		.dev_index = WCD9310_IFD_DEV_INDEX,
		.prod_code = WCD9310_PROD_CODE,
		.manf_id = WCD9310_MANF_ID,
	};
	struct slim_device *sdev;

	if (wcd->ifd_valid)
		return 0;

	sdev = slim_get_device(wcd->sdev->ctrl, &ifd_eaddr);
	if (IS_ERR_OR_NULL(sdev)) {
		dev_warn(&wcd->sdev->dev,
			 "interface device (%x:%x:%x:%x) not on the bus - the RX slave ports have no owner\n",
			 ifd_eaddr.manf_id, ifd_eaddr.prod_code,
			 ifd_eaddr.dev_index, ifd_eaddr.instance);
		return -ENODEV;
	}
	if (!sdev->is_laddr_valid) {
		dev_warn(&wcd->sdev->dev,
			 "interface device (%x:%x:%x:%x) is on the bus but has no logical address yet\n",
			 ifd_eaddr.manf_id, ifd_eaddr.prod_code,
			 ifd_eaddr.dev_index, ifd_eaddr.instance);
		put_device(&sdev->dev);
		return -ENODEV;
	}
	wcd->ifd = sdev;
	wcd->ifd_valid = true;
	dev_info(&wcd->sdev->dev,
		 "RX slave ports on the codec at logical address 0x%02x, their registers on the interface device at 0x%02x\n",
		 wcd->sdev->laddr, sdev->laddr);
	return 0;
}

/* Write one slave-port register (the 3.4 wcd9xxx_interface_reg_write:
 * a value-element write to the interface device at the same 0x800 offset). */
static int wcd_ifd_write(struct rainier_wcd9310 *wcd, unsigned int reg, u8 val)
{
	return slim_write(wcd->ifd, RAINIER_WCD_REG_OFFSET + reg, 1, &val);
}

/* Allocate the RX channel handles + slave-port handles once (the 3.4
 * wcd9xxx_alloc_slim_sh_ch_rx). */
static int wcd_alloc_rx_ch(struct rainier_wcd9310 *wcd)
{
	struct rainier_wcd_dai_ch *rx = &wcd->rx;
	int i, ret;

	if (rx->allocated)
		return 0;

	ret = wcd_ifd_lookup(wcd);
	if (ret)
		return ret;

	for (i = 0; i < RAINIER_WCD_NUM_RX_PORTS; i++) {
		int slave_port_id = i + RAINIER_WCD_RX_PORT_OFFSET;

		rx->ch_num[i] = slave_port_id + RAINIER_WCD_BASE_CH_NUM;
		rx->sph[i] = wcd_rx_sph(wcd->sdev->laddr, slave_port_id);
		ret = rainier_slim_query_ch(rx->ch_num[i], &rx->ch_h[i]);
		if (ret) {
			dev_err(&wcd->sdev->dev,
				"slim_query_ch %d failed %d\n",
				rx->ch_num[i], ret);
			while (--i >= 0)
				rainier_slim_dealloc_ch(rx->ch_h[i]);
			return ret;
		}
	}
	rx->allocated = true;
	return 0;
}

/*
 * wcd9xxx_close_slim_sch_rx + wcd9xxx_disconnect_port: take the channel group
 * off the bus, then disconnect the ports.  Without the REMOVE the channel
 * stays active and the next stream's slim_define_ch() is refused (-EISCONN).
 * The channel handles stay allocated for the next stream, as in CAF.
 */
static int wcd_close_slim_sch_rx(struct rainier_wcd9310 *wcd,
				 unsigned int *ch_num, unsigned int ch_cnt)
{
	struct rainier_wcd_dai_ch *rx = &wcd->rx;
	u32 ph[RAINIER_WCD_NUM_RX_PORTS];
	int i, idx, n = 0, ret, rc;

	cancel_delayed_work_sync(&wcd->diag);

	/* did the port get its samples?  (the codec's interrupt is not wired,
	 * so ask before the channel goes) */
	rc = slim_readb(wcd->ifd, RAINIER_WCD_REG_OFFSET +
			RAINIER_WCD_PORT_INT_SOURCE);
	dev_info(&wcd->sdev->dev,
		 "SLIMbus RX port status: %d (1 overflow, 2 underflow, 4 closed)\n",
		 rc);

	ret = rainier_slim_control_ch(rx->grph, RAINIER_SLIM_CH_REMOVE, true);
	if (ret)
		dev_err(&wcd->sdev->dev, "slim_control_ch remove failed %d\n",
			ret);

	for (i = 0; i < ch_cnt; i++) {
		idx = ch_num[i] - RAINIER_WCD_BASE_CH_NUM -
		      RAINIER_WCD_RX_PORT_OFFSET;
		if (idx >= 0 && idx < RAINIER_WCD_NUM_RX_PORTS)
			ph[n++] = rx->sph[idx];
	}
	if (n) {
		rc = rainier_slim_disconnect_ports(ph, n);
		if (rc)
			dev_warn(&wcd->sdev->dev,
				 "disconnect RX ports failed %d\n", rc);
	}
	rx->up = false;
	dev_info(&wcd->sdev->dev, "SLIMbus RX: channels removed: %d\n", ret);
	return ret;
}

/*
 * Two seconds into a stream, log what tells a silent speaker's cause: whether
 * the port still overflows (the codec does not take the samples) once the path
 * runs, the codec's registers from the port to the PAs, and the amplifier pin
 * as it reads back.
 */
static void wcd_diag_work(struct work_struct *work)
{
	struct rainier_wcd9310 *wcd = container_of(to_delayed_work(work),
						   struct rainier_wcd9310, diag);
	static const u16 regs[][2] = {
		{ 0x100, 0x10B }, { 0x3AE, 0x3B0 }, { 0x1A0, 0x1A3 }, { 0x1C6, 0x1E0 },
		{ 0x2D0, 0x2DF }, { 0x300, 0x311 }, { 0x38B, 0x38E },
	};
	char line[200];
	unsigned int r, val;
	int i, n, st[3];

	for (i = 0; i < ARRAY_SIZE(st); i++) {
		wcd_ifd_write(wcd, RAINIER_WCD_PORT_INT_CLR, RAINIER_WCD_PORT_INT_BIT);
		msleep(50);
		st[i] = slim_readb(wcd->ifd, RAINIER_WCD_REG_OFFSET +
				   RAINIER_WCD_PORT_INT_SOURCE);
	}
	dev_info(&wcd->sdev->dev,
		 "diag: port status while streaming, cleared before each: %d %d %d; cfg %d, multi-chan %d\n",
		 st[0], st[1], st[2],
		 slim_readb(wcd->ifd, RAINIER_WCD_REG_OFFSET +
			    RAINIER_WCD_PORT_RX_CFG_BASE),
		 slim_readb(wcd->ifd, RAINIER_WCD_REG_OFFSET +
			    RAINIER_WCD_RX_PORT_REG_BASE));
	for (i = 0; i < ARRAY_SIZE(regs); i++) {
		n = 0;
		for (r = regs[i][0]; r <= regs[i][1]; r++) {
			if (regmap_read(wcd->regmap, r, &val))
				n += scnprintf(line + n, sizeof(line) - n, " ??");
			else
				n += scnprintf(line + n, sizeof(line) - n, " %02x", val);
		}
		dev_info(&wcd->sdev->dev, "diag: 0x%03x:%s\n", regs[i][0], line);
	}
	dev_info(&wcd->sdev->dev, "diag: amplifier pin reads back 0x%02x (bit 0 = on)\n",
		 rainier_amp_readback());
}

/* wcd9xxx_cfg_slim_sch_rx: program the slave ports + define/connect/
 * activate the RX channels for a running stream. */
static int wcd_cfg_slim_sch_rx(struct rainier_wcd9310 *wcd,
			       unsigned int *ch_num, unsigned int ch_cnt,
			       unsigned int rate)
{
	struct rainier_wcd_dai_ch *rx = &wcd->rx;
	struct rainier_slim_ch prop = {
		.prot = RAINIER_SLIM_PROT_AUTO_ISO,
		.baser = RAINIER_SLIM_RATE_4000HZ,
		.dataf = 0,		/* SLIM_CH_DATAF_NOT_DEFINED */
		.auxf = 0,		/* SLIM_CH_AUXF_NOT_APPLICABLE */
		.ratem = rate / 4000,
		.sampleszbits = 16,
	};
	u32 sph[RAINIER_WCD_NUM_RX_PORTS] = { 0 };
	u16 ch_h[RAINIER_WCD_NUM_RX_PORTS] = { 0 };
	u16 grph;
	unsigned int payload = 0;
	int i, idx, ret;

	ret = wcd_alloc_rx_ch(wcd);
	if (ret)
		return ret;

	/*
	 * The RX slave ports sit behind absolute ids 10..16 (offset 10 + index
	 * 0..6); a channel number's index within the RX group is
	 * ch_num - BASE_CH_NUM - RX_PORT_OFFSET (ch_num 138..144 -> 0..6).
	 * The multi-channel payload bit is that index (the 3.4 computed it as
	 * slave_port_id - port_ch_0_start_port_id, the same value).
	 */
	for (i = 0; i < ch_cnt; i++) {
		int port_idx = ch_num[i] - RAINIER_WCD_BASE_CH_NUM -
			       RAINIER_WCD_RX_PORT_OFFSET;

		if (port_idx < 0 || port_idx >= RAINIER_WCD_NUM_RX_PORTS)
			return -EINVAL;
		payload |= 1 << port_idx;
	}

	/*
	 * Clock RX5 and RX6 before the port opens (the card already holds
	 * MCLK).  A port opened with either clock off fills up and stays in
	 * overflow for the whole stream, taking no samples (measured
	 * 2026-12-24).  DAPM owns the clocks from here on.
	 */
	ret = wcd_update_bits(wcd, TABLA_A_CDC_CLK_RX_B1_CTL, 0x30, 0x30);
	if (ret)
		return ret;

	for (i = 0; i < ch_cnt; i++) {
		unsigned int reg_addr;
		u8 wm;

		idx = ch_num[i] - RAINIER_WCD_BASE_CH_NUM -
		      RAINIER_WCD_RX_PORT_OFFSET;
		ch_h[i] = rx->ch_h[idx];
		sph[i] = rx->sph[idx];

		/* the multi-channel configuration register */
		reg_addr = RAINIER_WCD_RX_PORT_REG_BASE + 4 * idx;
		ret = wcd_ifd_write(wcd, reg_addr, (u8)payload);
		if (ret) {
			dev_err(&wcd->sdev->dev,
				"port multi-chan reg 0x%x write failed %d\n",
				reg_addr, ret);
			return ret;
		}
		/* the port's watermark + enable */
		wm = RAINIER_WCD_SLAVE_PORT_WM | RAINIER_WCD_SLAVE_PORT_EN;
		ret = wcd_ifd_write(wcd, RAINIER_WCD_PORT_RX_CFG_BASE + idx, wm);
		if (ret)
			dev_warn(&wcd->sdev->dev,
				 "port cfg %d write failed %d\n", idx, ret);
	}

	/* let the first port record overflow, underflow and close (CAF enables
	 * all of them at probe); wcd_close_slim_sch_rx() reports it */
	if (wcd_ifd_write(wcd, RAINIER_WCD_PORT_INT_CLR, RAINIER_WCD_PORT_INT_BIT) ||
	    wcd_ifd_write(wcd, RAINIER_WCD_PORT_INT_EN, RAINIER_WCD_PORT_INT_BIT))
		dev_warn(&wcd->sdev->dev, "port status recording not enabled\n");

	ret = rainier_slim_define_ch(&prop, ch_h, ch_cnt, true, &grph);
	if (ret) {
		dev_err(&wcd->sdev->dev, "slim_define_ch failed %d\n", ret);
		return ret;
	}
	rx->grph = grph;
	for (i = 0; i < ch_cnt; i++) {
		ret = rainier_slim_connect_sink(sph[i], ch_h[i]);
		if (ret) {
			dev_err(&wcd->sdev->dev,
				"slim_connect_sink ch %d failed %d\n",
				ch_h[i], ret);
			rainier_slim_disconnect_ports(sph, i);
			return ret;
		}
	}
	ret = rainier_slim_control_ch(grph, RAINIER_SLIM_CH_ACTIVATE, true);
	if (ret) {
		dev_err(&wcd->sdev->dev, "slim_control_ch activate failed %d\n",
			ret);
		rainier_slim_disconnect_ports(sph, ch_cnt);
		return ret;
	}

	rx->rate = rate;
	rx->up = true;
	schedule_delayed_work(&wcd->diag, 2 * HZ);
	dev_info(&wcd->sdev->dev,
		 "SLIMbus RX: %u channel(s) at %u Hz defined + connected + activated\n",
		 ch_cnt, rate);
	return 0;
}

/* ---- the tabla_rx1 DAI (the back end's codec DAI) ---- */

static int wcd_set_channel_map(struct snd_soc_dai *dai,
			       unsigned int tx_num, const unsigned int *tx_slot,
			       unsigned int rx_num, const unsigned int *rx_slot)
{
	struct rainier_wcd9310 *wcd = wcd_of(dai->component);
	unsigned int i;

	if (!rx_slot && !tx_slot)
		return -EINVAL;
	if (!wcd)
		return -ENODEV;

	/* the speaker path is playback: store the RX channel numbers */
	if (rx_num) {
		if (rx_num > ARRAY_SIZE(wcd->rx.ch_num))
			return -EINVAL;
		for (i = 0; i < rx_num; i++)
			wcd->rx.ch_num[i] = rx_slot[i];
		wcd->rx.ch_act = 0;
		wcd->rx.ch_tot = rx_num;
	}
	return 0;
}

static int wcd_get_channel_map(const struct snd_soc_dai *dai,
			       unsigned int *tx_num, unsigned int *tx_slot,
			       unsigned int *rx_num, unsigned int *rx_slot)
{
	struct rainier_wcd9310 *wcd = wcd_of(dai->component);
	unsigned int i, n;

	if (!rx_slot && !tx_slot)
		return -EINVAL;
	if (!wcd)
		return -ENODEV;

	/*
	 * The machine driver's back-end hw_params reads the codec's SLIMbus
	 * RX channels here - before any stream has run and before any
	 * set_channel_map - to mirror them onto the AFE port, so allocate the
	 * RX slave-port channels on demand for that read to succeed.  (The 3.4
	 * wcd9xxx_get_channel() reads the channels
	 * wcd9xxx_alloc_slim_sh_ch_rx() allocated at probe time - the same
	 * 138..144 numbers this reports.)
	 */
	if (!wcd->rx.allocated) {
		int ret = wcd_alloc_rx_ch(wcd);

		if (ret)
			return ret;
	}

	if (rx_slot) {
		n = wcd->rx.ch_tot ? (unsigned int)wcd->rx.ch_tot : 1;
		if (n > RAINIER_WCD_NUM_RX_PORTS)
			n = RAINIER_WCD_NUM_RX_PORTS;
		*rx_num = n;
		for (i = 0; i < n; i++)
			rx_slot[i] = wcd->rx.ch_num[i];
	}
	if (tx_num)
		*tx_num = 0;
	return 0;
}

static int wcd_dai_prepare(struct snd_pcm_substream *substream,
			   struct snd_soc_dai *dai)
{
	/*
	 * The SLIMbus RX path is already up - wcd_dai_hw_params brought it
	 * up in the hw_params phase.  It must be up before the back end's
	 * prepare starts the DSP's AFE port, and this codec DAI's prepare
	 * runs after the cpu DAI's (for_each_rtd_dais), which is too late.
	 */
	return 0;
}

static void wcd_dai_shutdown(struct snd_pcm_substream *substream,
			     struct snd_soc_dai *dai)
{
	struct rainier_wcd9310 *wcd = wcd_of(dai->component);

	if (!wcd)
		return;
	if (wcd->rx.up)
		wcd_close_slim_sch_rx(wcd, wcd->rx.ch_num, wcd->rx.ch_tot);
	wcd->rx.ch_tot = 0;
	wcd->rx.ch_act = 0;
}

static int wcd_dai_hw_params(struct snd_pcm_substream *substream,
			     struct snd_pcm_hw_params *params,
			     struct snd_soc_dai *dai)
{
	struct rainier_wcd9310 *wcd = wcd_of(dai->component);
	unsigned int rate = params_rate(params), fs;
	int ret;

	if (!wcd)
		return -ENODEV;

	/* tabla_hw_params: the interpolator's sample rate.  RX5 only: it is the
	 * one interpolator this card feeds (RX6 carries RX5 inverted). */
	switch (rate) {
	case 8000:	fs = 0x00; break;
	case 16000:	fs = 0x20; break;
	case 32000:	fs = 0x40; break;
	case 48000:	fs = 0x60; break;
	case 96000:	fs = 0x80; break;
	case 192000:	fs = 0xA0; break;
	default:
		return -EINVAL;
	}
	ret = wcd_update_bits(wcd, TABLA_A_CDC_RX5_B5_CTL, 0xE0, fs);
	if (ret)
		return ret;

	/*
	 * Bring the SLIMbus RX path up here - in the hw_params phase, before
	 * the back end's prepare starts the DSP's AFE port: the Q6 rejected
	 * AFE_PORT_CMD_START (error 0x1 after ~1 s) for a SLIM port whose
	 * slave channels were not on the bus yet.  CAF tied this step to the
	 * codec widgets' DAPM POST_PMU; in 7.3.8 the DAPM stream event fires
	 * after the DAI prepares, so the card does it here.  The link's own
	 * hw_params (which stores the channel map) runs before this one.
	 */
	if (wcd->rx.up) {
		/* hw_params again without a close: the channels still stand */
		if (wcd->rx.rate == rate)
			return 0;
		wcd_close_slim_sch_rx(wcd, wcd->rx.ch_num, wcd->rx.ch_tot);
	}
	if (!wcd->rx.ch_tot)
		return -EINVAL;
	return wcd_cfg_slim_sch_rx(wcd, wcd->rx.ch_num, wcd->rx.ch_tot, rate);
}

static struct snd_soc_dai_ops wcd_dai_ops = {
	.set_channel_map	= wcd_set_channel_map,
	.get_channel_map	= wcd_get_channel_map,
	.hw_params		= wcd_dai_hw_params,
	.prepare		= wcd_dai_prepare,
	.shutdown		= wcd_dai_shutdown,
};

static struct snd_soc_dai_driver wcd_tabla_rx1_dai = {
	.name = "tabla_rx1",
	.playback = {
		.stream_name = "AIF1 Playback",
		.rates = SNDRV_PCM_RATE_8000_192000,
		.formats = SNDRV_PCM_FMTBIT_S16_LE,
		.rate_min = 8000,
		.rate_max = 192000,
		.channels_min = 1,
		.channels_max = 2,
	},
	.ops = &wcd_dai_ops,
};

/* ---- the speaker DAPM widgets, routes and controls (CAF wcd9310.c, Tabla 2.x) ---- */

static const char * const wcd_rx_mix1_text[] = {
	"ZERO", "SRC1", "SRC2", "IIR1", "IIR2", "RX1", "RX2", "RX3", "RX4",
	"RX5", "RX6", "RX7"
};

static const char * const wcd_rx_dsm_text[] = { "CIC_OUT", "DSM_INV" };

static SOC_ENUM_SINGLE_DECL(wcd_rx5_mix1_inp1_enum, TABLA_A_CDC_CONN_RX5_B1_CTL,
			    0, wcd_rx_mix1_text);
static SOC_ENUM_SINGLE_DECL(wcd_rx6_dsm_enum, TABLA_A_CDC_RX6_B6_CTL,
			    4, wcd_rx_dsm_text);

static const struct snd_kcontrol_new wcd_rx5_mix1_inp1_mux =
	SOC_DAPM_ENUM("RX5 MIX1 INP1 Mux", wcd_rx5_mix1_inp1_enum);
static const struct snd_kcontrol_new wcd_rx6_dsm_mux =
	SOC_DAPM_ENUM("RX6 DSM MUX Mux", wcd_rx6_dsm_enum);

/*
 * The card hangs its "Ext Spk Pos/Neg" speakers off LINEOUT2 / LINEOUT4 and
 * feeds RX_BIAS and LDO_H from its MCLK supply.  LDO_H is the microphone LDO:
 * nothing here uses it yet.
 */
static const struct snd_soc_dapm_widget wcd_widgets[] = {
	SND_SOC_DAPM_SUPPLY("RX_BIAS", SND_SOC_NOPM, 0, 0,
			    wcd_rx_bias_event,
			    SND_SOC_DAPM_PRE_PMU | SND_SOC_DAPM_POST_PMD),
	SND_SOC_DAPM_SUPPLY("LDO_H", SND_SOC_NOPM, 0, 0, wcd_ldo_h_event,
			    SND_SOC_DAPM_PRE_PMU | SND_SOC_DAPM_POST_PMD),

	SND_SOC_DAPM_AIF_IN("SLIM RX1", NULL, 0, SND_SOC_NOPM, 0, 0),
	SND_SOC_DAPM_MUX("RX5 MIX1 INP1", SND_SOC_NOPM, 0, 0,
			 &wcd_rx5_mix1_inp1_mux),
	SND_SOC_DAPM_MIXER_E("RX5 MIX1", TABLA_A_CDC_CLK_RX_B1_CTL, 4, 0,
			     NULL, 0, wcd_interpolator_event,
			     SND_SOC_DAPM_PRE_PMU | SND_SOC_DAPM_POST_PMU),
	SND_SOC_DAPM_MUX_E("RX6 DSM MUX", TABLA_A_CDC_CLK_RX_B1_CTL, 5, 0,
			   &wcd_rx6_dsm_mux, wcd_interpolator_event,
			   SND_SOC_DAPM_PRE_PMU),

	SND_SOC_DAPM_DAC_E("LINEOUT2 DAC", NULL, TABLA_A_RX_LINE_2_DAC_CTL,
			   7, 0, wcd_lineout_dac_event,
			   SND_SOC_DAPM_PRE_PMU | SND_SOC_DAPM_POST_PMD),
	SND_SOC_DAPM_DAC_E("LINEOUT4 DAC", NULL, TABLA_A_RX_LINE_4_DAC_CTL,
			   7, 0, wcd_lineout_dac_event,
			   SND_SOC_DAPM_PRE_PMU | SND_SOC_DAPM_POST_PMD),
	SND_SOC_DAPM_PGA_E("LINEOUT2 PA", TABLA_A_RX_LINE_CNP_EN, 1, 0, NULL, 0,
			   wcd_lineout_event,
			   SND_SOC_DAPM_PRE_PMU | SND_SOC_DAPM_POST_PMU |
			   SND_SOC_DAPM_POST_PMD),
	SND_SOC_DAPM_PGA_E("LINEOUT4 PA", TABLA_A_RX_LINE_CNP_EN, 3, 0, NULL, 0,
			   wcd_lineout_event,
			   SND_SOC_DAPM_PRE_PMU | SND_SOC_DAPM_POST_PMU |
			   SND_SOC_DAPM_PRE_PMD | SND_SOC_DAPM_POST_PMD),
	SND_SOC_DAPM_OUTPUT("LINEOUT2"),
	SND_SOC_DAPM_OUTPUT("LINEOUT4"),
};

static const struct snd_soc_dapm_route wcd_routes[] = {
	{"SLIM RX1", NULL, "AIF1 Playback"},
	{"RX5 MIX1 INP1", "RX1", "SLIM RX1"},
	{"RX5 MIX1", NULL, "RX5 MIX1 INP1"},

	{"LINEOUT2 DAC", NULL, "RX5 MIX1"},
	{"LINEOUT2 DAC", NULL, "RX_BIAS"},
	{"LINEOUT2 PA", NULL, "LINEOUT2 DAC"},
	{"LINEOUT2", NULL, "LINEOUT2 PA"},

	{"RX6 DSM MUX", "DSM_INV", "RX5 MIX1"},
	{"LINEOUT4 DAC", NULL, "RX6 DSM MUX"},
	{"LINEOUT4 DAC", NULL, "RX_BIAS"},
	{"LINEOUT4 PA", NULL, "LINEOUT4 DAC"},
	{"LINEOUT4", NULL, "LINEOUT4 PA"},
};

/*
 * The LINEOUT gain field is attenuation (0 = loudest, 12 = quietest), so the
 * controls are inverted as in CAF: control 0 is the quietest.  The card sets
 * every "Volume" to its minimum at boot and caps these (see its late_probe).
 */
static const DECLARE_TLV_DB_SCALE(wcd_digital_gain, -8400, 100, 0);
static const DECLARE_TLV_DB_SCALE(wcd_line_gain, 0, 7, 1);

static const struct snd_kcontrol_new wcd_controls[] = {
	SOC_SINGLE_TLV("LINEOUT2 Volume", TABLA_A_RX_LINE_2_GAIN, 0, 12, 1,
		       wcd_line_gain),
	SOC_SINGLE_TLV("LINEOUT4 Volume", TABLA_A_RX_LINE_4_GAIN, 0, 12, 1,
		       wcd_line_gain),
	SOC_SINGLE_S8_TLV("RX5 Digital Volume", TABLA_A_CDC_RX5_VOL_CTL_B2_CTL,
			  -84, 40, wcd_digital_gain),
};

static const struct snd_soc_component_driver rainier_wcd_component = {
	.name = "rainier-wcd9310",
	.controls = wcd_controls,
	.num_controls = ARRAY_SIZE(wcd_controls),
	.dapm_widgets = wcd_widgets,
	.num_dapm_widgets = ARRAY_SIZE(wcd_widgets),
	.dapm_routes = wcd_routes,
	.num_dapm_routes = ARRAY_SIZE(wcd_routes),
};

/*
 * wcd9xxx_bring_up() + the playback part of tabla_update_reg_defaults() and
 * tabla_codec_init_reg() (Tabla 1.1 and later).  bring_up takes the digital
 * core out of reset: without it no RX path can run.  The LINEOUT gains start
 * at their quietest (field 12) with bit 4 set = "use the register's gain".
 */
static const struct reg_sequence wcd_bring_up[] = {
	{ TABLA_A_LEAKAGE_CTL, 0x04 },
	{ TABLA_A_CDC_CTL, 0x00, 5000 },
	{ TABLA_A_CDC_CTL, 0x03 },
	{ TABLA_A_LEAKAGE_CTL, 0x03 },
};

static const struct {
	u16 reg;
	u8 mask;
	u8 val;
} wcd_init[] = {
	{ TABLA_A_RX_COM_OCP_COUNT, 0xFF, 0xFF },
	{ TABLA_A_QFUSE_CTL, 0xFF, 0x03 },
	{ TABLA_A_RX_LINE_1_GAIN, 0x10, 0x10 },
	{ TABLA_A_RX_LINE_2_GAIN, 0x1F, 0x1C },
	{ TABLA_A_RX_LINE_3_GAIN, 0x10, 0x10 },
	{ TABLA_A_RX_LINE_4_GAIN, 0x1F, 0x1C },
	{ TABLA_A_RX_LINE_5_GAIN, 0xFF, 0x10 },
	{ TABLA_A_CDC_CONN_CLSG_CTL, 0x3C, 0x14 },
	/* 16-bit samples on every SLIMbus RX port */
	{ TABLA_A_CDC_CONN_RX_SB_B1_CTL, 0xFF, 0xAA },
	{ TABLA_A_CDC_CONN_RX_SB_B2_CTL, 0xFF, 0xAA },
};

static int wcd_bring_up_codec(struct rainier_wcd9310 *wcd)
{
	unsigned int val;
	int i, rc;

	rc = regmap_multi_reg_write_bypassed(wcd->regmap, wcd_bring_up,
					     ARRAY_SIZE(wcd_bring_up));
	for (i = 0; !rc && i < 7; i++) {
		rc = regmap_write(wcd->regmap, TABLA_A_CDC_RX1_B5_CTL + 8 * i,
				  0x78);
		if (!rc)
			rc = regmap_write(wcd->regmap,
					  TABLA_A_CDC_RX1_B6_CTL + 8 * i,
					  i < 2 ? 0xA0 : 0x80);
	}
	for (i = 0; !rc && i < ARRAY_SIZE(wcd_init); i++)
		rc = wcd_update_bits(wcd, wcd_init[i].reg, wcd_init[i].mask,
				     wcd_init[i].val);
	/* read one back: a write the bus dropped must not pass for success */
	if (!rc)
		rc = regmap_read(wcd->regmap, TABLA_A_CDC_CTL, &val);
	if (!rc && (val & 0x03) != 0x03) {
		dev_err(&wcd->sdev->dev,
			"CDC_CTL reads 0x%02x: the digital core is still in reset\n",
			val);
		rc = -EIO;
	}
	return rc;
}

static const struct slim_device_id rainier_wcd_ids[] = {
	{
		.manf_id = WCD9310_MANF_ID,
		.prod_code = WCD9310_PROD_CODE,
		.dev_index = WCD9310_DEV_INDEX,
		.instance = WCD9310_INSTANCE,
	},
	{ }
};

/*
 * Read + log the chip id / version.  Non-fatal: the id_table match already
 * proves this is the WCD9310, so a failed read here is a debug aid rather than
 * a reason to drop the component.  Boot #49 expects id 02 00 00 01 + version
 * reg 0x22 (Tabla 2.0).
 */
static void rainier_wcd_read_id(struct rainier_wcd9310 *wcd)
{
	unsigned int id[4];
	unsigned int ver;
	int i, rc = 0;

	for (i = 0; i < 4; i++) {
		rc = regmap_read(wcd->regmap, WCD9310_CHIP_ID_BYTE_0 + i,
				 &id[i]);
		if (rc)
			break;
	}
	if (!rc)
		rc = regmap_read(wcd->regmap, WCD9310_CHIP_VERSION, &ver);

	if (rc) {
		dev_warn(&wcd->sdev->dev, "chip-id read failed (%d)\n", rc);
		return;
	}

	dev_info(&wcd->sdev->dev,
		 "WCD9310 chip id %02x %02x %02x %02x, version reg 0x%02x\n",
		 id[0], id[1], id[2], id[3], ver);
}

static int rainier_wcd_probe(struct slim_device *sl)
{
	struct rainier_wcd9310 *wcd;
	struct snd_soc_component *comp;
	struct regmap *regmap;
	int rc;

	/*
	 * The slim core probes a device before the manager has assigned it a
	 * logical address, and re-probes with -EPROBE_DEFER once the address
	 * arrives.  Registering the ASoC component on that first attempt binds
	 * the card while the SLIMbus path is still down (Boot #64: the card's
	 * late_probe LINEOUT gain writes failed -EIO, and the retry registered
	 * a second copy of this component).  Defer until the manager has the
	 * codec at a logical address, so the card binds once, reachable.
	 */
	if (!sl->is_laddr_valid)
		return -EPROBE_DEFER;

	wcd = devm_kzalloc(&sl->dev, sizeof(*wcd), GFP_KERNEL);
	if (!wcd)
		return -ENOMEM;
	INIT_DELAYED_WORK(&wcd->diag, wcd_diag_work);

	wcd->sdev = sl;
	slim_set_devicedata(sl, wcd);

	regmap = devm_regmap_init(&sl->dev, &rainier_wcd_bus, sl,
				  &rainier_wcd_regmap_config);
	if (IS_ERR(regmap))
		return dev_err_probe(&sl->dev, PTR_ERR(regmap),
				     "failed to init regmap\n");
	wcd->regmap = regmap;

	rainier_wcd_read_id(wcd);
	rc = wcd_bring_up_codec(wcd);
	if (rc)
		return dev_err_probe(&sl->dev, rc, "codec bring-up failed\n");
	dev_info(&sl->dev, "codec brought up, playback defaults written\n");

	/* the tabla_rx1 DAI is the back end's codec DAI (the machine driver's
	 * SLIMBUS_0_RX link binds it); the speaker-path DAPM widgets + the
	 * LINEOUT gain controls ride in the component driver.
	 *
	 * soc_component_initialize() derives component->name from the device
	 * only when none is set; the SLIMbus device name ("217:60:1:0") would
	 * never match the "rainier-wcd9310" codec component name the machine
	 * driver's back-end DAI link looks up, so the card would stay parked
	 * on the unbind list forever. Pre-set the name (the component memory
	 * is devm-managed, so the error path below needs no cleanup). */
	comp = snd_soc_component_alloc(&sl->dev);
	if (!comp)
		return -ENOMEM;
	comp->name = "rainier-wcd9310";

	rc = snd_soc_register_component_c(comp, &rainier_wcd_component,
					  &wcd_tabla_rx1_dai, 1);
	if (rc)
		return dev_err_probe(&sl->dev, rc,
				     "failed to register ASoC component\n");

	dev_info(&sl->dev, "WCD9310 codec registered as ASoC component\n");
	return 0;
}

static struct slim_driver rainier_wcd_driver = {
	.probe = rainier_wcd_probe,
	.id_table = rainier_wcd_ids,
	.driver = {
		.name = "rainier-wcd9310",
		.owner = THIS_MODULE,
	},
};

module_slim_driver(rainier_wcd_driver);

MODULE_DESCRIPTION("Rainier (BlackBerry Q5) WCD9310 Tabla codec");
MODULE_LICENSE("GPL v2");