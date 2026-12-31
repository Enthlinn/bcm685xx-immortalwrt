#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/io.h>

extern void bcm_ubus_config(void);

static int __init ubusrestore_init(void)
{
	void __iomem *r;
	const unsigned long rqbase[4] = {
		0x83480000UL, 0x83488000UL, 0x83490000UL, 0x83498000UL,
	};
	int i;

	bcm_ubus_config();
	pr_info("ubusrestore: bcm_ubus_config() done\n");
	for (i = 0; i < 4; i++) {
		r = ioremap(rqbase[i], 0x800);
		if (!r) {
			pr_err("ubusrestore: ioremap RQ%d failed\n", i);
			continue;
		}
		pr_info("ubusrestore: RQ%d 610=%08x %08x %08x %08x 620=%08x %08x %08x %08x\n",
			i, readl(r + 0x610), readl(r + 0x614), readl(r + 0x618),
			readl(r + 0x61c), readl(r + 0x620), readl(r + 0x624),
			readl(r + 0x628), readl(r + 0x62c));
		iounmap(r);
	}
	return 0;
}

static void __exit ubusrestore_exit(void)
{
	pr_info("ubusrestore: unloaded\n");
}

module_init(ubusrestore_init);
module_exit(ubusrestore_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Re-run bcm_ubus_config for probe reset diagnostics");
