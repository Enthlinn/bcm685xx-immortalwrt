# M8 硬件加速 M2 调研：stock 6858 L3/L4 flow cache / NATC host 侧最小可触发路径

- 日期：2026-12-31
- 任务：`tree-0e595e7135bff284` / `m8hw-M2`（只读静态调研；不改代码、不构建、不上板）
- 范围：stock 6858 的 L3/L4 硬件转发（flow cache / NATC）host 侧最小可触发路径，作为 M2 实现依据。代码基线：`port/xrdp/xrdp_m3_probe_main.c`（M1 并发编辑中，行号以本文日期为准）、`port/xrdp/gen-src/`（xrdp 构建实际编译源）、`port/rdpa-core/`（GPL rdpa 参考源）、`vendor/broadcom-sdk/rdp/drivers/rdpa_gpl/`（头文件/枚举语义）、`port/owrt-test/logs/`（历史板测日志）。
- 唯一产物：本文件
- 标记约定：**[已确认]** = 有 file:line 或反汇编/日志直接证据；**[推断]** = 由已确认代码/寄存器语义推导；**[未知]** = 需上板或需进一步逆向/闭源确认
- 与同批文档分工：`docs/plans/M8-hwaccel-recon-stock.md`（stock RDD 能力/表结构总览，M1 阶段产物）；`docs/plans/M8-hwaccel-m1.md`（M1 L2 ARL 设计）；`docs/plans/M8-hwaccel-openwrt.md`（TC/switchdev 接入面）；本文只回答 **触发 M2 所需的最小 host 写入集合 + fw4 行为证据 + E1–E5 验证步骤**。

---

## 1. 结论摘要

1. **[已确认] M8 的 `data_path_init()` 已经把 NATC 引擎与表结构初始化好了**：`natc_init()` 建 DS/US 两张表（`tuple_lkp_ds_tbl=0` / `tuple_lkp_us_tbl=1`），每表 32K 项（`ddr_size_32k`），key 16B、总长 80B → result 64B（`total_length_bytes[total_len_80B]=80`，`key_len=16`），DDR 基址 `p_dpi_cfg->rdp_ddr_rnr_tables_base_virt`（DS key/res → US key/res 连续摆放），CRC32-high hash、8 bins/bucket、aging 32 ticks、`natc_enable=1`、`ddr_enable=1`，最后 `drv_natc_init()` 写 `RDD_NATC_TBL_CFG`/`RDD_NATC_CFG` 并清 DDR 表（`port/xrdp/gen-src/rdp_subsystem/data_path_init.c:1673-1772`；`rdp_drv_natc.c:47,700-751`；`rdd_ip_class.c:350-361`；`data_path_init.c:2517-2518`）。历史 M8 日志已见 `bgw-rnr: init chain natc_init rc=0`（`port/owrt-test/logs/board-p185-console.log:210`、`board-p186-console.log:173`）。**即：NATC 表当前已存在并全零，缺的只是表项与"让 fw 去查它"的触发条件。**

2. **[已确认] M8 保留的 stock 微码 fw_4 本身带完整的 flow-based 分类 + NATC/TCAM 查表代码**（fw_4 载于 core4..15，`rdd_map_auto.c:38-42`、`rdd_map_auto.h:38-58`；`fw_binary_auto.c:38-48`）：
   - `image_4_processing_wakeup_request = 0x17E4`（`rdd_runner_4_labels.h:7-8`）在 `0x17F4` 读 `LD.B [0x1B6C]`（`RDD_SYSTEM_CONFIGURATION` byte4，含 `full_flow_cache_mode` bit7，`auto.h:6549-6552`），在 `0x18A4` 读 `LD.B [0x1B6D]`（`RDD_FORCE_IC_IP_FLOW`，`auto.h:6568-6579`；gen-src 内无人写、默认 0）：
     - `==0` → `0x18B0 JMP 0x29B4` → **NATC 查表路径**（`0x2A0C: natc_lkp.sync r14, r21`）；
     - `!=0` → `0x18BC JMP 0x2CB8` → **TCAM IC IP flow 查表路径**（`0x2D04: tcam_lkp.sync r20, r19, r15`）。
   - NATC 结果判定：`0x2A18 LD.W r20,[r21]`（result 前 4B 控制字 `natc_control`）；`0x2A20 BCLR r20,30,...`（**bit30 = hit**，清零则走 miss/二次查）；hit 时 `0x2A90-0x2B00` 把 result 64B + key 16B 用 DMA 回写进 NATC DDR 表（基址取自 runner 控制区 `0x1B00 + tbl*0x18` = `RDD_NATC_TBL_CFG`：+0 key_addr、+8 res_addr、+16 miss_cache_enable，`auto.h:1545-1574`；`rdd_data_structures_auto.c:481-486` image_4=0x1b00）。
   - fw_4 的第二个 NATC 查表在 `0x3610`（由 `0x12C4/0x12D0` 跳入 `0x35DC`；对应 `image_4_action_default`/`image_4_action_vlan_iptv` → VLAN-action 类表项，key 见 §3.2）。
   - **结论：不需要自研 6858 微码就能做 L3 flow cache 查表**；需要的是 host 配表 + 让流量进入 processing runner 管线。

3. **[已确认] 触发 fw4 走"flow-based → NATC"的三个必配条件**（缺一不可）：
   - (a) **`SYSTEM_CONFIGURATION.full_flow_cache_mode = 1`**：写 runner 控制区 `core+0x1b68` byte4 bit7（image_4 控制区地址 `RDD_SYSTEM_CONFIGURATION_ADDRESS_ARR`={INVALID×4, 0x1b68×12}，`rdd_data_structures_auto.c:3956-3975`；宏见 `auto.h:6549-6552`；GPL 写函数 `rdd_full_flow_cache_cfg()`，`rdd_common.c:107-112`）。M8 已有 `ffc` 模块参数（`xrdp_m3_probe_main.c:269-271`）与 `xrdp_m3_apply_ffc()`（`:11090`，在 `run_stage3` 的 `data_path_init` 之后调用 `:11291`）——但注意 `xrdp_m3_apply_ffc` 是直接 ioremap + `writeb` 到 `base+0x1b6c` 的**手写版**，与 `rdd_full_flow_cache_cfg` 等价（这一点需与 M2 实现确认，或改用 GPL 函数）。
   - (b) **入口流上下文必须 `flow_based_forward=1`**：fw 拿到 16B `RDD_RULE_BASED_CONTEXT_ENTRY_DTS` 后，`flow_based_forward` 位（**byte1 bit0**，`auto.h:10534-10537`）决定是否进入流分类；它由 `rdd_ic_context_t.forw_mode == rdpa_forwarding_mode_flow` 产生（`rdd_ic_common.c:45-48`；`rdd_defs.h:399-400`）。M8 当前 `def_flow` 用 `rdd_ic_context_t dctx = {action=..., trap_reason=..., policer=-1, cntr_id=...}`，`forw_mode` 未赋值（0 = `rdpa_forwarding_mode_pkt`，`rdpa_types.h:169-171`）→ **当前默认流是 packet-based，fw 不会做 NATC 查表**（`xrdp_m3_probe_main.c:4646-4687`、`:207-213`）。
   - (c) **包必须被送进 processing runner（core4..15 / image_4）并由其处理**：stock 由 BBH RX / CPU TX → dispatcher_reorder（group 0 = processing，`data_path_init.c:1568-1573`；VIQ/群组配置 `:1610-1655`）→ `PROCESSING_QUEUE_DYNAMIC_MNG_TABLE`（`auto.h:6359-6370`，地址 `0x1a88`，`rdd_runner_defs_auto.h:1037`）→ `image_4_processing_wakeup_request`。M8 现状是 **BBH RX trap 到 host CPU ring**（`M8-xrdp-data-plane.md:306,310`：p140/p141 RX 全为 reason=16），RX 是否/如何分流给 processing runner 是 M2 最大的未知点（见 §6 U1/U2）。

4. **[已确认] NATC 表项的 host 写入 API 完整、且都在 M8 已链接的 GPL 代码里**（无需 `rdpa_core_probe`）：
   - `rdd_ip_class_key_entry_compose(rdpa_ip_flow_key_t *key, uint8_t key[16], uint8_t vport)`（`port/xrdp/gen-src/rdd/rdd_tuple_lkp.c:87-121`）
   - `rdd_ip_class_result_entry_compose(rdd_fc_context_t *ctx, uint8_t res[64], rdpa_traffic_dir dir)`（`rdd_ip_class.c:137-245`）
   - `drv_natc_key_result_entry_add(uint8_t tbl_idx, uint8_t *key, uint8_t *res, uint32_t *entry_idx)`（`rdp_drv_natc.c:574-581`，内部 `:508-573` 做 hash+空槽查找+写 key/res+清第 8 槽 miss 项）
   - 读/删/计数：`drv_natc_key_entry_get`（`:333-357`）、`drv_natc_result_entry_get`（`:420-437`）、`drv_natc_key_idx_get`（`:407-418`）、`drv_natc_entry_counters_get`（`:439-480`）、`drv_natc_entry_delete`（`:582-620`）；原型 `rdp_drv_natc.h:55-95`。
   - **表选择**：DS 方向（WAN→LAN）→ `tuple_lkp_ds_tbl`(0)，US 方向（LAN→WAN）→ `tuple_lkp_us_tbl`(1)（`rdpa_ip_class_ex.c:96-99`；`rdpa_ip_class_ex.c:424` 用 `info->key.dir` 作 tbl_idx）。**VLAN-action 表项**另用 `RDD_RULE_BASED_NATC_KEY_ENTRY_DTS` 填 `tuple_lkp_ds_tbl`（`rdpa_ingress_class_ex.c:280-293,495-578`）。两者 key 格式不同，user flow 的 `sub_table_id` 为 0，读回时 `sub_tbl_id!=0` 的行被 `rdpa_ip_class_ex.c:109-114` 当成无此项。

