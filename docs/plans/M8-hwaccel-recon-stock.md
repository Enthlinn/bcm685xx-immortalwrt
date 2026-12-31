# M8 硬件加速调研：stock Broadcom RDD/runner 硬件转发能力（BCM6858/BCM96858）

- 日期：2026-12-31
- 任务：`tree-0e595e7135bff284` / `hw-recon`（只读静态调研；不上板、不改代码、不构建）
- 范围：stock Broadcom RDD/runner（`CFE-0034-source/`、`vendor/broadcom-sdk/`、`kernel-4.1.45/`、`port/rdpa-core/`、`port/xrdp/gen-src/`）的**硬件转发能力**，对照 M8 自研驱动 `port/xrdp/`（p201 基线）与既有 DP3/DP3b 结论
- 唯一产物：本文件
- 标记约定：**[已证]** = 有源码/文档 file:line 直接证据；**[推断]** = 由已证代码/寄存器语义推导但无独立实测；**[待验证]** = 需上板或需闭源实现/反汇编确认

> 与其它调研的分工：`docs/plans/M8-hwaccel-openwrt.md` 讲 OpenWrt/内核接入面（fw4、TC、switchdev 等）；`docs/plans/M8-hwaccel-recon-crysister.md` 讲 crysister 6856/RNR-offload 参考；本文只回答 **stock 6858 RDD/runner 自身能做什么、表怎么写、哪些由 stock 启动时写好、哪些必须 host 写、M8 还缺什么**。

---

## 1. 结论摘要

1. **stock 6858 微码就是 M8 现在使用的 5 个镜像，逐字节相同**。映射：core0→`fw_0`、core1→`fw_1`、core2→`fw_2`、core3→`fw_3`、core4..15→`fw_4`（[已证] `port/xrdp/gen-src/rdp_subsystem/fw_binary_auto.c:43-49`；stock CFE 6858 同文件 `CFE-0034-source/sdkroot/rdp/projects/PON_6858/firmware_bin/fw_binary_auto.c:43-49`，且 `runner_fw_0..4.c` 与 `port/xrdp/gen-src/rdp_subsystem/runner_fw_0..4.c` `cmp` 完全一致）。
2. **角色分工**：`fw_0`/`fw_3` = DS/US TM（调度/整形/flush/flush/预算分配，`rdd_runner_0_labels.h`、`rdd_runner_3_labels.h`）；`fw_1` = CPU RX（`cpu_rx`/`direct_processing`/`cpu_recycle`/`interrupt_coalescing`/`gpon_control`，`rdd_runner_1_labels.h:4-13`）；`fw_2` = CPU TX（`cpu_tx`/`ghost_reporting`/`dhd_*`，`rdd_runner_2_labels.h:9,13`）；**`fw_4`（core4..15）才是数据面分类/查表/动作**：`action_nat_ds`(0xA30)、`action_nat_us`(0xAD8)、`action_ttl_decrement`(0xB80)、DSCP/P-bit remark、`action_pppoe`、`action_dslite`、`action_l2gre`、`action_no_fwd`、`tcam_cmd_parser_1/2/4/6/8`、`tcam_cmd_{packet,l3_hdr,l4_hdr,ingress_port,gem_flow,src_ip,dst_ip}`、`rule_based_resolution_invoke_bridge_ds`、`processing_done`（[已证] `port/xrdp/gen-src/rdd/rdd_runner_4_labels.h:14-16,46,62,67`）。
3. **stock 微码是 table-driven 的"查表 + 执行动作"引擎，没有自主控制面**：SA 学习、FDB/ARL 维护、老化、泛洪向量、flow 规则安装/回收全部由 host 写表；微码只负责 lookup、命中后按表项动作转发/改写/计数，未命中按表项 miss action 送 CPU（[已证] 见 §3.3/§3.4 的 host 写入路径；[已证] fw_4 无任何学习标签，学习/aging 均在 `rdpa`/bridge 软件侧）。
4. **L2 硬件桥接在 stock 上是完整存在的**：`VPORT_CFG`（每 vport 的 SA/DA lookup 使能、miss action、`bridge_and_vlan_lookup_method`、隔离/过滤）+ `HASH_TABLE_BRIDGE_AND_VLAN_LKP`（64/engine，20-bit key，int ctx 3B/ext ctx 6B）+ `HASH_TABLE_ARL`（256/engine × 4 engine = 1024 项，60-bit key，ext ctx 3B，depth 4）+ `rdd_bridge_module`（ingress isolation、SA/DA lookup、forwarding decision、VLAN aggregation、egress isolation，[已证] `port/rdpa-core/rdd/rdd_bridge.h:52-61`）。命中表项 `da_match_action_fwd=1` 时按表项 `vport` 单目的直接发出，不经过 CPU；**未命中默认 `ACTION_TRAP`（送 CPU）**——stock 的默认与 M8 当前默认完全一致（[已证] `port/xrdp/gen-src/rdd/rdd_bridge.c:91-119`，与 M8 `xrdp_m3_probe_main.c:3100-3165` 设置相同）。
5. **stock 的"SA 学习"是软件学习，不是硬件学习**：Linux bridge 的 FDB 通知/老化驱动 `br_fp.c` 的 3 个回调（add/modify、del、ageing），通过 `rdpa_bridge_mac_set/get/status_get` 写/读 ARL（[已证] `kernel-4.1.45/bcmdrivers/opensource/net/bridge/impl1/br_fp.c:100-165,197-257` → `rdpa_bridge_ex.c:691+`）。ARL 的 `aging` 位由 host 维护（add 置 1、remove 清 0、status 读旧值后重新置 1），硬件命中预期清 0 作为"活跃"标志（[已证] `rdp_drv_hash.c:611,700-716`；`rdpa_bridge_ex.c:900-920`；[推断] 硬件 hit 清 aging）。
6. **M8 已验证 L2 单播硬件转发，但只验证了"同 vport 静态项"**：p188d2 手工写 host SA + 精确 DA/组播项（`da_fwd=1`）后，命中帧硬件 FWD、不进 CPU（`M8-dp3b-results.md:223-248`，`M8-WRAPUP.md:14,40`）。M8 的 `arl_learn=1` 是**CPU trap 后软件学习**（`xrdp_m3_arl_learn_rx`/`learn_workfn`，`main.c:3811-3980`），不是硬件学习；且已存在项直接 skip（不做 station move）。
7. **L3/L4 flow offload（NATC + flow cache）在 stock 里是真实能力，不是 crysister 独有**：
   - stock 分类链（[已证] `port/rdpa-core/rdd/rdd_init.c:1076-1086`）：1 Ingress Filter → 2 Ingress flow classifier（TCAM）→ 3 QoS → 4 tunnel parsing（DS）→ **5 NATC lookup** → 6 IPTV；`ip_flow` 模块绑定 `RDD_NAT_CACHE_CFG` 与 `CLASSIFICATION_RESULT_INDEX_NAT_CACHE`（[已证] `rdd_init.c:1281-1298`）。
   - NATC 表结构由 `_data_path_init` 的 `natc_init()` 建立：**DS/US 各 1 张表、各 32k 项、key 16B、result 64B（=4B `natc_control` + 60B `flow_cache_context`）**，DDR 地址来自 `p_dpi_cfg->rdp_ddr_rnr_tables_base_virt`，CRC32-high hash、8 bins/bucket、aging 32 ticks（[已证] `port/xrdp/gen-src/rdp_subsystem/data_path_init.c:1673-1758`、`port/rdpa-core/rdd/rdd_init.c:1283-1296`、`port/rdpa-core/rdd/rdd_ip_class.c:29-36`、`port/rdpa-core/rdp_subsystem/rdp_drv_natc.c:700-740`）。
   - flow 规则由 host 写 NATC：`ip_class_attr_flow_add` → `ip_class_attr_flow_add_ex`（`rdpa_ip_class_ex.c:377-429`）→ `rdd_ip_class_result_entry_compose`（`rdd_ip_class.c:132-245`）→ `drv_natc_key_result_entry_add`（`:424`）；result 包含 `fwd_action`、`cpu_reason`、`actions_vector`（NAT_US/NAT_DS/TTL/DSCP/POLICER…）、`nat_ip/nat_port`、`ip/l4_checksum_delta`、`physical_egress_port`、`tx_flow`、`queue`、L2 头内联 30B 等（[已证] `rdd_ip_class.c:141-236`、`firmware/classification/xrdp/natc/rdd_ip_class.c:54-56,132-245`）。
   - M8 的 `gen-src` 已包含 `natc_init()`/`rdp_hash_init()`/`rdd_*` 整套 host 代码；M8 驱动**当前没有调用任何 `drv_natc_*` API**（grep 无），`ffc` 默认 0（`main.c:271,283,10766-10790`），因此 flow cache 未启用、NATC 表为空——但表结构与可调用 API 已就位（[已证] 代码检索 + `port/xrdp/gen-src/rdp_subsystem/data_path_init.c:2515-2521`）。
   - `ffc` 位与 stock `rdd_full_flow_cache_cfg()` 完全对应：`RDD_SYSTEM_CONFIGURATION_ENTRY_FULL_FLOW_CACHE_MODE` = byte+4 bit7（[已证] `auto.h:6549-6552`、`rdd_common.c:107-112`）。
