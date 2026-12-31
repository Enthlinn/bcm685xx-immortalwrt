// SPDX-License-Identifier: GPL-2.0
/*
 * Minimal BCM6858 PMC access for the mainline kernel port.
 *
 * Ported from the 4.1 vendor PMC impl1 driver: PROCMON PMBM direct
 * register access (pmc_direct_access_pmc1.h) and the BCM6858
 * get_rdp_freq() implementation (clk_rst.c), which derives the Runner
 * clock from the XRDPPLL BPCM registers.
 *
 * PMBM direct mode is what the vendor Linux driver uses when no PMC
 * firmware/DQM transport is active. Reads are bounded so an unavailable
 * or unclocked PMB master cannot hang the kernel.
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/io.h>
#include <linux/spinlock.h>
#include <linux/errno.h>
#include <linux/delay.h>

#include <pmc_drv.h>
#include <clk_rst.h>
#include <bcm_ubus4.h>

#include "bcm_rdp_dummy.h"

#define BCM6858_PROC_MON_PHYS		0x80280000UL
#define BCM6858_PROC_MON_SIZE		0x1000UL
#define BCM6858_PMBM_OFFSET		0xc0UL
#define BCM6858_PMBM_STRIDE		0x20UL
#define BCM6858_PMBM_MAX_BUS		2

#define PMBM_CTRL_OFF			0x00
#define PMBM_WR_DATA_OFF		0x04
#define PMBM_RD_DATA_OFF		0x0c

#define PMBM_CTL_START			BIT(31)
#define PMBM_CTL_TIMEOUT		BIT(30)
#define PMBM_CTL_READ			(0 << 20)
#define PMBM_CTL_WRITE			BIT(20)

#define PMBM_POLL_LIMIT			100000

/* PLL BPCM word offsets (PLL_BPCM_REGS, see vendor BPCM.h). */
#define PLL_REG_CH01_CFG		0x0b
#define PLL_REG_DECNDIV			0x11
#define PLL_REG_DECPDIV			0x12

#define PLL_REFCLK_MHZ			50

/*
 * WAN BPCM device (pmc_drv.h, 6858):
 *   PMB_ADDR_WAN = 11 | (1 << 8) = 0x10b, 7 power zones.
 * BPCM_REGS (pmc/impl1/BPCM.h, non-96836/96846/96856 layout):
 *   capabilities at word 1, sr_control at word 10,
 *   zones[] at word 16, each BPCM_ZONE is 4 words (control first).
 * WAN_TOP_BPCM_SRESET_REG is inverted: 0 releases all resets.
 */
#define WAN_PMB_ADDR			0x10b
#define BPCM_REG_CAPABILITIES		1
#define BPCM_REG_SR_CONTROL		10
#define BPCM_REG_ZONE(i)		(16 + (i) * 4)
#define WAN_ZONES			7

/* XRDP/QM/Runner-quad BPCM devices on BCM96858 (pmc_drv.h). */
#define XRDP_PMB_ADDR			0x10c
#define XRDP_QM_PMB_ADDR		0x10d
#define XRDP_RC_QUAD0_PMB_ADDR		0x10e
#define XRDP_RC_QUAD1_PMB_ADDR		0x10f
#define XRDP_RC_QUAD2_PMB_ADDR		0x110
#define XRDP_RC_QUAD3_PMB_ADDR		0x111

#define ZONE_CTL_DPG_CTL_EN		BIT(8)
#define ZONE_CTL_PWR_DN_REQ		BIT(9)
#define ZONE_CTL_PWR_UP_REQ		BIT(10)
#define ZONE_CTL_MEM_PWR_CTL_EN		BIT(11)
#define ZONE_CTL_BLK_RESET_ASSERT	BIT(12)
#define ZONE_CTL_PWR_OFF_STATE		BIT(25)
#define ZONE_CTL_PWR_ON_STATE		BIT(26)

static DEFINE_SPINLOCK(bcm_pmc_lock);
static void __iomem *bcm_pmc_procmon;

static void __iomem *bcm_pmc_get_procmon(void)
{
	void __iomem *base = READ_ONCE(bcm_pmc_procmon);

	if (base)
		return base;

	base = ioremap(BCM6858_PROC_MON_PHYS, BCM6858_PROC_MON_SIZE);
	if (!base)
		return NULL;

	/* Benign race: both callers map the same physical page. */
	if (cmpxchg(&bcm_pmc_procmon, NULL, base))
		iounmap(base);

	return READ_ONCE(bcm_pmc_procmon);
}

