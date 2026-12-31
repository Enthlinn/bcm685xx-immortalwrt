// SPDX-License-Identifier: GPL-2.0
/*
 * BGW320-505 (BCM6858) SFP+ cage AE (Ethernet-PON) SerDes link bring-up.
 *
 * SFP-2 (p195) + SFP-2b (p196) + SFP-2c (p197) + SFP-2d (p198), route C2 link-only step
 * from docs/plans/M8-sfp-design.md §3/§4:
 *   - driven by xrdp_m3_probe module params pon_mode=off|ae10|ae1 (default off)
 *     and pon_laser=0|1 (default 0);
 *   - when pon_mode=off nothing is mapped or written (p192-equivalent);
 *   - bring-up is refused unless the SFP module is present (GPIO32 raw bit==0)
 *     AND pon_laser=1 (explicit eye-safety authorization);
 *   - pon_mode=ae10: after the SerDes/PMI sequence and EPON_TOP
 *     RESET/CONTROL, the AE10 XIF/XPCSRX/XPCSTX bring-up derived from
 *     4.1.45 Xif.c (XifInit / XifInitXpcsRx / XifInitXpcsTx) and the
 *     4.19 golden AE10 snapshot is applied (p196).  The verdict is
 *     taken only after all writes settle and SERDES_STATUS (0x7d) plus
 *     XPCSRX.RX_STATUS CWLOCK are polled; the pre-XPCS intermediate
 *     SERDES_STATUS value is logged for reference only (p195 0x43).
 *   - pon_mode=ae1: keeps the p195 minimal sequence (SerDes/PMI +
 *     EPON_TOP only; no XIF/XPCS init, link not expected yet);
 *   - only WAN_TOP SerDes/PMI, EPON_TOP.RESET/CONTROL, XIF, XPCSRX,
 *     XPCSTX and GPIO59 (PON TX enable, boardparms bp_usGpioPonTxEn =
 *     GPIO59_AH) are written.  LIF/EPN, BBH, QM, RNR, DMA, XLMAC and
 *     flows are NOT touched.
 *   - every WAN_TOP/EPON register changed is snapshotted first and restored
 *     on failure (best effort, including PMI registers written by the Eagle
 *     sequence and GPIO59 direction/data).
 *   - EPON_TIMEOUT/step failures roll back; after-state is logged before
 *     rollback, then post-rollback state is logged.
 *   - p198: fixed 6858 block offsets (TEN_G_GEARBOX is 0x8014402c, not the
 *     6856 0xd4; NGPON gearbox is 0x14..0x24, not 0xbc/0xcc), added the
 *     missing 6858 AE_10_10 SerDes tail writes from 4.1.45 serdes_init()
 *     (0xd0a1=0x7e, 0xd127=0x2, 0xd0f4=0x2000, CDR_CTRL_1 mask 0xffff),
 *     released the 10G gearbox clock/resets (0x2c=0x1f, 4.1.45
 *     pon_drv_epon_init.c:490-505), and replaced the p197 A..F probes with
 *     the direct 4.1.45 XifInit sequence: XIF RAM poll and XPCSRX idle-RAM
 *     and XPCSTX NOTRDY timeouts only warn and continue to the tail.
 *
 * Register/sequence evidence:
 *   - 6858 block layout & AE_10_10 parameters: 4.1.45 pon_drv_epon_init.c
 *     (AE_10_10 @0x23, MODE 0x24; AE_1_1 @0x24) and 4.19 AE10 snapshot
 *     (SERDES_STATUS 0x80144094=0x7d, EPON_TOP.RESET=0x71, CONTROL=0x3,
 *     MISC_2=0x0100003e, MISC_3=0xa4, XPCSRX 0x80143048=0x20).
 *   - PMI op tables: adapted from GPL-2.0-or-later bcm6856_pon_serdes.c
 *     (eagle_epon1g_pre_lock_ops 25 ops; eagle_epon10g_asym_pre_lock_ops
 *     reduced to the symmetric AE_10_10 single-PLL0 variant, ratio=0,
 *     OSR_MODE_CTRL=0xc000, fracn N=10.3125G 0xcce1/0xfff3).
 *   - WAN_TOP OSR_CONTROL offset 0xb0 confirmed by 6858 AG
 *     (wan_top/impl2/TOP_OSR_AG.c:196-199 = 0x801440b0) and 4.1.45 AE path
 *     (CFG_GPON_RX_CLK=2, pon_drv_epon_init.c:509-513).
 *   - p196 XIF (0x80142800) / XPCSRX (0x80143000) / XPCSTX (0x80143800)
 *     bases from 6858 hal AG (`EPON_XIF_AG.c:4587`, `EPON_XPCSRX_AG.c:7871`,
 *     `EPON_XPCSTX_AG.c:2177`); offsets/fields from `EPON_EPON_AG.h`
 *     (`XIF_CTL_REG_OFFSET=0x0`, `XIF_MAC_MODE_REG_OFFSET=0x154`,
 *     `XIF_PMCTX_CTL_REG_OFFSET=0x158`, `XIF_SEC_CTL_REG_OFFSET=0x15c`,
 *     `XPCSRX_RX_RST_REG_OFFSET=0x0`, `XPCSRX_RX_FRAMER_CTL=0xc`,
 *     `XPCSRX_RX_FEC_CTL=0x10`, `XPCSRX_RX_RAM_ECC_INT_STAT=0x108`,
 *     `XPCSTX_TX_CONTROL=0x0`, `XPCSTX_TX_MAC_MODE=0x48`).  4.19 golden
 *     snapshot (`ae19/evidence/patchAB/03-A-lifstat.txt`): XIF_CTL=0x24083
 *     (or 0x240f3 after TX-side release), XPCSTX TX_CONTROL=0x4263,
 *     TX_MAC_MODE=2, XPCSRX RX_STATUS=0x20, RX_FRAMER_STATE=0x06.
 *   - PMI ACK/ERR semantics: WAN_TOP+0x68 LP3 ACK BIT(16), ERR BIT(17),
 *     LP0 EN BIT(1)/WRITE BIT(0); LP2 low half is the active-low write mask
 *     (~mask), same encoding as existing bcm_wan_serdes.c wan_pmi_xfer().
 *
 * Hardware rules honoured: no eMMC access, read-modify-write only, no PMD
 * private registers (only the Eagle PMI set above), never enable laser
 * without module present + pon_laser=1, no continuous LBE force (FORCE_LBE
 * is only written inactive 0x1, or handed to MAC 0x0 before LASER_OE=1).
 */

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/io.h>
#include <linux/delay.h>
#include <linux/mutex.h>
#include <linux/errno.h>
#include <linux/string.h>
#include <linux/types.h>
#include <linux/bits.h>
#include <linux/minmax.h>
#include <linux/bitops.h>

#include <boardparms.h>
#include <board.h>
#include <bcm_gpio.h>

/* sfp_i2c_bb.c: read-only EEPROM snapshot (p195). */
extern int sfp_eeprom_snapshot(u8 *buf, size_t len, int *present);

/* ---- physical blocks ---- */
#define AE_WAN_PHYS		0x80144000UL
#define AE_EPON_PHYS		0x80140000UL
#define AE_XIF_PHYS		0x80142800UL
#define AE_XPCSRX_PHYS		0x80143000UL
#define AE_XPCSTX_PHYS		0x80143800UL
#define AE_CLKPRG_PHYS		0x80140800UL
#define AE_WAN_SIZE		0x1000UL
#define AE_EPON_SIZE		0x1000UL
#define AE_XIF_SIZE		0x200UL
#define AE_XPCSRX_SIZE		0x200UL
#define AE_XPCSTX_SIZE		0x100UL
#define AE_CLKPRG_SIZE		0x10UL

/* WAN_TOP offsets */
#define AE_WAN_RESCAL_CFG	0x34U
#define AE_WAN_RESCAL_STATUS0	0x38U
#define AE_WAN_MISC_0		0x40U
#define AE_WAN_MISC_1		0x44U
#define AE_WAN_MISC_2		0x48U
#define AE_WAN_MISC_3		0x4cU
#define AE_WAN_PLL_CTL		0x50U
#define AE_WAN_PRAM_CTL		0x58U
#define AE_WAN_PMI_LP_0		0x5cU
#define AE_WAN_PMI_LP_1		0x60U
#define AE_WAN_PMI_LP_2		0x64U
#define AE_WAN_PMI_LP_3		0x68U
#define AE_WAN_TOD_0		0x6cU
#define AE_WAN_STATUS		0x94U
#define AE_WAN_FORCE_LBE	0x9cU
#define AE_WAN_OSR_CTRL		0xb0U
#define AE_WAN_NGPON_GBX_0	0x14U	/* 6858 10G_GEARBOX_AG.c impl2 (diag only) */
#define AE_WAN_NGPON_GBX_1	0x24U	/* 6858 10G_GEARBOX_AG.c impl2 (diag only) */
#define AE_WAN_TEN_G_GBOX	0x2cU	/* 6858 10G_GEARBOX_AG.c:274-276 */

/* EPON_TOP offsets */
#define AE_EPON_RESET		0x04U
#define AE_EPON_CONTROL		0x10U

/* XPCSRX offsets (read-only diagnostics) */
#define AE_XPCSRX_INT_STAT	0x04U
#define AE_XPCSRX_INT_MSK	0x08U
#define AE_XPCSRX_RX_STATUS	0x48U
#define AE_XPCSRX_FRAMER_STATE	0x5cU

/* XIF offsets (6858 EPON_EPON_AG.h) */
#define AE_XIF_CTL		0x00U
#define AE_XIF_INT_STATUS	0x04U
#define AE_XIF_XPN_OVERSIZE	0x68U
#define AE_XIF_MAC_MODE		0x154U
#define AE_XIF_PMCTX_CTL	0x158U
#define AE_XIF_SEC_CTL		0x15cU

/* XPCSRX offsets (6858 EPON_EPON_AG.h) */
#define AE_XPCSRX_RX_RST	0x00U
#define AE_XPCSRX_RX_FRAMER_CTL	0x0cU
#define AE_XPCSRX_RX_FEC_CTL	0x10U
#define AE_XPCSRX_RAM_ECC_STAT	0x108U

/* XPCSTX offsets (6858 EPON_EPON_AG.h) */
#define AE_XPCSTX_TX_CONTROL	0x00U
#define AE_XPCSTX_TX_MAC_MODE	0x48U

