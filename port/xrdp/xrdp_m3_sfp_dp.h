/* SPDX-License-Identifier: GPL-2.0 */
/*
 * p199 P1 + p200 P2: EPON AE (SFP+ cage) PON data path on the
 * xrdp_m3_probe stack.  RX first (vport 0 -> m3sfp0 netdev), TX deferred.
 * p200 adds 4.1.45 register fixes + PON RX diagnostics.
 */
#ifndef _XRDP_M3_SFP_DP_H
#define _XRDP_M3_SFP_DP_H

#include <linux/types.h>
#include "rdpa_cpu.h"

struct net_device;

/* Runtime flags consumed by the rdpa_* stubs (xrdp_poc_stubs.c). */
extern int xrdp_m3_sfp_ae_mode;	/* 1 = EPON AE active (rdpa_is_epon_ae_mode) */
extern int xrdp_m3_sfp_ae_1g;	/* 1 = 1G AE, 0 = 10G AE */
extern int sfp_dp;
extern int sfp_dp_mask;
extern int sfp_rx_path;
extern int sfp_tx_path;
extern int sfp_fix_mask;
extern int sfp_dp_diag;

int xrdp_m3_sfp_dp_init(const char *pon_mode);
void xrdp_m3_sfp_dp_exit(void);
struct net_device *xrdp_m3_sfp_netdev_get(void);
void xrdp_m3_sfp_dp_diag(const char *tag);
bool xrdp_m3_sfp_rx_demux(unsigned int ring_id,
			  const rdpa_cpu_rx_info_t *info, bool from_napi);

#endif /* _XRDP_M3_SFP_DP_H */
