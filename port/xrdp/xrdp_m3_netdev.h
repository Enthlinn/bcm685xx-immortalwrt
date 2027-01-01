/* SPDX-License-Identifier: GPL-2.0 */
/*
 * ND1 Stage B: thin per-lport netdev (m3lanN) on top of the
 * xrdp_m3_probe XRDP CPU RX/TX path.
 *
 * Included only by xrdp_m3_probe_main.c and xrdp_m3_netdev.c after the
 * Broadcom SDK headers (rdpa_cpu_rx_info_t etc.) are visible.
 */
#ifndef _XRDP_M3_NETDEV_H
#define _XRDP_M3_NETDEV_H

#include <linux/types.h>
#include <linux/netdevice.h>
#include <linux/skbuff.h>
#include "rdpa_cpu.h"

/* Module parameters (defined in xrdp_m3_netdev.c, default off/unchanged). */
extern bool netdev_mode;
extern int nd_lport_mask;
extern int rx_mode;
extern int napi_budget;
extern char *nd_mac;
extern char *nd_name;

/* Values exported by xrdp_m3_probe_main.c for the netdev glue. */
bool xrdp_m3_netdev_ring_active(unsigned int ring_id);
int xrdp_m3_netdev_lport_ports_get(void);
bool xrdp_m3_netdev_lport_ready(int port);
void xrdp_m3_netdev_src_mac_get(u8 out[6]);
int xrdp_m3_netdev_arl_hook(const rdpa_cpu_rx_info_t *info);
void xrdp_m3_netdev_rx_count(unsigned int ring_id,
			     const rdpa_cpu_rx_info_t *info);
void xrdp_m3_netdev_rx_err(unsigned int ring_id);
void xrdp_m3_netdev_isr_ack(unsigned int ring_id);
int xrdp_m3_tx_frame_port(int port, const u8 *frame, unsigned int len);

/* Netdev side API used by main.c. */
bool xrdp_m3_netdev_enabled(void);
bool xrdp_m3_netdev_napi_mode(void);
struct net_device *xrdp_m3_netdev_lport_dev(int lport);
int xrdp_m3_netdev_dev_to_vport(const struct net_device *dev);
int xrdp_m3_netdev_validate_params(void);
int xrdp_m3_netdev_init(void);
void xrdp_m3_netdev_exit(void);
bool xrdp_m3_netdev_napi_schedule(unsigned int ring_id);
void xrdp_m3_netdev_rx_one(unsigned int ring_id,
			   const rdpa_cpu_rx_info_t *info, bool from_napi);
void xrdp_m3_netdev_link_update(unsigned int port, bool up);
bool xrdp_m3_netdev_tx_port_ready(unsigned int port);
int xrdp_m3_netdev_lport_mac(int lport, u8 mac[6]);

#endif /* _XRDP_M3_NETDEV_H */