static int bcm_pmb_wait_done(void __iomem *ctrl)
{
	u32 val;
	int i;

	for (i = 0; i < PMBM_POLL_LIMIT; i++) {
		val = readl(ctrl);
		if (!(val & PMBM_CTL_START))
			break;
		cpu_relax();
	}

	if (val & PMBM_CTL_START)
		return -ETIMEDOUT;
	if (val & PMBM_CTL_TIMEOUT)
		return -ETIMEDOUT;
	return 0;
}

static int bcm_pmb_read_locked(int devAddr, int wordOffset, u32 *value)
{
	void __iomem *pmbm;
	int bus = (devAddr >> PMB_BUS_ID_SHIFT) & 0x3;
	unsigned long flags;
	int ret;

	if (bus >= BCM6858_PMBM_MAX_BUS)
		return -EINVAL;

	pmbm = bcm_pmc_get_procmon();
	if (!pmbm)
		return -ENOMEM;
	pmbm += BCM6858_PMBM_OFFSET + bus * BCM6858_PMBM_STRIDE;

	spin_lock_irqsave(&bcm_pmc_lock, flags);
	writel(PMBM_CTL_START | PMBM_CTL_READ |
	       ((devAddr & 0xff) << 12) | (wordOffset & 0xfff),
	       pmbm + PMBM_CTRL_OFF);
	ret = bcm_pmb_wait_done(pmbm + PMBM_CTRL_OFF);
	if (!ret)
		*value = readl(pmbm + PMBM_RD_DATA_OFF);
	spin_unlock_irqrestore(&bcm_pmc_lock, flags);

	return ret;
}

static int bcm_pmb_write_locked(int devAddr, int wordOffset, u32 value)
{
	void __iomem *pmbm;
	int bus = (devAddr >> PMB_BUS_ID_SHIFT) & 0x3;
	unsigned long flags;
	int ret;

	if (bus >= BCM6858_PMBM_MAX_BUS)
		return -EINVAL;

	pmbm = bcm_pmc_get_procmon();
	if (!pmbm)
		return -ENOMEM;
	pmbm += BCM6858_PMBM_OFFSET + bus * BCM6858_PMBM_STRIDE;

	spin_lock_irqsave(&bcm_pmc_lock, flags);
	writel(value, pmbm + PMBM_WR_DATA_OFF);
	writel(PMBM_CTL_START | PMBM_CTL_WRITE |
	       ((devAddr & 0xff) << 12) | (wordOffset & 0xfff),
	       pmbm + PMBM_CTRL_OFF);
	ret = bcm_pmb_wait_done(pmbm + PMBM_CTRL_OFF);
	spin_unlock_irqrestore(&bcm_pmc_lock, flags);

	return ret;
}

int ReadBPCMRegister(int devAddr, int wordOffset, uint32 *value)
{
	if (!value)
		return kPMC_INVALID_PARAM;
	return bcm_pmb_read_locked(devAddr, wordOffset, value);
}
EXPORT_SYMBOL(ReadBPCMRegister);

int WriteBPCMRegister(int devAddr, int wordOffset, uint32 value)
{
	return bcm_pmb_write_locked(devAddr, wordOffset, value);
}
EXPORT_SYMBOL(WriteBPCMRegister);

static int bcm_pmc_power_on_device(u16 dev_addr)
{
	u32 cap = 0, ctrl, value;
	int zones = 1;
	int status, i;

	status = ReadBPCMRegister(dev_addr, BPCM_REG_CAPABILITIES, &cap);
	if (status) {
		pr_warn("bcm_pmc: dev %#x capabilities read failed: %d\n",
			dev_addr, status);
		return status;
	}
	if ((cap & 0xff) >= 1 && (cap & 0xff) <= 16)
		zones = cap & 0xff;

	for (i = 0; i < zones; i++) {
		int off = BPCM_REG_ZONE(i);

		status = ReadBPCMRegister(dev_addr, off, &ctrl);
		if (status)
			return status;
		if (ctrl & ZONE_CTL_PWR_ON_STATE)
			continue;

		value = ctrl;
		value &= ~ZONE_CTL_PWR_DN_REQ;
		value |= ZONE_CTL_DPG_CTL_EN | ZONE_CTL_PWR_UP_REQ |
			 ZONE_CTL_MEM_PWR_CTL_EN | ZONE_CTL_BLK_RESET_ASSERT;
		status = WriteBPCMRegister(dev_addr, off, value);
		if (status)
			return status;
	}
	return 0;
}

