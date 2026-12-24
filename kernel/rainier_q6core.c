// SPDX-License-Identifier: GPL-2.0-only
/*
 * rainier_q6core.c - the Q6 CORE service client (M1.2c-5a-ii).
 *
 * Port of the 3.4 arch/arm/mach-msm/qdsp6v2/q6core.c (restored under
 * artifacts/upstream/lineage-base/qdsp6v2/, gitignored) with three changes:
 *
 *   - bb2droid patch 0074's flag-order fix in core_get_adsp_version(): the
 *     query_adsp_ver flag is set BEFORE apr_send_pkt(), because the answer
 *     can arrive before the send call returns (on this board the transport's
 *     RX pump delivers it from another context).
 *
 *   - the ADSP_GET_VERSION_RSP service-table dump is bounded by the payload
 *     size: bb2droid's 3.4 loop ran payload->svc_cnt times regardless of how
 *     many bytes the packet actually carried - an over-read if the DSP ever
 *     reported a count the reply cannot hold.  The M1.2c-3 spike saw exactly
 *     that shape (Boot #55: build_id 0x0400e201 sane, svc_cnt 370163712
 *     garbage); the bound dumps what the bytes allow and warns about the
 *     rest.
 *
 *   - the debugfs test interface (open_q/write_q/boom/...) and the RESET_EVENTS
 *     re-registration are gone: the board never restarts the DSP, so a reset
 *     event is logged only (3.4 called apr_reset(), whose workqueue is gone
 *     with it).
 *
 * core_req_bus_bandwith() is kept as-is - M1.2c-5c's audio path votes bus
 * bandwidth through the CORE service.
 */
#define pr_fmt(fmt) "rainier-q6core: " fmt

#include <linux/delay.h>
#include <linux/errno.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/types.h>
#include <linux/wait.h>

#include "rainier_apr.h"
#include "rainier_q6core.h"

#define TIMEOUT_MS 1000

static struct apr_svc *core_handle_q;

static int32_t query_adsp_ver;
static wait_queue_head_t adsp_version_wait;
static uint32_t adsp_version;

static wait_queue_head_t bus_bw_req_wait;
static u32 bus_bw_resp_received;

static char l_buf[4096];

static int32_t aprv2_core_fn_q(struct apr_client_data *data, void *priv)
{
	struct adsp_get_version *payload;
	uint32_t *payload1;
	struct adsp_service_info *svc_info;
	unsigned i, n;

	pr_info("core msg: payload len = %u, apr resp opcode = 0x%X\n",
		data->payload_size, data->opcode);

	switch (data->opcode) {

	case APR_BASIC_RSP_RESULT:{

		if (data->payload_size == 0) {
			pr_err("%s: APR_BASIC_RSP_RESULT No Payload ",
					__func__);
			return 0;
		}

		payload1 = data->payload;

		switch (payload1[0]) {

		case ADSP_CMD_SET_POWER_COLLAPSE_STATE:
			pr_info("Cmd = ADSP_CMD_SET_POWER_COLLAPSE_STATE"
				" status[0x%x]\n", payload1[1]);
			break;
		case ADSP_CMD_REMOTE_BUS_BW_REQUEST:
			pr_info("%s: cmd = ADSP_CMD_REMOTE_BUS_BW_REQUEST"
				"  status = 0x%x\n", __func__, payload1[1]);

			bus_bw_resp_received = 1;
			wake_up(&bus_bw_req_wait);
			break;
		default:
			pr_err("Invalid cmd rsp[0x%x][0x%x]\n",
					payload1[0], payload1[1]);
			break;
		}
		break;
	}
	case ADSP_GET_VERSION_RSP:{
		if (data->payload_size) {
			payload = data->payload;
			if (query_adsp_ver == 1) {
				query_adsp_ver = 0;
				adsp_version  = payload->build_id;
				wake_up(&adsp_version_wait);
			}
			pr_info("----------------------------------------\n");
			pr_info("Build id          = %x\n", payload->build_id);
			pr_info("Number of services= %x\n", payload->svc_cnt);
			pr_info("----------------------------------------\n");
			if (data->payload_size < sizeof(*payload)) {
				pr_err("version reply payload is %u bytes - smaller than adsp_get_version; not dumping the service table\n",
					data->payload_size);
				break;
			}
			n = (data->payload_size - sizeof(*payload)) /
			    sizeof(struct adsp_service_info);
			if (payload->svc_cnt > n) {
				pr_warn("svc_cnt %u exceeds the %u entry(ies) the %u-byte payload can hold - dumping only those\n",
					payload->svc_cnt, n,
					data->payload_size);
			} else {
				n = payload->svc_cnt;
			}
			svc_info = (struct adsp_service_info *)
				((char *)payload + sizeof(struct adsp_get_version));
			for (i = 0; i < n; i++) {
				pr_info("svc-id[%d]\tver[%x.%x]\n",
					svc_info[i].svc_id,
					(svc_info[i].svc_ver & 0xFFFF0000)
					>> 16,
					(svc_info[i].svc_ver & 0xFFFF));
			}
			pr_info("-----------------------------------------\n");
		} else
			pr_info("zero payload for ADSP_GET_VERSION_RSP\n");
		break;
	}
	case RESET_EVENTS:{
		/*
		 * 3.4 re-registered the CORE service here (apr_reset).  This
		 * board never restarts the DSP - the channel is adopted, not
		 * loaded - so a reset event is logged only.
		 */
		pr_err("RESET_EVENTS (event 0x%x proc 0x%x) in Core service - this board never restarts the DSP; ignoring\n",
			data->reset_event, data->reset_proc);
		break;
	}

	default:
		pr_err("Message id from adsp core svc: %d\n", data->opcode);
		break;
	}

	return 0;
}

