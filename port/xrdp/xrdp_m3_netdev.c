// SPDX-License-Identifier: GPL-2.0
/*
 * ND1 Stage B: thin per-lport netdev (m3lanN) over the xrdp_m3_probe
 * XRDP CPU RX/TX path.
 *
 * One single-queue netdev per enabled LPORT lport (lport0..4, vport1..5; default
 * nd_lport_mask=0x2 exposes lport1 only; lport0 = WAN RJ45 / port0, vport1).
 * A shared NAPI instance per RX ring is anchored on the first netdev.
 * rx_mode=0 (default) keeps the existing threaded-IRQ kthread and delivers
 * with netif_rx(); rx_mode=1 requests a non-threaded IRQ and drains with
 * NAPI + netif_receive_skb().  Everything is off unless netdev_mode=1.
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/moduleparam.h>
#include <linux/types.h>
#include <linux/errno.h>
#include <linux/string.h>
#include <linux/delay.h>
#include <linux/ktime.h>
#include <linux/stddef.h>
#include <linux/mutex.h>
#include <linux/atomic.h>
#include <linux/interrupt.h>
#include <linux/netdevice.h>
extern void rdp_recycle_buf_to_feed(void *pdata);
#include <linux/etherdevice.h>
#include <linux/skbuff.h>
#include <linux/rtnetlink.h>
#include <linux/if_ether.h>
#include <linux/spinlock.h>
#include <linux/ratelimit.h>
#include <generated/utsrelease.h>

/* Same Broadcom SDK header set as xrdp_m3_probe_main.c. */
#ifdef CONFIG_BCM_KF_NBUFF
#include <linux/gbpm.h>
#endif
#include <bcm_map_part.h>
#include <pmc_drv.h>
#include <clk_rst.h>
#include <bcm_ubus4.h>
#include "rdp_common.h"
#include "ru_types.h"
#include "rdpa_config.h"
#include "rdp_drv_fpm.h"
#include "rdp_cpu_ring.h"
#include "rdpa_cpu.h"

#include "xrdp_m3_netdev.h"
#include "xrdp_m3_sfp_dp.h"

int kerSysGetMacAddress(unsigned char *pucaAddr, unsigned long ulId);

#define XRD_ND_MAX_FRAME	1522U
#define XRD_ND_MIN_MTU		68
#define XRD_ND_MAX_MTU		1500
#define XRD_ND_PKTBUF_SIZE	2048U
#define XRD_ND_NAPI_RINGS	3	/* ring0, ring3, ring4 */
#define XRD_ND_LPORT_NUM	5

/* Module parameters: all defaults keep p152/p155 behaviour unchanged. */
bool netdev_mode;
module_param(netdev_mode, bool, 0444);
MODULE_PARM_DESC(netdev_mode, "ND1 Stage B: register m3lanN netdevs and route RX/TX through them (default 0=off; forces tx_auto_reply/tx_test off)");

int nd_lport_mask = 0x2;
module_param(nd_lport_mask, int, 0444);
MODULE_PARM_DESC(nd_lport_mask, "Bitmask of LPORT ports to expose as m3lanN (bits 0..4; default 0x2=lport1; 0x1=lport0/port0; 0x10=lport4/LAN1-5G)");

int rx_mode;
module_param(rx_mode, int, 0444);
MODULE_PARM_DESC(rx_mode, "netdev RX mode: 0=kthread fallback + netif_rx (default), 1=NAPI + netif_receive_skb");

int napi_budget = 64;
module_param(napi_budget, int, 0444);
MODULE_PARM_DESC(napi_budget, "Max packets drained per NAPI poll (1..256, default 64)");

char *nd_mac = "";
module_param(nd_mac, charp, 0444);
MODULE_PARM_DESC(nd_mac, "Optional MAC override for lport1 m3lan1 (aa:bb:cc:dd:ee:ff, default empty=kerSysGetMacAddress/fallback)");

