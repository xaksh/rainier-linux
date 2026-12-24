// SPDX-License-Identifier: GPL-2.0-only
/*
 * rainier_q6_dai.c - the Q6 audio DSP's back-end DAI + the codec master
 * clock provider (M1.2c-5c, CONFIG_RAINIER_Q6_DAI).
 *
 * The DAI "msm-dai-q6.16384" is the DSP's SLIMBUS_0_RX AFE port (0x4000),
 * the back-end CPU DAI of the Q5 speaker card - the one AFE port the Q5
 * speaker path uses (bb2droid's Q20 card runs the same port on this DSP
 * family).  Ported from the LineageOS msm8x60 msm-dai-q6.c (the
 * SLIMBUS_0_RX back end only - no voice, no MI2S, no BT/FM, no pseudo
 * ports) and adapted to 7.3.8:
 *
 *  - snd_soc_register_dai()/platform devices with the port id are gone; the
 *    DAI is a component ("rainier-q6-dai") whose driver name IS the DAI
 *    name, so the machine driver's cpus[] entry "msm-dai-q6.16384" binds
 *    it (3.4 built that name from the driver name + the device id);
 *  - the per-DAI dev_set_drvdata(dai->dev) data is a static: this component
 *    has one DAI each way;
 *  - the AFE port work is the backported M1.2c-5b q6afe client
 *    (afe_port_start()/afe_close(), rainier_q6afe.c).
 *
 * "msm-dai-q6.16385" is the same for SLIMBUS_0_TX (0x4001), the microphone's
 * port, on the codec's TX channels (128..137).
 *
 * The ops are the 3.4 originals: prepare starts the AFE port once
 * (STATUS_PORT_STARTED), shutdown closes it, hw_params fills the SLIMbus
 * scheduler config (16-bit, the channel count), and set_channel_map takes
 * the SLIMbus RX channel numbers the machine driver mirrors from the codec
 * (138..144 - the codec's RX slave ports) into port_config.slim_sch.
 *
 * The osr_clk provider is bb2droid's board-q20-audio.c codec master clock
 * (patch 0076): codec_i2s_spkr_osr_clk of clock-8960.c, 12.288 MHz from
 * PLL4 (F_AIF_OSR(12288000, pll4, 4, 1, 8 or 10)), out on TLMM 59.  Only
 * the branch (LCC 0x06C bit 21) is switched, and only when BB10 left the
 * clock set up for 12.288 MHz with its root on (as the BB10 samples show);
 * otherwise the clock refuses and nothing is written.  The card's MCLK
 * supply (rainier_q20_classic.c) consumes it as "osr_clk" of this DAI's
 * device; 7.3.8 has no clk_lookup table, so the binding goes through
 * clkdev_hw_create().
 *
 * Never touches the modem, never loads/stops the DSP, never writes the SMSM
 * state word (the same safety envelope as the rest of the audio stack).
 */
#define pr_fmt(fmt) "rainier: q6-dai: " fmt

#include <linux/clk.h>
#include <linux/clk-provider.h>
#include <linux/clkdev.h>
#include <linux/delay.h>
#include <linux/err.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/sizes.h>
#include <sound/soc.h>
#include <sound/soc-component.h>
#include <sound/pcm.h>
#include <sound/pcm_params.h>

#include "rainier_apr_audio.h"	/* union afe_port_config, SLIMBUS_0_RX */
#include "rainier_q6afe.h"

/* ---- the AFE ports' DAI state (one per direction) -------------------------- */

#define RAINIER_Q6_STATUS_PORT_STARTED	0	/* bit in status_mask */

struct rainier_q6_dai_data {
	union afe_port_config port_config;
	u32 rate;
	unsigned long status_mask;
};

static struct rainier_q6_dai_data rainier_q6_dais[2];	/* RX, TX */

/* the DAI drivers' ids are the AFE port ids */
static struct rainier_q6_dai_data *rainier_q6_dai_of(struct snd_soc_dai *dai)
{
	return &rainier_q6_dais[dai->driver->id == SLIMBUS_0_TX];
}

/*
 * msm_dai_q6_slim_bus_hw_params (msm-dai-q6.c): the SLIMbus scheduler takes
 * 16-bit samples, the format field is unused for SLIM, the channel count
 * comes from the stream; the channel NUMBERS arrive separately through
 * set_channel_map.
 */
