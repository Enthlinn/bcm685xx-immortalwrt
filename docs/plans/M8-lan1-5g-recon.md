# M8-LAN1(5G) 侦查：port4 XFI / BCM54991L / 2.5G 在 6.18 主线上的现状与路线

- 日期：2026-12-30
- 性质：只读静态调研（未上板、未改源码、未构建）
- 目标：外壳 **LAN1(5G)**（用户已接网线）打通前的现状、依赖、最小路线与只读实测清单
- 关联：`docs/plans/m9-multiport-recon.md`（§5.2 port4 条目）、`port/xrdp/analysis/m8-enet-eval.md`（enet 路线 B 评估）、`docs/plans/M9-WRAPUP.md:48,87`

## 0. 结论先行

1. **硬件身份确定**：外壳 LAN1(5G) = lport **port4**（XFI，外部 **BCM54991L**，MDIO C45 addr 30=`0x1e`，XLMAC 第二 block `lport+0x2000`，BBH_TX4 `0x82d10000`，BBH_RX4 `0x82d12000`，QM q**160**（B0 交换），RX flow **295**，vport 4）。证据：`port/support/boardparms.c:1616`（`0x1e|MAC_IF_XFI|PHY_EXTERNAL|PHY_INTEGRATED_VALID`，注释 eth1）；`port/enet/UNIMAC-FEASIBILITY.md:46`；`port/drivers/lport/lport_drv.c:106-150`；flow 295=`289+2*(4-1)`（`docs/plans/m9-multiport-recon.md` §2.1/§5.1）；`q160`（`M9-WRAPUP.md:48`，`schedq idx = q-160`，`bcm6858_xrdp_main.c:2287`）。
2. **M9 主线现状**：`bcm6858_xrdp_main.c` **完全没有** XFI/serdes/C45/外部 PHY 支持——只有 C22 MDIO（`bcm6858_xrdp_main.c:87-108,520-592`）、`lan_ports` 掩码写死 `& 0xe`（`:711-735`）、端口表只有 port1–3（`:689-693`）、XLMAC MODE 硬编码 1000M（`:2237-2240`）、`bbh-rx` 只映射 0x2000（DTS:316-327，`bcm6858_xrdp_main.c:6502`）。DTS 只列 `port@1`（`dts/bcm96858-bgw320-505.dts:341-352`），`02_network` 只建 eth0..2。
3. **可复用代码不在 M9 树里，但本仓库有完整 GPL 源**：`port/drivers/`（lport mux/msbus/serdes/merlin/phy_ext3/bcm54991 固件）已编成 `bcm_lport_phys.ko`（2,970,512 B，含 **EXT3 驱动 + `blackfin_b0_firmware` + `lport_mdio45_rd/wr` + `lport_serdes_*`**，导出 94 个符号）；`port/enet/`（`enet.c`、`bp_parsing.c`、`phy_bp_parsing_6858.c`）已证明在 6.18 **真机**能加载 EXT3 固件并跑 port4（`port/owrt-test/logs/board-p65.log:1002,1096-1113,1275-1279`）。
4. **6.18 xrdp 树内唯一相关但不可用的代码**：`.../bcm6856_xrdp/bcm6856_serdes.c` 与 `bcm6856_mdio5.c` 是 **6856**（SGMIIPLUS2 内部 MDIO6、YT8821/RTL8221B 0x1e/0x1f）专用，不编译进 `bcm6858_xrdp.o`（`bcm6856_xrdp/Makefile:10-15`）。
5. **上电/固件链**：port4 要先过 **LPORT 4 口 mux（`GPORT_SEL_4=1` SERDES、`P4_MODE=1` XGMII → LPORT_CNTRL=0x210，当前驱动已按 CFE 值写回）→ Merlin XFI lane（core0 lane1，`serdes_access.c:483-484`）→ BCM54991L C45 识别（`0x3590:0x5085`）→ Blackfin B0 固件上传（`bcm54991_b0_firmware.h`，294720 B / 73680 words）→ 关 EEE → PHY 配置/链路 → XLMAC4（10G XGMII）+ BBH_TX4/RX4 + q160 + flow295 + vport4**。**注意**：CFE 在 p180d/p65 里上传 54991L 固件**是超时的**（`board-p180d.log:495-499` `0x8014`/`0x8009`），只有 Linux enet 的 EXT3 驱动在 p65 成功（`board-p65.log:1096-1113,1275-1279`）——所以“stock CFE 已把 port4 起好”没有证据，不能假设。
6. **推荐顺序**：先 **C（只读核对现场态，成本最低：LPORT_CNTRL=0x210？XLMAC4 寄存器？BBH_TX4/RX4/q160/flow295 现状？400d 速率？）**；C 之后按现场答案选：
   - 若 CFE 已把 SerDes+PHY 链起（XLMAC4/BBH_TX4 有值、400d 报 2.5G link）：走 **B（只补 M9 驱动的 port4 参数化 + C22/C45 读 PHY + XFI MAC 配置 + netdev，不碰固件）**，工作量小（1–2 天级）。
   - 若 PHY 链没起（400d 无 link、C45 ID ERR、LPORT_CNTRL 不是 0x210）：必须走 **A（把 `port/drivers/phys/phy_drv_ext3.c` + `lport_serdes/serdes_access/merlin_direct_access` 纳入 xrdp 线的 bring-up 路径）**，中-高工作量，且要解决 `bcm_lport_phys.ko` 未导出 `lport_serdes_init/lport_mux_init/lport_reinit_driver` 的问题。
   - 应急后备：enet p65 镜像（`port/xrdp/analysis/m8-enet-eval.md` §0/§5），可在需要 2.5G 立即出网口时临时交付，不作长期主线。