8. **stock 的 CFE 启动本身不初始化 NATC/ARL 表结构（`_CFE_` 编译宏屏蔽）**，但 **stock kernel（`rdpa_core`）启动会**：`natc_init()` + `hash_init()` 都在 `#ifndef _CFE_` 内（[已证] stock `.../BCM6858/data_path_init.c:713-757,1597-1758,2489-2493`；M8 的 `gen-src/data_path_init.c:2515-2521` 同构）。所以"CFE 恢复表 8192-word 固件"只负责加载微码；表结构/表项由后续 host 驱动写。
9. **stock 的 ARL 容量 = 1024 项**（`arl_table_size = hash_max_256_entries_per_engine` × `RDD_HASH_NUM_OF_ENGINES=4`；`_RDPA_BRIDGE_MAX_FDB_ENTRIES 1024`，[已证] `rdd_platform.h:71-76`、`data_path_init.c:722-763`、`rdpa_bridge_ex.c:54`，M8 `main.c:1522` 相同）。stock 的 bridge 配置 `type=802_1d / learning_mode=svl / auto_forward=1`（GPON/EPON HGU 用 802_1q + auto_aggregate=1；[已证] `br_fp.c:291-340`）。
10. **未知 DA 泛洪在硬件上存在专用机构**：`bridge_module_ls`（`BRIDGE_FLOW_LOCAL_SWITCH`，`rdd_init.c:1218-1256`）用 `RDD_RULE_BASED_CONTEXT_DTS.bridge_port_vector`（4B=32-bit vport 位图，offset 120，`auto.h:9434-9466`）作 DA miss 泛洪上下文；`ACTION_MULTICAST` 与 `rdpa_forward_action_flood` 互转（`rdd_bridge.c:136-137,160-161`）；stock 还调用闭源 `rdd_bridge_flooding_cfg(bridge_ports_vector, ssid_vector)`（`rdpa_bridge_ex.c:568-605`）。**这些实现（`rdd_bridge_flooding_cfg`/`rdd_us_unknown_da_flooding_bridge_port_cfg`/`rdd_forwarding_matrix_cfg`/`rdd_mac_entry_*`）在 gen-src 中没有源码，只有 `rdd_stubs.h` 桩**，M8 要么找可替代的自动生成寄存器/表 API，要么后续逆向闭源 rdd 二进制。**[待验证]**
11. **可观测性**：可读的判据包括 ARL/bridge hash 表项（`drv_hash_find/get_context/get_aging`）、NATC 每项命中计数（`drv_natc_entry_counters_get`）、IC debug mode（`rdd_ic_debug_mode_enable` 写 `RDD_IC_DEBUG_COUNTER_MODE`，`rdd_tcam_ic.c:1254-1259`；M8 已在 stage3 调用并读回，`main.c:10973-10975`）、CNPL 组计数（`drv_cnpl_counter_read`，含 `COUNTER_BRIDGE_FLOODING=84`，`auto.h:8110`）、CPU reason 计数（IRQ 36/39/40/52..54、ring0/34、reason=2 flow/3 mcast/4 bcast/16 unknown_sa/17 unknown_da/41 ip_flow_miss）、以及 QM/BBH 丢弃计数。**证明"不进 CPU host ring"的金标准仍是：目标流的 RX reason 计数为 0、对应 IRQ/ring0 无增长，而出口 vport/端口计数增长**（M8 现有 diag 已具备用法）。
12. **对 M8 的落地建议**：先做 **L2 硬件桥（同 vport 已由 p188d2 证明；跨 vport 的 p204 失败已由 §7 定位为 DS 出口 `TX_FLOW.qos_table_ptr=64` 缺 `rdd_tc_to_queue_entry_set`/`rdd_pbit_to_queue_entry_set`，补两表后重新验证）**，再做 **L3/L4 flow offload（stock 能力真实但工作量大一个数量级）**。L2 先补 5 件：内核 bridge FDB→ARL 同步、学习/老化/复位健壮性（含 station move、锁、flush 索引 bug）、未知 DA 泛洪向量（硬件或"未知 DA 继续 trap 上 CPU"的折中）、多口 vport/端口隔离映射（含 WAN0 当 LAN、SFP vport0）、可观测/回滚。L3 先以现有 `ffc` 参数 + 一个只读实验证明 `ffc=1` 安全，再评估 NATC 表项写入与 TCAM/默认流上下文触发路径。

> **三问直答（lead 复核用）**：
> - **① M8 的 `data_path_init` 是否已建表/加载 fw4？** 是。[已证] M8 probe 在 `run_stage3` 调 `data_path_init(&ctx.dpi)`（`port/xrdp/xrdp_m3_probe_main.c:10956`）；`gen-src/.../data_path_init.c` 内：`#ifndef _CFE_REDUCED_XRDP_` 下执行 `ag_drv_tcam_op_set(TCAM_CMD_INVALIDATE)`（`:2343-2345`），随后 `for (idx=0; idx<=RNR_LAST; idx++) ag_drv_rnr_regs_rnr_enable_set(idx,1)`（`:2347-2349`）启用全部 16 个 runner；`#ifndef _CFE_` 下 `natc_init()`（`:2517`）与 `rdp_hash_init()`（`:2519`）均已调用；5 个镜像由 `fw_inst_binaries[]` 映射 core0..3=fw0..3、core4..15=fw4（`fw_binary_auto.c:43-49`），16 核默认加载。
> - **② `ffc=1` 后 fw4 行为与所需表项**：`ffc` 写 `RDD_SYSTEM_CONFIGURATION.full_flow_cache_mode`（byte4 bit7，`main.c:10766-10790`、`rdd_common.c:107-112`），与 stock `ip_class_method=fc` 时 `rdd_full_flow_cache_cfg(1)` 等价；启用后 fw4 对匹配默认流/TCAM 的包走 flow cache 路径：命中 NATC（DS/US 表）→ 按 64B result（`fwd_action/actions_vector/nat_ip/nat_port/tx_flow/queue/l2_header/checksum_delta`）硬件转发/改写、不进 CPU；未命中按 `ip_flow_miss`（reason 41）等上 CPU。**要让 LAN↔WAN 已建立连接命中直发，至少需要**：a) `ffc=1`；b) 有效的 RX default flow / TCAM 上下文把该 ingress 流的 `forw_mode` 指向 flow-based/NATC 查表（stock 对应 `rx_flow_cfg`+`rx_default_flow_cfg`+`tcam_ic` 的 `res_index=CLASSIFICATION_RESULT_INDEX_NAT_CACHE`）；c) NATC 表项（key 16B + result 64B，写入 `drv_natc_key_result_entry_add`，含 egress `tx_flow`/`physical_egress_port` 与 `nat_ip/nat_port`）；d) 出口侧映射：WAN US 出向若走 BBH_TX WAN，`tx_flow/gem_flow` 必须在 `BBH_TX_WAN_CONFIGURATIONS.flow2port` 有效（`data=gem_port|(calc_crc<<16)|(encrpt<<17)`，`rdpa_gem_ex.c:175-185`，见 §3.3），LAN DS 出向则 egress vport/flow 与 `l2_header` 有效；e) vport/`bridge_and_vlan` 配置允许该流向（或路由/NAT 路径不经过 bridge lookup）。当前 M8：`natc_init` 已跑、表存在；无任何 NATC 项、无 `forw_mode=flow` 设置、`ffc` 默认 0，故命中路径尚不存在（[已证] 代码检索；[待验证] 触发字段编码）。
> - **③ L2 跨 vport ARL FWD 路径与前提**：路径 = 入口 vport（RX flow: BBID→flow index→vport）→ `HASH_TABLE_ARL` lookup（key=vid/mac）→ result `vport=N` + `da_match_action_fwd=1`（`auto.h:11900-11935`）→ 按 N 从该 vport 的出口调度直接发出，不经 CPU host ring；**不经过 TCAM/NATC**。前提：a) 源/目的 MAC 都以正确 vport 入 ARL（SA lookup 不能 miss，否则 reason 16 上 CPU）；b) 目标 vport 对应端口/流配置存在且与其 RX flow 映射一致（M8 当前 5 条：port0→vport1、port1→vport2、port2→vport3、port3→vport4、port4→vport5，`main.c:3029-3040`）；c) `bridge_and_vlan` 中 `sa/da_lookup_en=1`、`sa_miss/da_miss` 按需（保持 TRAP 即未知上 CPU）；d) egress isolation / 转发矩阵允许 src→dst（stock `bridge_set_fw_elig_to_rdd` 调闭源 `rdd_forwarding_matrix_cfg`，`rdpa_bridge_ex.c:306-330`；M8 未设，是否必需 [待验证]）；e) VLAN-aware 时 `arl_lookup_method=1` 且 key 含 VID；f) **（p204 后新增，见 §7.2）egress vport 的 DS `TX_FLOW_TABLE[0x100|vport].qos_table_ptr` 不能是 64（须 host 调 `rdd_tc_to_queue_entry_set`/`rdd_pbit_to_queue_entry_set`）**。未知 DA：`da_miss=ACTION_TRAP` 现状=上 CPU 由 Linux bridge 泛洪；要硬件泛洪需 `da_miss` 指向 flood/multicast + `bridge_port_vector`/闭源泛洪配置（[待验证] U1）。跨 vport 是否真能 FWD 尚未上板验证（p188d2 只证同 vport），见实验 E3。

---

## 2. 关键证据（file:line）

### 2.1 微码镜像与 core 角色

| 项目 | 证据 |
|---|---|
| M8 5 镜像加载映射（core0..3=fw0..3；core4..15=fw4） | `port/xrdp/gen-src/rdp_subsystem/fw_binary_auto.c:43-49`；预测表 `:60-66` |
| stock CFE 6858 映射相同（逐字节相同） | `CFE-0034-source/sdkroot/rdp/projects/PON_6858/firmware_bin/fw_binary_auto.c:43-49`；`cmp` 对比 `runner_fw_0..4.c` 一致（md5 前 8 位：1180236f / 95b25b5f / 84c90e3d / 29c0af80 / 66f8c286） |
| 变体注意：PON_6858_G9991 映射 core4→fw0 | `CFE-0034-source/sdkroot/rdp/projects/PON_6858_G9991/firmware_bin/fw_binary_auto.c:43-49`（M8 不在此变体） |
| 每核加载：NOP 预填 + 写 `fw_inst_binaries[core]` | `port/xrdp/gen-src/rdp_subsystem/rdp_drv_rnr.c:138-193` |
| 数据面镜像只给 16RR 调度 | `rdp_drv_rnr.c:202-211` |
| fw_4 数据面标签（NAT/TCAM/动作） | `port/xrdp/gen-src/rdd/rdd_runner_4_labels.h:14-16,46,62,67` |
| fw_1 标签（CPU RX/direct processing/interrupt coalescing） | `port/xrdp/gen-src/rdd/rdd_runner_1_labels.h:4-13` |
| fw_2 标签（CPU TX） | `port/xrdp/gen-src/rdd/rdd_runner_2_labels.h:9,13` |
| fw_0/fw_3 标签（TM/调度/整形） | `port/xrdp/gen-src/rdd/rdd_runner_0_labels.h`、`rdd_runner_3_labels.h`（`rdd_runner_proj_defs.h:35` NUM_OF_RUNNER_CORES=16） |

