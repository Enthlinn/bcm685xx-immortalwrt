// SPDX-License-Identifier: GPL-2.0
/*
 * BGW320-505 (BCM6858) SFP cage EEPROM read-only probe via GPIO bit-bang.
 *
 * Purpose (SFP-1): identify what SFP module (if any) is seated in the top
 * "PON/SFP" cage before any SerDes / EPON / laser work is attempted.
 *
 * Hard rules honoured here:
 *  - READ ONLY: only the SFP EEPROM (I2C 0x50, "A0h" device select, offset 0)
 *    is addressed; no byte of the EEPROM is ever written.  No WAN_TOP, EPON,
 *    LIF, PMD or SerDes register is touched.
 *  - Laser / power / signal pins (GPIO17, GPIO59, GPIO63, GPIO49) and the
 *    optical-module-present input (GPIO32) are only read (raw data register
 *    for 32/49); their direction registers are never written.
 *  - Only SCL/SDA of the candidate SFP I2C bus are switched to GPIO function
 *    (pinmux func 5, the exact equivalent of 4.1.45 bcm_set_pinmux()) and
 *    only when the pre-test shows they are not already usable GPIOs.  Every
 *    pinmux write prints the before/after register values.
 *  - If GPIO32 reads high (module absent) the scan prints "sfp: absent" and
 *    never touches SCL/SDA.
 *
 * Register references (BCM6858, 6858_map_part.h):
 *   GPIO block 0xff800500: GPIODir[] +0x00, GPIOio[] +0x20,
 *   TestPortBlockDataMSB +0x54, DataLSB +0x58, TestPortCmd +0x5c.
 *   Pinmux write: DataMSB=0; DataLSB=pin|(func<<12); TestPortCmd=0x21.
 */

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/delay.h>
#include <linux/mutex.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/string.h>
#include <linux/types.h>
#include <linux/workqueue.h>
#include <linux/jiffies.h>
#include <linux/minmax.h>

/* Exported by bcm_gpio_impl1.c (part of this same bcm_support_probe module). */
extern unsigned int bcm_gpio_get_dir(unsigned int gpio_num);
extern void bcm_gpio_set_dir(unsigned int gpio_num, unsigned int dir);
extern unsigned int bcm_gpio_get_data(unsigned int gpio_num);
extern void bcm_gpio_set_data(unsigned int gpio_num, unsigned int data);

#define SFP_GPIO_PHYS		0xff800500UL
#define SFP_GPIO_SIZE		0x80U
#define SFP_GPIOIO_OFF		0x20U
#define SFP_MUX_MSB_OFF		0x54U
#define SFP_MUX_LSB_OFF		0x58U
#define SFP_MUX_CMD_OFF		0x5cU
#define SFP_PORT_DATA_LSB_SHIFT	12U
#define SFP_LOAD_MUX_CMD	0x21U
#define SFP_MUX_FUNC_GPIO	5U

#define SFP_GPIO_MOD_ABSENT	32U	/* 4.1: present = GPIO32 == 0 */
#define SFP_GPIO_SIG_DET	49U
#define SFP_HALF_US		5U
#define SFP_TIMEOUT_POLLS	2000U	/* 2000 * 5us = 10 ms */
#define SFP_EEPROM_LEN		128U
#define SFP_I2C_ADDR_A0		0xa0U
#define SFP_I2C_ADDR_A1		0xa1U

static int sfp_scan = 1;
module_param(sfp_scan, int, 0644);
MODULE_PARM_DESC(sfp_scan, "Run SFP EEPROM read-only probe at init (1=on, 0=off)");

struct sfp_pins {
	unsigned int scl;
	unsigned int sda;
};

struct sfp_result {
	bool present32;
	bool present49;
	int scl;
	int sda;
	bool eeprom_ok;
	u8 buf[SFP_EEPROM_LEN];
};

static DEFINE_MUTEX(sfp_lock);

/* ---- low level open-drain bit-bang (GPIO dir/data only) ---- */

static inline void sfp_sda_low(const struct sfp_pins *p)
{
	bcm_gpio_set_data(p->sda, 0);
	bcm_gpio_set_dir(p->sda, 1);
}

static inline void sfp_sda_rel(const struct sfp_pins *p)
{
	bcm_gpio_set_dir(p->sda, 0);
	bcm_gpio_set_data(p->sda, 1);
}

static inline void sfp_scl_low(const struct sfp_pins *p)
{
	bcm_gpio_set_data(p->scl, 0);
	bcm_gpio_set_dir(p->scl, 1);
}

