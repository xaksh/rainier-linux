// SPDX-License-Identifier: GPL-2.0-only
/*
 * rainier_pcm_routing.c - the back-end routing component of the Q5 speaker
 * card (M1.2c-5c, CONFIG_RAINIER_PCM_ROUTING): the "msm-pcm-routing"
 * platform component of the SLIMBUS_0_RX back-end link.
 *
 * Ported from the LineageOS msm8x60 msm-pcm-routing.c down to the one back
 * end and one front end the Q5 speaker card has - SLIMBUS_0_RX (AFE port
 * 0x4000) and MultiMedia1:
 *
 *  - the mixer control "SLIMBUS_0_RX Audio Mixer MultiMedia1" (off at boot,
 *    as bb2droid's q20-classic.c leaves it) turns the route on/off: on it
 *    sets the front end's bit in the back end's fe_sessions and, when the
 *    back end is active and the front end's DSP stream is registered,
 *    admOpens the COPP and builds the DSP's routing matrix; off it closes
 *    the COPP again;
 *  - the back end's PCM callbacks (the 3.4 msm_routing_pcm_ops, now
 *    component callbacks - 7.3.8 has no snd_soc_platform_driver):
 *    hw_params records the back end's rate/channels, prepare marks the back
 *    end active and admOpens every routed front end, close admCloses them
 *    and marks the back end idle;
 *  - the front end registers its DSP stream through
 *    msm_pcm_routing_reg_phy_stream() (rainier_pcm_dsp.c calls it from its
 *    open, with the DAI link's .id in place of the 3.4 be_id).
 *
 * SLIMBUS_0_TX (0x4001, the microphone) runs the same code the other way, with
 * the control "MultiMedia1 Mixer SLIM_0_TX".
 *
 * Dropped from the 3.4 original: voice (q6voice), EQ, SRS, the FM/LPA/
 * compressed/secondary volumes, the pseudo-stream API, the DAPM widget-list
 * coupling of the mixer controls (the card's DAPM path is powered from the
 * stream's own widgets) and every back end but the two SLIMBUS_0 ones.
 *
 * The ADM COPP topology is the ACDB stand-in (DEFAULT_COPP_TOPOLOGY,
 * 0x00010be3) - no ACDB on this board; the Boot #58 -22 on the proof run's
 * adm_open was the SLIMbus manager not being up yet, which the card's
 * ordering (codec enumerated before the stream runs) fixes.
 */
#define pr_fmt(fmt) "rainier: routing: " fmt

#include <linux/init.h>
#include <linux/mutex.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <sound/soc.h>
#include <sound/soc-component.h>
#include <sound/control.h>
#include <sound/pcm.h>

#include "msm-pcm-routing.h"
#include "rainier_q6adm.h"
#include "rainier_q6afe.h"
#include "rainier_apr_audio.h"	/* DEFAULT_COPP_TOPOLOGY */

struct rainier_bedai {
	u16 port_id;		/* AFE port ID */
	u8 active;		/* the back end is admOpened */
	unsigned long fe_sessions;	/* the front ends routed to it */
	unsigned int sample_rate;
	unsigned int channel;
	bool perf_mode;
};

struct rainier_fdai {
	u16 be_srate;		/* the back end's rate at the last route change */
	int strm_id;		/* the front end's ASM stream ID */
};

#define RAINIER_INVALID_SESSION (-1)
#define RAINIER_SESSION_TYPE_RX 0
#define RAINIER_SESSION_TYPE_TX 1

static struct mutex routing_lock;
static struct rainier_bedai rainier_bedais[MSM_BACKEND_DAI_MAX];
static struct rainier_fdai rainier_fe_dais[MSM_FRONTEND_DAI_MAX][2];

/*
 * msm_pcm_routing_build_matrix (msm-pcm-routing.c): the DSP's routing
 * matrix maps the front end's stream onto every active back end the front
 * end is routed to.  With one back end this is the single COPP id; the
 * RX-only port keeps the 3.4 shape (the TX path is not built).
 */