### 2.2 stock 启动/初始化时写了什么表

| 表/结构 | 谁写、何时写 | 证据 |
|---|---|---|
| 微码 5 镜像 + 调度配置 | host（stock kernel `rdpa` 或 CFE），`data_path_init` | 同 §2.1 |
| `HASH_TABLE_ARL`：`tbl_size=arl_table_size`（256/engine）、key 60-bit、int_ctx=0、ext_ctx=3、depth=4、cam_en=0 | `hash_init()`（`_CFE_` 时跳过） | `port/xrdp/gen-src/rdp_subsystem/data_path_init.c:722-765`（ARL 737-744） |
| `HASH_TABLE_BRIDGE_AND_VLAN_LKP`：64/engine、key 20-bit、int_ctx=3、ext_ctx=6、depth=4 | 同上 | `data_path_init.c:746-753`；`rdp_platform.h:76` |
| `HASH_TABLE_IPTV`：int_ctx=3、ext_ctx=0、depth=4 | 同上 | `data_path_init.c:728-735` |
| **NATC**：`tbl_num=2`（DS/US），各 32k 项、key 16B、result 64B（total 80B）、CRC32-high、8 bins/bucket、aging 32 ticks、DDR 表（vir/phy） | `natc_init()`（`_CFE_` 时跳过）→ `drv_natc_init` → `rdd_ip_class_natc_cfg` | `data_path_init.c:1673-1758`；`rdp_drv_natc.c:700-740`；`rdd_ip_class.c:350`（`rdd_ip_class_natc_cfg`） |
| TCAM：只做 `TCAM_CMD_INVALIDATE`，**不写任何规则/上下文** | `_data_path_init` | `data_path_init.c:2344`（TCAM 内容由后续 `rdpa_ic_*`/host 写；stock 里 `rdd_ic_context_cfg` 仅在 `#ifndef XRDP` 分支，`rdpa_ip_class.c:489-496`） |
| `RX_FLOW_TABLE`：320 项，首次写时全部填 `FLOW_DEST_ETH / vport=LAST / 无效 counter` | `rdd_rx_flow_cfg` 首次调用 | `rdd_common.c:128-151`；`auto.h:2656` `RDD_RX_FLOW_TABLE_SIZE 320` |
| `RX_DEFAULT_FLOW` 上下文：320 项（DDR，16B/项），初始化全部 `action=drop, policer=-1` | `rdd_rx_default_flow_init` | `rdd_common.c:206-232`；`rdd_defs.h:52` `RX_FLOW_CONTEXTS_NUMBER=320` |
| `VPORT_CFG`：全部 vport `SA/DA lookup en=1, miss=ACTION_TRAP, isolation dis=0, method=0, protocol_filters_dis=0, ingress_filter_profile=0x3f` | `rdd_bridge_ports_init` | `port/xrdp/gen-src/rdd/rdd_bridge.c:91-119` |
| bridge 模块默认动作：`hit=1`，`bridge_fw_failed=0`，`vlan_aggregation=0`；DS `bridge_lkps_ready=0`，US/LS `=1` | `rdd_init.c:1198-1256` | `port/rdpa-core/rdd/rdd_init.c:1198-1256` |
| `FULL_FLOW_CACHE_MODE`（SYS_CONF byte4 bit7）：stock 在 `system_post_init_ex` 设 `ip_class_method=fc` 后置 1 | `rdd_full_flow_cache_cfg` | `rdd_common.c:107-112`；`auto.h:6549-6552`；`rdpa_system_ex.c` 默认 `ip_class_method=fc`（[已证] 另见 §4.3；M8 参数 `ffc` 默认 0） |
| CFE 屏蔽表结构初始化 | `#ifndef _CFE_` 包裹 `natc_init/hash_init` | stock `.../BCM6858/data_path_init.c:713-757,1597-1758,2489-2493`；M8 同构 `gen-src/.../data_path_init.c:2515-2521` |

> **结论**：stock 启动后**表结构存在、内容几乎全空/全默认（ARL 空、bridge_and_vlan 空、NATC 空、TCAM 空、RX default flow 全 drop、vport SA/DA miss=TRAP）**；所有转发能力都要 host 填入表项。stock 的运行期由 `rdpa` 对象（port/bridge/gem/llid/ip_class/pktrunner）逐项写表；CFE 自己只装微码。

### 2.3 L2 硬件桥接

- **ARL key（60-bit）**：`RDD_BRIDGE_ARL_LKP_CMD_DTS{buf? vid:12@bit16, mac_1_2:16@byte2, mac_3_6:32@byte4}`；M8 组包 `key.mac_1_2=(mac0<<8)|mac1; key.mac_3_6=mac2<<24|mac3<<16|mac4<<8|mac5; key.vid`（[已证] `auto.h:11860-11895`；`main.c:3382-3410`）。
- **ARL result（3B ext ctx）**：`sa_match_action:2`（`@byte2 bit6`，`rdd_action`）、`vport:6`（`@byte2 bit0`）、`da_match_action_fwd:1`（`@byte3 bit7`）、`lan_vid_msb_or_da_no_fwd_action:4`（`@byte3 bit0`）、`lan_vid_8lsb:8`（`@byte4`）；`rdd_action` = `{FORWARD=0, TRAP=1, DROP=2, MULTICAST=3}`（[已证] `auto.h:8186-8191,11900-11935`；M8 组包 `main.c:3341-3353` 与之吻合：ext[0]=vid[7:0], ext[1]=da_action==0 ? (vid[11:8]|0x80) : (da_action==1?1:0), ext[2]=vport|(sa_action<<6)）。
- **语义要点**：ARL 命中后理想 egress 为**单个 vport**（6-bit），`da_match_action_fwd=1` 才是 FWD；`da_action=1` 表示"命中亦不转发（走 miss/TRAP）"，`da_action=2`=DROP。**ARL 结果本身没有多口/泛洪位图**；泛洪由另外的机制承担（见下）。
- **bridge_and_vlan result（6B ext ctx）**：`SA_LOOKUP_EN`(byte5 bit5)、`DA_LOOKUP_EN`(bit4)、`SA_LOOKUP_MISS_ACTION`(bits2-3)、`DA_LOOKUP_MISS_ACTION`(bits0-1)、`ARL_LOOKUP_METHOD`(bit6，0=MAC only / 1=MAC+VID)、`AGGREGATION_EN`(byte5 bit7)、`PROTOCOL_FILTERS_DIS`(byte6 bits4-7)、`WAN_VID`(byte6 12-bit)、`INGRESS_FILTER_PROFILE`(byte9 6-bit)、`PORT_ISOLATION_MAP` 32-bit（4B：byte2-5,8）；key 20-bit 为 `{vport:6 @byte4 bit12, vid:12 @byte6}`，int ctx 3B= `{sa...}`（[已证] `auto.h:11674-11700,11760-11845`；`rdd_bridge.c:172-220`）。
- **查找方法**：`learning_mode` 决定 ARL key 是否带 VID：SVL→key.vid=0；IVL→key.vid=`wan_vid`（`rdpa_bridge_ex.c:480-505`；M8 `vport_bridge_method` 默认 0=MAC only）。
- **SA/DA lookup 流程与 miss**：vport 上有 `SA_LOOKUP_EN/DA_LOOKUP_EN/SA_LOOKUP_MISS_ACTION/DA_LOOKUP_MISS_ACTION`，stock 默认全 `TRAP`；`rdpa_bridge_ex.c:129-187` 把 `rdpa_fdb_data_t` 的 `sa_action/da_action/ports` 等转为 RDD mac 参数（`rdd_mac_entry_add/modify`，闭源）。[已证] `gen-src/rdd/rdd_bridge.c:91-119`、`rdpa_bridge_ex.c:129-187`。
- **SA/DA 都与 CPU 的交互**：p188d2 证据表明 **SA miss 也会 trap**（LAN0 同 dst 仍 reason16；只有 host SA + DA 都入 ARL 才 FWD）[已证] `M8-dp3b-results.md:236,248`。stock 的典型做法：每口 host SA（或 CPU 学习后写入）先入 ARL，否则该口发出的帧都进 CPU。
- **host 写入路径（stock）**：`br_fp_add_or_modify_mac_tbl_entry` → `rdpa_bridge_mac_set` → `bridge_mac_add_modify_ex` → `rdd_mac_entry_add/modify`（闭源）；删除 `br_fp_remove_mac_tbl_entry` → `rdpa_bridge_mac_set(...,NULL)`；老化 `br_fp_ageing_mac_tbl_entry` → `rdpa_bridge_mac_status_get`（`bridge_attr_mac_status_read_ex`：`rdd_mac_entry_get` 读 `aging` → `rdd_mac_entry_aging_set` 清/重装 → `*status=!aging`）。[已证] `br_fp.c:100-165,197-257`、`rdpa_bridge_ex.c:691+,831+,900-920`。
- **aging 位**：`drv_hash_rule_add` 置 aging=1（`:481`）；`drv_hash_rule_remove_index` 清 0（`:611`）；`drv_hash_set_aging` 读旧值再置 1（`:707-716`）；`drv_hash_get_aging`（`:700-704`）。**语义**：1=armed/未命中，0=被硬件命中过（[推断] 由 stock `status=!aging` 与 set-1-rearm 推得；[待验证] 硬件清 0 的时机）。
- **泛洪**：`rdd_bridge.c:136-137,160-161` 把 `ACTION_MULTICAST` 映射 `rdpa_forward_action_flood`（DA miss 可用）；`bridge_module_ls` 注释明确其 context 用于 DA miss 泛洪（`rdd_init.c:1250-1256`），上下文为 `bridge_port_vector` 32-bit 位图（`auto.h:9434-9466`）；stock 通过闭源 `rdd_bridge_flooding_cfg(bridge_ports_vector, ssid_vector)` 配（`rdpa_bridge_ex.c:568-605`；实现不在 gen-src，桩见 `vendor/broadcom-sdk/rdp/drivers/rdd/rdp/rdd_stubs.h:43-50`）。[待验证]
- **转发矩阵**：`bridge_set_fw_elig_to_rdd` 调 `rdd_forwarding_matrix_cfg(rdd_src_port, rdd_dst_port, enable)` + `fi_bl_drv_ih_set_forward`（`rdpa_bridge_ex.c:306-330`）；`rdd_forwarding_matrix_cfg` 也只在闭源 rdd 中（仅 `rdd_stubs.h` 声明）。[已证存在调用，待验证实现]
- **VLAN 处理**：`RDD_IC`/bridge_and_vlan 有 `VID`/`WAN_VID`/`AGGREGATION_EN`/VLAN command（`rdd_defs.h:421-435` 的 `vlan_command_id`；`auto.h` `RDD_BRIDGE_AND_VLAN_LKP_CMD_VID`）；stock HGU 的 bridge type=802_1q 并 `auto_aggregate=1`（`br_fp.c:305-315`）。M8 目前 bridge hash 固定 `vid=0`、`method=0`（`main.c:3100-3165`），不支持 VLAN 上限/聚合。

