# M8 SFP 光口（EPON AE）可行路线与最小实现设计（只读调研）

- 日期：2026-12-31
- 性质：只读调研；**未上板、未构建、未改任何代码/配置**；本文只新增本文件。
- 问题：用户要求“修 SFP 口”，把 BGW320 顶部光口（PON/SFP 笼）当以太口（EPON AE 1G/2.5G，必要时 10G）用起来，对端为 Windows 以太网 9（if27，Intel X520-2 #2，10Gbps，当前 Disconnected）。
- 相关基线：`docs/plans/M8-wan-baseline.md`（M8 只读基线，已归档 2026-12-30）、`docs/plans/M8-enet-eval.md`（EN1 评估）、`docs/plans/M8-WRAPUP.md`、`docs/plans/M8-PLAN.md`。
- 重要现状更新（2026-12-30）：M8 已把 **LAN1(5G) 与 WAN0-RJ45（port0）** 用 `xrdp_m3` 薄 netdev 打通（`docs/plans/M8-WRAPUP.md:24`，p184–p191w）；`M8-PLAN.md:28` 把“SFP/GPON 数据面（BBH_PON/OMCI/lport）”明确列为 **M9+**。本调研正是为这条独立赛道做前置设计。**SFP 与 WAN0-RJ45（port0）不是同一个口**：WAN0 走 XLMAC0_0/BBH1，顶部光口走 EPON MAC+BBH_PON(8)+SerDes。

> 先纠正一条旧结论（`docs/plans/M8-WRAPUP.md:50`）：“crysister 不能直接用：…**6858 无 PON MAC**”。准确说法是：6858 **没有 6856 那样位于 0x82dac000 的寄存器兼容 PON 块**，但 **有 PON/EPON MAC 与数据通路**——4.1.45 的 `rdpa-core` 有 `MAC_TYPE_EPON/XEPON` 与 `bbh_rx_pon_init/bbh_tx_pon_init/data_path_init_fiber`（`port/rdpa-core/rdp_subsystem/data_path_init.c:2347`，gen-src 同文件 `:2357`），`BBH_ID_PON=8` 在 `BBH_TX/RX_ADDRS[8]` 中，且 **同一块板用 4.19 跑通过 10G AE**（`bgw-cfe/work/k419-hybrid/SFP-419-BOARD.md`，2.92/1.38 Gbps）。因此 SFP/AE 在 6.18 不是“无硬件”，而是“**缺 6858 的 AE SerDes/EPON 控制 UAPI + 接入现成 XRDP PON 数据面的适配**”。

---

## 0. 结论先行（TL;DR）

1. **硬件事实**：顶部光口不是普通以太 MAC，而是 PON WAN 引擎（SerDes/WAN_TOP + EPON MAC/EPON_TOP + LIF/XIF/XPCSRX + BBH_RX/TX_WAN(BBH8) + DMA0/SDMA0 + XRDP dispatcher/RNR/QM）。要做“以太口”，等价于让同一套硬件工作在 **EPON AE 模式**（AE 为 Ethernet-over-SerDes 的 PON MAC 模式：1G=1000BASE-X/LIF、2.5G=2.5GBASE-X、10G=10GBASE-R/XIF+XPCS，详见 §1）。
2. **不能走“独立 MAC + host DMA 环”捷径（路线 A）**：LIF/EPON 没有独立主机 DMA 引擎，收发数据必经 **BBH_RX_WAN/TX_WAN + XRDP dispatcher/RNR/QM**（TX 在 4.1.45 AE 1G 就是卡在 US TM/端口对象，而不是 PHY，见 §2）。任何可用实现都必须接入 XRDP 数据面或等价搬运固件。
3. **6.18 现有资产很厚**：
   - GPL `port/rdpa-core` 与 `port/xrdp/gen-src` 已含完整 PON 数据面：`data_path_init_fiber()`、`bbh_rx_pon_init`、`bbh_tx_pon_init`、`rdd_tm_epon_cfg`、`runner_fw_0..4`（`gen-src/rdp_subsystem/runner_fw_3.c` 即 image3 US_TM，EPON 用 `IMAGE_3_US_TM_WAN_EPON_THREAD_NUMBER`）。
   - `port/rdpa_gpl/bcm_rdpa_mw_sys_init.c` 已能识别 scratchpad `WanOEMac=EPONMAC` + `WanRate=0101/2525/1010` → `mw_wan_type_epon_ae`/`SERDES_WAN_TYPE_AE/_2_5G/_10G`/`rdpa_wan_xepon`。
   - `port/enet/bcmenet_ioctl_compat.c:206-300` 已有 `ETHCREATEEPONAEVPORT` 建 AE 口的框架（旧 `aeport`/`aeport19` 工具就是调它）。
   - **M8 `xrdp_m3` 已有 WAN BBH 映射钩子**（`xrdp_m3_probe_main.c:1467,1577-1619`：`WANBBH_IDX`、`wan_map_ok`、`BBH_RX/TX_ADDRS[8]` 重映射），这是 M9 不具备的。
   - **crysister 的 `bcm6856-pon`（GPL-2.0-or-later，纯源码）是可读的完整 EPON AE 参考实现**（`vendor/crysister/bcm685xx-packages/bcm6856-pon/kmod/`：`bcm6856_pon_serdes.c`、`bcm6856_pon_epon.c`、`bcm6856_pon_main.c`、`bcm6856_pon_bob.c` 等），但绑定 6856 地址；`bcm6856_xrdp`（同 GPL）展示了如何在 XRDP 上做 `BBH_RX/TX_WAN + DMA/SDMA + DSPTCHR VIQ6/7 + FPM→RNR core1 Q7` 的 PON 数据面，是 6858 适配的直接蓝本。
4. **硬缺口（按工作量排序）**：① 6858 的 AE SerDes 序列（当前 `port/support/bcm_wan_serdes.c` 只支持 GPON，且 `auto_init` 对 `EPONMAC` 直接 skip，`:722-723`）；② 6858 EPON MAC/LIF/XIF/XPCSRX 控制与 PMD 接口（旧 4.1.45 `bcmepon` 闭源，但 6856-pon 开源+GPL 可参照）；③ 把 PON 接入 `xrdp_m3`/poc 的 host 数据面（`data_path_init_fiber` 未链入当前 `xrdp_m3_probe.ko`，`nm` 无该符号；且 probe 的 `xrdp_poc_stubs.c:45` 把 `rdpa_is_epon_ae_mode()` 写死返回 0）；④ SFP 在位/EEPROM 读取（6.18 DTS 无 i2c 节点，见 §1.3）；⑤ 对端 X520-2 只支持 10G/1G、不支持 2.5G，模块类型未知（§4.4）。
5. **推荐路线**：**C2——“6856-pon/6856_xrdp 蓝本 + 6858 地址/AG 适配，PON 作为 xrdp 栈上的第二个端口（BBH8）”**，不移植 4.1.x vendor `bcmepon`（Proprietary + vermagic/ABI 不通），不做脱离 XRDP 的独立 netdev。先做 **1G 或 10G AE**（与模块/对端匹配），2.5G 不作为首目标（X520 不支持）。
6. **建议定位**：SFP 是 **M9 前置预研/独立实验赛道**；不应阻塞 M8 剩余收尾（LAN/WiFi/并发/文档）。最小可验证路径需要至少 3–5 轮板测窗口，且每轮必须冷启（AE 建出后禁止 rmmod，见硬件铁律）。

---

## 1. 硬件与帧通路

### 1.1 关键块与地址（BCM96858 / BGW320）

