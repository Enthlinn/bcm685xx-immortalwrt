// SPDX-License-Identifier: GPL-2.0
/*
 * GPL reimplementation of the BCM6858 Global Buffer Pool Manager (GBPM)
 * interface consumed by the OpenWrt BDMF/RDPA modules.
 *
 * The vendor implementation (bcmdrivers/broadcom/char/bpm/bpm.c) is
 * proprietary.  This file keeps the observable contract required by the
 * ported drivers: a FIFO pool of fixed-size packet buffers, all-or-nothing
 * multi-buffer allocation, cacheline-aligned DMA-safe buffers, and the
 * gbpm_bind() hook layer used by the original generic gbpm.c.
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/slab.h>
#include <linux/mm.h>
#include <linux/spinlock.h>
#include <linux/skbuff.h>
#include <linux/nbuff.h>
#include <linux/gbpm.h>
#include <bcm_pkt_lengths.h>

#include "bcm_rdp_dummy.h"

#define GBPM_MAX_MEMSIZE	(64 * 1024)
#define GBPM_MAX_BUFFERS	32768
#define GBPM_MEM_PERCENT	10

struct bcm_gbpm_pool {
	spinlock_t lock;
	void **buf_pool;
	void **mem_pool;
	u32 total;
	u32 head;
	u32 tail;
	u32 last;
	u32 avail;
	u32 mem_count;
	u32 dyn_buf_lo_thresh;
	u32 max_dyn;
};

static struct bcm_gbpm_pool gbpm_pool;
static unsigned int gbpm_num_bufs;
module_param_named(gbpm_bufs, gbpm_num_bufs, uint, 0444);
MODULE_PARM_DESC(gbpm_bufs, "Override GBPM buffer count (0 = auto, 10% RAM)");

static gbpm_dyn_buf_lvl_hook_t gbpm_dyn_buf_lvl_hook_g;
static gbpm_alloc_mult_hook_t gbpm_alloc_mult_hook_g;
static gbpm_free_mult_hook_t gbpm_free_mult_hook_g;
static gbpm_alloc_hook_t gbpm_alloc_hook_g;
static gbpm_free_hook_t gbpm_free_hook_g;
static gbpm_resv_rx_hook_t gbpm_resv_rx_hook_g;
static gbpm_unresv_rx_hook_t gbpm_unresv_rx_hook_g;
static gbpm_get_total_bufs_hook_t gbpm_get_total_bufs_hook_g;
static gbpm_get_avail_bufs_hook_t gbpm_get_avail_bufs_hook_g;
static gbpm_get_max_dyn_bufs_hook_t gbpm_get_max_dyn_bufs_hook_g;

/* Binary-only vendor Wi-Fi modules reference this 4.19-era object. */
unsigned char gbpm_g[512] __aligned(8);
EXPORT_SYMBOL(gbpm_g);

static void *gbpm_alloc_buf_skb_attach(unsigned int len)
{
	struct sk_buff *skb = __dev_alloc_skb(len + 0x200, GFP_ATOMIC);

	if (!skb)
		return NULL;
	skb_reserve(skb, 0x100);
	skb->recycle_and_rnr_flags = 0;
	return skb;
}

static int gbpm_pool_dyn_buf_lvl(void)
{
	return READ_ONCE(gbpm_pool.avail) > READ_ONCE(gbpm_pool.dyn_buf_lo_thresh);
}

static int gbpm_pool_alloc_mult_buf(uint32_t num, void **buf_p)
{
	struct bcm_gbpm_pool *p = &gbpm_pool;
	unsigned long flags;
	u32 head;
	u32 i;

	if (!buf_p || !num)
		return num ? GBPM_ERROR : GBPM_SUCCESS;

	spin_lock_irqsave(&p->lock, flags);
	if (!p->total || p->avail < num) {
		spin_unlock_irqrestore(&p->lock, flags);
		return GBPM_ERROR;
	}

	head = p->head;
	for (i = 0; i < num; i++) {
		buf_p[i] = p->buf_pool[head];
		if (head >= p->last)
			head = 0;
		else
			head++;
	}
	p->head = head;
	p->avail -= num;
	spin_unlock_irqrestore(&p->lock, flags);

	return GBPM_SUCCESS;
}

static void gbpm_pool_free_mult_buf(uint32_t num, void **buf_p)
{
	struct bcm_gbpm_pool *p = &gbpm_pool;
	unsigned long flags;
	u32 tail;
	u32 i;

	if (!buf_p || !num)
		return;

	spin_lock_irqsave(&p->lock, flags);
	if (!p->total || p->avail + num > p->total) {
		spin_unlock_irqrestore(&p->lock, flags);
		return;
	}

	tail = p->tail;
	for (i = 0; i < num; i++) {
		if (!buf_p[i])
			continue;
		p->buf_pool[tail] = buf_p[i];
		if (tail >= p->last)
			tail = 0;
		else
			tail++;
		p->avail++;
	}
	p->tail = tail;
	spin_unlock_irqrestore(&p->lock, flags);
}