static void rainier_pcm_routing_build_matrix(int fedai_id, int dspst_id,
					     int path_type)
{
	int i, port_type;
	struct route_payload payload;

	payload.num_copps = 0;
	port_type = (path_type == ADM_PATH_PLAYBACK ?
		MSM_AFE_PORT_TYPE_RX : MSM_AFE_PORT_TYPE_TX);

	for (i = 0; i < MSM_BACKEND_DAI_MAX; i++) {
		if (afe_get_port_type(rainier_bedais[i].port_id) == port_type &&
		    rainier_bedais[i].active &&
		    test_bit(fedai_id, &rainier_bedais[i].fe_sessions))
			payload.copp_ids[payload.num_copps++] =
				rainier_bedais[i].port_id;
	}

	if (payload.num_copps) {
		int mrc = adm_matrix_map(dspst_id, path_type,
			payload.num_copps, payload.copp_ids, 0);
		pr_info("build_matrix: FE %d strm %d -> %d copp(s), map rc=%d\n",
			fedai_id, dspst_id, payload.num_copps, mrc);
	} else {
		pr_info("build_matrix: FE %d strm %d -> no active copp\n",
			fedai_id, dspst_id);
	}
}

/*
 * msm_pcm_routing_reg_phy_stream (msm-pcm-routing.c): the front end
 * registers its DSP stream.  When the back end it routes to is already
 * active (prepared) and the route is on, the COPP opens here; otherwise the
 * back end's prepare does it when it starts.
 */
void msm_pcm_routing_reg_phy_stream(int fedai_id, bool perf_mode,
				    int dspst_id, int stream_type)
{
	int i, session_type, path_type, port_type;
	struct route_payload payload;

	if (fedai_id < 0 || fedai_id >= MSM_FRONTEND_DAI_MAX) {
		pr_err("bad MM ID %d\n", fedai_id);
		return;
	}

	if (stream_type == SNDRV_PCM_STREAM_PLAYBACK) {
		session_type = RAINIER_SESSION_TYPE_RX;
		path_type = ADM_PATH_PLAYBACK;
		port_type = MSM_AFE_PORT_TYPE_RX;
	} else {
		session_type = RAINIER_SESSION_TYPE_TX;
		path_type = ADM_PATH_LIVE_REC;
		port_type = MSM_AFE_PORT_TYPE_TX;
	}

	mutex_lock(&routing_lock);

	payload.num_copps = 0;
	rainier_fe_dais[fedai_id][session_type].strm_id = dspst_id;
	pr_info("reg_phy_stream: FE %d strm %d (stream %d)\n", fedai_id,
		dspst_id, stream_type);
	for (i = 0; i < MSM_BACKEND_DAI_MAX; i++) {
		if (test_bit(fedai_id, &rainier_bedais[i].fe_sessions))
			rainier_bedais[i].perf_mode = perf_mode;
		if (afe_get_port_type(rainier_bedais[i].port_id) == port_type &&
		    rainier_bedais[i].active &&
		    test_bit(fedai_id, &rainier_bedais[i].fe_sessions)) {
			int orc = adm_open(rainier_bedais[i].port_id,
					path_type,
					rainier_bedais[i].sample_rate,
					rainier_bedais[i].channel,
					DEFAULT_COPP_TOPOLOGY);
			pr_info("reg_phy_stream: BE %x already active - adm_open rc=%d\n",
				rainier_bedais[i].port_id, orc);
			payload.copp_ids[payload.num_copps++] =
				rainier_bedais[i].port_id;
		}
	}
	if (payload.num_copps)
		adm_matrix_map(dspst_id, path_type,
			payload.num_copps, payload.copp_ids, 0);

	mutex_unlock(&routing_lock);
}

/* msm_pcm_routing_dereg_phy_stream (msm-pcm-routing.c). */
void msm_pcm_routing_dereg_phy_stream(int fedai_id, int stream_type)
{
	int i, port_type, session_type;

	if (fedai_id < 0 || fedai_id >= MSM_FRONTEND_DAI_MAX) {
		pr_err("bad MM ID %d\n", fedai_id);
		return;
	}

	if (stream_type == SNDRV_PCM_STREAM_PLAYBACK) {
		port_type = MSM_AFE_PORT_TYPE_RX;
		session_type = RAINIER_SESSION_TYPE_RX;
	} else {
		port_type = MSM_AFE_PORT_TYPE_TX;
		session_type = RAINIER_SESSION_TYPE_TX;
	}

	mutex_lock(&routing_lock);

	for (i = 0; i < MSM_BACKEND_DAI_MAX; i++) {
		if (afe_get_port_type(rainier_bedais[i].port_id) == port_type &&
		    rainier_bedais[i].active &&
		    test_bit(fedai_id, &rainier_bedais[i].fe_sessions))
			adm_close(rainier_bedais[i].port_id);
	}

	rainier_fe_dais[fedai_id][session_type].strm_id =
		RAINIER_INVALID_SESSION;
	rainier_fe_dais[fedai_id][session_type].be_srate = 0;
	mutex_unlock(&routing_lock);
}

