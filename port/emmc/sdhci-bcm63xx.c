// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * sdhci-bcm63xx.c - SDHCI driver for Broadcom BCM63xx/BCM6858 eMMC
 *
 * Port of the Broadcom vendor 4.19.183 driver
 * (drivers/mmc/host/sdhci-bcm63xx.c) to the Linux 6.18 sdhci-pltfm API.
 *
 * Target: Nokia BGW320-505 (BCM96858 / BCM6858) eMMC controller at
 * 0xff858000 (SDHCI core), 0xff858100 (EMMC_TOP_CFG), 0xff858200
 * (EMMC_BOOT) and 0xff858300 (AHBSS_CTRL), GIC SPI 95.
 *
 * Vendor 96858 specifics preserved:
 *   - force PIO mode (no DMA/ADMA)
 *   - SDHCI_QUIRK2_STOP_WITH_TC
 *   - sd_pin_sel = 1 in EMMC_TOP_CFG+0x54
 *   - FORCE_EMMC_BOOT_STRAP in AHBSS_CTRL+0x00
 *   - clear EMMC_BOOT_ENABLE while EMMC_BOOT status reports boot mode
 *   - no card-detect external IRQ (BGW320-505 has no SD card-detect
 *     boardparm; eMMC is soldered, DT marks it non-removable)
 *
 * Unlike vendor 4.19, no PMC base-clock reprogramming is attempted:
 * pmc_sdhci.c has no CONFIG_BCM96858 PLL entry and the vendor DTS has no
 * clock-frequency, so the controller's hardware CAPS base clock is used.
 */
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/err.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/pm.h>
#include <linux/mmc/host.h>

#include "sdhci.h"
#include "sdhci-pltfm.h"

#define SDHCI_BCM63XX_TOPCFG_SD_PIN_SEL_OFFSET		0x54
#define SDHCI_BCM63XX_TOPCFG_SD_PIN_SEL_VAL		0x01

#define SDHCI_BCM63XX_BOOT_MAIN_CTL_OFFSET		0x00
#define SDHCI_BCM63XX_BOOT_EMMC_BOOT_ENABLE_VAL		0x01
#define SDHCI_BCM63XX_BOOT_STATUS_OFFSET		0x04
#define SDHCI_BCM63XX_BOOT_EMMC_BOOT_MODE_MASK		0x01
#define SDHCI_BCM63XX_BOOT_POLL_RETRIES			100

#define SDHCI_BCM63XX_AHBSS_CTRL_CFG_OFFSET		0x00
#define SDHCI_BCM63XX_AHBSS_CTRL_FORCE_EMMC_BOOTSTRAP_VAL	0x01

static unsigned int sdhci_bcm63xx_get_max_clock(struct sdhci_host *host)
{
	struct sdhci_pltfm_host *pltfm_host = sdhci_priv(host);

	/* Only called by sdhci core if CAPS reports a zero base clock. */
	if (pltfm_host->clk)
		return clk_get_rate(pltfm_host->clk);
	return 200000000;
}

static const struct sdhci_ops sdhci_bcm63xx_ops = {
	.set_clock		= sdhci_set_clock,
	.set_bus_width		= sdhci_set_bus_width,
	.reset			= sdhci_reset,
	.set_uhs_signaling	= sdhci_set_uhs_signaling,
	.get_max_clock		= sdhci_bcm63xx_get_max_clock,
};

static const struct sdhci_pltfm_data sdhci_bcm63xx_pdata = {
	.ops		= &sdhci_bcm63xx_ops,
	/* BCM96858 vendor driver forces PIO mode (no DMA/ADMA). */
	.quirks		= SDHCI_QUIRK_BROKEN_ADMA | SDHCI_QUIRK_BROKEN_DMA,
	.quirks2	= SDHCI_QUIRK2_STOP_WITH_TC,
};

static int sdhci_bcm63xx_apply_straps(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	void __iomem *topcfg, *ahbss, *boot;
	u32 val;
	int i;

	topcfg = devm_platform_ioremap_resource_byname(pdev, "sdhci-topcfg");
	if (IS_ERR(topcfg)) {
		dev_err(dev, "failed to map sdhci-topcfg: %pe\n", topcfg);
		return PTR_ERR(topcfg);
	}

	ahbss = devm_platform_ioremap_resource_byname(pdev, "sdhci-ahbss-ctrl");
	if (IS_ERR(ahbss)) {
		dev_err(dev, "failed to map sdhci-ahbss-ctrl: %pe\n", ahbss);
		return PTR_ERR(ahbss);
	}

	boot = devm_platform_ioremap_resource_byname(pdev, "sdhci-boot");
	if (IS_ERR(boot)) {
		dev_err(dev, "failed to map sdhci-boot: %pe\n", boot);
		return PTR_ERR(boot);
	}

	/* Select the eMMC pinmux path (vendor 4.19 order). */
	writel(SDHCI_BCM63XX_TOPCFG_SD_PIN_SEL_VAL,
	       topcfg + SDHCI_BCM63XX_TOPCFG_SD_PIN_SEL_OFFSET);

	/* Force the eMMC boot strap so the eMMC signals are enabled. */
	val = readl(ahbss + SDHCI_BCM63XX_AHBSS_CTRL_CFG_OFFSET);
	val |= SDHCI_BCM63XX_AHBSS_CTRL_FORCE_EMMC_BOOTSTRAP_VAL;
	writel(val, ahbss + SDHCI_BCM63XX_AHBSS_CTRL_CFG_OFFSET);

	/* If the controller is still in eMMC boot mode, leave it. */
	for (i = 0; i < SDHCI_BCM63XX_BOOT_POLL_RETRIES; i++) {
		val = readl(boot + SDHCI_BCM63XX_BOOT_STATUS_OFFSET);
		if (!(val & SDHCI_BCM63XX_BOOT_EMMC_BOOT_MODE_MASK))
			return 0;

		val = readl(boot + SDHCI_BCM63XX_BOOT_MAIN_CTL_OFFSET);
		val &= ~SDHCI_BCM63XX_BOOT_EMMC_BOOT_ENABLE_VAL;
		writel(val, boot + SDHCI_BCM63XX_BOOT_MAIN_CTL_OFFSET);
		usleep_range(1000, 2000);
	}

	dev_err(dev, "timed out leaving eMMC boot mode\n");
	return -ETIMEDOUT;
}

