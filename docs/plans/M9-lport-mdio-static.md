# M9 LPORT MDIO 静态调研报告（BCM6858 / BGW320-505）

- 日期：2026-12-28
- 范围：只读静态调研（源码/日志/AG 头文件），未改代码、未构建、未上板。
- 目标：解释 M9c 最小内核（6.18.64）里 LPORT MDIO 不可写、PHY 全 0 的原因，给出 m9d 最小初始化序列与验证点。

---

## 0. 结论摘要

1. **基址错了，不是“block unclocked”**：
   - `0x8013c000` 是 `LPORT_CTRL` 块（`LPORT_CNTRL` +0x0，`LPORT_REVISION` +0x4），不是 MDIO。
   - `0x8013d400` 才是 `LPORT_MDIO` 块（`CMD` +0x0，`CFG` +0x4）。AG 生成的地址表、M8 已调通的 `lport_mdio.c`、stock 4.19 全部指向 `0x8013d400`。
   - Stage1 日志 `CMD=0x00000210 CFG_in=0x00010100` 正好是 `LPORT_CNTRL`（bit9 `P4_MODE` + bit4 `GPORT_SEL_4`）和 `LPORT_REVISION`（`REV=0x100`，保留位 bit16=1）的值；`CFG_rb` 不变是因为写到了只读的 `REVISION`。因此“MDIO 不可写/未开时钟”的结论不成立。

2. **LPORT 时钟/复位已由 CFE 打开，6.18 最小内核不需要重做 BPCM**：
   - CFE 在启动阶段调用了 `pmc_lport_init()`（PMC/BPCM：PowerOnDevice(LPORT)、Z0/Z1/Z2 三组时钟位、DSERDES 复位脉冲），随后 CFE 自己通过 `MDIO!` 读到了 EGPHY（`Port 1: EGPHY:GMII:0x2 - Link Up`）。
   - stock 4.19 在上板时能读到 EGPHY（M8 p153：addr2 `reg0=0x1140 reg1=0x79c9 reg9=0x0e00`），一是因为 CFE 已开好，二是因为 4.19 内核自身还有 `arch_initcall(pmc_lport_init)` / `arch_initcall(pmc_xrdp_init)` 再开一次，且 lport 驱动在 `lport_mdio_bus_init()` 里写 `CFG`、在 serdes 初始化后再 `lport_mdio_cfg_rearm()` 重写 `CFG`。
   - 6.18 最小内核里没有 LPORT/PMC 时钟驱动，但 CFE 留下的 LPORT 电源/时钟/复位状态在进 Linux 时仍有效（CFE 未调用 `pmc_lport_shutdown`，6.18 也没有代码去关它）。下一轮真正缺的是：**正确基址 + 写一次 CFG**；不需要 pinctrl，也不需要改 `LPORT_CNTRL`。

3. **Stage1 已误写 `LPORT_CNTRL`，m9d 应恢复**：
   - Stage1 把 C22 帧字写到 `0x8013c000`，帧字低 16 位中 data=0；scan 里读 `CMD` 得到全 0，说明 `LPORT_CNTRL` 的 `P4_MODE`/`GPORT_SEL_4` 很可能已被清 0（hw_init 时读到的原值是 `0x00000210`，来自 CFE）。
   - m9d 应先把 `0x8013c000` 写回 `0x00000210`（CFE 配置值），之后只使用 `0x8013d400/0x8013d404`。对 `0x8013c004` 的写（`0x120c0`、`0x10101`）命中了只读的 `REVISION`，读回未变，无残留影响。

4. **M8 #124/#125 的最终结论**：
   - M8 驱动默认参数是 `lport_mdio_preload=1`、`bgw_mdio_mode=0`、`bgw_phy_vendor=1`、`lport_mdio_dataoff=-1`；而 `mdio_probe_data_reg()` 只在 `!bgw_phy_vendor` 时才运行，因此**默认路径根本不做隐藏 DATA 寄存器探测，也不使用隐藏 DATA 寄存器**，`dataoff` 保持 -1。
   - 默认工作路径：**读** = 单次写 `CMD`（busy=1，op=CL22 read），从 `CMD[15:0]` 取数据；**写** = 先用 `CMD[15:0]` 预载（busy=0）再 arm（busy=1），以规避 #124 观察到的“busy=1 单次写时 payload 不锁存、发送上一次数据”的问题（例：写 `0x1234`，回读 data=0x5085 = 上一次 PHY ID）。
   - 结论：m9d 的只读扫描沿用 M9 现有“单次 CMD 写”即可（与 CFE、stock 4.19、M8 读路径一致）；写路径保留现有 preload 即可。隐藏 DATA 寄存器是否存在，工作区日志里没有 `BF-REG` 输出，**属未知**，但不需要它。