/* msm_pcm_routing_route_is_set (msm-pcm-routing.c). */
static bool rainier_pcm_routing_route_is_set(u16 be_id, u16 fe_id)
{
	if (fe_id >= MSM_FRONTEND_DAI_MAX)
		return false;
	return test_bit(fe_id, &rainier_bedais[be_id].fe_sessions);
}

/*
 * msm_pcm_routing_process_audio (msm-pcm-routing.c): the mixer control's
 * on/off.  On: set the route; when the back end is active and the front
 * end's stream is registered, admOpen + rebuild the matrix.  Off: the
 * reverse.  The 3.4's voice/EQ/SRS/be_srate-flush paths are not built (one
 * RX back end, no voice).
 */
static void rainier_pcm_routing_process_audio(u16 reg, u16 val, int set)
{
	int session_type, path_type;

	if (val >= MSM_FRONTEND_DAI_MAX) {
		pr_err("bad MM ID %u\n", val);
		return;
	}

	if (afe_get_port_type(rainier_bedais[reg].port_id) ==
	    MSM_AFE_PORT_TYPE_RX) {
		session_type = RAINIER_SESSION_TYPE_RX;
		path_type = ADM_PATH_PLAYBACK;
	} else {
		session_type = RAINIER_SESSION_TYPE_TX;
		path_type = ADM_PATH_LIVE_REC;
	}

	mutex_lock(&routing_lock);

	if (set) {
		set_bit(val, &rainier_bedais[reg].fe_sessions);
		if (rainier_bedais[reg].active &&
		    rainier_fe_dais[val][session_type].strm_id !=
			RAINIER_INVALID_SESSION) {
			adm_open(rainier_bedais[reg].port_id, path_type,
				 rainier_bedais[reg].sample_rate,
				 rainier_bedais[reg].channel,
				 DEFAULT_COPP_TOPOLOGY);
			rainier_pcm_routing_build_matrix(val,
				rainier_fe_dais[val][session_type].strm_id,
				path_type);
		}
	} else {
		clear_bit(val, &rainier_bedais[reg].fe_sessions);
		if (rainier_bedais[reg].active &&
		    rainier_fe_dais[val][session_type].strm_id !=
			RAINIER_INVALID_SESSION) {
			rainier_fe_dais[val][session_type].be_srate =
				rainier_bedais[reg].sample_rate;
			adm_close(rainier_bedais[reg].port_id);
			rainier_pcm_routing_build_matrix(val,
				rainier_fe_dais[val][session_type].strm_id,
				path_type);
		}
	}

	mutex_unlock(&routing_lock);
}

/* msm_routing_get_audio_mixer (msm-pcm-routing.c), without the DAPM chip. */
static int rainier_routing_get_audio_mixer(struct snd_kcontrol *kcontrol,
					   struct snd_ctl_elem_value *ucontrol)
{
	struct soc_mixer_control *mc =
		(struct soc_mixer_control *)kcontrol->private_value;

	if (test_bit(mc->shift, &rainier_bedais[mc->reg].fe_sessions))
		ucontrol->value.integer.value[0] = 1;
	else
		ucontrol->value.integer.value[0] = 0;

	return 0;
}

/* msm_routing_put_audio_mixer (msm-pcm-routing.c), without the DAPM chip. */
static int rainier_routing_put_audio_mixer(struct snd_kcontrol *kcontrol,
					   struct snd_ctl_elem_value *ucontrol)
{
	struct soc_mixer_control *mc =
		(struct soc_mixer_control *)kcontrol->private_value;

	if (ucontrol->value.integer.value[0] &&
	    !rainier_pcm_routing_route_is_set(mc->reg, mc->shift))
		rainier_pcm_routing_process_audio(mc->reg, mc->shift, 1);
	else if (!ucontrol->value.integer.value[0] &&
		 rainier_pcm_routing_route_is_set(mc->reg, mc->shift))
		rainier_pcm_routing_process_audio(mc->reg, mc->shift, 0);

