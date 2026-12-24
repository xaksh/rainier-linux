// SPDX-License-Identifier: GPL-2.0-only
/*
 * rainier_pcm_dsp.c - the front-end PCM of the Q5 speaker card (M1.2c-5c,
 * CONFIG_RAINIER_PCM_DSP): the "msm-pcm-dsp" platform component + the
 * "MultiMedia1" CPU DAI of the MultiMedia1 front-end link.
 *
 * Ported from the LineageOS msm8x60 msm-pcm-q6.c (msm_pcm_ops + the
 * msm_audio per-stream state + the ASM event handler): one playback stream
 * and one capture stream (the microphone; see "capture" below).
 *
 * The stream is an ASM session in the DSP over the adopted apr_audio_svc
 * channel (the M1.2c-5b clients): open allocates the client + opens a
 * linear-PCM write session and registers it with the routing component
 * (msm_pcm_routing_reg_phy_stream, with the DAI link's .id in place of the
 * 3.4 be_id); hw_params allocates the stream buffers through the coherent
 * buffer helper (alloc_pages + page_address + dcache flush - the Boot #57
 * fix) and hands the first buffer to the PCM core as the runtime buffer;
 * prepare sets the format block; trigger runs / EOS / pauses; the DSP's
 * WRITE_DONE events advance the pointer and push the next buffer (mmap) or
 * account the copied data (non-mmap).
 *
 * 7.3.8 differences from the 3.4 original: the platform driver's
 * snd_soc_platform_driver + snd_pcm_ops are a component's PCM callbacks
 * (the platform API is gone); the DAI is registered with the component
 * (the machine driver's cpus[] entry "MultiMedia1" binds it); the DAI
 * carries the playback hardware description the 3.4 set at open.
 */
#define pr_fmt(fmt) "rainier: pcm-dsp: " fmt

#include <linux/err.h>
#include <linux/init.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/uio.h>
#include <linux/wait.h>
#include <asm/cacheflush.h>
#include <sound/core.h>
#include <sound/pcm.h>
#include <sound/pcm_params.h>
#include <sound/soc.h>
#include <sound/soc-component.h>

#include "msm-pcm-routing.h"
#include "rainier_apr.h"
#include "rainier_q6asm.h"

#define RAINIER_PLAYBACK_MIN_NUM_PERIODS 2
#define RAINIER_PLAYBACK_MAX_NUM_PERIODS 8
#define RAINIER_PLAYBACK_MIN_PERIOD_SIZE 128
#define RAINIER_PLAYBACK_MAX_PERIOD_SIZE 12288

/* conventional + unconventional rates the 3.4 supported */
static unsigned int rainier_supported_sample_rates[] = {
	8000, 11025, 12000, 16000, 22050, 24000, 32000, 44100, 48000
};

static struct snd_pcm_hw_constraint_list rainier_constraints_sample_rates = {
	.count = ARRAY_SIZE(rainier_supported_sample_rates),
	.list = rainier_supported_sample_rates,
	.mask = 0,
};

static struct snd_pcm_hardware rainier_pcm_hardware_playback = {
	.info = (SNDRV_PCM_INFO_MMAP |
		 SNDRV_PCM_INFO_BLOCK_TRANSFER |
		 SNDRV_PCM_INFO_MMAP_VALID |
		 SNDRV_PCM_INFO_INTERLEAVED |
		 SNDRV_PCM_INFO_PAUSE | SNDRV_PCM_INFO_RESUME),
	.formats = SNDRV_PCM_FMTBIT_S16_LE,
	.rates = SNDRV_PCM_RATE_8000_48000 | SNDRV_PCM_RATE_KNOT,
	.rate_min = 8000,
	.rate_max = 48000,
	.channels_min = 1,
	.channels_max = 2,
	.buffer_bytes_max = RAINIER_PLAYBACK_MAX_NUM_PERIODS *
			    RAINIER_PLAYBACK_MAX_PERIOD_SIZE,
	.period_bytes_min = RAINIER_PLAYBACK_MIN_PERIOD_SIZE,
	.period_bytes_max = RAINIER_PLAYBACK_MAX_PERIOD_SIZE,
	.periods_min = RAINIER_PLAYBACK_MIN_NUM_PERIODS,
	.periods_max = RAINIER_PLAYBACK_MAX_NUM_PERIODS,
	.fifo_size = 0,
};

/* capture: the 3.4 limits */
#define RAINIER_CAPTURE_MIN_NUM_PERIODS 2
#define RAINIER_CAPTURE_MAX_NUM_PERIODS 16
#define RAINIER_CAPTURE_MIN_PERIOD_SIZE 320
#define RAINIER_CAPTURE_MAX_PERIOD_SIZE 4096

