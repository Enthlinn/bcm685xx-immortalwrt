// SPDX-License-Identifier: GPL-2.0
/*
 * Mainline (6.18) implementations of the remaining 4.1 BCM board helpers
 * referenced by the RDPA/Runner stack.
 */
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/of_reserved_mem.h>
#include <linux/io.h>
#include <linux/string.h>
#include <boardparms.h>
#include <rdpa_types.h>
#include <lport_defs.h>

/* Look up a reserved-memory node named dt_reserved_<name> (or <name>) in DT. */
int BcmMemReserveGetByName(char *name, void **addr, unsigned int *size)
{
	struct device_node *rm, *child;
	struct resource res;
	int found = -1;

	if (addr)
		*addr = NULL;
	if (size)
		*size = 0;

	rm = of_find_node_by_path("/reserved-memory");
	if (!rm)
		return -1;

	for_each_child_of_node(rm, child) {
		const char *n = child->name;
		if (!strncmp(n, "dt_reserved_", 12))
			n += 12;
		if (strcmp(n, name) != 0)
			continue;
		if (of_address_to_resource(child, 0, &res))
			continue;
		if (addr)
			*addr = phys_to_virt((phys_addr_t)res.start);
		if (size)
			*size = (unsigned int)resource_size(&res);
		found = 0;
		break;
	}
	of_node_put(rm);
	return found;
}
EXPORT_SYMBOL(BcmMemReserveGetByName);

/* 4.1 bcm_misc_hw_init_impl6.c: pick the port configured as XFI as xfi_port. */
int bcm_misc_xfi_port_get(void)
{
	const ETHERNET_MAC_INFO *emac_info;
	int iter;

	emac_info = BpGetEthernetMacInfoArrayPtr();
	if (!emac_info)
		return rdpa_emac_none;

	for (iter = 0; iter < BP_MAX_SWITCH_PORTS; iter++) {
		if ((emac_info->sw.port_map & (1 << iter)) &&
		    ((emac_info->sw.phy_id[iter] & MAC_IFACE) == MAC_IF_XFI))
			return (int)(rdpa_emac0 + iter);
	}
	return rdpa_emac_none;
}
EXPORT_SYMBOL(bcm_misc_xfi_port_get);
