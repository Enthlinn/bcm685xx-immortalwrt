// SPDX-License-Identifier: GPL-2.0
/*
 * BCM6858 (BGW320-505) WAN SerDes and PRBS support for the mainline port.
 *
 * The 4.1 vendor stack reaches the GPON SerDes through the Broadcom PON
 * driver (pon_drv impl1) and the Eagle ONU10G PMD helper, both of which are
 * target specific and not part of the mainline build.  This file implements
 * the small WAN-facing ABI that RDPA and misc_shell use:
 *
*   wan_serdes_config(), wan_serdes_type_get(), wan_prbs_gen(),
 *   wan_prbs_status(), wan_register_pmd_prbs_callback(),
 *   wan_serdes_auto_init()
 *
 * Register offsets and field layouts come from the GPL-dual generated
 * WAN_TOP/Eagle register descriptions.  WAN power and reset release are
 * already done by bcm_pmc_wan_init() from bcm_gbpm_init(); this file only
 * programs the WAN_TOP wrapper, the GPON/OSR gearboxes, the Eagle SerDes
 * via the WAN PMI bridge, and the PRBS generator/checker.
 *
 * Only the BGW320-505 configuration is supported: GPON (2.5G/1.25G, 50MHz
 * LCREF), ONE_PLL, non-PMD (legacy) SFP optics.  Other fibre WAN modes return
 * -EOPNOTSUPP instead of pretending to succeed.
 */

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/io.h>
#include <linux/delay.h>
#include <linux/mutex.h>
#include <linux/errno.h>
#include <linux/minmax.h>
#include <linux/string.h>

#include <wan_drv.h>
#include <boardparms.h>
#include <board.h>
#include <bcm_gpio.h>

int wan_serdes_auto_init(void);

#define WAN_PHYS_BASE			0x80144000UL
#define WAN_SIZE			0x1000UL

/* WAN_TOP block offsets from WAN_PHYS_BASE (WAN_TOP_AG.h). */
#define WAN_GPON_OFF			0x04
#define WAN_GPON_GEARBOX_0		0x00
#define WAN_GPON_GEARBOX_2		0x0c
#define WAN_RESCAL_OFF			0x34
#define WAN_RESCAL_CFG			0x00
#define WAN_RESCAL_STATUS_0		0x04
#define WAN_MISC_OFF			0x40
#define WAN_MISC_0			0x00
#define WAN_MISC_1			0x04
#define WAN_MISC_2			0x08
#define WAN_MISC_3			0x0c
#define WAN_WAN_SERDES_OFF		0x50
#define WAN_SERDES_PLL_CTL		0x00
#define WAN_PMI_OFF			0x5c
#define WAN_PMI_LP_0			0x00
#define WAN_PMI_LP_1			0x04
#define WAN_PMI_LP_2			0x08
#define WAN_PMI_LP_3			0x0c
#define WAN_TOD_OFF			0x6c
#define WAN_TOD_CONFIG_0		0x00
#define WAN_TOP_OSR_OFF			0xb0
#define WAN_TOP_OSR_CONTROL		0x00

/* PMI LP_0/LP_3 fields. */
#define WAN_PMI_LP0_EN			0x00000002U
#define WAN_PMI_LP0_WRITE		0x00000001U
#define WAN_PMI_LP3_ERR			0x00020000U
#define WAN_PMI_LP3_ACK			0x00010000U

/* PMI address lane words: (lane << 16) | reg; 0x0800 = DEVID_1|PLL0|LANE0. */
#define WAN_PMI_LANE_PLL0		0x0800
#define WAN_PMI_LANE_PLL1		0x0900
#define WAN_PMI_LANE_PMD		0x0800

/* GPON gearbox / OSR / MISC fields. */
#define GPON_GEARBOX0_TXLBE_BIT_ORDER	0x08000000U
#define GPON_GEARBOX0_RX_16BIT_ORDER	0x04000000U
#define GPON_GEARBOX0_TX_8BIT_ORDER	0x02000000U
#define GPON_GEARBOX0_TX_16BIT_ORDER	0x01000000U
#define GPON_GEARBOX2_BURST_DELAY_MASK	0x0f000000U
#define GPON_GEARBOX2_BURST_DELAY_1	0x01000000U

#define OSR_CTRL_CFG_GPON_RX_CLK	0x00000003U
#define OSR_CTRL_TXFIFO_LEGACY		0x00000004U
#define OSR_CTRL_TXLBE_SER_EN		0x00000008U
#define OSR_CTRL_TXLBE_SER_INIT		0x00000070U
#define OSR_CTRL_TXLBE_SER_ORDER	0x00000080U

#define MISC0_REFIN_EN			0x00000002U
#define MISC1_CORE1_MODE		0xffff0000U
#define MISC1_CORE0_MODE		0x0000ffffU
#define MISC2_RX_OSR_MODE		0x00f00000U
#define MISC2_TX_MODE			0x00030000U
#define MISC2_TX_OSR_MODE		0x0000f000U
#define MISC2_TX_DISABLE		0x00000200U
#define MISC2_POR_H_RSTB		0x00000020U
#define MISC2_CORE1_DP_RSTB		0x00000010U
#define MISC2_CORE0_DP_RSTB		0x00000008U
#define MISC2_LN_RSTB			0x00000004U
#define MISC2_LN_DP_RSTB		0x00000002U
#define MISC2_RX_MODE			0x00000001U
#define MISC3_LASER_OE			0x00000080U
#define MISC3_LASER_MODE		0x0000001cU
#define MISC3_WAN_IF_SEL		0x00000060U

#define PLL_CTL_PLL1_LCREF_SEL		0x00000400U
#define PLL_CTL_PLL1_REFIN_EN		0x00000100U
#define PLL_CTL_PLL0_LCREF_SEL		0x00000004U
#define PLL_CTL_PLL0_REFIN_EN		0x00000001U

/* TOD_CONFIG_0 */
#define TOD_CFG_TS48_MAC_SELECT		0x00000007U
#define TOD_CFG_TS48_ENABLE		0x00000008U
#define TOD_CFG_TS48_FIFO_LOAD_RATE	0x001f0000U

