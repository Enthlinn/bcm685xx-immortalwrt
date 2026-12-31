# M8 SFP/AE 10G 数据面静态调研（recon + 最小实现设计）

- 日期：2026-12-31
- 范围：只读静态调研（读源码/头文件/文档），不写代码、不构建、不上板、不运行任何会改设备的命令。
- 目标：回答「4.19 AE 10G 数据面全链路」「PON/AE 专用块」「4.19 RDPS 为 AE 配了什么」「M8 路线选项与最小实现方案」四个问题，并给出改哪几个函数/表、编号建议、first-cut 验证顺序与风险。
- 依赖事实（已完成，不在本文重复验证）：
  - M8 主线 6.18.69 用自研轻量 XRDP host-ring（`port/xrdp/xrdp_m3_probe_main.c`、`port/xrdp/xrdp_m3_netdev.c`、`port/xrdp/gen-src/`），LAN/WAN0-RJ45 已通（`m3lan0/1/4`）。
  - SFP 笼 10G AE 物理链路已通（`port/support/sfp_ae.c` + `pon_mode=ae10 pon_laser=1`，p198 `bring-up OK rc=0`，Windows X520 if27 `Up 10Gbps`），但**数据面完全未实现**：无 AE netdev、无帧收发、ARP/ICMP 无应答。
  - 4.19 参考：`bgw320-4.19.183-kernel-5a1b77c36`（真实跑通 10G AE）；4.1.x 参考源：`vendor/broadcom-sdk/rdp/drivers/rdpa/**`、`kernel-4.1.45/bcmdrivers/broadcom/char/epon/impl2/**`。
  - 已有调研：`docs/plans/M8-sfp-recon.md`、`M8-sfp-recon` 相关 `ae-forwarding-prereq.md`、`ae-tx-gate-analysis.md`、`M8-sfp-design.md`。

> **证据粒度声明**：4.19 内核树里 `bcmepon.ko` 没有源码，4.19 的行为证据来自 (a) 4.19 rootfs 脚本 `ae10-test.sh`、boot419/S19bgw-ae 日志，(b) `bcmepon.ko` 的 `modinfo`/`nm -u` 导入符号，(c) 同代（4.1.45/vendor SDK）`AeDriver.c`/`EponMac.c`/`Lif.c`/`Xif.c`/`PonManager.c` 以及 `rdpa_gem_ex.c`/`rdpa_port*.c`/`rdpa_egress_tm.c` 的源码。凡不能直接对应的，标 **[待验证]**。

---

## 0. 结论摘要（TL;DR）

1. **AE 口用 BBH_PON = BBH id 8**（`BBH_ID_NUM=9`），TX 基址 **0x80170000**、RX 基址 **0x80172000**（`WANBBH_PHYS_BASE 0x80170000`；`xrdp_m3_probe_main.c:1583-1638` 已验证会把 `BBH_RX/TX_ADDRS[8]` 从 WAN 窗口再 remap）。
2. **数据流**：
   - RX：`X520 if27 → 光纤 → WAN_TOP SerDes → XPCSRX → XIF → LIF → EPN(EPON MAC) → BBH_RX[8] → XRDP dispatcher/reorder → VIQ 8(normal) 或 VIQ 17(exclusive) → RNR core4 image4 processing 或 core1 image1 wan_direct → RDD RX flow table[flow 0] → vport 0 (RDD_WAN0_VPORT) → vport cfg 动作(trap host) → CPU RX 接口/CPU_RX 线程 → host RX ring → netdev(sfp0)`。
   - TX：`netdev → bcm_enet dispatch_pkt_epon → rdpa_cpu_send_sysb → CPU_TX (image2/core2) → US TX flow table[flow 0] → QoS table → QM US queue → US TM (image3/core3; basic scheduler → bbh_queue=8) → BBH_TX[8] (flow2port, PD FIFO 19 for XEPON) → EPN UTX → LIF → XIF → XPCSTX → SerDes`。
3. **AE 模式绕开 MPCP/LLID 过滤**：LIF 置 P2P + `llid promiscuous` + 连续激光，EPN `utxloopback=1`、`drxen/utxen=1`；**GEM/LLID 不需要真正的 T-CONT/LLID 协议**，但 4.19 仍创建一个「假」`rdpa_gem` index 0 来产生硬件副作用（RX flow 0→dest ETH/vport 0、BBH_RX min/max pkt sel flow 0、TX `flow2port` flow 0、US `tx_flow_enable(0)`）。M8 不需要 `rdpa_gem` 对象，但**必须复现这些硬件写入**。
4. **M8 关键利好**：`xrdp_m3_probe.ko` 里已经链接了 `data_path_init_fiber`（`T 0x12248`）、`qm_wantype_init`、`bbh_tx_pon_init`、`rdd_tm_epon_cfg`（`nm port/xrdp/xrdp_m3_probe.ko`），且 `xrdp_m3_probe_main.c:1626-1628` 已经把 `BBH_RX/TX_ADDRS[8]` 重映射；`rdp_block_enable`/`dispatcher_reorder_init` 也已配置 VIQ 8/17 和 RNR group 0/1。**缺的是：PON 初始化调用、US TX 流/队列绑定、RX flow 0 + vport 0 配置、netdev/协议栈接入**。
5. **推荐路线**：**方案 A′（PON 原生 BBH + M8 host ring，带 `m3sfp0` netdev）**，即 4.19 AE 语义 + M8 现有 host ring/CPU_RX/CPU_TX/RNR/QM 基础设施，不碰完整 RDPA 大栈。first cut：
   - 初始化：在 `sfp_ae_setup()` 成功后调用现成的 `data_path_init_fiber(MAC_TYPE_XEPON)`（或等价的 PON-only 子集），并修正 `xrdp_poc_stubs.c` 两个 stub（`rdpa_is_epon_ae_mode`、`rdpa_wan_speed_get`）。
   - RX：先按 4.19 配置（BBH_RX PON：`mac_mode epon/xepon`、`normal_viq=8`、`excl_viq=17`、`exc_en=1`）+ RX flow 0→vport 0 + vport0 trap；若 `exc_en=1` 走 VIQ17/core1 wan_direct 在 M8 不成立（见 §1.2 的 [待验证]），改用 `exc_en=0` 让 PON 走 normal VIQ8 → RNR group0 → core4 processing，**直接复用 M8 已验证的 LAN RX flow/vport/ring0 路径**（这是 M8 最省事的差异化点）。
   - TX：复用 M8 CPU_TX host ring（core2）+ US flow 0：`rdd_tx_flow_enable(0, us, 1)`（默认已开）、`rdd_tc_to_queue_entry_set(0, us, tc, us_q)`、`rdd_basic_scheduler_cfg(us, sched, {bbh_queue_index=8})` + `rdd_basic_scheduler_queue_cfg(us, sched, {qm_queue_index=us_q})`、`ag_drv_bbh_tx_wan_configurations_flow2port_set(BBH_TX_WAN_ID, 0, 0, 1)`；新增 US 版 TX 描述符（`dir=US, wan_flow=0`）。
   - netdev：`m3sfp0`（或 `sfp0`）复用 `xrdp_m3_netdev.c`，但 `xrdp_m3_netdev.c:205-209` 目前只把 vport 1..5 映射到 lport 0..4，需要为 SFP 的 vport（建议 0，与 4.19 `RDD_WAN0_VPORT` 一致）增加映射，或在 RX 分发处按 vport 分流。
6. **未决关键点**：PON 的 BBH RX 实际走 normal VIQ8 还是 exclusive VIQ17（`exc_en` 语义）**[待验证]**；4.19 AE 在 vport0 上到底靠什么把帧送给 CPU（vport cfg trap / default flow 的 classifier context）**[待验证]**；AE 下 EPN/BBH 解析出的 flow index 是否为 0 **[待验证]**；US TM/TX flow 0 在 M8 上是否已有残留/是否需新增 `rdd_tc_to_queue` 绑定 **[待验证]**；PON 块时钟/复位（`EPON_TOP.RESET` 与 `sfp_ae.c` 的先后顺序）**[待验证]**。

---

## 1. 4.19 AE 10G 数据面全链路

### 1.1 端到端路径（硬件块 → 队列 → RNR → CPU ring → netdev）

#### RX（对端 → 本机）

```
X520-2 if27 (10GBASE-R, 以太网 9)
  └─ 光纤/SFP+ ─ WAN_TOP SerDes (0x80144000; AE 10G 10.3125G, PMD/PMI 配置; sfp_ae.c)
       └─ XPCSRX (0x80143000; 64b/66b PCS, RS-FEC)          [4.19 判链路: RX_STATUS.CWLOCK=1 且 !CWLOSS]
            └─ XIF (0x80142800; MAC/PCS 适配, P2P, XIF_MAC_MODE)
                 └─ LIF (0x80141800; P2P, LLID promiscuous, FEC, 激光控制)
                      └─ EPN (0x80141000; EPON MAC; AE: utxen/utxloopback, drxen, max frame)
                           └─ BBH_RX [id 8 / PON] (0x80172000)
                                ├─ mac_mode: is_epon=1, is_xgpon=0(EPON) / 1(XEPON)
                                ├─ normal_viq=8, excl_viq=17, exc_en=1 (PON)
                                ├─ EPON/XEPON pattern 检测 0x8808 (EPON control) offset=1
                                └─ flow 选择: AE 用 gem/flow 0
                                     └─ XRDP dispatcher (reorder)
                                          ├─ VIQ 8  (normal, group0; mask bits 0..8) ──→ RNR core4 image4 processing
                                          │        └─ RX flow table (core4 image4 @0x1000)
                                          │             └─ flow 0 → dest ETH, vport 0 (RDD_WAN0_VPORT)
                                          │                  └─ vport cfg (SA/DA lookup / miss action → trap host)
                                          │                       └─ CPU RX 接口 (image1 CPU_RX 线程, core1)
                                          └─ VIQ 17 (exclusive, group1) ──→ RNR core1 image1 wan_direct (thread0)
                                                   └─ RX flow table (core1 image1 @0x800)
                                                        └─ flow 0 → vport 0 → (同上 trap→CPU)
                                     └─ CPU_RX (image1, core1) host ring0 → 驱动取帧 → bcm_enet → netdev sfp0/eth5
```

#### TX（本机 → 对端）

```
netdev (sfp0 / eth5, 10G)
  └─ bcm_enet enet_xmit → dispatch_pkt_epon() → rdpa_cpu_send_sysb()/rdpa_cpu_send_raw()
       └─ CPU_TX host TX ring (CPU_TX 引擎: image2, RNR core2)  [QM queue: CPU_TX egress]
            └─ CPU TX descriptor: dir=US, wan_flow=0 (flow 0), queue?
                 └─ US TX flow table[0] (WANBIT=0<<8 | flow0) valid=1
                      └─ QoS table (tc→qm_queue) → QM US queue
                           └─ US TM (image3, RNR core3; thread: OVL_BUDGET/WAN_THREAD/UPDATE_FIFO)
                                ├─ US TM BBH queue descriptor[bbh_queue=8] (basic scheduler)
                                └─ QM US queue → BBH_TX[8]  [flow2port: flow 0 → gem_port 0, calc_crc/encrypt 0]
                                     └─ BBH_TX [id 8 / PON] (0x80170000; PD FIFO 19 (XEPON), flow→port)
                                          └─ EPN (UTX; AE: utxen=1, utxloopback=1)
                                               └─ LIF (LLID 0x5555, P2P, 连续激光)
                                                    └─ XIF (P2P, MAC mode)
                                                         └─ XPCSTX (0x80143800) → WAN_TOP SerDes → 光纤 → X520 if27
```

> 证据：4.1.45 `AeDriver.c:137-199`（`ae_enable_link`/`epon_ae_enable`）、`:333-419`（US TM ensure）、`:931-989`（`EponAeDriverInit`）；`EponMac.c:2012-2128`（`EponEpnInit`）、`Lif.c:919-988`（`LifInit`）；`vendor/broadcom-sdk/rdp/drivers/rdpa/xrdp/rdpa_gem_ex.c:137-195`（`_cfg_ds_gem_flow_hw`/`_cfg_us_gem_flow_hw`）、`rdpa_port_ex.c:502-515`（`port_flow_add` + AE `rdd_tx_flow_enable(0, us, 1)`）。

### 1.2 AE 口的关键编号（4.19 参考值）

