// SPDX-License-Identifier: GPL-2.0
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/io.h>
#include <linux/moduleparam.h>
#include <linux/uaccess.h>

static unsigned long pa = 0x47f2000UL;
static unsigned int off = 0;
static unsigned int words = 16;
module_param(pa, ulong, 0444);
module_param(off, uint, 0444);
module_param(words, uint, 0444);

static int __init peekram_init(void)
{
	unsigned int i;
	void *base;
	if (words > 256) words = 256;
	base = phys_to_virt(pa);
	pr_info("xrdp_peekram: pa=%#lx off=%#x words=%u virt=%px\n", pa, off, words, base);
	for (i = 0; i < words; i += 4) {
		u32 v[4] = {0,0,0,0};
		int rc;
		unsigned int n = words - i;
		if (n > 4) n = 4;
		rc = copy_from_kernel_nofault(v, (u8 *)(base + off + i * 4), n * 4);
		if (rc) {
			pr_info("xrdp_peekram: +%03x: READ_FAIL rc=%d\n", off + i * 4, rc);
			continue;
		}
		pr_info("xrdp_peekram: +%03x: %08x %08x %08x %08x\n", off + i * 4, v[0], v[1], v[2], v[3]);
	}
	return 0;
}
static void __exit peekram_exit(void) { }
module_init(peekram_init);
module_exit(peekram_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("xrdp system-ram physical peek");