/* no PAUSE or RESUME: a buffer the DSP returns while paused would not be
 * queued again and the ring would lose its order */
static const struct snd_pcm_hardware rainier_pcm_hardware_capture = {
	.info = (SNDRV_PCM_INFO_MMAP |
		 SNDRV_PCM_INFO_BLOCK_TRANSFER |
		 SNDRV_PCM_INFO_MMAP_VALID |
		 SNDRV_PCM_INFO_INTERLEAVED),
	.formats = SNDRV_PCM_FMTBIT_S16_LE,
	.rates = SNDRV_PCM_RATE_8000_48000,
	.rate_min = 8000,
	.rate_max = 48000,
	.channels_min = 1,
	.channels_max = 2,
	.buffer_bytes_max = RAINIER_CAPTURE_MAX_NUM_PERIODS *
			    RAINIER_CAPTURE_MAX_PERIOD_SIZE,
	.period_bytes_min = RAINIER_CAPTURE_MIN_PERIOD_SIZE,
	.period_bytes_max = RAINIER_CAPTURE_MAX_PERIOD_SIZE,
	.periods_min = RAINIER_CAPTURE_MIN_NUM_PERIODS,
	.periods_max = RAINIER_CAPTURE_MAX_NUM_PERIODS,
};

/* the per-stream state (the 3.4 struct msm_audio) */
struct rainier_audio {
	struct snd_pcm_substream *substream;
	unsigned int pcm_size;
	unsigned int pcm_count;
	unsigned int pcm_irq_pos;	/* the DSP-consumed position */

	struct audio_client *audio_client;
	uint16_t session_id;

	uint32_t samp_rate;
	uint32_t channel_mode;

	int enabled;
	int cmd_ack;
	atomic_t start;
	atomic_t out_count;		/* buffers the DSP has consumed */
	atomic_t out_needed;		/* copies waiting for the run */
	int mmap_flag;
	/* the bytes each DSP buffer was given (the pointer advances by these) */
	uint32_t len[RAINIER_PLAYBACK_MAX_NUM_PERIODS];
	uint8_t need[RAINIER_PLAYBACK_MAX_NUM_PERIODS]; /* fill order before the start */
	int nneed;
	/* the buffer being filled before the start (bb2droid 0090) */
	char *open;
	uint32_t open_idx;
	uint32_t open_size;
	uint32_t open_fill;
	atomic_t starting;		/* RUN sent, the DSP not running yet */
	/* first-event logging: which DSP events / copies have been seen */
	bool dbg_done, dbg_rsp, dbg_eos, dbg_copy, dbg_push;
	unsigned dbg_rsp_n;
};

static DECLARE_WAIT_QUEUE_HEAD(rainier_write_wait);
static DECLARE_WAIT_QUEUE_HEAD(rainier_eos_wait);

/*
 * The stream buffers are cacheable pages (rainier_q6asm.c, Boot #57) and the
 * DSP reads the RAM behind them: whatever the CPU writes must be cleaned out
 * of the caches before the buffer is handed over, or the DSP plays what was
 * there before.
 */
static void rainier_pcm_flush(void *data, size_t len)
{
	__cpuc_flush_dcache_area(data, len);
}

/*
 * Push the buffers the copy path filled before the start to the DSP, in
 * the order they were filled, each with its own length (the bb2droid Q20
 * fix - the base driver pushed a full period whatever the buffer held).
 */
static void rainier_pcm_push_counted(struct rainier_audio *prtd)
{
	int i;

	for (i = 0; i < prtd->nneed; i++)
		q6asm_write_nolock(prtd->audio_client,
				   prtd->len[prtd->need[i]], 0, 0,
				   NO_TIMESTAMP);
	prtd->nneed = 0;
	atomic_set(&prtd->out_needed, 0);
	if (prtd->open) {
		/* the open one too, with what it holds (silence if nothing) */
		if (!prtd->open_fill) {
			memset(prtd->open, 0, prtd->open_size);
			rainier_pcm_flush(prtd->open, prtd->open_size);
			prtd->open_fill = prtd->open_size;
		}
		prtd->len[prtd->open_idx] = prtd->open_fill;
		q6asm_write_nolock(prtd->audio_client, prtd->open_fill, 0, 0,
				   NO_TIMESTAMP);
		prtd->open = NULL;
	}
}