static void *gbpm_pool_alloc_buf(void)
{
	void *buf = NULL;

	if (gbpm_pool_alloc_mult_buf(1, &buf) != GBPM_SUCCESS)
		return NULL;
	return buf;
}

static void gbpm_pool_free_buf(void *buf_p)
{
	gbpm_pool_free_mult_buf(1, &buf_p);
}

static int gbpm_pool_resv_rx_buf(gbpm_port_t port, uint32_t chnl,
				 uint32_t num_rx_buf, uint32_t alloc_trig_thresh)
{
	if (port >= GBPM_PORT_MAX || chnl >= GBPM_RXCHNL_MAX ||
	    num_rx_buf < alloc_trig_thresh)
		return GBPM_ERROR;
	return GBPM_SUCCESS;
}

static int gbpm_pool_unresv_rx_buf(gbpm_port_t port, uint32_t chnl)
{
	if (port >= GBPM_PORT_MAX || chnl >= GBPM_RXCHNL_MAX)
		return GBPM_ERROR;
	return GBPM_SUCCESS;
}

static uint32_t gbpm_pool_get_total_bufs(void)
{
	return READ_ONCE(gbpm_pool.total);
}

static uint32_t gbpm_pool_get_avail_bufs(void)
{
	return READ_ONCE(gbpm_pool.avail);
}

static uint32_t gbpm_pool_get_max_dyn_bufs(void)
{
	return READ_ONCE(gbpm_pool.max_dyn);
}

static void gbpm_pool_destroy(void)
{
	struct bcm_gbpm_pool *p = &gbpm_pool;
	void **buf_pool;
	void **mem_pool;
	u32 mem_count;
	u32 i;

	buf_pool = p->buf_pool;
	mem_pool = p->mem_pool;
	mem_count = p->mem_count;
	p->buf_pool = NULL;
	p->mem_pool = NULL;
	p->mem_count = 0;
	p->total = 0;
	p->avail = 0;
	p->max_dyn = 0;

	for (i = 0; i < mem_count; i++)
		kfree(mem_pool[i]);
	kvfree(mem_pool);
	kvfree(buf_pool);
}

static void gbpm_pool_create(void)
{
	struct bcm_gbpm_pool *p = &gbpm_pool;
	u64 total_bytes;
	u64 pool_bytes;
	u32 target;
	u32 bufs_per_mem;
	u32 max_chunks;
	u32 remaining;

	spin_lock_init(&p->lock);
	target = gbpm_num_bufs;
	if (!target) {
		total_bytes = (u64)totalram_pages() * PAGE_SIZE;
		pool_bytes = (total_bytes / 100) * GBPM_MEM_PERCENT;
		target = div_u64(pool_bytes, BCM_PKTBUF_SIZE);
	}
	if (target > GBPM_MAX_BUFFERS)
		target = GBPM_MAX_BUFFERS;
	if (!target) {
		pr_err("bcm_gbpm: zero buffer target (BCM_PKTBUF_SIZE=%zu)\n",
		       (size_t)BCM_PKTBUF_SIZE);
		return;
	}

	bufs_per_mem = (GBPM_MAX_MEMSIZE - L1_CACHE_BYTES) / BCM_PKTBUF_SIZE;
	if (!bufs_per_mem)
		bufs_per_mem = 1;
	max_chunks = DIV_ROUND_UP(target, bufs_per_mem);

	p->buf_pool = kvmalloc_array(target, sizeof(void *), GFP_KERNEL);
	p->mem_pool = kvmalloc_array(max_chunks, sizeof(void *), GFP_KERNEL);
	if (!p->buf_pool || !p->mem_pool) {
		pr_err("bcm_gbpm: failed to allocate pool tables (target=%u)\n",
		       target);
		kvfree(p->buf_pool);
		kvfree(p->mem_pool);
		p->buf_pool = NULL;
		p->mem_pool = NULL;
		return;
	}

	remaining = target;
	while (remaining && p->mem_count < max_chunks) {
		u32 chunk_bufs = min_t(u32, bufs_per_mem, remaining);
		size_t alloc_size = (size_t)chunk_bufs * BCM_PKTBUF_SIZE +
				    L1_CACHE_BYTES;
		void *mem;
		u8 *aligned;
		u32 i;

		mem = kmalloc(alloc_size, GFP_KERNEL | __GFP_NOWARN);
		if (!mem)
			break;
		p->mem_pool[p->mem_count++] = mem;
		memset(mem, 0, alloc_size);
		cache_flush_len(mem, alloc_size);
		aligned = PTR_ALIGN(mem, L1_CACHE_BYTES);

		for (i = 0; i < chunk_bufs; i++)
			p->buf_pool[p->total++] =
				aligned + (size_t)i * BCM_PKTBUF_SIZE;
		remaining -= chunk_bufs;
	}

	if (!p->total) {
		pr_err("bcm_gbpm: no packet buffers allocated (target=%u, size=%zu)\n",
		       target, (size_t)BCM_PKTBUF_SIZE);
		gbpm_pool_destroy();
		return;
	}

	p->last = p->total - 1;
	p->head = 0;
	p->tail = 0;
	p->avail = p->total;
	p->max_dyn = p->total;
	p->dyn_buf_lo_thresh = (p->max_dyn * 10) / 100;
	pr_info("bcm_gbpm: %u buffers x %zu bytes (%u chunks)%s\n",
		p->total, (size_t)BCM_PKTBUF_SIZE, p->mem_count,
		p->total < target ? " [partial]" : "");
}

