// SPDX-License-Identifier: GPL-2.0
/*
 * p201 SFP-3 P3: EPON AE (SFP+ cage) PON data path on top of the
 * xrdp_m3_probe XRDP stack (p200 RX + p201 US TX).
 *
 * RX (p200, unchanged):
 *   - EPN/LIF minimal up (EPON MAC + LIF in AE mode, LLID 0x5555)
 *   - data_path_init_fiber(MAC_TYPE_XEPON|MAC_TYPE_EPON) with existing
 *     LAN data_path_init state (BBH_RX/TX_WAN (id 8), QM group1,
 *     dispatcher VIQ 8/17, RNR group0/core4 processing)
 *   - RX flow 0 -> vport 0, default flow 0 trap to CPU, vport 0 lookup
 *   - netdev m3sfp0; RX demux hooked from xrdp_m3_netdev_rx_one() for
 *     vport 0 packets (ring0/3/4 common path)
 *   - p200 fixes vs 4.1.45 EponMac/Lif/Xif/AeDriver (bisect via
 *     sfp_fix_mask, default 0x3f = all on):
 *       bit0 XIF_LLID0 = 0x15555 (XifCreateLink(0,0x5555))
 *       bit1 EPN_CONTROL_0 bit12 clear (EponDropUnmapLink(FALSE))
 *            + 0x58 report_byte_length=0x54, 0x24 min_grant=0x64,
 *              0x54 ENABLE_UPSTREAM_FEC=0 (not FB 0x50),
 *              SPARE_CTL 6858B0 ecoutxsnf=1/ecojira758=0,
 *              PERSISTENT_REPORT_CFG RMW, MAIN_INT_MASK clear bit4
 *       bit2 EPN RESET_L1_ACCUMULATOR / RESET_L2_RPT_FIFO release
 *            (4.1.45 sets then PonMgrEnableL1L2 clears; p199 left set)
 *       bit3 EPN ONU MAC link0 (EponSetMac), matches m3sfp0 MAC
 *       bit4 LIF SEC_UP_MPCP_OFFSET at 0xf4 (p199 wrote 0xb4)
 *       bit5 reserved
 *
 * TX (p201):
 *   sfp_tx_path=1 enables the US path mirroring 4.1.45 AeDriver
 *   epon_ae_us_tm_ensure + rdpa_gem US side effects:
 *     rdd_tc_to_queue_entry_set(0, US, tc0, us_q) + rdd_tx_flow_enable(0,US,1)
 *     rdd_basic_scheduler_cfg(US, 0, {bbh_queue_index=8})
 *     rdd_basic_scheduler_queue_cfg(US, 0, {qm_queue_index=us_q, sched=0,
 *                                          quantum=255})
 *     rdd_set_queue_enable(us_q, 1)
 *     ag_drv_bbh_tx_wan_configurations_flow2port_set(BBH_TX_WAN_ID, 0, 0, 1)
 *   TX descriptor: CPU_TX ring, lan=0, wan_flow_source_port=0 (US flow 0),
 *   first_level_q=us_q, FPM buffer copy, same drv_qm_cpu_tx doorbell as LAN.
 *   sfp_tx_path=0 (default) keeps p200 drop behaviour (zero side effects).
 *
 * Module params (all default-off => p198-equivalent when sfp_dp=0):
 *   sfp_dp=1          enable PON data path (requires pon_mode=ae10|ae1 and
 *                     a successful sfp_ae_setup())
 *   sfp_dp_mask=0xf   bit0 flow/vport, bit1 data_path_init_fiber,
 *                     bit2 EPN/LIF up, bit3 m3sfp0 netdev
 *   sfp_rx_path=0     0 = normal VIQ8 (group0/core4 processing) with
 *                     BBH_RX_WAN exc_en=0; 1 = keep exclusive exc_en=1
 *                     (VIQ17 -> group1/core1) for A/B comparison
 *   sfp_tx_path=0     0 = TX dropped (p200-equivalent), 1 = enable US TX
 *   sfp_us_queue=-1   US QM queue for TX (-1 = auto: drv_qm_get_us_start())
 *   sfp_fix_mask=0x3f p200 register-fix bisect mask (bit0..bit4, see above)
 *   sfp_dp_diag=0     1 = print full PON RX+TX diag snapshot after init; the
 *                     same snapshot is printed by diag_dump/diag_all.
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/moduleparam.h>
#include <linux/types.h>
#include <linux/errno.h>
#include <linux/string.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/bitops.h>
#include <linux/random.h>
#include <linux/slab.h>
#include <linux/atomic.h>
#include <linux/spinlock.h>
#include <linux/ratelimit.h>
#include <linux/netdevice.h>
#include <linux/etherdevice.h>
#include <linux/skbuff.h>
#include <linux/if_ether.h>
#include <linux/rtnetlink.h>
#include <generated/utsrelease.h>

/* Same Broadcom SDK header set as xrdp_m3_probe_main.c / netdev.c. */
#ifdef CONFIG_BCM_KF_NBUFF
#include <linux/gbpm.h>
#endif
#include <bcm_map_part.h>
#include <pmc_drv.h>
#include <clk_rst.h>
#include <bcm_ubus4.h>
#include "rdp_common.h"
#include "ru_types.h"
#include "rdpa_config.h"
#include "rdp_drv_fpm.h"
#include "rdpa_cpu.h"
#include "rdp_mm.h"
#include "rdp_cpu_ring.h"
#include "rdd_cpu_rx.h"
#include "rdd_common.h"
#include "rdd_ag_processing.h"
#include "rdd_tcam_ic.h"
#include "rdp_drv_cntr.h"
#include "rdp_drv_proj_cntr.h"
#include "xrdp_drv_bbh_rx_ag.h"
#include "rdp_drv_bbh_rx.h"
#include "xrdp_drv_dsptchr_ag.h"
#include "rdp_drv_bbh_tx.h"
#include "rdp_drv_qm.h"
#include "rdd_basic_scheduler.h"
#include "rdd_cpu_tx.h"
#include "rdd_qos_mapper.h"
#include "rdd_scheduling.h"
#include "xrdp_drv_bbh_tx_ag.h"

#include "xrdp_m3_sfp_dp.h"

extern void rdp_recycle_buf_to_feed(void *pdata);
extern uint32_t data_path_init_fiber(int wan_bbh);
extern unsigned long BBH_RX_ADDRS[];
extern bool xrdp_m3_m2_flow0_flow_mode(void);

int sfp_dp;
module_param(sfp_dp, int, 0444);
MODULE_PARM_DESC(sfp_dp, "p199 SFP-3 P1: enable EPON AE PON data path (default 0=off, p198-equivalent; requires pon_mode=ae10|ae1 and pon_laser=1)");
int sfp_dp_mask = 0xf;
module_param(sfp_dp_mask, int, 0444);
MODULE_PARM_DESC(sfp_dp_mask, "p199 SFP dp mask: bit0 flow/vport, bit1 data_path_init_fiber, bit2 EPN/LIF, bit3 m3sfp0 netdev (default 0xf)");
int sfp_rx_path;
module_param(sfp_rx_path, int, 0444);
MODULE_PARM_DESC(sfp_rx_path, "p199 SFP RX path: 0=normal VIQ8 (BBH_RX_WAN exc_en=0, default), 1=exclusive exc_en=1 (VIQ17/group1/core1 A/B)");
int sfp_tx_path;
module_param(sfp_tx_path, int, 0444);
MODULE_PARM_DESC(sfp_tx_path, "p201 SFP TX path: 0=disabled/drop (default, p200-equivalent), 1=US TX via flow0/US TM/BBH_TX[8]/EPN->LIF->XIF->XPCSTX");
int sfp_us_queue = -1;
module_param(sfp_us_queue, int, 0444);
MODULE_PARM_DESC(sfp_us_queue, "p201 SFP US TX QM queue (default -1=auto: drv_qm_get_us_start(); valid drv_qm_get_us_start()..end())");
int sfp_fix_mask = 0x3f;
module_param(sfp_fix_mask, int, 0444);
MODULE_PARM_DESC(sfp_fix_mask, "p200 SFP register-fix bisect mask: bit0 XIF_LLID0, bit1 EPN_CTL0/0x58/0x24/0x54/SPARE/PERSISTENT/INT_MASK, bit2 EPN L1/L2 reset release, bit3 ONU MAC, bit4 LIF mpcp offset 0xf4 (default 0x3f)");
int sfp_dp_diag;
module_param(sfp_dp_diag, int, 0444);
MODULE_PARM_DESC(sfp_dp_diag, "p200 SFP diag: 1=print PON RX diag snapshot after sfp_dp init (default 0; also printed by diag_dump/diag_all)");

/* Flags read by xrdp_poc_stubs.c (rdpa_is_epon_ae_mode / rdpa_wan_speed_get). */
int xrdp_m3_sfp_ae_mode;
int xrdp_m3_sfp_ae_1g;

#define SFP_DP_NAME		"m3sfp0"
#define SFP_DP_PKTBUF_SIZE	2048U
#define SFP_DP_MAX_FRAME	1522U

/* EPON block physical window: EPON_TOP(0x000)+EPN(0x1000)+ONU_MAC(0x131c)
 * +LIF(0x1800)+XIF(0x2800)+XPCSRX(0x3000)+XPCSTX(0x3800). */
#define SFPD_EPON_PHYS		0x80140000UL
#define SFPD_EPON_SIZE		0x4000UL
#define SFPD_EPON_TOP_RESET	0x0004U
#define SFPD_EPN_OFF		0x1000U
#define SFPD_LIF_OFF		0x1800U
#define SFPD_XIF_OFF		0x2800U
#define SFPD_XPCSRX_OFF		0x3000U
#define SFPD_XPCSTX_OFF		0x3800U
#define SFPD_EPN_REG(r)		(SFPD_EPN_OFF + (r))
#define SFPD_LIF_REG(r)		(SFPD_LIF_OFF + (r))
#define SFPD_XIF_REG(r)		(SFPD_XIF_OFF + (r))
#define SFPD_XPCSRX_REG(r)	(SFPD_XPCSRX_OFF + (r))
#define SFPD_XPCSTX_REG(r)	(SFPD_XPCSTX_OFF + (r))

/* EPON_TOP.RESET bits (4.1.45 EponTopClearReset ids on 6858). */
#define SFPD_RST_EPN		BIT(0)
#define SFPD_RST_LIF		BIT(1)
#define SFPD_RST_NCO		BIT(2)