| 功能块 | 地址（物理） | 证据/说明 | 6.18 现状 |
|---|---|---|---|
| WAN_TOP / SerDes（Eagle ONU10G PMI、Rescal、PLL、GPIO） | `0x80144000` | `port/support/bcm_wan_serdes.c:41 WAN_PHYS_BASE`；参考 6856 `bcm6856_pon_serdes.c`（WAN_TOP 0x82db2000 纯 PMI） | 仅 GPON 序列、`selftest`/`prbs`、`auto_init` |
| EPON_TOP（EPN MAC + 顶层复位/速率/IRQ/ToD） | `0x80140000`（待核，见注） | 任务背景给出的基址；4.1.45 `bcmepon`（闭源）与旧 `epon_top_ag` 寄存器表；6856 参考 0x82dac000（EPON_TOP +0x0000、EPN +0x1000、LIF +0x1800、NCO +0x2000、XIF +0x2800、XPCSRX +0x3000、XPCSTX +0x3800；`bcm6856_pon_epon.c` 文件头） | **无驱动** |
| LIF / XIF / XPCSRX / XPCSTX | 同上块：`0x80141800`/`0x80142800`/`0x80143800`/…（待核） | 旧 4.1.45 `Lif.c`/`Xif.c`；4.19 dmesg RX 通、EponTopInit/XifInit；6856 `epon_init_lif/xif_xpcsrx` | **无驱动**（仅 4.1.45 SDK 参考） |
| BBH_TX_WAN（PON，BBH 实例 8） | `0x80170000` | `port/rdpa-core/rdp_subsystem/rdp_platform.h` `BBH_ID_PON=8`、`IS_WAN_TX_PORT`；`M9-stage3-port-map.md:148`；`bcm_pmc.c:294`（未释放复位时访问 0x80170000 会 synchronous external abort） | `BBH_TX_ADDRS[8]` 可选；M8 `xrdp_m3` 有 `wan_map_ok` 重映射 |
| BBH_RX_WAN（PON） | `0x80172000` | 同上；`M9-stage2-rnr-bbh-design.md:93` | 同上 |
| DMA0 / SDMA0（6858 的 PON 对应） | 待核（`rdp_drv_dma` 块表/4.1.45 `dma_ag`） | `port/rdpa-core/rdp_subsystem/rdp_drv_dma.h:59,69,79,89`：`DMA0/SDMA0` 的 PON BBH-ID 阈值=8；6856 代码用 **DMA1/SDMA1**（0x099c00/0x09a400，`bcm6856_xrdp_main.c:4260+`），**不可照搬** | 无驱动 |
| XRDP dispatcher / QM / RNR cores、FPM/GBPM | 0x82d00000 区 + RNR | `M9-stage3-port-map.md:148,209`；`M8-WRAPUP.md` | M8 `xrdp_m3`/gen-src 已初始化 LAN 版；PON 需 `data_path_init_fiber` 路径 |
| BPCM WAN 复位（PMB 0x10b） | 0xffb20... | `port/support/bcm_pmc.c:52-63,294-295`；`bcm_gbpm.c:415-422` 已调 `bcm_pmc_wan_init` | 已就绪（M8 基线已核实） |
| SFP I2C EEPROM（0x50） | 4.19: i2c-1 ≈ `0xff85a800`（dts reg `0x5a800`），SCL/SDA=GPIO23/24（pinctrl phandle `0x11/0x12`，待核） | `bgw-cfe/work/k419-hybrid/dts/vendor-3175.dts:240-250`（`brcm,bcm63000-i2c`）；`i2cscan` 工具；4.1.45 `i2cscan bus0/1 0x50 均 NAK`（当时无模块） | **无 DTS 节点、无 bcm63000-i2c 驱动**（grep target 树无匹配）；config 有 `CONFIG_I2C/I2C_BRCMSTB=y` |
| SFP TxDis / 光模块 GPIO | 旧 4.19: `bp_usGpio10GTxDis`=GPIO52；SIGDET 通用表 GPIO57-60；BGW320 boardparms 未显式用 MOD_ABS/LOS | `bgw-cfe/work/k419-hybrid/SFP-419-BOARD.md`、4.18 dts（`i2c-bus=<0x6c>`、`gpio` 节点） | GPIO 可经 `port/support/bcm_gpio_impl1.c`（`bcm_gpio_set_dir/data`）直接操作；pinctrl 复用需另查 |

> 注：6858 的 EPON_TOP/LIF/XIF/XPCSRX 物理基址目前仅来自任务背景与 4.1.45 块布局推断（`0x80140000 + 0x1800/0x2800/0x3000`），**必须先在 4.1.45 SDK 的 `epon_top_ag`/`lif_ag`/`ru` 表核对**；6856 的寄存器偏移只能做语义参照，不能直接当 6858 基址。`0x80170000/0x80172000`（BBH_PON）与 `0x80144000`（WAN_TOP）有代码/文档双重依据，可信度较高。

### 1.2 数据通路（RX / TX）

- **RX**：光模块 → WAN_TOP SerDes（AE 模式 1000BASE-X / 10GBASE-R）→ LIF（RXFEC、LLID/过滤；10G 还经 XIF+XPCSRX 64b/66b 与 RS-FEC(255,223)）→ EPON MAC → **BBH_RX_WAN（0x80172000）**（模式/flow/pattern 过滤；6856 参考：`BBCFG=0x00301216`、`DISPVIQ=0x00000706`、EPON pattern 匹配 0x8808、`MACMODE` 1G=1/10G=3、`EXCLQCFG=0x00010100`、`SBPMCFG=0x0f`）→ XRDP dispatcher/reorder → flow 映射 → **RNR core1（direct/cpu_rx）** → host RX ring（RDD_CPU_RX_DESCRIPTOR，16B/项，见 `M9-stage2-rnr-bbh-design.md:118`）→ 驱动/netdev。
  - 6858 的 RX flow/vport 设计需新分配（不能抢 LAN 现有 flow/vport）；M8 `DP3b` 已给出 vport/flow/ARL 的操作工具与诊断（`M8-WRAPUP.md:14,39`），可直接复用 DoA/ARP 自动回复/NETIF 经验。
- **TX**：host → FPM/SBPM buffer → **TX 队列**有两条历史实现：
  1. 4.1.45/4.19 走 **US TM（core3/image3，EPON US TM queue）** + BBH_TX_WAN → LIF/EPON MAC/SerDes（`bbh_tx_pon_init` 使用 `IMAGE_3_US_TM_WAN_EPON_THREAD_NUMBER`；4.1.45 AE 1G 就是这里缺 TM 对象/队列而 TX 计数为 0，见 §2）；
  2. 6856 的“快路”：**FPM token → RNR core1 Q7 槽（`egress=0x2e|(tcont_q<<6)`、`w2=wan_flow<<18`、`w1=0x80000000|len`、`w3=fpm_idx`）** 直接写 BBH_TX_WAN（无 T-CONT 整形，`bcm6856_xrdp_main.c:4850+ bcm6856_xrdp_pon_xmit_raw`），失败再走 host TX ring/回退；另有 `bcm6856_xrdp_pon_flush_tcont` 等。
  - 对“把光口当普通以太口”场景，**无 T-CONT/无 OMCI 的直通 TX 路径（6856 方案）更简单**，但必须让 `bbh_tx_pon_init`/`rdd_tm_epon_cfg` 初始化完成（或像 6856 一样手工配置 BBH_TX_WAN/EPON CFG），否则就是 4.1.45 的 G2 坑。