/* CLK_PRG_SWCH offsets/fields (6858 EPON_EPON_AG.h) */
#define AE_CLKPRG_CFG		0x00U
#define AE_CLKPRG_CFG2		0x04U
#define AE_CLKPRG_CLKSEL_MASK	(7U << 29)
#define AE_CLKPRG_DIVIDE_MASK	0x0fffffffU
#define AE_CLKPRG_DENOM_MASK	0x00001fffU
#define AE_CLKPRG_DENOM_DFLT	0x00001000U

/* WAN_TOP bits (6856-pon / 4.1.45 AG definitions) */
#define AE_RESCAL_CFG_RSTB	BIT(15)
#define AE_RESCAL_STS0_DONE	BIT(26)
#define AE_MISC0_EPON_RX_WIDTH_2G	BIT(11)
#define AE_MISC2_RSTB_SEQ	0x0000003eU	/* bits 5..1 release order */
#define AE_MISC2_AE_2P5_CLK	BIT(24)
#define AE_MISC2_TX_OSR_SHIFT	12
#define AE_MISC2_RX_OSR_SHIFT	20
#define AE_MISC3_MEM_REB	BIT(0)
#define AE_MISC3_LASER_INVERT	BIT(1)
#define AE_MISC3_LASER_MODE_EPON1G	0U
#define AE_MISC3_LASER_MODE_EPON10G	1U
#define AE_MISC3_WAN_IF_SEL_HS	BIT(5)
#define AE_MISC3_LASER_OE	BIT(7)
#define AE_SERDES_PLL_CTL_50MHZ	0x00000105U
#define AE_TEN_G_CLK_EN		BIT(4)
#define AE_TEN_G_GBOX_BITS	0x1fU	/* TX/RX GBOX + CGEN reset release */
#define AE_TEN_G_GBOX_FIFO_MASK	0x7e0U	/* bits[10:5]: FIFO_OFF/LD/LOOP/RX_DATA_END */
#define AE_FORCE_LBE_EN		BIT(0)

/* PMI command/LP3 fields */
#define AE_PMI_LP0_WRITE	BIT(0)
#define AE_PMI_LP0_EN		BIT(1)
#define AE_PMI_LP3_ACK		BIT(16)
#define AE_PMI_LP3_ERR		BIT(17)
#define AE_PMI_LANE_PLL0	0x0800U
#define AE_PMI_LANE_PLL1	0x0900U
#define AE_PMI_LANE_BCAST	0x08ffU
#define AE_PMI_POLLS		2000	/* 2000 * 5us = 10ms */

/* Eagle PMI registers */
#define EAGLE_CDR_CTRL_0	0xd001U
#define EAGLE_CDR_CTRL_1	0xd002U
#define EAGLE_CDR_CTRL_2	0xd003U
#define EAGLE_RX_PI_CTL		0xd004U
#define EAGLE_RX_PI_BIN_P1	0xd007U
#define EAGLE_RX_PI_BIN_M	0xd009U
#define EAGLE_DSC_SM_CTRL_0	0xd010U
#define EAGLE_DSC_SM_CTRL_7	0xd017U
#define EAGLE_DSC_SM_CTRL_8	0xd018U
#define EAGLE_CDR_STATUS	0xd01aU
#define EAGLE_CDR_INTEG		0xd01eU
#define EAGLE_RX_AFE_VGA	0xd02bU
#define EAGLE_RX_AFE_PEAKING	0xd041U
#define EAGLE_RX_AFE_CTLE	0xd042U
#define EAGLE_TX_PI_LMM		0xd050U
#define EAGLE_TX_PI_CTRL_0	0xd070U
#define EAGLE_TX_FED_SUBRATE	0xd07cU
#define EAGLE_OSR_MODE_CTRL	0xd080U
#define EAGLE_LANE_DP_RESET	0xd081U
#define EAGLE_PLL_SELECT	0xd08dU
#define EAGLE_TX_DRIVER		0xd092U
#define EAGLE_TX_FED_CTRL_0	0xd0a0U
#define EAGLE_TX_FIR_CTRL	0xd0a1U
#define EAGLE_DIG_COM_TOP_USER_CTRL_0	0xd0f4U
#define EAGLE_AMS_PLL_CTRL_0	0xd0b0U
#define EAGLE_AMS_PLL_CTRL_1	0xd0b1U
#define EAGLE_AMS_PLL_CTRL_2	0xd0b2U
#define EAGLE_AMS_PLL_CTRL_4	0xd0b4U
#define EAGLE_AMS_PLL_CTRL_7	0xd0b7U
#define EAGLE_AMS_PLL_CTRL_8	0xd0b8U
#define EAGLE_AMS_PLL_CTRL_9	0xd0b9U
#define EAGLE_SIGDET_CTRL_1	0xd0c1U
#define EAGLE_SIGDET_CTRL_2	0xd0c2U
#define EAGLE_SIGDET_CTRL_3	0xd0c3U
#define EAGLE_PLL_CAL_CTL_7	0xd127U
#define EAGLE_PLL_CAL_STATUS	0xd128U
#define EAGLE_CORE_PLL_DP_RST	0xd154U
#define EAGLE_PLL_LOCK_MASK	0x0300U
#define EAGLE_PLL_LOCK_GOOD	0x0100U

/* SERDES_STATUS bits */
#define AE_SERDES_STS_PLL0_LOCK	BIT(0)
#define AE_SERDES_STS_RX_CLK_VLD	BIT(2)
#define AE_SERDES_STS_TX_CLK_VLD	BIT(3)
#define AE_SERDES_STS_RX_LOCK	BIT(4)
#define AE_SERDES_STS_ENERGY_DET	BIT(5)
#define AE_SERDES_STS_SIG_DET	BIT(6)
#define AE_SERDES_STS_PMI_ACK	BIT(7)
#define AE_SERDES_STS_PMI_ERR	BIT(8)
#define AE_SERDES_STS_OK_MASK	(0x7dU)	/* bits 0,2,3,4,5,6; 4.19=0x7d */
#define AE_XPCSRX_RX_STATUS_CWLOCK	BIT(5)
#define AE_XPCSRX_RX_STATUS_CWLOSS	BIT(6)

/* GPIO block (SFP cage) */
#define AE_GPIO_PHYS		0xff800500UL
#define AE_GPIO_SIZE		0x80UL
#define AE_GPIO_IO_OFF		0x20U
#define AE_GPIO32_SHIFT		0U
#define AE_GPIO49_SHIFT		17U

#define AE_EPON_RESET_AE10G	0x71U	/* 4.19 AE10 snapshot */
#define AE_EPON_RESET_CLKPRG	0x08U	/* EPON_TOP.RESET bit3 CLKPRGRST_N */
#define AE_EPON_RESET_NCO	0x04U	/* EPON_TOP.RESET bit2 NCORST_N */
#define AE_EPON_CTRL_AE10G	0x3U	/* CTL_10G_DS | CTL_10G_US */
#define AE_EPON_CTRL_AE1G	0x0U

/* XIF bits (6858 EPON_EPON_AG.h) */
#define AE_XIF_CTL_SECRX_RSTN		BIT(0)
#define AE_XIF_CTL_PMCRX_RSTN		BIT(1)
#define AE_XIF_CTL_SECTX_RSTN		BIT(4)
#define AE_XIF_CTL_PMCTX_RSTN		BIT(5)
#define AE_XIF_CTL_XPNTX_RSTN		BIT(6)
#define AE_XIF_CTL_DTPORT_RSTN		BIT(7)
#define AE_XIF_CTL_NOT_RDY		BIT(8)
#define AE_XIF_CTL_PMCRX_CRC8CHK	BIT(14)
#define AE_XIF_CTL_EN_P2P		BIT(17)
#define AE_XIF_CTL_RX_PHASE	(AE_XIF_CTL_DTPORT_RSTN | \
				 AE_XIF_CTL_PMCRX_CRC8CHK)
#define AE_XIF_CTL_LINK_PHASE	(AE_XIF_CTL_RX_PHASE | AE_XIF_CTL_EN_P2P | \
				 AE_XIF_CTL_SECRX_RSTN | AE_XIF_CTL_PMCRX_RSTN)
#define AE_XIF_CTL_FULL		(AE_XIF_CTL_LINK_PHASE | \
				 AE_XIF_CTL_SECTX_RSTN | AE_XIF_CTL_PMCTX_RSTN | \
				 AE_XIF_CTL_XPNTX_RSTN)
#define AE_XIF_MAC_MODE_NEGTX	BIT(1)
#define AE_XIF_INT_ALL		0xffU
#define AE_XIF_SEC_EN_BITS	(BIT(3) | BIT(1))
#define AE_XIF_XPN_OVERSIZE_VAL	0x2710U
#define AE_XIF_PMCTX_NEGTIME_ABORT	BIT(0)

/* XPCSRX bits (6858 EPON_EPON_AG.h) */
#define AE_XPCSRX_RST_CLK161	BIT(0)	/* CFGXPCSRXCLK161RSTN */
#define AE_XPCSRX_FRAMER_CFG	(BIT(7) | BIT(4) | BIT(2))	/* 0x94 */
#define AE_XPCSRX_FEC_CFG	(BIT(4) | BIT(2))		/* 0x14 */
#define AE_XPCSRX_INT_ALL	0x7fffffffU
#define AE_XPCSRX_IDLERAM_DONE	BIT(4)

/* XPCSTX bits (6858 EPON_EPON_AG.h; 4.19 golden 0x4263) */
#define AE_XPCSTX_CTL_RSTN		BIT(0)
#define AE_XPCSTX_CTL_DTPORT_RSTN	BIT(1)
#define AE_XPCSTX_CTL_NOT_RDY		BIT(3)
#define AE_XPCSTX_CTL_TX_SCRB		BIT(5)
#define AE_XPCSTX_CTL_TX_OUT		BIT(6)
#define AE_XPCSTX_CTL_LSR_ALWAYS	BIT(9)
#define AE_XPCSTX_CTL_LSR_ACT_HI	BIT(10)
#define AE_XPCSTX_CTL_LSR_TRISTATE	BIT(14)
#define AE_XPCSTX_CTL_CFG	(AE_XPCSTX_CTL_RSTN | \
				 AE_XPCSTX_CTL_DTPORT_RSTN | \
				 AE_XPCSTX_CTL_TX_SCRB | \
				 AE_XPCSTX_CTL_TX_OUT | \
				 AE_XPCSTX_CTL_LSR_ALWAYS | \
				 AE_XPCSTX_CTL_LSR_TRISTATE)