| 项 | 4.19/AE 参考值 | 证据 |
|---|---|---|
| BBH 实例 | **BBH_ID_PON = 8**（`BBH_ID_NUM = 9`） | `gen-src/rdp_subsystem/rdp_drv_bbh_tx.h:51-52`（`XRDP_BBH_PER_LAN_PORT` 时 `BBH_TX_WAN_ID=BBH_ID_PON`）；`data_path_init.c:580/834` |
| BBH_TX[8] / BBH_RX[8] 物理基址 | 0x80170000 / 0x80172000（`WANBBH_PHYS_BASE 0x80170000`） | `docs/plans/M8-sfp-recon.md`（`6858_map_part.h:131`）；`xrdp_m3_probe_main.c:1583-1638` |
| BBH_RX PON VIQ | `normal_viq = 8`，`excl_viq = 17`（=`BBH_ID_NUM+8`），`exc_en = 1`（PON only） | `gen-src/rdp_subsystem/data_path_init.c:580-617`（`bbh_rx_pon_init`） |
| BBH_RX PON mac_mode | EPON：`is_epon=1,is_xgpon=0`；XEPON：`is_epon=1,is_xgpon=1` | 同上（`bbh_rx_mac_mode_cfg`） |
| BBH_RX PON pattern | EPON/XEPON：`EPON_CONTROL_PATTERN_LSB=0x88080000`，mask `0xfffe0000`，`pattenoffset=1`，`pattern_en=1` | 同上 |
| BBH_RX PON 包长/开销 | `min_pkt_size=64`(WAN)；第 2 组 `MIN_OMCI_PKT_SIZE=16`；`max=mtu`；`SOP_OFFSET=18`；`crc_omit_dis=0` | 同上及 `rdp_platform.h` 常量 |
| PON normal/excl 在 dispatcher 的映射 | 正常 VIQ0..8 → RNR group0（processing, core4）；exclusive VIQ9..17 → RNR group1（wan_direct, core1）；PON normal=8 在 group0，excl=17 在 group1 | `data_path_init.c:1397-1452`（VIQ init）、`:1576-1640`（rnr_group_cfg / `dsptchr_rnr_group_list`） |
| RNR core ↔ image | core0=image0(ds_tm)，core1=image1(cpu_rx + wan_direct)，core2=image2(cpu_tx)，core3=image3(us_tm)，core4..15=image4(processing) | `gen-src/rdd/rdd_map_auto.c:38-43`；`rdd/rdd_map_auto.h:40-55` |
| RX flow 表 | core1(image1) 表地址 0x800；core4..15(image4) 0x1000；每 core 320 项 | `rdd/rdd_runner_defs_auto.h:235,954-958`；`rdd/rdd_data_structures_auto.c:920-939` |
| AE RX flow index | **flow 0**（假 GEM flow 0；`rdd_rx_flow_cfg(gem_flow, destination, RDD_WAN0_VPORT, cntr)`） | `rdpa_gem_ex.c:137-170`（`_cfg_ds_gem_flow_hw`）；`rdd_runner_proj_defs.h:50`（`RDD_WAN0_VPORT = RDD_VPORT_ID_0`） |
| AE RX vport | **0**（`RDD_WAN0_VPORT`；M8 的 LAN/WAN0-RJ45 用 vport 1..5） | `rdd_runner_proj_defs.h:50`；`rdpa_gem_ex.c` 同上 |
| AE TX flow index | **US flow 0**：`PORT_OR_WAN_FLOW_TO_TX_FLOW(0, us) = WANBIT(0)<<8 | 0 = 0` | `gen-src/rdd/rdd_common.h:34-39,55-57`；`rdd/rdd_common.c:378-385` |
| AE TX flow enable | `rdd_tx_flow_enable(0, rdpa_dir_us, 1)`（`port_flow_add` 在 `ae_enable`/WAN 分支调用；`rdd_init` 默认也 enable 0..8） | `vendor/broadcom-sdk/rdp/drivers/rdpa/xrdp/rdpa_port_ex.c:502-515`；`gen-src/rdd/rdd_init.c:1048-1055` |
| AE TX flow2port | `ag_drv_bbh_tx_wan_configurations_flow2port_set(BBH_TX_WAN_ID=8, data=gem_port|calc_crc<<16|encrpt<<17, gem_flow=0, 1)`；AE `gem_port=0, crc=0, encrypt=0` | `rdpa_gem_ex.c:168-180`；`gen-src/rdp_subsystem/rdp_drv_bbh_tx.h:51-52` |
| AE TX US TM | `epon_ae_us_tm_ensure`: 若无 TM 则新建 US egress TM（`level=queue`, `mode=sched_sp`），queue 0..7（`AE_US_TM_NUM_QUEUES=8`），`drop_alg=dt`, `drop_threshold=128`，再 `rdpa_port_tm_cfg_set` 绑定 | `kernel-4.1.45/bcmdrivers/broadcom/char/epon/impl2/AeDriver.c:333-419` |
| US TM → BBH queue | US basic scheduler 的 `bbh_queue_index` 就是 `BBH_ID_PON=8`（US 不做 XLMAC 重映射）；US TM BBH queue table 40 项 | `gen-src/rdd/rdd_basic_scheduler.c:45-110`；`rdd/rdd_ag_us_tm.c:63-84` |
| QM US 队列 | 来自 `drv_qm_get_us_start()..drv_qm_get_us_end()`（动态划分）；EPON 专用队列 `drv_qm_get_us_epon_start/end()`（仅 `MAC_TYPE_EPON`，10G XEPON 不用） | `gen-src/rdp_subsystem/rdp_drv_qm.c:110-160`；`data_path_init.c:1777-1888`（`qm_wantype_init`） |
| RNR core 数 | `rdp_core_to_image_map` 16 项（core0..15），`rnr_enable` 循环 `0..RNR_LAST` | `rdd_map_auto.c:38-43`；`data_path_init.c:2346-2350`（`ag_drv_rnr_regs_rnr_enable_set`） |
| PON PD FIFO 大小 | EPON `5`，XEPON `19`，GPON `5`（每段 `X_0_7`/`X_8_15`，其余 0） | `gen-src/rdp_subsystem/rdp_platform.h:111,118,124`；`data_path_init.c:2400-2415` |

> 注：任务 brief 里 M8 说的「RNR core0(RX)/core2(TX)」与 6.18 源码映射（core1=cpu_rx，core2=cpu_tx）有编号出入。以 6.18 `rdd_map_auto.c:38-43` 为准：**cpu_rx/wan_direct = core1（image1），cpu_tx = core2（image2）**。M8 运行日志里 `XRD` 的 "core0" 可能是 RNR 引擎/描述符槽位的另一套编号，写代码时务必以 `get_runner_idx()` / `rdp_core_to_image_map` 为准。**（[待验证] M8 驱动里 `cpu_redirect_mode` 是否改写了 CPU_RX 的归属 core；见 `xrdp_m3_probe_main.c:1303-1320`。）**

### 1.3 与 M8 现有 LAN/WAN0 配置的对照

| 项 | M8 LAN / WAN0-RJ45（已通） | 4.19 AE 参考 | M8 需新增/差异 |
|---|---|---|---|
| BBH id | LAN：0..7（XLMAC）；WAN0-RJ45：lport0 ↔ BBH 4/0 映射（`M8-dp4-results.md`） | **8 (PON)** | 用 `BBH_RX/TX_ADDRS[8]`（已 remap, `xrdp_m3_probe_main.c:1626-1628`） |
| BBH RX 配置 | `bbh_rx_cfg(bbh_id=GBE WAN)`：`normal_viq=bbh_id`, `excl_viq=BBH_ID_NUM+bbh_id`, `excl_cfg.exc_en=0` | `mac_mode epon/xepon`, `normal_viq=8`, `excl_viq=17`, `exc_en=1`, EPON pattern | 新增 PON `bbh_rx_cfg`（`data_path_init.c:580-617`） |
| dispatcher VIQ | VIQ 0..7 LAN normal；9..16 exclusive（group1 only PON? 见下） | 8 normal(PON)、17 exclusive(PON) | `dispatcher_reorder_init` 已写 VIQ8/17 与 group0/1（`data_path_init.c:1397-1640`），M8 无需改，但要确认 `driver` 实际执行到（`_CFE_REDUCED_XRDP_` 未定义，`nm` 有 `dispatcher_reorder_init`） |
| RNR 处理 | RX processing = image4/core4；CPU_TX = image2/core2；CPU_RX = image1/core1；US_TM = image3/core3 | 同左（direct path 额外用 core1 image1 wan_direct thread0） | PON 若走 VIQ8→group0→core4 则完全复用现有路径；若走 VIQ17→core1 需确认 image1 thread0 与 core1 RX flow 表 |
| RX flow | LAN flow 256+? / 288+?（`xrdp_m3_flow_maps[]`，`xrdp_m3_probe_main.c:3025`；WAN0-RJ45 flow 295→vport1，`M8-dp4-results.md`） | **flow 0** → dest ETH, vport 0 | 新增 flow 0（若与 M8 已用 flow 冲突需改；M8 当前 LAN 流在 256.. 段，flow 0 空闲）**[待验证：M8 `xrdp_m3_flow_maps[]` 是否含 flow 0 / def_flow=0]** |
| RX vport | vport 1..5 ↔ lport 0..4（`xrdp_m3_netdev.c:205-209`） | **vport 0**（`RDD_WAN0_VPORT`） | vport 0 目前未配置（`xrdp_m3_init_flow_vport` 只写 vports[] 里列出的项，`:4287`）；需新增 vport 0 配置（SA/DA lookup + miss trap，同 LAN 模板） |
| RX host ring | ring 0（`M3_DATA_RING 0`，64 项；`M3_CPU_RING_ENTRIES 256`；feed ring、recycle）；`xrdp_m3_netdev.c:387-394` 从 `rdp_cpu_ring_get_packet()` 取 | CPU_RX ring（4.19 用 ring0 等） | 可共享 ring0（按 vport 分流）或新开 ring id；vport→netdev 映射需扩展 |
| RX netdev | `m3lan0..4`（`xrdp_m3_netdev.c`），`nd_lport_mask` 默认 0x2 | `sfp0`/`eth5`（4.19 `aeport19` 创建 eth5 后 rename sfp0） | 新增 `m3sfp0`（推荐）或改名 `sfp0`；复用 netdev 逻辑 |
| TX flow | DS：`PORT_OR_WAN_FLOW_TO_TX_FLOW(port+1, ds)` = `0x100|...`（`xrdp_m3_tx_port_setup_one`, `:2185`） | **US flow 0**（`WANBIT=0`, flow 0） | 新增 US 分支（`rdd_tx_flow_enable(0, us, 1)` 默认已开，仍需 QoS 映射/US TM 绑定） |
| TX QM queue | DS 队列 160..164（`txp[port].qm_q=qbase+port`，`M8-dp4-results.md`） | US 队列：`drv_qm_get_us_start()..us_end()`，AE 10G 选 1 个 US queue | 从 US 队列池分配（`dpi_params` `number_of_us_queues=128`），具体起始值运行时读 `drv_qm_get_us_start()` **[待验证运行值]** |
| TX scheduler / BBH | DS basic scheduler idx=port/sched 0..，`rdd_basic_scheduler_cfg(ds, sched, {bbh_queue_index=port 或 swap})` | US basic scheduler：`bbh_queue_index=8`，`queue_scheduler_index=0` | 新增 US `rdd_basic_scheduler_cfg(rdpa_dir_us, ...)` + `rdd_basic_scheduler_queue_cfg(us, ...)` |
| BBH TX | LAN：DS BBH 0..4；`XRDP_BBH_PER_LAN_PORT` 下每口独立 BBH 队列 | BBH_TX[8]；`BBH_TX_WAN_ID=8`；`flow2port` flow 0；PD FIFO 19（XEPON） | 复用 `ag_drv_bbh_tx_*`；`bbh_tx_pon_init` 已把 `rnr_cfg/pm` 按 XEPON 配好（`data_path_init.c:834-967`） |
| STB (GE WAN) | `bbh_id_gbe_wan=BBH_ID_NULL`（M8 dpi） | 不涉及 | — |

---

## 2. PON / AE 专用块详解

### 2.1 BBH_PON（WAN BBH）

- **地址/编号**：`BBH_ID_PON = 8`（LAN BBH 0..7 对应 XLMAC ×7 + XLMAC1_3_RGMII 等）；物理窗口 `WANBBH_PHYS_BASE = 0x80170000`，`BBH_TX[8]` 在 **0x80170000**，`BBH_RX[8]` 在 **0x80172000**。M8 的 `xrdp_m3_probe_main.c:1583-1638` 在 `ctx.wan_map_ok` 时把 `BBH_RX/TX_ADDRS[8]` 加 `wb`（WAN 窗口 virt 基址），并在 `:10837-10840` 的 clock-gate 中按 `wan_map_ok` 决定是否碰 PON BBH。`port/xrdp/xrdp_m3_probe_main.c:1284-1286,1486-1496` 保存 `wan_virt/wan_map_ok`。
- **与 M8 LAN BBH inst 0..4 的差异**：
  1. id 8 不在 XRDP 主块窗口，需要 `WANBBH` 映射（M8 已有 `wan_map_ok`/`wan_virt`）。
  2. BBH_RX PON 多一套 `mac_mode`（epon/xgpon）+ `normal/excl` 双 VIQ + `exc_en` + EPON pattern（0x8808）+（可选）`ploam_en/user_prio3_en`。
  3. BBH_TX PON 多 `wan_configurations`（`flow2port`、`pd_base/pd_size`、PD FIFO 大小、`sts/msg rnr_cfg`、EPON 专用 FIFO 大小）；`bbh_id_gbe_wan` 的 GBE 路径不用这些。
  4. 6858 PON 使用 **DMA0/SDMA0**（`port/rdpa-core/rdp_subsystem/rdp_drv_dma.h:57-100`；M8-sfp-recon 已记）。M8 LAN 也用 DMA0/SDMA0，**配置 `bbh_tx_pon_init` 时会改写 DMA/SDMA 配置，需确认与 LAN 并存**（[待验证]，见 §4.6）。
- **BBH_RX PON 关键配置**（`gen-src/rdp_subsystem/data_path_init.c:580-617` `bbh_rx_pon_init`；`rdp_drv_bbh_rx.c:116-141` `drv_bbh_rx_configuration_set` 写的寄存器）：
  - `disp_bb_id = BB_ID_RX_PON_ETH(45)`，`sbpm_bb_id = BB_ID_SBPM`；`normal_viq=8`，`excl_viq=17`；`excl_cfg.exc_en=1`。
  - `mac_mode_cfg`：`is_epon = (wantype==MAC_TYPE_EPON || wantype==MAC_TYPE_XEPON)`；`is_xgpon = (wantype==MAC_TYPE_XGPON || wantype==MAC_TYPE_XEPON)`。
  - `min_pkt_size[0]=64`（`MIN_WAN_PKT_SIZE`），`min_pkt_size[1]=16`（`MIN_OMCI_PKT_SIZE`）；`max_pkt_size=mtu`；`per_flow_th = BBH_RX_FLOWS_32_255_GROUP_DIVIDER`；`crc_omit_dis=0`；`sop_offset=18`（`SOP_OFFSET`）。
  - EPON/XEPON：`pattern_recog` = `LSB=0x88080000`, mask=`0xfffe0000`, `MSB=0`, `pattenoffset=1`, `pattern_en=1`。
  - GPON/XGPON 才有：`ploam_en=1`, `user_prio3_en=1`。
  - 末尾 `ag_drv_bbh_rx_general_configuration_enable_set(BBH_ID_PON, 1, 1)`（即 PON 的 BBH_RX 总使能由 `bbh_rx_pon_init` 自己写，`rdp_block_enable` 的循环只到 `idx < BBH_ID_PON`，不含 PON——`data_path_init.c:2325-2331`）。
  - `drv_bbh_rx_configuration_set` 写 AG：`dispatcher_sbpm_bb_id_set`, `dispatcher_virtual_queues_set`, `pattern_recog_set`, `pause/pfc/ctrl/pattern/exc_en_set`, pkt_size[0..3], `sopoffset`, `crcomitdis`, `g9991en`, `perflowth`, `flow_ctrl_drops/timer`, `sbpmcfg`（`rdp_drv_bbh_rx.c:116-141`）。