## 1. 现状：6.18 xrdp 树与仓库中可复用的代码

### 1.1 M9 主线（`work/m9-build/owrt-crysister`，HEAD `d9559e98`/`587f1bc0`）

| 项 | 现状 | 证据 |
|---|---|---|
| 驱动范围 | 6858 xrdp 驱动仅 `bcm6858_xrdp_main.c`（6635 行）；6856 的 `bcm6856_serdes.c`/`bcm6856_mdio5.c` 不参与 6858 编译 | `bcm6856_xrdp/Makefile:10-15` |
| SerDes/XFI/C45 | `grep ext3|54991|serdes|xfi|port4|GPORT_SEL_4|P4_MODE` 在 6858 主驱动 0 命中 | `bcm6858_xrdp_main.c` 全文 |
| MDIO | 仅 C22：`MDIO_CMD` busy/op/phy/reg/data，`MDIO_CFG` 有 `clause` bit 但代码从不置 1 | `bcm6858_xrdp_main.c:79-108,520-592` |
| LPORT_CTRL | 写回 CFE 值 `0x210`（`bit4 GPORT_SEL_4=1` + `bit9 P4_MODE=1`，**天然就是 XFI/SERDES 选择**）；stage3 只清 port1 的 bit1/bit8，不动 bit4/bit9 | `:81-85,556-575,2124-2250` |
| 端口表 | 只有 `port 1/2/3`（lport_idx=1/2/3, q=161/162/163, flow=289/291/293, PHY 2/3/4） | `:676-693` |
| `lan_ports` | 默认 `0xe`，且 `bcm6858_mp_mask()` 用 `lan_ports & 0xe` 硬掩码，**bit4 会被裁掉** | `:277-279,711-735` |
| XLMAC 基址 | 已通用：`lport + (port&3)*0x400 + (port>=4 ? 0x2000 : 0)` | `:2044-2051` |
| BBH_TX | `bbh_tx_all` 用 `devm_ioremap(0x82d00000, 0x20000)`，覆盖 inst 0..7（inst4=0x82d10000） | `:1993-1995,6500-6501` |
| BBH_RX | 只映射 DTS `bbh-rx` 的 **0x2000**（只到 BBH_RX0），**port4 的 BBH_RX4=0x82d12000 未映射** | `:3894,6502`；DTS `:320-322` |
| XLMAC 速率 | `stage3_port` 把 XLMAC `MODE` 硬编码 1000M（`(r&~(7<<4))|(2<<4)`），无 `mac_speed_from_phy` | `:2237-2240` |
| DTS | 只描述 `mdio/phy1@2` 和 `ports/port@1`（label lan1） | `dts/bcm96858-bgw320-505.dts:316-352` |
| board.d | `02_network` 按 `eth0..2` 组 br-lan；`99-bgw320-lan-ip` 设 192.168.1.77/24 | `base-files/etc/board.d/02_network:12-22` |
| PHY 固件加载 | 无；`phy_init=0` 跳过的正是 EXT3 固件上传 | `M8-WRAPUP.md`；`board-p140b.log:1208` |

### 1.2 仓库中可直接复用的源（`port/drivers/` 与 `port/enet/`）

