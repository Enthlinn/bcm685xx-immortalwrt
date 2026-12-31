#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/io.h>
#include <linux/delay.h>
#include <linux/moduleparam.h>

static unsigned long qm_pa = 0x82100000UL;
static unsigned long dqm_pa = 0x82180000UL;
static unsigned int ms = 3000;
static unsigned int interval = 2;
module_param(qm_pa, ulong, 0);
module_param(dqm_pa, ulong, 0);
module_param(ms, uint, 0);
module_param(interval, uint, 0);

static inline u32 q_valid(void __iomem *qm, int q) { return readl(qm + 0x2000 + q * 8); }
static inline u32 q_dqm(void __iomem *qm, int q) { return readl(qm + 0x3000 + q * 8); }
static inline u32 q_drop(void __iomem *qm, int q) { return readl(qm + 0x4000 + q * 8) & 0x3ffffff; }

static int __init qmsample_init(void)
{
    void __iomem *qm = ioremap(qm_pa, 0x5000);
    void __iomem *dqm = ioremap(dqm_pa, 0x1000);
    u32 v256_0, v256_1, v268_0, v268_1, d256_0, d256_1, d268_0, d268_1;
    u32 dr256_0, dr256_1, dr268_0, dr268_1;
    u32 tk0, pu0, po0, tk1, pu1, po1;
    u32 max256 = 0, max268 = 0, maxd256 = 0, maxd268 = 0;
    u32 nz256 = 0, nz268 = 0, nzd256 = 0, nzd268 = 0, n = 0, i;
    if (!qm || !dqm) { if (qm) iounmap(qm); if (dqm) iounmap(dqm); return -ENOMEM; }
    v256_0 = q_valid(qm, 256); v256_1 = readl(qm + 0x2800 + 4);
    v268_0 = q_valid(qm, 268); v268_1 = readl(qm + 0x2860 + 4);
    d256_0 = q_dqm(qm, 256); d256_1 = readl(qm + 0x3800 + 4);
    d268_0 = q_dqm(qm, 268); d268_1 = readl(qm + 0x3860 + 4);
    dr256_0 = q_drop(qm, 256); dr256_1 = readl(qm + 0x4800 + 4);
    dr268_0 = q_drop(qm, 268); dr268_1 = readl(qm + 0x4860 + 4);
    tk0 = readl(dqm + 0x64); pu0 = readl(dqm + 0x68); po0 = readl(dqm + 0x6c);
    n = (ms + interval - 1) / interval;
    for (i = 0; i < n; i++) {
        u32 a = q_valid(qm, 256), b = q_valid(qm, 268);
        u32 c = q_dqm(qm, 256), d = q_dqm(qm, 268);
        if (a > max256) max256 = a;
        if (b > max268) max268 = b;
        if (c > maxd256) maxd256 = c;
        if (d > maxd268) maxd268 = d;
        if (a) nz256++; if (b) nz268++; if (c) nzd256++; if (d) nzd268++;
        if (interval) msleep(interval);
    }
    v256_1 = readl(qm + 0x2800 + 4); v268_1 = readl(qm + 0x2860 + 4);
    d256_1 = readl(qm + 0x3800 + 4); d268_1 = readl(qm + 0x3860 + 4);
    dr256_1 = readl(qm + 0x4800 + 4); dr268_1 = readl(qm + 0x4860 + 4);
    tk1 = readl(dqm + 0x64); pu1 = readl(dqm + 0x68); po1 = readl(dqm + 0x6c);
    pr_info("xrdp_qmsample: samples=%u max_v256=%u max_v268=%u nz_v256=%u nz_v268=%u max_dqm256=%u max_dqm268=%u nz_dqm256=%u nz_dqm268=%u\n",
            n, max256, max268, nz256, nz268, maxd256, maxd268, nzd256, nzd268);
    pr_info("xrdp_qmsample: start v256=%u/%u v268=%u/%u dqm256=%u/%u dqm268=%u/%u drop256=%u/%u drop268=%u/%u dqmtok=%u push=%u pop=%u\n",
            v256_0, v256_1, v268_0, v268_1, d256_0, d256_1, d268_0, d268_1, dr256_0, dr256_1, dr268_0, dr268_1, tk0, pu0, po0);
    pr_info("xrdp_qmsample: end   v256=%u/%u v268=%u/%u dqm256=%u/%u dqm268=%u/%u drop256=%u/%u drop268=%u/%u dqmtok=%u push=%u pop=%u\n",
            v256_1, readl(qm + 0x2804), v268_1, readl(qm + 0x2864), d256_1, readl(qm + 0x3804), d268_1, readl(qm + 0x3864), dr256_1, readl(qm + 0x4804), dr268_1, readl(qm + 0x4864), tk1, pu1, po1);
    iounmap(qm); iounmap(dqm);
    return 0;
}
static void __exit qmsample_exit(void) {}
module_init(qmsample_init);
module_exit(qmsample_exit);
MODULE_LICENSE("GPL");