# M8 WAN/PON/SFP 只读基线（WAN0）

- 日期：2026-12-30
- 范围：BGW320-505（BCM96858/6858）ImmortalWrt 6.18 主线移植路线下 WAN/PON/SFP 的**既有事实归档与阻塞登记**；不承诺、不推进 PON/SFP 数据面。
- 方法：只读已有文档、日志、源码与构建产物；**未上板、未接串口/HA/TFTP/手机、未构建、未改代码/配置**（仅新增本文件并更新 `M8-WRAPUP.md` 的 WAN 一行）。
- 口径标签：`[实读]` 本次直接读到源码/日志/文档；`[已确认]` 已有板测结论；`[推断]` 由源码或日志推导但未上板验证；`[待上板]` 需后续板端采集；`[待硬件]` 需用户/硬件确认。
- 关联：`docs/plans/M8-wan-wifi.md` §3（M8 定位与前置依赖）、`SOURCE-PREP.md` §8.14–§8.16、`docs/plans/M8-netdev-phy.md` §3/§4/§7、`docs/plans/M8-WRAPUP.md`、`docs/plans/M8-e4-image.md`、`docs/plans/M8-coex-e4.md`。

> **2026-12-30 更正注（用户实测，只加注、不改下文历史结论）**：用户把 Windows 侧 USB 2.5GbE 网卡（if14，MAC `00-e0-4c-68-0d-d4`）接在板子 **WAN RJ45 口**，实测该口 = **LPORT port0 / EGPHY MDIO addr 1 / 1Gbps**；在 M8 `xrdp_m3` 线（p188a/p188d2）上该口帧以 `flow 295 → vport 1(LAN0)` 入 CPU（`port/xrdp/xrdp_m3_probe_main.c:2545-2556`；`port/owrt-test/logs/p188a-insmod-console.txt:310,435,525-595`、`p188d2-insmod-console.txt:524-580`），且 `lport_ports=0xf` 下 port0 的 GPHY mux/MAC init 均成功。因此：**§2.1 表中"板载 WAN 口位置/丝印（顶部 PON/SFP 光口）"只指顶部光学口（PON/SFP）；RJ45 WAN 口另计，已实测为 LPORT port0**。§1/§3 中"WAN 数据面为零"的结论仅针对顶部 PON/SFP 光口，不适用于 RJ45 port0；RJ45 port0 的接入设计见 `docs/plans/M8-wan-port0-design.md`（注意 p187 生产配置 `lport_ports=0x12`/`nd_lport_mask=0x12` **不含 bit0**，需 `0x13` 才给 port0 上电并注册 `m3lan0`）。

## 1. 结论摘要

1. **M8 定位维持不变**：WAN/PON/SFP 只做只读基线归档与阻塞登记，**不把 PON/SFP 数据面作为 M8 交付**（`M8-wan-wifi.md:92-96`、`M8-PLAN.md:28,117`）。本文件即为该交付（`M8-PLAN.md:117` 原拟写 `port/xrdp/analysis/m8-wan-baseline.md`，实际统一落在 `docs/plans/M8-wan-baseline.md`）。
2. **SerDes 上电层已实装且历史上多次验证**：`port/support/bcm_wan_serdes.c` 编入 `bcm_support_probe.ko`，GPON 初始化序列（`RdpaWanType=GPON`/`WanRate=0101` → WAN_TOP 0x80144000 → PON TXEN GPIO59 out=1 → `PLL0_LOCK=1` → `RX_DSC_LOCK=0x1` → `DSC_STATE=9` → `GPON SerDes ready`）在 **40 份日志**中完整出现，最近可引用的主线镜像为 **p65**（`board-p65.log:960-967`）。`[实读]`
3. **但这条路径只在加载 `rdpa_core_probe` + `bcm_enet_probe` 的 enet/rdpa 栈镜像里走通**（p42–p65 等）。xrdp 线镜像（p140/p171/p180）不自动加载 `bcm_enet_probe`/`rdpa_core_probe`，其日志中**没有** `bcm_wan_serdes`/`RdpaWanType` 任何行；p180d 里的 `SERDES!` 是 CFE 的 `MAC and PHY Init` 打印，不是内核 `bcm_wan_serdes`。`[实读]`（`board-p180d.log:398,467`）
4. **WAN 数据面为零**：无 BBH_PON(8) 配置、无 GPON/PON MAC 驱动、无 OMCI/veip、无 WAN lport/flow/PHY；`rdpa_init_system_fiber()`/`data_path_init_fiber()` 未被 xrdp probe 调用，enet 路径是否建了 WAN port 并触发它亦未证实（`host-init-diff.md:50`；`rdpa_port.c:578`→`rdpa_system_ex.c:320-336`）。`[实读]`/`[待上板]`
5. **6858 无 PON MAC 证据**，vendor 5.02.04patch2xpon 树只有 proprietary GPON 源码，未编成内核模块；crysister 的 `bcm6856-pon` 绑定 6856 WAN_TOP/BBH/GPON（`0x82db2000` 等），不可移植到 6858（`M8-WRAPUP.md:43`、`M8-crysister-ecosystem.md:11,45`、`M9-6856-to-6858-map.md:126,169,310`、`M8-wan-wifi.md:79`）。`[实读]`
6. **SFP 无实现、无 DTS、无驱动、无日志**：当前 WAN SerDes 面向**板载 GPON BOSA / Eagle ONU10G**，不是 SFP cage 驱动；板参保留 GPIO57-60 SIGDET/MODDEF 与 I2C2（GPIO23/24）通用项，BGW320-505 表只显式给出光模块存在 GPIO32、WAN 信号检测 GPIO49、PON TXEN GPIO59、`GponOpticsType=LEGACY`（`boardparms.c:1586-1601,1634-1637`）。**BGW320-505 实际光口形态（板载 BOSA 还是 SFP cage）需硬件/用户确认**（`M8-PLAN.md:191`、`M8-wan-wifi.md:89`）。`[待硬件]`
7. **BPCM/WAN 上电其实已在所有加载 `bcm_support_probe` 的镜像里做过**：`bcm_gbpm_init()` 先调 `bcm_pmc_xrdp_init()` 与 `bcm_pmc_wan_init()`（PMB 0x10b、7 zones、写 `WAN_TOP_BPCM_SRESET_REG=0` 释放 WAN/EPON/GPON/NGPON 复位）；日志静默因是 `pr_debug`（`bcm_gbpm.c:415-422`、`bcm_pmc.c:291-355`）。所以 WAN 侧的前置缺的**不是 BPCM**，而是 SerDes 自动触发点（仅 enet/auto_init 或 selftest）以及其上的全部数据面。`[实读]`/`[推断]`
8. **短期务实的 WAN 可用路线**（M9+ 决策项）：在 LAN1/2/3 多口与 2.5G 之后，如果用户要上网，最低成本是**外接 ONT/上游路由器经 LAN 口作为 WAN 上行**（不碰 PON 数据面）；板载 PON 数据面是独立大项目，是否投入取决于 M9 静态可行性 Go/No-Go 与硬件确认。`[建议]`

