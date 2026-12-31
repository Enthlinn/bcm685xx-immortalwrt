#include <linux/module.h>
#include <linux/io.h>
#include <linux/kernel.h>

#define RNR1_TRACE_PHYS 0x82220c00UL
#define RNR1_TRACE_SIZE 0x800UL /* 128 entries x 16 bytes */

static int __init rnrtracepeek_init(void)
{
	void __iomem *base;
	unsigned int i;
	base = ioremap(RNR1_TRACE_PHYS, RNR1_TRACE_SIZE);
	if (!base) {
		pr_err("rnrtracepeek: ioremap failed\n");
		return -ENOMEM;
	}
	pr_info("rnrtracepeek: phys=%#lx size=%#lx entries=128\n",
		(unsigned long)RNR1_TRACE_PHYS, (unsigned long)RNR1_TRACE_SIZE);
	for (i = 0; i < 128; i++) {
		u32 w0 = readl(base + i * 16 + 0);
		u32 w1 = readl(base + i * 16 + 4);
		u32 w2 = readl(base + i * 16 + 8);
		u32 w3 = readl(base + i * 16 + 12);
		if (w0 == 0xffffffffU && w1 == 0xffffffffU &&
		    w2 == 0xffffffffU && w3 == 0xffffffffU)
			pr_info("rnrtracepeek: RAW#%03u ffffffff ffffffff ffffffff ffffffff (FF)\n", i);
		else
			pr_info("rnrtracepeek: RAW#%03u %08x %08x %08x %08x\n", i, w0, w1, w2, w3);
	}
	iounmap(base);
	return 0;
}
static void __exit rnrtracepeek_exit(void) { }
module_init(rnrtracepeek_init);
module_exit(rnrtracepeek_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("read-only RNR core1 early trace buffer peek");