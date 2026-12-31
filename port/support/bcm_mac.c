// SPDX-License-Identifier: GPL-2.0
/*
 * BCM963xx board MAC address provider for BGW320-505 (BCM96858).
 *
 * The 4.1 board driver read the NVRAM base MAC from the in-memory NVRAM
 * copied by CFE.  On this platform CFE also appends the NVRAM_DATA blob
 * to the root of the DTB as property "brcm_nvram" (CFE
 * bcm63xx_blparms.c:524, consumed by 4.1 bcm63xx_flash.c:302).  Read the
 * base MAC and address count from that property instead of using a
 * hard-coded address.
 *
 * Address layout follows the stock firmware / 4.1 getNthMacAddr() rule:
 * the low 24 bits of the base MAC are incremented by the slot number
 * (with wraparound).  Ethernet sdks use base+0, base+1 for eth0/eth1;
 * the DHD17 port derives wl0/wl1 at base+2/base+6, so the Ethernet slot
 * map skips slots 2 and 6 to keep every interface unique:
 *
 *   eth0 -> +0, eth1 -> +1, eth2 -> +3, eth3 -> +4, eth4 -> +5
 *   wl0  -> +2, wl1  -> +6
 *
 * Unknown request IDs are allocated from the free tail slots and tracked
 * so that repeated requests for the same ID return the same MAC.
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/etherdevice.h>
#include <linux/of.h>
#include <linux/string.h>
#include <linux/mutex.h>
#include <linux/unaligned.h>
#include <linux/build_bug.h>

#define BCM_NVRAM_PROP			"brcm_nvram"
#define BCM_NVRAM_BOOTLINE_LEN		256
#define BCM_NVRAM_BOARD_ID_LEN		16
#define BCM_NVRAM_MAC_MAX		64
#define BCM_MAC_ID_ANY			(~0UL)
#define BCM_MAC_ID_WLAN_TYPE		0xC0000000UL
#define BCM_MAC_ID_WLAN_TYPE_MASK	0xF0000000UL
#define BCM_MAC_ID_WLAN_ASCII 		0x776C0000UL /* 'w' 'l' */
#define BCM_MAC_ID_WLAN_ASCII_MASK	0xFFFF0000UL

#define BCM_MAC_WIFI0_SLOT		2
#define BCM_MAC_WIFI_STRIDE		4
#define BCM_MAC_ETH_DEDICATED		5

#define BCM_MAC_FALLBACK_COUNT		10

struct bcm_nvram_mac_hdr {
	__le32	ulVersion;
	char	szBootline[BCM_NVRAM_BOOTLINE_LEN];
	char	szBoardId[BCM_NVRAM_BOARD_ID_LEN];
	__le32	ulMainTpNum;
	__le32	ulPsiSize;
	__le32	ulNumMacAddrs;
	u8	ucaBaseMacAddr[ETH_ALEN];
} __packed;

static_assert(offsetof(struct bcm_nvram_mac_hdr, ucaBaseMacAddr) == 288,
	      "BCM NVRAM MAC layout mismatch");

static DEFINE_MUTEX(bcm_mac_lock);
static bool bcm_mac_ready;
static u8 bcm_mac_base[ETH_ALEN];
static unsigned int bcm_mac_count;

struct bcm_mac_dyn {
	unsigned long id;
	int slot;
	bool used;
};

static struct bcm_mac_dyn bcm_mac_dyn_table[BCM_NVRAM_MAC_MAX];

static int bcm_mac_eth_slot(unsigned int index, unsigned int count)
{
	unsigned int slot, n = 0;

	for (slot = 0; slot < count; slot++) {
		if (slot == BCM_MAC_WIFI0_SLOT ||
		    slot == BCM_MAC_WIFI0_SLOT + BCM_MAC_WIFI_STRIDE)
			continue;
		if (n == index)
			return slot;
		n++;
	}

	return -1;
}

static int bcm_mac_wlan_slot(unsigned long unit, unsigned int count)
{
	unsigned long slot;

	if (unit > 15)
		return -1;
	slot = BCM_MAC_WIFI0_SLOT + BCM_MAC_WIFI_STRIDE * unit;
	if (slot >= count)
		return -1;

	return slot;
}

static bool bcm_mac_slot_dedicated(int slot, unsigned int count)
{
	unsigned int i;

	if (slot < 0)
		return true;
	if (slot == BCM_MAC_WIFI0_SLOT ||
	    slot == BCM_MAC_WIFI0_SLOT + BCM_MAC_WIFI_STRIDE)
		return true;
	for (i = 0; i < BCM_MAC_ETH_DEDICATED; i++) {
		if (bcm_mac_eth_slot(i, count) == slot)
			return true;
	}

	return false;
}

static int bcm_mac_alloc_dyn(unsigned long id)
{
	int slot;

	if (id != BCM_MAC_ID_ANY) {
		int i;

		for (i = 0; i < BCM_NVRAM_MAC_MAX; i++) {
			if (bcm_mac_dyn_table[i].used &&
			    bcm_mac_dyn_table[i].id == id)
				return bcm_mac_dyn_table[i].slot;
		}
	}

	for (slot = bcm_mac_count - 1; slot >= 0; slot--) {
		bool busy = false;
		int i;

		if (bcm_mac_slot_dedicated(slot, bcm_mac_count))
			continue;
		for (i = 0; i < BCM_NVRAM_MAC_MAX; i++) {
			if (bcm_mac_dyn_table[i].used &&
			    bcm_mac_dyn_table[i].slot == slot) {
				busy = true;
				break;
			}
		}
		if (busy)
			continue;
		for (i = 0; i < BCM_NVRAM_MAC_MAX; i++) {
			if (!bcm_mac_dyn_table[i].used) {
				bcm_mac_dyn_table[i].used = true;
				bcm_mac_dyn_table[i].id = id;
				bcm_mac_dyn_table[i].slot = slot;
				return slot;
			}
		}
		break;
	}

	return -1;
}