## 2. 硬件与 SerDes 事实

### 2.1 平台与 WAN 硬件目标

| 项 | 事实 | 证据 |
|---|---|---|
| SoC/主板 | BCM96858/6858，BGW320-505（Nokia），1 GiB RAM | `700-arm64-dts-bcmbca-add-bgw320-505.patch:13,136`；`board-p65.log` |
| 板参 board id | `"BGW320-505"`，`BpSetBoardId("BGW320-505")` 在 `bcm_gbpm_init()` 里绑定 | `boardparms.c:1580`；`bcm_gbpm.c:430` |
| WAN 光学形态 | 主线自写 SerDes 面向板载 **GPON Eagle ONU10G**（2.5G/1.25G、50 MHz LCREF、ONE_PLL，non-PMD legacy optics）；其它光纤模式返回 `-EOPNOTSUPP` | `bcm_wan_serdes.c:1-38` |
| CFE 标记 | 原厂 CFE 版本串 `Base: 5.2_04patch2xpon`；CFE `MAC and PHY Init` 打印 `SERDES!` | `board-p180d.log:398,467` |
| 板载 WAN 口位置/丝印 | 文档口径：WAN 口在顶部（PON/SFP 光口），SFP 座是 PON 光口、无独立 netdev | `M9-WRAPUP.md:41,87`；`M8-netdev-phy.md:13,158` |
| 6858 PON MAC | 无上游/无主线 PON MAC 证据；vendor tree 有 `rdp/projects/PON_6858` 与 proprietary GPON 但未编译为内核模块 | `M8-wan-wifi.md:79`；`M8-crysister-ecosystem.md:11`；`M9-6856-to-6858-map.md:126` |

### 2.2 `bcm_wan_serdes.c`（已实装，约 1000 行）

| 项 | 事实 | 位置 |
|---|---|---|
| 编入模块 | `bcm_support_probe.ko`（`bcm_support_probe-y += bcm_wan_serdes.o`），导出 `wan_serdes_config/type_get/prbs_gen/prbs_status/register_pmd_prbs_callback/auto_init` | `port/support/Makefile:2-4`；`port/support/bcm_support_probe.mod.c:85-86` |
| WAN_TOP 物理基址 | `WAN_PHYS_BASE 0x80144000`，`WAN_SIZE 0x1000` | `bcm_wan_serdes.c:41-42` |
| 块内偏移 | GPON 0x04；RESCAL 0x34；MISC 0x40；WAN_SERDES 0x50（PLL_CTL 0x00）；PMI 0x5c（LP0..LP3）；TOD 0x6c；TOP_OSR 0xb0 | `bcm_wan_serdes.c:44-66` |
| PMI lane | `WAN_PMI_LANE_PLL0 0x0800`、`LANE_PLL1 0x0900`、`LANE_PMD 0x0800`；`pmi_timeout_us` 默认 500（5..5000） | `bcm_wan_serdes.c:69-77,146-148` |
| Eagle 寄存器 | `0xd07c`(TX_LBE4)、`0xd0d1`(PRBS_CHK)、`0xd0d9`(PRBS_CHK_LOCK)、`0xd0da/db`(ERR MSB/LSB)、`0xd0e1`(PRBS_GEN)；PRBS7/15/23/31 | `bcm_wan_serdes.c:121-141` |
| 模块参数 | `auto_init=1`（sysfs，0 禁用）、`pmi_timeout_us`、`selftest`（0644，`module_param_cb`：`config/auto/status/off/prbs7|15|23|31`） | `bcm_wan_serdes.c:146-153,952-1010` |
| PON TXEN | `wan_gpon_txen_gpio_init()`：`BpGetPonTxEnGpio()`→GPIO59，active-high 输出 1；启动打印 `PON TXEN GPIO59 out=1 (bp 0x3b)` | `bcm_wan_serdes.c:430-470`；`board-p65.log:962` |
| GPON 配置 | `wan_gpon_wan_init()` + PMI PLL/links/sigdet 表 + clk90/clkp1 offset；实际写集在 `wan_serdes_config()` | `bcm_wan_serdes.c:286-413,456-650` |
| auto_init 门控 | `wan_serdes_auto_init_once()` 读 scratchpad `RdpaWanType/WanRate`；仅 `GPON` 执行 `wan_serdes_config(SERDES_WAN_TYPE_GPON)`；GBE/AE/EPON/XGPON/NGPON2/XGS/AUTO 打印 skipped 返回 0；幂等（`auto init already completed`） | `bcm_wan_serdes.c:685-785` |
| 调用点 | `port/enet/enet.c:1769` 声明、`:1789` 在 `bcm_enet_init()` 内调用（顺序：`rdpa_core_ready → rdpa_init_system → wan_serdes_auto_init → mac_drivers_init → phy_drivers_init → bgw_lport_phy_probe → sw_init → enetxapi_queues_init → enetxapi_post_config`） | `port/enet/enet.c:1769,1789`；`port/enet/UNIMAC-FEASIBILITY.md:105` |
| 其它调用者 | 仅 `port/rdpa-core/rdpa/misc_shell.c:643`（bdmf shell 命令）另调 `wan_serdes_config()`。**纠偏**：`SOURCE-PREP.md` §8.14 旧文“`rdpa_init_system_fiber()` 是唯一 `wan_serdes_config()` 调用者”已不准确——当前 clean-room 实现后是 auto_init 与 misc_shell，`rdpa_system_ex.c:331` 调的是 `system_data_path_init_fiber()`（下游调 `data_path_init_fiber()`，不是 `wan_serdes_config()`） | `misc_shell.c:643`；`rdpa_system_ex.c:320-336`；`rdpa_system_hw_cfg.c:343-357` |
| 仍存在但未走到的 GPL 路径 | `system_post_init_wan()`（`rdpa_system_ex.c:320`）→ `system_data_path_init_fiber()`（`rdpa_system_hw_cfg.c:343`）→ `data_path_init_fiber(MAC_TYPE_GPON)`（`data_path_init.c:2347`，含 PON BBH/group1/QM wantype/PON US TM/mac_type 配置）；唯一调用点是 `rdpa_port.c:578`（端口 wan_type 配置时）。xrdp probe 无此调用（`host-init-diff.md:50`）；enet 路径 p65 是否创建 WAN port 触发它未证实 | `rdpa_port.c:578`；`host-init-diff.md:50` |

