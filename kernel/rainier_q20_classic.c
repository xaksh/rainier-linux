// SPDX-License-Identifier: GPL-2.0-only
/*
 * BlackBerry Q5 (rainier): a sound card for the speaker path through the
 * audio DSP (CONFIG_RAINIER_Q20_CLASSIC).
 *
 * Ported from bb2droid's q20-classic.c (patch 0075, the Q20/Classic speaker
 * card VERIFIED on a real phone) to mainline 7.3.8 ASoC, stripped to the Q5
 * speaker path: one playback stream, no voice, no headset/earpiece/mic.
 *
 * Bound when the board glue registers the platform device
 * "rainier-q20-classic-snd", after it has adopted the DSP's shared-memory
 * channel (M1.2c-5a) and the WCD9310 codec is enumerated over SLIMbus
 * (M1.2c-1/2).  Two links, the way msm8960.c / q20-classic.c join the DSP and
 * the codec:
 *
 *   MultiMedia1 (front end, PCM device 0): the "msm-pcm-dsp" component, an
 *     ASM stream in the DSP; routed to the back end by the routing mixer
 *     control "SLIMBUS_0_RX Audio Mixer MultiMedia1" (off at boot);
 *   SLIMBUS_0_RX (back end): the DSP's AFE port 0x4000, the
 *     "msm-dai-q6.16384" DAI, on the codec's tabla_rx1 DAI, mono, 48 kHz.
 *
 * 7.3.8 differences from the 3.4 original: the DAI link's cpu_dai_name /
 * platform_name / codec_name / codec_dai_name strings are component arrays
 * (cpus[]/codecs[]/platforms[]), the be_id is the link's .id, and the DAPM
 * widget no longer carries its component - the codec component is captured
 * in the back-end init for the MCLK event instead.
 *
 * The speaker: codec LINEOUT2 + LINEOUT4 drive the external amplifier
 * differentially (LINEOUT4 is RX5 inverted through the RX6 DSM mux - the
 * reference differential wiring).  The widgets "Ext Spk Pos" <- LINEOUT2 and
 * "Ext Spk Neg" <- LINEOUT4 switch the amplifier (PM GPIO 18, M1.2c-6): on only
 * while both are powered and a stream runs.
 *
 * Gains: when the card completes, every control whose name holds "Volume" or
 * "Gain" is set to the lowest value it accepts + logged.  Nothing raises a
 * gain but a write from user space.
 *
 * Codec master clock: "osr_clk" of the cpu_dai - the LPASS codec speaker OSR
 * clock at 12.288 MHz - switched on by the DAPM supply "MCLK" (as msm8960.c
 * does) + off again after the stream.  tabla_mclk_enable() programs the
 * codec's clock block (the rainier_wcd9310 audio extension provides it).
 *
 * The microphones: SLIMBUS_0_TX (AFE port 0x4001) on the codec's tabla_tx1,
 * one channel at 48 kHz.  The codec driver holds the path; its control "SLIM
 * TX7 MUX" picks the microphone: DEC3 (the handset one) or DEC4 (the second).
 *
 * Not here: headset detection, the earpiece, voice, the PMIC, any GPIO.
 */
#define pr_fmt(fmt) "rainier: snd: " fmt

#include <linux/init.h>
#include <linux/module.h>
#include <linux/err.h>
#include <linux/clk.h>
#include <linux/mutex.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/platform_device.h>
#include <linux/rainier-slim.h>
#include <sound/core.h>
#include <sound/control.h>
#include <sound/soc.h>
#include <sound/soc-component.h>
#include <sound/soc-dapm.h>
#include <sound/soc-dpcm.h>
#include <sound/pcm.h>
#include <sound/pcm_params.h>

#include "msm-pcm-routing.h"

/*
 * Codec-side interface, provided by the rainier_wcd9310 audio extension
 * (the tabla_rx1 DAI + the LINEOUT/RX_BIAS/LDO_H widgets + the gain controls).
 * Programs the codec's clock block for the 12.288 MHz speaker MCLK.
 */
int tabla_mclk_enable(struct snd_soc_component *component, int on, bool force);

#define RAINIER_SND_RX_CH	1	/* mono speaker */
#define RAINIER_SND_MCLK_HZ	12288000	/* TABLA_EXT_CLK_RATE of msm8960.c */
#define RAINIER_SND_CODEC	"rainier-wcd9310"
#define RAINIER_SND_CODEC_DAI	"tabla_rx1"
#define RAINIER_SND_CODEC_TX_DAI "tabla_tx1"