/* Eagle ONU10G PMD registers (accessed via PMI lane 0x0800). */
#define EAGLE_REG_TX_LBE4_0		0xd07c
#define EAGLE_TX_LBE4_POL_INV		0x0080U
#define EAGLE_REG_PRBS_CHK		0xd0d1
#define EAGLE_PRBS_CHK_EN		0x0001U
#define EAGLE_PRBS_CHK_MODE		0x0060U
#define EAGLE_PRBS_CHK_INV		0x0010U
#define EAGLE_PRBS_CHK_MODE_SEL	0x000eU
#define EAGLE_REG_PRBS_CHK_LOCK	0xd0d9
#define EAGLE_REG_PRBS_ERR_MSB		0xd0da
#define EAGLE_REG_PRBS_ERR_LSB		0xd0db
#define EAGLE_REG_PRBS_GEN		0xd0e1
#define EAGLE_PRBS_GEN_EN		0x0001U
#define EAGLE_PRBS_GEN_MODE_SEL	0x000eU
#define EAGLE_PRBS_GEN_INV		0x0010U

/* Eagle polynomial encodings. */
#define EAGLE_PRBS7			0
#define EAGLE_PRBS15			3
#define EAGLE_PRBS23			4
#define EAGLE_PRBS31			5
#define EAGLE_PRBS_SELF_SYNC_HYST	0

/* Scratchpad key buffers (RDPA_WAN_*_PSP_KEY values are <= 8 chars). */
#define WAN_SERDES_PSP_LEN		16

static unsigned int pmi_timeout_us = 500;
module_param(pmi_timeout_us, uint, 0644);
MODULE_PARM_DESC(pmi_timeout_us, "WAN PMI ACK timeout in microseconds (5..5000, default 500)");

/* Set to 0 (sysfs/module param) to disable automatic WAN SerDes setup. */
static unsigned int auto_init = 1;
module_param(auto_init, uint, 0644);
MODULE_PARM_DESC(auto_init, "Auto-configure GPON WAN SerDes on wan_serdes_auto_init() (default 1; 0 disables)");

static DEFINE_MUTEX(wan_serdes_lock);
static DEFINE_MUTEX(wan_serdes_auto_lock);
static void __iomem *wan_serdes_base;
static serdes_wan_type_t wan_serdes_type = SERDES_WAN_TYPE_NONE;
static bool wan_serdes_inited;
static bool wan_serdes_auto_done;
static PMD_DEV_ENABLE_PRBS pmd_prbs_callback;

static int wan_serdes_map_locked(void)
{
	void __iomem *base;

	if (wan_serdes_base)
		return 0;

	base = ioremap(WAN_PHYS_BASE, WAN_SIZE);
	if (!base)
		return -ENOMEM;

	wan_serdes_base = base;
	pr_info("bcm_wan_serdes: mapped WAN_TOP phys %#lx size %#lx\n",
		(unsigned long)WAN_PHYS_BASE, (unsigned long)WAN_SIZE);
	return 0;
}

/* Single 32-bit RMW on a WAN_TOP register; mask/value already positioned. */
static void wan_top_rmw(u32 off, u32 mask, u32 value)
{
	u32 reg;

	reg = readl(wan_serdes_base + off);
	reg = (reg & ~mask) | (value & mask);
	writel(reg, wan_serdes_base + off);
}

static int wan_pmi_xfer(u16 lane, u16 addr, bool write, u16 wrvalue, u16 mask,
			u16 *rdvalue)
{
	void __iomem *pmi;
	u32 lp0, lp3 = 0;
	unsigned int timeout_us, polls, poll;
	bool done = false;
	int ret = 0;

	if (!wan_serdes_base)
		return -ENODEV;

	pmi = wan_serdes_base + WAN_PMI_OFF;
	timeout_us = clamp(pmi_timeout_us, 5U, 5000U);
	polls = DIV_ROUND_UP(timeout_us, 5U);

	writel(((u32)lane << 16) | addr, pmi + WAN_PMI_LP_1);
	if (write)
		writel(((u32)wrvalue << 16) | (u16)~mask,
		       pmi + WAN_PMI_LP_2);

	lp0 = readl(pmi + WAN_PMI_LP_0);
	lp0 &= ~(WAN_PMI_LP0_EN | WAN_PMI_LP0_WRITE);
	if (write)
		lp0 |= WAN_PMI_LP0_WRITE;
	lp0 |= WAN_PMI_LP0_EN;
	writel(lp0, pmi + WAN_PMI_LP_0);

	for (poll = 0; poll < polls; poll++) {
		udelay(5);
		lp3 = readl(pmi + WAN_PMI_LP_3);
		if (lp3 & WAN_PMI_LP3_ERR) {
			ret = -EIO;
			done = true;
			break;
		}
		if (lp3 & WAN_PMI_LP3_ACK) {
			done = true;
			break;
		}
	}
	if (!done)
		ret = -ETIMEDOUT;

	lp0 = readl(pmi + WAN_PMI_LP_0);
	lp0 &= ~(WAN_PMI_LP0_EN | WAN_PMI_LP0_WRITE);
	writel(lp0, pmi + WAN_PMI_LP_0);
	udelay(5);

	if (!ret && !write && rdvalue)
		*rdvalue = (u16)(lp3 & 0xffff);
	if (ret)
		pr_err_ratelimited("bcm_wan_serdes: PMI %s lane=%#06x reg=%#06x val=%#06x mask=%#06x failed %d (lp3=%#x)\n",
				   write ? "write" : "read", lane, addr,
				   wrvalue, mask, ret, lp3);
	return ret;
}

static int wan_pmi_write(u16 lane, u16 addr, u16 value, u16 mask)
{
	return wan_pmi_xfer(lane, addr, true, value, mask, NULL);
}

static int wan_pmi_read(u16 lane, u16 addr, u16 *value)
{
	return wan_pmi_xfer(lane, addr, false, 0, 0, value);
}

