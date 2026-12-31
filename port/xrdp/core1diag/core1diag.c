// SPDX-License-Identifier: GPL-2.0
/* Read-only raw dump of RNR core1 region for stock oracle comparison. */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/io.h>
#include <linux/delay.h>

#define CORE1_PA 0x82220000UL
#define CORE1_SIZE 0x4000UL

static void dump_region(void __iomem *base, unsigned long off, unsigned len, const char *name)
{
    u8 b[64];
    unsigned i;

    if (len > sizeof(b)) len = sizeof(b);
    for (i = 0; i < len; i++)
        b[i] = readb(base + off + i);
    pr_info("core1diag: %s @0x%lx off=0x%lx len=%u bytes=%*ph\n",
            name, CORE1_PA + off, off, len, len, b);
}

static void dump_reg32(void __iomem *base, unsigned long off, const char *name)
{
    u32 v = readl(base + off);
    pr_info("core1diag: %s @0x%lx off=0x%lx readl=0x%08x\n",
            name, CORE1_PA + off, off, v);
}

static int __init core1diag_init(void)
{
    void __iomem *base;
    int i;

    base = ioremap(CORE1_PA, CORE1_SIZE);
    if (!base)
        return -ENOMEM;
    pr_info("core1diag: start core1 phys=0x%lx virt=%px\n", CORE1_PA, base);

    dump_region(base, 0x400, 64, "CTX_0x400");
    dump_region(base, 0x13c8, 8, "0x13c8");
    dump_region(base, 0x13d0, 4, "0x13d0");
    dump_region(base, 0x13ec, 4, "0x13ec");
    dump_region(base, 0x15f0, 16, "0x15f0");
    dump_region(base, 0x1740, 32, "0x1740");
    dump_region(base, 0x1540, 32, "0x1540");
    dump_region(base, 0x146c, 2, "0x146c");
    dump_region(base, 0x15e0, 16, "FEED_DESC_0x15e0");
    dump_region(base, 0x3000, 32, "DATA_RING0_1_0x3000");

    dump_reg32(base, 0x400, "CTX_0x400");
    dump_reg32(base, 0x13c8, "0x13c8");
    dump_reg32(base, 0x13d0, "0x13d0");
    dump_reg32(base, 0x13ec, "0x13ec");
    dump_reg32(base, 0x15f0, "0x15f0");
    for (i = 0; i < 8; i++)
        dump_reg32(base, 0x1740 + i * 4, "0x1740");
    for (i = 0; i < 8; i++)
        dump_reg32(base, 0x1540 + i * 4, "0x1540");
    dump_reg32(base, 0x146c, "0x146c");
    for (i = 0; i < 4; i++)
        dump_reg32(base, 0x15e0 + i * 4, "FEED_DESC_0x15e0");
    for (i = 0; i < 8; i++)
        dump_reg32(base, 0x3000 + i * 4, "DATA_RING0_1_0x3000");

    iounmap(base);
    pr_info("core1diag: done\n");
    return 0;
}

static void __exit core1diag_exit(void) { }
module_init(core1diag_init);
module_exit(core1diag_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("RNR core1 raw register dump (read-only)");