/* The DSP runs: hand over what was filled, then let the copy path go on. */
static void rainier_pcm_started(struct rainier_audio *prtd)
{
	if (atomic_read(&prtd->start))
		return;		/* a second RUN acknowledgement */
	if (prtd->mmap_flag)
		q6asm_write_nolock(prtd->audio_client, prtd->pcm_count, 0, 0,
				   NO_TIMESTAMP);
	else
		rainier_pcm_push_counted(prtd);
	atomic_set(&prtd->start, 1);
	atomic_set(&prtd->starting, 0);
	wake_up(&rainier_write_wait);
}

/*
 * Capture: the DSP's buffers are the PCM ring itself, one period each, and
 * the DSP fills them in order.  Every buffer it returns goes straight back to
 * it, so the ring keeps turning whatever the reader does and ALSA sees a slow
 * reader as an overrun.  (3.4 did this for mmap only; its read path handed a
 * buffer back after copying it, one buffer per call whatever was asked for.)
 */
static void rainier_pcm_read_done(struct rainier_audio *prtd, uint32_t *payload)
{
	uint32_t size = payload[2], offset = payload[3];

	/* returned by the stop's flush, not filled */
	if (!atomic_read(&prtd->start))
		return;
	if (!prtd->dbg_done || size != prtd->pcm_count || offset) {
		if (prtd->dbg_rsp_n++ < 8)
			pr_info("capture: DSP READ_DONE status %u, %u of %u bytes at offset %u\n",
				payload[0], size, prtd->pcm_count, offset);
		prtd->dbg_done = true;
	}
	prtd->pcm_irq_pos += prtd->pcm_count;
	if (prtd->pcm_irq_pos >= prtd->pcm_size)
		prtd->pcm_irq_pos = 0;
	q6asm_read_nolock(prtd->audio_client);
	snd_pcm_period_elapsed(prtd->substream);
}

/*
 * event_handler (msm-pcm-q6.c): the DSP's ASM events.  WRITE_DONE advances
 * the pointer, wakes the copy path and (mmap) pushes the next buffer;
 * EOS acks the stop; the RUN response starts the stream - or, when the
 * adopted firmware never sends it (Boot #75), the DSP's first WRITE_DONE
 * does.
 */
static void rainier_pcm_event_handler(uint32_t opcode, uint32_t token,
				      uint32_t *payload, void *priv)
{
	struct rainier_audio *prtd = priv;
	struct snd_pcm_substream *substream = prtd->substream;
	uint32_t idx = 0;
	uint32_t size = 0;

	switch (opcode) {
	case ASM_DATA_EVENT_READ_DONE:
		rainier_pcm_read_done(prtd, payload);
		break;
	case ASM_DATA_EVENT_WRITE_DONE:
		if (!prtd->dbg_done) {
			prtd->dbg_done = true;
			pr_info("DSP WRITE_DONE #1 - %u bytes consumed\n",
				prtd->pcm_count);
		}
		if (atomic_read(&prtd->starting)) {
			/*
			 * Boot #75: the adopted firmware ran the port -
			 * this event arrived with no buffer ever pushed -
			 * but never sent the RUN ack, so start never
			 * flipped and the copy path only counted.  The
			 * DSP's first buffer request is positive evidence
			 * that the port is running: start here and push
			 * what was counted.
			 */
			pr_info("DSP WRITE_DONE arrived with no RUN ack - starting the stream on the DSP's request\n");
			rainier_pcm_started(prtd);
		}
		{
			uint32_t done = prtd->pcm_count;
			if (token < RAINIER_PLAYBACK_MAX_NUM_PERIODS &&
			    prtd->len[token])
				done = prtd->len[token];
			prtd->pcm_irq_pos += done;
			if (prtd->pcm_irq_pos >= prtd->pcm_size)
				prtd->pcm_irq_pos -= prtd->pcm_size;
		}
		if (atomic_read(&prtd->start))
			snd_pcm_period_elapsed(substream);
		atomic_inc(&prtd->out_count);
		wake_up(&rainier_write_wait);
		if (!prtd->mmap_flag)
			break;
		if (q6asm_is_cpu_buf_avail_nolock(IN, prtd->audio_client,
						  &size, &idx))
			q6asm_write_nolock(prtd->audio_client,
					   prtd->pcm_count, 0, 0,
					   NO_TIMESTAMP);
		break;
	case ASM_DATA_CMDRSP_EOS:
		if (!prtd->dbg_eos) {
			prtd->dbg_eos = true;
			pr_info("DSP acked CMD_EOS\n");
		}
		prtd->cmd_ack = 1;
		wake_up(&rainier_eos_wait);
		break;
	case APR_BASIC_RSP_RESULT:
		if (!prtd->dbg_rsp) {
			prtd->dbg_rsp = true;
			pr_info("DSP APR_BASIC_RSP_RESULT: opcode 0x%x, payload[0] 0x%x (RUN = 0x%x)\n",
				opcode, payload[0], ASM_SESSION_CMD_RUN);
		} else if (prtd->dbg_rsp_n < 16) {
			prtd->dbg_rsp_n++;
			pr_info("DSP RSP_RESULT #%u: payload[0] 0x%x (RUN = 0x%x)\n",
				prtd->dbg_rsp_n + 1, payload[0],
				ASM_SESSION_CMD_RUN);
		}
		/* a late answer to a stream stopped meanwhile starts nothing */
		if (payload[0] == ASM_SESSION_CMD_RUN &&
		    atomic_read(&prtd->starting))
			rainier_pcm_started(prtd);
		break;
	default:
		break;
	}
}