- **为何离不开 XRDP**：LIF/EPON 只是 PCS/MAC，无 PCIe/独立 host DMA；6856 的 `bcm6856_xrdp` 已经把 PON 数据面接到 XRDP 块（`DMA1/SDMA1` 在 XRDP 5.02 内是 PON 专用搬运，`DSPTCHR VIQ6/7` 路由到 PON 的 RNR/BBH），6858 对应为 `DMA0/SDMA0` + `BBH 8`。
- **firmware**：6856 PON 依赖 `bcm6856_xrdp` 的 `firmware`/RNR 微码；6858 的 `port/rdpa-core`/`gen-src` 已含 `runner_fw_0..4.o`（fw3=image3 US_TM；fw1 有 `gpon_control`（见 `M9-fw0-recon` 的 stock fw1 符号列表：`gpon_control 0x958`））。M8 `xrdp_m3`/M9 使用 CFE 预装的一代 fw（`M9-WRAPUP`）；**PON 数据面需要 `data_path_init_fiber` 重新下装 fw0..4 或至少加载 fw3**——这是 M8 LAN 与 SFP 的又一处硬差异（LAN 的 `data_path_init()` 不下装/不使用 PON 的 fw3）。

### 1.3 时钟/复位/GPIO/I2C/中断

- **时钟/复位**：PMB 0x10b 的 WAN/EPON/GPON/NGPON 复位已由 `bcm_pmc_wan_init()` 在 `bcm_gbpm_init()` 内释放（`port/support/bcm_pmc.c:294-295`、`bcm_gbpm.c:415-422`、`M8-wan-baseline.md:19`），否则访问 0x80170000 会 synchronous external abort。随后需：EPON_TOP 各块复位释放（4.19/4.1.45 `EponTopInit`、`LifInit` 的 20ms 复位脉冲；6856 `epon_top_clk_ready()` 要求 `epon_top + serdes.mac_clocked + serdes.serdes_pll_lock`）；SerDes PLL lock（PMI `0xd128`等）；**6858 对应 BPCM 位（0x10b 的哪个 bit 是 EPON/AE 时钟门）目前未读代码确认**（6856 用 `BPCM_DEV_WAN 0x1013` 的 `SGMII_BIT`；`bcm6856_xrdp_bpcm_read/write` 是 XRDP 导出，6858 上对应 `bcm_pmc` 的 WAN PMB 操作，需查 `port/support/bcm_pmc.c`）。
- **GPIO**：TxDis/LED、模块在位可由 `bcm_gpio_impl1` 的 `bcm_gpio_set_dir/data/get_data` 直接操作（boardparms 管脚号），不需要 DTS gpio 节点；若需要 pinctrl 复用（如 I2C 引脚），16nm pinmux 在 `0xff800554`（6856 注释 `bcm6856_xrdp_main.c:64`），4.1.45 用 `BpGetPonTxEnGpio`/`bcm_gpio_*`。
- **I2C（SFP EEPROM 0x50）**：6.18 的 6858 树没有 bcm63000-i2c 节点/驱动（见 §1.1 表）。两个选择：
  1. **位敲（bit-bang）GPIO23/24**（先确认 4.19 dts pinctrl phandle 对应管脚）：实现最小 i2c 读 0x50 的 A0/A2（模块类型、速率、厂商、SFF 协议），不依赖驱动模型，最稳；风险是 100kHz 软件 i2c 在 6.18 无现有框架，需要自写或 gpio-i2c 框架。
  2. 加 DTS `i2c@0xff85a800` + 适配 `bcm63000-i2c` 驱动（或 6.18 上游 brcmstb i2c 是否兼容该 IP 待核）。成本高，非 MVP 必需。
- **中断**：EPON_TOP/LIF/XIF/XPCS 有各自状态/掩码与中断（6856 参考 DTS 6 个 GIC_SPI 98/99/105/106/107 + 98 等）；6858 的 BBH_WAN 数据面中断走 XRDP 的 **RNR/QM/DISP** 机制（`RXQ`/`irq` 由 rdd ring 注册；M8 `xrdp_m3` 用 virq 36/39/40/52/53/54 给 LAN ring，PON 需要**新的 host ring + virq 分配**，避免与 LAN ring 冲突）。4.1.45 的 `rdpa` 中断表（`RDPA_IRQ_BBH_RX/TX_0..8`）需从 4.1.45 `rdp_platform`/`bcm6858` 的 IRQ 映射确认 PON BBH 有无独立 IRQ 或只走 XRDP。
- **SFP 模块/对端**：4.19 实测模块 EEPROM 0x50 可读，4.1.45 `i2cscan` NAK 是因为当时无模块；MOD_ABS 语义见 `bcm_i2c.c:174-186`（`BP_ACTIVE_LOW`），BGW320 boardparms 未显式定义 SFP 在位脚，**首次必须通过 EEPROM 0x50 或直接读取 SIGDET 判断在位**（不写 PMD 私有寄存器；若只有 `bp_usGpio10GTxDis` 等板参，先只做只读探测）。
- **硬件铁律（本次板测必须遵守，来自旧 AE 项目）**：
  - 模块不在位/EEPROM 不识别/类型为 PON BOSA 时 **禁止进入 AE 初始化**；
  - 不写 PMD 的 vendor 私有寄存器（4.19/4.1.45 已回避的 PMD 调试/校准寄存器），首次只读；数字环回 `0xD0D2`（DIG_LPBK_CTRL）必须先按 4.19/6856 代码确认位定义与前置条件后再决定是否作为实验写；
  - AE 初始化/建 netdev 后 **禁止 rmmod**（历史 1G AE 建出后 rmmod 挂死/Oops 风险，M7/M8 同规则：`xrdp_m3` rmmod 本就有 BPM 不释放等约束）；
  - 串口带外（2 号机串口/HA 插座），不写 eMMC（TFTP 内存启动）；
  - 一次冷启只做一件事；每轮独立 TAG、独立 postcheck（沿用 `M8-doc-corrections.md` §5 纪律）。

### 1.4 6.18 现有代码覆盖 vs 缺失（逐项清单）

**已有（可直接复用或作为基础）**
- `port/support/bcm_wan_serdes.c`：PMI 读写（WAN_TOP+0x5c..0x68 Clause-45）、GPON Eagle 初始化、PRBS、`selftest`、`auto_init`（`bcm_enet` 调用）；`:722-723` 对 `EPONMAC` 打印 `auto init skipped: GBE/EPONMAC (EPON AE) WAN`。
- `port/support/bcm_pmc.c`、`bcm_gbpm.c`：WAN/EPON/GPON 复位释放，GBPM 10% 池。
- `port/rdpa-core/`：完整 GPL rdpa（含 `rdpa_system_hw_cfg.c:343 system_data_path_init_fiber`、`rdpa_system_ex.c:320 system_post_init_wan`）；`rdpa_port.c` 有 `ae_enable`、`rdpa_is_epon_ae_mode()`；已编出 `rdpa_core_probe.ko`（15.5 MB）。
- `port/xrdp/gen-src/`：`data_path_init.c:2357 data_path_init_fiber`（非 static）、`bbh_rx_pon_init`(`:580`)、`bbh_tx_pon_init`(`:834`)、`runner_fw_0..4.c`、`rdd_tm_epon_cfg`/`US_TM` AG 对象；`XRDP_BBH_RX/TX_AG` 等（PON 的 8 号 BBH 定义）。但 `xrdp_m3_probe.ko` 当前 `nm` 无 `data_path_init_fiber`（未被引用/被裁剪），需确认 `sdk-flags.mk` 是否定义 `_CFE_REDUCED_XRDP_`（若无，则是 link GC 或未编译；调用前需自行接线）。
- `port/xrdp/xrdp_m3_probe_main.c`：`WANBBH_IDX`/`wan_map_ok`/`BBH_RX/TX_ADDRS[BBH_ID_PON]` 重映射（`:1467,1577-1619`）；LAN BBH 循环显式排除 BBH8（`:5961`）；`xrdp_poc_stubs.c:45` 的 `rdpa_is_epon_ae_mode()` 为 stub 返回 0（需替换/实现）。
- `port/rdpa_gpl/bcm_rdpa_mw_sys_init.c`：`wan_scratchpad_get`（`EPONMAC`→`mw_wan_type_epon_ae`，`WanRate`：`0101`/`2525`/`1010`）、`wan_to_serdes_wan_type`、`wan_to_rdpa_wan_type`（注意：**1G/2.5G AE 也映射为 `rdpa_wan_xepon`**，是否与 4.1.45 的 `rdpa_wan_epon` 行为一致需核 `rdpa_port`/TM 逻辑）、`rdpa_init_system_fiber`。
- `port/enet/bcmenet_ioctl_compat.c:206-300,878-882`：`ETHCREATEEPONAEVPORT`/`ETHCREATEEPONVPORT` 与 `tr_init_detect_epon_ae` 框架；但 6.18 `port/enet` 是否能无 vendor `bcmepon` 正常工作需验证（见缺口）。
- 开源蓝本（GPL-2.0-or-later）：`vendor/crysister/bcm685xx-packages/bcm6856-pon/kmod/{bcm6856_pon_serdes.c,bcm6856_pon_epon.c,bcm6856_pon_main.c,bcm6856_pon_bob.c,...}` 与 `.../bcm6856_xrdp/` 的 PON 部分；`bcm6858_xrdp`（M9）提供 6858 的 xrdp 驱动写法（BBH/DISP/QM/RNR/PMB/flow 等）。