int gbpm_get_dyn_buf_level(void)
{
	return gbpm_dyn_buf_lvl_hook_g ? gbpm_dyn_buf_lvl_hook_g() : 1;
}
EXPORT_SYMBOL(gbpm_get_dyn_buf_level);

int gbpm_resv_rx_buf(gbpm_port_t port, uint32_t chnl,
		     uint32_t num_rx_buf, uint32_t bulk_alloc_count)
{
	return gbpm_resv_rx_hook_g ?
		gbpm_resv_rx_hook_g(port, chnl, num_rx_buf, bulk_alloc_count) :
		GBPM_ERROR;
}
EXPORT_SYMBOL(gbpm_resv_rx_buf);

int gbpm_unresv_rx_buf(gbpm_port_t port, uint32_t chnl)
{
	return gbpm_unresv_rx_hook_g ?
		gbpm_unresv_rx_hook_g(port, chnl) : GBPM_ERROR;
}
EXPORT_SYMBOL(gbpm_unresv_rx_buf);

int gbpm_alloc_mult_buf(uint32_t num, void **buf_p)
{
	return gbpm_alloc_mult_hook_g ?
		gbpm_alloc_mult_hook_g(num, buf_p) : GBPM_ERROR;
}
EXPORT_SYMBOL(gbpm_alloc_mult_buf);

void gbpm_free_mult_buf(uint32_t num, void **buf_p)
{
	if (gbpm_free_mult_hook_g)
		gbpm_free_mult_hook_g(num, buf_p);
}
EXPORT_SYMBOL(gbpm_free_mult_buf);

void *gbpm_alloc_buf(void)
{
	return gbpm_alloc_hook_g ? gbpm_alloc_hook_g() : NULL;
}
EXPORT_SYMBOL(gbpm_alloc_buf);

void gbpm_free_buf(void *buf_p)
{
	if (gbpm_free_hook_g)
		gbpm_free_hook_g(buf_p);
}
EXPORT_SYMBOL(gbpm_free_buf);

uint32_t gbpm_get_total_bufs(void)
{
	return gbpm_get_total_bufs_hook_g ? gbpm_get_total_bufs_hook_g() : 0;
}
EXPORT_SYMBOL(gbpm_get_total_bufs);

uint32_t gbpm_get_avail_bufs(void)
{
	return gbpm_get_avail_bufs_hook_g ? gbpm_get_avail_bufs_hook_g() : 0;
}
EXPORT_SYMBOL(gbpm_get_avail_bufs);

uint32_t gbpm_get_max_dyn_bufs(void)
{
	return gbpm_get_max_dyn_bufs_hook_g ? gbpm_get_max_dyn_bufs_hook_g() : 0;
}
EXPORT_SYMBOL(gbpm_get_max_dyn_bufs);

void gbpm_queue_work(void)
{
}
EXPORT_SYMBOL(gbpm_queue_work);