static int rainier_q6_slim_hw_params(struct snd_pcm_substream *substream,
				     struct snd_pcm_hw_params *params,
				     struct snd_soc_dai *dai)
{
	struct rainier_q6_dai_data *q6 = rainier_q6_dai_of(dai);

	if (params_rate(params) == 0)
		return -EINVAL;

	q6->rate = params_rate(params);
	q6->port_config.slim_sch.bit_width = 16;
	q6->port_config.slim_sch.data_format = 0;
	q6->port_config.slim_sch.num_channels =
		params_channels(params);
	q6->port_config.slim_sch.reserved = 0;
	return 0;
}

/*
 * msm_dai_q6_set_channel_map (msm-dai-q6.c): the SLIMbus RX channels of the
 * back end (138..144 - the codec's RX slave ports; the machine driver reads
 * them from the codec DAI and mirrors them here) go into the AFE port's
 * scheduler config.
 */
static int rainier_q6_set_channel_map(struct snd_soc_dai *dai,
				      unsigned int tx_num,
				      const unsigned int *tx_slot,
				      unsigned int rx_num,
				      const unsigned int *rx_slot)
{
	struct rainier_q6_dai_data *q6 = rainier_q6_dai_of(dai);
	unsigned int i;

	if (!tx_slot && !rx_slot)
		return -EINVAL;

	if (tx_num && (!tx_slot[0] || tx_num > 8))
		return -EINVAL;

	if (dai->driver->id == SLIMBUS_0_TX) {
		if (!tx_num)
			return -EINVAL;
		for (i = 0; i < tx_num; i++) {
			if (tx_slot[i] < 128 || tx_slot[i] > 137) {
				dev_err(dai->dev,
					"invalid TX channel %u (must be 128..137)\n",
					tx_slot[i]);
				return -EINVAL;
			}
			q6->port_config.slim_sch.slave_ch_mapping[i] =
				(u8)tx_slot[i];
		}
		q6->port_config.slim_sch.num_channels = tx_num;
	} else if (!tx_num) {
		if (!rx_num)
			return -EINVAL;
		for (i = 0; i < rx_num; i++) {
			if (rx_slot[i] < 138 || rx_slot[i] > 144) {
				dev_err(dai->dev,
					"invalid RX channel %u (must be 138..144)\n",
					rx_slot[i]);
				return -EINVAL;
			}
			q6->port_config.slim_sch.slave_ch_mapping[i] =
				(u8)rx_slot[i];
		}
		q6->port_config.slim_sch.num_channels = rx_num;
	}
	return 0;
}

/* msm_dai_q6_prepare (msm-dai-q6.c): start the AFE port once. */
static int rainier_q6_dai_prepare(struct snd_pcm_substream *substream,
				  struct snd_soc_dai *dai)
{
	struct rainier_q6_dai_data *q6 = rainier_q6_dai_of(dai);
	u16 port = dai->driver->id;
	long rc = 0;

	if (!test_bit(RAINIER_Q6_STATUS_PORT_STARTED,
		      &q6->status_mask)) {
		dev_info(dai->dev,
			 "prepare: starting AFE port %x (rate %u, %u ch, slave %u)\n",
			 port, q6->rate,
			 q6->port_config.slim_sch.num_channels,
			 q6->port_config.slim_sch.slave_ch_mapping[0]);
		rc = afe_port_start(port, &q6->port_config,
				    q6->rate);
		if (IS_ERR_VALUE(rc))
			dev_err(dai->dev, "fail to open AFE port %x: %ld\n",
				port, rc);
		else {
			set_bit(RAINIER_Q6_STATUS_PORT_STARTED,
				&q6->status_mask);
			dev_info(dai->dev, "prepare: AFE port %x started\n",
				 port);
		}
	} else {
		dev_info(dai->dev, "prepare: AFE port %x already started\n",
			 port);
	}
	return rc;
}

/*
 * msm_dai_q6_shutdown (msm-dai-q6.c): close the AFE port.  7.3.8 shuts the
 * DAIs down last to first, so the codec would take the SLIMbus channel away
 * under a running port; 3.4 closed the port first.  hw_free runs before any
 * shutdown, so the port closes there (shutdown stays for the error paths).
 */