- **BBH_TX PON 关键配置**（`data_path_init.c:834-967` `bbh_tx_pon_init`；`rdp_drv_bbh_tx.c` → `drv_bbh_tx_configuration_set`）：
  - `mac_type = wantype`（XEPON/EPON/GPON）。
  - `rnr_cfg[0]`：EPON 用 `EPON` runner 线程（`IMAGE_3_US_TM_WAN_EPON_THREAD_NUMBER=9`，`tcont_addr=IMAGE_3_BBH_TX_EPON_QUEUE_ID_TABLE_ADDRESS>>3`(0x2be8>>3), `skb_addr=0`）；XEPON 用普通 `US_TM_WAN_THREAD_NUMBER=8`，`tcont_addr=IMAGE_3_US_TM_BBH_TX_QUEUE_ID_TABLE_ADDRESS>>3`(0x1de8>>3)，`ptr_addr=IMAGE_3_US_TM_BBH_TX_EGRESS_COUNTER_TABLE_ADDRESS>>3`(0x1d80>>3)。
  - `ag_drv_bbh_tx_dma_epon_urgent_set(BBH_ID_PON, 1)` / `sdma_epon_urgent_set(BBH_ID_PON, 1)`。
  - `ag_drv_bbh_tx_common_configurations_arb_cfg_set(BBH_ID_PON, 1)`。
  - PD FIFO：XEPON `[0..7]=19`，`[8..15]=19`，`[16..39]=0`（`BBH_TX_XEPON_PD_FIFO_SIZE_0_7=19`），基址递增（`pd_fifo_base_t.base0/base1` 公式 `base1=size0+1; next base0=prev base1+size1+1`）。
  - `config.queue_to_rnr`（`g_wan_queue_to_rnr`，WAN 队列 → RNR group/task）；`pd_empty_threshold=1`，`pd_bytes_threshold_en=0`；`src_id.fpmsrc=BB_ID_FPM`, `sbpmsrc=BB_ID_SBPM`, `msgrnrsrc=BB_ID_...`；`dma_cfg/sdma_cfg/ddr_cfg`；`base_addr_low/high[0]` = FPM packet 基址（`rdp_ddr_pkt_base_virt`），`[1]=0`；`max_otf_read_request`；`bbh_tx_abs_address_count_sram_set(BBH_ID_PON, 0/1)`（skb_addr = `IMAGE_3_US_TM_CPU_TX_ABS_COUNTERS_ADDRESS>>3`）。
  - RX/TX 类型常量（`rdp_platform.h`）：`MIN_WAN_PKT_SIZE=64`、`MIN_OMCI_PKT_SIZE=16`、`SOP_OFFSET=18`、`EPON_CONTROL_PATTERN_LSB=0x88080000`、`BBH_TX_XEPON_PD_FIFO_SIZE_0_7=19`、`BBH_TX_EPON_PD_FIFO_SIZE_0_7=5`、`BBH_TX_GPON_PD_FIFO_SIZE_0_7=5`。

### 2.2 EPN / LIF（及 XIF）数据面寄存器（4.1.45 参考实现）

> 注意：4.19/4.1.45 的寄存器命名来自 `EponMac.c`/`Lif.c`/`Xif.c` 里的 `ag_drv_*` 调用；M8 的 `port/xrdp/gen-src` 也包含 `xrdp_drv_epon_*`/`lif`/`xif` AG 层（`port/xrdp/gen-src/rdp_subsystem/` 下），可直接调用同一组 AG 接口。**（[待验证]：M8 的 `sfp_ae.c` 是否已经完成了 `XIF/XPCSTX/XPCSRX` 的等效配置，若是，数据面只需补 EPN/LIF 与 EPON_TOP 复位协调。）**

| 块 | 寄存器/字段（4.1.45 名称） | AE 值 / 动作 | 4.1.45 证据 |
|---|---|---|---|
| EPON_TOP | `RESET` | 依次释放 `EpnR/LifR` 等复位位（`EponTopClearReset(EponTopEpnR/LifR,...)`）；`sfp_ae.c` 直接写 `EPON_TOP.RESET=0x71`（4.19 判据） | `EponMac.c:198-240`；`sfp_ae.c`；`ae10-test.sh` |
| EPON_TOP | `CONTROL` | `up10g=1, dn10g=1`（AE 10G: 0x3）；`dn2g` 仅非 AE 2.5G | `EponMac.c:159-198`；`ae10-test.sh`（0x80140010=0x3） |
| LIF | `LIF_LLID` | AE：`0x5555 | LifLlidEn`（`LifCreateLink(0,0x5555)`） | `Lif.c:641-648`；`AeDriver.c:137-157` |
| LIF | `LIF_PON_CONTROL` | AE：`cfp2pmode=1`，`cfp2pshortpre`（由 `bgw_ae_shortpre` 决定），`cftxlaseron=1`, `cflaseren=1`（`LifLaserTxModeSet(continuous)`）；否则 `cfgrxdatabitflip=1`, `cftxlaseronacthi` 等 | `Lif.c:694-723, 919-988`；`AeDriver.c:931-989` |
| LIF | `LIF_PON_INTER_OP_CONTROL` | AE：`cfgllidpromiscuousmode=1`（LLID 不过滤） | `Lif.c:919-988` |
| LIF | `LIF_FEC_CONTROL` | `cffecrxenable=1; cffectxenable=1; cffectxfecperllid=1` | 同上 |
| LIF | `LIF_SEC_CONTROL` | `secuprstn_pre=1; secdnrstn_pre=1` | 同上 |
| LIF | `LIF_PON_CONTROL` 复位/使能 | `liftxrstn_pre=1; liftxen=1`；`LifDisableLink/LifEnableLink` 清/置 `LifLlidEn` | `Lif.c:576-611, 919-988` |
| LIF | `LIF_INTERRUPT` | `ag_drv_lif_int_status_set(all ones)` 清中断 | `Lif.c:919-988` |
| EPN | `EPN_CONTROL_0` | `utxen=1; utxrst_pre_n=1; drxen=1; drxrst_pre_n=1;` FCS 选项 `cfgreplaceupfcs=1; cfgappendupfcs=1; rptselect=1`；**AE: `utxloopback=1`** | `EponMac.c:2012-2128`（`EponEpnInit`） |
| EPN | `EPN_MAX_FRAME_SIZE` | `ag_drv_epn_max_frame_size_set(maxFrameSize)`；10G cap `EponMaxFrameSize10G` | `EponMac.c:1879-1900, 2012-2128` |
| EPN | `EPN_CONTROL_1` | `disablediscscale=1; cfgstalegntchk=1; clronrd=1` | 同上 |
| EPN | `EPN_SOURCE_MAC_SA` 等 | `EponSetMac(link,&mac)`（base MAC，低 16 位递增） | `PonManager.c:1990-2060` |
| EPN | `EPN_DROP_DISC_GATES` | AE：对 `link=0..TkOnuMaxBiDirLlids-1` 置 1（`ag_drv_epn_drop_disc_gates_set(link,1)`） | `EponMac.c:2012-2128` |
| EPN | `EPN_GNT_*` / MPCP 相关 | `EponEpnInit` 里 `max_gnt_size/timestamp/gnt_interval/...` 只对 1G EPON 正常模式有意义；AE 不跑 MPCP（`EponAeDriverInit` 不调 `PonManagerPoll` 的 timer，见 `EponGetMacMode()` 分支），但 `ag_drv_epn_*` 仍被初始化 | `EponMac.c:2012-2128`；`PonManager.c:2045-2060` |
| EPN | `BBH_UPS` 故障 | `EponBBHUpsHaultClr(data_port)`：`ag_drv_epn_main_int_status_set({inttruantbbhhalt=TRUE})`；`StatusClr(link)`：`ag_drv_epn_bbh_ups_fault_int_status_set(link, TRUE)` | `EponMac.c:1391-1430` |
| EPN | data port 统计 | `EponDataPortOp(dir)`：`ag_drv_epn_data_port_address_set/command_set/data_0_get` | `EponMac.c:1448-1502` |
| XIF/XPCSTX/XPCSRX | — | `sfp_ae.c` 已完成（SerDes/PMD、XPCSRX 64b/66b+RS-FEC、XPCSTX、XIF），4.19 判据 `XPCSRX.RX_STATUS.CWLOCK=1 && !CWLOSS` | `sfp_ae.c`；`ae10-test.sh`；`Xif.c:769-1380` |

- **EPON_TOP 复位时序冲突**：4.1.45 `EponEpnInit()` 开头 `EponTopClearReset(EponTopEpnR, TRUE); mdelay(20); ...`，`LifInit()` 开头 `EponTopClearReset(EponTopLifR,...)`。如果 M8 在 `sfp_ae_setup()` 已把链路带起来、XPCS lock 之后再调 EPN/LIF 初始化并再次写 `EPON_TOP.RESET`，可能打断 XPCS/XIF 状态。**建议顺序**：EPN/LIF 初始化放在 `sfp_ae.c` 的 SerDes→XIF/XPCS 使能**之前**（或在 `sfp_ae_setup` 内部把 EPN/LIF init 融入它已有的 `ae_sequence`），不要在 link-up 后再 reset `EPON_TOP.EPNR/LIFR`。**[待验证：`EponTopClearReset` 的具体位与 `sfp_ae.c` 0x71 是否等价覆盖]**

### 2.3 GEM/LLID 是否必须

- **AE 模式不跑 MPCP/LLID 发现**：`LifCreateLink(0,0x5555)` + `LIF_PON_CONTROL.cfp2pmode=1` + `LIF_PON_INTER_OP_CONTROL.cfgllidpromiscuousmode=1`，使 LIF 对所有 LLID 放行；EPN `utxloopback`/`utxen` 使 TX 无需 grant。`EponGetMacMode() != EPON_MAC_NORMAL_MODE` 时不注册 MPCP timer（`PonManager.c:2045-2060`、`EponDriver.c`/`EponUser.c`）。
- **但 4.19 仍创建一个 GEM flow 对象**：`EponAeDriverInit()` 调 `bdmf_new_and_set(rdpa_gem_drv(), NULL, {index=0, ds_cfg={discard_prty=low, destination=rdpa_flow_dest_eth}}, &gem)`（`AeDriver.c:931-989`；`gem` 句柄）。`rdpa_gem_ex.c` 对 index 0 的硬件副作用：
  - DS：`set_def_flow` → `rdd_rx_default_flow_cfg(0, ctx_idx, &context)`（default classifier context）；`_cfg_ds_gem_flow_hw(cfg_gem=1, flow=0, ...)` → `BBH_RX min/max pkt selection flows_0_15[0]` + `rdd_rx_flow_cfg(0, destination=rdpa_flow_dest_eth, RDD_WAN0_VPORT, cntr)`。
  - US：`_cfg_us_gem_flow_hw(cfg_gem=1, flow=0, ...)` → `ag_drv_bbh_tx_wan_configurations_flow2port_set(BBH_TX_WAN_ID, data=gem_port|..., 0, 1)` + `rdd_tm_flow_cntr_cfg(0, cntr)` + `rdd_tx_flow_enable(0, us, 1)`。
- **M8 是否可绕开 GEM/LLID 直接 LIF→BBH_PON**：**可以绕开 `rdpa_gem` 对象，但不能绕开上述 BBH/UVF/TX flow 0 的硬件副作用**。M8 无 `rdpa_gem` 驱动，直接通过 `xrdp_drv_bbh_rx_ag` / `xrdp_drv_bbh_tx_ag` / `rdd_*` 写同样配置即可；硬件上 LIF PROMISCUOUS + EPN 输出的帧在 BBH_RX 解析为 flow 0（[待验证] AE P2P 是否恒为 flow 0，4.1.45 通过 gem index 0 间接说明是）。

---

## 3. 4.19 RDPS / bcmepon 为 AE 配置了哪些东西

### 3.1 4.19 启动/配置序列（真实跑通 10G 的路径）

4.19 rootfs `bgw320-4.19.183-kernel-5a1b77c36/rootfs/files/usr/lib/bgw/ae-tools/ae10-test.sh`（以及 boot419 日志 / `S19bgw-ae`）给出：

1. PSP scratchpad 检查：`WanRate=1010`（10G）、`RdpaWanType=GBE/EPONMAC`、`WanOEMac`（4.1.45 侧键 `RDPA_WAN_RATE_PSP_KEY`，`AeDriver.c:421-492`）。
2. SFP EEPROM 探测（I2C 0x50 byte0=0x03）。
3. `insmod pmd.ko`（PMD 驱动 / SerDes 基础设施）。
4. `rdpa_mw`（用户态工具，对 `/dev/bcmrdpa` 发 ioctl **0xBDD09**）→ 内核 `rdpa_init_system`/`rdpa_init_system_fiber` → `system_data_path_init_fiber` → **`data_path_init_fiber(MAC_TYPE_EPON/MAC_TYPE_XEPON)`** + `wan_serdes_config(SERDES_WAN_TYPE_AE_10G)`。
5. `insmod bcmepon.ko epon_usr_init=1`（4.19 树里 `epon_usr_init=1` 才走 AE；4.1.45 相反：`epon_usr_init=0` 走 AE、`1` 走普通 EPON 栈；见 `AeDriver.c:931`/`arch/arm64/boot` 4.1.45 记录）。
6. 检查 `/proc/aemode/switch` 存在、日志无 `Failed to create wan port`。
7. `aeport 13 0 bcmsw`（用户态工具 `bgw-cfe/work/ae19/aeport19.c`，ioctl **0x89fd** = `ETHSWPORTCREATE`，`net_port{port=EPON_AE(8), speed=1010(6), ifname=eth5}`，payload 0x1c8，`net_port` 在 +32）→ `bcm_enet` `_handle_add_port_ae` → `port_create` + `mac_dev_add(MAC_TYPE_EPON_AE)` + `port_activate` → `create_epon_rdpa_port`（4.1.45 `runner.c` 对应 `port_runner_epon_init`；4.19 在 `bcm_enet.ko` 的 `create_epon_rdpa_port`/`_handle_add_port_ae` 符号）→ `bdmf_new_and_set(rdpa_port_drv(), ...)`（WAN 口，`tm_cfg.egress_tm=us/0`）→ `aeport19 rate 25` 再 `rate 10`（强制 PS8/RDPA 10G 协商）。
8. `ip link set eth5 up`（4.19 脚本里 `eth5` 先在 down 状态 rename 成 `sfp0` 再 up）。
9. 验证：`ping 192.0.2.1`（对端 192.0.2.2）、`lifstat --raw`、`/proc/net/dev`；**AE 建出后禁止 rmmod**（`bcmepon`/`pmd`/`bcm_enet`）。

