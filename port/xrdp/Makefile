# SPDX-License-Identifier: GPL-2.0
# Out-of-tree M1/M2 build for the GPL XRDP/RDD closure (port/xrdp).
# Reuses port/rdpa-core/sdk-flags.mk read-only, but never touches its files.

include $(src)/../rdpa-core/sdk-flags.mk

# wired-only POC: drop DHD and BDMF-shell feature macros.
SDK_DEFS := $(filter-out -DCONFIG_DHD_RUNNER,$(SDK_DEFS))

# Default is the read-only M1 probe.  M2 is built explicitly with
#   make ... M=$PWD MO=$PWD/m2-build XRDP_BUILD_M2=1 modules
ifeq ($(XRDP_BUILD_M3),1)
obj-m := xrdp_m3_probe.o
XRDP_PROBE_MOD := xrdp_m3_probe
else ifeq ($(XRDP_BUILD_M2),1)
obj-m := xrdp_m2_probe.o
XRDP_PROBE_MOD := xrdp_m2_probe
else
obj-m := xrdp_poc_probe.o
XRDP_PROBE_MOD := xrdp_poc_probe
endif
include $(src)/gen-src/objects.mk
# objects.mk uses paths relative to gen-src/ (rdd/... and rdp_subsystem/...).
XRDP_GPL_OBJS := $(addprefix gen-src/,$(XRDP_GPL_OBJS))
$(XRDP_PROBE_MOD)-y := $(XRDP_GPL_OBJS) \
	xrdp_poc_stubs.o \
	$(XRDP_PROBE_MOD)_main.o
ifeq ($(XRDP_BUILD_M3),1)
$(XRDP_PROBE_MOD)-y += xrdp_m3_netdev.o xrdp_m3_sfp_dp.o
endif

KBUILD_EXTRA_SYMBOLS += $(src)/../support/Module.symvers
KBUILD_EXTRA_SYMBOLS += $(src)/../bdmf/Module.symvers
KBUILD_EXTRA_SYMBOLS += $(src)/../drivers/Module.symvers

ccflags-y += -I$(src)/../drivers/compat-include
ccflags-y += -include $(src)/../drivers/compat-include/linux/bcm_6_18_compat.h
ccflags-y += -I$(src)/gen-src/rdd -I$(src)/gen-src/rdp_subsystem
# Option A (M1): data_path_init.h / data_path_init_basic.h are NOT copied into
# port/xrdp; they are included at compile time from the vendor tree below.
ccflags-y += -I$(SDK)/rdp/projects/PON_6858/target/rdpa
ccflags-y += -I$(SDK)/rdp/projects/PON_6858/target/rdd
ccflags-y += -I$(SDK)/rdp/drivers/rdp_subsystem/BCM6858 -I$(SDK)/rdp/projects/PON_6858/target/rdp_subsystem
ccflags-y += -I$(SDK)/rdp/projects/PON_6858/target/rdpa_gpl
ccflags-y += -I$(SDK)/rdp/drivers/rdpa_gpl/include
ccflags-y += -I$(SDK)/rdp/projects/PON_6858/target/bdmf/framework
ccflags-y += -I$(SDK)/rdp/projects/PON_6858/target/bdmf/system
ccflags-y += -I$(SDK)/rdp/projects/PON_6858/target/bdmf/system/linux
ccflags-y += -I$(SDK)/rdp/projects/PON_6858/target/bdmf/system/linux/ce
ccflags-y += -I$(SDK)/rdp/drivers/bdmf/framework
ccflags-y += -I$(SDK)/rdp/drivers/bdmf/system
ccflags-y += -I$(SDK)/shared/opensource/include/rdp
ccflags-y += -I$(SDK)/bcmdrivers/opensource/char/rdpa_gpl/impl1/include
ccflags-y += -I$(SDK)/bcmdrivers/opensource/char/rdpa_gpl/impl1/include/autogen
ccflags-y += -I$(SDK)/bcmdrivers/opensource/char/rdpa_gpl_ext/impl1/include
ccflags-y += -I$(SDK)/bcmdrivers/opensource/char/rdpa_gpl_ext/impl1/include/autogen
ccflags-y += $(SDK_INC) $(SDK_DEFS) $(BCM_KF_DEFS)
ccflags-y += -DPHYS_ADDR_64BIT -DDSLCPE -DBCMDRIVER -DPKTC
ccflags-y += -DBDMF_SYSTEM_LINUX -DBDMF_DRIVER_GPL_LAYER
ccflags-y += -DCONFIG_BCM_CACHE_COHERENCY -DBDMF_DEBUG -DNO_BDMF_HANDLE
ccflags-y += --include bl_os_wraper.h

# Read-only M1 audit: keep kbuild from writing anything outside port/xrdp.
XRDP_KO := $(if $(MO),$(MO),$(src))/$(XRDP_PROBE_MOD).ko
.PHONY: audit
audit: modules
	@echo '--- modpost undefined symbols (expect none) ---'
	@modinfo $(XRDP_KO) | sed -n '1,20p'