- `port/drivers/lport/lport_drv.c`：port0/4 的 XFI mux、`lport_mux_init`（`:361-418`，写 `LPORT_CNTRL` 的 `GPORT_SEL_0..7`、`P0_MODE`/`P4_MODE`）、`msbus_init`（`:299-340`，XFI 写 `xgmii_rst=0` 与 `p4_weight=2`）、`xlmac_init`（`:255-280`，`PORT_XFI` 走 10G XGMII 模式）、`lport_reinit_driver`（`:738-775`，顺序 mux→msbus→serdes）、`lport_init_driver`（`:777+`）。
- `port/drivers/lport/serdes_access.c:477-560 lport_serdes_init`：`merlin_core_init(VCO 103125 MHz for XFI)` + `merlin_lane_init(lane, mux)`；port4 → **core0 lane1**（`port_2_lane_idx[] = {0,1,2,3,1,2,3,0}`，注释 `:483-486`）。
- `port/drivers/lport/merlin_direct_access.c`：`merlin_direct_microcode_load`（`:83`）、`merlin_direct_core_init`（`:142`，XFI 用 VCO 103125 分支写 `0x1 lane 0xd0b3/...`、`0x3 lane 0x9100...`）、`merlin_direct_lane_init`（`:232`，XFI 写 `0x3 lane 0xc30b`：`SW_actual_speed_force_en=1`、`speed=0xf`；`0xc450` lpi_enable；`0xc457 rx_rstb_lane`；`0xc433 enable_tx_lane/tx_rstb_lane`；`0x1:0xd081` `ln_dp_s_rstb`）；`lport_serdes_drv_register`（`:673`，**只在 `#ifndef MODULE` 的 `postcore_initcall` 里调，模块形态不自动跑**，`lport_drv.c:777+` 显式调用）。
- `port/drivers/lport/ag/BCM6858_A0_LPORT_AG.h:2548`：`LPORT_CNTRL` 位定义（bit0-7 `GPORT_SEL_0..7`，1=SERDES；bit8 `P0_MODE`；bit9 `P4_MODE`）。
- `port/drivers/phys/phy_drv_ext3.c`：`_phy_init`（`:1168-1243`，先关 EEE 再按 `blackfin_b0_firmware` 上传 54991L 固件并等待完成）、`_phy_read_status`（`:865-926`）、`_phy_cfg`（`:3400-3570`）、`_phy_drv_init`（`:3610-3624`）；模块参数 `bgw_lport_phy_init`（`:276` 默认 0）、`bgw_bf_order`（`:1398` 默认 3 = vendor `load_5499x`）、`bgw_bf_skipreset`（`:290`）、`bgw_bf_upaddr_mode`（`:1463` 默认 1）。
- `port/drivers/phys/phy_bp_parsing_6858.c:99-161`：BGW 补丁，`XFI/PHY_EXTERNAL` → `EXT3`（默认 boardparms `XGAE_SERDES` 会落 UNKNOWN，所以 BGW320-505 的 `bp_ulPhyId4=0x1e|MAC_IF_XFI|PHY_EXTERNAL` 是对的）；`:163-226` `bp_parse_mac_priv`：XFI/XGAE → `PORT_XFI`。
- `port/drivers/phys/bcm54991_b0_firmware.h`：B0 固件表（Blackfin B0 v01-00-12-2019-06-06，294720 B / 73680 words，`board-p65.log:1102`）。
- `port/drivers/phys/phy_drv_lport_serdes.c`：`_phy_read_status` 读 `lport_get_port_status(port)`（port_up/rate），`_phy_init` 空。
- `port/drivers/phys/phy_drv_ext3.c:78-79` 与 `port/enet/enet.c:97-122`：EXT3 固件编入模块，不需要 rootfs 固件文件。
- `port/enet/enet.c:97-122,181-222,227-250`：`bgw_ext3_xfi10g` 系列把口配成 **XLMAC1_0 10G 模式**、按 EXT3 速率 `set_mac_cfg_by_phy`、并记录 **EEE 不关时 2.5G 会掉线**（注释称“EEE 禁用 → ping 0%、0 flap”）。
- `port/enet/bp_parsing.c:203-237,264-330`：`bgw_lport_phy`（`port:mdio_addr:xfi|hsgmii|sgmii[:max_mbps][:c45]`，示例 `bgw_lport_phy=4:30:xfi`）与 `bgw_lport_phy_init`（0=路径 A 假设 CFE 已配好、1=完整 EXT3 序列）参数。
- `port/enet/UNIMAC-FEASIBILITY.md:46`：`bp_ulPortMap=0x1f`、port4=外部 BCM54991L XFI、LPORT pinmux GPIO 98/99（`port/support/bp_funcs.c:1163-1164`）。

### 1.3 哪些是 CFE / enet 路线专用

- **CFE 专用**：`board-p180d.log`/`board-p65.log` 的 `XRDP INIT`/`MDIO! MSBUS! SERDES! XLMAC! QGPHY! RGMII! LED!` 与 `Detecting BCM848xx PHYS` 流程、`Loading firmware into detected phys` 超时（`:456-501`）。这些是 CFE 内部实现，xrdp 驱动不能调用。
- **enet 专用（6.18 xrdp 线不可直接用）**：`port/enet/enet.c`、`bp_parsing.c`、`port/rdpa-core`、`port/rdpa_gpl` 和它们依赖的 `bcm_lport_phys` 导出符号。`bcm_enet_probe.ko` 是外部模块（`immortalwrt/package/kernel/bcm6858-drivers/Makefile:19-64`），而 M9 的 `bcm6858_xrdp` 是 in-tree 模块（`bcm6856_xrdp/Makefile:14-15`），两者符号解析域不同：**in-tree 驱动不能直接调用 `bcm_lport_phys.ko` 的非内核符号**。
- **xrdp 线可取用的源**：`port/drivers/lport/{lport_drv.c,serdes_access.c,merlin_direct_access.c,lport_mdio.c}`、`port/drivers/phys/{phy_drv_ext3.c,phy_bp_parsing_6858.c,bcm54991_b0_firmware.h}` —— 都是 GPL 源，可抽成 xrdp 驱动内的一组 helper（或一个配套 `.ko`），但不依赖 RDPA/BDMF（`lport_drv.c` 只依赖 AG 头、`lport_serdes.c`、`bus_drv_6858.c` 的 MDIO 访问）。
- **`bcm_lport_phys.ko` 可导出 vs 不可用**：导出 94 个符号含 `lport_mdio45_rd/wr`、`lport_serdes_lane_of_port`、`lport_serdes_get/set_txfir`、`bgw_lport_phy_init`、`phy_drivers_init`、`phy_dev_add`、`bp_parse_phy_dev/mac_dev`、`mac_drivers_init`；**未导出** `lport_reinit_driver`、`lport_mux_init`、`lport_serdes_init`、`lport_init_driver`（`bcm_lport_phys.ko` 符号表实测）。所以“直接加载它 + 调被导出的 mdio45”可行于只读探测，但完整 XFI bring-up 仍要拿源码。

## 2. XFI/2.5G 上电与 PHY 固件加载链

### 2.1 上电/配置顺序（由 `port/drivers` 与 `port/enet` 推得）