static void rainier_q6_dai_shutdown(struct snd_pcm_substream *substream,
				    struct snd_soc_dai *dai)
{
	struct rainier_q6_dai_data *q6 = rainier_q6_dai_of(dai);
	u16 port = dai->driver->id;
	long rc;

	if (test_bit(RAINIER_Q6_STATUS_PORT_STARTED,
		     &q6->status_mask)) {
		rc = afe_close(port);
		if (IS_ERR_VALUE(rc))
			dev_err(dai->dev, "fail to close AFE port %x: %ld\n",
				port, rc);
		clear_bit(RAINIER_Q6_STATUS_PORT_STARTED,
			  &q6->status_mask);
	}
}

static int rainier_q6_dai_hw_free(struct snd_pcm_substream *substream,
				  struct snd_soc_dai *dai)
{
	rainier_q6_dai_shutdown(substream, dai);
	return 0;
}

static struct snd_soc_dai_ops rainier_q6_dai_ops = {
	.hw_free		= rainier_q6_dai_hw_free,
	.prepare		= rainier_q6_dai_prepare,
	.hw_params		= rainier_q6_slim_hw_params,
	.shutdown		= rainier_q6_dai_shutdown,
	.set_channel_map	= rainier_q6_set_channel_map,
};

/*
 * msm_dai_q6_slimbus_rx_dai (msm-dai-q6.c), named the way 3.4's
 * snd_soc_register_dai() named it: driver name + "." + the AFE port id.
 */
static struct snd_soc_dai_driver rainier_q6_slimbus_dais[] = {
	{
		.name = "msm-dai-q6.16384",
		.id = SLIMBUS_0_RX,
		.playback = {
			.stream_name = "SLIMBUS_0_RX Playback",
			.rates = SNDRV_PCM_RATE_48000 | SNDRV_PCM_RATE_8000 |
				 SNDRV_PCM_RATE_16000,
			.formats = SNDRV_PCM_FMTBIT_S16_LE,
			.rate_min = 8000,
			.rate_max = 48000,
			.channels_min = 1,
			.channels_max = 2,
		},
		.ops = &rainier_q6_dai_ops,
	},
	{
		.name = "msm-dai-q6.16385",
		.id = SLIMBUS_0_TX,
		.capture = {
			.stream_name = "SLIMBUS_0_TX Capture",
			.rates = SNDRV_PCM_RATE_48000 | SNDRV_PCM_RATE_8000 |
				 SNDRV_PCM_RATE_16000,
			.formats = SNDRV_PCM_FMTBIT_S16_LE,
			.rate_min = 8000,
			.rate_max = 48000,
			.channels_min = 1,
			.channels_max = 2,
		},
		.ops = &rainier_q6_dai_ops,
	},
};

static const struct snd_soc_component_driver rainier_q6_dai_component = {
	.name = "rainier-q6-dai",
};

static int rainier_q6_dai_probe(struct platform_device *pdev)
{
	memset(rainier_q6_dais, 0, sizeof(rainier_q6_dais));

	return devm_snd_soc_register_component(&pdev->dev,
					       &rainier_q6_dai_component,
					       rainier_q6_slimbus_dais,
					       ARRAY_SIZE(rainier_q6_slimbus_dais));
}

static struct platform_driver rainier_q6_dai_platform = {
	.probe = rainier_q6_dai_probe,
	.driver = {
		.name = "rainier-q6-dai",
		.owner = THIS_MODULE,
	},
};

/* ---- the codec master clock: codec_i2s_spkr_osr_clk (bb2droid 0076) -------- */

/*
 * LCC offsets (bb2droid's board-q20-audio.c, Q20_LCC() of the LCC window
 * 0x28000000):
 *   0x06C CODEC_I2S_SPKR NS - the OSR branch is bit 21, the root bit 9
 *   0x070 CODEC_I2S_SPKR MD
 *   0x074 CODEC_I2S_SPKR status - bit 1 = running
 *   0x004 PLL4 L (the plan: 0x12 = 491.52 MHz, else 393.216 MHz)
 *   0x018 PLL4 status - bit 16 = active
 * GCC 0x34C0 bit 4: the PLL4 vote (rainier_slim_ctrl.c votes it for the
 * SLIMbus and never takes it back; the osr clock re-checks it because it
 * may run with rainier.slimbus=off).
 */
