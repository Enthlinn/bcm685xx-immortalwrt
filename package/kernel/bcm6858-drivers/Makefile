# SPDX-License-Identifier: GPL-2.0-only
#
# Broadcom BCM6858/BCM96858 vendor driver stack for Nokia BGW320-505.
# Sources are kept in ../../../../port/ (relative to the ImmortalWrt tree) and
# copied into the package build dir; edits belong in port/ and are picked up
# by the next package build.

include $(TOPDIR)/rules.mk
include $(INCLUDE_DIR)/kernel.mk

PKG_NAME:=bcm6858-drivers
PKG_RELEASE:=1
PKG_LICENSE:=GPL-2.0-only

include $(INCLUDE_DIR)/package.mk

PORT_DIR:=$(TOPDIR)/../port
BCM_SDK_DIR:=$(TOPDIR)/../vendor/broadcom-sdk
BCM_MODULE_DIRS:=support drivers bdmf rdpa_gpl rdpa-core enet emmc

define KernelPackage/bcm6858-drivers
  SUBMENU:=Network Devices
  TITLE:=Broadcom BCM6858/BGW320 vendor ethernet and RDPA stack
  DEPENDS:=@TARGET_bcm6858
  FILES:= \
	$(PKG_BUILD_DIR)/support/bcm_support_probe.ko \
	$(PKG_BUILD_DIR)/drivers/bcm_lport_phys.ko \
	$(PKG_BUILD_DIR)/bdmf/bdmf_probe.ko \
	$(PKG_BUILD_DIR)/rdpa_gpl/rdpa_gpl_probe.ko \
	$(PKG_BUILD_DIR)/enet/bcm_enet_probe.ko \
	$(PKG_BUILD_DIR)/rdpa-core/rdpa_core_probe.ko \
	$(PKG_BUILD_DIR)/emmc/sdhci-bcm63xx.ko
  AUTOLOAD:=$(call AutoLoad,40,bcm_support_probe bdmf_probe bcm_lport_phys rdpa_gpl_probe rdpa_core_probe bcm_enet_probe sdhci_bcm63xx)
endef

define KernelPackage/bcm6858-drivers/description
  Out-of-tree Broadcom BCM6858 (BCM96858) support, lport/phys, BDMF,
  RDPA GPL/core and ENET drivers adapted to Linux 6.18 for the Nokia
  BGW320-505 bring-up target, plus the eMMC SDHCI host driver.
endef

define Build/Prepare
	rm -rf $(PKG_BUILD_DIR)
	mkdir -p $(PKG_BUILD_DIR)
	$(foreach d,$(BCM_MODULE_DIRS),cp -a $(PORT_DIR)/$(d) $(PKG_BUILD_DIR)/$(d); )
	find $(PKG_BUILD_DIR) -type f \( -name '*.o' -o -name '*.ko' -o -name '*.cmd' \
		-o -name '*.mod' -o -name '*.mod.c' -o -name 'Module.symvers' \
		-o -name 'modules.order' -o -name '*.log' -o -name '*.orig-bgw' \) -delete
	find $(PKG_BUILD_DIR) -type d \( -name logs -o -name .tmp_versions \) -prune -exec rm -rf {} +
endef

define Build/Compile
	$(KERNEL_MAKE) M=$(PKG_BUILD_DIR)/support SDK=$(BCM_SDK_DIR) modules
	$(KERNEL_MAKE) M=$(PKG_BUILD_DIR)/drivers SDK=$(BCM_SDK_DIR) \
		KBUILD_EXTRA_SYMBOLS="$(PKG_BUILD_DIR)/support/Module.symvers" modules
	$(KERNEL_MAKE) M=$(PKG_BUILD_DIR)/bdmf SDK=$(BCM_SDK_DIR) \
		KBUILD_EXTRA_SYMBOLS="$(PKG_BUILD_DIR)/support/Module.symvers" modules
	$(KERNEL_MAKE) M=$(PKG_BUILD_DIR)/rdpa_gpl SDK=$(BCM_SDK_DIR) \
		KBUILD_EXTRA_SYMBOLS="$(PKG_BUILD_DIR)/support/Module.symvers $(PKG_BUILD_DIR)/bdmf/Module.symvers" modules
	$(KERNEL_MAKE) M=$(PKG_BUILD_DIR)/rdpa-core SDK=$(BCM_SDK_DIR) \
		KBUILD_EXTRA_SYMBOLS="$(PKG_BUILD_DIR)/support/Module.symvers $(PKG_BUILD_DIR)/drivers/Module.symvers $(PKG_BUILD_DIR)/bdmf/Module.symvers $(PKG_BUILD_DIR)/rdpa_gpl/Module.symvers" modules
	$(KERNEL_MAKE) M=$(PKG_BUILD_DIR)/enet SDK=$(BCM_SDK_DIR) \
		KBUILD_EXTRA_SYMBOLS="$(PKG_BUILD_DIR)/support/Module.symvers $(PKG_BUILD_DIR)/drivers/Module.symvers $(PKG_BUILD_DIR)/bdmf/Module.symvers $(PKG_BUILD_DIR)/rdpa_gpl/Module.symvers $(PKG_BUILD_DIR)/rdpa-core/Module.symvers" modules
	$(KERNEL_MAKE) M=$(PKG_BUILD_DIR)/emmc modules
endef

$(eval $(call KernelPackage,bcm6858-drivers))