#define AE_XPCSTX_MAC_MODE_NEGTX	BIT(1)

struct ae_pmi_op {
	u16 lane;
	u16 reg;
	u16 val;
	u16 mask;	/* 1 = write this bit (silicon receives ~mask) */
};

/* Undo record for a masked PMI write (old value read before the write). */
struct ae_pmi_undo {
	u16 lane;
	u16 reg;
	u16 old;
	u16 mask;
};
#define AE_MAX_PMI_UNDO	48

/*
 * Symmetric 10G AE (AE_10_10, 10.3125G, single PLL0, 50MHz LCREF).
 * Derived from bcm6856_pon_serdes.c eagle_epon10g_asym_pre_lock_ops: drop all
 * PLL1 steps, PLL_SELECT=0, N=10.3125G (0xcce1/0xfff3), OSR TX/RX=0
 * (OSR_MODE_CTRL=0xc000), TX_PI_LMM rate ratio 0, same CDR/AFE/TX tail.
 */
static const struct ae_pmi_op ae10_ops[] = {
	{ AE_PMI_LANE_PLL0,  EAGLE_AMS_PLL_CTRL_9,   0x0000U, 0x0004U }, /* PLL0 ON */
	{ AE_PMI_LANE_PLL1,  EAGLE_AMS_PLL_CTRL_9,   0x0004U, 0x0004U }, /* PLL1 OFF */
	{ AE_PMI_LANE_PLL0,  EAGLE_AMS_PLL_CTRL_1,   0x0000U, 0x00c0U }, /* VCO */
	{ AE_PMI_LANE_PLL0,  EAGLE_AMS_PLL_CTRL_4,   0x5000U, 0x7300U }, /* int cfg */
	{ AE_PMI_LANE_PLL0,  EAGLE_AMS_PLL_CTRL_7,   0x0000U, 0xffffU }, /* frac=0 */
	{ AE_PMI_LANE_PLL0,  EAGLE_AMS_PLL_CTRL_8,   0xcce1U, 0xfff3U }, /* 10.3125G */
	{ AE_PMI_LANE_PLL0,  EAGLE_PLL_CAL_CTL_7,    0x0002U, 0x000fU }, /* mode=2 (AE_10_10) */
	{ AE_PMI_LANE_PLL0,  EAGLE_PLL_SELECT,       0x0000U, 0x0003U }, /* PLL0 */
	{ AE_PMI_LANE_PLL0,  EAGLE_AMS_PLL_CTRL_2,   0x000aU, 0x001eU }, /* tune */
	{ AE_PMI_LANE_PLL0,  EAGLE_AMS_PLL_CTRL_2,   0x0001U, 0x0001U }, /* cal en */
	{ AE_PMI_LANE_PLL0,  EAGLE_AMS_PLL_CTRL_0,   0x0800U, 0x0800U }, /* VCO/CP */
	{ AE_PMI_LANE_PLL0,  EAGLE_AMS_PLL_CTRL_2,   0x0000U, 0x001eU }, /* clr */
	{ AE_PMI_LANE_PLL0,  EAGLE_TX_PI_LMM,        0x0000U, 0x0007U }, /* ratio 0 */
	{ AE_PMI_LANE_PLL0,  EAGLE_OSR_MODE_CTRL,    0xc000U, 0xffffU }, /* TX=0,RX=0 */
	{ AE_PMI_LANE_BCAST, EAGLE_TX_PI_CTRL_0,     0x2003U, 0xffffU }, /* PI ctl */
	{ AE_PMI_LANE_BCAST, EAGLE_CDR_CTRL_0,       0x0005U, 0x7ff7U }, /* CDR ctl0 */
	{ AE_PMI_LANE_BCAST, EAGLE_CDR_CTRL_2,       0x0030U, 0x1ff3U }, /* 10G */
	{ AE_PMI_LANE_BCAST, EAGLE_DSC_SM_CTRL_7,    0x0000U, 0xffffU }, /* ctl7 */
	{ AE_PMI_LANE_BCAST, EAGLE_CDR_CTRL_1,       0x0690U, 0xffffU }, /* ctl1 */
	{ AE_PMI_LANE_BCAST, EAGLE_DSC_SM_CTRL_8,    0x0010U, 0xcfffU }, /* ctl8 */
	{ AE_PMI_LANE_PLL0,  EAGLE_RX_AFE_PEAKING,   0x0007U, 0x000fU }, /* peaking */
	{ AE_PMI_LANE_PLL0,  EAGLE_RX_AFE_CTLE,      0x0003U, 0x0007U }, /* CTLE */
	{ AE_PMI_LANE_PLL0,  EAGLE_RX_AFE_VGA,       0x8100U, 0xbfffU }, /* VGA */
	{ AE_PMI_LANE_BCAST, EAGLE_TX_FIR_CTRL,      0x007eU, 0x007eU }, /* 0xd0a1: tx_pon_mac_ctrl=7<<4 | tx_sync_e_ctrl=7<<1 */
	{ AE_PMI_LANE_BCAST, EAGLE_TX_DRIVER,        0x0007U, 0x0007U }, /* 0xd092: rx_pon_mac_ctrl=7 */
	{ AE_PMI_LANE_PLL0,  EAGLE_CORE_PLL_DP_RST,  0x2000U, 0x6000U }, /* rel PLL0 */
};

/* 1G AE (EPON_1_1/AE_1_1): exact 25-op bcm6856_pon_serdes.c 1G table. */
static const struct ae_pmi_op ae1_ops[] = {
	{ AE_PMI_LANE_PLL0,  EAGLE_AMS_PLL_CTRL_9,   0x0000U, 0x0004U },
	{ AE_PMI_LANE_PLL1,  EAGLE_AMS_PLL_CTRL_9,   0x0004U, 0x0004U },
	{ AE_PMI_LANE_PLL0,  EAGLE_AMS_PLL_CTRL_1,   0x0000U, 0x00c0U },
	{ AE_PMI_LANE_PLL0,  EAGLE_AMS_PLL_CTRL_4,   0x4000U, 0x7300U },
	{ AE_PMI_LANE_PLL0,  EAGLE_AMS_PLL_CTRL_7,   0x0000U, 0xffffU },
	{ AE_PMI_LANE_PLL0,  EAGLE_AMS_PLL_CTRL_8,   0xcc80U, 0xfff3U },
	{ AE_PMI_LANE_PLL0,  EAGLE_PLL_CAL_CTL_7,    0x0005U, 0x000fU },
	{ AE_PMI_LANE_PLL0,  EAGLE_PLL_SELECT,       0x0000U, 0x0003U },
	{ AE_PMI_LANE_PLL0,  EAGLE_AMS_PLL_CTRL_2,   0x000aU, 0x001eU },
	{ AE_PMI_LANE_PLL0,  EAGLE_AMS_PLL_CTRL_2,   0x0001U, 0x0001U },
	{ AE_PMI_LANE_PLL0,  EAGLE_AMS_PLL_CTRL_0,   0x0800U, 0x0800U },
	{ AE_PMI_LANE_PLL0,  EAGLE_TX_PI_LMM,        0x0000U, 0x0007U },
	{ AE_PMI_LANE_PLL0,  EAGLE_OSR_MODE_CTRL,    0xc077U, 0xffffU },
	{ AE_PMI_LANE_BCAST, EAGLE_TX_PI_CTRL_0,     0x2003U, 0xffffU },
	{ AE_PMI_LANE_BCAST, EAGLE_CDR_CTRL_0,       0x0005U, 0x7ff7U },
	{ AE_PMI_LANE_BCAST, EAGLE_CDR_CTRL_2,       0x00f0U, 0x1ff3U },
	{ AE_PMI_LANE_BCAST, EAGLE_DSC_SM_CTRL_7,    0x0000U, 0xffffU },
	{ AE_PMI_LANE_BCAST, EAGLE_CDR_CTRL_1,       0x0690U, 0xffffU },
	{ AE_PMI_LANE_BCAST, EAGLE_DSC_SM_CTRL_8,    0x0010U, 0xcfffU },
	{ AE_PMI_LANE_PLL0,  EAGLE_RX_AFE_PEAKING,   0x0007U, 0x000fU },
	{ AE_PMI_LANE_PLL0,  EAGLE_RX_AFE_CTLE,      0x0003U, 0x0007U },
	{ AE_PMI_LANE_PLL0,  EAGLE_RX_AFE_VGA,       0x8100U, 0xbfffU },
	{ AE_PMI_LANE_BCAST, EAGLE_TX_FIR_CTRL,      0x0000U, 0x007eU },
	{ AE_PMI_LANE_BCAST, EAGLE_TX_DRIVER,        0x0000U, 0x0007U },
	{ AE_PMI_LANE_PLL0,  EAGLE_CORE_PLL_DP_RST,  0x2000U, 0x6000U },
};

/* WAN_TOP offsets snapshotted/restored (order matters only for readability). */
static const u16 ae_wan_snap[] = {
	AE_WAN_RESCAL_CFG, AE_WAN_MISC_0, AE_WAN_MISC_1, AE_WAN_MISC_2,
	AE_WAN_MISC_3, AE_WAN_PLL_CTL, AE_WAN_PRAM_CTL, AE_WAN_TOD_0,
	AE_WAN_FORCE_LBE, AE_WAN_OSR_CTRL, AE_WAN_TEN_G_GBOX,
};

/* XIF/XPCSRX/XPCSTX registers snapshotted/restored around the AE10 init. */
static const u16 ae_xif_snap[] = {
	AE_XIF_CTL, AE_XIF_MAC_MODE, AE_XIF_XPN_OVERSIZE, AE_XIF_SEC_CTL,
	AE_XIF_PMCTX_CTL,
};
static const u16 ae_xpcsrx_snap[] = {
	AE_XPCSRX_RX_RST, AE_XPCSRX_INT_STAT, AE_XPCSRX_RX_FRAMER_CTL,
	AE_XPCSRX_RX_FEC_CTL,
};
static const u16 ae_xpcstx_snap[] = {
	AE_XPCSTX_TX_CONTROL, AE_XPCSTX_TX_MAC_MODE,
};

struct ae_dev {
	void __iomem *wan;
	void __iomem *epon;
	void __iomem *xif;
	void __iomem *xpcsrx;
	void __iomem *xpcstx;
	void __iomem *clkprg;
};

static DEFINE_MUTEX(sfp_ae_lock);

static inline u32 ae_rd(void __iomem *b, u32 off)
{
	return readl(b + off);
}

