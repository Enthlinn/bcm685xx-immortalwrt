// SPDX-License-Identifier: GPL-2.0
/*
 * Read-only XRDP/LPORT diagnostic dump for M7 RX investigation.
 * Does not write any hardware register.
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/io.h>
#include <linux/moduleparam.h>

static unsigned int ports = 0xf;
module_param(ports, uint, 0444);
MODULE_PARM_DESC(ports, "bitmask of LPORT ports to dump (default 0xf)");

static const unsigned long xlmac_addrs[8] = {
	0x80138000, 0x80138400, 0x80138800, 0x80138c00,
	0x8013a000, 0x8013a400, 0x8013a800, 0x8013ac00,
};
static const unsigned long xlmac_conf_addrs[2] = { 0x8013d000, 0x8013d200 };
static const unsigned long mib_addrs[8] = {
	0x80139000, 0x80139400, 0x80139800, 0x80139c00,
	0x8013b000, 0x8013b400, 0x8013b800, 0x8013bc00,
};
static const unsigned long mib_conf_addrs[2] = { 0x8013d100, 0x8013d300 };

static const unsigned long xlif_addrs[8] = {
	0x82d2b000, 0x82d2b200, 0x82d2b400, 0x82d2b600,
	0x82d2b800, 0x82d2ba00, 0x82d2bc00, 0x82d2be00,
};
static const unsigned long bbh_rx_addrs[8] = {
	0x82d02000, 0x82d06000, 0x82d0a000, 0x82d0e000,
	0x82d12000, 0x82d16000, 0x82d1a000, 0x82d1e000,
};
static const unsigned long rnr_addrs[4] = {
	0x82288000, 0x82388000, 0x82488000, 0x82588000,
};

#define RNR_DESC_TABLE_CORE1	0x82223000UL
#define RNR_FEED_DESC_CORE1	0x822215e0UL
#define RNR_FEED_THRESH_CORE1	0x8222146cUL

static u64 ind_read64(void __iomem *port_base, unsigned long port_off,
		      void __iomem *conf_base)
{
	u32 lo, hi;

	lo = readl(port_base + port_off);
	hi = readl(conf_base + 0x4); /* DIR_ACC_DATA_READ holding */
	return ((u64)hi << 32) | lo;
}