5. **顺带核对**：
   - `RNR_REGS` 读回 `0xa740a740` 是偏移算错：M9 驱动写的是 `0x228000`（读到 `0x82228000`，RNR_MEM core1 内部），正确偏移是 `0x280000`（`0x82280000`，RNR_REGS core0）。`0xa740a740` 是 RNR_MEM 区的填充值（stock 日志在 `0x82220000+0x800`、`0x82300000+0x123c` 也读到同样值），**不能说明 RNR 未开时钟**；修正偏移后预期 core0 `CFG_GLOBAL_CTRL≈0x01ffe701`（stock baseline）。
   - `ITR=0xc49c67c9`：地址 `0x82d2a08c` 是对的（UBUS_SLV base `0x82d2a000` + 0x8c），AG 定义它是 32 位 RW 的 `INTERRUPT_TEST_REGISTER`，RNR microcode 写的是 `0x200`；`0xc49c67c9` 无法从源码解释，建议只记录、不作为健康判据，列为未知。

---

> **Lead 修正（2026-12-28 10:40，m9d 实测）**：本报告 §5.2 把 `LPORT_CTRL` 偏移写成 `priv->lport + 0x8000` 是笔误（0x8013c000 − 0x80138000 = **0x4000**）。m9d 首次上板按 +0x8000 读 `0x80140000` 触发 level-3 translation fault（lport 仅映射 0x6000）；已改为 `priv->lport + 0x4000` 重新构建。其余结论不变。

## 1. 基址与寄存器语义核对

### 1.1 正确的块地址与字段

| 地址 | 块 | 寄存器（偏移） | 位域 | 证据 |
|---|---|---|---|---|
| `0x8013c000` | `LPORT_CTRL` | `LPORT_CNTRL` (+0x0) | [7:0] `GPORT_SEL_0..7`；bit8 `P0_MODE`；bit9 `P4_MODE`；bit10 `TIMEOUT_RST_DISABLE`；[31:11] `RESERVED0` | `port/drivers/lport/ag/BCM6858_A0LPORT_CTRL_AG.c:1232`；`kernel-4.1.45/kernel-include/shared/opensource/drv/lport/ag/BCM6858_A0_LPORT_AG.h:2549-2604,5864` |
| `0x8013c004` | `LPORT_CTRL` | `LPORT_REVISION` (+0x4) | [15:0] `LPORT_REV`；[31:16] `RESERVED0` | 同上 `:2609-2614,5867` |
| `0x8013d400` | `LPORT_MDIO` | `CMD` (+0x0) | bit29 `START_BUSY`；bit28 `FAIL`（W1C）；[27:26] `OP_CODE`；[25:21] `PHY_PRT_ADDR`；[20:16] `REG_DEV_ADDR`；[15:0] `DATA_ADDR` | `port/drivers/lport/ag/BCM6858_A0LPORT_MDIO_AG.c:374`；`BCM6858_A0_LPORT_AG.h:3944-3974,6056` |
| `0x8013d404` | `LPORT_MDIO` | `CFG` (+0x4) | bit13 `FREE_RUN_CLK_ENABLE`；bit12 `SUPRESS_PREAMBLE`；[11:4] `MDIO_CLK_DIVIDER`；bit0 `MDIO_CLAUSE` | 同上 `:3979-4004,6059` |

- `LPORT_MDIO_ADDRS[] = { 0x8013d400 }`：`port/drivers/lport/ag/BCM6858_A0LPORT_MDIO_AG.c:374`；
- `LPORT_CTRL_ADDRS[] = { 0x8013c000 }`：`port/drivers/lport/ag/BCM6858_A0LPORT_CTRL_AG.c:1232`；
- 旧文档里 `0x8013c000` 的说法来自 SDK 的 `6858_map_part.h:3661-3662`（把 LPORT_CTRL 的地址误抄成 MDIO），M8 已在 `port/drivers/lport/lport_mdio.c:167,227` 实测改为 `0x8013d400`；`docs/plans/M9-stage3-lport-mac-design.md:14,30-41` 已记录过这个冲突。

### 1.2 Stage1 日志逐值解释（`port/owrt-test/logs/board-m9c.log:643-651`）

- `CMD=0x00000210` = `LPORT_CNTRL`：`P4_MODE(bit9)=1`、`GPORT_SEL_4(bit4)=1`。这是 CFE 的 `lport_mux_init()` 留下的端口 4 mux 配置（与 CFE 能 link 上 Port 1 EGPHY 一致）。
- `CFG_in=0x00010100` = `LPORT_REVISION`：`LPORT_REV=0x0100`，bit16 是保留位 1。完全符合 `LPORT_REVISION` 定义，不像“未复位值/别名寄存器”。
- `wrote=0x000120c0` 写到 `0x8013c004`（`REVISION`），`CFG_rb` 仍 `0x00010100`：因为该寄存器只读，与“MDIO CFG 不可写”无关。
- 随后 `bcm6858_mdio_set_c22_locked()` 又对 `0x8013c004` 写 `0x10101`；同样落在只读的 `REVISION` 上。
- 每次 C22 读把帧字 `arg|START_BUSY`（只有 bit16..29 非零）写到 `0x8013c000`（`LPORT_CNTRL`），低 16 位为 0；scan 再读 `0x8013c000` 得 `0x0000`（`board-m9c.log:644-651`），说明 `CNTRL` 低位很可能被整字写清 0（hw_init 时还是 `0x210`）。因此 **扫描的 `reg0..reg9=0x0000` 是读错地址 + 清掉了 CNTRL 的结果**，并不表示 PHY 不存在或 MDIO 没时钟。