### 2.4 L3/L4 flow offload（NATC + flow cache + TCAM）

- **能力结论**：[已证] stock 分类链含 **NATC lookup**（`rdd_init.c:1076-1086`），`ip_flow` 模块在分类模块列表中（`rdd_init.c:1281-1298`），fw_4 含 NAT/TTL/DSCP/tunnel/TCAM 解析动作标签（§2.1），host 有完整 flow add/delete/find/next 路径（`rdpa_ip_class_ex.c:260-429`、`rdpa_ip_class.c:287,624,945`），NATC 表结构与初始化在 `_data_path_init` 中真实执行（§2.2）。因此 **stock 6858 支持 L3/L4 硬件 flow 加速（NATC）**，前提是 host 填入 flow 表项并让分类/默认上下文把包引到该查表路径。
- **flow key（16B）**：`rdd_ip_class_key_entry_compose`（由 `rdpa_ip_class_ex.c:424` 前调用；`ip_class_attr_flow_add_ex` 里先把 `ingress_if` 重映射为 vport，`:399-405` 区域）→ 5 元组 + vport + 方向等；`RDD_FLOW_CACHE_KEY` 字段见 `auto.h`（`NATC_MAX_ENTRY_LEN`、`natc_key` 16B）。[已证] `rdpa_ip_class_ex.c:377-429`、`rdd_ip_class.c`（`rdd_ip_class_key_entry_compose` 由 `rdd_ip_class.h` 声明）。
- **flow result（64B = 4B `natc_control` + 60B `flow_cache_context`）**：`RDD_FLOW_CACHE_CONTEXT_ENTRY_DTS`（`auto.h:9834-10000`）由 `rdd_ip_class_result_entry_compose`（`rdd_ip_class.c:132-245`）填充，关键字段：
  - `actions_vector`（[`_map_rdpa_to_rdd_actions`] `rdd_ip_class.c:38-80`；fw 侧 `firmware/classification/xrdp/natc/rdd_ip_class.c:54-56` `ACTION_ID_NAT_DS/NAT_US`）
  - `fwd_action`（`to_lan` + 方向动作）、`cpu_reason`（`trap_reason - udef_0`）、`service_queue`/`service_queue_enabled`（trap 模式控制）
  - `nat_ip`（NAT 后地址；IPv6 取 `dst_ip.addr.ipv6.data[12..15]`，`rdpa_ip_class_ex.c:421-423`）、`nat_port`、`ip_checksum_delta`/`l4_checksum_delta`（`rdd_connection_checksum_delta_calc`）
  - `dscp_value/ecn_value`、`outer/inner_pbit_remap_action`、`qos_mapping_mode`、`queue`(traffic_class)、`tx_flow`、`physical_egress_port`、`policer_id`、`drop_eligibility`
  - L2 头内联：`l2_offset`、`l2_size`（=l2_hdr_size-14）、`l2_hdr_number_of_tags`、`l2_header[30]`（30B 内联，`rdd_ip_class.c:203-233`）
  - `ip_version`、`ssid`、`outer_vid_offset`、`is_wfd`、`cpu_params_union`
- **host flow API（stock）**：`rdpa_ip_class` 的 `.add=ip_class_attr_flow_add → ip_class_attr_flow_add_ex`，`.del=ip_class_attr_flow_delete`（`rdpa_ip_class.c:624-634,945`；`rdpa_ip_class_ex.c:260-296` 删除并回收）；`drv_natc_*` 底层 API：`drv_natc_key_result_entry_add/var_size_ctx_add`、`drv_natc_result_entry_add`、`drv_natc_key_entry_add/get`、`drv_natc_entry_counters_get`、`drv_natc_entry_delete`、`drv_natc_tbl_ctrl_set/get`、`drv_natc_init`、`drv_natc_set_key_mask`（`port/rdpa-core/rdp_subsystem/rdp_drv_natc.h:80-94`）。
- **M8 现状对照**：
  - `gen-src` 内 `natc_init()` 在 `data_path_init.c:2517` 执行（由 `xrdp_m3_probe_main.c` 的 `data_path_init()` 调用）；故 NATC 表**结构已在**（[已证]）。
  - M8 驱动**没有**调用 `drv_natc_*`、`rdd_tcam_rule_add` 以外与 flow 相关 API；grep `drv_natc_` 在 `main.c` 为 0 命中；现有是 TCAM 写入 `xrdp_m3_tcam_setup`/`tcam_add_rule`（`main.c:549,659`）和 `ffc` 参数（默认 0）。
  - M8 默认 `def_flow=1, def_flow_action=2(host)` 时 5 个 LAN RX flow 的 default flow context `action=host`（`main.c:207-213,4291-4410`），所有包 trap 到 CPU；`def_flow_action=1` 时为 `forward`（`main.c:4329-4333`）。
  - `ffc=1` 写 SYS_CONF（core4..15，`0x1b68`，byte4 bit7），与 stock `rdd_full_flow_cache_cfg(1)` 一致（`main.c:10766-10790`、`rdd_common.c:107-112`、`auto.h:6549-6552`）。
  - **M8 还缺**：① `ffc` 启用策略；② 让 ingress 分类遇到需要 NATC 查询的流时进入 NATC 查表路径（stock 用 default flow/IC context + NATC 模块顺序；M8 的 default flow context 是否携带 "go to NATC" 的行为，需对照 `rdd_ic_context_t.forw_mode` 与 `RDD_RX_DEFAULT_FLOW` 的语义验证）；③ flow 规则安装/刷新/回收（含 flow→port、flow→queue/CNPL、counter/policer、aging 与 conntrack 同步）；④ `ip_class_method`/`ip_class` 对象对应的 TCAM/IC 上下文与 `rdd_ic_context_cfg`（M8 未用）。
- **stock 的 XRDP 编译分支提示**：`rdpa_ip_class.c` 多处 `#ifndef XRDP`（`:55,385,479,489`），其中 `:489-496` 的 `rdd_ic_context_cfg(rdpa_dir_ds, RDPA_FC_DS_IC_RESULT_ID, &context)` 在 XRDP 构建中被跳过；M8 的 `gen-src` 并非 XRDP 构建（它跑了 `natc_init`、`hash_init`），但仍需注意这些分支差异——[推断] 若要从 stock 源码照搬 flow 安装流程，需要重走这些 `#ifndef XRDP` 被跳过的 `rdd_ic_context_cfg` 等步骤。
- **M8 对 NATC 表项的读写仍具可行性**：`drv_natc_key_entry_get`/`drv_natc_result_entry_get`/`drv_natc_entry_counters_get` 可做只读探测；写入可用 `drv_natc_key_result_entry_add`（stock 原路径）。风险：M8 未加载 `rdpa` 层，需自行实现 key/result 组包（`rdd_ip_class_key_entry_compose`、`rdd_ip_class_result_entry_compose`、`rdd_connection_checksum_delta_calc` 均在 `gen-src` 中可用）。

### 2.5 组播/QoS/隧道/CPU reason（stock 能力）

- **组播/广播**：`ACTION_MULTICAST`/`rdpa_forward_action_flood`（`rdd_bridge.c:136-137,160-161`）；`bridge_port_vector` 泛洪上下文（`auto.h:9434-9466`）；TCAM multicast 能力 `rdd_ic_mcast_enable`（写 `RDD_IC_MCAST_ENABLE_ADDRESS_ARR`，`rdd_tcam_ic.c:1261-1268`）；CNPL 计数 `COUNTER_BRIDGE_FLOODING=84`（`auto.h:8110`）；IPTV 组播有独立 egress 端口位图/SSID 向量（`rdd_iptv.c:303-307,386-407`）。M8 目前只做"单 vport 精确 ARL 项"（p188d2 证明有效，但非真泛洪）。
- **QoS**：fw_4 有 `action_dscp_remarking_rule_based/flow_based`、outer/inner pbit remarking、`tc_to_queue_{iptv,ds,us}_rule_based`、`pbit_to_queue_{ds,us,local_switching}`、`pbit_to_gem_us`、`drop_precedence_rule_based`、`action_no_fwd`（`rdd_runner_4_labels.h`）；TCAM QoS 表 `tcam_ic_qos_us/ds_module`（`rdd_init.c:1120-1146`）；FLOW context 有 `queue`/`tx_flow`/`policer_id`/`qos_mapping_mode`/`dscp/ecn`；CNPL group counters（`rdp_drv_cnpl.h:77-85`）。M8 用 `reason_tc` 映射 ring34 优先级（`main.c:2968`）、QM/CNPL 计数读取已在 diag 中使用（`main.c:6762,9167,10461`）。
- **隧道/PPPoE**：`action_pppoe`、`action_dslite`、`action_l2gre`、`action_gre_remark`（`rdd_runner_4_labels.h`）；`rdpa_ip_class.c` 对 dslite/l2gre 有 tunnel parsing 使能逻辑（`rdpa_ip_class_ex.c:404-418`）；`tunnels_parsing_params` 模块（`rdd_init.c:1300+`）。M8 未使用。
- **CPU reason（用于判读是否进 CPU）**：`port/rdpa-core/rdd/...`/`rdpa_cpu_basic.h`（[已证] `rdpa_cpu_basic.h:40-102`）：`flow=2`、`mcast=3`、`bcast=4`、`unknown_sa=16`、`unknown_da=17`、`ip_flow_miss=41`、`parser_error=49`、`mac_trap=7-10`、`sa_moved=15` 等。M8 的日志 reason 16/17 即对应 unknown_sa/unknown_da（p188d2 对照观察）。