char *nd_name = "m3lan";
module_param(nd_name, charp, 0444);
MODULE_PARM_DESC(nd_name, "netdev name prefix; interface for lport N is <nd_name><N> (default m3lan -> m3lan1)");

struct xrdp_m3_netdev_priv {
	struct net_device *dev;
	int lport;
	bool up;
	bool registered;
	bool link_up;
	spinlock_t tx_lock;
	atomic64_t rx_packets;
	atomic64_t rx_bytes;
	atomic64_t rx_errors;
	atomic64_t rx_dropped;
	atomic64_t rx_multicast;
	atomic64_t tx_packets;
	atomic64_t tx_bytes;
	atomic64_t tx_errors;
	atomic64_t tx_dropped;
};

struct xrdp_m3_rx_napi {
	struct napi_struct napi;
	unsigned int ring_id;
	struct net_device *anchor;
	bool added;
};

static struct xrdp_m3_netdev_priv *nd_ports[XRD_ND_LPORT_NUM];
static struct xrdp_m3_rx_napi nd_napis[XRD_ND_NAPI_RINGS];
static int nd_napi_count;
static bool nd_napi_ready;
static int nd_open_count;
static bool nd_link_up[XRD_ND_LPORT_NUM];
static bool nd_init_done;
static bool nd_use_napi;
static atomic64_t nd_raw_rx_bad;
static atomic64_t nd_raw_rx_noport;
static atomic64_t nd_raw_rx_delivered;
static atomic64_t nd_raw_tx_frames;

static int xrdp_m3_nd_parse_mac(const char *s, u8 out[6])
{
	const char *p = s;
	int i;

	if (!p || !*p)
		return -EINVAL;
	for (i = 0; i < 6; i++) {
		unsigned int val = 0;
		int digits = 0;

		while (digits < 2) {
			char c = *p;

			if (c >= '0' && c <= '9')
				val = (val << 4) | (unsigned int)(c - '0');
			else if (c >= 'a' && c <= 'f')
				val = (val << 4) | (unsigned int)(c - 'a' + 10);
			else if (c >= 'A' && c <= 'F')
				val = (val << 4) | (unsigned int)(c - 'A' + 10);
			else
				break;
			p++;
			digits++;
		}
		if (!digits)
			return -EINVAL;
		out[i] = (u8)val;
		if (i < 5) {
			if (*p != ':')
				return -EINVAL;
			p++;
		}
	}
	return *p ? -EINVAL : 0;
}

int xrdp_m3_netdev_validate_params(void)
{
	if (rx_mode != 0 && rx_mode != 1) {
		pr_err("xrdp_m3: netdev: invalid rx_mode=%d (allowed 0=kthread/netif_rx, 1=NAPI)\n",
		       rx_mode);
		return -EINVAL;
	}
	if (napi_budget < 1 || napi_budget > 256) {
		pr_err("xrdp_m3: netdev: invalid napi_budget=%d (allowed 1..256)\n",
		       napi_budget);
		return -EINVAL;
	}
	if ((nd_lport_mask & ~0x1f) || !(nd_lport_mask & 0x1f)) {
		pr_err("xrdp_m3: netdev: invalid nd_lport_mask=%#x (allowed LPORT lport0..4 bits: 0x1,0x2,0x4,0x8,0x10 combos)\n",
		       nd_lport_mask);
		return -EINVAL;
	}
	if (!nd_name || !*nd_name || strlen(nd_name) > 8) {
		pr_err("xrdp_m3: netdev: invalid nd_name=%s (1..8 chars, default m3lan)\n",
		       nd_name ? nd_name : "(null)");
		return -EINVAL;
	}
	if (nd_mac && *nd_mac) {
		u8 tmp[6];

		if (xrdp_m3_nd_parse_mac(nd_mac, tmp)) {
			pr_err("xrdp_m3: netdev: invalid nd_mac=%s (expected aa:bb:cc:dd:ee:ff)\n",
			       nd_mac);
			return -EINVAL;
		}
	}
	return 0;
}

bool xrdp_m3_netdev_enabled(void)
{
	return netdev_mode;
}