/* Eagle PMD masked field write: value is shifted into place and masked. */
static int wan_pmi_field_write(u16 lane, u16 addr, u16 mask, u8 lsb, u16 value)
{
	return wan_pmi_write(lane, addr, (u16)((value << lsb) & mask), mask);
}

struct wan_pmi_wr {
	u16 lane;
	u16 addr;
	u16 value;
	u16 mask;
};

static int wan_pmi_write_table(const struct wan_pmi_wr *tbl, size_t n)
{
	size_t i;
	int ret;

	for (i = 0; i < n; i++) {
		ret = wan_pmi_write(tbl[i].lane, tbl[i].addr,
				    tbl[i].value, tbl[i].mask);
		if (ret)
			return ret;
	}
	return 0;
}

/* GPON SerDes PLL/CDR/analog sequence (vendor pon_drv_gpon_init.c). */
static const struct wan_pmi_wr wan_gpon_serdes_pll[] = {
	/* Power up PLL0, keep PLL1 powered down (ONE_PLL). */
	{ WAN_PMI_LANE_PLL0, 0xd0b9, 0x0000, 0x0004 },
	{ WAN_PMI_LANE_PLL1, 0xd0b9, 0x0004, 0x0004 },
	/* GPON 2.5/1.25G fractional-N PLL, VCO 9.95328G. */
	{ WAN_PMI_LANE_PLL0, 0xd0b1, 0x0038, 0x00f8 },
	{ WAN_PMI_LANE_PLL0, 0xd0b2, 0x0001, 0x0001 },
	{ WAN_PMI_LANE_PLL0, 0xd0b4, 0x5077, 0xffff },
	{ WAN_PMI_LANE_PLL0, 0xd0b6, 0x0001, 0x0021 },
	{ WAN_PMI_LANE_PLL0, 0xd0b7, 0x432c, 0xffff },
	{ WAN_PMI_LANE_PLL0, 0xd0b8, 0x8c70, 0xffff },
	/* PLL0 clocks TX and RX (ONE_PLL), charge pump, rate ratio 1:1. */
	{ WAN_PMI_LANE_PLL0, 0xd08d, 0x0000, 0x0003 },
	{ WAN_PMI_LANE_PLL0, 0xd0b2, 0x000a, 0x001e },
	{ WAN_PMI_LANE_PLL0, 0xd050, 0x0000, 0x0007 },
	/* RX OSR4, TX OSR8. */
	{ WAN_PMI_LANE_PLL0, 0xd080, 0xc074, 0xffff },
	{ WAN_PMI_LANE_PLL0, 0xd070, 0x5003, 0xffff },
	/* CDR control. */
	{ WAN_PMI_LANE_PLL0, 0xd001, 0x0004, 0x0004 },
	{ WAN_PMI_LANE_PLL0, 0xd003, 0x0000, 0x0300 },
	{ WAN_PMI_LANE_PLL0, 0xd001, 0x0000, 0x0040 },
	{ WAN_PMI_LANE_PLL0, 0xd017, 0x0000, 0x000f },
	{ WAN_PMI_LANE_PLL0, 0xd017, 0x0000, 0x0f00 },
	{ WAN_PMI_LANE_PLL0, 0xd017, 0x0000, 0x3000 },
	{ WAN_PMI_LANE_PLL0, 0xd017, 0x0000, 0xc000 },
	{ WAN_PMI_LANE_PLL0, 0xd001, 0x0000, 0x0080 },
	{ WAN_PMI_LANE_PLL0, 0xd002, 0x02b2, 0xffff },
	{ WAN_PMI_LANE_PLL0, 0xd018, 0x0000, 0x000f },
	{ WAN_PMI_LANE_PLL0, 0xd018, 0x0000, 0x0300 },
	{ WAN_PMI_LANE_PLL0, 0xd001, 0x0001, 0x0001 },
	{ WAN_PMI_LANE_PLL0, 0xd003, 0x0000, 0x0002 },
	{ WAN_PMI_LANE_PLL0, 0xd003, 0x00f0, 0x00f0 },
	/* RX analog VGA/PF. */
	{ WAN_PMI_LANE_PLL0, 0xd041, 0x0007, 0x000f },
	{ WAN_PMI_LANE_PLL0, 0xd042, 0x0003, 0x0007 },
	{ WAN_PMI_LANE_PLL0, 0xd02b, 0x0000, 0x3e00 },
	{ WAN_PMI_LANE_PLL0, 0xd02b, 0x0100, 0x01ff },
	{ WAN_PMI_LANE_PLL0, 0xd02b, 0x8000, 0x8000 },
	/* LBE oversample mode. */
	{ WAN_PMI_LANE_PLL0, 0xd07c, 0x0000, 0x0100 },
	/* GPON MAC clock dividers. */
	{ WAN_PMI_LANE_PLL0, 0xd0a1, 0x006c, 0x007f },
	{ WAN_PMI_LANE_PLL0, 0xd092, 0x0004, 0x0007 },
	/* Deassert core datapath reset and start PLL calibration. */
	{ WAN_PMI_LANE_PLL0, 0xd154, 0x2000, 0x2000 },
};

static const struct wan_pmi_wr wan_gpon_serdes_links[] = {
	/* ln_dp_s_rstb, TX control, ignore signal detect. */
	{ WAN_PMI_LANE_PLL0, 0xd081, 0x0002, 0x0002 },
	{ WAN_PMI_LANE_PLL0, 0xd0a0, 0x0000, 0xffff },
	{ WAN_PMI_LANE_PLL0, 0xd010, 0x0200, 0x0200 },
};

static const struct wan_pmi_wr wan_gpon_serdes_sigdet[] = {
	{ WAN_PMI_LANE_PLL0, 0xd0c1, 0x0061, 0x0061 },
	{ WAN_PMI_LANE_PLL0, 0xd0c2, 0x0000, 0x0077 },
	{ WAN_PMI_LANE_PLL0, 0xd0c3, 0x0040, 0x00c0 },
};

