include $(src)/sdk-flags.mk
obj-m := bcm_enet_probe.o
bcm_enet_probe-y := enet.o port.o bp_parsing.o stub.o runner.o rdp_ring.o \
	bcmenet_proc.o phy_drv_pon.o enet_ethtool.o bcmenet_ioctl_compat.o \
	shared/bcmenet_ethtool.o dummy.o

# 6.18 compat: BCM headers + force-included shims
ccflags-y += -I$(src)/../drivers/compat-include
ccflags-y += -include $(src)/../drivers/compat-include/linux/bcm_6_18_compat.h
ccflags-y += $(SDK_INC) $(SDK_DEFS) $(BCM_KF_DEFS)
ccflags-y += -I$(src) -I$(src)/shared -I$(SDK)/shared/opensource
ccflags-y += -DRUNNER -DENET_DEBUG_RX_CPU_TRAFFIC -DENET_INT_COALESCING_ENABLE \
  -DENET_INTERRUPT_COALESCING_TIMEOUT_US=500 -DENET_INTERRUPT_COALESCING_MAX_PKT_CNT=32 \
  -DSUPPORT_ETHTOOL -DGPON -DCC_DROP_PRECEDENCE -DPHY_PON \
  -DSEPARATE_MAC_FOR_WAN_INTERFACES -DIOCTL_COMPAT