5. **[已确认] 最小 IPv4 LAN→WAN（US，无 NAT 仅路由转发）flow 的字段集合**：
   - key（16B）：`dst_ip/src_ip`（IPv4 原值）、`src_port/dst_port`、`protocol`、`key_extend=ip_family`（IPv4）、`valid=1`、`vport`=入口 LAN vport；`sub_table_id=0`（`rdd_tuple_lkp.c:96-117`）。
   - result（64B = 4B `natc_control`(fw 写 hit 位) + 60B `RDD_FLOW_CACHE_CONTEXT_ENTRY_DTS`）字段见 §3.3：至少 `fwd_action`（`RDD_FC_FWD_ACTION_CPU=0` 表示正常前转；`DROP=1` 表示丢弃；`rdd_defs.h:170-172`）、`actions_vector`（必须含 `rdpa_fc_action_forward` → 编码成 `ACTION_ID_TRAP(bit0)`；`rdd_ip_class.c:39-42`、`rdpa_ip_class_basic.h:43-57,65`）、`to_lan`、`tx_flow`、`traffic_class(queue)`、`physical_egress_port`、`qos_method`、`ip_version`、`l2_hdr_offset/l2_hdr_size/l2_hdr_number_of_tags/l2_header[30]`、`policer_id`、`drop_eligibility`；可选 NAT：`nat_ip`、`nat_port`、`ip_checksum_delta`、`l4_checksum_delta`、`actions_vector|=rdpa_fc_action_nat`；可选 TTL：`actions_vector|=rdpa_fc_action_ttl`。
   - 默认前转的 `fwd_action` 语义已由 stock `rdpa_ip_class.c:341-342,367-368` 确认：仅当 `result.action != rdpa_forward_action_forward` 时才写 `fwd_action`（映射 `rdpa_fwd_act2rdd_fc_fwd_act[]`），否则保持 0（`RDD_FC_FWD_ACTION_CPU=0`）。**[推断]** 即"forward → fwd_action=0 + forward 动作位"，具体 bit 组合是否还需 `actions_vector & ~forward`，建议直接复刻 stock `ip_class_attr_flow_add_ex`（`rdpa_ip_class_ex.c:377-429`）的最小字段。
   - 出口映射（stock）：`tx_flow = (dir==ds) ? vport(result.port) : (is_lan_or_wifi ? vport : wan_flow)`；`to_lan = (vport(result.port)==rdpa_if_wan0) ? 0 : 1`；`phy_egress_port = result.phy_port`（`rdd_egress_phy_t`: 0=eth_lan,1=eth_wan/gpon,2=dsl,3=wlan，`rdd_defs.h:238-246`）；`l2_hdr_offset = l2_header_offset + RDD_PACKET_HEADROOM_OFFSET`（`rdpa_ip_class_ex.c:594-606`）；对 US 方向 `rdpa_ip_class.c:317-320` 直接 `tx_flow = channel`（随 `_rdpa_egress_tm_wan_flow_queue_to_rdd` 返回的 EPON/G9991 channel 映射；LAN 方向则用 `_rdpa_egress_tm_lan_port_queue_to_rdd` 得 `priority=traffic_class`，`:299-306,388-395`）。

6. **[推断] 当前 M8 到"首条静态 flow 命中绕 CPU"的最近路径**（细节见 §5 E1–E5）：`ffc=1` → 把 LAN RX 流的默认上下文改成 `forw_mode=flow`（并保留合适的 trap/miss 动作）→ 写一条静态 NATC US 表项（minimal IPv4 无 NAT，`tx_flow`=LAN vport 1..5、`to_lan=1`，或先做 `to_lan=0` WAN 方向）→ 观察是否出现 `ip_flow_miss`/`flow` trap 或直接命中。**最大阻塞点不在 NATC 表本身，而在"RX 包如何被送到 processing runner"以及"命中后出口 TM 配置是否就位"**。

7. **推荐路线（M2 spike）**：
   - **路线 A（推荐，低风险、先证表与命中判定）**：不改 RX 分流，仅用 `ffc=1` + `def_flow` 上下文 `forw_mode=flow` 做"能力探测"：先用 CPU TX（`tx_test`）或已有 feed 路径把一帧送进 processing runner，验证 fw 走到 `0x2A0C natc_lkp`、hit 位/计数可读；若 CPU TX 路径已走 processing runner，则做完 A 就能直接观察到"手工 NATC 项命中"。
   - **路线 B（真正 LAN↔WAN 数据面，工作量高）**：在 A 成立后，配置 BBH RX→processing 的队列/VIQ 路由（group 0、VIQ 映射、`PROCESSING_QUEUE_DYNAMIC_MNG_TABLE`/`bbh_rx_cfg` 的 `normal_viq`/`excl_viq`），让 LAN/WAN RX 帧进入 processing runner，由默认流上下文 `forw_mode=flow` + NATC 命中完成 L3 转发；miss 时靠 fw 的 trap 路径上 CPU 建流。
   - **不建议**：现在就自研 6858 微码（stock fw_4 已含 NATC/TCAM 全部逻辑，自研只会在 M2 阶段引入不可控变量）。

8. **[未知，需重点确认] 三条决定 M2 可行性的关键未知**：
   - U1：BBH RX/G9991 侧把普通 LAN/WAN 帧分流到 processing runner 的 host 配置入口（stock 里 `rdpa` 的 `rdpa_emac`/`rdpa_g9991`/`bbh_rx` 路径；gen-src 只有 `bbh_rx_cfg`/`bbh_rx_init` 与 dispatcher VIQ 配置，是否有 M8 所需的最小寄存器集尚未逐项比对）。
   - U2：fw_4 进入 `0x17E4` 的请求来源与描述符格式（`0x17E4` 先 `LD.D r12,[r16+328]`、`ext r19,r12,9,18,0`=flow_index、`andis r0,r12,0x80000000` 判 bit31、`andis r0,r13,0x40000000` 判 bit30，再 `DMA_RD len=110`、`LD.H.ALT [r9+flow_index*2]` 读 `RX_FLOW_TABLE` 2B 项——是 host TX 描述符还是 BBH RX 描述符、`r9` 基址寄存器具体是哪个尚未定名）。
   - U3：fw 的 NATC lookup 如何选表（`sub_table_id` 位还是由请求中的 flow_index/方向隐式决定）；风控上要确认 DS/US 两张表与 `RDD_NATC_TBL_CFG` 的对应（fw 取 `[0x1b00 + tbl*0x18]`，tbl 计算来自请求字段）。

---

## 2. 触发条件与初始化链路

### 2.1 M8 已经跑过的初始化（[已确认]）

| 项 | 证据 |
|---|---|
| `run_stage3` → `data_path_init(&ctx.dpi)` | `port/xrdp/xrdp_m3_probe_main.c:11246`（run_stage3）、`:11280`（调用） |
| `_data_path_init` 调用链（fpm→qm→runner_init→bbh_rx→bbh_tx→sbpm→cnpl→dma_sdma→dispatcher_reorder→natc_init→rdp_hash_init→rdp_block_enable） | `port/xrdp/gen-src/rdp_subsystem/data_path_init.c:2477-2528` |
| `natc_init()`（2 表、32k、key16/res64、CRC32-high、8 bins、aging 32 ticks、`natc_enable=1`） | `data_path_init.c:1673-1772`；`rdp_drv_natc.c:47`（`total_length_bytes[2]=80`）；`rdd_ip_class.c:350-361`（`miss_cache_enable=1`、key/res size 与地址写入 `RDD_NATC_TBL_CFG`） |
| `drv_natc_init()` 写 `RDD_NATC_CFG`/`RDD_NATC_TBL_CFG` 并清 DDR 表 | `rdp_drv_natc.c:700-751`；`data_path_init.c:1763-1772` |
| `RDD_NATC_TBL_CFG` 地址：core4..15 = `0x1b00`（2×24B entry） | `rdd_data_structures_auto.c:481-486`；`rdd_data_structures_auto.h:1545-1587` |
| `RDD_NAT_CACHE_CFG`（hash 模式等）地址：core4..15 = `0x1be8` | `rdd_data_structures_auto.c:4176-4200` |
| 5 个 runner 镜像映射：core0..3=fw0..3，core4..15=fw4 | `rdd_map_auto.c:38-42`；`fw_binary_auto.c:38-48` |
| 历史 M8 日志 `init chain natc_init rc=0` | `port/owrt-test/logs/board-p185-console.log:210`；`board-p186-console.log:173` |

