# M9 Stage 3 设计调研：6858 LPORT/XLMAC MAC 层 + netdev 收发 + 多口

> **后续更新（2026-12-29 m9w31a 文档收敛）**：本文按 LPORT port 编号（port1/2/3）描述设计；多口已于 m9w27–m9w30 全部实现并实测：**外壳 LAN4=lport1、外壳 LAN3=lport2、外壳 LAN2=lport3、外壳 LAN1(5G)=port4（未验）**；三口 netdev eth0/eth1/eth2（per-port MAC `…3c/…3d/…3e`）+ RX vp demux + 每口 PHY carrier + br-lan 三口；TX 共享旧 CPU_TX ring + `first_level_q=160+lport`。最终状态见 `M9-WRAPUP.md` §0.1、`m9-multiport-recon.md` §5.5；本文 §2.4 的 PHY3/4 与 §c4 多口扩展均已实测验证。

> 范围：纯静态调研（只读源码/头/AG/构建树/DTS/既有 M8、M9 文档），未改任何代码、未构建、未上板。
> 标签：`[已确认]`=源码/头/实测日志直接支持；`[推断]`=由多处间接证据外推；`[未知]`=无静态证据，需上板探测。
> 路径缩写：`LP=port/drivers/lport`，`AGH=port/drivers/lport/ag/BCM6858_A0_LPORT_AG.h`，`LPAG=port/drivers/lport/ag`，
> `S1=work/m9-build/owrt-crysister/target/linux/bcmbca/files-6.18/drivers/net/ethernet/broadcom/bcm6856_xrdp/bcm6858_xrdp_main.c`，
> `D6856=.../bcm6856_xrdp/bcm6856_xrdp_main.c`，`H6856=.../bcm6856_xrdp/bcm6856_xrdp.h`，
> `SDKH=vendor/broadcom-sdk/shared/opensource/include/bcm963xx/6858_map_part.h`，
> `DTS=work/m9-build/owrt-crysister/target/linux/bcmbca/dts/bcm96858-bgw320-505.dts`。

## 0. 结论摘要

1. **6858 无 UNIMAC**，LAN MAC 必须走 LPORT/XLMAC；数据路为 `LPORT/XLMAC -> XRDP XLIF -> BBH -> QM -> Runner -> CPU ring`。`[已确认]`（`M9-6856-to-6858-map.md:21,92,124`；`port/enet/UNIMAC-FEASIBILITY.md:11-14`）
2. **Stage1 的 `lport-mdio` DT 基址 `0x8013c000` 是错的**：那是 LPORT 控制块（`LPORT_CNTRL`）。真正的 MDIO 在 **`0x8013d400`**（AG 基址表、stock 注释、M8 实测/crash trace 三重证据）。必须作为 Stage3 的 P0 修正。`[已确认]`（§1.1、§5.4）
3. 6858 LPORT 块内共有 **8 个 XLMAC 实例**（2 组 × 4 port），端口 0..3 为 EGPHY（GPHY）、端口 4..7 为 RGMII/XFI；BGW320 的 4 个 GPHY 口 = lport 0..3，LAN1(eth4)=lport1=EGPHY MDIO addr 2。`[已确认/推断]`（§1.1、§4.1）
4. stock `port/drivers/lport` 已经完整实现 XLMAC 初始/使能/MTU/EEE/pause/loopback/MIB/PHY/link 查询，语义与 6856 `mac_dev_*` 封装一致，可直接作为移植参考或抽成内核内函数；但它依赖 `ag_drv_*` + `RU_REG` 间接层与 `bcm_lport_phys.ko` 的全局状态，不建议内核直接链接整个模块，应按需内联最小寄存器操作。`[已确认/推断]`
5. CPU 收包在 6858 走 **BBH host RX/TX ring（core0: `bbh-tx 0x82d00000`、`bbh-rx 0x82d02000`）**，由 RNR Runner 微码交付；**6858 BBH 内部 host ring 偏移（6856 的 `+0x800/+0xc00`）无源码证据**，BBH_TX AG 只有 DDR PD 基址类寄存器（`+0x400` 起）。Stage3 首阶段 netdev 若停在 BBH ring 未知处，需先探测。`[已确认/未知]`（`M9-6856-to-6858-map.md:70-74`）
6. 6856 的 TX egress 编码 `0x20 + (port_id<<6)`（PON=`0x2e`）能否用于 6858 未知；Stage3b 用 XLMAC MIB `GTX*` 反推 LPORT 口的 TX egress 是最便宜的验证手段。`[推断/未知]`（§2.2）
7. 中断：LPORT 两个中断输出为 **GIC_SPI 58（INTR_1_CPU_OUT）与 60（INTR_0_CPU_OUT）**；CPU 收包主机中断是 XRDP QUEUE_n = **GIC_SPI 160+n**（Stage1 已写 160）。Stage3 的 RX NAPI 应绑 XRDP 队列中断，LPORT 中断可先不注册（link 轮询）。`[已确认]`（§3）
8. PHY：EGPHY addr2 实测 `phy_id=0xae025381`，`reg0=0x1140 reg1=0x79c9 reg9=0x0e00`，p153 在 **异步 watcher 0.6 s 后才见 Link Up**；Stage1 固定 30 s 轮询窗口足够，但 500 ms `delayed_work` 应改为 phylib 状态机/异步重试而非一次性快照。`[已确认]`（§4）

---

## 1. 6858 LPORT 全局/端口块寄存器地图与初始化序列

### 1.1 块地图（LPORT 窗口 `0x80138000`，长 `0x6000`）

| 块 | 基址 | 实例/步长 | 说明 | 证据 |
|---|---|---|---|---|
| LPORT_CTRL | `0x8013c000` | 1 | `LPORT_CNTRL`(0x00)、`REVISION`(0x04)、QEGPHY_* (0x40/0x44/0x48)、LPORT_LED | `LPAG/BCM6858_A0LPORT_CTRL_AG.c:1232`；`AGH:5870-5879` |
| LPORT_XLMAC | `0x80138000` | 8×`0x400`（`0x80138000,8400,8800,8c00, 0x8013a000,a400,a800,ac00`） | 8 个 XLMAC（2 组×4 口） | `LPAG/BCM6858_A0LPORT_XLMAC_AG.c:8398-8408` |
| LPORT_MIB | `0x80139000` | 8×`0x400`（`0x80139000,9400,9800,9c00, 0x8013b000,b400,b800,bc00`） | per-port MIB 计数 | `LPAG/BCM6858_A0LPORT_MIB_AG.c:47695-47705` |
| LPORT_MDIO | `0x8013d400` | 1 | `CMD` 0x00、`CFG` 0x04 | `LPAG/BCM6858_A0LPORT_MDIO_AG.c:374` |
| LPORT_INTR | `0x8013d500` | 1 | `0/1_CPU_{STATUS,SET,CLEAR,MASK_STATUS,MASK_SET,MASK_CLEAR}` | `LPAG/BCM6858_A0LPORT_INTR_AG.c:5858`；`AGH:6062-6131` |
| LPORT_MAB | `0x8013d700` | 2 | 每 XLMAC 组 1 个：`CNTRL` 0x00、`TX_WRR_CTRL` 0x04、`TX_THRESHOLD` 0x08、`STATUS` 0x10 | `LPAG/BCM6858_A0LPORT_MAB_AG.c:832-836`；`AGH:6134-6146` |
| LPORT_RGMII | `0x8013c100` | 3×`0xc`（`c100,c10c,c118`） | port4..6 RGMII | `LPAG/BCM6858_A0LPORT_RGMII_AG.c:2535-2540` |
| LPORT_SRDS | `0x8013c00c` | 1 | SerDes 控制 | `LPAG/BCM6858_A0LPORT_SRDS_AG.c:1938` |
| XLMAC_CONF | `0x8013d000/0x8013d200` | 2 | 每 XLMAC 组间接访问 MIB/寄存器 | 早期调研汇总（`M9-6856-to-6858-map.md:70-74` 同源） |
| MIB_CONF | `0x8013d100/0x8013d300` | 2 | `gport{instance}_max_pkt_size`、`control` | `LP/lport_stats.c:329-374` |

