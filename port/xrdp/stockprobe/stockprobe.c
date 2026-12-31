// SPDX-License-Identifier: GPL-2.0
/* Read-only stock oracle probe for M7 RX-copy / dispatcher comparison. No writes. */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/io.h>
#include <linux/delay.h>
#include <linux/moduleparam.h>

static char *tag = "snap";
module_param(tag, charp, 0444);

static inline u32 r32(void __iomem *p, unsigned long off)
{
	return readl(p + off);
}

static void probe_dispatcher(void)
{
	void __iomem *d = ioremap(0x82d20000UL, 0x800);
	u32 reord, vq_en, bbcfg, qdest, crdt, lim, sz, coh, cng, dly, ndly;
	u32 dest, bb, trgt, credit, cmn_max, gurntd, qsize, coh_en, coh_cnt;
	u32 frst, scnd, hyst;

	if (!d) { pr_err("xrdp_stockprobe: [%s] ioremap DIS failed\n", tag); return; }
	reord = r32(d, 0x0); vq_en = r32(d, 0x4); bbcfg = r32(d, 0x8);
	qdest = r32(d, 0x4c0);
	crdt  = r32(d, 0x400 + 4 * 28);
	lim   = r32(d, 0x300 + 4 * 28);
	sz    = r32(d, 0x280 + 4 * 28);
	coh   = r32(d, 0x380 + 4 * 28);
	cng   = r32(d, 0x80  + 4 * 28);
	dly   = r32(d, 0x620);
	ndly  = r32(d, 0x624);

	dest = (qdest >> 28) & 0x1;
	bb = crdt & 0xff;
	trgt = (crdt >> 16) & 0xffff;
	credit = (lim >> 20) & 0xfff;
	cmn_max = lim & 0x3ff;
	gurntd = (lim >> 10) & 0x3ff;
	qsize = sz & 0x3ff;
	coh_en = (coh >> 10) & 0x1;
	coh_cnt = coh & 0x3ff;
	frst = cng & 0xfff;
	scnd = (cng >> 12) & 0xfff;
	hyst = (cng >> 24) & 0xff;

	pr_info("xrdp_stockprobe: [%s] dis gbl raw reord=%08x vq_en=%08x bbcfg=%08x qdest=%08x\n",
		tag, reord, vq_en, bbcfg, qdest);
	pr_info("xrdp_stockprobe: [%s] dis viq28 dest=%u bb=%u target=%#x credit=%u qsize=%u limits=%u/%u coh=%u/%u cngs=%u/%u/%u dly=%u nondeg=%u raw crdt=%08x lim=%08x sz=%08x coh=%08x cng=%08x dly=%08x ndly=%08x\n",
		tag, dest, bb, trgt, credit, qsize, cmn_max, gurntd,
		coh_en, coh_cnt, frst, scnd, hyst,
		(dly >> 28) & 1, (ndly >> 28) & 1,
		crdt, lim, sz, coh, cng, dly, ndly);
	iounmap(d);
}

static void probe_core1_mem(void)
{
	void __iomem *m = ioremap(0x82220000UL, 0x4000);
	unsigned long o;
	int i;

	if (!m) { pr_err("xrdp_stockprobe: [%s] ioremap RNR_MEM1 failed\n", tag); return; }
	pr_info("xrdp_stockprobe: [%s] core1mem 13e0-13fc:", tag);
	for (o = 0x13e0; o < 0x1400; o += 4) pr_cont(" %08x", r32(m, o));
	pr_cont("\n");
	pr_info("xrdp_stockprobe: [%s] core1mem 1460-147c:", tag);
	for (o = 0x1460; o < 0x1480; o += 4) pr_cont(" %08x", r32(m, o));
	pr_cont("\n");
	pr_info("xrdp_stockprobe: [%s] core1mem 1560-157c:", tag);
	for (o = 0x1560; o < 0x1580; o += 4) pr_cont(" %08x", r32(m, o));
	pr_cont("\n");
	pr_info("xrdp_stockprobe: [%s] core1mem 15f0-15fc:", tag);
	for (o = 0x15f0; o < 0x1600; o += 4) pr_cont(" %08x", r32(m, o));
	pr_cont("\n");
	pr_info("xrdp_stockprobe: [%s] core1mem 1670-167c:", tag);
	for (o = 0x1670; o < 0x1680; o += 4) pr_cont(" %08x", r32(m, o));
	pr_cont("\n");
	pr_info("xrdp_stockprobe: [%s] core1mem 16c0-16dc:", tag);
	for (o = 0x16c0; o < 0x16e0; o += 4) pr_cont(" %08x", r32(m, o));
	pr_cont("\n");
	pr_info("xrdp_stockprobe: [%s] core1mem 1480-14bc (4 entries):\n", tag);
	for (i = 0; i < 4; i++) {
		o = 0x1480 + 16 * i;
		pr_info("xrdp_stockprobe: [%s]   copy_pd[%d] +%03lx: %08x %08x %08x %08x\n",
			tag, i, o, r32(m, o), r32(m, o + 4), r32(m, o + 8), r32(m, o + 12));
	}
	pr_info("xrdp_stockprobe: [%s] core1mem 1740-177c (first 4 entries):\n", tag);
	for (i = 0; i < 4; i++) {
		o = 0x1740 + 16 * i;
		pr_info("xrdp_stockprobe: [%s]   pd_fifo[%d] +%03lx: %08x %08x %08x %08x\n",
			tag, i, o, r32(m, o), r32(m, o + 4), r32(m, o + 8), r32(m, o + 12));
	}
	iounmap(m);
}

