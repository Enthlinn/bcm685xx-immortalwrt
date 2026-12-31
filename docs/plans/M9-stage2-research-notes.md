# M9 Stage2 实现级调研笔记（BPCM / RNR Core0 / BBH PDBASE / fork 推送）

> 性质：只读代码调研，未改源码、未构建、未上板。日期 2026-12-28。
> 目的：给 Stage2 实现子代理提供可直接照抄的 C 片段与命令。
> 标签：【事实】= 源码/日志直接看到；【推断】= 多处一致但未上板验证；【未知】。

---

## 1. BPCM/PMB 访问（6.18 内核）

### 1.1 结论

**6.18 内核可以直接 MMIO 访问 BPCM，不需要 ATF SMC。** 6858 的 BPCM 是挂在 PROCMON（`0x80280000`）下的 PMBM 适配器，用 4 个寄存器做间接读写即可。证据链：

1. 6858 的硬件布局在 Broadcom SDK 头文件里：`vendor/broadcom-sdk/shared/opensource/include/bcm963xx/6858_map_part.h:128` `PROC_MON_PHYS_BASE 0x80280000`；`:2720-2734` 定义 `PMBMaster`（ctrl/wr_data/timeout/rd_data 四寄存器）；`:2766` `PMBM[2]` 位于 `0xc0`（每实例 stride `0x20`）；`:2772` `PROCMON` 复合结构。
2. Broadcom 在 `port/support/bcm_pmc.c` 里已经写了纯 MMIO 的 6858 驱动（**这是 M8 期间实际在 6.18 板上跑过的代码**）：
   - `port/support/bcm_pmc.c:27-42`：`PROCMON_BASE = 0x80280000`、`PMBM_OFFSET = 0xc0`、`PMBM_STRIDE = 0x20`、`PMBM_REGS {ctrl=0x00, wr_data=0x04, rd_data=0x0c}`；
   - `port/support/bcm_pmc.c:121-186`：`bcm_pmb_read_locked()` / `bcm_pmb_write_locked()` 与导出的 `ReadBPCMRegister(dev, wordOffset, &val)` / `WriteBPCMRegister(dev, wordOffset, val)`（`EXPORT_SYMBOL`）；
   - `port/support/bcm_pmc.c:251-288`：`bcm_pmc_xrdp_init()`（对 XRDP/QM/RC_QUAD0..3 做 zone 上电、SR 软复位、UBUS RQ0..3 token credit），`EXPORT_SYMBOL(bcm_pmc_xrdp_init)`；
   - `port/support/bcm_pmc.c:297-355`：`bcm_pmc_wan_init()`（`PMB_ADDR_WAN`）；`:364-411` 读 RDP 频率。
3. 主线上游 6.18 也有同类 PMB 驱动（`drivers/reset/reset-bcm63xx-pmb.c` 用 `include/linux/reset/bcm63xx_pmb.h`，同样的 CTRL/WR/RD 偏移、START/TIMEOUT/BUSY 位与 `(addr&0xff)<<12|off` 命令格式），但上游只匹配 `brcm,bcm4908-pmb`/`bcm63138`，**不覆盖 6858 的 PROCMON 槽**；所以 6858 必须用我们自己的 4 寄存器 helper（或直接复用 `port/support/bcm_pmc.c` 的写法）。
4. 设备号与偏移（`vendor/broadcom-sdk/shared/opensource/include/pmc/pmc_drv.h:741-810`，6858 的 `#ifdef BCM6858` 段）：
   - `PMB_BUS_ID_SHIFT = 8`，`PMB_BUS_MAX = 2`，XRDP/QM/RC_QUAD 全在 **bus 1**；
   - `PMB_ADDR_XRDP = 0x10c`、`PMB_ADDR_XRDP_QM = 0x10d`、`PMB_ADDR_XRDP_RC_QUAD0..3 = 0x10e..0x111`（`12..17 | (1<<8)`）；
   - `PMB_ADDR_WAN = 0x10b`（`11 | (1<<8)`），`PMB_ADDR_RDPPLL = 0x003`（bus 0）；
   - BPCM 寄存器 word 偏移（P3 里同名宏，见 `port/xrdp/xrdp_m3_probe_main.c:101-115` 附近）：`BPCM_REG_CAPABILITIES = 1`、`BPCM_REG_SR_CONTROL = 10`、`BPCM_REG_ZONE(i) = 16 + i*4`；
   - zone 控制位：`DPG_CTL_EN=bit8`、`PWR_DN_REQ=bit9`、`PWR_UP_REQ=bit10`、`MEM_PWR_CTL_EN=bit11`、`BLK_RESET_ASSERT=bit12`、`PWR_OFF_STATE=bit25`、`PWR_ON_STATE=bit26`。
5. **M8 板上实证**（`port/owrt-test/logs/p101-m3-start.txt` 及 p119/p122/p138 日志）：
   ```
   xrdp_m3: PMB(0x10c) capabilities=0x00000b03 zones=3 sr_control=0xffffffff(ret=0)
   xrdp_m3: PMB(0x10c) zone0 ctrl=0x2c001000 pwr_on=1 pwr_off=0   (zone1/zone2 同)
   xrdp_m3: PMB(0x10d) capabilities=0x00000201 zones=1 sr_control=0x000000ff(ret=0)
   xrdp_m3: PMB(0x10e..0x111) capabilities=0x00000201 zones=1 sr_control=0xffffffff(ret=0)
   xrdp_m3: all PMB zones powered after 0 polls
   xrdp_m3: PMB(0x10c) sr_control 0xffffffff -> 0xffffff00 (clear, readback=0xffffff00, tries=1)
   xrdp_m3: PMB(0x10d) sr_control 0x000000ff -> 0x00000000 (clear, readback=0x00000000, tries=1)
   ```
   即：CFE 已经把 6 个设备全部上电（`pwr_on=1`），但 SR_CONTROL 还残留 reset 状态，必须按 P3 流程清掉再释放；读回值完全符合预期。

### 1.2 关键提醒：P3 的符号来源与 crysister 树缺口

- `port/xrdp/xrdp_m3_probe_main.c:1054` 注释说 “old bcm_support_probe.ko has these, but not bcm_pmc_xrdp_init”。原因：`port/support/bcm_support_probe.ko` + `Module.symvers` 是 2026-12-21 的旧产物（`Module.symvers:27-28` 只有 `Read/WriteBPCMRegister` 与 `bcm_pmc_wan_init`，没有 `bcm_pmc_xrdp_init`），而 `port/support/bcm_pmc.c` 是 2026-12-22 才加的功能。**immortalwrt 实际构建出的 `bcm6858-drivers/support/bcm_pmc.c` 是同一份源码，编出的 ko 已导出 `bcm_pmc_xrdp_init`（nm 可见 `T 8f2c`）**，所以 M8 里 P3 是自带 `xrdp_power_reset()` 序列（`:1759-1806`），没有调用 `bcm_pmc_xrdp_init`。
- **`work/m9-build/owrt-crysister` 树里完全没有 support/bcm_pmc/BPCM 代码**（`target/linux/bcmbca/files-6.18/drivers` 下只有 `net/ethernet/broadcom/bcm6856_xrdp`）。crysister 的上游 `immortalwrt/package/kernel/bcm6858-drivers/Makefile` 才把 `port/support` 等编译进 `bcm_support_probe.ko`（AUTOLOAD 40），而 crysister 树默认没有这个包。
- Stage1 的 `bcm6858_xrdp_main.c` 没有做 BPCM，直接 ioremap `0x82000000` 并读 XRDP/RNR 寄存器能成功——因为 CFE 把 XRDP 域上电了，且 SR reset 已释放（M8 实测 `pwr_on=1`）。但 Stage2 若要复位或重配 QM/RNR_QUAD0..3，**必须自带 BPCM 序列**；否则 CFE 遗留状态（如 P3 观察到的 QM/Runner 残留）不可控。

