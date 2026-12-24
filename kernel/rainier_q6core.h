/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * rainier_q6core.h - Q6 CORE service interface (M1.2c-5a-ii).
 *
 * Port of the 3.4 arch/arm/mach-msm/include/mach/qdsp6v2/q6core.h
 * (restored under artifacts/upstream/lineage-base/qdsp6v2/, gitignored),
 * unchanged except for the include.  The version-response layout below is
 * the DSP ABI: adsp_get_version {build_id, svc_cnt} followed by svc_cnt x
 * adsp_service_info {svc_id, svc_ver} - the parse the M1.2c-3 spike had to
 * hand-roll and got a plausible-looking svc_cnt wrong on (Boot #55).
 */
#ifndef __RAINIER_Q6CORE_H__
#define __RAINIER_Q6CORE_H__
#include "rainier_apr.h"

#define ADSP_CMD_REMOTE_BUS_BW_REQUEST		0x0001115D
#define AUDIO_IF_BUS_ID				1

struct adsp_cmd_remote_bus_bw_request {
	struct apr_hdr hdr;
	u16 bus_identifier;
	u16 reserved;
	u32 ab_bps;
	u32 ib_bps;
} __packed;

#define ADSP_GET_VERSION     0x00011152
#define ADSP_GET_VERSION_RSP 0x00011153

struct adsp_get_version {
	uint32_t build_id;
	uint32_t svc_cnt;
};

struct adsp_service_info {
	uint32_t svc_id;
	uint32_t svc_ver;
};

#define ADSP_CMD_SET_POWER_COLLAPSE_STATE 0x0001115C
struct adsp_power_collapse {
	struct apr_hdr hdr;
	uint32_t power_collapse;
};

int core_req_bus_bandwith(u16 bus_id, u32 ab_bps, u32 ib_bps);

void core_open(void);

uint32_t core_get_adsp_version(void);

#endif /* __RAINIER_Q6CORE_H__ */