// SPDX-License-Identifier: GPL-2.0
/*
 * M1 read-only XRDP/RDD probe for the BGW320-505 (BCM6858/BCM96858) port.
 *
 * Loads the GPL XRDP/RDD closure, then only *reads* already-initialised
 * hardware state through the exported bcm_support_probe / bdmf_probe APIs:
 *   - RDPPLL BPCM words and get_rdp_freq()
 *   - XRDP BPCM capabilities / zone power state
 *   - reserved-memory lookups (fpm_pool, rnr_tbls, cfe_rdp)
 *   - the XRDP ioremap window and RNR global config registers
 *
 * It never calls rdd_data_structures_init(), never writes an XRDP/PMBM/UBUS
 * register, never requests an IRQ or allocates a ring, and never writes to
 * eMMC.  RNR readback is gated on the XRDP BPCM zones reporting PWR_ON_STATE
 * so an unclocked XRDP cannot cause a synchronous external abort.
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/moduleparam.h>
#include <linux/types.h>
#include <linux/io.h>
#include <linux/errno.h>
#include <linux/string.h>
#include <generated/utsrelease.h>

#include <bcm_map_part.h>
#include <pmc_drv.h>
#include <clk_rst.h>

#define XRD_POC_VERSION "m1-2026-12-22"

/* PLL BPCM word offsets, same as port/support/bcm_pmc.c. */
#define PLL_REG_CH01_CFG	0x0b
#define PLL_REG_DECNDIV		0x11
#define PLL_REG_DECPDIV		0x12

/* BPCM layout for XRDP (vendor pmc/impl1/BPCM.h, 96858 layout). */
#define BPCM_REG_CAPABILITIES	1
#define BPCM_REG_SR_CONTROL	10
#define BPCM_REG_ZONE(i)	(16 + (i) * 4)
#define BPCM_MAX_ZONES		16
#define ZONE_CTL_PWR_OFF_STATE	BIT(25)
#define ZONE_CTL_PWR_ON_STATE	BIT(26)

/* RNR_REGS_BLOCK: 16 cores at 4 groups x 4 cores (XRDP_AG.h:15723/15735,
 * XRDP_RNR_REGS_GPL_AG.c:448-466), relative to XRDP_PHYS_BASE 0x82000000. */
#define RNR_GROUPS		4
#define RNR_CORES_PER_GROUP	4
#define RNR_GROUP_STRIDE	0x100000UL
#define RNR_CORE_STRIDE		0x1000UL
#define RNR_GROUP0_OFF		0x280000UL
#define RNR_CFG_GLOBAL_CTRL	0x00
#define RNR_CFG_GEN_CFG		0x30

/*
 * xrdp_readback:
 *   -1 (default, auto): read RNR only if the loaded bcm_support_probe exports
 *      bcm_pmc_xrdp_init (i.e. support was rebuilt with XRDP power-on) and all
 *      XRDP BPCM zones report PWR_ON_STATE.
 *    0: never touch XRDP registers.
 *    1: force RNR readback (still requires mapping and BPCM power-on gate).
 */
static int xrdp_readback = -1;
module_param(xrdp_readback, int, 0444);
MODULE_PARM_DESC(xrdp_readback, "XRDP RNR readback: -1 auto (default), 0 off, 1 force");

extern int BcmMemReserveGetByName(char *name, void **addr, unsigned int *size);
extern int bcm_pmc_xrdp_init(void);

static bool xrdp_bpcm_ok;
static bool xrdp_all_zones_powered;
static unsigned int xrdp_zone_count;

static void probe_pll_and_freq(void)
{
	u32 ch01 = 0, ndiv = 0, pdiv = 0;
	unsigned int freq = 0;
	unsigned long fret;
	int r0, r1, r2;

	r0 = ReadBPCMRegister(PMB_ADDR_RDPPLL, PLL_REG_CH01_CFG, &ch01);
	r1 = ReadBPCMRegister(PMB_ADDR_RDPPLL, PLL_REG_DECNDIV, &ndiv);
	r2 = ReadBPCMRegister(PMB_ADDR_RDPPLL, PLL_REG_DECPDIV, &pdiv);
	pr_info("xrdp_poc: RDPPLL dev=%#x ch01_cfg=%#010x(ret=%d) decndiv=%#010x(ret=%d) decpdiv=%#010x(ret=%d)\n",
		PMB_ADDR_RDPPLL, ch01, r0, ndiv, r1, pdiv, r2);

	fret = get_rdp_freq(&freq);
	pr_info("xrdp_poc: get_rdp_freq ret=%lu rdp_freq=%u MHz\n", fret, freq);
}