bool xrdp_m3_netdev_napi_mode(void)
{
	return netdev_mode && rx_mode == 1;
}

struct net_device *xrdp_m3_netdev_lport_dev(int lport)
{
	struct xrdp_m3_netdev_priv *priv;

	if (lport < 0 || lport >= XRD_ND_LPORT_NUM)
		return NULL;
	priv = nd_ports[lport];
	if (!priv || !priv->registered)
		return NULL;
	return priv->dev;
}

int xrdp_m3_netdev_dev_to_vport(const struct net_device *dev)
{
	int i;

	if (!dev)
		return -1;
	for (i = 0; i < XRD_ND_LPORT_NUM; i++) {
		struct xrdp_m3_netdev_priv *priv = nd_ports[i];

		if (priv && priv->dev == dev)
			return i + 1;
	}
	return -1;
}

static int xrdp_m3_nd_port_from_vport(u16 vport)
{
	/* vport 1..5 -> lport 0..4 (vport5 = XFI/LAN4 = lport4). */
	if (vport >= 1 && vport <= 5)
		return (int)vport - 1;
	return -1;
}

void xrdp_m3_netdev_link_update(unsigned int port, bool up)
{
	struct xrdp_m3_netdev_priv *priv;

	if (port >= XRD_ND_LPORT_NUM)
		return;
	WRITE_ONCE(nd_link_up[port], up);
	priv = nd_ports[port];
	if (!priv || !priv->dev || !priv->registered)
		return;
	WRITE_ONCE(priv->link_up, up);
	if (up)
		netif_carrier_on(priv->dev);
	else
		netif_carrier_off(priv->dev);
	pr_info("xrdp_m3: netdev: carrier port=%u up=%d dev=%s\n",
		port, up, priv->dev->name);
}

static void xrdp_m3_nd_get_stats(struct net_device *dev,
				 struct rtnl_link_stats64 *st)
{
	struct xrdp_m3_netdev_priv *priv = netdev_priv(dev);

	st->rx_packets = (u64)atomic64_read(&priv->rx_packets);
	st->rx_bytes = (u64)atomic64_read(&priv->rx_bytes);
	st->rx_errors = (u64)atomic64_read(&priv->rx_errors);
	st->rx_dropped = (u64)atomic64_read(&priv->rx_dropped);
	st->multicast = (u64)atomic64_read(&priv->rx_multicast);
	st->tx_packets = (u64)atomic64_read(&priv->tx_packets);
	st->tx_bytes = (u64)atomic64_read(&priv->tx_bytes);
	st->tx_errors = (u64)atomic64_read(&priv->tx_errors);
	st->tx_dropped = (u64)atomic64_read(&priv->tx_dropped);
}

static int xrdp_m3_nd_open(struct net_device *dev)
{
	struct xrdp_m3_netdev_priv *priv = netdev_priv(dev);
	int i;

	if (priv->lport < 0 || priv->lport >= XRD_ND_LPORT_NUM ||
	    !xrdp_m3_netdev_lport_ready(priv->lport))
		return -ENODEV;
	if (nd_use_napi) {
		if (nd_open_count == 0) {
			for (i = 0; i < nd_napi_count; i++)
				napi_enable(&nd_napis[i].napi);
		}
	}
	nd_open_count++;
	WRITE_ONCE(priv->up, true);
	WRITE_ONCE(priv->link_up, READ_ONCE(nd_link_up[priv->lport]));
	netif_start_queue(dev);
	if (priv->link_up)
		netif_carrier_on(dev);
	else
		netif_carrier_off(dev);
	if (nd_use_napi) {
		for (i = 0; i < nd_napi_count; i++)
			if (napi_schedule_prep(&nd_napis[i].napi))
				__napi_schedule(&nd_napis[i].napi);
	}
	pr_info("xrdp_m3: netdev: open dev=%s lport=%d link=%d open_count=%d\n",
		dev->name, priv->lport, priv->link_up, nd_open_count);
	return 0;
}