/* msm_pcm_open (msm-pcm-q6.c). */
static int rainier_pcm_open(struct snd_soc_component *component,
			    struct snd_pcm_substream *substream)
{
	struct snd_pcm_runtime *runtime = substream->runtime;
	struct snd_soc_pcm_runtime *soc_prtd = substream->private_data;
	struct rainier_audio *prtd;
	bool capture = substream->stream == SNDRV_PCM_STREAM_CAPTURE;
	int ret;

	prtd = kzalloc(sizeof(*prtd), GFP_KERNEL);
	if (!prtd)
		return -ENOMEM;
	prtd->substream = substream;
	prtd->audio_client = q6asm_audio_client_alloc(
				(app_cb)rainier_pcm_event_handler, prtd);
	if (!prtd->audio_client) {
		kfree(prtd);
		return -ENOMEM;
	}
	prtd->audio_client->perf_mode = false;

	if (capture) {
		runtime->hw = rainier_pcm_hardware_capture;
		ret = q6asm_open_read(prtd->audio_client, FORMAT_LINEAR_PCM);
	} else {
		runtime->hw = rainier_pcm_hardware_playback;
		ret = q6asm_open_write(prtd->audio_client, FORMAT_LINEAR_PCM);
	}
	if (ret < 0) {
		pr_err("pcm %s open failed: %d\n", capture ? "in" : "out", ret);
		q6asm_audio_client_free(prtd->audio_client);
		kfree(prtd);
		return ret;
	}

	prtd->session_id = prtd->audio_client->session;
	prtd->cmd_ack = 1;
	msm_pcm_routing_reg_phy_stream(soc_prtd->dai_link->id,
		prtd->audio_client->perf_mode, prtd->session_id,
		substream->stream);

	ret = snd_pcm_hw_constraint_list(runtime, 0, SNDRV_PCM_HW_PARAM_RATE,
					 &rainier_constraints_sample_rates);
	if (ret < 0)
		pr_err("rate constraint failed: %d\n", ret);
	ret = snd_pcm_hw_constraint_integer(runtime, SNDRV_PCM_HW_PARAM_PERIODS);
	if (ret < 0)
		pr_err("periods constraint failed: %d\n", ret);
	/* q6asm steps its buffer index with "& (count - 1)" */
	ret = snd_pcm_hw_constraint_pow2(runtime, 0, SNDRV_PCM_HW_PARAM_PERIODS);
	if (ret < 0)
		pr_err("periods power-of-two constraint failed: %d\n", ret);
	ret = snd_pcm_hw_constraint_minmax(runtime,
		SNDRV_PCM_HW_PARAM_BUFFER_BYTES,
		runtime->hw.periods_min * runtime->hw.period_bytes_min,
		runtime->hw.buffer_bytes_max);
	if (ret < 0)
		pr_err("buffer-bytes constraint failed: %d\n", ret);
	ret = snd_pcm_hw_constraint_step(runtime, 0,
					 SNDRV_PCM_HW_PARAM_PERIOD_BYTES, 32);
	if (ret < 0)
		pr_err("period-bytes step constraint failed: %d\n", ret);
	ret = snd_pcm_hw_constraint_step(runtime, 0,
					 SNDRV_PCM_HW_PARAM_BUFFER_BYTES, 32);
	if (ret < 0)
		pr_err("buffer-bytes step constraint failed: %d\n", ret);

	runtime->private_data = prtd;
	return 0;
}

/* msm_pcm_hw_params (msm-pcm-q6.c). */
static int rainier_pcm_hw_params(struct snd_soc_component *component,
				 struct snd_pcm_substream *substream,
				 struct snd_pcm_hw_params *params)
{
	struct snd_pcm_runtime *runtime = substream->runtime;
	struct rainier_audio *prtd = runtime->private_data;
	struct snd_dma_buffer *dma_buf = &substream->dma_buffer;
	struct audio_buffer *buf;
	int dir = substream->stream == SNDRV_PCM_STREAM_CAPTURE ? OUT : IN;
	int ret;