- **与 SDK 头冲突点**：`SDKH:3661-3662` 写 `LPORT_MDIO_CMD = LPORT_BASE+0x4000`（=0x8013c000），与 `LPORT_REG` 重叠；而 `LP/lport_mdio.c:167,227` 明确注释 MDIO `base 0x8013d400` 并使用 `RU_BLK(LPORT_MDIO).addr[0]`；M8 崩溃 trace 亦在虚拟地址 `0x8013d400`（`docs/plans/M8-coex-e1.md:61,101`）。**以 `0x8013d400` 为准**。`[已确认]`
- `XLMAC_CONF`/`MIB_CONF` 基址来自 M8 分析产物（未在本轮重新 grep 验证），标记 `[推断]`。

### 1.2 端口/MAC 关键寄存器偏移与位域（`AGH`）

XLMAC 寄存器（每实例内偏移，`AGH:5249-5415` 起）：

| 偏移 | 名称 | 关键位域 |
|---|---|---|
| 0x00 | `XLMAC_CTRL` | `TX_EN` b0=0x1、`RX_EN` b1=0x2、`LOCAL_LPBK` b2=0x4、`SOFT_RESET` b6=0x40、`RS_SOFT_RESET` b10=0x400、`SW_LINK_STATUS` b12、`LINK_STATUS_SELECT` b13（`AGH:38-120`） |
| 0x08 | `XLMAC_MODE` | `SPEED_MODE` bits[6:4]：0=10M,1=100M,2=1000M,3=2500M,4=5G/10G（`AGH:126-138`） |
| 0x20 | `TX_CTRL` | `CRC_MODE` b0、`PAD_EN` b4、`PAD_THRESHOLD`[8:5]、`AVERAGE_IPG`[20:12]、`THROT_NUM`[24:19]、`THROT_DENOM`[31:25]、`TX_PREAMBLE_LENGTH`[37:33]、`TX_THRESHOLD`[42:38]（`AGH:161-221`） |
| 0x28 | `TX_MAC_SA` | 源 MAC（8B 槽） |
| 0x30 | `RX_CTRL` | `RX_ANY_START` b1、`STRIP_CRC` b2、`STRICT_PREAMBLE` b3、`RUNT_THRESHOLD`[8:4]、`RX_PASS_CTRL` b13、`RX_PASS_PAUSE` b14、`RX_PASS_PFC` b15（`AGH:261-311`） |
| 0x38 | `RX_MAC_SA` | 源 MAC |
| 0x40 | `RX_MAX_SIZE` | bits[13:0]，MTU 相关（`AGH:341-346`） |
| 0x48 | `RX_VLAN_TAG` | VLAN tag 配置 |
| 0x68 | `PAUSE_CTRL` | `PAUSE_REFRESH_TIMER`[15:0]、`PAUSE_REFRESH_EN` b16、`TX_PAUSE_EN` b17、`RX_PAUSE_EN` b18、`PAUSE_XOFF_TIMER`[36:21]（`AGH:461-496`） |
| 0x70/0x78/0x80/0x88 | `PFC_CTRL`/`TYPE`/`OPCODE`/`DA` | PFC |
| 0x90 | `LLFC_CTRL` | 链路级流控 |
| 0xd0 | `EEE_CTRL` | `EEE_EN` b0（`AGH:851-861`） |
| 0xd8/0xe0/0xf8 | `EEE_TIMERS`/`EEE_1_SEC_LINK_STATUS_TIMER`/`GMII_EEE_CTRL` | EEE 定时 |
| 0x110 | `TX_CRC_CORRUPT_CTRL` | CRC corrupt 测试 |

LPORT 控制块（基址 `0x8013c000`）：`LPORT_CNTRL`(0x00)：`GPORT_SEL_0..7`[7:0]（1=SERDES，0=EGPHY/RGMII）、`P0_MODE` b8、`P4_MODE` b9（`LPORT_XLMAC_GMII=0`/`XGMII=1`）、`TIMEOUT_RST_DISABLE` b10（`AGH:2551-2606`；`LP/lport_drv.c:84-99`）。

QEGPHY（LPORT_CTRL 块内）：`QEGPHY_TEST_CNTRL` 0x40、`QEGPHY_CNTRL` 0x44（`PHY_PHYAD`[16:12]、`PHY_RESET` b8、`CK25_EN` b7、`IDDQ_GLOBAL_PWR` b6、`FORCE_DLL_EN` b5、`EXT_PWR_DOWN` b1、`IDDQ_BIAS` b0）、`QEGPHY_STATUS` 0x48（`RECOVERED_CLK_LOCK`[12:9] 每口 1 bit、`PLL_LOCK` b8）（`AGH:2656-2726,5870-5879`）。

MDIO：`CMD` 0x00（`START_BUSY` b29、`FAIL` b28 W1C、`OP_CODE`[27:26]、`PHY_PRT_ADDR`[25:21]、`REG_DEV_ADDR`[20:16]、`DATA`[15:0]）；`CFG` 0x04（`FREE_RUN_CLK_ENABLE` b13、`SUPRESS_PREAMBLE` b12、`MDIO_CLK_DIVIDER`[11:4]、`MDIO_CLAUSE` b0）（`AGH:3963-3974,6056-6059`）。

MAB：`CNTRL` 0x00（`XGMII_TX_RST`[15:12]、`GMII_TX_RST`[11:8]、`XGMII_RX_RST`[7:4]、`GMII_RX_RST`[3:0]）；`TX_WRR_CTRL` 0x04（`ARB_MODE` b16、`P7..P4_WEIGHT`[15:0]）（`AGH:5091-5241`）。

### 1.3 stock 初始化顺序（`LP/lport_drv.c`，可作为 6858 MAC init 蓝本）

`lport_init_driver()`（`:780-848`）：

1. `lport_serdes_drv_register()`（注册 Merlin 直接访问回调，`:787`）。
2. `remap_ru_block_addrs(LPORT_IDX, RU_LPORT_BLOCKS)`（让 `RU_REG` 访问 AG 块，`:788` 附近）。
3. `lport_intr_init()`（INTR MASK_SET 全开 + `BcmHalMapInterrupt`，`LP/lport_intr.c:238-247`）。
4. `lport_mdio_bus_init()`（CFG: free-run clk=1、divider=12、clause，`LP/lport_mdio.c:759-786`）。
5. `lport_reinit_driver()`（`:739-777`）：
   - `validate_lport_configuration()`（端口复用约束：0..3 不可 RGMII，4..7 不可 GPHY，XFI 仅 0/4）。
   - `lport_mux_init()`（`:361-418`）：写 `LPORT_CTRL.CNTRL`：按 port mux 填 `gport_sel_0..7`、`p0_mode`/`p4_mode`。
   - `msbus_init()`（`:303-359`）：XLMAC 组 0/1：默认 `gmii_rx/tx_rst=0xf`、`xgmii_rx/tx_rst=1`；对每个启用 GMII 口清对应 `GMII_RX/TX_RST` bit 并设该口 WRR `weight=1`；XFI 口清 `XGMII_RX/TX_RST` 并 `p4_weight=2`；`wrr.arb_mode=1`(TDM)；写 MAB `TX_WRR_CTRL`/`CNTRL`。
   - `lport_serdes_init()`（`LP/serdes_access.c:477-563`）：仅对 `LPORT_IS_SERDES_PORT(mux)` 的口初始化 Merlin core/lane；EGPHY 口无操作。
   - 保存 `local_lport_cfg`。