1. **LPORT mux（port4）**：`LPORT_CNTRL` = `GPORT_SEL_4`(bit4)=1（SERDES）+ `P4_MODE`(bit9)=1（XGMII）→ **0x210**。M9 驱动已经在 `bcm6858_mdio_hw_init()` 里“不是 0x210 就写 0x210”（`bcm6858_xrdp_main.c:556-575`）；stage3 只清 port1 的 bit1/bit8（`:2124-2250`），所以**只要 CFE 与驱动保留 0x210，mux 已是 XFI**。
2. **Merlin SerDes（XLMAC1 block 的 XFI lane）**：core0、lane1（`serdes_access.c:483-484`），`VCO=103125 MHz`（XFI）→ 载入 Merlin 微码（`merlin_direct_microcode_load`）+ core init + lane init（`0xc30b` 强制速度 0xf、`0xc457` rx_rstb、`0xc433` tx_lane/tx_rstb、`0xc450` lpi_enable、`0xd081` lane reset）。调用者：`lport_reinit_driver()`（`lport_drv.c:738-775`，顺序 mux→msbus→serdes），在 enet 线由 `lport_init_driver()`（`lport_drv.c:777+`）先 `lport_serdes_drv_register()` 再触发。
3. **MSBUS**：XFI 口 `xgmii_rx_rst=0`、`xgmii_tx_rst=0`、`p4_weight=2`（`lport_drv.c:299-340`）。
4. **BCM54991L 识别（C45）**：MDIO addr 30（`0x1e`），Clause 45 devad 1/2/3/4；上电后读 ID 期待 `0x3590:0x5085`（`board-p65.log:1096`）。M9 驱动的 MDIO CMD/CFG 布局有 `clause` 位（`:98-102`）但无 C45 例程 → 需新增两相 C45 读（同 `lport_mdio.c` 的 `lport_mdio45_rd/wr` 做法：CFG.clause=1，先写 reg0 的 devad/reg，再读/写 reg1 数据）。
5. **EXT3 固件上传（Blackfin B0）**：`_phy_init` → `_firmware_load_blackfin`（`phy_drv_ext3.c:1168-1243`，`bcm54991_b0_firmware.h` 294720 B）→ 默认 `bgw_bf_order=3` 走 vendor `load_5499x` 硬编码序列（`:1398`、`:1463` `bgw_bf_upaddr_mode=1` 用真实 addr 0x1e + devad 0x01）；握手/轮询走 EXT3 私有寄存器（`0x4037` 等，见 `:3400-3625`）。p65 日志实证：`:1099-1102` 固件打印、`:1111` `EXT3-PARAM: order=3 ... skipreset=0 phy_init=0`、`:1275-1279` `EXT3-CMD 0x8017/0x8001/0x802e/0x8008/0x8009 status=0x0004 polls=0 -> PASS`。
   - **注意矛盾**：p65 命令行是 `phy_init=0`（`board-p65.log:1111`），但 `phy_drv_ext3.c::_phy_init` 里没有 `bgw_lport_phy_init` 分支（只在注释 :270 与打印 :2722/:3470 出现）。说明 p65 的固件上传是**另一条路径**（`phy_drv_init` 里 `v_load_5499x` 或 `_phy_drv_init` 无条件 path）触发——**A/B 路线前必须把 `phy_drv_ext3.c` 的 `_phy_init` / `_firmware_load_blackfin` 读透并实测**（列为未决 #2）。
6. **PHY 配置/链路**：`_phy_read_status`（`phy_drv_ext3.c:865-926`）读 link/speed；2.5G 需 **关闭 EEE**（`phy_drv_ext3.c:1168-1180`：写 `0x8000`、等 500us、写 `1`；`enet.c:97-122` 注释说未关 EEE 时 2.5G 会掉）。速率→MAC 映射由 `set_mac_cfg_by_phy`（`enet.c:181-222`）与 `lport_speed_to_xlmac`（`lport_drv.c:153-178`，含 2500 条目）处理。
7. **MAC（XLMAC4，`lport+0x2000`）**：`lport_drv.c:255-280 xlmac_init` 对 `PORT_XFI` 按 **10G XGMII** 模式配（`ag_drv_lport_xlmac_mode_set(port, 10G, 0, 0)`）；`rx_ctrl.strip_crc`、`tx_threshold`、`soft_reset` 同期。**M9 驱动当前的 SM 硬编码 1000M 必须改成按 PHY 速率（或 XFI 固定 10G MAC）**。
8. **队列/端口数据面**：BBH_TX4 `0x82d10000`（`bbh_tx_all` 已映射 0x20000，`bcm6858_xrdp_main.c:6500-6501`；inst4 通过 `bcm6858_bbh_tx_inst` 可寻址 `:2037-2043`）；BBH_RX4 `0x82d12000`（**未映射**，需扩 DTS `bbh-rx` 到 0x20000 或单独 reg）；DS/QM **q160**（落在 QM 已配的 160..255 组内，`QCFG=0x00ff00a0`，`first_queue_mapping(0x2a95)=0xa0`，M9 已有 `BCM6858_S2_6B_FIRST_Q=160` `:1591`，`schedq idx=q-160=0` `:2287`）；RX flow `295`（RX_FLOW[295]=0x2000 → vport4，`docs/plans/m9-multiport-recon.md` §5.1）；CPU ring 复用现有 TX 环（所有口共用 `first_level_q`，见 `m9-multiport-recon.md` §3 结论）。