### 1.3 可直接抄的 C（独立 PMBM helper + zone 上电 + SR 复位）

建议把以下代码放进 `bcm6858_xrdp_main.c`（或新 `bcm6858_xrdp_bpcm.c`），不改任何其他树。取自 `port/support/bcm_pmc.c:27-186` 与 `xrdp_m3_probe_main.c:1620-1806`，去掉了原版对 `ubus_master_set_token_credits()` 的依赖（crysister 树没有该符号；自写 Core0 方案不依赖 stock RQ credit；若后续要跑 stock DPU 再补）。

```c
#include <linux/io.h>
#include <linux/delay.h>
#include <linux/spinlock.h>
#include <linux/ioport.h>

#define BCM6858_PROCMON_PHYS   0x80280000UL
#define BCM6858_PROCMON_SIZE   0x1000UL
#define BCM6858_PMBM_OFFSET    0xc0UL
#define BCM6858_PMBM_STRIDE    0x20UL
#define BCM6858_PMBM_BUS_MAX   2

/* PMBM register offsets (6858_map_part.h:2720-2734) */
#define PMBM_CTRL       0x00
#define PMBM_WR_DATA    0x04
#define PMBM_RD_DATA    0x0c

/* PMBM_CTRL command bits / format (port/support/bcm_pmc.c:130-186) */
#define PMBM_CTL_START  BIT(31)
#define PMBM_CTL_TIMEOUT BIT(30)
#define PMBM_CTL_WRITE  BIT(20)   /* READ = (0 << 20) */
#define PMBM_CMD(dev, off) ((((dev) & 0xffU) << 12) | ((off) & 0xfffU))

static DEFINE_SPINLOCK(bcm6858_pmbm_lock);
static void __iomem *bcm6858_pmbm_base;

static int bcm6858_pmbm_init(void)
{
    if (bcm6858_pmbm_base)
        return 0;
    bcm6858_pmbm_base = ioremap(BCM6858_PROCMON_PHYS, BCM6858_PROCMON_SIZE);
    if (!bcm6858_pmbm_base)
        return -ENOMEM;
    return 0;
}

static int bcm6858_pmbm_xfer(u16 dev, u32 word_off, bool write, u32 *val)
{
    unsigned int bus = (dev >> 8) & 0x3;
    void __iomem *base;
    u32 ctrl;
    unsigned long flags;
    int ret = 0, i;

    if (!bcm6858_pmbm_base || bus >= BCM6858_PMBM_BUS_MAX)
        return -EINVAL;

    base = bcm6858_pmbm_base + BCM6858_PMBM_OFFSET + bus * BCM6858_PMBM_STRIDE;

    spin_lock_irqsave(&bcm6858_pmbm_lock, flags);
    if (write)
        writel(*val, base + PMBM_WR_DATA);

    writel(PMBM_CTL_START | (write ? PMBM_CTL_WRITE : 0) |
           PMBM_CMD(dev, word_off), base + PMBM_CTRL);

    for (i = 0; i < 100000; i++) {
        ctrl = readl(base + PMBM_CTRL);
        if (!(ctrl & PMBM_CTL_START))
            break;
        cpu_relax();
    }
    if (ctrl & PMBM_CTL_START) {
        ret = -ETIMEDOUT;
    } else if (ctrl & PMBM_CTL_TIMEOUT) {
        ret = -EIO;                       /* BPCM slave timeout */
    } else if (!write) {
        *val = readl(base + PMBM_RD_DATA);
    }
    if (!write && ret)
        *val = 0xffffffffU;
    spin_unlock_irqrestore(&bcm6858_pmbm_lock, flags);
    return ret;
}

static int bcm6858_bpcm_read(u16 dev, u32 off, u32 *val)
{
    return bcm6858_pmbm_xfer(dev, off, false, val);
}

static int bcm6858_bpcm_write(u16 dev, u32 off, u32 val)
{
    return bcm6858_pmbm_xfer(dev, off, true, &val);
}

/* BPCM word offsets */
#define BPCM_REG_CAPABILITIES   1
#define BPCM_REG_SR_CONTROL     10
#define BPCM_REG_ZONE(i)        (16 + (i) * 4)

/* zone ctrl bits */
#define BPCM_ZONE_DPG_CTL_EN        BIT(8)
#define BPCM_ZONE_PWR_DN_REQ        BIT(9)
#define BPCM_ZONE_PWR_UP_REQ        BIT(10)
#define BPCM_ZONE_MEM_PWR_CTL_EN    BIT(11)
#define BPCM_ZONE_BLK_RESET_ASSERT  BIT(12)
#define BPCM_ZONE_PWR_OFF_STATE     BIT(25)
#define BPCM_ZONE_PWR_ON_STATE      BIT(26)

#define BCM6858_PMB_XRDP        0x10c
#define BCM6858_PMB_XRDP_QM     0x10d
#define BCM6858_PMB_XRDP_RC0    0x10e
#define BCM6858_PMB_XRDP_RC3    0x111

static int bcm6858_pmb_power_on(u16 dev, unsigned int *zones_out)
{
    u32 cap = 0, ctrl;
    unsigned int nz, z;

    if (bcm6858_bpcm_read(dev, BPCM_REG_CAPABILITIES, &cap))
        return -EIO;
    nz = cap & 0xff;
    if (!nz || nz > 16)
        nz = 1;
    if (zones_out)
        *zones_out = nz;

    for (z = 0; z < nz; z++) {
        unsigned int off = BPCM_REG_ZONE(z);
        if (bcm6858_bpcm_read(dev, off, &ctrl))
            return -EIO;
        if (ctrl & BPCM_ZONE_PWR_ON_STATE)
            continue;
        ctrl &= ~BPCM_ZONE_PWR_DN_REQ;
        ctrl |= BPCM_ZONE_DPG_CTL_EN | BPCM_ZONE_PWR_UP_REQ |
                BPCM_ZONE_MEM_PWR_CTL_EN | BPCM_ZONE_BLK_RESET_ASSERT;
        if (bcm6858_bpcm_write(dev, off, ctrl))
            return -EIO;
    }
    /* wait PWR_ON_STATE; P3 用 400 次 × 10ms 上限 */
    for (z = 0; z < nz; z++) {
        int tries;
        for (tries = 0; tries < 400; tries++) {
            if (bcm6858_bpcm_read(dev, BPCM_REG_ZONE(z), &ctrl) == 0 &&
                (ctrl & BPCM_ZONE_PWR_ON_STATE))
                break;
            msleep(10);
        }
        if (tries == 400)
            return -ETIMEDOUT;
    }
    return 0;
}

/* P3: xrdp_m3_probe_main.c:1694-1758；stock 状态 0xffffffff/0x000000ff -> clear -> release */
static int bcm6858_bpcm_sr_clear(u16 dev)
{
    u32 reg = 0, want, rb;
    int i;
    if (bcm6858_bpcm_read(dev, BPCM_REG_SR_CONTROL, &reg))
        return -EIO;
    want = reg & 0xffffff00U;
    if (bcm6858_bpcm_write(dev, BPCM_REG_SR_CONTROL, want))
        return -EIO;
    for (i = 0; i < 10; i++) {
        if (!bcm6858_bpcm_read(dev, BPCM_REG_SR_CONTROL, &rb) && rb == want)
            return 0;
        msleep(10);
    }
    return -EIO;
}

static int bcm6858_bpcm_sr_release(u16 dev)
{
    u32 rb;
    int i;
    if (bcm6858_bpcm_write(dev, BPCM_REG_SR_CONTROL, 0xffffffffU))
        return -EIO;
    for (i = 0; i < 100; i++) {
        if (!bcm6858_bpcm_read(dev, BPCM_REG_SR_CONTROL, &rb) && rb == 0xffffffffU)
            return 0;
        msleep(10);
    }
    return -EIO;
}

/* 与 P3 xrdp_power_reset() 等价的 6 设备上电+复位序列 */
static int bcm6858_xrdp_power_reset(void)
{
    static const u16 devs[] = {
        BCM6858_PMB_XRDP, BCM6858_PMB_XRDP_QM,
        BCM6858_PMB_XRDP_RC0, BCM6858_PMB_XRDP_RC0 + 1,
        BCM6858_PMB_XRDP_RC0 + 2, BCM6858_PMB_XRDP_RC0 + 3,
    };
    unsigned int z[ARRAY_SIZE(devs)];
    int i, ret;

    ret = bcm6858_pmbm_init();
    if (ret)
        return ret;
    for (i = 0; i < ARRAY_SIZE(devs); i++) {
        ret = bcm6858_pmb_power_on(devs[i], &z[i]);
        if (ret)
            return ret;
    }
    for (i = 0; i < ARRAY_SIZE(devs); i++) {
        ret = bcm6858_bpcm_sr_clear(devs[i]);
        if (ret)
            return ret;
    }
    for (i = 0; i < ARRAY_SIZE(devs); i++) {
        ret = bcm6858_bpcm_sr_release(devs[i]);
        if (ret)
            return ret;
    }
    return 0;
}
```