### 2.6 可观测/判据（stock 与 M8 可用手段）

| 目标 | 手段/寄存器/API | 证据 |
|---|---|---|
| ARL 项是否存在/字段 | `drv_hash_find(HASH_TABLE_ARL,key,&res)`、`drv_hash_get_context`、`drv_hash_get_aging`、M8 `arl_read`（已把 abs_idx 映射算好） | `rdp_drv_hash.c:501,700,761`；M8 `main.c:3199-3251` |
| ARL 老化/活跃 | ARL hash aging RAM（host 读旧值 + 由 `drv_hash_set_aging` 重置）；stock 用 `rdd_mac_entry_aging_set` + `status=!aging` | `rdp_drv_hash.c:611,700-716`；`rdpa_bridge_ex.c:900-920` |
| 桥表隔离/方法/泛洪向量 | `drv_hash_get_context(HASH_TABLE_BRIDGE_AND_VLAN_LKP)`；`rdd_bridge_bridge_and_vlan_ctx_hash_ctx_decompose`；`bridge_port_vector`（4B） | `rdd_bridge.h:71-73`；`auto.h:9434-9466` |
| NATC 每项命中/字节 | `drv_natc_entry_counters_get(tbl, entry_idx, &hit_count, &byte_count)`；`drv_natc_key_entry_get`/`drv_natc_result_entry_get` | `rdp_drv_natc.h:80-88`；`rdpa_ip_class_ex.c:109-133` |
| IC debug 模式 | `rdd_ic_debug_mode_enable(1)` 写 `RDD_IC_DEBUG_COUNTER_MODE_ADDRESS_ARR`；M8 已在 stage3 调用并读回 core4 值 | `rdd_tcam_ic.c:1254-1259`；M8 `main.c:10973-10975` |
| 组播使能/TCAM mcast | `rdd_ic_mcast_enable(1)` 写 `RDD_IC_MCAST_ENABLE_ADDRESS_ARR` | `rdd_tcam_ic.c:1261-1268` |
| 泛洪/丢弃计数 | CNPL 组计数：`drv_cnpl_counter_read(counters, group, start, n)`、`drv_cnpl_counter_clr`；`COUNTER_BRIDGE_FLOODING=84`、`COUNTER_DROP_DISABLED_QUEUE=80` 等 | `rdp_drv_cnpl.h:77-85`；`auto.h:8106-8114` |
| 通用计数器组 | `drv_cntr_varios_counter_get(id,&v)`；`drv_cntr_counter_alloc(group,&id)`（M8 已用） | M8 `main.c:4327-4360`（def_flow 分配 counter）、`:10461` |
| "包不进 CPU 主机 ring"判据 | ① 测试流对应 `rx_reason` 计数为 0（M8 `RX#`/`reason_tc`）；② 对应 IRQ（36/39/40/52/53/54）与 ring0/34 无增量；③ 对端口/目的 vport 计数增长；④ 可选：`drv_hash_get_aging` 观察 ARL 命中老化位翻转（[推断] hw hit 清 aging）；⑤ NATC `hit_cnt` 增长（flow 加速时） | p188d2 用 ①②③：`M8-dp3b-results.md:236,241`；reason 码表 `rdpa_cpu_basic.h:40-102` |
| 寄存器回读 | `xrdp_m3_apply_ffc` 写后即读回 SYS_CONF byte4；M8 `diag_*` 可打印 hash 项/IRQ/QM drop/CNPL | M8 `main.c:10766-10790,3199-3251` |

### 2.7 M8 现状与缺口（对照 stock）

| 能力/配置 | stock | M8 现状 | 缺口/差异 |
|---|---|---|---|
| 微码 | 5 镜像（相同字节） | 5 镜像（相同字节） | 无 |
| 表结构（ARL/bridge/vlan/NATC） | `_data_path_init`（kernel 构建） | 同（`gen-src` 由 `data_path_init` 执行） | 无（但 `_CFE_` 宏若定义会跳过） |
| 默认 vport 配置 | SA/DA lookup en、miss TRAP、method 0 | 同样（`main.c:3100-3165`） | 无 |
| ARL 写入 | `rdd_mac_entry_*`（闭源）/`drv_hash_*` | `xrdp_m3_arl_write`（`drv_hash_find/rule_add/modify_context/get_context`） | 无锁（见 §4.2）；`sa_flush` 索引疑似 bug（[待验证]） |
| SA 学习 | Linux bridge FDB/软件学习（host） | CPU trap 后软件学习（`arl_learn=1`）；已存在项 skip | 缺内核 FDB 同步、缺 station move、缓存不复位 |
| 老化/keep | host 轮询 `mac_status_get` + aging 位 | 无老化、无 keep 心跳；仅 cleanup 时按 tracked 列表删 | 缺老化/刷新机制 |
| 未知 DA 泛洪 | 可 `flood`（`bridge_port_vector`/`rdd_bridge_flooding_cfg`） | 默认 TRAP；仅手工精确 mcast 项 | 缺泛洪向量/多口位图（闭源 API，[待验证]） |
| 多口 vport 映射 | port→vport 由 `rdpa` 对象建立 | `flow_maps` 5 条：port0→vport1(LAN0)、port1→vport2、port2→vport3、port3→vport4、port4→vport5（`main.c:3029-3040`）；**SFP(m3sfp0) 走 EPON AE/US 路径映射到 vport0(WAN0)**（`xrdp_m3_sfp_dp.c:4-36`） | 跨 vport 桥接未验证（p188d2 仅同 vport）；p204 已证 LAN→SFP 不可用 DS 路径 |
| 跨 vport 转发/隔离 | `bridge_set_fw_elig_to_rdd`/forwarding matrix | 未设置矩阵/隔离；isolation maps=0 | 需验证是否需要 forwarding matrix（[待验证]） |
| 路由/NAT flow offload | NATC+TCAM+flow cache，`ffc` 由 `ip_class_method` 打开 | `natc_init` 已做；无 flow 项；`ffc=0` | 需实现 flow 安装与触发路径 |

---

## 3. 方案与未知点

### 3.1 能力矩阵（stock 6858 runner 能做什么）

| 能力 | stock 支持 | 硬件执行体 | 关键表/字段 | M8 现状 |
|---|---|---|---|---|
| L2 桥接（SA/DA lookup、单播 FWD） | 是 | fw_4 bridge 模块 + hash 查表 | VPORT_CFG、bridge_and_vlan hash、ARL | p188d2 已验证单播同 vport FWD；缺 FDB 同步/多口 |
| L2 未知 DA 泛洪/组播复制 | 是（需泛洪向量/上下文） | fw_4 bridge/ls 模块、multicast 复制的 mcast 引擎 | `bridge_port_vector`、`rdd_bridge_flooding_cfg`、TCAM mcast | 未实现（精确组播项可 FWD，非泛洪） |
| L2 VLAN/聚合 | 是（802.1q / aggregation_en / `wan_vid`） | fw_4 bridge 模块 | `VID`/`WAN_VID`/`AGGREGATION_EN`/`bridge_and_vlan_lookup_method` | 未实现（固定 vid=0、method=0） |
| L3/L4 flow offload（5 元组 + NAT + 改写 + 队列） | 是 | fw_4 NATC lookup + flow cache context + action 引擎 | NATC 2×32k（key 16B/res64B）、flow context、`ffc` | 表结构就位；无 flow 项；`ffc=0`；无触发配置 |
| TCAM 规则分类（rule-based） | 是 | fw_4 IC/TCAM 模块 | TCAM rules + result context（`rdd_ic_context_t`） | `tcam_setup/tcam_add_rule` 已有；命中未证实（D1） |
| 组播/IPTV | 是 | IPTV 表/引擎 + TCAM mcast | IPTV DDR context、egress port vector | 未用 |
| QoS（DSCP/pbit remark、队列映射、policer） | 是 | fw_4 action 引擎 + CNPL/QM | flow context 字段、TCAM QoS、CNPL | 仅用 reason_tc/ring 选路，未用 remark/policer |
| 隧道（PPPoE/DS-Lite/L2GRE） | 是 | fw_4 action/tunnel parser | action vector、tunnel parsing 配置 | 未用 |
| 统计/计数 | 是 | CNPL/hash aging/NATC counters/IC debug | 见 §2.6 | 部分使用（IRQ、RX#、QM/CNPL、IC debug） |
| 硬件 SA 学习/硬件 control plane | **否**（学习、FDB、flow 安装均在 host） | — | — | — |

### 3.2 L2 硬件桥接最小方案（M8）

**目标**：同 bridge 内已学习/静态单播帧（LAN↔LAN、LAN↔SFP、WAN0 当 LAN）由硬件转发，不进 CPU；未知 DA 默认上 CPU（Linux bridge/flood）或后续启用硬件泛洪。

**已具备**：ARL 读写（`arl_write`）、软件学习（`arl_learn_rx/workfn`）、默认 vport 配置、5 个 LAN flow 映射、p188d2 的"SA+DA 命中 FWD"证据。

**最小必需改动（建议顺序）**：
1. **FDB 同步**：把 Linux bridge/邻居的 MAC→端口映射写入 ARL；两条路可任选或都做：
   - `br0` 上挂 notifier/定时扫描 `/sys/class/net/br-lan/brif/*`+`brctl showmacs`/内核 `br_fdb` dump（不引入内核模块改动）；
   - 或继续用 CPU trap 学习（`arl_learn=1`）作为动态来源，只对"需静态"的项（网关 MAC、host SA、WAN0）手工补。
   建议第一步先"**每个桥端口 host SA** + **CPU trap 学习**"（无需碰内核 bridge），把静态/主机 MAC 作为可配置参数或从 netdev MAC 自动取，先跑通 LAN1↔LAN2 单播 FWD。
