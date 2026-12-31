// SPDX-License-Identifier: GPL-2.0
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/io.h>
#include <linux/moduleparam.h>
#include <linux/uaccess.h>

static unsigned long pa = 0x82100000UL;
static unsigned int off = 0x300;
static unsigned int words = 64;
static unsigned int cache = 0;
static unsigned int raw = 0;
module_param(pa, ulong, 0444);
module_param(off, uint, 0444);
module_param(words, uint, 0444);
module_param(cache, uint, 0444);
module_param(raw, uint, 0444);

static int __init peek_init(void)
{
	void __iomem *p;
	unsigned int i;
	if (words > 256) words = 256;
	if (raw) {
		u32 rv[4] = {0,0,0,0}; int rc;
		rc = copy_from_kernel_nofault(rv, (void *)pa, sizeof(rv));
		pr_info("xrdp_peek: raw pa=%#lx rc=%d vals=%08x %08x %08x %08x\n", pa, rc, rv[0], rv[1], rv[2], rv[3]);
		return 0;
	}
	p = cache ? ioremap_cache(pa, off + words * 4) : ioremap(pa, off + words * 4);
	if (!p) { pr_err("xrdp_peek: ioremap %#lx failed\n", pa); return -ENOMEM; }
	pr_info("xrdp_peek: pa=%#lx off=%#x words=%u cache=%u\n", pa, off, words, cache);
	for (i = 0; i < words; i += 4) {
		u32 a = readl(p + off + (i + 0) * 4);
		u32 b = (i + 1 < words) ? readl(p + off + (i + 1) * 4) : 0;
		u32 c = (i + 2 < words) ? readl(p + off + (i + 2) * 4) : 0;
		u32 d = (i + 3 < words) ? readl(p + off + (i + 3) * 4) : 0;
		pr_info("xrdp_peek: +%03x: %08x %08x %08x %08x\n", off + i * 4, a, b, c, d);
	}
	iounmap(p);
	return 0;
}
static void __exit peek_exit(void) { }
module_init(peek_init);
module_exit(peek_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("xrdp read-only physical peek");