**注意点：**
- `pmbm_xfer()` 里 `base = procmon + 0xc0 + bus*0x20`：bus1 → phys `0x802800e0`；CTRL=+0x00、WR=+0x04、RD=+0x0c。
- 写命令需要先把数据写 WR_DATA，再写 CTRL（命令里带 `WRITE` bit20、`dev&0xff << 12`、`word_off`）。读时 CTRL 不带 bit20，完成后读 RD_DATA。P3 的 `bpcm_read_zones()`（`:1334-1380`）/`probe_bpcm_all()`（`:1381-...`）走的就是同一格式，M8 实机已验证。
- 若不想在 `bcm6858_xrdp_main.c` 里重复实现，另一条路是把 `port/support/bcm_pmc.c` 的 PMBM 部分复制成一个小模块，但**不要**照搬 `port/support/` 里的其余 legacy 依赖（`bdmf`/`rdpa` 符号）；crysister 树里没有它们。
- `bcm6858_bpcm_sr_clear()` 用 `reg & 0xffffff00` 并读回比对（P3: 10×10ms），`release` 写 `0xffffffff` 并读回比对（P3: 100×10ms）。`port/support/bcm_pmc.c:200-245` 的旧实现是写 0 再写 0xff，不做读回轮询；**优先用 P3 的读回轮询版本**（M8 实测 `tries=1` 成功）。
- SR 清完/释放后，stock 还做 `ubus_master_set_token_credits(MST_PORT_NODE_RQ0+i, 20, 1)`（`xrdp_m3_probe_main.c:1803-1806`）。crysister 树没有 `ubus_master_set_token_credits`；M8 注释说明它只影响 stock DPU 的 QM/Runner 消费，自写 Core0 + 直接操作 RNR 不依赖它。若日后发现 RNR Core 的 UBUS 访问被限流，再按 AG 的 `UBUS_MNR` 寄存器（RQ0..3 token credit）补写。

---

## 2. RNR Core0 当前状态与启动序列

### 2.1 地址（6858，16 核）

`port/rdpa-core/rdp_subsystem/XRDP_RNR_{MEM,INST,CNTXT,REGS}_AG.c` 地址数组：

| 块 | Core0 | 公式（q=0..3, c=0..3） | 大小 |
|---|---|---|---|
| RNR_MEM | `0x82200000` | `0x82200000 + q*0x100000 + c*0x20000` | `0x4000`（2×0x800 words；`XRDP_AG.h:15700-15707`） |
| RNR_INST | `0x82210000` | `+0x10000` | `0x8000`（8192 words，`RAM_CNT=0x1fff`） |
| RNR_CNTXT | `0x82218000` | `+0x18000` | `0x800`（512 words，`RAM_CNT=0x1ff`） |
| RNR_REGS | `0x82280000` | `0x82280000 + q*0x100000 + c*0x1000` | 0x1000/核 |
| RNR_QUAD | `0x82288000` | `+0x100000*q` | - |

Stage1 的 `XRDP_OFF_CNTXT_CORE0=0x218000`、`XRDP_OFF_RNR_REGS=0x280000` 与上表一致（xrdp base `0x82000000`）。

### 2.2 GLOBAL_CTRL `0x01ffe701` 逐位判读

字段定义：`port/rdpa-core/rdp_subsystem/XRDP_AG.h:3373-3396`（mask），描述在 `port/rdpa-core/rdp_subsystem/XRDP_RNR_REGS_AG.c:34-134`；寄存器偏移 `XRDP_AG.h:15723-15727`（`GLOBAL_CTRL` 在 RNR_REGS+0x00）。

| bits | 字段 | 定义/描述 | `0x01ffe701` 取值 |
|---|---|---|---|
| 0 | `EN` | “Runner enable. When reset runner pipe is halted, instruction memory and context memory can be accessed by the CPU. The CPU can reset or set this bit. The firmware can reset this bit by writing to the disable bit at the runner I/O control register.” | **1（已使能）** |
| 1 | `DMA_ILLEGAL_STATUS` | “Notifies about DMA illegal access (>16 cycles on UBUS). Sticky bit. cleared by writing 1.” | 0（无 illegal） |
| 7:2 | `RESERVED0` | RW，无描述 | 0 |
| 17:8 | `MICRO_SEC_VAL` | “Micro_sec_val”（无进一步描述；10-bit，典型值 1000 表示 1µs×1000 节拍） | `0x3e7` = **999** |
| 31:18 | `RESERVED1` | RW，无描述 | `0x7f`（bits 24:18=1111111） |

分解算式：`0x01ffe701 = (0x7f << 18) | (0x3e7 << 8) | (0 << 2) | 0 | 1`。M7/M3 在 6858 上实读各核 `rnr[0..4] gctl=0x01ffe701`（`port/xrdp/analysis/t13-d94-e5c-decode.md:312-320`、`qm-cm-analysis.md:24,142`），说明 **CFE/stock 已经把 RNR 使能，且 `MICRO_SEC_VAL=999`、保留位被写成 `0x7f`**。

**关键行为**：`EN=1` 后 CPU 读 `RNR_CNTXT`/`RNR_INST` 返回的是固定 pattern（如 16B `00020000 28010000 8ca0d282 00020000`，见 `port/xrdp/analysis/rnr-context.md:52-80`），不是真实内容；只有清 `EN`（bit0=0）后 CPU 才能读写 context/instruction RAM。所以 Stage2 严禁在 `EN=1` 时依赖读回 context 校验——要校验只能写前/写后清 EN 再读。

### 2.3 PC_STS / PROFILING_STS 判定

- `CFG_PC_STS`（RNR_REGS + `0x5c`，`XRDP_AG.h:3733-3751`）：
  - `CURRENT_PC_ADDR` = bits[12:0] mask `0x1fff`（13 bit，指令字地址/字节 PC，取决于微码语义；AG 名 `CURRENT_PC`）；
  - `PC_RET` = bits[28:16] mask `0x1fff0000`；
  - bits[15:13] 与 bits[31:29] reserved。
  - M8 实读：所有核 `pc` 的 low13 长期为 1（`t13-d94-e5c-decode.md:316-320`），在 `IDLE_NO_ACTIVE_TASK=1` 时它是自由计数/噪声，**不能单靠低 13 位判活**。