**缺失（必须新写/移植/适配）**
1. **6858 的 AE SerDes 配置**（1G/2.5G/10G）+ SerDes/PMD 状态读取 + 速率切换（4.19 观测 AE_10G→AE_2_5G→AE_10G 重协商）；当前只有 GPON。
2. **EPON MAC/LIF/XIF/XPCSRX 控制驱动**（复位、PCS 模式、FEC、LLID/过滤、统计、环回、Tx/Rx 使能），以及对应的 6858 寄存器基址/AG 头（`epon_top_ag`、`lif_ag`、`xif_ag`、`xpcs_ag` 等）——可从 6856 GPL 源码 + 4.1.45 AG 头适配。
3. **EPON AE MAC 驱动层**：`port/enet` 依赖的 `mac_driver`（`mac_drv_epon_ae`）在 6.18 缺失（旧 4.1.45 `bcmepon.ko` 是 Proprietary，不能直接用）；`rdpa_port` 的 AE/EPON 端口创建、统计、link 回调。
4. **PON 进入 XRDP/M8 栈**：`data_path_init_fiber` 的链接/调用、fw3（US_TM）下装、PON RX flow/vport、host RX/TX ring、DSPTCHR/RNR 分配；`xrdp_poc_stubs` 的 EPON 桩替换。
5. **SFP 在位/EEPROM**（I2C 节点/位敲）与板级 GPIO（TxDis/激光器使能）。
6. **PON netdev/配置**：`sfp0`（或 `wan_pon0`）netdev、桥接/路由到 `br-lan`/独立 zone、MTU、MAC 地址（0x50 EEPROM 或 scratchpad/DT）、链路速率通告（`ethtool`/link 状态）。
7. **PON 相关 fw/内存预算**：GBPM/FPM/coherent 池已被 LAN/WiFi/Xrdp 占用（`M8-wan-baseline`/`E4` 有实测），加载 PON ring/fw3 需重新评估；`rdpa_core_probe.ko` 15.5 MB 不应直接塞 initramfs（p180 slack 2.9 MB），应走 `xrdp_m3_probe` 增量或单独 ko（需看构建尺寸）。
8. **与旧 AE 驱动兼容性/许可证**：不能 `insmod` 4.1.x/4.19 的 `.ko`（vermagic/ABI/`bcmepon` 闭源），且 4.1.45 1G AE TX 从未跑通（§2），4.19 虽通但为 4.19 内核专有二进制+两处二进制 NOP 补丁（`bcm_enet.ko`/`bcmepon.ko`），不能用于 6.18。

---

## 2. 旧 4.1.45 / 4.19 AE 实现事实

### 2.1 组件分工（旧栈）

| 组件 | 4.1.45 | 4.19（k419-hybrid） | 作用 |
|---|---|---|---|
| `bcmepon.ko`（+ `pmd.ko`） | Proprietary（`epon/impl2/`：`AeDriver.c`、`EponMac.c`、`Lif.c`、`Xif.c`、`PonManager.c`、`EponCmds.c`）；`epon_usr_init=1` 走 AE | 厂商 4.19.183 二进制（无参数=AE，`epon_usr_init=0`）+ `pmd.ko`；`bcm_enet.ko` 上两处 8 字节 NOP 补丁（`phy_dev_t` ABI 差 8B + 两道门，文件偏移 0x37a54/0x37bdc） | EPON MAC/LIF/XIF/PonManager、proc `/proc/aemode/switch`、GEM/flow、统计、Tx 激光器控制 |
| `bcm_enet` | 6.18/open-source 4.14 同源；`bcm_enet_probe` 里 `ETHCREATEEPONAEVPORT`（`bcmenet_ioctl_compat.c`）创建 `eth5`（4.19 改名 `sfp0`） | 同左（4.19 树） | 把 AE MAC 挂成 netdev、bridge、`ethtool` |
| `rdpa-core`/`rdpa_mw`/`rdpa_gpl`/`bcm_pondrv` | 4.1.45 闭源 Android 版（`rdpa`） | 4.19 既有（4.19 上 `ETHSWPORTCREATE` 建 `wan0` 并自动带 `tm_cfg.egress_tm=us/0`，见 `work/WANCONF.md`） | SerDes/BBH/RNR/TM/QM 数据面、WanType 选择（`WanOEMac=EPONMAC`/`WanRate`）、US TM |
| `pmd`/SerDes | `pon_drv/impl1/pon_drv.c` `wan_serdes_config`（`SERDES_WAN_TYPE_AE`/`AE_2_5G`/`AE_10G`；`pon_drv_epon_init.c`） | 二进制 `pmd.ko` + `wan_serdes_config` 日志 | Eagle PMI / PLL / WAN_TOP 配置 |

### 2.2 已确认 / 已否定结论（带出处）

- **4.1.45 1G AE RX 数字通路已通**（`work/ae-169-report.md`、`ae-status-2026-11-27.md`）：`#169` 接入 `XifInit`：`EPON_TOP.RESET 0x3→0x53`、`XIF_CTL=0x00024083` 后，环回 carrier=1、aligncsqq=5（数字环回 OK）。
- **4.1.45 1G AE TX 卡在 rdpa EPON WAN egress（不是 XIF/XPCS/LIF）**：100 帧 TX 计数 Δ=0；XPCSTX bit5 仍在复位（AE 1G 走 LIF 不走 XPCSTX）。`work/ae-tx-gate-analysis.md` 五个门：
  - G1：wan0 端口对象可能先被 `bcm_enet` 以 `rdpa_wan_gbe` 建好，导致 AE 路径 `rdpa_wan_epon` 建口静默失败；
  - G2：AE 路径没人给 wan0 建/启 US egress_tm（`runner.c:707/814` 仅 GBE/LAN，`AeDriver.c:215-241` 只 enable）；
  - G3：US TM 的 `BB destination` 单字段可能被 GBE EMAC5 覆盖；
  - G4：`xepon` 漏 `rdd_tm_epon_cfg`（1G 走 `epon` 分支，不是该 bug）；
  - G5：LIF 侧（未见异常但未排除）。
  - 判据：`cpu/host tx_stat.tx_ok` 与 `tx_invalid_queue`。