### 3.2 4.19 `bcmepon.ko` 导入符号（它依赖的 RDPA/BDMF 服务）

`modinfo`/`nm -u`（`bgw-cfe/work/ae19/`，4.1.45 rootfs 副本；4.19 具体构建在 `k419-183/`）：

- BDMF/RDPA 对象：`bdmf_new_and_set`, `bdmf_object_create/destroy`, `rdpa_gem_drv`/`rdpa_gem_get`, `rdpa_egress_tm_drv`, `rdpa_port_drv`/`rdpa_port_get`, `rdpa_tc_to_queue_drv` 等（`rdpa_gem`/`egress_tm`/`port` 的完整调用链见 §3.3）。
- CPU 数据面：`rdpa_cpu_packet_get`, `rdpa_cpu_send_sysb`, `rdpa_cpu_send_raw`, `rdp_cpu_ring_create_ring`, `rdp_cpu_ring_get_packet`, `rdp_cpu_dump_data_cb`, `rdp_cpu_rxq_stat_cb`, `rdpa_cpu_int_clear/enable/disable`, `rdpa_cpu_get`, `rdpa_wan_tx_bbh_flush_status_get`。
- PMD/SerDes：`pmd_dev_assign_pon_stack_callback`, `pmd_dev_poll_epon_alarm`, `wan_serdes_config`。
- 其它：`rdpa_is_epon_ae_mode`, `rdpa_wan_type_to_if` 等。

> 这说明 4.19 的 bcmepon 是「AeDriver + 完整 rdpa/bcm_enet/bdmf」体系；M8 没有这些闭源对象（`port/xrdp/xrdp_poc_stubs.c` 用 stub 顶替），因此**不能直接移植 bcmepon.ko**，只能移植其硬件配置语义。

### 3.3 `AeDriver.c`（4.1.45 参考源）调用序列与硬件效果

| 调用/阶段 | 代码 | 硬件/软件效果 | M8 对应物 |
|---|---|---|---|
| `EponDriverInit` | `EponDriverInit()`（`EponUser.c:585-620`）→ `PonCfgDbInitPon()`, `EponStackTimerInit()`, `rdpa_epon_declare_and_register_to_bdmf()`, `EponCreateWanPort()`, `EponFuncRegister()` | 初始化 EPON 配置库/定时器；向 BDMF 注册 `rdpa_epon` / WAN 口对象；`remap_ru_block_addrs(EPON_IDX, RU_EPON_BLOCKS)` 把 EPON 块地址（EPON_TOP/EPN/LIF/XIF…）remap | M8 已有块地址；无 BDMF 对象；不需要 timer/BDMF 注册 |
| `EponTopInit` | `EponMac.c:242-279` → `EponTopSetRate(up,dn)`, 中断全 1 清 | 写 `EPON_TOP.CONTROL`（up10g/dn10g/dn2g） | `sfp_ae.c` 已写 0x3 |
| `EponEpnInit` | `EponMac.c:2012-2128` | `EPON_TOP.RESET` 释放 EPN 复位；`EPN_CONTROL_0`（utxen/drxen/utxloopback/cfg*）, `EPN_MAX_FRAME_SIZE`, `EPN_CONTROL_1`, FEC/FEC IPG, L1/L2 复位与 grant disable；AE `drop_disc_gates`/`drop unmap link` 等 | **M8 缺**（需补 EPN init；注意 `EPON_TOP.RESET` 时序） |
| `LifInit` | `Lif.c:919-988` | `EPON_TOP.RESET` 释放 LIF 复位；`LIF_PON_CONTROL`（p2p/shortpre/laser/rxdatabitflip）、`LIF_PON_INTER_OP_CONTROL`（AE promiscuous）、`LIF_FEC_CONTROL`、`LIF_SEC_CONTROL`、`LIF_PON_CONTROL`（txreset/txen）、`LIF_INTERRUPT` 清 | **M8 缺**（或 `sfp_ae.c` 未包含这些；[待验证]） |
| `XifInit` | `Xif.c:1294-1380`、`XifInitXpcsRx:1003`、`XifInitXpcsTx:1239` | XIF/XPCS 配置（10G 时 `XifInit` 由 `PonMgrInit` 调用） | **M8 已完成**（`sfp_ae.c`；`bring-up OK`） |
| `AeMacInit` / `EponAeDriverInit` | `AeDriver.c:922-989` | `EponDriverInit(); EponTopInit(); AeMacInit(); ae_enable_link();` + fake GEM index 0 + `OntDirLaserTxModeSet(continuous)` + GPIO TxEn + `/proc/aemode/switch` + `mac_driver_set(&mac_drv_epon_ae)` | 激光/GPIO 已由 `sfp_ae.c` 做（GPIO59 TXEN、`WAN_TOP.MISC_3` LASER_OE）；M8 需补 fake flow 0 的硬件效果 |
| `ae_enable_link` | `AeDriver.c:137-157` | `XifCreateLink(0,0x5555)` → `LifCreateLink(0,0x5555)` → `PonMgrStartLinks(1<<0)` → `PonMgrSetBurstCap` → `PonMgrRxDisable(); PonMgrRxEnable();` → `LifLocked(); XifLocked(); EponInSync(0); EponRcvdGrants();` | M8 无 MPCP，`LifCreateLink`/`LifEnableLink`/`XifEnableLink` 的等效配置需补（LLID=0x5555、LifLlidEn、XifEnableLink），其余 grant/lock 状态机在 AE 中可省 **[待验证]** |
| `epon_ae_enable` | `AeDriver.c:160-199` | `LifEnableLink(0)`；可选 `PonMgrTxToRxLoopback`；`XifEnableLink(0)`；`EponUpstreamEnable(1<<0)`（`EPN.ENABLE_UPSTREAM` 自清轮询 50 次）；`epon_ae_us_tm_ensure()` | M8 需做 `EponUpstreamEnable` 的 EPN 位/自清（或直接 `ag_drv_epn_enable_upstream_set(0,1)` + 轮询 fb） |
| `epon_ae_us_tm_ensure` | `AeDriver.c:333-419` | 无 US TM 则 `rdpa_egress_tm_drv` 新建（US, level=queue, sched_sp），queue 0..7 `drop_alg=dt, threshold=128`，绑定 port `tm_cfg`（`rdpa_port.c` 写 RDD US TM/BBH queue 表并 enable） | M8 用 GPL 等价 API：`rdd_basic_scheduler_cfg(us,...)`+`rdd_basic_scheduler_queue_cfg(us,...)`+`rdd_tx_flow_enable(0,us,1)`；见 §4.2 |
| `epon_ae_us_speed_set` | `AeDriver.c:238-257` | `rdpa_port_get(wan_type_to_if(rdpa_wan_epon))` → `rdpa_port_speed_set(port, 1g/10g)` | M8 不需要 RDPA port 对象；如 GPL 路径调 `rdpa_wan_speed_get()` 则修正 stub 返回 10g |
| `epon_ae_us_enable_set` | `AeDriver.c:259-289` | `rdpa_port_tm_cfg_get`；`rdpa_egress_tm_enable_set(sched, enable)`；`udelay(1000)` | M8 可用 `rdd_tx_flow_enable(0, us, enable)` / TM enable 等价位 |
| `epon_ae_cfg_set` | `AeDriver.c:421-492` | 切速时停 link/US TM/shaper，改 PSP `WanRate`（0101/2525/1010），`wan_serdes_config(SERDES_WAN_TYPE_AE*)`，`kerSysScratchPadSet(RDPA_WAN_RATE_PSP_KEY)`, `PonCfgDbInitPon()`, `EponTopInit()`, `PonMgrInit()`, `OntDirInit()`, `ae_enable_link()`, `LifLaserTxModeSet(continuous)`, `epon_ae_us_enable_set(1)` | M8 的 `pon_mode=ae10/ae1` 分支 + `sfp_ae.c` 已覆盖链路；速率切换可后置 |
| `/proc/aemode/switch` | `AeDriver.c:800-920`（`proc_set_ae_mode`） | 写 "1"→1G、"25"→2.5G、其它→10G 调 `epon_ae_cfg_set` | M8 可省或换成 debugfs/sysfs |
| `LifLaserTxModeSet` | `Lif.c:694-723` | AE：`cflaseren=1, cftxlaseron=1`（连续激光） | `sfp_ae.c` 已通过 GPIO59/MISC_3 使能激光 **[待验证：LIF_PON_CONTROL 的 cflaseren/cftxlaseron 位是否也已置位]** |
| `EponSetMaxFrameSize` | `EponMac.c:1879-1900` | `ag_drv_epn_max_frame_size_set(max)`（10G 用 `EponMaxFrameSize10G`） | M8 需补（对齐 MTU 1518/9600+） |
| `EponUpstreamEnable` | `EponMac.c:923-978` | `ag_drv_epn_enable_upstream_set(link,1)` + 50 次轮询 `ag_drv_epn_enable_upstream_fb_get` | M8 需补 |
| `EponDataPortOp`/`EponBBHUpsHault*` | `EponMac.c:1391-1502` | EPN 统计/故障清理（非首包必需） | 可选 |

### 3.4 4.19 与 4.1.45 的关键差异（防止移植时照搬错）

| 项 | 4.19（真实参考） | 4.1.45（源码可读） | 证据 |
|---|---|---|---|
| `bcmepon.ko` | 4.19 编译（`/lib/modules/4.19.183/extra/`）；树内无源码 | 源码在 `kernel-4.1.45/bcmdrivers/...`；rootfs 副本 vermagic 4.1.45 | `ae10-test.sh`；modinfo |
| `epon_usr_init` 极性 | **`epon_usr_init=1` → AE**（脚本如此） | **`epon_usr_init=0` → `EponAeDriverInit()`**，`!=0` → `EponDriverInit()`（普通 EPON） | `ae10-test.sh`；`AeDriver.c:931`/4.1.45 日志 |
| `rdpa_mw` ioctl 0xBDD09 | 需要（发起 fiber 数据面初始化 + SerDes） | 4.1.45 由 `rdpa_mw`/`rdpa_init_system` 内部逻辑，不经过同一脚本 | 4.19 脚本；4.19 `bcm_enet` `create_epon_rdpa_port` |
| 端口创建 | `aeport19` ioctl 0x89fd `ETHSWPORTCREATE` → `net_port{port=EPON_AE(8), speed=1010(6), ifname=eth5}` → bcm_enet 自动 `rdpa_port`（`tm_cfg.egress_tm=us/0`） | `create_epon_rdpa_port` + `rdpa_port_drv` 等（`runner.c` `port_runner_epon_init` + `rdpa_port` setup） | 4.19 `aeport19.c`；4.1.45 `runner.c:1693-1731` |
| 链路判据 | `XPCSRX.RX_STATUS bit5 CWLOCK=1 && bit? CWLOSS=0`；`XPCS` 有 sticky `CWLOSS` 不可靠 | `XifLocked()`/`LifLocked()` + `EPON_TOP`/`XPCS` 状态 | `ae10-test.sh`；`Xif.c`/`Lif.c` |
| 1G AE | X520-2 不支持 2.5G；1G 可用 | `rdpa_is_epon_ae_mode && speed==1g` → QM `aggregation_disable=1` | `AeDriver.c`；`data_path_init.c:1830-1845` |
| 10G AE wantype | `MAC_TYPE_XEPON`（RdpaWanType=EPONMAC, WanRate 1010）**[待验证：4.19 实际枚举名]** | `rdpa_wan_xepon` + `rdpa_is_epon_ae_mode`；`qm_wantype_init(XEPON)` | `data_path_init.c:1777-1888`；`rdpa_gem_ex.c` |

---

## 4. M8 路线选项与最小实现方案

### 4.1 方案对比

| 方案 | 做法 | 优点 | 代价/风险 | 结论 |
|---|---|---|---|---|
| **A：M8 host-ring 上自建 AE10 数据面（PON 原生 BBH）** | 复用 M8 的 `xrdp_m3` host ring、RNR core1/2/3/4、QM/DS-US 表、netdev 框架；只新增 PON 初始化（`data_path_init_fiber(MAC_TYPE_XEPON)` 或等价）、AE RX flow 0/vport 0、US TX flow 0 + QM US queue + US TM、`m3sfp0` netdev；新增 `xrdp_m3_sfp_dp.c` | 与已验证 LAN 路径同构；代码量小（预计新增 400–800 行 + main/netdev 小改）；保留 6.18 主线纯净，不引入闭源 RDPA/bdmf | 需自己填 PON 初始化/US TM/flow 0 细节；`data_path_init_fiber` 与 GBE 初始化的顺序/副作用需验证；PON 块复位时序；`exc_en`/VIQ 路径未定；DMA0/SDMA0 与 LAN 冲突待查 | **推荐**（first cut 的首选） |
| **B：移植 4.19 `bcmepon`/`AeDriver` + 完整 `rdpa` 大栈** | 把 4.19/4.1.45 `rdpa.ko`（bdmf、rdpa_gem/egress_tm/port/cpu...）+ `bcmepon.ko` + `pmd` + `bcm_enet` 整套搬进 6.18，或与 M8 共存 | 与 4.19 行为 1:1，理论上链路/流量最快「可复制」 | 体量巨大（闭源 `.a`/对象、ABI/符号、BDMF 框架、proprietary 与 GPL 混合，4.19 源码树里 bcmepon 甚至无源）；与 M8 轻量 `xrdp_m3` 竞争同一套 XRDP/QM/RNR/FPM 与 CPU 接口；共存会抢 CPU ring/中断、破坏已通 LAN；维护困难 | **不推荐**；如需参考只把 4.19 `bcmepon` 当黑盒行为注解（单独笔记，不进 6.18 构建） |
| **C：最小 `m3sfp0` netdev，复用 M8 通用 TX/RX 逻辑但映射 PON BBH/queue** | 与 A 的差异只在表述：C 强调「只暴露一个最小 netdev（`m3sfp0`），实现最短路径」；一种变体（C2）完全照 crysister 6856：FPM→RNR core1 Q7 直写 BBH_TX（绕过 US TM/QM）或 raw RX 直读 | netdev 层最简单；C2 的 TX 绕开 US TM 初始化（若 US TM 卡住可作 fallback） | C1 实质 = A，不构成独立路线；C2 的 6856 直路依赖 6856 XRDP 私有寄存器/RNR core1 Q7 语义，6858 是否可用未知（[待验证]），且不利用 M8 已验证的 CPU_TX/US TM 基础设施，与 `m3lanN` 行为不一致 | **作为 A 的 netdev 形态采纳**（A′ = A + `m3sfp0`）；C2 仅列为 fallback |