### 1.3 与 M8/stock 驱动对照

- M8 驱动（`port/drivers/lport/lport_mdio.c:227`）：
  `#define MDIO_BLK_BASE ((unsigned long)RU_BLK(LPORT_MDIO).addr[0])`（= `0x8013d400`）。
- stock 4.19 补丁驱动同样使用 AG 的 `LPORT_MDIO` 基址（`bgw320-4.19.183-kernel-5a1b77c36/vendor/broadcom/bcmdrivers/opensource/phy/lport/lport_mdio.c`，见下节行号）。
- stock 4.19 补丁驱动 `lport_mdio.c:559-602`（C22 读）与 `:511-553`（C22 写）都是单次 `ag_drv_lport_mdio_control_set()` 写 `CMD`（busy=1），没有预载/隐藏 DATA 寄存器；M8 的 `lport_mdio22_rd()`（`port/drivers/lport/lport_mdio.c:922-969`）与之一致。读路径不依赖预载。
- 6.18 当前 M9 驱动（`work/m9-build/owrt-crysister/target/linux/bcmbca/files-6.18/drivers/net/ethernet/broadcom/bcm6856_xrdp/bcm6858_xrdp_main.c`）：
  - `:48-49` 把 `CMD/CFG` 偏移设为 0/4（相对基址，这本身没错）；
  - `:10-11,21-22` 注释、DTS `work/m9-build/owrt-crysister/target/linux/bcmbca/dts/bcm96858-bgw320-505.dts:309,322` 用了错误基址 `0x8013c000`；
  - `:582-583` `priv->mdio_cmd = priv->lport_mdio + 0; priv->mdio_cfg = priv->lport_mdio + 4;`；
  - C22 读（`:197-219`）单次写 `arg|START_BUSY`，符合 CFE/stock 读协议；C22 写（`:221-249`）已有 busy=0 预载 + busy=1 arm，符合 M8 #124 结论。

---

## 2. 让 LPORT MDIO 可用的完整前提（时钟/复位/配置）

### 2.1 CFE 侧（在进 Linux 前已做过，且本次启动日志证明做过）

- CFE 在 `dev_bcm63xx_eth_impl3.c:608` 调用 `pmc_lport_init()`，`:617` 调用 `pmc_xrdp_init()`（文件：`CFE-0034-source/sdkroot/cfe/cfe/board/bcm63xx_ram/src/dev_bcm63xx_eth_impl3.c`）。
- `pmc_lport_init()` 的精确顺序（`CFE-0034-source/sdkroot/shared/opensource/pmc/impl1/pmc_lport.c:60-163`）：
  1. `PowerOnDevice(PMB_ADDR_UNIPLL)`；`pll_ch_freq_vco_set(PMB_ADDR_UNIPLL, 2, UNIPLL_CHAN23_MDIV=5, 0)`（`:78`）。
  2. `PowerOnDevice(PMB_ADDR_LPORT)`（`:86`）；6858 下 `ubus_register_port(UCB_NODE_ID_SLV_LPORT)`（`:95` 的 `#if CONFIG_BCM96858`）。
  3. 写 LPORT BPCM 寄存器 `Z0_CONTROL(0x20)` = `z0_ubus_dev_clk_en(bit2)=1 | z0_qegphy_clk_en(bit3)=1` = **`0x0000000c`**（`:98-100`）。
  4. 写 `Z1_CONTROL(0x27)` = bits1..6 全 1（clk_250、tsc、tsc_gated、cclk、data_path_cclk、tsclk）= **`0x0000007e`**（`:106-114`）。
  5. 写 `Z2_CONTROL(0x28)` = 同样 bits1..6 = **`0x0000007e`**（`:120-128`）。
  6. `DSERDES0_CTRL(0x23)=6`、`DSERDES1_CTRL(0x25)=6`（`:135,:142`），延时 1ms，再 `=0`（`:151,:158`）——这是 serdes/lane 复位脉冲（先复位再释放）。
  - 偏移定义见 `CFE-0034-source/sdkroot/shared/opensource/include/pmc/pmc_lport.h:48-51`，位域见 `:55-121`。
  - 访问方式：`WriteBPCMRegister(PMB_ADDR_LPORT, off, val)`（PMB 间接总线，`PMB_ADDR_LPORT` 定义在 `CFE-0034-source/sdkroot/shared/opensource/include/pmc/pmc_drv.h:775`；`kernel-4.1.45/kernel-include/shared/opensource/include/pmc/pmc_drv.h:774-775` 为 `PMB_BUS_LPORT=1, 9 | (1 << shift)`）；4.1 树里没有找到 6858 PMB/BPCM 的直接 MMIO 基址。