/* EPN registers (EPON_EPON_AG.h REG_OFFSET). */
#define SFPD_EPN_CONTROL_0		0x000U
#define SFPD_EPN_CONTROL_1		0x004U
#define SFPD_EPN_ENABLE_GRANTS		0x008U
#define SFPD_EPN_DROP_DISC_GATES	0x00cU
#define SFPD_EPN_PASS_GATES		0x014U
#define SFPD_EPN_RESET_L2_RPT_FIFO	0x048U
#define SFPD_EPN_ENABLE_UPSTREAM	0x04cU
#define SFPD_EPN_ENABLE_US_FEC_FB	0x050U	/* read-only feedback of 0x54 */
#define SFPD_EPN_ENABLE_US_FEC		0x054U
#define SFPD_EPN_REPORT_BYTE_LEN	0x058U
#define SFPD_EPN_MAIN_INT_STATUS	0x05cU
#define SFPD_EPN_MIN_GRANT_SETUP	0x024U
#define SFPD_EPN_RESET_L1_ACCUM		0x02cU
#define SFPD_EPN_MAIN_INT_MASK		0x0e0U
#define SFPD_EPN_MAX_GNT_SIZE		0x0e4U
#define SFPD_EPN_MAX_FRAME_SIZE		0x0e8U
#define SFPD_EPN_DN_RD_GNT_MARGIN	0x0f4U
#define SFPD_EPN_GNT_TIME_START_DELTA	0x0f8U
#define SFPD_EPN_TIME_STAMP_DIFF	0x0fcU
#define SFPD_EPN_GNT_INTERVAL		0x104U
#define SFPD_EPN_DN_GNT_MISALIGN_THR	0x108U
#define SFPD_EPN_DN_GNT_MISALIGN_PAUSE	0x10cU
#define SFPD_EPN_SPARE_CTL		0x6c4U
#define SFPD_EPN_PERSISTENT_REPORT_CFG	0x6f4U
#define SFPD_EPN_ONU_MAC_LO		0x131cU
#define SFPD_EPN_ONU_MAC_HI		0x1320U

/* 6858B0 EPN_SPARE_CTL: bits2..31 cfgepnspare, bit1 ecoutxsnf, bit0
 * ecojira758.  4.1.45 EponEpnInit (AE) preserves cfgepnspare and sets
 * ecoutxsnf=1, ecojira758=0.  p199 wrote 0x1 (ecojira758=1). */
#define SFPD_EPN_SPARE_ECOOUTXSNF	BIT(1)

/* EPN_CONTROL_0: replace/append FCS + rptselect + utxloopback(AE) +
 * utx/drx reset-pre + utx/drx enable.  EponMac.c:2022-2046 sets
 * cfgreplaceupfcs, cfgappendupfcs, rptselect=1, drxrst_pre_n, drxen,
 * utxrst_pre_n, utxen and (AE mode) utxloopback.
 */
#define SFPD_EPN_CTL0_AE_OLD	0x60001173U	/* p199: bit12=1 (drop unmapped) */
#define SFPD_EPN_CTL0_AE_FIX	0x60000173U	/* 4.1.45 AE */
#define SFPD_EPN_CTL1_INIT	0x00040006U

/* LIF registers (EPON_LIF_AG.h REG_OFFSET). */
#define SFPD_LIF_PON_CONTROL	0x000U
#define SFPD_LIF_INTER_OP_CTL	0x004U
#define SFPD_LIF_FEC_CTL	0x008U
#define SFPD_LIF_SEC_CTL	0x00cU
#define SFPD_LIF_INT_STATUS	0x014U
#define SFPD_LIF_LLID0		0x040U
#define SFPD_LIF_LASER_ON_DELTA	0x0d4U
#define SFPD_LIF_LASER_OFF_IDLE	0x0d8U
#define SFPD_LIF_SEC_UP_MPCP_OFF	0x0f4U
#define SFPD_LIF_SEC_UP_MPCP_OFF_OLD	0x0b4U	/* p199 wrong offset */
#define SFPD_LIF_RX_LINE_CODE_ERR	0x0fcU
#define SFPD_LIF_AGG_MPCP_FRM	0x100U
#define SFPD_LIF_AGG_GOOD_FRM	0x104U
#define SFPD_LIF_AGG_UNDERSZ_FRM	0x10cU
#define SFPD_LIF_AGG_OVERSZ_FRM	0x110U
#define SFPD_LIF_AGG_CRC8_FRM	0x114U
#define SFPD_LIF_AGG_FEC_FRM	0x118U
#define SFPD_LIF_AGG_ERR_FRM	0x144U

/* LIF_PON_CONTROL bits: 6856 macros + 6858 shifts (CFP2PMODE bit8,
 * CFP2PSHORTPRE bit7, LIFTXRSTN_PRE bit3, LIFRXRSTN_PRE bit2,
 * LIFTXEN bit1, LIFRXEN bit0, CFRXDATABITFLIP bit20, CFPPSCLKRBC bit12,
 * CFTXLASERONACTHI bit4).
 * 4.1.45 LifInit (AE): cfgrxdatabitflip=1, cfppsclkrbc=1, cftxlaseron=0,
 * cflaseren=0, cfp2pmode=1, cfp2pshortpre=1, liftxrstn_pre=1, liftxen=1;
 * LifRxEnable() only when dnRate != 10G.
 */
#define SFPD_LIF_CTL_AE10	(0x00100000U | 0x00001000U | 0x00000100U | \
				 0x00000080U | 0x00000008U | 0x00000002U)
#define SFPD_LIF_CTL_AE1	(SFPD_LIF_CTL_AE10 | 0x00000004U | 0x00000001U)
#define SFPD_LIF_P2P_PROMISC	BIT(25)	/* CFGLLIDPROMISCUOUSMODE */
#define SFPD_LIF_IOP_DEFAULT	0x00000206U

/* LIF_LLID slot 0: 4.1.45 AeDriver ae_enable_link() LifCreateLink(0,0x5555)
 * writes phy=0x5555 | LifLlidEn (bit16).  Slot0 register is 0x40. */
#define SFPD_LIF_LLID_AE	0x00015555U

/* XIF registers (EPON_XIF_AG.h). */
#define SFPD_XIF_CTL		0x000U
#define SFPD_XIF_LLID0		0x0c0U
#define SFPD_XIF_LLID_AE	0x00015555U	/* XifCreateLink(0,0x5555) */
#define SFPD_XIF_PMC_RX_CNT	0x078U
#define SFPD_XIF_PMC_RX_BYTE_CNT	0x07cU
#define SFPD_XIF_XPN_DATA_FRM_CNT	0x08cU
#define SFPD_XIF_XPN_MPCP_FRM_CNT	0x094U
#define SFPD_XIF_XPN_OAM_FRM_CNT	0x098U
#define SFPD_XIF_XPN_OVERSIZE_FRM_CNT	0x0a0U
#define SFPD_XIF_SEC_ABORT_FRM_CNT	0x0a4U
#define SFPD_XIF_MAC_MODE	0x154U
#define SFPD_XIF_SEC_CTL		0x15cU

/* XPCSRX / XPCSTX registers (sfp_ae.c / EPON_XPCSRX_AG.h). */
#define SFPD_XPCSRX_RST		0x000U
#define SFPD_XPCSRX_INT_STAT	0x004U
#define SFPD_XPCSRX_RX_FRAMER_CTL	0x00cU
#define SFPD_XPCSRX_RX_FEC_CTL	0x010U
#define SFPD_XPCSRX_STATUS	0x048U
#define SFPD_XPCSRX_FRAMER_STATE	0x05cU
#define SFPD_XPCSRX_MISBRST_CNT	0x064U
#define SFPD_XPCSRX_FEC_NQUE_IN	0x078U
#define SFPD_XPCSRX_FEC_NQUE_OUT	0x07cU
#define SFPD_XPCSRX_FEC_CW_FAIL	0x090U
#define SFPD_XPCSRX_FEC_CW_TOT		0x094U
#define SFPD_XPCSRX_FEC_CORRECT_LO	0x098U
#define SFPD_XPCSRX_FEC_CORRECT_HI	0x09cU
#define SFPD_XPCSRX_IDLE_GOOD_PKT	0x0e0U
#define SFPD_XPCSRX_IDLE_ERR_PKT	0x0e4U
#define SFPD_XPCSRX_STATUS_CWLOCK	BIT(5)
#define SFPD_XPCSTX_TX_CONTROL	0x000U
#define SFPD_XPCSTX_TX_MAC_MODE	0x048U

/* Raw BBH_RX register offsets relative to BBH_RX_ADDRS[BBH_ID_PON]. */
#define SFPD_BBH_BBCFG		0x000U
#define SFPD_BBH_DISPVIQ	0x004U
#define SFPD_BBH_PATLSB		0x008U
#define SFPD_BBH_PATMSB		0x00cU
#define SFPD_BBH_MASKLSB	0x010U
#define SFPD_BBH_MASKMSB	0x014U
#define SFPD_BBH_EXCLQCFG	0x018U
#define SFPD_BBH_ENABLE		0x03cU
#define SFPD_BBH_MACMODE	0x060U
#define SFPD_BBH_INPKT		0x100U
#define SFPD_BBH_DISPCONG	0x11cU
#define SFPD_BBH_NOSBPMSBN	0x124U
#define SFPD_BBH_NOSDMACD	0x12cU

static void __iomem *sfp_epon;
static u8 sfp_dp_mac[ETH_ALEN];
static bool sfp_dp_mac_valid;
static bool sfp_bbh_ready;
static bool sfp_tx_ready;
static int sfp_us_q = -1;
static DEFINE_SPINLOCK(sfp_tx_lock);
#define SFPD_US_BBH_QUEUE	8U
#define SFPD_TX_FRAME_MIN	14U

static void sfp_dp_mac_init(void)
{
	if (sfp_dp_mac_valid)
		return;
	get_random_bytes(sfp_dp_mac, ETH_ALEN);
	sfp_dp_mac[0] &= 0xfe;
	sfp_dp_mac[0] |= 0x02;
	sfp_dp_mac_valid = true;
}

static int sfp_dp_epon_map(void)
{
	if (sfp_epon)
		return 0;
	sfp_epon = ioremap(SFPD_EPON_PHYS, SFPD_EPON_SIZE);
	return sfp_epon ? 0 : -ENOMEM;
}

static inline u32 sfpd_rd(u32 off)
{
	return readl(sfp_epon + off);
}