void core_open(void)
{
	if (core_handle_q == NULL) {
		core_handle_q = apr_register("ADSP", "CORE",
					aprv2_core_fn_q, 0xFFFFFFFF, NULL);
	}
	pr_info("Open_q %p\n", core_handle_q);
	if (core_handle_q == NULL) {
		pr_err("%s: Unable to register CORE\n", __func__);
	}
}

int core_req_bus_bandwith(u16 bus_id, u32 ab_bps, u32 ib_bps)
{
	struct adsp_cmd_remote_bus_bw_request bus_bw_req;
	int ret;

	pr_debug("%s: bus_id %u ab_bps %u ib_bps %u\n",
			__func__, bus_id, ab_bps, ib_bps);

	core_open();
	if (core_handle_q == NULL) {
		pr_info("%s: apr registration for CORE failed\n", __func__);
		return -ENODEV;
	}

	bus_bw_req.hdr.hdr_field = APR_HDR_FIELD(APR_MSG_TYPE_SEQ_CMD,
					APR_HDR_LEN(APR_HDR_SIZE), APR_PKT_VER);
	bus_bw_req.hdr.pkt_size = sizeof(struct adsp_cmd_remote_bus_bw_request);

	bus_bw_req.hdr.src_port = 0;
	bus_bw_req.hdr.dest_port = 0;
	bus_bw_req.hdr.token = 0;
	bus_bw_req.hdr.opcode = ADSP_CMD_REMOTE_BUS_BW_REQUEST;

	bus_bw_req.bus_identifier = bus_id;
	bus_bw_req.reserved = 0;
	bus_bw_req.ab_bps = ab_bps;
	bus_bw_req.ib_bps = ib_bps;

	bus_bw_resp_received = 0;
	ret = apr_send_pkt(core_handle_q, (uint32_t *) &bus_bw_req);
	if (ret < 0) {
		pr_err("%s: CORE bus bw request failed\n", __func__);
		goto fail_cmd;
	}

	ret = wait_event_timeout(bus_bw_req_wait, (bus_bw_resp_received == 1),
				msecs_to_jiffies(TIMEOUT_MS));
	if (!ret) {
		pr_err("%s: wait_event timeout\n", __func__);
		ret = -ETIME;
		goto fail_cmd;
	}

	return 0;

fail_cmd:
	return ret;
}

uint32_t core_get_adsp_version(void)
{
	struct apr_hdr *hdr;
	int32_t rc = 0, ret = 0;

	core_open();
	if (core_handle_q) {
		hdr = (struct apr_hdr *)l_buf;
		hdr->hdr_field = APR_HDR_FIELD(APR_MSG_TYPE_EVENT,
					APR_HDR_LEN(APR_HDR_SIZE), APR_PKT_VER);
		hdr->pkt_size = APR_PKT_SIZE(APR_HDR_SIZE, 0);
		hdr->src_port = 0;
		hdr->dest_port = 0;
		hdr->token = 0;
		hdr->opcode = ADSP_GET_VERSION;

		/*
		 * bb2droid 0074: the flag is set BEFORE the send - the answer
		 * can come before apr_send_pkt() returns.
		 */
		query_adsp_ver = 1;
		apr_send_pkt(core_handle_q, (uint32_t *)l_buf);
		pr_info("Write_q\n");
		ret = wait_event_timeout(adsp_version_wait,
					(query_adsp_ver == 0),
					msecs_to_jiffies(TIMEOUT_MS));
		rc = adsp_version;
		if (!ret) {
			pr_err("%s: wait_event timeout\n", __func__);
			rc = -ENODEV;
		}
	} else
		pr_info("apr registration failed\n");
	return rc;
}

static int __init core_init(void)
{
	init_waitqueue_head(&bus_bw_req_wait);
	bus_bw_resp_received = 0;

	query_adsp_ver = 0;
	init_waitqueue_head(&adsp_version_wait);
	adsp_version = 0;

	core_handle_q = NULL;

	return 0;
}
device_initcall(core_init);

MODULE_DESCRIPTION("Rainier Q5 Q6 CORE service client (M1.2c-5a-ii, port of 3.4 qdsp6v2/q6core.c)");
MODULE_AUTHOR("Project Rainier");
MODULE_LICENSE("GPL");