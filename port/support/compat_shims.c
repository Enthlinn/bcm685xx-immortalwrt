// SPDX-License-Identifier: GPL-2.0
/*
 * Minimal 6.18 mainline compatibility glue for the 4.1 Broadcom kernel
 * patch layer used by the BGW320 (BCM6858) driver port.
 * As features get ported (boardparms/GPIO/IRQ/RU map now live in
 * port/support), their stubs are removed from here.
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/netdevice.h>
#include <linux/string.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/bcm_6_18_compat.h>
#include <linux/blog.h>
#include <linux/bcm_log.h>
#include <linux/nbuff.h>
#include <mac_drv.h>
#include <linux/device.h>
#include <wan_drv.h>

/* ---- bcmFun registry (bcm_log.c in the 4.1 tree) ---- */
static bcmFun_t *bcm_fun_table[256];

void bcmFun_reg(bcmFunId_t funId, bcmFun_t *f)
{
	if ((unsigned int)funId < ARRAY_SIZE(bcm_fun_table)) {
		bcm_fun_table[funId] = f;
		pr_info("bcmFun_reg: id %d registered (shim)\n", funId);
	}
}
EXPORT_SYMBOL(bcmFun_reg);

void bcmFun_dereg(bcmFunId_t funId)
{
	if ((unsigned int)funId < ARRAY_SIZE(bcm_fun_table))
		bcm_fun_table[funId] = NULL;
}
EXPORT_SYMBOL(bcmFun_dereg);

bcmFun_t *bcmFun_get(bcmFunId_t funId)
{
	if ((unsigned int)funId < ARRAY_SIZE(bcm_fun_table))
		return bcm_fun_table[funId];
	return NULL;
}
EXPORT_SYMBOL(bcmFun_get);

/* ---- Blog stubs (flow cache / logging disabled on mainline bring-up) ---- */
DEFINE_SPINLOCK(blog_lock_g);

void blog_lock(void)
{
	spin_lock_bh(&blog_lock_g);
}
EXPORT_SYMBOL(blog_lock);

void blog_unlock(void)
{
	spin_unlock_bh(&blog_lock_g);
}
EXPORT_SYMBOL(blog_unlock);

BlogAction_t _blog_emit(void *nbuff_p, void *dev_p,
			uint32_t encap, uint32_t channel, uint32_t phyHdr)
{
	return PKT_NORM;
}
EXPORT_SYMBOL(_blog_emit);

BlogAction_t blog_finit_locked(struct fkbuff *fkb_p, void *dev_p,
			       uint32_t encap, uint32_t channel, uint32_t phyHdr,
			       BlogFcArgs_t *fc_args)
{
	return PKT_NORM;
}
EXPORT_SYMBOL(blog_finit_locked);

BlogAction_t blog_finit(struct fkbuff *fkb_p, void *dev_p,
			uint32_t encap, uint32_t channel, uint32_t phyHdr)
{
	return PKT_NORM;
}
EXPORT_SYMBOL(blog_finit);

/* ---- MAC address helpers moved to bcm_mac.c (per-port, DT brcm_nvram) ---- */

/* ---- skb_header_alloc (4.1 net/core/skbuff.c) ---- */
struct sk_buff *skb_header_alloc(void)
{
	struct sk_buff *skb = alloc_skb(0, GFP_ATOMIC);

	if (!skb)
		return NULL;
	/* release the tiny data area allocated by alloc_skb(0); the caller
	 * replaces head/data with an FPM/GBPM buffer in skb_headerinit(). */
	kfree(skb->head);
	return skb;
}
EXPORT_SYMBOL(skb_header_alloc);

/* ---- fkb_free minimal implementation (until nbuff/fkb is ported) ---- */
void fkb_free(FkBuff_t *fkb_p)
{
	if (!fkb_p)
		return;
	if (fkb_p->recycle_hook)
		fkb_p->recycle_hook(FKBUFF_2_PNBUFF(fkb_p),
				    fkb_p->recycle_context, 0);
	else
		kfree(fkb_p);
}
EXPORT_SYMBOL(fkb_free);

/* ---- TCP local-termination hook (4.1 tcp_ipv4.c) ---- */
int bcm_tcp_v4_recv(pNBuff_t pNBuff, BlogFcArgs_t *fc_args)
{
	return 0;
}
EXPORT_SYMBOL(bcm_tcp_v4_recv);