### 4.2 推荐方案 A′ 的详细设计

#### 4.2.1 组成与新增文件

```
port/xrdp/xrdp_m3_sfp_dp.c/.h   （新，约 400-700 行；PON 数据面：RX 初始化、TX US 路径、PCIE/netdev 胶水）
port/xrdp/xrdp_m3_probe_main.c  （小改：params、stage3/status 顺序、调 sfp_dp_init、TX US 描述符入口、diag）
port/xrdp/xrdp_m3_netdev.c      （小改：vport 0/6 → sfp netdev；m3sfp0 register；nd_state/link）
port/xrdp/xrdp_poc_stubs.c      （改：rdpa_is_epon_ae_mode / rdpa_wan_speed_get 真实化）
port/xrdp/Makefile / objects.mk （把 xrdp_m3_sfp_dp.o 加入 xrdp_m3_probe）
（可选）port/support/sfp_ae.c   （仅在需要 EPON_TOP 复位/EPN-LIF 顺序融合时改；否则保持 link-only）
```

> `port/xrdp/Makefile` 已包含 `../rdpa-core/sdk-flags.mk` 并链接 `gen-src/objects.mk` 的 GPL 对象，`XRDP_BBH_PER_LAN_PORT` 已定义（`sdk-flags.mk:32`；`xrdp_Makefile` 过滤 `-DCONFIG_DHD_RUNNER`）。`nm port/xrdp/xrdp_m3_probe.ko` 可见 `data_path_init_fiber`（T 0x12248）、`bbh_tx_pon_init`（t 0xf2e4）、`qm_wantype_init`（t 0xf700）、`rdd_tm_epon_cfg`（T 0xbca8），说明 **PON 初始化代码已在当前 ko 中**，可直接调用 `data_path_init_fiber()`（非 static）。

#### 4.2.2 初始化顺序（first cut）

前提：`run_stage3()` 已跑通 LAN（`xrdp_m3_probe_main.c:10916-11108`），`ctx.wan_map_ok=1`（p198 日志确认 WAN 窗口已映射、`BBH_RX/TX_ADDRS[8]` 已 remap，`xrdp_m3_probe_main.c:1626-1628`），`sfp_ae_setup(pon_mode, pon_laser)` 返回 0。

建议在 `xrdp_m3_sfp_ae_maybe()`（`:11196-11207`，当前在 stage3 成功之后 `:11648` 调用）里，当 `rc==0` 且 `sfp_dp==1` 时调用新函数 `xrdp_m3_sfp_dp_init()`；在该函数内：

1. **PON 块时钟/复位/使能检查**：
   - `rdp_block_enable()`（`data_path_init.c:2294-2356`）只对 XLMAC/BBH 0..7 做 `xlif_*`/`bbh_rx_general_configuration_enable_set`，对 PON 不覆盖；但 `bbh_rx_pon_init` 自己会 `ag_drv_bbh_rx_general_configuration_enable_set(BBH_ID_PON,1,1)`。PON 的 `EPON/EPN/LIF/XIF` 块复位由 EPN/LIF init 内的 `EponTopClearReset` 处理（需与 `sfp_ae.c` 已写 `EPON_TOP.RESET=0x71` 协调，见 §2.2 风险）。
   - PON BBH 时钟门控：`xrdp_m3_apply_clock_gates`（`:10836-10840`）在 `wan_map_ok` 时已把 PON 纳入/排除，需确认 `n_bbh` 与 PON block clock enable 都正确 **[待验证]**。
   - PON DMA/SDMA：6858 PON 用 DMA0/SDMA0（`rdp_drv_dma.h:57-100`），`bbh_tx_pon_init` 里会写 PON 的 `dma_cfg/sdma_cfg`；需确认与 M8 LAN BBH 使用同一对 DMA 引擎时不会互相覆盖/停摆 **[待验证]**（风险表 §4.6）。
2. **PON 数据面初始化**：
   - 最省事：直接调 **`data_path_init_fiber(MAC_TYPE_XEPON)`**（10G；若 1G 则 `MAC_TYPE_EPON`），因为它已链接且内部顺序完整（`data_path_init.c:2357-2426`）：
     `rdd_mac_type_cfg(wantype)` → `bbh_rx_pon_init(wantype)` → `bbh_tx_pon_init(wantype)` → `dispatcher_reorder_wantype_init()` → `qm_wantype_init(wantype)` → `rdd_ghost_reporting_mac_type_init()`/`timer_set()` → XEPON: `rdd_ag_us_tm_bb_destination_table_set(BB_ID_TX_PON_ETH_PD)` + `rdd_ag_us_tm_bbh_tx_fifo_size_set(19)`（EPON: `rdd_tm_epon_cfg` + `BB_ID_TX_PON_ETH_STAT` + fifo 5）；EPON 1G 还有 `rdd_ghost_reporting_mapping_queue_to_wan_channel`。
   - **风险**：`data_path_init_fiber` 会重新 `qm_wantype_init`（改所有 US 队列和 QM rnr group 1/2）、`dispatcher_reorder_wantype_init`、并可能影响已跑着的 LAN DS 队列/RNR group 0；first cut 在 stage3 之后调用时 LAN 尚未开流量（实验机）风险可控，但需 `qm_wantype_init` 里 `drv_qm_get_us_epon_start()` 对 XEPON 不会失败（XEPON 走 else 分支，不查 EPON 队列，OK：`data_path_init.c:1820-1888`）。
   - 若不接受此副作用：把 `data_path_init_fiber` 中 PON 必需子集抄到 `xrdp_m3_sfp_dp.c`（`drv_bbh_rx_configuration_set`、`drv_bbh_tx_configuration_set`、`drv_dis_reor_*`、`drv_qm_queue_config/enable`、`rdd_ag_us_tm_*`），但工作量大；建议 first cut 先直接调，验证链路后再拆。
3. **PON EPN/LIF 初始化**（`data_path_init_fiber` 不包含！）：
   - 需要 M8 自己补：`EPN_CONTROL_0/1`、`EPN_MAX_FRAME_SIZE`、`EPN_DROP_DISC_GATES`（AE）`EponUpstreamEnable`（轮询 fb）、`LIF_PON_CONTROL`、`LIF_PON_INTER_OP_CONTROL`（promiscuous）、`LIF_FEC_CONTROL`、`LIF_SEC_CONTROL`、`LIF_INTERRUPT` 等（见 §2.2 表）；最稳妥是把这些放进 `sfp_ae.c` 的 `ae_sequence`（在 XIF/XPCS enable 之前），保持 link 与 MAC 配置一个序列，避免 link-up 后再 reset `EPON_TOP`。
   - `sfp_ae.c` 现有 AE 指标（`EPON_TOP.RESET=0x71`、`CONTROL=0x3`、`XPCSRX CWLOCK=1`）是按 4.19 `ae10-test.sh` 判据；若把 EPN/LIF init 融合进去，必须保证最终 `EPON_TOP.RESET/CONTROL` 值仍满足该判据（或更新判据）。
4. **stub 修正**（`port/xrdp/xrdp_poc_stubs.c`）：
   - `rdpa_is_epon_ae_mode()` → SFP AE 模式下返回 1（否则 `qm_wantype_init(XEPON)` 不进入 1G AE 分支/或 `rdpa` 逻辑错）；可用全局 `xrdp_sfp_ae_active` 变量，由 `sfp_dp_init` 置位。
   - `rdpa_wan_speed_get(rdpa_if if_)` → 对 WAN xepon 返回 `rdpa_speed_10g`（`ae10`）/`rdpa_speed_1g`（`ae1`）；当前固定 `rdpa_speed_1g` 会让 XEPON 走错 1G 分支（`qm_wantype_init` 的 `rdpa_is_epon_ae_mode && speed==1g`）。
   - `rdpa_port_vport_to_rdpa_if(vport)`：若 GPL 路径对 vport0/新 netdev 会调用，需要返回对应 `rdpa_if`（如 `rdpa_if_wan0`/`rdpa_if_xepon`? 按 4.1.45 vport enum）**[待验证] 是否被调用**。
5. **RX 配置（first cut 设 flow 0 + vport 0）**：
   - `rdd_rx_flow_cfg(0, FLOW_DEST_ETH_ID, 0, cntr_id)`：写 RX flow table[0]（`RDD_RX_FLOW_ENTRY`：flow_dest、vport、cntr_id；`rdd_common.c:128-150`）。注意**写哪张表**（core1 image1 @0x800 还是 core4 image4 @0x1000）取决于该 flow 由哪个 core 查（见 §1.2 的 [待验证]）；M8 现有 `xrdp_m3_init_tables`/`flow_maps`（`:2983,3025`）是写 core4 表（`xrdp_m3_probe_main.c:6105-6114` diag 读 core4 RX_FLOW_TABLE）。若 PON 走 core4 processing，用 M8 现有写表方式加 flow 0 即可；若走 core1 wan_direct，需写 core1 表（core1 RNR_MEM + 0x800）。
   - **vport 0 配置**：在 `xrdp_m3_init_flow_vport`（`:4287`）的 vports[]（`:3038`）里增加 vport 0 项：SA/DA lookup + `sa_lookup_miss_action=ACTION_TRAP`（与 LAN 模板一致；`rdd_vport_cfg` 字段见 `rdd_data_structures_auto.h:7496-7523,11770-11789`）。4.1.45 默认 `sal_enable=1,dal_enable=1,miss=host`（`rdpa_port.c:220-243`），4.19 AE 侧会关 SA/DAL 或走 trap（[待验证]）；M8 用「lookup+miss trap」与 LAN 同构、最稳。
   - **default flow/def_flow**：M8 现有 `def_flow` 机制（`def_flow=1` 时对 flow 写 default context action=host；`xrdp_m3_probe_main.c` 有 `xrdp_m3_diag_def_flow` 读 core4 0x1a90）——确认 PON 的 flow 0 是否要同时写 default context（4.1.45 用 `set_def_flow`→`rdd_rx_default_flow_cfg(0, ctx_idx, ctx)`，因为报文可能不带可识别 flow 而走 default flow）。**[待验证：M8 的 `def_flow` 对应哪个 flow；flow 0 是否要单独写 default context]**
   - **VIQ 路径选择**：先做只读/diag 验证 `exc_en` 语义（见 §4.5 E1）。若 `exc_en=1` 的 VIQ17→core1 wan_direct 在 M8 不工作（缺 wan_direct thread 配置/表），则把 PON `bbh_rx_cfg` 的 `excl_cfg.exc_en` 改为 0（**仅 PON 口**），使 PON RX 走 normal VIQ8 → RNR group0 → core4 processing，直接复用 LAN 的 flow/vport/ring0 代码。`dispatcher_reorder_init` 已把 VIQ8 放进 group0（`queues_mask` bits 0..8），group1 只有 VIQ17（`data_path_init.c:1622-1640`），所以改 `exc_en` 不需要动 dispatcher。
6. **netdev（`m3sfp0`）**：
   - 复用 `xrdp_m3_netdev.c`：新 `xrdp_m3_netdev_struct` 实例绑定同一个 RX ring0（推荐，按 vport 分流）或新 ring id（需 `rddp_cpu_ring_create_ring_ex` 新 ring 与 RDD CPU ring→vport 映射，工作量大）。
   - 扩展 `xrdp_m3_nd_port_from_vport()`（`netdev.c:205-209`）：目前 `vport 1..5 → lport 0..4`，加 `vport 0 → sfp 端口`（可定义 `XRD_ND_SFP_PORT=5` 或独立分支），在 `xrdp_m3_netdev_rx_one()` 处按 `info.vport` 选择目标 netdev（若共享 ring0）。
   - netdev name 建议 `m3sfp0`（与 `m3lanN` 一致，避免与 4.19 `sfp0`/`eth5` 混淆；如需兼容脚本可 module param `sfp_name` 默认 `m3sfp0`）。
   - MAC：使用 board MAC（`kerSysGetMacAddress`）或 `nd_mac` 参数；link state 用 `sfp_ae_setup` 结果或 `xrdp_m3_netdev` 现有 `nd_link_up`。
   - TX：netdev `start_xmit` 目前调 `xrdp_m3_tx_frame_port(priv->lport, ...)`（`netdev.c:341`）；SFP 调新 `xrdp_m3_tx_frame_sfp()`（US 路径，见下）。
