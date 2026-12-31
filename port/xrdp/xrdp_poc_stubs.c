// SPDX-License-Identifier: GPL-2.0
/*
 * M1 proprietary-symbol stubs for the GPL XRDP/RDD closure (port/xrdp).
 *
 * These 10 symbols are referenced by GPL sources but implemented only in
 * Broadcom proprietary rdpa/bgw_txhold/rdp_packet_dump/shell objects.  The
 * stubs keep the GPL subset independent of those closed modules; none of
 * them touches hardware, sleeps, or allocates memory.
 */
#include <linux/module.h>
#include <linux/types.h>
#include <bdmf_interface.h>
#include <rdpa_types.h>
#include <rdpa_cpu.h>
#include "rdd_defs.h"
#include "xrdp_m3_sfp_dp.h"

/* Prototypes for functions whose proprietary headers are not built here. */
int bgw_txhold(void *sysb);
void bgw_txd_complete(void *sysb);
rdpa_speed_type rdpa_wan_speed_get(rdpa_if if_);
bdmf_boolean rdpa_is_epon_ae_mode(void);
rdpa_if rdpa_port_vport_to_rdpa_if(rdd_vport_id_t rdd_vport);

/* BGW320 TX delay-release hook (bgw_txhold.c is proprietary). */
int bgw_tx_hdelay_us = 0;
int bgw_txd = 0;
int bgw_txs = 0;

int bgw_txhold(void *sysb)
{
	return 0;
}

void bgw_txd_complete(void *sysb)
{
}

/* RDPA port helpers (rdpa/rdpa_cpu.c, proprietary).  Report a plain 1G
 * wired interface and AE disabled unless xrdp_m3_sfp_dp.c (p199 SFP-3)
 * enables the EPON AE PON data path. */
rdpa_speed_type rdpa_wan_speed_get(rdpa_if if_)
{
	if (xrdp_m3_sfp_ae_mode)
		return xrdp_m3_sfp_ae_1g ? rdpa_speed_1g : rdpa_speed_10g;
	return rdpa_speed_1g;
}

bdmf_boolean rdpa_is_epon_ae_mode(void)
{
	return xrdp_m3_sfp_ae_mode ? 1 : 0;
}

/* TODO(M2): real vport -> rdpa_if mapping once RX/TX rings are enabled. */
rdpa_if rdpa_port_vport_to_rdpa_if(rdd_vport_id_t rdd_vport)
{
	return rdpa_if_none;
}

/* Diagnostic packet dump hook (rdp_packet_dump, proprietary). */
void rdpa_cpu_rx_dump_packet(char *name, rdpa_cpu_port port,
	bdmf_index queue, rdpa_cpu_rx_info_t *info, uint32_t dst_ssid)
{
}

/* Normally lives in excluded rdd_shell.c; referenced by USE_BDMF_SHELL /
 * rdd_defs.h trace macros.  Keep it defined so the closure stays link-clean. */
uint32_t g_rdd_trace = 0;

/* Module metadata lives in xrdp_poc_probe_main.c only. */