6. `lport_mdio_cfg_rearm()`（重写 CFG）。
7. `xlmac_init()`（`:220-300`）：对每个可用口：`tx_ctrl.crc_mode=CRC_PERPKT`、`pad_en=1`、`tx_threshold=4`；`rx_ctrl.strip_crc=0`；`xlmac_mode.speed = 10G(XFI)/2500M(HSGMII)/1000M(其余)`；`tx_crc_corrupt_ctrl=0`；`xlmac_ctrl.soft_reset=0`；`timestamp_adjust=0`。
8. `qgphy_init()`（`:533-620`）：PLL/IDDQ/复位/上电序列（见 §4）。
9. `rgmii_init()`（`:420-460`）：仅 port4..6（按 boardparms 配置 delay）。
10. `lport_leds_init()`。

逐口常设封装（`port/drivers/phys/mac_drv_lport.c`）：`port_lport_init` :42、`enable` :56、`disable` :69、`cfg_get` :82、`cfg_set` :120、`pause_get` :157、`pause_set` :174、`stats_get` :207、`mtu_set` :285、`eee_set` :298、`stats_clear` :311、`loopback_set` :355、`mac_drv_ops` :396-407。

**MAC 复位/软复位**：stock 只把 `XLMAC_CTRL.SOFT_RESET` 清 0（`LP/lport_drv.c:280`），不主动拉 1 再清。Stage3a 建议显式：写 `SOFT_RESET=1` → `udelay` → 清 0 → 读回 0；同时确认 `RS_SOFT_RESET`(b10) 状态；`[推断]` 可行（位域已确认，序列未在 stock 中验证）。

### 1.4 与 6856 `mac_dev_init`（UNIMAC）的逐项对应

6856 基线：`D6856:319-371`（`bcm6856_unimac_init`：MAR0/1、`CMD` INIT+清 TX/RX_EN、`FRM_LEN=0xffff`、`TOP_CTRL.GMII_DIRECT`、`TOP_RX_MAX_PKT`/`RX_MAX_PKT_SIZE=1522`），以及 `D6856` 的 eee/mtu/enable 函数和 netdev 调用点。`[已确认]`

| 功能 | 6856 UNIMAC | 6858 LPORT/XLMAC | 备注/证据 |
|---|---|---|---|
| MAC 地址 | `UMAC_MAC0/1`（`D6856:325-329`） | `TX_MAC_SA`(0x28)/`RX_MAC_SA`(0x38) | `mac_drv_lport.c:174-205` 把 6B 反序写入 8B 槽，字节序需上板核对 `[推断]` |
| MAC 软复位 | `UMAC_CMD` INIT 位（`D6856:353-357`） | `XLMAC_CTRL.SOFT_RESET`(b6)/`RS_SOFT_RESET`(b10) | 建议上电 dump 默认值 `[推断]` |
| 端口使能 | `UMAC_CMD.TX_ENA/RX_ENA` | `XLMAC_CTRL.TX_EN`(b0)/`RX_EN`(b1) | `LP/lport_drv.c:970-991` `lport_set_port_rxtx_enable` |
| MTU | `UMAC_TOP_RX_MAX_PKT`/`RX_MAX_PKT_SIZE`（1398/1522） | `XLMAC_RX_MAX_SIZE`(0x40)=1522 + `MIB_CONF.gportN.max_pkt_size` | `LP/lport_drv.c:1336-1360`；M8 p153 读回 `xlmac_rx_max_size=1522` |
| 速度/模式 | `UMAC_CMD` 速率位（6856 unimac） | `XLMAC_MODE.SPEED_MODE`[6:4] | `LP/lport_drv.c:153-179` 映射 0..4 |
| 内部 GMII 模式 | `UMAC_TOP_CTRL.GMII_DIRECT`（`D6856:361-363`） | `LPORT_CNTRL.P0_MODE/P4_MODE`（GMII/XGMII）+ `MAB` 的 `GMII_*_RST` | 6858 无 GMII_DIRECT；`XLMAC_MODE` + `LPORT_CNTRL` 取代 |
| 流控 | `UMAC_CMD` pause 位 | `PAUSE_CTRL`(0x68) | `LP/lport_drv.c:923-968` |
| PFC | 6856 未用 | `PFC_CTRL` 0x70/`TYPE` 0x78/`OPCODE` 0x80/`DA` 0x88 | Stage3 关闭（`[推断]` 复位默认关） |
| EEE | 6856 eee 关 | `EEE_CTRL`(0xd0).EEE_EN=0 | `LP/lport_drv.c:1393-1440` |
| loopback | `UMAC_TOP_CTRL` 内部回环位 | `XLMAC_CTRL.LOCAL_LPBK`(b2) | `mac_drv_lport.c:355`；`LP/lport_drv.c:875-915` `local_lpbk` |
| TX 配置 | `UMAC_CMD` 位 | `TX_CTRL`：crc_mode=0、pad_en=1、tx_threshold=4、avg_ipg/preamble | `LP/lport_drv.c:220-300,875-915` |
| RX 配置 | `UMAC_CMD`/`RX_MAX` | `RX_CTRL`：strip_crc=0、rx_pass_ctrl/pause | 同上 |
| 统计 | UNIMAC MIB | LPORT_MIB 8 实例（`GRX64` 0x00、`GRXOVR` 0xd0、`GRXPOK` 0x110、`GRXBYT` 0x1a0、`GTX64` 0x1c8、`GTXPOK` 0x220、`GTXOVR`…） | `AGH:5470-5675`；`LP/lport_stats.c:41-93` |
| 队列/NAPI | BBH host ring + NAPI（`D6856:6028-6034`） | 同 6856 范式，但 BBH 地址/ring 偏移未知 | `[未知]` `M9-6856-to-6858-map.md:70-74,107-109` |

### 1.5 Stage3 MAC 初始化最小序列（建议）

```
[只动 lport_ports 位图里选中的口，首版仅 port1]（**最终实现**：默认 `lan_ports=0xe` 三端口 lport1/2/3；见 M9-WRAPUP §0.1）
1. (DT/资源) 映射 lport 窗口 0x80138000/0x6000；lport-mdio 必须是 0x8013d400/0x10
2. qgphy 上电（4 个 GPHY 口共享）：按 LP/lport_drv.c:533-620
   - QEGPHY_TEST_CNTRL: pll_refclk_sel/div5/clk125_250_sel + test_en，udelay(900)
   - QEGPHY_CNTRL: iddq_global_pwr=0, iddq_bias=0, udelay(900)
   - QEGPHY_CNTRL.phy_reset=1, udelay(900)
   - QEGPHY_CNTRL.ext_pwr_down = ~enabled_ports & 0xf, udelay(900)
   - test_en=0, udelay(900); phy_reset=0, udelay(900)
   - 读 QEGPHY_STATUS 检查 PLL_LOCK(b8)==1
3. LPORT_CNTRL: gport_sel_1=0(EGPHY)，p0_mode=GMII；其它口保持复位默认
4. MAB 组0: gmii_tx_rst/gmii_rx_rst 清 bit1，p1_weight=1，arb_mode=1
5. XLMAC1:
   - RX_MAX_SIZE=1522
   - TX_CTRL: crc_mode=0, pad_en=1, tx_threshold=4 (其余保留/按需)
   - RX_CTRL: strip_crc=0
   - EEE_CTRL: eee_en=0
   - PAUSE_CTRL: 按 link 结果配 tx/rx_pause_en
   - XLMAC_MODE.speed_mode = 2 (1000M) 或按 PHY
   - TX_MAC_SA/RX_MAC_SA = MAC
6. forward-declare: 清 SOFT_RESET / 读回 XLMAC_CTRL、MODE、RX_MAX_SIZE 打印到 dmesg
7. 暂不置 TX_EN/RX_EN；等 Stage3b 单独打开并加 LOCAL_LPBK 测试
```