7. **TX 配置（US flow 0 + US TM + QM US queue）**：
   - **US TX 描述符**：新增 `xrdp_m3_tx_frame_us(flow, frame, len)`（或复用 `xrdp_m3_tx_frame_port` 内部 helper，参数化 dir/flow/queue）。需要按 `RDD_CPU_TX_DESCRIPTOR` 格式写：`dir=US`、`wan_flow=0`、`queue`（US QM 队列或由 descriptor 里 tc/queue 决定）、`length`、FPM buffer index；CPU_TX 引擎（core2 image2 线程）会把描述符按 `us_hash_lookup[dir][channel=flow][queue_id]` 选第一级 Q，再进 US TM（4.1.45 `ae-tx-gate-analysis.md` 的链路）。
     - M8 现有 `xrdp_m3_tx_frame_port`（`:2113`）/`xrdp_m3_tx_port_setup_one`（`:2185`）是 DS（LAN）逻辑：`rdd_basic_scheduler_cfg(rdpa_dir_ds, ...)`、`rdd_tx_flow_enable(port+1, ds,1)`、`txp[port].qm_q`。**不要对 SFP 复用 DS port 编号**；单独加 US 分支。
   - **US TM/队列配置**（全部走 GPL API，`gen-src/rdd` 已链接）：
     - 选一个 US queue：`us_q = drv_qm_get_us_start()`（或从 `drv_qm_get_us_start()..drv_qm_get_us_end()` 里取第一个未被 M8 LAN 占用的；M8 LAN 用 DS 队列 160..164，US 段应空闲；实测读 `xrdp_m3_diag_qm_q` / `drv_qm_get_us_start/end` 值 **[待验证]**）。
     - `rdd_tc_to_queue_entry_set(0, rdpa_dir_us, tc, us_q)`（或直接 `rdd_qos_mapper` 分配；见 `rdd_qos_mapper.c:179-200`）——把 US flow 0 的 tc→队列映射建立。若 AE 无 TC 区分，只需 `tc=0 → us_q`。
     - `rdd_basic_scheduler_cfg(rdpa_dir_us, sched=0, {bbh_queue_index=8, ...})` + `rdd_basic_scheduler_queue_cfg(rdpa_dir_us, sched=0, {qm_queue_index=us_q, queue_scheduler_index=0, quantum_number=...})`（`rdd_basic_scheduler.c:45-180`；US 的 `bbh_queue_index` 直接进 BBH queue 表，就是 **8**）。
     - `rdd_tx_flow_enable(0, rdpa_dir_us, 1)`（默认 `rdd_init` 已 enable 0..8，但显式写一次更稳；`rdd_common.c:378-385`）。
     - `ag_drv_bbh_tx_wan_configurations_flow2port_set(BBH_TX_WAN_ID=8, data=0, gem_flow=0, 1)`（`rdpa_gem_ex.c:168-180` 的 US GEМ 副作用；AE gem_port=0/crc=0/encr=0）。同时 `ag_drv_bbh_tx_wan_configurations_epncfg_set?`/`ts` 等若 `bbh_tx_pon_init` 未覆盖，按 4.1.45 `_cfg_us_gem_flow_hw` 只此一条 + `rdd_tm_flow_cntr_cfg(0, cntr)`（可省/用 `rdd_tm_flow_cntr_cfg` 分配计数器）。
     - `bbh_tx_pon_init` 已配 `rnr_cfg[0]` 指向 US TM 的 WAN_THREAD(8)（XEPON），`queue_to_rnr`（`g_wan_queue_to_rnr`）把 US queue 绑到 US TM RNR group；`bbh_tx_pon_init` 还会 `ag_drv_bbh_tx_dma/sdma_epon_urgent_set` 等。
     - 若 US TM 初始化遇阻（Q/flow 表写错、H 表不命中），fallback：6856 式 raw TX（FPM→RNR core1 Q7 直写 BBH_TX_WAN，`bcM6856_xrdp_pon_xmit_raw`，`M8-sfp-recon.md:54`），但 6858 上是否可用 [待验证]，不建议 first cut 使用。
   - **TX 数据路径不需要 EPON 的 T-CONT/LLID 表**（XEPON 10G 用 US TM WAN_THREAD，不用 `IMAGE_3_US_TM_WAN_EPON_THREAD_NUMBER=9`），所以 10G first cut 无需 `rdd_tm_epon_cfg`/EPON 队列（`data_path_init.c:2367-2420` 的 `if (wantype == MAC_TYPE_EPON)` 分支跳过）。

#### 4.2.3 `xrdp_m3_probe_main.c` 需改动的函数/表清单

| 文件:函数/表 | 现有事实 | 需改动 | 风险/备注 |
|---|---|---|---|
| `xrdp_m3_probe_main.c:376-381` 模块参数 | `pon_mode`、`pon_laser` | 新增 `sfp_dp`(默认 0/1)、`sfp_vport`(0)、`sfp_rx_flow`(0)、`sfp_us_queue`(-1=auto)、`sfp_us_sched`(0)、`sfp_rx_path`(auto/normal/excl)、`sfp_name` | 默认关闭保证 p192 等价；出问题可 `pon_mode=off` 回退 |
| `xrdp_m3_probe_main.c:11196-11207` `xrdp_m3_sfp_ae_maybe()` | 只调 `sfp_ae_setup()` | `rc==0` 且 `sfp_dp` 时调 `xrdp_m3_sfp_dp_init()`（见 §4.2.2）；失败只 warn、回滚不改 LAN | 目前调用点 `:11648` 在 stage3 成功后（正确）；不要放 stage2 |
| `xrdp_m3_probe_main.c:10916-11108` `run_stage3()` | LAN 数据面初始化完才返回 | 可在 `sfp_dp_init` 里做（不改 run_stage3）或把 sfp_ae/sfp_dp 移到 stage3 尾部；注意 `xrdp_m3_enable_cpu_queues()` 等顺序 | `data_path_init_fiber` 需在 `remap_ru_blocks_m2()` 之后（已有） |
| `xrdp_m3_probe_main.c:1626-1628` remap | `BBH_RX/TX_ADDRS[8] += wb` | 无需改（已支持）；**确认 `wan_map_ok=1`**，否则 PON AG 访问会落物理地址导致 abort | p198 日志确认；`wan_map_ok=0` 时拒绝 sfp_dp |
| `xrdp_m3_probe_main.c:2983` `xrdp_m3_init_tables()` / `:3025` `flow_maps[]` / `:3038` `vports[]` | LAN 用 flow 256..319 / vport 1..5 | 增加 PON 的 RX flow 0（dest ETH, vport 0, cntr）与 vport 0（同 LAN trap 模板）；或 `xrdp_m3_sfp_dp.c` 里直接用 `rdd_rx_flow_cfg()`/`rdd_vport_cfg()` 写，避免动 LAN 数组 | **flow/vport 写表位置**：core4 表（走 processing）vs core1 表（走 wan_direct）见 §1.2 [待验证] |
| `xrdp_m3_probe_main.c:4287` `xrdp_m3_init_flow_vport()` | 仅 LAN vport 1..5 | 增加 vport 0 配置（或独立 `xrdp_m3_sfp_vport_cfg()`） | vport0 默认全 0（无 lookup/trap），不配则帧丢 |
| `xrdp_m3_probe_main.c:2113` `xrdp_m3_tx_frame_port()` / `:2185` `xrdp_m3_tx_port_setup_one()` / `:2253` `xrdp_m3_tx_setup()` | DS/LAN TX：`txp[port].qm_q=160+port`、`rdd_tx_flow_enable(port+1, ds,1)`、DS basic scheduler | 新增 `xrdp_m3_tx_frame_us()` + `xrdp_m3_tx_us_setup()`（US flow 0、US queue、US basic scheduler bbh_queue 8、`flow2port` flow 0）；不改 LAN txp[] | US 描述符字段需按 `RDD_CPU_TX_DESCRIPTOR_DTS`（6.18 头）逐位核对；CPU_TX 引擎为 core2 image2 |
| `xrdp_m3_probe_main.c:4450-4722` ring 创建（feed/recycle/r34/ring0） | ring0=DATA、3/4=CPU_LOW/HIGH、feed/recycle | 复用 ring0；若 SFP 独享 ring 需新 ring id + `rdp_cpu_ring_create_ring_ex` + RDD ring 表 | 共享 ring0 改动最小（netdev 按 vport 分流） |
| `xrdp_m3_netdev.c:205-209` `xrdp_m3_nd_port_from_vport()`、`:387-394` RX、`:561` `xrdp_m3_nd_ring_add()`（`M8-sfp-recon` 引用）、register | vport 1..5→lport 0..4；`nd_lport_mask` bit0..4 | 增加 vport 0→SFP netdev；`xrdp_m3_netdev_init` 里按 `sfp_dp` 创建 `m3sfp0`（独立 net_device，共享 ring0，rx 分发按 vport）；TX 走 `xrdp_m3_tx_frame_sfp` | 同 ring 两 netdev 的 NAPI/poll 需避免重复取包（先只让 SFP 占用/或统一分发）；`nd_lport_mask` 扩展 bit5 或单独参数 |
| `xrdp_poc_stubs.c:38-48` `rdpa_is_epon_ae_mode()` / `rdpa_wan_speed_get()` / `rdpa_port_vport_to_rdpa_if()` | 固定 0 / 1g / none | 改为随 sfp_ae 状态返回（见 §4.2.2-4）；`rdpa_port_vport_to_rdpa_if` 如需映射 vport0→`rdpa_if_wan0`/`xepon` | `rdpa_wan_speed_get` 固定 1g 会让 `qm_wantype_init(XEPON)` 走 1G AE 分支（aggregation_disable=1），10G 下错 |
| `xrdp_m3_probe_main.c:10836-10840` `xrdp_m3_apply_clock_gates` | `n_bbh = wan_map_ok ? addr_count : BBH_ID_PON` | 验证 PON block clock/clock-gate 是否被正确使能（不要漏开 PON BBH/DMA） | [待验证] |
| `xrdp_m3_probe_main.c:6039/7039` diag bbh rx/tx | 注释称 BBH 0..7 | 可扩展 diag 显示 id 8（`wan_map_ok` 时读 0x8017xxxx） | 仅诊断，非必须 |
| 新 `xrdp_m3_sfp_dp.c` | — | `xrdp_m3_sfp_dp_init()`、`xrdp_m3_sfp_bbh_rx_init()`（抄 `data_path_init.c:580-617`）、`xrdp_m3_sfp_tx_us_setup()`、`xrdp_m3_tx_frame_us()`、`xrdp_m3_sfp_vport_cfg()`、可选 `xrdp_m3_sfp_epn_lif_init()` | 优先复用 gen-src 的 `drv_*`/`rdd_*` API，不直接魔改 gen-src |

### 4.3 Q / flow / vport 编号建议

| 编号 | 建议值 | 理由/证据 | 备注 |
|---|---|---|---|
| BBH RX/TX id | 8 (`BBH_ID_PON`) | `BBH_TX_WAN_ID=BBH_ID_PON`（`rdp_drv_bbh_tx.h:51-52`） | 物理 0x80172000/0x80170000，已 remap |
| RX flow（BBH/AE 解析） | **0**（与 4.19 一致） | 4.1.45 `rdpa_gem_ex.c` fake GEM index 0 → flow 0；`RDD_NUM_OF_WAN_FLOWS=256` 段 0..255，M8 LAN 用 256+ | 若实测 AE 解析 flow 非 0，可用 `sfp_rx_flow` 参数 + `rdd_rx_flow_cfg()` 指定；[待验证 AE P2P 的 flow 号] |
| RX vport | **0**（`RDD_WAN0_VPORT`） | `rdd_runner_proj_defs.h:50`；4.1.45 `_cfg_ds_gem_flow_hw` 用 `RDD_WAN0_VPORT` | 与 M8 LAN vport1..5 不冲突；备选 vport 6（需确认无特殊语义） |
| RX host ring | 共享 **ring0**（`M3_DATA_RING=0`） | 已有 feed/recycle/NAPI；`xrdp_m3_netdev.c:387-394` | 按 vport 分流；不新建 ring 最省 |
| TX US flow | **0**（`WANBIT=0<<8 | 0`） | `PORT_OR_WAN_FLOW_TO_TX_FLOW(0, us)=0`（`rdd_common.h:55-57`）；`rdd_init` 默认 enable 0..8 | DS flow 0x100|port 不冲突 |
| TX US QM queue | 从 `drv_qm_get_us_start()..get_us_end()` 取第一个空闲（建议参数 `sfp_us_queue` 默认 -1→auto，日志打印结果） | `data_path_init.c:1777-1888`；M8 dpi `number_of_us_queues=128` | 不要复用 M8 LAN DS 160..164；[待验证运行起始值] |
| US basic scheduler index | 0（或未占用值） | `rdd_basic_scheduler_cfg(us, 0, {bbh_queue_index=8})`；`rdd_basic_scheduler_queue_cfg(us, 0, {qm_queue_index=us_q,...})` | 与 DS 的 scheduler 表分开（dir 参数区分） |
| US TM BBH queue index | **8** | `rdd_basic_scheduler.c:80-93` US 分支直接写 `bbh_queue_index` 进 `rdd_ag_us_tm_bbh_queue_descriptor_set()` | US TM BBH queue 表 40 项，合法 |
| BBH TX flow2port | flow 0 → data=0（gem_port 0, calc_crc 0, encrypt 0） | `rdpa_gem_ex.c:168-180` | AE 无 GEM，gem_port 0 即可 [待验证] |
| PON EPON 队列 | 10G XEPON **不需要**；1G/2.5G EPON 需 `drv_qm_get_us_epon_start/end()` 队列（`qm_wantype_init(MAC_TYPE_EPON)`） | `data_path_init.c:1777-1815` | X520-2 仅 1G/10G；first cut 做 10G，1G 留后 |
| PD FIFO 大小 | XEPON 19、EPON 5 | `rdp_platform.h:111,118,124`；`data_path_init.c:2406-2415` | `data_path_init_fiber(MAC_TYPE_XEPON)` 自动写 |
| netdev 名 | `m3sfp0` | 与 `m3lanN` 一致 | 可选参数允许 `sfp0` |

### 4.4 4.19 与 M8 的初始化顺序映射（一图）

```
4.19:
  rdpa_mw(ioctl 0xBDD09) → rdpa_init_system_fiber
     → system_data_path_init_fiber → data_path_init_fiber(MAC_TYPE_XEPON)
         ├─ bbh_rx_pon_init (BBH_RX[8], VIQ 8/17, macmode, pattern, enable)
         ├─ bbh_tx_pon_init (BBH_TX[8], flow2port? no: flow2port 由 gem; PD FIFO, rnr_cfg, dma/sdma)
         ├─ dispatcher_reorder_wantype_init
         ├─ qm_wantype_init(XEPON)
         └─ us_tm bb destination / bbh_tx_fifo_size(19)
     → wan_serdes_config(AE 10G)
  insmod pmd.ko (before)
  insmod bcmepon.ko epon_usr_init=1 → EponAeDriverInit
     ├─ EponTopInit / LifInit / EponEpnInit / XifInit
     ├─ ae_enable_link (Xif/Lif create+enable, RxEnable, LifLocked)
     ├─ epon_ae_us_tm_ensure + epon_ae_us_enable_set(1)
     ├─ fake rdpa_gem idx 0 → ds flow 0 / tx flow 0 / flow2port
     ├─ 激光连续 + GPIO TxEn
  aeport(0x89fd) → bcm_enet → rdpa_port (WAN, us tm) → netdev up

M8 对应（first cut）:
  stage3: data_path_init (GBE) → LAN up; 此时 wan_map_ok=1, BBH[8] remapped,
          dispatcher VIQ8/17+group0/1 已配置, data_path_init_fiber 已在 ko
  → sfp_ae_setup(ae10,laser=1)  [p198 已通；建议内部/之前补 EPN+LIF init]
  → xrdp_m3_sfp_dp_init():
        [可选] 直接 data_path_init_fiber(MAC_TYPE_XEPON)  （若担心副作用→抄 PON 子集）
        + EPN/LIF 数据面配置（若 sfp_ae.c 未做）与 EPN enable_upstream 轮询
        + RX: flow0→vport0, vport0 trap；按 exc_en 选 core4(processing)/core1(wan_direct) 表
        + TX: US flow0→tc_to_queue(us_q)→US basic sched(bbh=8)→BBH_TX flow2port(0)；
              US TX ring/描述符复用 CPU_TX(core2)
        + netdev m3sfp0 (vport0→sfp, 共享 ring0, link up)
```

