// SPDX-License-Identifier: GPL-2.0
/*
 * pcsample: standalone RNR core PC/profiling status sampler for BCM6858.
 *
 * Parameters:
 *   ms=500    sampling duration in milliseconds (clamped 1..60000)
 *   core=1    RNR core 0..15
 *
 * Samples RNR_REGS +0x5c (PC_STS) and +0xb0 (PROFILING_STS) until the
 * duration expires, then prints thread/PC histograms.  PC_STS is a 13-bit
 * word PC, while image_1 labels (0xD5C=thread14, 0xD94=thread13) are byte
 * offsets, so the task entry PCs are 0x357 (t14), 0x365 (t13) and 0x615
 * (t3, 0x1854/4).  Does not depend on RDD/RDPA; ioremaps the core's
 * RNR_REGS window directly and unmaps it before insmod returns, so rmmod
 * is clean.
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/moduleparam.h>
#include <linux/types.h>
#include <linux/io.h>
#include <linux/delay.h>
#include <linux/ktime.h>
#include <linux/errno.h>
#include <linux/string.h>

#define PCSAMPLE_REGS_SIZE	0x100
#define PCSAMPLE_PC_STS		0x5c
#define PCSAMPLE_PROFILING_STS	0xb0
#define PCSAMPLE_PC_NUM		8192
#define PCSAMPLE_TOP_NUM	32
#define PCSAMPLE_PC_MIN		0x000
#define PCSAMPLE_PC_MAX		0x1fff
#define PCSAMPLE_BIN_WORDS	16
#define PCSAMPLE_BIN_NUM		(PCSAMPLE_PC_NUM / PCSAMPLE_BIN_WORDS)
#define PCSAMPLE_T14_START	0x357
#define PCSAMPLE_T13_START	0x365
#define PCSAMPLE_T13_END		0x390
#define PCSAMPLE_T3_START	0x615
#define PCSAMPLE_T3_END		0x800

static unsigned int ms = 500;
module_param(ms, uint, 0444);
MODULE_PARM_DESC(ms, "Sampling duration in ms (default 500, clamped 1..60000)");
static unsigned int core = 1;
module_param(core, uint, 0444);
MODULE_PARM_DESC(core, "RNR core number 0..15 (default 1)");

static const unsigned long pcsample_bases[16] = {
	0x82280000, 0x82281000, 0x82282000, 0x82283000,
	0x82380000, 0x82381000, 0x82382000, 0x82383000,
	0x82480000, 0x82481000, 0x82482000, 0x82483000,
	0x82580000, 0x82581000, 0x82582000, 0x82583000,
};

static u32 pc_hist[PCSAMPLE_PC_NUM];

static int __init pcsample_init(void)
{
	void __iomem *base;
	u64 end_ns;
	u32 samples = 0, idle = 0, active = 0, overrun = 0;
	u32 threads[16] = { 0 };
	u32 win_t14 = 0, win_t13 = 0, win_t3 = 0;
	u32 exact_357 = 0, exact_365 = 0;
	u32 top_pc[PCSAMPLE_TOP_NUM], top_cnt[PCSAMPLE_TOP_NUM];
	unsigned int i, j;

	if (core > 15) {
		pr_err("pcsample: invalid core=%u (0..15)\n", core);
		return -EINVAL;
	}
	if (ms < 1 || ms > 60000) {
		unsigned int clamped = clamp_t(unsigned int, ms, 1, 60000);

		pr_warn("pcsample: ms=%u clamped to %u\n", ms, clamped);
		ms = clamped;
	}

	base = ioremap(pcsample_bases[core], PCSAMPLE_REGS_SIZE);
	if (!base) {
		pr_err("pcsample: ioremap %#lx failed\n", pcsample_bases[core]);
		return -ENOMEM;
	}
	memset(pc_hist, 0, sizeof(pc_hist));

	pr_info("pcsample: start core=%u base=%#lx ms=%u\n",
		core, pcsample_bases[core], ms);

	end_ns = ktime_get_ns() + (u64)ms * NSEC_PER_MSEC;
	do {
		u32 pc_raw = readl(base + PCSAMPLE_PC_STS);
		u32 sts = readl(base + PCSAMPLE_PROFILING_STS);
		u32 pc = pc_raw & PCSAMPLE_PC_MAX;
		u32 th = (sts >> 14) & 0xf;

		samples++;
		pc_hist[pc]++;
		threads[th]++;
		if ((sts >> 13) & 1)
			idle++;
		if ((sts >> 18) & 1)
			active++;
		if ((sts >> 19) & 1)
			overrun++;
		udelay(10);
	} while (ktime_get_ns() < end_ns);

	iounmap(base);

	for (i = PCSAMPLE_PC_MIN; i <= PCSAMPLE_PC_MAX; i++) {
		if (i >= PCSAMPLE_T14_START && i < PCSAMPLE_T13_START)
			win_t14 += pc_hist[i];
		if (i >= PCSAMPLE_T13_START && i < PCSAMPLE_T13_END)
			win_t13 += pc_hist[i];
		if (i >= PCSAMPLE_T3_START && i < PCSAMPLE_T3_END)
			win_t3 += pc_hist[i];
	}
	exact_357 = pc_hist[PCSAMPLE_T14_START];
	exact_365 = pc_hist[PCSAMPLE_T13_START];

	for (i = 0; i < PCSAMPLE_TOP_NUM; i++) {
		top_pc[i] = 0;
		top_cnt[i] = 0;
	}
	for (i = 0; i < PCSAMPLE_PC_NUM; i++) {
		u32 cnt = pc_hist[i];

		if (!cnt)
			continue;
		for (j = 0; j < PCSAMPLE_TOP_NUM; j++) {
			if (cnt > top_cnt[j]) {
				unsigned int k;

				for (k = PCSAMPLE_TOP_NUM - 1; k > j; k--) {
					top_pc[k] = top_pc[k - 1];
					top_cnt[k] = top_cnt[k - 1];
				}
				top_pc[j] = i;
				top_cnt[j] = cnt;
				break;
			}
		}
	}

	pr_info("pcsample: core=%u samples=%u threads=%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u idle=%u active=%u overrun=%u\n",
		core, samples, threads[0], threads[1], threads[2],
		threads[3], threads[4], threads[5], threads[6], threads[7],
		threads[8], threads[9], threads[10], threads[11], threads[12],
		threads[13], threads[14], threads[15], idle, active, overrun);
	for (i = 0; i < PCSAMPLE_TOP_NUM; i++) {
		if (!top_cnt[i])
			break;
		pr_info("pcsample: top%u pc=%#x count=%u\n", i + 1,
			top_pc[i], top_cnt[i]);
	}
	pr_info("pcsample: t14[0x357..0x365)=%u t13[0x365..0x390)=%u exact_pc_0x357=%u exact_pc_0x365=%u t3[0x615..0x800)=%u\n",
		win_t14, win_t13, exact_357, exact_365, win_t3);
	for (i = 0; i < PCSAMPLE_BIN_NUM; i++) {
		u32 cnt = 0;
		unsigned int k;

		for (k = 0; k < PCSAMPLE_BIN_WORDS; k++)
			cnt += pc_hist[i * PCSAMPLE_BIN_WORDS + k];
		if (cnt)
			pr_info("pcsample: bin pc=0x%03x..0x%03x count=%u\n",
				i * PCSAMPLE_BIN_WORDS,
				i * PCSAMPLE_BIN_WORDS + PCSAMPLE_BIN_WORDS - 1,
				cnt);
	}
	return 0;
}

static void __exit pcsample_exit(void)
{
	pr_info("pcsample: unloaded core=%u ms=%u\n", core, ms);
}

module_init(pcsample_init);
module_exit(pcsample_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("BGW320 mainline port");
MODULE_DESCRIPTION("Standalone BCM6858 RNR core PC/profiling-status sampler (no RDD dependency)");
MODULE_VERSION("2.0");