### 2.2 三个触发位（[已确认]）

| 触发项 | 位置 | 写者/默认 | 证据 |
|---|---|---|---|
| `full_flow_cache_mode` | runner 控制区 `+0x1b68` 的 **byte4 bit7**（fw 用 `LD.B [0x1B6C]`） | GPL `rdd_full_flow_cache_cfg(1)`；M8 `ffc=1` + `xrdp_m3_apply_ffc()`（ioremap `base+0x1b68`，`writeb(old|0x80, p+4)`）；**默认 0** | `auto.h:6549-6552`；`rdd_common.c:107-112`；`rdd_data_structures_auto.c:3956-3975`；`xrdp_m3_probe_main.c:269-271,11090,11291` |
| `flow_based_forward`（16B 规则/默认上下文） | `RDD_RULE_BASED_CONTEXT_ENTRY_DTS` **byte1 bit0** | `rdd_ic_context_t.forw_mode == rdpa_forwarding_mode_flow` → `rdd_ic_result_entry_compose()` | `auto.h:10534-10537`；`rdd_ic_common.c:45-48`；`rdd_defs.h:399-400`；`rdpa_types.h:169-171` |
| `FORCE_IC_IP_FLOW` | image_4 控制区 `+0x1b6d`（1B） | gen-src 无人写，**默认 0** → NATC 路径；非 0 → TCAM IC IP flow 路径 | `auto.h:6568-6579`；`rdd_data_structures_auto.c:3978-3997`；fw 反汇编 `0x18A4/0x18AC/0x18B0/0x18BC`（§3.1） |

### 2.3 入口上下文与 RX flow 表（[已确认]）

- `RDD_RX_FLOW_TABLE`（每 runner 320 项 × 2B，`RDD_RX_FLOW_ENTRY_DTS`）：byte0 = `{reserved:1, exception:1, flow_dest:1, virtual_port:5}`，byte1 = `cntr_id`（`auto.h:2615-2665`：`VIRTUAL_PORT` 宏在 byte0 bit3 起 5 位、`FLOW_DEST` bit2、`EXCEPTION` bit1、`CNTR_ID` 在 byte1）。GPL 写入口：`rdd_rx_flow_cfg(flow_index, flow_dest, vport, cntr_group)`（`rdd_common.c:127-156`），M8 在 `:4629` 对 5 条 LAN 流调用（`def_flow`/`xrdp_m3_flow_maps`，`xrdp_m3_probe_main.c:3047-3058`：flow 295/289/291/293/287 → vport 1..5，`FLOW_DEST_ETH_ID`）。
- 默认流上下文表（每 RX flow 一条 16B `RDD_RULE_BASED_CONTEXT_ENTRY_DTS`，DDR 地址写 `RDD_RX_FLOW_CONTEXT_DDR_ADDR_ADDRESS_ARR`，image_4 = `0x1a90`）：`rdd_rx_default_flow_init()` 分配 320×16B 并全置 drop（`rdd_common.c:208-231`）；`rdd_rx_default_flow_cfg(flow_index, ctx_index, ctx)` 写单条（`:233-257`）；M8 当前 `def_flow` 故意用 `action=2(host trap)`/`trap_reason=flow`、`forw_mode` 缺省 pkt（`xrdp_m3_probe_main.c:4646-4687`，注释 `:4646`）。
- 16B 上下文与 fw 的读取：fw `0x215C-0x21A0` 用 `[0x1a90]`（即 `RDD_RX_FLOW_CONTEXT_DDR_ADDR`）+ `flow_index*16` → `DMA_RD len=16` 到 `r16+0x180`；`image_4_processing_wakeup_request` 在 `0x1828` 读 `[r9 + flow_index*2]` 取 `RX_FLOW_TABLE` 项，解出 `vport`（`ext r18,r14,5,11,0`）与 `cntr_id`（`ext r15,r14,8,0,0`）——即**入口流索引 → vport + 默认上下文** 是 fw 的基本入口模型（[已确认] 反汇编）。

### 2.4 stock 对象模型到 RDD 的映射（便于对照）

- `rdpa_system.ip_class_method = rdpa_method_fc` 为默认（`rdpa_system.c:105`）；`system_post_init_ex()` 在该模式下调用 `rdd_full_flow_cache_cfg(1)`（`rdpa_system_ex.c:268-300`），同时 `rdpa_ip_class` 的 `post_init` 打开 3-tuple 与 `fc_bypass_mask`、DS 内部上下文 `RDPA_FC_DS_IC_RESULT_ID`（`rdpa_ip_class.c:476-512`，部分段落被 `#if !defined(XRDP)` 包住——xrdp 构建里由谁补这段 **[未知]**，见 U4）。
- `rdpa_ip_class` 流表对象：`ip_class_attr_flow_add_ex`（`rdpa_ip_class_ex.c:377-429`）→ `ip_class_prepare_rdd_ip_flow_params`（`rdpa_ip_class.c:287-440`）→ `rdd_ip_class_key_entry_compose` / `rdd_ip_class_result_entry_compose` / `drv_natc_key_result_entry_add`，**这条链就是 M2 host 侧要复刻的最小路径**。
- `rdpa_ip_class` 的 `flow_read`/`status_read`/`flow_stat_read` 给了读回方法：flow key/result（`rdpa_ip_class_ex.c:102-259`）、计数（`:448-483` → `drv_natc_entry_counters_get`）。
- M8 当前 `rdpa_core_probe` 未加载（rootfs 启动脚本仅加载 `bcm_support_probe`/`bdmf_probe`/`bcm_lport_phys`/`xrdp_m3_probe`；`docs/plans/M8-e4-image.md:31,36-40`、`M8-wan-wifi.md:44,46`；p140 无 `rdpa_core_probe`），xrdp_m3_probe.ko 的未解析符号里也没有 `rdpa_*`（`nm -u` 检索无输出）。所以 M2 **不能**靠 `rdpa_ip_class` 对象 API，只能直接调 `rdd_*`/`drv_natc_*`（都在 xrdp_m3_probe.ko 内，GPL）。

### 2.5 fw_4 `0x17E4` 入口反汇编（[已确认]，节选）

```
0x17E4  ld.d   r12,[r16+328]        ; wakeup params
0x17E8  ld.d   r10,[r16+320]
0x17F0  ext    r19,r12,9,18,0       ; flow_index = bits18..26 (9b)
0x17F4  ld.b   r3,[0x1B6C]          ; SYSTEM_CONFIGURATION byte4 (full_flow_cache_mode)
0x17F8  andis  r0,r12,0x80000000
0x17FC  bne.1  0x235C               ; host/CPU-origin branch (未完全解)
0x1800  st.h   r19,[r16+336]
0x1804  ext    r14,r13,27,0,0
0x1808  andis  r0,r13,0x40000000
0x180C  beq.2  0x23F8
0x1818  dma_rd.imm r8,r14,mode=2,len=110,flags=0x10
0x1828  ld.h.alt r14,[r9+r14]       ; RX_FLOW_TABLE[flow_index] (2B, r19=flow_index*2)
0x182C  ext    r15,r14,8,0,0        ; cntr_id
0x1830  ext    r18,r14,5,11,0       ; vport
...
0x18A4  ld.b   r8,[0x1B6D]          ; FORCE_IC_IP_FLOW
0x18AC  cbnz  r8,0x18BC             ; !=0 -> TCAM IC IP flow
0x18B0  jmp   0x29B4                ; ==0 -> NATC lookup
0x18BC  jmp   0x2CB8                ; TCAM lookup
```

NATC 例程（`0x29B4` 起，`natc_lkp` 在 `0x2A0C`）：

- 前段从 DMEM 取模板/构造 16B key 与 result 目的地址（`r14`=key、`r21`=result，`r19` 指向一张 3×half 的入口表：`[r19+0]`、`[r19+2]`、`[r19+4]`）；
- `0x2A0C natc_lkp.sync r14, r21`；
- `0x2A18 ld.w r20,[r21]` → `0x2A20 bclr r20,30,+17`（bit30 未置 → 跳 `0x2A64`，检查 `[0x23B8]`/二次 lookup；置位走 hit）；
- `0x2A70-0x2A78` 为二次 `natc_lkp.sync r14,r21`（key 补 `0x8028` 变体，`st.h r18,[r14+4]`）；
- hit 后：`0x2A90-0x2B00` 计算 `bin = (hash+7)&~7?`（`ext r19,r20,18,0,0` → add 7 → `ins ...,0`），按 `[0x1B00 + tbl*0x18]` 的 key/res 基址（`[r23]`/`[r23+8]`）加 `bin*16`/`bin*64`，`dma_wr.imm len=64`（result）、`dma_wr.imm len=16`（key），并写 `0x0129` 到 `[r16+r15]`；
- miss/其他分支：`0x2B10-0x2B7C` 写 `0x0129`/`0x010C`/`0x012E` 等等待码并跳 `0x2B98`/`0x29BC`；`0x2BD8` 之后读 `[0x1BB8]`（IPTV DDR 上下文）做 `dma_rd len=72`。完整控制流因 rnr-asm 对约 10% 操作码（0x00/0x04/0x0a/0xa7/0x50/0xe2）未验证，仅作行为证据不保证逐支精确。