static inline void sfpd_wr(u32 off, u32 val)
{
	writel(val, sfp_epon + off);
}

/* ---------- p201 US TX path ---------- */
static int sfp_dp_tx_frame(const u8 *frame, unsigned int len)
{
	RDD_CPU_TX_DESCRIPTOR_DTS desc;
	bdmf_error_t rc, free_rc;
	u32 fpm_bn = 0;
	unsigned long flags;

	if (!READ_ONCE(sfp_tx_ready) || sfp_us_q < 0)
		return -ENODEV;
	if (!frame || len < SFPD_TX_FRAME_MIN || len > SFP_DP_MAX_FRAME)
		return -EINVAL;

	spin_lock_irqsave(&sfp_tx_lock, flags);
	rc = drv_fpm_alloc_buffer(len, &fpm_bn);
	if (rc) {
		spin_unlock_irqrestore(&sfp_tx_lock, flags);
		pr_warn_ratelimited("xrdp_m3: sfp_dp: US TX FPM alloc len=%u failed rc=%d\n",
				    len, (int)rc);
		return -ENOMEM;
	}
	drv_fpm_copy_from_host_buffer((void *)frame, fpm_bn & 0xffff, len, 0);

	/* US descriptor: 4.1.45 rdpa_cpu_ex.c US egress path (lan=0,
	 * wan_flow_source_port=US flow id=0, first_level_q=QM US queue). */
	memset(&desc, 0, sizeof(desc));
	desc.first_level_q = (u16)sfp_us_q;
	desc.packet_length = len;
	desc.buffer_number_0_or_abs_0 = fpm_bn & 0x3ffff;
	desc.payload_offset_or_abs_1 = 0;
	desc.bn1_or_abs2_or_1588 = 0;
	desc.lan = 0;
	desc.wan_flow_source_port = 0;
	desc.do_not_recycle = 0;
	desc.color = 0;
	desc.abs = 0;
	desc.valid = 1;

	rc = drv_qm_cpu_tx((uint32_t *)&desc, QM_QUEUE_CPU_TX_EGRESS, 0, 0);
	if (rc) {
		free_rc = drv_fpm_free_buffer(len, fpm_bn);
		spin_unlock_irqrestore(&sfp_tx_lock, flags);
		pr_warn_ratelimited("xrdp_m3: sfp_dp: US TX doorbell q=%d len=%u fpm_bn=%#x rc=%d free_rc=%d\n",
				    sfp_us_q, len, fpm_bn, (int)rc, (int)free_rc);
		return -EIO;
	}
	spin_unlock_irqrestore(&sfp_tx_lock, flags);
	return 0;
}

static int sfp_dp_us_tx_setup(void)
{
	basic_scheduler_cfg_t scfg;
	basic_scheduler_queue_t qcfg;
	bdmf_error_t rc;
	u8 size = 0;
	int q, us_start, us_end;
	u32 f2p_w = 0;
	u8 f2p_a = 0;
	bdmf_boolean f2p_cmd = 0;

	us_start = drv_qm_get_us_start();
	us_end = drv_qm_get_us_end();
	if (us_start < 0 || us_end < us_start || us_start > 255 || us_end > 255) {
		pr_warn("xrdp_m3: sfp_dp: bad QM US queue range %d..%d\n",
			us_start, us_end);
		return -ERANGE;
	}
	q = sfp_us_queue >= 0 ? sfp_us_queue : us_start;
	if (q < us_start || q > us_end) {
		pr_warn("xrdp_m3: sfp_dp: sfp_us_queue=%d outside US range %d..%d\n",
			q, us_start, us_end);
		return -ERANGE;
	}
	pr_info("xrdp_m3: sfp_dp: US TX setup begin us_q=%d (us=%d..%d ds_start=%d)\n",
		q, us_start, us_end, drv_qm_get_ds_start());

	/* 1) flow0 tc0 -> US q (QoS mapper table + TX flow valid) */
	rc = rdd_tc_to_queue_entry_set(0, rdpa_dir_us, &size, 0, (u16)q);
	pr_info("xrdp_m3: sfp_dp: US tc_to_queue_set(flow0,tc0,q=%d) rc=%d size=%u\n",
		q, (int)rc, (unsigned)size);
	if (rc)
		return (int)rc;
	rdd_tx_flow_enable(0, rdpa_dir_us, 1);

	/* 2) US TM basic scheduler 0 -> BBH_TX[8] */
	memset(&scfg, 0, sizeof(scfg));
	scfg.dwrr_offset = 0;
	scfg.bbh_queue_index = (u8)SFPD_US_BBH_QUEUE;
	rc = rdd_basic_scheduler_cfg(rdpa_dir_us, 0, &scfg);
	pr_info("xrdp_m3: sfp_dp: US basic_scheduler_cfg(us,0,bbh=%u) rc=%d\n",
		SFPD_US_BBH_QUEUE, (int)rc);
	if (rc)
		return (int)rc;

	/* 3) bind US qm queue to basic scheduler 0 */
	memset(&qcfg, 0, sizeof(qcfg));
	qcfg.qm_queue_index = (u8)q;
	qcfg.queue_scheduler_index = 0;
	qcfg.quantum_number = 255;
	rc = rdd_basic_scheduler_queue_cfg(rdpa_dir_us, 0, &qcfg);
	pr_info("xrdp_m3: sfp_dp: US basic_scheduler_queue_cfg(us,0,q=%d,quantum=255) rc=%d\n",
		q, (int)rc);
	if (rc)
		return (int)rc;

	/* 4) enable the US queue in the QM/cpu_tx threshold vector */
	rdd_set_queue_enable((u32)q, 1);

	/* 4b) 4.1.45 rdpa_port_ex.c:522 calls this for WAN/EPON AE ports:
	 *     configure US TM budget allocation timer + runner wakeups. */
	rc = rdd_us_budget_allocation_timer_set();
	pr_info("xrdp_m3: sfp_dp: US budget_allocation_timer_set rc=%d\n",
		(int)rc);
	if (rc)
		return (int)rc;

	/* 5) BBH_TX[8] flow2port: flow 0 -> port 0, no crc/enc (AE gem_port=0) */
	rc = ag_drv_bbh_tx_wan_configurations_flow2port_set(BBH_TX_WAN_ID,
							    0U, 0U, 1);
	if (rc) {
		pr_warn("xrdp_m3: sfp_dp: BBH_TX[%u] flow2port_set(flow0->port0) failed rc=%d\n",
			BBH_TX_WAN_ID, (int)rc);
		return (int)rc;
	}
	ag_drv_bbh_tx_wan_configurations_flow2port_get(BBH_TX_WAN_ID, &f2p_w,
						       &f2p_a, &f2p_cmd);
	sfp_us_q = q;
	WRITE_ONCE(sfp_tx_ready, true);
	pr_info("xrdp_m3: sfp_dp: US TX setup done flow0/tc0->q%d->US BS0->BBH_TX[%u] flow2port(wdata=%#x a=%u cmd=%u) ready=1\n",
		q, BBH_TX_WAN_ID, f2p_w, (unsigned)f2p_a, (unsigned)f2p_cmd);
	return 0;
}

/* ---------- netdev ---------- */
struct xrdp_m3_sfp_priv {
	struct net_device *dev;
	bool up;
	atomic64_t rx_packets;
	atomic64_t rx_bytes;
	atomic64_t rx_multicast;
	atomic64_t rx_dropped;
	atomic64_t tx_packets;
	atomic64_t tx_bytes;
	atomic64_t tx_dropped;
	atomic64_t tx_errors;
};

static struct xrdp_m3_sfp_priv *sfp_priv;
static bool sfp_dp_ready;

static int xrdp_m3_sfp_nd_open(struct net_device *dev)
{
	struct xrdp_m3_sfp_priv *priv = netdev_priv(dev);

	if (!READ_ONCE(sfp_dp_ready))
		return -ENODEV;
	WRITE_ONCE(priv->up, true);
	netif_carrier_on(dev);
	netif_start_queue(dev);
	pr_info("xrdp_m3: sfp_dp: %s up\n", dev->name);
	return 0;
}

static int xrdp_m3_sfp_nd_stop(struct net_device *dev)
{
	struct xrdp_m3_sfp_priv *priv = netdev_priv(dev);

	WRITE_ONCE(priv->up, false);
	netif_stop_queue(dev);
	netif_carrier_off(dev);
	pr_info("xrdp_m3: sfp_dp: %s down\n", dev->name);
	return 0;
}

static netdev_tx_t xrdp_m3_sfp_nd_xmit(struct sk_buff *skb, struct net_device *dev)
{
	struct xrdp_m3_sfp_priv *priv = netdev_priv(dev);
	unsigned int orig_len;
	int rc;

	if (unlikely(!READ_ONCE(sfp_tx_path) || !READ_ONCE(sfp_tx_ready))) {
		atomic64_inc(&priv->tx_dropped);
		if (READ_ONCE(sfp_tx_path))
			pr_warn_ratelimited("xrdp_m3: sfp_dp: TX not ready (us_q=%d); drop skb len=%u\n",
					    sfp_us_q, skb->len);
		dev_kfree_skb_any(skb);
		return NETDEV_TX_OK;
	}
	if (unlikely(skb->ip_summed == CHECKSUM_PARTIAL)) {
		atomic64_inc(&priv->tx_dropped);
		dev_kfree_skb_any(skb);
		return NETDEV_TX_OK;
	}
	if (unlikely(skb_linearize(skb))) {
		atomic64_inc(&priv->tx_dropped);
		dev_kfree_skb_any(skb);
		return NETDEV_TX_OK;
	}
	orig_len = skb->len;
	if (unlikely(orig_len > SFP_DP_MAX_FRAME)) {
		atomic64_inc(&priv->tx_dropped);
		pr_warn_ratelimited("xrdp_m3: sfp_dp: TX oversize len=%u > %u; drop\n",
				    orig_len, SFP_DP_MAX_FRAME);
		dev_kfree_skb_any(skb);
		return NETDEV_TX_OK;
	}
	if (unlikely(skb_put_padto(skb, ETH_ZLEN))) {
		/* skb_put_padto() already freed the skb on error. */
		atomic64_inc(&priv->tx_dropped);
		return NETDEV_TX_OK;
	}
	if (unlikely(skb->len > SFP_DP_MAX_FRAME)) {
		atomic64_inc(&priv->tx_dropped);
		dev_kfree_skb_any(skb);
		return NETDEV_TX_OK;
	}
	rc = sfp_dp_tx_frame(skb->data, skb->len);
	if (!rc) {
		atomic64_inc(&priv->tx_packets);
		atomic64_add(orig_len, &priv->tx_bytes);
	} else {
		atomic64_inc(&priv->tx_errors);
	}
	dev_kfree_skb_any(skb);
	return NETDEV_TX_OK;
}