---

## 2. TX/RX 路径、描述符/PD 环、队列、端口映射、MIB

### 2.1 数据路架构

- 6858 **XLMAC 无 DMA**；数据路 `LPORT/XLMAC -> XRDP XLIF -> BBH -> QM -> Runner -> CPU ring`（`M9-6856-to-6858-map.md:92,124`；`port/enet/UNIMAC-FEASIBILITY.md:11-14`）。`[已确认]`
- 6858 XRDP/BBH/RNR 与 6856 完全不同：XRDP `0x82000000`、BBH_TX core0 `0x82d00000`（8 组 per-core，`+0x4000*i`）、BBH_RX core0 `0x82d02000`；RNR Core0 `RNR_MEM 0x82200000`/`INST 0x82210000`/`CNTXT 0x82218000`/`REGS 0x82280000`；RNR context 布局 16 线程×`0x80`（每 4 word 留 1 hole）（`M9-6856-to-6858-map.md:63,70-74`）。`[已确认]`
- 6858 BBH host ring：6856 的 `bbh+0x800`(RX 64×16B BE)/`bbh+0xc00`(TX 64×16B BE) 在 6858 AG 头中**不存在**；6858 BBH_TX AG 有 DDR PD 基址类寄存器：`LAN_PDBASE +0x400`、`PDSIZE +0x450`、`PDWKUPH +0x500`、`PD_BYTE_TH +0x550`、`PDEMPTY +0x604`、`TXTHRESH +0x608`，WAN 对应 `+0x100/+0x150/+0x200`；stock host ring 是 DDR 描述符环（`port/xrdp/analysis/cfe-ref.md:114-116`）。`[未知]`（`M9-6856-to-6858-map.md:71-72,119`）

### 2.2 TX 路径

- **6856 参考**：`bcm6856_ndo_start_xmit`（`D6856:2189`）填 16B host TX ring（`H6856:133-134`：0x40+0xc00，64×16B BE），门铃 `xrdp+4`；legacy 回退写 32B `BBH_TX_HDR`（`bbh+0x50`）+ `BBH_TX_EGRESS`（`bbh+0xdc`），LAN egress = `0x20 + (port_id<<6)`（`[推断]` 来自 M9 摘要，需对照 `D6856:2226` 附近），队列分类 `bcm6856_classify_tx_queue` :992 出 0..7，`TX_C1_NUM_QUEUES=8`；FPM DDR Pool2 2048B 零拷贝回收（`D6856:5761` `bcm6856_fpm_init`）。`[已确认/推断]`
- **6858 需要探测的两件事**：
  1. host TX ring 是否存在/在哪（BBH_TX 生成寄存器无 0x800/0xc00；优先试 DDR PD ring 方案）。
  2. **LPORT 口 -> XRDP TX egress 编码**：`lport` 是 LB 口，入 XRDP 走 XLIF；`0x20+(port<<6)` 是否仍成立 `[未知]`。候选 egress 编码可由 6858 stock RDP 的 `rdp_ring.c`/`rdpa` 表反推（后续静态补齐），上板可用「逐候选写 TX 帧 + 读 XLMAC MIB `GTX64/GTXPOK` 增长」判定。

### 2.3 RX 路径与队列号

- CPU RX：Runner 微码（6856 `rnr_host_bridge.S` 写 64×16B BE 描述符到 BBH host RX ring，写 `UBUS_SLV.ITR` 触发 GIC_SPI）→ Linux NAPI 轮询并按 `spbpm_buf` 取包、SBPM 归还；6858 `UBUS_SLV.ITR` 在 `0x82d2a08c`（Stage1 已映射，`S1:76`；`M9-6856-to-6858-map.md:73`）。`[已确认/推断]`
- **端口→队列号**：
  - 6856 LAN：port_id 0,1,2,5（DTS port@5/2/1/0），TX egress `0x20+(port<<6)`，RX ring 编号由微代码/flow 决定（crysister 无 feed/SA 学习，只有 host TX/RX ring）；LPORT 侧 6858 端口是 lport 0..3(GPHY)/4..7(RGMII/XFI)，`lport_ports` 位图 `0x2 -> port1`（M8 p153 实测），`0x1->port0`、`0x4->port2` `[推断]`（`M9-6856-to-6858-map.md:94`；`M8-b1-results.md:9,37,128,208`）。
  - 6856 的 `qm_q=160+port`、`scheduler/bbh=port`、`quantum=255` 是 stock RDP `tx_setup` 硬编码（`M8-netdev-phy.md:49,56`；`port/xrdp/xrdp_m3_probe_main.c:1881-1937`）；**crysister 栈不使用 QM 队列调度**（微码直写 host ring），Stage3 只依赖 BBH core0。`[已确认/推断]`
- 直连 MAC 层（不依赖 XRDP）的自环测试：置 `XLMAC_CTRL.LOCAL_LPBK=1`，用 `TX_EN|RX_EN` 后观察 MIB `GTXPOK/GRXPOK`（不经过 XRDP/BBH，可用于 Stage3b 验证 MAC 本身）。`[推断]`

### 2.4 多口映射

| 逻辑口 | lport | boardparms PHY | 6858 eth（厂商口径） | MDIO addr | 证据 |
|---|---|---|---|---|---|
| LAN1（外壳 LAN4） | 1 | `PhyId1=0x02` | eth4 | 2 | `M8-b1-results.md:208`；`M8-netdev-phy.md:155`；`M9-6856-to-6858-map.md:96`；**m9w27/m9w28 实测** |
| LAN2（外壳 LAN3） | 2 | `PhyId2=0x03` | eth3 | 3 | `M8-netdev-phy.md:155` 引 `boardparms.c:1579-1638`；**m9w29 实测 link=1/1000full，vp=2** |
| LAN3（外壳 LAN2） | 3 | `PhyId3=0x04` | eth2 | 4 | 同上；**m9w30 实测 link=1/1000full，vp=3** |
| LAN4/管理 | 0 | `PhyId0=0x01` | eth0 | 1 | 同上 `[推断]`；首阶段不碰（CFE/TFTP 管理口）；多口实现亦未触 port0 |
| 2.5G 外部 | 4 | `PhyId4=0x1e|XFI|EXT` | eth1 | 30 (0x1e) | `M8-netdev-phy.md:155`；边界：Stage3 不做 |

- per-port MIB/XLMAC 实例号 = lport 号；`xlmacid = port>>2`、`instance = port%4`（`LP/lport_stats.c:329-374`；`LP/lport_drv.c:1336-1360`）。
- 端口启用掩码起点：`lport_ports=0x2`（只动 port1），后续扩 `0xf`（port0..3）时 port0 需确认不破坏 CFE 管理口（`M8-b1-results.md:9,128-137`；`M9-6856-to-6858-map.md:190`）。

