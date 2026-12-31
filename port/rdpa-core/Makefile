include $(src)/sdk-flags.mk
obj-m := rdpa_core_probe.o
rdpa_core_probe-y := \
	rdpa/rdpa_module.o \
	rdpa/rdpa_types.o \
	rdpa/rdpa_common.o \
	rdpa/rdpa_common_ex.o \
	rdpa/rdpa_rdd_map.o \
	rdpa/rdpa_cpu.o \
	rdpa/rdpa_cpu_ex.o \
	rdpa/bgw_txhold.o \
	rdpa/rdpa_vlan_action.o \
	rdpa/rdpa_vlan_action_ex.o \
	rdpa/rdpa_policer.o \
	rdpa/rdpa_policer_ex.o \
	rdpa/rdpa_vlan.o \
	rdpa/rdpa_vlan_ex.o \
	rdpa/rdpa_ip_class_ex.o \
	rdpa/rdpa_ip_class.o \
	rdpa/rdpa_iptv_ex.o \
	rdpa/rdpa_iptv.o \
	rdpa/rdpa_filter.o \
	rdpa/rdpa_filter_ex.o \
	rdpa/rdpa_qos_mapper.o \
	rdpa/rdpa_tc_to_queue.o \
	rdpa/rdpa_tc_to_queue_ex.o \
	rdpa/rdpa_pbit_to_queue.o \
	rdpa/rdpa_pbit_to_queue_ex.o \
	rdpa/rdpa_pbit_to_gem.o \
	rdpa/rdpa_dscp_to_pbit.o \
	rdpa/rdpa_dscp_to_pbit_ex.o \
	rdpa/rdpa_gem.o \
	rdpa/rdpa_gem_ex.o \
	rdpa/rdpa_tcont.o \
	rdpa/rdpa_tcont_ex.o \
	rdpa/rdpa_llid.o \
	rdpa/rdpa_llid_ex.o \
	rdpa/rdpa_bridge.o \
	rdpa/rdpa_bridge_ex.o \
	rdpa/rdpa_egress_tm.o \
	rdpa/rdpa_egress_tm_ex.o \
	rdpa/rdpa_ingress_class.o \
	rdpa/rdpa_ingress_class_ex.o \
	rdpa/rdpa_port_ex.o \
	rdpa/rdpa_port.o \
	rdpa/rdpa_system_ex.o \
	rdpa/rdpa_system.o \
	rdpa/rdpa_system_hw_cfg.o \
	rdpa/rdpa_wlan_mcast.o \
	rdpa/rdpa_wlan_mcast_ex.o \
	rdpa/rdpa_dhd_helper.o \
	rdpa/rdpa_dhd_helper_ex.o \
	rdpa/rdpa_dhd_sim.o \
	rdpa/misc_shell.o \
	rdpa/rdpa_module_fini.o \
	rdd/rdd_ag_bridge.o \
	rdd/rdd_ag_cpu_rx.o \
	rdd/rdd_ag_dhd_tx_post.o \
	rdd/rdd_ag_ds_tm.o \
	rdd/rdd_ag_processing.o \
	rdd/rdd_ag_us_tm.o \
	rdd/rdd_basic_rate_limiter.o \
	rdd/rdd_basic_scheduler.o \
	rdd/rdd_bridge.o \
	rdd/rdd_common.o \
	rdd/rdd_complex_rate_limiter.o \
	rdd/rdd_complex_scheduler.o \
	rdd/rdd_cpu_rx.o \
	rdd/rdd_crc.o \
	rdd/rdd_data_structures_auto.o \
	rdd/rdd_dhd_helper.o \
	rdd/rdd_dhd_helper_shell.o \
	rdd/rdd_dscp_to_pbit.o \
	rdd/rdd_ghost_reporting.o \
	rdd/rdd_ic_common.o \
	rdd/rdd_ingress_filter.o \
	rdd/rdd_init.o \
	rdd/rdd_ip_class.o \
	rdd/rdd_iptv.o \
	rdd/rdd_iptv_processing.o \
	rdd/rdd_map_auto.o \
	rdd/rdd_mirroring.o \
	rdd/rdd_overall_rate_limiter.o \
	rdd/rdd_qos_mapper.o \
	rdd/rdd_runner_reg_dump.o \
	rdd/rdd_runner_reg_dump_addrs.o \
	rdd/rdd_runner_tasks_auto.o \
	rdd/rdd_scheduling.o \
	rdd/rdd_shell.o \
	rdd/rdd_simulator.o \
	rdd/rdd_spdsvc.o \
	rdd/rdd_tcam_ic.o \
	rdd/rdd_tunnels_parsing.o \
	rdd/rdd_tuple_lkp.o \
	rdd/rdd_wlan_mcast.o \
	rdd/rdd_wlan_mcast_common.o \
	rdp_subsystem/XRDP_AG.o \
	rdp_subsystem/XRDP_BAC_IF_AG.o \
	rdp_subsystem/XRDP_BBH_RX_AG.o \
	rdp_subsystem/XRDP_BBH_TX_AG.o \
	rdp_subsystem/XRDP_CNPL_AG.o \
	rdp_subsystem/XRDP_DEBUG_BUS_AG.o \
	rdp_subsystem/XRDP_DMA_AG.o \
	rdp_subsystem/XRDP_DQM_AG.o \
	rdp_subsystem/XRDP_DSPTCHR_AG.o \
	rdp_subsystem/XRDP_FPM_AG.o \
	rdp_subsystem/XRDP_HASH_AG.o \
	rdp_subsystem/XRDP_NATC_AG.o \
	rdp_subsystem/XRDP_NATC_CFG_AG.o \
	rdp_subsystem/XRDP_NATC_CTRS_AG.o \
	rdp_subsystem/XRDP_NATC_DDR_CFG_AG.o \
	rdp_subsystem/XRDP_NATC_ENG_AG.o \
	rdp_subsystem/XRDP_NATC_INDIR_AG.o \
	rdp_subsystem/XRDP_NATC_KEY_MASK_AG.o \
	rdp_subsystem/XRDP_PSRAM_AG.o \
	rdp_subsystem/XRDP_QM_AG.o \
	rdp_subsystem/XRDP_RNR_CNTXT_AG.o \
	rdp_subsystem/XRDP_RNR_INST_AG.o \
	rdp_subsystem/XRDP_RNR_MEM_AG.o \
	rdp_subsystem/XRDP_RNR_PRED_AG.o \
	rdp_subsystem/XRDP_RNR_QUAD_AG.o \
	rdp_subsystem/XRDP_RNR_REGS_AG.o \
	rdp_subsystem/XRDP_SBPM_AG.o \
	rdp_subsystem/XRDP_TCAM_AG.o \
	rdp_subsystem/XRDP_UBUS_MSTR_AG.o \
	rdp_subsystem/XRDP_UBUS_SLV_AG.o \
	rdp_subsystem/XRDP_XLIF_EEE_AG.o \
	rdp_subsystem/XRDP_XLIF_RX_FLOW_CONTROL_AG.o \
	rdp_subsystem/XRDP_XLIF_RX_IF_AG.o \
	rdp_subsystem/XRDP_XLIF_TX_FLOW_CONTROL_AG.o \
	rdp_subsystem/XRDP_XLIF_TX_IF_AG.o \
	rdp_subsystem/data_path_init.o \
	rdp_subsystem/drv_shell.o \
	rdp_subsystem/fw_binary_auto.o \
	rdp_subsystem/predict_runner_fw_0.o \
	rdp_subsystem/predict_runner_fw_1.o \
	rdp_subsystem/predict_runner_fw_2.o \
	rdp_subsystem/predict_runner_fw_3.o \
	rdp_subsystem/predict_runner_fw_4.o \
	rdp_subsystem/rdp_common.o \
	rdp_subsystem/rdp_cpu_ring.o \
	rdp_subsystem/rdp_cpu_sim.o \
	rdp_subsystem/rdp_drv_bac_if.o \
	rdp_subsystem/rdp_drv_bbh_rx.o \
	rdp_subsystem/rdp_drv_bbh_tx.o \
	rdp_subsystem/rdp_drv_bkpt.o \
	rdp_subsystem/rdp_drv_cnpl.o \
	rdp_subsystem/rdp_drv_cntr.o \
	rdp_subsystem/rdp_drv_dhd.o \
	rdp_subsystem/rdp_drv_dis_reor.o \
	rdp_subsystem/rdp_drv_dma.o \
	rdp_subsystem/rdp_drv_dqm.o \
	rdp_subsystem/rdp_drv_fpm.o \
	rdp_subsystem/rdp_drv_hash.o \
	rdp_subsystem/rdp_drv_natc.o \
	rdp_subsystem/rdp_drv_policer.o \
	rdp_subsystem/rdp_drv_proj_cntr.o \
	rdp_subsystem/rdp_drv_psram.o \
	rdp_subsystem/rdp_drv_qm.o \
	rdp_subsystem/rdp_drv_rnr.o \
	rdp_subsystem/rdp_drv_sbpm.o \
	rdp_subsystem/rdp_drv_shell.o \
	rdp_subsystem/rdp_drv_system.o \
	rdp_subsystem/rdp_drv_tcam.o \
	rdp_subsystem/rdp_platform.o \
	rdp_subsystem/ru.o \
	rdp_subsystem/runner_fw_0.o \
	rdp_subsystem/runner_fw_1.o \
	rdp_subsystem/runner_fw_2.o \
	rdp_subsystem/runner_fw_3.o \
	rdp_subsystem/runner_fw_4.o \
	rdp_subsystem/xrdp_drv_bac_if_ag.o \
	rdp_subsystem/xrdp_drv_bbh_rx_ag.o \
	rdp_subsystem/xrdp_drv_bbh_tx_ag.o \
	rdp_subsystem/xrdp_drv_cnpl_ag.o \
	rdp_subsystem/xrdp_drv_dma_ag.o \
	rdp_subsystem/xrdp_drv_dqm_ag.o \
	rdp_subsystem/xrdp_drv_drivers_common_ag.o \
	rdp_subsystem/xrdp_drv_dsptchr_ag.o \
	rdp_subsystem/xrdp_drv_fpm_ag.o \
	rdp_subsystem/xrdp_drv_hash_ag.o \
	rdp_subsystem/xrdp_drv_natc_ag.o \
	rdp_subsystem/xrdp_drv_natc_cfg_ag.o \
	rdp_subsystem/xrdp_drv_natc_ctrs_ag.o \
	rdp_subsystem/xrdp_drv_natc_ddr_cfg_ag.o \
	rdp_subsystem/xrdp_drv_natc_eng_ag.o \
	rdp_subsystem/xrdp_drv_natc_indir_ag.o \
	rdp_subsystem/xrdp_drv_natc_key_mask_ag.o \
	rdp_subsystem/xrdp_drv_psram_ag.o \
	rdp_subsystem/xrdp_drv_qm_ag.o \
	rdp_subsystem/xrdp_drv_rnr_cntxt_ag.o \
	rdp_subsystem/xrdp_drv_rnr_inst_ag.o \
	rdp_subsystem/xrdp_drv_rnr_mem_ag.o \
	rdp_subsystem/xrdp_drv_rnr_pred_ag.o \
	rdp_subsystem/xrdp_drv_rnr_quad_ag.o \
	rdp_subsystem/xrdp_drv_rnr_regs_ag.o \
	rdp_subsystem/xrdp_drv_sbpm_ag.o \
	rdp_subsystem/xrdp_drv_tcam_ag.o \
	rdp_subsystem/xrdp_drv_ubus_mstr_ag.o \
	rdp_subsystem/xrdp_drv_ubus_slv_ag.o \
	rdp_subsystem/xrdp_drv_xlif_eee_ag.o \
	rdp_subsystem/xrdp_drv_xlif_rx_flow_control_ag.o \
	rdp_subsystem/xrdp_drv_xlif_rx_if_ag.o \
	rdp_subsystem/xrdp_drv_xlif_tx_flow_control_ag.o \
	rdp_subsystem/xrdp_drv_xlif_tx_if_ag.o