### 2.3 WAN BPCM 上电/复位（已实装，日志静默）

- `bcm_pmc.c:52-63`：WAN BPCM 设备 `WAN_PMB_ADDR = 11 | (1<<8) = 0x10b`，7 个 power zone；`WAN_TOP_BPCM_SRESET_REG` 写 0 释放 WAN/EPON/GPON/NGPON 全部复位。
- `bcm_pmc_wan_init()`（`bcm_pmc.c:297-355`）：读 capabilities、逐 zone 上电（`PWR_UP_REQ/DPG/MEM_PWR/...`）、写 `BPCM_REG_SR_CONTROL=0`；失败只 `pr_warn` 并继续；成功仅 `pr_debug`（默认 loglevel 下看不到）。
- 调用点：`bcm_gbpm_init()`（`bcm_gbpm.c:415-422`）在绑定 board id 前调 `bcm_pmc_xrdp_init()` + `bcm_pmc_wan_init()`。因为 `bcm_support_probe.ko` 在所有镜像中加载（p65、p140/p171/p180 均依赖它），所以**BPCM/复位这一前置在 p140/p180 也已执行**，只是 WAN_TOP/BBH 无人访问、无日志可证（`[推断]`，需后续一次 `loglevel=8` 或读 BPCM 寄存器确认）。`[待上板]`
- 结论：WAN_TOP/BHH_PON 访问前的“上电与复位释放”已在 `bcm_support_probe` 侧完成；缺的是 SerDes 触发与上层数据面，不是 PMC。

### 2.4 GPIO、光模块检测与 SFP 板参（`port/support/boardparms.c`）

BGW320-505 板表（`boardparms.c:1580-1638`，自原厂 CFE/NVRAM 恢复）`[实读]`：

| 参数 | 值 | 行 |
|---|---|---|
| `bp_cpBoardId` | `"BGW320-505"` | `:1580` |
| `bp_usGpioI2c2Scl/Sda` | GPIO23 / GPIO24 | `:1586-1587` |
| `bp_usGpioWanSignalDetected` | GPIO49（AH） | `:1588` |
| `bp_usGpioPonTxEn` | GPIO59（AH；注释 `XREF uses GPIO50`；p42/p65 实测 bp 0x3b=59） | `:1589` |
| `bp_usExtIntrOpticalModulePresence` | EXT_INTR_3，BOTH_EDGE | `:1590` |
| `bp_usGpio_Intr` | GPIO32（AL，注释 `-> optical module present`） | `:1591` |
| reset/WPS 按键 | GPIO54 / GPIO27 / GPIO53 | `:1594-1601` |
| `bp_usGponOpticsType` | `BP_GPON_OPTICS_TYPE_LEGACY`；注释 #160：为让 `BpGetGponOpticsType()` 成功、SFP/opticaldet 与 PMD/laser 路径可达；非 PMD，opticaldet 走 I2C EEPROM | `:1634-1637` |
| `bp_ulOpticalWan` | **BGW320 表未显式出现**（通用板表有 `BP_OPTICAL_WAN_GPON`，如 `:226,310,318` 等），需逐行核对或读 NVRAM 确认 | `:226,310,318` 等 |
| SFP 通用项 | 通用板表有 `bp_usSFPSerdesSIGDET0..3=GPIO57..60`、`MODDEF0..3=GPIO24..27`、`bp_usGpio10GTxDis=GPIO52`；BGW320 表未显式列出（GPIO24 同时是 I2C2 SDA，若套用会冲突，说明 BGW320 不走通用 SFP 项） | `boardparms.c:1550-1557`（通用表）；`M8-netdev-phy.md:158` |
| 0x80144000 以外 WAN 依赖 | 无 DTS 节点；全部依赖 `bcm_wan_serdes.c` 硬编码 `0x80144000` ioremap + boardparms GPIO | `bcm_wan_serdes.c:41,163`；DTS 见 §4 |