	if (dir == OUT && prtd->audio_client->port[OUT].buf) {
		/* a new size: the DSP must not hold the old buffers */
		if (prtd->enabled)
			return -EBUSY;
		q6asm_audio_client_buf_free_contiguous(OUT, prtd->audio_client);
	}
	ret = q6asm_audio_client_buf_alloc_contiguous(dir, prtd->audio_client,
		params_buffer_bytes(params) / params_periods(params),
		params_periods(params));
	if (ret < 0) {
		pr_err("buffer allocation failed: %d\n", ret);
		return ret;
	}
	buf = prtd->audio_client->port[dir].buf;
	if (!buf || !buf[0].data)
		return -ENOMEM;

	dma_buf->dev.type = SNDRV_DMA_TYPE_DEV;
	dma_buf->dev.dev = substream->pcm->card->dev;
	dma_buf->private_data = NULL;
	dma_buf->area = buf[0].data;
	dma_buf->addr = buf[0].phys;
	dma_buf->bytes = params_buffer_bytes(params);

	if (!dma_buf->area)
		return -ENOMEM;

	snd_pcm_set_runtime_buffer(substream, &substream->dma_buffer);
	return 0;
}

/*
 * msm_pcm_capture_prepare (msm-pcm-q6.c): the format, then every buffer to the
 * DSP.  After a stop (an overrun, say) the DSP gives back what it holds first,
 * so the ring starts again at its beginning.
 */
static int rainier_pcm_capture_prepare(struct snd_pcm_runtime *runtime,
				       struct rainier_audio *prtd)
{
	int i, ret;

	if (prtd->enabled) {
		ret = q6asm_cmd(prtd->audio_client, CMD_FLUSH);
	} else {
		ret = q6asm_enc_cfg_blk_pcm(prtd->audio_client, runtime->rate,
					    runtime->channels);
		prtd->enabled = !ret;
	}
	for (i = 0; !ret && i < runtime->periods; i++)
		ret = q6asm_read(prtd->audio_client);
	if (ret)
		pr_err("capture prepare failed: %d\n", ret);
	return ret;
}

/* msm_pcm_playback_prepare (msm-pcm-q6.c). */
static int rainier_pcm_prepare(struct snd_soc_component *component,
			       struct snd_pcm_substream *substream)
{
	struct snd_pcm_runtime *runtime = substream->runtime;
	struct rainier_audio *prtd = runtime->private_data;
	int ret;

	prtd->pcm_size = snd_pcm_lib_buffer_bytes(substream);
	prtd->pcm_count = snd_pcm_lib_period_bytes(substream);
	prtd->pcm_irq_pos = 0;
	prtd->samp_rate = runtime->rate;
	prtd->channel_mode = runtime->channels;
	if (substream->stream == SNDRV_PCM_STREAM_CAPTURE)
		return rainier_pcm_capture_prepare(runtime, prtd);
	if (prtd->enabled)
		return 0;

	/* rate and channels are sent to the DSP */
	ret = q6asm_media_format_block_pcm(prtd->audio_client, runtime->rate,
					   runtime->channels);
	if (ret < 0)
		pr_info("CMD format block failed: %d\n", ret);

	atomic_set(&prtd->out_count, runtime->periods);
	prtd->enabled = 1;
	/* cleared when a stop sends the EOS: a stream closed without ever
	 * having run has none to wait for */
	prtd->cmd_ack = 1;

	return 0;
}

/* msm_pcm_trigger (msm-pcm-q6.c). */
static int rainier_pcm_trigger(struct snd_soc_component *component,
			       struct snd_pcm_substream *substream, int cmd)
{
	struct snd_pcm_runtime *runtime = substream->runtime;
	struct rainier_audio *prtd = runtime->private_data;

	if (substream->stream == SNDRV_PCM_STREAM_CAPTURE) {
		switch (cmd) {
		case SNDRV_PCM_TRIGGER_START:
			atomic_set(&prtd->start, 1);
			return q6asm_run_nowait(prtd->audio_client, 0, 0, 0);
		case SNDRV_PCM_TRIGGER_STOP:
		case SNDRV_PCM_TRIGGER_SUSPEND:
			atomic_set(&prtd->start, 0);
			return q6asm_cmd_nowait(prtd->audio_client, CMD_PAUSE);
		}
		return -EINVAL;
	}