static void xrdp_m3_sfp_nd_stats(struct net_device *dev,
				 struct rtnl_link_stats64 *st)
{
	struct xrdp_m3_sfp_priv *priv = netdev_priv(dev);

	st->rx_packets = atomic64_read(&priv->rx_packets);
	st->rx_bytes = atomic64_read(&priv->rx_bytes);
	st->multicast = atomic64_read(&priv->rx_multicast);
	st->rx_dropped = atomic64_read(&priv->rx_dropped);
	st->tx_packets = atomic64_read(&priv->tx_packets);
	st->tx_bytes = atomic64_read(&priv->tx_bytes);
	st->tx_dropped = atomic64_read(&priv->tx_dropped);
	st->tx_errors = atomic64_read(&priv->tx_errors);
}

static const struct net_device_ops xrdp_m3_sfp_nd_ops = {
	.ndo_open = xrdp_m3_sfp_nd_open,
	.ndo_stop = xrdp_m3_sfp_nd_stop,
	.ndo_start_xmit = xrdp_m3_sfp_nd_xmit,
	.ndo_get_stats64 = xrdp_m3_sfp_nd_stats,
};

/* ---------- EPN / LIF minimal AE up ---------- */
static int sfp_dp_epn_lif_up(bool is_1g)
{
	u32 old_rst, rst, v, sec, fix, ctl0, xif_llid, lif_mpcp_off;
	u32 lo, hi;
	int rc;

	rc = sfp_dp_epon_map();
	if (rc)
		return rc;
	fix = (u32)READ_ONCE(sfp_fix_mask);

	/* 4.1.45 EponEpnInit + LifInit: release EPN+NCO, reset-pulse LIF,
	 * preserving every other EPON_TOP.RESET bit (XIF/XPCSRX/XPCSTX
	 * set by sfp_ae on p198 must stay untouched). */
	old_rst = sfpd_rd(SFPD_EPON_TOP_RESET);
	rst = old_rst | SFPD_RST_EPN | SFPD_RST_NCO;
	rst &= ~SFPD_RST_LIF;
	sfpd_wr(SFPD_EPON_TOP_RESET, rst);
	msleep(20);
	rst |= SFPD_RST_LIF;
	sfpd_wr(SFPD_EPON_TOP_RESET, rst);
	msleep(20);

	/* EPN registers (4.1.45 EponMac.c EponEpnInit, 6858B0 AE mode). */
	ctl0 = (fix & 0x2) ? SFPD_EPN_CTL0_AE_FIX : SFPD_EPN_CTL0_AE_OLD;
	sfpd_wr(SFPD_EPN_REG(SFPD_EPN_CONTROL_0), ctl0);
	sfpd_wr(SFPD_EPN_REG(SFPD_EPN_MAX_GNT_SIZE), 20000U);
	sfpd_wr(SFPD_EPN_REG(SFPD_EPN_MAX_FRAME_SIZE), 10000U);
	sfpd_wr(SFPD_EPN_REG(SFPD_EPN_TIME_STAMP_DIFF), 64U);
	sfpd_wr(SFPD_EPN_REG(SFPD_EPN_MAIN_INT_STATUS), 0xffffffffU);
	sfpd_wr(SFPD_EPN_REG(SFPD_EPN_GNT_TIME_START_DELTA), 1000U);
	sfpd_wr(SFPD_EPN_REG(SFPD_EPN_DN_RD_GNT_MARGIN), 1023U);
	sfpd_wr(SFPD_EPN_REG(SFPD_EPN_DN_GNT_MISALIGN_THR), 2U);
	sfpd_wr(SFPD_EPN_REG(SFPD_EPN_DN_GNT_MISALIGN_PAUSE), 300U);
	sfpd_wr(SFPD_EPN_REG(SFPD_EPN_GNT_INTERVAL), 3816U);
	if (fix & 0x2) {
		v = sfpd_rd(SFPD_EPN_REG(SFPD_EPN_SPARE_CTL));
		v = (v & ~0x3U) | SFPD_EPN_SPARE_ECOOUTXSNF;
		sfpd_wr(SFPD_EPN_REG(SFPD_EPN_SPARE_CTL), v);
		sfpd_wr(SFPD_EPN_REG(SFPD_EPN_REPORT_BYTE_LEN), 0x54U);
		sfpd_wr(SFPD_EPN_REG(SFPD_EPN_MIN_GRANT_SETUP), 0x64U);
		/* Real EPN_ENABLE_UPSTREAM_FEC is 0x54; 0x50 is FB only. */
		sfpd_wr(SFPD_EPN_REG(SFPD_EPN_ENABLE_US_FEC), 0U);
	} else {
		sfpd_wr(SFPD_EPN_REG(SFPD_EPN_SPARE_CTL), 0x00000001U);
		sfpd_wr(SFPD_EPN_REG(SFPD_EPN_ENABLE_US_FEC_FB), 0U);
	}
	sfpd_wr(SFPD_EPN_REG(SFPD_EPN_CONTROL_1), SFPD_EPN_CTL1_INIT);
	if (fix & 0x2) {
		v = sfpd_rd(SFPD_EPN_REG(SFPD_EPN_PERSISTENT_REPORT_CFG));
		v &= 0xffff0000U;	/* keep duration, clear ticksize */
		sfpd_wr(SFPD_EPN_REG(SFPD_EPN_PERSISTENT_REPORT_CFG), v);
		v = sfpd_rd(SFPD_EPN_REG(SFPD_EPN_MAIN_INT_MASK));
		v &= ~BIT(4);		/* upinvldgntlenmask */
		sfpd_wr(SFPD_EPN_REG(SFPD_EPN_MAIN_INT_MASK), v);
	} else {
		sfpd_wr(SFPD_EPN_REG(SFPD_EPN_PERSISTENT_REPORT_CFG), 0xffffffffU);
	}
	sfpd_wr(SFPD_EPN_REG(SFPD_EPN_DROP_DISC_GATES), 0xffffffffU);
	sfpd_wr(SFPD_EPN_REG(SFPD_EPN_PASS_GATES), 0U);
	sfpd_wr(SFPD_EPN_REG(SFPD_EPN_ENABLE_GRANTS), 0U);

	/* RESET_L1_ACCUMULATOR / RESET_L2_RPT_FIFO are per-link bitmaps
	 * (1=hold reset).  4.1.45 EponEpnInit sets all, then
	 * PonMgrStartLinks -> PonMgrEnableL1L2 clears them.  p199 left
	 * both at 0xffffffff forever (no RX/TX datapath released). */
	if (fix & 0x4) {
		sfpd_wr(SFPD_EPN_REG(SFPD_EPN_RESET_L2_RPT_FIFO), 0xffffffffU);
		sfpd_wr(SFPD_EPN_REG(SFPD_EPN_RESET_L1_ACCUM), 0xffffffffU);
		sfpd_wr(SFPD_EPN_REG(SFPD_EPN_RESET_L2_RPT_FIFO), 0U);
		sfpd_wr(SFPD_EPN_REG(SFPD_EPN_RESET_L1_ACCUM), 0U);
	} else {
		sfpd_wr(SFPD_EPN_REG(SFPD_EPN_RESET_L2_RPT_FIFO), 0xffffffffU);
		sfpd_wr(SFPD_EPN_REG(SFPD_EPN_RESET_L1_ACCUM), 0xffffffffU);
	}

	/* 4.1.45 EponSetMac(0, mac): ONU MAC link0 @ EPON+0x131c/0x1320. */
	if ((fix & 0x8) && sfp_dp_mac_valid) {
		lo = ((u32)sfp_dp_mac[2] << 24) |
		     ((u32)sfp_dp_mac[3] << 16) |
		     ((u32)sfp_dp_mac[4] << 8) | sfp_dp_mac[5];
		hi = ((u32)sfp_dp_mac[0] << 8) | sfp_dp_mac[1];
		sfpd_wr(SFPD_EPN_ONU_MAC_LO, lo);
		sfpd_wr(SFPD_EPN_ONU_MAC_HI, hi);
	}

	/* LIF registers (4.1.45 LifInit AE mode). */
	sfpd_wr(SFPD_LIF_REG(SFPD_LIF_PON_CONTROL),
		is_1g ? SFPD_LIF_CTL_AE1 : SFPD_LIF_CTL_AE10);
	sfpd_wr(SFPD_LIF_REG(SFPD_LIF_INTER_OP_CTL),
		SFPD_LIF_P2P_PROMISC | SFPD_LIF_IOP_DEFAULT);
	sfpd_wr(SFPD_LIF_REG(SFPD_LIF_FEC_CTL), 0x00000007U);
	sec = sfpd_rd(SFPD_LIF_REG(SFPD_LIF_SEC_CTL));
	sec |= 0x0000000cU;	/* UPRSTN_PRE | DNRSTN_PRE */
	sec |= 0xc0000000U;	/* DIS MPCP/OAM encrypt (unencrypted AE) */
	sfpd_wr(SFPD_LIF_REG(SFPD_LIF_SEC_CTL), sec);
	sfpd_wr(SFPD_LIF_REG(SFPD_LIF_LASER_ON_DELTA), 32U);
	sfpd_wr(SFPD_LIF_REG(SFPD_LIF_LASER_OFF_IDLE),
		(32U << 16) | (32U | 0x80U));
	lif_mpcp_off = (fix & 0x10) ? SFPD_LIF_SEC_UP_MPCP_OFF :
		       SFPD_LIF_SEC_UP_MPCP_OFF_OLD;
	sfpd_wr(SFPD_LIF_REG(lif_mpcp_off), 36U);
	sfpd_wr(SFPD_LIF_REG(SFPD_LIF_LLID0), SFPD_LIF_LLID_AE);
	sfpd_wr(SFPD_LIF_REG(SFPD_LIF_INT_STATUS), 0x003fffffU);

	/* XIF LLID0: 4.1.45 ae_enable_link -> XifCreateLink(0, 0x5555);
	 * XifEnableLink(0) ORs bit16 (XifLlidEn).  p199 never wrote it, so
	 * the XIF LLID table stayed disabled for link0. */
	if (fix & 0x1)
		sfpd_wr(SFPD_XIF_REG(SFPD_XIF_LLID0), SFPD_XIF_LLID_AE);
	xif_llid = sfpd_rd(SFPD_XIF_REG(SFPD_XIF_LLID0));

	/* 4.1.45 AeDriver epon_ae_enable: EponUpstreamEnable(1 << 0). */
	sfpd_wr(SFPD_EPN_REG(SFPD_EPN_ENABLE_UPSTREAM), 0x00000001U);
	wmb();

	pr_info("xrdp_m3: sfp_dp: p200 fix=%#x EPN/LIF up mode=%s RESET %#08x->%#08x\n",
		fix, is_1g ? "ae1" : "ae10", old_rst,
		sfpd_rd(SFPD_EPON_TOP_RESET));
	pr_info("xrdp_m3: sfp_dp: EPN ctl0=%#08x ctl1=%#08x up=%#08x usfec54=%#08x fb50=%#08x max_frame=%u spare=%#08x rptlen=%#08x mingnt=%#08x l1rst=%#08x l2rst=%#08x int_mask=%#08x\n",
		sfpd_rd(SFPD_EPN_REG(SFPD_EPN_CONTROL_0)),
		sfpd_rd(SFPD_EPN_REG(SFPD_EPN_CONTROL_1)),
		sfpd_rd(SFPD_EPN_REG(SFPD_EPN_ENABLE_UPSTREAM)),
		sfpd_rd(SFPD_EPN_REG(SFPD_EPN_ENABLE_US_FEC)),
		sfpd_rd(SFPD_EPN_REG(SFPD_EPN_ENABLE_US_FEC_FB)),
		sfpd_rd(SFPD_EPN_REG(SFPD_EPN_MAX_FRAME_SIZE)),
		sfpd_rd(SFPD_EPN_REG(SFPD_EPN_SPARE_CTL)),
		sfpd_rd(SFPD_EPN_REG(SFPD_EPN_REPORT_BYTE_LEN)),
		sfpd_rd(SFPD_EPN_REG(SFPD_EPN_MIN_GRANT_SETUP)),
		sfpd_rd(SFPD_EPN_REG(SFPD_EPN_RESET_L1_ACCUM)),
		sfpd_rd(SFPD_EPN_REG(SFPD_EPN_RESET_L2_RPT_FIFO)),
		sfpd_rd(SFPD_EPN_REG(SFPD_EPN_MAIN_INT_MASK)));
	pr_info("xrdp_m3: sfp_dp: EPN onu_mac=%#08x/%#08x (link0 LO/HI) mac=%pM\n",
		sfpd_rd(SFPD_EPN_ONU_MAC_LO), sfpd_rd(SFPD_EPN_ONU_MAC_HI),
		sfp_dp_mac);
	pr_info("xrdp_m3: sfp_dp: LIF pon_ctl=%#08x iop=%#08x fec=%#08x sec=%#08x llid0=%#08x mpcp_off=%#04x\n",
		sfpd_rd(SFPD_LIF_REG(SFPD_LIF_PON_CONTROL)),
		sfpd_rd(SFPD_LIF_REG(SFPD_LIF_INTER_OP_CTL)),
		sfpd_rd(SFPD_LIF_REG(SFPD_LIF_FEC_CTL)),
		sfpd_rd(SFPD_LIF_REG(SFPD_LIF_SEC_CTL)),
		sfpd_rd(SFPD_LIF_REG(SFPD_LIF_LLID0)), lif_mpcp_off);
	pr_info("xrdp_m3: sfp_dp: XIF llid0(rd)=%#08x (fix bit0=%d)\n",
		xif_llid, !!(fix & 0x1));
	v = sfpd_rd(SFPD_EPN_REG(SFPD_EPN_MAIN_INT_STATUS));
	pr_info("xrdp_m3: sfp_dp: EPN main_int_status(rd)=%#08x\n", v);
	return 0;
}