static struct clk *rainier_snd_mclk;
static DEFINE_MUTEX(rainier_snd_mclk_lock);
static int rainier_snd_mclk_users;
/* the codec component of the back end, captured in rainier_snd_rx_init()
 * for the MCLK supply event (7.3.8 DAPM widgets carry no component) */
static struct snd_soc_component *rainier_snd_codec;

static int rainier_snd_mclk_set(struct snd_soc_component *component, int on)
{
	int rc = 0;

	mutex_lock(&rainier_snd_mclk_lock);
	if (on) {
		if (rainier_snd_mclk_users++ == 0) {
			if (IS_ERR_OR_NULL(rainier_snd_mclk)) {
				pr_err("no codec master clock (osr_clk of the cpu_dai)\n");
				rainier_snd_mclk_users--;
				rc = -ENODEV;
				goto out;
			}
			rc = clk_set_rate(rainier_snd_mclk, RAINIER_SND_MCLK_HZ);
			if (!rc)
				rc = clk_prepare_enable(rainier_snd_mclk);
			if (rc) {
				pr_err("codec master clock: %d\n", rc);
				rainier_snd_mclk_users--;
				goto out;
			}
			tabla_mclk_enable(component, 1, true);
			pr_info("codec master clock on (12.288 MHz)\n");
		}
	} else if (rainier_snd_mclk_users > 0 && --rainier_snd_mclk_users == 0) {
		tabla_mclk_enable(component, 0, true);
		clk_disable_unprepare(rainier_snd_mclk);
		pr_info("codec master clock off\n");
	}
out:
	mutex_unlock(&rainier_snd_mclk_lock);
	return rc;
}

/*
 * The codec must be clocked before its SLIMbus port is opened: CAF opens the
 * port from the "SLIM RX1" widget, after the MCLK supply.  Here the port opens
 * in hw_params, before DAPM runs, so hold MCLK from hw_params to shutdown.
 */
static bool rainier_snd_mclk_held[2];	/* per stream, under its back end's pcm mutex */

static int rainier_snd_mclk_hold(int stream)
{
	int rc = 0;

	if (!rainier_snd_mclk_held[stream]) {
		rc = rainier_snd_mclk_set(rainier_snd_codec, 1);
		rainier_snd_mclk_held[stream] = !rc;
	}
	return rc;
}

static void rainier_snd_mclk_release(int stream)
{
	if (rainier_snd_mclk_held[stream]) {
		rainier_snd_mclk_held[stream] = false;
		rainier_snd_mclk_set(rainier_snd_codec, 0);
	}
}

static int rainier_snd_mclk_event(struct snd_soc_dapm_widget *w,
			      struct snd_kcontrol *kcontrol, int event)
{
	switch (event) {
	case SND_SOC_DAPM_PRE_PMU:
		return rainier_snd_mclk_set(rainier_snd_codec, 1);
	case SND_SOC_DAPM_POST_PMD:
		return rainier_snd_mclk_set(rainier_snd_codec, 0);
	}
	return 0;
}

/*
 * The amplifier (PM GPIO 18, driven by rainier_slim_ctrl.c): on while both
 * speaker widgets are powered and a stream runs through the back end
 * (bb2droid 0089).  DAPM powers the speakers after the LINEOUT PAs and down
 * before them, so the POST_PMU event comes after the PAs are up and the
 * PRE_PMD event before they go down; the back end's prepare/shutdown say
 * whether a stream runs (shutdown comes before the back end's DAPM stop).
 */
static DEFINE_MUTEX(rainier_snd_amp_lock);
static unsigned int rainier_snd_spk_up;	/* bit 1 "Ext Spk Pos", bit 2 "Ext Spk Neg" */
static bool rainier_snd_stream;

/* rainier_snd_amp_lock held. */
static void rainier_snd_amp_update(bool settle)
{
	rainier_amp_dapm(rainier_snd_spk_up == 3 && rainier_snd_stream, settle);
}

static int rainier_snd_spk_event(struct snd_soc_dapm_widget *w,
				 struct snd_kcontrol *kcontrol, int event)
{
	unsigned int bit = strcmp(w->name, "Ext Spk Neg") ? 1 : 2;

