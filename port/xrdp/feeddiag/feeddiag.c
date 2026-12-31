// SPDX-License-Identifier: GPL-2.0
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/io.h>
#include <linux/mm.h>

static const unsigned long rnr_mem_base[16] = {
	0x82200000, 0x82220000, 0x82240000, 0x82260000,
	0x82300000, 0x82320000, 0x82340000, 0x82360000,
	0x82400000, 0x82420000, 0x82440000, 0x82460000,
	0x82500000, 0x82520000, 0x82540000, 0x82560000,
};

static u32 be32(const u8 *p) { return (p[0]<<24)|(p[1]<<16)|(p[2]<<8)|p[3]; }
static u16 be16(const u8 *p) { return (p[0]<<8)|p[1]; }

static void dump_rnr_desc(unsigned long pa)
{
	void __iomem *b;
	u8 r[16];
	int i;

	b = ioremap(pa & ~0xfffUL, 0x1000);
	if (!b) { pr_err("feeddiag: ioremap %lx fail\n", pa); return; }
	for (i = 0; i < 16; i++) r[i] = readb(b + (pa & 0xfff) + i);
	iounmap(b);
	pr_info("feeddiag: desc@%lx raw=%*phN be0=%08x be1=%08x be2=%08x be3=%08x size=%u num=%u irq=%u drop=%u widx=%u base=0x%x ridx=%u lo=%u hi=%u\n",
		pa, 16, r, be32(r), be32(r+4), be32(r+8), be32(r+12),
		be32(r)>>27, (be32(r)>>16)&0x7ff, be32(r)&0xffff,
		be16(r+4), be16(r+6), be32(r+8), be16(r+12), r[14], r[15]);
}

static int __init feeddiag_init(void)
{
	u8 r[16];
	void __iomem *b, *eb;
	u32 base;
	int i, c;

	pr_info("feeddiag: start\n");
	b = ioremap(rnr_mem_base[1], 0x2000);
	if (!b) { pr_err("feeddiag: map core1 fail\n"); return -ENOMEM; }
	for (i = 0; i < 16; i++) r[i] = readb(b + 0x15e0 + i);
	iounmap(b);
	dump_rnr_desc(0x822215e0UL);
	base = be32(r + 8);
	pr_info("feeddiag: core1 entries raw=%*phN\n", 16, r);

	for (c = 4; c < 16; c++)
		dump_rnr_desc(rnr_mem_base[c] + 0x1b30);

	/* dump first 12 feed ring entries from DDR using phys_to_virt */
	if (base && pfn_valid(__phys_to_pfn((phys_addr_t)(base & ~0xfffUL)))) {
		u8 *p = (u8 *)phys_to_virt(base & ~0xfffUL);
		unsigned int off = base & 0xfff;

		for (i = 0; i < 12; i++) {
			u32 w0 = be32(p + off + i * 8);
			u32 w1 = be32(p + off + i * 8 + 4);

			pr_info("feeddiag: entry[%d] w0=0x%08x w1=0x%08x abs=%u hi=%u\n",
				i, w0, w1, (w1 >> 23) & 1, w1 >> 24);
		}
	} else {
		pr_err("feeddiag: bad feed base 0x%x\n", base);
	}

	/* Also read a couple entries via ioremap in case of highmem */
	eb = ioremap(base & ~0xfffUL, 0x1000);
	if (eb) {
		u8 t[8];
		for (i = 0; i < 4; i++) {
			int j;
			for (j = 0; j < 8; j++) t[j] = readb(eb + (base & 0xfff) + i*8 + j);
			pr_info("feeddiag: ioremap entry[%d] raw=%*phN\n", i, 8, t);
		}
		iounmap(eb);
	}
	pr_info("feeddiag: done\n");
	return 0;
}
static void __exit feeddiag_exit(void) { }
module_init(feeddiag_init);
module_exit(feeddiag_exit);
MODULE_LICENSE("GPL");