static void probe_xrdp_bpcm(void)
{
	u32 cap = 0, sr = 0, ctrl;
	unsigned int i, nz;
	int ret;

	ret = ReadBPCMRegister(PMB_ADDR_XRDP, BPCM_REG_CAPABILITIES, &cap);
	if (ret) {
		pr_warn("xrdp_poc: XRDP(%#x) BPCM capabilities read failed: %d\n",
			PMB_ADDR_XRDP, ret);
		return;
	}
	xrdp_bpcm_ok = true;

	nz = cap & 0xff;
	if (nz < 1 || nz > BPCM_MAX_ZONES)
		nz = 1;
	xrdp_zone_count = nz;
	xrdp_all_zones_powered = true;
	pr_info("xrdp_poc: XRDP(%#x) BPCM capabilities=%#010x zones=%u\n",
		PMB_ADDR_XRDP, cap, nz);

	ret = ReadBPCMRegister(PMB_ADDR_XRDP, BPCM_REG_SR_CONTROL, &sr);
	pr_info("xrdp_poc: XRDP(%#x) BPCM sr_control=%#010x(ret=%d)\n",
		PMB_ADDR_XRDP, sr, ret);

	for (i = 0; i < nz; i++) {
		int off = BPCM_REG_ZONE(i);

		ret = ReadBPCMRegister(PMB_ADDR_XRDP, off, &ctrl);
		if (ret) {
			pr_warn("xrdp_poc: XRDP zone%u read failed: %d\n", i, ret);
			xrdp_all_zones_powered = false;
			continue;
		}
		pr_info("xrdp_poc: XRDP zone%u ctrl=%#010x pwr_on=%u pwr_off=%u\n",
			i, ctrl, !!(ctrl & ZONE_CTL_PWR_ON_STATE),
			!!(ctrl & ZONE_CTL_PWR_OFF_STATE));
		if (!(ctrl & ZONE_CTL_PWR_ON_STATE))
			xrdp_all_zones_powered = false;
	}
}

static void probe_reserve_one(const char *name)
{
	char key[32];
	void *va = NULL;
	unsigned int size = 0;
	int ret;

	strscpy(key, name, sizeof(key));
	ret = BcmMemReserveGetByName(key, &va, &size);
	pr_info("xrdp_poc: reserve %-9s ret=%d va=%px size=%u (%#x)\n",
		name, ret, va, size, size);
}

static void probe_reserves(void)
{
	probe_reserve_one("fpm_pool");
	probe_reserve_one("rnr_tbls");
	probe_reserve_one("cfe_rdp");
}

static void probe_xrdp_map(void)
{
	unsigned long phys = bcm_io_blocks[XRDP_IDX].address;
	unsigned long virt = bcm_io_block_address[XRDP_IDX];

	pr_info("xrdp_poc: XRDP idx=%d phys=%#lx(map=%#lx) size=%#x virt=%#lx expect_phys=%#lx\n",
		XRDP_IDX, phys, (unsigned long)XRDP_PHYS_BASE,
		bcm_io_blocks[XRDP_IDX].size, virt,
		(unsigned long)XRDP_PHYS_BASE);
}

static bool xrdp_hw_ready_for_readback(void)
{
	bool have_sym = false;

	if (xrdp_readback == 0) {
		pr_info("xrdp_poc: xrdp_readback=0, skipping XRDP RNR readback\n");
		return false;
	}

	have_sym = symbol_get(bcm_pmc_xrdp_init) != NULL;
	if (have_sym)
		symbol_put(bcm_pmc_xrdp_init);

	if (xrdp_readback < 0) {
		if (!have_sym) {
			pr_info("xrdp_poc: auto: bcm_pmc_xrdp_init not exported by loaded support; skipping XRDP RNR readback\n");
			return false;
		}
	} else {
		pr_info("xrdp_poc: forced RNR readback (have_sym=%d)\n", have_sym);
	}

	if (!bcm_io_block_address[XRDP_IDX]) {
		pr_warn("xrdp_poc: XRDP mapping is NULL; skipping RNR readback\n");
		return false;
	}
	if (!xrdp_bpcm_ok || !xrdp_all_zones_powered) {
		pr_warn("xrdp_poc: XRDP BPCM not powered (bpcm_ok=%d zones_on=%d); skipping RNR readback\n",
			xrdp_bpcm_ok, xrdp_all_zones_powered);
		return false;
	}
	return true;
}

static void probe_rnr_readback(void)
{
	unsigned long virt = bcm_io_block_address[XRDP_IDX];
	int g, c;

	for (g = 0; g < RNR_GROUPS; g++) {
		unsigned long goff = RNR_GROUP0_OFF + (unsigned long)g * RNR_GROUP_STRIDE;

		for (c = 0; c < RNR_CORES_PER_GROUP; c++) {
			unsigned long off = goff + (unsigned long)c * RNR_CORE_STRIDE;
			void __iomem *p = (void __iomem *)(virt + off);
			u32 gctl = readl(p + RNR_CFG_GLOBAL_CTRL);
			u32 gcfg = readl(p + RNR_CFG_GEN_CFG);
			int idx = g * RNR_CORES_PER_GROUP + c;

			pr_info("xrdp_poc: RNR[%02d] phys=%#lx global_ctrl=%#010x gen_cfg=%#010x\n",
				idx, (unsigned long)XRDP_PHYS_BASE + off, gctl, gcfg);
		}
	}
}

static int __init xrdp_poc_probe_init(void)
{
	pr_info("xrdp_poc: %s loaded (kernel %s, gcc %s)\n",
		XRD_POC_VERSION, UTS_RELEASE, __VERSION__);

	probe_pll_and_freq();
	probe_xrdp_bpcm();
	probe_reserves();
	probe_xrdp_map();

	if (xrdp_hw_ready_for_readback())
		probe_rnr_readback();
	else
		pr_info("xrdp_poc: read-only probe complete (RNR readback skipped)\n");

	return 0;
}

static void __exit xrdp_poc_probe_exit(void)
{
	pr_info("xrdp_poc: unloaded (no hardware state was changed)\n");
}

module_init(xrdp_poc_probe_init);
module_exit(xrdp_poc_probe_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("BGW320 mainline port");
MODULE_DESCRIPTION("Read-only M1 probe for GPL XRDP/RDD hardware state");
MODULE_VERSION(XRD_POC_VERSION);
MODULE_SOFTDEP("pre: bcm_support_probe bdmf_probe");