static int xrdp_m3_nd_stop(struct net_device *dev)
{
	struct xrdp_m3_netdev_priv *priv = netdev_priv(dev);
	int i;

	netif_stop_queue(dev);
	WRITE_ONCE(priv->up, false);
	netif_carrier_off(dev);
	if (nd_open_count > 0 && --nd_open_count == 0 && nd_use_napi) {
		for (i = 0; i < nd_napi_count; i++)
			napi_disable(&nd_napis[i].napi);
	}
	pr_info("xrdp_m3: netdev: stop dev=%s lport=%d open_count=%d\n",
		dev->name, priv->lport, nd_open_count);
	return 0;
}

static netdev_tx_t xrdp_m3_nd_start_xmit(struct sk_buff *skb,
					 struct net_device *dev)
{
	struct xrdp_m3_netdev_priv *priv = netdev_priv(dev);
	unsigned int orig_len;
	int rc;

	if (unlikely(skb->ip_summed == CHECKSUM_PARTIAL)) {
		atomic64_inc(&priv->tx_dropped);
		netdev_dbg(dev, "drop CHECKSUM_PARTIAL skb len=%u\n", skb->len);
		dev_kfree_skb_any(skb);
		return NETDEV_TX_OK;
	}
	if (unlikely(!xrdp_m3_netdev_tx_port_ready(priv->lport))) {
		atomic64_inc(&priv->tx_dropped);
		pr_warn_ratelimited("xrdp_m3: netdev: %s TX lport=%d not ready; drop skb len=%u\n",
				    dev->name, priv->lport, skb->len);
		dev_kfree_skb_any(skb);
		return NETDEV_TX_OK;
	}
	if (unlikely(skb_linearize(skb))) {
		atomic64_inc(&priv->tx_dropped);
		dev_kfree_skb_any(skb);
		return NETDEV_TX_OK;
	}
	orig_len = skb->len;
	if (unlikely(orig_len > XRD_ND_MAX_FRAME)) {
		atomic64_inc(&priv->tx_dropped);
		pr_warn_ratelimited("xrdp_m3: netdev: %s TX oversize len=%u > %u; drop\n",
				    dev->name, orig_len, XRD_ND_MAX_FRAME);
		dev_kfree_skb_any(skb);
		return NETDEV_TX_OK;
	}
	if (unlikely(skb_put_padto(skb, ETH_ZLEN))) {
		/* skb_put_padto() already freed the skb on error. */
		atomic64_inc(&priv->tx_dropped);
		return NETDEV_TX_OK;
	}
	if (unlikely(skb->len > XRD_ND_MAX_FRAME)) {
		atomic64_inc(&priv->tx_dropped);
		dev_kfree_skb_any(skb);
		return NETDEV_TX_OK;
	}
	spin_lock_bh(&priv->tx_lock);
	rc = xrdp_m3_tx_frame_port(priv->lport, skb->data, skb->len);
	spin_unlock_bh(&priv->tx_lock);
	if (!rc) {
		atomic64_inc(&priv->tx_packets);
		atomic64_add(orig_len, &priv->tx_bytes);
		atomic64_inc(&nd_raw_tx_frames);
	} else {
		atomic64_inc(&priv->tx_errors);
	}
	dev_kfree_skb_any(skb);
	return NETDEV_TX_OK;
}

static int xrdp_m3_nd_change_mtu(struct net_device *dev, int new_mtu)
{
	if (new_mtu < XRD_ND_MIN_MTU || new_mtu > XRD_ND_MAX_MTU) {
		netdev_dbg(dev, "reject MTU %d (allowed %d..%d)\n", new_mtu,
			   XRD_ND_MIN_MTU, XRD_ND_MAX_MTU);
		return -EINVAL;
	}
	/* Hardware mtu_size stays at the module param value (1522); the
	 * netdev MTU only bounds what the stack hands to start_xmit. */
	dev->mtu = new_mtu;
	return 0;
}

