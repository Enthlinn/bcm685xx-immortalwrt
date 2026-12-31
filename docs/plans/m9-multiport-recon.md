# M9 多口（LAN2 / LAN3）静态侦查报告

- 日期：2026-12-29
- 角色：netdev-recon（只读调研；本报告为唯一产物，未改代码、未构建、未占板/未用 HA）
- 基线：`work/m9-build/owrt-crysister` HEAD `d9559e98`；驱动 `target/linux/bcmbca/files-6.18/drivers/net/ethernet/broadcom/bcm6856_xrdp/bcm6858_xrdp_main.c`（5516 行，工作树有未提交修改）
- 约束：板子归 s3b-impl（m9w25）使用；本报告只给读值/判据/顺序，所有写寄存器动作留待 s3b-impl 执行
- 置信度标注：`[确]` 有源码/日志/寄存器实证；`[推]` 由表结构或既有结论推导，需只读核对；`[待核]` 未决问题（见 §5）

> **实测回填（2026-12-29 22:24，m9w31a 文档收敛）**：本文为 m9w25 前的静态调研。后续实测见 §5.1（m9w26）、§5.2（m9w27）、§5.3（m9w29）、§5.4（m9w30）；§5 未决清单多数已结案（见 §5 头部状态与 §5.5 最终状态表）。多口收尾汇总见 `M9-WRAPUP.md` §0.1。

---

## 0. 结论速览

1. **LAN1/LAN2/LAN3 是同一 XLMAC block（block 0）的 port 1/2/3，结构完全同构**：分别对应 SDK 的 `XLMAC0_1_2P5G` / `XLMAC0_2_1G` / `XLMAC0_3_1G`，BB_ID_RX = 33/35/37，BB_ID_TX = 34/36/38，BBH_TX 实例 1/2/3（`0x82d04000`/`0x82d08000`/`0x82d0c000`），DS 队列 q=161/162/163，CFE RX flow = 289/291/293，MDIO 地址 = 2/3/4。`[确]`（§1）
2. **TX 可复用同一条 CFE 旧 CPU_TX 环**（core2 image2 + `0x1380`，8 slot）：CFE stock 自己就是 `first_level_q = 160 + active_tx_port` 写同一条环，再由 DS TM scheduler/BBH 表把它选到对应 BBH_TX 实例；所以 LAN2/3 不需要新环，只需把描述符 `first_level_q` 改成 162/163。desc 的 `lan` 是 1 bit 标志（不是口索引），LAN1 的 `byte8=0x14` 对 1/2/3 口通用。`[确]`
3. **RX 是单环共享**：CFE 只建一条 ring0 + feed（core1 image1，`+0x3000` / `+0x0ce0`），7 个 flow 全部配好且 `vport_to_cpu_obj[0..39]=0`；驱动 `rx_consume()` **不检查**描述符里的 vp/lan/flow，全部送进同一个 `eth0`。因此 LAN2/3 的包一旦进 ring0，**默认会混入同一个 netdev**；要按口分 netdev 必须在 desc 上用 `vp = (b[8]>>1)&0x1f` 做 demux。`[确+推]`
4. **首要纠偏（影响 flow 相关改动）**：按 CFE 源码，LAN1 的 RX flow 是 **289**（`BB_ID_RX_XLMAC0_1_2P5G=33` → `256+33`），不是 295；**295 是 port4**（`XLMAC1_0_RGMII=39`）。实测 `RX_FLOW[295]=0x2000`（vport=4）与 CFE 映射自洽。`M9-stage3b-rx-research.md:122,140` 与 `M9-WRAPUP.md:123` 的“LAN1 flow=295 / RX_FLOW[295]”口径需更正。**m9w26 已实测定案：287/289/291/293/295 = 0x0000/0x0800/0x1000/0x1800/0x2000（vport 0/1/2/3/4）→ LAN1=289、LAN2=291、LAN3=293、port4=295**（见 §5.1）。`[确（源码）+推（读值）]`
5. **驱动的本口硬编码集中在 12 处**（§2.1）；最小改动 = 一张 3 项 `port_cfg` 参数表 + QEGPHY 电源掩码 + PHY 扫描/link + 可选多 netdev。**不建议**为多口重写 fw/新环，也不使用 DSA（硬件不是交换芯片）。`[推]`
6. **2.5G/SFP/WAN 与 LAN2/3 无关**：2.5G 是 port4 的外部 BCM54991L XFI（PhyId4=0x1e），SFP 座是 PON 光口（无独立 netdev），WAN/PON 在 BBH_TX/RX 实例 8（`0x80170000`/`0x80172000`）；PON 数据面未打通，应单独立项。`[确+推]`

---

## 1. 端口 ↔ 硬件映射

### 1.1 总表

| 项 | LAN1=lport1（已验；外壳 LAN4） | LAN2=lport2（已验；外壳 LAN3） | LAN3=lport3（已验；外壳 LAN2） | LAN4/port0（管理候选，勿动；无外壳 RJ45） | 2.5G/SFP/WAN（边界） |
|---|---|---|---|---|---|
| 板级口（外壳丝印） | 外壳 LAN4 | 外壳 LAN3 | 外壳 LAN2 | 无外壳 RJ45（CFE/TFTP 管理候选） | 外壳 LAN1(5G) / WAN 顶=PON |
| LPORT port | 1 | 2 | 3 | 0 | 4 |
| 片内 PHY mode | EGPHY（`GPORT_SEL_1=0`） | EGPHY（`GPORT_SEL_2=0`） | EGPHY（`GPORT_SEL_3=0`） | EGPHY（`GPORT_SEL_0=0`，`P0_MODE=0`） | SERDES/XFI（`GPORT_SEL_4=1`，`P4_MODE=1`） |
| XLMAC 寄存器基址（`xlmac_base`） | `lport+0x400` | `lport+0x800` | `lport+0xc00` | `lport+0x000` | 第二 block port0：`lport+0x2000` |
| SDK EMAC 名 | `XLMAC0_1_2P5G` | `XLMAC0_2_1G` | `XLMAC0_3_1G` | `XLMAC0_0_10G` | `XLMAC1_0_RGMII`(XFI) |
| EMAC index / BB_ID_RX / BB_ID_TX | 1 / 33 / 34 | 2 / 35 / 36 | 3 / 37 / 38 | 0 / 31 / 32 | 4 / 39 / 40 |
| MDIO addr（`phy_phyad+port`） | 2（实测 0xae025381） | 3（**已验 m9w29**） | 4（**已验 m9w30**） | 1 `[推]` | 0x1e（外部 BCM54991L `[推]`） |
| 板参 PhyId | `0x02` → eth4 | `0x03` → eth3 | `0x04` → eth2 | `0x01` → eth0 | `0x1e|XFI|EXT` → eth1 |
| DTS 现状 | `phy@2` / `port@1`（label lan1） | 无节点 | 无节点 | 无节点 | 无节点 |
| BBH_TX 实例 | 1 (`0x82d04000`) | 2 (`0x82d08000`) | 3 (`0x82d0c000`) | 0 (`0x82d00000`) | 8 PON (`0x80170000`) / port4 用实例 4 (`0x82d10000`) `[推]` |
| BBH_RX 实例 | 1 (`0x82d06000`) `[推]` | 2 (`0x82d0a000`) `[推]` | 3 (`0x82d0e000`) `[推]` | 0 (`0x82d02000`) | 8 PON (`0x80172000`) |
| CFE DS 队列 q（`first_level_q`） | 161 | 162 | 163 | 164（B0 swap） | 160（B0 swap）/ 165 / 166 |
| CFE basic scheduler 索引 | 1（= q-160） | 2 | 3 | 4（swap 后沿 i 索引） | — |
| CFE RX flow（`256+BB_ID_RX`） | **289** | **291** | **293** | 287 | 295（port4） |
| CFE RX flow vport（`i`） | 1 | 2 | 3 | 0 | 4 |
| M8 RDD fw flow→vport（对照） | 289→vport2 | 291→vport3 | 293→vport4 | 287→vport5 | 295→vport1 |
| 驱动现状 | 全部硬编码在 port1 | 未初始化 | 未初始化 | 未初始化 | 未做 |

> 命名坑：M9 文档里的“XLMAC1 / XLMAC2 / XLMAC3”= **LPORT port 1/2/3** 的 per-port XLMAC 窗口（`lport+0x400/0x800/0xc00`），在 SDK 命名里对应 `XLMAC0_1/2/3`。SDK 的 `XLMAC1_0_RGMII` 指第二 block port0（= LPORT port4），不是 LAN1。下文统一用 **port 号**。

### 1.2 逐项证据与不确定性

**(a) LPORT 结构、mux、寄存器位**

- LPORT 两个 XLMAC block × 4 port：`port/drivers/lport/lport_drv.c:69-95`（注释：XLMAC0 管 port0..3，XLMAC1 管 port4..7；`PORT_RGMII` 只允许 port≥4，`PORT_GPHY` 只允许 port≤3，`PORT_XFI` 只允许 port0/4，`:112-127`）。
- `E_LPORT_MUX_REG { SERDES=1, RGMII=0, EGPHY=0 }`（`lport_drv.c:98-103`）；`lport_mux_init()` 对 port0..3 非 SERDES 写 `GPORT_SEL_n = 0`（EGPHY/RGMII 共用值 0，靠 port 号区分，`:361-400`）。
- `LPORT_CNTRL` 位定义：`GPORT_SEL_0..7` = bit0..7，`P0_MODE` = bit8，`P4_MODE` = bit9（`kernel-4.1.45/kernel-include/shared/opensource/drv/lport/ag/BCM6858_A0_LPORT_AG.h:2558-2606`；`LPORT_CNTRL` 寄存器 offset 0）。
- CFE 实测 `LPORT_CNTRL = 0x210`（`docs/plans/M9-6856-to-6858-map.md:65`；`M9-stage3-port-map.md:187-189`）= `P4_MODE(bit9)=1` + `GPORT_SEL_4(bit4)=1` → port4 为 SERDES/XFI，**port0..3 均为 EGPHY**。因此 LAN2/3 的 mux 位本来就是 0，无需写 `LPORT_CNTRL`（更不要碰 `P0_MODE`）。
- 驱动 `bcm6858_xlmac_base()`：`lport + (port&3)*0x400 + (port>=4 ? 0x2000 : 0)`（`bcm6858_xrdp_main.c:1888-1891`）——LAN2 = `+0x800`、LAN3 = `+0xc00`。
- 驱动 `stage3_lport()` 目前只清 `BIT(1)|BIT(8)`、按 `port=1` 写 LPORT_MAB（`bcm6858_xrdp_main.c:1968-2064`）。`BIT(8)` 是 `P0_MODE`，对 port1 不需要清；LAN2/3 也不要碰（属 port0 管理口）。