	mutex_lock(&rainier_snd_amp_lock);
	if (SND_SOC_DAPM_EVENT_ON(event))
		rainier_snd_spk_up |= bit;
	else
		rainier_snd_spk_up &= ~bit;
	rainier_snd_amp_update(SND_SOC_DAPM_EVENT_ON(event));
	mutex_unlock(&rainier_snd_amp_lock);
	return 0;
}

static const struct snd_soc_dapm_widget rainier_snd_widgets[] = {
	SND_SOC_DAPM_SUPPLY("MCLK", SND_SOC_NOPM, 0, 0, rainier_snd_mclk_event,
			    SND_SOC_DAPM_PRE_PMU | SND_SOC_DAPM_POST_PMD),
	/* the amplifier's inputs; the event switches the amplifier (see above) */
	SND_SOC_DAPM_SPK("Ext Spk Pos", rainier_snd_spk_event),
	SND_SOC_DAPM_SPK("Ext Spk Neg", rainier_snd_spk_event),
};

static const struct snd_soc_dapm_route rainier_snd_routes[] = {
	{"RX_BIAS", NULL, "MCLK"},
	{"LDO_H", NULL, "MCLK"},
	{"Ext Spk Pos", NULL, "LINEOUT2"},
	{"Ext Spk Neg", NULL, "LINEOUT4"},
};

/*
 * The card-level DAPM routes that stitch the front end to the back end and
 * the back end to the speaker path.  These ride in the card's .dapm_routes
 * (added by soc_card_bind after every component - and so every auto-created
 * DAI widget - is probed), because they cross component DAPM contexts:
 * snd_soc_dapm_add_route() looks the widgets up by name over the whole card
 * (favoured in-context, falling back to other contexts), while the automatic
 * snd_soc_dapm_link_dai_widgets() only ever links within one context.
 *
 * The CAF msm-pcm-routing.c bridges FE<->BE with AIF_IN("MM_DL1") + a DAPM
 * mixer + AIF_OUT("SLIMBUS_0_RX") and its own patched kernel's .aif_name
 * hook; neither the hook (not in 7.3.8) nor a register-backed mixer path
 * (this routing component has no regmap) is available here, so the bridge is
 * the plain static route FE DAI -> BE DAI instead.  A route with a NULL
 * control gets path->connect = 1 (dapm_add_path), so it is always walked.
 *
 *   FE DAI -> BE DAI: gives dpcm_fe_dai_open's dpcm_path_get() a path to
 *      a BE-owned widget (dpcm_end_walk_at_be stops the walk there), so
 *      dpcm_add_paths() connects the back end instead of failing with
 *      "no backend DAIs enabled".
 * The way from the codec's DAI to LINEOUT2/4, and RX_BIAS on the DACs, are the
 * codec driver's own routes; its two muxes ("RX5 MIX1 INP1" = RX1 and "RX6 DSM
 * MUX" = DSM_INV) must be set or the path stays down.
 */
static const struct snd_soc_dapm_route rainier_snd_card_routes[] = {
	{"SLIMBUS_0_RX Playback", NULL, "MultiMedia1 Playback"},
	{"MultiMedia1 Capture", NULL, "SLIMBUS_0_TX Capture"},
};

static int rainier_snd_rx_init(struct snd_soc_pcm_runtime *rtd)
{
	struct snd_soc_component *component = snd_soc_rtd_to_codec(rtd, 0)->component;
	struct snd_soc_dapm_context *dapm = component->dapm;

	rainier_snd_codec = component;
	snd_soc_dapm_new_controls(dapm, rainier_snd_widgets,
				  ARRAY_SIZE(rainier_snd_widgets));
	snd_soc_dapm_add_routes(dapm, rainier_snd_routes,
				ARRAY_SIZE(rainier_snd_routes));
	snd_soc_dapm_enable_pin(dapm, "Ext Spk Pos");
	snd_soc_dapm_enable_pin(dapm, "Ext Spk Neg");
	snd_soc_dapm_sync(dapm);
	rainier_snd_mclk = clk_get(snd_soc_rtd_to_cpu(rtd, 0)->dev, "osr_clk");
	if (IS_ERR(rainier_snd_mclk)) {
		pr_err("osr_clk of %s: %ld\n",
		       dev_name(snd_soc_rtd_to_cpu(rtd, 0)->dev),
		       PTR_ERR(rainier_snd_mclk));
		rainier_snd_mclk = NULL;
	}
	return 0;
}