static inline void sfp_scl_rel(const struct sfp_pins *p)
{
	bcm_gpio_set_dir(p->scl, 0);
	bcm_gpio_set_data(p->scl, 1);
}

static int sfp_wait_high(unsigned int pin)
{
	unsigned int i;

	for (i = 0; i < SFP_TIMEOUT_POLLS; i++) {
		if (bcm_gpio_get_data(pin))
			return 0;
		udelay(SFP_HALF_US);
	}
	return -ETIMEDOUT;
}

static int sfp_bb_start(const struct sfp_pins *p)
{
	/* Bus idle: both lines released high. */
	sfp_sda_rel(p);
	sfp_scl_rel(p);
	udelay(SFP_HALF_US);
	if (sfp_wait_high(p->sda) || sfp_wait_high(p->scl))
		return -EBUSY;
	/* START: SDA falls while SCL is high, then SCL falls. */
	sfp_sda_low(p);
	udelay(SFP_HALF_US);
	sfp_scl_low(p);
	udelay(SFP_HALF_US);
	return 0;
}

static void sfp_bb_stop(const struct sfp_pins *p)
{
	/* STOP: SDA rises while SCL is high. */
	sfp_sda_low(p);
	udelay(SFP_HALF_US);
	sfp_scl_low(p);
	udelay(SFP_HALF_US);
	sfp_scl_rel(p);
	(void)sfp_wait_high(p->scl);
	udelay(SFP_HALF_US);
	sfp_sda_rel(p);
	udelay(SFP_HALF_US);
}

static int sfp_bb_restart(const struct sfp_pins *p)
{
	sfp_sda_rel(p);
	udelay(SFP_HALF_US);
	sfp_scl_rel(p);
	if (sfp_wait_high(p->scl))
		return -ETIMEDOUT;
	udelay(SFP_HALF_US);
	if (!bcm_gpio_get_data(p->sda))
		return -EIO;
	sfp_sda_low(p);
	udelay(SFP_HALF_US);
	sfp_scl_low(p);
	udelay(SFP_HALF_US);
	return 0;
}

static int sfp_bb_write(const struct sfp_pins *p, u8 val)
{
	int i;
	unsigned int ack;

	for (i = 7; i >= 0; i--) {
		if ((val >> i) & 1)
			sfp_sda_rel(p);
		else
			sfp_sda_low(p);
		udelay(SFP_HALF_US);
		sfp_scl_rel(p);
		if (sfp_wait_high(p->scl))
			return -ETIMEDOUT;
		udelay(SFP_HALF_US);
		sfp_scl_low(p);
		udelay(SFP_HALF_US);
	}
	/* 9th clock: ACK from slave (SDA low). */
	sfp_sda_rel(p);
	udelay(SFP_HALF_US);
	sfp_scl_rel(p);
	if (sfp_wait_high(p->scl))
		return -ETIMEDOUT;
	udelay(SFP_HALF_US);
	ack = bcm_gpio_get_data(p->sda);
	sfp_scl_low(p);
	udelay(SFP_HALF_US);
	return ack ? -ENXIO : 0;
}

static int sfp_bb_read(const struct sfp_pins *p, u8 *val, bool send_ack)
{
	int i;
	u8 b = 0;

	sfp_sda_rel(p);
	for (i = 0; i < 8; i++) {
		udelay(SFP_HALF_US);
		sfp_scl_rel(p);
		if (sfp_wait_high(p->scl))
			return -ETIMEDOUT;
		udelay(SFP_HALF_US);
		b = (u8)((b << 1) | (bcm_gpio_get_data(p->sda) & 1U));
		sfp_scl_low(p);
	}
	/* ACK (drive SDA low) or NAK (leave released) from master. */
	if (send_ack)
		sfp_sda_low(p);
	else
		sfp_sda_rel(p);
	udelay(SFP_HALF_US);
	sfp_scl_rel(p);
	if (sfp_wait_high(p->scl))
		return -ETIMEDOUT;
	udelay(SFP_HALF_US);
	sfp_scl_low(p);
	udelay(SFP_HALF_US);
	sfp_sda_rel(p);
	*val = b;
	return 0;
}