- 证据 CFE 当时确实成功操作了 LPORT MDIO：`port/owrt-test/logs/board-m9c.log:463`（`XRDP INIT Done`）、`:465`（`MDIO!`）、`:467`（`SERDES!`）、`:509`（`CFE> Port 1: EGPHY:GMII:0x2 - Link Up 1000 Mbps Full duplex`）。
- 未发现 CFE 在正常 TFTP 启动路径调用 `pmc_lport_shutdown()`；6.18 内核也没有关 LPORT 时钟/复位的代码（`work/m9-build/owrt-crysister/target/linux/bcmbca/files-6.18/drivers` 下只有 net 目录，无 clk/reset/pmc 驱动，DTS 里也没有相关节点）。

### 2.2 stock 4.19 / M8 侧（为什么它能直接用）

1. 4.19 内核自己重做 LPORT/X RDP 上电：
   - `bgw320-4.19.183-kernel-5a1b77c36/vendor/broadcom/bcmdrivers/opensource/misc/pmc/impl1/pmc_lport.c:49-159` 有 `pmc_lport_init()`，结尾 `:159 arch_initcall(pmc_lport_init);`；
   - `.../misc/pmc/impl1/pmc_xrdp.c:169 arch_initcall(pmc_xrdp_init);`。
2. lport 驱动初始化 MDIO 并写 CFG：
   - `.../phy/lport/lport_mdio.c:448-477 lport_mdio_bus_init()`：读 CFG 后强制写 `free_run=1, divider=12`（保留 suppress/clause）；
   - `.../phy/lport/lport_drv.c:1047` 调 `lport_mdio_bus_init()`；
   - `.../phy/lport/lport_drv.c:1090-1095`：注释明确说明“port 配成 XFI/HSGMII 后 `lport_serdes_init()` 会复位 LPORT core，MDIO CFG 可能回到默认值，导致 MDC 不翻转、所有 C45 访问 fail=1”，因此 serdes 初始化后再调 `lport_mdio_cfg_rearm()`（定义在 `lport_mdio.c:485-505`，重写 `free_run=1, divider=12`）。
   - 即：**“L PORT core reset 重置 CFG” 的真实来源是 serdes/lane init，不是 PMC 上电序列**；stock 用 `cfg_rearm` 补救。我们 Stage1 不跑 serdes init，且 CFE 的 MDIO 日志说明 CFE 已把状态留在可用态；不过 m9d 仍应主动写一次 CFG（幂等、能自愈），相当于把 `lport_mdio_bus_init()` 的 CFG 写搬过来。
3. M8 上板证据（4.19 内核 + xrdp-m3 模块，走 stock 导出的 `lport_mdio22_rd()`）：
   - `port/owrt-test/logs/board-p116-load.txt:413-415`：port 1 的 `addr2 reg0=0x1140 reg9=0x0e00`；
   - `port/owrt-test/logs/board-p116-load.txt:482`：`addr2 reg1=0x79c9`；
   - 这证明在 BGW320 上 `0x8013d400` 可读、C22 单次 CMD 写协议有效、EGPHY 在 C22 下可访问。
4. 不需要额外 pinctrl/mux：stock/M8 的 `lport_mdio_bus_init()` 只读写 MDIO 块本身；LPORT mux 由 CFE 的 `lport_mux_init()` 配好并保存在 `0x8013c000`（= `0x00000210`），M8 p153 成功时也没有在 Linux 里改写 `LPORT_CNTRL`。

### 2.3 MDIO 配置字 CFG 的编码

- `CFG`（`0x8013d404`）：bit13 `FREE_RUN=1`、[11:4] `DIVIDER=12`、bit12 `SUPRESS_PREAMBLE` 保持、bit0 `CLAUSE` 由 C22 访问置 1。
- `0x8013d404` 的写入值：`(cfg & ~(BIT(13) | GENMASK(11,4))) | BIT(13) | (12 << 4)`，即保留原 suppress/clause，得到 `0x000120c0`（clause=0）或 `0x000120c1`（clause=1）。
- CFE 的 `lport_mdio_bus_init()`（`CFE-0034-source/sdkroot/shared/opensource/drv/lport/lport_mdio.c:166-191`）也是 `divider=12, free_run=1`，所以 CFE 退出时 CFG 预期已经是 `0x120c0/0x120c1`；m9d 读 CFG 应能直接看到这类值（而不是 `0x00010100`）。
- 时钟分频公式（stock 注释）：250MHz / (2 × (divider+1))；divider=12 → 9.6MHz MDC，与 CFE/stock 一致。

---

## 3. M8 #124/#125 隐藏 DATA 寄存器结论（回答关注点 3）