static int rainier_snd_rx_fixup(struct snd_soc_pcm_runtime *rtd,
				struct snd_pcm_hw_params *params)
{
	struct snd_interval *rate = hw_param_interval(params,
					SNDRV_PCM_HW_PARAM_RATE);
	struct snd_interval *channels = hw_param_interval(params,
					SNDRV_PCM_HW_PARAM_CHANNELS);

	rate->min = rate->max = 48000;
	channels->min = channels->max = RAINIER_SND_RX_CH;
	return 0;
}

/*
 * The SLIMbus channel numbers: the codec's, given to the DSP's AFE port too
 * (msm8960_hw_params does the same).  The codec DAI's channel map (its SLIMbus
 * physical channels) is mirrored onto the cpu_dai so the DSP streams on the
 * channels the codec actually listens on.
 */
static int rainier_snd_rx_hw_params(struct snd_pcm_substream *substream,
				struct snd_pcm_hw_params *params)
{
	struct snd_soc_pcm_runtime *rtd = substream->private_data;
	unsigned int rx_ch[8], tx_ch[16];
	unsigned int rx_ch_cnt = 0, tx_ch_cnt = 0;
	int rc;

	if (substream->stream != SNDRV_PCM_STREAM_PLAYBACK)
		return -EINVAL;
	rc = snd_soc_dai_get_channel_map(snd_soc_rtd_to_codec(rtd, 0),
					 &tx_ch_cnt, tx_ch, &rx_ch_cnt, rx_ch);
	if (!rc)
		rc = snd_soc_dai_set_channel_map(snd_soc_rtd_to_cpu(rtd, 0),
						 0, 0, RAINIER_SND_RX_CH, rx_ch);
	if (!rc)
		rc = snd_soc_dai_set_channel_map(snd_soc_rtd_to_codec(rtd, 0),
						 0, 0, RAINIER_SND_RX_CH, rx_ch);
	pr_info("SLIMBUS_0_RX: %u channel(s), SLIMbus channel %u: %d\n",
		RAINIER_SND_RX_CH, rx_ch_cnt ? rx_ch[0] : 0, rc);
	return rc ? rc : rainier_snd_mclk_hold(substream->stream);
}

/* The back end's prepare: before DAPM starts the stream; the path may
 * already be up. */
static int rainier_snd_rx_prepare(struct snd_pcm_substream *substream)
{
	mutex_lock(&rainier_snd_amp_lock);
	rainier_snd_stream = true;
	rainier_snd_amp_update(false);
	mutex_unlock(&rainier_snd_amp_lock);
	return 0;
}

/* The back end's shutdown (the stream's close): before DAPM stops the
 * stream, so the amplifier goes off before the PAs do. */
static void rainier_snd_rx_shutdown(struct snd_pcm_substream *substream)
{
	mutex_lock(&rainier_snd_amp_lock);
	rainier_snd_stream = false;
	rainier_snd_amp_update(false);
	mutex_unlock(&rainier_snd_amp_lock);
	rainier_snd_mclk_release(substream->stream);
}

static struct snd_soc_ops rainier_snd_rx_ops = {
	.hw_params = rainier_snd_rx_hw_params,
	.prepare = rainier_snd_rx_prepare,
	.shutdown = rainier_snd_rx_shutdown,
};

/* The microphone's back end: the codec's channel, given to the DSP's port. */
static int rainier_snd_tx_hw_params(struct snd_pcm_substream *substream,
				    struct snd_pcm_hw_params *params)
{
	struct snd_soc_pcm_runtime *rtd = substream->private_data;
	unsigned int rx_ch[8], tx_ch[16];
	unsigned int rx_ch_cnt = 0, tx_ch_cnt = 0;
	int rc;

	rc = snd_soc_dai_get_channel_map(snd_soc_rtd_to_codec(rtd, 0),
					 &tx_ch_cnt, tx_ch, &rx_ch_cnt, rx_ch);
	if (!rc)
		rc = snd_soc_dai_set_channel_map(snd_soc_rtd_to_cpu(rtd, 0),
						 tx_ch_cnt, tx_ch, 0, NULL);
	pr_info("SLIMBUS_0_TX: SLIMbus channel %u: %d\n",
		tx_ch_cnt ? tx_ch[0] : 0, rc);
	return rc ? rc : rainier_snd_mclk_hold(substream->stream);
}

static void rainier_snd_tx_shutdown(struct snd_pcm_substream *substream)
{
	rainier_snd_mclk_release(substream->stream);
}

