#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/io.h>

static void dump_range(const char *tag, void __iomem *base, unsigned int start,
		       unsigned int end)
{
	unsigned int i;

	for (i = start; i < end; i += 0x10)
		pr_info("quadpeek: %s %03x: %08x %08x %08x %08x\n", tag, i,
			readl(base + i), readl(base + i + 4),
			readl(base + i + 8), readl(base + i + 12));
}

static int __init quadpeek_init(void)
{
	void __iomem *q, *r, *b, *p, *rr;
	static const unsigned long rqbase[4] = {
		0x83480000UL, 0x83488000UL, 0x83490000UL, 0x83498000UL,
	};
	int i;

	q = ioremap(0x82288000UL, 0x1000);
	if (!q) {
		pr_err("quadpeek: ioremap quad 0x82288000 failed\n");
		return -ENOMEM;
	}
	pr_info("quadpeek: QUAD pa=0x82288000 va=%p ranges 000..0ff 500..63f 800..88f a00..a7f\n", q);
	dump_range("QUAD", q, 0x000, 0x100);
	dump_range("QUAD", q, 0x500, 0x640);
	dump_range("QUAD", q, 0x800, 0x890);
	dump_range("QUAD", q, 0xa00, 0xa80);
	iounmap(q);

	r = ioremap(0x83480000UL, 0x1000);
	if (!r) {
		pr_err("quadpeek: ioremap ubus rq0 0x83480000 failed\n");
		return -ENOMEM;
	}
	pr_info("quadpeek: RQ0 pa=0x83480000 va=%p ranges 000..3ff 400..6ff\n", r);
	dump_range("RQ0", r, 0x000, 0x400);
	dump_range("RQ0", r, 0x400, 0x700);
	iounmap(r);

	for (i = 1; i < 4; i++) {
		char tag[8];

		rr = ioremap(rqbase[i], 0x800);
		if (!rr) {
			pr_err("quadpeek: ioremap ubus rq%d %#lx failed\n", i, rqbase[i]);
			continue;
		}
		snprintf(tag, sizeof(tag), "RQ%d", i);
		pr_info("quadpeek: %s pa=%#lx va=%p decode 610..62f\n", tag, rqbase[i], rr);
		dump_range(tag, rr, 0x610, 0x630);
		iounmap(rr);
	}

	b = ioremap(0x810a0000UL, 0x400);
	if (!b) {
		pr_err("quadpeek: ioremap ubus biu 0x810a0000 failed\n");
		return -ENOMEM;
	}
	pr_info("quadpeek: BIU pa=0x810a0000 va=%p range 000..0ff\n", b);
	dump_range("BIU", b, 0x000, 0x100);
	iounmap(b);

	/* Keep the p138 PSRAM buffer-head view for correlation. */
	p = ioremap(0x82600000UL, 0x2000);
	if (!p) {
		pr_err("quadpeek: ioremap psram 0x82600000 failed\n");
		return -ENOMEM;
	}
	pr_info("quadpeek: PSRAM pa=0x82600000 va=%p A80/B00\n", p);
	for (i = 0; i < 0x80; i += 0x10)
		pr_info("quadpeek: PSRAM A80+%02x: %08x %08x %08x %08x\n", i,
			readl(p + 0xA80 + i), readl(p + 0xA80 + i + 4),
			readl(p + 0xA80 + i + 8), readl(p + 0xA80 + i + 12));
	for (i = 0; i < 0x80; i += 0x10)
		pr_info("quadpeek: PSRAM B00+%02x: %08x %08x %08x %08x\n", i,
			readl(p + 0xB00 + i), readl(p + 0xB00 + i + 4),
			readl(p + 0xB00 + i + 8), readl(p + 0xB00 + i + 12));
	iounmap(p);
	return 0;
}

static void __exit quadpeek_exit(void)
{
	pr_info("quadpeek: unloaded\n");
}

module_init(quadpeek_init);
module_exit(quadpeek_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Read-only RNR QUAD0/UBUS RQ0/UBUS BIU/PSRAM peek");
