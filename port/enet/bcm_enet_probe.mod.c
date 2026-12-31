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

KSYMTAB_FUNC(bcmenet_register_dp_cb, "", "");
KSYMTAB_FUNC(ethsw_get_txrx_imp_port_pkts, "", "");
KSYMTAB_FUNC(enet_pon_phy_dev_get, "", "");
KSYMTAB_FUNC(enet_pon_drv_link_change, "", "");
KSYMTAB_FUNC(enet_pon_drv_speed_change, "", "");
KSYMTAB_DATA(phy_drv_pon, "", "");

MODULE_INFO(depends, "rdpa_gpl_probe,bcm_support_probe,bcm_lport_phys,bdmf_probe");