static void probe_qm_dqm(void)
{
	void __iomem *qm = ioremap(0x82100000UL, 0x5000);
	void __iomem *dq = ioremap(0x82180000UL, 0x5000);
	u32 qctx, v0, v1, dv0, dv1, dr0, dr1, fl, ne, pr, w;

	if (!qm) { pr_err("xrdp_stockprobe: [%s] ioremap QM failed\n", tag); }
	else {
		qctx = r32(qm, 0x800 + 4 * 268);
		v0 = r32(qm, 0x2000 + 8 * 268); v1 = r32(qm, 0x2004 + 8 * 268);
		dv0 = r32(qm, 0x3000 + 8 * 268); dv1 = r32(qm, 0x3004 + 8 * 268);
		dr0 = r32(qm, 0x4000 + 8 * 268); dr1 = r32(qm, 0x4004 + 8 * 268);
		fl = r32(qm, 0x40 + 4 * 8);
		ne = r32(qm, 0x70 + 4 * 8);
		pr = r32(qm, 0xa0 + 4 * 8);
		pr_info("xrdp_stockprobe: [%s] QM en_ctl(0)=%08x flow_ctrl_rnr(110)=%08x ISR(400)=%08x IER(408)=%08x\n",
			tag, r32(qm, 0x0), r32(qm, 0x110), r32(qm, 0x400), r32(qm, 0x408));
		pr_info("xrdp_stockprobe: [%s] QM grp8 rnr(380)=%08x qcfg(384)=%08x pdfifo(388)=%08x upd(38c)=%08x\n",
			tag, r32(qm, 0x380), r32(qm, 0x384), r32(qm, 0x388), r32(qm, 0x38c));
		pr_info("xrdp_stockprobe: [%s] QM grp3 rnr(330)=%08x qcfg(334)=%08x pdfifo(338)=%08x upd(33c)=%08x\n",
			tag, r32(qm, 0x330), r32(qm, 0x334), r32(qm, 0x338), r32(qm, 0x33c));
		pr_info("xrdp_stockprobe: [%s] QM q268 ctx(c30)=%08x valid=%u/%u dqm_valid=%u/%u drop=%u/%u\n",
			tag, qctx, v0, v1, dv0, dv1, dr0, dr1);
		pr_info("xrdp_stockprobe: [%s] QM q268 flags full(60)=%08x(%u) notempty(90)=%08x(%u) popready(c0)=%08x(%u)\n",
			tag, fl, (fl >> 12) & 1, ne, (ne >> 12) & 1, pr, (pr >> 12) & 1);
		iounmap(qm);
	}

	if (!dq) { pr_err("xrdp_stockprobe: [%s] ioremap DQM failed\n", tag); return; }
	pr_info("xrdp_stockprobe: [%s] DQM irq_sts(50)=%08x irq_msk(54)=%08x tokens(64)=%08x pushed(68)=%08x popped(6c)=%08x status(800)=%08x\n",
		tag, r32(dq, 0x50), r32(dq, 0x54), r32(dq, 0x64), r32(dq, 0x68),
		r32(dq, 0x6c), r32(dq, 0x800));
	pr_info("xrdp_stockprobe: [%s] DQM q268 4180-419c:", tag);
	for (w = 0x4180; w < 0x41a0; w += 4) pr_cont(" %08x", r32(dq, w));
	pr_cont("\n");
	iounmap(dq);
}

static void probe_rnr1_regs(void)
{
	void __iomem *r = ioremap(0x82281000UL, 0x1000);
	u32 pc1, pc2;

	if (!r) { pr_err("xrdp_stockprobe: [%s] ioremap RNR1 regs failed\n", tag); return; }
	pc1 = r32(r, 0x5c);
	udelay(100);
	pc2 = r32(r, 0x5c);
	pr_info("xrdp_stockprobe: [%s] RNR1 gctl(0)=%08x wake(4)=%08x ictl(8)=%08x imsk(c)=%08x gcfg(30)=%08x pcs(5c)=%08x->%08x idle(c8)=%08x\n",
		tag, r32(r, 0x0), r32(r, 0x4), r32(r, 0x8), r32(r, 0xc),
		r32(r, 0x30), pc1, pc2, r32(r, 0xc8));
	iounmap(r);
}

static int __init stockprobe_init(void)
{
	pr_info("xrdp_stockprobe: [%s] begin (read-only)\n", tag);
	probe_dispatcher();
	probe_core1_mem();
	probe_qm_dqm();
	probe_rnr1_regs();
	pr_info("xrdp_stockprobe: [%s] done\n", tag);
	return 0;
}
static void __exit stockprobe_exit(void) { }
module_init(stockprobe_init);
module_exit(stockprobe_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Read-only stock oracle probe for M7 dispatcher/RX-copy");