static const struct net_device_ops xrdp_m3_netdev_ops = {
	.ndo_open = xrdp_m3_nd_open,
	.ndo_stop = xrdp_m3_nd_stop,
	.ndo_start_xmit = xrdp_m3_nd_start_xmit,
	.ndo_get_stats64 = xrdp_m3_nd_get_stats,
	.ndo_change_mtu = xrdp_m3_nd_change_mtu,
	.ndo_validate_addr = eth_validate_addr,
};

static int xrdp_m3_nd_napi_poll(struct napi_struct *napi, int budget)
{
	struct xrdp_m3_rx_napi *rn =
		container_of(napi, struct xrdp_m3_rx_napi, napi);
	int done = 0;

	while (done < budget) {
		rdpa_cpu_rx_info_t info;
		bdmf_error_t rc;

		memset(&info, 0, sizeof(info));
		rc = rdp_cpu_ring_get_packet(rn->ring_id, &info);
		if (rc) {
			if (rc != BDMF_ERR_NO_MORE)
				xrdp_m3_netdev_rx_err(rn->ring_id);
			break;
		}
		xrdp_m3_netdev_rx_count(rn->ring_id, &info);
		xrdp_m3_netdev_rx_one(rn->ring_id, &info, true);
		done++;
	}
	if (done < budget) {
		if (napi_complete_done(napi, done))
			xrdp_m3_netdev_isr_ack(rn->ring_id);
	}
	return done;
}

bool xrdp_m3_netdev_napi_schedule(unsigned int ring_id)
{
	int i;

	if (!xrdp_m3_netdev_napi_mode())
		return false;
	if (!nd_napi_ready)
		return true;
	for (i = 0; i < nd_napi_count; i++) {
		if (nd_napis[i].ring_id != ring_id)
			continue;
		if (napi_schedule_prep(&nd_napis[i].napi))
			__napi_schedule(&nd_napis[i].napi);
		break;
	}
	return true;
}

void xrdp_m3_netdev_rx_one(unsigned int ring_id,
			   const rdpa_cpu_rx_info_t *info, bool from_napi)
{
	struct xrdp_m3_netdev_priv *priv;
	struct net_device *dev;
	struct sk_buff *skb;
	const u8 *data;
	u32 size;
	int port;

	if (!info)
		return;
	/*
	 * p203 M1: learn SA before the SFP demux can consume vport0 frames;
	 * the hook only enqueues (mac, vid, vport) and never touches ARL in
	 * RX context.  xrdp_m3_arl_learn_rx() validates data/size bounds.
	 */
	xrdp_m3_netdev_arl_hook(info);
	if (xrdp_m3_sfp_rx_demux(ring_id, info, from_napi))
		return;
	if (!info->data) {
		atomic64_inc(&nd_raw_rx_bad);
		return;
	}
	size = info->size;
	if (info->data_offset > XRD_ND_PKTBUF_SIZE ||
	    size > XRD_ND_PKTBUF_SIZE - info->data_offset ||
	    size < ETH_HLEN || size > XRD_ND_MAX_FRAME) {
		atomic64_inc(&nd_raw_rx_bad);
		port = xrdp_m3_nd_port_from_vport(info->vport);
		if (port >= 0 && nd_ports[port])
			atomic64_inc(&nd_ports[port]->rx_errors);
		goto recycle;
	}
	port = xrdp_m3_nd_port_from_vport(info->vport);
	priv = (port >= 0 && port < XRD_ND_LPORT_NUM) ? nd_ports[port] : NULL;
	if (!priv || !priv->dev || !(nd_lport_mask & (1 << port)) ||
	    !READ_ONCE(priv->up)) {
		if (priv)
			atomic64_inc(&priv->rx_dropped);
		else
			atomic64_inc(&nd_raw_rx_noport);
		goto recycle;
	}
	dev = priv->dev;
	skb = netdev_alloc_skb(dev, size + NET_IP_ALIGN);
	if (!skb) {
		atomic64_inc(&priv->rx_dropped);
		goto recycle;
	}
	skb_reserve(skb, NET_IP_ALIGN);
	data = (const u8 *)info->data + info->data_offset;
	skb_put_data(skb, data, size);
	skb->dev = dev;
	skb->ip_summed = CHECKSUM_NONE;
	skb->protocol = eth_type_trans(skb, dev);
	if (skb->pkt_type == PACKET_MULTICAST ||
	    skb->pkt_type == PACKET_BROADCAST)
		atomic64_inc(&priv->rx_multicast);
	atomic64_inc(&priv->rx_packets);
	atomic64_add(size, &priv->rx_bytes);
	atomic64_inc(&nd_raw_rx_delivered);
	if (from_napi)
		netif_receive_skb(skb);
	else
		netif_rx(skb);
recycle:
	rdp_recycle_buf_to_feed(PDATA_TO_PFKBUFF(info->data, BCM_PKT_HEADROOM));
	return;
}