/* ---------- flow / vport ---------- */
static int sfp_dp_flow_vport_init(void)
{
	rdd_vport_cfg_entry_t ve;
	rdd_ic_context_t dctx;
	uint32_t cntr = 0;
	bdmf_error_t rc;

	/* PON flow 0 -> vport 0 (RDD_PON_VPORT) */
	rdd_rx_flow_cfg(0, FLOW_DEST_ETH_ID, 0, RX_FLOW_CNTR_GROUP_INVLID_CNTR);
	rdd_cpu_vport_cpu_obj_set(0, 0);

	/* Default flow 0: host/trap to CPU.  ctx_index 16 avoids the five
	 * LAN contexts 0..4 used by xrdp_m3_init_flow_vport(). */
	memset(&dctx, 0, sizeof(dctx));
	rc = drv_cntr_counter_alloc(TCAM_IPTV_DEF_CNTR_GROUP_ID, &cntr);
	if (rc) {
		pr_warn("xrdp_m3: sfp_dp: def_flow counter alloc rc=%d; using cntr_id=0\n",
			(int)rc);
		cntr = 0;
	}
	dctx.action = rdpa_forward_action_host;
	dctx.trap_reason = rdpa_cpu_rx_reason_flow;
	dctx.policer = -1;
	dctx.cntr_id = cntr;
	if (xrdp_m3_m2_flow0_flow_mode())
		dctx.forw_mode = rdpa_forwarding_mode_flow;
	rdd_rx_default_flow_cfg(0, 16, &dctx);
	pr_info("xrdp_m3: sfp_dp: flow0 -> vport0, def_flow ctx_index=16 action=host forw_mode=%s cntr=%u\n",
		dctx.forw_mode == rdpa_forwarding_mode_flow ? "flow" : "pkt",
		cntr);

	/* vport 0: SA/DA lookup on, miss=ACTION_TRAP, bridge method 0. */
	memset(&ve, 0, sizeof(ve));
	rc = rdd_ag_processing_vport_cfg_entry_get(0, &ve);
	if (rc) {
		pr_err("xrdp_m3: sfp_dp: vport_cfg[0] get failed rc=%d\n", (int)rc);
		return (int)rc;
	}
	ve.sa_lookup_en = 1;
	ve.da_lookup_en = 1;
	ve.sa_lookup_miss_action = ACTION_TRAP;
	ve.da_lookup_miss_action = ACTION_TRAP;
	rc = rdd_ag_processing_vport_cfg_entry_set(0, &ve);
	if (rc) {
		pr_err("xrdp_m3: sfp_dp: vport_cfg[0] set failed rc=%d\n", (int)rc);
		return (int)rc;
	}
	rc = rdd_ag_processing_vport_cfg_table_bridge_and_vlan_lookup_method_set(0, 0);
	if (rc)
		pr_warn("xrdp_m3: sfp_dp: vport0 bridge_method set rc=%d\n", (int)rc);
	pr_info("xrdp_m3: sfp_dp: vport0 cfg sa_en=%u da_en=%u sa_miss=%u da_miss=%u\n",
		(unsigned)ve.sa_lookup_en, (unsigned)ve.da_lookup_en,
		(unsigned)ve.sa_lookup_miss_action,
		(unsigned)ve.da_lookup_miss_action);
	return 0;
}

/* ---------- RX demux ---------- */
bool xrdp_m3_sfp_rx_demux(unsigned int ring_id,
			  const rdpa_cpu_rx_info_t *info, bool from_napi)
{
	struct xrdp_m3_sfp_priv *priv = sfp_priv;
	struct net_device *dev;
	struct sk_buff *skb;
	const u8 *data;
	u32 size;

	if (!priv || !READ_ONCE(sfp_dp_ready) || !READ_ONCE(priv->up))
		return false;
	/* PON vport 0 is owned by m3sfp0; LAN vports 1..5 stay with m3lanN. */
	if (info->vport != 0)
		return false;
	if (!info->data) {
		atomic64_inc(&priv->rx_dropped);
		return true;
	}
	size = info->size;
	if (info->data_offset > SFP_DP_PKTBUF_SIZE ||
	    size > SFP_DP_PKTBUF_SIZE - info->data_offset ||
	    size < ETH_HLEN || size > SFP_DP_MAX_FRAME) {
		atomic64_inc(&priv->rx_dropped);
		goto recycle;
	}
	dev = priv->dev;
	skb = netdev_alloc_skb(dev, size + NET_IP_ALIGN);
	if (!skb) {
		atomic64_inc(&priv->rx_dropped);
		goto recycle;
	}
	skb_reserve(skb, NET_IP_ALIGN);
	data = (const u8 *)info->data + info->data_offset;
	skb_put_data(skb, data, size);
	skb->dev = dev;
	skb->ip_summed = CHECKSUM_NONE;
	skb->protocol = eth_type_trans(skb, dev);
	if (skb->pkt_type == PACKET_MULTICAST ||
	    skb->pkt_type == PACKET_BROADCAST)
		atomic64_inc(&priv->rx_multicast);
	atomic64_inc(&priv->rx_packets);
	atomic64_add(size, &priv->rx_bytes);
	if (from_napi)
		netif_receive_skb(skb);
	else
		netif_rx(skb);
recycle:
	rdp_recycle_buf_to_feed(PDATA_TO_PFKBUFF(info->data, BCM_PKT_HEADROOM));
	return true;
}

/* ---------- netdev register / unregister ---------- */
static int sfp_dp_netdev_init(void)
{
	struct net_device *dev;
	struct xrdp_m3_sfp_priv *priv;
	int rc;

	if (sfp_priv)
		return 0;
	dev = alloc_etherdev(sizeof(*priv));
	if (!dev)
		return -ENOMEM;
	priv = netdev_priv(dev);
	priv->dev = dev;
	priv->up = false;
	atomic64_set(&priv->rx_packets, 0);
	atomic64_set(&priv->rx_bytes, 0);
	atomic64_set(&priv->rx_multicast, 0);
	atomic64_set(&priv->rx_dropped, 0);
	atomic64_set(&priv->tx_packets, 0);
	atomic64_set(&priv->tx_bytes, 0);
	atomic64_set(&priv->tx_dropped, 0);
	atomic64_set(&priv->tx_errors, 0);

	strscpy(dev->name, SFP_DP_NAME, IFNAMSIZ);
	sfp_dp_mac_init();
	eth_hw_addr_set(dev, sfp_dp_mac);
	dev->addr_assign_type = NET_ADDR_RANDOM;
	dev->netdev_ops = &xrdp_m3_sfp_nd_ops;
	dev->min_mtu = 68;
	dev->max_mtu = 1500;
	dev->mtu = 1500;
	dev->needs_free_netdev = true;

	/* Publish before register_netdev so bridge/netdev notifiers triggered
	 * during registration can map the device back to vport0. */
	sfp_priv = priv;
	rc = register_netdev(dev);
	if (rc) {
		pr_err("xrdp_m3: sfp_dp: register_netdev(%s) failed rc=%d\n",
		       SFP_DP_NAME, rc);
		sfp_priv = NULL;
		free_netdev(dev);
		return rc;
	}
	netif_carrier_off(dev);
	pr_info("xrdp_m3: sfp_dp: %s registered mac=%pM mtu=%u (sfp_tx_path=%d us_q=%d tx_ready=%d)\n",
		dev->name, dev->dev_addr, dev->mtu, READ_ONCE(sfp_tx_path),
		sfp_us_q, (int)READ_ONCE(sfp_tx_ready));
	return 0;
}

