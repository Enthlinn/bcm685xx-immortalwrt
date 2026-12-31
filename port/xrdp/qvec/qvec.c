// SPDX-License-Identifier: GPL-2.0
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/io.h>
#include <linux/moduleparam.h>

static bool apply = true;
module_param(apply, bool, 0444);

#define QVEC_PA 0x82242340UL

static void dump(const char *tag, void __iomem *p, u32 *w)
{
	int i;
	for (i = 0; i < 9; i++)
		w[i] = readl(p + i * 4);
	pr_info("xrdp_qvec: %s: %08x %08x %08x %08x %08x %08x %08x %08x %08x\n",
		tag, w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[8]);
}

static int __init qvec_init(void)
{
	void __iomem *p;
	u32 w[9];

	p = ioremap(QVEC_PA, 9 * 4);
	if (!p) {
		pr_err("xrdp_qvec: ioremap failed\n");
		return -ENOMEM;
	}
	dump("pre", p, w);
	if (apply) {
		w[0] |= BIT(0) | BIT(11) | BIT(12);
		writel(w[0], p);
		mb();
		dump("post", p, w);
	}
	iounmap(p);
	return 0;
}

static void __exit qvec_exit(void) { }
module_init(qvec_init);
module_exit(qvec_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("xrdp core2 queue threshold vector read/set");