光模块检测：文档口径称 BGW320-505 为“板载 GPON BOSA/光口”且 SFP 槽位驱动未见；但 BGW320 表实际带光模块存在中断 GPIO32、I2C2 与 LEGACY optics 注释，**物理上到底是板载 BOSA 还是 SFP cage、是否共用同一 I2C2 EEPROM，需硬件/用户确认**（`[待硬件]`）。`M8-netdev-phy.md:158,167` 与 `M8-PLAN.md:191` 亦列为待确认。

### 2.5 板态/镜像与 WAN 的关系（2026-12-30 时点）

| 镜像/产物 | 基础 | 是否加载 enet/rdpa 栈 | WAN SerDes 自动初始化 | 证据 |
|---|---|---|---|---|
| p42–p65 等 enet 线（如 `k618p65.elf` 等） | 主线 6.18 + rdpa_core_probe + bcm_enet_probe + WiFi | 是 | **是**（40 份日志见 §3） | `board-p65.log:778,918,922,960-967` |
| p140/p141（xrdp 探针线） | 主线 6.18 + bcm_lport_phys + xrdp_m3_probe | 否（`p140_run.py` 只预加载 `bcm_lport_phys`） | 否（日志无行） | `board-p140.log`；`p140-*.txt` |
| p171（netdev 线） | 同上 + xrdp netdev；base 无 `rdpa_gpl_probe` | 否 | 否 | `M8-e4-image.md:36-38` |
| p180/p180d（E4 共存） | p171 base，删 `rdpa_core_probe.ko`、加 `dhd.ko`+`gbpmdiag.ko` | 否 | 否（日志无行） | `M8-e4-image.md:31-38,64`；`M8-coex-e4.md`；`board-p180d.log` |
| `k618p171.elf` 等盘上仍保留 `rdpa_core_probe.ko`/`bcm_enet_probe.ko` 但不自动加载（依赖缺失） | — | 否 | 否 | `M8-e4-image.md:36-38` |

> 结论：**当前可运行的 xrdp 线镜像没有 WAN SerDes 实证，只有历史 enet 线镜像有**。若 M9 需要“当前镜像上确认 auto_init”，要么补一个加载 enet/rdpa 栈的镜像（非只读、不在 M8 范围），要么在 xrdp probe 里显式调用 `wan_serdes_auto_init()`（代码改动，属 M9+ 候选）。M8 范围只归档现状，**不为此新增一次上板**。

## 3. 已有日志证据表

### 3.1 `bcm_wan_serdes` auto init 全序列（GPON SerDes ready）

所有命中日志中，**40 份**包含完整 `GPON SerDes ready` 8 行序列；`grep -l 'wan_serdes|PLL0_LOCK'` 共 57 份（其余为 build 日志、selftest、或早期仅 scratchpad/裁切日志）。

| 日志 | 行号 | 关键行内容（本次实读） | 说明 |
|---|---|---|---|
| `port/owrt-test/logs/board-p65.log` | 917；923-924；960-967 | `bcm_gbpm: 32768 buffers x 2368 bytes (1214 chunks)`；`RDPA_MW: scratchpad get_or_init: WanRate - 0101`、`RdpaWanType - GPON`；`auto init: scratchpad RdpaWanType=GPON WanRate=0101`；`mapped WAN_TOP phys 0x80144000 size 0x1000`；`PON TXEN GPIO59 out=1 (bp 0x3b)`；`PLL0_LOCK=1 (0xd128=0x108)`；`RX_DSC_LOCK=0x1`；`DSC_STATE=9 (0xd01e=0x4800)`；`GPON SerDes configured (optics type 0)`；`auto init: GPON SerDes ready`（19.421–19.465s） | 最近主线 WiFi 镜像；kmodloader 在 `:778` 起加载，`:918` `rdpa_core_probe`、`:922` `bcm_enet_probe`，`:960` 前 CPU ring 16/17/18 建好 |
| `port/owrt-test/logs/board-p42.log` | 818；824-825；861-868 | 同上 8 行（14.537–14.580s）；`bcm_gbpm: 16963 buffers x 2368 bytes` | GBPM 当时 `GBPM_MEM_PERCENT=5`；后改 10 得 32768 |
| `board-p65b.log` / `board-p65ctrl.log` / `board-p65perf.log` | 960-967 / 959-966 / 960-967 | 同 p65 序列 | WiFi 生产/对照/性能镜像均自动走通 |
| `board-p44/p46/p49/p51/p54/p56/p57/p58/p61c/p62dbg2.log`、`p57-raw-boot-tail.txt:427-434` | 各 `:9xx-9xx` | 同序列 | enet 线各 TAG 均复现 |
| `board-p89-stock.log:959-966`、`board-p93stock2.log:959-966`、`board-p112stock2.log:958-965`、`board-oracle-peek2.log:442-449` | 同上 | 同序列 | stock/对照镜像 |
| 早期日志（如 `board-p26-full.log`、`board-p57.log:928`、`board-p65.log:924` 之前） | 仅 scratchpad `RdpaWanType - GPON` | 无 `auto init` | 证明 scratchpad 自更早 boot 起一直是 GPON |
| `board-p39-selftest.txt`、`board-p40-selftest.txt` | 7-13 | `selftest config rc=0 type=1`；p40 另见 `prbs7` 后 `valid=0 errors=1246266355`（无光纤/环回，属预期） | selftest 只写 SerDes/PRBS，不证明数据面 |
| `board-p42-selftest.txt` | — | `echo auto`→`auto init already completed`；`selftest auto rc=0 type=1`；`auto_init` 读回 1 | 幂等性验证 |

### 3.2 明确缺失项（归档日志未见，需后续一次只读冷启/采集）