static unsigned long xrdp_m3_nd_ulid(int lport)
{
	static const unsigned long ulid_map[XRD_ND_LPORT_NUM] = { 0, 4, 3, 2, 5 };

	if (lport < 0 || lport >= XRD_ND_LPORT_NUM)
		return 0;
	return ulid_map[lport];
}

static void xrdp_m3_nd_get_mac(int lport, u8 mac[6], const char *what)
{
	u8 base[6] = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x01 };
	u8 override[6];
	bool used_override = false;
	bool used_ker = false;

	if (lport == 1 && nd_mac && *nd_mac &&
	    !xrdp_m3_nd_parse_mac(nd_mac, override)) {
		memcpy(mac, override, 6);
		used_override = true;
	} else {
		memset(mac, 0, 6);
		if (!kerSysGetMacAddress(mac, xrdp_m3_nd_ulid(lport)) &&
		    is_valid_ether_addr(mac)) {
			used_ker = true;
		} else {
			xrdp_m3_netdev_src_mac_get(base);
			memcpy(mac, base, 6);
			mac[5] = (u8)(mac[5] - (u8)(lport - 1));
			pr_warn("xrdp_m3: netdev: %s lport=%d kerSysGetMacAddress(ulId=%lu) failed; fallback mac=%pM\n",
				what, lport, xrdp_m3_nd_ulid(lport), mac);
		}
	}
	pr_info("xrdp_m3: netdev: %s mac lport=%d=%pM source=%s\n",
		what, lport, mac,
		used_override ? "nd_mac" : (used_ker ? "kerSysGetMacAddress" : "fallback"));
}

/* Per-lport MAC (same source as the netdev dev_addr); used by link_cfg for
 * XLMAC pause/SA so port4's SA matches m3lan4. */
int xrdp_m3_netdev_lport_mac(int lport, u8 mac[6])
{
	if (!mac || lport < 0 || lport >= XRD_ND_LPORT_NUM)
		return -EINVAL;
	xrdp_m3_nd_get_mac(lport, mac, "lport_mac");
	return 0;
}


static void xrdp_m3_nd_free_all(void)
{
	int i;

	for (i = 0; i < nd_napi_count; i++) {
		if (nd_napis[i].added) {
			netif_napi_del(&nd_napis[i].napi);
			nd_napis[i].added = false;
		}
	}
	nd_napi_count = 0;
	nd_napi_ready = false;
	for (i = 0; i < XRD_ND_LPORT_NUM; i++) {
		struct xrdp_m3_netdev_priv *priv = nd_ports[i];

		if (!priv)
			continue;
		if (priv->dev)
			free_netdev(priv->dev);
		nd_ports[i] = NULL;
	}
	nd_init_done = false;
	nd_use_napi = false;
	nd_open_count = 0;
}