struct net_device *xrdp_m3_sfp_netdev_get(void)
{
	return sfp_priv ? sfp_priv->dev : NULL;
}

static void sfp_dp_netdev_exit(void)
{
	if (!sfp_priv)
		return;
	pr_info("xrdp_m3: sfp_dp: unregister %s rx_pkts=%lld rx_bytes=%lld rx_drop=%lld tx_pkts=%lld tx_bytes=%lld tx_drop=%lld tx_err=%lld\n",
		sfp_priv->dev->name,
		(long long)atomic64_read(&sfp_priv->rx_packets),
		(long long)atomic64_read(&sfp_priv->rx_bytes),
		(long long)atomic64_read(&sfp_priv->rx_dropped),
		(long long)atomic64_read(&sfp_priv->tx_packets),
		(long long)atomic64_read(&sfp_priv->tx_bytes),
		(long long)atomic64_read(&sfp_priv->tx_dropped),
		(long long)atomic64_read(&sfp_priv->tx_errors));
	unregister_netdev(sfp_priv->dev);
	sfp_priv = NULL;
	sfp_dp_ready = false;
}

/* ---------- p200 PON RX diagnostics (read-only, diag-gated) ---------- */
static bool sfpd_bbh_pon_mapped(void)
{
	return BBH_RX_ADDRS[BBH_ID_PON] != 0 &&
	       (BBH_RX_ADDRS[BBH_ID_PON] >> 48) == 0xffff;
}

static u32 sfpd_bbh_rd(unsigned long base, u32 off)
{
	return readl((void __iomem *)(base + off));
}