static inline void ae_wr(void __iomem *b, u32 off, u32 v)
{
	writel(v, b + off);
}

static void ae_dump(const char *tag, const struct ae_dev *d)
{
	u32 sts = ae_rd(d->wan, AE_WAN_STATUS);
	u32 xp = ae_rd(d->xpcsrx, AE_XPCSRX_RX_STATUS);
	u32 xif_ctl = d->xif ? ae_rd(d->xif, AE_XIF_CTL) : 0;
	u32 xif_mm = d->xif ? ae_rd(d->xif, AE_XIF_MAC_MODE) : 0;
	u32 xif_sec = d->xif ? ae_rd(d->xif, AE_XIF_SEC_CTL) : 0;
	u32 xtx_ctl = d->xpcstx ? ae_rd(d->xpcstx, AE_XPCSTX_TX_CONTROL) : 0;
	u32 xtx_mm = d->xpcstx ? ae_rd(d->xpcstx, AE_XPCSTX_TX_MAC_MODE) : 0;

	pr_warn("sfp_ae: %s WAN_TOP[0x40]=%08x [0x44]=%08x [0x48]=%08x [0x4c]=%08x [0x50]=%08x [0x6c]=%08x [0x94]=%08x [0xb0]=%08x [0x14]=%08x [0x24]=%08x [0x2c]=%08x\n",
		tag,
		ae_rd(d->wan, AE_WAN_MISC_0), ae_rd(d->wan, AE_WAN_MISC_1),
		ae_rd(d->wan, AE_WAN_MISC_2), ae_rd(d->wan, AE_WAN_MISC_3),
		ae_rd(d->wan, AE_WAN_PLL_CTL), ae_rd(d->wan, AE_WAN_TOD_0),
		sts, ae_rd(d->wan, AE_WAN_OSR_CTRL),
		ae_rd(d->wan, AE_WAN_NGPON_GBX_0),
		ae_rd(d->wan, AE_WAN_NGPON_GBX_1),
		ae_rd(d->wan, AE_WAN_TEN_G_GBOX));
	pr_warn("sfp_ae: %s EPON_TOP[0x00]=%08x [0x04]=%08x [0x10]=%08x XPCSRX[0x00]=%08x [0x04]=%08x [0x0c]=%08x [0x10]=%08x [0x48]=%08x [0x5c]=%08x [0x108]=%08x XPCSTX[0x00]=%08x [0x48]=%08x XIF[0x00]=%08x [0x154]=%08x [0x15c]=%08x\n",
		tag, ae_rd(d->epon, 0x00), ae_rd(d->epon, AE_EPON_RESET),
		ae_rd(d->epon, AE_EPON_CONTROL),
		ae_rd(d->xpcsrx, AE_XPCSRX_RX_RST),
		ae_rd(d->xpcsrx, AE_XPCSRX_INT_STAT), xp,
		ae_rd(d->xpcsrx, AE_XPCSRX_RX_FRAMER_CTL),
		ae_rd(d->xpcsrx, AE_XPCSRX_RX_FEC_CTL),
		ae_rd(d->xpcsrx, AE_XPCSRX_FRAMER_STATE),
		ae_rd(d->xpcsrx, AE_XPCSRX_RAM_ECC_STAT),
		xtx_ctl, xtx_mm, xif_ctl, xif_mm, xif_sec);
}

/*
 * Read-only presence check via raw GPIO data register (same view as
 * sfp_i2c_bb.c): GPIO32 = word1 bit0, raw 1 = module absent (active low
 * MOD_ABS).  GPIO49 = word1 bit17 (signal detect).
 */
static int ae_present(int *present, u32 *word1)
{
	void __iomem *g;
	u32 io1;

	g = ioremap(AE_GPIO_PHYS, AE_GPIO_SIZE);
	if (!g)
		return -ENOMEM;
	io1 = readl(g + AE_GPIO_IO_OFF + 0x04);
	iounmap(g);
	if (word1)
		*word1 = io1;
	if (present)
		*present = (((io1 >> AE_GPIO32_SHIFT) & 1U) == 0);
	return 0;
}

/* ---- PMI (Clause-45 bridge) ---- */

static int ae_pmi_rd(const struct ae_dev *d, u16 lane, u16 reg, u16 *val)
{
	u32 lp0, lp3 = 0;
	bool done = false;
	int ret = 0, poll;

	ae_wr(d->wan, AE_WAN_PMI_LP_1, ((u32)lane << 16) | reg);
	lp0 = ae_rd(d->wan, AE_WAN_PMI_LP_0);
	lp0 &= ~(AE_PMI_LP0_EN | AE_PMI_LP0_WRITE);
	lp0 |= AE_PMI_LP0_EN;
	ae_wr(d->wan, AE_WAN_PMI_LP_0, lp0);
	for (poll = 0; poll < AE_PMI_POLLS; poll++) {
		udelay(5);
		lp3 = ae_rd(d->wan, AE_WAN_PMI_LP_3);
		if (lp3 & AE_PMI_LP3_ERR) {
			ret = -EIO;
			done = true;
			break;
		}
		if (lp3 & AE_PMI_LP3_ACK) {
			done = true;
			break;
		}
	}
	if (!done)
		ret = -ETIMEDOUT;
	lp0 = ae_rd(d->wan, AE_WAN_PMI_LP_0);
	lp0 &= ~(AE_PMI_LP0_EN | AE_PMI_LP0_WRITE);
	ae_wr(d->wan, AE_WAN_PMI_LP_0, lp0);
	udelay(5);
	if (!ret && val)
		*val = (u16)(lp3 & 0xffffU);
	if (ret)
		pr_warn("sfp_ae: PMI read lane=%#x reg=%#x failed rc=%d lp3=%#x\n",
			lane, reg, ret, lp3);
	return ret;
}

static int ae_pmi_wr(const struct ae_dev *d, u16 lane, u16 reg, u16 val,
		     u16 mask)
{
	u32 lp0, lp3 = 0;
	bool done = false;
	int ret = 0, poll;

	ae_wr(d->wan, AE_WAN_PMI_LP_1, ((u32)lane << 16) | reg);
	ae_wr(d->wan, AE_WAN_PMI_LP_2, ((u32)val << 16) | (u16)~mask);
	lp0 = ae_rd(d->wan, AE_WAN_PMI_LP_0);
	lp0 &= ~(AE_PMI_LP0_EN | AE_PMI_LP0_WRITE);
	lp0 |= AE_PMI_LP0_WRITE | AE_PMI_LP0_EN;
	ae_wr(d->wan, AE_WAN_PMI_LP_0, lp0);
	for (poll = 0; poll < AE_PMI_POLLS; poll++) {
		udelay(5);
		lp3 = ae_rd(d->wan, AE_WAN_PMI_LP_3);
		if (lp3 & AE_PMI_LP3_ERR) {
			ret = -EIO;
			done = true;
			break;
		}
		if (lp3 & AE_PMI_LP3_ACK) {
			done = true;
			break;
		}
	}
	if (!done)
		ret = -ETIMEDOUT;
	lp0 = ae_rd(d->wan, AE_WAN_PMI_LP_0);
	lp0 &= ~(AE_PMI_LP0_EN | AE_PMI_LP0_WRITE);
	ae_wr(d->wan, AE_WAN_PMI_LP_0, lp0);
	udelay(5);
	if (ret)
		pr_warn("sfp_ae: PMI write lane=%#x reg=%#x val=%#x mask=%#x failed rc=%d lp3=%#x\n",
			lane, reg, val, mask, ret, lp3);
	return ret;
}

/* Masked PMI write that first reads the old value for best-effort undo. */
static int ae_pmi_wr_u(const struct ae_dev *d, u16 lane, u16 reg, u16 val,
		       u16 mask, struct ae_pmi_undo *undo, int *nundo)
{
	u16 old = 0;

	if (undo && nundo && *nundo < AE_MAX_PMI_UNDO &&
	    ae_pmi_rd(d, lane, reg, &old) == 0) {
		undo[*nundo].lane = lane;
		undo[*nundo].reg = reg;
		undo[*nundo].old = old;
		undo[*nundo].mask = mask;
		(*nundo)++;
	}
	return ae_pmi_wr(d, lane, reg, val, mask);
}

static int ae_pmi_apply(const struct ae_dev *d, const struct ae_pmi_op *ops,
			size_t n, struct ae_pmi_undo *undo, int *nundo)
{
	size_t i;
	int ret;

	for (i = 0; i < n; i++) {
		ret = ae_pmi_wr_u(d, ops[i].lane, ops[i].reg, ops[i].val,
				  ops[i].mask, undo, nundo);
		if (ret) {
			pr_warn("sfp_ae: PMI seq failed at op %zu/%zu (lane=%#x reg=%#x)\n",
				i + 1, n, ops[i].lane, ops[i].reg);
			return ret;
		}
		if (i + 1 < n)
			udelay(10);
	}
	return 0;
}

static void ae_pmi_rollback(const struct ae_dev *d,
			    const struct ae_pmi_undo *undo, int nundo)
{
	int i;

	for (i = nundo - 1; i >= 0; i--) {
		if (ae_pmi_wr(d, undo[i].lane, undo[i].reg, undo[i].old,
			      undo[i].mask))
			pr_warn("sfp_ae: PMI rollback for lane=%#x reg=%#x failed\n",
				undo[i].lane, undo[i].reg);
	}
}

/* PI phase-spacing helper (adapted from bcm6856_pon_serdes.c). */
static int ae_rx_pi_spacing(const struct ae_dev *d,
			    struct ae_pmi_undo *undo, int *nundo)
{
	u16 r = 0;
	u32 cur, base, target, steps, i;
	int ret;