---

## 3. NATC 表项：布局与最小 flow

### 3.1 表配置与寻址（[已确认]）

- 表 0 = DS，表 1 = US（`natc_tbl_idx_e`，`data_path_init.h:218-224`；`data_path_init.c:1691-1696`）。
- 每表 DDR 布局：key 表 `(8192+8) bins` × 16B；res 表 `(8192+8) bins` × 64B（`data_path_init.c:1707-1710,1738-1740`；`total_length_bytes[total_len_80B]` 在 `rdp_drv_natc.c:47` 为 80，`NATC_TABLE_KEY_16B=16`，`rdp_drv_natc_defs.h:33`）。
- runner 控表 `RDD_NATC_TBL_CFG`（core4..15 `0x1b00`，2×24B）：`+0/+4` key_addr_lo/hi、`+8/+12` res_addr_lo/hi、`+16` miss_cache_enable bit0、`+17` key_size、`+18` context_size（`rdd_data_structures_auto.h:1545-1574`；fw 反汇编取 `+0/+8/+16`，见 §2.5）。
- hash/表项布局：host 侧 CRC32 bit-by-bit + `hash_mode_crc32_high`（`rdp_drv_natc.c:276-320`），与 `natc_init` 的 `nat_hash_mode=hash_mode_crc32_high` 一致（`data_path_init.c:1688-1690`）。
- **miss 缓存保留位**：host 加项时跳过 `(hash_idx+depth)%8==0` 的槽，加项成功后删除同 hash 链第 8 槽中同 key 的 miss 缓存项（`rdp_drv_natc.c:380-385,548-559`）。**M2 不要绕过 `drv_natc_key_result_entry_add` 直接 memcpy DDR**，否则会丢这条 fw↔sw 竞争保护。

### 3.2 key 16B：`RDD_NAT_CACHE_LKP_ENTRY_DTS`（[已确认]）

`SWAPBYTES` 按 4B 字做字节序反转（`access_macros.h:124-131`），字段偏移宏在 `auto.h:11441-11562`：

| 字节 | 位 | 字段 | 说明 |
|---|---|---|---|
| 0 | 7 | `valid` | 必须 1（`rdd_tuple_lkp.c:113`） |
| 0-1 | 6.. | `zero_reserved` | 0 |
| 1 | 5..0 | `vport` | 入口 vport（LAN vport 1..5；由 `rdd_ip_class_key_entry_compose` 传入） |
| 2 | 7..4 | `dst_ip_3_0` | 0 |
| 2 | 3..1 | `sub_table_id` | user flow 为 0（VLAN-action 项为 1，`rdpa_ingress_class_ex.c:109-114` 用此区分） |
| 2 | 0 | `key_extend` | IP family（IPv4/IPv6 标志） |
| 3 | 7..0 | `protocol` | L4 proto（TCP/UDP/...） |
| 4-5 | | `src_port` | 16b |
| 6-7 | | `dst_port` | 16b |
| 8-11 | | `src_ip` | IPv4 原值；IPv6 用 `rdd_crc_ipv6_addr_calc` 的 CRC（`rdd_tuple_lkp.c:103-107`） |
| 12-15 | | `dst_ip` | 同上 |

VLAN-action 类项（`tuple_lkp_ds_tbl`，由 `rdpa_ic_rdd_port_action_cfg` 写）是另一种 key：`RDD_RULE_BASED_NATC_KEY_ENTRY_DTS`（valid=1、sub_table_id=1、port=vport、rule=ctx_idx；`rdpa_ingress_class_ex.c:280-293`）。M2 的普通 IP flow 不碰它。

### 3.3 result 64B：`natc_result_entry_t = {u32 natc_control; RDD_FLOW_CACHE_CONTEXT_ENTRY_DTS flow_cache_context(60B)}`（[已确认]）

结构见 `rdd_ip_class.c:29-36`；内容由 `rdd_ip_class_result_entry_compose()` 生成（`rdd_ip_class.c:137-245`）；字段偏移/位来自 `auto.h:9591-9850`（`FLOW_CACHE_CONTEXT_ENTRY_*`）：

| 字节 | 位 | 字段 | 来源 `rdd_fc_context_t` | 说明 |
|---|---|---|---|---|
| 0-3 | | `natc_control` | （fw 写） | **fw hit 标志 = bit30**（[推断] 由 fw `0x2A20/0x2A8C` 对 word0 bit30 的判定得出；host 不写） |
| 4 | 31 | `fwd_action` | `ctx->fwd_action` | `RDD_FC_FWD_ACTION_CPU=0` / `DROP=1`（`rdd_defs.h:170-172`）；stock 仅在 `result.action!=forward` 时非 0 |
| 4 | 30 | `service_queue_mode_miss_union` | `service_queue_enabled` | 仅当 `actions_vector` 无 `ACTION_ID_TRAP` 位时才写 |
| 4 | 27-29 | `cpu_reason` | `trap_reason - rdpa_cpu_rx_reason_udef_0` | 3b |
| 4 | 24-26 | `service_queue` | `service_queue_id` | 3b |
| 5 | 18-23 | `dscp_value` | `dscp_value` | 6b（F_OFFSET 18） |
| 5 | 16-17 | `ecn_value` | `ecn_value` | 2b |
| 6-7 | | `nat_port` | `nat_port` | 16b |
| 8-9 | | `ip_checksum_delta` | `ip_checksum_delta` | 16b |
| 10-11 | | `l4_checksum_delta` | `l4_checksum_delta` | 16b |
| 12-15 | | `nat_ip` | `nat_ip.addr.ipv4` | 32b |
| 16 | 28-31 | `physical_egress_port` | `phy_egress_port` | `rdd_egress_phy_t`: 0 LAN / 1 WAN(GPON) / 2 DSL / 3 WLAN |
| 17 | 23 | `ip_version` | `ip_version` | |
| 17 | 19-22 | `ssid` | `ssid` | |
| 17 | 18 | `qos_mapping_mode` | `qos_method` | |
| 17 | 16 | `cpu_queue` | `ctx->wfd...`/CPU | |
| 18 | 13-15 | `outer_vid_offset` | `ovid_offset` | |
| 19 | 7 | `overflow` | | |
| 19 | 5-6 | `outer_pbit_remap_action` | `opbit_action` | |
| 19 | 3-4 | `inner_pbit_remap_action` | `ipbit_action` | |
| 19 | 2 | `is_wfd` | | |
| 19 | 0-1 | `l2_header_number_of_tags` | `l2_hdr_number_of_tags` | |
| 20 | 24-31 | `l2_offset` | `l2_hdr_offset` | |
| 21 | 16-23 | `l2_size` | `l2_hdr_size - RDD_LAYER2_HEADER_MINIMUM_LENGTH` | |
| 22-23 | | `actions_vector` | 映射后的 `ACTION_ID_*` 位图（16b） | 见 §3.4 |
| 24 | 24-31 | `queue` | `traffic_class` | |
| 25 | 16-22 | `policer_id` | `policer_id` | |
| 26..55 | | `l2_header_0..29` | `l2_header[0..29]` | 30B 内联二层头（`rdd_ip_class.c:212-241` 逐字节拷贝） |
| 56.. | | `drop_eligibility_en/eligibility`、`cpu_params_union`、`egress_cpu_vport`、`tc`、`to_lan`、`tx_flow` | 见 `auto.h:9790-9835`；`TX_FLOW_OFFSET=59` | `to_lan`/`tx_flow` 是出口选择核心（`rdd_ip_class.c:158,176`） |

注意：上表字节偏移取自生成的 `_OFFSET` 宏（体系结构无关的 fw 布局）；`_compose` 在 LE 主机上以 `SWAPBYTES` 转换后 `memcpy`，因此**应直接调用 `rdd_ip_class_result_entry_compose`**，不要手工按 C struct 拼字节。

### 3.4 `actions_vector` 映射（[已确认]）