	return 1;
}

static const struct snd_kcontrol_new rainier_routing_controls[] = {
	SOC_SINGLE_EXT("SLIMBUS_0_RX Audio Mixer MultiMedia1",
		       MSM_BACKEND_DAI_SLIMBUS_0_RX,
		       MSM_FRONTEND_DAI_MULTIMEDIA1, 1, 0,
		       rainier_routing_get_audio_mixer,
		       rainier_routing_put_audio_mixer),
	SOC_SINGLE_EXT("MultiMedia1 Mixer SLIM_0_TX",
		       MSM_BACKEND_DAI_SLIMBUS_0_TX,
		       MSM_FRONTEND_DAI_MULTIMEDIA1, 1, 0,
		       rainier_routing_get_audio_mixer,
		       rainier_routing_put_audio_mixer),
};

/* ---- the back end's PCM callbacks (msm_routing_pcm_ops) -------------------- */

/*
 * 7.3.8 has no snd_soc_platform_driver: these are the back-end component's
 * PCM callbacks.  substream->private_data is the back-end runtime, and the
 * back-end id is the DAI link's .id (the 3.4 be_id is gone).
 */
static int rainier_routing_hw_params(struct snd_soc_component *component,
				     struct snd_pcm_substream *substream,
				     struct snd_pcm_hw_params *params)
{
	struct snd_soc_pcm_runtime *rtd = substream->private_data;
	unsigned int be_id = rtd->dai_link->id;

	if (be_id >= MSM_BACKEND_DAI_MAX) {
		pr_err("unexpected back-end id %d\n", be_id);
		return -EINVAL;
	}

	mutex_lock(&routing_lock);
	rainier_bedais[be_id].sample_rate = params_rate(params);
	rainier_bedais[be_id].channel = params_channels(params);
	mutex_unlock(&routing_lock);
	return 0;
}

static int rainier_routing_close(struct snd_soc_component *component,
				 struct snd_pcm_substream *substream)
{
	struct snd_soc_pcm_runtime *rtd = substream->private_data;
	unsigned int be_id = rtd->dai_link->id;
	int i, session_type;
	struct rainier_bedai *bedai;

	if (be_id >= MSM_BACKEND_DAI_MAX) {
		pr_err("unexpected back-end id %d\n", be_id);
		return -EINVAL;
	}

	bedai = &rainier_bedais[be_id];
	session_type = (substream->stream == SNDRV_PCM_STREAM_PLAYBACK ?
		RAINIER_SESSION_TYPE_RX : RAINIER_SESSION_TYPE_TX);

	mutex_lock(&routing_lock);

	for_each_set_bit(i, &bedai->fe_sessions, MSM_FRONTEND_DAI_MAX) {
		if (rainier_fe_dais[i][session_type].strm_id !=
		    RAINIER_INVALID_SESSION) {
			rainier_fe_dais[i][session_type].be_srate =
				bedai->sample_rate;
			adm_close(bedai->port_id);
		}
	}

	bedai->active = 0;
	bedai->sample_rate = 0;
	bedai->channel = 0;
	bedai->perf_mode = false;
	mutex_unlock(&routing_lock);

	return 0;
}

static int rainier_routing_prepare(struct snd_soc_component *component,
				   struct snd_pcm_substream *substream)
{
	struct snd_soc_pcm_runtime *rtd = substream->private_data;
	unsigned int be_id = rtd->dai_link->id;
	int i, path_type, session_type;
	struct rainier_bedai *bedai;

	if (be_id >= MSM_BACKEND_DAI_MAX) {
		pr_err("unexpected back-end id %d\n", be_id);
		return -EINVAL;
	}

	bedai = &rainier_bedais[be_id];

	if (substream->stream == SNDRV_PCM_STREAM_PLAYBACK) {
		path_type = ADM_PATH_PLAYBACK;
		session_type = RAINIER_SESSION_TYPE_RX;
	} else {
		path_type = ADM_PATH_LIVE_REC;
		session_type = RAINIER_SESSION_TYPE_TX;
	}

	mutex_lock(&routing_lock);

	if (bedai->active == 1) {
		pr_info("prepare BE %x: already active, ignored\n",
			bedai->port_id);
		goto done;	/* ignore prepare when already active */
	}

