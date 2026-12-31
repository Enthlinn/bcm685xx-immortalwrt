include $(src)/sdk-flags.mk
obj-m := bcm_support_probe.o
bcm_support_probe-y := dummy.o boardparms.o bp_funcs.o bcm_gpio_impl1.o bcm_arm_irq.o bcm_legacy_io_map.o bcm_ru_map.o bcm_misc_compat.o bcm_pmc.o bcm_gbpm.o bcm_ubus_credits.o bcm_rdp_dummy.o compat_shims.o bcm_skb_compat.o bcm_mac.o
bcm_support_probe-y += bcm_wan_serdes.o
bcm_support_probe-y += sfp_i2c_bb.o
bcm_support_probe-y += sfp_ae.o
ccflags-y += -I$(src)/../drivers/compat-include
ccflags-y += -include $(src)/../drivers/compat-include/linux/bcm_6_18_compat.h
ccflags-y += -I$(src)/../drivers/lport/ag
ccflags-y += $(SDK_INC) $(SDK_DEFS) $(BCM_KF_DEFS)
ccflags-y += -I$(src) -I$(SDK)/shared/opensource/drivers