- `rdpa_fc_act_*`（`rdpa_ip_class_basic.h:43-57`）→ `ACTION_ID_*`（`auto.h:7938-7955`）由 `_map_rdpa_to_rdd_actions(src, dst, dir)` 完成（`rdd_ip_class.c:39-98`）：forward→`ACTION_ID_TRAP(bit0)`；policer→bit1；ttl→bit2；dscp_remark→bit4；nat→(DS bit5/ US bit10)；gre_remark→bit6；opbit_remark→(DS bit7/US bit11)；ipbit_remark→(DS bit8/US bit12)；dslite_tunnel→(DS bit14/US bit13)；l2gre_tunnel→(DS bit14)；pppoe→bit9；llc_snap_set_len→bit15；spdsvc→bit3。反向 `_map_rdd_to_rdpa_actions`（`:100-129`）。
- **重要**：`rdpa_fc_action_forward` 映射成 `ACTION_ID_TRAP` 位——它表示"启用 forward 动作向量"；命中后真正的去向由 `fwd_action`（0=CPU/正常，1=DROP）+ `to_lan/tx_flow` 等决定（[已确认] 编码；语义细节见 U5）。

### 3.5 最小可行 flow（LAN→WAN，US，无 NAT）

| 需求 | 字段 | 值/来源 | 证据 |
|---|---|---|---|
| 表 | `tbl_idx=1`（`tuple_lkp_us_tbl`） | `rdpa_dir_us` | `rdpa_ip_class_ex.c:96-99,424`；`data_path_init.h:218-224` |
| key | 5 元组 + `vport` | 源/目的 IP+port+proto，vport=LAN 端口 vport（M8 vport 1..5 对应 LAN0..4，须与实际映射一致） | `rdd_tuple_lkp.c:87-121`；`xrdp_m3_probe_main.c:3047-3058` |
| 方向/出口 | `to_lan`=0 | 去 WAN；stock 用 `(vport(port)==rdpa_if_wan0)?0:1` | `rdpa_ip_class_ex.c:601-602` |
| 出口流 | `tx_flow` | US 到 WAN：`wan_flow` 或 G9991/EPON 的 `channel`（`rdpa_ip_class.c:317-320,388-390`）；若目标为 LAN：LAN vport | `rdpa_ip_class.c:388-395`；`rdpa_ip_class_ex.c:601-602` |
| 出口队列 | `traffic_class`/`queue` | LAN 方向来自 `_rdpa_egress_tm_lan_port_queue_to_rdd`（priority）；WAN 来自 `_rdpa_egress_tm_wan_flow_queue_to_rdd` | `rdpa_ip_class.c:299-306,388-395` |
| 物理出口 | `phy_egress_port` | `rdd_egress_phy_t`（WAN 方向=1，LAN=0） | `rdd_defs.h:238-246`；`rdpa_ip_class_ex.c:597` |
| 二层头 | `l2_header_*`、`l2_hdr_offset`（=l2_header_offset+headroom）、`l2_hdr_size`、`l2_hdr_number_of_tags` | 目标出口的二层头模板（DA/SA/VLAN/etype） | `rdd_ip_class.c:183-241`；`rdpa_ip_class_ex.c:605` |
| 前转 | `actions_vector` 含 `rdpa_fc_action_forward`；`fwd_action=0` | ACTION_ID_TRAP bit0=1 | §3.4 |
| 校验和 | `ip_checksum_delta`/`l4_checksum_delta`（NAT 时） | `rdd_connection_checksum_delta_calc(&info->key,&ctx)`（`rdpa_ip_class_ex.c:419`） | 同左 |
| 可选 NAT | `actions_vector|=rdpa_fc_action_nat`，`nat_ip`/`nat_port` | US=SNAT、DS=DNAT（方向决定 ACTION_ID_NAT_US/DS） | `rdd_ip_class.c:50-54` |
| 可选 TTL | `actions_vector|=rdpa_fc_action_ttl` | 递减 TTL | `rdd_ip_class.c:44-45` |
| 可选 DSCP/P-bit | `actions_vector|=rdpa_fc_action_dscp_remark/opbit_remark/ipbit_remark` + 值 | | `rdd_ip_class.c:46-61` |
| 计数 | 默认 null（`policy` 计数由 `cntr_id`/result 计数器） | [未知] result 内统计字段与 `drv_natc_entry_counters_get` 的关系 | `rdp_drv_natc.c:439-480` |

**出口侧注意**：`BBH_TX_WAN_CONFIGURATIONS.flow2port` 只在 WAN 出口、且 `tx_flow` 表示 WAN flow 时才相关（`rdpa_gem_ex.c:175-185` 的 `data=gem_port|(calc_crc<<16)|(encrpt<<17)`，来自既有 stock 调研）。M8 当前 TX 只验证过单端口 `tx_test`，**LAN vport 方向的 TM/出口配置是否就绪、WAN 方向的 wan_flow 表是否已配** 属 [未知]（U6）。

### 3.6 host 侧调用样式（伪代码，[推断]，仅示意字段）

```c
/* US 表：LAN -> WAN */
rdpa_ip_flow_key_t key = {0};
key.src_ip.addr.ipv4 = ...; key.dst_ip.addr.ipv4 = ...;
key.src_port = ...; key.dst_port = ...; key.prot = IPPROTO_UDP;
key.dst_ip.family = bdmf_ip_family_ipv4;           /* 具体枚举值见 bdmf_types.h */
uint8_t k[16];
rdd_ip_class_key_entry_compose(&key, k, lan_vport);

rdd_fc_context_t ctx = {0};
ctx.actions_vector = (1 << rdpa_fc_act_forward);   /* + ttl / nat 等 */
ctx.fwd_action = RDD_FC_FWD_ACTION_CPU;            /* 0 = 前转（非 drop） */
ctx.to_lan = 0; ctx.tx_flow = wan_flow; ctx.phy_egress_port = rdd_egress_phy_eth_wan;
ctx.qos_method = ...; ctx.ip_version = bdmf_ip_family_ipv4;
ctx.traffic_class = ...;                           /* queue */
ctx.l2_hdr_offset = ...; ctx.l2_hdr_size = ...; ctx.l2_hdr_number_of_tags = ...;
memcpy(ctx.l2_header, l2_template, sizeof ctx.l2_header);
ctx.policer_id = ...; ctx.drop_eligibility = ...;
uint8_t res[64];
rdd_ip_class_result_entry_compose(&ctx, res, rdpa_dir_us);

uint32_t idx;
drv_natc_key_result_entry_add(tuple_lkp_us_tbl, k, res, &idx);
```

（`rdpa_ip_flow_key_t` 定义见 `rdpa_ip_class_basic.h:100-117`；`bdmf_ip_family` 枚举值需从 `bdmf_types.h` 核对。）

---

## 4. 只读验证/查询方法（板端，供 M2/M3）

| 目标 | 方法 | 证据 |
|---|---|---|
| `ffc` 是否写入 | 读 runner core4..15 控制区 `+0x1b6c` 的 byte4 bit7（M8 已有 `xrdp_m3_diag_rnr_core_detail` / 直接 ioremap 读） | 地址 `rdd_runner_defs_auto.h:1064`（`SYSTEM_CONFIGURATION_ADDRESS 0x1b68`）；`xrdp_m3_probe_main.c:11090` |
| `RX_FLOW_CONTEXT_DDR_ADDR` 与默认上下文 | M8 `xrdp_m3_diag_def_flow_ddr`（读 `0x1a90` 与 RX_FLOW_TABLE 项，打印 raw/vport/dest/exc/cntr） | `xrdp_m3_probe_main.c:6413-6441`；DDR 表由 `rdd_rx_default_flow_init` 分配（`rdd_common.c:208-231`） |
| 默认上下文内容 | `rdd_rx_default_flow_context_get` / 读 DDR 16B；或 `xrdp_m3_dump_default_flow`（已打印 no_fwd/action/trap_reason 等） | `rdd_common.c:273-283`；`xrdp_m3_probe_main.c:3079-3090` |
| NATC 表项 | `drv_natc_key_entry_get`、`drv_natc_result_entry_get`、`drv_natc_key_idx_get`（需在 probe 现有 diag/ioctl 中加只读命令，或借 `xrdp_m3_diag_dump_get` 泛读 DDR） | `rdp_drv_natc.c:333-357,407-437`；`xrdp_m3_probe_main.c` 现有 `xrdp_m3_diag_*` 列表 |
| NATC 命中计数 | `drv_natc_entry_counters_get(tbl, idx, &hits, &bytes)`（先查 cache，miss 时读 DDR res 的位域计数） | `rdp_drv_natc.c:439-480` |
| runner 执行路径 | M8 已有 `rnr_trace_ms/rnr_trace_mode/rnr_trace_task/rnr_trace_wakeup_log` 模块参数（runner 入口/唤醒日志） | `xrdp_m3_probe_main.c:11728`（modinfo 行） |
| `ip_flow_miss` / `flow` 计数 | CPU reason 计数（IRQ 36/39/40/52..54 等；M8 既有 reason 统计/`xrdp_m3_diag_rnr`），reason 2=flow、41=ip_flow_miss（stock 枚举，需与 M8 reason 表对照） | 既有 `M8-hwaccel-recon-stock.md` §2.6 与 `xrdp_m3_probe_main.c` diag |
| 表/DDR 原始视图 | M8 `xrdp_m3_diag_dump_get`/`xrdp_m3_diag_tables`/`xrdp_m3_diag_ing_filter` 等已存在；debugfs 目录 `xrdp_m3` | `xrdp_m3_probe_main.c:2812-2824`；diag 函数清单（`xrdp_m3_diag_tables`、`xrdp_m3_diag_ing_filter` 等） |
| 不加载 rdpa 时的状态 | `AUTO`/`0x1be8 NATC_CFG`、`0x1b00 NATC_TBL_CFG` 直接读核心控制区即可确认 `natc_init` 结果 | `rdd_data_structures_auto.c:4176-4200,481-486` |

