// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * BCM6858 (BCM96858 / BGW320-505) XRDP Stage 1 probe driver.
 *
 * Scope of this file:
 *   - bind to "brcm,bcm6858-xrdp-enet" and map the 6858 XRDP register
 *     windows listed in the M9 map document (xrdp, bbh-tx, bbh-rx,
 *     sbpm-buf, lport, lport-mdio, gpio);
 *   - read-only snapshot of the XRDP/BBH/RNR/SBPM state into dmesg;
 *   - C22 MDIO access through the BCM6858 LPORT MDIO controller at
 *     0x8013d400 (CMD +0x0 / CFG +0x4; 0x8013c000 is LPORT_CTRL,
 *     not the MDIO block), scan PHY addresses 1..8, register an
 *     mii_bus and poll the EGPHY at address 2 for ~30 s to watch
 *     link bring-up.
 *
 * Deliberately NOT done here (Stage 2+):
 *   - RNR firmware load / RNR enable, BBH/QM/FPM programming;
 *   - host ring / NAPI / net_device registration / MAC enable;
 *   - UMAC, SGMII, QEGPHY/RDB, PON, offload/TC, RNR interrupt;
 *   - PHY config / aneg restart / phy_connect.
 *
 * Stage 1.5 adds a read-only extension snapshot: PMB/BPCM power state,
 * the 16 RNR cores (quad*0x100000 + core*0x1000 / core*0x20000
 * geometry), BBH_TX/RX decode, FPM/SBPM/QM/PSRAM and clock gates.
 *
 * Stage 2 (opt-in via module parameter `stage2=1`) performs the BPCM
 * power/write check, clock-gate bypass, Core0 halt, NOP firmware load,
 * Core0 enable and observation, and finally halts Core0 again.
 * `stage2=2` additionally runs S2-3: a 26-word clean-room RNR probe
 * microcode (bcm6858_rnr_probe_fw.h, source docs/plans/M9-stage2-rnr-probe.S)
 * that writes flag words into RNR_MEM and triggers UBUS_SLV.ITR bit 0.
 *
 * In default mode (stage2=0) the only hardware writes in this file are
 * to the LPORT MDIO CMD and CFG registers (0x8013d400 / 0x8013d404),
 * as required to drive the MDIO clock and transactions, plus one
 * restore write of LPORT_CNTRL (0x8013c000) to undo the stray write
 * made by the earlier Stage 1 build that used the wrong MDIO base.
 */

#include <linux/delay.h>
#include <linux/byteorder/generic.h>
#include <linux/debugfs.h>
#include <linux/device.h>
#include <linux/err.h>
#include <linux/etherdevice.h>
#include <linux/bitops.h>
#include <linux/io.h>
#include <linux/ioport.h>
#include <linux/interrupt.h>
#include <linux/jiffies.h>
#include <linux/ktime.h>
#include <linux/kernel.h>
#include <linux/mii.h>
#include <linux/mdio.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/mutex.h>
#include <linux/netdevice.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/of_mdio.h>
#include <linux/phy.h>
#include <linux/platform_device.h>
#include <linux/seq_file.h>
#include <linux/skbuff.h>
#include <linux/sprintf.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/uaccess.h>
#include <linux/workqueue.h>
#include <asm/cacheflush.h>

#include "bcm6858_rnr_probe_fw.h"
#include "bcm6858_rnr_hb_fw.h"

#define BCM6858_XRDP_DRV_NAME		"bcm6858_xrdp"

/* LPORT MDIO controller register offsets (BCM6858_A0_LPORT_AG.h). */
#define LPORT_MDIO_CMD_OFFSET		0x00
#define LPORT_MDIO_CFG_OFFSET		0x04
/* LPORT_CTRL block (0x8013c000) sits at lport + 0x4000; bit9 P4_MODE,
 * bit4 GPORT_SEL_4, CFE-programmed value 0x00000210.
 */
#define LPORT_CTRL_OFFSET		0x4000
#define LPORT_CNTRL_CFE_VALUE		0x00000210u

/* LPORT_MDIO_CMD: busy[29] fail[28] op[27:26] phy[25:21] reg[20:16] data[15:0] */
#define MDIO_CMD_START_BUSY		BIT(29)
#define MDIO_CMD_FAIL			BIT(28)
#define MDIO_CMD_OP_MASK		GENMASK(27, 26)
#define MDIO_CMD_OP_WRITE		1u
#define MDIO_CMD_OP_C22_RD		2u
#define MDIO_CMD_PHY_SHIFT		21
#define MDIO_CMD_REG_SHIFT		16
#define MDIO_CMD_ADDR_MASK		0x1fu
#define MDIO_CMD_DATA_MASK		GENMASK(15, 0)

/* LPORT_MDIO_CFG: free_run[13] suppress_preamble[12] divider[11:4] clause[0] */
#define MDIO_CFG_FREE_RUN		BIT(13)
#define MDIO_CFG_SUPPRESS_PREAMBLE	BIT(12)
#define MDIO_CFG_DIV_MASK		GENMASK(11, 4)
#define MDIO_CFG_CLAUSE			BIT(0)

#define BCM6858_MDIO_CLK_DIVIDER	12u	/* 250 MHz ref / 2 / (12+1) = 9.6 MHz */
#define BCM6858_MDIO_POLLS		2000	/* 2000 * 10 us = 20 ms */
#define BCM6858_MDIO_POLL_US		10
#define BCM6858_PHY_ID			2	/* LAN1 EGPHY: addr 0xae025381 */
#define BCM6858_PHY_POLL_MS		500
#define BCM6858_PHY_POLL_COUNT		60	/* ~30 s */

/* XRDP window offsets (base 0x82000000, size 0xe51000). */
#define XRDP_OFF_QM			0x100000
#define XRDP_OFF_CNTXT_CORE0		0x218000
#define XRDP_OFF_RNR_REGS		0x280000
#define XRDP_OFF_RNR_QUAD_REGS		0x288000	/* 0x82288000 + quad*0x100000 */
#define XRDP_OFF_MEM0			0x200000	/* 0x82200000 Core0 RNR_MEM */
#define XRDP_OFF_UBUS_SLV		0xd2a000	/* 0x82d2a000 */
#define XRDP_OFF_UBUS_MSTR0		0xd28000	/* 0x82d28000 */
#define XRDP_OFF_UBUS_MSTR1		0xd29000	/* 0x82d29000 */
#define XRDP_OFF_ITR			0xd2a08c	/* UBUS_SLV + 0x8c */
#define XRDP_OFF_SBPM_REGS		0xd2c000	/* 0x82d2c000 */
#define XRDP_OFF_DSPTCHR		0xd20000	/* 0x82d20000 */
#define XRDP_OFF_PSRAM_CLKGATE		0x68000c	/* 0x8268000c */
#define XRDP_OFF_FPM			0xa00000

/* UBUS_SLV / UBUS_MSTR registers (Ubus_slv / Ubus_mstr AG). */
#define UBUS_SLV_VPB_BASE		0x82d00000u
#define UBUS_SLV_VPB_MASK		0xffe00000u
#define UBUS_SLV_APB_BASE		0x82e00000u
#define UBUS_SLV_APB_MASK		0xffe00000u
#define UBUS_MSTR_HYST_DEFAULT		0x00020002u	/* cmd_space=2, data_space=2 */

/* UBUS master port nodes (RDPA Runner RQ0..RQ3 outbound DMA ports). */
#define UBUS_MST_RQ0_PHYS		0x83480000u
#define UBUS_MST_NODE_STRIDE		0x8000u
#define UBUS_MST_TOKEN_OFF		0x400u
#define UBUS_MST_RTE_OFF		0x200u
#define UBUS_MST_DECODE_OFF		0x610u
#define UBUS_MST_DECODE_STRIDE		12u
#define UBUS_DECODE_ENABLE_ADDR_ONLY	0x00020000u
#define UBUS_DECODE_CACHE_BITS		0x00080000u
#define UBUS_DECODE_PID_B53		2u
#define UBUS_DECODE_ATTR(sz, pid, cache) \
	(UBUS_DECODE_ENABLE_ADDR_ONLY | (((sz) & 0x1fu) << 8) | (pid) | \
	 ((cache) ? UBUS_DECODE_CACHE_BITS : 0u))
/* DDR 0..1 GiB coherent via B53; FPM pool non-coherent.
 * The FPM pool base/size come from DT reserved-memory/dt_reserved_fpm_pool:
 * the DTS carries the vendor placeholder 0x1e000000 + 32 MiB, but CFE patches
 * it at boot to the real pool (0x38000000, 128 MiB in the m9n boot log).
 */
#define UBUS_DDR_WIN_ATTR		UBUS_DECODE_ATTR(30, UBUS_DECODE_PID_B53, 1)
static u64 bcm6858_fpm_phys = 0x38000000ULL;
static u64 bcm6858_fpm_size = 128ULL << 20;

static inline u32 bcm6858_ubus_fpm_win_shifted(void)
{
	return (u32)(bcm6858_fpm_phys >> 8);
}

static inline u32 bcm6858_ubus_fpm_win_attr(void)
{
	return UBUS_DECODE_ATTR(fls64(bcm6858_fpm_size) - 1,
				UBUS_DECODE_PID_B53, 0);
}
#define UBUS_FPM_WIN_SHIFTED		bcm6858_ubus_fpm_win_shifted()
#define UBUS_FPM_WIN_ATTR		bcm6858_ubus_fpm_win_attr()

/* RNR_QUAD per-quadric registers (0x82288000 + quad*0x100000). */
#define RNR_QUAD_EXT_FLOWCTRL_TOKEN	0x800u
#define RNR_QUAD_TOKEN_SLV_IDX		0x14u
#define RNR_QUAD_UBUS_DECODE_OFF	0xa40u

/* S2-6a host<->RNR shared-memory closed loop (docs/plans/M9-stage2-rnr-hb.S). */
#define HB_OFF_MAGIC1			0x100
#define HB_OFF_MAGIC2			0x104
#define HB_OFF_IRQVAL			0x108
#define HB_OFF_A			0x120
#define HB_OFF_B			0x124
#define HB_OFF_LEN			0x128
#define HB_OFF_BN			0x12c
#define HB_OFF_SUM			0x130
#define HB_OFF_DONE			0x134
#define HB_OFF_XOR			0x138
#define HB_OFF_W0			0x140
#define HB_OFF_W1			0x144
#define HB_OFF_W2			0x148
#define HB_OFF_W3			0x14c
#define HB_OFF_HB			0x150
/* m9m: dma_rd probe results written by the RNR microcode. */
#define HB_OFF_RD_VPB_MASK		0x178
#define HB_OFF_RD_VPB_BASE		0x17c
#define HB_OFF_RD_MSTR0_EN		0x180
#define HB_OFF_RD_GLOBAL_CTRL		0x184

/* RNR geometry (16 cores = 4 quads x 4 cores). */
#define RNR_QUAD_STRIDE			0x100000
#define RNR_CORE_REGS_STRIDE		0x1000
#define RNR_CORE_MEM_STRIDE		0x20000
#define RNR_INST_OFFSET			0x10000
#define RNR_CNTXT_OFFSET		0x18000
#define RNR_MEM_SIZE			0x4000
#define RNR_INST_WORDS			8192
#define RNR_CNTXT_SIZE			0x800
#define RNR_NOP_OPCODE			0xfc000000u

/* RNR_REGS offsets (per core). */
#define RNR_REG_GLOBAL_CTRL		0x00
#define RNR_REG_CPU_WAKEUP		0x04
#define RNR_REG_INT_CTRL		0x08
#define RNR_REG_INT_MASK		0x0c
#define RNR_REG_GEN_CFG			0x30
#define RNR_REG_PC_STS			0x5c
#define RNR_REG_PROFILING_STS		0xb0

/* RNR_QUAD offsets (per quad). */
#define RNR_QUAD_POWRSAVE		0x570

/* PROC_MON / PMBM direct BPCM access (BCM6858 map). */
#define BCM6858_PROC_MON_PHYS		0x80280000u
#define BCM6858_PROC_MON_SIZE		0x200u
#define BCM6858_PMBM_OFFSET		0xc0u
#define BCM6858_PMBM_STRIDE		0x20u
#define PMBM_CTRL_START			BIT(31)
#define PMBM_CTRL_TIMEOUT		BIT(30)
#define PMBM_CTRL_SLAVE_ERR		BIT(29)
#define PMBM_CTRL_WRITE			BIT(20)
#define PMBM_WR_DATA			0x4
#define PMBM_RD_DATA			0xc

/* BPCM register layout (shared/pmc/impl1/bpcm.h). */
#define BPCM_REG_CAPABILITIES		1u
#define BPCM_REG_SR_CONTROL		10u
#define BPCM_REG_ZONE(i)		(16u + (i) * 4u)
#define BPCM_ZONE_DPG_CTL_EN		BIT(8)
#define BPCM_ZONE_PWR_DN_REQ		BIT(9)
#define BPCM_ZONE_PWR_UP_REQ		BIT(10)
#define BPCM_ZONE_MEM_PWR_CTL_EN	BIT(11)
#define BPCM_ZONE_BLK_RESET_ASSERT	BIT(12)
#define BPCM_ZONE_PWR_OFF_STATE		BIT(25)
#define BPCM_ZONE_PWR_ON_STATE		BIT(26)
#define BPCM_ZONE_RESET_STATE		BIT(31)

/* Optional MAC override for Stage 2; recorded only in this stage. */
static char *xrdp_mac;
module_param(xrdp_mac, charp, 0444);
MODULE_PARM_DESC(xrdp_mac, "Fixed MAC address (xx:xx:xx:xx:xx:xx), not applied in Stage 1");

static int stage2;
module_param(stage2, int, 0444);
MODULE_PARM_DESC(stage2, "0=Stage1.5 read-only only (default); 1=run Stage2 BPCM/clock/RNR Core0 NOP test; 2=also run S2-3 probe microcode");

static int stage3;
module_param(stage3, int, 0444);
MODULE_PARM_DESC(stage3,
		 "Stage3A: QM g4/g5 + DS q161 + BBH_TX DDRTM + LPORT/XLMAC1 + ARP TX on LAN1");
static int stage3_arp = 8;
module_param(stage3_arp, int, 0444);
MODULE_PARM_DESC(stage3_arp, "Stage3A: number of ARP request frames sent on LAN1");
static int stage3_arp_ms = 1000;
module_param(stage3_arp_ms, int, 0444);
MODULE_PARM_DESC(stage3_arp_ms, "Stage3A: ARP request interval in ms");
static int stage3_tbl;
module_param(stage3_tbl, int, 0444);
MODULE_PARM_DESC(stage3_tbl,
		 "Stage3A: 1=overwrite CFE DS tables + QM g4/g5; 0=keep CFE state (default)");
static int stage3_reloc = 1;
module_param(stage3_reloc, int, 0444);
MODULE_PARM_DESC(stage3_reloc,
		 "Stage3A: 1=relocate FPM/DDR bases to reserved fpm_pool (default 1)");
/*
 * m9w27/m9w28: multiport (LAN1/2/3) parameters.
 * lan_ports is a bitmask over the logical ports: bit1=LAN1, bit2=LAN2,
 * bit3=LAN3.  m9w28 defaults to 0xe (LAN1/2/3 -> eth0/eth1/eth2); 0x2
 * keeps the single netdev (eth0) behaviour.  tx_lport is the legacy
 * single-port TX lport and is ignored when more than one port is enabled.
 */
static int lan_ports = 0xe;
module_param(lan_ports, int, 0444);
MODULE_PARM_DESC(lan_ports,
		 "LAN port bitmask (bit1=LAN1, bit2=LAN2, bit3=LAN3; default 0xe; 0x2=single eth0)");
static int tx_lport = 1;
module_param(tx_lport, int, 0444);
MODULE_PARM_DESC(tx_lport,
		 "legacy single-port tx lport (1..3; ignored when >1 LAN port enabled)");

/*
 * m9w25: RX poll batching limits.  rx_hold[] holds freed RX host-buffer slots
 * waiting for a free feed-ring entry (fnum is 512 on this board); the old
 * 16-entry array silently dropped buffers when the feed ring was full, which
 * leaked feed slots.  rx_poll_work loops with these budgets and reschedules
 * itself immediately while ring0 still has descriptors.
 */
#define BCM6858_RX_HOLD_MAX	512
#define BCM6858_RX_POLL_CAP	256	/* descriptors per rx_consume() call */
#define BCM6858_RX_POLL_BUDGET	1024	/* descriptors per poll work run */
#define BCM6858_RX_POLL_MS	4	/* max wall time per poll work run */

/* m9w33a: read-only TX monitor ring (txmon / txmonlog) */
#define BCM6858_TXMON_RING	128
#define BCM6858_TXMON_LINE	384

struct bcm6858_xrdp {
	struct device *dev;
	void __iomem *procmon;
	void __iomem *xrdp;
	void __iomem *bbh_tx;
	void __iomem *bbh_tx_all;
	void __iomem *bbh_rx;
	void __iomem *sbpm_buf;
	void __iomem *lport;
	void __iomem *lport_mdio;
	void __iomem *gpio;

	void __iomem *mdio_cmd;
	void __iomem *mdio_cfg;
	struct mutex mdio_lock;
	struct mii_bus *mii_bus;
	bool phy_present;

	struct delayed_work link_work;
	unsigned int link_polls;
	int last_link[4];	/* m9w27: per logical port (index 1..3) */
	struct phy_device *phydev[4];	/* m9w28: per logical port PHY */
	struct delayed_work arp_work;
	unsigned int arp_left;
	unsigned int arp_seq;
	u8 st3_mac[6];
	struct delayed_work rx_probe_work;
	unsigned int rx_ticks_left;
	struct dentry *rx_dbg;
	void __iomem *rdd;
	struct net_device *netdev;		/* m9w28: primary netdev (eth0) */
	struct net_device *ndev_by_lport[4];	/* m9w28: netdev per lport 1..3 */
	u8 primary_lport;
	struct delayed_work rx_poll_work;
	struct delayed_work ka_work;
	unsigned long ka_sent;
	unsigned long ka_bad;
	/* m9w10: fast wedge watchdog (ka_work samples DQM push/pop) */
	u32 kaw_push;
	u32 kaw_pop;
	unsigned int kaw_stall;
	unsigned long kaw_wedges;
	bool kaw_frozen;
	/* m9w11: core0 fix-1 (EN=0->EN=1 + wake) attempts */
	unsigned int kaw_fix1;
	/* m9w12: core0 boot snapshot (CNTXT + DS_TM tables) for restore */
	bool c0snap_valid;
	u32 snap_cntxt[6][9];	/* threads 1,2,4,5,7,10: r8..r16 (host order) */
	u32 snap_mem[160];	/* raw words of bcm6858_snap_regions[] */
	unsigned long kaw_restores;
	/* m9w13: Top1a/Top1b recovery experiments */
	unsigned int w13_t1a;
	unsigned int w13_t1b;
	unsigned int w13_recov;
	spinlock_t tx_lock;
	unsigned int tx_next_slot;
	u8 *tx_buf[8];		/* m9w9: CFE-style per-slot DDR TX buffers */
	u64 tx_buf_pa[8];
	unsigned int rx_log;
	unsigned int tx_log;
	unsigned int rx_drained;
	/* m9w27: RX descriptor vport/lan/flow observation */
	unsigned long rxvp_logged;
	unsigned long rxvp_ok;
	unsigned long rxvp_unknown;
	unsigned long rxvp_drop;	/* m9w28: vp disabled/out of range */
	unsigned int rx_polls;
	unsigned int rx_events;
	unsigned int rx_errs;
	unsigned int rx_warns;
	u8 rx_hold[BCM6858_RX_HOLD_MAX][5];
	unsigned int rx_hold_n;
	unsigned int rx_hold_full;	/* m9w25: polls stopped with hold full */
	unsigned int tx_drop_log;
	bool stopping;
	/* m9w33a: read-only TX diagnostics (txdiag / txmon / txmonlog) */
	struct delayed_work txmon_work;
	unsigned int txmon_left;
	unsigned int txmon_interval_ms;
	u64 txmon_t0_ns;
	unsigned int txmon_samples;
	char *txmon_ring;
	unsigned int txmon_ring_wr;
	unsigned long tx_att_total;
	unsigned long tx_att_ok;
	unsigned long tx_att_fail;
	unsigned long tx_att_ser;
};

/*
 * Map a named DT memory resource with devm_ioremap().  We intentionally do
 * not use devm_ioremap_resource(): the BCM6858 windows overlap each other
 * (bbh-tx/bbh-rx/sbpm-buf live inside the 0x82000000 xrdp window), so
 * exclusive request_mem_region() calls would collide.
 */
static void __iomem *bcm6858_map_res(struct platform_device *pdev,
				     const char *name, bool required)
{
	struct resource *res;
	void __iomem *base;

	res = platform_get_resource_byname(pdev, IORESOURCE_MEM, name);
	if (!res) {
		if (required)
			dev_err(&pdev->dev, "missing DT memory resource '%s'\n",
				name);
		return required ? ERR_PTR(-ENODEV) : NULL;
	}

	base = devm_ioremap(&pdev->dev, res->start, resource_size(res));
	if (!base) {
		if (required)
			dev_err(&pdev->dev,
				"ioremap '%s' 0x%08llx+0x%llx failed\n", name,
				(unsigned long long)res->start,
				(unsigned long long)resource_size(res));
		else
			dev_warn(&pdev->dev,
				 "optional resource '%s' 0x%08llx+0x%llx not mapped\n",
				 name, (unsigned long long)res->start,
				 (unsigned long long)resource_size(res));
		return required ? ERR_PTR(-ENOMEM) : NULL;
	}
	return base;
}

/* ------------------------------------------------------------------------- */
/* LPORT MDIO C22 access (ported from port/drivers/lport/lport_mdio.c)       */
/* ------------------------------------------------------------------------- */

static void bcm6858_mdio_fail_clear_locked(struct bcm6858_xrdp *priv)
{
	u32 cmd = readl(priv->mdio_cmd);

	if (!(cmd & MDIO_CMD_FAIL))
		return;

	/*
	 * The fail bit is sticky (write-1-to-clear on 6858, see M8 #113).
	 * Write fail=1 with busy=0/op=0, preserving phy/reg/data fields.
	 */
	cmd &= ~(MDIO_CMD_START_BUSY | MDIO_CMD_OP_MASK | MDIO_CMD_FAIL);
	cmd |= MDIO_CMD_FAIL;
	writel(cmd, priv->mdio_cmd);
}

static int bcm6858_mdio_set_c22_locked(struct bcm6858_xrdp *priv)
{
	u32 cfg = readl(priv->mdio_cfg);

	/* MDIO_CLAUSE = 1 selects clause 22; keep divider/free-run/suppress. */
	if (!(cfg & MDIO_CFG_CLAUSE))
		writel(cfg | MDIO_CFG_CLAUSE, priv->mdio_cfg);
	return 0;
}

static int bcm6858_mdio_wait_locked(struct bcm6858_xrdp *priv, u32 *cmd_out)
{
	u32 cmd = 0;
	int i;

	for (i = 0; i < BCM6858_MDIO_POLLS; i++) {
		udelay(BCM6858_MDIO_POLL_US);
		cmd = readl(priv->mdio_cmd);
		if (!(cmd & MDIO_CMD_START_BUSY) || (cmd & MDIO_CMD_FAIL))
			break;
	}

	if (cmd_out)
		*cmd_out = cmd;

	if (cmd & MDIO_CMD_START_BUSY)
		return -ETIMEDOUT;
	if (cmd & MDIO_CMD_FAIL)
		return -EIO;
	return 0;
}

static int bcm6858_mdio_c22_read_locked(struct bcm6858_xrdp *priv,
					int addr, int reg, u16 *val)
{
	u32 cmd, arg;
	int ret;

	cmd = readl(priv->mdio_cmd);
	if (cmd & MDIO_CMD_START_BUSY)
		return -EBUSY;

	bcm6858_mdio_fail_clear_locked(priv);
	bcm6858_mdio_set_c22_locked(priv);

	arg = (MDIO_CMD_OP_C22_RD << 26) |
	      ((addr & MDIO_CMD_ADDR_MASK) << MDIO_CMD_PHY_SHIFT) |
	      ((reg & MDIO_CMD_ADDR_MASK) << MDIO_CMD_REG_SHIFT);
	writel(arg | MDIO_CMD_START_BUSY, priv->mdio_cmd);

	ret = bcm6858_mdio_wait_locked(priv, &cmd);
	if (ret)
		return ret;
	if (val)
		*val = cmd & MDIO_CMD_DATA_MASK;
	return 0;
}

static int bcm6858_mdio_c22_write_locked(struct bcm6858_xrdp *priv,
					 int addr, int reg, u16 val)
{
	u32 cmd, arg;
	int ret;

	cmd = readl(priv->mdio_cmd);
	if (cmd & MDIO_CMD_START_BUSY)
		return -EBUSY;

	bcm6858_mdio_fail_clear_locked(priv);
	bcm6858_mdio_set_c22_locked(priv);

	arg = (MDIO_CMD_OP_WRITE << 26) |
	      ((addr & MDIO_CMD_ADDR_MASK) << MDIO_CMD_PHY_SHIFT) |
	      ((reg & MDIO_CMD_ADDR_MASK) << MDIO_CMD_REG_SHIFT) |
	      (val & MDIO_CMD_DATA_MASK);

	/*
	 * CMD.DATA only latches while START_BUSY=0 (M8 #124): preload the
	 * write payload with busy=0, then arm the same frame with busy=1.
	 */
	writel(arg, priv->mdio_cmd);
	writel(arg | MDIO_CMD_START_BUSY, priv->mdio_cmd);

	ret = bcm6858_mdio_wait_locked(priv, &cmd);
	return ret;
}

static int bcm6858_mii_read(struct mii_bus *bus, int addr, int regnum)
{
	struct bcm6858_xrdp *priv = bus->priv;
	u16 val = 0;
	int ret;

	mutex_lock(&priv->mdio_lock);
	ret = bcm6858_mdio_c22_read_locked(priv, addr, regnum, &val);
	mutex_unlock(&priv->mdio_lock);

	return ret ? ret : val;
}

static int bcm6858_mii_write(struct mii_bus *bus, int addr, int regnum,
			     u16 val)
{
	struct bcm6858_xrdp *priv = bus->priv;
	int ret;

	mutex_lock(&priv->mdio_lock);
	ret = bcm6858_mdio_c22_write_locked(priv, addr, regnum, val);
	mutex_unlock(&priv->mdio_lock);

	return ret;
}

static void bcm6858_mdio_hw_init(struct bcm6858_xrdp *priv)
{
	struct device *dev = priv->dev;
	u32 cmd, cfg, cfg_new, cfg_rb, ctrl_rb;

	mutex_lock(&priv->mdio_lock);
	/*
	 * LPORT_CTRL (0x8013c000) lives at lport + 0x4000.  Restore the
	 * CFE-programmed value (P4_MODE | GPORT_SEL_4 = 0x00000210) if a
	 * previous build clobbered it through the wrong MDIO base.
	 */
	ctrl_rb = readl(priv->lport + LPORT_CTRL_OFFSET);
	if (ctrl_rb != LPORT_CNTRL_CFE_VALUE) {
		writel(LPORT_CNTRL_CFE_VALUE, priv->lport + LPORT_CTRL_OFFSET);
		ctrl_rb = readl(priv->lport + LPORT_CTRL_OFFSET);
	}
	cmd = readl(priv->mdio_cmd);
	cfg = readl(priv->mdio_cfg);

	cfg_new = (cfg & ~(MDIO_CFG_FREE_RUN | MDIO_CFG_DIV_MASK)) |
		  MDIO_CFG_FREE_RUN |
		  (BCM6858_MDIO_CLK_DIVIDER << 4);
	writel(cfg_new, priv->mdio_cfg);
	cfg_rb = readl(priv->mdio_cfg);
	mutex_unlock(&priv->mdio_lock);

	dev_info(dev,
		 "LPORT_MDIO@0x8013d400: CMD=0x%08x CFG_in=0x%08x wrote=0x%08x CFG_rb=0x%08x (%s) LPORT_CNTRL=0x%08x\n",
		 cmd, cfg, cfg_new, cfg_rb,
		 (cfg_rb & (MDIO_CFG_FREE_RUN | MDIO_CFG_DIV_MASK)) ==
		 (MDIO_CFG_FREE_RUN | (BCM6858_MDIO_CLK_DIVIDER << 4)) ?
		 "writable" : "NOT writable (wrong base or block unclocked?)",
		 ctrl_rb);
}

static void bcm6858_mdio_scan(struct bcm6858_xrdp *priv)
{
	static const u8 regs[] = { 0, 1, 2, 3, 9 };
	int addr;

	for (addr = 1; addr <= 8; addr++) {
		char buf[128];
		unsigned int pos = 0;
		unsigned int i;
		bool has_id = false;

		mutex_lock(&priv->mdio_lock);
		for (i = 0; i < ARRAY_SIZE(regs); i++) {
			u16 val = 0;
			int ret;

			ret = bcm6858_mdio_c22_read_locked(priv, addr,
							   regs[i], &val);
			if (ret) {
				pos += scnprintf(buf + pos, sizeof(buf) - pos,
						 " reg%u=ERR(%d)", regs[i], ret);
				continue;
			}
			pos += scnprintf(buf + pos, sizeof(buf) - pos,
					 " reg%u=0x%04x", regs[i], val);
			if (regs[i] == 2 && val != 0x0000 && val != 0xffff)
				has_id = true;
		}
		mutex_unlock(&priv->mdio_lock);

		dev_info(priv->dev, "MDIO scan addr %d:%s%s\n", addr, buf,
			 has_id ? "" : " (no phy id)");
	}
}

static int bcm6858_mdio_register(struct bcm6858_xrdp *priv)
{
	struct device *dev = priv->dev;
	struct device_node *mdio_np;
	struct mii_bus *bus;
	struct phy_device *phy;
	int ret;

	bus = devm_mdiobus_alloc(dev);
	if (!bus)
		return -ENOMEM;

	bus->name = "bcm6858-xrdp-lport-mdio";
	bus->read = bcm6858_mii_read;
	bus->write = bcm6858_mii_write;
	bus->priv = priv;
	bus->parent = dev;
	snprintf(bus->id, MII_BUS_ID_SIZE, "%s", dev_name(dev));

	mdio_np = of_get_child_by_name(dev->of_node, "mdio");
	if (mdio_np) {
		ret = devm_of_mdiobus_register(dev, bus, mdio_np);
		of_node_put(mdio_np);
	} else {
		dev_warn(dev, "no 'mdio' child node in DT; registering bare mii_bus\n");
		ret = devm_mdiobus_register(dev, bus);
	}
	if (ret) {
		dev_err(dev, "mdiobus register failed: %d\n", ret);
		return ret;
	}

	priv->mii_bus = bus;
	phy = mdiobus_get_phy(bus, BCM6858_PHY_ID);
	if (phy) {
		priv->phy_present = true;
		dev_info(dev,
			 "mii_bus '%s' registered; phy@2=%s phy_id=0x%08x state=%d (no phy_connect)\n",
			 bus->id, "registered", phy->phy_id, (int)phy->state);
	} else {
		dev_info(dev, "mii_bus '%s' registered; phy@2 not present\n",
			 bus->id);
	}
	return 0;
}

/*
 * m9w27: per-port table (LAN1/2/3).  port = LPORT/XLMAC index (1..3);
 * lport_idx = logical port used for MAC, TX first-level queue, RX flow:
 *   LAN1: XLMAC1, q161, flow 289, PHY addr 2, MAC 20:78:52:c9:7d:3c
 *   LAN2: XLMAC2, q162, flow 291, PHY addr 3, MAC 20:78:52:c9:7d:3d
 *   LAN3: XLMAC3, q163, flow 293, PHY addr 4, MAC 20:78:52:c9:7d:3e
 */
struct bcm6858_mp_port {
	u8 port;
	u8 lport_idx;
	u8 bbh_tx_inst;
	u8 first_q;
	u16 flow;
	u8 phy_addr;
};

static const struct bcm6858_mp_port bcm6858_mp_ports[] = {
	{ 1, 1, 1, 161, 289, 2 },
	{ 2, 2, 2, 162, 291, 3 },
	{ 3, 3, 3, 163, 293, 4 },
};

static const u8 bcm6858_mp_mac_base[6] = { 0x20, 0x78, 0x52, 0xc9, 0x7d, 0x3c };

static const struct bcm6858_mp_port *bcm6858_mp_port_get(unsigned int lport)
{
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(bcm6858_mp_ports); i++)
		if (bcm6858_mp_ports[i].lport_idx == lport)
			return &bcm6858_mp_ports[i];
	return NULL;
}

static unsigned int bcm6858_mp_mask(void)
{
	unsigned int m = (unsigned int)lan_ports & 0xe;

	return m ? m : 2u;
}

static unsigned int bcm6858_mp_first_lport(void)
{
	unsigned int lp;

	for (lp = 1; lp <= 3; lp++)
		if (lan_ports & BIT(lp))
			return lp;
	return 1u;
}

static unsigned int bcm6858_mp_txlport(void)
{
	/* m9w28: with more than one LAN port enabled, tx_lport is ignored.
	 * Per-netdev TX follows the netdev's lport; internal TX (keepalive)
	 * uses the first enabled port. */
	if (lan_ports & (lan_ports - 1))
		return bcm6858_mp_first_lport();
	if (tx_lport >= 1 && tx_lport <= 3 && (lan_ports & BIT(tx_lport)))
		return (unsigned int)tx_lport;
	return bcm6858_mp_first_lport();
}

/* m9w28: true when at least one of the port netdevs is administratively up. */
static bool bcm6858_net_running_any(struct bcm6858_xrdp *priv)
{
	unsigned int lp;

	for (lp = 1; lp <= 3; lp++) {
		struct net_device *n = priv->ndev_by_lport[lp];

		if (n && netif_running(n))
			return true;
	}
	return false;
}

static void bcm6858_mp_mac(u8 *out, unsigned int lport)
{
	memcpy(out, bcm6858_mp_mac_base, 6);
	out[5] = (u8)(out[5] + (lport - 1u));
}

/* ------------------------------------------------------------------------- */
/* Async PHY link watcher (mirrors M8 p153 watcher, read-only)               */
/* ------------------------------------------------------------------------- */

static const char *bcm6858_reg_str(char *buf, size_t len, int val)
{
	if (val < 0)
		return "ERR";
	snprintf(buf, len, "0x%04x", val);
	return buf;
}

static const char *bcm6858_speed_str(int bmcr, int stat1000)
{
	if (stat1000 >= 0 && (stat1000 & (LPA_1000FULL | LPA_1000HALF)))
		return (stat1000 & LPA_1000FULL) ? "1000/full" : "1000/half";
	if (bmcr < 0)
		return "unknown";
	if (bmcr & BMCR_SPEED100)
		return (bmcr & BMCR_FULLDPLX) ? "100/full" : "100/half";
	return (bmcr & BMCR_FULLDPLX) ? "10/full" : "10/half";
}

static void bcm6858_link_work_fn(struct work_struct *work)
{
	struct bcm6858_xrdp *priv = container_of(to_delayed_work(work),
						 struct bcm6858_xrdp,
						 link_work);
	struct device *dev = priv->dev;
	unsigned int elapsed, i;
	char b1[8], b2[8], b3[8];

	if (priv->stopping)
		return;

	priv->link_polls++;
	elapsed = (priv->link_polls - 1) * BCM6858_PHY_POLL_MS;

	/* m9w28: poll every LAN PHY enabled in lan_ports (PHY2/3/4) and drive
	 * each port netdev's carrier from the real PHY link state. */
	for (i = 0; i < ARRAY_SIZE(bcm6858_mp_ports); i++) {
		const struct bcm6858_mp_port *mp = &bcm6858_mp_ports[i];
		struct net_device *ndev = priv->ndev_by_lport[mp->lport_idx];
		struct phy_device *phyd = priv->phydev[mp->lport_idx];
		int bmsr, bmsr2, bmcr, stat1000, link;
		bool changed;
		int *last;

		if (!(lan_ports & BIT(mp->lport_idx)))
			continue;
		if (!phyd && priv->mii_bus) {
			phyd = mdiobus_get_phy(priv->mii_bus, mp->phy_addr);
			priv->phydev[mp->lport_idx] = phyd;
		}
		last = &priv->last_link[mp->lport_idx];
		/* BMSR link status latches low: read twice. */
		bmsr = phyd ? phy_read(phyd, MII_BMSR) :
			mdiobus_read(priv->mii_bus, mp->phy_addr, MII_BMSR);
		bmsr2 = phyd ? phy_read(phyd, MII_BMSR) :
			mdiobus_read(priv->mii_bus, mp->phy_addr, MII_BMSR);
		bmcr = phyd ? phy_read(phyd, MII_BMCR) :
			mdiobus_read(priv->mii_bus, mp->phy_addr, MII_BMCR);
		stat1000 = phyd ? phy_read(phyd, MII_STAT1000) :
			mdiobus_read(priv->mii_bus, mp->phy_addr,
				     MII_STAT1000);
		if (bmsr2 >= 0)
			bmsr = bmsr2;

		link = (bmsr >= 0) && (bmsr & BMSR_LSTATUS);
		changed = (priv->link_polls == 1) || (link != *last);

		if (ndev) {
			if (link && !netif_carrier_ok(ndev))
				netif_carrier_on(ndev);
			else if (!link && netif_carrier_ok(ndev))
				netif_carrier_off(ndev);
		}

		if (priv->link_polls == 1 || changed ||
		    priv->link_polls == BCM6858_PHY_POLL_COUNT) {
			dev_info(dev,
				 "PHY%d poll #%u t=%ums: bmsr=%s bmcr=%s stat1000=%s link=%d%s%s speed=%s dev=%s phydev=%s carrier=%d\n",
				 mp->phy_addr, priv->link_polls, elapsed,
				 bcm6858_reg_str(b1, sizeof(b1), bmsr),
				 bcm6858_reg_str(b2, sizeof(b2), bmcr),
				 bcm6858_reg_str(b3, sizeof(b3), stat1000),
				 link,
				 (bmsr >= 0 && (bmsr & BMSR_ANEGCOMPLETE)) ?
					" aneg-done" : "",
				 (priv->link_polls != 1 && link != *last) ?
					" *change*" : "",
				 link ? bcm6858_speed_str(bmcr, stat1000) : "-",
				 ndev ? ndev->name : "-",
				 phyd ? "bound" : "none",
				 ndev ? (netif_carrier_ok(ndev) ? 1 : 0) : 0);
		}
		*last = link;
	}

	/* m9w28: keep polling while a netdev is up so carrier tracks link
	 * changes beyond the boot window (30 s). */
	if ((priv->link_polls < BCM6858_PHY_POLL_COUNT ||
	     bcm6858_net_running_any(priv)) && !priv->stopping)
		schedule_delayed_work(&priv->link_work,
				      msecs_to_jiffies(BCM6858_PHY_POLL_MS));
}

/* ------------------------------------------------------------------------- */
/* Read-only hardware snapshot                                                */
/* ------------------------------------------------------------------------- */

static void bcm6858_snap_words(struct device *dev, const char *tag,
			       void __iomem *base, unsigned int start,
			       unsigned int end, unsigned int per_line)
{
	unsigned int off;

	dev_info(dev, "SNAP %s+0x%03x..0x%03x\n", tag, start, end);
	for (off = start; off <= end; off += per_line * 4) {
		char line[128];
		unsigned int n = 0;
		unsigned int i;

		line[0] = '\0';
		for (i = 0; i < per_line && off + i * 4 <= end; i++) {
			u32 v = readl(base + off + i * 4);

			n += scnprintf(line + n, sizeof(line) - n,
				       " %08x", v);
		}
		dev_info(dev, "SNAP %s+0x%03x:%s\n", tag, off, line);
	}
}

static void bcm6858_snapshot(struct bcm6858_xrdp *priv)
{
	struct device *dev = priv->dev;
	unsigned int t;

	dev_info(dev, "SNAP begin (read-only)\n");

	/* BBH_TX core0: 0x0-0x60, +0x400-0x50c, +0x600-0x618, gates, dbg */
	bcm6858_snap_words(dev, "BBH_TX", priv->bbh_tx, 0x000, 0x060, 8);
	bcm6858_snap_words(dev, "BBH_TX", priv->bbh_tx, 0x400, 0x50c, 8);
	bcm6858_snap_words(dev, "BBH_TX", priv->bbh_tx, 0x600, 0x618, 8);
	bcm6858_snap_words(dev, "BBH_TX_GATE", priv->bbh_tx, 0x078, 0x078, 8);
	bcm6858_snap_words(dev, "BBH_TX_GATE", priv->bbh_tx, 0x0b8, 0x0b8, 8);
	bcm6858_snap_words(dev, "BBH_TX_DBG", priv->bbh_tx, 0x700, 0x728, 8);

	/* BBH_RX core0: 0x0-0x60 and +0x64-0x78 */
	bcm6858_snap_words(dev, "BBH_RX", priv->bbh_rx, 0x000, 0x060, 8);
	bcm6858_snap_words(dev, "BBH_RX", priv->bbh_rx, 0x064, 0x078, 8);

	/* RNR_REGS @ 0x82280000 (xrdp + 0x280000), 0x0-0xc8 */
	bcm6858_snap_words(dev, "RNR_REGS", priv->xrdp + XRDP_OFF_RNR_REGS,
			   0x000, 0x0c8, 8);

	/* Core0 CNTXT @ 0x82218000 (xrdp + 0x218000): 4 threads x 0x80, 8 words */
	for (t = 0; t < 4; t++)
		bcm6858_snap_words(dev, "CNTXT_CORE0_T",
				   priv->xrdp + XRDP_OFF_CNTXT_CORE0,
				   t * 0x80, t * 0x80 + 0x1c, 8);

	/* SBPM @ 0x82d2c000 (xrdp + 0xd2c000), 0x0-0x40 */
	bcm6858_snap_words(dev, "SBPM", priv->xrdp + XRDP_OFF_SBPM_REGS,
			   0x000, 0x040, 8);

	/* UBUS_SLV @ 0x82d2a000: ISR/ISM/IER/ITR at +0x80..+0x8c */
	bcm6858_snap_words(dev, "UBUS_SLV", priv->xrdp + XRDP_OFF_UBUS_SLV,
			   0x080, 0x08c, 4);

	/* Optional small QM @ 0x82100000 and FPM @ 0x82a00000 dumps */
	bcm6858_snap_words(dev, "QM", priv->xrdp + XRDP_OFF_QM,
			   0x000, 0x01c, 8);
	bcm6858_snap_words(dev, "FPM", priv->xrdp + XRDP_OFF_FPM,
			   0x000, 0x01c, 8);

	dev_info(dev, "SNAP end\n");
}

/* ------------------------------------------------------------------------- */
/* Stage 1.5: read-only extensions                                            */
/* ------------------------------------------------------------------------- */

static const u16 bcm6858_bpcm_devs[] = {
	0x10c,	/* PMB_ADDR_XRDP */
	0x10d,	/* PMB_ADDR_XRDP_QM */
	0x10e,	/* PMB_ADDR_XRDP_RC_QUAD0 */
	0x10f,	/* PMB_ADDR_XRDP_RC_QUAD1 */
	0x110,	/* PMB_ADDR_XRDP_RC_QUAD2 */
	0x111,	/* PMB_ADDR_XRDP_RC_QUAD3 */
};

static const char * const bcm6858_bpcm_names[] = {
	"XRDP", "XRDP_QM", "RC_QUAD0", "RC_QUAD1", "RC_QUAD2", "RC_QUAD3",
};

static u32 bcm6858_be32_read(const void __iomem *addr)
{
	return be32_to_cpu((__force __be32)readl_relaxed(addr));
}

static void bcm6858_be32_write(u32 val, void __iomem *addr)
{
	writel_relaxed((__force u32)cpu_to_be32(val), addr);
}

/* Direct PMB access via PROCMON->PMBM[bus] (pmc_direct_access_pmc1.h). */
static int bcm6858_bpcm_xfer(struct bcm6858_xrdp *priv, u16 dev, u32 off,
			     u32 *val, bool write)
{
	unsigned int bus = (dev >> 8) & 0x3u;
	void __iomem *pmbm;
	u32 ctrl;
	unsigned int i, attempt;

	if (!priv->procmon)
		return -ENODEV;
	if (bus >= 2)
		return -EINVAL;
	pmbm = priv->procmon + BCM6858_PMBM_OFFSET + bus * BCM6858_PMBM_STRIDE;
	/*
	 * m9z7: PMBM can still be busy (START set) when probe runs while
	 * CFE/runner traffic left a transaction in flight, and a single
	 * PMB slave error is transient.  Wait for completion and retry
	 * instead of failing immediately (a transient -EBUSY previously
	 * marked quad0 "not ready" and skipped its DDR/UBUS setup).
	 */
	for (attempt = 0; attempt < 3; attempt++) {
		for (i = 0; i < 2000; i++) {
			if (!(readl(pmbm) & PMBM_CTRL_START))
				break;
			udelay(2);
		}
		if (readl(pmbm) & PMBM_CTRL_START)
			return -EBUSY;
		if (write)
			writel(*val, pmbm + PMBM_WR_DATA);
		ctrl = PMBM_CTRL_START | ((dev & 0xffu) << 12) |
		       (off & 0xfffu);
		if (write)
			ctrl |= PMBM_CTRL_WRITE;
		writel(ctrl, pmbm);
		for (i = 0; i < 10000; i++) {
			ctrl = readl(pmbm);
			if (!(ctrl & PMBM_CTRL_START))
				break;
			udelay(1);
		}
		if (ctrl & PMBM_CTRL_START)
			return -ETIMEDOUT;
		if (!(ctrl & (PMBM_CTRL_TIMEOUT | PMBM_CTRL_SLAVE_ERR))) {
			if (!write)
				*val = readl(pmbm + PMBM_RD_DATA);
			return 0;
		}
		udelay(50);
	}
	return -EIO;
}

static void bcm6858_bpcm_dump(struct bcm6858_xrdp *priv)
{
	struct device *dev = priv->dev;
	unsigned int i;

	if (!priv->procmon) {
		dev_warn(dev, "BPCM: PROC_MON not mapped, skipping\n");
		return;
	}
	dev_info(dev, "Stage1.5 BPCM dump (PROCMON=0x80280000 PMBM[0]@+0xc0)\n");
	for (i = 0; i < ARRAY_SIZE(bcm6858_bpcm_devs); i++) {
		u16 d = bcm6858_bpcm_devs[i];
		u32 cap = 0, sr = 0, zone;
		int rc, z, nz, n = 0;
		char buf[448];

		rc = bcm6858_bpcm_xfer(priv, d, BPCM_REG_CAPABILITIES, &cap,
				       false);
		if (rc) {
			dev_info(dev, "BPCM %s dev=0x%03x caps read failed rc=%d\n",
				 bcm6858_bpcm_names[i], d, rc);
			continue;
		}
		rc = bcm6858_bpcm_xfer(priv, d, BPCM_REG_SR_CONTROL, &sr, false);
		if (rc)
			sr = 0xdead0000u | (u32)rc;
		nz = cap & 0xff;
		if (nz < 1 || nz > 16)
			nz = 1;
		buf[0] = '\0';
		for (z = 0; z < nz; z++) {
			rc = bcm6858_bpcm_xfer(priv, d, BPCM_REG_ZONE(z), &zone,
					       false);
			if (rc) {
				n += scnprintf(buf + n, sizeof(buf) - n,
					       " z%d=ERR(%d)", z, rc);
				continue;
			}
			n += scnprintf(buf + n, sizeof(buf) - n,
				       " z%d=0x%08x[%s%s]", z, zone,
				       (zone & BPCM_ZONE_PWR_ON_STATE) ? "ON" : "off",
				       (zone & BPCM_ZONE_PWR_OFF_STATE) ? ",OFF" : "");
		}
		dev_info(dev,
			 "BPCM %s dev=0x%03x caps=0x%08x nz=%d sr=0x%08x zones:%s\n",
			 bcm6858_bpcm_names[i], d, cap, nz, sr, buf);
	}
}

static void __iomem *bcm6858_rnr_reg_base(struct bcm6858_xrdp *priv,
					  unsigned int q, unsigned int core)
{
	return priv->xrdp + XRDP_OFF_RNR_REGS + q * RNR_QUAD_STRIDE +
	       core * RNR_CORE_REGS_STRIDE;
}

static void __iomem *bcm6858_rnr_mem_base(struct bcm6858_xrdp *priv,
					  unsigned int q, unsigned int core)
{
	return priv->xrdp + XRDP_OFF_MEM0 + q * RNR_QUAD_STRIDE +
	       core * RNR_CORE_MEM_STRIDE;
}

static void bcm6858_rnr_dump16(struct bcm6858_xrdp *priv)
{
	struct device *dev = priv->dev;
	bool quad_ok[4];
	unsigned int q, c;

	dev_info(dev, "Stage1.5 RNR16 probe: REGS=0x82280000+q*0x100000+c*0x1000\n");
	for (q = 0; q < 4; q++) {
		void __iomem *r = bcm6858_rnr_reg_base(priv, q, 0);
		u32 g = readl(r + RNR_REG_GLOBAL_CTRL);
		u32 w = readl(r + RNR_REG_CPU_WAKEUP);
		u32 p = readl(r + RNR_REG_PC_STS);

		quad_ok[q] = (g != 0xffffffffu && g != 0xdeadbeefu);
		dev_info(dev,
			 "RNR16 q%u probe base=0x%08x GCTRL=0x%08x EN=%u WAKE=0x%08x PC_STS=0x%08x -> %s\n",
			 q, 0x82280000u + q * RNR_QUAD_STRIDE, g, g & 1u, w, p,
			 quad_ok[q] ? "scan" : "SKIP(bad-pattern)");
	}
	if (!quad_ok[0]) {
		dev_warn(dev,
			 "RNR16: quad0 core0 read invalid pattern; skipping full scan\n");
		return;
	}
	for (q = 0; q < 4; q++) {
		if (!quad_ok[q]) {
			dev_info(dev, "RNR16 q%u skipped (core0 invalid)\n", q);
			continue;
		}
		for (c = 0; c < 4; c++) {
			void __iomem *r = bcm6858_rnr_reg_base(priv, q, c);
			u32 gctrl = readl(r + RNR_REG_GLOBAL_CTRL);
			u32 wake = readl(r + RNR_REG_CPU_WAKEUP);
			u32 ic = readl(r + RNR_REG_INT_CTRL);
			u32 im = readl(r + RNR_REG_INT_MASK);
			u32 gc = readl(r + RNR_REG_GEN_CFG);
			u32 pcs = readl(r + RNR_REG_PC_STS);
			u32 prof = readl(r + RNR_REG_PROFILING_STS);

			dev_info(dev,
				 "RNR16 q%uc%u GCTRL=0x%08x EN=%u WAKE=0x%08x INTC=0x%08x INTM=0x%08x GEN=0x%08x PC_STS=0x%08x PC=0x%x PCRET=0x%x PROF=0x%08x IDLE=%u THR=%u ACT=%u\n",
				 q, c, gctrl, gctrl & 1u, wake, ic, im, gc, pcs,
				 pcs & 0x1fffu, (pcs >> 16) & 0x1fffu, prof,
				 (prof >> 13) & 1u, (prof >> 14) & 0xfu,
				 (prof >> 18) & 1u);
		}
	}
}

static void bcm6858_ubus_dump(struct bcm6858_xrdp *priv)
{
	struct device *dev = priv->dev;
	void __iomem *u = priv->xrdp + XRDP_OFF_UBUS_SLV;
	u32 isr = readl(u + 0x80);
	u32 ism = readl(u + 0x84);
	u32 ier = readl(u + 0x88);
	u32 itr = readl(priv->xrdp + XRDP_OFF_ITR);

	dev_info(dev,
		 "Stage1.5 UBUS_SLV: ISR(+0x80)=0x%08x ISM(+0x84)=0x%08x IER(+0x88)=0x%08x ITR(+0x8c)=0x%08x\n",
		 isr, ism, ier, itr);
}

static void bcm6858_clkgate_dump(struct bcm6858_xrdp *priv)
{
	struct device *dev = priv->dev;
	u32 v;
	unsigned int q;

	v = readl(priv->bbh_rx + 0x78);
	dev_info(dev,
		 "Stage1.5 CLKGATE BBH_RX+0x78=0x%08x bypass=%u timer=0x%02x keepalive=%u\n",
		 v, v & 1u, (v >> 8) & 0xffu, (v >> 16) & 1u);
	v = readl(priv->bbh_tx + 0xb8);
	dev_info(dev,
		 "Stage1.5 CLKGATE BBH_TX+0xb8=0x%08x bypass=%u timer=0x%02x keepalive=%u\n",
		 v, v & 1u, (v >> 8) & 0xffu, (v >> 16) & 1u);
	v = readl(priv->xrdp + XRDP_OFF_QM + 0x500);
	dev_info(dev,
		 "Stage1.5 CLKGATE QM+0x500=0x%08x bypass=%u timer=0x%02x keepalive=%u\n",
		 v, v & 1u, (v >> 8) & 0xffu, (v >> 16) & 1u);
	v = readl(priv->xrdp + XRDP_OFF_DSPTCHR + 0x0c);
	dev_info(dev,
		 "Stage1.5 CLKGATE DSPTCHR+0x0c=0x%08x bypass=%u timer=0x%02x keepalive=%u\n",
		 v, v & 1u, (v >> 8) & 0xffu, (v >> 16) & 1u);
	v = readl(priv->xrdp + XRDP_OFF_PSRAM_CLKGATE);
	dev_info(dev,
		 "Stage1.5 CLKGATE PSRAM+0x8000c=0x%08x (read-only; bypass=%u timer=0x%02x keepalive=%u)\n",
		 v, v & 1u, (v >> 8) & 0xffu, (v >> 16) & 1u);

	for (q = 0; q < 4; q++) {
		void __iomem *qb = priv->xrdp + XRDP_OFF_RNR_QUAD_REGS +
				   q * RNR_QUAD_STRIDE;
		u32 p = readl(qb + RNR_QUAD_POWRSAVE);
		u32 r574 = readl(qb + 0x574);
		u32 r800 = readl(qb + 0x800);

		dev_info(dev,
			 "Stage1.5 RNR_QUAD%u+0x570=0x%08x time=0x%02x powersave=0x%x | +0x574=0x%08x +0x800=0x%08x\n",
			 q, p, p & 0xffu, (p >> 8) & 0xfu, r574, r800);
	}
}

static void bcm6858_fabric_dump(struct bcm6858_xrdp *priv)
{
	struct device *dev = priv->dev;
	void __iomem *sbpm = priv->xrdp + XRDP_OFF_SBPM_REGS;
	void __iomem *fpm = priv->xrdp + XRDP_OFF_FPM;
	void __iomem *qm = priv->xrdp + XRDP_OFF_QM;
	u32 v, cfg1, cfg2, cfg3, xon, intr_msk, intr_sts, stat2;

	v = readl(sbpm + 0x0);
	dev_info(dev,
		 "Stage1.5 SBPM INIT_FREE_LIST=0x%08x base=0x%x offset=0x%x BSY=%u RDY=%u\n",
		 v, v & 0x3fffu, (v >> 14) & 0x3fffu, (v >> 30) & 1u,
		 (v >> 31) & 1u);

	v = readl(fpm + 0x0);
	intr_msk = readl(fpm + 0x10);
	intr_sts = readl(fpm + 0x14);
	stat2 = readl(fpm + 0x54);
	cfg1 = readl(fpm + 0x40);
	cfg2 = readl(fpm + 0x44);
	cfg3 = readl(fpm + 0x48);
	xon = readl(fpm + 0xc0);
	dev_info(dev,
		 "Stage1.5 FPM_CTL=0x%08x POOL1_EN=%u INIT_MEM=%u INTR_MSK=0x%08x INTR_STS=0x%08x STAT2=0x%08x tokens=%u\n",
		 v, (v >> 16) & 1u, (v >> 4) & 1u, intr_msk, intr_sts, stat2,
		 stat2 & 0x3ffffu);
	dev_info(dev,
		 "Stage1.5 FPM POOL1_CFG1=0x%08x bufsize=%u CFG2=0x%08x CFG3=0x%08x XON_XOFF=0x%08x\n",
		 cfg1, (cfg1 >> 24) & 0x7u, cfg2, cfg3, xon);

	dev_info(dev,
		 "Stage1.5 QM ENABLE_CTRL=0x%08x FPM_CONTROL=0x%08x FPM_BASE_ADDR=0x%08x PDFIFO_PTR256=0x%08x\n",
		 readl(qm + 0x00), readl(qm + 0x0c), readl(qm + 0x30),
		 readl(qm + 0x6000 + 256 * 4));
}

static void bcm6858_bbh_decode(struct bcm6858_xrdp *priv)
{
	struct device *dev = priv->dev;
	void __iomem *tx = priv->bbh_tx;
	void __iomem *rx = priv->bbh_rx;
	u32 v;

	/* BBH_TX public config (0x0-0x48) */
	v = readl(tx + 0x00);
	dev_info(dev, "Stage1.5 BBH_TX DEC MACTYPE=0x%x\n", v & 0x7u);
	v = readl(tx + 0x04);
	dev_info(dev, "Stage1.5 BBH_TX DEC BBCFG_1: DMASRC=%u SDMASRC=%u SBPMSRC=%u\n",
		 v & 0x3fu, (v >> 8) & 0x3fu, (v >> 16) & 0x3fu);
	v = readl(tx + 0x08);
	dev_info(dev, "Stage1.5 BBH_TX DEC BBCFG_2: PDRNR0SRC=%u PDRNR1SRC=%u STSRNRSRC=%u\n",
		 v & 0x3fu, (v >> 8) & 0x3fu, (v >> 16) & 0x3fu);
	v = readl(tx + 0x0c);
	dev_info(dev, "Stage1.5 BBH_TX DEC DDRCFG: BUFSIZE=%u BYTERESULT=%u DDRTXOFFSET=0x%x HNSIZE0=%u\n",
		 v & 0x7u, (v >> 3) & 1u, (v >> 4) & 0x1ffu,
		 (v >> 16) & 0x7fu);
	v = readl(tx + 0x10);
	dev_info(dev, "Stage1.5 BBH_TX DEC RNRCFG_1: TCONTADDR=0x%x SKBADDR=0x%x\n",
		 v & 0xffffu, (v >> 16) & 0xffffu);
	v = readl(tx + 0x18);
	dev_info(dev, "Stage1.5 BBH_TX DEC RNRCFG_2: PTRADDR=0x%x TASK=%u\n",
		 v & 0xffffu, (v >> 16) & 0xfu);
	v = readl(tx + 0x20);
	dev_info(dev, "Stage1.5 BBH_TX DEC DMACFG: DESCBASE=0x%x DESCSIZE=%u MAXREQ=%u\n",
		 v & 0x3fu, (v >> 6) & 0x3fu, (v >> 16) & 0x3fu);
	dev_info(dev, "Stage1.5 BBH_TX DEC SDMACFG=0x%08x SBPMCFG=0x%08x DDRTMBASEL=0x%08x DDRTMBASEH=0x%08x\n",
		 readl(tx + 0x24), readl(tx + 0x28), readl(tx + 0x2c),
		 readl(tx + 0x34));
	v = readl(tx + 0x3c);
	dev_info(dev, "Stage1.5 BBH_TX DEC DFIFOCTRL=0x%08x PSRAMSIZE=0x%x DDRSIZE=0x%x PSRAMBASE=0x%x\n",
		 v, v & 0x3ffu, (v >> 10) & 0x3ffu, (v >> 20) & 0x3ffu);
	v = readl(tx + 0x44);
	dev_info(dev, "Stage1.5 BBH_TX DEC BBROUTE=0x%08x ROUTE=0x%x DEST=%u EN=%u\n",
		 v, v & 0x3ffu, (v >> 10) & 0x3fu, (v >> 16) & 1u);
	v = readl(tx + 0x48);
	dev_info(dev, "Stage1.5 BBH_TX DEC Q2RNR=0x%08x Q0=%u Q1=%u\n",
		 v, v & 1u, (v >> 1) & 1u);

	/* BBH_TX LAN config */
	v = readl(tx + 0x400);
	dev_info(dev, "Stage1.5 BBH_TX DEC PDBASE=0x%08x FIFOBASE0=0x%x FIFOBASE1=0x%x\n",
		 v, v & 0x1ffu, (v >> 16) & 0x1ffu);
	v = readl(tx + 0x450);
	dev_info(dev, "Stage1.5 BBH_TX DEC PDSIZE=0x%08x FIFOSIZE0=0x%x FIFOSIZE1=0x%x\n",
		 v, v & 0x1ffu, (v >> 16) & 0x1ffu);
	dev_info(dev, "Stage1.5 BBH_TX DEC LAN PDWKUPH=0x%08x PD_BYTE_TH=0x%08x PD_BYTE_TH_EN=0x%08x PDEMPTY=0x%08x TXTHRESH=0x%08x EEE=0x%08x TS=0x%08x\n",
		 readl(tx + 0x500), readl(tx + 0x550), readl(tx + 0x600),
		 readl(tx + 0x604), readl(tx + 0x608), readl(tx + 0x60c),
		 readl(tx + 0x610));
	dev_info(dev, "Stage1.5 BBH_TX DEC DBG SRAMPD=0x%x DDRPD=0x%x PDDROP=0x%x STSCNT=0x%x STSDROP=0x%x MSGCNT=0x%x MSGDROP=0x%x GETNEXTNULL=0x%x FLUSHPKTS=0x%x LENERR=0x%x\n",
		 readl(tx + 0x700), readl(tx + 0x704), readl(tx + 0x708),
		 readl(tx + 0x710), readl(tx + 0x714), readl(tx + 0x718),
		 readl(tx + 0x71c), readl(tx + 0x720), readl(tx + 0x724),
		 readl(tx + 0x728));

	/* BBH_RX public config */
	v = readl(rx + 0x00);
	dev_info(dev, "Stage1.5 BBH_RX DEC BBCFG=0x%08x SDMABBID=%u DISPBBID=%u SBPMBBID=%u\n",
		 v, v & 0x3fu, (v >> 8) & 0x3fu, (v >> 16) & 0x3fu);
	v = readl(rx + 0x04);
	dev_info(dev, "Stage1.5 BBH_RX DEC DISPVIQ=0x%08x NORMALVIQ=%u EXCLVIQ=%u\n",
		 v, v & 0x1fu, (v >> 8) & 0x1fu);
	dev_info(dev, "Stage1.5 BBH_RX DEC MINPKT0=0x%x MAXPKT0=0x%x MAXPKT1=0x%x SOPOFFSET=0x%x\n",
		 readl(rx + 0x24), readl(rx + 0x28), readl(rx + 0x2c),
		 readl(rx + 0x30));
	dev_info(dev, "Stage1.5 BBH_RX DEC FLOWCTRL=0x%08x CRCOMITDIS=0x%08x\n",
		 readl(rx + 0x34), readl(rx + 0x38));
	v = readl(rx + 0x3c);
	dev_info(dev, "Stage1.5 BBH_RX DEC ENABLE=0x%08x PKTEN=%u SBPMEN=%u\n",
		 v, v & 1u, (v >> 1) & 1u);
	dev_info(dev, "Stage1.5 BBH_RX DEC G9991EN=0x%08x PERFLOWTH=0x%08x PERFLOWSETS=0x%08x\n",
		 readl(rx + 0x40), readl(rx + 0x44), readl(rx + 0x48));
	dev_info(dev, "Stage1.5 BBH_RX DEC MINSEL0=0x%x MAXSEL0=0x%x MINSEL1=0x%x MAXSEL1=0x%x\n",
		 readl(rx + 0x50), readl(rx + 0x54), readl(rx + 0x58),
		 readl(rx + 0x5c));
	dev_info(dev, "Stage1.5 BBH_RX DEC MACMODE=0x%08x SBPMCFG=0x%08x RXRSTRST=0x%08x RXDBGSEL=0x%08x RADDR_DECODER=0x%08x NONETH=0x%08x\n",
		 readl(rx + 0x60), readl(rx + 0x64), readl(rx + 0x68),
		 readl(rx + 0x6c), readl(rx + 0x70), readl(rx + 0x74));
}

static void bcm6858_stage15(struct bcm6858_xrdp *priv)
{
	struct device *dev = priv->dev;

	dev_info(dev, "Stage1.5 begin (read-only extensions)\n");
	bcm6858_bpcm_dump(priv);
	bcm6858_rnr_dump16(priv);
	bcm6858_ubus_dump(priv);
	bcm6858_clkgate_dump(priv);
	bcm6858_fabric_dump(priv);
	bcm6858_bbh_decode(priv);
	dev_info(dev, "Stage1.5 end\n");
}

/* ------------------------------------------------------------------------- */
/* Stage 2: BPCM power check / clock gate / RNR Core0 NOP firmware test       */
/* ------------------------------------------------------------------------- */

static void bcm6858_dump_be_words(struct device *dev, const char *tag,
				  void __iomem *base, unsigned int off)
{
	char line[192];
	unsigned int n = 0, k;

	for (k = 0; k < 8; k++) {
		u32 v = bcm6858_be32_read(base + off + k * 4);

		n += scnprintf(line + n, sizeof(line) - n, " %08x", v);
	}
	dev_info(dev, "%s:%s\n", tag, line);
}

/* S2-5: UBUS_SLV / UBUS_MSTR configuration + Runner RQ master port setup.
 *
 * The 6.18 kernel does not run the vendor data_path_init()/bcm_ubus_config()
 * initialization, so neither the UBUS_SLV VPB/APB decode windows nor the
 * UBUS_MSTR enable bits are set at boot.  The stock 4.1 sequence is:
 *   vendor .../BCM6858/data_path_init.c ubus_bridge_init()  (line 628)
 *   vendor .../BCM6858/data_path_init.c kitchen_init()      (lines 2320/2321)
 *   vendor .../BCM6858/data_path_init.c runner_init()       (token credits)
 *   port/support/bcm_ubus_credits.c bcm_ubus_config()        (RQ0..3 ports)
 * RQ0..3 UBUS master nodes (0x83480000 + n*0x8000) carry the RNR outbound
 * DMA decode windows: win0 = DDR 0..1 GiB coherent (pid 2), win1 = FPM pool.
 */
/* Bit q set = RC_QUADq powered on and out of reset (safe to access). */
static u32 bcm6858_quad_ready;

/* Locate DT reserved-memory/dt_reserved_fpm_pool (runtime base CFE-patched). */
static int bcm6858_fpm_pool_locate(u64 *base, u64 *size)
{
	struct device_node *np;
	struct resource res;
	int rc;

	np = of_find_node_by_path("/reserved-memory/dt_reserved_fpm_pool");
	if (!np)
		return -ENOENT;
	rc = of_address_to_resource(np, 0, &res);
	of_node_put(np);
	if (rc)
		return rc;
	if (resource_size(&res) < (1ULL << 20))
		return -ERANGE;
	*base = (u64)res.start;
	*size = (u64)resource_size(&res);
	return 0;
}

static void bcm6858_s2_5_ubus(struct bcm6858_xrdp *priv)
{
	struct device *dev = priv->dev;
	void __iomem *u = priv->xrdp + XRDP_OFF_UBUS_SLV;
	void __iomem *m0 = priv->xrdp + XRDP_OFF_UBUS_MSTR0;
	void __iomem *m1 = priv->xrdp + XRDP_OFF_UBUS_MSTR1;
	u32 v;
	unsigned int q;
	int i;

	dev_info(dev,
		 "Stage2 S2-5 UBUS_SLV before: VPB_BASE=0x%08x VPB_MASK=0x%08x APB_BASE=0x%08x APB_MASK=0x%08x DQM_BASE=0x%08x DQM_MASK=0x%08x\n",
		 readl(u + 0x04), readl(u + 0x08), readl(u + 0x0c),
		 readl(u + 0x10), readl(u + 0x14), readl(u + 0x18));
	writel(UBUS_SLV_VPB_BASE, u + 0x04);
	writel(UBUS_SLV_VPB_MASK, u + 0x08);
	writel(UBUS_SLV_APB_BASE, u + 0x0c);
	writel(UBUS_SLV_APB_MASK, u + 0x10);
	wmb();
	dev_info(dev,
		 "Stage2 S2-5 UBUS_SLV after: VPB_BASE=0x%08x VPB_MASK=0x%08x APB_BASE=0x%08x APB_MASK=0x%08x\n",
		 readl(u + 0x04), readl(u + 0x08), readl(u + 0x0c),
		 readl(u + 0x10));

	for (i = 0; i < 2; i++) {
		void __iomem *m = i ? m1 : m0;
		u32 en = readl(m + 0x00);
		u32 rq = readl(m + 0x04);
		u32 hy = readl(m + 0x08);

		if (!(en & 1u)) {
			v = readl(m + 0x00) | 1u;
			writel(v, m + 0x00);
			wmb();
		}
		if (readl(m + 0x08) != UBUS_MSTR_HYST_DEFAULT)
			writel(UBUS_MSTR_HYST_DEFAULT, m + 0x08);
		dev_info(dev,
			 "Stage2 S2-5 UBUS_MSTR%u: EN before=0x%08x REQ_CNTRL=0x%08x HYST before=0x%08x | after EN=0x%08x HYST=0x%08x\n",
			 i, en, rq, hy, readl(m + 0x00), readl(m + 0x08));
	}

	/* RQ0..RQ3 master port nodes: token credits + decode windows. */
	for (i = 0; i < 4; i++) {
		phys_addr_t node_phys = UBUS_MST_RQ0_PHYS + i * UBUS_MST_NODE_STRIDE;
		void __iomem *mb;
		u32 t1, t20, w0a, w1b, w1a, w1attr;
		u32 want_t1 = (i == 0) ? 8u : 4u;
		/* CFE ubus_master_port_node_cfg() (bcm_ubus_impl1.c:886-915)
		 * also programs token[20]/token[32..35] and the routing table
		 * entries routing_addr[32..35]; the Linux path only sets
		 * token[1].  Re-apply the CFE values so runner egress keeps
		 * working after a power/BPCM reset.
		 */
		static const u32 rte_rq01[4] = { 0x9, 0x209, 0x109, 0x309 };
		static const u32 rte_rq23[4] = { 0x8, 0x208, 0x108, 0x308 };
		const u32 *rte = (i < 2) ? rte_rq01 : rte_rq23;
		u32 ro32[4], to32[4], rn32[4], tn32[4];
		unsigned int k;

		mb = ioremap(node_phys, 0x1000);
		if (!mb) {
			dev_warn(dev, "Stage2 S2-5 RQ%u ioremap %pa failed\n",
				 i, &node_phys);
			continue;
		}
		t1 = readl(mb + UBUS_MST_TOKEN_OFF + 1 * 4);
		t20 = readl(mb + UBUS_MST_TOKEN_OFF + 20 * 4);
		w0a = readl(mb + UBUS_MST_DECODE_OFF + 8);
		w1a = readl(mb + UBUS_MST_DECODE_OFF + UBUS_MST_DECODE_STRIDE + 0);
		w1b = readl(mb + UBUS_MST_DECODE_OFF + UBUS_MST_DECODE_STRIDE + 4);
		w1attr = readl(mb + UBUS_MST_DECODE_OFF + UBUS_MST_DECODE_STRIDE + 8);
		for (k = 0; k < 4; k++) {
			ro32[k] = readl(mb + UBUS_MST_RTE_OFF + (32 + k) * 4);
			to32[k] = readl(mb + UBUS_MST_TOKEN_OFF + (32 + k) * 4);
		}
		if (t1 != want_t1)
			writel(want_t1, mb + UBUS_MST_TOKEN_OFF + 1 * 4);
		if (t20 != 1u)
			writel(1u, mb + UBUS_MST_TOKEN_OFF + 20 * 4);
		for (k = 0; k < 4; k++) {
			writel(rte[k], mb + UBUS_MST_RTE_OFF + (32 + k) * 4);
			writel(1u, mb + UBUS_MST_TOKEN_OFF + (32 + k) * 4);
		}
		writel(0, mb + UBUS_MST_DECODE_OFF + 0);
		writel(0, mb + UBUS_MST_DECODE_OFF + 4);
		writel(UBUS_DDR_WIN_ATTR, mb + UBUS_MST_DECODE_OFF + 8);
		writel(UBUS_FPM_WIN_SHIFTED,
		       mb + UBUS_MST_DECODE_OFF + UBUS_MST_DECODE_STRIDE + 0);
		writel(UBUS_FPM_WIN_SHIFTED,
		       mb + UBUS_MST_DECODE_OFF + UBUS_MST_DECODE_STRIDE + 4);
		writel(UBUS_FPM_WIN_ATTR,
		       mb + UBUS_MST_DECODE_OFF + UBUS_MST_DECODE_STRIDE + 8);
		wmb();
		dev_info(dev,
			 "Stage2 S2-5 RQ%u port@%pa: tok1=0x%x->0x%x tok20=0x%x->0x%x win0attr=0x%08x->0x%08x win1=0x%08x/0x%08x/0x%08x->0x%08x/0x%08x/0x%08x\n",
			 i, &node_phys, t1, readl(mb + UBUS_MST_TOKEN_OFF + 4),
			 t20, readl(mb + UBUS_MST_TOKEN_OFF + 80), w0a,
			 readl(mb + UBUS_MST_DECODE_OFF + 8), w1a, w1b, w1attr,
			 readl(mb + UBUS_MST_DECODE_OFF + UBUS_MST_DECODE_STRIDE),
			 readl(mb + UBUS_MST_DECODE_OFF + UBUS_MST_DECODE_STRIDE + 4),
			 readl(mb + UBUS_MST_DECODE_OFF + UBUS_MST_DECODE_STRIDE + 8));
		for (k = 0; k < 4; k++) {
			rn32[k] = readl(mb + UBUS_MST_RTE_OFF + (32 + k) * 4);
			tn32[k] = readl(mb + UBUS_MST_TOKEN_OFF + (32 + k) * 4);
		}
		dev_info(dev,
			 "Stage2 S2-5 RQ%u CFE route: rte[32..35]=%08x/%08x/%08x/%08x->%08x/%08x/%08x/%08x tok[32..35]=%08x/%08x/%08x/%08x->%08x/%08x/%08x/%08x\n",
			 i, ro32[0], ro32[1], ro32[2], ro32[3],
			 rn32[0], rn32[1], rn32[2], rn32[3],
			 to32[0], to32[1], to32[2], to32[3],
			 tn32[0], tn32[1], tn32[2], tn32[3]);
		iounmap(mb);
	}

	/* RNR_QUAD0..3: ext flowctrl tokens + own DDR/FPM decode windows. */
	for (q = 0; q < 4; q++) {
		void __iomem *qb = priv->xrdp + XRDP_OFF_RNR_QUAD_REGS +
				   q * RNR_QUAD_STRIDE;
		u32 o14, o16, d0, d8;

		if (!(bcm6858_quad_ready & BIT(q))) {
			dev_info(dev,
				 "Stage2 S2-5 RNR_QUAD%u skipped (not ready mask=0x%x)\n",
				 q, bcm6858_quad_ready);
			continue;
		}
		o14 = readl(qb + RNR_QUAD_EXT_FLOWCTRL_TOKEN +
			    RNR_QUAD_TOKEN_SLV_IDX * 4);
		o16 = readl(qb + RNR_QUAD_EXT_FLOWCTRL_TOKEN + 16 * 4);
		d0 = readl(qb + RNR_QUAD_UBUS_DECODE_OFF + 0x10);
		d8 = readl(qb + RNR_QUAD_UBUS_DECODE_OFF + 0x18);

		dev_info(dev,
			 "Stage2 S2-5 RNR_QUAD%u UBUS_SLV[0..0x18]=%08x/%08x/%08x/%08x/%08x/%08x/%08x ctrl: 400=%08x 404=%08x 440=%08x 500=%08x 570=%08x\n",
			 q, readl(qb + 0x00), readl(qb + 0x04), readl(qb + 0x08),
			 readl(qb + 0x0c), readl(qb + 0x10), readl(qb + 0x14),
			 readl(qb + 0x18), readl(qb + 0x400), readl(qb + 0x404),
			 readl(qb + 0x440), readl(qb + 0x500), readl(qb + 0x570));
		writel(1u, qb + RNR_QUAD_EXT_FLOWCTRL_TOKEN +
		       RNR_QUAD_TOKEN_SLV_IDX * 4);
		for (i = 16; i < 20; i++)
			writel(8u, qb + RNR_QUAD_EXT_FLOWCTRL_TOKEN + i * 4);
		writel(0, qb + RNR_QUAD_UBUS_DECODE_OFF + 0x10);
		writel(0, qb + RNR_QUAD_UBUS_DECODE_OFF + 0x14);
		writel(UBUS_DDR_WIN_ATTR, qb + RNR_QUAD_UBUS_DECODE_OFF + 0x18);
		writel(UBUS_FPM_WIN_SHIFTED, qb + RNR_QUAD_UBUS_DECODE_OFF + 0x1c);
		writel(UBUS_FPM_WIN_SHIFTED, qb + RNR_QUAD_UBUS_DECODE_OFF + 0x20);
		writel(UBUS_FPM_WIN_ATTR, qb + RNR_QUAD_UBUS_DECODE_OFF + 0x24);
		dev_info(dev,
			 "Stage2 S2-5 RNR_QUAD%u: tok[0x14]=0x%x->0x%x tok[16]=0x%x->0x%x ddr_decode=0x%08x/0x%08x/0x%08x->0x%08x/0x%08x/0x%08x\n",
			 q, o14, readl(qb + RNR_QUAD_EXT_FLOWCTRL_TOKEN +
				       RNR_QUAD_TOKEN_SLV_IDX * 4),
			 o16, readl(qb + RNR_QUAD_EXT_FLOWCTRL_TOKEN + 16 * 4),
			 d0, readl(qb + RNR_QUAD_UBUS_DECODE_OFF + 0x14), d8,
			 readl(qb + RNR_QUAD_UBUS_DECODE_OFF + 0x10),
			 readl(qb + RNR_QUAD_UBUS_DECODE_OFF + 0x14),
			 readl(qb + RNR_QUAD_UBUS_DECODE_OFF + 0x18));
	}
	wmb();
}

static atomic_t bcm6858_s2_irq_count = ATOMIC_INIT(0);

static irqreturn_t bcm6858_s2_irq(int irq, void *data)
{
	struct bcm6858_xrdp *priv = data;
	void __iomem *u = priv->xrdp + XRDP_OFF_UBUS_SLV;
	u32 isr = readl(u + 0x80);

	if (!isr)
		return IRQ_NONE;
	writel(isr, u + 0x80);	/* ISR is write-1-to-clear */
	writel(0, u + 0x8c);	/* ITR holds ISR active until cleared */
	atomic_inc(&bcm6858_s2_irq_count);
	return IRQ_HANDLED;
}

static void bcm6858_s2_6_verify(struct device *dev, void __iomem *mem)
{
	u32 magic1 = bcm6858_be32_read(mem + HB_OFF_MAGIC1);
	u32 magic2 = bcm6858_be32_read(mem + HB_OFF_MAGIC2);
	u32 sum = bcm6858_be32_read(mem + HB_OFF_SUM);
	u32 xorv = bcm6858_be32_read(mem + HB_OFF_XOR);
	u32 w0 = bcm6858_be32_read(mem + HB_OFF_W0);
	u32 w1 = bcm6858_be32_read(mem + HB_OFF_W1);
	u32 w2 = bcm6858_be32_read(mem + HB_OFF_W2);
	u32 w3 = bcm6858_be32_read(mem + HB_OFF_W3);
	u32 done = bcm6858_be32_read(mem + HB_OFF_DONE);
	u32 hb1, hb2;
	bool ok;

	hb1 = bcm6858_be32_read(mem + HB_OFF_HB);
	udelay(1000);
	hb2 = bcm6858_be32_read(mem + HB_OFF_HB);
	ok = magic1 == 0x5a5a1234u && magic2 == 0x0000beefu &&
	     sum == 0x6688aaccu && xorv == 0x444444ccu &&
	     w0 == 0x048d0000u && w1 == 0x00000100u &&
	     w2 == 0x84000000u && w3 == 0u && done == 0x11112222u;
	dev_info(dev,
		 "Stage2 S2-6a %s: magic=%08x/%08x sum=%08x(exp 6688aacc) xor=%08x(exp 444444cc) W0=%08x(exp 048d0000) W1=%08x(exp 00000100) W2=%08x(exp 84000000) W3=%08x(exp 00000000) done=%08x(exp 11112222) hb=%u->%u\n",
		 ok ? "PASS" : "FAIL", magic1, magic2, sum, xorv, w0, w1, w2,
		 w3, done, hb1, hb2);
}

/* ------------------------------------------------------------------------- */
/* S2-6b: BBH_RX0/SBPM/QM validation, FPM base relocation, QM CPU-TX probe   */
/* ------------------------------------------------------------------------- */
#define BCM6858_DQM_BASE_OFF		0x18004cu	/* 0x8218004c */
#define BCM6858_FPM_POOL4_ALLOC_OFF	0x218u
#define BCM6858_QM_CPU_INDIR_CTRL	0x600u
#define BCM6858_QM_CPU_INDIR_WR0	0x610u
#define BCM6858_QM_DQM_CFGB		0x1fbcu		/* stride 32, 288 queues */
#define BCM6858_QM_TOTAL_VALID_CNT	0x2000u
#define BCM6858_QM_DQM_VALID_CNT	0x3000u
#define BCM6858_S2_6B_Q			257u	/* QM_QUEUE_CPU_TX_EGRESS */
#define BCM6858_S2_6B_FIRST_Q		160u	/* CFE QM g0/ds_start */

/* S2-6b RNR->BBH/QM injection probe (docs/plans/M9-stage2-rnr-inj.S). */
#define BCM6858_RNR_INJ_OFF_START	0x1a0u
#define BCM6858_RNR_INJ_OFF_D1		0x1a4u
#define BCM6858_RNR_INJ_OFF_D2		0x1a8u
#define BCM6858_RNR_INJ_OFF_DONE	0x1acu
#define BCM6858_RNR_INJ_OFF_RD1		0x1b0u
#define BCM6858_RNR_INJ_OFF_RD2		0x1b4u
#define BCM6858_RNR_INJ_OFF_RD3		0x1b8u
#define BCM6858_BBH_RX_DBGSEL_OFF	0x6cu
#define BCM6858_BBH_TX_DBGSEL_OFF	0xb4u

/* m9q: saved pre-probe debug-select values and values staged for RNR dma_wr. */
static u32 bcm6858_s2_6b_rxdbg_def, bcm6858_s2_6b_txdbg_def;
static u32 bcm6858_s2_6b_rxdbg_wr, bcm6858_s2_6b_txdbg_wr;

/*
 * RNR->BBH/QM register injection probe (m9q): the extended hb microcode
 * (docs/plans/M9-stage2-rnr-hb.S) runs dma_rd of BBH_RX0.ENABLE,
 * BBH_TX0.DDRTMBASEL and QM.FPM_BASE_ADDR into RNR MEM[0x1b0..0x1b8] and
 * dma_wr the host-preloaded values MEM[0x1a4]/0x1a8 to BBH_RX0.RXDBGSEL
 * (+0x6c) and BBH_TX0.DBGSEL (+0xb4) inside S2-4's single wake.  Here (after
 * S2-6a and S2-6b relocation) we print the results and restore the two
 * debug-select registers.
 */
static void bcm6858_s2_6b_rnr_inj_report(struct bcm6858_xrdp *priv)
{
	struct device *dev = priv->dev;
	void __iomem *mem = bcm6858_rnr_mem_base(priv, 0, 0);
	void __iomem *rx = priv->bbh_rx;
	void __iomem *tx = priv->bbh_tx;
	u32 st, done, rd1, rd2, rd3, rxrb, txrb;

	st = bcm6858_be32_read(mem + BCM6858_RNR_INJ_OFF_START);
	done = bcm6858_be32_read(mem + BCM6858_RNR_INJ_OFF_DONE);
	rd1 = bcm6858_be32_read(mem + BCM6858_RNR_INJ_OFF_RD1);
	rd2 = bcm6858_be32_read(mem + BCM6858_RNR_INJ_OFF_RD2);
	rd3 = bcm6858_be32_read(mem + BCM6858_RNR_INJ_OFF_RD3);
	rxrb = readl(rx + BCM6858_BBH_RX_DBGSEL_OFF);
	txrb = readl(tx + BCM6858_BBH_TX_DBGSEL_OFF);
	dev_info(dev,
		 "Stage2 S2-6b RNR-INJ fw (hb+inj): started=0x%08x(exp a5a56b6b) done2=0x%08x(exp 22223333)\n",
		 st, done);
	dev_info(dev,
		 "Stage2 S2-6b RNR-INJ dma_rd (pre-relocation): BBH_RX0.ENABLE=0x%08x(exp 00000003) BBH_TX0.DDRTM=0x%08x(exp 0f000000) QM.FPM_BASE=0x%08x(exp 000f0000)\n",
		 rd1, rd2, rd3);
	dev_info(dev,
		 "Stage2 S2-6b RNR-INJ dma_wr: RXDBGSEL host_rb=0x%08x(exp 0x%08x) BBH_TX.DBGSEL host_rb=0x%08x(exp 0x%08x)\n",
		 rxrb, bcm6858_s2_6b_rxdbg_wr, txrb, bcm6858_s2_6b_txdbg_wr);
	writel(bcm6858_s2_6b_rxdbg_def, rx + BCM6858_BBH_RX_DBGSEL_OFF);
	writel(bcm6858_s2_6b_txdbg_def, tx + BCM6858_BBH_TX_DBGSEL_OFF);
	wmb();
	dev_info(dev,
		 "Stage2 S2-6b RNR-INJ restore: RXDBGSEL=0x%08x(was default 0x%08x) BBH_TX.DBGSEL=0x%08x(was default 0x%08x)\n",
		 readl(rx + BCM6858_BBH_RX_DBGSEL_OFF), bcm6858_s2_6b_rxdbg_def,
		 readl(tx + BCM6858_BBH_TX_DBGSEL_OFF), bcm6858_s2_6b_txdbg_def);
}

static u32 bcm6858_qm_cnt_word(void __iomem *qm, u32 base, u32 q, u32 word)
{
	return readl(qm + base + (2u * q + word) * 4u);
}

static void bcm6858_s2_6b_cnt(struct device *dev, const char *tag,
			      void __iomem *qm, u32 q)
{
	u32 t0 = bcm6858_qm_cnt_word(qm, BCM6858_QM_TOTAL_VALID_CNT, q, 0);
	u32 t1 = bcm6858_qm_cnt_word(qm, BCM6858_QM_TOTAL_VALID_CNT, q, 1);
	u32 d0 = bcm6858_qm_cnt_word(qm, BCM6858_QM_DQM_VALID_CNT, q, 0);
	u32 d1 = bcm6858_qm_cnt_word(qm, BCM6858_QM_DQM_VALID_CNT, q, 1);

	dev_info(dev,
		 "Stage2 S2-6b %s q%u: TXTOTAL word0=0x%08x(pkts=%u) word1=0x%08x(bytes=%u) | DQMV word0=0x%08x word1=0x%08x\n",
		 tag, q, t0, t0 & 0x1ffffu, t1, t1 & 0x3fffffffu, d0, d1);
}

/*
 * Stage 2 S2-6b: the CFE leaves BBH_RX0/SBPM/QM in stock shape, but keeps
 * the packet-buffer base at its hardcoded 0x0f000000, which Linux sees as
 * ordinary System RAM.  We first print the CFE baseline, assert the few
 * "must be stock" enables, relocate every packet-buffer base register to
 * the DT reserved-memory/dt_reserved_fpm_pool (runtime CFE-patched region,
 * 0x38000000 + 128 MiB), then push one 60-byte frame through QM queue 257
 * (CPU_TX_EGRESS) using a fresh FPM pool4 token and the QM CPU-PD indirect
 * doorbell.  Read-only observation: QM/DQM counters, BBH_TX debug, host ITR.
 */
static void bcm6858_s2_6b(struct bcm6858_xrdp *priv, int irq, u32 ier_saved)
{
	struct device *dev = priv->dev;
	void __iomem *qm = priv->xrdp + XRDP_OFF_QM;
	void __iomem *dqm = priv->xrdp + BCM6858_DQM_BASE_OFF;
	void __iomem *fpm = priv->xrdp + XRDP_OFF_FPM;
	void __iomem *sbpm = priv->xrdp + XRDP_OFF_SBPM_REGS;
	void __iomem *tx = priv->bbh_tx;
	void __iomem *rx = priv->bbh_rx;
	void __iomem *u = priv->xrdp + XRDP_OFF_UBUS_SLV;
	const u32 q = BCM6858_S2_6B_Q;
	const u32 len = 60;
	u32 w0, w1, w2, w3, ctrl, rb, v, raw, bn, idx, w;
	u32 old_qm_base, old_dqm_base, old_tx_lo, old_tx_hi;
	u32 q_base = (u32)(bcm6858_fpm_phys >> 8);
	u32 rnr_dma_base = (u32)(bcm6858_fpm_phys >> 20);
	u32 old_ier = 0, isr = 0, itr = 0, ism = 0;
	u32 push_b, pop_b, tok_b;
	int irq_seen = -1;
	u64 paddr;
	u8 *p;
	unsigned int i, qq, c, poll;

	dev_info(dev,
		 "Stage2 S2-6b begin: FPM pool phys=0x%llx size=0x%llx q_base=0x%x\n",
		 (unsigned long long)bcm6858_fpm_phys,
		 (unsigned long long)bcm6858_fpm_size, q_base);

	/* ---- CFE baseline (read-only) ---- */
	dev_info(dev,
		 "Stage2 S2-6b BEFORE QM: ENABLE_CTRL=0x%08x FPM_CTRL=0x%08x FPM_BASE=0x%08x FPM_COH=0x%08x DDR_SOP=0x%08x CFGB[q%u]=0x%08x ctx[q%u]=0x%08x\n",
		 readl(qm + 0x00), readl(qm + 0x0c), readl(qm + 0x30),
		 readl(qm + 0x34), readl(qm + 0x38),
		 q, readl(dqm + BCM6858_QM_DQM_CFGB + q * 32), q,
		 readl(qm + 0x800 + q * 4));
	dev_info(dev,
		 "Stage2 S2-6b BEFORE DQM: FPM_ADDR=0x%08x BUF_SIZE=0x%08x BUF_BASE=0x%08x TOK_USED=0x%08x PUSHED=0x%08x POPPED=0x%08x STATUS=0x%08x\n",
		 readl(dqm + 0x00), readl(dqm + 0x0c), readl(dqm + 0x10),
		 readl(dqm + 0x18), readl(dqm + 0x1c), readl(dqm + 0x20),
		 readl(dqm + 0x7b4));
	dev_info(dev,
		 "Stage2 S2-6b BEFORE BBH_TX0: DDRCFG=0x%08x DDRTMBASEL=0x%08x DDRTMBASEH=0x%08x PDBASE=0x%08x PDSIZE=0x%08x BBROUTE=0x%08x\n",
		 readl(tx + 0x0c), readl(tx + 0x2c), readl(tx + 0x34),
		 readl(tx + 0x400), readl(tx + 0x450), readl(tx + 0x44));
	dev_info(dev,
		 "Stage2 S2-6b BEFORE BBH_RX0: BBCFG=0x%08x ENABLE=0x%08x SBPMCFG=0x%08x MACMODE=0x%08x RXRSTRST=0x%08x RXDBGSEL=0x%08x NONETH=0x%08x\n",
		 readl(rx + 0x00), readl(rx + 0x3c), readl(rx + 0x64),
		 readl(rx + 0x60), readl(rx + 0x68), readl(rx + 0x6c),
		 readl(rx + 0x74));
	v = readl(sbpm + 0x00);
	dev_info(dev,
		 "Stage2 S2-6b BEFORE SBPM: INIT_FREE_LIST=0x%08x base=0x%x offset=0x%x BSY=%u RDY=%u | +04=0x%08x +0c=0x%08x +28=0x%08x\n",
		 v, v & 0x3fffu, (v >> 14) & 0x3fffu, (v >> 30) & 1u,
		 (v >> 31) & 1u, readl(sbpm + 0x04), readl(sbpm + 0x0c),
		 readl(sbpm + 0x28));
	dev_info(dev,
		 "Stage2 S2-6b BEFORE QM runner: g0=0x%08x/0x%08x/0x%08x g3=0x%08x/0x%08x g4[q257]=0x%08x/0x%08x/0x%08x/0x%08x g5[q258]=0x%08x/0x%08x/0x%08x/0x%08x\n",
		 readl(qm + 0x300), readl(qm + 0x304), readl(qm + 0x30c),
		 readl(qm + 0x330), readl(qm + 0x334),
		 readl(qm + 0x340), readl(qm + 0x344), readl(qm + 0x348),
		 readl(qm + 0x34c), readl(qm + 0x350), readl(qm + 0x354),
		 readl(qm + 0x358), readl(qm + 0x35c));
	bcm6858_s2_6b_cnt(dev, "BEFORE", qm, q);

	/* ---- "Must be stock" enables: write only if not already set ---- */
	v = readl(rx + 0x3c);
	if (v != 3u) {
		writel(3u, rx + 0x3c);
		wmb();
		rb = readl(rx + 0x3c);
		dev_info(dev,
			 "Stage2 S2-6b BBH_RX0 ENABLE 0x%08x -> 0x00000003 rb=0x%08x\n",
			 v, rb);
	} else {
		dev_info(dev,
			 "Stage2 S2-6b BBH_RX0 ENABLE already stock 0x00000003\n");
	}
	v = readl(rx + 0x64);
	if (v != 0xfu) {
		writel(0xfu, rx + 0x64);
		wmb();
		dev_info(dev,
			 "Stage2 S2-6b BBH_RX0 SBPMCFG 0x%08x -> 0x0000000f rb=0x%08x\n",
			 v, readl(rx + 0x64));
	} else {
		dev_info(dev,
			 "Stage2 S2-6b BBH_RX0 SBPMCFG already stock 0x0000000f\n");
	}
	v = readl(dqm + BCM6858_QM_DQM_CFGB + q * 32);
	if (!(v & BIT(31))) {
		w = v | BIT(31);
		writel(w, dqm + BCM6858_QM_DQM_CFGB + q * 32);
		wmb();
		dev_info(dev,
			 "Stage2 S2-6b DQM CFGB[q%u] 0x%08x -> 0x%08x rb=0x%08x\n",
			 q, v, w, readl(dqm + BCM6858_QM_DQM_CFGB + q * 32));
	} else {
		dev_info(dev,
			 "Stage2 S2-6b DQM CFGB[q%u] already enabled 0x%08x\n",
			 q, v);
	}
	v = readl(sbpm + 0x00);
	if (v & BIT(31))
		dev_info(dev,
			 "Stage2 S2-6b SBPM ready (INIT_FREE_LIST=0x%08x)\n", v);
	else
		dev_warn(dev,
			 "Stage2 S2-6b SBPM NOT ready (INIT_FREE_LIST=0x%08x); skip SBPM writes\n",
			 v);

	/* ---- FPM base relocation: 0x0f000000 (CFE) -> DT reserved pool ---- */
	old_qm_base = readl(qm + 0x30);
	if (old_qm_base != q_base) {
		writel(q_base, qm + 0x30);
		wmb();
	}
	dev_info(dev,
		 "Stage2 S2-6b QM.FPM_BASE_ADDR 0x%08x -> 0x%08x rb=0x%08x\n",
		 old_qm_base, q_base, readl(qm + 0x30));
	v = readl(qm + 0x34);
	if (v && v != q_base) {
		writel(q_base, qm + 0x34);
		wmb();
		dev_info(dev,
			 "Stage2 S2-6b QM.FPM_COHERENT_BASE_ADDR 0x%08x -> 0x%08x rb=0x%08x\n",
			 v, q_base, readl(qm + 0x34));
	} else {
		dev_info(dev,
			 "Stage2 S2-6b QM.FPM_COHERENT_BASE_ADDR left 0x%08x\n",
			 v);
	}
	old_dqm_base = readl(dqm + 0x10);
	if (old_dqm_base != q_base) {
		writel(q_base, dqm + 0x10);
		wmb();
	}
	dev_info(dev,
		 "Stage2 S2-6b DQM.BUF_BASE 0x%08x -> 0x%08x rb=0x%08x\n",
		 old_dqm_base, q_base, readl(dqm + 0x10));
	old_tx_lo = readl(tx + 0x2c);
	old_tx_hi = readl(tx + 0x34);
	if (old_tx_lo != (u32)bcm6858_fpm_phys ||
	    old_tx_hi != (u32)(bcm6858_fpm_phys >> 32)) {
		writel((u32)bcm6858_fpm_phys, tx + 0x2c);
		writel((u32)(bcm6858_fpm_phys >> 32), tx + 0x34);
		wmb();
	}
	dev_info(dev,
		 "Stage2 S2-6b BBH_TX0 DDRTMBASE 0x%08x_%08x -> 0x%08x_%08x rb=0x%08x_%08x\n",
		 old_tx_hi, old_tx_lo, (u32)(bcm6858_fpm_phys >> 32),
		 (u32)bcm6858_fpm_phys, readl(tx + 0x34), readl(tx + 0x2c));
	for (qq = 0; qq < 4; qq++) {
		if (!(bcm6858_quad_ready & BIT(qq)))
			continue;
		for (c = 0; c < 4; c++) {
			void __iomem *r = bcm6858_rnr_reg_base(priv, qq, c);
			u32 old = readl(r + 0x40);
			u32 want = (old & ~0x000fffffu) |
				   (rnr_dma_base & 0xfffffu);

			if (old != want) {
				writel(want, r + 0x40);
				wmb();
			}
			if (old != want || (qq == 0 && c < 3))
				dev_info(dev,
					 "Stage2 S2-6b RNR CFG_DDR_CFG q%uc%u: old=0x%08x -> 0x%08x rb=0x%08x EN=%u\n",
					 qq, c, old, want, readl(r + 0x40),
					 readl(r + RNR_REG_GLOBAL_CTRL) & 1u);
		}
	}
	dev_info(dev,
		 "Stage2 S2-6b AFTER relocation: QM.FPM_BASE=0x%08x DQM.BUF_BASE=0x%08x BBH_TX0.DDRTM=0x%08x_%08x\n",
		 readl(qm + 0x30), readl(dqm + 0x10), readl(tx + 0x34),
		 readl(tx + 0x2c));

	/* ---- Minimal BBH/QM injection: QM CPU-TX egress (q257) doorbell ---- */
	raw = readl(fpm + BCM6858_FPM_POOL4_ALLOC_OFF);
	idx = (raw >> 12) & 0x1ffffu;
	bn = (((raw >> 29) & 1u) << 16) | (idx & 0xffffu);
	dev_info(dev,
		 "Stage2 S2-6b FPM alloc POOL4=0x%08x valid=%u ddr_pool=%u idx=0x%x size=0x%x -> bn=0x%x\n",
		 raw, (raw >> 31) & 1u, (raw >> 29) & 1u, idx,
		 raw & 0xfffu, bn);
	if (!(raw & BIT(31))) {
		dev_warn(dev,
			 "Stage2 S2-6b INJECT skipped: FPM pool4 token invalid\n");
		return;
	}
	/* m9w9: FPM pool4 token buffer size on this board is 256 B */
	paddr = bcm6858_fpm_phys + (u64)bn * 256ULL;
	if (paddr + len > bcm6858_fpm_phys + bcm6858_fpm_size) {
		dev_warn(dev,
			 "Stage2 S2-6b INJECT skipped: token addr 0x%llx outside pool 0x%llx+0x%llx\n",
			 (unsigned long long)paddr,
			 (unsigned long long)bcm6858_fpm_phys,
			 (unsigned long long)bcm6858_fpm_size);
		return;
	}
	p = phys_to_virt(paddr);
	memset(p, 0, len);
	p[0] = 0xff; p[1] = 0xff; p[2] = 0xff;
	p[3] = 0xff; p[4] = 0xff; p[5] = 0xff;
	p[6] = 0x20; p[7] = 0x78; p[8] = 0x52;
	p[9] = 0xc9; p[10] = 0x7d; p[11] = 0x37;
	p[12] = 0x08; p[13] = 0x00;
	for (i = 14; i < len; i++)
		p[i] = 0xa5;
	memcpy(p + 18, "BGW320-M9-S2-6B", 15);
	dcache_clean_poc((unsigned long)p, (unsigned long)(p + len));

	w0 = BIT(31) | ((BCM6858_S2_6B_FIRST_Q & 0x1ffu) << 22);
	w1 = len & 0x3fffu;
	w2 = BIT(26) | (1u << 18);	/* lan=1, wan_flow_source_port=1 */
	w3 = bn & 0x3ffffu;		/* bn0, payload_offset=0, abs=0 */
	dev_info(dev,
		 "Stage2 S2-6b INJECT frame: paddr=0x%llx bn=0x%x len=%u desc W0=%08x W1=%08x W2=%08x W3=%08x first_q=%u\n",
		 (unsigned long long)paddr, bn, len, w0, w1, w2, w3,
		 BCM6858_S2_6B_FIRST_Q);

	push_b = readl(dqm + 0x1c);
	pop_b = readl(dqm + 0x20);
	tok_b = readl(dqm + 0x18);

	if (irq > 0) {
		old_ier = readl(u + 0x88);
		writel(0, u + 0x8c);
		writel(0xffffffffu, u + 0x80);
		writel(ier_saved | 3u, u + 0x88);
		wmb();
		atomic_set(&bcm6858_s2_irq_count, 0);
	}

	/* 4 BE words: memory representation of RDD_CPU_TX_DESCRIPTOR_DTS. */
	writel(cpu_to_be32(w0), qm + BCM6858_QM_CPU_INDIR_WR0 + 0);
	writel(cpu_to_be32(w1), qm + BCM6858_QM_CPU_INDIR_WR0 + 4);
	writel(cpu_to_be32(w2), qm + BCM6858_QM_CPU_INDIR_WR0 + 8);
	writel(cpu_to_be32(w3), qm + BCM6858_QM_CPU_INDIR_WR0 + 12);
	wmb();
	/* Doorbell: QUEUE_NUM=q, CMD=write(1). */
	writel(q | (1u << 16), qm + BCM6858_QM_CPU_INDIR_CTRL);
	wmb();

	ctrl = 0;
	for (poll = 0; poll < 200; poll++) {
		ctrl = readl(qm + BCM6858_QM_CPU_INDIR_CTRL);
		if (ctrl & (BIT(24) | BIT(25)))
			break;
		usleep_range(500, 1000);
	}
	mdelay(5);
	if (irq > 0) {
		isr = readl(u + 0x80);
		ism = readl(u + 0x84);
		itr = readl(u + 0x8c);
		irq_seen = atomic_read(&bcm6858_s2_irq_count);
		writel(0, u + 0x8c);
		writel(0xffffffffu, u + 0x80);
		writel(ier_saved, u + 0x88);
		wmb();
	}
	dev_info(dev,
		 "Stage2 S2-6b INJECT doorbell q%u: CTRL=0x%08x done=%u error=%u polls=%u | ISR=0x%08x ISM=0x%08x ITR=0x%08x irq_count=%d old_ier=0x%08x\n",
		 q, ctrl, (ctrl >> 24) & 1u, (ctrl >> 25) & 1u, poll, isr,
		 ism, itr, irq_seen, old_ier);
	bcm6858_s2_6b_cnt(dev, "AFTER", qm, q);
	dev_info(dev,
		 "Stage2 S2-6b AFTER DQM: FPM_ADDR=0x%08x BUF_SIZE=0x%08x BUF_BASE=0x%08x TOK_USED=0x%08x(%+d) PUSHED=0x%08x(%+d) POPPED=0x%08x(%+d)\n",
		 readl(dqm + 0x00), readl(dqm + 0x0c), readl(dqm + 0x10),
		 readl(dqm + 0x18),
		 (int)(readl(dqm + 0x18) - tok_b),
		 readl(dqm + 0x1c),
		 (int)(readl(dqm + 0x1c) - push_b),
		 readl(dqm + 0x20),
		 (int)(readl(dqm + 0x20) - pop_b));
	dev_info(dev,
		 "Stage2 S2-6b AFTER BBH_TX0: DDRTM=0x%08x_%08x PDBASE=0x%08x PDSIZE=0x%08x BBROUTE=0x%08x\n",
		 readl(tx + 0x34), readl(tx + 0x2c), readl(tx + 0x400),
		 readl(tx + 0x450), readl(tx + 0x44));
	dev_info(dev,
		 "Stage2 S2-6b BBH_TX0_DBG: %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x\n",
		 readl(tx + 0x700), readl(tx + 0x704), readl(tx + 0x708),
		 readl(tx + 0x70c), readl(tx + 0x710), readl(tx + 0x714),
		 readl(tx + 0x718), readl(tx + 0x71c), readl(tx + 0x720),
		 readl(tx + 0x724), readl(tx + 0x728));
	dev_info(dev,
		 "Stage2 S2-6b AFTER BBH_RX0: ENABLE=0x%08x SBPMCFG=0x%08x RXDBGSEL=0x%08x\n",
		 readl(rx + 0x3c), readl(rx + 0x64), readl(rx + 0x6c));
	dev_info(dev,
		 "Stage2 S2-6b AFTER SBPM: INIT_FREE_LIST=0x%08x +04=0x%08x +0c=0x%08x +28=0x%08x\n",
		 readl(sbpm + 0x00), readl(sbpm + 0x04), readl(sbpm + 0x0c),
		 readl(sbpm + 0x28));

	/* Release the probe token back to FPM pool4 (same pool as packet). */
	w = BIT(31) | (((raw >> 29) & 1u) << 29) | ((idx & 0x1ffffu) << 12) |
	    (len & 0xfffu);
	writel(w, fpm + BCM6858_FPM_POOL4_ALLOC_OFF);
	wmb();
	dev_info(dev,
		 "Stage2 S2-6b FPM free POOL4 write=0x%08x rb=0x%08x\n",
		 w, readl(fpm + BCM6858_FPM_POOL4_ALLOC_OFF));
	bcm6858_s2_6b_rnr_inj_report(priv);
	dev_info(dev, "Stage2 S2-6b end\n");
}

/* ------------------------------------------------------------------------- */
/* Stage 3A: q257 runner group + CPU_TX_EGRESS -> BBH_TX[1] -> LAN1 (XLMAC1)  */
/* ------------------------------------------------------------------------- */
#define BCM6858_STAGE3_LAN_PORT		1u
#define BCM6858_STAGE3_Q		257u
#define BCM6858_STAGE3_FIRST_Q		161u
#define BCM6858_STAGE3_BOARD_IP		0xC0A8014Du	/* 192.168.1.77 */
#define BCM6858_STAGE3_TARGET_IP	0xC0A80164u	/* 192.168.1.100 */

#define BCM6858_QM_GRP_OFF(g)		(0x300u + (u32)(g) * 0x10u)
#define BCM6858_BBH_TX_BASE_PHYS	0x82d00000ULL
#define BCM6858_BBH_TX_INST_STRIDE	0x4000u
#define BCM6858_BBH_TX_INST_COUNT	8u

#define LPORT_XLMAC_CONF_OFFSET		0x5000u
#define LPORT_MAB_OFFSET		0x5700u
#define XLMAC_REG_CTRL			0x00u
#define XLMAC_REG_MODE			0x08u
#define XLMAC_REG_TX_CTRL		0x20u
#define XLMAC_REG_TX_MAC_SA		0x28u
#define XLMAC_REG_RX_CTRL		0x30u
#define XLMAC_REG_RX_MAC_SA		0x38u
#define XLMAC_REG_RX_MAX_SIZE		0x40u
#define XLMAC_REG_PAUSE_CTRL		0x68u
#define XLMAC_REG_EEE_CTRL		0xd0u

/* DS table layouts: "old" = CFE stock runner images 0/1/2 (firmware_bin),
 * "new" = M8/M9 rdd runner_fw_0..4 (port/rdpa-core/rdp_subsystem). */
struct bcm6858_ds_layout {
	const char *name;
	u32 mem0_schedq;
	u32 mem0_basic;
	u32 mem0_bbhq;
	u32 mem2_flow;
	u32 mem2_thresh;
	u32 g4_pdfifo;
	u32 g4_upd;
	u32 g5_pdfifo;
	u32 g5_upd;
};

static const struct bcm6858_ds_layout bcm6858_ds_old = {
	"old(CFE-stock-fw)", 0x1800, 0x1e00, 0x2c00, 0x1200, 0x1340,
	0x1640, 0x15c0, 0x1680, 0x1600,
};

static const struct bcm6858_ds_layout bcm6858_ds_new = {
	"new(M8-rdd-fw)", 0x1800, 0x1e00, 0x2c00, 0x1e00, 0x2340,
	0x2480, 0x23c0, 0x24c0, 0x2400,
};

static void __iomem *bcm6858_bbh_tx_inst(struct bcm6858_xrdp *priv,
					 unsigned int inst)
{
	if (priv->bbh_tx_all)
		return priv->bbh_tx_all + (size_t)inst * BCM6858_BBH_TX_INST_STRIDE;
	if (inst == 0)
		return priv->bbh_tx;
	return NULL;
}

static void __iomem *bcm6858_xlmac_base(struct bcm6858_xrdp *priv, u32 port)
{
	return priv->lport + (port & 3u) * 0x400u +
	       ((port >= 4u) ? 0x2000u : 0u);
}

static u64 bcm6858_xlmac_rd64(struct bcm6858_xrdp *priv, u32 port, u32 reg)
{
	u32 id = (port >> 2) & 1u;
	void __iomem *base = bcm6858_xlmac_base(priv, port);
	void __iomem *conf = priv->lport + LPORT_XLMAC_CONF_OFFSET + id * 0x200u;
	u32 lo = readl(base + reg);
	u32 hi = readl(conf + 0x04);

	return ((u64)hi << 32) | lo;
}

static void bcm6858_xlmac_wr64(struct bcm6858_xrdp *priv, u32 port, u32 reg,
			       u64 val)
{
	u32 id = (port >> 2) & 1u;
	void __iomem *base = bcm6858_xlmac_base(priv, port);
	void __iomem *conf = priv->lport + LPORT_XLMAC_CONF_OFFSET + id * 0x200u;

	writel((u32)(val >> 32), conf + 0x00);
	writel((u32)val, base + reg);
	wmb();
}

static u64 bcm6858_mac_sa_val(const u8 *mac)
{
	u64 v = 0;
	unsigned int i;

	/* stock mac_drv_lport.c: mac_addr[5-i] = src[i]; *(u64 *)mac_addr */
	for (i = 0; i < 6; i++)
		v |= (u64)mac[i] << (8 * (5 - i));
	return v;
}

static void bcm6858_stage3_qgphy(struct bcm6858_xrdp *priv)
{
	struct device *dev = priv->dev;
	void __iomem *ctrl = priv->lport + LPORT_CTRL_OFFSET;
	u32 test, qc, st;

	st = readl(ctrl + 0x48);
	qc = readl(ctrl + 0x44);
	test = readl(ctrl + 0x40);
	dev_info(dev,
		 "Stage3 QEGPHY before: TEST_CNTRL=0x%08x CNTRL=0x%08x STATUS=0x%08x PLL_LOCK=%u RCLK_LOCK=0x%x\n",
		 test, qc, st, (st >> 8) & 1u, (st >> 9) & 0xfu);
	if ((st & BIT(8)) && !(qc & (BIT(0) | BIT(6)))) {
		dev_info(dev, "Stage3 QEGPHY already powered/locked; skip init\n");
		return;
	}

	/* stock qgphy_init(): port1 GPHY enabled -> ports_enabled = 0x2 */
	writel((test & ~BIT(0)) | BIT(1), ctrl + 0x40);
	udelay(900);
	qc = readl(ctrl + 0x44) & ~(BIT(6) | BIT(0));
	writel(qc, ctrl + 0x44);
	udelay(900);
	writel(readl(ctrl + 0x44) | BIT(8), ctrl + 0x44);
	udelay(900);
	qc = readl(ctrl + 0x44);
	qc = (qc & ~(0xfu << 1)) | ((~0x2u & 0xfu) << 1);
	writel(qc, ctrl + 0x44);
	udelay(900);
	writel(readl(ctrl + 0x40) & ~BIT(0), ctrl + 0x40);
	udelay(900);
	writel(readl(ctrl + 0x44) & ~BIT(8), ctrl + 0x44);
	udelay(900);
	st = readl(ctrl + 0x48);
	dev_info(dev,
		 "Stage3 QEGPHY after: TEST_CNTRL=0x%08x CNTRL=0x%08x STATUS=0x%08x PLL_LOCK=%u RCLK_LOCK=0x%x\n",
		 readl(ctrl + 0x40), readl(ctrl + 0x44), st, (st >> 8) & 1u,
		 (st >> 9) & 0xfu);
}

static void bcm6858_stage3_port(struct bcm6858_xrdp *priv,
				const struct bcm6858_mp_port *mp, const u8 *mac)
{
	struct device *dev = priv->dev;
	void __iomem *ctrl = priv->lport + LPORT_CTRL_OFFSET;
	void __iomem *mab = priv->lport + LPORT_MAB_OFFSET;
	const u32 port = mp->port;
	u64 sa = bcm6858_mac_sa_val(mac);
	u32 lp, m0, wrr, v;
	u64 r;

	lp = readl(ctrl + 0x00);
	if (port == BCM6858_STAGE3_LAN_PORT) {
		dev_info(dev,
			 "Stage3 LPORT_CNTRL before=0x%08x (GPORT_SEL_1=%u P0_MODE=%u)\n",
			 lp, (lp >> 1) & 1u, (lp >> 8) & 1u);
		v = lp & ~(BIT(1) | BIT(8));
		if (v != lp) {
			writel(v, ctrl + 0x00);
			wmb();
		}
		dev_info(dev, "Stage3 LPORT_CNTRL after=0x%08x\n",
			 readl(ctrl + 0x00));
	} else {
		/* m9w27: LAN2/3 must not touch LPORT_CNTRL (bit1/bit8 = LAN1) */
		dev_info(dev,
			 "Stage3 m9w27 port%u: LPORT_CNTRL=0x%08x (untouched)\n",
			 port, lp);
	}

	if (port == BCM6858_STAGE3_LAN_PORT) {
		bcm6858_stage3_qgphy(priv);
	} else {
		u32 qc = readl(ctrl + 0x44);
		u32 st = readl(ctrl + 0x48);
		u32 tc = readl(ctrl + 0x40);

		/* m9w27: QEGPHY is shared by the 4 ports -> never written here */
		dev_info(dev,
			 "Stage3 m9w27 port%u: QEGPHY untouched (TEST_CNTRL=0x%08x CNTRL=0x%08x STATUS=0x%08x PLL_LOCK=%u)\n",
			 port, tc, qc, st, (st >> 8) & 1u);
	}

	/* LPORT_MAB group0: release this port's GMII tx/rx reset.
	 * m9w27: the WRR p5_weight=1 TDM formula stays LAN1-only; LAN2/3
	 * keep the CFE MAB_TX_WRR=0x11131 untouched. */
	m0 = readl(mab + 0x00);
	wrr = readl(mab + 0x04);
	dev_info(dev, "Stage3 MAB0 port%u before: CNTRL=0x%08x WRR=0x%08x\n",
		 port, m0, wrr);
	m0 &= ~((1u << port) | (1u << (8u + port)));
	if (port == BCM6858_STAGE3_LAN_PORT)
		wrr |= BIT(16) | (1u << (4u + port));
	writel(wrr, mab + 0x04);
	writel(m0, mab + 0x00);
	wmb();
	dev_info(dev, "Stage3 MAB0 port%u after: CNTRL=0x%08x WRR=0x%08x\n",
		 port, readl(mab + 0x00), readl(mab + 0x04));

	dev_info(dev,
		 "Stage3 XLMAC%u before: CTRL=0x%llx MODE=0x%llx TX_CTRL=0x%llx RX_CTRL=0x%llx RX_MAX=0x%llx SA=0x%llx/0x%llx EEE=0x%llx\n",
		 port, bcm6858_xlmac_rd64(priv, port, XLMAC_REG_CTRL),
		 bcm6858_xlmac_rd64(priv, port, XLMAC_REG_MODE),
		 bcm6858_xlmac_rd64(priv, port, XLMAC_REG_TX_CTRL),
		 bcm6858_xlmac_rd64(priv, port, XLMAC_REG_RX_CTRL),
		 bcm6858_xlmac_rd64(priv, port, XLMAC_REG_RX_MAX_SIZE),
		 bcm6858_xlmac_rd64(priv, port, XLMAC_REG_TX_MAC_SA),
		 bcm6858_xlmac_rd64(priv, port, XLMAC_REG_RX_MAC_SA),
		 bcm6858_xlmac_rd64(priv, port, XLMAC_REG_EEE_CTRL));

	/* soft reset pulse first (stock xlmac_init clears soft_reset). */
	r = bcm6858_xlmac_rd64(priv, port, XLMAC_REG_CTRL) & ~(BIT(0) | BIT(1));
	bcm6858_xlmac_wr64(priv, port, XLMAC_REG_CTRL, r | BIT(6));
	udelay(100);
	bcm6858_xlmac_wr64(priv, port, XLMAC_REG_CTRL, r & ~BIT(6));
	udelay(100);

	/* TX_CTRL: crc_mode=CRC_PERPKT(0), pad_en=1, tx_threshold=4 */
	r = bcm6858_xlmac_rd64(priv, port, XLMAC_REG_TX_CTRL);
	r &= ~(0x3ull | (0xfull << 38));
	r |= BIT(4) | ((u64)4 << 38);
	bcm6858_xlmac_wr64(priv, port, XLMAC_REG_TX_CTRL, r);

	/* RX_CTRL: strip_crc=0 */
	r = bcm6858_xlmac_rd64(priv, port, XLMAC_REG_RX_CTRL);
	r &= ~BIT(2);
	bcm6858_xlmac_wr64(priv, port, XLMAC_REG_RX_CTRL, r);

	/* PAUSE_CTRL: no pause frames */
	r = bcm6858_xlmac_rd64(priv, port, XLMAC_REG_PAUSE_CTRL);
	r &= ~(BIT(17) | BIT(18));
	bcm6858_xlmac_wr64(priv, port, XLMAC_REG_PAUSE_CTRL, r);

	/* EEE off */
	r = bcm6858_xlmac_rd64(priv, port, XLMAC_REG_EEE_CTRL);
	r &= ~BIT(0);
	bcm6858_xlmac_wr64(priv, port, XLMAC_REG_EEE_CTRL, r);

	/* RX max size 1522 */
	bcm6858_xlmac_wr64(priv, port, XLMAC_REG_RX_MAX_SIZE, 1522);

	/* MAC SA */
	bcm6858_xlmac_wr64(priv, port, XLMAC_REG_TX_MAC_SA, sa);
	bcm6858_xlmac_wr64(priv, port, XLMAC_REG_RX_MAC_SA, sa);

	/* MODE: speed 1000M (=2), hdr_mode=0, no_sop=0 */
	r = bcm6858_xlmac_rd64(priv, port, XLMAC_REG_MODE);
	r = (r & ~(7ull << 4)) | (2ull << 4);
	bcm6858_xlmac_wr64(priv, port, XLMAC_REG_MODE, r);

	/* enable TX + RX */
	r = bcm6858_xlmac_rd64(priv, port, XLMAC_REG_CTRL);
	bcm6858_xlmac_wr64(priv, port, XLMAC_REG_CTRL, r | BIT(0) | BIT(1));

	dev_info(dev,
		 "Stage3 XLMAC%u after: CTRL=0x%llx MODE=0x%llx TX_CTRL=0x%llx RX_CTRL=0x%llx RX_MAX=0x%llx SA=0x%llx/0x%llx EEE=0x%llx\n",
		 port, bcm6858_xlmac_rd64(priv, port, XLMAC_REG_CTRL),
		 bcm6858_xlmac_rd64(priv, port, XLMAC_REG_MODE),
		 bcm6858_xlmac_rd64(priv, port, XLMAC_REG_TX_CTRL),
		 bcm6858_xlmac_rd64(priv, port, XLMAC_REG_RX_CTRL),
		 bcm6858_xlmac_rd64(priv, port, XLMAC_REG_RX_MAX_SIZE),
		 bcm6858_xlmac_rd64(priv, port, XLMAC_REG_TX_MAC_SA),
		 bcm6858_xlmac_rd64(priv, port, XLMAC_REG_RX_MAC_SA),
		 bcm6858_xlmac_rd64(priv, port, XLMAC_REG_EEE_CTRL));
}

/* m9w27: run stage3 port init for each port enabled in lan_ports. */
static void bcm6858_stage3_lports(struct bcm6858_xrdp *priv)
{
	unsigned int i;
	u8 mac[6];

	dev_info(priv->dev,
		 "m9w27: lan_ports=0x%x tx_lport=%u (enabled: %s%s%s)\n",
		 lan_ports, bcm6858_mp_txlport(),
		 (lan_ports & BIT(1)) ? "LAN1 " : "",
		 (lan_ports & BIT(2)) ? "LAN2 " : "",
		 (lan_ports & BIT(3)) ? "LAN3" : "");
	for (i = 0; i < ARRAY_SIZE(bcm6858_mp_ports); i++) {
		const struct bcm6858_mp_port *mp = &bcm6858_mp_ports[i];

		if (!(lan_ports & BIT(mp->lport_idx)))
			continue;
		bcm6858_mp_mac(mac, mp->lport_idx);
		bcm6858_stage3_port(priv, mp, mac);
	}
}

/* m9w27: read-only confirmation of the LAN2/3 CFE state (no writes). */
static void bcm6858_stage3_tbl_check(struct bcm6858_xrdp *priv)
{
	struct device *dev = priv->dev;
	void __iomem *qm = priv->xrdp + XRDP_OFF_QM;
	void __iomem *dqm = priv->xrdp + BCM6858_DQM_BASE_OFF;
	void __iomem *m0 = bcm6858_rnr_mem_base(priv, 0, 0);
	u32 g0 = BCM6858_QM_GRP_OFF(0);
	unsigned int q;

	dev_info(dev,
		 "m9w27 TBL check: QM g0 RNRC=0x%08x QCFG=0x%08x PD=0x%08x UPD=0x%08x\n",
		 readl(qm + g0 + 0x0), readl(qm + g0 + 0x4),
		 readl(qm + g0 + 0x8), readl(qm + g0 + 0xc));
	for (q = 161; q <= 163; q++) {
		/* m9w33: schedq index is q - 160 (q161->sq1 @0x1808,
		 * q162->sq2 @0x1810, q163->sq3 @0x1818) */
		u32 sq = q - 160u;
		u32 p = readl(qm + 0x6000u + q * 4u);
		u32 w0 = readl(m0 + 0x1800u + sq * 8u);

		dev_info(dev,
			 "m9w27 TBL q%u: DQM CFGB=0x%08x HEAD=%u TAIL=%u PDFIFO_PTR=0x%08x (WR=%u RD=%u) schedq[%u] w0=0x%08x (en=%u bbhq=%u)\n",
			 q, readl(dqm + 0x1fbcu + q * 32u),
			 readl(dqm + 0xfb4u + q * 8u),
			 readl(dqm + 0xfb8u + q * 8u),
			 p, p & 0xfu, (p >> 8) & 0xfu, sq, w0,
			 ((w0 & 0xffu) >> 4) & 1u, (w0 >> 8) & 0x3u);
	}
}

static const struct bcm6858_ds_layout *bcm6858_stage3_detect(struct bcm6858_xrdp *priv)
{
	struct device *dev = priv->dev;
	void __iomem *mem0 = bcm6858_rnr_mem_base(priv, 0, 0);
	void __iomem *mem2 = bcm6858_rnr_mem_base(priv, 0, 2);
	u8 old_flow = readb(mem2 + 0x1302);
	u8 new_flow = readb(mem2 + 0x1f02);

	dev_info(dev, "Stage3 DS detect: core2 flow[0x102]@0x1302=0x%02x @0x1f02=0x%02x\n",
		 old_flow, new_flow);
	dev_info(dev, "Stage3 DS core0 schedq1: %02x %02x %02x %02x %02x %02x %02x %02x basic1: %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x\n",
		 readb(mem0 + 0x1808), readb(mem0 + 0x1809),
		 readb(mem0 + 0x180a), readb(mem0 + 0x180b),
		 readb(mem0 + 0x180c), readb(mem0 + 0x180d),
		 readb(mem0 + 0x180e), readb(mem0 + 0x180f),
		 readb(mem0 + 0x1e10), readb(mem0 + 0x1e11),
		 readb(mem0 + 0x1e12), readb(mem0 + 0x1e13),
		 readb(mem0 + 0x1e14), readb(mem0 + 0x1e18),
		 readb(mem0 + 0x1e19), readb(mem0 + 0x1e1a),
		 readb(mem0 + 0x1e1b), readb(mem0 + 0x1e1c));
	if (old_flow & BIT(7))
		return &bcm6858_ds_old;
	if (new_flow & BIT(7))
		return &bcm6858_ds_new;
	/* Neither valid bit set: fall back to probing the schedq enable layout
	 * (CFE old: byte0 bit4; rdd new: byte1 bit6). */
	if (readb(mem0 + 0x1808) & BIT(4))
		return &bcm6858_ds_old;
	return &bcm6858_ds_new;
}

static void bcm6858_stage3_tables(struct bcm6858_xrdp *priv,
				  const struct bcm6858_ds_layout *lay)
{
	struct device *dev = priv->dev;
	void __iomem *mem0 = bcm6858_rnr_mem_base(priv, 0, 0);
	void __iomem *mem2 = bcm6858_rnr_mem_base(priv, 0, 2);
	static const u8 schedq1[8] = { 0x10, 0x01, 0x01, 0x01, 0x00, 0xff, 0x00, 0x00 };
	static const u8 basic1[16] = {
		0x01, 0x12, 0xff, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	};
	static const u8 bbhq1[4] = { 0x00, 0x02, 0x22, 0x00 };
	void __iomem *thr;
	u32 w, nw;
	u8 fv;
	unsigned int i;

	/* q161 (DS queue idx 1), CFE old runner image0 layout:
	 * byte0=0x10 enable(bit4), byte1=0x01 bbh_queue/chained-sched idx=1,
	 * byte2=0x01 scheduler_index=1, byte3=0x01 qbm=1, byte4=0,
	 * byte5=0xff quantum=255, deficit BE16=0. */
	for (i = 0; i < 8; i++)
		writeb(schedq1[i], mem0 + lay->mem0_schedq + 8u + i);
	for (i = 0; i < 16; i++)
		writeb(basic1[i], mem0 + lay->mem0_basic + 16u + i);
	for (i = 0; i < 4; i++)
		writeb(bbhq1[i], mem0 + lay->mem0_bbhq + 4u + i);

	fv = readb(mem2 + lay->mem2_flow + 0x102);
	if (!(fv & BIT(7)))
		writeb(fv | BIT(7), mem2 + lay->mem2_flow + 0x102);

	thr = mem2 + lay->mem2_thresh +
	      (BCM6858_STAGE3_FIRST_Q >> 5) * 4u;
	w = bcm6858_be32_read(thr);
	nw = w | BIT(BCM6858_STAGE3_FIRST_Q & 0x1fu);
	if (nw != w)
		bcm6858_be32_write(nw, thr);
	wmb();

	dev_info(dev, "Stage3 DS[%s] core0 schedq1=%02x %02x %02x %02x %02x %02x %02x %02x basic1=%02x %02x %02x %02x %02x %02x %02x %02x %02x %02x bbhq1=%02x %02x %02x %02x\n",
		 lay->name,
		 readb(mem0 + lay->mem0_schedq + 0x08), readb(mem0 + lay->mem0_schedq + 0x09),
		 readb(mem0 + lay->mem0_schedq + 0x0a), readb(mem0 + lay->mem0_schedq + 0x0b),
		 readb(mem0 + lay->mem0_schedq + 0x0c), readb(mem0 + lay->mem0_schedq + 0x0d),
		 readb(mem0 + lay->mem0_schedq + 0x0e), readb(mem0 + lay->mem0_schedq + 0x0f),
		 readb(mem0 + lay->mem0_basic + 0x10), readb(mem0 + lay->mem0_basic + 0x11),
		 readb(mem0 + lay->mem0_basic + 0x12), readb(mem0 + lay->mem0_basic + 0x13),
		 readb(mem0 + lay->mem0_basic + 0x14), readb(mem0 + lay->mem0_basic + 0x15),
		 readb(mem0 + lay->mem0_basic + 0x16), readb(mem0 + lay->mem0_basic + 0x17),
		 readb(mem0 + lay->mem0_basic + 0x18), readb(mem0 + lay->mem0_basic + 0x19),
		 readb(mem0 + lay->mem0_bbhq + 0x04), readb(mem0 + lay->mem0_bbhq + 0x05),
		 readb(mem0 + lay->mem0_bbhq + 0x06), readb(mem0 + lay->mem0_bbhq + 0x07));
	dev_info(dev, "Stage3 DS[%s] core2 flow[0x102]@+0x%x=0x%02x thresh[q161]@+0x%x raw=0x%08x->0x%08x\n",
		 lay->name, lay->mem2_flow + 0x102,
		 readb(mem2 + lay->mem2_flow + 0x102),
		 lay->mem2_thresh + (BCM6858_STAGE3_FIRST_Q >> 5) * 4u,
		 w, bcm6858_be32_read(thr));
}

static void bcm6858_stage3_qm(struct bcm6858_xrdp *priv,
			      const struct bcm6858_ds_layout *lay)
{
	struct device *dev = priv->dev;
	void __iomem *qm = priv->xrdp + XRDP_OFF_QM;
	u32 g4 = BCM6858_QM_GRP_OFF(4);
	u32 g5 = BCM6858_QM_GRP_OFF(5);

	dev_info(dev, "Stage3 QM runner BEFORE: g4=0x%08x/0x%08x/0x%08x/0x%08x g5=0x%08x/0x%08x/0x%08x/0x%08x\n",
		 readl(qm + g4 + 0x0), readl(qm + g4 + 0x4),
		 readl(qm + g4 + 0x8), readl(qm + g4 + 0xc),
		 readl(qm + g5 + 0x0), readl(qm + g5 + 0x4),
		 readl(qm + g5 + 0x8), readl(qm + g5 + 0xc));

	/* FIFO tables first, then queue range, then RNR_CONFIG last (enable). */
	writel(lay->g4_pdfifo, qm + g4 + 0x8);
	writel(lay->g4_upd, qm + g4 + 0xc);
	writel(0x01010101u, qm + g4 + 0x4);	/* q 257..257 */
	writel(0x00010002u, qm + g4 + 0x0);	/* bb=2, task=0, en=1 */
	writel(lay->g5_pdfifo, qm + g5 + 0x8);
	writel(lay->g5_upd, qm + g5 + 0xc);
	writel(0x01020102u, qm + g5 + 0x4);	/* q 258..258 */
	writel(0x00010102u, qm + g5 + 0x0);	/* bb=2, task=1, en=1 */
	wmb();

	dev_info(dev, "Stage3 QM runner AFTER[%s]: g4=0x%08x/0x%08x/0x%08x/0x%08x g5=0x%08x/0x%08x/0x%08x/0x%08x\n",
		 lay->name,
		 readl(qm + g4 + 0x0), readl(qm + g4 + 0x4),
		 readl(qm + g4 + 0x8), readl(qm + g4 + 0xc),
		 readl(qm + g5 + 0x0), readl(qm + g5 + 0x4),
		 readl(qm + g5 + 0x8), readl(qm + g5 + 0xc));
}

static void bcm6858_stage3_quad_prepare(struct bcm6858_xrdp *priv)
{
	static const u16 quad_devs[4] = { 0x10e, 0x10f, 0x110, 0x111 };
	struct device *dev = priv->dev;
	u32 ready = 0;
	unsigned int i;

	if (!priv->procmon) {
		bcm6858_quad_ready = 0xf;
		dev_warn(dev, "Stage3 BPCM unavailable; assume quad mask 0xf\n");
		return;
	}
	for (i = 0; i < 4; i++) {
		u16 d = quad_devs[i];
		u32 zc = 0, sr = 0, w;
		int rc, attempt;
		int retry;

		rc = -EIO;
		for (retry = 0; retry < 5; retry++) {
			rc = bcm6858_bpcm_xfer(priv, d, BPCM_REG_ZONE(0), &zc,
					       false);
			rc |= bcm6858_bpcm_xfer(priv, d, BPCM_REG_SR_CONTROL,
						&sr, false);
			if (!rc)
				break;
			msleep(5);
		}
		if (!rc && (zc & BPCM_ZONE_PWR_ON_STATE) &&
		    (zc & BPCM_ZONE_RESET_STATE)) {
			for (attempt = 0; attempt < 3 &&
			     (zc & BPCM_ZONE_RESET_STATE); attempt++) {
				w = sr & ~0xffu;
				rc = bcm6858_bpcm_xfer(priv, d,
						       BPCM_REG_SR_CONTROL,
						       &w, true);
				udelay(100);
				if (!rc) {
					rc = bcm6858_bpcm_xfer(priv, d,
							BPCM_REG_SR_CONTROL,
							&sr, false);
					w = sr | 0xffu;
					rc |= bcm6858_bpcm_xfer(priv, d,
							BPCM_REG_SR_CONTROL,
							&w, true);
					udelay(100);
				}
				rc |= bcm6858_bpcm_xfer(priv, d, BPCM_REG_ZONE(0),
							&zc, false);
			}
		}
		if (rc) {
			dev_warn(dev, "Stage3 BPCM QUAD%u read/write failed rc=%d\n",
				 i, rc);
			continue;
		}
		if ((zc & BPCM_ZONE_PWR_ON_STATE) &&
		    !(zc & BPCM_ZONE_RESET_STATE))
			ready |= BIT(i);
		dev_info(dev,
			 "Stage3 BPCM QUAD%u: zone0=0x%08x ON=%u reset_state=%u sr=0x%08x ready=%u\n",
			 i, zc, (zc >> 26) & 1u, (zc >> 31) & 1u, sr,
			 !!(ready & BIT(i)));
	}
	/*
	 * m9z7: BPCM status is advisory for a quad that CFE already booted
	 * from.  Any runner core with GLOBAL_CTRL.EN=1 proves the quad is
	 * powered/clocked, so never let a transient BPCM failure skip its
	 * DDR/UBUS relocation (that mismatch wedged TX after a few frames).
	 */
	for (i = 0; i < 4; i++) {
		u32 gctrl = 0;
		unsigned int c;

		for (c = 0; c < 4; c++)
			gctrl |= readl(bcm6858_rnr_reg_base(priv, i, c) +
				       RNR_REG_GLOBAL_CTRL);
		if ((gctrl & 1u) && !(ready & BIT(i))) {
			dev_warn(dev,
				 "Stage3 RC_QUAD%u: BPCM not ready but runner EN=1; forcing ready\n",
				 i);
			ready |= BIT(i);
		}
	}
	bcm6858_quad_ready = ready;
	dev_info(dev, "Stage3 RC_QUAD ready mask=0x%x\n", ready);
}

static void bcm6858_arp_build(u8 *p, const u8 *smac)
{
	unsigned int i;

	memset(p, 0, 60);
	for (i = 0; i < 6; i++)
		p[i] = 0xff;
	memcpy(p + 6, smac, 6);
	p[12] = 0x08; p[13] = 0x06;		/* EtherType ARP */
	p[14] = 0x00; p[15] = 0x01;		/* htype 1 */
	p[16] = 0x08; p[17] = 0x00;		/* ptype IPv4 */
	p[18] = 6; p[19] = 4;			/* hlen, plen */
	p[20] = 0x00; p[21] = 0x01;		/* opcode request */
	memcpy(p + 22, smac, 6);
	p[28] = (BCM6858_STAGE3_BOARD_IP >> 24) & 0xff;
	p[29] = (BCM6858_STAGE3_BOARD_IP >> 16) & 0xff;
	p[30] = (BCM6858_STAGE3_BOARD_IP >> 8) & 0xff;
	p[31] = BCM6858_STAGE3_BOARD_IP & 0xff;
	p[38] = (BCM6858_STAGE3_TARGET_IP >> 24) & 0xff;
	p[39] = (BCM6858_STAGE3_TARGET_IP >> 16) & 0xff;
	p[40] = (BCM6858_STAGE3_TARGET_IP >> 8) & 0xff;
	p[41] = BCM6858_STAGE3_TARGET_IP & 0xff;
}

static void bcm6858_stage3_ring_dump(struct bcm6858_xrdp *priv,
				     const char *tag)
{
	struct device *dev = priv->dev;
	void __iomem *mem2 = bcm6858_rnr_mem_base(priv, 0, 2);
	void __iomem *ring = mem2 + 0x1380;
	void __iomem *r2 = bcm6858_rnr_reg_base(priv, 0, 2);
	char line[128];
	unsigned int i, j;
	int n = 0;

	dev_info(dev,
		 "Stage3 RING[%s] core2: EN=%u PC=0x%08x CFG_CPU_WAKEUP=0x%08x ring@%p\n",
		 tag, readl(r2 + RNR_REG_GLOBAL_CTRL) & 1u,
		 readl(r2 + RNR_REG_PC_STS), readl(r2 + RNR_REG_CPU_WAKEUP),
		 ring);
	for (i = 0; i < 8; i++) {
		n = snprintf(line, sizeof(line), "Stage3 RING[%s] e%u:", tag, i);
		for (j = 0; j < 16 && n < (int)sizeof(line) - 4; j++)
			n += snprintf(line + n, sizeof(line) - n, " %02x",
				      readb(ring + i * 16 + j));
		dev_info(dev, "%s\n", line);
	}
}

static int bcm6858_stage3_send_arp(struct bcm6858_xrdp *priv, unsigned int seq)
{
	static unsigned int next_slot = 4; /* CFE ring consumer pointer at handoff */
	struct device *dev = priv->dev;
	void __iomem *qm = priv->xrdp + XRDP_OFF_QM;
	void __iomem *dqm = priv->xrdp + BCM6858_DQM_BASE_OFF;
	void __iomem *fpm = priv->xrdp + XRDP_OFF_FPM;
	void __iomem *tx = bcm6858_bbh_tx_inst(priv, BCM6858_STAGE3_LAN_PORT);
	void __iomem *mem2 = bcm6858_rnr_mem_base(priv, 0, 2);
	void __iomem *ring = mem2 + 0x1380;	/* IMAGE_2_CPU_TX_RING (old) */
	void __iomem *r0 = bcm6858_rnr_reg_base(priv, 0, 0);
	void __iomem *r2 = bcm6858_rnr_reg_base(priv, 0, 2);
	const u32 len = 60;
	u32 raw, idx, bn, abs0, abs1, w0, w1, valid, poll, wk, wk_new;
	u32 push_b, pop_b, tok_b, t0, t0_after;
	u64 paddr;
	u8 *p, desc[16], dv;
	unsigned int slot, i, attempt;
	int woken = 0;
	int consumed = 0;
	int rc = 0;

	if (!tx)
		return -ENODEV;

	raw = readl(fpm + BCM6858_FPM_POOL4_ALLOC_OFF);
	idx = (raw >> 12) & 0x1ffffu;
	bn = (((raw >> 29) & 1u) << 16) | (idx & 0xffffu);
	if (!(raw & BIT(31))) {
		dev_warn(dev, "Stage3 TX seq%u: FPM pool4 token invalid raw=0x%08x\n",
			 seq, raw);
		return -EAGAIN;
	}
	/* m9w9: FPM pool4 token buffer size on this board is 256 B */
	paddr = bcm6858_fpm_phys + (u64)bn * 256ULL;
	if (paddr + len > bcm6858_fpm_phys + bcm6858_fpm_size) {
		dev_warn(dev, "Stage3 TX seq%u: token 0x%llx outside pool\n", seq,
			 (unsigned long long)paddr);
		rc = -EINVAL;
		goto out_free;
	}
	p = phys_to_virt(paddr);
	bcm6858_arp_build(p, priv->st3_mac);
	dcache_clean_poc((unsigned long)p, (unsigned long)(p + len));

	/* Old CFE runner image2 expects big-endian multi-byte fields in the
	 * CPU TX descriptor (old access_macros swap on LE host):
	 * word0 bits31 valid, bits22-30 first_level_q, bits0-21 abs_data1;
	 * word1 bits14-31 abs_data0, bits0-13 packet_length;
	 * byte8 bits4 do_not_recycle | bit2 lan; byte10 bit4 sbpm_copy;
	 * byte12 bit5 abs.  LAN=1, abs=1, sbpm_copy=1, do_not_recycle=1. */
	abs0 = (u32)(paddr & 0x3ffffULL);
	abs1 = (u32)((paddr >> 18) & 0x3fffffULL);
	w0 = BIT(31) | ((BCM6858_STAGE3_FIRST_Q & 0x1ffu) << 22) |
	     (abs1 & 0x3fffffu);
	w1 = ((abs0 & 0x3ffffu) << 14) | (len & 0x3fffu);
	desc[0] = w0 >> 24; desc[1] = w0 >> 16; desc[2] = w0 >> 8;
	desc[3] = w0;
	desc[4] = w1 >> 24; desc[5] = w1 >> 16; desc[6] = w1 >> 8;
	desc[7] = w1;
	desc[8] = 0x14;		/* DO_NOT_RECYCLE(0x10) | LAN(0x04) */
	desc[9] = 0x00;
	desc[10] = 0x10;	/* SBPM_COPY */
	desc[11] = 0x00;
	desc[12] = 0x20;	/* ABS */
	desc[13] = 0x00;
	desc[14] = 0x00;
	desc[15] = 0x00;

	push_b = readl(dqm + 0x1c);
	pop_b = readl(dqm + 0x20);
	tok_b = readl(dqm + 0x18);
	t0 = readl(qm + BCM6858_QM_TOTAL_VALID_CNT +
		   (2u * BCM6858_STAGE3_Q) * 4u);
	dev_info(dev,
		 "Stage3 TX seq%u RING -> LAN1: bn=0x%x len=%u next_slot=%u paddr=0x%llx abs0=0x%x abs1=0x%x desc=%02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x\n",
		 seq, bn, len, next_slot & 7u, (unsigned long long)paddr, abs0, abs1,
		 desc[0], desc[1], desc[2], desc[3], desc[4], desc[5],
		 desc[6], desc[7], desc[8], desc[9], desc[10], desc[11],
		 desc[12], desc[13], desc[14], desc[15]);

	/* Old CFE fw2 thread 3 polls the ring from its own pointer. Try the
	 * expected slot first, then walk the 8 slots until one is consumed. */
	slot = next_slot & 7u;
	for (attempt = 0; attempt < 8 && !consumed; attempt++) {
		slot = (next_slot + attempt) & 7u;
		valid = readb(ring + slot * 16) & 0x80;
		if (valid)
			continue;
		for (i = 0; i < 16; i++)
			writeb(desc[i], ring + slot * 16 + i);
		wmb();
		for (poll = 0; poll < 60; poll++) {
			usleep_range(500, 700);
			dv = readb(ring + slot * 16);
			if (!(dv & 0x80)) {
				consumed = 1;
				break;
			}
		}
		if (!consumed && !woken) {
			woken = 1;
			wk = readl(r2 + RNR_REG_CPU_WAKEUP);
			wk_new = (wk & ~0xfu) | 3u;
			writel(wk_new, r2 + RNR_REG_CPU_WAKEUP);
			wmb();
			dev_info(dev,
				 "Stage3 TX seq%u RING poke thread3 slot %u: WAKE 0x%08x -> 0x%08x rb=0x%08x\n",
				 seq, slot, wk, wk_new,
				 readl(r2 + RNR_REG_CPU_WAKEUP));
			for (poll = 0; poll < 120; poll++) {
				usleep_range(500, 700);
				dv = readb(ring + slot * 16);
				if (!(dv & 0x80)) {
					consumed = 1;
					break;
				}
			}
		}
	}
	if (consumed)
		next_slot = (slot + 1) & 7u;
	mdelay(2);
	dv = readb(ring + slot * 16);
	t0_after = readl(qm + BCM6858_QM_TOTAL_VALID_CNT +
			 (2u * BCM6858_STAGE3_Q) * 4u);
	dev_info(dev,
		 "Stage3 TX seq%u RING result: consumed=%u slot=%u dv=0x%02x polls=%u next_slot=%u core0 PC=0x%08x core1 PC=0x%08x core2 EN=%u PC=0x%08x WAKEUP=0x%08x | DQM tok=%+d push=%+d pop=%+d TXTOTAL=0x%08x->0x%08x\n",
		 seq, consumed, slot, dv, poll, next_slot & 7u,
		 readl(r0 + RNR_REG_PC_STS),
		 readl(bcm6858_rnr_reg_base(priv, 0, 1) + RNR_REG_PC_STS),
		 readl(r2 + RNR_REG_GLOBAL_CTRL) & 1u,
		 readl(r2 + RNR_REG_PC_STS), readl(r2 + RNR_REG_CPU_WAKEUP),
		 (int)(readl(dqm + 0x18) - tok_b),
		 (int)(readl(dqm + 0x1c) - push_b),
		 (int)(readl(dqm + 0x20) - pop_b), t0, t0_after);
	dev_info(dev,
		 "Stage3 TX seq%u BBH_TX1: DDRTM=0x%08x_%08x PDBASE=0x%08x PDSIZE=0x%08x BBROUTE=0x%08x RNRCFG_1=0x%08x RNRCFG_2=0x%08x DFIFO=0x%08x\n",
		 seq, readl(tx + 0x34), readl(tx + 0x2c),
		 readl(tx + 0x400), readl(tx + 0x450), readl(tx + 0x44),
		 readl(tx + 0x10), readl(tx + 0x18), readl(tx + 0x3c));
	dev_info(dev,
		 "Stage3 TX seq%u BBH_TX1 DBG: SRAMPD=%08x DDRPD=%08x PDDROP=%08x STSCNT=%08x STSDROP=%08x MSGCNT=%08x MSGDROP=%08x GETNEXTNULL=%08x FLUSHPKTS=%08x LENERR=%08x AGGRLENERR=%08x\n",
		 seq, readl(tx + 0x700), readl(tx + 0x704), readl(tx + 0x708),
		 readl(tx + 0x710), readl(tx + 0x714), readl(tx + 0x718),
		 readl(tx + 0x71c), readl(tx + 0x720), readl(tx + 0x724),
		 readl(tx + 0x728), readl(tx + 0x72c));
	dev_info(dev,
		 "Stage3 TX seq%u BBH_TX1 DBG2: SRAMPKT=%08x DDRPKT=%08x SRAMBYTE=%08x DDRBYTE=%08x SWRDEN=%08x SWRDADDR=%08x SWRDDATA=%08x DBGOUT=%08x\n",
		 seq, readl(tx + 0x730), readl(tx + 0x734), readl(tx + 0x738),
		 readl(tx + 0x73c), readl(tx + 0x740), readl(tx + 0x744),
		 readl(tx + 0x748), readl(tx + 0x750));
	if (!consumed)
		rc = -EIO;
out_free:
	writel(BIT(31) | (((raw >> 29) & 1u) << 29) |
	       ((idx & 0x1ffffu) << 12) | (len & 0xfffu),
	       fpm + BCM6858_FPM_POOL4_ALLOC_OFF);
	wmb();
	return rc;
}

static void bcm6858_stage3_arp_work(struct work_struct *work)
{
	struct bcm6858_xrdp *priv = container_of(work, struct bcm6858_xrdp,
						 arp_work.work);

	if (priv->stopping || !priv->arp_left)
		return;
	bcm6858_stage3_send_arp(priv, ++priv->arp_seq);
	priv->arp_left--;
	if (priv->arp_left && !priv->stopping)
		schedule_delayed_work(&priv->arp_work,
				      msecs_to_jiffies(stage3_arp_ms));
}

/* ------------------------------------------------------------------------- */
/* Stage3b m9w: read-only RX state probe                                      */
/* ------------------------------------------------------------------------- */

#define BCM6858_RXPROBE_M1_RING0	0x3000u
#define BCM6858_RXPROBE_M1_FEED		0x0ce0u
#define BCM6858_RXPROBE_M1_FLOW295	0x024eu
#define BCM6858_RXPROBE_M1_IC_METER	0x0800u
#define BCM6858_RXPROBE_M1_IC_TIMER	0x0bf0u
#define BCM6858_CFE_RDD_PHYS		0x01000000ull
#define BCM6858_CFE_RDD_SIZE		0x03000000ull

/*
 * m9w15: frame-size limits (large-frame support, up to 1500/1518 B).
 *  - TX: CFE's old CPU_TX ring (rdd_cpu_tx_ring.c) sets
 *    RDD_CPU_TX_MAX_BUF_SIZE = 2048 and rejects length >= 2048, and gives
 *    every ring slot its own 2048 B DDR buffer.  Our per-slot buffers are
 *    2048 B DDR allocations (tx_buf[]) and the descriptor's packet_length
 *    field is 14 bits wide.  Nothing in the ring or in BBH_TX caps a frame
 *    at 512 B: the old cap was a leftover from the FPM pool4 (256 B) era.
 *  - RX: the CFE-stock feed-ring host buffers are 0x6c0 (1728) B apart
 *    (e.g. 0x12778c0, 0x1277f80, 0x1278640; stride 0x6c0), so the stock
 *    runner firmware can deliver frames up to 1728 B into ring0.
 */
#define BCM6858_TX_FRAME_MAX		2047u
#define BCM6858_RX_BUF_LIMIT		1728u

static void bcm6858_rxprobe_desc(struct device *dev, const char *tag,
				 const char *name, void __iomem *base)
{
	u32 w0 = be32_to_cpu(readl(base + 0));
	u32 w1 = be32_to_cpu(readl(base + 4));
	u32 w2 = be32_to_cpu(readl(base + 8));
	u32 w3 = be32_to_cpu(readl(base + 12));
	u32 size = (w0 >> 27) & 0x1fu;
	u32 num = (w0 >> 16) & 0x7ffu;
	u32 irq = w0 & 0xffffu;
	u32 drop = (w1 >> 16) & 0xffffu;
	u32 widx = w1 & 0xffffu;
	u32 ridx = (w3 >> 16) & 0xffffu;
	u64 baseaddr = ((u64)(w3 & 0xffu) << 32) | w2;

	dev_info(dev,
		 "RXPROBE[%s] %s: raw=%08x %08x %08x %08x | size=%u num=%u irq=%u drop=%u widx=%u ridx=%u lowprio=%u base=0x%llx\n",
		 tag, name, w0, w1, w2, w3, size, num, irq, drop, widx, ridx,
		 (w3 >> 8) & 0xffu, (unsigned long long)baseaddr);
}

/*
 * m9x: walk the live CFE CPU RX ring 0 and feed ring (core1 MEM ring
 * descriptor table) via the CFE reserved-memory window and log decoded
 * descriptors plus the first bytes of each received frame.
 */
static void bcm6858_rxprobe_walk(struct bcm6858_xrdp *priv, const char *tag)
{
	struct device *dev = priv->dev;
	void __iomem *m1 = bcm6858_rnr_mem_base(priv, 0, 1);
	void __iomem *r0d = m1 + BCM6858_RXPROBE_M1_RING0;
	void __iomem *fd = m1 + BCM6858_RXPROBE_M1_FEED;
	u64 r0off = BCM6858_CFE_RDD_PHYS;
	u32 r0w0, r0num, fw0, fnum;
	u64 r0base, fbase;
	u16 r0wi, r0ri, fwi, fri;
	unsigned int k;

	if (!priv->rdd) {
		dev_info(dev, "RXPROBE[%s] no CFE RDD mapping\n", tag);
		return;
	}
	r0w0 = be32_to_cpu(readl(r0d + 0));
	r0base = be32_to_cpu(readl(r0d + 8)) | ((u64)readb(r0d + 15) << 32);
	r0num = ((r0w0 >> 16) & 0x7ffu) << 5;
	r0wi = be16_to_cpu(readw(r0d + 6));
	r0ri = be16_to_cpu(readw(r0d + 12));
	fw0 = be32_to_cpu(readl(fd + 0));
	fbase = be32_to_cpu(readl(fd + 8)) | ((u64)readb(fd + 15) << 32);
	fnum = ((fw0 >> 16) & 0x7ffu) << 6;
	fwi = be16_to_cpu(readw(fd + 6));
	fri = be16_to_cpu(readw(fd + 12));

	dev_info(dev,
		 "RXPROBE[%s] WALK ring0 base=0x%08x num=%u widx=%u ridx=%u | feed base=0x%08x num=%u widx=%u ridx=%u\n",
		 tag, (u32)r0base, r0num, r0wi, r0ri, (u32)fbase, fnum, fwi, fri);

	for (k = 0; k < 16 && r0num; k++) {
		u32 idx = (r0ri + k) % r0num;
		u8 b[16];
		u32 lo, flow, plen, off, hi;
		u64 ptr;
		char raw[40];
		int j;

		if (k && idx == r0wi)
			break;
		if (r0base < r0off ||
		    r0base + (u64)r0num * 16 > r0off + BCM6858_CFE_RDD_SIZE)
			break;
		for (j = 0; j < 16; j++)
			b[j] = readb(priv->rdd + (r0base - r0off) +
				     (u64)idx * 16 + j);
		scnprintf(raw, sizeof(raw),
			  "%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x",
			  b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7],
			  b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
		lo = ((u32)b[0] << 24) | ((u32)b[1] << 16) |
		     ((u32)b[2] << 8) | b[3];
		hi = b[4];
		ptr = (u64)lo | ((u64)hi << 32);
		plen = ((((u32)b[6] << 8) | b[7]) >> 2) & 0x3fff;
		off = ((u32)(b[10] & 0x1f) << 2) | (b[11] >> 6);
		flow = ((((u32)b[8] << 24) | ((u32)b[9] << 16) |
			 ((u32)b[10] << 8) | b[11]) >> 13) & 0xfff;
		dev_info(dev,
			 "RXPROBE[%s] R0[%u] raw=%s abs=%u plen=%u ptr=0x%llx hi=%02x lan=%u vp=%u flow=%u off=%u rsn=%u exc=%u offl=%u uc=%u meta=%02x%02x\n",
			 tag, idx, raw, b[5] & 1, plen, ptr, hi,
			 b[8] >> 7, (b[8] >> 1) & 0x1f, flow, off,
			 b[11] & 0x3f, b[12] >> 7, (b[12] >> 6) & 1,
			 (b[12] >> 5) & 1, b[14], b[15]);
		if (ptr >= r0off && ptr + 512 <= r0off + BCM6858_CFE_RDD_SIZE &&
		    plen >= 14 && plen <= 256 && off + plen <= 512) {
			u64 p = ptr - r0off + off;
			u32 l = plen < 46 ? plen : 46;
			char ph[120];
			int n = 0;

			for (j = 0; j < (int)l && n < 110; j++)
				n += scnprintf(ph + n, sizeof(ph) - n, "%02x",
					       readb(priv->rdd + p + j));
			dev_info(dev,
				 "RXPROBE[%s] R0[%u] PAY ether=%02x%02x b[0..%u]=%s\n",
				 tag, idx, readb(priv->rdd + p + 12),
				 readb(priv->rdd + p + 13), l, ph);
		}
	}
	for (k = 0; k < 4 && fnum; k++) {
		u32 idx = k == 0 ? fri : (k < 3 ? (fri + k) % fnum : fwi);
		u8 b[8];
		u32 lo;
		int j;

		if (fbase < r0off ||
		    fbase + (u64)fnum * 8 > r0off + BCM6858_CFE_RDD_SIZE)
			break;
		for (j = 0; j < 8; j++)
			b[j] = readb(priv->rdd + (fbase - r0off) +
				     (u64)idx * 8 + j);
		lo = ((u32)b[0] << 24) | ((u32)b[1] << 16) |
		     ((u32)b[2] << 8) | b[3];
		dev_info(dev,
			 "RXPROBE[%s] FEED[%u] raw=%02x%02x%02x%02x%02x%02x%02x%02x ptr=0x%x hi=%02x abs=%u\n",
			 tag, idx, b[0], b[1], b[2], b[3], b[4], b[5],
			 b[6], b[7], lo, b[7], b[6] & 1);
	}
}

static void bcm6858_stage3_rx_dump(struct bcm6858_xrdp *priv, const char *tag)
{
	struct device *dev = priv->dev;
	void __iomem *m1 = bcm6858_rnr_mem_base(priv, 0, 1);
	void __iomem *qm = priv->xrdp + XRDP_OFF_QM;
	void __iomem *dqm = priv->xrdp + BCM6858_DQM_BASE_OFF;
	void __iomem *u = priv->xrdp + XRDP_OFF_UBUS_SLV;
	void __iomem *rx = priv->bbh_rx;
	unsigned int c;
	u32 d0, d1;
	u16 flow;
	int i;

	for (c = 0; c < 3; c++) {
		void __iomem *r = bcm6858_rnr_reg_base(priv, 0, c);
		u32 gc = readl(r + RNR_REG_GLOBAL_CTRL);

		dev_info(dev,
			 "RXPROBE[%s] RNR core%u GCTRL=0x%08x EN=%u PC=0x%08x PROF=0x%08x WAKEUP=0x%08x\n",
			 tag, c, gc, gc & 1u,
			 readl(r + RNR_REG_PC_STS),
			 readl(r + RNR_REG_PROFILING_STS),
			 readl(r + RNR_REG_CPU_WAKEUP));
	}

	flow = be16_to_cpu(readw(m1 + BCM6858_RXPROBE_M1_FLOW295));
	bcm6858_rxprobe_desc(dev, tag, "ring0@m1+0x3000", m1 + BCM6858_RXPROBE_M1_RING0);
	bcm6858_rxprobe_desc(dev, tag, "feed@m1+0x0ce0", m1 + BCM6858_RXPROBE_M1_FEED);

	d0 = be32_to_cpu(readl(m1 + 0x0c20));
	d1 = be32_to_cpu(readl(m1 + 0x0c24));
	dev_info(dev,
		 "RXPROBE[%s] FLOW295=0x%04x VPORT2CPU[0..3]=%02x %02x %02x %02x [9]=%02x REASON2TC0=0x%08x REASON2TC1=0x%08x TC2RXQ=0x%08x\n",
		 tag, flow, readb(m1 + 0x0d00), readb(m1 + 0x0d01),
		 readb(m1 + 0x0d02), readb(m1 + 0x0d03), readb(m1 + 0x0d09),
		 d0, d1, be32_to_cpu(readl(m1 + 0x0c60)));

	dev_info(dev,
		 "RXPROBE[%s] FEED_TH=%u IC_TIMER=%u IC_CNT0=%u IC_MAX0=%u RNR_INT_CTRL=0x%08x RNR_INT_MASK=0x%08x\n",
		 tag, be16_to_cpu(readw(m1 + 0x0d4a)),
		 be32_to_cpu(readl(m1 + BCM6858_RXPROBE_M1_IC_TIMER)),
		 be32_to_cpu(readl(m1 + BCM6858_RXPROBE_M1_IC_METER)),
		 be32_to_cpu(readl(m1 + BCM6858_RXPROBE_M1_IC_METER + 4)),
		 readl(bcm6858_rnr_reg_base(priv, 0, 1) + RNR_REG_INT_CTRL),
		 readl(bcm6858_rnr_reg_base(priv, 0, 1) + RNR_REG_INT_MASK));

	dev_info(dev,
		 "RXPROBE[%s] BBH_RX: BBCFG=0x%08x DISPVIQ=0x%08x ENABLE=0x%08x SBPMCFG=0x%08x MACMODE=0x%08x RXRSTRST=0x%08x RXDBGSEL=0x%08x NONETH=0x%08x PERFLOWTH=0x%08x\n",
		 tag, readl(rx + 0x00), readl(rx + 0x04), readl(rx + 0x3c),
		 readl(rx + 0x64), readl(rx + 0x60), readl(rx + 0x68),
		 readl(rx + 0x6c), readl(rx + 0x74), readl(rx + 0x48));

	for (c = 3; c <= 8; c += 5) {
		void __iomem *g = qm + 0x300u + c * 0x10u;

		dev_info(dev,
			 "RXPROBE[%s] QM g%u: RNRC=0x%08x QCFG=0x%08x PD=0x%08x UPD=0x%08x\n",
			 tag, c, readl(g + 0), readl(g + 4), readl(g + 8),
			 readl(g + 12));
	}
	for (i = 0; i < 2; i++) {
		u32 q = i ? 268u : 256u;
		u32 t0 = bcm6858_qm_cnt_word(qm, BCM6858_QM_TOTAL_VALID_CNT, q, 0);
		u32 t1 = bcm6858_qm_cnt_word(qm, BCM6858_QM_TOTAL_VALID_CNT, q, 1);
		u32 v0 = bcm6858_qm_cnt_word(qm, BCM6858_QM_DQM_VALID_CNT, q, 0);
		u32 v1 = bcm6858_qm_cnt_word(qm, BCM6858_QM_DQM_VALID_CNT, q, 1);

		dev_info(dev,
			 "RXPROBE[%s] QM q%u: TOTAL word0=%08x word1=%08x DQMV word0=%08x word1=%08x\n",
			 tag, q, t0, t1, v0, v1);
	}

	dev_info(dev,
		 "RXPROBE[%s] DQM: tok=%u push=%u pop=%u | UBUS ISR=0x%08x ISM=0x%08x IER=0x%08x ITR=0x%08x\n",
		 tag, readl(dqm + 0x18), readl(dqm + 0x1c), readl(dqm + 0x20),
		 readl(u + 0x80), readl(u + 0x84), readl(u + 0x88),
		 readl(u + 0x8c));
	if (priv->netdev)
		dev_info(dev,
			 "RXPROBE[%s] M9Y netdev=%s rx_pkts=%lu rx_bytes=%lu tx_pkts=%lu tx_bytes=%lu tx_drop=%lu rx_drop=%lu rx_drained=%u polls=%u events=%u errs=%u hold=%u/%u hold_full=%u\n",
			 tag, priv->netdev->name,
			 (unsigned long)priv->netdev->stats.rx_packets,
			 (unsigned long)priv->netdev->stats.rx_bytes,
			 (unsigned long)priv->netdev->stats.tx_packets,
			 (unsigned long)priv->netdev->stats.tx_bytes,
			 (unsigned long)priv->netdev->stats.tx_dropped,
			 (unsigned long)priv->netdev->stats.rx_dropped,
			 priv->rx_drained, priv->rx_polls, priv->rx_events,
			 priv->rx_errs, priv->rx_hold_n,
			 (unsigned int)ARRAY_SIZE(priv->rx_hold),
			 priv->rx_hold_full);
	bcm6858_rxprobe_walk(priv, tag);
}

/*
 * m9z4: full BBH_TX1 + DQM + QM-DQM-status dump to compare good and bad
 * boots (TX occasionally stalls in boot state; RX always works).
 */
/*
 * m9w33a: dump every BBH_TX instance (inst = lport: 1 @0x82d04000,
 * 2 @0x82d08000, 3 @0x82d0c000) instead of only instance 1.
 */
static void bcm6858_btx_dump(struct bcm6858_xrdp *priv, const char *tag)
{
	struct device *dev = priv->dev;
	void __iomem *qm = priv->xrdp + XRDP_OFF_QM;
	void __iomem *dqm = priv->xrdp + BCM6858_DQM_BASE_OFF;
	u32 qs[2] = { BCM6858_STAGE3_FIRST_Q, BCM6858_STAGE3_Q };
	unsigned int i, j, inst;

	/* m9w37: XLIF TX interface register for lport2 (read-only, txb §17). */
	dev_info(dev, "M9W37[%s] XLIF_TX_IF[2] @0x82d2b440 = 0x%08x\n",
		 tag, readl(priv->xrdp + 0xd2b440u));

	for (inst = 1; inst <= 3; inst++) {
		void __iomem *tx = bcm6858_bbh_tx_inst(priv, inst);

		if (!tx) {
			dev_info(dev, "M9Z4[%s] no BBH_TX%u\n", tag, inst);
			continue;
		}
		for (i = 0; i < 20; i += 10) {
			u32 base = i * 4;

			dev_info(dev,
				 "M9Z4[%s] BTX%u[0x%02x..]: %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x\n",
				 tag, inst, base, readl(tx + base),
				 readl(tx + base + 4), readl(tx + base + 8),
				 readl(tx + base + 12), readl(tx + base + 16),
				 readl(tx + base + 20), readl(tx + base + 24),
				 readl(tx + base + 28), readl(tx + base + 32),
				 readl(tx + base + 36));
		}
		for (i = 0; i < 0x60; i += 32) {
			u32 base = 0x400 + i;

			dev_info(dev,
				 "M9Z4[%s] BTX%u[0x%03x..]: %08x %08x %08x %08x %08x %08x %08x %08x\n",
				 tag, inst, base, readl(tx + base),
				 readl(tx + base + 4), readl(tx + base + 8),
				 readl(tx + base + 12), readl(tx + base + 16),
				 readl(tx + base + 20), readl(tx + base + 24),
				 readl(tx + base + 28));
		}
		dev_info(dev,
			 "M9Z4[%s] BTX%u[0xb0..]: txrstcmd=%08x dbgsel=%08x clkgate=%08x\n",
			 tag, inst, readl(tx + 0xb0), readl(tx + 0xb4),
			 readl(tx + 0xb8));
		dev_info(dev,
			 "M9Z4[%s] BTX%u[0x500..] P = %08x %08x %08x %08x %08x %08x | [0x550]=%08x %08x | [0x600]=%08x %08x %08x %08x %08x %08x\n",
			 tag, inst, readl(tx + 0x500), readl(tx + 0x504),
			 readl(tx + 0x508), readl(tx + 0x50c),
			 readl(tx + 0x510), readl(tx + 0x514),
			 readl(tx + 0x550), readl(tx + 0x554),
			 readl(tx + 0x600), readl(tx + 0x604),
			 readl(tx + 0x608), readl(tx + 0x60c),
			 readl(tx + 0x610), readl(tx + 0x614));
		for (i = 0; i < 0x60; i += 32) {
			u32 base = 0x700 + i;

			dev_info(dev,
				 "M9Z4[%s] BTX%u[0x%03x..]: %08x %08x %08x %08x %08x %08x %08x %08x\n",
				 tag, inst, base, readl(tx + base),
				 readl(tx + base + 4), readl(tx + base + 8),
				 readl(tx + base + 12), readl(tx + base + 16),
				 readl(tx + base + 20), readl(tx + base + 24),
				 readl(tx + base + 28));
		}
	}

	dev_info(dev,
		 "M9Z4[%s] DQM[0x00..]: %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x | [0x28..]=%08x %08x %08x %08x %08x | [0x7b4]=%08x\n",
		 tag, readl(dqm + 0x00), readl(dqm + 0x04), readl(dqm + 0x08),
		 readl(dqm + 0x0c), readl(dqm + 0x10), readl(dqm + 0x14),
		 readl(dqm + 0x18), readl(dqm + 0x1c), readl(dqm + 0x20),
		 readl(dqm + 0x24), readl(dqm + 0x28), readl(dqm + 0x2c),
		 readl(dqm + 0x30), readl(dqm + 0x34), readl(dqm + 0x38),
		 readl(dqm + 0x7b4));
	for (i = 0; i < 2; i++) {
		u32 q = qs[i];
		u32 o32 = q * 32u;

		dev_info(dev,
			 "M9Z4[%s] DQM q%u: head=%u tail=%u size=%08x cfga=%08x cfgb=%08x ptok=%08x pptok=%08x pnext=%08x poptok=%08x popnext=%08x\n",
			 tag, q, readl(dqm + 0xfb4 + q * 8u),
			 readl(dqm + 0xfb8 + q * 8u),
			 readl(dqm + 0x1fb4 + o32), readl(dqm + 0x1fb8 + o32),
			 readl(dqm + 0x1fbc + o32), readl(dqm + 0x1fc4 + o32),
			 readl(dqm + 0x1fc8 + o32), readl(dqm + 0x1fcc + o32),
			 readl(dqm + 0x1fd0 + o32), readl(dqm + 0x1fd4 + o32));
	}
	dev_info(dev,
		 "M9Z4[%s] QM DQM_FULL[8]=%08x %08x %08x %08x %08x %08x %08x %08x\n",
		 tag, readl(qm + 0x40), readl(qm + 0x44), readl(qm + 0x48),
		 readl(qm + 0x4c), readl(qm + 0x50), readl(qm + 0x54),
		 readl(qm + 0x58), readl(qm + 0x5c));
	dev_info(dev,
		 "M9Z4[%s] QM DQM_NOT_EMPTY[8]=%08x %08x %08x %08x %08x %08x %08x %08x\n",
		 tag, readl(qm + 0x70), readl(qm + 0x74), readl(qm + 0x78),
		 readl(qm + 0x7c), readl(qm + 0x80), readl(qm + 0x84),
		 readl(qm + 0x88), readl(qm + 0x8c));
	dev_info(dev,
		 "M9Z4[%s] QM DQM_POP_READY[8]=%08x %08x %08x %08x %08x %08x %08x %08x\n",
		 tag, readl(qm + 0xa0), readl(qm + 0xa4), readl(qm + 0xa8),
		 readl(qm + 0xac), readl(qm + 0xb0), readl(qm + 0xb4),
		 readl(qm + 0xb8), readl(qm + 0xbc));
	for (j = 0; j < 288; j += 32) {
		u32 m = 0;

		for (i = 0; i < 32; i++)
			if (readl(dqm + 0x1fbc + (j + i) * 32u))
				m |= BIT(i);
		if (m)
			dev_info(dev,
				 "M9Z4[%s] DQM enabled queues[%u..%u] mask=0x%08x\n",
				 tag, j, j + 31, m);
	}
}

/*
 * m9z5: deep QM/group/DQM/RNR dump + compact per-tick snapshot.  Purpose:
 * find why QM stops popping DS queue 161 (group0) in some boots while RX
 * queues keep being popped.
 */
static void bcm6858_m9z5_tick(struct bcm6858_xrdp *priv)
{
	struct device *dev = priv->dev;
	void __iomem *qm = priv->xrdp + XRDP_OFF_QM;
	void __iomem *dqm = priv->xrdp + BCM6858_DQM_BASE_OFF;
	void __iomem *r0 = bcm6858_rnr_reg_base(priv, 0, 0);
	void __iomem *r2 = bcm6858_rnr_reg_base(priv, 0, 2);
	u32 g0 = BCM6858_QM_GRP_OFF(0);
	u32 g3 = BCM6858_QM_GRP_OFF(3);
	u32 g8 = BCM6858_QM_GRP_OFF(8);
	u32 q = BCM6858_STAGE3_FIRST_Q;

	dev_info(dev,
		 "m9z5 TICK c0[WK=%08x IC=%08x IM=%08x STA=%u/%u IDL=%u JMP=%u] c2[WK=%08x IC=%08x IM=%08x] g0=%08x/%08x/%08x/%08x g3=%08x/%08x/%08x/%08x g8=%08x/%08x/%08x/%08x\n",
		 readl(r0 + RNR_REG_CPU_WAKEUP), readl(r0 + 0x08), readl(r0 + 0x0c),
		 readl(r0 + 0xc0), readl(r0 + 0xc4), readl(r0 + 0xc8), readl(r0 + 0xcc),
		 readl(r2 + RNR_REG_CPU_WAKEUP), readl(r2 + 0x08), readl(r2 + 0x0c),
		 readl(qm + g0), readl(qm + g0 + 4), readl(qm + g0 + 8),
		 readl(qm + g0 + 12),
		 readl(qm + g3), readl(qm + g3 + 4), readl(qm + g3 + 8),
		 readl(qm + g3 + 12),
		 readl(qm + g8), readl(qm + g8 + 4), readl(qm + g8 + 8),
		 readl(qm + g8 + 12));
	dev_info(dev,
		 "m9z5 q%u DQMS=%08x hd=%u tl=%u CFGA=%08x CFGB=%08x PTOK=%08x PTOKN=%08x POPTOK=%08x POPN=%08x QCTX=%08x PDFPTR=%08x TV=%u/%u DV=%u/%u UPD0=%08x\n",
		 q, readl(dqm + 0x7b4 + q * 4),
		 readl(dqm + 0xfb4 + q * 8), readl(dqm + 0xfb8 + q * 8),
		 readl(dqm + 0x1fb4 + q * 32), readl(dqm + 0x1fbc + q * 32),
		 readl(dqm + 0x1fc4 + q * 32), readl(dqm + 0x1fc8 + q * 32),
		 readl(dqm + 0x1fcc + q * 32), readl(dqm + 0x1fd0 + q * 32),
		 readl(qm + 0x800 + q * 4), readl(qm + 0x6000 + q * 4),
		 readl(qm + 0x2000 + q * 8), readl(qm + 0x2000 + q * 8 + 4),
		 readl(qm + 0x3000 + q * 8), readl(qm + 0x3000 + q * 8 + 4),
		 readl(qm + 0x6500));
}

static void bcm6858_m9z5_dump(struct bcm6858_xrdp *priv, const char *tag)
{
	struct device *dev = priv->dev;
	void __iomem *qm = priv->xrdp + XRDP_OFF_QM;
	void __iomem *dqm = priv->xrdp + BCM6858_DQM_BASE_OFF;
	static const u32 qlist[] = { 160, 161, 256, 257, 267, 268, 269 };
	void __iomem *mem;
	u32 g0rnrc, g0pdf, g0upd, pd_off, upd_off, bb;
	unsigned int g, i, c;

	dev_info(dev,
		 "M9Z5[%s] QM GLOB EN=%08x GEN=%08x FPMCTL=%08x PDCONG=%08x/%08x ABSDROP=%08x AGG=%08x FPMBASE=%08x FPMCOH=%08x\n",
		 tag, readl(qm + 0x00), readl(qm + 0x08), readl(qm + 0x0c),
		 readl(qm + 0x20), readl(qm + 0x24), readl(qm + 0x28),
		 readl(qm + 0x2c), readl(qm + 0x30), readl(qm + 0x34));
	for (g = 0; g < 16; g++) {
		u32 o = BCM6858_QM_GRP_OFF(g);
		u32 v0 = readl(qm + o + 0x0);
		u32 v1 = readl(qm + o + 0x4);
		u32 v2 = readl(qm + o + 0x8);
		u32 v3 = readl(qm + o + 0xc);

		if (!(v0 | v1 | v2 | v3))
			continue;
		dev_info(dev,
			 "M9Z5[%s] QM g%u RNRC=%08x(bb=%u task=%u en=%u) QCFG=%08x(start=%u end=%u) PD=%08x(base=0x%x size=%u) UPD=%08x(base=0x%x size=%u)\n",
			 tag, g, v0, v0 & 0x3fu, (v0 >> 8) & 0xfu,
			 (v0 >> 16) & 1u, v1, v1 & 0x1ffu,
			 (v1 >> 16) & 0x1ffu, v2, v2 & 0x3ff8u,
			 (v2 >> 16) & 3u, v3, v3 & 0x3ff8u,
			 (v3 >> 16) & 7u);
	}
	for (i = 0; i < 8; i += 4) {
		dev_info(dev, "M9Z5[%s] QM FULL[%u..]=%08x %08x %08x %08x\n",
			 tag, i, readl(qm + 0x40 + i * 4),
			 readl(qm + 0x44 + i * 4), readl(qm + 0x48 + i * 4),
			 readl(qm + 0x4c + i * 4));
		dev_info(dev, "M9Z5[%s] QM NOTEMPTY[%u..]=%08x %08x %08x %08x\n",
			 tag, i, readl(qm + 0x70 + i * 4),
			 readl(qm + 0x74 + i * 4), readl(qm + 0x78 + i * 4),
			 readl(qm + 0x7c + i * 4));
		dev_info(dev, "M9Z5[%s] QM POPRDY[%u..]=%08x %08x %08x %08x\n",
			 tag, i, readl(qm + 0xa0 + i * 4),
			 readl(qm + 0xa4 + i * 4), readl(qm + 0xa8 + i * 4),
			 readl(qm + 0xac + i * 4));
	}
	for (i = 0; i < ARRAY_SIZE(qlist); i++) {
		u32 q = qlist[i];

		dev_info(dev,
			 "M9Z5[%s] q%u QCTX=%08x PDFPTR=%08x TV=%u/%u DV=%u/%u DQMS=%08x hd=%u tl=%u SZ=%08x CFGA=%08x CFGB=%08x PTOK=%08x PTOKN=%08x POPTOK=%08x POPN=%08x\n",
			 tag, q, readl(qm + 0x800 + q * 4),
			 readl(qm + 0x6000 + q * 4),
			 readl(qm + 0x2000 + q * 8),
			 readl(qm + 0x2000 + q * 8 + 4),
			 readl(qm + 0x3000 + q * 8),
			 readl(qm + 0x3000 + q * 8 + 4),
			 readl(dqm + 0x7b4 + q * 4),
			 readl(dqm + 0xfb4 + q * 8),
			 readl(dqm + 0xfb8 + q * 8),
			 readl(dqm + 0x1fb4 + q * 32),
			 readl(dqm + 0x1fb8 + q * 32),
			 readl(dqm + 0x1fbc + q * 32),
			 readl(dqm + 0x1fc4 + q * 32),
			 readl(dqm + 0x1fc8 + q * 32),
			 readl(dqm + 0x1fcc + q * 32),
			 readl(dqm + 0x1fd0 + q * 32));
	}
	dev_info(dev,
		 "M9Z5[%s] QM UPD_FIFO_PTR[0..15]=%08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x\n",
		 tag, readl(qm + 0x6500), readl(qm + 0x6504), readl(qm + 0x6508),
		 readl(qm + 0x650c), readl(qm + 0x6510), readl(qm + 0x6514),
		 readl(qm + 0x6518), readl(qm + 0x651c), readl(qm + 0x6520),
		 readl(qm + 0x6524), readl(qm + 0x6528), readl(qm + 0x652c),
		 readl(qm + 0x6530), readl(qm + 0x6534), readl(qm + 0x6538),
		 readl(qm + 0x653c));
	for (c = 0; c < 3; c++) {
		void __iomem *r = bcm6858_rnr_reg_base(priv, 0, c);

		dev_info(dev,
			 "M9Z5[%s] RNR c%u GCTRL=%08x WK=%08x ICTL=%08x IMSK=%08x GEN=%08x CAM=%08x DDR=%08x PSRAM=%08x SCH=%08x PC=%08x PROF=%08x STALL=%u/%u IDLE=%u JMP=%u\n",
			 tag, c, readl(r + 0x00), readl(r + 0x04),
			 readl(r + 0x08), readl(r + 0x0c), readl(r + 0x30),
			 readl(r + 0x34), readl(r + 0x40), readl(r + 0x44),
			 readl(r + 0x4c), readl(r + 0x5c), readl(r + 0xb0),
			 readl(r + 0xc0), readl(r + 0xc4), readl(r + 0xc8),
			 readl(r + 0xcc));
	}
	/* group0 PD / UPDATE FIFO content in its runner MEM */
	g0rnrc = readl(qm + 0x300);
	g0pdf = readl(qm + 0x308);
	g0upd = readl(qm + 0x30c);
	bb = g0rnrc & 0x3fu;
	pd_off = g0pdf & 0x3ff8u;
	upd_off = g0upd & 0x3ff8u;
	if (bb > 2)
		return;
	mem = bcm6858_rnr_mem_base(priv, 0, bb);
	dev_info(dev,
		 "M9Z5[%s] g0 bb=%u PD@0x%x: %08x %08x %08x %08x %08x %08x %08x %08x | UPD@0x%x: %08x %08x %08x %08x %08x %08x %08x %08x\n",
		 tag, bb, pd_off, readl(mem + pd_off), readl(mem + pd_off + 4),
		 readl(mem + pd_off + 8), readl(mem + pd_off + 12),
		 readl(mem + pd_off + 16), readl(mem + pd_off + 20),
		 readl(mem + pd_off + 24), readl(mem + pd_off + 28),
		 upd_off, readl(mem + upd_off), readl(mem + upd_off + 4),
		 readl(mem + upd_off + 8), readl(mem + upd_off + 12),
		 readl(mem + upd_off + 16), readl(mem + upd_off + 20),
		 readl(mem + upd_off + 24), readl(mem + upd_off + 28));
}

static void bcm6858_rx_probe_work(struct work_struct *work)
{
	struct bcm6858_xrdp *priv = container_of(work, struct bcm6858_xrdp,
						 rx_probe_work.work);

	if (priv->stopping || !priv->rx_ticks_left)
		return;
	if (stage3 >= 3 && priv->netdev) {
		void __iomem *m1 = bcm6858_rnr_mem_base(priv, 0, 1);
		void __iomem *r = bcm6858_rnr_reg_base(priv, 0, 1);
		void __iomem *r0 = bcm6858_rnr_reg_base(priv, 0, 0);
		void __iomem *r2 = bcm6858_rnr_reg_base(priv, 0, 2);
		void __iomem *tx1 = bcm6858_bbh_tx_inst(priv,
							 BCM6858_STAGE3_LAN_PORT);
		void __iomem *dqm = priv->xrdp + BCM6858_DQM_BASE_OFF;

		dev_info(priv->dev,
			 "m9y TICK core1 PC=0x%08x ring0 w=%u r=%u feed w=%u r=%u hold=%u rx=%lu tx=%lu drop=%lu polls=%u ev=%u err=%u\n",
			 readl(r + RNR_REG_PC_STS),
			 be16_to_cpu(readw(m1 + BCM6858_RXPROBE_M1_RING0 + 6)),
			 be16_to_cpu(readw(m1 + BCM6858_RXPROBE_M1_RING0 + 12)),
			 be16_to_cpu(readw(m1 + BCM6858_RXPROBE_M1_FEED + 6)),
			 be16_to_cpu(readw(m1 + BCM6858_RXPROBE_M1_FEED + 12)),
			 priv->rx_hold_n,
			 (unsigned long)priv->netdev->stats.rx_packets,
			 (unsigned long)priv->netdev->stats.tx_packets,
			 (unsigned long)priv->netdev->stats.tx_dropped,
			 priv->rx_polls, priv->rx_events, priv->rx_errs);
		dev_info(priv->dev, "m9w8 KTICK ka_sent=%lu ka_bad=%lu\n",
			 priv->ka_sent, priv->ka_bad);
		dev_info(priv->dev,
			 "m9z4 TICK core0 PC=0x%08x EN=%u | core2 PC=0x%08x EN=%u WK=0x%08x | DQM tok=%u push=%u pop=%u irq=0x%08x msk=0x%08x | BTx1 DBG SRAMPD=%u DDRPD=%u PDDROP=%u STSCNT=%u STSDROP=%u MSGCNT=%u MSGDROP=%u GETNEXTNULL=%u FLUSHPKTS=%u LENERR=%u SRAMPKT=%u DDRPKT=%u SRAMBYTE=%u DDRBYTE=%u\n",
			 readl(r0 + RNR_REG_PC_STS),
			 readl(r0 + RNR_REG_GLOBAL_CTRL) & 1u,
			 readl(r2 + RNR_REG_PC_STS),
			 readl(r2 + RNR_REG_GLOBAL_CTRL) & 1u,
			 readl(r2 + RNR_REG_CPU_WAKEUP),
			 readl(dqm + 0x18), readl(dqm + 0x1c),
			 readl(dqm + 0x20), readl(dqm + 0x04),
			 readl(dqm + 0x08),
			 tx1 ? readl(tx1 + 0x700) : 0,
			 tx1 ? readl(tx1 + 0x704) : 0,
			 tx1 ? readl(tx1 + 0x708) : 0,
			 tx1 ? readl(tx1 + 0x710) : 0,
			 tx1 ? readl(tx1 + 0x714) : 0,
			 tx1 ? readl(tx1 + 0x718) : 0,
			 tx1 ? readl(tx1 + 0x71c) : 0,
			 tx1 ? readl(tx1 + 0x720) : 0,
			 tx1 ? readl(tx1 + 0x724) : 0,
			 tx1 ? readl(tx1 + 0x728) : 0,
			 tx1 ? readl(tx1 + 0x730) : 0,
			 tx1 ? readl(tx1 + 0x734) : 0,
			 tx1 ? readl(tx1 + 0x738) : 0,
			 tx1 ? readl(tx1 + 0x73c) : 0);
		bcm6858_m9z5_tick(priv);
	} else {
		bcm6858_stage3_rx_dump(priv, "tick");
	}
	if (--priv->rx_ticks_left && !priv->stopping)
		schedule_delayed_work(&priv->rx_probe_work,
				      msecs_to_jiffies(2000));
}

static int bcm6858_rx_state_show(struct seq_file *s, void *unused)
{
	struct bcm6858_xrdp *priv = s->private;
	unsigned int i;

	bcm6858_stage3_rx_dump(priv, "ondemand");
	bcm6858_btx_dump(priv, "ondemand");
	bcm6858_m9z5_dump(priv, "ondemand");
	/* m9w28: per-port PHY link / carrier view */
	for (i = 0; i < ARRAY_SIZE(bcm6858_mp_ports); i++) {
		const struct bcm6858_mp_port *mp = &bcm6858_mp_ports[i];
		struct net_device *pnd = priv->ndev_by_lport[mp->lport_idx];

		seq_printf(s,
			   "m9w28 lport=%u phy%d enabled=%d dev=%s link=%d carrier=%d rx_pkts=%lu tx_pkts=%lu\n",
			   mp->lport_idx, mp->phy_addr,
			   (lan_ports & BIT(mp->lport_idx)) ? 1 : 0,
			   pnd ? pnd->name : "-",
			   priv->last_link[mp->lport_idx],
			   pnd ? (netif_carrier_ok(pnd) ? 1 : 0) : 0,
			   pnd ? (unsigned long)pnd->stats.rx_packets : 0,
			   pnd ? (unsigned long)pnd->stats.tx_packets : 0);
	}
	seq_puts(s, "dumped to kernel log\n");
	return 0;
}

/*
 * m9w10: fast wedge dumps.  The TX wedge is visible within ~200 ms as DQM
 * push advancing while DQM pop stays frozen, so dump all QM / DS_TM state we
 * know about at that moment (instead of waiting for the 2 s tick).
 */
static void bcm6858_m9w10_stats(struct bcm6858_xrdp *priv, const char *tag)
{
	void __iomem *qm = priv->xrdp + XRDP_OFF_QM;
	void __iomem *dqm = priv->xrdp + BCM6858_DQM_BASE_OFF;
	void __iomem *r0 = bcm6858_rnr_reg_base(priv, 0, 0);
	u32 q = BCM6858_STAGE3_FIRST_Q;
	u32 nw = q >> 5;

	dev_info(priv->dev,
		 "M9W10 STAT[%s] push=%u pop=%u q%u PDFPTR=%08x TV=%u/%u DQMS=%08x hd=%u tl=%u NOTEMPTY=%08x POPRDY=%08x UPD0=%08x c0[WK=%08x PC=%08x] wedge=%lu stall=%u frozen=%d ka_sent=%lu rxvp=%lu/%lu\n",
		 tag, readl(dqm + 0x1c), readl(dqm + 0x20), q,
		 readl(qm + 0x6000 + q * 4),
		 readl(qm + 0x2000 + q * 8), readl(qm + 0x2000 + q * 8 + 4),
		 readl(dqm + 0x7b4 + q * 4),
		 readl(dqm + 0xfb4 + q * 8), readl(dqm + 0xfb8 + q * 8),
		 readl(qm + 0x70 + nw * 4), readl(qm + 0xa0 + nw * 4),
		 readl(qm + 0x6500),
		 readl(r0 + RNR_REG_CPU_WAKEUP), readl(r0 + RNR_REG_PC_STS),
		 priv->kaw_wedges, priv->kaw_stall, priv->kaw_frozen ? 1 : 0,
		 priv->ka_sent, priv->rxvp_ok, priv->rxvp_drop);
}

static void bcm6858_m9w10_qm_health(struct bcm6858_xrdp *priv, const char *tag)
{
	struct device *dev = priv->dev;
	void __iomem *qm = priv->xrdp + XRDP_OFF_QM;

	dev_info(dev,
		 "M9W10[%s] QM GEN SWRST=%08x GEN=%08x FPMCTL=%08x DDRBYTE=%08x/%08x/%08x/%08x DDRPD=%08x QMPD=%08x ABSDROP=%08x AGG=%08x FPMBASE=%08x FPMCOH=%08x DDTSOP=%08x EPON=%08x\n",
		 tag, readl(qm + 0x04), readl(qm + 0x08), readl(qm + 0x0c),
		 readl(qm + 0x10), readl(qm + 0x14), readl(qm + 0x18),
		 readl(qm + 0x1c), readl(qm + 0x20), readl(qm + 0x24),
		 readl(qm + 0x28), readl(qm + 0x2c), readl(qm + 0x30),
		 readl(qm + 0x34), readl(qm + 0x38), readl(qm + 0x3c));
	dev_info(dev,
		 "M9W10[%s] QM CTRL AGGTMR=%08x GRPRES=%08x BUFTHR=%08x FCRNR=%08x FCINTR=%08x UGBL=%08x EFLUSH=%08x ISR=%08x ISM=%08x IER=%08x ITR=%08x\n",
		 tag, readl(qm + 0x100), readl(qm + 0x104), readl(qm + 0x10c),
		 readl(qm + 0x110), readl(qm + 0x114), readl(qm + 0x118),
		 readl(qm + 0x11c), readl(qm + 0x400), readl(qm + 0x404),
		 readl(qm + 0x408), readl(qm + 0x40c));
	dev_info(dev,
		 "M9W10[%s] QM CNT l1=%u/%u l2=%u/%u copy=%u/%u agg=%u/%u a1=%u a2=%u a3=%u a4=%u DROP wred=%u fpm=%u ddrpd=%u ddrb=%u qmpd=%u absreq=%u\n",
		 tag, readl(qm + 0x16010), readl(qm + 0x16014),
		 readl(qm + 0x16018), readl(qm + 0x1601c),
		 readl(qm + 0x16020), readl(qm + 0x16024),
		 readl(qm + 0x16028), readl(qm + 0x1602c),
		 readl(qm + 0x16030), readl(qm + 0x16034),
		 readl(qm + 0x16038), readl(qm + 0x1603c),
		 readl(qm + 0x16040), readl(qm + 0x16048),
		 readl(qm + 0x16050), readl(qm + 0x16054),
		 readl(qm + 0x16058), readl(qm + 0x1605c));
	dev_info(dev,
		 "M9W10[%s] QM FIFO fpm0..3=%08x/%08x/%08x/%08x rmt=%08x/%08x ndout=%08x preCM=%08x cmrd=%08x cmwr=%08x cmin=%08x bb0o=%08x bb1o=%08x bb1i=%08x egrD=%08x egrRR=%08x\n",
		 tag, readl(qm + 0x16060), readl(qm + 0x16064),
		 readl(qm + 0x16068), readl(qm + 0x1606c),
		 readl(qm + 0x16070), readl(qm + 0x16074),
		 readl(qm + 0x16078), readl(qm + 0x1607c),
		 readl(qm + 0x16080), readl(qm + 0x16084),
		 readl(qm + 0x16088), readl(qm + 0x1608c),
		 readl(qm + 0x16090), readl(qm + 0x16094),
		 readl(qm + 0x16098), readl(qm + 0x1609c));
	dev_info(dev,
		 "M9W10[%s] QM STAT in=%08x egr=%08x cm=%08x fpf=%08x cnack=%08x ddrwr=%08x ddrpipe=%08x absreqv=%08x ill=%08x incap=%08x cmcap=%08x fpmdrop=%08x grpdrop=%08x bufdrop=%08x psram=%08x\n",
		 tag, readl(qm + 0x160b0), readl(qm + 0x160b4),
		 readl(qm + 0x160b8), readl(qm + 0x160bc),
		 readl(qm + 0x160c0), readl(qm + 0x160c4),
		 readl(qm + 0x160c8), readl(qm + 0x160cc),
		 readl(qm + 0x160d0), readl(qm + 0x160e0),
		 readl(qm + 0x160f0), readl(qm + 0x16100),
		 readl(qm + 0x16110), readl(qm + 0x16120),
		 readl(qm + 0x16124));
}

static void bcm6858_m9w10_dstm_line(struct bcm6858_xrdp *priv, const char *tag,
				    u32 base, unsigned int n)
{
	void __iomem *m0 = bcm6858_rnr_mem_base(priv, 0, 0);
	char line[220];
	int pos = 0;
	unsigned int i;

	for (i = 0; i < n; i++)
		pos += scnprintf(line + pos, sizeof(line) - pos, " %08x",
				 readl(m0 + base + i * 4));
	dev_info(priv->dev, "M9W10[%s] DSTM %04x:%s\n", tag, base, line);
}

static void bcm6858_m9w10_dstm(struct bcm6858_xrdp *priv, const char *tag)
{
	bcm6858_m9w10_dstm_line(priv, tag, 0x0000, 8);	/* PD FIFO[0..1] */
	bcm6858_m9w10_dstm_line(priv, tag, 0x1400, 8);	/* complex sched[0] */
	bcm6858_m9w10_dstm_line(priv, tag, 0x1800, 16);	/* sched queue[0..7] */
	bcm6858_m9w10_dstm_line(priv, tag, 0x1d00, 8);	/* TM flow cntr */
	bcm6858_m9w10_dstm_line(priv, tag, 0x1d40, 8);	/* BBH TX egress cnt */
	bcm6858_m9w10_dstm_line(priv, tag, 0x1e00, 16);	/* basic sched DS */
	bcm6858_m9w10_dstm_line(priv, tag, 0x2800, 8);	/* trace buffer */
	bcm6858_m9w10_dstm_line(priv, tag, 0x2a00, 12);	/* action ptr.. */
	bcm6858_m9w10_dstm_line(priv, tag, 0x2a30, 12);	/* flush cred..upd */
	bcm6858_m9w10_dstm_line(priv, tag, 0x2a80, 8);	/* flush vec.. */
	bcm6858_m9w10_dstm_line(priv, tag, 0x2ac0, 8);	/* agg ctx.. */
	bcm6858_m9w10_dstm_line(priv, tag, 0x2ae0, 8);	/* rl valid..fpm */
	bcm6858_m9w10_dstm_line(priv, tag, 0x2c00, 16);	/* bbh tx queue tbl */
}

/* ------------------------------------------------------------------------- */
/* m9w11: core0 state dump (EN=0 real-read) + fix-1 (EN=0 -> EN=1 + wake)    */
/* ------------------------------------------------------------------------- */

static int bcm6858_c0_halt(struct bcm6858_xrdp *priv, const char *tag)
{
	void __iomem *regs = bcm6858_rnr_reg_base(priv, 0, 0);
	u32 g = readl(regs + RNR_REG_GLOBAL_CTRL);
	u32 v;
	int i;

	dev_info(priv->dev,
		 "m9w11[%s] C0 HALT: GCTRL=%08x PC_STS=%08x PROF=%08x WAKE=%08x\n",
		 tag, g, readl(regs + RNR_REG_PC_STS),
		 readl(regs + RNR_REG_PROFILING_STS),
		 readl(regs + RNR_REG_CPU_WAKEUP));
	if (g & 1u) {
		writel(g & ~1u, regs + RNR_REG_GLOBAL_CTRL);
		wmb();
		udelay(100);
	}
	v = readl(regs + RNR_REG_PROFILING_STS);
	for (i = 0; i < 2000; i++) {
		if (v & BIT(13))
			break;
		udelay(1);
		v = readl(regs + RNR_REG_PROFILING_STS);
	}
	dev_info(priv->dev,
		 "m9w11[%s] C0 halted: GCTRL=%08x PROF=%08x IDLE=%u THR=%u (waited %u us)\n",
		 tag, readl(regs + RNR_REG_GLOBAL_CTRL), v, (v >> 13) & 1u,
		 (v >> 14) & 0xfu, i);
	return (v & BIT(13)) ? 0 : -ETIMEDOUT;
}

static void bcm6858_c0_dump(struct bcm6858_xrdp *priv, const char *tag)
{
	void __iomem *mem = bcm6858_rnr_mem_base(priv, 0, 0);
	void __iomem *cntxt = mem + RNR_CNTXT_OFFSET;
	static const unsigned int thr[] = { 1, 2, 4, 5, 7, 10 };
	unsigned int i;
	char line[256];
	int pos, ok = 1;

	for (i = 0; i < ARRAY_SIZE(thr); i++) {
		void __iomem *t = cntxt + thr[i] * 0x80;

		dev_info(priv->dev,
			 "m9w11[%s] CNTXT t%u r8..r16: %08x %08x %08x %08x %08x %08x %08x %08x | %08x\n",
			 tag, thr[i],
			 bcm6858_be32_read(t + 0x00), bcm6858_be32_read(t + 0x04),
			 bcm6858_be32_read(t + 0x08), bcm6858_be32_read(t + 0x10),
			 bcm6858_be32_read(t + 0x14), bcm6858_be32_read(t + 0x18),
			 bcm6858_be32_read(t + 0x20), bcm6858_be32_read(t + 0x24),
			 bcm6858_be32_read(t + 0x28));
	}
	/* expected CFE image_0_context_set values for r16 (bytePC<<16) */
	if (bcm6858_be32_read(cntxt + 1 * 0x80 + 0x28) != 0x05480000u)
		ok = 0;
	if (bcm6858_be32_read(cntxt + 2 * 0x80 + 0x28) != 0x045c0000u)
		ok = 0;
	for (i = 4; i <= 10; i++)
		if (bcm6858_be32_read(cntxt + i * 0x80 + 0x28) != 0x01780000u)
			ok = 0;
	dev_info(priv->dev,
		 "m9w11[%s] CNTXT chk: t1=%08x t2=%08x t4=%08x t5=%08x t10=%08x (exp 05480000/045c0000/01780000/01780000/01780000) -> %s\n",
		 tag,
		 bcm6858_be32_read(cntxt + 1 * 0x80 + 0x28),
		 bcm6858_be32_read(cntxt + 2 * 0x80 + 0x28),
		 bcm6858_be32_read(cntxt + 4 * 0x80 + 0x28),
		 bcm6858_be32_read(cntxt + 5 * 0x80 + 0x28),
		 bcm6858_be32_read(cntxt + 10 * 0x80 + 0x28),
		 ok ? "PASS" : "DIFF");

	pos = 0;
	for (i = 0; i < 8; i++)
		pos += scnprintf(line + pos, sizeof(line) - pos, " %08x",
				  readl(mem + 0x2a60 + i * 4));
	dev_info(priv->dev, "m9w11[%s] MEM 2a60..2a7c:%s\n", tag, line);
	pos = 0;
	for (i = 0; i < 8; i++)
		pos += scnprintf(line + pos, sizeof(line) - pos, " %08x",
				  readl(mem + 0x2a40 + i * 4));
	dev_info(priv->dev, "m9w11[%s] MEM 2a40..2a5c:%s\n", tag, line);
	dev_info(priv->dev,
		 "m9w11[%s] MEM q161: 1808=%08x | 2a24=%08x 2a28=%08x 2a2c=%08x | 2c00..2c0c=%08x %08x %08x %08x\n",
		 tag, readl(mem + 0x1808), readl(mem + 0x2a24),
		 readl(mem + 0x2a28), readl(mem + 0x2a2c), readl(mem + 0x2c00),
		 readl(mem + 0x2c04), readl(mem + 0x2c08), readl(mem + 0x2c0c));
}

static int bcm6858_c0_fix1(struct bcm6858_xrdp *priv, const char *tag)
{
	void __iomem *regs = bcm6858_rnr_reg_base(priv, 0, 0);
	static const unsigned int tasks[] = { 0, 1, 2, 4, 5 };
	u32 g, v;
	unsigned int i;
	int rc;

	rc = bcm6858_c0_halt(priv, tag);
	if (rc) {
		dev_err(priv->dev, "m9w11[%s] fix1: halt timed out, abort\n", tag);
		return rc;
	}
	bcm6858_c0_dump(priv, tag);
	g = readl(regs + RNR_REG_GLOBAL_CTRL);
	dev_info(priv->dev, "m9w11[%s] fix1: GCTRL %08x -> %08x\n",
		 tag, g, g | 1u);
	writel(g | 1u, regs + RNR_REG_GLOBAL_CTRL);
	wmb();
	udelay(100);
	for (i = 0; i < ARRAY_SIZE(tasks); i++) {
		v = readl(regs + RNR_REG_CPU_WAKEUP);
		writel((v & ~0xfu) | (tasks[i] & 0xfu),
		       regs + RNR_REG_CPU_WAKEUP);
		wmb();
		udelay(50);
		dev_info(priv->dev,
			 "m9w11[%s] fix1: wake %u WAKE=%08x PROF=%08x PC_STS=%08x\n",
			 tag, tasks[i], readl(regs + RNR_REG_CPU_WAKEUP),
			 readl(regs + RNR_REG_PROFILING_STS),
			 readl(regs + RNR_REG_PC_STS));
	}
	udelay(2000);
	v = readl(regs + RNR_REG_PROFILING_STS);
	dev_info(priv->dev,
		 "m9w11[%s] fix1 done: GCTRL=%08x PROF=%08x IDLE=%u THR=%u PC_STS=%08x\n",
		 tag, readl(regs + RNR_REG_GLOBAL_CTRL), v, (v >> 13) & 1u,
		 (v >> 14) & 0xfu, readl(regs + RNR_REG_PC_STS));
	bcm6858_m9w10_stats(priv, "postfix1");
	return 0;
}

/* ------------------------------------------------------------------------- */
/* m9w12: core0 boot snapshot + restore (fix-2), pre-TX health check (fix-3) */
/* ------------------------------------------------------------------------- */

static const struct {
	u32 off;
	u16 n;
} bcm6858_snap_regions[] = {
	{ 0x1800, 16 },	/* DS_TM scheduling queue descriptors (q160..167) */
	{ 0x1d40, 16 },	/* BBH TX egress counters table */
	{ 0x1e00, 16 },	/* basic scheduler DS table */
	{ 0x2a24, 3 },	/* action ptr tail / timer / flush cfg */
	{ 0x2a40, 16 },	/* update FIFO table + flush dispatch */
	{ 0x2a60, 64 },	/* global regs .. FPM_GLOBAL_CFG .. */
	{ 0x2c00, 16 },	/* BBH queue table */
};
static const unsigned int bcm6858_snap_thr[6] = { 1, 2, 4, 5, 7, 10 };

static void bcm6858_c0_snapshot(struct bcm6858_xrdp *priv, const char *tag)
{
	void __iomem *mem = bcm6858_rnr_mem_base(priv, 0, 0);
	void __iomem *cntxt = mem + RNR_CNTXT_OFFSET;
	void __iomem *regs = bcm6858_rnr_reg_base(priv, 0, 0);
	u32 g = readl(regs + RNR_REG_GLOBAL_CTRL);
	unsigned int i, j, k = 0;

	if (bcm6858_c0_halt(priv, tag))
		return;
	for (i = 0; i < 6; i++) {
		void __iomem *t = cntxt + bcm6858_snap_thr[i] * 0x80;

		priv->snap_cntxt[i][0] = bcm6858_be32_read(t + 0x00);
		priv->snap_cntxt[i][1] = bcm6858_be32_read(t + 0x04);
		priv->snap_cntxt[i][2] = bcm6858_be32_read(t + 0x08);
		priv->snap_cntxt[i][3] = bcm6858_be32_read(t + 0x10);
		priv->snap_cntxt[i][4] = bcm6858_be32_read(t + 0x14);
		priv->snap_cntxt[i][5] = bcm6858_be32_read(t + 0x18);
		priv->snap_cntxt[i][6] = bcm6858_be32_read(t + 0x20);
		priv->snap_cntxt[i][7] = bcm6858_be32_read(t + 0x24);
		priv->snap_cntxt[i][8] = bcm6858_be32_read(t + 0x28);
	}
	for (i = 0; i < ARRAY_SIZE(bcm6858_snap_regions); i++)
		for (j = 0; j < bcm6858_snap_regions[i].n; j++)
			priv->snap_mem[k++] =
				readl(mem + bcm6858_snap_regions[i].off + j * 4);
	priv->c0snap_valid = true;
	writel(g | 1u, regs + RNR_REG_GLOBAL_CTRL);
	wmb();
	dev_info(priv->dev,
		 "m9w12[%s] snapshot ok: %u mem words, t1 r16=%08x t2=%08x t5=%08x 1808=%08x\n",
		 tag, k, priv->snap_cntxt[0][8], priv->snap_cntxt[1][8],
		 priv->snap_cntxt[3][8], readl(mem + 0x1808));
	{
		u32 prof = readl(regs + RNR_REG_PROFILING_STS);
		u32 v1808 = readl(mem + 0x1808);
		u32 v2a28 = readl(mem + 0x2a28);
		u32 v2a94 = readl(mem + 0x2a94);

		dev_info(priv->dev,
			 "m9w13[%s] snapshot cond: PROF=%08x(exp 16000) 1808=%08x(exp 01010110) 2a28=%08x(exp ~0) 2a94=%08x -> %s\n",
			 tag, prof, v1808, v2a28, v2a94,
			 ((prof & 0x3c000u) == 0x14000u && v1808 == 0x01010110u &&
			  v2a28 == 0u) ? "PASS" : "DIFF");
	}
}

static int bcm6858_c0_restore(struct bcm6858_xrdp *priv, const char *tag)
{
	void __iomem *mem = bcm6858_rnr_mem_base(priv, 0, 0);
	void __iomem *cntxt = mem + RNR_CNTXT_OFFSET;
	void __iomem *regs = bcm6858_rnr_reg_base(priv, 0, 0);
	static const unsigned int tasks[] = { 0, 1, 2, 4, 5 };
	unsigned int i, j, k = 0;
	u32 g, v;
	int rc;

	if (!priv->c0snap_valid) {
		dev_warn(priv->dev, "m9w12[%s] restore: no snapshot\n", tag);
		return -EINVAL;
	}
	rc = bcm6858_c0_halt(priv, tag);
	if (rc) {
		dev_err(priv->dev, "m9w12[%s] restore: halt timed out\n", tag);
		return rc;
	}
	for (i = 0; i < 6; i++) {
		void __iomem *t = cntxt + bcm6858_snap_thr[i] * 0x80;

		bcm6858_be32_write(priv->snap_cntxt[i][0], t + 0x00);
		bcm6858_be32_write(priv->snap_cntxt[i][1], t + 0x04);
		bcm6858_be32_write(priv->snap_cntxt[i][2], t + 0x08);
		bcm6858_be32_write(priv->snap_cntxt[i][3], t + 0x10);
		bcm6858_be32_write(priv->snap_cntxt[i][4], t + 0x14);
		bcm6858_be32_write(priv->snap_cntxt[i][5], t + 0x18);
		bcm6858_be32_write(priv->snap_cntxt[i][6], t + 0x20);
		bcm6858_be32_write(priv->snap_cntxt[i][7], t + 0x24);
		bcm6858_be32_write(priv->snap_cntxt[i][8], t + 0x28);
	}
	for (i = 0; i < ARRAY_SIZE(bcm6858_snap_regions); i++)
		for (j = 0; j < bcm6858_snap_regions[i].n; j++)
			writel(priv->snap_mem[k++],
			       mem + bcm6858_snap_regions[i].off + j * 4);
	wmb();
	priv->kaw_restores++;
	g = readl(regs + RNR_REG_GLOBAL_CTRL);
	writel(g | 1u, regs + RNR_REG_GLOBAL_CTRL);
	wmb();
	udelay(100);
	for (i = 0; i < ARRAY_SIZE(tasks); i++) {
		v = readl(regs + RNR_REG_CPU_WAKEUP);
		writel((v & ~0xfu) | (tasks[i] & 0xfu),
		       regs + RNR_REG_CPU_WAKEUP);
		wmb();
		udelay(50);
	}
	udelay(2000);
	v = readl(regs + RNR_REG_PROFILING_STS);
	dev_info(priv->dev,
		 "m9w12[%s] restore done (#%lu): GCTRL=%08x PROF=%08x IDLE=%u THR=%u PC=%08x\n",
		 tag, priv->kaw_restores,
		 readl(regs + RNR_REG_GLOBAL_CTRL), v, (v >> 13) & 1u,
		 (v >> 14) & 0xfu, readl(regs + RNR_REG_PC_STS));
	bcm6858_m9w10_stats(priv, "postrestore");
	return 0;
}

static void bcm6858_c0_prewarm(struct bcm6858_xrdp *priv, const char *tag)
{
	void __iomem *regs = bcm6858_rnr_reg_base(priv, 0, 0);
	void __iomem *mem = bcm6858_rnr_mem_base(priv, 0, 0);
	u32 prof = 0, pc = 0;
	unsigned int i;

	for (i = 0; i < 200; i++) {	/* up to 20 ms */
		prof = readl(regs + RNR_REG_PROFILING_STS);
		pc = readl(regs + RNR_REG_PC_STS);
		if ((prof & BIT(13)) && ((prof >> 14) & 0xfu) == 5u &&
		    pc == 0x115u)
			break;
		udelay(100);
	}
	dev_info(priv->dev,
		 "m9w12[%s] prewarm: PROF=%08x IDLE=%u THR=%u PC=%08x 1808=%08x 2a28=%08x wait=%u %s\n",
		 tag, prof, (prof >> 13) & 1u, (prof >> 14) & 0xfu, pc,
		 readl(mem + 0x1808), readl(mem + 0x2a28), i * 100,
		 i < 200 ? "PASS" : "TIMEOUT");
}

/* ------------------------------------------------------------------------- */
/* m9w13: Top1a (EN soft restart + wake 1/2/4/5) / Top1b (full restore)      */
/* ------------------------------------------------------------------------- */

static void bcm6858_c0_aux(struct bcm6858_xrdp *priv, const char *tag)
{
	void __iomem *r0 = bcm6858_rnr_reg_base(priv, 0, 0);
	void __iomem *qb = priv->xrdp + XRDP_OFF_RNR_QUAD_REGS;
	void __iomem *mem = bcm6858_rnr_mem_base(priv, 0, 0);
	void __iomem *qm = priv->xrdp + XRDP_OFF_QM;
	void __iomem *dqm = priv->xrdp + BCM6858_DQM_BASE_OFF;

	dev_info(priv->dev,
		 "m9w13[%s] AUX quad0: 0x50 BKPT_CFG=%08x 0x58 BKPT_STS=%08x 0x70 CFG=%08x 0x570 PWRSAVE=%08x 0x574 PWRSTS=%08x\n",
		 tag, readl(qb + 0x50), readl(qb + 0x58), readl(qb + 0x70),
		 readl(qb + 0x570), readl(qb + 0x574));
	dev_info(priv->dev,
		 "m9w13[%s] AUX c0: 4c SCH_CFG=%08x INT_CTRL=%08x INT_MASK=%08x GCTRL=%08x WAKE=%08x PC=%08x PROF=%08x\n",
		 tag, readl(r0 + 0x4c), readl(r0 + RNR_REG_INT_CTRL),
		 readl(r0 + RNR_REG_INT_MASK), readl(r0 + RNR_REG_GLOBAL_CTRL),
		 readl(r0 + RNR_REG_CPU_WAKEUP), readl(r0 + RNR_REG_PC_STS),
		 readl(r0 + RNR_REG_PROFILING_STS));
	dev_info(priv->dev,
		 "m9w13[%s] AUX mem: 1808=%08x 2a24=%08x 2a28=%08x 2a2c=%08x 2a40=%08x 2a80=%08x 2a84=%08x 2a94=%08x 2a98=%08x 2c00=%08x\n",
		 tag, readl(mem + 0x1808), readl(mem + 0x2a24),
		 readl(mem + 0x2a28), readl(mem + 0x2a2c), readl(mem + 0x2a40),
		 readl(mem + 0x2a80), readl(mem + 0x2a84), readl(mem + 0x2a94),
		 readl(mem + 0x2a98), readl(mem + 0x2c00));
	dev_info(priv->dev,
		 "m9w13[%s] AUX q: UPD0=%08x PDFPTR161=%08x DQM161: push=%u pop=%u hd=%u tl=%u NE2=%08x PRDY2=%08x\n",
		 tag, readl(qm + 0x6500), readl(qm + 0x6000 + 4 * 161),
		 readl(dqm + 0x1c), readl(dqm + 0x20),
		 readl(dqm + 0xfb4 + 161 * 8), readl(dqm + 0xfb8 + 161 * 8),
		 readl(qm + 0x70 + 5 * 4), readl(qm + 0xa0 + 5 * 4));
}

static bool bcm6858_w13_pop_watch(struct bcm6858_xrdp *priv, const char *tag)
{
	void __iomem *dqm = priv->xrdp + BCM6858_DQM_BASE_OFF;
	u32 push0 = readl(dqm + 0x1c);
	u32 pop0 = readl(dqm + 0x20);
	u32 push, pop;
	unsigned int i;

	for (i = 0; i < 20; i++) {
		msleep(250);
		push = readl(dqm + 0x1c);
		pop = readl(dqm + 0x20);
		if (pop != pop0) {
			dev_info(priv->dev,
				 "m9w13[%s] POP WATCH: RECOVERED at +%u ms push=%u pop=%u (was %u/%u)\n",
				 tag, (i + 1) * 250, push, pop, push0, pop0);
			return true;
		}
	}
	push = readl(dqm + 0x1c);
	pop = readl(dqm + 0x20);
	dev_info(priv->dev,
		 "m9w13[%s] POP WATCH: NO POP after 5s push=%u pop=%u (was %u/%u)\n",
		 tag, push, pop, push0, pop0);
	return false;
}

static bool bcm6858_c0_top1a(struct bcm6858_xrdp *priv, const char *tag)
{
	void __iomem *regs = bcm6858_rnr_reg_base(priv, 0, 0);
	static const unsigned int tasks[] = { 1, 2, 4, 5 };
	u32 v;
	int i;
	bool ok;

	priv->w13_t1a++;
	dev_info(priv->dev,
		 "m9w13[%s] TOP1a start: GCTRL=%08x PROF=%08x PC=%08x WAKE=%08x\n",
		 tag, readl(regs + RNR_REG_GLOBAL_CTRL),
		 readl(regs + RNR_REG_PROFILING_STS), readl(regs + RNR_REG_PC_STS),
		 readl(regs + RNR_REG_CPU_WAKEUP));
	writel(0x01ffe700u, regs + RNR_REG_GLOBAL_CTRL);
	wmb();
	udelay(20);
	v = readl(regs + RNR_REG_PROFILING_STS);
	for (i = 0; i < 50000; i++) {
		if (v & BIT(13))
			break;
		udelay(1);
		v = readl(regs + RNR_REG_PROFILING_STS);
	}
	dev_info(priv->dev,
		 "m9w13[%s] TOP1a halted: PROF=%08x IDLE=%u THR=%u wait=%u us\n",
		 tag, v, (v >> 13) & 1u, (v >> 14) & 0xfu, i);
	writel(0x01ffe701u, regs + RNR_REG_GLOBAL_CTRL);
	wmb();
	udelay(100);
	for (i = 0; i < ARRAY_SIZE(tasks); i++) {
		v = readl(regs + RNR_REG_CPU_WAKEUP);
		writel((v & ~0xfu) | tasks[i], regs + RNR_REG_CPU_WAKEUP);
		wmb();
		udelay(1000);
		dev_info(priv->dev,
			 "m9w13[%s] TOP1a wake %u: WAKE=%08x PROF=%08x PC=%08x\n",
			 tag, tasks[i], readl(regs + RNR_REG_CPU_WAKEUP),
			 readl(regs + RNR_REG_PROFILING_STS),
			 readl(regs + RNR_REG_PC_STS));
	}
	ok = bcm6858_w13_pop_watch(priv, tag);
	if (ok) {
		priv->w13_recov++;
		priv->kaw_frozen = false;
		priv->kaw_stall = 0;
	}
	dev_info(priv->dev, "m9w13[%s] TOP1a result: %s\n", tag,
		 ok ? "RECOVERED" : "NO_RECOVERY");
	return ok;
}

static bool bcm6858_c0_top1b(struct bcm6858_xrdp *priv, const char *tag)
{
	bool ok;
	int rc;

	priv->w13_t1b++;
	dev_info(priv->dev,
		 "m9w13[%s] TOP1b start (halt + full CNTXT/MEM restore + EN + wake)\n",
		 tag);
	rc = bcm6858_c0_restore(priv, tag);
	if (rc) {
		dev_info(priv->dev, "m9w13[%s] TOP1b restore failed rc=%d\n",
			 tag, rc);
		return false;
	}
	ok = bcm6858_w13_pop_watch(priv, tag);
	if (ok) {
		priv->w13_recov++;
		priv->kaw_frozen = false;
		priv->kaw_stall = 0;
	}
	dev_info(priv->dev, "m9w13[%s] TOP1b result: %s\n", tag,
		 ok ? "RECOVERED" : "NO_RECOVERY");
	return ok;
}

/* ------------------------------------------------------------------------- */
/* m9w26: read-only multiport A-group dump (docs/plans/m9-multiport-recon.md  */
/* §3 A组).  Reads only: LPORT/QEGPHY/MAB/XLMAC registers, MDIO C22 reads     */
/* (arms LPORT_MDIO_CMD exactly like the existing probe mdio_scan; no PHY    */
/* reg is written), core1 RX flow table bytes, BBH_RX0..3 / BBH_TX1..3        */
/* registers and QM/DQM/DS_TM state.  No configuration register is written.  */
/* ------------------------------------------------------------------------- */
#define BCM6858_BBH_RX_BASE_OFF		0xd02000u	/* 0x82d02000 - 0x82000000 */
#define BCM6858_BBH_RX_STRIDE		0x4000u

static void bcm6858_m9w26_mpa_dump(struct bcm6858_xrdp *priv, const char *tag)
{
	struct device *dev = priv->dev;
	void __iomem *lc = priv->lport + LPORT_CTRL_OFFSET;
	void __iomem *mab = priv->lport + LPORT_MAB_OFFSET;
	void __iomem *m1 = bcm6858_rnr_mem_base(priv, 0, 1);
	void __iomem *m0 = bcm6858_rnr_mem_base(priv, 0, 0);
	void __iomem *qm = priv->xrdp + XRDP_OFF_QM;
	void __iomem *dqm = priv->xrdp + BCM6858_DQM_BASE_OFF;
	static const u32 flows[] = { 287, 289, 291, 293, 295 };
	static const int mdio_addrs[] = { 1, 2, 3, 4 };
	u32 v, w;
	int i, port;

	/* ---- A1: LPORT control / reset-related registers (read-only) ---- */
	v = readl(lc + 0x00);
	dev_info(dev,
		 "M9MP[%s] A1: LPORT_CNTRL=0x%08x (P4_MODE=%u GPORT_SEL_4=%u GPORT_SEL_0..3=0x%x; GPORT_SEL_1=%u GPORT_SEL_2=%u GPORT_SEL_3=%u)\n",
		 tag, v, (v >> 9) & 1u, (v >> 4) & 1u, v & 0xfu,
		 (v >> 1) & 1u, (v >> 2) & 1u, (v >> 3) & 1u);
	dev_info(dev,
		 "M9MP[%s] A1: LPORT_REVISION=0x%08x QEGPHY_REVISION=0x%08x MAB_CNTRL=0x%08x (GMII_RX_RST=0x%x GMII_TX_RST=0x%x) MAB_TX_WRR=0x%08x MAB_STATUS=0x%08x\n",
		 tag, readl(lc + 0x04), readl(lc + 0x08),
		 readl(mab + 0x00), readl(mab + 0x00) & 0xfu,
		 (readl(mab + 0x00) >> 8) & 0xfu, readl(mab + 0x04),
		 readl(mab + 0x10));

	/* ---- A2: QEGPHY power / PLL ------------------------------------- */
	v = readl(lc + 0x44);
	w = readl(lc + 0x48);
	dev_info(dev,
		 "M9MP[%s] A2: QEGPHY_TEST_CNTRL=0x%08x QEGPHY_CNTRL=0x%08x [PHY_PHYAD=%u EXT_PWR_DOWN=0x%x PHY_RESET=%u CK25_EN=%u IDDQ_GLOBAL=%u FORCE_DLL_EN=%u IDDQ_BIAS=%u]\n",
		 tag, readl(lc + 0x40), v, (v >> 12) & 0x1fu, (v >> 1) & 0xfu,
		 (v >> 8) & 1u, (v >> 7) & 1u, (v >> 6) & 1u, (v >> 5) & 1u,
		 v & 1u);
	dev_info(dev,
		 "M9MP[%s] A2: QEGPHY_STATUS=0x%08x [PLL_LOCK=%u RCLK_LOCK=0x%x] port_power: port0=%s port1=%s port2=%s port3=%s\n",
		 tag, w, (w >> 8) & 1u, (w >> 9) & 0xfu,
		 (v & BIT(1)) ? "OFF" : "ON", (v & BIT(2)) ? "OFF" : "ON",
		 (v & BIT(3)) ? "OFF" : "ON", (v & BIT(4)) ? "OFF" : "ON");

	/* ---- A3: MDIO addr 1..4 ID/BMCR/BMSR(x2)/ANAR/ANLPAR/1000BASE-T --- */
	for (i = 0; i < ARRAY_SIZE(mdio_addrs); i++) {
		int a = mdio_addrs[i];
		u16 id1 = 0, id2 = 0, bmcr = 0, bmsr = 0, bmsr2 = 0;
		u16 anar = 0, anlpar = 0, st1000 = 0;
		int e[8];

		mutex_lock(&priv->mdio_lock);
		e[0] = bcm6858_mdio_c22_read_locked(priv, a, 2, &id1);
		e[1] = bcm6858_mdio_c22_read_locked(priv, a, 3, &id2);
		e[2] = bcm6858_mdio_c22_read_locked(priv, a, 0, &bmcr);
		e[3] = bcm6858_mdio_c22_read_locked(priv, a, 1, &bmsr);
		e[4] = bcm6858_mdio_c22_read_locked(priv, a, 1, &bmsr2);
		e[5] = bcm6858_mdio_c22_read_locked(priv, a, 4, &anar);
		e[6] = bcm6858_mdio_c22_read_locked(priv, a, 5, &anlpar);
		e[7] = bcm6858_mdio_c22_read_locked(priv, a, 9, &st1000);
		mutex_unlock(&priv->mdio_lock);
		if (e[0] || e[1]) {
			dev_warn(dev,
				 "M9MP[%s] A3: mdio addr%d id err=%d/%d (bmcr err=%d bmsr err=%d/%d)\n",
				 tag, a, e[0], e[1], e[2], e[3], e[4]);
			continue;
		}
		dev_info(dev,
			 "M9MP[%s] A3: mdio addr%d id=0x%04x%04x bmcr=0x%04x bmsr=0x%04x bmsr2=0x%04x anar=0x%04x anlpar=0x%04x stat1000=0x%04x (LSTATUS=%u ANEG=%u LPA1000=%u; errs=%d,%d,%d,%d,%d,%d)\n",
			 tag, a, id1, id2, bmcr, bmsr, bmsr2, anar, anlpar,
			 st1000, (bmsr2 >> 2) & 1u, (bmsr2 >> 5) & 1u,
			 (st1000 >> 11) & 1u, e[2], e[3], e[4], e[5], e[6], e[7]);
	}

	/* ---- A4: XLMAC port1/2/3 (before any port2/3 config) ---- */
	for (port = 1; port <= 3; port++) {
		void __iomem *x = bcm6858_xlmac_base(priv, port);
		u64 sa_tx = bcm6858_xlmac_rd64(priv, port, XLMAC_REG_TX_MAC_SA);
		u64 sa_rx = bcm6858_xlmac_rd64(priv, port, XLMAC_REG_RX_MAC_SA);

		dev_info(dev,
			 "M9MP[%s] A4: xlmac port%u @lport+0x%03x CTRL=0x%08x MODE=0x%08x TX_CTRL=0x%08x RX_CTRL=0x%08x RX_MAX=0x%08x PAUSE=0x%08x EEE=0x%08x TX_SA=%012llx RX_SA=%012llx\n",
			 tag, port, (port & 3u) * 0x400u,
			 readl(x + XLMAC_REG_CTRL), readl(x + XLMAC_REG_MODE),
			 readl(x + XLMAC_REG_TX_CTRL),
			 readl(x + XLMAC_REG_RX_CTRL),
			 readl(x + XLMAC_REG_RX_MAX_SIZE),
			 readl(x + XLMAC_REG_PAUSE_CTRL),
			 readl(x + XLMAC_REG_EEE_CTRL),
			 (unsigned long long)sa_tx, (unsigned long long)sa_rx);
	}
	{
		void __iomem *conf = priv->lport + LPORT_XLMAC_CONF_OFFSET;

		dev_info(dev,
			 "M9MP[%s] A4: XLMAC_CONF(id0 @lport+0x5000) 0x00..0x20: %08x %08x %08x %08x %08x %08x %08x %08x %08x\n",
			 tag, readl(conf + 0x00), readl(conf + 0x04),
			 readl(conf + 0x08), readl(conf + 0x0c),
			 readl(conf + 0x10), readl(conf + 0x14),
			 readl(conf + 0x18), readl(conf + 0x1c),
			 readl(conf + 0x20));
	}

	/* ---- A5: core1 RX flow table (flow n at m1 + 2*n) ---- */
	for (i = 0; i < ARRAY_SIZE(flows); i++) {
		u32 off = flows[i] * 2u;
		u8 b0 = readb(m1 + off), b1 = readb(m1 + off + 1);
		u16 be16 = ((u16)b0 << 8) | b1;

		dev_info(dev,
			 "M9MP[%s] A5: flow%u off=m1+0x%03x raw=%02x %02x be16=0x%04x vport=%u counter_lo=0x%02x\n",
			 tag, flows[i], off, b0, b1, be16, (be16 >> 11) & 0x1fu,
			 be16 & 0xffu);
	}

	/* ---- A6: BBH_RX0..3 + BBH_TX1..3 read-only registers ---- */
	for (i = 0; i < 4; i++) {
		void __iomem *rx = priv->xrdp + BCM6858_BBH_RX_BASE_OFF +
				   (size_t)i * BCM6858_BBH_RX_STRIDE;

		dev_info(dev,
			 "M9MP[%s] A6: BBH_RX%u BBCFG=0x%08x DISPVIQ=0x%08x ENABLE=0x%08x SBPMCFG=0x%08x MACMODE=0x%08x RXRSTRST=0x%08x RXDBGSEL=0x%08x NONETH=0x%08x PERFLOWTH=0x%08x\n",
			 tag, i, readl(rx + 0x00), readl(rx + 0x04),
			 readl(rx + 0x3c), readl(rx + 0x64), readl(rx + 0x60),
			 readl(rx + 0x68), readl(rx + 0x6c), readl(rx + 0x74),
			 readl(rx + 0x48));
	}
	for (i = 1; i <= 3; i++) {
		void __iomem *tx = bcm6858_bbh_tx_inst(priv, i);

		if (!tx)
			continue;
		dev_info(dev,
			 "M9MP[%s] A6: BBH_TX%u BBCFG=0x%08x DDRCFG=0x%08x SBPMCFG=0x%08x PDBASE=0x%08x PDSIZE=0x%08x\n",
			 tag, i, readl(tx + 0x00), readl(tx + 0x0c),
			 readl(tx + 0x28), readl(tx + 0x400),
			 readl(tx + 0x450));
	}

	/* ---- A7: q161/162/163 (QM per-queue + DQM + DS_TM tables) ---- */
	dev_info(dev,
		 "M9MP[%s] A7: QM g0 RNRC=0x%08x QCFG=0x%08x PDFIFO_CFG=0x%08x UPDFIFO_CFG=0x%08x\n",
		 tag, readl(qm + 0x300), readl(qm + 0x304),
		 readl(qm + 0x308), readl(qm + 0x30c));
	{
		u32 wd = 161u / 32u;

		dev_info(dev,
			 "M9MP[%s] A7: QM words[%u] (q160..191) FULL=0x%08x NOTEMPTY=0x%08x POPRDY=0x%08x (q161..163 mask=0x6)\n",
			 tag, wd, readl(qm + 0x40u + wd * 4u),
			 readl(qm + 0x70u + wd * 4u),
			 readl(qm + 0xa0u + wd * 4u));
	}
	for (i = 161; i <= 163; i++) {
		u32 q = (u32)i;
		u32 p = readl(qm + 0x6000u + q * 4u);

		dev_info(dev,
			 "M9MP[%s] A7: q%u QCTX=0x%08x PDFIFO_PTR=0x%08x (WR=%u RD=%u) TV=0x%08x DV=0x%08x DQM: STATUS=0x%08x HEAD=0x%08x TAIL=0x%08x SZ=0x%08x CFGA=0x%08x CFGB=0x%08x\n",
			 tag, q, readl(qm + 0x800u + q * 4u), p,
			 p & 0xfu, (p >> 8) & 0xfu,
			 readl(qm + 0x2000u + q * 8u),
			 readl(qm + 0x3000u + q * 8u),
			 readl(dqm + 0x7b4u + q * 4u),
			 readl(dqm + 0xfb4u + q * 8u),
			 readl(dqm + 0xfb8u + q * 8u),
			 readl(dqm + 0x1fb4u + q * 32u),
			 readl(dqm + 0x1fb8u + q * 32u),
			 readl(dqm + 0x1fbcu + q * 32u));
	}
	for (i = 0; i < 8; i++) {
		u32 o = 0x1800u + (u32)i * 8u;
		u32 w0 = readl(m0 + o);
		u32 w1 = readl(m0 + o + 4u);
		u32 b0 = w0 & 0xffu, b1 = (w0 >> 8) & 0xffu;
		u32 b2 = (w0 >> 16) & 0xffu, b3 = (w0 >> 24) & 0xffu;

		dev_info(dev,
			 "M9MP[%s] A7: dstm schedq[%d] w0=0x%08x w1=0x%08x en=%u prefetch=%u block_type=%u rl_en=%u bbhq=%u sched_idx=%u qbm=0x%02x rl_idx=%u quantum=%u deficit=0x%04x\n",
			 tag, i, w0, w1, (b0 >> 4) & 1u, (b0 >> 5) & 1u,
			 (b0 >> 6) & 1u, (b0 >> 7) & 1u, b1 & 0x3fu, b2, b3,
			 w1 & 0xffu, (w1 >> 8) & 0xffu, (w1 >> 16) & 0xffffu);
	}
	for (i = 0; i < 4; i++) {
		u32 o = 0x1e00u + (u32)i * 16u;

		dev_info(dev,
			 "M9MP[%s] A7: dstm basicsched[%d] w0..3=0x%08x 0x%08x 0x%08x 0x%08x\n",
			 tag, i, readl(m0 + o), readl(m0 + o + 4u),
			 readl(m0 + o + 8u), readl(m0 + o + 12u));
	}
	dev_info(dev,
		 "M9MP[%s] A7: dstm bbh_tx_queue_id[0..1]=0x%08x 0x%08x first_queue_mapping(0x2a95)=0x%02x flush_cfg(0x2a26)=0x%02x 0x2a27=0x%02x action_ptr(0x2a00..)=0x%08x 0x%08x\n",
		 tag, readl(m0 + 0x2a28u), readl(m0 + 0x2a2cu),
		 readb(m0 + 0x2a95u), readb(m0 + 0x2a26u), readb(m0 + 0x2a27u),
		 readl(m0 + 0x2a00u), readl(m0 + 0x2a04u));
	dev_info(dev,
		 "M9MP[%s] A7: dstm update_fifo_table(0x2a40..0x2a5c)=%08x %08x %08x %08x %08x %08x %08x %08x\n",
		 tag, readl(m0 + 0x2a40u), readl(m0 + 0x2a44u),
		 readl(m0 + 0x2a48u), readl(m0 + 0x2a4cu),
		 readl(m0 + 0x2a50u), readl(m0 + 0x2a54u),
		 readl(m0 + 0x2a58u), readl(m0 + 0x2a5cu));
}


static int bcm6858_hw_tx_port(struct bcm6858_xrdp *priv, const u8 *frame,
			      u32 len, const char *tag, bool verbose,
			      unsigned int lport, bool sleepable);

/* m9w27: read (clear-on-read) the BBH_TX debug counters 0x700..0x73c. */
static void bcm6858_m9w27_btx_counters_read(void __iomem *tx, u32 *out)
{
	static const u32 offs[13] = {
		0x700, 0x704, 0x708, 0x710, 0x714, 0x718, 0x71c,
		0x724, 0x728, 0x730, 0x734, 0x738, 0x73c,
	};
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(offs); i++)
		out[i] = readl(tx + offs[i]);
}

/*
 * m9w27: internal TX test entry (debugfs "mp_tx <lport 2|3> <count>").
 * Sends <count> 60-byte test frames through hw_tx on the given logical port
 * and prints BBH_TX<inst> debug counters, DQM global push/pop and the
 * q161/q162/q163 DQM HEAD/TAIL and PDFIFO_PTR before and after.
 */
static int bcm6858_m9w27_mp_tx(struct bcm6858_xrdp *priv, unsigned int lport,
			       unsigned int count)
{
	struct device *dev = priv->dev;
	const struct bcm6858_mp_port *mp = bcm6858_mp_port_get(lport);
	void __iomem *tx, *qm = priv->xrdp + XRDP_OFF_QM;
	void __iomem *dqm = priv->xrdp + BCM6858_DQM_BASE_OFF;
	u32 db[13], da[13], pb, pa, pob, poa;
	u32 qb[3], qa[3], hb[3], ha[3], tb[3], ta[3];
	u8 frame[60], mac[6];
	unsigned int i, ok = 0;
	int rc = 0, last_rc = 0;

	if (!mp || count == 0 || count > 64)
		return -EINVAL;
	if (!(lan_ports & BIT(mp->lport_idx))) {
		dev_warn(dev, "m9w27 mp_tx: lport %u not enabled (lan_ports=0x%x)\n",
			 lport, lan_ports);
		return -EINVAL;
	}
	tx = bcm6858_bbh_tx_inst(priv, mp->bbh_tx_inst);
	if (!tx)
		return -ENODEV;

	for (i = 0; i < 3; i++) {
		u32 q = 161u + i;

		qb[i] = readl(qm + 0x6000u + q * 4u);
		hb[i] = readl(dqm + 0xfb4u + q * 8u);
		tb[i] = readl(dqm + 0xfb8u + q * 8u);
	}
	pb = readl(dqm + 0x1cu);
	pob = readl(dqm + 0x20u);
	dev_info(dev,
		 "m9w27 mp_tx start: lport=%u tx_inst=%u first_q=%u count=%u DQM push=%u pop=%u q161/162/163 HEAD=%u/%u/%u TAIL=%u/%u/%u PDFPTR=%08x/%08x/%08x\n",
		 lport, mp->bbh_tx_inst, mp->first_q, count, pb, pob,
		 hb[0], hb[1], hb[2], tb[0], tb[1], tb[2],
		 qb[0], qb[1], qb[2]);
	bcm6858_m9w27_btx_counters_read(tx, db);

	memset(frame, 0xff, 6);
	bcm6858_mp_mac(mac, mp->lport_idx);
	memcpy(frame + 6, mac, 6);
	frame[12] = 0x88;
	frame[13] = 0xb5;
	memcpy(frame + 14, "M9MPTX", 6);
	frame[20] = (u8)mp->lport_idx;
	for (i = 0; i < count; i++) {
		frame[21] = (u8)i;
		last_rc = bcm6858_hw_tx_port(priv, frame, sizeof(frame),
					     "mptx", true, lport, true);
		if (!last_rc)
			ok++;
		else
			rc = last_rc;
	}
	bcm6858_m9w27_btx_counters_read(tx, da);
	for (i = 0; i < 3; i++) {
		u32 q = 161u + i;

		qa[i] = readl(qm + 0x6000u + q * 4u);
		ha[i] = readl(dqm + 0xfb4u + q * 8u);
		ta[i] = readl(dqm + 0xfb8u + q * 8u);
	}
	pa = readl(dqm + 0x1cu);
	poa = readl(dqm + 0x20u);
	dev_info(dev,
		 "m9w27 mp_tx done: lport=%u sent=%u/%u consumed_ok=%u last_rc=%d DQM push=%u(+%u) pop=%u(+%u) q161/162/163 HEAD=%u/%u/%u TAIL=%u/%u/%u PDFPTR=%08x/%08x/%08x\n",
		 lport, ok, count, ok, last_rc, pa, pa - pb, poa, poa - pob,
		 ha[0], ha[1], ha[2], ta[0], ta[1], ta[2],
		 qa[0], qa[1], qa[2]);
	dev_info(dev,
		 "m9w27 mp_tx BBH_TX%u delta: SRAMPD=%u DDRPD=%u PDDROP=%u STSCNT=%u STSDROP=%u MSGCNT=%u MSGDROP=%u FLUSHPKTS=%u LENERR=%u SRAMPKT=%u DDRPKT=%u SRAMBYTE=%u DDRBYTE=%u\n",
		 mp->bbh_tx_inst, da[0] - db[0], da[1] - db[1], da[2] - db[2],
		 da[3] - db[3], da[4] - db[4], da[5] - db[5], da[6] - db[6],
		 da[7] - db[7], da[8] - db[8], da[9] - db[9], da[10] - db[10],
		 da[11] - db[11], da[12] - db[12]);
	return rc;
}

/* ------------------------------------------------------------------------- */
/* m9w33a: read-only TX diagnostics (txdiag / txmon / txmonlog)               */
/* ------------------------------------------------------------------------- */

/*
 * One-shot read-only snapshot of the DS->TX path for lport 1..3 (0 = all).
 * No register write and no tx_lock.  BBH_TX instances are selected per
 * lport (inst1/2/3 = 0x82d04000/0x82d08000/0x82d0c000).
 */
static void bcm6858_m9w33_txdiag(struct bcm6858_xrdp *priv, unsigned int lp_sel)
{
	struct device *dev = priv->dev;
	void __iomem *qm = priv->xrdp + XRDP_OFF_QM;
	void __iomem *dqm = priv->xrdp + BCM6858_DQM_BASE_OFF;
	void __iomem *m0 = bcm6858_rnr_mem_base(priv, 0, 0);
	void __iomem *r0 = bcm6858_rnr_reg_base(priv, 0, 0);
	void __iomem *r2 = bcm6858_rnr_reg_base(priv, 0, 2);
	unsigned int lp, inst;

	dev_info(dev,
		 "m9w33[diag] QM SW_RST_CTRL=0x%08x EGRESS_FLUSH_QUEUE=0x%08x\n",
		 readl(qm + 0x04), readl(qm + 0x11c));
	dev_info(dev,
		 "m9w33[diag] core0 M0: schedq[1..3] w0/w1 %08x/%08x %08x/%08x %08x/%08x | 0x2a28=%08x 0x2a2c=%08x | 0x2a40..4c=%08x %08x %08x %08x | 0x2a80=%08x %08x\n",
		 readl(m0 + 0x1808), readl(m0 + 0x180c),
		 readl(m0 + 0x1810), readl(m0 + 0x1814),
		 readl(m0 + 0x1818), readl(m0 + 0x181c),
		 readl(m0 + 0x2a28), readl(m0 + 0x2a2c),
		 readl(m0 + 0x2a40), readl(m0 + 0x2a44),
		 readl(m0 + 0x2a48), readl(m0 + 0x2a4c),
		 readl(m0 + 0x2a80), readl(m0 + 0x2a84));
	dev_info(dev,
		 "m9w33[diag] c0[WK=%08x PC=%08x PROF=%08x] c2[WK=%08x PC=%08x PROF=%08x]\n",
		 readl(r0 + RNR_REG_CPU_WAKEUP), readl(r0 + RNR_REG_PC_STS),
		 readl(r0 + RNR_REG_PROFILING_STS),
		 readl(r2 + RNR_REG_CPU_WAKEUP), readl(r2 + RNR_REG_PC_STS),
		 readl(r2 + RNR_REG_PROFILING_STS));

	for (lp = 1; lp <= 3; lp++) {
		u32 q, nw, pp, hd, tl, cfga, cfgb, sz, st, tv0, tv1, dv0, dv1;
		u32 ne, pr, fl;

		if (lp_sel && lp != lp_sel)
			continue;
		q = 160u + lp;
		nw = q >> 5;
		pp = readl(qm + 0x6000u + q * 4u);
		hd = readl(dqm + 0xfb4u + q * 8u);
		tl = readl(dqm + 0xfb8u + q * 8u);
		sz = readl(dqm + 0x1fb4u + q * 32u);
		cfga = readl(dqm + 0x1fb8u + q * 32u);
		cfgb = readl(dqm + 0x1fbcu + q * 32u);
		st = readl(dqm + 0x7b4u + q * 4u);
		tv0 = readl(qm + 0x2000u + q * 8u);
		tv1 = readl(qm + 0x2000u + q * 8u + 4u);
		dv0 = readl(qm + 0x3000u + q * 8u);
		dv1 = readl(qm + 0x3000u + q * 8u + 4u);
		ne = readl(qm + 0x70u + nw * 4u);
		pr = readl(qm + 0xa0u + nw * 4u);
		fl = readl(qm + 0x40u + nw * 4u);
		dev_info(dev,
			 "m9w33[diag] lport%u q%u: PDFIFO_PTR=0x%08x(WR=%u RD=%u) DQM HEAD=%u TAIL=%u pend=%d SZ=0x%08x CFGA=0x%08x CFGB=0x%08x ST=0x%08x TV=%u/%u DV=%u/%u NE=%08x PR=%08x FULL=%08x QCTX=0x%08x DQM_push=%u DQM_pop=%u\n",
			 lp, q, pp, pp & 0xfu, (pp >> 8) & 0xfu,
			 hd, tl, (s32)(tl - hd), sz, cfga, cfgb, st,
			 tv0, tv1, dv0, dv1, ne, pr, fl,
			 readl(qm + 0x800u + q * 4u),
			 readl(dqm + 0x1cu), readl(dqm + 0x20u));
	}
	/*
	 * One-shot read of the clear-on-read BBH_TX 0x700..0x73c debug
	 * counters (same behaviour as the existing btx_dump / tick).
	 */
	for (inst = 1; inst <= 3; inst++) {
		void __iomem *tx = bcm6858_bbh_tx_inst(priv, inst);

		if (!tx)
			continue;
		dev_info(dev,
			 "m9w33[diag] BBH_TX%u: SRAMPD=%u SRAMPKT=%u SRAMBYTE=%u LENERR=%u DDRPD=%u PDDROP=%u STSCNT=%u STSDROP=%u MSGCNT=%u MSGDROP=%u FLUSHPKTS=%u DDRPKT=%u DDRBYTE=%u\n",
			 inst, readl(tx + 0x700), readl(tx + 0x730),
			 readl(tx + 0x738), readl(tx + 0x728),
			 readl(tx + 0x704), readl(tx + 0x708),
			 readl(tx + 0x710), readl(tx + 0x714),
			 readl(tx + 0x718), readl(tx + 0x71c),
			 readl(tx + 0x724), readl(tx + 0x734),
			 readl(tx + 0x73c));
	}
	for (inst = 0; inst < 4; inst++) {
		void __iomem *rx = priv->xrdp + BCM6858_BBH_RX_BASE_OFF +
				   (size_t)inst * BCM6858_BBH_RX_STRIDE;

		dev_info(dev,
			 "m9w33[diag] BBH_RX%u: BBCFG=0x%08x ENABLE=0x%08x SBPMCFG=0x08%x MACMODE=0x%08x RXRSTRST=0x%08x RXDBGSEL=0x%08x PERFLOWTH=0x%08x\n",
			 inst, readl(rx + 0x00), readl(rx + 0x3c),
			 readl(rx + 0x64), readl(rx + 0x60), readl(rx + 0x68),
			 readl(rx + 0x6c), readl(rx + 0x48));
	}
	dev_info(dev,
		 "m9w33[diag] q161-old: PDFIFO_PTR=0x%08x DQM HEAD=%u TAIL=%u CFGB=0x%08x | tx_att total=%lu ok=%lu fail=%lu ser=%lu | wedge=%lu stall=%u frozen=%d ka_sent=%lu ka_bad=%lu rxvp=%lu/%lu\n",
		 readl(qm + 0x6000u + 161u * 4u),
		 readl(dqm + 0xfb4u + 161u * 8u),
		 readl(dqm + 0xfb8u + 161u * 8u),
		 readl(dqm + 0x1fbcu + 161u * 32u),
		 priv->tx_att_total, priv->tx_att_ok, priv->tx_att_fail,
		 priv->tx_att_ser, priv->kaw_wedges, priv->kaw_stall,
		 priv->kaw_frozen ? 1 : 0, priv->ka_sent, priv->ka_bad,
		 priv->rxvp_ok, priv->rxvp_drop);
}

/*
 * txmon sample: only non-clearing, side-effect-free reads (no BBH_TX DBG
 * 0x700.. counters here, those are clear-on-read; no register writes, no
 * tx_lock).
 */
static void bcm6858_m9w33_txmon_sample(struct bcm6858_xrdp *priv,
				       char *line, size_t lsz)
{
	void __iomem *qm = priv->xrdp + XRDP_OFF_QM;
	void __iomem *dqm = priv->xrdp + BCM6858_DQM_BASE_OFF;
	void __iomem *m0 = bcm6858_rnr_mem_base(priv, 0, 0);
	void __iomem *r0 = bcm6858_rnr_reg_base(priv, 0, 0);
	void __iomem *r2 = bcm6858_rnr_reg_base(priv, 0, 2);
	u64 dt_ms = (ktime_get_ns() - priv->txmon_t0_ns) / 1000000ull;
	u32 q, hd[3], tl[3], pp[3], cfgb[3], tv[3], dv[3], sq[3];
	u32 ne, pr, fl;
	unsigned int i;

	for (i = 0; i < 3; i++) {
		q = 161u + i;
		hd[i] = readl(dqm + 0xfb4u + q * 8u);
		tl[i] = readl(dqm + 0xfb8u + q * 8u);
		pp[i] = readl(qm + 0x6000u + q * 4u);
		cfgb[i] = readl(dqm + 0x1fbcu + q * 32u);
		tv[i] = readl(qm + 0x2000u + q * 8u);
		dv[i] = readl(qm + 0x3000u + q * 8u);
		sq[i] = readl(m0 + 0x1800u + (i + 1u) * 8u);
	}
	ne = readl(qm + 0x70u + 5u * 4u);	/* queues 160..191 word */
	pr = readl(qm + 0xa0u + 5u * 4u);
	fl = readl(qm + 0x40u + 5u * 4u);
	scnprintf(line, lsz,
		  "MON dt=%lums hd=%u/%u/%u tl=%u/%u/%u pp=%04x/%04x/%04x cfg=%08x/%08x/%08x tv=%u/%u/%u dv=%u/%u/%u ne=%08x pr=%08x fl=%08x sq=%08x/%08x/%08x qid=%08x/%08x upd=%08x/%08x rst=%08x efl=%08x push=%u pop=%u c0=%08x/%08x/%08x c2=%08x/%08x",
		  (unsigned long)dt_ms,
		  hd[0], hd[1], hd[2], tl[0], tl[1], tl[2],
		  pp[0], pp[1], pp[2], cfgb[0], cfgb[1], cfgb[2],
		  tv[0], tv[1], tv[2], dv[0], dv[1], dv[2], ne, pr, fl,
		  sq[0], sq[1], sq[2],
		  readl(m0 + 0x2a28), readl(m0 + 0x2a2c),
		  readl(m0 + 0x2a40), readl(m0 + 0x2a44),
		  readl(qm + 0x04), readl(qm + 0x11c),
		  readl(dqm + 0x1c), readl(dqm + 0x20),
		  readl(r0 + RNR_REG_PC_STS),
		  readl(r0 + RNR_REG_PROFILING_STS),
		  readl(r0 + RNR_REG_CPU_WAKEUP),
		  readl(r2 + RNR_REG_PC_STS), readl(r2 + RNR_REG_CPU_WAKEUP));
}

static void bcm6858_m9w33_txmon_work(struct work_struct *work)
{
	struct bcm6858_xrdp *priv = container_of(to_delayed_work(work),
						 struct bcm6858_xrdp,
						 txmon_work);
	char line[BCM6858_TXMON_LINE];

	if (priv->stopping || !priv->txmon_left)
		return;
	bcm6858_m9w33_txmon_sample(priv, line, sizeof(line));
	priv->txmon_left--;
	priv->txmon_samples++;
	if (priv->txmon_ring) {
		unsigned int slot = priv->txmon_ring_wr % BCM6858_TXMON_RING;

		strscpy(priv->txmon_ring + (size_t)slot * BCM6858_TXMON_LINE,
			line, BCM6858_TXMON_LINE);
		priv->txmon_ring_wr++;
	}
	dev_info(priv->dev, "M9W33 %s\n", line);
	if (priv->txmon_left && !priv->stopping)
		schedule_delayed_work(&priv->txmon_work,
				      msecs_to_jiffies(priv->txmon_interval_ms));
}

static int bcm6858_m9w33_txmon_start(struct bcm6858_xrdp *priv,
				     unsigned int secs, unsigned int ival_ms)
{
	if (!secs || secs > 300 || ival_ms < 20 || ival_ms > 10000)
		return -EINVAL;
	if (!priv->txmon_ring)
		return -ENOMEM;
	priv->txmon_left = (secs * 1000u + ival_ms - 1u) / ival_ms;
	if (!priv->txmon_left)
		priv->txmon_left = 1;
	priv->txmon_interval_ms = ival_ms;
	priv->txmon_t0_ns = ktime_get_ns();
	cancel_delayed_work_sync(&priv->txmon_work);
	schedule_delayed_work(&priv->txmon_work, 0);
	return 0;
}

static void bcm6858_m9w33_txmonlog(struct bcm6858_xrdp *priv, unsigned int n)
{
	unsigned int have = priv->txmon_samples < BCM6858_TXMON_RING ?
			    priv->txmon_samples : BCM6858_TXMON_RING;
	unsigned int i, start;

	if (!priv->txmon_ring)
		return;
	if (!n || n > have)
		n = have < 24u ? have : 24u;
	if (!n) {
		dev_info(priv->dev, "m9w33[ring] empty (samples=%u)\n",
			 priv->txmon_samples);
		return;
	}
	start = (priv->txmon_ring_wr + BCM6858_TXMON_RING - n) %
		BCM6858_TXMON_RING;
	dev_info(priv->dev, "m9w33[ring] %u/%u lines:\n", n,
		 priv->txmon_samples);
	for (i = 0; i < n; i++) {
		const char *l = priv->txmon_ring +
				(size_t)((start + i) % BCM6858_TXMON_RING) *
				BCM6858_TXMON_LINE;

		dev_info(priv->dev, "M9W33 RING %s\n", l);
	}
}

static ssize_t bcm6858_rx_state_write(struct file *file, const char __user *ubuf,
				      size_t len, loff_t *ppos)
{
	struct seq_file *s = file->private_data;
	struct bcm6858_xrdp *priv = s->private;
	char buf[128], cmd[16];
	unsigned int a = 0, b = 0, c = 0;
	u32 v;
	int n;

	if (len == 0 || len >= sizeof(buf))
		return -EINVAL;
	if (copy_from_user(buf, ubuf, len))
		return -EFAULT;
	buf[len] = '\0';
	if (!strncmp(buf, "link", 4)) {
		unsigned int i;

		for (i = 0; i < ARRAY_SIZE(bcm6858_mp_ports); i++) {
			const struct bcm6858_mp_port *mp =
				&bcm6858_mp_ports[i];
			struct net_device *pnd =
				priv->ndev_by_lport[mp->lport_idx];

			dev_info(priv->dev,
				 "m9w28 LINK: lport=%u phy%d enabled=%d dev=%s link=%d carrier=%d phydev=%s\n",
				 mp->lport_idx, mp->phy_addr,
				 (lan_ports & BIT(mp->lport_idx)) ? 1 : 0,
				 pnd ? pnd->name : "-",
				 priv->last_link[mp->lport_idx],
				 pnd ? (netif_carrier_ok(pnd) ? 1 : 0) : 0,
				 priv->phydev[mp->lport_idx] ? "bound" : "none");
		}
		wmb();
		return len;
	}
	if (!strncmp(buf, "mp_tx", 5)) {
		unsigned int p = 0, cnt = 0;

		if (sscanf(buf + 5, "%u %u", &p, &cnt) != 2)
			return -EINVAL;
		dev_info(priv->dev, "m9w27[cmd] mp_tx port=%u count=%u rc=%d\n",
			 p, cnt, bcm6858_m9w27_mp_tx(priv, p, cnt));
		wmb();
		return len;
	}
	if (!strncmp(buf, "txdiag", 6)) {
		unsigned int lp = 0;

		if (sscanf(buf + 6, "%u", &lp) == 1 && (lp < 1 || lp > 3))
			return -EINVAL;
		bcm6858_m9w33_txdiag(priv, lp);
		wmb();
		return len;
	}
	if (!strncmp(buf, "txmonlog", 8)) {
		unsigned int nn = 0;

		sscanf(buf + 8, "%u", &nn);
		bcm6858_m9w33_txmonlog(priv, nn);
		wmb();
		return len;
	}
	if (!strncmp(buf, "txmonstop", 9)) {
		priv->txmon_left = 0;
		cancel_delayed_work_sync(&priv->txmon_work);
		dev_info(priv->dev, "m9w33[cmd] txmonstop (samples=%u)\n",
			 priv->txmon_samples);
		return len;
	}
	if (!strncmp(buf, "txmon", 5)) {
		unsigned int secs = 0, ival = 0;
		int rc;

		if (sscanf(buf + 5, "%u %u", &secs, &ival) != 2)
			return -EINVAL;
		rc = bcm6858_m9w33_txmon_start(priv, secs, ival);
		dev_info(priv->dev,
			 "m9w33[cmd] txmon secs=%u interval=%u ms rc=%d\n",
			 secs, ival, rc);
		wmb();
		return rc ? rc : len;
	}
	n = sscanf(buf, "%15s %x %x %x", cmd, &a, &b, &c);
	if (n < 1)
		return -EINVAL;
	if (!strcmp(cmd, "qw") && n == 3) {
		writel(b, priv->xrdp + XRDP_OFF_QM + a);
		dev_info(priv->dev, "M9Z5 WR qw[0x%x]=0x%08x\n", a, b);
	} else if (!strcmp(cmd, "dw") && n == 3) {
		writel(b, priv->xrdp + BCM6858_DQM_BASE_OFF + a);
		dev_info(priv->dev, "M9Z5 WR dw[0x%x]=0x%08x\n", a, b);
	} else if (!strcmp(cmd, "bw") && n == 3) {
		void __iomem *tx = bcm6858_bbh_tx_inst(priv,
						       BCM6858_STAGE3_LAN_PORT);

		if (!tx)
			return -ENODEV;
		writel(b, tx + a);
		dev_info(priv->dev, "M9Z5 WR bw[0x%x]=0x%08x\n", a, b);
	} else if (!strcmp(cmd, "mw") && n == 4) {
		if (a > 2)
			return -EINVAL;
		writel(c, bcm6858_rnr_mem_base(priv, 0, a) + b);
		dev_info(priv->dev, "M9Z5 WR m%u[0x%x]=0x%08x\n", a, b, c);
	} else if (!strcmp(cmd, "rw") && n == 4) {
		if (a > 2)
			return -EINVAL;
		writel(c, bcm6858_rnr_reg_base(priv, 0, a) + b);
		dev_info(priv->dev, "M9Z5 WR r%u[0x%x]=0x%08x\n", a, b, c);
	} else if (!strcmp(cmd, "wake") && n == 3) {
		void __iomem *r;

		if (a > 2)
			return -EINVAL;
		r = bcm6858_rnr_reg_base(priv, 0, a);
		v = readl(r + RNR_REG_CPU_WAKEUP);
		writel((v & ~0xfu) | (b & 0xfu), r + RNR_REG_CPU_WAKEUP);
		dev_info(priv->dev,
			 "M9Z5 WR wake c%u task=%u (was 0x%08x -> 0x%08x)\n",
			 a, b, v, readl(r + RNR_REG_CPU_WAKEUP));
	} else if (!strcmp(cmd, "btxrst")) {
		/* m9w33: optional lport selects BBH_TX<lport> (1..3) */
		unsigned int lport = BCM6858_STAGE3_LAN_PORT;
		u32 bits = 0xffffu;
		void __iomem *tx;

		if (n == 2) {
			bits = a;
		} else if (n >= 3) {
			lport = a;
			bits = b;
		}
		if (lport < 1 || lport > 3)
			return -EINVAL;
		tx = bcm6858_bbh_tx_inst(priv, lport);
		if (!tx)
			return -ENODEV;
		v = readl(tx + 0xb0);
		writel(v | bits, tx + 0xb0);
		udelay(50);
		dev_info(priv->dev,
			 "M9Z7 WR btxrst: BBH_TX%u txrstcmd 0x%08x -> 0x%08x (bits=0x%x)\n",
			 lport, v, readl(tx + 0xb0), bits);
	} else if (!strcmp(cmd, "btxrstw")) {
		/* m9w36: exact write to BBH_TX<lport> TXRSTCMD (0xb0) */
		unsigned int lport = BCM6858_STAGE3_LAN_PORT;
		u32 val = a;
		void __iomem *tx;

		if (n == 2) {
			val = a;
		} else if (n >= 3) {
			lport = a;
			val = b;
		}
		if (lport < 1 || lport > 3)
			return -EINVAL;
		tx = bcm6858_bbh_tx_inst(priv, lport);
		if (!tx)
			return -ENODEV;
		v = readl(tx + 0xb0);
		writel(val, tx + 0xb0);
		udelay(50);
		dev_info(priv->dev,
			 "M9W36 WR btxrstw: BBH_TX%u txrstcmd 0x%08x -> 0x%08x (val=0x%x)\n",
			 lport, v, readl(tx + 0xb0), val);
	} else if (!strcmp(cmd, "btx2") && n == 3) {
		/* m9w36: exact write to BBH_TX2 offset a = value b */
		void __iomem *tx = bcm6858_bbh_tx_inst(priv, 2);

		if (!tx)
			return -ENODEV;
		v = readl(tx + a);
		writel(b, tx + a);
		udelay(50);
		dev_info(priv->dev,
			 "M9W36 WR btx2[0x%x]: 0x%08x -> 0x%08x\n",
			 a, v, readl(tx + a));
	} else if (!strcmp(cmd, "btxw") && n == 4) {
		/* m9w36: exact write to BBH_TX<a> offset b = value c */
		unsigned int lport = a;
		void __iomem *tx;

		if (lport < 1 || lport > 3)
			return -EINVAL;
		tx = bcm6858_bbh_tx_inst(priv, lport);
		if (!tx)
			return -ENODEV;
		v = readl(tx + b);
		writel(c, tx + b);
		udelay(50);
		dev_info(priv->dev,
			 "M9W36 WR btxw: BBH_TX%u[0x%x] 0x%08x -> 0x%08x\n",
			 lport, b, v, readl(tx + b));
	} else if (!strcmp(cmd, "c0dump")) {
		void __iomem *r = bcm6858_rnr_reg_base(priv, 0, 0);

		if (!bcm6858_c0_halt(priv, "cmd")) {
			bcm6858_c0_dump(priv, "cmd");
			v = readl(r + RNR_REG_GLOBAL_CTRL);
			writel(v | 1u, r + RNR_REG_GLOBAL_CTRL);
			wmb();
			dev_info(priv->dev,
				 "m9w11[cmd] c0dump re-enabled: GCTRL=%08x\n",
				 readl(r + RNR_REG_GLOBAL_CTRL));
		}
	} else if (!strcmp(cmd, "c0fix1")) {
		bcm6858_c0_fix1(priv, "cmd");
	} else if (!strcmp(cmd, "c0snap")) {
		bcm6858_c0_snapshot(priv, "cmd");
	} else if (!strcmp(cmd, "c0restore")) {
		bcm6858_c0_restore(priv, "cmd");
	} else if (!strcmp(cmd, "fix")) {
		bool ok;

		bcm6858_c0_aux(priv, "pre-fix");
		ok = bcm6858_c0_top1a(priv, "cmd");
		if (!ok)
			ok = bcm6858_c0_top1b(priv, "cmd");
		bcm6858_c0_aux(priv, "post-fix");
		dev_info(priv->dev,
			 "m9w13[cmd] FIX %s (t1a=%u t1b=%u recov=%u frozen=%d)\n",
			 ok ? "RECOVERED" : "FAILED", priv->w13_t1a,
			 priv->w13_t1b, priv->w13_recov,
			 priv->kaw_frozen ? 1 : 0);
	} else if (!strcmp(cmd, "top1a")) {
		bcm6858_c0_top1a(priv, "cmd");
	} else if (!strcmp(cmd, "top1b")) {
		bcm6858_c0_top1b(priv, "cmd");
	} else if (!strcmp(cmd, "en")) {
		void __iomem *r = bcm6858_rnr_reg_base(priv, 0, 0);
		u32 u;
		int i;

		writel(0x01ffe700u, r + RNR_REG_GLOBAL_CTRL);
		wmb();
		udelay(20);
		u = readl(r + RNR_REG_PROFILING_STS);
		for (i = 0; i < 50000; i++) {
			if (u & BIT(13))
				break;
			udelay(1);
			u = readl(r + RNR_REG_PROFILING_STS);
		}
		writel(0x01ffe701u, r + RNR_REG_GLOBAL_CTRL);
		wmb();
		dev_info(priv->dev,
			 "m9w13[cmd] en: EN 0->1 done PROF=%08x IDLE=%u THR=%u wait=%d us\n",
			 u, (u >> 13) & 1u, (u >> 14) & 0xfu, i);
	} else if (!strcmp(cmd, "wake")) {
		void __iomem *r = bcm6858_rnr_reg_base(priv, 0, 0);
		static const unsigned int tasks[] = { 1, 2, 4, 5 };
		u32 u;
		unsigned int i;

		for (i = 0; i < ARRAY_SIZE(tasks); i++) {
			u = readl(r + RNR_REG_CPU_WAKEUP);
			writel((u & ~0xfu) | tasks[i], r + RNR_REG_CPU_WAKEUP);
			wmb();
			udelay(1000);
			dev_info(priv->dev,
				 "m9w13[cmd] wake %u -> WAKE=%08x PROF=%08x PC=%08x\n",
				 tasks[i], readl(r + RNR_REG_CPU_WAKEUP),
				 readl(r + RNR_REG_PROFILING_STS),
				 readl(r + RNR_REG_PC_STS));
		}
	} else if (!strcmp(cmd, "aux")) {
		bcm6858_c0_aux(priv, "cmd");
	} else if (!strcmp(cmd, "stats")) {
		bcm6858_m9w10_stats(priv, "cmd");
	} else if (!strcmp(cmd, "wdump")) {
		bcm6858_m9w10_stats(priv, "wdump");
		bcm6858_m9w10_qm_health(priv, "wdump");
		bcm6858_m9w10_dstm(priv, "wdump");
		bcm6858_m9z5_dump(priv, "wdump");
		bcm6858_btx_dump(priv, "wdump");
	} else if (!strcmp(cmd, "mpa")) {
		bcm6858_m9w26_mpa_dump(priv, "cmd");
	} else {
		return -EINVAL;
	}
	wmb();
	return len;
}

static int bcm6858_rx_state_open(struct inode *inode, struct file *file)
{
	return single_open(file, bcm6858_rx_state_show, inode->i_private);
}

static const struct file_operations bcm6858_rx_state_fops = {
	.owner = THIS_MODULE,
	.open = bcm6858_rx_state_open,
	.read = seq_read,
	.write = bcm6858_rx_state_write,
	.llseek = seq_lseek,
	.release = single_release,
};

/* ------------------------------------------------------------------------- */
/* m9y: minimal LAN1 netdev (RX ring0 consumer + CFE CPU_TX ring sender)      */
/* ------------------------------------------------------------------------- */

static void bcm6858_net_rx_poll_work(struct work_struct *work);

/*
 * m9y: feed ring producer rule (learned the hard way in m9y):
 *   valid buffers = (W - R) mod N; W must never advance to R (would make the
 *   ring look empty to the fw and stall RX permanently).  Only write at W
 *   when (W+1) mod N != R(consumer, fd+12); otherwise hold the buffer and
 *   retry on the next poll.
 */
static void bcm6858_feed_put(struct bcm6858_xrdp *priv, const u8 *b, u16 *fwi,
			     u16 fnum, u64 fbase, u64 r0off, void __iomem *fd)
{
	u64 fslot = fbase - r0off + (u64)(*fwi) * 8;

	writeb(b[0], priv->rdd + fslot + 0);
	writeb(b[1], priv->rdd + fslot + 1);
	writeb(b[2], priv->rdd + fslot + 2);
	writeb(b[3], priv->rdd + fslot + 3);
	writeb(0x00, priv->rdd + fslot + 4);
	writeb(0x00, priv->rdd + fslot + 5);
	writeb(0x01, priv->rdd + fslot + 6);
	writeb(b[4], priv->rdd + fslot + 7);
	wmb();
	*fwi = (u16)((*fwi + 1) % fnum);
	writew(cpu_to_be16(*fwi), fd + 6);
	wmb();
}

static void bcm6858_feed_flush(struct bcm6858_xrdp *priv, u16 *fwi, u16 fnum,
			       u64 fbase, u64 r0off, void __iomem *fd)
{
	while (priv->rx_hold_n) {
		u16 fri = be16_to_cpu(readw(fd + 12));

		if (fri >= fnum)
			break;
		if ((u16)((*fwi + 1) % fnum) == fri)
			break;
		bcm6858_feed_put(priv, priv->rx_hold[0], fwi, fnum, fbase,
				 r0off, fd);
		memmove(&priv->rx_hold[0][0], &priv->rx_hold[1][0],
			(priv->rx_hold_n - 1) * 5);
		priv->rx_hold_n--;
	}
}

/* m9w28: per-netdev private area: back pointer + logical port (1..3). */
struct bcm6858_net_priv {
	struct bcm6858_xrdp *priv;
	u8 lport;
};

static inline struct bcm6858_xrdp *bcm6858_net_priv(struct net_device *ndev)
{
	return ((struct bcm6858_net_priv *)netdev_priv(ndev))->priv;
}

static inline u8 bcm6858_net_lport(struct net_device *ndev)
{
	return ((struct bcm6858_net_priv *)netdev_priv(ndev))->lport;
}

/*
 * m9y: send one Ethernet frame out of LAN1 using the CFE-stock CPU_TX ring
 * (core2 MEM + 0x1380, old 8-slot descriptor ring, BBH_TX1 SRAM PD path).
 * Modeled line-for-line on bcm6858_stage3_send_arp() (m9v, verified 8/8).
 *
 * m9w37: tx_lock is now spin_lock_bh() and every in-lock poll is bounded to
 * a few hundred microseconds (<= ~2 ms per attempt).  Before this, the
 * kworker (ka_work_fn) held a plain spin_lock() across up to ~200 ms of
 * __const_udelay polling, so a same-CPU softirq (arp_solicit ->
 * __dev_queue_xmit -> bcm6858_net_xmit -> spin_lock(&tx_lock)) could spin
 * forever on the same lock and hard-lock the CPU (RCU stall, m9w36).
 * sleepable callers (ka_work_fn, debugfs mp_tx) retry outside the lock with
 * usleep_range(); the net_xmit path (BH/softirq context) makes a single
 * attempt and never sleeps.
 */
static int bcm6858_hw_tx_port(struct bcm6858_xrdp *priv, const u8 *frame,
			      u32 len, const char *tag, bool verbose,
			      unsigned int lport, bool sleepable)
{
	struct device *dev = priv->dev;
	void __iomem *fpm = priv->xrdp + XRDP_OFF_FPM;
	const struct bcm6858_mp_port *mp = bcm6858_mp_port_get(lport);
	void __iomem *tx;
	void __iomem *mem2 = bcm6858_rnr_mem_base(priv, 0, 2);
	void __iomem *ring = mem2 + 0x1380;
	void __iomem *r2 = bcm6858_rnr_reg_base(priv, 0, 2);
	u32 raw = 0, idx = 0, bn = 0, abs0, abs1, w0, w1, flen, dv, poll;
	u32 p0 = 0, ser = 0, first_q;
	u64 paddr;
	u8 *p;
	unsigned int slot = 0, attempt, skips = 0, outer, max_outer;
	int consumed = 0, woken = 0, rc = 0, fpm_tok = 0;

	if (!mp)
		return -EINVAL;
	tx = bcm6858_bbh_tx_inst(priv, mp->bbh_tx_inst);
	first_q = mp->first_q;
	if (!tx || !frame || len < 14 || len > BCM6858_TX_FRAME_MAX)
		return -EINVAL;
	flen = len < 60 ? 60 : len;
	/* m9w37: drop tx_lock between attempts instead of retrying under it.
	 * Only process-context callers (ka_work_fn, debugfs mp_tx) may sleep;
	 * the net_xmit path runs in BH/softirq context and never sleeps. */
	max_outer = sleepable ? 8u : 1u;
	for (outer = 0; outer < max_outer && !consumed; outer++) {
		if (outer)
			usleep_range(1000, 1500);
		woken = 0;
		fpm_tok = 0;
		spin_lock_bh(&priv->tx_lock);
		/* FPM pool4 fallback only when the per-slot DDR buffers are absent */
		if (!priv->tx_buf[0]) {
			if (flen > 256) {
				spin_unlock_bh(&priv->tx_lock);
				return -EINVAL;
			}
			raw = readl(fpm + BCM6858_FPM_POOL4_ALLOC_OFF);
			idx = (raw >> 12) & 0x1ffffu;
			bn = (((raw >> 29) & 1u) << 16) | (idx & 0xffffu);
			if (!(raw & BIT(31))) {
				dev_warn_ratelimited(dev, "m9y TX[%s]: FPM pool4 token invalid raw=0x%08x\n",
						     tag, raw);
				spin_unlock_bh(&priv->tx_lock);
				return -EAGAIN;
			}
			fpm_tok = 1;
		}

		for (attempt = 0; attempt < 8 && !consumed; attempt++) {
			slot = (priv->tx_next_slot + attempt) & 7u;
			if (readb(ring + slot * 16) & 0x80) {
				skips++;
				continue;
			}
			if (fpm_tok) {
				/* m9w9: pool4 token buffer size is 256 B on this board */
				paddr = bcm6858_fpm_phys + (u64)bn * 256ULL;
				if (paddr + flen > bcm6858_fpm_phys + bcm6858_fpm_size) {
					dev_warn_ratelimited(dev,
							     "m9y TX[%s]: token paddr=0x%llx outside pool\n",
							     tag,
							     (unsigned long long)paddr);
					spin_unlock_bh(&priv->tx_lock);
					rc = -EINVAL;
					goto out_free;
				}
				p = phys_to_virt(paddr);
			} else {
				paddr = (u64)priv->tx_buf_pa[slot];
				p = priv->tx_buf[slot];
			}
			memcpy(p, frame, len);
			if (flen > len)
				memset(p + len, 0, flen - len);
			dcache_clean_poc((unsigned long)p, (unsigned long)(p + flen));

			/* m9w12 fix-3 / m9w37: keep at most one TX descriptor in
			 * flight; wait for the DQM queue to drain, bounded to
			 * 0.5 ms so tx_lock is never held long. */
			for (poll = 0; poll < 100; poll++) {
				void __iomem *dq = priv->xrdp + BCM6858_DQM_BASE_OFF;

				if (readl(dq + 0x20) == readl(dq + 0x1c))
					break;
				udelay(5);
			}
			if (poll >= 100)
				ser++;
			p0 = readl(priv->xrdp + BCM6858_DQM_BASE_OFF + 0x1c);

			abs0 = (u32)(paddr & 0x3ffffULL);
			abs1 = (u32)((paddr >> 18) & 0x3fffffULL);
			w0 = BIT(31) | ((first_q & 0x1ffu) << 22) |
			     (abs1 & 0x3fffffu);
			w1 = ((abs0 & 0x3ffffu) << 14) | (flen & 0x3fffu);
			/*
			 * m9z6: write descriptor body FIRST (words 1..3) and the
			 * valid bit (word 0) LAST, mirroring CFE's VALID-last
			 * ordering.  Writing valid first lets core2's egress thread
			 * pick up a half-written descriptor (packet_length /
			 * abs_data not yet landed), which produces zero-length PDs
			 * and wedges BBH_TX1 on some boots.
			 */
			writel(cpu_to_be32(0x14001000u), ring + slot * 16 + 8);
			writel(cpu_to_be32(0x20000000u), ring + slot * 16 + 12);
			writel(cpu_to_be32(w1), ring + slot * 16 + 4);
			wmb();
			writel(cpu_to_be32(w0), ring + slot * 16);
			wmb();
			for (poll = 0; poll < 100; poll++) {
				udelay(5);
				dv = readb(ring + slot * 16);
				if (!(dv & 0x80)) {
					consumed = 1;
					break;
				}
			}
			if (!consumed && !woken) {
				u32 wk = readl(r2 + RNR_REG_CPU_WAKEUP);

				woken = 1;
				writel((wk & ~0xfu) | 3u, r2 + RNR_REG_CPU_WAKEUP);
				wmb();
				for (poll = 0; poll < 100; poll++) {
					udelay(5);
					dv = readb(ring + slot * 16);
					if (!(dv & 0x80)) {
						consumed = 1;
						break;
					}
				}
			}
			/* m9w37: never retry inside the lock */
			if (!consumed)
				break;
		}
		if (consumed) {
			/* m9w12 fix-3: wait until the DQM pop for this frame
			 * happened (bounded to 0.5 ms under the lock) */
			for (poll = 0; poll < 100; poll++) {
				u32 pv = readl(priv->xrdp + BCM6858_DQM_BASE_OFF + 0x20);

				if ((s32)(pv - (p0 + 1u)) >= 0)
					break;
				udelay(5);
			}
			if (poll >= 100)
				ser++;
		}
		spin_unlock_bh(&priv->tx_lock);
	}
	if (consumed)
		priv->tx_next_slot = (slot + 1) & 7u;
	if (verbose || !consumed ||
	    (priv->tx_log < 48u && !(tag[0] == 'k' && consumed))) {
		priv->tx_log++;
		dev_info(dev,
			 "m9y TX[%s] len=%u slot=%u consumed=%d next=%u woken=%d skip=%u att=%u ser=%u j=%lu\n",
			 tag, flen, slot, consumed, priv->tx_next_slot & 7u,
			 woken, skips, attempt, ser, jiffies);
	}
	priv->tx_att_total++;
	if (consumed)
		priv->tx_att_ok++;
	else
		priv->tx_att_fail++;
	priv->tx_att_ser += ser;
	if (!consumed)
		rc = -EIO;
out_free:
	if (fpm_tok) {
		writel(BIT(31) | (((raw >> 29) & 1u) << 29) |
		       ((idx & 0x1ffffu) << 12) | (flen & 0xfffu),
		       fpm + BCM6858_FPM_POOL4_ALLOC_OFF);
		wmb();
	}
	return rc;
}

static int bcm6858_hw_tx(struct bcm6858_xrdp *priv, const u8 *frame, u32 len,
			 const char *tag, bool verbose, bool sleepable)
{
	return bcm6858_hw_tx_port(priv, frame, len, tag, verbose,
				  bcm6858_mp_txlport(), sleepable);
}

/*
 * m9y: consume pending descriptors from CFE ring0 (core1 MEM 0x3000) and
 * recycle their host buffers to the feed ring (core1 MEM 0x0ce0).
 * Feed ring producer pointer lives in feed desc word1 low 16 bits (BE);
 * the fw advances its consumer pointer in word3 bits 16-31 (BE).
 */
static int bcm6858_rx_consume(struct bcm6858_xrdp *priv, bool deliver, int max)
{
	void __iomem *m1 = bcm6858_rnr_mem_base(priv, 0, 1);
	void __iomem *r0d = m1 + BCM6858_RXPROBE_M1_RING0;
	void __iomem *fd = m1 + BCM6858_RXPROBE_M1_FEED;
	u64 r0off = BCM6858_CFE_RDD_PHYS;
	u32 r0w0, r0num, fw0, fnum;
	u64 r0base, fbase;
	u16 r0wi, r0ri, fwi;
	int got = 0;

	if (!priv->rdd)
		return 0;
	r0w0 = be32_to_cpu(readl(r0d + 0));
	fw0 = be32_to_cpu(readl(fd + 0));
	r0num = ((r0w0 >> 16) & 0x7ffu) << 5;
	fnum = ((fw0 >> 16) & 0x7ffu) << 6;
	r0base = be32_to_cpu(readl(r0d + 8)) | ((u64)readb(r0d + 15) << 32);
	fbase = be32_to_cpu(readl(fd + 8)) | ((u64)readb(fd + 15) << 32);
	if (r0num < 16 || fnum < 16 ||
	    r0base < r0off || fbase < r0off ||
	    r0base + (u64)r0num * 16 > r0off + BCM6858_CFE_RDD_SIZE ||
	    fbase + (u64)fnum * 8 > r0off + BCM6858_CFE_RDD_SIZE)
		return -EINVAL;
	r0wi = be16_to_cpu(readw(r0d + 6));
	r0ri = be16_to_cpu(readw(r0d + 12));
	fwi = be16_to_cpu(readw(fd + 6));
	if (r0wi >= r0num || r0ri >= r0num || fwi >= fnum)
		return -EINVAL;
	bcm6858_feed_flush(priv, &fwi, fnum, fbase, r0off, fd);

	while (r0ri != r0wi && got < max) {
		u8 b[16];
		u32 lo, plen, off, vp, lan, dflow;
		u64 ptr;
		int j;

		/* m9w25: never silently drop a freed RX buffer when the hold
		 * queue is full (that leaks a feed slot): retry the flush
		 * first and, if still full, leave this descriptor in ring0
		 * (r0ri unchanged) for the next poll. */
		bcm6858_feed_flush(priv, &fwi, fnum, fbase, r0off, fd);
		if (priv->rx_hold_n >= ARRAY_SIZE(priv->rx_hold)) {
			priv->rx_hold_full++;
			break;
		}
		for (j = 0; j < 16; j++)
			b[j] = readb(priv->rdd + (r0base - r0off) +
				     (u64)r0ri * 16 + j);
		lo = ((u32)b[0] << 24) | ((u32)b[1] << 16) |
		     ((u32)b[2] << 8) | b[3];
		ptr = (u64)lo | ((u64)b[4] << 32);
		plen = ((((u32)b[6] << 8) | b[7]) >> 2) & 0x3fff;
		off = ((u32)(b[10] & 0x1f) << 2) | (b[11] >> 6);
		/* m9w27: RX descriptor port fields for vp demux verification */
		vp = ((u32)b[8] >> 1) & 0x1fu;
		lan = (u32)b[8] >> 7;
		dflow = ((((u32)b[8] << 24) | ((u32)b[9] << 16) |
			  ((u32)b[10] << 8) | b[11]) >> 13) & 0xfffu;
		if ((b[5] & 1) && plen >= 14 &&
		    plen <= BCM6858_RX_BUF_LIMIT &&
		    off + plen <= BCM6858_RX_BUF_LIMIT &&
		    ptr >= r0off &&
		    ptr + BCM6858_RX_BUF_LIMIT <= r0off + BCM6858_CFE_RDD_SIZE) {
			u64 pbase = ptr - r0off + off;

			if (fwi != (u16)(r0ri % fnum) && priv->rx_warns < 16u) {
				priv->rx_warns++;
				dev_warn_ratelimited(priv->dev,
						     "m9y RX feed slot mismatch: fwi=%u ridx=%u expect=%u\n",
						     fwi, r0ri,
						     (unsigned int)(r0ri % fnum));
			}
			if (deliver) {
				struct net_device *tdev = NULL;

				/* m9w28: single ring0 for all LAN ports; the
				 * descriptor vp selects the port netdev
				 * (vp=1->eth0, 2->eth1, 3->eth2). */
				if (vp >= 1u && vp <= 3u &&
				    (lan_ports & BIT(vp)))
					tdev = priv->ndev_by_lport[vp];
				if (tdev) {
					struct sk_buff *skb =
						netdev_alloc_skb_ip_align(tdev,
									  plen);

					priv->rxvp_ok++;
					if (priv->rxvp_logged < 16u) {
						priv->rxvp_logged++;
						dev_info(priv->dev,
							 "m9w28 RXVP[%lu]: b8=%02x b9=%02x b10=%02x b11=%02x vp=%u lan=%u flow=%u plen=%u ridx=%u dev=%s\n",
							 priv->rxvp_logged,
							 b[8], b[9], b[10], b[11],
							 vp, lan, dflow, plen,
							 (unsigned int)r0ri,
							 tdev->name);
					}
					if (skb) {
						u8 *pkt = skb_put(skb, plen);
						u16 ethtype;

						memcpy_fromio(pkt,
							      priv->rdd + pbase,
							      plen);
						ethtype = ((u16)pkt[12] << 8) |
							  pkt[13];
						skb->protocol =
							eth_type_trans(skb,
								       tdev);
						/* m9w29: do not drop PACKET_OTHERHOST
						 * here.  A unicast frame addressed
						 * to the bridge MAC (lowest port
						 * MAC) that arrives on another
						 * port gets pkt_type OTHERHOST
						 * from eth_type_trans(); the
						 * bridge rx_handler reclassifies
						 * it to PACKET_HOST when the
						 * destination equals
						 * br->dev->dev_addr.  Dropping it
						 * in the driver broke every
						 * unicast frame (ICMP replies,
						 * ARP replies, ...) on any port
						 * that does not own the bridge
						 * MAC. */
						tdev->stats.rx_packets++;
						tdev->stats.rx_bytes += plen;
						if (priv->rx_log < 32u) {
							priv->rx_log++;
							dev_info(priv->dev,
								 "m9y RX[%u]: ridx=%u plen=%u type=0x%04x dev=%s\n",
								 priv->rx_log,
								 r0ri, plen,
								 ethtype,
								 tdev->name);
						}
						netif_rx(skb);
					} else {
						tdev->stats.rx_dropped++;
					}
				} else {
					priv->rxvp_drop++;
					if (priv->rxvp_unknown < 16u) {
						priv->rxvp_unknown++;
						dev_info(priv->dev,
							 "m9w28 RXVP drop[%lu]: vp=%u lan=%u b8=%02x plen=%u ridx=%u lan_ports=0x%x\n",
							 priv->rxvp_unknown,
							 vp, lan, b[8], plen,
							 (unsigned int)r0ri,
							 lan_ports);
					}
				}
			}
			/* Recycle the 1728B host buffer slot into the feed ring */
			if (priv->rx_hold_n < ARRAY_SIZE(priv->rx_hold)) {
				memcpy(priv->rx_hold[priv->rx_hold_n],
				       b, 5);
				priv->rx_hold_n++;
			}
			bcm6858_feed_flush(priv, &fwi, fnum, fbase, r0off, fd);
		} else {
			dev_warn_ratelimited(priv->dev,
					     "m9y RX bad desc ridx=%u raw=%02x%02x%02x%02x abs=%u plen=%u ptr=0x%llx off=%u\n",
					     r0ri, b[0], b[1], b[2], b[3],
					     b[5] & 1, plen,
					     (unsigned long long)ptr, off);
			/* count as consumed so the ring cannot stall */
			got++;
		}
		r0ri = (u16)((r0ri + 1) % r0num);
		writew(cpu_to_be16(r0ri), r0d + 12);
		wmb();
		got++;
		r0wi = be16_to_cpu(readw(r0d + 6));
		bcm6858_feed_flush(priv, &fwi, fnum, fbase, r0off, fd);
	}
	priv->rx_drained += (unsigned int)got;
	return got;
}

/* m9w25: true while CFE ring0 still has unconsumed descriptors. */
static bool bcm6858_rx_pending(struct bcm6858_xrdp *priv)
{
	void __iomem *m1 = bcm6858_rnr_mem_base(priv, 0, 1);
	void __iomem *r0d = m1 + BCM6858_RXPROBE_M1_RING0;
	u32 r0w0, r0num;
	u16 r0wi, r0ri;

	if (!priv->rdd)
		return false;
	r0w0 = be32_to_cpu(readl(r0d + 0));
	r0num = ((r0w0 >> 16) & 0x7ffu) << 5;
	r0wi = be16_to_cpu(readw(r0d + 6));
	r0ri = be16_to_cpu(readw(r0d + 12));
	if (r0num < 16 || r0wi >= r0num || r0ri >= r0num)
		return false;
	return r0ri != r0wi;
}

static void bcm6858_net_rx_poll_work(struct work_struct *work)
{
	struct bcm6858_xrdp *priv = container_of(work, struct bcm6858_xrdp,
						 rx_poll_work.work);
	ktime_t deadline;
	unsigned int hf0 = priv->rx_hold_full;
	int total = 0, rounds = 0, n, err = 0;
	bool more = false, hold_stalled;

	if (priv->stopping || !bcm6858_net_running_any(priv))
		return;
	priv->rx_polls++;
	/* m9w25: keep draining in batches (CAP descs per call, BUDGET descs
	 * or POLL_MS per work run) and reschedule at 0 while ring0 is not
	 * empty, instead of a single 64-desc batch every 3 ms. */
	deadline = ktime_add_ms(ktime_get(), BCM6858_RX_POLL_MS);
	do {
		n = bcm6858_rx_consume(priv, true, BCM6858_RX_POLL_CAP);
		if (n < 0) {
			err = n;
			break;
		}
		total += n;
		rounds++;
		more = bcm6858_rx_pending(priv);
	} while (more && total < BCM6858_RX_POLL_BUDGET &&
		 ktime_before(ktime_get(), deadline));
	/* If the loop stopped because rx_hold is full (feed ring full), do not
	 * reschedule immediately or we would spin; wait for the next tick. */
	hold_stalled = priv->rx_hold_full != hf0;
	if (err) {
		priv->rx_errs++;
	} else if (total > 0) {
		priv->rx_events++;
		if (priv->rx_events <= 16u)
			dev_info(priv->dev,
				 "m9y RX poll: %d descs in %d rounds (total=%u events=%u)\n",
				 total, rounds, priv->rx_drained,
				 priv->rx_events);
	}
	if (err || hold_stalled)
		schedule_delayed_work(&priv->rx_poll_work,
				      msecs_to_jiffies(3));
	else if (more)
		schedule_delayed_work(&priv->rx_poll_work, 0);
	else
		schedule_delayed_work(&priv->rx_poll_work,
				      msecs_to_jiffies(3));
}

static int bcm6858_net_open(struct net_device *ndev)
{
	struct bcm6858_xrdp *priv = bcm6858_net_priv(ndev);

	bcm6858_c0_prewarm(priv, "open");
	/* m9w28: carrier follows the real PHY link (set by link_work_fn from
	 * the PHY BMSR state), it is never forced on here. */
	netif_start_queue(ndev);
	schedule_delayed_work(&priv->rx_poll_work, 0);
	schedule_delayed_work(&priv->ka_work, msecs_to_jiffies(200));
	if (priv->mii_bus && priv->phy_present)
		schedule_delayed_work(&priv->link_work, 0);
	dev_info(priv->dev, "m9y netdev %s opened (lport=%u carrier=%d)\n",
		 ndev->name, bcm6858_net_lport(ndev),
		 netif_carrier_ok(ndev) ? 1 : 0);
	return 0;
}

static int bcm6858_net_stop(struct net_device *ndev)
{
	struct bcm6858_xrdp *priv = bcm6858_net_priv(ndev);

	netif_stop_queue(ndev);
	netif_carrier_off(ndev);
	if (!bcm6858_net_running_any(priv)) {
		cancel_delayed_work_sync(&priv->rx_poll_work);
		cancel_delayed_work_sync(&priv->ka_work);
	}
	dev_info(priv->dev, "m9y netdev %s stopped\n", ndev->name);
	return 0;
}

/*
 * m9w8: periodic keepalive TX (60B 0x88b5 broadcast every 200 ms).
 * Hypothesis: the first TX after a long quiet period occasionally gets
 * turned into a 0-byte PD by the TX pipeline (BBH_TX1 SRAMPD=1,
 * SRAMPKT=1, SRAMBYTE=0) and wedges BBH_TX1.  Keep the pipeline busy so
 * it never goes idle.  Consumed frames are silent unless ka_bad grows.
 */
static void bcm6858_ka_work_fn(struct work_struct *work)
{
	struct bcm6858_xrdp *priv = container_of(work, struct bcm6858_xrdp,
						 ka_work.work);
	void __iomem *dqm = priv->xrdp + BCM6858_DQM_BASE_OFF;
	static u8 ka_frame[60] = {
		0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0, 0, 0, 0, 0, 0,
		0x88, 0xb5,
		'M', '9', 'K', 'A',
	};
	u32 push = readl(dqm + 0x1c);
	u32 pop = readl(dqm + 0x20);
	int rc;

	if (priv->stopping || stage3 < 3 || !priv->netdev)
		return;
	if (!bcm6858_net_running_any(priv))
		goto rearm;
	/* m9w10: wedge watchdog.  While wedged DQM push keeps moving (ka frames
	 * keep getting accepted by core2) but DQM pop is frozen. */
	if (!priv->kaw_frozen) {
		if (push != priv->kaw_push && pop == priv->kaw_pop) {
			priv->kaw_stall++;
		} else {
			priv->kaw_stall = 0;
		}
		if (priv->kaw_stall >= 5u) {
			priv->kaw_frozen = true;
			priv->kaw_wedges++;
			dev_err(priv->dev,
				"m9w10 WEDGE: push=%u pop=%u stall=%u\n",
				push, pop, priv->kaw_stall);
			bcm6858_m9w10_stats(priv, "wedge");
			bcm6858_c0_aux(priv, "wedge");
			bcm6858_m9w10_qm_health(priv, "wedge");
			bcm6858_m9w10_dstm(priv, "wedge");
			bcm6858_m9z5_dump(priv, "m9w10");
			bcm6858_btx_dump(priv, "m9w10");
			/* m9w13: no automatic fix; keep the wedge state intact so
			 * the controlled Top1a/Top1b debugfs experiment can run. */
		}
	} else if (pop != priv->kaw_pop) {
		priv->kaw_frozen = false;
		priv->kaw_stall = 0;
		dev_info(priv->dev, "m9w10 UNWEDGE: push=%u pop=%u\n",
			 push, pop);
	}
	priv->kaw_push = push;
	priv->kaw_pop = pop;
	if (priv->kaw_frozen)
		goto rearm;
	memcpy(ka_frame + 6, priv->st3_mac, 6);
	priv->ka_sent++;
	rc = bcm6858_hw_tx(priv, ka_frame, sizeof(ka_frame), "ka", false, true);
	if (rc) {
		priv->ka_bad++;
		if (priv->ka_bad <= 8u)
			dev_info(priv->dev, "m9y KA tx failed rc=%d\n", rc);
	}
rearm:
	if (!priv->stopping)
		schedule_delayed_work(&priv->ka_work, msecs_to_jiffies(200));
}

static netdev_tx_t bcm6858_net_xmit(struct sk_buff *skb, struct net_device *ndev)
{
	struct bcm6858_xrdp *priv = bcm6858_net_priv(ndev);
	unsigned int lport = bcm6858_net_lport(ndev);
	int rc;

	if (skb->len < 14 || skb->len > BCM6858_TX_FRAME_MAX) {
		ndev->stats.tx_dropped++;
		if (priv->tx_drop_log < 8u) {
			priv->tx_drop_log++;
			dev_info(priv->dev,
				 "m9y xmit drop: len=%u (>%u or <14)\n",
				 skb->len, BCM6858_TX_FRAME_MAX);
		}
		dev_kfree_skb_any(skb);
		return NETDEV_TX_OK;
	}
	if (skb_is_nonlinear(skb) && skb_linearize(skb)) {
		ndev->stats.tx_dropped++;
		dev_kfree_skb_any(skb);
		return NETDEV_TX_OK;
	}
	/* m9w28: TX follows the lport of the netdev the skb came from. */
	rc = bcm6858_hw_tx_port(priv, skb->data, skb->len, "skb", false,
				lport, false);
	if (rc) {
		ndev->stats.tx_dropped++;
		if (priv->tx_drop_log < 8u) {
			priv->tx_drop_log++;
			dev_info(priv->dev,
				 "m9y xmit drop: len=%u hw_tx rc=%d\n",
				 skb->len, rc);
		}
	} else {
		ndev->stats.tx_packets++;
		ndev->stats.tx_bytes += skb->len;
	}
	dev_kfree_skb_any(skb);
	return NETDEV_TX_OK;
}

static const struct net_device_ops bcm6858_netdev_ops = {
	.ndo_open = bcm6858_net_open,
	.ndo_stop = bcm6858_net_stop,
	.ndo_start_xmit = bcm6858_net_xmit,
};

static void bcm6858_netdev_free_all(struct bcm6858_xrdp *priv)
{
	unsigned int lp;

	for (lp = 1; lp <= 3; lp++) {
		struct net_device *n = priv->ndev_by_lport[lp];

		if (!n)
			continue;
		priv->ndev_by_lport[lp] = NULL;
		unregister_netdev(n);
		free_netdev(n);
	}
	priv->netdev = NULL;
}

static int bcm6858_netdev_init(struct bcm6858_xrdp *priv)
{
	unsigned int i, have = 0, reg = 0;
	int rc, drained;

	spin_lock_init(&priv->tx_lock);
	priv->tx_next_slot = 4;	/* CFE ring consumer slot at handoff */
	/*
	 * m9w9: CFE-style per-slot DDR payload buffers (8 x 2048) for the
	 * CPU_TX ring, cf. CFE rdd_cpu_tx_ring.c cpu_tx_ring_buf_array[].
	 * Replaces the FPM pool4 token allocation: pool4 buffers on this
	 * board are 256 B (FPM_POOL1_CFG1.FPM_BUF_SIZE=1 -> 256) but the
	 * old code addressed them with a 512 B stride, so every TX wrote
	 * outside its own token into the neighbouring FPM token memory.
	 */
	for (i = 0; i < 8; i++) {
		u8 *b = kmalloc(2048, GFP_KERNEL);

		if (!b)
			break;
		priv->tx_buf[i] = b;
		priv->tx_buf_pa[i] = (u64)virt_to_phys(b);
		have++;
	}
	if (have != 8) {
		unsigned int n = have;

		while (n--)
			kfree(priv->tx_buf[n]);
		memset(priv->tx_buf, 0, sizeof(priv->tx_buf));
		memset(priv->tx_buf_pa, 0, sizeof(priv->tx_buf_pa));
		dev_warn(priv->dev,
			 "m9w9: tx_buf alloc failed (%u/8), using FPM fallback\n",
			 have);
	} else {
		dev_info(priv->dev,
			 "m9w9: tx_buf 8x2048 DDR pa=%llx..%llx (FPM pool4 unused)\n",
			 (unsigned long long)priv->tx_buf_pa[0],
			 (unsigned long long)priv->tx_buf_pa[7]);
	}
	INIT_DELAYED_WORK(&priv->rx_poll_work, bcm6858_net_rx_poll_work);
	INIT_DELAYED_WORK(&priv->ka_work, bcm6858_ka_work_fn);
	/* m9w12 fix-2/fix-3: boot snapshot of core0 context + DS_TM tables
	 * (taken before any TX can happen) and pre-TX health check. */
	bcm6858_c0_snapshot(priv, "boot");
	bcm6858_c0_prewarm(priv, "boot");
	bcm6858_c0_aux(priv, "boot");
	bcm6858_m9w26_mpa_dump(priv, "boot");
	/*
	 * m9w28: one netdev per enabled LAN port (lport 1..3 -> eth0/eth1/
	 * eth2 in registration order); netdev_priv carries {priv, lport}.
	 */
	for (i = 0; i < ARRAY_SIZE(bcm6858_mp_ports); i++) {
		const struct bcm6858_mp_port *mp = &bcm6858_mp_ports[i];
		struct bcm6858_net_priv *np;
		struct net_device *ndev;
		u8 mac[6];

		if (!(lan_ports & BIT(mp->lport_idx)))
			continue;
		ndev = alloc_etherdev(sizeof(struct bcm6858_net_priv));
		if (!ndev) {
			rc = -ENOMEM;
			goto err;
		}
		np = netdev_priv(ndev);
		np->priv = priv;
		np->lport = mp->lport_idx;
		SET_NETDEV_DEV(ndev, priv->dev);
		bcm6858_mp_mac(mac, mp->lport_idx);
		eth_hw_addr_set(ndev, mac);
		ndev->netdev_ops = &bcm6858_netdev_ops;
		ndev->min_mtu = 68;
		ndev->max_mtu = 1500;
		priv->ndev_by_lport[mp->lport_idx] = ndev;
		rc = register_netdev(ndev);
		if (rc) {
			dev_err(priv->dev,
				"m9y register_netdev(lport %u) failed: %d\n",
				mp->lport_idx, rc);
			priv->ndev_by_lport[mp->lport_idx] = NULL;
			free_netdev(ndev);
			goto err;
		}
		if (!priv->netdev) {
			priv->netdev = ndev;
			priv->primary_lport = mp->lport_idx;
		}
		if (priv->mii_bus && !priv->phydev[mp->lport_idx])
			priv->phydev[mp->lport_idx] =
				mdiobus_get_phy(priv->mii_bus, mp->phy_addr);
		dev_info(priv->dev,
			 "m9y netdev registered: %s mac=%pM lport=%u (lan_ports=0x%x)\n",
			 ndev->name, ndev->dev_addr, mp->lport_idx,
			 lan_ports);
		reg++;
	}
	if (!reg) {
		rc = -ENODEV;
		goto err;
	}
	/* Drain any descriptors queued by CFE/early traffic without delivering */
	drained = bcm6858_rx_consume(priv, false, 128);
	dev_info(priv->dev, "m9y RX drain at init: %d pending descs consumed (rc/err=%d)\n",
		 drained, drained < 0 ? drained : 0);
	dev_info(priv->dev,
		 "m9w28: %u netdev(s) registered, primary=%s (lport=%u)\n",
		 reg, priv->netdev->name, priv->primary_lport);
	return 0;
err:
	bcm6858_netdev_free_all(priv);
	return rc;
}

static void bcm6858_stage3(struct bcm6858_xrdp *priv)
{
	static const u32 fpm_cfg_off[3] = { 0x2af0, 0xd30, 0x1670 };
	struct device *dev = priv->dev;
	void __iomem *qm = priv->xrdp + XRDP_OFF_QM;
	void __iomem *dqm = priv->xrdp + BCM6858_DQM_BASE_OFF;
	void __iomem *tx1 = bcm6858_bbh_tx_inst(priv, BCM6858_STAGE3_LAN_PORT);
	const struct bcm6858_ds_layout *lay;
	u32 q_base, rnr_dma_base;
	u32 old_lo, old_hi, old_base, v;
	unsigned int i, qq, c;
	int rc;

	if (!priv->rdd) {
		priv->rdd = devm_ioremap(dev, BCM6858_CFE_RDD_PHYS,
					 BCM6858_CFE_RDD_SIZE);
		dev_info(dev, "Stage3b CFE RDD ioremap: %s\n",
			 priv->rdd ? "ok" : "FAILED");
	}
	dev_info(dev,
		 "Stage3 begin (stage3=1): QM g4/g5 + DS q161 + BBH_TX[1] + XLMAC1 + ARP TX\n");
	rc = bcm6858_fpm_pool_locate(&bcm6858_fpm_phys, &bcm6858_fpm_size);
	if (rc) {
		bcm6858_fpm_phys = 0x38000000ULL;
		bcm6858_fpm_size = 128ULL << 20;
	}
	dev_info(dev,
		 "Stage3 FPM pool: phys=0x%llx size=0x%llx dt_rc=%d\n",
		 (unsigned long long)bcm6858_fpm_phys,
		 (unsigned long long)bcm6858_fpm_size, rc);
	if (!stage3_reloc) {
		bcm6858_fpm_phys = (u64)readl(qm + 0x30) << 8;
		bcm6858_fpm_size = 32ULL << 20;
		dev_info(dev,
			 "Stage3: stage3_reloc=0, using CFE FPM base 0x%llx\n",
			 (unsigned long long)bcm6858_fpm_phys);
	}
	q_base = (u32)(bcm6858_fpm_phys >> 8);
	rnr_dma_base = (u32)(bcm6858_fpm_phys >> 20);

	for (i = 0; i < 3; i++) {
		void __iomem *m = bcm6858_rnr_mem_base(priv, 0, i);
		u32 o = fpm_cfg_off[i];

		dev_info(dev,
			 "Stage3 core%u FPM_GLOBAL_CFG[0x%04x] before: lo=0x%08x hi=0x%08x asr8=%u poolmap=%02x %02x %02x %02x\n",
			 i, o, bcm6858_be32_read(m + o),
			 bcm6858_be32_read(m + o + 4), readb(m + o + 8),
			 readb(m + 0x1370), readb(m + 0x1371),
			 readb(m + 0x1372), readb(m + 0x1373));
	}

	for (i = 0; i < 3; i++) {
		void __iomem *r = bcm6858_rnr_reg_base(priv, 0, i);
		u32 gc = readl(r + RNR_REG_GLOBAL_CTRL);
		u32 pc = readl(r + RNR_REG_PC_STS);

		dev_info(dev, "Stage3 RNR core%u: GLOBAL_CTRL=0x%08x EN=%u PC=0x%08x\n",
			 i, gc, gc & 1u, pc);
	}

	bcm6858_stage3_quad_prepare(priv);
	bcm6858_s2_5_ubus(priv);

	/* FPM base relocation: QM / DQM / RNR CFG_DDR_CFG / BBH_TX 0..7 */
	if (stage3_reloc) {
	old_base = readl(qm + 0x30);
	if (old_base != q_base) {
		writel(q_base, qm + 0x30);
		wmb();
	}
	dev_info(dev, "Stage3 QM.FPM_BASE 0x%08x -> 0x%08x rb=0x%08x\n",
		 old_base, q_base, readl(qm + 0x30));
	v = readl(qm + 0x34);
	if (v && v != q_base) {
		writel(q_base, qm + 0x34);
		wmb();
	}
	dev_info(dev, "Stage3 QM.FPM_COH 0x%08x -> 0x%08x\n", v,
		 readl(qm + 0x34));
	old_base = readl(dqm + 0x10);
	if (old_base != q_base) {
		writel(q_base, dqm + 0x10);
		wmb();
	}
	dev_info(dev, "Stage3 DQM.BUF_BASE 0x%08x -> 0x%08x rb=0x%08x\n",
		 old_base, q_base, readl(dqm + 0x10));

	for (qq = 0; qq < 4; qq++) {
		for (c = 0; c < 4; c++) {
			void __iomem *r = bcm6858_rnr_reg_base(priv, qq, c);
			u32 gctrl = readl(r + RNR_REG_GLOBAL_CTRL);
			u32 old, want;

			/*
			 * m9z7: write every live core, regardless of BPCM
			 * status; only skip clearly dead/absent slots when the
			 * quad is not marked ready either.
			 */
			if (!(gctrl & 1u) && !(bcm6858_quad_ready & BIT(qq)))
				continue;
			old = readl(r + 0x40);
			want = (old & ~0x000fffffu) |
			       (rnr_dma_base & 0xfffffu);

			if (old != want) {
				writel(want, r + 0x40);
				wmb();
				if (readl(r + 0x40) != want) {
					writel(want, r + 0x40);
					wmb();
				}
			}
			if ((qq == 0 && c < 3) || old != want)
				dev_info(dev,
					 "Stage3 RNR CFG_DDR_CFG q%uc%u: 0x%08x -> 0x%08x rb=0x%08x EN=%u mask=0x%x\n",
					 qq, c, old, want, readl(r + 0x40),
					 gctrl & 1u, bcm6858_quad_ready);
		}
	}

	for (i = 0; i < BCM6858_BBH_TX_INST_COUNT; i++) {
		void __iomem *t = bcm6858_bbh_tx_inst(priv, i);

		if (!t) {
			dev_warn(dev, "Stage3 BBH_TX%u unavailable\n", i);
			continue;
		}
		old_lo = readl(t + 0x2c);
		old_hi = readl(t + 0x34);
		if (old_lo != (u32)bcm6858_fpm_phys ||
		    old_hi != (u32)(bcm6858_fpm_phys >> 32)) {
			writel((u32)bcm6858_fpm_phys, t + 0x2c);
			writel((u32)(bcm6858_fpm_phys >> 32), t + 0x34);
			wmb();
		}
		if (i == BCM6858_STAGE3_LAN_PORT || old_lo != (u32)bcm6858_fpm_phys)
		dev_info(dev,
			 "Stage3 BBH_TX%u DDRTM 0x%08x_%08x -> 0x%08x_%08x rb=0x%08x_%08x\n",
			 i, old_hi, old_lo,
			 (u32)(bcm6858_fpm_phys >> 32),
			 (u32)bcm6858_fpm_phys, readl(t + 0x34),
			 readl(t + 0x2c));
	}

	/* Move the runner FPM_GLOBAL_CFG tables (old CFE layout) to the new
	 * base; old fw2 computes its FPM destination buffer from these. */
	for (i = 0; i < 3; i++) {
		void __iomem *m = bcm6858_rnr_mem_base(priv, 0, i);
		u32 o = fpm_cfg_off[i];

		bcm6858_be32_write((u32)bcm6858_fpm_phys, m + o);
		bcm6858_be32_write((u32)(bcm6858_fpm_phys >> 32), m + o + 4);
		writeb(2, m + o + 8);	/* token size 512 >> 8 */
		wmb();
		dev_info(dev,
			 "Stage3 core%u FPM_GLOBAL_CFG[0x%04x] after: lo=0x%08x hi=0x%08x asr8=%u\n",
			 i, o, bcm6858_be32_read(m + o),
			 bcm6858_be32_read(m + o + 4), readb(m + o + 8));
	}
	} else {
		dev_info(dev,
			 "Stage3: stage3_reloc=0, skipping FPM/DDR base relocation\n");
	}

	if (tx1)
		dev_info(dev,
			 "Stage3 BBH_TX1 pre: RNRCFG_1=0x%08x RNRCFG_2=0x%08x DMACFG=0x%08x PDBASE=0x%08x PDSIZE=0x%08x DFIFO=0x%08x DDRCFG=0x%08x BBROUTE=0x%08x\n",
			 readl(tx1 + 0x10), readl(tx1 + 0x18),
			 readl(tx1 + 0x08), readl(tx1 + 0x400),
			 readl(tx1 + 0x450), readl(tx1 + 0x3c),
			 readl(tx1 + 0x0c), readl(tx1 + 0x44));

	lay = bcm6858_stage3_detect(priv);
	if (stage3_tbl) {
		bcm6858_stage3_tables(priv, lay);
		bcm6858_stage3_qm(priv, lay);
	} else {
		dev_info(dev,
			 "Stage3: keeping CFE DS tables and QM runner groups untouched (stage3_tbl=0)\n");
	}

	bcm6858_mp_mac(priv->st3_mac, bcm6858_mp_txlport());
	bcm6858_stage3_lports(priv);
	bcm6858_stage3_tbl_check(priv);

	bcm6858_stage3_ring_dump(priv, "pre-ARP");
	bcm6858_s2_6b_cnt(dev, "Stage3 pre-ARP", qm, BCM6858_STAGE3_Q);
	bcm6858_btx_dump(priv, "pre");
	dev_info(dev, "Stage3 setup done; ARP sender: %d frames every %d ms\n",
		 stage3_arp, stage3_arp_ms);
}

static void bcm6858_stage2(struct bcm6858_xrdp *priv)
{
	struct device *dev = priv->dev;
	struct {
		void __iomem *addr;
		u32 old;
	} saved[8];
	unsigned int nsaved = 0, i, q, j;
	void __iomem *regs, *mem, *inst, *cntxt;
	u32 v, v2, ctrl, gctrl;
	u32 ier_saved = 0;
	int rc, irq = -1;
	bool bpcm_ok = true;

	dev_info(dev, "Stage2 begin (stage2=1: BPCM power / clock / halt / NOP fw / enable)\n");
	if (!priv->procmon) {
		dev_err(dev, "Stage2: PROC_MON unavailable; abort\n");
		return;
	}

	rc = bcm6858_fpm_pool_locate(&bcm6858_fpm_phys, &bcm6858_fpm_size);
	if (rc) {
		bcm6858_fpm_phys = 0x38000000ULL;
		bcm6858_fpm_size = 128ULL << 20;
	}
	dev_info(dev,
		 "Stage2 FPM pool (DT dt_reserved_fpm_pool): phys=0x%llx size=0x%llx dt_rc=%d\n",
		 (unsigned long long)bcm6858_fpm_phys,
		 (unsigned long long)bcm6858_fpm_size, rc);

	/* S2-1a: BPCM power-on any zone that is not in PWR_ON_STATE. */
	for (i = 0; i < ARRAY_SIZE(bcm6858_bpcm_devs); i++) {
		u16 d = bcm6858_bpcm_devs[i];
		u32 cap = 0, zone;
		int z, nz;

		rc = bcm6858_bpcm_xfer(priv, d, BPCM_REG_CAPABILITIES, &cap,
				       false);
		if (rc) {
			dev_err(dev, "Stage2 BPCM caps read dev=0x%03x failed rc=%d\n",
				d, rc);
			bpcm_ok = false;
			continue;
		}
		nz = cap & 0xff;
		if (nz < 1 || nz > 16)
			nz = 1;
		for (z = 0; z < nz; z++) {
			rc = bcm6858_bpcm_xfer(priv, d, BPCM_REG_ZONE(z), &zone,
					       false);
			if (rc) {
				dev_err(dev,
					"Stage2 BPCM zone%u read dev=0x%03x failed rc=%d\n",
					z, d, rc);
				bpcm_ok = false;
				continue;
			}
			if (zone & BPCM_ZONE_PWR_ON_STATE) {
				dev_info(dev,
					 "Stage2 BPCM %s dev=0x%03x zone%u already ON (0x%08x reset_state=%u)\n",
					 bcm6858_bpcm_names[i], d, z, zone,
					 (zone >> 31) & 1u);
				continue;
			}
			dev_info(dev,
				 "Stage2 BPCM %s dev=0x%03x zone%u OFF old=0x%08x -> power-on\n",
				 bcm6858_bpcm_names[i], d, z, zone);
			v = (zone & ~BPCM_ZONE_PWR_DN_REQ) |
			    BPCM_ZONE_DPG_CTL_EN | BPCM_ZONE_PWR_UP_REQ |
			    BPCM_ZONE_MEM_PWR_CTL_EN |
			    BPCM_ZONE_BLK_RESET_ASSERT;
			rc = bcm6858_bpcm_xfer(priv, d, BPCM_REG_ZONE(z), &v,
					       true);
			if (rc) {
				dev_err(dev,
					"Stage2 BPCM zone%u power-on write dev=0x%03x failed rc=%d\n",
					z, d, rc);
				bpcm_ok = false;
				continue;
			}
			for (j = 0; j < 400; j++) {
				rc = bcm6858_bpcm_xfer(priv, d, BPCM_REG_ZONE(z),
						       &zone, false);
				if (!rc && (zone & BPCM_ZONE_PWR_ON_STATE))
					break;
				usleep_range(500, 1000);
			}
			dev_info(dev,
				 "Stage2 BPCM power-on %s dev=0x%03x zone%u -> 0x%08x %s reset_state=%u (rc=%d)\n",
				 bcm6858_bpcm_names[i], d, z, zone,
				 (zone & BPCM_ZONE_PWR_ON_STATE) ? "ON" : "NOT-ON",
				 (zone >> 31) & 1u,
				 rc);
			if (rc || !(zone & BPCM_ZONE_PWR_ON_STATE))
				bpcm_ok = false;
		}
	}

	/* S2-1a2: RC_QUAD0..3 power-on leaves the block in logic reset
	 * (BPCM zone bit31 reset_state=1); accessing RNR_QUAD3+0x570 then
	 * hangs the bus (m9m).  Release via SR_CONTROL toggle exactly like
	 * vendor pmc_xrdp_init(): clear sr bits then set low 8 bits.  Retry
	 * up to 3 times, replaying the power-up/reset cycle between tries,
	 * and log SR_CONTROL/zone0 on every attempt so a cold-boot failure of
	 * a quad can be diagnosed from the console.  A quad whose reset_state
	 * stays set is excluded from all RNR_QUAD accesses.
	 */
	{
		static const u16 quad_devs[4] = { 0x10e, 0x10f, 0x110, 0x111 };
		u32 quad_ready = 0;

		for (i = 0; i < 4; i++) {
			u16 d = quad_devs[i];
			u32 zc = 0, sr0 = 0, sr1 = 0, sr2 = 0;
			unsigned int attempt;
			int rc2;

			rc = bcm6858_bpcm_xfer(priv, d, BPCM_REG_ZONE(0), &zc,
					       false);
			rc |= bcm6858_bpcm_xfer(priv, d,
						BPCM_REG_SR_CONTROL, &sr0,
						false);
			dev_info(dev,
				 "Stage2 QUAD%u pre %s: sr=0x%08x zone0=0x%08x ON=%u reset_state=%u rc=%d\n",
				 i, bcm6858_bpcm_names[i + 2], sr0, zc,
				 (zc >> 26) & 1u, (zc >> 31) & 1u, rc);
			if (rc || !(zc & BPCM_ZONE_PWR_ON_STATE)) {
				dev_info(dev,
					 "Stage2 QUAD%u not powered (zone0=0x%08x rc=%d) -> skip RNR_QUAD%u\n",
					 i, zc, rc, i);
				continue;
			}
			for (attempt = 0;
			     attempt < 3 && (zc & BPCM_ZONE_RESET_STATE);
			     attempt++) {
				u32 w;

				rc = bcm6858_bpcm_xfer(priv, d,
						       BPCM_REG_SR_CONTROL,
						       &sr0, false);
				if (!rc) {
					w = sr0 & ~0xffu;
					rc = bcm6858_bpcm_xfer(priv, d,
							       BPCM_REG_SR_CONTROL,
							       &w, true);
					udelay(100);
				}
				if (!rc) {
					rc = bcm6858_bpcm_xfer(priv, d,
							       BPCM_REG_SR_CONTROL,
							       &sr1, false);
					w = sr1 | 0xffu;
					if (!rc)
						rc = bcm6858_bpcm_xfer(priv, d,
								       BPCM_REG_SR_CONTROL,
								       &w, true);
					udelay(100);
				}
				if (!rc)
					rc = bcm6858_bpcm_xfer(priv, d,
							       BPCM_REG_SR_CONTROL,
							       &sr2, false);
				rc |= bcm6858_bpcm_xfer(priv, d,
							BPCM_REG_ZONE(0), &zc,
							false);
				dev_info(dev,
					 "Stage2 QUAD%u SR_CONTROL toggle try%u: sr0=0x%08x sr_mid=0x%08x sr2=0x%08x zone0=0x%08x ON=%u reset_state=%u rc=%d\n",
					 i, attempt, sr0, sr1, sr2, zc,
					 (zc >> 26) & 1u, (zc >> 31) & 1u, rc);
				if (rc || !(zc & BPCM_ZONE_RESET_STATE))
					break;
				/* Still in reset: replay the power-up sequence. */
				v = (zc & ~BPCM_ZONE_PWR_DN_REQ) |
				    BPCM_ZONE_DPG_CTL_EN |
				    BPCM_ZONE_PWR_UP_REQ |
				    BPCM_ZONE_MEM_PWR_CTL_EN |
				    BPCM_ZONE_BLK_RESET_ASSERT;
				rc2 = bcm6858_bpcm_xfer(priv, d,
							BPCM_REG_ZONE(0), &v,
							true);
				if (rc2) {
					rc = rc2;
					break;
				}
				for (j = 0; j < 400; j++) {
					rc2 = bcm6858_bpcm_xfer(priv, d,
								BPCM_REG_ZONE(0),
								&zc, false);
					if (!rc2 &&
					    (zc & BPCM_ZONE_PWR_ON_STATE))
						break;
					usleep_range(500, 1000);
				}
				dev_info(dev,
					 "Stage2 QUAD%u re-power before retry: zone0=0x%08x ON=%u reset_state=%u rc=%d\n",
					 i, zc, (zc >> 26) & 1u,
					 (zc >> 31) & 1u, rc2);
				if (rc2 || !(zc & BPCM_ZONE_PWR_ON_STATE)) {
					rc = rc2;
					break;
				}
			}
			if (zc & BPCM_ZONE_RESET_STATE)
				dev_err(dev,
					"Stage2 QUAD%u STILL IN RESET after SR_CONTROL retries: zone0=0x%08x sr=0x%08x\n",
					i, zc, sr2);
			if ((zc & BPCM_ZONE_PWR_ON_STATE) &&
			    !(zc & BPCM_ZONE_RESET_STATE))
				quad_ready |= BIT(i);
		}
		bcm6858_quad_ready = quad_ready;
		dev_info(dev,
			 "Stage2 RC_QUAD ready mask=0x%x (quad0 %s quad1 %s quad2 %s quad3 %s)\n",
			 quad_ready,
			 (quad_ready & BIT(0)) ? "OK" : "NOT-READY",
			 (quad_ready & BIT(1)) ? "OK" : "NOT-READY",
			 (quad_ready & BIT(2)) ? "OK" : "NOT-READY",
			 (quad_ready & BIT(3)) ? "OK" : "NOT-READY");
		if (!(quad_ready & BIT(0)))
			bpcm_ok = false;
	}

	/* S2-1b: non-destructive BPCM write path check (SR_CONTROL rewrite). */
	if (bpcm_ok) {
		u32 sr = 0, rb = 0;

		rc = bcm6858_bpcm_xfer(priv, 0x10c, BPCM_REG_SR_CONTROL, &sr,
				       false);
		if (rc) {
			dev_err(dev, "Stage2 BPCM SR read failed rc=%d\n", rc);
			bpcm_ok = false;
		} else {
			u32 wr = sr;

			rc = bcm6858_bpcm_xfer(priv, 0x10c, BPCM_REG_SR_CONTROL,
					       &wr, true);
			if (!rc)
				rc = bcm6858_bpcm_xfer(priv, 0x10c,
						       BPCM_REG_SR_CONTROL, &rb,
						       false);
			dev_info(dev,
				 "Stage2 BPCM write-test dev=0x10c SR_CONTROL sr=0x%08x rb=0x%08x rc=%d\n",
				 sr, rb, rc);
			if (rc || rb != sr)
				bpcm_ok = false;
		}
	}
	if (!bpcm_ok) {
		dev_err(dev, "Stage2: BPCM access/power not confirmed; stopping before clock/RNR writes\n");
		return;
	}

	/* S2-1c: clock gate writes (stock bypass settings), saved for restore. */
	{
		void __iomem *gates[4];
		static const char * const gname[4] = {
			"BBH_TX+0xb8", "BBH_RX+0x78", "QM+0x500", "DSPTCHR+0x0c",
		};

		gates[0] = priv->bbh_tx + 0xb8;
		gates[1] = priv->bbh_rx + 0x78;
		gates[2] = priv->xrdp + XRDP_OFF_QM + 0x500;
		gates[3] = priv->xrdp + XRDP_OFF_DSPTCHR + 0x0c;
		for (i = 0; i < 4; i++) {
			u32 old = readl(gates[i]);
			u32 nv = (old & ~0x0000ff01u) | 0x0000c801u;

			saved[nsaved].addr = gates[i];
			saved[nsaved].old = old;
			nsaved++;
			if (nv != old) {
				writel(nv, gates[i]);
				dev_info(dev,
					 "Stage2 CLKGATE %s old=0x%08x new=0x%08x rb=0x%08x\n",
					 gname[i], old, nv, readl(gates[i]));
			} else {
				dev_info(dev,
					 "Stage2 CLKGATE %s already 0x%08x\n",
					 gname[i], old);
			}
		}
		for (q = 0; q < 4; q++) {
			void __iomem *p = priv->xrdp + XRDP_OFF_RNR_QUAD_REGS +
					   q * RNR_QUAD_STRIDE + RNR_QUAD_POWRSAVE;
			u32 old, nv;

			if (!(bcm6858_quad_ready & BIT(q))) {
				dev_info(dev,
					 "Stage2 RNR_QUAD%u+0x570 skipped (not ready mask=0x%x)\n",
					 q, bcm6858_quad_ready);
				continue;
			}
			old = readl(p);
			nv = (old & ~0x00000fffu) | 0x000000c8u;
			saved[nsaved].addr = p;
			saved[nsaved].old = old;
			nsaved++;
			writel(nv, p);
			dev_info(dev,
				 "Stage2 RNR_QUAD%u+0x570 old=0x%08x new=0x%08x rb=0x%08x\n",
				 q, old, nv, readl(p));
		}
	}

	/* S2-5: UBUS_SLV/UBUS_MSTR + RQ0..3 master ports + host ITR self-test. */
	bcm6858_s2_5_ubus(priv);
	{
		struct platform_device *pdev = to_platform_device(dev);
		void __iomem *u = priv->xrdp + XRDP_OFF_UBUS_SLV;

		irq = platform_get_irq_optional(pdev, 0);
		if (irq > 0) {
			rc = request_irq(irq, bcm6858_s2_irq, 0,
					 "bcm6858_xrdp_s2", priv);
			dev_info(dev, "Stage2 S2-5 request_irq(%d) rc=%d\n",
				 irq, rc);
			if (!rc) {
				atomic_set(&bcm6858_s2_irq_count, 0);
				ier_saved = readl(u + 0x88);
				writel(0, u + 0x8c);
				writel(0xffffffffu, u + 0x80);
				writel(ier_saved | 1u, u + 0x88);
				wmb();
				dev_info(dev,
					 "Stage2 S2-5 host ITR before: ISR=0x%08x ISM=0x%08x IER 0x%08x->0x%08x ITR=0x%08x\n",
					 readl(u + 0x80), readl(u + 0x84),
					 ier_saved, readl(u + 0x88),
					 readl(u + 0x8c));
				writel(1u, u + 0x8c);
				wmb();
				udelay(200);
				dev_info(dev,
					 "Stage2 S2-5 host ITR=1: ISR=0x%08x ISM=0x%08x IER=0x%08x ITR=0x%08x irq_count=%d\n",
					 readl(u + 0x80), readl(u + 0x84),
					 readl(u + 0x88), readl(u + 0x8c),
					 atomic_read(&bcm6858_s2_irq_count));
				writel(0, u + 0x8c);
				writel(0xffffffffu, u + 0x80);
				wmb();
				udelay(200);
				dev_info(dev,
					 "Stage2 S2-5 host ITR clear: ISR=0x%08x ITR=0x%08x irq_count=%d\n",
					 readl(u + 0x80), readl(u + 0x8c),
					 atomic_read(&bcm6858_s2_irq_count));
			}
		} else {
			dev_warn(dev, "Stage2 S2-5: no IRQ (%d), skip host ITR test\n",
				 irq);
		}
	}

	/* S2-2a: stop Core0 (clear GLOBAL_CTRL.EN) and verify it stuck. */
	regs = bcm6858_rnr_reg_base(priv, 0, 0);
	mem = bcm6858_rnr_mem_base(priv, 0, 0);
	inst = mem + RNR_INST_OFFSET;
	cntxt = mem + RNR_CNTXT_OFFSET;

	gctrl = readl(regs + RNR_REG_GLOBAL_CTRL);
	dev_info(dev,
		 "Stage2 Core0 GLOBAL_CTRL before=0x%08x EN=%u MICRO_SEC_VAL=0x%x\n",
		 gctrl, gctrl & 1u, (gctrl >> 8) & 0x3ffu);
	if (gctrl & 1u) {
		writel(gctrl & ~1u, regs + RNR_REG_GLOBAL_CTRL);
		wmb();
		udelay(100);
	}
	gctrl = readl(regs + RNR_REG_GLOBAL_CTRL);
	dev_info(dev, "Stage2 Core0 GLOBAL_CTRL after clear-EN=0x%08x EN=%u\n",
		 gctrl, gctrl & 1u);
	if (gctrl & 1u) {
		dev_err(dev, "Stage2: GLOBAL_CTRL.EN did not clear (gated by XPU/BPCM?) -> stop\n");
		goto restore_gates;
	}
	v = readl(regs + RNR_REG_PROFILING_STS);
	for (j = 0; j < 10000; j++) {
		if (v & BIT(13))
			break;
		udelay(1);
		v = readl(regs + RNR_REG_PROFILING_STS);
	}
	dev_info(dev,
		 "Stage2 Core0 halted: PROFILING_STS=0x%08x IDLE=%u PC_STS=0x%08x (waited %u us)\n",
		 v, (v >> 13) & 1u, readl(regs + RNR_REG_PC_STS), j);

	/* Read real memory contents while halted (EN=1 reads are pseudo-data). */
	bcm6858_dump_be_words(dev, "Stage2 HALTED MEM[0x000..0x01c]", mem, 0x000);
	bcm6858_dump_be_words(dev, "Stage2 HALTED INST[0x000..0x01c]", inst, 0x000);
	bcm6858_dump_be_words(dev, "Stage2 HALTED INST[0x7fe0..0x7ffc]", inst,
			      0x7fe0);
	bcm6858_dump_be_words(dev, "Stage2 HALTED CNTXT t0 ", cntxt, 0x000);
	bcm6858_dump_be_words(dev, "Stage2 HALTED CNTXT t13", cntxt, 13 * 0x80);
	bcm6858_dump_be_words(dev, "Stage2 HALTED CNTXT t14", cntxt, 14 * 0x80);

	/* S2-2b: clear MEM 0x4000 and CNTXT 0x800 (skip context hole words). */
	for (i = 0; i < RNR_MEM_SIZE / 4; i++)
		writel_relaxed(0, mem + i * 4);
	for (i = 0; i < RNR_CNTXT_SIZE / 4; i++) {
		if ((i & 3) == 3)
			continue;
		writel_relaxed(0, cntxt + i * 4);
	}
	wmb();

	/* S2-2c: fill INST (8192 words) with NOP (BE32 logical 0xFC000000). */
	for (i = 0; i < RNR_INST_WORDS; i++)
		bcm6858_be32_write(RNR_NOP_OPCODE, inst + i * 4);
	wmb();
	v = bcm6858_be32_read(inst);
	v2 = bcm6858_be32_read(inst + (RNR_INST_WORDS - 1) * 4);
	dev_info(dev,
		 "Stage2 NOP load: INST[0]=0x%08x INST[8191]=0x%08x (expect 0x%08x) MEM[0]=0x%08x CNTXT[0]=0x%08x\n",
		 v, v2, RNR_NOP_OPCODE, bcm6858_be32_read(mem),
		 bcm6858_be32_read(cntxt));
	if (v != RNR_NOP_OPCODE || v2 != RNR_NOP_OPCODE)
		dev_warn(dev, "Stage2: NOP readback mismatch; check endianness/gating\n");

	/* S2-2d: enable Core0 (RMW GLOBAL_CTRL.EN, keep MICRO_SEC_VAL). */
	ctrl = readl(regs + RNR_REG_GLOBAL_CTRL);
	dev_info(dev, "Stage2 enabling Core0 GLOBAL_CTRL 0x%08x -> 0x%08x\n",
		 ctrl, ctrl | 1u);
	writel(ctrl | 1u, regs + RNR_REG_GLOBAL_CTRL);
	wmb();
	udelay(100);
	v = readl(regs + RNR_REG_GLOBAL_CTRL);
	dev_info(dev, "Stage2 RUN t=100us GLOBAL_CTRL=0x%08x EN=%u\n", v, v & 1u);
	if (!(v & 1u)) {
		dev_err(dev, "Stage2: GLOBAL_CTRL.EN did not set -> stop\n");
		goto restore_gates;
	}
	{
		static const unsigned int waits_us[] = { 0, 1000, 10000, 50000 };

		for (i = 0; i < ARRAY_SIZE(waits_us); i++) {
			u32 g, pcs, prof;

			if (waits_us[i])
				udelay(waits_us[i]);
			g = readl(regs + RNR_REG_GLOBAL_CTRL);
			pcs = readl(regs + RNR_REG_PC_STS);
			prof = readl(regs + RNR_REG_PROFILING_STS);
			dev_info(dev,
				 "Stage2 RUN +%uus GLOBAL_CTRL=0x%08x EN=%u PC_STS=0x%08x PC=0x%x PCRET=0x%x PROF=0x%08x IDLE=%u THR=%u ACT=%u\n",
				 waits_us[i], g, g & 1u, pcs, pcs & 0x1fffu,
				 (pcs >> 16) & 0x1fffu, prof, (prof >> 13) & 1u,
				 (prof >> 14) & 0xfu, (prof >> 18) & 1u);
		}
	}

	/* S2-3 (optional, stage2 >= 2): replace the NOP firmware with the
	 * minimal probe microcode. It is expected to write
	 * RNR_MEM[0x100]=0x5a5a1234, [0x104]=0x0000beef, [0x108]=1, then
	 * trigger UBUS_SLV.ITR bit 0 and spin at word 23 (0x017).
	 */
	if (stage2 >= 2) {
		static const unsigned int s3_waits_us[] = {
			0, 1000, 10000, 50000
		};

		ctrl = readl(regs + RNR_REG_GLOBAL_CTRL);
		writel(ctrl & ~1u, regs + RNR_REG_GLOBAL_CTRL);
		wmb();
		udelay(100);
		dev_info(dev,
			 "Stage2 S2-3 HALT(before load) GLOBAL_CTRL=0x%08x EN=%u\n",
			 readl(regs + RNR_REG_GLOBAL_CTRL),
			 readl(regs + RNR_REG_GLOBAL_CTRL) & 1u);

		for (i = 0; i < BCM6858_RNR_PROBE_FW_WORD_COUNT; i++)
			bcm6858_be32_write(bcm6858_rnr_probe_fw[i],
					   inst + i * 4);
		wmb();
		dev_info(dev,
			 "Stage2 S2-3 load: INST[0]=0x%08x INST[6]=0x%08x INST[37]=0x%08x (expect 06800006/b0c5a5ac/06800025)\n",
			 bcm6858_be32_read(inst),
			 bcm6858_be32_read(inst + 6 * 4),
			 bcm6858_be32_read(inst + 37 * 4));

		ctrl = readl(regs + RNR_REG_GLOBAL_CTRL);
		dev_info(dev,
			 "Stage2 S2-3 enabling Core0 GLOBAL_CTRL 0x%08x -> 0x%08x\n",
			 ctrl, ctrl | 1u);
		writel(ctrl | 1u, regs + RNR_REG_GLOBAL_CTRL);
		wmb();
		udelay(100);
		dev_info(dev,
			 "Stage2 S2-3 RUN t=100us GLOBAL_CTRL=0x%08x EN=%u\n",
			 readl(regs + RNR_REG_GLOBAL_CTRL),
			 readl(regs + RNR_REG_GLOBAL_CTRL) & 1u);

		for (i = 0; i < ARRAY_SIZE(s3_waits_us); i++) {
			u32 g, pcs, prof;

			if (s3_waits_us[i])
				udelay(s3_waits_us[i]);
			g = readl(regs + RNR_REG_GLOBAL_CTRL);
			pcs = readl(regs + RNR_REG_PC_STS);
			prof = readl(regs + RNR_REG_PROFILING_STS);
			dev_info(dev,
				 "Stage2 S2-3 RUN +%uus GLOBAL_CTRL=0x%08x EN=%u PC_STS=0x%08x PC=0x%x PCRET=0x%x PROF=0x%08x IDLE=%u THR=%u ACT=%u\n",
				 s3_waits_us[i], g, g & 1u, pcs, pcs & 0x1fffu,
				 (pcs >> 16) & 0x1fffu, prof, (prof >> 13) & 1u,
				 (prof >> 14) & 0xfu, (prof >> 18) & 1u);
		}

		ctrl = readl(regs + RNR_REG_GLOBAL_CTRL);
		writel(ctrl & ~1u, regs + RNR_REG_GLOBAL_CTRL);
		wmb();
		udelay(100);
		dev_info(dev,
			 "Stage2 S2-3 HALT(end) GLOBAL_CTRL=0x%08x EN=%u PC_STS=0x%08x PROF=0x%08x\n",
			 readl(regs + RNR_REG_GLOBAL_CTRL),
			 readl(regs + RNR_REG_GLOBAL_CTRL) & 1u,
			 readl(regs + RNR_REG_PC_STS),
			 readl(regs + RNR_REG_PROFILING_STS));
		bcm6858_dump_be_words(dev,
				      "Stage2 S2-3 MEM[0x100..0x11c] (expect 5a5a1234 0000beef 00000001)",
				      mem, 0x100);
		bcm6858_ubus_dump(priv);
		dev_info(dev,
			 "Stage2 S2-5 after probe dma_wr ITR: ISR=0x%08x IER=0x%08x ITR=0x%08x irq_count=%d\n",
			 readl(priv->xrdp + XRDP_OFF_UBUS_SLV + 0x80),
			 readl(priv->xrdp + XRDP_OFF_UBUS_SLV + 0x88),
			 readl(priv->xrdp + XRDP_OFF_UBUS_SLV + 0x8c),
			 atomic_read(&bcm6858_s2_irq_count));

		/* S2-4: Runner wake mechanism (inferred from the 6856 host-bridge
		 * firmware contract): each thread's RNR_CNTXT context has r16 at
		 * thread*0x80 + 0x20 holding (entry_byte_PC << 16) | low16, and
		 * the CPU is invoked by writing RNR_REGS.CFG_CPU_WAKEUP (0x04)
		 * with the thread number in THREAD_NUM[3:0].  The probe entry is
		 * the boot word 6 (byte PC 0x18) reached through the word-0 jmp.
		 * Try thread 1 (=1) then thread 0 (=0); both contexts point at
		 * the same probe entry, and the probe writes MEM[0x100] first so
		 * any execution is directly observable.
		 */
		{
			static const unsigned int s4_threads[] = { 1, 0 };
			static const unsigned int s4_waits_us[] = {
				0, 1000, 10000, 50000
			};
			const u32 entry16 = (6u << 2) << 16; /* byte PC 0x18 */

			/* Re-load the S2-6a host-bridge closed-loop fw. */
			for (i = 0; i < BCM6858_RNR_HB_FW_WORD_COUNT; i++)
				bcm6858_be32_write(bcm6858_rnr_hb_fw[i],
						   inst + i * 4);
			/* Thread 0 and thread 1 context r16 -> entry bytePC 0x18.
			 * 6858 CNTXT has holes; R16 is at +0x28 (t1: +0xa8).
			 * Also keep the legacy +0x20 write for reference.
			 */
			bcm6858_be32_write(entry16, cntxt + 0 * 0x80 + 0x20);
			bcm6858_be32_write(entry16, cntxt + 1 * 0x80 + 0x20);
			bcm6858_be32_write(entry16, cntxt + 0 * 0x80 + 0x28);
			bcm6858_be32_write(entry16, cntxt + 1 * 0x80 + 0x28);
			for (i = 0x100; i <= 0x15c; i += 4)
				bcm6858_be32_write(0, mem + i);
			for (i = 0x160; i <= 0x18c; i += 4)
				bcm6858_be32_write(0, mem + i);
			/* m9q: save BBH debug-select defaults and stage the values
			 * the extended hb fw will dma_wr into BBH_RX0/BBH_TX0.
			 */
			bcm6858_s2_6b_rxdbg_def = readl(priv->bbh_rx + BCM6858_BBH_RX_DBGSEL_OFF);
			bcm6858_s2_6b_txdbg_def = readl(priv->bbh_tx + BCM6858_BBH_TX_DBGSEL_OFF);
			bcm6858_s2_6b_rxdbg_wr = (bcm6858_s2_6b_rxdbg_def & ~0xfu) |
						 ((bcm6858_s2_6b_rxdbg_def ^ 0x5u) & 0xfu);
			bcm6858_s2_6b_txdbg_wr = (bcm6858_s2_6b_txdbg_def & ~0x1fu) |
						 ((bcm6858_s2_6b_txdbg_def ^ 0x15u) & 0x1fu);
			for (i = BCM6858_RNR_INJ_OFF_START; i <= 0x1bc; i += 4)
				bcm6858_be32_write(0, mem + i);
			bcm6858_be32_write(bcm6858_s2_6b_rxdbg_wr,
					   mem + BCM6858_RNR_INJ_OFF_D1);
			bcm6858_be32_write(bcm6858_s2_6b_txdbg_wr,
					   mem + BCM6858_RNR_INJ_OFF_D2);
			dev_info(dev,
				 "Stage2 S2-4 RNR-INJ stage: RXDBGSEL default=0x%08x wr=0x%08x | BBH_TX.DBGSEL default=0x%08x wr=0x%08x\n",
				 bcm6858_s2_6b_rxdbg_def, bcm6858_s2_6b_rxdbg_wr,
				 bcm6858_s2_6b_txdbg_def, bcm6858_s2_6b_txdbg_wr);
			/* Stage host data for the closed loop. */
			bcm6858_be32_write(0x11223344u, mem + HB_OFF_A);
			bcm6858_be32_write(0x55667788u, mem + HB_OFF_B);
			bcm6858_be32_write(0x40u, mem + HB_OFF_LEN);
			bcm6858_be32_write(0x1234u, mem + HB_OFF_BN);
			wmb();
			dev_info(dev,
				 "Stage2 S2-4 CNTXT[0] +0x20=0x%08x +0x28=0x%08x | CNTXT[1] +0x20=0x%08x +0x28=0x%08x (entry bytePC 0x18)\n",
				 bcm6858_be32_read(cntxt + 0x20),
				 bcm6858_be32_read(cntxt + 0x28),
				 bcm6858_be32_read(cntxt + 0x80 + 0x20),
				 bcm6858_be32_read(cntxt + 0x80 + 0x28));
			ctrl = readl(regs + RNR_REG_GLOBAL_CTRL);
			dev_info(dev,
				 "Stage2 S2-4 enable Core0 GLOBAL_CTRL 0x%08x -> 0x%08x\n",
				 ctrl, ctrl | 1u);
			writel(ctrl | 1u, regs + RNR_REG_GLOBAL_CTRL);
			wmb();
			udelay(100);
			if (irq > 0) {
				void __iomem *u = priv->xrdp + XRDP_OFF_UBUS_SLV;

				writel(0, u + 0x8c);
				writel(0xffffffffu, u + 0x80);
				/* Keep bit0/bit1 masked while the probe runs so
				 * ISR latches raw bits without the handler
				 * clearing them mid-flight; unmask after.
				 */
				writel(ier_saved & ~3u, u + 0x88);
				wmb();
				atomic_set(&bcm6858_s2_irq_count, 0);
			}

			for (q = 0; q < ARRAY_SIZE(s4_threads); q++) {
				u32 wk_thr = s4_threads[q];

				dev_info(dev,
					 "Stage2 S2-4 try wake thread%u: WAKE(before)=0x%08x INTC=0x%08x INTM=0x%08x GEN=0x%08x\n",
					 wk_thr, readl(regs + RNR_REG_CPU_WAKEUP),
					 readl(regs + RNR_REG_INT_CTRL),
					 readl(regs + RNR_REG_INT_MASK),
					 readl(regs + RNR_REG_GEN_CFG));
				writel(wk_thr & 0xfu, regs + RNR_REG_CPU_WAKEUP);
				wmb();
				udelay(100);
				dev_info(dev,
					 "Stage2 S2-4 wake thread%u wrote 0x%x -> WAKE=0x%08x\n",
					 wk_thr, wk_thr & 0xfu,
					 readl(regs + RNR_REG_CPU_WAKEUP));
				for (j = 0; j < ARRAY_SIZE(s4_waits_us); j++) {
					u32 pcs, prof, flag0;

					if (s4_waits_us[j])
						udelay(s4_waits_us[j]);
					pcs = readl(regs + RNR_REG_PC_STS);
					prof = readl(regs + RNR_REG_PROFILING_STS);
					flag0 = bcm6858_be32_read(mem + 0x100);
					dev_info(dev,
						 "Stage2 S2-4 wake thr%u +%uus WAKE=0x%08x PC_STS=0x%08x PC=0x%x PROF=0x%08x IDLE=%u THR=%u ACT=%u MEM[0x100]=0x%08x\n",
						 wk_thr, s4_waits_us[j],
						 readl(regs + RNR_REG_CPU_WAKEUP),
						 pcs, pcs & 0x1fffu, prof,
						 (prof >> 13) & 1u,
						 (prof >> 14) & 0xfu,
						 (prof >> 18) & 1u, flag0);
				}
				if (bcm6858_be32_read(mem + 0x100) == 0x5a5a1234u) {
					dev_info(dev,
						 "Stage2 S2-4 SUCCESS: probe executed via wake thread%u\n",
						 wk_thr);
					udelay(2000);
					bcm6858_s2_6_verify(dev, mem);
					udelay(500);
					dev_info(dev,
						 "Stage2 S2-5 after hb probe (IER masked): ISR=0x%08x ISM=0x%08x IER=0x%08x ITR=0x%08x irq_count=%d\n",
						 readl(priv->xrdp + XRDP_OFF_UBUS_SLV + 0x80),
						 readl(priv->xrdp + XRDP_OFF_UBUS_SLV + 0x84),
						 readl(priv->xrdp + XRDP_OFF_UBUS_SLV + 0x88),
						 readl(priv->xrdp + XRDP_OFF_UBUS_SLV + 0x8c),
						 atomic_read(&bcm6858_s2_irq_count));
					if (irq > 0) {
						void __iomem *u =
							priv->xrdp + XRDP_OFF_UBUS_SLV;

						writel(ier_saved | 3u, u + 0x88);
						wmb();
						udelay(500);
						dev_info(dev,
							 "Stage2 S2-5 after hb probe (IER unmasked): ISR=0x%08x ISM=0x%08x IER=0x%08x ITR=0x%08x irq_count=%d\n",
							 readl(u + 0x80), readl(u + 0x84),
							 readl(u + 0x88), readl(u + 0x8c),
							 atomic_read(&bcm6858_s2_irq_count));
						writel(0, u + 0x8c);
						writel(0xffffffffu, u + 0x80);
						wmb();
						udelay(100);
						dev_info(dev,
							 "Stage2 S2-5 after ITR/ISR clear: ISR=0x%08x ITR=0x%08x irq_count=%d\n",
							 readl(u + 0x80), readl(u + 0x8c),
							 atomic_read(&bcm6858_s2_irq_count));
					}
					break;
				}
			}
			bcm6858_dump_be_words(dev,
					      "Stage2 S2-4 MEM[0x100..0x11c]",
					      mem, 0x100);
			bcm6858_dump_be_words(dev,
					      "Stage2 S2-4 MEM[0x170..0x18c] (dma_rd results)",
					      mem, 0x170);
			bcm6858_ubus_dump(priv);
		}
	}

	/* S2-6b: CFE baseline, FPM base relocation to DT reserved pool and a
	 * single QM CPU-TX (q257) doorbell injection probe. */
	bcm6858_s2_6b(priv, irq, ier_saved);

	/* Roll back to a defined state: halt Core0, NOP firmware stays resident. */
	ctrl = readl(regs + RNR_REG_GLOBAL_CTRL);
	writel(ctrl & ~1u, regs + RNR_REG_GLOBAL_CTRL);
	wmb();
	udelay(100);
	v = readl(regs + RNR_REG_GLOBAL_CTRL);
	dev_info(dev,
		 "Stage2 HALT(end) GLOBAL_CTRL=0x%08x EN=%u PC_STS=0x%08x PROF=0x%08x\n",
		 v, v & 1u, readl(regs + RNR_REG_PC_STS),
		 readl(regs + RNR_REG_PROFILING_STS));

restore_gates:
	if (irq > 0) {
		void __iomem *u = priv->xrdp + XRDP_OFF_UBUS_SLV;

		writel(ier_saved, u + 0x88);
		writel(0xffffffffu, u + 0x80);
		wmb();
		free_irq(irq, priv);
		dev_info(dev, "Stage2 S2-5 IRQ cleanup: IER=0x%08x ISR=0x%08x\n",
			 readl(u + 0x88), readl(u + 0x80));
	}
	for (i = 0; i < nsaved; i++) {
		writel(saved[i].old, saved[i].addr);
		dev_info(dev, "Stage2 CLKGATE restore[%u] -> 0x%08x rb=0x%08x\n",
			 i, saved[i].old, readl(saved[i].addr));
	}
	dev_info(dev, "Stage2 end\n");
}

/* ------------------------------------------------------------------------- */
/* Probe / remove                                                             */
/* ------------------------------------------------------------------------- */

static void bcm6858_log_irq(struct bcm6858_xrdp *priv)
{
	struct platform_device *pdev = to_platform_device(priv->dev);
	struct device_node *np = priv->dev->of_node;
	u32 spi = 0;
	int irq, ret;

	irq = platform_get_irq_optional(pdev, 0);
	ret = of_property_read_u32_index(np, "interrupts", 1, &spi);
	if (ret)
		dev_info(priv->dev,
			 "IRQ0: platform_get_irq_optional=%d, DT interrupts missing (not enabled)\n",
			 irq);
	else
		dev_info(priv->dev,
			 "IRQ0: platform_get_irq_optional=%d, DT GIC_SPI %u (printed only, not requested/enabled)\n",
			 irq, spi);
}

static int bcm6858_xrdp_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct bcm6858_xrdp *priv;
	int ret;

	priv = devm_kzalloc(dev, sizeof(*priv), GFP_KERNEL);
	if (!priv)
		return -ENOMEM;

	priv->dev = dev;
	priv->last_link[0] = priv->last_link[1] = -1;
	priv->last_link[2] = priv->last_link[3] = -1;
	/* m9w28: normalize the LAN port mask (bit1..bit3, default 0xe) */
	lan_ports = (int)bcm6858_mp_mask();
	mutex_init(&priv->mdio_lock);
	platform_set_drvdata(pdev, priv);

	priv->xrdp = bcm6858_map_res(pdev, "xrdp", true);
	if (IS_ERR(priv->xrdp))
		return PTR_ERR(priv->xrdp);
	priv->bbh_tx = bcm6858_map_res(pdev, "bbh-tx", true);
	if (IS_ERR(priv->bbh_tx))
		return PTR_ERR(priv->bbh_tx);
	priv->bbh_tx_all = devm_ioremap(dev, BCM6858_BBH_TX_BASE_PHYS,
					0x20000);
	priv->bbh_rx = bcm6858_map_res(pdev, "bbh-rx", true);
	if (IS_ERR(priv->bbh_rx))
		return PTR_ERR(priv->bbh_rx);
	priv->lport = bcm6858_map_res(pdev, "lport", true);
	if (IS_ERR(priv->lport))
		return PTR_ERR(priv->lport);
	priv->lport_mdio = bcm6858_map_res(pdev, "lport-mdio", true);
	if (IS_ERR(priv->lport_mdio))
		return PTR_ERR(priv->lport_mdio);
	priv->sbpm_buf = bcm6858_map_res(pdev, "sbpm-buf", false);
	priv->gpio = bcm6858_map_res(pdev, "gpio", false);
	priv->procmon = devm_ioremap(dev, BCM6858_PROC_MON_PHYS,
				     BCM6858_PROC_MON_SIZE);
	if (!priv->procmon)
		dev_warn(dev, "PROC_MON@0x80280000 ioremap failed; BPCM unavailable\n");

	priv->mdio_cmd = priv->lport_mdio + LPORT_MDIO_CMD_OFFSET;
	priv->mdio_cfg = priv->lport_mdio + LPORT_MDIO_CFG_OFFSET;

	dev_info(dev,
		 "BCM6858 XRDP Stage 1 probe: xrdp/bbh-tx/bbh-rx/lport/lport-mdio mapped, sbpm-buf=%s gpio=%s; memory-region/FPM untouched\n",
		 priv->sbpm_buf ? "mapped" : "absent",
		 priv->gpio ? "mapped" : "absent");
	dev_info(dev, "M9 Stage1.5/2/3: procmon=%s stage2=%d stage3=%d\n",
		 priv->procmon ? "mapped" : "absent", stage2, stage3);

	bcm6858_log_irq(priv);
	dev_info(dev, "mac param=%s (parsed/applied only in Stage 2)\n",
		 xrdp_mac ? xrdp_mac : "(unset)");

	/* LPORT MDIO controller init + scan (writes only to CMD/CFG). */
	bcm6858_mdio_hw_init(priv);
	bcm6858_mdio_scan(priv);
	ret = bcm6858_mdio_register(priv);
	if (ret)
		dev_warn(dev, "continuing without mii_bus (remaining checks are read-only)\n");

	/* Read-only snapshot of the XRDP / BBH / RNR / SBPM blocks. */
	bcm6858_snapshot(priv);
	bcm6858_stage15(priv);
	if (stage2)
		bcm6858_stage2(priv);
	if (stage3)
		bcm6858_stage3(priv);

	INIT_DELAYED_WORK(&priv->link_work, bcm6858_link_work_fn);
	INIT_DELAYED_WORK(&priv->arp_work, bcm6858_stage3_arp_work);
	INIT_DELAYED_WORK(&priv->rx_probe_work, bcm6858_rx_probe_work);
	INIT_DELAYED_WORK(&priv->txmon_work, bcm6858_m9w33_txmon_work);
	priv->txmon_ring = devm_kzalloc(dev,
					BCM6858_TXMON_RING * BCM6858_TXMON_LINE,
					GFP_KERNEL);
	if (!priv->txmon_ring)
		dev_warn(dev, "m9w33: txmon ring alloc failed (txmonlog off)\n");
	if (stage3 >= 3) {
		ret = bcm6858_netdev_init(priv);
		if (ret)
			dev_err(dev, "m9y netdev init failed: %d\n", ret);
	}
	if (stage3) {
		bcm6858_stage3_rx_dump(priv, "pre");
		priv->rx_ticks_left = 60;
		schedule_delayed_work(&priv->rx_probe_work,
				      msecs_to_jiffies(2000));
		priv->rx_dbg = debugfs_create_file("bcm6858_rx_state", 0644,
						   NULL, priv,
						   &bcm6858_rx_state_fops);
		dev_info(dev,
			 "Stage3b RX probe: 60 ticks every 2000 ms, debugfs bcm6858_rx_state=%s\n",
			 priv->rx_dbg ? "created" : "FAILED");
	}
	if (stage3 && stage3 < 3 && stage3_arp > 0) {
		priv->arp_left = (unsigned int)stage3_arp;
		schedule_delayed_work(&priv->arp_work,
				      msecs_to_jiffies(1000));
	}
	if (priv->mii_bus && priv->phy_present) {
		schedule_delayed_work(&priv->link_work, 0);
		dev_info(dev,
			 "PHY2 link watcher started: %u polls every %u ms\n",
			 BCM6858_PHY_POLL_COUNT, BCM6858_PHY_POLL_MS);
	} else {
		dev_info(dev,
			 "PHY2 link watcher not started (mii_bus=%s phy@2=%s)\n",
			 priv->mii_bus ? "ok" : "none",
			 priv->phy_present ? "present" : "absent");
	}

	dev_info(dev,
		 "Stage 1 probe done: no RNR firmware load, no rings, no IRQ enabled, no MAC/PHY writes\n");
	return 0;
}

static void bcm6858_xrdp_remove(struct platform_device *pdev)
{
	struct bcm6858_xrdp *priv = platform_get_drvdata(pdev);

	if (!priv)
		return;

	priv->stopping = true;
	cancel_delayed_work_sync(&priv->link_work);
	cancel_delayed_work_sync(&priv->arp_work);
	cancel_delayed_work_sync(&priv->rx_probe_work);
	cancel_delayed_work_sync(&priv->txmon_work);
	if (priv->netdev) {
		cancel_delayed_work_sync(&priv->rx_poll_work);
		cancel_delayed_work_sync(&priv->ka_work);
		bcm6858_netdev_free_all(priv);
	}
	if (priv->rx_dbg)
		debugfs_remove(priv->rx_dbg);
	platform_set_drvdata(pdev, NULL);
	mutex_destroy(&priv->mdio_lock);
}

static const struct of_device_id bcm6858_xrdp_of_match[] = {
	{ .compatible = "brcm,bcm6858-xrdp-enet" },
	{ }
};
MODULE_DEVICE_TABLE(of, bcm6858_xrdp_of_match);

static struct platform_driver bcm6858_xrdp_driver = {
	.probe = bcm6858_xrdp_probe,
	.remove = bcm6858_xrdp_remove,
	.driver = {
		.name = BCM6858_XRDP_DRV_NAME,
		.of_match_table = bcm6858_xrdp_of_match,
	},
};
module_platform_driver(bcm6858_xrdp_driver);

MODULE_DESCRIPTION("BCM6858 XRDP Stage 1 probe / snapshot / LPORT MDIO scanner");
MODULE_LICENSE("GPL");