#define LCC_PHYS	0x28000000
#define GCC_PHYS	0x00900000

#define LCC_PLL4_L	0x004
#define LCC_PLL4_STATUS	0x018
#define LCC_PLL4_ACTIVE	BIT(16)
#define LCC_SPKR_NS	0x06C
#define LCC_SPKR_MD	0x070
#define LCC_SPKR_STATUS	0x074

#define OSR_BRANCH	BIT(21)
#define OSR_ROOT	 BIT(9)
#define OSR_RUNS	 BIT(1)
#define OSR_HZ		12288000	/* TABLA_EXT_CLK_RATE */
#define OSR_NS_MASK	(0xFF000000 | 0x7F)	/* the bits that matter */

#define PLL4_L_491	0x12

#define GCC_PLL_ENA_SC0	0x34C0
#define GCC_PLL4_VOTE	BIT(4)

/* the Qualcomm LCC field encoder (clock-local.h's BVAL) */
#define BVAL(msb, lsb, value) \
	(((value) << lsb) & (((1UL << ((msb) - (lsb) + 1)) - 1) << (lsb)))

static void __iomem *rainier_q6_lcc;
static void __iomem *rainier_q6_gcc;

/*
 * bb2droid's q20_au_osr_enable(): refuse unless BB10 left the branch set up
 * for 12.288 MHz with the root on, make sure PLL4 runs, switch the branch
 * and wait for its status; switch it back off if it does not run.
 */
static int rainier_q6_osr_enable(struct clk_hw *hw)
{
	u32 ns, md, want_ns, want_md;
	int d = readl_relaxed(rainier_q6_lcc + LCC_PLL4_L) == PLL4_L_491 ? 10 : 8;
	int n;

	want_ns = BVAL(31, 24, ~(d - 1)) | BVAL(6, 5, 2) | BVAL(4, 3, 3) |
		  BVAL(2, 0, 2);
	want_md = BVAL(15, 8, 1) | BVAL(7, 0, ~d);

	ns = readl_relaxed(rainier_q6_lcc + LCC_SPKR_NS);
	md = readl_relaxed(rainier_q6_lcc + LCC_SPKR_MD);
	if ((ns & OSR_NS_MASK) != (want_ns & OSR_NS_MASK) || md != want_md ||
	    !(ns & OSR_ROOT)) {
		pr_err("codec master clock: NS 0x%08x MD 0x%08x not set up for 12.288 MHz with the root on (as BB10 leaves it): not switched on\n",
		       ns, md);
		return -EBUSY;
	}

	/* PLL4 on?  (rainier.slimbus=ctrl votes it already; re-check here.) */
	if (!(readl_relaxed(rainier_q6_lcc + LCC_PLL4_STATUS) & LCC_PLL4_ACTIVE)) {
		u32 ena = readl_relaxed(rainier_q6_gcc + GCC_PLL_ENA_SC0);

		writel(ena | GCC_PLL4_VOTE, rainier_q6_gcc + GCC_PLL_ENA_SC0);
		for (n = 0; n < 200; n++) {
			if (readl_relaxed(rainier_q6_lcc + LCC_PLL4_STATUS) &
			    LCC_PLL4_ACTIVE)
				break;
			udelay(1);
		}
		if (!(readl_relaxed(rainier_q6_lcc + LCC_PLL4_STATUS) &
		      LCC_PLL4_ACTIVE)) {
			pr_err("codec master clock: PLL4 did not come up on the vote\n");
			return -ETIMEDOUT;
		}
	}

	writel(ns | OSR_BRANCH, rainier_q6_lcc + LCC_SPKR_NS);
	mb();
	for (n = 0; n < 200; n++) {
		if (readl_relaxed(rainier_q6_lcc + LCC_SPKR_STATUS) & OSR_RUNS)
			return 0;
		udelay(1);
	}
	writel(ns & ~OSR_BRANCH, rainier_q6_lcc + LCC_SPKR_NS);
	mb();
	pr_err("codec master clock: branch on, but its status does not show it running (switched off again)\n");
	return -ETIMEDOUT;
}

static void rainier_q6_osr_disable(struct clk_hw *hw)
{
	u32 ns = readl_relaxed(rainier_q6_lcc + LCC_SPKR_NS);

	writel(ns & ~OSR_BRANCH, rainier_q6_lcc + LCC_SPKR_NS);
	mb();
}