**判据（成功）**：目标流在 LAN→WAN 期间 (1) 该 NATC 项 `hit_count` 增长，(2) 出口端口/队列计数增长，(3) host ring 无该包（RX reason 计数不增、ring0 无增长）。任一不满足即未走硬件 flow 路径。

---

## 5. M2 最小实验步骤 E1–E5（先只读/最小写，逐步加变量）

> 原则：每一步只加一个变量，先看寄存器/计数再上流量；任何一步异常立即回退（清 NATC 项、`def_flow` 恢复 drop、`ffc=0`）。

- **E1（`ffc=1` 安全性 + 读回）**：`insmod xrdp_m3_probe.ko ... stage=3 ffc=1`（或等价模块参数加载）；读 core4..15 `+0x1b6c` 确认 byte4 bit7=1；确认 `natc_init rc=0`、`RX_FLOW_CONTEXT_DDR_ADDR` 非 0；不做任何 NATC/def_flow 改动。预期：行为与 p201 相同（默认上下文仍 drop/pkt-based，fw 不会因 `ffc=1` 而自行动作）。验证 `ffc=1` 不引发异常。
- **E2（流上下文切 flow 模式，不写 NATC）**：保持 `def_flow=1 def_flow_action=2`，把 `def_flow` 路径中 `dctx.forw_mode = rdpa_forwarding_mode_flow`（M2 实现的最小改动点，见 `xrdp_m3_probe_main.c:4662-4675`）；先只改一条 LAN 流（如 flow 295/vport1）。验证 DDR 16B 上下文 byte1 bit0=1（`xrdp_m3_diag_def_flow_ddr` 读回）；发一帧匹配该收敛路径的流量，观察 trap reason 是否从 16/2 变为 flow miss 类（`41 ip_flow_miss` 或 `2 flow`）——**若 trap reason 仍为 16，说明该帧根本没进 processing runner 的流分类（U1/U2 成立）**。
- **E3（写入单条静态 NATC US 项并读回）**：用临时诊断路径（或仅 M2 实现）调用 `rdd_ip_class_key_entry_compose` + `rdd_ip_class_result_entry_compose` + `drv_natc_key_result_entry_add(tuple_lkp_us_tbl,...)` 写一条 UDP 五元组（`to_lan=0`、`actions_vector=forward`、`tx_flow`/`phy_egress_port` 先填 no-op/0 仅验证存储）；读回 `drv_natc_key_entry_get`/`result_entry_get` 与 `key_idx_get` 确认落表（`idx`、`valid=1`）；`drv_natc_entry_counters_get` 初始为 0。
- **E4（命中路径验证）**：在 E2 的 flow 模式下发送与 E3 key 匹配的包（入口 vport 对应 LAN 流）。若 fw 到达 `0x2A0C`，预期该 NATC 项计数增长或 `natc_control` bit30 出现 hit；用 `rnr_trace`/diag 抓取 `0x17E4→0x29B4` 的调用。若未命中：检查 (a) `FORCE_IC_IP_FLOW` 是否为 0（读 `+0x1b6d`），(b) key 的 `vport`/`key_extend`/`sub_table_id` 是否与 fw 拼出的 key 一致（U3），(c) 表选择/地址（`0x1b00+0x18*tbl`）。
- **E5（端到端命中绕 CPU + miss 回退）**：把 E3 的 `to_lan`/`tx_flow`/`l2_header`/`ttl`/checksum 字段补全，观察出口计数增长且 host ring 无该包；再删除 NATC 项验证 miss 时按默认 trap 上 CPU（reason 2/41）。若 LAN 出口失败，改测 `to_lan=0` + WAN flow/flow2port（需先确认 U6 的出口配置）；同时测 `ffc=0`/`forw_mode=pkt` 回退路径。

---

## 6. 未知点、风险与工作量

| 编号 | 未知/风险 | 影响 | 证据/现状 | 验证方式 |
|---|---|---|---|---|
| U1 | BBH RX 帧送入 processing runner 的配置（VIQ/group 0/queue 路由）在 M8 中未验证；stock 配置依赖 `rdpa_emac/rdpa_g9991/rdpa_system` 软件路径 | 若不走 processing runner，`ffc`/flow 上下文/NATC 写了也不会被查 → E2 不会变 reason | `data_path_init.c:1568-1573`（group0=processing）；`:1610-1655`（VIQ→rnr group 映射）；`:475-560`（`bbh_rx_cfg` `normal_viq/excl_viq`）；M8 p140/p141 RX 全 reason=16（`M8-xrdp-data-plane.md:306,310`） | E2 看 trap reason；抓 `rnr_trace` 0x17E4 是否被触发 |
| U2 | `0x17E4` 唤醒请求来源/描述符格式（host CPU TX 还是 BBH RX 直送；`r12` bit31、`r13` bit30 的含义；`DMA_RD len=110` 的缓冲区布局） | 决定路线 A 是否可行（若仅 CPU TX 走 0x17E4，则须先证 LAN/WAN RX 如何走） | fw 反汇编 `0x17E4-0x1860`；`rdd_runner_4_labels.h:7-8` | 用 `rnr_trace`/wakeup log 观察不同来源（tx_test vs RX）是否触发 `0x17E4` |
| U3 | fw NATC lookup 的表选择（`sub_table_id` vs 请求方向/flow index）与 fw 拼出的 key 字段是否与 `rdd_ip_class_key_entry_compose` 完全一致（含 `vport`、`key_extend`、VLAN/协议位） | 表项写对了却查不到（false miss） | fw `0x29B4-0x2A08` 构造 key 的代码（含 `[0x23B0/0x23B4/0x23B8]` 变量、`[r19+0/2/4]` 表）未完全解；`rdd_ip_class_key_entry_compose` 已确认 | E4；必要时对 0x29B4 段做完整反汇编/上板 trace key |
| U4 | xrdp 构建中 `#if !defined(XRDP)` 包住的 `ip_class`/`ic_context` 初始化段由谁补（stock `rdpa` 里 `ip_class_post_init` 的 DS 内部上下文、`rdd_ic_context_cfg` 类设置） | 可能缺一块 DS 内部上下文/默认路由上下文配置 | `rdpa_ip_class.c:476-512`（含 `#if !defined(XRDP)`）；port/rdpa-core 与 gen-src 的 `rdd_ic_common.c` 无 `rdd_ic_context_cfg` | M2 实现前对比 stock CFE/kernel 二进制是否调用；E2/E4 观察 DS 方向是否工作 |
| U5 | `fwd_action` + `actions_vector` 组合的精确语义（forward 位=ACTION_ID_TRAP 的命名易误读；`RDD_FC_FWD_ACTION_CPU=0` 是"正常前转"还是"送 CPU"） | 配错会导致全部送 CPU 或全丢 | `rdd_ip_class.c:39-42,367-368`；`rdd_ip_class.c:158`；fw `0x2A20` 只解 hit 位 | E4：分别试 `fwd_action=0/1` × forward 位，观察行为 |
| U6 | 出口 TM 配置（LAN vport 的 egress queue/vport 表；WAN `wan_flow` 与 `BBH_TX_WAN_CONFIGURATIONS.flow2port`；`rdpa_egress_tm` 映射表）在 M8 是否已由 `data_path_init` 建好 | 命中后仍无法出端口（TX 丢弃/挂起） | `rdpa_ip_class.c:299-320,388-395`；`rdpa_ip_class_ex.c:601-606`；M8 仅验证过 `tx_test` 单端口 | E5；先查 `BBH_TX`/QM 计数 |
| U7 | `ffc` 手写写寄存器与 GPL `rdd_full_flow_cache_cfg` 的等价性（`xrdp_m3_apply_ffc` 是 ioremap 直写） | 若写错地址/位，`ffc=1` 无效或被误读 | `xrdp_m3_probe_main.c:11090-11118`；`rdd_common.c:107-112` | E1 读回确认 byte4 bit7；建议 M2 改为调用 `rdd_full_flow_cache_cfg` |
| U8 | NATC 计数（`drv_natc_entry_counters_get`）与 fw 回写缓存项的关系；host 加项后 fw 命中是否更新 DDR/result 位域里的 hit/byte 计数（计数位宽：`NATC_NUM_OF_BITS_IN_HIT_COUNT` 等） | 可能读不到计数增长（命中只写 cache） | `rdp_drv_natc.c:439-480`（先查 cache，miss 才读 DDR 位域）；fw `0x2AD8` 的 `dma_wr len=64` 回写 | E4 同时观察 fw 回写的 DDR 项变化 |
| U9 | 并发：M1 正在改 `xrdp_m3_probe_main.c`（本轮期间文件仍在变动，行号漂移）；`def_flow`/上下文与 `arl_learn` 等的交互 | 合并冲突/回归 | 文件 mtime 在本轮期间更新；`def_flow` 仅在 stage3 且 `g_rx_flow_context_ptr!=NULL` 时生效（`xrdp_m3_probe_main.c:4646-4648`） | M2 改动前先与 M1 版对齐 |
| 风险 R1 | 写入 `ffc=1`/NATC 表项后在 M2 中途挂死，可能卡住 CPU/数据面，只能断电恢复 | 板上演示成本高 | 历史板测流程（`board-p*` 日志）；`ffc` 当前默认 0 | 先 E1/E2 最小写；提供模块参数一键回退；每次上板前先确认串口可中断 |
| 风险 R2 | 误用 `rdpa_core_probe`/bdmf shell（未加载）会走错调试路径 | 浪费时间 | `M8-e4-image.md:31,36-40`；`M8-wan-wifi.md:44,46` | 只用 M8 probe 自带 diag |
| 风险 R3 | 许可：复用 stock `rdd_*`/`drv_natc_*` 是 GPL（Broadcom GPLv2+special exception），xrdp_m3_probe 自身也 GPL | 需保留声明/可分发源码 | 各 RDD 文件头（如 `rdd_ic_common.c` 头）；`rdpa_ip_class_ex.c` 头 | 沿用现有目录许可头，不引入非 GPL 代码 |