void xrdp_m3_sfp_dp_diag(const char *tag)
{
	u32 lif_pon, lif_iop, lif_fec, lif_sec, lif_int, lif_llid;
	u32 lif_good, lif_mpcp_frm, lif_err, lif_crc8, lif_under, lif_over;
	u32 lif_line;
	u32 epn_ctl0, epn_ctl1, epn_up, epn_upfb, epn_usfec, epn_spare;
	u32 epn_rptlen, epn_mingnt, epn_l1rst, epn_l2rst, epn_intst, epn_intmask;
	u32 epn_onulo, epn_onuhi;
	u32 xif_ctl, xif_llid, xif_mac, xif_sec;
	u32 xpcs_int, fr_ctl, fec_ctl, st, fr_state, misbrst;
	u32 nqin, nqout, cwfail, cwtot, corlo, corhi, idle_good, idle_err;
	u32 txctl, txmac;

	if (!READ_ONCE(sfp_dp))
		return;
	if (sfp_dp_epon_map())
		return;

	/* LIF state + RX counters */
	lif_pon = sfpd_rd(SFPD_LIF_REG(SFPD_LIF_PON_CONTROL));
	lif_iop = sfpd_rd(SFPD_LIF_REG(SFPD_LIF_INTER_OP_CTL));
	lif_fec = sfpd_rd(SFPD_LIF_REG(SFPD_LIF_FEC_CTL));
	lif_sec = sfpd_rd(SFPD_LIF_REG(SFPD_LIF_SEC_CTL));
	lif_int = sfpd_rd(SFPD_LIF_REG(SFPD_LIF_INT_STATUS));
	lif_llid = sfpd_rd(SFPD_LIF_REG(SFPD_LIF_LLID0));
	lif_good = sfpd_rd(SFPD_LIF_REG(SFPD_LIF_AGG_GOOD_FRM));
	lif_mpcp_frm = sfpd_rd(SFPD_LIF_REG(SFPD_LIF_AGG_MPCP_FRM));
	lif_err = sfpd_rd(SFPD_LIF_REG(SFPD_LIF_AGG_ERR_FRM));
	lif_crc8 = sfpd_rd(SFPD_LIF_REG(SFPD_LIF_AGG_CRC8_FRM));
	lif_under = sfpd_rd(SFPD_LIF_REG(SFPD_LIF_AGG_UNDERSZ_FRM));
	lif_over = sfpd_rd(SFPD_LIF_REG(SFPD_LIF_AGG_OVERSZ_FRM));
	lif_line = sfpd_rd(SFPD_LIF_REG(SFPD_LIF_RX_LINE_CODE_ERR));
	pr_info("xrdp_m3: sfp_diag[%s] LIF pon=%#08x iop=%#08x fec=%#08x sec=%#08x int=%#08x llid0=%#08x mpcp_off=%#08x\n",
		tag, lif_pon, lif_iop, lif_fec, lif_sec, lif_int, lif_llid,
		sfpd_rd(SFPD_LIF_REG(SFPD_LIF_SEC_UP_MPCP_OFF)));
	pr_info("xrdp_m3: sfp_diag[%s] LIF RX agg_good=%u agg_mpcp=%u agg_err=%u undersz=%u oversz=%u crc8=%u line_err=%u\n",
		tag, lif_good, lif_mpcp_frm, lif_err, lif_under, lif_over,
		lif_crc8, lif_line);

	/* EPN state */
	epn_ctl0 = sfpd_rd(SFPD_EPN_REG(SFPD_EPN_CONTROL_0));
	epn_ctl1 = sfpd_rd(SFPD_EPN_REG(SFPD_EPN_CONTROL_1));
	epn_up = sfpd_rd(SFPD_EPN_REG(SFPD_EPN_ENABLE_UPSTREAM));
	epn_usfec = sfpd_rd(SFPD_EPN_REG(SFPD_EPN_ENABLE_US_FEC));
	epn_upfb = sfpd_rd(SFPD_EPN_REG(SFPD_EPN_ENABLE_US_FEC_FB));
	epn_spare = sfpd_rd(SFPD_EPN_REG(SFPD_EPN_SPARE_CTL));
	epn_rptlen = sfpd_rd(SFPD_EPN_REG(SFPD_EPN_REPORT_BYTE_LEN));
	epn_mingnt = sfpd_rd(SFPD_EPN_REG(SFPD_EPN_MIN_GRANT_SETUP));
	epn_l1rst = sfpd_rd(SFPD_EPN_REG(SFPD_EPN_RESET_L1_ACCUM));
	epn_l2rst = sfpd_rd(SFPD_EPN_REG(SFPD_EPN_RESET_L2_RPT_FIFO));
	epn_intst = sfpd_rd(SFPD_EPN_REG(SFPD_EPN_MAIN_INT_STATUS));
	epn_intmask = sfpd_rd(SFPD_EPN_REG(SFPD_EPN_MAIN_INT_MASK));
	epn_onulo = sfpd_rd(SFPD_EPN_ONU_MAC_LO);
	epn_onuhi = sfpd_rd(SFPD_EPN_ONU_MAC_HI);
	pr_info("xrdp_m3: sfp_diag[%s] EPN ctl0=%#08x ctl1=%#08x up=%#08x fb50=%#08x usfec54=%#08x spare=%#08x rptlen=%#08x mingnt=%#08x l1rst=%#08x l2rst=%#08x int_st=%#08x int_mask=%#08x\n",
		tag, epn_ctl0, epn_ctl1, epn_up, epn_upfb, epn_usfec,
		epn_spare, epn_rptlen, epn_mingnt, epn_l1rst, epn_l2rst,
		epn_intst, epn_intmask);
	pr_info("xrdp_m3: sfp_diag[%s] EPN onu_mac=%#08x/%#08x (link0 LO/HI)\n",
		tag, epn_onulo, epn_onuhi);

	/* XIF state + counters */
	xif_ctl = sfpd_rd(SFPD_XIF_REG(SFPD_XIF_CTL));
	xif_llid = sfpd_rd(SFPD_XIF_REG(SFPD_XIF_LLID0));
	xif_mac = sfpd_rd(SFPD_XIF_REG(SFPD_XIF_MAC_MODE));
	xif_sec = sfpd_rd(SFPD_XIF_REG(SFPD_XIF_SEC_CTL));
	pr_info("xrdp_m3: sfp_diag[%s] XIF ctl=%#08x llid0=%#08x mac_mode=%#08x sec=%#08x pmc_rx=%u xpn_data=%u xpn_mpcp=%u xpn_oam=%u xpn_ovs=%u sec_abort=%u\n",
		tag, xif_ctl, xif_llid, xif_mac, xif_sec,
		sfpd_rd(SFPD_XIF_REG(SFPD_XIF_PMC_RX_CNT)),
		sfpd_rd(SFPD_XIF_REG(SFPD_XIF_XPN_DATA_FRM_CNT)),
		sfpd_rd(SFPD_XIF_REG(SFPD_XIF_XPN_MPCP_FRM_CNT)),
		sfpd_rd(SFPD_XIF_REG(SFPD_XIF_XPN_OAM_FRM_CNT)),
		sfpd_rd(SFPD_XIF_REG(SFPD_XIF_XPN_OVERSIZE_FRM_CNT)),
		sfpd_rd(SFPD_XIF_REG(SFPD_XIF_SEC_ABORT_FRM_CNT)));

	/* XPCSRX / XPCSTX state + counters */
	xpcs_int = sfpd_rd(SFPD_XPCSRX_REG(SFPD_XPCSRX_INT_STAT));
	fr_ctl = sfpd_rd(SFPD_XPCSRX_REG(SFPD_XPCSRX_RX_FRAMER_CTL));
	fec_ctl = sfpd_rd(SFPD_XPCSRX_REG(SFPD_XPCSRX_RX_FEC_CTL));
	st = sfpd_rd(SFPD_XPCSRX_REG(SFPD_XPCSRX_STATUS));
	fr_state = sfpd_rd(SFPD_XPCSRX_REG(SFPD_XPCSRX_FRAMER_STATE));
	misbrst = sfpd_rd(SFPD_XPCSRX_REG(SFPD_XPCSRX_MISBRST_CNT));
	nqin = sfpd_rd(SFPD_XPCSRX_REG(SFPD_XPCSRX_FEC_NQUE_IN));
	nqout = sfpd_rd(SFPD_XPCSRX_REG(SFPD_XPCSRX_FEC_NQUE_OUT));
	cwfail = sfpd_rd(SFPD_XPCSRX_REG(SFPD_XPCSRX_FEC_CW_FAIL));
	cwtot = sfpd_rd(SFPD_XPCSRX_REG(SFPD_XPCSRX_FEC_CW_TOT));
	corlo = sfpd_rd(SFPD_XPCSRX_REG(SFPD_XPCSRX_FEC_CORRECT_LO));
	corhi = sfpd_rd(SFPD_XPCSRX_REG(SFPD_XPCSRX_FEC_CORRECT_HI));
	idle_good = sfpd_rd(SFPD_XPCSRX_REG(SFPD_XPCSRX_IDLE_GOOD_PKT));
	idle_err = sfpd_rd(SFPD_XPCSRX_REG(SFPD_XPCSRX_IDLE_ERR_PKT));
	pr_info("xrdp_m3: sfp_diag[%s] XPCSRX int=%#08x fr_ctl=%#08x fec_ctl=%#08x status=%#08x cwlock=%u cwloss=%u state=%#08x misbrst=%u idle_good=%u idle_err=%u fec_nq=%u/%u cw_fail=%u cw_tot=%u fec_cor=%u/%u\n",
		tag, xpcs_int, fr_ctl, fec_ctl, st,
		!!(st & SFPD_XPCSRX_STATUS_CWLOCK), !!(st & BIT(6)),
		fr_state, misbrst, idle_good, idle_err, nqin, nqout, cwfail,
		cwtot, corlo, corhi);
	txctl = sfpd_rd(SFPD_XPCSTX_REG(SFPD_XPCSTX_TX_CONTROL));
	txmac = sfpd_rd(SFPD_XPCSTX_REG(SFPD_XPCSTX_TX_MAC_MODE));
	pr_info("xrdp_m3: sfp_diag[%s] XPCSTX ctl=%#08x mac_mode=%#08x\n",
		tag, txctl, txmac);

	/* PON BBH_RX[8] configuration + PM counters (getter + raw readback) */
	if (READ_ONCE(sfp_bbh_ready) && sfpd_bbh_pon_mapped()) {
		bbh_rx_config cfg;
		bbh_rx_counters_t cnt;
		bdmf_boolean pkten = 0, sbpmen = 0, macmode = 0, gponmode = 0;
		bdmf_boolean pat_en = 0, exc_en = 0;
		unsigned long base = BBH_RX_ADDRS[BBH_ID_PON];
		int crc;

		memset(&cfg, 0, sizeof(cfg));
		memset(&cnt, 0, sizeof(cnt));
		crc = drv_bbh_rx_configuration_get(BBH_ID_PON, &cfg);
		drv_bbh_rx_get_stat(BBH_ID_PON, &cnt);
		ag_drv_bbh_rx_general_configuration_enable_get(BBH_ID_PON,
							      &pkten, &sbpmen);
		ag_drv_bbh_rx_mac_mode_get(BBH_ID_PON, &macmode, &gponmode);
		ag_drv_bbh_rx_pattern_en_get(BBH_ID_PON, &pat_en);
		ag_drv_bbh_rx_exc_en_get(BBH_ID_PON, &exc_en);
		pr_info("xrdp_m3: sfp_diag[%s] BBH_RX[8] get_rc=%d pkten=%u sbpmen=%u mac=%u/gpon=%u pat_en=%u exc_en=%u viq=%u/%u disp_bb=%u sbpm_bb=%u sop=%u flowth=%u crc_omit=%u excl(ploam=%u prio3=%u pause=%u pfc=%u ctrl=%u) min=%u/%u/%u/%u max=%u/%u/%u/%u\n",
			tag, crc, (unsigned)pkten, (unsigned)sbpmen,
			(unsigned)macmode, (unsigned)gponmode,
			(unsigned)pat_en, (unsigned)exc_en,
			(unsigned)cfg.normal_viq, (unsigned)cfg.excl_viq,
			(unsigned)cfg.disp_bb_id, (unsigned)cfg.sbpm_bb_id,
			(unsigned)cfg.sop_offset, (unsigned)cfg.per_flow_th,
			(unsigned)cfg.crc_omit_dis,
			(unsigned)cfg.excl_cfg.ploam_en,
			(unsigned)cfg.excl_cfg.user_prio3_en,
			(unsigned)cfg.excl_cfg.pause_en,
			(unsigned)cfg.excl_cfg.pfc_en,
			(unsigned)cfg.excl_cfg.ctrl_en,
			(unsigned)cfg.min_pkt_size[0],
			(unsigned)cfg.min_pkt_size[1],
			(unsigned)cfg.min_pkt_size[2],
			(unsigned)cfg.min_pkt_size[3],
			(unsigned)cfg.max_pkt_size[0],
			(unsigned)cfg.max_pkt_size[1],
			(unsigned)cfg.max_pkt_size[2],
			(unsigned)cfg.max_pkt_size[3]);
		pr_info("xrdp_m3: sfp_diag[%s] BBH_RX[8] pattern data=%#08x/%#08x mask=%#08x/%#08x off=%u\n",
			tag, cfg.pattern_recog.patterndatalsb,
			cfg.pattern_recog.patterndatamsb,
			cfg.pattern_recog.patternmasklsb,
			cfg.pattern_recog.patternmaskmsb,
			(unsigned)cfg.pattern_recog.pattenoffset);
		pr_info("xrdp_m3: sfp_diag[%s] BBH_RX[8] PM inpkt=%u crc=%u short=%u long=%u no_sbpm=%u disp_cong=%u no_sdma=%u ploam_nosdma=%u ploam_cong=%u err(crc_ploam=%u third_flow=%u sop_sop=%u nosbpm_ploam=%u)\n",
			tag, cnt.pm_counters.inpkt, cnt.pm_counters.crc_err,
			cnt.pm_counters.too_short, cnt.pm_counters.too_long,
			cnt.pm_counters.no_sbpm_sbn, cnt.pm_counters.disp_cong,
			cnt.pm_counters.no_sdma_cd,
			cnt.pm_counters.ploam_no_sdma_cd,
			cnt.pm_counters.ploam_disp_cong,
			cnt.error_counter.crc_err_ploam,
			cnt.error_counter.third_flow,
			cnt.error_counter.sop_after_sop,
			cnt.error_counter.no_sbpm_bn_ploam);
		pr_info("xrdp_m3: sfp_diag[%s] BBH_RX[8] raw@%#lx bbhcfg=%#08x dispviq=%#08x patlsb=%#08x patmsb=%#08x masklsb=%#08x maskmsb=%#08x exclq=%#08x enable=%#08x macmode=%#08x inpkt=%#08x dispcong=%#08x nosbpm=%#08x nosdma=%#08x\n",
			tag, base,
			sfpd_bbh_rd(base, SFPD_BBH_BBCFG),
			sfpd_bbh_rd(base, SFPD_BBH_DISPVIQ),
			sfpd_bbh_rd(base, SFPD_BBH_PATLSB),
			sfpd_bbh_rd(base, SFPD_BBH_PATMSB),
			sfpd_bbh_rd(base, SFPD_BBH_MASKLSB),
			sfpd_bbh_rd(base, SFPD_BBH_MASKMSB),
			sfpd_bbh_rd(base, SFPD_BBH_EXCLQCFG),
			sfpd_bbh_rd(base, SFPD_BBH_ENABLE),
			sfpd_bbh_rd(base, SFPD_BBH_MACMODE),
			sfpd_bbh_rd(base, SFPD_BBH_INPKT),
			sfpd_bbh_rd(base, SFPD_BBH_DISPCONG),
			sfpd_bbh_rd(base, SFPD_BBH_NOSBPMSBN),
			sfpd_bbh_rd(base, SFPD_BBH_NOSDMACD));
	} else {
		pr_info("xrdp_m3: sfp_diag[%s] BBH_RX[8] not initialized/mapped (sfp_bbh_ready=%d)\n",
			tag, (int)READ_ONCE(sfp_bbh_ready));
	}

	/* Dispatcher VIQ8 (normal) / VIQ17 (exclusive) compact readout */
	{
		uint32_t vq_en = 0;
		uint16_t cr8 = 0, cr17 = 0, trgt8 = 0, trgt17 = 0;
		uint8_t bb8 = 0, bb17 = 0;
		bdmf_boolean d8 = 0, d17 = 0;
		int rc8, rc17;

		ag_drv_dsptchr_reorder_cfg_vq_en_get(&vq_en);
		rc8 = ag_drv_dsptchr_credit_cnt_get(8, &cr8);
		ag_drv_dsptchr_queue_mapping_q_dest_get(8, &d8);
		ag_drv_dsptchr_queue_mapping_crdt_cfg_get(8, &bb8, &trgt8);
		rc17 = ag_drv_dsptchr_credit_cnt_get(17, &cr17);
		ag_drv_dsptchr_queue_mapping_q_dest_get(17, &d17);
		ag_drv_dsptchr_queue_mapping_crdt_cfg_get(17, &bb17, &trgt17);
		pr_info("xrdp_m3: sfp_diag[%s] DISP vq_en=%#010x viq8=%u/17=%u viq8(credit=%u bb=%u trgt=%u dest=%u rc=%d) viq17(credit=%u bb=%u trgt=%u dest=%u rc=%d)\n",
			tag, vq_en, !!(vq_en & BIT(8)), !!(vq_en & BIT(17)),
			cr8, (unsigned)bb8, trgt8, (unsigned)d8, rc8,
			cr17, (unsigned)bb17, trgt17, (unsigned)d17, rc17);
	}

	/* p201 US TX path: flow0/QoS/US TM/basic sched/BBH_TX[8] flow2port */
	{
		rdd_bbh_queue_descriptor_t bhq;
		rdd_tm_info ti, tbs;
		bbh_tx_debug_counters bcnt;
		bdmf_boolean q_en = 0;
		u8 quantum = 0, first_q = 0xff, fifo_sz = 0;
		u16 bbdest = 0;
		u32 f2p_w = 0;
		u8 f2p_a = 0, pdempty = 0xff, usflow = 0;
		bdmf_boolean f2p_cmd = 0;
		void __iomem *tfb;
		int us_start = drv_qm_get_us_start();
		int us_end = drv_qm_get_us_end();

		memset(&bhq, 0, sizeof(bhq));
		memset(&ti, 0, sizeof(ti));
		memset(&tbs, 0, sizeof(tbs));
		memset(&bcnt, 0, sizeof(bcnt));
		rdd_ag_us_tm_bbh_queue_descriptor_get(SFPD_US_BBH_QUEUE, &bhq);
		rdd_ag_us_tm_first_queue_mapping_get(&first_q);
		rdd_ag_us_tm_bb_destination_table_get(&bbdest);
		rdd_ag_us_tm_bbh_tx_fifo_size_get(&fifo_sz);
		if (sfp_us_q >= us_start && sfp_us_q <= us_end) {
			rdd_ag_us_tm_scheduling_queue_table_enable_get(
				(u32)(sfp_us_q - us_start), &q_en);
			rdd_ag_us_tm_scheduling_queue_table_quantum_number_get(
				(u32)(sfp_us_q - us_start), &quantum);
		}
		rdd_tm_debug_get(rdpa_dir_us, SFPD_US_BBH_QUEUE, &ti);
		rdd_tm_debug_bs_get(rdpa_dir_us, 0, &tbs);
		ag_drv_bbh_tx_wan_configurations_flow2port_get(BBH_TX_WAN_ID,
							       &f2p_w, &f2p_a,
							       &f2p_cmd);
		ag_drv_bbh_tx_debug_counters_get(BBH_TX_WAN_ID, &bcnt);
		ag_drv_bbh_tx_wan_configurations_pdempty_get(BBH_TX_WAN_ID,
							     &pdempty);
		tfb = ioremap(0x82241e00UL, 0x200);
		if (tfb) {
			/* RDD_TX_FLOW_ENTRY: 1 byte; US flow 0 (WANBIT=0) is 0x00. */
			usflow = readb(tfb + 0x000);
			iounmap(tfb);
		}
		pr_info("xrdp_m3: sfp_diag[%s] TX path=%d ready=%d us_q=%d us_range=%d..%d ds_start=%d txflow0_raw=%#02x(valid=%u qos_ptr=%u)\n",
			tag, READ_ONCE(sfp_tx_path), (int)READ_ONCE(sfp_tx_ready),
			sfp_us_q, us_start, us_end, drv_qm_get_ds_start(),
			usflow, usflow >> 7, usflow & 0x7f);
		pr_info("xrdp_m3: sfp_diag[%s] US_TM q_en=%u quantum=%u first_q_map=%u bbdest=%#x fifo_sz=%u bbhq[8]:sched=%u type=%u bs0(enable=%u exist=%u sched_idx=%u dwrr=%u) tmd(enable=%u bs_exist=%u)\n",
			tag, (unsigned)q_en, quantum, (unsigned)first_q, bbdest,
			fifo_sz, (unsigned)bhq.scheduler_index,
			(unsigned)bhq.scheduler_type, (unsigned)tbs.enable,
			(unsigned)tbs.bs_exist, (unsigned)tbs.sched_index,
			(unsigned)tbs.dwrr_offset, (unsigned)ti.enable,
			(unsigned)ti.bs_exist);
		pr_info("xrdp_m3: sfp_diag[%s] BBH_TX[%u] flow2port(wdata=%#x a=%u cmd=%u) pdempty=%u cnt(srampkt=%u ddrpkt=%u srampd=%u ddrpd=%u pddrop=%u stsdrop=%u msgdrop=%u lenerr=%u aggrlenerr=%u getnextnull=%u stscnt=%u msgcnt=%u flshpkts=%u)\n",
			tag, BBH_TX_WAN_ID, f2p_w, (unsigned)f2p_a,
			(unsigned)f2p_cmd, (unsigned)pdempty,
			bcnt.srampkt, bcnt.ddrpkt, bcnt.srampd, bcnt.ddrpd,
			(unsigned)bcnt.pddrop, (unsigned)bcnt.stsdrop,
			(unsigned)bcnt.msgdrop, (unsigned)bcnt.lenerr,
			(unsigned)bcnt.aggrlenerr, bcnt.getnextnull,
			(unsigned)bcnt.stscnt, (unsigned)bcnt.msgcnt,
			bcnt.flshpkts);
		if (sfp_priv)
			pr_info("xrdp_m3: sfp_diag[%s] TX netdev tx_pkts=%lld tx_bytes=%lld tx_drop=%lld tx_err=%lld\n",
				tag,
				(long long)atomic64_read(&sfp_priv->tx_packets),
				(long long)atomic64_read(&sfp_priv->tx_bytes),
				(long long)atomic64_read(&sfp_priv->tx_dropped),
				(long long)atomic64_read(&sfp_priv->tx_errors));
	}
}