### 2.2 上电链里 M9 主线缺的环节

| 环节 | M9 现状 | 缺什么 |
|---|---|---|
| LPORT_CNTRL 0x210 | ✅ 驱动写回 | 无 |
| Merlin lane/core（port4） | ❌ | `lport_serdes_init` 等（在 `port/drivers`，未进 xrdp 树、`bcm_lport_phys` 未导出） |
| MSBUS/XLMAC XFI 模式 | ❌（MODE 1000M 硬编码） | `xlmac_init` 的 XFI/10G 路径或按速配 |
| C45 访问 PHY 0x1e | ❌（仅 C22） | `mdio45` helper（可参考 `lport_mdio.c` / `bcm6858_xrdp_main.c:87-108`） |
| EXT3 固件上传/EEE | ❌ | `phy_drv_ext3.c` + `bcm54991_b0_firmware.h`（约 3.5k 行 + 固件表） |
| BBH_RX4 映射 | ❌（0x2000） | DTS `bbh-rx` 0x2000→0x20000（或加 reg `bbh-rx4`） |
| 端口表/掩码/DTS/board.d | ❌（port1–3） | 参数化 + port4 表项 + `lan_ports & 0x1e` + `port@4` + 接口 |
| 2.5G 速率/ZLMAC | ❌ | `mac_speed_from_phy(2500)`、XLMAC MODE 对应位、EEE |

## 3. 三条路线

### 路线 C：只做 PHY link 检测（先做，最低风险）

- **做法**：不在主线改驱动，先上一个只读/轻探测工具（或 `bcm_lport_phys.ko` 的 `lport_mdio45_rd` 已导出，可写一个最小 `insmod` 测试模块）读：
  - LPORT_CNTRL（`0x8013c000`）=? 0x210
  - XLMAC4 CTRL/MODE/...（`0x8013a000` 起，`lport+0x2000`）
  - BBH_TX4（`0x82d10000`）/BBH_RX4（`0x82d12000`）寄存器
  - C45 读 PHY ID（`0x1e` devad 1 reg 2/3 → 期待 `0x3590:0x5085`）、MDIO 400d 状态/速率（2.5G bit）
  - 如果现 kernel 有 `bcm_lport_phys.ko` 已加载，直接用其导出 `lport_mdio45_rd(30, devad, reg)`（`lport_mdio.c`）而无需自己写 C45 时序。
- **风险**：低（仅 MDIO CMD 写 + 寄存器读；不要动 LPORT_CNTRL/serdes/BBH 配置）。仍属“被控探测”，**C45 读会写 MDIO CMD 寄存器**，严格只读只能读 `lport+0x4000` 与宏观看 MAC/BBH 寄存器。
- **判据与后续选择**：若 400d 已 link 2.5G / C45 ID 正常 → 直接 B；若 ID ERR/无 link → 需要 A。

### 路线 B：让 XFI 以 2.5G 起并接 m3lan1 风格 netdev（中工作量）

前提：CFE/已加载的 enet 轮次已把 SerDes+PHY 链起，或 `phy_drv_ext3` 的初始化单独可控。

- 代码改动（写域）：
  1. `bcm6858_xrdp_main.c`：`mp_port` 表加 port4 项（`{4,4,4,160,295,0x1e}`，需扩展 `first_q` 允许 160 及 `is_xfi/c45` 标记）；`bcm6858_mp_mask()` 掩码 `0xe`→`0x1e`；`bcm6858_mp_mac()` 给 XLMAC4 的 MAC（`mp_mac_base` 表当前只 6 字节，port4 用了重复 MAC，注意冲突）; `stage3_port` 去掉 SM 1000M 硬编码（按 `port==4` 设 XFI/10G 或按 PHY 速率）；`stage3` 循环纳入 port4；新增 `bcm6858_mdio45_rd/wr`（基于现有 MDIO CMD/CFG，CFG.clause=1，两相）；`phy link_work` 对 port4 读 C45 link/speed（或 C22/EXT3 私有状态寄存器）。
  2. XFI MAC：用 `lport_drv.c:255-280` 等价序列（`PORT_XFI`→XGMII 10G）配置 XLMAC4；若需 Merlin serdes 已起而不重配，仅写 XLMAC4 MODE/CTRL。
  3. `BBH_TX4`：`bbh_tx_all` 已映射；`bbh_rx4` 需新映射：DTS `bbh-rx` size `0x2000→0x20000`（`dts/bcm96858-bgw320-505.dts:320-322`）+ 驱动 `bcm6858_bbh_rx_inst()` 按 `(0x82d02000 + port*0x4000)` 取基址（现有 `bcm6858_xrdp_main.c:3894` 仅 1 个 stride 宏）。
  4. DTS：`ports` 加 `port@4 { reg=<4>; label="lan1_5g"; phy-handle=<&phy4>; phy-mode="xfi"; }` 与 `mdio` 下 `ethernet-phy@30 { reg=<30>; }`（或按 10/100/1000/2500 用 fixed-link 到 XLMAC4）；`board.d/02_network` 把新 netdev 加入 `br-lan` 或单独 `lan1_5g`（eth0..2 是现有 1G 三口的 netdev 名，新口由驱动按顺序会是 eth3；具体名字由 `bcm6858_mp_*` 决定，需在 B 实施时确认）。
  5. 若 B 里需要自己拉 PHY 固件 → 就变成 A 的一部分。