**工作量估计**（不含板测排队）：
- E1：极小（参数+读回，~0.5 人日 + 板测）。
- E2：小（改 `def_flow` 的 `forw_mode` + 1 个 diag 读回，~0.5–1 人日）。
- E3：中（加只读/写入 diag 命令 + 调 3 个 GPL 函数，~1 人日；注意不要把 `rdpa` 头文件依赖带进 probe）。
- E4：中（命中验证）；若 U1/U2 需逆向 `0x17E4`/BBH RX 路由则 +2–4 人日。
- E5：大（出口 TM/flow2port/二层模板/l2_header 组装，~2–3 人日；WAN 方向取决于 `tx_test` 现网配置）。
- 结论：**最小 spike（E1–E3 + E4 只读验证）约 2–3 人日；完整 LAN↔WAN 静态单 flow 命中（含出口）约 5–8 人日；动态建流/老化/多流/NAT 完整能力另计**。

---

## 7. 确定度汇总

| 判断 | 确定度 |
|---|---|
| NATC 引擎与 2 张表已由 `natc_init` 初始化（key16/res64、32K、CRC32-high、DDR 基址取 DPI cfg） | [已确认]（源码 + 历史日志） |
| fw_4 含 NATC lookup（`natc_lkp`）与 TCAM lookup（`tcam_lkp`）及 `FORCE_IC_IP_FLOW` 二选一 | [已确认]（反汇编 + 生成标签） |
| `full_flow_cache_mode` 位位置与 M8 `ffc` 参数/`apply_ffc` 位置 | [已确认]（源码/宏；手写直写是否等价 = [推断]） |
| `flow_based_forward` 位（byte1 bit0）与 `forw_mode=flow` 的对应 | [已确认]（宏 + `rdd_ic_common.c`） |
| 最小 flow 的 key/result 字段来源与 compose API | [已确认]（源码）；具体最小取值组合（尤其 `fwd_action` 语义、L2 模板、出口 TM） | [推断]/[未知] |
| RX 包进入 processing runner 的分流配置 | [未知]（最大风险，U1/U2） |
| fw key 与 host key 完全一致、表选择规则 | [未知]（需 E4/进一步反汇编） |
| 出口 TM/flow2port 在 M8 是否就绪 | [未知]（U6） |
| M1 仍编辑 `xrdp_m3_probe_main.c` 导致行号漂移 | [已确认]（mtime/行号变动） |

---

## 8. 证据索引

**M8 probe（`port/xrdp/xrdp_m3_probe_main.c`，行号为本轮快照）**
- `:207-213` `def_flow`/`def_flow_action` 模块参数说明；`:269-271` `ffc` 参数
- `:3047-3058` `xrdp_m3_flow_maps[]`（flow 295/289/291/293/287 → vport1..5）；`:3079-3090` `xrdp_m3_dump_default_flow`
- `:4629` `rdd_rx_flow_cfg(...)`；`:4646-4687` `def_flow` 写入（context 组成与 `rdd_rx_default_flow_cfg` 调用）
- `:6413-6441` `xrdp_m3_diag_def_flow_ddr`；`:11090` `xrdp_m3_apply_ffc`；`:11246` `run_stage3`；`:11280` `data_path_init`；`:11291` `apply_ffc`；`:11352/11380` `tcam_setup`；`:11728` modinfo 参数清单

**GPL RDD / xrdp gen-src（`port/xrdp/gen-src/`）**
- `rdd/rdd_data_structures_auto.h`：`:1545-1574` `RDD_NATC_TBL_CONFIGURATION` 宏；`:2615-2665` `RX_FLOW_TABLE`/`RDD_RX_FLOW_ENTRY_DTS` 宏；`:6549-6552` `FULL_FLOW_CACHE_MODE`；`:6568-6579` `FORCE_IC_IP_FLOW_DTS`；`:7938-7955` `ACTION_ID_*`；`:9587-9850` `FLOW_CACHE_CONTEXT_ENTRY_*` 偏移/位宏；`:11441-11562` `NAT_CACHE_LKP_ENTRY` 宏；`:10534-10537` `RULE_BASED_CONTEXT_ENTRY_FLOW_BASED_FORWARD`
- `rdd/rdd_data_structures_auto.c`：`:481-486` `NATC_TBL_CFG_ADDRESS_ARR`；`:3956-3975` `SYSTEM_CONFIGURATION_ADDRESS_ARR`；`:3978-3997` `FORCE_IC_IP_FLOW_ADDRESS_ARR`；`:4176-4200` `NAT_CACHE_CFG_ADDRESS_ARR`
- `rdd/rdd_common.c`：`:107-112` `rdd_full_flow_cache_cfg`；`:121-156` `rdd_rx_flow_cfg`；`:208-231` `rdd_rx_default_flow_init`；`:233-257` `rdd_rx_default_flow_cfg`；`:273-283` context get
- `rdd/rdd_common.h`：`:96-102` `rx_def_flow_context_t`；`:121-124` `g_rx_flow_context_ptr`
- `rdd/rdd_ic_common.c`：`:45-48` `flow_based_forward`；`:116` decompose
- `rdd/rdd_tcam_ic.c`：`:1246-1252` `rdd_tcam_ic_result_entry_compose`；`:1254-1268` `rdd_ic_debug_mode_enable`/`rdd_ic_mcast_enable`
- `rdd/rdd_tuple_lkp.c`：`:36-42` `rdd_nat_cache_init`；`:60-79` key decompose；`:87-121` `rdd_ip_class_key_entry_compose`；`:127-130` `rdd_3_tupples_ip_flows_enable`
- `rdd/rdd_ip_class.c`：`:29-36` `natc_result_entry_t`；`:39-98` `_map_rdpa_to_rdd_actions`；`:100-129` 反向；`:137-245` `rdd_ip_class_result_entry_compose`；`:250-347` decompose；`:350-361` `rdd_ip_class_natc_cfg`
- `rdd/rdd_defs.h`：`:170-172` `rdd_fc_fwd_action_t`；`:178-226` `rdd_fc_context_t`；`:238-246` `rdd_egress_phy_t`；`:394-400` `rdd_ic_context_t.forw_mode`
- `rdp_subsystem/data_path_init.c`：`:475-560` `bbh_rx_cfg`；`:818-900` `bbh_tx_init`（另见 `bbh_rx_init` `:618`）；`:1166-1300` `runner_init`（含 `rdd_data_structures_init`）；`:1568-1573,1610-1655` processing group/VIQ；`:1673-1772` `natc_init`；`:2477-2528` `_data_path_init`（`:2517` natc_init）
- `rdp_subsystem/rdp_drv_natc.c`：`:47` `total_length_bytes`；`:161` key_len 判定；`:276-320` hash；`:322-331` valid 位；`:333-357` key get；`:360-405` 空槽查找；`:407-418` key_idx_get；`:420-437` res get；`:439-480` counters_get；`:482-506` key/res add；`:508-573` var_size_ctx_add（含 miss 槽清理）；`:574-581` key_result_entry_add；`:582-620` entry_delete；`:700-751` `drv_natc_init`
- `rdp_subsystem/rdp_drv_natc.h`：`:55-95` API 原型与 `natc_tbl_config_t`；`rdp_drv_natc_defs.h:33` `NATC_TABLE_KEY_16B`
- `rdp_subsystem/access_macros.h:124-131` `SWAPBYTES`
- `rdd/rdd_map_auto.c:38-42`、`rdd/rdd_map_auto.h:38-58` core→image/fw 映射；`rdp_subsystem/fw_binary_auto.c:38-48`；`rddp_subsystem/runner_fw_4.c`（`fw_binary_4[]` 8192 words）
- `rdd/rdd_runner_4_labels.h:7-8` `processing_wakeup_request 0x17E4`；`:66-84` tcam parser 标签等
- `rdd/rdd_runner_defs_auto.h:1037-1051` `IMAGE_4_PROCESSING_QUEUE_DYNAMIC_MNG_TABLE 0x1a88`、`NATC_TBL_CFG 0x1b00`；`:1064-1073` SYSTEM_CONFIGURATION/FORCE_* 地址定义（按该文件）
- `rdd/rdd_init.c:1073-1086` 分类链；`:1278-1299` natc/ip_flow 模块注册
- `rdd/rdd_map_auto.h`/`rdd_data_structures_auto.h:6359-6370` `PROCESSING_QUEUE_DYNAMIC_MNG_TABLE`

