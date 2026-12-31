include $(src)/sdk-flags.mk
obj-m := bdmf_probe.o
bdmf_probe-y := \
	framework/bdmf_init.o framework/bdmf_attr.o framework/bdmf_memarea.o \
	framework/bdmf_utils.o framework/bdmf_type.o framework/bdmf_object.o \
	framework/bdmf_trace.o framework/bdmf_mon.o framework/bdmf_history.o \
	framework/bdmf_fini.o \
	system/bdmf_session.o system/bdmf_errno.o \
	system/linux/bdmf_chrdev.o system/linux/bdmf_system_common.o \
	system/linux/ce/bdmf_system.o \
	shell/bdmf_shell.o shell/linenoise/linenoise.o

ccflags-y += -I$(src)/../drivers/compat-include
ccflags-y += -include $(src)/../drivers/compat-include/linux/bcm_6_18_compat.h
ccflags-y += -I$(src)/framework -I$(src)/system -I$(src)/system/linux
ccflags-y += -I$(src)/system/linux/ce -I$(src)/shell -I$(src)/shell/linenoise
ccflags-y += -I$(SDK)/rdp/drivers/bdmf/framework
ccflags-y += -I$(SDK)/rdp/drivers/bdmf/system
ccflags-y += -I$(SDK)/rdp/drivers/bdmf/shell
ccflags-y += -I$(SDK)/rdp/drivers/bdmf/shell/linenoise
ccflags-y += $(SDK_INC) $(SDK_DEFS) $(BCM_KF_DEFS)
ccflags-y += -DBDMF_SYSTEM_LINUX -DBDMF_SHELL -DCONFIG_LINENOISE
ccflags-y += -DLINENOISE_DISABLE_HIST_SAVE -DBDMF_HISTORY