/* Move the 90-degree sampling slicer by desired steps (mod 64). */
static int wan_gpon_set_clk90_offset(u8 desired)
{
	u16 rd;
	u8 step, cnt, d_loc, now_m1, next_m1;
	int ret;

	ret = wan_pmi_read(WAN_PMI_LANE_PLL0, 0xd009, &rd);
	if (ret)
		return ret;

	desired %= 64;
	now_m1 = rd & 0x7f;
	d_loc = (rd >> 8) & 0x7f;
	next_m1 = d_loc + desired;
	if (next_m1 >= now_m1) {
		step = next_m1 - now_m1;
		ret = wan_pmi_write(WAN_PMI_LANE_PLL0, 0xd004, 0x4401, 0x74ff);
	} else {
		step = now_m1 - next_m1;
		ret = wan_pmi_write(WAN_PMI_LANE_PLL0, 0xd004, 0x4001, 0x74ff);
	}
	if (ret)
		return ret;

	for (cnt = 0; cnt < step; cnt++) {
		ret = wan_pmi_write(WAN_PMI_LANE_PLL0, 0xd004, 0x0200, 0x0200);
		if (ret)
			return ret;
	}
	return 0;
}

/* Move the P1 slicer by desired steps (mod 64). */
static int wan_gpon_set_clkp1_offset(u8 desired)
{
	u16 rd;
	u8 step, cnt, d_loc, now_p, next_p;
	int ret;

	ret = wan_pmi_read(WAN_PMI_LANE_PLL0, 0xd007, &rd);
	if (ret)
		return ret;

	desired %= 64;
	d_loc = rd & 0x7f;
	now_p = (rd >> 8) & 0x7f;
	next_p = d_loc + desired;
	if (next_p >= now_p) {
		step = next_p - now_p;
		ret = wan_pmi_write(WAN_PMI_LANE_PLL0, 0xd004, 0x2401, 0x74ff);
	} else {
		step = now_p - next_p;
		ret = wan_pmi_write(WAN_PMI_LANE_PLL0, 0xd004, 0x2001, 0x74ff);
	}
	if (ret)
		return ret;

	for (cnt = 0; cnt < step; cnt++) {
		ret = wan_pmi_write(WAN_PMI_LANE_PLL0, 0xd004, 0x0200, 0x0200);
		if (ret)
			return ret;
	}
	return 0;
}

static int wan_gpon_rx_pi_spacing(void)
{
	int ret;

	/* Freeze RX PI, program clk90=32 and P1=0, then unfreeze. */
	ret = wan_pmi_write(WAN_PMI_LANE_PLL0, 0xd004, 0x0800, 0x0800);
	if (ret)
		return ret;
	ret = wan_gpon_set_clk90_offset(32);
	if (ret)
		return ret;
	ret = wan_gpon_set_clkp1_offset(0);
	if (ret)
		return ret;
	return wan_pmi_write(WAN_PMI_LANE_PLL0, 0xd004, 0x0000, 0x7800);
}

static void wan_gpon_txen_gpio_init(void)
{
	unsigned short tx_gpio;
	unsigned int gpio, data;
	int rc;

	rc = BpGetPonTxEnGpio(&tx_gpio);
	if (rc != BP_SUCCESS) {
		pr_warn("bcm_wan_serdes: BpGetPonTxEnGpio failed (%d); continuing\n", rc);
		return;
	}

	gpio = tx_gpio & BP_GPIO_NUM_MASK;
	/* Mirror vendor rdp_post_init_fiber(): output, initial state
	 * kGpioActive for active-high and kGpioInactive for active-low
	 * (the polarity bit is stripped before kerSysSetGpioState, so the
	 * physical level is 1 for active-high and 0 for active-low).
	 */
	data = (tx_gpio & BP_ACTIVE_LOW) ? 0 : 1;
	bcm_gpio_set_dir(gpio, 1);
	bcm_gpio_set_data(gpio, data);
	pr_info("bcm_wan_serdes: PON TXEN GPIO%u out=%u (bp %#x)\n",
		gpio, data, tx_gpio);
}