static int sfp_eeprom_read(const struct sfp_pins *p, u8 *buf, size_t len)
{
	size_t i;
	int rc;

	rc = sfp_bb_start(p);
	if (rc)
		return rc;

	rc = sfp_bb_write(p, SFP_I2C_ADDR_A0);	/* device 0x50, write */
	if (rc)
		goto out;
	rc = sfp_bb_write(p, 0x00);		/* word address 0 */
	if (rc)
		goto out;
	rc = sfp_bb_restart(p);
	if (rc)
		goto out;
	rc = sfp_bb_write(p, SFP_I2C_ADDR_A1);	/* device 0x50, read */
	if (rc)
		goto out;
	for (i = 0; i < len; i++) {
		rc = sfp_bb_read(p, &buf[i], i + 1 < len);
		if (rc)
			goto out;
	}
	rc = 0;
out:
	sfp_bb_stop(p);
	return rc;
}

/* ---- pinmux handling: only the two pins of the tried bus ---- */

static void sfp_mux_gpio(void __iomem *regs, unsigned int pin)
{
	u32 msb = readl(regs + SFP_MUX_MSB_OFF);
	u32 lsb = readl(regs + SFP_MUX_LSB_OFF);
	u32 cmd = readl(regs + SFP_MUX_CMD_OFF);

	pr_info("sfp: pinmux-pre pin=%u msb=%08x lsb=%08x cmd=%08x\n",
		pin, msb, lsb, cmd);

	/* Exact equivalent of 4.1.45 bcm_set_pinmux(pin, GPIO=5). */
	writel(0, regs + SFP_MUX_MSB_OFF);
	writel(pin | (SFP_MUX_FUNC_GPIO << SFP_PORT_DATA_LSB_SHIFT),
	       regs + SFP_MUX_LSB_OFF);
	writel(SFP_LOAD_MUX_CMD, regs + SFP_MUX_CMD_OFF);
	wmb();
	udelay(SFP_HALF_US);

	pr_info("sfp: pinmux-post pin=%u msb=%08x lsb=%08x cmd=%08x\n",
		pin, readl(regs + SFP_MUX_MSB_OFF),
		readl(regs + SFP_MUX_LSB_OFF),
		readl(regs + SFP_MUX_CMD_OFF));
}

struct sfp_bus_test {
	unsigned int idle_sda, idle_scl;
	unsigned int low_sda, high_sda;
	unsigned int low_scl, high_scl;
	bool ok;
};

static void sfp_test_pins(const struct sfp_pins *p, struct sfp_bus_test *t)
{
	memset(t, 0, sizeof(*t));

	/* Release everything first. */
	sfp_sda_rel(p);
	sfp_scl_rel(p);
	udelay(20);
	t->idle_sda = bcm_gpio_get_data(p->sda) & 1U;
	t->idle_scl = bcm_gpio_get_data(p->scl) & 1U;

	/* Drive SDA low / high (SCL released). */
	sfp_sda_low(p);
	udelay(SFP_HALF_US);
	t->low_sda = bcm_gpio_get_data(p->sda) & 1U;
	bcm_gpio_set_data(p->sda, 1);
	udelay(SFP_HALF_US);
	t->high_sda = bcm_gpio_get_data(p->sda) & 1U;
	sfp_sda_rel(p);
	udelay(SFP_HALF_US);

	/* Drive SCL low / high (SDA released). */
	sfp_scl_low(p);
	udelay(SFP_HALF_US);
	t->low_scl = bcm_gpio_get_data(p->scl) & 1U;
	bcm_gpio_set_data(p->scl, 1);
	udelay(SFP_HALF_US);
	t->high_scl = bcm_gpio_get_data(p->scl) & 1U;
	sfp_scl_rel(p);
	udelay(SFP_HALF_US);

	t->ok = (t->idle_sda == 1 && t->low_sda == 0 && t->high_sda == 1 &&
		 t->idle_scl == 1 && t->low_scl == 0 && t->high_scl == 1);
}

static bool sfp_prepare_pair(void __iomem *regs, const struct sfp_pins *p)
{
	struct sfp_bus_test t;

	sfp_test_pins(p, &t);
	pr_info("sfp: pair scl=%u sda=%u test idle=%u/%u sda=%u/%u scl=%u/%u -> %s\n",
		p->scl, p->sda, t.idle_scl, t.idle_sda,
		t.low_sda, t.high_sda, t.low_scl, t.high_scl,
		t.ok ? "gpio-ok" : "not-gpio");

	if (t.ok)
		return true;

	/*
	 * Not usable as GPIO: switch only these two pins to GPIO function
	 * (func 5) and re-test.  Give up if they still do not toggle.
	 */
	sfp_mux_gpio(regs, p->scl);
	sfp_mux_gpio(regs, p->sda);
	udelay(20);

	sfp_test_pins(p, &t);
	pr_info("sfp: pair scl=%u sda=%u retest idle=%u/%u sda=%u/%u scl=%u/%u -> %s\n",
		p->scl, p->sda, t.idle_scl, t.idle_sda,
		t.low_sda, t.high_sda, t.low_scl, t.high_scl,
		t.ok ? "gpio-ok" : "not-gpio");
	return t.ok;
}

