/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * msm-pcm-routing.h - the routing identifiers and API of the Rainier Q5
 * speaker card (M1.2c-5c), stripped to the one front end and one back end
 * the card has.
 *
 * Ported from the LineageOS msm8x60 msm-pcm-routing.h (the tree bb2droid's
 * q20-classic.c builds on, pinned e52cfeaf) to what 7.3.8 keeps:
 *
 *  - the DAI link's be_id field is gone in 7.3.8, so the machine driver
 *    carries the same identifiers in the link's .id;
 *  - the voice/HDMI/MI2S/aux-PCM entries of both enums are dropped (the Q5
 *    speaker card has one front end and one back end);
 *  - the psthr/volume/LPA APIs are dropped (no pseudo streams, no ACDB).
 *
 * The routing driver (kernel/rainier_pcm_routing.c) and the front-end PCM
 * (kernel/rainier_pcm_dsp.c) share this header; it is copied next to the
 * sources into arch/arm/mach-qcom/ by scripts/build-sysadmin-kernel.sh.
 */
#ifndef _RAINIER_PCM_ROUTING_H
#define _RAINIER_PCM_ROUTING_H

/* Front-end identifiers (the DAI link's .id).  Kept at the CAF values so
 * the machine driver's be_id-era references still read true. */
enum {
	MSM_FRONTEND_DAI_MULTIMEDIA1 = 0,
	MSM_FRONTEND_DAI_MAX,
};

/* Back-end identifiers (the DAI link's .id). */
enum {
	MSM_BACKEND_DAI_PRI_I2S_RX = 0,
	MSM_BACKEND_DAI_PRI_I2S_TX,
	MSM_BACKEND_DAI_SLIMBUS_0_RX,
	MSM_BACKEND_DAI_SLIMBUS_0_TX,
	MSM_BACKEND_DAI_MAX,
};

/* The back-end's name in the DAI link (msm8960.c's LPASS_BE_SLIMBUS_0_RX). */
#define LPASS_BE_SLIMBUS_0_RX "SLIMBUS_0_RX"
#define LPASS_BE_SLIMBUS_0_TX "SLIMBUS_0_TX"

enum msm_pcm_routing_event {
	MSM_PCM_RT_EVT_BUF_RECFG,
	MSM_PCM_RT_EVT_DEVSWITCH,
	MSM_PCM_RT_EVT_MAX,
};

struct msm_pcm_routing_evt {
	void (*event_func)(enum msm_pcm_routing_event, void *);
	void *priv_data;
};

/*
 * The front end registers its DSP stream against the back end it wants
 * (msm-pcm-q6.c's msm_pcm_open does this with soc_prtd->dai_link->be_id;
 * 7.3.8 has no be_id, so it passes the link's .id).  The back end admOpens
 * the stream when the "SLIMBUS_0_RX Audio Mixer MultiMedia1" control turns
 * the route on, or when it starts while the route is already on.
 */
void msm_pcm_routing_reg_phy_stream(int fedai_id, bool perf_mode,
				    int dspst_id, int stream_type);
void msm_pcm_routing_dereg_phy_stream(int fedai_id, int stream_type);

/* Is the back end this front end routes to running (admOpened)? */
int msm_routing_check_backend_enabled(int fedai_id);

#endif /* _RAINIER_PCM_ROUTING_H */