- **4.1.45 2.5G AE 曾跑通**（`work/ae25-plan.md`、`wan-ae25-report`：PING 4/4、iperf 1197/2066 Mbps），走 xepon/2.5G SerDes；但 `rdpa` 无 2500 speed 枚举、PSP 无 "25" 支持，属 hack。
- **4.19 10G AE 完整跑通**（`work/k419-hybrid/SFP-419-BOARD.md`，2026-12-18）：`bcm_enet` + `bcmepon`（AE）+ `pmd` 10G；`WanRate=1010`、`ETH...`？，PING 10/10，iperf3 RX 2.92 Gbps / TX 1.38 Gbps；日志 `wan_serdes_config: SERDES: Wan type: AE_10G → AE_2_5G → AE_10G`（多次重配）、`PON:SERDES:0x0 - Link Up 10 Gbps Full duplex`、`sfp0 carrier=1 speed=10000`；`ETHSWPORTCREATE` 自动建 `wan0` 并配置 `tm_cfg.egress_tm=us/0`（这是 4.1.45 缺的关键一步）。
- **`0xD0D2` 数字环回（PMD DIG_LPBK_CTRL）在 4.1.45/4.19 AE 调通过**（4.19 最终避开了 `0xD0D2`？见 `SFP-419-BOARD`：4.19 直连 SFP+ 不需环回；旧 `ae-10g` 实验用过 `0xD0D2`）。**注意**：4.19 文档把若干 PMD 特定寄存器列为禁用（不要写 vendor 私有 PMD 校准/控制寄存器），只允许在确认位定义后做数字环回诊断；本调研不建议在首轮写任何 PMD 私有寄存器。
- **4.1.45 AE 启动挂死**：历史上 1G AE 建口后 rmmod/重启有挂死与 Oops 记录，故有“AE 建出禁 rmmod”铁律；**至今没有一条“4.1.45 1G AE TX 已通”的后续报告**（11-27 后旧 `work` 里最新的是 4.19 的 10G/2.5G 成功与 12-18 `SFP-419-BOARD.md`）。若后续要查 4.1.45 最新状态，先 `ls -t work/ae* work/k419*` 核对（本次已扫：11-27 之后无 4.1.45 TX 修复报告；4.19 报告覆盖 10G/2.5G）。

### 2.3 对 6.18 的可复用性

- **可复用（作为协议/序列蓝本）**：4.19 的 `pmd`/`bcmepon` 二进制不能加载，但 4.1.45 SDK 的 `AeDriver.c`/`EponMac.c`/`Lif.c`/`Xif.c`/`pon_drv_epon_init.c` 是**闭源源码**（可读不可直接用），可用于核对寄存器序列与状态机；**真正可复制/改编的是 GPL-2.0-or-later 的 `bcm6856_pon_epon.c`/`bcm6856_pon_serdes.c`**（寄存器序列更完整、且有 6856 板实测），以及 6.18 `port/rdpa-core`/`gen-src` 的 GPL rdpa PON 数据面。
- **不可复用（硬阻塞）**：4.1.x/4.19 的 `.ko` 二进制（vermagic 4.x/ABI 不匹配、`bcmepon`/`pmd` 无 6.18 源码/许可）；直接照搬 `bcm6856` 的地址（`0x82dac000`/`0x82d9xxxx`/DMA1/SDMA1）或 `bcm6858_xrdp`（M9）的 8 口 LAN 初始化（不含 PON BBH8）；不能把 M8 的 `xrdp_m3` 的 LAN ring/flow/vport 配置直接套给 PON。

---

## 3. 6.18 可走路线对比

| 路线 | 内容 | 可行性/证据 | 工作量/风险 |
|---|---|---|---|
| **A. 独立 EPON AE netdev（直接操作 LIF/EPON DMA，不依赖 fb/runner/rdpa）** | 自写 MAC 驱动 + 私有 DMA 环 | **不可行**：LIF/EPON 无 host DMA 引擎，RX/TX 必过 BBH_RX/TX_WAN + XRDP（6856/4.1.45 皆如此；`rdp_platform.h` `BBH_ID_PON=8`、`rdp_drv_dma.h` PON 对应 DMA0/SDMA0）；除非自己写 RNR 微码做搬运，那实质是路线 C | 伪捷径，排除 |
| **B. 移植/复用 4.1.45（或 4.19）vendor `bcm_enet`+`rdpa` 栈** | `bcmepon+pmd+rdpa_mw/bcm_pondrv` | **阻塞**：`bcmepon`/`pmd` Proprietary 且只有 4.1/4.19 binary（不能 insmod）；`rdpa-core` 在 6.18 虽已 GPL 化且能编 `rdpa_core_probe.ko`，但缺 AE SerDes/`bcmepon` 上层；且 4.1.45 1G AE TX 本就没通 | 高；除非用户接受用 4.19 内核（不是 M8） |
| **C. PON BBH(8) 作为 6.18 XRDP 栈上的一个端口（推荐）** | 复用 `port/rdpa-core`/gen-src 的 PON 数据面（`data_path_init_fiber` 或手工 BBH_PON+DMA0+RNR/QM）+ GPL `bcm6856-pon` 蓝本的 AE SerDes/EPON 控制 + M8 `xrdp_m3` 的 host ring/netdev 框架 | **可行、全 GPL、6858 原生**：`data_path_init_fiber`/`bbh_rx_pon_init`/`bbh_tx_pon_init`/`runner_fw_3` 已在树内；`xrdp_m3` 已有 `WANBBH_IDX` 映射与 `BBH_ADDRS[8]` 重映射；M8 `m3lan0` 证明 host ring + netdev 路线在本板可工作。缺口即 §1.4 的 1–7 | 中–高（约 M9 一个子项目）；风险集中在 AE SerDes 与 6858 PON 寄存器/中断/DMA 细节 |
| **D. 其它捷径** | ① 用 WAN0-RJ45 或 LAN 口当以太口（已实现，但不是顶部光口）；② 外置 SFP↔以太媒体转换器/拆机飞线；③ 直接跑 4.19 内核 | ① 不满足用户“修 SFP 口”要求；② 非软件方案；③ 脱离 M8 6.18 主线 | 只作兜底说明 |

**推荐：路线 C 的轻量子方案 C2**——“**以 `bcm6856_pon_epon/serdes` + `bcm6856_xrdp` PON 段为蓝本，在 `xrdp_m3`/poc 栈上新增 6858 PON 端口：初始化 EPON AE（LIF/XIF/EPON_TOP）+ BBH_RX/TX_WAN(8) + DMA0/SDMA0 + DSPTCHR VIQ 路由 + RNR/QM（TX 用 fpm→core1 Q7 或 US TM）+ fw3 + host ring + netdev**”。理由：
- 6856 的 `bcm6856_xrdp` 就是在 XRDP 上做 PON WAN 的**现成 GPL 实现**，且已经避开 4.1.45 的 rdpa 端口对象/US TM 坑（TX 走 FPM→core1 Q7，无需 T-CONT/OMCI）；
- 6.18 `xrdp_m3`/gen-src 已有完整 LAN 侧 XRDP/RNR、GBPM/FPM、host ring、netdev 经验，增量最小；
- 与 M8 当前 `m3lan0`（WAN0-RJ45）/`m3lanX` 共用同一驱动/netdev 框架，后续可桥接或独立 zone。

**C1 vs C2**：C1=走完整 `rdpa_init_system_fiber()`/`data_path_init_fiber()` 体系（更接近 stock，复用多，但牵涉 `rdpa_mw` 的 scratchpad/端口对象、US TM、`rdpa_gpl` 多模块依赖，且 `xrdp_m3_probe` 现在没链 `fiber` 符号）；C2=在 `xrdp_m3_probe` 内只接 PON 所需最小路径（`bbh_rx_pon_init` + `bbh_tx_pon_init`/`rdd_tm_epon_cfg` 或手工 BBH_TX_WAN + RNR Q7），先不通 OMCI/PLOAM/T-CONT。**建议先用 1 轮静态核对决定 C1/C2 的接线方式**（§4.2 的 W0 任务）；若 `data_path_init_fiber` 可在 probe 中启用且与 LAN `data_path_init` 共存（两次初始化是否冲突需核 `data_path_init.c` 的静态/全局状态），C1 可减少手工寄存器；否则走 C2。