### 2.5 统计 MIB 读取

- 直接读 LPORT_MIB 实例 `portid` 的 64-bit 计数，低/高位顺序按 `ag_drv_lport_mib_*_get(portid,&val)`（64 位一次返回）；寄存器偏移示例：`GRX64 0x00`、`GRXOVR 0xd0`、`GRXPOK 0x110`、`GRXBYT 0x1a0`、`GTX64 0x1c8`、`GTXPOK 0x220`（`AGH:5470-5675`）。
- 复位/饱和：`lport_stats_cfg_set(portid,cfg)` 读改写 `MIB_CONF.control`（`saturate_en/cor_en` bit instance、`cnt_rst`）；`lport_stats_reset` 置位再清 `cnt_rst`（`LP/lport_stats.c:329-374`）。
- 读失败检测：`INTR_0_CPU_STATUS` 的 `MIB_REG_ERR`[4:3]、`MAC_REG_ERR`[2:1]（`AGH:4009-4056`）；Stage3a 可用它判定 LPORT 时钟/映射是否 OK。`[推断]`

---

## 3. 中断

- **LPORT INTR 寄存器**（块 `0x8013d500`，`AGH:6062-6131`）：每个 CPU_OUT 一组 `0_CPU_STATUS` 0x00 / `SET` 0x04 / `CLEAR` 0x08 / `MASK_STATUS` 0x0c / `MASK_SET` 0x10 / `MASK_CLEAR` 0x14；`1_CPU_*` 在 0x100/0x104/0x108/0x10c/0x110/0x114。`[已确认]`
  - 注意冲突：`SDKH` 的 `struct L2IntrControl` 把 CPU_OUT1 放在 0x18，而 AG/stock `RU_REG` 用 0x100；**以 0x100 为准**，Stage3a 用读回确认。`[已确认/推断]`
- **状态位**：
  - `0_CPU_STATUS`：`XLMAC_INTR`[30:23]、`TX_TIMESYNC_FIFO_ENTRY_VALID`[22:15]、`QGPHY_ENERGY_OFF`[14:11]、`QGPHY_ENERGY_ON`[10:7]、`MDIO_ERR` b6、`MDIO_DONE` b5、`MIB_REG_ERR`[4:3]、`MAC_REG_ERR`[2:1]、`UBUS_ERR` b0。
  - `1_CPU_STATUS`：`MAB_STATUS_INTR` b26、`RX_REMOTE_FAULT_INTR` b24、`DSERDES_SD_OFF_INTR` b20、`DSERDES_SD_ON_INTR` b16、`LINK_DOWN_INTR` b8（每口 `+port`）、`LINK_UP_INTR` b0（每口 `+port`，只实现 port0..6）。
- **GIC_SPI**：`LPORT_INTR_1_CPU_OUT = 32+26 = 58`、`LPORT_INTR_0_CPU_OUT = 32+28 = 60`（`6858_intr.h:41,64-65`）。阶段3a 可选 `request_irq(58/60)` 或纯轮询状态位验证（推荐先轮询）。
- **主机 RX 中断**：XRDP QUEUE_n = `32+128+n` = 160..191（`6858_intr.h:41,143-158`）；Stage1 DTS 已用 `GIC_SPI 160`（`DTS:327`，仅打印）。`[已确认]`
- **NAPI 集成方式**（对齐 6856 `bcm6856_priv`）：
  - RX poll 用 dummy netdev：`alloc_netdev_dummy(0)` + `netif_napi_add(priv->napi_dev,&priv->rx_napi,bcm6858_rx_poll)`（参考 `D6856:6023-6028`），`napi_schedule_irqoff`（`D6856:1315`），`napi_alloc_skb` + `napi_gro_receive` + `napi_complete_done`（`D6856:1605`）。
  - IRQ 获取：`platform_get_irq_optional(pdev,0)`；失败回退 hrtimer（`D6856` 有先例）；首阶段单 IRQ、单 NAPI，不做 RSS Q1（`M9-6856-to-6858-map.md:146,211`）。
  - link 事件：Stage3 用 phylib/`delayed_work` 轮询即可，不注册 LPORT link IRQ；中断号保留给后续优化。

---

## 4. PHY / link

### 4.1 EGPHY 拓扑与复位

- 6858 的 GPHY 是内嵌 QEGPHY（LPORT 控制块内 0x40/0x44/0x48，见 §1.2），**不是 6856 的 QEGPHY@XRDP+0xb2208 或 SGMIIPLUS2**；上电/复位序列用 `LP/lport_drv.c:533-620 qgphy_init`（PLL 配置 → IDDQ→扭矩释放→`phy_reset=1`→`ext_pwr_down=~enabled & 0xf`→`phy_reset=0`，每步 `udelay(900)`；检查 `QEGPHY_STATUS.PLL_LOCK`）。`[已确认]`
- PHY MDIO 地址：`lport_get_phyid` 返回 `QEGPHY_CNTRL.phy_phyad + port`（`LP/lport_drv.c:996-1027`），即 **addr = port+1**（port0→1、port1→2、port2→3、port3→4）。`[已确认]`
- M8 p153 实测（`lport_ports=0x2` 只起 port1）：`mac_dev_add(LPORT=2, port=1, GPHY=8)`，MDIO before `reg0=0x1140 reg1=0x79c9 reg9=0x0e00`，PHY id `0xae025381`，异步 watcher 0.602 s 见 `Link Up`；`LINKCFG done rc=0 speed=1000 duplex=full pause rx=1 tx=1 xlmac_rx_max_size=1522`，AUXSTAT19=`0x871f`（`M8-b1-results.md:131,208-210,236`；`M9-6856-to-6858-map.md:97`）。`[已确认]`

### 4.2 Stage3 的 phylib/link 接入

```
probe:
  1. mii_bus: 用 LPORT MDIO（0x8013d400，C22/C45，参考 LP/lport_mdio.c 事务流程，但建议直接内联精简版，避免 rc 依赖）
     - 初始化：CFG = free_run_clk_en=1 | divider=12 | clause，重写（rearm）
     - C22 read: CMD = START_BUSY | OP=C22_RD | PHY_PRT_ADDR<<21 | REG<<16 | DATA；轮询 START_BUSY/Fail（1000 次）
     - 注意：MDIO 依赖 LPORT 时钟/复位；stock 里 LPORT_CNTRL 必须在 MDIO 事务前配置正确
  2. 稳定后注册 mii_bus 并 phy_connect / phy_find_first（或按 DT phy-handle=&phy1）
     - 首版 phy_addr=2 参数化；兼容 EGPHY id 0xae025381（若用 genphy，仅读 BMSR/BMCR/1000CTRL）
  3. link_cfg 工作：参考 M8 p153 的 stock 顺序（M8-netdev-phy.md:35-37）：
     mac_dev_disable -> cfg_get/cfg_set(speed/duplex) -> pause_set -> mtu_set(1522) -> mac_dev_enable
     其中 speed 映射到 XLMAC_MODE.SPEED_MODE（1000M=2）；duplex 写 TX_CTRL/RX_CTRL 或仅依赖 PHY 自协商（XLMAC 无显式 duplex 位，PHY 侧全双工）。
  4. link 检测用 phylib phy_read_status + delayed_work(500ms)；或继续 Stage1 的 500ms work，
     但不要在 probe 里同步轮询 30s（Stage1 已如此做，应改为异步）。
```

