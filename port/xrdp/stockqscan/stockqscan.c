#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/io.h>
#include <linux/moduleparam.h>
#include <linux/ktime.h>
#include <linux/delay.h>
static char *tag = "s";
module_param(tag, charp, 0444);
static unsigned int sample_ms;
module_param(sample_ms, uint, 0444);
static u32 maxv[288], maxd[288], sdrop[288], edrop[288], spdf[288], epdf[288];
static u32 stok[288][4];
static inline u32 r32(void __iomem *p, unsigned off) { return readl(p + off); }
static void do_sample(void __iomem *qm, void __iomem *dqm, void __iomem *bbh)
{
    ktime_t t0 = ktime_get(), tend = ktime_add_ms(t0, sample_ms);
    u32 push0 = r32(dqm, 0x68), pop0 = r32(dqm, 0x6c);
    u32 bbh0 = r32(bbh, 0x100);
    unsigned long iters = 0;
    int q, k;
    for (q = 0; q < 288; q++) {
        sdrop[q] = r32(qm, 0x4800 + 8 * q) & 0x3ffffff;
        spdf[q] = r32(qm, 0x6400 + 4 * q);
        for (k = 0; k < 4; k++)
            stok[q][k] = r32(dqm, 0x4000 + 0x20 * q + 16 + 4 * k);
    }
    while (ktime_before(ktime_get(), tend)) {
        for (q = 0; q < 288; q++) {
            u32 v = r32(qm, 0x2800 + 8 * q);
            u32 d = r32(qm, 0x3800 + 8 * q);
            if (v > maxv[q]) maxv[q] = v;
            if (d > maxd[q]) maxd[q] = d;
        }
        iters++;
        usleep_range(50, 80);
    }
    for (q = 0; q < 288; q++) {
        u32 drop, pdf, t0v, t1v, t2v, t3v, chg = 0;
        edrop[q] = r32(qm, 0x4800 + 8 * q) & 0x3ffffff;
        epdf[q] = r32(qm, 0x6400 + 4 * q);
        drop = edrop[q] - sdrop[q];
        pdf = epdf[q];
        t0v = r32(dqm, 0x4000 + 0x20 * q + 16);
        t1v = r32(dqm, 0x4000 + 0x20 * q + 20);
        t2v = r32(dqm, 0x4000 + 0x20 * q + 24);
        t3v = r32(dqm, 0x4000 + 0x20 * q + 28);
        if (t0v != stok[q][0] || t1v != stok[q][1] || t2v != stok[q][2] || t3v != stok[q][3]) chg = 1;
        if (maxv[q] || maxd[q] || drop || pdf != spdf[q] || chg)
            pr_info("xrdp_p106: [%s] SAMPLE q%d maxv=%u maxd=%u drop+%u pdf=%08x->%08x tokchg=%u blk=%08x %08x %08x %08x\n",
                tag, q, maxv[q], maxd[q], drop, spdf[q], epdf[q], chg, t0v, t1v, t2v, t3v);
    }
    pr_info("xrdp_p106: [%s] SAMPLE DONE ms=%u iters=%lu pushed=%08x->%08x popped=%08x->%08x bbh_inpkt=%u\n",
        tag, sample_ms, iters, push0, r32(dqm, 0x68), pop0, r32(dqm, 0x6c), bbh0 + r32(bbh, 0x100));
}
static int __init stockqscan_init(void)
{
    void __iomem *qm, *dqm, *rnr, *cnt, *dis, *bbh;
    int i, k;
    qm = ioremap(0x82100000UL, 0x17000);
    dqm = ioremap(0x82180000UL, 0x7000);
    rnr = ioremap(0x82281000UL, 0x1200);
    cnt = ioremap(0x82238000UL, 0x40);
    dis = ioremap(0x82d20000UL, 0x400);
    bbh = ioremap(0x82d06000UL, 0x200);
    if (!qm || !dqm || !rnr || !cnt || !dis || !bbh) {
        pr_err("xrdp_p106: ioremap failed\n");
        return -ENOMEM;
    }
    if (sample_ms) do_sample(qm, dqm, bbh);
    pr_info("xrdp_p106: [%s] GLOBAL QM en_ctl=%08x isr=%08x grp8=%08x/%08x/%08x/%08x\n", tag,
        r32(qm,0x0), r32(qm,0x400), r32(qm,0x380), r32(qm,0x384), r32(qm,0x388), r32(qm,0x38c));
    pr_info("xrdp_p106: [%s] GLOBAL DQM tokens=%08x pushed=%08x popped=%08x status=%08x\n", tag,
        r32(dqm,0x64), r32(dqm,0x68), r32(dqm,0x6c), r32(dqm,0x800));
    {
        u32 l1 = r32(dis,0x304), l28 = r32(dis,0x370), b = r32(bbh,0x100);
        pr_info("xrdp_p106: [%s] BBH_RX1_INPKT=%u(read-clear) VIQ1_credit=%u VIQ28_credit=%u\n", tag,
            b, (l1 >> 20) & 0xfff, (l28 >> 20) & 0xfff);
    }
    for (i = 0; i < 32; i++) {
        int q = 256 + i;
        unsigned b = 0x4000 + 0x20 * i;
        u32 v = r32(qm, 0x2800 + 8 * i), vb = r32(qm, 0x2804 + 8 * i);
        u32 d = r32(qm, 0x3800 + 8 * i), db = r32(qm, 0x3804 + 8 * i);
        u32 dr = r32(qm, 0x4800 + 8 * i), drb = r32(qm, 0x4804 + 8 * i);
        u32 ctx = r32(qm, 0xc00 + 4 * i);
        u32 pdf = r32(qm, 0x6400 + 4 * i);
        pr_info("xrdp_p106: [%s] q%d ctx=%08x valid=%u/%u dqm=%u/%u drop=%u/%u pdf=%08x blk=%08x %08x %08x %08x %08x %08x %08x %08x\n",
            tag, q, ctx, v, vb, d, db, dr & 0x3ffffff, drb, pdf,
            r32(dqm,b), r32(dqm,b+4), r32(dqm,b+8), r32(dqm,b+12),
            r32(dqm,b+16), r32(dqm,b+20), r32(dqm,b+24), r32(dqm,b+28));
    }
    for (k = 0; k < 2; k++) {
        void __iomem *rp = rnr + k * 0x1000;
        for (i = 0; i < 4; i++) {
            int o = i * 8;
            pr_info("xrdp_p106: [%s] RNR%d+%02x: %08x %08x %08x %08x %08x %08x %08x %08x\n", tag, k + 1, o * 4,
                r32(rp,o*4), r32(rp,o*4+4), r32(rp,o*4+8), r32(rp,o*4+12),
                r32(rp,o*4+16), r32(rp,o*4+20), r32(rp,o*4+24), r32(rp,o*4+28));
        }
        pr_info("xrdp_p106: [%s] RNR%d+c0: %08x %08x %08x %08x %08x\n", tag, k + 1,
            r32(rp,0xc0), r32(rp,0xc4), r32(rp,0xc8), r32(rp,0xcc), r32(rp,0xd0));
    }
    pr_info("xrdp_p106: [%s] RNR_CNTXT1+00: %08x %08x %08x %08x %08x %08x %08x %08x\n", tag,
        r32(cnt,0), r32(cnt,4), r32(cnt,8), r32(cnt,12), r32(cnt,16), r32(cnt,20), r32(cnt,24), r32(cnt,28));
    iounmap(qm); iounmap(dqm); iounmap(rnr); iounmap(cnt); iounmap(dis); iounmap(bbh);
    return 0;
}
static void __exit stockqscan_exit(void) {}
module_init(stockqscan_init); module_exit(stockqscan_exit);
MODULE_LICENSE("GPL");