static int __init diag_init(void)
{
	void __iomem *base;
	int i;

	pr_info("xrdp_diag: start ports=0x%x (read-only)\n", ports);

	/* XLIF_RX_IF blocks 0..7 */
	base = ioremap(xlif_addrs[0], 0x2000);
	if (base) {
		for (i = 0; i < 8; i++) {
			void __iomem *b = base + i * 0x200;
			u32 dis = readl(b + 0x0);
			u32 oflw = readl(b + 0x4);
			u32 err = readl(b + 0x8);
			pr_info("xrdp_diag: XLIF_RX_IF[%d] if_dis=0x%08x(bit0=%u) oflw=0x%08x(bit0=%u) err=0x%08x(bit0=%u)\n",
				i, dis, dis & 1, oflw, oflw & 1, err, err & 1);
		}
		iounmap(base);
	} else {
		pr_err("xrdp_diag: ioremap xlif failed\n");
	}

	/* BBH_RX lan blocks 0..7: enable (0x3c) and clock gate (0x78) */
	for (i = 0; i < 8; i++) {
		void __iomem *b = ioremap(bbh_rx_addrs[i], 0x1000);
		u32 en;

		if (!b) {
			pr_err("xrdp_diag: ioremap bbh[%d] failed\n", i);
			continue;
		}
		en = readl(b + 0x3c);
		pr_info("xrdp_diag: BBH_RX[%d] enable(0x3c)=0x%08x(pkten=%u sbpmen=%u) clkgate(0x78)=0x%08x\n",
			i, en, en & 1, (en >> 1) & 1, readl(b + 0x78));
		if (i == 0 || i == 4) {
			pr_info("xrdp_diag: BBH_RX[%d] bbcfg(0x0)=0x%08x dispviq(0x4)=0x%08x exclqcfg(0x18)=0x%08x sdmaaddr(0x1c)=0x%08x sdmacfg(0x20)=0x%08x\n",
				i, readl(b + 0x0), readl(b + 0x4), readl(b + 0x18), readl(b + 0x1c), readl(b + 0x20));
			pr_info("xrdp_diag: BBH_RX[%d] minpkt0(0x24)=0x%08x maxpkt0(0x28)=0x%08x maxpkt1(0x2c)=0x%08x sop(0x30)=0x%08x flowctl(0x34)=0x%08x crcomitdis(0x38)=0x%08x\n",
				i, readl(b + 0x24), readl(b + 0x28), readl(b + 0x2c), readl(b + 0x30), readl(b + 0x34), readl(b + 0x38));
			pr_info("xrdp_diag: BBH_RX[%d] perflowth(0x44)=0x%08x macmode(0x60)=0x%08x sbpmcfg(0x64)=0x%08x rxdbgsel(0x6c)=0x%08x decoder(0x70)=0x%08x noneth(0x74)=0x%08x\n",
				i, readl(b + 0x44), readl(b + 0x60), readl(b + 0x64), readl(b + 0x6c), readl(b + 0x70), readl(b + 0x74));
		}
		/* PM counters are 32-bit and clear on read (all flows). */
		pr_info("xrdp_diag: BBH_RX[%d] PM inpkt=%u thirdflow=%u sopasop=%u tooshort=%u toolong=%u crcerr=%u encrypterr=%u dispcong=%u nosbpmsbn=%u nosdmacd=%u\n",
			i, readl(b + 0x100), readl(b + 0x104), readl(b + 0x108), readl(b + 0x10c),
			readl(b + 0x110), readl(b + 0x114), readl(b + 0x118), readl(b + 0x11c),
			readl(b + 0x124), readl(b + 0x12c));
		pr_info("xrdp_diag: BBH_RX[%d] PM2 ploam=%u ploam_crc=%u ploam_disp=%u ploam_nosbpm=%u ploam_nosdma=%u epontype=%u runter=%u dropstatus(0x2a4)=0x%08x\n",
			i, readl(b + 0x130), readl(b + 0x134), readl(b + 0x138), readl(b + 0x13c),
			readl(b + 0x140), readl(b + 0x144), readl(b + 0x148), readl(b + 0x2a4));
		iounmap(b);
	}

	for (i = 0; i < 8; i++) {
		void __iomem *xb, *xc, *mb, *mc;
		u32 ctrl, rxctrl, rxmax;

		if (!(ports & (1U << i)))
			continue;
		xb = ioremap(xlmac_addrs[i], 0x100);
		xc = ioremap(xlmac_conf_addrs[i >> 2], 0x100);
		mb = ioremap(mib_addrs[i], 0x200);
		mc = ioremap(mib_conf_addrs[i >> 2], 0x100);
		if (!xb || !xc || !mb || !mc) {
			pr_err("xrdp_diag: port %d ioremap failed\n", i);
			goto next_port;
		}
		ctrl = readl(xb + 0x0);
		rxctrl = readl(xb + 0x30);
		rxmax = (u32)ind_read64(xb, 0x40, xc) & 0x3fff;
		pr_info("xrdp_diag: XLMAC[%d] ctrl(0)=0x%08x(rx_en=%u tx_en=%u) rx_ctrl(0x30)=0x%08x rx_max_size=0x%x(%u)\n",
			i, ctrl, (ctrl >> 1) & 1, ctrl & 1, rxctrl, rxmax, rxmax);
		pr_info("xrdp_diag: MIB[%d] grxpkt=%llu grxok=%llu grxuca=%llu grxmca=%llu grxbca=%llu grxfcs=%llu\n",
			i, ind_read64(mb, 0x58, mc), ind_read64(mb, 0x110, mc),
			ind_read64(mb, 0x60, mc), ind_read64(mb, 0x68, mc),
			ind_read64(mb, 0x70, mc), ind_read64(mb, 0x78, mc));
		pr_info("xrdp_diag: MIB[%d] grxflr=%llu grxovr=%llu grxtrfu=%llu grxund=%llu grxfrg=%llu maxpkt_conf=0x%08x\n",
			i, ind_read64(mb, 0xb8, mc), ind_read64(mb, 0xd0, mc),
			ind_read64(mb, 0x108, mc), ind_read64(mb, 0x1b0, mc),
			ind_read64(mb, 0x1b8, mc),
			readl(mc + 0x28 + 4 * (i & 3)));
next_port:
		if (xb) iounmap(xb);
		if (xc) iounmap(xc);
		if (mb) iounmap(mb);
		if (mc) iounmap(mc);
	}

	/* RNR powersave readback */
	for (i = 0; i < 4; i++) {
		void __iomem *rb = ioremap(rnr_addrs[i], 0x1000);
		if (!rb)
			continue;
		pr_info("xrdp_diag: RNR[%d] base=0x%lx powersave(0x570)=0x%08x\n",
			i, rnr_addrs[i], readl(rb + 0x570));
		iounmap(rb);
	}

	/* RNR core1 RDD ring descriptor table: ring0 (data) and ring16 (feed) */
	base = ioremap(RNR_DESC_TABLE_CORE1, 0x200);
	if (base) {
		pr_info("xrdp_diag: RDD_CORE1_DESC ring0 @%lx: %08x %08x %08x %08x\n",
			RNR_DESC_TABLE_CORE1,
			readl(base + 0x0), readl(base + 0x4),
			readl(base + 0x8), readl(base + 0xc));
		iounmap(base);
	} else {
		pr_err("xrdp_diag: ioremap rnr desc table failed\n");
	}
	/* Feed ring descriptor/threshold live in separate RDD tables (core1). */
	base = ioremap(RNR_FEED_DESC_CORE1, 0x100);
	if (base) {
		pr_info("xrdp_diag: RDD_FEED_DESC @%lx: %08x %08x %08x %08x\n",
			RNR_FEED_DESC_CORE1, readl(base + 0x0), readl(base + 0x4),
			readl(base + 0x8), readl(base + 0xc));
		iounmap(base);
	} else {
		pr_err("xrdp_diag: ioremap feed desc failed\n");
	}
	base = ioremap(RNR_FEED_THRESH_CORE1, 0x40);
	if (base) {
		pr_info("xrdp_diag: RDD_FEED_THRESH @%lx: %08x\n",
			RNR_FEED_THRESH_CORE1, readl(base + 0x0));
		iounmap(base);
	} else {
		pr_err("xrdp_diag: ioremap feed thresh failed\n");
	}

	/* QM CPU_RX queue (256) state: enable ctrl, counters, RAM flags, group3, DQM. */
	base = ioremap(0x82100000, 0x5000);
	if (base) {
		static const unsigned int qs[] = { 0, 95, 96, 224, 256, 257, 258, 267, 268 };
		unsigned int k;

		pr_info("xrdp_diag: QM en_ctl(0)=0x%08x flow_ctrl_rnr(0x110)=0x%08x\n",
			readl(base + 0x0), readl(base + 0x110));
		for (k = 0; k < 9; k++) {
			unsigned int o = 0x300 + 16 * k;
			pr_info("xrdp_diag: QM grp%u rnr(0x%x)=0x%08x qcfg(0x%x)=0x%08x pdfifo(0x%x)=0x%08x upd(0x%x)=0x%08x\n",
				k, o, readl(base + o), o + 4, readl(base + o + 4),
				o + 8, readl(base + o + 8), o + 12, readl(base + o + 12));
		}
		for (k = 0; k < ARRAY_SIZE(qs); k++) {
			unsigned int q = qs[k];
			u32 ctx = readl(base + 0x800 + 4 * q);
			u32 tv0 = readl(base + 0x2000 + 8 * q);
			u32 tv1 = readl(base + 0x2004 + 8 * q);
			u32 dv0 = readl(base + 0x3000 + 8 * q);
			u32 dv1 = readl(base + 0x3004 + 8 * q);
			u32 dr0 = readl(base + 0x4000 + 8 * q);
			u32 dr1 = readl(base + 0x4004 + 8 * q);
			pr_info("xrdp_diag: QM q%u ctx(0x%x)=0x%08x valid=%u/%u dqm_valid=%u/%u drop=%u/%u\n",
				q, 0x800 + 4 * q, ctx, tv0, tv1, dv0, dv1, dr0, dr1);
		}
		for (k = 0; k < 4; k++) {
			unsigned int q = k ? (k == 1 ? 256 : (k == 2 ? 267 : 268)) : 0;
			unsigned int wi = q / 32;
			u32 f = readl(base + 0x40 + 4 * wi);
			u32 ne = readl(base + 0x70 + 4 * wi);
			u32 pr = readl(base + 0xa0 + 4 * wi);
			unsigned int bit = q & 31;
			pr_info("xrdp_diag: QM flags q%u wi=%u bit=%u full(0x%x)=0x%08x(%u) notempty(0x%x)=0x%08x(%u) popready(0x%x)=0x%08x(%u)\n",
				q, wi, bit, 0x40 + 4 * wi, f, (f >> bit) & 1,
				0x70 + 4 * wi, ne, (ne >> bit) & 1,
				0xa0 + 4 * wi, pr, (pr >> bit) & 1);
		}
		iounmap(base);
	} else {
		pr_err("xrdp_diag: ioremap QM failed\n");
	}

	/* DQM globals and per-queue config for q0/q256. */
	base = ioremap(0x82180000, 0x5000);
	if (base) {
		unsigned long d = 0x4c;

		pr_info("xrdp_diag: DQM irq_sts(0x4)=0x%08x irq_msk(0x8)=0x%08x tokens(0x18)=0x%08x pushed(0x1c)=0x%08x popped(0x20)=0x%08x status(0x7b4)=0x%08x\n",
			readl(base + d + 0x4), readl(base + d + 0x8),
			readl(base + d + 0x18), readl(base + d + 0x1c),
			readl(base + d + 0x20), readl(base + d + 0x7b4));
		pr_info("xrdp_diag: DQM q256 size(0x4000)=0x%08x cfga(0x4004)=0x%08x cfgb(0x4008)=0x%08x\n",
			readl(base + 0x4000), readl(base + 0x4004), readl(base + 0x4008));
		pr_info("xrdp_diag: DQM q267 size(0x4160)=0x%08x cfga=0x%08x cfgb=0x%08x\n",
			readl(base + 0x4160), readl(base + 0x4164), readl(base + 0x4168));
		pr_info("xrdp_diag: DQM q268 size(0x4180)=0x%08x cfga=0x%08x cfgb=0x%08x pushtok=0x%08x poptok=0x%08x\n",
			readl(base + 0x4180), readl(base + 0x4184), readl(base + 0x4188),
			readl(base + 0x4190), readl(base + 0x4198));
		pr_info("xrdp_diag: DQM q0 size=0x%08x cfga=0x%08x cfgb=0x%08x\n",
			readl(base + 0x2000), readl(base + 0x2004), readl(base + 0x2008));
		iounmap(base);
	} else {
		pr_err("xrdp_diag: ioremap DQM failed\n");
	}

	/* RNR core1 CPU_RX / CPU_RX_COPY context: intr addr, credit/PD/update FIFOs. */
	base = ioremap(0x82220000UL, 0x4000);
	if (base) {
		pr_info("xrdp_diag: CORE1_CPU_RX @13c8=%08x %08x @13f0(credit)=%08x %08x %08x\n",
			readl(base + 0x13c8), readl(base + 0x13cc),
			readl(base + 0x13f0), readl(base + 0x13f4), readl(base + 0x13f8));
		pr_info("xrdp_diag: CORE1_MISC @13d0=%08x %08x @13ec=%08x %08x @146c=%08x\n",
			readl(base + 0x13d0), readl(base + 0x13d4),
			readl(base + 0x13ec), readl(base + 0x13f0), readl(base + 0x146c));
		pr_info("xrdp_diag: CORE1_UPD @1540=%08x %08x %08x %08x\n",
			readl(base + 0x1540), readl(base + 0x1544), readl(base + 0x1548), readl(base + 0x154c));
		pr_info("xrdp_diag: CORE1_FEED @15e0=%08x %08x %08x %08x\n",
			readl(base + 0x15e0), readl(base + 0x15e4), readl(base + 0x15e8), readl(base + 0x15ec));
		pr_info("xrdp_diag: CORE1_SCRATCH @15f0=%08x %08x %08x %08x\n",
			readl(base + 0x15f0), readl(base + 0x15f4), readl(base + 0x15f8), readl(base + 0x15fc));
		pr_info("xrdp_diag: CORE1_RX_PD @1740=%08x %08x %08x %08x\n",
			readl(base + 0x1740), readl(base + 0x1744), readl(base + 0x1748), readl(base + 0x174c));
		pr_info("xrdp_diag: CORE1_COPY_PD @1480=%08x %08x %08x %08x %08x %08x %08x %08x\n",
			readl(base + 0x1480), readl(base + 0x1484), readl(base + 0x1488), readl(base + 0x148c),
			readl(base + 0x1490), readl(base + 0x1494), readl(base + 0x1498), readl(base + 0x149c));
		pr_info("xrdp_diag: CORE1_COPY_UPD @16c0=%08x %08x %08x %08x %08x %08x %08x %08x\n",
			readl(base + 0x16c0), readl(base + 0x16c4), readl(base + 0x16c8), readl(base + 0x16cc),
			readl(base + 0x16d0), readl(base + 0x16d4), readl(base + 0x16d8), readl(base + 0x16dc));
		pr_info("xrdp_diag: CORE1_COPY_SCRATCH @1678=%08x %08x\n", readl(base + 0x1678), readl(base + 0x167c));
		iounmap(base);
	} else {
		pr_err("xrdp_diag: ioremap core1 misc failed\n");
	}

	/* RNR core1 context: 32 words (128B) per thread, every 4th word skipped on write. */
	base = ioremap(0x82238000UL, 0x800);
	if (base) {
		unsigned int t, w;
		for (t = 0; t < 16; t++) {
			if (t == 1 || t == 2 || t == 13 || t == 14) {
				pr_info("xrdp_diag: CORE1_CTX t%u:", t);
				for (w = 0; w < 32; w++)
					pr_cont(" %08x", readl(base + t * 0x80 + w * 4));
				pr_cont("\n");
			}
		}
		pr_info("xrdp_diag: CORE1_CTX_KEYS t0..15 slots 4/5/8/10:");
		for (t = 0; t < 16; t++)
			pr_cont(" t%u=%08x/%08x/%08x/%08x", t,
				readl(base + t * 0x80 + 4 * 4), readl(base + t * 0x80 + 5 * 4),
				readl(base + t * 0x80 + 8 * 4), readl(base + t * 0x80 + 10 * 4));
		pr_cont("\n");
		iounmap(base);
	} else {
		pr_err("xrdp_diag: ioremap core1 ctx failed\n");
	}

	/* RNR registers for all 16 cores. */
	for (i = 0; i < 16; i++) {
		unsigned long pa = 0x82280000UL + (i >> 2) * 0x100000UL + (i & 3) * 0x1000UL;
		void __iomem *rb = ioremap(pa, 0x1000);

		if (!rb) {
			pr_err("xrdp_diag: ioremap rnr[%d] failed\n", i);
			continue;
		}
		pr_info("xrdp_diag: RNRC[%d] @%lx gctl(0)=0x%08x wake(4)=0x%08x ictl(8)=0x%08x imsk(c)=0x%08x gcfg(30)=0x%08x pcs(5c)=0x%08x idle(c8)=0x%08x\n",
			i, pa, readl(rb + 0x0), readl(rb + 0x4), readl(rb + 0x8),
			readl(rb + 0xc), readl(rb + 0x30), readl(rb + 0x5c),
			readl(rb + 0xc8));
		iounmap(rb);
	}

	/* Dispatcher rnr_dsptch_addr[0..15] and BAC_IF clock gates (read-only). */
	base = ioremap(0x82d20000, 0x1000);
	if (base) {
		for (i = 0; i < 16; i++) {
			u32 v = readl(base + 0x480 + 4 * i);
			pr_info("xrdp_diag: DS rnr_dsptch[%d] raw=0x%08x base=0x%x off=0x%x\n",
				i, v, v & 0xffff, (v >> 16) & 0xffff);
		}
		iounmap(base);
	} else {
		pr_err("xrdp_diag: ioremap DSPTCHR failed\n");
	}
	for (i = 0; i < 5; i++) {
		unsigned long pa = 0x82e40000 + i * 0x1000;
		void __iomem *bb = ioremap(pa, 0x100);

		if (!bb)
			continue;
		pr_info("xrdp_diag: BAC_IF[%d] @%lx clkgate(0xc)=0x%08x\n",
			i, pa, readl(bb + 0xc));
		iounmap(bb);
	}

	/* CNPL VARIOUS counters (group 4, 256 x 2B). Reads via SW_CMD/SW_CNT_RD. */
	base = ioremap(0x82e48000, 0x5000);
	if (base) {
		static u16 cnt[256];
		unsigned int s, w, to;
		int ok = 1;

		memset(cnt, 0, sizeof(cnt));
		for (s = 0; s < 256; s += 16) {
			u32 cmd = (1u << 30) | (4u << 26) | (s << 12) | (16u << 4);
			u32 st = 1;

			writel(cmd, base + 0x4300);
			for (to = 0; to < 0xffff; to++) {
				st = readl(base + 0x4304) & 1;
				if (!st)
					break;
			}
			if (st) {
				pr_err("xrdp_diag: CNPL read timeout at %u stat=0x%08x\n",
				       s, readl(base + 0x4304));
				ok = 0;
				continue;
			}
			for (w = 0; w < 8; w++) {
				u32 v = readl(base + 0x4320 + 4 * w);
				cnt[s + 2 * w] = v >> 16;
				cnt[s + 2 * w + 1] = v & 0xffff;
			}
		}
		if (ok) {
			pr_info("xrdp_diag: CNPL VARIOUS nonzero:");
			for (i = 0; i < 256; i++)
				if (cnt[i])
					pr_cont(" [%d]=%u", i, cnt[i]);
			pr_cont("\n");
			pr_info("xrdp_diag: CNPL key: 5=%u 6=%u 7=%u 17=%u 18=%u 19=%u 20=%u 21=%u 22=%u 23=%u 72=%u 75=%u 76=%u 77=%u 78=%u 79=%u 80=%u 81=%u 82=%u 83=%u 84=%u\n",
				cnt[5], cnt[6], cnt[7], cnt[17], cnt[18], cnt[19],
				cnt[20], cnt[21], cnt[22], cnt[23], cnt[72], cnt[75],
				cnt[76], cnt[77], cnt[78], cnt[79], cnt[80], cnt[81],
				cnt[82], cnt[83], cnt[84]);
		}
		iounmap(base);
	} else {
		pr_err("xrdp_diag: ioremap CNPL failed\n");
	}

	pr_info("xrdp_diag: done\n");
	return 0;
}

static void __exit diag_exit(void)
{
	pr_info("xrdp_diag: unloaded\n");
}

module_init(diag_init);
module_exit(diag_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Read-only XRDP/LPORT register diagnostic dump");
