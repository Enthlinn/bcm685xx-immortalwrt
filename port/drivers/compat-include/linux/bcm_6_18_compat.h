/* SPDX-License-Identifier: GPL-2.0 */
/*
 * BGW320 / BCM6858 mainline 6.18 compatibility shims.
 * Force-included into the Broadcom driver port (port/drivers).
 */
#ifndef _BCM_6_18_COMPAT_H
#define _BCM_6_18_COMPAT_H

#include <linux/skbuff.h>
#include <linux/timer.h>
#include <linux/random.h>
#include <linux/mii.h>
#include <linux/proc_fs.h>
#include <linux/netdevice.h>
#include <linux/string.h>

#ifndef PDE_DATA
#define PDE_DATA(inode) pde_data(inode)
#endif

/* 4.1 timer API names removed in 6.15+ */
#ifndef del_timer_sync
#define del_timer_sync(t) timer_delete_sync(t)
#endif
#ifndef del_timer
#define del_timer(t) timer_delete(t)
#endif
#ifndef init_timer
static inline void init_timer(struct timer_list *t)
{
	timer_setup(t, NULL, 0);
}
#endif

/* 4.1 random API removed in 6.2+ */
#ifndef prandom_u32
static inline u32 prandom_u32(void)
{
	return get_random_u32();
}
#endif
#ifndef prandom_seed
static inline void prandom_seed(unsigned int seed)
{
	(void)seed;
}
#endif

/* BCM priv_flags additions from 4.1. 6.18 has repurposed the same bits; the
 * values are kept bit-compatible with 4.1 for now (bridge/XDP offload off). */
#ifndef IFF_WANDEV
#define IFF_WANDEV (1U << 26)
#endif
#ifndef IFF_HW_SWITCH
#define IFF_HW_SWITCH (1U << 25)
#endif

/* 4.1 BCM skb helpers (4.1 net/core/skbuff.c additions). */
static inline int skb_avail_headroom(const struct sk_buff *skb)
{
	return (int)(skb->data - skb->head);
}

static inline size_t skb_aligned_size(void)
{
	return (sizeof(struct sk_buff) + 0x0f) & ~0x0fUL;
}

static inline void skb_bpm_tainted(struct sk_buff *skb)
{
	if (skb)
		skb->recycle_and_rnr_flags &= ~SKB_BPM_PRISTINE;
}

static inline void skb_data_pristine(struct sk_buff *skb)
{
	if (skb)
		skb->recycle_and_rnr_flags |= SKB_BPM_PRISTINE;
}

void skb_headerinit(unsigned int headroom, unsigned int datalen,
		    struct sk_buff *skb, unsigned char *data,
		    RecycleFuncP recycle_hook, unsigned long recycle_context,
		    struct blog_t *blog_p);


/* ---- BCM6858 4.1 kernel framework shims ---- */
#ifndef CONFIG_BCM_MAX_GEM_PORTS
#define CONFIG_BCM_MAX_GEM_PORTS 32
#endif
#ifndef NETDEV_PATH_HW_SUBPORTS_MAX
#define NETDEV_PATH_HW_SUBPORTS_MAX CONFIG_BCM_MAX_GEM_PORTS
#endif
#ifndef NETIF_F_EXTSTATS
#define NETIF_F_EXTSTATS ((netdev_features_t)0)
#endif
#ifndef SET_MODULE_OWNER
#define SET_MODULE_OWNER(dev) do { } while (0)
#endif

/* 4.1 BCM netdev_path helpers (field added to struct net_device by port patch) */
#ifndef netdev_path_is_root
#define netdev_path_is_root(_dev) ((_dev)->path.next_dev == NULL)
#define netdev_path_next_dev(_dev) ((_dev)->path.next_dev)
#define netdev_path_is_linked(_dev) ((_dev)->path.next_dev != NULL)
#define netdev_path_set_hw_port(_dev, _port, _type) do { \
	(_dev)->path.hw_port = (_port); \
	(_dev)->path.hw_port_type = (_type); \
} while (0)
#define netdev_path_set_hw_port_only(_dev, _port) do { \
	(_dev)->path.hw_port = (_port); \
} while (0)
#define netdev_path_get_hw_port(_dev) ((_dev)->path.hw_port)
#define netdev_path_get_hw_port_type(_dev) ((_dev)->path.hw_port_type)
#define netdev_path_get_hw_subport_mcast_idx(_dev) ((_dev)->path.hw_subport_mcast_idx)

static inline struct net_device *netdev_path_get_root(struct net_device *dev)
{
	while (!netdev_path_is_root(dev))
		dev = netdev_path_next_dev(dev);
	return dev;
}

static inline int netdev_path_set_hw_subport_mcast_idx(struct net_device *dev,
						       unsigned int subport_idx)
{
	dev->path.hw_subport_mcast_idx = subport_idx;
	return 0;
}
#endif

/* 4.1 BCM bridge notifier helpers (bridge offload not yet ported) */
#ifndef BREVT_IF_CHANGED
#define BREVT_IF_CHANGED 0
#define BREVT_STP_STATE_CHANGED 1
#endif
#ifndef IFNAMSIZ
#include <linux/if.h>
#endif
struct stpPortInfo {
	char portName[IFNAMSIZ];
	unsigned char stpState;
};
static inline int register_bridge_notifier(struct notifier_block *nb)
{
	return 0;
}
static inline int unregister_bridge_notifier(struct notifier_block *nb)
{
	return 0;
}
static inline int register_bridge_stp_notifier(struct notifier_block *nb)
{
	return 0;
}
static inline int unregister_bridge_stp_notifier(struct notifier_block *nb)
{
	return 0;
}
static inline struct net_device *bridge_get_next_port(char *brName,
						      unsigned int *portNum)
{
	return NULL;
}
static inline void bridge_get_br_list(char *brList, const unsigned int listSize)
{
	if (brList && listSize)
		brList[0] = '\0';
}
#endif /* _BCM_6_18_COMPAT_H */