| 项 | 现状 | 判定 |
|---|---|---|
| xrdp 线镜像（p140/p141/p171/p180/p180d）内核 dmesg 中的 `bcm_wan_serdes`/`PLL0_LOCK`/`DSC_STATE`/`RdpaWanType` | **0 命中**（`grep` 全 `*p140*`、`*p180*`、`board-p140.log`、`board-p180d.log` 均为 0） | 预期：这些镜像不加载 enet 栈（`M8-e4-image.md:36-38`）。若要在当前主线镜像确认 auto_init，需 M9 决议后单独做（非只读能力范围）或由 probe 显式调用 |
| `board-p180d.log` 的 `SERDES!` | `:467` 位于 CFE `MAC and PHY Init`（`:463-470`：`MDIO! MSBUS! SERDES! XLMAC! QEGPHY! RGMII!`）；`:398` `Base: 5.2_04patch2xpon` | **不是**内核 `bcm_wan_serdes`，不可当 auto_init 证据 |
| `p140-boot-console.txt` | 仅 CFE `ldt`/bootwait 采集（796 B 级），无内核启动 dmesg | 不能用于判断 |
| `p140-dmesg.txt` / `board-p140.log` | 自 447s 起截断，启动段不在其中 | 不能用于判断 |
| 光模块 EEPROM/状态（GPIO32/49、I2C2 0x50 等） | 归档日志无任何 `GponOpticsType`/光模块检测结果（仅 `bcm_wan_serdes` 行内 `optics type 0` 来自板参，不是 I2C 读回） | **归档日志未见，需 M9 一次只读采集**（若用户同意上板） |
| WAN BPCM `pr_debug` 输出 | 归档日志在 loglevel=4 下看不到；`bcm_pmc_wan_init` 返回值也未打印 | 需 loglevel=8 或寄存器读回确认；当前按源码判定为已执行（`[推断]`） |
| PON 口 link/OMCI/光功率 | 无 | 数据面未开始 |

> 说明：p180d 是对“WiFi+xrdp 共存”的镜像，其日志无 WAN 行**不等于** WAN SerDes 在 6.18 端口坏掉——p65 已证明同一 `bcm_support_probe` 的 `bcm_wan_serdes.c` 在 6.18 上工作正常。

## 4. DTS / 驱动 / 配置 / 模块 预留清单

| 项 | 路径:行 | 内容/状态 |
|---|---|---|
| 板 DTS | `immortalwrt/target/linux/bcm6858/patches-6.18/700-arm64-dts-bcmbca-add-bgw320-505.patch:13` | 新增 `arch/arm64/boot/dts/broadcom/bcmbca/bcm96858-bgw320-505.dts` |
| 基线 SoC DTS | 内核树 `arch/arm64/boot/dts/broadcom/bcmbca/bcm96858.dts`（构建目录） | 仅 uart0/hsspi/nand 与 128MiB DRAM，无 WAN/PON 节点 |
| DTS memory | 700 patch `:136` `&{/memory@0}` 1 GiB | 无 WAN 相关 |
| DTS reserved-memory | 700 patch `:83-125`（`arm_boot` :88、`fpm_pool` :93、`rnr_tbls`、`dhd0-2` :100-106、`cfe_rdp` :116） | 其中 `fpm_pool` 32MiB、`rnr_tbls` 8MiB、cfe_rdp 48MiB 属 XRDP 数据面；**无 WAN/PON/SerDes/GPIO59/SFP/BBH8 节点** |
| DTS `brcm_legacy` | 700 patch `:126` | 旧式设备；WAN 访问靠硬编码 ioremap |
| PCIe DTS | `708-arm64-dts-bgw320-pcie.patch`（GIC_SPI 60/61/62） | 与 WAN 无关 |
| MSI 补丁 | `709-pci-brcmstb-6858-msi-intr-unmask.patch` | 与 WAN 无关（WiFi PCIe） |
| kernel config | `immortalwrt/target/linux/bcm6858/config-6.18:115,147-149,156-158,177-178,213,216,277` | 有 `FWNODE_MDIO`、`GPIO_CDEV/GENERIC/PLATFORM`、`I2C/I2C_BRCMSTB`、`MDIO_BCM_UNIMAC/MDIO_BUS`、`OF_GPIO/OF_MDIO`、`SWPHY`；**无 SFP / PON / PHYLINK / 6858 PON MAC / GPON 相关 CONFIG** |
| board.d | `immortalwrt/target/linux/bcm6858/base-files/etc/board.d/02_network:7` | `ucidef_set_interfaces_lan_wan "eth0" "eth1"`（临时映射，尚未与真实 WAN 能力对齐；`M8-netdev-phy.md:156` 记载 eth0=ONT(WAN) 与 eth0=LAN 两口径冲突） |
| WAN SerDes 源码 | `port/support/bcm_wan_serdes.c` | 实装，编入 `bcm_support_probe.ko`（`port/support/Makefile:2-4`） |
| WAN PMC 初始化 | `port/support/bcm_pmc.c:291-355`、`port/support/bcm_gbpm.c:415-422` | 实装，所有镜像经 `bcm_support_probe` 执行（静默） |
| boardparms | `port/support/boardparms.c:1580-1638` | BGW320-505 表，含 GPIO32/49/59、I2C2、optics LEGACY |
| enet 挂接 | `port/enet/enet.c:1769,1789` | `bcm_enet_init()` 中调用 `wan_serdes_auto_init()` |
| PON PHY shim | `port/enet/phy_drv_pon.c`（`port/enet/Makefile:4`） | 仅通用 PHY status/link 桩，不是 PON MAC |
| GPL fiber 路径 | `port/rdpa-core/rdpa/rdpa_system_ex.c:320-336`、`rdpa/rdpa_system_hw_cfg.c:343-357`、`rdp_subsystem/data_path_init.c:2347` | 存在但 xrdp probe 未调用；enet 是否触发待确认 |
| `rdpa_core_probe` 状态 | `M8-e4-image.md:31-38`：p180 已从 initramfs 删除 `rdpa_core_probe.ko`；p171 base 无 `rdpa_gpl_probe.ko`；`bcm_enet_probe` 依赖缺失且不在 modules.d | 当前 xrdp 线不能自动走 enet/WAN |
| BBH_PON 实例 | 文档记录：WAN BBH 实例 8，`BBH_TX` 0x80170000（reg 0xb8）、`BBH_RX` 0x80172000（reg 0x78）；stock `addr_count=9`；probe 仅 `wan_map_ok=1` 时 remap，时钟门控按 `BBH_ID_PON` 跳过不写 | `port/xrdp/analysis/clkgate-ag-addresses.md:13,37-38,49-58,126-128`；`port/xrdp/M3-DESIGN.md:461` |
| PON BBH 基线 | p140 时钟门控 `bbh_rx[8]/bbh_tx[8] old=0 new=0`（未写 WAN BBH）；M2 审计 stage3 不访问 WANBBH、不调 `data_path_init_fiber()` | `M3-DESIGN.md:461`；`port/xrdp/analysis/M2-AUDIT.md:12,130,151` |
| Vendor PON 树 | `vendor/broadcom-sdk/rdp/projects/PON_6858`（含 `rdp/rdd/rdp_drv`、firmware_bin 等）与 proprietary GPON 源码；**未编译任何 PON 模块进内核** | `M8-wan-wifi.md:79`；本次 `find`/`grep` 目标树仅见 README/board.d 提及 WAN |
| crysister 参考 | `bcm6856-pon`（WAN_TOP/BBH/GPON/NGPON/EPON 硬绑 6856 `0x82db2000` 等）+ OMCI MIB/omcid/OAM；**不可移植到 6858，仅用户态协议层可作远期参考** | `M8-crysister-ecosystem.md:11,45,81`；`M9-6856-to-6858-map.md:126,169,310` |