### 4.5 First-cut 验证顺序（只读优先、分阶段、每步可回退）

| 步 | 动作 | 期望/判据 | 失败时 |
|---|---|---|---|
| **E0（只读静态/运行态）** | 板端读日志/符号/diag：`wan_map_ok`、`BBH_RX/TX_ADDRS[8]` 的 VA、`/proc/kallsyms` 有 `data_path_init_fiber`、`dispatcher` VIQ8/17 配置、`drv_qm_get_us_start/end` 值、当前 `exc_en`；`nm` 确认 `rdd_rx_flow_cfg`/`rdd_basic_scheduler_cfg` 都在 ko；读 core1 image1 是否在跑（`rnr core1` trace / `rnr1 image1` wake 标签） | 全部符合预期；确认 `sfp_ae` 后 XPCS CWLOCK 仍 1（不要 reset 掉） | 补映射/修正参数；不要开始 TX |
| **E1（RX 入口）** | 先只做 PON RX 入口：BBH_RX[8] 配置（`data_path_init_fiber` 或手写）+ EPN `drxen` + EPN enable + LIF/EPN 配置；`exc_en` 两态各试一次（读 dispatcher VIQ 计数、RNR core1 vs core4 活动、BBH RX `inpkt`/PM 计数）。对端发 ARP 广播或 IPv4/UDP。**不开 TX/不配 flow**，只看帧是否进入 BBH/dispatcher | BBH RX PON `inpkt` 增长；dispatcher VIQ8 或 17 计数增长；对应 RNR core 有活动 | 先查 `BBH_RX` mac_mode/pattern/`excl_en`、EPN `drxen`、`EPON_TOP`/LIF 复位；不要反复盲试 |
| **E2（RX flow/vport）** | 配置 RX flow 0（或 `sfp_rx_flow`）→dest ETH/vport 0；配置 vport0 trap；检查 ring0 是否收到 `rdp_cpu_ring_get_packet` 的帧、`info.vport/flow/reason` 是否符合（用 M8 现有 `xrdp_m3_live_dump`/diag） | ring0 出现帧，vport=0，flow=0（或设定值），reason 表明 trap/def_flow | 若帧停在 processing 未到 CPU：查 vport cfg / def_flow；若走 core1：查 core1 RX_FLOW_TABLE[0] @0x800 是否写入 |
| **E3（netdev）** | 建 `m3sfp0`、`ip link set m3sfp0 up`，确认 `/proc/net/dev` rx_packets 增长（对端持续发 ARP/UDP） | `m3sfp0` RX 计数增长，`ip -s link` 无 drop | 查 vport→netdev 分流/NAPI shared ring |
| **E4（TX 准备）** | 配置 US flow0/US queue/US basic sched(bbh=8)/flow2port(0)；先不发帧，读回表值（`xrdp_m3_diag_qm_q`、US TM/BBH queue 表、BBH_TX flow2port、TX flow 0 valid）；用 M8 debugfs 注入一帧（若已有 tx_test 机制） | 表值符合；BBH_TX PON 无 `invalid_queue`/drop 计数增长；CPU_TX(core2) 取走描述符 | US queue 分配冲突→换队列；US TM 不命中→检查 `rdd_tc_to_queue_entry_set`/QoS 表 |
| **E5（TX 首帧）** | 从板子发 ARP request（或 `m3sfp0` 上 `ping` 到对端 192.0.2.1，先配静态 IP 192.0.2.2/24）；X520 抓包 | X520 看到源 MAC=板子 MAC 的 ARP/ICMP，X520 回 ARP reply；`m3sfp0` TX 计数增长；对端 `if27` 收包计数增长 | 对端无包：查 BBH_TX flow2port/PD FIFO/ENP utxen/LIF bit；有包但不回：查 RX |
| **E6（双向）** | `ping -c5 192.0.2.1` 10/10；ARP 表正常；`iperf3`（可选，先收发包稳定） | 双向 100% ping，无 ring 卡死；跑 10 分钟稳定（`recycle` 正常） | 记录失败状态后回退到 E4 或保留日志 |
| **E7（回归）** | 确认 LAN `m3lan0/1/4` 仍通、`pon_mode=off` 时 p192 行为不变、无新 kernel warn/panic | LAN 回归通过；`pon_mode=off` 零写 | 冲突项见 §4.6 |

> 验证顺序原则：**先 RX（E1–E3）再 TX（E4–E5）**，因为 RX 只涉及 PON入口/flow/vport/host ring，不依赖 US TM/QM/flow2port 这些最易错的表；且 RX 成功可以用 `ip -s link`/`/proc/net/dev` 证明帧到 CPU，而无需先有 TX 响应。若流量必须双向（ping 需要回包），先抓包看 X520 收到板子 ARP/ICMP 发端包即可判定 TX 成功，再回看 RX 是否收到 reply。

### 4.6 风险与冲突点

| 风险 | 影响 | 缓解/验证 |
|---|---|---|
| **PON 块时钟/复位**：`rdp_block_enable` 不覆盖 PON（`data_path_init.c:2325-2331`）；`EponTopClearReset` 会写 `EPON_TOP.RESET` 可能与 `sfp_ae.c` 交互打断 XPCS/XIF | 链路丢/时钟不开/寄存器访问 abort | E0 读状态；把 EPN/LIF init 放在 `sfp_ae.c` 的 XIF/XPCS enable 之前；或确认 `EPON_TOP.RESET` 写后 `sfp_ae` 的判据仍满足；`wan_map_ok=0` 时禁止 PON AG 访问 |
| **`exc_en` 语义 / VIQ 8 vs 17** | RX 帧进错 RNR core（core4 vs core1），M8 没配对应表/线程→全丢 | E1 用 dispatcher VIQ 计数 & RNR core 活动区分；优先让 PON 走已在 M8 验证的 core4（`exc_en=0`）；若必须走 core1 需写 core1 RX_FLOW_TABLE @0x800 并确认 image1 thread0 |
| **4.19 vport0 的 CPU trap 机制** | vport0 未配→帧被丢或转发错；或配了 SA/DAL 但 UMAC 表为空→miss | 用 M8 LAN 的 vport cfg 模板（SA/DAL lookup + miss trap）；若 `rdd_vport_cfg` 对 vport0 有特殊限制（如 WAN0 保留）则改用 vport 6 [待验证] |
| **RX flow 0 的写表 core** | 写到 core4 表但实际查 core1（或反之）→ 查不到 flow→丢 | 按 E1 确定 core；`rdd_rx_flow_cfg` 的 `RDD_RX_FLOW_TABLE_ADDRESS_ARR` 只有 core1(0x800)/core4..(0x1000) 有效（`rdd_data_structures_auto.c:920-939`），需确认调用上下文默认 core；M8 现有 `flow_maps` 写 core4（`:3025`/diag `:6105-6114`） |
| **US TM / TX flow 绑定** | TX 走 CPU_TX 后找不到 Q/BBH queue→`invalid_queue`/卡住 | E4 先读回表值；用 `rdd_basic_scheduler_cfg(us,0,{bbh_queue_index=8})` + `rdd_basic_scheduler_queue_cfg(us,0,{us_q})` + `rdd_tc_to_queue_entry_set(0,us,tc,us_q)`；检查 `us_hash_lookup` 支持的 dir/flow/queue 组合 |
| **US flow 0 默认表项/计数器** | flow0 valid 默认开（`rdd_init.c:1048-1055`），但 QoS/TM 表可能为空；`rdd_tm_flow_cntr_cfg` 需先 init（`rdd_common.c:345-360` first_time 初始化两组） | 显式调用 `rdd_tm_flow_cntr_cfg(0, cntr)`（或让 first_time 路径触发）；读回 TX flow 表/QoS 表指针 |
| **DMA0/SDMA0 与 LAN 共用** | 6858 PON 用 DMA0/SDMA0（`rdp_drv_dma.h:57-100`）；M8 LAN 也用同一对；`bbh_tx_pon_init` 会配 PON 的 dma_cfg/sdma_cfg | 检查 `drv_bbh_tx_configuration_set` 是否只写 PON 通道寄存器；E5 后回归 LAN；若冲突考虑 6856 式 PON 独立 DMA1/SDMA1（[待验证 6858 是否支持]） |
| **`xrdp_poc_stubs.c` 固定返回值** | `rdpa_is_epon_ae_mode()=0`、`rdpa_wan_speed_get()=1g` 会让 `qm_wantype_init(XEPON)` 的 1G AE 分支/时序走错；`rdpa_port_vport_to_rdpa_if()=none` 可能让 GPL 路径丢掉 vport0 | 改为运行时变量（由 `sfp_dp_init` 设置）；检查所有调用点（`grep`） |
| **调用 `data_path_init_fiber` 的副作用** | 重新 `qm_wantype_init`/`dispatcher_reorder_wantype_init`，可能重配 US 队列/QM rnr group、影响 LAN | 在无流量时调用；日志比对 LAN 配置；若 LAN 回归异常则改为抄 PON 子集 |
| **网络栈 L2/多播/广播** | AE 是 p2p，但上层仍按以太网：广播/多播/ARP 过滤、MAC 过滤、MTU（10G `EponMaxFrameSize10G`） | 使用 vport trap 到 CPU（与 LAN 相同绕过硬件 MAC 过滤）；M8 的 `xrdp_m3` 已有 ARP/ICMP reply 与 SA/DA 学习缺失（ARP 回包走软件）逻辑；MTU 与 EPN max frame 对齐 |
| **netdev 共享 ring0 的 NAPI/分发** | 两个 netdev 抢同一个 ring0 取包→重复/漏 | 设计成「单 ring 取包函数按 vport 分发到对应 netdev」，不要两个 NAPI 各自 `rdp_cpu_ring_get_packet`；或先做 SFP 独占 ring0，LAN 用备用 ring（改动大，不推荐 first cut） |
| **SFP AE 建出后卸载/回退** | 4.19 经验：AE 建出后不能 rmmod；`EPON_TOP`/SerDes 状态与 `pmd` 强关联 | M8 内核模块 `xrdp_m3_probe` 可卸载前需停 SFP TX/laser（`sfp_ae` rollback/GPIO/激光关）[待验证]；实验流程用断电/换镜像回退，不在板上写 flash |
| **4.19 的 `bcmepon` 是闭源二进制** | 不可直接复用，只能参考行为；4.1.45 源码与 4.19 二进制可能有版本差异 | 以 4.19 `ae10-test.sh`+寄存器判据为准；4.1.45 源码只作语义解释 |
| **X520-2 能力限制** | 不支持 2.5G；`ae1` (1G) 与 `ae10` (10G) 两种模式；速率切换要重做 EponTop/Lif/SerDes | first cut 只做 ae10；ae1 后续按 `AeDriver.c:421-492` 序列 |

### 4.7 待验证（[待验证]）清单

1. `BBH_RX` 的 `exc_en` 真正语义：PON 数据是走 VIQ17(exclusive) 还是 VIQ8(normal)，或 `exc_en` 只对控制/pattern 帧？→ E1 用 dispatcher VIQ 计数与 RNR core1/core4 活动判定。
2. 4.19 AE 在 vport0 上触发 CPU trap 的具体机制：vport cfg（`sal_enable/dal_enable/miss_action`）还是 `rdd_rx_default_flow_cfg(0, ctx_idx, ...)` 的 classifier context？M8 需要写哪些表？→ 看 4.19/4.1.45 `rdpa_port.c` 中 `port_attr_sa_da_lookup_cfg`/`port_create` 对 WAN AE 的 vport cfg 写入（[待验证] 源码路径）。
3. AE 模式下 EPN/BBH_RX 交给处理器的 **flow index 是否恒为 0**（还是 LLID/GEM 派生其他值）？→ E2 读 ring 描述符/`info.flow`。
4. M8 的 `xrdp_m3_init_tables`/`flow_maps`（`xrdp_m3_probe_main.c:2983-3060`）是否已占用 flow 0 / 是否给 flow 0 写了 default context（def_flow）？→ 读代码/运行态 diag。
5. `rddp_cpu_ring_get_packet` 的 RX 描述符 `flow/vport/reason` 字段在 PON 帧上的取值；`xrdp_m3_netdev_rx_one` 如何决定 netdev（当前按 ring→lport？）→ 读 `xrdp_m3_netdev.c:205-260,387-430`。
6. `drv_qm_get_us_start()/end()`、`drv_qm_get_us_epon_start()/end()` 在 M8 运行时的实际数值与 US 队列空闲情况。
7. M8 `xrdp_m3` 里 `CONFIG_DHD_RUNNER` 未定义，`data_path_init_fiber(XEPON)` 中 `set_fpm_budget(FPM_RES_XEPON,1)` 被编译掉——是否影响 10G FPM 池 budget？（[待验证] 是否需要手动 FPM pool 配置）
8. `bbh_tx_pon_init` 里 `dma_cfg/sdma_cfg` 的 DMA 引擎号与 M8 LAN BBH 是否冲突；6858 PON 是否固定 DMA0/SDMA0。
9. `sfp_ae.c` 对 `EPON_TOP/CONTROL/XIF/XPCS` 做了哪些位，是否已包含 `LIF_PON_CONTROL`（cflaseren/cftxlaseron/p2p）与 `EPN` 配置；若 EPON/LIF/EPN 尚未初始化，补在 `sfp_ae.c` 哪个阶段不会打断 link。
10. M8 `xrdp_poc_stubs.c` 的 `rdpa_is_epon_ae_mode`/`rdpa_wan_speed_get`/`rdpa_port_vport_to_rdpa_if` 所有调用点及其对 10G 路径的影响。
11. `rdd_rx_flow_cfg()` 写表的核心上下文（core1 vs core4）与 `rdd_rx_default_flow_cfg` 的 core4 表关系。
12. 1G AE（`ae1`）在 6858 上用 `MAC_TYPE_EPON` 还是 `MAC_TYPE_XEPON` + `rdpa_speed_1g`（4.1.45 `qm_wantype_init` 的 XEPON+1g 分支提示后者）。

---

## 5. 证据索引

### 5.1 M8 6.18 侧（只读事实）

