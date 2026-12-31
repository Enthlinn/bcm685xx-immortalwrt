// SPDX-License-Identifier: GPL-2.0
/*
 * BCM6858 UBUS master-port node and decode-window programming.
 *
 * Ported from vendor shared/opensource/drivers/bcm_ubus_impl1.c for the
 * 6.18 out-of-tree build.  The production kernel runs bcm_ubus_config()
 * from bcm_misc_hw_init() (arch_initcall), so all UBUS masters get their
 * token credits and DDR/FPM decode windows before RDPA starts the Runner.
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/io.h>
#include <linux/types.h>
#include <linux/errno.h>
#include <bcm_ubus4.h>

#define UBUS_MST_NODE_SIZE	0x1000
#define UBUS_MST_TOKEN_OFFSET	0x400
#define UBUS_MST_TOKEN_COUNT	128
#define UBUS_MST_DECODE_OFFSET	0x610
#define UBUS_MST_DECODE_STRIDE	12

#define UBUS_DECODE_PID_B53	2
#define UBUS_DECODE_SIZE_SHIFT	8
#define UBUS_DECODE_ENABLE_ADDR_ONLY	(1U << 17)
#define UBUS_DECODE_CACHE_BITS		(1U << 19)
#define UBUS_DECODE_WIN0		0
#define UBUS_DECODE_WIN1		1

#define UBUS_BIU_PHYS_BASE	0x810a0000
#define UBUS_BIU_SIZE		0x400
#define UBUS_BIU_LUT_OFFSET	0x00
#define UBUS_BIU_DEPTH_OFFSET	0x80
#define UBUS_BIU_CBS_OFFSET	0x90
#define UBUS_BIU_CIR_OFFSET	0xb0
#define UBUS_BIU_REF_OFFSET	0xc0

extern int BcmMemReserveGetByName(char *name, void **addr, unsigned int *size);

static const phys_addr_t ubus_mst_node_phys[MST_PORT_NODE_LAST] = {
	[MST_PORT_NODE_PCIE0] = 0x8300c000,
	[MST_PORT_NODE_PCIE1] = 0x83014000,
	[MST_PORT_NODE_B53] = 0x83020000,
	[MST_PORT_NODE_SATA] = 0x83030000,
	[MST_PORT_NODE_USB] = 0x83038000,
	[MST_PORT_NODE_PMC] = 0x83044000,
	[MST_PORT_NODE_APM] = 0x8304c000,
	[MST_PORT_NODE_PER] = 0x83058000,
	[MST_PORT_NODE_DMA0] = 0x83464000,
	[MST_PORT_NODE_DMA1] = 0x83468000,
	[MST_PORT_NODE_RQ0] = 0x83480000,
	[MST_PORT_NODE_RQ1] = 0x83488000,
	[MST_PORT_NODE_RQ2] = 0x83490000,
	[MST_PORT_NODE_RQ3] = 0x83498000,
	[MST_PORT_NODE_NATC] = 0x834a0000,
	[MST_PORT_NODE_DQM] = 0x834a4000,
	[MST_PORT_NODE_QM] = 0x834ac000,
};

/*
 * 1 GiB DDR window (2^30) starting at address 0.  This is the value the
 * vendor derives from getMemorySize() on the 1 GiB BGW320-505 board; it
 * must be a power of two for the UBUS decode attributes.
 */
unsigned int g_board_size_power_of_2;
EXPORT_SYMBOL(g_board_size_power_of_2);

int log2_32(unsigned int value)
{
	unsigned int result = 0;

	if (!value)
		return 0;
	while (value > 1) {
		++result;
		value >>= 1;
	}
	return result;
}
EXPORT_SYMBOL(log2_32);

int ubus_master_set_token_credits(MST_PORT_NODE node, int token, int credits)
{
	phys_addr_t phys;
	void __iomem *base;

	if ((unsigned int)node >= MST_PORT_NODE_LAST ||
	    token < 0 || token >= UBUS_MST_TOKEN_COUNT)
		return -EINVAL;

	phys = ubus_mst_node_phys[node];
	if (!phys)
		return -ENODEV;

	base = ioremap(phys, UBUS_MST_NODE_SIZE);
	if (!base)
		return -ENOMEM;

	writel((u32)credits, base + UBUS_MST_TOKEN_OFFSET +
	       (unsigned int)token * sizeof(u32));
	iounmap(base);
	return 0;
}
EXPORT_SYMBOL(ubus_master_set_token_credits);

int ubus_master_decode_wnd_cfg(MST_PORT_NODE node, int win,
			       unsigned int phys_addr,
			       unsigned int size_power_of_2,
			       int port_id,
			       unsigned int cache_bit_en)
{
	void __iomem *base;
	u32 attr;
	unsigned int off;
	phys_addr_t phys;

	if ((unsigned int)node >= MST_PORT_NODE_LAST ||
	    win < 0 || win > 3 || size_power_of_2 > 31)
		return -EINVAL;
	if (phys_addr & ((1ULL << size_power_of_2) - 1))
		return -EINVAL;

	phys = ubus_mst_node_phys[node];
	if (!phys)
		return -ENODEV;

	base = ioremap(phys, UBUS_MST_NODE_SIZE);
	if (!base)
		return -ENOMEM;

	off = UBUS_MST_DECODE_OFFSET + win * UBUS_MST_DECODE_STRIDE;
	attr = UBUS_DECODE_ENABLE_ADDR_ONLY |
	       (size_power_of_2 << UBUS_DECODE_SIZE_SHIFT) |
	       port_id;
	if (port_id == UBUS_DECODE_PID_B53 && cache_bit_en)
		attr |= UBUS_DECODE_CACHE_BITS;

	writel(phys_addr >> 8, base + off);
	writel(phys_addr >> 8, base + off + 4);
	writel(attr, base + off + 8);
	iounmap(base);
	return 0;
}
EXPORT_SYMBOL(ubus_master_decode_wnd_cfg);