static int sdhci_bcm63xx_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct sdhci_pltfm_host *pltfm_host;
	struct sdhci_host *host;
	struct clk *clk;
	int ret;

	ret = sdhci_bcm63xx_apply_straps(pdev);
	if (ret)
		return ret;

	host = sdhci_pltfm_init(pdev, &sdhci_bcm63xx_pdata, 0);
	if (IS_ERR(host))
		return PTR_ERR(host);

	pltfm_host = sdhci_priv(host);

	/*
	 * Optional core clock (fixed-clock periph_clk on BGW320-505).
	 * Do not derive pltfm_host->clock from it: vendor 4.19 leaves
	 * pltfm_host->clock to the optional DT clock-frequency and uses
	 * the hardware CAPS base clock when absent (as in vendor DTB).
	 */
	clk = devm_clk_get_optional_enabled(dev, NULL);
	if (IS_ERR(clk))
		return dev_err_probe(dev, PTR_ERR(clk),
				     "failed to get/enable core clock\n");
	pltfm_host->clk = clk;

	ret = mmc_of_parse(host->mmc);
	if (ret)
		return dev_err_probe(dev, ret,
				     "failed to parse MMC OF properties\n");

	/* Parse standard SDHCI DT properties (bus-width, no-1-8-v, ...). */
	sdhci_get_property(pdev);

	if (pltfm_host->clock)
		dev_info(dev, "DT clock-frequency %u Hz ignored; using hardware CAPS base clock\n",
			 pltfm_host->clock);

	ret = sdhci_add_host(host);
	if (ret)
		return dev_err_probe(dev, ret, "failed to add SDHCI host\n");

	dev_info(dev, "BCM63xx eMMC host ready (max_clk=%u Hz, core_clk=%lu Hz)\n",
		 host->max_clk, pltfm_host->clk ? clk_get_rate(pltfm_host->clk) : 0UL);

	return 0;
}

static void sdhci_bcm63xx_remove(struct platform_device *pdev)
{
	sdhci_pltfm_remove(pdev);
}

#ifdef CONFIG_PM_SLEEP
static int sdhci_bcm63xx_suspend(struct device *dev)
{
	struct sdhci_host *host = dev_get_drvdata(dev);
	struct sdhci_pltfm_host *pltfm_host = sdhci_priv(host);
	int ret;

	if (host->tuning_mode != SDHCI_TUNING_MODE_3)
		mmc_retune_needed(host->mmc);

	ret = sdhci_suspend_host(host);
	if (ret)
		return ret;

	if (pltfm_host->clk)
		clk_disable_unprepare(pltfm_host->clk);
	return 0;
}

static int sdhci_bcm63xx_resume(struct device *dev)
{
	struct sdhci_host *host = dev_get_drvdata(dev);
	struct sdhci_pltfm_host *pltfm_host = sdhci_priv(host);
	int ret;

	if (pltfm_host->clk) {
		ret = clk_prepare_enable(pltfm_host->clk);
		if (ret)
			return ret;
	}

	ret = sdhci_resume_host(host);
	if (ret && pltfm_host->clk)
		clk_disable_unprepare(pltfm_host->clk);
	return ret;
}
#endif

static const struct dev_pm_ops sdhci_bcm63xx_pmops = {
	SET_SYSTEM_SLEEP_PM_OPS(sdhci_bcm63xx_suspend, sdhci_bcm63xx_resume)
};

static const struct of_device_id sdhci_bcm63xx_of_match[] = {
	{ .compatible = "brcm,bcm63xx-sdhci" },
	{ }
};
MODULE_DEVICE_TABLE(of, sdhci_bcm63xx_of_match);

static struct platform_driver sdhci_bcm63xx_driver = {
	.probe	= sdhci_bcm63xx_probe,
	.remove	= sdhci_bcm63xx_remove,
	.driver	= {
		.name		= "sdhci-bcm63xx",
		.of_match_table	= sdhci_bcm63xx_of_match,
		.pm		= &sdhci_bcm63xx_pmops,
	},
};
module_platform_driver(sdhci_bcm63xx_driver);

MODULE_DESCRIPTION("SDHCI driver for Broadcom BCM63xx/BCM6858 eMMC");
MODULE_AUTHOR("Broadcom Corporation; Linux 6.18 port");
MODULE_LICENSE("GPL v2");