## 5. 依赖链与阻塞清单

### 5.1 依赖链（现状标注）

```
[已实装] bcm_pmc_wan_init()（bcm_support_probe 内，所有镜像静默执行）
[已实装] WAN SerDes GPON 配置：bcm_wan_serdes.c（auto_init 由 enet 调用；selftest 可手动）
        └─ 自动触发仅存在于 enet/rdpa 栈镜像（p42–p65）；xrdp 线镜像未触发
[空缺]   PON 数据面控制面：lport/port/PHY/flow/MAC 的 WAN 实例
[空缺]   BBH_PON(BBH8) 运行配置（Chaos/ring/group1/QM wantype/PON US TM）
[空缺]   GPON/PON MAC 驱动（6858 无上游 PON MAC 证据；vendor 为 proprietary）
[空缺]   OMCI / G.988 管理通道 / veip / VLAN / PPPoE 或 IPoE / WAN netdev
[空缺]   SFP cage 支持（I2C EEPROM/光模块检测/模式选择/硬件形态确认）
```

- 说明：GPL 中确有 `data_path_init_fiber(MAC_TYPE_GPON)`/`system_post_init_wan()` 可配置 PON BBH/group1/QM wantype/PON US TM（`rdpa_system_ex.c:320-336`、`rdpa_system_hw_cfg.c:343-357`、`data_path_init.c:2347`），但它依赖端口层创建 WAN port（`rdpa_port.c:578`），而且当前 probe 没有任何“WAN lport/PHY/flow”定义。**它不是一根按下去就能通的开关**。`[实读]`
- 顺序依赖：WAN 数据面必须在 **lport/port/PHY/flow/MAC 通用能力**（M8 netdev/多口、M9 LAN2/3、2.5G/XFI）之后；WAN 光口本身是 BBH 实例 8 + 独立 PON MAC，不复用 LAN GPHY，但共用 XRDP/QM/lport/flow 框架与命令行工具。
- 资源：WAN 数据面若启用，会额外占 GBPM/feed/ring/IRQ 与 1 个或多个 lport/flow 项（资源账见 `M8-wan-wifi.md` §3 与 E1；M8 阶段仅参考，不进入 M8 压测）。

### 5.2 阻塞清单

| # | 阻塞/缺口 | 证据 | 类别 | 是否能只读确认 |
|---|---|---|---|---|
| B1 | **硬件形态未定**：板载 GPON BOSA 还是 SFP cage？单纤 GPON/EPON/10G？有无光纤/运营商认证？ | `M8-PLAN.md:191`、`M8-wan-wifi.md:89`、`boardparms.c:1634-1637` | 产品/硬件 | 文档可清点；**必须用户/硬件确认**；可辅以只读 NVRAM/板表核对 |
| B2 | **6858 无上游 PON MAC 驱动**；vendor PON_6858 为 proprietary，未编译；crysister 6856 pon 不可移植 | `M8-WRAPUP.md:43`、`M8-crysister-ecosystem.md:11,45`、`M9-6856-to-6858-map.md:126,310` | 驱动/生态 | **只读可确认（已有结论）**；可行性需另做静态调研（M9） |
| B3 | **BBH_PON(8) 从未配置**（仅物理 remap 可选；时钟门控跳过；`data_path_init_fiber` 未调） | `M3-DESIGN.md:461`、`M2-AUDIT.md:12,130,151`、`clkgate-ag-addresses.md:13,37-58`、`host-init-diff.md:50` | 驱动/集成 | 静态可确认；运行态需上板 |
| B4 | **WAN lport/port/PHY/flow/MAC/OMCI/veip 全空**，无 WAN netdev | `M8-wan-wifi.md:78,85-86` | 数据面工程 | 静态可确认 |
| B5 | **xrdp 线镜像无 enet 栈、无 auto_init 证据**；`rdpa_core_probe` 已删除/缺 `rdpa_gpl_probe` | `M8-e4-image.md:31-38`、`board-p140.log`、`board-p180d.log` | 集成路径选择 | 静态可确认；当前镜像运行态需一次采集（可选） |
| B6 | **SFP 框架/驱动/配置全无**（kernel config 无 SFP/PHYLINK/PON；DTS 无节点；`boardparms` 通用 SFP GPIO 与 BGW320 I2C2 冲突） | `config-6.18`（无匹配项）、700 patch、`boardparms.c:1586-1601,1634-1637` | 驱动/集成 | 静态可确认；物理槽位/EEPROM 需上板或硬件 |
| B7 | **WAN 初始化归属**：`wan_serdes_auto_init()` 当前仅 enet 调用；xrdp 路线是否由 probe 显式调用、由谁承担 WAN port 创建未定 | `port/enet/enet.c:1769,1788-1792`、`M8-netdev-phy.md:168,188` | 架构决策 | 需 M9 设计讨论 |
| B8 | **WAN 无认证/OMCI/运营商兼容性验证**（GPON OMCI 认证、VLAN/PPPoE 等） | — | 产品/联调 | 必须硬件+运营商环境 |
| B9 | **WAN 未做任何吞吐/稳定性测试**；资源账（GBPM/IRQ/FEED）仅 E1 小规模参考 | `M8-coex-e1.md`、`M8-wan-wifi.md` §2 | 性能 | 必须上板（若进入 M9+ 数据面） |