- `CFG_PROFILING_STS`（RNR_REGS + `0xb0`，`XRDP_AG.h:3753-3781`；描述见 `XRDP_RNR_REGS_AG.c:1480-1570`）：
  - `TRACE_WRITE_PNT` = bits[12:0] mask `0x1fff`；
  - `IDLE_NO_ACTIVE_TASK` = bit13 mask `0x2000`，描述 **“No active task”**；
  - `CURR_THREAD_NUM` = bits[17:14] mask `0x3c000`，描述 “Current thread num”；
  - `PROFILING_ACTIVE` = bit18 mask `0x40000`，描述 "Status of profiling ON/OFF"（不是“核在跑”）；
  - `TRACE_FIFO_OVERRUN` = bit19 mask `0x80000`；
  - reserved bits[31:20]。
  - **运行/idle 判据**：`GLOBAL_CTRL.EN==1` 且读 `PROFILING_STS`，若 `IDLE_NO_ACTIVE_TASK==0` 且 `CURR_THREAD_NUM` 稳定在某个线程号（例如 0/1）→ 核在跑；若 `IDLE_NO_ACTIVE_TASK==1` → 无活动 task（idle）。M8 不同日志 `idle` 值 rnr0..3=0xffffff、rnr4=0 属于 `driver rnr` 打印的另一寄存器/累计计数（`qm-cm-analysis` 的 `idle` 不是 PROFILING_STS 本身），不要混用；**Stage2 直接读 `RNR_REGS+0xb0` 解码上述位**。
- 其他可读状态：`CPU_WAKEUP`（+0x04，bits[3:0] `THREAD_NUM`，“The thread number to be invoked by the CPU”；M8 实读 rnr0..4 = 0/3/6/4/0，`t13-d94-e5c-decode.md:315`）、`INT_CTRL`(+0x08)、`INT_MASK`(+0x0c)、`GEN_CFG`(+0x30)、`DDR_CFG`(+0x40)、`PSRAM_CFG`(+0x44)、`SCH_CFG`(+0x4c)、`STALL_CNT1/2`(+0xc0/+0xc4)、`IDLE_CNT1`(+0xc8)、`JMP_CNT`(+0xcc)（偏移见 `XRDP_AG.h:15728-15790`）。

### 2.4 启动序列（可直接照 C）

**依据**：6858 stock `rdp_drv_rnr.c:118-193`（清零/写 INST/CNTXT）、`XRDP_RNR_REGS_AG.c` 字段、`xrdp_drv_rnr_regs_ag.c:131-155`（`rnr_enable_set` 是 RMW bit0）、6856 驱动 `bcm6856_xrdp_main.c:621-666`（清 EN→写 INST/CNTXT…→置 EN）。

```c
/* 只操作 Core0（q=0,c=0）：不碰 core1..15 */
#define RNR0_MEM     0x82200000U
#define RNR0_INST    0x82210000U
#define RNR0_CNTXT   0x82218000U
#define RNR0_REGS    0x82280000U
#define RNR_GLOBAL_CTRL  0x00
#define RNR_CPU_WAKEUP   0x04
#define RNR_PSRAM_CFG    0x44
#define RNR_DDR_CFG      0x40
#define RNR_PC_STS       0x5c
#define RNR_PROF_STS     0xb0
#define RNR_NOP_OPCODE   0xfc000000U

/* 1) 停核：清 EN，等 pipe halted（读回 bit0=0） */
ctrl = readl(rnr0_regs + RNR_GLOBAL_CTRL);
writel_relaxed(ctrl & ~BIT(0), rnr0_regs + RNR_GLOBAL_CTRL);
wmb();
udelay(50);
ctrl = readl(rnr0_regs + RNR_GLOBAL_CTRL);   /* 期望 bit0=0 */

/* 2) 清 RNR_MEM(0x4000) 与 CNTXT(0x800)。CNTXT 按 word 写 0 即可（hole 也写 0，
 *    与 stock MESET 整块清零一致；写非 zero 镜像时不要写 hole，见 §2.5） */
for (i = 0; i < 0x4000; i += 4) writel_relaxed(0, rnr0_mem + i);
for (i = 0; i < 0x800;  i += 4) writel_relaxed(0, rnr0_cntxt + i);

/* 3) 写 INST：先全部填 NOP(0xfc000000)，再逐 word 写微码。设备是 BE32：
 *    write_bytes(val) = cpu_to_be32(val)，用 iowrite32be(val, inst+i*4) 或 writel(swab32(val)) */
for (i = 0; i < 8192; i++)
        iowrite32be(RNR_NOP_OPCODE, rnr0_inst + i * 4);
for (i = 0; i < fw_words; i++)
        iowrite32be(fw[i], rnr0_inst + i * 4);

/* 4) 写 CNTXT 线程镜像：6858 stride 0x80，word 3/7/11/15/... 是 hole，不能写；
 *    R8=w0,R9=w1,R10=w2,R11=w4,R12=w5,R13=w6,R14=w8,R15=w9,R16=w10,R17=w12,...
 *    ctx[thr] 是 32 个 u32；写时 skip (w & 3)==3，并用 iowrite32be(ctx[w], base+thr*0x80+w*4)
 *    （逻辑值按 BE 写，同 rdp_rnr_write_context() 的 MWRITE_32 swap4bytes） */

/* 5) RNR_REGS 配置：按 stock 值写 PSRAM_CFG=0x826（DMA_BASE[19:0]=0x826?
 *    实际含义见 AG:3554-3562；6856 驱动也写 0x826）。DDR_CFG/GEN_CFG/SCH_CFG 按需。
 *    若只需要 Core0 自写微码、不用 PSRAM，可先保持 0 或 stock 值，上板看是否 DMA_ILLEGAL。 */
writel_relaxed(0x00000826U, rnr0_regs + RNR_PSRAM_CFG);

/* 6) 可选：写 RNR_MEM[0x64]=1（6856 host-bridge 的全局标志约定，自写微码可沿用） */

/* 7) 置 EN：RMW 保留 MICRO_SEC_VAL 等其余位（930 或 0x01ffe701 & ~1 均可；
 *    建议保留读回值：ctrl | BIT(0)，第一次写时 ctrl 已含 0x3e7/0x7f） */
wmb();
writel_relaxed(ctrl | BIT(0), rnr0_regs + RNR_GLOBAL_CTRL);
wmb();

/* 8) 读状态：EN、PC_STS、PROFILING_STS（见 §2.3）；确认 IDLE_NO_ACTIVE_TASK 与线程号 */
```