	ret = ae_pmi_wr_u(d, AE_PMI_LANE_PLL0, EAGLE_RX_PI_CTL, 0x0800U,
			  0x0800U, undo, nundo);
	if (ret)
		return ret;
	ret = ae_pmi_rd(d, AE_PMI_LANE_PLL0, EAGLE_RX_PI_BIN_M, &r);
	if (ret)
		return ret;
	cur = r & 0x7fU;
	target = (((r >> 8) & 0x7fU) + 0x20U) & 0xffU;
	if (cur <= target) {
		steps = (target - cur) & 0xffU;
		ret = ae_pmi_wr_u(d, AE_PMI_LANE_PLL0, EAGLE_RX_PI_CTL, 0x4401U,
				  0x74ffU, undo, nundo);
	} else {
		steps = (cur - target) & 0xffU;
		ret = ae_pmi_wr_u(d, AE_PMI_LANE_PLL0, EAGLE_RX_PI_CTL, 0x4001U,
				  0x74ffU, undo, nundo);
	}
	if (ret)
		return ret;
	for (i = 0; i < steps; i++) {
		ret = ae_pmi_wr_u(d, AE_PMI_LANE_PLL0, EAGLE_RX_PI_CTL, 0x0200U,
				  0x0200U, undo, nundo);
		if (ret)
			return ret;
	}
	ret = ae_pmi_rd(d, AE_PMI_LANE_PLL0, EAGLE_RX_PI_BIN_P1, &r);
	if (ret)
		return ret;
	base = r & 0x7fU;
	cur = (r >> 8) & 0x7fU;
	target = (base + 0x00U) & 0xffU;
	if (cur <= target) {
		steps = (target - cur) & 0xffU;
		ret = ae_pmi_wr_u(d, AE_PMI_LANE_PLL0, EAGLE_RX_PI_CTL, 0x2401U,
				  0x74ffU, undo, nundo);
	} else {
		steps = (cur - target) & 0xffU;
		ret = ae_pmi_wr_u(d, AE_PMI_LANE_PLL0, EAGLE_RX_PI_CTL, 0x2001U,
				  0x74ffU, undo, nundo);
	}
	if (ret)
		return ret;
	for (i = 0; i < steps; i++) {
		ret = ae_pmi_wr_u(d, AE_PMI_LANE_PLL0, EAGLE_RX_PI_CTL, 0x0200U,
				  0x0200U, undo, nundo);
		if (ret)
			return ret;
	}
	/* Disable PI manual step (best effort). */
	(void)ae_pmi_wr_u(d, AE_PMI_LANE_PLL0, EAGLE_RX_PI_CTL, 0x0000U,
			  0x7800U, undo, nundo);
	return 0;
}

static int ae_finish_lane(const struct ae_dev *d, u16 txfed_mask,
			  struct ae_pmi_undo *undo, int *nundo)
{
	static const struct ae_pmi_op sigdet_ops[] = {
		{ AE_PMI_LANE_PLL0, EAGLE_SIGDET_CTRL_1, 0x0061U, 0x0061U },
		{ AE_PMI_LANE_PLL0, EAGLE_SIGDET_CTRL_2, 0x0000U, 0x0077U },
		{ AE_PMI_LANE_PLL0, EAGLE_SIGDET_CTRL_3, 0x0040U, 0x00c0U },
	};
	u16 cdr_sts = 0, cdr_integ = 0;
	int ret;

	/* 4.1.45 serdes_init(): DIG_COM_TOP_USER_CONTROL_0 (0xd0f4)=0x2000. */
	ret = ae_pmi_wr_u(d, AE_PMI_LANE_BCAST,
			  EAGLE_DIG_COM_TOP_USER_CTRL_0, 0x2000U, 0x2000U,
			  undo, nundo);
	if (ret)
		return ret;
	ret = ae_pmi_wr_u(d, AE_PMI_LANE_PLL0, EAGLE_LANE_DP_RESET, 0x0002U,
			  0x0002U, undo, nundo);
	if (ret)
		return ret;
	ret = ae_pmi_wr_u(d, AE_PMI_LANE_PLL0, EAGLE_TX_FED_CTRL_0, 0x0000U,
			  txfed_mask, undo, nundo);
	if (ret)
		return ret;
	ret = ae_pmi_wr_u(d, AE_PMI_LANE_PLL0, EAGLE_DSC_SM_CTRL_0, 0x0200U,
			  0x0200U, undo, nundo);
	if (ret)
		return ret;
	ret = ae_rx_pi_spacing(d, undo, nundo);
	if (ret)
		return ret;
	usleep_range(1000, 1200);
	if (!ae_pmi_rd(d, AE_PMI_LANE_PLL0, EAGLE_CDR_STATUS, &cdr_sts))
		pr_info("sfp_ae: CDR_STATUS=%#x cdr_lock=%u\n", cdr_sts,
			!!(cdr_sts & BIT(0)));
	(void)ae_pmi_rd(d, AE_PMI_LANE_PLL0, EAGLE_CDR_INTEG, &cdr_integ);
	pr_info("sfp_ae: CDR_INTEG=%#x\n", cdr_integ);
	return ae_pmi_apply(d, sigdet_ops, ARRAY_SIZE(sigdet_ops),
			    undo, nundo);
}

static int ae_wait_bits(const struct ae_dev *d, void __iomem *base, u32 off,
			u32 mask, u32 want, int polls, int us,
			const char *what)
{
	u32 v = 0;
	int i;

	for (i = 0; i < polls; i++) {
		v = ae_rd(base, off);
		if ((v & mask) == want)
			return 0;
		usleep_range(us, us + 100);
	}
	pr_warn("sfp_ae: %s poll timeout off=%#x val=%#x mask=%#x want=%#x\n",
		what, off, v, mask, want);
	return -ETIMEDOUT;
}

/*
 * AE10 XIF / XPCSRX / XPCSTX bring-up (p198 direct 4.1.45 XifInit),
 * transcribed from 4.1.45 epon/impl2/Xif.c:
 *   - XifInit() (:1300-1375): XIF_CTL 0x4080 -> poll XIFNOTRDY ->
 *     XIF_MAC_MODE=1 (field value 1 -> bit1=0x2) -> XIF_CTL 0x24083
 *     (xifdtportrstn|cfgpmcrxencrc8chk|cfgenp2p|secrxrstn|pmcrxrstn) ->
 *     XIF_XPN_OVERSIZE_THRESH=0x2710 -> XIF_SEC_CTL |= bits 3,1 ->
 *     clear XIF_INT_STATUS (bits 0..7) -> XifInitXpcsRx() -> (10G)
 *     XifInitXpcsTx() -> XIF_CTL |= sectxrstn/pmctxrstn/xpntxrstn
 *     (0x240f3) -> XIF_PMCTX_CTL |= cfgennegtimeabort.
 *   - XifInitXpcsRx() (:1003-1050): XPCSRX_RX_RST=1 (release 161 MHz
 *     clock reset) -> poll RX_RAM_ECC_INT_STAT bit4 (idle RAM init
 *     done) for 100*10ms; on timeout 4.1.45 only printk()s "xpcs not
 *     ready yet" and STILL enables framer/FEC/clear int.  p196 treated
 *     that timeout as fatal (-ETIMEDOUT) and skipped the whole tail.
 *   - XifInitXpcsTx() (:1203-1265): TX_CONTROL=0x2 (dtportrstn only) ->
 *     poll PCSTXNOTRDY (bit3) -> TX_CONTROL=0x4263 (rstn|dtportrstn|
 *     entxscrb125|entxout125|enlsralways125|lsrtristateen125,
 *     lsrenacthi125=0=ActiveLow) -> TX_MAC_MODE=2 (AE mode).
 * Only 10G AE is initialised here; the 1G path keeps the p195 minimal
 * sequence (no XIF/XPCS init, link not expected yet).
 */

/* Per-boot baseline of the XIF/XPCS sub-blocks touched by ae_init_xif_xpcs_10g. */
struct ae_xif_base {
	u32 xif[ARRAY_SIZE(ae_xif_snap)];
	u32 xpcsrx[ARRAY_SIZE(ae_xpcsrx_snap)];
	u32 xpcstx[ARRAY_SIZE(ae_xpcstx_snap)];
	u32 clkprg[2];
	u32 epon_reset;
	u32 epon_ctrl;
};

static void ae_xif_base_save(const struct ae_dev *d, struct ae_xif_base *b)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(ae_xif_snap); i++)
		b->xif[i] = ae_rd(d->xif, ae_xif_snap[i]);
	for (i = 0; i < ARRAY_SIZE(ae_xpcsrx_snap); i++)
		b->xpcsrx[i] = ae_rd(d->xpcsrx, ae_xpcsrx_snap[i]);
	for (i = 0; i < ARRAY_SIZE(ae_xpcstx_snap); i++)
		b->xpcstx[i] = ae_rd(d->xpcstx, ae_xpcstx_snap[i]);
	b->clkprg[0] = ae_rd(d->clkprg, AE_CLKPRG_CFG);
	b->clkprg[1] = ae_rd(d->clkprg, AE_CLKPRG_CFG2);
	b->epon_reset = ae_rd(d->epon, AE_EPON_RESET);
	b->epon_ctrl = ae_rd(d->epon, AE_EPON_CONTROL);
}

static void ae_xif_base_restore(const struct ae_dev *d,
				const struct ae_xif_base *b)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(ae_xif_snap); i++)
		ae_wr(d->xif, ae_xif_snap[i], b->xif[i]);
	for (i = 0; i < ARRAY_SIZE(ae_xpcsrx_snap); i++)
		ae_wr(d->xpcsrx, ae_xpcsrx_snap[i], b->xpcsrx[i]);
	for (i = 0; i < ARRAY_SIZE(ae_xpcstx_snap); i++)
		ae_wr(d->xpcstx, ae_xpcstx_snap[i], b->xpcstx[i]);
	ae_wr(d->clkprg, AE_CLKPRG_CFG, b->clkprg[0]);
	ae_wr(d->clkprg, AE_CLKPRG_CFG2, b->clkprg[1]);
	ae_wr(d->epon, AE_EPON_CONTROL, b->epon_ctrl);
	ae_wr(d->epon, AE_EPON_RESET, b->epon_reset);
}

