// SPDX-License-Identifier: GPL-2.0
/*
 * M2 staged XRDP/RDD bring-up probe for the BGW320-505 (BCM6858/BCM96858).
 *
 * Stages (module parameter stage=, all read-only unless noted):
 *   0 (default): read-only precheck, exactly like M1 but also computes the
 *                dpi_params and prints the planned RU remap addresses.
 *   1: software-only RU block remap (module-local address tables); no
 *      register write at all.  Safe to load on an unpowered XRDP.
 *   2: BPCM power-on + soft-reset toggle for XRDP/QM/Runner quads and the
 *      20-token VPB credits, then BPCM/RNR readback.  Requires
 *      enable_writes=1.  DOES write PMC BPCM registers and UBUS credits.
 *   3: full bring-up: stage 2, software remap, data_path_init(&dpi) and
 *      the two post-init token-credit writes.  Requires enable_writes=1
 *      and all prechecks (reserves, XRDP map, fpm token budget) to pass.
 *
 * Hardware rollback is NOT possible from software once stage 2/3 writes
 * have run: reboot or power-cycle the board so CFE reinitialises the
 * blocks.  Software rollback: do not load, or load with default stage=0.
 * No eMMC, ring allocation or IRQ request is performed by this module.
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/moduleparam.h>
#include <linux/types.h>
#include <linux/io.h>
#include <linux/errno.h>
#include <linux/string.h>
#include <linux/delay.h>
#include <generated/utsrelease.h>

#include <bcm_map_part.h>
#include <pmc_drv.h>
#include <clk_rst.h>
#include <bcm_ubus4.h>

#include "rdp_common.h"
#include "ru_types.h"
#include "rdpa_config.h"
#include "rdp_drv_fpm.h"
#include "xrdp_drv_rnr_quad_ag.h"

#define XRD_M2_VERSION "m2-2026-12-22"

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

/* Vendor default from rdpa_system.c: runner_ext_sw_cfg.type=rdpa_brcm_none(3). */
#define XRD_BCMSW_TAG_NONE	3

/* RNR_REGS core 0 offset (same as M1 probe, RNR_REGS_AG.c). */
#define RNR_REG_GLOBAL_CTRL	0x00
#define RNR_REG_GEN_CFG		0x30

/* Default dpi_params values from the 4.1.51 6858 vendor configuration. */
#define XRD_QM_DS_DEFAULT	96
#define XRD_QM_US_DEFAULT	128
#define XRD_QM_SVC_DEFAULT	0

static int stage = 0;
module_param(stage, int, 0444);
MODULE_PARM_DESC(stage, "0=read-only precheck (default), 1=sw remap, 2=BPCM power/reset, 3=full data_path_init");

static bool enable_writes;
module_param(enable_writes, bool, 0444);
MODULE_PARM_DESC(enable_writes, "Must be 1 for stage 2/3 hardware writes (default 0)");

/* Support exports (old bcm_support_probe.ko has these, but not bcm_pmc_xrdp_init). */
extern int BcmMemReserveGetByName(char *name, void **addr, unsigned int *size);
extern int bcm_misc_xfi_port_get(void);
extern uintptr_t bcm_io_block_virt_base_get(uint32_t block_index, uint32_t phys_base);
extern void remap_ru_block_single(uint32_t block_index, ru_block_rec *ru_block, uint32_t phys_base);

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

struct xrdp_m2_ctx {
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

static struct xrdp_m2_ctx ctx;

static void probe_pll_freq(void)
{
	u32 ch01 = 0, ndiv = 0, pdiv = 0;
	unsigned int freq = 0;
	unsigned long fret;
	int r0, r1, r2;

	r0 = ReadBPCMRegister(PMB_ADDR_RDPPLL, 0x0b, &ch01);
	r1 = ReadBPCMRegister(PMB_ADDR_RDPPLL, 0x11, &ndiv);
	r2 = ReadBPCMRegister(PMB_ADDR_RDPPLL, 0x12, &pdiv);
	pr_info("xrdp_m2: RDPPLL dev=%#x ch01_cfg=%#010x(ret=%d) decndiv=%#010x(ret=%d) decpdiv=%#010x(ret=%d)\n",
		PMB_ADDR_RDPPLL, ch01, r0, ndiv, r1, pdiv, r2);

	fret = get_rdp_freq(&freq);
	pr_info("xrdp_m2: get_rdp_freq ret=%lu rdp_freq=%u MHz\n", fret, freq);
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
		pr_warn("xrdp_m2: PMB(%#x) capabilities read failed: %d\n", dev, ret);
		return ret;
	}
	nz = cap & 0xff;
	if (nz < 1 || nz > BPCM_MAX_ZONES)
		nz = 1;
	ret = ReadBPCMRegister(dev, BPCM_REG_SR_CONTROL, &sr);
	if (verbose || ret)
		pr_info("xrdp_m2: PMB(%#x) capabilities=%#010x zones=%u sr_control=%#010x(ret=%d)\n",
			dev, cap, nz, sr, ret);
	if (ret)
		return ret;