- **Stage1 现状**：`S1:408-482 link_work_fn` 用 `delayed_work` 每 500 ms 读 BMSR/BMCR/STAT1000，读两次 BMSR 消 latched-low，最多 60 次（30 s），`*change*` 打印；`S1:280-303` MDIO 用疑似错误基址（§0、§5.4）。`[已确认]`
- Stage1 的 `phy-mode="gmii"`（`DTS:348`）是 M8 stock 术语；phylib 里对应 `PHY_INTERFACE_MODE_GMII`，需要在 `phylink`/`phy_connect` 时保持一致。`[推断]`

### 4.3 2.5G / BCM54991 / SFP 边界（不深挖）

- 6858 **无 SGMIIPLUS2/QEGPHY(6856 版)**；2.5G 是外部 BCM54991L XFI（port4，PHY addr 0x1e/30，外部 PHY，`M8-netdev-phy.md:155`）；6858 的 LPORT port4 配 XFI/SerDes（`LP/lport_drv.c:84-99`，XGMII 模式）。Stage3 **不做** 2.5G/XFI/SerDes 初始化。`[已确认]`
- SFP 座是 PON 光口（无独立 netdev）；PON 数据面未打通。Stage3 不涉及；`wan_serdes` 等边界问题归 Stage4+。`[已确认]`（`M9-6856-to-6858-map.md:98,151,176`）
- RGMII port4..6 也不在 Stage3（只有 4 个 GPHY + 1 XFI）；`rgmii_init` 可不调用。`[推断]`

---

## 5. 驱动文件组织建议 + 构建树/DTS 接入

### 5.1 建议文件与写域

| 文件 | 职责 | 备注 |
|---|---|---|
| `work/m9-port/stage3/drivers/net/ethernet/broadcom/bcm6856_xrdp/bcm6858_lport.c/.h`（最终落到构建树同名目录） | LPORT 寄存器定义/映射、qgphy 上电、XLMAC init/enable/mtu/eee/pause/loopback、MIB 读取、link status、MDIO C22 | 纯寄存器操作，不依赖 `bcm_lport_phys.ko`；常量/位域抄自 `AGH` 与 `LP/lport_drv.c` |
| 修改 `bcm6858_xrdp_main.c` | probe 合并：资源映射、lport 初始化调用、mii_bus、netdev/NAPI、TX/RX 队列；把 Stage1 的 MDIO 基址从 `0x8013c000` 改到 `0x8013d400` | 保持 Stage1 只读快照/日志开关可选 |
| `Makefile` | `bcm6858_xrdp-y += bcm6858_xrdp_main.o bcm6858_lport.o` | 现有 `bcm6858_xrdp-y := bcm6858_xrdp_main.o` |
| `Kconfig` | 可能新增 `BCM6858_XRDP` 或沿用 `CONFIG_BCM6856_XRDP` | 由构建树决定 |

### 5.2 与 Stage1 probe 合并方式

- `S1:549-642 bcm6858_xrdp_probe` 顺序：映射资源 → `bcm6858_log_irq`（:530）→ `mdio_hw_init`（:280）→ `mdio_scan`（:304）→ `mdio_register`（:339）→ `snapshot`（:483）→ `link_work`（:408）。Stage3 插入点：
  1. `bcm6858_map_res`（`S1:116`）之后、MDIO 之前：初始化 LPORT（qgphy 上电 + LPORT_CNTRL/MAB/XLMAC 基础配置）；
  2. MDIO 处修正基址为 `0x8013d400`，并保留 Stage1 scan 逻辑（扫 addr 1..8，注意别把写 CMD/CFG 落到 `LPORT_CNTRL`）；
  3. snapshot 可作为 Stage3a 的只读校验输出（加 LPORT 关键寄存器 dump：`LPORT_CNTRL`、`XLMAC_CTRL/MODE/RX_MAX_SIZE`、`QEGPHY_STATUS`、`INTR_0/1_CPU_STATUS`、`MAB CNTRL`）；
  4. 把 `link_work` 改成异步 phylib/定时器 link 状态；
  5. 新增 `bcm6858_register_ports()`（参考 `D6856:5564`）注册 LAN1 netdev（初版 `lan1`），NAPI 用 dummy netdev；TX/RX ring 由 Stage2/RNR 微码部分决定，若未就绪先让 ndo_start_xmit 返回 `NETDEV_TX_OK` 并计数（给 Stage3c 用）。
- **不要**在 6858 内核里调用 `port/drivers/lport` 的 `ag_drv_*` 模块符号（模块是 `bcm_lport_phys.ko`，依赖 `bcm_support_probe`/`RU_REG` 全局表；直接内联寄存器读写更可控、更易验证）。`[推断]`

### 5.3 DTB 需补/改的属性

```dts
ethernet@82000000 {
    compatible = "brcm,bcm6858-xrdp-enet", "brcm,bcm6858";
    reg = <...>, <...>, <...>, <...>, <0x80138000 0x6000>, <0x8013d400 0x10>, ...;
    reg-names = ..., "lport", "lport-mdio", ...;
    interrupts = <GIC_SPI 160 IRQ_TYPE_LEVEL_HIGH>;   /* XRDP host queue 0 */
    mdio {
        phy1: ethernet-phy@2 { reg = <2>; };         /* LAN1 EGPHY addr2 */
        /* 后续：phy2@3, phy3@4, phy4@1 */
    };
    ports {
        port@1 { reg = <1>; label = "lan1"; phy-handle = <&phy1>; phy-mode = "gmii"; };
        /* 后续 port@2/3/0；port4=2500base-x 留给 Stage4 */
    };
};
```

- **必须改**：`lport-mdio` 的 `reg` 从 `0x8013c000/0x10` 改为 `0x8013d400/0x10`（若保留独立节点）；或删掉独立节点，统一从 `lport` 窗口 + 0x5400 计算。（`DTS:317-325`；`M9-6856-to-6858-map.md:214` 的旧建议基于错误的 SDK 头，需更正）
- 可选：增加 `lport-ports = <0x2>`（或模块参数），与 `lport_ports` 位图对应；`local-mac-address`/固定 MAC 由模块参数提供，先不依赖 nvmem。`[推断]`
- FPM `memory-region`/`no-map`（`M9-6856-to-6858-map.md:116,224`）属于 Stage2 netdev/BBH 路径，Stage3 若不走 FPM 零拷贝可先不改。

### 5.4 Stage1 缺陷清单（供 Stage3 修复）

| # | 位置 | 问题 | 证据/影响 |
|---|---|---|---|
| P0 | `DTS:325`、`S1:48-49`、`S1:280-303` | `lport-mdio` 基址用了 `0x8013c000`（= LPORT_CTRL） | 写 CMD/CFG 会改 `LPORT_CNTRL`(b[15:0])/读 `LPORT_REVISION`(RO)，MDIO scan 必失败且可能清端口 mux；应改 `0x8013d400`（`LP/lport_mdio.c:167`；`M8-coex-e1.md:61`；`M8-b1-results.md:208` p153 用 stock MDIO 成功） |
| P1 | `S1:408` | probe 内同步轮询 30 s（500ms×60） | 与 M8 p153「异步 0.6 s 才 Link Up」的观察不冲突但阻塞 probe；改为 delayed_work/phylib |
| P1 | `S1:642` 附近 | `interrupts` 只打印未 `request_irq` | Stage3c 需注册 GIC_SPI 160 或回退 hrtimer |
| P2 | `S1` 无 `bcm6858_lport` | 未调用 QEGPHY 上电/LPORT mux/MAB/XLMAC init | Stage3a/b 必须加，否则 XLMAC 默认态不可预期 |
| P2 | `DTS:348` | `phy-mode="gmii"` 未在驱动侧消费 | phylib 路径需映射为 `PHY_INTERFACE_MODE_GMII` |