/* WAN_TOP GPON wrapper, OSR gearbox, PMD reset/clock and PLL refclk. */
static void wan_gpon_wan_init(void)
{
	u32 rd;

	/* Bring the WAN rescal block out of reset. */
	writel(0x8000, wan_serdes_base + WAN_RESCAL_OFF + WAN_RESCAL_CFG);
	udelay(100);
	rd = readl(wan_serdes_base + WAN_RESCAL_OFF + WAN_RESCAL_STATUS_0);
	pr_debug("bcm_wan_serdes: RESCAL_STATUS_0=%#x\n", rd);

	/* GPON gearbox FIFO bit ordering and burst delay. */
	wan_top_rmw(WAN_GPON_OFF + WAN_GPON_GEARBOX_0,
		    GPON_GEARBOX0_TXLBE_BIT_ORDER,
		    GPON_GEARBOX0_TXLBE_BIT_ORDER);
	wan_top_rmw(WAN_GPON_OFF + WAN_GPON_GEARBOX_0,
		    GPON_GEARBOX0_RX_16BIT_ORDER,
		    GPON_GEARBOX0_RX_16BIT_ORDER);
	wan_top_rmw(WAN_GPON_OFF + WAN_GPON_GEARBOX_0,
		    GPON_GEARBOX0_TX_8BIT_ORDER, 0);
	wan_top_rmw(WAN_GPON_OFF + WAN_GPON_GEARBOX_0,
		    GPON_GEARBOX0_TX_16BIT_ORDER,
		    GPON_GEARBOX0_TX_16BIT_ORDER);
	wan_top_rmw(WAN_GPON_OFF + WAN_GPON_GEARBOX_2,
		    GPON_GEARBOX2_BURST_DELAY_MASK,
		    GPON_GEARBOX2_BURST_DELAY_1);

	/* OSR gearbox: GPON oversample mode, control value 0x9. */
	wan_top_rmw(WAN_TOP_OSR_OFF + WAN_TOP_OSR_CONTROL,
		    OSR_CTRL_CFG_GPON_RX_CLK, 1);
	wan_top_rmw(WAN_TOP_OSR_OFF + WAN_TOP_OSR_CONTROL,
		    OSR_CTRL_TXFIFO_LEGACY, 0);
	wan_top_rmw(WAN_TOP_OSR_OFF + WAN_TOP_OSR_CONTROL,
		    OSR_CTRL_TXLBE_SER_EN, OSR_CTRL_TXLBE_SER_EN);
	wan_top_rmw(WAN_TOP_OSR_OFF + WAN_TOP_OSR_CONTROL,
		    OSR_CTRL_TXLBE_SER_INIT, 0);
	wan_top_rmw(WAN_TOP_OSR_OFF + WAN_TOP_OSR_CONTROL,
		    OSR_CTRL_TXLBE_SER_ORDER, 0);

	/* Put the PMD wrapper in reset and select GPON OSR modes. */
	wan_top_rmw(WAN_MISC_OFF + WAN_MISC_2, MISC2_POR_H_RSTB, 0);
	wan_top_rmw(WAN_MISC_OFF + WAN_MISC_2, MISC2_RX_OSR_MODE, 0);
	wan_top_rmw(WAN_MISC_OFF + WAN_MISC_2, MISC2_TX_MODE, 0);
	wan_top_rmw(WAN_MISC_OFF + WAN_MISC_2, MISC2_TX_OSR_MODE, 0);
	wan_top_rmw(WAN_MISC_OFF + WAN_MISC_2, MISC2_TX_DISABLE, 0);
	wan_top_rmw(WAN_MISC_OFF + WAN_MISC_2, MISC2_RX_MODE, 0);
	wan_top_rmw(WAN_MISC_OFF + WAN_MISC_2, MISC2_RX_OSR_MODE,
		    0x00000004U << 20);
	wan_top_rmw(WAN_MISC_OFF + WAN_MISC_2, MISC2_TX_OSR_MODE,
		    0x00000007U << 12);

	/* Select 50 MHz LCREF for both PLLs (PLL_CTL value 0x105). */
	wan_top_rmw(WAN_WAN_SERDES_OFF + WAN_SERDES_PLL_CTL,
		    PLL_CTL_PLL1_LCREF_SEL, 0);
	wan_top_rmw(WAN_WAN_SERDES_OFF + WAN_SERDES_PLL_CTL,
		    PLL_CTL_PLL1_REFIN_EN, PLL_CTL_PLL1_REFIN_EN);
	wan_top_rmw(WAN_WAN_SERDES_OFF + WAN_SERDES_PLL_CTL,
		    PLL_CTL_PLL0_LCREF_SEL, PLL_CTL_PLL0_LCREF_SEL);
	wan_top_rmw(WAN_WAN_SERDES_OFF + WAN_SERDES_PLL_CTL,
		    PLL_CTL_PLL0_REFIN_EN, PLL_CTL_PLL0_REFIN_EN);
	udelay(100);

	/* Release PMD core/datapath/lane resets. */
	wan_top_rmw(WAN_MISC_OFF + WAN_MISC_2, MISC2_POR_H_RSTB,
		    MISC2_POR_H_RSTB);
	wan_top_rmw(WAN_MISC_OFF + WAN_MISC_2, MISC2_CORE1_DP_RSTB,
		    MISC2_CORE1_DP_RSTB);
	wan_top_rmw(WAN_MISC_OFF + WAN_MISC_2, MISC2_CORE0_DP_RSTB,
		    MISC2_CORE0_DP_RSTB);
	wan_top_rmw(WAN_MISC_OFF + WAN_MISC_2, MISC2_LN_RSTB,
		    MISC2_LN_RSTB);
	wan_top_rmw(WAN_MISC_OFF + WAN_MISC_2, MISC2_LN_DP_RSTB,
		    MISC2_LN_DP_RSTB);

	/* MISC_0 = 0 then REFIN_EN=1; MISC_1 core modes = 0. */
	writel(0, wan_serdes_base + WAN_MISC_OFF + WAN_MISC_0);
	wan_top_rmw(WAN_MISC_OFF + WAN_MISC_0, MISC0_REFIN_EN,
		    MISC0_REFIN_EN);
	wan_top_rmw(WAN_MISC_OFF + WAN_MISC_1, MISC1_CORE1_MODE, 0);
	wan_top_rmw(WAN_MISC_OFF + WAN_MISC_1, MISC1_CORE0_MODE, 0);

	/* MISC_3: laser OE off, LASER_MODE=2 (MAC control), GPON iface=2. */
	wan_top_rmw(WAN_MISC_OFF + WAN_MISC_3, MISC3_LASER_OE, 0);
	wan_top_rmw(WAN_MISC_OFF + WAN_MISC_3, MISC3_LASER_MODE,
		    0x00000002U << 2);
	wan_top_rmw(WAN_MISC_OFF + WAN_MISC_3, MISC3_WAN_IF_SEL,
		    0x00000002U << 5);
}

static int wan_gpon_serdes_init(void)
{
	u16 rd;
	int ret;

	ret = wan_pmi_write_table(wan_gpon_serdes_pll,
				  ARRAY_SIZE(wan_gpon_serdes_pll));
	if (ret)
		return ret;

	/* Wait for PLL calibration and report lock; vendor continues even
	 * when the status bit is not yet set, so only warn here. */
	mdelay(3);
	ret = wan_pmi_read(WAN_PMI_LANE_PLL0, 0xd128, &rd);
	if (ret)
		return ret;
	pr_info("bcm_wan_serdes: PLL0_LOCK=%u (0xd128=%#x)\n",
		!!(rd & 0x0100), rd);
	if (!(rd & 0x0100))
		pr_warn("bcm_wan_serdes: PLL0 not locked at %s; continuing\n",
			__func__);

	ret = wan_pmi_write_table(wan_gpon_serdes_links,
				  ARRAY_SIZE(wan_gpon_serdes_links));
	if (ret)
		return ret;
	ret = wan_gpon_rx_pi_spacing();
	if (ret)
		return ret;
	udelay(100);

	ret = wan_pmi_read(WAN_PMI_LANE_PLL0, 0xd01a, &rd);
	if (ret)
		return ret;
	pr_info("bcm_wan_serdes: RX_DSC_LOCK=%#x\n", rd);
	ret = wan_pmi_read(WAN_PMI_LANE_PLL0, 0xd01e, &rd);
	if (ret)
		return ret;
	pr_info("bcm_wan_serdes: DSC_STATE=%u (0xd01e=%#x)\n",
		(rd >> 11) & 0x1f, rd);

	ret = wan_pmi_write_table(wan_gpon_serdes_sigdet,
				  ARRAY_SIZE(wan_gpon_serdes_sigdet));
	if (ret)
		return ret;

	/* Enable laser BE output to the MAC. */
	wan_top_rmw(WAN_MISC_OFF + WAN_MISC_3, MISC3_LASER_OE,
		    MISC3_LASER_OE);
	return 0;
}