static int xrdp_m3_nd_ring_add(unsigned int ring_id)
{
	struct xrdp_m3_rx_napi *rn;
	int i;

	if (nd_napi_count >= XRD_ND_NAPI_RINGS)
		return -ENOSPC;
	rn = &nd_napis[nd_napi_count];
	memset(rn, 0, sizeof(*rn));
	rn->ring_id = ring_id;
	for (i = 0; i < XRD_ND_LPORT_NUM; i++) {
		if (nd_ports[i] && nd_ports[i]->dev) {
			rn->anchor = nd_ports[i]->dev;
			break;
		}
	}
	if (!rn->anchor)
		return -ENODEV;
	netif_napi_add_weight(rn->anchor, &rn->napi,
			      xrdp_m3_nd_napi_poll, napi_budget);
	rn->added = true;
	nd_napi_count++;
	return 0;
}

int xrdp_m3_netdev_init(void)
{
	u8 ports[XRD_ND_LPORT_NUM];
	int nports = 0, i, rc = 0;
	int mask, lports;

	if (!netdev_mode)
		return 0;
	if (nd_init_done)
		return 0;

	lports = xrdp_m3_netdev_lport_ports_get();
	if (!lports) {
		pr_err("xrdp_m3: netdev: lport_ports=0; nothing to register\n");
		return -ENODEV;
	}
	if (!(lports & 0x1f)) {
		pr_err("xrdp_m3: netdev: lport_ports=%#x has no LPORT lport0..4; nothing to register\n",
		       lports);
		return -ENODEV;
	}
	mask = nd_lport_mask & lports & 0x1f;
	if (!mask) {
		pr_err("xrdp_m3: netdev: nd_lport_mask=%#x has no overlap with lport_ports=%#x (LPORT bits 0..4)\n",
		       nd_lport_mask, lports);
		return -ENODEV;
	}
	for (i = 0; i < XRD_ND_LPORT_NUM; i++) {
		if (!(mask & (1 << i)))
			continue;
		if (!xrdp_m3_netdev_lport_ready(i)) {
			pr_warn("xrdp_m3: netdev: lport%d requested but no mac_dev handle; skipping\n",
				i);
			continue;
		}
		ports[nports++] = (u8)i;
	}
	if (!nports) {
		pr_err("xrdp_m3: netdev: no usable lport after filtering mask=%#x\n",
		       mask);
		return -ENODEV;
	}
	if (nd_mac && *nd_mac && !(mask & 0x2))
		pr_warn("xrdp_m3: netdev: nd_mac=%s only applies to lport1, which is not in mask=%#x\n",
			nd_mac, mask);

	nd_use_napi = (rx_mode == 1);

	for (i = 0; i < nports; i++) {
		struct net_device *dev;
		struct xrdp_m3_netdev_priv *priv;
		u8 mac[6];

		dev = alloc_etherdev_mqs(sizeof(*priv), 1, 1);
		if (!dev) {
			rc = -ENOMEM;
			goto err;
		}
		priv = netdev_priv(dev);
		memset(priv, 0, sizeof(*priv));
		priv->dev = dev;
		priv->lport = ports[i];
		spin_lock_init(&priv->tx_lock);
		atomic64_set(&priv->rx_packets, 0);
		atomic64_set(&priv->rx_bytes, 0);
		atomic64_set(&priv->rx_errors, 0);
		atomic64_set(&priv->rx_dropped, 0);
		atomic64_set(&priv->rx_multicast, 0);
		atomic64_set(&priv->tx_packets, 0);
		atomic64_set(&priv->tx_bytes, 0);
		atomic64_set(&priv->tx_errors, 0);
		atomic64_set(&priv->tx_dropped, 0);
		snprintf(dev->name, IFNAMSIZ, "%s%u", nd_name, ports[i]);
		dev->netdev_ops = &xrdp_m3_netdev_ops;
		dev->mtu = XRD_ND_MAX_MTU;
		dev->min_mtu = XRD_ND_MIN_MTU;
		dev->max_mtu = XRD_ND_MAX_MTU;
		dev->features = 0;
		dev->hw_features = 0;
		dev->vlan_features = 0;
		dev->hw_enc_features = 0;
		dev->mpls_features = 0;
		xrdp_m3_nd_get_mac(priv->lport, mac, "mac");
		eth_hw_addr_set(dev, mac);
		nd_ports[priv->lport] = priv;
	}

	if (nd_use_napi) {
		rc = xrdp_m3_nd_ring_add(0);
		if (rc)
			goto err;
		if (xrdp_m3_netdev_ring_active(3)) {
			rc = xrdp_m3_nd_ring_add(3);
			if (rc)
				goto err;
		}
		if (xrdp_m3_netdev_ring_active(4)) {
			rc = xrdp_m3_nd_ring_add(4);
			if (rc)
				goto err;
		}
		nd_napi_ready = true;
	}

	for (i = 0; i < nports; i++) {
		struct xrdp_m3_netdev_priv *priv = nd_ports[ports[i]];
		struct net_device *dev = priv->dev;

		/* Publish before register_netdev so bridge/netdev notifiers
		 * fired during registration can map dev -> lport. */
		priv->registered = true;
		rc = register_netdev(dev);
		if (rc) {
			priv->registered = false;
			pr_err("xrdp_m3: netdev: register_netdev(%s) failed rc=%d\n",
			       dev->name, rc);
			goto err;
		}
		priv->link_up = READ_ONCE(nd_link_up[priv->lport]);
		if (priv->link_up) {
			netif_carrier_on(dev);
			pr_info("xrdp_m3: netdev: %s registered lport=%d carrier=on (link up already)\n",
				dev->name, priv->lport);
		} else {
			netif_carrier_off(dev);
			pr_info("xrdp_m3: netdev: %s registered lport=%d carrier=off (link down now; PHY watcher will update)\n",
				dev->name, priv->lport);
		}
	}
	nd_init_done = true;
	pr_info("xrdp_m3: netdev: ready mode=1 mask=%#x ports=%d rx_mode=%s(%d) napi_budget=%d napi_rings=%d nd_name=%s\n",
		mask, nports,
		nd_use_napi ? "napi" : "kthread-netif_rx", rx_mode,
		napi_budget, nd_napi_count, nd_name);
	return 0;

err:
	for (i = 0; i < XRD_ND_LPORT_NUM; i++) {
		struct xrdp_m3_netdev_priv *priv = nd_ports[i];

		if (priv && priv->dev && priv->registered) {
			priv->registered = false;
			unregister_netdev(priv->dev);
		}
	}
	xrdp_m3_nd_free_all();
	return rc;
}