static int rainier_q6_osr_set_rate(struct clk_hw *hw, unsigned long rate,
				   unsigned long parent_rate)
{
	return rate == OSR_HZ ? 0 : -EINVAL;
}

/* 7.3.8's clk framework reports a root clock's rate through recalc_rate
 * (get_rate is gone). */
static unsigned long rainier_q6_osr_recalc_rate(struct clk_hw *hw,
						unsigned long parent_rate)
{
	return OSR_HZ;
}

/* 7.3.8's clk core also requires .determine_rate alongside .recalc_rate for
 * a rate clock; osr_clk is a fixed 12.288 MHz root, so clamp any request. */
static int rainier_q6_osr_determine_rate(struct clk_hw *hw,
					 struct clk_rate_request *req)
{
	req->rate = OSR_HZ;
	return 0;
}

static const struct clk_ops rainier_q6_osr_clk_ops = {
	.enable = rainier_q6_osr_enable,
	.disable = rainier_q6_osr_disable,
	.set_rate = rainier_q6_osr_set_rate,
	.recalc_rate = rainier_q6_osr_recalc_rate,
	.determine_rate = rainier_q6_osr_determine_rate,
};

static struct clk_hw rainier_q6_osr_hw;
static const struct clk_init_data rainier_q6_osr_init = {
	.name = "osr_clk",
	.ops = &rainier_q6_osr_clk_ops,
};
static struct clk_lookup *rainier_q6_osr_clkdev;

static void __exit rainier_q6_dai_exit(void)
{
	platform_driver_unregister(&rainier_q6_dai_platform);
	if (rainier_q6_osr_clkdev)
		clkdev_drop(rainier_q6_osr_clkdev);
	clk_hw_unregister(&rainier_q6_osr_hw);
	iounmap(rainier_q6_gcc);
	iounmap(rainier_q6_lcc);
}

static int __init rainier_q6_dai_init(void)
{
	struct platform_device *pdev;
	int rc;

	rainier_q6_lcc = ioremap(LCC_PHYS, SZ_4K);
	if (!rainier_q6_lcc) {
		pr_err("cannot map the LCC registers\n");
		return -ENOMEM;
	}
	rainier_q6_gcc = ioremap(GCC_PHYS, SZ_4K);
	if (!rainier_q6_gcc) {
		pr_err("cannot map the GCC registers\n");
		iounmap(rainier_q6_lcc);
		return -ENOMEM;
	}

	rainier_q6_osr_hw.init = &rainier_q6_osr_init;
	rc = clk_hw_register(NULL, &rainier_q6_osr_hw);
	if (rc)
		goto err_clk;
	/* the machine driver looks it up as "osr_clk" of this DAI's device */
	rainier_q6_osr_clkdev = clkdev_hw_create(&rainier_q6_osr_hw, "osr_clk",
						 "rainier-q6-dai");
	if (!rainier_q6_osr_clkdev) {
		rc = -ENOMEM;
		goto err_clkdev;
	}

	rc = platform_driver_register(&rainier_q6_dai_platform);
	if (rc)
		goto err_drv;

	pdev = platform_device_register_simple("rainier-q6-dai", -1, NULL, 0);
	if (IS_ERR(pdev)) {
		rc = PTR_ERR(pdev);
		goto err_dev;
	}
	pr_info("registered: the SLIMBUS_0_RX and SLIMBUS_0_TX back-end DAIs + the 12.288 MHz codec master clock (osr_clk)\n");
	return 0;

err_dev:
	platform_driver_unregister(&rainier_q6_dai_platform);
err_drv:
	clkdev_drop(rainier_q6_osr_clkdev);
	rainier_q6_osr_clkdev = NULL;
err_clkdev:
	clk_hw_unregister(&rainier_q6_osr_hw);
err_clk:
	iounmap(rainier_q6_gcc);
	iounmap(rainier_q6_lcc);
	return rc;
}
module_init(rainier_q6_dai_init);
module_exit(rainier_q6_dai_exit);

MODULE_DESCRIPTION("Rainier Q5 Q6 SLIMBUS_0_RX back-end DAI + codec master clock (M1.2c-5c)");
MODULE_LICENSE("GPL v2");