static void wan_top_tod_cfg_gpon(void)
{
	/* Full-register writes as generated HAL does: reserved bits are 0.
	 * mac_select=2 (GPON), pre_sync_fifo_load_rate=6 on BCM96858;
	 * first assert enable=1 then latch with enable=0. */
	writel(0x0006000aU, wan_serdes_base + WAN_TOD_OFF + WAN_TOD_CONFIG_0);
	writel(0x00060002U, wan_serdes_base + WAN_TOD_OFF + WAN_TOD_CONFIG_0);
}

int wan_serdes_config(serdes_wan_type_t wan_type)
{
	unsigned short optics_type;
	int ret;

	if (wan_type != SERDES_WAN_TYPE_GPON) {
		pr_err("bcm_wan_serdes: WAN type %d not supported (only GPON)\n",
		       wan_type);
		return -EOPNOTSUPP;
	}

	mutex_lock(&wan_serdes_lock);
	if (wan_serdes_inited && wan_serdes_type == wan_type) {
		mutex_unlock(&wan_serdes_lock);
		return 0;
	}

	ret = wan_serdes_map_locked();
	if (ret)
		goto out;

	if (BpGetGponOpticsType(&optics_type) != BP_SUCCESS) {
		pr_err("bcm_wan_serdes: BpGetGponOpticsType failed\n");
		ret = -EIO;
		goto out;
	}

	/* WAN PMU power/reset release was already performed by
	 * bcm_pmc_wan_init() before RDPA initialised. */
	wan_gpon_txen_gpio_init();

	wan_gpon_wan_init();
	ret = wan_gpon_serdes_init();
	if (ret)
		goto out;
	wan_top_tod_cfg_gpon();

	wan_serdes_type = wan_type;
	wan_serdes_inited = true;
	pr_info("bcm_wan_serdes: GPON SerDes configured (optics type %u)\n",
		optics_type);
out:
	mutex_unlock(&wan_serdes_lock);
	return ret;
}
EXPORT_SYMBOL(wan_serdes_config);

serdes_wan_type_t wan_serdes_type_get(void)
{
	return READ_ONCE(wan_serdes_type);
}
EXPORT_SYMBOL(wan_serdes_type_get);

/* Read a scratchpad key via the exported compat helper; returns -ENOENT if absent. */
static int wan_serdes_scratchpad_get(const char *key, char *buf, size_t buflen)
{
	int n;

	if (!buf || buflen < 2)
		return -EINVAL;
	buf[0] = '\0';
	n = kerSysScratchPadGet((char *)key, buf, (int)buflen);
	if (n < 0)
		return n;
	if (n == 0)
		return -ENOENT;
	if (n >= (int)buflen)
		n = (int)buflen - 1;
	buf[n] = '\0';
	strim(buf);
	return buf[0] ? 0 : -ENOENT;
}

/*
 * One pass of automatic WAN setup, driven by the RDPA scratchpad keys that
 * rdpa_init_system() populates (RdpaWanType/WanRate/WanOEMac).  Only GPON is
 * handled by this driver; every other WAN mode is logged and left alone.
 * Returns 0 when configured or safely skipped, negative on a missing key or
 * a real GPON hardware failure (so the caller can retry later).
 */
static int wan_serdes_auto_init_once(void)
{
	char wan_type[WAN_SERDES_PSP_LEN];
	char wan_rate[WAN_SERDES_PSP_LEN];
	char emac[WAN_SERDES_PSP_LEN];
	int ret;

	ret = wan_serdes_scratchpad_get(RDPA_WAN_TYPE_PSP_KEY, wan_type,
					 sizeof(wan_type));
	if (ret) {
		pr_warn("bcm_wan_serdes: auto init failed: scratchpad %s unavailable (%d)\n",
			RDPA_WAN_TYPE_PSP_KEY, ret);
		return ret;
	}

	ret = wan_serdes_scratchpad_get(RDPA_WAN_RATE_PSP_KEY, wan_rate,
					 sizeof(wan_rate));
	if (ret)
		strscpy(wan_rate, "?", sizeof(wan_rate));

	pr_info("bcm_wan_serdes: auto init: scratchpad %s=%s %s=%s\n",
		RDPA_WAN_TYPE_PSP_KEY, wan_type, RDPA_WAN_RATE_PSP_KEY, wan_rate);

	if (!strcasecmp(wan_type, RDPA_WAN_TYPE_VALUE_GPON)) {
		ret = wan_serdes_config(SERDES_WAN_TYPE_GPON);
		if (ret) {
			pr_err("bcm_wan_serdes: auto init: GPON SerDes config failed (%d)\n",
			       ret);
			return ret;
		}
		pr_info("bcm_wan_serdes: auto init: GPON SerDes ready\n");
		return 0;
	}

	if (!strcasecmp(wan_type, RDPA_WAN_TYPE_VALUE_GBE)) {
		ret = wan_serdes_scratchpad_get(RDPA_WAN_OEMAC_PSP_KEY, emac,
						 sizeof(emac));
		if (!ret && !strcasecmp(emac, "EPONMAC"))
			pr_info("bcm_wan_serdes: auto init skipped: GBE/EPONMAC (EPON AE) WAN\n");
		else
			pr_info("bcm_wan_serdes: auto init skipped: GBE WAN (OEMAC=%s)\n",
				ret ? "unknown" : emac);
		return 0;
	}

	if (!strcasecmp(wan_type, RDPA_WAN_TYPE_VALUE_AE)) {
		pr_info("bcm_wan_serdes: auto init skipped: legacy AE/GBE WAN\n");
		return 0;
	}

	if (!strcasecmp(wan_type, RDPA_WAN_TYPE_VALUE_EPON)) {
		pr_info("bcm_wan_serdes: auto init skipped: EPON WAN not supported\n");
		return 0;
	}

	if (!strcasecmp(wan_type, RDPA_WAN_TYPE_VALUE_XGPON1) ||
	    !strcasecmp(wan_type, RDPA_WAN_TYPE_VALUE_NGPON2) ||
	    !strcasecmp(wan_type, RDPA_WAN_TYPE_VALUE_XGS)) {
		pr_info("bcm_wan_serdes: auto init skipped: 10G PON (%s) not supported\n",
			wan_type);
		return 0;
	}

	if (!strcasecmp(wan_type, RDPA_WAN_TYPE_VALUE_AUTO)) {
		pr_info("bcm_wan_serdes: auto init skipped: AUTO WAN mode\n");
		return 0;
	}

	pr_warn("bcm_wan_serdes: auto init skipped: unknown WAN type '%s'\n",
		wan_type);
	return 0;
}

