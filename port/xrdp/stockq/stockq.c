#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/io.h>
#include <linux/moduleparam.h>
#include <linux/delay.h>
static char *tag = "s";
module_param(tag, charp, 0444);
static inline u32 qm_r(void __iomem *qm, unsigned off) { return readl(qm + off); }
static void dump_q(void __iomem *qm, int q, const char *nm) {
    unsigned c = 0x800 + 4 * q, v = 0x2000 + 8 * q, d = 0x3000 + 8 * q, dr = 0x4000 + 8 * q;
    pr_info("xrdp_stockq: [%s] QM %s(%d) ctx@%03x=%08x valid@%03x=%u/%u dqm_valid=%u/%u drop=%u/%u\n",
        tag, nm, q, c, qm_r(qm, c), v, qm_r(qm, v), qm_r(qm, v + 4),
        qm_r(qm, d), qm_r(qm, d + 4), qm_r(qm, dr) & 0x3ffffff, qm_r(qm, dr + 4));
}
static void dump_dq(void __iomem *dqm, int q, const char *nm) {
    unsigned b = 0x2000 + 0x20 * q;
    pr_info("xrdp_stockq: [%s] DQM %s(%d) @%04x:", tag, nm, q, b);
    for (unsigned i = 0; i < 8; i++) pr_cont(" %08x", readl(dqm + b + 4 * i));
    pr_cont("\n");
}
static int __init stockq_init(void) {
    void __iomem *qm = ioremap(0x82100000UL, 0x17000);
    void __iomem *dqm = ioremap(0x82180000UL, 0x5000);
    void __iomem *r = ioremap(0x82281000UL, 0x1000);
    if (!qm || !dqm) { if (qm) iounmap(qm); if (dqm) iounmap(dqm); if (r) iounmap(r); return -ENOMEM; }
    pr_info("xrdp_stockq: [%s] begin\n", tag);
    pr_info("xrdp_stockq: [%s] QM en_ctl=%08x isr=%08x grp8=%08x/%08x/%08x/%08x\n", tag,
        qm_r(qm, 0), qm_r(qm, 0x400), qm_r(qm, 0x380), qm_r(qm, 0x384), qm_r(qm, 0x388), qm_r(qm, 0x38c));
    dump_q(qm, 256, "CPU_RX");
    dump_q(qm, 268, "CPU_RX_COPY");
    pr_info("xrdp_stockq: [%s] QM globals lvl1=%08x/%08x lvl2=%08x/%08x copied=%08x/%08x agg=%08x/%08x agg1..4=%08x/%08x/%08x/%08x wred=%08x fpmdrop=%08x d3=%08x\n", tag,
        qm_r(qm,0x16010), qm_r(qm,0x16014), qm_r(qm,0x16018), qm_r(qm,0x1601c),
        qm_r(qm,0x16020), qm_r(qm,0x16024), qm_r(qm,0x16028), qm_r(qm,0x1602c),
        qm_r(qm,0x16030), qm_r(qm,0x16034), qm_r(qm,0x16038), qm_r(qm,0x1603c),
        qm_r(qm,0x16040), qm_r(qm,0x16048), qm_r(qm,0x16050));
    pr_info("xrdp_stockq: [%s] DQM global irq_sts=%08x tokens=%08x pushed=%08x popped=%08x status=%08x\n", tag,
        readl(dqm + 0x50), readl(dqm + 0x64), readl(dqm + 0x68), readl(dqm + 0x6c), readl(dqm + 0x800));
    dump_dq(dqm, 256, "CPU_RX");
    dump_dq(dqm, 268, "CPU_RX_COPY");
    if (r) { u32 p1 = readl(r + 0x5c); udelay(100); pr_info("xrdp_stockq: [%s] RNR1 wake=%08x pcs=%08x->%08x\n", tag, readl(r + 4), p1, readl(r + 0x5c)); iounmap(r); }
    pr_info("xrdp_stockq: [%s] done\n", tag);
    iounmap(qm); iounmap(dqm);
    return 0;
}
static void __exit stockq_exit(void) {}
module_init(stockq_init); module_exit(stockq_exit);
MODULE_LICENSE("GPL");