static void ae_xpcs_log(const char *tag, const struct ae_dev *d)
{
	pr_warn("sfp_ae: p198[%s] RESET=%08x CONTROL=%08x GBX[2c]=%08x NGPON[14]=%08x [24]=%08x CLKPRG=%08x/%08x XIF[00]=%08x [154]=%08x [158]=%08x [15c]=%08x XPCSRX[00]=%08x [04]=%08x [08]=%08x [0c]=%08x [10]=%08x [48]=%08x [5c]=%08x [108]=%08x XPCSTX[00]=%08x [48]=%08x\n",
		tag,
		ae_rd(d->epon, AE_EPON_RESET),
		ae_rd(d->epon, AE_EPON_CONTROL),
		ae_rd(d->wan, AE_WAN_TEN_G_GBOX),
		ae_rd(d->wan, AE_WAN_NGPON_GBX_0),
		ae_rd(d->wan, AE_WAN_NGPON_GBX_1),
		ae_rd(d->clkprg, AE_CLKPRG_CFG),
		ae_rd(d->clkprg, AE_CLKPRG_CFG2),
		ae_rd(d->xif, AE_XIF_CTL),
		ae_rd(d->xif, AE_XIF_MAC_MODE),
		ae_rd(d->xif, AE_XIF_PMCTX_CTL),
		ae_rd(d->xif, AE_XIF_SEC_CTL),
		ae_rd(d->xpcsrx, AE_XPCSRX_RX_RST),
		ae_rd(d->xpcsrx, AE_XPCSRX_INT_STAT),
		ae_rd(d->xpcsrx, AE_XPCSRX_INT_MSK),
		ae_rd(d->xpcsrx, AE_XPCSRX_RX_FRAMER_CTL),
		ae_rd(d->xpcsrx, AE_XPCSRX_RX_FEC_CTL),
		ae_rd(d->xpcsrx, AE_XPCSRX_RX_STATUS),
		ae_rd(d->xpcsrx, AE_XPCSRX_FRAMER_STATE),
		ae_rd(d->xpcsrx, AE_XPCSRX_RAM_ECC_STAT),
		ae_rd(d->xpcstx, AE_XPCSTX_TX_CONTROL),
		ae_rd(d->xpcstx, AE_XPCSTX_TX_MAC_MODE));
}

/* 4.1.45 XifInit() front half (XIF ready + MAC mode + oversize + sec). */
static int ae_xif_pre_init(const struct ae_dev *d)
{
	u32 v;
	int ret;

	ae_wr(d->xif, AE_XIF_CTL, AE_XIF_CTL_RX_PHASE);
	ret = ae_wait_bits(d, d->xif, AE_XIF_CTL, AE_XIF_CTL_NOT_RDY, 0,
			   100, 10000, "XIF_NOTRDY");
	if (ret)
		pr_warn("sfp_ae: p198 XIF_NOTRDY timeout; continuing per 4.1.45 XifInit\n");
	ae_wr(d->xif, AE_XIF_MAC_MODE, AE_XIF_MAC_MODE_NEGTX);
	ae_wr(d->xif, AE_XIF_CTL, AE_XIF_CTL_LINK_PHASE);
	ae_wr(d->xif, AE_XIF_XPN_OVERSIZE, AE_XIF_XPN_OVERSIZE_VAL);
	v = ae_rd(d->xif, AE_XIF_SEC_CTL);
	ae_wr(d->xif, AE_XIF_SEC_CTL, v | AE_XIF_SEC_EN_BITS);
	ae_wr(d->xif, AE_XIF_INT_STATUS, AE_XIF_INT_ALL);
	return 0;
}

/* 4.1.45 XifInitXpcsRx() tail + XifInitXpcsTx() + final XIF release. */
static void ae_xif_tail(const struct ae_dev *d)
{
	u32 v;

	ae_wr(d->xpcsrx, AE_XPCSRX_RX_FRAMER_CTL, AE_XPCSRX_FRAMER_CFG);
	ae_wr(d->xpcsrx, AE_XPCSRX_RX_FEC_CTL, AE_XPCSRX_FEC_CFG);
	ae_wr(d->xpcsrx, AE_XPCSRX_INT_STAT, AE_XPCSRX_INT_ALL);

	/* 4.1.45 continues even when PCSTXNOTRDY times out. */
	ae_wr(d->xpcstx, AE_XPCSTX_TX_CONTROL, AE_XPCSTX_CTL_DTPORT_RSTN);
	(void)ae_wait_bits(d, d->xpcstx, AE_XPCSTX_TX_CONTROL,
			   AE_XPCSTX_CTL_NOT_RDY, 0, 100, 10000,
			   "XPCSTX_NOTRDY");
	ae_wr(d->xpcstx, AE_XPCSTX_TX_CONTROL, AE_XPCSTX_CTL_CFG);
	ae_wr(d->xpcstx, AE_XPCSTX_TX_MAC_MODE, AE_XPCSTX_MAC_MODE_NEGTX);

	/* XifInit() final section: release TX-side resets + neg-time abort. */
	ae_wr(d->xif, AE_XIF_CTL, AE_XIF_CTL_FULL);
	v = ae_rd(d->xif, AE_XIF_PMCTX_CTL);
	ae_wr(d->xif, AE_XIF_PMCTX_CTL, v | AE_XIF_PMCTX_NEGTIME_ABORT);
}

/*
 * p198: single direct 4.1.45 XifInit pass (phase 'X'): restore baseline,
 * apply EPON CONTROL=3 / RESET=0x71, settle 20 ms, run the XIF front
 * half, release XPCSRX_RX_RST and poll idle-RAM for 1 s (timeout warns
 * and continues per 4.1.45), then run the tail and return 0; the caller
 * polls SERDES_STATUS + XPCSRX CWLOCK for the final verdict and rolls
 * back on failure.
 */
static int ae_init_xif_xpcs_10g(const struct ae_dev *d)
{
	static const struct {
		char tag;
		u32 reset;
		unsigned int settle_ms;
		bool xif_full_first;
		bool clkprg_defaults;
		bool continue_on_timeout;
	} exps[] = {
		/* p198: direct 4.1.45 XifInit sequence (single phase X). */
		{ 'X', AE_EPON_RESET_AE10G,                    20, false, false, true  },
	};
	struct ae_xif_base base;
	char tag[2] = { 0, 0 };
	int i, ret;

	ae_xif_base_save(d, &base);
	pr_warn("sfp_ae: p198 direct 4.1.45 XifInit (idle-RAM/NOTRDY timeouts warn+continue); base RESET=%08x CONTROL=%08x CLKPRG=%08x/%08x\n",
		base.epon_reset, base.epon_ctrl, base.clkprg[0], base.clkprg[1]);

	for (i = 0; i < ARRAY_SIZE(exps); i++) {
		u32 c0, c1, n0, n1;

		tag[0] = exps[i].tag;
		ae_xif_base_restore(d, &base);

		if (exps[i].clkprg_defaults) {
			c0 = ae_rd(d->clkprg, AE_CLKPRG_CFG);
			c1 = ae_rd(d->clkprg, AE_CLKPRG_CFG2);
			/* AG documented defaults: CLKSEL=0 (epnClk125),
			 * DIVIDE=0, DENOM=0x1000 (4096).
			 */
			n0 = (c0 & ~(AE_CLKPRG_CLKSEL_MASK |
				     AE_CLKPRG_DIVIDE_MASK)) | 0U;
			n1 = (c1 & ~AE_CLKPRG_DENOM_MASK) |
			     AE_CLKPRG_DENOM_DFLT;
			ae_wr(d->clkprg, AE_CLKPRG_CFG, n0);
			ae_wr(d->clkprg, AE_CLKPRG_CFG2, n1);
			pr_warn("sfp_ae: p198[E] CLKPRG old=%08x/%08x new=%08x/%08x\n",
				c0, c1, n0, n1);
		}

		ae_wr(d->epon, AE_EPON_CONTROL, AE_EPON_CTRL_AE10G);
		ae_wr(d->epon, AE_EPON_RESET, exps[i].reset);
		msleep(exps[i].settle_ms);

		ret = ae_xif_pre_init(d);
		if (ret) {
			pr_warn("sfp_ae: p198[%c] XIF pre-init failed rc=%d; try next\n",
				exps[i].tag, ret);
			ae_xif_base_restore(d, &base);
			continue;
		}
		if (exps[i].xif_full_first) {
			ae_wr(d->xif, AE_XIF_CTL, AE_XIF_CTL_FULL);
			msleep(1000);
		}

		/* XifInitXpcsRx(): release clock reset, 100 * 10 ms poll. */
		ae_wr(d->xpcsrx, AE_XPCSRX_RX_RST, AE_XPCSRX_RST_CLK161);
		ret = ae_wait_bits(d, d->xpcsrx, AE_XPCSRX_RAM_ECC_STAT,
				   AE_XPCSRX_IDLERAM_DONE,
				   AE_XPCSRX_IDLERAM_DONE,
				   100, 10000, "XPCSRX_IDLERAM_INIT");
		ae_xpcs_log(tag, d);

		if (ret && !exps[i].continue_on_timeout) {
			pr_warn("sfp_ae: p198[%c] idle-RAM timeout; restoring baseline and trying next phase\n",
				exps[i].tag);
			ae_xif_base_restore(d, &base);
			continue;
		}
		if (ret)
			pr_warn("sfp_ae: p198[%c] idle-RAM timeout after 1s; continuing tail per 4.1.45 XifInitXpcsRx\n",
				exps[i].tag);
		else
			pr_warn("sfp_ae: p198[%c] idle-RAM INIT DONE; running tail\n",
				exps[i].tag);

		ae_xif_tail(d);
		ae_xpcs_log(tag, d);
		return 0;
	}

	pr_warn("sfp_ae: p198 all idle-RAM phases failed; restoring baseline\n");
	ae_xif_base_restore(d, &base);
	return -EIO;
}

static int ae_wait_pll_lock(const struct ae_dev *d, u16 *pmi_pll,
			    u32 *serdes_sts)
{
	u16 p0 = 0;
	u32 sts = 0;
	int attempt;
	bool ok = false;

	usleep_range(3000, 3500);
	for (attempt = 0; attempt < 20; attempt++) {
		int r0 = ae_pmi_rd(d, AE_PMI_LANE_PLL0, EAGLE_PLL_CAL_STATUS,
				   &p0);

		/*
		 * Only the PMI PLL0 lock is a real lock here.  SERDES_STATUS
		 * is still in a transition state at this point (p195 saw
		 * 0x43 before EPON/XIF/XPCS init and LASER_OE); the full
		 * 0x7d verdict is polled at the very end of sfp_ae_setup().
		 */
		sts = ae_rd(d->wan, AE_WAN_STATUS);
		ok = (r0 == 0) &&
		     ((p0 & EAGLE_PLL_LOCK_MASK) == EAGLE_PLL_LOCK_GOOD);
		if (ok)
			break;
		usleep_range(1000, 1500);
	}
	if (pmi_pll)
		*pmi_pll = p0;
	if (serdes_sts)
		*serdes_sts = sts;
	return ok ? 0 : -ETIMEDOUT;
}