ccflags-y += -I$(src)/../drivers/compat-include
ccflags-y += -include $(src)/../drivers/compat-include/linux/bcm_6_18_compat.h
ccflags-y += -I$(src)/rdpa -I$(src)/rdd -I$(src)/rdp_subsystem -I$(src)/rdp_subsystem/RU
ccflags-y += -I$(SDK)/rdp/projects/PON_6858/target/rdpa
ccflags-y += -I$(SDK)/rdp/projects/PON_6858/target/rdd
ccflags-y += -I$(SDK)/rdp/projects/PON_6858/target/rdp_subsystem
ccflags-y += -I$(SDK)/rdp/projects/PON_6858/target/rdpa_gpl
ccflags-y += -I$(SDK)/rdp/drivers/rdpa_gpl/include
ccflags-y += -I$(SDK)/rdp/projects/PON_6858/target/bdmf/framework
ccflags-y += -I$(SDK)/rdp/projects/PON_6858/target/bdmf/system
ccflags-y += -I$(SDK)/rdp/projects/PON_6858/target/bdmf/system/linux
ccflags-y += -I$(SDK)/rdp/projects/PON_6858/target/bdmf/system/linux/ce
ccflags-y += -I$(SDK)/rdp/projects/PON_6858/target/bdmf/shell
ccflags-y += -I$(SDK)/rdp/drivers/bdmf/framework
ccflags-y += -I$(SDK)/rdp/drivers/bdmf/system
ccflags-y += -I$(SDK)/bcmdrivers/broadcom/net/wl/bcm96858/include
ccflags-y += -I$(SDK)/bcmdrivers/broadcom/net/wl/bcm96858/main/src/include
ccflags-y += -I$(SDK)/bcmdrivers/broadcom/net/wl/shared/impl1
ccflags-y += -I$(SDK)/shared/opensource/include/rdp
ccflags-y += -I$(SDK)/bcmdrivers/opensource/char/rdpa_gpl/impl1/include
ccflags-y += -I$(SDK)/bcmdrivers/opensource/char/rdpa_gpl/impl1/include/autogen
ccflags-y += -I$(SDK)/bcmdrivers/opensource/char/rdpa_gpl_ext/impl1/include
ccflags-y += -I$(SDK)/bcmdrivers/opensource/char/rdpa_gpl_ext/impl1/include/autogen
ccflags-y += -I$(SDK)/bcmdrivers/broadcom/char/pon_drv/impl1
ccflags-y += -I$(SDK)/bcmdrivers/opensource/char/fpm/impl1
ccflags-y += $(SDK_INC) $(SDK_DEFS) $(BCM_KF_DEFS)
ccflags-y += -DPHYS_ADDR_64BIT -DDSLCPE -DBCMDRIVER -DPKTC -DBDMF_SYSTEM_LINUX -DUSE_BDMF_SHELL -DBDMF_DRIVER_GPL_LAYER -DCONFIG_BCM_CACHE_COHERENCY -DBDMF_DEBUG
ccflags-y += --include bl_os_wraper.h