---

## 4. 推荐最小实现设计（C2）

> 以下均为**建议写域**（当前任务不改码）；实际实施时按 M8 纪律另开任务包、写域互斥、构建后 TFTP 内存启动验证。

### 4.1 建议文件/模块划分

| 模块 | 写域（建议新文件或改动点） | 内容 | 依赖 |
|---|---|---|---|
| WAN/SerDes AE | `port/support/bcm_wan_serdes.c`（+ `bcm_wan_serdes.h` 如需） | 基于 6856 `bcm6856_pon_serdes.c`（GPL）与 4.1.45 `pon_drv_epon_init.c`（对照）：6858 WAN_TOP PMI PLL/SerDes 的 AE 1G(`1000BASE-X`)/10G(`10GBASE-R`)（2.5G 可选）bring-up、速率切换、读状态/链路 lock；扩展 `auto_init` 识别 `EPONMAC`+`WanRate`（或独立 module param 触发）；**不得**默认启用写操作（默认只读 `selftest`/状态） | 需先核 6858 BPCM WAN 时钟位与 WAN_TOP/AE 寄存器映射（4.1.45 AG/手册） |
| EPON MAC/AE 控制 | 新 `port/pon/` 或 `port/support/bcm_pon_epon.c`（建议独立目录 `port/pon/`） | 6858 EPON_TOP/LIF/XIF/XPCSRX 复位、PCS/AE 模式、LLID、FEC、环回、统计、Rx/Tx 使能、link 状态；以 `bcm6856_pon_epon.c` 为蓝本改写寄存器基址/AG | §1.1 地址/AG 头核对；SerDes lock 门控（仿 `epon_top_clk_ready`） |
| PON XRDP 数据面 | 扩展 `port/xrdp/`（`xrdp_m3_probe_main.c`、`xrdp_poc_stubs.c`、`xrdp_m3_netdev.c` 或新 `xrdp_m3_pon.c`；`port/xrdp/gen-src` 构建 flags） | ① 替换 `rdpa_is_epon_ae_mode()` stub；② PON BBH8 映射（已有 `wan_map_ok`）与 PON RX flow/vport；③ `data_path_init_fiber`/`bbh_rx_pon_init`/`bbh_tx_pon_init` 的链接或手工等价；④ PON host RX/TX ring（新 virq/RNR/QM 队列），fpm/Q7 TX（6856 方案）或 US TM；⑤ `sfp0`/`wan_pon0` netdev 与 `ethtool` link | 需先静态核对 C1/C2 接线；GBPM/FPM 资源预算 |
| SFP 在位/I2C | 新 `port/support/bcm_sfp_i2c.c`（GPIO bit-bang）或 DTS `i2c@ff85a800` + 驱动 | 只读 EEPROM 0x50：模块类型/速率/厂商/part number/长度；输出到 sysfs/proc；模块不在位时阻止 AE 初始化 | 需确认 4.19 pinctrl phandle 0x11/0x12 对应 GPIO 与 pinmux 寄存器；若无 pinctrl，用 `bcm_gpio` 直接 bit-bang 前先核引脚已复用为 GPIO |
| 用户态/配置 | `immortalwrt/files/etc/`（若后续需要；本阶段仅设计） | `sfp` hotplug/脚本、bridge/zone、静态 IP 或 DHCP；镜像里 `ethtool`/`i2c-tools` 是否可用需查 | 构建/initramfs 体积（p180 slack 2.9 MB） |

### 4.2 静态前置（W0，无板）：先回答 6 个问题

1. 6858 的 EPON_TOP/LIF/XIF/XPCSRX/XPCS**RX/TX** 物理基址与寄存器定义：在 4.1.45 SDK（`bcmdrivers/broadcom/char/epon/impl2/ag` 或 `shared/opensource` 的 `epon_top_ag.h`、`lif_ag.h`、`xif_ag.h`、`xpcsrx_ag.h`）与 `rdpa-core` 中核对；确认 `0x80140000` 系列。
2. 6858 的 PON DMA：`rdp_drv_dma.c` 中 `DMA0/SDMA0` 物理基址、初始化调用、与 XRDP dispatcher 的绑定；对比 6856 `bcm6856_xrdp_main.c:4260+` 的寄存器序列，列出 6858 需要写的字段。
3. 6858 的 AE SerDes：4.1.45 `pon_drv_epon_init.c` 中 `AE_1_1`/`AE_2_2`/`AE_10_10` 分支对应 6858 的寄存器写（与 6856 `bcm6856_pon_serdes.c` 均为 Eagle ONU10G PMI 派生），确认哪些 PMD 寄存器是“禁写清单”、哪些只读。
4. `data_path_init_fiber` 与 `data_path_init` 是否能在同一启动共存（静态查 `data_path_init.c`/`rdd_*` 的全局状态、fw0..4 下载、dispatcher/QM 初始化顺序）；若不行，C2 手工 PON 路径的最小写集是什么。
5. 6858 的 `bp`/scratchpad：`WanOEMac=EPONMAC`/`WanRate=0101|2525|1010` 如何在本板设置（不改 eMMC，只改 RAM scratchpad？4.19 用 `psptool` 写 `/data/scratchpad`；M8 内存启动时 scratchpad 由 CFE 初始化，需确认可由早期用户态/驱动参数注入）；`RdpaWanType` 是否在 M8 被读/被 enet `auto_init` 使用。
6. 对端与模块：用户当前插的 SFP 模块型号/速率（需读 EEPROM/看丝印，属 E1）；确认 X520-2 当前 `ethtool eth9`（Windows 侧 if27）支持的速率（10G/1G），以及光纤类型（SR/LR/OM3/OM4、LC）与模块是否匹配。

### 4.3 最小实验序列（带外安全；每轮冷启+独立 TAG+postcheck）

| 步 | 实验 | 判据（GO/NO-GO） | 安全边界 |
|---|---|---|---|
| **E0** | 只读：串口看 p140…当前版本日志中 `CFE`/WanType、`/proc/device-tree`、`i2cscan`（如有）/GPIO 状态；只读 0x50 EEPROM（若已有 i2c 工具） | 能读出 EEPROM 0x50 的 `SFF-8472`/`SFF-8079`，模块类型明确（如 `10GBASE-SR` / `1000BASE-X` / PON BOSA） | 不写任何寄存器；不加载任何新 ko |
| **E1** | SFP 在位 → 建 i2c/GPIO 读 0x50（新增位敲 ko 或在 6.18 加节点，只读）；记录模块速率/类型/厂商/Part、TxDis 状态 | EEPROM 0x50 ACK 且解析出类型/速率；对端 X520 与模块匹配（§4.4）；**模块为 PON BOSA/未知 → STOP，不进 AE** | 不写 PMD；不写 eMMC |
| **E2** | BPCM WAN 时钟/复位只读确认（读 PMB 0x10b 状态、EPON_TOP 复位位、SerDes 状态），然后写 WAN_TOP AE 1G（或 10G）初始化 + LIF/XIF/XPCS 复位释放（**只到 link 建立，不发帧**）；读 SerDes PLL lock/link、EPON_TOP/XPCS 状态 | `serdes_pll_lock`、`mac_clocked` 成立；对端 `eth9` link up（1G 或 10G，按模块/配置）；无 synchronous external abort / Oops | 只按已核的 4.1.45/6856 序列写；不写禁用 PMD 私有寄存器；写 0xD0D2 前单独审；一次只试一种速率 |
| **E3** | EPON MAC AE 初始化 + LIF/XIF 使能、LLID/过滤配置（不发业务）；读 EPON/LIF 计数器、统计、错误状态 | 无 abort/Oops；`EPON_TOP` 状态正常；LIF/EPON TX/RX 使能位读回一致；统计计数可读 | 不建 netdev/不桥接；不做 rmmod |
| **E4** | 数据面 RX：BBH_RX_WAN + DMA0/SDMA0 + dispatcher flow → RNR core1 → 新 host RX ring（先 `data_path_init_fiber`/close-loop 或 6856 式手工配置）；对端发 ping/广播或 host 注入测试帧；读 RX ring 描述符/计数 | host ring 收到帧（reason/flow/vport 符合预期，计数增长）；无 fw 异常/卡死；可正常回收（feed/recycle 不回退） | 若多次无帧：停、解包、回退到 C2 最小（先只读计数，不反复重试） |
| **E5** | TX：用 6856 式 fpm→RNR core1 Q7 / BBH_TX_WAN 或 US TM（按 W0 决定）；对端 X520 抓包/回显（ping/ARP） | 对端看到来自 `sfp0` 的帧且双向 ping 通（先 IPv4 静态）；TX 统计 tx_ok 增长、无 invalid_queue/desc 错误 | AE 建出后禁 rmmod；不写 eMMC |
| **E6** | netdev/桥接/路由（`sfp0` 与 LAN1 或独立 zone；`br-lan`/wan）；`ethtool` 链路；iperf3 10G/1G 吞吐；与 LAN/WiFi 共存压测 | `ip link` up、carrier 1、静态/ DHCP 可通 Windows eth9；iperf3 达合理吞吐；30 min 无 Oops；与 WiFi/LAN 并发不崩 | 沿用 M8 的 postcheck/HA/串口纪律；不写 CFE/eMMC |

