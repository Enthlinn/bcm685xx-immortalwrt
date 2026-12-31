include $(src)/sdk-flags.mk
obj-m := rdpa_gpl_probe.o
rdpa_gpl_probe-y := $(patsubst $(src)/%.c,%.o,$(wildcard $(src)/*.c))
ccflags-y += -I$(src)/../drivers/compat-include
ccflags-y += -include $(src)/../drivers/compat-include/linux/bcm_6_18_compat.h
ccflags-y += -I$(SDK)/rdp/drivers/rdpa_gpl/include
ccflags-y += -I$(SDK)/rdp/projects/PON_6858/target/rdpa_gpl
ccflags-y += -I$(SDK)/bcmdrivers/opensource/char/rdpa_gpl_ext/impl1/include
ccflags-y += -I$(SDK)/bcmdrivers/opensource/char/rdpa_gpl_ext/impl1/include/autogen
ccflags-y += -I$(SDK)/rdp/drivers/bdmf/framework
ccflags-y += -I$(SDK)/rdp/projects/PON_6858/target/bdmf/system
ccflags-y += -I$(SDK)/rdp/projects/PON_6858/target/bdmf/system/linux
ccflags-y += -I$(SDK)/rdp/projects/PON_6858/target/bdmf/system/linux/ce
ccflags-y += -I$(SDK)/rdp/drivers/bdmf/system
ccflags-y += $(SDK_INC) $(SDK_DEFS) $(BCM_KF_DEFS)
ccflags-y += -include rdpa_api.h