2. **学习/老化/刷新健壮性**：
   - `learn_workfn` 遇到已存在项应做 station move（若 vport 变化，改写 ARL vport/da_fwd；若同 vport 刷新 aging）；
   - 清除 `g_arl_learn_cache` 失效逻辑（否则删除后同 MAC 永久 skip）；
   - 增加 ARL 老化：周期性轮询 `drv_hash_get_aging` 或使用 `drv_hash_set_aging`/`drv_hash_get_context` 维护 keep；配合 `sa_flush_ms`；
   - ARL 写路径加锁（TCAM 已有锁，ARL 无）；
   - 核查 `xrdp_m3_sa_flush_all_once` 的索引映射（用 `((base+(rel>>2))<<2)|(rel&3)` 算 abs_idx，如 `arl_read` 那样），避免误删/漏删（[待验证]）[文档已提，见 `M8-hwaccel-openwrt.md:20-24`]。
3. **DA miss/泛洪策略**：二选一
   - **保守**：`vport_da_miss=ACTION_TRAP`（现状），未知 DA 上 CPU 由 Linux bridge 泛洪；只优化已知单播。**推荐作为 M1**（不依赖闭源泛洪 API）。
   - **激进**：`vport_da_miss=ACTION_FORWARD` 或 `ACTION_MULTICAST(3)`，并配置泛洪向量（`bridge_port_vector` 上下文/`RDD_BRIDGE_CFG`/闭源 `rdd_bridge_flooding_cfg` 等价物）。**先做只读/单口实验**：把 miss 设 0/3 观察是否按 `bridge_port_vector` 泛洪；预期缺上下文时不会泛洪或全部丢弃——[待验证]。
4. **多口 vport/隔离**：确认 egress isolation（`egress_isolation_en`/map）默认 0 是否允许任意 vport→vport；若硬件需 forwarding matrix（stock `bridge_set_fw_elig_to_rdd` 走 `rdd_forwarding_matrix_cfg`），按源 vport 目标 vport 打开矩阵；**WAN0 当 LAN**：port0 当前已映射为 LAN0/vport1（BBID39→flow295→vport1，`main.c:3030-3031`），"WAN0 当 LAN"只需把它视作同一 bridge 成员即可，无需新 vport；**SFP**：`m3sfp0` 是 p200/p201 的 **EPON AE（US 侧）** 数据路径，映射 **vport0/WAN0**，出口走 `BBH_TX_WAN(id8)`/US flow0（`xrdp_m3_sfp_dp.c:4-36`），**不是** LAN DS 出口，故 LAN↔SFP 的硬件转发不能复用 LAN vport 的 DS TX_FLOW/TC_TO_QUEUE 路径，需单列设计（US 侧 flow/NATC 或改走 XLMAC），不列入 M1 最小范围。<br>**风险点**：vport 编号 0..63，以现状 LAN0..LAN4=1..5、SFP/WAN0=0 为准。
5. **VLAN/bridge-and-vlan 方法**：M8 当前 `vid=0, method=0`，适合无 VLAN 的 flat bridge（`br-lan` 默认）；若启用 VLAN-aware bridge（`bridge vlan_filtering 1`），需改 `bridge_and_vlan_lookup_method=1`（MAC+VID），ARL key 的 vid 用 `vid`（或 SVL 用 0），并配置 `VID`/VLAN aggregation；这是 M2 级别。
6. **回滚/开关**：参数一键关闭（`bridge_hash=0` 或 flush ARL + `vport_da_miss=TRAP`），模块退出清空 ARL 与 tracked。

**上线判据（板测）**：两个 LAN 口（或 LAN↔SFP）在同一 bridge，主机 A ping 主机 B：
- 首包（或学习前）进 CPU（reason 16/17 一次性）；ARL 出现 A/B 两个 SA 与 DA；
- 后续 ping：`xrdp_m3` RX#/IRQ/ring0 无增量（或仅 1 次），对端口计数增长；
- **跨 vport**：目的 vport 必须 ≠ 源 vport；若仍 trap，则查 ARL 的 `da_match_action_fwd` 与 vport 值、以及是否需要 forwarding matrix/isolation。

### 3.3 L3/L4 flow offload 最小方案（M8，中期）

**定位**：stock 能力真实，但 M8 缺少 `rdpa` 控制面；需要自写 flow 管理（从 fw4/nft flowtable 或 conntrack 事件触发）。

**两阶段验证（先只读/最小，再扩展）**：
- **Phase A（只读/开关验证，零风险）**：
  1. `ffc=1` 单独打开（当前已有参数）：读回 SYS_CONF byte4 bit7=1；确认 RX/TX 仍正常（p201 回归）；观察 `RX#`、IRQ 是否变化。目的：验证 full flow cache 位本身不破坏数据面，且看是否会改变未命中包的行为（可能仍 drop/trap，取决于 default flow context）。**[已证现状]** 当前 `ffc=0`；stock 默认 1。
  2. 读 NATC 表状态：`drv_natc_key_entry_get`/`drv_natc_result_entry_get` 探测 32k×(2 表) 起始/尾部项；读 `RDD_NAT_CACHE_CFG` 表（`rdd_init.c:1291`）确认表使能位/aging 配置。
  3. 读 `RDD_IC_CFG_TABLE`（`RDD_TCAM_IC_CFG_TABLE_ADDRESS_ARR`）与 `RDD_NAT_CACHE_CFG` 的使能位；确认 `ip_class` 模块是否被 default flow context 的 `forw_mode` 触发。
- **Phase B（单条 flow 写入实验）**：
  1. 构造一条已建立连接（如 LAN 主机 192.168.1.100:12345 → WAN 8.8.8.8:443，经 NAT → 源端口 54321）的 NATC key（16B，字段布局按 `rdd_ip_class_key_entry_compose`，含 `ingress_if`→vport 重映射）与 result（`rdd_ip_class_result_entry_compose`：`to_lan=0`、`fwd_action=forward`、`actions_vector` 含 NAT_US、`nat_ip`/`nat_port`、`tx_flow`/queue/egress port、checksum delta、L2 头 30B）。写 `drv_natc_key_result_entry_add(dir, key, result, &idx)`；先用 **inspect/只读验证**：`drv_natc_key_entry_get`/`get_result` 读回一致，`drv_natc_entry_counters_get` 观察命中计数。
  2. 触发路径（关键未知）：在默认 flow context 或 TCAM rule 上把该流导到 NATC 模块；stock 的 `RX_DEFAULT_FLOW`/`RDD_IC_CONTEXT` 含 `forw_mode`（flow/pkt based）与 `action` 字段（`rdd_defs.h:383-398`），但具体如何让"进入分类链第 5 步 NATC"需要核对 `rdd_ic_context_t` 在 default flow 中的编码与 `rdd_common.c:238-263`（`rdd_tcam_ic_result_entry_compose` 复用为 default flow 编码）；[待验证] `forw_mode=flow_based` 是否即触发 full flow cache→NATC 查询。
  3. 反向（DS）流同样写 US/DS 对应表（`info->key.dir` 决定表号：`rdpa_ip_class_ex.c:99,109` 用 `RDD_NATC_TABLE_SIZE_PER_DIRECTION` 区分 DS/US）。
  4. 回收：按 conntrack destroy/aging 调 `drv_natc_entry_delete(tbl, idx, 1)`；计数器/表项复用需注意 bucket 冲突（8 bins）。
- **参数化最小字段清单（建议新增 module param/调试接口）**：
  - key：`src_ip`、`dst_ip`、`src_port`、`dst_port`、`proto`、`ingress_if/vport`、`dir`（US/DS 表）
  - result：`fwd_action`（to_lan/forward）、`actions_vector`（NAT_US/NAT_DS，必要时 TTL/DSCP）、`nat_ip`、`nat_port`、`tx_flow`、`queue`、`physical_egress_port`、`l2_offset/size/tags + l2_header[30]`、`ip/l4_checksum_delta`、`cpu_reason`（trap 时用）
  - 写入顺序：1) 确认 `natc_init` 完成（表已建）；2) `ffc=1`；3) 设置该流 vport 的 `bridge_and_vlan`/vport 配置（路由/NAT 不走 bridge，需要 `forw_mode=flow_based` 与对应 default flow context）；4) `drv_natc_key_result_entry_add`；5) 读回校验；6) 观测 `hit_cnt`/RX#；7) 清理时 `drv_natc_entry_delete`。
  - **flow2port / 出口映射**：`tx_flow` 若在 US 走 BBH_TX WAN，必须写入 `BBH_TX_WAN_CONFIGURATIONS.flow2port`（`ag_drv_bbh_tx_wan_configurations_flow2port_set(BBH_TX_WAN_ID, data, gem_flow, 1)`，`data=gem_port|(calc_crc<<16)|(encrpt<<17)`；[已证] `rdpa_gem_ex.c:175-185`、`rdpa_llid_ex.c:105`；M8 侧 WAN 端口映射/flow 表需另配，见 `M8-sfp-datapath-recon.md`）；DS 出 LAN 则用 flow result 的 egress vport/`l2_header`/`tx_flow` 回到对应 LAN BBH_TX 端口。
- **明确限制**：
  - M8 没有 `rdpa` 路由/NAT 控制面；flow 安装要么自建（从 nftables/conntrack 同步），要么只做验证原型；
  - `natc_init()` 在 M8 的 `gen-src` 中已调用，**但 M8 使用 `xrdp` 内编译的 rdd，未经 `rdpa` 对象初始化 `rdd_ip_class` 模块的 TCAM/IC 上下文**；触发查表所需的 IC/default-flow 配置是否缺失，是最大未知点；
  - `rdd_ic_context.cfg` 在 stock 中有 `#ifndef XRDP` 分支保护，M8 的 gen-src 是否包含这些代码需核对编译宏（M8 未定义 XRDP？[待验证]，见 §3.4）。

### 3.4 风险与未知点清单