**(b) QEGPHY 电源/复位/PHY 地址**

- QEGPHY 寄存器在 `LPORT_CTRL` block：`QEGPHY_CNTRL` offset `0x44`，`QEGPHY_STATUS` `0x48`，`QEGPHY_TEST_CNTRL` `0x40`（`BCM6858_A0_LPORT_AG.h:5876`、驱动 `:1928-1966`）。
- `QEGPHY_CNTRL` 字段（`BCM6858_A0_LPORT_AG.h:2653-2696`）：`EXT_PWR_DOWN` bits[4:1]（mask `0x1e`，shift 1，4 bit = port0..3 各自掉电位，**1=掉电，0=上电**）；`PHY_RESET` bit8（全局）；`CK25_EN` bit7；`IDDQ_GLOBAL_PWR` bit6；`FORCE_DLL_EN` bit5；`IDDQ_BIAS` bit0；`PHY_PHYAD` bits[16:12]（mask `0x1f000`）。
- stock 语义：`qegphy_init()` 先清 IDDQ（bit6/0）、置 RESET（bit8）、再写 `ext_pwr_down = ~ports_enabled & 0x0f`（bit i 对应 port i；port 使能 = `prt_mux_sel[i]==PORT_GPHY` 则 `ports_enabled |= 1<<i`），最后撤 RESET（`port/drivers/lport/lport_drv.c:533-606`）。
- 驱动 `stage3_qgphy()` 目前按 **仅 port1**：`ports_enabled=0x2` → `(~0x2 & 0xf) << 1 = 0x1a`（port0/2/3 掉电，仅 port1 上电；`bcm6858_xrdp_main.c:1945-1953`）。LAN2/3 需改为 `~(0x2|0x4)&0xf = 0x9`（LAN1+2）或 `~0xe&0xf = 0x1`（LAN1+2+3）。
- PHY MDIO 地址 = `qegphy_cntrl.phy_phyad + port`（`lport_drv.c:1008-1011`），M9 文档定为 `addr = port+1`（`M9-stage3-lport-mac-design.md:211-212`），即 LAN1→2、LAN2→3、LAN3→4。M9 MDIO scan 实测 addr1..4 都返回 `0xae025381`（EGPHY 别名），5/7/8 ERR，6 随机（`M9-lport-mdio-static.md` / 本任务背景）；addr2 已确认 LAN1（`M8-b1-results.md:208`）。
- 板参 PHY：`PhyId0=0x01`(eth0)、`PhyId1=0x02`(eth4)、`PhyId2=0x03`(eth3)、`PhyId3=0x04`(eth2)、`PhyId4=0x1e|XFI|EXT`(eth1，BCM54991L)（`port/support/boardparms.c:1579-1638`；`docs/plans/M9-stage3-lport-mac-design.md:172-175`；`M8-netdev-phy.md:155`）。`PhyId0..3` 与 port 号一一对应，支持 addr=port+1。

**(c) EMAC ↔ BB_ID ↔ BBH 实例 ↔ 队列/flow**

- BB_ID 枚举（`vendor/broadcom-sdk/rdp/projects/XRDP_CFE/drivers/rdd/rdd_data_structures_auto.h:3954-3975`）：`XLMAC0_0_10G=31/32`、`XLMAC0_1_2P5G=33/34`、`XLMAC0_2_1G=35/36`、`XLMAC0_3_1G=37/38`、`XLMAC1_0_RGMII=39/40`、`XLMAC1_1_RGMII=41/42`、`XLMAC1_2_RGMII=43/44`、`PON_ETH=45/46`。
- emac index → BB_ID（`vendor/broadcom-sdk/rdp/projects/XRDP_CFE/drivers/rdd/rdd_init.c:56-107`）：index 0..6 = `{XLMAC1_0_RGMII, XLMAC0_1_2P5G, XLMAC0_2_1G, XLMAC0_3_1G, XLMAC0_0_10G, XLMAC1_1_RGMII, XLMAC1_2_RGMII}`，即 emac index 1/2/3 = LAN1/LAN2/LAN3（SDK `XLMAC0_1/2/3`）；`rx_flow_to_vport[256+39]=RDD_LAN0_VPORT(=1)`、`[256+33]=LAN1(2)`、`[256+35]=LAN2(3)`、`[256+37]=LAN3(4)`、`[256+31]=LAN4(5)`（后者是 M8 RDD 固件口径，与 CFE 差 1，见下）。
- `rdp_platform.h:140-154` 的 `bbh_id` 枚举：`0=XLMAC1_0_RGMII,1=XLMAC0_1_2P5G,2=XLMAC0_2_1G,3=XLMAC0_3_1G,4=XLMAC0_0_10G,5=XLMAC1_1_RGMII,6=XLMAC1_2_RGMII,7=XLMAC1_3_RGMII,8=PON`。BBH 实例下标 = bbh_id。
- BBH_TX 实例地址表（`vendor/broadcom-sdk/rdp/drivers/rdp_subsystem/BCM6858/autogen/bbh_tx/XRDP_BBH_TX_AG.c:6419-6430`）：`{0x82d00000, 0x82d04000, 0x82d08000, 0x82d0c000, 0x82d10000, 0x82d14000, 0x82d18000, 0x82d1c000, 0x80170000(PON)}`。BBH_RX 实例表（`.../bbh_rx/XRDP_BBH_RX_AG.c:6343-6352`）：`{0x82d02000, 0x82d06000, 0x82d0a000, 0x82d0e000, 0x82d12000, 0x82d16000, 0x82d1a000, 0x82d1e000, 0x80172000}`，同下标。**因此 LAN1/2/3 → BBH_TX1/2/3 = `0x82d04000/0x82d08000/0x82d0c000`，BBH_RX1/2/3 = `0x82d06000/0x82d0a000/0x82d0e000`**（BBH_RX 为 `[推]`，待只读核对，见 §5-2）。
- CFE 启动配置（`CFE-0034-source/sdkroot/cfe/cfe/board/bcm63xx_ram/src/dev_bcm63xx_eth_impl3.c:261-352 cpu_ring_and_scheduler_init`）：
  - `flow_map[] = {BB_ID_RX_XLMAC0_0_10G(31), XLMAC0_1_2P5G(33), XLMAC0_2_1G(35), XLMAC0_3_1G(37), XLMAC1_0_RGMII(39), XLMAC1_1_RGMII(41), XLMAC1_2_RGMII(43)}`（`:277-280`），`num_of_queues=7`。
  - 对 i=0..6：`basic_sched_cfg.bbh_queue_index=i` → `rdd_basic_scheduler_cfg(ds, i, ...)`（`:317-325`）；`qm_queue_index = QM_QUEUE_INDEX_DS_FIRST + i`，唯 `#ifdef BCM6858B0` 的 i==0/i==4 做 swap（i==0→`160+(4-0)=164`，i==4→`160+(4-4)=160`，`:326-331`；`BCM6858B0` 在 `CFE-0034-source/sdkroot/cfe/build/broadcom/bcm63xx_ram/Makefile:260` 定义）；`rdd_set_queue_enable(q,1)`；`rdd_rx_flow_cfg(256+flow_map[i], 0, i, 0)`（`:336-350`）。
  - `rdd_rx_flow_cfg(flow, destination, vport, counter)` 字段顺序见 `CFE-0034-source/sdkroot/rdp/drivers/rdd/xrdp/rdd_common.c:128-152` / `rdd_common.h:135`（`FLOW_DEST / VIRTUAL_PORT / CNTR_ID`）。
  - → **LAN1: q=161, sched=1, bbhq=1, flow=289, vport=1；LAN2: q=162, sched=2, bbhq=2, flow=291, vport=2；LAN3: q=163, sched=3, bbhq=3, flow=293, vport=3；port4: q=160, sched=4, flow=295, vport=4；port0: q=164, sched=0, flow=287, vport=0；i=5/6: q=165/166, flow 297/299**。
- DS TM 表内容（`CFE-0034-source/sdkroot/rdp/firmware/tm/xrdp/basic_scheduler/rdd_basic_scheduler.c:45-100`）：`rdd_basic_scheduler_cfg` 在 DS 下 `#ifdef XRDP_BBH_PER_LAN_PORT` 写 `BBH_QUEUE = rdpa_emac_to_bb_id_tx[cfg->bbh_queue_index]`（`:79`；`XRDP_BBH_PER_LAN_PORT` 定义于 `CFE-0034-source/sdkroot/rdp/projects/XRDP_CFE/make.proj_flags:21`），并写 `basic_scheduler_to_bbh_queue[scheduler]=bbh_queue_index`；`rdd_basic_scheduler_queue_cfg`（`:130-171`）把 `qm_queue_index` 映射到 scheduler 队列：`QUEUE_INDEX = qm_queue_index - first_queue_index`，因此 **`qm_queue_index=161 → scheduler 1 → bbhq 1 → BBH_TX1`**；`rdd_bbh_queue_init`（`CFE-0034-source/sdkroot/rdp/projects/PON_6858/drivers/rdd/rdd_scheduling.c:42-105`）DS BBH queue 表 8 项：
  - entry0 → `BB_ID_TX_XLMAC1_0_RGMII(40)`，entry1 → 34(`XLMAC0_1_2P5G`)，entry2 → 36(`XLMAC0_2_1G`)，entry3 → 38(`XLMAC0_3_1G`)，entry4 → 32(`XLMAC0_0_10G`)，entry5 → 42，entry6 → 44，entry7 → 52。
  - i=1/2/3/5/6 自洽；**i=0 的 TX dest=40 与 RX BB_ID=31 交叉**（B0 板级映射/命名遗留），只影响 port0/port4 的 10G 口径，不影响 LAN2/3，但 LAN4 前必须查清（§5-6）。