**GPL rdpa 参考源（`port/rdpa-core/rdpa/`）**
- `rdpa_ip_class_ex.c:96-99` 表/索引宏；`:102-259` flow read/decompose（含 `sub_tbl_id` 检查 `:109-114`）；`:377-429` `ip_class_attr_flow_add_ex`；`:594-606` `ip_class_prepare_new_rdd_ip_flow_params_ex`
- `rdpa_ip_class.c:287-440` `ip_class_prepare_rdd_ip_flow_params`（egress 映射 `:299-320,388-395`，`fwd_action` `:341-342,367-368`，policer `:417-428`）；`:448-512` `ip_class_pre_init/post_init`；`:620-680` flow_add/del/get
- `rdpa_ingress_class_ex.c:110-186` rule add；`:280-333` vlan-action key & ctx index；`:427-460` `rdpa_ic_rdd_context_cfg`；`:495-578` `rdpa_ic_rdd_port_action_cfg`
- `rdpa_system_ex.c:268-300` `system_post_init_ex`（`rdd_full_flow_cache_cfg(1)`）；`rdpa_system.c:105` 默认 `ip_class_method=rdpa_method_fc`
- `rdpa_port_ex.c:560-606` `port_attr_def_flow_write/read`
- `rdpa_gem_ex.c:175-185` `flow2port` 数据布局

**Broadcom 头文件（`vendor/broadcom-sdk/rdp/drivers/rdpa_gpl/include/`）**
- `rdpa_types.h:169-171` `rdpa_forwarding_mode`；`rdpa_ip_class_basic.h:43-57,65+` `rdpa_fc_act_*`/`rdpa_fc_action_*`；`:100-117` `rdpa_ip_flow_key_t`

**fw_4 反汇编证据（`runner_fw_4.c` 经 `vendor/crysister/bcm685xx-packages/bcm6856-rnr-offload/runner/rnr-asm.py` 解码；未验证操作码约 10%）**
- `0x17E4-0x1860` 入口（flow_index 提取、`[0x1b6c]` 读、`[r9+flow_index*2]` RX_FLOW 项、vport/cntr 解码）
- `0x18A4-0x18BC` `FORCE_IC_IP_FLOW` 分支 → `0x29B4`（NATC）/`0x2CB8`（TCAM）
- `0x29B4-0x2B10` NATC key/result 与 `0x2A0C natc_lkp.sync`、hit 判定（`bclr r20,30`）、DDR 回写（`0x2AD8`/`0x2B00`）
- `0x2CB8-0x2D44` TCAM 路径（`0x2D04 tcam_lkp.sync r20,r19,r15`，64B key/16B result）
- `0x35DC-0x36E0` 第二 NATC 查表（`0x3610 natc_lkp.sync r19,r18`，由 `0x12C4/0x12D0` 进入）
- `0x215C-0x21A0` 默认上下文 DDR 读取（`[0x1a90]` + flow_index*16，`DMA_RD len=16`）

**既有 M8 文档/日志**
- `docs/plans/M8-xrdp-data-plane.md:306,310`（p140/p141 RX reason=16）、`:31`（p140 参数）
- `docs/plans/M8-e4-image.md:31,36-40`、`docs/plans/M8-wan-wifi.md:44,46`（M8 rootfs 未加载 `rdpa_core_probe`）
- `docs/plans/M8-hwaccel-recon-stock.md`（§2.4/§2.6/§3.3 相关表与可观测性）、`docs/plans/M8-hwaccel-m1.md`（M1 并发改动）
- `port/owrt-test/logs/board-p185-console.log:210`、`board-p186-console.log:173`（`init chain natc_init rc=0`）
- `port/owrt-test/logs/board-p201.log`（M8 p201 基线串口启动日志，含 CFE 恢复 HW 配置）

---

*本文仅静态调研；所有需要板上确认的点已标注在 §6 U1–U9 与 §5 E1–E5。*

---

## 关联实现（2026-12-31，p207）

E5 已按本调研 §1.5/§3.3/§3.4/§5 E5 落地为 p207：
- 新增 debugfs `m2_natc addfwd`（US table 1；参数 `src_ip dst_ip sport dport proto in_vport tx_vport [vlan]`）
  构造**转发型** NATC US result，`to_lan=1`、`tx_flow=tx_vport`、`phy_egress_port=tx_vport-1`、
  `l2_offset=18`、`l2_header` 重写 DA/SA+0x0800（可选 VLAN），`qos_method=flow`/`traffic_class=0`，NAT/校验和为 0；
  `e5_enable` 默认 0 回滚闸门，`e5_l2_dst_mac`/`e5_l2_src_mac` 可配。
- **更正本调研隐含预期**：`rdpa_fc_action_forward` 是异常/no_fwd 位（stocks `rdpa_ip_class_ex.c:142`：
  置位时按 fwd_action 决定 host/drop，清零才是 forward；`rdd_ip_class.c:43-44` 映射到 `ACTION_ID_TRAP`）。
  因此转发型 result 的 `actions_vector` 必须保持 forward/no_fwd 位为 0（仅按需加 `rdpa_fc_action_ttl`）。
- 入口 flow 的 `forw_mode=flow` 由 `def_flow_mode=1` 配合 `def_flow_sel=295`（port0/vport1）和
  `m2_flow_sel_mask=0x2`（bit1=port1/flow289/vport2；位定义 bit=lport index）控制。
- 详细实现、参数、构建 sha、风险与板测判据见 **`docs/plans/M8-hwaccel-e5-results.md`**。

---

## 关联实现更正（2026-12-31，p207a–d A/B 与 p208）

- **更正“需要 flow mode 才能走 NATC / ffc 绕过 NATC”的推断**：p207a–d 实测表明
  `ffc=1` 在 **pkt mode（`def_flow_mode=0`）也能命中 NATC**（`m2_natc hit/bytes` 增长），
  flow mode 不会绕过 NATC；`m2_natc` 计数更新有 **8–15 s 滞后**，等待 ≥15 s 再读才有效。
  `forw_mode=flow` 只影响默认 flow 上下文/命中后的转发上下文，不是 NATC 查找的前置条件；
  p208 overlay 用 `def_flow_mode=1 def_flow_sel=0 m2_flow_sel_mask=0 ffc=1` 让 5 个 LAN flow
  全为 flow 上下文（可回退 `def_flow_mode=0` 做 A/B）。
- **更正 p207 result 的出口字段**：`rdd_egress_phy_t` 为 **0=eth_lan、1=eth_wan/gpon**；
  p207 的 `phy_egress_port=tx_vport-1` 在 `tx_vport=2` 时落到 eth_wan 导致命中不出帧。
  p208 默认 `e5_phy_egress=0`（eth_lan），其余字段做成 0644 单变量旋钮
  （`e5_tx_flow/e5_to_lan/e5_actions/e5_fwd_action/e5_qos_method/e5_tc/e5_l2_offset/e5_l2_hdr_size/e5_l2_tags`）。
- **`l2_size` 语义**：`rdd_fc_context_t.l2_hdr_size` 是完整 L2 头长度（无 VLAN 14、VLAN 18）；
  RDD compose 写入编码字段 `l2_size = l2_hdr_size - 14`（故无 VLAN raw l2_size=0）。
  p207 日志把 API 字段误标为 `l2_size=14`；p208 decoded 分开打印
  `l2_hdr_size_api=14` 与 `l2_raw_size=0`，不再有歧义。
- p208 产物：`port/owrt-test/k618p208.elf`（sha256 `3cd78c7c…6b7b`）、`k618p208.dtb`
  （`910816d4…29c5`）、ko `port/xrdp/xrdp_m3_probe.p208.ko`
  （sha256 `98bb7ace…2b29`）；详见 `M8-hwaccel-e5-results.md` §10。