| 主题 | 文件:行 | 内容 |
|---|---|---|
| BBH[8] remap | `port/xrdp/xrdp_m3_probe_main.c:1583-1638` | `BBH_RX/TX_ADDRS[8] += wb`（`wan_map_ok`）；log「WANBBH is not mapped」 |
| WAN 窗口 virt | `port/xrdp/xrdp_m3_probe_main.c:1284-1286,1486-1496` | `ctx.wan_virt = bcm_io_block_address[WANBBH_IDX]`；`wan_map_ok` |
| clock gates PON | `port/xrdp/xrdp_m3_probe_main.c:10836-10840` | `n_bbh = wan_map_ok ? addr_count : BBH_ID_PON` |
| SFP AE 挂接 | `port/xrdp/xrdp_m3_probe_main.c:376-381,11196-11207,11648` | `pon_mode/pon_laser`；`sfp_ae_setup()`；stage3 成功后调用 |
| stage3 主流程 | `port/xrdp/xrdp_m3_probe_main.c:10916-11108` | `remap_ru_blocks_m2`→`data_path_init`→`tx_setup`→netdev |
| 表/flow/vport | `port/xrdp/xrdp_m3_probe_main.c:2983,3025,3038,4287` | `xrdp_m3_init_tables`、`xrdp_m3_flow_maps[]`、`xrdp_m3_vports[]`、`xrdp_m3_init_flow_vport` |
| TX 路径 | `port/xrdp/xrdp_m3_probe_main.c:2113,2185,2253` | `xrdp_m3_tx_frame_port`、`xrdp_m3_tx_port_setup_one`、`xrdp_m3_tx_setup` |
| ring 创建 | `port/xrdp/xrdp_m3_probe_main.c:4450-4722` | feed/recycle/ring0/ring34 等 |
| def_flow diag | `port/xrdp/xrdp_m3_probe_main.c:6105-6114` | core4 RX_FLOW_TABLE[flow] raw/vport/dest/exc/cntr |
| netdev | `port/xrdp/xrdp_m3_netdev.c:205-209,341,387-394` | vport1..5→lport0..4；TX `xrdp_m3_tx_frame_port`；RX `rdp_cpu_ring_get_packet` |
| stubs | `port/xrdp/xrdp_poc_stubs.c:38-48` | `rdpa_wan_speed_get()=1g`、`rdpa_is_epon_ae_mode()=0`、`rdpa_port_vport_to_rdpa_if()=none` |
| 构建 flags | `port/rdpa-core/sdk-flags.mk:32`（`-DXRDP_BBH_PER_LAN_PORT`）；`port/xrdp/Makefile`（`XRDP_GPL_OBJS` 等） | `BBH_TX_WAN_ID=BBH_ID_PON`；`-DCONFIG_DHD_RUNNER` 被过滤 |
| ko 符号 | `nm port/xrdp/xrdp_m3_probe.ko`（2026-12-31 01:56 构建） | `data_path_init_fiber` T 0x12248、`bbh_tx_pon_init` t 0xf2e4、`qm_wantype_init` t 0xf700、`rdd_tm_epon_cfg` T 0xbca8 |
| 现有 recon | `docs/plans/M8-sfp-recon.md` | 块地址表、6856/crysister 蓝本、E0–E6 计划、已知问题 |

### 5.2 6.18 gen-src（`port/xrdp/gen-src/`）

| 主题 | 文件:行 | 内容 |
|---|---|---|
| PON BBH RX init | `rdp_subsystem/data_path_init.c:580-617` | `bbh_rx_pon_init`：VIQ8/17、exc_en、mac_mode、pattern、pkt_size、enable |
| PON BBH TX init | `rdp_subsystem/data_path_init.c:834-967` | `bbh_tx_pon_init`：PD FIFO、rnr_cfg、dma/sdma urgent、flow/queue |
| GBE BBH RX init | `rdp_subsystem/data_path_init.c:530-579`（`bbh_rx_cfg`）/`:618-...`（`bbh_rx_init`） | `normal_viq=bbh_id`, `excl_viq=BBH_ID_NUM+bbh_id` |
| 通用 BBH TX init | `rdp_subsystem/data_path_init.c:986-1114` | `bbh_tx_init`、`get_ds_tm_rnr_id`、LAN 循环 `0..BBH_ID_LAST_XLMAC` |
| dispatcher PON | `rdp_subsystem/data_path_init.c:1367-1455` | PON normal VIQ=8、excl=17、`BB_ID_RX_PON_ETH`；EPON_TM VIQ18 |
| RNR group0/1 | `rdp_subsystem/data_path_init.c:1576-1640` | group1=wan_direct(core1, image1 thread0)；group0 mask bits 0..8，group1 bit17 |
| QM wantype | `rdp_subsystem/data_path_init.c:1777-1888` | EPON vs XEPON/GPON 队列配置；1G AE `aggregation_disable`；EPON 专用队列；rnr group1/2 |
| block enable | `rdp_subsystem/data_path_init.c:2294-2356` | `rdp_block_enable`：xLIF/BBH 只到 `BBH_ID_LAST_XLMAC`/`<BBH_ID_PON`；dispatcher/qm/ubus/tcam/rnr |
| fiber init | `rdp_subsystem/data_path_init.c:2357-2426` | `data_path_init_fiber(wantype)` 完整链（可调用） |
| GBE data_path_init | `rdp_subsystem/data_path_init.c:2454-2577` | `qm_wantype_init(EMAC)`、`dispatcher_reorder_init`、`rdp_block_enable` 等 |
| BBH RX drv | `rdp_subsystem/rdp_drv_bbh_rx.h:24-98`；`rdp_drv_bbh_rx.c:116-141` | `bbh_rx_config` 字段与 `drv_bbh_rx_configuration_set` 写寄存器 |
| BBH TX drv | `rdp_subsystem/rdp_drv_bbh_tx.h:47-52`；`rdp_drv_bbh_tx.c` | `BBH_TX_WAN_ID` 条件定义；wan 队列/flow2port/rnr_cfg |
| PD FIFO 常量 | `rdp_subsystem/rdp_platform.h:111,118,124` | GPON=5、XEPON=19、EPON=5 |
| 核心→image | `rdd/rdd_map_auto.c:38-43`；`rdd/rdd_map_auto.h:40-55` | core0..3→image0..3；core4..15→image4 |
| image 表地址 | `rdd/rdd_runner_defs_auto.h:235,954-958` | IMAGE_1_RX_FLOW_TABLE 0x800；IMAGE_4_RX_FLOW_TABLE 0x1000（320 项） |
| RX flow 表地址数组 | `rdd/rdd_data_structures_auto.c:920-939` | core1=0x800；core4..15=0x1000；其余 INVALID |
| RX flow 写入 | `rdd/rdd_common.c:128-150`；`rdd/rdd_common.h:135` | `__rdd_rx_flow_cfg` / `rdd_rx_flow_cfg`（320 项初值 ETH/VPORT_LAST/invalid cntr） |
| TX flow / WANBIT | `rdd/rdd_common.h:34-39,55-57`；`rdd/rdd_common.c:378-385` | `WANBIT=0,LANBIT=1`；`PORT_OR_WAN_FLOW_TO_TX_FLOW`；`rdd_tx_flow_enable` |
| 默认 enable flows | `rdd/rdd_init.c:1048-1055` | `for i=0..8: rdd_tx_flow_enable(i, ds/us, 1)` |
| US TM 线程/表 | `rdd/rdd_init.c:798-843,811` | OVL_BUDGET/WAN_THREAD/UPDATE_FIFO/EPON_UPDATE_FIFO 线程；BBH queue 表 40 项 |
| US TM BBH queue | `rdd/rdd_ag_us_tm.c:63-84`；`rdd/rdd_data_structures_auto.h:5606-5619` | `rdd_ag_us_tm_bbh_queue_descriptor_set`（scheduler_index/type） |
| basic scheduler | `rdd/rdd_basic_scheduler.c:45-110,130-180` | US `bbh_queue_index` 直写；queue→first Q 映射 |
| QoS / tc_to_queue | `rdd/rdd_qos_mapper.c:99-135,179-200` | `rdd_tc_to_queue_entry_set`（US flow 表项 QoS 表指针） |
| TX flow 表地址 | `rdd/rdd_data_structures_auto.c:2284-2303` | `RDD_TX_FLOW_TABLE_ADDRESS_ARR` |
| QM 队列范围 API | `rdp_subsystem/rdp_drv_qm.c:110-160` | `drv_qm_get_us_epon_start/us_start/ds_start` 等 |
| vport 定义 | `rdd/rdd_runner_proj_defs.h:50` | `RDD_WAN0_VPORT = RDD_VPORT_ID_0` |
| vport cfg 字段 | `rdd/rdd_data_structures_auto.h:7496-7523,11770-11789` | `sa_lookup_en/da_lookup_en/*_miss_action` |
| DMA/PON | `rdp_subsystem/rdp_drv_dma.h:57-100`（经 `M8-sfp-recon.md` 引用） | 6858 PON 用 DMA0/SDMA0 |

### 5.3 4.19 / 4.1.x 参考侧

| 主题 | 文件:行 | 内容 |
|---|---|---|
| 4.19 AE 脚本 | `bgw320-4.19.183-kernel-5a1b77c36/rootfs/files/usr/lib/bgw/ae-tools/ae10-test.sh` | 判据寄存器（0x8014404c MISC_3=0xA4；0x80140004 RESET=0x71；0x80140010 CONTROL=0x3；0x80143048 RX_STATUS bit5）；序列（pmd→rdpa_mw 0xBDD09→bcmepon epon_usr_init=1→aeport→sfp0→ping） |
| 4.19 工具源码 | `bgw-cfe/work/ae19/aeport19.c`（经 recon 引用） | ioctl 0x89fd、`net_port` port=EPON_AE(8), speed=1010(6), ifname=eth5 |
| 4.19 二进制符号 | `bgw-cfe/work/ae19/bcmepon.ko` modinfo/`nm -u`（经 recon 引用） | 依赖 `rdpa_gem_drv/get`、`rdpa_egress_tm_drv`、`rdpa_port_drv/get`、`rdpa_cpu_send_sysb`、`rdp_cpu_ring_*`、`pmd_dev_*`、`wan_serdes_config` 等 |
| 4.1.45 AE 驱动 | `kernel-4.1.45/bcmdrivers/broadcom/char/epon/impl2/AeDriver.c:137-989` | `ae_enable_link`、`epon_ae_enable`、`epon_ae_us_tm_ensure`、`epon_ae_cfg_set`、`EponAeDriverInit`、fake `rdpa_gem` |
| 4.1.45 EPN/LIF/XIF | `kernel-4.1.45/bcmdrivers/broadcom/char/epon/impl2/EponMac.c:159-2128`、`Lif.c:576-988`、`Xif.c:769-1380` | EPON_TOP/LIF/EPN 寄存器字段与初始化 |
| 4.1.45 PON 管理 | `kernel-4.1.45/bcmdrivers/broadcom/char/epon/impl2/PonManager.c:1990-2060`；`shared/EponUser.c:585-620` | `PonMgrInit`（LifInit/XifInit/EponSetMac/MPCP timer 条件）、`EponDriverInit` |
| 4.1.45 GEM 流 | `vendor/broadcom-sdk/rdp/drivers/rdpa/xrdp/rdpa_gem_ex.c:60-195`（同源 SDK 参考树） | `set_def_flow`→`rdd_rx_default_flow_cfg`；DS `bbh_rx_min/max_pkt_sel_flows_0_15` + `rdd_rx_flow_cfg(gem_flow, dest, RDD_WAN0_VPORT, cntr)`；US `bbh_tx_wan_configurations_flow2port_set` + `rdd_tm_flow_cntr_cfg` + `rdd_tx_flow_enable(gem_flow, us, 1)` |
| 4.1.45 端口 AE | `vendor/broadcom-sdk/rdp/drivers/rdpa/xrdp/rdpa_port_ex.c:502-515`；`rdpa_port.c:220-243` | `port_flow_add`：AE 调 `rdd_tx_flow_enable(0, us, 1)`；port 默认 `sal_enable=1,dal_enable=1,miss_action=host,ae_enable=0` |
| 4.1.45 TM | `vendor/broadcom-sdk/rdp/drivers/rdpa/rdpa_egress_tm.c:1185-1195` | US EPON/AE `global_shaper_cb`（`OntDirGlobalShaperSet`）路径 |
| 4.1.45 enet runner | `kernel-4.1.45/bcmdrivers/opensource/net/enet/impl7/runner.c:1693-1731` | `port_runner_epon_init`（`rdpa_wan_type_to_if(rdpa_wan_epon)`） |
| 已知 4.1.45 TX 失败分析 | `docs/plans/ae-tx-gate-analysis.md`（经 recon 引用） | US TM/TX flow 门控 G1–G5 与 CPU_TX 路径 |
| 4.19 其它证据 | `docs/plans/ae-forwarding-prereq.md`、`M8-sfp-recon.md`（经前述） | EponAeDriverInit 分解、S19bgw-ae 日志、psptool/lifstat、NOP patch 位置 |

---

## 6. 建议的下一步（给 lead / 后续实现者）

1. **确认后即可开工 first cut**：实现 `xrdp_m3_sfp_dp.c`（PON init + RX flow0/vport0 + US TX + `m3sfp0`），按 §4.5 E0→E6 顺序上板验证；每步只读 diag 日志先于改动。
2. **先做 E0/E1 两项只读实验**（不改代码）：(a) 读 `wan_map_ok`、`BBH_RX/TX_ADDRS[8]` VA、`xrdp_m3_diag_*` 里 VIQ/dispatcher 当前值与 `drv_qm_get_us_start/end`；(b) 量 `exc_en` 语义。这两项决定 RX 走 core4 还是 core1，避免在错误路径上花时间。
3. **保持 LAN 回归**：SFP 数据面默认关闭（`pon_mode=off` 零写、`sfp_dp=0`），所有 PON 初始化在 gate 后进行；`data_path_init_fiber` 的副作用在实验机验证后决定是否拆分子集。
4. **需要修改但不在本次范围**：`port/support/sfp_ae.c` 与 EPN/LIF 初始化的融合（若 E0 发现 `sfp_ae.c` 未初始化 EPN/LIF）、`xrdp_poc_stubs.c` 的真实化、`xrdp_m3_netdev.c` 的 vport0→m3sfp0 分流。以上均需另开任务并小步提交。
