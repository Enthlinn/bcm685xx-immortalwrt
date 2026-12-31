# SPDX-License-Identifier: GPL-2.0-only

include $(TOPDIR)/rules.mk

ARCH:=aarch64
BOARD:=bcm6858
BOARDNAME:=Broadcom BCM6858 / BCM96858 (ARMv8A)
FEATURES:=squashfs ramdisk
CPU_TYPE:=cortex-a53
SUBTARGETS:=generic

KERNEL_PATCHVER:=6.18

define Target/Description
	Build firmware images for Broadcom BCM6858/BCM96858 based devices
	(Nokia BGW320-505 bring-up target).
endef

include $(INCLUDE_DIR)/target.mk

KERNELNAME:=Image dtbs

DEFAULT_PACKAGES += kmod-bcm6858-drivers

$(eval $(call BuildTarget))
