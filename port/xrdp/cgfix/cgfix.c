// SPDX-License-Identifier: GPL-2.0
// cgfix: disable XRDP/LAN datapath clock auto-gating for BGW320-505 (BCM96858)
// Mirrors rdpa system_post_init_ex auto_gate=0 path on BCM96858.
#include <linux/module.h>
#include <linux/io.h>
#include <linux/kernel.h>

static bool do_bbh_rx = true;
static bool do_bbh_tx = true;
static bool do_rnr = true;
static bool do_qm = true;
static bool do_dis = true;
static bool do_psram = true;
module_param(do_bbh_rx, bool, 0644);
module_param(do_bbh_tx, bool, 0644);
module_param(do_rnr, bool, 0644);
module_param(do_qm, bool, 0644);
module_param(do_dis, bool, 0644);
module_param(do_psram, bool, 0644);

static const unsigned long bbh_rx_bases[] = {
  0x82d02000UL, 0x82d06000UL, 0x82d0a000UL, 0x82d0e000UL,
  0x82d12000UL, 0x82d16000UL, 0x82d1a000UL, 0x82d1e000UL,
};
static const unsigned long bbh_tx_bases[] = {
  0x82d00000UL, 0x82d04000UL, 0x82d08000UL, 0x82d0c000UL,
  0x82d10000UL, 0x82d14000UL, 0x82d18000UL, 0x82d1c000UL,
};
static const unsigned long rnr_bases[] = {
  0x82288000UL, 0x82388000UL, 0x82488000UL, 0x82588000UL,
};

static void cg_rmw(const char *tag, unsigned long base, unsigned long off,
                   u32 mask, u32 val)
{
  void __iomem *p;
  u32 old, nv;
  p = ioremap(base + off, 4);
  if (!p) {
    pr_err("cgfix: %s ioremap 0x%lx failed\n", tag, base + off);
    return;
  }
  old = readl(p);
  nv = (old & ~mask) | (val & mask);
  writel(nv, p);
  pr_info("cgfix: %s @0x%lx old=0x%08x new=0x%08x rb=0x%08x\n",
          tag, base + off, old, nv, readl(p));
  iounmap(p);
}

static int __init cgfix_init(void)
{
  unsigned int i;
  /* BBH_RX/TX general_configuration_clk_gate_cntrl @0x78/@0xb8:
   * bypass bit0=1, timer bits8..15=200, keep_alive bit16=0. */
  if (do_bbh_rx)
    for (i = 0; i < ARRAY_SIZE(bbh_rx_bases); i++)
      cg_rmw("bbh_rx", bbh_rx_bases[i], 0x78, 0x0001ff01, 0x0000c801);
  if (do_bbh_tx)
    for (i = 0; i < ARRAY_SIZE(bbh_tx_bases); i++)
      cg_rmw("bbh_tx", bbh_tx_bases[i], 0xb8, 0x0001ff01, 0x0000c801);
  /* RNR_QUAD powersave_config @0x570: time_counter bits0..7=200,
   * enable_powersave_core_0..3 bits8..11=0. */
  if (do_rnr)
    for (i = 0; i < ARRAY_SIZE(rnr_bases); i++)
      cg_rmw("rnr", rnr_bases[i], 0x570, 0x00000fff, 0x000000c8);
  if (do_qm)
    cg_rmw("qm", 0x82100000UL, 0x500, 0x0000ff01, 0x0000c801);
  if (do_dis)
    cg_rmw("dis", 0x82d20000UL, 0x0c, 0x0000ff01, 0x0000c801);
  if (do_psram)
    cg_rmw("psram", 0x82600000UL, 0x8000c, 0x0000ff01, 0x0000c801);
  return 0;
}

static void __exit cgfix_exit(void)
{
  pr_info("cgfix: unloaded (register changes remain)\n");
}

module_init(cgfix_init);
module_exit(cgfix_exit);
MODULE_DESCRIPTION("Disable BCM96858 XRDP datapath clock auto-gating for RX test");
MODULE_LICENSE("GPL");