// SPDX-License-Identifier: GPL-2.0
/*
 * 6.18 port of the 4.1 BCM skb_headerinit() helper
 * (from kernel/net/core/skbuff.c of the Broadcom 4.1 tree).
 */
#include <linux/module.h>
#include <linux/skbuff.h>
#include <linux/string.h>
#include <linux/bcm_6_18_compat.h>

void skb_headerinit(unsigned int headroom, unsigned int datalen,
		    struct sk_buff *skb, unsigned char *data,
		    RecycleFuncP recycle_hook, unsigned long recycle_context,
		    struct blog_t *blog_p)
{
	memset(skb, 0, offsetof(struct sk_buff, truesize));

	skb->truesize = datalen + sizeof(struct sk_buff);
	refcount_set(&skb->users, 1);
	skb->head = data - headroom;
	skb->data = data;
	skb_set_tail_pointer(skb, datalen);
	skb->end = skb->tail + (0x10 - (((uintptr_t)skb_tail_pointer(skb)) & 0xf));
	skb->len = datalen;

	skb->recycle_hook = recycle_hook;
	skb->recycle_context = recycle_context;
	skb->recycle_flags = SKB_RECYCLE | SKB_DATA_RECYCLE;
	skb->blog_p = blog_p;
	skb->fkbInSkb = NULL;
	skb->queue = NULL;
	memset(&skb->wl, 0, sizeof(skb->wl));

	atomic_set(&skb_shinfo(skb)->dataref, 1);
	skb_shinfo(skb)->nr_frags = 0;
	skb_shinfo(skb)->gso_size = 0;
	skb_shinfo(skb)->gso_segs = 0;
	skb_shinfo(skb)->gso_type = 0;
	skb_shinfo(skb)->tx_flags = 0;
	skb_shinfo(skb)->frag_list = NULL;
	memset(&skb_shinfo(skb)->hwtstamps, 0, sizeof(skb_shinfo(skb)->hwtstamps));
	skb_shinfo(skb)->dirty_p = NULL;
}
EXPORT_SYMBOL(skb_headerinit);