**关键注意事项：**
- **只碰 Core0**：不要像 stock `rdp_block_enable()`（`data_path_init.c:2338-2340`，`for idx 0..RNR_LAST`，`RNR_LAST=2`）那样 enable core1/2；也不要写 `RNR_QUAD+0x570` 的 `ENABLE_POWERSAVE_CORE_1..3`。M8 实读 6858 上电后 core1..4 都是 `0x01ffe701`（已被 CFE/stock 启用过），Stage2 启动前应先逐核读 `GLOBAL_CTRL`，确认只操作 core0 且把 core1..15 也清掉 EN（避免 stock 遗留微码继续跑）。这部分是设计 §1.3 的建议，代码上很简单：遍历 q=0..3,c=0..3，写 `regs & ~1`；或者先只清 core1..3。
- **字节序**：6858 RNR 的 INST/CNTXT/MEM 都是用 `MWRITE_32`（`swap4bytes`）大端写入；LE CPU 上用 `iowrite32be`/`writel(swab32(v))`。`CNTXT` 读回（EN=0 时）得到 raw = swab32(logical)，校验时再 `swab32()`。
- **CNTXT 带洞**：36 个可写 word/线程（32 words 中跳过 8 个 hole）？“每 4 word 的第 4 个是 hole” → 32 word 中 8 hole、24 可用（R8..R31）。6858 的 `rdp_platform.c:106` `reg_id[32]` 给出映射：R8→w0,R9→w1,R10→w2,R11→w4,R12→w5,R13→w6,R14→w8,R15→w9,R16→w10,R17→w12,...；`rdp_rnr_write_context()`（`rdp_drv_rnr.c:238-253`）写时 `if ((i&3)==3) continue;`，并且 **一次写 512 words 时还要注意线程/word 总跨度**：`n = 0x800/4 = 512`，它按线性 word 写并跳过所有 `i&3==3` 的 hole（包含每个线程的 hole）。初始化清零时整块写 0 可以（stock `rdp_rnr_init()` 是 `MEMSET(...0, mem_cntxt_byte_num)`），但写微码镜像时必须 skip hole。
- **PC_STS/PROFILING_STS**：`EN=1` 后等待 10–50ms 再看 `PROFILING_STS.IDLE_NO_ACTIVE_TASK` 与 `CURR_THREAD_NUM`；`PC_STS` 仅作辅助（`CURRENT_PC_ADDR` 13b、`PC_RET` 13b）。判断微码是否卡死：连续两次读 `PC_STS.CURRENT_PC_ADDR` 不变且 `IDLE=0`→ 卡在等待；若 `IDLE=1` → 微码已执行到 WAIT 且无线程可调度（正常 idle）。如果 `IDLE=0` 但 `PC` 在乱跑，多半是微码/向量/IBUS 未初始化好。
- **向量表**：6856 微码向量在 `INST` 偏移 0x000（boot）、0x003（trap）、0x055（rx_entry）、0x0c2（tx_entry）等（`vendor/crysister/bcm685xx-packages/bcm6856-rnr-offload/runner/rnr_host_bridge.S:1-40`）；这些是 image 内字地址。6858 上自写微码沿用相同约定即可（vector 目标仍是 INST 的 word 索引；具体由 rnr-asm.py 按 `.org` 生成），但**必须重新核 6858 的 RNR ISA/指令编码是否与 6856 同版本**——目前源码只能证明两者都用 `RNR_NOP_OPCODE=0xfc000000`、`WAIT` 编码一致（6858 image1 的 0x24010647 等，见 `t13-wait-decode.md`），未验证全部 opcode；实现时先跑一个仅含 `boot_init` + `WAIT` 的极简微码验证 EN→PC_STS/IDLE 行为，再加 RX/TX 逻辑。

### 2.5 6856 vs 6858 差异（vendor rnr-offload 是否已有 6858 适配）

结论：**没有。** `vendor/crysister/bcm685xx-packages/bcm6856-rnr-offload` 整个包是 BCM6856（TEWA-1108V / BCM68560_B1）专用，所有地址、stride、队列/BB_ID 常量都硬编码 6856：

| 项 | 6856（包内现状） | 6858（本机） | 证据 |
|---|---|---|---|
| Core0 基址 | `0x82c00000`（RNR_MEM）/`0x82c10000`(INST)/`0x82c18000`(CNTXT)/`0x82d00000`(REGS) | `0x82200000`/`0x82210000`/`0x82218000`/`0x82280000` | `runner/rnr_host_bridge.S:22-28`, `kmod/bcm6856_xrdp.h:168-183`；`XRDP_*_AG.c` |
| CNTXT stride | **0x60**（16 线程×24 word，R8..R31 连续，无 hole；`THR*0x60 + (reg-8)*4`） | **0x80**（16 线程×32 word，每 4 word 第 4 个为 hole） | `kmod/bcm6856_xrdp.h:179-183`, `runner/rnr_host_bridge.S:22-28`；`rnr-context.md`, `rdp_platform.c:106` |
| RNR_REGS | `0x82d00000`，stride `0x1000` | `0x82280000`，quad*0x100000+core*0x1000 | `kmod/bcm6856_xrdp.h:168-169`；`XRDP_RNR_REGS_AG.c:3032-3058` |
| RNR 核数/编址 | 连续 8 核？ | 16 核（4 quad×4），quad 间距 0x100000 | `XRDP_RNR_CNTXT_AG.c:93-111` |
| BBH_TX | `0x82d90000`（单窗口），窗口内 host ring `0x82c00800`(RX)/`0x82c00c00`(TX)，legacy TX `0x82c00050/0xdc` | `0x82d00000+0x4000*i` 每核独立 TX/RX 窗口；**无**窗口内 ring 证据；host ring 在 DDR + RDD 描述符表 | `kmod/bcm6856_natc.c:7-11`、`rnr_host_bridge.S:30-40`；`M9-6856-to-6858-map.md:61-95` |
| ITR 地址 | `0x82d9808c`（BBH_TX+0x8c？） | `0x82d2a08c`（UBUS_SLV+0x8c） | `rnr_host_bridge.S` vs `XRDP_AG.h:16859-16868` |
| QM/FPM | `0x82100000`/`0x82a00000`（与 6858 数值巧合相同！） | 相同基址，但队列号/BB_ID 语义不同 | `package Makefile` description；`RDDA:7755-7775` |
| 队列号 | 6856 本地常量 | 6858：qm group4=257 (`Q_CPU_TX_EGRESS`), group5=258, CPU_RX=256, CPU_RX_COPY_NORMAL=268, EXCLUSIVE=267 | `data_path_init.c:2166-2176`, `RDDA:7755-7775` |
| 微码工具 | `rnr-asm.py` 注释明确 “BCM68560_B1 Runner Core 1 (0x82c20000.., 0x82d01000)”；仅有 6856 向量/常量 | 需改符号名、地址、参数化；`--le-mmio` 可处理 LE 写 | `runner/rnr-asm.py:4-12`, `package Makefile` |
| 6858 适配现状 | 无 6858 分支/宏；`grep -rn 6858` 包内无命中 | - | `vendor/crysister/bcm685xx-packages/bcm6856-rnr-offload/` |

（包内 `KMOD` 只依赖 `bcm6856_xrdp_offload.h` 与 `kmod/bcm6856_sys`，是 6856 板级专用的实现；不要直接搬到 6858。）

---

## 3. BBH PDBASE/PDSIZE 与 host ring / 描述符

### 3.1 BBH_TX 地址、PDBASE/PDSIZE 字段与单位

- **BBH_TX 块地址**（`port/rdpa-core/rdp_subsystem/XRDP_BBH_TX_AG.c:6419-6439`）：8 个 LAN 核 `0x82d00000 + 0x4000 * bbh_id`（`0x82d00000..0x82d1c000`），PON 窗口 `0x80170000`。Stage2 用 LAN core0 → 基址 `0x82d00000`，stride `0x4000`。
- **寄存器偏移**（`XRDP_AG.h:17749, 17818-17833`）：
  - `COMMON_CONFIGURATIONS_Q2RNR` = `+0x48`（每对 queue→RNR 1B，值为 `RNR0=0` 等，`data_path_init.c:131` `{RNR0,RNR0}`）；
  - `LAN_CONFIGURATIONS_PDBASE` = `+0x400`；
  - `LAN_CONFIGURATIONS_PDSIZE` = `+0x450`；
  - `LAN_CONFIGURATIONS_PDWKUPH` = `+0x500`；`PD_BYTE_TH` = `+0x550`；`PD_BYTE_TH_EN` = `+0x600`；`PDEMPTY` = `+0x604`。