- TX 描述符布局（`CFE-0034-source/sdkroot/rdp/projects/XRDP_CFE/drivers/rdd/rdd_data_structures_auto.h:2719-2801`，BE 分支）：word0 `valid` bit31、`first_level_q` bits[30:22]（9 bit）、`abs_data1` bits[21:0]；word1 `abs_data0` bits[31:14]（18 bit）、`packet_length` bits[13:0]；byte8 `do_not_recycle` bit4、**`lan` bit2（1 bit 标志，不是口号）**、`wan_flow_source_port` bits[2:? 8 bit]；byte10 `sbpm_copy` bit4；byte12 `abs` bit5。与驱动 `stage3_send_arp()` 注释与赋值一致（`bcm6858_xrdp_main.c:2377-2395`）。
- CFE stock TX：`cpu_tx_descriptor.first_level_q = QM_QUEUE_INDEX_DS_FIRST + sc->active_tx_port`（`dev_bcm63xx_eth_impl3.c:880`），且用同一条 CPU_TX 环 + `drv_qm_cpu_tx(..., QM_QUEUE_CPU_TX_EGRESS=257, ...)`（`:882`）→ 证明“单环 + per-port first_level_q”是 stock 原生用法。
- QM/RX：CFE 建一条 feed ring + 一条 data ring（`cpu_ring_idx=0`，`:297-309`），全部 7 个 flow 共用；M9 实测 ring0/feed 落在 core1 image1（`m1+0x3000` / `m1+0x0ce0`，驱动 `:2510-2514`、`:2563-2564`、`:4017-4018`）；flow 表也在 core1 内存：flow 295 在 `m1+0x024e` = 295×2（每项 2 字节），因此 **flow n 的地址 = `m1 + 2*n`**（flow 289→`0x242`，291→`0x246`，293→`0x24a`，295→`0x24e`）。支持：`M9-stage3b-rx-research.md:122`；实测 `RX_FLOW[295]=0x2000`（`board-m9w20-t4.log:919`、`board-m9w24-t12.log:919`；驱动解析 `:2686-2693`，raw `[0x20,0x00]` → vport=(0x20>>3)=4）。
- `VPORT_TO_CPU_OBJ[0..39]=0`（`CFE-0034-source/sdkroot/rdp/drivers/rdd/xrdp/rdd_cpu_rx.c:195-203`，`rdd_cpu_vport_cpu_obj_init(0)`；M9 研究 `M9-stage3b-rx-research.md:126,206,212`）→ 所有 vport 的 CPU 路由走同一 CPU object（CPU0/ring0）。
- 驱动 `rx` 现只映射 BBH_RX0（`bcm6858_xrdp_main.c:5388`，DTS `bbh-rx=<0x82d02000 0x2000>`），BBH_RX1..3 未映射/未读；`BBH_RX_ADDRS` 在 `xrdp` 大窗口内（`xrdp` reg `<0x82000000 0xe51000>` 覆盖 `0x82d0a000`），只读可用 `priv->xrdp + (addr-0x82000000)`。

**(d) 2.5G / SFP / WAN（一句带过）**

- 2.5G = LPORT port4 外部 BCM54991L XFI（`PhyId4=0x1e|BP_XFI|BP_PHY_EXTERNAL`，`boardparms.c` 同段；`M9-stage3-lport-mac-design.md:178`）；port4 走第二 XLMAC block（`lport+0x2000`）、BBH_TX/RX 实例 4（`0x82d10000`/`0x82d12000` `[推]`）、CFE flow 295/vport4/q160；`port/enet` 有 `phy_drv_ext3.c`/`bcm54991_b0_firmware.h`，XRDP 路线无实现。
- SFP 座是 PON 光口、无独立 netdev（`M8-netdev-phy.md:141-145`）；WAN/PON 走 BBH 实例 8（`0x80170000`/`0x80172000`），PON 数据面（PON MAC/OMCI/GPON）未打通；`port/support/bcm_wan_serdes.c` 只有 SerDes 上电。
- **M9 范围只做 port 1/2/3**；上述留给 2.5G/WAN 独立任务。

---

## 2. 驱动在本口硬编码的内容与最小改动

### 2.1 硬编码清单（`bcm6858_xrdp_main.c` 当前工作树）

| # | 位置 | 现硬编码 | 多口需要 | 备注 |
|---|---|---|---|---|
| 1 | `:1828` | `BCM6858_STAGE3_LAN_PORT 1u` | 每口参数 `port` | 被 `qgphy`/`lport`/`bbh_tx`/`send`/RX/`xmit` 等 20+ 处引用 |
| 2 | `:1829` | `BCM6858_STAGE3_Q 257u`（`QM_QUEUE_CPU_TX_EGRESS`） | 保持 257（共用 QM egress 队列） | 不是口参数 |
| 3 | `:1830` | `BCM6858_STAGE3_FIRST_Q 161u` | **161/162/163**（`160+port`） | 写进 TX desc `first_level_q`（`:2383`、`:3930`）与 DS 表探测（`:2133-2156`） |
| 4 | `:1831-1832` | `STAGE3_BOARD_IP .77` / `TARGET_IP .100` | 仅 ARP/ICMP 自测用，多口无需改 | — |
| 5 | `:1877` | `stage3_mac[6]` 固定 MAC | 每口唯一 MAC（bridge 多 netdev 必须） | 单 netdev 时可不改 |
| 6 | `:1878-1887` | `bbh_tx_inst(priv, inst)`，调用处传 `STAGE3_LAN_PORT`（`:2337`、`:2762`、`:3853`、`:4431`） | 传 `port`（1/2/3）→ BBH_TX1/2/3 | `bbh_tx_all` 已 ioremap `0x20000`（`:5386`），覆盖 8 实例 |
| 7 | `:107`、`:625`、`:678-681` | `BCM6858_PHY_ID 2`，`mdiobus_get_phy(bus,2)`，`link_work` 只 poll addr2 | per-port addr 2/3/4；`link_work` 逐口 poll；`net_open` 的 `netif_carrier_on`（`:4216`）不能无条件 | DTS 只有 `phy@2` |
| 8 | `:1928-1966` | `stage3_qgphy` 固定 `ports_enabled=0x2`、`ext_pwr_down=(~0x2&0xf)<<1` | `~(port_mask)&0xf`；LAN1+2 → `0x9<<1`，LAN1+2+3 → `0x1<<1`；port0 保持掉电 | 另有 `already powered/locked` 提前返回路径（`:1941`），加口时要绕过或重做序列 |
| 9 | `:1968-2064` | `stage3_lport` 固定 port1：清 `LPORT_CNTRL BIT(1)|BIT(8)`、MAB bit `1<<port`/`1<<(8+port)`、WRR `BIT(16)|(1<<(4+port))`、XLMAC 各寄存器 | 参数化 port；**不要清 P0_MODE(bit8)**；MAB WRR 公式需修正（见 §2.2） | XLMAC 软复位/`TX_CTRL`/`RX_CTRL`/PAUSE/EEE/RX_MAX/SA/MODE 序列可直接复用 |
| 10 | `:2339`、`:3857` | `ring = mem2 + 0x1380` + `next_slot=4`（`:2332`、`:4339`） | 保持共享单环；多口并发共用 `tx_lock`，可继续 per-desc 选口 | 见 §1.2(c) CFE 同环证据 |
| 11 | `:2510-2514`、`:2686` | `M1_RING0 0x3000`、`M1_FEED 0x0ce0`、`M1_FLOW295 0x024e` | ring/feed 不变；flow 探测点改 `2*n`（LAN1=289→`0x242`，LAN2=291→`0x246`，LAN3=293→`0x24a`） | FLOW295 只是探测地址，不是数据面必需 |
| 12 | `:4008-4135`（`rx_consume`）、`:4345-4370`、`:4364`、`:4409` | 单 netdev；RX 不检查 desc 的 `vp/lan/flow`；`rx_hold` 深度 16 共用 | 单 netdev 阶段可不改；分口 netdev 需解析 `vp=(b[8]>>1)&0x1f`、`lan=b[8]>>7` 与 `flow` 字段（`:2616-2621`）做 demux，并为每口 `netdev_alloc_skb` + 统计 | **3 口共用 `rx_hold[16]` 会放大溢出**，需要加深或按口计数 `[推]` |
| 13 | DTS `bcm96858-bgw320-505.dts:316-355` | `mdio` 仅 `phy@2`；`ports` 仅 `port@1` | 可加 `phy@3`/`phy@4` 与 `port@2`/`port@3`（若做多 netdev）；`bbh-rx` 只映射 `0x82d02000` | 不改 DTS 也能用 `mdiobus_get_phy`（需先 `get_phy_device`/scan 或建 device） |
| 14 | `base-files/etc/board.d/02_network` | `ucidef_set_interfaces_lan_wan "eth0" "eth1"`（占位） | 单 netdev 阶段保持 `lan eth0`；多 netdev 改 `ucidef_set_interface_lan "eth0 eth1 eth2"`，**不要**把 eth1 写成 WAN（无 WAN netdev） | `99-bgw320-lan-ip` 给 br-lan 加 .77/ .1，继续适用 |

> `active_tx_port`：CFE 里是 `sc->active_tx_port`（`dev_bcm63xx_eth_impl3.c:835,880`），M9 驱动里没有这个变量，对应物就是 `STAGE3_LAN_PORT` / `STAGE3_FIRST_Q`。

### 2.2 需特别指出的两个位域坑

