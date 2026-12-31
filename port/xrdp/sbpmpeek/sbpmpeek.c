#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/io.h>

static unsigned long phys = 0x82d2c000UL;
module_param(phys, ulong, 0444);

static int __init sbpmpeek_init(void)
{
	void __iomem *b;
	int i;

	b = ioremap(phys, 0x200);
	if (!b) {
		pr_err("sbpmpeek: ioremap phys=%#lx failed\n", phys);
		return -ENOMEM;
	}
	pr_info("sbpmpeek: phys=%#lx va=%p\n", phys, b);
	pr_info("sbpmpeek: req +24=%08x +28=%08x +78=%08x +7c=%08x +98=%08x +11c=%08x\n",
		readl(b + 0x24), readl(b + 0x28), readl(b + 0x78),
		readl(b + 0x7c), readl(b + 0x98), readl(b + 0x11c));
	for (i = 0; i < 0x120; i += 0x20) {
		pr_info("sbpmpeek: %03x: %08x %08x %08x %08x %08x %08x %08x %08x\n",
			i, readl(b + i), readl(b + i + 4), readl(b + i + 8),
			readl(b + i + 12), readl(b + i + 16), readl(b + i + 20),
			readl(b + i + 24), readl(b + i + 28));
	}
	iounmap(b);
	return 0;
}

static void __exit sbpmpeek_exit(void)
{
	pr_info("sbpmpeek: unloaded\n");
}

module_init(sbpmpeek_init);
module_exit(sbpmpeek_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Read-only SBPM 0x82d2c000 register peek");
