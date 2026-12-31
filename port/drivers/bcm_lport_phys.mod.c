#include <linux/module.h>
#include <linux/export-internal.h>
#include <linux/compiler.h>

MODULE_INFO(name, KBUILD_MODNAME);

__visible struct module __this_module
__section(".gnu.linkonce.this_module") = {
	.name = KBUILD_MODNAME,
	.arch = MODULE_ARCH_INIT,
};

KSYMTAB_FUNC(lport_get_next_ts_from_fifo, "", "");
KSYMTAB_DATA(lport_mdio_preload, "", "");
KSYMTAB_DATA(bgw_mdio_mode, "", "");
KSYMTAB_DATA(bgw_phy_vendor, "", "");
KSYMTAB_DATA(lport_mdio_datashift, "", "");
KSYMTAB_DATA(lport_mdio_dataoff, "", "");
KSYMTAB_DATA(bgw_mdio_timeout_ms, "", "");
KSYMTAB_DATA(bgw_mdio_recover, "", "");
KSYMTAB_DATA(bgw_mdio_busy_reset, "", "");
KSYMTAB_FUNC(lport_mdio22_wr, "", "");
KSYMTAB_FUNC(lport_mdio22_rd, "", "");
KSYMTAB_FUNC(lport_mdio45_rd, "", "");
KSYMTAB_FUNC(lport_mdio45_wr, "", "");
KSYMTAB_FUNC(lport_intr_register, "", "");
KSYMTAB_FUNC(lport_intr_enable, "", "");
KSYMTAB_FUNC(lport_intr_clear, "", "");
KSYMTAB_DATA(merlin_callbacks, "", "");
KSYMTAB_DATA(lport_serdes_trace, "", "");
KSYMTAB_FUNC(lport_serdes_lane_of_port, "", "");
KSYMTAB_FUNC(mac_driver_set, "", "");
KSYMTAB_FUNC(mac_driver_init, "", "");
KSYMTAB_FUNC(mac_drivers_set, "", "");
KSYMTAB_FUNC(mac_drivers_init, "", "");
KSYMTAB_FUNC(mac_dev_add, "", "");
KSYMTAB_FUNC(mac_dev_del, "", "");
KSYMTAB_FUNC(bus_drv_get, "", "");
KSYMTAB_DATA(apd_enabled, "", "");
KSYMTAB_DATA(eee_enabled, "", "");
KSYMTAB_FUNC(phy_driver_set, "", "");
KSYMTAB_FUNC(phy_driver_init, "", "");
KSYMTAB_FUNC(phy_drivers_set, "", "");
KSYMTAB_FUNC(phy_drivers_init, "", "");
KSYMTAB_FUNC(phy_dev_print_status, "", "");
KSYMTAB_FUNC(phy_dev_get, "", "");
KSYMTAB_FUNC(phy_dev_get_by_i2c, "", "");
KSYMTAB_FUNC(phy_dev_add, "", "");
KSYMTAB_FUNC(phy_dev_del, "", "");
KSYMTAB_FUNC(phy_dev_link_change_notify, "", "");
KSYMTAB_FUNC(phy_dev_link_change_register, "", "");
KSYMTAB_FUNC(phy_dev_link_change_unregister, "", "");
KSYMTAB_FUNC(bp_parse_phy_dev, "", "");
KSYMTAB_FUNC(bp_parse_mac_dev, "", "");
KSYMTAB_FUNC(crossbar_group, "", "");
KSYMTAB_FUNC(crossbar_external_endpoint, "", "");
KSYMTAB_FUNC(crossbar_info_by_phy, "", "");
KSYMTAB_FUNC(phy_drv_crossbar_group_phy_del, "", "");
KSYMTAB_FUNC(phy_drv_crossbar_group_phy_add, "", "");
KSYMTAB_FUNC(phy_drv_crossbar_group_alloc, "", "");
KSYMTAB_FUNC(phy_drv_crossbar_group_list, "", "");
KSYMTAB_FUNC(crossbar_phy_dev_first, "", "");
KSYMTAB_FUNC(crossbar_phy_dev_next, "", "");
KSYMTAB_FUNC(crossbar_phy_dev_active, "", "");
KSYMTAB_FUNC(crossbar_phys_in_one_group, "", "");
KSYMTAB_FUNC(crossbar_external_to_internal_endpoint, "", "");
KSYMTAB_FUNC(crossbar_get_phy_by_type, "", "");
KSYMTAB_FUNC(crossbar_group_external_endpoint_count, "", "");
KSYMTAB_FUNC(crossbar_set_active_external_endpoint, "", "");
KSYMTAB_FUNC(crossbar_get_int_ext_mapping, "", "");
KSYMTAB_FUNC(bp_parse_cascade_phy, "", "");
KSYMTAB_DATA(bgw_lport_phy_init, "", "");
KSYMTAB_DATA(bgw_bf_mode, "", "");
KSYMTAB_DATA(bgw_bf_skipreset, "", "");
KSYMTAB_DATA(bgw_bf_reset_addr, "", "");
KSYMTAB_DATA(bgw_bf_release, "", "");
KSYMTAB_DATA(bgw_bf_upmode, "", "");
KSYMTAB_DATA(bgw_bf_maskscan, "", "");
KSYMTAB_DATA(bgw_bf_dp_hi, "", "");
KSYMTAB_DATA(bgw_bf_dp_lo, "", "");
KSYMTAB_DATA(bgw_bf_c45test, "", "");
KSYMTAB_DATA(bgw_bf_start, "", "");
KSYMTAB_DATA(bgw_bf_tgt, "", "");
KSYMTAB_DATA(bgw_bf_delay_ms, "", "");
KSYMTAB_DATA(bgw_bf_local, "", "");
KSYMTAB_DATA(bgw_bf_local_dev, "", "");
KSYMTAB_DATA(bgw_bf_port, "", "");
KSYMTAB_DATA(bgw_bf_vrun, "", "");
KSYMTAB_DATA(bgw_bf_reopen, "", "");
KSYMTAB_DATA(bgw_bf_order, "", "");
KSYMTAB_DATA(bgw_bf_mb_dev, "", "");
KSYMTAB_DATA(bgw_bf_halt_set, "", "");
KSYMTAB_DATA(bgw_bf_upaddr_each, "", "");
KSYMTAB_DATA(bgw_bf_401x, "", "");
KSYMTAB_DATA(bgw_bf_seq, "", "");
KSYMTAB_DATA(bgw_bf_trigger, "", "");
KSYMTAB_DATA(bgw_bf_rdcmd, "", "");
KSYMTAB_DATA(bgw_bf_upaddr, "", "");
KSYMTAB_DATA(bgw_bf_bcast, "", "");
KSYMTAB_DATA(bgw_bf_endian, "", "");
KSYMTAB_DATA(bgw_bf_upaddr_mode, "", "");
KSYMTAB_DATA(bgw_bf_orderv, "", "");
KSYMTAB_DATA(bgw_bf_skip, "", "");
KSYMTAB_DATA(bgw_bf_skip_upload, "", "");
KSYMTAB_DATA(bgw_bf_up_cmd, "", "");
KSYMTAB_DATA(bgw_bf_up_first, "", "");

MODULE_INFO(depends, "bcm_support_probe");