/*
 * Explicit, idempotent entry point for boot-time integration.  Call after
 * rdpa_init_system() has populated the scratchpad defaults.  It never blocks
 * the caller indefinitely and returns 0 for a skip or a successful setup.
 */
int wan_serdes_auto_init(void)
{
	int ret;

	if (!READ_ONCE(auto_init)) {
		pr_info("bcm_wan_serdes: auto init disabled (auto_init=0)\n");
		return 0;
	}

	mutex_lock(&wan_serdes_auto_lock);
	if (wan_serdes_auto_done) {
		mutex_unlock(&wan_serdes_auto_lock);
		pr_info("bcm_wan_serdes: auto init already completed\n");
		return 0;
	}

	ret = wan_serdes_auto_init_once();
	if (!ret)
		wan_serdes_auto_done = true;
	mutex_unlock(&wan_serdes_auto_lock);
	return ret;
}
EXPORT_SYMBOL(wan_serdes_auto_init);

void wan_register_pmd_prbs_callback(PMD_DEV_ENABLE_PRBS callback)
{
	mutex_lock(&wan_serdes_lock);
	pmd_prbs_callback = callback;
	mutex_unlock(&wan_serdes_lock);
}
EXPORT_SYMBOL(wan_register_pmd_prbs_callback);

void wan_prbs_status(bdmf_boolean *valid, uint32_t *errors)
{
	u16 lock_val, msb, lsb;
	u32 cnt;
	int ret;

	if (valid)
		*valid = 0;

	mutex_lock(&wan_serdes_lock);
	ret = wan_serdes_map_locked();
	if (!ret)
		ret = wan_pmi_read(WAN_PMI_LANE_PMD, EAGLE_REG_PRBS_CHK_LOCK,
				   &lock_val);
	if (!ret)
		ret = wan_pmi_read(WAN_PMI_LANE_PMD, EAGLE_REG_PRBS_ERR_MSB,
				   &msb);
	if (!ret)
		ret = wan_pmi_read(WAN_PMI_LANE_PMD, EAGLE_REG_PRBS_ERR_LSB,
				   &lsb);
	mutex_unlock(&wan_serdes_lock);

	if (ret) {
		pr_err("bcm_wan_serdes: PRBS status read failed %d\n", ret);
		return;
	}

	cnt = ((u32)msb << 16) | lsb;
	if (errors)
		*errors = cnt & 0x7fffffffU;
	if (valid)
		*valid = ((lock_val & 0x0001U) && !(cnt >> 31) &&
			  !(cnt & 0x7fffffffU)) ? 1 : 0;
}
EXPORT_SYMBOL(wan_prbs_status);

