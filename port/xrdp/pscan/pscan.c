// SPDX-License-Identifier: GPL-2.0
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/io.h>
#include <linux/moduleparam.h>

static unsigned long pa = 0x82238000UL;
static unsigned int bytes = 0x4000;
module_param(pa, ulong, 0444);
module_param(bytes, uint, 0444);

#define MAX_UNIQ 128
struct ent { u32 v; u32 cnt; u32 off[4]; };

static int __init pscan_init(void)
{
	void __iomem *p;
	struct ent tab[MAX_UNIQ];
	unsigned int i, n = 0, words, total;
	if (bytes > 0x10000) bytes = 0x10000;
	words = bytes / 4;
	p = ioremap(pa, bytes);
	if (!p) { pr_err("xrdp_pscan: ioremap %#lx failed\n", pa); return -ENOMEM; }
	for (i = 0; i < words; i++) {
		u32 v = readl(p + i * 4);
		unsigned int j;
		for (j = 0; j < n; j++)
			if (tab[j].v == v) break;
		if (j == n) {
			if (n < MAX_UNIQ) { tab[n].v = v; tab[n].cnt = 0; tab[n].off[0]=tab[n].off[1]=tab[n].off[2]=tab[n].off[3]=0xffffffff; n++; }
			else j = MAX_UNIQ - 1;
		}
		if (tab[j].cnt < 4) tab[j].off[tab[j].cnt] = i * 4;
		tab[j].cnt++;
	}
	total = words;
	pr_info("xrdp_pscan: pa=%#lx bytes=%u words=%u uniq=%u\n", pa, bytes, words, n);
	for (i = 0; i < n; i++) {
		unsigned int k;
		char offs[64]; int pos = 0;
		for (k = 0; k < 4 && tab[i].off[k] != 0xffffffff; k++)
			pos += scnprintf(offs + pos, sizeof(offs) - pos, " %03x", tab[i].off[k]);
		pr_info("xrdp_pscan: v=%08x cnt=%u off=%s\n", tab[i].v, tab[i].cnt, offs);
	}
	iounmap(p);
	return 0;
}
static void __exit pscan_exit(void) { }
module_init(pscan_init);
module_exit(pscan_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("xrdp physical histogram scan");