1. **LPORT_MAB 的 WRR 位公式（驱动现状与 stock 不一致）**
   - stock `msbus_init()`（`port/drivers/lport/lport_drv.c:304-356`）：按 XLMAC block i=0,1，j=0..3；对使能且非 XFI 的 port j：清 `gmii_rx_rst &= ~(1<<j)`、`gmii_tx_rst &= ~(1<<j)`；权重 `j==0→p4_weight=1`、`j==1→p5_weight=1`、`j==2→p6_weight=1`、`j==3→p7_weight=1`；最后 `arb_mode=1`。
   - 字段定义（`BCM6858_A0_LPORT_AG.h:5134-5156`）：`ARB_MODE` bit16；`P4_WEIGHT` shift0、`P5_WEIGHT` shift4、`P6_WEIGHT` shift8、`P7_WEIGHT` shift12（各 4 bit，mask `0x0000000f/0x00f0/0x0f00/0xf000`）。
   - 驱动 `:2074-2075` 写的是 `wrr |= BIT(16) | (1u << (4 + port))`：对 port=1 得到 `1<<5 = 2` → `P5_WEIGHT=2`（stock 是 `1`，落在 bit4）；**对 port=2 会落到 `P5_WEIGHT=4`（错字段）**，port=3 落到 `P5_WEIGHT=8`（错字段）。
   - 建议：多口时改为 SDK 语义 `wrr |= BIT(16) | (1u << (4u * port))`（port 0..3 → p4..p7 weight=1）；或先只清 GMII reset、保持 CFE 的 WRR 值不动（`先读后决定`），避免单变量之外的副作用。
2. **GMII reset 位**：`LPORT_MAB_CNTRL` 的 `GMII_TX_RST` bits[11:8]、`GMII_RX_RST` bits[3:0]（`BCM6858_A0_LPORT_AG.h:5108-5128`），每 bit 对应 port；`m0 &= ~((1<<port)|(1<<(8+port)))` 对 port2/3 同样正确。
3. **QEGPHY 全局复位**：`QEGPHY_CNTRL.PHY_RESET`（bit8）是 4 口共用，写它会复位 LAN1；加 LAN2/3 时优先只改 `EXT_PWR_DOWN` 位并读 `QEGPHY_STATUS.PLL_LOCK`（bit8）/`RCLK_LOCK`（bits[12:9]）与 MDIO ID；如 PHY 不响应再考虑 full sequence，并把 LAN1 恢复纳入判定（§3、§5-9）。

### 2.3 DTS / board.d / netifd：单 netdev 还是多 netdev

| 方案 | 做法 | 优点 | 风险/代价 | 建议 |
|---|---|---|---|---|
| A. 单 netdev（`eth0`）多口共享 | 保持 `register_netdev` 一个 `eth0`；LAN2/3 只做 mux/QEGPHY/MAB/XLMAC/PHY/TX 队列；RX 继续从 ring0 统一收；br-lan 成员仍是 `eth0` | 改动最小；LAN2/3 任何口插线即可进 br-lan；不涉及 MAC/FDB/每口统计 | 口间无隔离（hub 行为）、无 per-port 统计、无法区分 ARP 学习到哪口、`rx_hold` 共用、TX 无法按口限速 | **M9 多口第一步**（先让 LAN2/3 上线可通） |
| B. 每口 netdev（`eth0/eth1/eth2` 对应 lan1/2/3，或 `lan1/lan2/lan3`） | RX 按 desc `vp`（1/2/3）demux 到各 netdev；TX 按 netdev→`first_level_q=160+port`、MAC 各口唯一；DTS 补 `port@2/3`、`phy@3/4`；board.d `ucidef_set_interface_lan "eth0 eth1 eth2"` | per-port 统计/隔离/后续 2.5G 专用口/独立配置 | 需 desc demux、每口唯一 MAC（bridge FDB 要求）、每口 `link_work`/`carrier`、DTS/board.d/uci-defaults 一起改；需确认 stock fw 对 3 口 RX 都进 ring0 | **M9 多口第二步**（或直接作为最终态） |
| C. DSA / switchdev | — | — | 6858 无交换芯片/UNIMAC；数据面是 XLMAC→XLIF→BBH→QM→Runner→CPU ring 直出（`M9-6856-to-6858-map.md:92`；`UNIMAC-FEASIBILITY.md`）；无 DSA tagger 硬件 | **不采用** |
| D. 一个 netdev 但 RX 侧按 `lan/vp` 过滤 | 过滤掉非本口 | — | 端口无意义，过滤会丢包 | 不采用 |

- 建议：阶段 A 单 netdev 先过（s3b-impl 先验证 LAN2/3 物理/队列/flow 与 TX/RX），阶段 B 再做多 netdev；两者共用 §2.1 参数表，切换成本低。
- MAC：`stage3_mac` = `20:78:52:c9:7d:3c`（`:1877`）；多 netdev 时至少 `eth0/1/2` 用 base/local-admin 派生（`base+i`），否则 Linux bridge 会因同 MAC 多端口触发 FDB/hairpin 问题 `[推]`。

---

## 3. 最小上板实验步骤（供 s3b-impl；只读优先，一次只加一个变量）

> 前提：板子由 s3b-impl 控制；以下注册器地址均相对 `priv->lport`（`0x80138000`）或 core1 内存（`bcm6858_rnr_mem_base(priv,0,1)`）。写操作前先做 A 组只读核对，任何"未达预期"都停在 A 组，不改驱动。

### A 组：只读核对（不写驱动逻辑、不改寄存器）

| 步骤 | 读什么（寄存器/偏移） | 预期值 | 判定 / 说明 |
|---|---|---|---|
| A1 | `lport+0x00` `LPORT_CNTRL` | `0x210`（P4_MODE bit9=1、GPORT_SEL_4 bit4=1；GPORT_SEL_0..3=0） | 不符则先查 CFE 是否跑过 stock LPORT init；LAN2/3 应看到 `GPORT_SEL_2/3=0` |
| A2 | `lport+0x44` `QEGPHY_CNTRL`：`PHY_PHYAD=(v>>12)&0x1f`、`EXT_PWR_DOWN=(v>>1)&0xf`、bit8(PHY_RESET)、bit6/bit0(IDDQ)；`lport+0x48` `QEGPHY_STATUS`：bit8 PLL_LOCK、bits[12:9] RCLK_LOCK | `PHY_PHYAD=1`（→addr=port+1）；`EXT_PWR_DOWN` 期望 `0xd`（仅 port1 上电，即 `~0x2&0xf`）`[推]`；PLL_LOCK=1 | 若 `EXT_PWR_DOWN` 不是 `0xd`，说明 CFE/前次驱动已改过，按实际设计 mask；若 `PHY_RESET=1` 或 PLL_LOCK=0，不要贸然写全局复位 |
| A3 | MDIO addr3、addr4 读 reg0/reg1（ID）、reg1(BMSR 两次)、reg0(BMCR)、reg9(STAT1000)（经 `priv->mii_bus` 或 `mdiobus_read`） | addr3/addr4 的 phy_id = `0xae025381`（与 addr2 同）；插线后 BMSR `LSTATUS=1`、`ANEGCOMPLETE=1`；BMCR 约 `0x1140`；STAT1000 含 `LPA_1000FULL` | 若 addr3/4 ID 读不到：先确认 port2/3 PHY 是否因 `EXT_PWR_DOWN=1` 掉电（MDIO 仍可能返回别名/垃圾，需用 `PHY_PHYAD` 与 addr 规则核对）；addr5/7/8 是 ERR、addr6 随机，不要当 PHY |
| A4 | XLMAC port2/3：`lport+0x800/0xc00` 的 `CTRL(0x00)`、`MODE(0x08)`、`TX_CTRL(0x20)`、`RX_CTRL(0x30)`、`RX_MAX(0x40)`、`SA(0x28/0x38)`；以及 `LPORT_XLMAC_CONF` `+0x5000`/`+0x5200`（高 32 位） | 记录 before 值；预期 CTRL 的 TX_EN/RX_EN 为 0 或 CFE 遗留值、MODE speed 不保证 | 只记录，用于 before/after 对比（与 `stage3_lport` 日志格式一致） |
| A5 | core1 内存 flow 表：`m1+0x242`(flow 289)、`m1+0x246`(291)、`m1+0x24a`(293)、`m1+0x24e`(295)，各读 2 byte（BE 字 `be16_to_cpu(readw)`），展开 `byte0>>3`=vport、`byte1`=counter 等（驱动 `:2686-2693`） | **289→vport1、291→vport2、293→vport3、295→vport4**；295 已观察到 `0x2000` | **这是本轮最关键的只读判定**：若 289 读出 vport=1（字节 0 高 5 位=1）则 LAN1=289 定案，文档“LAN1=295”需更正；若不符，按实测修正 §1 的表 |
| A6 | `BBH_RX0..3`（`priv->xrdp + (0x82d02000-0x82000000) + i*0x4000`）只读 `BBCFG(+0x00)`、`ENABLE(+0x3c)`、`SBPMCFG(+0x64)`、`MACMODE(+0x60)` | 三者 ENABLE 期望 `0x3`（与 CFE 对 BBH_RX0 相同；CFE `bbh_rx_init` 对 bbh_id FIRST..LAST_XLMAC 全部配置，`data_path_init.c:473-485`） | 确认 LAN2/3 的 BBH_RX 实例为 2/3 且被 CFE 使能；若 ENABLE=0，则 LAN2/3 RX 需补 BBH_RX 配置（不在本次最小改动内） |
| A7 | 只读 DQM/DS 表（沿用驱动 c0 快照 helper）：QM q162/q163 存在且 enable；DS scheduler 2/3 → bbh_queue 2/3 → BB_TX 36/38 | q162/163 enable；调度器 2/3 映射到 bbhq 2/3；BBH_TX2/3 有 DDR/SRAM 计数 | 若 CFE 没配 q162/163 或 scheduler 2/3，则 TX 需先补 DS TM 表（高风险，暂缓，先报告） |
| A8 | 现状基线：确认 LAN1 仍通（ping 板 192.168.1.77 或 192.168.1.1）；记录 `/sys/class/net`、`dmesg`、`ip -s link` | 全程不变 | 作为每步回滚参照 |

