# SPDX-License-Identifier: GPL-2.0-only

include $(TOPDIR)/rules.mk
include $(INCLUDE_DIR)/image.mk

define Device/Default
  PROFILES := Default $$(DEVICE_NAME)
  KERNEL := kernel-bin
  KERNEL_NAME := Image
  KERNEL_INSTALL := 1
  FILESYSTEMS := squashfs
  IMAGES :=
endef

# M0 bring-up profile: produces the raw Image + bcm96858-bgw320-505.dtb used
# by the CFE TFTP memory-boot flow.  Flash/upgrade images will be added once
# the eMMC and rootfs layout are wired up.
define Device/nokia_bgw320-505
  DEVICE_VENDOR := Nokia
  DEVICE_MODEL := BGW320-505
  DEVICE_DTS := broadcom/bcmbca/bcm96858-bgw320-505
  SUPPORTED_DEVICES := nokia,bgw320-505
endef
TARGET_DEVICES += nokia_bgw320-505

$(eval $(call BuildImage))