static const struct snd_soc_ops rainier_snd_tx_ops = {
	.hw_params = rainier_snd_tx_hw_params,
	.shutdown = rainier_snd_tx_shutdown,
};

/*
 * The links, in the 7.3.8 component-array form.  The identifiers that were
 * the 3.4 be_id ride in the link's .id (msm-pcm-routing.h).
 */
static struct snd_soc_dai_link_component rainier_fe_cpus[] = {
	{ .dai_name = "MultiMedia1" },
};
static struct snd_soc_dai_link_component rainier_fe_codecs[] = {
	{ .name = "snd-soc-dummy", .dai_name = "snd-soc-dummy-dai" },
};
static struct snd_soc_dai_link_component rainier_fe_platforms[] = {
	{ .name = "msm-pcm-dsp" },
};

static struct snd_soc_dai_link_component rainier_be_cpus[] = {
	{ .dai_name = "msm-dai-q6.16384" },
};
static struct snd_soc_dai_link_component rainier_be_codecs[] = {
	{ .name = RAINIER_SND_CODEC, .dai_name = RAINIER_SND_CODEC_DAI },
};
static struct snd_soc_dai_link_component rainier_be_platforms[] = {
	{ .name = "msm-pcm-routing" },
};

static struct snd_soc_dai_link_component rainier_be_tx_cpus[] = {
	{ .dai_name = "msm-dai-q6.16385" },
};
static struct snd_soc_dai_link_component rainier_be_tx_codecs[] = {
	{ .name = RAINIER_SND_CODEC, .dai_name = RAINIER_SND_CODEC_TX_DAI },
};

static struct snd_soc_dai_link rainier_snd_links[] = {
	{
		.name = "Q5 Media1",
		.stream_name = "MultiMedia1",
		.cpus = rainier_fe_cpus,
		.num_cpus = 1,
		.codecs = rainier_fe_codecs,
		.num_codecs = 1,
		.platforms = rainier_fe_platforms,
		.num_platforms = 1,
		.dynamic = 1,
		.trigger = {SND_SOC_DPCM_TRIGGER_POST, SND_SOC_DPCM_TRIGGER_POST},
		.id = MSM_FRONTEND_DAI_MULTIMEDIA1,
		.ignore_suspend = 1,
		.ignore_pmdown_time = 1,
	},
	{
		.name = LPASS_BE_SLIMBUS_0_RX,
		.stream_name = "Slimbus Playback",
		.cpus = rainier_be_cpus,
		.num_cpus = 1,
		.codecs = rainier_be_codecs,
		.num_codecs = 1,
		.platforms = rainier_be_platforms,
		.num_platforms = 1,
		.id = MSM_BACKEND_DAI_SLIMBUS_0_RX,
		.no_pcm = 1,
		.init = rainier_snd_rx_init,
		.be_hw_params_fixup = rainier_snd_rx_fixup,
		.ops = &rainier_snd_rx_ops,
		.ignore_pmdown_time = 1,
	},
	/* its DAIs come from the same components as the speaker's, so the card
	 * never waits for the microphone alone */
	{
		.name = LPASS_BE_SLIMBUS_0_TX,
		.stream_name = "Slimbus Capture",
		.cpus = rainier_be_tx_cpus,
		.num_cpus = 1,
		.codecs = rainier_be_tx_codecs,
		.num_codecs = 1,
		.platforms = rainier_be_platforms,
		.num_platforms = 1,
		.id = MSM_BACKEND_DAI_SLIMBUS_0_TX,
		.no_pcm = 1,
		.be_hw_params_fixup = rainier_snd_rx_fixup,
		.ops = &rainier_snd_tx_ops,
	},
};

static bool rainier_snd_is_gain(const char *name)
{
	return strstr(name, "Volume") || strstr(name, "Gain");
}

static const struct {
	const char *name;
	int max;
} rainier_snd_caps[] = {
	{ "LINEOUT2 Volume", 8 },
	{ "LINEOUT4 Volume", 8 },
	{ "RX5 Digital Volume", 84 },
};