> 明确**非阻塞**：WAN BPCM 上电/复位（已实装）；SerDes GPON 配置（已实装，enet 线验证）；board id/boardparms GPIO 表（已在）。

## 6. 后续里程碑建议（M9+）

> 定位：M8 已完成只读基线；以下**全部属于 M9+ 或独立立项**，不阻塞 M9 多口/2.5G/驱动主线。原则：**先确认硬件形态与投入回报，再做静态 Go/No-Go；不把 PON 数据面塞进 M9 多口/PHY 的关键路径**（与 `M8-wan-wifi.md` §6、`M9-multiport-recon.md:219` 一致）。

| 里程碑 | 内容 | 验收标准 | 风险/代价 | 是否需要硬件/上板 |
|---|---|---|---|---|
| **M9-W0：WAN 形态与目标确认（0.5 人日，建议必做，只读）** | 与用户确认：设备实际光口是板载 GPON BOSA 还是 SFP cage、是否接光纤、运营商/PON 类型、目标是“做完整 PON 网关”还是“用外接 ONT/上游路由经 LAN 上行即可”；只读核对板表/`GponOpticsType`/NVRAM（若后续获准上板则一次 `cat /proc/device-tree`、NVRAM、GPIO32/49 只读、I2C2 扫描）。 | 输出一页决策记录：选定路线 A（不碰 PON，LAN 上行）/ B（板载 GPON，M10+ 立项）/ C（SFP 光模块/外接 SFP ONT）；明确“M9 不做 PON 数据面”。 | 极低；仅沟通/文档。 | 沟通为主；可选 1 次只读采集（需用户许可） |
| **M9-W1：WAN 数据面可行性静态调研（0.5–1 人日，只读）** | 仅在 M9-W0 选 B/C 时做：清点 vendor `PON_6858` 中 GPON MAC/OMCI 与 GPL `rdpa-core` 的接口（`wan_serdes_config`、`rdpa_init_system_fiber`/`data_path_init_fiber`、BBH8、`rdpa_wan_type`、port/flow API）；列出要新增的模块/文件/内存/IRQ/lport 预算与不可解点（闭源 runner 微码、proprietary GPON 许可、运营商 OMCI）。 | Go/No-Go 报告：明确需要新增的代码量级、许可证障碍、是否可行；不写实现代码。 | 低–中（静态阅读）；可能发现闭源阻塞。 | 否（只读） |
| **M9-W2：外接 ONT / LAN 上行支持（若选路线 A）** | 复用 M9 多口 netdev（任选 LAN 口作为 uplink/WAN 口），OpenWrt 侧把 `wan` 接口绑到对应 netdev；不需要任何 PON 代码。 | 板端 LAN 口接外部 ONT/上游路由，`ip link`/ping/PPPoE 或 DHCP 客户端可用；不触发 PON 访问。 | 低；依赖 M9 多口 netdev（LAN2/3 已通；LAN1/5G 待 2.5G）。 | 需上板（在 M9 LAN 验证中顺带） |
| **M9-W3：SPI/I2C 光模块检测只读探针（若需要，M9+）** | 仅当用户要确认光模块存在时：I2C2（GPIO23/24）读 EEPROM、GPIO32 中断/GPIO49 信号状态、GPIO59 TXEN 控制（注意 TXEN 会使能激光，必须在用户同意下）；不配置 BBH/MAC。 | 只读识别光模块/光信号状态，无 PON 数据面；结论归档。 | 中（涉及激光/光口，需硬件在场与安全确认）。 | 是（硬件/上板） |
| **M10+：板载 GPON/PON 数据面（路线 B，需单独立项）** | BBH_PON(8) 配置 + WAN lport/flow/MAC + GPON MAC 驱动 + OMCI/veip + WAN netdev + 运营商联调 | 端到端 GPON 上线（OMCI 认证、VLAN/PPPoE/吞吐/稳定性） | **高**：无 6858 PON MAC 上游证据、vendor 闭源、OMCI 协议栈、运营商兼容、与 WiFi/xrdp 共享 GBPM/IRQ 的并发风险；预计多位人周至人月级。 | 是（光模块/光纤/运营商环境） |
| **M10+：SFP cage 支持（路线 C）** | SFP 框架/I2C EEPROM/模式选择（若硬件确认有 cage）；或外接 SFP ONT 模块（如模块自带 MAC/OMCI，经以太网出） | 识别 SFP 模块并建立 netdev；若用 SFP ONT 模块则复用路线 A 的以太网 uplink。 | 高（硬件形态未定，驱动空白）。 | 是（硬件确认） |