- `port/drivers/lport/lport_mdio.c:140-146`（#124）：BCM6858 的 MDIO `CMD.DATA[15:0]` 只在 `START_BUSY=0` 时锁存；单次写 `CMD`（含 busy=1）会把**上一帧的 data** 发出去，实测写 `0x1234` 回读 `cmd=0x04015085`，data=`0x5085`（旧 PHY ID）。因此加入 `lport_mdio_preload=1`：写时先写 `START_BUSY=0` 的帧（锁存 data/op/addr），再写 `START_BUSY=1` 的帧 arm。
- `:150-156`（#149）：`bgw_mdio_mode=0` 默认用 preload；`=1` 用 vendor 单写模式。此变量只影响写阶段（`mdio_arm_write()`，`:973-1005`）。
- `:157-175`（#125）：`lport_mdio_dataoff=-1` 表示自动探测 `MDIO_BLK_BASE+0x08..0x1c` 是否有可写寄存器（写 `0xa5c35a3c` 回读匹配则作为 DATA 寄存器）。**但 `lport_mdio_bus_init()`（`:759-800`）里 `mdio_probe_data_reg()` 被包在 `if (!bgw_phy_vendor ...)` 内，而默认 `bgw_phy_vendor=1`（#157），所以默认根本不探测**；`dataoff` 保持 -1，`mdio_arm_write()` 走 `lport_mdio_preload && bgw_mdio_mode==0` 分支，仍用 `CMD[15:0]` 预载，不使用隐藏 DATA 寄存器。
- 工作区日志中没有 `BF-REG` 前缀输出（`grep -rn "BF-REG" port/owrt-test/logs` 无结果），因此 `0x08..0x1c` 是否真存在可写 DATA 寄存器**没有实测结论**；#125 的“隐藏 DATA 寄存器”只是假设/备用路径。实际成功路径（M8 p153、stock 4.19、CFE）都不依赖它。
- 对 m9d：只读扫描用 M9 现有 `bcm6858_mdio_c22_read_locked()`（单次 CMD 写，busy=1）即可；C22 写保留现有两段式 preload。**不要**把 `dataoff` 设为非负值。

---

## 4. 顺带核对：RNR_REGS 与 ITR（回答关注点 3）

### 4.1 RNR_REGS 0x82280000 与 `0xa740a740`

- 正确地址：RNR_REGS core0 = `0x82280000`、core1 = `0x82281000`、core2 = `0x82282000`、core3 = `0x82283000`、quad1 core0 = `0x82388000`（`vendor/broadcom-sdk/rdp/drivers/rdp_subsystem/BCM6858/autogen/rnr/XRDP_RNR_REGS_GPL_AG.c:447-452`）。相对 XRDP `0x82000000` 的偏移是 **`0x280000`**（`docs/plans/M9-6856-to-6858-map.md:127,200` 也记为 `0x82280000`）。
- M9 驱动错误：`work/m9-build/owrt-crysister/target/linux/bcmbca/files-6.18/drivers/net/ethernet/broadcom/bcm6856_xrdp/bcm6858_xrdp_main.c:78` `#define XRDP_OFF_RNR_REGS 0x228000`（`0x82000000+0x228000=0x82228000`，落在 RNR_MEM core1 内部，不是 RNR_REGS），所以读到的 `0xa740a740` 是 RNR core1 上电/CFE 留下的填充数据。
- 该填充是 stock 也存在的正常内容：`port/owrt-test/logs/p112-stock-img1-0x800.txt:9-12` 从 `0x82220000+0x800` 读到 `a740a740`；另 `0x82300000+0x123c`（RNR_MEM core4）也有 `a740a740`。因此“RNR_REGS 全是 0xa740a740”**不能**推断 RNR 未开时钟/未复位。
- 对照 stock 真实 RNR_REGS 内容：`port/owrt-test/logs/p112-stock-rnr1-regs.txt` 读 `0x82281000` = `0x01ffe701 0x00000003 ...`；`port/owrt-test/logs/oracle2-baseline.txt:114` 读 `0x82280000` 得 `gctl=0x01ffe701 wake=0 ictl=0 imsk=0 gcfg=0 pcs=0x424 idle=0`。修正偏移后若仍读到 0 才需要查 RNR 时钟/复位。
- RNR/BBH 的时钟/复位由 CFE 的 `pmc_xrdp_init()`（`dev_bcm63xx_eth_impl3.c:617`；`pmc_xrdp.c:169 arch_initcall`）负责；6.18 无对应驱动，但 CFE 日志 `XRDP INIT Done`（`board-m9c.log:463`）和 M9 已能读到 XRDP/BBH 非零寄存器说明 XRDP 主块已上电。本次不展开 RNR 初始化。

### 4.2 ITR `0x82d2a08c = 0xc49c67c9`