| 编号 | 未知点 | 影响 | 下一步 |
|---|---|---|---|
| U1 | 未知 DA 泛洪是否必须依赖闭源 `rdd_bridge_flooding_cfg`/`bridge_port_vector` 上下文；仅设 `da_miss_action=ACTION_MULTICAST` 是否足够 | L2 泛洪能否硬加速 | 只读实验 E2；必要时反汇编闭源 rdd 对象或查 `RDD_BRIDGE_*` 自动生成表 |
| U2 | 跨 vport 单播 FWD 是否需要 `rdd_forwarding_matrix_cfg`/egress isolation 置位 | 多口桥接能否成立 | 实验 E3 |
| U3 | ARL aging 位硬件清 0 的时机/极性 | 老化与 keep 设计 | 读 `rdd_mac_entry_aging_set` 闭源实现或实验：写入后触发命中，再读 `drv_hash_get_aging` |
| U4 | `ffc=1` 对未命中包的行为（drop 还是 host trap）与是否需要 IC/default context 配套 | L3 路径可行性 | 实验 E1（只读/开关） |
| U5 | M8 当前 default flow context（`def_flow_action=1`）是否会把包送入 NATC 查询 | L3 触发路径 | 实验 E4（结合 `forw_mode`/IC context 写入） |
| U6 | `#ifndef XRDP` 在 M8 编译宏下是否生效；`rdd_ic_context_cfg` 等是否缺失 | stock flow 代码可复用性 | 核对 `port/xrdp/Makefile` 编译宏 + `gen-src` 中相关函数 |
| U7 | M8 的 `xrdp_m3_sa_flush_all_once` 索引映射与 ARL base 是否非 0 | 清表正确性（可能误删） | 只读读 `HASH_TABLE_ARL` base 或查 `drv_hash_init` 分配；现有 diag 回读验证 |
| U8 | `vport_bridge_method` 传 1（MAC+VID）时 ARL key 的 VID 来源（packet VID/outer VID/WAN VID） | VLAN bridge | 查 `rdd_bridge.c`/`rdpa_bridge_ex.c:129-187` 中 `aggregation_mode/extension_entry` 逻辑 + 实验 |

---

## 4. 下步建议（含 5 个上板实验）

### 4.1 优先级建议
1. **P0（先做，1 个驱动批次）**：**L2 硬件桥 M1**——host SA + CPU 学习 + ARL/老化/keep + 回滚；未知 DA 维持 TRAP（上 CPU）。目标：LAN↔LAN（vport1..vport5）已知单播走硬件（SFP=vport0 属 US/EPON AE 路径，不在 M1 最小范围，见 §7.4）；用现有 `main.c` 的 `arl_*`/`vport_*` 参数与新增 1–2 个参完成，不动内核/fw4。**验证跨 vport**（U2）：先补 §7.2 的 DS `TC_TO_QUEUE`/`PBIT_TO_QUEUE` 写入，再跑 p205（if14↔if20）+ `various[80/81]` 判据。
2. **P1（中期）**：**L3 flow 原型**——只读/开关先验证 `ffc`、NATC 表可读写、命中计数；再做单条 UDP/TCP flow 的手工安装与命中实验（需要把 flow 触发路径打通，可能需理解 IC/default flow context 与 `forw_mode`）。
3. **P2（仅当 P0/P1 达标后）**：与内核 FDB/flowtable 集成（bridge notifier/switchdev、`ndo_setup_tc(TC_SETUP_FT)` 或 conntrack 事件转发），以及泛洪/VLAN/组播。

### 4.2 待验证实验（上板，后续里程碑；当前只读调研不执行）
> 说明：实验均以"可回滚参数/冷启"为原则；不在此轮执行。

- **E1（零风险只读/开关）：`ffc=1` 安全性 + 读回**
  - 现状：`ffc=0`（`M8-xrdp-data-plane.md` 参数与 `main.c:271`）。
  - 做法：p201 基线 + `ffc=1`，冷启；读 stage3 打印的 core4 SYS_CONF 回读（byte4 bit7=1）与 `xrdp_m3_apply_ffc` 日志；观察 `diag_all`/IRQ/RX#/ping/TX 测试。
  - 预期：不破坏 RX/TX；未命中包行为可能仍不变（由 default flow context 决定）。判据：RX/TX 测试通过 + 无新增 drop/Oops + 读回位=1。
  - 证据位：`main.c:10766-10790`、`rdd_common.c:107-112`、`auto.h:6549-6552`。
- **E2（只读/小改）：未知 DA 泛洪探测**
  - 做法：在 `vport_da_miss` 允许值内改 `ACTION_FORWARD(0=rdd_action FORWARD)` 或 `ACTION_MULTICAST(3)` 的对应值（注意 M8 `vport_da_miss` 参数映射的枚举是 `rdd_action` 还是 `rdpa_forward_action`，需先确认 `main.c` 中该参数用法）；从 LAN1 发未知单播 DA，观察是否从其他桥口发出；同时读 `RDD_BRIDGE_CFG`/bridge hash 的 `port_isolation_map` 与 `bridge_port_vector` 相关寄存器/上下文。
  - 预期（若闭源泛洪向量未被设置）：可能丢弃/仍 trap/仅按单 vport 转出；若成功：其他口计数增长、RX# 为 0。
  - 回滚：恢复默认 `TRAP`。
- **E3（核心验证）：跨 vport 单播硬件转发**
  - 做法：静态写三组 ARL：LAN1 侧 host MAC→vport2（或按实际 flow_map）、LAN2 侧 host MAC→vport3，并对目的 MAC 项 `da_action=0`；两主机同网段互 ping；观察两口的 RX#/IRQ 与 vport 计数；可选：在源 vport 上 `vport_bridge_method=1` 对照。
  - 预期：首包（未知 SA/DA）trap 一次；学习/写入后 ping 不进 CPU、目的口计数增长。若失败：查 ARL `vport` 是否指向目的 vport、是否需要 forwarding matrix（U2）。
  - 判据：`RX#` 0（稳态）、`diag_arl` 两项 `valid=1`、对端口 tx/rx 计数增量。
- **E4（L3 只读）：NATC/IC 表可观测性**
  - 做法：不写 flow；在 diag 中读 `RDD_NAT_CACHE_CFG` 表（`rdd_init.c:1291` 对齐的 `RDD_NAT_CACHE_CFG_ADDRESS_ARR`）、`RDD_IC_CFG_TABLE` 的使能位、`drv_natc_key_entry_get` 抽样 0/32767 号表项（应无效）、`drv_natc_entry_counters_get` 全 0。可选：`ffc=1` 后重复。
  - 预期：表有效项=0、counter=0、IC cfg 默认值可读；用于后续 flow 写入对照。
- **E5（L3 触发路径）：default-flow/`forw_mode` 或 TCAM 规则 + NATC 单条 flow**
  - 做法（先后顺序建议）：① 明确 `rdd_ic_context_t.forw_mode` 编码（`rdd_defs.h:383-398` + `rdd_tcam_ic_result_entry_compose`/`rdd_ic_result_entry_compose` 的实现）并核对 `gen-src` 里 `RDD_RX_DEFAULT_FLOW` 的 default context 是否含该字段；② 构造 1 条 UDP flow（LAN→WAN NAT）写入 NATC DS 表（`drv_natc_key_result_entry_add`）；③ 在 RX flow 的 default context（`def_flow_action=1` forward）或某条 TCAM 规则上设置 `forw_mode=flow_based` 尝试触发 NATC 查询；④ 读 `drv_natc_entry_counters_get` 是否增长、包是否按 flow 的 egress/NAT 动作发出。
  - 预期：若触发路径正确，命中计数增长、CPU RX# 为 0、WAN 侧发出 NAT 后源 IP/端口正确；若计数不增长，说明触发缺口在 IC/default context（U5），需系统梳理 stock 的 flow-based 默认上下文配置（`rdd_init.c:1076-1098` 一列 `tcam_ic_flow_*` 模块以及 `rdpa_port_ex.c:232-298,578` 的 default flow 上下文写法）。
  - 回滚：删除 NATC 项、清 `ffc=0`、恢复 `def_flow_action=2`。
- **E6（可选，M1 必做前置）：内核 bridge FDB 同步/学习状态回读**
  - 做法：实现一个只读 diag：对 `br-lan` 的每个 `brif` 读 `dev->dev_addr` 并打印是否已在 ARL（`drv_hash_find`）；冷启后等 ping 学习完，对比 `brctl showmacs br-lan` 与 ARL 表；同时观测 `arl_learn=1` 学习路径与内核 FDB 的差异。
  - 预期：能清晰说明哪些 MAC 已进 ARL、是否全部来自 CPU trap 学习；为 M1 选择"notifier/扫描同步"还是"纯学习"提供数据。

---

## 5. 证据索引（10 条，便于复核）

1. `port/xrdp/gen-src/rdp_subsystem/fw_binary_auto.c:43-49` — 5 镜像/core 映射（core0..3=fw0..3、core4..15=fw4）。
2. `CFE-0034-source/sdkroot/rdp/projects/PON_6858/firmware_bin/fw_binary_auto.c:43-49` + `runner_fw_0..4.c` 与 M8 `port/xrdp/gen-src/rdp_subsystem/runner_fw_0..4.c` `cmp` 相同 — stock 与 M8 微码逐字节一致。
3. `port/xrdp/gen-src/rdd/rdd_runner_4_labels.h:14-16,46,62,67` — fw_4 数据面 NAT/TCAM/动作/processing 标签。
4. `port/xrdp/gen-src/rdp_subsystem/data_path_init.c:2515-2521,722-765,1673-1758,2344` — `_CFE_` 屏蔽 natc/hash 初始化；ARL/bridge hash 表结构；NATC 2×32k 配置；TCAM 仅 invalidate。
5. `port/xrdp/gen-src/rdd/rdd_bridge.c:91-119` — stock/M8 默认 vport 配置（SA/DA lookup en=1、miss=ACTION_TRAP、method=0、ingress filter profile 0x3f）。
6. `port/rdpa-core/rdd/rdd_data_structures_auto.h:11860-11935` — ARL key/result 字段与位偏移（含 `da_match_action_fwd`、`vport`、`sa_match_action`）；`:8186-8191` `rdd_action` 枚举；`:6549-6552` `FULL_FLOW_CACHE_MODE`=byte4 bit7。
7. `port/rdpa-core/rdd/rdd_init.c:1076-1086,1198-1256,1281-1298` — 分类链（NATC 第 5 步）、bridge 模块（US/DS/LS）与 DA miss 泛洪上下文、`ip_flow` NATC 模块绑定。
8. `port/rdpa-core/rdpa/rdpa_ip_class_ex.c:377-429` + `port/rdpa-core/rdd/rdd_ip_class.c:132-245` — stock flow 安装：key/result 组包 → `drv_natc_key_result_entry_add`；flow cache context 字段清单。
9. `kernel-4.1.45/bcmdrivers/opensource/net/bridge/impl1/br_fp.c:100-165,197-257,291-340` + `vendor/broadcom-sdk/rdp/drivers/rdpa/rdp/rdpa_bridge_ex.c:129-187,691+,900-920` — stock L2 FDB 同步（add/del/age）与 bridge 配置（svl/802.1d/auto_forward）。
10. `port/rdpa-core/rdp_subsystem/rdp_drv_hash.c:481,611,700-716` + `port/rdpa-core/rdp_subsystem/rdp_drv_natc.h:80-94` + `port/rdpa-core/rdd/rdd_tcam_ic.c:1254-1268` — aging 位与 hash/NATC/IC 可观测 API。