### B 组：LAN2 单口 bring-up（保持 LAN1 可用；一次只改一项，逐项读回）

> 建议先在驱动中把参数表落地（§2.1 的 1–9 项），再上板；B 组每一步给出“写 → 读回 → 判定”。端口 2 成功后按同表复制到端口 3（把 2 换成 3、`lport+0x800→0xc00`、`q 162→163`、`BBH_TX2→3`、PHY addr3→4、flow 291→293、MAB bit2/10→3/11、`qgphy` 位 `1<<2`→`1<<3`）。

| 步 | 动作 | 读回/判定 | 失败假设 | 回滚 |
|---|---|---|---|---|
| B0 | 确认有线插在 **LAN2** 网口（对端 1G，链路对端已 up），host 侧 tcpdump 在 LAN2 对应网卡 | 对端 `ethtool` Link yes / 1G | 插错口 / 板子标签与 port 号不一致 → A1/A3 定位 | — |
| B1 | QEGPHY 上电 port2：读 `QEGPHY_CNTRL`；仅改 `EXT_PWR_DOWN` 字段 bits[4:1] 为 `~(0x2|0x4)&0xf = 0x9`（写 `0x12` 到该位域；保留 IDDQ/RESET 其余位）；`writel; wmb; udelay(900)`；读回 | 读回 `EXT_PWR_DOWN=0x9`（only port0 掉电）；`QEGPHY_STATUS.PLL_LOCK=1`、`RCLK_LOCK` 不变/正常；MDIO addr3 ID=`0xae025381` | 写后 addr3 仍无 ID：该 port 的 PHY 不是由 EXT_PWR_DOWN 单独控制，或需要完整 `qgphy_init` 序列（含 PHY_RESET 全局脉冲）→ 停，不写 RESET | 写回读到的原 `QEGPHY_CNTRL` 值；重读 LAN1 addr2 link 仍 up |
| B2 | LPORT mux：读 `LPORT_CNTRL`；若 `GPORT_SEL_2` 已=0 则**不写**；若=1 则清 bit2（不要动 bit8 `P0_MODE` 与 bit4 `GPORT_SEL_4`） | 读回 `LPORT_CNTRL` 的 bit2=0、其余不变（期望整体仍 0x210） | GPORT_SEL_2≠0：CFE 把 port2 配成 SERDES，需查 CFE board setup | 写回原值 |
| B3 | LPORT_MAB（group0，`lport+0x5700`）：读 `CNTRL(+0x00)`、`TX_WRR_CTRL(+0x04)`；清 `GMII_RX_RST bit2`、`GMII_TX_RST bit(8+2)`；WRR 按 stock 只置 `ARB_MODE(bit16)` 并保证 `P6_WEIGHT(bits[11:8])=1`（注意 §2.2 公式）；`wmb` | 读回 CNTRL：bit2=0、bit10=0（tx/rx reset 释放）；port1 的 bit1/bit9 仍=0；WRR：bit16=1、`P6_WEIGHT=1` | MAB 写错字段可能影响其它口；若 CNTRL 里 port2 本来已 0（CFE 已释放），可跳过复位清除，只记录 | 写回读到的原 MAB 两寄存器值 |
| B4 | XLMAC port2 配置序列（复用 `stage3_lport` 的 port1 序列，`port=2`）：软复位脉冲 `CTRL bit6`；`TX_CTRL`: crc=0、pad(b4)=1、threshold(b39:38)=4；`RX_CTRL`: 清 bit2；`PAUSE_CTRL`: 清 bits17/18；`EEE_CTRL`: 清 bit0；`RX_MAX_SIZE=1522`；`TX_MAC_SA/RX_MAC_SA`=选定 MAC（单 netdev 阶段可先用 `stage3_mac`）；`MODE`: speed=2（1000M，bits[6:4]）；最后 `CTRL |= bit0|bit1`（TX_EN|RX_EN） | 读回：`CTRL bit0/1=1`、bit6=0；`MODE` speed=2；`RX_MAX=1522`；`SA` 符合；无总线挂死（读 `LPORT_STATUS` 或继续 A1 读值仍正常） | 写基址错（用 `lport+0x400` 而不是 `+0x800`）会误配 LAN1/port0；软复位 bit6 未清会让 MAC 不工作 | 写回 A4 记录的 port2 各寄存器 before 值；LAN1 的 port1 寄存器不动 |
| B5 | PHY 链路确认（无需写若默认 AN 开）。读 addr3 的 BMCR、BMSR（读两次）、STAT1000；必要时写 `BMCR=0x1140`（AN enable + restart，仅当前 AN 被关时） | BMSR 两次后 `LSTATUS=1`、`ANEGCOMPLETE=1`；`STAT1000` 出现 `LPA_1000FULL`（或按对端 100M 则 BMCR 显示 100/full） | 无 link：线/对端/PHY 上电未到位；若 link up 但 100M：见 B6 | 写回原 BMCR；不持久化 |
| B6 | 速率一致性：若 B5 link 为 100M，则 `XLMAC MODE` speed 字段要与 PHY 一致（100M=1? 需查 `bcm6858` XLMAC MODE 编码/`M8-netdev-phy.md` 的 `mac_speed_from_phy`）；1000M=2（已用） | `MODE` speed 字段 = 实际 link speed；否则 MAC 自协商侧不一致会不通 | 目前驱动硬编码 `2`（1000M）；10/100 未验证，先用 1G 对端测 | 改回 `2`；不改 PHY 侧 |
| B7 | TX 通道 1（内部验证，不开线也可）：用 `stage3_send_arp` 同款流程，但 `first_level_q=162`、`bbh_tx_inst(priv,2)`、ring 仍 `mem2+0x1380`；发 1 帧 60B ARP（`desc byte8=0x14` 不变：lan 是 1-bit 标志） | `dv & 0x80` 被清（slot consumed）；DQM `push/pop` 增量；`BBH_TX2` 的 `SRAMPD/DDRPD`/`STSCNT` 计数增；BBH_TX1 计数**不**增；host 在 LAN2 抓包看到该帧（若对端已 link） | **若 DQM 不消费/核心停摆**：很可能 `first_level_q` 与 DS 表不匹配（A7）→ 立刻回退本帧，勿重试；**若帧从 LAN1 出**：q→scheduler→bbh 映射理解有误（查 DS 表）；`lan` 位若需口号则查 `rdd_data_structures_auto.h`（已证 1 bit） | 停发；确认 LAN1 ping 仍通；恢复 `STAGE3_FIRST_Q=161` 的旧路径；不写 DS 表 |
| B8 | RX 通道：host 在 LAN2 口发 ARP/ICMP（目标为板 MAC/board IP）或从 LAN2 侧 ping 板；板侧同时用 RXPROBE（`bcm6858_rxprobe_walk` + `rx_consume`）看 ring0 新条目 | ring0 出现新描述符；其 `lan=1`、`vp=(b[8]>>1)&0x1f = 2`（CFE vport，[推]）、`flow` 字段对应 291（若 desc 含 flow）；`rx_pkts` 增；板 ping 回包（单 netdev 已把包送 eth0/br-lan，需 nft/iptables 允许） | 若 ring0 无新条目：RX flow 291 未配或 BBH_RX2 未使能（A5/A6）；若条目 `vp≠2`，记录实际值并更新 demux 映射；若 `vp=1` 说明 flow 映射与预期不同，回到 A5 | 停发；不再改 flow；确认 LAN1 仍通 |
| B9 | LAN3 复制 B1–B8（参数见 §1.1）。LAN2/3 都通后，再测同时收发（双口各 100 pps ARP/ICMP） | 两口均通、LAN1 不受影响；无 slot/desc 丢失（观察 `rx_hold_full` 与 DQM 超时计数） | 共享环/共享 `rx_hold` 溢出：降速率或加深 `rx_hold`/串行化（后续任务） | 回滚 LAN3 步骤；保留 LAN1+2 |

### C 组：多口 netdev / DTS / board.d（B 组稳定后再做）

| 步 | 改动 | 判定 |
|---|---|---|
| C1 | DTS：`mdio` 加 `phy@3`/`phy@4`（`reg=<3>/<4>`）；如需多 netdev 再加 `ports port@2/port@3`（`label="lan2"/"lan3"`, `phy-handle=<&phy2/3>`, `phy-mode="gmii"`） | 绑定 probe 后 `mdiobus_get_phy(bus,3/4)` 返回非 NULL，phy_id=0xae025381；`/sys/class/net` 出现每口 netdev |
| C2 | 驱动 RX demux：按 `vp`（或 `lan`+`vp`；具体字段以 B8 实测为准）把 desc 分到 3 个 netdev；TX 用 netdev→port 映射取 `first_level_q`；每口唯一 MAC；`link_work`/carrier 逐口 | 每口 `ip -s link` 独立收发统计；A 口打满不影响 B 口无错误；`dmesg` 无 OOPS |
| C3 | board.d：`nokia,bgw320-505` → `ucidef_set_interface_lan "eth0 eth1 eth2"`（或 `lan1 lan2 lan3` 与 netdev 名一致）；保留 `99-bgw320-lan-ip`（br-lan .77/.1） | 冷启后 `ip link` 显示 br-lan 含 3 个口；LAN1/2/3 任意口可 ping 板 |
| C4 | 若沿用单 netdev：只做 C1 的 phy@3/4（或不做），board.d 保持 `lan eth0`，并把 `wan eth1` 移除/更正 | 与 A 组一致，不新增 `eth1` 假 WAN |
| — | 回滚 | 不提交/还原 `git checkout -- <file>` + 重建镜像；板测失败态用 TFTP 重起，不改持久化配置 |

### 上板判定信号汇总（每步都要能单独判定）