**建议**：M9 只做 **M9-W0 +（如选 B/C）M9-W1**；不要启动 M10 工作。若用户目标只是“能上网”，优先走 **路线 A/M9-W2**（在 M9 多口 netdev 完成后经 LAN 口外接 ONT/上游）；板载 PON 数据面待 M9 主线（多口、2.5G/XFI、WiFi 收尾）稳定后再评估。

### 6.1 与 M9 多口/2.5G/XFI 的先后顺序

1. M9 主线（已在进行中）：LAN2/3 netdev、2.5G/BCM54991L XFI、q162/163 TX 停摆、WiFi 收尾/WF2。
2. M9-W0（决策）可与主线并行，无代码冲突。
3. M9-W2（LAN 上行）在 M9 netdev 稳定后实现，成本最低。
4. M9-W1（Go/No-Go）可与主线并行只读进行，不占构建/板时。
5. 仅当 W0 选 B/C 且 W1 得 Go 才开 M10 PON/SFP；否则归档关闭。

## 7. 开放问题清单

### 可只读/桌面确认（无需上板）

1. **板参 optics 完整字段**：`boardparms.c:1580-1638` 表是否有 `bp_ulOpticalWan`？本次只读到 `GponOpticsType=LEGACY` 与 GPIO32/49/59；需逐行 grep 确认（`grep -n 'OpticalWan' boardparms.c` 后限定 BGW320 段）。— 可只读确认。
2. **enet 路径是否会创建 WAN port 并触发 `system_post_init_wan()`**：查 `port/enet/*.c` 对 `rdpa_port_create`/`wan_type` 的使用，以及 p65 日志 `bp_parse_port` 是否出现 WAN 端口（本次 p65 片段仅见 port0..3 LAN）。— 可只读确认（日志+源码）。
3. **vendor `PON_6858` 的闭源范围**：哪些文件缺源码/受许可保护（gpon/omci/runner fw）；是否存在可编译的 GPL 子集。— 可只读确认。
4. **`bcm_pmc_wan_init` 是否真的运行**：从源码链（`bcm_gbpm_init` → `bcm_pmc_wan_init`）确认；若要日志需上板 loglevel。— 源码可确认逻辑，运行态日志需上板。
5. **board.d `lan_wan "eth0" "eth1"` 与真实 WAN 对应**：结合 M9 netdev 映射确认真实 uplink 用哪个 netdev；当前 `M8-netdev-phy.md:156` 两口径冲突。— 可随 M9 文档确认。

### 必须上板/硬件（M9+ 经用户许可）

6. 实际光口物理形态：板载 BOSA 还是 SFP cage；是否有光纤接入；运营商 PON 类型/认证方式。
7. 光模块 EEPROM（I2C2，0x50 等）内容、GPIO32 光模块存在状态、GPIO49 信号检测、GPIO59 TXEN 行为（涉及激光，需硬件/用户在场）。
8. 若走 B：BBH_PON 访问前后日志/寄存器状态（`WAN_TOP` 0x80144000、BBH_TX 0x80170000、BBH_RX 0x80172000，需先确认不在 probe remap 窗口/需加 guard）；`data_path_init_fiber(MAC_TYPE_GPON)` 首次调用是否引起 external abort/其他块受影响。
9. 若走 C：SFP 模块识别与 I2C/SFP 框架实测；外接 SFP ONT 的以太网端是否可作 M9-W2 LAN uplink。
10. 若走开源替代/OMCI：crysister `omcid`/MIB 用户态与 6858 的适配工作量（纯调研，不属 M8）。

## 8. 附：关键镜像/日志索引

- `port/owrt-test/logs/board-p65.log`（WiFi 生产线 + enet/rdpa 栈自动初始化的最新证据）
- `port/owrt-test/logs/board-p42.log`（`wan_serdes_auto_init` 首次上板验证）
- `port/owrt-test/logs/board-p42-selftest.txt`、`board-p40-selftest.txt`、`board-p39-selftest.txt`（selftest/PRBS）
- `port/owrt-test/logs/board-p140.log`、`p140-boot-console.txt`、`p140-dmesg.txt`（xrdp 线，无 WAN 行）
- `port/owrt-test/logs/board-p180d.log`（E4 共存，无 WAN 行；`SERDES!` 属 CFE）
- `port/support/bcm_wan_serdes.c`、`port/support/bcm_pmc.c`、`port/support/bcm_gbpm.c`、`port/support/boardparms.c`、`port/support/Makefile`
- `port/enet/enet.c`、`port/enet/phy_drv_pon.c`、`port/enet/UNIMAC-FEASIBILITY.md`
- `port/rdpa-core/rdpa/rdpa_system_ex.c`、`rdpa_system_hw_cfg.c`、`rdpa/rdpa_port.c`、`rdp_subsystem/data_path_init.c`、`rdpa/misc_shell.c`
- `port/xrdp/M3-DESIGN.md:461`、`port/xrdp/analysis/M2-AUDIT.md:12,130,151`、`port/xrdp/analysis/clkgate-ag-addresses.md:13,37-58,126-130`、`port/xrdp/analysis/host-init-diff.md:18,50`
- `immortalwrt/target/linux/bcm6858/patches-6.18/700-arm64-dts-bcmbca-add-bgw320-505.patch`、`immortalwrt/target/linux/bcm6858/config-6.18`、`immortalwrt/target/linux/bcm6858/base-files/etc/board.d/02_network`
- `docs/plans/M8-wan-wifi.md`、`SOURCE-PREP.md` §8.14–§8.16、`docs/plans/M8-netdev-phy.md`、`docs/plans/M8-e4-image.md`、`docs/plans/M8-coex-e4.md`、`docs/plans/M8-WRAPUP.md`