---

## 6. 分步上板验证清单

> 原则：每步进入前先备份/记录寄存器 dump；上板动作由 lead 排期（本报告不执行）；每步失败立即回滚到上一步镜像或恢复寄存器默认。

### Stage 3a：寄存器只读/回读 + 端口复位（不打流）

| 项 | 改哪里 | 预期 dmesg/寄存器/抓包信号 | 失败假设 | 回滚 |
|---|---|---|---|---|
| a1 修 MDIO 基址 | `bcm6858_lport.c` 映射 `0x8013d400`；DTS `lport-mdio` 改 `0x8013d400/0x10` | dmesg 打印 MDIO base=0x8013d400；`scan` 读到 EGPHY addr2 `phy_id=0xae025381`，reg0=0x1140 reg1=0x79c9 reg9=0x0e00 | (1) LPORT 时钟/复位未开导致 MDIO 无响应；(2) MDIO 需要先写 LPORT_CNTRL gport_sel；(3) MDIO CMD data 偏移不是 AG 的 [15:0]（`LP/lport_mdio.c:150-170` 提到硬件 payload 不在 CMD[15:0]）→ 参考 stock 的 `lport_mdio_datashift/dataoff` 逻辑 | 撤回 DTS/驱动这一提交，回到 Stage1 镜像；仅改只读扫描 |
| a2 LPORT 只读快照 | 在 `snapshot` 中加 `LPORT_CNTRL@0x8013c000`、`XLMAC1_CTRL/MODE/RX_MAX_SIZE@0x8013c400`、`QEGPHY_STATUS@0x8013c048`、`MAB0@0x8013d700`、`INTR0/1@0x8013d500` | 读回地址/值与 AG 偏移自洽（如 `LPORT_CNTRL` gport_sel 位、`XLMAC1_CTRL` 复位默认）；无 Oops | (1) `RU_REG`/基址窗口错（用 `devm_ioremap` 整块 0x6000 直接读可排除）；(2) 门控未开返回 0/全 1（`clkgate-ag-addresses.md` 未列 LPORT 门控，但若全 0/全 F 要查） | 只读无害；若挂死（极低概率）放弃该地址只保留 XLMAC 固定偏移 |
| a3 QEGPHY 上电 + 复位 | `bcm6858_qgphy_init()` 按 §1.5 步骤 2–3，`enabled=0x2`（仅 port1） | dmesg 打印 `QEGPHY_STATUS PLL_LOCK=1`、`RECOVERED_CLK_LOCK` bit1=1；无 timeout | (1) PLL 参数/参考时钟与本板不符（stock 的 `pll_refclk_sel` 等值需照搬）；(2) `ext_pwr_down` 把 port1 关掉（端口位映射是 port 还是 bit）；(3) 电源 GPIO/板级差异 | 跳过 qgphy_init，仅保留只读；或逐项写并读回 `QEGPHY_CNTRL` |
| a4 XLMAC 软复位回读 | 对 lport1：`XLMAC_CTRL |= SOFT_RESET`，`udelay`，清 0，读回；写 `RX_MAX_SIZE=1522` 读回 | `XLMAC1_CTRL` b6 先 1 后 0；`RX_MAX_SIZE=0x5f2`；`TX_CTRL` pad_en 等回读一致 | (1) XLMAC 写不生效说明 lport1 时钟门/复位在别处（查 `LPORT_CNTRL`/`XLMAC_CONF`）；(2) lport1 索引不是 1（用 `0x80138400` 偏移确认） | 恢复写前读到的原值；重刷镜像 |

### Stage 3b：MAC enable + TX 单帧 / 内部 loopback

| 项 | 改哪里 | 预期 dmesg/寄存器/抓包信号 | 失败假设 | 回滚 |
|---|---|---|---|---|
| b1 本地回环 | `bcm6858_lport_enable(1, loopback=1)`：置 `LOCAL_LPBK`、`RX_MAX_SIZE=1522`、`TX_EN|RX_EN`，通过内核测试入口（`tx_test` 参数或 sysfs）发 1 帧 | MIB `GTX64/GTXPOK` +1、`GRX64/GRXPOK` +1（lport1）；无 `RX_ERR/over/under`；不发到外部 | (1) XLMAC 需要 `MAB`/switch 侧使能；(2) loopback 是 XGMII/MAC 侧差异；(3) 帧需含 preamble/CRC 配置（`TX_CTRL.crc_mode`） | 清 `TX_EN/RX_EN/LOCAL_LPBK`；保留只读 |
| b2 MAC enable（外发） | 清 loopback，打开 `TX_EN|RX_EN`，先不接 XRDP 发帧（预期无出口） | `XLMAC_CTRL` 读回 b0/b1=1；MIB `GTX64` 增长（说明 MAC 收下了 TX 帧，即便没出口） | (1) 端口没打开/egress 无通路，TX FIFO 满后计数停；(2) XLMAC 需要 MAB 的 TX_WRR_CTRL 权重/arb | 关闭 TX_EN/RX_EN |
| b3 验证端口->XRDP egress 映射（若 Stage2 的 BBH TX 已通） | 通过 Stage2 host TX ring 发送测试帧，依次扫描 LAN egress 候选（如 `0x20+(port<<6)` 与邻近值），同时读 lport1 MIB `GTXPOK`/`GRXPOK`（对端回包）、或外部抓包 | 只有一个 egress 值使 lport1 MIB TX 增长或对端收到；dmesg 打印命中的 egress | (1) 6858 egress 编码与 6856 完全不同（XLIF gport 编码）；(2) 需要 XRDP flow/端口使能（crysister 微码未配） | 只做只读 MIB 统计，不持久化；恢复 MAC disable |
| b4 外部 link（仅 read） | phylib/轮询读 BMSR/link，接 LAN1 网线 | `Link Up 1000/full`，`pause rx=1 tx=1`；`xlmac_rx_max_size=1522` | PHY 自协商/EGPHY 初始化（qgphy 未上电则一直 link down） | 无写入 |

### Stage 3c：netdev + NAPI + ping / iperf LAN1