> 补充常引：`docs/plans/M8-dp3b-results.md:223-248`（p188d2：静态 SA+DA 命中 FWD、RX# 0、reason16 对照）、`docs/plans/M8-WRAPUP.md:14,40`（DP3b 闭环摘要）、`port/xrdp/xrdp_m3_probe_main.c:3029-3045`（5 LAN flow/vport 映射）、`:3341-3353`（ARL ext 组包）、`:3100-3165`（vport bridge hash 写入）、`:3811-3980`（CPU 学习）、`:4291-4410`（init_flow_vport）。

---

## 6. 参考文档

- `docs/plans/M8-xrdp-data-plane.md`、`M8-dp3-design.md`、`M8-dp3b-design.md`、`M8-dp3b-results.md`、`M8-dp4-results.md`、`M8-WRAPUP.md`
- `docs/plans/M8-hwaccel-openwrt.md`（OpenWrt/内核接入面）、`docs/plans/M8-hwaccel-recon-crysister.md`（crysister 6856 参考）
- `docs/plans/M8-sfp-datapath-recon.md`（SFP 路径 vport/flow 映射，如 vport0/vport1 相关行）
- `port/rdpa-core` 下 `rdd`/`rdp_subsystem` 源文件（正文中已逐条标注 file:line）

---

### 附：本文结论的"确定度"一览
- [已证] 微码一致性、core 映射、表结构初始化（ARL 1024、bridge_and_vlan 64/engine、NATC 2×32k/16B/64B、ffc 位、`_CFE_` 屏蔽）、vport 默认值、stock flow 安装路径、stock FDB 同步路径、aging 位 host 侧操作、可观测 API 名称。
- [推断] hw hit 清 aging 位；`forw_mode=flow_based` 与 full flow cache/NATC 查询的关系；forwarding matrix 对跨 vport 转发的必要性。
- [待验证] 未知 DA 泛洪闭源实现与最小触发条件、多口桥接、`ffc=1` 行为、NATC 触发链路、`#ifndef XRDP` 影响、`sa_flush` 索引映射。

---

## 7. 追加（p204 后 E3b 根因剖析，2026-12-31）

### 7.1 跨 vport 硬件 FWD 失败根因：DS 出口 `TX_FLOW_TABLE[vport].qos_table_ptr=64`（drop 表）[已证代码路径 + 强推断为 p204 现象成因]

- stock `rdd_qos_mapper_init()`（`port/rdpa-core/rdd/rdd_qos_mapper.c:45-74`）在 `data_path_init() → _data_path_init(dpi_params,0) → runner_init(0) → rdd_data_structures_init(is_basic=0)`（`port/xrdp/gen-src/rdp_subsystem/data_path_init.c:2547-2577,1234`；`rdd_init.c:970-1010`）时执行：
  - 把 `TC_TO_QUEUE_TABLE`、`PBIT_TO_QUEUE_TABLE` 全部表（0..63，每表 8 项）写 `g_drop_q`；
  - 把全部 `TX_FLOW_TABLE[0..319].qos_table_ptr` 置 **64（INVALID/UNASSIGNED；`rdd_qos_mapper.h:13-29` MAX_TABLES=64, INVALID=65）**。
- 之后必须由 host 调 `rdd_tc_to_queue_entry_set(vport, rdpa_dir_ds, &size, tc, qm_q)` / `rdd_pbit_to_queue_entry_set(vport, rdpa_dir_ds, pbit, qm_q)` 才会分配表 0..31 并回写 `TX_FLOW_TABLE[0x100|vport].qos_table_ptr`（`rdd_qos_mapper.c:115-220`；`PORT_OR_WAN_FLOW_TO_TX_FLOW(vport, ds)=0x100|vport`，`rdd_common.h:36-39`）。stock 由 RDPA 对象层调用（`rdpa_tc_to_queue_ex.c:91,241`、`rdpa_pbit_to_queue_ex.c:78`）。
- M8 驱动只在 `xrdp_m3_tx_port_setup_one()`（`port/xrdp/xrdp_m3_probe_main.c:2265-2330`）做 `rdd_set_queue_enable(qm_q,1)` + `rdd_tx_flow_enable(port+1, ds, 1)` + `rdd_basic_scheduler_cfg/queue_cfg`；**全驱动无 DS 的 tc_to_queue/pbit_to_queue 调用**（grep 唯一命中 `xrdp_m3_sfp_dp.c:410`，是 US flow0）→ 硬件 FWD 包在 DS egress 查到 `qos_table_ptr=64` → 映射到 drop 队列 → 静默丢弃（p204 B3：if14/vport1→if20/vport2，0 帧且无 trap，与"出口静默丢"一致；p204b0 `bridge_iso_map=0` 仍 0 帧排除 isolation）。
- CPU TX 路径不受影响（`desc.first_level_q=txp[port].qm_q`，不走 TX_FLOW/TC_TO_QUEUE），故 M8 单播 CPU 发包正常。
- p204 B1（if20/vport2→if27）的 ARL egress 是 **vport0**（if27/00:16:31:f0:79:8d 在 ARL 中 vport=0，即 SFP/EPON AE/WAN0）；`nd_lport_mask=0x13` 只启用 port0/1/4 → vport1/2/5 的 DS TX_FLOW，vport0 什么都没有 → 回 CPU（r16），属 M1 范围外。B2（if27→if20）同理。

### 7.2 p205 最小写入（驱动侧，约 10 行）

在 `xrdp_m3_tx_port_setup_one()` 的 `rdd_set_queue_enable(qm_q,1)` 之后加入（`#include "rdd_qos_mapper.h"`，需确认 `#include` 路径）：

```c
for (tc = 0; tc < 8; tc++) {
    uint8_t sz = 0;
    rdd_tc_to_queue_entry_set(port + 1, rdpa_dir_ds, &sz, tc, txp[port].qm_q);
}
for (pbit = 0; pbit < 8; pbit++)
    rdd_pbit_to_queue_entry_set(port + 1, rdpa_dir_ds, pbit, txp[port].qm_q);
```

- 只作用于已启用 lport（vport=port+1），不涉及 vport0/SFP；不新增模块参数即可回滚（把 `tx_port` 相关参数关闭或将 qos 表改回 drop）。
- 若加完仍丢，排查顺序：PBIT_TO_QUEUE 是否被 DS 动作选用（两表都配）；`rdd_basic_scheduler_cfg(ds, port, bbh=port)` 的 `#ifdef XRDP_BBH_PER_LAN_PORT` 映射 `rdpa_emac_to_bb_id_tx[port]`（`rdd_basic_scheduler.c:46-103`）；`rdd_basic_scheduler_queue_cfg` 写 DS TM 队列表索引 `qm_q-ds_start`（`:136-183`）；`rdd_set_queue_enable` 位图（`rdd_scheduling.c:215-230`）；`rdd_forwarding_matrix_cfg` 是否必要（闭源，`vendor/broadcom-sdk/rdp/drivers/rdd/rdp/rdd_stubs.h:43-50`）。

### 7.3 计数/可观测判据（M8 现成，无需改内核）

- `port/xrdp/xrdp_m3_probe_main.c:12075-12112`（`xrdp_m3_live_dump`）用 `drv_cntr_varios_counter_get(id,&v)` 打印 `various[0..95]` 非零项；名称表 `:11775-11830`；触发：`diag_dump`/`diag_all` 参数（`echo 1 > /sys/module/xrdp_m3/parameters/diag_dump`）。
- 相关计数器（`port/xrdp/gen-src/rdd/rdd_data_structures_auto.h:8070-8122`）：`COUNTER_INGRESS_ISOLATION_DROP=73`、`COUNTER_EGRESS_ISOLATION_DROP=74`、`COUNTER_DA_LKP_MISS_DROP=75`、`COUNTER_SA_LKP_MISS_DROP=76`、`COUNTER_BRIDGE_FW_ELIGABILITY_DROP=77`、`COUNTER_DA_LKP_MATCH_DROP=78`、`COUNTER_SA_LKP_MATCH_DROP=79`、`COUNTER_DROP_DISABLED_QUEUE=80`、`COUNTER_DROP_DISABLED_TX_FLOW=81`、`COUNTER_BRIDGE_FLOODING=84`。
- 判据：p205 改前/改后在 B3 双向打流前后各抓一次 `various` 快照 → 预期改后 `if14↔if20` ICMP 通、`if20` 收到、`m3lan0/1 rx` 不增、`Rx#` 不增、various[80]/[81] 不增；同时读回 `0x82241e00+0x100|vport` 的 TX_FLOW valid/`qos_table_ptr`（!=64）。

### 7.4 对 M1 范围的影响

- M1（L2 硬件桥）的最小可验证范围应设为 **LAN1..LAN5（vport1..vport5）之间的已知单播**，不包含 SFP（vport0/US 侧）。
- p188d2 的"同 vport FWD"并未覆盖 DS egress 出口；p204 的跨 vport 失败被本次定位为出口 qos 表缺失（而非 forwarding matrix 或 ARL 编码错误；ARL `ext` 编码已与 stock `map_rdd_arl_data_to_ext_ctx`（`rdd_bridge.c:322-359`）核对一致）。
