// SPDX-License-Identifier: GPL-2.0-only
/*
 * rainier_audio_apr.c - the M1.2c-5a-ii/5b proof run: the persistent APR
 * transport, the APR core, the Q6 CORE service and the q6 audio service
 * clients (ASM/AFE/ADM + RTAC), talking to the DSP BB10 left running.
 *
 * Enable with the boot option rainier.audio=apr and read the result from
 * dmesg (runs at late_initcall).  The run is:
 *
 *   1. rainier_apr_attach()  - adopt the apr_audio_svc channel BB10 left
 *      OPENED, drop the packets the DSP wrote for QNX, start the RX pump,
 *      mark the DSP loaded (it was, by BB10: nothing is loaded here);
 *   2. core_get_adsp_version() - the REAL APR stack's query: apr_register()
 *      hangs the CORE service callback, apr_send_pkt() sends ADSP_GET_VERSION
 *      through apr_tal_write(), the pump delivers the reply through
 *      apr_cb_func() -> aprv2_core_fn_q(), which parses the response with
 *      the DSP's actual layout {build_id, svc_cnt} + svc_cnt x {svc_id,
 *      svc_ver} - the parse the M1.2c-3 spike had to hand-roll (Boot #55:
 *      build_id 0x0400e201 sane, svc_cnt 370163712 garbage);
 *   3. M1.2c-5b - the service clients, each stage logging what the DSP
 *      answered (every DSP wait is a wait_event_timeout):
 *      - ASM: q6asm_audio_client_alloc() (the two apr_register()s +
 *        rtac_set_asm_handle, local only), then 2 x 4096-byte OUT
 *        buffers through the coherent-buffer helper (alloc_pages +
 *        ioremap) and the DSP's ASM memory-map/unmap commands, then
 *        q6asm_audio_client_free() (deregister);
 *      - AFE: afe_q6_interface_prepare() - the register-only entry
 *        afe_open() and friends call first;
 *      - ADM: adm_open() on SLIMBUS_0_RX (0x4000) playback 48 kHz mono -
 *        the port the Q5 speaker path will use, the link bb2droid's Q20
 *        card runs - one ADM_CMD_COPP_OPEN round trip, then adm_close();
 *   4. rainier_apr_status()  - the full channel state + packet counters.
 *
 * Safety (unchanged from the spike and bb2droid's transport): the DSP is
 * never loaded, stopped or restarted; nothing is sent to the modem; no voice
 * services; the SMSM state word is never written; on any framing doubt the
 * transport stops permanently until the next boot.
 *
 * The M1.2c-3 spike (rainier.audio=dsp) stays as it is - it is the verified
 * fallback diagnostic; this knob runs the backported stack instead.
 */
#define pr_fmt(fmt) "rainier-audio-apr: " fmt

#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/string.h>
#include <linux/types.h>

#include "rainier_apr.h"
#include "rainier_apr_tal.h"
#include "rainier_q6core.h"
#include "rainier_q6asm.h"
#include "rainier_q6afe.h"
#include "rainier_q6adm.h"

static bool apr_mode;