- 地址正确：`UBUS_SLV` 基址 `0x82d2a000`（`port/xrdp/gen-src/rdp_subsystem/XRDP_UBUS_SLV_AG.c:958-961`），`ITR` 偏移 `0x8c`（`port/xrdp/gen-src/rdp_subsystem/XRDP_AG.h:16868` → `0x82d2a08c`）。
- AG 语义（`XRDP_UBUS_SLV_AG.c:714-740`，字段 `:200-218`）：`INTERRUPT_TEST_REGISTER`，32 位 RW；软件在 `ITR` 写 bit，对应 ISR 会看到 active 中断，直到软件清 `ITR`。
- 参考值：`port/owrt-test/logs/p100-m3-start.txt:775-780` 中 RNR context 写 `0x82d2a08c = 0x200`（`p114` 的 microcode dump 同样有 `82d2a08c / 00000200` 字样）。
- `0xc49c67c9` 既不是 0（测试寄存器常态），也不是 `0x200`；当前工作区没有 stock 直接读 `0x82d2a08c` 的基线日志，无法判定其来源（可能是 UBUS_SLV 未初始化/未使能时的总线读值，或之前 RNR 固件/CFE 留下的状态）。**结论：未知，不能用它判断 RNR/BBH 健康，m9d 只需记录；若要定位，需要一次 stock 基线读取或对 `0x82d2a000` 区做写-读一致性测试。**

### 4.3 其它日志里 `0xdeadbeef`

- SBPM（`0x82d2c000`）与 `BBH_RX+0x040` 读回 `0xdeadbeef`，是 bootloader 填充值（与 RNR 的 `0xa740a740` 同类），不能据此判定寄存器未映射或未开时钟；与 LPORT MDIO 无关，未展开。

---

## 5. 建议的最小改动（m9d）

> 原则：先做最小可验证改动（DTS 基址 + 恢复 CNTRL + 写 CFG），不动时钟/BPCM 框架；一次把 `LPORT_MDIO` 真实寄存器读出来。

### 5.1 DTS（`work/m9-build/owrt-crysister/target/linux/bcmbca/dts/bcm96858-bgw320-505.dts`）

```dts
/* 第 309 行注释同步改为 0x8013d400；第 322 行： */
-		      <0x0 0x8013c000 0x0 0x10>,
+		      <0x0 0x8013d400 0x0 0x10>,
```

### 5.2 驱动（`work/m9-build/owrt-crysister/target/linux/bcmbca/files-6.18/drivers/net/ethernet/broadcom/bcm6856_xrdp/bcm6858_xrdp_main.c`）

1. 注释 `:10-11,21-22`：`0x8013c000` → `0x8013d400`（`LPORT_MDIO`），并注明 `0x8013c000` 是 `LPORT_CTRL`。
2. 在 `bcm6858_mdio_hw_init()`（`:280-302`）开头恢复 Stage1 误写的 `LPORT_CNTRL`（`priv->lport` 已映射 `0x80138000`，`LPORT_CTRL` 在 `+0x8000`）：
   ```c
   /* 恢复 Stage1 误写到 0x8013c000 前读到的 CFE 配置（P4_MODE=1, GPORT_SEL_4=1） */
   writel(0x00000210, priv->lport + 0x8000);
   ```
   并在日志里 `dev_info(dev, "LPORT_CNTRL=0x%08x (expect 0x00000210)\n", readl(priv->lport + 0x8000));`
3. `mdio_hw_init` 的 CFG 写法保持现有公式（`:289-292`），但前提是 `priv->mdio_cfg` 指向 `0x8013d404`：
   ```c
   cmd = readl(priv->mdio_cmd);   /* 0x8013d400 */
   cfg = readl(priv->mdio_cfg);   /* 0x8013d404 */
   cfg_new = (cfg & ~(MDIO_CFG_FREE_RUN | MDIO_CFG_DIV_MASK)) |
             MDIO_CFG_FREE_RUN | (BCM6858_MDIO_CLK_DIVIDER << 4);
   writel(cfg_new, priv->mdio_cfg);
   cfg_rb = readl(priv->mdio_cfg);
   ```
   建议增加一致性日志：若 `cfg == 0x00010100` 或 `cfg_rb == 0x00010100`，再打印 `base wrong?`；正常预期 `cfg_rb == cfg_new`（`0x000120c0/0x120c1`）。
4. 保留现有 C22 读（单次 CMD 写）和 C22 写（两段 preload）；不要引入 `dataoff`/隐藏 DATA 寄存器逻辑。
5. 修正 `:78`（若本轮同时看 RNR 快照）：
   ```c
   - #define XRDP_OFF_RNR_REGS 0x228000
   + #define XRDP_OFF_RNR_REGS 0x280000
   ```
   `RNR_REGS` 基址即 `0x82280000`；`CNTXT_CORE0` 的 `0x218000` 是对的，不用改。
6. 不要写 `0x8013c000` 的功能字段（除上述一次性恢复 `0x210` 外），不要写 `0x8013c004`。

### 5.3 可直接翻译成 C 的最小初始化序列（Stage1 内）

