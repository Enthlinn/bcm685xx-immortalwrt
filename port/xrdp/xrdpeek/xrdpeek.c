// SPDX-License-Identifier: GPL-2.0
/* Read-only peek at RNR_MEM RDD tables (TX_FLOW) on BGW320 XRDP. */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/io.h>

static const unsigned long rnr_base[16] = {
  0x82200000, 0x82220000, 0x82240000, 0x82260000,
  0x82300000, 0x82320000, 0x82340000, 0x82360000,
  0x82400000, 0x82420000, 0x82440000, 0x82460000,
  0x82500000, 0x82520000, 0x82540000, 0x82560000,
};

static int __init xrdpeek_init(void)
{
  int c, i;
  for (c = 2; c < 16; c++) {
    unsigned int off = (c == 2) ? 0x1e00 : 0x2200;
    void __iomem *p = ioremap(rnr_base[c] + off, 0x400);
    u8 *tmp;
    if (!p) { pr_err("xrdpeek: ioremap %d failed\n", c); continue; }
    tmp = kzalloc(0x400, GFP_KERNEL);
    if (!tmp) { iounmap(p); continue; }
    /* read 320 entries byte-wise */
    for (i = 0; i < 320; i++) tmp[i] = readb(p + i);
    pr_info("xrdpeek: core%d txflow@0x%lx e[0x101..0x104]=%02x %02x %02x %02x valid:",
            c, rnr_base[c] + off,
            tmp[0x101], tmp[0x102], tmp[0x103], tmp[0x104]);
    {
      char line[256]; int n = 0;
      for (i = 0; i < 320; i++)
        if (tmp[i] & 0x80)
          n += scnprintf(line + n, sizeof(line) - n, " %d", i);
      pr_cont("%s\n", n ? line : " (none)");
    }
    pr_info("xrdpeek: core%d txflow e[0x100..0x107]=%*ph\n", c, 8, tmp + 0x100);
    kfree(tmp);
    iounmap(p);
  }
  return 0;
}
static void __exit xrdpeek_exit(void) {}
module_init(xrdpeek_init);
module_exit(xrdpeek_exit);
MODULE_LICENSE("GPL");