	/*
	 * The AFE port is not started yet here; the 3.4 sets the active flag
	 * anyway on the notion that the DSP handles ADM starting before the
	 * AFE port (msm_pcm_routing_prepare's comment).
	 */
	bedai->active = 1;

	pr_info("prepare BE %x: rate %u ch %u path %d fe_sessions %lx\n",
		bedai->port_id, bedai->sample_rate, bedai->channel,
		path_type, bedai->fe_sessions);

	for_each_set_bit(i, &bedai->fe_sessions, MSM_FRONTEND_DAI_MAX) {
		if (rainier_fe_dais[i][session_type].strm_id !=
		    RAINIER_INVALID_SESSION) {
			int rc = adm_open(bedai->port_id, path_type,
					  bedai->sample_rate, bedai->channel,
					  DEFAULT_COPP_TOPOLOGY);

			pr_info("prepare BE %x: FE %d strm %d adm_open rc=%d\n",
				bedai->port_id, i,
				rainier_fe_dais[i][session_type].strm_id,
				rc);
			if (rc)
				pr_err("adm_open BE %x failed %d\n",
				       bedai->port_id, rc);
			rainier_pcm_routing_build_matrix(i,
				rainier_fe_dais[i][session_type].strm_id,
				path_type);
		} else {
			pr_err("prepare BE %x: FE %d routed but no stream registered\n",
				bedai->port_id, i);
		}
	}

done:
	mutex_unlock(&routing_lock);

	return 0;
}

/* msm_routing_check_backend_enabled (msm-pcm-routing.c). */
int msm_routing_check_backend_enabled(int fedai_id)
{
	int rc = 0;

	if (fedai_id >= MSM_FRONTEND_DAI_MAX)
		return -EINVAL;

	mutex_lock(&routing_lock);
	if (rainier_bedais[MSM_BACKEND_DAI_SLIMBUS_0_RX].active &&
	    test_bit(fedai_id,
		     &rainier_bedais[MSM_BACKEND_DAI_SLIMBUS_0_RX].fe_sessions))
		rc = 1;
	mutex_unlock(&routing_lock);

	return rc;
}

static const struct snd_soc_component_driver rainier_routing_component = {
	.name = "msm-pcm-routing",
	.controls = rainier_routing_controls,
	.num_controls = ARRAY_SIZE(rainier_routing_controls),
	.hw_params = rainier_routing_hw_params,
	.prepare = rainier_routing_prepare,
	.close = rainier_routing_close,
};

static int rainier_routing_probe(struct platform_device *pdev)
{
	int i;

	mutex_init(&routing_lock);
	for (i = 0; i < MSM_FRONTEND_DAI_MAX; i++) {
		rainier_fe_dais[i][RAINIER_SESSION_TYPE_RX].strm_id =
			RAINIER_INVALID_SESSION;
		rainier_fe_dais[i][RAINIER_SESSION_TYPE_TX].strm_id =
			RAINIER_INVALID_SESSION;
	}
	rainier_bedais[MSM_BACKEND_DAI_SLIMBUS_0_RX].port_id = SLIMBUS_0_RX;
	rainier_bedais[MSM_BACKEND_DAI_SLIMBUS_0_TX].port_id = SLIMBUS_0_TX;

	return devm_snd_soc_register_component(&pdev->dev,
					       &rainier_routing_component,
					       NULL, 0);
}

static struct platform_driver rainier_routing_platform = {
	.probe = rainier_routing_probe,
	.driver = {
		.name = "msm-pcm-routing",
		.owner = THIS_MODULE,
	},
};

static int __init rainier_routing_init(void)
{
	struct platform_device *pdev;
	int rc;

	rc = platform_driver_register(&rainier_routing_platform);
	if (rc)
		return rc;

	/*
	 * Self-create the platform device so this driver binds and registers
	 * the "msm-pcm-routing" component that the machine driver's back-end
	 * link waits for.  Same glue pattern rainier-q6-dai uses.
	 */
	pdev = platform_device_register_simple("msm-pcm-routing", -1, NULL, 0);
	if (IS_ERR(pdev)) {
		platform_driver_unregister(&rainier_routing_platform);
		return PTR_ERR(pdev);
	}
	return 0;
}
module_init(rainier_routing_init);

MODULE_DESCRIPTION("Rainier Q5 SLIMBUS_0_RX back-end routing (M1.2c-5c)");
MODULE_LICENSE("GPL v2");