- **字段位域**（`XRDP_AG.h:13383-13430`，`PDBASE` / `PDSIZE` 各 32 bit，直接 `readl/writel`）：
  - `PDBASE`：`FIFOBASE0 = bits[8:0]`、`reserved0 = [15:9]`、`FIFOBASE1 = bits[24:16]`、`reserved1 = [31:25]`；
  - `PDSIZE`：`FIFOSIZE0 = bits[8:0]`、`reserved0 = [15:9]`、`FIFOSIZE1 = bits[24:16]`、`reserved1 = [31:25]`。
- **单位 = PD FIFO 槽位（PD 条目数 − 1），不是 DDR 地址**：
  - `rdp_drv_bbh_tx.h:51-58` 注释 “size of each one of FIFOs 0-7 is 40 PDs”，对应 `BBH_TX_LAN_FE_PD_FIFO_SIZE 39`，且 `BASE_1 = BASE_0 + SIZE + 1` → **`size` 字段是条目数 − 1，`base` 字段是该 FIFO 在 BBH 内部 PD FIFO 空间的起始槽位**；
  - 6858 LAN 的 stock 值：`BBH_TX_DS_PD_FIFO_SIZE_0 = BBH_TX_DS_PD_FIFO_SIZE_1 = 8`（`rdp_platform.h:67-68`，即每 FIFO 9 个 PD 槽；MDU 模式注释说用 4 而非 8，`data_path_init.c:1039`）；`base0 = 0`、`base1 = base0 + size0 + 1 = 9`（`data_path_init.c:131-132, 987-991`）；
  - 实际写寄存器：`rdp_drv_bbh_tx.c:80-84`（`LAN_CONFIGURATIONS_PDBASE/H`）→ `xrdp_drv_bbh_tx_ag.c:1855-1875`；实测组合：
    - `PDBASE = (9 << 16) | 0 = 0x00090000`
    - `PDSIZE = (8 << 16) | 8 = 0x00080008`
    - `PDWKUPH = 0x00000000`（`data_path_init.c:133` `{0,0}`）
    - `Q2RNR` 写 pair0/pair1 = RNR0/RNR0（`rdp_drv_bbh_tx.c:71-76`、`data_path_init.c:131`）。
  - 结论：**PDBASE 不是 6856 那种 DDR 描述符环基址**；它是 BBH 内部 PD FIFO 的槽位索引。若 Stage2 自写 RNR 微码直接往 BBH 写数据/描述符，需要的是走 stock 的 BBH_TX `common_configurations`（`base_addr_low/high` = FPM 物理基址、`rnr_cfg` 的 `tcont_addr/ptr_addr/task_number` 等，`data_path_init.c:1005-1060`、`rdp_drv_bbh_tx.c`），而不是 PDBASE。
- **QM 镜像**（可选，stock QM 侧）：QM base `0x82100000`（`XRDP_QM_AG.c:19449-19452`）；`QM_BBH_TX_QM_BBHTX_LAN_CONFIGURATIONS_PDBASE = +0x50400`、`PDSIZE = +0x50450`（`XRDP_AG.h:15431,15434`，字段 `:2418-2453`，与 BBH_TX 侧同 bit 布局）。stock LAN 是否写 QM 镜像本注释未逐行验证；若走 stock QM，先按 BBH_TX 侧同值（`0x00090000`/`0x00080008`）对齐，再由 QM `RUNNER_GRP_PDFIFO_CONFIG`（`XRDP_AG.h:14955` `+0x308`，`xrdp_drv_qm_ag.c:257-272`，`BASE_ADDR` 11 bit / `SIZE` 2 bit 为 2/4/8 编码，`rdp_drv_qm.h:149-154`）配套配置 runner group 的 PD FIFO。**上板前先只读 BBH_TX `+0x400/+0x450` 与 QM `+0x50400/+0x50450` 核对 CFE/stock 已写值。**

### 3.2 host ring 表与描述符（stock RDD 格式，全部 big-endian）

**重要**：stock 的 `RDD_CPU_*` 表放在 **RNR core 的 `RNR_MEM` 窗口**（每核 16 KB：`0x82200000 + core*0x20000`，`RNR_MEM_ADDRS[]` `XRDP_RNR_MEM_AG.c:144-161`；`rdp_runner_core_addr[i] = RNR_MEM.addr[i] + HIGH`，`rdp_drv_rnr.c:72-81`），不是 DDR。`RNR_MEM` 可由 CPU 访问（`MWRITE_*` 直接写到 `rdp_runner_core_addr[core] + 表偏移`；6856 驱动也在 core 运行时读写 `RNR_MEM+0xc00`）。**但 Stage2 若清 EN 后整块清 `RNR_MEM`（如 §2.4 的 `for 0..0x4000`），会连带清掉这些表；应在清 EN 之后、置 EN 之前重建，或者把表放在我们自己的槽位。** stock 表偏移（segment 索引 1=CPU RX core、2=CPU TX core，`rdd_data_structures_auto.c`）：

| 表 | 偏移（RX core / TX core） | 定义 |
|---|---|---|
| CPU data ring descriptor 表（16 项 ×16B = 0x100） | `0x3000` | `rdd_data_structures_auto.c:2153-2170`、`:4092` |
| RX copy PD FIFO（4×16B） | `0x1480` / — | `rdd_data_structures_auto.c:1493`、`:3483-3494` |
| recycle ring descriptor 表 | `0x1470` / `0x23f0` | `:1471-1478` |
| recycle ring index DDR addr 表（2×8B） | `0x1560` / `0x2420` | `:1515-1522` |
| feed ring descriptor | `0x15e0` / `0x1b30` | `:1603-1611` |
| TX egress PD FIFO | — / `0x2480` | `:2857-2865` |

**（a）环描述符 `RDD_CPU_RING_DESCRIPTOR_DTS`：16 字节，BE**

证据：`rdd_data_structures_auto.h:3406-3467`；写入序列 `rdd_cpu_rx.c:69-155`。内存字节布局（用 `writew`/`writel` 时按 BE：`iowrite16be`/`iowrite32be`，或 `swab`）。

| 偏移 | 宽度 | 字段 | 说明 |
|---|---|---|---|
| 0x00 | u16 | `bits[15:11] = size_of_entry`，`bits[10:0] = number_of_entries` | 一个 BE 16-bit word；`size_of_entry` = 每个环条目大小（data ring 传 16；recycle stock 硬编码 8，注释 “change to size_of_entry when sw is fixed”）；`number_of_entries` = **环总字节数 / 32**（data/recycle：`(N+31)>>5`，N 为条目数），**feed ring 为 `/64`**（`(N+31)>>6`） |
| 0x02 | u16 | `interrupt_id` | 中断 ID（stock 传 `irq`/`ring_id`；自写微码可置 0 或映射到 ITR/ISR 位） |
| 0x04 | u16 | `drop_counter` | 丢包计数（初始 0） |
| 0x06 | u16 | `write_idx` | 写指针（entry 索引，范围 `0..(number_of_entries<<5)-1`；data/recycle 初值 0；feed ring 由 `write_idx_init_val`） |
| 0x08 | u32 | `base_addr_low` | DDR 环缓冲物理地址低 32 位（`GET_ADDR_HIGH_LOW`，完整物理地址） |
| 0x0c | u16 | `read_idx` | 读指针（entry 索引，初值 0） |
| 0x0e | u8 | `low_priority_threshold` | 低优先级阈值（初值 0） |
| 0x0f | u8 | `base_addr_high` | DDR 物理地址高 8 位（bit 39:32） |

