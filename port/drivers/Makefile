include $(src)/sdk-flags.mk
obj-m := drv_probe.o bcm_lport_phys.o
drv_probe-y := dummy.o

# lport/ag first: its own ru.h/ru_chip.h/BCM6858_A0_LPORT_AG.h provide the
# LPORT register field macros; the project target rdp_subsystem copy does not.
ccflags-y += -I$(src)/lport/ag
ccflags-y += -I$(src)/compat-include
ccflags-y += $(SDK_INC) $(SDK_DEFS) $(BCM_KF_DEFS)
ccflags-y += -I$(src)/lport -I$(src)/phys
ccflags-y += -DMAC_LPORT -DPHY_CROSSBAR -DMAC_UNIMAC
ccflags-y += -DPHY_6858_EGPHY -DPHY_EXT1 -DPHY_EXT2 -DPHY_EXT3 -DPHY_LPORT_SERDES

LPORT_AG := $(patsubst $(src)/lport/ag/%.c,%,$(wildcard $(src)/lport/ag/*.c))
bcm_lport_phys-y := dummy.o \
	lport/lport_drv.o lport/lport_mdio.o lport/lport_stats.o lport/lport_intr.o \
	lport/lport_proc.o lport/serdes_access.o lport/merlin_direct_access.o \
	$(addprefix lport/ag/,$(addsuffix .o,$(LPORT_AG))) \
	phys/mac_drv.o phys/bus_drv.o phys/phy_drv.o phys/phy_drv_mii.o phys/phy_drv_brcm.o \
	phys/phy_bp_parsing.o phys/phy_drv_crossbar.o phys/bus_drv_6858.o phys/mac_drv_lport.o \
	phys/phy_bp_parsing_6858.o phys/phy_drv_lport.o phys/phy_drv_6858_egphy.o \
	phys/phy_drv_ext1.o phys/phy_drv_ext2.o phys/phy_drv_ext3.o phys/phy_drv_lport_serdes.o