```c
/* 只执行一次，在 mdio scan 之前：
 * A. 恢复 Stage1 误写的 LPORT_CTRL（0x8013c000），写回 hw_init 时读到的 0x210
 * B. 读 0x8013d400/0x8013d404 并写 CFG（free_run=1, div=12，保留 suppress/clause）
 * C. 读回校验，然后按现有单次 CMD 写做 C22 scan（addr 1..8）
 */
writel(0x00000210, lport_ctrl);          /* 0x8013c000 */
u32 cmd = readl(mdio_cmd);               /* 0x8013d400 */
u32 cfg = readl(mdio_cfg);               /* 0x8013d404 */
u32 ncfg = (cfg & ~0x00002ff0u) | 0x00002000u | (12u << 4); /* 清 FREE_RUN(bit13)+DIV(11:4)，再置 free_run=1,div=12 */
writel(ncfg, mdio_cfg);
u32 rcfg = readl(mdio_cfg);
/* 然后：c22_read(addr, reg): 写 ((2<<26)|(addr<<21)|(reg<<16))|(1u<<29) 到 0x8013d400,
 * 轮询 bit29/bit28，取低 16 位；每次前视需要写 0x8013d404 bit0=1（C22） */
```

（`0x00002ff0` = `BIT(13)|GENMASK(11,4)`：bit13=0x2000 + bits11:4=0x0ff0；代码中以 `MDIO_CFG_FREE_RUN | MDIO_CFG_DIV_MASK` 为准。）

---

## 6. 验证点与判读标准（m9d 上板前先明确，不含猜测）

1. dmesg 应出现 `LPORT_MDIO: CMD=... CFG_in=... wrote=0x000120c0 CFG_rb=... writable`（或 `CFG_rb` 保留 clause=1 时 `0x000120c1`）。
   - `CFG_in` 预期不是 `0x00010100`；若是，说明 DTS/资源映射未生效或仍指向 `0x8013c000`。
   - `CFG_rb` 应等于写入值（若 CFG 只读或块未开，则说明前提 2 中的 BPCM/时钟需要在 kernel 侧重做）。
2. `LPORT_CNTRL` 读回 `0x00000210`；之后 scan 结束再读仍为 `0x00000210`（确认没有误写）。
3. C22 scan：期望正常读到 PHY，至少 `addr2`（EGPHY）符合 M8 p153 基线：`reg0=0x1140`、`reg1=0x79c9`、`reg9=0x0e00`（`port/owrt-test/logs/board-p116-load.txt:413-415,482`）；`reg2/reg3` 应为合理 PHY ID 对（非 0x0000/0xffff）。
   - 若 `reg` 全 0 或 `fail=1`：先确认 `cmd` 的 bit29 是否清 0、`fail` 是否 W1C 成功；若 `fail` 一直为 1，参考 `port/drivers/lport/lport_mdio.c` #113 的 W1C 处理（M9 现有 `bcm6858_mdio_fail_clear_locked()` 已按此写：保留 phy/reg/data，`op=0,busy=0,fail=1`）。
4. 若 CFG 读/写仍失败（极小概率）：才需要进入兜底路线——在 kernel 里重做 CFE `pmc_lport_init()` 的 BPCM 写序列（顺序/值见 §2.1），但当前 6.18 没有 PMB/BPCM 直接物理地址，需要先确认 PMB 映射方案；这不是 m9d 的首选路径。
5. RNR_REGS 修正偏移后：`0x82280000` 至少不再全为 `0xa740a740`；stock 基线显示 `CFG_GLOBAL_CTRL` 约 `0x01ffe701`（`oracle2-baseline.txt:114`），可用作 sanity check。
6. ITR 只记录 `0x82d2a08c`，不设通过条件。

---

## 7. 未解未知清单

1. **ITR `0x82d2a08c = 0xc49c67c9` 的来源/预期值**：AG 只给出 32 位 RW 定义；RNR context 会写 `0x200`；没有 stock 直接读该寄存器的基线，无法判断 `0xc49c67c9` 是正常残留还是 UBUS_SLV 未初始化；不作健康判据。
2. **6.18 进入时 `0x8013d400` 的实际值尚未实测**：本次只是从 CFE 日志与源码推断 LPORT 时钟/复位仍开；需要 m9d 第一次读 `CMD/CFG` 最终确认。若 CFG 不可写，则需在 6.18 里补做 BPCM 上电序列（见未知 3）。
3. **6858 的 PMB/BPCM 物理基址与 6.18 访问方式未找到**：4.1 树只找到 `WriteBPCMRegister(PMB_ADDR_LPORT, ...)` 的 PMB 间接访问接口与 `PMB_ADDR_LPORT` 宏，未找到可直接 `ioremap` 的 BPCM 地址；6.18 无 pmc 驱动。m9d 不需要它（除未知 2 被证实）。
4. **M8 #125 隐藏 DATA 寄存器探测结果未留档**：工作区没有 `BF-REG` 日志；默认 `bgw_phy_vendor=1` 跳过探测。即便存在，读路径也不需要。
5. **M8 #124 的“data 只在 busy=0 锁存”在 6858 的确切硬件机制/是否只影响写**：从注释看只影响写 payload；读路径与 CFE/stock 实测一致可用。写路径保留两段式 preload 即可。
6. **RNR_MEM / SBPM / BBH_RX 某些偏移的 `0xa740a740`/`0xdeadbeef` 具体来源**：可能为 bootloader/上电默认填充；不影响 LPORT MDIO，未展开。
7. **`LPORT_CNTRL` 被写 0 后的确切读回行为**：日志只显示 scan 读 `0x8013c000` 为 0；无论如何 m9d 应先写回 `0x210` 恢复 CFE mux 配置。

