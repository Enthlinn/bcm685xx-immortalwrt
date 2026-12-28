# SPDX-License-Identifier: GPL-2.0-or-later
#
# Makefile for the Broadcom BCM685xx XRDP Ethernet driver.
#

ccflags-y += -Wall -Werror

obj-$(CONFIG_BCM6856_XRDP) += bcm6856_xrdp.o

# BCM6858 (BCM96858) Stage 1 probe / snapshot / LPORT MDIO scanner.
# Built as a separate module object so none of the BCM6856 code paths change.
obj-$(CONFIG_BCM6856_XRDP) += bcm6858_xrdp.o
bcm6858_xrdp-y := bcm6858_xrdp_main.o

bcm6856_xrdp-y := \
	bcm6856_xrdp_main.o \
	bcm6856_mdio5.o \
	bcm6856_sbpm.o \
	bcm6856_serdes.o \
	bcm6856_debug.o