static int bcm_pmc_toggle_sr_reset(u16 dev_addr)
{
	u32 reg = 0;
	int status;

	status = ReadBPCMRegister(dev_addr, BPCM_REG_SR_CONTROL, &reg);
	if (status)
		return status;
	reg &= 0xffffff00;
	status = WriteBPCMRegister(dev_addr, BPCM_REG_SR_CONTROL, reg);
	if (status)
		return status;

	status = ReadBPCMRegister(dev_addr, BPCM_REG_SR_CONTROL, &reg);
	if (status)
		return status;
	reg |= 0xff;
	return WriteBPCMRegister(dev_addr, BPCM_REG_SR_CONTROL, reg);
}

/*
 * Vendor pmc_xrdp_init (pmc/impl1/pmc_xrdp.c).  The production kernel runs
 * this as a postcore_initcall before bcm_misc_hw_init()/bcm_ubus_config():
 * it powers XRDP, QM and the four Runner quads, toggles their soft resets
 * (0 -> 0xff), then grants the Runner quads their UBUS VPB token credits.
 * Without the reset+token20 credits, the CFE-left QM/Runner state survives
 * and CPU TX queue 257 is never drained by Runner core 2.
 */
int bcm_pmc_xrdp_init(void)
{
	static const u16 devs[] = {
		XRDP_PMB_ADDR, XRDP_QM_PMB_ADDR,
		XRDP_RC_QUAD0_PMB_ADDR, XRDP_RC_QUAD1_PMB_ADDR,
		XRDP_RC_QUAD2_PMB_ADDR, XRDP_RC_QUAD3_PMB_ADDR,
	};
	int status = 0;
	int i;

	for (i = 0; i < ARRAY_SIZE(devs); i++) {
		int ret = bcm_pmc_power_on_device(devs[i]);
		if (ret)
			pr_warn("bcm_pmc: power-on dev %#x failed: %d\n",
				devs[i], ret);
		status |= ret;
	}

	for (i = 0; i < ARRAY_SIZE(devs); i++) {
		int ret = bcm_pmc_toggle_sr_reset(devs[i]);
		if (ret)
			pr_warn("bcm_pmc: reset toggle dev %#x failed: %d\n",
				devs[i], ret);
		status |= ret;
	}
	if (status)
		return status;

	/* Vendor pmc_xrdp.c: quads credits to UBUS VPB after core reset. */
	ubus_master_set_token_credits(MST_PORT_NODE_RQ0, 20, 1);
	ubus_master_set_token_credits(MST_PORT_NODE_RQ1, 20, 1);
	ubus_master_set_token_credits(MST_PORT_NODE_RQ2, 20, 1);
	ubus_master_set_token_credits(MST_PORT_NODE_RQ3, 20, 1);

	pr_debug("bcm_pmc: XRDP/QM/Runner-quad power, reset toggle and VPB credits done\n");
	return 0;
}
EXPORT_SYMBOL(bcm_pmc_xrdp_init);

/*
 * Bring up the PON/WAN wrapper before RDPA touches its BBH registers.
 * The vendor 96858 pmc_wan.c (postcore_initcall) powers on all WAN BPCM
 * zones and then writes zero to the WAN sreset register to release the
 * WAN/EPON/GPON/NGPON blocks. Without this, the first RDAP access to
 * WANBBH (0x80170000) takes a synchronous external abort.
 */