---

## 8. 关键证据索引（file:line）

- `port/drivers/lport/ag/BCM6858_A0LPORT_MDIO_AG.c:374` — `LPORT_MDIO_ADDRS[] = {0x8013d400}`。
- `port/drivers/lport/ag/BCM6858_A0LPORT_CTRL_AG.c:1232` — `LPORT_CTRL_ADDRS[] = {0x8013c000}`。
- `kernel-4.1.45/kernel-include/shared/opensource/drv/lport/ag/BCM6858_A0_LPORT_AG.h:5864,5867,6056,6059` — `CNTRL/REVISION/CMD/CFG` 偏移；`:2549-2614,3944-4004` — 字段掩码。
- `port/owrt-test/logs/board-m9c.log:463-467,509` — CFE 中 XRDP INIT / MDIO! / SERDES! / Port 1 EGPHY Link Up。
- `port/owrt-test/logs/board-m9c.log:643-651` — Stage1 的 `CMD=0x00000210 CFG_in=0x00010100` 与全 0 scan。
- `CFE-0034-source/sdkroot/cfe/cfe/board/bcm63xx_ram/src/dev_bcm63xx_eth_impl3.c:608,617` — CFE 调 `pmc_lport_init()` / `pmc_xrdp_init()`。
- `CFE-0034-source/sdkroot/shared/opensource/pmc/impl1/pmc_lport.c:60-163` — CFE LPORT 上电/BPCM 时钟/DSERDES 复位序列（Z0=0x0c, Z1=0x7e, Z2=0x7e, DSERDES=6→0）。
- `CFE-0034-source/sdkroot/shared/opensource/include/pmc/pmc_lport.h:48-51,55-121` — BPCM 偏移与位域。
- `CFE-0034-source/sdkroot/shared/opensource/drv/lport/lport_mdio.c:166-191,196-290` — CFE MDIO `divider=12/free_run=1`、C22 写/读单次 CMD 写、轮询。
- `bgw320-4.19.183-kernel-5a1b77c36/vendor/broadcom/bcmdrivers/opensource/misc/pmc/impl1/pmc_lport.c:159` — `arch_initcall(pmc_lport_init)`。
- `bgw320-4.19.183-kernel-5a1b77c36/vendor/broadcom/bcmdrivers/opensource/misc/pmc/impl1/pmc_xrdp.c:169` — `arch_initcall(pmc_xrdp_init)`。
- `bgw320-4.19.183-kernel-5a1b77c36/vendor/broadcom/bcmdrivers/opensource/phy/lport/lport_mdio.c:404,408,448-477,485-505,511-602` — C22 读写协议、bus_init、cfg_rearm。
- `bgw320-4.19.183-kernel-5a1b77c36/vendor/broadcom/bcmdrivers/opensource/phy/lport/lport_drv.c:1047,1090-1095` — bus_init 与 serdes reset 后的 cfg_rearm。
- `port/drivers/lport/lport_mdio.c:140-175,227,759-800,807-840,922-1005` — M8 #124/#125/#149/#157、默认 preload 路径、单写读/预载写、CFG rearm。
- `port/owrt-test/logs/board-p116-load.txt:413-415,482` — M8 p153：EGPHY addr2 `reg0=0x1140 reg1=0x79c9 reg9=0x0e00`。
- `port/owrt-test/logs/p112-stock-img1-0x800.txt:9-12`、`p112-stock-rnr1-regs.txt`、`oracle2-baseline.txt:114` — stock 下 `a740a740` 是 RNR_MEM 填充；正确的 RNR_REGS 值。
- `vendor/broadcom-sdk/rdp/drivers/rdp_subsystem/BCM6858/autogen/rnr/XRDP_RNR_REGS_GPL_AG.c:447-452` — RNR_REGS 地址表（`0x82280000` 起）。
- `port/xrdp/gen-src/rdp_subsystem/XRDP_UBUS_SLV_AG.c:200-218,714-740,958-961`、`XRDP_AG.h:16868` — UBUS_SLV base `0x82d2a000`、ITR 偏移 `0x8c` 及字段语义。
- `work/m9-build/owrt-crysister/target/linux/bcmbca/files-6.18/drivers/net/ethernet/broadcom/bcm6856_xrdp/bcm6858_xrdp_main.c:10-22,48-49,78,197-249,280-302,582-583` — 当前 M9 驱动需改点。
- `work/m9-build/owrt-crysister/target/linux/bcmbca/dts/bcm96858-bgw320-505.dts:309,322` — 当前错误的 `lport-mdio` 基址。