- **QEGPHY**：`PHY_PHYAD=+1` 规则下 addr3/4 的 phy_id=`0xae025381`；`QEGPHY_STATUS.PLL_LOCK=1`。
- **链路**：`BMSR.LSTATUS=1` 两次读稳定；`BMSR.ANEGCOMPLETE=1`；`STAT1000.LPA_1000FULL` 或按对端速率匹配；host 对端网卡 `Link detected: yes`。
- **MAC**：`XLMAC CTRL bit0|bit1=1`、`bit6=0`；`MODE` speed 与 link 匹配；`RX_MAX=1522`。
- **TX**：desc `valid` 位被清；DQM push/pop 增；对应 `BBH_TXn` 的 `SRAMPD/DDRPD` 增；host 在目标口抓包、其它口**不**出现该帧（单播测试）；LAN1 仍通。
- **RX**：ring0 widx 增且被 `rx_consume` 消费；desc `vp=port`（预期 1/2/3）；`rx_pkts` 增；ping 回包；LAN1 不中断。
- **并发**：LAN2/3 同时小流量无丢、无 `rx_hold_full` 增长、无 DQM 超时。

### 失败假设清单（按可能性排序）

1. `first_level_q` 与 DS 表不匹配（q162/163 未 enable 或 scheduler/bbh 映射不同）→ TX 帧不被 core2 消费；先用 A7 只读排除。
2. `EXT_PWR_DOWN` 改写后 port2/3 PHY 仍无响应（全局复位/PLL 时序依赖）→ 需完整 `qgphy_init` 序列；不要自行写 `PHY_RESET` 而破坏 LAN1。
3. BBH_RX2/3 未被 CFE 配置（很不可能，CFE `bbh_rx_init` 配置全部 bbh_id；A6 排除）→ RX 不进 ring0。
4. RX flow 291/293 vport/CPU 路由不同（CFE 理论同构，A5 排除）→ 只影响 vport 配置，不影响 trap 路径。
5. RX 多口包进入同一 `eth0` 造成无法分辨来源（默认行为）；单 netdev 阶段可接受，多 netdev 必须做 desc demux。
6. MAB WRR 位写错（§2.2）导致仲裁异常/其它口异常 → 修正公式或不动 WRR。
7. 共享 CPU_TX 环并发（`tx_lock` 已串行化；DQM 目前等空后再发）在两口同时打流时：DQM 轮询超时/延迟增大；需测后再决定是否分环（分环需新核心固件，不在 M9 范围）。
8. `rx_hold` 深度 16 共用：两个口突发时更易满；满时 `rx_consume` 停止推进 ring0（描述符不丢但推迟），可能表现为 RX 延迟/丢；必要时扩到 64。
9. 单 netdev 的 `stage3_mac` 共用 MAC：同一 `eth0` 无碍；若做多 netdev 必须每口唯一 MAC。
10. PHY link 30 s 轮询窗口（`link_work` 仅 `BCM6858_PHY_POLL_COUNT` 次）与 `net_open` 无条件 `netif_carrier_on`：不是本步阻塞，但多口长期态必须修（逐口持续 poll + carrier 跟随）。

---

## 4. 结论与工作量估计

- **结论**：LAN2/LAN3 在硬件上只是 LAN1 的编号平移（LPORT port +1/+2、XLMAC 窗口 +0x400/+0x800、BBH_TX/RX 实例 +1/+2、q 162/163、flow 291/293、PHY addr 3/4）。M9 现有 XRDP 自研驱动已经覆盖了 PHY/QEGPHY、LPORT/XLMAC、旧 CPU_TX 环、RX ring0/feed 全部通路，扩展多口**不需要新建环、不需要改固件、不需要 RDPA**；主要工作是参数化 + 位域修正 + PHY/多 netdev。
- **工作量**：
  - 参数表 + QEGPHY/MAB/XLMAC/BBH 参数化 + PHY 扫描/link（单 netdev，LAN2/3）：**中**（驱动改动估计 150–300 行；关键在 §2.2 的位域与 §3 的只读 A 组；上板约 3–5 轮）。
  - 多 netdev + RX demux + 每口 MAC + DTS/board.d：**中**（约 100–200 行 + 配置；需先完成 B8 的 desc 字段实测）。
  - 2.5G/SFP/WAN：**高**（外部 PHY 固件/SerDes/PON，独立立项，不在 M9 多口范围）。
- **给 s3b-impl 的最小前置动作（按顺序）**：
  1. 先补 **A5**：只读 dump flow 289/291/293/295，定案 LAN1=289 与 vport 值（同时更正文档）；
  2. 补 **A2/A3/A4/A6/A7** 只读快照，确认 QEGPHY power 现状、addr3/4 ID、port2/3 XLMAC before、BBH_RX2/3、q162/163；
  3. 落地 §2.1 参数表（含 §2.2 WRR 公式）与 `qgphy` 掩码、`mii_bus` per-port PHY；
  4. 按 B1–B8 先 LAN2 再 LAN3；最后再评估 C 组多 netdev。

---

## 5. 未决问题清单

> **状态（2026-12-29 22:24）**：第 1–4、7 项已由 §5.1–§5.4 实测结案（1→LAN1 flow=289；2→BBH_RX0..3 存在且使能、实际用 BBH_RX1；3→vp=1/2/3 实测；4→共用 ring0 成立；7→MAB WRR 保持 CFE 值 0x11131）；第 5、6、8、9、10、11、12 项仍未做/未验（见 §5.5 遗留）。以下原文保留供追溯。

1. **LAN1 flow 是 289 还是 295？** CFE 源码（`dev_bcm63xx_eth_impl3.c:277-280,349`）+ `RX_FLOW[295]=0x2000`(vport4) 指向 289；`M9-stage3b-rx-research.md:122,140`、`M9-WRAPUP.md:123` 指向 295。→ 读 `m1+0x242`、`m1+0x24e` 两字节即可定案。
2. **BBH_RX 实例归属**：`BBH_RX_ADDRS` 表与 BBH_TX 同序（实例=bbh_id）是 `[推]`；CFE `bbh_rx_init` 遍历 `BBH_ID_FIRST..BBH_ID_LAST_XLMAC` 配置全部 8 个 XLMAC 实例（`data_path_init.c:473-485`）已确；但 LAN2/3 实际走 BBH_RX2/3 而非共享 RX0 未有实机证据 → 读 BBH_RX1..3 的 ENABLE/SBPMCFG 并后续看计数。
3. **RX 描述符的 `vp` 字段在 CFE 下对 LAN2/3 的取值**（预期 2/3，因 CFE `rdd_rx_flow_cfg(..., i, ...)` 的 vport=i；M8 RDD fw 是 +1 编号）→ B8 实测。
4. **3 口是否共用同一条 ring0**：CFE 只建一条 ring（`:297-309`）且 `vport_to_cpu_obj` 全部 0；推断共用。若 LAN2/3 的 RX 实际走别的 ring/core，需要修改 RX 消费路径 → A5/B8 观察 ring0 widx。
5. **QEGPHY 在 `EXT_PWR_DOWN` 从 1→0 时是否需要完整 `qgphy_init` 时序**（IDDQ/RESET/PLL lock）；M9 现有 `stage3_qgphy` 有 `already powered/locked` 提前返回（`bcm6858_xrdp_main.c:1941`），加口后该分支是否跳过必要的上电动作未知。
6. **port0 / port4 的 TX/RX BB_ID 交叉**：CFE bbhq0 dest=40(`XLMAC1_0_RGMII`) 而 RX flow 0 的 BB_ID=31(`XLMAC0_0_10G`)；影响 LAN4(port0) 与 2.5G(port4) 的口径，不影响 LAN1..3，但做 2.5G 前必须理清。
7. **MAB WRR 的必要性**：stock 对每个使能口写 p<4+j>_weight=1 并 `arb_mode=1`；M9 只对 port1 写成 P5_WEIGHT=2。LAN2/3 是照抄 stock（P6/P7=1）还是保持 CFE 值，需要在 B3 二选一验证。
8. **10/100M 链路**：当前 `XLMAC MODE` 硬编码 1000M（`speed=2`），PHY AN 自动协商到 100M 时 MAC 需同步；M9 只验证过 1G，`mac_speed_from_phy`（M8 `bcm_lport_phys`）未移植。
9. **`rx_hold` 与 `tx_lock`/DQM 在并发多口下的容量与延迟**：`rx_hold=16`、DQM 等空策略（`:3896-3905`）是单口调优结果；多口后需压测 `rx_hold_full`、CRC/丢包、CPU 占用。
10. **多 netdev 时的 RX 字段可信度**：`vp`（5 bit）、`lan`（1 bit）、`flow` 字段在 3 口同时有流量时的稳定性（尤其 unknown-SA/trap 路径下 `vp` 是否仍是入口 vport）未验证；在 B8 用 LAN2/3 同时打流复核。
11. **DTS `ports` 语义**：`ports` 节点当前无 driver 消费（驱动硬编码 port1）；多 netdev 时是否真用 `of_get_child_by_name(ports)` 逐一解析，还是直接参数表，需在 C 组定。
12. **`eth0/eth1` 命名与 board.d 占位**：board.d 仍写 `lan eth0 / wan eth1`，而 `eth1` 现无对应 netdev（WAN 未做）；多口改名（`lan1/lan2/lan3`）会影响 `99-bgw320-lan-ip` 与现有工具脚本，C 组需同步改。


### 5.1 m9w26 实测回填（2026-12-29 19:40，2 次冷启，只读 dump；日志 `port/owrt-test/logs/board-m9w26-t{1,2}.log`）

驱动新增 `bcm6858_m9w26_mpa_dump()`（仅读，boot 时在 `bcm6858_netdev_init` 打印 `M9MP[boot] A1..A7`，debugfs `echo mpa` 打印 `M9MP[cmd]`）；A8 串口 `ip link/-d link/addr/-s link`。两轮 boot 的 43 行 dump 仅 2 项动态差（q161 PDFIFO_PTR、schedq[1].prefetch），静态配置完全一致。

