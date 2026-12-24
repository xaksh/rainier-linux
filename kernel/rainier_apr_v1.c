// SPDX-License-Identifier: GPL-2.0-only
/*
 * rainier_apr_v1.c - APR version-1 registration glue (M1.2c-5a-ii).
 *
 * Port of the 3.4 arch/arm/mach-msm/qdsp6v2/apr_v1.c (restored under
 * artifacts/upstream/lineage-base/qdsp6v2/, gitignored).  apr_register() is
 * the 3.4 code unchanged: map the destination string, wait for the device
 * to be up, look the service up in the apr core's tables, "load" the DSP
 * image (a refusal on this board - see apr_load_adsp_image()), open the
 * transport handle once per client, and hang the callback on the service
 * (whole-service or per-port).
 *
 * apr_set_subsys_state() is gone: 3.4's apr_init called it to mark q6 and
 * modem UP at boot; on this board the transport's rainier_apr_attach() sets
 * the q6 state to LOADED once the channel is adopted, and the modem never
 * comes up (its registration fails the device-up wait, which is intended).
 */
#define pr_fmt(fmt) "rainier-apr-v1: " fmt

#include <linux/errno.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/string.h>
#include <linux/types.h>

#include "rainier_apr.h"
#include "rainier_apr_tal.h"

struct apr_svc *apr_register(char *dest, char *svc_name, apr_fn svc_fn,
			     uint32_t src_port, void *priv)
{
	struct apr_client *client;
	int client_id = 0;
	int svc_idx = 0;
	int svc_id = 0;
	int dest_id = 0;
	int temp_port = 0;
	struct apr_svc *svc = NULL;
	int rc = 0;

	if (!dest || !svc_name || !svc_fn)
		return NULL;

	if (!strncmp(dest, "ADSP", 4))
		dest_id = APR_DEST_QDSP6;
	else if (!strncmp(dest, "MODEM", 5)) {
		dest_id = APR_DEST_MODEM;
	} else {
		pr_err("APR: wrong destination\n");
		goto done;
	}

	if (dest_id == APR_DEST_QDSP6 &&
	    apr_get_q6_state() == APR_SUBSYS_DOWN) {
		pr_info("%s: Wait for Lpass to bootup\n", __func__);
		rc = apr_wait_for_device_up(dest_id);
		if (rc == 0) {
			pr_err("%s: DSP is not Up\n", __func__);
			return NULL;
		}
		pr_info("%s: Lpass Up\n", __func__);
	} else if (dest_id == APR_DEST_MODEM &&
		   (apr_get_modem_state() == APR_SUBSYS_DOWN)) {
		pr_info("%s: Wait for modem to bootup\n", __func__);
		rc = apr_wait_for_device_up(dest_id);
		if (rc == 0) {
			pr_err("%s: Modem is not Up\n", __func__);
			return NULL;
		}
		pr_info("%s: modem Up\n", __func__);
	}

	if (apr_get_svc(svc_name, dest_id, &client_id, &svc_idx, &svc_id)) {
		pr_err("%s: apr_get_svc failed\n", __func__);
		goto done;
	}

	/* APRv1 loads ADSP image automatically - a refusal on this board */
	apr_load_adsp_image();

	client = apr_get_client(dest_id, client_id);
	mutex_lock(&client->m_lock);
	if (!client->handle) {
		client->handle = apr_tal_open(client_id, dest_id, APR_DL_SMD,
					      apr_cb_func, NULL);
		if (!client->handle) {
			svc = NULL;
			pr_err("APR: Unable to open handle\n");
			mutex_unlock(&client->m_lock);
			goto done;
		}
	}
	mutex_unlock(&client->m_lock);
	svc = &client->svc[svc_idx];
	mutex_lock(&svc->m_lock);
	client->id = client_id;
	if (svc->need_reset) {
		mutex_unlock(&svc->m_lock);
		pr_err("APR: Service needs reset\n");
		goto done;
	}
	svc->priv = priv;
	svc->id = svc_id;
	svc->dest_id = dest_id;
	svc->client_id = client_id;
	if (src_port != 0xFFFFFFFF) {
		temp_port = ((src_port >> 8) * 8) + (src_port & 0xFF);
		pr_debug("port = %d t_port = %d\n", src_port, temp_port);
		if (temp_port >= APR_MAX_PORTS || temp_port < 0) {
			pr_err("APR: temp_port out of bounds\n");
			mutex_unlock(&svc->m_lock);
			return NULL;
		}
		if (!svc->port_cnt && !svc->svc_cnt)
			client->svc_cnt++;
		svc->port_cnt++;
		svc->port_fn[temp_port] = svc_fn;
		svc->port_priv[temp_port] = priv;
	} else {
		if (!svc->fn) {
			if (!svc->port_cnt && !svc->svc_cnt)
				client->svc_cnt++;
			svc->fn = svc_fn;
			if (svc->port_cnt)
				svc->svc_cnt++;
		}
	}

	mutex_unlock(&svc->m_lock);
done:
	return svc;
}

MODULE_DESCRIPTION("Rainier Q5 APR v1 registration glue (M1.2c-5a-ii, port of 3.4 qdsp6v2/apr_v1.c)");
MODULE_AUTHOR("Project Rainier");
MODULE_LICENSE("GPL");