void gbpm_bind(gbpm_dyn_buf_lvl_hook_t gbpm_dyn_buf_lvl,
	       gbpm_alloc_mult_hook_t gbpm_alloc_mult,
	       gbpm_free_mult_hook_t gbpm_free_mult,
	       gbpm_alloc_hook_t gbpm_alloc,
	       gbpm_free_hook_t gbpm_free,
	       gbpm_resv_rx_hook_t gbpm_resv_rx,
	       gbpm_unresv_rx_hook_t gbpm_unresv_rx,
	       gbpm_get_total_bufs_hook_t gbpm_get_total_bufs,
	       gbpm_get_avail_bufs_hook_t gbpm_get_avail_bufs,
	       gbpm_get_max_dyn_bufs_hook_t gbpm_get_max_dyn_bufs)
{
	gbpm_dyn_buf_lvl_hook_g = gbpm_dyn_buf_lvl;
	gbpm_alloc_mult_hook_g = gbpm_alloc_mult;
	gbpm_free_mult_hook_g = gbpm_free_mult;
	gbpm_alloc_hook_g = gbpm_alloc;
	gbpm_free_hook_g = gbpm_free;
	gbpm_resv_rx_hook_g = gbpm_resv_rx;
	gbpm_unresv_rx_hook_g = gbpm_unresv_rx;
	gbpm_get_total_bufs_hook_g = gbpm_get_total_bufs;
	gbpm_get_avail_bufs_hook_g = gbpm_get_avail_bufs;
	gbpm_get_max_dyn_bufs_hook_g = gbpm_get_max_dyn_bufs;
}
EXPORT_SYMBOL(gbpm_bind);

void gbpm_unbind(void)
{
	gbpm_dyn_buf_lvl_hook_g = NULL;
	gbpm_alloc_mult_hook_g = NULL;
	gbpm_free_mult_hook_g = NULL;
	gbpm_alloc_hook_g = NULL;
	gbpm_free_hook_g = NULL;
	gbpm_resv_rx_hook_g = NULL;
	gbpm_unresv_rx_hook_g = NULL;
	gbpm_get_total_bufs_hook_g = NULL;
	gbpm_get_avail_bufs_hook_g = NULL;
	gbpm_get_max_dyn_bufs_hook_g = NULL;
}
EXPORT_SYMBOL(gbpm_unbind);

void bcm_gbpm_cleanup(void)
{
	gbpm_unbind();
	gbpm_pool_destroy();
}

extern int BpSetBoardId(const char *pszBoardId);

static int __init bcm_gbpm_init(void)
{
	int err;

	/* Vendor pmc_wan.c is a postcore_initcall.  In this modular target
	 * there is no built-in PMC driver, so power up WAN before RDPA's
	 * system_post_init touches WANBBH. */
	{
		extern int bcm_pmc_wan_init(void);
		extern int bcm_pmc_xrdp_init(void);
		bcm_pmc_xrdp_init();
		bcm_pmc_wan_init();
	}

	/* The 6858 OpenWrt target currently targets the single BGW320-505 board.
	 * Vendor board_image/bcm63xx_flash normally calls this from the NVRAM
	 * character driver; bind the matching boardparms entry before any
	 * dependent driver (enet/rdpa) asks for EnetMacInfo.
	 */
	err = BpSetBoardId("BGW320-505");
	if (err)
		pr_warn("bcm_gbpm: BpSetBoardId(BGW320-505) failed: %d\n", err);

	/* Populate bcm_io_block_address[] before rdpa_core's remap_ru_blocks()
	 * adjusts the Runner block base addresses. This normally runs as a
	 * subsys_initcall, but is skipped when this package is built as a module. */
	{
		extern int bcm_legacy_io_map_init(void);
		bcm_legacy_io_map_init();
	}

	/*
	 * Production bcm_misc_hw_init() calls bcm_ubus_config() before RDPA
	 * starts.  Program master token credits, coherent DDR decode windows,
	 * BIU queues and the non-coherent FPM window; without these the
	 * Runner cannot fetch TX frames from DDR and CPU TX/RX stalls.
	 */
	{
		extern void bcm_ubus_config(void);
		bcm_ubus_config();
	}

	err = bcm_rdp_dummy_dev_init();
	if (err)
		return err;

	((void **)gbpm_g)[7] = (void *)gbpm_alloc_buf_skb_attach;
	gbpm_pool_create();
	gbpm_bind(gbpm_pool_dyn_buf_lvl,
		  gbpm_pool_alloc_mult_buf,
		  gbpm_pool_free_mult_buf,
		  gbpm_pool_alloc_buf,
		  gbpm_pool_free_buf,
		  gbpm_pool_resv_rx_buf,
		  gbpm_pool_unresv_rx_buf,
		  gbpm_pool_get_total_bufs,
		  gbpm_pool_get_avail_bufs,
		  gbpm_pool_get_max_dyn_bufs);

	/* SFP-1: read-only SFP cage EEPROM probe (sfp_i2c_bb.c). Runs after
	 * legacy IO mapping so the GPIO register window is usable. */
	{
		extern int sfp_scan_init(void);
		sfp_scan_init();
	}

	return 0;
}
module_init(bcm_gbpm_init);