### 4.4 对端 Intel X520-2 与 SFP 模块（关键约束）

- X520-2 = Intel 82599ES 双口 SFP+ 控制器：**支持 10GBASE-SR/LR/CR（SFP+ DAC/光纤）和 1000BASE-SX/LX（部分模块/驱动支持 1G）**；**不支持 2.5G**。因此：
  - 若顶部插的是 **SFP+ 10G 光模块/DAC**：走 **AE 10G（`AE_10G`，XFI/XPCSRX/RS-FEC 可选；`WanRate=1010`）**，与 4.19 成功用例同类（4.19 用 AE_10G 通 X520 实测 2.92/1.38 Gbps）；首选。
  - 若是 **1000BASE-X SFP**：走 **AE 1G（`AE`，LIF，`0101`）**，但这正是 4.1.45 1G TX 从未跑通的模式；6.18 新实现需重新走通（不过 6856-pon 的 1G EPON/AE 路径与 4.19 10G 路径给了参照）。
  - 若模块是 **GPON/XGS-PON BOSA（PON 光模块）**：不能当以太口，AE 模式对端也不匹配；只能换以太 SFP/SFP+ 模块。
- 光纤：单模 SR/LR 需匹配芯径与距离（X520 10G 常用 10GBASE-SR OM3/OM4 或 LR SMF），检查 Tx/Rx 极性/LC 双工；2 号机侧到 Windows eth9 的物理连接/波长需用户确认。
- 驱动侧：AE 10G 的 RS-FEC 默认打开（6856 `epon_xif_set_rx_fec(true)` 启用 RS(255,223)）；X520 10GBASE-R 默认无需 RS-FEC（除非模块/链路要求），若出现 link 但丢帧需核 FEC 配置（做成一开关）。
- 对端 Windows if27 当前 Disconnected：需 `ethtool`/设备管理器确认 X520 端口允许 10G、驱动为 `ixgbe`/`ixgbevf`（非管理口），且无 Vlan/节能/流控限制。

---

## 5. 未决问题清单、里程碑与建议

### 5.1 未决问题（按优先级）

1. **6858 PON 物理基址/AG**：EPON_TOP/LIF/XIF/XPCSRX/XPCS**TX** 是否确为 `0x80140000` 起、DMA0/SDMA0 的基址、EPON/BBH_WAN 中断路径（PON 是否有独立 IRQ，还是只靠 XRDP RNR/ring IRQ）。
2. **AE SerDes 6858 序列**：6858 `WAN_TOP` 的 PMI 地址/offset、AE 1G/10G 的 PLL/分频/模式设置与 6856 的差异；4.19 `pmd.ko` 日志提到的“AE_10G→AE_2_5G→AE_10G”重配目的是什么（链路自适应还是模块初始化），是否需要复刻。
3. **TX 走 TM 还是 6856 的 Q7 直路**：在 6.18 XRDP 上 `bbh_tx_pon_init` 初始化 US TM 的成本与风险（`rdd_tm_epon_cfg`、`IMAGE_3_US_TM_WAN_EPON_THREAD_NUMBER`、fw3）；6856 的 FPM→core1 Q7 是否依赖 6856 XRDP 私有特性（6858 BBH8 在 WAN 窗口，Q7 路径是否可用需读 6856 `bcm6856_xrdp` 的 RNR core1 配置与 6858 差异）。
4. **`data_path_init_fiber` 与 LAN `data_path_init` 共存**：fw 重下装/RNR core 分配/QM 队列（LAN 已占 queue 等）、GBPM/FPM 资源；以及 `xrdp_m3_probe` 编译 flags（`_CFE_REDUCED_XRDP_`？）。
5. **PON flow/vport/ARL 与 M8 DP3b 的冲突**：flow 289（WAN0）等索引、vport 1..4 已被 LAN/WAN0 占用；PON RX 需要新 flow/vport/ring/IRQ，可能与现有 ARL/SA 学习/auto-reply 冲突（0.50 概率需要改 `xrdp_m3` 表布局）。
6. **SFP I2C**：6.18 6858 的 I2C 控制器/引脚复用方案（bit-bang vs DTS 驱动）；EEPROM 0x50 当前是否可读（4.19 可读、4.1.45 当时无模块）。
7. **scratchpad/WanOEMac**：内存启动时如何设置 `WanOEMac=EPONMAC`（不影响 eMMC）以及 `bcm_enet`/`rdpa_mw` 是否在 M8 启动路径被调用（M8 当前不用 `rdpa_mw`，`xrdp_m3` 直接用 GPL 对象）。
8. **模块与 X520 实际类型/速率**：需用户确认顶部模块/光纤类型（决定先打 1G 还是 10G）。
9. **许可证/合规**：`bcm6856-pon`/`bcm6856_xrdp` 为 GPL-2.0-or-later，可复用但需保留许可头并核实与本仓库 GPL 出口一致；不可在 6.18 加载 4.x `.ko`。

### 5.2 建议里程碑（SFP 赛道，优先插在 M8 收尾之后、M9 之前）

| 里程碑 | 内容 | 预计实验/工作量 | 退出标准 |
|---|---|---|---|
| **SFP-0**（静态，无板） | 完成 §4.2 六问；核 4.1.45 AG/6858 地址与寄存器；定 C1/C2；评审禁用寄存器清单 | 1–2 天（离线） | 设计/写域评审通过，风险清单落档 |
| **SFP-1**（E0/E1） | 上板读 SFP EEPROM/在位/对端 X520 状态（只读） | 1 轮板测（~0.5 天） | 模块类型明确；确定打 1G 或 10G；若 BOSA/不匹配则 STOP 并回报用户 |
| **SFP-2**（E2） | 6858 AE SerDes bring-up（先 10G 若模块支持，否则 1G）+ 只到 link；读状态 | 2–4 轮板测 | 对端 link up，无 abort/Oops；刷新风险表 |
| **SFP-3**（E3/E4） | EPON MAC/LIF/XIF 初始化 + BBH_RX_WAN/DMA0/RNR host RX ring 收到帧 | 3–6 轮 | host RX ring 可稳定收到来自对端的帧并回收 |
| **SFP-4**（E5/E6） | TX 路径 + `sfp0` netdev + IPv4 通；与 LAN1/`m3lan0` 桥接/zone | 3–6 轮 | 双向 ping/iperf 通，无 Oops |
| **SFP-5**（收尾） | 吞吐/长稳/与 WiFi+LAN 并发；回归 M8（0 eMMC、无 WiFi 回退）；文档 | 2–3 轮 | 产出结果/阻塞文档，决定是否并入 M9 |