	switch (cmd) {
	case SNDRV_PCM_TRIGGER_START:
	case SNDRV_PCM_TRIGGER_RESUME:
	case SNDRV_PCM_TRIGGER_PAUSE_RELEASE:
		pr_info("trigger: RUN sent (session %d)\n",
			prtd->audio_client->session);
		atomic_set(&prtd->starting, 1);
		q6asm_run_nowait(prtd->audio_client, 0, 0, 0);
		break;
	case SNDRV_PCM_TRIGGER_STOP:
		atomic_set(&prtd->start, 0);
		atomic_set(&prtd->starting, 0);
		wake_up(&rainier_write_wait);
		prtd->cmd_ack = 0;
		q6asm_cmd_nowait(prtd->audio_client, CMD_EOS);
		break;
	case SNDRV_PCM_TRIGGER_SUSPEND:
	case SNDRV_PCM_TRIGGER_PAUSE_PUSH:
		q6asm_cmd_nowait(prtd->audio_client, CMD_PAUSE);
		atomic_set(&prtd->start, 0);
		atomic_set(&prtd->starting, 0);
		wake_up(&rainier_write_wait);
		break;
	default:
		return -EINVAL;
	}
	return 0;
}

/* msm_pcm_pointer (msm-pcm-q6.c). */
static snd_pcm_uframes_t rainier_pcm_pointer(struct snd_soc_component *component,
					     struct snd_pcm_substream *substream)
{
	struct snd_pcm_runtime *runtime = substream->runtime;
	struct rainier_audio *prtd = runtime->private_data;

	if (prtd->pcm_irq_pos >= prtd->pcm_size)
		prtd->pcm_irq_pos = 0;
	return bytes_to_frames(runtime, prtd->pcm_irq_pos);
}

/*
 * msm_pcm_playback_copy (msm-pcm-q6.c): the non-mmap path.  7.3.8's
 * component .copy takes the user's frames as an iov_iter (the PCM core
 * positions it), copied into the cacheable DSP buffer with copy_from_iter -
 * the same shape sound/soc/qcom/lpass-platform.c uses for its non-CDC DMA
 * ports.
 *
 * The core's transfer contract (pcm_transfer_f in pcm_lib.c): the last
 * argument is BYTES, not frames - interleaved_copy() converts before
 * calling, and snd_soc_pcm_component_copy() forwards that count verbatim
 * (its parameter is named "bytes").  Boot #77 proved it: an 8192-frame
 * writei arrived here as 16384, and a frames_to_bytes() on top asked for
 * twice the iov_iter - copy_from_iter ran dry mid-call and the stream died
 * with -EFAULT.
 *
 * The core hands the callback as many bytes as are free in the ring, up to
 * its end - not one period at a time - so every byte is taken, over as
 * many DSP buffers as that needs (the bb2droid Q20 fix: the base driver
 * copied at most one buffer, dropped the rest and returned success, so
 * ALSA counted undelivered frames as written and the application pointer
 * ran ahead of the data).  Each buffer is remembered with its length.
 * As in bb2droid 0090: before the start the buffers are filled whole (one
 * stays open), so small writes cannot use the buffers up before the start
 * threshold is reached; between the RUN and the DSP running a copy waits, so
 * the buffers go out in the order they were filled; after the start each
 * piece goes to the DSP at once.
 */