- **风险**：中。写 XLMAC4/BBH_RX4 对应端口寄存器（BBH_RX4 是 port4 专属，写错越界可能总线错——参考 p50 的 QM 外部 abort 教训 `board-p50.log`）；C45 时序（clause 位、op 编码、busy 轮询、RC 位）需与新 MDIO 代码一致，否则 PHY 读超时；EEE 未关时 2.5G 掉线；port4 共用 TX 环，`first_level_q=160` 要避免与现有 q161 冲突（`m9-multiport-recon.md` §3：每口 `first_level_q` 独立，q160 位于 QM group 0 起点，DS `schedq[0]` 目前是否被占需确认）。

### 路线 A：复用/移植 enet 的 EXT3 + serdes（中-高工作量，若 B 的前提不成立）

- 把 `port/drivers/lport/{lport_drv.c,serdes_access.c,merlin_direct_access.c,lport_mdio.c,bus_drv_6858.c}` 与 `port/drivers/phys/{phy_drv_ext3.c,phy_bp_parsing_6858.c,bcm54991_b0_firmware.h,phy_drv_lport_serdes.c}` 在 xrdp 树内编成附带 helper（或外部 `bcm_serdes_xfi.ko` 由驱动调用其导出 `xfi_bringup(port=4)`），按 `lport_reinit_driver(port4_only)` → `lport_serdes_init`（core0 lane1）→ C45 识别 → `_firmware_load_blackfin`（Blackfin B0；关 EEE）→ `phy link` 的顺序跑；再叠加 B 的 netdev/队列部分。
- **难点**：`bcm_lport_phys` 把 `lport_serdes_init/lport_mux_init/lport_reinit_driver` 设为非导出，且几处全局状态（`local_lport_cfg`、`g_lport_serdes_ctx`）与 `lport_serdes_drv_register` 的 `postcore_initcall` 条件编译（`merlin_direct_access.c:683-692`）要处理；`phy_drv_ext3.c` 的模块参数（`bgw_bf_order=3`、`bgw_lport_phy_init=0`）与 `_phy_init` 里的分支（见未决 #2）要理清；XLMAC XFI 10G、EEE 关闭、2500 映射要实测。
- **风险**：高（时间）。但这是**唯一能不完全依赖 CFE**的路径；若现场 CFE 已经让 PHY 起 link 且只缺 MAC/queues，则不需要完整 A。

### DTS/board.d 改动汇总（B/A 最小集）

| 文件 | 改动 |
|---|---|
| `work/m9-build/owrt-crysister/target/linux/bcmbca/dts/bcm96858-bgw320-505.dts:316-327` | `bbh-rx` reg 大小 `0x2000→0x20000`（或新增 `bbh-rx4` reg/reg-names）；`netdev` 节点保持 |
| 同上 `:341-352` | `ports` 增加 `port@4`（label/phy-handle/phy-mode）；`mdio` 可加 `ethernet-phy@30`（若走 phylib；xrdp 可不用） |
| `base-files/etc/board.d/02_network:12-22` | `ucidef_set_interface_lan` 增加 5G 口 netdev（或独立 br-lan 接口） |
| `bcm6858_xrdp_main.c` | 端口表/掩码/布局/MDIO45/XLMAC4/BBH_RX4；参数化 `lan_ports` 允许 bit4 |

## 4. 回答 `m9-multiport-recon.md` §5.2 中关于 port4 的条目

1. **port4 的 lport/PHY 实际状态**：CFE 的 `bp_ulPhyId4=0x1e|MAC_IF_XFI|PHY_EXTERNAL|PHY_INTEGRATED_VALID`（`boardparms.c:1616`）说明硬件设计是 XFI 外置 PHY；但 **p180d/p65 的 CFE 日志中 54991L 固件上传是失败的**（`0x8014`/`0x8009` 超时，`board-p180d.log:495-499`、`board-p65.log:466-501` 段），且 `Detecting BCM848xx` 全 N/A。CPU 能用的证据只来自 enet 线 Linux 的 `EXT3-CMD PASS`（`board-p65.log:1275-1279`）。→ **若要在 M9 xrdp 线上开 port4，必须先用只读实测确认 PHY 是否已被 CFE 起 link/是否需自己上传固件**（见 §5 清单）。
2. **XFI serdes/XLMAC1_0 复用**：M9 驱动没有；可复用源码见 §1.2，`bcm_lport_phys.ko` 已导出 `lport_mdio45_rd/wr`、`lport_serdes_*`，但未导出 `lport_reinit_driver/lport_mux_init/lport_serdes_init` → 路线 A 需在树内带源编译，不能只“调现成符号”。
3. **flow 295/vport4 确认**：`RX_FLOW[295]=0x2000`（bit13=1 → vport 4，`m9-multiport-recon.md` §5.1）与 port4 相符；`BB_ID`/`QEGPHY` 无需在该口操作；`m9-multiport-recon.md` §2.1 的“LAN1=295”说法是 M9 旧文档口径，按 CFE 公式 LAN1(1G)=289、port4(LAN1 5G)=295，**本报告以 CFE 公式和实测 0x2000 为准**。
4. **q160**：QM 已在 group0（160..255）配置（`QCFG=0x00ff00a0`、`first_queue_mapping(0x2a95)=0xa0`）；port4 的 `first_q=160` 映射 `DS schedq idx 0`，与 LAN1 的 q161（idx1）相邻不冲突，但 **BBH_TX4 与 q160 当前是否闲置/是否被 CFE 用过需只读核对**（`DSTM basicsched[0]=0x00ff4231` 是否 → 0x0009… 指向 q160）。
5. **XLMAC 第二 block**：`bcm6858_xlmac_base()` 已支持 port≥4（+0x2000），无需改基址；只需把 XLMAC4 的 CTRL/MODE 配置为 XFI（当前 `stage3_port` 固定 1000M，需改）。
6. **board.d/netdev**：M9 当前 `02_network` 只认 eth0..2（`02_network:12-22`）；port4 成网口要加第三/第四个 netdev，且新口是 2.5G（`br-lan` 是否接纳 2.5G 口、MAC 地址从 `mp_mac_base` 线性表取会与现有 eth1 冲突 → 需把 port4 的 MAC 从 `mp_mac_base` 第 4 项取，或复用 eth1 的）。

