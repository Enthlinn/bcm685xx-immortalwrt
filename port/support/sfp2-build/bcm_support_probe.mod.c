#include <linux/module.h>
#include <linux/export-internal.h>
#include <linux/compiler.h>

MODULE_INFO(name, KBUILD_MODNAME);

__visible struct module __this_module
__section(".gnu.linkonce.this_module") = {
	.name = KBUILD_MODNAME,
	.init = init_module,
#ifdef CONFIG_MODULE_UNLOAD
	.exit = cleanup_module,
#endif
	.arch = MODULE_ARCH_INIT,
};

KSYMTAB_FUNC(BpGetBoardId, "", "");
KSYMTAB_FUNC(BpGetAttachedInfo, "", "");
KSYMTAB_FUNC(BpGetEthernetMacInfoArrayPtr, "", "");
KSYMTAB_FUNC(BpGet10GTxDisGpio, "", "");
KSYMTAB_FUNC(BpGetLedsAdvancedInfo, "", "");
KSYMTAB_FUNC(bcm_gpio_get_dir, "", "");
KSYMTAB_FUNC(bcm_gpio_set_dir, "", "");
KSYMTAB_FUNC(bcm_gpio_get_data, "", "");
KSYMTAB_FUNC(bcm_gpio_set_data, "", "");
KSYMTAB_FUNC(BcmHalMapInterruptEx, "", "");
KSYMTAB_FUNC(BcmHalMapInterrupt, "", "");
KSYMTAB_FUNC(enable_brcm_irq_irq, "", "");
KSYMTAB_FUNC(disable_brcm_irq_irq, "", "");
KSYMTAB_FUNC(BcmHalSetIrqAffinity, "", "");
KSYMTAB_FUNC(BcmHalExternalIrqClear, "", "");
KSYMTAB_FUNC(BcmHalExternalIrqMask, "", "");
KSYMTAB_FUNC(BcmHalExternalIrqUnmask, "", "");
KSYMTAB_DATA(bcm_legacy_irq_map, "", "");
KSYMTAB_DATA(bcm_io_block_address, "", "");
KSYMTAB_DATA(bcm_io_blocks, "", "");
KSYMTAB_FUNC(bcm_io_block_virt_base_get, "", "");
KSYMTAB_FUNC(remap_ru_block_addrs, "", "");
KSYMTAB_FUNC(remap_ru_block_single, "", "");
KSYMTAB_FUNC(xrdp_virt2phys, "", "");
KSYMTAB_FUNC(BcmMemReserveGetByName, "", "");
KSYMTAB_FUNC(bcm_misc_xfi_port_get, "", "");
KSYMTAB_FUNC(ReadBPCMRegister, "", "");
KSYMTAB_FUNC(WriteBPCMRegister, "", "");
KSYMTAB_FUNC(bcm_pmc_xrdp_init, "", "");
KSYMTAB_FUNC(bcm_pmc_wan_init, "", "");
KSYMTAB_FUNC(get_rdp_freq, "", "");
KSYMTAB_DATA(gbpm_g, "", "");
KSYMTAB_FUNC(gbpm_get_dyn_buf_level, "", "");
KSYMTAB_FUNC(gbpm_resv_rx_buf, "", "");
KSYMTAB_FUNC(gbpm_unresv_rx_buf, "", "");
KSYMTAB_FUNC(gbpm_alloc_mult_buf, "", "");
KSYMTAB_FUNC(gbpm_free_mult_buf, "", "");
KSYMTAB_FUNC(gbpm_alloc_buf, "", "");
KSYMTAB_FUNC(gbpm_free_buf, "", "");
KSYMTAB_FUNC(gbpm_get_total_bufs, "", "");
KSYMTAB_FUNC(gbpm_get_avail_bufs, "", "");
KSYMTAB_FUNC(gbpm_get_max_dyn_bufs, "", "");
KSYMTAB_FUNC(gbpm_queue_work, "", "");
KSYMTAB_FUNC(gbpm_bind, "", "");
KSYMTAB_FUNC(gbpm_unbind, "", "");
KSYMTAB_DATA(g_board_size_power_of_2, "", "");
KSYMTAB_FUNC(log2_32, "", "");
KSYMTAB_FUNC(ubus_master_set_token_credits, "", "");
KSYMTAB_FUNC(ubus_master_decode_wnd_cfg, "", "");
KSYMTAB_FUNC(bcm_ubus_config, "", "");
KSYMTAB_DATA(rdp_dummy_dev, "", "");
KSYMTAB_FUNC(bcmFun_reg, "", "");
KSYMTAB_FUNC(bcmFun_dereg, "", "");
KSYMTAB_FUNC(bcmFun_get, "", "");
KSYMTAB_FUNC(blog_lock, "", "");
KSYMTAB_FUNC(blog_unlock, "", "");
KSYMTAB_FUNC(_blog_emit, "", "");
KSYMTAB_FUNC(blog_finit_locked, "", "");
KSYMTAB_FUNC(blog_finit, "", "");
KSYMTAB_FUNC(skb_header_alloc, "", "");
KSYMTAB_FUNC(fkb_free, "", "");
KSYMTAB_FUNC(bcm_tcp_v4_recv, "", "");
KSYMTAB_DATA(mac_drv_unimac, "", "");
KSYMTAB_FUNC(kerSysGetExtIntInfo, "", "");
KSYMTAB_FUNC(kerSysScratchPadGet, "", "");
KSYMTAB_FUNC(kerSysScratchPadSet, "", "");
KSYMTAB_FUNC(dev_kfree_skb_thread, "", "");
KSYMTAB_FUNC(skb_headerinit, "", "");
KSYMTAB_FUNC(kerSysGetMacAddress, "", "");
KSYMTAB_FUNC(kerSysReleaseMacAddress, "", "");
KSYMTAB_FUNC(wan_serdes_config, "", "");
KSYMTAB_FUNC(wan_serdes_type_get, "", "");
KSYMTAB_FUNC(wan_serdes_auto_init, "", "");
KSYMTAB_FUNC(wan_register_pmd_prbs_callback, "", "");
KSYMTAB_FUNC(wan_prbs_status, "", "");
KSYMTAB_FUNC(wan_prbs_gen, "", "");
KSYMTAB_FUNC(sfp_eeprom_snapshot, "_gpl", "");
KSYMTAB_FUNC(sfp_ae_setup, "", "");

MODULE_INFO(depends, "");