/*
 * 6858 WAN_TOP.TEN_G_GEARBOX @ 0x8014402c (10G_GEARBOX_AG.c:274-276).
 * 4.1.45 pon_drv_epon_init.c:490-505 for AE_10_10/EPON_10_10:
 *   TX_FIFO_OFF=0, TX_FIFO_OFF_LD=0, TX2RX_LOOP_EN=0, RX_DATA_END=0,
 *   CLK_EN(bit4)=1, TX_GBOX_RSTN(bit3)=1, RX_GBOX_RSTN(bit2)=1,
 *   TX_CGEN_RSTN(bit1)=1, RX_CGEN_RSTN(bit0)=1  ->  bits[4:0]=0x1f.
 * (0xd4 in earlier sfp_ae.c is the 6856 offset and was a no-op on 6858.)
 * 1G path clears the block (no 10G gearbox clock).
 */
static void ae_gearbox_cfg(const struct ae_dev *d, bool ae10)
{
	u32 v = ae_rd(d->wan, AE_WAN_TEN_G_GBOX);

	if (!ae10) {
		ae_wr(d->wan, AE_WAN_TEN_G_GBOX, v & ~0x7ffU);
		return;
	}
	/* Field write order as 4.1.45: zero FIFO bits, then release. */
	v &= ~AE_TEN_G_GBOX_FIFO_MASK;
	ae_wr(d->wan, AE_WAN_TEN_G_GBOX, v);
	usleep_range(20, 40);
	v |= AE_TEN_G_CLK_EN;
	ae_wr(d->wan, AE_WAN_TEN_G_GBOX, v);
	v |= BIT(3); /* TX_GBOX_RSTN */
	ae_wr(d->wan, AE_WAN_TEN_G_GBOX, v);
	v |= BIT(2); /* RX_GBOX_RSTN */
	ae_wr(d->wan, AE_WAN_TEN_G_GBOX, v);
	v |= BIT(1); /* TX_CGEN_RSTN */
	ae_wr(d->wan, AE_WAN_TEN_G_GBOX, v);
	v |= BIT(0); /* RX_CGEN_RSTN */
	ae_wr(d->wan, AE_WAN_TEN_G_GBOX, v);
	usleep_range(100, 200);
}

static int ae_sequence(const struct ae_dev *d, bool ae10, int laser,
		       struct ae_pmi_undo *undo, int *nundo,
		       u32 *sts_out, u16 *pmi_pll_out)
{
	const struct ae_pmi_op *ops = ae10 ? ae10_ops : ae1_ops;
	size_t nops = ae10 ? ARRAY_SIZE(ae10_ops) : ARRAY_SIZE(ae1_ops);
	u32 v, mem_reb, upper;
	int ret, i, attempt;
	static const u8 rst_order[5] = { 5, 4, 3, 2, 1 };

	/* 1. Force laser burst pin inactive and finish RESCAL. */
	ae_wr(d->wan, AE_WAN_FORCE_LBE, AE_FORCE_LBE_EN);
	ae_wr(d->wan, AE_WAN_RESCAL_CFG, AE_RESCAL_CFG_RSTB);
	udelay(100);
	for (attempt = 0; attempt < 500; attempt++) {
		v = ae_rd(d->wan, AE_WAN_RESCAL_STATUS0);
		if (v & AE_RESCAL_STS0_DONE)
			break;
		udelay(100);
	}
	pr_info("sfp_ae: RESCAL_STATUS_0=%08x done=%u\n", v,
		!!(v & AE_RESCAL_STS0_DONE));

	/* 2. NGPON gearbox (0x14..0x24) is left untouched (AE10 only). */

	/* 3. MISC reset/PLL setup. */
	mem_reb = ae_rd(d->wan, AE_WAN_MISC_3) & AE_MISC3_MEM_REB;
	ae_wr(d->wan, AE_WAN_MISC_0, 0);
	ae_wr(d->wan, AE_WAN_MISC_1, 0);
	ae_wr(d->wan, AE_WAN_MISC_2, 0);
	/* Keep LASER_OE=0 until the very end. */
	ae_wr(d->wan, AE_WAN_MISC_3, mem_reb);
	ae_wr(d->wan, AE_WAN_PLL_CTL, 0);
	ae_wr(d->wan, AE_WAN_PRAM_CTL, 0);
	ae_wr(d->wan, AE_WAN_PLL_CTL, AE_SERDES_PLL_CTL_50MHZ);
	udelay(100);

	if (ae10) {
		upper = AE_MISC2_AE_2P5_CLK;
	} else {
		upper = AE_MISC2_AE_2P5_CLK |
			(7U << AE_MISC2_RX_OSR_SHIFT) |
			(7U << AE_MISC2_TX_OSR_SHIFT);
	}
	/* Hold all 5 active-low resets first, then release one by one. */
	v = upper;
	ae_wr(d->wan, AE_WAN_MISC_2, v);
	usleep_range(200, 400);
	for (i = 0; i < 5; i++) {
		v |= BIT(rst_order[i]);
		ae_wr(d->wan, AE_WAN_MISC_2, v);
		usleep_range(100, 200);
	}
	usleep_range(500, 1000);

	/* Clear EPON 2G rx width bit (read/modify/write). */
	v = ae_rd(d->wan, AE_WAN_MISC_0);
	ae_wr(d->wan, AE_WAN_MISC_0, v & ~AE_MISC0_EPON_RX_WIDTH_2G);

	v = mem_reb |
	    (ae10 ? (AE_MISC3_WAN_IF_SEL_HS | (AE_MISC3_LASER_MODE_EPON10G << 2))
		  : (AE_MISC3_LASER_MODE_EPON1G << 2));
	ae_wr(d->wan, AE_WAN_MISC_3, v);

	/* 4. 6858 10G gearbox (0x2c): AE10=0x1f, AE1=0. */
	ae_gearbox_cfg(d, ae10);

	/* 5. OSR control = 2 (4.1.45 AE path, 6858 offset 0xb0). */
	ae_wr(d->wan, AE_WAN_OSR_CTRL, 0x2U);

	/* 6. Eagle PMI pre-lock table (old values recorded for rollback). */
	ret = ae_pmi_apply(d, ops, nops, undo, nundo);
	if (ret)
		return ret;

	/* 7. Wait PLL0 lock. */
	ret = ae_wait_pll_lock(d, pmi_pll_out, sts_out);
	if (ret) {
		pr_warn("sfp_ae: PLL0 lock timeout pmi_pll=%#x SERDES_STATUS=%#x\n",
			pmi_pll_out ? *pmi_pll_out : 0,
			sts_out ? *sts_out : 0);
		return ret;
	}

	/* 8. Lane bring-up + sigdet disable + CDR readback. */
	ret = ae_finish_lane(d, 0x00c0U, undo, nundo);
	if (ret)
		return ret;

	/* 8. TOD: only 1G follows 6856 1G table; AE10 keeps stock (4.19). */
	if (!ae10) {
		ae_wr(d->wan, AE_WAN_TOD_0, 0x08U);
		ae_wr(d->wan, AE_WAN_TOD_0, 0x00U);
	}

	/* 9. EPON_TOP reset release + 10G control (4.19 AE10 golden state). */
	ae_wr(d->epon, AE_EPON_RESET, AE_EPON_RESET_AE10G);
	ae_wr(d->epon, AE_EPON_CONTROL,
	      ae10 ? AE_EPON_CTRL_AE10G : AE_EPON_CTRL_AE1G);

	/* 9b. AE10: XIF/XPCSRX/XPCSTX bring-up (4.1.45 Xif.c; p196). */
	if (ae10) {
		ret = ae_init_xif_xpcs_10g(d);
		if (ret)
			return ret;
	}

	/* 10. Hand LBE to MAC and enable LASER_OE only when authorized. */
	if (laser) {
		v = ae_rd(d->wan, AE_WAN_MISC_3);
		ae_wr(d->wan, AE_WAN_FORCE_LBE, 0x0U);
		ae_wr(d->wan, AE_WAN_MISC_3, v | AE_MISC3_LASER_OE);
	}
	usleep_range(1000, 1500);
	return 0;
}

/*
 * Called from xrdp_m3_probe after stage2/stage3 success (never blocks LAN:
 * caller only logs the return code).  mode: "off" (no-op), "ae10", "ae1".
 */
