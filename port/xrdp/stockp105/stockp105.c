#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/io.h>
#include <linux/moduleparam.h>
#include <linux/delay.h>
#include <linux/ktime.h>
static char *tag = "s";
module_param(tag, charp, 0444);
static unsigned int sample_ms;
module_param(sample_ms, uint, 0444);
static inline u32 qm_r(void __iomem *qm, unsigned off) { return readl(qm + off); }
static void dump_snap(void __iomem *qm, void __iomem *dqm, void __iomem *rmem, void __iomem *rreg, void __iomem *dis, void __iomem *bbh)
{
    int i, q;
    pr_info("xrdp_p105: [%s] SNAP begin\n", tag);
    pr_info("xrdp_p105: [%s] QM en_ctl=%08x isr=%08x grp8=%08x/%08x/%08x/%08x\n", tag,
        qm_r(qm,0), qm_r(qm,0x400), qm_r(qm,0x380), qm_r(qm,0x384), qm_r(qm,0x388), qm_r(qm,0x38c));
    pr_cont("xrdp_p105: [%s] CM 7c..bc:", tag);
    for (i = 0; i < 17; i++) pr_cont(" %08x", qm_r(qm, 0x1607c + 4*i));
    pr_cont("\n");
    pr_info("xrdp_p105: [%s] CM cc=%08x d0..d8=%08x %08x %08x e0..e8=%08x %08x %08x\n", tag,
        qm_r(qm,0x160cc), qm_r(qm,0x160d0), qm_r(qm,0x160d4), qm_r(qm,0x160d8),
        qm_r(qm,0x160e0), qm_r(qm,0x160e4), qm_r(qm,0x160e8));
    pr_info("xrdp_p105: [%s] CM f0..f8=%08x %08x %08x 100..108=%08x %08x %08x 110..118=%08x %08x %08x\n", tag,
        qm_r(qm,0x160f0), qm_r(qm,0x160f4), qm_r(qm,0x160f8),
        qm_r(qm,0x16100), qm_r(qm,0x16104), qm_r(qm,0x16108),
        qm_r(qm,0x16110), qm_r(qm,0x16114), qm_r(qm,0x16118));
    for (i = 0; i < 3; i++) {
        int qs[3] = {256, 267, 268};
        unsigned c, v, d, dr;
        q = qs[i]; c = 0x800 + 4*q; v = 0x2000 + 8*q; d = 0x3000 + 8*q; dr = 0x4000 + 8*q;
        pr_info("xrdp_p105: [%s] QM q%d ctx@%03x=%08x valid@%03x=%u/%u dqm_valid=%u/%u drop=%u/%u\n", tag, q, c,
            qm_r(qm,c), v, qm_r(qm,v), qm_r(qm,v+4), qm_r(qm,d), qm_r(qm,d+4),
            qm_r(qm,dr) & 0x3ffffff, qm_r(qm,dr+4));
    }
    for (i = 0; i < 3; i++) {
        int qs[3] = {256, 267, 268};
        q = qs[i];
        pr_info("xrdp_p105: [%s] PDFIFO q%d off=%04x raw=%08x wr=%u rd=%u\n", tag, q, 0x6000 + 4*q,
            qm_r(qm, 0x6000 + 4*q), qm_r(qm, 0x6000 + 4*q) & 0xf, (qm_r(qm, 0x6000 + 4*q) >> 8) & 0xf);
    }
    pr_cont("xrdp_p105: [%s] UPDATE 0..8:", tag);
    for (i = 0; i < 9; i++) pr_cont(" %08x", qm_r(qm, 0x6500 + 4*i));
    pr_cont("\n");
    pr_info("xrdp_p105: [%s] DQM irq=%08x tokens=%08x pushed=%08x popped=%08x status=%08x\n", tag,
        readl(dqm+0x50), readl(dqm+0x64), readl(dqm+0x68), readl(dqm+0x6c), readl(dqm+0x800));
    for (i = 0; i < 2; i++) {
        unsigned b = i ? 0x4180 : 0x4000;
        pr_cont("xrdp_p105: [%s] DQM %s @%04x:", tag, i ? "q268" : "q256", b);
        for (int k = 0; k < 8; k++) pr_cont(" %08x", readl(dqm + b + 4*k));
        pr_cont("\n");
    }
    pr_info("xrdp_p105: [%s] core1mem 13f0..13fc=%08x %08x %08x %08x 1480..149c=%08x %08x %08x %08x %08x %08x %08x %08x\n", tag,
        readl(rmem+0x13f0), readl(rmem+0x13f4), readl(rmem+0x13f8), readl(rmem+0x13fc),
        readl(rmem+0x1480), readl(rmem+0x1490), readl(rmem+0x14a0), readl(rmem+0x14b0),
        readl(rmem+0x1484), readl(rmem+0x1494), readl(rmem+0x14a4), readl(rmem+0x14b4));
    pr_info("xrdp_p105: [%s] core1mem copy_pd[2]@14a0=%08x %08x %08x %08x copy_pd[3]@14b0=%08x %08x %08x %08x\n", tag,
        readl(rmem+0x14a0), readl(rmem+0x14a4), readl(rmem+0x14a8), readl(rmem+0x14ac),
        readl(rmem+0x14b0), readl(rmem+0x14b4), readl(rmem+0x14b8), readl(rmem+0x14bc));
    pr_info("xrdp_p105: [%s] core1mem pd_fifo0..3=%08x %08x %08x %08x | %08x %08x %08x %08x\n", tag,
        readl(rmem+0x1740), readl(rmem+0x1744), readl(rmem+0x1748), readl(rmem+0x174c),
        readl(rmem+0x1750), readl(rmem+0x1754), readl(rmem+0x1758), readl(rmem+0x175c));
    pr_info("xrdp_p105: [%s] RNR1 gctl=%08x wake=%08x pcs=%08x\n", tag, readl(rreg+0x0), readl(rreg+0x4), readl(rreg+0x5c));
    {
        u32 l1 = readl(dis + 0x304), l28 = readl(dis + 0x370);
        pr_info("xrdp_p105: [%s] DIS viq1_lim@304=%08x credit=%u viq28_lim@370=%08x credit=%u\n", tag,
            l1, (l1 >> 20) & 0xfff, l28, (l28 >> 20) & 0xfff);
    }
    {
        u32 b = readl(bbh + 0x100);
        pr_info("xrdp_p105: [%s] BBH_RX1 INPKT@100=%08x(%u) [read-clear]\n", tag, b, b);
    }
    pr_info("xrdp_p105: [%s] SNAP done\n", tag);
}
static void do_sample(void __iomem *qm, void __iomem *dqm, void __iomem *rmem, void __iomem *bbh)
{
    ktime_t t0 = ktime_get(), tend;
    unsigned long n = 0;
    u32 maxv256 = 0, maxv268 = 0, maxd256 = 0, maxd268 = 0;
    u32 first_p256 = qm_r(qm, 0x6400), first_p268 = qm_r(qm, 0x6430);
    u32 last_p256 = first_p256, last_p268 = first_p268;
    u32 p256_changes = 0, p268_changes = 0, pd2_chg = 0, pd3_chg = 0;
    u32 pd2_zero = 0, pd3_zero = 0, prev2 = readl(rmem+0x14a0), prev3 = readl(rmem+0x14b0);
    u32 dq0_256 = qm_r(qm,0x2800), dq0_268 = qm_r(qm,0x2860);
    u32 dr0_256 = qm_r(qm,0x4800) & 0x3ffffff, dr0_268 = qm_r(qm,0x4860) & 0x3ffffff;
    u32 push0 = readl(dqm+0x68), pop0 = readl(dqm+0x6c);
    tend = ktime_add_ms(t0, sample_ms);
    while (ktime_before(ktime_get(), tend)) {
        u32 v256 = qm_r(qm,0x2800), v268 = qm_r(qm,0x2860), d256, d268, p256, p268, w2, w3;
        if (v256 > maxv256) maxv256 = v256;
        if (v268 > maxv268) maxv268 = v268;
        d256 = qm_r(qm,0x3000+8*256); d268 = qm_r(qm,0x3000+8*268);
        if (d256 > maxd256) maxd256 = d256;
        if (d268 > maxd268) maxd268 = d268;
        p256 = qm_r(qm,0x6400); p268 = qm_r(qm,0x6430);
        if (p256 != last_p256) { p256_changes++; last_p256 = p256; }
        if (p268 != last_p268) { p268_changes++; last_p268 = p268; }
        w2 = readl(rmem+0x14a0); w3 = readl(rmem+0x14b0);
        if (!w2) pd2_zero++; if (!w3) pd3_zero++;
        if (w2 != prev2) { pd2_chg++; prev2 = w2; }
        if (w3 != prev3) { pd3_chg++; prev3 = w3; }
        n++;
        usleep_range(50, 80);
    }
    pr_info("xrdp_p105: [%s] SAMPLE ms=%u n=%lu max_valid q256=%u q268=%u max_dqmvalid q256=%u q268=%u\n", tag, sample_ms, n, maxv256, maxv268, maxd256, maxd268);
    pr_info("xrdp_p105: [%s] SAMPLE valid start q256=%u q268=%u end=%u/%u drop start=%u/%u end=%u/%u\n", tag,
        dq0_256, dq0_268, qm_r(qm,0x2800), qm_r(qm,0x2860), dr0_256, dr0_268,
        qm_r(qm,0x4800)&0x3ffffff, qm_r(qm,0x4860)&0x3ffffff);
    pr_info("xrdp_p105: [%s] SAMPLE PDFIFO q256 first=%08x last=%08x changes=%u q268 first=%08x last=%08x changes=%u\n", tag,
        first_p256, last_p256, p256_changes, first_p268, last_p268, p268_changes);
    pr_info("xrdp_p105: [%s] SAMPLE copy_pd word0 q268[2] changes=%u zero=%u q268[3] changes=%u zero=%u\n", tag, pd2_chg, pd2_zero, pd3_chg, pd3_zero);
    pr_info("xrdp_p105: [%s] SAMPLE DQM pushed %08x->%08x popped %08x->%08x BBH_INPKT=%u(read-clear)\n", tag,
        push0, readl(dqm+0x68), pop0, readl(dqm+0x6c), readl(bbh+0x100));
}
static int __init stockp105_init(void)
{
    void __iomem *qm, *dqm, *rmem, *rreg, *dis, *bbh;
    qm = ioremap(0x82100000UL, 0x17000);
    dqm = ioremap(0x82180000UL, 0x5000);
    rmem = ioremap(0x82220000UL, 0x1800);
    rreg = ioremap(0x82281000UL, 0x100);
    dis = ioremap(0x82d20000UL, 0x400);
    bbh = ioremap(0x82d06000UL, 0x200);
    if (!qm || !dqm || !rmem || !rreg || !dis || !bbh) {
        if (qm) iounmap(qm); if (dqm) iounmap(dqm); if (rmem) iounmap(rmem);
        if (rreg) iounmap(rreg); if (dis) iounmap(dis); if (bbh) iounmap(bbh);
        pr_err("xrdp_p105: ioremap failed\n"); return -ENOMEM;
    }
    if (sample_ms) do_sample(qm, dqm, rmem, bbh);
    dump_snap(qm, dqm, rmem, rreg, dis, bbh);
    iounmap(qm); iounmap(dqm); iounmap(rmem); iounmap(rreg); iounmap(dis); iounmap(bbh);
    return 0;
}
static void __exit stockp105_exit(void) {}
module_init(stockp105_init); module_exit(stockp105_exit);
MODULE_LICENSE("GPL");
