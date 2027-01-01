// SPDX-License-Identifier: GPL-2.0
/*
 * M3 staged XRDP/RDD CPU-RX bring-up probe for BGW320-505 (BCM6858).
 *
 * Stages (module parameter stage=, read-only unless noted):
 *   0 (default): read-only precheck, exactly like M1/M2.
 *   1: software-only RU block remap; no register write.
 *   2: BPCM power/reset + VPB credits; requires enable_writes=1.
 *   3: M2 full bring-up (power/reset, remap, data_path_init + tokens) and
 *      then M3 CPU-RX setup: reason->TC, TC->RXQ, VPORT->CPU_OBJ, data
 *      ring 0 + feed ring 16, GIC IRQ mapping, RNR IER/ISR, ISR drain and
 *      buffer recycle; ends with LPORT/EGPHY bring-up (EEE off, MTU set,
 *      PHY link-cfg) and read-only diagnostics.  Optional CPU-TX (off by
 *      default): tx_test>0 and/or tx_auto_reply=1 programs the DS TM queue
 *      for tx_port and sends via an FPM buffer + QM doorbell.  Requires
 *      enable_writes=1.
 *   4: read-only diagnostics only (software remap + LPORT/XLMAC/XLIF/
 *      BBH_RX/table/stats reads; no hardware writes, no enable_writes).
 *   5: RX repair after a prior stage3 in the same boot; never on cold boot
 *      and does not run TX setup or LPORT/PHY bring-up.  Requires
 *      enable_writes=1.
 *
 * Stage 3 DOES write hardware and allocates DMA/BPM buffers and an IRQ.
 * Hardware rollback needs reboot/power-cycle; exit masks the RNR IRQ bit
 * and frees the IRQ but does NOT destroy the rings or undo data_path_init
 * (single load per boot is the intended test model).  No eMMC access.
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/moduleparam.h>
#include <linux/types.h>
#include <linux/io.h>
#include <linux/errno.h>
#include <linux/string.h>
#include <linux/fs.h>
#include <linux/debugfs.h>
#include <linux/uaccess.h>
#include <linux/delay.h>
#include <linux/ktime.h>
#include <linux/stddef.h>
#include <linux/workqueue.h>
#include <linux/mutex.h>
#include <linux/kthread.h>
#include <linux/wait.h>
#include <linux/sched.h>
#include <linux/jiffies.h>
#include <linux/kstrtox.h>
#include <linux/swab.h>
#include <linux/byteorder/generic.h>
#include <generated/utsrelease.h>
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
#include "xrdp_drv_rnr_quad_ag.h"
#include <linux/interrupt.h>
#include <linux/of.h>
#include <linux/of_irq.h>
#include <linux/irq.h>
#include <linux/atomic.h>
#include <linux/etherdevice.h>
#include <linux/rtnetlink.h>
#include <net/switchdev.h>
#include <dt-bindings/interrupt-controller/arm-gic.h>
#include <dt-bindings/interrupt-controller/irq.h>
#include "rdp_cpu_ring.h"
#include "rdp_mm.h"
#include "rdp_drv_proj_cntr.h"
#include "rdd_cpu_rx.h"
#include "rdd_cpu_tx.h"
#include "rdd_basic_scheduler.h"
#include "rdd_scheduling.h"
#include "rdp_drv_qm.h"
#include "xrdp_drv_dqm_ag.h"
#include "rdd_ag_cpu_rx.h"
#include "rdd_common.h"
#include "rdd_ag_processing.h"
#include "rdd_bridge.h"
#include "rdd_ingress_filter.h"
#include "rdd_qos_mapper.h"
#include "rdp_drv_hash.h"
#include "xrdp_drv_ubus_slv_ag.h"
#include "xrdp_drv_xlif_rx_if_ag.h"
#include "rdp_drv_bbh_rx.h"
#include "xrdp_drv_rnr_regs_ag.h"
#include "xrdp_drv_dsptchr_ag.h"
#include "xrdp_drv_psram_ag.h"
#include "xrdp_drv_bbh_tx_ag.h"
#include "rdd_tcam_ic.h"
#include "rdd_tuple_lkp.h"
#include "rdd_ip_class.h"
#include "rdp_drv_natc.h"
#include "rdp_drv_cntr.h"
#include "rdp_drv_tcam.h"
#include "rdp_drv_rnr.h"
/* DUAL/GPL 4.1 PHY framework headers; compile-time -I from the vendor SDK only. */
#include "bus_drv.h"
#include "phy_drv.h"

#include "xrdp_m3_netdev.h"
#include "xrdp_m3_sfp_dp.h"

#define XRD_M3_VERSION "m3-2027-01-01-p225"

/* BPCM layout for XRDP/QM/Runner-quads (96858, pmc/impl1/BPCM.h). */
#define BPCM_REG_CAPABILITIES	1
#define BPCM_REG_SR_CONTROL	10
#define BPCM_REG_ZONE(i)	(16 + (i) * 4)
#define BPCM_MAX_ZONES		16
#define ZONE_CTL_DPG_CTL_EN	BIT(8)
#define ZONE_CTL_PWR_DN_REQ	BIT(9)
#define ZONE_CTL_PWR_UP_REQ	BIT(10)
#define ZONE_CTL_MEM_PWR_CTL_EN	BIT(11)
#define ZONE_CTL_BLK_RESET_ASSERT	BIT(12)
#define ZONE_CTL_PWR_OFF_STATE	BIT(25)
#define ZONE_CTL_PWR_ON_STATE	BIT(26)
#define BPCM_SR_CLEAR_POLL_TRIES	10
#define BPCM_SR_CLEAR_POLL_US		10000
#define BPCM_SR_RELEASE_VALUE		0xffffffffu
#define BPCM_SR_RELEASE_TRIES		100
#define BPCM_SR_RELEASE_POLL_US		10000

/* Vendor default from rdpa_system.c: runner_ext_sw_cfg.type=rdpa_brcm_none(3). */
#define XRD_BCMSW_TAG_NONE	3

/* XRDP build RDPA_MAX_VLAN_ACTION=129 (rdpa_vlan_action.h:43), so the
 * RDPA_US_TRANSPARENT_VLAN_ACTION value from closed rdpa_int.h is 128. */
#define XRD_TCAM_US_TRANSPARENT_VLAN_ACTION	128

/* RNR_REGS core 0 offset (same as M1 probe, RNR_REGS_AG.c). */
#define RNR_REG_GLOBAL_CTRL	0x00
#define RNR_REG_CPU_WAKEUP	0x04
#define RNR_REG_INT_CTRL	0x08
#define RNR_REG_INT_MASK	0x0c
#define RNR_REG_GEN_CFG		0x30
#define RNR_REG_PC_STS		0x5c
#define RNR_REG_IDLE_CNT1	0xc8
#define RNR_REG_SCH_CFG		0x4c
#define RNR_REG_PROFILING_STS	0xb0
#define RNR_REG_STALL_CNT1	0xc0
#define RNR_REG_STALL_CNT2	0xc4
#define RNR_REG_JMP_CNT		0xcc
#define RNR_REG_DDR_CFG		0x40
#define RNR_REG_PSRAM_CFG	0x44

/* Default dpi_params values from the 4.1.51 6858 vendor configuration. */
#define XRD_QM_DS_DEFAULT	96
#define XRD_QM_US_DEFAULT	128
#define XRD_QM_SVC_DEFAULT	0

static int stage = 0;
module_param(stage, int, 0444);
MODULE_PARM_DESC(stage, "0=read-only precheck (default), 1=sw remap, 2=BPCM power/reset, 3=full data_path_init+RX/LPORT/PHY/diag, 4=read-only diag, 5=RX repair only (after a prior stage3)");

static bool enable_writes;
module_param(enable_writes, bool, 0444);
MODULE_PARM_DESC(enable_writes, "Must be 1 for stage 2/3/5 hardware writes (default 0)");

static int rx_budget = 64;
module_param(rx_budget, int, 0444);
MODULE_PARM_DESC(rx_budget, "Max packets drained per RXQ0 IRQ (default 64)");

static int dump_limit = 16;
module_param(dump_limit, int, 0444);
MODULE_PARM_DESC(dump_limit, "Max packets whose headers are printed (default 16)");

static int max_pkts;
module_param(max_pkts, int, 0444);
MODULE_PARM_DESC(max_pkts, "Mask RXQ0 IRQ after this many packets; 0=unlimited");

static int lport_ports = 0x1;
module_param(lport_ports, int, 0444);
MODULE_PARM_DESC(lport_ports, "LPORT ports to bring up at stage3 end, bits 0..4 (default 0x1=port0; 0xf=ports0-3; 0x10=port4/LAN1-5G; 0x12=ports1+4; 0=skip)");

static bool phy_init = true;
module_param(phy_init, bool, 0444);
MODULE_PARM_DESC(phy_init, "Initialize internal EGPHY on each enabled LPORT port (default 1)");

static int phy_poll = 30;
module_param(phy_poll, int, 0444);
MODULE_PARM_DESC(phy_poll, "Initial PHY link status poll rounds per pass (0..60, default 30; 0=skip polling and async wait for fast runs)");

static int phy_wait_ms = 45000;
module_param(phy_wait_ms, int, 0444);
MODULE_PARM_DESC(phy_wait_ms, "Async PHY link wait window in ms after initial poll (0..120000, default 45000; 0=no async wait)");

static int phy_poll_interval_ms = 100;
module_param(phy_poll_interval_ms, int, 0444);
MODULE_PARM_DESC(phy_poll_interval_ms, "PHY link poll interval in ms for initial poll and async watcher (10..1000, default 100)");

static int mtu_size = 1522;
module_param(mtu_size, int, 0444);
MODULE_PARM_DESC(mtu_size, "XLMAC RX_MAX_SIZE / LPORT MTU applied after mac_dev_init (64..16383, default 1522)");

static bool link_cfg = true;
module_param(link_cfg, bool, 0444);
MODULE_PARM_DESC(link_cfg, "After PHY link-up apply set_mac_cfg_by_phy equivalent: disable/cfg_get/cfg_set(speed,duplex)/pause_set/enable (default 1)");

static bool diag = true;
module_param(diag, bool, 0444);
MODULE_PARM_DESC(diag, "Print read-only post-bring-up diagnostics (LPORT MIB/XLIF/BBH_RX/XLMAC/vport+flow) at end of stage 3/5 (default 1)");

/* p191: per-TX-frame DIAG readback (was unconditional: 4 lines per frame). */
static bool tx_diag;
module_param(tx_diag, bool, 0444);
MODULE_PARM_DESC(tx_diag, "Print per-TX-frame DIAG QM_PD_INDIRECT_CTRL in xrdp_m3_tx_frame_port (default 0; diag=1 diag_tx_path still works)");

static bool def_flow = true;
module_param(def_flow, bool, 0444);
MODULE_PARM_DESC(def_flow, "Program RX_DEFAULT_FLOW context for the five LAN flows: action per def_flow_action with an allocated counter (default 1; 0=leave all-drop)");

static int def_flow_action = 2;
module_param(def_flow_action, int, 0444);
MODULE_PARM_DESC(def_flow_action, "When def_flow=1: 2=rdpa_forward_action_host (trap to CPU, default), 1=rdpa_forward_action_forward (no_fwd=0)");

/* M2 spike: default-flow forwarding mode / selection (defaults keep p203 pkt mode). */
static int def_flow_mode;
module_param(def_flow_mode, int, 0444);
MODULE_PARM_DESC(def_flow_mode, "M2/E2: 0=leave default-flow contexts in pkt mode (p203-equivalent, default), 1=set forw_mode=rdpa_forwarding_mode_flow for def_flow_sel flow(s)");
static int def_flow_sel = 295;
module_param(def_flow_sel, int, 0444);
MODULE_PARM_DESC(def_flow_sel, "M2/E2: flow index selected when def_flow_mode=1 (default 295; 0 = all five LAN default flows 295/289/291/293/287)");

/* Optional CPU-TX path (M7 task-11).  Every knob is inactive by default. */
static int tx_port;
module_param(tx_port, int, 0444);
MODULE_PARM_DESC(tx_port, "XRDP LAN port for CPU TX: 0..4 (default 0=port0/LAN0/vport1; 4=port4/LAN1-5G/vport5)");

static int tx_test;
module_param(tx_test, int, 0444);
MODULE_PARM_DESC(tx_test, "At stage3 send this many ARP request frames after LPORT bring-up (0..100, default 0=off)");

static bool tx_auto_reply;
module_param(tx_auto_reply, bool, 0444);
MODULE_PARM_DESC(tx_auto_reply, "Reply to ARP who-has board_ip and ICMP echo to board_ip via tx_port (default 0)");

static char *board_ip = "192.168.1.77";
module_param(board_ip, charp, 0444);
MODULE_PARM_DESC(board_ip, "Board IPv4 address for TX auto-reply and tx_test fallback (default 192.168.1.77; never the .254 gateway)");

static char *tx_board_ip = "";
module_param(tx_board_ip, charp, 0444);
MODULE_PARM_DESC(tx_board_ip, "Board IPv4 used only by tx_test/m9_tx_test ARP frames (empty=use board_ip)");

static char *host_ip = "192.168.1.100";
module_param(host_ip, charp, 0444);
MODULE_PARM_DESC(host_ip, "Host IPv4 address targeted by tx_test ARP requests (default 192.168.1.100)");

static char *src_mac = "";
module_param(src_mac, charp, 0444);
MODULE_PARM_DESC(src_mac, "Legacy explicit source MAC for CPU TX frames (empty=auto use lport MAC, or tx_src_mac)");

static char *tx_src_mac = "";
module_param(tx_src_mac, charp, 0444);
MODULE_PARM_DESC(tx_src_mac, "Explicit source MAC for TX test frames (empty=auto use per-lport MAC from kerSysGetMacAddress; takes precedence over src_mac)");

static int tx_gap_ms = 100;
module_param(tx_gap_ms, int, 0444);
MODULE_PARM_DESC(tx_gap_ms, "Inter-frame delay for tx_test in ms (0..5000, default 100)");

static unsigned int tx_delay_ms;
module_param(tx_delay_ms, uint, 0444);
MODULE_PARM_DESC(tx_delay_ms, "Delay after stage3 LPORT bring-up and before tx_test in ms (0..60000, default 0; only used when tx_test>0)");

/* Live stage3 counter diagnostics (task-15); inactive by default. */
static int diag_ms;
module_param(diag_ms, int, 0444);
MODULE_PARM_DESC(diag_ms, "After stage3, print a live counter dump every diag_ms ms (0=off, >0 clamped to >=1000, default 0)");

/* RX feed ring size to try first; create_rings falls back to 8192/4096/2048/1024. */
static int feed_entries = 2048;
module_param(feed_entries, int, 0444);
MODULE_PARM_DESC(feed_entries, "RX feed ring entries to try first (64..65536 multiple of 64, default 2048; >4096 warns about GBPM pressure but is honored; fallback 8192/4096/2048/1024)");

/* Mirrors rdpa_system_ex.c system_post_init_ex: rdpa_method_fc => full flow cache.
 * Default off for the minimal probe context: minimal flow contexts lack flow-cache
 * fields and FFC=1 stalls the processing runner / dispatcher. */
static bool ffc;
module_param(ffc, bool, 0444);
MODULE_PARM_DESC(ffc, "After data_path_init, set RDD SYSTEM_CONFIGURATION full_flow_cache_mode (cores4..15 byte4 bit7) like rdpa system_post_init_ex (default 0 for minimal probe)");

/* Mirrors rdpa_system_ex.c system_post_init_ex: auto_gate=0 => bypass clock auto-gating
 * on BBH_RX/TX, BAC_IF, RNR, QM, dispatcher and PSRAM (BCM96858). */
static bool clk_gate_off = true;
module_param(clk_gate_off, bool, 0444);
MODULE_PARM_DESC(clk_gate_off, "After data_path_init, disable XRDP datapath clock auto-gating on all 7 blocks incl BAC_IF like system_post_init_ex (default 1)");
static bool skip_ubus_reconfig;
module_param(skip_ubus_reconfig, bool, 0444);
MODULE_PARM_DESC(skip_ubus_reconfig, "p140 control: skip the default bcm_ubus_config() restore after xrdp_power_reset() in stage3 (default 0=restore; 1=leave RQ0..3 decode windows cleared for A/B)");

/* Populate HASH_TABLE_BRIDGE_AND_VLAN_LKP (vport,vid=0) like an 802.1Q bridge port. */
static bool bridge_hash = true;
module_param(bridge_hash, bool, 0444);
MODULE_PARM_DESC(bridge_hash, "Insert bridge-and-VLAN lookup hash entries for LAN vports 1..5 vid=0 with SA/DA lookup + miss=trap (default 1)");

/* task-17 diag87: RNR core1 context, image_1 SRAM, QM grp8 and DQM q268 read-only dump. */
static bool diag87;
module_param(diag87, bool, 0444);
MODULE_PARM_DESC(diag87, "Add task-17 read-only RNR ctx/image_1/QM grp8/DQM q268 dump to diag_all (stage3 diag=1 or stage4; default 0)");

/* Mirror rdd_init.c A0 WA: mark CPU RX and CPU RX COPY queues enabled in
 * the RDD_QUEUE_THRESHOLD_VECTOR held in core2 RNR_MEM (0x82242340). */
static bool qenable;
module_param(qenable, bool, 0444);
MODULE_PARM_DESC(qenable, "Apply rdd_init A0 WA queue-enable bits for CPU_RX(256)/CPU_RX_COPY_EXCLUSIVE(267)/CPU_RX_COPY_NORMAL(268) (default 0)");

/* task-25: optional narrow US ingress_class TCAM trap rule(s); default 0=off. */
static int tcam_trap;
module_param(tcam_trap, int, 0444);
MODULE_PARM_DESC(tcam_trap, "Stage3 optional narrow US ingress_class TCAM trap: 0=off (default), 1=ARP ethertype 0x0806, 2=ARP + ingress vport for each enabled lport_ports bit");
static int tcam_icmp;
module_param(tcam_icmp, int, 0444);
MODULE_PARM_DESC(tcam_icmp, "With tcam_trap=2, also install ICMPv4 trap rules per enabled lport_ports port (default 0)");
static int tcam_post_lport = 1;
module_param(tcam_post_lport, int, 0444);
MODULE_PARM_DESC(tcam_post_lport, "0=install TCAM before LPORT bring-up (legacy), 1=install after LPORT bring-up (stock order); default 1");
static int context_cfg = 1;
module_param(context_cfg, int, 0444);
MODULE_PARM_DESC(context_cfg, "0=legacy TCAM result only, 1=stock US ingress_class semantics: set us_vlan_cmd=transparent(128) and keep SW ic_contexts[ct_idx] (default 1)");
/* task-86: RDD_CPU_REDIRECT_MODE (runner image4 offset 0x1bf9) experiment; -1=off. */
static int cpu_redirect_mode = -1;
module_param(cpu_redirect_mode, int, 0444);
MODULE_PARM_DESC(cpu_redirect_mode, "Stage3 RDD CPU redirect mode: -1=off (default), 0=disable, 1=all, 2=trap_flows");

/* task-26: optional CPU FEED_RCYCLE(17)/TX_RCYCLE(18) rings and consumers; default 0=off. */
static int recycle_rings;
module_param(recycle_rings, int, 0444);
MODULE_PARM_DESC(recycle_rings, "Stage3 optional recycle rings 17(FEED_RCYCLE)/18(TX_RCYCLE): 0=off (default), 1=create rings17/18 + ring16 feed/recycle kthreads + feed refill (rdp_cpu_fill_feed_ring)");

/* task-63: interrupt coalescing for CPU data ring0; stock p112 read 0x1570=500, 0x1578=8. */
static int ic_timeout_us = 500;
module_param(ic_timeout_us, int, 0444);
MODULE_PARM_DESC(ic_timeout_us, "CPU data ring0 interrupt coalescing timer period in us, 1..1023 (default 500 = stock)");

static int ic_max_pkt = 32;
module_param(ic_max_pkt, int, 0444);
MODULE_PARM_DESC(ic_max_pkt, "CPU data ring interrupt coalescing max packet count, 1..63 (default 32 = stock bcmenet_runner.h:69)");

/* task-63b: stock uses CPU data rings 3 (TC0/LOW) and 4 (TC1/HIGH), 256 entries each. */
static int ring34 = -1;
module_param(ring34, int, 0444);
MODULE_PARM_DESC(ring34, "-1=auto (on when stage=3 and recycle_rings=1), 0=legacy ring0 mapping, 1=create/use stock rings 3+4");

/* task-28: periodically delete the host MAC ARL entry so host frames keep
 * hitting the known-working vport SA-miss trap -> q256 -> thread1 -> ring0. */
static unsigned int sa_flush_ms;
module_param(sa_flush_ms, uint, 0444);
MODULE_PARM_DESC(sa_flush_ms, "Stage3 periodic ARL delete period for sa_mac in ms (0=off default, min 10); keeps host frames on SA-miss trap path");
static char *sa_mac = "";
module_param(sa_mac, charp, 0444);
MODULE_PARM_DESC(sa_mac, "Host MAC to delete from HASH_TABLE_ARL (aa:bb:cc:dd:ee:ff, required when sa_flush_ms>0)");
static unsigned int sa_flush_all;
module_param(sa_flush_all, uint, 0444);
MODULE_PARM_DESC(sa_flush_all, "Stage3 with sa_flush_ms>0: >0 deletes all valid HASH_TABLE_ARL entries each tick (sa_mac optional/unused for deletion)");

/* DP3: param-gated ARL write and software SA learning (default off). */
static char *arl_add_mac = "";
module_param(arl_add_mac, charp, 0444);
MODULE_PARM_DESC(arl_add_mac, "DP3: static ARL entry MAC to add/modify at Stage3 init (aa:bb:cc:dd:ee:ff, empty=off default; single MAC)");
static int arl_add_vid;
module_param(arl_add_vid, int, 0444);
MODULE_PARM_DESC(arl_add_vid, "DP3: VLAN id for arl_add_mac ARL key (0..4095, default 0)");
static int arl_add_vport = 2;
module_param(arl_add_vport, int, 0444);
MODULE_PARM_DESC(arl_add_vport, "DP3: vport for arl_add_mac ARL entry context (0..63, default 2)");
static int arl_add_sa_action;
module_param(arl_add_sa_action, int, 0444);
MODULE_PARM_DESC(arl_add_sa_action, "DP3: SA action for arl_add_mac: 0=FWD(default), 1=TRAP, 2=DROP");
static int arl_add_da_action;
module_param(arl_add_da_action, int, 0444);
MODULE_PARM_DESC(arl_add_da_action, "DP3: DA action for arl_add_mac: 0=FWD(default), 1=TRAP, 2=DROP");
static int arl_learn = 1;
module_param(arl_learn, int, 0444);
MODULE_PARM_DESC(arl_learn, "DP3/C1: software SA learn on CPU-trapped RX frames (1=on default, 0=off rollback to CPU bridge; ordered workqueue)");
static char *arl_add_extra = "";
module_param(arl_add_extra, charp, 0444);
MODULE_PARM_DESC(arl_add_extra, "DP3b: CSV static ARL entries mac[:vid[:vport[:sa_act[:da_act]]]];... (1..16, empty=off default; omitted fields use arl_add_vid/vport/sa_action/da_action)");
static int arl_mcast_fwd;
module_param(arl_mcast_fwd, int, 0444);
MODULE_PARM_DESC(arl_mcast_fwd, "DP3b: 1=auto-add ff:ff:ff:ff:ff:ff, 01:00:5e:00:00:00 and 33:33:00:00:00:00 ARL entries (vid=arl_add_vid, vport=arl_add_vport, sa/da=FWD; 0=off default)");
static char *arl_del_mac = "";
module_param(arl_del_mac, charp, 0444);
MODULE_PARM_DESC(arl_del_mac, "DP3b: CSV mac[:vid];... ARL entries deleted via find/remove_index before static writes (1..16, empty=off default; vid defaults to arl_add_vid)");
static int arl_age_sec = 300;
module_param(arl_age_sec, int, 0444);
MODULE_PARM_DESC(arl_age_sec, "p203 M1: dynamic ARL aging scan interval in seconds (0=off, 1..86400, default 300; effective when arl_learn=1). Each scan ages non-pinned ARL entries: aging was 0 -> keep/set 1, aging was 1 -> remove");

/* M2/E3b: bridge/vport port-isolation map (stock vport bitmask; 0 restores p203). */
static unsigned int bridge_iso_map = 0x3f;
module_param(bridge_iso_map, uint, 0444);
MODULE_PARM_DESC(bridge_iso_map, "E3b: bridge-and-VLAN result port_isolation_map and vport egress_isolation_map (default 0x3f = vport 0..5; 0 restores p203 all-zero map)");
static bool arl_bridge_sync = true;
module_param(arl_bridge_sync, bool, 0444);
MODULE_PARM_DESC(arl_bridge_sync, "C1: 1=derive per-vport bridge isolation maps from Linux bridge membership via netdev notifier (default 1); 0=use static bridge_iso_map (p221 behaviour)");
static bool bridge_lan_only;
module_param(bridge_lan_only, bool, 0444);
MODULE_PARM_DESC(bridge_lan_only, "C1: 0=forward actual Linux bridge member ports including vport1 (m3lan0/lport0) when bridged (default 0, p222-compatible); 1=strictly exclude WAN vport1 from L2 ARL learning/forwarding and isolation vectors");
static bool sfp_bridge_hash;
module_param(sfp_bridge_hash, bool, 0444);
MODULE_PARM_DESC(sfp_bridge_hash, "C1: 1=also program vport0 bridge-hash/egress_isolation_map from bridge sync (default 0; keeps CFE/p201 vport0 hash entry untouched)");
static bool sfp_arl_en;
module_param(sfp_arl_en, bool, 0444);
MODULE_PARM_DESC(sfp_arl_en, "C1: 1=explicitly (re)apply VPORT_CFG lookup/miss/bridge_method for SFP vport0 in init_flow_vport (default 0; sfp_dp flow/vport init already applies the same values); test with sfp_bridge_hash=1");
static bool arl_fdb_sync = true;
module_param(arl_fdb_sync, bool, 0444);
MODULE_PARM_DESC(arl_fdb_sync, "C1: 1=sync Linux bridge FDB <-> ARL (user static FDB pinned to ARL; ARL learned/aged entries notified to bridge, default 1); 0=off");

/* p206 E3b-3: program DS TC/PBIT -> QM queue mapping for each enabled LAN
 * vport, so hardware FWD through DS TM does not hit TX_FLOW qos_table_ptr=64
 * (drop).  tx_qos_map=0 restores p205 behaviour for A/B. */
static int tx_qos_map = 1;
module_param(tx_qos_map, int, 0444);
MODULE_PARM_DESC(tx_qos_map, "p206 E3b-3: 1=program DS TC/PBIT-to-queue mapping and TX_FLOW qos_table_ptr for enabled LAN vports (default 1); 0=skip (p205 behaviour)");

/* M2/E3 diagnostic fixed UDP tuple (vport defaults to LAN1/vport2). */
static int e3_vport = 2;
module_param(e3_vport, int, 0444);
MODULE_PARM_DESC(e3_vport, "M2/E3: ingress LAN vport used by m2_natc default fixed tuple (0..63, default 2=LAN1)");

/* p207/p208 M2/E5: forwarding NATC US flow via debugfs m2_natc addfwd.
 * p208: phy_egress_port default 0 (rdd_egress_phy_eth_lan), plus runtime
 * (0644 sysfs) single-variable knobs for board A/B experiments. */
static int e5_enable;
module_param(e5_enable, int, 0644);
MODULE_PARM_DESC(e5_enable, "p207 M2/E5: 1=allow debugfs m2_natc addfwd forwarding flow programming (default 0=off; rollback/safety gate)");
static unsigned int m2_flow_sel_mask;
module_param(m2_flow_sel_mask, uint, 0444);
MODULE_PARM_DESC(m2_flow_sel_mask, "p207 M2/E5: extra lport bitmask (bit=port/lport index 0..4: bit0=port0/flow295/vport1, bit1=port1/flow289/vport2, bit2=port2/flow291, bit3=port3/flow293, bit4=port4/flow287/vport5) forced to forw_mode=flow when def_flow_mode=1; default 0 (def_flow_sel still applies)");
static unsigned int def_flow_extra;
module_param(def_flow_extra, uint, 0444);
MODULE_PARM_DESC(def_flow_extra, "p209 M2/E5: extra default-flow selection bits when def_flow_mode=1: bit0=SFP flow0/vport0 (ctx_index 16) forced to forw_mode=flow; default 0 (flow0 only selected when def_flow_sel=0)");

/* Used by xrdp_m3_sfp_dp.c to decide whether SFP default flow 0 must use
 * forw_mode=flow so vport0 packets can reach the NATC DS table. */
bool xrdp_m3_m2_flow0_flow_mode(void);
bool xrdp_m3_m2_flow0_flow_mode(void)
{
	return def_flow_mode == 1 &&
	       (def_flow_sel == 0 || (def_flow_extra & 1));
}
static int e5_ttl;
module_param(e5_ttl, int, 0644);
MODULE_PARM_DESC(e5_ttl, "p207 M2/E5: 1=include rdpa_fc_action_ttl in addfwd result (default 0=forward only, minimal test)");
static char *e5_l2_dst_mac = "00:e0:1a:5c:24:a6";
module_param(e5_l2_dst_mac, charp, 0644);
MODULE_PARM_DESC(e5_l2_dst_mac, "p207 M2/E5: L2 rewrite destination MAC for addfwd (default 00:e0:1a:5c:24:a6 = host if20)");
static char *e5_l2_src_mac = "20:78:52:c9:7d:3c";
module_param(e5_l2_src_mac, charp, 0644);
MODULE_PARM_DESC(e5_l2_src_mac, "p207 M2/E5: L2 rewrite source MAC for addfwd (default 20:78:52:c9:7d:3c = board br-lan/m3lan1)");
static int e5_phy_egress;
module_param(e5_phy_egress, int, 0644);
MODULE_PARM_DESC(e5_phy_egress, "p208 M2/E5: FC result physical_egress_port (rdd_egress_phy_t: 0=eth_lan default, 1=eth_wan/gpon, 2=dsl, 3=wlan; raw 0..15 for tests)");
static int e5_tx_flow = -1;
module_param(e5_tx_flow, int, 0644);
MODULE_PARM_DESC(e5_tx_flow, "p208 M2/E5: FC result tx_flow override (-1=default tx_vport & 0xff; 0..255 raw)");
static int e5_to_lan = 1;
module_param(e5_to_lan, int, 0644);
MODULE_PARM_DESC(e5_to_lan, "p208 M2/E5: FC result to_lan (default 1=LAN; 0=WAN)");
static int e5_actions;
module_param(e5_actions, int, 0644);
MODULE_PARM_DESC(e5_actions, "p208 M2/E5: FC result rdpa_fc_action vector bits (default 0=forward; bit0=rdpa_fc_action_forward causes trap/drop per stock semantics; 4=ttl etc; 0..0xffff)");
static int e5_fwd_action;
module_param(e5_fwd_action, int, 0644);
MODULE_PARM_DESC(e5_fwd_action, "p208 M2/E5: FC result fwd_action when actions_vector has rdpa_fc_action_forward set (0=RDD_FC_FWD_ACTION_CPU, 1=RDD_FC_FWD_ACTION_DROP; default 0)");
static int e5_qos_method;
module_param(e5_qos_method, int, 0644);
MODULE_PARM_DESC(e5_qos_method, "p208 M2/E5: FC result qos_method (0=flow default, 1=pbit)");
static int e5_tc;
module_param(e5_tc, int, 0644);
MODULE_PARM_DESC(e5_tc, "p208 M2/E5: FC result traffic_class/queue (0..255, default 0)");
static int e5_l2_offset = 18;
module_param(e5_l2_offset, int, 0644);
MODULE_PARM_DESC(e5_l2_offset, "p208 M2/E5: FC result l2_offset (default 18=RDD_PACKET_HEADROOM_OFFSET; -128..127)");
static int e5_l2_hdr_size = 14;
module_param(e5_l2_hdr_size, int, 0644);
MODULE_PARM_DESC(e5_l2_hdr_size, "p208 M2/E5: FC result l2_hdr_size API value (default 14; raw encoded l2_size=API-14=0; 14..30 stock, p215 H-B allows 14..74 so 74 -> raw l2_size=60)");
static int e5_l2_tags = -1;
module_param(e5_l2_tags, int, 0644);
MODULE_PARM_DESC(e5_l2_tags, "p208 M2/E5: FC result l2_header_number_of_tags (-1=auto: 1 with vlan arg else 0; 0..3 explicit)");
static int e5_dir = 1;
module_param(e5_dir, int, 0644);
MODULE_PARM_DESC(e5_dir, "p209 M2/E5: default NATC table direction for addfwd without explicit ds/us token (0=ds, 1=us default)");
static int e5_3tup = 1;
module_param(e5_3tup, int, 0644);
MODULE_PARM_DESC(e5_3tup, "p210 M2/E5: call rdd_3_tupples_ip_flows_enable(1) at stage3 after data_path_init (default 1; 0=leave NAT_CACHE_CFG.three_tuple_enable untouched for rollback)");
static int e5_fill_txf1;
module_param(e5_fill_txf1, int, 0644);
MODULE_PARM_DESC(e5_fill_txf1, "p214 M2/E5 P214-A: at stage3 set TX_FLOW[1] VALID=1 qptr=1 before traffic (default 0; keeps 0/0x101/0x102/0x105 untouched)");
static int e5_redirect_mode = -1;
module_param(e5_redirect_mode, int, 0644);
MODULE_PARM_DESC(e5_redirect_mode, "p215 M2/E5 H-C: at stage3 write runner DMEM CPU_REDIRECT_MODE (0x1bf9) on cores 4,5,6 (-1=no write default; 0=rollback; 1/2 test; also debugfs redirect_mode)");
static int e5_ssid;
module_param(e5_ssid, int, 0644);
MODULE_PARM_DESC(e5_ssid, "p215 M2/E5 H-F: FC result ssid (0..15, default 0)");
static int e5_cpu_redirect;
module_param(e5_cpu_redirect, int, 0644);
MODULE_PARM_DESC(e5_cpu_redirect, "p221 M2/E5: 0=no change (default); 1=at stage3 write CPU_REDIRECT_MODE (0x1bf9)=1; 2=write 0x1bf9=0 (rollback); live rw via debugfs cpu_redirect");
/* p216 M2/E5 P216-1: independent queue knob for FC flow[24] (RDD traffic_class,
 * u8).  -1 keeps legacy e5_tc behaviour; 0..511 accepted so tests can pass
 * 0x10c, but flow[24] is only 8 bits (0x10c truncates to 0x0c; 0x10c is the
 * 9-bit W0[15:7] value forced later by fw4 0x278c). */
static int e5_queue = -1;
module_param(e5_queue, int, 0644);
MODULE_PARM_DESC(e5_queue, "p216 M2/E5: independent FC flow[24] queue byte (-1=legacy e5_tc default; 0..511, low 8 bits written to flow[24])");

/* p217 M2/E5: force_ic + TCAM IP_FLOW_US/DS forwarding rule experiment.
 * Defaults are off / conservative; e5_force_ic writes SYS_CONF byte5 bit0
 * (DMEM 0x1b6d=1) on runner cores 4..15 so fw4 takes the 0x2cb8 TCAM
 * IP_FLOW lookup path instead of the NATC flow-cache path. */
static int e5_force_ic;
module_param(e5_force_ic, int, 0644);
MODULE_PARM_DESC(e5_force_ic, "p217 M2/E5: 1=at stage3 write RDD_FORCE_IC_IP_FLOW (0x1b6d=1) on runner cores 4..15 (default 0; 0=leave untouched)");
static int e5_tcam_auto;
module_param(e5_tcam_auto, int, 0644);
MODULE_PARM_DESC(e5_tcam_auto, "p217 M2/E5: 1=at stage3 add the default TCAM IP_FLOW rule from the e5_tcam_* params (default 0=debugfs only)");
static int e5_tcam_table = 5;
module_param(e5_tcam_table, int, 0644);
MODULE_PARM_DESC(e5_tcam_table, "p217 M2/E5 TCAM table: 4=TCAM_IC_MODULE_IP_FLOW_DS, 5=TCAM_IC_MODULE_IP_FLOW_US (default 5)");
static int e5_tcam_action;
module_param(e5_tcam_action, int, 0644);
MODULE_PARM_DESC(e5_tcam_action, "p217 M2/E5 ictx action: 0=forward (default), 1=host/trap, 2=drop");
static char *e5_tcam_trap = "flow";
module_param(e5_tcam_trap, charp, 0644);
MODULE_PARM_DESC(e5_tcam_trap, "p218 M2/E5 ictx trap_reason (0..7): flow(default=2), oam=0, omci=1, mcast=3, bcast=4, igmp=5, icmpv6=6, mac_trap_0=7");
static int e5_tcam_to_lan = 1;
module_param(e5_tcam_to_lan, int, 0644);
MODULE_PARM_DESC(e5_tcam_to_lan, "p217 M2/E5 ictx to_lan: 1=LAN/egress_port is vport (default), 0=WAN/tx_flow");
static int e5_tcam_egress = 2;
module_param(e5_tcam_egress, int, 0644);
MODULE_PARM_DESC(e5_tcam_egress, "p217 M2/E5 ictx egress_port (LAN vport 0..63, default 2=LAN1/vport2)");
static int e5_tcam_tx_flow = 2;
module_param(e5_tcam_tx_flow, int, 0644);
MODULE_PARM_DESC(e5_tcam_tx_flow, "p217 M2/E5 ictx tx_flow (0..255, used when e5_tcam_to_lan=0; default 2)");
static int e5_tcam_queue = 161;
module_param(e5_tcam_queue, int, 0644);
MODULE_PARM_DESC(e5_tcam_queue, "p217 M2/E5 ictx priority/queue (0..255; default 161=LAN1 DS qm_queue; ictx.priority is u8 so 0x10c cannot be represented)");
static int e5_tcam_forw_mode = 1;
module_param(e5_tcam_forw_mode, int, 0644);
MODULE_PARM_DESC(e5_tcam_forw_mode, "p217 M2/E5 ictx forw_mode: 0=pkt, 1=flow (default 1; flow_based_forward=1)");
static int e5_tcam_qos_method;
module_param(e5_tcam_qos_method, int, 0644);
MODULE_PARM_DESC(e5_tcam_qos_method, "p217 M2/E5 ictx qos_method: 0=flow (default), 1=pbit");
static int e5_tcam_prio;
module_param(e5_tcam_prio, int, 0644);
MODULE_PARM_DESC(e5_tcam_prio, "p217 M2/E5 TCAM rule priority passed to drv_tcam_rule_add (0..63, default 0)");
static int e5_tcam_ct;
module_param(e5_tcam_ct, int, 0644);
MODULE_PARM_DESC(e5_tcam_ct, "p217 M2/E5 ictx rule/ct index passed to rdd_tcam_ic_result_entry_compose (0..63, default 0)");
static int e5_tcam_match;
module_param(e5_tcam_match, int, 0644);
MODULE_PARM_DESC(e5_tcam_match, "p217 M2/E5 key mask mode: 0=full 5-tuple+etype+l3proto+in_vport (default), 1=ip(src,dst,proto,etype,l3), 2=proto+vport(etype,l3,proto,in_vport), 3=vport only(etype,l3,in_vport)");
static int e5_tcam_include_mcast;
module_param(e5_tcam_include_mcast, int, 0644);
MODULE_PARM_DESC(e5_tcam_include_mcast, "p217 M2/E5 ictx include_mcast (0/1, default 0)");
static int e5_tcam_etype = 0x0800;
module_param(e5_tcam_etype, int, 0644);
MODULE_PARM_DESC(e5_tcam_etype, "p217 M2/E5 key ethertype (default 0x0800)");
static int e5_tcam_l3proto = 1;
module_param(e5_tcam_l3proto, int, 0644);
MODULE_PARM_DESC(e5_tcam_l3proto, "p217 M2/E5 key l3_protocol: 0=other, 1=IPv4 (default), 2=IPv6");
static char *e5_tcam_src = "192.168.1.171";
module_param(e5_tcam_src, charp, 0644);
MODULE_PARM_DESC(e5_tcam_src, "p217 M2/E5 key source IPv4 (default 192.168.1.171=host if14)");
static char *e5_tcam_dst = "10.0.0.2";
module_param(e5_tcam_dst, charp, 0644);
MODULE_PARM_DESC(e5_tcam_dst, "p217 M2/E5 key destination IPv4 (default 10.0.0.2)");
static int e5_tcam_sport = 12352;
module_param(e5_tcam_sport, int, 0644);
MODULE_PARM_DESC(e5_tcam_sport, "p217 M2/E5 key source port (0..65535, default 12352)");
static int e5_tcam_dport = 54332;
module_param(e5_tcam_dport, int, 0644);
MODULE_PARM_DESC(e5_tcam_dport, "p217 M2/E5 key destination port (0..65535, default 54332)");
static int e5_tcam_proto = 17;
module_param(e5_tcam_proto, int, 0644);
MODULE_PARM_DESC(e5_tcam_proto, "p217 M2/E5 key IP protocol (0..255, default 17=UDP)");
static int e5_tcam_in_vport = 1;
module_param(e5_tcam_in_vport, int, 0644);
MODULE_PARM_DESC(e5_tcam_in_vport, "p217 M2/E5 key ingress vport (0..63, default 1=LAN0/port0/if14 flow295)");

/* p195 SFP-2: SFP+ cage AE link bring-up (implemented in support/sfp_ae.c). */
static char *pon_mode = "off";
module_param(pon_mode, charp, 0444);
MODULE_PARM_DESC(pon_mode, "p195 SFP-2: SFP+ cage AE link mode: off (default, zero writes), ae10 (AE_10_10 10.3125G), ae1 (EPON_1G/AE_1_1); requires SFP present (GPIO32 raw=0) and pon_laser=1");
static int pon_laser;
module_param(pon_laser, int, 0444);
MODULE_PARM_DESC(pon_laser, "p195 SFP-2: 1=authorize GPIO59 TX-enable and WAN_TOP.MISC_3.LASER_OE (eye-safety gate; default 0=refuse AE)");

/* p199 SFP-3 P1: sfp_dp/sfp_dp_mask/sfp_rx_path/sfp_tx_path are defined in
 * xrdp_m3_sfp_dp.c (default sfp_dp=0 keeps p198 behaviour unchanged). */

/* task-30: RNR core1 profiling trace, stage3/4; default 0=off. */
static unsigned int rnr_trace_ms;
module_param(rnr_trace_ms, uint, 0444);
MODULE_PARM_DESC(rnr_trace_ms, "RNR core1 profiling trace duration in ms (0=off default; clamped 100..3000; stage4 auto-runs, stage3/4 trigger via sysfs rnr_trace_run)");
static unsigned int rnr_trace_mode;
module_param(rnr_trace_mode, uint, 0444);
MODULE_PARM_DESC(rnr_trace_mode, "RNR trace mode: 0=all tasks (default), 1=single task (rnr_trace_task)");
static unsigned int rnr_trace_task = 13;
module_param(rnr_trace_task, uint, 0444);
MODULE_PARM_DESC(rnr_trace_task, "RNR trace single-task thread number 0..15 (default 13)");
static unsigned int rnr_trace_wakeup_log;
module_param(rnr_trace_wakeup_log, uint, 0444);
MODULE_PARM_DESC(rnr_trace_wakeup_log, "RNR trace wakeup scheduler events: 0=disabled (default, trace_disable_wakeup_log=1), 1=enabled");
static unsigned int rnr_trace_wrap = 1;
module_param(rnr_trace_wrap, uint, 0444);
MODULE_PARM_DESC(rnr_trace_wrap, "RNR trace FIFO wraparound: 1=on (default), 0=stop at full");

/* p134: early RNR core1 trace armed immediately after rdp_block_enable returns. */
static unsigned int early_trace;
module_param(early_trace, uint, 0444);
MODULE_PARM_DESC(early_trace, "Stage3: arm RNR core1 profiling trace immediately after rdp_block_enable returns (default 0=off); runs until sysfs rnr_trace_early_dump=1 (manual stop, no auto-stop)");
static unsigned int early_trace_mode = 1;
module_param(early_trace_mode, uint, 0444);
MODULE_PARM_DESC(early_trace_mode, "Early RNR trace mode: 0=all tasks, 1=single task (default 1)");
static unsigned int early_trace_task = 13;
module_param(early_trace_task, uint, 0444);
MODULE_PARM_DESC(early_trace_task, "Early RNR trace single-task thread number 0..15 (default 13)");
static unsigned int early_trace_wakeup_log;
module_param(early_trace_wakeup_log, uint, 0444);
MODULE_PARM_DESC(early_trace_wakeup_log, "Early RNR trace wakeup scheduler events: 0=disabled (default), 1=enabled");
static unsigned int early_trace_wrap = 1;
module_param(early_trace_wrap, uint, 0444);
MODULE_PARM_DESC(early_trace_wrap, "Early RNR trace FIFO wraparound: 1=on (default), 0=stop at full");

/* task-89: post-stage3 read-only 1ms sampler (default off). */
static unsigned int sample_dur_ms;
module_param(sample_dur_ms, uint, 0444);
MODULE_PARM_DESC(sample_dur_ms, "Post-stage3 read-only sampler duration in ms (0=off default; max 600000); samples RNR_MEM core1 0x1678/0x13d0/0x13f0/0x400..43f, q268 PDFIFO, rnr1 pc/psts, VIQ28 at sample_interval_ms");
static unsigned int sample_interval_ms = 1;
module_param(sample_interval_ms, uint, 0444);
MODULE_PARM_DESC(sample_interval_ms, "Read-only sampler interval in ms (default 1; clamped 1..1000)");
static unsigned int sample_max_lines = 100;
module_param(sample_max_lines, uint, 0444);
MODULE_PARM_DESC(sample_max_lines, "Read-only sampler max printed lines (default 100; 0=unlimited, max 2000)");

/* task-89: auto RNR trace task13 then task14 in the traffic window. */
static unsigned int rnr_trace_auto;
module_param(rnr_trace_auto, uint, 0444);
MODULE_PARM_DESC(rnr_trace_auto, "Stage3: automatically run RNR core1 trace for task13 then task14 after rnr_trace_auto_delay_ms (default 0=off; requires rnr_trace_ms>0; wakeup_log follows rnr_trace_wakeup_log)");
static unsigned int rnr_trace_auto_delay_ms = 3000;
module_param(rnr_trace_auto_delay_ms, uint, 0444);
MODULE_PARM_DESC(rnr_trace_auto_delay_ms, "Delay in ms before auto RNR trace starts after stage3 (default 3000; max 60000)");

/* task-89: explicit-only safe experiment hooks (default off; no raw misc mr/mw). */
static int exp_mode;
module_param(exp_mode, int, 0444);
MODULE_PARM_DESC(exp_mode, "Explicit experiment mode (default 0=off): 1=wake t14 then t13; 2=write 0x13f4=0x100/0x13f8=0xF0 then wake t13; 3=write both 0 then wake t13; 4=soft-reset RNR_QUAD0 DDR header FIFO; 5=rewrite RQ0..3 UBUS + QUAD0 0xa40 decode windows; requires q268 pending or exp_force=1");
static unsigned int exp_auto;
module_param(exp_auto, uint, 0444);
MODULE_PARM_DESC(exp_auto, "Stage3: wait for q268 pending then execute exp_mode once after exp_auto_delay_ms (default 0=off; requires exp_mode=1..5)");
static unsigned int exp_auto_delay_ms = 1000;
module_param(exp_auto_delay_ms, uint, 0444);
MODULE_PARM_DESC(exp_auto_delay_ms, "Initial delay in ms before auto experiment polls q268 (default 1000; max 60000)");
static unsigned int exp_poll_ms = 100;
module_param(exp_poll_ms, uint, 0444);
MODULE_PARM_DESC(exp_poll_ms, "Auto experiment q268 pending poll interval in ms (default 100; 1..5000)");
static unsigned int exp_timeout_ms = 30000;
module_param(exp_timeout_ms, uint, 0444);
MODULE_PARM_DESC(exp_timeout_ms, "Auto experiment max wait after initial delay for q268 pending in ms (default 30000; 100..600000)");
static unsigned int exp_gap_ms = 20;
module_param(exp_gap_ms, uint, 0444);
MODULE_PARM_DESC(exp_gap_ms, "Mode1 gap in ms between t14 wakeup and t13 wakeup (default 20; max 10000)");
static unsigned int exp_observe_ms = 500;
module_param(exp_observe_ms, uint, 0444);
MODULE_PARM_DESC(exp_observe_ms, "Observation wait in ms after experiment before after-snapshot (default 500; max 10000)");
static unsigned int exp_force;
module_param(exp_force, uint, 0444);
MODULE_PARM_DESC(exp_force, "Allow explicit experiment even when q268 has no pending entry (default 0; sysfs exp_run also requires it)");

/* task-43: stage3 vport override parameters, -1=keep built-in defaults. */
static int vport_sa_lookup = -1;
module_param(vport_sa_lookup, int, 0444);
MODULE_PARM_DESC(vport_sa_lookup, "Stage3 vport SA lookup_en override: -1=default(1), 0=off, 1=on");
static int vport_da_lookup = -1;
module_param(vport_da_lookup, int, 0444);
MODULE_PARM_DESC(vport_da_lookup, "Stage3 vport DA lookup_en override: -1=default(1), 0=off, 1=on");
static int vport_sa_miss = -1;
module_param(vport_sa_miss, int, 0444);
MODULE_PARM_DESC(vport_sa_miss, "Stage3 vport SA miss action override: -1=default(1 TRAP), 0=FORWARD, 1=TRAP, 2=DROP, 3=MULTICAST");
static int vport_da_miss = -1;
module_param(vport_da_miss, int, 0444);
MODULE_PARM_DESC(vport_da_miss, "Stage3 vport DA miss action override: -1=default(1 TRAP), 0=FORWARD, 1=TRAP, 2=DROP, 3=MULTICAST");
static int vport_bridge_method = -1;
module_param(vport_bridge_method, int, 0444);
MODULE_PARM_DESC(vport_bridge_method, "Stage3 vport bridge_and_vlan_lookup_method override: -1=default(0), 0 or 1");

/* task-53: stage3 delayed init_flow_vport (ms; 0 keeps original order). */
static unsigned int CDLY;
module_param(CDLY, uint, 0444);
MODULE_PARM_DESC(CDLY, "Stage3 delay in ms before init_flow_vport (0=original order, default 0)");

/* task-56: optional ingress-filter trap profile (valid profile 0); default off. */
static char *ing_filter_mask = "0";
module_param(ing_filter_mask, charp, 0444);
MODULE_PARM_DESC(ing_filter_mask, "Stage3 ingress-filter trap mask (base 0; e.g. 0x1000=ARP bit12); 0/empty=off (default)");
static char *ing_filter_action = "";
module_param(ing_filter_action, charp, 0444);
MODULE_PARM_DESC(ing_filter_action, "Stage3 ingress-filter action mask (base 0; empty=use ing_filter_mask; set bit=host/trap, clear=drop)");
/* C1: trap broadcast/multicast to CPU via ingress-filter profile bits 22/21. */
static bool bc_mc_to_cpu = true;
module_param(bc_mc_to_cpu, bool, 0444);
MODULE_PARM_DESC(bc_mc_to_cpu, "C1: 1=trap broadcast/multicast to CPU for software bridge flooding (ingress-filter bits 22/21; default 1); 0=leave hardware BC/MC forwarding untouched (p222 behaviour)");
static u32 xrdp_m3_ing_filter_mask;
static u32 xrdp_m3_ing_filter_action;
#define XRD_ING_FILTER_PROFILE 0u

/*
 * m8l1w1 C phase: read-only probe of LAN1-5G (port4 = XLMAC0_0_10G / XFI /
 * BCM54991L).  Enables diag of LPORT_CNTRL, XLMAC4, BBH_TX4, BBH_RX4, DS
 * schedq / RX flow, and the raw C45 PHY ID/status.  No QM/BBH/lane write
 * path is touched; only the LPORT MDIO CFG latch is set for free-run and
 * restored byte-identically.
 */
static int xfi_probe;
module_param(xfi_probe, int, 0444);
MODULE_PARM_DESC(xfi_probe, "m8l1w1 C phase: read-only LAN1-5G probe (port4/XFI/BCM54991L): LPORT_CNTRL, XLMAC4, BBH_TX4, BBH_RX4, RX flow 295/287, DS schedq, raw C45 PHY ID/status; default 0");

static void xrdp_m3_log_qvec(const char *tag)
{
	void __iomem *p = ioremap(0x82242340UL, 0x40);
	u32 w[9];

	if (!p) {
		pr_err("xrdp_m3: qvec %s ioremap failed\n", tag);
		return;
	}
	memcpy_fromio(w, p, sizeof(w));
	iounmap(p);
	pr_info("xrdp_m3: qvec %s: %08x %08x %08x %08x %08x %08x %08x %08x %08x\n",
		tag, w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[8]);
}

static void xrdp_m3_enable_cpu_queues(void)
{
	if (!qenable)
		return;
	xrdp_m3_log_qvec("pre");
	rdd_set_queue_enable(QM_QUEUE_CPU_RX, 1);
	rdd_set_queue_enable(QM_QUEUE_CPU_RX_COPY_EXCLUSIVE, 1);
	rdd_set_queue_enable(QM_QUEUE_CPU_RX_COPY_NORMAL, 1);
	xrdp_m3_log_qvec("post");
}

/*
 * task-25: narrow US ingress_class TCAM trap rule(s).  This writes one or
 * more rules into TCAM_IC_MODULE_FLOW_US; it is only called from stage3
 * after data_path_init() created the table, and is a no-op when tcam_trap=0.
 * The result context is composed with the GPL rdd_tcam_ic helper, mirroring
 * rdpa_ingress_class_ex.c:104-185 (host action, reason flow, no policer).
 */
static DEFINE_MUTEX(xrdp_m3_tcam_lock);
/* Stock rdpa_ingress_class_ex.c keeps the last US context per ct_idx in the
 * software array ic_contexts[].  For the default transparent US vlan action,
 * rdpa_ic_rdd_port_action_cfg() performs no NATC add and writes no HW table. */
static rdd_ic_context_t xrdp_m3_sw_ic_contexts[32];

static int xrdp_m3_tcam_add_rule(int pri, const rdpa_ic_key_t *rkey,
				 rdpa_ic_fields field_mask, uint16_t ct_idx,
				 bool include_mcast,
				 const char *tag)
{
	rdd_ic_context_t ictx;
	rdp_tcam_key_area_t key, mask;
	rdp_tcam_context_t ctx, fctx;
	uint8_t entry[16];
	uint8_t gen_indexes[RDD_TCAM_MAX_GEN_FIELDS_PER_RULE];
	rdd_tcam_table_id table_id = TCAM_IC_MODULE_FLOW_US;
	bdmf_error_t arc, drc, lrc, frc, rrc;
	uint32_t cntr = 0;
	uint16_t idx = 0xffff, fidx = 0xffff;
	int ctx_match = 0;

	memset(&ictx, 0, sizeof(ictx));
	ictx.action = rdpa_forward_action_host;
	ictx.trap_reason = rdpa_cpu_rx_reason_flow;
	ictx.policer = -1;
	ictx.forw_mode = rdpa_forwarding_mode_pkt;
	ictx.is_vlan_action = 0;
	ictx.include_mcast = include_mcast;
	if (context_cfg) {
		if (ct_idx >= ARRAY_SIZE(xrdp_m3_sw_ic_contexts)) {
			pr_err("xrdp_m3: tcam_trap: %s context_cfg ct_idx=%u out of range (max %zu)\n",
			       tag, (unsigned)ct_idx,
			       ARRAY_SIZE(xrdp_m3_sw_ic_contexts));
			return -ERANGE;
		}
		ictx.us_vlan_cmd = XRD_TCAM_US_TRANSPARENT_VLAN_ACTION;
	}
	pr_info("xrdp_m3: tcam_trap: %s ictx.include_mcast=%u context_cfg=%d us_vlan_cmd=%u is_vlan_action=%u\n",
		tag, (unsigned)ictx.include_mcast, context_cfg,
		(unsigned)ictx.us_vlan_cmd, (unsigned)ictx.is_vlan_action);
	arc = drv_cntr_counter_alloc(TCAM_IPTV_DEF_CNTR_GROUP_ID, &cntr);
	if (arc) {
		pr_err("xrdp_m3: tcam_trap: %s counter alloc failed rc=%d; using cntr_id=0\n",
		       tag, (int)arc);
		cntr = 0;
	}
	ictx.cntr_id = cntr;
	memset(entry, 0, sizeof(entry));
	rdd_tcam_ic_result_entry_compose(ct_idx, &ictx, entry);
	ctx.word[0] = (u32)entry[0] | ((u32)entry[1] << 8) |
		      ((u32)entry[2] << 16) | ((u32)entry[3] << 24);
	ctx.word[1] = (u32)entry[4] | ((u32)entry[5] << 8) |
		      ((u32)entry[6] << 16) | ((u32)entry[7] << 24);
	ctx.word[2] = (u32)entry[8] | ((u32)entry[9] << 8) |
		      ((u32)entry[10] << 16) | ((u32)entry[11] << 24);
	ctx.word[3] = (u32)entry[12] | ((u32)entry[13] << 8) |
		      ((u32)entry[14] << 16) | ((u32)entry[15] << 24);
	memset(gen_indexes, 0xff, sizeof(gen_indexes));
	memset(&key, 0, sizeof(key));
	memset(&mask, 0, sizeof(mask));

	mutex_lock(&xrdp_m3_tcam_lock);
	arc = rdd_tcam_rule_add(table_id, field_mask, gen_indexes, rkey,
				&key, &mask);
	if (arc) {
		mutex_unlock(&xrdp_m3_tcam_lock);
		pr_err("xrdp_m3: tcam_trap: %s rdd_tcam_rule_add mask=0x%x rc=%d\n",
		       tag, (unsigned)field_mask, (int)arc);
		return (int)arc;
	}
	drc = drv_tcam_rule_add((rdp_tcam_priority)pri, &key, &mask, &ctx);
	if (drc) {
		pr_err("xrdp_m3: tcam_trap: %s drv_tcam_rule_add pri=%d rc=%d\n",
		       tag, pri, (int)drc);
		rrc = rdd_tcam_rule_delete(table_id, field_mask, gen_indexes);
		if (rrc)
			pr_warn("xrdp_m3: tcam_trap: %s rdd_tcam_rule_delete rollback rc=%d\n",
				tag, (int)rrc);
		mutex_unlock(&xrdp_m3_tcam_lock);
		return (int)drc;
	}
	lrc = drv_tcam_rule_lkup((rdp_tcam_priority)pri, &key, &mask, &idx);
	frc = drv_tcam_rule_find(&key, &fidx, &fctx);
	if (!frc)
		ctx_match = (memcmp(fctx.word, ctx.word, sizeof(ctx.word)) == 0);
	mutex_unlock(&xrdp_m3_tcam_lock);

	pr_info("xrdp_m3: tcam_trap: %s pri=%d ct_idx=%u mask=0x%x etype=0x%04x vport=%u cntr=%u key=%*phN mask=%*phN ctx=%08x %08x %08x %08x add_rc=%d lkup_rc=%d idx=%u find_rc=%d fidx=%u ctx_match=%d rctx=%08x %08x %08x %08x\n",
		tag, pri, (unsigned)ct_idx, (unsigned)field_mask,
		(unsigned)rkey->etype, (unsigned)rkey->ingress_port, cntr,
		32, key.b, 32, mask.b,
		ctx.word[0], ctx.word[1], ctx.word[2], ctx.word[3],
		(int)drc, (int)lrc, (unsigned)idx, (int)frc, (unsigned)fidx,
		ctx_match, fctx.word[0], fctx.word[1], fctx.word[2],
		fctx.word[3]);
	if (lrc || frc || !ctx_match) {
		pr_err("xrdp_m3: tcam_trap: %s readback verification failed (lkup_rc=%d find_rc=%d ctx_match=%d)\n",
		       tag, (int)lrc, (int)frc, ctx_match);
		if (lrc)
			return (int)lrc;
		if (frc)
			return (int)frc;
		return -EIO;
	}
	if (context_cfg) {
		xrdp_m3_sw_ic_contexts[ct_idx] = ictx;
		pr_info("xrdp_m3: tcam_trap: %s context_cfg sw_ic_contexts[%u] stored action=%u trap_reason=%u forw_mode=%u us_vlan_cmd=%u transparent=%u; stock US port_action_cfg has no HW/NATC add for transparent\n",
			tag, (unsigned)ct_idx, (unsigned)ictx.action,
			(unsigned)ictx.trap_reason, (unsigned)ictx.forw_mode,
			(unsigned)ictx.us_vlan_cmd,
			XRD_TCAM_US_TRANSPARENT_VLAN_ACTION);
	}
	return 0;
}

static int xrdp_m3_tcam_setup(void)
{
	rdpa_ic_key_t rkey;
	rdpa_ic_fields fmask;
	unsigned int port, n = 0;
	int pri = 0, rc = 0, trc;

	if (!tcam_trap) {
		if (tcam_icmp)
			pr_warn("xrdp_m3: tcam_icmp=%d ignored because tcam_trap=0\n",
				tcam_icmp);
		return 0;
	}
	pr_info("xrdp_m3: tcam_trap: setup mode=%d post_lport=%d context_cfg=%d\n",
		tcam_trap, tcam_post_lport, context_cfg);
	rdd_ic_mcast_enable(1);
	pr_info("xrdp_m3: tcam_trap: rdd_ic_mcast_enable(1) called\n");
	if (tcam_trap == 1) {
		memset(&rkey, 0, sizeof(rkey));
		rkey.etype = 0x0806;
		rc = xrdp_m3_tcam_add_rule(0, &rkey, RDPA_IC_MASK_ETHER_TYPE,
					   0, true, "arp-any");
		pr_info("xrdp_m3: tcam_trap: mode=1 (ARP ethertype 0x0806 only) rc=%d\n",
			rc);
		return rc;
	}
	if (tcam_trap != 2) {
		pr_err("xrdp_m3: tcam_trap=%d invalid (allowed 0/1/2)\n",
		       tcam_trap);
		return -EINVAL;
	}
	for (port = 0; port < 4; port++) {
		if (!(lport_ports & (1 << port)))
			continue;
		memset(&rkey, 0, sizeof(rkey));
		rkey.etype = 0x0806;
		/* US ingress key uses vport: LAN0..3 -> 1..4 (RDD_LAN0_VPORT=1). */
		rkey.ingress_port = (rdpa_if)(port + 1);
		fmask = (rdpa_ic_fields)(RDPA_IC_MASK_ETHER_TYPE |
					 RDPA_IC_MASK_INGRESS_PORT);
		trc = xrdp_m3_tcam_add_rule(pri, &rkey, fmask,
					    (uint16_t)port, true, "arp-vport");
		if (trc && !rc)
			rc = trc;
		n++;
		pri++;
	}
	if (!n) {
		pr_err("xrdp_m3: tcam_trap mode=2: lport_ports=0x%x enables no port 0..3\n",
		       lport_ports);
		return -EINVAL;
	}
	pr_info("xrdp_m3: tcam_trap: mode=2 (ARP + ingress vport) rules=%u lport_ports=0x%x rc=%d\n",
		n, lport_ports, rc);
	if (tcam_icmp) {
		unsigned int icmp_n = 0;

		for (port = 0; port < 4; port++) {
			if (!(lport_ports & (1 << port)))
				continue;
			memset(&rkey, 0, sizeof(rkey));
			rkey.etype = 0x0800;
			rkey.protocol = 1;
			rkey.ingress_port = (rdpa_if)(port + 1);
			fmask = (rdpa_ic_fields)(RDPA_IC_MASK_ETHER_TYPE |
						 RDPA_IC_MASK_IP_PROTOCOL |
						 RDPA_IC_MASK_INGRESS_PORT);
			trc = xrdp_m3_tcam_add_rule(4 + (int)port, &rkey, fmask,
						    (uint16_t)(4 + port), false,
						    "icmp-vport");
			if (trc && !rc)
				rc = trc;
			icmp_n++;
		}
		pr_info("xrdp_m3: tcam_trap: icmp rules=%u lport_ports=0x%x rc=%d\n",
			icmp_n, lport_ports, rc);
	}
	return rc;
}

/*
 * p217 M2/E5: TCAM IP_FLOW_US/DS forwarding rule support.
 *
 * force_ic=1 redirects fw4 0x2cb8 to the TCAM IP_FLOW lookup table
 * (TCAM_IC_MODULE_IP_FLOW_DS=4 / IP_FLOW_US=5), whose 16-byte result is the
 * RDD rule-based context encoded by rdd_tcam_ic_result_entry_compose().
 * These helpers are independent of the older tcam_trap path above so that
 * tcam_trap=0 behaviour is unchanged.  All table accesses are serialized by
 * xrdp_m3_tcam_lock.
 */
static int xrdp_m3_parse_ipv4(const char *s, u8 out[4]);

struct xrdp_m3_p217_cfg {
	unsigned int table_id;	/* 4=DS, 5=US */
	unsigned int action;	/* 0=forward, 1=host, 2=drop */
	unsigned int trap_reason; /* 0..7 (rdd rule-based context field is 3 bits) */
	unsigned int to_lan;
	unsigned int egress;
	unsigned int tx_flow;
	unsigned int queue;
	unsigned int forw_mode;
	unsigned int qos_method;
	unsigned int prio;
	unsigned int ct;
	unsigned int match;
	unsigned int include_mcast;
	unsigned int etype;
	unsigned int l3proto;
	unsigned int sport;
	unsigned int dport;
	unsigned int proto;
	unsigned int in_vport;
	char src[20];
	char dst[20];
};

struct xrdp_m3_p217_rule_state {
	bool valid;
	char tag[16];
	struct xrdp_m3_p217_cfg cfg;
	rdd_tcam_table_id table_id;
	rdpa_ic_fields field_mask;
	rdpa_ic_key_t rkey;
	uint8_t gen_indexes[RDD_TCAM_MAX_GEN_FIELDS_PER_RULE];
	rdp_tcam_key_area_t key;
	rdp_tcam_key_area_t mask;
	rdp_tcam_context_t ctx;
	u32 ictx_action, ictx_egress, ictx_queue, ictx_to_lan;
	u32 ictx_forw, ictx_qos, ictx_txflow;
	int add_rc, drv_rc, lkup_rc, find_rc, ctx_match;
	u16 idx, fidx;
	u32 cntr_id;
	bool cntr_alloc;
	int cntr_rd_rc;
	u32 cntr_vals[MAX_NUM_OF_COUNTERS_PER_READ];
	int cntr_del_rd_rc;
	u32 cntr_del_vals[MAX_NUM_OF_COUNTERS_PER_READ];
};

static struct xrdp_m3_p217_rule_state xrdp_m3_p217_last;
static int xrdp_m3_p217_force_ic_core4_get(void);

static int xrdp_m3_p217_parse_reason(const char *s, unsigned int *out)
{
	if (!s || !*s)
		return -EINVAL;
	if (!strcmp(s, "oam")) { *out = 0; return 0; }
	if (!strcmp(s, "omci")) { *out = 1; return 0; }
	if (!strcmp(s, "flow")) { *out = 2; return 0; }
	if (!strcmp(s, "mcast")) { *out = 3; return 0; }
	if (!strcmp(s, "bcast")) { *out = 4; return 0; }
	if (!strcmp(s, "igmp")) { *out = 5; return 0; }
	if (!strcmp(s, "icmpv6")) { *out = 6; return 0; }
	if (!strcmp(s, "mac_trap_0")) { *out = 7; return 0; }
	return kstrtouint(s, 0, out);
}

static const char *xrdp_m3_p217_reason_name(unsigned int r)
{
	switch (r) {
	case 0: return "oam";
	case 1: return "omci";
	case 2: return "flow";
	case 3: return "mcast";
	case 4: return "bcast";
	case 5: return "igmp";
	case 6: return "icmpv6";
	case 7: return "mac_trap_0";
	default: return "?";
	}
}

static void xrdp_m3_p217_cfg_defaults(struct xrdp_m3_p217_cfg *c)
{
	unsigned int trap = 0xff;

	memset(c, 0, sizeof(*c));
	c->table_id = (unsigned int)e5_tcam_table;
	c->action = (unsigned int)e5_tcam_action;
	if (xrdp_m3_p217_parse_reason(e5_tcam_trap, &trap))
		trap = 0xff;
	c->trap_reason = trap;
	c->to_lan = (unsigned int)e5_tcam_to_lan;
	c->egress = (unsigned int)e5_tcam_egress;
	c->tx_flow = (unsigned int)e5_tcam_tx_flow;
	c->queue = (unsigned int)e5_tcam_queue;
	c->forw_mode = (unsigned int)e5_tcam_forw_mode;
	c->qos_method = (unsigned int)e5_tcam_qos_method;
	c->prio = (unsigned int)e5_tcam_prio;
	c->ct = (unsigned int)e5_tcam_ct;
	c->match = (unsigned int)e5_tcam_match;
	c->include_mcast = (unsigned int)e5_tcam_include_mcast;
	c->etype = (unsigned int)e5_tcam_etype;
	c->l3proto = (unsigned int)e5_tcam_l3proto;
	c->sport = (unsigned int)e5_tcam_sport;
	c->dport = (unsigned int)e5_tcam_dport;
	c->proto = (unsigned int)e5_tcam_proto;
	c->in_vport = (unsigned int)e5_tcam_in_vport;
	snprintf(c->src, sizeof(c->src), "%s", e5_tcam_src ? e5_tcam_src : "");
	snprintf(c->dst, sizeof(c->dst), "%s", e5_tcam_dst ? e5_tcam_dst : "");
}

static int xrdp_m3_p217_cfg_validate(const struct xrdp_m3_p217_cfg *c,
				     const char *tag)
{
	if (c->table_id != TCAM_IC_MODULE_IP_FLOW_DS &&
	    c->table_id != TCAM_IC_MODULE_IP_FLOW_US) {
		pr_err("xrdp_m3: p217 tcam_flow %s: invalid table=%u (expect 4=DS or 5=US)\n",
		       tag, c->table_id);
		return -EINVAL;
	}
	if (c->action > 2) {
		pr_err("xrdp_m3: p217 tcam_flow %s: invalid action=%u (0=forward,1=host,2=drop)\n",
		       tag, c->action);
		return -EINVAL;
	}
	if (c->trap_reason > 7) {
		pr_err("xrdp_m3: p218 tcam_flow %s: invalid trap_reason=%u (0..7; field is 3 bits)\n",
		       tag, c->trap_reason);
		return -EINVAL;
	}
	if (c->to_lan > 1 || c->forw_mode > 1 || c->qos_method > 1 ||
	    c->include_mcast > 1) {
		pr_err("xrdp_m3: p217 tcam_flow %s: invalid bool (to_lan=%u forw_mode=%u qos_method=%u mcast=%u)\n",
		       tag, c->to_lan, c->forw_mode, c->qos_method,
		       c->include_mcast);
		return -EINVAL;
	}
	if (c->egress > 63 || c->tx_flow > 255 || c->queue > 255 ||
	    c->prio > 63 || c->ct > 63 || c->match > 5 ||
	    c->in_vport > 63 || c->sport > 65535 || c->dport > 65535 ||
	    c->proto > 255 || c->etype > 0xffff || c->l3proto > 2) {
		pr_err("xrdp_m3: p217 tcam_flow %s: argument out of range (egress=%u tx_flow=%u queue=%u prio=%u ct=%u match=%u in=%u sport=%u dport=%u proto=%u etype=%#x l3=%u)\n",
		       tag, c->egress, c->tx_flow, c->queue, c->prio, c->ct,
		       c->match, c->in_vport, c->sport, c->dport, c->proto,
		       c->etype, c->l3proto);
		return -EINVAL;
	}
	return 0;
}

static rdpa_ic_fields xrdp_m3_p217_field_mask(unsigned int match)
{
	rdpa_ic_fields m;

	switch (match) {
	case 0:
		m = (rdpa_ic_fields)(RDPA_IC_MASK_ETHER_TYPE |
				     RDPA_IC_MASK_L3_PROTOCOL |
				     RDPA_IC_MASK_IP_PROTOCOL |
				     RDPA_IC_MASK_SRC_IP |
				     RDPA_IC_MASK_DST_IP |
				     RDPA_IC_MASK_SRC_PORT |
				     RDPA_IC_MASK_DST_PORT |
				     RDPA_IC_MASK_INGRESS_PORT);
		break;
	case 1:
		m = (rdpa_ic_fields)(RDPA_IC_MASK_ETHER_TYPE |
				     RDPA_IC_MASK_L3_PROTOCOL |
				     RDPA_IC_MASK_IP_PROTOCOL |
				     RDPA_IC_MASK_SRC_IP |
				     RDPA_IC_MASK_DST_IP);
		break;
	case 2:
		m = (rdpa_ic_fields)(RDPA_IC_MASK_ETHER_TYPE |
				     RDPA_IC_MASK_L3_PROTOCOL |
				     RDPA_IC_MASK_IP_PROTOCOL |
				     RDPA_IC_MASK_INGRESS_PORT);
		break;
	case 3:
		m = (rdpa_ic_fields)(RDPA_IC_MASK_ETHER_TYPE |
				     RDPA_IC_MASK_L3_PROTOCOL |
				     RDPA_IC_MASK_INGRESS_PORT);
		break;
	case 4:
		/* wild-ish: field_mask=0 is rejected by rdd_tcam_rule_add
		 * (!rule_key_mask), so wild=1 / match=4 keeps ethertype only. */
		m = (rdpa_ic_fields)RDPA_IC_MASK_ETHER_TYPE;
		break;
	case 5:
	default:
		m = (rdpa_ic_fields)(RDPA_IC_MASK_ETHER_TYPE |
				     RDPA_IC_MASK_INGRESS_PORT);
		break;
	}
	return m;
}

static int xrdp_m3_p217_tcam_flow_add(const struct xrdp_m3_p217_cfg *c,
				      const char *tag)
{
	rdd_ic_context_t ictx;
	rdpa_ic_key_t rkey;
	rdpa_ic_fields fmask;
	rdp_tcam_key_area_t key, mask;
	rdp_tcam_context_t ctx, fctx;
	rdd_tcam_table_id table_id;
	uint8_t entry[16];
	uint8_t gen_indexes[RDD_TCAM_MAX_GEN_FIELDS_PER_RULE];
	bdmf_error_t arc, drc, lrc, frc, rrc;
	uint32_t cntr = 0;
	bool cntr_ok = false;
	u32 cvals[MAX_NUM_OF_COUNTERS_PER_READ] = { 0 };
	int crc = 0;
	uint16_t idx = 0xffff, fidx = 0xffff;
	int ctx_match = 0;
	u8 sipb[4], dipb[4];
	u32 sip, dip;
	rdpa_forward_action act;
	int rc;

	if (!e5_enable) {
		pr_err("xrdp_m3: p217 tcam_flow %s: e5_enable=0 (refusing to program TCAM; set e5_enable=1)\n",
		       tag);
		return -EPERM;
	}
	rc = xrdp_m3_p217_cfg_validate(c, tag);
	if (rc)
		return rc;
	if (xrdp_m3_parse_ipv4(c->src, sipb) ||
	    xrdp_m3_parse_ipv4(c->dst, dipb)) {
		pr_err("xrdp_m3: p217 tcam_flow %s: bad IPv4 src=%s dst=%s\n",
		       tag, c->src, c->dst);
		return -EINVAL;
	}
	sip = ((u32)sipb[0] << 24) | ((u32)sipb[1] << 16) |
	      ((u32)sipb[2] << 8) | sipb[3];
	dip = ((u32)dipb[0] << 24) | ((u32)dipb[1] << 16) |
	      ((u32)dipb[2] << 8) | dipb[3];

	memset(&rkey, 0, sizeof(rkey));
	rkey.etype = (uint16_t)c->etype;
	rkey.l3_protocol = (rdpa_ic_l3_protocol)c->l3proto;
	rkey.protocol = (uint8_t)c->proto;
	rkey.src_ip.family = bdmf_ip_family_ipv4;
	rkey.src_ip.addr.ipv4 = sip;
	rkey.dst_ip.family = bdmf_ip_family_ipv4;
	rkey.dst_ip.addr.ipv4 = dip;
	rkey.src_port = (uint16_t)c->sport;
	rkey.dst_port = (uint16_t)c->dport;
	rkey.ingress_port = (rdpa_if)c->in_vport;
	fmask = xrdp_m3_p217_field_mask(c->match);

	memset(&ictx, 0, sizeof(ictx));
	switch (c->action) {
	case 0:
		act = rdpa_forward_action_forward;
		break;
	case 1:
		act = rdpa_forward_action_host;
		break;
	default:
		act = rdpa_forward_action_drop;
		break;
	}
	ictx.action = act;
	ictx.forw_mode = c->forw_mode ? rdpa_forwarding_mode_flow :
					rdpa_forwarding_mode_pkt;
	ictx.to_lan = (uint8_t)c->to_lan;
	ictx.egress_port = (rdd_vport_id_t)c->egress;
	ictx.tx_flow = (uint8_t)c->tx_flow;
	ictx.priority = (uint8_t)c->queue;
	ictx.qos_method = c->qos_method ? rdpa_qos_method_pbit :
					rdpa_qos_method_flow;
	ictx.trap_reason = (rdpa_cpu_reason)c->trap_reason;
	ictx.policer = -1;
	ictx.is_vlan_action = 0;
	ictx.include_mcast = c->include_mcast ? true : false;

	arc = drv_cntr_counter_alloc(TCAM_IPTV_DEF_CNTR_GROUP_ID, &cntr);
	if (arc) {
		pr_err("xrdp_m3: p218 tcam_flow %s: counter alloc failed rc=%d; using 0\n",
		       tag, (int)arc);
		cntr = 0;
	} else {
		cntr_ok = true;
	}
	ictx.cntr_id = cntr;
	memset(entry, 0, sizeof(entry));
	rdd_tcam_ic_result_entry_compose((uint16_t)c->ct, &ictx, entry);
	ctx.word[0] = (u32)entry[0] | ((u32)entry[1] << 8) |
		      ((u32)entry[2] << 16) | ((u32)entry[3] << 24);
	ctx.word[1] = (u32)entry[4] | ((u32)entry[5] << 8) |
		      ((u32)entry[6] << 16) | ((u32)entry[7] << 24);
	ctx.word[2] = (u32)entry[8] | ((u32)entry[9] << 8) |
		      ((u32)entry[10] << 16) | ((u32)entry[11] << 24);
	ctx.word[3] = (u32)entry[12] | ((u32)entry[13] << 8) |
		      ((u32)entry[14] << 16) | ((u32)entry[15] << 24);
	memset(gen_indexes, 0xff, sizeof(gen_indexes));
	memset(&key, 0, sizeof(key));
	memset(&mask, 0, sizeof(mask));
	table_id = (rdd_tcam_table_id)c->table_id;

	mutex_lock(&xrdp_m3_tcam_lock);
	arc = rdd_tcam_rule_add(table_id, fmask, gen_indexes, &rkey,
				&key, &mask);
	if (arc) {
		mutex_unlock(&xrdp_m3_tcam_lock);
		if (cntr_ok)
			drv_cntr_counter_dealloc(TCAM_IPTV_DEF_CNTR_GROUP_ID,
						 cntr);
		pr_err("xrdp_m3: p218 tcam_flow %s: rdd_tcam_rule_add table=%u mask=0x%x rc=%d\n",
		       tag, c->table_id, (unsigned)fmask, (int)arc);
		return (int)arc;
	}
	drc = drv_tcam_rule_add((rdp_tcam_priority)c->prio, &key, &mask,
				&ctx);
	if (drc) {
		rrc = rdd_tcam_rule_delete(table_id, fmask, gen_indexes);
		mutex_unlock(&xrdp_m3_tcam_lock);
		if (cntr_ok)
			drv_cntr_counter_dealloc(TCAM_IPTV_DEF_CNTR_GROUP_ID,
						 cntr);
		pr_err("xrdp_m3: p218 tcam_flow %s: drv_tcam_rule_add pri=%u rc=%d rollback=%d\n",
		       tag, c->prio, (int)drc, (int)rrc);
		return (int)drc;
	}
	lrc = drv_tcam_rule_lkup((rdp_tcam_priority)c->prio, &key, &mask,
				 &idx);
	frc = drv_tcam_rule_find(&key, &fidx, &fctx);
	if (!frc)
		ctx_match = (memcmp(fctx.word, ctx.word, sizeof(ctx.word)) == 0);
	if (cntr_ok) {
		crc = (int)drv_cntr_counter_read(TCAM_IPTV_DEF_CNTR_GROUP_ID,
						 cntr, cvals);
	}
	if (!lrc && !frc) {
		xrdp_m3_p217_last.valid = true;
		xrdp_m3_p217_last.cfg = *c;
		xrdp_m3_p217_last.table_id = table_id;
		xrdp_m3_p217_last.field_mask = fmask;
		xrdp_m3_p217_last.rkey = rkey;
		memcpy(xrdp_m3_p217_last.gen_indexes, gen_indexes,
		       sizeof(gen_indexes));
		xrdp_m3_p217_last.key = key;
		xrdp_m3_p217_last.mask = mask;
		xrdp_m3_p217_last.ctx = ctx;
		xrdp_m3_p217_last.ictx_action = (u32)ictx.action;
		xrdp_m3_p217_last.ictx_egress = (u32)ictx.egress_port;
		xrdp_m3_p217_last.ictx_txflow = (u32)ictx.tx_flow;
		xrdp_m3_p217_last.ictx_queue = (u32)ictx.priority;
		xrdp_m3_p217_last.ictx_to_lan = (u32)ictx.to_lan;
		xrdp_m3_p217_last.ictx_forw = (u32)ictx.forw_mode;
		xrdp_m3_p217_last.ictx_qos = (u32)ictx.qos_method;
		xrdp_m3_p217_last.add_rc = 0;
		xrdp_m3_p217_last.drv_rc = (int)drc;
		xrdp_m3_p217_last.lkup_rc = (int)lrc;
		xrdp_m3_p217_last.find_rc = (int)frc;
		xrdp_m3_p217_last.ctx_match = ctx_match;
		xrdp_m3_p217_last.idx = idx;
		xrdp_m3_p217_last.fidx = fidx;
		snprintf(xrdp_m3_p217_last.tag,
			 sizeof(xrdp_m3_p217_last.tag), "%s", tag);
		xrdp_m3_p217_last.cntr_id = cntr;
		xrdp_m3_p217_last.cntr_alloc = cntr_ok;
		xrdp_m3_p217_last.cntr_rd_rc = crc;
		memcpy(xrdp_m3_p217_last.cntr_vals, cvals, sizeof(cvals));
		xrdp_m3_p217_last.cntr_del_rd_rc = 0;
		memset(xrdp_m3_p217_last.cntr_del_vals, 0, sizeof(cvals));
	}
	mutex_unlock(&xrdp_m3_tcam_lock);

	pr_info("xrdp_m3: p218 tcam_flow: add tag=%s table=%u(%s) prio=%u ct=%u match=%u src=%s dst=%s sport=%u dport=%u proto=%u in_vport=%u etype=%#x l3=%u action=%u(%s) trap=%u(%s) to_lan=%u egress=%u tx_flow=%u queue=%u forw_mode=%u(%s) qos_method=%u mcast=%u policer=-1 cntr=%u cntr_alloc=%d cntr_rd_rc=%d cntr0..5=%u,%u,%u,%u,%u,%u\n",
		tag, c->table_id,
		c->table_id == 4 ? "IP_FLOW_DS" : "IP_FLOW_US",
		c->prio, c->ct, c->match, c->src, c->dst, c->sport,
		c->dport, c->proto, c->in_vport, c->etype, c->l3proto,
		(u32)ictx.action,
		ictx.action == rdpa_forward_action_forward ? "forward" :
		ictx.action == rdpa_forward_action_host ? "host" : "drop",
		c->trap_reason, xrdp_m3_p217_reason_name(c->trap_reason),
		c->to_lan, c->egress, c->tx_flow, c->queue, c->forw_mode,
		c->forw_mode ? "flow" : "pkt",
		c->qos_method, c->include_mcast, cntr, cntr_ok ? 1 : 0, crc,
		cvals[0], cvals[1], cvals[2], cvals[3], cvals[4], cvals[5]);
	pr_info("xrdp_m3: p218 tcam_flow: %s key=%*phN mask=%*phN ctx=%08x %08x %08x %08x add_rc=%d drv_rc=%d lkup_rc=%d idx=%u find_rc=%d fidx=%u ctx_match=%d rctx=%08x %08x %08x %08x\n",
		tag, 32, key.b, 32, mask.b, ctx.word[0], ctx.word[1],
		ctx.word[2], ctx.word[3], 0, (int)drc, (int)lrc,
		(unsigned)idx, (int)frc, (unsigned)fidx, ctx_match,
		fctx.word[0], fctx.word[1], fctx.word[2], fctx.word[3]);
	if (lrc || frc || !ctx_match) {
		pr_err("xrdp_m3: p217 tcam_flow: %s readback verification failed (lkup_rc=%d find_rc=%d ctx_match=%d)\n",
		       tag, (int)lrc, (int)frc, ctx_match);
		if (lrc)
			return (int)lrc;
		if (frc)
			return (int)frc;
		return -EIO;
	}
	return 0;
}

static int xrdp_m3_p217_tcam_flow_del(const char *tag)
{
	struct xrdp_m3_p217_rule_state *st = &xrdp_m3_p217_last;
	bdmf_error_t drc, rrc;
	rdp_tcam_context_t fctx;
	u16 fidx = 0xffff;
	u32 dvals[MAX_NUM_OF_COUNTERS_PER_READ] = { 0 };
	int drd = 0, dfree = 0, find_rc = -1;
	int rc = 0;
	bool had_alloc = st->cntr_alloc;

	if (!st->valid) {
		pr_err("xrdp_m3: p217 tcam_flow: %s no active rule to delete\n",
		       tag);
		return -ENOENT;
	}
	mutex_lock(&xrdp_m3_tcam_lock);
	if (had_alloc)
		drd = (int)drv_cntr_counter_read(TCAM_IPTV_DEF_CNTR_GROUP_ID,
						 st->cntr_id, dvals);
	drc = drv_tcam_rule_delete((rdp_tcam_priority)st->cfg.prio,
				   &st->key, &st->mask);
	rrc = rdd_tcam_rule_delete(st->table_id, st->field_mask,
				   st->gen_indexes);
	if (!drc && !rrc)
		st->valid = false;
	if (!drc && !rrc) {
		memset(&fctx, 0, sizeof(fctx));
		fidx = 0xffff;
		find_rc = (int)drv_tcam_rule_find(&st->key, &fidx, &fctx);
	}
	mutex_unlock(&xrdp_m3_tcam_lock);
	if (!drc && !rrc && had_alloc) {
		dfree = (int)drv_cntr_counter_dealloc(TCAM_IPTV_DEF_CNTR_GROUP_ID,
						      st->cntr_id);
		st->cntr_alloc = false;
		st->cntr_del_rd_rc = drd;
		memcpy(st->cntr_del_vals, dvals, sizeof(dvals));
	}
	pr_info("xrdp_m3: p218 tcam_flow: del tag=%s table=%u prio=%u drv_rc=%d rdd_rc=%d readback_find_rc=%d(readback_absent=%d) cntr=%u cntr_alloc=%d cntr_rd_rc=%d cntr0..5=%u,%u,%u,%u,%u,%u cntr_dealloc_rc=%d\n",
		tag, st->cfg.table_id, st->cfg.prio, (int)drc, (int)rrc,
		find_rc, (find_rc != 0) ? 1 : 0,
		st->cntr_id, had_alloc ? 1 : 0, drd, dvals[0], dvals[1],
		dvals[2], dvals[3], dvals[4], dvals[5], dfree);
	if (drc)
		rc = (int)drc;
	else if (rrc)
		rc = (int)rrc;
	return rc;
}

static int xrdp_m3_p217_tcam_flow_format(char *buf, size_t size)
{
	struct xrdp_m3_p217_rule_state *st = &xrdp_m3_p217_last;
	struct xrdp_m3_p217_cfg c;
	static const unsigned int cfg_cores[] = { 4, 5, 6 };
	/* core 4/5/6 runner DMEM bases (same as xrdp_m3_sysconf_bases[0..2]). */
	static const unsigned long cfg_bases[] = {
		0x82300000UL, 0x82320000UL, 0x82340000UL
	};
	rdp_tcam_context_t fctx;
	u16 fidx = 0xffff;
	u32 keysize = 0;
	bdmf_error_t krc;
	int fic_b5;
	int frc = -1, off = 0;
	unsigned int ci;

	xrdp_m3_p217_cfg_defaults(&c);
	krc = drv_tcam_keysize_get(&keysize);
	fic_b5 = xrdp_m3_p217_force_ic_core4_get();
	off += scnprintf(buf + off, size - off,
		"xrdp_m3: p218 tcam_flow defaults: table=%u action=%u trap=%u(%s) to_lan=%u egress=%u tx_flow=%u queue=%u forw_mode=%u(%s) qos_method=%u prio=%u ct=%u match=%u(wild=1=>match=4 etype-only; mask=0 rejected) mcast=%u etype=%#x l3=%u src=%s dst=%s sport=%u dport=%u proto=%u in_vport=%u\n",
		c.table_id, c.action, c.trap_reason,
		xrdp_m3_p217_reason_name(c.trap_reason),
		c.to_lan, c.egress, c.tx_flow,
		c.queue, c.forw_mode, c.forw_mode ? "flow" : "pkt",
		c.qos_method, c.prio, c.ct, c.match,
		c.include_mcast, c.etype, c.l3proto, c.src, c.dst,
		c.sport, c.dport, c.proto, c.in_vport);
	off += scnprintf(buf + off, size - off,
		"xrdp_m3: p218 tcam_flow env: sysconf_core4_base=%#lx byte5=%#x force_ic=%d drv_tcam_keysize_get_rc=%d keysize=%u\n",
		0x82300000UL + 0x1b68, fic_b5 & 0xff,
		(fic_b5 != 0) ? 1 : 0, (int)krc, keysize);
	/*
	 * p219: runtime cfg[4]/cfg[5] cmd_table/scratch/keysize readback from
	 * runner DMEM (core4 0x1ae0 module4 IP_FLOW_DS, 0x1af0 module5
	 * IP_FLOW_US).  The fields are stored BE u16 in DMEM; readw() returns
	 * the CPU-endian word, so swap it for display.
	 */
	off += scnprintf(buf + off, size - off,
		"xrdp_m3: p220 tcam_flow cfg4/5 (BE: res@0 ctx@2 cmd@4 scratch@6 ks@8 cls@12 of 16B @0x1ae0/0x1af0):");
	for (ci = 0; ci < ARRAY_SIZE(cfg_cores); ci++) {
		unsigned int core = cfg_cores[ci];
		void __iomem *p;
		u16 r4res, r4ctx, r4cmd, r4scr, r4ks;
		u16 r5res, r5ctx, r5cmd, r5scr, r5ks;
		u32 r4cls, r5cls;

		/* core 4/5/6 map to xrdp_m3_sysconf_bases[0/1/2]. */
		if (ci + 4 >= GROUPED_EN_SEGMENTS_NUM) {
			off += scnprintf(buf + off, size - off, " c%u(invalid)", core);
			continue;
		}
		p = ioremap(cfg_bases[ci] + 0x1ae0, 0x20);
		if (!p) {
			off += scnprintf(buf + off, size - off,
					 " c%u(unmapped)", core);
			continue;
		}
		r4res = swab16(readw(p + 0));
		r4ctx = swab16(readw(p + 2));
		r4cmd = swab16(readw(p + 4));
		r4scr = swab16(readw(p + 6));
		r4ks = swab16(readw(p + 8));
		r4cls = swab32(readl(p + 12));
		r5res = swab16(readw(p + 0x10));
		r5ctx = swab16(readw(p + 0x12));
		r5cmd = swab16(readw(p + 0x14));
		r5scr = swab16(readw(p + 0x16));
		r5ks = swab16(readw(p + 0x18));
		r5cls = swab32(readl(p + 0x1c));
		iounmap(p);
		off += scnprintf(buf + off, size - off,
			" c%u[cfg4_res=0x%04x ctx=0x%04x cmd=0x%04x scratch=0x%04x ks=%u cls=0x%08x cfg5_res=0x%04x ctx=0x%04x cmd=0x%04x scratch=0x%04x ks=%u cls=0x%08x]",
			core, r4res, r4ctx, r4cmd, r4scr, (unsigned)r4ks,
			r4cls, r5res, r5ctx, r5cmd, r5scr, (unsigned)r5ks,
			r5cls);
	}
	off += scnprintf(buf + off, size - off, "\n");
	mutex_lock(&xrdp_m3_tcam_lock);
	if (!st->valid) {
		off += scnprintf(buf + off, size - off,
			"xrdp_m3: p217 tcam_flow: no active rule (last.valid=0)\n");
		mutex_unlock(&xrdp_m3_tcam_lock);
		return off;
	}
	memset(&fctx, 0, sizeof(fctx));
	frc = (int)drv_tcam_rule_find(&st->key, &fidx, &fctx);
	off += scnprintf(buf + off, size - off,
		"xrdp_m3: p218 tcam_flow last: table=%u(%s) prio=%u ct=%u match=%u action=%u(ictx=%u) trap=%u(%s) to_lan=%u egress=%u tx_flow=%u queue=%u forw_mode=%u(%s) qos_method=%u mcast=%u\n",
		st->cfg.table_id,
		st->cfg.table_id == 4 ? "IP_FLOW_DS" : "IP_FLOW_US",
		st->cfg.prio, st->cfg.ct, st->cfg.match, st->cfg.action,
		st->ictx_action, st->cfg.trap_reason,
		xrdp_m3_p217_reason_name(st->cfg.trap_reason),
		st->cfg.to_lan, st->cfg.egress,
		st->cfg.tx_flow, st->cfg.queue, st->cfg.forw_mode,
		st->cfg.forw_mode ? "flow" : "pkt",
		st->cfg.qos_method, st->cfg.include_mcast);
	off += scnprintf(buf + off, size - off,
		"xrdp_m3: p217 tcam_flow last: src=%s dst=%s sport=%u dport=%u proto=%u in_vport=%u etype=%#x l3=%u queue(ictx.u8)=%u field_mask=%#x\n",
		st->cfg.src, st->cfg.dst, st->cfg.sport, st->cfg.dport,
		st->cfg.proto, st->cfg.in_vport, st->cfg.etype,
		st->cfg.l3proto, st->ictx_queue,
		(unsigned)st->field_mask);
	off += scnprintf(buf + off, size - off,
		"xrdp_m3: p221 tcam_flow ctx_decode: queue=%u policer_en=%u trap_reason=%u flow_based_forward=%u no_fwd_action=%u no_fwd=%u pbit_to_q=%u tc_to_q=%u to_lan=%u flow_or_port=%u cntr_id=%u\n",
		(st->ctx.word[0] >> 0) & 0x1ff,
		(st->ctx.word[0] >> 9) & 1,
		(st->ctx.word[0] >> 10) & 7,
		(st->ctx.word[0] >> 16) & 1,
		(st->ctx.word[0] >> 17) & 1,
		(st->ctx.word[0] >> 25) & 1,
		(st->ctx.word[0] >> 29) & 1,
		(st->ctx.word[0] >> 30) & 1,
		(st->ctx.word[1] >> 24) & 1,
		(st->ctx.word[1] >> 16) & 0xff,
		(st->ctx.word[2] >> 21) & 0x7ff);
	off += scnprintf(buf + off, size - off,
		"xrdp_m3: p217 tcam_flow last: key=%*phN mask=%*phN ctx=%08x %08x %08x %08x add_rc=%d drv_rc=%d lkup_rc=%d idx=%u find_rc=%d fidx=%u ctx_match=%d live_find_rc=%d live_fidx=%u live_ctx=%08x %08x %08x %08x\n",
		32, st->key.b, 32, st->mask.b, st->ctx.word[0],
		st->ctx.word[1], st->ctx.word[2], st->ctx.word[3],
		st->add_rc, st->drv_rc, st->lkup_rc, (unsigned)st->idx,
		st->find_rc, (unsigned)st->fidx, st->ctx_match, frc,
		(unsigned)fidx, fctx.word[0], fctx.word[1], fctx.word[2],
		fctx.word[3]);
	off += scnprintf(buf + off, size - off,
		"xrdp_m3: p218 tcam_flow cntr: id=%u alloc=%d add_rd_rc=%d add_vals=%u,%u,%u,%u,%u,%u del_rd_rc=%d del_vals=%u,%u,%u,%u,%u,%u\n",
		st->cntr_id, st->cntr_alloc ? 1 : 0, st->cntr_rd_rc,
		st->cntr_vals[0], st->cntr_vals[1], st->cntr_vals[2],
		st->cntr_vals[3], st->cntr_vals[4], st->cntr_vals[5],
		st->cntr_del_rd_rc, st->cntr_del_vals[0],
		st->cntr_del_vals[1], st->cntr_del_vals[2],
		st->cntr_del_vals[3], st->cntr_del_vals[4],
		st->cntr_del_vals[5]);
	mutex_unlock(&xrdp_m3_tcam_lock);
	return off;
}

/* p218 M2/E5: read-only counter snapshot for the last TCAM rule. */
static int xrdp_m3_p218_tcam_cnt_format(char *buf, size_t size)
{
	struct xrdp_m3_p217_rule_state *st = &xrdp_m3_p217_last;
	int off = 0;
	int fic = xrdp_m3_p217_force_ic_core4_get();

	mutex_lock(&xrdp_m3_tcam_lock);
	off += scnprintf(buf + off, size - off,
		"xrdp_m3: p218 tcam_cnt: sysconf_core4_byte5=%#x force_ic=%d last_valid=%d note=live_vals_not_usable_p220_p221(reads_0); use scratch_hit/res7_b31 as TCAM hit evidence\n",
		fic < 0 ? 0xff : (fic & 0xff), (fic > 0) ? 1 : 0,
		st->valid ? 1 : 0);
	if (!st->valid) {
		mutex_unlock(&xrdp_m3_tcam_lock);
		return off;
	}
	off += scnprintf(buf + off, size - off,
		"xrdp_m3: p218 tcam_cnt: tag=%s table=%u prio=%u cntr_id=%u cntr_alloc=%d add_rd_rc=%d add_vals=%u,%u,%u,%u,%u,%u del_rd_rc=%d del_vals=%u,%u,%u,%u,%u,%u\n",
		st->tag, st->cfg.table_id, st->cfg.prio, st->cntr_id,
		st->cntr_alloc ? 1 : 0, st->cntr_rd_rc,
		st->cntr_vals[0], st->cntr_vals[1], st->cntr_vals[2],
		st->cntr_vals[3], st->cntr_vals[4], st->cntr_vals[5],
		st->cntr_del_rd_rc, st->cntr_del_vals[0],
		st->cntr_del_vals[1], st->cntr_del_vals[2],
		st->cntr_del_vals[3], st->cntr_del_vals[4],
		st->cntr_del_vals[5]);
	if (st->cntr_alloc) {
		u32 live[MAX_NUM_OF_COUNTERS_PER_READ] = { 0 };
		int lrc = (int)drv_cntr_counter_read(TCAM_IPTV_DEF_CNTR_GROUP_ID,
						     st->cntr_id, live);

		off += scnprintf(buf + off, size - off,
			"xrdp_m3: p218 tcam_cnt: live_rd_rc=%d live_vals=%u,%u,%u,%u,%u,%u\n",
			lrc, live[0], live[1], live[2], live[3], live[4],
			live[5]);
	}
	mutex_unlock(&xrdp_m3_tcam_lock);
	return off;
}

/* Writable trigger: any non-zero write prints one live dump immediately; read always returns 0. */
static int diag_dump;

#define M3_RXQ 0
#define M3_DATA_RING 0
#define M3_FEED_RING FEED_RING_ID
#define M3_DATA_ENTRIES 64
#define M3_CPU_LOW_RING 3
#define M3_CPU_HIGH_RING 4
#define M3_CPU_RING_ENTRIES 256
#define M3_VPORT_NUM 40
#define M3_REASON_NUM 64
#define M3_TC_RXQ_NUM 64
#define XRD_TX_MAX_PKTS 100
#define XRD_TX_GAP_MAX_MS 5000
#define XRD_TX_FRAME_MIN 60
#define XRD_TX_FRAME_MAX 1522
#define XRD_QM_DS_MIN 160
#define XRD_QM_DS_MAX 255
#define XRD_ETYPE_IPV4 0x0800
#define XRD_ETYPE_ARP 0x0806
#define XRD_TX_HLEN 14

/* task-26 recycle rings */
#define M3_FEED_RCYCLE_RING FEED_RCYCLE_RING_ID
#define M3_TX_RCYCLE_RING TX_RCYCLE_RING_ID
#define M3_RECYCLE_ENTRIES 16384
#define M3_RECYCLE_ENTRY_SIZE 8
#define M3_RECYCLE_RING_BUDGET 2048
#define M3_RECYCLE_POLL_BUDGET 512
#define M3_RECYCLE_POLL_MS 20
#define M3_RECYCLE_INTERRUPT_THRESHOLD 64
#define M3_FEED_RING_BUDGET 1024
#define M3_FEED_RING_LOW_WATERMARK(e) ((e) - ((e) >> 2))

/* task-28 sa_flush */
#define M3_SA_FLUSH_MIN_MS 10
#define M3_SA_FLUSH_LOG_EVERY 64

/* DP3 ARL add / software SA learn */
#define M3_ARL_TRACK_MAX 512
#define M3_ARL_EXTRA_MAX 16
#define M3_ARL_DEL_MAX 16
#define M3_ARL_LEARN_PENDING_MAX 16
#define M3_ARL_LEARN_LOG_EVERY 64
#define M3_ARL_LEARN_SKIP_LOG_EVERY (1u << 20)
#define M3_ARL_PKTBUF_SIZE 2048U
#define M3_ARL_AGE_MAX_SEC 86400

/* task-30 RNR core1 profiling trace */
#define XRD_RNR_TRACE_MIN_MS 100
#define XRD_RNR_TRACE_MAX_MS 3000

static int m3_irq = -1;
static bool m3_irq_ok;
static bool m3_masked;
static unsigned int m3_printed;
static atomic_t m3_rx_packets = ATOMIC_INIT(0);
static atomic_t m3_rx_errors = ATOMIC_INIT(0);
static atomic_t m3_irq_count = ATOMIC_INIT(0);

/* task-63b: optional stock CPU data rings 3 (TC0/LOW) and 4 (TC1/HIGH). */
struct xrdp_m3_r34_arg {
	unsigned int ring_id;
	unsigned int rxq;
	u32 bit;
	const char *name;
	int irq;
	bool irq_ok;
	bool masked;
};
static struct xrdp_m3_r34_arg xrdp_m3_r34_args[2] = {
	{ M3_CPU_LOW_RING, M3_CPU_LOW_RING, 1u << M3_CPU_LOW_RING, "rx3", -1, false, false },
	{ M3_CPU_HIGH_RING, M3_CPU_HIGH_RING, 1u << M3_CPU_HIGH_RING, "rx4", -1, false, false },
};
static bool g_rx3_created, g_rx4_created;
static unsigned int g_rx3_entries, g_rx4_entries;
static bdmf_phys_addr_t g_rx3_base, g_rx3_rw, g_rx4_base, g_rx4_rw;
static atomic_t g_rx34_packets = ATOMIC_INIT(0);
static atomic_t g_rx34_errors = ATOMIC_INIT(0);
static atomic_t g_rx34_irqs = ATOMIC_INIT(0);

static bool xrdp_m3_ring34_active(void)
{
	if (stage != 3)
		return false;
	if (ring34 >= 0)
		return ring34 != 0;
	return recycle_rings != 0;
}

/* Chosen feed ring geometry; g_feed_entries==0 until created in this load. */
static unsigned int g_feed_entries;
static bdmf_phys_addr_t g_feed_base;
static bdmf_phys_addr_t g_feed_rw;

static struct delayed_work xrdp_m3_live_dwork;
static bool xrdp_m3_live_stop = true;
static DEFINE_MUTEX(xrdp_m3_live_lock);
static DEFINE_MUTEX(xrdp_m3_rnr_trace_lock);
/* p134: early trace state (armed in xrdp_m3_post_enable_hook, stopped by sysfs dump). */
static bool xrdp_m3_early_active;
static DEFINE_MUTEX(xrdp_m3_early_lock);

/* task-89 state: sampler kthread, auto RNR trace and explicit experiment hooks. */
static struct task_struct *xrdp_m3_sample_task;
static atomic_t g_sample_runs = ATOMIC_INIT(0);
static atomic_t g_sample_printed = ATOMIC_INIT(0);
static atomic_t g_sample_changes = ATOMIC_INIT(0);
static struct delayed_work xrdp_m3_trace_auto_dwork;
static bool xrdp_m3_trace_auto_stop = true;
static struct delayed_work xrdp_m3_exp_dwork;
static bool xrdp_m3_exp_stop = true;
static bool xrdp_m3_exp_auto_pending;
static unsigned long xrdp_m3_exp_auto_start;
static DEFINE_MUTEX(xrdp_m3_exp_lock);

/* task-26 recycle rings 17/18 state and serialized consumers. */
static bool g_rec17_created, g_rec18_created;
static unsigned int g_rec17_entries, g_rec18_entries;
static bdmf_phys_addr_t g_rec17_base, g_rec17_rw, g_rec18_base, g_rec18_rw;
static int g_rec17_irq = -1, g_rec18_irq = -1;
static bool g_rec17_irq_ok, g_rec18_irq_ok;
static atomic_t g_rec17_freed = ATOMIC_INIT(0), g_rec18_freed = ATOMIC_INIT(0);
static atomic_t g_rec17_irqs = ATOMIC_INIT(0), g_rec18_irqs = ATOMIC_INIT(0);
static atomic_t g_rec17_poll_freed = ATOMIC_INIT(0), g_rec18_poll_freed = ATOMIC_INIT(0);
static atomic_t g_rec17_written = ATOMIC_INIT(0), g_rec18_written = ATOMIC_INIT(0);
static atomic_t g_rec17_read = ATOMIC_INIT(0), g_rec18_read = ATOMIC_INIT(0);
static u32 g_rec17_last_w, g_rec17_last_r, g_rec18_last_w, g_rec18_last_r;
static bool g_rec17_idx_init, g_rec18_idx_init;
static struct delayed_work xrdp_m3_rec_dwork;
static bool xrdp_m3_rec_stop = true;
static DEFINE_MUTEX(xrdp_m3_rec_lock);
static DEFINE_SPINLOCK(xrdp_m3_ier_lock);

struct xrdp_m3_rec_irq_arg {
	unsigned int ring_id;
	u32 bit;
	const char *name;
	atomic_t *freed;
	atomic_t *irqs;
	atomic_t *poll_freed;
};
static struct xrdp_m3_rec_irq_arg xrdp_m3_rec_arg17 = {
	M3_FEED_RCYCLE_RING, 1u << M3_FEED_RCYCLE_RING, "rec17",
	&g_rec17_freed, &g_rec17_irqs, &g_rec17_poll_freed,
};
static struct xrdp_m3_rec_irq_arg xrdp_m3_rec_arg18 = {
	M3_TX_RCYCLE_RING, 1u << M3_TX_RCYCLE_RING, "rec18",
	&g_rec18_freed, &g_rec18_irqs, &g_rec18_poll_freed,
};

/* task-63: feed/recycle kthreads (stock rdpa_cpu_ex.c lifecycle, no bdmf int layer). */
static struct task_struct *xrdp_m3_feed_task;
static struct task_struct *xrdp_m3_rec_task;
static DECLARE_WAIT_QUEUE_HEAD(xrdp_m3_feed_wait);
static DECLARE_WAIT_QUEUE_HEAD(xrdp_m3_rec_wait);
static bool xrdp_m3_feed_wake;
static bool xrdp_m3_rec_wake;
static bool xrdp_m3_rec_poll_wake;
static int g_feed_irq = -1;
static bool g_feed_irq_ok;
static bool g_feed_ier_armed;
static atomic_t g_feed_irqs = ATOMIC_INIT(0);
static atomic_t g_feed_fill_calls = ATOMIC_INIT(0);
static atomic_t g_feed_filled = ATOMIC_INIT(0);
static atomic_t g_feed_fill_short = ATOMIC_INIT(0);
static atomic_t g_feed_fill_full = ATOMIC_INIT(0);
static atomic_t g_feed_fill_nomem = ATOMIC_INIT(0);
static atomic_t g_feed_fill_ok = ATOMIC_INIT(0);
static atomic_t g_feed_fill_other = ATOMIC_INIT(0);
static atomic_t g_feed_min_queued = ATOMIC_INIT(-1);
static bool g_feed_first_err_done;
static u32 xrdp_m3_gbpm_total(void);
static u32 xrdp_m3_gbpm_avail(void);

/* task-28 ARL flush state. */
static struct delayed_work xrdp_m3_sa_dwork;
static bool xrdp_m3_sa_stop = true;
static bool g_sa_mac_valid;
static u8 g_sa_mac[6];
static atomic_t g_sa_attempts = ATOMIC_INIT(0);
static atomic_t g_sa_flushed = ATOMIC_INIT(0);
static atomic_t g_sa_misses = ATOMIC_INIT(0);
static atomic_t g_sa_find_errors = ATOMIC_INIT(0);
static atomic_t g_sa_remove_errors = ATOMIC_INIT(0);
static atomic_t g_sa_all_ticks = ATOMIC_INIT(0);
static atomic_t g_sa_all_scanned = ATOMIC_INIT(0);
static atomic_t g_sa_all_removed = ATOMIC_INIT(0);
static atomic_t g_sa_all_errors = ATOMIC_INIT(0);

/* DP3 ARL write / software SA learn state. */
struct xrdp_m3_arl_track {
	u8 mac[6];
	u16 vid;
};
struct xrdp_m3_arl_learn_req {
	u8 mac[6];
	u16 vid;
	u16 vport;
};
struct xrdp_m3_arl_static_req {
	u8 mac[6];
	u16 vid;
	u8 vport;
	u8 sa_action;
	u8 da_action;
};
struct xrdp_m3_arl_del_req {
	u8 mac[6];
	u16 vid;
};
static bool g_arl_add_mac_valid;
static u8 g_arl_add_mac[6];
static bool g_arl_static_armed;
static const u8 g_arl_mcast_macs[3][6] = {
	{ 0xff, 0xff, 0xff, 0xff, 0xff, 0xff },
	{ 0x01, 0x00, 0x5e, 0x00, 0x00, 0x00 },
	{ 0x33, 0x33, 0x00, 0x00, 0x00, 0x00 },
};
static struct xrdp_m3_arl_static_req g_arl_extra[M3_ARL_EXTRA_MAX];
static unsigned int g_arl_extra_cnt;
static struct xrdp_m3_arl_del_req g_arl_del[M3_ARL_DEL_MAX];
static unsigned int g_arl_del_cnt;
static char g_arl_extra_summary[128];
static char g_arl_del_summary[128];
static atomic_t g_arl_add_fail = ATOMIC_INIT(0);
static atomic_t g_arl_del_err = ATOMIC_INIT(0);
/* p203 M1: serializes every HASH_TABLE_ARL table write/modify/remove. */
static DEFINE_MUTEX(g_arl_mtx);
static DEFINE_SPINLOCK(g_arl_track_lock);
static struct xrdp_m3_arl_track g_arl_track[M3_ARL_TRACK_MAX];
static unsigned int g_arl_track_n;
static bool g_arl_track_full;
static atomic_t g_arl_learned = ATOMIC_INIT(0);
static atomic_t g_arl_learn_fail = ATOMIC_INIT(0);
static atomic_t g_arl_learn_skip = ATOMIC_INIT(0);
static atomic_t g_arl_moved = ATOMIC_INIT(0);
static atomic_t g_arl_static_kept = ATOMIC_INIT(0);
static atomic_t g_arl_age_ticks = ATOMIC_INIT(0);
static atomic_t g_arl_age_kept = ATOMIC_INIT(0);
static atomic_t g_arl_age_removed = ATOMIC_INIT(0);
static atomic_t g_arl_age_errors = ATOMIC_INIT(0);
static struct workqueue_struct *g_arl_learn_wq;
static struct work_struct g_arl_learn_work;
static DEFINE_SPINLOCK(g_arl_learn_lock);
static struct xrdp_m3_arl_learn_req g_arl_learn_pending[M3_ARL_LEARN_PENDING_MAX];
static unsigned int g_arl_learn_head, g_arl_learn_tail, g_arl_learn_pend_cnt;
static bool g_arl_learn_work_queued;
static bool xrdp_m3_arl_stop = true;
static struct delayed_work g_arl_age_dwork;
static bool g_arl_age_stop = true;
static void xrdp_m3_arl_learn_rx(const rdpa_cpu_rx_info_t *info);
static void xrdp_m3_arl_track_del(const u8 mac[6], u16 vid);

/* C1: bridge membership / FDB synchronization state (g_arl_mtx protects
 * ARL, bridge maps and FDB pins; bridge_members is also read locklessly
 * from the RX hook). */
#define M3_BRIDGE_VPORTS	6
#define M3_WAN_VPORT		1
#define M3_LOCAL_MAC_MAX	16
#define M3_FDB_PIN_MAX		256
#define M3_FDB_EV_MAX		128
#define M3_FDB_NOTIFY_MAX	128
struct xrdp_m3_fdb_pin {
	bool used;
	u8 mac[6];
	u16 vid;
	u8 vport;
};
struct xrdp_m3_fdb_ev {
	u8 mac[6];
	u16 vid;
	u8 vport;
	bool add;
	bool by_user;
};
struct xrdp_m3_fdb_notify {
	u8 mac[6];
	u16 vid;
	u8 vport;
	bool add;
};
static struct xrdp_m3_fdb_pin g_fdb_pins[M3_FDB_PIN_MAX];
static unsigned int g_fdb_pin_cnt;
static DEFINE_SPINLOCK(g_fdb_ev_lock);
static struct xrdp_m3_fdb_ev g_fdb_ev[M3_FDB_EV_MAX];
static unsigned int g_fdb_ev_head, g_fdb_ev_tail, g_fdb_ev_cnt;
static DEFINE_SPINLOCK(g_fdb_notify_lock);
static struct xrdp_m3_fdb_notify g_fdb_notify[M3_FDB_NOTIFY_MAX];
static unsigned int g_fdb_notify_head, g_fdb_notify_tail, g_fdb_notify_cnt;
static u32 g_bridge_members;
static u32 g_bridge_iso[M3_BRIDGE_VPORTS];
static bool g_bridge_hash_ready[M3_BRIDGE_VPORTS];
static u8 g_local_macs[M3_LOCAL_MAC_MAX][6];
static unsigned int g_local_mac_cnt;
static DEFINE_SPINLOCK(g_local_mac_lock);
static struct workqueue_struct *g_bridge_wq;
static struct work_struct g_bridge_refresh_work;
static struct work_struct g_fdb_event_work;
static struct work_struct g_fdb_notify_work;
static bool g_bridge_sync_started;
static bool g_bridge_netdev_nb_reg;
static bool g_bridge_switchdev_nb_reg;
static atomic_t g_bridge_updates = ATOMIC_INIT(0);
static atomic_t g_bridge_cleared = ATOMIC_INIT(0);
static atomic_t g_fdb_ev_add = ATOMIC_INIT(0);
static atomic_t g_fdb_ev_del = ATOMIC_INIT(0);
static atomic_t g_fdb_ev_dropped = ATOMIC_INIT(0);
static atomic_t g_fdb_pin_skipped = ATOMIC_INIT(0);
static atomic_t g_fdb_skip_nonmember = ATOMIC_INIT(0);
static atomic_t g_arl_notify_add = ATOMIC_INIT(0);
static atomic_t g_arl_notify_del = ATOMIC_INIT(0);
static atomic_t g_arl_notify_dropped = ATOMIC_INIT(0);
static atomic_t g_arl_learn_skip_local = ATOMIC_INIT(0);
static atomic_t g_arl_learn_skip_unbridged = ATOMIC_INIT(0);
static bool xrdp_m3_arl_bridge_dynamic(void);
static bool xrdp_m3_arl_is_pinned(const u8 mac[6], u16 vid);
static bool xrdp_m3_arl_param_pinned(const u8 mac[6], u16 vid);
static int xrdp_m3_fdb_pin_lookup(const u8 mac[6], u16 vid);
static bool xrdp_m3_fdb_pin_del(const u8 mac[6], u16 vid);
static void xrdp_m3_arl_track_add(const u8 mac[6], u16 vid);
static int xrdp_m3_arl_write(const u8 mac[6], u16 vid, u32 vport,
			     u32 sa_action, u32 da_action, bool track,
			     bool log, const char *tag);
static struct net_device *xrdp_m3_bridge_vport_dev(u8 vport);
static void xrdp_m3_fdb_queue_notify(const u8 mac[6], u16 vid, u8 vport,
				     bool add);
static void xrdp_m3_arl_remove_vport_entries(u32 members,
					     unsigned int *removed);

/* task-53 CDLY deferred init_flow_vport state. */
static struct delayed_work xrdp_m3_cdly_dwork;
static bool m3_cdly_pending;
static bool m3_cdly_stop = true;

extern RING_DESCTIPTOR host_ring[D_NUM_OF_RING_DESCRIPTORS];

static inline void xrdp_m3_dcache_inval(void *addr, size_t len)
{
#if defined(CONFIG_ARM64)
	unsigned long start = (unsigned long)addr & ~63UL;
	unsigned long end = ((unsigned long)addr + len + 63UL) & ~63UL;

	while (start < end) {
		asm volatile("dc ivac, %0" :: "r" (start) : "memory");
		start += 64;
	}
	asm volatile("dsb ish" ::: "memory");
#else
	(void)addr;
	(void)len;
#endif
}

/* Read host-side recycle ring read/write indices (write idx updated by RNR in DDR). */
static int xrdp_m3_rec_host_idx(unsigned int ring_id, uint32_t *ri, uint32_t *wi)
{
	RING_DESCTIPTOR *r = &host_ring[ring_id];

	if (!r->read_idx || !r->write_idx)
		return -ENODEV;
	xrdp_m3_dcache_inval(r->write_idx, sizeof(uint16_t));
	xrdp_m3_dcache_inval(r->read_idx, sizeof(uint16_t));
	*ri = swap2bytes(*r->read_idx);
	*wi = swap2bytes(*r->write_idx);
	return 0;
}

/* DP2: accumulate recycle-ring write/read index deltas (mod entries). */
static void xrdp_m3_rec_account(unsigned int ring_id)
{
	RING_DESCTIPTOR *r = &host_ring[ring_id];
	unsigned int entries = r->num_of_entries;
	atomic_t *written, *read;
	u32 *last_w, *last_r, dw, dr;
	bool *init;
	uint32_t ri = 0, wi = 0;

	if (!entries)
		return;
	if (ring_id == M3_FEED_RCYCLE_RING) {
		written = &g_rec17_written;
		read = &g_rec17_read;
		last_w = &g_rec17_last_w;
		last_r = &g_rec17_last_r;
		init = &g_rec17_idx_init;
	} else if (ring_id == M3_TX_RCYCLE_RING) {
		written = &g_rec18_written;
		read = &g_rec18_read;
		last_w = &g_rec18_last_w;
		last_r = &g_rec18_last_r;
		init = &g_rec18_idx_init;
	} else {
		return;
	}
	if (xrdp_m3_rec_host_idx(ring_id, &ri, &wi))
		return;
	if (!*init) {
		*last_w = wi;
		*last_r = ri;
		*init = true;
		return;
	}
	dw = (wi - *last_w) & (entries - 1);
	dr = (ri - *last_r) & (entries - 1);
	if (dw)
		atomic_add(dw, written);
	if (dr)
		atomic_add(dr, read);
	*last_w = wi;
	*last_r = ri;
}

/* Serialize RNR IER bit17/18 updates with RXQ0 so no bit is lost. */
static int xrdp_m3_ier_modify(u32 set_bits, u32 clear_bits, u32 *out)
{
	unsigned long flags;
	u32 ier = 0, nv;
	int rc;

	spin_lock_irqsave(&xrdp_m3_ier_lock, flags);
	rc = ag_drv_ubus_slv_rnr_intr_ctrl_ier_get(&ier);
	if (!rc) {
		nv = (ier & ~clear_bits) | set_bits;
		rc = ag_drv_ubus_slv_rnr_intr_ctrl_ier_set(nv);
		ier = nv;
	}
	spin_unlock_irqrestore(&xrdp_m3_ier_lock, flags);
	if (out)
		*out = ier;
	return rc;
}

/* Defined in rdd_cpu_rx.c/rdp_cpu_ring.c, not in their public headers. */
extern void rdd_cpu_exc_tc_to_rxq_set(rdpa_cpu_port port, uint8_t tc, uint8_t rxq);
extern void rdp_recycle_buf_to_feed(void *pdata);
/* Defined in rdp_drv_rnr.c; copies remapped RNR_MEM_BLOCK.addr[] to rdp_runner_core_addr[] (no HW access). */
extern void drv_rnr_cores_addr_init(void);
/* Defined in rdp_drv_rnr.c but not declared in rdp_drv_rnr.h. */
extern void drv_rnr_profiling_core_init(uint8_t core_id);
extern void drv_rnr_profiling_clear_trace(uint8_t core_id);
/* Defined in rdd_common.c: NULL until rdd_rx_default_flow_init() runs (data_path_init in this load). */
extern rx_def_flow_context_t *g_rx_flow_context_ptr;
extern hash_config_t g_hash_cfg;

/* Support exports (old bcm_support_probe.ko has these, but not bcm_pmc_xrdp_init). */
extern int BcmMemReserveGetByName(char *name, void **addr, unsigned int *size);
extern unsigned int g_board_size_power_of_2;
extern void bcm_ubus_config(void);
extern int log2_32(unsigned int value);
extern int ubus_master_decode_wnd_cfg(MST_PORT_NODE node, int win,
				       unsigned int phys_addr,
				       unsigned int size_power_of_2,
				       int port_id, unsigned int cache_bit_en);
extern int bcm_misc_xfi_port_get(void);
extern uintptr_t bcm_io_block_virt_base_get(uint32_t block_index, uint32_t phys_base);
extern void remap_ru_block_single(uint32_t block_index, ru_block_rec *ru_block, uint32_t phys_base);
static void xrdp_m3_diag_qm_indir_ctrl(const char *tag, bool all);
static void xrdp_m3_diag_tx_path(const char *tag);

/*
 * bcm_lport_phys exports (port/drivers/Module.symvers).  The vendor
 * mac_drv.h is DUAL/GPL and pulls in os_dep.h; define only the leading ABI
 * fields we use.  Offsets/sizes are checked against that header below.
 */
#define XRD_LPORT_PORT_NUM	5
#define XRD_LPORT_PORTS_MASK	0x1f
#define XRD_MAC_TYPE_LPORT	2
#define XRD_LPORT_MUX_GPHY	8
/* LPORT_PORT_MUX_SELECT: PORT_UNAVAIL=0..PORT_HSGMII=6, PORT_XFI=7, PORT_GPHY=8, PORT_RGMII=9. */
#define XRD_LPORT_MUX_XFI	7
#define XRD_MAC_SPEED_UNKNOWN	0
#define XRD_MAC_SPEED_10	1
#define XRD_MAC_SPEED_100	2
#define XRD_MAC_SPEED_1000	3
#define XRD_MAC_SPEED_2500	4
#define XRD_MAC_SPEED_5000	5
#define XRD_MAC_SPEED_10000	6
#define XRD_MAC_DUPLEX_UNKNOWN	0
#define XRD_MAC_DUPLEX_HALF	1
#define XRD_MAC_DUPLEX_FULL	2

struct xrdp_m3_mac_dev;
struct xrdp_m3_mac_cfg {
	int speed;
	int duplex;
};
struct xrdp_m3_mac_stats {
	u64 rx_byte, rx_packet, rx_frame_64, rx_frame_65_127, rx_frame_128_255;
	u64 rx_frame_256_511, rx_frame_512_1023, rx_frame_1024_1518;
	u64 rx_frame_1519_mtu, rx_multicast_packet, rx_broadcast_packet;
	u64 rx_unicast_packet, rx_alignment_error, rx_frame_length_error;
	u64 rx_code_error, rx_carrier_sense_error, rx_fcs_error;
	u64 rx_undersize_packet, rx_oversize_packet, rx_fragments, rx_jabber;
	u64 rx_overflow, rx_control_frame, rx_pause_control_frame;
	u64 rx_unknown_opcode, rx_fifo_errors, rx_dropped;
	u64 tx_byte, tx_packet, tx_frame_64, tx_frame_65_127, tx_frame_128_255;
	u64 tx_frame_256_511, tx_frame_512_1023, tx_frame_1024_1518;
	u64 tx_frame_1519_mtu, tx_fcs_error, tx_multicast_packet;
	u64 tx_broadcast_packet, tx_unicast_packet, tx_total_collision;
	u64 tx_jabber_frame, tx_oversize_frame, tx_undersize_frame;
	u64 tx_fragments_frame, tx_error, tx_underrun, tx_excessive_collision;
	u64 tx_late_collision, tx_single_collision, tx_multiple_collision;
	u64 tx_pause_control_frame, tx_deferral_packet, tx_excessive_deferral_packet;
	u64 tx_control_frame, tx_fifo_errors, tx_dropped;
};
struct xrdp_m3_mac_drv {
	int mac_type;
	int pad0;
	char *name;
	int initialized;
	int pad1;
	int (*init)(struct xrdp_m3_mac_dev *self);
	int (*enable)(struct xrdp_m3_mac_dev *self);
	int (*disable)(struct xrdp_m3_mac_dev *self);
	int (*cfg_get)(struct xrdp_m3_mac_dev *self, struct xrdp_m3_mac_cfg *cfg);
	int (*cfg_set)(struct xrdp_m3_mac_dev *self, struct xrdp_m3_mac_cfg *cfg);
	int (*pause_set)(struct xrdp_m3_mac_dev *self, int rx_enable,
			 int tx_enable, char *src_addr);
	int (*pause_get)(struct xrdp_m3_mac_dev *self, int *rx_enable,
			 int *tx_enable);
	int (*stats_get)(struct xrdp_m3_mac_dev *self,
			 struct xrdp_m3_mac_stats *stats);
	int (*stats_clear)(struct xrdp_m3_mac_dev *self);
	int (*mtu_set)(struct xrdp_m3_mac_dev *self, int mtu);
	int (*eee_set)(struct xrdp_m3_mac_dev *self, int enable);
	int (*dev_add)(struct xrdp_m3_mac_dev *self);
	int (*dev_del)(struct xrdp_m3_mac_dev *self);
	int (*drv_init)(struct xrdp_m3_mac_drv *mac_drv);
	int (*loopback_set)(struct xrdp_m3_mac_dev *self, int loopback);
};
struct xrdp_m3_mac_dev {
	struct xrdp_m3_mac_drv *mac_drv;
	int mac_id;
	void *priv;
};

typedef char xrdp_m3_chk_mac_dev_size[(sizeof(struct xrdp_m3_mac_dev) == 24) ? 1 : -1];
typedef char xrdp_m3_chk_mac_drv_init_off[(offsetof(struct xrdp_m3_mac_drv, init) == 24) ? 1 : -1];
typedef char xrdp_m3_chk_mac_drv_enable_off[(offsetof(struct xrdp_m3_mac_drv, enable) == 32) ? 1 : -1];
typedef char xrdp_m3_chk_mac_drv_disable_off[(offsetof(struct xrdp_m3_mac_drv, disable) == 40) ? 1 : -1];
typedef char xrdp_m3_chk_mac_drv_cfg_get_off[(offsetof(struct xrdp_m3_mac_drv, cfg_get) == 48) ? 1 : -1];
typedef char xrdp_m3_chk_mac_drv_cfg_set_off[(offsetof(struct xrdp_m3_mac_drv, cfg_set) == 56) ? 1 : -1];
typedef char xrdp_m3_chk_mac_drv_pause_set_off[(offsetof(struct xrdp_m3_mac_drv, pause_set) == 64) ? 1 : -1];
typedef char xrdp_m3_chk_mac_drv_stats_get_off[(offsetof(struct xrdp_m3_mac_drv, stats_get) == 80) ? 1 : -1];
typedef char xrdp_m3_chk_mac_drv_mtu_set_off[(offsetof(struct xrdp_m3_mac_drv, mtu_set) == 96) ? 1 : -1];
typedef char xrdp_m3_chk_mac_drv_eee_set_off[(offsetof(struct xrdp_m3_mac_drv, eee_set) == 104) ? 1 : -1];
typedef char xrdp_m3_chk_mac_drv_loopback_off[(offsetof(struct xrdp_m3_mac_drv, loopback_set) == 136) ? 1 : -1];
typedef char xrdp_m3_chk_mac_drv_size[(sizeof(struct xrdp_m3_mac_drv) == 144) ? 1 : -1];
typedef char xrdp_m3_chk_mac_cfg_size[(sizeof(struct xrdp_m3_mac_cfg) == 8) ? 1 : -1];
typedef char xrdp_m3_chk_mac_stats_size[(sizeof(struct xrdp_m3_mac_stats) == 456) ? 1 : -1];

/* Handles kept for post-stage3 read-only diagnostics (mac_dev_get is not exported). */
static struct xrdp_m3_mac_dev *xrdp_m3_lport_devs[XRD_LPORT_PORT_NUM];
static phy_dev_t *xrdp_m3_phys[XRD_LPORT_PORT_NUM];

/* PH2: asynchronous EGPHY link wait + link_cfg retry after lport bring-up. */
struct xrdp_m3_phy_watch {
	struct delayed_work dwork;
	unsigned int port;
	struct xrdp_m3_mac_dev *dev;
	phy_dev_t *phy;
	u64 start_ns;
	u32 polls;
	bool active;
};
static struct xrdp_m3_phy_watch xrdp_m3_phy_watch[XRD_LPORT_PORT_NUM];
static bool xrdp_m3_phy_watch_stop = true;
static atomic_t g_phy_link_up = ATOMIC_INIT(0);
static atomic_t g_phy_linkcfg_rc = ATOMIC_INIT(0);

extern int mac_drivers_set(void);
extern int mac_driver_init(int mac_type);
extern struct xrdp_m3_mac_dev *mac_dev_add(int mac_type, int mac_id, void *priv);
extern int mac_dev_del(struct xrdp_m3_mac_dev *mac_dev);

/* data_path_init() is declared in the proprietary data_path_init.h (option A). */
extern int data_path_init(dpi_params_t *dpi_params);

/* RU blocks linked into the GPL closure.  BBH_RX/TX are handled separately. */
extern const ru_block_rec QM_BLOCK;
extern const ru_block_rec DQM_BLOCK;
extern const ru_block_rec RNR_MEM_BLOCK;
extern const ru_block_rec RNR_INST_BLOCK;
extern const ru_block_rec RNR_CNTXT_BLOCK;
extern const ru_block_rec RNR_PRED_BLOCK;
extern const ru_block_rec RNR_REGS_BLOCK;
extern const ru_block_rec RNR_QUAD_BLOCK;
extern const ru_block_rec PSRAM_BLOCK;
extern const ru_block_rec FPM_BLOCK;
extern const ru_block_rec DSPTCHR_BLOCK;
extern const ru_block_rec UBUS_MSTR_BLOCK;
extern const ru_block_rec UBUS_SLV_BLOCK;
extern const ru_block_rec XLIF_RX_IF_BLOCK;
extern const ru_block_rec XLIF_TX_IF_BLOCK;
extern const ru_block_rec SBPM_BLOCK;
extern const ru_block_rec DMA_BLOCK;
extern const ru_block_rec TCAM_BLOCK;
extern const ru_block_rec HASH_BLOCK;
extern const ru_block_rec CNPL_BLOCK;
extern const ru_block_rec NATC_BLOCK;
extern const ru_block_rec NATC_ENG_BLOCK;
extern const ru_block_rec NATC_CFG_BLOCK;
extern const ru_block_rec NATC_CTRS_BLOCK;
extern const ru_block_rec NATC_KEY_MASK_BLOCK;
extern const ru_block_rec NATC_DDR_CFG_BLOCK;
extern const ru_block_rec NATC_INDIR_BLOCK;
extern const ru_block_rec BBH_TX_BLOCK;
extern const ru_block_rec BBH_RX_BLOCK;
extern unsigned long BBH_RX_ADDRS[];
extern unsigned long BBH_TX_ADDRS[];

static const ru_block_rec * const xrdp_ru_blocks[] = {
	&QM_BLOCK, &DQM_BLOCK, &RNR_MEM_BLOCK, &RNR_INST_BLOCK,
	&RNR_CNTXT_BLOCK, &RNR_PRED_BLOCK, &RNR_REGS_BLOCK, &RNR_QUAD_BLOCK,
	&PSRAM_BLOCK, &FPM_BLOCK, &DSPTCHR_BLOCK, &UBUS_MSTR_BLOCK,
	&UBUS_SLV_BLOCK, &XLIF_RX_IF_BLOCK, &XLIF_TX_IF_BLOCK, &SBPM_BLOCK,
	&DMA_BLOCK, &TCAM_BLOCK, &HASH_BLOCK, &CNPL_BLOCK,
	&NATC_BLOCK, &NATC_ENG_BLOCK, &NATC_CFG_BLOCK, &NATC_CTRS_BLOCK,
	&NATC_KEY_MASK_BLOCK, &NATC_DDR_CFG_BLOCK, &NATC_INDIR_BLOCK,
};

static const u16 xrdp_pmb_devs[] = {
	PMB_ADDR_XRDP, PMB_ADDR_XRDP_QM,
	PMB_ADDR_XRDP_RC_QUAD0, PMB_ADDR_XRDP_RC_QUAD1,
	PMB_ADDR_XRDP_RC_QUAD2, PMB_ADDR_XRDP_RC_QUAD3,
};

struct xrdp_m3_ctx {
	bool bpcm_ok;
	bool all_zones_on;
	unsigned int xrdp_zones;
	bool freq_ok;
	unsigned int freq_mhz;
	void *fpm_va;
	unsigned int fpm_size;
	void *rnr_va;
	unsigned int rnr_size;
	bool reserves_ok;
	unsigned long xrdp_virt;
	unsigned long wan_virt;
	bool map_ok;
	bool wan_map_ok;
	dpi_params_t dpi;
	bool dpi_ok;
	bool remapped;
	bool powered;
};

static struct xrdp_m3_ctx ctx;

static u8 xrdp_m3_cpu_redirect_read(void)
{
	u8 rb = 0xff;

	RDD_CPU_REDIRECT_MODE_ENTRY_MODE_READ_G(rb, RDD_CPU_REDIRECT_MODE_ADDRESS_ARR, 0);
	return rb;
}

static void xrdp_m3_cpu_redirect_apply(void)
{
	u8 v, rb;

	if (cpu_redirect_mode < 0) {
		pr_info("xrdp_m3: cpu_redirect_mode=off (-1); image4 0x1bf9 untouched readback=%u\n",
			xrdp_m3_cpu_redirect_read());
		return;
	}
	v = (u8)cpu_redirect_mode;
	RDD_CPU_REDIRECT_MODE_ENTRY_MODE_WRITE_G(v, RDD_CPU_REDIRECT_MODE_ADDRESS_ARR, 0);
	rb = xrdp_m3_cpu_redirect_read();
	pr_info("xrdp_m3: cpu_redirect_mode write=%u readback=%u (mode %d; RDD_CPU_REDIRECT_MODE image4+0x1bf9)\n",
		v, rb, cpu_redirect_mode);
}

struct xrdp_m3_tx_state {
	bool ready;
	bool auto_reply;
	int port;
	u16 qm_q;
	u8 src_mac[6];
	bool auto_src_mac;
	u8 board_ip[4];
	u8 test_board_ip[4];
	bool test_board_ip_override;
	u8 host_ip[4];
	u32 sent;
	u32 errors;
	u32 arp_replies;
	u32 icmp_replies;
	u32 skipped;
	u32 test_sent;
};

static struct xrdp_m3_tx_state tx;

/* PH3: per-lport TX state (DS queue/flow/scheduler + counters). */
struct xrdp_m3_tx_port {
	bool ready;
	int port;
	u16 qm_q;
	u32 sent;
	u32 errors;
	u32 alloc_fail;
	u32 db_err;
	u32 free_fail;
};
static struct xrdp_m3_tx_port txp[XRD_LPORT_PORT_NUM];
static bool tx_reply_ready;

/* p192 DP4: serialise FPM alloc + QM doorbell across netdev/debugfs/auto-reply. */
static DEFINE_SPINLOCK(xrdp_m3_tx_frame_lock);
static DEFINE_MUTEX(xrdp_m3_dbg_tx_lock);
static bool xrdp_m3_dbg_removing;
static atomic_t xrdp_m3_fpm_alloc_ok = ATOMIC_INIT(0);
static atomic_t xrdp_m3_fpm_alloc_fail = ATOMIC_INIT(0);
static atomic_t xrdp_m3_fpm_free_ok = ATOMIC_INIT(0);
static atomic_t xrdp_m3_fpm_free_fail = ATOMIC_INIT(0);
static struct dentry *xrdp_m3_dbg_dir;

/* M2 spike: trap-reason histogram and NATC single-entry diagnostic state. */
#define XRD_M3_REASON_NUM 64
static atomic_t xrdp_m3_reason_cnt[XRD_M3_REASON_NUM];
static DEFINE_MUTEX(xrdp_m3_m2_lock);
struct xrdp_m3_m2_natc {
	bool added;
	bool is_fwd;
	u8 dir;
	u32 idx;
	u32 vport;
	u32 tx_vport;
	u32 src_ip;
	u32 dst_ip;
	u16 sport;
	u16 dport;
	u8 proto;
	u16 vlan;
	u8 key[NATC_MAX_ENTRY_LEN];
	u8 res[NATC_MAX_ENTRY_LEN];
	u32 hit;
	u32 bytes;
	int last_add_rc;
	int last_get_rc;
	int last_del_rc;
};
static struct xrdp_m3_m2_natc m2_natc = { .dir = 1 };

static void xrdp_m3_reason_account(u32 reason)
{
	if (reason < XRD_M3_REASON_NUM)
		atomic_inc(&xrdp_m3_reason_cnt[reason]);
}

typedef char xrdp_m3_chk_tx_desc_size[(sizeof(RDD_CPU_TX_DESCRIPTOR_DTS) == 16) ? 1 : -1];

static void probe_pll_freq(void)
{
	u32 ch01 = 0, ndiv = 0, pdiv = 0;
	unsigned int freq = 0;
	unsigned long fret;
	int r0, r1, r2;

	r0 = ReadBPCMRegister(PMB_ADDR_RDPPLL, 0x0b, &ch01);
	r1 = ReadBPCMRegister(PMB_ADDR_RDPPLL, 0x11, &ndiv);
	r2 = ReadBPCMRegister(PMB_ADDR_RDPPLL, 0x12, &pdiv);
	pr_info("xrdp_m3: RDPPLL dev=%#x ch01_cfg=%#010x(ret=%d) decndiv=%#010x(ret=%d) decpdiv=%#010x(ret=%d)\n",
		PMB_ADDR_RDPPLL, ch01, r0, ndiv, r1, pdiv, r2);

	fret = get_rdp_freq(&freq);
	pr_info("xrdp_m3: get_rdp_freq ret=%lu rdp_freq=%u MHz\n", fret, freq);
	if (!r0 && !r1 && !r2 && freq) {
		ctx.freq_ok = true;
		ctx.freq_mhz = freq;
	}
}

static int bpcm_read_zones(u16 dev, u32 *cap_out, unsigned int *zones_out,
			   bool *all_on, bool verbose)
{
	u32 cap = 0, sr = 0, ctrl;
	unsigned int i, nz;
	bool on = true;
	int ret;

	ret = ReadBPCMRegister(dev, BPCM_REG_CAPABILITIES, &cap);
	if (ret) {
		pr_warn("xrdp_m3: PMB(%#x) capabilities read failed: %d\n", dev, ret);
		return ret;
	}
	nz = cap & 0xff;
	if (nz < 1 || nz > BPCM_MAX_ZONES)
		nz = 1;
	ret = ReadBPCMRegister(dev, BPCM_REG_SR_CONTROL, &sr);
	if (verbose || ret)
		pr_info("xrdp_m3: PMB(%#x) capabilities=%#010x zones=%u sr_control=%#010x(ret=%d)\n",
			dev, cap, nz, sr, ret);
	if (ret)
		return ret;

	for (i = 0; i < nz; i++) {
		int off = BPCM_REG_ZONE(i);

		ret = ReadBPCMRegister(dev, off, &ctrl);
		if (ret) {
			pr_warn("xrdp_m3: PMB(%#x) zone%u read failed: %d\n", dev, i, ret);
			return ret;
		}
		if (!(ctrl & ZONE_CTL_PWR_ON_STATE))
			on = false;
		if (verbose)
			pr_info("xrdp_m3: PMB(%#x) zone%u ctrl=%#010x pwr_on=%u pwr_off=%u\n",
				dev, i, ctrl, !!(ctrl & ZONE_CTL_PWR_ON_STATE),
				!!(ctrl & ZONE_CTL_PWR_OFF_STATE));
	}
	if (cap_out)
		*cap_out = cap;
	if (zones_out)
		*zones_out = nz;
	if (all_on)
		*all_on = on;
	return 0;
}

static void probe_bpcm_all(bool verbose)
{
	bool all = true;
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(xrdp_pmb_devs); i++) {
		bool on = false;
		u32 cap = 0;
		unsigned int nz = 0;

		if (bpcm_read_zones(xrdp_pmb_devs[i], &cap, &nz, &on, verbose)) {
			all = false;
			continue;
		}
		if (i == 0) {
			ctx.bpcm_ok = true;
			ctx.xrdp_zones = nz;
		}
		if (!on)
			all = false;
	}
	ctx.all_zones_on = ctx.bpcm_ok && all;
	pr_info("xrdp_m3: BPCM summary bpcm_ok=%d all_zones_on=%d\n",
		ctx.bpcm_ok, ctx.all_zones_on);
}

static void probe_reserves(void)
{
	char key[32];
	int ret;

	ctx.fpm_va = NULL;
	ctx.fpm_size = 0;
	ctx.rnr_va = NULL;
	ctx.rnr_size = 0;

	strscpy(key, "fpm_pool", sizeof(key));
	ret = BcmMemReserveGetByName(key, &ctx.fpm_va, &ctx.fpm_size);
	pr_info("xrdp_m3: reserve fpm_pool ret=%d va=%px size=%u (%#x)\n",
		ret, ctx.fpm_va, ctx.fpm_size, ctx.fpm_size);

	strscpy(key, "rnr_tbls", sizeof(key));
	ret = BcmMemReserveGetByName(key, &ctx.rnr_va, &ctx.rnr_size);
	pr_info("xrdp_m3: reserve rnr_tbls ret=%d va=%px size=%u (%#x)\n",
		ret, ctx.rnr_va, ctx.rnr_size, ctx.rnr_size);

	ctx.reserves_ok = ctx.fpm_va && ctx.rnr_va && ctx.fpm_size && ctx.rnr_size;
}

static void probe_maps(void)
{
	ctx.xrdp_virt = bcm_io_block_address[XRDP_IDX];
	ctx.wan_virt = bcm_io_block_address[WANBBH_IDX];
	ctx.map_ok = ctx.xrdp_virt &&
		(bcm_io_blocks[XRDP_IDX].size >= (unsigned int)XRDP_SIZE);
	ctx.wan_map_ok = ctx.wan_virt != 0;

	pr_info("xrdp_m3: XRDP idx=%d phys=%#lx size=%#x virt=%#lx map_ok=%d\n",
		XRDP_IDX, (unsigned long)XRDP_PHYS_BASE,
		bcm_io_blocks[XRDP_IDX].size, ctx.xrdp_virt, ctx.map_ok);
	pr_info("xrdp_m3: WANBBH idx=%d phys=%#lx size=%#x virt=%#lx map_ok=%d\n",
		WANBBH_IDX, (unsigned long)WANBBH_PHYS_BASE,
		bcm_io_blocks[WANBBH_IDX].size, ctx.wan_virt, ctx.wan_map_ok);
}

static int xrdp_build_dpi(void)
{
	dpi_params_t *d = &ctx.dpi;
	u32 fpm_size = ctx.fpm_size;

	memset(d, 0, sizeof(*d));
	d->mtu_size = RDPA_MTU;
	d->headroom_size = RDPA_DS_LITE_HEADROOM_SIZE;
	d->bcmsw_tag = (bcm_tag_t)XRD_BCMSW_TAG_NONE;
	d->rdp_ddr_pkt_base_virt = ctx.fpm_va;
	d->rdp_ddr_rnr_tables_base_virt = ctx.rnr_va;
	d->enabled_port_map = 0;
	d->runner_freq = ctx.freq_mhz;
	d->bbh_id_gbe_wan = BBH_ID_NULL;
	d->number_of_ds_queues = XRD_QM_DS_DEFAULT;
	d->number_of_us_queues = XRD_QM_US_DEFAULT;
	d->number_of_service_queues = XRD_QM_SVC_DEFAULT;
	d->dpu_split_scheduling_mode = 0;
	d->iptv_table_size = hash_max_256_entries_per_engine;
	d->arl_table_size = hash_max_256_entries_per_engine;
	d->xfi_port = bcm_misc_xfi_port_get();

	if ((FPM_BUF_SIZE_256 * FPM_BUF_MAX_BASE_BUFFS) >= RDPA_MTU)
		d->fpm_buf_size = FPM_BUF_SIZE_256;
	else if ((FPM_BUF_SIZE_512 * FPM_BUF_MAX_BASE_BUFFS) >= RDPA_MTU)
		d->fpm_buf_size = FPM_BUF_SIZE_512;
	else if ((FPM_BUF_SIZE_1K * FPM_BUF_MAX_BASE_BUFFS) >= RDPA_MTU)
		d->fpm_buf_size = FPM_BUF_SIZE_1K;
	else
		d->fpm_buf_size = FPM_BUF_SIZE_2K;

	/* Vendor rdpa_system_hw_cfg.c:205-221: grow the token for >128M. */
	if (d->fpm_buf_size == FPM_BUF_SIZE_256) {
		if ((fpm_size >> 20) >= 128)
			d->fpm_buf_size = FPM_BUF_SIZE_2K;
		else if ((fpm_size >> 20) >= 64)
			d->fpm_buf_size = FPM_BUF_SIZE_1K;
		else if ((fpm_size >> 20) >= 32)
			d->fpm_buf_size = FPM_BUF_SIZE_512;
	}

	pr_info("xrdp_m3: dpi_params mtu=%u headroom=%u bcmsw_tag=%d runner_freq=%u fpm_buf_size=%u\n",
		d->mtu_size, d->headroom_size, (int)d->bcmsw_tag, d->runner_freq,
		d->fpm_buf_size);
	pr_info("xrdp_m3: dpi_params queues ds=%u us=%u svc=%u iptv=%d arl=%d xfi=%d wan_bbh=%u\n",
		d->number_of_ds_queues, d->number_of_us_queues,
		d->number_of_service_queues, (int)d->iptv_table_size,
		(int)d->arl_table_size, d->xfi_port, d->bbh_id_gbe_wan);
	pr_info("xrdp_m3: dpi_params fpm=%px rnr_tbls=%px (fpm tokens need %u bytes, have %u)\n",
		d->rdp_ddr_pkt_base_virt, d->rdp_ddr_rnr_tables_base_virt,
		d->fpm_buf_size * TOTAL_FPM_TOKENS, fpm_size);

	if (!ctx.freq_ok || !ctx.reserves_ok || !ctx.map_ok)
		return -ENODEV;
	if (fpm_size < d->fpm_buf_size * TOTAL_FPM_TOKENS) {
		pr_err("xrdp_m3: fpm pool too small for selected buffer size\n");
		return -ENOMEM;
	}
	ctx.dpi_ok = true;
	return 0;
}

static bool block_is_mapped(const ru_block_rec *blk)
{
	return blk && blk->addr && blk->addr_count && blk->addr[0] >= ctx.xrdp_virt;
}

static void dump_remap_plan(void)
{
	unsigned long base = ctx.map_ok ?
		bcm_io_block_virt_base_get(XRDP_IDX, XRDP_PHYS_BASE) : 0;
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(xrdp_ru_blocks); i++) {
		const ru_block_rec *b = xrdp_ru_blocks[i];
		unsigned long a0 = (b->addr && b->addr_count) ? b->addr[0] : 0;
		bool mapped = block_is_mapped(b);
		unsigned long plan = mapped || !base ? a0 : a0 + base;

		pr_info("xrdp_m3: ru %-10s n=%u phys=%#lx %s=%#lx\n",
			b->name, b->addr_count, a0,
			mapped ? "virt" : "plan", plan);
	}
	pr_info("xrdp_m3: ru BBH_RX     n=%u lan0=%#lx pon=%#lx\n",
		BBH_RX_BLOCK.addr_count, BBH_RX_ADDRS[0], BBH_RX_ADDRS[BBH_ID_PON]);
	pr_info("xrdp_m3: ru BBH_TX     n=%u lan0=%#lx pon=%#lx\n",
		BBH_TX_BLOCK.addr_count, BBH_TX_ADDRS[0], BBH_TX_ADDRS[BBH_ID_PON]);
}

static int remap_ru_blocks_m2(void)
{
	unsigned long xb, wb;
	unsigned int i;

	if (!ctx.map_ok)
		return -ENODEV;
	xb = bcm_io_block_virt_base_get(XRDP_IDX, XRDP_PHYS_BASE);
	wb = ctx.wan_map_ok ?
		bcm_io_block_virt_base_get(WANBBH_IDX, WANBBH_PHYS_BASE) : 0;
	pr_info("xrdp_m3: remap virt_base XRDP=%#lx WANBBH=%#lx\n", xb, wb);

	for (i = 0; i < ARRAY_SIZE(xrdp_ru_blocks); i++) {
		const ru_block_rec *b = xrdp_ru_blocks[i];
		unsigned long before;

		if (!b->addr || !b->addr_count)
			continue;
		if (block_is_mapped(b))
			continue;
		before = b->addr[0];
		remap_ru_block_single(XRDP_IDX, (ru_block_rec *)b,
				      (uint32_t)XRDP_PHYS_BASE);
		pr_info("xrdp_m3: remap %-10s %#lx -> %#lx\n",
			b->name, before, b->addr[0]);
		if (!block_is_mapped(b)) {
			pr_err("xrdp_m3: remap %s produced %#lx outside XRDP window\n",
				b->name, b->addr[0]);
			return -EIO;
		}
	}

	if (BBH_RX_ADDRS[0] < ctx.xrdp_virt) {
		for (i = BBH_ID_FIRST; i < BBH_ID_PON; i++) {
			BBH_RX_ADDRS[i] += xb;
			BBH_TX_ADDRS[i] += xb;
		}
	}
	if (ctx.wan_map_ok && BBH_RX_ADDRS[BBH_ID_PON] < ctx.wan_virt) {
		BBH_RX_ADDRS[BBH_ID_PON] += wb;
		BBH_TX_ADDRS[BBH_ID_PON] += wb;
	}
	if (BBH_RX_ADDRS[0] < ctx.xrdp_virt) {
		pr_err("xrdp_m3: BBH LAN addresses were not remapped\n");
		return -EIO;
	}
	if (!ctx.wan_map_ok)
		pr_warn("xrdp_m3: WANBBH is not mapped; BBH_ID_PON left physical (unused by data_path_init)\n");
	pr_info("xrdp_m3: BBH lan0 rx=%#lx tx=%#lx pon rx=%#lx tx=%#lx\n",
		BBH_RX_ADDRS[0], BBH_TX_ADDRS[0],
		BBH_RX_ADDRS[BBH_ID_PON], BBH_TX_ADDRS[BBH_ID_PON]);
	ctx.remapped = true;
	return 0;
}

static unsigned long rnr_regs_virt(unsigned int idx)
{
	unsigned long a = RNR_REGS_BLOCK.addr[idx];

	if (a >= ctx.xrdp_virt)
		return a;
	return ctx.xrdp_virt + (a - XRDP_PHYS_BASE);
}

static void rnr_readback(const char *tag)
{
	static const unsigned int cores[] = { 0, 2 };
	unsigned int i;

	if (!ctx.map_ok || !ctx.powered) {
		pr_info("xrdp_m3: RNR readback (%s) skipped (map_ok=%d powered=%d)\n",
			tag, ctx.map_ok, ctx.powered);
		return;
	}
	for (i = 0; i < ARRAY_SIZE(cores); i++) {
		unsigned int c = cores[i];
		void __iomem *p = (void __iomem *)rnr_regs_virt(c);
		u32 gctl = readl(p + RNR_REG_GLOBAL_CTRL);
		u32 gcfg = readl(p + RNR_REG_GEN_CFG);

		pr_info("xrdp_m3: RNR[%02u] %s global_ctrl=%#010x gen_cfg=%#010x\n",
			c, tag, gctl, gcfg);
	}
}

static int bpcm_power_on_device(u16 dev, unsigned int *zones_out)
{
	u32 cap = 0, ctrl, value;
	unsigned int i, nz;
	int ret;

	ret = ReadBPCMRegister(dev, BPCM_REG_CAPABILITIES, &cap);
	if (ret) {
		pr_warn("xrdp_m3: PMB(%#x) capabilities read failed: %d\n", dev, ret);
		return ret;
	}
	nz = cap & 0xff;
	if (nz < 1 || nz > BPCM_MAX_ZONES)
		nz = 1;
	if (zones_out)
		*zones_out = nz;
	for (i = 0; i < nz; i++) {
		int off = BPCM_REG_ZONE(i);

		ret = ReadBPCMRegister(dev, off, &ctrl);
		if (ret)
			return ret;
		if (ctrl & ZONE_CTL_PWR_ON_STATE) {
			pr_info("xrdp_m3: PMB(%#x) zone%u already pwr_on ctrl=%#010x\n",
				dev, i, ctrl);
			continue;
		}
		value = ctrl;
		value &= ~ZONE_CTL_PWR_DN_REQ;
		value |= ZONE_CTL_DPG_CTL_EN | ZONE_CTL_PWR_UP_REQ |
			 ZONE_CTL_MEM_PWR_CTL_EN | ZONE_CTL_BLK_RESET_ASSERT;
		pr_info("xrdp_m3: PMB(%#x) zone%u power ctrl %#010x -> %#010x\n",
			dev, i, ctrl, value);
		ret = WriteBPCMRegister(dev, off, value);
		if (ret)
			return ret;
	}
	return 0;
}

static bool pmb_all_zones_on(const u16 *devs, const unsigned int *zones, int n)
{
	int i;
	unsigned int z;

	for (i = 0; i < n; i++) {
		for (z = 0; z < zones[i]; z++) {
			u32 ctrl = 0;
			int ret = ReadBPCMRegister(devs[i], BPCM_REG_ZONE(z),
						   &ctrl);

			if (ret || !(ctrl & ZONE_CTL_PWR_ON_STATE))
				return false;
		}
	}
	return true;
}

static int wait_powered(const u16 *devs, const unsigned int *zones, int n)
{
	int polls;

	for (polls = 0; polls < 400; polls++) {
		if (pmb_all_zones_on(devs, zones, n)) {
			pr_info("xrdp_m3: all PMB zones powered after %d polls\n",
				polls);
			return 0;
		}
		usleep_range(500, 1000);
	}
	pr_err("xrdp_m3: PMB zones did not report PWR_ON within 400 polls\n");
	return -ETIMEDOUT;
}

static int bpcm_sr_clear(u16 dev)
{
	u32 reg = 0, val, rb = 0;
	int i, ret;

	ret = ReadBPCMRegister(dev, BPCM_REG_SR_CONTROL, &reg);
	if (ret) {
		pr_err("xrdp_m3: PMB(%#x) sr_control clear read failed: %d\n",
			dev, ret);
		return ret;
	}
	val = reg & 0xffffff00u;
	ret = WriteBPCMRegister(dev, BPCM_REG_SR_CONTROL, val);
	if (ret) {
		pr_err("xrdp_m3: PMB(%#x) sr_control clear write %#010x failed: %d\n",
			dev, val, ret);
		return ret;
	}
	for (i = 0; i < BPCM_SR_CLEAR_POLL_TRIES; i++) {
		ret = ReadBPCMRegister(dev, BPCM_REG_SR_CONTROL, &rb);
		if (!ret && rb == val) {
			pr_info("xrdp_m3: PMB(%#x) sr_control %#010x -> %#010x (clear, readback=%#010x, tries=%d)\n",
				dev, reg, val, rb, i + 1);
			return 0;
		}
		if (i + 1 < BPCM_SR_CLEAR_POLL_TRIES)
			usleep_range(BPCM_SR_CLEAR_POLL_US,
				     BPCM_SR_CLEAR_POLL_US + 1000);
	}
	pr_err("xrdp_m3: PMB(%#x) sr clear FAILED: expected=%#010x readback=%#010x read_ret=%d after %d tries; aborting before data_path_init\n",
		dev, val, rb, ret, BPCM_SR_CLEAR_POLL_TRIES);
	return -EIO;
}

static int bpcm_sr_release(u16 dev)
{
	u32 rb = 0;
	int i, wret = 0, rret = -EAGAIN;

	for (i = 0; i < BPCM_SR_RELEASE_TRIES; i++) {
		rret = -EAGAIN;
		wret = WriteBPCMRegister(dev, BPCM_REG_SR_CONTROL,
					 BPCM_SR_RELEASE_VALUE);
		if (!wret) {
			rret = ReadBPCMRegister(dev, BPCM_REG_SR_CONTROL, &rb);
			if (!rret && rb == BPCM_SR_RELEASE_VALUE) {
				pr_info("xrdp_m3: PMB(%#x) sr_control write %#010x (release) readback=%#010x tries=%d\n",
					dev, BPCM_SR_RELEASE_VALUE, rb,
					i + 1);
				return 0;
			}
		}
		if (i == 0)
			pr_warn("xrdp_m3: PMB(%#x) sr release retry: write=%#010x wret=%d rret=%d readback=%#010x (up to ~1s)\n",
				dev, BPCM_SR_RELEASE_VALUE, wret, rret, rb);
		if (i + 1 < BPCM_SR_RELEASE_TRIES)
			usleep_range(BPCM_SR_RELEASE_POLL_US,
				     BPCM_SR_RELEASE_POLL_US + 1000);
	}
	pr_err("xrdp_m3: PMB(%#x) sr release FAILED: write=%#010x wret=%d rret=%d readback=%#010x after %d tries (~1s); aborting before data_path_init\n",
		dev, BPCM_SR_RELEASE_VALUE, wret, rret, rb,
		BPCM_SR_RELEASE_TRIES);
	return -EIO;
}

/* Vendor pmc_xrdp.c sequence: power all, clear all resets, release all, credits. */
static int xrdp_power_reset(bool do_readback)
{
	unsigned int zones[ARRAY_SIZE(xrdp_pmb_devs)] = { 0 };
	int i, ret, status = 0;

	for (i = 0; i < ARRAY_SIZE(xrdp_pmb_devs); i++) {
		ret = bpcm_power_on_device(xrdp_pmb_devs[i], &zones[i]);
		if (ret) {
			pr_err("xrdp_m3: power-on PMB(%#x) failed: %d\n",
				xrdp_pmb_devs[i], ret);
			status |= ret;
		}
	}
	if (status)
		return status;

	ret = wait_powered(xrdp_pmb_devs, zones, ARRAY_SIZE(xrdp_pmb_devs));
	if (ret)
		return ret;

	for (i = 0; i < ARRAY_SIZE(xrdp_pmb_devs); i++) {
		ret = bpcm_sr_clear(xrdp_pmb_devs[i]);
		if (ret) {
			pr_err("xrdp_m3: sr clear PMB(%#x) failed: %d\n",
				xrdp_pmb_devs[i], ret);
			status |= ret;
		}
	}
	if (status)
		return status;

	for (i = 0; i < ARRAY_SIZE(xrdp_pmb_devs); i++) {
		ret = bpcm_sr_release(xrdp_pmb_devs[i]);
		if (ret) {
			pr_err("xrdp_m3: sr release PMB(%#x) failed: %d\n",
				xrdp_pmb_devs[i], ret);
			status |= ret;
		}
	}
	if (status)
		return status;

	for (i = 0; i < 4; i++) {
		MST_PORT_NODE node = MST_PORT_NODE_RQ0 + i;

		ret = ubus_master_set_token_credits(node, 20, 1);
		pr_info("xrdp_m3: UBUS RQ%d token20 credits=1 ret=%d\n", i, ret);
		if (ret)
			status |= ret;
	}
	if (status)
		return status;

	ctx.powered = true;
	if (do_readback) {
		probe_bpcm_all(true);
		rnr_readback("post-reset");
	}
	pr_info("xrdp_m3: XRDP/QM/Runner-quad power + reset release + VPB credits done\n");
	return 0;
}

static void precheck_all(void)
{
	probe_pll_freq();
	probe_bpcm_all(true);
	probe_reserves();
	probe_maps();
	xrdp_build_dpi();
	dump_remap_plan();
}

static int xrdp_m3_map_irq(int rxq)
{
	struct device_node *gic;
	struct of_phandle_args a = { 0 };
	unsigned int irq;

	gic = of_find_compatible_node(NULL, NULL, "arm,gic-400");
	if (!gic) {
		pr_err("xrdp_m3: no arm,gic-400 node in DT\n");
		return -ENODEV;
	}
	a.np = gic;
	a.args_count = 3;
	a.args[0] = GIC_SPI;
	a.args[1] = 128 + rxq; /* 160 - SPI_TABLE_OFFSET(32) */
	a.args[2] = IRQ_TYPE_LEVEL_HIGH;
	irq = irq_create_of_mapping(&a);
	of_node_put(gic);
	if (!irq || irq == (unsigned int)-1)
		return -ENODEV;
	return (int)irq;
}

static const char *xrdp_m3_vport_name(u16 vport, char *buf, size_t len)
{
	if (vport == 0)
		return "WAN0";
	if (vport >= 1 && vport <= 8) {
		snprintf(buf, len, "LAN%u", vport - 1);
		return buf;
	}
	if (vport >= 9 && vport <= 15) {
		snprintf(buf, len, "CPU%u", vport - 9);
		return buf;
	}
	if (vport == 16)
		return "FLOOD";
	if (vport == 37)
		return "WAN1";
	if (vport == 39)
		return "VIRT";
	snprintf(buf, len, "v%u", vport);
	return buf;
}

static void xrdp_m3_dump_pkt(const rdpa_cpu_rx_info_t *info, unsigned int seq,
			     unsigned int ring)
{
	const u8 *pkt = info->data ? (const u8 *)info->data + info->data_offset : NULL;
	char vbuf[12];
	u16 etype = 0;

	if (!pkt || info->size < 14) {
		pr_info("xrdp_m3: RX#%u ring=%u vport=%u(%s) src_port=%d reason=%u size=%u pkt=%px\n",
			seq, ring, info->vport,
			xrdp_m3_vport_name(info->vport, vbuf, sizeof(vbuf)),
			(int)info->src_port, (int)info->reason, info->size, pkt);
		return;
	}

	etype = ((u16)pkt[12] << 8) | pkt[13];
	pr_info("xrdp_m3: RX#%u ring=%u vport=%u(%s) src_port=%d reason=%u rdata=%#x size=%u dst=%pM src=%pM etype=%#06x\n",
		seq, ring, info->vport,
		xrdp_m3_vport_name(info->vport, vbuf, sizeof(vbuf)),
		(int)info->src_port, (int)info->reason, info->reason_data,
		info->size, pkt, pkt + 6, etype);
}

static int xrdp_m3_parse_ipv4(const char *s, u8 out[4])
{
	const char *p = s;
	int part;

	if (!p || !*p)
		return -EINVAL;
	for (part = 0; part < 4; part++) {
		unsigned int val = 0;
		int digits = 0;

		while (*p >= '0' && *p <= '9') {
			val = val * 10 + (unsigned int)(*p - '0');
			if (val > 255)
				return -EINVAL;
			p++;
			digits++;
		}
		if (!digits)
			return -EINVAL;
		out[part] = (u8)val;
		if (part < 3) {
			if (*p != '.')
				return -EINVAL;
			p++;
		}
	}
	return *p ? -EINVAL : 0;
}

static int xrdp_m3_parse_mac(const char *s, u8 out[6])
{
	const char *p = s;
	int i;

	if (!p || !*p)
		return -EINVAL;
	for (i = 0; i < 6; i++) {
		unsigned int val = 0;
		int digits = 0;

		while (digits < 2) {
			char c = *p;

			if (c >= '0' && c <= '9')
				val = (val << 4) | (unsigned int)(c - '0');
			else if (c >= 'a' && c <= 'f')
				val = (val << 4) | (unsigned int)(c - 'a' + 10);
			else if (c >= 'A' && c <= 'F')
				val = (val << 4) | (unsigned int)(c - 'A' + 10);
			else
				break;
			p++;
			digits++;
		}
		if (!digits)
			return -EINVAL;
		out[i] = (u8)val;
		if (i < 5) {
			if (*p != ':')
				return -EINVAL;
			p++;
		}
	}
	return *p ? -EINVAL : 0;
}

static void xrdp_m3_tx_get_lport_mac(int lport, u8 out[6])
{
	static const u8 fallback[6] = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x01 };

	if (!tx.auto_src_mac) {
		memcpy(out, tx.src_mac, 6);
		return;
	}
	if (lport < 0 || lport >= XRD_LPORT_PORT_NUM ||
	    xrdp_m3_netdev_lport_mac(lport, out))
		memcpy(out, fallback, 6);
}

static unsigned int xrdp_m3_bbh_block_for_lport(unsigned int lport)
{
	/* BCM6858 B0: lport0 -> BBH4 (XLMAC1 RGMII), lport4 -> BBH0 (XLMAC0 10G),
	 * lport1..3 -> BBH1..3.  Data path maps via rdpa_emac_to_bb_id_tx. */
	if (lport == 0)
		return 4;
	if (lport == 4)
		return 0;
	return lport;
}

static int xrdp_m3_tx_parse_params(void)
{
	memset(&tx, 0, sizeof(tx));
	if (tx_port < 0 || tx_port > 4)
		return -EINVAL;
	if (tx_test < 0 || tx_test > XRD_TX_MAX_PKTS)
		return -EINVAL;
	if (tx_gap_ms < 0)
		tx_gap_ms = 0;
	if (tx_gap_ms > XRD_TX_GAP_MAX_MS)
		tx_gap_ms = XRD_TX_GAP_MAX_MS;
	if (xrdp_m3_parse_ipv4(board_ip, tx.board_ip))
		return -EINVAL;
	if (xrdp_m3_parse_ipv4(host_ip, tx.host_ip))
		return -EINVAL;
	memcpy(tx.test_board_ip, tx.board_ip, 4);
	if (tx_board_ip && *tx_board_ip) {
		if (xrdp_m3_parse_ipv4(tx_board_ip, tx.test_board_ip))
			return -EINVAL;
		tx.test_board_ip_override = true;
	}
	memset(tx.src_mac, 0, sizeof(tx.src_mac));
	tx.auto_src_mac = true;
	if (tx_src_mac && *tx_src_mac) {
		if (xrdp_m3_parse_mac(tx_src_mac, tx.src_mac))
			return -EINVAL;
		tx.auto_src_mac = false;
	} else if (src_mac && *src_mac) {
		if (xrdp_m3_parse_mac(src_mac, tx.src_mac))
			return -EINVAL;
		tx.auto_src_mac = false;
	}
	tx.port = tx_port;
	tx.auto_reply = tx_auto_reply;
	return 0;
}

static u16 xrdp_m3_get_be16(const u8 *p)
{
	return (u16)(((u16)p[0] << 8) | p[1]);
}

static void xrdp_m3_put_be16(u8 *p, u16 v)
{
	p[0] = (u8)(v >> 8);
	p[1] = (u8)v;
}

static u16 xrdp_m3_csum(const void *data, size_t len)
{
	const u8 *p = data;
	u32 sum = 0;

	while (len > 1) {
		sum += ((u32)p[0] << 8) | p[1];
		p += 2;
		len -= 2;
	}
	if (len)
		sum += (u32)p[0] << 8;
	while (sum >> 16)
		sum = (sum & 0xffff) + (sum >> 16);
	return (u16)~sum;
}

/* PH3/p192: send one padded Ethernet frame on a specific lport via its own
 * QM queue + FPM copy path.  The whole alloc -> copy -> doorbell sequence is
 * serialised because FPM pool4 is shared by all netdev ports and the debugfs
 * injection path.  The FPM-free on doorbell failure is also under the lock. */
int xrdp_m3_tx_frame_port(int port, const u8 *frame, unsigned int len)
{
	RDD_CPU_TX_DESCRIPTOR_DTS desc;
	bdmf_error_t rc, free_rc;
	u32 fpm_bn = 0;
	unsigned long flags;

	if (port < 0 || port >= XRD_LPORT_PORT_NUM || !txp[port].ready)
		return -ENODEV;
	if (!frame || len < XRD_TX_FRAME_MIN || len > XRD_TX_FRAME_MAX)
		return -EINVAL;

	spin_lock_irqsave(&xrdp_m3_tx_frame_lock, flags);
	rc = drv_fpm_alloc_buffer(len, &fpm_bn);
	if (rc) {
		atomic_inc(&xrdp_m3_fpm_alloc_fail);
		txp[port].alloc_fail++;
		txp[port].errors++;
		tx.errors++;
		spin_unlock_irqrestore(&xrdp_m3_tx_frame_lock, flags);
		pr_warn_ratelimited("xrdp_m3: tx: FPM alloc len=%u failed rc=%d\n",
				    len, (int)rc);
		return -ENOMEM;
	}
	atomic_inc(&xrdp_m3_fpm_alloc_ok);
	drv_fpm_copy_from_host_buffer((void *)frame, fpm_bn & 0xffff, len, 0);

	memset(&desc, 0, sizeof(desc));
	desc.first_level_q = txp[port].qm_q;
	desc.packet_length = len;
	desc.buffer_number_0_or_abs_0 = fpm_bn & 0x3ffff;
	desc.payload_offset_or_abs_1 = 0;
	desc.bn1_or_abs2_or_1588 = 0;
	desc.lan = 1;
	desc.wan_flow_source_port = (u8)(port + 1);
	desc.do_not_recycle = 0;
	desc.color = 0;
	desc.abs = 0;
	desc.valid = 1;

	rc = drv_qm_cpu_tx((uint32_t *)&desc, QM_QUEUE_CPU_TX_EGRESS, 0, 0);
	if (rc) {
		free_rc = drv_fpm_free_buffer(len, fpm_bn);
		if (free_rc) {
			atomic_inc(&xrdp_m3_fpm_free_fail);
			txp[port].free_fail++;
		} else {
			atomic_inc(&xrdp_m3_fpm_free_ok);
		}
		txp[port].db_err++;
		txp[port].errors++;
		tx.errors++;
		spin_unlock_irqrestore(&xrdp_m3_tx_frame_lock, flags);
		pr_warn_ratelimited("xrdp_m3: tx: port=%d doorbell q=%u len=%u fpm_bn=%#x rc=%d free_rc=%d\n",
				    port, QM_QUEUE_CPU_TX_EGRESS, len, fpm_bn,
				    (int)rc, (int)free_rc);
		return -EIO;
	}
	txp[port].sent++;
	tx.sent++;
	spin_unlock_irqrestore(&xrdp_m3_tx_frame_lock, flags);
	if (tx_diag && diag)
		xrdp_m3_diag_qm_indir_ctrl("tx", false);
	return 0;
}

/* Legacy single-port wrapper used by auto-reply / tx_test. */
static int xrdp_m3_tx_frame(const u8 *frame, unsigned int len)
{
	return xrdp_m3_tx_frame_port(tx.port, frame, len);
}

static int xrdp_m3_tx_port_setup_one(int port)
{
	basic_scheduler_cfg_t scfg;
	basic_scheduler_queue_t qcfg;
	bdmf_error_t rc;
	int qbase;

	qbase = drv_qm_get_ds_start();
	if (port < 0 || port >= XRD_LPORT_PORT_NUM) {
		pr_err("xrdp_m3: tx: invalid lport=%d\n", port);
		return -EINVAL;
	}
	if (qbase < XRD_QM_DS_MIN || port > XRD_QM_DS_MAX - qbase) {
		pr_err("xrdp_m3: tx: bad DS queue range start=%d port=%d (need %d..%d)\n",
		       qbase, port, XRD_QM_DS_MIN, XRD_QM_DS_MAX);
		return -ERANGE;
	}
	memset(&txp[port], 0, sizeof(txp[port]));
	txp[port].port = port;
	txp[port].qm_q = (u16)(qbase + port);
	rdd_set_queue_enable(txp[port].qm_q, 1);
	if (tx_qos_map) {
		uint8_t sz = RDPA_BS_TC_TO_QUEUE_TABLE_SIZE;
		uint8_t tc, pbit, qptr = RDD_QOS_MAPPER_ID_MAX_TABLES;
		u16 tx_flow = (u16)(0x100U | (unsigned int)(port + 1));

		for (tc = 0; tc < 8; tc++) {
			rc = rdd_tc_to_queue_entry_set((u16)(port + 1),
						       rdpa_dir_ds, &sz, tc,
						       txp[port].qm_q);
			if (rc) {
				pr_err("xrdp_m3: tx: port=%d tc=%u qos_map failed rc=%d\n",
				       port, (unsigned)tc, (int)rc);
				return -EIO;
			}
		}
		for (pbit = 0; pbit < 8; pbit++) {
			rc = rdd_pbit_to_queue_entry_set((u16)(port + 1),
							 rdpa_dir_ds, pbit,
							 txp[port].qm_q);
			if (rc) {
				pr_err("xrdp_m3: tx: port=%d pbit=%u qos_map failed rc=%d\n",
				       port, (unsigned)pbit, (int)rc);
				return -EIO;
			}
		}
		RDD_TX_FLOW_ENTRY_QOS_TABLE_PTR_READ_G(qptr, RDD_TX_FLOW_TABLE_ADDRESS_ARR,
							tx_flow);
		if (qptr >= RDD_DS_QOS_MAPPER_ID_MAX_TABLES) {
			pr_err("xrdp_m3: tx: port=%d vport=%u qos_table_ptr=%u invalid after qos_map (expect < %d, 64=drop)\n",
			       port, (unsigned)(port + 1), (unsigned)qptr,
			       RDD_DS_QOS_MAPPER_ID_MAX_TABLES);
			return -ENOSPC;
		}
		pr_info("xrdp_m3: tx: qos_map port=%d vport=%u qos_table_ptr=%u qm_q=%u tc0..7/pbit0..7->q%u\n",
			port, (unsigned)(port + 1), (unsigned)qptr,
			(unsigned)txp[port].qm_q, (unsigned)txp[port].qm_q);
	} else {
		pr_warn("xrdp_m3: tx: port=%d tx_qos_map=0 skipped DS TC/PBIT mapping (TX_FLOW qos_table_ptr stays 64=drop)\n",
			port);
	}
	rdd_tx_flow_enable((u16)(port + 1), rdpa_dir_ds, 1);
	{
		unsigned int tf = 0x100U | (unsigned int)(port + 1);
		void __iomem *tfb = ioremap(0x82241e00UL, 0x200);

		if (tfb) {
			u8 raw = readb(tfb + tf);

			pr_info("xrdp_m3: tx: flow[0x%x] raw=%02x valid=%u after rdd_tx_flow_enable\n",
				tf, raw, (raw >> 7) & 1);
			iounmap(tfb);
		} else {
			pr_warn("xrdp_m3: tx: port=%d flow readback ioremap failed\n",
				port);
		}
	}

	memset(&scfg, 0, sizeof(scfg));
	scfg.dwrr_offset = 0;
	scfg.bbh_queue_index = (u8)port;
	rc = rdd_basic_scheduler_cfg(rdpa_dir_ds, (u8)port, &scfg);
	if (rc) {
		pr_err("xrdp_m3: tx: port=%d basic_scheduler_cfg ds sched=%d bbh=%d failed rc=%d\n",
		       port, port, port, (int)rc);
		return -EIO;
	}

	memset(&qcfg, 0, sizeof(qcfg));
	qcfg.qm_queue_index = (u8)txp[port].qm_q;
	qcfg.queue_scheduler_index = 0;
	qcfg.quantum_number = 255;
	rc = rdd_basic_scheduler_queue_cfg(rdpa_dir_ds, (u8)port, &qcfg);
	if (rc) {
		pr_err("xrdp_m3: tx: port=%d basic_scheduler_queue_cfg q=%u sched=%d failed rc=%d\n",
		       port, txp[port].qm_q, port, (int)rc);
		return -EIO;
	}
	txp[port].ready = true;
	if (port == tx.port) {
		tx.qm_q = txp[port].qm_q;
		tx.ready = true;
	}
	pr_info("xrdp_m3: tx: ready port=%d vport=%u qm_q=%u bbh_channel=%d sched=%d quantum=255 ds_start=%d\n",
		port, port + 1, txp[port].qm_q, port, port, qbase);
	return 0;
}

static int xrdp_m3_tx_setup(void)
{
	int i, rc, first_rc = 0, mask, ready_mask = 0;

	if (!netdev_mode)
		return xrdp_m3_tx_port_setup_one(tx_port);

	mask = nd_lport_mask & lport_ports & 0x1f;
	if (!mask) {
		pr_err("xrdp_m3: tx: netdev setup mask=%#x has no LPORT lport0..4 (lport_ports=%#x nd_lport_mask=%#x)\n",
		       mask, lport_ports, nd_lport_mask);
		return -EINVAL;
	}
	for (i = 0; i < XRD_LPORT_PORT_NUM; i++) {
		if (!(mask & (1 << i)))
			continue;
		rc = xrdp_m3_tx_port_setup_one(i);
		if (!rc)
			ready_mask |= 1 << i;
		else if (!first_rc)
			first_rc = rc;
	}
	pr_info("xrdp_m3: tx: netdev setup mask=%#x ready_mask=%#x\n",
		mask, ready_mask);
	return first_rc;
}

static int xrdp_m3_tx_arp_reply(const u8 *pkt, unsigned int len, const u8 smac[6])
{
	u8 frame[XRD_TX_FRAME_MIN];
	int rc;

	if (len < 42)
		return 0;
	if (xrdp_m3_get_be16(pkt + 12) != XRD_ETYPE_ARP)
		return 0;
	if (xrdp_m3_get_be16(pkt + 14) != 1 ||
	    xrdp_m3_get_be16(pkt + 16) != XRD_ETYPE_IPV4 ||
	    pkt[18] != 6 || pkt[19] != 4 ||
	    xrdp_m3_get_be16(pkt + 20) != 1)
		return 0;
	if (memcmp(pkt + 38, tx.board_ip, 4))
		return 0;

	memset(frame, 0, sizeof(frame));
	memcpy(frame, pkt + 22, 6);
	memcpy(frame + 6, smac, 6);
	xrdp_m3_put_be16(frame + 12, XRD_ETYPE_ARP);
	xrdp_m3_put_be16(frame + 14, 1);
	xrdp_m3_put_be16(frame + 16, XRD_ETYPE_IPV4);
	frame[18] = 6;
	frame[19] = 4;
	xrdp_m3_put_be16(frame + 20, 2);
	memcpy(frame + 22, smac, 6);
	memcpy(frame + 28, tx.board_ip, 4);
	memcpy(frame + 32, pkt + 22, 6);
	memcpy(frame + 38, pkt + 28, 4);
	rc = xrdp_m3_tx_frame(frame, sizeof(frame));
	if (rc)
		return rc;
	tx.arp_replies++;
	return 1;
}

static int xrdp_m3_tx_icmp_reply(const u8 *pkt, unsigned int len, const u8 smac[6])
{
	u8 frame[XRD_TX_FRAME_MAX];
	const u8 *ip, *icmp;
	u8 *ipout, *icmpout;
	unsigned int ihl, total, icmp_len, flen;
	u16 csum;
	int rc;

	if (len < XRD_TX_HLEN + 20 + 8)
		return 0;
	if (xrdp_m3_get_be16(pkt + 12) != XRD_ETYPE_IPV4)
		return 0;
	ip = pkt + XRD_TX_HLEN;
	if ((ip[0] >> 4) != 4)
		return 0;
	ihl = (unsigned int)(ip[0] & 0x0f) * 4;
	if (ihl < 20)
		return 0;
	total = xrdp_m3_get_be16(ip + 2);
	if (total < ihl + 8 || total > len - XRD_TX_HLEN)
		return 0;
	if (ip[9] != 1 || memcmp(ip + 16, tx.board_ip, 4))
		return 0;
	if (xrdp_m3_get_be16(ip + 6) & 0x3fff)
		return 0;
	icmp = ip + ihl;
	if (icmp[0] != 8 || icmp[1] != 0)
		return 0;
	icmp_len = total - ihl;
	flen = XRD_TX_HLEN + 20 + icmp_len;
	if (flen > XRD_TX_FRAME_MAX) {
		tx.skipped++;
		return 0;
	}

	memset(frame, 0, sizeof(frame));
	memcpy(frame, pkt + 6, 6);
	memcpy(frame + 6, smac, 6);
	xrdp_m3_put_be16(frame + 12, XRD_ETYPE_IPV4);
	ipout = frame + XRD_TX_HLEN;
	ipout[0] = 0x45;
	ipout[1] = 0;
	xrdp_m3_put_be16((u8 *)ipout + 2, (u16)(20 + icmp_len));
	xrdp_m3_put_be16((u8 *)ipout + 4, 0);
	xrdp_m3_put_be16((u8 *)ipout + 6, 0);
	ipout[8] = 64;
	ipout[9] = 1;
	memcpy((u8 *)ipout + 12, tx.board_ip, 4);
	memcpy((u8 *)ipout + 16, ip + 12, 4);
	csum = xrdp_m3_csum(ipout, 20);
	xrdp_m3_put_be16((u8 *)ipout + 10, csum);
	icmpout = frame + XRD_TX_HLEN + 20;
	icmpout[0] = 0;
	icmpout[1] = 0;
	xrdp_m3_put_be16((u8 *)icmpout + 2, 0);
	memcpy((u8 *)icmpout + 4, icmp + 4, icmp_len - 4);
	csum = xrdp_m3_csum(icmpout, icmp_len);
	xrdp_m3_put_be16((u8 *)icmpout + 2, csum);
	if (flen < XRD_TX_FRAME_MIN)
		flen = XRD_TX_FRAME_MIN;
	rc = xrdp_m3_tx_frame(frame, flen);
	if (rc)
		return rc;
	tx.icmp_replies++;
	return 1;
}

static void xrdp_m3_tx_rx_reply(const rdpa_cpu_rx_info_t *info)
{
	u8 smac[6];
	const u8 *pkt;
	u16 etype;
	int lport;
	int rc = 0;

	if (!tx.auto_reply || !tx.ready || !tx_reply_ready || !info || !info->data)
		return;
	if (info->size < XRD_TX_HLEN || info->size > 2048 ||
	    info->data_offset > 2048 - XRD_TX_HLEN)
		return;
	pkt = (const u8 *)info->data + info->data_offset;
	lport = (info->vport >= 1 && info->vport <= XRD_LPORT_PORT_NUM) ?
		(int)info->vport - 1 : tx.port;
	xrdp_m3_tx_get_lport_mac(lport, smac);
	etype = xrdp_m3_get_be16(pkt + 12);
	if (etype == XRD_ETYPE_ARP)
		rc = xrdp_m3_tx_arp_reply(pkt, info->size, smac);
	else if (etype == XRD_ETYPE_IPV4)
		rc = xrdp_m3_tx_icmp_reply(pkt, info->size, smac);
	if (rc > 0 && diag)
		pr_info_ratelimited("xrdp_m3: tx: auto-reply sent etype=%#06x rx_vport=%u src_port=%d\n",
				    etype, info->vport, (int)info->src_port);
}

static void xrdp_m3_tx_send_test(void)
{
	u8 frame[XRD_TX_FRAME_MIN];
	u8 smac[6];
	int i, rc;

	xrdp_m3_tx_get_lport_mac(tx.port, smac);
	memset(frame, 0, sizeof(frame));
	memset(frame, 0xff, 6);
	memcpy(frame + 6, smac, 6);
	xrdp_m3_put_be16(frame + 12, XRD_ETYPE_ARP);
	xrdp_m3_put_be16(frame + 14, 1);
	xrdp_m3_put_be16(frame + 16, XRD_ETYPE_IPV4);
	frame[18] = 6;
	frame[19] = 4;
	xrdp_m3_put_be16(frame + 20, 1);
	memcpy(frame + 22, smac, 6);
	memcpy(frame + 28, tx.test_board_ip, 4);
	memcpy(frame + 38, tx.host_ip, 4);
	pr_info("xrdp_m3: tx_test: port=%d vport=%u qm_q=%u src=%pM src_from=%s board_ip=%u.%u.%u.%u board_ip_from=%s host_ip=%u.%u.%u.%u count=%d gap_ms=%d\n",
		tx.port, tx.port + 1, tx.qm_q, smac,
		tx.auto_src_mac ? "lport-mac" : "override",
		tx.test_board_ip[0], tx.test_board_ip[1],
		tx.test_board_ip[2], tx.test_board_ip[3],
		tx.test_board_ip_override ? "tx_board_ip" : "board_ip",
		tx.host_ip[0], tx.host_ip[1], tx.host_ip[2], tx.host_ip[3],
		tx_test, tx_gap_ms);
	for (i = 0; i < tx_test; i++) {
		rc = xrdp_m3_tx_frame(frame, sizeof(frame));
		if (!rc)
			tx.test_sent++;
		if (i + 1 < tx_test && tx_gap_ms > 0)
			msleep(tx_gap_ms);
	}
	pr_info("xrdp_m3: tx_test: done sent=%u/%d total_tx=%u errors=%u\n",
		tx.test_sent, tx_test, tx.sent, tx.errors);
	xrdp_m3_diag_tx_path("tx_test");
}


/* ------------------------------------------------------------------ */
/* p192 DP4: read-only debugfs FPM snapshot and run-time TX injection  */
/* hook under /sys/kernel/debug/xrdp_m3/.  The write hook is intentionally */
/* only reachable when netdev_mode=1, because netdev_mode already forces */
/* tx_test=0/tx_auto_reply=0 and owns the per-lport QM queues.          */
/* ------------------------------------------------------------------ */
struct xrdp_m3_fpm_snap {
	fpm_pool_stat p1;
	fpm_pool_stat p2;
	u32 p1_expired, p1_recovered;
	u32 p2_expired, p2_recovered;
	u16 xon, xoff;
	bool p1_ok, p2_ok, c1_ok, c2_ok, xon_ok;
};

static void xrdp_m3_fpm_snapshot(struct xrdp_m3_fpm_snap *s)
{
	memset(s, 0, sizeof(*s));
	s->p1_ok = ag_drv_fpm_pool_stat_get(&s->p1) == 0;
	s->p2_ok = ag_drv_fpm_pool2_stat_get(&s->p2) == 0;
	s->c1_ok = ag_drv_fpm_pool1_count_get(&s->p1_expired, &s->p1_recovered) == 0;
	s->c2_ok = ag_drv_fpm_pool2_count_get(&s->p2_expired, &s->p2_recovered) == 0;
	s->xon_ok = ag_drv_fpm_pool1_xon_xoff_cfg_get(&s->xon, &s->xoff) == 0;
}

static int xrdp_m3_fpm_format(char *buf, size_t size)
{
	struct xrdp_m3_fpm_snap s;
	fpm_pool_cfg cfg;
	int off = 0, rc, i;
	unsigned int dpi_sz;

	memset(&cfg, 0, sizeof(cfg));
	rc = (int)ag_drv_fpm_pool_cfg_get(&cfg);
	dpi_sz = ctx.dpi.fpm_buf_size;
	xrdp_m3_fpm_snapshot(&s);
	off += scnprintf(buf + off, size - off,
		"xrdp_m3: m9_tx_fpm: runtime dpi.fpm_buf_size=%u bytes (len<=%u -> pool4); pool_cfg_get rc=%d code=%u base=%#x base2=%#x\n",
		dpi_sz, dpi_sz, rc, cfg.fpm_buf_size,
		cfg.pool_base_address, cfg.pool_base_address_pool2);
	if (s.p1_ok)
		off += scnprintf(buf + off, size - off,
			"xrdp_m3: m9_tx_fpm: pool1 avail=%u low_wtmk=%u pool_full=%u ovrfl=%u undrfl=%u invalid_frees=%u invalid_multi=%u recover_exp=%u recover_ok=%u count_rc=%d\n",
			s.p1.num_of_tokens_available,
			s.p1.tokens_available_low_wtmk, (unsigned)s.p1.pool_full,
			s.p1.ovrfl, s.p1.undrfl,
			s.p1.num_of_not_valid_token_frees,
			s.p1.num_of_not_valid_token_multi,
			s.p1_expired, s.p1_recovered, (int)!s.c1_ok);
	else
		off += scnprintf(buf + off, size - off,
			"xrdp_m3: m9_tx_fpm: pool1 stat read failed (unknown)\n");
	if (s.p2_ok)
		off += scnprintf(buf + off, size - off,
			"xrdp_m3: m9_tx_fpm: pool2 avail=%u low_wtmk=%u pool_full=%u ovrfl=%u undrfl=%u invalid_frees=%u invalid_multi=%u recover_exp=%u recover_ok=%u count_rc=%d\n",
			s.p2.num_of_tokens_available,
			s.p2.tokens_available_low_wtmk, (unsigned)s.p2.pool_full,
			s.p2.ovrfl, s.p2.undrfl,
			s.p2.num_of_not_valid_token_frees,
			s.p2.num_of_not_valid_token_multi,
			s.p2_expired, s.p2_recovered, (int)!s.c2_ok);
	else
		off += scnprintf(buf + off, size - off,
			"xrdp_m3: m9_tx_fpm: pool2 stat read failed (unknown)\n");
	off += scnprintf(buf + off, size - off,
		"xrdp_m3: m9_tx_fpm: pool4 active_pool_avail=UNKNOWN (POOL4 has no read-only STAT; ALLOC_DEALLOC read would allocate); pool1_xon_xoff rc=%d xon=%u xoff=%u\n",
		(int)!s.xon_ok, s.xon, s.xoff);
	off += scnprintf(buf + off, size - off,
		"xrdp_m3: m9_tx_fpm: sw fpm_alloc_ok=%d fpm_alloc_fail=%d fpm_free_ok=%d fpm_free_fail=%d\n",
		atomic_read(&xrdp_m3_fpm_alloc_ok),
		atomic_read(&xrdp_m3_fpm_alloc_fail),
		atomic_read(&xrdp_m3_fpm_free_ok),
		atomic_read(&xrdp_m3_fpm_free_fail));
	for (i = 0; i < XRD_LPORT_PORT_NUM; i++) {
		if (!txp[i].ready && !txp[i].sent && !txp[i].errors &&
		    !txp[i].alloc_fail && !txp[i].db_err && !txp[i].free_fail)
			continue;
		off += scnprintf(buf + off, size - off,
			"xrdp_m3: m9_tx_fpm: txp[%d] ready=%d qm_q=%u sent=%u errors=%u alloc_fail=%u db_err=%u free_fail=%u\n",
			i, (int)txp[i].ready, txp[i].qm_q, txp[i].sent,
			txp[i].errors, txp[i].alloc_fail, txp[i].db_err,
			txp[i].free_fail);
	}
	return off;
}

struct xrdp_m3_flow_map {
	uint32_t flow_index;
	rdd_rdd_vport vport;
	const char *name;
};

static const struct xrdp_m3_flow_map xrdp_m3_flow_maps[] = {
	/* port0 = XLMAC1_0_RGMII: BB_ID_RX=39 -> RX flow 256+39=295 -> LAN0 vport 1 */
	{ 256 + 39, RDD_LAN0_VPORT, "port0/XLMAC1_0_RGMII->LAN0" },
	/* port1 -> LAN1 vport 2: RX flow 289 = 256 + 33 */
	{ 256 + 33, RDD_LAN1_VPORT, "port1->LAN1" },
	/* port2 -> LAN2 vport 3: RX flow 291 = 256 + 35 */
	{ 256 + 35, RDD_LAN2_VPORT, "port2->LAN2" },
	/* port3 -> LAN3 vport 4: RX flow 293 = 256 + 37 */
	{ 256 + 37, RDD_LAN3_VPORT, "port3->LAN3" },
	/* port4 = XLMAC0_0_10G (XFI): BB_ID_RX=31 -> RX flow 287 -> LAN4 vport 5 */
	{ 256 + 31, RDD_LAN4_VPORT, "port4/XLMAC0_0_10G->LAN4" },
};

/* ---------------- M2 spike (p204): E1/E2/E3 diagnostics ---------------- */
static const unsigned long xrdp_m3_sysconf_bases[12] = {
	0x82300000UL, 0x82320000UL, 0x82340000UL, 0x82360000UL,
	0x82400000UL, 0x82420000UL, 0x82440000UL, 0x82460000UL,
	0x82500000UL, 0x82520000UL, 0x82540000UL, 0x82560000UL,
};

static int xrdp_m3_m2_fc_cfg_off(char *buf, size_t size, int off)
{
	uint32_t three_tuple = 0xffffffff;
	unsigned int i;

	RDD_NAT_CACHE_CFG_THREE_TUPLE_ENABLE_READ_G(three_tuple,
						    RDD_NAT_CACHE_CFG_ADDRESS_ARR, 0);
	off += scnprintf(buf + off, size - off,
		"xrdp_m3: m2_fc cfg: ffc_param=%d def_flow_mode=%d def_flow_sel=%d def_flow_extra=%#x bridge_iso_map=%#x e5_enable=%d m2_flow_sel_mask=%#x e5_ttl=%d e5_l2_dst_mac=%s e5_l2_src_mac=%s e5_phy_egress=%d e5_tx_flow=%d e5_to_lan=%d e5_actions=%#x e5_fwd_action=%d e5_qos_method=%d e5_tc=%d e5_l2_offset=%d e5_l2_hdr_size=%d e5_l2_tags=%d e5_dir=%d e5_3tup=%d e5_redirect_mode=%d e5_ssid=%d three_tuple_enable=%u e5_queue=%d\n",
		ffc, def_flow_mode, def_flow_sel, def_flow_extra, bridge_iso_map, e5_enable,
		m2_flow_sel_mask, e5_ttl,
		e5_l2_dst_mac ? e5_l2_dst_mac : "",
		e5_l2_src_mac ? e5_l2_src_mac : "",
		e5_phy_egress, e5_tx_flow, e5_to_lan,
		(unsigned)(e5_actions & 0xffff), e5_fwd_action,
		e5_qos_method, e5_tc, e5_l2_offset, e5_l2_hdr_size,
		e5_l2_tags, e5_dir, e5_3tup, e5_redirect_mode, e5_ssid,
		(unsigned)((three_tuple == 0xffffffff) ? 0 : (three_tuple & 1)),
		e5_queue);
	for (i = 0; i < ARRAY_SIZE(xrdp_m3_sysconf_bases); i++) {
		void __iomem *p = ioremap(xrdp_m3_sysconf_bases[i] + 0x1b68, 0x8);
		u8 b4 = 0xff, b5 = 0xff;

		if (p) {
			b4 = readb(p + 4);
			b5 = readb(p + 5);
			iounmap(p);
		}
		off += scnprintf(buf + off, size - off,
			"xrdp_m3: m2_fc core%u SYS_CONF@%#lx: byte4=%#x full_flow_cache=%u byte5=%#x force_ic_ip_flow=%u%s\n",
			i + 4, xrdp_m3_sysconf_bases[i] + 0x1b68, b4,
			(unsigned)((b4 >> 7) & 1), b5,
			(unsigned)(b5 != 0), p ? "" : " (ioremap failed)");
	}
	{
		void __iomem *p = ioremap(xrdp_m3_sysconf_bases[4] +
					  RDD_RX_FLOW_CONTEXT_DDR_ADDR_ADDRESS_ARR[4], 0x8);
		u32 hi = 0, lo = 0;

		if (p) {
			hi = readl(p);
			lo = readl(p + 4);
			iounmap(p);
		}
		off += scnprintf(buf + off, size - off,
			"xrdp_m3: m2_fc RX_FLOW_CONTEXT_DDR_ADDR core4@%#lx: hi=%#010x lo=%#010x%s\n",
			xrdp_m3_sysconf_bases[4] +
				(unsigned long)RDD_RX_FLOW_CONTEXT_DDR_ADDR_ADDRESS_ARR[4],
			hi, lo, p ? "" : " (ioremap failed)");
	}
	return off;
}

static int xrdp_m3_m2_flow_ctx_off(char *buf, size_t size, int off)
{
	static const u32 flows[] = {295, 289, 291, 293, 287};
	u32 list[7];
	unsigned int i, n = 0, j;

	for (i = 0; i < ARRAY_SIZE(flows); i++)
		list[n++] = flows[i];
	if (def_flow_sel > 0) {
		for (i = 0; i < n; i++)
			if (list[i] == (u32)def_flow_sel)
				break;
		if (i == n && n < ARRAY_SIZE(list))
			list[n++] = (u32)def_flow_sel;
	}
	for (i = 0; i < n; i++) {
		RDD_RULE_BASED_CONTEXT_ENTRY_DTS e;
		const u8 *raw = NULL;

		memset(&e, 0, sizeof(e));
		if (g_rx_flow_context_ptr && list[i] < 320)
			rdd_rx_default_flow_context_get(list[i], &e);
		if (g_rx_flow_context_ptr && list[i] < 320)
			raw = (const u8 *)g_rx_flow_context_ptr +
			      list[i] * sizeof(rx_def_flow_context_t);
		off += scnprintf(buf + off, size - off,
			"xrdp_m3: m2_fc dctx[%u]: raw16=%*phN byte1_bit0=%u struct_fb=%u (tbl=%s)\n",
			list[i], raw ? 16 : 0, raw ? raw : (const u8 *)"",
			raw ? (unsigned)(raw[1] & 1) : 0,
			(unsigned)e.flow_based_forward,
			g_rx_flow_context_ptr ? "mapped" : "NULL");
	}
	(void)j;
	return off;
}

static int xrdp_m3_m2_reason_off(char *buf, size_t size, int off)
{
	unsigned int i;
	u32 total = 0, any = 0;

	for (i = 0; i < XRD_M3_REASON_NUM; i++) {
		s32 v = atomic_read(&xrdp_m3_reason_cnt[i]);

		if (v > 0)
			total += (u32)v;
	}
	off += scnprintf(buf + off, size - off,
		"xrdp_m3: m2_reason full=1 total=%u flow(r2)=%d unknown_sa(r16)=%d ip_flow_miss(r41)=%d\n",
		total, atomic_read(&xrdp_m3_reason_cnt[2]),
		atomic_read(&xrdp_m3_reason_cnt[16]),
		atomic_read(&xrdp_m3_reason_cnt[41]));
	for (i = 0; i < XRD_M3_REASON_NUM; i++) {
		s32 v = atomic_read(&xrdp_m3_reason_cnt[i]);

		if (v > 0)
			any++;
		off += scnprintf(buf + off, size - off,
			"xrdp_m3: m2_reason[%u]=%d%s\n", i, v,
			(i == 2) ? " (flow)" :
			(i == 16) ? " (unknown_sa)" :
			(i == 41) ? " (ip_flow_miss)" : "");
	}
	if (!any)
		off += scnprintf(buf + off, size - off,
			"xrdp_m3: m2_reason[]: no netdev/ring packets counted yet\n");
	return off;
}

static int xrdp_m3_m2_fc_format(char *buf, size_t size)
{
	int off = 0;

	off = xrdp_m3_m2_fc_cfg_off(buf, size, off);
	off = xrdp_m3_m2_flow_ctx_off(buf, size, off);
	off = xrdp_m3_m2_reason_off(buf, size, off);
	return off;
}

struct xrdp_m3_m2_tuple {
	u32 vport;
	u32 src_ip;
	u32 dst_ip;
	u16 sport;
	u16 dport;
};

static int xrdp_m3_m2_e3_compose(const struct xrdp_m3_m2_tuple *t,
				 u8 key[NATC_MAX_ENTRY_LEN],
				 u8 res[NATC_MAX_ENTRY_LEN])
{
	rdpa_ip_flow_key_t k;
	rdd_fc_context_t fc;
	int rc;

	memset(&k, 0, sizeof(k));
	k.src_ip.family = bdmf_ip_family_ipv4;
	k.src_ip.addr.ipv4 = t->src_ip;
	k.dst_ip.family = bdmf_ip_family_ipv4;
	k.dst_ip.addr.ipv4 = t->dst_ip;
	k.src_port = t->sport;
	k.dst_port = t->dport;
	k.prot = 17;
	rc = rdd_ip_class_key_entry_compose(&k, key, (u8)t->vport);
	if (rc)
		return rc;
	memset(&fc, 0, sizeof(fc));
	fc.to_lan = 0;
	fc.actions_vector = rdpa_fc_action_forward;
	fc.fwd_action = RDD_FC_FWD_ACTION_CPU;
	fc.trap_reason = rdpa_cpu_rx_reason_udef_0;
	fc.tx_flow = 0;
	fc.phy_egress_port = 0;
	fc.policer_id = 0;
	fc.ip_version = bdmf_ip_family_ipv4;
	fc.l2_hdr_size = RDD_LAYER2_HEADER_MINIMUM_LENGTH;
	rdd_ip_class_result_entry_compose(&fc, res, rdpa_dir_us);
	return 0;
}

struct xrdp_m3_m2_e5_opts {
	u32 tx_vport;
	u8 proto;
	u16 vlan;
	u8 dst_mac[6];
	u8 src_mac[6];
};

/*
 * p207/p208 M2/E5: forwarding NATC US result.
 * Stock rdpa_ip_class.c:605 sets tx_flow to the egress LAN vport while
 * rdd_ip_class.c:391 documents the field as DS vport; the 8-bit
 * rdd_fc_context_t.tx_flow cannot hold 0x100|vport (0x102 truncates to 2).
 * The TX_FLOW resource index 0x100|vport is derived with to_lan=1; we log it
 * as tx_flow_idx for readability.
 * NOTE: rdpa_fc_action_forward is rdpa_fc_act_forward ("no_fwd" in
 * rdpa_ip_class.c:231). Stock readback rdpa_ip_class_ex.c:142 treats that
 * bit as host/drop exception, so a real forwarding result leaves it CLEAR
 * (only optional ttl action is ORed in).
 * p208: physical_egress_port takes rdd_egress_phy_t (0=eth_lan default,
 * 1=eth_wan/gpon); p207's tx_vport-1 made tx_vport=2 map to eth_wan and
 * prevented LAN egress. All fields can be overridden via 0644 sysfs knobs.
 */
static int xrdp_m3_m2_e5_compose(const struct xrdp_m3_m2_tuple *t,
				 const struct xrdp_m3_m2_e5_opts *o,
				 int dir,
				 u8 key[NATC_MAX_ENTRY_LEN],
				 u8 res[NATC_MAX_ENTRY_LEN])
{
	rdpa_ip_flow_key_t k;
	rdd_fc_context_t fc;
	int eff_tx_flow = (e5_tx_flow >= 0) ? e5_tx_flow : (int)o->tx_vport;
	int eff_l2_size = (o->vlan && e5_l2_hdr_size ==
			   RDD_LAYER2_HEADER_MINIMUM_LENGTH) ?
			  (RDD_LAYER2_HEADER_MINIMUM_LENGTH + 4) : e5_l2_hdr_size;
	int eff_l2_tags = (e5_l2_tags >= 0) ? e5_l2_tags : (o->vlan ? 1 : 0);
	int rc;

	memset(&k, 0, sizeof(k));
	k.src_ip.family = bdmf_ip_family_ipv4;
	k.src_ip.addr.ipv4 = t->src_ip;
	k.dst_ip.family = bdmf_ip_family_ipv4;
	k.dst_ip.addr.ipv4 = t->dst_ip;
	k.src_port = t->sport;
	k.dst_port = t->dport;
	k.prot = o->proto;
	rc = rdd_ip_class_key_entry_compose(&k, key, (u8)t->vport);
	if (rc)
		return rc;

	memset(&fc, 0, sizeof(fc));
	fc.to_lan = e5_to_lan ? 1 : 0;
	fc.tx_flow = (u8)(eff_tx_flow & 0xff);
	fc.phy_egress_port = (u8)(e5_phy_egress & 0xf);
	fc.qos_method = (rdpa_qos_method)(e5_qos_method & 1);
	fc.traffic_class = (u8)((e5_queue >= 0 ? e5_queue : e5_tc) & 0xff);
	fc.actions_vector = (rdpa_fc_action_vec_t)(e5_actions & 0xffff);
	if (e5_ttl)
		fc.actions_vector |= rdpa_fc_action_ttl;
	fc.fwd_action = (rdd_fc_fwd_action_t)(e5_fwd_action & 1);
	fc.trap_reason = rdpa_cpu_rx_reason_udef_0;
	fc.ip_version = bdmf_ip_family_ipv4;
	fc.ssid = (u8)(e5_ssid & 0xf);
	fc.nat_ip.addr.ipv4 = 0;
	fc.nat_port = 0;
	fc.ip_checksum_delta = 0;
	fc.l4_checksum_delta = 0;
	fc.policer_id = 0;
	fc.l2_hdr_offset = (int8_t)e5_l2_offset;
	fc.l2_hdr_number_of_tags = (u8)(eff_l2_tags & 0x3);
	fc.l2_hdr_size = (u8)eff_l2_size;
	memcpy(&fc.l2_header[0], o->dst_mac, 6);
	memcpy(&fc.l2_header[6], o->src_mac, 6);
	if (o->vlan) {
		fc.l2_header[12] = 0x81;
		fc.l2_header[13] = 0x00;
		fc.l2_header[14] = (u8)((o->vlan >> 8) & 0x0f);
		fc.l2_header[15] = (u8)(o->vlan & 0xff);
		fc.l2_header[16] = 0x08;
		fc.l2_header[17] = 0x00;
	} else {
		fc.l2_header[12] = 0x08;
		fc.l2_header[13] = 0x00;
	}
	rdd_ip_class_result_entry_compose(&fc, res,
					  dir == 0 ? rdpa_dir_ds : rdpa_dir_us);
	return 0;
}

static void xrdp_m3_m2_natc_do_add_fwd(const struct xrdp_m3_m2_tuple *t,
				       const struct xrdp_m3_m2_e5_opts *o,
				       int dir)
{
	extern uint32_t g_natc_tbls_num;
	u32 tbl = dir ? 1 : 0;
	int rc;
	u8 flow24, flow58, flow59;
	u32 tx_idx;

	if (!e5_enable) {
		m2_natc.last_add_rc = -EPERM;
		pr_err("xrdp_m3: m2_natc addfwd refused: e5_enable=0 (set e5_enable=1)\n");
		return;
	}
	if (g_natc_tbls_num <= tbl) {
		m2_natc.last_add_rc = -ENODEV;
		pr_err("xrdp_m3: m2_natc addfwd: NATC table %u unavailable (g_natc_tbls_num=%u)\n",
		       tbl, g_natc_tbls_num);
		return;
	}
	if (!ffc) {
		pr_warn("xrdp_m3: m2_natc addfwd: WARNING ffc=0 (E5 requires ffc=1 to reach NATC lookup; packet stays on trap path)\n");
	}
	if (def_flow_mode) {
		unsigned int fi;
		int flow_ok = 0;

		if (t->vport == 0)
			flow_ok = xrdp_m3_m2_flow0_flow_mode() ? 1 : 0;
		else
			for (fi = 0; fi < ARRAY_SIZE(xrdp_m3_flow_maps); fi++) {
				const struct xrdp_m3_flow_map *fm = &xrdp_m3_flow_maps[fi];
				int sel = (def_flow_sel == 0 ||
					   (uint32_t)def_flow_sel == fm->flow_index ||
					   ((uint32_t)fm->vport >= 1 &&
					    (uint32_t)fm->vport <= 5 &&
					    ((m2_flow_sel_mask >>
					      ((uint32_t)fm->vport - 1)) & 1)));

				if ((uint32_t)t->vport == fm->vport && sel)
					flow_ok = 1;
			}
		if (!flow_ok)
			pr_warn("xrdp_m3: m2_natc addfwd: WARNING ingress vport=%u default flow is NOT selected for forw_mode=flow (def_flow_sel=%d def_flow_extra=%#x m2_flow_sel_mask=%#x); set def_flow_sel=0 or lport mask bit 1<<(vport-1) (vport0: def_flow_sel=0 or def_flow_extra bit0)\n",
				t->vport, def_flow_sel, def_flow_extra,
				m2_flow_sel_mask);
		else
			pr_info("xrdp_m3: m2_natc addfwd: ingress vport=%u default flow forw_mode=flow ready (ffc=%d def_flow_mode=%d def_flow_sel=%d def_flow_extra=%#x m2_flow_sel_mask=%#x)\n",
				t->vport, ffc, def_flow_mode, def_flow_sel,
				def_flow_extra, m2_flow_sel_mask);
	} else {
		pr_info("xrdp_m3: m2_natc addfwd: ingress vport=%u uses pkt mode (def_flow_mode=0; NATC lookup still reached when ffc=1)\n",
			t->vport);
	}
	memset(&m2_natc, 0, sizeof(m2_natc));
	m2_natc.is_fwd = true;
	m2_natc.dir = (u8)tbl;
	m2_natc.vport = t->vport;
	m2_natc.tx_vport = o->tx_vport;
	m2_natc.src_ip = t->src_ip;
	m2_natc.dst_ip = t->dst_ip;
	m2_natc.sport = t->sport;
	m2_natc.dport = t->dport;
	m2_natc.proto = o->proto;
	m2_natc.vlan = o->vlan;
	rc = xrdp_m3_m2_e5_compose(t, o, dir, m2_natc.key, m2_natc.res);
	if (rc) {
		m2_natc.last_add_rc = rc;
		pr_err("xrdp_m3: m2_natc addfwd compose failed rc=%d\n", rc);
		return;
	}
	rc = drv_natc_key_result_entry_add(tbl, m2_natc.key, m2_natc.res,
					   &m2_natc.idx);
	m2_natc.last_add_rc = rc;
	m2_natc.added = (rc == 0);
	/* p215 H-F: natc_result_entry_t = wrapper[4] + RDD_FLOW_CACHE_CONTEXT_DTS[60];
	 * flow context byte 58 = to_lan(bit0)|tc<<4|egress_cpu_vport<<7,
	 * byte 59 = tx_flow; fw4 TX_FLOW idx = (u16@ctx+442) & 0x1ff. */
	flow24 = m2_natc.res[4 + 24];
	flow58 = m2_natc.res[4 + 58];
	flow59 = m2_natc.res[4 + 59];
	tx_idx = (u32)((flow58 | ((flow59 & 1) << 8)) & 0x1ff);
	pr_info("xrdp_m3: m2_natc addfwd: dir=%s tbl=%u e5_enable=%d in_vport=%u src=%08x dst=%08x sport=%u dport=%u proto=%u tx_vport=%u vlan=%u tx_flow=%u flow58=%#x flow59=%#x tx_flow_idx=%#x l2=%02x:%02x:%02x:%02x:%02x:%02x->%02x:%02x:%02x:%02x:%02x:%02x l2off=%u l2api=%u l2raw=%d tags=%u e5_ttl=%d phy_egress=%u to_lan=%u actions=%#x fwd_action=%u qos_method=%u tc=%u ssid=%u rc=%d idx=%u key16=%*phN res16=%*phN e5_queue_req=%d queue_byte24=%#x flow_tc=%u\n",
		dir ? "us" : "ds", tbl, e5_enable, t->vport, t->src_ip,
		t->dst_ip, t->sport, t->dport,
		o->proto, o->tx_vport, o->vlan,
		(unsigned)((e5_tx_flow >= 0 ? e5_tx_flow : (int)o->tx_vport) & 0xff),
		(unsigned)flow58, (unsigned)flow59, tx_idx,
		o->dst_mac[0], o->dst_mac[1],
		o->dst_mac[2], o->dst_mac[3], o->dst_mac[4], o->dst_mac[5],
		o->src_mac[0], o->src_mac[1], o->src_mac[2], o->src_mac[3],
		o->src_mac[4], o->src_mac[5], (unsigned)((u8)e5_l2_offset),
		(unsigned)((o->vlan && e5_l2_hdr_size ==
			    RDD_LAYER2_HEADER_MINIMUM_LENGTH) ?
			   (RDD_LAYER2_HEADER_MINIMUM_LENGTH + 4) :
			   e5_l2_hdr_size),
		((o->vlan && e5_l2_hdr_size == RDD_LAYER2_HEADER_MINIMUM_LENGTH) ?
		 (RDD_LAYER2_HEADER_MINIMUM_LENGTH + 4) : e5_l2_hdr_size) -
		RDD_LAYER2_HEADER_MINIMUM_LENGTH,
		(unsigned)(((e5_l2_tags >= 0) ? e5_l2_tags :
			    (o->vlan ? 1 : 0)) & 0x3),
		e5_ttl, (unsigned)(e5_phy_egress & 0xf), (unsigned)(e5_to_lan ? 1 : 0),
		(unsigned)(e5_actions & 0xffff), (unsigned)(e5_fwd_action & 1),
		(unsigned)(e5_qos_method & 1), (unsigned)(e5_tc & 0xff),
		(unsigned)(e5_ssid & 0xf), rc,
		m2_natc.idx, 16, m2_natc.key, 16, m2_natc.res,
		e5_queue, (unsigned)flow24, (unsigned)((flow58 >> 4) & 0x7));
}

static int xrdp_m3_m2_natc_read_state(char *buf, size_t size, int off)
{
	extern uint32_t g_natc_tbls_num;
	const u8 tbl = m2_natc.dir ? 1 : 0;
	tbl_control_t tc;
	natc_ctrl_status cs;
	bdmf_boolean valid = 0;
	u8 rkey[NATC_MAX_ENTRY_LEN] = {};
	u8 rres[NATC_MAX_ENTRY_LEN] = {};
	u64 hit = 0, bytes = 0;
	u32 ctrl0 = 0;
	rdd_fc_context_t dc;
	int rc_k = -1, rc_r = -1, rc_c = -1, rc_tc = -1, rc_cs = -1;

	memset(&dc, 0, sizeof(dc));

	memset(&tc, 0, sizeof(tc));
	memset(&cs, 0, sizeof(cs));
	rc_tc = drv_natc_tbl_ctrl_get(tbl, &tc);
	rc_cs = ag_drv_natc_ctrl_status_get(&cs);
	off += scnprintf(buf + off, size - off,
		"xrdp_m3: m2_natc state: g_natc_tbls_num=%u dir=%s tbl=%u added=%d idx=%u mode=%s vport=%u tx_vport=%u src=%08x dst=%08x sport=%u dport=%u proto=%u vlan=%u add_rc=%d\n",
		g_natc_tbls_num, m2_natc.dir ? "us" : "ds", (unsigned)tbl,
		(int)m2_natc.added, m2_natc.idx,
		m2_natc.is_fwd ? "e5_fwd" : "e3_cpu", m2_natc.vport,
		m2_natc.tx_vport, m2_natc.src_ip, m2_natc.dst_ip,
		m2_natc.sport, m2_natc.dport, (unsigned)m2_natc.proto,
		(unsigned)m2_natc.vlan, m2_natc.last_add_rc);
	off += scnprintf(buf + off, size - off,
		"xrdp_m3: m2_natc tbl[%u]: tbl_ctrl_get rc=%d key_len=%u non_cacheable=%u var_ctx_en=%u\n",
		(unsigned)tbl, rc_tc, (unsigned)tc.key_len, (unsigned)tc.non_cacheable,
		(unsigned)tc.var_context_len_en);
	off += scnprintf(buf + off, size - off,
		"xrdp_m3: m2_natc ctrl_status: get_rc=%d natc_enable=%u natc_reset=%u natc_smem_disable=%u ddr_hash_mode=%u cache_algo=%u eviction_disable=%u\n",
		rc_cs, (unsigned)cs.natc_enable, (unsigned)cs.natc_reset,
		(unsigned)cs.natc_smem_disable, (unsigned)cs.ddr_hash_mode,
		(unsigned)cs.cache_algo, (unsigned)cs.eviction_disable);
	if (m2_natc.added) {
		rc_k = drv_natc_key_entry_get(tbl, m2_natc.idx, &valid, rkey);
		rc_r = drv_natc_result_entry_get(tbl, m2_natc.idx, rres);
		rc_c = drv_natc_entry_counters_get(tbl, m2_natc.idx, &hit, &bytes);
		ctrl0 = *(u32 *)rres;
		off += scnprintf(buf + off, size - off,
			"xrdp_m3: m2_natc read: idx=%u key_get_rc=%d valid=%u res_get_rc=%d counters_rc=%d hit=%llu bytes=%llu control_raw=%#010x\n",
			m2_natc.idx, rc_k, (unsigned)valid, rc_r, rc_c,
			(unsigned long long)hit, (unsigned long long)bytes,
			ctrl0);
		off += scnprintf(buf + off, size - off,
			"xrdp_m3: m2_natc raw: key16=%*phN result64=%*phN\n",
			16, rkey, 64, rres);
		if (rc_r == 0) {
			rdd_ip_class_result_entry_decompose(&dc, rres);
			off += scnprintf(buf + off, size - off,
				"xrdp_m3: m2_natc decoded: fwd_action=%u actions_vector_rdd=%#x to_lan=%u tx_flow=%u qos_method=%u traffic_class=%u phy_egress_port=%u l2_offset=%d l2_hdr_size_api=%u l2_raw_size=%d l2_tags=%u l2_header=%*phN ip_version=%u ip_family_ipv4_enum=%u nat_ip=%#x nat_port=%u csum=%u/%u queue_byte24=%u flow58=%#x flow59=%#x flow_tc=%u\n",
				(unsigned)dc.fwd_action,
				(unsigned)dc.actions_vector,
				(unsigned)dc.to_lan, (unsigned)dc.tx_flow,
				(unsigned)dc.qos_method,
				(unsigned)dc.traffic_class,
				(unsigned)dc.phy_egress_port,
				(int)(signed char)dc.l2_hdr_offset,
				(unsigned)dc.l2_hdr_size,
				(int)dc.l2_hdr_size -
					RDD_LAYER2_HEADER_MINIMUM_LENGTH,
				(unsigned)dc.l2_hdr_number_of_tags,
				18, dc.l2_header,
				(unsigned)dc.ip_version,
				(unsigned)bdmf_ip_family_ipv4,
				(unsigned)dc.nat_ip.addr.ipv4,
				(unsigned)dc.nat_port,
				(unsigned)dc.ip_checksum_delta,
				(unsigned)dc.l4_checksum_delta,
				(unsigned)rres[4 + 24],
				(unsigned)rres[4 + 58],
				(unsigned)rres[4 + 59],
				(unsigned)((rres[4 + 58] >> 4) & 0x7));
		}
		m2_natc.hit = (u32)hit;
		m2_natc.bytes = (u32)bytes;
	} else {
		u32 hi = 0, ei = 0;
		int rc_i = -1;

		if (m2_natc.key[0])
			rc_i = drv_natc_key_idx_get(tbl, m2_natc.key, &hi, &ei);
		off += scnprintf(buf + off, size - off,
			"xrdp_m3: m2_natc read: not added (state.key_idx_get rc=%d hash_idx=%u entry_idx=%u)\n",
			rc_i, hi, ei);
	}
	return off;
}

static int xrdp_m3_m2_natc_format(char *buf, size_t size)
{
	int off = 0;

	off = xrdp_m3_m2_natc_read_state(buf, size, off);
	return off;
}

/*
 * p210 M2/E5 H1 guard: TX_FLOW[0..319] is a 1-byte table
 * (qos_table_ptr:7, valid:1).  fw4 hit -> processing_header_update uses
 * TX_FLOW[ctx[342]] and drops silently when VALID=0.  Default flow tables
 * have only 0/0x101/0x102/0x105 valid; fill [1..319] with qptr=1 while
 * preserving those entries and entry 0 (US flow0, qptr=32) for A/B tests.
 */
static int xrdp_m3_txflow_format(char *buf, size_t size)
{
	static const u32 keys[] = {
		0, 1, 2, 3, 0x100, 0x101, 0x102, 0x105,
	};
	uint32_t valid_count = 0;
	unsigned int i;
	int off = 0;

	for (i = 0; i < RDD_TX_FLOW_TABLE_SIZE; i++) {
		uint32_t v = 0;

		RDD_TX_FLOW_ENTRY_VALID_READ_G(v,
					      RDD_TX_FLOW_TABLE_ADDRESS_ARR, i);
		valid_count += (v & 1);
	}
	off += scnprintf(buf + off, size - off,
		"xrdp_m3: txflow_dump: table=%u qptr_bits=7 valid_count=%u\n",
		RDD_TX_FLOW_TABLE_SIZE, valid_count);
	for (i = 0; i < ARRAY_SIZE(keys); i++) {
		uint32_t v = 0, q = 0;
		u32 idx = keys[i];

		RDD_TX_FLOW_ENTRY_VALID_READ_G(v,
					      RDD_TX_FLOW_TABLE_ADDRESS_ARR, idx);
		RDD_TX_FLOW_ENTRY_QOS_TABLE_PTR_READ_G(q,
						      RDD_TX_FLOW_TABLE_ADDRESS_ARR, idx);
		off += scnprintf(buf + off, size - off,
			"xrdp_m3: txflow_dump: idx=%#x(%u) valid=%u qptr=%u raw=%#x\n",
			idx, idx, (unsigned)(v & 1), (unsigned)(q & 0x7f),
			(unsigned)((q & 0x7f) | ((v & 1) << 7)));
	}
	return off;
}

/*
 * p211 pure diagnostic: snapshot BBH_TX debug counters for AG block ids
 * 0..4.  These are the same counters xrdp_m3_diag_bbh_tx() prints; note
 * that the lport<->AG-block mapping is swapped for lport0/lport4 (AG
 * block 4 = lport0, AG block 0 = lport4).  Read-only.
 */
static int xrdp_m3_bbh_cnt_format(char *buf, size_t size)
{
	unsigned int i;
	int off = 0;

	for (i = 0; i < 5; i++) {
		bbh_tx_debug_counters c;
		int rc;

		memset(&c, 0, sizeof(c));
		rc = ag_drv_bbh_tx_debug_counters_get((uint8_t)i, &c);
		off += scnprintf(buf + off, size - off,
			"xrdp_m3: bbh_cnt[%u] rc=%d srampd=%u srampkt=%u ddrpd=%u ddrpkt=%u pddrop=%u stscnt=%u stsdrop=%u msgcnt=%u msgdrop=%u getnextnull=%u lenerr=%u aggrlenerr=%u flshpkts=%u\n",
			i, rc, (unsigned)c.srampd, (unsigned)c.srampkt,
			(unsigned)c.ddrpd, (unsigned)c.ddrpkt,
			(unsigned)c.pddrop, (unsigned)c.stscnt,
			(unsigned)c.stsdrop, (unsigned)c.msgcnt,
			(unsigned)c.msgdrop, (unsigned)c.getnextnull,
			(unsigned)c.lenerr, (unsigned)c.aggrlenerr,
			(unsigned)c.flshpkts);
	}
	return off;
}

/*
 * p213 pure diagnostic: read-only RNR DMEM snapshot of the data-runner
 * cores (4/5/6) for validating fw4 action-table and flag initialization.
 * Fixed windows (offsets into each core's RNR_MEM):
 *   0x1fc0..0x1fe1  FLOW_BASED_ACTION_PTR_TABLE (17 x u16; entry16=0x2450)
 *   0x1e00..0x1fbf  TCAM_IC_CMD_TABLE slots 0..6 (p219; p217 used 0x22 bytes)
 *   0x1bf8..0x1bfa  DMEM flag bytes (0x1bf9 branch input at 0x262c)
 *   0x1280..0x129f  misc fw4 globals
 *   0x2200..0x221f  TX_FLOW first 32 entries
 *   0x1be8..0x1bef  misc fw4 globals
 * Reads only; no writes.  Address = rdp_runner_core_addr[core] + offset.
 */
/*
 * p215 M2/E5 H-C: write runner DMEM CPU_REDIRECT_MODE (0x1bf9) on the
 * data-runner cores 4/5/6, printing 0x1bf8..0x1bfa before/after.  fw4
 * branch 0x262c reads [0x1bf9] and redirects when non-zero.  Default
 * e5_redirect_mode=-1 leaves DMEM untouched.  Risk: writing live runner
 * DMEM can perturb firmware control flow; values are restricted to 0..2
 * and rollback is mode=0 (via debugfs redirect_mode or reboot).
 */
static int xrdp_m3_p215_set_redirect_mode(int mode)
{
	static const unsigned int cores[] = { 4, 5, 6 };
	unsigned int c;
	int rc = 0;

	if (mode < 0 || mode > 2) {
		pr_err("xrdp_m3: p215 redirect_mode: invalid mode=%d (expect 0=rollback, 1, 2)\n",
		       mode);
		return -EINVAL;
	}
	for (c = 0; c < ARRAY_SIZE(cores); c++) {
		unsigned int core = cores[c];
		unsigned long base;
		u8 b8, b9, ba, a8, a9, aa;

		if (core >= GROUPED_EN_SEGMENTS_NUM) {
			rc = -EINVAL;
			continue;
		}
		base = (unsigned long)rdp_runner_core_addr[core];
		if (!base || base < ctx.xrdp_virt) {
			pr_err("xrdp_m3: p215 redirect_mode: core=%u unmapped (base=%#lx xrdp_virt=%#lx)\n",
			       core, base, ctx.xrdp_virt);
			rc = -ENODEV;
			continue;
		}
		b8 = readb((const void __iomem *)(base + 0x1bf8));
		b9 = readb((const void __iomem *)(base + 0x1bf9));
		ba = readb((const void __iomem *)(base + 0x1bfa));
		writeb((u8)mode, (void __iomem *)(base + 0x1bf9));
		wmb();
		a8 = readb((const void __iomem *)(base + 0x1bf8));
		a9 = readb((const void __iomem *)(base + 0x1bf9));
		aa = readb((const void __iomem *)(base + 0x1bfa));
		pr_info("xrdp_m3: p215 redirect_mode: core=%u addr=0x1bf9 mode=%d before=%02x %02x %02x after=%02x %02x %02x\n",
			core, mode, b8, b9, ba, a8, a9, aa);
		if (a9 != (u8)mode)
			rc = -EIO;
	}
	return rc;
}

/* p221 M2/E5 T5: live readback of CPU_REDIRECT_MODE (0x1bf9) and 0x1bf7
 * on data-runner cores 4/5/6 for the E5 TCAM tests.  Read-only snapshot.
 */
static int xrdp_m3_p221_cpu_redirect_format(char *buf, size_t size)
{
	static const unsigned int cores[] = { 4, 5, 6 };
	unsigned int i;
	int off = 0;

	off += scnprintf(buf + off, size - off,
		"xrdp_m3: p221 cpu_redirect readback (0x1bf7..0x1bfa, CPU_REDIRECT_MODE=0x1bf9):");
	for (i = 0; i < ARRAY_SIZE(cores); i++) {
		unsigned int core = cores[i];
		unsigned long base;
		u8 b7, b8, b9, ba;

		if (core >= GROUPED_EN_SEGMENTS_NUM) {
			off += scnprintf(buf + off, size - off, " c%u(invalid)", core);
			continue;
		}
		base = (unsigned long)rdp_runner_core_addr[core];
		if (!base || base < ctx.xrdp_virt) {
			off += scnprintf(buf + off, size - off, " c%u(unmapped)", core);
			continue;
		}
		b7 = readb((const void __iomem *)(base + 0x1bf7));
		b8 = readb((const void __iomem *)(base + 0x1bf8));
		b9 = readb((const void __iomem *)(base + 0x1bf9));
		ba = readb((const void __iomem *)(base + 0x1bfa));
		off += scnprintf(buf + off, size - off,
			" c%u[b7=%02x b8=%02x b9(redirect_mode)=%02x ba=%02x]",
			core, b7, b8, b9, ba);
	}
	off += scnprintf(buf + off, size - off, "\n");
	return off;
}

/*
 * p217 M2/E5: RDD_FORCE_IC_IP_FLOW is SYS_CONF byte5 bit0 (DMEM offset
 * 0x1b6d) on each runner core.  fw4 at 0x18a4 loads the whole byte and
 * branches to the TCAM IP_FLOW path (0x2cb8) when non-zero.  Write cores
 * 4..15 via xrdp_m3_sysconf_bases[] (core = index + 4), preserving the
 * other SYS_CONF bits, and print before/after per core.
 */
static int xrdp_m3_p217_set_force_ic(int enable)
{
	unsigned int i;
	int rc = 0;
	u8 want;

	if (enable != 0 && enable != 1) {
		pr_err("xrdp_m3: p217 force_ic: invalid value=%d (expect 0 or 1)\n",
		       enable);
		return -EINVAL;
	}
	want = enable ? 1 : 0;
	for (i = 0; i < ARRAY_SIZE(xrdp_m3_sysconf_bases); i++) {
		void __iomem *p;
		unsigned long addr = xrdp_m3_sysconf_bases[i] + 0x1b68;
		u8 b4, old5, new5, rb4, rb5;

		p = ioremap(addr, 0x8);
		if (!p) {
			pr_err("xrdp_m3: p217 force_ic: ioremap core=%u addr=%#lx failed\n",
			       i + 4, addr);
			rc = -ENOMEM;
			continue;
		}
		b4 = readb(p + 4);
		old5 = readb(p + 5);
		new5 = enable ? (u8)(old5 | 0x01) : (u8)(old5 & ~0x01);
		writeb(new5, p + 5);
		wmb();
		rb4 = readb(p + 4);
		rb5 = readb(p + 5);
		iounmap(p);
		pr_info("xrdp_m3: p217 force_ic: core=%u addr=%#lx byte4=%#x/%#x byte5=%#x->%#x rb=%#x force_ic=%u\n",
			i + 4, addr, b4, rb4, old5, new5, rb5,
			(unsigned)((rb5 & 0x01) != 0));
		if ((rb5 & 0x01) != want)
			rc = -EIO;
	}
	return rc;
}

static int xrdp_m3_p217_force_ic_core4_get(void)
{
	void __iomem *p;
	u8 v = 0xff;

	if (ARRAY_SIZE(xrdp_m3_sysconf_bases) == 0)
		return -ENODEV;
	p = ioremap(xrdp_m3_sysconf_bases[0] + 0x1b68, 0x8);
	if (!p)
		return -ENOMEM;
	v = readb(p + 5);
	iounmap(p);
	return (int)v;
}

static int xrdp_m3_p217_force_ic_format(char *buf, size_t size)
{
	unsigned int i;
	int off = 0;

	off += scnprintf(buf + off, size - off,
		"xrdp_m3: p218 force_ic readback (SYS_CONF byte5 @0x1b6d, bit0=force_ic_ip_flow, cores 4..15):");
	for (i = 0; i < ARRAY_SIZE(xrdp_m3_sysconf_bases); i++) {
		void __iomem *p = ioremap(xrdp_m3_sysconf_bases[i] + 0x1b68,
					  0x8);
		u8 b4 = 0xff, b5 = 0xff;

		if (p) {
			b4 = readb(p + 4);
			b5 = readb(p + 5);
			iounmap(p);
		}
		off += scnprintf(buf + off, size - off,
			" c%u[b4=%02x b5=%02x bit0=%u nz=%u]",
			i + 4, b4, b5, (unsigned)(b5 & 1),
			(unsigned)(b5 != 0));
	}
	off += scnprintf(buf + off, size - off, "\n");
	return off;
}

static int xrdp_m3_rnr_dmem_range(char *buf, size_t size, int off,
				  unsigned int core, unsigned int addr,
				  unsigned int len)
{
	unsigned long base;
	unsigned int i;

	if (core >= GROUPED_EN_SEGMENTS_NUM) {
		off += scnprintf(buf + off, size - off,
			"xrdp_m3: dmem core=%u addr=0x%x len=%u: invalid core\n",
			core, addr, len);
		return off;
	}
	base = (unsigned long)rdp_runner_core_addr[core];
	if (!base || base < ctx.xrdp_virt) {
		off += scnprintf(buf + off, size - off,
			"xrdp_m3: dmem core=%u addr=0x%x len=%u: core unmapped (base=%#lx xrdp_virt=%#lx)\n",
			core, addr, len, base, ctx.xrdp_virt);
		return off;
	}
	off += scnprintf(buf + off, size - off,
		"xrdp_m3: dmem core=%u addr=0x%x len=%u:", core, addr, len);
	for (i = 0; i < len && off < (int)size - 4; i++) {
		unsigned int b = readb((const void __iomem *)(base + addr + i));

		off += scnprintf(buf + off, size - off, " %02x", b);
	}
	off += scnprintf(buf + off, size - off, "\n");
	return off;
}

static int xrdp_m3_rnr_dmem_format(char *buf, size_t size)
{
	static const unsigned int cores[] = { 4, 5, 6 };
	static const struct {
		unsigned int addr;
		unsigned int len;
	} fixed[] = {
		{ 0x1fc0, 0x22 },
		{ 0x1e00, 0x600 },
		{ 0x1bf8, 3 },
		{ 0x1280, 0x20 },
		{ 0x2200, 0x20 },
		{ 0x1be8, 8 },
		{ 0x23a0, 0x18 },
		{ 0x1aa0, 0x60 },
		{ 0x2380, 0x40 },
		{ 0x1b68, 8 },
	};
	unsigned int c, r;
	int off = 0;

	off += scnprintf(buf + off, size - off,
		"xrdp_m3: dmem fixed cores=4,5,6 ranges=1e00:600(1e00..2400),1fc0:22,1bf8:3,1280:20,2200:20,1be8:8,23a0:18,1aa0:60,2380:40,1b68:8 (base=rdp_runner_core_addr[core])\n");
	for (c = 0; c < ARRAY_SIZE(cores); c++) {
		for (r = 0; r < ARRAY_SIZE(fixed); r++) {
			if (off >= (int)size - 1)
				return off;
			off = xrdp_m3_rnr_dmem_range(buf, size, off, cores[c],
						    fixed[r].addr,
						    fixed[r].len);
		}
	}
	return off;
}

static ssize_t xrdp_m3_dbg_txflow_dump_read(struct file *file,
					    char __user *ubuf,
					    size_t count, loff_t *ppos)
{
	char *buf;
	int len;
	ssize_t ret;

	if (*ppos != 0)
		return 0;
	if (xrdp_m3_dbg_removing)
		return -ENODEV;
	buf = kzalloc(PAGE_SIZE, GFP_KERNEL);
	if (!buf)
		return -ENOMEM;
	mutex_lock(&xrdp_m3_dbg_tx_lock);
	len = xrdp_m3_txflow_format(buf, PAGE_SIZE);
	mutex_unlock(&xrdp_m3_dbg_tx_lock);
	ret = simple_read_from_buffer(ubuf, count, ppos, buf, len);
	kfree(buf);
	return ret;
}

static ssize_t xrdp_m3_dbg_txflow_fill_write(struct file *file,
					     const char __user *ubuf,
					     size_t count, loff_t *ppos)
{
	char kbuf[128], *p, *tok;
	int vals[3] = { 1, (int)RDD_TX_FLOW_TABLE_SIZE - 1, 1 };
	int nv = 0, i, filled = 0, skipped = 0, errors = 0;
	u32 start, end, qptr;
	uint32_t v = 0;
	uint32_t v0 = 0, q0 = 0, v3 = 0, q3 = 0, v4 = 0, q4 = 0;
	uint32_t v5 = 0, q5 = 0;

	if (xrdp_m3_dbg_removing)
		return -ENODEV;
	if (count == 0 || count >= sizeof(kbuf))
		return -EINVAL;
	if (copy_from_user(kbuf, ubuf, count))
		return -EFAULT;
	kbuf[count] = '\0';
	p = kbuf;
	while ((tok = strsep(&p, " \t\r\n")) != NULL) {
		if (!*tok || !strcmp(tok, "fill"))
			continue;
		if (nv >= 3)
			return -EINVAL;
		if (kstrtoint(tok, 0, &vals[nv]))
			return -EINVAL;
		nv++;
	}
	if (vals[0] < 0 || vals[1] >= (int)RDD_TX_FLOW_TABLE_SIZE ||
	    vals[0] > vals[1] || vals[2] < 0 || vals[2] > 127)
		return -EINVAL;
	start = (u32)vals[0];
	end = (u32)vals[1];
	qptr = (u32)vals[2];
	mutex_lock(&xrdp_m3_dbg_tx_lock);
	for (i = (int)start; i <= (int)end; i++) {
		if (i == 0 || i == 0x101 || i == 0x102 || i == 0x105) {
			skipped++;
			continue;
		}
		RDD_TX_FLOW_ENTRY_QOS_TABLE_PTR_WRITE_G(qptr & 0x7f,
							RDD_TX_FLOW_TABLE_ADDRESS_ARR, i);
		RDD_TX_FLOW_ENTRY_VALID_WRITE_G(1,
						RDD_TX_FLOW_TABLE_ADDRESS_ARR, i);
		RDD_TX_FLOW_ENTRY_VALID_READ_G(v,
					       RDD_TX_FLOW_TABLE_ADDRESS_ARR, i);
		if (!(v & 1))
			errors++;
		filled++;
	}
	RDD_TX_FLOW_ENTRY_VALID_READ_G(v0, RDD_TX_FLOW_TABLE_ADDRESS_ARR, 0);
	RDD_TX_FLOW_ENTRY_QOS_TABLE_PTR_READ_G(q0, RDD_TX_FLOW_TABLE_ADDRESS_ARR, 0);
	RDD_TX_FLOW_ENTRY_VALID_READ_G(v3, RDD_TX_FLOW_TABLE_ADDRESS_ARR, 0x101);
	RDD_TX_FLOW_ENTRY_QOS_TABLE_PTR_READ_G(q3, RDD_TX_FLOW_TABLE_ADDRESS_ARR, 0x101);
	RDD_TX_FLOW_ENTRY_VALID_READ_G(v4, RDD_TX_FLOW_TABLE_ADDRESS_ARR, 0x102);
	RDD_TX_FLOW_ENTRY_QOS_TABLE_PTR_READ_G(q4, RDD_TX_FLOW_TABLE_ADDRESS_ARR, 0x102);
	RDD_TX_FLOW_ENTRY_VALID_READ_G(v5, RDD_TX_FLOW_TABLE_ADDRESS_ARR, 0x105);
	RDD_TX_FLOW_ENTRY_QOS_TABLE_PTR_READ_G(q5, RDD_TX_FLOW_TABLE_ADDRESS_ARR, 0x105);
	pr_info("xrdp_m3: txflow_fill: start=%u end=%u qptr=%u filled=%d skipped_reserved=%d errors=%d idx0(v=%u q=%u) idx101(v=%u q=%u) idx102(v=%u q=%u) idx105(v=%u q=%u)\n",
		start, end, qptr, filled, skipped, errors,
		(unsigned)(v0 & 1), (unsigned)(q0 & 0x7f),
		(unsigned)(v3 & 1), (unsigned)(q3 & 0x7f),
		(unsigned)(v4 & 1), (unsigned)(q4 & 0x7f),
		(unsigned)(v5 & 1), (unsigned)(q5 & 0x7f));
	mutex_unlock(&xrdp_m3_dbg_tx_lock);
	return count;
}

static void xrdp_m3_m2_natc_do_add(const struct xrdp_m3_m2_tuple *t)
{
	extern uint32_t g_natc_tbls_num;
	u32 hash_idx = 0;
	int rc;

	if (g_natc_tbls_num <= 1) {
		m2_natc.last_add_rc = -ENODEV;
		pr_err("xrdp_m3: m2_natc add: NATC table 1 unavailable (g_natc_tbls_num=%u)\n",
		       g_natc_tbls_num);
		return;
	}
	memset(&m2_natc, 0, sizeof(m2_natc));
	m2_natc.dir = 1;
	m2_natc.vport = t->vport;
	m2_natc.src_ip = t->src_ip;
	m2_natc.dst_ip = t->dst_ip;
	m2_natc.sport = t->sport;
	m2_natc.dport = t->dport;
	m2_natc.proto = 17;
	rc = xrdp_m3_m2_e3_compose(t, m2_natc.key, m2_natc.res);
	if (rc) {
		m2_natc.last_add_rc = rc;
		pr_err("xrdp_m3: m2_natc compose failed rc=%d\n", rc);
		return;
	}
	rc = drv_natc_key_result_entry_add(1, m2_natc.key, m2_natc.res,
					   &m2_natc.idx);
	m2_natc.last_add_rc = rc;
	m2_natc.added = (rc == 0);
	pr_info("xrdp_m3: m2_natc add: vport=%u src=%08x dst=%08x sport=%u dport=%u rc=%d idx=%u key16=%*phN res16=%*phN\n",
		t->vport, t->src_ip, t->dst_ip, t->sport, t->dport, rc,
		m2_natc.idx, 16, m2_natc.key, 16, m2_natc.res);
	(void)hash_idx;
}

static void xrdp_m3_m2_natc_do_del(void)
{
	u32 tbl = m2_natc.dir ? 1 : 0;
	int rc;

	if (!m2_natc.added) {
		pr_info("xrdp_m3: m2_natc del: nothing added (last_add_rc=%d)\n",
			m2_natc.last_add_rc);
		return;
	}
	rc = drv_natc_entry_delete(tbl, m2_natc.idx, 1);
	m2_natc.last_del_rc = rc;
	pr_info("xrdp_m3: m2_natc del: dir=%s tbl=%u idx=%u rc=%d (0=deleted, BDMF_ERR_PARM means already absent)\n",
		m2_natc.dir ? "us" : "ds", tbl, m2_natc.idx, rc);
	if (rc == 0)
		m2_natc.added = false;
}

static ssize_t xrdp_m3_dbg_m2_fc_read(struct file *file, char __user *ubuf,
				      size_t count, loff_t *ppos)
{
	char *buf;
	int len;
	ssize_t ret;

	if (*ppos != 0)
		return 0;
	if (xrdp_m3_dbg_removing)
		return -ENODEV;
	buf = kzalloc(16384, GFP_KERNEL);
	if (!buf)
		return -ENOMEM;
	mutex_lock(&xrdp_m3_dbg_tx_lock);
	len = xrdp_m3_m2_fc_format(buf, 16384);
	mutex_unlock(&xrdp_m3_dbg_tx_lock);
	ret = simple_read_from_buffer(ubuf, count, ppos, buf, len);
	kfree(buf);
	return ret;
}

static ssize_t xrdp_m3_dbg_m2_natc_read(struct file *file, char __user *ubuf,
					size_t count, loff_t *ppos)
{
	char *buf;
	int len;
	ssize_t ret;

	if (*ppos != 0)
		return 0;
	if (xrdp_m3_dbg_removing)
		return -ENODEV;
	buf = kzalloc(PAGE_SIZE, GFP_KERNEL);
	if (!buf)
		return -ENOMEM;
	mutex_lock(&xrdp_m3_m2_lock);
	len = xrdp_m3_m2_natc_format(buf, PAGE_SIZE);
	mutex_unlock(&xrdp_m3_m2_lock);
	ret = simple_read_from_buffer(ubuf, count, ppos, buf, len);
	kfree(buf);
	return ret;
}

static ssize_t xrdp_m3_dbg_m2_natc_write(struct file *file,
					 const char __user *ubuf,
					 size_t count, loff_t *ppos)
{
	char kbuf[192], *p, *tok;
	char *toks[5];
	struct xrdp_m3_m2_tuple t;
	int i;
	int nv = 0;

	if (xrdp_m3_dbg_removing)
		return -ENODEV;
	if (count == 0 || count >= sizeof(kbuf))
		return -EINVAL;
	if (copy_from_user(kbuf, ubuf, count))
		return -EFAULT;
	kbuf[count] = '\0';
	p = kbuf;
	tok = strsep(&p, " \t\r\n");
	if (!tok || !*tok)
		return -EINVAL;
	mutex_lock(&xrdp_m3_m2_lock);
	if (!strcmp(tok, "get") || !strcmp(tok, "status")) {
		pr_info("xrdp_m3: m2_natc cmd=%s\n", tok);
	} else if (!strcmp(tok, "counters")) {
		u64 hit = 0, bytes = 0;
		u32 tbl = m2_natc.dir ? 1 : 0;
		int rc = m2_natc.added ?
			drv_natc_entry_counters_get(tbl, m2_natc.idx, &hit, &bytes) :
			-ENOENT;

		pr_info("xrdp_m3: m2_natc counters: dir=%s tbl=%u idx=%u rc=%d hit=%llu bytes=%llu\n",
			m2_natc.dir ? "us" : "ds", tbl, m2_natc.idx, rc,
			(unsigned long long)hit,
			(unsigned long long)bytes);
	} else if (!strcmp(tok, "del")) {
		xrdp_m3_m2_natc_do_del();
	} else if (!strcmp(tok, "addfwd")) {
		char *ftoks[9];
		int fnv = 0;
		int dir = e5_dir ? 1 : 0;
		int dir_explicit = 0;
		u8 sipb[4] = {192, 168, 1, 171};
		u8 dipb[4] = {10, 0, 0, 2};
		u32 spv = 12345, dpv = 54321, protov = 17;
		u32 vpv = 1, txv = 2, vlanv = 0;
		struct xrdp_m3_m2_e5_opts opts;

		if (!e5_enable) {
			mutex_unlock(&xrdp_m3_m2_lock);
			pr_err("xrdp_m3: m2_natc addfwd refused: e5_enable=0 (set param e5_enable=1 to enable E5 forwarding flow)\n");
			return -EPERM;
		}
		while ((tok = strsep(&p, " \t\r\n")) != NULL) {
			if (!*tok)
				continue;
			if (fnv >= 9) {
				mutex_unlock(&xrdp_m3_m2_lock);
				pr_err("xrdp_m3: m2_natc addfwd: too many args (max 9)\n");
				return -EINVAL;
			}
			ftoks[fnv++] = tok;
		}
		if (fnv > 0 && (!strcmp(ftoks[0], "ds") ||
			       !strcmp(ftoks[0], "us"))) {
			dir = !strcmp(ftoks[0], "us") ? 1 : 0;
			dir_explicit = 1;
			for (i = 1; i < fnv; i++)
				ftoks[i - 1] = ftoks[i];
			fnv--;
		}
		if (!dir_explicit && e5_dir != 0 && e5_dir != 1) {
			mutex_unlock(&xrdp_m3_m2_lock);
			pr_err("xrdp_m3: m2_natc addfwd: invalid e5_dir=%d (expect 0=ds or 1=us)\n",
			       e5_dir);
			return -EINVAL;
		}
		if (fnv > 0 && fnv < 7) {
			mutex_unlock(&xrdp_m3_m2_lock);
			pr_err("xrdp_m3: m2_natc addfwd: expect [ds|us] + 0 args or 7..8 args: src_ip dst_ip sport dport proto in_vport tx_vport [vlan]\n");
			return -EINVAL;
		}
		if (fnv >= 7) {
			if (xrdp_m3_parse_ipv4(ftoks[0], sipb) ||
			    xrdp_m3_parse_ipv4(ftoks[1], dipb) ||
			    kstrtouint(ftoks[2], 0, &spv) || spv > 65535 ||
			    kstrtouint(ftoks[3], 0, &dpv) || dpv > 65535 ||
			    kstrtouint(ftoks[4], 0, &protov) || protov > 255 ||
			    kstrtouint(ftoks[5], 0, &vpv) || vpv > 63 ||
			    kstrtouint(ftoks[6], 0, &txv) || txv == 0 || txv > 63 ||
			    (fnv == 8 && (kstrtouint(ftoks[7], 0, &vlanv) || vlanv > 4095))) {
				mutex_unlock(&xrdp_m3_m2_lock);
				pr_err("xrdp_m3: m2_natc addfwd: invalid args (ip ip sport<=65535 dport<=65535 proto<=255 in_vport<=63 tx_vport 1..63 [vlan<=4095])\n");
				return -EINVAL;
			}
		}
		if (xrdp_m3_parse_mac(e5_l2_dst_mac ? e5_l2_dst_mac : "", opts.dst_mac) ||
		    xrdp_m3_parse_mac(e5_l2_src_mac ? e5_l2_src_mac : "", opts.src_mac)) {
			mutex_unlock(&xrdp_m3_m2_lock);
			pr_err("xrdp_m3: m2_natc addfwd: bad e5_l2_dst_mac='%s' or e5_l2_src_mac='%s'\n",
			       e5_l2_dst_mac ? e5_l2_dst_mac : "",
			       e5_l2_src_mac ? e5_l2_src_mac : "");
			return -EINVAL;
		}
		if (e5_phy_egress < 0 || e5_phy_egress > 15 ||
		    e5_tx_flow < -1 || e5_tx_flow > 255 ||
		    (e5_to_lan != 0 && e5_to_lan != 1) ||
		    e5_actions < 0 || e5_actions > 0xffff ||
		    e5_fwd_action < 0 || e5_fwd_action > 1 ||
		    e5_qos_method < 0 || e5_qos_method > 1 ||
		    e5_tc < 0 || e5_tc > 255 ||
		    e5_l2_offset < -128 || e5_l2_offset > 127 ||
		    e5_l2_hdr_size < 14 || e5_l2_hdr_size > 74 ||
		    e5_l2_tags < -1 || e5_l2_tags > 3 ||
		    e5_redirect_mode < -1 || e5_redirect_mode > 2 ||
		    e5_ssid < 0 || e5_ssid > 15 ||
		    e5_queue < -1 || e5_queue > 0x1ff) {
			mutex_unlock(&xrdp_m3_m2_lock);
			pr_err("xrdp_m3: m2_natc addfwd: invalid e5 knob range (phy_egress 0..15 tx_flow -1|0..255 to_lan 0|1 actions 0..0xffff fwd_action 0|1 qos_method 0|1 tc 0..255 l2_offset -128..127 l2_hdr_size 14..74 l2_tags -1|0..3 redirect_mode -1..2 ssid 0..15 queue -1|0..0x1ff)\n");
			return -EINVAL;
		}
		t.vport = vpv;
		t.src_ip = ((u32)sipb[0] << 24) | ((u32)sipb[1] << 16) |
			   ((u32)sipb[2] << 8) | sipb[3];
		t.dst_ip = ((u32)dipb[0] << 24) | ((u32)dipb[1] << 16) |
			   ((u32)dipb[2] << 8) | dipb[3];
		t.sport = (u16)spv;
		t.dport = (u16)dpv;
		opts.tx_vport = txv;
		opts.proto = (u8)protov;
		opts.vlan = (u16)vlanv;
		xrdp_m3_m2_natc_do_add_fwd(&t, &opts, dir);
	} else if (!strcmp(tok, "add")) {
		u32 vport = (u32)(e3_vport >= 0 ? e3_vport : 2);
		u32 sip = 0x0a000001, dip = 0x0a000002;
		u32 sp = 12345, dp = 54321;

		while ((tok = strsep(&p, " \t\r\n")) != NULL) {
			if (!*tok)
				continue;
			if (nv >= 5) {
				mutex_unlock(&xrdp_m3_m2_lock);
				return -EINVAL;
			}
			toks[nv] = tok;
			nv++;
		}
		if (nv != 0 && nv != 5) {
			mutex_unlock(&xrdp_m3_m2_lock);
			pr_err("xrdp_m3: m2_natc add: expect 0 args (fixed 10.0.0.1:12345 -> 10.0.0.2:54321) or 5 args: vport src_ip dst_ip sport dport\n");
			return -EINVAL;
		}
		if (nv == 5) {
			u8 sipb[4], dipb[4];
			unsigned int vp, spv, dpv;

			if (kstrtouint(toks[0], 0, &vp) || vp > 63 ||
			    xrdp_m3_parse_ipv4(toks[1], sipb) ||
			    xrdp_m3_parse_ipv4(toks[2], dipb) ||
			    kstrtouint(toks[3], 0, &spv) || spv > 65535 ||
			    kstrtouint(toks[4], 0, &dpv) || dpv > 65535) {
				mutex_unlock(&xrdp_m3_m2_lock);
				return -EINVAL;
			}
			vport = vp;
			sip = ((u32)sipb[0] << 24) | ((u32)sipb[1] << 16) |
			      ((u32)sipb[2] << 8) | sipb[3];
			dip = ((u32)dipb[0] << 24) | ((u32)dipb[1] << 16) |
			      ((u32)dipb[2] << 8) | dipb[3];
			sp = spv;
			dp = dpv;
		}
		t.vport = vport;
		t.src_ip = sip;
		t.dst_ip = dip;
		t.sport = (u16)sp;
		t.dport = (u16)dp;
		xrdp_m3_m2_natc_do_add(&t);
	} else {
		mutex_unlock(&xrdp_m3_m2_lock);
		pr_err("xrdp_m3: m2_natc: unknown cmd '%s' (use: add [vport src_ip dst_ip sport dport] | addfwd [ds|us] [src_ip dst_ip sport dport proto in_vport tx_vport [vlan]] | get | del | counters)\n",
		       tok);
		return -EINVAL;
	}
	mutex_unlock(&xrdp_m3_m2_lock);
	return count;
}

static const struct file_operations xrdp_m3_dbg_m2_fc_fops = {
	.owner = THIS_MODULE,
	.read = xrdp_m3_dbg_m2_fc_read,
	.llseek = generic_file_llseek,
};

static const struct file_operations xrdp_m3_dbg_m2_natc_fops = {
	.owner = THIS_MODULE,
	.read = xrdp_m3_dbg_m2_natc_read,
	.write = xrdp_m3_dbg_m2_natc_write,
	.llseek = generic_file_llseek,
};

static const struct file_operations xrdp_m3_dbg_txflow_dump_fops = {
	.owner = THIS_MODULE,
	.read = xrdp_m3_dbg_txflow_dump_read,
	.llseek = generic_file_llseek,
};

static const struct file_operations xrdp_m3_dbg_txflow_fill_fops = {
	.owner = THIS_MODULE,
	.write = xrdp_m3_dbg_txflow_fill_write,
	.llseek = generic_file_llseek,
};

static ssize_t xrdp_m3_dbg_bbh_cnt_read(struct file *file,
					char __user *ubuf, size_t count,
					loff_t *ppos)
{
	char *buf;
	int len;
	ssize_t ret;

	(void)file;
	if (*ppos != 0)
		return 0;
	if (xrdp_m3_dbg_removing)
		return -ENODEV;
	buf = kzalloc(PAGE_SIZE, GFP_KERNEL);
	if (!buf)
		return -ENOMEM;
	len = xrdp_m3_bbh_cnt_format(buf, PAGE_SIZE);
	ret = simple_read_from_buffer(ubuf, count, ppos, buf, len);
	kfree(buf);
	return ret;
}

static const struct file_operations xrdp_m3_dbg_bbh_cnt_fops = {
	.owner = THIS_MODULE,
	.read = xrdp_m3_dbg_bbh_cnt_read,
	.llseek = generic_file_llseek,
};

static ssize_t xrdp_m3_dbg_rnr_dmem_read(struct file *file,
					 char __user *ubuf, size_t count,
					 loff_t *ppos)
{
	char *buf;
	int len;
	ssize_t ret;

	(void)file;
	if (*ppos != 0)
		return 0;
	if (xrdp_m3_dbg_removing)
		return -ENODEV;
	buf = kzalloc(32768, GFP_KERNEL);
	if (!buf)
		return -ENOMEM;
	len = xrdp_m3_rnr_dmem_format(buf, 32768);
	ret = simple_read_from_buffer(ubuf, count, ppos, buf, len);
	kfree(buf);
	return ret;
}

static const struct file_operations xrdp_m3_dbg_rnr_dmem_fops = {
	.owner = THIS_MODULE,
	.read = xrdp_m3_dbg_rnr_dmem_read,
	.llseek = generic_file_llseek,
};

/*
 * p215 H-C debugfs write interface: echo 1 > redirect_mode writes runner
 * DMEM 0x1bf9=1 on cores 4/5/6 (values 0/1/2; 0 is rollback).  Logs
 * 0x1bf8..0x1bfa before/after per core.  See xrdp_m3_p215_set_redirect_mode.
 */
static ssize_t xrdp_m3_dbg_redirect_mode_write(struct file *file,
					       const char __user *ubuf,
					       size_t count, loff_t *ppos)
{
	char kbuf[32];
	char *p;
	int mode, rc;

	(void)file;
	(void)ppos;
	if (xrdp_m3_dbg_removing)
		return -ENODEV;
	if (count == 0 || count >= sizeof(kbuf))
		return -EINVAL;
	if (copy_from_user(kbuf, ubuf, count))
		return -EFAULT;
	kbuf[count] = '\0';
	p = kbuf;
	p = strsep(&p, " \t\r\n");
	if (!p || !*p || kstrtoint(p, 0, &mode))
		return -EINVAL;
	mutex_lock(&xrdp_m3_m2_lock);
	rc = xrdp_m3_p215_set_redirect_mode(mode);
	mutex_unlock(&xrdp_m3_m2_lock);
	return rc ? rc : (ssize_t)count;
}

static const struct file_operations xrdp_m3_dbg_redirect_mode_fops = {
	.owner = THIS_MODULE,
	.write = xrdp_m3_dbg_redirect_mode_write,
};

/* p221 T5: 0644 debugfs for live CPU_REDIRECT_MODE (0x1bf9) read/write.
 * Write 0/1/2 (0=rollback) via the existing p215 helper; read also shows
 * 0x1bf7 for context.  Does not touch anything unless explicitly written.
 */
static ssize_t xrdp_m3_dbg_cpu_redirect_read(struct file *file,
					     char __user *ubuf, size_t count,
					     loff_t *ppos)
{
	char *buf;
	int len;
	ssize_t ret;

	(void)file;
	if (*ppos != 0)
		return 0;
	if (xrdp_m3_dbg_removing)
		return -ENODEV;
	buf = kzalloc(PAGE_SIZE, GFP_KERNEL);
	if (!buf)
		return -ENOMEM;
	len = xrdp_m3_p221_cpu_redirect_format(buf, PAGE_SIZE);
	ret = simple_read_from_buffer(ubuf, count, ppos, buf, len);
	kfree(buf);
	return ret;
}

static ssize_t xrdp_m3_dbg_cpu_redirect_write(struct file *file,
					      const char __user *ubuf,
					      size_t count, loff_t *ppos)
{
	char kbuf[32], *p;
	int mode, rc;

	(void)file;
	(void)ppos;
	if (xrdp_m3_dbg_removing)
		return -ENODEV;
	if (count == 0 || count >= sizeof(kbuf))
		return -EINVAL;
	if (copy_from_user(kbuf, ubuf, count))
		return -EFAULT;
	kbuf[count] = '\0';
	p = kbuf;
	p = strsep(&p, " \t\r\n");
	if (!p || !*p || kstrtoint(p, 0, &mode) || mode < 0 || mode > 2)
		return -EINVAL;
	mutex_lock(&xrdp_m3_m2_lock);
	rc = xrdp_m3_p215_set_redirect_mode(mode);
	mutex_unlock(&xrdp_m3_m2_lock);
	return rc ? rc : (ssize_t)count;
}

static const struct file_operations xrdp_m3_dbg_cpu_redirect_fops = {
	.owner = THIS_MODULE,
	.read = xrdp_m3_dbg_cpu_redirect_read,
	.write = xrdp_m3_dbg_cpu_redirect_write,
	.llseek = generic_file_llseek,
};

/*
 * p216 M2/E5 P216-2: snapshot the runner packet buffers (data-runner cores
 * 4/5/6, 8 buffers of 512 B at local image offset 0x000..0xfff).  The fw4
 * NATC hit code keeps W0..W3 at +320..335, results[0..7] at +352..383 and
 * the flow/classification contexts at +384..443.  Read-only; reading while
 * fw4 owns a buffer is a diagnostic snapshot only.
 *
 * Usage: cat e5_dump_pb            -> compact scan (active buffers only)
 *        echo "scan" > e5_dump_pb   -> same, logged to dmesg line by line
 *        echo "4 2" > e5_dump_pb    -> select core 4 buffer 2 (also dumps)
 *        cat e5_dump_pb             -> detailed selected buffer (W0..W3,
 *                                      res0..7, flow24/58/59, ctx[0..59])
 * The file is 0644 (write selects/dumps; read prints) because board scripts
 * use both "cat" and "echo > e5_dump_pb".
 */
#define XRD_M3_E5_PB_BYTES 512
#define XRD_M3_E5_PB_BUFS  8
#define XRD_M3_E5_DUMP_BUF 131072
static int g_e5_pb_core = -1;
static int g_e5_pb_buf = -1;
static bool g_e5_pb_all;

static int xrdp_m3_e5_dump_pb_one(char *buf, size_t size, int off,
				  unsigned int core, unsigned int bi,
				  bool detail, bool skip_zero, int *active)
{
	unsigned long base = (unsigned long)rdp_runner_core_addr[core];
	unsigned long pb = base + bi * XRD_M3_E5_PB_BYTES;
	u32 w0, w1, w2, w3, r[8];
	u8 f24, f58, f59;
	u32 w0q, w2tx, txidx;
	u32 scr_hit = 0;
	u32 scr_hit_old = 0;
	unsigned int scr_key_nz = 0;
	int i;
	bool any;

	if (!base || base < ctx.xrdp_virt)
		return off;
	w0 = readl((const void __iomem *)(pb + 320));
	w1 = readl((const void __iomem *)(pb + 324));
	w2 = readl((const void __iomem *)(pb + 328));
	w3 = readl((const void __iomem *)(pb + 332));
	for (i = 0; i < 8; i++)
		r[i] = be32_to_cpu(readl((const void __iomem *)(pb + 352 + i * 4)));
	f24 = readb((const void __iomem *)(pb + 384 + 24));
	f58 = readb((const void __iomem *)(pb + 384 + 58));
	f59 = readb((const void __iomem *)(pb + 384 + 59));
	w0q = (w0 >> 7) & 0x1ff;
	w2tx = (w2 >> 18) & 0xff;
	txidx = (f58 | ((f59 & 1) << 8)) & 0x1ff;
	any = (w0 | w1 | w2 | w3 | r[0] | r[1] | r[2] | r[3] |
	       r[4] | r[5] | r[6] | r[7] | f24 | f58 | f59) != 0;
	for (i = 0; i < 32; i++) {
		if (readb((const void __iomem *)(pb + 192 + i)))
			scr_key_nz++;
	}
	/* p221: the hit word is BE 0x80000000 at PD+0x110 (the first 16 B
	 * of scratch_res[256..277] are rule context; hit word starts at +16).
	 * Keep the legacy byte read (PD+0x113 bit7) in the log for cross-check.
	 */
	scr_hit = (be32_to_cpu(readl((const void __iomem *)(pb + 0x110))) >> 31) & 1;
	scr_hit_old = (readb((const void __iomem *)(pb + 0x113)) & 0x80) ? 1 : 0;
	if (!any) {
		for (i = 184; i < 320; i++) {
			if (readb((const void __iomem *)(pb + i))) {
				any = true;
				break;
			}
		}
	}
	if (any && active)
		(*active)++;
	if ((!detail && !any) || (skip_zero && !any))
		return off;
	off += scnprintf(buf + off, size - off,
		"xrdp_m3: e5_dump_pb: core=%u buf=%u corebase=%#lx W0=%08x W1=%08x W2=%08x W3=%08x res2_be=%08x W0q=%u W2tx=%#x done=%u f24=%u f58=%#x f59=%u txidx=%#x\n",
		core, bi, base, w0, w1, w2, w3, r[2], w0q, w2tx,
		(w2 >> 31) & 1, (unsigned)f24, (unsigned)f58,
		(unsigned)f59, txidx);
	{
		u8 pd[XRD_M3_E5_PB_BYTES];
		u8 ctx[128];
		int j;

		for (j = 0; j < XRD_M3_E5_PB_BYTES; j++)
			pd[j] = readb((const void __iomem *)(pb + j));
		for (j = 0; j < 128; j++)
			ctx[j] = readb((const void __iomem *)(pb + 384 + j));
		off += scnprintf(buf + off, size - off,
			"xrdp_m3: e5_dump_pb: scan core=%u buf=%u res0..7_be=%08x %08x %08x %08x %08x %08x %08x %08x scratch_key[192..223]=%*phN scratch_res[256..277]=%*phN ctx[384..511]=%*phN\n",
			core, bi, r[0], r[1], r[2], r[3], r[4], r[5],
			r[6], r[7], 32, pd + 192, 22, pd + 256, 128, ctx);
	}
	if (detail) {
		u8 pd[XRD_M3_E5_PB_BYTES];
		u8 ctx[128];

		for (i = 0; i < XRD_M3_E5_PB_BYTES; i++)
			pd[i] = readb((const void __iomem *)(pb + i));
		for (i = 0; i < 128; i++)
			ctx[i] = readb((const void __iomem *)(pb + 384 + i));
		off += scnprintf(buf + off, size - off,
			"xrdp_m3: e5_dump_pb: scratch core=%u buf=%u scr_hit(PD+0x110 BE bit31)=%u scr_hit_old(PD+0x113 readb&0x80)=%u scr_key_nonzero=%u scratch_key[192..223]=%*phN scratch_res[256..277]=%*phN\n",
			core, bi, scr_hit, scr_hit_old, scr_key_nz, 32, pd + 192,
			22, pd + 256);
		off += scnprintf(buf + off, size - off,
			"xrdp_m3: e5_dump_pb: detail core=%u buf=%u res0..7_be=%08x %08x %08x %08x %08x %08x %08x %08x res2_bits15_8=%u res7_b31=%u W0q9=%u W2tx8=%#x W2done=%u\n",
			core, bi, r[0], r[1], r[2], r[3], r[4], r[5],
			r[6], r[7], (r[2] >> 8) & 0xff,
			(r[7] >> 31) & 1, w0q, w2tx,
			(w2 >> 31) & 1);
		off += scnprintf(buf + off, size - off,
			"xrdp_m3: e5_dump_pb: ctx core=%u buf=%u ctx[0..127]=%*phN\n",
			core, bi, 128, ctx);
		for (i = 0; i < XRD_M3_E5_PB_BYTES; i += 64) {
			off += scnprintf(buf + off, size - off,
				"xrdp_m3: e5_dump_pb: pd core=%u buf=%u [%03x..%03x]=%*phN\n",
				core, bi, i, i + 63, 64, pd + i);
		}
	}
	return off;
}

static int xrdp_m3_e5_dump_pb_format(char *buf, size_t size)
{
	static const unsigned int cores[] = { 4, 5, 6 };
	unsigned int ci, bi;
	int off = 0, active = 0;

	off += scnprintf(buf + off, size - off,
		"xrdp_m3: e5_dump_pb: sel_core=%d sel_buf=%d all=%d scan=cores{4,5,6}/bufs{0..7} m2_natc_added=%d idx=%u hit=%u bytes=%u vport=%u tx_vport=%u PB base=core_base+0(buf*512)\n",
		g_e5_pb_core, g_e5_pb_buf, g_e5_pb_all ? 1 : 0,
		(int)m2_natc.added,
		m2_natc.idx, m2_natc.hit, m2_natc.bytes, m2_natc.vport,
		m2_natc.tx_vport);
	for (ci = 0; ci < ARRAY_SIZE(cores); ci++) {
		unsigned int core = cores[ci];
		unsigned long base;

		if (g_e5_pb_core >= 0 && (int)core != g_e5_pb_core)
			continue;
		if (core >= GROUPED_EN_SEGMENTS_NUM)
			continue;
		base = (unsigned long)rdp_runner_core_addr[core];
		if (!base || base < ctx.xrdp_virt) {
			off += scnprintf(buf + off, size - off,
				"xrdp_m3: e5_dump_pb: core=%u UNMAPPED base=%#lx xrdp_virt=%#lx\n",
				core, base, ctx.xrdp_virt);
			continue;
		}
		for (bi = 0; bi < XRD_M3_E5_PB_BUFS; bi++) {
			bool detail;

			if (g_e5_pb_buf >= 0 && (int)bi != g_e5_pb_buf)
				continue;
			detail = (g_e5_pb_buf >= 0) || g_e5_pb_all;
			off = xrdp_m3_e5_dump_pb_one(buf, size, off, core,
						     bi, detail, g_e5_pb_all,
						     &active);
		}
	}
	off += scnprintf(buf + off, size - off,
		"xrdp_m3: e5_dump_pb: active=%d (scan prints non-zero summary; 'all' prints res/ctx/scratch/pd for all non-zero; select core buf for one buffer)\n",
		active);
	return off;
}

static void xrdp_m3_e5_dump_pb_log(const char *buf, int len)
{
	const char *p = buf;
	int left = len;

	while (left > 0) {
		const char *nl = memchr(p, '\n', left);
		int n = nl ? (int)(nl - p) : left;

		if (n > 0)
			pr_info("%.*s\n", n, p);
		if (!nl)
			break;
		left -= n + 1;
		p = nl + 1;
	}
}

static ssize_t xrdp_m3_dbg_e5_dump_pb_read(struct file *file,
					  char __user *ubuf,
					  size_t count, loff_t *ppos)
{
	char *buf;
	int len;
	ssize_t ret;

	(void)file;
	if (*ppos != 0)
		return 0;
	if (xrdp_m3_dbg_removing)
		return -ENODEV;
	buf = kzalloc(XRD_M3_E5_DUMP_BUF, GFP_KERNEL);
	if (!buf)
		return -ENOMEM;
	mutex_lock(&xrdp_m3_m2_lock);
	len = xrdp_m3_e5_dump_pb_format(buf, XRD_M3_E5_DUMP_BUF);
	mutex_unlock(&xrdp_m3_m2_lock);
	ret = simple_read_from_buffer(ubuf, count, ppos, buf, len);
	kfree(buf);
	return ret;
}

static ssize_t xrdp_m3_dbg_e5_dump_pb_write(struct file *file,
					   const char __user *ubuf,
					   size_t count, loff_t *ppos)
{
	char kbuf[32], *p, *t1, *t2;
	char *buf;
	int core = -1, bidx = -1, len;
	bool all = false;

	(void)file;
	(void)ppos;
	if (xrdp_m3_dbg_removing)
		return -ENODEV;
	if (count == 0 || count >= sizeof(kbuf))
		return -EINVAL;
	if (copy_from_user(kbuf, ubuf, count))
		return -EFAULT;
	kbuf[count] = '\0';
	p = kbuf;
	t1 = strsep(&p, " \t\r\n");
	t2 = strsep(&p, " \t\r\n");
	if (t1 && *t1 && !strcmp(t1, "all"))
		all = true;
	else if (t1 && *t1 && strcmp(t1, "scan")) {
		if (kstrtoint(t1, 0, &core) || core < 4 || core > 6)
			return -EINVAL;
		if (t2 && *t2 &&
		    (kstrtoint(t2, 0, &bidx) || bidx < 0 ||
		     bidx >= XRD_M3_E5_PB_BUFS))
			return -EINVAL;
	}
	buf = kzalloc(XRD_M3_E5_DUMP_BUF, GFP_KERNEL);
	if (!buf)
		return -ENOMEM;
	mutex_lock(&xrdp_m3_m2_lock);
	g_e5_pb_all = all;
	g_e5_pb_core = core;
	g_e5_pb_buf = bidx;
	len = xrdp_m3_e5_dump_pb_format(buf, XRD_M3_E5_DUMP_BUF);
	mutex_unlock(&xrdp_m3_m2_lock);
	xrdp_m3_e5_dump_pb_log(buf, len);
	kfree(buf);
	return count;
}

static const struct file_operations xrdp_m3_dbg_e5_dump_pb_fops = {
	.owner = THIS_MODULE,
	.read = xrdp_m3_dbg_e5_dump_pb_read,
	.write = xrdp_m3_dbg_e5_dump_pb_write,
	.llseek = generic_file_llseek,
};

static ssize_t xrdp_m3_dbg_tx_fpm_read(struct file *file,
				      char __user *ubuf, size_t count,
				      loff_t *ppos)
{
	char *buf;
	int len;
	ssize_t ret;

	(void)file;
	if (xrdp_m3_dbg_removing)
		return -ENODEV;
	buf = kzalloc(PAGE_SIZE, GFP_KERNEL);
	if (!buf)
		return -ENOMEM;
	len = xrdp_m3_fpm_format(buf, PAGE_SIZE);
	ret = simple_read_from_buffer(ubuf, count, ppos, buf, len);
	kfree(buf);
	return ret;
}

static ssize_t xrdp_m3_dbg_tx_test_write(struct file *file,
					 const char __user *ubuf,
					 size_t count, loff_t *ppos)
{
	char kbuf[128];
	char *p, *tok;
	unsigned int val[4], nv = 0;
	unsigned int port, cnt, flen, batches, attempted = 0, sent = 0, failed = 0;
	unsigned int batch, i;
	u32 s0, e0, af0, db0, ff0;
	int a0_ok, a0_fail, a0_free_ok, a0_free_fail;
	int a1_ok, a1_fail, a1_free_ok, a1_free_fail;
	struct xrdp_m3_fpm_snap f0, f1;
	bbh_tx_debug_counters b0, b1;
	int brc0 = -1, brc1 = -1;
	u8 smac[6];
	unsigned int bbh_blk;
	u8 *frame;
	int rc = 0;

	(void)file;
	(void)ppos;
	if (!netdev_mode) {
		pr_err("xrdp_m3: debugfs tx_test: netdev_mode=0; refusing write (tx_test/tx_auto_reply path is only for non-netdev mode)\n");
		return -EPERM;
	}
	if (count == 0 || count >= sizeof(kbuf))
		return -EINVAL;
	if (copy_from_user(kbuf, ubuf, count))
		return -EFAULT;
	kbuf[count] = '\0';

	p = kbuf;
	while ((tok = strsep(&p, " \t\r\n")) != NULL) {
		if (!*tok)
			continue;
		if (nv >= ARRAY_SIZE(val)) {
			pr_err("xrdp_m3: debugfs tx_test: too many args (expect 'port [count [len [batches]]]')\n");
			return -EINVAL;
		}
		if (kstrtouint(tok, 0, &val[nv])) {
			pr_err("xrdp_m3: debugfs tx_test: invalid uint token '%s'\n", tok);
			return -EINVAL;
		}
		nv++;
	}
	if (nv < 1) {
		pr_err("xrdp_m3: debugfs tx_test: empty command (expect 'port [count [len [batches]]]')\n");
		return -EINVAL;
	}
	port = val[0];
	cnt = nv > 1 ? val[1] : 1;
	flen = nv > 2 ? val[2] : 60;
	batches = nv > 3 ? val[3] : 1;
	if (port >= XRD_LPORT_PORT_NUM) {
		pr_err("xrdp_m3: debugfs tx_test: bad port=%u (must be 0..%d)\n",
		       port, XRD_LPORT_PORT_NUM - 1);
		return -EINVAL;
	}
	if (cnt < 1 || cnt > 1000) {
		pr_err("xrdp_m3: debugfs tx_test: bad count=%u (must be 1..1000)\n", cnt);
		return -EINVAL;
	}
	if (flen < XRD_TX_FRAME_MIN || flen > XRD_TX_FRAME_MAX) {
		pr_err("xrdp_m3: debugfs tx_test: bad len=%u (must be %u..%u)\n",
		       flen, XRD_TX_FRAME_MIN, XRD_TX_FRAME_MAX);
		return -EINVAL;
	}
	if (batches < 1 || batches > 1000) {
		pr_err("xrdp_m3: debugfs tx_test: bad batches=%u (must be 1..1000)\n", batches);
		return -EINVAL;
	}
	if (cnt > 100000 / batches) {
		pr_err("xrdp_m3: debugfs tx_test: count*batches=%u too large (max 100000 frames per write)\n",
		       cnt * batches);
		return -EINVAL;
	}

	mutex_lock(&xrdp_m3_dbg_tx_lock);
	if (xrdp_m3_dbg_removing) {
		mutex_unlock(&xrdp_m3_dbg_tx_lock);
		return -ENODEV;
	}
	if (!txp[port].ready) {
		mutex_unlock(&xrdp_m3_dbg_tx_lock);
		pr_err("xrdp_m3: debugfs tx_test: port=%u not ready (txp.ready=0)\n", port);
		return -ENODEV;
	}
	frame = kmalloc(XRD_TX_FRAME_MAX, GFP_KERNEL);
	if (!frame) {
		mutex_unlock(&xrdp_m3_dbg_tx_lock);
		return -ENOMEM;
	}
	xrdp_m3_tx_get_lport_mac((int)port, smac);
	bbh_blk = xrdp_m3_bbh_block_for_lport(port);
	memset(frame, 0, XRD_TX_FRAME_MAX);
	memset(frame, 0xff, 6);
	memcpy(frame + 6, smac, 6);
	xrdp_m3_put_be16(frame + 12, XRD_ETYPE_ARP);
	xrdp_m3_put_be16(frame + 14, 1);
	xrdp_m3_put_be16(frame + 16, XRD_ETYPE_IPV4);
	frame[18] = 6;
	frame[19] = 4;
	xrdp_m3_put_be16(frame + 20, 1);
	memcpy(frame + 22, smac, 6);
	memcpy(frame + 28, tx.test_board_ip, 4);
	memcpy(frame + 38, tx.host_ip, 4);

	memset(&f0, 0, sizeof(f0));
	memset(&f1, 0, sizeof(f1));
	memset(&b0, 0, sizeof(b0));
	memset(&b1, 0, sizeof(b1));
	xrdp_m3_fpm_snapshot(&f0);
	brc0 = (int)ag_drv_bbh_tx_debug_counters_get((u8)bbh_blk, &b0);
	s0 = txp[port].sent;
	e0 = txp[port].errors;
	af0 = txp[port].alloc_fail;
	db0 = txp[port].db_err;
	ff0 = txp[port].free_fail;
	a0_ok = atomic_read(&xrdp_m3_fpm_alloc_ok);
	a0_fail = atomic_read(&xrdp_m3_fpm_alloc_fail);
	a0_free_ok = atomic_read(&xrdp_m3_fpm_free_ok);
	a0_free_fail = atomic_read(&xrdp_m3_fpm_free_fail);

	pr_info("xrdp_m3: dbg_tx_test start: port=%u vport=%u bbh_blk=%u qm_q=%u count=%u len=%u batches=%u src=%pM src_from=%s board_ip=%u.%u.%u.%u board_ip_from=%s host_ip=%u.%u.%u.%u dst=ff:ff:ff:ff:ff:ff\n",
		port, port + 1, bbh_blk, txp[port].qm_q, cnt, flen, batches,
		smac, tx.auto_src_mac ? "lport-mac" : "override",
		tx.test_board_ip[0], tx.test_board_ip[1],
		tx.test_board_ip[2], tx.test_board_ip[3],
		tx.test_board_ip_override ? "tx_board_ip" : "board_ip",
		tx.host_ip[0], tx.host_ip[1], tx.host_ip[2], tx.host_ip[3]);
	for (batch = 0; batch < batches; batch++) {
		for (i = 0; i < cnt; i++) {
			attempted++;
			rc = xrdp_m3_tx_frame_port((int)port, frame, flen);
			if (!rc) {
				sent++;
			} else {
				failed++;
				if (rc == -ENOMEM) {
					pr_warn("xrdp_m3: dbg_tx_test: FPM alloc failed at frame %u; stopping early\n",
						attempted);
					goto done;
				}
			}
		}
		cond_resched();
	}
done:
	xrdp_m3_fpm_snapshot(&f1);
	brc1 = (int)ag_drv_bbh_tx_debug_counters_get((u8)bbh_blk, &b1);
	a1_ok = atomic_read(&xrdp_m3_fpm_alloc_ok);
	a1_fail = atomic_read(&xrdp_m3_fpm_alloc_fail);
	a1_free_ok = atomic_read(&xrdp_m3_fpm_free_ok);
	a1_free_fail = atomic_read(&xrdp_m3_fpm_free_fail);
	if (tx_diag && diag)
		xrdp_m3_diag_qm_indir_ctrl("dbg_tx_test", false);
	mutex_unlock(&xrdp_m3_dbg_tx_lock);

	pr_info("xrdp_m3: dbg_tx_test result: port=%u ready=%d qm_q=%u requested=%u attempted=%u sent=%u failed=%u stop_rc=%d\n",
		port, (int)txp[port].ready, txp[port].qm_q,
		cnt * batches, attempted, sent, failed, rc);
	pr_info("xrdp_m3: dbg_tx_test sw: port_delta[sent=%u errors=%u alloc_fail=%u db_err=%u free_fail=%u] port_total[sent=%u errors=%u alloc_fail=%u db_err=%u free_fail=%u] global_delta[alloc_ok=%d alloc_fail=%d free_ok=%d free_fail=%d] global_total[alloc_ok=%d alloc_fail=%d free_ok=%d free_fail=%d]\n",
		(u32)(txp[port].sent - s0), (u32)(txp[port].errors - e0),
		(u32)(txp[port].alloc_fail - af0), (u32)(txp[port].db_err - db0),
		(u32)(txp[port].free_fail - ff0),
		txp[port].sent, txp[port].errors, txp[port].alloc_fail,
		txp[port].db_err, txp[port].free_fail,
		a1_ok - a0_ok, a1_fail - a0_fail,
		a1_free_ok - a0_free_ok, a1_free_fail - a0_free_fail,
		a1_ok, a1_fail, a1_free_ok, a1_free_fail);
	if (!brc0 && !brc1)
		pr_info("xrdp_m3: dbg_tx_test bbh_tx[%u] lport=%u: srampkt_d=%u ddrpkt_d=%u srampd_d=%u ddrpd_d=%u pddrop_d=%u stsdrop_d=%u msgdrop_d=%u lenerr_d=%u aggrlenerr_d=%u getnextnull_d=%u stscnt_d=%u msgcnt_d=%u flshpkts_d=%u\n",
			bbh_blk, port,
			(u32)(b1.srampkt - b0.srampkt),
			(u32)(b1.ddrpkt - b0.ddrpkt),
			(u32)(b1.srampd - b0.srampd),
			(u32)(b1.ddrpd - b0.ddrpd),
			(u32)b1.pddrop - (u32)b0.pddrop,
			(u32)b1.stsdrop - (u32)b0.stsdrop,
			(u32)b1.msgdrop - (u32)b0.msgdrop,
			(u32)b1.lenerr - (u32)b0.lenerr,
			(u32)b1.aggrlenerr - (u32)b0.aggrlenerr,
			(u32)b1.getnextnull - (u32)b0.getnextnull,
			(u32)(b1.stscnt - b0.stscnt),
			(u32)(b1.msgcnt - b0.msgcnt),
			(u32)b1.flshpkts - (u32)b0.flshpkts);
	else
		pr_info("xrdp_m3: dbg_tx_test bbh_tx[%u] lport=%u: counters unavailable before_rc=%d after_rc=%d\n",
			bbh_blk, port, brc0, brc1);
	if (f1.p1_ok)
		pr_info("xrdp_m3: dbg_tx_test fpm[1]: avail=%u (before=%u) low_wtmk=%u pool_full=%u ovrfl=%u undrfl=%u invalid_frees=%u\n",
			f1.p1.num_of_tokens_available,
			f0.p1_ok ? f0.p1.num_of_tokens_available : 0,
			f1.p1.tokens_available_low_wtmk, (unsigned)f1.p1.pool_full,
			f1.p1.ovrfl, f1.p1.undrfl,
			f1.p1.num_of_not_valid_token_frees);
	else
		pr_info("xrdp_m3: dbg_tx_test fpm[1]: stat unavailable\n");
	if (f1.p2_ok)
		pr_info("xrdp_m3: dbg_tx_test fpm[2]: avail=%u (before=%u) low_wtmk=%u pool_full=%u ovrfl=%u undrfl=%u invalid_frees=%u\n",
			f1.p2.num_of_tokens_available,
			f0.p2_ok ? f0.p2.num_of_tokens_available : 0,
			f1.p2.tokens_available_low_wtmk, (unsigned)f1.p2.pool_full,
			f1.p2.ovrfl, f1.p2.undrfl,
			f1.p2.num_of_not_valid_token_frees);
	else
		pr_info("xrdp_m3: dbg_tx_test fpm[2]: stat unavailable\n");
	pr_info("xrdp_m3: dbg_tx_test fpm[pool4-active]: dpi_buf_size=%u => frames<=%u use pool4; pool4_avail=UNKNOWN (no read-only POOL4 STAT; do not read ALLOC_DEALLOC); pool1_xon_xoff rc=%d xon=%u xoff=%u\n",
		ctx.dpi.fpm_buf_size, ctx.dpi.fpm_buf_size, (int)!f1.xon_ok,
		f1.xon, f1.xoff);
	kfree(frame);
	return count;
}

static const struct file_operations xrdp_m3_dbg_tx_fpm_fops = {
	.owner = THIS_MODULE,
	.read = xrdp_m3_dbg_tx_fpm_read,
	.llseek = generic_file_llseek,
};

static const struct file_operations xrdp_m3_dbg_tx_test_fops = {
	.owner = THIS_MODULE,
	.write = xrdp_m3_dbg_tx_test_write,
};

/* p203a/p204: runtime read-only ARL table dump via debugfs (works with diag=0). */
static int xrdp_m3_arl_format(char *buf, size_t size);

static ssize_t xrdp_m3_dbg_arl_read(struct file *file, char __user *ubuf,
				    size_t count, loff_t *ppos)
{
	char *buf;
	int len;
	ssize_t ret;

	if (*ppos != 0)
		return 0;
	if (xrdp_m3_dbg_removing)
		return -ENODEV;
	buf = kzalloc(16384, GFP_KERNEL);
	if (!buf)
		return -ENOMEM;
	len = xrdp_m3_arl_format(buf, 16384);
	ret = simple_read_from_buffer(ubuf, count, ppos, buf, len);
	kfree(buf);
	return ret;
}

static const struct file_operations xrdp_m3_dbg_arl_fops = {
	.owner = THIS_MODULE,
	.read = xrdp_m3_dbg_arl_read,
	.llseek = generic_file_llseek,
};

static int xrdp_m3_tx_qos_format(char *buf, size_t size);

static ssize_t xrdp_m3_dbg_tx_qos_read(struct file *file, char __user *ubuf,
				       size_t count, loff_t *ppos)
{
	char *buf;
	int len;
	ssize_t ret;

	(void)file;
	if (*ppos != 0)
		return 0;
	if (xrdp_m3_dbg_removing)
		return -ENODEV;
	buf = kzalloc(2048, GFP_KERNEL);
	if (!buf)
		return -ENOMEM;
	len = xrdp_m3_tx_qos_format(buf, 2048);
	ret = simple_read_from_buffer(ubuf, count, ppos, buf, len);
	kfree(buf);
	return ret;
}

static const struct file_operations xrdp_m3_dbg_tx_qos_fops = {
	.owner = THIS_MODULE,
	.read = xrdp_m3_dbg_tx_qos_read,
	.llseek = generic_file_llseek,
};


/* p205 E3b2: runtime VPORT_CFG / BRIDGE_CFG visibility and switchable
 * forwarding-isolation experiments (V0..V4).  Every write saves the original
 * per-object values once so "restore" / m1_restore can roll back. */
#define XRD_M3_M1_VPORT_MAX	8

struct xrdp_m3_m1_vport_state {
	rdd_vport_cfg_entry_t e;
	bdmf_boolean method;
	bdmf_boolean egress_en;
	bdmf_boolean ingress_en;
	bdmf_boolean ls_fc;
	uint32_t egress_map;
	uint8_t profile;
};

struct xrdp_m3_m1_vport_saved {
	bool valid;
	struct xrdp_m3_m1_vport_state s;
};

struct xrdp_m3_m1_bridge_state {
	u8 hit;
	u8 avail;
	u8 failed;
	u8 agg;
	u16 res_offset;
	u16 ctx_offset;
};

struct xrdp_m3_m1_bridge_saved {
	bool valid;
	struct xrdp_m3_m1_bridge_state s;
};

static struct xrdp_m3_m1_vport_saved m1_vsaved[XRD_M3_M1_VPORT_MAX];
static struct xrdp_m3_m1_bridge_saved m1_bsaved[3];

static bool xrdp_m3_m1_table_ok(uint32_t *arr, unsigned int core)
{
	return core < GROUPED_EN_SEGMENTS_NUM &&
	       arr[core] != INVALID_TABLE_ADDRESS &&
	       rdp_runner_core_addr[core] != 0;
}

static int xrdp_m3_m1_vport_get(uint32_t v, struct xrdp_m3_m1_vport_state *s)
{
	int rc;

	if (v >= XRD_M3_M1_VPORT_MAX)
		return -EINVAL;
	memset(s, 0, sizeof(*s));
	rc = rdd_ag_processing_vport_cfg_entry_get(v, &s->e);
	if (rc)
		return rc;
	rc = rdd_ag_processing_vport_cfg_table_bridge_and_vlan_lookup_method_get(v, &s->method);
	if (rc)
		return rc;
	rc = rdd_ag_processing_vport_cfg_table_egress_isolation_en_get(v, &s->egress_en);
	if (rc)
		return rc;
	rc = rdd_ag_processing_vport_cfg_table_ingress_isolation_en_get(v, &s->ingress_en);
	if (rc)
		return rc;
	rc = rdd_ag_processing_vport_cfg_table_ls_fc_cfg_get(v, &s->ls_fc);
	if (rc)
		return rc;
	rc = rdd_ag_processing_vport_cfg_table_egress_isolation_map_get(v, &s->egress_map);
	if (rc)
		return rc;
	rc = rdd_ag_processing_vport_cfg_ex_table_ingress_filter_profile_get(v, &s->profile);
	return rc;
}

static int xrdp_m3_m1_vport_put(uint32_t v, struct xrdp_m3_m1_vport_state *s)
{
	int rc;

	rc = rdd_ag_processing_vport_cfg_entry_set(v, &s->e);
	if (rc)
		return rc;
	rc = rdd_ag_processing_vport_cfg_table_bridge_and_vlan_lookup_method_set(v, s->method);
	if (rc)
		return rc;
	rc = rdd_ag_processing_vport_cfg_table_egress_isolation_en_set(v, s->egress_en);
	if (rc)
		return rc;
	rc = rdd_ag_processing_vport_cfg_table_ingress_isolation_en_set(v, s->ingress_en);
	if (rc)
		return rc;
	rc = rdd_ag_processing_vport_cfg_table_ls_fc_cfg_set(v, s->ls_fc);
	if (rc)
		return rc;
	rc = rdd_ag_processing_vport_cfg_table_egress_isolation_map_set(v, s->egress_map);
	if (rc)
		return rc;
	rc = rdd_ag_processing_vport_cfg_ex_table_ingress_filter_profile_set(v, s->profile);
	return rc;
}

static int xrdp_m3_m1_vport_save(uint32_t v)
{
	int rc;

	if (v >= XRD_M3_M1_VPORT_MAX)
		return -EINVAL;
	if (m1_vsaved[v].valid)
		return 0;
	rc = xrdp_m3_m1_vport_get(v, &m1_vsaved[v].s);
	if (!rc)
		m1_vsaved[v].valid = true;
	return rc;
}

static void xrdp_m3_m1_vport_log(uint32_t v, const char *tag)
{
	struct xrdp_m3_m1_vport_state s;
	int rc = xrdp_m3_m1_vport_get(v, &s);

	if (rc) {
		pr_err("xrdp_m3: m1_vport[%u] %s get failed rc=%d\n", v, tag, rc);
		return;
	}
	pr_info("xrdp_m3: m1_vport[%u] %s: sa_en=%u da_en=%u sa_miss=%u da_miss=%u egress_en=%u ingress_en=%u map=%#x method=%u profile=%#x ls_fc=%u\n",
		v, tag, (unsigned)s.e.sa_lookup_en, (unsigned)s.e.da_lookup_en,
		(unsigned)s.e.sa_lookup_miss_action, (unsigned)s.e.da_lookup_miss_action,
		(unsigned)s.egress_en, (unsigned)s.ingress_en, s.egress_map,
		(unsigned)s.method, (unsigned)s.profile, (unsigned)s.ls_fc);
}

static int xrdp_m3_m1_bridge_get(unsigned int mod, struct xrdp_m3_m1_bridge_state *s)
{
	if (mod >= 3)
		return -EINVAL;
	memset(s, 0, sizeof(*s));
	RDD_BRIDGE_CFG_HIT_READ_G(s->hit, RDD_BRIDGE_CFG_TABLE_ADDRESS_ARR, mod);
	RDD_BRIDGE_CFG_BRIDGE_RESULTS_AVAILABLE_READ_G(s->avail, RDD_BRIDGE_CFG_TABLE_ADDRESS_ARR, mod);
	RDD_BRIDGE_CFG_BRIDGE_FW_FAILED_READ_G(s->failed, RDD_BRIDGE_CFG_TABLE_ADDRESS_ARR, mod);
	RDD_BRIDGE_CFG_VLAN_AGGREGATION_READ_G(s->agg, RDD_BRIDGE_CFG_TABLE_ADDRESS_ARR, mod);
	RDD_BRIDGE_CFG_RES_OFFSET_READ_G(s->res_offset, RDD_BRIDGE_CFG_TABLE_ADDRESS_ARR, mod);
	RDD_BRIDGE_CFG_CONTEXT_OFFSET_READ_G(s->ctx_offset, RDD_BRIDGE_CFG_TABLE_ADDRESS_ARR, mod);
	return 0;
}

static int xrdp_m3_m1_bridge_save(unsigned int mod)
{
	int rc;

	if (mod >= 3)
		return -EINVAL;
	if (m1_bsaved[mod].valid)
		return 0;
	rc = xrdp_m3_m1_bridge_get(mod, &m1_bsaved[mod].s);
	if (!rc)
		m1_bsaved[mod].valid = true;
	return rc;
}

static int xrdp_m3_m1_bridge_write(unsigned int mod,
				   struct xrdp_m3_m1_bridge_state *s)
{
	if (mod >= 3)
		return -EINVAL;
	RDD_BRIDGE_CFG_HIT_WRITE_G(!!s->hit, RDD_BRIDGE_CFG_TABLE_ADDRESS_ARR, mod);
	RDD_BRIDGE_CFG_BRIDGE_RESULTS_AVAILABLE_WRITE_G(!!s->avail, RDD_BRIDGE_CFG_TABLE_ADDRESS_ARR, mod);
	RDD_BRIDGE_CFG_BRIDGE_FW_FAILED_WRITE_G(!!s->failed, RDD_BRIDGE_CFG_TABLE_ADDRESS_ARR, mod);
	RDD_BRIDGE_CFG_VLAN_AGGREGATION_WRITE_G(!!s->agg, RDD_BRIDGE_CFG_TABLE_ADDRESS_ARR, mod);
	return 0;
}

static void xrdp_m3_m1_bridge_log(unsigned int mod, const char *tag)
{
	struct xrdp_m3_m1_bridge_state s;
	u8 raw4[8] = {}, raw15[8] = {};
	int rc = xrdp_m3_m1_bridge_get(mod, &s);

	if (rc) {
		pr_err("xrdp_m3: m1_bridge[%u] %s get failed rc=%d\n", mod, tag, rc);
		return;
	}
	if (xrdp_m3_m1_table_ok(RDD_BRIDGE_CFG_TABLE_ADDRESS_ARR, 4))
		memcpy(raw4, &(RDD_BRIDGE_CFG_TABLE_PTR(4))->entry[mod], sizeof(raw4));
	if (xrdp_m3_m1_table_ok(RDD_BRIDGE_CFG_TABLE_ADDRESS_ARR, 15))
		memcpy(raw15, &(RDD_BRIDGE_CFG_TABLE_PTR(15))->entry[mod], sizeof(raw15));
	pr_info("xrdp_m3: m1_bridge[%u] %s: hit=%u avail=%u failed=%u agg=%u res_off=%#x ctx_off=%#x raw4=%*phN raw15=%*phN\n",
		mod, tag, (unsigned)s.hit, (unsigned)s.avail, (unsigned)s.failed,
		(unsigned)s.agg, (unsigned)s.res_offset, (unsigned)s.ctx_offset,
		8, raw4, 8, raw15);
}

static int xrdp_m3_m1_bridge_fix(void)
{
	static const char *const names[3] = { "LS", "US", "DS" };
	unsigned int mod;
	int rc;

	for (mod = 0; mod < 3; mod++) {
		struct xrdp_m3_m1_bridge_state n;

		rc = xrdp_m3_m1_bridge_save(mod);
		if (rc)
			return rc;
		memset(&n, 0, sizeof(n));
		n.hit = 1;
		n.failed = 0;
		n.agg = 0;
		n.avail = (mod == BRIDGE_FLOW_DS) ? 0 : 1;
		rc = xrdp_m3_m1_bridge_write(mod, &n);
		if (rc)
			return rc;
		xrdp_m3_m1_bridge_log(mod, "fixed");
		pr_info("xrdp_m3: m1_bridge[%u](%s) rewrite: hit=1 avail=%u failed=0 agg=0 (res/ctx offsets preserved)\n",
			mod, names[mod], (unsigned)n.avail);
	}
	return 0;
}

static int xrdp_m3_m1_set_v1(uint32_t v, bool ingress, bool method)
{
	struct xrdp_m3_m1_vport_state s;
	int rc;

	rc = xrdp_m3_m1_vport_save(v);
	if (rc)
		return rc;
	rc = xrdp_m3_m1_vport_get(v, &s);
	if (rc)
		return rc;
	s.egress_en = 1;
	s.ingress_en = ingress ? 1 : 0;
	s.method = method ? 1 : 0;
	s.egress_map = 0x3f;
	rc = xrdp_m3_m1_vport_put(v, &s);
	if (rc)
		pr_err("xrdp_m3: m1_vport[%u] put failed rc=%d\n", v, rc);
	else
		xrdp_m3_m1_vport_log(v, "set");
	return rc;
}

static int xrdp_m3_m1_apply_v(bool ingress, bool method, bool vport0)
{
	uint32_t v;
	int rc;

	for (v = 1; v <= 5; v++) {
		rc = xrdp_m3_m1_set_v1(v, ingress, method);
		if (rc)
			return rc;
	}
	if (vport0 && sfp_dp) {
		rc = xrdp_m3_m1_set_v1(0, ingress, method);
		if (rc)
			return rc;
	}
	return 0;
}

static int xrdp_m3_m1_restore_all(void)
{
	uint32_t v;
	unsigned int mod;
	int rc = 0, r;

	for (v = 0; v < XRD_M3_M1_VPORT_MAX; v++) {
		if (!m1_vsaved[v].valid)
			continue;
		r = xrdp_m3_m1_vport_put(v, &m1_vsaved[v].s);
		pr_info("xrdp_m3: m1_vport[%u] restore rc=%d\n", v, r);
		if (r && !rc)
			rc = r;
		m1_vsaved[v].valid = false;
		xrdp_m3_m1_vport_log(v, "restored");
	}
	for (mod = 0; mod < 3; mod++) {
		if (!m1_bsaved[mod].valid)
			continue;
		r = xrdp_m3_m1_bridge_write(mod, &m1_bsaved[mod].s);
		pr_info("xrdp_m3: m1_bridge[%u] restore rc=%d\n", mod, r);
		if (r && !rc)
			rc = r;
		m1_bsaved[mod].valid = false;
		xrdp_m3_m1_bridge_log(mod, "restored");
	}
	return rc;
}

static int xrdp_m3_m1_vport_format(char *buf, size_t size)
{
	int len = 0;
	uint32_t v;

	for (v = 0; v < XRD_M3_M1_VPORT_MAX; v++) {
		struct xrdp_m3_m1_vport_state s;
		u8 raw4[8] = {}, raw15[8] = {};
		int rc = xrdp_m3_m1_vport_get(v, &s);

		if (len >= (int)size - 320)
			break;
		if (xrdp_m3_m1_table_ok(RDD_VPORT_CFG_TABLE_ADDRESS_ARR, 4))
			memcpy(raw4, &(RDD_VPORT_CFG_TABLE_PTR(4))->entry[v], sizeof(raw4));
		if (xrdp_m3_m1_table_ok(RDD_VPORT_CFG_TABLE_ADDRESS_ARR, 15))
			memcpy(raw15, &(RDD_VPORT_CFG_TABLE_PTR(15))->entry[v], sizeof(raw15));
		len += scnprintf(buf + len, size - len,
			"m1_vport[%u]: rc=%d sa_en=%u da_en=%u sa_miss=%u da_miss=%u egress_en=%u ingress_en=%u egress_map=%#x method=%u profile=%#x ls_fc=%u raw4=%*phN raw15=%*phN\n",
			v, rc, (unsigned)s.e.sa_lookup_en, (unsigned)s.e.da_lookup_en,
			(unsigned)s.e.sa_lookup_miss_action, (unsigned)s.e.da_lookup_miss_action,
			(unsigned)s.egress_en, (unsigned)s.ingress_en, s.egress_map,
			(unsigned)s.method, (unsigned)s.profile, (unsigned)s.ls_fc,
			8, raw4, 8, raw15);
	}
	return len;
}

static int xrdp_m3_m1_bridge_format(char *buf, size_t size)
{
	static const char *const names[3] = { "LS", "US", "DS" };
	int len = 0;
	unsigned int mod, rel, total, shown = 0;

	for (mod = 0; mod < 3; mod++) {
		struct xrdp_m3_m1_bridge_state s;
		u8 raw4[8] = {}, raw15[8] = {};
		int rc = xrdp_m3_m1_bridge_get(mod, &s);

		if (xrdp_m3_m1_table_ok(RDD_BRIDGE_CFG_TABLE_ADDRESS_ARR, 4))
			memcpy(raw4, &(RDD_BRIDGE_CFG_TABLE_PTR(4))->entry[mod], sizeof(raw4));
		if (xrdp_m3_m1_table_ok(RDD_BRIDGE_CFG_TABLE_ADDRESS_ARR, 15))
			memcpy(raw15, &(RDD_BRIDGE_CFG_TABLE_PTR(15))->entry[mod], sizeof(raw15));
		len += scnprintf(buf + len, size - len,
			"m1_bridge[%u](%s): rc=%d hit=%u avail=%u failed=%u agg=%u res_off=%#x ctx_off=%#x raw4=%*phN raw15=%*phN\n",
			mod, names[mod], rc, (unsigned)s.hit, (unsigned)s.avail,
			(unsigned)s.failed, (unsigned)s.agg, (unsigned)s.res_offset,
			(unsigned)s.ctx_offset, 8, raw4, 8, raw15);
	}

	total = GET_TBL_SIZE(g_hash_cfg.tbl_cfg[GET_SW_TABLE_ID(HASH_TABLE_BRIDGE_AND_VLAN_LKP)].tbl_size) *
		HASH_NUM_OF_ENGINES;
	len += scnprintf(buf + len, size - len,
		"m1_bridge_hash: table=%u entries=%u\n",
		(unsigned)HASH_TABLE_BRIDGE_AND_VLAN_LKP, total);
	for (rel = 0; rel < total && len < (int)size - 256; rel++) {
		u8 key[8] = {}, ext[6] = {}, ictx[3] = {};
		bdmf_boolean skp = 0;
		u8 cfg = 0;
		u32 k, iso;
		u16 vport, vid;
		RDD_BRIDGE_AND_VLAN_LKP_RESULT_DTS res;

		if (drv_hash_key_get(HASH_TABLE_BRIDGE_AND_VLAN_LKP, (u16)rel, key))
			continue;
		if (drv_hash_get_context((u16)rel, HASH_TABLE_BRIDGE_AND_VLAN_LKP,
					 ext, ictx, &skp, &cfg))
			continue;
		if (skp || !cfg)
			continue;
		k = (u32)key[4] | ((u32)key[5] << 8) |
		    ((u32)key[6] << 16) | ((u32)key[7] << 24);
		vport = (u16)((k >> 12) & 0x3f);
		vid = (u16)(k & 0xfff);
		memset(&res, 0, sizeof(res));
		rdd_bridge_bridge_and_vlan_ctx_hash_ctx_decompose(&res, ictx, ext);
		iso = (res.port_isolation_map_15_0 & 0xffff) |
		      ((res.port_isolation_map_23_16 & 0xff) << 16) |
		      ((res.port_isolation_map_31_24 & 0xff) << 24);
		len += scnprintf(buf + len, size - len,
			"m1_bridge_hash[%u]: rel=%u vport=%u vid=%u key=%*phN int=%*phN ext=%*phN sa_en=%u da_en=%u sa_miss=%u da_miss=%u method=%u agg=%u profile=%#x iso=%#x\n",
			shown++, rel, vport, vid, 8, key, 3, ictx, 6, ext,
			(unsigned)res.sa_lookup_en, (unsigned)res.da_lookup_en,
			(unsigned)res.sa_lookup_miss_action,
			(unsigned)res.da_lookup_miss_action,
			(unsigned)res.arl_lookup_method, (unsigned)res.aggregation_en,
			(unsigned)res.ingress_filter_profile, iso);
		if (shown >= 32)
			break;
	}
	if (!shown)
		len += scnprintf(buf + len, size - len, "m1_bridge_hash: empty\n");
	return len;
}

static ssize_t xrdp_m3_dbg_m1_vport_read(struct file *file, char __user *ubuf,
					 size_t count, loff_t *ppos)
{
	char *buf;
	int len;
	ssize_t ret;

	if (*ppos != 0)
		return 0;
	if (xrdp_m3_dbg_removing)
		return -ENODEV;
	buf = kzalloc(8192, GFP_KERNEL);
	if (!buf)
		return -ENOMEM;
	mutex_lock(&xrdp_m3_dbg_tx_lock);
	len = xrdp_m3_m1_vport_format(buf, 8192);
	mutex_unlock(&xrdp_m3_dbg_tx_lock);
	ret = simple_read_from_buffer(ubuf, count, ppos, buf, len);
	kfree(buf);
	return ret;
}

static int xrdp_m3_m1_parse_kv(uint32_t v, struct xrdp_m3_m1_vport_state *s,
			       char *tok)
{
	char *eq = strchr(tok, '=');
	char *k = tok, *val;
	u32 x = 0;
	int rc;

	if (!eq)
		return -EINVAL;
	*eq = '\0';
	val = eq + 1;
	if (!strcmp(k, "egress_en") || !strcmp(k, "egress_iso_en")) {
		rc = kstrtou32(val, 0, &x);
		if (rc || x > 1)
			return -EINVAL;
		s->egress_en = x;
	} else if (!strcmp(k, "ingress_en") || !strcmp(k, "ingress_iso_en")) {
		rc = kstrtou32(val, 0, &x);
		if (rc || x > 1)
			return -EINVAL;
		s->ingress_en = x;
	} else if (!strcmp(k, "map") || !strcmp(k, "egress_map") ||
		   !strcmp(k, "vport_map") || !strcmp(k, "iso_map") ||
		   !strcmp(k, "egress_isolation_map")) {
		rc = kstrtou32(val, 0, &x);
		if (rc)
			return -EINVAL;
		s->egress_map = x;
	} else if (!strcmp(k, "method") || !strcmp(k, "bridge_method") ||
		   !strcmp(k, "bridge_and_vlan_lookup_method")) {
		rc = kstrtou32(val, 0, &x);
		if (rc || x > 1)
			return -EINVAL;
		s->method = x;
	} else if (!strcmp(k, "profile") || !strcmp(k, "ingress_filter_profile")) {
		rc = kstrtou32(val, 0, &x);
		if (rc || x > 63)
			return -EINVAL;
		s->profile = (u8)x;
	} else if (!strcmp(k, "ls_fc") || !strcmp(k, "ls_fc_cfg")) {
		rc = kstrtou32(val, 0, &x);
		if (rc || x > 1)
			return -EINVAL;
		s->ls_fc = x;
	} else if (!strcmp(k, "sa_en")) {
		rc = kstrtou32(val, 0, &x);
		if (rc || x > 1)
			return -EINVAL;
		s->e.sa_lookup_en = x;
	} else if (!strcmp(k, "da_en")) {
		rc = kstrtou32(val, 0, &x);
		if (rc || x > 1)
			return -EINVAL;
		s->e.da_lookup_en = x;
	} else if (!strcmp(k, "sa_miss")) {
		rc = kstrtou32(val, 0, &x);
		if (rc || x > 3)
			return -EINVAL;
		s->e.sa_lookup_miss_action = x;
	} else if (!strcmp(k, "da_miss")) {
		rc = kstrtou32(val, 0, &x);
		if (rc || x > 3)
			return -EINVAL;
		s->e.da_lookup_miss_action = x;
	} else if (!strcmp(k, "ingress_map") || !strcmp(k, "ingress_isolation_map")) {
		pr_info("xrdp_m3: m1_vport[%u] has no ingress_isolation_map field in RDD_VPORT_CFG (only ingress_isolation_en)\n", v);
		return -EOPNOTSUPP;
	} else {
		return -EINVAL;
	}
	return 0;
}

static ssize_t xrdp_m3_dbg_m1_vport_write(struct file *file,
					  const char __user *ubuf,
					  size_t count, loff_t *ppos)
{
	char kbuf[512], *p, *tok, *rest;
	int rc = 0;

	if (xrdp_m3_dbg_removing)
		return -ENODEV;
	if (count == 0 || count >= sizeof(kbuf))
		return -EINVAL;
	if (copy_from_user(kbuf, ubuf, count))
		return -EFAULT;
	kbuf[count] = '\0';
	mutex_lock(&xrdp_m3_dbg_tx_lock);
	p = kbuf;
	tok = strsep(&p, " \t\r\n");
	if (!tok || !*tok) {
		rc = -EINVAL;
		goto out;
	}
	if (!strcmp(tok, "V0")) {
		pr_info("xrdp_m3: m1_vport cmd=V0 read-only (no register writes)\n");
	} else if (!strcmp(tok, "V1")) {
		pr_info("xrdp_m3: m1_vport cmd=V1 egress_isolation_en=1 ingress=0 map=0x3f method=0 vport1..5\n");
		rc = xrdp_m3_m1_apply_v(false, false, false);
	} else if (!strcmp(tok, "V2")) {
		pr_info("xrdp_m3: m1_vport cmd=V2 ingress_isolation_en=1 method=1 + V1\n");
		rc = xrdp_m3_m1_apply_v(true, true, false);
	} else if (!strcmp(tok, "V3")) {
		pr_info("xrdp_m3: m1_vport cmd=V3 per-vport egress_map=0x3f + V2 (vport0 if sfp_dp=%d)\n",
			sfp_dp);
		rc = xrdp_m3_m1_apply_v(true, true, true);
	} else if (!strcmp(tok, "V4") || !strcmp(tok, "fixbridge")) {
		pr_info("xrdp_m3: m1_vport cmd=V4 bridge module rewrite\n");
		rc = xrdp_m3_m1_bridge_fix();
	} else if (!strcmp(tok, "restore")) {
		pr_info("xrdp_m3: m1_vport cmd=restore all saved originals\n");
		rc = xrdp_m3_m1_restore_all();
	} else if (!strcmp(tok, "set")) {
		struct xrdp_m3_m1_vport_state s;
		uint32_t v;
		char *vtok = strsep(&p, " \t\r\n");

		if (!vtok || kstrtou32(vtok, 0, &v) || v >= XRD_M3_M1_VPORT_MAX) {
			rc = -EINVAL;
			goto out;
		}
		rc = xrdp_m3_m1_vport_save(v);
		if (rc)
			goto out;
		rc = xrdp_m3_m1_vport_get(v, &s);
		if (rc)
			goto out;
		rest = p;
		while ((tok = strsep(&rest, " \t\r\n")) != NULL) {
			if (!*tok)
				continue;
			rc = xrdp_m3_m1_parse_kv(v, &s, tok);
			if (rc)
				goto out;
		}
		rc = xrdp_m3_m1_vport_put(v, &s);
		if (!rc)
			xrdp_m3_m1_vport_log(v, "set");
	} else {
		rc = -EINVAL;
	}
out:
	if (rc)
		pr_info("xrdp_m3: m1_vport cmd failed rc=%d\n", rc);
	mutex_unlock(&xrdp_m3_dbg_tx_lock);
	return rc ? rc : (ssize_t)count;
}

static ssize_t xrdp_m3_dbg_m1_bridge_read(struct file *file, char __user *ubuf,
					  size_t count, loff_t *ppos)
{
	char *buf;
	int len;
	ssize_t ret;

	if (*ppos != 0)
		return 0;
	if (xrdp_m3_dbg_removing)
		return -ENODEV;
	buf = kzalloc(16384, GFP_KERNEL);
	if (!buf)
		return -ENOMEM;
	mutex_lock(&xrdp_m3_dbg_tx_lock);
	len = xrdp_m3_m1_bridge_format(buf, 16384);
	mutex_unlock(&xrdp_m3_dbg_tx_lock);
	ret = simple_read_from_buffer(ubuf, count, ppos, buf, len);
	kfree(buf);
	return ret;
}

static ssize_t xrdp_m3_dbg_m1_bridge_write(struct file *file,
					   const char __user *ubuf,
					   size_t count, loff_t *ppos)
{
	char kbuf[64], *p, *tok;
	int rc = 0;

	if (xrdp_m3_dbg_removing)
		return -ENODEV;
	if (count == 0 || count >= sizeof(kbuf))
		return -EINVAL;
	if (copy_from_user(kbuf, ubuf, count))
		return -EFAULT;
	kbuf[count] = '\0';
	mutex_lock(&xrdp_m3_dbg_tx_lock);
	p = kbuf;
	tok = strsep(&p, " \t\r\n");
	if (!tok || !*tok) {
		rc = -EINVAL;
	} else if (!strcmp(tok, "V4") || !strcmp(tok, "fix")) {
		pr_info("xrdp_m3: m1_bridge cmd=%s rewrite bridge modules\n", tok);
		rc = xrdp_m3_m1_bridge_fix();
	} else if (!strcmp(tok, "restore")) {
		pr_info("xrdp_m3: m1_bridge cmd=restore\n");
		rc = xrdp_m3_m1_restore_all();
	} else {
		rc = -EINVAL;
	}
	if (rc)
		pr_info("xrdp_m3: m1_bridge cmd failed rc=%d\n", rc);
	mutex_unlock(&xrdp_m3_dbg_tx_lock);
	return rc ? rc : (ssize_t)count;
}

static ssize_t xrdp_m3_dbg_m1_restore_write(struct file *file,
					    const char __user *ubuf,
					    size_t count, loff_t *ppos)
{
	if (xrdp_m3_dbg_removing)
		return -ENODEV;
	if (count == 0)
		return -EINVAL;
	mutex_lock(&xrdp_m3_dbg_tx_lock);
	pr_info("xrdp_m3: m1_restore triggered\n");
	xrdp_m3_m1_restore_all();
	mutex_unlock(&xrdp_m3_dbg_tx_lock);
	return (ssize_t)count;
}

static const struct file_operations xrdp_m3_dbg_m1_vport_fops = {
	.owner = THIS_MODULE,
	.read = xrdp_m3_dbg_m1_vport_read,
	.write = xrdp_m3_dbg_m1_vport_write,
	.llseek = generic_file_llseek,
};

static const struct file_operations xrdp_m3_dbg_m1_bridge_fops = {
	.owner = THIS_MODULE,
	.read = xrdp_m3_dbg_m1_bridge_read,
	.write = xrdp_m3_dbg_m1_bridge_write,
	.llseek = generic_file_llseek,
};

static const struct file_operations xrdp_m3_dbg_m1_restore_fops = {
	.owner = THIS_MODULE,
	.write = xrdp_m3_dbg_m1_restore_write,
};

static ssize_t xrdp_m3_dbg_force_ic_read(struct file *file,
					 char __user *ubuf, size_t count,
					 loff_t *ppos)
{
	char *buf;
	int len;
	ssize_t ret;

	(void)file;
	if (*ppos != 0)
		return 0;
	if (xrdp_m3_dbg_removing)
		return -ENODEV;
	buf = kzalloc(PAGE_SIZE, GFP_KERNEL);
	if (!buf)
		return -ENOMEM;
	len = xrdp_m3_p217_force_ic_format(buf, PAGE_SIZE);
	ret = simple_read_from_buffer(ubuf, count, ppos, buf, len);
	kfree(buf);
	return ret;
}

static ssize_t xrdp_m3_dbg_force_ic_write(struct file *file,
					  const char __user *ubuf,
					  size_t count, loff_t *ppos)
{
	char kbuf[32], *p, *tok;
	int val, rc;

	(void)file;
	(void)ppos;
	if (xrdp_m3_dbg_removing)
		return -ENODEV;
	if (count == 0 || count >= sizeof(kbuf))
		return -EINVAL;
	if (copy_from_user(kbuf, ubuf, count))
		return -EFAULT;
	kbuf[count] = '\0';
	p = kbuf;
	tok = strsep(&p, " \t\r\n");
	if (!tok || !*tok || kstrtoint(tok, 0, &val))
		return -EINVAL;
	rc = xrdp_m3_p217_set_force_ic(val);
	return rc ? rc : (ssize_t)count;
}

static const struct file_operations xrdp_m3_dbg_force_ic_fops = {
	.owner = THIS_MODULE,
	.read = xrdp_m3_dbg_force_ic_read,
	.write = xrdp_m3_dbg_force_ic_write,
	.llseek = generic_file_llseek,
};

/*
 * p217 tcam_flow: add/del/readback a TCAM IP_FLOW_US/DS forwarding rule.
 * Write "add" (defaults from e5_tcam_* module params) with optional
 * key=value overrides, or "del" to remove the last rule.  Read always dumps
 * the current default knobs and the last rule/context/readback state.
 */
static ssize_t xrdp_m3_dbg_tcam_flow_read(struct file *file,
					  char __user *ubuf,
					  size_t count, loff_t *ppos)
{
	char *buf;
	int len;
	ssize_t ret;

	(void)file;
	if (*ppos != 0)
		return 0;
	if (xrdp_m3_dbg_removing)
		return -ENODEV;
	buf = kzalloc(PAGE_SIZE, GFP_KERNEL);
	if (!buf)
		return -ENOMEM;
	len = xrdp_m3_p217_tcam_flow_format(buf, PAGE_SIZE);
	ret = simple_read_from_buffer(ubuf, count, ppos, buf, len);
	kfree(buf);
	return ret;
}

static int xrdp_m3_p217_tcam_parse_action(const char *s, unsigned int *out)
{
	if (!strcmp(s, "forward") || !strcmp(s, "fwd")) {
		*out = 0;
		return 0;
	}
	if (!strcmp(s, "host") || !strcmp(s, "trap")) {
		*out = 1;
		return 0;
	}
	if (!strcmp(s, "drop")) {
		*out = 2;
		return 0;
	}
	return kstrtouint(s, 0, out);
}

static int xrdp_m3_p217_tcam_parse_kv(struct xrdp_m3_p217_cfg *c,
				      char *tok)
{
	char *eq = strchr(tok, '=');
	char *k = tok, *v;
	unsigned int u;

	if (!eq)
		return -EINVAL;
	*eq = '\0';
	v = eq + 1;
	if (!*v)
		return -EINVAL;
	if (!strcmp(k, "src")) {
		snprintf(c->src, sizeof(c->src), "%s", v);
		return 0;
	}
	if (!strcmp(k, "dst")) {
		snprintf(c->dst, sizeof(c->dst), "%s", v);
		return 0;
	}
	if (!strcmp(k, "action"))
		return xrdp_m3_p217_tcam_parse_action(v, &c->action);
	if (!strcmp(k, "trap") || !strcmp(k, "trap_reason")) {
		if (xrdp_m3_p217_parse_reason(v, &u))
			return -EINVAL;
		c->trap_reason = u;
		return 0;
	}
	if (!strcmp(k, "wild")) {
		if (kstrtouint(v, 0, &u))
			return -EINVAL;
		if (u)
			c->match = 4; /* field_mask=0 is rejected by rdd_tcam_rule_add */
		return 0;
	}
	if (!strcmp(k, "sport")) {
		if (kstrtouint(v, 0, &u)) return -EINVAL;
		c->sport = u; return 0;
	}
	if (!strcmp(k, "dport")) {
		if (kstrtouint(v, 0, &u)) return -EINVAL;
		c->dport = u; return 0;
	}
	if (!strcmp(k, "proto")) {
		if (kstrtouint(v, 0, &u)) return -EINVAL;
		c->proto = u; return 0;
	}
	if (!strcmp(k, "in") || !strcmp(k, "in_vport")) {
		if (kstrtouint(v, 0, &u)) return -EINVAL;
		c->in_vport = u; return 0;
	}
	if (!strcmp(k, "table")) {
		if (kstrtouint(v, 0, &u)) return -EINVAL;
		c->table_id = u; return 0;
	}
	if (!strcmp(k, "to_lan")) {
		if (kstrtouint(v, 0, &u)) return -EINVAL;
		c->to_lan = u; return 0;
	}
	if (!strcmp(k, "egress") || !strcmp(k, "egress_port")) {
		if (kstrtouint(v, 0, &u)) return -EINVAL;
		c->egress = u; return 0;
	}
	if (!strcmp(k, "tx_flow")) {
		if (kstrtouint(v, 0, &u)) return -EINVAL;
		c->tx_flow = u; return 0;
	}
	if (!strcmp(k, "queue") || !strcmp(k, "tc")) {
		if (kstrtouint(v, 0, &u)) return -EINVAL;
		c->queue = u; return 0;
	}
	if (!strcmp(k, "forw") || !strcmp(k, "forw_mode")) {
		if (!strcmp(v, "flow"))
			u = 1; /* p221 fix: c->forw_mode is boolean 1=flow */
		else if (!strcmp(v, "pkt") || !strcmp(v, "packet"))
			u = 0;
		else if (kstrtouint(v, 0, &u))
			return -EINVAL;
		c->forw_mode = u; return 0;
	}
	if (!strcmp(k, "qos") || !strcmp(k, "qos_method")) {
		if (kstrtouint(v, 0, &u)) return -EINVAL;
		c->qos_method = u; return 0;
	}
	if (!strcmp(k, "prio") || !strcmp(k, "priority")) {
		if (kstrtouint(v, 0, &u)) return -EINVAL;
		c->prio = u; return 0;
	}
	if (!strcmp(k, "ct") || !strcmp(k, "ct_idx")) {
		if (kstrtouint(v, 0, &u)) return -EINVAL;
		c->ct = u; return 0;
	}
	if (!strcmp(k, "match")) {
		if (kstrtouint(v, 0, &u)) return -EINVAL;
		c->match = u; return 0;
	}
	if (!strcmp(k, "mcast")) {
		if (kstrtouint(v, 0, &u)) return -EINVAL;
		c->include_mcast = u; return 0;
	}
	if (!strcmp(k, "etype")) {
		if (kstrtouint(v, 0, &u)) return -EINVAL;
		c->etype = u; return 0;
	}
	if (!strcmp(k, "l3") || !strcmp(k, "l3proto")) {
		if (kstrtouint(v, 0, &u)) return -EINVAL;
		c->l3proto = u; return 0;
	}
	return -EINVAL;
}

static ssize_t xrdp_m3_dbg_tcam_flow_write(struct file *file,
					   const char __user *ubuf,
					   size_t count, loff_t *ppos)
{
	char kbuf[512], *p, *tok, *save;
	struct xrdp_m3_p217_cfg cfg;
	int rc = 0;

	(void)file;
	(void)ppos;
	if (xrdp_m3_dbg_removing)
		return -ENODEV;
	if (count == 0 || count >= sizeof(kbuf))
		return -EINVAL;
	if (copy_from_user(kbuf, ubuf, count))
		return -EFAULT;
	kbuf[count] = '\0';
	p = kbuf;
	tok = strsep(&p, " \t\r\n");
	if (!tok || !*tok)
		return -EINVAL;
	if (!strcmp(tok, "del")) {
		rc = xrdp_m3_p217_tcam_flow_del("dbg");
		return rc ? rc : (ssize_t)count;
	}
	if (strcmp(tok, "add")) {
		if (!strcmp(tok, "dump") || !strcmp(tok, "status") ||
		    !strcmp(tok, "cat"))
			return (ssize_t)count;
		pr_err("xrdp_m3: p217 tcam_flow: unknown cmd '%s' (use add [k=v...] | del)\n",
		       tok);
		return -EINVAL;
	}
	xrdp_m3_p217_cfg_defaults(&cfg);
	while ((save = strsep(&p, " \t\r\n")) != NULL) {
		if (!*save)
			continue;
		if (!strcmp(save, "default"))
			continue;
		if (!strcmp(save, "wild")) {
			cfg.match = 4;
			continue;
		}
		if (xrdp_m3_p217_tcam_parse_kv(&cfg, save)) {
			pr_err("xrdp_m3: p217 tcam_flow: bad token '%s' (expect key=value or 'del')\n",
			       save);
			return -EINVAL;
		}
	}
	rc = xrdp_m3_p217_tcam_flow_add(&cfg, "dbg");
	return rc ? rc : (ssize_t)count;
}

static const struct file_operations xrdp_m3_dbg_tcam_flow_fops = {
	.owner = THIS_MODULE,
	.read = xrdp_m3_dbg_tcam_flow_read,
	.write = xrdp_m3_dbg_tcam_flow_write,
	.llseek = generic_file_llseek,
};

static ssize_t xrdp_m3_dbg_tcam_cnt_read(struct file *file,
					 char __user *ubuf,
					 size_t count, loff_t *ppos)
{
	char *buf;
	int len;
	ssize_t ret;

	(void)file;
	if (*ppos != 0)
		return 0;
	if (xrdp_m3_dbg_removing)
		return -ENODEV;
	buf = kzalloc(PAGE_SIZE, GFP_KERNEL);
	if (!buf)
		return -ENOMEM;
	len = xrdp_m3_p218_tcam_cnt_format(buf, PAGE_SIZE);
	ret = simple_read_from_buffer(ubuf, count, ppos, buf, len);
	kfree(buf);
	return ret;
}

static const struct file_operations xrdp_m3_dbg_tcam_cnt_fops = {
	.owner = THIS_MODULE,
	.read = xrdp_m3_dbg_tcam_cnt_read,
	.llseek = generic_file_llseek,
};

static void xrdp_m3_debugfs_init(void)
{
	struct dentry *f;
	int rc;

	xrdp_m3_dbg_removing = false;
	xrdp_m3_dbg_dir = debugfs_create_dir("xrdp_m3", NULL);
	if (IS_ERR_OR_NULL(xrdp_m3_dbg_dir)) {
		rc = IS_ERR(xrdp_m3_dbg_dir) ? (int)PTR_ERR(xrdp_m3_dbg_dir) : -ENODEV;
		pr_warn("xrdp_m3: debugfs: create_dir xrdp_m3 failed rc=%d; DP4 debugfs disabled\n", rc);
		xrdp_m3_dbg_dir = NULL;
		return;
	}
	f = debugfs_create_file("m9_tx_test", 0200, xrdp_m3_dbg_dir, NULL,
				&xrdp_m3_dbg_tx_test_fops);
	if (IS_ERR_OR_NULL(f))
		pr_warn("xrdp_m3: debugfs: create m9_tx_test failed rc=%d\n",
			IS_ERR(f) ? (int)PTR_ERR(f) : -ENODEV);
	f = debugfs_create_file("m9_tx_fpm", 0444, xrdp_m3_dbg_dir, NULL,
				&xrdp_m3_dbg_tx_fpm_fops);
	if (IS_ERR_OR_NULL(f))
		pr_warn("xrdp_m3: debugfs: create m9_tx_fpm failed rc=%d\n",
			IS_ERR(f) ? (int)PTR_ERR(f) : -ENODEV);
	f = debugfs_create_file("m2_fc", 0444, xrdp_m3_dbg_dir, NULL,
				&xrdp_m3_dbg_m2_fc_fops);
	if (IS_ERR_OR_NULL(f))
		pr_warn("xrdp_m3: debugfs: create m2_fc failed rc=%d\n",
			IS_ERR(f) ? (int)PTR_ERR(f) : -ENODEV);
	f = debugfs_create_file("m2_natc", 0644, xrdp_m3_dbg_dir, NULL,
				&xrdp_m3_dbg_m2_natc_fops);
	if (IS_ERR_OR_NULL(f))
		pr_warn("xrdp_m3: debugfs: create m2_natc failed rc=%d\n",
			IS_ERR(f) ? (int)PTR_ERR(f) : -ENODEV);
	f = debugfs_create_file("txflow_fill", 0200, xrdp_m3_dbg_dir, NULL,
				&xrdp_m3_dbg_txflow_fill_fops);
	if (IS_ERR_OR_NULL(f))
		pr_warn("xrdp_m3: debugfs: create txflow_fill failed rc=%d\n",
			IS_ERR(f) ? (int)PTR_ERR(f) : -ENODEV);
	f = debugfs_create_file("txflow_dump", 0444, xrdp_m3_dbg_dir, NULL,
				&xrdp_m3_dbg_txflow_dump_fops);
	if (IS_ERR_OR_NULL(f))
		pr_warn("xrdp_m3: debugfs: create txflow_dump failed rc=%d\n",
			IS_ERR(f) ? (int)PTR_ERR(f) : -ENODEV);
	f = debugfs_create_file("bbh_cnt", 0444, xrdp_m3_dbg_dir, NULL,
				&xrdp_m3_dbg_bbh_cnt_fops);
	if (IS_ERR_OR_NULL(f))
		pr_warn("xrdp_m3: debugfs: create bbh_cnt failed rc=%d\n",
			IS_ERR(f) ? (int)PTR_ERR(f) : -ENODEV);
	f = debugfs_create_file("rnr_dmem", 0444, xrdp_m3_dbg_dir, NULL,
				&xrdp_m3_dbg_rnr_dmem_fops);
	if (IS_ERR_OR_NULL(f))
		pr_warn("xrdp_m3: debugfs: create rnr_dmem failed rc=%d\n",
			IS_ERR(f) ? (int)PTR_ERR(f) : -ENODEV);
	f = debugfs_create_file("redirect_mode", 0200, xrdp_m3_dbg_dir, NULL,
				&xrdp_m3_dbg_redirect_mode_fops);
	if (IS_ERR_OR_NULL(f))
		pr_warn("xrdp_m3: debugfs: create redirect_mode failed rc=%d\n",
			IS_ERR(f) ? (int)PTR_ERR(f) : -ENODEV);
	f = debugfs_create_file("cpu_redirect", 0644, xrdp_m3_dbg_dir, NULL,
				&xrdp_m3_dbg_cpu_redirect_fops);
	if (IS_ERR_OR_NULL(f))
		pr_warn("xrdp_m3: debugfs: create cpu_redirect failed rc=%d\n",
			IS_ERR(f) ? (int)PTR_ERR(f) : -ENODEV);
	f = debugfs_create_file("e5_dump_pb", 0644, xrdp_m3_dbg_dir, NULL,
				&xrdp_m3_dbg_e5_dump_pb_fops);
	if (IS_ERR_OR_NULL(f))
		pr_warn("xrdp_m3: debugfs: create e5_dump_pb failed rc=%d\n",
			IS_ERR(f) ? (int)PTR_ERR(f) : -ENODEV);
	f = debugfs_create_file("arl_dump", 0444, xrdp_m3_dbg_dir, NULL,
				&xrdp_m3_dbg_arl_fops);
	if (IS_ERR_OR_NULL(f))
		pr_warn("xrdp_m3: debugfs: create arl_dump failed rc=%d\n",
			IS_ERR(f) ? (int)PTR_ERR(f) : -ENODEV);
	f = debugfs_create_file("m1_vport", 0644, xrdp_m3_dbg_dir, NULL,
				&xrdp_m3_dbg_m1_vport_fops);
	if (IS_ERR_OR_NULL(f))
		pr_warn("xrdp_m3: debugfs: create m1_vport failed rc=%d\n",
			IS_ERR(f) ? (int)PTR_ERR(f) : -ENODEV);
	f = debugfs_create_file("m1_bridge", 0644, xrdp_m3_dbg_dir, NULL,
				&xrdp_m3_dbg_m1_bridge_fops);
	if (IS_ERR_OR_NULL(f))
		pr_warn("xrdp_m3: debugfs: create m1_bridge failed rc=%d\n",
			IS_ERR(f) ? (int)PTR_ERR(f) : -ENODEV);
	f = debugfs_create_file("m1_restore", 0200, xrdp_m3_dbg_dir, NULL,
				&xrdp_m3_dbg_m1_restore_fops);
	if (IS_ERR_OR_NULL(f))
		pr_warn("xrdp_m3: debugfs: create m1_restore failed rc=%d\n",
			IS_ERR(f) ? (int)PTR_ERR(f) : -ENODEV);
	f = debugfs_create_file("tx_qos", 0444, xrdp_m3_dbg_dir, NULL,
				&xrdp_m3_dbg_tx_qos_fops);
	if (IS_ERR_OR_NULL(f))
		pr_warn("xrdp_m3: debugfs: create tx_qos failed rc=%d\n",
			IS_ERR(f) ? (int)PTR_ERR(f) : -ENODEV);
	f = debugfs_create_file("force_ic", 0644, xrdp_m3_dbg_dir, NULL,
				&xrdp_m3_dbg_force_ic_fops);
	if (IS_ERR_OR_NULL(f))
		pr_warn("xrdp_m3: debugfs: create force_ic failed rc=%d\n",
			IS_ERR(f) ? (int)PTR_ERR(f) : -ENODEV);
	f = debugfs_create_file("tcam_flow", 0644, xrdp_m3_dbg_dir, NULL,
				&xrdp_m3_dbg_tcam_flow_fops);
	if (IS_ERR_OR_NULL(f))
		pr_warn("xrdp_m3: debugfs: create tcam_flow failed rc=%d\n",
			IS_ERR(f) ? (int)PTR_ERR(f) : -ENODEV);
	f = debugfs_create_file("tcam_cnt", 0444, xrdp_m3_dbg_dir, NULL,
				&xrdp_m3_dbg_tcam_cnt_fops);
	if (IS_ERR_OR_NULL(f))
		pr_warn("xrdp_m3: debugfs: create tcam_cnt failed rc=%d\n",
			IS_ERR(f) ? (int)PTR_ERR(f) : -ENODEV);
	pr_info("xrdp_m3: debugfs: /sys/kernel/debug/xrdp_m3/{arl_dump(ro),cpu_redirect(rw),e5_dump_pb(rw),force_ic(rw),m1_bridge(rw),m1_restore(wo),m1_vport(rw),m2_fc(ro),m2_natc(rw),m9_tx_fpm(ro),m9_tx_test(wo),redirect_mode(wo),rnr_dmem(ro),tcam_cnt(ro),tcam_flow(rw),tx_qos(ro)} ready\n");
}

static void xrdp_m3_debugfs_exit(void)
{
	xrdp_m3_dbg_removing = true;
	mutex_lock(&xrdp_m3_dbg_tx_lock);
	if (xrdp_m3_dbg_dir) {
		debugfs_remove_recursive(xrdp_m3_dbg_dir);
		xrdp_m3_dbg_dir = NULL;
	}
	mutex_unlock(&xrdp_m3_dbg_tx_lock);
}


static irqreturn_t xrdp_m3_irq_hard(int irq, void *dev_id)
{
	u32 isr = 0;

	if (ag_drv_ubus_slv_rnr_intr_ctrl_isr_get(&isr))
		return IRQ_NONE;
	if (!(isr & (1u << M3_RXQ)))
		return IRQ_NONE;
	pr_debug("xrdp_m3: IRQ isr=%#x clear RXQ%u\n", isr, M3_RXQ);
	ag_drv_ubus_slv_rnr_intr_ctrl_isr_set(1u << M3_RXQ);
	atomic_inc(&m3_irq_count);
	if (xrdp_m3_netdev_napi_schedule(M3_DATA_RING))
		return IRQ_HANDLED;
	return IRQ_WAKE_THREAD;
}

static irqreturn_t xrdp_m3_irq_thread(int irq, void *dev_id)
{
	int i;

	for (i = 0; i < rx_budget; i++) {
		rdpa_cpu_rx_info_t info;
		unsigned int seq;
		int rc;

		memset(&info, 0, sizeof(info));
		rc = rdp_cpu_ring_get_packet(M3_DATA_RING, &info);
		if (rc) {
			if (rc != BDMF_ERR_NO_MORE)
				atomic_inc(&m3_rx_errors);
			break;
		}
		seq = atomic_inc_return(&m3_rx_packets);
		xrdp_m3_reason_account(info.reason);
		if (dump_limit > 0 && m3_printed < (unsigned int)dump_limit) {
			m3_printed++;
			xrdp_m3_dump_pkt(&info, seq, M3_DATA_RING);
		}
		if (xrdp_m3_netdev_enabled()) {
			xrdp_m3_netdev_rx_one(M3_DATA_RING, &info, false);
			continue;
		}
		if (tx.auto_reply && tx.ready)
			xrdp_m3_tx_rx_reply(&info);
		if (arl_learn)
			xrdp_m3_arl_learn_rx(&info);
		if (info.data)
			rdp_recycle_buf_to_feed(PDATA_TO_PFKBUFF(info.data, BCM_PKT_HEADROOM));
		else
			atomic_inc(&m3_rx_errors);
	}

	/* p194: do NOT W1C at thread end.  Clearing after the last ring check
	 * can swallow a newly asserted RXQ pending bit and wedge RX.  The hard
	 * handler clears before draining; a new packet re-asserts the line. */
	if (max_pkts > 0 && !m3_masked &&
	    atomic_read(&m3_rx_packets) >= max_pkts) {
		u32 ier = 0;

		if (!xrdp_m3_ier_modify(0, 1u << M3_RXQ, &ier)) {
			m3_masked = true;
			pr_info("xrdp_m3: max_pkts=%d reached, masked RXQ%u IRQ\n",
				max_pkts, M3_RXQ);
		}
	}
	return IRQ_HANDLED;
}

/* task-63b: threaded RX handlers for stock CPU data rings 3 and 4. */
static irqreturn_t xrdp_m3_r34_irq_hard(int irq, void *dev_id)
{
	struct xrdp_m3_r34_arg *arg = dev_id;
	u32 isr = 0;

	if (ag_drv_ubus_slv_rnr_intr_ctrl_isr_get(&isr))
		return IRQ_NONE;
	if (!(isr & arg->bit))
		return IRQ_NONE;
	ag_drv_ubus_slv_rnr_intr_ctrl_isr_set(arg->bit);
	atomic_inc(&m3_irq_count);
	atomic_inc(&g_rx34_irqs);
	if (xrdp_m3_netdev_napi_schedule(arg->ring_id))
		return IRQ_HANDLED;
	return IRQ_WAKE_THREAD;
}

static irqreturn_t xrdp_m3_r34_irq_thread(int irq, void *dev_id)
{
	struct xrdp_m3_r34_arg *arg = dev_id;
	int i;

	for (i = 0; i < rx_budget; i++) {
		rdpa_cpu_rx_info_t info;
		unsigned int seq;
		int rc;

		memset(&info, 0, sizeof(info));
		rc = rdp_cpu_ring_get_packet(arg->ring_id, &info);
		if (rc) {
			if (rc != BDMF_ERR_NO_MORE) {
				atomic_inc(&m3_rx_errors);
				atomic_inc(&g_rx34_errors);
			}
			break;
		}
		seq = atomic_inc_return(&m3_rx_packets);
		atomic_inc(&g_rx34_packets);
		xrdp_m3_reason_account(info.reason);
		if (dump_limit > 0 && m3_printed < (unsigned int)dump_limit) {
			m3_printed++;
			pr_info("xrdp_m3: %s packet seq=%u ring=%u\n",
				arg->name, seq, arg->ring_id);
			xrdp_m3_dump_pkt(&info, seq, arg->ring_id);
		}
		if (xrdp_m3_netdev_enabled()) {
			xrdp_m3_netdev_rx_one(arg->ring_id, &info, false);
			continue;
		}
		if (tx.auto_reply && tx.ready)
			xrdp_m3_tx_rx_reply(&info);
		if (arl_learn)
			xrdp_m3_arl_learn_rx(&info);
		if (info.data)
			rdp_recycle_buf_to_feed(PDATA_TO_PFKBUFF(info.data,
								  BCM_PKT_HEADROOM));
		else {
			atomic_inc(&m3_rx_errors);
			atomic_inc(&g_rx34_errors);
		}
	}
	/* p194: same as RXQ0 thread: leave pending bit to the next hard IRQ. */
	if (max_pkts > 0 && !arg->masked &&
	    atomic_read(&m3_rx_packets) >= max_pkts) {
		u32 ier = 0;

		if (!xrdp_m3_ier_modify(0, arg->bit, &ier)) {
			arg->masked = true;
			pr_info("xrdp_m3: max_pkts=%d reached, masked RXQ%u (%s) IRQ\n",
				max_pkts, arg->rxq, arg->name);
		}
	}
	return IRQ_HANDLED;
}

static uint8_t xrdp_m3_reason_tc(unsigned int reason)
{
	/* Numeric values from rdpa_cpu_basic.h; main.c does not include rdpa_*.h. */
	switch (reason) {
	case 32: /* etype_pppoe_d */
	case 33: /* etype_pppoe_s */
	case 34: /* etype_arp */
	case 37: /* etype_801_1ag_cfm */
	case 45: /* l4_icmp */
	case 6:  /* icmpv6 */
	case 5:  /* igmp */
	case 11: /* dhcp */
	case 51: /* l4_udef_0 */
		return 1;
	default:
		return 0;
	}
}

static int xrdp_m3_init_tables(void)
{
	int i, rc;
	bool use34 = xrdp_m3_ring34_active();
	u8 low_q = use34 ? M3_CPU_LOW_RING : M3_RXQ;
	u8 high_q = use34 ? M3_CPU_HIGH_RING : M3_RXQ;

	for (i = 0; i < M3_REASON_NUM; i++) {
		uint8_t tc = use34 ? xrdp_m3_reason_tc(i) : 0;

		rc = rdd_ag_cpu_rx_cpu_reason_to_tc_set(i, tc);
		if (rc) {
			pr_err("xrdp_m3: reason_to_tc[%d] failed: %d\n", i, rc);
			return rc;
		}
	}
	for (i = 0; i < M3_TC_RXQ_NUM; i++) {
		rdpa_cpu_port p = (rdpa_cpu_port)(i / RDPA_CPU_TC_NUM);
		uint8_t tc = i % RDPA_CPU_TC_NUM;
		u8 q = (use34 && tc == 1) ? high_q : low_q;

		rdd_cpu_tc_to_rxq_set(p, tc, q);
		rdd_cpu_exc_tc_to_rxq_set(p, tc, q);
	}
	for (i = 0; i < M3_VPORT_NUM; i++)
		rdd_cpu_vport_cpu_obj_set((rdd_vport_id_t)i, 0);

	if (use34)
		pr_info("xrdp_m3: tables programmed: stock mapping reason high=TC1/low=TC0, TC0->RXQ%u, TC1->RXQ%u, vport[0..%d]=CPU_OBJ0\n",
			low_q, high_q, M3_VPORT_NUM - 1);
	else
		pr_info("xrdp_m3: tables programmed: reason[0..%d]=TC0, TC/EXC[0..%d]=RXQ%u, vport[0..%d]=CPU_OBJ0\n",
			M3_REASON_NUM - 1, M3_TC_RXQ_NUM - 1, M3_RXQ, M3_VPORT_NUM - 1);
	return 0;
}

static const rdd_rdd_vport xrdp_m3_vports[] = {
	RDD_LAN0_VPORT, RDD_LAN1_VPORT, RDD_LAN2_VPORT,
	RDD_LAN3_VPORT, RDD_LAN4_VPORT,
};

static void xrdp_m3_dump_rx_flow(uint32_t flow_index, const char *tag)
{
	uint32_t dest = 0, vport = 0, cntr = 0;

	RDD_RX_FLOW_ENTRY_FLOW_DEST_READ_G(dest, RDD_RX_FLOW_TABLE_ADDRESS_ARR,
					   flow_index);
	RDD_RX_FLOW_ENTRY_VIRTUAL_PORT_READ_G(vport, RDD_RX_FLOW_TABLE_ADDRESS_ARR,
					      flow_index);
	RDD_RX_FLOW_ENTRY_CNTR_ID_READ_G(cntr, RDD_RX_FLOW_TABLE_ADDRESS_ARR,
					 flow_index);
	pr_info("xrdp_m3: rx_flow[%u] %s: dest=%u vport=%u cntr=%u\n",
		flow_index, tag, dest, vport, cntr);
}

static void xrdp_m3_dump_default_flow(uint32_t flow_index, const char *tag)
{
	RDD_RULE_BASED_CONTEXT_ENTRY_DTS e;
	const u8 *raw = NULL;

	if (!g_rx_flow_context_ptr) {
		pr_info("xrdp_m3: def_flow[%u] %s: context table not mapped in this load\n",
			flow_index, tag);
		return;
	}
	memset(&e, 0, sizeof(e));
	rdd_rx_default_flow_context_get(flow_index, &e);
	if (flow_index < 320)
		raw = (const u8 *)g_rx_flow_context_ptr +
		      flow_index * sizeof(rx_def_flow_context_t);
	pr_info("xrdp_m3: def_flow[%u] %s: no_fwd=%u no_fwd_action=%u trap_reason=%u cntr=%u rule=%u to_lan=%u flow_or_port=%u policer_en=%u policer_id=%u flow_based_forward=%u raw16=%*phN\n",
		flow_index, tag, (unsigned)e.no_fwd, (unsigned)e.no_fwd_action,
		(unsigned)e.trap_reason, (unsigned)e.cntr_id, (unsigned)e.rule,
		(unsigned)e.to_lan, (unsigned)e.flow_or_port,
		(unsigned)e.policer_enable, (unsigned)e.policer_id,
		(unsigned)e.flow_based_forward, raw ? 16 : 0,
		raw ? raw : (const u8 *)"");
}

static void xrdp_m3_dump_vport_cfg(uint32_t vport, const char *tag)
{
	rdd_vport_cfg_entry_t e;
	bdmf_boolean bridge_method = 0;
	bdmf_boolean iso_en = 0;
	uint32_t iso_map = 0;
	uint8_t ing_profile = 0xff;
	int rc;

	memset(&e, 0, sizeof(e));
	rc = rdd_ag_processing_vport_cfg_entry_get(vport, &e);
	if (rc) {
		pr_err("xrdp_m3: vport_cfg[%u] get failed (%s): %d\n",
		       vport, tag, rc);
		return;
	}
	rdd_ag_processing_vport_cfg_table_bridge_and_vlan_lookup_method_get(
		vport, &bridge_method);
	rdd_ag_processing_vport_cfg_table_egress_isolation_en_get(vport, &iso_en);
	rdd_ag_processing_vport_cfg_table_egress_isolation_map_get(vport, &iso_map);
	rdd_ag_processing_vport_cfg_ex_table_ingress_filter_profile_get(
		vport, &ing_profile);
	pr_info("xrdp_m3: vport_cfg[%u] %s: sa_en=%u da_en=%u sa_miss=%u da_miss=%u bridge_method=%u egress_isolation_en=%u egress_isolation_map=%#x ingress_filter_profile=%u\n",
		vport, tag, (unsigned)e.sa_lookup_en, (unsigned)e.da_lookup_en,
		(unsigned)e.sa_lookup_miss_action, (unsigned)e.da_lookup_miss_action,
		(unsigned)bridge_method, (unsigned)iso_en, iso_map,
		(unsigned)ing_profile);
}

static DEFINE_SPINLOCK(g_fdb_pin_lock);
static atomic_t g_fdb_pin_active = ATOMIC_INIT(0);

static bool xrdp_m3_arl_bridge_dynamic(void)
{
	return arl_learn && arl_bridge_sync && xrdp_m3_netdev_enabled();
}

static bool xrdp_m3_arl_is_local_mac(const u8 mac[6])
{
	unsigned long flags;
	unsigned int i, n;
	bool found = false;

	spin_lock_irqsave(&g_local_mac_lock, flags);
	n = g_local_mac_cnt;
	for (i = 0; i < n && i < M3_LOCAL_MAC_MAX; i++) {
		if (!memcmp(g_local_macs[i], mac, 6)) {
			found = true;
			break;
		}
	}
	spin_unlock_irqrestore(&g_local_mac_lock, flags);
	return found;
}

static bool xrdp_m3_arl_vport_bridged(u16 vport)
{
	u32 members;

	if (bridge_lan_only && vport == M3_WAN_VPORT)
		return false;
	if (!xrdp_m3_arl_bridge_dynamic())
		return true;
	if (vport >= M3_BRIDGE_VPORTS)
		return false;
	members = READ_ONCE(g_bridge_members);
	return (members & (1u << vport)) != 0;
}

static bool xrdp_m3_arl_param_pinned(const u8 mac[6], u16 vid)
{
	unsigned int i;
	u16 static_vid = (u16)(arl_add_vid & 0x0fff);

	if (g_arl_add_mac_valid && vid == static_vid &&
	    !memcmp(g_arl_add_mac, mac, 6))
		return true;
	for (i = 0; i < g_arl_extra_cnt; i++) {
		if (g_arl_extra[i].vid == vid &&
		    !memcmp(g_arl_extra[i].mac, mac, 6))
			return true;
	}
	if (arl_mcast_fwd) {
		for (i = 0; i < ARRAY_SIZE(g_arl_mcast_macs); i++) {
			if (vid == static_vid &&
			    !memcmp(g_arl_mcast_macs[i], mac, 6))
				return true;
		}
	}
	return false;
}

static int xrdp_m3_fdb_pin_lookup(const u8 mac[6], u16 vid)
{
	unsigned long flags;
	int i, found = -1;

	spin_lock_irqsave(&g_fdb_pin_lock, flags);
	for (i = 0; i < M3_FDB_PIN_MAX; i++) {
		if (g_fdb_pins[i].used && g_fdb_pins[i].vid == vid &&
		    !memcmp(g_fdb_pins[i].mac, mac, 6)) {
			found = i;
			break;
		}
	}
	spin_unlock_irqrestore(&g_fdb_pin_lock, flags);
	return found;
}

static int xrdp_m3_fdb_pin_upsert(const u8 mac[6], u16 vid, u8 vport)
{
	unsigned long flags;
	int i, free_idx = -1;

	spin_lock_irqsave(&g_fdb_pin_lock, flags);
	for (i = 0; i < M3_FDB_PIN_MAX; i++) {
		if (!g_fdb_pins[i].used) {
			if (free_idx < 0)
				free_idx = i;
			continue;
		}
		if (g_fdb_pins[i].vid == vid &&
		    !memcmp(g_fdb_pins[i].mac, mac, 6)) {
			g_fdb_pins[i].vport = vport;
			spin_unlock_irqrestore(&g_fdb_pin_lock, flags);
			return 0;
		}
	}
	if (free_idx < 0) {
		spin_unlock_irqrestore(&g_fdb_pin_lock, flags);
		return -ENOSPC;
	}
	g_fdb_pins[free_idx].used = true;
	memcpy(g_fdb_pins[free_idx].mac, mac, 6);
	g_fdb_pins[free_idx].vid = vid;
	g_fdb_pins[free_idx].vport = vport;
	g_fdb_pin_cnt++;
	atomic_inc(&g_fdb_pin_active);
	spin_unlock_irqrestore(&g_fdb_pin_lock, flags);
	return 0;
}

static bool xrdp_m3_fdb_pin_del(const u8 mac[6], u16 vid)
{
	unsigned long flags;
	int i;
	bool removed = false;

	spin_lock_irqsave(&g_fdb_pin_lock, flags);
	for (i = 0; i < M3_FDB_PIN_MAX; i++) {
		if (g_fdb_pins[i].used && g_fdb_pins[i].vid == vid &&
		    !memcmp(g_fdb_pins[i].mac, mac, 6)) {
			g_fdb_pins[i].used = false;
			if (g_fdb_pin_cnt)
				g_fdb_pin_cnt--;
			atomic_dec(&g_fdb_pin_active);
			removed = true;
			break;
		}
	}
	spin_unlock_irqrestore(&g_fdb_pin_lock, flags);
	return removed;
}

static void xrdp_m3_fdb_pin_clear(void)
{
	unsigned long flags;

	spin_lock_irqsave(&g_fdb_pin_lock, flags);
	memset(g_fdb_pins, 0, sizeof(g_fdb_pins));
	g_fdb_pin_cnt = 0;
	atomic_set(&g_fdb_pin_active, 0);
	spin_unlock_irqrestore(&g_fdb_pin_lock, flags);
}

static void xrdp_m3_fdb_queue_notify(const u8 mac[6], u16 vid, u8 vport,
				     bool add)
{
	unsigned long flags;
	unsigned int idx;

	if (!arl_fdb_sync || !arl_learn || !g_bridge_wq)
		return;
	spin_lock_irqsave(&g_fdb_notify_lock, flags);
	if (g_fdb_notify_cnt >= M3_FDB_NOTIFY_MAX) {
		spin_unlock_irqrestore(&g_fdb_notify_lock, flags);
		atomic_inc(&g_arl_notify_dropped);
		return;
	}
	idx = g_fdb_notify_tail;
	memcpy(g_fdb_notify[idx].mac, mac, 6);
	g_fdb_notify[idx].vid = vid;
	g_fdb_notify[idx].vport = vport;
	g_fdb_notify[idx].add = add;
	g_fdb_notify_tail = (g_fdb_notify_tail + 1) % M3_FDB_NOTIFY_MAX;
	g_fdb_notify_cnt++;
	spin_unlock_irqrestore(&g_fdb_notify_lock, flags);
	queue_work(g_bridge_wq, &g_fdb_notify_work);
}

static struct net_device *xrdp_m3_bridge_vport_dev(u8 vport)
{
	if (vport >= 1 && vport <= 5)
		return xrdp_m3_netdev_lport_dev((int)vport - 1);
	if (vport == 0 && sfp_dp)
		return xrdp_m3_sfp_netdev_get();
	return NULL;
}

static int xrdp_m3_bridge_dev_to_vport(const struct net_device *dev)
{
	int i;

	if (!dev)
		return -1;
	for (i = 0; i < 5; i++) {
		if (xrdp_m3_netdev_lport_dev(i) == dev)
			return i + 1;
	}
	if (sfp_dp && xrdp_m3_sfp_netdev_get() == dev)
		return 0;
	return -1;
}

static int xrdp_m3_add_vport_bridge_hash(uint32_t vport, u32 iso)
{
	RDD_BRIDGE_AND_VLAN_LKP_RESULT_DTS result;
	RDD_BRIDGE_AND_VLAN_LKP_CMD_DTS cmd;
	hash_result_t hash_res;
	uint8_t ext_ctx[6] = {};
	uint8_t int_ctx[3] = {};
	bdmf_error_t rc;

	memset(&result, 0, sizeof(result));
	result.sa_lookup_en = vport_sa_lookup >= 0 ?
		(vport_sa_lookup ? 1 : 0) : 1;
	result.da_lookup_en = vport_da_lookup >= 0 ?
		(vport_da_lookup ? 1 : 0) : 1;
	result.sa_lookup_miss_action = vport_sa_miss >= 0 ?
		vport_sa_miss : ACTION_TRAP;
	result.da_lookup_miss_action = vport_da_miss >= 0 ?
		vport_da_miss : ACTION_TRAP;
	result.protocol_filters_dis = 0;
	result.arl_lookup_method = vport_bridge_method >= 0 ?
		vport_bridge_method : 0;
	result.aggregation_en = 0;
	result.wan_vid = 0;
	result.ingress_filter_profile = xrdp_m3_ing_filter_mask ?
		XRD_ING_FILTER_PROFILE : 0x3f;
	result.port_isolation_map_15_0 = iso & 0xffff;
	result.port_isolation_map_23_16 = (iso >> 16) & 0xff;
	result.port_isolation_map_31_24 = (iso >> 24) & 0xff;

	rdd_bridge_bridge_and_vlan_ctx_hash_ctx_compose(&result, int_ctx, ext_ctx);
	memset(&cmd, 0, sizeof(cmd));
	cmd.vport = (uint32_t)vport & 0x3f;
	cmd.vid = 0;
	memset(&hash_res, 0, sizeof(hash_res));
	rc = drv_hash_find(HASH_TABLE_BRIDGE_AND_VLAN_LKP, (uint8_t *)&cmd, &hash_res);
	if (rc) {
		pr_err("xrdp_m3: bridge hash find vport=%u vid=0 failed rc=%d\n",
		       vport, (int)rc);
		return (int)rc;
	}
	if (hash_res.match == HASH_MISS) {
		rc = drv_hash_rule_add(HASH_TABLE_BRIDGE_AND_VLAN_LKP,
				       (uint8_t *)&cmd, ext_ctx, int_ctx);
		pr_info("xrdp_m3: bridge hash add vport=%u vid=0 iso=%#x rc=%d ext=%*phN int=%*phN\n",
			vport, iso, (int)rc, 6, ext_ctx, 3, int_ctx);
	} else {
		rc = drv_hash_modify_context(HASH_TABLE_BRIDGE_AND_VLAN_LKP,
					      hash_res.match_index, ext_ctx, int_ctx);
		pr_info("xrdp_m3: bridge hash modify vport=%u vid=0 iso=%#x idx=%d rc=%d\n",
			vport, iso, (int)hash_res.match_index, (int)rc);
	}
	pr_info("xrdp_m3: bridge hash ctx vport=%u vid=0 sa_en=%u da_en=%u sa_miss=%u da_miss=%u method=%u ing_profile=%#x iso=%#x rc=%d\n",
		vport, (unsigned)result.sa_lookup_en, (unsigned)result.da_lookup_en,
		(unsigned)result.sa_lookup_miss_action,
		(unsigned)result.da_lookup_miss_action,
		(unsigned)result.arl_lookup_method,
		(unsigned)result.ingress_filter_profile, iso, (int)rc);
	return (int)rc;
}

static int xrdp_m3_add_bridge_hashes(void)
{
	unsigned int i, v;
	int rc;

	for (i = 0; i < ARRAY_SIZE(xrdp_m3_vports); i++) {
		v = xrdp_m3_vports[i];
		rc = xrdp_m3_add_vport_bridge_hash(v, g_bridge_iso[v]);
		if (rc)
			return rc;
	}
	return 0;
}

static void xrdp_m3_bridge_schedule_refresh(void)
{
	if (g_bridge_wq && g_bridge_sync_started)
		queue_work(g_bridge_wq, &g_bridge_refresh_work);
}

static void xrdp_m3_bridge_fdb_notify_dev(const u8 mac[6], u16 vid,
					  struct net_device *dev, bool add,
					  bool offloaded)
{
	struct switchdev_notifier_fdb_info fdb;

	if (!dev || !netif_is_bridge_port(dev))
		return;
	memset(&fdb, 0, sizeof(fdb));
	fdb.info.dev = dev;
	fdb.addr = mac;
	fdb.vid = vid;
	fdb.added_by_user = false;
	fdb.is_local = false;
	fdb.locked = false;
	fdb.offloaded = offloaded;
	call_switchdev_notifiers(add ? SWITCHDEV_FDB_ADD_TO_BRIDGE :
				 SWITCHDEV_FDB_DEL_TO_BRIDGE,
				 dev, &fdb.info, NULL);
}

/* Caller must hold g_arl_mtx. */
static int xrdp_m3_arl_remove_key(const u8 mac[6], u16 vid, const char *tag)
{
	RDD_BRIDGE_ARL_LKP_CMD_DTS key;
	hash_result_t res;
	bdmf_error_t rc;

	memset(&key, 0, sizeof(key));
	key.mac_1_2 = (u16)(((u32)mac[0] << 8) | mac[1]);
	key.mac_3_6 = ((u32)mac[2] << 24) | ((u32)mac[3] << 16) |
		      ((u32)mac[4] << 8) | mac[5];
	key.vid = vid;
	memset(&res, 0, sizeof(res));
	rc = drv_hash_find(HASH_TABLE_ARL, (uint8_t *)&key, &res);
	if (rc)
		return (int)rc;
	if (res.match == HASH_MISS)
		return -ENOENT;
	rc = drv_hash_rule_remove_index(HASH_TABLE_ARL, res.match_index);
	if (rc)
		pr_err("xrdp_m3: ARL remove: tag=%s mac=%pM vid=%u idx=%u rc=%d\n",
		       tag, mac, vid, (unsigned)res.match_index, (int)rc);
	return (int)rc;
}

static void xrdp_m3_bridge_fdb_apply(const struct xrdp_m3_fdb_ev *ev)
{
	struct net_device *dev;
	bool member;
	int rc = 0;
	int n;

	dev = xrdp_m3_bridge_vport_dev(ev->vport);
	member = xrdp_m3_arl_vport_bridged(ev->vport);
	if (!ev->add)
		atomic_inc(&g_fdb_ev_del);
	else
		atomic_inc(&g_fdb_ev_add);

	/* p225: bridge FDB flapping includes ports excluded from ARL allowed
	 * set (strict bridge_lan_only excludes WAN vport1). Drop both add and
	 * delete events for nonmember vports before touching ARL/pins; count
	 * them instead of logging every event. */
	if (!member) {
		atomic_inc(&g_fdb_skip_nonmember);
		return;
	}

	n = ev->add ? atomic_read(&g_fdb_ev_add) : atomic_read(&g_fdb_ev_del);
	mutex_lock(&g_arl_mtx);
	if (!ev->add) {
		bool had;

		if (xrdp_m3_arl_param_pinned(ev->mac, ev->vid)) {
			atomic_inc(&g_fdb_pin_skipped);
			mutex_unlock(&g_arl_mtx);
			return;
		}
		had = xrdp_m3_fdb_pin_del(ev->mac, ev->vid);
		if (!xrdp_m3_arl_remove_key(ev->mac, ev->vid, "fdb-del"))
			rc = 0;
		else
			rc = -ENOENT;
		xrdp_m3_arl_track_del(ev->mac, ev->vid);
		mutex_unlock(&g_arl_mtx);
		if ((had || n <= 8 || (n % 1024) == 0) && rc && rc != -ENOENT)
			pr_info("xrdp_m3: bridge_fdb: del mac=%pM vid=%u vport=%u pinned=%d rc=%d n=%d\n",
				ev->mac, (unsigned)ev->vid, ev->vport,
				had ? 1 : 0, rc, n);
		return;
	}
	if (xrdp_m3_arl_param_pinned(ev->mac, ev->vid)) {
		atomic_inc(&g_fdb_pin_skipped);
		mutex_unlock(&g_arl_mtx);
		return;
	}
	if (ev->by_user) {
		rc = xrdp_m3_fdb_pin_upsert(ev->mac, ev->vid, ev->vport);
		if (rc) {
			atomic_inc(&g_fdb_pin_skipped);
			mutex_unlock(&g_arl_mtx);
			pr_warn("xrdp_m3: bridge_fdb: pin table full, drop static mac=%pM vid=%u\n",
				ev->mac, (unsigned)ev->vid);
			return;
		}
	}
	rc = xrdp_m3_arl_write(ev->mac, ev->vid, ev->vport, 0, 0,
			       true, false, ev->by_user ? "fdb-static" : "fdb");
	if (!rc)
		xrdp_m3_arl_track_add(ev->mac, ev->vid);
	mutex_unlock(&g_arl_mtx);

	if (!rc) {
		if (ev->by_user) {
			if (dev) {
				struct switchdev_notifier_fdb_info fdb;

				memset(&fdb, 0, sizeof(fdb));
				fdb.info.dev = dev;
				fdb.addr = ev->mac;
				fdb.vid = ev->vid;
				fdb.added_by_user = true;
				fdb.offloaded = true;
				call_switchdev_notifiers(SWITCHDEV_FDB_OFFLOADED,
							 dev, &fdb.info, NULL);
			}
		} else if (dev) {
			xrdp_m3_bridge_fdb_notify_dev(ev->mac, ev->vid, dev,
						      true, true);
			atomic_inc(&g_arl_notify_add);
		}
	} else {
		if (ev->by_user)
			xrdp_m3_fdb_pin_del(ev->mac, ev->vid);
	}
	if (n <= 8 || (n % 1024) == 0)
		pr_info("xrdp_m3: bridge_fdb: add mac=%pM vid=%u vport=%u by_user=%d rc=%d n=%d\n",
			ev->mac, (unsigned)ev->vid, ev->vport,
			ev->by_user ? 1 : 0, rc, n);
}

static void xrdp_m3_fdb_event_workfn(struct work_struct *work)
{
	(void)work;
	rtnl_lock();
	for (;;) {
		struct xrdp_m3_fdb_ev ev;
		unsigned long flags;
		unsigned int idx;

		spin_lock_irqsave(&g_fdb_ev_lock, flags);
		if (!g_fdb_ev_cnt) {
			spin_unlock_irqrestore(&g_fdb_ev_lock, flags);
			break;
		}
		idx = g_fdb_ev_head;
		ev = g_fdb_ev[idx];
		g_fdb_ev_head = (g_fdb_ev_head + 1) % M3_FDB_EV_MAX;
		g_fdb_ev_cnt--;
		spin_unlock_irqrestore(&g_fdb_ev_lock, flags);
		xrdp_m3_bridge_fdb_apply(&ev);
	}
	rtnl_unlock();
}

static void xrdp_m3_fdb_notify_workfn(struct work_struct *work)
{
	(void)work;
	rtnl_lock();
	for (;;) {
		struct xrdp_m3_fdb_notify n;
		struct net_device *dev;
		unsigned long flags;
		unsigned int idx;

		spin_lock_irqsave(&g_fdb_notify_lock, flags);
		if (!g_fdb_notify_cnt) {
			spin_unlock_irqrestore(&g_fdb_notify_lock, flags);
			break;
		}
		idx = g_fdb_notify_head;
		n = g_fdb_notify[idx];
		g_fdb_notify_head = (g_fdb_notify_head + 1) % M3_FDB_NOTIFY_MAX;
		g_fdb_notify_cnt--;
		spin_unlock_irqrestore(&g_fdb_notify_lock, flags);
		dev = xrdp_m3_bridge_vport_dev(n.vport);
		if (!dev)
			continue;
		xrdp_m3_bridge_fdb_notify_dev(n.mac, n.vid, dev, n.add, n.add);
		if (n.add)
			atomic_inc(&g_arl_notify_add);
		else
			atomic_inc(&g_arl_notify_del);
	}
	rtnl_unlock();
}

static int xrdp_m3_bridge_netdev_event(struct notifier_block *nb,
				       unsigned long event, void *ptr)
{
	struct net_device *dev = netdev_notifier_info_to_dev(ptr);

	(void)nb;
	switch (event) {
	case NETDEV_REGISTER:
	case NETDEV_UNREGISTER:
	case NETDEV_CHANGE:
	case NETDEV_UP:
	case NETDEV_DOWN:
	case NETDEV_CHANGEUPPER:
	case NETDEV_CHANGEADDR:
		if (xrdp_m3_bridge_dev_to_vport(dev) >= 0 ||
		    (dev && netif_is_bridge_master(dev)))
			xrdp_m3_bridge_schedule_refresh();
		break;
	default:
		break;
	}
	return NOTIFY_DONE;
}

static int xrdp_m3_bridge_switchdev_event(struct notifier_block *nb,
					  unsigned long event, void *ptr)
{
	struct switchdev_notifier_fdb_info *fdb;
	struct net_device *dev;
	int vport;
	unsigned long flags;
	unsigned int idx;

	(void)nb;
	if (!g_bridge_sync_started || !g_bridge_wq)
		return NOTIFY_DONE;
	if (event != SWITCHDEV_FDB_ADD_TO_DEVICE &&
	    event != SWITCHDEV_FDB_DEL_TO_DEVICE)
		return NOTIFY_DONE;
	fdb = (struct switchdev_notifier_fdb_info *)ptr;
	if (!fdb || !fdb->addr || fdb->is_local)
		return NOTIFY_DONE;
	if (is_zero_ether_addr(fdb->addr) ||
	    is_multicast_ether_addr(fdb->addr))
		return NOTIFY_DONE;
	dev = fdb->info.dev;
	vport = xrdp_m3_bridge_dev_to_vport(dev);
	if (vport < 0)
		return NOTIFY_DONE;
	if (!xrdp_m3_arl_vport_bridged((u16)vport)) {
		atomic_inc(&g_fdb_skip_nonmember);
		return NOTIFY_DONE;
	}
	spin_lock_irqsave(&g_fdb_ev_lock, flags);
	if (g_fdb_ev_cnt >= M3_FDB_EV_MAX) {
		spin_unlock_irqrestore(&g_fdb_ev_lock, flags);
		atomic_inc(&g_fdb_ev_dropped);
		return NOTIFY_DONE;
	}
	idx = g_fdb_ev_tail;
	memcpy(g_fdb_ev[idx].mac, fdb->addr, 6);
	g_fdb_ev[idx].vid = fdb->vid;
	g_fdb_ev[idx].vport = (u8)vport;
	g_fdb_ev[idx].add = (event == SWITCHDEV_FDB_ADD_TO_DEVICE);
	g_fdb_ev[idx].by_user = fdb->added_by_user;
	g_fdb_ev_tail = (g_fdb_ev_tail + 1) % M3_FDB_EV_MAX;
	g_fdb_ev_cnt++;
	spin_unlock_irqrestore(&g_fdb_ev_lock, flags);
	queue_work(g_bridge_wq, &g_fdb_event_work);
	return NOTIFY_DONE;
}

static void xrdp_m3_bridge_refresh_workfn(struct work_struct *work)
{
	struct net_device *devs[M3_BRIDGE_VPORTS];
	struct net_device *masters[M3_BRIDGE_VPORTS];
	u8 local[M3_LOCAL_MAC_MAX][6];
	u32 members = 0, iso[M3_BRIDGE_VPORTS];
	unsigned int local_n = 0, v, removed = 0;
	unsigned long flags;
	bool changed;

	(void)work;
	if (!xrdp_m3_arl_bridge_dynamic())
		return;
	rtnl_lock();
	memset(devs, 0, sizeof(devs));
	memset(masters, 0, sizeof(masters));
	memset(iso, 0, sizeof(iso));
	for (v = 0; v < M3_BRIDGE_VPORTS; v++) {
		struct net_device *dev = xrdp_m3_bridge_vport_dev((u8)v);

		devs[v] = dev;
		if (!dev)
			continue;
		masters[v] = netdev_master_upper_dev_get(dev);
		if (masters[v] && netif_is_bridge_master(masters[v]))
			members |= (1u << v);
	}
	if (bridge_lan_only)
		members &= ~(1u << M3_WAN_VPORT);
	for (v = 0; v < M3_BRIDGE_VPORTS; v++) {
		if (!(members & (1u << v)))
			continue;
		iso[v] = (members & ~(1u << v)) & bridge_iso_map;
		if (local_n < M3_LOCAL_MAC_MAX) {
			ether_addr_copy(local[local_n], devs[v]->dev_addr);
			local_n++;
		}
		if (masters[v] && netif_is_bridge_master(masters[v]) &&
		    local_n < M3_LOCAL_MAC_MAX) {
			ether_addr_copy(local[local_n], masters[v]->dev_addr);
			local_n++;
		}
	}

	mutex_lock(&g_arl_mtx);
	changed = (members != g_bridge_members);
	for (v = 0; v < M3_BRIDGE_VPORTS; v++) {
		if (g_bridge_iso[v] != iso[v])
			changed = true;
	}
	WRITE_ONCE(g_bridge_members, members);
	memcpy(g_bridge_iso, iso, sizeof(g_bridge_iso));
	spin_lock_irqsave(&g_local_mac_lock, flags);
	memset(g_local_macs, 0, sizeof(g_local_macs));
	g_local_mac_cnt = local_n;
	for (v = 0; v < local_n && v < M3_LOCAL_MAC_MAX; v++)
		memcpy(g_local_macs[v], local[v], 6);
	spin_unlock_irqrestore(&g_local_mac_lock, flags);

	for (v = 0; v < M3_BRIDGE_VPORTS; v++) {
		bool has_dev = devs[v] != NULL;
		int rc;

		if (!has_dev)
			continue;
		if (v == 0 && (!sfp_dp || !sfp_bridge_hash))
			continue;
		rc = rdd_ag_processing_vport_cfg_table_egress_isolation_map_set(
			(u8)v, g_bridge_iso[v]);
		if (rc)
			pr_err("xrdp_m3: bridge sync: vport%u egress map=%#x set failed rc=%d\n",
			       v, g_bridge_iso[v], rc);
		if (bridge_hash && g_rx_flow_context_ptr && changed) {
			rc = xrdp_m3_add_vport_bridge_hash(v, g_bridge_iso[v]);
			if (!rc)
				g_bridge_hash_ready[v] = true;
		}
	}
	if (changed)
		xrdp_m3_arl_remove_vport_entries(members, &removed);
	mutex_unlock(&g_arl_mtx);
	if (changed || removed) {
		atomic_inc(&g_bridge_updates);
		pr_info("xrdp_m3: bridge sync: members=%#x iso=%#x/%#x/%#x/%#x/%#x/%#x local_macs=%u updates=%d cleared=%d\n",
			members, iso[0], iso[1], iso[2], iso[3], iso[4], iso[5],
			local_n, atomic_read(&g_bridge_updates),
			atomic_read(&g_bridge_cleared));
	}
	rtnl_unlock();
}

static struct notifier_block xrdp_m3_bridge_netdev_nb = {
	.notifier_call = xrdp_m3_bridge_netdev_event,
};
static struct notifier_block xrdp_m3_bridge_switchdev_nb = {
	.notifier_call = xrdp_m3_bridge_switchdev_event,
};

static void xrdp_m3_bridge_sync_start(void)
{
	unsigned int v;
	bool need_refresh = false;

	if (!xrdp_m3_arl_bridge_dynamic())
		return;
	if (g_bridge_sync_started)
		return;
	INIT_WORK(&g_bridge_refresh_work, xrdp_m3_bridge_refresh_workfn);
	INIT_WORK(&g_fdb_event_work, xrdp_m3_fdb_event_workfn);
	INIT_WORK(&g_fdb_notify_work, xrdp_m3_fdb_notify_workfn);
	g_bridge_wq = alloc_ordered_workqueue("xrdp_m3_bridge", WQ_MEM_RECLAIM);
	if (!g_bridge_wq) {
		pr_err("xrdp_m3: bridge sync: workqueue alloc failed\n");
		return;
	}
	g_bridge_sync_started = true;
	if (arl_bridge_sync) {
		int rc = register_netdevice_notifier(&xrdp_m3_bridge_netdev_nb);

		if (rc)
			pr_err("xrdp_m3: bridge sync: netdev notifier register rc=%d\n",
			       rc);
		else
			g_bridge_netdev_nb_reg = true;
		need_refresh = true;
	}
	if (arl_fdb_sync) {
		int rc = register_switchdev_notifier(
			&xrdp_m3_bridge_switchdev_nb);

		if (rc)
			pr_err("xrdp_m3: bridge sync: switchdev notifier register rc=%d\n",
			       rc);
		else
			g_bridge_switchdev_nb_reg = true;
	}
	for (v = 0; v < M3_BRIDGE_VPORTS; v++)
		g_bridge_hash_ready[v] = false;
	pr_info("xrdp_m3: bridge sync: start bridge_sync=%d lan_only=%d fdb_sync=%d netdev_nb=%d switchdev_nb=%d\n",
		arl_bridge_sync ? 1 : 0, bridge_lan_only ? 1 : 0,
		arl_fdb_sync ? 1 : 0,
		g_bridge_netdev_nb_reg ? 1 : 0,
		g_bridge_switchdev_nb_reg ? 1 : 0);
	if (need_refresh)
		xrdp_m3_bridge_schedule_refresh();
}

static void xrdp_m3_bridge_sync_stop(void)
{
	if (!g_bridge_sync_started && !g_bridge_wq)
		return;
	if (g_bridge_switchdev_nb_reg) {
		unregister_switchdev_notifier(&xrdp_m3_bridge_switchdev_nb);
		g_bridge_switchdev_nb_reg = false;
	}
	if (g_bridge_netdev_nb_reg) {
		unregister_netdevice_notifier(&xrdp_m3_bridge_netdev_nb);
		g_bridge_netdev_nb_reg = false;
	}
	g_bridge_sync_started = false;
	if (g_bridge_wq) {
		cancel_work_sync(&g_bridge_refresh_work);
		cancel_work_sync(&g_fdb_event_work);
		cancel_work_sync(&g_fdb_notify_work);
		destroy_workqueue(g_bridge_wq);
		g_bridge_wq = NULL;
	}
}



/* ---- task-43: ARL enumeration / sa_flush_all / diag ---- */
struct xrdp_m3_arl_entry {
	bool valid;
	u16 rel_idx;
	u16 abs_idx;
	u8 cfg, skp;
	u8 ext[3];
	u8 mac[6];
	u16 vid;
	u64 key64;
	int low_rc, key_rc, ctx_rc;
};

static int xrdp_m3_arl_geom(unsigned int *tbl_size, unsigned int *base)
{
	if (g_hash_cfg.tbl_num > 1) {
		*tbl_size = GET_TBL_SIZE(g_hash_cfg.tbl_cfg[1].tbl_size);
		*base = g_hash_cfg.tbl_cfg[1].hash_base_addr;
		return 1;
	}
	*tbl_size = GET_TBL_SIZE(ctx.dpi.arl_table_size);
	*base = GET_TBL_SIZE(ctx.dpi.iptv_table_size);
	return 0;
}

static int xrdp_m3_arl_read(unsigned int rel_idx, unsigned int base,
			    struct xrdp_m3_arl_entry *e)
{
	u16 abs_idx = (u16)((((base + (rel_idx >> 2))) << 2) | (rel_idx & 3));
	u16 k11 = 0, k27 = 0, mac_1_2;
	u32 k59 = 0, raw = 0, mac_3_6;
	bdmf_boolean skp = 0;
	u8 cfg = 0;
	u64 key64;

	memset(e, 0, sizeof(*e));
	e->rel_idx = (u16)rel_idx;
	e->abs_idx = abs_idx;
	e->low_rc = ag_drv_hash_ram_eng_low_get(abs_idx, &skp, &cfg, &k11, &k27);
	e->skp = (u8)skp;
	e->cfg = cfg;
	if (e->low_rc) {
		e->valid = false;
		return e->low_rc;
	}
	if (!cfg || skp) {
		e->valid = false;
		return 0;
	}
	e->key_rc = ag_drv_hash_ram_eng_high_get(abs_idx, &k59);
	if (e->key_rc)
		return e->key_rc;
	key64 = CONSTRUCT_KEY(k59, k27, k11) & 0x0fffffffffffffffULL;
	e->key64 = key64;
	mac_1_2 = (u16)((key64 >> 32) & 0xffff);
	mac_3_6 = (u32)(key64 & 0xffffffffULL);
	e->mac[0] = (u8)(mac_1_2 >> 8);
	e->mac[1] = (u8)(mac_1_2 & 0xff);
	e->mac[2] = (u8)(mac_3_6 >> 24);
	e->mac[3] = (u8)(mac_3_6 >> 16);
	e->mac[4] = (u8)(mac_3_6 >> 8);
	e->mac[5] = (u8)(mac_3_6 & 0xff);
	e->vid = (u16)(((key64 >> 48) & 0xff) |
		       (((key64 >> 56) & 0xf) << 8));
	if ((rel_idx & 1) == 0)
		e->ctx_rc = ag_drv_hash_context_ram_context_47_24_get(
			(u16)(rel_idx / 2), &raw);
	else
		e->ctx_rc = ag_drv_hash_context_ram_context_23_0_get(
			(u16)((rel_idx - 1) / 2), &raw);
	if (!e->ctx_rc) {
		e->ext[0] = (u8)(raw & 0xff);
		e->ext[1] = (u8)((raw >> 8) & 0xff);
		e->ext[2] = (u8)((raw >> 16) & 0xff);
	}
	e->valid = true;
	return 0;
}

static void xrdp_m3_arl_remove_vport_entries(u32 members, unsigned int *removed)
{
	unsigned int tbl_size = 0, base = 0, n, i;
	struct xrdp_m3_arl_entry e;

	xrdp_m3_arl_geom(&tbl_size, &base);
	n = tbl_size * HASH_NUM_OF_EFFECTIVE_ENGINES;
	for (i = 0; i < n; i++) {
		u8 vport;

		if (xrdp_m3_arl_read(i, base, &e) || !e.valid)
			continue;
		vport = (u8)(e.ext[2] & 0x3f);
		if (vport >= M3_BRIDGE_VPORTS ||
		    (members & (1u << vport)))
			continue;
		if (xrdp_m3_arl_param_pinned(e.mac, e.vid)) {
			atomic_inc(&g_arl_learn_skip_unbridged);
			continue;
		}
		if (!drv_hash_rule_remove_index(HASH_TABLE_ARL, e.rel_idx)) {
			xrdp_m3_arl_track_del(e.mac, e.vid);
			xrdp_m3_fdb_pin_del(e.mac, e.vid);
			atomic_inc(&g_bridge_cleared);
			(*removed)++;
			if (*removed <= 8)
				pr_info("xrdp_m3: bridge sync: clear unbridged mac=%pM vid=%u vport=%u idx=%u\n",
					e.mac, (unsigned)e.vid,
					(unsigned)vport, (unsigned)e.rel_idx);
			xrdp_m3_fdb_queue_notify(e.mac, e.vid, vport, false);
		}
	}
}

/* p203 M1: a key is pinned when produced by arl_add_mac, arl_add_extra[] or
 * arl_mcast_fwd. Learning/aging must never modify or remove pinned keys. */
static bool xrdp_m3_arl_is_pinned(const u8 mac[6], u16 vid)
{
	if (xrdp_m3_arl_param_pinned(mac, vid))
		return true;
	return xrdp_m3_fdb_pin_lookup(mac, vid) >= 0;
}

static unsigned int xrdp_m3_arl_static_count(void)
{
	u8 seen_mac[20][6];
	u16 seen_vid[20];
	unsigned int seen_n = 0, i, j;

	for (i = 0; i < M3_ARL_EXTRA_MAX + 4; i++) {
		const u8 *mac;
		u16 vid;

		if (i == 0) {
			if (!g_arl_add_mac_valid)
				continue;
			mac = g_arl_add_mac;
			vid = (u16)(arl_add_vid & 0x0fff);
		} else if (i <= g_arl_extra_cnt) {
			mac = g_arl_extra[i - 1].mac;
			vid = g_arl_extra[i - 1].vid;
		} else {
			unsigned int mi = i - g_arl_extra_cnt - 1;

			if (!arl_mcast_fwd ||
			    mi >= ARRAY_SIZE(g_arl_mcast_macs))
				continue;
			mac = g_arl_mcast_macs[mi];
			vid = (u16)(arl_add_vid & 0x0fff);
		}
		for (j = 0; j < seen_n; j++) {
			if (seen_vid[j] == vid &&
			    !memcmp(seen_mac[j], mac, 6))
				break;
		}
		if (j < seen_n)
			continue;
		if (seen_n < ARRAY_SIZE(seen_mac)) {
			memcpy(seen_mac[seen_n], mac, 6);
			seen_vid[seen_n] = vid;
			seen_n++;
		}
	}
	return seen_n;
}

static void xrdp_m3_diag_arl(void)
{
	unsigned int tbl_size = 0, base = 0, n, i, valid = 0;
	int cfg_ok = xrdp_m3_arl_geom(&tbl_size, &base);
	struct xrdp_m3_arl_entry e;

	n = tbl_size * HASH_NUM_OF_EFFECTIVE_ENGINES;
	pr_info("xrdp-m3: DIAG ARL geom source=%s g_hash_cfg_tbl_num=%u tbl_size=%u base_per_engine=%u entries=%u table_id=%u\n",
		cfg_ok ? "g_hash_cfg" : "dpi_fallback", g_hash_cfg.tbl_num,
		tbl_size, base, n, (unsigned)HASH_TABLE_ARL);
	mutex_lock(&g_arl_mtx);
	for (i = 0; i < n; i++) {
		u8 da_fwd, da_no_fwd, vport, sa_act;
		bdmf_boolean aging = 0;
		int age_rc;

		if (xrdp_m3_arl_read(i, base, &e) || !e.valid ||
		    e.key_rc || e.ctx_rc)
			continue;
		valid++;
		age_rc = (int)drv_hash_get_aging(HASH_TABLE_ARL,
						 e.rel_idx, &aging);
		da_fwd = (e.ext[1] >> 7) & 1;
		da_no_fwd = e.ext[1] & 0xf;
		vport = e.ext[2] & 0x3f;
		sa_act = (e.ext[2] >> 6) & 3;
		pr_info("xrdp-m3: DIAG ARL[%u] idx=%u abs=%u cfg=%u skp=%u key64=%016llx mac=%pM vid=%u ext=%02x/%02x/%02x lan_vid8=%u da_fwd=%u da_no_fwd=%u vport=%u sa_act=%u rc=%d/%d/%d aging=%u age_rc=%d\n",
			valid - 1, e.rel_idx, e.abs_idx, e.cfg, e.skp,
			(unsigned long long)e.key64, e.mac, e.vid,
			e.ext[0], e.ext[1], e.ext[2], e.ext[0],
			da_fwd, da_no_fwd, vport, sa_act,
			e.low_rc, e.key_rc, e.ctx_rc,
			aging ? 1U : 0U, age_rc);
	}
	mutex_unlock(&g_arl_mtx);
	pr_info("xrdp-m3: DIAG ARL summary valid=%u/%u geom_source=%s\n",
		valid, n, cfg_ok ? "g_hash_cfg" : "dpi_fallback");
	pr_info("xrdp-m3: DIAG ARL cfg arl_add_mac=%s arl_add_vid=%d arl_add_vport=%d arl_add_sa_action=%d arl_add_da_action=%d arl_learn=%d tracked=%u learn(learned=%d fail=%d skip=%d) extra=%u mcast_fwd=%d keep=%u keep_max=%u add_fail=%d del_err=%d static_n=%u learn(moved=%d) static_kept=%d arl_age_sec=%d age(ticks=%d kept=%d removed=%d errors=%d) c1(bridge_iso_map=%#x bridge_sync=%d lan_only=%d fdb_sync=%d members=%#x iso=%#x/%#x/%#x/%#x/%#x/%#x updates=%d cleared=%d fdb_pins=%d pin_skip=%d ev=%d/%d/%d notify=%d/%d/%d skip_local=%d skip_unbridged=%d fdb_skip_nonmember=%d) rx(mc=%d bc=%d unk_da=%d unk_sa=%d flow=%d)\n",
		(g_arl_add_mac_valid && arl_add_mac) ? arl_add_mac : "",
		arl_add_vid, arl_add_vport, arl_add_sa_action,
		arl_add_da_action, arl_learn, g_arl_track_n,
		atomic_read(&g_arl_learned),
		atomic_read(&g_arl_learn_fail),
		atomic_read(&g_arl_learn_skip),
		g_arl_extra_cnt, arl_mcast_fwd ? 1 : 0,
		g_arl_track_n, (unsigned int)M3_ARL_TRACK_MAX,
		atomic_read(&g_arl_add_fail), atomic_read(&g_arl_del_err),
		xrdp_m3_arl_static_count(),
		atomic_read(&g_arl_moved),
		atomic_read(&g_arl_static_kept),
		arl_age_sec,
		atomic_read(&g_arl_age_ticks),
		atomic_read(&g_arl_age_kept),
		atomic_read(&g_arl_age_removed),
		atomic_read(&g_arl_age_errors),
		bridge_iso_map, arl_bridge_sync ? 1 : 0,
		bridge_lan_only ? 1 : 0, arl_fdb_sync ? 1 : 0,
		READ_ONCE(g_bridge_members),
		READ_ONCE(g_bridge_iso[0]), READ_ONCE(g_bridge_iso[1]),
		READ_ONCE(g_bridge_iso[2]), READ_ONCE(g_bridge_iso[3]),
		READ_ONCE(g_bridge_iso[4]), READ_ONCE(g_bridge_iso[5]),
		atomic_read(&g_bridge_updates), atomic_read(&g_bridge_cleared),
		atomic_read(&g_fdb_pin_active), atomic_read(&g_fdb_pin_skipped),
		atomic_read(&g_fdb_ev_add), atomic_read(&g_fdb_ev_del),
		atomic_read(&g_fdb_ev_dropped),
		atomic_read(&g_arl_notify_add), atomic_read(&g_arl_notify_del),
		atomic_read(&g_arl_notify_dropped),
		atomic_read(&g_arl_learn_skip_local),
		atomic_read(&g_arl_learn_skip_unbridged),
		atomic_read(&g_fdb_skip_nonmember),
		atomic_read(&xrdp_m3_reason_cnt[3]),
		atomic_read(&xrdp_m3_reason_cnt[4]),
		atomic_read(&xrdp_m3_reason_cnt[17]),
		atomic_read(&xrdp_m3_reason_cnt[16]),
		atomic_read(&xrdp_m3_reason_cnt[2]));
}

static int xrdp_m3_arl_format(char *buf, size_t size)
{
	unsigned int tbl_size = 0, base = 0, n, i, valid = 0, shown = 0;
	int cfg_ok, off = 0;
	struct xrdp_m3_arl_entry e;

	mutex_lock(&g_arl_mtx);
	cfg_ok = xrdp_m3_arl_geom(&tbl_size, &base);
	n = tbl_size * HASH_NUM_OF_EFFECTIVE_ENGINES;
	off += scnprintf(buf + off, size - off,
		"xrdp-m3: ARL dump cfg: arl_add_mac=%s arl_add_vid=%d arl_add_vport=%d arl_add_sa_action=%d arl_add_da_action=%d arl_learn=%d tracked=%u learn(learned=%d fail=%d skip=%d moved=%d) extra=%u mcast_fwd=%d keep=%u/%u add_fail=%d del_err=%d static_n=%u static_kept=%d arl_age_sec=%d age(ticks=%d kept=%d removed=%d errors=%d) geom_source=%s g_hash_cfg_tbl_num=%u tbl_size=%u base=%u entries=%u table_id=%u c1(bridge_iso_map=%#x bridge_sync=%d lan_only=%d fdb_sync=%d members=%#x iso=%#x/%#x/%#x/%#x/%#x/%#x updates=%d cleared=%d fdb_pins=%d pin_skip=%d ev=%d/%d/%d notify=%d/%d/%d skip_local=%d skip_unbridged=%d fdb_skip_nonmember=%d) rx(mc=%d bc=%d unk_da=%d unk_sa=%d flow=%d)\n",
		(g_arl_add_mac_valid && arl_add_mac) ? arl_add_mac : "",
		arl_add_vid, arl_add_vport, arl_add_sa_action,
		arl_add_da_action, arl_learn, g_arl_track_n,
		atomic_read(&g_arl_learned),
		atomic_read(&g_arl_learn_fail),
		atomic_read(&g_arl_learn_skip),
		atomic_read(&g_arl_moved),
		g_arl_extra_cnt, arl_mcast_fwd ? 1 : 0,
		g_arl_track_n, (unsigned int)M3_ARL_TRACK_MAX,
		atomic_read(&g_arl_add_fail), atomic_read(&g_arl_del_err),
		xrdp_m3_arl_static_count(),
		atomic_read(&g_arl_static_kept),
		arl_age_sec,
		atomic_read(&g_arl_age_ticks),
		atomic_read(&g_arl_age_kept),
		atomic_read(&g_arl_age_removed),
		atomic_read(&g_arl_age_errors),
		cfg_ok ? "g_hash_cfg" : "dpi_fallback",
		g_hash_cfg.tbl_num, tbl_size, base, n,
		(unsigned)HASH_TABLE_ARL,
		bridge_iso_map, arl_bridge_sync ? 1 : 0,
		bridge_lan_only ? 1 : 0, arl_fdb_sync ? 1 : 0,
		READ_ONCE(g_bridge_members),
		READ_ONCE(g_bridge_iso[0]), READ_ONCE(g_bridge_iso[1]),
		READ_ONCE(g_bridge_iso[2]), READ_ONCE(g_bridge_iso[3]),
		READ_ONCE(g_bridge_iso[4]), READ_ONCE(g_bridge_iso[5]),
		atomic_read(&g_bridge_updates), atomic_read(&g_bridge_cleared),
		atomic_read(&g_fdb_pin_active), atomic_read(&g_fdb_pin_skipped),
		atomic_read(&g_fdb_ev_add), atomic_read(&g_fdb_ev_del),
		atomic_read(&g_fdb_ev_dropped),
		atomic_read(&g_arl_notify_add), atomic_read(&g_arl_notify_del),
		atomic_read(&g_arl_notify_dropped),
		atomic_read(&g_arl_learn_skip_local),
		atomic_read(&g_arl_learn_skip_unbridged),
		atomic_read(&g_fdb_skip_nonmember),
		atomic_read(&xrdp_m3_reason_cnt[3]),
		atomic_read(&xrdp_m3_reason_cnt[4]),
		atomic_read(&xrdp_m3_reason_cnt[17]),
		atomic_read(&xrdp_m3_reason_cnt[16]),
		atomic_read(&xrdp_m3_reason_cnt[2]));
	for (i = 0; i < n; i++) {
		u8 da_fwd, vport, sa_act;
		bdmf_boolean aging = 0;
		int age_rc;

		if (xrdp_m3_arl_read(i, base, &e) || !e.valid ||
		    e.key_rc || e.ctx_rc)
			continue;
		valid++;
		if (shown >= 64)
			continue;
		age_rc = (int)drv_hash_get_aging(HASH_TABLE_ARL,
						 e.rel_idx, &aging);
		da_fwd = (e.ext[1] >> 7) & 1;
		vport = e.ext[2] & 0x3f;
		sa_act = (e.ext[2] >> 6) & 3;
		off += scnprintf(buf + off, size - off,
			"xrdp-m3: ARL[%u] rel=%u abs=%u mac=%pM vid=%u ext=%02x/%02x/%02x da_fwd=%u vport=%u sa_act=%u aging=%u age_rc=%d static=%u\n",
			shown, e.rel_idx, e.abs_idx, e.mac, e.vid,
			e.ext[0], e.ext[1], e.ext[2], da_fwd, vport,
			sa_act, aging ? 1U : 0U, age_rc,
			xrdp_m3_arl_is_pinned(e.mac, e.vid) ? 1U : 0U);
		shown++;
	}
	off += scnprintf(buf + off, size - off,
		"xrdp-m3: ARL dump summary: valid=%u/%u shown=%u (max 64)\n",
		valid, n, shown);
	mutex_unlock(&g_arl_mtx);
	return off;
}

static void xrdp_m3_sa_flush_all_once(void)
{
	unsigned int tbl_size = 0, base = 0, n, i;
	unsigned int scanned = 0, removed = 0, errs = 0;
	int tick = atomic_inc_return(&g_sa_all_ticks);
	struct xrdp_m3_arl_entry e;

	mutex_lock(&g_arl_mtx);
	xrdp_m3_arl_geom(&tbl_size, &base);
	n = tbl_size * HASH_NUM_OF_EFFECTIVE_ENGINES;
	for (i = 0; i < n; i++) {
		bdmf_error_t rrc;

		if (xrdp_m3_arl_read(i, base, &e) || !e.valid)
			continue;
		scanned++;
		atomic_inc(&g_sa_all_scanned);
		rrc = drv_hash_rule_remove_index(HASH_TABLE_ARL, (u16)i);
		if (rrc) {
			errs++;
			atomic_inc(&g_sa_all_errors);
			if (tick == 1 || errs <= 4 || (errs % 64) == 0)
				pr_err("xrdp_m3: sa_flush_all: tick=%d remove idx=%u mac=%pM vid=%u rc=%d errors=%u\n",
				       tick, i, e.mac, e.vid, (int)rrc, errs);
			continue;
		}
		removed++;
		xrdp_m3_arl_track_del(e.mac, e.vid);
		xrdp_m3_fdb_queue_notify(e.mac, e.vid,
					 (u8)(e.ext[2] & 0x3f), false);
		atomic_inc(&g_sa_all_removed);
		if (tick == 1 || removed <= 8 || (removed % 64) == 0)
			pr_info("xrdp_m3: sa_flush_all: tick=%d removed idx=%u mac=%pM vid=%u ext=%02x/%02x/%02x total_removed=%d\n",
				tick, i, e.mac, e.vid, e.ext[0], e.ext[1],
				e.ext[2], atomic_read(&g_sa_all_removed));
	}
	if (tick == 1 || scanned || removed || errs || (tick % 64) == 0)
		pr_info("xrdp_m3: sa_flush_all: tick=%d scanned=%u removed=%u errors=%u tbl=%u base=%u n=%u totals(scanned=%d removed=%d errors=%d)\n",
			tick, scanned, removed, errs, tbl_size, base, n,
			atomic_read(&g_sa_all_scanned),
			atomic_read(&g_sa_all_removed),
			atomic_read(&g_sa_all_errors));
	mutex_unlock(&g_arl_mtx);
}

/* DP3: build ARL ext_ctx[3] matching stock map_rdd_arl_data_to_ext_ctx() /
 * map_ext_ctx_to_rdd_arl_data():
 *   ext[0] = lan_vid[7:0]
 *   ext[1] = bit7 da_match_action_fwd | lan_vid[11:8] when da_action=FWD,
 *            else da_no_fwd_action in low nibble (TRAP=1, DROP=2)
 *   ext[2] = vport[5:0] | (sa_action << 6)
 */
static void xrdp_m3_arl_ext_build(u16 vid, u32 vport, u32 sa_action,
				  u32 da_action, u8 ext[3])
{
	ext[0] = (u8)(vid & 0xff);
	if (da_action == 0)
		ext[1] = (u8)(((vid >> 8) & 0x0f) | 0x80);
	else if (da_action == 1)
		ext[1] = 0x01;
	else
		ext[1] = 0x00;
	ext[2] = (u8)((vport & 0x3f) | ((sa_action & 0x3) << 6));
}

static void xrdp_m3_arl_track_add(const u8 mac[6], u16 vid)
{
	unsigned long flags;
	unsigned int i;
	bool full = false;

	spin_lock_irqsave(&g_arl_track_lock, flags);
	for (i = 0; i < g_arl_track_n; i++) {
		if (g_arl_track[i].vid == vid &&
		    !memcmp(g_arl_track[i].mac, mac, 6)) {
			spin_unlock_irqrestore(&g_arl_track_lock, flags);
			return;
		}
	}
	if (g_arl_track_n < M3_ARL_TRACK_MAX) {
		memcpy(g_arl_track[g_arl_track_n].mac, mac, 6);
		g_arl_track[g_arl_track_n].vid = vid;
		g_arl_track_n++;
	} else if (!g_arl_track_full) {
		g_arl_track_full = true;
		full = true;
	}
	spin_unlock_irqrestore(&g_arl_track_lock, flags);
	if (full)
		pr_warn("xrdp_m3: ARL track table full (%u); exit will not remove newer entries\n",
			(unsigned int)M3_ARL_TRACK_MAX);
}

static void xrdp_m3_arl_track_del(const u8 mac[6], u16 vid)
{
	unsigned long flags;
	unsigned int i;

	spin_lock_irqsave(&g_arl_track_lock, flags);
	for (i = 0; i < g_arl_track_n; i++) {
		if (g_arl_track[i].vid == vid &&
		    !memcmp(g_arl_track[i].mac, mac, 6)) {
			if (i + 1 < g_arl_track_n)
				memmove(&g_arl_track[i], &g_arl_track[i + 1],
					(g_arl_track_n - i - 1) *
					sizeof(g_arl_track[0]));
			g_arl_track_n--;
			break;
		}
	}
	spin_unlock_irqrestore(&g_arl_track_lock, flags);
}

/* Caller must hold g_arl_mtx (p203 M1 serializes all ARL table writers). */
static int xrdp_m3_arl_write(const u8 mac[6], u16 vid, u32 vport,
			     u32 sa_action, u32 da_action, bool track,
			     bool log, const char *tag)
{
	RDD_BRIDGE_ARL_LKP_CMD_DTS key;
	hash_result_t res;
	u8 ext[3], rd[3] = {};
	u8 dummy_ictx[3] = {};
	bdmf_boolean skp = 0;
	u8 cfg = 0;
	bdmf_error_t rc;
	u16 idx = 0;
	bool added = false, modified = false, rd_ok = false;
	int ret = 0;

	vid &= 0x0fff;
	vport &= 0x3f;
	sa_action &= 0x3;
	da_action &= 0x3;
	xrdp_m3_arl_ext_build(vid, vport, sa_action, da_action, ext);
	memset(&key, 0, sizeof(key));
	key.mac_1_2 = (u16)(((u32)mac[0] << 8) | mac[1]);
	key.mac_3_6 = ((u32)mac[2] << 24) | ((u32)mac[3] << 16) |
		      ((u32)mac[4] << 8) | mac[5];
	key.vid = (u16)vid;
	memset(&res, 0, sizeof(res));
	rc = drv_hash_find(HASH_TABLE_ARL, (uint8_t *)&key, &res);
	if (rc) {
		ret = (int)rc;
		goto out;
	}
	if (res.match == HASH_MISS) {
		rc = drv_hash_rule_add(HASH_TABLE_ARL, (uint8_t *)&key, ext,
				       dummy_ictx);
		if (rc) {
			ret = (int)rc;
			goto out;
		}
		added = true;
		memset(&res, 0, sizeof(res));
		rc = drv_hash_find(HASH_TABLE_ARL, (uint8_t *)&key, &res);
		if (rc) {
			ret = (int)rc;
			goto out;
		}
		if (res.match == HASH_MISS) {
			ret = -ENOENT;
			goto out;
		}
		idx = res.match_index;
	} else {
		idx = res.match_index;
		rc = drv_hash_modify_context(HASH_TABLE_ARL, idx, ext,
					     dummy_ictx);
		if (rc) {
			ret = (int)rc;
			goto out;
		}
		modified = true;
	}
	rc = drv_hash_get_context(idx, HASH_TABLE_ARL, rd, dummy_ictx, &skp,
				  &cfg);
	if (rc) {
		ret = (int)rc;
		goto out;
	}
	if (!cfg || skp || memcmp(rd, ext, sizeof(ext))) {
		ret = -EIO;
		goto out;
	}
	rd_ok = true;
	if (added && track)
		xrdp_m3_arl_track_add(mac, (u16)vid);
out:
	if (log)
		pr_info("xrdp_m3: ARL add: tag=%s mac=%pM vid=%u vport=%u sa_act=%u da_act=%u op=%s rc=%d match=%d idx=%u ext=%*phN rd=%*phN rd_ok=%d\n",
			tag, mac, (unsigned)vid, (unsigned)vport,
			(unsigned)sa_action, (unsigned)da_action,
			added ? "add" : (modified ? "modify" : "none"),
			ret, (int)res.match, (unsigned)idx,
			3, ext, 3, rd, rd_ok ? 1 : 0);
	return ret;
}

static int xrdp_m3_arl_parse_dec(const char *s, size_t len, u32 max, u32 *out)
{
	u32 v = 0;
	size_t i;

	if (!len || len > 9)
		return -EINVAL;
	for (i = 0; i < len; i++) {
		char c = s[i];

		if (c < '0' || c > '9')
			return -EINVAL;
		v = v * 10 + (u32)(c - '0');
		if (v > max)
			return -EINVAL;
	}
	*out = v;
	return 0;
}

static int xrdp_m3_arl_parse_mac_tok(const char *s, size_t len, u8 mac[6])
{
	size_t i;
	int b;

	if (len != 17)
		return -EINVAL;
	for (i = 0; i < 17; i++) {
		if ((i % 3) == 2) {
			if (s[i] != ':')
				return -EINVAL;
		} else if (!((s[i] >= '0' && s[i] <= '9') ||
			     (s[i] >= 'a' && s[i] <= 'f') ||
			     (s[i] >= 'A' && s[i] <= 'F'))) {
			return -EINVAL;
		}
	}
	for (b = 0; b < 6; b++) {
		unsigned int hi, lo;
		char c;

		c = s[b * 3];
		hi = (c <= '9') ? (unsigned int)(c - '0') :
		     (unsigned int)((c | 0x20) - 'a' + 10);
		c = s[b * 3 + 1];
		lo = (c <= '9') ? (unsigned int)(c - '0') :
		     (unsigned int)((c | 0x20) - 'a' + 10);
		mac[b] = (u8)((hi << 4) | lo);
	}
	return 0;
}

static void xrdp_m3_arl_csv_summary(const char *s, char *out, size_t outlen)
{
	size_t n = s ? strlen(s) : 0;

	if (!n)
		scnprintf(out, outlen, "-");
	else if (n < outlen)
		scnprintf(out, outlen, "%s", s);
	else
		scnprintf(out, outlen, "<%zuB>", n);
}

static int xrdp_m3_arl_parse_extra(const char *csv)
{
	const char *p = csv;
	unsigned int n = 0;

	g_arl_extra_cnt = 0;
	if (!csv || !csv[0])
		return 0;
	for (;;) {
		const char *end = strchr(p, ';');
		size_t tlen, rlen;
		const char *f[4];
		size_t fl[4];
		const char *q;
		unsigned int nf = 0;
		struct xrdp_m3_arl_static_req *e;
		u8 mac[6];
		u32 v;

		if (!end)
			end = p + strlen(p);
		tlen = (size_t)(end - p);
		if (!tlen) {
			pr_err("xrdp_m3: invalid arl_add_extra='%s': empty entry #%u\n",
			       csv, n + 1);
			return -EINVAL;
		}
		/*
		 * MAC itself contains ':' characters, so always take exactly
		 * the leading 17 characters as the MAC and only split the
		 * remainder after the separator ':' into optional fields.
		 */
		if (tlen < 17 || xrdp_m3_arl_parse_mac_tok(p, 17, mac)) {
			pr_err("xrdp_m3: invalid arl_add_extra entry #%u: bad mac (expect xx:xx:xx:xx:xx:xx[:vid[:vport[:sa[:da]]]])\n",
			       n + 1);
			return -EINVAL;
		}
		if (tlen > 17 && p[17] != ':') {
			pr_err("xrdp_m3: invalid arl_add_extra entry #%u: bad separator after MAC (expect ':')\n",
			       n + 1);
			return -EINVAL;
		}
		if (tlen > 17) {
			q = p + 18;
			rlen = tlen - 18;
			for (;;) {
				const char *col = memchr(q, ':', rlen);
				size_t l = col ? (size_t)(col - q) : rlen;

				if (nf >= ARRAY_SIZE(f)) {
					pr_err("xrdp_m3: invalid arl_add_extra entry #%u: too many fields (max 4 optional fields after mac)\n",
					       n + 1);
					return -EINVAL;
				}
				f[nf] = q;
				fl[nf] = l;
				nf++;
				if (!col)
					break;
				q = col + 1;
				rlen -= l + 1;
			}
		}
		if (n >= M3_ARL_EXTRA_MAX) {
			pr_err("xrdp_m3: invalid arl_add_extra: too many entries (max %u)\n",
			       (unsigned int)M3_ARL_EXTRA_MAX);
			return -EINVAL;
		}
		e = &g_arl_extra[n];
		memset(e, 0, sizeof(*e));
		memcpy(e->mac, mac, 6);
		e->vid = (u16)arl_add_vid;
		e->vport = (u8)arl_add_vport;
		e->sa_action = (u8)arl_add_sa_action;
		e->da_action = (u8)arl_add_da_action;
		if (nf >= 1) {
			if (xrdp_m3_arl_parse_dec(f[0], fl[0], 0x0fff, &v)) {
				pr_err("xrdp_m3: invalid arl_add_extra entry #%u: vid range 0..4095\n",
				       n + 1);
				return -EINVAL;
			}
			e->vid = (u16)v;
		}
		if (nf >= 2) {
			if (xrdp_m3_arl_parse_dec(f[1], fl[1], 63, &v)) {
				pr_err("xrdp_m3: invalid arl_add_extra entry #%u: vport range 0..63\n",
				       n + 1);
				return -EINVAL;
			}
			e->vport = (u8)v;
		}
		if (nf >= 3) {
			if (xrdp_m3_arl_parse_dec(f[2], fl[2], 2, &v)) {
				pr_err("xrdp_m3: invalid arl_add_extra entry #%u: sa_act 0=FWD,1=TRAP,2=DROP\n",
				       n + 1);
				return -EINVAL;
			}
			e->sa_action = (u8)v;
		}
		if (nf >= 4) {
			if (xrdp_m3_arl_parse_dec(f[3], fl[3], 2, &v)) {
				pr_err("xrdp_m3: invalid arl_add_extra entry #%u: da_act 0=FWD,1=TRAP,2=DROP\n",
				       n + 1);
				return -EINVAL;
			}
			e->da_action = (u8)v;
		}
		n++;
		if (!*end)
			break;
		p = end + 1;
		if (!*p) {
			pr_err("xrdp_m3: invalid arl_add_extra='%s': trailing ';'\n",
			       csv);
			return -EINVAL;
		}
	}
	g_arl_extra_cnt = n;
	return 0;
}

static int xrdp_m3_arl_parse_del(const char *csv)
{
	const char *p = csv;
	unsigned int n = 0;

	g_arl_del_cnt = 0;
	if (!csv || !csv[0])
		return 0;
	for (;;) {
		const char *end = strchr(p, ';');
		size_t tlen;
		u8 mac[6];
		u16 vid = (u16)arl_add_vid;
		u32 v;

		if (!end)
			end = p + strlen(p);
		tlen = (size_t)(end - p);
		if (!tlen) {
			pr_err("xrdp_m3: invalid arl_del_mac='%s': empty entry #%u\n",
			       csv, n + 1);
			return -EINVAL;
		}
		/* MAC is the fixed 17-char prefix; ':' only separates ':vid'. */
		if (tlen < 17 || xrdp_m3_arl_parse_mac_tok(p, 17, mac)) {
			pr_err("xrdp_m3: invalid arl_del_mac entry #%u: bad mac (expect xx:xx:xx:xx:xx:xx[:vid])\n",
			       n + 1);
			return -EINVAL;
		}
		if (tlen > 17 && p[17] != ':') {
			pr_err("xrdp_m3: invalid arl_del_mac entry #%u: bad separator after MAC (expect ':')\n",
			       n + 1);
			return -EINVAL;
		}
		if (tlen > 17) {
			const char *vp = p + 18;
			size_t vl = tlen - 18;

			if (memchr(vp, ':', vl)) {
				pr_err("xrdp_m3: invalid arl_del_mac entry #%u: too many fields (max 2)\n",
				       n + 1);
				return -EINVAL;
			}
			if (xrdp_m3_arl_parse_dec(vp, vl, 0x0fff, &v)) {
				pr_err("xrdp_m3: invalid arl_del_mac entry #%u: vid range 0..4095\n",
				       n + 1);
				return -EINVAL;
			}
			vid = (u16)v;
		}
		if (n >= M3_ARL_DEL_MAX) {
			pr_err("xrdp_m3: invalid arl_del_mac: too many entries (max %u)\n",
			       (unsigned int)M3_ARL_DEL_MAX);
			return -EINVAL;
		}
		memcpy(g_arl_del[n].mac, mac, 6);
		g_arl_del[n].vid = vid;
		n++;
		if (!*end)
			break;
		p = end + 1;
		if (!*p) {
			pr_err("xrdp_m3: invalid arl_del_mac='%s': trailing ';'\n",
			       csv);
			return -EINVAL;
		}
	}
	g_arl_del_cnt = n;
	return 0;
}

static int xrdp_m3_arl_parse_params(void)
{
	int ret;

	g_arl_add_mac_valid = false;
	g_arl_static_armed = false;
	g_arl_extra_cnt = 0;
	g_arl_del_cnt = 0;
	memset(g_arl_add_mac, 0, sizeof(g_arl_add_mac));
	memset(g_arl_extra, 0, sizeof(g_arl_extra));
	memset(g_arl_del, 0, sizeof(g_arl_del));
	atomic_set(&g_arl_add_fail, 0);
	atomic_set(&g_arl_del_err, 0);
	atomic_set(&g_arl_learned, 0);
	atomic_set(&g_arl_learn_fail, 0);
	atomic_set(&g_arl_learn_skip, 0);
	atomic_set(&g_arl_moved, 0);
	atomic_set(&g_arl_static_kept, 0);
	atomic_set(&g_arl_age_ticks, 0);
	atomic_set(&g_arl_age_kept, 0);
	atomic_set(&g_arl_age_removed, 0);
	atomic_set(&g_arl_age_errors, 0);
	if (arl_add_vid < 0 || arl_add_vid > 0x0fff) {
		pr_err("xrdp_m3: invalid arl_add_vid=%d (0..4095)\n",
		       arl_add_vid);
		return -EINVAL;
	}
	if (arl_add_vport < 0 || arl_add_vport > 63) {
		pr_err("xrdp_m3: invalid arl_add_vport=%d (0..63)\n",
		       arl_add_vport);
		return -EINVAL;
	}
	if (arl_add_sa_action < 0 || arl_add_sa_action > 2) {
		pr_err("xrdp_m3: invalid arl_add_sa_action=%d (0=FWD,1=TRAP,2=DROP)\n",
		       arl_add_sa_action);
		return -EINVAL;
	}
	if (arl_add_da_action < 0 || arl_add_da_action > 2) {
		pr_err("xrdp_m3: invalid arl_add_da_action=%d (0=FWD,1=TRAP,2=DROP)\n",
		       arl_add_da_action);
		return -EINVAL;
	}
	if (arl_learn != 0 && arl_learn != 1) {
		pr_err("xrdp_m3: invalid arl_learn=%d (0=off,1=on)\n",
		       arl_learn);
		return -EINVAL;
	}
	if (arl_mcast_fwd != 0 && arl_mcast_fwd != 1) {
		pr_err("xrdp_m3: invalid arl_mcast_fwd=%d (0=off,1=on)\n",
		       arl_mcast_fwd);
		return -EINVAL;
	}
	if (arl_age_sec < 0 || arl_age_sec > M3_ARL_AGE_MAX_SEC) {
		pr_err("xrdp_m3: invalid arl_age_sec=%d (0=off, 1..%u)\n",
		       arl_age_sec, (unsigned int)M3_ARL_AGE_MAX_SEC);
		return -EINVAL;
	}
	if (arl_add_mac && arl_add_mac[0]) {
		if (xrdp_m3_parse_mac(arl_add_mac, g_arl_add_mac)) {
			pr_err("xrdp_m3: invalid arl_add_mac='%s' (expected aa:bb:cc:dd:ee:ff)\n",
			       arl_add_mac);
			return -EINVAL;
		}
		g_arl_add_mac_valid = true;
	}
	ret = xrdp_m3_arl_parse_extra(arl_add_extra);
	if (ret)
		return ret;
	ret = xrdp_m3_arl_parse_del(arl_del_mac);
	if (ret)
		return ret;
	xrdp_m3_arl_csv_summary(arl_add_extra, g_arl_extra_summary,
				sizeof(g_arl_extra_summary));
	xrdp_m3_arl_csv_summary(arl_del_mac, g_arl_del_summary,
				sizeof(g_arl_del_summary));
	g_arl_static_armed = g_arl_add_mac_valid || g_arl_extra_cnt ||
			     (arl_mcast_fwd != 0) || g_arl_del_cnt;
	return 0;
}

static void xrdp_m3_arl_learn_rx(const rdpa_cpu_rx_info_t *info)
{
	const u8 *pkt;
	struct xrdp_m3_arl_learn_req *req;
	unsigned long flags;
	unsigned int i;
	u16 vid = 0, vport;
	u8 mac[6];
	bool queue;

	if (!arl_learn || xrdp_m3_arl_stop || !info || !info->data ||
	    info->data_offset > M3_ARL_PKTBUF_SIZE ||
	    info->size > M3_ARL_PKTBUF_SIZE - info->data_offset ||
	    info->size < 14)
		return;
	pkt = (const u8 *)info->data + info->data_offset;
	memcpy(mac, pkt + 6, 6);
	if ((mac[0] & 0x01) ||
	    (mac[0] | mac[1] | mac[2] | mac[3] | mac[4] | mac[5]) == 0) {
		atomic_inc(&g_arl_learn_skip);
		return;
	}
	if (info->size >= 18 && pkt[12] == 0x81 && pkt[13] == 0x00)
		vid = (u16)(((pkt[14] << 8) | pkt[15]) & 0x0fff);
	vport = (u16)(info->vport & 0x3f);
	if (vport >= M3_BRIDGE_VPORTS) {
		atomic_inc(&g_arl_learn_skip);
		return;
	}
	if (xrdp_m3_arl_is_local_mac(mac)) {
		atomic_inc(&g_arl_learn_skip_local);
		return;
	}
	if (!xrdp_m3_arl_vport_bridged(vport)) {
		atomic_inc(&g_arl_learn_skip_unbridged);
		return;
	}

	queue = false;
	spin_lock_irqsave(&g_arl_learn_lock, flags);
	for (i = 0; i < g_arl_learn_pend_cnt; i++) {
		unsigned int j = (g_arl_learn_head + i) %
				 M3_ARL_LEARN_PENDING_MAX;

		if (g_arl_learn_pending[j].vid == vid &&
		    !memcmp(g_arl_learn_pending[j].mac, mac, 6)) {
			/*
			 * p203 M1: coalesce by (mac, vid). If the station
			 * moved again before the worker ran, keep only the
			 * latest observed vport.
			 */
			if (g_arl_learn_pending[j].vport != vport)
				g_arl_learn_pending[j].vport = vport;
			spin_unlock_irqrestore(&g_arl_learn_lock, flags);
			return;
		}
	}
	if (g_arl_learn_pend_cnt >= M3_ARL_LEARN_PENDING_MAX) {
		spin_unlock_irqrestore(&g_arl_learn_lock, flags);
		atomic_inc(&g_arl_learn_skip);
		return;
	}
	req = &g_arl_learn_pending[g_arl_learn_tail];
	memcpy(req->mac, mac, 6);
	req->vid = vid;
	req->vport = vport;
	g_arl_learn_tail = (g_arl_learn_tail + 1) % M3_ARL_LEARN_PENDING_MAX;
	g_arl_learn_pend_cnt++;
	if (!g_arl_learn_work_queued) {
		g_arl_learn_work_queued = true;
		queue = true;
	}
	spin_unlock_irqrestore(&g_arl_learn_lock, flags);
	if (queue) {
		bool queued = false;

		if (!xrdp_m3_arl_stop && g_arl_learn_wq)
			queued = queue_work(g_arl_learn_wq,
					    &g_arl_learn_work);
		if (!queued) {
			spin_lock_irqsave(&g_arl_learn_lock, flags);
			g_arl_learn_work_queued = false;
			spin_unlock_irqrestore(&g_arl_learn_lock, flags);
		}
	}
}

static void xrdp_m3_arl_learn_workfn(struct work_struct *work)
{
	(void)work;
	while (!xrdp_m3_arl_stop) {
		struct xrdp_m3_arl_learn_req req;
		unsigned long flags;
		bool have = false;
		u16 vid, vport;
		u8 mac[6];

		spin_lock_irqsave(&g_arl_learn_lock, flags);
		if (g_arl_learn_pend_cnt) {
			req = g_arl_learn_pending[g_arl_learn_head];
			g_arl_learn_head = (g_arl_learn_head + 1) %
					   M3_ARL_LEARN_PENDING_MAX;
			g_arl_learn_pend_cnt--;
			have = true;
		} else {
			g_arl_learn_work_queued = false;
		}
		spin_unlock_irqrestore(&g_arl_learn_lock, flags);
		if (!have)
			break;
		memcpy(mac, req.mac, 6);
		vid = req.vid;
		vport = req.vport;
		mutex_lock(&g_arl_mtx);
		{
			RDD_BRIDGE_ARL_LKP_CMD_DTS key;
			hash_result_t res;
			bdmf_error_t frc;
			u8 dummy_ictx[3] = {};
			u8 ext[3], rd[3] = {};
			bdmf_boolean skp = 0;
			u8 cfg = 0;
			u16 idx, cur_vport;
			int rc;

			memset(&key, 0, sizeof(key));
			key.mac_1_2 = (u16)(((u32)mac[0] << 8) | mac[1]);
			key.mac_3_6 = ((u32)mac[2] << 24) |
				      ((u32)mac[3] << 16) |
				      ((u32)mac[4] << 8) | mac[5];
			key.vid = vid;
			memset(&res, 0, sizeof(res));
			frc = drv_hash_find(HASH_TABLE_ARL, (uint8_t *)&key,
					    &res);
			if (frc) {
				int n = atomic_inc_return(&g_arl_learn_fail);

				mutex_unlock(&g_arl_mtx);
				if (n == 1 ||
				    (n % M3_ARL_LEARN_LOG_EVERY) == 0)
					pr_err("xrdp_m3: arl_learn: find rc=%d mac=%pM vid=%u vport=%u fails=%d\n",
					       (int)frc, mac, vid, vport, n);
				continue;
			}
			if (res.match == HASH_MISS) {
				int est = atomic_read(&g_arl_learned) + 1;
				bool log = (est <= 8 ||
					    (est % M3_ARL_LEARN_LOG_EVERY) == 0);

				rc = xrdp_m3_arl_write(mac, vid, vport, 0, 0,
						       true, log, "learn");
				mutex_unlock(&g_arl_mtx);
				if (rc) {
					int n = atomic_inc_return(&g_arl_learn_fail);

					if (n == 1 ||
					    (n % M3_ARL_LEARN_LOG_EVERY) == 0)
						pr_err("xrdp_m3: arl_learn: add failed rc=%d mac=%pM vid=%u vport=%u fails=%d\n",
						       rc, mac, vid, vport, n);
					continue;
				}
				xrdp_m3_fdb_queue_notify(mac, vid, (u8)vport, true);
				{
					int n = atomic_inc_return(&g_arl_learned);

					if (n == 1 ||
					    (n % M3_ARL_LEARN_LOG_EVERY) == 0)
						pr_info("xrdp_m3: arl_learn: learned total=%d mac=%pM vid=%u vport=%u\n",
							n, mac, vid, vport);
				}
				continue;
			}
			idx = res.match_index;
			if (xrdp_m3_arl_is_pinned(mac, vid)) {
				int n = atomic_inc_return(&g_arl_static_kept);

				mutex_unlock(&g_arl_mtx);
				if (n == 1 ||
				    (n % M3_ARL_LEARN_LOG_EVERY) == 0)
					pr_info("xrdp_m3: arl_learn: pinned_kept static entry mac=%pM vid=%u want_vport=%u idx=%u static_kept=%d\n",
						mac, vid, vport, (unsigned)idx, n);
				continue;
			}
			frc = drv_hash_get_context(idx, HASH_TABLE_ARL, rd,
						   dummy_ictx, &skp, &cfg);
			if (frc || !cfg || skp) {
				int n = atomic_inc_return(&g_arl_learn_fail);

				mutex_unlock(&g_arl_mtx);
				if (n == 1 ||
				    (n % M3_ARL_LEARN_LOG_EVERY) == 0)
					pr_err("xrdp_m3: arl_learn: get_context failed rc=%d cfg=%u skp=%u mac=%pM vid=%u vport=%u fails=%d\n",
					       (int)frc, (unsigned)cfg,
					       (unsigned)skp, mac, vid, vport, n);
				continue;
			}
				cur_vport = (u16)(rd[2] & 0x3f);
				if (cur_vport == vport) {
					int n = atomic_inc_return(&g_arl_learn_skip);

					mutex_unlock(&g_arl_mtx);
					if (n == 1 ||
					    (n % M3_ARL_LEARN_SKIP_LOG_EVERY) == 0)
						pr_info("xrdp_m3: arl_learn: skip same_vport mac=%pM vid=%u vport=%u idx=%u skips=%d\n",
							mac, vid, vport, (unsigned)idx, n);
					continue;
				}
			/* Station move: update vport in existing entry, keep FWD. */
			xrdp_m3_arl_ext_build(vid, vport, 0, 0, ext);
			frc = drv_hash_modify_context(HASH_TABLE_ARL, idx, ext,
						      dummy_ictx);
			if (frc) {
				int n = atomic_inc_return(&g_arl_learn_fail);

				mutex_unlock(&g_arl_mtx);
				if (n == 1 ||
				    (n % M3_ARL_LEARN_LOG_EVERY) == 0)
					pr_err("xrdp_m3: arl_learn: move modify failed rc=%d mac=%pM vid=%u old_vport=%u new_vport=%u idx=%u fails=%d\n",
					       (int)frc, mac, vid, cur_vport,
					       vport, (unsigned)idx, n);
				continue;
			}
			memset(rd, 0, sizeof(rd));
			skp = 0;
			cfg = 0;
			frc = drv_hash_get_context(idx, HASH_TABLE_ARL, rd,
						   dummy_ictx, &skp, &cfg);
			if (frc || !cfg || skp ||
			    memcmp(rd, ext, sizeof(ext))) {
				int n = atomic_inc_return(&g_arl_learn_fail);

				mutex_unlock(&g_arl_mtx);
				if (n == 1 ||
				    (n % M3_ARL_LEARN_LOG_EVERY) == 0)
					pr_err("xrdp_m3: arl_learn: move verify failed rc=%d cfg=%u skp=%u rd=%*phN want=%*phN mac=%pM vid=%u old_vport=%u new_vport=%u idx=%u fails=%d\n",
					       (int)frc, (unsigned)cfg,
					       (unsigned)skp, 3, rd, 3, ext,
					       mac, vid, cur_vport, vport,
					       (unsigned)idx, n);
				continue;
			}
			{
				unsigned int tbl_size = 0, base = 0;
				u16 abs_idx;
				bdmf_error_t arc;

				xrdp_m3_arl_geom(&tbl_size, &base);
				abs_idx = (u16)((((base + (idx >> 2))) << 2) |
						(idx & 3));
				/* mod_src does not clear aging; reset it on move. */
				arc = ag_drv_hash_aging_ram_aging_set(abs_idx, 0);
				if (arc) {
					int n = atomic_inc_return(&g_arl_age_errors);

					if (n == 1 ||
					    (n % M3_ARL_LEARN_LOG_EVERY) == 0)
						pr_warn("xrdp_m3: arl_learn: reset aging0 failed rc=%d abs=%u idx=%u errors=%d\n",
							(int)arc,
							(unsigned)abs_idx,
							(unsigned)idx, n);
				}
			}
			xrdp_m3_arl_track_add(mac, vid);
			mutex_unlock(&g_arl_mtx);
			xrdp_m3_fdb_queue_notify(mac, vid, (u8)vport, true);
			{
				int n = atomic_inc_return(&g_arl_moved);

				if (n == 1 ||
				    (n % M3_ARL_LEARN_LOG_EVERY) == 0)
					pr_info("xrdp_m3: arl_learn: moved total=%d mac=%pM vid=%u old_vport=%u new_vport=%u idx=%u\n",
						n, mac, vid, cur_vport, vport,
						(unsigned)idx);
			}
			continue;
		}
	}
}

static void xrdp_m3_arl_age_scan(void)
{
	unsigned int tbl_size = 0, base = 0, n, i;
	unsigned int scanned = 0, pinned = 0, kept = 0, removed = 0, errs = 0;
	struct xrdp_m3_arl_entry e;
	int tick;

	mutex_lock(&g_arl_mtx);
	xrdp_m3_arl_geom(&tbl_size, &base);
	n = tbl_size * HASH_NUM_OF_EFFECTIVE_ENGINES;
	tick = atomic_inc_return(&g_arl_age_ticks);
	for (i = 0; i < n; i++) {
		bdmf_boolean prev = 0;
		bdmf_error_t rrc;

		if (xrdp_m3_arl_read(i, base, &e) || !e.valid)
			continue;
		scanned++;
		if (xrdp_m3_arl_is_pinned(e.mac, e.vid)) {
			pinned++;
			continue;
		}
		/*
		 * Hardware lookup-triggered aging is expected to have cleared
		 * a recently used entry back to 0.  prev==0 means active (or
		 * newly hit): write 1 and keep.  prev==1 means two full scan
		 * intervals without a hit: delete.
		 */
		rrc = drv_hash_set_aging(HASH_TABLE_ARL, (u16)i, &prev);
		if (rrc) {
			errs++;
			atomic_inc(&g_arl_age_errors);
			if (tick <= 2 || errs <= 4 || (errs % 64) == 0)
				pr_err("xrdp_m3: arl_age: set_aging failed tick=%d idx=%u mac=%pM vid=%u rc=%d errors=%u\n",
				       tick, i, e.mac, e.vid, (int)rrc, errs);
			continue;
		}
		if (!prev) {
			kept++;
			continue;
		}
		rrc = drv_hash_rule_remove_index(HASH_TABLE_ARL,
						 (u16)i);
		if (rrc) {
			errs++;
			atomic_inc(&g_arl_age_errors);
			if (tick <= 2 || errs <= 4 || (errs % 64) == 0)
				pr_err("xrdp_m3: arl_age: remove failed tick=%d idx=%u mac=%pM vid=%u rc=%d errors=%u\n",
				       tick, i, e.mac, e.vid, (int)rrc, errs);
			continue;
		}
		removed++;
		xrdp_m3_arl_track_del(e.mac, e.vid);
		xrdp_m3_fdb_queue_notify(e.mac, e.vid,
					 (u8)(e.ext[2] & 0x3f), false);
		if (tick <= 2 || removed <= 8 || (removed % 64) == 0)
			pr_info("xrdp_m3: arl_age: removed tick=%d idx=%u mac=%pM vid=%u aged_removed=%d\n",
				tick, i, e.mac, e.vid,
				atomic_read(&g_arl_age_removed) + removed);
	}
	atomic_add(kept, &g_arl_age_kept);
	atomic_add(removed, &g_arl_age_removed);
	if (tick <= 4 || removed || errs || (tick % 16) == 0)
		pr_info("xrdp_m3: arl_age: tick=%d scanned=%u pinned=%u kept=%u removed=%u errors=%u age_sec=%d totals(kept=%d removed=%d errors=%d)\n",
			tick, scanned, pinned, kept, removed, errs, arl_age_sec,
			atomic_read(&g_arl_age_kept),
			atomic_read(&g_arl_age_removed),
			atomic_read(&g_arl_age_errors));
	mutex_unlock(&g_arl_mtx);
}

static void xrdp_m3_arl_age_workfn(struct work_struct *work)
{
	(void)work;
	if (g_arl_age_stop)
		return;
	xrdp_m3_arl_age_scan();
	if (!g_arl_age_stop && arl_learn && arl_age_sec > 0)
		schedule_delayed_work(&g_arl_age_dwork,
				      msecs_to_jiffies((unsigned long)arl_age_sec *
						       1000UL));
}

static void xrdp_m3_arl_age_stop_worker(void)
{
	g_arl_age_stop = true;
	cancel_delayed_work_sync(&g_arl_age_dwork);
}

static void xrdp_m3_arl_age_start_worker(void)
{
	unsigned int tbl_size = 0, base = 0;

	if (!arl_learn || arl_age_sec <= 0) {
		pr_info("xrdp_m3: arl_age: disabled (arl_learn=%d arl_age_sec=%d; aging requires arl_learn=1)\n",
			arl_learn, arl_age_sec);
		return;
	}
	if (!g_arl_age_stop)
		return;
	g_arl_age_stop = false;
	schedule_delayed_work(&g_arl_age_dwork,
			      msecs_to_jiffies((unsigned long)arl_age_sec *
					       1000UL));
	xrdp_m3_arl_geom(&tbl_size, &base);
	pr_info("xrdp_m3: arl_age: armed age_sec=%d (scan %u ARL entries every %ds; pinned static protected)\n",
		arl_age_sec, tbl_size * HASH_NUM_OF_EFFECTIVE_ENGINES,
		arl_age_sec);
}

static void xrdp_m3_arl_learn_cleanup(void)
{
	unsigned long flags;

	xrdp_m3_arl_stop = true;
	xrdp_m3_arl_age_stop_worker();
	if (g_arl_learn_wq) {
		cancel_work_sync(&g_arl_learn_work);
		destroy_workqueue(g_arl_learn_wq);
		g_arl_learn_wq = NULL;
	}
	spin_lock_irqsave(&g_arl_learn_lock, flags);
	g_arl_learn_head = 0;
	g_arl_learn_tail = 0;
	g_arl_learn_pend_cnt = 0;
	g_arl_learn_work_queued = false;
	spin_unlock_irqrestore(&g_arl_learn_lock, flags);
}

static void xrdp_m3_arl_cleanup_tracked(void)
{
	unsigned long flags;
	unsigned int i, n, removed = 0, errs = 0;

	mutex_lock(&g_arl_mtx);
	spin_lock_irqsave(&g_arl_track_lock, flags);
	n = g_arl_track_n;
	spin_unlock_irqrestore(&g_arl_track_lock, flags);
	for (i = 0; i < n; i++) {
		RDD_BRIDGE_ARL_LKP_CMD_DTS key;
		hash_result_t res;
		bdmf_error_t rc;
		u8 mac[6];
		u16 vid;

		spin_lock_irqsave(&g_arl_track_lock, flags);
		if (i >= g_arl_track_n) {
			spin_unlock_irqrestore(&g_arl_track_lock, flags);
			break;
		}
		memcpy(mac, g_arl_track[i].mac, 6);
		vid = g_arl_track[i].vid;
		spin_unlock_irqrestore(&g_arl_track_lock, flags);
		memset(&key, 0, sizeof(key));
		key.mac_1_2 = (u16)(((u32)mac[0] << 8) | mac[1]);
		key.mac_3_6 = ((u32)mac[2] << 24) |
			      ((u32)mac[3] << 16) |
			      ((u32)mac[4] << 8) | mac[5];
		key.vid = vid;
		memset(&res, 0, sizeof(res));
		rc = drv_hash_find(HASH_TABLE_ARL, (uint8_t *)&key, &res);
		if (rc || res.match == HASH_MISS)
			continue;
		rc = drv_hash_rule_remove_index(HASH_TABLE_ARL,
						res.match_index);
		if (rc) {
			errs++;
			pr_err("xrdp_m3: ARL exit cleanup: remove idx=%u mac=%pM vid=%u rc=%d\n",
			       (unsigned)res.match_index, mac, vid, (int)rc);
		} else {
			removed++;
			pr_info("xrdp_m3: ARL exit cleanup: removed idx=%u mac=%pM vid=%u\n",
				(unsigned)res.match_index, mac, vid);
		}
	}
	if (n || errs || g_arl_static_armed)
		pr_info("xrdp_m3: ARL exit cleanup: tracked=%u removed=%u errors=%u (only entries added by this load; pre-existing entries persist until reboot)\n",
			n, removed, errs);
	spin_lock_irqsave(&g_arl_track_lock, flags);
	g_arl_track_n = 0;
	g_arl_track_full = false;
	spin_unlock_irqrestore(&g_arl_track_lock, flags);
	mutex_unlock(&g_arl_mtx);
	xrdp_m3_fdb_pin_clear();
}

/*
 * DP3b: apply all param-gated static ARL operations at the Stage3 init tail:
 *   1) arl_del_mac entries (find -> remove_index)
 *   2) arl_add_mac single entry        (tag=static)
 *   3) arl_add_extra CSV entries       (tag=static1..static16)
 *   4) arl_mcast_fwd auto entries      (tag=mcast/mcast2/mcast3)
 * Any failure is only counted and logged; this function never aborts init.
 */
static void xrdp_m3_arl_apply_static(void)
{
	unsigned int i;
	int rc;

	mutex_lock(&g_arl_mtx);
	for (i = 0; i < g_arl_del_cnt; i++) {
		RDD_BRIDGE_ARL_LKP_CMD_DTS key;
		hash_result_t res;
		bdmf_error_t frc;
		const u8 *mac = g_arl_del[i].mac;
		u16 vid = g_arl_del[i].vid;

		memset(&key, 0, sizeof(key));
		key.mac_1_2 = (u16)(((u32)mac[0] << 8) | mac[1]);
		key.mac_3_6 = ((u32)mac[2] << 24) | ((u32)mac[3] << 16) |
			      ((u32)mac[4] << 8) | mac[5];
		key.vid = vid;
		memset(&res, 0, sizeof(res));
		frc = drv_hash_find(HASH_TABLE_ARL, (uint8_t *)&key, &res);
		if (frc) {
			atomic_inc(&g_arl_del_err);
			pr_err("xrdp_m3: ARL del: tag=del mac=%pM vid=%u op=find_err rc=%d match=%d idx=0\n",
			       mac, (unsigned)vid, (int)frc, (int)res.match);
			continue;
		}
		if (res.match == HASH_MISS) {
			pr_info("xrdp_m3: ARL del: tag=del mac=%pM vid=%u op=absent rc=0 match=%d idx=0\n",
				mac, (unsigned)vid, (int)res.match);
			continue;
		}
		frc = drv_hash_rule_remove_index(HASH_TABLE_ARL,
						 res.match_index);
		if (frc) {
			atomic_inc(&g_arl_del_err);
			pr_err("xrdp_m3: ARL del: tag=del mac=%pM vid=%u op=remove rc=%d match=%d idx=%u\n",
			       mac, (unsigned)vid, (int)frc, (int)res.match,
			       (unsigned)res.match_index);
		} else {
			xrdp_m3_arl_track_del(mac, vid);
			pr_info("xrdp_m3: ARL del: tag=del mac=%pM vid=%u op=remove rc=0 match=%d idx=%u\n",
				mac, (unsigned)vid, (int)res.match,
				(unsigned)res.match_index);
		}
	}

	if (g_arl_add_mac_valid) {
		rc = xrdp_m3_arl_write(g_arl_add_mac,
				       (u16)(arl_add_vid & 0x0fff),
				       (u32)(arl_add_vport & 0x3f),
				       (u32)(arl_add_sa_action & 3),
				       (u32)(arl_add_da_action & 3),
				       true, true, "static");
		if (rc) {
			atomic_inc(&g_arl_add_fail);
			pr_err("xrdp_m3: ARL add static failed mac=%pM vid=%d vport=%d sa_act=%d da_act=%d rc=%d\n",
			       g_arl_add_mac, arl_add_vid, arl_add_vport,
			       arl_add_sa_action, arl_add_da_action, rc);
		}
	}

	for (i = 0; i < g_arl_extra_cnt; i++) {
		const struct xrdp_m3_arl_static_req *e = &g_arl_extra[i];
		char tag[16];

		scnprintf(tag, sizeof(tag), "static%u", i + 1);
		rc = xrdp_m3_arl_write(e->mac, e->vid, e->vport,
				       e->sa_action, e->da_action,
				       true, true, tag);
		if (rc) {
			atomic_inc(&g_arl_add_fail);
			pr_err("xrdp_m3: ARL add extra failed tag=%s mac=%pM vid=%u vport=%u sa_act=%u da_act=%u rc=%d\n",
			       tag, e->mac, (unsigned)e->vid,
			       (unsigned)e->vport, (unsigned)e->sa_action,
			       (unsigned)e->da_action, rc);
		}
	}

	if (arl_mcast_fwd) {
		for (i = 0; i < ARRAY_SIZE(g_arl_mcast_macs); i++) {
			char tag[16];

			if (i == 0)
				scnprintf(tag, sizeof(tag), "mcast");
			else
				scnprintf(tag, sizeof(tag), "mcast%u",
					  i + 1);
			rc = xrdp_m3_arl_write(g_arl_mcast_macs[i],
					       (u16)(arl_add_vid & 0x0fff),
					       (u32)(arl_add_vport & 0x3f),
					       0, 0, true, true, tag);
			if (rc) {
				atomic_inc(&g_arl_add_fail);
				pr_err("xrdp_m3: ARL add mcast failed tag=%s mac=%pM vid=%d vport=%d rc=%d\n",
				       tag, g_arl_mcast_macs[i], arl_add_vid,
				       arl_add_vport, rc);
			}
		}
	}
	mutex_unlock(&g_arl_mtx);
}

static int xrdp_m3_ing_filter_parse_params(void)
{
	const char *m = ing_filter_mask ? ing_filter_mask : "";
	const char *a = ing_filter_action ? ing_filter_action : "";
	u32 mask = 0, action = 0;
	int rc;

	if (*m) {
		rc = kstrtouint(m, 0, &mask);
		if (rc) {
			pr_err("xrdp_m3: invalid ing_filter_mask='%s' (base 0 uint)\n", m);
			return -EINVAL;
		}
	}
	if (*a) {
		rc = kstrtouint(a, 0, &action);
		if (rc) {
			pr_err("xrdp_m3: invalid ing_filter_action='%s' (base 0 uint)\n", a);
			return -EINVAL;
		}
	} else {
		action = mask;
	}
	if ((mask | action) & 0x80000000U) {
		pr_err("xrdp_m3: ing_filter mask/action bit31 reserved (mask=%#x action=%#x)\n",
		       mask, action);
		return -EINVAL;
	}
	if (action & ~mask) {
		pr_err("xrdp_m3: ing_filter action=%#x has bits outside mask=%#x\n",
		       action, mask);
		return -EINVAL;
	}
	if (bc_mc_to_cpu) {
		/* ingress filter profile bits: 21=MCAST, 22=BCAST; trap to CPU */
		const u32 bm = (1u << 21) | (1u << 22);

		mask |= bm;
		action |= bm;
	}
	xrdp_m3_ing_filter_mask = mask;
	xrdp_m3_ing_filter_action = action;
	return 0;
}

static int xrdp_m3_sa_parse_params(void)
{
	g_sa_mac_valid = false;
	memset(g_sa_mac, 0, sizeof(g_sa_mac));
	if (sa_flush_ms == 0)
		return 0;
	if (sa_flush_all > 0) {
		g_sa_mac_valid = false;
		if (sa_mac && sa_mac[0] &&
		    !xrdp_m3_parse_mac(sa_mac, g_sa_mac))
			pr_info("xrdp_m3: sa_flush_all=%u: sa_mac=%pM parsed but all ARL entries are removed\n",
				sa_flush_all, g_sa_mac);
		return 0;
	}
	if (xrdp_m3_parse_mac(sa_mac, g_sa_mac)) {
		pr_err("xrdp_m3: sa_flush: invalid sa_mac='%s' (expected aa:bb:cc:dd:ee:ff) with sa_flush_ms=%u\n",
		       sa_mac ? sa_mac : "", sa_flush_ms);
		return -EINVAL;
	}
	g_sa_mac_valid = true;
	return 0;
}

static void xrdp_m3_sa_flush_once(void)
{
	RDD_BRIDGE_ARL_LKP_CMD_DTS key;
	hash_result_t res;
	bdmf_error_t rc, rrc;
	int attempt, n;
	u8 ext[3] = {}, di[3] = {}, dcfg = 0;
	bdmf_boolean dskp = 0;

	if (sa_flush_all > 0) {
		xrdp_m3_sa_flush_all_once();
		return;
	}
	mutex_lock(&g_arl_mtx);
	attempt = atomic_inc_return(&g_sa_attempts);
	memset(&key, 0, sizeof(key));
	key.mac_1_2 = (u16)(((u32)g_sa_mac[0] << 8) | g_sa_mac[1]);
	key.mac_3_6 = ((u32)g_sa_mac[2] << 24) |
		      ((u32)g_sa_mac[3] << 16) |
		      ((u32)g_sa_mac[4] << 8) | g_sa_mac[5];
	key.vid = 0;
	memset(&res, 0, sizeof(res));
	rc = drv_hash_find(HASH_TABLE_ARL, (uint8_t *)&key, &res);
	if (rc) {
		n = atomic_inc_return(&g_sa_find_errors);
		if (n == 1 || (n % M3_SA_FLUSH_LOG_EVERY) == 0)
			pr_err("xrdp_m3: sa_flush: find rc=%d key=%*phN mac=%pM vid=0 attempts=%d find_errors=%d\n",
			       (int)rc, (int)sizeof(key), &key, g_sa_mac,
			       attempt, n);
		mutex_unlock(&g_arl_mtx);
		return;
	}
	if (res.match == HASH_MISS) {
		n = atomic_inc_return(&g_sa_misses);
		if (n == 1 || (n % M3_SA_FLUSH_LOG_EVERY) == 0)
			pr_info("xrdp_m3: sa_flush: miss rc=%d key=%*phN mac=%pM vid=0 attempts=%d misses=%d\n",
				(int)rc, (int)sizeof(key), &key, g_sa_mac,
				attempt, n);
		mutex_unlock(&g_arl_mtx);
		return;
	}
	rrc = drv_hash_rule_remove_index(HASH_TABLE_ARL, res.match_index);
	if (rrc) {
		n = atomic_inc_return(&g_sa_remove_errors);
		if (n == 1 || (n % M3_SA_FLUSH_LOG_EVERY) == 0)
			pr_err("xrdp_m3: sa_flush: remove idx=%u match=%d rc=%d key=%*phN mac=%pM vid=0 attempts=%d remove_errors=%d\n",
			       (unsigned)res.match_index, (int)res.match, (int)rrc,
			       (int)sizeof(key), &key, g_sa_mac, attempt, n);
		mutex_unlock(&g_arl_mtx);
		return;
	}
	if (!drv_hash_get_context(res.match_index, HASH_TABLE_ARL, ext, di,
				  &dskp, &dcfg) && dcfg)
		xrdp_m3_fdb_queue_notify(g_sa_mac, 0,
					 (u8)(ext[2] & 0x3f), false);
	xrdp_m3_arl_track_del(g_sa_mac, 0);
	n = atomic_inc_return(&g_sa_flushed);
	if (n == 1 || (n % M3_SA_FLUSH_LOG_EVERY) == 0)
		pr_info("xrdp_m3: sa_flush: removed idx=%u match=%d rc=%d key=%*phN mac=%pM vid=0 attempts=%d flushed=%d\n",
			(unsigned)res.match_index, (int)res.match, (int)rrc,
			(int)sizeof(key), &key, g_sa_mac, attempt, n);
	mutex_unlock(&g_arl_mtx);
}

static void xrdp_m3_sa_workfn(struct work_struct *work)
{
	(void)work;
	if (xrdp_m3_sa_stop)
		return;
	xrdp_m3_sa_flush_once();
	if (!xrdp_m3_sa_stop && sa_flush_ms > 0)
		schedule_delayed_work(&xrdp_m3_sa_dwork,
				      msecs_to_jiffies(sa_flush_ms));
}

static int xrdp_m3_init_flow_vport(void)
{
	unsigned int i;
	int rc;
	bool bridge_dynamic = xrdp_m3_arl_bridge_dynamic();
	u32 static_iso = bridge_iso_map;
	u32 init_iso;

	if (bridge_lan_only)
		static_iso &= ~(1u << M3_WAN_VPORT);
	init_iso = bridge_dynamic ? 0 : static_iso;

	for (i = 0; i < M3_BRIDGE_VPORTS; i++) {
		g_bridge_iso[i] = init_iso;
		g_bridge_hash_ready[i] = false;
	}
	if (bridge_lan_only)
		g_bridge_iso[M3_WAN_VPORT] = 0;
	WRITE_ONCE(g_bridge_members, bridge_dynamic ? 0 :
		   (bridge_lan_only ? (0x3f & ~(1u << M3_WAN_VPORT)) : 0x3f));

	/*
	 * RX_FLOW_TABLE: rdd_rx_flow_cfg() is the only GPL writer.  Its
	 * first call fills all 320 entries with vport RDD_VPORT_LAST (40);
	 * data_path_init() never calls it.  Map the five internal BGW320
	 * ports: port0..3 -> LAN0..3 vport1..4 and port4 -> LAN4 vport5.
	 */
	for (i = 0; i < ARRAY_SIZE(xrdp_m3_flow_maps); i++) {
		const struct xrdp_m3_flow_map *m = &xrdp_m3_flow_maps[i];

		xrdp_m3_dump_rx_flow(m->flow_index, "before");
		rdd_rx_flow_cfg(m->flow_index, FLOW_DEST_ETH_ID, m->vport,
				RX_FLOW_CNTR_GROUP_INVLID_CNTR);
		xrdp_m3_dump_rx_flow(m->flow_index, "after");
		pr_info("xrdp_m3: flow %s: flow=%u -> vport=%u\n",
			m->name, m->flow_index, (uint32_t)m->vport);
	}

	/*
	 * RX_DEFAULT_FLOW_CONTEXT: rdd_rx_default_flow_init() (called by
	 * data_path_init) fills all 320 contexts with DROP/INVALID_CNTR(1039).
	 * Override the five LAN flows to trap to CPU with reason=flow and a
	 * valid allocated counter.  Each flow gets a distinct ctx_index/rule.
	 * In a fresh stage5 module load g_rx_flow_context_ptr is NULL (the
	 * data_path_init allocation belongs to the earlier module load), so
	 * skip instead of writing through a NULL pointer; the hardware table
	 * already holds the stage3 values.
	 */
	if (def_flow) {
		if (!g_rx_flow_context_ptr) {
			pr_warn("xrdp_m3: def_flow=1 skipped: g_rx_flow_context_ptr is NULL (data_path_init not run in this load; stage5 relies on the prior stage3 table)\n");
		} else {
			for (i = 0; i < ARRAY_SIZE(xrdp_m3_flow_maps); i++) {
				const struct xrdp_m3_flow_map *m = &xrdp_m3_flow_maps[i];
				const char *act_name = (def_flow_action == 1) ?
					"forward" : "host";
				rdpa_forward_action act = (def_flow_action == 1) ?
					rdpa_forward_action_forward :
					rdpa_forward_action_host;
				rdd_ic_context_t dctx;
				bdmf_error_t arc;
				uint32_t cntr = 0;
				uint16_t ctx_index = (uint16_t)i;
				int flow_mode_apply = (def_flow_mode == 1) &&
					(def_flow_sel == 0 ||
					 (uint32_t)def_flow_sel == m->flow_index ||
					 ((uint32_t)m->vport >= 1 &&
					  (uint32_t)m->vport <= 5 &&
					  ((m2_flow_sel_mask >>
					    ((uint32_t)m->vport - 1)) & 1)));

				xrdp_m3_dump_default_flow(m->flow_index, "before");
				arc = drv_cntr_counter_alloc(TCAM_IPTV_DEF_CNTR_GROUP_ID,
							     &cntr);
				if (arc) {
					pr_err("xrdp_m3: def_flow flow=%u counter alloc failed rc=%d; using cntr_id=0 (valid, not invalid 1039)\n",
					       m->flow_index, (int)arc);
					cntr = 0;
				}
				memset(&dctx, 0, sizeof(dctx));
				dctx.action = act;
				dctx.trap_reason = rdpa_cpu_rx_reason_flow;
				dctx.policer = -1;
				dctx.cntr_id = cntr;
				if (flow_mode_apply)
					dctx.forw_mode = rdpa_forwarding_mode_flow;
				rdd_rx_default_flow_cfg(m->flow_index, ctx_index,
							&dctx);
				xrdp_m3_dump_default_flow(m->flow_index, "after");
				pr_info("xrdp_m3: def_flow flow=%u (%s): ctx_index/rule=%u action=%s(%u) trap_reason=%u cntr=%u alloc_rc=%d def_flow_mode=%d def_flow_sel=%d m2_flow_sel_mask=%#x vport=%u flow_mode_apply=%d forw_mode=%u\n",
					m->flow_index, m->name,
					(unsigned)ctx_index, act_name,
					(unsigned)act,
					(unsigned)rdpa_cpu_rx_reason_flow,
					cntr, (int)arc, def_flow_mode,
					def_flow_sel, m2_flow_sel_mask,
					(unsigned)m->vport, flow_mode_apply,
					(unsigned)dctx.forw_mode);
			}
		}
	} else {
		pr_info("xrdp_m3: def_flow=0: leaving all 320 RX default-flow contexts as drop (control run)\n");
	}

	/* VPORT_CFG vport1..5: SA/DA lookup on, miss=ACTION_TRAP, bridge method 0. */
	for (i = 0; i < ARRAY_SIZE(xrdp_m3_vports); i++) {
		rdd_rdd_vport vport = xrdp_m3_vports[i];
		rdd_vport_cfg_entry_t e;
		unsigned int bridge_method = vport_bridge_method >= 0 ?
			(unsigned int)vport_bridge_method : 0;

		xrdp_m3_dump_vport_cfg(vport, "before");
		memset(&e, 0, sizeof(e));
		rc = rdd_ag_processing_vport_cfg_entry_get(vport, &e);
		if (rc) {
			pr_err("xrdp_m3: vport_cfg[%u] get failed: %d\n",
			       (uint32_t)vport, rc);
			return rc;
		}
		e.sa_lookup_en = vport_sa_lookup >= 0 ?
			(vport_sa_lookup ? 1 : 0) : 1;
		e.da_lookup_en = vport_da_lookup >= 0 ?
			(vport_da_lookup ? 1 : 0) : 1;
		e.sa_lookup_miss_action = vport_sa_miss >= 0 ?
			vport_sa_miss : ACTION_TRAP;
		e.da_lookup_miss_action = vport_da_miss >= 0 ?
			vport_da_miss : ACTION_TRAP;
		rc = rdd_ag_processing_vport_cfg_entry_set(vport, &e);
		if (rc) {
			pr_err("xrdp_m3: vport_cfg[%u] set failed: %d\n",
			       (uint32_t)vport, rc);
			return rc;
		}
		rc = rdd_ag_processing_vport_cfg_table_bridge_and_vlan_lookup_method_set(
			vport, bridge_method);
		if (rc) {
			pr_err("xrdp_m3: vport_cfg[%u] bridge_method set failed: %d\n",
			       (uint32_t)vport, rc);
			return rc;
		}
		if (bridge_iso_map || bridge_dynamic) {
			/* E3b: stock vlan bridge_set_fw_elig_ex also programs the
			 * vport egress isolation map; keep egress_isolation_en
			 * untouched and only supply the bridge member bitmap.
			 * C1 dynamic mode starts with 0 and is filled once the
			 * Linux bridge membership is resolved. */
			rc = rdd_ag_processing_vport_cfg_table_egress_isolation_map_set(
				vport, g_bridge_iso[(u8)vport]);
			if (rc) {
				pr_err("xrdp_m3: vport_cfg[%u] egress_isolation_map set failed: %d\n",
				       (uint32_t)vport, rc);
				return rc;
			}
		}
		if (vport_sa_lookup >= 0 || vport_da_lookup >= 0 ||
		    vport_sa_miss >= 0 || vport_da_miss >= 0 ||
		    vport_bridge_method >= 0)
			pr_info("xrdp_m3: vport_cfg[%u] override sa_en=%u da_en=%u sa_miss=%u da_miss=%u bridge_method=%u\n",
				(uint32_t)vport, (unsigned)e.sa_lookup_en,
				(unsigned)e.da_lookup_en,
				(unsigned)e.sa_lookup_miss_action,
				(unsigned)e.da_lookup_miss_action, bridge_method);
		xrdp_m3_dump_vport_cfg(vport, "after");
	}
	if ((bridge_iso_map || bridge_dynamic) && sfp_dp && sfp_bridge_hash) {
		int rc0;

		rc0 = rdd_ag_processing_vport_cfg_table_egress_isolation_map_set(
			0, init_iso);
		xrdp_m3_dump_vport_cfg(0, "sfp-after");
		pr_info("xrdp_m3: vport_cfg[0] sfp egress_isolation_map=%#x rc=%d\n",
			g_bridge_iso[0], rc0);
	} else if (sfp_dp) {
		pr_info("xrdp_m3: vport_cfg[0] sfp bridge hash/iso left untouched (sfp_bridge_hash=0)\n");
	}
	if (sfp_dp && sfp_arl_en) {
		rdd_vport_cfg_entry_t e0;
		unsigned int bm0 = vport_bridge_method >= 0 ?
			(unsigned int)vport_bridge_method : 0;
		int r0;

		xrdp_m3_dump_vport_cfg(0, "before-sfp-arl");
		memset(&e0, 0, sizeof(e0));
		r0 = rdd_ag_processing_vport_cfg_entry_get(0, &e0);
		if (r0) {
			pr_err("xrdp_m3: sfp_arl_en: vport_cfg[0] get failed: %d\n",
			       r0);
		} else {
			e0.sa_lookup_en = vport_sa_lookup >= 0 ?
				(vport_sa_lookup ? 1 : 0) : 1;
			e0.da_lookup_en = vport_da_lookup >= 0 ?
				(vport_da_lookup ? 1 : 0) : 1;
			e0.sa_lookup_miss_action = vport_sa_miss >= 0 ?
				vport_sa_miss : ACTION_TRAP;
			e0.da_lookup_miss_action = vport_da_miss >= 0 ?
				vport_da_miss : ACTION_TRAP;
			r0 = rdd_ag_processing_vport_cfg_entry_set(0, &e0);
			if (r0) {
				pr_err("xrdp_m3: sfp_arl_en: vport_cfg[0] set failed: %d\n",
				       r0);
			} else {
				r0 = rdd_ag_processing_vport_cfg_table_bridge_and_vlan_lookup_method_set(
					0, bm0);
				if (r0)
					pr_err("xrdp_m3: sfp_arl_en: vport_cfg[0] bridge_method set failed: %d\n",
					       r0);
				pr_info("xrdp_m3: sfp_arl_en: vport0 sa_en=%u da_en=%u sa_miss=%u da_miss=%u bridge_method=%u rc=%d\n",
					(unsigned)e0.sa_lookup_en,
					(unsigned)e0.da_lookup_en,
					(unsigned)e0.sa_lookup_miss_action,
					(unsigned)e0.da_lookup_miss_action,
					bm0, r0);
			}
		}
		xrdp_m3_dump_vport_cfg(0, "after-sfp-arl");
	}
	if (bridge_hash && g_rx_flow_context_ptr) {
		rc = xrdp_m3_add_bridge_hashes();
		if (rc)
			pr_err("xrdp_m3: bridge hash setup failed: %d\n", rc);
		if (sfp_dp && sfp_bridge_hash) {
			rc = xrdp_m3_add_vport_bridge_hash(0, g_bridge_iso[0]);
			if (!rc)
				g_bridge_hash_ready[0] = true;
			else
				pr_err("xrdp_m3: bridge hash setup vport0 failed: %d\n",
				       rc);
		}
	}
	if (xrdp_m3_ing_filter_mask) {
		unsigned int vi;
		u32 rb_en = 0, rb_act = 0;
		u8 rb_bypass = 0;

		for (vi = 0; vi < ARRAY_SIZE(xrdp_m3_vports); vi++) {
			int vrc = rdd_ingress_filter_vport_to_profile_set(
				(uint8_t)xrdp_m3_vports[vi],
				(uint8_t)XRD_ING_FILTER_PROFILE);

			if (vrc)
				pr_err("xrdp_m3: ing_filter vport=%u profile set failed rc=%d\n",
				       (uint32_t)xrdp_m3_vports[vi], vrc);
		}
		if (sfp_dp) {
			int vrc = rdd_ingress_filter_vport_to_profile_set(
				0, (uint8_t)XRD_ING_FILTER_PROFILE);

			if (!vrc)
				vrc = rdd_ag_processing_vport_cfg_ex_table_ingress_filter_profile_set(
					0, (uint8_t)XRD_ING_FILTER_PROFILE);
			if (vrc)
				pr_err("xrdp_m3: ing_filter vport=0 profile set failed rc=%d\n",
				       vrc);
		}
		rdd_ingress_filter_profile_cfg((uint8_t)XRD_ING_FILTER_PROFILE,
					       xrdp_m3_ing_filter_mask,
					       xrdp_m3_ing_filter_action);
		RDD_INGRESS_FILTER_CTRL_ENABLE_VECTOR_READ_G(rb_en,
			RDD_INGRESS_FILTER_PROFILE_TABLE_ADDRESS_ARR,
			XRD_ING_FILTER_PROFILE);
		RDD_INGRESS_FILTER_CTRL_ACTION_VECTOR_READ_G(rb_act,
			RDD_INGRESS_FILTER_PROFILE_TABLE_ADDRESS_ARR,
			XRD_ING_FILTER_PROFILE);
		RDD_INGRESS_FILTER_CTRL_CPU_BYPASS_READ_G(rb_bypass,
			RDD_INGRESS_FILTER_PROFILE_TABLE_ADDRESS_ARR,
			XRD_ING_FILTER_PROFILE);
		pr_info("xrdp_m3: ing_filter profile=0x%x mask=0x%08x action=0x%08x vports=1..5%s rb_enable=0x%08x rb_action=0x%08x cpu_bypass=%u\n",
			XRD_ING_FILTER_PROFILE, xrdp_m3_ing_filter_mask,
			xrdp_m3_ing_filter_action, sfp_dp ? "+0" : "",
			rb_en, rb_act, (unsigned)rb_bypass);
	}
	if (g_arl_static_armed)
		xrdp_m3_arl_apply_static();
	xrdp_m3_arl_age_start_worker();
	xrdp_m3_bridge_sync_start();
	return 0;
}

static int xrdp_m3_create_feed_ring(void)
{
	const unsigned int fallbacks[] = { 8192, 4096, 2048, 1024 };
	unsigned int cand[ARRAY_SIZE(fallbacks) + 1];
	unsigned int n = 0, i;
	int residual;

	residual = rdp_cpu_ring_get_queue_size(M3_FEED_RING);
	if (residual > 0) {
		pr_warn("xrdp_m3: feed ring residual entries=%d before create; deleting\n",
			residual);
		rdp_cpu_ring_delete_ring(M3_FEED_RING);
	}

	cand[n++] = (unsigned int)feed_entries;
	for (i = 0; i < ARRAY_SIZE(fallbacks); i++) {
		unsigned int j;
		bool dup = false;

		for (j = 0; j < n; j++) {
			if (cand[j] == fallbacks[i]) {
				dup = true;
				break;
			}
		}
		if (!dup)
			cand[n++] = fallbacks[i];
	}

	for (i = 0; i < n; i++) {
		unsigned int entries = cand[i];
		bdmf_phys_addr_t base = 0, rw = 0;
		int rc;

		rc = rdp_cpu_ring_create_ring_ex(M3_FEED_RING, rdpa_ring_feed,
						 entries, &base, &rw,
						 BCM_PKTBUF_SIZE, NULL);
		if (rc == 0 || rc == 1) {
			uint32_t ri = 0, wi = 0;
			int rc_r, rc_w;

			if (rc == 1)
				pr_warn("xrdp_m3: feed ring entries=%u created but shell cmd registration failed (rc=1)\n",
					entries);
			g_feed_entries = entries;
			g_feed_base = base;
			g_feed_rw = rw;
			rc = rdd_ring_init(M3_FEED_RING, CPU_IF_RDD_FEED, base,
					   entries,
					   sizeof(RDD_CPU_FEED_DESCRIPTOR_DTS),
					   M3_FEED_RING, entries - 1, rw);
			if (rc) {
				pr_err("xrdp_m3: feed ring RDD init failed entries=%u: %d\n",
				       entries, rc);
				if (rdp_cpu_ring_get_queue_size(M3_FEED_RING) > 0)
					rdp_cpu_ring_delete_ring(M3_FEED_RING);
				g_feed_entries = 0;
				g_feed_base = 0;
				g_feed_rw = 0;
				return rc;
			}
			rc_r = rdd_cpu_get_read_idx(M3_FEED_RING, CPU_IF_RDD_FEED,
						    &ri);
			rc_w = rdd_cpu_get_write_idx(M3_FEED_RING, CPU_IF_RDD_FEED,
						     &wi);
			pr_info("xrdp_m3: feed ring id=%u chosen_entries=%u base=%#llx rw=%#llx ridx=%u widx=%u rc=%d/%d\n",
				M3_FEED_RING, g_feed_entries, (u64)g_feed_base,
				(u64)g_feed_rw, ri, wi, rc_r, rc_w);
			pr_info("xrdp_m3: feed: create feed_entries=%d chosen_entries=%u base=%#llx prefill_est=%u queued=%d buff_err=%u gbpm_total=%u gbpm_avail=%u (rw=0 expected for FEED)\n",
				feed_entries, g_feed_entries,
				(u64)g_feed_base,
				g_feed_entries ? g_feed_entries - 1 : 0,
				rdp_cpu_ring_get_queued(M3_FEED_RING),
				rdp_cpu_feed_stats_buff_err(),
				xrdp_m3_gbpm_total(), xrdp_m3_gbpm_avail());
			return 0;
		}
		if (i + 1 < n)
			pr_info("xrdp_m3: feed entries %u alloc failed, try %u (rc=%d)\n",
				entries, cand[i + 1], rc);
		else
			pr_info("xrdp_m3: feed entries %u alloc failed, no more fallback (rc=%d)\n",
				entries, rc);
		residual = rdp_cpu_ring_get_queue_size(M3_FEED_RING);
		if (residual > 0) {
			pr_warn("xrdp_m3: feed entries %u left residual entries=%d; deleting\n",
				entries, residual);
			rdp_cpu_ring_delete_ring(M3_FEED_RING);
		}
	}
	pr_err("xrdp_m3: feed ring create failed for all candidate sizes (start=%d)\n",
	       feed_entries);
	return -EIO;
}

static void xrdp_m3_delete_ring_if_present(uint32_t ring_id)
{
	int residual = rdp_cpu_ring_get_queue_size(ring_id);

	if (residual > 0) {
		pr_warn("xrdp_m3: ring%u residual entries=%d; deleting\n",
			ring_id, residual);
		rdp_cpu_ring_delete_ring(ring_id);
	}
}

/*
 * task-34: recycle ring teardown.
 *
 * rdp_cpu_ring_delete_ring() calls rdp_mm_aligned_free(base,
 * entries*size_of_entry), but a recycle ring is allocated with
 * entries*size_of_entry + RW_INDEX_SIZE*2 bytes and stores the physical
 * address in the last 8 bytes of that padded allocation.  The vendor
 * delete path therefore reads the two 16-bit read/write indices at the
 * end of the descriptor area as the DMA address and passes it to
 * dma_free_coherent(), freeing a bogus struct page and corrupting the
 * page allocator (p95b/p95 rmmod -> Oops in clear_page/netifd).
 *
 * Free the recycle ring with the original allocation size so
 * rdp_mm_aligned_free() reads the real stored DMA address at the end of
 * the padded allocation.  Only used on creation error paths; module exit
 * deliberately retains ring17/18 while RNR core1/core2 descriptors still
 * reference them (same policy as ring0/16: no DMA use-after-free).
 */
static void xrdp_m3_recycle_free_safe(uint32_t ring_id)
{
	RING_DESCTIPTOR *r = &host_ring[ring_id];
	uint32_t bytes;

	if (!r->num_of_entries || !r->base)
		return;
	if (r->type != rdpa_ring_recycle) {
		rdp_cpu_ring_delete_ring(ring_id);
		return;
	}
	bytes = r->num_of_entries * r->size_of_entry;
	memset((void *)r->base, 0, bytes + 2 * sizeof(uint16_t));
	r->shadow_read_idx = 0;
	r->shadow_write_idx = 0;
	rdp_mm_aligned_free((void *)r->base, bytes + 2 * sizeof(uint16_t));
	r->base = NULL;
	r->read_idx = NULL;
	r->write_idx = NULL;
	r->num_of_entries = 0;
}

static int xrdp_m3_create_recycle_ring(uint32_t ring_id, const char *name,
				       bdmf_phys_addr_t *out_base,
				       bdmf_phys_addr_t *out_rw)
{
	bdmf_phys_addr_t base = 0, rw = 0;
	uint32_t ri = 0, wi = 0;
	int rc, rc_r, rc_w;

	xrdp_m3_recycle_free_safe(ring_id);
	rc = rdp_cpu_ring_create_ring_ex(ring_id, rdpa_ring_recycle,
					 M3_RECYCLE_ENTRIES, &base, &rw,
					 BCM_PKTBUF_SIZE, NULL);
	if (rc != 0 && rc != 1) {
		pr_err("xrdp_m3: recycle ring%u(%s) create failed rc=%d\n",
			ring_id, name, rc);
		xrdp_m3_recycle_free_safe(ring_id);
		return -EIO;
	}
	if (rc == 1)
		pr_warn("xrdp_m3: recycle ring%u(%s) created but shell cmd registration failed (rc=1)\n",
			ring_id, name);
	rc = rdd_ring_init(ring_id, CPU_IF_RDD_RECYCLE, base,
			   M3_RECYCLE_ENTRIES, M3_RECYCLE_ENTRY_SIZE,
			   ring_id, 0, rw);
	if (rc) {
		pr_err("xrdp_m3: recycle ring%u(%s) RDD init failed rc=%d; freeing safely\n",
			ring_id, name, rc);
		xrdp_m3_recycle_free_safe(ring_id);
		return rc;
	}
	rc_r = rdd_cpu_get_read_idx(ring_id, CPU_IF_RDD_RECYCLE, &ri);
	rc_w = rdd_cpu_get_write_idx(ring_id, CPU_IF_RDD_RECYCLE, &wi);
	*out_base = base;
	*out_rw = rw;
	pr_info("xrdp_m3: recycle ring%u(%s) base=%#llx rw=%#llx entries=%u size=%u irq=%u rdd_idx=%u/%u rc=%d/%d\n",
		ring_id, name, (u64)base, (u64)rw, M3_RECYCLE_ENTRIES,
		M3_RECYCLE_ENTRY_SIZE, ring_id, ri, wi, rc_r, rc_w);
	return 0;
}

static int xrdp_m3_create_r34_ring(unsigned int ring_id, const char *name,
				   bdmf_phys_addr_t *out_base,
				   bdmf_phys_addr_t *out_rw,
				   unsigned int *out_entries)
{
	bdmf_phys_addr_t base = 0, rw = 0;
	uint32_t ri = 0, wi = 0;
	int rc, rc_r, rc_w;

	rc = rdp_cpu_ring_create_ring_ex(ring_id, rdpa_ring_data,
					 M3_CPU_RING_ENTRIES, &base, &rw,
					 BCM_PKTBUF_SIZE, NULL);
	if (rc) {
		if (rc == 1) {
			pr_warn("xrdp_m3: ring%u(%s) created but shell cmd registration failed (rc=1)\n",
				ring_id, name);
		} else {
			pr_err("xrdp_m3: ring%u(%s) create failed rc=%d\n",
			       ring_id, name, rc);
			return -EIO;
		}
	}
	rc = rdd_ring_init(ring_id, CPU_IF_RDD_DATA, base,
			   M3_CPU_RING_ENTRIES, sizeof(RDD_CPU_RX_DESCRIPTOR_DTS),
			   ring_id, 0, rw);
	if (rc) {
		pr_err("xrdp_m3: ring%u(%s) RDD init failed rc=%d\n",
		       ring_id, name, rc);
		xrdp_m3_delete_ring_if_present(ring_id);
		return rc;
	}
	rc = rdd_cpu_rx_interrupt_coalescing_config(ring_id, ic_timeout_us,
						     ic_max_pkt);
	if (rc)
		pr_warn("xrdp_m3: ring%u coalescing config failed: %d\n", ring_id, rc);
	rc_r = rdd_cpu_get_read_idx(ring_id, CPU_IF_RDD_DATA, &ri);
	rc_w = rdd_cpu_get_write_idx(ring_id, CPU_IF_RDD_DATA, &wi);
	*out_base = base;
	*out_rw = rw;
	*out_entries = M3_CPU_RING_ENTRIES;
	pr_info("xrdp_m3: ring%u(%s) base=%#llx rw=%#llx entries=%u size=%zu rdd_idx=%u/%u rc=%d/%d\n",
		ring_id, name, (u64)base, (u64)rw, M3_CPU_RING_ENTRIES,
		sizeof(RDD_CPU_RX_DESCRIPTOR_DTS), ri, wi, rc_r, rc_w);
	return 0;
}

static int xrdp_m3_create_rings(void)
{
	bdmf_phys_addr_t data_base = 0, data_rw = 0;
	int rc;

	rc = xrdp_m3_create_feed_ring();
	if (rc)
		return rc;

	rc = rdp_cpu_ring_create_ring_ex(M3_DATA_RING, rdpa_ring_data,
					 M3_DATA_ENTRIES, &data_base, &data_rw,
					 BCM_PKTBUF_SIZE, NULL);
	if (rc) {
		if (rc == 1)
			pr_warn("xrdp_m3: data ring created but shell cmd registration failed (rc=1)\n");
		else {
			pr_err("xrdp_m3: data ring create failed: %d\n", rc);
			return -EIO;
		}
	}
	pr_info("xrdp_m3: data ring id=%u base=%#llx entries=%u rw=%#llx\n",
		M3_DATA_RING, (u64)data_base, M3_DATA_ENTRIES, (u64)data_rw);
	rc = rdd_ring_init(M3_DATA_RING, CPU_IF_RDD_DATA, data_base,
			   M3_DATA_ENTRIES, sizeof(RDD_CPU_RX_DESCRIPTOR_DTS),
			   M3_DATA_RING, 0, data_rw);
	if (rc) {
		pr_err("xrdp_m3: data ring RDD init failed: %d\n", rc);
		return rc;
	}

	rc = rdd_cpu_rx_interrupt_coalescing_config(M3_DATA_RING, ic_timeout_us, ic_max_pkt);
	if (rc)
		pr_warn("xrdp_m3: coalescing config failed: %d\n", rc);
	pr_info("xrdp_m3: coalescing ring0 timeout_us=%d max_pkt=%d (stock 500/32)\n",
		ic_timeout_us, ic_max_pkt);
	{
		uint32_t ri = 0, wi = 0;

		rdd_cpu_get_read_idx(M3_DATA_RING, CPU_IF_RDD_DATA, &ri);
		rdd_cpu_get_write_idx(M3_DATA_RING, CPU_IF_RDD_DATA, &wi);
		pr_info("xrdp_m3: data ring0 idx after init: read=%u write=%u\n", ri, wi);
	}
	if (xrdp_m3_ring34_active()) {
		rc = xrdp_m3_create_r34_ring(M3_CPU_LOW_RING, "CPU_LOW/TC0",
					      &g_rx3_base, &g_rx3_rw,
					      &g_rx3_entries);
		if (rc)
			return rc;
		g_rx3_created = true;
		rc = xrdp_m3_create_r34_ring(M3_CPU_HIGH_RING, "CPU_HIGH/TC1",
					      &g_rx4_base, &g_rx4_rw,
					      &g_rx4_entries);
		if (rc) {
			pr_err("xrdp_m3: ring4 create failed rc=%d; deleting ring3\n", rc);
			xrdp_m3_delete_ring_if_present(M3_CPU_LOW_RING);
			g_rx3_created = false;
			g_rx3_entries = 0;
			g_rx3_base = 0;
			g_rx3_rw = 0;
			return rc;
		}
		g_rx4_created = true;
		pr_info("xrdp_m3: stock CPU rings active: ring3(TC0/LOW)=%s ring4(TC1/HIGH)=%s\n",
			g_rx3_created ? "yes" : "no", g_rx4_created ? "yes" : "no");
	}
	if (recycle_rings && stage == 3) {
		rc = xrdp_m3_create_recycle_ring(M3_FEED_RCYCLE_RING, "FEED_RCYCLE",
						 &g_rec17_base, &g_rec17_rw);
		if (rc)
			return rc;
		g_rec17_entries = M3_RECYCLE_ENTRIES;
		g_rec17_created = true;

		rc = xrdp_m3_create_recycle_ring(M3_TX_RCYCLE_RING, "TX_RCYCLE",
						 &g_rec18_base, &g_rec18_rw);
		if (rc) {
			pr_err("xrdp_m3: recycle ring18 create failed rc=%d; deleting ring17\n",
				rc);
			xrdp_m3_delete_ring_if_present(M3_FEED_RCYCLE_RING);
			g_rec17_created = false;
			g_rec17_entries = 0;
			g_rec17_base = 0;
			g_rec17_rw = 0;
			return rc;
		}
		g_rec18_entries = M3_RECYCLE_ENTRIES;
		g_rec18_created = true;
	}
	return 0;
}

static int xrdp_m3_rec_consume(unsigned int ring_id, int budget)
{
	int n;

	if ((ring_id == M3_FEED_RCYCLE_RING && !g_rec17_created) ||
	    (ring_id == M3_TX_RCYCLE_RING && !g_rec18_created))
		return 0;
	mutex_lock(&xrdp_m3_rec_lock);
	n = rdp_cpu_ring_recycle_free_host_buf((int)ring_id, budget);
	mutex_unlock(&xrdp_m3_rec_lock);
	return n;
}

static irqreturn_t xrdp_m3_rec_irq_hard(int irq, void *dev_id)
{
	struct xrdp_m3_rec_irq_arg *arg = dev_id;
	u32 isr = 0;

	if (ag_drv_ubus_slv_rnr_intr_ctrl_isr_get(&isr))
		return IRQ_NONE;
	if (!(isr & arg->bit))
		return IRQ_NONE;
	xrdp_m3_ier_modify(0, arg->bit, NULL);
	ag_drv_ubus_slv_rnr_intr_ctrl_isr_set(arg->bit);
	atomic_inc(arg->irqs);
	return IRQ_WAKE_THREAD;
}

static irqreturn_t xrdp_m3_rec_irq_thread(int irq, void *dev_id)
{
	/* Consumption is done in xrdp_m3_rec_task (task-63); hard handler wakes it. */
	return IRQ_HANDLED;
}

static int xrdp_m3_rec_taskfn(void *data)
{
	while (!kthread_should_stop()) {
		wait_event_interruptible_timeout(xrdp_m3_rec_wait,
			xrdp_m3_rec_wake || kthread_should_stop(),
			msecs_to_jiffies(M3_RECYCLE_POLL_MS));
		if (kthread_should_stop())
			break;
		xrdp_m3_rec_wake = false;
		for (;;) {
			int n17 = xrdp_m3_rec_consume(M3_FEED_RCYCLE_RING,
						      M3_RECYCLE_RING_BUDGET);
			int n18 = xrdp_m3_rec_consume(M3_TX_RCYCLE_RING,
						      M3_RECYCLE_RING_BUDGET);
			bool again;

			if (n17 > 0)
				atomic_add(n17, &g_rec17_freed);
			if (n18 > 0)
				atomic_add(n18, &g_rec18_freed);
			if (xrdp_m3_rec_poll_wake) {
				xrdp_m3_rec_poll_wake = false;
				continue;
			}
			again = (n17 == M3_RECYCLE_RING_BUDGET ||
				 n18 == M3_RECYCLE_RING_BUDGET);
			if (!again)
				break;
			cond_resched();
		}
		xrdp_m3_rec_account(M3_FEED_RCYCLE_RING);
		xrdp_m3_rec_account(M3_TX_RCYCLE_RING);
		if (g_rec17_irq_ok &&
		    rdp_cpu_ring_get_queued(M3_FEED_RCYCLE_RING) < M3_RECYCLE_INTERRUPT_THRESHOLD) {
			ag_drv_ubus_slv_rnr_intr_ctrl_isr_set(1u << M3_FEED_RCYCLE_RING);
			xrdp_m3_ier_modify(1u << M3_FEED_RCYCLE_RING, 0, NULL);
		}
		if (g_rec18_irq_ok &&
		    rdp_cpu_ring_get_queued(M3_TX_RCYCLE_RING) < M3_RECYCLE_INTERRUPT_THRESHOLD) {
			ag_drv_ubus_slv_rnr_intr_ctrl_isr_set(1u << M3_TX_RCYCLE_RING);
			xrdp_m3_ier_modify(1u << M3_TX_RCYCLE_RING, 0, NULL);
		}
	}
	return 0;
}

static void xrdp_m3_feed_wakeup(void)
{
	xrdp_m3_feed_wake = true;
	wake_up_interruptible(&xrdp_m3_feed_wait);
}

static void xrdp_m3_rec_wakeup(void)
{
	xrdp_m3_rec_wake = true;
	wake_up_interruptible(&xrdp_m3_rec_wait);
}

static void xrdp_m3_feed_note_min_queued(int queued)
{
	int old = atomic_read(&g_feed_min_queued);

	while (old < 0 || queued < old) {
		if (atomic_cmpxchg(&g_feed_min_queued, old, queued) == old)
			break;
		old = atomic_read(&g_feed_min_queued);
	}
}

static u32 xrdp_m3_gbpm_total(void)
{
#ifdef CONFIG_BCM_KF_NBUFF
	return gbpm_get_total_bufs();
#else
	return 0;
#endif
}

static u32 xrdp_m3_gbpm_avail(void)
{
#ifdef CONFIG_BCM_KF_NBUFF
	return gbpm_get_avail_bufs();
#else
	return 0;
#endif
}

static int xrdp_m3_feed_taskfn(void *data)
{
	while (!kthread_should_stop()) {
		unsigned int low;
		int rc, last_rc, queued;

		wait_event_interruptible_timeout(xrdp_m3_feed_wait,
			xrdp_m3_feed_wake || kthread_should_stop(),
			msecs_to_jiffies(M3_RECYCLE_POLL_MS));
		if (kthread_should_stop())
			break;
		xrdp_m3_feed_wake = false;
		if (!g_feed_entries)
			continue;
		atomic_inc(&g_feed_fill_calls);
		rc = rdp_cpu_fill_feed_ring(M3_FEED_RING_BUDGET);
		last_rc = rdp_cpu_fill_feed_last_rc();
		if (rc > 0)
			atomic_add(rc, &g_feed_filled);
		queued = rdp_cpu_ring_get_queued(M3_FEED_RING);
		xrdp_m3_feed_note_min_queued(queued);
		/*
		 * DP2: split the old "short" bucket by real cause.
		 *   ok    = entire budget filled (last_rc==0)
		 *   full  = BDMF_ERR_NO_MORE (ring full, watermark/IRQ relevant)
		 *   nomem = BDMF_ERR_NOMEM (GBPM/BPM pool exhausted; not a
		 *           watermark or IRQ-gating problem)
		 * g_feed_fill_short now counts only ring-full shortfalls.
		 */
		if (rc == M3_FEED_RING_BUDGET) {
			atomic_inc(&g_feed_fill_ok);
		} else if (last_rc == BDMF_ERR_NO_MORE) {
			atomic_inc(&g_feed_fill_full);
			atomic_inc(&g_feed_fill_short);
		} else if (last_rc == BDMF_ERR_NOMEM) {
			atomic_inc(&g_feed_fill_nomem);
		} else {
			atomic_inc(&g_feed_fill_other);
		}
		if (rc < M3_FEED_RING_BUDGET &&
		    !READ_ONCE(g_feed_first_err_done)) {
			WRITE_ONCE(g_feed_first_err_done, true);
			pr_info("xrdp_m3: feed: first fill failure calls=%d rc=%d last_rc=%d queued=%d entries=%u base=%#llx buff_err=%u\n",
				atomic_read(&g_feed_fill_calls), rc, last_rc,
				queued, g_feed_entries,
				(unsigned long long)g_feed_base,
				rdp_cpu_feed_stats_buff_err());
		}
		low = M3_FEED_RING_LOW_WATERMARK(g_feed_entries);
		/* Only re-arm on a genuine ring-full shortfall, never on NOMEM. */
		if (g_feed_irq_ok && last_rc == BDMF_ERR_NO_MORE &&
		    queued > (int)low) {
			ag_drv_ubus_slv_rnr_intr_ctrl_isr_set(1u << M3_FEED_RING);
			xrdp_m3_ier_modify(1u << M3_FEED_RING, 0, NULL);
			g_feed_ier_armed = true;
		}
	}
	return 0;
}

static irqreturn_t xrdp_m3_feed_irq_hard(int irq, void *dev_id)
{
	u32 isr = 0;
	u32 bit = 1u << M3_FEED_RING;

	if (ag_drv_ubus_slv_rnr_intr_ctrl_isr_get(&isr))
		return IRQ_NONE;
	if (!(isr & bit))
		return IRQ_NONE;
	xrdp_m3_ier_modify(0, bit, NULL);
	ag_drv_ubus_slv_rnr_intr_ctrl_isr_set(bit);
	atomic_inc(&g_feed_irqs);
	xrdp_m3_feed_wakeup();
	return IRQ_HANDLED;
}

static irqreturn_t xrdp_m3_feed_irq_thread(int irq, void *dev_id)
{
	return IRQ_HANDLED;
}

static void xrdp_m3_rec_workfn(struct work_struct *work)
{
	if (xrdp_m3_rec_stop)
		return;
	/* Fallback poll work only kicks the recycle/feed kthreads; they do the work. */
	xrdp_m3_rec_poll_wake = true;
	xrdp_m3_rec_wakeup();
	xrdp_m3_feed_wakeup();
	if (!xrdp_m3_rec_stop)
		schedule_delayed_work(&xrdp_m3_rec_dwork,
				      msecs_to_jiffies(M3_RECYCLE_POLL_MS));
}

static int xrdp_m3_rec_irq_setup(void)
{
	u32 bits = 0, ier = 0;
	int rc, irq;

	if (!xrdp_m3_rec_task && (g_rec17_created || g_rec18_created)) {
		xrdp_m3_rec_task = kthread_create(xrdp_m3_rec_taskfn, NULL,
						  "xrdp_m3_rec");
		if (IS_ERR(xrdp_m3_rec_task)) {
			pr_err("xrdp_m3: kthread_create(rec) failed: %ld\n",
			       PTR_ERR(xrdp_m3_rec_task));
			xrdp_m3_rec_task = NULL;
			return -ENOMEM;
		}
		wake_up_process(xrdp_m3_rec_task);
		pr_info("xrdp_m3: recycle: kthread xrdp_m3_rec created\n");
	}
	if (!xrdp_m3_feed_task && g_feed_entries) {
		xrdp_m3_feed_task = kthread_create(xrdp_m3_feed_taskfn, NULL,
						   "xrdp_m3_feed");
		if (IS_ERR(xrdp_m3_feed_task)) {
			pr_err("xrdp_m3: kthread_create(feed) failed: %ld\n",
			       PTR_ERR(xrdp_m3_feed_task));
			xrdp_m3_feed_task = NULL;
		} else {
			wake_up_process(xrdp_m3_feed_task);
			pr_info("xrdp_m3: feed: kthread xrdp_m3_feed created (ring16 entries=%u)\n",
				g_feed_entries);
		}
	}
	irq = xrdp_m3_map_irq(M3_FEED_RING);
	if (g_feed_irq < 0 && irq >= 0) {
		g_feed_irq = irq;
		pr_info("xrdp-feed16: virq=%d hwirq=%d (SPI %d) rxq=%u\n",
			irq, 128 + M3_FEED_RING + 32, 128 + M3_FEED_RING,
			(unsigned)M3_FEED_RING);
		rc = request_threaded_irq(irq, xrdp_m3_feed_irq_hard,
					  xrdp_m3_feed_irq_thread,
					  IRQF_SHARED | IRQF_ONESHOT,
					  "xrdp_m3_feed16", &g_feed_irq_ok);
		if (rc) {
			pr_err("xrdp_m3: request_threaded_irq(feed16=%d) failed: %d\n",
			       irq, rc);
			g_feed_irq = -1;
		} else {
			g_feed_irq_ok = true;
		}
	}
	xrdp_m3_feed_wakeup();

	irq = xrdp_m3_map_irq(M3_FEED_RCYCLE_RING);
	if (irq < 0) {
		pr_warn("xrdp_m3: GIC DT IRQ map for recycle17 failed: %d\n", irq);
	} else {
		g_rec17_irq = irq;
		pr_info("xrdp-rec17: virq=%d hwirq=%d (SPI %d) rxq=%u\n",
			irq, 128 + M3_FEED_RCYCLE_RING + 32,
			128 + M3_FEED_RCYCLE_RING, (unsigned)M3_FEED_RCYCLE_RING);
		rc = request_threaded_irq(irq, xrdp_m3_rec_irq_hard,
					  xrdp_m3_rec_irq_thread,
					  IRQF_SHARED | IRQF_ONESHOT,
					  "xrdp_m3_rec17", &xrdp_m3_rec_arg17);
		if (rc) {
			pr_err("xrdp_m3: request_threaded_irq(rec17=%d) failed: %d\n",
			       irq, rc);
			g_rec17_irq = -1;
		} else {
			g_rec17_irq_ok = true;
			bits |= 1u << M3_FEED_RCYCLE_RING;
		}
	}
	irq = xrdp_m3_map_irq(M3_TX_RCYCLE_RING);
	if (irq < 0) {
		pr_warn("xrdp_m3: GIC DT IRQ map for recycle18 failed: %d\n", irq);
	} else {
		g_rec18_irq = irq;
		pr_info("xrdp-rec18: virq=%d hwirq=%d (SPI %d) rxq=%u\n",
			irq, 128 + M3_TX_RCYCLE_RING + 32,
			128 + M3_TX_RCYCLE_RING, (unsigned)M3_TX_RCYCLE_RING);
		rc = request_threaded_irq(irq, xrdp_m3_rec_irq_hard,
					  xrdp_m3_rec_irq_thread,
					  IRQF_SHARED | IRQF_ONESHOT,
					  "xrdp_m3_rec18", &xrdp_m3_rec_arg18);
		if (rc) {
			pr_err("xrdp_m3: request_threaded_irq(rec18=%d) failed: %d\n",
			       irq, rc);
			g_rec18_irq = -1;
		} else {
			g_rec18_irq_ok = true;
			bits |= 1u << M3_TX_RCYCLE_RING;
		}
	}
	if (bits) {
		ag_drv_ubus_slv_rnr_intr_ctrl_isr_set(bits);
		rc = xrdp_m3_ier_modify(bits, 0, &ier);
		if (rc)
			pr_err("xrdp_m3: recycle IER enable bits=%#x failed rc=%d\n",
			       bits, rc);
	}
	pr_info("xrdp_m3: recycle: irq setup done rec17=%d(%s) rec18=%d(%s) bits=%#x ier=%#x\n",
		g_rec17_irq_ok ? g_rec17_irq : -1,
		g_rec17_irq_ok ? "ok" : "poll",
		g_rec18_irq_ok ? g_rec18_irq : -1,
		g_rec18_irq_ok ? "ok" : "poll", bits, ier);
	return 0;
}

static int xrdp_m3_irq_setup(void)
{
	u32 ier = 0, isr = 0;
	int irq, rc;

	irq = xrdp_m3_map_irq(M3_RXQ);
	if (irq < 0) {
		pr_err("xrdp_m3: GIC DT IRQ map for RXQ%d failed: %d\n",
		       M3_RXQ, irq);
		return irq;
	}
	m3_irq = irq;
	pr_info("xrdp-rx0: virq=%d hwirq=%d (SPI %d) rxq=%d\n",
		irq, 128 + M3_RXQ + 32, 128 + M3_RXQ, M3_RXQ);

	ag_drv_ubus_slv_rnr_intr_ctrl_ier_get(&ier);
	ag_drv_ubus_slv_rnr_intr_ctrl_isr_get(&isr);
	pr_info("xrdp-rx0: RNR intr before enable ier=%#x isr=%#x\n", ier, isr);

	if (xrdp_m3_netdev_napi_mode())
		rc = request_irq(irq, xrdp_m3_irq_hard, IRQF_SHARED,
				 "xrdp_m3_rx", &ctx);
	else
		rc = request_threaded_irq(irq, xrdp_m3_irq_hard,
					  xrdp_m3_irq_thread,
					  IRQF_SHARED | IRQF_ONESHOT,
					  "xrdp_m3_rx", &ctx);
	if (rc) {
		pr_err("xrdp_m3: request IRQ(%d) failed: %d (napi_mode=%d)\n",
		       irq, rc, xrdp_m3_netdev_napi_mode());
		m3_irq = -1;
		return rc;
	}
	m3_irq_ok = true;

	ag_drv_ubus_slv_rnr_intr_ctrl_isr_set(1u << M3_RXQ);
	rc = xrdp_m3_ier_modify(1u << M3_RXQ, 0, &ier);
	ag_drv_ubus_slv_rnr_intr_ctrl_ier_get(&ier);
	ag_drv_ubus_slv_rnr_intr_ctrl_isr_get(&isr);
	pr_info("xrdp-rx0: requested irq=%d, RNR ier set rc=%d ier=%#x isr=%#x\n",
		irq, rc, ier, isr);
	if (xrdp_m3_ring34_active() && rc == 0) {
		u32 bits = 0;
		int i;

		for (i = 0; i < 2; i++) {
			struct xrdp_m3_r34_arg *arg = &xrdp_m3_r34_args[i];

			irq = xrdp_m3_map_irq(arg->rxq);
			if (irq < 0) {
				pr_err("xrdp_m3: GIC DT IRQ map for ring%u failed: %d\n",
				       arg->ring_id, irq);
				continue;
			}
			arg->irq = irq;
			pr_info("xrdp-%s: virq=%d hwirq=%d (SPI %d) rxq=%u ring=%u\n",
				arg->name, irq, 128 + arg->rxq + 32,
				128 + arg->rxq, arg->rxq, arg->ring_id);
			if (xrdp_m3_netdev_napi_mode())
				rc = request_irq(irq, xrdp_m3_r34_irq_hard,
						 IRQF_SHARED, arg->name, arg);
			else
				rc = request_threaded_irq(irq,
							  xrdp_m3_r34_irq_hard,
							  xrdp_m3_r34_irq_thread,
							  IRQF_SHARED | IRQF_ONESHOT,
							  arg->name, arg);
			if (rc) {
				pr_err("xrdp_m3: request IRQ(%s=%d) failed: %d\n",
				       arg->name, irq, rc);
				arg->irq = -1;
				continue;
			}
			arg->irq_ok = true;
			bits |= arg->bit;
		}
		if (bits != (xrdp_m3_r34_args[0].bit | xrdp_m3_r34_args[1].bit)) {
			pr_err("xrdp_m3: ring34 IRQ setup incomplete bits=%#x; rolling back\n",
			       bits);
			for (i = 0; i < 2; i++) {
				struct xrdp_m3_r34_arg *arg = &xrdp_m3_r34_args[i];

				if (arg->irq_ok) {
					xrdp_m3_ier_modify(0, arg->bit, NULL);
					ag_drv_ubus_slv_rnr_intr_ctrl_isr_set(arg->bit);
					free_irq(arg->irq, arg);
				}
				arg->irq_ok = false;
				arg->irq = -1;
				arg->masked = false;
			}
			xrdp_m3_ier_modify(0, 1u << M3_RXQ, NULL);
			ag_drv_ubus_slv_rnr_intr_ctrl_isr_set(1u << M3_RXQ);
			free_irq(m3_irq, &ctx);
			m3_irq_ok = false;
			m3_irq = -1;
			return -EIO;
		}
		ag_drv_ubus_slv_rnr_intr_ctrl_isr_set(bits);
		rc = xrdp_m3_ier_modify(bits, 0, &ier);
		ag_drv_ubus_slv_rnr_intr_ctrl_ier_get(&ier);
		ag_drv_ubus_slv_rnr_intr_ctrl_isr_get(&isr);
		pr_info("xrdp_m3: ring34 irq setup done rx3=%d rx4=%d bits=%#x rc=%d ier=%#x isr=%#x\n",
			xrdp_m3_r34_args[0].irq, xrdp_m3_r34_args[1].irq,
			bits, rc, ier, isr);
		if (rc) {
			pr_err("xrdp_m3: ring34 IER enable failed rc=%d\n", rc);
			return rc;
		}
	}
	if (recycle_rings && stage == 3)
		xrdp_m3_rec_irq_setup();
	return rc;
}

static void xrdp_m3_cdly_workfn(struct work_struct *work)
{
	int rc;

	if (!READ_ONCE(m3_cdly_pending) || READ_ONCE(m3_cdly_stop))
		return;
	WRITE_ONCE(m3_cdly_pending, false);
	pr_info("xrdp_m3: CDLY fired after %u ms, running init_flow_vport\n", CDLY);
	rc = xrdp_m3_init_flow_vport();
	pr_info("xrdp_m3: CDLY init_flow_vport rc=%d\n", rc);
	WRITE_ONCE(m3_cdly_stop, true);
}

static void xrdp_m3_cdly_cancel(void)
{
	WRITE_ONCE(m3_cdly_stop, true);
	WRITE_ONCE(m3_cdly_pending, false);
	cancel_delayed_work_sync(&xrdp_m3_cdly_dwork);
}

static int run_m3_rx(void)
{
	int rc;

	pr_info("xrdp_m3: starting CPU RX setup (rxq=%u data_entries=%u feed_entries=%d fallback=8192/4096/2048/1024)\n",
		M3_RXQ, M3_DATA_ENTRIES, feed_entries);
	if (arl_learn && !g_arl_learn_wq) {
		xrdp_m3_arl_stop = false;
		g_arl_learn_wq = alloc_ordered_workqueue("xrdp_m3_arl", 0);
		if (!g_arl_learn_wq) {
			xrdp_m3_arl_stop = true;
			pr_err("xrdp_m3: arl_learn: alloc_ordered_workqueue failed\n");
			return -ENOMEM;
		}
		INIT_WORK(&g_arl_learn_work, xrdp_m3_arl_learn_workfn);
		pr_info("xrdp_m3: arl_learn=1: software SA learn armed (ordered workqueue; learn on CPU-trapped RX; vid from 802.1Q or 0; SA action FWD)\n");
	}
	if (CDLY > 0 && stage == 3) {
		rc = xrdp_m3_init_tables();
		if (rc)
			return rc;
		rc = xrdp_m3_create_rings();
		if (rc)
			return rc;
		rc = xrdp_m3_irq_setup();
		if (rc)
			return rc;
		WRITE_ONCE(m3_cdly_stop, false);
		WRITE_ONCE(m3_cdly_pending, true);
		if (!schedule_delayed_work(&xrdp_m3_cdly_dwork,
					   msecs_to_jiffies(CDLY))) {
			WRITE_ONCE(m3_cdly_pending, false);
			WRITE_ONCE(m3_cdly_stop, true);
			pr_warn("xrdp_m3: CDLY=%u ms delayed work already pending/failed; running init_flow_vport now\n",
				CDLY);
			rc = xrdp_m3_init_flow_vport();
			if (rc)
				return rc;
			pr_info("xrdp_m3: CPU RX ready (trap=ACTION_TRAP on all vports, TC->RXQ0, IRQ armed)\n");
			return 0;
		}
		pr_info("xrdp_m3: CDLY=%u ms: init_tables/create_rings/irq_setup done; init_flow_vport deferred\n",
			CDLY);
		return 0;
	}
	rc = xrdp_m3_init_flow_vport();
	if (rc)
		return rc;
	rc = xrdp_m3_init_tables();
	if (rc)
		return rc;
	rc = xrdp_m3_create_rings();
	if (rc)
		return rc;
	rc = xrdp_m3_irq_setup();
	if (rc)
		return rc;
	pr_info("xrdp_m3: CPU RX ready (trap=ACTION_TRAP on all vports, TC->RXQ0, IRQ armed)\n");
	return 0;
}

static int xrdp_m3_mac_dev_init(struct xrdp_m3_mac_dev *dev)
{
	if (!dev->mac_drv->init)
		return 0;
	return dev->mac_drv->init(dev);
}

static int xrdp_m3_mac_dev_enable(struct xrdp_m3_mac_dev *dev)
{
	if (!dev->mac_drv->enable)
		return 0;
	return dev->mac_drv->enable(dev);
}

static int xrdp_m3_mac_dev_disable(struct xrdp_m3_mac_dev *dev)
{
	if (!dev->mac_drv->disable)
		return 0;
	return dev->mac_drv->disable(dev);
}

static int xrdp_m3_mac_dev_cfg_get(struct xrdp_m3_mac_dev *dev,
				   struct xrdp_m3_mac_cfg *cfg)
{
	if (!dev->mac_drv->cfg_get)
		return 0;
	return dev->mac_drv->cfg_get(dev, cfg);
}

static int xrdp_m3_mac_dev_cfg_set(struct xrdp_m3_mac_dev *dev,
				   struct xrdp_m3_mac_cfg *cfg)
{
	if (!dev->mac_drv->cfg_set)
		return 0;
	return dev->mac_drv->cfg_set(dev, cfg);
}

static int xrdp_m3_mac_dev_pause_set(struct xrdp_m3_mac_dev *dev,
				     int rx_enable, int tx_enable,
				     char *src_addr)
{
	if (!dev->mac_drv->pause_set)
		return 0;
	return dev->mac_drv->pause_set(dev, rx_enable, tx_enable, src_addr);
}

static int xrdp_m3_mac_dev_stats_get(struct xrdp_m3_mac_dev *dev,
				     struct xrdp_m3_mac_stats *stats)
{
	if (!dev->mac_drv->stats_get)
		return 0;
	return dev->mac_drv->stats_get(dev, stats);
}

static int xrdp_m3_mac_dev_mtu_set(struct xrdp_m3_mac_dev *dev, int mtu)
{
	if (!dev->mac_drv->mtu_set)
		return 0;
	return dev->mac_drv->mtu_set(dev, mtu);
}

static int xrdp_m3_mac_dev_eee_set(struct xrdp_m3_mac_dev *dev, int enable)
{
	if (!dev->mac_drv->eee_set)
		return 0;
	return dev->mac_drv->eee_set(dev, enable);
}

/* boardparms.h:996: MAC_IF_GMII = (3 << MAC_IFACE_S), MAC_IFACE_S = 23. */
#define XRD_MAC_IF_GMII	(3u << 23)
/* boardparms.h:1008: MAC_IF_XFI = (13 << MAC_IFACE_S), MAC_IFACE_S = 23. */
#define XRD_MAC_IF_XFI	(13u << 23)

static const char *xrdp_m3_phy_speed_str(phy_speed_t speed)
{
	switch (speed) {
	case PHY_SPEED_10: return "10";
	case PHY_SPEED_100: return "100";
	case PHY_SPEED_1000: return "1000";
	case PHY_SPEED_2500: return "2500";
	case PHY_SPEED_5000: return "5000";
	case PHY_SPEED_10000: return "10000";
	default: return "unknown";
	}
}

static const char *xrdp_m3_phy_duplex_str(phy_duplex_t duplex)
{
	switch (duplex) {
	case PHY_DUPLEX_HALF: return "half";
	case PHY_DUPLEX_FULL: return "full";
	default: return "unknown";
	}
}

static void xrdp_m3_phy_dump_mdio(phy_dev_t *phy, int port, const char *tag)
{
	static const u16 regs[] = { 0, 1, 9, 10 };
	unsigned int i;
	u16 aux = 0;
	int arc;

	for (i = 0; i < ARRAY_SIZE(regs); i++) {
		u16 val = 0;
		int rc = phy_dev_read(phy, regs[i], &val);

		pr_info("xrdp-m3: PHY port=%d addr=%u MDIO %s reg%u rc=%d val=%#06x\n",
			port, (unsigned int)phy->addr, tag, regs[i], rc, val);
	}
	/* PH2: AUXSTAT (0x19) is what the EGPHY BCM read_status path checks. */
	arc = phy_dev_read(phy, 0x19, &aux);
	pr_info("xrdp-m3: PHY port=%d addr=%u MDIO %s reg25(0x19/AUXSTAT) rc=%d val=%#06x\n",
		port, (unsigned int)phy->addr, tag, arc, aux);
}

/*
 * p191: EXT3 _phy_read_status() can return rc=0 with link=1 but
 * speed/duplex=UNKNOWN (garbage/register value before firmware upload, or
 * unsupported mode 5/7).  Treat that as "no valid link" so bring-up stays
 * pending, carrier stays off and the async watcher keeps polling until a real
 * link+speed+duplex appears.
 */
static bool xrdp_m3_phy_link_valid(const phy_dev_t *phy)
{
	return phy && phy->link && phy->speed != PHY_SPEED_UNKNOWN &&
	       phy->duplex != PHY_DUPLEX_UNKNOWN;
}

static void xrdp_m3_phy_poll(phy_dev_t *phy, int port, int rounds,
			     int interval_ms, int *last_rc)
{
	int i, rc;
	int prev_link = -1, prev_speed = -1, prev_duplex = -1, prev_rc = -1;

	if (rounds <= 0) {
		pr_info("xrdp-m3: PHY port=%d addr=%u poll skipped (phy_poll=%d phy_wait_ms=%d)\n",
			port, (unsigned int)phy->addr, phy_poll, phy_wait_ms);
		return;
	}
	for (i = 0; i < rounds; i++) {
		bool log_it;

		rc = phy_dev_read_status(phy);
		if (last_rc)
			*last_rc = rc;
		log_it = diag ||
			 (int)phy->link != prev_link ||
			 (int)phy->speed != prev_speed ||
			 (int)phy->duplex != prev_duplex ||
			 rc != prev_rc;
		if (log_it)
			pr_info("xrdp-m3: PHY port=%d addr=%u poll[%d] rc=%d link=%d speed=%s duplex=%s\n",
				port, (unsigned int)phy->addr, i, rc,
				phy->link,
				xrdp_m3_phy_speed_str(phy->speed),
				xrdp_m3_phy_duplex_str(phy->duplex));
		prev_link = (int)phy->link;
		prev_speed = (int)phy->speed;
		prev_duplex = (int)phy->duplex;
		prev_rc = rc;
		if (rc || xrdp_m3_phy_link_valid(phy))
			return;
		msleep(interval_ms > 0 ? interval_ms : 100);
	}
}

/*
 * Internal 6858 EGPHY framework init: phy_drivers_set()/phy_driver_init()
 * are global and run once before per-port phy_dev_add()/phy_dev_init().
 * bcm_lport_phys exports the full phy_drv
 * framework (phy_drv.c, phy_drv_mii.c, phy_drv_brcm.c, phy_drv_6858_egphy.c,
 * bus_drv_6858.c) but mac_drv_lport.c never calls phy_drivers_set()/
 * phy_driver_init()/phy_dev_add()/phy_dev_init(); without this the LPORT/XLMAC
 * is up but MDIO link negotiation never starts.  Non-fatal to LPORT/RX.
 */
static void xrdp_m3_phy_drivers_init(void)
{
	int rc, erc = 0;
	bus_drv_t *bus;
	phy_dev_t *e3 = NULL;

	rc = phy_drivers_set();
	pr_info("xrdp-m3: PHY phy_drivers_set() rc=%d (nonzero: some drivers already set)\n",
		rc);
	rc = phy_driver_init(PHY_TYPE_6858_EGPHY);
	pr_info("xrdp-m3: PHY phy_driver_init(EGPHY) rc=%d\n", rc);
	/*
	 * P1 (m8l1w2): port 4 (LAN1 5G, XFI, BCM54991L EXT3 at C45 addr 0x1e).
	 * phy_driver_init() runs the vendor EXT3 init: _phy_drv_init() ->
	 * _phy_cfg(enabled_phys) -> _firmware_load_blackfin() (294720-byte
	 * firmware upload via C45).  It needs phy_drv_ext3.bus_drv set first
	 * (bp_parse_phy_driver does that in enet) and the device added so that
	 * _phy_dev_add() sets enabled_phys bit 30.  Must run after
	 * lport_init_driver() (LPORT MDIO/SerDes up) and only once per load.
	 */
	if (lport_ports & BIT(4)) {
		e3 = phy_dev_add(PHY_TYPE_EXT3, 0x1e, NULL);
		pr_info("xrdp-m3: PHY EXT3 phy_dev_add(addr=0x1e) -> %s\n",
			e3 ? "ok" : "NULL");
		if (!e3)
			e3 = phy_dev_get(PHY_TYPE_EXT3, 0x1e);
		bus = bus_drv_get(BUS_TYPE_6858_LPORT);
		if (e3 && bus) {
			e3->phy_drv->bus_drv = bus;
			erc = phy_driver_init(PHY_TYPE_EXT3);
			pr_info("xrdp-m3: PHY EXT3 phy_driver_init rc=%d (firmware upload)\n",
				erc);
		} else {
			pr_err("xrdp-m3: PHY EXT3 init skipped (phy=%s bus=%s)\n",
			       e3 ? "ok" : "NULL", bus ? "ok" : "NULL");
		}
	}
}

static int xrdp_m3_phy_bringup(int port, phy_dev_t **out_phy)
{
	phy_dev_t *phy;
	bus_drv_t *bus;
	unsigned int addr;
	unsigned int meta;
	phy_type_t ptype = PHY_TYPE_6858_EGPHY;
	phy_mii_type_t mii = PHY_MII_TYPE_GMII;
	bool is_ext3 = (port == 4);
	int rc, status_rc = -EIO;

	if (out_phy)
		*out_phy = NULL;
	if (!phy_init)
		return 0;
	if (is_ext3) {
		addr = 0x1e;
		meta = XRD_MAC_IF_XFI;
		ptype = PHY_TYPE_EXT3;
		mii = PHY_MII_TYPE_XFI;
	} else {
		addr = port + 1;
		meta = XRD_MAC_IF_GMII;
	}
	pr_info("xrdp-m3: PHY bring-up start port=%d addr=%u type=%s mii=%s\n",
		port, addr, is_ext3 ? "EXT3(10)" : "EGPHY(5)",
		is_ext3 ? "XFI(7)" : "GMII(3)");

	if (is_ext3) {
		/* EXT3 device was added + firmware-uploaded in
		 * xrdp_m3_phy_drivers_init(); do not re-init the driver. */
		phy = phy_dev_get(ptype, addr);
		if (!phy)
			pr_err("xrdp-m3: PHY port=%d addr=%u EXT3 phy_dev_get -> NULL\n",
			       port, addr);
	} else {
		phy = phy_dev_add(ptype, addr, NULL);
		if (!phy) {
			phy = phy_dev_get(ptype, addr);
			pr_info("xrdp-m3: PHY port=%d addr=%u phy_dev_add -> NULL, phy_dev_get -> %s\n",
				port, addr, phy ? "found" : "NULL");
		}
	}
	if (!phy) {
		pr_err("xrdp-m3: PHY port=%d addr=%u not created (%s driver missing?)\n",
			port, addr, is_ext3 ? "EXT3" : "EGPHY");
		return -ENODEV;
	}
	if (out_phy)
		*out_phy = phy;

	phy->mii_type = mii;
	phy->meta_id = addr | meta;
	bus = bus_drv_get(BUS_TYPE_6858_LPORT);
	pr_info("xrdp-m3: PHY dev=%px port=%d addr=%u mii=%u meta_id=%#x bus=%s\n",
		phy, port, (unsigned int)phy->addr, (unsigned int)phy->mii_type,
		phy->meta_id, bus ? "6858_LPORT" : "NULL");
	if (!bus) {
		pr_err("xrdp-m3: PHY bus_drv_get(6858_LPORT) returned NULL\n");
		return -ENODEV;
	}
	phy->phy_drv->bus_drv = bus;

	/* EXT3 is clause-45 only (no c22 .read): the EGPHY c22 dump would only
	 * issue invalid C22 transactions on addr 0x1e. */
	if (!is_ext3)
		xrdp_m3_phy_dump_mdio(phy, port, "before");
	rc = phy_dev_init(phy);
	pr_info("xrdp-m3: PHY port=%d addr=%u phy_dev_init pass1 rc=%d\n",
		port, (unsigned int)phy->addr, rc);
	if (phy_poll > 0) {
		msleep(phy_poll_interval_ms);
		xrdp_m3_phy_poll(phy, port, phy_poll, phy_poll_interval_ms,
				 &status_rc);
	} else {
		xrdp_m3_phy_poll(phy, port, 0, phy_poll_interval_ms,
				 &status_rc);
	}
	/*
	 * PH2: the old pass2 phy_dev_init() re-ran mii_init() (BMCR reset),
	 * restarting autoneg and throwing away the first wait window.  Init
	 * runs exactly once now; if link is still 0 the async watcher keeps
	 * polling for up to phy_wait_ms and applies link_cfg on link-up.
	 */
	phy_dev_print_status(phy);
	if (!is_ext3)
		xrdp_m3_phy_dump_mdio(phy, port, "after");
	pr_info("xrdp-m3: PHY port=%d addr=%u rc=%d status_rc=%d link=%d speed=%s duplex=%s (pass2 removed; async_wait=%s)\n",
		port, (unsigned int)phy->addr, rc, status_rc, phy->link,
		xrdp_m3_phy_speed_str(phy->speed),
		xrdp_m3_phy_duplex_str(phy->duplex),
		(phy_poll > 0 && phy_wait_ms > 0) ? "armed" : "disabled");
	return rc;
}

/*
 * XLMAC registers live in the LPORT window at +0x400*port (ports 0..3) or
 * +0x2000+0x400*(port-4) (ports 4..7).  RX_MAX_SIZE is a 14-bit field at
 * offset 0x40 of the 64-bit XLMAC register; its low 32 bits are directly
 * readable, and the field fits in those bits.  Read-only, no AG export needed.
 */
static u32 xrdp_m3_xlmac_rx_max_size_read(int port)
{
	unsigned long base = bcm_io_block_address[LPORT_IDX];
	unsigned long off;
	u32 lo;

	if (!base || port < 0 || port >= 8)
		return 0;
	off = (port < 4) ? (unsigned long)port * 0x400 :
			  0x2000 + (unsigned long)(port - 4) * 0x400;
	lo = readl((void __iomem *)(base + off + 0x40));
	return lo & 0x3fff;
}

static int xrdp_m3_mac_speed_from_phy(phy_speed_t speed)
{
	switch (speed) {
	case PHY_SPEED_10: return XRD_MAC_SPEED_10;
	case PHY_SPEED_100: return XRD_MAC_SPEED_100;
	case PHY_SPEED_1000: return XRD_MAC_SPEED_1000;
	case PHY_SPEED_2500: return XRD_MAC_SPEED_2500;
	case PHY_SPEED_5000: return XRD_MAC_SPEED_5000;
	case PHY_SPEED_10000: return XRD_MAC_SPEED_10000;
	default: return XRD_MAC_SPEED_UNKNOWN;
	}
}

/*
 * Equivalent of enet impl7 set_mac_cfg_by_phy() (enet.c:178-219): run only
 * when the PHY reports link=1.  LPORT cfg_get returns -1 for 1000BASE-T, so
 * its return value is logged but deliberately ignored; the PHY-derived speed
 * and duplex always overwrite mac_cfg before cfg_set().
 */
static int xrdp_m3_lport_link_cfg(int port, struct xrdp_m3_mac_dev *dev,
				  phy_dev_t *phy)
{
	struct xrdp_m3_mac_cfg cfg;
	int rc, rc_get, ret = 0, new_speed, new_duplex;

	if (!dev || !phy)
		return -EINVAL;
	if (!xrdp_m3_phy_link_valid(phy)) {
		pr_info("xrdp-m3: LINKCFG port=%d skipped: PHY link=%d speed=%s duplex=%s (need valid link+speed+duplex; pending async link wait)\n",
			port, phy->link, xrdp_m3_phy_speed_str(phy->speed),
			xrdp_m3_phy_duplex_str(phy->duplex));
		return -EAGAIN;
	}

	memset(&cfg, 0, sizeof(cfg));
	rc = xrdp_m3_mac_dev_disable(dev);
	pr_info("xrdp-m3: LINKCFG port=%d disable rc=%d\n", port, rc);
	if (rc && !ret)
		ret = rc;

	rc_get = xrdp_m3_mac_dev_cfg_get(dev, &cfg);
	pr_info("xrdp-m3: LINKCFG port=%d cfg_get rc=%d (ignored) old speed=%d duplex=%d\n",
		port, rc_get, cfg.speed, cfg.duplex);

	new_speed = xrdp_m3_mac_speed_from_phy(phy->speed);
	new_duplex = phy->duplex == PHY_DUPLEX_FULL ? XRD_MAC_DUPLEX_FULL :
						    XRD_MAC_DUPLEX_HALF;
	cfg.speed = new_speed;
	cfg.duplex = new_duplex;
	rc = xrdp_m3_mac_dev_cfg_set(dev, &cfg);
	pr_info("xrdp-m3: LINKCFG port=%d cfg_set speed=%d(%s) duplex=%d(%s) rc=%d\n",
		port, cfg.speed, xrdp_m3_phy_speed_str(phy->speed),
		cfg.duplex, xrdp_m3_phy_duplex_str(phy->duplex), rc);
	if (rc && !ret)
		ret = rc;

	{
		u8 sa[6];

		if (xrdp_m3_netdev_lport_mac(port, sa))
			memcpy(sa, tx.src_mac, 6);
		rc = xrdp_m3_mac_dev_pause_set(dev, phy->pause_rx, phy->pause_tx,
					       (char *)sa);
		pr_info("xrdp-m3: LINKCFG port=%d pause_set rx=%d tx=%d src=%pM rc=%d\n",
			port, phy->pause_rx, phy->pause_tx, sa, rc);
	}
	if (rc && !ret)
		ret = rc;

	rc = xrdp_m3_mac_dev_enable(dev);
	pr_info("xrdp-m3: LINKCFG port=%d enable rc=%d xlmac_rx_max_size=%u\n",
		port, rc, xrdp_m3_xlmac_rx_max_size_read(port));
	if (rc && !ret)
		ret = rc;

	pr_info("xrdp-m3: LINKCFG port=%d done rc=%d\n", port, ret);
	if (ret)
		pr_err("xrdp-m3: LINKCFG port=%d FAILED rc=%d (see disable/cfg_set/pause_set/enable lines above)\n",
			port, ret);
	return ret;
}

/* PH2: retry link_cfg after link-up before declaring failure. */
static int xrdp_m3_link_cfg_retry(int port, struct xrdp_m3_mac_dev *dev,
				  phy_dev_t *phy)
{
	int attempt, rc = 0;

	for (attempt = 1; attempt <= 3; attempt++) {
		rc = xrdp_m3_lport_link_cfg(port, dev, phy);
		if (!rc)
			return 0;
		pr_err("xrdp-m3: LINKCFG port=%d attempt %d/3 failed rc=%d (%s)\n",
			port, attempt, rc,
			rc == -EAGAIN ? "PHY link=0" : "mac disable/cfg_set/pause_set/enable error");
		if (rc == -EAGAIN || attempt == 3)
			break;
		msleep(phy_poll_interval_ms);
	}
	return rc;
}

static void xrdp_m3_phy_watch_workfn(struct work_struct *work)
{
	struct xrdp_m3_phy_watch *w =
		container_of(work, struct xrdp_m3_phy_watch, dwork.work);
	u64 elapsed_ms;
	u16 aux = 0;
	int rc, rc_st, arc;

	if (!w->active || !w->phy || READ_ONCE(xrdp_m3_phy_watch_stop))
		return;
	rc_st = phy_dev_read_status(w->phy);
	arc = phy_dev_read(w->phy, 0x19, &aux);
	w->polls++;
	elapsed_ms = (ktime_get_ns() - w->start_ns) / 1000000ULL;
	if (xrdp_m3_phy_link_valid(w->phy)) {
		pr_info("xrdp-m3: EGPHY port=%u addr=%u Link Up polls=%u elapsed_ms=%llu speed=%s duplex=%s pause rx=%d tx=%d read_status_rc=%d AUXSTAT19=%#06x(rc=%d)\n",
			w->port, (unsigned int)w->phy->addr, w->polls,
			elapsed_ms,
			xrdp_m3_phy_speed_str(w->phy->speed),
			xrdp_m3_phy_duplex_str(w->phy->duplex),
			w->phy->pause_rx, w->phy->pause_tx, rc_st, aux, arc);
		phy_dev_print_status(w->phy);
		rc = xrdp_m3_link_cfg_retry((int)w->port, w->dev, w->phy);
		if (rc) {
			atomic_set(&g_phy_linkcfg_rc, rc);
			pr_err("xrdp-m3: EGPHY port=%u addr=%u Link Up but LINKCFG FAILED rc=%d after retries; reboot restores LPORT\n",
				w->port, (unsigned int)w->phy->addr, rc);
			xrdp_m3_netdev_link_update((int)w->port, false);
			w->active = false;
			return;
		}
		atomic_set(&g_phy_link_up, 1);
		atomic_set(&g_phy_linkcfg_rc, 0);
		xrdp_m3_netdev_link_update((int)w->port, true);
		pr_info("xrdp-m3: EGPHY port=%u addr=%u Link Up + LINKCFG done rc=0 speed=%s duplex=%s pause rx=%d tx=%d xlmac_rx_max_size=%u\n",
			w->port, (unsigned int)w->phy->addr,
			xrdp_m3_phy_speed_str(w->phy->speed),
			xrdp_m3_phy_duplex_str(w->phy->duplex),
			w->phy->pause_rx, w->phy->pause_tx,
			xrdp_m3_xlmac_rx_max_size_read((int)w->port));
		w->active = false;
		return;
	}
	if (elapsed_ms >= (u64)phy_wait_ms) {
		atomic_set(&g_phy_linkcfg_rc, -ETIMEDOUT);
		pr_err("xrdp-m3: EGPHY port=%u addr=%u Link Down: async wait timeout elapsed_ms=%llu polls=%u wait_ms=%d last_read_status_rc=%d AUXSTAT19=%#06x(rc=%d); reboot restores LPORT\n",
			w->port, (unsigned int)w->phy->addr, elapsed_ms,
			w->polls, phy_wait_ms, rc_st, aux, arc);
		xrdp_m3_netdev_link_update((int)w->port, false);
		w->active = false;
		return;
	}
	if (w->polls == 1 || (w->polls % 50) == 0)
		pr_info("xrdp-m3: EGPHY port=%u addr=%u Link Down poll=%u elapsed_ms=%llu read_status_rc=%d AUXSTAT19=%#06x(rc=%d) wait_ms=%d\n",
			w->port, (unsigned int)w->phy->addr, w->polls,
			elapsed_ms, rc_st, aux, arc, phy_wait_ms);
	schedule_delayed_work(&w->dwork, msecs_to_jiffies(phy_poll_interval_ms));
}

static int xrdp_m3_phy_watch_start(int port, struct xrdp_m3_mac_dev *dev,
				   phy_dev_t *phy)
{
	struct xrdp_m3_phy_watch *w;

	if (port < 0 || port >= XRD_LPORT_PORT_NUM || !dev || !phy)
		return -EINVAL;
	w = &xrdp_m3_phy_watch[port];
	cancel_delayed_work_sync(&w->dwork);
	w->port = (unsigned int)port;
	w->dev = dev;
	w->phy = phy;
	w->start_ns = ktime_get_ns();
	w->polls = 0;
	w->active = true;
	WRITE_ONCE(xrdp_m3_phy_watch_stop, false);
	schedule_delayed_work(&w->dwork,
			      msecs_to_jiffies(phy_poll_interval_ms));
	pr_info("xrdp-m3: EGPHY port=%d addr=%u Link Down: async wait armed wait_ms=%d interval_ms=%d\n",
		port, (unsigned int)phy->addr, phy_wait_ms,
		phy_poll_interval_ms);
	return 0;
}

/*
 * Bring up LPORT/XLMAC/PHY via bcm_lport_phys exports.  This initializes
 * port0..3 (lport_ports bitmask) with PORT_GPHY mux, runs lport_init_driver()
 * through mac_driver_init(MAC_TYPE_LPORT), then init+enable each port.
 * Requires bcm_lport_phys.ko to be loaded first (modpost dependency).
 * lport_init_driver() is NOT reversible by mac_dev_del/rmmod: reboot restores.
 */
/* P1 (m8l1w2): port 4 = LAN1 5G (XFI serdes, BCM54991L EXT3); ports 0..3 = RGMII GPHY. */
static unsigned long xrdp_m3_port_mux(int port)
{
	return port == 4 ? XRD_LPORT_MUX_XFI : XRD_LPORT_MUX_GPHY;
}

static int xrdp_m3_lport_bringup(void)
{
	struct xrdp_m3_mac_dev *devs[XRD_LPORT_PORT_NUM] = {};
	struct xrdp_m3_mac_dev *first = NULL;
	bool enabled_ports[XRD_LPORT_PORT_NUM] = {};
	int i, rc, ret = 0, added = 0, enabled = 0;

	if (!lport_ports) {
		pr_info("xrdp_m3: lport bring-up skipped (lport_ports=0)\n");
		return 0;
	}
	pr_info("xrdp_m3: ===== LPORT bring-up start (lport_ports=0x%x, mux=GPHY 0..3 / XFI port4) =====\n",
		lport_ports);
	rc = mac_drivers_set();
	pr_info("xrdp_m3: lport: mac_drivers_set() rc=%d\n", rc);
	if (rc) {
		pr_err("xrdp_m3: ===== LPORT bring-up FAILED at mac_drivers_set rc=%d =====\n", rc);
		return rc;
	}

	for (i = 0; i < XRD_LPORT_PORT_NUM; i++) {
		if (!(lport_ports & BIT(i)))
			continue;
		devs[i] = mac_dev_add(XRD_MAC_TYPE_LPORT, i,
				      (void *)(unsigned long)xrdp_m3_port_mux(i));
		pr_info("xrdp_m3: lport: mac_dev_add(LPORT=%d, port=%d, mux=%lu %s) -> %s rc=%d\n",
			XRD_MAC_TYPE_LPORT, i, xrdp_m3_port_mux(i),
			xrdp_m3_port_mux(i) == XRD_LPORT_MUX_XFI ? "XFI" : "GPHY",
			devs[i] ? "ok" : "NULL", devs[i] ? 0 : -ENODEV);
		if (!devs[i]) {
			ret = -ENODEV;
			goto err_devs;
		}
		xrdp_m3_lport_devs[i] = devs[i];
		if (!first)
			first = devs[i];
		added++;
	}

	rc = mac_driver_init(XRD_MAC_TYPE_LPORT);
	pr_info("xrdp_m3: lport: mac_driver_init(LPORT) rc=%d (lport_init_driver logs MDIO!/MSBUS!/SERDES!/XLMAC!/QEGPHY!/RGMII!/LED!)\n",
		rc);
	if (rc) {
		ret = rc;
		goto err_devs;
	}
	/* mac_driver_init() also returns 0 when no driver was registered. */
	if (!first || !first->mac_drv || !first->mac_drv->initialized) {
		pr_err("xrdp_m3: lport: mac_driver_init returned 0 but LPORT driver is not initialized\n");
		ret = -ENODEV;
		goto err_devs;
	}
	pr_info("xrdp_m3: lport: LPORT mac_drv initialized=1 (XLMAC/PHY init done)\n");

	for (i = 0; i < XRD_LPORT_PORT_NUM; i++) {
		u32 mtu_before, mtu_after;

		if (!devs[i])
			continue;
		rc = xrdp_m3_mac_dev_init(devs[i]);
		pr_info("xrdp_m3: lport: mac_dev_init(port=%d) rc=%d\n", i, rc);
		if (rc && !ret)
			ret = rc;
		mtu_before = xrdp_m3_xlmac_rx_max_size_read(i);
		rc = xrdp_m3_mac_dev_eee_set(devs[i], 0);
		pr_info("xrdp_m3: lport: mac_dev_eee_set(port=%d, enable=0) rc=%d\n",
			i, rc);
		if (rc && !ret)
			ret = rc;
		rc = xrdp_m3_mac_dev_mtu_set(devs[i], mtu_size);
		mtu_after = xrdp_m3_xlmac_rx_max_size_read(i);
		pr_info("xrdp_m3: lport: mac_dev_mtu_set(port=%d, mtu=%d) rc=%d xlmac_rx_max_size=%u->%u%s\n",
			i, mtu_size, rc, mtu_before, mtu_after,
			mtu_after == (u32)mtu_size ? "" : " MISMATCH");
		if (rc && !ret)
			ret = rc;
		rc = xrdp_m3_mac_dev_enable(devs[i]);
		pr_info("xrdp_m3: lport: mac_dev_enable(port=%d, rx/tx=1/1) rc=%d\n",
			i, rc);
		if (rc && !ret)
			ret = rc;
		if (!rc) {
			enabled++;
			enabled_ports[i] = true;
		}
	}

	if (phy_init && enabled) {
		xrdp_m3_phy_drivers_init();
		for (i = 0; i < XRD_LPORT_PORT_NUM; i++) {
			int prc;

			if (!enabled_ports[i])
				continue;
			xrdp_m3_phys[i] = NULL;
			prc = xrdp_m3_phy_bringup(i, &xrdp_m3_phys[i]);
			pr_info("xrdp_m3: lport: port%d PHY bring-up rc=%d (non-fatal)\n",
				i, prc);
		}
	}
	if (link_cfg) {
		for (i = 0; i < XRD_LPORT_PORT_NUM; i++) {
			int lrc;

			if (!enabled_ports[i])
				continue;
			if (!xrdp_m3_phys[i]) {
				pr_info("xrdp-m3: LINKCFG port=%d skipped: no PHY handle (phy_init=%d)\n",
					i, phy_init);
				continue;
			}
			lrc = xrdp_m3_link_cfg_retry(i, devs[i],
						     xrdp_m3_phys[i]);
			if (lrc == -EAGAIN) {
				int wrc;

				if (phy_poll > 0 && phy_wait_ms > 0) {
					wrc = xrdp_m3_phy_watch_start(
						i, devs[i], xrdp_m3_phys[i]);
					pr_info("xrdp_m3: lport: port%d link_cfg pending PHY link (async watcher rc=%d wait_ms=%d interval_ms=%d)\n",
						i, wrc, phy_wait_ms,
						phy_poll_interval_ms);
					if (wrc && !ret)
						ret = wrc;
					continue;
				}
				pr_info("xrdp-m3: LINKCFG port=%d skipped: PHY link=0 and async wait disabled (phy_poll=%d phy_wait_ms=%d)\n",
					i, phy_poll, phy_wait_ms);
				continue;
			}
			if (!lrc) {
				pr_info("xrdp-m3: EGPHY port=%d addr=%u Link Up speed=%s duplex=%s pause rx=%d tx=%d rc=0\n",
					i, (unsigned int)xrdp_m3_phys[i]->addr,
					xrdp_m3_phy_speed_str(xrdp_m3_phys[i]->speed),
					xrdp_m3_phy_duplex_str(xrdp_m3_phys[i]->duplex),
					xrdp_m3_phys[i]->pause_rx,
					xrdp_m3_phys[i]->pause_tx);
				atomic_set(&g_phy_link_up, 1);
				xrdp_m3_netdev_link_update(i, true);
			} else {
				xrdp_m3_netdev_link_update(i, false);
			}
			pr_info("xrdp_m3: lport: port%d link_cfg rc=%d (non-fatal)\n",
				i, lrc);
			if (lrc && !ret)
				ret = lrc;
		}
	}
	if (ret)
		pr_err("xrdp_m3: ===== LPORT bring-up done with errors rc=%d (added=%d enabled=%d; lport init NOT reversible) =====\n",
			ret, added, enabled);
	else
		pr_info("xrdp_m3: ===== LPORT bring-up done rc=0 (added=%d enabled=%d; lport init NOT reversible) =====\n",
			added, enabled);
	return ret;

err_devs:
	for (i = 0; i < XRD_LPORT_PORT_NUM; i++) {
		if (devs[i]) {
			mac_dev_del(devs[i]);
			xrdp_m3_lport_devs[i] = NULL;
			xrdp_m3_phys[i] = NULL;
		}
	}
	pr_err("xrdp_m3: ===== LPORT bring-up FAILED rc=%d (added=%d cleaned up) =====\n",
		ret, added);
	return ret;
}

/*
 * Read-only diagnostics (M7 task-12).  Every helper below only issues
 * register/table reads (AG *_get, mac_dev stats_get, readl, RDD *_READ_G);
 * nothing here writes hardware or software tables.
 */
static void xrdp_m3_diag_lport_stats(void)
{
	int i;

	for (i = 0; i < XRD_LPORT_PORT_NUM; i++) {
		struct xrdp_m3_mac_dev *dev = xrdp_m3_lport_devs[i];
		struct xrdp_m3_mac_stats st;
		int rc;

		if (!dev) {
			pr_info("xrdp-m3: DIAG lport[%d] no mac_dev handle in this load (run stage3 in this module load for stats_get)\n",
				i);
			continue;
		}
		memset(&st, 0, sizeof(st));
		rc = xrdp_m3_mac_dev_stats_get(dev, &st);
		pr_info("xrdp-m3: DIAG lport[%d] stats rc=%d rx_pkt=%llu rx_byte=%llu rx_uc=%llu rx_mc=%llu rx_bc=%llu rx_fcs=%llu rx_ovfl=%llu rx_under=%llu rx_over=%llu rx_jabber=%llu rx_fifo=%llu rx_drop=%llu\n",
			i, rc,
			(unsigned long long)st.rx_packet,
			(unsigned long long)st.rx_byte,
			(unsigned long long)st.rx_unicast_packet,
			(unsigned long long)st.rx_multicast_packet,
			(unsigned long long)st.rx_broadcast_packet,
			(unsigned long long)st.rx_fcs_error,
			(unsigned long long)st.rx_overflow,
			(unsigned long long)st.rx_undersize_packet,
			(unsigned long long)st.rx_oversize_packet,
			(unsigned long long)st.rx_jabber,
			(unsigned long long)st.rx_fifo_errors,
			(unsigned long long)st.rx_dropped);
		pr_info("xrdp-m3: DIAG lport[%d] stats tx_pkt=%llu tx_byte=%llu tx_uc=%llu tx_mc=%llu tx_bc=%llu tx_fcs=%llu tx_err=%llu tx_fifo=%llu tx_drop=%llu\n",
			i,
			(unsigned long long)st.tx_packet,
			(unsigned long long)st.tx_byte,
			(unsigned long long)st.tx_unicast_packet,
			(unsigned long long)st.tx_multicast_packet,
			(unsigned long long)st.tx_broadcast_packet,
			(unsigned long long)st.tx_fcs_error,
			(unsigned long long)st.tx_error,
			(unsigned long long)st.tx_fifo_errors,
			(unsigned long long)st.tx_dropped);
	}
}

static void xrdp_m3_diag_xlif_rx(void)
{
	unsigned int i;

	for (i = 0; i < 8; i++) {
		bdmf_boolean disabled = 0, oflw = 0, err = 0;
		int rc1, rc2, rc3;

		rc1 = ag_drv_xlif_rx_if_if_dis_get(i, &disabled);
		rc2 = ag_drv_xlif_rx_if_oflw_flag_get(i, &oflw);
		rc3 = ag_drv_xlif_rx_if_err_flag_get(i, &err);
		pr_info("xrdp-m3: DIAG xlif_rx_if[%u] if_dis=%u(rc=%d) oflw=%u(rc=%d) err=%u(rc=%d)\n",
			i, (unsigned)disabled, rc1, (unsigned)oflw, rc2,
			(unsigned)err, rc3);
	}
}

static void xrdp_m3_diag_bbh_rx(void)
{
	unsigned int i;

	/* LAN BBH ids 0..7; BBH_ID_PON(8) is outside the XRDP remap window. */
	for (i = BBH_ID_FIRST; i <= BBH_ID_LAST_XLMAC; i++) {
		bbh_rx_config cfg;
		bdmf_boolean pkten = 0, sbpmen = 0;
		int rc_cfg, rc_en;

		memset(&cfg, 0, sizeof(cfg));
		rc_cfg = drv_bbh_rx_configuration_get(i, &cfg);
		rc_en = ag_drv_bbh_rx_general_configuration_enable_get(i,
								   &pkten, &sbpmen);
		pr_info("xrdp-m3: DIAG bbh_rx[%u] pkten=%u sbpmen=%u(rc_en=%d) cfg_rc=%d disp_bb=%u sbpm_bb=%u viq=%u/%u sop=%u flowth=%u pkt_max=%u/%u/%u/%u\n",
			i, (unsigned)pkten, (unsigned)sbpmen, rc_en, rc_cfg,
			(unsigned)cfg.disp_bb_id, (unsigned)cfg.sbpm_bb_id,
			(unsigned)cfg.normal_viq, (unsigned)cfg.excl_viq,
			(unsigned)cfg.sop_offset, (unsigned)cfg.per_flow_th,
			(unsigned)cfg.max_pkt_size[0],
			(unsigned)cfg.max_pkt_size[1],
			(unsigned)cfg.max_pkt_size[2],
			(unsigned)cfg.max_pkt_size[3]);
	}
}

static void xrdp_m3_diag_xlmac(void)
{
	unsigned int i;

	for (i = 0; i < XRD_LPORT_PORT_NUM; i++) {
		u32 val = xrdp_m3_xlmac_rx_max_size_read(i);

		pr_info("xrdp-m3: DIAG xlmac[%u] RX_MAX_SIZE=%u (mtu_size param=%d%s)\n",
			i, val, mtu_size,
			val == (u32)mtu_size ? "" : " differs");
	}
}

static void xrdp_m3_diag_def_flow_ddr(void)
{
	unsigned long core4;
	u32 lo, hi;
	unsigned int i;

	if (!RNR_MEM_BLOCK.addr || RNR_MEM_BLOCK.addr_count <= 4) {
		pr_warn("xrdp-m3: DIAG def_flow skipped: RNR_MEM_BLOCK has no core4\n");
		return;
	}
	core4 = RNR_MEM_BLOCK.addr[4];
	if (core4 < ctx.xrdp_virt) {
		pr_warn("xrdp-m3: DIAG def_flow skipped: RNR core4=%#lx not remapped (xrdp_virt=%#lx)\n",
			core4, ctx.xrdp_virt);
		return;
	}
	lo = readl((void __iomem *)(core4 +
			RDD_RX_FLOW_CONTEXT_DDR_ADDR_ADDRESS_ARR[4]));
	hi = readl((void __iomem *)(core4 +
			RDD_RX_FLOW_CONTEXT_DDR_ADDR_ADDRESS_ARR[4] + 4));
	pr_info("xrdp-m3: DIAG def_flow rnr_core4@%#lx: 0x1a90 hi=%#010x lo=%#010x -> ddr_addr=0x%08x%08x (context table %s in this load)\n",
		core4, hi, lo, hi, lo,
		g_rx_flow_context_ptr ? "mapped" : "NOT mapped");
	for (i = 0; i < ARRAY_SIZE(xrdp_m3_flow_maps); i++) {
		u32 flow = xrdp_m3_flow_maps[i].flow_index;
		unsigned long off = RDD_RX_FLOW_TABLE_ADDRESS_ARR[4] +
				    flow * sizeof(RDD_RX_FLOW_ENTRY_DTS);
		u8 *p = (u8 *)(core4 + off);
		u32 raw = readw(p);
		u32 vport = 0, dest = 0, exc = 0, cntr = 0;

		RDD_RX_FLOW_ENTRY_VIRTUAL_PORT_READ(vport, p);
		RDD_RX_FLOW_ENTRY_FLOW_DEST_READ(dest, p);
		RDD_RX_FLOW_ENTRY_EXCEPTION_READ(exc, p);
		RDD_RX_FLOW_ENTRY_CNTR_ID_READ(cntr, p);
		pr_info("xrdp-m3: DIAG def_flow core4 RX_FLOW_TABLE[%u] @%#lx raw=%#06x vport=%u dest=%u exc=%u cntr=%u\n",
			flow, core4 + off, raw, vport, dest, exc, cntr);
	}
}

static void xrdp_m3_diag_tables(void)
{
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(xrdp_m3_flow_maps); i++)
		xrdp_m3_dump_rx_flow(xrdp_m3_flow_maps[i].flow_index, "diag");
	for (i = 0; i < ARRAY_SIZE(xrdp_m3_vports); i++)
		xrdp_m3_dump_vport_cfg(xrdp_m3_vports[i], "diag");
	xrdp_m3_diag_def_flow_ddr();
}

/*
 * RNR core 0..4 registers (raw readl + AG getters).  Read-only: no writes,
 * no trace FIFO reset, no interrupt clear.  Core 4 holds the RX flow context
 * DDR table; cores 1/2/4 are cpu_rx / cpu_tx / processing.
 */
static void xrdp_m3_diag_rnr(void)
{
	unsigned int i, ncores = RNR_REGS_BLOCK.addr_count;

	if (!RNR_REGS_BLOCK.addr || !ncores) {
		pr_warn("xrdp-m3: DIAG rnr skipped: RNR_REGS_BLOCK unmapped\n");
		return;
	}
	if (ncores > XRD_LPORT_PORT_NUM + 1)
		ncores = XRD_LPORT_PORT_NUM + 1;
	pr_info("xrdp-m3: DIAG rnr cores=%u (addr_count=%u)\n",
		ncores, (unsigned)RNR_REGS_BLOCK.addr_count);
	for (i = 0; i < ncores; i++) {
		void __iomem *p = (void __iomem *)rnr_regs_virt(i);
		bdmf_boolean en = 0, dma_illegal = 0, dma_old = 0;
		uint16_t freq = 0, pc = 0, pc_ret = 0, jmp_untaken = 0, jmp_taken = 0;
		uint32_t idle_cnt = 0;
		uint8_t wakeup = 0;
		rnr_regs_cfg_int_ctrl ictrl;
		rnr_regs_cfg_int_mask imask;
		u32 gctl = readl(p + RNR_REG_GLOBAL_CTRL);
		u32 wake = readl(p + RNR_REG_CPU_WAKEUP);
		u32 ictl = readl(p + RNR_REG_INT_CTRL);
		u32 imsk = readl(p + RNR_REG_INT_MASK);
		u32 gcfg = readl(p + RNR_REG_GEN_CFG);
		u32 pcs = readl(p + RNR_REG_PC_STS);
		u32 idle = readl(p + RNR_REG_IDLE_CNT1);
		int r_en, r_freq, r_dma, r_wake, r_ictl, r_imsk, r_gcfg;
		int r_pc, r_idle, r_jmp;

		memset(&ictrl, 0, sizeof(ictrl));
		memset(&imask, 0, sizeof(imask));
		r_en = ag_drv_rnr_regs_rnr_enable_get((uint8_t)i, &en);
		r_freq = ag_drv_rnr_regs_rnr_freq_get((uint8_t)i, &freq);
		r_dma = ag_drv_rnr_regs_dma_illegal_get((uint8_t)i, &dma_illegal);
		r_wake = ag_drv_rnr_regs_cfg_cpu_wakeup_get((uint8_t)i, &wakeup);
		r_ictl = ag_drv_rnr_regs_cfg_int_ctrl_get((uint8_t)i, &ictrl);
		r_imsk = ag_drv_rnr_regs_cfg_int_mask_get((uint8_t)i, &imask);
		r_gcfg = ag_drv_rnr_regs_cfg_gen_cfg_get((uint8_t)i, &dma_old);
		r_pc = ag_drv_rnr_regs_cfg_pc_sts_get((uint8_t)i, &pc, &pc_ret);
		r_idle = ag_drv_rnr_regs_cfg_idle_cnt1_get((uint8_t)i, &idle_cnt);
		r_jmp = ag_drv_rnr_regs_cfg_jmp_cnt_get((uint8_t)i, &jmp_untaken,
							 &jmp_taken);
		pr_info("xrdp-m3: DIAG rnr[%u] raw gctl=%#010x wakeup=%#010x int_ctrl=%#010x int_mask=%#010x gen_cfg=%#010x pc_sts=%#010x idle_cnt1=%#010x\n",
			i, gctl, wake, ictl, imsk, gcfg, pcs, idle);
		pr_info("xrdp-m3: DIAG rnr[%u] ag rc=%d/%d/%d/%d/%d/%d/%d/%d/%d/%d en=%u freq=%u dma_illegal=%u dma_old=%u wakeup=%u pc=%#x ret=%#x idle=%u jmp=%u/%u\n",
			i, r_en, r_freq, r_dma, r_wake, r_ictl, r_imsk, r_gcfg,
			r_pc, r_idle, r_jmp, (unsigned)en, (unsigned)freq,
			(unsigned)dma_illegal, (unsigned)dma_old, (unsigned)wakeup,
			pc, pc_ret, idle_cnt, jmp_untaken, jmp_taken);
		pr_info("xrdp-m3: DIAG rnr[%u] int_ctrl sts=%u %u %u %u %u %u %u %u %u %u fit=%u int_mask=%u %u %u %u %u %u %u %u %u %u\n",
			i, (unsigned)ictrl.int0_sts, (unsigned)ictrl.int1_sts,
			(unsigned)ictrl.int2_sts, (unsigned)ictrl.int3_sts,
			(unsigned)ictrl.int4_sts, (unsigned)ictrl.int5_sts,
			(unsigned)ictrl.int6_sts, (unsigned)ictrl.int7_sts,
			(unsigned)ictrl.int8_sts, (unsigned)ictrl.int9_sts,
			(unsigned)ictrl.fit_fail_sts,
			(unsigned)imask.int0_mask, (unsigned)imask.int1_mask,
			(unsigned)imask.int2_mask, (unsigned)imask.int3_mask,
			(unsigned)imask.int4_mask, (unsigned)imask.int5_mask,
			(unsigned)imask.int6_mask, (unsigned)imask.int7_mask,
			(unsigned)imask.int8_mask, (unsigned)imask.int9_mask);
	}
}

/* Dump one CPU ring descriptor (read-only).  entries = raw << shift. */
static void xrdp_m3_diag_ring_desc(const char *name,
				   RDD_CPU_RING_DESCRIPTOR_DTS *d,
				   unsigned int shift, uint8_t type,
				   uint32_t ring_id)
{
	u32 raw_entries = 0, raw_size = 0, irq = 0, drop = 0;
	u32 widx = 0, ridx = 0, b_lo = 0, b_hi = 0, lth = 0;
	u32 api_w = 0, api_r = 0, entries, occupancy;
	int rc_w, rc_r;

	RDD_CPU_RING_DESCRIPTOR_NUMBER_OF_ENTRIES_READ(raw_entries, d);
	RDD_CPU_RING_DESCRIPTOR_SIZE_OF_ENTRY_READ(raw_size, d);
	RDD_CPU_RING_DESCRIPTOR_INTERRUPT_ID_READ(irq, d);
	RDD_CPU_RING_DESCRIPTOR_DROP_COUNTER_READ(drop, d);
	RDD_CPU_RING_DESCRIPTOR_WRITE_IDX_READ(widx, d);
	RDD_CPU_RING_DESCRIPTOR_READ_IDX_READ(ridx, d);
	RDD_CPU_RING_DESCRIPTOR_BASE_ADDR_LOW_READ(b_lo, d);
	RDD_CPU_RING_DESCRIPTOR_BASE_ADDR_HIGH_READ(b_hi, d);
	RDD_CPU_RING_DESCRIPTOR_LOW_PRIORITY_THRESHOLD_READ(lth, d);
	rc_w = rdd_cpu_get_write_idx(ring_id, type, &api_w);
	rc_r = rdd_cpu_get_read_idx(ring_id, type, &api_r);
	entries = raw_entries << shift;
	occupancy = entries ? ((api_w - api_r) & (entries - 1)) : 0;
	pr_info("xrdp-m3: DIAG ring %s raw=%08x raw_entries=%u shift=%u entries=%u raw_size=%u irq=%u drop=%u widx=%u ridx=%u base=%08x%08x lth=%u api_rc=%d/%d api_w=%u api_r=%u occupancy=%u\n",
		name, le32_to_cpu(*(__le32 *)d), raw_entries, shift, entries,
		raw_size, irq, drop, widx, ridx, b_hi, b_lo, lth, rc_w, rc_r,
		api_w, api_r, occupancy);
}

static void xrdp_m3_diag_cpu_rings(void)
{
	unsigned int core = get_runner_idx(cpu_rx_runner_image);
	RDD_CPU_RING_DESCRIPTOR_DTS *d;
	RDD_CPU_RING_DESCRIPTOR_DTS *f;

	if (core >= GROUPED_EN_SEGMENTS_NUM || !rdp_runner_core_addr[core]) {
		pr_warn("xrdp-m3: DIAG cpu_rings skipped: cpu_rx core=%u unmapped\n",
			core);
		return;
	}
	d = (RDD_CPU_RING_DESCRIPTOR_DTS *)
		RDD_CPU_RING_DESCRIPTORS_TABLE_PTR(core) + M3_DATA_RING;
	f = (RDD_CPU_RING_DESCRIPTOR_DTS *)
		RDD_CPU_FEED_RING_DESCRIPTOR_TABLE_PTR(core);
	pr_info("xrdp-m3: DIAG cpu_rings cpu_rx_runner_idx=%u core_va=%#lx data_ring=%u feed_ring=%u\n",
		core, (unsigned long)rdp_runner_core_addr[core],
		M3_DATA_RING, M3_FEED_RING);
	xrdp_m3_diag_ring_desc("data", d, CPU_RING_SIZE_32_RESOLUTION,
			       CPU_IF_RDD_DATA, M3_DATA_RING);
	xrdp_m3_diag_ring_desc("feed", f, CPU_RING_SIZE_64_RESOLUTION,
			       CPU_IF_RDD_FEED, M3_FEED_RING);
}

static void xrdp_m3_diag_rec_one(unsigned int ring_id, const char *name,
				 bool created, bdmf_phys_addr_t base,
				 bdmf_phys_addr_t rw, unsigned int entries)
{
	unsigned int core = get_runner_idx(ring_id == M3_FEED_RCYCLE_RING ?
					    cpu_rx_runner_image :
					    cpu_tx_runner_image);
	RDD_CPU_RING_DESCRIPTOR_DTS *d;
	uint32_t hri = 0, hwi = 0;
	int hrc_r = -EINVAL, hrc_w = -EINVAL, queued = 0;

	if (core >= GROUPED_EN_SEGMENTS_NUM || !rdp_runner_core_addr[core]) {
		pr_warn("xrdp-m3: DIAG recycle %s skipped: core=%u unmapped\n",
			name, core);
		return;
	}
	d = get_recycle_ring_entry(ring_id);
	xrdp_m3_diag_ring_desc(name, d, CPU_RING_SIZE_32_RESOLUTION,
			       CPU_IF_RDD_RECYCLE, ring_id);
	if (created) {
		hrc_r = xrdp_m3_rec_host_idx(ring_id, &hri, &hwi);
		hrc_w = hrc_r;
		queued = rdp_cpu_ring_get_queued(ring_id);
	}
	pr_info("xrdp-m3: DIAG recycle %s ring%u created=%d base=%#llx rw=%#llx entries=%u host_idx rc=%d/%d r=%u w=%u queued=%d freed=%d irqs=%d poll_freed=%d irq_ok=%d written=%d read=%d alloc_fail=%u\n",
		name, ring_id, created, (unsigned long long)base,
		(unsigned long long)rw, entries, hrc_r, hrc_w, hri, hwi,
		queued,
		atomic_read(ring_id == M3_FEED_RCYCLE_RING ?
			    &g_rec17_freed : &g_rec18_freed),
		atomic_read(ring_id == M3_FEED_RCYCLE_RING ?
			    &g_rec17_irqs : &g_rec18_irqs),
		atomic_read(ring_id == M3_FEED_RCYCLE_RING ?
			    &g_rec17_poll_freed : &g_rec18_poll_freed),
		ring_id == M3_FEED_RCYCLE_RING ? g_rec17_irq_ok :
						 g_rec18_irq_ok,
		atomic_read(ring_id == M3_FEED_RCYCLE_RING ?
			    &g_rec17_written : &g_rec18_written),
		atomic_read(ring_id == M3_FEED_RCYCLE_RING ?
			    &g_rec17_read : &g_rec18_read),
		host_ring[ring_id].stats_buff_err);
}

static void xrdp_m3_diag_rec_rings(void)
{
	xrdp_m3_diag_rec_one(M3_FEED_RCYCLE_RING, "FEED_RCYCLE",
			     g_rec17_created, g_rec17_base, g_rec17_rw,
			     g_rec17_entries);
	xrdp_m3_diag_rec_one(M3_TX_RCYCLE_RING, "TX_RCYCLE",
			     g_rec18_created, g_rec18_base, g_rec18_rw,
			     g_rec18_entries);
	pr_info("xrdp-m3: DIAG recycle summary recycle_rings=%d rec17(created=%d freed=%d irqs=%d poll=%d written=%d read=%d alloc_fail=%u) rec18(created=%d freed=%d irqs=%d poll=%d written=%d read=%d alloc_fail=%u)\n",
		recycle_rings, g_rec17_created, atomic_read(&g_rec17_freed),
		atomic_read(&g_rec17_irqs), atomic_read(&g_rec17_poll_freed),
		atomic_read(&g_rec17_written), atomic_read(&g_rec17_read),
		host_ring[M3_FEED_RCYCLE_RING].stats_buff_err,
		g_rec18_created, atomic_read(&g_rec18_freed),
		atomic_read(&g_rec18_irqs), atomic_read(&g_rec18_poll_freed),
		atomic_read(&g_rec18_written), atomic_read(&g_rec18_read),
		host_ring[M3_TX_RCYCLE_RING].stats_buff_err);
}

static void xrdp_m3_diag_sa_flush(void)
{
	pr_info("xrdp-m3: DIAG sa_flush ms=%u mac='%s' parsed=%pM valid=%d sa_flush_all=%u vid=0 armed=%d attempts=%d flushed=%d misses=%d find_errors=%d remove_errors=%d all(ticks=%d scanned=%d removed=%d errors=%d)\n",
		sa_flush_ms, sa_mac ? sa_mac : "", g_sa_mac, g_sa_mac_valid,
		sa_flush_all, !xrdp_m3_sa_stop, atomic_read(&g_sa_attempts),
		atomic_read(&g_sa_flushed), atomic_read(&g_sa_misses),
		atomic_read(&g_sa_find_errors), atomic_read(&g_sa_remove_errors),
		atomic_read(&g_sa_all_ticks), atomic_read(&g_sa_all_scanned),
		atomic_read(&g_sa_all_removed), atomic_read(&g_sa_all_errors));
}

static void xrdp_m3_diag_dispatcher(void)
{
	static const unsigned int key_viqs[] = {
		0, 1, 2, 3, 4, 5, 6, 7, 8,
		17, 18, 19, 20, 21, 28, 29,
	};
	bdmf_boolean disp_en = 0, rdy = 0, lb_mode = 0;
	uint32_t vq_en = 0, ing_low = 0, ing_high = 0, egr_low = 0, egr_high = 0;
	uint32_t itr0 = 0, itr1 = 0, ier0 = 0, ier1 = 0;
	uint8_t glbl = 0, glbl_egrs = 0, sbpm = 0, sp = 0;
	uint8_t src_id = 0, dst_ovr = 0;
	uint16_t route_ovr = 0;
	bdmf_boolean ovr_en = 0;
	dsptchr_pools_limits pool;
	dsptchr_mask_msk_tsk_255_0 tmask;
	dsptchr_debug_glbl_tsk_cnt_0_7 tc07;
	dsptchr_debug_glbl_tsk_cnt_8_15 tc815;
	uint8_t rg0 = 0, rg1 = 0, rg2 = 0, rg3 = 0;
	uint8_t rg4 = 0, rg5 = 0, rg6 = 0, rg7 = 0;
	unsigned int i, g;
	int rc, rc1, rc2;

	pr_info("xrdp-m3: ===== DIAG dispatcher start =====\n");
	memset(&pool, 0, sizeof(pool));
	memset(&tmask, 0, sizeof(tmask));
	memset(&tc07, 0, sizeof(tc07));
	memset(&tc815, 0, sizeof(tc815));

	rc = ag_drv_dsptchr_reorder_cfg_dsptchr_reordr_cfg_get(&disp_en, &rdy);
	rc1 = ag_drv_dsptchr_reorder_cfg_vq_en_get(&vq_en);
	pr_info("xrdp-m3: DIAG dis gbl reordr_cfg rc=%d disp_en=%u rdy=%u vq_en rc=%d mask=%#010x\n",
		rc, (unsigned)disp_en, (unsigned)rdy, rc1, vq_en);
	rc = ag_drv_dsptchr_reorder_cfg_bb_cfg_get(&src_id, &dst_ovr,
						   &route_ovr, &ovr_en);
	pr_info("xrdp-m3: DIAG dis gbl bb_cfg rc=%d src=%u dst_ovr=%u route_ovr=%#x ovr_en=%u\n",
		rc, src_id, dst_ovr, route_ovr, (unsigned)ovr_en);
	rc = ag_drv_dsptchr_congestion_congstn_status_get(&glbl, &glbl_egrs,
							   &sbpm);
	rc1 = ag_drv_dsptchr_congestion_per_q_ingrs_congstn_low_get(&ing_low);
	rc2 = ag_drv_dsptchr_congestion_per_q_ingrs_congstn_high_get(&ing_high);
	pr_info("xrdp-m3: DIAG dis cong rc=%d/%d/%d glbl=%u glbl_egrs=%u sbpm=%u ingr_low=%#010x ingr_high=%#010x\n",
		rc, rc1, rc2, glbl, glbl_egrs, sbpm, ing_low, ing_high);
	rc1 = ag_drv_dsptchr_congestion_per_q_egrs_congstn_low_get(&egr_low);
	rc2 = ag_drv_dsptchr_congestion_per_q_egrs_congstn_high_get(&egr_high);
	pr_info("xrdp-m3: DIAG dis cong egr rc=%d/%d egr_low=%#010x egr_high=%#010x\n",
		rc1, rc2, egr_low, egr_high);
	rc = ag_drv_dsptchr_pools_limits_get(&pool);
	pr_info("xrdp-m3: DIAG dis pools rc=%d cmn=%u/%u grntd=%u/%u mcast=%u/%u rnr=%u/%u proc=%u\n",
		rc, pool.cmn_pool_size, pool.cmn_pool_lmt,
		pool.grnted_pool_size, pool.grnted_pool_lmt,
		pool.mcast_pool_size, pool.mcast_pool_lmt,
		pool.rnr_pool_size, pool.rnr_pool_lmt,
		pool.processing_pool_size);
	rc = ag_drv_dsptchr_dsptcher_reordr_top_intr_ctrl_0_itr_get(&itr0);
	rc1 = ag_drv_dsptchr_dsptcher_reordr_top_intr_ctrl_0_ier_get(&ier0);
	rc2 = ag_drv_dsptchr_dsptcher_reordr_top_intr_ctrl_1_itr_get(&itr1);
	pr_info("xrdp-m3: DIAG dis intr0 itr=%#010x ier=%#010x rc=%d/%d intr1 itr=%#010x rc=%d\n",
		itr0, ier0, rc, rc1, itr1, rc2);
	rc = ag_drv_dsptchr_dsptcher_reordr_top_intr_ctrl_1_ier_get(&ier1);
	pr_info("xrdp-m3: DIAG dis intr1 ier=%#010x rc=%d\n", ier1, rc);

	for (g = 0; g < 2; g++) {
		u32 qmask = 0;

		memset(&tmask, 0, sizeof(tmask));
		rc1 = ag_drv_dsptchr_mask_msk_tsk_255_0_get((uint8_t)g, &tmask);
		rc2 = ag_drv_dsptchr_mask_msk_q_get((uint8_t)g, &qmask);
		pr_info("xrdp-m3: DIAG dis group[%u] rc=%d/%d qmask=%#010x tsk_mask=%08x %08x %08x %08x %08x %08x %08x %08x\n",
			g, rc1, rc2, qmask, tmask.task_mask[0],
			tmask.task_mask[1], tmask.task_mask[2],
			tmask.task_mask[3], tmask.task_mask[4],
			tmask.task_mask[5], tmask.task_mask[6],
			tmask.task_mask[7]);
	}

	rc = ag_drv_dsptchr_load_balancing_lb_cfg_get(&lb_mode, &sp);
	pr_info("xrdp-m3: DIAG dis lb rc=%d lb_mode=%u sp_thr=%u\n",
		rc, (unsigned)lb_mode, sp);
	rc1 = ag_drv_dsptchr_load_balancing_rg_avlabl_tsk_0_3_get(&rg0, &rg1, &rg2, &rg3);
	rc2 = ag_drv_dsptchr_load_balancing_rg_avlabl_tsk_4_7_get(&rg4, &rg5, &rg6, &rg7);
	pr_info("xrdp-m3: DIAG dis rg_avail rc=%d/%d rg0..7=%u %u %u %u %u %u %u %u\n",
		rc1, rc2, rg0, rg1, rg2, rg3, rg4, rg5, rg6, rg7);

	rc1 = ag_drv_dsptchr_debug_glbl_tsk_cnt_0_7_get(&tc07);
	rc2 = ag_drv_dsptchr_debug_glbl_tsk_cnt_8_15_get(&tc815);
	pr_info("xrdp-m3: DIAG dis tsk_cnt rc=%d/%d rnr0..7=%u %u %u %u %u %u %u %u\n",
		rc1, rc2, tc07.tsk_cnt_rnr_0, tc07.tsk_cnt_rnr_1,
		tc07.tsk_cnt_rnr_2, tc07.tsk_cnt_rnr_3, tc07.tsk_cnt_rnr_4,
		tc07.tsk_cnt_rnr_5, tc07.tsk_cnt_rnr_6, tc07.tsk_cnt_rnr_7);
	pr_info("xrdp-m3: DIAG dis tsk_cnt rnr8..15=%u %u %u %u %u %u %u %u\n",
		tc815.tsk_cnt_rnr_8, tc815.tsk_cnt_rnr_9, tc815.tsk_cnt_rnr_10,
		tc815.tsk_cnt_rnr_11, tc815.tsk_cnt_rnr_12,
		tc815.tsk_cnt_rnr_13, tc815.tsk_cnt_rnr_14,
		tc815.tsk_cnt_rnr_15);

	for (i = 0; i < 5; i++) {
		dsptchr_rnr_dsptch_addr a;

		memset(&a, 0, sizeof(a));
		rc = ag_drv_dsptchr_rnr_dsptch_addr_get((uint8_t)i, &a);
		pr_info("xrdp-m3: DIAG dis rnr_dsptch[%u] rc=%d base=%#x offset=%#x\n",
			i, rc, a.base_add, a.offset_add);
	}

	for (i = 0; i < ARRAY_SIZE(key_viqs); i++) {
		uint16_t credit = 0, qsize = 0, cmn_max = 0, gurntd_max = 0;
		uint16_t coh_cnt = 0, trgt = 0;
		uint8_t bb_id = 0, dly = 0, nondly = 0;
		bdmf_boolean dest = 0, coh_en = 0;
		dsptchr_cngs_params cngs;
		unsigned int q = key_viqs[i];
		int r1, r2, r3, r4, r5, r6, r7, r8, r9;

		memset(&cngs, 0, sizeof(cngs));
		r1 = ag_drv_dsptchr_credit_cnt_get((uint8_t)q, &credit);
		r2 = ag_drv_dsptchr_queue_mapping_q_dest_get((uint8_t)q, &dest);
		r3 = ag_drv_dsptchr_queue_mapping_crdt_cfg_get((uint8_t)q,
							       &bb_id, &trgt);
		r4 = ag_drv_dsptchr_q_size_params_get((uint8_t)q, &qsize);
		r5 = ag_drv_dsptchr_q_limits_params_get((uint8_t)q,
							&cmn_max, &gurntd_max);
		r6 = ag_drv_dsptchr_ingress_coherency_params_get((uint8_t)q,
								 &coh_en, &coh_cnt);
		r7 = ag_drv_dsptchr_cngs_params_get((uint8_t)q, &cngs);
		r8 = ag_drv_dsptchr_mask_dly_q_get((uint8_t)q, &dly);
		r9 = ag_drv_dsptchr_mask_non_dly_q_get((uint8_t)q, &nondly);
		pr_info("xrdp-m3: DIAG dis viq[%2u] dest=%u bb=%u trgt=%#x credit=%u qsize=%u limits=%u/%u coh=%u/%u cngs=%u/%u/%u dly=%u nondeg=%u rc=%d,%d,%d,%d,%d,%d,%d,%d,%d\n",
			q, (unsigned)dest, bb_id, trgt, credit, qsize,
			cmn_max, gurntd_max, (unsigned)coh_en, coh_cnt,
			(unsigned)cngs.frst_lvl, (unsigned)cngs.scnd_lvl,
			(unsigned)cngs.hyst_thrs, dly, nondly,
			r1, r2, r3, r4, r5, r6, r7, r8, r9);
	}
	pr_info("xrdp-m3: ===== DIAG dispatcher done =====\n");
}

static void xrdp_m3_diag_cpu_tables(void)
{
	unsigned int i, j, nonff = 0;
	BUILD_BUG_ON(RDPA_CPU_TC_NUM != 8);

	pr_info("xrdp-m3: DIAG cpu reason_to_tc (8 per row, 0xee=read err):\n");
	for (i = 0; i < RDD_CPU_REASON_TO_TC_SIZE; i += 8) {
		u8 row[8];

		for (j = 0; j < 8; j++) {
			uint8_t v = 0;
			int rc = rdd_ag_cpu_rx_cpu_reason_to_tc_get(i + j, &v);

			row[j] = rc ? 0xee : v;
		}
		pr_info("xrdp-m3: DIAG cpu reason[%02u..%02u] tc=%u %u %u %u %u %u %u %u\n",
			i, i + 7, row[0], row[1], row[2], row[3], row[4], row[5],
			row[6], row[7]);
	}

	pr_info("xrdp-m3: DIAG cpu tc_to_rxq (8 ports x 8 tc):\n");
	for (i = 0; i < RDD_TC_TO_CPU_RXQ_SIZE / RDPA_CPU_TC_NUM; i++) {
		u32 v[8] = { 0, };

		for (j = 0; j < RDPA_CPU_TC_NUM; j++) {
			GROUP_MREAD_8(RDD_TC_TO_CPU_RXQ_ADDRESS_ARR,
				      i * RDPA_CPU_TC_NUM + j, v[j]);
			v[j] &= 0xff;
		}
		pr_info("xrdp-m3: DIAG cpu tc_to_rxq port[%u] tc0..7=%u %u %u %u %u %u %u %u\n",
			i, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]);
	}

	for (i = 0; i < RDD_EXC_TC_TO_CPU_RXQ_SIZE / RDPA_CPU_TC_NUM; i++) {
		u32 v[8] = { 0, };
		int any = 0;

		for (j = 0; j < RDPA_CPU_TC_NUM; j++) {
			GROUP_MREAD_8(RDD_EXC_TC_TO_CPU_RXQ_ADDRESS_ARR,
				      i * RDPA_CPU_TC_NUM + j, v[j]);
			v[j] &= 0xff;
			if (v[j] != 0xff)
				any = 1;
		}
		if (any) {
			nonff++;
			pr_info("xrdp-m3: DIAG cpu exc_tc_to_rxq port[%u] tc0..7=%u %u %u %u %u %u %u %u\n",
				i, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]);
		}
	}
	pr_info("xrdp-m3: DIAG cpu exc_tc_to_rxq non-0xff ports=%u (of %u)\n",
		nonff, RDD_EXC_TC_TO_CPU_RXQ_SIZE / RDPA_CPU_TC_NUM);

	pr_info("xrdp-m3: DIAG cpu vport_to_cpu_obj (40 entries, 8 per row):\n");
	for (i = 0; i < RDD_VPORT_TO_CPU_OBJ_SIZE; i += 8) {
		u32 v[8] = { 0, };

		for (j = 0; j < 8; j++) {
			GROUP_MREAD_8(RDD_VPORT_TO_CPU_OBJ_ADDRESS_ARR,
				      i + j, v[j]);
			v[j] &= 0xff;
		}
		pr_info("xrdp-m3: DIAG cpu vport[%02u..%02u] obj=%u %u %u %u %u %u %u %u\n",
			i, i + 7, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]);
	}
}

/*
 * Read-only feed ring entry dump.  The ring is allocated in coherent DDR by
 * rdp_cpu_ring_create_ring_ex(); host_ring[M3_FEED_RING].base is already the
 * kernel VA, so timer context must not ioremap g_feed_base.  Show the first 4
 * entries plus the entries at host read_idx and read_idx+1.  Entry format (LE):
 * word0 = host_buffer_data_ptr_low, word1 bits[7:0] = ptr_hi, bit8 = abs.
 */
static void xrdp_m3_diag_feed_entry(void __iomem *map, unsigned int idx)
{
	u8 __iomem *p = (u8 __iomem *)map +
			(size_t)idx * sizeof(RDD_CPU_FEED_DESCRIPTOR_DTS);
	u32 w0 = readl(p);
	u32 w1 = readl(p + 4);
	u64 ptr = (u64)w0 | ((u64)(w1 & 0xff) << 32);

	pr_info("xrdp-m3: DIAG feed[%u] w0=%08x w1=%08x ptr=%#llx hi=%#x abs_b8=%u\n",
		idx, w0, w1, (unsigned long long)ptr, w1 & 0xff,
		(w1 >> 8) & 1u);
}

static void xrdp_m3_diag_feed_ring(void)
{
	RING_DESCTIPTOR *r = &host_ring[M3_FEED_RING];
	void __iomem *map;
	uint32_t ri = 0, wi = 0;
	int rc_r, rc_w;
	unsigned int i, n;

	if (!g_feed_base || !g_feed_entries) {
		pr_info("xrdp-m3: DIAG feed skipped: no feed ring created in this load (entries=%u base=%#llx rw=%#llx)\n",
			g_feed_entries, (unsigned long long)g_feed_base,
			(unsigned long long)g_feed_rw);
		return;
	}
	if (!r->base || !r->num_of_entries) {
		pr_warn("xrdp-m3: DIAG feed skipped: host_ring[%u] has no VA/entries (base=%#lx entries=%u)\n",
			M3_FEED_RING, (unsigned long)r->base,
			r->num_of_entries);
		return;
	}
	n = g_feed_entries;
	if (r->num_of_entries < n)
		n = r->num_of_entries;
	if (r->num_of_entries != g_feed_entries)
		pr_warn("xrdp-m3: DIAG feed entries mismatch: g_feed_entries=%u host_ring=%u using %u\n",
			g_feed_entries, r->num_of_entries, n);
	map = (void __iomem *)r->base;
	rc_r = rdd_cpu_get_read_idx(M3_FEED_RING, CPU_IF_RDD_FEED, &ri);
	rc_w = rdd_cpu_get_write_idx(M3_FEED_RING, CPU_IF_RDD_FEED, &wi);
	pr_info("xrdp-m3: DIAG feed chosen_entries=%u ring=%u host_entries=%u base_va=%#lx base_phys=%#llx rw=%#llx ridx=%u widx=%u api_rc=%d/%d\n",
		g_feed_entries, r->ring_id, r->num_of_entries,
		(unsigned long)r->base, (unsigned long long)g_feed_base,
		(unsigned long long)g_feed_rw, ri, wi, rc_r, rc_w);
	for (i = 0; i < 4 && i < n; i++)
		xrdp_m3_diag_feed_entry(map, i);
	if (!rc_r && ri < n) {
		xrdp_m3_diag_feed_entry(map, ri);
		xrdp_m3_diag_feed_entry(map,
			(ri + 1 < n) ? ri + 1 : 0);
	} else {
		pr_warn("xrdp-m3: DIAG feed read_idx=%u out of range or rc=%d; skipped ridx entries\n",
			ri, rc_r);
	}
}

/*
 * Count non-empty 16-byte PD-FIFO descriptors (any raw word non-zero) and
 * print each raw entry plus fields decoded with the generated big-endian
 * RDD_PROCESSING_TX_DESCRIPTOR_*_READ() macros (MGET_16/32 byteswaps).
 * Do not hand-shift the little-endian readl() words as big-endian fields.
 */
static unsigned int xrdp_m3_diag_pd_fifo(void __iomem *p, unsigned int off,
					 unsigned int n, const char *name)
{
	unsigned int i, nonempty = 0;

	pr_info("xrdp_m3: DIAG rnr1 %s[0x%03x] entries=%u (16B, generated big-endian macros)\n",
		name, off, n);
	for (i = 0; i < n; i++) {
		u8 buf[16];
		u32 raw[4] = { 0, 0, 0, 0 };
		unsigned int valid = 0, headroom = 0, dontagg = 0;
		unsigned int mccopy = 0, reproc = 0, color = 0, fcopy = 0;
		unsigned int f1588 = 0, coh = 0, hn = 0;
		unsigned int slq = 0, flq = 0, serial = 0, pri = 0;
		unsigned int bnnum = 0, plen = 0, drop = 0, tm1 = 0;
		unsigned int lan = 0, iport = 0, union3 = 0;
		unsigned int agg = 0, tm0 = 0, absf = 0, poff = 0, bn0 = 0;
		unsigned int ne, j;

		for (j = 0; j < 16; j++) {
			buf[j] = readb(p + off + i * 16 + j);
			raw[j >> 2] |= (u32)buf[j] << ((j & 3) * 8);
		}
		ne = (raw[0] | raw[1] | raw[2] | raw[3]) != 0;
		nonempty += ne;
		RDD_PROCESSING_TX_DESCRIPTOR_VALID_READ(valid, buf);
		RDD_PROCESSING_TX_DESCRIPTOR_HEADROOM_READ(headroom, buf);
		RDD_PROCESSING_TX_DESCRIPTOR_DONT_AGG_READ(dontagg, buf);
		RDD_PROCESSING_TX_DESCRIPTOR_MC_COPY_READ(mccopy, buf);
		RDD_PROCESSING_TX_DESCRIPTOR_REPROCESS_READ(reproc, buf);
		RDD_PROCESSING_TX_DESCRIPTOR_COLOR_READ(color, buf);
		RDD_PROCESSING_TX_DESCRIPTOR_FORCE_COPY_READ(fcopy, buf);
		RDD_PROCESSING_TX_DESCRIPTOR_FLAG_1588_READ(f1588, buf);
		RDD_PROCESSING_TX_DESCRIPTOR_COHERENT_READ(coh, buf);
		RDD_PROCESSING_TX_DESCRIPTOR_HN_READ(hn, buf);
		RDD_PROCESSING_TX_DESCRIPTOR_SECOND_LEVEL_Q_READ(slq, buf);
		RDD_PROCESSING_TX_DESCRIPTOR_FIRST_LEVEL_Q_READ(flq, buf);
		RDD_PROCESSING_TX_DESCRIPTOR_SERIAL_NUM_READ(serial, buf);
		RDD_PROCESSING_TX_DESCRIPTOR_PRIORITY_READ(pri, buf);
		RDD_PROCESSING_TX_DESCRIPTOR_BN_NUM_READ(bnnum, buf);
		RDD_PROCESSING_TX_DESCRIPTOR_PACKET_LENGTH_READ(plen, buf);
		RDD_PROCESSING_TX_DESCRIPTOR_DROP_READ(drop, buf);
		RDD_PROCESSING_TX_DESCRIPTOR_TARGET_MEM_1_READ(tm1, buf);
		RDD_PROCESSING_TX_DESCRIPTOR_LAN_READ(lan, buf);
		RDD_PROCESSING_TX_DESCRIPTOR_INGRESS_PORT_READ(iport, buf);
		RDD_PROCESSING_TX_DESCRIPTOR_UNION3_READ(union3, buf);
		RDD_PROCESSING_TX_DESCRIPTOR_AGG_PD_READ(agg, buf);
		RDD_PROCESSING_TX_DESCRIPTOR_TARGET_MEM_0_READ(tm0, buf);
		RDD_PROCESSING_TX_DESCRIPTOR_ABS_READ(absf, buf);
		RDD_PROCESSING_TX_DESCRIPTOR_PAYLOAD_OFFSET_OR_ABS_1_READ(poff, buf);
		RDD_PROCESSING_TX_DESCRIPTOR_BUFFER_NUMBER_0_OR_ABS_0_READ(bn0, buf);
		pr_info("xrdp_m3: DIAG rnr1 %s[%u] @%03x raw=%08x %08x %08x %08x nonempty=%u\n",
			name, i, off + i * 16, raw[0], raw[1], raw[2], raw[3],
			ne);
		pr_info("xrdp_m3: DIAG rnr1 %s[%u] dec(be) valid=%u headroom=%u dontagg=%u mccopy=%u reproc=%u color=%u fcopy=%u f1588=%u coh=%u | slq=%u flq=%u hn=%u serial=%u pri=%u bnnum=%u plen=%u drop=%u | tm1=%u lan=%u iport=%u union3=%#x | agg=%u tm0=%u abs=%u poff=%#x bn0=%#x\n",
			name, i, valid, headroom, dontagg, mccopy, reproc,
			color, fcopy, f1588, coh, slq, flq, hn, serial, pri,
			bnnum, plen, drop, tm1, lan, iport, union3, agg, tm0,
			absf, poff, bn0);
	}
	pr_info("xrdp_m3: DIAG rnr1 %s nonempty=%u/%u\n", name, nonempty, n);
	return nonempty;
}

/*
 * Read-only RNR core1 memory window (phys 0x82220000).  Offsets match the
 * generated rdd_runner_defs_auto.h (IMAGE_1_*).  No writes, no clears.
 */
static void xrdp_m3_diag_rnr_core1_mem(void)
{
	unsigned long va;
	u8 __iomem *p;
	unsigned int i;

	if (!RNR_MEM_BLOCK.addr || RNR_MEM_BLOCK.addr_count < 2) {
		pr_warn("xrdp-m3: DIAG rnr_core1_mem skipped: RNR_MEM_BLOCK unmapped (n=%u)\n",
			RNR_MEM_BLOCK.addr_count);
		return;
	}
	va = RNR_MEM_BLOCK.addr[1];
	if (va < ctx.xrdp_virt) {
		pr_warn("xrdp-m3: DIAG rnr_core1_mem skipped: core1=%#lx not remapped (xrdp_virt=%#lx)\n",
			va, ctx.xrdp_virt);
		return;
	}
	p = (u8 __iomem *)va;
	pr_info("xrdp-m3: DIAG rnr_core1_mem phys=%#lx va=%#lx\n",
		(unsigned long)0x82220000UL, va);
	for (i = 0; i < 4; i++) {
		unsigned int off = 0x400 + i * 16;

		pr_info("xrdp-m3: DIAG rnr1 scratchpad[0x%03x] %08x %08x %08x %08x\n",
			off, readl(p + off), readl(p + off + 4),
			readl(p + off + 8), readl(p + off + 12));
	}
	pr_info("xrdp-m3: DIAG rnr1 intr_id_ddr[0x13c8]=%08x:%08x\n",
		readl(p + 0x13c8), readl(p + 0x13cc));
	pr_info("xrdp-m3: DIAG rnr1 psram_next_scratch[0x13d0]=%08x intr_scratch[0x13ec]=%08x\n",
		readl(p + 0x13d0), readl(p + 0x13ec));
	pr_info("xrdp-m3: DIAG rnr1 local_scratch[0x15f0]=%08x %08x %08x %08x\n",
		readl(p + 0x15f0), readl(p + 0x15f4),
		readl(p + 0x15f8), readl(p + 0x15fc));
	pr_info("xrdp-m3: DIAG rnr1 image1 wake-req labels [0xD94 t13]=%08x [0xD5C t14 copy]=%08x (firmware code/data labels copied into R16<<16; NOT RNR_MEM table/FIFO offsets)\n",
		readl(p + 0xD94), readl(p + 0xD5C));
	xrdp_m3_diag_pd_fifo(p, 0x1480, 4, "cpu_rx_copy_pd_fifo");
	xrdp_m3_diag_pd_fifo(p, 0x1740, 2, "image1_pd_fifo");
	/* 0x1540 is IMAGE_1_UPDATE_FIFO_TABLE (t2); 0x16c0 is t14 copy update. */
	{
		u32 raw[8];
		unsigned int j;

		for (j = 0; j < 8; j++)
			raw[j] = readl(p + 0x16c0 + j * 4);
		pr_info("xrdp-m3: DIAG rnr1 t14_cpu_rx_copy_update_fifo[0x16c0] raw e0..7=%08x %08x %08x %08x %08x %08x %08x %08x\n",
			raw[0], raw[1], raw[2], raw[3], raw[4], raw[5], raw[6],
			raw[7]);
		for (j = 0; j < 8; j++) {
			u8 e[4];
			u32 valid = 0, qn = 0, wr = 0;
			unsigned int k;

			for (k = 0; k < 4; k++)
				e[k] = readb(p + 0x16c0 + j * 4 + k);
			RDD_UPDATE_FIFO_ENTRY_VALID_READ(valid, e);
			RDD_UPDATE_FIFO_ENTRY_PD_FIFO_WRITE_PTR_READ(wr, e);
			RDD_UPDATE_FIFO_ENTRY_QUEUE_NUMBER_READ(qn, e);
			if (valid || raw[j])
				pr_info("xrdp-m3: DIAG rnr1 t14_cpu_rx_copy_update_fifo[0x16c0] e%u raw=%08x valid=%u queue_number=%u pd_fifo_wr_ptr=%u\n",
					j, raw[j], valid, qn, wr);
		}
	}
	pr_info("xrdp-m3: DIAG rnr1 feed_intr_thresh[0x146c]=%#x\n",
		(unsigned int)readw(p + 0x146c));
}


/* ---- task-43: TX/QM/DQM/RNR core2/BBH_TX/PHY read-only diagnostics ---- */
static void xrdp_m3_diag_qm_q(u16 q, const char *tag)
{
	u32 tv0 = 0, tv1 = 0, dv0 = 0, dv1 = 0, dr0 = 0, dr1 = 0;
	u32 wi = q / 32, bit = q & 31, f, ne_raw, pr_raw, ctx_raw;
	unsigned long base;
	bdmf_boolean ne = 0, pr = 0, full = 0;
	qm_q_context qcfg;
	int r1, r2, r3, r4, r5, r6, r7, r8, r9, rcfg;

	if (!ctx.remapped || !QM_BLOCK.addr || !QM_BLOCK.addr_count ||
	    QM_BLOCK.addr[0] < ctx.xrdp_virt) {
		pr_warn("xrdp-m3: DIAG %s QM q%u skipped: QM RU block not remapped\n",
			tag, q);
		return;
	}
	base = QM_BLOCK.addr[0];
	memset(&qcfg, 0, sizeof(qcfg));
	r1 = ag_drv_qm_total_valid_cnt_get(q * 2, &tv0);
	r2 = ag_drv_qm_total_valid_cnt_get(q * 2 + 1, &tv1);
	r3 = ag_drv_qm_dqm_valid_cnt_get(q * 2, &dv0);
	r4 = ag_drv_qm_dqm_valid_cnt_get(q * 2 + 1, &dv1);
	r5 = ag_drv_qm_drop_counter_get(q * 2, &dr0);
	r6 = ag_drv_qm_drop_counter_get(q * 2 + 1, &dr1);
	r7 = ag_drv_qm_is_queue_not_empty_get(q, &ne);
	r8 = ag_drv_qm_is_queue_pop_ready_get(q, &pr);
	r9 = ag_drv_qm_is_queue_full_get(q, &full);
	rcfg = drv_qm_queue_get_config((rdp_qm_queue_idx_t)q, &qcfg);
	f = readl((void __iomem *)(base + 0x40 + wi * 4));
	ne_raw = readl((void __iomem *)(base + 0x70 + wi * 4));
	pr_raw = readl((void __iomem *)(base + 0xa0 + wi * 4));
	ctx_raw = readl((void __iomem *)(base + 0x800 + q * 4));
	pr_info("xrdp-m3: DIAG %s QM q%u total_valid pkt/byte=%u/%u dqm_valid=%u/%u drop=%u/%u ne=%u pr=%u full=%u raw f@%03x=%08x(%u) ne@%03x=%08x(%u) pr@%03x=%08x(%u) rc=%d/%d/%d/%d/%d/%d/%d/%d/%d\n",
		tag, q, tv0, tv1, dv0, dv1, dr0, dr1,
		(unsigned)ne, (unsigned)pr, (unsigned)full,
		0x40 + wi * 4, f, (f >> bit) & 1,
		0x70 + wi * 4, ne_raw, (ne_raw >> bit) & 1,
		0xa0 + wi * 4, pr_raw, (pr_raw >> bit) & 1,
		r1, r2, r3, r4, r5, r6, r7, r8, r9);
	pr_info("xrdp-m3: DIAG %s QM q%u ctx raw@%03x=%08x cfg rc=%d wred=%u copy_ddr=%u ddr_copy_dis=%u agg_dis=%u fpm_ug=%u excl=%u res=%u\n",
		tag, q, 0x800 + q * 4, ctx_raw, rcfg,
		(unsigned)qcfg.wred_profile, (unsigned)qcfg.copy_to_ddr,
		(unsigned)qcfg.ddr_copy_disable,
		(unsigned)qcfg.aggregation_disable, (unsigned)qcfg.fpm_ug,
		(unsigned)qcfg.exclusive_priority, (unsigned)qcfg.res_profile);
}

static void xrdp_m3_diag_dqm_global(const char *tag)
{
	unsigned long base;
	u32 fpm = 0, buf_base = 0, tokens = 0, pushed = 0, popped = 0;
	u8 buf_size = 0;
	int r1, r2, r3, r4, r5, r6;

	if (!ctx.remapped || !DQM_BLOCK.addr || !DQM_BLOCK.addr_count ||
	    DQM_BLOCK.addr[0] < ctx.xrdp_virt) {
		pr_warn("xrdp-m3: DIAG %s DQM global skipped: DQM RU block not remapped\n",
			tag);
		return;
	}
	base = DQM_BLOCK.addr[0];
	r1 = ag_drv_dqm_fpm_addr_get(&fpm);
	r2 = ag_drv_dqm_buf_size_get(&buf_size);
	r3 = ag_drv_dqm_buf_base_get(&buf_base);
	r4 = ag_drv_dqm_tokens_used_get(&tokens);
	r5 = ag_drv_dqm_num_pushed_get(&pushed);
	r6 = ag_drv_dqm_num_popped_get(&popped);
	pr_info("xrdp-m3: DIAG %s DQM global raw irq_sts=%08x irq_msk=%08x tokens=%08x pushed=%08x popped=%08x status=%08x diag_sel=%08x | ag rc=%d/%d/%d/%d/%d/%d fpm=%#x buf_size=%u buf_base=%#x tokens=%u pushed=%u popped=%u queued=%u\n",
		tag,
		readl((void __iomem *)(base + 0x04)),
		readl((void __iomem *)(base + 0x08)),
		readl((void __iomem *)(base + 0x18)),
		readl((void __iomem *)(base + 0x1c)),
		readl((void __iomem *)(base + 0x20)),
		readl((void __iomem *)(base + 0x7b4)),
		readl((void __iomem *)(base + 0x24)),
		r1, r2, r3, r4, r5, r6, fpm, (unsigned)buf_size,
		buf_base, tokens, pushed, popped, pushed - popped);
}

static void xrdp_m3_diag_dqm_blocks(const char *tag)
{
	static const u16 qs[] = { 256, 257, 258, 267, 268 };
	unsigned long base;
	unsigned int i;

	if (!ctx.remapped || !DQM_BLOCK.addr || !DQM_BLOCK.addr_count ||
	    DQM_BLOCK.addr[0] < ctx.xrdp_virt) {
		pr_warn("xrdp-m3: DIAG %s DQM blocks skipped: DQM RU block not remapped\n",
			tag);
		return;
	}
	base = DQM_BLOCK.addr[0];
	for (i = 0; i < ARRAY_SIZE(qs); i++) {
		u16 q = qs[i];
		unsigned int off = 0x1fb4 + q * 0x20;
		u32 max_entries = 0, head = 0, tail = 0;
		u32 pushtok = 0, pushtokn = 0, poptok = 0, poptokn = 0;
		u16 q_size = 0, q_start = 0;
		bdmf_boolean dis_offload = 0, enable = 0;
		u8 tkn_size = 0;
		int r1, r2, r3, r4, r5, r6, r7, r8, r9;

		r1 = ag_drv_dqm_dqmol_size_get(q, &max_entries, &dis_offload,
						&tkn_size);
		r2 = ag_drv_dqm_dqmol_cfga_get(q, &q_size, &q_start);
		r3 = ag_drv_dqm_dqmol_cfgb_get(q, &enable);
		r4 = ag_drv_dqm_head_ptr_get(q, &head);
		r5 = ag_drv_dqm_tail_ptr_get(q, &tail);
		r6 = ag_drv_dqm_dqmol_pushtoken_get(q, &pushtok);
		r7 = ag_drv_dqm_dqmol_pushtokennext_get(q, &pushtokn);
		r8 = ag_drv_dqm_dqmol_poptoken_get(q, &poptok);
		r9 = ag_drv_dqm_dqmol_poptokennext_get(q, &poptokn);
		pr_info("xrdp-m3: DIAG %s DQM q%u raw@rel=%#x size=%08x cfga=%08x cfgb=%08x | ag rc=%d/%d/%d/%d/%d/%d/%d/%d/%d max_entries=%u dis_offload=%u tkn_size=%u q_size=%u q_start=%#x enable=%u head=%#x tail=%#x pushtok=%#x pushtoknext=%#x poptok=%#x poptoknext=%#x\n",
			tag, q, off,
			readl((void __iomem *)(base + off)),
			readl((void __iomem *)(base + off + 4)),
			readl((void __iomem *)(base + off + 8)),
			r1, r2, r3, r4, r5, r6, r7, r8, r9,
			max_entries, (unsigned)dis_offload,
			(unsigned)tkn_size, (unsigned)q_size, q_start,
			(unsigned)enable, head, tail, pushtok, pushtokn,
			poptok, poptokn);
	}
}

static void xrdp_m3_diag_dqm_q(u16 q, const char *tag)
{
	unsigned long base;
	unsigned int off = 0x1fb4 + q * 0x20;
	u32 max_entries = 0, head = 0, tail = 0;
	u32 pushtok = 0, pushtokn = 0, poptok = 0, poptokn = 0;
	u16 q_size = 0, q_start = 0;
	bdmf_boolean dis_offload = 0, enable = 0;
	u8 tkn_size = 0;
	int r1, r2, r3, r4, r5, r6, r7, r8, r9;

	if (!ctx.remapped || !DQM_BLOCK.addr || !DQM_BLOCK.addr_count ||
	    DQM_BLOCK.addr[0] < ctx.xrdp_virt) {
		pr_warn("xrdp-m3: DIAG %s DQM q%u skipped: DQM RU block not remapped\n",
			tag, q);
		return;
	}
	base = DQM_BLOCK.addr[0];
	r1 = ag_drv_dqm_dqmol_size_get(q, &max_entries, &dis_offload,
					&tkn_size);
	r2 = ag_drv_dqm_dqmol_cfga_get(q, &q_size, &q_start);
	r3 = ag_drv_dqm_dqmol_cfgb_get(q, &enable);
	r4 = ag_drv_dqm_head_ptr_get(q, &head);
	r5 = ag_drv_dqm_tail_ptr_get(q, &tail);
	r6 = ag_drv_dqm_dqmol_pushtoken_get(q, &pushtok);
	r7 = ag_drv_dqm_dqmol_pushtokennext_get(q, &pushtokn);
	r8 = ag_drv_dqm_dqmol_poptoken_get(q, &poptok);
	r9 = ag_drv_dqm_dqmol_poptokennext_get(q, &poptokn);
	pr_info("xrdp-m3: DIAG %s DQM q%u raw@rel=%#x size=%08x cfga=%08x cfgb=%08x | ag rc=%d/%d/%d/%d/%d/%d/%d/%d/%d max_entries=%u dis_offload=%u tkn_size=%u q_size=%u q_start=%#x enable=%u head=%#x tail=%#x pushtok=%#x pushtoknext=%#x poptok=%#x poptoknext=%#x\n",
		tag, q, off,
		readl((void __iomem *)(base + off)),
		readl((void __iomem *)(base + off + 4)),
		readl((void __iomem *)(base + off + 8)),
		r1, r2, r3, r4, r5, r6, r7, r8, r9,
		max_entries, (unsigned)dis_offload,
		(unsigned)tkn_size, (unsigned)q_size, q_start,
		(unsigned)enable, head, tail, pushtok, pushtokn,
		poptok, poptokn);
}

/*
 * task-100: read-only RNR core1 DMA/interrupt config plus QM group8 and
 * q267/q268 pointer/valid counters and DQM q267/q268 state.  No writes.
 */
static void xrdp_m3_diag_rnr_core1_qm8(const char *tag)
{
	void __iomem *p = NULL;
	u32 ddr_raw = 0, psram_raw = 0, gcfg_raw = 0, ictl_raw = 0;
	u32 imsk_raw = 0, st1_raw = 0, st2_raw = 0;
	u32 ddr_base = 0, psram_base = 0;
	u8 ddr_bsz = 0, ddr_off = 0, psram_bsz = 0, psram_off = 0;
	bdmf_boolean dma_old = 0;
	u16 ld = 0, acc = 0, ldio = 0, store = 0;
	rnr_regs_cfg_int_ctrl ictrl;
	rnr_regs_cfg_int_mask imask;
	int r_ddr, r_psram, r_gen, r_ictl, r_imsk, r_st1, r_st2;

	memset(&ictrl, 0, sizeof(ictrl));
	memset(&imask, 0, sizeof(imask));
	if (RNR_REGS_BLOCK.addr && RNR_REGS_BLOCK.addr_count > 1)
		p = (void __iomem *)rnr_regs_virt(1);
	if (!p) {
		pr_warn("xrdp-m3: DIAG %s rnr1 cfg skipped: RNR_REGS core1 unmapped\n", tag);
	} else {
		ddr_raw = readl(p + RNR_REG_DDR_CFG);
		psram_raw = readl(p + RNR_REG_PSRAM_CFG);
		gcfg_raw = readl(p + RNR_REG_GEN_CFG);
		ictl_raw = readl(p + RNR_REG_INT_CTRL);
		imsk_raw = readl(p + RNR_REG_INT_MASK);
		st1_raw = readl(p + RNR_REG_STALL_CNT1);
		st2_raw = readl(p + RNR_REG_STALL_CNT2);
		r_ddr = ag_drv_rnr_regs_cfg_ddr_cfg_get(1, &ddr_base, &ddr_bsz,
							&ddr_off);
		r_psram = ag_drv_rnr_regs_cfg_psram_cfg_get(1, &psram_base,
							&psram_bsz,
							&psram_off);
		r_gen = ag_drv_rnr_regs_cfg_gen_cfg_get(1, &dma_old);
		r_ictl = ag_drv_rnr_regs_cfg_int_ctrl_get(1, &ictrl);
		r_imsk = ag_drv_rnr_regs_cfg_int_mask_get(1, &imask);
		r_st1 = ag_drv_rnr_regs_cfg_stall_cnt1_get(1, &ld, &acc);
		r_st2 = ag_drv_rnr_regs_cfg_stall_cnt2_get(1, &ldio, &store);
		pr_info("xrdp-m3: DIAG %s rnr1 cfg ddr raw=%#010x rc=%d base=%#x buf_size=%u static_off=%u | psram raw=%#010x rc=%d base=%#x buf_size=%u static_off=%u | gen_cfg raw=%#010x rc=%d dma_old=%u | stall1 raw=%#010x rc=%d ld=%u acc=%u | stall2 raw=%#010x rc=%d ldio=%u store=%u\n",
			tag, ddr_raw, r_ddr, ddr_base, (unsigned)ddr_bsz,
			(unsigned)ddr_off, psram_raw, r_psram, psram_base,
			(unsigned)psram_bsz, (unsigned)psram_off, gcfg_raw,
			r_gen, (unsigned)dma_old, st1_raw, r_st1, (unsigned)ld,
			(unsigned)acc, st2_raw, r_st2, (unsigned)ldio,
			(unsigned)store);
		pr_info("xrdp-m3: DIAG %s rnr1 int_ctrl raw=%#010x rc=%d sts=%u,%u,%u,%u,%u,%u,%u,%u,%u,%u fit=%u | int_mask raw=%#010x rc=%d mask=%u,%u,%u,%u,%u,%u,%u,%u,%u,%u\n",
			tag, ictl_raw, r_ictl, (unsigned)ictrl.int0_sts,
			(unsigned)ictrl.int1_sts, (unsigned)ictrl.int2_sts,
			(unsigned)ictrl.int3_sts, (unsigned)ictrl.int4_sts,
			(unsigned)ictrl.int5_sts, (unsigned)ictrl.int6_sts,
			(unsigned)ictrl.int7_sts, (unsigned)ictrl.int8_sts,
			(unsigned)ictrl.int9_sts, (unsigned)ictrl.fit_fail_sts,
			imsk_raw, r_imsk, (unsigned)imask.int0_mask,
			(unsigned)imask.int1_mask, (unsigned)imask.int2_mask,
			(unsigned)imask.int3_mask, (unsigned)imask.int4_mask,
			(unsigned)imask.int5_mask, (unsigned)imask.int6_mask,
			(unsigned)imask.int7_mask, (unsigned)imask.int8_mask,
			(unsigned)imask.int9_mask);
	}
	if (ctx.remapped && QM_BLOCK.addr && QM_BLOCK.addr_count &&
	    QM_BLOCK.addr[0] >= ctx.xrdp_virt) {
		unsigned long qb = QM_BLOCK.addr[0];
		qm_rnr_group_cfg grp;
		u32 p267_raw = readl((void __iomem *)(qb + 0x6000 + 4 * 267));
		u32 p268_raw = readl((void __iomem *)(qb + 0x6000 + 4 * 268));
		u32 u8_raw = readl((void __iomem *)(qb + 0x6500 + 4 * 8));
		u32 tv267_0 = 0, tv267_1 = 0, dv267_0 = 0, dv267_1 = 0;
		u32 tv268_0 = 0, tv268_1 = 0, dv268_0 = 0, dv268_1 = 0;
		u8 p267_wr = 0, p267_rd = 0, p268_wr = 0, p268_rd = 0;
		u8 u8_rd = 0;
		u16 u8_wr = 0;
		int rg, rp267, rp268, ru8;
		int r1, r2, r3, r4, r5, r6, r7, r8;

		memset(&grp, 0, sizeof(grp));
		rg = ag_drv_qm_rnr_group_cfg_get((uint8_t)qm_rnr_group_8, &grp);
		rp267 = ag_drv_qm_pdfifo_ptr_get(267, &p267_wr, &p267_rd);
		rp268 = ag_drv_qm_pdfifo_ptr_get(268, &p268_wr, &p268_rd);
		ru8 = ag_drv_qm_update_fifo_ptr_get(8, &u8_wr, &u8_rd);
		r1 = ag_drv_qm_total_valid_cnt_get(267 * 2, &tv267_0);
		r2 = ag_drv_qm_total_valid_cnt_get(267 * 2 + 1, &tv267_1);
		r3 = ag_drv_qm_dqm_valid_cnt_get(267 * 2, &dv267_0);
		r4 = ag_drv_qm_dqm_valid_cnt_get(267 * 2 + 1, &dv267_1);
		r5 = ag_drv_qm_total_valid_cnt_get(268 * 2, &tv268_0);
		r6 = ag_drv_qm_total_valid_cnt_get(268 * 2 + 1, &tv268_1);
		r7 = ag_drv_qm_dqm_valid_cnt_get(268 * 2, &dv268_0);
		r8 = ag_drv_qm_dqm_valid_cnt_get(268 * 2 + 1, &dv268_1);
		pr_info("xrdp-m3: DIAG %s QM rnr_group_cfg[%u] rc=%d start=%u end=%u pd_base=%#x pd_size=%u upd_base=%#x upd_size=%u bb=%u task=%u enable=%u\n",
			tag, (unsigned)qm_rnr_group_8, rg,
			(unsigned)grp.start_queue, (unsigned)grp.end_queue,
			(unsigned)grp.pd_fifo_base, (unsigned)grp.pd_fifo_size,
			(unsigned)grp.upd_fifo_base, (unsigned)grp.upd_fifo_size,
			(unsigned)grp.rnr_bb_id, (unsigned)grp.rnr_task,
			(unsigned)grp.rnr_enable);
		pr_info("xrdp-m3: DIAG %s QM ptr pdfifo267 raw=%#010x rc=%d wr=%u rd=%u | pdfifo268 raw=%#010x rc=%d wr=%u rd=%u | upd8 raw=%#010x rc=%d wr=%u rd=%u\n",
			tag, p267_raw, rp267, (unsigned)p267_wr,
			(unsigned)p267_rd, p268_raw, rp268, (unsigned)p268_wr,
			(unsigned)p268_rd, u8_raw, ru8, (unsigned)u8_wr,
			(unsigned)u8_rd);
		pr_info("xrdp-m3: DIAG %s QM valid q267 total=%u/%u dqm_valid=%u/%u rc=%d/%d/%d/%d | q268 total=%u/%u dqm_valid=%u/%u rc=%d/%d/%d/%d\n",
			tag, tv267_0, tv267_1, dv267_0, dv267_1, r1, r2, r3, r4,
			tv268_0, tv268_1, dv268_0, dv268_1, r5, r6, r7, r8);
		xrdp_m3_diag_dqm_q(267, tag);
		xrdp_m3_diag_dqm_q(268, tag);
	} else {
		pr_warn("xrdp-m3: DIAG %s QM group8 skipped: QM RU block not remapped\n", tag);
	}
}
static void xrdp_m3_diag_qm_indir_ctrl(const char *tag, bool all)
{
	unsigned long base;
	unsigned int i, n = all ? 4 : 1;

	if (!ctx.remapped || !QM_BLOCK.addr || !QM_BLOCK.addr_count ||
	    QM_BLOCK.addr[0] < ctx.xrdp_virt) {
		pr_warn("xrdp-m3: DIAG %s QM indirect ctrl skipped: QM RU block not remapped\n",
			tag);
		return;
	}
	base = QM_BLOCK.addr[0];
	for (i = 0; i < n; i++) {
		u16 qnum = 0;
		u8 cmd = 0;
		bdmf_boolean done = 0, err = 0;
		int rc = ag_drv_qm_cpu_indr_port_cpu_pd_indirect_ctrl_get(
			(u8)i, &qnum, &cmd, &done, &err);

		pr_info_ratelimited("xrdp-m3: DIAG %s QM_PD_INDIRECT_CTRL[%u] rc=%d queue_num=%u cmd=%u done=%u error=%u raw@%03x=%08x\n",
			tag, i, rc, qnum, (unsigned)cmd, (unsigned)done,
			(unsigned)err, 0x600 + i * 4,
			readl((void __iomem *)(base + 0x600 + i * 4)));
	}
}

static void xrdp_m3_diag_bbh_tx(const char *tag)
{
	unsigned int i;

	/*
	 * LAN BBH_TX AG block ids 0..7; PON id 8 is outside the XRDP remap
	 * window.  p191: the AG block order swaps lport0 (XLMAC1_0_RGMII,
	 * block 4) and lport4 (XLMAC0_0_10G, block 0); blocks 1..3 are
	 * lport1..3 unchanged.  Diagnostic label only.
	 */
	for (i = 0; i < 8; i++) {
		bbh_tx_debug_counters c;
		int lp = (i == 0) ? 4 : (i == 4) ? 0 :
			 (i >= 1 && i <= 3) ? (int)i : -1;
		int rc;

		memset(&c, 0, sizeof(c));
		rc = ag_drv_bbh_tx_debug_counters_get((uint8_t)i, &c);
		pr_info("xrdp-m3: DIAG %s bbh_tx[%u] lport=%d rc=%d srampd=%u ddrpd=%u pddrop=%u stscnt=%u stsdrop=%u msgcnt=%u msgdrop=%u getnextnull=%u lenerr=%u aggrlenerr=%u srampkt=%u ddrpkt=%u flshpkts=%u\n",
			tag, i, lp, rc, c.srampd, c.ddrpd,
			(unsigned)c.pddrop, c.stscnt, (unsigned)c.stsdrop,
			c.msgcnt, (unsigned)c.msgdrop, (unsigned)c.getnextnull,
			(unsigned)c.lenerr, (unsigned)c.aggrlenerr,
			c.srampkt, c.ddrpkt, (unsigned)c.flshpkts);
	}
}

/*
 * RNR core register detail.  RNR_REGS_ADDRS: core0=0x82280000,
 * core1=0x82281000, core2=0x82282000 (not 0x822a1000).  Read-only.
 */
static void xrdp_m3_diag_rnr_core_detail(unsigned int i, const char *tag)
{
	void __iomem *p;
	u32 gctl, wake, ictl, imsk, gcfg, sch, pcs, psts, st1, st2, idle, jmp;
	u32 d0, d1, d2, d3, d4;
	u8 schmode = 0, wakeup = 0;
	bdmf_boolean dma_old = 0;
	u16 pc = 0, ret = 0, jmpu = 0, jmpt = 0;
	u16 ld = 0, acc = 0, ldio = 0, store = 0;
	u32 idc = 0;
	int r_sch, r_wake, r_gen, r_pc, r_idle, r_jmp, r_st1, r_st2;

	if (!RNR_REGS_BLOCK.addr || RNR_REGS_BLOCK.addr_count <= i) {
		pr_warn("xrdp-m3: DIAG %s rnr%u skipped: RNR_REGS block unmapped/too small\n",
			tag, i);
		return;
	}
	p = (void __iomem *)rnr_regs_virt(i);
	if (!p) {
		pr_warn("xrdp-m3: DIAG %s rnr%u skipped: null VA\n", tag, i);
		return;
	}
	gctl = readl(p + RNR_REG_GLOBAL_CTRL);
	wake = readl(p + RNR_REG_CPU_WAKEUP);
	ictl = readl(p + RNR_REG_INT_CTRL);
	imsk = readl(p + RNR_REG_INT_MASK);
	gcfg = readl(p + RNR_REG_GEN_CFG);
	sch = readl(p + RNR_REG_SCH_CFG);
	pcs = readl(p + RNR_REG_PC_STS);
	psts = readl(p + RNR_REG_PROFILING_STS);
	st1 = readl(p + RNR_REG_STALL_CNT1);
	st2 = readl(p + RNR_REG_STALL_CNT2);
	idle = readl(p + RNR_REG_IDLE_CNT1);
	jmp = readl(p + RNR_REG_JMP_CNT);
	d0 = readl(p + 0xd0);
	d1 = readl(p + 0xd4);
	d2 = readl(p + 0xd8);
	d3 = readl(p + 0xdc);
	d4 = readl(p + 0xe0);
	r_sch = ag_drv_rnr_regs_cfg_sch_cfg_get((uint8_t)i, &schmode);
	r_wake = ag_drv_rnr_regs_cfg_cpu_wakeup_get((uint8_t)i, &wakeup);
	r_gen = ag_drv_rnr_regs_cfg_gen_cfg_get((uint8_t)i, &dma_old);
	r_pc = ag_drv_rnr_regs_cfg_pc_sts_get((uint8_t)i, &pc, &ret);
	r_idle = ag_drv_rnr_regs_cfg_idle_cnt1_get((uint8_t)i, &idc);
	r_jmp = ag_drv_rnr_regs_cfg_jmp_cnt_get((uint8_t)i, &jmpu, &jmpt);
	r_st1 = ag_drv_rnr_regs_cfg_stall_cnt1_get((uint8_t)i, &ld, &acc);
	r_st2 = ag_drv_rnr_regs_cfg_stall_cnt2_get((uint8_t)i, &ldio,
						   &store);
	pr_info("xrdp-m3: DIAG %s rnr%u raw gctl=%#010x wake=%#010x int_ctrl=%#010x int_mask=%#010x gen_cfg=%#010x sch_cfg=%#010x pc_sts=%#010x prof_sts=%#010x stall1=%#010x stall2=%#010x idle=%#010x jmp=%#010x raw_d0_e0=%08x,%08x,%08x,%08x,%08x\n",
		tag, i, gctl, wake, ictl, imsk, gcfg, sch, pcs, psts,
		st1, st2, idle, jmp, d0, d1, d2, d3, d4);
	pr_info("xrdp-m3: DIAG %s rnr%u ag rc=%d/%d/%d/%d/%d/%d/%d/%d sch_mode=%u wakeup=%u dma_old=%u pc=%#x ret=%#x idle=%u jmp=%u/%u stall1=%u/%u stall2=%u/%u\n",
		tag, i, r_sch, r_wake, r_gen, r_pc, r_idle, r_jmp, r_st1,
		r_st2, (unsigned)schmode, (unsigned)wakeup,
		(unsigned)dma_old, pc, ret, idc, jmpu, jmpt, ld, acc,
		ldio, store);
	pr_info("xrdp-m3: DIAG %s rnr%u pc_sts_raw=%#010x cur_pc=%#x cur_pc_x4=%#x ret=%#x prof_sts_raw=%#010x trace_wp=%u idle=%u curr_thread=%u active=%u overrun=%u\n",
		tag, i, pcs, pcs & 0x1fff, (pcs & 0x1fff) << 2,
		(pcs >> 16) & 0x1fff, psts, psts & 0x1fff,
		(psts >> 13) & 1, (psts >> 14) & 0xf,
		(psts >> 18) & 1, (psts >> 19) & 1);
}

static void xrdp_m3_diag_phy_scan(void)
{
	static const u16 regs[] = { 0, 1, 2, 3, 9, 10, 17 };
	bus_drv_t *bus = bus_drv_get(BUS_TYPE_6858_LPORT);
	unsigned int port, addr, i;

	if (!lport_ports) {
		pr_warn("xrdp_m3: DIAG phy_scan skipped: lport_ports=0 (no lport initialized; avoiding uninitialized MDIO handle dereference)\n");
		return;
	}
	pr_info("xrdp-m3: DIAG phy_scan note: board host LAN1=port1/vport2, boardparms phy1=addr2; bringup assumes addr=port+1; LPORT MDIO bus has no per-port select so rows repeat per port\n");
	if (!bus || !bus->c22_read) {
		pr_warn("xrdp-m3: DIAG phy_scan skipped: bus_drv_get(6858_LPORT)/c22_read unavailable\n");
		return;
	}
	for (port = 0; port < 4; port++) {
		for (addr = 1; addr <= 5; addr++) {
			u16 v[7] = { 0xffff, 0xffff, 0xffff, 0xffff,
				     0xffff, 0xffff, 0xffff };
			int rc[7];
			phy_dev_t *phy;
			u32 id;
			unsigned int link;
			u16 aux = 0xffff;
			int aux_rc;

			for (i = 0; i < ARRAY_SIZE(regs); i++)
				rc[i] = bus->c22_read(addr, regs[i], &v[i]);
			id = ((u32)v[2] << 16) | v[3];
			link = (v[1] >> 2) & 1;
			phy = phy_dev_get(PHY_TYPE_6858_EGPHY, addr);
			pr_info("xrdp-m3: DIAG phy_scan port=%u addr=%u link=%u id=%#010x regs[0,1,2,3,9,10,17]=%04x,%04x,%04x,%04x,%04x,%04x,%04x rc=%d/%d/%d/%d/%d/%d/%d phy_obj=%s obj_link=%d\n",
				port, addr, link, id,
				v[0], v[1], v[2], v[3], v[4], v[5], v[6],
				rc[0], rc[1], rc[2], rc[3], rc[4], rc[5],
				rc[6], phy ? "present" : "absent",
				phy ? phy->link : -1);
			aux_rc = bus->c22_read(addr, 0x19, &aux);
			if (phy) {
				int st_rc = phy_dev_read_status(phy);
				pr_info("xrdp-m3: DIAG phy_scan port=%u addr=%u AUXSTAT19=%#06x rc=%d status_obj link=%d speed=%s duplex=%s pause rx=%d tx=%d read_status_rc=%d\n",
					port, addr, aux, aux_rc, phy->link,
					xrdp_m3_phy_speed_str(phy->speed),
					xrdp_m3_phy_duplex_str(phy->duplex),
					phy->pause_rx, phy->pause_tx, st_rc);
			} else {
				pr_info("xrdp-m3: DIAG phy_scan port=%u addr=%u AUXSTAT19=%#06x rc=%d read_status_rc=na (no phy object)\n",
					port, addr, aux, aux_rc);
			}
		}
	}
}

/* p206 E3b-3: read-only TX_FLOW_TABLE + DS TC/PBIT queue mapping dump. */
static int xrdp_m3_tx_qos_format(char *buf, size_t size)
{
	int len = 0;
	int port, printed = 0;

	for (port = 0; port < XRD_LPORT_PORT_NUM; port++) {
		u16 tx_flow;
		u8 valid = 0, qptr = 0;
		u8 tcq[8] = {}, pbq[8] = {};
		int i;

		if (!txp[port].ready)
			continue;
		tx_flow = (u16)(0x100U | (unsigned int)(port + 1));
		RDD_TX_FLOW_ENTRY_VALID_READ_G(valid, RDD_TX_FLOW_TABLE_ADDRESS_ARR, tx_flow);
		RDD_TX_FLOW_ENTRY_QOS_TABLE_PTR_READ_G(qptr, RDD_TX_FLOW_TABLE_ADDRESS_ARR, tx_flow);
		if (qptr < RDD_DS_QOS_MAPPER_ID_MAX_TABLES) {
			for (i = 0; i < 8; i++) {
				RDD_TC_TO_QUEUE_8_QUEUE_OFFSET_READ_G(tcq[i],
					RDD_TC_TO_QUEUE_TABLE_ADDRESS_ARR, (u8)qptr, (u8)i);
				RDD_PBIT_TO_QUEUE_8_QUEUE_OFFSET_READ_G(pbq[i],
					RDD_PBIT_TO_QUEUE_TABLE_ADDRESS_ARR, (u8)qptr, (u8)i);
			}
		}
		len += scnprintf(buf + len, size - len,
			"tx_qos[port=%d vport=%u]: tx_flow=%#x valid=%u qos_table_ptr=%u%s qm_q=%u tc_q=%02x%02x%02x%02x%02x%02x%02x%02x pbit_q=%02x%02x%02x%02x%02x%02x%02x%02x\n",
			port, (unsigned)(port + 1), (unsigned)tx_flow,
			(unsigned)valid, (unsigned)qptr,
			(qptr == RDD_QOS_MAPPER_ID_MAX_TABLES) ? " (INVALID/drop)" :
			(qptr >= RDD_DS_QOS_MAPPER_ID_MAX_TABLES ? " (OUT_OF_RANGE)" : ""),
			(unsigned)txp[port].qm_q,
			tcq[0], tcq[1], tcq[2], tcq[3], tcq[4], tcq[5], tcq[6], tcq[7],
			pbq[0], pbq[1], pbq[2], pbq[3], pbq[4], pbq[5], pbq[6], pbq[7]);
		printed++;
	}
	if (!printed)
		len += scnprintf(buf + len, size - len,
			"tx_qos: no ready lport (netdev setup not done or mask empty)\n");
	return len;
}

static void xrdp_m3_diag_tx_qos(const char *tag)
{
	char *buf = kzalloc(2048, GFP_KERNEL);

	if (!buf)
		return;
	xrdp_m3_tx_qos_format(buf, 2048);
	pr_info("xrdp-m3: DIAG tx_qos (%s):\n%s", tag, buf);
	kfree(buf);
}

static void xrdp_m3_diag_tx_path(const char *tag)
{
	pr_info("xrdp-m3: ===== DIAG tx_path start (%s) =====\n", tag);
	xrdp_m3_diag_qm_q(257, tag);
	xrdp_m3_diag_qm_q(258, tag);
	xrdp_m3_diag_dqm_global(tag);
	xrdp_m3_diag_dqm_blocks(tag);
	xrdp_m3_diag_rnr_core_detail(1, tag);
	xrdp_m3_diag_rnr_core_detail(2, tag);
	xrdp_m3_diag_bbh_tx(tag);
	xrdp_m3_diag_tx_qos(tag);
	xrdp_m3_diag_qm_indir_ctrl(tag, true);
	xrdp_m3_diag_lport_stats();
	pr_info("xrdp-m3: ===== DIAG tx_path done (%s) =====\n", tag);
}

/* ---- task-17 diag87: RNR core1 context / image_1 SRAM / QM+DQM dumps ---- */
#define XRD_DIAG87_CTX_PHYS	0x82238000UL
#define XRD_DIAG87_CTX_BYTES	0x800U
#define XRD_DIAG87_IMG1_PHYS	0x82220000UL
#define XRD_DIAG87_IMG1_BYTES	0x4000U
#define XRD_DIAG87_QM_PHYS	0x82100000UL
#define XRD_DIAG87_QM_BYTES	0x5000U
#define XRD_DIAG87_DQM_PHYS	0x82180000UL
#define XRD_DIAG87_DQM_BYTES	0x5000U
#define XRD_DIAG87_DQM_GLOBAL	0x4cU

static inline u32 xrdp_m3_diag87_rdl(void __iomem *base, unsigned int off)
{
	return readl((void __iomem *)((char __iomem *)base + off));
}

static void xrdp_m3_diag87_ctx(void)
{
	static const unsigned int threads[] = { 1, 2, 13, 14 };
	void __iomem *base;
	unsigned int i, w, line;

	base = ioremap(XRD_DIAG87_CTX_PHYS, XRD_DIAG87_CTX_BYTES);
	if (!base) {
		pr_err("xrdp_m3: diag87 ctx ioremap %#lx failed\n",
		       (unsigned long)XRD_DIAG87_CTX_PHYS);
		return;
	}
	pr_info("xrdp_m3: diag87 ctx base=%#lx threads=1,2,13,14 stride=0x80 (32 words/thread raw readl; logical=swab32(raw))\n",
		(unsigned long)XRD_DIAG87_CTX_PHYS);
	for (i = 0; i < ARRAY_SIZE(threads); i++) {
		unsigned int t = threads[i];
		u32 raw[32];

		for (w = 0; w < 32; w++)
			raw[w] = xrdp_m3_diag87_rdl(base, t * 0x80 + w * 4);
		for (line = 0; line < 4; line++) {
			unsigned int b = line * 8;

			pr_info("xrdp_m3: diag87 ctx raw t%u[%02u..%02u]=%08x %08x %08x %08x %08x %08x %08x %08x\n",
				t, b, b + 7, raw[b], raw[b + 1],
				raw[b + 2], raw[b + 3], raw[b + 4],
				raw[b + 5], raw[b + 6], raw[b + 7]);
		}
		pr_info("xrdp_m3: diag87 ctx logical t%u R11/w4=%08x->%08x R12/w5=%08x->%08x R14/w8=%08x->%08x R16/w10=%08x->%08x (holes w3,7,11,15,19,23,27,31)\n",
			t, raw[4], swab32(raw[4]), raw[5], swab32(raw[5]),
			raw[8], swab32(raw[8]), raw[10], swab32(raw[10]));
	}
	iounmap(base);
}

static void xrdp_m3_diag87_mem(void)
{
	void __iomem *base;
	unsigned int off;

	base = ioremap(XRD_DIAG87_IMG1_PHYS, XRD_DIAG87_IMG1_BYTES);
	if (!base) {
		pr_err("xrdp_m3: diag87 img1 ioremap %#lx failed\n",
		       (unsigned long)XRD_DIAG87_IMG1_PHYS);
		return;
	}
	pr_info("xrdp_m3: diag87 img1 dump phys=%#lx offsets 0x13c0..0x177c (raw readl, 8 words/line)\n",
		(unsigned long)XRD_DIAG87_IMG1_PHYS);
	for (off = 0x13c0; off < 0x1780; off += 0x20) {
		pr_info("xrdp_m3: diag87 mem[%04x]=%08x %08x %08x %08x %08x %08x %08x %08x\n",
			off, xrdp_m3_diag87_rdl(base, off),
			xrdp_m3_diag87_rdl(base, off + 4),
			xrdp_m3_diag87_rdl(base, off + 8),
			xrdp_m3_diag87_rdl(base, off + 12),
			xrdp_m3_diag87_rdl(base, off + 16),
			xrdp_m3_diag87_rdl(base, off + 20),
			xrdp_m3_diag87_rdl(base, off + 24),
			xrdp_m3_diag87_rdl(base, off + 28));
	}
	iounmap(base);
}

static void xrdp_m3_diag87_qm_dqm(void)
{
	static const u16 qs[] = { 256, 257, 258, 267, 268 };
	void __iomem *qm, *dqm;
	unsigned int g, i;

	qm = ioremap(XRD_DIAG87_QM_PHYS, XRD_DIAG87_QM_BYTES);
	if (!qm) {
		pr_err("xrdp_m3: diag87 qm ioremap %#lx failed\n",
		       (unsigned long)XRD_DIAG87_QM_PHYS);
	} else {
		for (g = 0; g <= 8; g++) {
			unsigned int o = 0x300 + g * 16;

			pr_info("xrdp_m3: diag87 qm grp%u raw@%03x rnr=%08x qcfg=%08x pdfifo=%08x upd=%08x\n",
				g, o, xrdp_m3_diag87_rdl(qm, o),
				xrdp_m3_diag87_rdl(qm, o + 4),
				xrdp_m3_diag87_rdl(qm, o + 8),
				xrdp_m3_diag87_rdl(qm, o + 12));
		}
		{
			qm_rnr_group_cfg gc;
			int rc;

			memset(&gc, 0, sizeof(gc));
			rc = ag_drv_qm_rnr_group_cfg_get(8, &gc);
			pr_info("xrdp_m3: diag87 qm grp8 ag rc=%d start=%u end=%u pd_base=%#x pd_sz=%u(%u ent) upd_base=%#x upd_sz=%u(%u ent) bb=%u task=%u en=%u\n",
				rc, gc.start_queue, gc.end_queue, gc.pd_fifo_base,
				gc.pd_fifo_size, 2U << (gc.pd_fifo_size & 0x1f),
				gc.upd_fifo_base, gc.upd_fifo_size,
				8U << (gc.upd_fifo_size & 0x1f), gc.rnr_bb_id,
				gc.rnr_task, (unsigned)gc.rnr_enable);
		}
		for (i = 0; i < ARRAY_SIZE(qs); i++) {
			u16 q = qs[i];
			u32 tv0 = 0, tv1 = 0, dv0 = 0, dv1 = 0, dr0 = 0, dr1 = 0;
			u32 wi = q / 32, bit = q & 31;
			u32 f, ne_raw, pr_raw, ctx_raw;
			bdmf_boolean ne = 0, pr = 0, full = 0;
			qm_q_context qcfg;
			int r1, r2, r3, r4, r5, r6, r7, r8, r9, rcfg;

			r1 = ag_drv_qm_total_valid_cnt_get(q * 2, &tv0);
			r2 = ag_drv_qm_total_valid_cnt_get(q * 2 + 1, &tv1);
			r3 = ag_drv_qm_dqm_valid_cnt_get(q * 2, &dv0);
			r4 = ag_drv_qm_dqm_valid_cnt_get(q * 2 + 1, &dv1);
			r5 = ag_drv_qm_drop_counter_get(q * 2, &dr0);
			r6 = ag_drv_qm_drop_counter_get(q * 2 + 1, &dr1);
			r7 = ag_drv_qm_is_queue_not_empty_get(q, &ne);
			r8 = ag_drv_qm_is_queue_pop_ready_get(q, &pr);
			r9 = ag_drv_qm_is_queue_full_get(q, &full);
			f = xrdp_m3_diag87_rdl(qm, 0x40 + wi * 4);
			ne_raw = xrdp_m3_diag87_rdl(qm, 0x70 + wi * 4);
			pr_raw = xrdp_m3_diag87_rdl(qm, 0xa0 + wi * 4);
			ctx_raw = xrdp_m3_diag87_rdl(qm, 0x800 + q * 4);
			memset(&qcfg, 0, sizeof(qcfg));
			rcfg = drv_qm_queue_get_config((rdp_qm_queue_idx_t)q, &qcfg);
			pr_info("xrdp_m3: diag87 qm q%u total_valid pkt/byte=%u/%u dqm_valid=%u/%u drop=%u/%u ne=%u pr=%u full=%u raw f@%03x=%08x(%u) ne@%03x=%08x(%u) pr@%03x=%08x(%u) rc=%d/%d/%d/%d/%d/%d/%d/%d/%d\n",
				q, tv0, tv1, dv0, dv1, dr0, dr1,
				(unsigned)ne, (unsigned)pr, (unsigned)full,
				0x40 + wi * 4, f, (f >> bit) & 1,
				0x70 + wi * 4, ne_raw, (ne_raw >> bit) & 1,
				0xa0 + wi * 4, pr_raw, (pr_raw >> bit) & 1,
				r1, r2, r3, r4, r5, r6, r7, r8, r9);
			pr_info("xrdp_m3: diag87 qm q%u ctx raw@%03x=%08x cfg rc=%d wred=%u copy_ddr=%u ddr_copy_dis=%u agg_dis=%u fpm_ug=%u excl=%u res=%u\n",
				q, 0x800 + q * 4, ctx_raw, rcfg,
				(unsigned)qcfg.wred_profile,
				(unsigned)qcfg.copy_to_ddr,
				(unsigned)qcfg.ddr_copy_disable,
				(unsigned)qcfg.aggregation_disable,
				(unsigned)qcfg.fpm_ug,
				(unsigned)qcfg.exclusive_priority,
				(unsigned)qcfg.res_profile);
		}
		iounmap(qm);
	}

	dqm = ioremap(XRD_DIAG87_DQM_PHYS, XRD_DIAG87_DQM_BYTES);
	if (!dqm) {
		pr_err("xrdp_m3: diag87 dqm ioremap %#lx failed\n",
		       (unsigned long)XRD_DIAG87_DQM_PHYS);
		return;
	}
	{
		u32 fpm = 0, buf_base = 0, tokens = 0, pushed = 0, popped = 0;
		u8 buf_size = 0;
		int r1, r2, r3, r4, r5, r6;

		r1 = ag_drv_dqm_fpm_addr_get(&fpm);
		r2 = ag_drv_dqm_buf_size_get(&buf_size);
		r3 = ag_drv_dqm_buf_base_get(&buf_base);
		r4 = ag_drv_dqm_tokens_used_get(&tokens);
		r5 = ag_drv_dqm_num_pushed_get(&pushed);
		r6 = ag_drv_dqm_num_popped_get(&popped);
		pr_info("xrdp_m3: diag87 dqm global raw irq_sts@0x50=%08x irq_msk@0x54=%08x tokens@0x64=%08x pushed@0x68=%08x popped@0x6c=%08x status@0x800=%08x diag_sel@0x70=%08x | ag rc=%d/%d/%d/%d/%d/%d fpm=%#x buf_size=%u buf_base=%#x tokens=%u pushed=%u popped=%u queued=%u\n",
			xrdp_m3_diag87_rdl(dqm, XRD_DIAG87_DQM_GLOBAL + 0x4),
			xrdp_m3_diag87_rdl(dqm, XRD_DIAG87_DQM_GLOBAL + 0x8),
			xrdp_m3_diag87_rdl(dqm, XRD_DIAG87_DQM_GLOBAL + 0x18),
			xrdp_m3_diag87_rdl(dqm, XRD_DIAG87_DQM_GLOBAL + 0x1c),
			xrdp_m3_diag87_rdl(dqm, XRD_DIAG87_DQM_GLOBAL + 0x20),
			xrdp_m3_diag87_rdl(dqm, XRD_DIAG87_DQM_GLOBAL + 0x7b4),
			xrdp_m3_diag87_rdl(dqm, XRD_DIAG87_DQM_GLOBAL + 0x24),
			r1, r2, r3, r4, r5, r6, fpm, (unsigned)buf_size,
			buf_base, tokens, pushed, popped, pushed - popped);
	}
	{
		u32 max_entries = 0, head = 0, tail = 0;
		u32 pushtok = 0, pushtokn = 0, poptok = 0, poptokn = 0;
		u16 q_size = 0, q_start = 0;
		bdmf_boolean dis_offload = 0, enable = 0;
		u8 tkn_size = 0;
		int r1, r2, r3, r4, r5, r6, r7, r8, r9;

		r1 = ag_drv_dqm_dqmol_size_get(268, &max_entries, &dis_offload, &tkn_size);
		r2 = ag_drv_dqm_dqmol_cfga_get(268, &q_size, &q_start);
		r3 = ag_drv_dqm_dqmol_cfgb_get(268, &enable);
		r4 = ag_drv_dqm_head_ptr_get(268, &head);
		r5 = ag_drv_dqm_tail_ptr_get(268, &tail);
		r6 = ag_drv_dqm_dqmol_pushtoken_get(268, &pushtok);
		r7 = ag_drv_dqm_dqmol_pushtokennext_get(268, &pushtokn);
		r8 = ag_drv_dqm_dqmol_poptoken_get(268, &poptok);
		r9 = ag_drv_dqm_dqmol_poptokennext_get(268, &poptokn);
		pr_info("xrdp_m3: diag87 dqm q268 ag size rc=%d max_entries=%u dis_offload=%u tkn_size=%u cfga rc=%d q_size=%u q_start=%#x cfgb rc=%d enable=%u head rc=%d %#x tail rc=%d %#x pushtok rc=%d %#x pushtoknext rc=%d %#x poptok rc=%d %#x poptoknext rc=%d %#x\n",
			r1, max_entries, (unsigned)dis_offload, (unsigned)tkn_size,
			r2, (unsigned)q_size, (unsigned)q_start,
			r3, (unsigned)enable, r4, head, r5, tail,
			r6, pushtok, r7, pushtokn, r8, poptok, r9, poptokn);
	}
	pr_info("xrdp_m3: diag87 dqm q268 raw autogen@0x4180 size=%08x cfga=%08x cfgb=%08x | legacy@0x4300 size=%08x cfga=%08x cfgb=%08x\n",
		xrdp_m3_diag87_rdl(dqm, 0x4180), xrdp_m3_diag87_rdl(dqm, 0x4184),
		xrdp_m3_diag87_rdl(dqm, 0x4188), xrdp_m3_diag87_rdl(dqm, 0x4300),
		xrdp_m3_diag87_rdl(dqm, 0x4304), xrdp_m3_diag87_rdl(dqm, 0x4308));
	pr_info("xrdp_m3: diag87 dqm q257 raw autogen@0x4020 size=%08x cfga=%08x cfgb=%08x | q258 autogen@0x4040 size=%08x cfga=%08x cfgb=%08x\n",
		xrdp_m3_diag87_rdl(dqm, 0x4020), xrdp_m3_diag87_rdl(dqm, 0x4024),
		xrdp_m3_diag87_rdl(dqm, 0x4028), xrdp_m3_diag87_rdl(dqm, 0x4040),
		xrdp_m3_diag87_rdl(dqm, 0x4044), xrdp_m3_diag87_rdl(dqm, 0x4048));
	pr_info("xrdp_m3: diag87 dqm q256 raw autogen@0x4000 size=%08x cfga=%08x cfgb=%08x | q267 autogen@0x4160 size=%08x cfga=%08x cfgb=%08x | q267 legacy@0x42c0 size=%08x cfga=%08x cfgb=%08x\n",
		xrdp_m3_diag87_rdl(dqm, 0x4000), xrdp_m3_diag87_rdl(dqm, 0x4004),
		xrdp_m3_diag87_rdl(dqm, 0x4008), xrdp_m3_diag87_rdl(dqm, 0x4160),
		xrdp_m3_diag87_rdl(dqm, 0x4164), xrdp_m3_diag87_rdl(dqm, 0x4168),
		xrdp_m3_diag87_rdl(dqm, 0x42c0), xrdp_m3_diag87_rdl(dqm, 0x42c4),
		xrdp_m3_diag87_rdl(dqm, 0x42c8));
	iounmap(dqm);
}

static void xrdp_m3_diag87(void)
{
	pr_info("xrdp_m3: diag87 start (read-only; RNR core1 ctx/image_1/QM+DQM)\n");
	xrdp_m3_diag87_ctx();
	xrdp_m3_diag87_mem();
	xrdp_m3_diag87_qm_dqm();
	pr_info("xrdp_m3: diag87 done\n");
}

/* task-40 E6: QM PDFIFO_PTR (0x6000+4*q) / UPDATE_FIFO_PTR (0x6500+4*n) via QM RU block. */
static void xrdp_m3_diag_e6_qm_ptrs(void)
{
	static const u16 qs[] = { 256, 257, 258, 267, 268 };
	unsigned long base;
	unsigned int i, g;

	if (!ctx.remapped || !QM_BLOCK.addr || !QM_BLOCK.addr_count ||
	    QM_BLOCK.addr[0] < ctx.xrdp_virt) {
		pr_warn("xrdp_m3: E6 qm ptrs skipped: QM RU block not remapped\n");
		return;
	}
	base = QM_BLOCK.addr[0];
	pr_info("xrdp_m3: E6 QM RU pointers base=%#lx pdfifo@0x6000+4*q update_fifo@0x6500+4*n\n",
		base);
	for (i = 0; i < ARRAY_SIZE(qs); i++) {
		u16 q = qs[i];
		unsigned int off = 0x6000 + 4 * q;
		u32 raw = readl((void __iomem *)(base + off));
		u8 aw = 0, ar = 0;
		int rc = ag_drv_qm_pdfifo_ptr_get(q, &aw, &ar);

		pr_info("xrdp_m3: E6 PDFIFO_PTR q%u off=%#x raw=%08x WR_PTR[3:0]=%u RD_PTR[11:8]=%u | ag rc=%d wr=%u rd=%u\n",
			q, off, raw, raw & 0x0000000fU,
			(raw >> 8) & 0x0000000fU, rc, aw, ar);
	}
	for (i = 0; i < 16; i++) {
		unsigned int off = 0x6500 + 4 * i;
		u32 raw = readl((void __iomem *)(base + off));
		u16 aw = 0;
		u8 ar = 0;
		int rc = ag_drv_qm_update_fifo_ptr_get(i, &aw, &ar);

		pr_info("xrdp_m3: E6 UPDATE_FIFO_PTR[%02u] off=%#x raw=%08x WR_PTR[8:0]=%u RD_PTR[15:9]=%u | ag rc=%d wr=%u rd=%u\n",
			i, off, raw, raw & 0x000001ffU,
			(raw >> 9) & 0x0000007fU, rc, aw, ar);
	}
	for (g = 4; g <= 5; g++) {
		unsigned int off = 0x300 + g * 16;
		u32 r0 = readl((void __iomem *)(base + off));
		u32 r1 = readl((void __iomem *)(base + off + 4));
		u32 r2 = readl((void __iomem *)(base + off + 8));
		u32 r3 = readl((void __iomem *)(base + off + 12));
		qm_rnr_group_cfg gc;
		int rc;

		memset(&gc, 0, sizeof(gc));
		rc = ag_drv_qm_rnr_group_cfg_get((uint8_t)g, &gc);
		pr_info("xrdp_m3: E6 QM rnr_grp%u raw@%03x rnr=%08x qcfg=%08x pdfifo=%08x upd=%08x | ag rc=%d start=%u end=%u pd_base=%#x pd_sz=%u(%u ent) upd_base=%#x upd_sz=%u(%u ent) bb=%u task=%u en=%u\n",
			g, off, r0, r1, r2, r3, rc, gc.start_queue,
			gc.end_queue, gc.pd_fifo_base, gc.pd_fifo_size,
			2U << (gc.pd_fifo_size & 0x1f), gc.upd_fifo_base,
			gc.upd_fifo_size, 8U << (gc.upd_fifo_size & 0x1f),
			gc.rnr_bb_id, gc.rnr_task,
			(unsigned)gc.rnr_enable);
	}
}

static void xrdp_m3_diag_ing_filter(const char *tag)
{
	u32 rb_en = 0, rb_act = 0;
	u8 rb_bypass = 0;

	if (!xrdp_m3_ing_filter_mask) {
		pr_info("xrdp_m3: diag ing_filter[%s] disabled mask=0x0 action=0x0 (default profile 0x3f untouched)\n",
			tag);
		return;
	}
	if (!ctx.remapped) {
		pr_warn("xrdp_m3: diag ing_filter[%s] skipped: RU blocks not remapped (mask=0x%08x)\n",
			tag, xrdp_m3_ing_filter_mask);
		return;
	}
	RDD_INGRESS_FILTER_CTRL_ENABLE_VECTOR_READ_G(rb_en,
		RDD_INGRESS_FILTER_PROFILE_TABLE_ADDRESS_ARR,
		XRD_ING_FILTER_PROFILE);
	RDD_INGRESS_FILTER_CTRL_ACTION_VECTOR_READ_G(rb_act,
		RDD_INGRESS_FILTER_PROFILE_TABLE_ADDRESS_ARR,
		XRD_ING_FILTER_PROFILE);
	RDD_INGRESS_FILTER_CTRL_CPU_BYPASS_READ_G(rb_bypass,
		RDD_INGRESS_FILTER_PROFILE_TABLE_ADDRESS_ARR,
		XRD_ING_FILTER_PROFILE);
	pr_info("xrdp_m3: diag ing_filter[%s] profile=0x%x mask=0x%08x action=0x%08x rb_enable=0x%08x rb_action=0x%08x cpu_bypass=%u\n",
		tag, XRD_ING_FILTER_PROFILE, xrdp_m3_ing_filter_mask,
		xrdp_m3_ing_filter_action, rb_en, rb_act,
		(unsigned)rb_bypass);
}

static void xrdp_m3_diag_copy_state(const char *tag, bool dump_ctx);

/* ===== m8l1w1 C phase: LAN1-5G (port4 = XLMAC0_0_10G / XFI / BCM54991L) read-only probe ===== */
#define XFI_LPORT_CNTRL_OFF	0x4000u
#define XFI_LPORT_MDIO_CMD_OFF	0x5400u
#define XFI_LPORT_MDIO_CFG_OFF	0x5404u
#define XFI_LPORT_MDIO_DOFF	0x5408u
#define XFI_XLMAC4_OFF		0x2000u
#define XFI_XLMAC_CONF4_OFF	0x5200u

/*
 * Raw clause-45 read through the LPORT MDIO block (lport window + 0x5400 /
 * 0x5404).  Touches only the MDIO CFG latch (free-run clock, divider 12,
 * clause = C45; restored byte-identically on exit) and the MDIO CMD
 * transaction words (address phase then read phase, busy poll, sticky-fail
 * W1C).  QM / BBH / lane / scheduler registers are only read.
 */
static int xrdp_m3_xfi_c45_rd(unsigned long lport, u8 phy, u8 dev, u16 reg,
			      u16 *out, u32 *cmd_addr, u32 *cmd_rd)
{
	void __iomem *cmd = (void __iomem *)(lport + XFI_LPORT_MDIO_CMD_OFF);
	void __iomem *cfg = (void __iomem *)(lport + XFI_LPORT_MDIO_CFG_OFF);
	u32 orig_cfg, new_cfg, c, w;
	int i, rc = 0;

	if (out)
		*out = 0;
	if (cmd_addr)
		*cmd_addr = 0;
	if (cmd_rd)
		*cmd_rd = 0;

	orig_cfg = readl(cfg);
	new_cfg = orig_cfg | (1u << 13);	/* free_run_clk_enable */
	new_cfg &= ~(0xffu << 4);
	new_cfg |= (12u << 4);			/* mdio_clk_divider = 12 */
	new_cfg &= ~1u;				/* mdio_clause = 0 (C45) */
	if (new_cfg != orig_cfg)
		writel(new_cfg, cfg);

	c = readl(cmd);
	if (c & (1u << 29)) {			/* START_BUSY stuck before start */
		rc = -EBUSY;
		goto restore;
	}
	if (c & (1u << 28)) {			/* stale sticky FAIL: W1C */
		w = (c & ~((3u << 26) | (1u << 29))) | (1u << 28);
		writel(w, cmd);
		c = readl(cmd);
		if (c & (1u << 28)) {
			rc = -EIO;
			goto restore;
		}
	}

	/* C45 address phase: op = 0 (MDIO_CL45_ADDRESS), data = reg */
	w = ((u32)(phy & 0x1f) << 21) | ((u32)(dev & 0x1f) << 16) |
	    (reg & 0xffff);
	writel(w | (1u << 29), cmd);
	for (i = 0; i < 1000; i++) {
		c = readl(cmd);
		if (!(c & (1u << 29)))
			break;
		udelay(10);
	}
	if (cmd_addr)
		*cmd_addr = c;
	if (c & (1u << 29)) {
		rc = -ETIMEDOUT;
		goto clr_fail;
	}
	if (c & (1u << 28)) {
		rc = -EIO;
		goto clr_fail;
	}

	/* C45 read phase: op = 3 (MDIO_CL45_RD), data = CMD readback */
	w = (3u << 26) | ((u32)(phy & 0x1f) << 21) |
	    ((u32)(dev & 0x1f) << 16) | (c & 0xffff);
	writel(w | (1u << 29), cmd);
	for (i = 0; i < 1000; i++) {
		c = readl(cmd);
		if (!(c & (1u << 29)))
			break;
		udelay(10);
	}
	if (cmd_rd)
		*cmd_rd = c;
	if (c & (1u << 29)) {
		rc = -ETIMEDOUT;
		goto clr_fail;
	}
	if (c & (1u << 28)) {
		rc = -EIO;
		goto clr_fail;
	}
	if (out)
		*out = (u16)(c & 0xffff);
	goto restore;

clr_fail:
	/* best-effort sticky-fail clear so a later normal driver load is not poisoned */
	c = readl(cmd);
	if (c & (1u << 28)) {
		w = (c & ~((3u << 26) | (1u << 29))) | (1u << 28);
		writel(w, cmd);
	}
restore:
	if (new_cfg != orig_cfg)
		writel(orig_cfg, cfg);
	return rc;
}

static void xrdp_m3_xfi_phy_read(unsigned long lport, u8 phy, u8 dev, u16 reg,
				 const char *what)
{
	u16 d = 0;
	u32 ca = 0, cr = 0;
	int rc = xrdp_m3_xfi_c45_rd(lport, phy, dev, reg, &d, &ca, &cr);

	pr_info("xrdp-m3: XFI-PROBE 6) phy 0x%02x dev 0x%02x reg 0x%04x (%s) rc=%d val=0x%04x (cmd_addr=%#010x cmd_rd=%#010x)\n",
		phy, dev, reg, what, rc, d, ca, cr);
}

static void xrdp_m3_xfi_probe(void)
{
	unsigned long lport = bcm_io_block_address[LPORT_IDX];
	unsigned int i;
	u32 v;

	pr_info("xrdp-m3: XFI-PROBE ===== m8l1w1 C phase LAN1-5G read-only probe =====\n");
	pr_info("xrdp-m3: XFI-PROBE env: xfi_port=%d lport_ports=%#x nd_lport_mask=%#x stage=%d xfi_probe=%d lport_va=%#lx xrdp_va=%#lx remapped=%d\n",
		bcm_misc_xfi_port_get(), lport_ports, nd_lport_mask, stage,
		xfi_probe, lport, ctx.xrdp_virt, (int)ctx.remapped);
	if (!lport) {
		pr_warn("xrdp-m3: XFI-PROBE skipped: LPORT window not mapped\n");
		return;
	}

	/* 1) port mode mux */
	v = readl((void __iomem *)(lport + XFI_LPORT_CNTRL_OFF + 4));
	pr_info("xrdp-m3: XFI-PROBE 1) lport_cntrl@+0x4000=%#010x gport_sel[7:0]=%#02x p0_mode=%u p4_mode=%u timeout_rst_dis=%u (next+4=%#010x)\n",
		(unsigned)readl((void __iomem *)(lport + XFI_LPORT_CNTRL_OFF)),
		(unsigned)(readl((void __iomem *)(lport + XFI_LPORT_CNTRL_OFF)) & 0xff),
		(unsigned)((readl((void __iomem *)(lport + XFI_LPORT_CNTRL_OFF)) >> 8) & 1),
		(unsigned)((readl((void __iomem *)(lport + XFI_LPORT_CNTRL_OFF)) >> 9) & 1),
		(unsigned)((readl((void __iomem *)(lport + XFI_LPORT_CNTRL_OFF)) >> 10) & 1),
		(unsigned)v);

	/* 2) XLMAC4 (port4) direct registers (lo half at +0x2000, hi half at +0x5204) */
	{
		unsigned long x4 = lport + XFI_XLMAC4_OFF;
		u32 ctrl = readl((void __iomem *)(x4 + 0x00));
		u32 mode = readl((void __iomem *)(x4 + 0x08));
		u32 txc = readl((void __iomem *)(x4 + 0x20));
		u32 txsa = readl((void __iomem *)(x4 + 0x28));
		u32 rxc = readl((void __iomem *)(x4 + 0x30));
		u32 rxsa = readl((void __iomem *)(x4 + 0x38));
		u32 rxmax = readl((void __iomem *)(x4 + 0x40));
		u32 pause = readl((void __iomem *)(x4 + 0x68));
		u32 eee = readl((void __iomem *)(x4 + 0xd0));
		u32 conf_hi = readl((void __iomem *)(lport + XFI_XLMAC_CONF4_OFF + 4));

		pr_info("xrdp-m3: XFI-PROBE 2) xlmac4@+0x2000 CTRL=%#010x(tx_en=%u rx_en=%u soft_rst=%u sw_link=%u link_sel=%u) MODE=%#010x(hdr=%u speed=%u) CONF_HI@+0x5204=%#010x\n",
			(unsigned)ctrl, (unsigned)(ctrl & 1),
			(unsigned)((ctrl >> 1) & 1), (unsigned)((ctrl >> 6) & 1),
			(unsigned)((ctrl >> 12) & 1), (unsigned)((ctrl >> 13) & 1),
			(unsigned)mode, (unsigned)(mode & 7),
			(unsigned)((mode >> 4) & 7), (unsigned)conf_hi);
		pr_info("xrdp-m3: XFI-PROBE 2) xlmac4 TX_CTRL=%#010x TX_SA=%#010x RX_CTRL=%#010x RX_SA=%#010x RX_MAX=%#010x(size=%u) PAUSE=%#010x EEE=%#010x\n",
			(unsigned)txc, (unsigned)txsa, (unsigned)rxc,
			(unsigned)rxsa, (unsigned)rxmax,
			(unsigned)(rxmax & 0x3fff), (unsigned)pause,
			(unsigned)eee);
	}

	/* 3) BBH_TX4 (remapped VA) */
	if (BBH_TX_ADDRS[4] >= ctx.xrdp_virt) {
		unsigned long b = BBH_TX_ADDRS[4];
		bbh_tx_bbh_ddr_cfg ddr;
		bbh_tx_common_configurations_txrstcmd rst;
		bbh_tx_common_configurations_clk_gate_cntrl cg;
		bbh_tx_common_configurations_ddrtmbasel ddrlo;
		bbh_tx_debug_counters dc;
		u8 type = 0, pdrnr0 = 0, pdrnr1 = 0, dbgsel = 0, maxgn = 0;
		u8 task = 0, wk0 = 0, wk1 = 0, empty = 0;
		u16 tcont = 0, skb = 0, ptr = 0;
		u16 pb0 = 0, pb1 = 0, ps0 = 0, ps1 = 0, th0 = 0, th1 = 0;
		u16 pbt0 = 0, pbt1 = 0, psram = 0, ddrsz = 0, psrambase = 0;
		bdmf_boolean fr = 0, sf = 0, pdlim = 0, eee_en = 0, ts_en = 0;
		int rc_type, rc_ddr, rc_src, rc_rnr1, rc_rnr2, rc_sbpm;
		int rc_rst, rc_dbg, rc_cg, rc_ddrlo, rc_df, rc_th, rc_pbt;
		int rc_pbte, rc_pde, rc_eee, rc_ts, rc_wk, rc_dc, rc_pb0, rc_ps0;

		memset(&ddr, 0, sizeof(ddr));
		memset(&rst, 0, sizeof(rst));
		memset(&cg, 0, sizeof(cg));
		memset(&ddrlo, 0, sizeof(ddrlo));
		memset(&dc, 0, sizeof(dc));

		rc_type = ag_drv_bbh_tx_mac_type_get(4, &type);
		rc_ddr = ag_drv_bbh_tx_bbh_ddr_cfg_get(4, &ddr);
		rc_src = ag_drv_bbh_tx_rnr_src_id_get(4, &pdrnr0, &pdrnr1);
		rc_rnr1 = ag_drv_bbh_tx_common_configurations_rnrcfg_1_get(4, 0, &tcont, &skb);
		rc_rnr2 = ag_drv_bbh_tx_common_configurations_rnrcfg_2_get(4, 0, &ptr, &task);
		rc_sbpm = ag_drv_bbh_tx_common_configurations_sbpmcfg_get(4, &fr, &sf, &maxgn);
		rc_rst = ag_drv_bbh_tx_common_configurations_txrstcmd_get(4, &rst);
		rc_dbg = ag_drv_bbh_tx_common_configurations_dbgsel_get(4, &dbgsel);
		rc_cg = ag_drv_bbh_tx_common_configurations_clk_gate_cntrl_get(4, &cg);
		rc_ddrlo = ag_drv_bbh_tx_common_configurations_ddrtmbasel_get(4, 0, &ddrlo);
		rc_df = ag_drv_bbh_tx_common_configurations_dfifoctrl_get(4, &psram, &ddrsz, &psrambase);
		rc_th = ag_drv_bbh_tx_lan_configurations_txthresh_get(4, &th0, &th1);
		rc_pbt = ag_drv_bbh_tx_lan_configurations_pd_byte_th_get(4, &pbt0, &pbt1);
		rc_pbte = ag_drv_bbh_tx_lan_configurations_pd_byte_th_en_get(4, &pdlim);
		rc_pde = ag_drv_bbh_tx_lan_configurations_pdempty_get(4, &empty);
		rc_eee = ag_drv_bbh_tx_lan_configurations_eee_get(4, &eee_en);
		rc_ts = ag_drv_bbh_tx_lan_configurations_ts_get(4, &ts_en);
		rc_wk = ag_drv_bbh_tx_lan_configurations_pdwkuph_get(4, &wk0, &wk1);
		rc_pb0 = ag_drv_bbh_tx_lan_configurations_pdbase_get(4, &pb0, &pb1);
		rc_ps0 = ag_drv_bbh_tx_lan_configurations_pdsize_get(4, &ps0, &ps1);
		rc_dc = ag_drv_bbh_tx_debug_counters_get(4, &dc);

		pr_info("xrdp-m3: XFI-PROBE 3) bbh_tx4 va=%#lx mactype rc=%d type=%u | ddr rc=%d bufsize=%u byteresul=%u ddrtxoffset=%u hnsize=%u/%u | rnrsrc rc=%d %u/%u | rnrcfg1 rc=%d tcont=%#x skb=%#x | rnrcfg2 rc=%d ptr=%#x task=%u\n",
			b, rc_type, type, rc_ddr, ddr.bufsize,
			(unsigned)ddr.byteresul, ddr.ddrtxoffset,
			ddr.hnsize0, ddr.hnsize1, rc_src, pdrnr0, pdrnr1,
			rc_rnr1, tcont, skb, rc_rnr2, ptr, task);
		pr_info("xrdp-m3: XFI-PROBE 3) bbh_tx4 sbpmcfg rc=%d freenocntxt=%u specialfree=%u maxgn=%u | ddrtmbasel rc=%d addr0=%#x addr1=%#x | dfifoctrl rc=%d psram=%u ddr=%u psrambase=%u\n",
			rc_sbpm, (unsigned)fr, (unsigned)sf, maxgn,
			rc_ddrlo, ddrlo.addr[0], ddrlo.addr[1],
			rc_df, psram, ddrsz, psrambase);
		pr_info("xrdp-m3: XFI-PROBE 3) bbh_tx4 lan pdbase rc=%d %#x/%#x pdsize rc=%d %#x/%#x pdwkuph rc=%d %u/%u pd_byte_th rc=%d %#x/%#x en=%u pdempty=%u txthresh=%#x/%#x eee=%u ts=%u\n",
			rc_pb0, pb0, pb1, rc_ps0, ps0, ps1, rc_wk, wk0, wk1,
			rc_pbt, pbt0, pbt1, (unsigned)pdlim, empty, th0, th1,
			(unsigned)eee_en, (unsigned)ts_en);
		pr_info("xrdp-m3: XFI-PROBE 3) bbh_tx4 txrstcmd rc=%d cntxt=%u pd=%u dma=%u sdma=%u bpm=%u sbpm=%u ok=%u ddr=%u sram=%u skb=%u sts=%u req=%u msg=%u gnxt=%u fbn=%u | dbgsel rc=%d %u\n",
			rc_rst, (unsigned)rst.cntxtrst, (unsigned)rst.pdfiforst,
			(unsigned)rst.dmaptrrst, (unsigned)rst.sdmaptrrst,
			(unsigned)rst.bpmfiforst, (unsigned)rst.sbpmfiforst,
			(unsigned)rst.okfiforst, (unsigned)rst.ddrfiforst,
			(unsigned)rst.sramfiforst, (unsigned)rst.skbptrrst,
			(unsigned)rst.stsfiforst, (unsigned)rst.reqfiforst,
			(unsigned)rst.msgfiforst, (unsigned)rst.gnxtfiforst,
			(unsigned)rst.fbnfiforst, rc_dbg, dbgsel);
		pr_info("xrdp-m3: XFI-PROBE 3) bbh_tx4 clk_gate rc=%d bypass=%u timer=%u ka_en=%u ka_intrvl=%u ka_cyc=%u | dbgcnt rc=%d srampd=%u ddrpd=%u pddrop=%u stscnt=%u stsdrop=%u msgcnt=%u msgdrop=%u gnxtnull=%u lenerr=%u aggrlenerr=%u srampkt=%u ddrpkt=%u flshpkts=%u\n",
			rc_cg, (unsigned)cg.bypass_clk_gate, cg.timer_val,
			(unsigned)cg.keep_alive_en, cg.keep_alive_intrvl,
			cg.keep_alive_cyc, rc_dc, dc.srampd, dc.ddrpd, dc.pddrop,
			dc.stscnt, dc.stsdrop, dc.msgcnt, dc.msgdrop,
			dc.getnextnull, dc.lenerr, dc.aggrlenerr, dc.srampkt,
			dc.ddrpkt, dc.flshpkts);
		pr_info("xrdp-m3: XFI-PROBE 3) bbh_tx4 raw: 000=%08x 004=%08x 008=%08x 00c=%08x 010=%08x 018=%08x 020=%08x 024=%08x 028=%08x 02c=%08x 034=%08x 03c=%08x\n",
			(unsigned)readl((void __iomem *)(b + 0x00)),
			(unsigned)readl((void __iomem *)(b + 0x04)),
			(unsigned)readl((void __iomem *)(b + 0x08)),
			(unsigned)readl((void __iomem *)(b + 0x0c)),
			(unsigned)readl((void __iomem *)(b + 0x10)),
			(unsigned)readl((void __iomem *)(b + 0x18)),
			(unsigned)readl((void __iomem *)(b + 0x20)),
			(unsigned)readl((void __iomem *)(b + 0x24)),
			(unsigned)readl((void __iomem *)(b + 0x28)),
			(unsigned)readl((void __iomem *)(b + 0x2c)),
			(unsigned)readl((void __iomem *)(b + 0x34)),
			(unsigned)readl((void __iomem *)(b + 0x3c)));
		pr_info("xrdp-m3: XFI-PROBE 3) bbh_tx4 raw: 040=%08x 044=%08x 048=%08x 0b0=%08x 0b4=%08x 0b8=%08x 400=%08x 404=%08x 450=%08x 454=%08x\n",
			(unsigned)readl((void __iomem *)(b + 0x40)),
			(unsigned)readl((void __iomem *)(b + 0x44)),
			(unsigned)readl((void __iomem *)(b + 0x48)),
			(unsigned)readl((void __iomem *)(b + 0xb0)),
			(unsigned)readl((void __iomem *)(b + 0xb4)),
			(unsigned)readl((void __iomem *)(b + 0xb8)),
			(unsigned)readl((void __iomem *)(b + 0x400)),
			(unsigned)readl((void __iomem *)(b + 0x404)),
			(unsigned)readl((void __iomem *)(b + 0x450)),
			(unsigned)readl((void __iomem *)(b + 0x454)));
		pr_info("xrdp-m3: XFI-PROBE 3) bbh_tx4 raw: 500=%08x 504=%08x 550=%08x 554=%08x 600=%08x 604=%08x 608=%08x 60c=%08x 610=%08x 700=%08x 704=%08x 708=%08x 710=%08x 728=%08x 730=%08x 738=%08x\n",
			(unsigned)readl((void __iomem *)(b + 0x500)),
			(unsigned)readl((void __iomem *)(b + 0x504)),
			(unsigned)readl((void __iomem *)(b + 0x550)),
			(unsigned)readl((void __iomem *)(b + 0x554)),
			(unsigned)readl((void __iomem *)(b + 0x600)),
			(unsigned)readl((void __iomem *)(b + 0x604)),
			(unsigned)readl((void __iomem *)(b + 0x608)),
			(unsigned)readl((void __iomem *)(b + 0x60c)),
			(unsigned)readl((void __iomem *)(b + 0x610)),
			(unsigned)readl((void __iomem *)(b + 0x700)),
			(unsigned)readl((void __iomem *)(b + 0x704)),
			(unsigned)readl((void __iomem *)(b + 0x708)),
			(unsigned)readl((void __iomem *)(b + 0x710)),
			(unsigned)readl((void __iomem *)(b + 0x728)),
			(unsigned)readl((void __iomem *)(b + 0x730)),
			(unsigned)readl((void __iomem *)(b + 0x738)));
	} else {
		pr_warn("xrdp-m3: XFI-PROBE 3) bbh_tx4 skipped: BBH_TX_ADDRS[4]=%#lx not remapped (xrdp_virt=%#lx)\n",
			BBH_TX_ADDRS[4], ctx.xrdp_virt);
	}

	/* 4) BBH_RX4 raw registers (all offsets AG-defined inside the 0x2000 window) */
	if (BBH_RX_ADDRS[4] >= ctx.xrdp_virt) {
		unsigned long r = BBH_RX_ADDRS[4];

		pr_info("xrdp-m3: XFI-PROBE 4) bbh_rx4 va=%#lx raw 000..03c: %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x\n",
			r,
			(unsigned)readl((void __iomem *)(r + 0x00)),
			(unsigned)readl((void __iomem *)(r + 0x04)),
			(unsigned)readl((void __iomem *)(r + 0x08)),
			(unsigned)readl((void __iomem *)(r + 0x0c)),
			(unsigned)readl((void __iomem *)(r + 0x10)),
			(unsigned)readl((void __iomem *)(r + 0x14)),
			(unsigned)readl((void __iomem *)(r + 0x18)),
			(unsigned)readl((void __iomem *)(r + 0x1c)),
			(unsigned)readl((void __iomem *)(r + 0x20)),
			(unsigned)readl((void __iomem *)(r + 0x24)),
			(unsigned)readl((void __iomem *)(r + 0x28)),
			(unsigned)readl((void __iomem *)(r + 0x2c)),
			(unsigned)readl((void __iomem *)(r + 0x30)),
			(unsigned)readl((void __iomem *)(r + 0x34)),
			(unsigned)readl((void __iomem *)(r + 0x38)),
			(unsigned)readl((void __iomem *)(r + 0x3c)));
		pr_info("xrdp-m3: XFI-PROBE 4) bbh_rx4 raw 040..07c: %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x\n",
			(unsigned)readl((void __iomem *)(r + 0x40)),
			(unsigned)readl((void __iomem *)(r + 0x44)),
			(unsigned)readl((void __iomem *)(r + 0x48)),
			(unsigned)readl((void __iomem *)(r + 0x4c)),
			(unsigned)readl((void __iomem *)(r + 0x50)),
			(unsigned)readl((void __iomem *)(r + 0x54)),
			(unsigned)readl((void __iomem *)(r + 0x58)),
			(unsigned)readl((void __iomem *)(r + 0x5c)),
			(unsigned)readl((void __iomem *)(r + 0x60)),
			(unsigned)readl((void __iomem *)(r + 0x64)),
			(unsigned)readl((void __iomem *)(r + 0x68)),
			(unsigned)readl((void __iomem *)(r + 0x6c)),
			(unsigned)readl((void __iomem *)(r + 0x70)),
			(unsigned)readl((void __iomem *)(r + 0x74)),
			(unsigned)readl((void __iomem *)(r + 0x78)),
			(unsigned)readl((void __iomem *)(r + 0x7c)));
	} else {
		pr_warn("xrdp-m3: XFI-PROBE 4) bbh_rx4 skipped: BBH_RX_ADDRS[4]=%#lx not remapped (xrdp_virt=%#lx)\n",
			BBH_RX_ADDRS[4], ctx.xrdp_virt);
	}

	/* 4b) P1 (m8l1w2): BBH instance index check - read BBH_TX0/RX0 sideways
	 * with TX4/RX4 (bbh_id_e: BBH_ID_XLMAC1_0_RGMII=0, BBH_ID_XLMAC0_0_10G=4;
	 * CFE data_path_init.c normal_viq=(bbh==0||4)?4-bbh:bbh). Read-only.
	 */
	{
		static const unsigned int bbh_ids[2] = { 0, 4 };
		unsigned int bi;

		for (bi = 0; bi < ARRAY_SIZE(bbh_ids); bi++) {
			unsigned int id = bbh_ids[bi];

			if (BBH_TX_ADDRS[id] >= ctx.xrdp_virt) {
				unsigned long b = BBH_TX_ADDRS[id];
				u8 pdr0 = 0, pdr1 = 0, tsk = 0, dbs = 0, mgn = 0;
				u8 mt = 0;
				bdmf_boolean fr = 0, sf = 0;
				u16 tcont = 0, skb = 0, ptr = 0;
				u16 pb0 = 0, pb1 = 0, ps0 = 0, ps1 = 0;
				bbh_tx_bbh_ddr_cfg ddr;
				int rt, rsrc, rrn1, rrn2, rsb, rdc;

				rt = ag_drv_bbh_tx_mac_type_get(id, &mt);
				rsrc = ag_drv_bbh_tx_rnr_src_id_get(id, &pdr0, &pdr1);
				rrn1 = ag_drv_bbh_tx_common_configurations_rnrcfg_1_get(id, 0, &tcont, &skb);
				rrn2 = ag_drv_bbh_tx_common_configurations_rnrcfg_2_get(id, 0, &ptr, &tsk);
				rsb = ag_drv_bbh_tx_common_configurations_sbpmcfg_get(id, &fr, &sf, &mgn);
				memset(&ddr, 0, sizeof(ddr));
				rdc = ag_drv_bbh_tx_bbh_ddr_cfg_get(id, &ddr);
				(void)ag_drv_bbh_tx_common_configurations_dbgsel_get(id, &dbs);
				(void)ag_drv_bbh_tx_lan_configurations_pdbase_get(id, &pb0, &pb1);
				(void)ag_drv_bbh_tx_lan_configurations_pdsize_get(id, &ps0, &ps1);
				pr_info("xrdp-m3: XFI-PROBE 3b) bbh_tx[%u] va=%#lx mactype rc=%d type=%u ddr rc=%d bufsize=%u byteresul=%u ddrtxoffset=%u hnsize=%u/%u rnrsrc rc=%d %u/%u rnrcfg1 rc=%d tcont=%#x skb=%#x rnrcfg2 rc=%d ptr=%#x task=%u sbpmcfg rc=%d freenocntxt=%u specialfree=%u maxgn=%u dbgsel=%u pdbase=%#x/%#x pdsize=%#x/%#x\n",
					id, b, rt, mt, rdc, ddr.bufsize,
					(unsigned)ddr.byteresul, ddr.ddrtxoffset,
					ddr.hnsize0, ddr.hnsize1, rsrc, pdr0, pdr1,
					rrn1, tcont, skb, rrn2, ptr, tsk, rsb,
					(unsigned)fr, (unsigned)sf, mgn, dbs,
					pb0, pb1, ps0, ps1);
				pr_info("xrdp-m3: XFI-PROBE 3b) bbh_tx[%u] raw: 000=%08x 004=%08x 00c=%08x 010=%08x 018=%08x 020=%08x 024=%08x 028=%08x 02c=%08x 03c=%08x 0b0=%08x 0b4=%08x 0b8=%08x 400=%08x 450=%08x 500=%08x 550=%08x 600=%08x 604=%08x 608=%08x 60c=%08x 610=%08x 700=%08x 730=%08x 738=%08x\n",
					id,
					(unsigned)readl((void __iomem *)(b + 0x00)),
					(unsigned)readl((void __iomem *)(b + 0x04)),
					(unsigned)readl((void __iomem *)(b + 0x0c)),
					(unsigned)readl((void __iomem *)(b + 0x10)),
					(unsigned)readl((void __iomem *)(b + 0x18)),
					(unsigned)readl((void __iomem *)(b + 0x20)),
					(unsigned)readl((void __iomem *)(b + 0x24)),
					(unsigned)readl((void __iomem *)(b + 0x28)),
					(unsigned)readl((void __iomem *)(b + 0x2c)),
					(unsigned)readl((void __iomem *)(b + 0x3c)),
					(unsigned)readl((void __iomem *)(b + 0xb0)),
					(unsigned)readl((void __iomem *)(b + 0xb4)),
					(unsigned)readl((void __iomem *)(b + 0xb8)),
					(unsigned)readl((void __iomem *)(b + 0x400)),
					(unsigned)readl((void __iomem *)(b + 0x450)),
					(unsigned)readl((void __iomem *)(b + 0x500)),
					(unsigned)readl((void __iomem *)(b + 0x550)),
					(unsigned)readl((void __iomem *)(b + 0x600)),
					(unsigned)readl((void __iomem *)(b + 0x604)),
					(unsigned)readl((void __iomem *)(b + 0x608)),
					(unsigned)readl((void __iomem *)(b + 0x60c)),
					(unsigned)readl((void __iomem *)(b + 0x610)),
					(unsigned)readl((void __iomem *)(b + 0x700)),
					(unsigned)readl((void __iomem *)(b + 0x730)),
					(unsigned)readl((void __iomem *)(b + 0x738)));
			} else {
				pr_warn("xrdp-m3: XFI-PROBE 3b) bbh_tx[%u] skipped: va=%#lx not remapped (xrdp_virt=%#lx)\n",
					id, BBH_TX_ADDRS[id], ctx.xrdp_virt);
			}
			if (BBH_RX_ADDRS[id] >= ctx.xrdp_virt) {
				unsigned long r = BBH_RX_ADDRS[id];

				pr_info("xrdp-m3: XFI-PROBE 4b) bbh_rx[%u] va=%#lx raw 000..03c: %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x\n",
					id, r,
					(unsigned)readl((void __iomem *)(r + 0x00)),
					(unsigned)readl((void __iomem *)(r + 0x04)),
					(unsigned)readl((void __iomem *)(r + 0x08)),
					(unsigned)readl((void __iomem *)(r + 0x0c)),
					(unsigned)readl((void __iomem *)(r + 0x10)),
					(unsigned)readl((void __iomem *)(r + 0x14)),
					(unsigned)readl((void __iomem *)(r + 0x18)),
					(unsigned)readl((void __iomem *)(r + 0x1c)),
					(unsigned)readl((void __iomem *)(r + 0x20)),
					(unsigned)readl((void __iomem *)(r + 0x24)),
					(unsigned)readl((void __iomem *)(r + 0x28)),
					(unsigned)readl((void __iomem *)(r + 0x2c)),
					(unsigned)readl((void __iomem *)(r + 0x30)),
					(unsigned)readl((void __iomem *)(r + 0x34)),
					(unsigned)readl((void __iomem *)(r + 0x38)),
					(unsigned)readl((void __iomem *)(r + 0x3c)));
				pr_info("xrdp-m3: XFI-PROBE 4b) bbh_rx[%u] raw 040..07c: %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x\n",
					id,
					(unsigned)readl((void __iomem *)(r + 0x40)),
					(unsigned)readl((void __iomem *)(r + 0x44)),
					(unsigned)readl((void __iomem *)(r + 0x48)),
					(unsigned)readl((void __iomem *)(r + 0x4c)),
					(unsigned)readl((void __iomem *)(r + 0x50)),
					(unsigned)readl((void __iomem *)(r + 0x54)),
					(unsigned)readl((void __iomem *)(r + 0x58)),
					(unsigned)readl((void __iomem *)(r + 0x5c)),
					(unsigned)readl((void __iomem *)(r + 0x60)),
					(unsigned)readl((void __iomem *)(r + 0x64)),
					(unsigned)readl((void __iomem *)(r + 0x68)),
					(unsigned)readl((void __iomem *)(r + 0x6c)),
					(unsigned)readl((void __iomem *)(r + 0x70)),
					(unsigned)readl((void __iomem *)(r + 0x74)),
					(unsigned)readl((void __iomem *)(r + 0x78)),
					(unsigned)readl((void __iomem *)(r + 0x7c)));
			} else {
				pr_warn("xrdp-m3: XFI-PROBE 4b) bbh_rx[%u] skipped: va=%#lx not remapped (xrdp_virt=%#lx)\n",
					id, BBH_RX_ADDRS[id], ctx.xrdp_virt);
			}
		}
	}

	/* 5) DS schedq[0] (core0 + 0x1800) + RX flow 295/287 + QM q160..163 */
	if (RNR_MEM_BLOCK.addr && RNR_MEM_BLOCK.addr_count > 0 &&
	    RNR_MEM_BLOCK.addr[0] >= ctx.xrdp_virt) {
		unsigned long core0 = RNR_MEM_BLOCK.addr[0];
		u8 *tab = (u8 *)(core0 + RDD_DS_TM_SCHEDULING_QUEUE_TABLE_ADDRESS_ARR[0]);

		pr_info("xrdp-m3: XFI-PROBE 5) ds schedq table @core0+0x%x=%#lx (160 entries x 8B)\n",
			(unsigned)RDD_DS_TM_SCHEDULING_QUEUE_TABLE_ADDRESS_ARR[0],
			(unsigned long)tab);
		for (i = 0; i < 8; i++) {
			u8 *e = tab + i * 8;
			pr_info("xrdp-m3: XFI-PROBE 5) schedq[%u]: %02x %02x %02x %02x %02x %02x %02x %02x | prefetch=%u block_type=%u enable=%u bbh_q=%u rl_en=%u sched_idx=%u qbitmask=%#x rl_idx=%u quantum=%u deficit=%u\n",
				i, e[0], e[1], e[2], e[3], e[4], e[5], e[6], e[7],
				(unsigned)(e[0] >> 7), (unsigned)((e[1] >> 7) & 1),
				(unsigned)((e[1] >> 6) & 1), (unsigned)(e[1] & 0x3f),
				(unsigned)((e[2] >> 7) & 1), (unsigned)(e[2] & 0x7f),
				(unsigned)e[3], (unsigned)e[4], (unsigned)e[5],
				(unsigned)((e[6] << 8) | e[7]));
		}
		for (i = 8; i < 160; i++) {
			u8 *e = tab + i * 8;
			unsigned int k;
			bool nz = false;

			for (k = 0; k < 8; k++)
				nz = nz || e[k];
			if (!nz)
				continue;
			pr_info("xrdp-m3: XFI-PROBE 5) schedq[%u] nonzero: %02x %02x %02x %02x %02x %02x %02x %02x\n",
				i, e[0], e[1], e[2], e[3], e[4], e[5], e[6], e[7]);
		}
		xrdp_m3_dump_rx_flow(295, "xfi-probe");
		xrdp_m3_dump_rx_flow(287, "xfi-probe");
		xrdp_m3_dump_default_flow(295, "xfi-probe");
		xrdp_m3_dump_default_flow(287, "xfi-probe");
		xrdp_m3_diag_qm_q(160, "xfi-probe");
		xrdp_m3_diag_qm_q(161, "xfi-probe");
		xrdp_m3_diag_qm_q(162, "xfi-probe");
		xrdp_m3_diag_qm_q(163, "xfi-probe");
	} else {
		pr_warn("xrdp-m3: XFI-PROBE 5) ds schedq skipped: core0 RNR_MEM_BLOCK unmapped\n");
	}

	/* 6) raw C45 PHY ID/status through LPORT MDIO (PHY 0x1e = BCM54991L EXT3) */
	pr_info("xrdp-m3: XFI-PROBE 6) lport_mdio before: cfg@+0x5404=%#010x cmd@+0x5400=%#010x data@+0x5408=%#010x\n",
		(unsigned)readl((void __iomem *)(lport + XFI_LPORT_MDIO_CFG_OFF)),
		(unsigned)readl((void __iomem *)(lport + XFI_LPORT_MDIO_CMD_OFF)),
		(unsigned)readl((void __iomem *)(lport + XFI_LPORT_MDIO_DOFF)));
	xrdp_m3_xfi_phy_read(lport, 0x1e, 1, 0x0002, "dev1 reg2 PHY_ID1 expect 0x3590");
	xrdp_m3_xfi_phy_read(lport, 0x1e, 1, 0x0003, "dev1 reg3 PHY_ID2 expect 0x5085");
	xrdp_m3_xfi_phy_read(lport, 0x1e, 1, 0x0000, "dev1 reg0 control");
	xrdp_m3_xfi_phy_read(lport, 0x1e, 0x1e, 0x400d, "dev30 0x400d status link/speed");
	xrdp_m3_xfi_phy_read(lport, 0x1e, 0x1e, 0x4037, "dev30 0x4037 cmd if status");
	xrdp_m3_xfi_phy_read(lport, 0x1e, 0x1e, 0x400e, "dev30 0x400e change strap");
	xrdp_m3_xfi_phy_read(lport, 0x1e, 0x1e, 0x4005, "dev30 0x4005 cmd code");
	pr_info("xrdp-m3: XFI-PROBE 6) lport_mdio after: cfg@+0x5404=%#010x cmd@+0x5400=%#010x\n",
		(unsigned)readl((void __iomem *)(lport + XFI_LPORT_MDIO_CFG_OFF)),
		(unsigned)readl((void __iomem *)(lport + XFI_LPORT_MDIO_CMD_OFF)));
	pr_info("xrdp-m3: XFI-PROBE done\n");
}

static void xrdp_m3_diag_all(const char *tag)
{
	pr_info("xrdp-m3: ===== READ-ONLY DIAG start (%s) mtu_size=%d link_cfg=%d =====\n",
		tag, mtu_size, link_cfg);
	xrdp_m3_diag_ing_filter(tag);
	if (!ctx.remapped) {
		pr_warn("xrdp-m3: DIAG XRDP RU blocks not remapped; skipping XLIF/BBH_RX/table/RNR/ring/dispatcher reads\n");
	} else {
		pr_info("xrdp_m3: DIAG cpu_redirect_mode param=%d readback=%u\n",
			cpu_redirect_mode, xrdp_m3_cpu_redirect_read());
		xrdp_m3_diag_xlif_rx();
		xrdp_m3_diag_bbh_rx();
		xrdp_m3_diag_tables();
		xrdp_m3_diag_rnr();
		xrdp_m3_diag_cpu_rings();
		xrdp_m3_diag_rec_rings();
		xrdp_m3_diag_feed_ring();
		xrdp_m3_diag_rnr_core1_mem();
		xrdp_m3_diag_dispatcher();
		xrdp_m3_diag_cpu_tables();
	xrdp_m3_diag_e6_qm_ptrs();
	xrdp_m3_diag_tx_path(tag);
	xrdp_m3_diag_copy_state(tag, false);
	xrdp_m3_sfp_dp_diag(tag);
	if (diag87)
			xrdp_m3_diag87();
	}
	xrdp_m3_diag_sa_flush();
	xrdp_m3_diag_arl();
	{
		char *rbuf = kzalloc(1536, GFP_KERNEL);
		u8 rb4 = 0;
		void __iomem *fp = ioremap(0x82400000UL + 0x1b68, 0x8);

		if (fp) {
			rb4 = readb(fp + 4);
			iounmap(fp);
		}
		pr_info("xrdp-m3: DIAG M2 (%s): m2_version=%s ffc_param=%d ffc_core4_byte4=%#x full_flow_cache=%u def_flow_mode=%d def_flow_sel=%d def_flow_extra=%#x m2_flow_sel_mask=%#x bridge_iso_map=%#x e3_vport=%d m2_natc_added=%d e5_enable=%d m2_natc_fwd=%d m2_natc_tx_vport=%u e5_dir=%d e5_phy_egress=%d e5_tx_flow=%d e5_to_lan=%d e5_actions=%#x e5_fwd_action=%d e5_qos_method=%d e5_tc=%d e5_l2_offset=%d e5_l2_hdr_size=%d e5_l2_tags=%d e5_queue=%d\n",
			tag, XRD_M3_VERSION, ffc, rb4, (unsigned)((rb4 >> 7) & 1),
			def_flow_mode, def_flow_sel, def_flow_extra,
			m2_flow_sel_mask,
			bridge_iso_map, e3_vport, (int)m2_natc.added,
			e5_enable, (int)m2_natc.is_fwd, m2_natc.tx_vport,
			e5_dir, e5_phy_egress, e5_tx_flow, e5_to_lan,
			(unsigned)(e5_actions & 0xffff), e5_fwd_action,
			e5_qos_method, e5_tc, e5_l2_offset, e5_l2_hdr_size,
			e5_l2_tags, e5_queue);
		if (rbuf) {
			xrdp_m3_m2_reason_off(rbuf, 1536, 0);
			pr_info("%s", rbuf);
			kfree(rbuf);
		}
	}
	xrdp_m3_diag_xlmac();
	xrdp_m3_diag_lport_stats();
	xrdp_m3_diag_phy_scan();
	if (xfi_probe)
		xrdp_m3_xfi_probe();
	pr_info("xrdp-m3: ===== READ-ONLY DIAG done (%s) =====\n", tag);
}

/* task-63: compact read-only copy-path snapshot for t13/t14, QM/DQM and VIQ28. */
static void xrdp_m3_diag_psram_state(const char *tag)
{
	psram_configurations_clk_gate_cntrl cg;
	psram_cfg_ctrl cc;
	psram_pm_counters_arb arb;
	uint32_t last_rd = 0, last_wr = 0, acc_rd = 0, acc_wr = 0;
	unsigned long base;
	int r1, r2, r3, r4;

	memset(&cg, 0, sizeof(cg));
	memset(&cc, 0, sizeof(cc));
	memset(&arb, 0, sizeof(arb));
	r1 = ag_drv_psram_configurations_clk_gate_cntrl_get(&cg);
	r2 = ag_drv_psram_cfg_ctrl_get(&cc);
	r3 = ag_drv_psram_pm_counters_arb_get(&arb);
	r4 = ag_drv_psram_pm_counters_cnt_acc_get(&last_rd, &last_wr,
					      &acc_rd, &acc_wr);
	if (!PSRAM_BLOCK.addr || !PSRAM_BLOCK.addr_count ||
	    PSRAM_BLOCK.addr[0] < ctx.xrdp_virt) {
		pr_warn("xrdp-m3: DIAG %s PSRAM skipped: PSRAM_BLOCK unmapped (ag rc=%d/%d/%d/%d)\n",
			tag, r1, r2, r3, r4);
		return;
	}
	base = PSRAM_BLOCK.addr[0];
	pr_info("xrdp-m3: DIAG %s PSRAM va=%#lx raw clk_gate[0x8000c]=%#010x cfg[0x80000]=%#010x | ag rc=%d/%d/%d/%d bypass=%u timer=%u ka_en=%u ka_intrvl=%u ka_cyc=%u perm=%u comb=%u full=%u | pm arb=%u/%u/%u/%u/%u cnt_acc last_rd=%u last_wr=%u acc_rd=%u acc_wr=%u\n",
		tag, base,
		(unsigned int)readl((void __iomem *)(base + 0x8000c)),
		(unsigned int)readl((void __iomem *)(base + 0x80000)),
		r1, r2, r3, r4, (unsigned)cg.bypass_clk_gate,
		(unsigned)cg.timer_val, (unsigned)cg.keep_alive_en,
		(unsigned)cg.keep_alive_intrvl, (unsigned)cg.keep_alive_cyc,
		(unsigned)cc.perm_en, (unsigned)cc.comb_en,
		(unsigned)cc.comb_full, arb.arb_comb_banks_val,
		arb.arb_comb4_val, arb.arb_comb_val, arb.arb_arb_val,
		arb.arb_req_val, last_rd, last_wr, acc_rd, acc_wr);
}

/* task-89: read-only helpers for RNR_MEM core1, q268 PDFIFO/DQM and VIQ28 0x13f4. */
static unsigned long xrdp_m3_rnr_mem_va(void)
{
	if (!ctx.remapped || !RNR_MEM_BLOCK.addr || RNR_MEM_BLOCK.addr_count < 2)
		return 0;
	return RNR_MEM_BLOCK.addr[1] >= ctx.xrdp_virt ?
		RNR_MEM_BLOCK.addr[1] : 0;
}

static bool xrdp_m3_q268_state(u32 *raw_out, u32 *pend_out, u32 *qdqm_out)
{
	u32 raw, wr, rd, pend, pushed = 0, popped = 0, qdqm = 0xffffffffu;

	if (raw_out)
		*raw_out = 0xffffffffu;
	if (pend_out)
		*pend_out = 0xffu;
	if (qdqm_out)
		*qdqm_out = 0xffffffffu;
	if (!ctx.remapped || !QM_BLOCK.addr || !QM_BLOCK.addr_count ||
	    QM_BLOCK.addr[0] < ctx.xrdp_virt)
		return false;
	raw = readl((void __iomem *)(QM_BLOCK.addr[0] + 0x6000 + 4 * 268));
	wr = raw & 0xf;
	rd = (raw >> 8) & 0xf;
	pend = (wr - rd) & 0xf;
	if (!ag_drv_dqm_num_pushed_get(&pushed) &&
	    !ag_drv_dqm_num_popped_get(&popped) && pushed >= popped)
		qdqm = pushed - popped;
	if (raw_out)
		*raw_out = raw;
	if (pend_out)
		*pend_out = pend;
	if (qdqm_out)
		*qdqm_out = qdqm;
	return true;
}

static void xrdp_m3_diag_credit_compare(const char *tag)
{
	unsigned long mva = xrdp_m3_rnr_mem_va();
	u32 r0 = 0, r1 = 0, r2 = 0, r3 = 0, cmd = 0, exp_avail = 0;
	u16 viq = 0, av8 = 0, qsz = 0, trgt = 0;
	bdmf_boolean dest = 0;
	u8 bb = 0;
	int rc;

	if (mva) {
		r0 = readl((void __iomem *)(mva + 0x13f0));
		r1 = readl((void __iomem *)(mva + 0x13f4));
		r2 = readl((void __iomem *)(mva + 0x13f8));
		r3 = readl((void __iomem *)(mva + 0x13fc));
		cmd = swab32(r1);
		av8 = (u16)swab16((u16)(r2 & 0xffff));
	}
	rc = ag_drv_dsptchr_credit_cnt_get(28, &viq);
	(void)ag_drv_dsptchr_q_size_params_get(28, &qsz);
	(void)ag_drv_dsptchr_queue_mapping_crdt_cfg_get(28, &bb, &trgt);
	(void)ag_drv_dsptchr_queue_mapping_q_dest_get(28, &dest);
	if (mva)
		exp_avail = ((u32)viq + 4096u - 16u) & 0xfffu;
	pr_info("xrdp-m3: DIAG %s VIQ28 credit compare: AG credit=%u qsize=%u dest=%u bb=%u trgt=%#x rc=%d | RNR1 0x13f0=%#010x 0x13f4_raw=%#010x swab32=%u delta_vs_AG=%d | 0x13f8_raw=%#010x low16_swab16=%u expected=(credit-16)&0xfff=%u match=%d | 0x13fc=%#010x mem_va=%#lx\n",
		tag, viq, qsz, (unsigned)dest, bb, trgt, rc, r0, r1, cmd,
		(int)viq - (int)cmd, r2, av8, exp_avail,
		(mva && av8 == exp_avail) ? 1 : 0, r3, mva);
}

struct xrdp_m3_sample_snap {
	u32 w1678[2], w13d0[4], w13f0[4], w400[16];
	u32 q268, pend, dqm_queued;
	u32 pcs, psts, wake;
	u16 viq, av8;
	u32 c17, last13, last14, n13, n14;
};

static bool xrdp_m3_sample_fill(struct xrdp_m3_sample_snap *s,
				u32 *last13, u32 *last14, u32 *n13, u32 *n14)
{
	unsigned long mva = xrdp_m3_rnr_mem_va();
	unsigned long rva;
	unsigned int i, thr;
	u32 pcs = 0, psts = 0, wake = 0;
	u16 viq = 0;
	int rc;

	if (!mva)
		return false;
	for (i = 0; i < 2; i++)
		s->w1678[i] = readl((void __iomem *)(mva + 0x1678 + 4 * i));
	for (i = 0; i < 4; i++) {
		s->w13d0[i] = readl((void __iomem *)(mva + 0x13d0 + 4 * i));
		s->w13f0[i] = readl((void __iomem *)(mva + 0x13f0 + 4 * i));
	}
	for (i = 0; i < 16; i++)
		s->w400[i] = readl((void __iomem *)(mva + 0x400 + 4 * i));
	if (!xrdp_m3_q268_state(&s->q268, &s->pend, &s->dqm_queued)) {
		s->q268 = 0xffffffffu;
		s->pend = 0xffu;
		s->dqm_queued = 0xffffffffu;
	}
	rva = rnr_regs_virt(1);
	if (RNR_REGS_BLOCK.addr_count > 1 && rva >= ctx.xrdp_virt) {
		pcs = readl((void __iomem *)(rva + RNR_REG_PC_STS));
		psts = readl((void __iomem *)(rva + RNR_REG_PROFILING_STS));
		wake = readl((void __iomem *)(rva + RNR_REG_CPU_WAKEUP));
	}
	thr = (psts >> 14) & 0xf;
	if (thr == 13) {
		*last13 = (pcs & 0x1fff) << 2;
		(*n13)++;
	} else if (thr == 14) {
		*last14 = (pcs & 0x1fff) << 2;
		(*n14)++;
	}
	s->pcs = pcs;
	s->psts = psts;
	s->wake = wake;
	rc = ag_drv_dsptchr_credit_cnt_get(28, &viq);
	s->viq = rc ? 0xffffu : viq;
	s->c17 = swab32(s->w13f0[1]);
	s->av8 = (u16)swab16((u16)(s->w13f0[2] & 0xffff));
	s->last13 = *last13;
	s->last14 = *last14;
	s->n13 = *n13;
	s->n14 = *n14;
	return true;
}

static u32 xrdp_m3_sample_diff(const struct xrdp_m3_sample_snap *s,
			       const struct xrdp_m3_sample_snap *p, bool first)
{
	u32 chg = 0;

	if (first)
		return 0xffffffffu;
	if (memcmp(s->w1678, p->w1678, sizeof(s->w1678)))
		chg |= 1u << 0;
	if (memcmp(s->w13d0, p->w13d0, sizeof(s->w13d0)))
		chg |= 1u << 1;
	if (memcmp(s->w13f0, p->w13f0, sizeof(s->w13f0)))
		chg |= 1u << 2;
	if (memcmp(s->w400, p->w400, sizeof(s->w400)))
		chg |= 1u << 3;
	if (s->q268 != p->q268 || s->pend != p->pend)
		chg |= 1u << 4;
	if (s->pcs != p->pcs)
		chg |= 1u << 5;
	if (s->psts != p->psts)
		chg |= 1u << 6;
	if (s->last13 != p->last13)
		chg |= 1u << 7;
	if (s->last14 != p->last14)
		chg |= 1u << 8;
	if (s->viq != p->viq || s->c17 != p->c17 || s->av8 != p->av8)
		chg |= 1u << 9;
	if (s->dqm_queued != p->dqm_queued)
		chg |= 1u << 10;
	return chg;
}

static void xrdp_m3_sample_print(unsigned int idx, u64 t_ms, u64 dt_us,
				 bool first, u32 chg,
				 const struct xrdp_m3_sample_snap *s,
				 const struct xrdp_m3_sample_snap *prev)
{
	u32 nz = 0;
	unsigned int i;

	for (i = 0; i < 16; i++)
		if (s->w400[i])
			nz |= 1u << i;
	pr_info("xrdp-m3: sample[%u] t=%llums dt=%lluus chg=%#x | 1678=%08x,%08x | 13d0=%08x,%08x,%08x,%08x | 13f0=%08x,%08x,%08x,%08x | 400nz=%04x | q268=%08x pend=%u qdqm=%u | pcs=%08x(pc=%03x ret=%03x) | psts=%08x(thr=%u idle=%u act=%u ovr=%u) | t13pc=%03x(n%u) t14pc=%03x(n%u) | viq=%u cmd17=%u av8=%u | wake=%#010x\n",
		idx, (unsigned long long)t_ms, (unsigned long long)dt_us, chg,
		s->w1678[0], s->w1678[1],
		s->w13d0[0], s->w13d0[1], s->w13d0[2], s->w13d0[3],
		s->w13f0[0], s->w13f0[1], s->w13f0[2], s->w13f0[3], nz,
		s->q268, s->pend, s->dqm_queued,
		s->pcs, (s->pcs & 0x1fff) << 2, (s->pcs >> 16) & 0x1fff,
		s->psts, (s->psts >> 14) & 0xf, (s->psts >> 13) & 1,
		(s->psts >> 18) & 1, (s->psts >> 19) & 1,
		s->last13, s->n13, s->last14, s->n14,
		s->viq, s->c17, s->av8, s->wake);
	if (first) {
		pr_info("xrdp-m3: sample[%u] 400raw[0x400..43f]=%08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x\n",
			idx, s->w400[0], s->w400[1], s->w400[2], s->w400[3],
			s->w400[4], s->w400[5], s->w400[6], s->w400[7],
			s->w400[8], s->w400[9], s->w400[10], s->w400[11],
			s->w400[12], s->w400[13], s->w400[14], s->w400[15]);
	} else if (chg & (1u << 3)) {
		char d4[192];
		size_t dp = 0;

		for (i = 0; i < 16; i++) {
			if (s->w400[i] != prev->w400[i] && dp < sizeof(d4))
				dp += scnprintf(d4 + dp, sizeof(d4) - dp,
						 "%s0x%x:%08x", dp ? " " : "",
						 0x400 + 4 * i, s->w400[i]);
		}
		pr_info("xrdp-m3: sample[%u] 400chg=[%s]\n", idx, d4);
	}
}

static int xrdp_m3_sample_fn(void *arg)
{
	struct xrdp_m3_sample_snap prev, cur;
	u64 start = ktime_get_ns(), last = start;
	u64 dur_ns = (u64)sample_dur_ms * 1000000ULL;
	u64 intv_ns = (u64)sample_interval_ms * 1000000ULL;
	unsigned int idx = 0, lines = 0, capped = 0;
	u32 last13 = 0xffffffffu, last14 = 0xffffffffu, n13 = 0, n14 = 0;
	bool first = true;
	int rc = 0;

	(void)arg;
	memset(&prev, 0, sizeof(prev));
	pr_info("xrdp-m3: sampler start dur_ms=%u interval_ms=%u max_lines=%u (read-only; chg bits: 0=1678 1=13d0 2=13f0 3=400 4=q268 5=pcs 6=psts 7=t13pc 8=t14pc 9=viq/cmd17/av8 10=dqm_queued)\n",
		sample_dur_ms, sample_interval_ms, sample_max_lines);
	while (!kthread_should_stop()) {
		u64 now = ktime_get_ns();
		u64 target;
		u32 chg;

		if (now - start >= dur_ns)
			break;
		memset(&cur, 0, sizeof(cur));
		if (!xrdp_m3_sample_fill(&cur, &last13, &last14, &n13, &n14)) {
			pr_warn("xrdp-m3: sampler no RNR_MEM core1 mapping; stopping\n");
			rc = -ENODEV;
			break;
		}
		atomic_inc(&g_sample_runs);
		chg = xrdp_m3_sample_diff(&cur, &prev, first);
		if (first || chg) {
			if (first || !sample_max_lines || lines < sample_max_lines) {
				xrdp_m3_sample_print(idx, (now - start) / 1000000ULL,
						     (now - last) / 1000ULL, first,
						     chg, &cur, &prev);
				lines++;
				atomic_inc(&g_sample_printed);
			} else {
				capped++;
			}
			if (!first)
				atomic_inc(&g_sample_changes);
		}
		prev = cur;
		last = now;
		first = false;
		idx++;
		target = start + (u64)idx * intv_ns;
		now = ktime_get_ns();
		while (now < target && !kthread_should_stop()) {
			u64 rem = target - now;
			unsigned long us = (unsigned long)(rem / 1000);

			if (us > 10000)
				us = 10000;
			if (!us)
				us = 1;
			usleep_range(us, us + 50);
			now = ktime_get_ns();
		}
	}
	pr_info("xrdp-m3: sampler done rc=%d samples=%d prints=%d changes=%d capped=%u dur_ms=%u interval_ms=%u\n",
		rc, atomic_read(&g_sample_runs), atomic_read(&g_sample_printed),
		atomic_read(&g_sample_changes), capped, sample_dur_ms,
		sample_interval_ms);
	return rc;
}

static void xrdp_m3_sample_start(void)
{
	struct task_struct *t;

	if (!sample_dur_ms || xrdp_m3_sample_task)
		return;
	if (!ctx.remapped) {
		pr_warn("xrdp-m3: sampler not started: not remapped\n");
		return;
	}
	t = kthread_run(xrdp_m3_sample_fn, NULL, "xrdp-sample");
	if (IS_ERR(t)) {
		pr_warn("xrdp-m3: sampler kthread_run failed rc=%ld\n", PTR_ERR(t));
		return;
	}
	xrdp_m3_sample_task = t;
	pr_info("xrdp-m3: sampler kthread started dur_ms=%u interval_ms=%u max_lines=%u\n",
		sample_dur_ms, sample_interval_ms, sample_max_lines);
}

/* task-89: explicit safe experiment hooks (no misc mr/mw; only RNR_MEM remap + RNR wakeup API). */
/* task-110 (p139): read-only UBUS/RNR_QUAD decode + explicit reset/rewrite experiment helpers. */
static void xrdp_m3_p139_dump16(const char *tag, const char *what,
				const u32 *w, int rc)
{
	int i;

	for (i = 0; i < 16; i += 8) {
		pr_info("xrdp-m3: P139 %s QUAD0 %s[%u..%u] rc=%d raw=%08x %08x %08x %08x %08x %08x %08x %08x\n",
			tag, what, i, i + 7, rc, w[i], w[i + 1], w[i + 2],
			w[i + 3], w[i + 4], w[i + 5], w[i + 6], w[i + 7]);
	}
}

static void xrdp_m3_p139_decode_wnds(const char *tag, const char *tbl,
				     const u32 *w, int nwin)
{
	int i;

	for (i = 0; i < nwin; i++) {
		u32 bw = w[4 + i * 3], rw = w[5 + i * 3], attr = w[6 + i * 3];

		pr_info("xrdp-m3: P139 %s %s win%d words=%08x/%08x/%08x -> base=%#x remap=%#x en_addr_only=%u cache=%u size_pow2=%u pid=%u\n",
			tag, tbl, i, bw, rw, attr, bw << 8, rw << 8,
			(attr >> 17) & 1, (attr >> 19) & 1,
			(attr >> 8) & 0xff, attr & 0xff);
	}
}

static void xrdp_m3_p139_ubus_tables(const char *tag)
{
	u32 ps[16], dd[16];
	int i, rp = 0, rd = 0;

	for (i = 0; i < 16; i++) {
		ps[i] = 0xdeadbeef;
		dd[i] = 0xdeadbeef;
		if (ag_drv_rnr_quad_ubus_decode_cfg_psram_ubus_decode_get(0, i, &ps[i]))
			rp = -1;
		if (ag_drv_rnr_quad_ubus_decode_cfg_ddr_ubus_decode_get(0, i, &dd[i]))
			rd = -1;
	}
	xrdp_m3_p139_dump16(tag, "PSRAM_0xa00", ps, rp);
	xrdp_m3_p139_dump16(tag, "DDR_0xa40", dd, rd);
	xrdp_m3_p139_decode_wnds(tag, "PSRAM_0xa00", ps, 4);
	xrdp_m3_p139_decode_wnds(tag, "DDR_0xa40", dd, 4);
	pr_info("xrdp-m3: P139 %s QUAD0 expected DDR win0 word4/5=0 word6=0xa1e02; win1 word7/8=fpm_phys>>8 word9=0x21b02 (size 27/PID 2); PSRAM 0xa00 has no stock writer\n",
		tag);
}

static void xrdp_m3_p139_quad_status(const char *tag)
{
	unsigned long qb;
	rnr_quad_debug_psram_hdr_fifo_status ph;
	rnr_quad_debug_psram_data_fifo_status pd;
	rnr_quad_debug_ddr_hdr_fifo_status dh;
	rnr_quad_debug_ddr_data_fifo_status dd;
	u8 rd_addr = 0xff;
	u16 used_words = 0xffff;
	u32 h1 = 0, h2 = 0, p1 = 0, p2 = 0;
	int rph, rpd, rdh, rdd, rs2, rh1, rh2, rp1, rp2;

	if (!RNR_QUAD_BLOCK.addr_count ||
	    RNR_QUAD_BLOCK.addr[0] < ctx.xrdp_virt) {
		pr_warn("xrdp-m3: P139 %s QUAD0 status skipped: unmapped\n", tag);
		return;
	}
	qb = RNR_QUAD_BLOCK.addr[0];
	memset(&ph, 0, sizeof(ph));
	memset(&pd, 0, sizeof(pd));
	memset(&dh, 0, sizeof(dh));
	memset(&dd, 0, sizeof(dd));
	rph = ag_drv_rnr_quad_debug_psram_hdr_fifo_status_get(0, &ph);
	rpd = ag_drv_rnr_quad_debug_psram_data_fifo_status_get(0, &pd);
	rdh = ag_drv_rnr_quad_debug_ddr_hdr_fifo_status_get(0, &dh);
	rdd = ag_drv_rnr_quad_debug_ddr_data_fifo_status_get(0, &dd);
	rs2 = ag_drv_rnr_quad_debug_ddr_data_fifo_status2_get(0, &rd_addr,
								&used_words);
	rh1 = ag_drv_rnr_quad_debug_ddr_hdr_fifo_data1_get(0, &h1);
	rh2 = ag_drv_rnr_quad_debug_ddr_hdr_fifo_data2_get(0, &h2);
	rp1 = ag_drv_rnr_quad_debug_psram_data_fifo_data1_get(0, &p1);
	rp2 = ag_drv_rnr_quad_debug_psram_data_fifo_data2_get(0, &p2);
	pr_info("xrdp-m3: P139 %s QUAD0 raw[604..634] 604=%08x 608=%08x 60c=%08x 610=%08x 614=%08x 628=%08x 62c=%08x 630=%08x 634=%08x\n",
		tag, readl((void __iomem *)(qb + 0x604)),
		readl((void __iomem *)(qb + 0x608)),
		readl((void __iomem *)(qb + 0x60c)),
		readl((void __iomem *)(qb + 0x610)),
		readl((void __iomem *)(qb + 0x614)),
		readl((void __iomem *)(qb + 0x628)),
		readl((void __iomem *)(qb + 0x62c)),
		readl((void __iomem *)(qb + 0x630)),
		readl((void __iomem *)(qb + 0x634)));
	pr_info("xrdp-m3: P139 %s QUAD0 AG psram_hdr rc=%d empty=%u push=%u pop=%u used=%u | psram_data rc=%d empty=%u push=%u pop=%u used=%u | ddr_hdr rc=%d empty=%u push=%u pop=%u used=%u data1=%08x(rc=%d) data2=%08x(rc=%d) | ddr_data rc=%d empty=%u wr=%u rd=%u | status2 rc=%d rd_addr=%u used_words=%u | psram_data_data rc=%d/%d d1=%08x d2=%08x\n",
		tag, rph, (unsigned)ph.empty, (unsigned)ph.push_wr_cntr,
		(unsigned)ph.pop_rd_cntr, (unsigned)ph.used_words,
		rpd, (unsigned)pd.empty, (unsigned)pd.push_wr_cntr,
		(unsigned)pd.pop_rd_cntr, (unsigned)pd.used_words,
		rdh, (unsigned)dh.empty, (unsigned)dh.push_wr_cntr,
		(unsigned)dh.pop_rd_cntr, (unsigned)dh.used_words,
		h1, rh1, h2, rh2, rdd, (unsigned)dd.empty,
		(unsigned)dd.wr_cntr, (unsigned)dd.rd_cntr, rs2,
		(unsigned)rd_addr, (unsigned)used_words, rp1, rp2, p1, p2);
}

static void xrdp_m3_p139_rq_dump(const char *tag)
{
	static const unsigned long rq_phys[4] = {
		0x83480000UL, 0x83488000UL, 0x83490000UL, 0x83498000UL
	};
	int n, w, i;

	for (n = 0; n < 4; n++) {
		void __iomem *b = ioremap(rq_phys[n], 0x1000);

		if (!b) {
			pr_warn("xrdp-m3: P139 %s RQ%d ioremap %#lx failed\n",
				tag, n, rq_phys[n]);
			continue;
		}
		if (n == 0) {
			for (i = 0; i < 36; i += 8)
				pr_info("xrdp-m3: P139 %s RQ0 tokens[%02d..%02d] raw=%08x %08x %08x %08x %08x %08x %08x %08x\n",
					tag, i, i + 7,
					readl(b + 0x400 + 4 * (i + 0)),
					readl(b + 0x400 + 4 * (i + 1)),
					readl(b + 0x400 + 4 * (i + 2)),
					readl(b + 0x400 + 4 * (i + 3)),
					readl(b + 0x400 + 4 * (i + 4)),
					readl(b + 0x400 + 4 * (i + 5)),
					readl(b + 0x400 + 4 * (i + 6)),
					readl(b + 0x400 + 4 * (i + 7)));
			pr_info("xrdp-m3: P139 %s RQ0 cfg ctrl[600]=%08x cache[604]=%08x r608=%08x r60c=%08x | tok1=%u tok20=%u tok32..35=%u/%u/%u/%u\n",
				tag, readl(b + 0x600), readl(b + 0x604),
				readl(b + 0x608), readl(b + 0x60c),
				readl(b + 0x404), readl(b + 0x450),
				readl(b + 0x480), readl(b + 0x484),
				readl(b + 0x488), readl(b + 0x48c));
			for (i = 0; i < 16; i += 8)
				pr_info("xrdp-m3: P139 %s RQ0 raw600..63c[%02d..%02d]=%08x %08x %08x %08x %08x %08x %08x %08x\n",
					tag, i, i + 7,
					readl(b + 0x600 + 4 * (i + 0)),
					readl(b + 0x600 + 4 * (i + 1)),
					readl(b + 0x600 + 4 * (i + 2)),
					readl(b + 0x600 + 4 * (i + 3)),
					readl(b + 0x600 + 4 * (i + 4)),
					readl(b + 0x600 + 4 * (i + 5)),
					readl(b + 0x600 + 4 * (i + 6)),
					readl(b + 0x600 + 4 * (i + 7)));
			pr_info("xrdp-m3: P139 %s RQ0 expected_stock win0=0/0/0x000a1e02 win1=0x00380000/0x00380000/0x00021b02 (0x610..0x624); probe 0=missing/cleared\n",
				tag);
		} else {
			pr_info("xrdp-m3: P139 %s RQ%d tok1=%u tok20=%u win0=%08x/%08x/%08x win1=%08x/%08x/%08x\n",
				tag, n, readl(b + 0x404), readl(b + 0x450),
				readl(b + 0x610), readl(b + 0x614), readl(b + 0x618),
				readl(b + 0x61c), readl(b + 0x620), readl(b + 0x624));
		}
		for (w = 0; w < 4; w++) {
			u32 bw = readl(b + 0x610 + 12 * w);
			u32 rw = readl(b + 0x614 + 12 * w);
			u32 attr = readl(b + 0x618 + 12 * w);

			if (n == 0 || w < 2)
				pr_info("xrdp-m3: P139 %s RQ%d win%d words=%08x/%08x/%08x -> base=%#x remap=%#x en_addr_only=%u cache=%u size_pow2=%u pid=%u\n",
					tag, n, w, bw, rw, attr, bw << 8, rw << 8,
					(attr >> 17) & 1, (attr >> 19) & 1,
					(attr >> 8) & 0xff, attr & 0xff);
		}
		iounmap(b);
	}
}

static void xrdp_m3_p139_state_summary(const char *tag)
{
	u32 qraw = 0, pend = 0, qdqm = 0, pcs = 0, psts = 0, wake = 0;
	unsigned long rva = rnr_regs_virt(1);
	bool qok = xrdp_m3_q268_state(&qraw, &pend, &qdqm);

	if (!qok) {
		qraw = 0xffffffffu;
		pend = 0xffu;
		qdqm = 0xffffffffu;
	}
	if (RNR_REGS_BLOCK.addr_count > 1 && rva >= ctx.xrdp_virt) {
		pcs = readl((void __iomem *)(rva + RNR_REG_PC_STS));
		psts = readl((void __iomem *)(rva + RNR_REG_PROFILING_STS));
		wake = readl((void __iomem *)(rva + RNR_REG_CPU_WAKEUP));
	}
	pr_info("xrdp-m3: P139 %s state qok=%d q268=%#010x pend=%u qdqm=%u | rnr1 pcs=%#010x cur_pc=%#x prof=%#010x idle=%u thr=%u active=%u wake=%#010x\n",
		tag, qok ? 1 : 0, qraw, pend, qdqm, pcs,
		(pcs & 0x1fff) << 2, psts, (psts >> 13) & 1,
		(psts >> 14) & 0xf, (psts >> 18) & 1, wake);
}

/* task-89: explicit safe experiment hooks (no misc mr/mw; only RNR_MEM remap + RNR wakeup API). */
static void xrdp_m3_exp_report(const char *when, const char *why, int mode)
{
	u32 qraw = 0, pend = 0, qdqm = 0, r0 = 0, r1 = 0, r2 = 0, r3 = 0;
	u32 pcs = 0, psts = 0, wake = 0;
	unsigned long mva = xrdp_m3_rnr_mem_va(), rva;
	u16 viq = 0, av8 = 0;
	bool qok = xrdp_m3_q268_state(&qraw, &pend, &qdqm);
	int rc;

	if (!qok) {
		qraw = 0xffffffffu;
		pend = 0xffu;
		qdqm = 0xffffffffu;
	}
	if (mva) {
		r0 = readl((void __iomem *)(mva + 0x13f0));
		r1 = readl((void __iomem *)(mva + 0x13f4));
		r2 = readl((void __iomem *)(mva + 0x13f8));
		r3 = readl((void __iomem *)(mva + 0x13fc));
		av8 = (u16)swab16((u16)(r2 & 0xffff));
	}
	rc = ag_drv_dsptchr_credit_cnt_get(28, &viq);
	if (rc)
		viq = 0xffffu;
	rva = rnr_regs_virt(1);
	if (RNR_REGS_BLOCK.addr_count > 1 && rva >= ctx.xrdp_virt) {
		pcs = readl((void __iomem *)(rva + RNR_REG_PC_STS));
		psts = readl((void __iomem *)(rva + RNR_REG_PROFILING_STS));
		wake = readl((void __iomem *)(rva + RNR_REG_CPU_WAKEUP));
	}
	pr_info("xrdp-m3: exp[%s] trigger=%s mode=%d qok=%d q268=%#010x pend=%u qdqm=%u | 0x13f0=%#010x 0x13f4_raw=%#010x swab32=%u 0x13f8_raw=%#010x low16_swab16=%u 0x13fc=%#010x | AG_viq28=%u rnr1_pcs=%#010x pc=%#x thr=%u wake_raw=%#010x wake_thread=%u\n",
		when, why, mode, qok ? 1 : 0, qraw, pend, qdqm, r0, r1,
		swab32(r1), r2, av8, r3, viq, pcs, (pcs & 0x1fff) << 2,
		(psts >> 14) & 0xf, wake, wake & 0xf);
}

static int xrdp_m3_exp_do(int mode, const char *why)
{
	u32 qraw = 0, pend = 0, qdqm = 0;
	unsigned long mva;
	u32 old0, old4, old8, oldfc, rb4, rb8;
	u8 wake = 0xff;
	bool qok;
	int rc, grc = 0;

	if (mode < 1 || mode > 5)
		return -EINVAL;
	if (!ctx.remapped) {
		pr_warn("xrdp-m3: exp skipped: not remapped\n");
		return -ENODEV;
	}
	mva = xrdp_m3_rnr_mem_va();
	if (!mva) {
		pr_warn("xrdp-m3: exp skipped: RNR_MEM core1 unmapped\n");
		return -ENODEV;
	}
	qok = xrdp_m3_q268_state(&qraw, &pend, &qdqm);
	if (!exp_force && (!qok || !pend)) {
		pr_warn("xrdp-m3: exp skip trigger=%s mode=%d: q268 not pending (qok=%d q268=%#010x pend=%u qdqm=%u); use exp_force=1 to override\n",
			why, mode, qok ? 1 : 0, qraw, pend, qdqm);
		return -EAGAIN;
	}
	pr_info("xrdp-m3: exp START trigger=%s mode=%d force=%u gap_ms=%u observe_ms=%u (pre-write q268=%#010x pend=%u qdqm=%u)\n",
		why, mode, exp_force, exp_gap_ms, exp_observe_ms, qraw, pend, qdqm);
	xrdp_m3_exp_report("before", why, mode);
	if (mode == 1) {
		grc = ag_drv_rnr_regs_cfg_cpu_wakeup_set(1, 14);
		(void)ag_drv_rnr_regs_cfg_cpu_wakeup_get(1, &wake);
		pr_info("xrdp-m3: exp mode1 wake t14 set rc=%d readback_thread=%u\n",
			grc, wake);
		if (exp_gap_ms)
			msleep(exp_gap_ms);
		rc = ag_drv_rnr_regs_cfg_cpu_wakeup_set(1, 13);
		(void)ag_drv_rnr_regs_cfg_cpu_wakeup_get(1, &wake);
		pr_info("xrdp-m3: exp mode1 wake t13 set rc=%d readback_thread=%u\n",
			rc, wake);
		if (!grc)
			grc = rc;
	} else if (mode == 4) {
		rnr_quad_debug_fifo_config dcfg, drb;
		int rr, rs;

		memset(&dcfg, 0, sizeof(dcfg));
		memset(&drb, 0, sizeof(drb));
		rr = ag_drv_rnr_quad_debug_fifo_config_get(0, &dcfg);
		pr_info("xrdp-m3: exp mode4 pre cfg_get rc=%d psram_hdr_rst=%u psram_data_rst=%u ddr_hdr_rst=%u sw_rd=%u/%u/%u\n",
			(int)rr, (unsigned)dcfg.psram_hdr_sw_rst,
			(unsigned)dcfg.psram_data_sw_rst,
			(unsigned)dcfg.ddr_hdr_sw_rst,
			(unsigned)dcfg.psram_hdr_sw_rd_addr,
			(unsigned)dcfg.psram_data_sw_rd_addr,
			(unsigned)dcfg.ddr_hdr_sw_rd_addr);
		xrdp_m3_p139_quad_status("mode4_pre");
		dcfg.ddr_hdr_sw_rst = 1;
		rc = ag_drv_rnr_quad_debug_fifo_config_set(0, &dcfg);
		rs = ag_drv_rnr_quad_debug_fifo_config_get(0, &drb);
		pr_info("xrdp-m3: exp mode4 set ddr_hdr_sw_rst=1 rc=%d readback_rc=%d ddr_hdr_rst=%u\n",
			(int)rc, (int)rs, (unsigned)drb.ddr_hdr_sw_rst);
		if (rc)
			grc = rc;
		else if (rs)
			grc = rs;
		msleep(20);
		xrdp_m3_p139_quad_status("mode4_hold");
		drb.ddr_hdr_sw_rst = 0;
		rc = ag_drv_rnr_quad_debug_fifo_config_set(0, &drb);
		rs = ag_drv_rnr_quad_debug_fifo_config_get(0, &drb);
		pr_info("xrdp-m3: exp mode4 clear ddr_hdr_sw_rst rc=%d readback_rc=%d ddr_hdr_rst=%u\n",
			(int)rc, (int)rs, (unsigned)drb.ddr_hdr_sw_rst);
		if (rc)
			grc = rc;
		else if (rs)
			grc = rs;
		msleep(10);
		xrdp_m3_p139_quad_status("mode4_release");
		pr_info("xrdp-m3: exp mode4 done; next: echo 1 > exp_run to wake t14 then t13\n");
	} else if (mode == 5) {
		phys_addr_t fp;
		u32 fpm_phys, fpm_pow2;
		int i, rr;

		if (!ctx.fpm_va || !ctx.fpm_size) {
			pr_warn("xrdp-m3: exp mode5 skipped: fpm_pool reserve not available (va=%px size=%u)\n",
				ctx.fpm_va, ctx.fpm_size);
			grc = -ENODEV;
		} else {
			fp = virt_to_phys(ctx.fpm_va);
			fpm_phys = (u32)fp;
			fpm_pow2 = log2_32(ctx.fpm_size);
			pr_info("xrdp-m3: exp mode5 fpm va=%px phys=%#x pow2=%u g_board_size_power_of_2=%u\n",
				ctx.fpm_va, fpm_phys, fpm_pow2,
				g_board_size_power_of_2);
			xrdp_m3_p139_ubus_tables("mode5_pre");
			xrdp_m3_p139_rq_dump("mode5_pre");
			for (i = 0; i < 4; i++) {
				MST_PORT_NODE node = MST_PORT_NODE_RQ0 + i;

				rr = ubus_master_decode_wnd_cfg(node, 0, 0,
								g_board_size_power_of_2, 2, 1);
				pr_info("xrdp-m3: exp mode5 RQ%d WIN0 rewrite rc=%d\n",
					i, rr);
				if (rr)
					grc = rr;
				rr = ubus_master_decode_wnd_cfg(node, 1, fpm_phys,
								fpm_pow2, 2, 0);
				pr_info("xrdp-m3: exp mode5 RQ%d WIN1 rewrite rc=%d\n",
					i, rr);
				if (rr)
					grc = rr;
			}
			rr = drv_rnr_quad_ubus_decode_wnd_cfg(0, 0,
							  g_board_size_power_of_2, 2, 1);
			pr_info("xrdp-m3: exp mode5 RNR_QUAD0 0xa40 WIN0 rewrite rc=%d\n",
				rr);
			if (rr)
				grc = rr;
			rr = drv_rnr_quad_ubus_decode_wnd_cfg(1, fpm_phys, fpm_pow2,
							  2, 0);
			pr_info("xrdp-m3: exp mode5 RNR_QUAD0 0xa40 WIN1 rewrite rc=%d\n",
				rr);
			if (rr)
				grc = rr;
			xrdp_m3_p139_ubus_tables("mode5_post");
			xrdp_m3_p139_rq_dump("mode5_post");
			xrdp_m3_p139_quad_status("mode5_post");
			pr_info("xrdp-m3: exp mode5 done; next: echo 1 > exp_run to wake t14 then t13\n");
		}
	} else {
		old0 = readl((void __iomem *)(mva + 0x13f0));
		old4 = readl((void __iomem *)(mva + 0x13f4));
		old8 = readl((void __iomem *)(mva + 0x13f8));
		oldfc = readl((void __iomem *)(mva + 0x13fc));
		if (mode == 2) {
			writel(swab32(0x100u), (void __iomem *)(mva + 0x13f4));
			writel((u32)swab16((u16)0xF0u), (void __iomem *)(mva + 0x13f8));
		} else {
			writel(0, (void __iomem *)(mva + 0x13f4));
			writel(0, (void __iomem *)(mva + 0x13f8));
		}
		rb4 = readl((void __iomem *)(mva + 0x13f4));
		rb8 = readl((void __iomem *)(mva + 0x13f8));
		pr_info("xrdp-m3: exp mode%d write 0x13f4 old_raw=%#010x -> new_raw=%#010x swab32=%u (want %u) | 0x13f8 old_raw=%#010x -> new_raw=%#010x low16_swab16=%u (want %u) | untouched 0x13f0=%#010x 0x13fc=%#010x\n",
			mode, old4, rb4, swab32(rb4), mode == 2 ? 256u : 0u,
			old8, rb8, (u16)swab16((u16)(rb8 & 0xffff)),
			mode == 2 ? 0xF0u : 0u, old0, oldfc);
		grc = ag_drv_rnr_regs_cfg_cpu_wakeup_set(1, 13);
		(void)ag_drv_rnr_regs_cfg_cpu_wakeup_get(1, &wake);
		pr_info("xrdp-m3: exp mode%d wake t13 set rc=%d readback_thread=%u\n",
			mode, grc, wake);
	}
	if (exp_observe_ms)
		msleep(exp_observe_ms);
	xrdp_m3_exp_report("after", why, mode);
	return grc;
}


/* lead: stage-by-stage RQ0 decode-window watch (read-only; physical 0x83480000). */
static void xrdp_m3_p139_rq0_probe(const char *stage, bool with_tokens)
{
	void __iomem *b;
	u32 raw[16];
	int i, match;

	b = ioremap(0x83480000UL, 0x1000);
	if (!b) {
		pr_warn("xrdp-m3: P139 rq0probe stage=%s ioremap 0x83480000 failed\n",
			stage);
		return;
	}
	for (i = 0; i < 16; i++)
		raw[i] = readl(b + 0x600 + 4 * i);
	match = (!raw[4] && !raw[5] && raw[6] == 0x000a1e02u &&
		 raw[7] == 0x00380000u && raw[8] == 0x00380000u &&
		 raw[9] == 0x00021b02u);
	pr_info("xrdp-m3: P139 rq0probe stage=%s ctrl=%08x cache=%08x r608=%08x r60c=%08x win0=%08x/%08x/%08x win1=%08x/%08x/%08x win2=%08x/%08x/%08x win3=%08x/%08x/%08x stock_match=%d\n",
		stage, raw[0], raw[1], raw[2], raw[3],
		raw[4], raw[5], raw[6], raw[7], raw[8], raw[9],
		raw[10], raw[11], raw[12], raw[13], raw[14], raw[15], match);
	pr_info("xrdp-m3: P139 rq0probe stage=%s raw600..63c=%08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x\n",
		stage, raw[0], raw[1], raw[2], raw[3], raw[4], raw[5],
		raw[6], raw[7], raw[8], raw[9], raw[10], raw[11],
		raw[12], raw[13], raw[14], raw[15]);
	if (with_tokens) {
		for (i = 0; i < 24; i += 8)
			pr_info("xrdp-m3: P139 rq0probe stage=%s RQ0_tokens[%02d..%02d]=%08x %08x %08x %08x %08x %08x %08x %08x\n",
				stage, i, i + 7,
				readl(b + 0x400 + 4 * (i + 0)),
				readl(b + 0x400 + 4 * (i + 1)),
				readl(b + 0x400 + 4 * (i + 2)),
				readl(b + 0x400 + 4 * (i + 3)),
				readl(b + 0x400 + 4 * (i + 4)),
				readl(b + 0x400 + 4 * (i + 5)),
				readl(b + 0x400 + 4 * (i + 6)),
				readl(b + 0x400 + 4 * (i + 7)));
	}
	iounmap(b);
}

/* p140: verify RQ0..RQ3 master-node decode windows (0x600..0x627) read-only. */
static void xrdp_m3_p140_rq_windows(const char *tag)
{
	static const unsigned long rq_phys[4] = {
		0x83480000UL, 0x83488000UL, 0x83490000UL, 0x83498000UL
	};
	int n;

	for (n = 0; n < 4; n++) {
		void __iomem *b = ioremap(rq_phys[n], 0x1000);
		u32 w[10];
		int i, match;

		if (!b) {
			pr_warn("xrdp-m3: P140 %s RQ%d ioremap %#lx failed\n",
				tag, n, rq_phys[n]);
			continue;
		}
		for (i = 0; i < 10; i++)
			w[i] = readl(b + 0x600 + 4 * i);
		iounmap(b);
		match = (!w[4] && !w[5] && w[6] == 0x000a1e02u &&
			 w[7] == 0x00380000u && w[8] == 0x00380000u &&
			 w[9] == 0x00021b02u);
		pr_info("xrdp-m3: P140 %s RQ%d 600..627=%08x %08x %08x %08x %08x %08x %08x %08x %08x %08x | win0=%08x/%08x/%08x win1=%08x/%08x/%08x stock_match=%d\n",
			tag, n, w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7],
			w[8], w[9], w[4], w[5], w[6], w[7], w[8], w[9], match);
	}
}
static void xrdp_m3_exp_auto_arm(void)
{
	if (!exp_auto || !exp_mode)
		return;
	if (stage != 3) {
		pr_warn("xrdp-m3: exp_auto ignored outside stage3 (stage=%d)\n", stage);
		return;
	}
	xrdp_m3_exp_auto_start = jiffies;
	xrdp_m3_exp_auto_pending = true;
	xrdp_m3_exp_stop = false;
	schedule_delayed_work(&xrdp_m3_exp_dwork,
			      msecs_to_jiffies(exp_auto_delay_ms));
	pr_info("xrdp-m3: exp_auto armed: mode=%d initial_delay_ms=%u poll_ms=%u timeout_ms=%u force=%u (waits for q268 pending)\n",
		exp_mode, exp_auto_delay_ms, exp_poll_ms, exp_timeout_ms,
		exp_force);
}

static void xrdp_m3_exp_workfn(struct work_struct *work)
{
	u32 qraw = 0, pend = 0, qdqm = 0;
	bool qok;
	int rc;

	(void)work;
	if (xrdp_m3_exp_stop || !xrdp_m3_exp_auto_pending)
		return;
	mutex_lock(&xrdp_m3_exp_lock);
	if (xrdp_m3_exp_stop || !xrdp_m3_exp_auto_pending) {
		mutex_unlock(&xrdp_m3_exp_lock);
		return;
	}
	qok = xrdp_m3_q268_state(&qraw, &pend, &qdqm);
	if (!exp_force && (!qok || !pend)) {
		if (time_after_eq(jiffies,
				  xrdp_m3_exp_auto_start +
				  msecs_to_jiffies(exp_auto_delay_ms +
						   exp_timeout_ms))) {
			pr_warn("xrdp-m3: exp_auto timeout delay=%ums timeout=%ums: q268 not pending (qok=%d q268=%#010x pend=%u qdqm=%u); mode=%d not run\n",
				exp_auto_delay_ms, exp_timeout_ms,
				qok ? 1 : 0, qraw, pend, qdqm, exp_mode);
			xrdp_m3_exp_auto_pending = false;
			mutex_unlock(&xrdp_m3_exp_lock);
			return;
		}
		mutex_unlock(&xrdp_m3_exp_lock);
		schedule_delayed_work(&xrdp_m3_exp_dwork,
				      msecs_to_jiffies(exp_poll_ms));
		return;
	}
	xrdp_m3_exp_auto_pending = false;
	pr_info("xrdp-m3: exp_auto pending observed q268=%#010x pend=%u qdqm=%u; running mode=%d\n",
		qraw, pend, qdqm, exp_mode);
	rc = xrdp_m3_exp_do(exp_mode, "auto");
	mutex_unlock(&xrdp_m3_exp_lock);
	if (rc)
		pr_warn("xrdp-m3: exp_auto mode=%d completed rc=%d\n", exp_mode, rc);
}

static int exp_run;

static int xrdp_m3_exp_run_set(const char *val, const struct kernel_param *kp)
{
	int mode = 0, rc;

	(void)kp;
	rc = kstrtoint(val, 0, &mode);
	if (rc)
		return rc;
	if (!mode)
		return 0;
	if (mode < 1 || mode > 5) {
		pr_warn("xrdp-m3: exp_run invalid mode=%d (allowed 1..5)\n", mode);
		return -EINVAL;
	}
	if (stage != 3 && stage != 4) {
		pr_warn("xrdp-m3: exp_run only valid at stage=3/4 (stage=%d)\n",
			stage);
		return -EINVAL;
	}
	mutex_lock(&xrdp_m3_exp_lock);
	rc = xrdp_m3_exp_do(mode, "sysfs");
	mutex_unlock(&xrdp_m3_exp_lock);
	exp_run = 0;
	return rc;
}

static int xrdp_m3_exp_run_get(char *buf, const struct kernel_param *kp)
{
	(void)kp;
	return scnprintf(buf, PAGE_SIZE, "0\n");
}

static const struct kernel_param_ops xrdp_m3_exp_run_ops = {
	.set = xrdp_m3_exp_run_set,
	.get = xrdp_m3_exp_run_get,
};
module_param_cb(exp_run, &xrdp_m3_exp_run_ops, &exp_run, 0644);
MODULE_PARM_DESC(exp_run, "Write 1..5 to run one explicit q268-pending experiment immediately (1=wake14+13, 2=write 100/f0+wake13, 3=write 0+wake13, 4=reset QUAD0 DDR hdr FIFO, 5=rewrite RQ0..3 UBUS + QUAD0 0xa40 windows; requires exp_force=1 if q268 pending=0; read returns 0)");

/* p134: read-only early-trace supporting state: feed/recycle/scratch/SBPM + copy_pd raw. */
static void xrdp_m3_diag_early_regs(const char *tag)
{
	static const u32 rnr_offs4[] = { 0x15e0, 0x1470, 0x1560 };
	static const char * const rnr_names4[] = {
		"feed_ring_desc", "recycle_ring_desc", "recycle_ring_idx"
	};
	void __iomem *p, *s;
	unsigned int i, j;

	if (!ctx.remapped) {
		pr_warn("xrdp-m3: DIAG early[%s] skipped: not remapped\n", tag);
		return;
	}
	if (RNR_MEM_BLOCK.addr_count >= 2 &&
	    RNR_MEM_BLOCK.addr[1] >= ctx.xrdp_virt) {
		p = (void __iomem *)RNR_MEM_BLOCK.addr[1];
		pr_info("xrdp-m3: DIAG early[%s] rnr1_mem va=%#lx (RNR_MEM core1)\n",
			tag, RNR_MEM_BLOCK.addr[1]);
		for (j = 0; j < ARRAY_SIZE(rnr_offs4); j++) {
			u32 raw[4], sw[4];
			for (i = 0; i < 4; i++) {
				raw[i] = readl(p + rnr_offs4[j] + 4 * i);
				sw[i] = swab32(raw[i]);
			}
			pr_info("xrdp-m3: DIAG early[%s] rnr1[%#05x] %s raw=%08x %08x %08x %08x swab32=%08x %08x %08x %08x\n",
				tag, rnr_offs4[j], rnr_names4[j],
				raw[0], raw[1], raw[2], raw[3],
				sw[0], sw[1], sw[2], sw[3]);
		}
		{
			u32 raw[2];
			for (i = 0; i < 2; i++)
				raw[i] = readl(p + 0x1678 + 4 * i);
			pr_info("xrdp-m3: DIAG early[%s] rnr1[0x1678] copy_scratch raw=%08x %08x swab32=%08x %08x\n",
				tag, raw[0], raw[1], swab32(raw[0]), swab32(raw[1]));
		}
		for (j = 0; j < 4; j++) {
			u32 off = 0x1480 + 16 * j;
			u32 w[4];
			for (i = 0; i < 4; i++)
				w[i] = readl(p + off + 4 * i);
			pr_info("xrdp-m3: DIAG early[%s] rnr1[%#05x] copy_pd[%u] raw=%08x %08x %08x %08x\n",
				tag, off, j, w[0], w[1], w[2], w[3]);
		}
	} else {
		pr_warn("xrdp-m3: DIAG early[%s] rnr1_mem skipped: RNR_MEM core1 unmapped\n",
			tag);
	}
	if (SBPM_BLOCK.addr_count && SBPM_BLOCK.addr[0] >= ctx.xrdp_virt) {
		u32 o78, o7c, o98, o11c;
		s = (void __iomem *)SBPM_BLOCK.addr[0];
		o78 = readl(s + 0x78);
		o7c = readl(s + 0x7c);
		o98 = readl(s + 0x98);
		o11c = readl(s + 0x11c);
		pr_info("xrdp-m3: DIAG early[%s] SBPM va=%#lx +78=%#010x +7c=%#010x +98=%#010x +11c=%#010x (swab32 %#010x %#010x %#010x %#010x)\n",
			tag, SBPM_BLOCK.addr[0], o78, o7c, o98, o11c,
			swab32(o78), swab32(o7c), swab32(o98), swab32(o11c));
	} else {
		pr_warn("xrdp-m3: DIAG early[%s] SBPM skipped: unmapped (addr_count=%u)\n",
			tag, SBPM_BLOCK.addr_count);
	}
}

static void xrdp_m3_p138_dwords(const char *tag, const char *what,
				 void __iomem *base, unsigned int off,
				 unsigned int nwords)
{
	char buf[256];
	unsigned int i, j;

	for (i = 0; i < nwords; i += 8) {
		unsigned int n = nwords - i > 8 ? 8 : nwords - i;
		int len = 0;

		memset(buf, 0, sizeof(buf));
		for (j = 0; j < n; j++) {
			u32 v = readl(base + off + (i + j) * 4);

			len += scnprintf(buf + len, sizeof(buf) - len,
					 " %08x", v);
		}
		pr_info("xrdp-m3: P138 %s %s+%03x raw=%s\n",
			tag, what, off + i * 4, buf);
	}
}

/*
 * p138: triggered, read-only stalled-state dump.  No register writes and no
 * default-path changes; invoked only from sysfs p138_dump or diag_dump.
 */
static void xrdp_m3_p138_dump(const char *tag)
{
	unsigned long qva = 0;
	bool q_iomapped = false;
	void __iomem *q = NULL;
	unsigned long rnr1_va = rnr_regs_virt(1);
	void __iomem *rnr1 = rnr1_va ? (void __iomem *)rnr1_va : NULL;
	void __iomem *m = NULL;
	unsigned int i, j;
	u32 pcs, psts;

	mutex_lock(&xrdp_m3_live_lock);
	if (!ctx.remapped) {
		mutex_unlock(&xrdp_m3_live_lock);
		pr_warn("xrdp-m3: P138 %s skipped: not remapped\n", tag);
		return;
	}
	pr_info("xrdp-m3: P138 ===== p138-dump start tag=%s =====\n", tag);

	/* 1) RNR core1 full register raw dump. */
	if (!rnr1) {
		pr_warn("xrdp-m3: P138 %s rnr1 regs skipped: unmapped\n", tag);
	} else {
		pr_info("xrdp-m3: P138 %s rnr1_regs va=%#lx raw: GLOBAL_CTRL[00]=%08x CPU_WAKEUP[04]=%08x INT_CTRL[08]=%08x INT_MASK[0c]=%08x GEN_CFG[30]=%08x CAM_CFG[34]=%08x\n",
			tag, rnr1_va, readl(rnr1 + 0x00), readl(rnr1 + 0x04),
			readl(rnr1 + 0x08), readl(rnr1 + 0x0c),
			readl(rnr1 + 0x30), readl(rnr1 + 0x34));
		pr_info("xrdp-m3: P138 %s rnr1_regs raw: DDR_CFG[40]=%08x PSRAM_CFG[44]=%08x RAMRD_RANGE_MASK[48]=%08x SCH_CFG[4c]=%08x PC_STS[5c]=%08x PROFILING_STS[b0]=%08x\n",
			tag, readl(rnr1 + 0x40), readl(rnr1 + 0x44),
			readl(rnr1 + 0x48), readl(rnr1 + 0x4c),
			readl(rnr1 + 0x5c), readl(rnr1 + 0xb0));
		pcs = readl(rnr1 + 0x5c);
		psts = readl(rnr1 + 0xb0);
		pr_info("xrdp-m3: P138 %s rnr1 decode pc_sts=%#010x cur_pc=%#x cur_pc_x4=%#x ret_pc=%#x | prof_sts=%#010x trace_wp=%u idle=%u curr_thread=%u active=%u overrun=%u\n",
			tag, pcs, pcs & 0x1fff, (pcs & 0x1fff) << 2,
			(pcs >> 16) & 0x1fff, psts, psts & 0x1fff,
			(psts >> 13) & 1, (psts >> 14) & 0xf,
			(psts >> 18) & 1, (psts >> 19) & 1);
	}

	/* 2) RNR_QUAD_0 raw 0x500..0x63f and 0x800..0x88f (token array) + AG decode. */
	if (RNR_QUAD_BLOCK.addr_count && RNR_QUAD_BLOCK.addr[0] >= ctx.xrdp_virt) {
		qva = RNR_QUAD_BLOCK.addr[0];
	} else {
		qva = (unsigned long)ioremap(0x82288000UL, 0x1000);
		q_iomapped = true;
	}
	if (!qva) {
		pr_warn("xrdp-m3: P138 %s QUAD0 skipped: unmapped\n", tag);
	} else {
		bdmf_boolean uf = 0, rr = 0, ch = 0, s0 = 0, s1 = 0, s2 = 0, s3 = 0;
		u8 cong = 0;
		u32 psb[4] = {0}, psm[4] = {0}, db[2] = {0}, dm[2] = {0};
		u32 pcnt = 0, tok[36] = {0}, d1 = 0, d2 = 0;
		u8 rd_addr = 0;
		u16 ex = 0, used = 0;
		int r, r2, r3;
		int rpsb[4], rpsm[4], rdb[2], rdm[2], rtok[36];
		rnr_quad_general_config_profiling_config pcfg;
		rnr_quad_general_config_powersave_config pw;
		rnr_quad_debug_fifo_config dfc;
		rnr_quad_debug_psram_hdr_fifo_status ph;
		rnr_quad_debug_psram_data_fifo_status pd;
		rnr_quad_debug_ddr_hdr_fifo_status dh;
		rnr_quad_debug_ddr_data_fifo_status dd;

		q = (void __iomem *)qva;
		pr_info("xrdp-m3: P138 %s QUAD0 base=%#lx mode=%s phys=0x82288000\n",
			tag, qva, q_iomapped ? "ioremap" : "remap");
		xrdp_m3_p138_dwords(tag, "QUAD0", q, 0x500, 0x40);
		xrdp_m3_p138_dwords(tag, "QUAD0", q, 0x600, 0x10);
		xrdp_m3_p138_dwords(tag, "QUAD0", q, 0x800, 0x24);

		memset(&pcfg, 0, sizeof(pcfg));
		memset(&pw, 0, sizeof(pw));
		memset(&dfc, 0, sizeof(dfc));
		memset(&ph, 0, sizeof(ph));
		memset(&pd, 0, sizeof(pd));
		memset(&dh, 0, sizeof(dh));
		memset(&dd, 0, sizeof(dd));
		r = ag_drv_rnr_quad_general_config_dma_arb_cfg_get(0, &uf, &rr,
								   &ch, &cong);
		pr_info("xrdp-m3: P138 %s QUAD0 AG dma_arb_cfg rc=%d use_fifo_for_ddr_only=%u token_arbiter_is_rr=%u chicken_no_flowctrl=%u congest_threshold=%u\n",
			tag, (int)r, (unsigned)uf, (unsigned)rr, (unsigned)ch,
			(unsigned)cong);
		rpsb[0] = ag_drv_rnr_quad_general_config_psram0_base_get(0, &psb[0]);
		rpsb[1] = ag_drv_rnr_quad_general_config_psram1_base_get(0, &psb[1]);
		rpsb[2] = ag_drv_rnr_quad_general_config_psram2_base_get(0, &psb[2]);
		rpsb[3] = ag_drv_rnr_quad_general_config_psram3_base_get(0, &psb[3]);
		rpsm[0] = ag_drv_rnr_quad_general_config_psram0_mask_get(0, &psm[0]);
		rpsm[1] = ag_drv_rnr_quad_general_config_psram1_mask_get(0, &psm[1]);
		rpsm[2] = ag_drv_rnr_quad_general_config_psram2_mask_get(0, &psm[2]);
		rpsm[3] = ag_drv_rnr_quad_general_config_psram3_mask_get(0, &psm[3]);
		rdb[0] = ag_drv_rnr_quad_general_config_ddr0_base_get(0, &db[0]);
		rdb[1] = ag_drv_rnr_quad_general_config_ddr1_base_get(0, &db[1]);
		rdm[0] = ag_drv_rnr_quad_general_config_ddr0_mask_get(0, &dm[0]);
		rdm[1] = ag_drv_rnr_quad_general_config_ddr1_mask_get(0, &dm[1]);
		pr_info("xrdp-m3: P138 %s QUAD0 AG psram_base=%08x/%08x/%08x/%08x (rc=%d/%d/%d/%d) psram_mask=%08x/%08x/%08x/%08x (rc=%d/%d/%d/%d)\n",
			tag, psb[0], psb[1], psb[2], psb[3],
			rpsb[0], rpsb[1], rpsb[2], rpsb[3],
			psm[0], psm[1], psm[2], psm[3],
			rpsm[0], rpsm[1], rpsm[2], rpsm[3]);
		pr_info("xrdp-m3: P138 %s QUAD0 AG ddr_base=%08x/%08x (rc=%d/%d) ddr_mask=%08x/%08x (rc=%d/%d)\n",
			tag, db[0], db[1], rdb[0], rdb[1], dm[0], dm[1],
			rdm[0], rdm[1]);
		r = ag_drv_rnr_quad_general_config_profiling_config_get(0, &pcfg);
		r2 = ag_drv_rnr_quad_general_config_profiling_counter_get(0, &pcnt);
		pr_info("xrdp-m3: P138 %s QUAD0 AG profiling_config rc=%d counter_lsb_sel=%u enable_trace_core=%u/%u/%u/%u | counter rc=%d val=%u\n",
			tag, (int)r, (unsigned)pcfg.counter_lsb_sel,
			(unsigned)pcfg.enable_trace_core_0,
			(unsigned)pcfg.enable_trace_core_1,
			(unsigned)pcfg.enable_trace_core_2,
			(unsigned)pcfg.enable_trace_core_3, (int)r2, pcnt);
		r = ag_drv_rnr_quad_general_config_powersave_config_get(0, &pw);
		r2 = ag_drv_rnr_quad_general_config_powersave_status_get(0, &s0,
								       &s1, &s2, &s3);
		pr_info("xrdp-m3: P138 %s QUAD0 AG powersave_config rc=%d time_counter=%u enable_core=%u/%u/%u/%u | status rc=%d core=%u/%u/%u/%u\n",
			tag, (int)r, (unsigned)pw.time_counter,
			(unsigned)pw.enable_powersave_core_0,
			(unsigned)pw.enable_powersave_core_1,
			(unsigned)pw.enable_powersave_core_2,
			(unsigned)pw.enable_powersave_core_3, (int)r2,
			(unsigned)s0, (unsigned)s1, (unsigned)s2, (unsigned)s3);
		r = ag_drv_rnr_quad_exception_bits_get(0, &ex);
		pr_info("xrdp-m3: P138 %s QUAD0 AG exception_bits rc=%d exception_en=%#x\n",
			tag, (int)r, (unsigned)ex);
		r = ag_drv_rnr_quad_debug_fifo_config_get(0, &dfc);
		pr_info("xrdp-m3: P138 %s QUAD0 AG debug_fifo_config rc=%d psram_hdr_sw_rst=%u psram_data_sw_rst=%u ddr_hdr_sw_rst=%u psram_hdr_sw_rd_addr=%u psram_data_sw_rd_addr=%u ddr_hdr_sw_rd_addr=%u\n",
			tag, (int)r, (unsigned)dfc.psram_hdr_sw_rst,
			(unsigned)dfc.psram_data_sw_rst,
			(unsigned)dfc.ddr_hdr_sw_rst,
			(unsigned)dfc.psram_hdr_sw_rd_addr,
			(unsigned)dfc.psram_data_sw_rd_addr,
			(unsigned)dfc.ddr_hdr_sw_rd_addr);

		r = ag_drv_rnr_quad_debug_psram_hdr_fifo_status_get(0, &ph);
		r2 = ag_drv_rnr_quad_debug_psram_hdr_fifo_data1_get(0, &d1);
		r3 = ag_drv_rnr_quad_debug_psram_hdr_fifo_data2_get(0, &d2);
		pr_info("xrdp-m3: P138 %s QUAD0 AG psram_hdr rc=%d full=%u empty=%u push=%u pop=%u used=%u data1=%08x(rc=%d) data2=%08x(rc=%d)\n",
			tag, (int)r, (unsigned)ph.full, (unsigned)ph.empty,
			(unsigned)ph.push_wr_cntr, (unsigned)ph.pop_rd_cntr,
			(unsigned)ph.used_words, d1, (int)r2, d2, (int)r3);
		d1 = 0;
		d2 = 0;
		r = ag_drv_rnr_quad_debug_psram_data_fifo_status_get(0, &pd);
		r2 = ag_drv_rnr_quad_debug_psram_data_fifo_data1_get(0, &d1);
		r3 = ag_drv_rnr_quad_debug_psram_data_fifo_data2_get(0, &d2);
		pr_info("xrdp-m3: P138 %s QUAD0 AG psram_data rc=%d full=%u empty=%u almost_full=%u push=%u pop=%u used=%u data1=%08x(rc=%d) data2=%08x(rc=%d)\n",
			tag, (int)r, (unsigned)pd.full, (unsigned)pd.empty,
			(unsigned)pd.almost_full, (unsigned)pd.push_wr_cntr,
			(unsigned)pd.pop_rd_cntr, (unsigned)pd.used_words,
			d1, (int)r2, d2, (int)r3);
		d1 = 0;
		d2 = 0;
		r = ag_drv_rnr_quad_debug_ddr_hdr_fifo_status_get(0, &dh);
		r2 = ag_drv_rnr_quad_debug_ddr_hdr_fifo_data1_get(0, &d1);
		r3 = ag_drv_rnr_quad_debug_ddr_hdr_fifo_data2_get(0, &d2);
		pr_info("xrdp-m3: P138 %s QUAD0 AG ddr_hdr rc=%d full=%u empty=%u push=%u pop=%u used=%u data1=%08x(rc=%d) data2=%08x(rc=%d)\n",
			tag, (int)r, (unsigned)dh.full, (unsigned)dh.empty,
			(unsigned)dh.push_wr_cntr, (unsigned)dh.pop_rd_cntr,
			(unsigned)dh.used_words, d1, (int)r2, d2, (int)r3);
		r = ag_drv_rnr_quad_debug_ddr_data_fifo_status_get(0, &dd);
		r2 = ag_drv_rnr_quad_debug_ddr_data_fifo_status2_get(0, &rd_addr, &used);
		pr_info("xrdp-m3: P138 %s QUAD0 AG ddr_data rc=%d full=%u empty=%u almost_full=%u wr_cntr=%u rd_cntr=%u | status2 rc=%d read_addr=%u used_words=%u\n",
			tag, (int)r, (unsigned)dd.full, (unsigned)dd.empty,
			(unsigned)dd.almost_full, (unsigned)dd.wr_cntr,
			(unsigned)dd.rd_cntr, (int)r2, (unsigned)rd_addr,
			(unsigned)used);
		for (i = 0; i < 36; i++)
			rtok[i] = ag_drv_rnr_quad_ext_flowctrl_config_token_val_get(0, i, &tok[i]);
		for (i = 0; i < 36; i += 4)
			pr_info("xrdp-m3: P138 %s QUAD0 AG flowctrl_token[%02u..%02u]=%08x %08x %08x %08x rc=%d/%d/%d/%d\n",
				tag, i, i + 3, tok[i], tok[i + 1], tok[i + 2], tok[i + 3],
				rtok[i], rtok[i + 1], rtok[i + 2], rtok[i + 3]);
		pr_info("xrdp-m3: P138 %s QUAD0 AG flowctrl_token_note token[1]=%08x token[16..20]=%08x/%08x/%08x/%08x/%08x (probe stage3 sets token[1]=8; stock sets 16..19=8,20=1 only)\n",
			tag, tok[1], tok[16], tok[17], tok[18], tok[19], tok[20]);
	}
	if (q_iomapped && qva)
		iounmap((void __iomem *)qva);

	/* 3) RNR_MEM core1: feed16 descriptor 0x15e0 + stalled copy_pd raw. */
	if (RNR_MEM_BLOCK.addr_count >= 2 &&
	    RNR_MEM_BLOCK.addr[1] >= ctx.xrdp_virt) {
		u32 fd[4] __aligned(4);

		m = (void __iomem *)RNR_MEM_BLOCK.addr[1];
		pr_info("xrdp-m3: P138 %s rnr1_mem va=%#lx\n", tag,
			RNR_MEM_BLOCK.addr[1]);
		for (i = 0; i < 4; i++)
			fd[i] = readl(m + 0x15e0 + 4 * i);
		pr_info("xrdp-m3: P138 %s feed16_rnr[0x15e0] raw=%08x %08x %08x %08x\n",
			tag, fd[0], fd[1], fd[2], fd[3]);
		xrdp_m3_diag_ring_desc("p138_feed16_rnr_0x15e0",
				       (RDD_CPU_RING_DESCRIPTOR_DTS *)fd,
				       CPU_RING_SIZE_64_RESOLUTION,
				       CPU_IF_RDD_FEED, M3_FEED_RING);
		for (j = 0; j < 4; j++) {
			u32 cp[4];

			for (i = 0; i < 4; i++)
				cp[i] = readl(m + 0x1480 + 16 * j + 4 * i);
			pr_info("xrdp-m3: P138 %s rnr1 copy_pd[%u] raw=%08x %08x %08x %08x\n",
				tag, j, cp[0], cp[1], cp[2], cp[3]);
		}
	} else {
		pr_warn("xrdp-m3: P138 %s rnr1_mem skipped: unmapped\n", tag);
	}

	/* 4) runner CPU ring descriptor, host ring entries/descriptors, RDD r/w idx. */
	xrdp_m3_diag_cpu_rings();
	{
		RING_DESCTIPTOR *fr = &host_ring[M3_FEED_RING];
		RING_DESCTIPTOR *dr = &host_ring[M3_DATA_RING];
		u32 r0r = 0, r0w = 0, f16r = 0, f16w = 0;
		int rr0, rw0, rf16, rfw16;

		if (fr->base && fr->num_of_entries) {
			u32 n = fr->num_of_entries;
			void __iomem *map = (void __iomem *)fr->base;

			pr_info("xrdp-m3: P138 %s host_feed16 va=%#lx entries=%u size=%u ridx=%u widx=%u shadow=%u/%u\n",
				tag, (unsigned long)fr->base, n,
				fr->size_of_entry,
				(unsigned)(fr->read_idx ? *fr->read_idx : 0),
				(unsigned)(fr->write_idx ? *fr->write_idx : 0),
				fr->shadow_read_idx, fr->shadow_write_idx);
			for (i = 0; i < 4 && i < n; i++) {
				u32 w0 = readl(map + i * 8);
				u32 w1 = readl(map + i * 8 + 4);
				u64 ptr = (u64)w0 | ((u64)(w1 & 0xff) << 32);

				pr_info("xrdp-m3: P138 %s host_feed16[%u] w0=%08x w1=%08x ptr=%#llx ptr_hi=%#x type_b8=%u\n",
					tag, i, w0, w1,
					(unsigned long long)ptr, w1 & 0xff,
					(w1 >> 8) & 1u);
			}
		}
		if (dr->base && dr->num_of_entries) {
			unsigned int sz = dr->size_of_entry ? dr->size_of_entry : 16;
			void __iomem *map = (void __iomem *)dr->base;

			pr_info("xrdp-m3: P138 %s host_ring0 va=%#lx entries=%u size=%u ridx=%u widx=%u shadow=%u/%u\n",
				tag, (unsigned long)dr->base, dr->num_of_entries,
				dr->size_of_entry,
				(unsigned)(dr->read_idx ? *dr->read_idx : 0),
				(unsigned)(dr->write_idx ? *dr->write_idx : 0),
				dr->shadow_read_idx, dr->shadow_write_idx);
			for (i = 0; i < 4 && i < dr->num_of_entries; i++) {
				u32 w0 = readl(map + i * sz);
				u32 w1 = readl(map + i * sz + 4);
				u32 w2 = sz >= 12 ? readl(map + i * sz + 8) : 0;
				u32 w3 = sz >= 16 ? readl(map + i * sz + 12) : 0;

				pr_info("xrdp-m3: P138 %s host_ring0[%u] raw=%08x %08x %08x %08x\n",
					tag, i, w0, w1, w2, w3);
			}
		}
		rr0 = rdd_cpu_get_read_idx(M3_DATA_RING, CPU_IF_RDD_DATA, &r0r);
		rw0 = rdd_cpu_get_write_idx(M3_DATA_RING, CPU_IF_RDD_DATA, &r0w);
		rf16 = rdd_cpu_get_read_idx(M3_FEED_RING, CPU_IF_RDD_FEED, &f16r);
		rfw16 = rdd_cpu_get_write_idx(M3_FEED_RING, CPU_IF_RDD_FEED, &f16w);
		pr_info("xrdp-m3: P138 %s idx ring0_rdd r/w=%u/%u rc=%d/%d | feed16_rdd r/w=%u/%u rc=%d/%d\n",
			tag, r0r, r0w, rr0, rw0, f16r, f16w, rf16, rfw16);
	}

	/* 5) QM q268/q256/upd8 point-in-time + DQM + VIQ28 credit comparison. */
	if (QM_BLOCK.addr && QM_BLOCK.addr_count &&
	    QM_BLOCK.addr[0] >= ctx.xrdp_virt) {
		unsigned long qb = QM_BLOCK.addr[0];
		u32 q268 = readl((void __iomem *)(qb + 0x6000 + 4 * 268));
		u32 q256 = readl((void __iomem *)(qb + 0x6000 + 4 * 256));
		u32 uf8 = readl((void __iomem *)(qb + 0x6500 + 4 * 8));
		u32 q268_delta = ((q268 & 0xf) - ((q268 >> 8) & 0xf)) & 0xf;

		pr_info("xrdp-m3: P138 %s QM q268_pdfifo=%#010x wr=%u rd=%u delta_words=%u | q256_pdfifo=%#010x wr=%u rd=%u | upd8=%#010x wr=%u rd=%u delta=%u\n",
			tag, q268, q268 & 0xf, (q268 >> 8) & 0xf, q268_delta,
			q256, q256 & 0xf, (q256 >> 8) & 0xf, uf8, uf8 & 0x1ff,
			(uf8 >> 9) & 0x7f,
			((uf8 & 0x1ff) - ((uf8 >> 9) & 0x7f)) & 0x1ff);
	}
	xrdp_m3_diag_dqm_global(tag);
	xrdp_m3_diag_credit_compare(tag);

	/* 6) PSRAM physical window 0x82600000 (one ioremap, read-only). */
	{
		void __iomem *pp = ioremap(0x82600000UL, 0x2000);
		bool pp_mapped = true;
		const char *how = "ioremap";

		if (!pp && PSRAM_BLOCK.addr_count &&
		    PSRAM_BLOCK.addr[0] >= ctx.xrdp_virt) {
			pp = (void __iomem *)PSRAM_BLOCK.addr[0];
			pp_mapped = false;
			how = "PSRAM_BLOCK remap fallback";
		}
		if (!pp) {
			pr_warn("xrdp-m3: P138 %s PSRAM phys 0x82600000 dump skipped: ioremap failed\n",
				tag);
		} else {
			static const unsigned int bn_off[2] = { 0xA80, 0xB00 };
			static const unsigned int bn_id[2] = { 0x15, 0x16 };

			pr_info("xrdp-m3: P138 %s PSRAM phys=0x82600000 size=0x2000 via=%s va=%px\n",
				tag, how, pp);
			xrdp_m3_p138_dwords(tag, "PSRAM", pp, 0x000, 0x40);
			for (j = 0; j < 2; j++) {
				char b12[8 * 3 + 1] = {0};
				int blen = 0;
				unsigned int off = bn_off[j];

				xrdp_m3_p138_dwords(tag,
						    j == 0 ? "PSRAM_bn15_0xA80" : "PSRAM_bn16_0xB00",
						    pp, off, 0x20);
				for (i = 0; i < 8; i++)
					blen += scnprintf(b12 + blen,
							  sizeof(b12) - blen,
							  " %02x",
							  readb(pp + off + 0x12 + i));
				pr_info("xrdp-m3: P138 %s PSRAM bn0=%#x @%#x bytes[0x12..0x19]=%s etype@+0x1e=%02x%02x\n",
					tag, bn_id[j], off, b12,
					readb(pp + off + 0x1e),
					readb(pp + off + 0x1f));
			}
			if (pp_mapped)
				iounmap(pp);
		}
	}

	pr_info("xrdp-m3: P138 ===== p138-dump done tag=%s =====\n", tag);
	mutex_unlock(&xrdp_m3_live_lock);
}


static void xrdp_m3_diag_copy_state(const char *tag, bool dump_ctx)
{
	void __iomem *ctxp;
	unsigned long ctx_va = 0;
	unsigned int t, w;
	void __iomem *rnr1;
	u32 pcs, psts, wake, ictl, imsk;
	bdmf_boolean dest = 0;
	u8 bb = 0;
	u16 cred16 = 0, qsz16 = 0, trgt16 = 0;
	int rc;

	if (!ctx.remapped) {
		pr_warn("xrdp-m3: copystate[%s] skipped: not remapped\n", tag);
		return;
	}
	pr_info("xrdp-m3: ===== COPYSTATE %s =====\n", tag);
	if (!dump_ctx)
		pr_info("xrdp-m3: copystate[%s] RNR_CNTXT t13/t14 omitted (EN=1 post-enable reads return fixed pattern; true context captured only at pre-enable)\n",
			tag);
	if (dump_ctx) {
	if (RNR_CNTXT_BLOCK.addr && RNR_CNTXT_BLOCK.addr_count >= 2 &&
	    RNR_CNTXT_BLOCK.addr[1] >= ctx.xrdp_virt)
		ctx_va = RNR_CNTXT_BLOCK.addr[1];
	else
		ctx_va = (unsigned long)ioremap(XRD_DIAG87_CTX_PHYS, XRD_DIAG87_CTX_BYTES);
	if (!ctx_va) {
		pr_warn("xrdp-m3: copystate[%s] RNR core1 ctx map failed\n", tag);
	} else {
		ctxp = (void __iomem *)ctx_va;
			pr_info("xrdp-m3: copystate[%s] rnr1_ctx phys=%#lx va=%#lx stride=0x80 (true context readable ONLY pre-enable EN=0)\n",
				tag, (unsigned long)XRD_DIAG87_CTX_PHYS, ctx_va);
			for (t = 13; t <= 14; t++) {
				u32 rawv[32];

				for (w = 0; w < 32; w++)
					rawv[w] = readl((void __iomem *)(ctx_va + t * 0x80 + w * 4));
				pr_info("xrdp-m3: copystate[%s] image1 t%u phys=%#lx off=%#x raw w0..7=%08x %08x %08x %08x %08x %08x %08x %08x\n",
					tag, t, (unsigned long)(XRD_DIAG87_CTX_PHYS + t * 0x80),
					t * 0x80, rawv[0], rawv[1], rawv[2], rawv[3],
					rawv[4], rawv[5], rawv[6], rawv[7]);
			pr_info("xrdp-m3: copystate[%s] t%u raw w8..15=%08x %08x %08x %08x %08x %08x %08x %08x\n",
				tag, t, rawv[8], rawv[9], rawv[10], rawv[11],
				rawv[12], rawv[13], rawv[14], rawv[15]);
			pr_info("xrdp-m3: copystate[%s] t%u raw w16..23=%08x %08x %08x %08x %08x %08x %08x %08x\n",
				tag, t, rawv[16], rawv[17], rawv[18], rawv[19],
				rawv[20], rawv[21], rawv[22], rawv[23]);
			pr_info("xrdp-m3: copystate[%s] t%u raw w24..31=%08x %08x %08x %08x %08x %08x %08x %08x\n",
				tag, t, rawv[24], rawv[25], rawv[26], rawv[27],
				rawv[28], rawv[29], rawv[30], rawv[31]);
				pr_info("xrdp-m3: copystate[%s] t%u logical(swab32 raw) w4(R11)=%08x w5(R12)=%08x w8(R14)=%08x w10(R16)=%08x (holes w3/7/11/... per rdp_drv_rnr.c:238-253; reg_id map rdp_platform.c:106)\n",
					tag, t, swab32(rawv[4]), swab32(rawv[5]),
				swab32(rawv[8]), swab32(rawv[10]));
		}
		if (!(RNR_CNTXT_BLOCK.addr && RNR_CNTXT_BLOCK.addr_count >= 2 &&
		      RNR_CNTXT_BLOCK.addr[1] >= ctx.xrdp_virt))
			iounmap((void __iomem *)ctx_va);
	}
	rnr1 = (void __iomem *)rnr_regs_virt(1);
	if (rnr1) {
		pcs = readl(rnr1 + RNR_REG_PC_STS);
		psts = readl(rnr1 + RNR_REG_PROFILING_STS);
		wake = readl(rnr1 + RNR_REG_CPU_WAKEUP);
		ictl = readl(rnr1 + RNR_REG_INT_CTRL);
		imsk = readl(rnr1 + RNR_REG_INT_MASK);
		pr_info("xrdp-m3: copystate[%s] rnr1 pc_sts=%#010x cur_pc=%#x cur_pc_x4=%#x ret_pc=%#x prof_sts=%#010x trace_wp=%u idle=%u curr_thread=%u active=%u overrun=%u wake=%#010x int_ctrl=%#010x int_mask=%#010x note=PC_STS_low13_is_noise_when_idle=1(task-94)\n",
			tag, pcs, pcs & 0x1fff, (pcs & 0x1fff) << 2,
			(pcs >> 16) & 0x1fff, psts, psts & 0x1fff,
			(psts >> 13) & 1, (psts >> 14) & 0xf,
			(psts >> 18) & 1, (psts >> 19) & 1, wake, ictl, imsk);
	}
	}
	{
		uint32_t r3 = 0, w3 = 0, r4 = 0, w4 = 0;
		uint32_t fr = 0, fw = 0;
		uint32_t r17 = 0, w17 = 0, r18 = 0, w18 = 0;
		int q17 = 0, q18 = 0, rc17 = -EINVAL, rc18 = -EINVAL;

		if (g_rx3_created)
			rdd_cpu_get_read_idx(M3_CPU_LOW_RING, CPU_IF_RDD_DATA, &r3);
		if (g_rx3_created)
			rdd_cpu_get_write_idx(M3_CPU_LOW_RING, CPU_IF_RDD_DATA, &w3);
		if (g_rx4_created)
			rdd_cpu_get_read_idx(M3_CPU_HIGH_RING, CPU_IF_RDD_DATA, &r4);
		if (g_rx4_created)
			rdd_cpu_get_write_idx(M3_CPU_HIGH_RING, CPU_IF_RDD_DATA, &w4);
		if (g_feed_entries) {
			rdd_cpu_get_read_idx(M3_FEED_RING, CPU_IF_RDD_FEED, &fr);
			rdd_cpu_get_write_idx(M3_FEED_RING, CPU_IF_RDD_FEED, &fw);
		}
		if (g_rec17_created) {
			rc17 = xrdp_m3_rec_host_idx(M3_FEED_RCYCLE_RING, &r17, &w17);
			q17 = rdp_cpu_ring_get_queued(M3_FEED_RCYCLE_RING);
		}
		if (g_rec18_created) {
			rc18 = xrdp_m3_rec_host_idx(M3_TX_RCYCLE_RING, &r18, &w18);
			q18 = rdp_cpu_ring_get_queued(M3_TX_RCYCLE_RING);
		}
		pr_info("xrdp-m3: copystate[%s] RX ring0 pkts=%d irqs=%d errs=%d | ring34 active=%d r3=%d(idx %u/%u) r4=%d(idx %u/%u) pkts=%d irqs=%d errs=%d | feed16 irq_ok=%d irqs=%d idx=%u/%u fill calls=%d filled=%d short=%d ier=%d | rec17/18 freed=%d/%d irqs=%d/%d stop=%d\n",
			tag, atomic_read(&m3_rx_packets), atomic_read(&m3_irq_count),
			atomic_read(&m3_rx_errors), xrdp_m3_ring34_active(),
			g_rx3_created, r3, w3, g_rx4_created, r4, w4,
			atomic_read(&g_rx34_packets),
			atomic_read(&g_rx34_irqs), atomic_read(&g_rx34_errors),
			g_feed_irq_ok, atomic_read(&g_feed_irqs), fr, fw,
			atomic_read(&g_feed_fill_calls), atomic_read(&g_feed_filled),
			atomic_read(&g_feed_fill_short), (int)g_feed_ier_armed,
			atomic_read(&g_rec17_freed), atomic_read(&g_rec18_freed),
			atomic_read(&g_rec17_irqs), atomic_read(&g_rec18_irqs),
			(int)xrdp_m3_rec_stop);
		pr_info("xrdp-m3: copystate[%s] feed16 detail calls=%d ok=%d full=%d nomem=%d other=%d short=%d filled=%d min_queued=%d queued=%d buff_err=%u gbpm_total=%u gbpm_avail=%u | rec17(written=%d read=%d freed=%d alloc_fail=%u queued=%d idx=%u/%u rc=%d irqs=%d poll_freed=%d) rec18(written=%d read=%d freed=%d alloc_fail=%u queued=%d idx=%u/%u rc=%d irqs=%d poll_freed=%d)\n",
			tag, atomic_read(&g_feed_fill_calls),
			atomic_read(&g_feed_fill_ok), atomic_read(&g_feed_fill_full),
			atomic_read(&g_feed_fill_nomem), atomic_read(&g_feed_fill_other),
			atomic_read(&g_feed_fill_short), atomic_read(&g_feed_filled),
			atomic_read(&g_feed_min_queued),
			g_feed_entries ? rdp_cpu_ring_get_queued(M3_FEED_RING) : 0,
			rdp_cpu_feed_stats_buff_err(),
			xrdp_m3_gbpm_total(), xrdp_m3_gbpm_avail(),
			atomic_read(&g_rec17_written), atomic_read(&g_rec17_read),
			atomic_read(&g_rec17_freed), host_ring[M3_FEED_RCYCLE_RING].stats_buff_err,
			q17, r17, w17, rc17, atomic_read(&g_rec17_irqs),
			atomic_read(&g_rec17_poll_freed),
			atomic_read(&g_rec18_written), atomic_read(&g_rec18_read),
			atomic_read(&g_rec18_freed), host_ring[M3_TX_RCYCLE_RING].stats_buff_err,
			q18, r18, w18, rc18, atomic_read(&g_rec18_irqs),
			atomic_read(&g_rec18_poll_freed));
	}
	if (QM_BLOCK.addr && QM_BLOCK.addr_count &&
	    QM_BLOCK.addr[0] >= ctx.xrdp_virt) {
		unsigned long qb = QM_BLOCK.addr[0];
		u32 q268 = readl((void __iomem *)(qb + 0x6000 + 4 * 268));
		u32 q256 = readl((void __iomem *)(qb + 0x6000 + 4 * 256));
		u32 uf8 = readl((void __iomem *)(qb + 0x6500 + 4 * 8));
		u32 q268_delta = ((q268 & 0xf) - ((q268 >> 8) & 0xf)) & 0xf;
		u32 uf8_delta = ((uf8 & 0x1ff) - ((uf8 >> 9) & 0x7f)) & 0x1ff;
		u32 ue[8];
		unsigned int ui;

		for (ui = 0; ui < 8; ui++)
			ue[ui] = readl((void __iomem *)(qb + 0x6500 + 32 + 4 * ui));
		pr_info("xrdp-m3: copystate[%s] QM q268 pdfifo=%#010x wr=%u rd=%u ptr_delta_words=%u pd_slots_hint=%u (4 ptr units per 16B slot, not raw PD count) | q256 pdfifo=%#010x wr=%u rd=%u | upd8[0x6500+32]=%#010x wr=%u rd=%u wr_minus_rd=%u | upd8 raw[0..7]=%08x %08x %08x %08x %08x %08x %08x %08x\n",
			tag, q268, q268 & 0xf, (q268 >> 8) & 0xf,
			q268_delta, q268_delta >> 2,
			q256, q256 & 0xf, (q256 >> 8) & 0xf,
			uf8, uf8 & 0x1ff, (uf8 >> 9) & 0x7f, uf8_delta,
			ue[0], ue[1], ue[2], ue[3], ue[4], ue[5], ue[6], ue[7]);
	}
	xrdp_m3_diag_dqm_global(tag);
	rc = ag_drv_dsptchr_credit_cnt_get(28, &cred16);
	(void)ag_drv_dsptchr_q_size_params_get(28, &qsz16);
	(void)ag_drv_dsptchr_queue_mapping_crdt_cfg_get(28, &bb, &trgt16);
	(void)ag_drv_dsptchr_queue_mapping_q_dest_get(28, &dest);
	if (DSPTCHR_BLOCK.addr && DSPTCHR_BLOCK.addr_count &&
	    DSPTCHR_BLOCK.addr[0] >= ctx.xrdp_virt) {
		unsigned long db = DSPTCHR_BLOCK.addr[0];
		u32 vlim = readl((void __iomem *)(db + 0x300 + 4 * 28));
		u32 vsz = readl((void __iomem *)(db + 0x280 + 4 * 28));
		u32 vcrdt = readl((void __iomem *)(db + 0x400 + 4 * 28));
		u32 vdest = readl((void __iomem *)(db + 0x4c0));

		pr_info("xrdp-m3: copystate[%s] VIQ28 AG credit=%u qsize=%u dest=%u bb=%u trgt=%#x rc=%d | RAW lim[0x370]=%#010x credit_raw=%u cmn=%u grntd=%u | size[0x2f0]=%#010x qsize_raw=%u | crdt[0x470]=%#010x bb_raw=%u trgt_raw=%#x | qdest[0x4c0]=%#010x q28_disp=%u\n",
			tag, cred16, qsz16, (unsigned)dest, bb, trgt16, rc,
			vlim, (vlim >> 20) & 0xfff, vlim & 0x3ff,
			(vlim >> 10) & 0x3ff, vsz, vsz & 0x3ff,
			vcrdt, vcrdt & 0xff, (vcrdt >> 16) & 0xffff,
			vdest, (vdest >> 28) & 1);
	} else {
		pr_warn("xrdp-m3: copystate[%s] VIQ28 RAW skipped: DSPTCHR_BLOCK unmapped (AG credit=%u qsize=%u dest=%u bb=%u trgt=%#x rc=%d)\n",
			tag, cred16, qsz16, (unsigned)dest, bb, trgt16, rc);
	}
	xrdp_m3_diag_credit_compare(tag);
	xrdp_m3_diag_psram_state(tag);
	xrdp_m3_diag_rnr_core1_qm8(tag);
	xrdp_m3_diag_early_regs(tag);
	pr_info("xrdp-m3: ===== COPYSTATE %s done =====\n", tag);
}

void xrdp_m3_pre_enable_hook(void);
void xrdp_m3_pre_enable_hook(void)
{
	if (!recycle_rings)
		return;
	pr_info("xrdp_m3: pre-enable hook entered before rdp_block_enable\n");
	xrdp_m3_diag_copy_state("pre-enable", true);
}


/*
 * task-30: RNR core1 profiling trace helpers (stage3/4, rnr_trace_ms > 0).
 * baseline() only reads counters/registers; run() programs the RNR core1
 * tracer, waits, stops it, and dumps the 128-entry trace buffer.
 */
static void xrdp_m3_rnr_trace_baseline(const char *tag)
{
	u32 d_r = 0, d_w = 0, f_r = 0, f_w = 0;
	u32 tv0 = 0, tv1 = 0, dv0 = 0, dv1 = 0, dr0 = 0, dr1 = 0;
	bdmf_boolean ne = 0, pr = 0;
	u32 tokens = 0, pushed = 0, popped = 0, head = 0, tail = 0;
	u16 credit = 0, trgt = 0;
	u8 bb = 0;
	bdmf_boolean dest = 0;
	unsigned long va;
	u8 __iomem *p;
	unsigned int i;
	int r1, r2, r3, r4, r5, r6, r7, r8;

	if (!ctx.remapped) {
		pr_warn("xrdp_m3: rnrtrace baseline[%s] skipped: not remapped\n", tag);
		return;
	}
	r1 = rdd_cpu_get_read_idx(M3_DATA_RING, CPU_IF_RDD_DATA, &d_r);
	r2 = rdd_cpu_get_write_idx(M3_DATA_RING, CPU_IF_RDD_DATA, &d_w);
	r3 = rdd_cpu_get_read_idx(M3_FEED_RING, CPU_IF_RDD_FEED, &f_r);
	r4 = rdd_cpu_get_write_idx(M3_FEED_RING, CPU_IF_RDD_FEED, &f_w);
	pr_info("xrdp_m3: rnrtrace baseline[%s] ring0 r/w=%u/%u rc=%d/%d feed16 r/w=%u/%u rc=%d/%d feed_entries=%u feed_base=%#llx feed_rw=%#llx irq=%d irq_ok=%d irq_cnt=%d rx_pkts=%d rx_err=%d\n",
		tag, d_r, d_w, r1, r2, f_r, f_w, r3, r4,
		g_feed_entries, (unsigned long long)g_feed_base,
		(unsigned long long)g_feed_rw, m3_irq, m3_irq_ok,
		atomic_read(&m3_irq_count), atomic_read(&m3_rx_packets),
		atomic_read(&m3_rx_errors));

	r1 = ag_drv_qm_total_valid_cnt_get(268 * 2, &tv0);
	r2 = ag_drv_qm_total_valid_cnt_get(268 * 2 + 1, &tv1);
	r3 = ag_drv_qm_dqm_valid_cnt_get(268 * 2, &dv0);
	r4 = ag_drv_qm_dqm_valid_cnt_get(268 * 2 + 1, &dv1);
	r5 = ag_drv_qm_drop_counter_get(268 * 2, &dr0);
	r6 = ag_drv_qm_drop_counter_get(268 * 2 + 1, &dr1);
	r7 = ag_drv_qm_is_queue_not_empty_get(268, &ne);
	r8 = ag_drv_qm_is_queue_pop_ready_get(268, &pr);
	pr_info("xrdp_m3: rnrtrace baseline[%s] q268 total=%u/%u dqm_valid=%u/%u drop=%u/%u ne=%u pr=%u rc=%d/%d/%d/%d/%d/%d/%d/%d\n",
		tag, tv0, tv1, dv0, dv1, dr0, dr1, (unsigned)ne,
		(unsigned)pr, r1, r2, r3, r4, r5, r6, r7, r8);

	r1 = ag_drv_dqm_tokens_used_get(&tokens);
	r2 = ag_drv_dqm_num_pushed_get(&pushed);
	r3 = ag_drv_dqm_num_popped_get(&popped);
	r4 = ag_drv_dqm_head_ptr_get(268, &head);
	r5 = ag_drv_dqm_tail_ptr_get(268, &tail);
	pr_info("xrdp_m3: rnrtrace baseline[%s] dqm tokens=%u pushed=%u popped=%u queued=%u q268_head=%#x q268_tail=%#x rc=%d/%d/%d/%d/%d\n",
		tag, tokens, pushed, popped, pushed - popped, head, tail,
		r1, r2, r3, r4, r5);

	r1 = ag_drv_dsptchr_credit_cnt_get(28, &credit);
	r2 = ag_drv_dsptchr_queue_mapping_q_dest_get(28, &dest);
	r3 = ag_drv_dsptchr_queue_mapping_crdt_cfg_get(28, &bb, &trgt);
	pr_info("xrdp_m3: rnrtrace baseline[%s] viq28 dest=%u bb=%u trgt=%#x credit=%u rc=%d/%d/%d\n",
		tag, (unsigned)dest, bb, trgt, credit, r1, r2, r3);

	if (!RNR_MEM_BLOCK.addr || RNR_MEM_BLOCK.addr_count < 2) {
		pr_warn("xrdp_m3: rnrtrace baseline[%s] copy_pd skipped: RNR_MEM_BLOCK unmapped (n=%u)\n",
			tag, RNR_MEM_BLOCK.addr_count);
		return;
	}
	va = RNR_MEM_BLOCK.addr[1];
	if (va < ctx.xrdp_virt) {
		pr_warn("xrdp_m3: rnrtrace baseline[%s] copy_pd skipped: core1=%#lx not remapped\n",
			tag, va);
		return;
	}
	p = (u8 __iomem *)va;
	for (i = 0; i < 4; i++) {
		unsigned int off = 0x1480 + i * 16;
		u8 buf[16];
		u32 raw[4] = { 0, 0, 0, 0 };
		unsigned int valid = 0, headroom = 0, dontagg = 0;
		unsigned int mccopy = 0, reproc = 0, color = 0, fcopy = 0;
		unsigned int flq = 0, slq = 0, serial = 0, bnnum = 0;
		unsigned int plen = 0, drop = 0, tm1 = 0, lan = 0;
		unsigned int iport = 0, absf = 0, tm0 = 0, bn0 = 0;
		unsigned int nonempty, j;

		for (j = 0; j < 16; j++) {
			buf[j] = readb(p + off + j);
			raw[j >> 2] |= (u32)buf[j] << ((j & 3) * 8);
		}
		nonempty = (raw[0] | raw[1] | raw[2] | raw[3]) != 0;
		RDD_PROCESSING_TX_DESCRIPTOR_VALID_READ(valid, buf);
		RDD_PROCESSING_TX_DESCRIPTOR_HEADROOM_READ(headroom, buf);
		RDD_PROCESSING_TX_DESCRIPTOR_DONT_AGG_READ(dontagg, buf);
		RDD_PROCESSING_TX_DESCRIPTOR_MC_COPY_READ(mccopy, buf);
		RDD_PROCESSING_TX_DESCRIPTOR_REPROCESS_READ(reproc, buf);
		RDD_PROCESSING_TX_DESCRIPTOR_COLOR_READ(color, buf);
		RDD_PROCESSING_TX_DESCRIPTOR_FORCE_COPY_READ(fcopy, buf);
		RDD_PROCESSING_TX_DESCRIPTOR_SECOND_LEVEL_Q_READ(slq, buf);
		RDD_PROCESSING_TX_DESCRIPTOR_FIRST_LEVEL_Q_READ(flq, buf);
		RDD_PROCESSING_TX_DESCRIPTOR_SERIAL_NUM_READ(serial, buf);
		RDD_PROCESSING_TX_DESCRIPTOR_BN_NUM_READ(bnnum, buf);
		RDD_PROCESSING_TX_DESCRIPTOR_PACKET_LENGTH_READ(plen, buf);
		RDD_PROCESSING_TX_DESCRIPTOR_DROP_READ(drop, buf);
		RDD_PROCESSING_TX_DESCRIPTOR_TARGET_MEM_1_READ(tm1, buf);
		RDD_PROCESSING_TX_DESCRIPTOR_LAN_READ(lan, buf);
		RDD_PROCESSING_TX_DESCRIPTOR_INGRESS_PORT_READ(iport, buf);
		RDD_PROCESSING_TX_DESCRIPTOR_TARGET_MEM_0_READ(tm0, buf);
		RDD_PROCESSING_TX_DESCRIPTOR_ABS_READ(absf, buf);
		RDD_PROCESSING_TX_DESCRIPTOR_BUFFER_NUMBER_0_OR_ABS_0_READ(bn0, buf);
		pr_info("xrdp_m3: rnrtrace baseline[%s] copy_pd[%u] @%03x raw=%08x %08x %08x %08x nonempty=%u\n",
			tag, i, off, raw[0], raw[1], raw[2], raw[3],
			nonempty);
		pr_info("xrdp_m3: rnrtrace baseline[%s] copy_pd[%u] dec(be) valid=%u headroom=%u dontagg=%u mccopy=%u reproc=%u color=%u fcopy=%u | slq=%u flq=%u serial=%u bnnum=%u plen=%u drop=%u | tm1=%u lan=%u iport=%u tm0=%u abs=%u bn0=%#x\n",
			tag, i, valid, headroom, dontagg, mccopy, reproc,
			color, fcopy, slq, flq, serial, bnnum, plen, drop,
			tm1, lan, iport, tm0, absf, bn0);
	}
}

static void xrdp_m3_rnr_trace_dump(void)
{
	RDD_RUNNER_PROFILING_TRACE_BUFFER_DTS *tb;
	unsigned int i, printed = 0, ff_slots = 0, zero_slots = 0;
	unsigned int sentinel_slots = 0;
	bool all_ff = true;

	if (!rdp_runner_core_addr[1]) {
		pr_warn("xrdp_m3: rnrtrace dump skipped: rdp_runner_core_addr[1] uninitialized\n");
		return;
	}
	tb = RDD_RUNNER_PROFILING_TRACE_BUFFER_PTR(1);
	if (!tb) {
		pr_warn("xrdp_m3: rnrtrace dump skipped: trace buffer pointer is NULL\n");
		return;
	}
	pr_info("xrdp_m3: rnrtrace buffer core=1 va=%#lx off=%#x entries=%u\n",
		(unsigned long)tb,
		RDD_RUNNER_PROFILING_TRACE_BUFFER_ADDRESS_ARR[1],
		RDD_RUNNER_PROFILING_TRACE_BUFFER_SIZE);
	{
		unsigned long rva = rnr_regs_virt(1);
		if (rva) {
			u32 pcs = readl((void __iomem *)(rva + RNR_REG_PC_STS));
			u32 psts = readl((void __iomem *)(rva + RNR_REG_PROFILING_STS));
			u32 wake = readl((void __iomem *)(rva + RNR_REG_CPU_WAKEUP));
			pr_info("xrdp_m3: rnrtrace dump status core1 pc_sts=%#010x cur_pc=%#x ret=%#x prof_sts=%#010x trace_wp=%u idle=%u curr_thread=%u active=%u overrun=%u wake=%#x wake_thread=%u note=PC_STS_low13_is_noise_when_idle=1(task-94)\n",
				pcs, pcs & 0x1fff, (pcs >> 16) & 0x1fff,
				psts, psts & 0x1fff, (psts >> 13) & 1,
				(psts >> 14) & 0xf, (psts >> 18) & 1,
				(psts >> 19) & 1, wake, wake & 0xf);
		}
	}
	for (i = 0; i < RDD_RUNNER_PROFILING_TRACE_BUFFER_SIZE; i++) {
		RDD_TRACE_EVENT_DTS ev;
		u32 raw, info = 0, task = 0;
		u16 ts = 0, pc = 0, acc = 0;
		u8 eid = 0;

		raw = readl((void __iomem *)((u8 *)tb +
					    i * sizeof(RDD_TRACE_EVENT_DTS)));
		if (raw == 0xffffffffU) {
			/* p134: scan all 128 slots (wraparound or gaps may follow). */
			ff_slots++;
			continue;
		}
		if (raw == 0) {
			zero_slots++;
			continue;
		}
		memcpy(&ev, &raw, sizeof(ev));
		RDD_TRACE_EVENT_TRACE_EVENT_INFO_READ(info, &ev);
		RDD_TRACE_EVENT_TIMESTAMP_READ(ts, &ev);
		RDD_TRACE_EVENT_EVENT_ID_READ(eid, &ev);
		RDD_TRACE_EVENT_INCOMING_TASK_NUM_READ(task, &ev);
		RDD_TRACE_EVENT_TASK_PC_READ(pc, &ev);
		RDD_TRACE_EVENT_ACC_TYPE_READ(acc, &ev);
		if (info == 0x3ffffU && ts == 0xfffU) {
			sentinel_slots++;
			pr_info("xrdp_m3: rnrtrace TRACE#%u w=%08x info=%#x ts=%u sentinel (continue scan)\n",
				i, raw, info, ts);
			continue;
		}
		all_ff = false;
		printed++;
		if (task == 0xfU)
			pr_info("xrdp_m3: rnrtrace TRACE#%u w=%08x ts=%u ev=%u task=%u(INVALID) pc=%#x acc=%#x\n",
				i, raw, ts, eid, task,
				(unsigned int)pc << 2, (unsigned int)acc);
		else
			pr_info("xrdp_m3: rnrtrace TRACE#%u w=%08x ts=%u ev=%u task=%u pc=%#x acc=%#x\n",
				i, raw, ts, eid, task,
				(unsigned int)pc << 2, (unsigned int)acc);
	}
	if (all_ff && !printed)
		pr_info("xrdp_m3: rnrtrace dump: no valid entries (buffer all 0xFF)\n");
	pr_info("xrdp_m3: rnrtrace dump done examined=%u printed=%u ff=%u zero=%u sentinel=%u all_ff=%u\n",
		RDD_RUNNER_PROFILING_TRACE_BUFFER_SIZE, printed, ff_slots,
		zero_slots, sentinel_slots, all_ff ? 1U : 0U);
}

static int xrdp_m3_rnr_trace_run(void)
{
	rnr_regs_trace_config tc, rb;
	rnr_quad_general_config_profiling_config qcfg;
	struct xrdp_rnr_profiling_cfg cfg;
	struct xrdp_rnr_profiling_res res;
	bdmf_boolean profiling_on = 0;
	uint32_t num_cycles = 0;
	int rc, r, r2, r3, r4;

	if (!rnr_trace_ms)
		return 0;
	if (xrdp_m3_early_active) {
		pr_warn("xrdp_m3: rnrtrace skipped: early trace is active; dump it with rnr_trace_early_dump first\n");
		return -EBUSY;
	}
	pr_info("xrdp_m3: rnrtrace start stage=%d ms=%u mode=%u task=%u wakeup_log=%u wrap=%u (RNR core1 profiling trace)\n",
		stage, rnr_trace_ms, rnr_trace_mode, rnr_trace_task,
		rnr_trace_wakeup_log, rnr_trace_wrap);
	xrdp_m3_rnr_trace_baseline("pre");

	drv_rnr_profiling_core_init(1);

	/* Pulse trace FIFO reset/clear (assert then deassert); never leave asserted. */
	r = ag_drv_rnr_regs_reset_trace_fifo_set(1, 1);
	r2 = ag_drv_rnr_regs_clear_trace_fifo_overrun_set(1, 1);
	r3 = ag_drv_rnr_regs_reset_trace_fifo_set(1, 0);
	r4 = ag_drv_rnr_regs_clear_trace_fifo_overrun_set(1, 0);
	pr_info("xrdp_m3: rnrtrace reset/clear pulse rc=%d/%d/%d/%d (assert 1,1 -> deassert 0,0)\n",
		r, r2, r3, r4);

	memset(&tc, 0, sizeof(tc));
	memset(&rb, 0, sizeof(rb));
	r = ag_drv_rnr_regs_trace_config_get(1, &tc);
	pr_info("xrdp_m3: rnrtrace trace_cfg get rc=%d wrap=%u mode=%u dis_wakeup_log=%u dis_idle_in=%u task=%u idle_src=%u reset_fifo=%u clr_overrun=%u\n",
		r, (unsigned)tc.trace_wraparound, (unsigned)tc.trace_mode,
		(unsigned)tc.trace_disable_wakeup_log,
		(unsigned)tc.trace_disable_idle_in, (unsigned)tc.trace_task,
		(unsigned)tc.idle_counter_source_sel,
		(unsigned)tc.trace_reset_event_fifo,
		(unsigned)tc.trace_clear_fifo_overrun);
	tc.trace_wraparound = rnr_trace_wrap ? 1 : 0;
	tc.trace_mode = rnr_trace_mode ? 1 : 0;
	tc.trace_disable_wakeup_log = rnr_trace_wakeup_log ? 0 : 1;
	tc.trace_disable_idle_in = 0;
	tc.trace_task = (uint8_t)(rnr_trace_task > 15 ? 15 : rnr_trace_task);
	/* Pulse TRACE_RESET_EVENT_FIFO/TRACE_CLEAR_FIFO_OVERRUN, then deassert both. */
	tc.trace_reset_event_fifo = 1;
	tc.trace_clear_fifo_overrun = 1;
	r2 = ag_drv_rnr_regs_trace_config_set(1, &tc);
	tc.trace_reset_event_fifo = 0;
	tc.trace_clear_fifo_overrun = 0;
	r3 = ag_drv_rnr_regs_trace_config_set(1, &tc);
	r4 = ag_drv_rnr_regs_trace_config_get(1, &rb);
	pr_info("xrdp_m3: rnrtrace trace_cfg pulse set1 rc=%d set0 rc=%d get rc=%d wrap=%u mode=%u dis_wakeup_log=%u dis_idle_in=%u task=%u idle_src=%u reset_fifo=%u clr_overrun=%u (expect reset=0 clr=0)\n",
		r2, r3, r4, (unsigned)rb.trace_wraparound,
		(unsigned)rb.trace_mode,
		(unsigned)rb.trace_disable_wakeup_log,
		(unsigned)rb.trace_disable_idle_in, (unsigned)rb.trace_task,
		(unsigned)rb.idle_counter_source_sel,
		(unsigned)rb.trace_reset_event_fifo,
		(unsigned)rb.trace_clear_fifo_overrun);

	memset(&cfg, 0, sizeof(cfg));
	cfg.enable_quads[0] = 1;
	cfg.num_cycles = rnr_trace_ms * 1000000U;
	rc = xrdp_rnr_profiling_set_config(&cfg);
	pr_info("xrdp_m3: rnrtrace profiling_set_config rc=%d enable_quads={%u,%u,%u,%u} num_cycles=%u ms=%u\n",
		rc, (unsigned)cfg.enable_quads[0],
		(unsigned)cfg.enable_quads[1],
		(unsigned)cfg.enable_quads[2],
		(unsigned)cfg.enable_quads[3],
		cfg.num_cycles, rnr_trace_ms);
	if (!rc) {
		msleep(rnr_trace_ms);
	} else {
		pr_err("xrdp_m3: rnrtrace profiling_set_config failed rc=%d; skipping wait\n",
			rc);
	}

	/* Read result/status before stopping profiling so total_cnt/cycles reflect the run. */
	memset(&res, 0, sizeof(res));
	r = xrdp_rnr_profiling_get_result(&res);
	r2 = ag_drv_ubus_slv_profiling_status_get(&profiling_on, &num_cycles);
	pr_info("xrdp_m3: rnrtrace result(pre-stop) rc=%d profiling_on=%u total_cnt=%u idle0..3=%u/%u/%u/%u | status rc=%d on=%u cycles=%u\n",
		r, (unsigned)res.profiling_on, res.total_cnt,
		res.idle_cnts[0], res.idle_cnts[1], res.idle_cnts[2],
		res.idle_cnts[3], r2, (unsigned)profiling_on,
		num_cycles);

	/* Stop profiling, disable all quad0 trace cores, and let the FIFO settle. */
	r = ag_drv_ubus_slv_profiling_cfg_set(0, 0, 0, 0);
	memset(&qcfg, 0, sizeof(qcfg));
	r2 = ag_drv_rnr_quad_general_config_profiling_config_get(0, &qcfg);
	pr_info("xrdp_m3: rnrtrace stop profiling_cfg_set rc=%d quad0 get rc=%d counter_lsb=%u en=%u/%u/%u/%u\n",
		r, r2, (unsigned)qcfg.counter_lsb_sel,
		(unsigned)qcfg.enable_trace_core_0,
		(unsigned)qcfg.enable_trace_core_1,
		(unsigned)qcfg.enable_trace_core_2,
		(unsigned)qcfg.enable_trace_core_3);
	qcfg.enable_trace_core_0 = 0;
	qcfg.enable_trace_core_1 = 0;
	qcfg.enable_trace_core_2 = 0;
	qcfg.enable_trace_core_3 = 0;
	r3 = ag_drv_rnr_quad_general_config_profiling_config_set(0, &qcfg);
	mdelay(2);
	pr_info("xrdp_m3: rnrtrace quad0 trace disable set rc=%d\n", r3);

	xrdp_m3_rnr_trace_dump();
	xrdp_m3_rnr_trace_baseline("post");
	return rc;
}

/* p134: start RNR core1 profiling trace right after rdp_block_enable; manual stop only. */
static int xrdp_m3_early_trace_start(void)
{
	rnr_regs_trace_config tc, rb;
	rnr_quad_general_config_profiling_config qcfg;
	bdmf_boolean ce = 0, ps = 0, ms = 0, ds = 0, on = 0;
	uint32_t cyc = 0;
	int rc = 0, r, r2, r3, r4;

	if (!early_trace)
		return 0;
	if (stage != 3) {
		pr_warn("xrdp_m3: earlytrace armed only in stage=3 (stage=%d); skipped\n",
			stage);
		return 0;
	}
	if (!ctx.remapped || !rdp_runner_core_addr[1] ||
	    RNR_MEM_BLOCK.addr_count < 2 ||
	    RNR_MEM_BLOCK.addr[1] < ctx.xrdp_virt) {
		pr_err("xrdp_m3: earlytrace skipped: RNR core1 not remapped (remapped=%d core_addr=%#lx)\n",
			ctx.remapped, rdp_runner_core_addr[1]);
		return -ENODEV;
	}
	mutex_lock(&xrdp_m3_early_lock);
	if (xrdp_m3_early_active) {
		mutex_unlock(&xrdp_m3_early_lock);
		return 0;
	}
	pr_info("xrdp_m3: earlytrace ARM start mode=%u task=%u wakeup_log=%u wrap=%u manual_stop=1 (right after rdp_block_enable; no auto-stop)\n",
		early_trace_mode, early_trace_task, early_trace_wakeup_log,
		early_trace_wrap);
	drv_rnr_profiling_core_init(1);
	r = ag_drv_rnr_regs_reset_trace_fifo_set(1, 1);
	r2 = ag_drv_rnr_regs_clear_trace_fifo_overrun_set(1, 1);
	r3 = ag_drv_rnr_regs_reset_trace_fifo_set(1, 0);
	r4 = ag_drv_rnr_regs_clear_trace_fifo_overrun_set(1, 0);
	pr_info("xrdp_m3: earlytrace reset/clear pulse rc=%d/%d/%d/%d\n",
		r, r2, r3, r4);
	drv_rnr_profiling_clear_trace(1);

	memset(&tc, 0, sizeof(tc));
	memset(&rb, 0, sizeof(rb));
	r = ag_drv_rnr_regs_trace_config_get(1, &tc);
	pr_info("xrdp_m3: earlytrace trace_cfg get rc=%d wrap=%u mode=%u dis_wakeup_log=%u dis_idle_in=%u task=%u idle_src=%u\n",
		r, (unsigned)tc.trace_wraparound, (unsigned)tc.trace_mode,
		(unsigned)tc.trace_disable_wakeup_log,
		(unsigned)tc.trace_disable_idle_in, (unsigned)tc.trace_task,
		(unsigned)tc.idle_counter_source_sel);
	pr_info("xrdp_m3: earlytrace semantics: mode=%u (%s) wrap=%u (%s) wakeup_log=%u (%s) task=%u (%s)\n",
		early_trace_mode,
		early_trace_mode ? "single-task" : "all-tasks (trace_task ignored)",
		early_trace_wrap,
		early_trace_wrap ? "wraparound" : "stop-at-full",
		early_trace_wakeup_log,
		early_trace_mode ? (early_trace_wakeup_log ? "enabled" : "disabled") : "n/a in all-tasks",
		early_trace_task, early_trace_mode ? "used" : "ignored");
	tc.trace_wraparound = early_trace_wrap ? 1 : 0;
	tc.trace_mode = early_trace_mode ? 1 : 0;
	tc.trace_disable_wakeup_log = early_trace_wakeup_log ? 0 : 1;
	tc.trace_disable_idle_in = 0;
	tc.trace_task = (uint8_t)(early_trace_task > 15 ? 15 : early_trace_task);
	tc.trace_reset_event_fifo = 1;
	tc.trace_clear_fifo_overrun = 1;
	r2 = ag_drv_rnr_regs_trace_config_set(1, &tc);
	tc.trace_reset_event_fifo = 0;
	tc.trace_clear_fifo_overrun = 0;
	r3 = ag_drv_rnr_regs_trace_config_set(1, &tc);
	r4 = ag_drv_rnr_regs_trace_config_get(1, &rb);
	pr_info("xrdp_m3: earlytrace trace_cfg set rc=%d/%d get rc=%d wrap=%u mode=%u dis_wakeup_log=%u task=%u reset=%u clr=%u\n",
		r2, r3, r4, (unsigned)rb.trace_wraparound,
		(unsigned)rb.trace_mode, (unsigned)rb.trace_disable_wakeup_log,
		(unsigned)rb.trace_task, (unsigned)rb.trace_reset_event_fifo,
		(unsigned)rb.trace_clear_fifo_overrun);

	memset(&qcfg, 0, sizeof(qcfg));
	r = ag_drv_rnr_quad_general_config_profiling_config_get(0, &qcfg);
	qcfg.enable_trace_core_0 = 1;
	qcfg.enable_trace_core_1 = 1;
	qcfg.enable_trace_core_2 = 1;
	qcfg.enable_trace_core_3 = 1;
	r2 = ag_drv_rnr_quad_general_config_profiling_config_set(0, &qcfg);
	pr_info("xrdp_m3: earlytrace quad0 get rc=%d counter_lsb=%u en=%u/%u/%u/%u set rc=%d\n",
		r, (unsigned)qcfg.counter_lsb_sel,
		(unsigned)qcfg.enable_trace_core_0,
		(unsigned)qcfg.enable_trace_core_1,
		(unsigned)qcfg.enable_trace_core_2,
		(unsigned)qcfg.enable_trace_core_3, r2);

	r = ag_drv_ubus_slv_profiling_cycle_num_set(0xffffffffU);
	r2 = ag_drv_ubus_slv_profiling_cfg_set(1, 1, 1, 0);
	r3 = ag_drv_ubus_slv_profiling_cfg_get(&ce, &ps, &ms, &ds);
	r4 = ag_drv_ubus_slv_profiling_status_get(&on, &cyc);
	pr_info("xrdp_m3: earlytrace profiling start cycle_num_set rc=%d cfg_set(1,1,1,0) rc=%d cfg_get rc=%d ce=%u start=%u manual_stop=%u do_stop=%u status rc=%d on=%u cycles=%u\n",
		r, r2, r3, (unsigned)ce, (unsigned)ps, (unsigned)ms,
		(unsigned)ds, r4, (unsigned)on, cyc);
	if (r || r2) {
		pr_err("xrdp_m3: earlytrace ARM failed rc=%d/%d\n", r, r2);
		rc = -EIO;
	} else {
		xrdp_m3_early_active = true;
		pr_info("xrdp_m3: earlytrace ARMED core=1 task=%u mode=%u wrap=%u wakeup_log=%u manual_stop=1; dump via echo 1 > /sys/module/xrdp_m3_probe/parameters/rnr_trace_early_dump\n",
			early_trace_task, early_trace_mode, early_trace_wrap,
			early_trace_wakeup_log);
	}
	mutex_unlock(&xrdp_m3_early_lock);
	return rc;
}

/* p134: manual stop + result + trace buffer dump (assumes xrdp_m3_early_lock held). */
static int xrdp_m3_early_trace_dump_locked(void)
{
	rnr_regs_trace_config rb;
	rnr_quad_general_config_profiling_config qcfg;
	struct xrdp_rnr_profiling_res res;
	bdmf_boolean ce = 0, ps = 0, ms = 0, ds = 0, on = 0;
	uint32_t cyc_before = 0, cyc_after = 0, counter = 0, pre_cycles = 0;
	int r, r2, r3, r4;
	unsigned int i;

	memset(&rb, 0, sizeof(rb));
	r = ag_drv_ubus_slv_profiling_cfg_get(&ce, &ps, &ms, &ds);
	r2 = ag_drv_ubus_slv_profiling_status_get(&on, &cyc_before);
	r3 = ag_drv_ubus_slv_profiling_counter_get(&counter);
	r4 = ag_drv_rnr_regs_trace_config_get(1, &rb);
	pr_info("xrdp_m3: earlytrace dump pre-stop cfg rc=%d ce=%u start=%u manual_stop=%u do_stop=%u status rc=%d on=%u cycles=%u counter rc=%d=%u | trace_cfg rc=%d wrap=%u mode=%u dis_wakeup_log=%u task=%u reset=%u clr_overrun=%u\n",
		r, (unsigned)ce, (unsigned)ps, (unsigned)ms, (unsigned)ds,
		r2, (unsigned)on, cyc_before, r3, counter, r4,
		(unsigned)rb.trace_wraparound, (unsigned)rb.trace_mode,
		(unsigned)rb.trace_disable_wakeup_log, (unsigned)rb.trace_task,
		(unsigned)rb.trace_reset_event_fifo,
		(unsigned)rb.trace_clear_fifo_overrun);
	pre_cycles = cyc_before;
	if (!pre_cycles)
		pre_cycles = 0xffffffffU;
	memset(&res, 0, sizeof(res));
	r = xrdp_rnr_profiling_get_result(&res);
	pr_info("xrdp_m3: earlytrace result(pre-stop) rc=%d on=%u total_cnt=%u est_total_from_cycles=%u idle0..7=%u/%u/%u/%u/%u/%u/%u/%u\n",
		r, (unsigned)res.profiling_on, res.total_cnt,
		pre_cycles * 2U, res.idle_cnts[0], res.idle_cnts[1],
		res.idle_cnts[2], res.idle_cnts[3], res.idle_cnts[4],
		res.idle_cnts[5], res.idle_cnts[6], res.idle_cnts[7]);

	/* Manual stop: keep start/ce asserted, assert manual_stop_mode + do_manual_stop. */
	r = ag_drv_ubus_slv_profiling_cfg_set(1, 1, 1, 1);
	mdelay(2);
	r2 = ag_drv_ubus_slv_profiling_status_get(&on, &cyc_after);
	pr_info("xrdp_m3: earlytrace manual_stop cfg_set(1,1,1,1) rc=%d status rc=%d on=%u cycles=%u\n",
		r, r2, (unsigned)on, cyc_after);
	if (on) {
		r3 = ag_drv_ubus_slv_profiling_cfg_set(0, 1, 1, 1);
		mdelay(2);
		r4 = ag_drv_ubus_slv_profiling_status_get(&on, &cyc_after);
		pr_info("xrdp_m3: earlytrace stop retry cfg_set(0,1,1,1) rc=%d status rc=%d on=%u cycles=%u\n",
			r3, r4, (unsigned)on, cyc_after);
	}
	if (on) {
		r3 = ag_drv_ubus_slv_profiling_cfg_set(0, 0, 0, 0);
		mdelay(2);
		r4 = ag_drv_ubus_slv_profiling_status_get(&on, &cyc_after);
		pr_info("xrdp_m3: earlytrace stop retry cfg_set(0,0,0,0) rc=%d status rc=%d on=%u cycles=%u\n",
			r3, r4, (unsigned)on, cyc_after);
	}
	memset(&res, 0, sizeof(res));
	r = xrdp_rnr_profiling_get_result(&res);
	r2 = ag_drv_ubus_slv_profiling_status_get(&on, &cyc_after);
	r3 = ag_drv_ubus_slv_profiling_counter_get(&counter);
	pr_info("xrdp_m3: earlytrace result(post-stop) rc=%d profiling_on=%u total_cnt=%u idle0..7=%u/%u/%u/%u/%u/%u/%u/%u | status rc=%d on=%u cycles=%u | counter rc=%d=%u\n",
		r, (unsigned)res.profiling_on, res.total_cnt,
		res.idle_cnts[0], res.idle_cnts[1], res.idle_cnts[2],
		res.idle_cnts[3], res.idle_cnts[4], res.idle_cnts[5],
		res.idle_cnts[6], res.idle_cnts[7], r2, (unsigned)on,
		cyc_after, r3, counter);
	for (i = 8; i < 16; i++)
		pr_info("xrdp_m3: earlytrace idle_counts[%u]=%u\n",
			i, res.idle_cnts[i]);

	/* Fully disable profiling and quad0 trace cores. */
	r = ag_drv_ubus_slv_profiling_cfg_set(0, 0, 0, 0);
	memset(&qcfg, 0, sizeof(qcfg));
	r2 = ag_drv_rnr_quad_general_config_profiling_config_get(0, &qcfg);
	qcfg.enable_trace_core_0 = 0;
	qcfg.enable_trace_core_1 = 0;
	qcfg.enable_trace_core_2 = 0;
	qcfg.enable_trace_core_3 = 0;
	r3 = ag_drv_rnr_quad_general_config_profiling_config_set(0, &qcfg);
	mdelay(2);
	pr_info("xrdp_m3: earlytrace cleanup cfg_set(0,0,0,0) rc=%d quad0 get rc=%d disable rc=%d\n",
		r, r2, r3);

	pr_info("xrdp_m3: earlytrace dump semantics: trace_mode=%u wrap=%u dis_wakeup_log=%u (all-task dump scans all 128 slots; FF/zero/sentinel counted, never stops at first hole)\n",
		(unsigned)rb.trace_mode, (unsigned)rb.trace_wraparound,
		(unsigned)rb.trace_disable_wakeup_log);
	xrdp_m3_rnr_trace_dump();
	xrdp_m3_rnr_trace_baseline("early-post");
	xrdp_m3_diag_copy_state("early-dump", false);
	xrdp_m3_early_active = false;
	pr_info("xrdp_m3: earlytrace dump done; armed=false (profiling stopped; no restart)\n");
	return 0;
}

/* p134: abort early trace during module unload without dumping. */
static void xrdp_m3_early_trace_abort(void)
{
	rnr_quad_general_config_profiling_config qcfg;
	int r, r2, r3;

	mutex_lock(&xrdp_m3_early_lock);
	if (!xrdp_m3_early_active) {
		mutex_unlock(&xrdp_m3_early_lock);
		return;
	}
	pr_info("xrdp_m3: earlytrace abort on unload: stopping profiling\n");
	r = ag_drv_ubus_slv_profiling_cfg_set(1, 1, 1, 1);
	mdelay(2);
	r2 = ag_drv_ubus_slv_profiling_cfg_set(0, 0, 0, 0);
	memset(&qcfg, 0, sizeof(qcfg));
	(void)ag_drv_rnr_quad_general_config_profiling_config_get(0, &qcfg);
	qcfg.enable_trace_core_0 = 0;
	qcfg.enable_trace_core_1 = 0;
	qcfg.enable_trace_core_2 = 0;
	qcfg.enable_trace_core_3 = 0;
	r3 = ag_drv_rnr_quad_general_config_profiling_config_set(0, &qcfg);
	xrdp_m3_early_active = false;
	mutex_unlock(&xrdp_m3_early_lock);
	pr_info("xrdp_m3: earlytrace abort done rc=%d/%d/%d\n", r, r2, r3);
}

void xrdp_m3_post_enable_hook(int rc);
void xrdp_m3_post_enable_hook(int rc)
{
	if (!early_trace)
		return;
	if (xrdp_m3_early_active) {
		pr_info("xrdp_m3: post-enable hook: early trace already active; skip duplicate call (rdp_block_enable rc=%d)\n",
			rc);
		return;
	}
	pr_info("xrdp_m3: post-enable hook entered (rdp_block_enable rc=%d)\n", rc);
	if (rc) {
		pr_err("xrdp_m3: earlytrace skipped: rdp_block_enable failed rc=%d\n",
			rc);
		return;
	}
	(void)xrdp_m3_early_trace_start();
}

static const char *xrdp_m3_various_name(uint32_t id)
{
	switch (id) {
	case 0: return "TM_PD_NOT_VALID_ID";
	case 1: return "TM_ACTION_NOT_VALID_ID";
	case 2: return "EPON_TM_PD_NOT_VALID_ID";
	case 3: return "G9991_TM_PD_NOT_VALID_ID";
	case 4: return "PROCESSING_ACTION_NOT_VALID_ID";
	case 5: return "CPU_RECYCLE_RING_CONGESTION";
	case 6: return "CPU_RX_FEED_RING_CONGESTION";
	case 7: return "CPU_RX_PSRAM_DROP";
	case 8: return "IPTV_HASH_LKP_MISS_DROP";
	case 9: return "IPTV_SIP_VID_LKP_MISS_DROP";
	case 10: return "IPTV_INVALID_CTX_ENTRY_DROP";
	case 11: return "IPTV_FPM_ALLOC_NACK_DROP";
	case 12: return "IPTV_FIRST_REPL_DISP_ALLOC_NACK_DROP";
	case 13: return "IPTV_EXCEPTION_DROP";
	case 14: return "IPTV_OTHER_REPL_DISP_ALLOC_NACK_DROP";
	case 15: return "CPU_TX_COPY_NO_FPM";
	case 16: return "CPU_TX_COPY_NO_SBPM";
	case 17: return "CPU_RX_TC_TO_RXQ_MAP_DROP";
	case 18: return "CPU_RX_VPORT_TO_CPU_OBJ_MAP_DROP";
	case 19: return "ETHERNET_FLOW_DROP_ACTION";
	case 20: return "SBPM_ALLOC_EXCEPTION_DROP";
	case 21: return "DROP_CONNECTION_ACTION_DROP_ID";
	case 22: return "DROP_RESOURCE_CONGESTION_INGRESS";
	case 23: return "DROP_RESOURCE_CONGESTION_EGRESS";
	case 24: return "INGRESS_FILTER_DROP_FIRST_DS";
	case 48: return "INGRESS_FILTER_DROP_FIRST_US";
	case 71: return "INGRESS_FILTER_DROP_LAST";
	case 72: return "CPU_RX_METER_DROP";
	case 73: return "INGRESS_ISOLATION_DROP";
	case 74: return "EGRESS_ISOLATION_DROP";
	case 75: return "DA_LKP_MISS_DROP";
	case 76: return "SA_LKP_MISS_DROP";
	case 77: return "BRIDGE_FW_ELIGABILITY_DROP";
	case 78: return "DA_LKP_MATCH_DROP";
	case 79: return "SA_LKP_MATCH_DROP";
	case 80: return "DROP_DISABLED_QUEUE";
	case 81: return "DROP_DISABLED_TX_FLOW";
	case 82: return "CPU_FEED_RING_DISP_CONGESTION";
	case 83: return "SBPM_LIB_DISP_CONG";
	case 84: return "BRIDGE_FLOODING";
	case 85: return "DIS_PROTO_DS_IPV4";
	case 86: return "DIS_PROTO_DS_IPV6";
	case 87: return "DIS_PROTO_DS_PPPOE";
	case 88: return "DIS_PROTO_DS_NON_IP";
	case 89: return "DIS_PROTO_US_IPV4";
	case 90: return "DIS_PROTO_US_IPV6";
	case 91: return "DIS_PROTO_US_PPPOE";
	case 92: return "DIS_PROTO_US_NON_IP";
	case 93: return "G9991_SOF_AFTER_SOF";
	case 94: return "G9991_MOF_EOF_WITHOUT_SOF";
	case 95: return "G9991_REASSEMBLY_ERROR";
	default:
		if (id >= 24 && id <= 47)
			return "INGRESS_FILTER_DROP_DS";
		if (id >= 49 && id <= 70)
			return "INGRESS_FILTER_DROP_US";
		return "UNKNOWN";
	}
}

/*
 * Live stage3-period diagnostics (task-15).  Read-only; called from the
 * delayed_work timer (diag_ms) or the writable diag_dump parameter.  All
 * lines carry the "xrdp_m3: live[<tag>]" prefix for easy grep.  No hardware
 * state is modified and nothing is cleared; CNPL/various counters are only
 * meaningful in the same module load as data_path_init (stage3).
 */
static void xrdp_m3_live_dump(const char *tag)
{
	unsigned int i, core;
	int ds_start, ds_end;
	static const u16 qs[] = { 160, 256, 257, 258, 267, 268 };
	static const u8 rnr_groups[] = { 0, 3, 4, 5 };

	mutex_lock(&xrdp_m3_live_lock);
	pr_info("xrdp_m3: live[%s] stage=%d remapped=%d irqs=%d rx_pkts=%d rx_err=%d printed=%u\n",
		tag, stage, ctx.remapped, atomic_read(&m3_irq_count),
		atomic_read(&m3_rx_packets), atomic_read(&m3_rx_errors),
		m3_printed);
	if (!ctx.remapped) {
		pr_warn("xrdp_m3: live[%s] skipped hardware reads: RU blocks not remapped (stage=%d)\n",
			tag, stage);
		mutex_unlock(&xrdp_m3_live_lock);
		return;
	}

	/* a) CPU ring host read/write indices (data ring0 and feed ring16). */
	core = get_runner_idx(cpu_rx_runner_image);
	if (core < GROUPED_EN_SEGMENTS_NUM && rdp_runner_core_addr[core]) {
		uint32_t dr = 0, dw = 0, fr = 0, fw = 0;
		int r1, r2, r3, r4;

		r1 = rdd_cpu_get_read_idx(M3_DATA_RING, CPU_IF_RDD_DATA, &dr);
		r2 = rdd_cpu_get_write_idx(M3_DATA_RING, CPU_IF_RDD_DATA, &dw);
		r3 = rdd_cpu_get_read_idx(M3_FEED_RING, CPU_IF_RDD_FEED, &fr);
		r4 = rdd_cpu_get_write_idx(M3_FEED_RING, CPU_IF_RDD_FEED, &fw);
		pr_info("xrdp_m3: live[%s] ring cpu_rx_core=%u data%u ridx=%u widx=%u feed%u ridx=%u widx=%u feed_entries=%u feed_base=%#llx feed_rw=%#llx rc=%d/%d/%d/%d\n",
			tag, core, (unsigned)M3_DATA_RING, dr, dw,
			(unsigned)M3_FEED_RING, fr, fw, g_feed_entries,
			(unsigned long long)g_feed_base,
			(unsigned long long)g_feed_rw, r1, r2, r3, r4);
	} else {
		pr_warn("xrdp_m3: live[%s] ring skipped: cpu_rx core=%u core_va=%#lx\n",
			tag, core,
			core < GROUPED_EN_SEGMENTS_NUM ?
				(unsigned long)rdp_runner_core_addr[core] : 0UL);
	}
	pr_info("xrdp_m3: live[%s] feed chosen_entries=%u base=%#llx rw=%#llx\n",
		tag, g_feed_entries, (unsigned long long)g_feed_base,
		(unsigned long long)g_feed_rw);
	xrdp_m3_diag_feed_ring();
	xrdp_m3_diag_rnr_core1_mem();
	if (g_rec17_created || g_rec18_created || recycle_rings)
		xrdp_m3_diag_rec_rings();
	else
		pr_info("xrdp_m3: live[%s] recycle rings not created (recycle_rings=%d freed17=%d freed18=%d)\n",
			tag, recycle_rings, atomic_read(&g_rec17_freed),
			atomic_read(&g_rec18_freed));

	/* b) QM TOTAL_VALID_COUNTER: queue*2 = packets, queue*2+1 = bytes. */
	ds_start = drv_qm_get_ds_start();
	ds_end = drv_qm_get_ds_end();
	pr_info("xrdp_m3: live[%s] qm ds_start=%d ds_end=%d\n",
		tag, ds_start, ds_end);
	for (i = 0; i < ARRAY_SIZE(qs); i++) {
		uint32_t pkts = 0, bytes = 0;
		bdmf_boolean ne = 0;
		int rc1, rc2, rc3;

		rc1 = ag_drv_qm_total_valid_cnt_get(qs[i] * 2, &pkts);
		rc2 = ag_drv_qm_total_valid_cnt_get(qs[i] * 2 + 1, &bytes);
		rc3 = ag_drv_qm_is_queue_not_empty_get(qs[i], &ne);
		pr_info("xrdp_m3: live[%s] qm q=%u tot_pkts=%u tot_bytes=%u not_empty=%u rc=%d/%d/%d\n",
			tag, qs[i], pkts, bytes, (unsigned)ne, rc1, rc2, rc3);
	}
	{
		qm_q_context qcfg;
		int rc;

		memset(&qcfg, 0, sizeof(qcfg));
		rc = drv_qm_queue_get_config(QM_QUEUE_CPU_RX, &qcfg);
		pr_info("xrdp_m3: live[%s] qm cfg256 rc=%d wred=%u copy_ddr=%u ddr_copy_dis=%u agg_dis=%u fpm_ug=%u excl=%u res=%u\n",
			tag, rc, (unsigned)qcfg.wred_profile,
			(unsigned)qcfg.copy_to_ddr,
			(unsigned)qcfg.ddr_copy_disable,
			(unsigned)qcfg.aggregation_disable,
			(unsigned)qcfg.fpm_ug,
			(unsigned)qcfg.exclusive_priority,
			(unsigned)qcfg.res_profile);
	}
	{
		u32 pushed = 0, popped = 0, tokens = 0, head = 0, tail = 0;
		bdmf_error_t rp, rq, rt, rh, rtl;

		rp = ag_drv_dqm_num_pushed_get(&pushed);
		rq = ag_drv_dqm_num_popped_get(&popped);
		rt = ag_drv_dqm_tokens_used_get(&tokens);
		rh = ag_drv_dqm_head_ptr_get(268, &head);
		rtl = ag_drv_dqm_tail_ptr_get(268, &tail);
		pr_info("xrdp_m3: live[%s] dqm pushed=%u popped=%u queued=%u tokens=%u rc=%d/%d/%d q268 head=%#x tail=%#x rc=%d/%d\n",
			tag, pushed, popped, pushed - popped, tokens,
			(int)rp, (int)rq, (int)rt, head, tail, (int)rh, (int)rtl);
	}

	/* c) QM RNR group cfg 0/3/4/5. */
	for (i = 0; i < ARRAY_SIZE(rnr_groups); i++) {
		qm_rnr_group_cfg g;
		int rc;

		memset(&g, 0, sizeof(g));
		rc = ag_drv_qm_rnr_group_cfg_get(rnr_groups[i], &g);
		pr_info("xrdp_m3: live[%s] rnr_grp[%u] rc=%d start=%u end=%u pd_base=%#x pd_sz=%u(%u ent) upd_base=%#x upd_sz=%u(%u ent) bb=%u task=%u en=%u\n",
			tag, rnr_groups[i], rc, g.start_queue, g.end_queue,
			g.pd_fifo_base, g.pd_fifo_size,
			2u << (g.pd_fifo_size & 0x3),
			g.upd_fifo_base, g.upd_fifo_size,
			8u << (g.upd_fifo_size & 0x7),
			g.rnr_bb_id, g.rnr_task, (unsigned)g.rnr_enable);
	}

	/* d) dispatcher global/tsk/rg + VIQ0/VIQ4. */
	{
		bdmf_boolean disp_en = 0, rdy = 0, dest0 = 0, dest4 = 0;
		uint32_t vq_en = 0;
		uint8_t rg0 = 0, rg1 = 0, rg2 = 0, rg3 = 0;
		uint8_t rg4 = 0, rg5 = 0, rg6 = 0, rg7 = 0;
		uint8_t bb0 = 0, bb4 = 0;
		uint16_t credit0 = 0, credit1 = 0, credit4 = 0, trgt0 = 0, trgt4 = 0;
		bdmf_boolean lb_mode = 0;
		uint8_t sp_thrshld = 0;
		uint16_t ft[16];
		int ft_rc[8];
		dsptchr_load_balancing_tsk_to_rg_mapping maps[32];
		int map_rc[32];
		dsptchr_debug_glbl_tsk_cnt_0_7 tc07;
		dsptchr_debug_glbl_tsk_cnt_8_15 tc815;
		int r1, r2, r3, r4, r5, r6, r7, r8, r9, r10, r11, r12, r13, rlb;
		int k;

		memset(&tc07, 0, sizeof(tc07));
		memset(&tc815, 0, sizeof(tc815));
		memset(ft, 0, sizeof(ft));
		memset(ft_rc, 0, sizeof(ft_rc));
		memset(maps, 0, sizeof(maps));
		memset(map_rc, 0, sizeof(map_rc));
		r1 = ag_drv_dsptchr_reorder_cfg_dsptchr_reordr_cfg_get(&disp_en, &rdy);
		r2 = ag_drv_dsptchr_reorder_cfg_vq_en_get(&vq_en);
		r3 = ag_drv_dsptchr_debug_glbl_tsk_cnt_0_7_get(&tc07);
		r4 = ag_drv_dsptchr_debug_glbl_tsk_cnt_8_15_get(&tc815);
		r5 = ag_drv_dsptchr_load_balancing_rg_avlabl_tsk_0_3_get(&rg0, &rg1,
									 &rg2, &rg3);
		r6 = ag_drv_dsptchr_load_balancing_rg_avlabl_tsk_4_7_get(&rg4, &rg5,
									 &rg6, &rg7);
		r7 = ag_drv_dsptchr_queue_mapping_q_dest_get(0, &dest0);
		r8 = ag_drv_dsptchr_queue_mapping_q_dest_get(4, &dest4);
		r9 = ag_drv_dsptchr_queue_mapping_crdt_cfg_get(0, &bb0, &trgt0);
		r10 = ag_drv_dsptchr_queue_mapping_crdt_cfg_get(4, &bb4, &trgt4);
		r11 = ag_drv_dsptchr_credit_cnt_get(0, &credit0);
		r12 = ag_drv_dsptchr_credit_cnt_get(4, &credit4);
		r13 = ag_drv_dsptchr_credit_cnt_get(1, &credit1);
		rlb = ag_drv_dsptchr_load_balancing_lb_cfg_get(&lb_mode,
							       &sp_thrshld);
		ft_rc[0] = ag_drv_dsptchr_load_balancing_free_task_0_1_get(&ft[0], &ft[1]);
		ft_rc[1] = ag_drv_dsptchr_load_balancing_free_task_2_3_get(&ft[2], &ft[3]);
		ft_rc[2] = ag_drv_dsptchr_load_balancing_free_task_4_5_get(&ft[4], &ft[5]);
		ft_rc[3] = ag_drv_dsptchr_load_balancing_free_task_6_7_get(&ft[6], &ft[7]);
		ft_rc[4] = ag_drv_dsptchr_load_balancing_free_task_8_9_get(&ft[8], &ft[9]);
		ft_rc[5] = ag_drv_dsptchr_load_balancing_free_task_10_11_get(&ft[10], &ft[11]);
		ft_rc[6] = ag_drv_dsptchr_load_balancing_free_task_12_13_get(&ft[12], &ft[13]);
		ft_rc[7] = ag_drv_dsptchr_load_balancing_free_task_14_15_get(&ft[14], &ft[15]);
		for (k = 0; k < 32; k++) {
			map_rc[k] = ag_drv_dsptchr_load_balancing_tsk_to_rg_mapping_get(
				(uint8_t)k, &maps[k]);
			if (map_rc[k])
				memset(&maps[k], 0, sizeof(maps[k]));
		}
		pr_info("xrdp_m3: live[%s] dis gbl rc=%d/%d disp_en=%u rdy=%u vq_en=%#010x\n",
			tag, r1, r2, (unsigned)disp_en, (unsigned)rdy, vq_en);
		pr_info("xrdp_m3: live[%s] dis tsk rc=%d/%d rnr0..7=%u %u %u %u %u %u %u %u rnr8..15=%u %u %u %u %u %u %u %u\n",
			tag, r3, r4, tc07.tsk_cnt_rnr_0, tc07.tsk_cnt_rnr_1,
			tc07.tsk_cnt_rnr_2, tc07.tsk_cnt_rnr_3,
			tc07.tsk_cnt_rnr_4, tc07.tsk_cnt_rnr_5,
			tc07.tsk_cnt_rnr_6, tc07.tsk_cnt_rnr_7,
			tc815.tsk_cnt_rnr_8, tc815.tsk_cnt_rnr_9,
			tc815.tsk_cnt_rnr_10, tc815.tsk_cnt_rnr_11,
			tc815.tsk_cnt_rnr_12, tc815.tsk_cnt_rnr_13,
			tc815.tsk_cnt_rnr_14, tc815.tsk_cnt_rnr_15);
		pr_info("xrdp_m3: live[%s] dis rg rc=%d/%d rg0..7=%u %u %u %u %u %u %u %u\n",
			tag, r5, r6, rg0, rg1, rg2, rg3, rg4, rg5, rg6, rg7);
		pr_info("xrdp_m3: live[%s] dis lb_cfg rc=%d lb_mode=%u sp_thrshld=%u\n",
			tag, rlb, (unsigned)lb_mode, sp_thrshld);
		pr_info("xrdp_m3: live[%s] disp free_task rnr0..15=0x%04x 0x%04x 0x%04x 0x%04x 0x%04x 0x%04x 0x%04x 0x%04x 0x%04x 0x%04x 0x%04x 0x%04x 0x%04x 0x%04x 0x%04x 0x%04x rc=%d,%d,%d,%d,%d,%d,%d,%d\n",
			tag, ft[0], ft[1], ft[2], ft[3], ft[4], ft[5], ft[6], ft[7],
			ft[8], ft[9], ft[10], ft[11], ft[12], ft[13], ft[14], ft[15],
			ft_rc[0], ft_rc[1], ft_rc[2], ft_rc[3], ft_rc[4], ft_rc[5],
			ft_rc[6], ft_rc[7]);
		for (k = 0; k < 32; k++) {
			dsptchr_load_balancing_tsk_to_rg_mapping *m = &maps[k];
			u32 raw = ((u32)m->tsk0 & 7u) |
				  (((u32)m->tsk1 & 7u) << 3) |
				  (((u32)m->tsk2 & 7u) << 6) |
				  (((u32)m->tsk3 & 7u) << 9) |
				  (((u32)m->tsk4 & 7u) << 12) |
				  (((u32)m->tsk5 & 7u) << 15) |
				  (((u32)m->tsk6 & 7u) << 18) |
				  (((u32)m->tsk7 & 7u) << 21);

			pr_info("xrdp_m3: live[%s] dis tsk_to_rg[%02d] rc=%d raw=0x%06x tsk0..7=%u %u %u %u %u %u %u %u\n",
				tag, k, map_rc[k], raw, m->tsk0, m->tsk1,
				m->tsk2, m->tsk3, m->tsk4, m->tsk5, m->tsk6, m->tsk7);
		}
		pr_info("xrdp_m3: live[%s] dis viq0 dest=%u bb=%u trgt=%#x crd=%u rc=%d/%d/%d viq1 crd=%u rc=%d viq4 dest=%u bb=%u trgt=%#x crd=%u rc=%d/%d/%d\n",
			tag, (unsigned)dest0, bb0, trgt0, credit0, r7, r9, r11,
			credit1, r13, (unsigned)dest4, bb4, trgt4, credit4, r8, r10, r12);
	}
	xrdp_m3_diag_credit_compare(tag);

	/* e) RNR core0..4 raw registers; second PC/idle sample after 100us. */
	if (RNR_REGS_BLOCK.addr && RNR_REGS_BLOCK.addr_count) {
		unsigned int ncores = RNR_REGS_BLOCK.addr_count;

		if (ncores > 5)
			ncores = 5;
		for (i = 0; i < ncores; i++) {
			void __iomem *p = (void __iomem *)rnr_regs_virt(i);
			u32 gctl = readl(p + RNR_REG_GLOBAL_CTRL);
			u32 wake = readl(p + RNR_REG_CPU_WAKEUP);
			u32 ictl = readl(p + RNR_REG_INT_CTRL);
			u32 imsk = readl(p + RNR_REG_INT_MASK);
			u32 gcfg = readl(p + RNR_REG_GEN_CFG);
			u32 pc1 = readl(p + RNR_REG_PC_STS);
			u32 idle1 = readl(p + RNR_REG_IDLE_CNT1);
			u32 pc2, idle2;

			udelay(100);
			pc2 = readl(p + RNR_REG_PC_STS);
			idle2 = readl(p + RNR_REG_IDLE_CNT1);
			pr_info("xrdp_m3: live[%s] rnr[%u] gctl=%#010x wake=%#010x int_ctrl=%#010x int_mask=%#010x gen_cfg=%#010x pc=%#010x->%#010x chg=%u idle=%u->%u\n",
				tag, i, gctl, wake, ictl, imsk, gcfg,
				pc1, pc2, pc1 != pc2, idle1, idle2);
			if (i == 1)
				pr_info("xrdp_m3: live[%s] rnr1 wake raw=%#010x thread_num=%u bit13=%u bit14=%u (CPU_WAKEUP field is 4-bit thread_num, not a bitmap)\n",
					tag, wake, wake & 0xf, (wake >> 13) & 1,
					(wake >> 14) & 1);
		}
	} else {
		pr_warn("xrdp_m3: live[%s] rnr skipped: RNR_REGS_BLOCK unmapped\n",
			tag);
	}

	/* f) various counters 0..95 (COUNTER_LAST_NON_DHD), non-zero only. */
	{
		uint32_t id;
		int first_err = 0, first_err_id = -1;
		unsigned int nonzero = 0;

		for (id = 0; id <= 95; id++) {
			uint16_t v = 0;
			int rc = drv_cntr_varios_counter_get(id, &v);

			if (rc) {
				if (!first_err) {
					first_err = rc;
					first_err_id = (int)id;
				}
				continue;
			}
			if (v) {
				nonzero++;
				pr_info("xrdp_m3: live[%s] various[%u]=%u (%s)\n",
					tag, id, (unsigned)v,
					xrdp_m3_various_name(id));
			}
		}
		if (!nonzero)
			pr_info("xrdp_m3: live[%s] various all zero\n", tag);
		if (first_err)
			pr_warn("xrdp_m3: live[%s] various first_err id=%d rc=%d nonzero=%u\n",
				tag, first_err_id, first_err, nonzero);
	}
	xrdp_m3_diag_tx_qos(tag);
	xrdp_m3_sfp_dp_diag(tag);
	mutex_unlock(&xrdp_m3_live_lock);
}

static int xrdp_m3_diag_dump_set(const char *val, const struct kernel_param *kp)
{
	int v = 0;
	int rc = kstrtoint(val, 0, &v);

	(void)kp;
	if (rc)
		return rc;
	diag_dump = v;
	if (v) {
		xrdp_m3_live_dump("diag_dump");
		xrdp_m3_p138_dump("diag_dump");
		diag_dump = 0;
	}
	return 0;
}

static int xrdp_m3_diag_dump_get(char *buf, const struct kernel_param *kp)
{
	(void)kp;
	return scnprintf(buf, PAGE_SIZE, "0\n");
}

static const struct kernel_param_ops xrdp_m3_diag_dump_ops = {
	.set = xrdp_m3_diag_dump_set,
	.get = xrdp_m3_diag_dump_get,
};
module_param_cb(diag_dump, &xrdp_m3_diag_dump_ops, &diag_dump, 0644);
MODULE_PARM_DESC(diag_dump, "Write any non-zero value to print one live XRDP counter dump immediately (0644; read returns 0)");

/* p138: independent triggered read-only stuck-state dump (QUAD/RNR/PSRAM/feed/ring). */
static int p138_dump;

static int xrdp_m3_p138_dump_set(const char *val, const struct kernel_param *kp)
{
	int v = 0;
	int rc = kstrtoint(val, 0, &v);

	(void)kp;
	if (rc)
		return rc;
	if (!v)
		return 0;
	if (!ctx.remapped) {
		pr_warn("xrdp-m3: p138_dump ignored: XRDP blocks not remapped (stage=0/1?)\n");
		return -ENODEV;
	}
	pr_info("xrdp-m3: p138_dump sysfs trigger value=%d (read-only synchronous dump)\n",
		v);
	xrdp_m3_p138_dump("p138_dump");
	p138_dump = 0;
	return 0;
}

static int xrdp_m3_p138_dump_get(char *buf, const struct kernel_param *kp)
{
	(void)kp;
	return scnprintf(buf, PAGE_SIZE, "0\n");
}

static const struct kernel_param_ops xrdp_m3_p138_dump_ops = {
	.set = xrdp_m3_p138_dump_set,
	.get = xrdp_m3_p138_dump_get,
};
module_param_cb(p138_dump, &xrdp_m3_p138_dump_ops, &p138_dump, 0644);
MODULE_PARM_DESC(p138_dump, "Write 1 to print a read-only p138 stuck-state dump (RNR_QUAD0/RNR core1 regs/PSRAM phys/feed16/ring0) immediately (0644; read returns 0)");

/* p139: independent triggered read-only UBUS/RQ/RNR_QUAD decode dump. */
static int p139_dump;

static int xrdp_m3_p139_dump_set(const char *val, const struct kernel_param *kp)
{
	int v = 0;
	int rc = kstrtoint(val, 0, &v);

	(void)kp;
	if (rc)
		return rc;
	if (!v)
		return 0;
	if (!ctx.remapped) {
		pr_warn("xrdp-m3: p139_dump ignored: XRDP blocks not remapped (stage=0/1?)\n");
		return -ENODEV;
	}
	pr_info("xrdp-m3: p139_dump sysfs trigger value=%d (read-only synchronous dump)\n",
		v);
	mutex_lock(&xrdp_m3_live_lock);
	pr_info("xrdp-m3: P139 ===== p139-dump start tag=p139_dump =====\n");
	xrdp_m3_p139_state_summary("p139_dump");
	xrdp_m3_p139_rq_dump("p139_dump");
	xrdp_m3_p139_ubus_tables("p139_dump");
	xrdp_m3_p139_quad_status("p139_dump");
	pr_info("xrdp-m3: P139 ===== p139-dump done tag=p139_dump =====\n");
	mutex_unlock(&xrdp_m3_live_lock);
	p139_dump = 0;
	return 0;
}

static int xrdp_m3_p139_dump_get(char *buf, const struct kernel_param *kp)
{
	(void)kp;
	return scnprintf(buf, PAGE_SIZE, "0\n");
}

static const struct kernel_param_ops xrdp_m3_p139_dump_ops = {
	.set = xrdp_m3_p139_dump_set,
	.get = xrdp_m3_p139_dump_get,
};
module_param_cb(p139_dump, &xrdp_m3_p139_dump_ops, &p139_dump, 0644);
MODULE_PARM_DESC(p139_dump, "Write 1 to print a read-only p139 dump (RQ0..3 UBUS tokens/windows, RNR_QUAD0 0xa00/0xa40 decode tables, QUAD0 debug FIFO status, q268/RNR1 state) immediately (0644; read returns 0)");

static int rnr_trace_run;

static int xrdp_m3_rnr_trace_run_set(const char *val, const struct kernel_param *kp)
{
	int v = 0, rc;
	int saved_mode;
	unsigned int saved_task;

	(void)kp;
	rc = kstrtoint(val, 0, &v);
	if (rc)
		return rc;
	if (!v)
		return 0;
	if (v != 1 && v != 13 && v != 14) {
		pr_warn("xrdp_m3: rnr_trace_run invalid value=%d (allowed 1=use configured mode/task, 13=single task13, 14=single task14)\n",
			v);
		return -EINVAL;
	}
	if (stage != 3 && stage != 4) {
		pr_warn("xrdp_m3: rnr_trace_run only valid at stage=3/4 (stage=%d)\n",
			stage);
		return -EINVAL;
	}
	if (!rnr_trace_ms) {
		pr_warn("xrdp_m3: rnr_trace_run ignored: rnr_trace_ms=0 (reload with rnr_trace_ms>0 rnr_trace_mode=1 rnr_trace_task=13 rnr_trace_wakeup_log=1)\n");
		return -EINVAL;
	}
	if (!ctx.remapped) {
		pr_warn("xrdp_m3: rnr_trace_run skipped: RNR blocks not remapped\n");
		return -ENODEV;
	}
	saved_mode = rnr_trace_mode;
	saved_task = rnr_trace_task;
	mutex_lock(&xrdp_m3_rnr_trace_lock);
	rnr_trace_run = v;
	if (v == 13 || v == 14) {
		rnr_trace_mode = 1;
		rnr_trace_task = v;
	}
	pr_info("xrdp_m3: rnr_trace_run sysfs trigger stage=%d trigger=%d ms=%u effective_mode=%u task=%u wakeup_log=%u wrap=%u (13/14 force single task)\n",
		stage, v, rnr_trace_ms, rnr_trace_mode, rnr_trace_task,
		rnr_trace_wakeup_log, rnr_trace_wrap);
	rc = xrdp_m3_rnr_trace_run();
	rnr_trace_mode = saved_mode;
	rnr_trace_task = saved_task;
	rnr_trace_run = 0;
	mutex_unlock(&xrdp_m3_rnr_trace_lock);
	if (rc)
		pr_warn("xrdp_m3: rnr_trace_run completed with rc=%d\n", rc);
	return rc;
}

static int xrdp_m3_rnr_trace_run_get(char *buf, const struct kernel_param *kp)
{
	(void)kp;
	return scnprintf(buf, PAGE_SIZE, "0\n");
}

static const struct kernel_param_ops xrdp_m3_rnr_trace_run_ops = {
	.set = xrdp_m3_rnr_trace_run_set,
	.get = xrdp_m3_rnr_trace_run_get,
};
module_param_cb(rnr_trace_run, &xrdp_m3_rnr_trace_run_ops, &rnr_trace_run, 0644);
MODULE_PARM_DESC(rnr_trace_run, "Write 1=configured, 13=force task13, 14=force task14 to run one RNR core1 profiling trace at stage=3/4 when rnr_trace_ms>0 (0644; read returns 0)");

/* p134: stop/dump the early trace armed after rdp_block_enable (write 1; synchronous). */
static int rnr_trace_early_dump;

static int xrdp_m3_rnr_trace_early_dump_set(const char *val,
					      const struct kernel_param *kp)
{
	int v = 0, rc;

	(void)kp;
	rc = kstrtoint(val, 0, &v);
	if (rc)
		return rc;
	if (!v)
		return 0;
	if (!xrdp_m3_early_active) {
		pr_warn("xrdp_m3: rnr_trace_early_dump ignored: early trace not active (early_trace=0 or already dumped)\n");
		return 0;
	}
	mutex_lock(&xrdp_m3_early_lock);
	if (!xrdp_m3_early_active) {
		mutex_unlock(&xrdp_m3_early_lock);
		pr_warn("xrdp_m3: rnr_trace_early_dump raced: early trace already stopped\n");
		return 0;
	}
	pr_info("xrdp_m3: rnr_trace_early_dump sysfs trigger value=%d (synchronous: dump prints before this write returns)\n",
		v);
	rc = xrdp_m3_early_trace_dump_locked();
	rnr_trace_early_dump = 0;
	mutex_unlock(&xrdp_m3_early_lock);
	if (rc)
		pr_warn("xrdp_m3: rnr_trace_early_dump completed rc=%d\n", rc);
	return rc;
}

static int xrdp_m3_rnr_trace_early_dump_get(char *buf,
					     const struct kernel_param *kp)
{
	(void)kp;
	return scnprintf(buf, PAGE_SIZE, "%d\n",
			 xrdp_m3_early_active ? 1 : 0);
}

static const struct kernel_param_ops xrdp_m3_rnr_trace_early_dump_ops = {
	.set = xrdp_m3_rnr_trace_early_dump_set,
	.get = xrdp_m3_rnr_trace_early_dump_get,
};
module_param_cb(rnr_trace_early_dump, &xrdp_m3_rnr_trace_early_dump_ops,
		&rnr_trace_early_dump, 0644);
MODULE_PARM_DESC(rnr_trace_early_dump, "Write 1 to manually stop and dump the early RNR core1 trace armed after rdp_block_enable (synchronous; read returns 1 if still armed)");

/* task-89: auto traffic-window trace of task13 then task14 (stage3). */
static void xrdp_m3_trace_auto_workfn(struct work_struct *work)
{
	int rc13 = 0, rc14 = 0, saved_mode;
	unsigned int saved_task, saved_wakeup_log;

	(void)work;
	if (xrdp_m3_trace_auto_stop)
		return;
	if (!rnr_trace_ms || !ctx.remapped) {
		pr_warn("xrdp-m3: rnr_trace_auto skipped (ms=%u remapped=%d)\n",
			rnr_trace_ms, ctx.remapped);
		return;
	}
	mutex_lock(&xrdp_m3_rnr_trace_lock);
	saved_mode = rnr_trace_mode;
	saved_task = rnr_trace_task;
	saved_wakeup_log = rnr_trace_wakeup_log;
	rnr_trace_mode = 1;
	/* task-89: auto runs always enable wakeup scheduler events. */
	rnr_trace_wakeup_log = 1;
	if (!xrdp_m3_trace_auto_stop) {
		rnr_trace_task = 13;
		pr_info("xrdp-m3: rnr_trace_auto run task13 ms=%u wakeup_log=%u wrap=%u\n",
			rnr_trace_ms, rnr_trace_wakeup_log, rnr_trace_wrap);
		rc13 = xrdp_m3_rnr_trace_run();
	}
	if (!xrdp_m3_trace_auto_stop) {
		rnr_trace_task = 14;
		pr_info("xrdp-m3: rnr_trace_auto run task14 ms=%u wakeup_log=%u wrap=%u\n",
			rnr_trace_ms, rnr_trace_wakeup_log, rnr_trace_wrap);
		rc14 = xrdp_m3_rnr_trace_run();
	}
	rnr_trace_mode = saved_mode;
	rnr_trace_task = saved_task;
	rnr_trace_wakeup_log = saved_wakeup_log;
	mutex_unlock(&xrdp_m3_rnr_trace_lock);
	pr_info("xrdp-m3: rnr_trace_auto done rc13=%d rc14=%d (restored mode=%d task=%u)\n",
		rc13, rc14, saved_mode, saved_task);
}

static void xrdp_m3_live_workfn(struct work_struct *work)
{
	(void)work;
	if (xrdp_m3_live_stop)
		return;
	xrdp_m3_live_dump("timer");
	if (!xrdp_m3_live_stop && diag_ms > 0)
		schedule_delayed_work(&xrdp_m3_live_dwork,
				      msecs_to_jiffies(diag_ms));
}

static u8 xrdp_m3_ffc_core4_rb(void)
{
	void __iomem *p = ioremap(0x82400000UL + 0x1b68, 0x8);
	u8 v = 0;

	if (p) {
		v = readb(p + 4);
		iounmap(p);
	}
	return v;
}

static void xrdp_m3_apply_ffc(void)
{
	static const unsigned long bases[12] = {
		0x82300000UL, 0x82320000UL, 0x82340000UL, 0x82360000UL,
		0x82400000UL, 0x82420000UL, 0x82440000UL, 0x82460000UL,
		0x82500000UL, 0x82520000UL, 0x82540000UL, 0x82560000UL,
	};
	unsigned int i;
	int grc = 1; /* rdd_full_flow_cache_cfg(1) linked in this module (void API) */

	/* M2/E1: use the GPL writer (RDD_SYSTEM_CONFIGURATION full_flow_cache_mode
	 * at core4..15 +0x1b68 byte4 bit7); fall back to the old direct byte
	 * write only if the GPL helper did not take effect. */
	rdd_full_flow_cache_cfg(1);
	pr_info("xrdp_m3: ffc: rdd_full_flow_cache_cfg(1) called (void; read back below)\n");

	for (i = 0; i < ARRAY_SIZE(bases); i++) {
		void __iomem *p = ioremap(bases[i] + 0x1b68, 0x8);
		u8 old, val, rb;
		int fb = 0;

		if (!p) {
			pr_err("xrdp_m3: ffc ioremap %#lx failed\n", bases[i] + 0x1b68);
			continue;
		}
		old = readb(p + 4);
		val = old | 0x80;
		rb = old;
		if (!(old & 0x80) && grc) {
			writeb(val, p + 4);
			rb = readb(p + 4);
			fb = 1;
		}
		pr_info("xrdp_m3: ffc core%u SYS_CONF@%#lx byte4=%#x rb=%#x full_flow_cache=%u fallback=%d grc=%d\n",
			i + 4, bases[i] + 0x1b68, old, rb,
			(unsigned)((rb >> 7) & 1), fb, grc);
		iounmap(p);
	}
	{
		void __iomem *p = ioremap(0x82400000UL + 0x1b68, 0x8);

		if (p) {
			pr_info("xrdp_m3: ffc core4 detail: byte4=%#x full_flow_cache=%u byte5=%#x force_ic_ip_flow=%u\n",
				readb(p + 4), (unsigned)((readb(p + 4) >> 7) & 1),
				readb(p + 5), (unsigned)(readb(p + 5) != 0));
			iounmap(p);
		}
	}
}

/*
 * p210 M2/E5 H2: stock rdpa_ip_class.c ip_class_post_init calls
 * rdd_3_tupples_ip_flows_enable(1) unconditionally; M8 skipped that
 * initialization.  Write RDD_NAT_CACHE_CFG.three_tuple_enable on every
 * core and read it back for the log/m2_fc (e5_3tup=0 disables).
 */
static void xrdp_m3_apply_3tup(void)
{
	uint32_t rb = 0xffffffff;

	rdd_3_tupples_ip_flows_enable(1);
	RDD_NAT_CACHE_CFG_THREE_TUPLE_ENABLE_READ_G(rb,
						    RDD_NAT_CACHE_CFG_ADDRESS_ARR, 0);
	pr_info("xrdp_m3: 3tup: rdd_3_tupples_ip_flows_enable(1) called e5_3tup=%d; readback three_tuple_enable=%u\n",
		e5_3tup, (unsigned)((rb == 0xffffffff) ? 0 : (rb & 1)));
}

/*
 * p214 M2/E5 P214-A knob: make TX_FLOW[1] valid with qptr=1.
 * fw4 header_update computes TX_FLOW idx = (ctx[442] & 0x1ff), so the
 * p212-b config (to_lan=1, tx_flow=2) selects idx 1, which is invalid
 * (raw 0x40) by default.  Only entry 1 is touched; 0/0x100/0x101/0x102/0x105
 * are preserved.  Manual equivalent (debugfs 0200):
 *   echo "1 1 1" > /sys/kernel/debug/xrdp_m3/txflow_fill
 */
static void xrdp_m3_p214_fill_txf1(void)
{
	uint32_t valid = 0, qptr = 0;

	RDD_TX_FLOW_ENTRY_QOS_TABLE_PTR_WRITE_G(1,
			RDD_TX_FLOW_TABLE_ADDRESS_ARR, 1);
	RDD_TX_FLOW_ENTRY_VALID_WRITE_G(1,
			RDD_TX_FLOW_TABLE_ADDRESS_ARR, 1);
	RDD_TX_FLOW_ENTRY_VALID_READ_G(valid,
			RDD_TX_FLOW_TABLE_ADDRESS_ARR, 1);
	RDD_TX_FLOW_ENTRY_QOS_TABLE_PTR_READ_G(qptr,
			RDD_TX_FLOW_TABLE_ADDRESS_ARR, 1);
	pr_info("xrdp_m3: p214 txflow prefill: e5_fill_txf1=%d idx=1 valid=%u qptr=%u raw=%#x\n",
		e5_fill_txf1, (unsigned)(valid & 1),
		(unsigned)(qptr & 0x7f),
		(unsigned)((qptr & 0x7f) | ((valid & 1) << 7)));
}

/*
 * task-66/lead fix: base is the remapped AG virtual address (RU block window),
 * the same physical registers previously reached via ioremap().  Old physical
 * ioremap and new AG VA are two mappings of the same device (not a DDR alias);
 * using the remapped VA avoids aliasing assumptions and lets us read back.
 */
static void xrdp_m3_cg_rmw(const char *tag, unsigned long base, unsigned long off,
			  u32 mask, u32 val)
{
	void __iomem *p = (void __iomem *)(base + off);
	u32 old, nv;

	if (base < ctx.xrdp_virt) {
		pr_err("xrdp_m3: clkgate %s VA %#lx not in remapped XRDP window (base %#lx); skipping\n",
		       tag, base, ctx.xrdp_virt);
		return;
	}
	old = readl(p);
	nv = (old & ~mask) | (val & mask);
	writel(nv, p);
	pr_info("xrdp_m3: clkgate %s AG-VA@%#lx old=%#x new=%#x rb=%#x\n",
		tag, base + off, old, nv, readl(p));
}

extern int drv_bbh_rx_config_clock_autogate(bdmf_boolean auto_gate, uint8_t timer_val);
extern int drv_rnr_config_clock_autogate(bdmf_boolean auto_gate, uint8_t timer_val);
extern int drv_qm_config_clock_autogate(bdmf_boolean auto_gate, uint8_t timer_val);
extern int drv_dis_reor_config_clock_autogate(bdmf_boolean auto_gate, uint8_t timer_val);

static u32 xrdp_m3_cg_read(const char *tag, unsigned long base, unsigned long off)
{
	if (base < ctx.xrdp_virt) {
		pr_err("xrdp_m3: clkgate %s VA %#lx not in remapped XRDP window\n",
		       tag, base);
		return 0;
	}
	return readl((void __iomem *)(base + off));
}

static void xrdp_m3_apply_clock_gates(void)
{
	static const unsigned long bac_if_phys[] = {
		0x82e40000UL, 0x82e41000UL, 0x82e42000UL, 0x82e43000UL,
		0x82e44000UL,
	};
	unsigned long xb = bcm_io_block_virt_base_get(XRDP_IDX, XRDP_PHYS_BASE);
	unsigned int i, n_bbh;
	u32 old[16];
	int rc = 0;

	/* PON BBH is only remapped when WANBBH is mapped; otherwise leave index 8
	 * (BBH_ID_PON) untouched instead of touching its physical register. */
	n_bbh = ctx.wan_map_ok ? BBH_RX_BLOCK.addr_count : BBH_ID_PON;
	pr_info("xrdp_m3: apply_clock_gates using remapped AG VA (xrdp virt_base=%#lx, PSRAM VA=%#lx, wan_map_ok=%d, bbh=%u)\n",
		xb, (unsigned long)PSRAM_BLOCK.addr[0], ctx.wan_map_ok, n_bbh);
	for (i = 0; i < n_bbh; i++) {
		old[i] = xrdp_m3_cg_read("bbh_rx", BBH_RX_ADDRS[i], 0x78);
	}
	if (ctx.wan_map_ok) {
		rc = drv_bbh_rx_config_clock_autogate(false, 0xc8);
	} else {
		for (i = 0; i < n_bbh; i++) {
			bbh_rx_general_configuration_clk_gate_cntrl ctrl;

			if (ag_drv_bbh_rx_general_configuration_clk_gate_cntrl_get(i, &ctrl))
				continue;
			ctrl.bypass_clk_gate = 1;
			ctrl.keep_alive_en = 0;
			ctrl.timer_val = 0xc8;
			rc = ag_drv_bbh_rx_general_configuration_clk_gate_cntrl_set(i, &ctrl);
		}
	}
	for (i = 0; i < n_bbh; i++) {
		u32 rb = xrdp_m3_cg_read("bbh_rx", BBH_RX_ADDRS[i], 0x78);

		pr_info("xrdp_m3: clkgate bbh_rx[%u] AG-VA@%#lx old=%#x new=%#x rc=%d\n",
			i, BBH_RX_ADDRS[i] + 0x78, old[i], rb, rc);
	}
	for (i = 0; i < n_bbh; i++) {
		/* drv_bbh_tx_config_clock_autogate is under USE_BDMF_SHELL in vendor
		 * source (missing #endif), so use the compiled AG get/set directly. */
		bbh_tx_common_configurations_clk_gate_cntrl ctrl;
		u32 rb;

		old[i] = xrdp_m3_cg_read("bbh_tx", BBH_TX_ADDRS[i], 0xb8);
		rc = ag_drv_bbh_tx_common_configurations_clk_gate_cntrl_get(i, &ctrl);
		if (!rc) {
			ctrl.bypass_clk_gate = 1;
			ctrl.timer_val = 0xc8;
			rc = ag_drv_bbh_tx_common_configurations_clk_gate_cntrl_set(i, &ctrl);
		}
		rb = xrdp_m3_cg_read("bbh_tx", BBH_TX_ADDRS[i], 0xb8);
		pr_info("xrdp_m3: clkgate bbh_tx[%u] AG-VA@%#lx old=%#x new=%#x rc=%d\n",
			i, BBH_TX_ADDRS[i] + 0xb8, old[i], rb, rc);
	}
	for (i = 0; i < ARRAY_SIZE(bac_if_phys); i++)
		xrdp_m3_cg_rmw("bac_if", bac_if_phys[i] + xb, 0x0c, 0x0000ff01, 0x0000c801);
	for (i = 0; i < RNR_QUAD_BLOCK.addr_count; i++) {
		old[i] = xrdp_m3_cg_read("rnr", RNR_QUAD_BLOCK.addr[i], 0x570);
	}
	rc = drv_rnr_config_clock_autogate(false, 0xc8);
	for (i = 0; i < RNR_QUAD_BLOCK.addr_count; i++) {
		u32 rb = xrdp_m3_cg_read("rnr", RNR_QUAD_BLOCK.addr[i], 0x570);

		pr_info("xrdp_m3: clkgate rnr[%u] AG-VA@%#lx old=%#x new=%#x rc=%d\n",
			i, RNR_QUAD_BLOCK.addr[i] + 0x570, old[i], rb, rc);
	}
	{
		u32 o = xrdp_m3_cg_read("qm", QM_BLOCK.addr[0], 0x500);
		u32 rb;

		rc = drv_qm_config_clock_autogate(false, 0xc8);
		rb = xrdp_m3_cg_read("qm", QM_BLOCK.addr[0], 0x500);

		pr_info("xrdp_m3: clkgate qm AG-VA@%#lx old=%#x new=%#x rc=%d\n",
			QM_BLOCK.addr[0] + 0x500, o, rb, rc);
	}
	{
		u32 o = xrdp_m3_cg_read("dis", DSPTCHR_BLOCK.addr[0], 0x0c);
		u32 rb;

		rc = drv_dis_reor_config_clock_autogate(false, 0xc8);
		rb = xrdp_m3_cg_read("dis", DSPTCHR_BLOCK.addr[0], 0x0c);

		pr_info("xrdp_m3: clkgate dis AG-VA@%#lx old=%#x new=%#x rc=%d\n",
			DSPTCHR_BLOCK.addr[0] + 0x0c, o, rb, rc);
	}
	xrdp_m3_cg_rmw("psram", PSRAM_BLOCK.addr[0], 0x8000c, 0x0000ff01, 0x0000c801);
}

static int run_stage3(void)
{
	int rc, ret;

	if (!ctx.dpi_ok) {
		pr_err("xrdp_m3: stage3 precheck failed (freq=%d reserves=%d map=%d)\n",
			ctx.freq_ok, ctx.reserves_ok, ctx.map_ok);
		return -ENODEV;
	}
	xrdp_m3_p139_rq0_probe("stage3-entry", false);
	ret = xrdp_power_reset(false);
	if (ret) {
		pr_err("xrdp_m3: stage3 power/reset failed: %d; NOT calling data_path_init\n",
			ret);
		return ret;
	}
	xrdp_m3_p139_rq0_probe("post-power-reset", false);
	xrdp_m3_p140_rq_windows("pre-ubus-reconfig");
	if (!skip_ubus_reconfig) {
		bcm_ubus_config();
		pr_info("xrdp-m3: stage3: p140 restore: bcm_ubus_config() called after xrdp_power_reset (skip_ubus_reconfig=0)\n");
		xrdp_m3_p140_rq_windows("post-ubus-reconfig");
	} else {
		pr_info("xrdp-m3: stage3: p140 skip_ubus_reconfig=1; RQ0..3 decode windows left as cleared by power_reset (control)\n");
		xrdp_m3_p140_rq_windows("skip-ubus-reconfig");
	}
	ret = remap_ru_blocks_m2();
	if (ret) {
		pr_err("xrdp_m3: stage3 remap failed: %d; NOT calling data_path_init\n",
			ret);
		return ret;
	}
	xrdp_m3_p139_rq0_probe("post-remap", false);
	pr_info("xrdp_m3: stage3: calling data_path_init (first XRDP datapath writes)\n");
	rc = data_path_init(&ctx.dpi);
	pr_info("xrdp_m3: stage3: data_path_init returned %d\n", rc);
	if (rc)
		return -EIO;
	xrdp_m3_p139_rq0_probe("post-data_path_init", true);
	/* p134: explicit post-enable call (hook is also invoked inside data_path_init). */
	xrdp_m3_post_enable_hook(rc);
	xrdp_m3_cpu_redirect_apply();
	if (clk_gate_off)
		xrdp_m3_apply_clock_gates();
	if (ffc)
		xrdp_m3_apply_ffc();
	if (e5_3tup)
		xrdp_m3_apply_3tup();
	if (e5_fill_txf1)
		xrdp_m3_p214_fill_txf1();
	if (e5_redirect_mode >= 0)
		xrdp_m3_p215_set_redirect_mode(e5_redirect_mode);
	if (e5_cpu_redirect) {
		int rmode = (e5_cpu_redirect == 1) ? 1 : 0;
		int rrc = xrdp_m3_p215_set_redirect_mode(rmode);

		pr_info("xrdp_m3: stage3: p221 e5_cpu_redirect=%d -> CPU_REDIRECT_MODE(0x1bf9)=%d rc=%d\n",
			e5_cpu_redirect, rmode, rrc);
	}
	if (e5_force_ic) {
		int fic_rc = xrdp_m3_p217_set_force_ic(e5_force_ic);

		pr_info("xrdp_m3: stage3: p217 force_ic apply value=%d rc=%d\n",
			e5_force_ic, fic_rc);
	}
	if (e5_tcam_auto) {
		struct xrdp_m3_p217_cfg p217c;
		int p217rc;

		xrdp_m3_p217_cfg_defaults(&p217c);
		p217rc = xrdp_m3_p217_tcam_flow_add(&p217c, "auto");
		pr_info("xrdp_m3: stage3: p217 tcam_flow auto add rc=%d\n",
			p217rc);
	}
	xrdp_m3_p139_rq0_probe("post-clock-gates", false);
	xrdp_m3_enable_cpu_queues();
	if (diag) {
		uint32_t ic_dbg = 0;

		rdd_ic_debug_mode_enable(1);
		GROUP_MREAD_8(RDD_IC_DEBUG_COUNTER_MODE_ADDRESS_ARR, 0, ic_dbg);
		pr_info("xrdp_m3: stage3: rdd_ic_debug_mode_enable(1) called (void); RDD_IC_DEBUG_COUNTER_MODE[core4] readback=%u\n",
			ic_dbg & 0xff);
	}

	rc = ag_drv_rnr_quad_ext_flowctrl_config_token_val_set(0,
						   DECODE_CFG_PID_MEMC, 8);
	pr_info("xrdp_m3: stage3: rnr_quad ext token cfg rc=%d\n", (int)rc);
	ret = ubus_master_set_token_credits(MST_PORT_NODE_RQ0,
					    DECODE_CFG_PID_MEMC, 8);
	pr_info("xrdp_m3: stage3: UBUS RQ0 MEMC token8 ret=%d\n", ret);
	rnr_readback("post-datapath");
	if (rc || ret) {
		pr_err("xrdp_m3: stage3 post-init credits failed (ag=0x%x ubus=%d)\n",
			(int)rc, ret);
		return -EIO;
	}
	if (tx_auto_reply || tx_test > 0 || netdev_mode) {
		rc = xrdp_m3_tx_setup();
		if (rc)
			pr_err("xrdp_m3: stage3: tx setup failed rc=%d; continuing RX/LPORT only\n",
			       rc);
	}
	pr_info("xrdp_m3: stage3 complete: data_path_init + token credits OK\n");
	if (recycle_rings)
	xrdp_m3_diag_copy_state("post-dpi", false);
	rc = run_m3_rx();
	if (rc) {
		xrdp_m3_arl_learn_cleanup();
		return rc;
	}
	if (recycle_rings)
	xrdp_m3_diag_copy_state("post-rx", false);
	if (recycle_rings && g_rec17_created && g_rec18_created) {
		xrdp_m3_rec_stop = false;
		schedule_delayed_work(&xrdp_m3_rec_dwork,
				      msecs_to_jiffies(M3_RECYCLE_POLL_MS));
		xrdp_m3_feed_wakeup();
		xrdp_m3_rec_wakeup();
		pr_info("xrdp_m3: recycle: kthreads rec=%s feed=%s + 20ms fallback work armed (rec17=%d rec18=%d feed_entries=%u feed_irq=%d)\n",
			xrdp_m3_rec_task ? "on" : "off",
			xrdp_m3_feed_task ? "on" : "off",
			g_rec17_created, g_rec18_created, g_feed_entries,
			g_feed_irq_ok ? g_feed_irq : -1);
	}
	if (g_feed_entries) {
		pr_info("xrdp_m3: feed: stage3 feed_entries=%d base=%#llx prefill_est=%u queued=%d buff_err=%u gbpm_total=%u gbpm_avail=%u\n",
			g_feed_entries, (unsigned long long)g_feed_base,
			g_feed_entries - 1,
			rdp_cpu_ring_get_queued(M3_FEED_RING),
			rdp_cpu_feed_stats_buff_err(),
			xrdp_m3_gbpm_total(), xrdp_m3_gbpm_avail());
	}
	if (tcam_trap && !tcam_post_lport) {
		int trc = xrdp_m3_tcam_setup();

		if (trc)
			pr_err("xrdp_m3: stage3: tcam_trap pre-lport setup failed rc=%d; continuing RX/LPORT\n",
			       trc);
	} else if (tcam_trap) {
		pr_info("xrdp_m3: stage3: tcam_trap deferred until after LPORT bring-up (tcam_post_lport=1)\n");
	}
	/*
	 * Physical-port bring-up runs after the RX ring/IRQ are live.  Failure is
	 * reported but kept non-fatal: returning an error here would make module
	 * load fail and leave the threaded IRQ registered on unloaded code.
	 */
	rc = xrdp_m3_lport_bringup();
	if (!rc)
		tx_reply_ready = true;
	else
		pr_err("xrdp_m3: stage3 finished with LPORT bring-up rc=%d; RX stays armed, module kept loaded (rmmod to stop; reboot to restore LPORT)\n",
			rc);
	if (!rc)
		pr_info("xrdp_m3: stage3 complete: RX ready + LPORT bring-up OK\n");
	if (netdev_mode) {
		int nrc = xrdp_m3_netdev_init();

		if (nrc)
			pr_err("xrdp_m3: stage3: netdev init failed rc=%d\n", nrc);
	}
	if (tcam_trap && tcam_post_lport) {
		int trc = xrdp_m3_tcam_setup();

		if (trc)
			pr_err("xrdp_m3: stage3: tcam_trap post-lport setup failed rc=%d; continuing\n",
			       trc);
	}
	if (recycle_rings)
	xrdp_m3_diag_copy_state("post-lport", false);
	xrdp_m3_p139_rq0_probe("stage3-complete", true);
	if (tx_test > 0 && tx.ready && tx_delay_ms > 0) {
		pr_info("xrdp_m3: tx_delay: sleeping %u ms before tx_test (%d frames)\n",
			tx_delay_ms, tx_test);
		msleep(tx_delay_ms);
	}
	if (tx_test > 0 && tx.ready)
		xrdp_m3_tx_send_test();
	if (sa_flush_ms > 0 && (sa_flush_all > 0 || g_sa_mac_valid)) {
		xrdp_m3_sa_stop = false;
		schedule_delayed_work(&xrdp_m3_sa_dwork,
				      msecs_to_jiffies(sa_flush_ms));
		if (sa_flush_all > 0)
			pr_info("xrdp_m3: sa_flush: armed every %u ms mode=all sa_flush_all=%u (delete all valid ARL entries)\n",
				sa_flush_ms, sa_flush_all);
		else
			pr_info("xrdp_m3: sa_flush: armed every %u ms mac=%pM vid=0 (ARL delete keeps host frames on SA-miss trap path)\n",
				sa_flush_ms, g_sa_mac);
	}
	if (diag)
		xrdp_m3_diag_all("stage3");
	if (diag_ms > 0) {
		xrdp_m3_live_stop = false;
		schedule_delayed_work(&xrdp_m3_live_dwork,
				      msecs_to_jiffies(diag_ms));
		pr_info("xrdp_m3: live timer armed: every %d ms (echo 1 > /sys/module/xrdp_m3_probe/parameters/diag_dump for an immediate dump)\n",
			diag_ms);
	}
	if (rnr_trace_ms)
		pr_info("xrdp_m3: stage3 RNR trace ready: ms=%u mode=%u task=%u wakeup_log=%u wrap=%u; trigger: echo 1 > /sys/module/<module-name>/parameters/rnr_trace_run (locate with: ls /sys/module/*/parameters/rnr_trace_run)\n",
			rnr_trace_ms, rnr_trace_mode, rnr_trace_task,
			rnr_trace_wakeup_log, rnr_trace_wrap);
	if (early_trace)
		pr_info("xrdp_m3: earlytrace stage3 status: active=%d (armed after rdp_block_enable; dump via echo 1 > /sys/module/xrdp_m3_probe/parameters/rnr_trace_early_dump)\n",
			xrdp_m3_early_active ? 1 : 0);
	if (sample_dur_ms)
		xrdp_m3_sample_start();
	if (exp_auto && exp_mode)
		xrdp_m3_exp_auto_arm();
	if (rnr_trace_auto) {
		if (!rnr_trace_ms) {
			pr_warn("xrdp-m3: rnr_trace_auto=1 ignored because rnr_trace_ms=0\n");
		} else {
			xrdp_m3_trace_auto_stop = false;
			schedule_delayed_work(&xrdp_m3_trace_auto_dwork,
					      msecs_to_jiffies(rnr_trace_auto_delay_ms));
			pr_info("xrdp-m3: rnr_trace_auto armed: delay_ms=%u ms=%u wakeup_log=%u wrap=%u (task13 then task14)\n",
				rnr_trace_auto_delay_ms, rnr_trace_ms,
				rnr_trace_wakeup_log, rnr_trace_wrap);
		}
	}
	return 0;
}

/* ND1 Stage B: hooks used by xrdp_m3_netdev.c. */
bool xrdp_m3_netdev_ring_active(unsigned int ring_id)
{
	if (ring_id == M3_DATA_RING)
		return true;
	if (ring_id == M3_CPU_LOW_RING || ring_id == M3_CPU_HIGH_RING)
		return xrdp_m3_ring34_active();
	return false;
}

int xrdp_m3_netdev_lport_ports_get(void)
{
	return lport_ports;
}

bool xrdp_m3_netdev_lport_ready(int port)
{
	return port >= 0 && port < XRD_LPORT_PORT_NUM &&
	       xrdp_m3_lport_devs[port] != NULL;
}

bool xrdp_m3_netdev_tx_port_ready(unsigned int port)
{
	return port < XRD_LPORT_PORT_NUM && txp[port].ready;
}

void xrdp_m3_netdev_src_mac_get(u8 out[6])
{
	if (tx.auto_src_mac) {
		static const u8 fallback[6] = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x01 };

		memcpy(out, fallback, 6);
		return;
	}
	memcpy(out, tx.src_mac, 6);
}

int xrdp_m3_netdev_arl_hook(const rdpa_cpu_rx_info_t *info)
{
	if (arl_learn && info)
		xrdp_m3_arl_learn_rx(info);
	return 0;
}

void xrdp_m3_netdev_rx_count(unsigned int ring_id,
			     const rdpa_cpu_rx_info_t *info)
{
	unsigned int seq = atomic_inc_return(&m3_rx_packets);

	if (ring_id == M3_CPU_LOW_RING || ring_id == M3_CPU_HIGH_RING)
		atomic_inc(&g_rx34_packets);
	if (info)
		xrdp_m3_reason_account(info->reason);
	if (dump_limit > 0 && m3_printed < (unsigned int)dump_limit) {
		m3_printed++;
		if (ring_id != M3_DATA_RING)
			pr_info("xrdp_m3: rx%u packet seq=%u ring=%u\n",
				ring_id, seq, ring_id);
		xrdp_m3_dump_pkt(info, seq, ring_id);
	}
}

void xrdp_m3_netdev_rx_err(unsigned int ring_id)
{
	atomic_inc(&m3_rx_errors);
	if (ring_id == M3_CPU_LOW_RING || ring_id == M3_CPU_HIGH_RING)
		atomic_inc(&g_rx34_errors);
}

void xrdp_m3_netdev_isr_ack(unsigned int ring_id)
{
	if (ring_id == M3_DATA_RING) {
		ag_drv_ubus_slv_rnr_intr_ctrl_isr_set(1u << M3_RXQ);
	} else if (ring_id == M3_CPU_LOW_RING ||
		   ring_id == M3_CPU_HIGH_RING) {
		ag_drv_ubus_slv_rnr_intr_ctrl_isr_set(1u << ring_id);
	}
}

/*
 * p195 SFP-2: run the SFP+ cage AE link bring-up once after stage2/stage3.
 * pon_mode=off is a complete no-op (p192-equivalent).  Any failure only
 * logs; LAN/WiFi/data-path is never blocked.
 */
extern int sfp_ae_setup(const char *mode, int laser);

static void xrdp_m3_sfp_ae_maybe(void)
{
	int rc, dp_rc;

	if (!pon_mode || !strcmp(pon_mode, "off")) {
		if (sfp_dp)
			pr_warn("xrdp_m3: p199 SFP dp=1 ignored: pon_mode=off (pass pon_mode=ae10|ae1 pon_laser=1)\n");
		return;
	}
	pr_info("xrdp_m3: p199 SFP AE request pon_mode=%s pon_laser=%d sfp_dp=%d\n",
		pon_mode, pon_laser, sfp_dp);
	rc = sfp_ae_setup(pon_mode, pon_laser);
	pr_info("xrdp_m3: p199 SFP AE done rc=%d (LAN/WiFi continue regardless)\n",
		rc);
	if (!sfp_dp)
		return;
	if (rc) {
		pr_warn("xrdp_m3: p199 SFP dp skipped: sfp_ae_setup rc=%d (pass pon_laser=1 and check module)\n",
			rc);
		return;
	}
	dp_rc = xrdp_m3_sfp_dp_init(pon_mode);
	pr_info("xrdp_m3: p199 SFP dp done rc=%d (LAN/WiFi continue regardless)\n",
		dp_rc);
}

static int __init xrdp_m3_probe_init(void)
{
	int ret;

	/* p194: short early marker independent of later parse/diag/pr_info length,
	 * so cold-boot serial/dmesg always identifies the loaded image. */
	pr_info("xrdp_m3: %s loaded\n", XRD_M3_VERSION);
	INIT_DELAYED_WORK(&xrdp_m3_live_dwork, xrdp_m3_live_workfn);
	xrdp_m3_live_stop = true;
	INIT_DELAYED_WORK(&xrdp_m3_rec_dwork, xrdp_m3_rec_workfn);
	xrdp_m3_rec_stop = true;
	INIT_DELAYED_WORK(&xrdp_m3_sa_dwork, xrdp_m3_sa_workfn);
	xrdp_m3_sa_stop = true;
	INIT_DELAYED_WORK(&g_arl_age_dwork, xrdp_m3_arl_age_workfn);
	g_arl_age_stop = true;
	INIT_DELAYED_WORK(&xrdp_m3_cdly_dwork, xrdp_m3_cdly_workfn);
	m3_cdly_stop = true;
	m3_cdly_pending = false;
	INIT_DELAYED_WORK(&xrdp_m3_exp_dwork, xrdp_m3_exp_workfn);
	xrdp_m3_exp_stop = true;
	xrdp_m3_exp_auto_pending = false;
	INIT_DELAYED_WORK(&xrdp_m3_trace_auto_dwork, xrdp_m3_trace_auto_workfn);
	xrdp_m3_trace_auto_stop = true;
	{
		int wi;

		for (wi = 0; wi < XRD_LPORT_PORT_NUM; wi++) {
			INIT_DELAYED_WORK(&xrdp_m3_phy_watch[wi].dwork,
					  xrdp_m3_phy_watch_workfn);
			xrdp_m3_phy_watch[wi].active = false;
		}
	}
	xrdp_m3_phy_watch_stop = true;
	if (diag_ms < 0) {
		pr_warn("xrdp_m3: diag_ms=%d < 0 treated as 0 (disabled)\n",
			diag_ms);
		diag_ms = 0;
	} else if (diag_ms > 0 && diag_ms < 1000) {
		pr_warn("xrdp_m3: diag_ms=%d clamped to minimum 1000 ms\n",
			diag_ms);
		diag_ms = 1000;
	}
	if (sa_flush_ms > 0 && sa_flush_ms < M3_SA_FLUSH_MIN_MS) {
		pr_warn("xrdp_m3: sa_flush_ms=%u clamped to minimum %d ms\n",
			sa_flush_ms, M3_SA_FLUSH_MIN_MS);
		sa_flush_ms = M3_SA_FLUSH_MIN_MS;
	}
	if (rnr_trace_ms && rnr_trace_ms < XRD_RNR_TRACE_MIN_MS) {
		pr_warn("xrdp_m3: rnr_trace_ms=%u clamped to minimum %d ms\n",
			rnr_trace_ms, XRD_RNR_TRACE_MIN_MS);
		rnr_trace_ms = XRD_RNR_TRACE_MIN_MS;
	} else if (rnr_trace_ms > XRD_RNR_TRACE_MAX_MS) {
		pr_warn("xrdp_m3: rnr_trace_ms=%u clamped to maximum %d ms\n",
			rnr_trace_ms, XRD_RNR_TRACE_MAX_MS);
		rnr_trace_ms = XRD_RNR_TRACE_MAX_MS;
	}
	if (rnr_trace_auto && !rnr_trace_ms) {
		pr_warn("xrdp_m3: rnr_trace_auto=1 with rnr_trace_ms=0; defaulting rnr_trace_ms to 1000 ms\n");
		rnr_trace_ms = 1000;
	}
	if (rnr_trace_task > 15) {
		pr_warn("xrdp_m3: rnr_trace_task=%u > 15 clamped to 15\n",
			rnr_trace_task);
		rnr_trace_task = 15;
	}
	if (rnr_trace_mode > 1) {
		pr_warn("xrdp_m3: rnr_trace_mode=%u treated as 1 (single task)\n",
			rnr_trace_mode);
	}
	if (rnr_trace_wakeup_log > 1)
		rnr_trace_wakeup_log = 1;
	if (rnr_trace_wrap > 1) {
		pr_warn("xrdp_m3: rnr_trace_wrap=%u treated as 1 (wraparound on)\n",
			rnr_trace_wrap);
		rnr_trace_wrap = 1;
	}
	if (early_trace > 1) {
		pr_warn("xrdp_m3: early_trace=%u treated as 1 (on)\n", early_trace);
		early_trace = 1;
	}
	if (early_trace_mode > 1) {
		pr_warn("xrdp_m3: early_trace_mode=%u treated as 1 (single task)\n",
			early_trace_mode);
		early_trace_mode = 1;
	}
	if (early_trace_task > 15) {
		pr_warn("xrdp_m3: early_trace_task=%u > 15 clamped to 15\n",
			early_trace_task);
		early_trace_task = 15;
	}
	if (early_trace_wakeup_log > 1) {
		pr_warn("xrdp_m3: early_trace_wakeup_log=%u treated as 1\n",
			early_trace_wakeup_log);
		early_trace_wakeup_log = 1;
	}
	if (early_trace_wrap > 1) {
		pr_warn("xrdp_m3: early_trace_wrap=%u treated as 1 (wraparound on)\n",
			early_trace_wrap);
		early_trace_wrap = 1;
	}
	if (sample_dur_ms > 600000) {
		pr_warn("xrdp_m3: sample_dur_ms=%u clamped to 600000 ms\n",
			sample_dur_ms);
		sample_dur_ms = 600000;
	}
	if (sample_interval_ms < 1) {
		pr_warn("xrdp_m3: sample_interval_ms=0 clamped to 1 ms\n");
		sample_interval_ms = 1;
	} else if (sample_interval_ms > 1000) {
		pr_warn("xrdp_m3: sample_interval_ms=%u clamped to 1000 ms\n",
			sample_interval_ms);
		sample_interval_ms = 1000;
	}
	if (sample_max_lines > 2000) {
		pr_warn("xrdp_m3: sample_max_lines=%u clamped to 2000\n",
			sample_max_lines);
		sample_max_lines = 2000;
	}
	if (rnr_trace_auto > 1) {
		pr_warn("xrdp_m3: rnr_trace_auto=%u treated as 1 (on)\n",
			rnr_trace_auto);
		rnr_trace_auto = 1;
	}
	if (rnr_trace_auto_delay_ms > 60000) {
		pr_warn("xrdp_m3: rnr_trace_auto_delay_ms=%u clamped to 60000 ms\n",
			rnr_trace_auto_delay_ms);
		rnr_trace_auto_delay_ms = 60000;
	}
	if (exp_auto_delay_ms > 60000) {
		pr_warn("xrdp_m3: exp_auto_delay_ms=%u clamped to 60000 ms\n",
			exp_auto_delay_ms);
		exp_auto_delay_ms = 60000;
	}
	if (exp_poll_ms < 1) {
		pr_warn("xrdp_m3: exp_poll_ms=0 clamped to 1 ms\n");
		exp_poll_ms = 1;
	} else if (exp_poll_ms > 5000) {
		pr_warn("xrdp_m3: exp_poll_ms=%u clamped to 5000 ms\n",
			exp_poll_ms);
		exp_poll_ms = 5000;
	}
	if (exp_timeout_ms < 100) {
		pr_warn("xrdp_m3: exp_timeout_ms=%u clamped to 100 ms\n",
			exp_timeout_ms);
		exp_timeout_ms = 100;
	} else if (exp_timeout_ms > 600000) {
		pr_warn("xrdp_m3: exp_timeout_ms=%u clamped to 600000 ms\n",
			exp_timeout_ms);
		exp_timeout_ms = 600000;
	}
	if (exp_gap_ms > 10000) {
		pr_warn("xrdp_m3: exp_gap_ms=%u clamped to 10000 ms\n",
			exp_gap_ms);
		exp_gap_ms = 10000;
	}
	if (exp_observe_ms > 10000) {
		pr_warn("xrdp_m3: exp_observe_ms=%u clamped to 10000 ms\n",
			exp_observe_ms);
		exp_observe_ms = 10000;
	}
	ret = xrdp_m3_sa_parse_params();
	if (ret)
		return ret;
	ret = xrdp_m3_ing_filter_parse_params();
	if (ret)
		return ret;
	ret = xrdp_m3_arl_parse_params();
	if (ret)
		return ret;
	if (netdev_mode) {
		if (tx_auto_reply || tx_test > 0)
			pr_warn("xrdp_m3: netdev_mode=1 forces tx_auto_reply=0 tx_test=0 (was %d/%d)\n",
				tx_auto_reply, tx_test);
		tx_auto_reply = false;
		tx_test = 0;
	}
	pr_info("xrdp_m3: %s loaded (kernel %s, gcc %s) stage=%d enable_writes=%d tx_port=%d tx_test=%d tx_auto_reply=%d mtu_size=%d link_cfg=%d diag=%d def_flow=%d def_flow_action=%d diag_ms=%d feed_entries=%d diag87=%d tcam_trap=%d tcam_icmp=%d tcam_post_lport=%d context_cfg=%d cpu_redirect_mode=%d phy_poll=%d recycle_rings=%d ring34=%d(active=%d) ic_timeout_us=%d ic_max_pkt=%d sa_flush_ms=%u sa_mac=%s sa_flush_all=%u arl_add_mac=%s arl_add_vid=%d arl_add_vport=%d arl_add_sa_action=%d arl_add_da_action=%d arl_learn=%d vport_sa_lookup=%d vport_da_lookup=%d vport_sa_miss=%d vport_da_miss=%d vport_bridge_method=%d rnr_trace_ms=%u rnr_trace_mode=%u rnr_trace_task=%u rnr_trace_wakeup_log=%u rnr_trace_wrap=%u early_trace=%u early_trace_mode=%u early_trace_task=%u early_trace_wakeup_log=%u early_trace_wrap=%u CDLY=%u ing_filter_mask=0x%08x ing_filter_action=0x%08x phy_init=%d phy_wait_ms=%d phy_poll_interval_ms=%d netdev_mode=%d nd_lport_mask=%#x rx_mode=%d napi_budget=%d nd_mac=%s nd_name=%s arl_add_extra=%s arl_add_extra_cnt=%u arl_mcast_fwd=%d arl_del_mac=%s arl_age_sec=%d def_flow_mode=%d def_flow_sel=%d bridge_iso_map=%#x e3_vport=%d\n",
		XRD_M3_VERSION, UTS_RELEASE, __VERSION__, stage, enable_writes,
		tx_port, tx_test, tx_auto_reply, mtu_size, link_cfg, diag,
		def_flow, def_flow_action, diag_ms, feed_entries, diag87,
		tcam_trap, tcam_icmp, tcam_post_lport, context_cfg,
		cpu_redirect_mode, phy_poll,
		recycle_rings, ring34, xrdp_m3_ring34_active(),
		ic_timeout_us, ic_max_pkt, sa_flush_ms,
		sa_mac ? sa_mac : "", sa_flush_all,
		(g_arl_add_mac_valid && arl_add_mac) ? arl_add_mac : "",
		arl_add_vid, arl_add_vport, arl_add_sa_action,
		arl_add_da_action, arl_learn, vport_sa_lookup,
		vport_da_lookup, vport_sa_miss, vport_da_miss,
		vport_bridge_method, rnr_trace_ms, rnr_trace_mode,
 		rnr_trace_task, rnr_trace_wakeup_log, rnr_trace_wrap,
 		early_trace, early_trace_mode, early_trace_task,
 		early_trace_wakeup_log, early_trace_wrap, CDLY,
		xrdp_m3_ing_filter_mask, xrdp_m3_ing_filter_action,
		phy_init, phy_wait_ms, phy_poll_interval_ms, netdev_mode,
		nd_lport_mask, rx_mode, napi_budget,
		nd_mac ? nd_mac : "", nd_name ? nd_name : "",
		g_arl_extra_summary, g_arl_extra_cnt,
		arl_mcast_fwd ? 1 : 0, g_arl_del_summary, arl_age_sec,
		def_flow_mode, def_flow_sel, bridge_iso_map, e3_vport);
	pr_info("xrdp_m3: dp3b loaded arl_add_extra=%s cnt=%u mcast_fwd=%d arl_del_mac=%s arl_age_sec=%d arl_learn=%d bridge_iso_map=%#x bridge_sync=%d lan_only=%d fdb_sync=%d sfp_bridge_hash=%d sfp_arl_en=%d bc_mc_to_cpu=%d version=%s\n",
		g_arl_extra_summary, g_arl_extra_cnt,
		arl_mcast_fwd ? 1 : 0, g_arl_del_summary, arl_age_sec,
		arl_learn, bridge_iso_map, arl_bridge_sync ? 1 : 0,
		bridge_lan_only ? 1 : 0,
		arl_fdb_sync ? 1 : 0, sfp_bridge_hash ? 1 : 0,
		sfp_arl_en ? 1 : 0,
		bc_mc_to_cpu ? 1 : 0, XRD_M3_VERSION);
	pr_info("xrdp_m3: m2 loaded def_flow_mode=%d def_flow_sel=%d def_flow_extra=%#x m2_flow_sel_mask=%#x bridge_iso_map=%#x e3_vport=%d ffc=%d ffc_core4_rb=%#x full_flow_cache=%u e5_enable=%d e5_ttl=%d e5_l2_dst_mac=%s e5_l2_src_mac=%s e5_phy_egress=%d e5_tx_flow=%d e5_to_lan=%d e5_actions=%#x e5_fwd_action=%d e5_qos_method=%d e5_tc=%d e5_l2_offset=%d e5_l2_hdr_size=%d e5_l2_tags=%d e5_dir=%d version=%s e5_queue=%d\n",
		def_flow_mode, def_flow_sel, def_flow_extra,
		m2_flow_sel_mask, bridge_iso_map,
		e3_vport, ffc,
		xrdp_m3_ffc_core4_rb(),
		(unsigned)((xrdp_m3_ffc_core4_rb() >> 7) & 1),
		e5_enable, e5_ttl,
		e5_l2_dst_mac ? e5_l2_dst_mac : "",
		e5_l2_src_mac ? e5_l2_src_mac : "",
		e5_phy_egress, e5_tx_flow, e5_to_lan,
		(unsigned)(e5_actions & 0xffff), e5_fwd_action,
		e5_qos_method, e5_tc, e5_l2_offset, e5_l2_hdr_size,
		e5_l2_tags, e5_dir, XRD_M3_VERSION, e5_queue);
	pr_info("xrdp_m3: p217 loaded force_ic=%d tcam_auto=%d table=%d action=%d to_lan=%d egress=%d tx_flow=%d queue=%d forw_mode=%d qos_method=%d prio=%d ct=%d match=%d mcast=%d etype=%#x l3=%d src=%s dst=%s sport=%d dport=%d proto=%d in_vport=%d version=%s\n",
		e5_force_ic, e5_tcam_auto, e5_tcam_table, e5_tcam_action,
		e5_tcam_to_lan, e5_tcam_egress, e5_tcam_tx_flow, e5_tcam_queue,
		e5_tcam_forw_mode, e5_tcam_qos_method, e5_tcam_prio,
		e5_tcam_ct, e5_tcam_match, e5_tcam_include_mcast,
		e5_tcam_etype, e5_tcam_l3proto,
		e5_tcam_src ? e5_tcam_src : "",
		e5_tcam_dst ? e5_tcam_dst : "",
		e5_tcam_sport, e5_tcam_dport, e5_tcam_proto,
		e5_tcam_in_vport, XRD_M3_VERSION);
 	pr_info("xrdp_m3: p134 flags: sample(dur_ms=%u interval_ms=%u max_lines=%u) rnr_trace_auto=%u delay_ms=%u exp(mode=%d auto=%u delay_ms=%u poll_ms=%u timeout_ms=%u gap_ms=%u observe_ms=%u force=%u)\n",
		sample_dur_ms, sample_interval_ms, sample_max_lines,
		rnr_trace_auto, rnr_trace_auto_delay_ms, exp_mode, exp_auto,
		exp_auto_delay_ms, exp_poll_ms, exp_timeout_ms, exp_gap_ms,
		exp_observe_ms, exp_force);

	if (stage < 0 || stage > 5) {
		pr_err("xrdp_m3: invalid stage=%d (expected 0,1,2,3,4,5)\n", stage);
		return -EINVAL;
	}
	if (CDLY && stage != 3)
		pr_warn("xrdp_m3: CDLY=%u ms only applies to stage=3; stage=%d keeps original init order\n",
			CDLY, stage);
	if (xrdp_m3_ing_filter_mask && stage != 3)
		pr_warn("xrdp_m3: ing_filter_mask=0x%08x only applies to stage=3; stage=%d will not program ingress filter\n",
			xrdp_m3_ing_filter_mask, stage);
	if (lport_ports & ~XRD_LPORT_PORTS_MASK) {
		pr_err("xrdp_m3: invalid lport_ports=0x%x (allowed bits 0..4, mask 0x%x)\n",
			lport_ports, XRD_LPORT_PORTS_MASK);
		return -EINVAL;
	}
	if (mtu_size < 64 || mtu_size > 16383) {
		pr_err("xrdp_m3: invalid mtu_size=%d (allowed 64..16383)\n", mtu_size);
		return -EINVAL;
	}
	if (mtu_size > RDPA_MTU)
		pr_warn("xrdp_m3: mtu_size=%d exceeds BBH max_pkt_size RDPA_MTU=%d; larger frames may be dropped by BBH_RX\n",
			mtu_size, RDPA_MTU);
	if (feed_entries < 64 || feed_entries > 65536 || (feed_entries & 63)) {
		pr_err("xrdp_m3: invalid feed_entries=%d (allowed 64..65536, multiple of 64; default 2048)\n",
		       feed_entries);
		return -EINVAL;
	}
	if (feed_entries > 4096)
		pr_warn("xrdp_m3: feed_entries=%d > 4096: explicit value taken as-is (NOT clamped; recommended 2048..4096, larger wastes buff memory)\n",
			feed_entries);
	if (def_flow_action != 1 && def_flow_action != 2) {
		pr_err("xrdp_m3: invalid def_flow_action=%d (allowed 1=forward, 2=host)\n",
		       def_flow_action);
		return -EINVAL;
	}
	if (tcam_trap < 0 || tcam_trap > 2) {
		pr_err("xrdp_m3: invalid tcam_trap=%d (allowed 0=off, 1=ARP etype, 2=ARP+vport)\n",
		       tcam_trap);
		return -EINVAL;
	}
	if (tcam_post_lport != 0 && tcam_post_lport != 1) {
		pr_err("xrdp_m3: invalid tcam_post_lport=%d (allowed 0/1)\n",
		       tcam_post_lport);
		return -EINVAL;
	}
	if (context_cfg != 0 && context_cfg != 1) {
		pr_err("xrdp_m3: invalid context_cfg=%d (allowed 0/1)\n",
		       context_cfg);
		return -EINVAL;
	}
	if (e5_force_ic != 0 && e5_force_ic != 1) {
		pr_err("xrdp_m3: invalid e5_force_ic=%d (allowed 0/1)\n",
		       e5_force_ic);
		return -EINVAL;
	}
	if (e5_cpu_redirect < 0 || e5_cpu_redirect > 2) {
		pr_err("xrdp_m3: invalid e5_cpu_redirect=%d (allowed 0=no change, 1=write 1, 2=write 0)\n",
		       e5_cpu_redirect);
		return -EINVAL;
	}
	if (e5_tcam_auto != 0 && e5_tcam_auto != 1) {
		pr_err("xrdp_m3: invalid e5_tcam_auto=%d (allowed 0/1)\n",
		       e5_tcam_auto);
		return -EINVAL;
	}
	if (e5_tcam_auto) {
		struct xrdp_m3_p217_cfg p217c;

		xrdp_m3_p217_cfg_defaults(&p217c);
		if (xrdp_m3_p217_cfg_validate(&p217c, "init"))
			return -EINVAL;
	}
	if (cpu_redirect_mode < -1 || cpu_redirect_mode > 2) {
		pr_err("xrdp_m3: invalid cpu_redirect_mode=%d (allowed -1=off,0=disable,1=all,2=trap_flows)\n",
		       cpu_redirect_mode);
		return -EINVAL;
	}
	if (phy_poll < 0 || phy_poll > 60) {
		pr_err("xrdp_m3: invalid phy_poll=%d (allowed 0..60, 0=skip polling)\n",
		       phy_poll);
		return -EINVAL;
	}
	if (phy_wait_ms < 0 || phy_wait_ms > 120000) {
		pr_err("xrdp_m3: invalid phy_wait_ms=%d (allowed 0..120000, 0=no async wait)\n",
		       phy_wait_ms);
		return -EINVAL;
	}
	if (phy_poll_interval_ms < 10 || phy_poll_interval_ms > 1000) {
		pr_err("xrdp_m3: invalid phy_poll_interval_ms=%d (allowed 10..1000)\n",
		       phy_poll_interval_ms);
		return -EINVAL;
	}
	if (tcam_post_lport && !tcam_trap)
		pr_warn("xrdp_m3: tcam_post_lport=1 ignored because tcam_trap=0\n");
	if (context_cfg && !tcam_trap)
		pr_warn("xrdp_m3: context_cfg=1 ignored because tcam_trap=0\n");
	if (vport_sa_lookup < -1 || vport_sa_lookup > 1 ||
	    vport_da_lookup < -1 || vport_da_lookup > 1) {
		pr_err("xrdp_m3: invalid vport lookup override sa=%d da=%d (allowed -1/0/1)\n",
		       vport_sa_lookup, vport_da_lookup);
		return -EINVAL;
	}
	if (vport_sa_miss < -1 || vport_sa_miss > 3 ||
	    vport_da_miss < -1 || vport_da_miss > 3) {
		pr_err("xrdp_m3: invalid vport miss override sa=%d da=%d (allowed -1/0..3)\n",
		       vport_sa_miss, vport_da_miss);
		return -EINVAL;
	}
	if (vport_bridge_method < -1 || vport_bridge_method > 1) {
		pr_err("xrdp_m3: invalid vport_bridge_method=%d (allowed -1/0/1)\n",
		       vport_bridge_method);
		return -EINVAL;
	}
	if (recycle_rings != 0 && recycle_rings != 1) {
		pr_err("xrdp_m3: invalid recycle_rings=%d (allowed 0=off, 1=on)\n",
		       recycle_rings);
		return -EINVAL;
	}
	if (recycle_rings && stage != 3)
		pr_warn("xrdp_m3: recycle_rings=1 only applies to stage=3; stage=%d will not create rings17/18\n",
			stage);
	if (ic_timeout_us < 1 || ic_timeout_us > 1023) {
		pr_err("xrdp_m3: invalid ic_timeout_us=%d (allowed 1..1023, stock 500)\n",
		       ic_timeout_us);
		return -EINVAL;
	}
	if (ic_max_pkt < 1 || ic_max_pkt > 63) {
		pr_err("xrdp_m3: invalid ic_max_pkt=%d (allowed 1..63, stock 32)\n",
		       ic_max_pkt);
		return -EINVAL;
	}
	if (ring34 < -1 || ring34 > 1) {
		pr_err("xrdp_m3: invalid ring34=%d (allowed -1,0,1)\n", ring34);
		return -EINVAL;
	}
	if (ring34 == 1 && stage != 3)
		pr_warn("xrdp_m3: ring34=1 ignored: only stage=3 creates rings3/4\n");
	if (sa_flush_ms && stage != 3)
		pr_warn("xrdp_m3: sa_flush_ms=%u only applies to stage=3; stage=%d will not arm ARL flush work\n",
			sa_flush_ms, stage);
	if (sa_flush_all && !sa_flush_ms)
		pr_warn("xrdp_m3: sa_flush_all=%u requires sa_flush_ms>0; no ARL flush will run\n",
			sa_flush_all);
	if (rnr_trace_ms && stage != 3 && stage != 4)
		pr_warn("xrdp_m3: rnr_trace_ms=%u only applies to stage=3/4; stage=%d will not run RNR trace\n",
			rnr_trace_ms, stage);
	if (sample_dur_ms && stage != 3)
		pr_warn("xrdp_m3: sample_dur_ms=%u only applies to stage=3; stage=%d will not start sampler\n",
			sample_dur_ms, stage);
	if (rnr_trace_auto && stage != 3)
		pr_warn("xrdp_m3: rnr_trace_auto=%u only applies to stage=3; stage=%d will not arm auto trace\n",
			rnr_trace_auto, stage);
	if (early_trace && stage != 3)
		pr_warn("xrdp_m3: early_trace=%u only applies to stage=3; stage=%d will not arm early trace\n",
			early_trace, stage);
	if (early_trace && rnr_trace_ms)
		pr_warn("xrdp_m3: early_trace=1 with rnr_trace_ms=%u; rnr_trace_run/auto will return -EBUSY until early trace is dumped\n",
			rnr_trace_ms);
	if (rnr_trace_auto && !rnr_trace_ms)
		pr_warn("xrdp_m3: rnr_trace_auto=1 ignored because rnr_trace_ms=0\n");
	if (exp_mode < 0 || exp_mode > 5) {
		pr_err("xrdp_m3: invalid exp_mode=%d (allowed 0=off,1=wake14+13,2=write100/f0+wake13,3=write0+wake13,4=reset QUAD0 DDR hdr FIFO,5=rewrite RQ0..3 UBUS+QUAD0 0xa40)\n",
			exp_mode);
		return -EINVAL;
	}
	if (exp_auto > 1 || exp_force > 1) {
		pr_err("xrdp_m3: invalid exp_auto=%u exp_force=%u (allowed 0/1)\n",
			exp_auto, exp_force);
		return -EINVAL;
	}
	if (exp_auto && !exp_mode)
		pr_warn("xrdp_m3: exp_auto=1 ignored because exp_mode=0\n");
	if ((exp_mode || exp_auto) && stage != 3 && stage != 4)
		pr_warn("xrdp_m3: exp_mode=%d exp_auto=%u only act in stage=3/4; stage=%d will not run experiment\n",
			exp_mode, exp_auto, stage);
	if (tx_delay_ms > 60000) {
		pr_err("xrdp_m3: invalid tx_delay_ms=%u (allowed 0..60000)\n",
		       tx_delay_ms);
		return -EINVAL;
	}
	ret = xrdp_m3_tx_parse_params();
	if (ret) {
		pr_err("xrdp_m3: invalid TX params (tx_port=%d tx_test=%d tx_gap_ms=%d board_ip=%s tx_board_ip=%s host_ip=%s src_mac=%s tx_src_mac=%s)\n",
			tx_port, tx_test, tx_gap_ms,
			board_ip ? board_ip : "(null)",
			tx_board_ip ? tx_board_ip : "(null)",
			host_ip ? host_ip : "(null)",
			src_mac ? src_mac : "(null)",
			tx_src_mac ? tx_src_mac : "(null)");
		return -EINVAL;
	}
	if ((tx_auto_reply || tx_test > 0) &&
	    !(lport_ports & (1 << tx_port)))
		pr_warn("xrdp_m3: TX requested on tx_port=%d but lport_ports=%#x does not enable that port\n",
			tx_port, lport_ports);
	ret = xrdp_m3_netdev_validate_params();
	if (ret)
		return ret;
	if (netdev_mode) {
		if (stage != 3) {
			pr_err("xrdp_m3: netdev_mode=1 requires stage=3 (got stage=%d)\n",
			       stage);
			return -EINVAL;
		}
		if (!lport_ports) {
			pr_err("xrdp_m3: netdev_mode=1 requires lport_ports!=0 (lport bring-up needed for MAC/PHY link)\n");
			return -EINVAL;
		}
		if (!(nd_lport_mask & lport_ports & 0x1f)) {
			pr_err("xrdp_m3: netdev_mode=1: nd_lport_mask=%#x intersects lport_ports=%#x in no LPORT lport0..4\n",
			       nd_lport_mask, lport_ports);
			return -EINVAL;
		}
	}
	if ((stage == 2 || stage == 3 || stage == 5) && !enable_writes) {
		pr_err("xrdp_m3: stage=%d requires enable_writes=1; refusing to write hardware\n",
			stage);
		return -EPERM;
	}

	precheck_all();

	switch (stage) {
	case 0:
		pr_info("xrdp_m3: stage0 read-only precheck complete (no register writes)\n");
		return 0;
	case 1:
		if (!ctx.map_ok)
			return -ENODEV;
		ret = remap_ru_blocks_m2();
		if (ret)
			return ret;
		pr_info("xrdp_m3: stage1 software remap complete (no register writes)\n");
		return 0;
	case 2:
		if (!ctx.bpcm_ok)
			return -ENODEV;
		ret = xrdp_power_reset(true);
		if (ret)
			return ret;
		pr_info("xrdp_m3: stage2 power/reset complete\n");
		return 0;
	case 3:
		ret = run_stage3();
		if (ret) {
			xrdp_m3_cdly_cancel();
			return ret;
		}
		/* p204 M2: debugfs m2_fc/m2_natc diagnostics must be available in
		 * both netdev and non-netdev stage3 runs. */
		xrdp_m3_debugfs_init();
		/* p196: run SFP AE bring-up once, after a successful stage3
		 * (p195 called it at stage2 and stage3, re-running the whole
		 * SerDes reset sequence twice). */
		xrdp_m3_sfp_ae_maybe();
		return 0;
	case 4:
		if (!ctx.map_ok)
			return -ENODEV;
		ret = remap_ru_blocks_m2();
		if (ret)
			return ret;
		/* data_path_init() is not called here; populate the software core VA array. */
		drv_rnr_cores_addr_init();
		pr_info("xrdp_m3: stage4 diagnostics (no data_path_init; read-only unless rnr_trace_ms>0 programs RNR profiling)\n");
		if (rnr_trace_ms) {
			ret = xrdp_m3_rnr_trace_run();
			if (ret)
				pr_warn("xrdp_m3: rnr_trace profile setup returned rc=%d; continuing stage4 diagnostics\n",
					ret);
		}
		xrdp_m3_diag_all("stage4");
		xrdp_m3_debugfs_init();
		return 0;
	case 5:
		if (!ctx.map_ok)
			return -ENODEV;
		ret = remap_ru_blocks_m2();
		if (ret)
			return ret;
		/* Fresh module load: data_path_init() ran in the earlier load, so set core VAs here. */
		drv_rnr_cores_addr_init();
		rnr_readback("stage5-pre-rx");
		pr_warn("xrdp_m3: stage5: assuming data_path_init already ran in this boot; NOT calling it again\n");
		xrdp_m3_enable_cpu_queues();
		ret = run_m3_rx();
		if (ret)
			xrdp_m3_arl_learn_cleanup();
		if (diag)
			xrdp_m3_diag_all("stage5");
		xrdp_m3_debugfs_init();
		return ret;
	default:
		return -EINVAL;
	}
}

static void __exit xrdp_m3_probe_exit(void)
{
	bool c17 = g_rec17_created, c18 = g_rec18_created;
	int wi, pi;

	if (xrdp_m3_p217_last.valid)
		xrdp_m3_p217_tcam_flow_del("exit");
	xrdp_m3_debugfs_exit();
	xrdp_m3_phy_watch_stop = true;
	for (wi = 0; wi < XRD_LPORT_PORT_NUM; wi++) {
		xrdp_m3_phy_watch[wi].active = false;
		cancel_delayed_work_sync(&xrdp_m3_phy_watch[wi].dwork);
	}
	xrdp_m3_early_trace_abort();
	xrdp_m3_exp_stop = true;
	xrdp_m3_exp_auto_pending = false;
	cancel_delayed_work_sync(&xrdp_m3_exp_dwork);
	xrdp_m3_trace_auto_stop = true;
	cancel_delayed_work_sync(&xrdp_m3_trace_auto_dwork);
	if (xrdp_m3_sample_task) {
		kthread_stop(xrdp_m3_sample_task);
		xrdp_m3_sample_task = NULL;
	}
	xrdp_m3_live_stop = true;
	cancel_delayed_work_sync(&xrdp_m3_live_dwork);
	xrdp_m3_rec_stop = true;
	cancel_delayed_work_sync(&xrdp_m3_rec_dwork);
	if (xrdp_m3_rec_task) {
		xrdp_m3_rec_stop = true;
		xrdp_m3_rec_wake = true;
		wake_up_process(xrdp_m3_rec_task);
		kthread_stop(xrdp_m3_rec_task);
		xrdp_m3_rec_task = NULL;
	}
	if (xrdp_m3_feed_task) {
		xrdp_m3_feed_wake = true;
		wake_up_process(xrdp_m3_feed_task);
		kthread_stop(xrdp_m3_feed_task);
		xrdp_m3_feed_task = NULL;
	}
	xrdp_m3_sa_stop = true;
	cancel_delayed_work_sync(&xrdp_m3_sa_dwork);
	xrdp_m3_cdly_cancel();
	xrdp_m3_bridge_sync_stop();
	xrdp_m3_arl_learn_cleanup();
	if (g_rec17_irq_ok || g_rec18_irq_ok) {
		u32 bits = 0;

		if (g_rec17_irq_ok)
			bits |= 1u << M3_FEED_RCYCLE_RING;
		if (g_rec18_irq_ok)
			bits |= 1u << M3_TX_RCYCLE_RING;
		xrdp_m3_ier_modify(0, bits, NULL);
		ag_drv_ubus_slv_rnr_intr_ctrl_isr_set(bits);
		if (g_rec17_irq_ok) {
			free_irq(g_rec17_irq, &xrdp_m3_rec_arg17);
			g_rec17_irq_ok = false;
		}
		if (g_rec18_irq_ok) {
			free_irq(g_rec18_irq, &xrdp_m3_rec_arg18);
			g_rec18_irq_ok = false;
		}
	}
	if (g_feed_irq_ok) {
		xrdp_m3_ier_modify(0, 1u << M3_FEED_RING, NULL);
		ag_drv_ubus_slv_rnr_intr_ctrl_isr_set(1u << M3_FEED_RING);
		free_irq(g_feed_irq, &g_feed_irq_ok);
		g_feed_irq_ok = false;
	}
	{
		u32 bits = 0;
		int i;

		for (i = 0; i < 2; i++) {
			if (xrdp_m3_r34_args[i].irq_ok)
				bits |= xrdp_m3_r34_args[i].bit;
		}
		if (bits) {
			xrdp_m3_ier_modify(0, bits, NULL);
			ag_drv_ubus_slv_rnr_intr_ctrl_isr_set(bits);
			for (i = 0; i < 2; i++) {
				struct xrdp_m3_r34_arg *arg = &xrdp_m3_r34_args[i];

				if (arg->irq_ok) {
					free_irq(arg->irq, arg);
					arg->irq = -1;
				}
				arg->irq_ok = false;
				arg->masked = false;
			}
		}
	}
	/*
	 * task-34: do NOT call rdp_cpu_ring_delete_ring() for ring17/18.
	 * The RNR core1/core2 ring descriptors still point at these rings
	 * while the runner is active, so freeing them risks DMA
	 * use-after-free; the vendor recycle delete path also frees a
	 * bogus DMA address (see xrdp_m3_recycle_free_safe()).  Ring17/18
	 * memory is retained exactly like ring0/feed16; reboot restores
	 * CFE state and a fresh module load reinitializes the descriptors.
	 */
	if (m3_irq_ok) {
		u32 ier = 0;

		xrdp_m3_ier_modify(0, 1u << M3_RXQ, &ier);
		ag_drv_ubus_slv_rnr_intr_ctrl_isr_set(1u << M3_RXQ);
		free_irq(m3_irq, &ctx);
		m3_irq_ok = false;
	}
	xrdp_m3_sfp_dp_exit();
	xrdp_m3_netdev_exit();
	xrdp_m3_arl_cleanup_tracked();
	pr_info("xrdp_m3: tx exit fpm: alloc_ok=%d alloc_fail=%d free_ok=%d free_fail=%d\n",
		atomic_read(&xrdp_m3_fpm_alloc_ok),
		atomic_read(&xrdp_m3_fpm_alloc_fail),
		atomic_read(&xrdp_m3_fpm_free_ok),
		atomic_read(&xrdp_m3_fpm_free_fail));
	for (pi = 0; pi < XRD_LPORT_PORT_NUM; pi++) {
		if (!txp[pi].ready && !txp[pi].sent && !txp[pi].errors &&
		    !txp[pi].alloc_fail && !txp[pi].db_err && !txp[pi].free_fail)
			continue;
		pr_info("xrdp_m3: tx exit port=%d ready=%d qm_q=%u sent=%u errors=%u alloc_fail=%u db_err=%u free_fail=%u\n",
			pi, (int)txp[pi].ready, txp[pi].qm_q, txp[pi].sent,
			txp[pi].errors, txp[pi].alloc_fail, txp[pi].db_err,
			txp[pi].free_fail);
	}
	pr_info("xrdp_m3: unloaded stage=%d rx_pkts=%d irqs=%d errors=%d "
		"tx_sent=%u tx_err=%u arp_rep=%u icmp_rep=%u tx_skip=%u "
		"arl_learn(learned=%d fail=%d skip=%d) "
		"recycle_rings=%d rec17(created=%d freed=%d irqs=%d poll=%d) "
		"rec18(created=%d freed=%d irqs=%d poll=%d) "
		"ring34(active=%d r3=%d r4=%d pkts=%d irqs=%d errs=%d) "
		"sa_flush(flushed=%d misses=%d find_err=%d remove_err=%d) "
		"sa_flush_all(ticks=%d scanned=%d removed=%d err=%d); "
		"rings/tables left in place (ring17/18 retained; reboot to restore CFE state)\n",
		stage, atomic_read(&m3_rx_packets), atomic_read(&m3_irq_count),
		atomic_read(&m3_rx_errors), tx.sent, tx.errors,
		tx.arp_replies, tx.icmp_replies, tx.skipped,
		atomic_read(&g_arl_learned),
		atomic_read(&g_arl_learn_fail),
		atomic_read(&g_arl_learn_skip),
		recycle_rings, c17, atomic_read(&g_rec17_freed),
		atomic_read(&g_rec17_irqs), atomic_read(&g_rec17_poll_freed),
		c18, atomic_read(&g_rec18_freed),
		atomic_read(&g_rec18_irqs), atomic_read(&g_rec18_poll_freed),
		xrdp_m3_ring34_active(), g_rx3_created, g_rx4_created,
		atomic_read(&g_rx34_packets), atomic_read(&g_rx34_irqs),
		atomic_read(&g_rx34_errors),
		atomic_read(&g_sa_flushed), atomic_read(&g_sa_misses),
		atomic_read(&g_sa_find_errors), atomic_read(&g_sa_remove_errors),
		atomic_read(&g_sa_all_ticks), atomic_read(&g_sa_all_scanned),
		atomic_read(&g_sa_all_removed), atomic_read(&g_sa_all_errors));
}

module_init(xrdp_m3_probe_init);
module_exit(xrdp_m3_probe_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("BGW320 mainline port");
MODULE_DESCRIPTION("M3 staged XRDP/RDD CPU-RX/TX/default-flow/live-counter/RNR-trace/CDLY-defer/ingf probe (default read-only)");
MODULE_VERSION(XRD_M3_VERSION);
MODULE_SOFTDEP("pre: bcm_support_probe bdmf_probe bcm_lport_phys");