/* ---- string/format helpers ---- */

static void sfp_copy_str(char *dst, size_t dstsz, const u8 *src, size_t srclen)
{
	size_t i, n = 0;

	while (srclen > 0 &&
	       (src[srclen - 1] == ' ' || src[srclen - 1] == '\0' ||
		src[srclen - 1] == 0xff))
		srclen--;
	for (i = 0; i < srclen && n + 1 < dstsz; i++) {
		u8 c = src[i];

		dst[n++] = (c >= 0x20 && c <= 0x7e) ? (char)c : '.';
	}
	while (n > 0 && dst[n - 1] == ' ')
		n--;
	dst[n] = '\0';
}

static void sfp_hexdump96(char *hex, size_t hexsz, const u8 *buf, size_t off,
			  size_t len)
{
	size_t i, n = 0;

	for (i = 0; i < len && n + 4 < hexsz; i++) {
		n += scnprintf(hex + n, hexsz - n, "%s%02x",
			       i ? "," : "", buf[off + i]);
	}
	hex[n] = '\0';
}

static void sfp_ascii(char *out, size_t outsz, const u8 *buf, size_t off,
		      size_t len)
{
	size_t i, n = 0;

	for (i = 0; i < len && n + 1 < outsz; i++) {
		u8 c = buf[off + i];

		out[n++] = (c >= 0x20 && c <= 0x7e) ? (char)c : '.';
	}
	out[n] = '\0';
}

/* ---- output (init: pr_info; /proc/sfp_eeprom: seq_printf) ---- */