| 项 | 改哪里 | 预期 dmesg/寄存器/抓包信号 | 失败假设 | 回滚 |
|---|---|---|---|---|
| c1 netdev 注册 | `bcm6858_register_ports()` 注册 `lan1`（lport1，MAC 固定或模块参数），`netif_napi_add` + dummy netdev，`ndo_open` 里 link_cfg + enable | `ip link` 见 `lan1`；`ip link set lan1 up` 成功；`carrier` 跟随 link | (1) `phy_connect` 找不到/PHY id 不匹配（genphy 可读）；(2) netdev 未注册/名字冲突 | 去掉 netdev 注册，保留 Stage3b |
| c2 RX 路径 | `rx_poll` 从 BBH host RX ring（core0 `0x82d02000`）取 64×16B BE 描述符，`spbpm_buf` 映射取包，SBPM 归还；IRQ GIC_SPI 160（失败回退 hrtimer） | `cat /proc/interrupts` 见 160 计数增长；`ip -s link` RX packets 增长；tcpdump 见 ARP/ICMP；`napi` 不饿死 | (1) 6858 host ring 偏移未知（BBH AG 无 0x800/0xc00）；(2) 6858 RNR Core0 微码未跑/上下文 0x80 布局未改，无包交付；(3) 描述符格式/字节序差异；(4) SBPM 归还时序差异 | 保留 host ring 只读 dump，不启动 NAPI；退到 hrtimer 轮询观测 |
| c3 TX 路径 | `ndo_start_xmit` 写 host TX ring（或 legacy `BBH_TX_HDR`+`BBH_TX_EGRESS`），用 b3 验证的 egress；FPM 零拷贝可先关（用 SBPM/copy 路径） | `ip -s link` TX packets 增长；对端抓到 ARP/ICMP；`ping` 通；`iperf3` 有吞吐 | (1) TX ring 门铃/`TX_SEQ` 语义差异；(2) egress 错则帧被丢弃；(3) FPM 池未配/`no-map` 冲突 | 关闭 TX queue（返回 `NETDEV_TX_OK` 丢弃），仅保留 RX |
| c4 多口扩展（**已完成 m9w27–m9w30**） | `lport_ports=0xf`，逐口 phy_connect（addr1..4）；先只开 port1，再 port2/3，最后 port0 | 每口 `ip link` up/down 正常、link 状态随网线变化；各口 MIB 计数独立 | port0 是 CFE/TFTP 管理口，误操作可能断管理通路（M8 p153 特意只动 0x2）；port 编号/mux 位映射差异 | 立即把 `lport_ports` 掩码改回 0x2 并重刷；不持久化启动脚本 |

---

## 7. 未知清单与最大风险（≤12）

| # | 未知/风险 | 影响 | 下一步证据 |
|---|---|---|---|
| 1 | **6858 BBH host RX/TX ring 偏移/格式**（6856 `+0x800/+0xc00` 在 AG 无记录；BBH_TX 只有 DDR PD 基址类寄存器 `+0x400..`） | c2/c3 完全卡住；决定 RX 从哪读、TX 往哪写 | 上板读 BBH core0 TX/RX 复位值 + 参考 stock `cfe-ref.md:114-116` DDR ring；必要时写只读探测 |
| 2 | **LPORT 端口 -> XRDP/BBH TX egress 编码**（6856 `0x20+(port<<6)` 是否适用于 6858 未知） | TX 发不出去或发错口 | Stage3b b3 MIB GTX 扫描；静态补 6858 RDP egress 表 |
| 3 | **MDIO 基址/数据位域**：Stage1 用错 0x8013c000；另外 stock 注释称硬件 payload 不在 CMD[15:0]（有 `datashift/dataoff` 适配逻辑） | a1 扫描失败；修错基址后仍可能读错数据 | 读 `LP/lport_mdio.c:123-170,227-286` 的 `bgw_mdio_mode/dataoff` 适配代码；上板先做 CFG 回读与 CMD 只读 |
| 4 | **QEGPHY 上电参数/时钟**：PLL 参数、`ext_pwr_down` 位映射（port 还是 bit）、端口使能 `enabled` 位 | PHY 不 link、PLL 不锁 | 照搬 `LP/lport_drv.c:533-620`，Stage3a 逐项读回；查 boardparms 端口使能位 |
| 5 | **XLMAC 写访问是否需要先门控/时钟/`LPORT_CNTRL` mux**：stock 依赖 U-Boot/CFE 遗留态，内核冷启动不确定 | XLMAC 读回全 0/全 F，寄存器写不生效 | a2/a4 只读/写回读；对照 stock 启动时 offset 值；检查 `clkgate-ag-addresses.md` 之外的 LPORT 门控（如果有） |
| 6 | **XLMAC 中断是否必要**：link 中断只用 port0..6 7 位，且 M9 首阶段建议不注册 LPORT IRQ | link 变化不及时 | 先用 phylib/500ms 轮询；后续再评估 GIC_SPI 58/60；注意 INTR 块偏移 0x100 与 `SDKH` 0x18 的冲突需读回确认 |
| 7 | **6858 RNR Core0 微码/上下文 0x80 布局是否已适配**（Stage2 是否完成） | RX 无包交付到 host ring，即使 MAC/MDIO 全对 | 依赖 Stage2 交付；Stage3 仅在其上验证；若未就绪退到 b1/b2 只测 MAC 自环 |
| 8 | **多口队列/QoS 模型**：crysister 无 QM 队列（6856 `qm_q=160+port` 不适用）；LPORT MAB WRR/权重是否需要按口配置 | 多口并发时丢包/饿死 | 首版仅 port1，单队列；多口扩展时按 lport MAB `p1..p4_weight` 与 TX egress 映射扩展；不引入 stock RDP 调度器 |
| 9 | **`XLMAC_MODE` 速度/双工与 PHY 自协商一致性**：XLMAC 无显式 duplex 位；`cfg_set` 在 stock 中 1000 分支返回 -1 被忽略（`M8-netdev-phy.md:37`） | link up 但速率/双工不对，丢包或协商失败 | Stage3b b4 读 `XLMAC_MODE` + `MIB`；实测 ping/iperf；必要时只依赖 PHY 自协商，不强行改 XLMAC |
| 10 | **MAC 地址字节序**：`mac_drv_lport.c:174-205` 有反序 `mac_addr[5-i]` 再按 uint64 写入 `TX_MAC_SA` | 源 MAC 变成 byte-reversed，抓包异常/桥接学错 | Stage3a 写已知 MAC 后读回 8B 槽（`XLMAC_TX_MAC_SA` 0x28 / `RX_MAC_SA` 0x38）确认布局 |
| 11 | **port0 管理口安全**：`lport_ports` 位图/CFE 管理口共用 port0；p153 特意只起 0x2；多口扩展误动 port0 会断管理网 | 板子失联，只能重刷/串口恢复 | 多口阶段先 port2/3，port0 最后并确认 CFE 走哪个口；每步可回滚镜像 |
| 12 | **2.5G/BCM54991 与 SFP**：外部 PHY 需要固件/专用驱动、XFI SerDes；SFP=PON 无 netdev；Stage3 不触及 | 用户若期望 2.5G 口或 SFP 在 Stage3 出现会落空；后续 Stage4 需单独立项 | 边界写在方案里：Stage3 仅 4×GPHY(lport0..3) 中的 LAN1 起步；XFI/SFP 明确延期 |

---

## 8. 搁置/不确定项

- `XLMAC_CONF`/`MIB_CONF` 与 `LPORT_LED` 的精确基址来自早期 M8 汇总，本轮未逐条重验（标 `[推断]`）；优先级低，不影响 Stage3a–c 主线。
- `LP/lport_mdio.c` 已被 BGW320 适配（`bgw_mdio_mode/dataoff`、`#125/#157` 注释），Stage3 若内联 MDIO 实现，务必以该文件为准而非只照抄 AG 的 CMD[15:0]；本轮未逐行通读其数据移位逻辑，建议实现前读 `:123-300`。
- 6858 `tx_egress`/BBH host ring 与 RNR 微码的接口属于 Stage2 范围；Stage3 只定义 MAC/LPORT 层及 netdev 挂接点，两者以 `bcm6858_lport` 函数 API 解耦。
- M8 stock RDP 的 `q268->ring0/q256` 结论属于 stock RDP 路径，不移植到 crysister 栈（`M9-6856-to-6858-map.md:34`）；本报告未将其作为 Stage3 依赖。
- 本报告未做任何 git/构建/板级操作；Stage1 已编译验证仅指 `work/m9-port/stage1.patch` 的编译通过（`M9-build-recon.md:120-122`），m9a 首启未完成（`M9-build-recon.md:118-119`）。
