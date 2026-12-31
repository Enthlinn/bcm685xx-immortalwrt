// SPDX-License-Identifier: GPL-2.0
/*
 * task-xx: read-only TCAM diagnostics for BGW320 XRDP ingress classifier.
 * Reads TCAM counters/bank_en/global_mask and dumps selected entries using
 * TCAM_CMD_READ (read-only indirect command). No writes to functional state.
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/io.h>
#include <linux/delay.h>
#include <linux/param.h>

#define TCAM_PHYS   0x82e00000UL
#define TCAM_SIZE   0x3000UL
#define OFF_BANK_EN 0x2000
#define OFF_GMASK   0x2010
#define OFF_SRCH256 0x2100
#define OFF_HIT256  0x2104
#define OFF_SRCH512 0x2108
#define OFF_HIT512  0x210c
#define OFF_OP      0x2200
#define OFF_DONE    0x2204
#define OFF_ADDR    0x2208
#define OFF_VLID_IN 0x220c
#define OFF_VLID_OUT 0x2214
#define OFF_RSLT    0x2218
#define OFF_KEY_IN  0x2220
#define OFF_KEY_OUT 0x2240

static int entries = 8;
module_param(entries, int, 0444);
static int read_entries = 1;
module_param(read_entries, int, 0444);
static int scan;
module_param(scan, int, 0444);
static int wait_us = 200000;
module_param(wait_us, int, 0444);
static int rnr;
module_param(rnr, int, 0444);

static void *base;

static u32 rd(u32 off)
{
	return readl(base + off);
}

static void wr(u32 off, u32 val)
{
	writel(val, base + off);
}

static int tcam_read_entry(int entry, int key1, u32 *key_out, int *valid)
{
	int i, loop;
	u32 addr = ((u32)entry << 1) | (key1 ? 1u : 0u);

	wr(OFF_ADDR, addr);
	wr(OFF_OP, 0); /* TCAM_CMD_READ */
	for (loop = 0; loop < wait_us; loop++) {
		if (rd(OFF_DONE) & 1u)
			break;
		udelay(2);
	}
	if (loop >= wait_us) {
		pr_err("tcampeek: entry %d key%d READ timeout addr=%08x op=%08x done=%08x\n",
		       entry, key1, rd(OFF_ADDR), rd(OFF_OP), rd(OFF_DONE));
		return -ETIMEDOUT;
	}
	for (i = 0; i < 8; i++)
		key_out[i] = rd(OFF_KEY_OUT + 4u * (7 - i));
	*valid = rd(OFF_VLID_OUT) & 1u;
	return 0;
}

static int __init tcampeek_init(void)
{
	int i, e, k, valid;
	u32 w, key_out[8];

	base = ioremap(TCAM_PHYS, TCAM_SIZE);
	if (!base) {
		pr_err("tcampeek: ioremap %x failed\n", (unsigned)TCAM_PHYS);
		return -ENOMEM;
	}
	pr_info("tcampeek: base=%px phys=%x size=%x\n", base, (unsigned)TCAM_PHYS, (unsigned)TCAM_SIZE);
	if (rnr) {
		static const unsigned long bases[12] = {
			0x82300000, 0x82320000, 0x82340000, 0x82360000,
			0x82400000, 0x82420000, 0x82440000, 0x82460000,
			0x82500000, 0x82520000, 0x82540000, 0x82560000,
		};
		void *m;
		int c;
		for (c = 0; c < 12; c++) {
			m = ioremap(bases[c], 0x2000);
			if (!m) {
				pr_info("tcampeek: rnr core%d ioremap failed\n", c + 4);
				continue;
			}
			pr_info("tcampeek: rnr core%d base=%lx mem[1bf0]=%08x [1bf4]=%08x [1bf8]=%08x [1bfc]=%08x\n",
				c + 4, bases[c],
				readl(m + 0x1bf0), readl(m + 0x1bf4),
				readl(m + 0x1bf8), readl(m + 0x1bfc));
			iounmap(m);
		}
	}
	pr_info("tcampeek: cfg bank_en=%08x global_mask=", rd(OFF_BANK_EN));
	for (i = 0; i < 8; i++)
		pr_cont(" %08x", rd(OFF_GMASK + 4u * i));
	pr_cont("\n");
	pr_info("tcampeek: counters srch256=%u hit256=%u srch512=%u hit512=%u\n",
		rd(OFF_SRCH256), rd(OFF_HIT256), rd(OFF_SRCH512), rd(OFF_HIT512));
	pr_info("tcampeek: indirect op=%08x done=%08x addr=%08x vlid_in=%08x vlid_out=%08x rslt=%08x\n",
		rd(OFF_OP), rd(OFF_DONE), rd(OFF_ADDR), rd(OFF_VLID_IN), rd(OFF_VLID_OUT), rd(OFF_RSLT));
	if (scan) {
		int valid_entries = 0;
		for (e = 0; e < 1024; e++) {
			for (k = 0; k < 2; k++) {
				if (tcam_read_entry(e, k, key_out, &valid))
					continue;
				if (!valid)
					continue;
				valid_entries++;
				pr_info("tcampeek: valid entry=%d key%d keyout=%08x %08x %08x %08x %08x %08x %08x %08x ctx=%08x %08x %08x %08x\n",
					e, k, key_out[0], key_out[1], key_out[2], key_out[3],
					key_out[4], key_out[5], key_out[6], key_out[7],
					rd(4u * (e & 511) * 4u), rd(4u * (e & 511) * 4u + 4u),
					rd(4u * (e & 511) * 4u + 8u), rd(4u * (e & 511) * 4u + 12u));
			}
		}
		pr_info("tcampeek: scan done valid_entries=%d\n", valid_entries);
	} else if (read_entries) {
		if (entries < 1) entries = 1;
		if (entries > 16) entries = 16;
		for (e = 0; e < entries; e++) {
			for (k = 0; k < 2; k++) {
				if (tcam_read_entry(e, k, key_out, &valid))
					continue;
				pr_info("tcampeek: entry=%d key%d valid=%d keyout=%08x %08x %08x %08x %08x %08x %08x %08x\n",
					e, k, valid, key_out[0], key_out[1], key_out[2], key_out[3],
					key_out[4], key_out[5], key_out[6], key_out[7]);
			}
			/* context RAM: entry*4 .. entry*4+3 (raw, little-endian words) */
			pr_info("tcampeek: entry=%d ctx_raw=%08x %08x %08x %08x\n", e,
				rd(4u * (e & 511) * 4u), rd(4u * (e & 511) * 4u + 4u),
				rd(4u * (e & 511) * 4u + 8u), rd(4u * (e & 511) * 4u + 12u));
		}
	}
	w = rd(OFF_SRCH256);
	pr_info("tcampeek: done srch256=%u hit256=%u srch512=%u hit512=%u\n", w, rd(OFF_HIT256), rd(OFF_SRCH512), rd(OFF_HIT512));
	return 0;
}

static void __exit tcampeek_exit(void)
{
	if (base)
		iounmap(base);
}

module_init(tcampeek_init);
module_exit(tcampeek_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Read-only TCAM diagnostics");