static void ubus_master_port_node_cfg(void)
{
	/* Non-CFE BCM96858 setup from vendor bcm_ubus_impl1.c. */
	ubus_master_set_token_credits(MST_PORT_NODE_PER, 1, 1);
	ubus_master_set_token_credits(MST_PORT_NODE_USB, 1, 4);
	ubus_master_set_token_credits(MST_PORT_NODE_PMC, 1, 1);
	ubus_master_set_token_credits(MST_PORT_NODE_DMA0, 1, 9);
	ubus_master_set_token_credits(MST_PORT_NODE_DMA1, 1, 9);
	ubus_master_set_token_credits(MST_PORT_NODE_NATC, 1, 4);
	ubus_master_set_token_credits(MST_PORT_NODE_QM, 1, 10);
	ubus_master_set_token_credits(MST_PORT_NODE_DQM, 1, 7);
	ubus_master_set_token_credits(MST_PORT_NODE_RQ0, 1, 8);
	ubus_master_set_token_credits(MST_PORT_NODE_RQ1, 1, 4);
	ubus_master_set_token_credits(MST_PORT_NODE_RQ2, 1, 4);
	ubus_master_set_token_credits(MST_PORT_NODE_RQ3, 1, 4);
}

/*
 * BIU PID-to-queue mapping.  Register layout and values are identical to
 * vendor configure_biu_pid_to_queue() for BCM96858.
 */
static int configure_biu_pid_to_queue(void)
{
	void __iomem *base;
	int rc = 0;

	base = ioremap(UBUS_BIU_PHYS_BASE, UBUS_BIU_SIZE);
	if (!base)
		return -ENOMEM;

	/* SRC_PID LUT: lut0 {0,0,0,0,1,1,1,1}, lut1 {0,0,0,2,3,4,3,5} */
	writel(0x11110000, base + UBUS_BIU_LUT_OFFSET + 0x0);
	writel(0x53432000, base + UBUS_BIU_LUT_OFFSET + 0x4);

	/* Queue depth: {0x10,0x10,8,8}, {8,8,0,0} */
	writel(0x08081010, base + UBUS_BIU_DEPTH_OFFSET + 0x0);
	writel(0x00000808, base + UBUS_BIU_DEPTH_OFFSET + 0x4);

	/* CBS thresholds: {0x100,0x100}, {0x1000,0x400}, {0x400,0x1000} */
	writel(0x01000100, base + UBUS_BIU_CBS_OFFSET + 0x0);
	writel(0x04001000, base + UBUS_BIU_CBS_OFFSET + 0x4);
	writel(0x10000400, base + UBUS_BIU_CBS_OFFSET + 0x8);

	/* CIR increments: {1,1,4,4}, {2,3,0,0} */
	writel(0x04040101, base + UBUS_BIU_CIR_OFFSET + 0x0);
	writel(0x00000302, base + UBUS_BIU_CIR_OFFSET + 0x4);

	/* Ref counters: {7,4,2,2,3,2,0,0} */
	writel(0x00232247, base + UBUS_BIU_REF_OFFSET + 0x0);

	iounmap(base);
	return rc;
}

static void ubus_masters_remap_fpm_pool(void)
{
	void *fpm_va;
	unsigned int fpm_size;
	phys_addr_t fpm_phys;
	unsigned int fpm_pow2;
	int i;

	if (BcmMemReserveGetByName("fpm_pool", &fpm_va, &fpm_size)) {
		pr_warn("bcm_ubus: failed to get fpm_pool reserved memory\n");
		return;
	}
	fpm_phys = virt_to_phys(fpm_va);
	fpm_pow2 = log2_32(fpm_size);
	for (i = 0; i < MST_PORT_NODE_LAST; i++) {
		if (ubus_master_decode_wnd_cfg(i, UBUS_DECODE_WIN1, fpm_phys,
					       fpm_pow2, UBUS_DECODE_PID_B53, 0)) {
			pr_warn("bcm_ubus: FPM decode window failed for master %d phys=%pa pow2=%u\n",
				i, &fpm_phys, fpm_pow2);
			break;
		}
	}
}

void bcm_ubus_config(void)
{
	int i, rc;

	/* BGW320-505 has 1 GiB RAM; the 4.1 vendor code derives the same
	 * power-of-two size from getMemorySize().
	 */
	g_board_size_power_of_2 = 30;

	ubus_master_port_node_cfg();

	/* All UBUS masters: window 0 maps the whole DDR coherently, matching
	 * production CONFIG_BCM_GLB_COHERENCY=y.
	 */
	for (i = 0; i < MST_PORT_NODE_LAST; i++) {
		rc = ubus_master_decode_wnd_cfg(i, UBUS_DECODE_WIN0, 0,
						g_board_size_power_of_2,
						UBUS_DECODE_PID_B53, 1);
		if (rc)
			pr_warn("bcm_ubus: DDR decode window failed for master %d: %d\n",
				i, rc);
	}

	rc = configure_biu_pid_to_queue();
	if (rc)
		pr_warn("bcm_ubus: BIU queue config failed: %d\n", rc);

	/* FPM pool stays non-coherent (CONFIG_BCM_FPM_COHERENCY_EXCLUDE). */
	ubus_masters_remap_fpm_pool();

	pr_debug("bcm_ubus: masters configured (DDR window 2^%u, FPM non-coherent)\n",
		g_board_size_power_of_2);
}
EXPORT_SYMBOL(bcm_ubus_config);