static int rainier_pcm_copy(struct snd_soc_component *component,
			    struct snd_pcm_substream *substream, int channel,
			    snd_pcm_uframes_t pos, struct iov_iter *iter,
			    snd_pcm_uframes_t frames)
{
	struct snd_pcm_runtime *runtime = substream->runtime;
	struct rainier_audio *prtd = runtime->private_data;
	int fbytes = frames;	/* the core passes bytes (see above) */
	int xfer, ret, runs;
	char *data;
	uint32_t idx = 0;
	uint32_t size = 0;

	if (substream->stream == SNDRV_PCM_STREAM_CAPTURE) {
		/* the DSP wrote RAM: drop what the caches hold of it (the CPU
		 * never writes these pages, so there is nothing to lose) */
		data = runtime->dma_area + pos;
		rainier_pcm_flush(data, fbytes);
		return copy_to_iter(data, fbytes, iter) == fbytes ? 0 : -EFAULT;
	}

	if (!prtd->dbg_copy) {
		prtd->dbg_copy = true;
		pr_info("copy #1: %d bytes, start=%d out_count=%d\n", fbytes,
			atomic_read(&prtd->start),
			atomic_read(&prtd->out_count));
	}

	while (fbytes > 0) {
		/*
		 * Started, but the DSP is not running yet: what was filled
		 * goes first.  Boot #76: the RUN went unanswered - send it
		 * again every 300 ms in case it was lost.
		 */
		for (runs = 0; atomic_read(&prtd->starting); runs++) {
			if (runs == 16) {
				pr_err("the DSP did not start in 5 s (%d RUN re-sends)\n",
				       runs - 1);
				return -ETIMEDOUT;
			}
			if (runs) {
				pr_info("no answer to the RUN - sending it again (%d)\n",
					runs);
				q6asm_run_nowait(prtd->audio_client, 0, 0, 0);
			}
			wait_event_timeout(rainier_write_wait,
					   !atomic_read(&prtd->starting),
					   msecs_to_jiffies(300));
		}

		if (!atomic_read(&prtd->start) && prtd->open) {
			xfer = min_t(int, fbytes,
				     prtd->open_size - prtd->open_fill);
			if (copy_from_iter(prtd->open + prtd->open_fill, xfer,
					   iter) != xfer)
				return -EFAULT;
			rainier_pcm_flush(prtd->open + prtd->open_fill, xfer);
			prtd->open_fill += xfer;
			fbytes -= xfer;
			if (prtd->open_fill == prtd->open_size) {
				prtd->len[prtd->open_idx] = prtd->open_fill;
				prtd->need[prtd->nneed++] = prtd->open_idx;
				atomic_inc(&prtd->out_needed);
				prtd->open = NULL;
			}
			continue;
		}

		if (!wait_event_timeout(rainier_write_wait,
					atomic_read(&prtd->out_count), 5 * HZ)) {
			pr_err("no buffer back from the DSP in 5 s\n");
			return -ETIMEDOUT;
		}

		data = q6asm_is_cpu_buf_avail(IN, prtd->audio_client,
					      &size, &idx);
		if (!data || !size ||
		    idx >= RAINIER_PLAYBACK_MAX_NUM_PERIODS ||
		    prtd->nneed >= RAINIER_PLAYBACK_MAX_NUM_PERIODS) {
			pr_err("no free DSP buffer (index %u, %u bytes)\n",
				idx, size);
			return -EIO;
		}
		atomic_dec(&prtd->out_count);

		if (!atomic_read(&prtd->start)) {
			prtd->open_idx = idx;
			prtd->open_size = size;
			prtd->open_fill = 0;
			prtd->open = data;
			continue;
		}

		xfer = min_t(int, fbytes, size);
		ret = 0;
		if (copy_from_iter(data, xfer, iter) != xfer) {
			/* the buffer is taken: send silence, so the order holds */
			memset(data, 0, size);
			xfer = size;
			ret = -EFAULT;
		}
		rainier_pcm_flush(data, xfer);
		prtd->len[idx] = xfer;
		if (q6asm_write(prtd->audio_client, xfer, 0, 0,
				NO_TIMESTAMP) < 0) {
			pr_err("q6asm_write of %d bytes failed\n", xfer);
			return -EIO;
		}
		if (!prtd->dbg_push) {
			prtd->dbg_push = true;
			pr_info("q6asm_write #1: %d bytes pushed to the DSP\n",
				xfer);
		}
		if (ret)
			return ret;
		fbytes -= xfer;
	}
	return 0;
}

/* msm_pcm_mmap (msm-pcm-q6.c): the DSP buffer is coherent DMA memory. */
static int rainier_pcm_mmap(struct snd_soc_component *component,
			    struct snd_pcm_substream *substream,
			    struct vm_area_struct *vma)
{
	struct snd_pcm_runtime *runtime = substream->runtime;
	struct rainier_audio *prtd = runtime->private_data;

	prtd->mmap_flag = 1;

	if (runtime->dma_addr && runtime->dma_bytes) {
		vma->vm_page_prot = pgprot_noncached(vma->vm_page_prot);
		return remap_pfn_range(vma, vma->vm_start,
				runtime->dma_addr >> PAGE_SHIFT,
				runtime->dma_bytes, vma->vm_page_prot);
	}
	pr_err("physical address or size of the buffer is NULL\n");
	return -EINVAL;
}

/* msm_pcm_playback_close (msm-pcm-q6.c). */
/*
 * The DSP answers the EOS once it has played what it still holds, and it can
 * only do that while the back end runs.  The core calls this before it stops
 * the back end, so wait here: without it a fast stop cuts the end of the
 * sound off, the answer never comes and close waits its 5 s for nothing.
 */
static int rainier_pcm_hw_free(struct snd_soc_component *component,
			       struct snd_pcm_substream *substream)
{
	struct rainier_audio *prtd = substream->runtime->private_data;