void wan_prbs_gen(uint32_t enable, int enable_host_tracking, int mode,
		  serdes_wan_type_t wan_type, bdmf_boolean *valid)
{
	unsigned short optics_type = BP_GPON_OPTICS_TYPE_LEGACY;
	unsigned short polarity = 0;
	u16 prbs_poly, prbs_inv_tx, prbs_inv_rx;
	u32 errors = 0;
	int ret;

	(void)enable_host_tracking;
	if (valid)
		*valid = 0;

	if (BpGetGponOpticsType(&optics_type) != BP_SUCCESS)
		optics_type = BP_GPON_OPTICS_TYPE_LEGACY;

	if (optics_type == BP_GPON_OPTICS_TYPE_PMD && enable && pmd_prbs_callback)
		pmd_prbs_callback((uint16_t)enable, 1);

	if (enable) {
		if (wan_type == SERDES_WAN_TYPE_AE ||
		    wan_type == SERDES_WAN_TYPE_AE_10G) {
			if (BpGetAePolarity(&polarity) != BP_SUCCESS) {
				pr_err("bcm_wan_serdes: BpGetAePolarity failed\n");
				return;
			}
		}
		/* Vendor always programs polarity=1 while PRBS is enabled. */
		polarity = 1;
	}

	mutex_lock(&wan_serdes_lock);
	ret = wan_serdes_map_locked();
	if (!ret)
		ret = wan_pmi_field_write(WAN_PMI_LANE_PMD,
					  EAGLE_REG_TX_LBE4_0,
					  EAGLE_TX_LBE4_POL_INV, 7,
					  polarity);
	if (ret)
		goto out_unlock;

	if (!enable) {
		ret = wan_pmi_field_write(WAN_PMI_LANE_PMD, EAGLE_REG_PRBS_GEN,
					  EAGLE_PRBS_GEN_EN, 0, 0);
		if (!ret)
			ret = wan_pmi_field_write(WAN_PMI_LANE_PMD,
						  EAGLE_REG_PRBS_CHK,
						  EAGLE_PRBS_CHK_EN, 0, 0);
		mutex_unlock(&wan_serdes_lock);
		if (optics_type == BP_GPON_OPTICS_TYPE_PMD && pmd_prbs_callback)
			pmd_prbs_callback(0, 1);
		return;
	}

	switch (mode) {
	case 0:
		prbs_poly = EAGLE_PRBS7;
		break;
	case 1:
		prbs_poly = EAGLE_PRBS15;
		break;
	case 2:
		prbs_poly = EAGLE_PRBS23;
		break;
	case 3:
		prbs_poly = EAGLE_PRBS31;
		break;
	default:
		pr_err("bcm_wan_serdes: unknown PRBS mode %d\n", mode);
		ret = -EINVAL;
		goto out_unlock;
	}

	prbs_inv_tx = (optics_type == BP_GPON_OPTICS_TYPE_PMD) ? 1 : 0;
	prbs_inv_rx = 0;

	/* Configure generator and checker, then enable both. */
	ret = wan_pmi_field_write(WAN_PMI_LANE_PMD, EAGLE_REG_PRBS_GEN,
				  EAGLE_PRBS_GEN_MODE_SEL, 1, prbs_poly);
	if (!ret)
		ret = wan_pmi_field_write(WAN_PMI_LANE_PMD, EAGLE_REG_PRBS_GEN,
					  EAGLE_PRBS_GEN_INV, 4, prbs_inv_tx);
	if (!ret)
		ret = wan_pmi_field_write(WAN_PMI_LANE_PMD, EAGLE_REG_PRBS_CHK,
					  EAGLE_PRBS_CHK_MODE_SEL, 1, prbs_poly);
	if (!ret)
		ret = wan_pmi_field_write(WAN_PMI_LANE_PMD, EAGLE_REG_PRBS_CHK,
					  EAGLE_PRBS_CHK_MODE, 5,
					  EAGLE_PRBS_SELF_SYNC_HYST);
	if (!ret)
		ret = wan_pmi_field_write(WAN_PMI_LANE_PMD, EAGLE_REG_PRBS_CHK,
					  EAGLE_PRBS_CHK_INV, 4, prbs_inv_rx);
	if (!ret)
		ret = wan_pmi_field_write(WAN_PMI_LANE_PMD, EAGLE_REG_PRBS_GEN,
					  EAGLE_PRBS_GEN_EN, 0, 1);
	if (!ret)
		ret = wan_pmi_field_write(WAN_PMI_LANE_PMD, EAGLE_REG_PRBS_CHK,
					  EAGLE_PRBS_CHK_EN, 0, 1);
out_unlock:
	mutex_unlock(&wan_serdes_lock);
	if (ret) {
		pr_err("bcm_wan_serdes: PRBS %s failed %d\n",
		       enable ? "enable" : "disable", ret);
		return;
	}

	if (!enable)
		return;

	wan_prbs_status(valid, &errors);
	udelay(100);
	wan_prbs_status(valid, &errors);
}
EXPORT_SYMBOL(wan_prbs_gen);

/*
 * Board bring-up helper: /sys/module/bcm_support_probe/parameters/selftest
 *
 *   echo config         > .../selftest   # run GPON SerDes configuration
 *   echo auto           > .../selftest   # run automatic WAN setup
 *   echo prbs7|15|23|31 > .../selftest   # start PRBS, store last status
 *   echo off            > .../selftest   # stop PRBS
 *   cat .../selftest                     # show last PRBS valid/errors
 *
 * The normal boot path only touches the WAN lane when the enet auto-init
 * hook (wan_serdes_auto_init) or this selftest asks for it.
 */
static int wan_serdes_dbg_valid;
static uint32_t wan_serdes_dbg_errors;

static int wan_serdes_selftest_set(const char *val, const struct kernel_param *kp)
{
	char cmd[16];
	char *s;
	bdmf_boolean valid = 0;
	uint32_t errors = 0;
	int rc = 0;

	(void)kp;
	if (strscpy(cmd, val, sizeof(cmd)) < 0)
		return -EINVAL;
	s = strim(cmd);

	if (!strcmp(s, "config")) {
		rc = wan_serdes_config(SERDES_WAN_TYPE_GPON);
		pr_info("bcm_wan_serdes: selftest config rc=%d type=%d\n",
			rc, wan_serdes_type_get());
	} else if (!strcmp(s, "auto")) {
		rc = wan_serdes_auto_init();
		pr_info("bcm_wan_serdes: selftest auto rc=%d type=%d\n",
			rc, wan_serdes_type_get());
	} else if (!strcmp(s, "status")) {
		wan_prbs_status(&valid, &errors);
	} else if (!strcmp(s, "off")) {
		wan_prbs_gen(0, 0, 0, SERDES_WAN_TYPE_GPON, &valid);
	} else if (!strncmp(s, "prbs", 4)) {
		int mode;

		if (!strcmp(s + 4, "7"))
			mode = 0;
		else if (!strcmp(s + 4, "15"))
			mode = 1;
		else if (!strcmp(s + 4, "23"))
			mode = 2;
		else if (!strcmp(s + 4, "31"))
			mode = 3;
		else
			return -EINVAL;

		wan_prbs_gen(1, 0, mode, SERDES_WAN_TYPE_GPON, &valid);
		wan_prbs_status(&valid, &errors);
	} else {
		return -EINVAL;
	}

	if (!strcmp(s, "status") || !strncmp(s, "prbs", 4)) {
		wan_serdes_dbg_valid = valid ? 1 : 0;
		wan_serdes_dbg_errors = errors;
	}
	return rc;
}

static int wan_serdes_selftest_get(char *buf, const struct kernel_param *kp)
{
	(void)kp;
	return scnprintf(buf, PAGE_SIZE, "valid=%d errors=%u\n",
			 wan_serdes_dbg_valid, wan_serdes_dbg_errors);
}

static const struct kernel_param_ops wan_serdes_selftest_ops = {
	.set = wan_serdes_selftest_set,
	.get = wan_serdes_selftest_get,
};
module_param_cb(selftest, &wan_serdes_selftest_ops, NULL, 0644);
MODULE_PARM_DESC(selftest, "WAN SerDes/PRBS bring-up self test (auto|config|prbs7|15|23|31|off|status)");
