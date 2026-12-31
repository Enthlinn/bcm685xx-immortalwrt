#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/io.h>
#include <linux/moduleparam.h>

static char *tag = "s";
module_param(tag, charp, 0444);

static inline u32 qr(void __iomem *p, unsigned off) { return readl(p + off); }

static int __init p110scan_init(void)
{
    void __iomem *qm, *dqm, *rmem, *rreg, *dis, *bbh, *ring;
    int q, i;
    u32 l1, l28, b;

    qm = ioremap(0x82100000UL, 0x17000);
    dqm = ioremap(0x82180000UL, 0x8000);
    rmem = ioremap(0x82220000UL, 0x1800);
    rreg = ioremap(0x82281000UL, 0x100);
    dis = ioremap(0x82d20000UL, 0x800);
    bbh = ioremap(0x82d06000UL, 0x200);
    ring = ioremap(0x82223000UL, 0x100);
    if (!qm || !dqm || !rmem || !rreg || !dis || !bbh || !ring) {
        if (qm) iounmap(qm); if (dqm) iounmap(dqm); if (rmem) iounmap(rmem);
        if (rreg) iounmap(rreg); if (dis) iounmap(dis); if (bbh) iounmap(bbh);
        if (ring) iounmap(ring);
        pr_err("xrdp_p110: [%s] ioremap failed\n", tag);
        return -ENOMEM;
    }

    pr_info("xrdp_p110: [%s] SNAP begin\n", tag);
    pr_info("xrdp_p110: [%s] QM en_ctl=%08x isr=%08x\n", tag, qr(qm,0), qr(qm,0x400));
    pr_info("xrdp_p110: [%s] DQM tokens=%08x pushed=%08x popped=%08x status=%08x\n", tag,
        qr(dqm,0x64), qr(dqm,0x68), qr(dqm,0x6c), qr(dqm,0x800));
    for (q = 256; q <= 274; q++) {
        unsigned c = 0x800 + 4*q, v = 0x2000 + 8*q, d = 0x3000 + 8*q;
        unsigned dr = 0x4000 + 8*q, pdf = 0x6000 + 4*q;
        u32 pv = qr(qm, pdf);
        pr_info("xrdp_p110: [%s] Q q%d ctx=%08x valid=%u/%u dqm=%u/%u drop=%u/%u pdf=%08x wr=%u rd=%u\n", tag,
            q, qr(qm,c), qr(qm,v), qr(qm,v+4), qr(qm,d), qr(qm,d+4),
            qr(qm,dr) & 0x3ffffff, qr(qm,dr+4), pv, pv & 0xf, (pv >> 8) & 0xf);
    }
    for (q = 256; q <= 274; q++) {
        unsigned bq = 0x4000 + 0x20*(q-256);
        pr_info("xrdp_p110: [%s] DQMblk q%d tok=%08x %08x %08x %08x\n", tag, q,
            qr(dqm,bq+0x10), qr(dqm,bq+0x14), qr(dqm,bq+0x18), qr(dqm,bq+0x1c));
    }
    pr_info("xrdp_p110: [%s] copy_pd[0..3]@14a0/14a8/14b0/14b8: %08x %08x %08x %08x | %08x %08x %08x %08x | %08x %08x %08x %08x | %08x %08x %08x %08x\n", tag,
        qr(rmem,0x14a0), qr(rmem,0x14a4), qr(rmem,0x14a8), qr(rmem,0x14ac),
        qr(rmem,0x14b0), qr(rmem,0x14b4), qr(rmem,0x14b8), qr(rmem,0x14bc),
        qr(rmem,0x14c0), qr(rmem,0x14c4), qr(rmem,0x14c8), qr(rmem,0x14cc),
        qr(rmem,0x14d0), qr(rmem,0x14d4), qr(rmem,0x14d8), qr(rmem,0x14dc));
    pr_info("xrdp_p110: [%s] copy_upd[0..3]: %08x %08x %08x %08x | %08x %08x %08x %08x | %08x %08x %08x %08x | %08x %08x %08x %08x\n", tag,
        qr(rmem,0x16c0), qr(rmem,0x16c4), qr(rmem,0x16c8), qr(rmem,0x16cc),
        qr(rmem,0x16d0), qr(rmem,0x16d4), qr(rmem,0x16d8), qr(rmem,0x16dc),
        qr(rmem,0x16e0), qr(rmem,0x16e4), qr(rmem,0x16e8), qr(rmem,0x16ec),
        qr(rmem,0x16f0), qr(rmem,0x16f4), qr(rmem,0x16f8), qr(rmem,0x16fc));
    pr_info("xrdp_p110: [%s] copy_upd[4..7]: %08x %08x %08x %08x | %08x %08x %08x %08x | %08x %08x %08x %08x | %08x %08x %08x %08x\n", tag,
        qr(rmem,0x1700), qr(rmem,0x1704), qr(rmem,0x1708), qr(rmem,0x170c),
        qr(rmem,0x1710), qr(rmem,0x1714), qr(rmem,0x1718), qr(rmem,0x171c),
        qr(rmem,0x1720), qr(rmem,0x1724), qr(rmem,0x1728), qr(rmem,0x172c),
        qr(rmem,0x1730), qr(rmem,0x1734), qr(rmem,0x1738), qr(rmem,0x173c));
    l1 = qr(dis, 0x304); l28 = qr(dis, 0x370);
    pr_info("xrdp_p110: [%s] DIS viq1_lim@304=%08x credit=%u | viq28_lim@370=%08x credit=%u\n", tag,
        l1, (l1 >> 20) & 0xfff, l28, (l28 >> 20) & 0xfff);
    b = qr(bbh, 0x100);
    pr_info("xrdp_p110: [%s] BBH_RX1 INPKT@100=%08x(%u)(read-clear)\n", tag, b, b);
    pr_info("xrdp_p110: [%s] RNR1 gctl=%08x wake=%08x pcs=%08x\n", tag,
        qr(rreg,0), qr(rreg,4), qr(rreg,0x5c));
    pr_info("xrdp_p110: [%s] ring0@23000=%08x %08x %08x %08x feed16@15e0=%08x %08x %08x %08x\n", tag,
        qr(ring,0), qr(ring,4), qr(ring,8), qr(ring,0xc),
        qr(rmem,0x15e0), qr(rmem,0x15e4), qr(rmem,0x15e8), qr(rmem,0x15ec));
    (void)i;
    pr_info("xrdp_p110: [%s] SNAP done\n", tag);

    iounmap(qm); iounmap(dqm); iounmap(rmem); iounmap(rreg); iounmap(dis); iounmap(bbh); iounmap(ring);
    return 0;
}
static void __exit p110scan_exit(void) {}
module_init(p110scan_init); module_exit(p110scan_exit);
MODULE_LICENSE("GPL");