int bcm_pmc_wan_init(void)
{
	u32 cap = 0, ctrl, value;
	int zones = WAN_ZONES;
	int status, ret = 0;
	int i;

	status = ReadBPCMRegister(WAN_PMB_ADDR, BPCM_REG_CAPABILITIES, &cap);
	if (status) {
		pr_warn("bcm_pmc: WAN capabilities read failed: %d\n", status);
		cap = 0;
	} else {
		pr_debug("bcm_pmc: WAN capabilities=%#x num_zones=%u\n",
			cap, cap & 0xff);
		if ((cap & 0xff) >= 1 && (cap & 0xff) <= WAN_ZONES)
			zones = cap & 0xff;
	}

	for (i = 0; i < zones; i++) {
		int off = BPCM_REG_ZONE(i);

		status = ReadBPCMRegister(WAN_PMB_ADDR, off, &ctrl);
		if (status) {
			pr_warn("bcm_pmc: WAN zone%d read failed: %d\n",
				i, status);
			ret = status;
			continue;
		}

		pr_debug("bcm_pmc: WAN zone%d ctrl=%#x on=%d off=%d\n",
			i, ctrl, !!(ctrl & ZONE_CTL_PWR_ON_STATE),
			!!(ctrl & ZONE_CTL_PWR_OFF_STATE));
		if (ctrl & ZONE_CTL_PWR_ON_STATE)
			continue;

		value = ctrl;
		value &= ~ZONE_CTL_PWR_DN_REQ;
		value |= ZONE_CTL_DPG_CTL_EN | ZONE_CTL_PWR_UP_REQ |
			 ZONE_CTL_MEM_PWR_CTL_EN | ZONE_CTL_BLK_RESET_ASSERT;
		status = WriteBPCMRegister(WAN_PMB_ADDR, off, value);
		if (status) {
			pr_warn("bcm_pmc: WAN zone%d power-on failed: %d\n",
				i, status);
			ret = status;
		}
	}

	/* WAN_TOP_BPCM_SRESET_REG: 0 deasserts all WAN block resets. */
	status = WriteBPCMRegister(WAN_PMB_ADDR, BPCM_REG_SR_CONTROL, 0);
	if (status) {
		pr_warn("bcm_pmc: WAN reset release failed: %d\n", status);
		ret = status;
	}

	if (!ret)
		pr_debug("bcm_pmc: WAN BPCM power-on/reset-release done\n");
	return ret;
}
EXPORT_SYMBOL(bcm_pmc_wan_init);

/*
 * BCM6858 vendor implementation (pmc/impl1/clk_rst.c):
 *   Fvco = 50MHz * ndiv_int / pdiv
 *   Fout = Fvco / mdiv(channel 0)
 * channel 0 divider comes from ch01_cfg.mdiv0 when override is set,
 * otherwise from decpdiv.mdiv0.
 */
unsigned long get_rdp_freq(unsigned int *rdp_freq)
{
	u32 decndiv, decpdiv, ch01_cfg;
	u32 ndiv_int, pdiv, fvco, mdiv;
	int ret;

	if (!rdp_freq)
		return -EINVAL;

	ret = ReadBPCMRegister(PMB_ADDR_RDPPLL, PLL_REG_DECNDIV, &decndiv);
	ret |= ReadBPCMRegister(PMB_ADDR_RDPPLL, PLL_REG_DECPDIV, &decpdiv);
	if (ret)
		goto fallback;

	ndiv_int = decndiv & 0x3ff;
	pdiv = decpdiv & 0xf;
	if (!pdiv)
		goto fallback;
	fvco = (PLL_REFCLK_MHZ * ndiv_int) / pdiv;

	ret = ReadBPCMRegister(PMB_ADDR_RDPPLL, PLL_REG_CH01_CFG, &ch01_cfg);
	if (ret)
		goto fallback;

	if (ch01_cfg & BIT(15))
		mdiv = ch01_cfg & 0xff;
	else
		mdiv = (decpdiv >> 16) & 0xff;
	if (!mdiv || !fvco)
		goto fallback;

	*rdp_freq = fvco / mdiv;
	if (!*rdp_freq)
		goto fallback;

	return 0;

fallback:
	/*
	 * Keep RDPA probe alive if PMB is unavailable; the 400 MHz value is
	 * the verified bring-up default and matches the previous placeholder.
	 */
	*rdp_freq = 400;
	pr_warn("bcm_pmc: RDPPLL read failed (%d), using %u MHz fallback\n",
		ret, *rdp_freq);
	return 0;
}
EXPORT_SYMBOL(get_rdp_freq);

static void __exit bcm_pmc_exit(void)
{
	void __iomem *base = READ_ONCE(bcm_pmc_procmon);
	extern void bcm_gbpm_cleanup(void);

	if (base) {
		WRITE_ONCE(bcm_pmc_procmon, NULL);
		iounmap(base);
	}
	bcm_gbpm_cleanup();
	bcm_rdp_dummy_dev_cleanup();
}

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("BCM6858 PMC PMB register access and RDP clock query");
module_exit(bcm_pmc_exit);