## 5. 只读实测寄存器清单（C 阶段，供后续上板执行）

> 所有地址在 M9 xrdp 树 `bcm6858_xrdp_main.c`/DTS 上；读 `/dev/mem` 或保留的 u-boot 工具；标注“需 MDIO 写 CMD”的是探测（非纯 memory-mapped 只读）。

| # | 寄存器/地址 | 期望/判据 | 证据 |
|---|---|---|---|
| 1 | `LPORT_CNTRL` `0x8013c000` | =`0x210`（bit4+bit9）或至少 bit4=1、bit9=1（XFI/XGMII）；其他值说明 mux 被改 | `bcm6858_xrdp_main.c:81-85,556-575`；`lport_drv.c:361-418` |
| 2 | XLMAC4 基址 `0x8013a000`（`lport+0x2000`）的 CTRL/MODE/最大帧 | CTRL 低位使能位、MODE speed [6:4]（10G XGMII 的值待核）；若全 0 → 该 block 未起 | `bcm6858_xrdp_main.c:2044-2075,2237-2240` |
| 3 | `BBH_TX4` `0x82d10000`（`DDRCFG/SBPMCFG/PDBASE/PDSIZE/BBCFG`） | 参考 LAN2/3：`DDRCFG=0x20200001`、`SBPMCFG=0xc02`、`PDBASE=0x90000`、`PDSIZE=0x80008`、`BBCFG=0`；全 0 → 未初始化 | `m9-multiport-recon.md` §5（m9w26 只读对） |
| 4 | `BBH_RX4` `0x82d12000`（ENABLE/SBPMCFG/BBCFG/DISPVIQ） | 参考 BBH_RX1..3：`ENABLE=0x3`、`SBPMCFG=0x0f`、`DISPVIQ=0x101/0x202/0x303`；port4 预期 `0x404` 或全 0（待读） | `bcm6858_xrdp_main.c:3894`；`m9-multiport-recon.md` §5 |
| 5 | `RX_FLOW[295]` | `0x2000`（bit13 + vport4） | `m9-multiport-recon.md` §5.1；`CFE dev_bcm63xx_eth_impl3.c:277-350` |
| 6 | `DSTM basicsched[0]` / QM q160 `QCFG` | 看 q160 是否指向 `0x0009…`（未用）或已配（`0x00ff4231`→q160 表示已链 port4）；QM `QCFG=0x00ff00a0` 是否含 q160 | `m9-multiport-recon.md` §5；`bcm6858_xrdp_main.c:2287` |
| 7 | MDIO 读 PHY 0x1e C45 ID（devad1 reg2/3） | `0x3590:0x5085`（BCM54991L）；读 0/0xFFFF → PHY 未供电/固件没跑/MDIO 时序错 | `board-p65.log:1096`；`phy_drv_ext3.c` 数据表 |
| 8 | PHY 0x1e C45 400d/状态（link/speed，devad1 reg `0x400d` 等） | link=1 & 2500M（或 CFE 起 link 的速率）；读报 link=0 → 需 A | `phy_drv_ext3.c:865-926`；`enet.c:181-222` |
| 9 | PHY 0x1e C45 `0x4037`（固件版本/握手）等 EXT3 私有寄存器 | 有非 0 固件版本/握手完成 → 固件已加载；全 0/错误 → 要重新上传 | `phy_drv_ext3.c:1168-1243,3400-3625` |
| 10 | 若 `bcm_lport_phys.ko` 已加载：`lsmod`/`/proc/kallsyms | grep lport_mdio45` | 可用即用其 C45 helper 做 #7/#8 | `bcm_lport_phys.ko` 导出表（`lport_mdio45_rd/wr`） |

**只读注意**：#7/#8/#9 必须写 MDIO CMD 寄存器发起事务（C45 两阶段），属于“轻探测”，要确认该 MDIO 控制器其时不被 CFE/U-Boot 占用；若只求绝对只读，仅做 #1–#6。

## 6. 未决清单

