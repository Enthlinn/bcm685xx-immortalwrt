#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/io.h>

static int __init psrampeek_init(void)
{
	void __iomem *p;
	int i;

	p = ioremap(0x82600000UL, 0x2000);
	if (!p) {
		pr_err("psrampeek: ioremap psram failed\n");
		return -ENOMEM;
	}
	pr_info("psrampeek: PSRAM pa=0x82600000 va=%p range 0x9c0..0xbc0\n", p);
	for (i = 0x9c0; i < 0xbc0; i += 0x10) {
		pr_info("psrampeek: PSRAM %03x: %08x %08x %08x %08x\n", i,
			readl(p + i), readl(p + i + 4), readl(p + i + 8), readl(p + i + 12));
	}
	iounmap(p);
	return 0;
}

static void __exit psrampeek_exit(void) {}
module_init(psrampeek_init);
module_exit(psrampeek_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("read-only PSRAM pending buffer peek");