/* ---- 6858 has no UNIMAC block; mac_drv.c still references the symbol ---- */
mac_drv_t mac_drv_unimac;
EXPORT_SYMBOL(mac_drv_unimac);

/* ---- external interrupt info (4.1 bcm_extirq.c); no ext-irq users in bring-up ---- */
unsigned int kerSysGetExtIntInfo(unsigned int irq)
{
	return 0;
}
EXPORT_SYMBOL(kerSysGetExtIntInfo);

/* ---- scratchpad (4.1 PSP key/value store) ----
 * The vendor NVRAM-backed PSP lives in the Broadcom bootloader/scratchpad
 * driver. Keep a small in-kernel store with the same get/set semantics so
 * RDPA middleware defaults (RdpaWanType/WanRate/IpClassMethod/...) persist
 * across driver init even without the 4.1 flash driver.
 */
#define BCM_PSP_MAX_KEYS	16
#define BCM_PSP_KEY_LEN		32
#define BCM_PSP_VAL_LEN		32

struct bcm_psp_entry {
	char key[BCM_PSP_KEY_LEN];
	char val[BCM_PSP_VAL_LEN];
};

static DEFINE_SPINLOCK(bcm_psp_lock);
static struct bcm_psp_entry bcm_psp_store[BCM_PSP_MAX_KEYS];

static struct bcm_psp_entry *bcm_psp_find(const char *name)
{
	int i;

	for (i = 0; i < BCM_PSP_MAX_KEYS; i++) {
		if (bcm_psp_store[i].key[0] &&
		    !strcmp(bcm_psp_store[i].key, name))
			return &bcm_psp_store[i];
	}
	return NULL;
}

int kerSysScratchPadGet(char *tokName, char *tokBuf, int bufLen)
{
	struct bcm_psp_entry *e;
	unsigned long flags;
	int len = 0;

	if (!tokName || !tokBuf || bufLen <= 0)
		return -1;

	spin_lock_irqsave(&bcm_psp_lock, flags);
	e = bcm_psp_find(tokName);
	if (e) {
		len = strscpy(tokBuf, e->val, bufLen);
		if (len < 0) {
			/* value longer than caller buffer: still report length */
			len = strlen(e->val);
			tokBuf[bufLen - 1] = '\0';
		}
	}
	spin_unlock_irqrestore(&bcm_psp_lock, flags);
	return e ? len : 0;
}
EXPORT_SYMBOL(kerSysScratchPadGet);

int kerSysScratchPadSet(char *tokName, char *tokBuf, int bufLen)
{
	struct bcm_psp_entry *e;
	unsigned long flags;
	int i, ret = 0;

	if (!tokName || !tokBuf || bufLen < 0 ||
	    strlen(tokName) >= BCM_PSP_KEY_LEN ||
	    bufLen >= BCM_PSP_VAL_LEN)
		return -1;

	spin_lock_irqsave(&bcm_psp_lock, flags);
	e = bcm_psp_find(tokName);
	if (!e) {
		for (i = 0; i < BCM_PSP_MAX_KEYS; i++) {
			if (!bcm_psp_store[i].key[0]) {
				e = &bcm_psp_store[i];
				strscpy(e->key, tokName, sizeof(e->key));
				break;
			}
		}
	}
	if (!e) {
		ret = -ENOMEM;
	} else {
		memcpy(e->val, tokBuf, bufLen);
		e->val[bufLen] = '\0';
	}
	spin_unlock_irqrestore(&bcm_psp_lock, flags);
	return ret;
}
EXPORT_SYMBOL(kerSysScratchPadSet);

/* ---- 6.18 removed dev_kfree_skb_thread(); nbuff.h fallback path ---- */
void dev_kfree_skb_thread(struct sk_buff *skb)
{
	dev_kfree_skb_any(skb);
}
EXPORT_SYMBOL(dev_kfree_skb_thread);

/* ---- WAN serdes / PRBS ----
 * Implemented in bcm_wan_serdes.c (BCM6858 GPON Eagle ONU10G PMI /
 * WAN RU MMIO sequence and PRBS generator/status).
 */

MODULE_DESCRIPTION("BCM6858 support shims and mainline compatibility glue");