**先后顺序建议**：
1. **不要阻塞 M8 主线**（M8 剩余：WiFi 收尾/并发、M8 文档收敛、LAN1/WAN0 回归）。SFP 的 SFP-0 可离线做，与 M8 收尾并行。
2. M8 收尾后、M9 大改（多口/2.5G/交换芯片）之前做 **SFP-1/SFP-2**：这两步只碰 WAN/SerDes 与只读 I2C，不依赖 M9 新架构；且能最快回答用户“到底能用哪种速率/模块”。
3. **SFP-3 必须在 XRDP LAN 数据面稳定后再做**（PON 要新 flow/vport/ring/IRQ，与 LAN 的 DP3b/队列布局强相关）；同时可参考 6856-pon 的“PON 端口与 LAN 共存”配置。
4. **与数据面/多口任务（M9）并行但写域分离**：PON（BBH8）与 LAN（BBH0–7）硬件独立；若 M9 计划重构 XRDP 驱动为多口通用框架，可把 SFP 端口作为该框架的一个 `port` 类型，而不是在 M8 `xrdp_m3` 上重复堆；建议 M9 设计阶段把 `PORT_TYPE_PON` 预留（flow/vport/IRQ/GBPM 预算），SFP-0 产出输入给 M9。

### 5.3 对用户的直接回答（摘要）

- 顶部光口**目前（M8 6.18 栈）还不能当以太口**：缺少 AE SerDes 与 EPON MAC 驱动，以及 PON 数据面适配；硬件是支持的（同一块板用 4.19 跑通过 10G AE）。
- 目标“通到 Windows 以太网 9（X520-2 10G）”最现实的是 **AE 10G**（首选，4.19 已证实同硬件可到 ~3 Gbps 接收）或 **AE 1G**（若模块是 1000BASE-X；4.1.45 的 1G TX 历史未通，需重走）；**2.5G 不支持 X520**。
- 最小第一步很便宜且只读：**读 SFP EEPROM 0x50 确认模块类型/速率**；请确认顶部当前插的模块型号（SFP+ 10G 光/DAC？1000BASE-X？还是 GPON BOSA？）与光纤类型，这决定是继续推进 10G 还是 1G。若模块是 PON BOSA，则需要换以太 SFP/SFP+ 模块。
- 预计 SFP-1（只读确认）1 轮板测即可给出 GO/NO-GO；SFP-2（AE link）约 2–4 轮；完整 RX/TX/netdev（SFP-3/4）属较大的 M9 子项目，建议在 M8 收尾后单独立项，不挤占 WiFi/LAN 数据面收尾时间。

---

## 6. 证据速查（file:line / 日志）

- 6.18 已有 PON 数据面：`port/rdpa-core/rdp_subsystem/data_path_init.c:2347`；`port/xrdp/gen-src/rdp_subsystem/data_path_init.c:2357`（`bbh_rx_pon_init:580`、`bbh_tx_pon_init:834`）；`runner_fw_3.c`。
- 6.18 已编出的 PON 符号：`port/rdpa-core/rdpa_core_probe.ko`（15.5 MB）`nm` 含 `system_data_path_init_fiber`、`rdpa_is_epon_ae_mode`、`_rdpa_epon_mode_get`；`xrdp_m3_probe.ko`（1.66 MB）无 `data_path_init_fiber`；`port/xrdp/xrdp_poc_stubs.c:45` stub。
- WAN BBH 映射钩子：`port/xrdp/xrdp_m3_probe_main.c:1467,1470,1577-1619,5961`。
- WanType/scratchpad 解析：`port/rdpa_gpl/bcm_rdpa_mw_sys_init.c:371,409-430,582-651`；`port/support/bcm_wan_serdes.c:722-723`。
- 6.18 AE 口 ioctl 框架：`port/enet/bcmenet_ioctl_compat.c:206-300,878-882`；`MAC_IF_XGAE_SERDES` 见 `port/enet/bp_parsing.c:258,636`。
- 6856 GPL 蓝本：`vendor/crysister/bcm685xx-packages/bcm6856-pon/kmod/bcm6856_pon_epon.c:1-...`（头：Hardware 0x82dac000，EPON_TOP/EPN/LIF/NCO/XIF/XPCSRX/XPCSTX 偏移；`epon_top_clk_ready()` 需 clock+pll lock）；`bcm6856_pon_serdes.c`（头：WAN_TOP 0x82db2000 纯 PMI；SPDX GPL-2.0-or-later）；`bcm6856_xrdp_main.c`（`bcm6856_xrdp_pon_configure` L4210、`bcm6856_xrdp_pon_xmit_raw` L4850、DMA1/SDMA1 L4260+、`bcm6856_pon_rx_intercept` L1357）；`bcm6856-tianyi-tewa-1108v.dts:239-277`（pon 节点）。
- 6.18 缺失 I2C：`immortalwrt/target/linux/bcm6858/patches-6.18/700-arm64-dts-bcmbca-add-bgw320-505.patch`（仅 reserved-memory/memory）；旧 4.19 DTS：`bgw-cfe/work/k419-hybrid/dts/vendor-3175.dts:229-250,377-383,826-831`（i2c0/i2c1/引脚复用）。
- 旧 AE 证据：`bgw-cfe/work/ae-status-2026-11-27.md`、`ae-169-report.md`、`ae-tx-gate-analysis.md`、`ae-25g-plan.md`、`wan-ae25-report`、`wan-mode-wan-ae.md`；4.19：`bgw-cfe/work/k419-hybrid/SFP-419-BOARD.md`（10G 2.92/1.38 Gbps）、`WANCONF.md`（`ETHSWPORTCREATE`→`wan0` + `egress_tm=us/0`）；4.1.45 闭源源：`work/sdk-build-41/bcmdrivers/broadcom/char/epon/impl2/{AeDriver.c,EponMac.c,Lif.c,Xif.c,PonManager.c}`、`pon_drv/impl1/{pon_drv.c,pon_drv_epon_init.c,pon_drv_serdes_util.h}`。
- M8 现状：`docs/plans/M8-wan-baseline.md:19,25-27,41`、`M8-WRAPUP.md:24,49-50`、`M8-PLAN.md:28,58`、`M9-stage3-port-map.md:148,209`、`M9-stage2-rnr-bbh-design.md:93,96,118,119,202`。
- `port/support/bcm_pmc.c:52-63,294-295`（WAN/EPON/GPON 复位 PMB 0x10b；不释放会 external abort）；`bcm_gbpm.c:415-422`；`port/rdpa-core/rdp_subsystem/rdp_drv_dma.h:57-100`（6858 PON 用 DMA0/SDMA0）。
- 旧 4.19 `bcmepon.ko` 二进制补丁/blobs 结论：`work/k419-hybrid.md`（`phy_dev_t` ABI 8B 差、`pmd`/`bcmepon` 厂商 4.19 二进制、两处 NOP `[bcmepon+0x37a54]`/`[bcmepon+0x37bdc]`），仅 4.19 参考，不可用于 6.18。
- **数据面专项跟进**：4.19 AE 全链路、BBH_PON/EPN/LIF、4.19 RDPS 配置清单、M8 方案 A/B/C 与 A′ 最小实现/改动清单/验证顺序/风险，见 [`M8-sfp-datapath-recon.md`](M8-sfp-datapath-recon.md)。（注：该文档 `nm` 实测当前 `port/xrdp/xrdp_m3_probe.ko` 已含 `data_path_init_fiber`（T 0x12248），与上面第 240 行旧记录不同，以 `nm` 为准。）