static int __init rainier_audio_apr_run(void)
{
	uint32_t build_id;
	struct audio_client *ac;
	int rc;

	if (!apr_mode)
		return 0;

	pr_info("M1.2c-5a-ii: the persistent APR transport proof run (rainier.audio=apr)\n");

	rc = rainier_apr_attach();
	if (rc) {
		pr_err("attach failed %d - the APR stack stays down (nothing is loaded, nothing is written)\n", rc);
		return 0;
	}

	build_id = core_get_adsp_version();
	rainier_apr_status("after the version query");

	if ((int32_t)build_id < 0) {
		pr_err("M1.2c-5a-ii: the backported APR stack did not get a version from the DSP - see above (the spike's hand-rolled query answered 0x0400e201 on Boot #55; if IT also fails now, the DSP went away, not the port)\n");
	} else {
		pr_info("M1.2c-5a-ii: the backported APR stack (rainier_apr_tal + apr core + apr_v1 + q6core) got build_id 0x%08x from the Q6 over the adopted channel - the persistent transport works (cross-check: the spike saw 0x0400e201 on Boot #55)\n",
			build_id);
	}

	/*
	 * M1.2c-5b: the service clients.  Every DSP wait in these paths is
	 * a wait_event_timeout, so a service that does not answer costs a
	 * log line, not the boot.
	 */
	pr_info("M1.2c-5b: the q6 service clients (ASM/AFE/ADM + RTAC)\n");

	/*
	 * ASM: q6asm_audio_client_alloc() hangs the service callback twice
	 * (the session port + the common mmap port) and calls
	 * rtac_set_asm_handle() - local only, no DSP packet.  Then two OUT
	 * buffers through the coherent-buffer helper (alloc_pages +
	 * ioremap) and the DSP's ASM memory-map command - buf_alloc() maps
	 * them itself, buf_free() unmaps and gives the pages back.
	 */
	ac = q6asm_audio_client_alloc(NULL, NULL);
	if (!ac) {
		pr_err("ASM: q6asm_audio_client_alloc failed - the APR registration did not come up\n");
	} else {
		pr_info("ASM: registered - session %d, apr handle %p, service id %u\n",
			ac->session, ac->apr, ac->apr ? ac->apr->id : 0);
		rc = q6asm_audio_client_buf_alloc(OUT, ac, 4096, 2);
		pr_info("ASM: 2 x 4096-byte OUT buffers (alloc_pages + ioremap) mapped into the DSP: %d\n",
			rc);
		/* q6asm_audio_client_free() unmaps + frees the buffers and
		 * deregisters both APR ports itself (buf_free() is not
		 * declared in q6asm.h - the 3.4 callers lived in q6asm.c). */
		q6asm_audio_client_free(ac);
		pr_info("ASM: client freed (buffers unmapped + freed, APR deregistered)\n");
	}

	/*
	 * AFE: afe_q6_interface_prepare() is the register-only entry
	 * afe_open()/afe_port_start()/... all call first; it hangs the
	 * AFE callback and nothing else.  (There is no AFE deregister -
	 * like bb2droid's Q20, the service stays registered until the
	 * reboot.)
	 */
	rc = afe_q6_interface_prepare();
	pr_info("AFE: apr_register(\"ADSP\", \"AFE\"): %d\n", rc);

	/*
	 * ADM: adm_open() registers ADM, then one real round trip - a COPP
	 * open on the port the Q5 speaker path will use (SLIMBUS_0_RX
	 * 0x4000, playback, 48 kHz, mono: the link bb2droid's Q20 card
	 * runs on this same DSP family).  Topology 0: no ACDB on this
	 * board, so the DSP is asked for topology 0.
	 */
	rc = adm_open(SLIMBUS_0_RX, ADM_PATH_PLAYBACK, 48000,
		      CH_MODE_MONO, 0);
	pr_info("ADM: apr_register + COPP open SLIMBUS_0_RX (0x%x) playback 48000 Hz mono: %d\n",
		SLIMBUS_0_RX, rc);
	if (!rc) {
		rc = adm_close(SLIMBUS_0_RX);
		pr_info("ADM: close SLIMBUS_0_RX: %d\n", rc);
	}

	rainier_apr_status("after the 5b service-client run");
	return 0;
}

late_initcall(rainier_audio_apr_run);

static int __init rainier_audio_apr_setup(char *p)
{
	if (!strcmp(p, "apr")) {
		apr_mode = true;
		return 1;
	}
	/* Not this driver's value ("dsp" belongs to rainier_audio_dsp.c,
	 * "state" to rainier_audio_state.c).  Return 0 so
	 * obsolete_checksetup() keeps iterating - returning 1 here would
	 * starve every other rainier.audio= handler (Boot #47 pitfall). */
	return 0;
}
__setup("rainier.audio=", rainier_audio_apr_setup);

MODULE_DESCRIPTION("Rainier Q5 persistent APR transport + q6 service clients proof run (M1.2c-5a-ii/5b)");
MODULE_AUTHOR("Project Rainier");
MODULE_LICENSE("GPL");