| 未决项 | m9w26 实测答案 |
|---|---|
| 1. LAN1 flow 289 vs 295 | **289 定案**：`m1+0x242`(flow289)=`0x0800`→vport1；`0x24e`(flow295)=`0x2000`→vport4；顺带 287=`0x0000`(vp0)、291=`0x1000`(vp2)、293=`0x1800`(vp3)。即 flow=2*(n+128)，LAN1/2/3 对应 289/291/293，port4=295。原驱动行号提到的 `+0x24e` 是 port4 项（值 `0x2000`，原注释"bit13 CPU 路由"实为 vport 字段 `>>11`）。 |
| 2. BBH_RX 实例归属 | **BBH_RX0..3（`0x82d02000/6000/a000/e000`）全部存在且使能**：`ENABLE=0x3`、`SBPMCFG=0x0f`、`BBCFG RX0..2=0x00301216` / `RX3=0x00301215`、`DISPVIQ=0x4/0x101/0x202/0x303`（RX1/RX2/RX3 分别为 `0x101/0x202/0x303`）；BBH_TX1..3 配置相同（`DDRCFG=0x20200001 SBPMCFG=0xc02 PDBASE=0x90000 PDSIZE=0x80008 BBCFG=0`）。与 CFE `bbh_rx_init` 遍历全部 XLMAC 实例一致；实际收包计数仍待 B8 压测。 |
| 3. RX desc `vp`（LAN2/3 预期 2/3） | 未在 m9w26 验证（A 组只读，不含打流）；由 flow 表 vport=2/3 及 RX_FLOW 编码推得仍为 2/3，待 B8 实测 `vp=(b[8]>>1)&0x1f`。 |
| 4. 三 lan 口共用 ring0 | 静态仍指向共用（CFE 仅建一条 ring0/feed，core1）；待 B8 看 ring0 widx 增量。 |
| 5. QEGPHY 上电 | **`QEGPHY_CNTRL=0x00001080`：`EXT_PWR_DOWN=0x0`（四口已全上电，非预期 0xd）、`PHY_PHYAD=1`、`PHY_RESET=0`、`CK25_EN=1`；`QEGPHY_STATUS=0x522`：`PLL_LOCK=1`、`RCLK_LOCK=0x2`** → 现有 `stage3_qgphy` 的 `already powered/locked` 提前返回路径成立，LAN2/3 无需重跑上电时序（但需注意：如需给 LAN2/3 PHY 单独 reset/配置，勿把 QEGPHY_CNTRL 整块写回 0xd）。 |
| 6. port0/port4 BB_ID 交叉 | 不影响 LAN1..3；未涉及（m9w26 未读 2.5G/PON）。 |
| 7. MAB WRR | 实测 `MAB_TX_WRR=0x00011131`：P4/P5/P6/P7 权重 = 1/3/1/1、ARB_MODE=1（0x11131 = CFE 原值 0x11111 + 驱动对 P5 的 OR 2）。LAN2/3 建议按 CFE 原值（P6/P7=1）保持，不重复加权重；若沿用驱动位公式对 port2/3 会落到 P6/P7 的权重位（现为 1，OK）。`MAB_CNTRL=0x1010`（bit4/bit12 置位，GMII_RX/TX_RST=0）。 |
| 8. 10/100M | 未测。 |
| 9/10/11/12 | B/C 组，未做。 |

- 补充实测：**XLMAC port2/port3 已由 CFE 初始化**：`CTRL=0x5003`（TX_EN|RX_EN 已开）、`MODE=0x20`、`TX_CTRL=0xc813`（port1 为 `0xc810`，差 bits1:0）、`RX_CTRL=0x2400`、`RX_MAX=0x5ee`(1518，port1 为 `0x5f2`=1522)、`PAUSE=0xffe1c000`、SA=0 → **最小改动只需写 port2/3 的 TX/RX MAC SA**（及按需 RX_MAX）。`XLMAC_CONF` 0x00..0x1c=0、0x20=0x45。
- MDIO：**addr1/2/3/4 全部返回 id `0xae025381`**（PHY 地址别名）；addr2(LAN1) `bmsr=0x79ed`(LSTATUS=1 ANEG=1)、`anlpar=0xc5e1`、`stat1000=0x0e00`；addr1/3/4 `bmsr=0x79c9`(LSTATUS=0 ANEG=0)、`anlpar=0` → LAN2/LAN3 PHY 在线（id 同为 0xae025381）但当前无 link（未插线）。
- **DQM/DS 对 q162/q163 已就绪**：`dqm CFGB=0x80000000`（enable）、`SZ=0x400003`、`CFGA=0x603cc0/0x603d20`、`HEAD=TAIL=0`、`STATUS=0x40000`（token space）；QM `q162/q163 QCTX=0 PDFIFO_PTR=0 TV=DV=0`；DSTM `schedq[2]/[3]` 已 enable（bbq=2/3、sched=2/3、qbm=1、quantum=1），schedq[1] (q161) prefetch 在 t1/t2 分别为 1/0（动态位）；`basicsched[0..3]` = `{00ff4231,0,4,0} {00ff1231,0,1,0} {00ff2231,0,2,0} {00ff3231,0,3,0}`；`bbh_tx_queue_id[0..1]=0,0`（boot 时）；`first_queue_mapping(0x2a95)=0xa0`；`update_fifo_table(0x2a40..0x2a5c)=全 0`（boot 时）。QM group0 `RNRC=0x00010100`、`QCFG=0x00ff00a0`（160..255 → 含 q162/q163）、`PDFIFO_CFG=0`、`UPDFIFO_CFG=0x2a40`。
- A1: `LPORT_CNTRL=0x210`（P4_MODE=1/GPORT_SEL_4=1，port0..3 EGPHY）✓；`LPORT_REVISION=0x00010100`；`QEGPHY_REVISION=0`；`MAB_STATUS=0`。



### 5.2 m9w27 实测回填（2026-12-29 20:17，3 冷启：默认 1 + mp 2；日志 `port/owrt-test/logs/board-m9w27-t{1,2,3}.log`）

- **vp demux 实测（LAN1 下行）**：RX desc `b8=0x82` → `vp=(b8>>1)&0x1f=1`、`lan=b8>>7=1`（12 帧同：`b8=82 b9=00 b10=00 b11=14`，plen 60/98，ridx 738…）。与 §1 的 vp=1 预期一致 → `vp=(b[8]>>1)&0x1f` demux 方案成立（LAN2/3 的 vp=2/3 仍待插线实测）。
- **BBH_TX2/BBH_TX3 归属实测**：`mp_tx 2 8` → BBH_TX2 delta `SRAMPD=8 SRAMPKT=8 SRAMBYTE=480`；`mp_tx 3 8` → BBH_TX3 delta 同（2 次 mp 冷启均 8/8 consumed、480 B、LENERR=0、PDDROP=0）→ LAN2=BBH_TX2、LAN3=BBH_TX3 定案（与 §1 一致）。
- **q162/q163 + DQM**：mp_tx 期间 q162/q163 `HEAD/TAIL 0→36`（之后相等）、`PDFIFO_PTR` 归 0、DQM `CFGB=0x80000000` 不变；`mp_tx 2 8` 时 DQM push +9（8 mp_tx + 并发 ka 1 帧），`mp_tx 3 8` 时 +8/+9。DSTM schedq[1] 的 `0x01010110/0x01010130` 仍为动态位（同 m9w26）。
- **XLMAC2/3 + PHY**：驱动初始化后 `XLMAC2 TX_CTRL=0x1100000c810 RX_MAX=0x5f2 SA=0x207852c97d3d`、`XLMAC3 SA=…7d3e`（after=before 仅这些位变化；CTRL/MODE/RX_CTRL/PAUSE/EEE 保持）；`LPORT_CNTRL=0x210`、`QEGPHY_CNTRL=0x1080` 未被写；PHY3/PHY4 轮询 `bmsr=0x79c9 link=0`（地址 3/4 仍无 link，未接线）。
- **BBH_RX1..3 RX 未测**（PHY3/4 link down 无入口帧）；m9mp-c 分 netdev 前 RX 仍全部进 eth0（按 vp 计数）。未决项更新：§5 第 3 项（vp 实测）→ LAN1 已证；第 4 项（共用 ring0）仍静态成立（LAN2/3 未插线）。（**后记：§5.3/§5.4 已完成 LAN2/3 物理验证**）

---

### 5.3 m9w29 实测回填（2026-12-29 21:55，物理改线到外壳 LAN3）

- **丝印 ↔ lport 物理映射（实测）**：网线插外壳 **LAN3** → PHY3（MDIO addr 3）link=1、eth1(lport2) carrier=1/up，eth0(lport1)/eth2(lport3) carrier=0 → **外壳 LAN3 = lport2 = XLMAC0_2_1G = BBH_TX2/BBH_RX2 = q162 = RX flow 291 = vp 2 = PHY addr 3**。反序推断：外壳 LAN4 = lport1（m9w27/28 已验）、LAN3 = lport2（本次）、**LAN2 = lport3（待物理验证）**、LAN1(5G) = port4、WAN 顶。
- **vp demux 实测（lport2 侧）**：RX desc `b8=0x84` → `vp=(b8>>1)&0x1f=2`、`lan=b8>>7=1`；RXVP `dev=eth1`、plen 98（ICMP Echo Request）；`RX_FLOW[291]=0x1000` 由 CFE 配好。与 §1 预期一致。
- **TX 从 lport2 出**：`mp_tx 2 1` → q162 `HEAD/TAIL 110528→110532`，DQM push/pop +1/+1；ICMP reply / ARP request 经 q162 上线（host tcpdump 可见 60 B ARP request 广播与 98 B ICMP reply）→ 好 boot 上 lport2 TX 完整工作。
- **桥 MAC 坑（已修）**：bridge MAC = eth0 MAC（`…3c`），从 eth1 收到的帧 dst=`…3c`，`eth_type_trans(skb, eth1)` 置 `PACKET_OTHERHOST`；旧驱动丢弃 → ping 100% loss。`br_handle_frame_finish` 对 FORWARDING 口会把 OTHERHOST 改回 HOST，驱动必须一律 `netif_rx`。修复（m9w28c，未 commit）后 4/6 冷启 ping/长 ping/动态 ARP 通过。
- **遗留**：m9w28c 有 2/6 冷启出现 **q162 DQM 间歇卡滞**（TX consumed=1 但 token 积压、pop 停；q161/ka 与 BTx1 正常、core0 idle），与 m9w10 q161 Type B 同族，详见 board-log §39。