说明：索引的循环取模为 `(size_of_ring << 5)`（data/recycle）或 `(size_of_ring << 6)`（feed），见 `rdd_cpu_rx.h:135,160,173`；即索引单位是环条目（16B），`number_of_entries<<5` 是向上取整到 32 的条目容量。另 `rdd_cpu_rx.c:51-66` 初始化 `RDD_CPU_RX_INTERRUPT_ID_DDR_ADDR` / `RDD_CPU_RECYCLE_INTERRUPT_ID_DDR_ADDR`（DDR 单元格存 `UBUS_SLV.RNR_INTR_CTRL_ITR` 物理地址 `0x82d2a08c` 的低/高 32 位，用于微码写 ITR 触发中断，`rdd_cpu_rx.c:51-66` + `XRDP_AG.h:16859-16868`）。自写微码不一定要这套中断表，直接由 CPU 轮询 `write_idx`/`read_idx` 也可。

**（b）CPU RX 描述符 `RDD_CPU_RX_DESCRIPTOR_DTS`：16 字节，BE**（`rdd_data_structures_auto.h:2334` 前 struct，字段宏 `CPU_RX_DESCRIPTOR_*`）

| word | bit 域（MSB→LSB） |
|---|---|
| W0 (+0x00) | `cpu_rx_data_ptr0_union`[31:0]：`host_buffer_data_ptr_low`（32b 完整低地址）或 `fpm_idx`[17:0]+reserved[13:0] |
| W1 (+0x04) | `host_buffer_data_ptr_hi`[31:24]（8b）; res[23:17]; `abs`[16]; `plen`[15:2]（14b 字节长）; `is_chksum_verified`[1]; res[0] |
| W2 (+0x08) | `is_src_lan`[31]; `color`[30]; `vport`[29:25]; `cpu_rx_src_union`[24:13]（12b：wan_flow_id / ssid）; `data_offset`[12:6]; `reason`[5:0] |
| W3 (+0x0c) | `is_exception`[31]; `is_rx_offload`[30]; `is_ucast`[29]; `mcast_tx_prio_union`[28:16]（13b）; `cpu_rx_metadata_union`[15:0]（16b） |

**（c）CPU TX 描述符 `RDD_CPU_TX_DESCRIPTOR_DTS`：16 字节，BE**（`rdd_data_structures_auto.h:10600-10767`）

| word | bit 域（MSB→LSB） |
|---|---|
| W0 | `valid`[31]; `first_level_q`[30:22]（9b）; `abs_data1`[21:0]（22b） |
| W1 | `abs_data0`[31:14]（18b）; `packet_length`[13:0]（14b） |
| W2 | `drop`[31]; `flag_1588`[30]; `color`[29]; `do_not_recycle`[28]; res[27]; `lan`[26]; `wan_flow_source_port`[25:18]; `bn1_or_abs2_or_1588`[17:0]（union：ssid/bn1_first/abs2/data_1588） |
| W3 | `agg_pd`[31]; `target_mem_0`[30]; `abs`[29]; `payload_offset_or_abs_1`[28:18]（11b：sop/abs1）; `buffer_number_0_or_abs_0`[17:0]（18b：bn0_first/abs0） |

（`abs=1` 时用 40-bit 绝对 DDR 地址 `abs_data1:abs_data0`；`abs=0` 时用 FPM buffer number。自写 Core0 微码最省事的是让 `abs=1`，直接给 host 物理地址，免去 FPM 分配，然后 `valid=1` 写入 TX ring。）

**（d）线程表/线程号的现状**：stock 6858 RDD **没有单独的“线程表”数据结构**（`rdd_data_structures_auto.h/.c` 里 `grep -i thread` 只命中 `RDD_PERIPHERALS_STS` 的 CURRENT/NEXT_THREAD_NUMBER 状态位，`:13799-13808`）。线程与 task 的绑定由：① context RAM 16 线程 × `0x80`（§2.5）+ `GLOBAL_CTRL`/`RNR_REGS.CFG_CPU_WAKEUP`（`THREAD_NUM` bits[3:0]，`XRDP_AG.h:3398-3401`）；② RNR_REGS 的 `CFG` 寄存器（`GEN_CFG/DDR_CFG/PSRAM_CFG/SCH_CFG`，`XRDP_AG.h:15728-15790`）；③ stock 的 `rnr_cfg[0].task_number`（`IMAGE_0_DS_TM_LAN0_THREAD_NUMBER + bbh_id`，6858 的 bbh 0/4 特殊：`+ (4-bbh_id)`，`data_path_init.c:1016-1028`）+ `tcont_addr`/`ptr_addr`（RX 表 `BBH_TX_QUEUE_ID_TABLE >> 3` 等，`:1010-1013`）共同决定。自写微码时线程号由我们自己定义（host ring 约定：thread 0 = RX、thread 1 = TX 等），只需保证 context index、`CFG_CPU_WAKEUP.THREAD_NUM` 与微码内 `WAIT/唤醒` 逻辑一致。6856 包的 16B host ring 描述符（`rnr_host_bridge.S:165-197`：W0[31:14]=first_bn、W1[15:2]=packet_len、W2[31]=valid、W2[29:25]=src_port、W3[31]=1、W3[25:18]=wan_flow 等）是 6856 自写微码的**自定义格式，不是 stock RDD 格式**，不可与 `RDD_CPU_TX/RX_DESCRIPTOR_DTS` 混用。

---

## 4. fork 推送准备（只读检查，未执行 commit/push/fetch）

### 4.1 现状（`work/m9-build/owrt-crysister`）

- 分支：`master`，跟踪 `origin/master`；HEAD `dead9490` `bcmbca: disable uhttpd-mod-ucode for /cgi-bin/luci to prevent shared-ubus deadlock`，本地与 `upstream/master`、`origin/master` 同一 commit（工作树 `git ls-remote --heads` 只读探测：`origin` 与 `upstream` 的 `refs/heads/master` 均 = `dead9490f1c7af7833d1bf9b59b00f782b52aa60`）。
- 远端：
  - `origin` = `https://github.com/Enthlinn/bcm685xx-immortalwrt`（push 目标）
  - `upstream` = `https://github.com/crysister/bcm685xx-immortalwrt`
- **上游 crysister 没有新提交**（ls-remote 实测 `upstream/master == dead9490`），fork 不落后、无需同步；`vendor/crysister/bcm685xx-immortalwrt` 也是同一 commit。
- 凭据：仓库/全局 git 配置无明文 token；`credential.https://github.com.helper = !'/home/enthlinn/bin/gh-agent' auth git-credential`（来自 `~/.dsh/state/superagent/worker-gitconfig`）。只读验证：`gh-agent auth status` → 账户 `FlowerKnows-coder`，token scopes 含 `repo`；`gh-agent api repos/Enthlinn/bcm685xx-immortalwrt` → `permissions.push = true`（admin/maintain=false）。**非交互 push 就绪**（`ls-remote` 成功，无需输入）。
- 身份：`user.useconfigonly = true` 且未配置 `user.name/user.email`（最近提交作者均为 `crysister <37686966+crysister@users.noreply.github.com>`，作者信息未配置到本环境）→ commit 时必须用 `-c user.name=... -c user.email=...`，否则 `git commit` 会报 “Author identity unknown”。建议用 fork 账户 `FlowerKnows-coder <353465294+FlowerKnows-coder@users.noreply.github.com>`（或 lead 指定）。
- 同步脚本 `vendor/crysister/sync.sh`：对 immortalwrt 仓只做 `fetch upstream/origin + pull --ff-only upstream master`，比较 `upstream/master` 与 `origin/master`，落后时**只打印提示、不自动 push**（脚本不会覆盖本地提交；但它会 `pull --ff-only`，若本地 master 有未推送提交且上游有新提交会报错，需要 merge/rebase；当前两者相等无影响）。