int sfp_ae_setup(const char *mode, int laser)
{
	const char *m = mode ? mode : "off";
	struct ae_dev d = { 0 };
	u32 snap[ARRAY_SIZE(ae_wan_snap)], epon_snap[2], w1 = 0, sts = 0;
	u32 xif_snap[ARRAY_SIZE(ae_xif_snap)];
	u32 xpcsrx_snap[ARRAY_SIZE(ae_xpcsrx_snap)];
	u32 xpcstx_snap[ARRAY_SIZE(ae_xpcstx_snap)];
	u32 clkprg_snap[2];
	u32 sts_mid = 0;
	u16 pmi_pll = 0;
	u32 xp_sts, xp_int;
	unsigned short tx_gpio = 0;
	unsigned int gpio = 0, gpio_data = 0, old_dir = 0, old_data = 0;
	bool ae10, gpio_saved = false, gpio_changed = false;
	int present = 0;
	struct ae_pmi_undo undo[AE_MAX_PMI_UNDO];
	int nundo = 0, ret = 0, rc = -EIO, i, pres_rc, poll;
	unsigned int mismatch;

	if (!strcmp(m, "off") || m[0] == '\0')
		return 0;
	if (!strcmp(m, "ae10"))
		ae10 = true;
	else if (!strcmp(m, "ae1"))
		ae10 = false;
	else {
		pr_warn("sfp_ae: invalid pon_mode='%s' (expect off|ae10|ae1)\n", m);
		return -EINVAL;
	}

	if (laser != 1) {
		pr_warn("sfp_ae: pon_mode=%s but pon_laser=%d (!=1): refusing AE bring-up (eye-safety authorization required)\n",
			m, laser);
		return -EPERM;
	}

	pres_rc = ae_present(&present, &w1);
	if (pres_rc) {
		pr_warn("sfp_ae: GPIO read failed rc=%d; refusing AE\n", pres_rc);
		return pres_rc;
	}
	pr_warn("sfp_ae: mode=%s pon_laser=%d GPIO32_raw=%u GPIO49_sigdet=%u present=%u\n",
		m, laser, w1 & 1U, (w1 >> AE_GPIO49_SHIFT) & 1U, present);
	if (!present) {
		pr_warn("sfp_ae: SFP absent (GPIO32 raw=1); refusing AE bring-up\n");
		return -ENODEV;
	}
	{
		u8 eebuf[16] = { 0 };
		int eep_present = 0;
		int eep_rc = sfp_eeprom_snapshot(eebuf, sizeof(eebuf),
						 &eep_present);

		if (eep_rc == 0)
			pr_info("sfp_ae: EEPROM byte0=%02x byte2=%02x byte8=%02x (byte8=0x04=10GBase-CU; informational, pon_mode explicit)\n",
				eebuf[0], eebuf[2], eebuf[8]);
		else
			pr_info("sfp_ae: EEPROM snapshot unavailable rc=%d (continuing with explicit pon_mode=%s)\n",
				eep_rc, m);
	}

	mutex_lock(&sfp_ae_lock);

	d.wan = ioremap(AE_WAN_PHYS, AE_WAN_SIZE);
	d.epon = ioremap(AE_EPON_PHYS, AE_EPON_SIZE);
	d.xif = ioremap(AE_XIF_PHYS, AE_XIF_SIZE);
	d.xpcsrx = ioremap(AE_XPCSRX_PHYS, AE_XPCSRX_SIZE);
	d.xpcstx = ioremap(AE_XPCSTX_PHYS, AE_XPCSTX_SIZE);
	d.clkprg = ioremap(AE_CLKPRG_PHYS, AE_CLKPRG_SIZE);
	if (!d.wan || !d.epon || !d.xif || !d.xpcsrx || !d.xpcstx ||
	    !d.clkprg) {
		pr_err("sfp_ae: ioremap failed (wan=%p epon=%p xif=%p xpcsrx=%p xpcstx=%p clkprg=%p)\n",
		       d.wan, d.epon, d.xif, d.xpcsrx, d.xpcstx, d.clkprg);
		ret = -ENOMEM;
		goto out_unmap;
	}

	/* Snapshot everything we may change. */
	for (i = 0; i < ARRAY_SIZE(ae_wan_snap); i++)
		snap[i] = ae_rd(d.wan, ae_wan_snap[i]);
	epon_snap[0] = ae_rd(d.epon, AE_EPON_RESET);
	epon_snap[1] = ae_rd(d.epon, AE_EPON_CONTROL);
	for (i = 0; i < ARRAY_SIZE(ae_xif_snap); i++)
		xif_snap[i] = ae_rd(d.xif, ae_xif_snap[i]);
	for (i = 0; i < ARRAY_SIZE(ae_xpcsrx_snap); i++)
		xpcsrx_snap[i] = ae_rd(d.xpcsrx, ae_xpcsrx_snap[i]);
	for (i = 0; i < ARRAY_SIZE(ae_xpcstx_snap); i++)
		xpcstx_snap[i] = ae_rd(d.xpcstx, ae_xpcstx_snap[i]);
	clkprg_snap[0] = ae_rd(d.clkprg, AE_CLKPRG_CFG);
	clkprg_snap[1] = ae_rd(d.clkprg, AE_CLKPRG_CFG2);

	ae_dump("before", &d);

	/* GPIO59 (bp_usGpioPonTxEn = GPIO59_AH on BGW320-505). */
	if (BpGetPonTxEnGpio(&tx_gpio) == BP_SUCCESS) {
		gpio = tx_gpio & BP_GPIO_NUM_MASK;
		gpio_data = (tx_gpio & BP_ACTIVE_LOW) ? 0U : 1U;
		old_dir = bcm_gpio_get_dir(gpio);
		old_data = bcm_gpio_get_data(gpio);
		gpio_saved = true;
	pr_warn("sfp_ae: GPIO%u TXEN before dir=%u data=%u (bp=%#x) -> set dir=1 data=%u\n",
		gpio, old_dir, old_data, tx_gpio, gpio_data);
		bcm_gpio_set_dir(gpio, 1);
		bcm_gpio_set_data(gpio, gpio_data);
		gpio_changed = true;
		pr_warn("sfp_ae: GPIO%u TXEN after dir=%u data=%u (GPIO17/63 untouched)\n",
			gpio, bcm_gpio_get_dir(gpio), bcm_gpio_get_data(gpio));
	} else {
		pr_warn("sfp_ae: BpGetPonTxEnGpio failed; GPIO59 left untouched\n");
	}

	pr_warn("sfp_ae: sequence start (%s symmetric-10G=%u, ops=%zu%s)\n",
		ae10 ? "AE_10_10" : "EPON_1G/AE_1G", ae10 ? 1U : 0U,
		ae10 ? ARRAY_SIZE(ae10_ops) : ARRAY_SIZE(ae1_ops),
		ae10 ? ", +XIF/XPCSRX/XPCSTX" : ", no XPCS init (1G not expanded)");
	ret = ae_sequence(&d, ae10, laser, undo, &nundo, &sts_mid, &pmi_pll);

	/*
	 * Post-sequence verdict (p196): poll the final SERDES_STATUS (0x7d)
	 * and XPCSRX RX_STATUS CWLOCK only after every write (incl.
	 * XIF/XPCS init and LASER_OE) has settled.  The intermediate
	 * sts_mid value (p195 0x43) is reference only and never fails.
	 */
	sts = ae_rd(d.wan, AE_WAN_STATUS);
	xp_sts = ae_rd(d.xpcsrx, AE_XPCSRX_RX_STATUS);
	if (!ret) {
		for (poll = 0; poll < 50; poll++) {
			sts = ae_rd(d.wan, AE_WAN_STATUS);
			if ((sts & AE_SERDES_STS_OK_MASK) ==
			    AE_SERDES_STS_OK_MASK &&
			    !(sts & AE_SERDES_STS_PMI_ERR))
				break;
			msleep(20);
		}
		for (poll = 0; poll < 50; poll++) {
			xp_sts = ae_rd(d.xpcsrx, AE_XPCSRX_RX_STATUS);
			if ((xp_sts & AE_XPCSRX_RX_STATUS_CWLOCK) &&
			    !(xp_sts & AE_XPCSRX_RX_STATUS_CWLOSS))
				break;
			msleep(20);
		}
	}
	xp_int = ae_rd(d.xpcsrx, AE_XPCSRX_INT_STAT);
	(void)ae_pmi_rd(&d, AE_PMI_LANE_PLL0, EAGLE_PLL_CAL_STATUS, &pmi_pll);
	ae_dump("after ", &d);
	mismatch = sts & AE_SERDES_STS_OK_MASK;
	pr_warn("sfp_ae: verdict(mid=%08x) SERDES_STATUS=%08x ok_bits=%u/6(PLL0=%u RXCLK=%u TXCLK=%u RX_LOCK=%u ENERGY=%u SIGDET=%u PMI_ERR=%u) PLL0_CAL=%#x XPCSRX_RX_STATUS=%#x CWLOCK=%u CWLOSS=%u XPCSRX_INT_STAT=%#x\n",
		sts_mid, sts, hweight32(mismatch),
		!!(sts & AE_SERDES_STS_PLL0_LOCK),
		!!(sts & AE_SERDES_STS_RX_CLK_VLD),
		!!(sts & AE_SERDES_STS_TX_CLK_VLD),
		!!(sts & AE_SERDES_STS_RX_LOCK),
		!!(sts & AE_SERDES_STS_ENERGY_DET),
		!!(sts & AE_SERDES_STS_SIG_DET),
		!!(sts & AE_SERDES_STS_PMI_ERR), pmi_pll, xp_sts,
		!!(xp_sts & AE_XPCSRX_RX_STATUS_CWLOCK),
		!!(xp_sts & AE_XPCSRX_RX_STATUS_CWLOSS), xp_int);

	if (ret)
		rc = ret;
	else if ((sts & AE_SERDES_STS_OK_MASK) == AE_SERDES_STS_OK_MASK &&
		 !(sts & AE_SERDES_STS_PMI_ERR) &&
		 (xp_sts & AE_XPCSRX_RX_STATUS_CWLOCK) &&
		 !(xp_sts & AE_XPCSRX_RX_STATUS_CWLOSS))
		rc = 0;
	else
		rc = -EIO;

	if (rc != 0) {
		pr_warn("sfp_ae: bring-up FAILED rc=%d; rolling back (best effort)\n",
			rc);
		ae_pmi_rollback(&d, undo, nundo);
		for (i = 0; i < ARRAY_SIZE(ae_wan_snap); i++)
			ae_wr(d.wan, ae_wan_snap[i], snap[i]);
		ae_wr(d.epon, AE_EPON_RESET, epon_snap[0]);
		ae_wr(d.epon, AE_EPON_CONTROL, epon_snap[1]);
		for (i = 0; i < ARRAY_SIZE(ae_xif_snap); i++)
			ae_wr(d.xif, ae_xif_snap[i], xif_snap[i]);
		for (i = 0; i < ARRAY_SIZE(ae_xpcsrx_snap); i++)
			ae_wr(d.xpcsrx, ae_xpcsrx_snap[i], xpcsrx_snap[i]);
		for (i = 0; i < ARRAY_SIZE(ae_xpcstx_snap); i++)
			ae_wr(d.xpcstx, ae_xpcstx_snap[i], xpcstx_snap[i]);
		ae_wr(d.clkprg, AE_CLKPRG_CFG, clkprg_snap[0]);
		ae_wr(d.clkprg, AE_CLKPRG_CFG2, clkprg_snap[1]);
		if (gpio_changed && gpio_saved) {
			bcm_gpio_set_data(gpio, old_data);
			bcm_gpio_set_dir(gpio, old_dir);
			pr_warn("sfp_ae: GPIO%u restored dir=%u data=%u\n",
				gpio, bcm_gpio_get_dir(gpio),
				bcm_gpio_get_data(gpio));
		}
		ae_dump("rollback", &d);
	} else {
		pr_warn("sfp_ae: bring-up OK rc=0 mode=%s laser_oe=%u gpio%u=%u SERDES_STATUS=%08x XPCSRX_RX_STATUS=%#x\n",
			m, !!(ae_rd(d.wan, AE_WAN_MISC_3) & AE_MISC3_LASER_OE),
			gpio, gpio_saved ? bcm_gpio_get_data(gpio) : 0U,
			sts, xp_sts);
	}

out_unmap:
	if (d.wan)
		iounmap(d.wan);
	if (d.epon)
		iounmap(d.epon);
	if (d.xif)
		iounmap(d.xif);
	if (d.xpcsrx)
		iounmap(d.xpcsrx);
	if (d.xpcstx)
		iounmap(d.xpcstx);
	if (d.clkprg)
		iounmap(d.clkprg);
	mutex_unlock(&sfp_ae_lock);
	return rc;
}
EXPORT_SYMBOL(sfp_ae_setup);