### 5.4 m9w30 实测回填（2026-12-29 22:24，物理改线到外壳 LAN2）

- **丝印 ↔ lport 物理映射（实测定案）**：网线插外壳 **LAN2** → PHY4（MDIO addr 4）`link=1 aneg-done speed=1000/full`、eth2(lport3) `carrier=1`，eth0(lport1)/eth1(lport2) `carrier=0` → **外壳 LAN2 = lport3 = XLMAC0_3_1G = BBH_TX3/BBH_RX3 = q163 = RX flow 293 = vp 3 = PHY addr 4**。三口物理映射：**外壳 LAN4 = lport1（m9w27/28 已验）、外壳 LAN3 = lport2（m9w29 已验）、外壳 LAN2 = lport3（m9w30 已验）**；LAN1(5G) = port4、WAN 顶（未验，非 m9mp 范围）。
- **vp demux 实测（lport3 侧）**：RX desc `b8=0x86` → `vp=(b8>>1)&0x1f=3`、`lan=b8>>7=1`；RXVP 16 条 `dev=eth2`；`m9y RX[]` dev=eth2 36 条；`RXVP drop=0`。与 §1 预期一致。
- **TX 从 lport3 出**：`mp_tx 3 1` → q163 `HEAD/TAIL 110528→110532`、PDFPTR `0→0x101`、DQM push/pop +1/+1、`BBH_TX3 delta` 行出现；ARP/ICMP 帧经 eth2 上线（host tcpdump 可见 ARP request/reply 与 ICMP echo request/reply）。
- **稳定性观察**：m9w30 两次冷启均好（2/2），m9w29 的 q162/q163 DQM 间歇停摆（2/6）本轮未复现；由 txb-research 用已有日志继续分析。

### 5.5 多口最终状态（2026-12-29 22:24；对应源码 HEAD `587f1bc0`，交付镜像 `k618m9w28c.elf` + `k618m9w17b.dtb`）

| 外壳丝印 | lport | netdev | MAC | PHY(addr) | BBH_TX/RX | q | flow | vp（b8） | 物理验证 |
|---|---|---|---|---|---|---|---|---|---|
| LAN4 | 1 | eth0 | 20:78:52:c9:7d:3c | 2 | 1 / 1 | 161 | 289 | 1 (`0x82`) | ✅ m9w28 7 轮（6 多口 + 1 回退）14/14 ping |
| LAN3 | 2 | eth1 | 20:78:52:c9:7d:3d | 3 | 2 / 2 | 162 | 291 | 2 (`0x84`) | ✅ m9w28c 4/6（q162 DQM 卡滞 2/6） |
| LAN2 | 3 | eth2 | 20:78:52:c9:7d:3e | 4 | 3 / 3 | 163 | 293 | 3 (`0x86`) | ✅ m9w30 2/2 |
| LAN1(5G) | 4 | — | — | 0x1e | 4 / 4 | 160 | 295 | 4（预期） | ❌ 未验（2.5G XFI BCM54991L） |
| WAN（顶部） | 8 | — | — | — | PON | — | — | — | ❌ 未做 |

- 软件：`lan_ports=0xe`（3 netdev）、TX 共享 CFE 旧 CPU_TX ring + `first_level_q=160+lport`（忽略 `tx_lport`）、RX 单 ring0 按 vp demux 并一律 `netif_rx`（修复 OTHERHOST，`587f1bc0`）、每口 PHY link/carrier、`br-lan` 三口（`02_network`）、默认 IP `.77/.1`（`99-bgw320-lan-ip`）、回退 `lan_ports=0x2` 保持单 eth0。
- 遗留：**q162/q163 TX 间歇 DQM 停摆（m9w28c 2/6，仅 LAN3 线位；m9w30 2/2 未复现；机制未明，见 `M9-tx-stall-typeb-research.md`）**；LAN1(5G)/2.5G XFI、WAN/PON、10/100M、中断/NAPI、多口并发压测未做。
- **LAN1 回归（m9w32，2026-12-29 22:52，线回外壳 LAN4）**：同一镜像 `k618m9w28c.elf`+`k618m9w17b.dtb`（`587f1bc0`）**6/6 冷启全好（0 停摆）**；每轮 PHY2 link=1 1000/full、eth0 carrier=1/up、eth1/2 carrier=0、br-lan 三口（port1 eth0 forwarding）、base 5/5 + 长 ping 30/30 + final 5/5 全 0% loss、动态 ARP 3/3 + neigh REACHABLE、RXVP 16 条 `b8=0x82` vp=1→eth0（drop=0）、`mp_tx 2 8`/`3 8` 8/8；OTHERHOST 修复无回归。日志 `port/owrt-test/logs/board-m9w32-t{1..6}.log`、`/tmp/serial_m9w32.log`、`/tmp/m9w32_run.out`。
- 收尾：HA off → `off->OK`、板关机；**线缆在外壳 LAN4（lport1）**；源码 `587f1bc0` 干净；M9-E 多口收尾完成。

### 5.6 m9w33a/m9w33b 诊断回填（2026-12-29 23:50，线在外壳 LAN3）

- `k618m9w33.elf`（md5 `5665d56e64aacae214fdf52a32832c3b`，HEAD `587f1bc0` + 未提交 m9w33a 诊断改动）+ `k618m9w17b.dtb`：8 冷启 7 好 / 1 坏（t1）。
- m9w33a 诊断：`txdiag [lport]`、`txmon <secs> <ms>`（环 128×384 B，250 ms 级只读采样，不持 tx_lock）、`txmonlog <n>`；修 schedq 索引（q-160）与 BBH_TX 实例选择（已验：schedq 01010130/01020210/01030310；BBH_TX2 读数随 q162 变化）。
- t1（坏 boot）q162 停摆签名：`PDFIFO_PTR` 由 `0909`→`0900`→`0901` 冻结（WR=1 RD=9），DQM HEAD 冻结 110372、TAIL 增长（pend 52@43 s、132@70.6 s），NE/PR 对 q162=0x4，BBH_TX2 停摆前 `SRAMPD=10 SRAMBYTE=820`（好 boot 1484）、停摆后 `1/0`；`tx_att ser` 0→132→392；q161/BBH_TX1 与 core0/core2 正常。→ 停摆点在 DQM→QM pop / QM→BBH_TX2 PD FIFO 侧，驱动 `ser` 计数可作为停摆指示。详见 board-log §42、rx-results §6.21。

## 附：本报告主要证据索引

- 驱动：`work/m9-build/owrt-crysister/target/linux/bcmbca/files-6.18/drivers/net/ethernet/broadcom/bcm6856_xrdp/bcm6858_xrdp_main.c`（行号见正文；关键：`:107`、`:625`、`:661-710`、`:1828-1850`、`:1877-1900`、`:1928-2064`、`:2074-2075`、`:2330-2400`、`:2510-2514`、`:2558-2630`、`:2686-2693`、`:3846-3970`、`:4008-4135`、`:4190-4230`、`:4307-4420`、`:5380-5396`）
- DTS / 配置：`target/linux/bcmbca/dts/bcm96858-bgw320-505.dts:316-355`；`base-files/etc/board.d/02_network`；`base-files/etc/uci-defaults/99-bgw320-lan-ip`
- CFE 源码：`CFE-0034-source/sdkroot/cfe/cfe/board/bcm63xx_ram/src/dev_bcm63xx_eth_impl3.c:261-352,800-905`；`CFE-0034-source/sdkroot/cfe/build/broadcom/bcm63xx_ram/Makefile:260`
- SDK：`vendor/broadcom-sdk/rdp/projects/XRDP_CFE/drivers/rdd/rdd_data_structures_auto.h:2719-2801,3954-3975`；`.../rdd_init.c:56-107`；`.../rdd_common.c:128-152`；`vendor/broadcom-sdk/rdp/firmware/tm/xrdp/basic_scheduler/rdd_basic_scheduler.c:45-100,130-171`；`vendor/broadcom-sdk/rdp/drivers/rdp_subsystem/BCM6858/autogen/bbh_tx/XRDP_BBH_TX_AG.c:6419-6430`；`.../bbh_rx/XRDP_BBH_RX_AG.c:6343-6352`；`vendor/broadcom-sdk/rdp/projects/XRDP_CFE/drivers/rdp_subsystem/BCM6858/data_path_init.c:367-485`；`vendor/broadcom-sdk/rdp/drivers/rdp_subsystem/rdp_platform.h:140-154`
- 6858 LPORT 头文件/驱动：`kernel-4.1.45/kernel-include/shared/opensource/drv/lport/ag/BCM6858_A0_LPORT_AG.h:2558-2606,2653-2696,5088-5156,5876`；`port/drivers/lport/lport_drv.c:69-145,304-356,361-400,533-606,996-1027`
- 文档与日志：`docs/plans/M9-WRAPUP.md:25,123,142`；`M9-stage3-port-map.md:15,187-192`；`M9-stage3-lport-mac-design.md:165-178,211-212,327,345`；`M9-6856-to-6858-map.md:65,94-96`；`M9-stage3b-rx-research.md:122,126,140,206,212`；`M8-b1-results.md:9,37,128,208-210,236`；`M8-netdev-phy.md:155`；`port/owrt-test/logs/board-m9w20-t4.log:919`、`board-m9w24-t12.log:919`；`port/owrt-test/logs/p138-insmod-console.txt:512-516`

- **m9w36/m9w37 后续（Type B 现状与兜底）**：见 `docs/plans/M9-WRAPUP.md` §0.2、`M9-stage3-board-log.md` §47–§51；`tx_lock` 死锁已修（`b42e0a67`）；Type B 根因未解，兜底=整机复位/看门狗；多口需显式 `lan_ports=0xe` 且标注偶发停摆（~1/3 冷启）。归档脚本/日志：`port/owrt-test/logs/board-m9w3{6,7}*`、`board-serial_arc_m9w3{6,7}*.py`、`board-boottag2.py`、`hostping-m9w37-*.out`。
