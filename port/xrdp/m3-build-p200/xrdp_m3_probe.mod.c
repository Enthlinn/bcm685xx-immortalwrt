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

KSYMTAB_DATA(stats_reason, "", "");
KSYMTAB_DATA(host_ring, "", "");
KSYMTAB_FUNC(rdp_cpu_ring_delete_ring, "", "");
KSYMTAB_FUNC(rdp_cpu_ring_create_ring, "", "");
KSYMTAB_FUNC(rdp_cpu_ring_create_ring_ex, "", "");
KSYMTAB_FUNC(rdp_cpu_ring_free_mem, "", "");
KSYMTAB_FUNC(rdp_cpu_ring_get_packet, "", "");
KSYMTAB_FUNC(rdp_cpu_dump_data_cb, "", "");
KSYMTAB_FUNC(rdp_cpu_rxq_stat_cb, "", "");
KSYMTAB_FUNC(rdp_cpu_reason_stat_cb, "", "");
KSYMTAB_FUNC(rdp_cpu_ring_recycle_free_host_buf, "", "");
KSYMTAB_FUNC(rdp_cpu_fill_feed_ring, "", "");
KSYMTAB_FUNC(rdp_cpu_fill_feed_last_rc, "", "");
KSYMTAB_FUNC(rdp_cpu_feed_stats_buff_err, "", "");
KSYMTAB_FUNC(rdp_recycle_buf_to_feed, "", "");
KSYMTAB_FUNC(rdp_packet_dump, "", "");
KSYMTAB_FUNC(rdp_databuf_alloc, "", "");
KSYMTAB_FUNC(rdp_databuf_free, "", "");
KSYMTAB_FUNC(rdp_databuf_alloc_cache, "", "");
KSYMTAB_FUNC(rdp_databuf_free_cache, "", "");
KSYMTAB_FUNC(drv_fpm_alloc_buffer, "", "");
KSYMTAB_FUNC(drv_fpm_free_buffer, "", "");
KSYMTAB_FUNC(drv_fpm_buffer_get_address, "", "");
KSYMTAB_FUNC(xrdp_rnr_profiling_set_config, "", "");
KSYMTAB_FUNC(xrdp_rnr_profiling_get_result, "", "");

MODULE_INFO(depends, "bcm_lport_phys,bcm_support_probe,bdmf_probe");