1. **CFE 是否已经让 port4 link 起（读 #8/#9）**：p180d/p65 CFE 段无 port4 的 link-up 打印（只有 `Port 1: EGPHY:GMII:0x2 - Link Up 1000Mbps`，`board-p180d.log:501`）；早前 m9 侦查提到的 CFE port4 2.5G 打印未在日志中定位到行，需现场只看 #8。
2. **`phy_drv_ext3.c` 的 `_phy_init` 与 `bgw_lport_phy_init` 关系**：p65 用 `phy_init=0` 仍见 `EXT3-PARAM ... phy_init=0` 且 `EXT3-CMD PASS`（`board-p65.log:1111,1275-1279`），但 `_phy_init` 里没有该参数分支（只在 :270 注释、:2722/:3470 打印）→ 固件上传的真实触发路径（`phy_drv_init`/`v_load_5499x`）必须在 A/B 前读清并实测。
3. **XLMAC4 的 XFI 10G 配置具体寄存器值**：`lport_drv.c` 用 AG 封装写 mode；M9 驱动是裸寄存器写（`:2237-2240` 只配 SM 1000M），port4 XFI 需要的 MODE/CTRL 位（XGMII/10G 与 2.5G 的关系）需按 `BCM6858` XLMAC 头（`bcm6858_xrdp_main.c` 现有定义）或实测确认；2500M 到 XLMAC 的映射也待验（`enet.c:181-222` 的 set_mac_cfg_by_phy 有线索）。
4. **BBH_RX4 是否已被 CFE 配置**（读 #4）：BBH_RX0 是 CFE 用的，RX4 未知；M9 驱动要加 RX4 映射，BBH_RX4 的 DISPVIQ 对 port4 的编码（0x404 还是其他）需查 SDK 表/实测。
5. **DS schedq[0] / q160 是否已被占用**：需要读 `DSTM basicsched[0]` 与 q160 队列配置（#6）；若被 CFE 用于其他口，需改 `first_q` 或重排。
6. **`bcm_lport_phys.ko` 在 M9 镜像中的加载状态与是否可写出 R/W**：若已在 boot 脚本加载（其 `postcore_initcall` 不跑，只有导出 `lport_mdio45_rd/wr` 可用），需确认 MDIO45 在模块形态下可用（`lport_serdes_drv_register` 仅在 `lport_init_driver` 才调，模块形态依赖外部调用；`merlin_direct_access.c:683-692` 注释）。
7. **`lan_ports` bit4 语义与 netdev 名**：现有掩码 `&0xe`、端口表只有 1..3；加入 port4 后 netdev 名字/顺序（eth3？）、board.d 是否把 2.5G 口并入 `br-lan`、MAC 是否冲突（`mp_mac_base` 只 6 字节）。
8. **p180d/p65 CFE 里 `Detecting BCM848xx PHYS` 对 port4 `N/A`** 与 `Loading firmware` 超时的原因（是否 54991L 只响应 C45、被 CFE 用 C22 探测漏掉；`phy_drv_ext3.c` 用 C45 并成功）→ 印证 C45 必须两相、CFE 没成功上传固件。
9. **2.5G 物理层/EEE 与 SerDes TXFIR 参数**：`phy_drv_ext3.c` 有 `lport_serdes_get/set_txfir`、`bgw_bf_*` 多组参数；需按 BCM54991L B0（firmware `v01-00-12-2019-06-06`）核对应取哪组默认。
10. **SFP/2.5G 光口与 WAN 的关系**：LAN1(5G) 是电口（54991L）还是光 SFP 需按机壳丝印/板件确认（`UNIMAC-FEASIBILITY.md:46` 是 XFI 外部 PHY；`boardparms.c:1588-1589` 的光模块在位 GPIO32/EXT_INT3 是另一个 SFP 接口）→ 若用户接的是 SFP 光口而非 54991L，本报告的路线基本不适用，应归到 SFP 专项（`M9-WRAPUP.md:87`）。

## 7. 建议顺序与工作量

| 步骤 | 内容 | 写域 | 估时 | 判定 |
|---|---|---|---|---|
| C0 | 只读：拆现有 M9 镜像，先确认 `bcm_lport_phys.ko` 是否加载、`/proc/kallsyms` 有 `lport_mdio45_rd`、`/dev/mem` 读 #1–#6 | 无 | 0.5 天 | 报告 #1–#6 值 |
| C1 | 轻探测：C45 读 0x1e ID/400d/固件版本（#7–#9） | 一个临时探测模块或 `devmem` 脚本（不入库） | 0.5 天 | PHY=54991L？link 2500M？ |
| 分支 | 若 C1 证明 PHY 已 link → B；若 PHY 未起 → A 的最小切片先只做“port4 serdes + 固件上电 + C45 link” | — | — | — |
| B | 参数表 + MDIO45 + XLMAC4/BBH_RX4 + DTS + board.d + netdev；A 另加 serdes/ext3 移植 | `bcm6858_xrdp_main.c`、DTS、`02_network` | B 1–2 天；A 3–5 天（高风险） | `ip link` 出 2.5G netdev + ping 通 |
| D | 2.5G 吞吐/EEE/长跑/重启持久性验证 | 同 B | 0.5–1 天 | 2.5G 链路稳定、无 flap |

**回滚**：B/A 全部改动集中在 `bcm6858_xrdp_main.c`、DTS、board.d 三处 + 新增 serdes/ext3 helper 文件；回滚 = 还原三处 + 删除新文件（不动 boardparms/board.d 其他口）。上板前记录 `LPORT_CNTRL`/`BBH_TX4`/`BBH_RX4`/`RX_FLOW[295]` 原值以便恢复。若 A 在 2 个上板窗口内不能把 PHY link 起，切 enet p65 后备镜像（`port/xrdp/analysis/m8-enet-eval.md:§5`）临时交付。