	for (i = 0; i < nz; i++) {
		int off = BPCM_REG_ZONE(i);

		ret = ReadBPCMRegister(dev, off, &ctrl);
		if (ret) {
			pr_warn("xrdp_m2: PMB(%#x) zone%u read failed: %d\n", dev, i, ret);
			return ret;
		}
		if (!(ctrl & ZONE_CTL_PWR_ON_STATE))
			on = false;
		if (verbose)
			pr_info("xrdp_m2: PMB(%#x) zone%u ctrl=%#010x pwr_on=%u pwr_off=%u\n",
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
	pr_info("xrdp_m2: BPCM summary bpcm_ok=%d all_zones_on=%d\n",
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
	pr_info("xrdp_m2: reserve fpm_pool ret=%d va=%px size=%u (%#x)\n",
		ret, ctx.fpm_va, ctx.fpm_size, ctx.fpm_size);

	strscpy(key, "rnr_tbls", sizeof(key));
	ret = BcmMemReserveGetByName(key, &ctx.rnr_va, &ctx.rnr_size);
	pr_info("xrdp_m2: reserve rnr_tbls ret=%d va=%px size=%u (%#x)\n",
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

	pr_info("xrdp_m2: XRDP idx=%d phys=%#lx size=%#x virt=%#lx map_ok=%d\n",
		XRDP_IDX, (unsigned long)XRDP_PHYS_BASE,
		bcm_io_blocks[XRDP_IDX].size, ctx.xrdp_virt, ctx.map_ok);
	pr_info("xrdp_m2: WANBBH idx=%d phys=%#lx size=%#x virt=%#lx map_ok=%d\n",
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

	pr_info("xrdp_m2: dpi_params mtu=%u headroom=%u bcmsw_tag=%d runner_freq=%u fpm_buf_size=%u\n",
		d->mtu_size, d->headroom_size, (int)d->bcmsw_tag, d->runner_freq,
		d->fpm_buf_size);
	pr_info("xrdp_m2: dpi_params queues ds=%u us=%u svc=%u iptv=%d arl=%d xfi=%d wan_bbh=%u\n",
		d->number_of_ds_queues, d->number_of_us_queues,
		d->number_of_service_queues, (int)d->iptv_table_size,
		(int)d->arl_table_size, d->xfi_port, d->bbh_id_gbe_wan);
	pr_info("xrdp_m2: dpi_params fpm=%px rnr_tbls=%px (fpm tokens need %u bytes, have %u)\n",
		d->rdp_ddr_pkt_base_virt, d->rdp_ddr_rnr_tables_base_virt,
		d->fpm_buf_size * TOTAL_FPM_TOKENS, fpm_size);

	if (!ctx.freq_ok || !ctx.reserves_ok || !ctx.map_ok)
		return -ENODEV;
	if (fpm_size < d->fpm_buf_size * TOTAL_FPM_TOKENS) {
		pr_err("xrdp_m2: fpm pool too small for selected buffer size\n");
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

		pr_info("xrdp_m2: ru %-10s n=%u phys=%#lx %s=%#lx\n",
			b->name, b->addr_count, a0,
			mapped ? "virt" : "plan", plan);
	}
	pr_info("xrdp_m2: ru BBH_RX     n=%u lan0=%#lx pon=%#lx\n",
		BBH_RX_BLOCK.addr_count, BBH_RX_ADDRS[0], BBH_RX_ADDRS[BBH_ID_PON]);
	pr_info("xrdp_m2: ru BBH_TX     n=%u lan0=%#lx pon=%#lx\n",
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
	pr_info("xrdp_m2: remap virt_base XRDP=%#lx WANBBH=%#lx\n", xb, wb);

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
		pr_info("xrdp_m2: remap %-10s %#lx -> %#lx\n",
			b->name, before, b->addr[0]);
		if (!block_is_mapped(b)) {
			pr_err("xrdp_m2: remap %s produced %#lx outside XRDP window\n",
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
		pr_err("xrdp_m2: BBH LAN addresses were not remapped\n");
		return -EIO;
	}
	if (!ctx.wan_map_ok)
		pr_warn("xrdp_m2: WANBBH is not mapped; BBH_ID_PON left physical (unused by data_path_init)\n");
	pr_info("xrdp_m2: BBH lan0 rx=%#lx tx=%#lx pon rx=%#lx tx=%#lx\n",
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
		pr_info("xrdp_m2: RNR readback (%s) skipped (map_ok=%d powered=%d)\n",
			tag, ctx.map_ok, ctx.powered);
		return;
	}
	for (i = 0; i < ARRAY_SIZE(cores); i++) {
		unsigned int c = cores[i];
		void __iomem *p = (void __iomem *)rnr_regs_virt(c);
		u32 gctl = readl(p + RNR_REG_GLOBAL_CTRL);
		u32 gcfg = readl(p + RNR_REG_GEN_CFG);

		pr_info("xrdp_m2: RNR[%02u] %s global_ctrl=%#010x gen_cfg=%#010x\n",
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
		pr_warn("xrdp_m2: PMB(%#x) capabilities read failed: %d\n", dev, ret);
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
			pr_info("xrdp_m2: PMB(%#x) zone%u already pwr_on ctrl=%#010x\n",
				dev, i, ctrl);
			continue;
		}
		value = ctrl;
		value &= ~ZONE_CTL_PWR_DN_REQ;
		value |= ZONE_CTL_DPG_CTL_EN | ZONE_CTL_PWR_UP_REQ |
			 ZONE_CTL_MEM_PWR_CTL_EN | ZONE_CTL_BLK_RESET_ASSERT;
		pr_info("xrdp_m2: PMB(%#x) zone%u power ctrl %#010x -> %#010x\n",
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
			pr_info("xrdp_m2: all PMB zones powered after %d polls\n",
				polls);
			return 0;
		}
		usleep_range(500, 1000);
	}
	pr_err("xrdp_m2: PMB zones did not report PWR_ON within 400 polls\n");
	return -ETIMEDOUT;
}

static int bpcm_sr_clear(u16 dev)
{
	u32 reg = 0;
	int ret;

	ret = ReadBPCMRegister(dev, BPCM_REG_SR_CONTROL, &reg);
	if (ret)
		return ret;
	ret = WriteBPCMRegister(dev, BPCM_REG_SR_CONTROL, reg & 0xffffff00);
	pr_info("xrdp_m2: PMB(%#x) sr_control %#010x -> %#010x (clear, ret=%d)\n",
		dev, reg, reg & 0xffffff00, ret);
	return ret;
}

static int bpcm_sr_release(u16 dev)
{
	u32 reg = 0;
	int ret;

	ret = ReadBPCMRegister(dev, BPCM_REG_SR_CONTROL, &reg);
	if (ret)
		return ret;
	ret = WriteBPCMRegister(dev, BPCM_REG_SR_CONTROL, reg | 0xff);
	pr_info("xrdp_m2: PMB(%#x) sr_control %#010x -> %#010x (release, ret=%d)\n",
		dev, reg, reg | 0xff, ret);
	return ret;
}

/* Vendor pmc_xrdp.c sequence: power all, clear all resets, release all, credits. */
static int xrdp_power_reset(bool do_readback)
{
	unsigned int zones[ARRAY_SIZE(xrdp_pmb_devs)] = { 0 };
	int i, ret, status = 0;

	for (i = 0; i < ARRAY_SIZE(xrdp_pmb_devs); i++) {
		ret = bpcm_power_on_device(xrdp_pmb_devs[i], &zones[i]);
		if (ret) {
			pr_err("xrdp_m2: power-on PMB(%#x) failed: %d\n",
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
			pr_err("xrdp_m2: sr clear PMB(%#x) failed: %d\n",
				xrdp_pmb_devs[i], ret);
			status |= ret;
		}
	}
	if (status)
		return status;

	for (i = 0; i < ARRAY_SIZE(xrdp_pmb_devs); i++) {
		ret = bpcm_sr_release(xrdp_pmb_devs[i]);
		if (ret) {
			pr_err("xrdp_m2: sr release PMB(%#x) failed: %d\n",
				xrdp_pmb_devs[i], ret);
			status |= ret;
		}
	}
	if (status)
		return status;

	for (i = 0; i < 4; i++) {
		MST_PORT_NODE node = MST_PORT_NODE_RQ0 + i;

		ret = ubus_master_set_token_credits(node, 20, 1);
		pr_info("xrdp_m2: UBUS RQ%d token20 credits=1 ret=%d\n", i, ret);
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
	pr_info("xrdp_m2: XRDP/QM/Runner-quad power + reset release + VPB credits done\n");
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

static int run_stage3(void)
{
	int rc, ret;

	if (!ctx.dpi_ok) {
		pr_err("xrdp_m2: stage3 precheck failed (freq=%d reserves=%d map=%d)\n",
			ctx.freq_ok, ctx.reserves_ok, ctx.map_ok);
		return -ENODEV;
	}
	ret = xrdp_power_reset(false);
	if (ret) {
		pr_err("xrdp_m2: stage3 power/reset failed: %d; NOT calling data_path_init\n",
			ret);
		return ret;
	}
	ret = remap_ru_blocks_m2();
	if (ret) {
		pr_err("xrdp_m2: stage3 remap failed: %d; NOT calling data_path_init\n",
			ret);
		return ret;
	}
	pr_info("xrdp_m2: stage3: calling data_path_init (first XRDP datapath writes)\n");
	rc = data_path_init(&ctx.dpi);
	pr_info("xrdp_m2: stage3: data_path_init returned %d\n", rc);
	if (rc)
		return -EIO;

	rc = ag_drv_rnr_quad_ext_flowctrl_config_token_val_set(0,
						   DECODE_CFG_PID_MEMC, 8);
	pr_info("xrdp_m2: stage3: rnr_quad ext token cfg rc=%d\n", (int)rc);
	ret = ubus_master_set_token_credits(MST_PORT_NODE_RQ0,
					    DECODE_CFG_PID_MEMC, 8);
	pr_info("xrdp_m2: stage3: UBUS RQ0 MEMC token8 ret=%d\n", ret);
	rnr_readback("post-datapath");
	if (rc || ret) {
		pr_err("xrdp_m2: stage3 post-init credits failed (ag=0x%x ubus=%d)\n",
			(int)rc, ret);
		return -EIO;
	}
	pr_info("xrdp_m2: stage3 complete: data_path_init + token credits OK\n");
	return 0;
}

static int __init xrdp_m2_probe_init(void)
{
	int ret;

	pr_info("xrdp_m2: %s loaded (kernel %s, gcc %s) stage=%d enable_writes=%d\n",
		XRD_M2_VERSION, UTS_RELEASE, __VERSION__, stage, enable_writes);

	if (stage < 0 || stage > 3) {
		pr_err("xrdp_m2: invalid stage=%d (expected 0..3)\n", stage);
		return -EINVAL;
	}
	if (stage >= 2 && !enable_writes) {
		pr_err("xrdp_m2: stage=%d requires enable_writes=1; refusing to write hardware\n",
			stage);
		return -EPERM;
	}

	precheck_all();

	switch (stage) {
	case 0:
		pr_info("xrdp_m2: stage0 read-only precheck complete (no register writes)\n");
		return 0;
	case 1:
		if (!ctx.map_ok)
			return -ENODEV;
		ret = remap_ru_blocks_m2();
		if (ret)
			return ret;
		pr_info("xrdp_m2: stage1 software remap complete (no register writes)\n");
		return 0;
	case 2:
		if (!ctx.bpcm_ok)
			return -ENODEV;
		ret = xrdp_power_reset(true);
		if (ret)
			return ret;
		pr_info("xrdp_m2: stage2 power/reset complete\n");
		return 0;
	case 3:
		return run_stage3();
	default:
		return -EINVAL;
	}
}

static void __exit xrdp_m2_probe_exit(void)
{
	pr_info("xrdp_m2: unloaded stage=%d; hardware writes are NOT rolled back (reboot/power-cycle to restore CFE state)\n",
		stage);
}

module_init(xrdp_m2_probe_init);
module_exit(xrdp_m2_probe_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("BGW320 mainline port");
MODULE_DESCRIPTION("Staged M2 XRDP/RDD bring-up probe (default read-only)");
MODULE_VERSION(XRD_M2_VERSION);
MODULE_SOFTDEP("pre: bcm_support_probe bdmf_probe");