### 4.2 工作树改动（`git status --short --untracked-files=all`）

已跟踪修改（3）：
- `M target/linux/bcmbca/base-files/etc/board.d/02_network`（+4 行 `nokia,bgw320-505` placeholder 映射 `eth0/eth1`；注：注释写 “placeholder until 6858 XRDP port map is verified”，提交前确认是否要用此版）
- `M target/linux/bcmbca/files-6.18/drivers/net/ethernet/broadcom/bcm6856_xrdp/Makefile`（+5 行：`obj-$(CONFIG_BCM6856_XRDP) += bcm6858_xrdp.o` / `bcm6858_xrdp-y := bcm6858_xrdp_main.o`）
- `M target/linux/bcmbca/image/Makefile`（+13 行：`Device/nokia_bgw320_505`，`KERNEL := kernel-bin`，`KERNEL_INITRAMFS := kernel-bin`，`KERNEL_INITRAMFS_SUFFIX := -initramfs-kernel.bin`，非 FIT）

未跟踪（5）：
- `?? target/linux/bcmbca/dts/bcm96858-bgw320-505.dts`（11.5 KB，需提交）
- `?? target/linux/bcmbca/files-6.18/drivers/net/ethernet/broadcom/bcm6856_xrdp/bcm6858_xrdp_main.c`（45.6 KB，需提交）
- `?? target/linux/bcmbca/patches-6.18/301-arm64-don-t-issue-HVC-on-boot.patch`（933 B，Rafał Miłecki 原补丁，需提交）
- `?? configs/bcm6858-bgw320-min.config`（620 B，CFE TFTP 最小 initramfs 配置，需提交；**注意仍含 `CONFIG_PACKAGE_kmod-bcm6856-rnr-offload=y` / `bcm6856-rnr-offload=y`**，提交前确认这是否要保留）
- `?? .config.bcm685xx`（293 KB，完整构建配置副本，**不提交**；`.gitignore` 只忽略 `/.config`、`/.config.old` 等，未忽略 `.config.bcm685xx`，切勿 `git add -A/.`，或先把 `.config.bcm685xx` 写入 `.git/info/exclude`）

`.gitignore` 已忽略：`/build_dir`、`/.config`、`/bin`、`/staging_dir`、`/dl`、`/logs`、`/*.patch`（根目录 **根级** `/*.patch` 才忽略，`target/linux/bcmbca/patches-6.18/*.patch` 不受影响）、`.config.*` 没有忽略。

### 4.3 提交与推送命令序列（精确）

```sh
cd /home/enthlinn/BGW320/work/m9-build/owrt-crysister

# 0) 先把完整构建配置挡在 git 之外（不改仓库 .gitignore，避免污染上游）
grep -qxF '.config.bcm685xx' .git/info/exclude || echo '.config.bcm685xx' >> .git/info/exclude

# 1) 再确认状态与上游是否仍同步（只读）
git status --short --untracked-files=all
git fetch --dry-run upstream 2>/dev/null || true    # 可不做；ls-remote 足够
git ls-remote --heads origin upstream

# 2) 精确 add（不用 add -A / add .）
git add \
  target/linux/bcmbca/base-files/etc/board.d/02_network \
  target/linux/bcmbca/files-6.18/drivers/net/ethernet/broadcom/bcm6856_xrdp/Makefile \
  target/linux/bcmbca/files-6.18/drivers/net/ethernet/broadcom/bcm6856_xrdp/bcm6858_xrdp_main.c \
  target/linux/bcmbca/image/Makefile \
  target/linux/bcmbca/dts/bcm96858-bgw320-505.dts \
  target/linux/bcmbca/patches-6.18/301-arm64-don-t-issue-HVC-on-boot.patch \
  configs/bcm6858-bgw320-min.config

# 3) 检查 staged 清单（应只有以上 7 个文件，无 .config.bcm685xx/build_dir）
git diff --cached --stat
git diff --cached --name-only

# 4) 提交（仓库要求 useconfigonly，必须带 -c 身份；commit 风格 = "bcmbca: <主题>" + 空行 + 详细正文）
git -c user.name='FlowerKnows-coder' \
    -c user.email='353465294+FlowerKnows-coder@users.noreply.github.com' \
    commit -m 'bcmbca: add Nokia BGW320-505 (BCM96858) Stage 1 bring-up support' -m '
Add minimal CFE TFTP initramfs support for Nokia BGW320-505 (BCM96858/6858):
- bcm6858_xrdp: Stage 1 probe/snapshot/LPORT MDIO scanner module (separate
  object, BCM6856 code paths unchanged)
- dts: bcm96858-bgw320-505.dts
- image: nokia_bgw320_505 device (kernel-bin + initramfs, no FIT)
- 02_network: placeholder eth0/eth1 mapping for the board
- patches-6.18/301: arm64 skip HVC in EL2 init (CFE does not set SCR_EL3.HCE)
- configs: minimal BCM6858 BGW320 build config
'

# 5) 推送（非交互；credential helper 用 gh-agent，push 权限已只读确认）
git push origin master
# 如需显式指定身份并验证：git -c credential.helper= -c credential.https://github.com.helper="!/home/enthlinn/bin/gh-agent auth git-credential" push origin master
```

**提交后验证**：
```sh
git log -1 --stat
git ls-remote --heads origin master    # 应看到新 HEAD 与本地一致
git status --short                     # 仅剩 ?? .config.bcm685xx（已被 exclude，不再显示）
```
（`git status` 若仍显示 `.config.bcm685xx`，检查 `.git/info/exclude` 是否写对路径。）

**注意**：不要用 `sh vendor/crysister/sync.sh` 做本次发布（它只 pull 上游，不推 fork）。如后续上游有新提交，先 `git fetch upstream && git log --oneline HEAD..upstream/master` 查看落后范围，再 `git rebase upstream/master` 后 push（当前无落后）。

---

## 5. 给实现的优先级提示（把未知项降到 0 的顺序）

1. 先上板跑 §1.3 的只读检查（`bcm6858_bpcm_read(caps/zone/sr)` 打印）对照 M8 值，确认路径在 Stage2 驱动里可用；再决定是否在 Stage2 入口调用 `bcm6858_xrdp_power_reset()`（若 CFE 已上电且 sr=0，调用是无害幂等的：pwr_on 已为 1 时跳过写，SR clear 读回 `0xffffff00` 后 release 回 `0xffffffff`）。
2. 上板读 Core0–Core15 的 `GLOBAL_CTRL`/`PROFILING_STS`/`PC_STS`：确认 EN 状态与 idle 位，然后只清 Core0 EN（建议同时把 Core1..15 EN 清掉）→ 加载仅含 `boot+WAIT` 的微码 → 置 EN → 读 `PROFILING_STS` 验证 `IDLE_NO_ACTIVE_TASK/CURR_THREAD_NUM`，再叠加 host ring 微码。
3. BBH_TX `0x400/0x450` 先只读回显（stock 期望 `0x00090000`/`0x00080008`）；阶段 2 若只做 CPU↔DDR 环测试，先不写 BBH，避免误配置导致 PON/LAN 异常。
4. 推送时保持单一提交、带准确 commit message；`configs/bcm6858-bgw320-min.config` 若要去掉 6856 rnr-offload 包，先与 lead 确认后再改。

---
