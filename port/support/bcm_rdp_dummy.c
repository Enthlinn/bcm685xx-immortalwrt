// SPDX-License-Identifier: GPL-2.0
/*
 * DMA device used by the RDPA coherent-memory allocators.
 *
 * The vendor misc_hw_init creates a child device with a 40-bit coherent DMA
 * mask on BCM6858.  The ported rdp_mm.h only needs a struct device with a
 * valid dma_mask/coherent_dma_mask for dma_alloc_coherent() and
 * dma_free_coherent(); on arm64 those allocations use the direct DMA path.
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/slab.h>
#include <linux/device.h>
#include <linux/dma-mapping.h>

#include "bcm_rdp_dummy.h"

static struct device *bcm_rdp_dummy_device;
static u64 bcm_rdp_dummy_dma_mask = DMA_BIT_MASK(40);

struct device *rdp_dummy_dev;
EXPORT_SYMBOL(rdp_dummy_dev);

static void bcm_rdp_dummy_release(struct device *dev)
{
	kfree(dev);
}

int bcm_rdp_dummy_dev_init(void)
{
	struct device *dev;
	int err;

	if (rdp_dummy_dev)
		return 0;

	dev = kzalloc(sizeof(*dev), GFP_KERNEL);
	if (!dev)
		return -ENOMEM;

	device_initialize(dev);
	dev->release = bcm_rdp_dummy_release;
	err = dev_set_name(dev, "rdp-dummy");
	if (err) {
		put_device(dev);
		return err;
	}

	dev->dma_mask = &bcm_rdp_dummy_dma_mask;
	dev->coherent_dma_mask = DMA_BIT_MASK(40);
	/* BCM6858 has CONFIG_BCM_GLB_COHERENCY=y: all DMA agents are I/O
	 * coherent.  The vendor creates the dummy device with a coherent
	 * DMA mapping (arch_setup_dma_ops(dev, true)); that helper is not
	 * exported to modules, so set the flag directly.  This makes
	 * dma_alloc_coherent() use the direct coherent path instead of a
	 * per-allocation vmap(), which is illegal under bdmf_lock()'s
	 * spin_lock_bh() context. */
	dev->dma_coherent = true;

	bcm_rdp_dummy_device = dev;
	rdp_dummy_dev = dev;
	pr_info("bcm_rdp_dummy: DMA device ready (40-bit coherent mask, coherent)\n");
	return 0;
}

void bcm_rdp_dummy_dev_cleanup(void)
{
	struct device *dev = bcm_rdp_dummy_device;

	if (!dev)
		return;

	bcm_rdp_dummy_device = NULL;
	rdp_dummy_dev = NULL;
	put_device(dev);
}
