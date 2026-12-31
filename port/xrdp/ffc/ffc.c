// SPDX-License-Identifier: GPL-2.0
/* Read/write XRDP runner RDD tables for M7 RX debug. */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/io.h>
#include <linux/moduleparam.h>
#include <linux/delay.h>

static bool ffc_set;
module_param(ffc_set, bool, 0644);
MODULE_PARM_DESC(ffc_set, "set full_flow_cache_mode bit on cores 4..15");

#define CORE1_BASE 0x82222000UL
#define CORE1_BASE_PA 0x82220000UL
#define CORE4_BASE 0x82300000UL
#define CORE_STRIDE 0x20000UL
#define SYS_CONF_OFF 0x1b68UL

static int __init ffc_init(void)
{
    void __iomem *c1;
    u8 b[64];
    int i;

    pr_info("xrdp_ffc: start ffc_set=%d\n", ffc_set);

    c1 = ioremap(CORE1_BASE_PA, 0x4000);
    if (!c1) {
        pr_err("xrdp_ffc: ioremap core1 failed\n");
        return -ENOMEM;
    }
    pr_info("xrdp_ffc: core1 base phys=0x%lx virt=%px\n", (unsigned long)CORE1_BASE_PA, c1);

    /* tables at core1 offsets */
    {
        void __iomem *t;
        t = c1 + 0x1840;
        for (i = 0; i < 16; i++) b[i] = readb(t + i);
        pr_info("xrdp_ffc: REASON_TO_TC[0..15]=%*ph\n", 16, b);
        for (i = 16; i < 64; i++) b[i] = readb(t + i);
        pr_info("xrdp_ffc: REASON_TO_TC[16..63]=%*ph\n", 48, b + 16);
    }
    { u8 tb[64]; void __iomem *t = c1 + 0x1880; for (i=0;i<64;i++) tb[i]=readb(t+i);
      pr_info("xrdp_ffc: TC_TO_RXQ[0..63]=%*ph\n", 64, tb); }
    { u8 tb[64]; void __iomem *t = c1 + 0x18c0; for (i=0;i<64;i++) tb[i]=readb(t+i);
      pr_info("xrdp_ffc: EXC_TC_TO_RXQ[0..63]=%*ph\n", 64, tb); }
    { u8 tb[40]; void __iomem *t = c1 + 0x1900; for (i=0;i<40;i++) tb[i]=readb(t+i);
      pr_info("xrdp_ffc: VPORT_TO_CPU_OBJ[0..39]=%*ph\n", 40, tb); }
    { u8 tb[16]; void __iomem *t = c1 + 0x15e0; for (i=0;i<16;i++) tb[i]=readb(t+i);
      pr_info("xrdp_ffc: FEED_DESC=%*ph\n", 16, tb);
      t = c1 + 0x3000; for (i=0;i<16;i++) tb[i]=readb(t+i);
      pr_info("xrdp_ffc: RING0_DESC=%*ph\n", 16, tb); }

    {
    static const unsigned long core_base[16] = {
        0, 0, 0, 0,
        0x82300000UL, 0x82320000UL, 0x82340000UL, 0x82360000UL,
        0x82400000UL, 0x82420000UL, 0x82440000UL, 0x82460000UL,
        0x82500000UL, 0x82520000UL, 0x82540000UL, 0x82560000UL,
    };
    for (i = 4; i < 16; i++) {
        unsigned long pa = core_base[i];
        void __iomem *pg = ioremap(pa + 0x1000, 0x1000);
        void __iomem *sc;
        u8 old[8], now[8];
        int j;

        if (!pg) {
            pr_err("xrdp_ffc: ioremap core%d failed\n", i);
            continue;
        }
        sc = pg + (SYS_CONF_OFF - 0x1000);
        for (j = 0; j < 8; j++) old[j] = readb(sc + j);
        pr_info("xrdp_ffc: core%d SYS_CONF@0x%lx=%*ph\n", i, pa + SYS_CONF_OFF, 8, old);
        writeb(ffc_set ? (old[4] | 0x80) : (old[4] & ~0x80), sc + 4);
        wmb();
        for (j = 0; j < 8; j++) now[j] = readb(sc + j);
        pr_info("xrdp_ffc: core%d SYS_CONF after=%*ph (b4=0x%02x)\n", i, 8, now, now[4]);
        iounmap(pg);
    }
    }
    iounmap(c1);
    pr_info("xrdp_ffc: done\n");
    return 0;
}

static void __exit ffc_exit(void)
{
    pr_info("xrdp_ffc: exit\n");
}

module_init(ffc_init);
module_exit(ffc_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("XRDP RDD table/ffc dump");