void xrdp_m3_netdev_exit(void)
{
	int i;

	if (!netdev_mode)
		return;
	nd_napi_ready = false;
	for (i = 0; i < XRD_ND_LPORT_NUM; i++) {
		struct xrdp_m3_netdev_priv *priv = nd_ports[i];

		if (!priv || !priv->dev)
			continue;
		if (priv->registered) {
			priv->registered = false;
			unregister_netdev(priv->dev);
		}
		pr_info("xrdp_m3: netdev: exit %s lport=%d rx_pkts=%lld rx_bytes=%lld rx_err=%lld rx_drop=%lld tx_pkts=%lld tx_bytes=%lld tx_err=%lld tx_drop=%lld\n",
			priv->dev->name, priv->lport,
			(long long)atomic64_read(&priv->rx_packets),
			(long long)atomic64_read(&priv->rx_bytes),
			(long long)atomic64_read(&priv->rx_errors),
			(long long)atomic64_read(&priv->rx_dropped),
			(long long)atomic64_read(&priv->tx_packets),
			(long long)atomic64_read(&priv->tx_bytes),
			(long long)atomic64_read(&priv->tx_errors),
			(long long)atomic64_read(&priv->tx_dropped));
	}
	pr_info("xrdp_m3: netdev: exit raw rx_delivered=%lld rx_bad=%lld rx_noport=%lld tx_frames=%lld napi_rings=%d\n",
		(long long)atomic64_read(&nd_raw_rx_delivered),
		(long long)atomic64_read(&nd_raw_rx_bad),
		(long long)atomic64_read(&nd_raw_rx_noport),
		(long long)atomic64_read(&nd_raw_tx_frames),
		nd_napi_count);
	xrdp_m3_nd_free_all();
}