/* ---------- entry points ---------- */
int xrdp_m3_sfp_dp_init(const char *pon_mode)
{
	bool is_1g;
	u32 rc;
	int mask;
	int mrc;

	if (!sfp_dp)
		return 0;
	if (pon_mode && !strcmp(pon_mode, "ae10"))
		is_1g = false;
	else if (pon_mode && !strcmp(pon_mode, "ae1"))
		is_1g = true;
	else {
		pr_warn("xrdp_m3: sfp_dp: pon_mode=%s is not ae10|ae1; skipping PON data path\n",
			pon_mode ? pon_mode : "(null)");
		return -EINVAL;
	}
	mask = sfp_dp_mask;
	WRITE_ONCE(sfp_bbh_ready, false);
	sfp_dp_mac_init();

	pr_info("xrdp_m3: sfp_dp: p200 PON data path start mode=%s mask=%#x fix_mask=%#x rx_path=%d tx_path=%d diag=%d\n",
		pon_mode, mask, READ_ONCE(sfp_fix_mask), READ_ONCE(sfp_rx_path),
		READ_ONCE(sfp_tx_path), READ_ONCE(sfp_dp_diag));

	/* Make the proprietary stubs describe the AE link to GPL init code. */
	WRITE_ONCE(xrdp_m3_sfp_ae_mode, 1);
	WRITE_ONCE(xrdp_m3_sfp_ae_1g, is_1g ? 1 : 0);

	if (mask & 0x4) {
		mrc = sfp_dp_epn_lif_up(is_1g);
		if (mrc) {
			pr_warn("xrdp_m3: sfp_dp: EPN/LIF up failed rc=%d\n", mrc);
			return mrc;
		}
	} else {
		pr_info("xrdp_m3: sfp_dp: mask bit2=0 skip EPN/LIF\n");
	}

	if (mask & 0x2) {
		/* Existing LAN data_path_init() state is intact; fiber only adds
		 * PON BBH(8)/QM group1/dispatcher VIQ8+17/RNR wantype + tc/fc cfg. */
		rc = data_path_init_fiber(is_1g ? MAC_TYPE_EPON : MAC_TYPE_XEPON);
		pr_info("xrdp_m3: sfp_dp: data_path_init_fiber(%s) rc=%u\n",
			is_1g ? "MAC_TYPE_EPON" : "MAC_TYPE_XEPON", rc);
		if (rc) {
			pr_warn("xrdp_m3: sfp_dp: data_path_init_fiber failed rc=%u\n", rc);
			return -(int)rc;
		}
		if (READ_ONCE(sfp_rx_path)) {
			ag_drv_bbh_rx_exc_en_set(BBH_ID_PON, 1);
			pr_info("xrdp_m3: sfp_dp: BBH_RX_WAN exc_en=1 (exclusive VIQ17 group1/core1)\n");
		} else {
			ag_drv_bbh_rx_exc_en_set(BBH_ID_PON, 0);
			pr_info("xrdp_m3: sfp_dp: BBH_RX_WAN exc_en=0 (normal VIQ8 group0/core4)\n");
		}
		WRITE_ONCE(sfp_bbh_ready, true);
	} else {
		pr_info("xrdp_m3: sfp_dp: mask bit1=0 skip data_path_init_fiber\n");
	}

	if (mask & 0x1) {
		mrc = sfp_dp_flow_vport_init();
		if (mrc) {
			pr_warn("xrdp_m3: sfp_dp: flow/vport init rc=%d\n", mrc);
			return mrc;
		}
	} else {
		pr_info("xrdp_m3: sfp_dp: mask bit0=0 skip flow/vport\n");
	}

	WRITE_ONCE(sfp_dp_ready, true);
	if (mask & 0x8) {
		mrc = sfp_dp_netdev_init();
		if (mrc) {
			pr_warn("xrdp_m3: sfp_dp: netdev init rc=%d (RX demux inactive)\n", mrc);
			return mrc;
		}
	} else {
		pr_info("xrdp_m3: sfp_dp: mask bit3=0 skip netdev\n");
	}
	if (READ_ONCE(sfp_tx_path)) {
		mrc = sfp_dp_us_tx_setup();
		if (mrc) {
			WRITE_ONCE(sfp_tx_ready, false);
			pr_warn("xrdp_m3: sfp_dp: US TX setup failed rc=%d (m3sfp0 TX will drop; RX unaffected)\n",
				mrc);
		}
	} else {
		pr_info("xrdp_m3: sfp_dp: sfp_tx_path=0 (US TX disabled, TX drop; p200-equivalent)\n");
	}
	pr_info("xrdp_m3: sfp_dp: init done mode=%s mask=%#x ready=%d tx_path=%d tx_ready=%d us_q=%d\n",
		pon_mode, mask, (int)READ_ONCE(sfp_dp_ready),
		READ_ONCE(sfp_tx_path), (int)READ_ONCE(sfp_tx_ready), sfp_us_q);
	if (READ_ONCE(sfp_dp_diag))
		xrdp_m3_sfp_dp_diag("init");
	return 0;
}

void xrdp_m3_sfp_dp_exit(void)
{
	sfp_dp_netdev_exit();
	WRITE_ONCE(sfp_tx_ready, false);
	sfp_us_q = -1;
	WRITE_ONCE(sfp_dp_ready, false);
	WRITE_ONCE(sfp_bbh_ready, false);
	WRITE_ONCE(xrdp_m3_sfp_ae_mode, 0);
	WRITE_ONCE(xrdp_m3_sfp_ae_1g, 0);
	if (sfp_epon) {
		iounmap(sfp_epon);
		sfp_epon = NULL;
	}
}