/* Every gain control at its lowest value; called once the card is complete. */
static int rainier_snd_gains_down(struct snd_soc_card *card)
{
	struct snd_card *sc = card->snd_card;
	struct snd_ctl_elem_value *v;
	struct snd_ctl_elem_info *info;
	struct snd_kcontrol *k;
	int n = 0, fail = 0, i, rc;

	/*
	 * Caps, as bb2droid keeps them: the speaker must not be driven harder
	 * than BB10 does (LINEOUT 8 of 12) nor digitally above 0 dB (84).
	 */
	for (i = 0; i < ARRAY_SIZE(rainier_snd_caps); i++) {
		rc = snd_soc_limit_volume(card, rainier_snd_caps[i].name,
					  rainier_snd_caps[i].max);
		if (rc) {
			pr_err("cannot cap '%s': %d - no card without its caps\n",
			       rainier_snd_caps[i].name, rc);
			return rc;
		}
	}

	v = kzalloc(sizeof(*v), GFP_KERNEL);
	info = kzalloc(sizeof(*info), GFP_KERNEL);
	if (!v || !info) {
		kfree(v);
		kfree(info);
		return -ENOMEM;
	}
	down_read(&sc->controls_rwsem);
	list_for_each_entry(k, &sc->controls, list) {
		if (!rainier_snd_is_gain(k->id.name) || !k->info || !k->put)
			continue;
		memset(info, 0, sizeof(*info));
		info->id = k->id;
		rc = k->info(k, info);
		if (rc || info->type != SNDRV_CTL_ELEM_TYPE_INTEGER) {
			pr_info("gain control '%s' left alone (type %d, %d)\n",
				k->id.name, info->type, rc);
			continue;
		}
		memset(v, 0, sizeof(*v));
		v->id = k->id;
		for (i = 0; i < info->count && i < ARRAY_SIZE(v->value.integer.value); i++)
			v->value.integer.value[i] = info->value.integer.min;
		rc = k->put(k, v);
		if (rc < 0) {
			fail++;
			pr_err("gain control '%s': setting %ld failed %d\n",
			       k->id.name, info->value.integer.min, rc);
		} else {
			n++;
			pr_info("gain control '%s' = %ld (lowest of %ld..%ld)\n",
				k->id.name, info->value.integer.min,
				info->value.integer.min, info->value.integer.max);
		}
	}
	up_read(&sc->controls_rwsem);
	kfree(v);
	kfree(info);
	pr_info("%d gain control(s) at their lowest value, %d failed; the amplifier follows the speaker path (PM GPIO 18)\n",
		n, fail);
	return 0;
}

/* non-static: the M1.2c-5c in-kernel stream test (rainier_audio_apr.c)
 * polls rainier_snd_card.probed and opens the front end's PCM through it */
struct snd_soc_card rainier_snd_card = {
	.name = "rainier-q20-classic-snd",
	.dai_link = rainier_snd_links,
	.num_links = ARRAY_SIZE(rainier_snd_links),
	.dapm_routes = rainier_snd_card_routes,
	.num_dapm_routes = ARRAY_SIZE(rainier_snd_card_routes),
	.late_probe = rainier_snd_gains_down,
};

static int rainier_snd_probe(struct platform_device *pdev)
{
	int rc;

	rainier_snd_card.dev = &pdev->dev;
	rc = snd_soc_register_card(&rainier_snd_card);
	dev_info(&pdev->dev,
		 "card registered: %d (it completes when the codec, the DSP's DAIs and the PCM platforms are there)\n",
		 rc);
	return rc;
}

static struct platform_driver rainier_snd_driver = {
	.probe = rainier_snd_probe,
	.driver = {
		.name = "rainier-q20-classic-snd",
		.owner = THIS_MODULE,
	},
};

static int __init rainier_snd_init(void)
{
	struct platform_device *pdev;
	int rc;

	rc = platform_driver_register(&rainier_snd_driver);
	if (rc)
		return rc;

	/*
	 * The card's platform device (the board glue).  Registering it probes
	 * the driver; snd_soc_register_card() then completes when the codec
	 * (bound through the SLIMbus enumeration), the DSP's back-end DAI and
	 * the PCM platforms are all present.  The 7.3.8 ASoC core parks the
	 * card on unbind_card_list and re-binds it as each component registers
	 * (soc_component_add -> call_soc_bind_card), so no "wait for the DSP +
	 * codec" ordering glue is needed - the card binds itself once the last
	 * component arrives.
	 */
	pdev = platform_device_register_simple("rainier-q20-classic-snd", -1,
					       NULL, 0);
	if (IS_ERR(pdev)) {
		platform_driver_unregister(&rainier_snd_driver);
		return PTR_ERR(pdev);
	}
	return 0;
}
module_init(rainier_snd_init);

MODULE_DESCRIPTION("BlackBerry Q5 speaker card through the audio DSP");
MODULE_LICENSE("GPL v2");