	if (!prtd || substream->stream == SNDRV_PCM_STREAM_CAPTURE)
		return 0;
	if (!wait_event_timeout(rainier_eos_wait, prtd->cmd_ack, 2 * HZ)) {
		pr_err("CMD_EOS did not ack before the back end stops\n");
		prtd->cmd_ack = 1;	/* do not wait again in close */
	}
	return 0;
}

static int rainier_pcm_close(struct snd_soc_component *component,
			     struct snd_pcm_substream *substream)
{
	struct snd_pcm_runtime *runtime = substream->runtime;
	struct snd_soc_pcm_runtime *soc_prtd = substream->private_data;
	struct rainier_audio *prtd = runtime->private_data;
	int dir = substream->stream == SNDRV_PCM_STREAM_CAPTURE ? OUT : IN;
	int ret;

	if (!prtd)
		return 0;

	/* capture never clears cmd_ack: it has no EOS to wait for */
	ret = wait_event_timeout(rainier_eos_wait, prtd->cmd_ack, 5 * HZ);
	if (!ret)
		pr_err("CMD_EOS did not ack\n");
	q6asm_cmd(prtd->audio_client, CMD_CLOSE);
	q6asm_audio_client_buf_free_contiguous(dir, prtd->audio_client);

	msm_pcm_routing_dereg_phy_stream(soc_prtd->dai_link->id,
					 substream->stream);
	q6asm_audio_client_free(prtd->audio_client);
	kfree(prtd);
	runtime->private_data = NULL;

	return 0;
}

/*
 * The "MultiMedia1" CPU DAI.  The 3.4 registered no DAI for the front end
 * (the DPCM core took the stream name from the link); 7.3.8 requires the
 * link's cpu to resolve, so the DAI carries the playback hardware
 * description the 3.4 set at open.  Its ops are the no-ops the front end
 * needs: the platform component above does the work.
 */
static struct snd_soc_dai_driver rainier_mm1_dai = {
	.name = "MultiMedia1",
	.playback = {
		.stream_name = "MultiMedia1 Playback",
		.rates = SNDRV_PCM_RATE_8000_48000 | SNDRV_PCM_RATE_KNOT,
		.formats = SNDRV_PCM_FMTBIT_S16_LE,
		.rate_min = 8000,
		.rate_max = 48000,
		.channels_min = 1,
		.channels_max = 2,
	},
	.capture = {
		.stream_name = "MultiMedia1 Capture",
		.rates = SNDRV_PCM_RATE_8000_48000,
		.formats = SNDRV_PCM_FMTBIT_S16_LE,
		.rate_min = 8000,
		.rate_max = 48000,
		.channels_min = 1,
		.channels_max = 2,
	},
};

static const struct snd_soc_component_driver rainier_pcm_dsp_component = {
	.name = "msm-pcm-dsp",
	.open = rainier_pcm_open,
	.close = rainier_pcm_close,
	.hw_params = rainier_pcm_hw_params,
	.hw_free = rainier_pcm_hw_free,
	.prepare = rainier_pcm_prepare,
	.trigger = rainier_pcm_trigger,
	.pointer = rainier_pcm_pointer,
	.copy = rainier_pcm_copy,
	.mmap = rainier_pcm_mmap,
};

static int rainier_pcm_dsp_probe(struct platform_device *pdev)
{
	return devm_snd_soc_register_component(&pdev->dev,
					       &rainier_pcm_dsp_component,
					       &rainier_mm1_dai, 1);
}

static struct platform_driver rainier_pcm_dsp_platform = {
	.probe = rainier_pcm_dsp_probe,
	.driver = {
		.name = "msm-pcm-dsp",
		.owner = THIS_MODULE,
	},
};

static int __init rainier_pcm_dsp_init(void)
{
	struct platform_device *pdev;
	int rc;

	rc = platform_driver_register(&rainier_pcm_dsp_platform);
	if (rc)
		return rc;

	/*
	 * Self-create the platform device so this driver binds and registers
	 * the "msm-pcm-dsp" component + the "MultiMedia1" CPU dai that the
	 * machine driver's front-end link waits for.  With no device the
	 * driver never probes, the component never registers, and the sound
	 * card never completes - the same glue pattern rainier-q6-dai and
	 * rainier-slim-ctrl use.
	 */
	pdev = platform_device_register_simple("msm-pcm-dsp", -1, NULL, 0);
	if (IS_ERR(pdev)) {
		platform_driver_unregister(&rainier_pcm_dsp_platform);
		return PTR_ERR(pdev);
	}
	return 0;
}
module_init(rainier_pcm_dsp_init);

MODULE_DESCRIPTION("Rainier Q5 MultiMedia1 front-end PCM through the audio DSP (M1.2c-5c)");
MODULE_LICENSE("GPL v2");