static void sfp_report(struct seq_file *m, const struct sfp_result *r)
{
	const u8 *b = r->buf;
	char vendor[24] = "", part[24] = "", serial[24] = "", ascii[24];
	char hex[32 * 3 + 1];
	u8 byte0 = r->eeprom_ok ? b[0] : 0;
	u8 byte1 = r->eeprom_ok ? b[1] : 0;
	u8 byte2 = r->eeprom_ok ? b[2] : 0;
	u8 byte3 = r->eeprom_ok ? b[3] : 0;
	u8 byte6 = r->eeprom_ok ? b[6] : 0;
	u8 byte8 = r->eeprom_ok ? b[8] : 0;
	u8 byte9 = r->eeprom_ok ? b[9] : 0;
	u8 byte10 = r->eeprom_ok ? b[10] : 0;
	u8 ext36 = r->eeprom_ok ? b[36] : 0;

	if (r->eeprom_ok) {
		sfp_copy_str(vendor, sizeof(vendor), &b[20], 16);
		sfp_copy_str(part, sizeof(part), &b[40], 16);
		sfp_copy_str(serial, sizeof(serial), &b[68], 16);
	}

#define SFP_OUT(fmt, ...) do {						\
	if (m)								\
		seq_printf(m, "sfp: " fmt "\n", ##__VA_ARGS__);		\
	else								\
		pr_info("sfp: " fmt "\n", ##__VA_ARGS__);		\
} while (0)

	SFP_OUT("present_gpio32=%u present_gpio49=%u scl=%d sda=%d eeprom_ok=%u byte0=%02x byte1=%02x byte2=%02x byte3=%02x byte8=%02x byte9=%02x vendor=%s part=%s serial=%s",
		r->present32 ? 1U : 0U, r->present49 ? 1U : 0U,
		r->scl, r->sda, r->eeprom_ok ? 1U : 0U,
		byte0, byte1, byte2, byte3, byte8, byte9,
		vendor, part, serial);
	if (!r->eeprom_ok)
		return;

	SFP_OUT("bytes0_15=%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x",
		b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7],
		b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
	sfp_hexdump96(hex, sizeof(hex), b, 16, 16);
	SFP_OUT("bytes16_31=%s", hex);
	sfp_hexdump96(hex, sizeof(hex), b, 32, 32);
	SFP_OUT("bytes32_63=%s", hex);
	sfp_hexdump96(hex, sizeof(hex), b, 64, 32);
	SFP_OUT("bytes64_95=%s", hex);
	sfp_ascii(ascii, sizeof(ascii), b, 20, 16);
	SFP_OUT("ascii20_35=%s", ascii);

	/*
	 * Raw-bit summary only (SFF-8472 / Linux include/linux/sfp.h layout):
	 *  byte0=0x03 SFP, byte1=0x04 SFP, byte2 connector (SFF-8024),
	 *  byte3: bit0/1 1x copper pass/act, bit2 1x_lx, bit3 1x_sx,
	 *         bit4 e10g_sr, bit5 e10g_lr, bit6 e10g_lrm, bit7 e10g_er
	 *  byte6: bit0 1000BASE-SX, bit1 1000BASE-LX, bit2 1000BASE-CX,
	 *         bit3 1000BASE-T, bit4 100BASE-LX, bit5 100BASE-FX
	 *         (2.5G/5G/10GBASE-T live in extended compliance byte36).
	 */
	SFP_OUT("sff byte0=%02x byte1=%02x byte2(conn)=%02x byte3(compl)=%02x[b0=%u b1=%u b2=%u b3=%u b4=%u b5=%u b6=%u b7=%u] byte6=%02x[b0=%u b1=%u b2=%u b3=%u b4=%u b5=%u] bytes8_10=%02x,%02x,%02x ext36=%02x",
		byte0, byte1, byte2, byte3,
		byte3 & 1, (byte3 >> 1) & 1, (byte3 >> 2) & 1,
		(byte3 >> 3) & 1, (byte3 >> 4) & 1, (byte3 >> 5) & 1,
		(byte3 >> 6) & 1, (byte3 >> 7) & 1,
		byte6, byte6 & 1, (byte6 >> 1) & 1, (byte6 >> 2) & 1,
		(byte6 >> 3) & 1, (byte6 >> 4) & 1, (byte6 >> 5) & 1,
		byte8, byte9, byte10, ext36);
#undef SFP_OUT
}

/* ---- main read-only scan ---- */

static void sfp_dump_regs(void)
{
	void __iomem *r = ioremap(SFP_GPIO_PHYS, SFP_GPIO_SIZE);

	if (!r) {
		pr_info("sfp: regs ioremap(%#lx) failed\n", SFP_GPIO_PHYS);
		return;
	}
	pr_info("sfp: regs dir=%08x,%08x,%08x,%08x io=%08x,%08x,%08x,%08x\n",
		readl(r + 0x00), readl(r + 0x04), readl(r + 0x08),
		readl(r + 0x0c),
		readl(r + SFP_GPIOIO_OFF + 0x00), readl(r + SFP_GPIOIO_OFF + 0x04),
		readl(r + SFP_GPIOIO_OFF + 0x08), readl(r + SFP_GPIOIO_OFF + 0x0c));
	pr_info("sfp: regs mux_msb=%08x mux_lsb=%08x mux_cmd=%08x\n",
		readl(r + SFP_MUX_MSB_OFF), readl(r + SFP_MUX_LSB_OFF),
		readl(r + SFP_MUX_CMD_OFF));
	iounmap(r);
}

static void sfp_do_scan(struct sfp_result *res)
{
	static const struct sfp_pins pairs[] = {
		{ .scl = 26, .sda = 25 },	/* 4.19 i2c bus1 pinmux */
		{ .scl = 23, .sda = 24 },	/* 4.19 boardparms I2c2 */
	};
	void __iomem *r;
	u32 io1;
	size_t i;

	memset(res, 0, sizeof(*res));
	res->scl = -1;
	res->sda = -1;

	sfp_dump_regs();

	r = ioremap(SFP_GPIO_PHYS, SFP_GPIO_SIZE);
	if (r) {
		/* Pure reads: GPIO32 = word1 bit0, GPIO49 = word1 bit17. */
		io1 = readl(r + SFP_GPIOIO_OFF + 0x04);
		res->present32 = ((io1 >> (SFP_GPIO_MOD_ABSENT - 32)) & 1U) != 0;
		res->present49 = ((io1 >> (SFP_GPIO_SIG_DET - 32)) & 1U) != 0;
	} else {
		res->present32 = (bcm_gpio_get_data(SFP_GPIO_MOD_ABSENT) & 1U) != 0;
		res->present49 = (bcm_gpio_get_data(SFP_GPIO_SIG_DET) & 1U) != 0;
	}

	if (res->present32) {
		if (r)
			iounmap(r);
		pr_info("sfp: absent present_gpio32=1 present_gpio49=%u (SCL/SDA untouched)\n",
			res->present49 ? 1U : 0U);
		return;
	}

	for (i = 0; i < ARRAY_SIZE(pairs); i++) {
		struct sfp_pins p = pairs[i];
		int rc;

		if (!r) {
			pr_info("sfp: pair scl=%u sda=%u skipped (no regs mapping)\n",
				p.scl, p.sda);
			continue;
		}
		if (!sfp_prepare_pair(r, &p)) {
			pr_info("sfp: pair scl=%u sda=%u unusable; released\n",
				p.scl, p.sda);
			continue;
		}
		rc = sfp_eeprom_read(&p, res->buf, SFP_EEPROM_LEN);
		if (rc) {
			pr_info("sfp: pair scl=%u sda=%u eeprom read failed rc=%d\n",
				p.scl, p.sda, rc);
			continue;
		}
		res->scl = (int)p.scl;
		res->sda = (int)p.sda;
		res->eeprom_ok = true;
		pr_info("sfp: pair scl=%u sda=%u eeprom read ok byte0=%02x byte2=%02x\n",
			p.scl, p.sda, res->buf[0], res->buf[2]);
		break;
	}

	if (r)
		iounmap(r);
}

static int sfp_proc_show(struct seq_file *m, void *v)
{
	struct sfp_result res;

	mutex_lock(&sfp_lock);
	sfp_do_scan(&res);
	mutex_unlock(&sfp_lock);
	sfp_report(m, &res);
	return 0;
}

/*
 * p195: read-only EEPROM snapshot for in-tree helpers (sfp_ae.c).
 * Performs the same read-only scan under sfp_lock; never writes EEPROM.
 * Returns 0 when the EEPROM was read, -ENODATA otherwise.  *present is the
 * module-present flag derived from GPIO32 (1 = present).
 */
int sfp_eeprom_snapshot(u8 *buf, size_t len, int *present)
{
	struct sfp_result res;

	mutex_lock(&sfp_lock);
	sfp_do_scan(&res);
	mutex_unlock(&sfp_lock);
	if (present)
		*present = res.present32 ? 0 : 1;
	if (!res.eeprom_ok)
		return -ENODATA;
	if (buf && len) {
		size_t n = min_t(size_t, len, sizeof(res.buf));

		memcpy(buf, res.buf, n);
	}
	return 0;
}
EXPORT_SYMBOL_GPL(sfp_eeprom_snapshot);

/*
 * p195: the one-shot init scan runs early (inside bcm_gbpm_init, before
 * userspace) and its pr_info lines can be evicted from a small dmesg ring
 * before anyone looks.  Re-run the same read-only scan once 15s after
 * module init so the full report is reliably visible in dmesg.
 */
static void sfp_rescan_work_fn(struct work_struct *work)
{
	struct sfp_result res;

	mutex_lock(&sfp_lock);
	sfp_do_scan(&res);
	mutex_unlock(&sfp_lock);
	pr_info("sfp: delayed 15s auto-scan report follows\n");
	sfp_report(NULL, &res);
}
static DECLARE_DELAYED_WORK(sfp_rescan_work, sfp_rescan_work_fn);

static int sfp_proc_open(struct inode *inode, struct file *file)
{
	return single_open(file, sfp_proc_show, NULL);
}

static const struct proc_ops sfp_proc_ops = {
	.proc_open = sfp_proc_open,
	.proc_read = seq_read,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

/*
 * Called from bcm_gbpm_init() after legacy IO mapping is initialised.
 * Runs the read-only probe once (unless sfp_scan=0) and exposes
 * /proc/sfp_eeprom for re-running the same probe later.
 */
int sfp_scan_init(void)
{
	struct sfp_result res;
	struct proc_dir_entry *de;

	if (sfp_scan) {
		mutex_lock(&sfp_lock);
		sfp_do_scan(&res);
		mutex_unlock(&sfp_lock);
		sfp_report(NULL, &res);
	}

	de = proc_create("sfp_eeprom", 0444, NULL, &sfp_proc_ops);
	if (!de)
		pr_warn("sfp: proc_create(/proc/sfp_eeprom) failed\n");
	if (sfp_scan)
		schedule_delayed_work(&sfp_rescan_work, msecs_to_jiffies(15000));

	return 0;
}