static int bcm_mac_resolve_locked(unsigned long id)
{
	if (id == BCM_MAC_ID_ANY)
		return bcm_mac_alloc_dyn(id);

	if (id < bcm_mac_count)
		return bcm_mac_eth_slot((unsigned int)id, bcm_mac_count);

	if ((id & BCM_MAC_ID_WLAN_TYPE_MASK) == BCM_MAC_ID_WLAN_TYPE) {
		unsigned long unit = id & ~BCM_MAC_ID_WLAN_TYPE_MASK;
		int slot;

		/* Legacy callers use WLAN|instance; also accept the documented
		 * unit-in-bits-20..27 encoding.
		 */
		if (unit > 0xF)
			unit = (id >> 20) & 0xFF;
		slot = bcm_mac_wlan_slot(unit, bcm_mac_count);
		if (slot >= 0)
			return slot;
	}

	if ((id & BCM_MAC_ID_WLAN_ASCII_MASK) == BCM_MAC_ID_WLAN_ASCII) {
		int slot = bcm_mac_wlan_slot(id & 0xFFFF, bcm_mac_count);

		if (slot >= 0)
			return slot;
	}

	return bcm_mac_alloc_dyn(id);
}

static void bcm_mac_init_locked(void)
{
	static const u8 fallback[ETH_ALEN] = { 0x00, 0x90, 0x4c, 0x1b, 0x00, 0x01 };
	const char *source = "fallback";
	const void *prop;
	int len = 0;

	if (bcm_mac_ready)
		return;

	memcpy(bcm_mac_base, fallback, ETH_ALEN);
	bcm_mac_count = BCM_MAC_FALLBACK_COUNT;

	if (of_root) {
		prop = of_get_property(of_root, BCM_NVRAM_PROP, &len);
		if (prop && len >= sizeof(struct bcm_nvram_mac_hdr)) {
			const struct bcm_nvram_mac_hdr *hdr = prop;
			unsigned int count = get_unaligned_le32(&hdr->ulNumMacAddrs);

			if (count >= 1 && count <= BCM_NVRAM_MAC_MAX &&
			    is_valid_ether_addr(hdr->ucaBaseMacAddr)) {
				memcpy(bcm_mac_base, hdr->ucaBaseMacAddr, ETH_ALEN);
				bcm_mac_count = count;
				source = "DT brcm_nvram";
			} else {
				pr_warn("bcm_mac: invalid DT %s (count=%u base=%pM), using fallback\n",
					BCM_NVRAM_PROP, count, hdr->ucaBaseMacAddr);
			}
		} else {
			pr_warn("bcm_mac: DT %s missing (len=%d), using fallback\n",
				BCM_NVRAM_PROP, len);
		}
	} else {
		pr_warn("bcm_mac: no DT root node, using fallback\n");
	}

	pr_info("bcm_mac: base %pM, count %u (%s)\n",
		bcm_mac_base, bcm_mac_count, source);
	bcm_mac_ready = true;
}

int kerSysGetMacAddress(unsigned char *pucaAddr, unsigned long ulId);
int kerSysReleaseMacAddress(unsigned char *pucaAddr);

int kerSysGetMacAddress(unsigned char *pucaAddr, unsigned long ulId)
{
	u32 low;
	int slot;

	if (!pucaAddr)
		return -1;

	mutex_lock(&bcm_mac_lock);
	bcm_mac_init_locked();
	slot = bcm_mac_resolve_locked(ulId);
	if (slot < 0) {
		mutex_unlock(&bcm_mac_lock);
		return -1;
	}

	low = ((u32)bcm_mac_base[3] << 16) |
	      ((u32)bcm_mac_base[4] << 8) | bcm_mac_base[5];
	low += (u32)slot;
	pucaAddr[0] = bcm_mac_base[0];
	pucaAddr[1] = bcm_mac_base[1];
	pucaAddr[2] = bcm_mac_base[2];
	pucaAddr[3] = (low >> 16) & 0xFF;
	pucaAddr[4] = (low >> 8) & 0xFF;
	pucaAddr[5] = low & 0xFF;
	mutex_unlock(&bcm_mac_lock);

	return 0;
}
EXPORT_SYMBOL(kerSysGetMacAddress);

int kerSysReleaseMacAddress(unsigned char *pucaAddr)
{
	u32 base_low, addr_low;
	unsigned int slot;
	int i;

	if (!pucaAddr)
		return 0;

	mutex_lock(&bcm_mac_lock);
	bcm_mac_init_locked();
	base_low = ((u32)bcm_mac_base[3] << 16) |
		   ((u32)bcm_mac_base[4] << 8) | bcm_mac_base[5];
	addr_low = ((u32)pucaAddr[3] << 16) |
		   ((u32)pucaAddr[4] << 8) | pucaAddr[5];
	slot = (addr_low - base_low) & 0xFFFFFFU;
	for (i = 0; i < BCM_NVRAM_MAC_MAX; i++) {
		if (bcm_mac_dyn_table[i].used &&
		    bcm_mac_dyn_table[i].slot == (int)slot) {
			bcm_mac_dyn_table[i].used = false;
			bcm_mac_dyn_table[i].id = 0;
			bcm_mac_dyn_table[i].slot = -1;
		}
	}
	mutex_unlock(&bcm_mac_lock);

	return 0;
}
EXPORT_SYMBOL(kerSysReleaseMacAddress);
