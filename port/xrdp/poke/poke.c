// SPDX-License-Identifier: GPL-2.0
/* Controlled single-word poke module for p87 credit experiment (p86 board only). */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/io.h>
#include <linux/moduleparam.h>
#include <asm/barrier.h>

static unsigned long pa = 0x82220000UL;
static unsigned int off = 0x13f4;
static unsigned long val;
static unsigned int width = 32;
module_param(pa, ulong, 0444);
module_param(off, uint, 0444);
module_param(val, ulong, 0444);
module_param(width, uint, 0444);

static int __init poke_init(void)
{
	void __iomem *p;
	u32 old32, rb32;
	u16 old16, rb16;

	if (width != 16 && width != 32) {
		pr_err("xrdp_poke: bad width=%u (use 16 or 32)\n", width);
		return -EINVAL;
	}
	p = ioremap(pa, (off & ~3UL) + 8);
	if (!p) {
		pr_err("xrdp_poke: ioremap pa=%#lx off=%#x failed\n", pa, off);
		return -ENOMEM;
	}
	if (width == 16) {
		old32 = readl(p + (off & ~3UL));
		old16 = readw(p + off);
		writew((u16)val, p + off);
		mb();
		rb16 = readw(p + off);
		rb32 = readl(p + (off & ~3UL));
		pr_info("xrdp_poke: pa=%#lx off=%#x width=16 val=%#lx old16=%04x old32=%08x rb16=%04x rb32=%08x\n",
			pa, off, val, old16, old32, rb16, rb32);
	} else {
		old32 = readl(p + off);
		writel((u32)val, p + off);
		mb();
		rb32 = readl(p + off);
		pr_info("xrdp_poke: pa=%#lx off=%#x width=32 val=%#lx old=%08x rb=%08x\n",
			pa, off, val, old32, rb32);
	}
	iounmap(p);
	return 0;
}

static void __exit poke_exit(void) { }
module_init(poke_init);
module_exit(poke_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("xrdp controlled physical poke");
