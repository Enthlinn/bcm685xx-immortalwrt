# M8 E5 根因深挖：NATC/flow-cache 命中后被 trap（`m2_reason[56]`）

- 日期：2026-12-31
- 性质：**只读调研**（未上板、未改代码、未构建、未占用板子）
- 任务来源：lead E5 根因深挖（tree=`tree-0e595e7135bff284`，前序任务 `hw-recon` 已交付 `docs/plans/M8-hwaccel-openwrt.md`）
- 现象基线：`docs/plans/M8-hwaccel-e5-results.md` §10.5（p208）
- 结论可信度说明：文中“已验证/源码事实”均有 file:line 证据；“假设/推论”单独标注，不当作结论。

---

## 0. 结论摘要

1. **p208 默认 NATC flow result 的字段语义与 stock 4.1.45/6858 生产代码一致，不是“字段填错”**：
   - stock 生产路径（`pktrunner` → `rdpa_ip_class_flow_add` → `ip_class_attr_flow_add_ex`）写入的 flow result：`result.action = rdpa_forward_action_none(0)`、`actions_vector` **不含** `rdpa_fc_action_forward`（即 RDD `ACTION_ID_TRAP` bit0=0）、`fwd_action=0`、`l2_header_size`=完整 L2 头长度（14）、`l2_header_offset`=报文内偏移（stock 再加 `RDD_PACKET_HEADROOM_OFFSET=18`）。
   - 证据：`kernel-4.1.45/bcmdrivers/broadcom/char/pktrunner/bcm96858/pktrunner_proto.c:467-535,619-735,736-822,834-885`；`port/rdpa-core/rdpa/rdpa_ip_class_ex.c:377-425,594-620`；`port/rdpa-core/rdd/rdd_ip_class.c:132-246`。
   - 因此 p208 的 `actions=0 / fwd_action=0 / to_lan=1 / tx_flow=2 / l2_offset=18 / l2_size=0 / l2_tags=0 / phy_egress_port=0 / ipv4 / nat=0` **就是 stock 语义**；此前 `M8-hwaccel-recon-l3.md` §3.5/§4 的“`actions_vector` 必须置 `rdpa_fc_action_forward` 位”与 stock 代码矛盾（`rdpa_fc_action_forward` 注释为 “Disables forwarding action if set”，映射到 `ACTION_ID_TRAP` → `action_exception 0xC00`）。**不要再按该建议改 `e5_actions=1`**（p208 已验证 `e5_actions=1` 只会更明确地走 trap/drop）。

2. **唯一与 stock 不同的语义组合（最高优先级假设）**：p208 用的是 **US 表（tbl 1，`dir=rdpa_dir_us`）+ `to_lan=1` + `tx_flow=2`（LAN0 出口）**。stock pktrunner/ip_class 生产路径里：
   - `dir=us` 的硬件转发 flow，出口只能是 WAN（`to_lan=0`，`tx_flow=wan_flow`）或 WLAN（`to_lan=1`，`tx_flow=vport(wlan)` ∈ CPU vport 9..16，并置 `egress_cpu_vport=1`+`cpu_params_union`）；
   - **stock 从不会产生 “US 表 + `to_lan=1` + `tx_flow` 属于 LAN vport(1..8)” 这一组合**（该组合只有把 WLAN 客户端当 LAN 出口以外，SDK 中没有构造路径）。
   - 也就是说：LAN→LAN 的 L3 重写/NAT 在 stock/hw 里应走 **DS 表**（`dir=ds` 的 `to_lan=1, tx_flow=vport(lan)`）或 L2 ARL，而 p208 的测试是“从 LAN 口入、查 US 表、出口又是 LAN 口”，fw4 的 US flow handler 很可能不认这种组合而落回 CPU trap，trap 原因取结果里的 `cpu_reason`（M8 填 56-56=0 → 上报 `udef_0` = `m2_reason[56]`）。

3. **p208 的“旋钮矩阵全部无效”不能作为排除依据**：日志显示所有旋钮测试读回 **`hit=0`**（`p208-fwdact1-post.txt`、`p208-egress-check-post.txt`），说明 `del` 后重新 `addfwd` 的帧**根本没有命中 NATC**（`r41 ip_flow_miss` 增长来自背景流量或未命中路径），`r56` 恒为 5 是首次 5 帧的旧计数。**旋钮矩阵对“命中后 trap 条件”没有判别力**，`to_lan/tx_flow/l2_size/actions` 等旋钮都还没有被真正测到。

4. **`ffc=1` 写回确认有效**：`p208-diag-now.txt` 12 核 `SYS_CONF byte4=0x80 full_flow_cache=1`（`port/owrt-test/logs/p208-diag-now.txt:5-16`）；启动日志里 `full_flow_cache=0` 只是 `run_stage3`→`apply_ffc` 之前的读数。

5. **`ffc` 之外 host 侧真实缺口（源码事实）**：M8 走 `data_path_init`（`rdd_init.c` 全量结构初始化，含 `rdd_nat_cache_init`、`natc_init`、`drv_natc_init`、`rdd_actions_proj_init`），**与 stock 唯一确凿的差异是未创建 `rdpa_ip_class` 对象导致 `ip_class_post_init` 中 `rdd_3_tupples_ip_flows_enable(1)` 未执行**（`RDD_NAT_CACHE_CFG.THREE_TUPLE_ENABLE=0`，`rdpa_ip_class.c:476-506` → `rdd_tuple_lkp.c:126-129`），它影响 **3-tuple** 流而不是 p208 的 5-tuple key2。其余项（`RDD_NATC_TBL_CFG`、key mask=0xc000、`RDD_NAT_CACHE_CFG` 偏移、`RDD_SYSTEM_CONFIGURATION` 其他位、`dpi_params`、vport/BBH）经代码比对 **与 stock 一致或无关**（见 §3）。

6. **fw4 静态线索**：NATC 命中判定为结果 word0 **bit30**（`/tmp/fw4.dis` `0x361c-0x3624`）；命中路径 `0x3628` 起含未解码 `0x04*` 伪指令，无法仅靠反汇编读出 trap 判定；`flow_actions_arr[0]=action_exception(0xC00)` 是 flow result 唯一的 trap 入口（`rdd_actions_proj_init`，`rdd_init.c:1398-1475`）。

7. **6858 支持性（Q4）**：SDK 默认 `ip_class_method=rdpa_method_fc`（`rdpa_system.c:105`），`system_post_init_ex` 见 fc 即调 `rdd_full_flow_cache_cfg(1)`（`rdpa_system_ex.c:276-277`）；**没有找到任何“6858 不支持 flow-cache 转发/只支持 trap”的证据**。但同样**没有**在仓库现有 stock 日志（p50/p65/p188）中找到 NATC/ffc 运行记录，无法从离线证据证明 stock 6858 实机跑通过 L3 flow-cache 转发。需要靠 §6 的板测来直接判定。

---

## 1. p208 事实复核（用于后续推理）

| 项 | 值 | 证据 |
|---|---|---|
| `ffc`、`def_flow_mode`、`def_flow_sel`、`m2_flow_sel_mask` | 1、1、0、0x0（5 个 LAN 默认 flow 均 `forw_mode=flow`） | `p208-boot-check.txt:22-27`；`M8-hwaccel-e5-results.md` §10.3 |
| 12 核 `SYS_CONF`（core4..15）+0x1b68 | byte4=0x80 → `full_flow_cache=1`；byte5=0 | `p208-diag-now.txt:5-16` |
| E5 默认参数 | `e5_enable=1 e5_to_lan=1 e5_tx_flow=-1`（实际有效 `tx_flow` 由 `addfwd` 的参数 `tx_vport=2` 决定）`e5_actions=0 e5_fwd_action=0 e5_qos_method=0 e5_tc=0 e5_l2_offset=18 e5_l2_hdr_size=14 e5_l2_tags=-1 e5_ttl=0 e5_phy_egress=0` | `p208-boot-check.txt:11-27` |
| key2 | `192.168.1.171:12345 → 10.0.0.2:54321` UDP，`in_vport=1 → tx_vport=2`，`addfwd 17 1 2` | `M8-hwaccel-e5-results.md` §10.5 |
| 命中 | 5 帧后 `hit=5 bytes=320 control_raw=0x05000000`；decoded `fwd_action=0 actions_vector_rdd=0x0 to_lan=1 tx_flow=2 qos_method=0 tc=0 phy_egress=0 l2_offset=18 l2_hdr_size_api=14 l2_raw_size=0 l2_tags=0 l2_header=00e01a5c24a6 207852c97d3c 0800` | `M8-hwaccel-e5-results.md` §10.5；`p208-natc-full.txt` |
| 结果 | if20 pktmon 0 重写帧；`m2_reason[56]` 0→5 | 同上；`rdpa_cpu_basic.h:97`（`udef_0=56`） |
| 5 帧后 30s 读计数 | `hit=5 bytes=320`（计数更新延迟 >20s：20s 时仍 `hit=0`） | `p208-natc-k2-post20.txt` / `p208-natc-full.txt` |
| 旋钮矩阵 | 全部 `hit=0`（`p208-egress-check-post.txt`、`p208-fwdact1-post.txt`），`r56=5` 不变，`r41` 增长 | `p208-fwdact1-post.txt`、`p208-egress-check-post.txt` |

**关键点**：`hit` 计数是判断“是否走到 trap 分支”的前置条件。p208 只有默认 key2 这一次 `hit` 增长过，其余旋钮全部是 `hit=0`，不可用于下结论。

---

## 2. Q1：全 SDK 写 NATC flow-result 的生产代码与字段语义

### 2.1 生产调用清单（`rdd_ip_class_result_entry_compose` / NATC flow-result 写入）

| 路径 | 位置 | 说明 |
|---|---|---|
| `rdpa_ip_class_flow_add` → `ip_class_attr_flow_add` → `ip_class_attr_flow_add_ex` | `port/rdpa-core/rdpa/rdpa_ip_class.c:624-634`、`rdpa_ip_class_ex.c:377-425` | **stock 唯一的生产 flow-add 入口**。`ip_class_attr_flow_add_ex` 调 `rdd_ip_class_result_entry_compose(&rdd_ip_flow.context_entry, result, info->key.dir)`（`rdpa_ip_class_ex.c:423`）→ `drv_natc_key_result_entry_add(info->key.dir, keyword, result, &entry_index)`（`:424`）。 |
| `ip_class_attr_flow_write`（modify 已有 flow） | `rdpa_ip_class_ex.c:313-341` | 读回（`drv_natc_result_entry_get`）→ `decompose` → `prepare(...,0)` → **`rdd_ip_class_result_entry_compose(&rdd_ip_flow_ctx, result, info->key.dir)`（`:338`）** → `drv_natc_result_entry_add`。这是“修改”路径的 compose 调用点。 |
| `rdpa_ip_class` 读回（非写） | `rdpa_ip_class_ex.c:120-185`（`_ip_class_read_rdd_ip_flow`） | `:142` 由 result 反推 `action = (actions_vector & rdpa_fc_action_forward) ? (fwd_action==CPU ? host : drop) : forward`。用于验证字段语义。 |
| `pktrunner`（bcm96858 生产） | `kernel-4.1.45/bcmdrivers/broadcom/char/pktrunner/bcm96858/pktrunner_proto.c:834-885` | `runner_activate_ucast()` → `add_fwd_commands()`(:467-535) → `add_qos_commands()`(:455-465) → `add_l2_commands()`(:619-735) → `add_l3_commands()`(:736-822) → `rdpa_ip_class_flow_add()`。**真正生成“硬件直转”flow 的生产代码**。 |
| `pktrunner`（GPL/例程实现） | `.../pktrunner/impl1/pktrunner_proto.c:882` 调 `rdpa_ip_class_flow_add` | 与 bcm96858 同架构的通用实现；`impl2/impl3` 的 `rdpa_ucast_flow_add`/`rdpa_l2_ucast_flow_add` 属新架构（6856/63158），**不适用 6858**。 |
| `rdpa_ingress_class_ex.c:552-570`（`drv_natc_key_result_entry_add(tuple_lkp_ds_tbl, ..., context, ...)`） | `port/rdpa-core/rdpa/rdpa_ingress_class_ex.c:552-570` | 写的是 **`RDD_RULE_BASED_NATC_CONTEXT_DTS`**（TCAM rule-based 命令列表，32B：`natc_control + reserved + cmd_list[52] + reserved`），不是 flow-cache result 格式，与 NATC hit 后的转发无关。 |
| `vendor/broadcom-sdk/rdp/firmware/classification/xrdp/natc/rdd_ucast.c`（及 `rdd_ip_class.c` 副本） | 5.x/X-WiFi 主机表构造代码 | 5.x 格式：`natc_result_entry_t { uint32_t natc_control; rdd_fc_context_t rdd_ip_flow; }`，`rdd_fc_context_t` 内是 `command_list`+`valid`+`connection_direction`（command-list 型），**不是 6858 的 `RDD_FLOW_CACHE_CONTEXT_ENTRY_DTS` 60B 格式**，仅作命名参考，不可照搬字段。 |
| 其他 `rdd_ucast.c` | 仓库中 6858 侧无 `rdd_ucast.c`（`ls port/rdpa-core/rdd | grep ucast` 为空） | 6858 的 NATC flow 写入只走上面的 `rdpa_ip_class*`。 |

### 2.2 `natc_result_entry_t` 与逐字段语义

- 结构：`port/rdpa-core/rdd/rdd_ip_class.c:33-38`
  ```c
  typedef struct {
      uint32_t natc_control;                         /* 4B，compose 时恒 0（{} 清零） */
      RDD_FLOW_CACHE_CONTEXT_ENTRY_DTS flow_cache_context; /* 60B 上下文 */
  } natc_result_entry_t;                             /* 共 64B = NATC_TABLE_RES_SIZE */
  ```
- `rdd_ip_class_result_entry_compose()`：`rdd_ip_class.c:132-246`；`decompose()`：`:248-380`；两者末尾都有 `#ifdef FIRMWARE_LITTLE_ENDIAN SWAPBYTES(entry,64)`（`:244-245`），即 **DDR 里是按 32-bit 大端字存**。主机 `*(u32*)rres` 读 to `control_raw=0x05000000` 即 `bytes 00 00 00 05`（BE 值 5，命中计数字）。
- `RDD_FLOW_CACHE_CONTEXT_ENTRY_DTS` 字段定义（`port/rdpa-core/rdd/rdd_data_structures_auto.h:9588-9700`、布局说明 `:9834-10010`；等价位偏宏见 `:9780-9835`）：

| 字段 | 偏置/位（LE 结构视图，结果缓冲从 +4 起算上下文；DDR 中经 SWAPBYTES） | 语义（stock 依据） | p208 key2 存值 |
|---|---|---|---|
| `natc_control`（外层 word0） | 结果缓冲 +0 | 主机 compose 填 0；**硬件回写命中计数/标志**（实测 hit=5 → 字节 `00 00 00 05`） | 0→5 |
| `fwd_action` | ctx +4 bit31（word1） | `rdd_fc_fwd_action_t { CPU=0, DROP=1 }`（`rdd_defs.h:164-171`）；**只在 `actions_vector` 含 `ACTION_ID_TRAP`(bit0) 时生效**（`:170-171` 注释）；由 `rdpa_ip_class.c:364` 用 `rdpa_fwd_act2rdd_fc_fwd_act[]` 填（`rdpa_rdd_map.c:57-61`/`rdpa_rdd_map_legacy.c:386-390`：host→CPU，drop→DROP）。 | 0 |
| `actions_vector` | ctx +22 (16-bit) | `_map_rdpa_to_rdd_actions`（`rdd_ip_class.c:40-127`）：`rdpa_fc_action_forward(bit0)`→`ACTION_ID_TRAP(0)`；policer→1；ttl→2；dscp→4；nat→5(ds)/10(us)；gre→6；opbit→7/11；ipbit→8/12；dslite→13；l2gre→14；pppoe→9；llc_snap→15；spdsvc→3。`ACTION_ID` 枚举 `rdd_data_structures_auto.h:7934-7953`。 | 0x0 |
| `service_queue_mode_miss_union` | ctx +4 bit30 | `rdd_ip_class.c:150-154`：仅当 `!(actions_vector & (1<<ACTION_ID_TRAP))` 时写 `service_queue_enabled`；M8 未设 → 0；stock pktrunner 未置 `rdpa_fc_action_service_q` → `service_queue_enabled=0`（`rdpa_ip_class.c:290-299`）。 | 0 |
| `service_queue` | ctx +4 bits24-26 | 同上，仅 service_q 启用时有效。 | 0 |
| `dscp_value` / `ecn_value` | ctx +4 bits18-23 / 16-17 | actions 含 DSCP 改写时用。 | 0 |
| `nat_port` | ctx +4 bits0-15 | `info->result.nat_port`（网络序);M8 0（不做 NAT）。 | 0 |
| `nat_ip` | ctx +12 (32-bit) | `info->result.nat_ip.addr.ipv4`（network order）；ipv6 时强制 0（`rdpa_ip_class.c:317-318`）。 | 0 |
| `ip_version` | ctx +17 bit23 | `info->key.dst_ip.family`（`rdpa_ip_class.c:316`）；ipv4=0。 | 0 |
| `ssid`/`is_wfd`/`qos_mapping_mode`/`outer_vid_offset`/pbit actions | ctx +17..+19 | WLAN/队列/优先级映射；`qos_mapping_mode`=`info->result.qos_method`（`rdpa_ip_class.c:362`，0=flow/1=pbit）。 | 0 |
| `l2_header_number_of_tags` | ctx +19 bits0-1 | `info->result.l2_header_number_of_tags`（VLAN tag 数固定 0..2；M8 `e5_l2_tags` -1 时按 VLAN 自动，p208 为 0）。 | 0 |
| `l2_offset` | ctx +20 (8-bit, signed) | `rdd_ip_result` 内 = `result.l2_header_offset + RDD_PACKET_HEADROOM_OFFSET(18)`（`rdpa_ip_class_ex.c:605`、`rdd_defs.h:55`）；无 VLAN 的以太报文在包起始处 → 18。 | 18 |
| `l2_size` | ctx +21 (8-bit) | `compose` 写 `ctx->l2_hdr_size - RDD_LAYER2_HEADER_MINIMUM_LENGTH(14)`（`rdd_ip_class.c:167`）；`l2_hdr_size`=`result.l2_header_size`（完整 L2 头字节数，无 VLAN=14）。**故无 VLAN 时 `l2_size=0` 是 stock 正常值，不是缺失**；带 1 个 VLAN tag 时为 4/18-14。 | 0 |
| `l2_header[0..29]` | ctx +26..+55 | compose 只拷贝前 30B（`rdd_ip_class.c:186-236`，字段 `l2_header_0..29`）；超过 30B（多 tag+LLC）会被截断（stock 同样如此）。 | 00e01a5c24a6207852c97d3c0800… |
| `queue` | ctx +24 bits24-31 | `ctx->traffic_class`；LAN 出口由 `result.queue_id` 经 `_rdpa_egress_tm_lan_port_queue_to_rdd()` 映射出 priority（`rdpa_ip_class.c:375-412`），WAN 由 `_rdpa_egress_tm_wan_flow_queue_to_rdd()`。 | 0 |
| `tx_flow` | ctx +59 (8-bit) | `ip_class_prepare_new_rdd_ip_flow_params_ex`（`rdpa_ip_class_ex.c:594-620`）：`(dir==ds)? vport(port) : (is_lan_or_wifi(port)? vport(port) : wan_flow)`。配合 `to_lan` 决定出口。 | 2 |
| `to_lan` | ctx +58 bit8 | 同上：`(vport(result.port)==rdpa_if_wan0=0)?0:1`（`rdpa_ip_class_ex.c:614`）；`rdpa_if_wan0=0`（`rdpa_types.h:245-262`）。 | 1 |
| `physical_egress_port` | ctx +17 bits19-22 | `info->result.phy_port`（`rdpa_ip_class_ex.c:598`）。pktrunner 不设（memset 0）；默认 0（`BDMF_INDEX_UNASSIGNED=0xff` 仅作哨兵）。 | 0 |
| `drop_eligibility_en`/`drop_eligibility` | ctx +56 bit31 / bit30 | `rdpa_ip_class.c:314-315,318` 与 `rdd_ip_class.c:238-240`：bit0=value、bit1=enabler；非 enabler 时不参与 DP。p208=0。 | 0 |
| `egress_cpu_vport` + `cpu_params_union` | ctx +58 bit15 + +56 bits16-29 | `rdd_ip_class.c:178-184`：仅当 `to_lan && tx_flow∈[RDD_CPU_VPORT_FIRST(9)..RDD_CPU_VPORT_LAST(16)]`（WLAN CPU vport，`rdd_runner_proj_defs.h:47-74`）时置 1 并填 WFD/RnR 元数据；否则写 `tc=0`。 | 0 |
| 有效性（valid） | — | flow result **没有** valid 位；条目有效性在 NATC key 条目的 key[0] bit7（`key16=8002…` 的 `0x80`；M8 add 后 `key_get_rc=0 valid=1`）。 | valid=1 |

**结论（Q1 直接回答）**：
- `l2_size` **不必≥14**；stock 存的是 `l2_hdr_size - 14`，无 VLAN 就是 **0**。
- `fwd_action`=0 表示“CPU trap（不用 trap_reason，而用 `cpu_reason` 字段）”，1=DROP；只在 `actions_vector` bit0(TRAP)=1 时被 fw 读取。
- `actions_vector` **bit0=0 才是“默认转发”**；bit0=1 是“不自动转发，按 fwd_action 决定 CPU trap/drop”。
- `service_queue_mode_miss_union`：无 TRAP 位时为 `service_queue_enabled`（M8/stock 均 0）。
- `to_lan/tx_flow`：M8 填 1/2 满足 `to_lan=(port!=wan0)` 公式，但 **stock 的 US 方向没有任何路径产生 LAN 出口的 to_lan=1+tx_flow∈1..8**（见 §2.3）。
- `phy_egress_port`=0 与 stock pktrunner 默认一致（pktrunner 不填）。
- `cpu_params_union` 仅 WLAN 用，M8 置 0 正常。
- `valid` 不在 result 内（在 key 条目）。

### 2.3 stock 生产路径逐字段对照（pktrunner 一一对应）

`pktrunner_proto.c`（bcm96858，生产）在 `runner_activate_ucast()`（`:834-885`）里：

1. `memset(&ip_flow, 0, sizeof(rdpa_ip_flow_info_t))`（**action=0(none)、actions_vector=0、fwd_action 未设、phy_port=0、trap_reason=0**）。
2. `add_fwd_commands()`（`:467-535`）：
   - `ip_flow.key.ingress_if`：XRDP 下 rx 为 GPON/EPON 或 `IFF_WANDEV` → `rdpa_if_wan0`，否则 LAN/WLAN 对应 `rdpa_if`；
   - `ip_flow.key.dir = (rx_dev->priv_flags & IFF_WANDEV) ? rdpa_dir_ds : rdpa_dir_us`；
   - `ip_flow.result.port`：GPON/EPON/wan→`wan0`/`wan_flow`；NETXL→`wlan`+ssid；ENET→`rdpa_mw_root_dev2rdpa_if(tx_dev_p)`；**`result.wan_flow`** 按需填；
   - **从不设置 `ip_flow.result.action`**（保持 0=none），也**从不设置 `rdpa_fc_action_forward`**。
3. `add_qos_commands()`（`:455-465`）：`result.qos_method = rdpa_mw_pkt_based_qos_get(dir, RDPA_MW_QOS_TYPE_FC, &enable) ? pbit : flow`。
4. `add_l2_commands()`（`:619-735`）：
   - `result.ovid_offset` = `rdpa_vlan_offset_12/16`；
   - `result.l2_header_number_of_tags = blog_p->vtag_num`；
   - `result.l2_header_offset = blog_p->rx.length - blog_p->tx.length - bcmtaglen - extra_llc`；
   - **`result.l2_header_size = blog_p->tx.length + bcmtaglen`**（重写后的 L2 头总长，普通帧 14）；
   - `memcpy(result.l2_header, ...)`（dst/src MAC + 可能 VLAN/ethertype）；
   - `result.action_vec |= llc_snap/pppoe/...`（按需）；WLAN 时填 `wfd/rnr`、`ssid`、`queue_id`。
5. `add_l3_commands()`（`:736-822`）：DSCP 改写→`action_vec|=dscp_remark`；TTL→`action_vec|=ttl`；NAT→`action_vec|=rdpa_fc_action_nat` + `nat_ip=htonl()`、`nat_port=htons()`；GRE→`gre_remark`；DS-Lite→`dslite_tunnel`。
6. `rdpa_ip_class_flow_add(ip_class, &index, &ip_flow)`（`:882`）→ `ip_class_prepare_rdd_ip_flow_params()`（`rdpa_ip_class.c:270-440`）→ **`if (action != forward) fwd_action = rdpa_fwd_act2rdd_fc_fwd_act[action]`**（`:364`：action=0(none) 不在 map 表中 → 数组默认 0 → `fwd_action=0`）→ `ip_class_prepare_new_rdd_ip_flow_params_ex()`（`rdpa_ip_class_ex.c:594-620`：`to_lan/tx_flow/phy_egress_port/l2_hdr_offset`）→ `rdd_ip_class_result_entry_compose()`。

**对照 p208**：

| 字段 | stock（US→WAN 转发） | stock（US→WLAN 转发） | stock（DS→LAN 转发） | p208 key2（US→LAN） |
|---|---|---|---|---|
| `dir`/表 | us/tbl1 | us/tbl1 | ds/tbl0 | us/tbl1 |
| `action` | 0(none) | 0 | 0（`ip_class_post_init` 的 DS IC 上下文 action=forward 只用于 TCAM context，不是 flow result） | （M8 不设 action；compose 只认 actions/fwd_action） |
| `actions_vector` | 0 或 ttl/dscp/nat/...（**无 bit0**） | 同左 | 同左 | 0 |
| `fwd_action` | 0 | 0 | 0 | 0 |
| `to_lan` | **0**（port=wan0→vport 0） | **1**（port=wlan→vport 9..16） | **1**（port=lan） | **1** |
| `tx_flow` | `wan_flow` | `vport(wlan)`=9..16 + `egress_cpu_vport=1` | `vport(lan)`=1..8 | **2（LAN）** |
| `cpu_params_union` | 0 | WFD/RnR | 0 | 0 |
| `l2_offset`/`l2_size` | 18 / 0 | 18 / 0 | 18 / 0 | 18 / 0 |

**唯一异常**：p208 是 **US 表却带 LAN egress（to_lan=1 & tx_flow∈1..8）**，这是 stock 未构造的非标准组合。这是本调研判定的**首选根因候选**。

### 2.4 为什么 `actions_vector=0` 还会 trap（与事实不矛盾的解释）

- 若 fw 的 NATC 命中路径对“US handler 不支持该 egress 形态”走到异常分支，它会用 **result 里的 `cpu_reason`** 作为 trap 原因（`rdd_ip_class.c:147`：`cpu_reason = ctx->trap_reason - rdpa_cpu_rx_reason_udef_0(56)`；M8 填 56 → **0 = `udef_0`**，与 `m2_reason[56]=5` 吻合）。
- 反过来，若 fw 对 `actions_vector & (1<<TRAP)` 的处理走 `action_exception(0xC00)`，`fwd_action=0` 同样会以 `cpu_reason` 字段上报 `udef_0`。两条路都指向 `udef_0`，因此 **仅看 r56 无法区分**“actions 误置 trap 位”还是“该 egress 组合非法而 trap”。但 p208 的 `actions=0`（未置 bit0），所以只剩后者或其它合法性检查。
- `l2_size=0` 是 stock 正常值（见 §2.2），不作为候选。

---

## 3. Q2：runner fw4 与标签线索

### 3.1 标签表（`kernel-4.1.45/kernel-include/sdk/rdp-include/target/rdd/rdd_runner_4_labels.h`）

- 全表 79 个标签中，与 flow-cache/动作相关的关键项：
  - `action_nat_ds = 0xA30`、`action_nat_us = 0xAD8`、`action_exception = 0xC00`、`action_no_fwd = 0x1570`、`action_no_fwd_iptv = 0x15BC`、`action_dei_flow_based = 0x17C4`、`action_dscp_remarking_flow_based = 0xCC4`、`action_ttl_decrement = 0xB80`、`action_default = 0x12B0`、`rule_based_resolution_invoke_bridge_ds = 0x1ED4`、`processing_drop_packet = 0x23A8`、`processing_done = 0x262C`、`processing_layer2_header_copy_* = 0x24F0..0x259C`。
  - **没有任何 `flow_cache`/`trap`/`cpu_reason`/`fwd_action` 标签**（`grep` 全表仅上述命中）。
- SDK `rdd_actions_proj_init()`（`port/rdpa-core/rdd/rdd_init.c:1398-1475`）给出的动作分发表是 fw 语义的权威对应：
  - `flow_actions_arr[0] = action_exception (0xC00)` → **`ACTION_ID_TRAP`(bit0)**；
  - `flow_actions_arr[10] = action_nat_us (0xAD8)` → `ACTION_ID_NAT_US`(bit10)；`[5]=action_nat_ds(0xA30)`；
  - `rule_actions_arr[1] = action_no_fwd (0x1570)` → **rule-based 的 `RULE_BASED_ACTION_VECTOR_NO_FWD`(bit1)**（`rdd_ic_common.c:33-127` 中的 `no_fwd`，来自 TCAM `RULE_BASED_CONTEXT_ENTRY` 的 no_fwd 位，**与 NATC flow result 无关**）。
  - 因此：
    - `actions_vector` bit0=1 → fw 进 `action_exception(0xC00)` → 看 `fwd_action`（0=用 `cpu_reason` trap，1=drop）；
    - `actions_vector` bit10=1 → fw 进 `action_nat_us(0xAD8)`（NAT 改写动作），不是 trap；
    - `action_no_fwd(0x1570)` 只可能由 TCAM rule-based 路径触达，NATC 命中路径不会直接跳到它。

### 3.2 `fw4` 反汇编（`/tmp/fw4.dis`，来源：`port/rdpa-core/rdp_subsystem/runner_fw_4.c`，md5 `66f8c286645ee10ac4ce4c75f7df4383`；与 `projects/PON_6858/firmware_bin/runner_fw_4.c`、`kernel-4.1.45` 中一致；非 G9991 版）

- `0x18A4 ld.b r8,[0x1B6D]` 读 `RDD_FORCE_IC_IP_FLOW`，`0x18AC cbnz` / `0x18B0 jmp 0x29B4`；`0x29B4..0x2A0C` 构造 NATC key/result 缓冲；`0x2A0C natc_lkp.sync r14, r21`；`0x2A18 ld.w r20,[r21]`；`0x2A20 bclr r20,30,+17`（`rnr-asm.py` 语义：`bclr`=位清则分支 → **bit30=0 未命中跳 `0x2A64`**）。
- 包路径 NATC 块 `0x35D8-0x36E4`：`0x35D8..0x360C` 清/填 key 模板（`st.w 0x200,[r19+4]` 等）；`0x3610 natc_lkp.sync r19, r18`（key=r19，result=r18）；**`0x361c ld.w r19,[r18]; 0x3620 andis r0,r19,0x40000000; 0x3624 beq 0x36e0`（bit30=命中；为 0 跳 miss 处理 `0x36E0`）**；命中路径 `0x3628` 起：读 `[r16+128..138]` scratch、`addis r20,r17,4`、`ld.b r18,[r18+r20]`、`andis r0,r18,0x80`，随后为未解码伪指令 `.word 0x04b0801a` 等。
- 含大量未解码操作码 `0x04*`/`0xeb`（`rnr-asm.py` 未覆盖），控制流不完整，**无法仅凭静态反汇编确认 trap 判定条件**；只能确定：命中=结果 word0 bit30=1，且 `actions_vector` 位到 `action_*` 的映射以 §3.1 为准。
- 6856 干净室固件 `vendor/crysister/bcm685xx-packages/bcm6856-rnr-offload/runner/rnr_natc_fastpath.S` 仅可作为一般性参考：它同样以结果 **bit30** 判命中，并用 `bset.0 r8,30` 直接分支；其余布局（32B 结果、result_flags/egress_port）与 6858 不同。

---

## 4. Q3：`ffc=1` 之外，host 还需要哪些配置

### 4.1 配置项审计表（stock vs M8）

| 配置 | stock 4.1.45 位置/值 | M8 现状 | 与 p208 trap 关系 |
|---|---|---|---|
| `RDD_SYSTEM_CONFIGURATION.FULL_FLOW_CACHE_MODE`（byte4 bit7，core4..15 +0x1b68） | `rdpa_system_ex.c:276-277`（`if(ip_class_method==rdpa_method_fc) rdd_full_flow_cache_cfg(1)`）；`rdd_common.c:107-112` | `xrdp_m3_probe_main.c:12894-12945` `xrdp_m3_apply_ffc()` 调 `rdd_full_flow_cache_cfg(1)` 并读回 12 核；p208 全部 `0x80`（`p208-diag-now.txt:5-16`） | ✅ 已生效 |
| `RDD_NAT_CACHE_CFG`（res_offset/context_offset=+4/key_offset/three_tuple/esp） | `rdd_tuple_lkp.c:36-43`（`rdd_nat_cache_init`，写 res/context/key offset）；`rdd_init.c:1284-1296`（`ip_flow` 模块，`.init=rdd_nat_cache_init`） | 由 `data_path_init`→`runner_init`→`rdd_data_structures_init`→`rdd_proj_init` 全量调用（`rdd_init.c:1308-1335`），M8 走同一二进制 | ✅ 执行（含 `context_offset=offsetof(...flow_cache)`） |
| `RDD_NAT_CACHE_CFG.THREE_TUPLE_ENABLE` | `rdpa_ip_class.c:501` 调 `rdd_3_tupples_ip_flows_enable(1)`（`rdd_tuple_lkp.c:126-129`，`RDD_NAT_CACHE_CFG_THREE_TUPLE_ENABLE_WRITE_G`） | **M8 无 `rdpa_ip_class` 对象 → 未调用 → 0** | ⚠️ 真实缺口；仅影响 3-tuple key 类型（`RDD_NAT_CACHE_CFG` bit2），对 5-tuple key2 应无影响。建议 diag 读回并存证。 |
| `RDD_NATC_TBL_CFG`（两个 tbl） | `rdp_drv_natc.c:700-734` `drv_natc_init`→`rdd_ip_class_natc_cfg`：`miss_cache_enable=1`、`key_size=16`、`context_size=64`、key/res 地址 | M8 `natc_init`（`port/xrdp/gen-src/rdp_subsystem/data_path_init.c:1681-1772`）→ `drv_natc_init(&cfg)` 同路径；p208 `m2_natc` 可 add/get/counter | ✅ 一致 |
| key mask 表（`ag_drv_natc_key_mask_tbl_key_mask_set`） | `data_path_init.c:1705/1730` 设 `cfg.mask=NATC_16BYTE_KEY_MASK`；`rdd_runner_proj_defs.h:48` `NATC_16BYTE_KEY_MASK=0xc000`；`ip_class_post_init_ex` 再 `drv_natc_set_key_mask(0xc000)`（`rdpa_ip_class_ex.c:82,508,541`） | M8 `natc_init` 写 `0xc000`（同值） | ✅ 无差异（排除 key mask 假设） |
| `RDD_SYSTEM_CONFIGURATION.FORCE_IC_IP_FLOW`（byte5 bit5） | 仅由 `rdpa_ingress_class` 创建/删除时写 1/0（`rdpa_ingress_class.c:660,701,1429`），stock 默认 0 | p208 byte5=0 | 无差异 |
| `RDD_SYSTEM_CONFIGURATION` 其它字段 | 仅 ds/us `drop_precedence_eligibility_vector`（2×16bit）+ ffc 位（`rdd_data_structures_auto.h:6523-6539`） | M8 未改 | 无关 |
| `rdd_ic_context_cfg(ds, RDPA_FC_DS_IC_RESULT_ID, ...)` | `rdpa_ip_class.c:476-500`，但 `#if !defined(XRDP)` → stock XRDP 也跳过 | 无 | 无关（stock XRDP 同样不调） |
| `fc_bypass_mask |= RDPA_IP_CLASS_MASK_PURE_IP` | `rdpa_ip_class.c:503`（主机 API 层过滤，不进 HW） | 无 | 无关（不参与硬件查表） |
| `dpi_params`（mtu/headroom/queue 数/table 尺寸/xfi/bbh_id_gbe_wan） | `rdpa_system_hw_cfg.c:239-334`：`mtu=RDPA_MTU`、`headroom=RDPA_DS_LITE_HEADROOM_SIZE`、ds/us/svc 队列=QM_QUEUE_SERVICE_QUANTITY(0)+默认、iptv/arl=hash_max_256、`xfi=bcm_misc_xfi_port_get()` | `main.c:1637-1651` 逐项相同（`XRD_QM_SVC_DEFAULT=0` 同 `QM_QUEUE_SERVICE_QUANTITY=0`） | 无差异 |
| vport/bridge/BBH | p205：vport 1..5 与 stock 默认仅 `egress_isolation_map` 差（M8=0x3f，stock=0）；bridge LS/US/DS hit=1；p206 `tx_qos_map` 修复后 LAN↔LAN L2 ARL 转发全通 | `M8-hwaccel-p205-results.md`、`p206-results.md` | L2 通路已验通；与 flow-cache trap 无直接关系 |
| `system_post_init_ex` 的 `cpu_reason_to_tc` | `rdpa_system_ex.c:279-280` + `rdd_ag_cpu_rx_cpu_reason_to_tc_set` for all reasons | M8 只设自用映射 | CPU RX 队列选择，不影响 trap 与否 |
| `ls_fc_enable`（port） | `rdpa_port.c:262` 仅 WLAN 置 1 | 未见相关 | 仅 WLAN |

### 4.2 `def_flow` 的 `forw_mode` 与 `dctx[295]` 解码

- 编码：`rdd_ic_result_entry_compose()`（`port/rdpa-core/rdd/rdd_ic_common.c:33-127`）：
  - `flow_or_port = to_lan ? egress_port : tx_flow`；`flow_based_forward = (forw_mode == rdpa_forwarding_mode_flow)`；`tc_to_q = (forw_mode != flow) && (qos_method == flow)`；`no_fwd` 动作：`action==forward → no_fwd=0`；`action==host → no_fwd=1, no_fwd_action=1, trap_reason=ctx->trap_reason`；`action==drop/none → no_fwd=1, no_fwd_action=0`。
  - `RULE_BASED_CONTEXT_ENTRY_*` 偏置（`rdd_data_structures_auto.h` 宏）：`NO_FWD` byte0 bit1；`NO_FWD_ACTION` byte1 bit1；`FLOW_BASED_FORWARD` byte1 bit0；`TRAP_REASON` byte2 bits2-4；`POLICER_ENABLE` byte2 bit1；`QUEUE` byte2 bit0 + byte3；`TO_LAN` byte4 bit0；`FLOW_OR_PORT` byte5；`RULE` byte6。
- M8 `xrdp_m3_probe_main.c:6337-6375` 构造 `dctx`：`dctx.action = act`（`def_flow_action` 默认 2=host；p205 曾用 2；p208 def_flow_mode=1 且默认日志显示 `dctx` 落在 flow 模式）、`dctx.trap_reason = rdpa_cpu_rx_reason_flow(2)`、`dctx.policer=-1`、`dctx.forw_mode = flow`（选中时）、`rdd_rx_default_flow_cfg(flow_index, ctx_index, &dctx)`。
- p208 `m2_fc` 读 `dctx[295] raw16 = 02 03 08 00 00 00 00 00 00 00 fe 00 00 00 00 00` 解码：
  - byte0 `0x02` → `NO_FWD=1`（自动转发关闭）；
  - byte1 `0x03` → `FLOW_BASED_FORWARD=1`、`NO_FWD_ACTION=1`；
  - byte2 `0x08` → `TRAP_REASON = (0x08>>2)=2`（`rdpa_cpu_rx_reason_flow`）、`POLICER_ENABLE=0`、`QUEUE[8]=0`；
  - 即：默认流上下文是 **“flow-based forward 开启、命中不到时用 flow(2) trap”**，与 p208 观察到 `r2` 不增、`r56` 增一致：trap 是 **NATC 命中后** 由 NATC result 路径产生的。

### 4.3 结论（Q3）

- `ffc=1` 已生效；NATC 表配置、key mask、system cfg、dpi_params、vport/bridge/TM 均与 stock 一致或已被 p206 证明可用。
- **唯一确凿的 host 配置缺口是 `three_tuple_enable=0`**（不影响当前 5-tuple 测试，但上生产前需补）。
- **最可疑的不是 host 缺配置，而是 p208 的 flow 组合形态本身**（US 表 + to_lan=1 + tx_flow=LAN）。
- 仍需 1 个只读 diag（不写代码无法新增，可用既有 `m2_fc`/`m2_natc`/`m1_vport`）排除 `def_flow` 编码与 fw 期望不一致（如 `NO_FWD=1` 是否导致 NATC hit 后仍走 trap）。

---

## 5. Q4：stock 初始化证据 & 6858 是否支持 flow-cache 转发

1. **stock 默认就启用 fc**：
   - `port/rdpa-core/rdpa/rdpa_system.c:105`：`system_pre_init` 默认 `ip_class_method = rdpa_method_fc`；
   - `port/rdpa-core/rdpa/rdpa_mw_sys_init.c:682`、`:856`、`:935`、`:949` 多处同样置 `rdpa_method_fc`（含 G9991/EPON 分支）；
   - `rdpa_system_ex.c:276-277`：`system_post_init_ex` 中 `if (ip_class_method == rdpa_method_fc) rdd_full_flow_cache_cfg(1)`；
   - `rdpa_mw_sys_init.c:203-210`：`ip_class_method==fc` 时 `sys_cfg.car_mode=1`（只影响 egress TM/LLID/tcont 配置，非 flow-cache 转发）。
2. **没有任何 6858 禁用 flow-cache 转发的代码/注释**：`grep "not support" port/rdpa-core/rdpa/rdpa_ip_class*.c` 只命中 `rdpa_l4_filter_index`（L4 filter 未支持），不涉及 fc；`PON_6858` 项目目录中 `rdd_init.c` 与 `port/rdpa-core/rdd/rdd_init.c` 的差异只是 `#ifndef _CFE_` 里新增的调试打印（`diff` 结果，`vendor/broadcom-sdk/rdp/projects/PON_6858/drivers/rdd/rdd_init.c`）；`PON_6858/firmware_bin/runner_fw_4.c` 与 `port` 侧 md5 相同（`66f8c286645ee10ac4ce4c75f7df4383`）。
3. **但仓库里没有 stock 6858 实机跑通 L3 flow-cache 转发的运行日志**：
   - `grep -l "natc\|ffc\|full_flow_cache" port/owrt-test/logs/board-p50.log board-p65.log board-p188*.log board-p126*` 无命中；stock 日志只有 `snap`/init chain 行；
   - `board-p26-full.log` 只证明 OpenWrt 侧加载了 `nft_flow_offload/nf_flow_table`，与 BCM flow-cache 无关；
   - 因此**不能凭离线材料断言“6858 硬件支持 NATC 直转”**，也**没有证据表明“只支持 trap”**。p208 的现象既不支持“必须置 forward 位”，也不能证明“US→LAN 组合非法”，需按 §6 板测。

---

## 6. 旋钮矩阵的方法学问题（必须先修正）

- p208 的 12 个旋钮测试（`p208-knob-scan-summary.txt`、`p208-scan-*`、`p208-fwdact1-*`、`p208-egress-check-*`）在每次 `del`+`addfwd` 后发 1–2 帧，读回 **`hit=0`、`control_raw=0x00000000`**（例：`p208-fwdact1-post.txt`）；`r56` 恒为 5。
- 说明：这些轮次的测试帧**没有命中 NATC**（不是“命中了但换了条件仍 trap”）。可能原因（未证实）：
  1. `del` 后同一 `idx=23897` 立即重加同一 key，硬件对同 bucket 的旧条目/缓存的同步延迟（`ctrl_status.cache_update_on_reg_ddr_lookup=1`）或删除写入的 miss 项残留，直到老化周期前不生效；
  2. 音箱测试脚本发包与读取的间隔/路由/邻居未稳定，帧未真正到 m3lan0；
  3. 计数更新延迟 >20s（p208 已见 20s 读 0、稍后 5），而旋钮轮次读取太快。
- 结论：p208 旋钮矩阵**不能**用来排除任何字段/旋钮。后续测试必须先验证 `hit` 增长（且每次用**新的 UDP sport/dport 或不同 key** 规避同 key 删除残留），再做判定。

---

## 7. Q5：2–3 个单变量决定性板测（最小成本）

> 约束：不改代码、不占板；使用现有 sysfs 参数 + debugfs 文件（`/sys/kernel/debug/xrdp_m3/m2_natc`、`m2_fc`、`m1_vport`、`m1_bridge`、`tx_qos`；`/sys/module/xrdp_m3_probe/parameters/e5_*`）。每次迭代**换一个新 key**（改 dport/sport），并在发包后 **等待 ≥60s** 再读计数（p208 实测 20s 时仍为 0）。每步先做一次“基线命中确认”（默认参数复现 `hit=N` 且 `r56 += N`），再改单变量。

### T1（首选，直接验证“US+LAN egress 组合非法”假设）

- 目的：区分“trap 因为 `to_lan/tx_flow` 组合”还是“所有 US flow 命中都会 trap”。
- 步骤（每次先 `echo del > m2_natc`，等 5s；设置如下 e5 参数；用**新 dport** 生成不同 key；发 30 帧 100ms 间隔；等 60s；读 `m2_natc` 和 `m2_fc m2_reason`；pktmon 看 if20）：

| 步骤 | `e5_to_lan` | `e5_tx_flow` | 其余 | 预期（若假设成立） | 预期（若假设不成立） |
|---|---|---|---|---|---|
| 0（对照，复现） | 1 | -1（→由 tx_vport=2 决定） | 默认 | `hit=30`，`r56 +=30`，if20 0 | 同左（基线） |
| 1 | **0** | **0**（WAN 出口形态） | 默认 | **if20 0 帧但 `r56` 不再增**（若 fw 能硬件转发 WAN 形态，应有重写帧出 tx_vport0；至少不应是 udef_0 trap） | `hit=30` 且 `r56 +=30` |
| 2 | 0 | 2 | 默认 | 同上 | 同上 |
| 3 | 1 | 0 | 默认 | 同 1 | 同上 |

- 判读：
  - 若步骤 1 出现“命中增长但 `r56` 不增”（且 tx_vport 0 处可抓到重写帧）→ **trap 来自 US handler 对 LAN egress 的处理**；后续方向：LAN→LAN L3 应改用 DS 表/走 L2。
  - 若步骤 1 仍 `r56 += N` → 不是 egress 组合，继续 T2。
  - 若任何步骤 `hit=0` → 测试无效，排查删除/重加或发包路径（换 key 再试、等待更久）。

### T2（决定性，区分 `actions/fwd_action/cpu_reason` 是否被 fw 消费）

- 目的：验证“`actions=0` 时 fw 是否真的按 `fwd_action` 语义走”以及 `action_exception(0xC00)` 的真实入口。
- 步骤（key 换新；每步等 60s 读 `hit`/`r56`/`control_raw`）：

| 步骤 | `e5_actions` | `e5_fwd_action` | 预期 |
|---|---|---|---|
| A（基线） | 0 | 0 | hit=N，r56+=N（trap） |
| B | 0 | **1**（DROP） | 若 `fwd_action` 在 actions=0 被消费：hit=N、**r56 不增**、if20 0（静默丢弃）；若仍 r56+=N → fwd_action 未参与 |
| C | **1**（bit0=TRAP） | 0 | 走 `action_exception 0xC00` → hit=N、r56+=N（应仍 trap，作正向对照） |
| D | **1** | **1** | 走 exception + drop → hit=N、**r56 不增** |
| E（可选） | **0x400**（bit10=NAT_US） | 0 | 走 `action_nat_us 0xAD8`：若 NAT 动作为空（`nat_ip=0,nat_port=0`），peek 是否丢包/trap，用于确认 action 位到 fw 标签的映射 |

- 判读：
  - 若 B 的 `r56` 仍增 → 说明 hit 后 trap 并非由 `fwd_action` 字段驱动，而是更早的合法性检查（或 `cpu_reason` 沿另一条路径上报）；这与“US handler 校验失败”更一致。
  - 若 B 不增而 A 增 → `fwd_action=1` 可作为临时“丢弃”验证，并说明 actions=0 时 `fwd_action=0` 就代表 CPU trap（即 fw 认为该 flow 未使能转发 → 可能缺某个使能字段）。

### T3（补验证：`l2_size/l2_offset/VLAN tag` 与 egress 队列）

- 目的：排除 `l2_size=0`/L2 头长度/`l2_offset` 触发的校验失败；同时验证 `tx_qos_map` 下出口队列对 flow-cache 路径是否有效。
- 步骤（key 换新）：
  1. `e5_l2_offset=14`（对比 18） → 若 trap 消失/行为变化，说明 headroom 偏移假设错误；
  2. `e5_l2_hdr_size=18 e5_l2_tags=1`（存 `l2_size=4`，l2_header 带 802.1Q）→ 若 18 出帧而 14 不出，说明 fw 要求“能容纳 VLAN tag 的 L2 大小”，与 `l2_size=0` 有关；
  3. `e5_qos_method=1`（pbit）+ `e5_tc=2`（+ `tx_qos` 回读确认 vport2 的 qos_table_ptr/qm_q）→ 排除 egress 队列/TC 检查导致 trap。
- 判读：任一组合出现“hit=N、r56 不增、if20 pktmon 有重写帧”即可锁定字段；若全部仍 `r56+=N` 且 `hit=N` → 回到 T1/T2 的结论（组合/合法性检查）。

---

## 8. 未知点与风险

1. **fw4 未解码伪指令**（`0x04*`、`0xeb`）导致无法静态看清命中后的 trap 条件与 `l2_size/l2_offset` 的使用；`/tmp/fw4.dis` 为临时产物，仓库内无对应标注工具（`vendor/crysister/.../rnr-asm.py` 仅支持部分 op）。
2. **`phys_egress_port=0`**：stock pktrunner memset 0，但 stock 是否在别处覆盖（例如 `ip_class_attr_flow_add` 前由 `rdpa_mw_flow` 填入物理端口）尚未全树排除；p208 默认 0 且 `to_lan=1`，若 fw 在 `to_lan=1` 时要求 `physical_egress_port` 合法，会成为第二个 trap 诱因（可用 T1 组合同测：设 `e5_phy_egress=1`，p208 试过但 `hit=0` 无效）。
3. **`hit` 计数延迟 >20s** 且 `del→addfwd` 同 key 复测 `hit=0`：不排除硬件对同 bucket 的缓存/删除 miss 项存在时序问题；后续测试务必换 key、等 ≥60s，并记录 `idx` 是否变化。
4. **`bytes=320`**（5 帧×64B）是“命中字节数”的口径（NATC 计数按结果条目/包长统计未证），不影响 hit 判据。
5. **threshold/异常**：p208 有既有 DHD/cfg80211 `WARNING`（`M8-hwaccel-e5-results.md` §10.5），与 xrdp 无关，但会污染 dmesg 读取。
6. **cleanup/复位**：`del` 后 `m2_natc` state 回 0；若测试中途改 e5 参数，务必先 `del` 再改再 `addfwd`，避免旧 result 残留在 DDR。
7. **上生产前的 host 缺口**：`three_tuple_enable=0` 需要在 M8 初始化中补 `rdd_3_tupples_ip_flows_enable(1)`（或 `rdpa_ip_class` 对象等价初始化）；另有 `RDD_NATC_TBL_CFG` 读回留档。
8. **stock 6858 是否实机跑过 L3 flow-cache 转发**无直接运行证据；若 T1 步骤 1 仍 trap，需要接受“该 SDK 的 6858 fw 不支持 LAN↔LAN L3 flow-cache 直转”作为候选结论，并在驱动层改为 L2/DS 策略。

---

## 9. 证据索引（file:line）

### M8 代码/日志
- `port/xrdp/xrdp_m3_probe_main.c:222-224,282`：`def_flow_mode`/`def_flow_action`/`def_flow_sel`/`ffc` 参数定义
- `port/xrdp/xrdp_m3_probe_main.c:6337-6375`：`dctx`（`action`/`trap_reason=flow`/`forw_mode=flow`/`rdd_rx_default_flow_cfg`）
- `port/xrdp/xrdp_m3_probe_main.c:2928-3008`：`xrdp_m3_m2_e5_compose()`（`fwd_action`/`trap_reason=udef_0`/`l2_*`/`phy_egress_port`/`rdd_ip_class_result_entry_compose`）
- `port/xrdp/xrdp_m3_probe_main.c:3010-3075`：`xrdp_m3_m2_natc_do_add_fwd()`（`drv_natc_key_result_entry_add(1,...)`）
- `port/xrdp/xrdp_m3_probe_main.c:3080-3160`：`xrdp_m3_m2_natc_read_state()`（raw64/decode/ hit/bytes/control_raw）
- `port/xrdp/xrdp_m3_probe_main.c:12894-12945`：`xrdp_m3_apply_ffc()`（`rdd_full_flow_cache_cfg(1)` + 12 核读回）
- `port/xrdp/xrdp_m3_probe_main.c:13081-13150`：`run_stage3`（`data_path_init`→`apply_ffc`→`tx_setup`）
- `port/xrdp/xrdp_m3_probe_main.c:2255-2327`：`xrdp_m3_tx_port_setup_one()`（`tx_qos_map`/`rdd_tc_to_queue_entry_set`/`rdd_pbit_to_queue_entry_set`/`rdd_tx_flow_enable`）
- `port/owrt-test/logs/p208-boot-check.txt:11-27`；`p208-diag-now.txt:5-16`；`p208-fwdact1-post.txt`；`p208-egress-check-post.txt`；`p208-knob-scan-summary.txt`；`p208-natc-full.txt`；`p208-natc-k2-post20.txt`
- `docs/plans/M8-hwaccel-e5-results.md` §10.5；`M8-hwaccel-m2-spike-results.md:60-75`（p204e2 hit=5）；`M8-hwaccel-p205-results.md`；`M8-hwaccel-e3b3-results.md`；`M8-hwaccel-p206-results.md`；`M8-hwaccel-recon-l3.md`（早期误判）

### SDK 源码（6858/4.1.45 通用）
- `port/rdpa-core/rdd/rdd_ip_class.c:33-38`（`natc_result_entry_t`）、`:40-127`（`_map_rdpa_to_rdd_actions`）、`:132-246`（compose）、`:248-380`（decompose）
- `port/rdpa-core/rdd/rdd_defs.h:55`（`RDD_PACKET_HEADROOM_OFFSET=18`）、`:164-235`（`rdd_fc_fwd_action_t`/`rdd_fc_context_t` 字段注释）
- `port/rdpa-core/rdd/rdd_data_structures_auto.h:4430-4454`（`RDD_TX_FLOW_ENTRY_DTS`）、`:7934-7953`（`ACTION_ID`）、`:9588-9700` / `:9780-9835` / `:9834-10010`（`RDD_FLOW_CACHE_CONTEXT_ENTRY_DTS` 宏与布局）、`:6523-6539`（`RDD_SYSTEM_CONFIGURATION_ENTRY_DTS`）
- `port/rdpa-core/rdd/rdd_ic_common.c:33-127`（`rdd_ic_result_entry_compose`/rule-based 上下文编码）
- `port/rdpa-core/rdd/rdd_common.c:107-112`（`rdd_full_flow_cache_cfg`）、`:206-257`（`rdd_rx_default_flow_init`/`rdd_rx_default_flow_cfg`）、`:378-389`（`rdd_tx_flow_enable`）
- `port/rdpa-core/rdd/rdd_init.c:970-1075`（`rdd_data_structures_init` 全量流程）、`:1398-1475`（`rdd_actions_proj_init` 动作表）、`:1308-1335`（`rdd_proj_init`）
- `port/rdpa-core/rdd/rdd_tuple_lkp.c:36-43`（`rdd_nat_cache_init`）、`:126-129`（`rdd_3_tupples_ip_flows_enable`）
- `port/rdpa-core/rdd/rdd_runner_proj_defs.h:47-74`（vport 分配）、`:48`（`NATC_16BYTE_KEY_MASK=0xc000`）
- `port/rdpa-core/rdpa/rdpa_types.h:136-145`（`rdpa_forward_action`）、`:245-262`（`rdpa_if`）
- `kernel-4.1.45/kernel-include/sdk/rdp-include/target/rdpa_gpl/rdpa_ip_class_basic.h:58-100`（`rdpa_fc_action_*`；`:65` `rdpa_fc_action_forward` 注释 “Disables forwarding action if set”）
- `port/rdpa-core/rdpa/rdpa_ip_class.c:270-440`（`ip_class_prepare_rdd_ip_flow_params`）、`:476-506`（`ip_class_post_init`）、`:624-634`（`ip_class_attr_flow_add`）
- `port/rdpa-core/rdpa/rdpa_ip_class_ex.c:82`（key mask map）、`:120-185`（readback 语义）、`:313-341`（flow_write 用 compose `:338`）、`:377-425`（flow_add_ex）、`:594-620`（`ip_class_prepare_new_rdd_ip_flow_params_ex`）
- `port/rdpa-core/rdpa/rdpa_rdd_map.c:57-61` / `rdpa_rdd_map_legacy.c:386-390`（`rdpa_fwd_act2rdd_fc_fwd_act`）
- `port/rdpa-core/rdpa/rdpa_system.c:105`（默认 `ip_class_method=fc`）、`:297`（`system_data_path_init`）；`rdpa_system_ex.c:259-280`（`system_post_init_ex`→`rdd_full_flow_cache_cfg(1)`）；`rdpa_system_hw_cfg.c:239-334`（`dpi_params`）
- `port/rdpa-core/rdpa/rdpa_mw_sys_init.c:203-210,682,856,935,949`（`ip_class_method`/`car_mode`）
- `port/rdpa-core/rdp_subsystem/rdp_drv_natc.c:420-440`（result get）、`:485-604`（add）、`:700-734`（`drv_natc_init`）、`:753-765`（`drv_natc_set_key_mask`）
- `port/rdpa-core/rdp_subsystem/data_path_init.c:1695-1772` / `port/xrdp/gen-src/rdp_subsystem/data_path_init.c:1705,1730,1767,1769`（`natc_init` 与 mask 表）
- `port/rdpa-core/rdpa/rdpa_ingress_class.c:660,701,1429`（`FORCE_IC_IP_FLOW`）；`rdpa_ingress_class_ex.c:552-570`（rule-based NATC 上下文，非 flow-cache）
- `kernel-4.1.45/kernel-include/sdk/rdp-include/target/rdpa_gpl/rdpa_cpu_basic.h:78-108`（reason 枚举；41=ip_flow_miss，56=udef_0）
- `kernel-4.1.45/bcmdrivers/broadcom/char/pktrunner/bcm96858/pktrunner_proto.c:455-465,467-535,619-735,736-822,834-885`；`impl1/pktrunner_proto.c:882`
- `kernel-4.1.45/kernel-include/sdk/rdp-include/target/rdd/rdd_runner_4_labels.h`（标签表；无 flow_cache/trap 标签）
- `vendor/broadcom-sdk/rdp/projects/PON_6858/firmware_bin/runner_fw_4.c`（md5 同 port 侧）、`predict_runner_fw_4.c`、`fw_binary_auto.c`（自动生成数组，无源码语义）
- `vendor/crysister/bcm685xx-packages/bcm6856-rnr-offload/runner/rnr_natc_fastpath.S`（6856 干净室固件：bit30 命中）
- `/tmp/fw4.dis`（临时反汇编：`0x18A4-0x18BC`、`0x2A0C-0x2B78`、`0x35D8-0x36E4`；含未解码 op 0x04/0xeb）

---

## 10. p209 后追加：NATC 命中之后的 fw4 路径与 DS→LAN 结果语义（2026-12-31 续查）

> 输入：`docs/plans/M8-hwaccel-p209-results.md`（T-DS：DS 表 vport0→tx_vport2，hit=30/bytes=1920/`control_raw=0x1e000000`，延迟 137–248 s，`m2_reason[56]=0`，if20 pktmon 0 条重写帧；T-US-WAN：US 表 `to_lan=0 tx_flow=0 phy_egress=1`，hit=30，`r56=0`，无重写帧）。反汇编依据：`/tmp/fw4.dis`（`runner_fw_4.c`，md5 `66f8c286645ee10ac4ce4c75f7df4383`；`[PROVEN]/[UNVERIFIED]` 标记来自反汇编器；op 0x04/0xeb/0x50/0x0a/0x40 等未解码）。**本章结论中凡涉及“fw 是否消费 result 的某字段”的部分，静态反汇编不足以定论，均已明确标注。**

### 10.1 p209 观测复核（先钉住事实）

| 观测 | p208 default（`p208-default-egress*.txt`、`p208-natc-k2-*.txt`） | p209 T-DS（`p209-tds-*.txt`） | p209 T-US-WAN（`p209-us-*.txt`） |
|---|---|---|---|
| 表 | US `table1` | DS `table0` | US `table1` |
| key / in_vport | 192.168.1.171:12345→10.0.0.2:54321 UDP，vport1 | 192.168.1.101:12345→10.0.0.2:54321 UDP，vport0 | 192.168.1.100:12346→10.0.0.2:54322 UDP，vport2 |
| result（decoded） | `to_lan=1 tx_flow=2 fwd_action=0 actions=0x0`（`p208-default-egress*.txt`；`p208-natc-full.txt` 的 `actions=0x4` 是 ttl1 旋钮写入的 TTL 位，非默认） | `to_lan=1 tx_flow=2 fwd_action=0 actions=0x0 qos=0 tc=0 phy=0 l2_offset=18 l2_size=0 tags=0 ipv4` | `to_lan=0 tx_flow=0 phy_egress_port=1`，其余同上 |
| NATC hit | 5 / 320 B / `0x05000000` | 30 / 1920 B / `0x1e000000`（命中计数延迟 137–248 s） | 30 / 1920 B（延迟 281 s） |
| `m2_reason[56]` | **+5（trap，udef_0）** | **0（不 trap）** | **0（不 trap）** |
| 出口帧 | 0 | 0 | 0 |

**关键对照**：同样 `to_lan=1 tx_flow=2`，US 表（p208）→ CPU trap `udef_0`；DS 表（p209）→ 不 trap、也不出帧（静默丢包）。`to_lan=0 tx_flow=0 phy=1` 的 US 表（p209 T-US-WAN）→ 不 trap、不出帧。

**p208 旋钮矩阵的方法学更正（重要）**：`p208-knob-scan-summary.txt` 显示 12 个旋钮全部 `m2_reason[56]=5` **恒定不变**，而 `m2_reason[41]`（ip_flow_miss）持续增长、`CAP udp_lines=0`（tag1 除外）。即旋钮轮次里的 1–2 帧**根本没有命中 NATC**（`del` 后对同 key `addfwd` 失败/未重建，见 p209 §3.2），它们走的是"未命中→ip_flow_miss 上 CPU"路径。**因此 p208 旋钮结果不能用于推断任何 result 字段对命中后行为的影响**；现有观测中真正"命中后"的样本只有上表 3 组。

### 10.2 Q1：NATC 命中判定之后 fw4 做了什么（`/tmp/fw4.dis` 证据）

**入口**：`0x18a4 ld.b r8,[0x1b6d]`（`RDD_FORCE_IC_IP_FLOW`，1 字节 @ `IMAGE_4_FORCE_IC_IP_FLOW_ADDRESS=0x1b6d`；host 只有 `rdpa_ingress_class.c:660` 置 1、`:701,1429` 置 0）→ `0x18ac cbnz r8,0x18bc`（强制走规则/IC 路径）；`0x18b0 jmp 0x29b4`（走 flow-cache/ip_flow 路径）。M8 无 ingress_class（`tcam_trap=0`），`FORCE_IC_IP_FLOW=0` → 走 0x29b4。

**0x29b4–0x2b14：ip_flow 模板循环 + 命中/未命中**

- `0x29b4 bclr.1 r17,11,+89`（`r17` 为循环控制/模板位图标志），`0x29b8 ld.h r15,[r19+0]`、`0x29cc ld.h r20,[r19+2]`、`0x29c4 ld.h r14,[r19+4]`：从模板表取出 **key 模板偏移（+4→`r14=r16+key_off`）、result 暂存偏移（+2→`r21=r16+res_off`）、状态偏移（+0→`r15`）**；`0x29e4-0x2a08` 用包元数据（`r16+0xa0`、`r12`、`r17` 位）拼 16B key 写入 `r14`。
- **`0x2a0c natc_lkp.sync r14,r21`**（`lo5=0x04` = 16B key）；**`0x2a18 ld.w r20,[r21]`**；**`0x2a20 bclr r20,30,+17`**：`[r21]`（result word0）**bit30=命中**；bit30 为 0 → 跳 `0x2a64`（miss）。
- **miss 路径 `0x2a64–0x2b14`**：
  - `0x2a64 ld.w r18,[0x23b8]`；`0x2a6c cbz.2 r18,0x2a90`；非 0 时 `0x2a70 oris r18,r19,0x28`（`0x8028`）→ `0x2a74 st.h r18,[r14+4]` → `0x2a78 natc_lkp.sync r14,r21` 二次 lookup（改 key 后的第二次查，对应 host 的 miss-cache/`cache_update_on_reg_ddr_lookup`）；`0x2a84 ld.w r20,[r21]; 0x2a8c bset r20,30,-26`（bit30 set → `0x2a90`）。
  - `0x2a90–0x2b14` 是 **缓存回填（cache fill）**：`0x2a90 ext r19,r20,18,0,0`（bin 号）；`0x2a98 st.b 0x40,[r21+8]`、`0x2aa0 st.h 1,[r21+26]`（填默认 result 的两个字节）；`0x2ab0 movi r18,0x1b00; mulis r19,r19,0x18` → `r23 = 0x1b00 + tbl*0x18`（**`RDD_NATC_TBL_CFG` 区，每表 0x18**）；`0x2adc dma_wr.imm r21, res_addr+bin*64, mode=1, len=64`、`0x2b00 dma_wr.imm r14, key_addr+bin*16, mode=1, len=16` 写回 DDR；`0x2b10 movi r8,0x0129; st.w r8,[r16+r15]` 写状态码 `0x0129`。**注意：这段是 miss 回填，不是命中转发。**
- **hit 路径 `0x2a24–0x2a60`**：`0x2a24 UNVERIFIED op=0x04 (rA=8)` → `0x2a28 movi.hi.z r8,0x8000; 0x2a2c st.w r8,[r16+r15]`（向状态/模板偏移写 0x8000）→ `0x2a30–0x2a54` 读 `ctx[161]` 组地址、执行两条 **`UNVERIFIED op=0xeb`**（`rA=r18=0`，`rB=0xa8` / `0xac`）→ `0x2a60 jmp 0x29c0` 回到循环头。**结论：fw 对 NATC 命中 result 的字段消费全部落在未解码的 op（0x04/0xeb）里，静态上不能证明 `to_lan/tx_flow/fwd_action/queue` 被读或被写到何处。**

**`processing_header_update`（`0x2450–0x262c`）——已证实的静默丢弃门**

- `0x2450–0x24ec`（L2 头拷贝源的选取）：`ld.b r14,[r16+440]`、`ld.b r8,[r16+403]`、`ld.b r19,[r16+304]`、`r23=[r16+404]`、`r15=[r16+405]`、`r18=r16+0x198`；`0x24d4 ld.b r8,[r16+161]`；`0x24dc ext r8,r8,3,2,0`（取 `(ctx[161]>>2)&7`）；`movi r14,0x1280; mulis r8,r8,0x14` → 读 **表 `0x1280`**（20 字节/项）得 `r8 = [r14+r8]`（源偏移高 16 位 / 长度低 16 位），`0x24e8 adds r8,r15,r8; ld.w r8,[r14+r8]` → `dst = r16 + src_off + l2_offset`；`0x24ec UNVERIFIED op=0x04`；`0x24f0–0x2598` 按长度/对齐分派到 8B/4B 块拷贝例程（`processing_layer2_header_copy_{30,22,14,26,18}_bytes_{8,4}_align`，标签 `rdd_runner_4_labels.h` 中 0x24F0–0x259C）。
- **`0x259c–0x25b4`：TX_FLOW 有效性门（关键证据，全部 PROVEN）**

  ```
  0x259c  movi  r15, 0x2200          ; IMAGE_4_TX_FLOW_TABLE_ADDRESS
  0x25a0  ld.h  r18, [r16 + 342]     ; u16 idx（注意是 ld.h，索引 16-bit）
  0x25a4  ld.b  r8,  [r16 + 304]
  0x25a8  adds  r14, r16, r23        ; r23 = ctx[404]
  0x25ac  ld.b  r15, [r15 + r18]     ; TX_FLOW[idx] : bit7=VALID, bits0-6=qos_table_ptr
  0x25b0  adds  r14, r14, r8
  0x25b4  bclr  r15, 7, -114         ; VALID==0 -> word 2413-114=2299 -> byte 0x23EC
  ```
  `0x23ec: jmp 0x23a8`，`0x23a8` = `processing_drop_packet`（`ext r8,r11,10,22,0` 取 drop reason；`movi r14,0x30; movi r18,0; bb_msg cmd=0x07`；`call 0x140`；`st.b r17,[r16+336]`；`jmp 0x263c`）→ **包被直接丢弃，只产生内部 drop 通知，不产生 CPU 包 trap（`m2_reason[*]` 不增长）**。这与 p209 T-DS / T-US-WAN 的“hit=30、r56=0、0 出口帧”完全一致。
- `0x25b8–0x25f8`（VALID=1 后续）：`r15=0x6e - ctx[304]`；`r20=ext(ctx[?],14)`；`cmp r20,r15; ble → 0x25d4`；`0x25cc subis r19,r23,0x12`（**硬编码 18 字节 headroom**）；`0x25e8 bset r8,1,+182`（→ 0x27EC）；`0x25f8 dma_wr r14,r18,r15,mode=2,flags=0x17`（写回 L2 头）；`0x2614 ld.h r14,[r16+344]; 0x261c bset r14,15,+114`（→ 0x27EC）。
- **`TX_FLOW` 项只有 1 字节：`valid:1`(bit7) + `qos_table_ptr:7`(bits0-6)**（`rdd_data_structures_auto.h:4430-4470`，`RDD_TX_FLOW_TABLE_SIZE=320`）。**没有** bbh_channel/queue/egress_tm/flow2port 字段；队列由 `qos_table_ptr` 指向的 DS/US `TC_TO_QUEUE` 或 `PBIT_TO_QUEUE` 表 8 项之一给出（每项 1 字节 = 字节队列号）。
- **关于 idx 的编码**：host 侧启用 TX_FLOW 用的是 `PORT_OR_WAN_FLOW_TO_TX_FLOW(port,dir)`（`rdd_common.h:55-57`：US→`flow`，DS→`0x100|flow`）；M8 `tx_qos` 与 `def_flow` 日志也用 `0x100|vport`；`rdd_tx_flow_enable`（`rdd_common.c:378-389`）写同一个索引。统计上合理推测 fw 用 **`(to_lan ? 0x100 : 0) | tx_flow`**。但注意：
  - `ctx[342]` 的**已知写者不在 flow-cache hit 段**：反汇编里只有 `0x21a4 st.h r20,[r16+342]`（`r20 = u16 @ ([0x1a90] + (ctx[336]&0x1FF)*16) + 4`，即一张 16B 记录表的第 4 字节，属规则/分类路径 0x20c0–0x2260）和 `0x21d0 st.h r18,[r16+342]`（`r18 = ctx[444]`，条件 `ctx[376]&0x80000000`）；`0x2a24–0x2a54` 未出现对 `[r16+342]` 的可见写。**若 hit 路径不在未解码 op 里写 ctx[342]，则 header_update 用到的 idx 来自分类/默认流上下文（而非 NATC result）**——M8 默认流 `dctx` 的 `flow_or_port=0/egress_port=0/tx_flow=0`，此时 idx 可能是 0（TX_FLOW[0] 在 p209 是 valid=1，见 10.4）或别的值。
  - result 的 64B 被 `natc_lkp` 写到 `r16+res_off`（模板表在 DRAM，反汇编无法得知 `res_off`）；**fw 全文中没有任何直接的 `ld ... [r?? + 56..60]`**（grep 无命中），只有 `[r21+8]`（0x2a98 写 0x40）与 `[r21+26]`（0x2aa0 写 1）两处显式偏移。若 fw 通过 `r16 + (res_off + k)` 读 result 字段，则这些读取在反汇编里表现为普通的 `[r16+常量]`，静态上无法与 packet ctx 字段区分。**所以“result 的 to_lan/tx_flow 被 fw 读走”无法从静态反汇编证实。**
- **另一处 `natc_lkp.sync`（规则/分类 NATC，0x35d8–0x36e4）**：`0x35ec ld.b r22,[r16+343]; 0x35f0 ld.b r23,[r16+342]` 乘 512 生成 16B 规则 key（word1=0x200、word4=(乘积&0x1ff)<<16），`0x3610 natc_lkp.sync r19,r18`，`0x3620 andis r19,0x40000000`（bit30 命中）；命中后读 `ctx[132]/[128]`、`ld.b [r18+4+r17]` bit7（`0x3644/0x3650`）、查 `0x2340`（`VLAN_ACTION_GPE_HANDLER_PTR_TABLE`）并写 `ctx[136]/[144]`。这是与 ip_flow 不同的一套规则 NATC，p209 的命中走哪一套静态不可知（无 trace）。

**Q1 结论**：
1. 静态可证：命中后若走到 `processing_header_update`，它读 `ctx[342]`（u16）→ `TX_FLOW[0x2200+idx]`，仅判 bit7 VALID；VALID=0 时经 `0x23ec→0x23a8` 静默丢弃（无 CPU trap）。VALID=1 时继续 L2 头拷贝（表 0x1280 + 18B headroom）与长度检查，后续出口（BBH_TX/队列）在此函数之外。
2. 不可证：fw 是否把 result 的 `to_lan/tx_flow` 写进 ctx[342]（hit 消费在未解码 op 0x04/0xeb 内；result 字段无直接偏移读取）。
3. `TX_FLOW` 表项除 VALID/qos_table_ptr 外没有别的字段，**不存在"TX_FLOW 缺 bbh_channel/queue"的问题**；队列选择由 qos_table_ptr→TC/PBIT_TO_QUEUE 决定。

### 10.3 Q2：stock DS→LAN 单播转发 result 应为何值（逐字段对照 p209）

stock 依据：`pktrunner_proto.c`（bcm96858 生产路径，见 §2.3）+ `rdpa_ip_class_ex.c:594-620`（`ip_class_prepare_new_rdd_ip_flow_params_ex`）+ `rdd_ip_class.c:132-251`（compose）。

| 字段（result 字节偏移） | stock 语义/来源 | stock DS→LAN 应为何值 | p209 T-DS 实际 | 评估 |
|---|---|---|---|---|
| `natc_control`（0–3） | host 不写；硬件写（命中计数在 BE u32：M8 的 `control_raw=hit<<24` 是 CPU LE 读 `00 00 00 1e`） | HW 管理 | `0x1e000000`（=hit 30） | 正常 |
| `fwd_action`（4 bit31） | 仅 `actions_vector` bit0(`rdpa_fc_action_forward`=ACTION_ID_TRAP 的位) 置位时生效：0=CPU trap（reason=`udef_0+cpu_reason`），1=DROP（`rdd_rdpa_map.c:57-61`） | stock pktrunner 不置 action/forward（`action=none=0`）→ 0，**且该位不参与** | 0 | 与 stock 相同；但 p208（同动作位、不同表/方向）却 trap，说明 fw 对该位的消费另带条件 |
| `actions_vector`（22–23） | pktrunner 只置 dscp/ttl/nat/gre/pppoe/llc_snap/dslite 位，**不含 bit0**（`add_l2/l3_commands`） | `0x0000`（需 TTL 递减时 0x0004） | 0（p208 default 0；`p208-natc-full` 的 0x4 是 ttl1 旋钮） | 与 stock 相同 |
| `service_queue_mode_miss_union`（4 bit30）/`service_queue`（4 bits24-26） | compose 仅当 `!(actions & (1<<ACTION_ID_TRAP))` 时写 `service_queue_enabled`；stock pktrunner memset 0（impl1/XRDP 无 service queue；impl2 才 `0xff`） | 0 / 0 | 0 / 0 | 同 stock |
| `qos_mapping_mode`（17 bit18） | `= result.qos_method`；`rdpa_qos_method_flow=0`、`pbit=1`（`rdpa_types.h:152-156`）；pktrunner 按 pkt-based qos enable 选 | 0（无配置→flow-based） | 0 | 同 stock |
| `traffic_class`（24）/`queue`（队列号） | `ip_class_prepare_rdd_ip_flow_params`：LAN 调 `_rdpa_egress_tm_lan_port_queue_to_rdd(port, result.queue_id,&rc,&priority)` → `traffic_class=priority`；`qos_method=flow` 用 `TC_TO_QUEUE`[qptr]，`pbit` 用 `PBIT_TO_QUEUE`[qptr]；pktrunner 另设 `result.queue_id=SKBMARK_GET_Q_PRIO(mark)` | 0（默认 pbit/priority 0；qptr 决定表） | `qos=0 tc=0` | 同 stock；p206 bridge 用 qptr1/tc0→qm_q161 已通 |
| `physical_egress_port`（16 bits28-31） | `rdd_egress_phy_t`：LAN=0, WAN=1, DSL=2, WLAN=3（`rdd_defs.h:237-245`）；pktrunner 不写（=0=LAN） | 0 | 0 | 同 stock（`to_lan=1` 时是 LAN；US-WAN 的 1 也合理） |
| `l2_offset`（20 bits24-31? 见宏） | `result.l2_header_offset + RDD_PACKET_HEADROOM_OFFSET(18)`；pktrunner `l2_header_offset = rx.length - tx.length - bcmtaglen - llc`（无 VLAN/LLC 同长 = 0） | 18 | 18 | 同 stock |
| `l2_size`（21） | 主机 API `l2_header_size=14` → `l2_size = l2_hdr_size - 14 = 0`（**0 表示无额外 L2 变更，不是“不拷贝”**）；pktrunner `l2_header_size = tx.length + bcmtaglen`（如 14） | 0 | 0 | 同 stock |
| `l2_tags`（19 bits0-1） | pktrunner `= vtag_num`（无 VLAN=0） | 0 | 0 | 同 stock |
| `l2_header[0..29]`（26–55） | pktrunner 把 `tx` 的完整 L2 头（dst+src MAC、可选 VLAN、EtherType，最多 30B）拷入 | `00e01a5c24a6 207852c97d3c 0800` | 同 | 同 stock |
| `outer_vid_offset`/pbit remap/`is_wfd`/`ssid` | pktrunner 仅 WLAN 或 VLAN 时写 | 0 | 0 | 同 stock |
| `ip_version`（17 bit23） | `key.dst_ip.family`（IPv4=0） | 0 | 0 | 同 stock |
| `ecn`(16 bits16-17)/`dscp`(16 bits18-23) | 仅 dscp remark 时写 | 0 | 0 | 同 stock |
| `nat_port`（4 bits0-15）/`nat_ip`（12）/checksum delta（8/12） | 仅 NAT 动作（`action_vec|=nat`）时写；`rdd_connection_checksum_delta_calc` | 0 | 0 | 同 stock（p209 测试是 L2 转发而非 NAT） |
| `drop_eligibility`（56 bits30-31） | `result.drop_eligibility`（0=non-drop-eligible） | 0 | 0 | 同 stock |
| `cpu_params_union`/`egress_cpu_vport`（56 bits16-29 / 58 bit15） | 仅 `to_lan && tx_flow∈[RDD_CPU_VPORT_FIRST(9)..LAST(16)]`（WLAN CPU vport）写；LAN vport=2 不走 | 0 | 0 | 同 stock |
| `cpu_reason`（4 bits27-29） | `trap_reason - udef_0(56)`；仅 CPU/host 动作时有意义 | 0（`trap_reason=udef_0`→0；p208 由此 trap 为 `56+0=56`） | 0 | 同 stock（但 fw 是否使用需动态确认） |
| `to_lan`（58 bit0） | `ip_class_prepare...ex`：`(vport(port)==rdpa_if_wan0(0))?0:1`；pktrunner 只在 `dir=ds` 的 flow 隐含 1（US flow 的 `to_lan` 留 0） | 1 | 1 | 同 stock |
| `tx_flow`（59） | `(dir==ds)? vport(result.port) : (lan_or_wifi? vport : result.wan_flow)`；8-bit | 2（m3lan1=vport2） | 2 | 同 stock |

**Q2 结论**：p209 T-DS 的 `result` 逐字段与 stock `pktrunner` + `ip_class_prepare` 生产路径**一致**，没有发现“填错”的字段。因此问题不在 result 组装，而在 **fw 对 result 的消费路径**或 **fw 期望的 host 前置表**。

### 10.4 Q3：前置条件与缺少的东西

1. **TX_FLOW 表**：
   - M8 已启用：`0x101/0x102/0x105`（`p208-tx-qos.txt`：`valid=1 qos_ptr=0/1/2`；`main.c:2357-2402`）以及 **`TX_FLOW[0]`（US flow 0）**——`xrdp_m3_sfp_dp.c:416 rdd_tx_flow_enable(0, rdpa_dir_us, 1)`，p209 基线 `sfp_diag[init] TX path=1 ready=1 us_q=0 ... txflow0_raw=0xa0(valid=1 qos_ptr=32)`（`p209-baseline.txt:18`）。`qos_ptr=32` 是 US 表起始偏移（`RDD_DS_QOS_MAPPER_ID_MAX_TABLES=32`，`rdd_qos_mapper.h:11-14`），对应 `tc0→us_q=0`。
   - 其余 `TX_FLOW[1..319]`（除 0x101/0x102/0x105）为 **valid=0 / qos_ptr=64**（`rdd_qos_mapper_init`，`rdd_qos_mapper.c:47-78`）。
   - 因此：若 fw 用 `(to_lan<<8)|tx_flow`：T-DS→`0x102`（valid=1）、T-US-WAN→`0`（valid=1）——**两者均应过 VALID 门**；若用裸 `tx_flow`：T-DS→`2`（invalid→静默丢）、T-US-WAN→`0`（valid）。**p209 两者都无出口**，说明要么 fw 的 idx 编码对两者都取到无效项（如 `2` 与 `0x100`?），要么丢包发生在 TX_FLOW 门之外（或在到达该门之前 hit 路径已结束）。这是最需要单变量证伪/证实的点。
   - TX_FLOW 项没有其它字段可缺；`TX_FLOW[0x2200+idx]` 一旦 idx>319 会越界读其他表（不应发生）。
2. **qos_mapper**：p206 已证 DS qptr1/tc0→qm_q161 通路工作；flow 路径复用同一表，只要 idx 对就应通。
3. **l2_header 拷贝 / `l2_size=0` / headroom**：由 `processing_header_update` 看，拷贝长度并不直接取 `l2_size`（`l2_size` 是否被 fw 读取在静态上**未定位**）；它用表 `0x1280` + `ctx[161]/[304]/[405]`，且 `l2_offset` 参与 `dst` 计算，`0x25cc` 另有硬编码 `-18`（`RDD_PACKET_HEADROOM_OFFSET=18`）。`l2_size=0` 不是异常（stock 也是 0）；headroom=18 与 stock `dpi_params` 相同（`rdpa_system_hw_cfg.c:239-334`），且 p206 bridge 路径同样依赖 headroom 并成功 → **低概率**。
4. **缺少的 host 配置（stock 4.1.45 有而 M8 无）**：
   - `rdd_3_tupples_ip_flows_enable(1)`（写 `RDD_NAT_CACHE_CFG` 的 `three_tuple_enable`，`rdd_tuple_lkp.c:36-43,126-129`）：stock XRDP 4.1.45 在 `ip_class_post_init` 中**无条件**调用（`rdpa_ip_class.c:503-505`，在 `#if !defined(XRDP)` 之外）；但 M8 从未创建 `rdpa_ip_class` 对象 → 从未调用。**该项影响 3-tuple/pure-IP flow，对 5-tuple NATC key 命中是否必需未知，但它是 M8 与 stock 初始化清单里最明确的一条差异**。
   - `rdd_ic_context_cfg(rdpa_dir_ds, RDPA_FC_DS_IC_RESULT_ID, forward)`：stock 只在 `#if !defined(XRDP)` 下做（`rdpa_ip_class.c:487-499`）→ XRDP 也不需要。
   - `fc_bypass_mask |= RDPA_IP_CLASS_MASK_PURE_IP`：host 逻辑，不影响。
   - `ip_class_attr_flow_add_ex` 的 `ip_flow_key_validate` / `dscp/opbit/ipbit` 等：M8 手工组装的 key/result 已通过 `drv_natc_key_result_entry_add` 且 hit 增长，无缺失证据。
   - `service_queue_id`：stock bcm96858 pktrunner memset 0，impl2 才 0xff → 无影响。
   - `RDD_NATC_TBL_CFG`（`miss_cache_enable/key_size/context_size/addr`）：`drv_natc_init`→`rdd_ip_class_natc_cfg`（M8 `natc_init` 已走）且 hit 增长证明查找通路 OK。
   - `RDD_SYSTEM_CONFIGURATION.full_flow_cache`：已=1（p208/p209 `ffc=1`）。该表只有两个 drop 向量 + 该 1 bit（`rdd_data_structures_auto.h:6523-6539`），没有别的 host 开关可缺。
5. **`def_flow` 的 `forw_mode`/`flow_based_forward`**：M8 `dctx[295]` `02 03 08 00...` 表示 `no_fwd=1, flow_based_forward=1, no_fwd_action=1, trap_reason=2(flow)`（`rdd_ic_common.c:33-95` 与 `RDD_RULE_BASED_CONTEXT_ENTRY_*` 偏移对照）；`flow_based_forward=1` 即 `forw_mode=flow`，stock 4.1.45 的默认流也走 flow 模式（`forw_mode` 编码见 §4.2）。M8 def_flow 的 `flow_or_port=0`/`tx_flow=0`/`to_lan=0` 是否会被 header_update 当作 TX_FLOW 索引（→0）取决于 10.2 的未解码路径。

### 10.5 Q4：最可能原因排序 + 下一步实验

**原因排序（按与现有证据的吻合度）**

1. **H1（高）：flow-cache hit 没有把 result 的 egress（`to_lan/tx_flow`）送进 `ctx[342]` → header_update 取到无效 TX_FLOW 项 → `0x25b4` 静默丢包。**
   证据：fw 可证丢包路径 0x25b4→0x23ec→0x23a8 与 p209 的“hit↑、r56=0、0 出口”完全吻合；`ctx[342]` 的可见写者只在规则/分类路径（0x21a4/0x21d0），hit 段（0x2a24–0x2a54）没有可见写；M8 仅有 4 个 TX_FLOW 项有效。若 idx 落入无效项即丢，无需任何 trap 计数。**p208（US+to_lan=1）会 trap 而 p209 T-DS（DS+to_lan=1）不 trap**，也说明 fw 对 US/DS 命中走了不同分支（US 组合触发 CPU trap 校验；DS 组合进入 egress 流程后卡在 TX_FLOW 门）。
2. **H2（中）：p209 T-DS 失败发生在 header_update 之前（未解码 hit 段 0x2a24–0x2a54），命中后仍需额外条件才进入转发**（例如需要 `RDD_NAT_CACHE_CFG.three_tuple_enable=1` 或其它 host 初始化），否则结果只更新计数/缓存、流程继续走到丢弃。**需先排除 H1。**
3. **H3（中低）：`TX_FLOW[0]`/`qos_ptr=32(US)` 在 flow 路径下的队列映射/`us_q=0` 与 `sfp_dp` 的 `tx_qos` 未配对**，导致过门后在队列/TM 处丢——p206 只验证了 DS 路径（qptr1），**US qptr32→us_q0 从未验证过**；T-US-WAN 可能单独受此影响。
4. **H4（低）：`l2_size/l2_offset/headroom` 或表 0x1280 拷贝在 flow 路径长度检查被丢**（0x25e8→0x27ec）。p206 bridge 成功、stock 生产路径 `l2_header_offset=0→+18`、`l2_size=14-14=0` 与 M8 相同，概率低。
5. **H5（低）：`actions_vector=0/fwd_action=0` 极性误设**——但 stock pktrunner 生产代码同样 `action=none`、无 forward 位，且 `rdpa_fc_action_forward` 注释明确“置位=禁用转发”，**基本排除**（p208 的 r56 trap 是另一条件触发，不代表应设 forward 位）。

**下一步单变量实验（新 key；命中计数延迟 137–281 s，建议发完包后每 60 s 读一次、≥6 次为止，不早下结论）**

- **E-A（免改码、1 轮，立刻可做）：把 DS 表入口从 vport0(SFP) 换成 vport1(if14/m3lan0)**，其余字段/旋钮全默认（`to_lan=1 tx_flow→2 actions=0 qos=0 tc=0 phy=0 l2_offset=18 l2_size=14`）。
  - 命令：`echo 'addfwd ds 192.168.1.171 10.0.0.2 12350 54330 17 1 2' > /sys/kernel/debug/xrdp_m3/m2_natc`（用新 sport 12350/dport 54330；主机 if14 加 `route 10.0.0.2/32 via 192.168.1.77` 与永久邻居）；发 30×16B UDP；等 ≥300 s 读 `m2_natc`（hit=30？）、`m2_reason`、`tx_qos`、`if20` pktmon。
  - 判读：若 if20 出现重写帧 → 问题在 **vport0/SFP 入口或 `def_flow` flow0**，不在 DS flow egress 通用路径；若仍 0 帧且 r56=0 → flow egress 通用缺陷，进 E-B。
  - 同轮可加做对照：`echo 'addfwd ds 192.168.1.171 10.0.0.2 12351 54331 17 1 2'` 仅此一条即可（不要同时改参数，避免再犯 p208 旋钮“未命中”错误：**每条 key 都要确认 `hit` 真增长后再看出口**）。

- **E-B（需小改驱动/新 debugfs 写命令；单变量验证 H1）**：给 `m2_natc` 加 `txflow_fill`（或写 `tx_qos` 的 wo 命令），把 `TX_FLOW[1..319]` 中未启用的项全部置 `valid=1, qos_table_ptr=1`（DS vport2 表）并同时保留 `[0]=valid,qptr=32`、`[0x101/0x102/0x105]` 原值。然后做 **新 key** 的 DS 测试（同 E-A 配置）：
  - 若出重写帧 → **H1 成立**；再用二分（只开 `[2]`、只开 `[0x100]`、只开 `[0x101]`…）确定 fw 实际使用的 idx 编码（`(to_lan<<8)|tx_flow` / 裸 `tx_flow` / 其它）。
  - 若仍无帧 → H1 排除，转 H2/H3。

- **E-C（与 E-B 同一次构建，免额外轮次）**：在驱动 early 或 debugfs 增加一次性 `rdd_3_tupples_ip_flows_enable(1)` 并读回 `RDD_NAT_CACHE_CFG`（`0x1b78+0x28` 附近，`three_tuple_enable` bit2）确认 0→1；用新 key 做同样 DS 测试。同时用现有参数 `e5_tc=1`（不改码）做一次对照（qptr1 表的 tc1 项在 p208 回读为 01，与 tc0 相同；若 e5_tc=1 结果不同则可推断 fw 走 pbit/tc 的哪一侧）。
  - 预期：E-B 无效而 E-C 有效 → 缺 `three_tuple_enable`（H2/H3）；两者都无效 → 问题在未解码 hit 消费或其它 host 表，需上板 rnr trace（`rnr_trace_ms` 参数）或 QEMU/固件仿真。

- **E-D（补验证 `to_lan/tx_flow` 是否被消费；若 E-B 证实 H1 则不需要）**：p208 已观察 `US 表 + to_lan=1 → r56 trap`。用**新 key** 在 **DS 表**复现该组合（`e5_to_lan=1 e5_tx_flow=2` 默认即 DS 正常组合）已做过（T-DS）；可改做 **US 表 + to_lan=1 且 tx_flow=5/其它** 看 r56 是否仍增，从而区分 `to_lan=1` 还是 `tx_flow` 触发 trap。

**风险提示（本轮不改码期间）**：所有测试用**新 key（新 sport/dport）**；`del` 只能删最后一次 addfwd 的 idx 且对同 key 重加会 `add_rc=-1`（p209 §3.2）；每次判定前必须确认 `m2_natc` 的 `hit>0`（等待 ≥300 s），否则会把“未命中→ip_flow_miss”误读为旋钮无效（p208 旋钮矩阵教训）。

### 10.6 新增证据索引

- `docs/plans/M8-hwaccel-p209-results.md` 全文（§1 T-DS、§2 T-US-WAN、§3 异常 1–4、§5 证据路径）
- `port/owrt-test/logs/p209-baseline.txt:9-18`（def_flow 5 条、`sfp_diag[init] ... txflow0_raw=0xa0(valid=1 qos_ptr=32)`）
- `port/owrt-test/logs/p209-tds-add.txt:4-6`、`p209-tds-actions-add.txt`、`p209-us-setup.txt`（p209 result 原始/decoded）
- `port/owrt-test/logs/p208-tx-qos.txt:3-5`（TX_FLOW 0x101/0x102/0x105 valid=1 qptr=0/1/2）
- `port/owrt-test/logs/p208-natc-full.txt`（`actions_vector_rdd=0x4` 为 ttl1 旋钮样本）、`p208-default-egress*.txt`、`p208-knob-scan-summary.txt`（r56 恒 5、r41 增）
- `port/xrdp/xrdp_m3_sfp_dp.c:380-440`（`sfp_dp_us_tx_setup`：`rdd_tc_to_queue_entry_set(0, US, 0, us_q)`、`:416 rdd_tx_flow_enable(0, rdpa_dir_us, 1)`、US basic scheduler bbh=8）、`:1157-1161`（`txflow0_raw` 回读）
- `port/xrdp/xrdp_m3_probe_main.c:2357-2402`（DS 每口 `rdd_tc_to_queue_entry_set`/`rdd_pbit_to_queue_entry_set`/`rdd_tx_flow_enable(port+1,ds,1)`）、`:2928-3008`（`xrdp_m3_m2_e5_compose`）、`:3083-3095`（addfwd 日志）
- `port/rdpa-core/rdd/rdd_data_structures_auto.h:4430-4470`（`RDD_TX_FLOW_ENTRY_DTS`：valid:1 + qos_table_ptr:7，表长 320）、`:9588-10010`（`RDD_FLOW_CACHE_CONTEXT_ENTRY_DTS` 字段偏移）
- `port/rdpa-core/rdd/rdd_qos_mapper.h:11-14`、`rdd_qos_mapper.c:42-78`（`QM_QUEUE_TO_BYTE_QUEUE`、drop 表初始化、TX_FLOW qptr 全 64=unassigned）
- `port/rdpa-core/rdd/rdd_defs.h:55`（`RDD_PACKET_HEADROOM_OFFSET=18`）、`:164-245`（`rdd_fc_context_t` 注释、`rdd_egress_phy_t{LAN=0,WAN=1,DSL=2,WLAN=3}`）
- `port/rdpa-core/rdd/rdd_common.h:55-57`（`PORT_OR_WAN_FLOW_TO_TX_FLOW`）、`rdd_common.c:378-389`（`rdd_tx_flow_enable`）
- `port/rdpa-core/rdd/rdd_tuple_lkp.c:36-43,126-129`（`rdd_nat_cache_init`、`rdd_3_tupples_ip_flows_enable`）
- `port/rdpa-core/rdpa/rdpa_ip_class.c:476-513`（`ip_class_post_init`：XRDP 下仅跳过 DS IC context，`rdd_3_tupples_ip_flows_enable(1)` 仍执行）
- `port/rdpa-core/rdpa/rdpa_types.h:152-156`（`rdpa_qos_method_flow=0/pbit=1`）、`:136-145`（`rdpa_forward_action`）
- `kernel-4.1.45/bcmdrivers/broadcom/char/pktrunner/bcm96858/pktrunner_proto.c:455-465,467-535,619-735,736-822,834-885`（stock 生产 result 字段来源）
- `/tmp/fw4.dis`：`0x18a4-0x18bc`（FORCE_IC_IP_FLOW 分支）、`0x29b4-0x2b14`（ip_flow 模板循环 / `natc_lkp.sync` 0x2a0c / hit bit30 0x2a20 / hit 未解码段 0x2a24-0x2a54 / miss 0x2a64-0x2b14 / cache-fill dma 0x2adc,0x2b00）、`0x2450-0x262c`（`processing_header_update` 含 TX_FLOW 门 0x259c-0x25b4）、`0x23a8-0x23ec`（`processing_drop_packet` 与跳入点）、`0x21a4/0x21d0`（`ctx[342]` 写者）、`0x35d8-0x36e4`（规则 NATC 路径）、`0x2614/0x261c`（ctx[344] 门）

## 11. p210 后追加：命中后的 fw4 消费路径、result 布局实测与 p211 单变量实验（2026-12-31 续查，草稿）

> **二次续查更新（见 §12）**：本节 11.2/11.4 中“fw4 未见到读/消费 result 字段的指令、`0x1d94–0x1df4` 段未发现”的结论**已被证伪** —— fw4 在 `0x1d94–0x1df4` 明确消费 `to_lan/tx_flow/queue/actions_vector` 并写 `ctx[342]`。`11.2` 的 `0x2a24` 段、`11.4` 第 2/3/5 条、`11.5` 第 1/2 条以 §12 为准；其余部分（p210 结果复核、result64 逐字节布局、命中延迟 ≥360 s）仍有效。

> 输入：`docs/plans/M8-hwaccel-p210-results.md`、`port/owrt-test/logs/p209-*.txt`、`p210-*.txt`、`p208-natc-full.txt`；重反汇编 `/tmp/fw4.new.dis`（`rnr-asm.py disasm /tmp/fw4.bin`，3271 行，含 `[PROVEN]/[UNVERIFIED]` 标记；fw 仍为 `runner_fw_4.c` md5 `66f8c286645ee10ac4ce4c75f7df4383`）。**凡标 `U` 者为静态/日志不能定论、需动态验证的项。**

### 11.1 p210 结果复核：H1/H2 的“直接”形式已证伪

| 试验 | 配置 | NATC hit/bytes | `m2_reason[56]` | 重写出口帧 |
|---|---|---|---|---|
| p210-A（`e5_3tup=1`，只开 `RDD_NAT_CACHE_CFG.three_tuple_enable`，不 fill） | DS 表，同 p209 key | hit=30 / 1920 B | 0 | 0 |
| p210-B（`e5_3tup=1` + `txflow_fill 1 319 1`，填充后 `valid_count=320`、保留原 0/0x101/0x102/0x105） | DS 表，新 key | hit=30 / 1920 B | 0 | 0 |
| p210-E-A（`in_vport=1`） | 绕过 | hit=0 | 0 | CPU 回 ICMP net unreachable（走 `ip_flow_miss` 上 CPU） |

- **对 §10 假设的影响**：
  - H1 的“`TX_FLOW[idx]` 因未开 `three_tuple`/未 fill 而无效”**不成立**：p210-B 把 `TX_FLOW[1..319]` 全置 valid（`TX_FLOW[0]`、`0x101/0x102/0x105` 原本有效），命中后仍 0 出口、r56=0。
  - **H1 剩余形式**：若 fw 的 idx 取到 `>=320` 或 `ctx[342]` 为未初始化垃圾值，则 `TX_FLOW[0x2200+idx]` 读到别处、bit7 可能为 0 → `0x25b4` 静默丢。该形式只能靠导出/观测 `ctx[342]` 验证（见 11.5）。
  - H2（命中段 0x2a24–0x2a54 内另需条件、根本未进入 header_update）**相对上升**。
- 命中计数延迟：p209 为 137–281 s，p210 速率为 **~117–118 s**（50 s 时为 0），**轮询窗口须 ≥360 s**；不要用 60 s 采样下结论。
- `control_raw=0x1e000000` 含义复核：`xrdp_m3_probe_main.c:3152-3160` 先 `memcpy_fromio` 读 64B 原始结果，`ctrl0=*(u32*)rres`（主机 LE 读）。p209 命中后 `counters` 读出 `hit=30`（`counters` 走 `MREAD_32` 带 swap，即 DDR 内存字节 `00 00 00 1e`）→ **同一 4 字节**在 LE CPU 读作 `0x1e000000`。即**命中后 result 表项 [0..3] 被硬件/缓存回填覆盖为 hit 计数**（第 4..7 字节为 bytes 计数高/低部分，p208 未命中前为 0）。这解释了为什么 `natc_control`（host 写的）在命中后读回为计数而非 0。

### 11.2 fw4 消费路径补全（对照 `rdd_init.c` 的 `ip_flow` 模块定义后，r15/r19/r21 语义确定）

`port/rdpa-core/rdd/rdd_init.c:1285-1296`（`#ifndef _CFE_` 本体，M8 为 `_CFE_` 未定义 + 非 XRDP 编译，`rdd_init.c` 在 gen-src 有同名副本）：

```c
static rdd_module_t ip_flow = {
    .init = rdd_nat_cache_init,
    /* NTAC returns 60B (first 4B are control) */
    /* For 8B alignment, 4B are added */
    /* LD_CONTEXT macro adds 8B (control) */
    .context_offset = offsetof(classification_contexts_list) + offsetof(RDD_FLOW_BASED_CONTEXT_DTS, flow_cache), /* 0x180+0 */
    .res_offset     = offsetof(classification_results) + (CLASSIFICATION_RESULT_INDEX_NAT_CACHE * 4),            /* 0x160+8=0x168 */
    .cfg_ptr        = RDD_NAT_CACHE_CFG_ADDRESS_ARR,
    .params         = &natc_params  /* connection_key_offset = offsetof(scratch) = 0xB8 */
};
```

`rdd_tuple_lkp.c:36-43` `natc_params.connection_key_offset` 来自 `rdd_init.c` 的 `natc_params`（`RDD_PACKET_BUFFER_DTS.scratch` = 0xB8）；`rdd_tuple_lkp.c:36-43` `rdd_nat_cache_init` 把 0x168/0x180/0xB8 写入 `RDD_NAT_CACHE_CFG`（fw 的 `RDD_NAT_CACHE_CFG` @ `0x1be8`：`+0 res_offset=0x168`、`+2 context_offset=0x180`、`+4 key_offset=0xB8`）。

→ 因此 fw4 `0x29b4` 块里：
- `0x29b8 ld.h r15,[r19+0]` = **res_offset = 0x168**（`classification_results[2]` 的槽位）；`0x29c4 ld.h r14,[r19+4]` = **key_offset = 0xB8**（`scratch`）；`0x29cc ld.h r20,[r19+2]` = **context_offset = 0x180** → `0x29dc r21 = r16 + 0x180`，即 **`RDD_FLOW_BASED_CONTEXT_DTS.flow_cache[0]`**。
- `0x2a0c natc_lkp.sync r14,r21`：**key 取自 `r16+0xB8`，结果直接写进包缓冲上下文 `r16+0x180`（60B，表项格式）**；`0x2a18 ld.w r20,[r21]` 读的是这份**包内上下文**的 word0（不是 DDR 表项）。
- **hit（bit30=1）**：`0x2a24 UNVERIFIED op=0x04 (rA=r8)` → `0x2a28 movi.hi.z r8,0x8000`（=0x80000000）→ `0x2a2c st.w r8,[r16+r15]`（**写 `classification_results[CLASSIFICATION_RESULT_INDEX_NAT_CACHE]=0x80000000`，即“NATC 命中”标志**）→ `0x2a30 ld.b r14,[r16+161]; adds r14,r14,r16; addis r14,r14,8; movi.hi r14,0x00a8; addns r18,r0,r0` → `0x2a44 op=0xeb rA=r18 rB=r14` → `0x2a4c addi r14,+0x10; movi.hi r14,0x00ac` → `0x2a54 op=0xeb` → `0x2a60 jmp.0 0x29c0`（**回 0x29c0 循环**）。
  - 两条 `op=0xeb` 的 rB 高 16 位被强制成 `0x00a8` / `0x00ac`（`U`：这两个地址空间不属于包缓冲；很可能是 runner 内部/表寄存器区访问或特权操作，**语义未知**）。
  - 回环 `0x2a60→0x29c0`：`0x29c0` 起会用 `r19` 再取 `[r19+4]`；而 `0x29d0-0x29e0` 已把 `r19` 改写成 `(r12 bit1..26)<<27`（`U`）。**若 op=0xeb 不恢复 r19，则第二次迭代会读到非法地址**；但 p209/p210 命中 30 次无 Oops/挂死，说明要么 op=0xeb 改变了控制流/恢复了 r19，要么该回环是“多 key 模板”而 r19 由别处维护。**这是未解码指令造成的最大静态盲区。**
- **miss（bit30=0）**：`0x2a64-0x2b14` 未变（二次 lookup + cache fill：`dma_wr` 64B 结果到 `res_base+bin*64`、16B key 到 `key_base+bin*16`、写 state `0x0129` 到 `[r16+0x168]`；见 §10.2）。
- `0x29b4 bclr.1 r17,11,+89`：bit11==0 时跳 `0x2b18`（另一条路径：`0x2b18 ext r14,r17,2,4,0; cbz.1 ...; 0x2b20 ... cmpi 0x6; ... 0x2b78 op=0x04; 0x2b7c st.w [r16+r15]; 0x2bcc bclr.1 r21,30,+57` 也在判 bit30，读的是 `r21=[r16+[r20+2]]` 指向的另一表结果）—— **说明“NATC 命中”在 fw 里至少有两套消费（ip_flow 0x29b4 与 0x2b18 分支），p209 走哪套静态不可知**。

**`processing_header_update`（0x2450–0x2638）的补充（§10.2 之外）**
- `0x2450` **在 fw4 中没有任何直接跳转/调用目标**（grep `# byte 0x2450` 无结果；也无寄存器间接 jmp/call 解码结果）→ **入口方式 U**（可能经框架分发/trap 返回到该 PC，或函数表指针）；不能从静态上断言“hit 后一定执行到这里”。
- 已证实门不变：`0x259c-0x25b4` 读 `[r16+342]`(u16) → `TX_FLOW[0x2200+idx]` bit7(VALID) 为 0 → `0x23ec→0x23a8 processing_drop_packet`（`bb_msg cmd=0x07`，静默丢，不 trap）。
- `ctx[342]` 写者除 §10.2 的 `0x21a4`、`0x21d0` 外新增一个：**`0x206c st.h r21,[r16+342]`**（在 `0x2038 movi r30,0x24d ...` 分支内，`r21=[r16+388]`，由 `0x2004 st.h r18,[r16+388]` 写入，`r18 = shl(r1,r14)` 在 `0x1ff0-0x201c` 循环里生成）。**依然没有来自 hit 段（0x2a24-0x2a60）的可见写**。
- `0x2038-0x2084` 分支是 **另一条会写 ctx[342] 的路径**（timer/error 类？`movi r30,0x24d`），p211 若导出 ctx[342] 需同时看它是否被覆盖。

### 11.3 result 64B 布局实测（p208 raw 逐字节解析）与结构体宏对照

`p208-natc-full.txt:7` `result64` 原始 64 字节（主机 LE 内存，host 写入/读出均不经 swap）：

| 偏移 | 值 | 含义（对照 `rdd_data_structures_auto.h:9904-10010` / decode） |
|---|---|---|
| 0–3 | `00000000` | 外层 `natc_result_entry_t.natc_control`；**命中后被 HW 覆盖为 hit 计数**（p209：`00 00 00 1e`=30） |
| 4–7 | `00000000` | `flow_cache_context.natc_control`（second control word） |
| 8–23 | 全 0 | `fwd_action=0`、`actions_vector=0`、`nat_port/nat_ip/checksum=0`、`qos_method=0`、`phy_egress_port=0`、`tc=0`、`outer_vid=0`、`ssid=0`、`ip_version=0`、`drop_eligibility=0` 等（逐字段与 §10.3 表一致） |
| 24 | `0x12` | `l2_offset=18` ✓（decode 打印 `l2_offset=18`） |
| 25 | `0x00` | `l2_size=0` ✓（decode `l2_raw_size=0`） |
| 26–29 | `00 00 00 04` | `l2_tags`(2b)/pbit remap/`l2_header_1` 等；decode `l2_tags=0` |
| 30–59 | `00 e0 1a 5c 24 a6 20 78 52 c9 7d 3c 08 00 00 00 00 00 …` | **`l2_header[0..29]`**（decode 打印 `00e01a5c24a6207852c97d3c080000000000` ✓ 与 raw[30..47] 逐字节一致；raw[48..59]=0） |
| 60–61 | `00 00` | `drop_eligibility`/`cpu_params_union` 等 | 
| 62 | `0x01` | `to_lan` bit0（宏 `TO_LAN` OFFSET 58 相对 ctx=entry+4 → entry+62）✓ |
| 63 | `0x02` | `tx_flow=2`（宏 `TX_FLOW` OFFSET 59 相对 ctx → entry+63）✓ |

**结论**：§10.3 的逐字段 stock 对照与实测布局一致；**p209 T-DS 的 result 字段值与 stock 生产路径一致，问题不在 result 字段填写**。`flow_cache_context` 内的字段字节位置以本表实测为准（§10.3 括号内的偏移为宏推导，个别差 4 字节——宏的 `p` 基址是 60B 的 `RDD_FLOW_CACHE_CONTEXT_ENTRY_DTS` 而非 64B 的外层 struct，读 §10 偏移时以此为准）。

### 11.4 Q1（更新答案）：命中后 fw4 路径

1. **命中判定在 ip_flow 块 0x29b4**：`natc_lkp.sync` 把 60B 结果写进包上下文 `r16+0x180`（word0 bit30=natc_hit）。
2. **命中后的可证动作**：写 `classification_results[NAT_CACHE]=0x80000000`（0x2a2c）；执行 `0x2a44/0x2a54` 两条未解码 `op=0xeb`；`0x2a60 jmp 0x29c0` 回环。**没有看到任何 trap/CPU 投递指令，也没有看到读/写 `to_lan`/`tx_flow`/`fwd_action`/`queue` 等 result 字段的指令**——对 result 的消费要么在 `op=0xeb`/`op=0x04` 里（U），要么根本不在 fw4 里（由另一级 fw / host 处理）。
3. **静默丢的可证门**：`processing_header_update` 的 `0x259c-0x25b4`（`TX_FLOW[idx]` VALID=0 → `0x23a8` drop_packet，无 trap）。该函数入口不可达证明（U），且 `ctx[342]` 无来自 hit 段的可见写。
4. **与观测吻合点**：p209/p210 hit=30、`m2_reason[56]=0`、0 出口帧、无 CPU trap —— 与“命中后要么在 op=0xeb 内结束（无出口），要么走到 header_update 被 VALID 门静默丢”都一致；**静态无法区分**。
5. **不吻合点/疑点**：p210-B 全 TX_FLOW valid 仍无出口 → 若走到 header_update，VALID 门应通过（除非 idx≥320）；因此 **H2（未到达 header_update）的权重高于 H1**。

### 11.5 Q3（更新）：嫌疑前置条件与缺项排序

1. **`classification_results[2]=0x80000000` 的后续消费者（新增头号嫌疑）**：fw4 在 hit 后只把这个标志写进 `classification_results[NAT_CACHE]`，然后 op=0xeb/回环。**`0x80000000`（bit31）表示什么、谁消费它、是否还需另一张表/另一个阶段把 flow_cache context 的 `to_lan/tx_flow` 搬到 TX_FLOW 路径** —— 在 host 侧 `rdd_runner_reg_dump.c:2176` 只看到 dump；`rdd_init.c` 里 `res_offset` 对每个模块都指向 `classification_results[i]`，说明这是“分类阶段结果槽”。**M8 只用 XRDP/手动 runner 流程，可能缺了消费该标志的下一阶段/中断/flow-hit 处理**（需在 stock 4.1.45 里追 `CLASSIFICATION_RESULT_INDEX_NAT_CACHE` 或 `0x80000000` 的语义，以及 `natc_lkp` 结果是否应直接进 `TX_FLOW`/`to_lan` 的“后续 fw 级”）。**新实验方向**：检查 M8 是否加载了完整 runner 镜像（fw4）且 `1b6c/1b6d/1be8` 等地址的配置齐全；对照具 flow-cache 的 6858 SDK 版本是否有“second-pass / action”级代码。
2. **`TX_FLOW[idx]` 的 idx 来源 U**：`ctx[342]` 由分类/默认流上下文写（0x206c/0x21a4/0x21d0），hit 段不可见写；若该值=0 则 `TX_FLOW[0]`（p210-B 后 valid=1）；若为垃圾/`>319` 则静默丢。**p211 优先：导出/观测 `ctx[342]`**（见 11.6）。
3. **`RDD_NAT_CACHE_CFG.three_tuple_enable`**：p210-A 已开，无变化；非关键。
4. **qos_mapper US `qptr=32` 未在 flow 路径验证**（H3）：仅影响 T-US-WAN 出口；T-DS 用 qptr=1 已在 p206 bridge 验证。**低**。
5. **`l2_header`/`l2_offset=18`/headroom**：实测字段与 stock 相同；`processing_header_update` 的 `0x1280` 表+18B 硬编码与 stock `RDD_PACKET_HEADROOM_OFFSET=18` 一致。**低**。
6. **`l2_size=0` 与 `l2_hdr_size=14`**：stock 同为 0（`l2_hdr_size - 14`）；`processing_header_update` 的拷贝长度不直接读 `l2_size`（用 `0x1280` 表 + `ctx[161]>>2&7`）。**低**。

### 11.6 p211 最小单变量实验（每项只动一个变量，命中后等 ≥360 s；每轮后 `m2_fc`/`m2_natc`/`/proc/net/dev` 全收）

| 编号 | 变量 | 操作 | 判据（区分什么） |
|---|---|---|---|
| P211-1 | **观测 `ctx[342]`**（关键） | host 侧加只读 debugfs（或临时在 `xrdp_m3_m2_natc_read_state` 里?)——**注意只读调研/不改代码约束；由 lead 决定是否允许临时补丁**；不改驱动则无法直接读包内 ctx。替代：利用 fw4 已有 `classification_results[NAT_CACHE]` 是否可 dump？Host 无此寄存器读口（U）。若不能改，则跳到 P211-2 用“全 TX_FLOW idx 覆盖”间接判定 idx 范围 | 若能看到 ctx[342]：idx∈[0,0x13f] 且需为 0/1/5/0x100..0x105/任意有效 → 判断 VALID 门是否被触发 |
| P211-2 | **扩大 TX_FLOW valid 覆盖** | 不改 fw：把 `TX_FLOW[0..319]` 全 valid 已做了（p210-B）→ **补：在 `RDD_NAT_CACHE_CFG` 之后、`TX_FLOW` 表外再检查 `0x2200+idx` 的 idx 范围**。若无改代码权限，做 **A/B：保持 5-tuple key 但 `to_lan=0, tx_flow=0, phy=0`（result 全 0）** 与 **`to_lan=1,tx_flow=2`** 两组，比较 hit 后是否有任何包/计数器变化（若两者相同 → result 字段未被 fw 消费，H2） | 区分 H1（idx 错/门丢）vs H2（未到 header_update/字段未消费） |
| P211-3 | **`actions_vector` 动作位单变量** | 在 `to_lan=1,tx_flow=2` 基础上，仅加 `actions_vector=0x4`（TTL，p208 曾用）→ 观察 `m2_reason` 是否出现可解释的 trap（如 ttl） | 若出现 trap，说明 hit 后路径会消费 actions_vector（fw 走某条可 trap 路径）；若仍 0 → 命中段不读 result actions |
| P211-4 | **`fwd_action=1` / `actions_vector=0x1`（forward 位）** | 仅置 `actions=0x1`（或 `fwd_action=1`） | 预期：stock 语义 `forward` 位禁用转发→CPU trap/drop；若 trap 出现则证实 fw 读了 actions 字段，也证明默认 0 不是问题；若无任何变化，进一步支持 H2 |
| P211-5 | **`RDD_NAT_CACHE_CFG.three_tuple=0`（默认） + 4-tuple/3-tuple key** | 回默认，确认 p209 失败不是 `three_tuple` 状态相关 | 排除配置漂移；同时能检查 `natc_lkp` 对 `key_extend` 的依赖 |
| P211-6 | **收包方向/端口复核** | 同 key 改 `in_vport=2`（m3lan4 或对应端口）及 SFP 端口，看 hit 是否仍 30、是否有出口 | 排除 in_vport 与 TX_FLOW index/tx_flow 映射不一致（例如 fw 用 `vport` 而非 `result.tx_flow` 选 TX_FLOW） |

**p211 优先级**：P211-2(A/B) 先做（零代码改动，直接区分 H1 剩余形式 vs H2）；若确认 H2，再申请只读/临时观测 ctx[342] 或转向 stock 4.1.45 对 `classification_results[NAT_CACHE]=0x80000000` 的消费链（查 `nf`/runner 的 2nd-pass 或 flow-hit handler）。

### 11.7 证据索引（§11 新增）

- `port/rdpa-core/rdd/rdd_init.c:1285-1296`（`ip_flow` 模块：`context_offset=classification_contexts_list+flow_cache=0x180`、`res_offset=classification_results+NAT_CACHE*4=0x168`、`params=natc_params`）
- `port/xrdp/gen-src/rdd/rdd_data_structures_auto.h:7915-7929`（`CLASSIFICATION_RESULT_INDEX_*`，NAT_CACHE=2）、`:5857-5886`（`RDD_PACKET_BUFFER_DTS`：scratch@0xB8、classification_results@0x160、classification_contexts_list@0x180）
- `port/rdpa-core/rdd/rdd_tuple_lkp.c:36-43`（`rdd_nat_cache_init` 写 `RDD_NAT_CACHE_CFG` res/context/key offset）、`:126-129`（`rdd_3_tupples_ip_flows_enable`）
- `port/xrdp/xrdp_m3_probe_main.c:3152-3162`（`ctrl0=*(u32*)rres`、`drv_natc_entry_counters_get`）、`:3178-3186`（decode 打印 `l2_header=…`）
- `port/rdpa-core/rdp_subsystem/rdp_drv_natc.c:419-514`（结果/计数读取与计数位定义）、`:38-58`（`NATC_NUM_OF_BITS_IN_HIT_COUNT`、`NATC_RES_ENTRY`、长度表）
- `port/rdpa-core/rdd/rdd_data_structures_auto.h:13180-13212`（`RDD_NATC_COUNTERS_ENTRY_DTS` hit/bytes 计数器布局）
- `/tmp/fw4.new.dis`：`0x18a4-0x18bc`（`FORCE_IC_IP_FLOW`→`0x29b4`），`0x29b4-0x2b7c`（ip_flow NATC 块：key/ctx 偏移、`natc_lkp.sync` 0x2a0c、hit 0x2a24-0x2a60、miss/cache-fill 0x2a64-0x2b14、0x2b18 分支），`0x23a8-0x23ec`（`processing_drop_packet`），`0x2450-0x2638`（`processing_header_update`，`0x259c-0x25b4` VALID 门、`0x206c` 写 ctx[342]），`0x2c90/0x2ca0`（另一对 op=0xeb）
- `port/owrt-test/logs/p208-natc-full.txt:7`（raw result64 逐字节表）、`p209-tds-read120.txt:6`（hit=30/1920/`0x1e000000`）、`p210-b-result.txt:7`（p210-B decoded）
- `port/owrt-test/logs/p210-*.txt`、`docs/plans/M8-hwaccel-p210-results.md`（p210-A/B/E-A 配置与计数）
- `vendor/crysister/bcm685xx-packages/bcm6856-rnr-offload/runner/rnr-asm.py`（反汇编器；未覆盖 op 0x04/0xeb/0x50/0x12/0x13/0x40/0x0a 等）

---

## 12. 二次续查：`0x1d94–0x1df4` 逐步解码、`0x1df8→0x266c→0x278c/0x2380` 去向与“命中后 0 出口”矛盾的收敛（2026-12-31，承接 m03092）

> 输入：`/tmp/fw4.new.dis` + `/tmp/fw4.bin`（32 768 B，fw `runner_fw_4.c` md5 `66f8c286645ee10ac4ce4c75f7df4383`）、`rnr-asm.py`、`rnr_worker.S`（同 ISA 的 clean-room 参考代码）、`p208/p209/p210` 日志。**`[PROVEN]` = 反汇编器/clean-room 已证；`U` = 未解决。**

### 12.1 指令语义核实（先钉死解码前提）

| 指令 | 语义（证据） | 对本块的影响 |
|---|---|---|
| `ins rd,rs,width,src_pos,dst_pos` | `rd[dst_pos+width-1:dst_pos] = (rs >> src_pos) & mask(width)`，其余位保持（`rnr-asm.py:450-454`；`rnr_worker.S:263` 注释“ins r8,r9,8,0,20”、`:531-532` 注释“port<<10 / (head&63)<<4”、`:2755-2758` 反证） | `0x1de0 ins r8,r0,22,0,9` 清 r8 位 9..30 → r8 从 `0x0201` 变 **`0x0001`**；`0x1dd8 ins r12,r8,8,0,18` 把 `to_lan` 写进描述符 r12 位 18..25；`0x1dd0 ins r10,r8,9,0,7` 把 `queue` 写进 r10 位 7..15 |
| `ext rd,rs,width,src_pos,dst_pos` | 提取到低位、其余清 0（`rnr-asm.py:457-462`；`rnr_worker.S` 多处） | `0x2674 ext r8,r30,8,8,0` = `(r30>>8)&0xff`；`0x2680 ext r20,r30,8,0,0` = `r30&0xff` |
| `movi.lo / movi.hi / movi.hi.z` | `lo` 写低 16 位保留高 16；`hi` 写高 16 保留低 16；`hi.z` 写高 16 且低 16 清零（`rnr-asm.py:371-383`，lo4=0/8/12；`0x2a28 movi.hi.z r8,0x8000` → **0x80000000**，`0x1df8 movi.hi r25,0x0001` → r25=0x00010000\|actions） | 见正文 |
| `bset rb,bit,rel` / `bclr` | **位测试并置/清 + 条件分支**：若 bit 为 1（`bclr` 为 0）则跳 `PC+4*rel`（并可置位/清零该位），否则落空继续；`.0/.1/.2` = 分支延迟槽数（`rnr-asm.py:344-355`，`rel` 为 10 位有符号字偏移）。校验：`0x1dbc bset r8,31,+29` → `0x1dbc+29*4=0x1e30`；`0x1de4 bset.1 r25,1,-426` → `0x173c`；`0x266c bset.1 r25,3,+182` → `0x2944`，均落在有效代码块入口 | `0x1dbc`、`0x1de4`、`0x266c` 的分支含义唯一 |
| `ffs rd,rs` | 从 LSB 起找第一个 1，返回位号（`rnr-asm.py:441-446`） | `0x1e00 ffs r8,r25`：r25=0x00010000\|actions_vector，actions=0 → **r8=16** |
| `cmpi/beq/bne/bmi/bclr+rel` | 标准；`op=0x06` 的 `# byte 0xXXXX` 为绝对目标（`rnr-asm.py:303-320`） | 见正文 |

**`0x1db8` 并非“缺失指令”**：`fw4.bin` 原始字 `0x1db8 = 0x000000fc`，与 `0x1d84/0x1d88/0x1e0c` 相同，是 **RNR_NOP**（`rnr-asm.py:294` 对 `0xfc` 判定 `nop`）。`fw4.new.dis` 的编号 `[1893]→[1903]` 跳过的是两条 `nop`（0x1db8、0x1e0c 之前）与对齐槽，不是缺字节。

**IMEM/DMEM 双地址空间**：fw4 中 `ld.b [0x1b6d]`、`ld.h [0x1be4]`、`ld.w [0x1be8]`、`[0x2200+idx]`、`ld.h [r19]`（r19=0x1fc0+2*bit）、`[0x1280]` 表等数据访问，其数值地址与 IMEM 代码地址（如 `0x1fc0` 是真实代码入口，且 `0x1fb0 beq →0x1fc0`）天然重叠，说明 **DMEM（数据区）与 IMEM（代码区）是两套地址空间**；`fw4.bin` 只是 IMEM 镜像，**DMEM 表内容（含 `0x1fc0[0..31]` 动作 handler 指针表）不在其中，标 U**。

### 12.2 `0x1d94–0x1df4` 逐步追踪（输入取 p210 result64：`to_lan=1, tx_flow=2, queue=0, actions_vector=0`）

已将 `CLASSIFICATION_RESULT_INDEX_*` 对齐（`rdd_data_structures_auto.h:7915-7929`）：`[0]=TUNNELS_PARSING`、`[1]=INGRESS_FILTERS`、`[2]=NAT_CACHE`、`[7]=BRIDGE_OR_TCAM_IC_IP_FLOW`；`classification_results` 基址 352=`0x160` → `[0]@352`、`[1]@356`、`[2]@360(0x168)`、`[7]@380(0x17C)`；`classification_contexts_list` 基址 384=`0x180` → `queue=+24→408`、`actions_vector=+22→406`、`to_lan=+58→442`、`tx_flow=+59→443`（`rdd_data_structures_auto.h:10044-10280` 宏）。

| PC | 指令 | 语义 / 寄存器值（p210 输入） |
|---|---|---|
| `0x1d94` | `ld.h r8,[r16+442]` | r8 = u16 `{to_lan, tx_flow}` = `0x0201`（LE：byte58=01, byte59=02） |
| `0x1d98` | `st.h r8,[r16+344]` | 把 `0x0201` 存到 `ctx+344`（0x158，暂存，供后续描述符用） |
| `0x1d9c–0x1da4` | `ld.w r30,[r16+352]` + `andis 0x80000000` + `bne →0x2674` | 若 `results[TUNNELS_PARSING].bit31==1` → `r30=`该值，跳 `0x2674`（下文 12.3） |
| `0x1da8–0x1db0` | `ld.w r30,[r16+356]` + 同上 | 若 `results[INGRESS_FILTERS].bit31==1` → 跳 `0x2674`（r30=该值） |
| `0x1db4` | `ld.w r8,[r16+380]` | r8 = `results[BRIDGE_OR_TCAM_IC_IP_FLOW]` |
| `0x1dbc` | `bset r8,31,+29` | 若 `results[7].bit31==1`（已由 bridge/tcam ip_flow 分类）→ 跳 `0x1e30`；否则在寄存器里置 bit31（**本路径不写回内存**，因为无 `st.w`）并继续 |
| `0x1dc0–0x1dc8` | `ld.w r30,[r16+360]` + `andis 0x80000000` + `beq →0x2674` | r30 = `results[NAT_CACHE]`；**bit31==0（NATC 未命中）→ 跳 0x2674；bit31==1（命中）→ 继续，r30 保持 `0x80000000`** |
| `0x1dcc–0x1dd0` | `ld.b r8,[r16+408]; ins r10,r8,9,0,7` | r10 位7..15 = `queue`（p210 为 0） |
| `0x1dd4–0x1dd8` | `ld.h r8,[r16+442]; ins r12,r8,8,0,18` | r12 位18..25 = 低字节 = `to_lan`（=1） |
| `0x1ddc` | `ld.h r25,[r16+406]` | r25 = `actions_vector`（p210 为 0） |
| `0x1de0` | `ins r8,r0,22,0,9` | r8 = `0x0201 & 0x1FF` = **`0x0001`**（清掉 bit9..30，即 tx_flow 不再放 r8；tx_flow 已在 r12/ctx+344 另存） |
| `0x1de4` | `bset.1 r25,1,-426` | 若 `actions_vector` bit1=**POLICER**(`ACTION_ID_POLICER=1`) → 跳 `0x173c`（1 ds=`0x1de8`）；否则继续 `0x1dec` |
| `0x1dec–0x1df0` | `andis r0,r17,0x800000; bne.1 →0x2664` | 若 `r17` bit23=1 → 跳 `0x2664`（延迟槽 `0x2668 movi r20,0x2a`）→ `jmp 0x278c`；`r17` 来源 U（调用约定/上下文指针） |
| `0x1df4` | `st.h r8,[r16+342]` | **`ctx[342] = 0x0001`**（u16 LE：`01 00`）→ 这就是 `header_update 0x259c` 读取的 `TX_FLOW` 索引源 |

**要点**：
1. `0x1d94` 的入口值取自 `ctx+344`（`to_lan|tx_flow`）与 `classification_results`，**不是**直接重读 NATC result64；result64 的 `to_lan/tx_flow` 早在 `natc_lkp` 结果搬入 `r16+0x180` 之前由 stock 结构对齐，此处只按已落盘的 `ctx+442` 取。
2. 命中成立只需 `results[NAT_CACHE].bit31==1`（`0x1dc0`）。该位由 `0x2a2c st.w 0x80000000,[r16+r15]`（r15=res_offset=0x168）写入 —— 因此 **fw 在 hit 分支里必须先执行 `0x2a28/0x2a2c` 再进入 `0x1d94`**，否则 `0x1dc0` 必跳 `0x2674`。`0x2a24 op=0x04` 的延迟槽语义（U）决定 0x2a28/0x2a2c 是否先于跳转执行（见 12.4）。
3. `ctx[342]=0x0001` 的含义：`header_update` 的 `0x259c` 用它取 `TX_FLOW[0x2200+idx]`；若 idx 按 `to_lan<<8 | tx_flow` 解释 → `0x0102`（`TX_FLOW[0x102]`，p210-B 确认 valid=1、qptr=1）；若按原始字面 `to_lan|tx_flow<<8` → `0x0201`（p210-B 亦 valid）。**两种解释在 p210-B 全 valid 下均不构成门禁**，因此 `TX_FLOW VALID` 不是 0 出口原因（与 §11.1 一致）。

### 12.3 hit 之后：`0x2a24`、`0x1df8` 动作分派、`0x266c → 0x2674 → 0x278c / 0x2380`

**（1）`0x29b4` hit 分支与 `0x2a24`**
- `0x2a0c natc_lkp.sync r14,r21` 后 `0x2a18 ld.w r20,[r21]`；`0x2a20 bclr r20,30,+17`：bit30==0（miss）→ `0x2a64` 缓存回填；bit30==1（hit）→ 落 `0x2a24`。
- `0x2a24`：`0x04800008`（UNVERIFIED op=0x04，rA=r8；r8 由 `0x18b8`（`0x18b0 jmp 0x29b4` 的延迟槽）`movi.lo r8,0x1d94` 预置 → **目标就是 `0x1d94`**）。
- 紧随其后的 `0x2a28 movi.hi.z r8,0x8000` + `0x2a2c st.w r8,[r16+r15]` 是把 `classification_results[NAT_CACHE]` 置 `0x80000000` 的**唯一写点**；`0x2a30–0x2a60` 是 key 模板/回环（`op=0xeb` ×2 + `jmp 0x29c0`）。
- **`op=0x04` 语义 U，但形态确定是“间接分派/跳转”**：fw4 有 81 处、其中 5 处与 `0x1e20/0x2148/0x2204/0x2264/0x230c` 完全同构（`ins rX,rY,5,0,1` 表索引 → `ld.h r8,[rX]` → `op=0x04 rA=r8`），是“取 `0x1fc0[bit]` handler 并调用/跳转”。故 `0x2a24` 即 **hit 后跳 `0x1d94`**。

**（2）`0x1df8–0x1e2c` 动作分派（actions_vector → handler）**
- `0x1df8 movi.hi r25,0x0001`：把 bit16 置入 r25（bit16 = 合成位“流程默认/无显式动作”），低 16 位 = `actions_vector`。
- `0x1dfc movi r19,0x1fc0`；`0x1e00 ffs r8,r25`（actions=0 → 16）；`0x1e04 ins r19,r8,5,0,1` → r19=`0x1fc0|(16<<1)=0x1fe0`；`0x1e10 ld.h r8,[r19]` = **DMEM `0x1fe0` 的 handler 地址（内容 U）**。
- `0x1e18 op=0xa0 rA=r14 rB=r25`（UNVERIFIED，疑似“清掉 r25 已处理位并返回位号给 r14”）；`0x1e1c ins r19,r14,5,0,1`；`0x1e20 op=0x04 rA=r8`（调用/跳转 handler）；之后 `0x1e24 addis r21,r14,1`、`0x1e28 ld.h r8,[r19]`（若 op=0x04 为带 2 延迟槽的调用，这两条就是它的延迟槽/后续）→ `0x1e2c jmp 0x266c`。
- 若 handler 正常返回到 `0x1e2c`：进入 `0x266c`。

**（3）`0x266c → 0x2674 → 0x278c / 0x2380`：真正的“发/不发”闸门**
- `0x266c bset.1 r25,3,+182`：若 `actions_vector` bit3=`SPDSVC` 为 1 → 跳 `0x2944`（另一条重封装路径）；否则延迟槽 `0x2670 movi.lo r20,0x2674`，落 `0x2674`。
- `0x2674 ext r8,r30,8,8,0`（`r30[15:8]`）；`0x2678 cmpi r8,1`；`0x267c beq.1 →0x278c`（延迟槽 `0x2680 ext r20,r30,8,0,0` = `r30[7:0]`）。
  - **`r30[15:8]==1` → `0x278c`（出口/发送路径）**，否则 `0x2684 jmp 0x2380`。
- **`0x278c` 发送路径**：`0x278c cmpi r20,0x23; beq 0x28ec`（reason 0x23 → `0x28ec..0x2924` 更新指针并发 `dma_wr.imm r14, r15, mode=2, len=4` 到 `r16+0x154`）；否则 `0x2794–0x28b4` 用 `ctx+336/337/401/403/405/440/441` 构建 r10/r11/r12/r13 描述符（`0x28d8 dma_wr r22=r16+0x19a, r23, len=r18, mode=2`），末尾 `0x28b4/0x28e0→0x2638`（`0x2638..0x2658` 发 `bb_msg cmd=0x09`、`ctx_sleep`、`bb_msg cmd=0x08` 到 BB，再 `jmp 0x23ac`）。**这条才是真正把包投到 BB/出口的路径。**
- **`0x2380→0x23a8` 路径**：`0x2380` 用 `[r16+328]` 低 16 位查表（`ld.h.alt r8,[r9+r15]`，表 U）→ `0x23a8`：`ld.b r17,[r16+336]`、清/置 bit7、`bb_msg r0, r14=0x30, r18=0, b13=1, cmd=0x07`、`call 0x140`（`0x23d4`）、`st.b r17,[r16+336]`、`jmp 0x263c`。**`0x23a8` 段没有 trap 指令，也没有走 `0x278c` 的描述符/BB 出口**；送到 BB id=0x30 的 `bb_msg cmd=0x07` 是否等价“丢弃/回收”U，但与 p210「hit=30、0 出口、0 trap」一致。
- `0x2664` 为 `jmp.1 →0x278c`（延迟槽 `movi r20,0x2a`），即“r17 bit23 触发、reason=0x2a 的发送路径”。

### 12.4 矛盾的收敛：`r30` 状态码决定去 `0x278c` 还是 `0x2380`

- `0x2674` 的闸门是 **`r30[15:8]==1`**。`r30` 是 fw 的“处理状态/原因码”：`0x01xx` 表示**进入发送路径**（低字节 xx = reason）；`0x02xx`/`0x80000000`/`0x24d` 等为其它状态/错误态。
- `0x01xx` 的赋值点（全量 grep）：`0x0c44 addis r30,r20,0x100`（`jmp 0x266c` 的延迟槽，r20=0x29 → `0x0129`）、`0x15cc movi r30,0x0102`、`0x1ff0 movi r30,0x0111`。**这些都不在 hit→0x1d94 的直接路径上**。
- 在 `0x1d94` 入口，`r30` 来自 `classification_results[0]/[1]/[2]`；命中通过 `0x1dc0` 时 `r30 = 0x80000000`（`[15:8]=0`）。**若动作 handler（`0x1e20`）返回后未把 `r30` 改写成 `0x01xx`，则 `0x2674` 必然落 `0x2380→0x23a8`，不会走 `0x278c` 发送 → 恰好是“命中计数增长、无出口帧、无 trap”**。
- 因此对“hit 后为何 0 出口”的收敛解释（按权重）：
  - **H7（新，主）**：hit 正常进入 `0x1d94`，置 `ctx[342]=0x0001`，但经 `0x1df8` 动作分派（DMEM `0x1fc0[16]` handler，内容 U）后 `r30` 未成为 `0x01xx` → 走 `0x2380` 非发送路径。**候选根因**：(a) 动作表 `0x1fc0`/handler 依赖的 DMEM 表在 M8 初始化中未加载或内容不符（M8 只跑 XRDP 子集，`runner_fw_4` 的 DMEM 表由别的 CCD/初始化阶段灌入？U）；(b) `0x1e18 op=0xa0` 的 U 语义实际负责设置 `r30=0x01xx`，而前置条件不满足；(c) `0x1de4` 的 actions POLICER 分支/`0x1dec` 的 r17 bit23 状态与满 stock 不同（stock 的 `r17` 必须在函数入口由上游阶段正确设置）。
  - **H6（变体，次）**：若 `op=0x04` 无 2 个延迟槽，则 `0x2a28/0x2a2c` 在跳 `0x1d94` 前未执行 → `0x1dc0` 见 `results[2].bit31==0` → 直接 `jmp 0x2674`（r30=0）→ `0x2380`。与 H7 最终落点相同（`0x2380`），因此**单靠现象无法区分 H6/H7**；但 `0x2a30–0x2a60` 代码若不执行将永不可达，倾向 H7（`op=0x04` 带延迟槽）。
  - **H8**：策略/队列层（BB 侧）丢弃：`0x278c` 路径即使执行，描述符的 vport/queue 字段若指向未配置的 vport 也可能被 BB 静默丢弃。p210 无任何 BBH/出口计数，需 p211 用计数区分。
- **m03092 的“hit 后 0 出口矛盾”得到解释**：`ctx[342]=1`（to_lan）本身不触发发送；`TX_FLOW` 只在更后面的 `processing_header_update` 使用，而 `0x1d94` 分支是否走到 `0x278c` 取决于 `r30[15:8]==1`（`0x01xx` 状态），与 `ctx[342]`/`TX_FLOW.VALID` 无直接关系。p210-B 全 valid `TX_FLOW` 无效也由此自洽。

### 12.5 仍为 U 的项（必须先证伪/证实才能改驱动）

1. `op=0x04`（`0x048000xx`，81 处）确切语义与延迟槽数：形态为间接分派到 rA（表 handler）；是 call 还是 tail-jump、几种延迟槽未定。
2. `op=0xa0`（`0x1e18`，2 处同构分支）：疑似“清除/轮转 action 位并回位号给 rA(r14)”，未证。
3. `op=0xeb`（`0x2a44/0x2a54`、`0x2c90/0x2ca0`）：rB 高 16 位被 `movi.hi` 置为 `0x00a8`/`0x00ac`，用途不明。
4. DMEM `0x1fc0[0..31]` 动作 handler 指针表、`0x1280`（20 B/项）表、`0x2200` TX_FLOW、`0x1be8` NAT_CFG 的实际内存内容：不在 `fw4.bin`，且 M8 是否由驱动/BBH 装载 DMEM 表未知。
5. `0x2450`（`processing_header_update`）的静态入口仍未找到（无 `# byte 0x2450` 引用），它是否在 `0x1d94`→`0x278c/0x2380` 链路上被间接调用 U；但 `0x259c` 读 `ctx[342]` 的门与 §11/12.2 一致。
6. `0x2380` 表（`ld.h.alt r8,[r9+r15]` 依赖 r9 基址）与 `bb_msg cmd=0x07` 到 BB 0x30 的语义（丢弃/回收/上送）U。
7. `r17` 的入口约定（`0x1dec` bit23 分支）与 `0x18a4` `FORCE_IC_IP_FLOW`（`[0x1b6d]`）的门控值在 M8 run 时的实际取值（host 是否置位 `ip_class_method=fc`、`FORCE_IC_IP_FLOW` 默认 0 还是 1）需以 M8 实际配置/日志核对（§4.1 已知 `nat_cache` 初始化）。

### 12.6 p211 实验矩阵（在 §11.6 基础上收敛，均单变量、命中后 ≥360 s 采样）

| 编号 | 变量（仅动一处） | 期望区分 |
|---|---|---|
| P211-A | 观测 `ctx[342]` / 导出 `classification_results[0..7]`（需临时只读补丁，由 lead 决定） | 若 `results[2]=0x80000000` 且 `ctx[342]=0x0001` → H6 排除，命中+进入 0x1d94 已证实，问题在 `0x1df8→0x278c` 或更后（H7/H8） |
| P211-B | `actions_vector=0x2`（POLICER，触发 `0x1de4→0x173c`）+ 其它同 p210-A | 若命中后行为/计数与 actions=0 有任何差异 → 证实 `0x1d94` 块确实执行到 0x1de4；无差异则说明连 0x1d94 都未达（H6 强化） |
| P211-C | `actions_vector=0x8`（SPDSVC，触发 `0x266c→0x2944`）或 `actions_vector=0x4`（TTL） | 同上；且 `0x2944` 路径的 bb_msg/dma 若有计数变化可作“到达 0x266c”的探针 |
| P211-D | `to_lan=0, tx_flow=0`（ctx[342]=0x0000 → `TX_FLOW[0]`）与 `to_lan=1,tx_flow=2`（0x0102）对比 | 区分 `TX_FLOW` 索引解释/门禁；若两者均无出口 → 问题在 header_update 之前（更支持 H7） |
| P211-E | 在 `p210-B`（全 TX_FLOW valid）基础上，只改 `result.l2_size=14/l2_offset=18` 或 `l2_header` 置 0（组合不动其余） | 排除 l2 描述循环（0x25EC 附近）在 valid 门之后静默失败；若仍无变化 → 不上 header_update |
| P211-F | 复核 M8 运行时 `natc`/`ip_class` 配置与 `FORCE_IC_IP_FLOW`（读 `RDD_IP_CLASS_CFG`/host 流程） | 确认 `0x18a4` 门实际取值（`[0x1b6d]`），排除“命中计数来自别的路径”的可能 |

**建议执行顺序**：P211-A（若允许只读探针；否则 P211-B）→ P211-B → P211-D → P211-C → P211-E/F；所有轮次同步抓 `m2_reason[56]`、`m2_fc`、`/proc/net/dev`、`bbh_rx`/`bbh_tx` 计数器与 IRQ 计数。

### 12.7 证据索引（§12 新增）

- `/tmp/fw4.new.dis`：`0x1d94–0x1df4`（本表全集；`0x1db8` 见 `/tmp/fw4.bin` 偏移 `0x1db8`= `fc 00 00 00`）、`0x1df8–0x1e2c`（动作分派）、`0x1e30–0x1f10`（bridge/tcam 已命中旁路）、`0x266c–0x2684`（状态闸门 0x2674/0x2680）、`0x278c–0x2924`（发送/描述符路径）、`0x2380–0x23d4`（`0x23a8` 非发送路径）、`0x2638–0x2658`（BB 提交）、`0x173c/0x2944`（bset 目标块）、`0x2a20–0x2a60`（hit 分支）
- `/tmp/fw4.bin` 偏移 `0x1db8` = `0x000000fc`（NOP）、`0x2a24` = `0x04800008`（与 `0x1e20` 同构）、`0x1de0` = `0xa8805809`
- `vendor/crysister/bcm685xx-packages/bcm6856-rnr-offload/runner/rnr-asm.py:294`（NOP）、`:303-355`（分支/bset/bclr）、`:371-383`（movi lo/hi/hi.z）、`:441-462`（ffs/ins/ext）、`:492-520`（natc_lkp）、`:1306-1307`（call 测试向量）
- `vendor/crysister/bcm685xx-packages/bcm6856-rnr-offload/runner/rnr_worker.S:263-264,470-471,531-532,618,2326`（ins 语义实证例）、`:240`（带注释的 ins）
- `port/rdpa-core/rdd/rdd_data_structures_auto.h:7915-7929`（`CLASSIFICATION_RESULT_INDEX_*`）、`:5857-5886`（`RDD_PACKET_BUFFER_DTS` 字段偏移）、`:10044-10280`（`RDD_FLOW_CACHE_CONTEXT_ENTRY_*` 宏）、`:13085,13180-13212`（`NATC_HIT` 位与计数器）
- `port/rdpa-core/rdd/rdd_init.c:1285-1296`（`ip_flow` 模块 offsets）、`port/rdpa-core/rdd/rdd_tuple_lkp.c:36-43,126-129`
- `docs/plans/M8-hwaccel-p210-results.md`、`port/owrt-test/logs/p210-*.txt`、`p209-tds-read120.txt`、`p208-natc-full.txt`


## 13. 第三次续查：动作分派表、TX_FLOW 索引与 `0x2450` 分支闭合（2026-12-31，p213 后）

### 13.1 结论摘要（先给答案）

1. **动作分派已确认**：`0x1d94–0x1e2c` 是 NATC 命中后的统一处理块；`r25 = 0x10000 | actions_vector`，`idx = ffs(r25)`，从 **大端 u16 表 `0x1fc0`** 取 handler 地址。`actions=0` 时 `ffs(0x10000)=16 → entry16 = 0x2450`。**注：p213 结果文档里“表项按小端读为 0x2450”的端序表述有误**（`24 50` 小端为 `0x5024`，是 NOP 填充；只有按大端 u16 读才是合法代码地址 0x2450），但“entry16=0x2450 已初始化”的结论正确。
2. **TX_FLOW 的真实索引 = `(u16 at r16+442) & 0x1ff`**（`0x1dd4→0x1de0 ins r8,r0,22,0,9→0x1df4`，`r0` 为硬连线 0），即 `byte58 | (tx_flow&1)<<8`（byte58: bit0=to_lan、bits4-6=tc、bit7=egress_cpu_vport；byte59=tx_flow 8b）。**这解释了 p212-b/c 的“无出口”**：`to_lan=1, tx_flow=2 → idx=1 → TX_FLOW[1]=0x40 (VALID=0)` → `0x25b4 bclr r15,7` 跳到 `0x23ec→0x23a8`，这是一条**不产生 trap、不写 BBH、只做 `bb_msg cmd=7` + `call 0x140` + 循环的“不发送/静默”路径**（`bb_msg cmd=7` 语义仍 U，见 §13.6）。
3. **p212-d0/d1（`to_lan=0,tx_flow=0,actions=0`）idx=0 → TX_FLOW[0]=0xa0 (VALID=1,qptr=32)** 通过了 0x25b4，说明 d0/d1 的失败点在 `0x25b8–0x2668` 之内或分派前的 `r30` 状态闸（§13.3）。
4. **actions 编码提醒**：p212-c 的 `e5_actions=8` 对应 `rdpa_fc_act_reserved`（`rdpa_ip_class_basic.h:47`），`_map_rdpa_to_rdd_actions`（`rdd_ip_class.c:39-98`）不映射它 → `actions_vector=0`，走 0x2450。p212-b 的 `actions=2`（POLICER）走 `0x1de4 bset → 0x173c` 的快捷分支（是否回到 0x2450 未证，U）。要测 SPDSVC 应使用 `0x2000`（`rdpa_fc_act_spdsvc`→`ACTION_ID_SPDSVC=3`→表项 0x12b0），要测 TTL 用 `0x4`（表项 0x0b80）。
5. **表项/常量判读（p213 dmem 表）**：`0x1fc0` 17 项大端 u16 动作表（见 §13.2）；`0x2200` TX_FLOW 320×1B（idx 0..0x13F，bit7 VALID，bits0-6 qptr）；`0x1280` 8 个 L2-header 拷贝片段描述符（高16=代码地址 0x24f0/0x24f8/0x2500/0x2524/0x2534/0x2554/0x2560/0x2584，低16=0x0008/0x0010 等）；`0x1e00` 内容 `02 10 00 9f…` 语义 U（无直接 `[0x1e00]` 引用，可能只能经计算地址访问）；`0x1bf8/0x1bf9/0x1bfa = 0`；`0x2200` 前 32B 冷启基线 = `a0 40 40 …`（idx0=0xa0 VALID/qptr32，**idx1..31=0x40 全无效**）；driver 的自有项 0x101/0x102/0x105 = 0x80/0x81/0x82（p210 fill 日志记录为“保留未改”）；`0x1be8–0x1bef = 01 68 01 80 00 b8 04 00` 按大端 u16 读为 `{res_offset=0x0168(=360), context_offset=0x0180(=384), key_offset=0x00b8(=184), flags=0x0004}`，与 `RDD_NAT_CACHE_CFG` 期望一致（且 flags bit2=1 与 `three_tuple_enable` 位置吻合）。

### 13.2 分派链与寄存器/表判读（证据）

- `r0` 为硬连线零寄存器：`rnr-asm.py:250`（“excluding hardwired r0”）；fw4 中无对 r0 的有效写（`grep " r0,"` 仅 `0x00e0 ld.w r0,[0x1a08]` 与 `0x2d00 adds r14,r0,r14`，属 `0x00e0` 处另有含义或伪指令）。
- `0x1d94–0x1e2c` 分派（`/tmp/fw4.new.dis`，配合 `/tmp/fw4.bin` 原始字）：
  - `0x1d94 ld.h r8,[r16+442]; st.h r8,[r16+344]`（保存 to_lan/tc/tx_flow 字）
  - `0x1d9c–0x1db8` 检查 results[0]/[1] bit31 → `0x2674`；`0x1db4 ld.w r8,[r16+380]; 0x1dbc bset r8,31,+29 → 0x1e30`（results[7] bit31 置位走 0x1e30 旁路）
  - `0x1dc0 ld.w r30,[r16+360]`（results[2]）；`andis r0,r30,0x80000000; beq 0x2674`；置位则继续
  - `0x1dcc ld.b r8,[r16+408]; ins r10,r8,9,0,7`；`0x1dd4 ld.h r8,[r16+442]; ins r12,r8,8,0,18`；`0x1ddc ld.h r25,[r16+406]`（actions_vector）
  - `0x1de0 ins r8,r0,22,0,9`（清 bits9..30）；`0x1de4 bset.1 r25,1,-426 → 0x173c`（bit1=POLICER 快捷分支）
  - `0x1dec andis r0,r17,0x800000; 0x1df0 bne.1 0x2664`（r17 bit23=1 → 0x2664 → `0x2668 jmp 0x278c`）
  - `0x1df4 st.h r8,[r16+342]`（fw 后续 0x259c 用的 TX_FLOW 索引来源）
  - `0x1df8 movi.hi r25,0x0001`（r25=0x10000|actions）；`0x1dfc movi r19,0x1fc0`；`0x1e00 ffs r8,r25`；`0x1e04 ins r19,r8,5,0,1`（索引×2）；`0x1e10 ld.h r8,[r19]`（大端取 handler）；`0x1e14 movi.lo r26,0x1e18`；`0x1e18 op=0xa0 rA=r14 rB=r25`；`0x1e1c ins r19,r14,5,0,1`；`0x1e20 op=0x04 rA=r8`；`0x1e24 addis r21,r14,1`；`0x1e28 ld.h r8,[r19]`；`0x1e2c jmp 0x266c`。
  - 后置闸门 `0x266c–0x2684`：`0x266c bset.1 r25,3,+182`（bit3 → 0x2944=SPDSVC 路径）；`0x2674 ext r8,r30,8,8; cmpi r8,1; beq.1 0x278c`；`0x2680 ext r20,r30,8,0; jmp.1 0x2380`。
- **动作表 0x1fc0（大端 u16，17 项；`/tmp/fw4.bin` 偏移 0x1fc0 起）**：

| idx | bit = RDD ACTION_ID | handler | 备注 |
|---|---|---|---|
| 0 | TRAP(=rdpa forward) | 0x0c00 | |
| 1 | POLICER | 0x17c4 | 另有 0x1de4→0x173c 快捷 |
| 2 | TTL | 0x0b80 | |
| 3 | SPDSVC | 0x12b0 | 由 rdpa 0x2000 映射 |
| 4 | DSCP | 0x0cc4 | |
| 5 | NAT_DS | 0x0a30 | |
| 6 | GRE | 0x0bfc = **0xfc NOP** | 落到 idx0 代码（可能的别名或空操作） |
| 7 | OPBITS_DS | 0x0d3c | |
| 8 | IPBITS_DS | 0x0ec4 | |
| 9 | PPPOE | 0x0ffc | |
| 10 | NAT_US | 0x0ad8 | |
| 11 | OPBITS_US | 0x0dd8 | |
| 12 | IPBITS_US | 0x0f60 | |
| 13 | DEFAULT | 0x1038 | DS 的 dslite/l2gre 映射到此 |
| 14 | GRE_TUNNEL | 0x12ac = **0xfc NOP** | 落到 idx3 代码 |
| 15 | LLC_SNAP_SET_LEN | 0x1674 | |
| 16 | 无 action（r25 bit16） | 0x2450 | 唯一使用 0x10000 的位 |

- 表中各地址均为 IMEM 合法指令边界；`0x0bf8/0x0bfc/0x12ac` 原始字均为 `0x000000fc`（`rnr-asm.py:294` NOP=0xfc）。`0x12a8 = 0x38b7a8`（ins r11,r14,14,0,0），`0x12b0 = 0x0480001a`。
- **`r25` 的第 16 位只可能由 `or 0x10000` 产生**（`0x1df8`），因为 RDD `ACTION_ID_*` 只占低 16 位（`actions_vector` 是 u16）。所以 "无任何 action" → 0x2450；任何 action bit 都会选中 0..15 的 handler。
- **TX_FLOW 索引公式验证**：`0x25a0` 附近 `movi.hi r18,0x22` 给基址 0x2200，`0x25b4 bclr r15,7,-114` 检查 VALID(bit7)，无效跳 0x23ec（→0x23a8）。p210 基线 idx0=0xa0(VALID,qptr 32)、0x101=0x80、0x102=0x81、0x105=0x82；`0x101/0x102/0x105` 对应 `to_lan=1` + `tx_flow` 低字节为 1/2/5 的奇数组合（与公式一致），`0x100=0x40` 对应 to_lan=0 + 偶数/0 的 tx_flow 组合里的 0x100 项。

### 13.3 `0x2450` 路径上的静默失败点（逐步，证据 `/tmp/fw4.new.dis`）

| 位置 | 条件/动作 | 不满足时 | 是否产生 trap/BBH/出口 |
|---|---|---|---|
| 0x2470–0x24e8 | `[r16+440]` byte56 bit7、`[403]&3`、`[136]` 选 tag 处理；`[304]`(scratch[120]) bit1=1 直接跳 0x259c | 走 L2 描述符表 0x1280（`>>2 &7`）、`op=0x04` 进入拷贝片段 0x24f0–0x2598 | 否（仅头部拷贝） |
| **0x25b4** | **`TX_FLOW[idx]` bit7 VALID=1** | **`0x23ec → 0x23a8 → 0x23ac`：静默不发送**（若 `[336]` bit7=1 则 `bb_msg cmd=7`，然后 `call 0x140`、`jmp 0x263c` 循环） | **不产生 trap、不写 BBH、无任何计数**（“无出口”的根因） |
| 0x25e8 | `[r16+304]` bit1=1 → 0x28c0（发 len=14+l2_size 的 DMA） | 继续 0x25ec | — |
| 0x25ec | `r13` bit30=0 → 0x2760（`dma_wr mode=3 len=16`） | 继续 0x25f8 `dma_wr mode=2 flags=0x17` | — |
| 0x2614–0x261c | `[r16+344]` bit15（tx_flow bit7）=1 → 0x27e4 | 继续 0x2620 | — |
| 0x2620–0x2624 | `r19 < 0x40` → 0x27dc | 否则继续 0x2628 | — |
| 0x2634 | `[0x1bf9] != 0` → 0x2744（`dma_wr` @0x2774 之前） | 继续 0x2638 | — |
| 0x2644–0x2658 | `bb_msg cmd=9`；`ctx_sleep 7`；`bb_msg cmd=8`；`jmp 0x23ac` | 循环 | 提交/让出，未证实=发送 |
| 0x23ac | `[r16+336]` bit7=1 → 清 bit7、`bb_msg cmd=7`、`call 0x140`、`st.b [336]`、`jmp 0x263c` | `call 0x140` 直接 | 同上 |
| 0x266c–0x2684 | `r30`(results[2]) 低字节/次低字节状态闸 | →0x278c 或 0x2380 | **d0/d1 是否到此、r30 实际值仍 U** |

结论：**`0x2450` 主路径中唯一静态可见的“静默丢弃”是 0x25b4（TX_FLOW 无效）**；其它分支要么继续处理、要么经 `dma_wr`/`bb_msg` 提交（语义部分 U）。`0x23a8` 路径不写 BBH，符合 p208/p209/p210/p212 “BBH 全 0、无 trap”的观测。

### 13.4 对 p212 四条结果的统一解释（可检验预测）

- **p212-c（to_lan=1,tx_flow=2,actions=8）**：actions=8 落在保留位（无映射）→ actions_vector=0 → 0x2450 → `[442]&0x1ff = 0x0201 & 0x1ff = 1` → `TX_FLOW[1]=0x40` 无效 → **0x25b4 静默丢弃**。与观测完全一致（冷启未 fill TX_FLOW[1]）。
- **p212-b（to_lan=1,tx_flow=2,actions=2）**：POLICER → `0x1de4` 快捷跳 `0x173c`；`0x173c` 之后是否汇入 0x2450 未证（U）。两条可能都落回 0x2450，则同样在 0x25b4 丢弃；即使不走 0x2450，其 0 出口也未能解释——需 §13.5 的 P214-A/E 区分。
- **p212-d0/d1（to_lan=0,tx_flow=0,actions=0）**：idx = `0x0000 & 0x1ff = 0` → `TX_FLOW[0]=0xa0` (VALID=1,qptr=32) → **通过 0x25b4**。之后无出口，则失败点只能是：① `r17` bit23=1 走了 0x2664→0x278c（非 header_update）；② `r30` 状态闸走了 0x2380（不发）；③ 0x25b8–0x2668 内某条件未满足（如 `[304]` bit1、r13 bit30、r19 长度、`[0x1bf9]`）；④ `0x278c/0x28c0` 后的 dma 或 bb 提交未被硬件消费。§13.6 给出实验区分。
- **p212-a（actions=0 无 LAN 标志）无出口**：同理，取决于 `r17`/`r30`/`[304]`，且 p212 里只有 a/b/c 改 actions 与 to_lan；四次都 0 出口说明存在一个**与 actions、TX_FLOW 无关的共同失败条件**（r17/r30/scratch[120] 三者之一直未满足）。

### 13.5 p214 最小单变量实验矩阵（建议，每轮命中后等 ≥360 s；全收 m2_natc/m2_fc//proc/net/dev/BBH/IRQ）

| 编号 | 唯一变量（其余同 p212-b：to_lan=1,tx_flow=2） | 驱动写入点/命令 | 判定 |
|---|---|---|---|
| **P214-A（首选）** | 先做 `txflow_fill`：把 `TX_FLOW[1]` 置 VALID=1,qptr=1（`echo "1 1 1" > txflow_fill`），再 actions=0 | 现有 debugfs `xrdp_m3_probe_main.c:3379-3440`（write "start end qptr"） | 若出现输出帧/BBH 计数/ r56 变化 → 0x25b4 是唯一门；若无变化 → 0x25b4 之后还有失效点，转 P214-C |
| **P214-B** | `e5_to_lan=0,e5_tx_flow=3,e5_actions=0` → 预测 idx = `(0x0300)&0x1ff = 0x100`（冷启 `TX_FLOW[0x100]=0x40` 无效） | overlay 参数 | 预测：静默无出口，与 c 同类；若与 d0(idx0) 不同则反证索引公式有误，回查 `0x1de0` |
| **P214-C** | `e5_to_lan=1,e5_tx_flow=3,e5_actions=0` → 预测 idx = `(0x0301)&0x1ff = 0x101`（`TX_FLOW[0x101]=0x80` VALID/qptr0，无需 fill） | overlay 参数 | 与 P214-A 互补：不经 fill 直接命中既有 VALID 项；若 0x101 与 0x1 行为不同 → VALID 门成立且可测后续路径；若 0x101 也 0 出口 → 失败在 0x25b8 之后 |
| **P214-D** | `e5_actions=4`（TTL → 表项 2=0x0b80），其余 to_lan=1,tx_flow=2 | overlay | 若 TTL 处理器能出帧/BBH → **0x2450 路径本身缺步骤**；若仍 0 出口 → 共同门在分派前或更后（r17/r30/ctx） |
| **P214-E** | `e5_actions=0x20`（NAT DS → 表项 5=0x0a30） | overlay | 交叉验证 D；NAT 需要额外 nat 参数时以“无 trap 变更”判读 |
| **P214-F** | `e5_actions=0x2000`（SPDSVC→表项 3=0x12b0，0x266c bit3→0x2944 块） | overlay | 探针：0x266c 之后路径若改变计数/日志则证明到达分派；否则证明连 0x1df8 都未到（H6 残留） |

执行顺序建议：**P214-A → P214-C → P214-D → P214-F → P214-B**（代价低、判别力高）。

### 13.6 仍未证实（U）

1. `0x1e00 op=0x04/0xa0`、`0x13/0xa6/0x50` 的真实语义（rnr-asm 未定义；`0x0480001a` 等出现 30+ 次，不能当作确定的间接调用/跳转；需 6858/6858B runner ISA 文档或动态观测）。
2. `r30`（results[2]）在 M8 硬件写回后的实际 32 位值及字节序（p209/p210 的 `control_raw` 为 host 读回，映射到 `[r16+360]` 的字节序未证），及其 `0x2674`/`0x2680` 分支走向。
3. handler 表 idx6/idx14 的 `0xfc` 是“别名落入下一个 handler”（0x0bfc→0x0c00、0x12ac→0x12b0）还是“空操作后继续”的占位。
4. `0x2380` 块是否为 trap/CPU 上送路径；`0x1bf9`（`0x2634` 分支）语义；`0x1e00`（`0x0210009f`）含义。
5. `0x173c`（POLICER 快捷）是否最终汇入 0x2450。
6. `0x25f8`/`0x28c0` 的 `dma_wr` 目标 ring 与 `bb_msg cmd=8/9` 到 BBH 的映射（是否真能触发 TX）。

### 13.7 证据索引（§13 新增）

- `/tmp/fw4.new.dis`：`0x1d94–0x1e2c`（分派链）、`0x2450–0x2668`（header_update 全程）、`0x23a8–0x2450`（0x23a8/0x23ec 静默路径、0x23d4 call 0x140）、`0x266c–0x2960`（后置闸门/发送块）、`0x29a0–0x2bd0`（NATC lookup/hit/miss）、`0x173c/0x2944`（bset 目标）
- `/tmp/fw4.bin`：偏移 `0x0bf8/0x0bfc/0x12ac` = `0x000000fc`（NOP）；`0x1fc0..0x1fe1` 动作表原始字节（大端 u16）；`0x1be8..0x1bef` 原始字节 `01 68 01 80 00 b8 04 00`；`0x1280..0x129f` 片段描述符表
- `port/rdpa-core/rdd/rdd_data_structures_auto.h:10044-10280`（`RDD_FLOW_CACHE_CONTEXT_ENTRY_*` 宏）、`:5857-5886`（`RDD_PACKET_BUFFER_DTS` 偏移）、`:13085-13212`（`RDD_NATC_CONTROL_ENTRY` / `NATC_HIT`）
- `vendor/broadcom-sdk/rdp/drivers/rdpa_gpl/include/rdpa_ip_class_basic.h:40-64`（`rdpa_fc_action` 位定义：ttl=1<<2、nat=1<<5、spdsvc=1<<13、reserved=1<<3）
- `port/rdpa-core/rdd/rdd_ip_class.c:39-98`（`_map_rdpa_to_rdd_actions`：reserved 无映射、dslite/l2gre→ACTION_ID_DEFAULT、spdsvc→ACTION_ID_SPDSVC）
- `port/xrdp/xrdp_m3_probe_main.c:2948-3010`（`xrdp_m3_m2_e5_compose`）、`:3379-3440`（`txflow_fill` debugfs）、`:3090-3094`（addfwd 日志 `tx_flow_idx` 为 host 字段 `0x100|tx_vport`）
- `vendor/crysister/bcm685xx-packages/bcm6856-rnr-offload/runner/rnr-asm.py:250`（r0 硬连线说明）、`:294`（NOP）、`:441-462`（ffs/ins/ext）
- `docs/plans/M8-hwaccel-p212-results.md`、`docs/plans/M8-hwaccel-p213-results.md`、`port/owrt-test/logs/p212-*.txt`、`p213-*.txt`

---

## 14. p214 六变体后追加：结果布局对齐、公共尾 `0x2638–0x2658` 与 p215 单变量计划（2027-01-01）

### 14.1 结论摘要

1. **p214 排除了“仅 action 分派/仅 TX_FLOW idx 错”**：A（actions=0，`0x2450` header_update 路径）、C（tx_flow=3）、D（TTL`0x0b80`）、F（SPDSVC`0x12b0`→`0x2944`）、F2（rdpa dslite→RDD `ACTION_ID_DEFAULT`，表项 14）、B（负对照）六者都 **0 出口、0 重写帧、BBH 计数无 +30、r56=0、无 Oops**。这排除了“只有 `0x2450` 或只有某 handler 坏”的假设，失败点在多条 handler 汇合的**公共发送尾**或其后（BBH_TX 消息格式/队列）。
2. **结果表布局对齐（消除 §11–§13 的 4 字节/字节序疑点）**：`natc_result_entry_t = {u32 natc_control(4B wrapper); RDD_FLOW_CACHE_CONTEXT_ENTRY_DTS(60B)}`（`port/rdpa-core/rdd/rdd_ip_class.c:32-36`；stock 4.1.45 同文件完全一致、`diff` 为空）。`SWAPBYTES` 在 `-DFIRMWARE_LITTLE_ENDIAN` 下是 `(x)` 直通（`port/rdpa-core/rdp_subsystem/access_macros.h:105-129`），故结果行就是 host LE 布局：`result[0..3]`=wrapper 计数器/控制、`result[4..63]`=flow context（fw4 的 `[r16+384..]` 按 flow context 0..59 读取：control=`+384`、actions=`+406`、queue=`+408`、to_lan/tc=`+442`、tx_flow=`+443`；与 `RDD_PACKET_BUFFER_DTS` 及 `RDD_FLOW_CACHE_CONTEXT_ENTRY_*` 宏逐一对应：`rdd_data_structures_auto.h:5857-5916`、`:10044-10280`）。
3. **A 与 D 都汇入同一公共尾 `0x2638–0x2658`**（A：`0x2450→…→0x259c→0x2634` 落入；D：`0x0b80→0x0bf0 jmp 0x278c→…→0x27d0 jmp 0x2638` 落入），该尾是 `bb_msg cmd=9` → `ctx_sleep` → `bb_msg(b14=1,b13=0,cmd=8)` → `jmp 0x23ac`。fw4 中另一条**已验证能出帧的 L2/桥接构造模板**（`0x2e8c–0x2eec`）在上述字段构造上明显更完整（descriptor、LAN bit26、`[0x1bf2]`、`dma_wr` 等），而 flow 尾的 cmd=8 操作数 `r12/r14/r10` 缺少这些字段 → **主假设：flow 尾构造的 cmd=8 消息被 BBH_TX 静默丢弃（无错误回显）**（高置信，但依赖“0x2638=发送尾”的解读，标 U1）。
4. **F2 映射不矛盾**：`e5_actions=0x200` 是 rdpa bit9（`rdpa_fc_act_dslite_tunnel`），`e5_dir=0` 走 `_map_rdpa_to_rdd_actions` 的 `ds` 分支置 `ACTION_ID_DEFAULT`（bit14=0x4000），反解码 `_map_rdd_to_rdpa_actions` 再把 `ACTION_ID_GRE_TUNNEL(14)` 映射成 rdpa `l2gre_tunnel`（bit11=0x800）→ 打印 `0x800`，与 §11/§13 的位表一致（`rdd_ip_class.c:39-98`）。

### 14.2 结果表布局与 fw4 访问偏移（逐字段核对）

证据（全部已核对）：

- `port/rdpa-core/rdd/rdd_data_structures_auto.h:10044-10280`：LE 与 BE 分支的首字段均为 `natc_control`（offset 0）；`l2_offset`=+20、`l2_size`=+21、`actions_vector`(u16)=+22、`queue`=+24、`l2_header`=+26..+57、`egress_cpu_vport`/`traffic_class`/`to_lan`=+58、`tx_flow`=+59。
- 实测 raw result64（`port/owrt-test/logs/*-add.txt`、`p208-natc-full.txt`）：key=`800000113040d43cc0a801650a000002` 的行 bytes 24=`0x12`（l2_offset=18）、bytes 26..27=`00 02`（示例变体 actions=0x0200）、bytes 30..61=未字节交换的 `00 e0 1a 5c 24 a6 20 78 52 c9 7d 3c 08 00…`、bytes 62..63=`01 02`（to_lan=1、tx_flow=2）→ 证明表行按 host LE 结构体直写、无整体 swap。
- fw4 偏移与本结构的对应：`[r16+360]`=classification_results[2]（352+8）、`[r16+384]`=contexts_list（flow context 0..59）、`[r16+406]`=flow[22] actions、`[r16+408]`=flow[24] queue、`[r16+442]`=flow[58] to_lan/tc、`[r16+443]`=flow[59] tx_flow、`[r16+344]`=resolution_context[8]（336+8）、`[r16+161]`=parser_result[33]、`[r16+304]/[305]`=scratch?（scratch 从 184 起，偏移需按 `RDD_PACKET_BUFFER_DTS` 的 scratch 子结构再看，标 U2）。
- 表行 wrapper `result[0..3]` 实测 `0x1e000000`（=30<<24，命中计数形态）与 `0x00000000`（未命中/新写）并存——说明 wrapper 是硬件计数器/控制字，**不是** fw4 在 `r21` 处 `ld.w` 的 `[r16+384]` 那个字；即 engine 把 flow context（60B）放在 packet buffer 的 `contexts_list` 起始，fw4 以 `contexts_list[0]` 为 flow.natc_control（bit30=natc_hit）。该“表行 +4 → packet buffer +0”的拷贝语义由 fw4 偏移反推（标 U3；但这是唯一让 60B 结构与全部 fw4 偏移自洽的解释）。

### 14.3 p214 六变体在 fw4 中的精确控制流

入口分派（`/tmp/fw4.new.dis`，已验证）：

- `0x1d94 ld.h r8,[r16+442]`→`0x1d98 st.h r8,[r16+344]`（tc/res_ctx）；`0x1dc0 ld.w r30,[r16+360]`（results[2]）；`0x1dc4 andis r0,r30,0x80000000`；`0x1dc8 beq→0x2674`（bit31=0 则走 `0x2674` 闸）；`0x1ddc ld.h r25,[r16+406]`（actions）；`0x1df8 movi.hi r25,0x0001`（强制 bit16=1）；`0x1dfc movi r19,0x1fc0`（分派表）；`0x1e00 ffs r8,r25`；`0x1e04 ins r19,r8,5,0,1`（+idx*2）；`0x1e10 ld.h r8,[r19]`；`0x1e18 op=0xa0`、`0x1e20 op=0x04`（两处 UNVERIFIED，疑为调用/间接跳转到表项地址）；`0x1e2c jmp.0 0x266c`。
- 表项索引 = `ffs(0x10000 | actions)`（`ffs` 是 first-set-bit，低生效位）。故：A/C（actions=0）→ idx 16 → `0x2450`；D（actions=0x4=TTL bit2）→ idx 2 → `0x0b80`；F（rdpa `0x2000`=spdsvc bit13 → RDD `ACTION_ID_SPDSVC`=bit3=0x8）→ idx 3 → `0x12b0`；F2（rdpa 0x200→RDD bit14）→ idx 14 → `0x12ac`（`0x12ac` 为 NOP，顺序落入 `0x12b0` → 与 F 同路径，标 U4）；B（tx_flow=3 但 actions=0）→ idx16，但 `0x25b4` VALID 检查（TX_FLOW[0x2200+0x100]=0x40）应拦截 → 静默返回（负对照符合预期）。

**A（actions=0，`0x2450` 路径）逐步**：

1. `0x2450–0x2594`：L2 header 拷贝/片段改写（`0x2450 ld.b r14,[r16+440]`、`0x24d8 ld.w r8,[r14+r8]` 取片段描述符（表 `0x1280`，步进 20B）、`0x24ec op=0x04` 进入片段、`0x2508/0x2548/0x2578 jmp 0x259c`）。
2. `0x259c–0x25b4`：`0x259c movi r15,0x2200`；`0x25a0 ld.h r18,[r16+342]`（idx，由 `0x1df4 st.h r8,[r16+342]` 写入）；`0x25ac ld.b r15,[r15+r18]`（TX_FLOW[idx]）；`0x25b4 bclr r15,7,-114` → **bit7(VALID)=0 跳 `0x23ec`**。A 的 idx=1（`txflow_fill idx=1` 实测 raw=0x81）VALID=1 → 通过。**A 确实过了 0x25b4。**
3. `0x25b8–0x2634` 逐条：
   - `0x25b8 movi r15,0x6e; 0x25bc subs r15,r15,r8`（r8=`[r16+304]`）；`0x25c0 ext r20,r11,14,0,0`；`0x25c4 cmp r20,r15`；`0x25c8 ble.1→0x25d4` → 若 `r20 > 0x6e-r8` 则落 `0x25cc`（否则 `0x25d4`）。
   - `0x25d4–0x25e4`：算 r18/r21、`0x25e4 ins r13,r21,11,0,18`（修改 r13=parser_result word?）。
   - `0x25e8 bset r8,1,+182` → `[r16+304]` bit1=1 时跳 `0x28c0`（`dma_wr mode=2 flags=0`）；否则 `0x25ec bclr.2 r13,30,+93` → r13 bit30=0 跳 `0x2760`。
   - `0x25f0–0x25f8`：组装 `dma_wr r14,r18,r15,mode=2,flags=0x17`（见 U5：目标 ring 未确认）。
   - `0x2604–0x2618`：`0x2614 ld.h r14,[r16+344]`；`0x261c bset r14,15,+114` → bit15=1 跳 `0x27e4`（注：`bset` 输出按条件跳，r14 bit15 初值来自 `resolution_context[8]` bit15）。
   - `0x2620 cmpi r19,0x40; 0x2624 bmi→0x27dc`（`r19=0x40` 复位后回落 `0x2628`）。
   - `0x2628 ins r11,r19,14,0,0`；`0x262c ld.b r15,[0x1bf9]`（`CPU_REDIRECT_MODE`，p213 读出 0）→ **`0x2634 cbnz r15→0x2744`**（值 0 → 不跳，继续 `0x2638`）。
   - `0x2638–0x2658`：公共尾（见下）。
4. 结论：A 在 `0x25b8–0x2634` 内，按当前 ctx 值（`[304] bit1`、`r13 bit30`、`res_ctx[8] bit15`、`r19 vs 0x40`、`[0x1bf9]=0`）**唯一确定地落到 `0x2638`**（各条件值未动态观测，标 U6）。

**D（TTL，`0x0b80`）逐步**：

- `0x0b80–0x0bec` 为 TTL 递减/校验块（`0x0b84 ld.h r14,[r16+…]` 等，详见 `/tmp/fw4.new.dis`）；`0x0bf0 jmp 0x278c`（2 ds：`0x0bf4 movi r20,0x2b`、`0x0bf8/0x0bfc NOP`）。
- `0x278c–0x27d0`：`cmpi r20,0x23; beq 0x28ec`（D 的 r20=0x2b 不等）；`ld.h r8,[r16+336]`；拼 r12/r10（`ins r10,r1,1,0,24`、`ins r10,r20,6,0,16`、`ins r10,r0,1,0,22`）；`cmpi r20,0x37; beq 0x2928`；**`0x27d0 jmp 0x2638`**。→ D 也落入 `0x2638`。

**F/F2（SPDSVC，`0x12b0`→`0x2944`）**：`0x12b0 op=0x04 rA=r8,rB=r0`（U）；`0x12b4 movi r18,4; 0x12b8 op=0x50 rA=r1,rB=r18`（U）；`0x12bc ext r18,r17,2,8,0; 0x12c0 st.b r18,[r16+240]; 0x12c4 jmp 0x35dc`（非 `0x2638`）。lead 指出的 `0x266c bset.1 r25,3,+182` 是**在分派后回到 `0x266c` 时**对 actions bit3 的附加分流（→`0x2944`）；若 `0x1e20 op=0x04` 是尾调用不返回，则该闸可能只在 `0x1e2c` 路径用到（标 U7）。无论走 `0x12c4 jmp 0x35dc` 还是 `0x2944→0x29b8/0x29c0`，F 仍 0 出口，说明 `0x2944/0x35dc` 路径最终也未发帧或同被 BBH 丢弃。

**公共尾 `0x2638–0x2658`**：

```
0x2638 subis  r11, r11, 4
0x263c movi   r14, 0x12
0x2640 ins    r14, r9, 8, 0, 6
0x2644 bb_msg r0, r14, r0, b14=0,b13=0, cmd=0x09
0x2648 ins    r14, r8, 10, 0, 6
0x264c ctx_sleep 0x17e4, 7            # 2 ds
0x2650 bb_msg r12, r14, r10, b14=1,b13=0, cmd=0x08   # ds1
0x2654 NOP                              # ds2
0x2658 jmp    0x23ac
0x23ac ld.b   r17, [r16+336]
0x23b0 movi   r18, 0x12
0x23b4 bclr.2 r17, 7, +8               # bit7=0 → 0x23d4；否则 0x23bc
0x23bc movi   r14, 0x30; movi r18, 0; 0x23c4 ext r15,r11,7,14,0; 0x23c8 subs r19,r15,r1
0x23cc bb_msg r0, r14, r18, b14=0,b13=1, cmd=0x07
0x23d0 movi   r18, 0x1e
0x23d4 call   0x0140
0x23d8 st.b   r17, [r16+336]
0x23e0 jmp    0x263c
```

- 该结构（cmd=9 → ctx_sleep → cmd=8 `b14=1` → 回 `0x23ac` → cmd=7 `b13=1` → `call 0x140` → `0x23e0 jmp 0x263c`）是一个**“发一段（cmd=8）+ 归还 credit/ack（cmd=7）”的循环**，对应 L2/多段发送。
- 对照 fw4 中**已知能出帧的构造模板**（`0x2e8c–0x2eec`）：
  - `0x2e8c ext r29,r18,14,1,0; ins r29,r1,1,0,30; addis r29,0x480000`（descriptor 低位+bit30+0x480000）；
  - `0x2eb8 oris r26,r10,0x08000000; ld.h r18,[0x1bf2]; ins r26,r18,9,0,7`（queue/标志）；
  - `0x2ec4–0x2ecc` 构造 r28：`ins r18,6,9,18`、**`ins r28,r1,1,0,26`（LAN/端口 bit26）**、`ins r28,r29,18,0,0`；
  - `0x2ee8 ins r17,r27,10,22,6`；**`0x2eec bb_msg r28,r17,r26,b14=1,b13=0,cmd=8`**；
  - `0x2ef0–0x2f00`：`op=0x04`；`bb_msg r0,r18,r0,b14=0,b13=1,cmd=7`（收尾）。
- flow 尾的 cmd=8 操作数是 `r12`（仅 `0x2604 ins r12,r1,1,0,30`，无 bit26、无 `[0x1bf2]`、无 `0x480000` descriptor）、`r14`（`0x12|(r9<<6)|(r8<<16)`）、`r10`（分派块 `0x1dd0 ins r10,r8,9,0,7` 由 queue 组装，无 `0x08000000`），且 `0x2638` 先 `subis r11,4`。→ **两条路径的消息布局在 fw4 内不对称**：L2 模板显式构造 descriptor/LAN-bit/flag，flow 尾没有。

### 14.4 失败点排序（供 p215 判读）

| 序 | 假设 | 依据 | 反证/区分实验 |
|---|---|---|---|
| **H-A（主）** | `0x2650` 的 flow 版 `cmd=8` 消息体缺 descriptor/LAN bit26/flag（或 cmd=9 前置消息格式不对），BBH_TX 静默丢包，故 `bbh_cnt` 无 +30、pktmon 0 Rx | 上节模板对比；`0x2638` 是 A/D 共同终点；`bbh` 无增量 | 修 host 可见字段使 flow 走与 L2 相同尾不可行；改测：在 flow 命中前先让一包过 L2 桥（确认模板），再对它做 flow hit，读 `BBH_TX`/队列计数与 `0x2eec` 的字段差异 |
| **H-B** | `0x2638` 循环条件依赖 `r11`；A/C 的 `l2_size=0` 使 `r11` 异常 → 循环/提前退出 | `0x2638 subis r11,r11,4`；`0x23e0 jmp 0x263c` 回环 | p215：设 `l2_size` 非 0（`e5_l2_size=60`）再测 A；若仍 0 出口则 H-B 弱 |
| **H-C** | `0x1bf9 CPU_REDIRECT_MODE=0` 走错分支（`0x2634` 不跳 `0x2744`） | `[0x1bf9]` 读出 0；`0x2744..0x2754` 是另一条通向 `0x278c` 的路径 | p215：通过 host API 设 `CPU_REDIRECT_MODE=1/2`（`rdd_runner_cpu_redirect_mode_set` 或 `rdd_data_structures_auto.h:6998-7028` 定义）后重测 A/D |
| **H-D** | `0x25f8`/`0x28c0` 的 `dma_wr` 目标不是我们以为的 ring（`flags=0x17` 的目标未确认），或 `0x25e8` 分支值不对 | 需要 `[r16+304]` bit1 实测值 | p215：读 `bcm` ring 计数 + `pktmon`；尝试设 host 字段使 `[304]` bit1=1/0 |
| **H-E** | F/F2 的 `0x12c4 jmp 0x35dc`/`0x2944` 路径才含真正发送，而 A/D 所走 `0x2638` 是**错误/回收**路径 | F 也 0 出口；`0x2944→0x29b8/0x29c0` 回到 NATC lookup 循环（`0x29c0..0x2a60`）疑似继续查表 | p215：只改 `actions=0x2000` 且打印 `[304]`/`r11`；若 F 的 `0x12c4` 分支可观测（如 `[0x23b4]` 或 NATC 计数二次增长），证明 F 走了不同路径 |
| **H-F** | 需要 `to_lan=1` 的 `egress_cpu_vport`/`tx_vport`（flow[58] 低 5 位？）与 vport 配置匹配；当前 tc/egress 字段为 0 导致无出口 | p214-A/C 仍 0；`0x27e4–0x2888` 使用 `[r16+442]/[r16+443]` | p215：设 `e5_to_lan=1` + `traffic_class`/egress vport 对应 `0x27e4` 分支（注意 `0x261c res_ctx[8] bit15` 需为 1） |

### 14.5 与 p206 能出帧路径的对照（L2 硬转发）

- p206 的 4 方向 LAN↔LAN 转发出帧，路径属于 fw4 的**L2 bridge FWD**（`0x2e8c–0x2eec` 模板附近；VLAN/port 信息来自 bridge/hash），期间不需 host flow context（E5），也无需 NATC。该模板中已确认存在的字段：descriptor（`0x480000`+bit30）、`[0x1bf2]`（`ld.h`）、LAN bit26（`ins r28,r1,1,0,26`）、`ins r28,r29,18,0,0`、`ins r17,r27,10,22,6`。
- E5（flow hit）路径中：A 经 `0x2450` 只做 L2 header 改写，随后 `0x2638` 尾的 cmd=8 用 `r12/r14/r10`，**未发现**上述 descriptor/LAN bit26/`[0x1bf2]` 构造；`r12` 仅由 `0x2604 ins r12,r1,1,0,30` 构造。故 E5 尾不像是可直接出帧的 L2 模板；除非 BBH_TX 对 flow 尾消息有不同解码路径（U）。
- 另有 `0x27e4–0x2888`（当 `res_ctx[8] bit15`=1）构造带 `[r16+443]`（tx_flow/port）与 `ld.w [r16+0xb8]`、`[0x1be4]/[0x1be6]` 比较的分支，疑似选择物理口/队列后汇入 `0x2638`；该块与 `0x2744`（`[0x1bf9]≠0`）是 p215 的重点探针对象。

### 14.6 p215 最小单变量实验（仅改 host 可调字段/debugfs 既有旋钮，不重编译 ko）

1. **P215-1（验证 H-B）**：在 p214-A 基础上仅设 `e5_l2_size=60`（或 `e5_l2_offset=18` 保持），观察是否出现 pktmon Rx / bbh 计数。判据：出口帧出现且 pktmon 源 IP/MAC 与 key 对应 → H-B 成立；仍 0 → 排除。
2. **P215-2（验证 H-C）**：A 基础上把 `CPU_REDIRECT_MODE`（0x1bf9）设为 1 或 2（若 host 无现成接口，则读 `rdd_data_structures_auto.h:6998-7028` 的结构与现有 `cpu_redirect_mode_set` API；或暴露只读 debugfs 显示 `[0x1bf9]`，不改逻辑）。判据：`0x2634` 分支改变后出现出口 → H-C。
3. **P215-3（验证 H-E）**：按 p214-F 配置（actions=0x2000），轮询 3 min；比较 `NATC hit` 是否二次增长、`m2_natc` raw wrapper 是否变化、`[0x23b4]`（锁/状态）是否变。判据：若走 `0x2944→0x29c0` 循环则 hit 计数或 key 表项会变。
4. **P215-4（验证 H-F）**：A 基础上仅改 `e5_to_lan`（0/1）或 `tx_vport`/`traffic_class`，读 `0x261c` 的 res_ctx bit15 与 `[r16+443]` 对应的 ctx 值（可在驱动 addfwd 日志里把 flow[58]/[59] 打印出来，仅加 printk，不改逻辑）。判据：不同 trace 分支或出口出现。
5. **P215-5（验证 H-A，静态侧最小）**：在驱动成功路径（p206 L2 命中时）把同一个 packet 的 `bb_msg` 操作数（不可见）不可行；替代做法：在同一板上先让 L2 bridge 转发（已知 PASS），紧接着只给该流加 flow hit，比较 `BBH_TX` 队列/端口计数是否被 L2 占用（区分是 flow 尾没发还是发了被丢）。

### 14.7 未证实（U）

- U1 `0x2638` 尾是否确实等于“发送”（还是回收/释放）；`bb_msg cmd=9/8/7` 的语义来自 opcode 表推断（rnr-asm 无 6858 私有含义文档）。
- U2 `[r16+304]/[r16+305]`、`[r16+161]`、`r13`、`r11`、`r9` 的具体来源字段（packet buffer scratch/pd 子结构待核 `RDD_PACKET_BUFFER_DTS` 的 scratch 布局）。
- U3 表行到 packet buffer 的复制语义（wrapper 4B 是否保留、从 result+4 拷贝 60B）。
- U4 `0x12ac` 是否仅 NOP 后落入 `0x12b0`。
- U5 `0x25f8 dma_wr mode=2 flags=0x17` 与 `0x28c0 dma_wr flags=0` 的目标 ring/地址。
- U6 A 路径中 `[304] bit1`、`r13 bit30`、`res_ctx[8] bit15`、`r19` 的实际数值（未动态观测）。
- U7 `0x1e20 op=0x04` 是 call 还是 jmp（决定 handler 返回后是否经 `0x1e2c→0x266c`）。
- U8 `0x2738/0x2750` 等分支条件 `[r17]` 前面未逐字核对（只列关键）。

### 14.8 证据索引（§14 新增）

- `/tmp/fw4.new.dis`（225750 B，2026-12-31 20:05）：`0x1d94–0x1e2c`（分派）、`0x1e30–0x1e6c`、`0x23a8–0x2450`（丢弃/返回/call 0x140）、`0x2450–0x259c`（header_update 入口与片段循环）、`0x259c–0x2668`（TX_FLOW VALID、dma_wr、闸门、`0x2638` 尾）、`0x266c–0x2960`（post-dispatch 闸与发送块 `0x278c`、`0x27e4`、`0x28c0`、`0x28ec`、`0x2944`）、`0x29b4–0x2b18`（NATC lookup/hit/miss/fill）、`0x2e8c–0x2f00`（L2 出帧模板）、`0x0b80–0x0bfc`（TTL handler）、`0x1290–0x12c4`（SPDSVC handler）
- `/tmp/fw4.bin`：`0x0bf8/0x0bfc/0x12ac = 0x000000fc`（NOP）
- `docs/plans/M8-hwaccel-p212-results.md`、`M8-hwaccel-p213-results.md`、`port/owrt-test/logs/` 下 `p212-*`、`p213-*`、`p214-*`（A/C/D/F/F2/B 日志）
- `port/rdpa-core/rdd/rdd_ip_class.c:32-36`（`natc_result_entry_t`）、`:39-120`（`_map_rdpa_to_rdd_actions` / `_map_rdd_to_rdpa_actions`）、`:125-265`（compose/decompose）
- `port/rdpa-core/rdd/rdd_data_structures_auto.h:5857-5916`（`RDD_PACKET_BUFFER_DTS`）、`:9919-9920`、`:10044-10280`（`RDD_FLOW_CACHE_CONTEXT_ENTRY_*`）
- `port/rdpa-core/rdp_subsystem/access_macros.h:105-129`（`SWAPBYTES` 在 `FIRMWARE_LITTLE_ENDIAN` 下为 no-op）
- `kernel-4.1.45/kernel-include/sdk/rdp-include/target/rdd/rdd_ip_class.c`（与 port 同内容）、`runner_fw_4.c`（两边 md5 均 `66f8c286645ee10ac4ce4c75f7df4383`）
- `port/rdpa-core/rdp_subsystem/rdp_drv_natc.c:416-434`（result_entry_get 仅 MREAD_BLK_8）、`:493`（result_entry_add MWRITE_BLK_8）、`:574-612`（key_result_entry_add，res_len=64）
- `vendor/broadcom-sdk/rdp/drivers/rdpa_gpl/include/rdpa_ip_class_basic.h:40-64`（`rdpa_fc_act_*` 位：forward0, policer1, ttl2, reserved3, dscp4, nat5, gre6, opbit7, ipbit8, dslite9, pppoe10, l2gre11, service_q12, spdsvc13, llc_snap14）
- `rdd_runner_defs_auto.h:1128-1136`（`IMAGE_4_CPU_REDIRECT_MODE_ADDRESS=0x1bf9`）、`rdd_data_structures_auto.h:6998-7028`（`RDD_CPU_REDIRECT_MODE_DTS`）

---

## 15. p214 后追加：两条 `cmd=8` 消息逐位对比、host 可改项与 p215

> 说明：fw4 寄存器含义按 `/tmp/fw4.new.dis` 逐指令静态追踪；`op=0x04/0x12/0x50/0xa0` 等 UNVERIFIED 指令不做语义断言（标 U）。`ins rd,rs,width,src_pos,dst_pos` 语义经 `0x1e04`（表索引）与 `0x1de0`（清 flow[58] 高位取低 9 位）校验为**"位域插入：[dst_pos+width-1:dst_pos] ← rs[src_pos+width-1:src_pos]"**（`rnr-asm.py:450-454`）。

### 15.1 两条 `cmd=8` 消息的逐位组成

**A. L2/桥转发模板（`0x2e80–0x2eec`）**

调用 `0x2eec bb_msg r28, r17, r26, b14=1, b13=0, cmd=8`（`/tmp/fw4.new.dis`）。前置：

| 指令 | 效果（按 ins/ext 语义） |
|---|---|
| `0x2e88 ins r17, r21, 10, 0, 6` | `r17[15:6] = r21[9:0]` |
| `0x2e8c ext r29, r18, 14, 1, 0` | `r29[13:0] = r18[14:1]`（缓冲区地址/偏移） |
| `0x2e90 ins r29, r1, 1, 0, 30` | `r29[30] = r1[0]` |
| `0x2e94 addis r29, r29, 0x480000` | `r29 += 0x480000`（bit19/22；DMA 描述符标志） |
| `0x2eac dma_wr r8, r29, r15, mode=2, flags=0x17` | 先发 2-ds 的 DMA 写（`r15=min(r11[13:0],0x6e)`，`0x2e98–0x2ea8`） |
| `0x2eb8 oris r26, r10, 0x08000000` | `r26 = r10 | (1<<27)`（**msg2 bit27=1**） |
| `0x2ebc ld.h r18, [0x1bf2]` | **`[0x1bf2] = IMAGE_4_RX_MIRRORING_CONFIGURATION_ADDRESS`**（`port/rdpa-core/rdd/rdd_runner_defs_auto.h:1116`；`rdd_data_structures_auto.c:4226-4237` 全核同址） |
| `0x2ec0 ins r26, r18, 9, 0, 7` | `r26[15:7] = mirror[8:0]`（覆盖 r10 的 [15:7] 位域） |
| `0x2ec4 adds r28, r12, r0` | `r28 = r12`（`r0` 恒 0；`rnr-asm.py:250`） |
| `0x2ec8 ins r28, r18, 6, 9, 18` | `r28[23:18] = mirror[14:9]` |
| `0x2ecc ins r28, r1, 1, 0, 26` | `r28[26] = r1[0]` |
| `0x2ed0 subis r27, r11, 4` | `r27 = r11 - 4` |
| `0x2ed4 ins r11, r20, 10, 0, 22` | `r11[31:22] = r20[9:0]` |
| `0x2ee4 ins r28, r29, 18, 0, 0` | `r28[17:0] = r29[17:0]`（= 缓冲区偏移） |
| `0x2ee8 ins r17, r27, 10, 22, 6` | `r17[15:6] = r27[31:22]`（**静态为 0**，见 15.2） |

- **msg0 = r28**：`[17:0]`=缓冲区偏移（`r29[17:0]`）；`[23:18]`=mirror[14:9]；`[26]`=`r1[0]`；`[31:27]`=`r12[31:27]`。
- **msg1 = r17**：`[15:6]`=`r21[9:0]`（后被 `0x2ee8` 覆盖为 `r27[31:22]`，恒 0）；`[31:22]`=0。
- **msg2 = r26**：`bit27`=1；`[15:7]`=mirror[8:0]；其余=`r10`（高位继承）。
- 前置 `0x2e78–0x2e7c`：`movi r17,0; jmp 0x180`（另一分支，走 CPU redirect）；进入 `0x2e80` 的上游是 `0x1c3c bne.2 → 0x2e78`，条件是 `r22` bit30（`r22` 由 `0x1c58 ld.w r22,[r4+r17]` 表项装载，疑似端口/队列/镜像表；条目语义 U）。

**B. flow 尾（`0x2638–0x2658`）**

| 指令 | 效果 |
|---|---|
| `0x2638 subis r11, r11, 4` | `r11 -= 4`（长度类字段；见 15.3） |
| `0x263c movi r14, 0x12` | `r14 = 0x12`（18 = 以太头长度/l2_offset） |
| `0x2640 ins r14, r9, 8, 0, 6` | `r14[13:6] = r9[7:0]`（仅用于 cmd=9） |
| `0x2644 bb_msg r0, r14, r0, b14=0, b13=0, cmd=9` | **前置 cmd=9 消息**：msg1=`0x12\|(r9[7:0]<<6)` |
| `0x2648 ins r14, r8, 10, 0, 6` | `r14[15:6] = r8[9:0]`，其中 `0x2630 ext r8, r11, 10, 22, 0` → `r8=r11[31:22]`（在 `subis` 之前取值） |
| `0x264c ctx_sleep 0x17e4, 7` | 2 ds：`0x2650/0x2654`，即 cmd=8 在延迟槽执行 |
| `0x2650 bb_msg r12, r14, r10, b14=1, b13=0, cmd=8` | 发送消息 |
| `0x2658 jmp 0x23ac` | → `cmd=7`（`0x23cc`）→ `call 0x140` → `0x23e0 jmp 0x263c` 形成循环（r11 逐次 -4 直到退出/条件） |
| `0x2604 ins r12, r1, 1, 0, 30` | `r12[30] = r1[0]` |
| `0x1dd8 ins r12, r8, 8, 0, 18`（分派块） | `r12[25:18] = flow[58][7:0]`（`[r16+442]`：to_lan/traffic_class/egress 打包字节，宏见 `rdd_data_structures_auto.h:10044-10280`） |
| `0x1dd0 ins r10, r8, 9, 0, 7`（分派块） | `r10[15:7] = flow[24][8:0]`（`[r16+408]` = queue） |

- **msg0 = r12**：`[25:18]`=flow[58][7:0]；`[30]`=`r1[0]`；`[31]`、`[29:26]`=进入分派前 r12 的原值（未被 flow 路径重写；`0x1d28 bset r12,26,+12` / `0x1c24 ins r12,r0,1,0,26` 决定 bit26/27，取决于上游分支——**我们 flow-hit 路径上游走哪一支未证实 U**）。
- **msg1 = r14**：低 6 位=`0x12`；`[15:6]`=`r11[31:22]`（=在 `subis` 之前的高 10 位）；`[31:16]`=0。
- **msg2 = r10**：`[15:7]`=queue（flow[24]）；其余位=进入分派前的 r10 原值（**无 `0x08000000`**）。

**C. 差异清单**

| 位域 | L2 模板 | flow 尾 | host 可改? / 来源 |
|---|---|---|---|
| msg0 `[17:0]` | 缓冲区偏移（`r29[17:0]`） | 未写：由 r12 继承（进入分派前 r12） | 否（`r12` 在分派前未被 flow 字段填充） |
| msg0 `[23:18]` | `mirror[14:9]`（`[0x1bf2]`） | 未写：由 r12 继承 | 间接：flow[58] 只写 `[25:18]`，覆盖了 `[23:18]`！ |
| msg0 `[26]` | `r1[0]` | 未显式写；仅当上游 `0x1d28` 走过时 `r12[26]=1` | 上游分支决定（U） |
| msg0 `[31:27]` | r12[31:27] | r12[31:27] | 否 |
| msg1 `[5:0]` | `0x12`（r17 初值）或 0 | `0x12` | 否（常量；l2_offset=18 一致） |
| msg1 `[15:6]` | `r21[9:0]`（后被 `0x2ee8` 写 0） | `r11[31:22]` | 否（`r11` 来自上游描述符/参数） |
| msg1 `[31:22]` | 0（`r27[31:22]`=0） | 0 | — |
| msg2 `bit27` | **1**（`0x2eb8 oris`） | **未置位**（=r10 继承值） | 否（常量在 L2 块） |
| msg2 `[15:7]` | `mirror[8:0]` | `flow[24]` queue | **是**：`queue` 字段（flow context 偏移 24） |
| msg2 其它 | r10 继承 | r10 继承 | 否 |

### 15.2 哪些差异可能是真因、哪些其实无关

1. **`[0x1bf2]` 的两个位域（msg0[23:18]、msg2[15:7]）大概率无关**：`[0x1bf2] = RX_MIRRORING_CONFIGURATION`，是**端口镜像**配置。p213 全寄存器 dump 未显示 mirror 使能（若为 0，L2 模板的 `ins r26,r18,9,0,7` 与 `ins r28,r18,6,9,18` 都只是清 0，L2 仍能出帧），因此“flow 尾没有镜像位”本身不影响正常转发。**反而是 flow 尾用 flow[58] 写 `[25:18]`、用 queue 写 `[15:7]`，把 L2 在这两处留给 mirror 的位换成了 flow 字段——若 BBH 解码要求同一位域语义一致，则这里反而可能把 flow 字段放错了位置。**（U：BBH 消息格式未见于源码）
2. **msg2 bit27 差异（唯一在 L2 块硬编码置 1、flow 块完全没有）**：这是两条路径在 `bb_msg cmd=8` 上最纯粹的标志差异，且值来自常量而非 host 字段。若它是“有效/入队/描述符存在”标志，flow 尾会静默无效——与“0 出口、无错误日志”吻合。**但 host 侧无可写字段能补它**（除非某个 flow/vport/port 配置让另一条分支被选中，见 15.4）。
3. **msg1 `[15:6]`**：L2 里 `0x2e88` 的 `r21`（来自 `0x1b9c ld.b r21,[r8+r18]` / `0x1c00 ld.b r21,[r20+r14]` 表查找）被随后 `0x2ee8` 覆盖；flow 里是 `r11[31:22]`。两者都可能是 0 或相同来源，**不建议作为首个实验点**。
4. **stock 为什么能工作**：stock 4.1.45 的 `rdd_ip_class.c` 与 fw4 与本仓**逐字节相同**（`diff` 空、md5 `66f8c286…`）。stock 若也走 flow-cache，则它走的是同一条 `0x2638` 尾与同一 fw4——也就是说**要么 stock 的 packet/ctx 状态使上游分支（`0x25e8/0x25ec/0x261c/0x2634`）走了别的路，要么 stock 从不产生该场景的 NATC result（例如 `ip_class_method` 实际为 exception/未启用 flow-cache，或 `full_flow_cache_mode` 关闭，或仅 L2 桥接被使用）**。目前尚未取得 stock 4.1.45 运行时 `ip_class_method`/`full_flow_cache_mode`/`rx_mirroring_cfg` 的实机值 → **列为 U（p214 后的首要外部查证项）**。
5. **host 可改字段汇总**（E5 result entry → flow context）：
   - `flow[58]`（`[r16+442]`，8 位打包：to_lan/traffic_class/egress_cpu_vport 等，`rdd_data_structures_auto.h:10044-10280`）→ 进 `r12[25:18]` 与 `res_ctx[8]`（`0x1d94–0x1d98`）。
   - `flow[24]`（`[r16+408]`，queue）→ 进 `r10[15:7]`（`0x1dcc–0x1dd0`）。
   - `flow[22..23]`（actions）→ 选 handler（`0x1ddc/0x1e00`）。
   - `flow[59]`（`[r16+443]`，tx_flow）→ 只在 `0x27e4` 等分支用；`0x2638` 尾不用。
   - `flow[20]`（l2_offset=18）、`flow[21]`（l2_size）、`flow[26..57]`（l2_header）。
   - 注意 **host 无法直接写 r1、r9、r11、r12 高位、r21**（这些是上游/固件寄存器）；因此若差异 2 是真因，host 只能通过选择不同上游分支或不同 `handler/流量类别` 绕过，而不能补位。

### 15.3 H-B（l2_size=0）核对

- `0x2638 subis r11, r11, 4` 的 `r11` **不是** flow[21]（l2_size）；`0x25c0 ext r20, r11, 14, 0, 0` 取的是 `r11[13:0]`，而 `r11[31:22]` 又被 `0x2630` 取用 → `r11` 是**上游传入的包/描述符打包字**（长度在低 14 位），其来源未在 `0x2450` 内赋值（U）。
- `0x25cc subis r19, r23, 0x12`（`r23`=`[r16+404]`，即 flow 区/解析偏移），`0x2610 subs r19, r14, r8`；这些与 flow[21]（l2_size）无直接赋值关系。**因此 “设 l2_size=60 能修” 无静态证据，仅作为低成本试错**（p215-1）；它是单变量、只写 result entry，失败即可排除，值得做。
- 若 `l2_hdr_size` knob 在 `xrdp_m3_m2_e5_compose` 中映射到 `l2_size = l2_hdr_size - 14`（`rdd_ip_class.c:132-251`；`flow[21]`），则 host 设 `l2_hdr_size=74` 确实会把 flow[21] 置 60；但它是否会进入 `r11`/msg 长度未知（U）。

### 15.4 p215 最小实验（优先不重编 ko；需要时列新 debugfs）

| 编号 | 改动（单变量） | 预期与判读 |
|---|---|---|
| **P215-1** | `e5_l2_size=60`（经既有 `l2_hdr_size=74` knob，仅 A 变体） | 若出现出口/BBH 计数 → H-B 成立；否则排除 l2_size |
| **P215-2** | 既有 `e5_l2_size=0` 基础上改 `queue`（flow[24]，取 0/1/2/5…）与 `traffic_class`（flow[58] 位域） | 若某 queue 值出帧 → 证明 `0x2650` 的 msg2[15:7]（queue）被正确消费，尾本身可用；否则 H-A 进一步坐实 |
| **P215-3** | 设 `[0x1bf9] CPU_REDIRECT_MODE`=1/2（需 host 侧 API `rdd_runner_cpu_redirect_mode_set` 或新 debugfs `e5_cpu_redirect_mode`，写入 `rdd_data_structures_auto.h` 定义的 RDD_CPU_REDIRECT_MODE_DTS entry；若已存在则直接 writable） | 若 `0x2634` 走 `0x2744` 后出帧 → 说明 `0x2638` 尾/其前段不是正常发送路径，H-C 成立 |
| **P215-4** | `actions=0x2000`（F）重复并读 `[0x1bf2]`、`[0x23b4]`、vport/tc 计数 | 若 `[0x23b4]` 或 NATC 计数二次增长，说明 F 确实进入 `0x2944` 循环而非静默退出 |
| **P215-5** | 需要新 debugfs（仅加 printk/只读视图，不改逻辑）：`e5_dump_ctx` 输出每个匹配包的 `flow[58]`、`flow[59]`、`flow[24]`、`flow[21]`，以及驱动侧能观察到的 TX ring 计数值 | 把“host 写入值”与“fw4 实际消费值”对齐，排除 compose 字段写错（例如 `to_lan` 打包位序） |
| **P215-6** | 在 p206 已验证的 L2 桥转发起包后立刻给同 5 元组装 flow hit（不重启），抓 `bbh_tx` 计数变化 | 若 L2 出帧而 flow 不出、且两者都进 `cmd=8`，直接证明 flow 的 cmd=8 操作数不被 BBH 接受（H-A） |

所有实验均在现有 overlay/参数/既有 `txflow_fill`/`m2_natc` 框架下进行，不改动 `port/xrdp` 逻辑；无新 debugfs 时优先用 `p201_overlay/60-xrdp-m3` 的参数文件与已有 sysfs 旋钮。

### 15.5 未证实（U，§15）

- U9 `bb_msg cmd=8` 三操作数的真实字段语义（BBH 消息格式未在源码公开）；以上“msg0/1/2”仅按寄存器构造顺序命名。
- U10 `r1` 的运行期值（`0x001c ld.w r1,[0x1624]`、`0x00e4 ld.w r1,[0x1a0c]`，初始化写入点 `0x0058 st.w r1,[0x1a0c]`；`[0x1624]` 的值未在 DMEM dump 中找到，疑为常量 1 或 core 掩码）。
- U11 `r9`、`r11`、`r21`、`r22` 在 flow-hit 路径的运行期来源/数值；`0x1c3c` 分支 `r22 bit30` 的语义。
- U12 `0x2e80–0x2eec` 是否确实为“普通 L2/桥转发出帧路径”（而非镜像/RX-mirror 专用）：其中使用 `[0x1bf2] RX_MIRRORING_CONFIG` 与 `0x2e78` 附近的 CPU-redirect，说明它很可能是**带镜像/重定向标志的通用 BBH 发送块**；若成立，则 `bit27` 等字段可能是镜像专用而非普通路径必需 → 需 p214/p206 输入路径进一步对照。
- U13 stock 4.1.45 运行期 `ip_class_method`、`full_flow_cache_mode`、`rx_mirroring_cfg` 实际值（决定 stock 是否真的走本 flow-cache 路径）。

### 15.6 证据索引（§15 新增）

- `/tmp/fw4.new.dis`：`0x2e80–0x2f00`（L2/镜像模板全部指令）、`0x2630–0x2658`（flow 尾 msg 构造）、`0x1d94–0x1e2c`（分派时 `r12/r10/r8` 赋值）、`0x1c24/0x1c84/0x1cc8/0x1d20/0x1d28/0x1c3c`（r12/r10 上游、`bne.2→0x2e78`）
- `port/rdpa-core/rdd/rdd_runner_defs_auto.h:1116`（`IMAGE_4_RX_MIRRORING_CONFIGURATION_ADDRESS 0x1bf2`）、`:1128-1136`（`0x1bf9 CPU_REDIRECT_MODE`）
- `port/rdpa-core/rdd/rdd_data_structures_auto.c:4226-4237`（`0x1bf2` 全核同址表）
- `port/rdpa-core/rdd/rdd_data_structures_auto.h:10044-10280`（flow context 字段宏及其 offset）、`:5857-5916`（packet buffer）
- `vendor/crysister/bcm685xx-packages/bcm6856-rnr-offload/runner/rnr-asm.py:450-462`（`ins/ext` 解码定义）、`:250`（`r0` 恒 0）

## 16. p215 实现与假设状态更新（2027-01-01）

结果/矩阵/构建详见 [M8-hwaccel-p215-results.md](M8-hwaccel-p215-results.md) 与
[p215-build.txt](../../port/owrt-test/p215-build.txt)。本轮**未改变 E5 逻辑**，只把 §14/§15 假设
变成可按变体隔离的开关并加只读/受控写入诊断：

| 假设 | p215 对应变体/开关 | 状态（写文档时） |
|---|---|---|
| **H-B** `l2_size=0` 使 `0x2638` 循环异常 | `p215B1`: p214A + `e5_l2_hdr_size=74`（raw l2_size=60；校验上限 30→74） | **待板测**：出帧/计数增 → 成立；仍 0 → 弱化 |
| **H-C** `CPU_REDIRECT_MODE(0x1bf9)=0` 走错分支 | `p215C1/C2`: p214A + `e5_redirect_mode=1/2`；helper 在 cores 4/5/6 写 0x1bf9，日志 before/after 0x1bf8..0x1bfa；debugfs `/sys/kernel/debug/xrdp_m3/redirect_mode`（echo 0 回滚） | **待板测**：先核对写入日志，再看分支/出口变化 |
| **H-E** F/F2 走 `0x12c4` SPDSVC 路径 | `p215F`: p214F + rnr_dmem 固定窗口新增 `0x23a0..0x23b7`（3 min 二次增长轮询） | **待板测**：次级计数/表项变化即支持 |
| **H-F** `flow[58]/[59]`/egress 索引与 vport 不匹配 | `p215HF`: p214A + `e5_tx_flow=1`（实际 idx 按公式 =0x101，基线有效 qptr0）；`p215Q`: p214A + `e5_tc=1 e5_ssid=1`；`addfwd` 日志实打 `flow58/flow59/tx_flow_idx/ssid` | **待板测**：按实际 idx 与出口判定 |
| **H-A** flow 版 `cmd=8` 缺不可见 BBH 字段 | 未改；若 B1/C1/C2/HF/Q/F 均无出口则优先级升为最高 | **仍未排除** |

注意：p215 的 `e5_redirect_mode` 写入的是**运行中固件 DMEM**，只用于诊断，默认 -1 不写；
C1/C2 测试后应 `echo 0 > .../redirect_mode` 或重启，避免状态残留。

## 17. p215 全败后的尾段（0x2638–0x2658）与分派闸门深挖（2027-01-01）

> 本轮只读分析（`/tmp/fw4.new.dis`、`/tmp/fw4.bin`、`port/rdpa-core`、factory 头文件），**只在本文件追加**。
> p215 结果：B1/C1/C2/F/HF/Q 全部冷启 hit=30/bytes=1920、0 出口帧、bbh_cnt 无 +30、无 trap（r56=0）、无 Oops
> → H-B/H-C/H-E/H-F/尾字段（flow[58]/[59]/queue 等）全部被证伪；剩余嫌疑缩到 0x266c–0x2684 分派闸门与 0x2638–0x2658 公共尾。

### 17.1 纠正 §14/§15 的“L2 模板”识别：0x2e8c–0x2eec 是 TCAM/GPE cmd 构造

`rdd_runner_4_labels.h` 标签（`/tmp/fw4.new.dis` 对应地址）：

| 标签 | 地址 | 说明 |
|---|---|---|
| `tcam_cmd_packet` | 0x2D94 | TCAM cmd 组包（`r30=0x12` 等） |
| `tcam_cmd_l3_hdr` / `l4_hdr` | 0x2DA8 / 0x2DB8 | TCAM cmd 字段 |
| `tcam_cmd_ingress_port` | 0x2E10 | 入口端口字段 |
| `tcam_cmd_dst_ip` | 0x2E50 | 目的 IP 字段 |
| `gpe_cmd_replace_16` | 0x2F08 | GPE cmd 替换模板 |
| `gpe_vlan_action_cmd_drop` | 0x2F98 | GPE VLAN drop cmd |

0x2e8c–0x2eec 的 `cmd=8`（0x2eec）属于 **TCAM/GPE cmd 下发**，其 `movi.hi r28=0x2e`、`ins r17,r21,10,0,6`、
`ext r29,r18,14,1,0`、`adds r29,0x480000`、`mov r27=0x2D94` 描述的都是 TCAM cmd 缓冲，**不是数据面 L2 转发模板**。
因此 §15.1/§15.2 里把 flow 尾与 0x2eec 对比得出“缺 bit27/bit26”的结论**作废**（保留 §15 作为过程记录）。

**p206 通过的 L2/ARL 转发不走 fw4**：
- p206 4 方向 LAN↔LAN 转发期间 `m3lan*/m3sfp0` 的 rx/ring 计数不增，ARL 命中项计数增长
  → 包由 switch/ARL 硬件直接在端口间 FWD，只经过 ARL 表（`docs/plans/M8-hwaccel-p206-results.md` / §10.6）。
- fw4 中与 bridge 相关的只有 `rule_based_resolution_invoke_bridge_ds`（0x1ED4，rule-based 解析的 WAN→LAN bridge handler，
  读 `results[7]` bit31 与 bridge/vport 表后走 0x1660 等，不经过 0x25xx/0x26xx 的 flow 链）；
  `action_default`（0x12B0）只有 3 条（`op=0x04; movi r18,4; op=0x50`），不是发送路径。
- **fw4 中不存在任何 `cmd=1,b14=1`（6856 式 BBH_TX 发送）**：所有 `cmd=8,b14=1,b13=0` 共 9 处的 `rB` 都= **0x12|(字段<<6)**
  = `BB_ID_DISPATCHER_REORDER(18)|sub_index<<6`（`rdd_data_structures_auto.h:8880-8940` BB_ID 表；`dest=bb_id|(sub<<6)` 由
  `rnr_natc_fastpath.S`/`rnr_host_bridge.S` 对照验证）。所以 **flow 命中后的最终出帧只能由 dispatcher/BBH（或 0x278c 的
  descriptor/dma 路径）完成**，fw4 只负责“处理完成”握手（见 17.2/17.3）。

### 17.2 尾段 msg0/msg1/msg2 的逐位来源（`/tmp/fw4.new.dis` 0x17e4–0x1800、0x1d94–0x1e2c、0x262c–0x2668）

**先定 PD 与寄存器**：packet buffer 基址 `r16`；`RDD_PACKET_BUFFER_DTS`（`rdd_data_structures_auto.h:5857-5916`）：
pd 位于 +320..335 = `RDD_PROCESSING_RX_DESCRIPTOR_DTS`（`rdd_data_structures_auto.h:2230-2335`）：
- W0(+0)=pd_info，W1(+4)：serial_num[31:22]、bn_num[20:14]、packet_length[13:0]，
  W2(+8)：LAN bit2、ingress_port[9:2]、bn1_last[17:0]；W3(+12)：agg_pd/cpu_tx、sop[8:2]、bn0_first[17:0]。

**唤醒入口 0x17e4（`processing_wakeup_request`）**：
- `0x17e4 ld.d r12,[r16+328]` → `r12=W2, r13=W3`；`0x17e8 ld.d r10,[r16+320]` → `r10=W0, r11=W1`；
  `0x17ec addis r11,r11,4`（长度+4，已证伪/不再作为原因）；`0x17f4 ld.b r3,[0x1b6c]`；
  `0x17f8 andis r0,r12,0x80000000`；`0x17fc bne.1→0x235c`（W2 bit31=1 时走另一支）；
  `0x1800 st.h r19,[r16+336]`。
- **结论**：`r12`（msg0 基础值）是 **BBH/dispatcher 在收包时写入 PD 的 W2**，不是 fw4 初始化，也不是 flow context 来的。
  上游 `0x1d28 bset r12,26` 只在 `0x1d18` 附近的分支里出现（res_ctx bit8 相关，rare path）；flow 尾本身没有再写 bit26。
  `0x23e4/0x23e8` 是 `0x23e0 jmp 0x263c` 的 2 个延迟槽：`movi r14,0x12`、`ins r12,r1,1,0,31` → **W2 bit31=1（done）**。

**flow 分派段 0x1d94–0x1e2c**：
- `0x1d94 ld.h r8,[r16+442]; st.h r8,[r16+344]` → `res_ctx[8]=(byte58<<8)|byte59=(to_lan<<8)|tx_flow`（BE）。
- `0x1d9c results[0]` bit31 → 0x2674；`0x1da8 results[1]` bit31 → 0x2674；
  `0x1db4 results[7]` bset bit31 → `0x1dbc bset r8,31,+29`（0x1E30）；`0x1dc0 ld.w r30,[r16+360]` results[2]
  bit31=0 → 0x2674；=1 → 继续。
- `0x1dcc [408]=contexts[24]=queue → ins r10,r8,9,0,7`（**W0[15:7]=queue**，flow[24]）；
  `0x1dd4 [442] → ins r12,r8,8,0,18`（**W2[25:18]=tx_flow**，flow[59]）；
  `0x1ddc ld.h r25,[406]=actions_vector`；`0x1de0 ins r8,r0,22,0,9`（保留 r8[8:0]=idx）；
  `0x1de4 bset.1 r25,1,-426 ...`（actions |= 0x10000 强制位16）；
  `0x1de8..0x1df0`：`r17` bit23 → 跳过写 idx 直奔 0x2664；`0x1df4 st.h r8,[342]`（idx=(to_lan<<8)|tx_flow）；
  `0x1df8 movi.hi r25,1`（bit16）；`0x1dfc r19=0x1fc0`；`0x1e00 ffs r8,r25`；`0x1e04 ins r19,r8,5,0,1`；
  `0x1e10 ld.h r8,[r19]`（=action handler 地址全表：0x0c00 TRAP / 0x0b80 TTL / 0x12b0 default / 0x2450 header_update 等）；
  `0x1e18 op=0xa0(U)`；`0x1e20 op=0x04(U)`；`0x1e28 ld.h r8,[r19]`；`0x1e2c jmp.0 0x266c`。

**尾段 0x262c–0x2668（本段逐条）**：
```
0x262c ld.b  r15,[0x1bf9]          ; CPU_REDIRECT_MODE
0x2630 ext   r8,r11,10,22,0        ; r8 = W1[31:22] = serial_num (reorder id, 10b)
0x2634 cbnz  r15,+0x2744           ; redirect_mode!=0 → 0x2744（CPU redirect 路径）
0x2638 subis r11,r11,4             ; W1.len -= 4
0x263c movi  r14,0x12              ; dest = BB_ID_DISPATCHER_REORDER
0x2640 ins   r14,r9,8,0,6          ; r14[13:6] = r9[7:0]   ← r9 = thread/queue 号
0x2644 bb_msg r0,r14,r0,cmd=9      ; disp credit (b14=0,b13=0)
0x2648 ins   r14,r8,10,0,6         ; r14[15:6] = serial_num[9:0]
0x264c ctx_sleep 0x17e4,7          ; 睡到下一次 RX 唤醒（resume 0x17e4）
0x2650 bb_msg r12,r14,r10,cmd=8    ; b14=1,b13=0：r12=W2(done) r14=dest 0x12|serial<<6 r10=W0
0x2658 jmp   0x23ac                ; 回 0x23ac（SBPM free/FPM 循环，占位）
0x2664 jmp   0x278c                ; results[2][15:8]==1 / r17 bit23 出口
0x2668 movi  r20,0x2a              ; 状态码 0x2a
```
- **r9**：fw4 内无写 r9 的指令（grep 仅 14 处读用），是 HW/内核在 task 上下文里预置的 **thread 号**（`rnr_worker.S` 里 task 切换设置），
  仅用于 cmd=9 credit（0x2640），与出帧无关（U：确切来源待看 `runner/` worker 汇编）。
- **r10**（msg2）= `pd W0` 原值 + `[15:7]=flow[24] queue`。**flow 尾完全不设 bit27**；对照其它 cmd=8 站点：
  - 0x03a0 `oris r10,r10,0x08000000`（bit27=1）+ 0x03a8 queue=0x10c → 0x03e4；
  - 0x0838：`r10 = ld.d [r16+320]`（原 W0，**无 bit27**）、`r12=W2|bit31`、`r8=0x12|r14[9:0]<<6`；
  - 0x0720 / 0x07ec 同样传原 r10，无 bit27。
  → **bit27 不是必需**；0x0838 与 flow 尾结构同形（r12=W2 done, dest 0x12|sub, r10=W0）。
- **唯一语义差异**：0x0838 的 dest sub-index 来自 `[r16+208]`（其它上下文），flow 尾用 W1[31:22] serial（合理，reorder）；
  flow 尾多写了 `W0[15:7]=queue`（值=0 默认），而 0x0838 不写 queue。p215Q 的 tc/ssid 未必写到 flow[24]（见 17.4）。

### 17.3 0x266c–0x2684 闸门与 0x278c/0x2380 两条后续

```
0x266c bset.1 r25,3,+182   ; actions bit3 (SPDSVC) → 0x2944
0x2670 movi.lo r20,0x2674
0x2674 ext   r8,r30,8,8,0  ; r8 = results[2][15:8]
0x2678 cmpi  r8,1
0x267c beq.1 0x278c        ; ==1 → 0x278c（提交/发送路径）
0x2680 ext   r20,r30,8,0,0 ; r20 = results[2][7:0]
0x2684 jmp.1 0x2380        ; 否则 → 0x2380（bounce/drop 路径）
```
- `r30 = results[2]`（0x1dc0 载入，之后至 0x2674 无写 r30 的已证指令；`op=0xa0` 等未定义 op 是否动 r30 属 U）。
- **NATC hit 只写 results[2] bit31（0x80000000，0x2a28/0x2a2c）**；其它全 fw4 无 `st.w *,[r16+360]`。
  `0x29a4/0x29a8` 在 `[0x23b0]==0` 时写 `results[2][15:8]=2`（经 `ins r30,r8(=2),8,0,8`，在寄存器 r30 上，不回写内存）。
  → **`results[2][15:8]==1` 的来源在 fw4 内不可见（U）**；p214-A 的 r30=0x80000000 → bits[15:8]=0 → **0x2680→0x2380**。
- **0x2380 段（bounce/drop）**：`ld.w r14,[r16+328]`(W2) → `ext r8,r14,9,18,0`（W2 tx_flow）→ `shli r15,r8,1`；
  `bclr.2 r14,26,+5`（W2 bit26=0 跳过）；`ld.h.alt r8,[r9+r15]`（按 tx_flow 查表，r9 基线 U）；
  `jmp 0x23a8` → `ext r8,r11,10,22,0`（serial）→ `0x23ac ld.b r17,[r16+336]` (res_ctx[0]) →
  `0x23b4 bclr.2 r17,7,+8`（bit7=0 跳过 free）→ 若 bit7=1：`0x23b8 ins r17,r0,...`、`0x23bc r14=0x30`(SBPM)、
  `0x23c0 r18=0`、`0x23c4 ext r15,r11,7,14,0`(bn_num)、`0x23c8 subs r19,r15,r1`、`0x23cc bb_msg r0,r14,r0,b13=1,cmd=7`（缓冲释放）→
  `0x23d4 call 0x140`（= `bset r13,30,+6; ext r15,r13,16,0,0; movi r14,0; ret.yield`，2 ds：`movi r14,0x17; bb_msg ... cmd=3` 到 FPM 0x17）→
  `0x23e0 jmp 0x263c`（2 ds 设 r12 bit31=1）→ **回到公共尾 0x263c**。
- **0x278c 段（提交路径）**：`cmpi r20,0x23` → 0x28ec（TTL 递减：`dma_wr.imm 0x154+r16,len=4` 后 `jmp.0 0x2794`）→
  `0x2794 ld.h r8,[r16+336]`；`bclr.2 r8,8,+8`（res_ctx[0] bit8=0 跳过 0x27a0–0x27b8；=1 时改写 W2[26:18] 并查表）；
  `0x27bc ext r8,r11,10,22,0`(serial)；`0x27c0 ins r10,r20,6,0,16`（**W0[21:16]=r20[5:0]**）；
  `0x27c4 ins r10,r0,1,0,22`；`0x27c8 cmpi r20,0x37`；`0x27cc beq 0x2928`（0x2928：`bset.1 r12,26,+3`→**W2 bit26=1**；
  `ins r11,r10,8,7,24`；`ins r11,[337],2,6,22`；jmp 0x27d0）；否则 `0x27d0 jmp 0x2638`（2 ds：`movi r14,0x10c`、`ins r10,r14,9,0,7`
  → **queue 强制 0x10c**）。
  **因此：无论走 0x27d0 还是 0x2928→0x27d0，进入公共尾时 W0[15:7]=0x10c；且 0x27c0 将 W0[21:16] 置为 results[2][5:0]。**
  0x278c–0x28b8 内还有 `dma_wr`（0x28d8/0x2918）写 packet buffer 内偏移（0x19a+r16 / 0x154+r16），不是外部 ring。
- **对我们包（60B，短帧）的路径**：0x2614 `ld.h r14,[r16+344]` (=r8=(to_lan<<8)|tx_flow)，`0x261c bset r14,15,+114`
  当 bit15=1（= flow[58] bit7 = **egress_cpu_vport**，BE 16b 字）时跳 0x27e4（另一支，构造 CPU/描述符字段路径）；
  否则 `0x2620 cmpi r19,0x40; 0x2624 bmi 0x27dc`（若 r19<0x40 → 0x27d4 设 queue=0x10c → `0x27dc jmp.1 0x2628` → 继续 0x2628）；
  所以 **短帧分支不退出，只设 queue=0x10c 并回到 0x2628**，之后是 `0x262c..` 公共尾。p214-A 的 r19 计算（0x25cc r23-0x12、0x25d0、
  0x25d4 r15-r19、0x260c subs r14,r20,r19、0x2610 subs r19,r14,r8；r20=[r16+304]=0x28/0x14（0x0a14/0x0a20）、r8=[r16+304]）
  可能 <0x40：即使如此也只会走 queue=0x10c，不影响是否发包（U：r19 精确值可加 debugfs 读）。
- **0x2608 `ins r16,r0,8,0,0`** 把 r16 低 8 位清 0：只有 r16 非 256 对齐才会破坏基址；fw4 全程用 `[r16+0..511]`，
  说明 packet buffer 基址应 256 对齐（若 64B 对齐会出错，但那样所有路径都不可能工作）→ 视为对齐保证，不是原因（U 可核对 buffer 分配对齐）。

### 17.4 结论与下一轮单变量实验（p216，仅 host 可调，不重编 ko）

**结论（按可能性）**
1. **最可能 U-A（架构性）**：flow-hit 命中后 `results[2]=0x80000000` 使 0x2674 闸门必然走 0x2380（bounce/释放→公共尾 cmd=8 到
   0x12 r|serial），始终不会进入 0x278c（提交路径，queue=0x10c、W0[21:16]=results[2][5:0]、W2 bit26 可选）。
   也就是说 **`results[2][15:8]==1` 才是“正常处理完成”标志，而 NATC hit 路径只置 bit31**；这暗示 flow 命中时还应有第二个动作/引擎
   给 results[2] 写 [15:8]=1（或在 `0x23b0`/`0x23b4`/op=0xeb 那两条未定义指令里发生）。这与“所有能出帧的路径（L2 ARL）都不经 fw4”
   吻合：**当前 ko 的 flow-hit 数据面在 fw4 中可能从未被设计成直接出帧的路径**（或者依赖 op=0xeb/0x04 的隐藏语义）。
2. **次要 U-B**：公共尾 cmd=8 的 `W0[15:7]=queue(0)`（flow[24]）与 0x278c 路径强制的 0x10c 不一致，若 dispatcher 以 W0 选 VIQ/队列，
   queue=0 可能被静默丢弃；但 p215Q 未直接改 queue（tc/ssid 与 queue 不同字段）。
3. **次要 U-C**：`[0x1bf9]`=0 时 0x2634 不跳 0x2744，直接走公共尾 → 若 0x2744 才是“允许向 CPU/外部出口”的路径，则默认 0
   只走 reorder 握手（p215C1/C2 已设 1/2，仍 0 出口，说明 0x2744 也不是发送路径，或写入未生效——p215 日志已含 before/after，可复核）。
4. **stock 为什么不受影响**：stock 4.1.45 与本仓 `rdd_ip_class.c`、fw4 二进制（md5 `66f8c286…`）完全一致，stock 不同只可能在
   运行期配置：`full_flow_cache_mode`（`RDD_SYSTEM_CONFIGURATION` byte4 bit7，M8 未设；`ip_class_post_init` 在 `#if !defined(XRDP)`
   里）、`ip_class_method/forw_mode`、`cpu_redirect_mode`、`rx_mirroring_cfg`、以及 **flow 表的 queue/tc 字段**（stock 由
   `rdd_ip_class.c` 从 tc 填 queue）。若 stock 的 flow 命中同样只得到 results[2]=0x80000000，则 stock 也走 0x2380；
   那么 stock 的出帧要么靠 queue/tc 字段，要么靠 dispatcher 对 reorder 包的后续处理。**U：需在 stock 3600 实测 flow 命中时的
   results[2] / W0 / queue**（无板不可得，列为唯一确定途径）。

**p216 实验（每项只改 1 变量，冷启，等 ≥360s）**
- **P216-1 queue**：新增/使用 `e5_queue=<val>`（写 flow[24] byte；同时可试 `e5_tc` 实际是否写 byte24），试 `0x10c`、`1`、`2`。
  判据：出现出口帧 / bbh_cnt(?) 增 / results[2] 仍 0x80000000（用 debugfs 读 packet buffer 前 512B）。
- **P216-2 W0[21:16]=results[2][5:0]**：无法 host 写 results[2]；改为观察：加 debugfs `e5_dump_pb <idx>` 打印 352..511
  （results[0..7] 与 contexts）与 320..335（W0..W3），确认命中后 fw4 真正写出的值（含 r30 与 W2 的 bit26/bit31 实际落盘与否）。
- **P216-3 通道验证**：构造一个**已知会走公共尾 0x263c 的非 flow 路径**（如 CPU_REDIRECT_MODE=1/2 已试失败 → 试 `ip_class_method`/
  回退到 rule-based 或设 `forw_mode` 的默认表命中 action handler 到 0x278c 的包），看该 pamet 是否能出帧；用于验证“公共尾本身是否工作”。
  若无任何路径能经 0x263c 出帧，则 U-A 成立（fw4 只做 reorder 握手，出帧在别的核/固件）。
- **P216-4 stock 对照**（需板）：在 stock 4.1.45 上抓 flow 命中包的 results[2]/W0/W1/W2（stock 有 debugfs/proc 读包？否则用
  `rdp_drv` 计数+dma 抓取），比对 results[2][15:8]、queue、W2 bit26/bit31。这是区分“配置差异”与“fw4 版本/硬件路径”的关键。
  若 stock 的 results[2][15:8]=1 → 定位到写入点即解惑；若 stock 也 0x80000000 且能出帧 → 公共尾 cmd=8 本身即出口，
  则问题在 queue/thread/VIQ 映射（回到 P216-1）。
- **P216-5 未定义 op 语义**：`op=0xeb`（0x2a44/0x2a54，rA=0,rB=0xa8/0xac）与 `op=0x04`(0x2a24 rA=r8,rB=r0)、`op=0xa0`(0x1e18)、
  `op=0x50`(0x2660) 可能分别是“写寄存器/等同步/提交”；先从 6856 clean-room/其它 fw 锚点反推（如 `rnr_natc_fastpath.S` 或
  `bcm6856` ISA 文档），静态侧最大未知即此。若确认 op=0x04 是 “raise flag to BBH”，则 U-A 成立且需要在 hit 后追加动作（host 不可）。

**回滚**：所有实验只改 host 写入的 flow 字段/debugfs 临时文件，回滚=重启或写回默认值；不重编 ko。

### 17.5 未证实（U，§17）
- `results[2][15:8]==1` 的写入者/语义（fw4 内不可见；`[0x23b0]==0` 时写 2 的语义）。
- `op=0x04/0x50/0xa0/0xeb/0x12/0x13` 的语义（UNVERIFIED）。
- `r9`（thread 号）来源与 `[r16+336]`(res_ctx) 各 bit 语义；`r17` bit23 的语义。
- 0x2380 段 `[r9+r15]` 查表（按 tx_flow）的 r9 基址与表内容。
- dispatcher/BBH 如何由 cmd=8 reorder 消息最终选择出口与 queue 语义。
- packet buffer 基址 r16 的对齐（≥256B？）。

### 17.6 证据索引（§17 新增）
- `/tmp/fw4.new.dis`：`0x17e4–0x1800`（唤醒/PD 载入）、`0x1d94–0x1e2c`（分派）、`0x1e30–`（0x1ED4 bridge_ds）、
  `0x2380–0x23ec`、`0x262c–0x2684`、`0x2744–0x27e4`、`0x278c–0x2944`、`0x2944–0x29b4`、`0x29c0–0x2a64`、`0x2e8c–0x2eec`
- `port/rdpa-core/rdd/rdd_runner_4_labels.h`（标签 0x1ED4/0x23A8/0x2450/0x259C/0x262C/0x2D94/0x2E10/0x2E50/0x2F08/0x2F98）
- `port/rdpa-core/rdd/rdd_data_structures_auto.h:8880-8940`（BB_ID 表）、`:5857-5916`（packet buffer）、`:2230-2335`（RX pd）、
  `:1116/1128-1136`（0x1bf2/0x1bf9）、`:10004-10280`（flow context 字段宏）
- `port/rdpa-core/rdd/rdd_data_structures_auto.c:4226-4237`（0x1bf2）、`:4330-4349`（0x1bf9）
- `port/xrdp/gen-src/rdp_subsystem/rdp_drv_dis_reor.h:62-96`、`rdp_drv_dis_reor.c:149-175`、`data_path_init.c:1308-1343`
- `port/rdpa-core/rdd/rdd_ip_class.c`（compose 132-251 / 364）、`rdd_ip_class_ex.c:377-425,594-620`
- `vendor/crysister/bcm685xx-packages/bcm6856-rnr-offload/runner/rnr_natc_fastpath.S`、`rnr_host_bridge.S`（BB 语义对照）
- 闭合站点的 fw4 反汇编：0x0398–0x03e8、0x04a0–0x04c0、0x0504–0x0524、0x06f0–0x0738、0x07d0–0x083c

## 18. 定向问答：`bclr` 语义、`r21` 指向、hit/miss 分支与 gate 条件（2027-01-01）

> 证据：`/tmp/fw4.new.dis`（同 `/tmp/fw4.dis`）、`port/rdpa-core/rdd/rdd_data_structures_auto.h`、
> `vendor/crysister/bcm685xx-packages/bcm6856-rnr-offload/runner/rnr_natc_fastpath.S`（6856 同指令集 clean-room 参考）、
> `port/owrt-test/logs/p213-dmem.txt`。只追加本节。

### 18.1 `bclr rA,bit,+off` / `bset rA,bit,+off` 语义（= bit 测试分支，**不修改 rA**）

**结论**：`bclr rA,bit,off`：若 rA 的该位为 **0** 则分支；`bset rA,bit,off`：若该位为 **1** 则分支。
目标字节地址 = 本指令地址 + off*4（实测：0x2a20+17*4=0x2a64；0x2a8c-26*4=0x2a24）。
0x0A 编码中 `inv`（bit21）区分 bset/bclr；`rnr-asm.py` 对这个分支助记符与 6856 源码用法一致。

**证明（fw4 内自洽的一对）**：
- `0x2a18 ld.w r20,[r21]` → `0x2a20 bclr r20,30,+17` → **0x2a64**；若未分支直落 **0x2a24**。
- `0x2a64..0x2a8c` 是“第二次查找”：把 `[r14+4]` 改成 `0x8028`（0x2a70–0x2a74）、再 `0x2a78 natc_lkp.sync`、再 `0x2a84 ld.w r20,[r21]`、
  `0x2a8c bset r20,30,-26` → **0x2a24**；若未分支直落 **0x2a90**（cache-fill/miss 初始化）。
- 两次判断是对同一结果字 bit30 的互斥处理：第一次“bit30 为零 → 去 0x2a64（再查/补表）”，第二次“bit30 为一 → 回 0x2a24（命中收尾）”。
  不可能反过来（否则 0x2a8c 的 bset 会把 0x2a90 变成“命中收尾”，逻辑颠倒）。

**6856 同指令集对照（独立证据，`rnr_natc_fastpath.S`）**：
- IPv4：`:681 natc_lkp.sync r14,r13; :686 ld.w r8,[FP_NATC_OUT+0]; :688 bset.0 r8,30,fp_v4_hit_ok; :689 jmp.0 fp_miss_slow`。
- IPv6：`:1107 ld.w r8,[FP_NATC_OUT+0]; :1109 bclr.0 r8,30,fp_v6_miss_slow`（bit30=0 → miss）。
→ `bset` 在 bit=1 时跳“hit_ok”，`bclr` 在 bit=0 时跳“miss_slow”。与上述一致。

### 18.2 `r21` 指向哪里；bit30 由谁置位

**r21 = packet buffer + 0x180 = 384 = `contexts_list[0]`**（`RDD_PACKET_BUFFER_DTS:5857-5916`）。
- 依据：`0x29cc ld.h r20,[r19+2]`；`r19` 在 0x29b4 入口时 = **0x1be8 = `NAT_CACHE_CFG_ENTRY`**（0x18b4 延迟槽 `movi r19,0x1be8`）。
  p213 的 dmem 实测该 8 字节为 `01 68 01 80 00 b8 04 00`：
  - `+0 = 0x0168 (360)` → `r15`（0x29b8 `ld.h r15,[r19+0]`）→ 后文 `st.w r8,[r16+r15]` 写的就是 **`results[2]`**（`RDD_PACKET_BUFFER` 384−32=352 起为 classification_results，+8=360）；
  - `+2 = 0x0180 (384)` → **r21**（0x29cc 载入；0x29dc `adds r21,r20,r16`）；
  - `+4 = 0x00b8 (184)` → r14 = 请求/键区（`0x29c4`；随后 0x29d8–0x2a08 写 20B 查询描述符 + 16B key）；
  - `+6 = 0x0004`（本路径未用）。
- `0x2a0c natc_lkp.sync r14, r21`：r14=查找请求（key 在 packet+184），r21=结果/上下文输出地址（packet+384）。
  引擎把查到的 64B 结果写到 **r21**，即 `contexts_list[0..63]`，其中字0 = `RDD_FLOW_CACHE_CONTEXT_ENTRY_DTS.natc_control`
  （`rdd_data_structures_auto.h:9834-9839`），位域按 `RDD_NATC_CONTROL_ENTRY_DTS`（`:13117-13141`）：**bit31 done、bit30 natc_hit、bit29 cache_hit**、has_iter、hash_val。
  这也与后续 fw4 的读取偏移完全吻合：`[406]=r21+22`=actions、`[408]=+24`=queue、`[442]=+58`=to_lan/tx_flow。
- **bit30 由查找引擎（硬件）写入**，不是 host 写表项能控制的值：6856 源码 `FP_NATC_OUT` 注释即 `4 B ctrl + 24 B res`，且 `natc_lkp.sync` 后立即
  `ld.w r8,[FP_NATC_OUT+0]; bset r8,30`；`RDD_NATC_CONTROL_ENTRY` 字段名 `natc_hit`。
  host 侧的 64B 行 = `natc_result_entry_t{natc_control(4B 包装, 实测=命中计数 30=0x1e000000 大端); flow_cache_context}`；
  包装字与输出区 `[r21]` 不是同一个字（输出区是 flow context 的 word0），**因此 host 改表项 word0（包装）不影响 `[r21]` bit30**。

### 18.3 按代码推演：p216 的命中包走了哪支；gate 何时能过

1) **走了 0x2a24 直落分支**（不是 0x2a64）：p209–p216 各轮 `hit=30/bytes=1920`（命中计数/64B 字节），说明表项在
   `natc_lkp.sync` 中确实**命中** → 输出 `[r21]` 的 `natc_control` bit30=1 → `0x2a20 bclr` **不跳** → 0x2a24。
   若 bit30=0（未命中），应走 0x2a64；但那样 `hit` 不会增长。因此“未命中”与“hit=30”不能同时成立。
2) 0x2a24 → `0x2a28 movi.hi.z r8,0x8000` → `0x2a2c st.w r8,[r16+r15]` → **`results[2]=0x80000000`**
   → 0x2a30–0x2a54（`[r16+161]`+0xa8/0xac 的两次 `op=0xeb`，未定义指令）→ `0x2a60 jmp.0 0x29c0`。
   - **U-18a**：`jmp.0 0x29c0` 回跳时 r19 已在 0x29d0 被改（1-bit ext 后 `shli 27`，值为 0 或 0x08000000），
     回 0x29c0 后 `ld.h r14,[r19+4]` 不再是 0x1be8 模板 —— 除非 `op=0xeb` 是控制流/恢复指令，否则这是不可持续循环。
     这条回边与 `op=0xeb` 的真实语义是本节最大未知；也提示 “hit=30” 可能是**单包循环触发多次查表**（若实验只发 1 个包）。
     需从 p209–p216 日志确认发包数：若 1 包 → hit 计数由循环产生，0x2a24 分支真的执行且回跳；若 30 包 → 每包 1 次查表。
3) 反正最终回到主分派（0x1dc0）：`results[2]=0x80000000` 有 bit31=1 → 走 flow 分派 0x1dcc–0x1e2c → `jmp.0 0x266c`；
   `0x2674 ext r8,r30,8,8,0` 取 `[15:8]`=0 → `cmpi 1` 不等 → `0x2680 ext r20,r30,8,0,0`（=0）→ `0x2684 jmp.1 0x2380` → 0x2380 段 → 公共尾 0x263c（cmd=9 + ctx_sleep + cmd=8 reorder）。
   **观察结果“r56=0（未 trap）、无出口帧”与此路径完全一致**。
4) **gate（0x267c 跳 0x278c）通过的条件 = `results[2][15:8]==1`**；fw4 内写这个值的只有 **miss/cache-fill 路径**：
   - `0x2b10 movi r8,0x0129` → `0x2b14 st.w r8,[r16+r15]` → results[2]=0x0129（[15:8]=1）；
   - `0x2b74 movi r14,0x010c` → `0x2b7c st.w r14,[r16+r15]` → results[2]=0x010c（[15:8]=1）。
   （另有 `0x2c60/0x2c64` 写 `0x80000000` 到 `[r16+r18]`，r18=1 处为 gate 外的分支，U。）
5) 因此：**“flow 命中 → gate 过”从代码上不成立**（命中写 0x80000000，[15:8]=0，必走 0x2380；gate 过的 0x278c 是 miss/rule-based 路径的出口）。
   - host 不能直接构造“让 0x2a64 成立（bit30=0）”的命中条目：bit30 是查找引擎输出位；即使 host 预写表项 flow context word0
     的 bit30，命中时也由引擎覆盖；反之把表项 word0 的 bit30 写成 1 也不会让 0x2a64 成立（只会仍是 0x2a24）。
   - 想要 **0x2a64 分支成立（→ miss 路径 → 0x0129/0x010c → gate 过）**，等价于让这次查表 **未命中**：删除该 NATC 行、或改 key 字段使
     其不匹配、或把该行标记失效（如驱动 `entry_delete`/换 key）。这是 p217 可以做的“**负对照/正路径验证**”实验，但代价是不再使用 flow 结果。

### 18.4 `[0x23b8]` 是什么（DMEM 全局）

- fw4 中 `0x23b8` **只读一次**（`0x2a64 ld.w r18,[0x23b8]`），全 fw4 无写点；`0x23b0` 仅在 0x2998/0x29ac 读写、`0x23b4` 在 0x299c 写。
  host 侧（`port/`、`port/xrdp`）无任何引用；不是 `RDD_*` 自动生成表项（头文件无 23b8 地址）。
  → 它是固件 DMEM 的一个 32 位全局量（**推测为“二次查找/多级查找开关或阈值”**，U），启动时由固件镜像/其他固件（fw0 等）初始化或保持 0。
- 作用：仅在第一查未命中（0x2a64）时读取：
  - `r18==0` → `0x2a6c cbz.2 r18,+0x2a90` → 直接 0x2a90（cache-fill 初始化）→ 后续 0x2a90..0x2b0c → 0x2b10/0x2b14 写 0x0129；
  - `r18!=0` → 0x2a70 设 `[r14+4]=0x8028` → 0x2a78 第二次 `natc_lkp.sync` → 0x2a8c `bset r20,30,→0x2a24`（二查命中回到 0x2a24，仍写 0x80000000！）；二查未命中落 0x2a90。
  → 无论 0x23b8 为 0 或非 0，**未命中后最终都到 0x2a90 → 0x2b10（0x0129）**；但若非 0 且二查命中，会走 0x2a24（0x80000000）。
  M8 中该值未知（U，可用 `rnr_dmem` 读 0x23b8；按 p213 已读 0x1bf8:3 等窗口的惯例加一字节窗口即可）。
- host 可通过 `rnr_dmem` 类调试写 0x23b8=0/非0 做对照，但只影响 miss 分支。

### 18.5 结论与 p217 实验建议

**结论**：
- `bclr`=bit0 分支、`bset`=bit1 分支（相互印证 + 6856 对照）；
- `[r21]`=packet+0x180=contexts_list[0]，`[r21]` word0 的 bit30=natc_hit 由查找引擎置位；
- p209–p216 命中包走 **0x2a24**，写 `results[2]=0x80000000`，gate `[15:8]==1` 不满足 → 0x2380 → 公共尾 cmd=8；
  能写 `[15:8]=1` 的 0x0129/0x010c 只在**未命中/rule-based**路径出现；
- 因此“flow 命中必须经 gate 到 0x278c”的假设不成立：**命中路径本来就该走 0x2380**（若 0x2380 的 cmd=8 是正常 TX 完成握手，则问题在 cmd=8 的消费侧：
  dispatcher/BBH 的 VIQ 目标、queue/W0、或 `W2[25:18]` tx_flow；若 0x2380 只是释放路径，则 flow cache 命中在 fw4 内没有发送出口 → 需固件/路径修改）。
- 唯一未决：`op=0xeb` 语义与 0x2a60 回跳是否真在命中后执行（U-18a），以及 `hit=30` 是 30 包还是 1 包触发 30 次循环。

**p217 建议（最小改动、可回滚；都是 host 侧）**：
1. **P217-1 未命中正路径（关键对照）**：删除/失效当前 E5 NATC 条目（或提交一个 key 不匹配的新条目）让 lookup miss；发 1 个包。
   判据：若 results[2] 变 0x0129/0x010c（用调试读 packet buffer 或看行为）、gate 过、出现出口帧 → 证明 0x278c 发送链通；
   若仍无出口 → 问题在 0x278c/公共尾/dispatcher，与 flow-hit 无关。
   同时观察 `hit` 计数是否变化（应不再增长）。
2. **P217-2 读 `[0x23b8]` 与 `hit` 语义**：用 `rnr_dmem` 读 0x23a0..0x23bf（p215F 已有窗口扩展到 0x23b7，再加 0x23b8..0x23bf 即可）；并从 p209/p214 日志确认发包数，
   判断 30 次是 30 包还是 1 包循环（若是 1 包循环 → 命中后确实回跳 0x29c0，说明 0x2a24 路径后回到循环且结果 0x80000000 会被再次处理，`op=0xeb` 语义必须解出）。
3. **P217-3 命中路径“补 gate”尝试（验证 0x278c 是否才是流量出口）**：host 无法写 packet buffer 内的 results[2]（由 BBH/SBPM 缓冲承载）。
   可行的间接试验：在 flow context 的 `natc_control`（host 可写字）写 0x40000000 等，看硬件是否原样保留；若硬件保留 host 位且不覆盖，
   则在 compose 里写 `natc_control` 让 [r21] 带 bit31+[15:8]=1（例如 0x80000100）→ 0x1dc0 仍取比特31=1 进 flow 分派，但 0x2674 的 [15:8]=1
   → 走 0x278c 提交路径。**（仅当引擎不覆盖该字；需板测一次确认，若被覆盖则无效。）**
4. **P217-4 查 dispatcher/BBH 目标**：核对 `data_path_init.c` 中 `dispatcher_reorder_viq_init` / `dsptchr_ingress_queue.bbh_target_address`
   与 `rdd_data_structures_auto.h:8880-8940` BB_ID 表：viq 0..17 全指 BBH_RX；确认 `dest=0x12|serial<<6` 的 reorder 通道是否映射到有效 TX/BBH 目标。
   若公共尾的 cmd=8 需要额外配置（VIQ/queue 映射）才能出帧，这条能直接定位。
5. **P217-5 若 P217-1 出帧而 flow-hit 不出**：结论=flow-hit 的 fw 处理路径设计上不经 0x278c；两条路：a) 改 fw patch（让 hit 分支写 0x0138/0x0138 类
   gate-pass 结果，需改固件镜像，重）或 b) 改用非 flow 的 rule-based/TCAM 命中路径（由 0x2b10 之后的 rule-based 解析转发），或用 L2 ARL 硬件桥接。

### 18.6 证据索引（§18 新增）
- `/tmp/fw4.new.dis`：0x2a0c–0x2a20（sync + bclr）、0x2a24–0x2a60（0x80000000 + op 0xeb + jmp 0x29c0）、0x2a64–0x2a8c（二查 + bset）、
  0x2a90–0x2b18（cache-fill、0x0129）、0x2b74–0x2b7c（0x010c）、0x29b4–0x29e0（NAT_CACHE_CFG 表读取）、0x29c0–0x2a08（key 构造）、0x1dc0–0x1e2c（分派）、0x2674–0x2684（gate）
- `port/rdpa-core/rdd/rdd_data_structures_auto.h:5834-5916`（packet buffer）、`:9834-10003`（flow context，含 natc_control 位于 offset 0）、`:13117-13146`（RDD_NATC_CONTROL_ENTRY：done31/natc_hit30/cache_hit29）
- `port/rdpa-core/rdd/rdd_tuple_lkp.c`（`rdd_nat_cache_init` 写 NAT_CACHE_CFG）；`port/owrt-test/logs/p213-dmem.txt`（0x1be8 模板 0168 0180 00b8 0400）
- `vendor/crysister/.../runner/rnr_natc_fastpath.S:49,106,680-690,1102-1109`（FP_NATC_IN/OUT 布局、bset/bclr bit30 分支）
- `vendor/crysister/.../runner/rnr-asm.py:440-462`（ins/ext 位宽语义）、`:87/312/1101`（jmp/jmp.0）
- `port/xrdp/gen-src/rdp_subsystem/data_path_init.c:1308-1343,1395-1435`（dispatcher_reorder_viq_init / viq 表）
- `port/xrdp/gen-src/rdp_subsystem/rdp_drv_dis_reor.h:62-96`、`rdp_drv_dis_reor.c:149-175`


## 19. p217 方向：`force_ic_ip_flow=1` → TCAM/rule-based 路径（静态逆向，对照 p214/p215 失败）

> 记号：**已验证**=直接来自本仓源码或 `/tmp/fw4.new.dis` 字节；**推断(U)**=未证实，需 p217 板测/读回。
> p214/p215 全部失败（hit=30 @~17s、0 出口、0 trap、无 Oops）说明：NATC 命中路径经 `0x2674` gate 判定 `results[2][15:8]!=1` 后进入 `0x2380→0x23a8→0x23ac→0x263c` 链，该链不产生 BBH_TX 出口。本节转向 fw4 的另一条入口：`FORCE_IC_IP_FLOW=1` 时 runtimer 跳过 `0x29b4` NATC 查表，走 `0x2cb8` 的 TCAM(IP_FLOW) 查表。

### 19.1 路径入口与表选择（已验证）
- `0x18a4 ld.b r8,[0x1b6d]`（`RDD_FORCE_IC_IP_FLOW`，`rdd_data_structures_auto.h:6566-6579` 为整字节，全核 `rdd_data_structures_auto.c:3978-3997` = `0x1b6d`）；`0x18ac cbnz r8,0x18bc`。
- `0x18a8 movi r23,0x1ae0`（默认 DS）；`0x18bc jmp 0x2cb8`，其 2 个延迟槽：`0x18c0 ins r23,r12,1,26,4`（`r23 = 0x1ae0 | ((r12>>26)&1)<<4` → DS 用 `0x1ae0`，US 用 `0x1af0`）、`0x18c4 movi.lo r24,0x18b0`。
- `0x1ae0/0x1af0` = `RDD_TCAM_IC_CFG_TABLE` 的 16 字节项：表基址 `0x1aa0`（`rdd_data_structures_auto.c:3912-3931`，`IMAGE_4_TCAM_IC_CFG_TABLE_ADDRESS=0x1aa0` `rdd_runner_defs_auto.h:1046`）；索引：0 `0x1aa0` FLOW_DS、1 `0x1ab0` FLOW_US、2 `0x1ac0` QOS_DS、3 `0x1ad0` QOS_US、**4 `0x1ae0` IP_FLOW_DS、5 `0x1af0` IP_FLOW_US**（`rdd_data_structures_auto.h:8618-8628`）。所以 `0x2cb8` 路径查的是 **`TCAM_IC_MODULE_IP_FLOW_DS/US`**（不是 `FLOW_US/DS`，后者对应 `RDPA_IC_TYPE_FLOW`；`rdpa_ingress_class_ex.c:86-110`）。
- 进入前 `0x1880/0x1884 st.w r0,[r16+356]/[r16+380]` 清零 `results[1]` 与 `results[7]`。

### 19.2 `0x2cb8–0x2e20` 循环逐句（已验证）
`r23` = cfg 项（IP_FLOW_DS/US）；`r16` = packet buffer；`r12` = PD W2（`0x17e4` 载入，bit26 = 方向位，推断 US/DS 位，U）。
```
2cb8 movi r28,0x2380        ; DMEM 0x2380：命令槽→字段表（内容 U）
2cbc ld.h r22,[r23+4]       ; cfg.cmd_table（TCAM 命令流偏移/指针）
2cc0 ld.h r14,[r23+6]       ; cfg.scratch_offset（包内 TCAM key 区偏移，64B 对齐）
2cc8 ld.w r27,[r22]         ; 首命令字
2ccc ext  r26,r27,5,15,0    ; 命令字段号 = word[19:15]
2cd0 adds r20,r14,r16       ; r20 = key 区（packet+scratch_offset）
2cd8 addis r19,r20,0x40     ; r19 = 结果区（key 区+64）
2cdc addis r22,r22,0x4      ; 下一条命令
2ce0 ld.h r15,[r28+r26*2]   ; 该字段 key 长度/掩码（U）
2ce8 ld.w r27,[r22]         ; 下一命令字
2cec ins  r21,r14,8,24,0    ; r21(本用 r16) 低位取 r14 高 8 位
2cf0 op=0x08 rA=r10 rB=r14  ; 未定义原语（U）
2cf4 ins  r29,r14,6,0,0     ; r29 = scratch 内 6 位偏移（64B 内）
2cf8 ext  r26,r27,5,15,0
2cfc ld.h r15,[r23+8]       ; cfg.key_size（drv_tcam_keysize_get；256-bit 模式默认 32）
2d04 tcam_lkp.sync r20,r19,r15 ; 查表：key@r20、结果@r19、key 长 r15
2d08 st.b r14,[r29]
2d10 ld.h r20,[r23+0]       ; cfg.res_offset（=380=results[7]）
2d14 ld.h r21,[r23+2]       ; cfg.context_offset（=496=flow[112]）
2d18 ld.w r22,[r23+12]      ; cfg.classification_result（invert_match 时 0x80000000，否则 0）
2d1c ld.w r23,[r19+16]      ; TCAM 结果 word4
2d20 ld.d r14,[r19]         ; TCAM 结果 context word0-1（16B rule context）
2d24 adds r21,r21,r16       ; r21 = packet+496
2d28 andis r0,r23,0x80000000
2d2c xors r22,r23,r22       ; results[7] = classification_result ^ hit_bits
2d30 st.d r14,[r21]         ; 写 flow[112..119]（tcam_ip_flow_result）
2d34 ld.d r14,[r19+8]
2d38 op=0x04 rA=r8 rB=r0    ; 此处 r8=1（自 0x18a4 载入后未改），语义 U
2d3c st.w r22,[r16+r20]     ; 写 results[7] 命中字（bit31=hit）
2d40 st.d r14,[r21+8]       ; 写 flow[120..127]
2d44 jmp  0x2cdc (2ds: 2d48 ld.b [r21], 2d4c st.b [r29])
```
- 随后 `0x2d4c–0x2e20` 为 1/2/4/8/16 字节长度变体（`ld.* [r21] → st.* [r29]` 紧邻 `jmp 0x2cdc`），`0x2d94 movi r30,0x12`、`0x2d9c jmp 0x2dc4` 等是命令流子程序（U）。
- **表/键布局**：`rdd_tcam_rule_add`（`rdd_tcam_ic.c:901-990`）把 `table_id` 写进 `key[key_size-1]`/`mask[key_size-1]`（`:373-374`），TCAM 硬件以 key 末字节选表；`tcam_lkp.sync` 的返回结果位于 key 区 +0x40（r19），word4 的 bit31 为命中标志位。
- **`0x2d38 op=0x04 rA=r8` 结论**：此时 r8 不是地址而是 `force_ic_ip_flow=1`，所以 `op=0x04` 不可能是"跳转到 r8"；它在 fw4 中出现 81 次，紧跟 `op=0x13/0x08/0xb5/0xa1` 等未定义原语或在 dispatcher `0x1e20`（r8=handler 地址）之后，**语义未确认(U)**，不得用它推断控制流；本路径的控制流仅由 `0x2cdc..0x2d44` 的 `jmp` 与未验证原语决定。
- **循环退出条件**：`0x2d44 jmp 0x2cdc` 无条件回跳；静态未见对 `r27`/命令终止符的比较，退出依赖 TCAM 命令流终止符/`op=0x08` 语义（**U**，需 p217 读回 cmd_table 或动态 trace 验证）。

### 19.3 模板 `0x1ae0` 的期望值（由 RDD 初始化推得，非实机读）
`rdd_init.c:1156-1185` 注册 `tcam_ic_ip_flow_ds_module`/`us`：
- `res_offset = offsetof(classification_results) + CLASSIFICATION_RESULT_INDEX_BRIDGE_OR_TCAM_IC_IP_FLOW*4 = 352 + 7*4 = 380 = 0x017c`（LE 字节 `7c 01`）。
- `context_offset = offsetof(classification_contexts_list) + offsetof(RDD_FLOW_BASED_CONTEXT_DTS, tcam_ip_flow_result) = 384 + 112 = 496 = 0x01f0`（LE `f0 01`）。
- `scratch_offset = offsetof(scratch) + TCAM_IC_SCRATCH_KEY_OFFSET`（`184 + const`，须 64B 对齐，`rdd_tcam_ic.c:346`）。
- `key_size` 由 `drv_tcam_keysize_get` 写入（`rdd_tcam_ic.c:352`），`rdd_tcam_module_init` 先 `drv_tcam_mode_set(RDP_TCAM_KEY_256)`（`:761`）→ 期望 32。
- `classification_result`：`rdd_tcam_ic.c:865-869` invert_match 时 0x80000000，否则 0。
- `cmd_table`（+4）由 `rdd_tcam_table_create/_rdd_tcam_build_cmd_table` 写入（U 具体值，p217 读 `0x1aa0–0x1b00` 回即可）。
- `RDD_TCAM_IC_CFG_DTS` 布局（16B）：res_offset(+0,u16)、context_offset(+2,u16)、cmd_table(+4,u16)、scratch_offset(+6,u16)、key_size(+8,u16)、reserved(+10,u16)、classification_result(+12,u32)（`rdd_data_structures_auto.h:6426-6494`）。
- p213/p216 的 `rnr_dmem` 窗口尚未覆盖 `0x1aa0–0x1b00`、`0x2380–0x23c0`。**p217 必须先读这两窗**：若 `[0x1ae0]` 与期望不符（尤其 cmd_table=0 或 key_size≠32），说明 IP_FLOW 表未初始化/模块被跳过，p217 直接判 No-Go。

### 19.4 `0x1e30–0x1ff0` 与 `0x278c`/`0x27e4`/`0x23a8` 路径（已验证）
- **dispatcher 对 `results[7]`（TCAM IP_FLOW）的分支**（`0x1e8c–0x1ebc`）：`0x1e8c ld.w r30,[r16+380]`；`0x1e98 andis r0,r30,0x80000000`；`0x1e9c beq 0x2674`（未命中→gate）；命中：`0x1e90 ext r28,r30,6,0,0`（rule 索引=r30[5:0]）、`0x1e94 shli r8,r28,3`、`0x1ea0 bset r30,30,+101`、`0x1ea4 ld.w r8,[r4+r8]`、`0x1ea8 ors r14,r28,r1`、`0x1eac bset.1 r8,27,+7`、`0x1eb0 ins r12,r14,9,0,18`（r12[26:18]=rule）、`0x1eb4 st.h r14,[r16+342]`、`0x1eb8 st.b r0,[0x1bef]`、`0x1ebc jmp 0x149c`。
- **`rule_based_resolution_invoke_bridge_ds` = `0x1ed4`**（`:1ed4 jmp.0 0x1ed8`）：`0x1ed8 ld.h r14,[r16+348]`；`0x1edc ld.w r30,[r16+380]`；`0x1ee0 andis r0,r30,0x80000000`；`0x1ee4 beq 0x1f10`；命中：`0x1ee8 ext r28,r30,6,0,0`；`0x1eec bset r14,11,+22`；`0x1ef0 bset.1 r30,30,+81`；`0x1ef4 ors r15,r28,r1`；`0x1ef8 op=0x0a`(U)；`0x1efc st.h r15,[r16+342]`；`0x1f00 ins r12,r15,9,0,18`；`0x1f04 jmp 0x1660`（2ds）。未命中：`0x1f10 ext r15,r30,8,8,0`；`0x1f14 cmpi r15,0x3`；`0x1f18 bne 0x2674`；否则 `0x1f1c..0x1f38` 组 r20/r21/r18 后 `jmp 0x1fd8`（2ds）。
- **`0x1660–0x173c`（命中后公共 rule-based 处理）**：`0x1660 ld.h r19,[r16+32]`（parser 字段区，offset 32 起）、`0x1664 ins r19,r15,12,0,0`、`0x1668 op=0x04`、`0x166c st.h r19,[r16+32]`、`0x1670 st.h r19,[r16+136]`、`0x1674..0x1698` 改 L2/ethernet 相关（`movi r14,0x01a6`、`cmpi r15,0x2e`、`st.h [r14]` 等）、`0x169c..0x1718` 计算并最终 `0x1714 st.b r18,[r16+346]`、`0x1718 jmp.1 0x23a8`。**即 rule-based 命中后通常落到 `0x23a8`（释放/回收链），而不是直接发帧**——若规则上下文设置不满足（例如 `flow_based_forward`/context 与 L2 头/parser 不匹配），同样可能只释放不发。
- **`0x278c` 的归属与去向**：`0x278c cmpi r20,0x23; 0x2790 beq 0x28ec`；`0x2794–0x27c8` 从 `[r16+336]`（resolution_context[0]）与 `[r9+2*idx]` 计算 `r10/r12`、`cmpi r20,0x37`、`0x27c8` 后 `0x27d0 jmp 0x2638`（2ds：`0x27d4 movi r14,0x010c`、`0x27d8 ins r10,r14,9,0,7` → **r10[15:7]=0x10c**）。→ `0x278c` 是 **egress 提交入口**（汇入 `0x2638` 公共尾），不是 trap；trap 路径是各 handler 里 `bb_msg cmd=1 b14=0` 到 host BB（如 `0x01a8/0x0594/0x05d4/0x0678/0x106c`）。
- **`0x27d4/0x27dc`（`r19<0x40` 分支）**：`0x2620 cmpi r19,0x40; 0x2624 bmi 0x27dc`；`0x27dc jmp.1 0x2628`。它只把 `r10[15:7]` 预置 `0x10c` 后直接跳到 `0x2628`（跳过 `0x2638`），**最终仍进 `0x2628–0x2658` 尾**。p214/p215 的 60B 帧属此分支（`r19` = 长度类值），它不改变"是否发送"，只改 queue 字段 → **H-B(l2_size)/帧长不是失败原因**（与 p215 实测一致）。
- **`0x27e4–0x2888`（`[r16+344]` bit15=1 时）**：从 `[r16+443]/[r16+440]/[r16+403]`、`0x12fc` 表、`0x1610` 表计算，输出改写 `r10/r11/r12` 后 `0x286c/0x2888 jmp 0x2638`（仍汇入尾）。
- **`0x2380→0x23a8→0x23ac`**：`0x2380 ld.w r14,[r16+328]`；`0x2388 ext r8,r14,9,18,0`；`0x238c shli r15,r8,1`；`0x2390 bclr r14,26,+5`；`0x239c ext r8,r8,8,0,0`；`0x23a4 bclr.2 r8,8,+4`；`0x23a8 ext r8,r11,10,22,0`；`0x23ac ld.b r17,[r16+336]`；`0x23b4 bclr.2 r17,7,+8`（bit7=0→`0x23d4`）；`0x23b8 ins r17,r0,1,0,7`；`0x23bc movi r14,0x30`；`0x23c0 movi r18,0`；`0x23c4 ext r15,r11,7,14,0`；`0x23c8 subs r19,r15,r1`；`0x23cc bb_msg r0,r14,r18,b14=0,b13=1,cmd=0x07`（**BB 0x30=SBPM 释放**）；`0x23d0 movi r18,0x1e`；`0x23d4 call 0x0140`；`0x23d8 st.b r17,[r16+336]`；`0x23e0 jmp 0x263c`。→ **`0x23a8` 是"回收原包 + 汇入公共尾"**（若 r17 bit7=0 直接跳 `0x23d4` 后仍 `jmp 0x263c`）；不是直接丢包终止。
- **公共尾自循环**：`0x263c movi r14,0x0012`；`0x2640 ins r14,r9,8,0,6`；`0x2644 bb_msg r0,r14,r0,cmd=0x09`；`0x2648 ins r14,r8,10,0,6`；`0x264c ctx_sleep 0x17e4,7`；`0x2650 bb_msg r12,r14,r10,b14=1,b13=0,cmd=0x08`；`0x2654 NOP(0xfc000000)`；`0x2658 jmp 0x23ac` → `0x23ac..0x23e0 jmp 0x263c` 回尾。`ctx_sleep` 恢复点= `0x17e4`（每包 wakeup 入口，重新载入 PD），所以尾更像"每包一次提交"而非死循环（**U**：`ctx_sleep` 的 2 个延迟槽是否执行 `0x2650`/`0x2658` 需动态确认）。

### 19.5 公共尾 msg0/msg1/msg2 逐位映射（已验证指令，语义 U 处标注）
- **msg0 = r12**：来源 = `0x17e4 ld.d r12,[r16+328]`（PD W2:W3，与 6856 `fp_tx_emit` 用 PD W2 构造 TX 字同源）。写点：`0x1dd8 ins r12,r8,8,0,18`（`r8=[r16+442]` → `[25:18]=flow[58]` 字节）、`0x2604 ins r12,r1,1,0,30`（**bit30=r1[0]**）、`0x1eb0/0x1f00 ins r12,r14/r15,9,0,18`（rule 路径 [26:18]=rule）。`[17:0]` **不是**由 flow 路径写入，而是 PD W2 的低 18 位原样带入（r12 从 `0x17e4` 开始即如此）；`0x1d28 bset r12,26`（U 条件）仅在特定分支设置 bit26。→ **host 无法控制 msg0 低 18 位与 bit26/bit30**（除非改 handler/上游分支）。
- **msg1 = r14**：`0x263c movi r14,0x12` → `0x2640 ins r14,r9,8,0,6` → `0x2648 ins r14,r8,10,0,6` 覆盖 → `r14 = 0x12 | (r8[9:0] << 6)`；`0x2630 ext r8,r11,10,22,0` 即 `r8[9:0]=r11[31:22]`。**r9 的赋点**：在 `0x23d0 movi r18,0x1e` 之外，`r9` 在 `0x263c–0x2650` 邻域无写点（其值来自上游；`0x27d0` 路径/`0x2380` 路径均不写 r9）→ **r9 来源 U**（需动态 trace 或看 `0x0140` call/op 影响）。`r11` 来自 `0x17e4` 的 PD W1（`0x17e8 ld.d r10,[r16+320]` 后 `0x17ec addis r11,4`），`0x2628 ins r11,r19,14,0,0` 改写其 [13:0]=长度类值，`0x2638 subis r11,4`。→ msg1 高 10 位 = PD W1/`r11` 高位（similar to 6856 reorder `serial<<6`），host 无直接控制点。
- **msg2 = r10**：`0x1dd0 ins r10,r8,9,0,7`（`r8=[r16+408]` → `r10[15:7]=contexts[24]=queue`）；`0x27c4 ins r10,r0,1,0,22`（清 bit22）；`0x27d8 ins r10,r14(0x10c),9,0,7`（小包路径覆盖 queue=0x10c）。**bit27**：只有 `0x03a0` 块 `0x03a0 oris r10,0x08000000` 设置过（那是 `0x03a0–0x03e4` 的另一条 cmd=8 发送，来源不同）；`0x2650` 尾、`0x0720`（r10 来自 `0x0660` 附近）、`0x0838`（r10 来自 `0x0814 ld.d r10,[r16+320]`=PD W0）均 **未显式置 bit27** → **bit27 不是所有 cmd=8 的必需位**（对 0x2650 尾不成立为必因）。
- 6856 对照（clean-room，仅 ISA/BB 语义参考）：`rnr_natc_fastpath.S:325-343 rx_dsptchr_done` 发 `bb_msg dest=0x12|serial<<6` 的 `cmd=0x09` 后 `ctx_sleep`、延迟槽 `cmd=0x08`（b14=1），与 fw4 `0x263c–0x2650` 结构一致；6856 的 `cmd=1 b14=1` 才是 BBH_TX 发送（`rnr_natc_fastpath.S:374`），**fw4 全文件无一处 `cmd=1 b14=1`**（9 处 cmd=8 b14=1；cmd=1 b14=0 均指向 FPM/SBPM 控制目标）→ fw4 的"出帧"只能是 cmd=8 的 reorder 完成被 BBH 当作 TX 完成/或经 ring 提交；该假设与前 8 轮无出口矛盾，故 **fw4 出帧可能还依赖 `0x23ac..0x23e0`/`0x0140` 的 BB 提交**（U）。

### 19.6 前置条件清单（对应问题 3）
1. `0x25a0–0x25b4`：`r18=[r16+342]`（flow idx，由 dispatcher 写）、`r8=[r16+304]`、`r15=[0x2200+r18]`，`bclr r15,7,-114→0x23ec` 若 TX_FLOW[idx] valid=0 直接丢。→ 必须 valid=1（p214-A idx1 已过此门）。
2. `0x25c0–0x2620` 长度/偏移计算：`r20=r11[13:0]`（长度）、`r15=0x6e`；`cmp r20,r15; ble.1` 超过 110B 走 `0x25cc subis r19,r23,0x12` 分支；`r19` 经 `r23`（`[r16+~]`）、`r8` 算出后用于 `dma_wr` 长度与 `0x2620 cmpi r19,0x40`。p214/p215 的 60B 帧走 `r19<0x40` → `0x27dc→0x2628`（只设 queue=0x10c）。
3. `0x2608 ins r16,r0,8,0,0`：把 r16 低 8 位清 0；**不改上 24 位**，因 buffer 256B 对齐故等价 no-op；不会改坏 r16（**已验证**）。
4. `0x2614 ld.h r14,[r16+344]`；`0x261c bset r14,15,+114` → 若 `[r16+344]` bit15=1 跳 `0x27e4`（重写 r10/r11/r12 后仍汇入 `0x2638`）；p215 未测该位，**U 是否为 0**。
5. `0x1bf9`（`CPU_REDIRECT_MODE`，`rdd_runner_defs_auto.h:1129-1130`、`rdd_data_structures_auto.h:8585-8593` NONE=0/ALL=1/FLOW=2）：`0x262c ld.b r15,[0x1bf9]`；`0x2634 cbnz r15,0x2744` → 非 0 时走 `0x2744`（`0x2744 ld.w r14,[r16+336]`、`0x2748 op=0x13`、`0x274c subis r11,4`、`0x2750 bclr r14,30,-69`→若 bit30=0 跳 `0x278c`，否则 `0x2754 jmp 0x278c`）。**p215 的 C1/C2（redirect=1/2）已测且仍无出口** → `0x2744` 路径亦失败（与 `[r16+336]` bit30 已置有关？`0x0c38 ins r22,r1,1,0,30` 设置该位）。
6. `0x1bf7`（`IC_DEBUG_COUNTER_MODE`，`rdd_runner_defs_auto.h:1131`）：`0x1e30 ld.b r8,[0x1bf7]`；非 0 时 `0x1e3c ld.w r8,[r16+504]`、`0x1e40 ext r8,r8,11,21,0`、`0x1e44 op=0x50 rA=r1 rB=r8`；p213 读 0x1bf7=0，故默认跳过。
7. `0x1bef`：dispatcher 命中路径 `0x1e7c/0x1eb8 st.b r0,[0x1bef]` 清零（U 含义）。

### 19.7 M8 能否用 TCAM IP_FLOW IC 规则做 L3 转发（回答 4）
- **可以配置，机制已验证**：`rdpa_ingress_class_ex.c:86-110` 的 `RDPA_IC_TYPE_GENERIC_FILTER → TCAM_IC_MODULE_IP_FLOW_US/DS`；`rdpa_ingress_class.c:658-661`（XRDP）在 generic_filter flow add 后把 `RDD_FORCE_IC_IP_FLOW_ADDRESS_ARR` 写 1；`xx` fw4 0x18a4/0x18bc 检查该字节并进 `0x2cb8` IP_FLOW_DS/US 查表；`0x1e8c/0x1edc` 用 `results[7]` 的 bit31 与 index 进入 rule-based 流程，rule context 从 `flow[112..127]`（`context_offset=496`）读取。
- **context 组成（已验证）**：`rdd_tcam_ic_result_entry_compose`→`rdd_ic_result_entry_compose`（`rdd_ic_common.c:36-110`）：`context_entry.queue=priority`；`to_lan=ctx->to_lan`；`flow_or_port = to_lan ? egress_port : tx_flow`；`rule=index`（ct_idx/`xrdp_m3_tcam_add_rule` 的 `ct_idx`）；`flow_based_forward=(forw_mode==rdpa_forwarding_mode_flow)`；`no_fwd/no_fwd_action/trap_reason` 由 `action` 决定（forward→no_fwd=0；host→no_fwd=1,no_fwd_action=1；drop/none→no_fwd=1,no_fwd_action=0）；`pbt_to_q/tc_to_q` 等音乐。`rdd_ic_context_t` 的 `egress_port` 是 **vport**（`rdpa_ingress_class_ex.c:613 result->egress_port = rdpa_port_rdpa_if_to_vport(...)`、`:729` 反变换）→ M8 写 `to_lan=1, egress_port=<LAN vport>`、`forw_mode=rdpa_forwarding_mode_flow`、`priority=<queue>`（与 `rdd_qos_mapper`/TC 要求一致）。
- **M8 现有写规则的差异**：`xrdp_m3_tcam_add_rule`（`xrdp_m3_probe_main.c:664-760`）只写 `TCAM_IC_MODULE_FLOW_US`，且 `ictx.action=rdpa_forward_action_host`、`trap_reason=rdpa_cpu_rx_reason_flow`、`forw_mode=rdpa_forwarding_mode_pkt` → 这是 **US FLOW trap**，不是 IP_FLOW forward；且当前只在 `tcam_trap=1/2` 下调用（默认 `tcam_trap=0`，`:311-316,14321`）。p217 需要新增：`table_id=TCAM_IC_MODULE_IP_FLOW_US`（LAN 入口方向，US）或 `_DS`（按 `r12` bit26 方向，**U** 哪个方向位实际为 0/1，建议两条都装或先 US）、`action=rdpa_forward_action_forward`、`forw_mode=rdpa_forwarding_mode_flow`、`to_lan`/`egress_port`（或 `to_lan=0, tx_flow=<WAN tx_flow>`）、`priority`/`qos_method`，`policer=-1`，`cntr_id` 可选。
- **关键风险/未知**：rule-based 命中后 fw4 走 `0x1ea0→0x149c` 或 `0x1ed4→0x1660`，其多处 `jmp 0x23a8`（回收链）与 `op=0x04/0x08/0x13/0x50/0x0a` 未定义原语；`0x1660..0x173c` 最终 `0x1718 jmp 0x23a8` → 未必直接出帧。**p217 有可能仍无出口**（U）。因此 Go/No-Go 建议并列"先 L2 硬件桥接"（p206 已验证出帧）为兜底。
- **M8 host M8 sysconf 位**：`RDD_FORCE_IC_IP_FLOW_DTS` 是整字节（`rdd_data_structures_auto.h:6566-6579`），在 SYS_CONF 区 `0x1b68+5=0x1b6d`（`RDD_FORCE_IC_IP_FLOW_ADDRESS_ARR` 全核同址 `0x1b6d`，`rdd_data_structures_auto.c:3978-3997`）。M8 用 `xrdp_m3_sysconf_bases[12]`（`xrdp_m3_probe_main.c:2765-2781`）+ `xrdp_m3_apply_ffc`（`:13612-13655`）写 `bases[i]+0x1b68`；新增 `xrdp_m3_apply_force_ic` 对 12 个基址 `writeb(1, p+5)` 并读回即可（p217-0 先加）。**注意**：现有诊断打印 `xrdp_m3_probe_main.c:13664` 把 `force_ic_ip_flow` 读成 `(readb(p+5)>>5)&1`（位5），与整字节定义不符，p217 日志应以 `readb(p+5)!=0` 为准（小 bug，顺手修/知悉）。

### 19.8 p217 规格（可直接交 dp3b；只改文档不改代码，以下为建议）
- **P217-0（debugfs/读回，零风险）**：`rnr_dmem` 读 `0x1aa0–0x1b00`（TCAM IC cfg，含 0x1ae0/0x1af0 的 res/context/cmd_table/scratch/key_size）与 `0x2380–0x23c0`（命令槽表），以及 `rnr_dmem 0x1bf4/0x1bf7/0x1bf9`。判据：`[0x1ae0]` 符合 §19.3 期望；若 `cmd_table==0` 或 key_size≠32 → 表未建，直接 No-Go。
- **P217-1（force_ic 单独开）**：在现有 E5 设置（NATC 条目在，但 `e5_fill_txf1=0`）基础上打开 `SYS_CONF byte5=1`（全核 0x1b6d，读回日志），发与 p214-A 相同的 60B UDP（LAN→WAN，key 同 p208/p210）。判据：NATC `hit` 不再增长；fw4 走 0x2cb8（可用新 debugfs `e5_dump_ctx` 打印 flow[112..127] 或 BB 计数验证）；因没有 TCAM 规则，`results[7]=0` → 0x1e9c beq 0x2674 → 同前无出口（预期）；用于确认方向与路径进入。
- **P217-2（TCAM IP_FLOW_US forward 规则）**：在 `xrdp_m3_tcam_add_rule` 增加一种模式（或新组合 `tcam_l3=1`）：
  - `table_id = TCAM_IC_MODULE_IP_FLOW_US`（先 US；若表未建/方向不符再试 `_DS`）；
  - key/mask：用 `rdd_tcam_rule_add(table_id, field_mask, gen_indexes, &rkey, &key, &mask)` 生成 256-bit key；`rkey` 匹配测试流（建议先粗匹配 `INGRESS_PORT + ETHER_TYPE(IPv4) + IPV4_PROTO+P`，或同时按 src/dst ip+port；具体 `rdpa_ic_key_t` 字段/掩码枚举见 `rdpa_ic_*` 头文件）；
  - `ictx`：`action=rdpa_forward_action_forward`、`forw_mode=rdpa_forwarding_mode_flow`、`to_lan=1`、`egress_port=<LAN 目标 vport>`（例如 WAN→LAN 方向目的 LAN 口对应 vport；LAN→WAN 则 `to_lan=0, tx_flow=<wan_flow>`）、`priority=<tc/queue>`（先 0）、`policer=-1`、`trap_reason=rdpa_cpu_rx_reason_flow`（不生效于 forward）、`cntr_id`（`drv_cntr_counter_alloc`）；
  - `pri`：给较高优先级（如 1）避免被其它规则抢先；`ct_idx`：分配 `rdd_ic_context_index_get` 或沿用现有 `ct_idx`（传入 compose 为 `rule` 字段 = index，fw4 以 r30[5:0] 索引）；
  - 先加 `xrdp_m3_tcam_lock` 保护，写后 `drv_tcam_rule_lkup/find` 回读校验（仿现有函数）。
  判据：pktmon 在目标 NIC 看到重写后帧；`m2_reason`/`bbh_cnt`/`tx ring` 计数值增长；`rnr_dmem 0x2a2c`? 否——看 `results[7]`（若可加 debugfs 打印 flow 上下文/BB 计数）。**若命中但 0 出口**：打印 `flow[112..127]` 确认 context 被 TCAM 写入，并转入 P217-3。
- **P217-3（若 P217-2 仍无出口）**：a) 用 `tcam_l3=1` 试 DS 表/双向；b) 试 `forw_mode=rdpa_forwarding_mode_pkt` + `to_lan=1`（`flow_based_forward=0` 走 packet 模式 marker，可能进入不同 handler）；c) 加 debugfs `e5_flow_ctx_dump` 在 `xrdp_m3` 侧读回 flow 上下文无法直接读 packet buffer（由 BBH 产生）——只能靠驱动内 `m2_*` 计数/新增 `rnr_trace` 或 BBH 计数（p213 已加 `txflow_dump` 类 m2 读），建议 p217 在驱动新增只读 `m2_pkt_ctx` 或用已有 `rnr_trace`。
- **P217-4（兜底）**：若 TCAM rule-based 仍不出帧，回退 **L2 硬件桥接**（p206 已验证 `tx_qos_map=1` 后 LAN↔LAN 四方向硬件 FWD 出帧）作为"最小可行硬件加速里程碑"。

### 19.9 证据索引（§19 新增）
- `/tmp/fw4.new.dis`：`0x18a4–0x18c8`（force_ic 分支 + 表选择 + 延迟槽）、`0x2cb8–0x2d4c`（IP_FLOW TCAM 查表循环）、`0x2d4c–0x2e20`（变体拷贝）、`0x1e30–0x1ff0`（results[7]/rule-based 分派与 `0x1ed4`）、`0x1628–0x173c`（rule-based 后处理→`0x23a8`）、`0x278c–0x27dc`（egress 提交入口→`0x2638`）、`0x2380–0x23e0`（回收→`0x263c`）、`0x259c–0x2668`（TX_FLOW 校验 + 公共尾）、`0x0c00–0x0c40`（TRAP handler 检查 `0x1bf9`）。
- 源码：`port/rdpa-core/rdd/rdd_data_structures_auto.h:6426-6494`（`RDD_TCAM_IC_CFG_DTS`）、`:6566-6579`（`RDD_FORCE_IC_IP_FLOW_DTS`）、`:8585-8593`（CPU redirect mode enum）、`:8618-8628`（tcam table enum）、`:10400-10484`（`RDD_RULE_BASED_CONTEXT_ENTRY_DTS`）；`port/rdpa-core/rdd/rdd_data_structures_auto.c:3912-3931`（cfg 表地址 `0x1aa0`）、`:3978-3997`（`0x1b6d` 全核）、`:4330-4349`（CPU redirect mode 地址）。
- `port/rdpa-core/rdd/rdd_init.c:1156-1185,1315-1330`（IP_FLOW_DS/US 模块参数与 `rdd_proj_init`）；`port/rdpa-core/rdd/rdd_tcam_ic.c:346,352,373-374,747-771,901-990`（配置写表、key 末字节表 ID、规则添加）；
- `port/rdpa-core/rdd/rdd_ic_common.c:36-110`（`rdd_ic_result_entry_compose`）；`port/rdpa-core/rdpa/rdpa_ingress_class_ex.c:86-110,613,729`；`port/rdpa-core/rdpa/rdpa_ingress_class.c:658-661,700-702,1429`（force_ic_ip_flow 写点与 SCENARIO）；
- `port/xrdp/xrdp_m3_probe_main.c:664-760`（`xrdp_m3_tcam_add_rule`）、`:781-848`（tcam_trap/icmp 调用）、`:2765-2817`（sysconf bases / m2_fc 打印）、`:13612-13655`（`xrdp_m3_apply_ffc` 写 0x1b68 byte4/5）、`:14321`（模块参数列表）；
- `vendor/crysister/bcm685xx-packages/bcm6856-rnr-offload/runner/rnr_natc_fastpath.S:325-343,374`（6856 rx_dsptchr_done/tx 的 bb_msg 语义参照，clean-room，非 stock）。
- `/tmp/fw4.new.dis` `op=0x04` 共 81 处、`op=0x08` 5 处（`0x0a88/0x0b30/0x1654/0x2cf0/0x3158`）、`op=0x13` 多处：均为未定义原语，相关控制流结论保持 **U**。

---

## 20. p217 板测后追加：force_ic 路径可达性、偏移核对、TCAM 循环与 p218 矩阵（2027-01-01）

> 输入：`docs/plans/M8-hwaccel-p217-results.md` §7（force_ic=1 空表 90 帧 + u/d/p 780 帧 0 出口，r2/r16/r56 恒 0），`/tmp/fw4.new.dis`，`port/rdpa-core/rdd/` 源码与 `port/owrt-test/logs/p217o-rnr-dmem.txt`（p217o dmem 实测）。只读推导，未改代码、未构建、未上板。标注：**H**=高置信（有源码/实测直证）、**M**=中、**U**=未证。

### 20.1 问题 1：force_ic 分支可达性 — 本流量必然到达 0x18a4 并进入 0x2cb8（H）

**结论先行**：`0x1898 br.0 mask=0x10 inv=1` 的谓词精确语义是 **U**（rnr-asm 未证），但它**不影响结论**：p208–p216 在 `force_ic=0` 下同一流量（if14/port0 → 10.0.0.2 UDP）稳定得到 NATC `hit=30`，而 NATC 循环只在 `0x29b4`，其全 fw4 唯一入口是 `0x18b0 jmp 0x29b4`（2 延迟槽 `0x18b4 movi r19,0x1be8`、`0x18b8 movi.lo r8,0x1d94`），到达 `0x18b0` 的唯一方式是 `0x18a4 ld.b r8,[0x1b6d]` 读出 0 后 `0x18ac cbnz r8` **不被取**。因此本流量**必然执行过 0x18a4**。p217 将 0x1b6d 改为 1 后，同一包在同一指令处 `cbnz r8` 必被取 → `0x18bc jmp 0x2cb8`（2 延迟槽 `0x18c0 ins r23,r12,1,26,4`、`0x18c4 movi.lo r24,0x18b0`），且 `0x18a8 movi r23,0x1ae0` 已把 r23 设为 **IP_FLOW_DS cfg 实例**。→ **force_ic 分支可达且被取（H）**；p217 失败不可能是"force_ic 没被读到"。

**0x1874–0x18c8 段逐条**（`/tmp/fw4.new.dis`；分支目标为字地址×4）：
- `0x1870 jmp 0x0944`（2 ds：`0x1874 movi r27,0x1ba8`、`0x1878 movi.lo r23,0x187c`）——注意 0x1870 是跳走，**0x187c–0x1898 不是 0x1870 的 fall-through**，而是从别处（`0x1b14`/`0x1b2c br.0 0x188c`）进入的汇合块。
- `0x187c bset.2 r14,10,+116`→0x1a94；`0x1880 st.w r0,[r16+356]`；`0x1884 st.w r0,[r16+380]`（results[7]=0）；`0x1888 bset r17,20,+135`→0x1aa4（parser_result bit20 → 另一路径）；`0x188c/0x1890/0x1894` 三条 **UNVERIFIED op=0xa7**（r29/r12、r24/r3、r26/r17）；**`0x1898 br.0 0x18c8, mask=0x10, inv=1`**；`0x189c bset r17,20,+181`→0x1b70；`0x18a0 bset r17,30,+180`→0x1b70；`0x18a4 ld.b r8,[0x1b6d]`；`0x18a8 movi r23,0x1ae0`；`0x18ac cbnz r8,0x18bc`。
- **若 0x1898 被取**（跳 0x18c8）：`0x18c8 st.w r0,[r16+392]`；`0x18cc..0x1918` 初始化 344/348 等；`0x1918 bclr.1 r19,24,+68`→0x1a24；`0x1920..0x1940` 构造；`0x1944 op=0x40`(U)；`0x194c..0x1954 op=0x0a`(U)；`0x1958..0x1968` op=0xa5/0xa6；`0x196c br.0 0x19a8, mask=0x10, inv=0`；后续 `0x19a8..0x19cc`：`0x19cc jmp.0 0x18a4`（r20=0x23c0、r24=0x1e78）、`0x19d0 jmp 0x19dc`、`0x19ec..0x19f0` op=0xa6×2+op=0xa7、**`0x19f4 br.0 0x18a4, mask=0x10, inv=0`**；不取 → `0x19f8 jmp.1 0x3084`。→ 绕行段最终仍汇入 `0x18a4`（0x19cc 或 0x19f4）；即便两条都不走，还有 3 处直接进 TCAM 循环：`0x1a0c jmp 0x2cb8`（r23=0x1aa0）、`0x1a1c jmp 0x2cb8`（r23=0x1ac0）、`0x1b44 jmp 0x2cb8`。
- **op=0xa4–0xa7 与 `br mask=0x10`**：rnr-asm.py `BR06_TO_MNEM`（:86-99）已证条件只有 mask=1/2/3/4/8（beq/bne/bmi/bpl/ble/bgt/blo/bhs/bvs/bvc），mask=0x10（bit4）与 0xa4–0xa7 均为未证指令；模式上 0xa4/0xa5/0xa6/0xa7 几乎总是紧跟 `br.0 mask=0x10`（如 0x1894→0x1898、0x1b28→0x1b2c、0x26a0→0x26a4、0x0964→0x0968），推断 0xa4–0xa7 为谓词设置类、mask=0x10 为读该谓词位（**M**）。其精确真值表 **U**，但不阻塞本结论（见上）。

### 20.2 问题 2：force_ic 偏移核对 — 0x1b6d 是独立单字节表，不是 SYS_CONF 结构字段（H）

- `RDD_SYSTEM_CONFIGURATION_ENTRY_*` 宏（`port/rdpa-core/rdd/rdd_data_structures_auto.h:6543-6579`）**没有 byte5 字段**：仅 byte0-2（drop 向量）、byte4（`FULL_FLOW_CACHE_MODE` bit7）等；例如 `RDD_SYSTEM_CONFIGURATION_ENTRY_FULL_FLOW_CACHE_MODE_READ` 在 `+4` bit7（:6551-6552）。→ 0x1b6d **不是** SYS_CONF 的 bit0 字段，而是紧邻 SYS_CONF 地址（`0x1b68`）之后的独立字节表 `IMAGE_4_FORCE_IC_IP_FLOW_ADDRESS = 0x1b6d`（`rdd_runner_defs_auto.h:1064,1067`），全核同址 `rdd_data_structures_auto.c:3978-3997`（`RDD_FORCE_IC_IP_FLOW_ADDRESS_ARR` 16 核全 0x1b6d）。
- **fw4 判据是整字节非零**：`0x18a4 ld.b r8,[0x1b6d]; 0x18ac cbnz r8,0x18bc`（不是 bit0 测试），与 p217 修好的 `force_ic_ip_flow` 显示口径一致。
- 实测（`logs/p217o-rnr-dmem.txt:13,23`）：core4 `0x1b68 = 00 00 00 00 80 00 00 04`、core5 → `… 05`、core6 → `… 06`：byte4=0x80（full_flow_cache_mode=1）、byte5（0x1b6d）=0；byte7=core 序号标记。p217f/u/d/p 写后 `force_ic=1 rb=0x1`、`byte5=0x01`。→ **偏移/语义核对通过（H）**。
- 注意 0x1b6d 与 0x1b68+5 数值上相等只是地址巧合，写文档时不要写成"修改 SYS_CONF 字段"（p217 源码注释里的 SYS_CONF byte5 是等价地址表述）。

### 20.3 问题 3：TCAM 循环退出、命中传播与循环内配置（H/M/U）

**cfg 实例实测（p217o dmem 0x1aa0 共 96B，每实例 16B；`RDD_TCAM_IC_CFG_DTS` 布局：res@0、context@2、cmd_table@4、scratch@6、key_size@8、reserved@10、classification_result@12，`rdd_data_structures_auto.h:6440-6484`）**：

| cfg 地址 | 实例 | res | ctx | cmd_table | scratch | key_size | class_result |
|---|---|---|---|---|---|---|---|
| 0x1aa0 | flow_US | 0x16c | 0x180 | 0x1ec0 | 0xc0 | 0x20 | 0 |
| 0x1ab0 | flow_DS | 0x16c | 0x180 | 0x1f80 | 0xc0 | 0x20 | 0 |
| 0x1ac0 | qos_US | 0x174 | 0x1e8 | 0x1e00 | 0xc0 | 0x20 | 0 |
| 0x1ad0 | qos_DS | 0x174 | 0x1e8 | 0x1e40 | 0xc0 | 0x20 | 0 |
| 0x1ae0 | **IP_FLOW_DS** | 0x17c | 0x1f0 | **0x1e80** | 0xc0 | 0x20 | 0 |
| 0x1af0 | **IP_FLOW_US** | 0x17c | 0x1f0 | **0x1f00** | 0xc0 | 0x20 | 0 |

- `rdd_init.c:1154-1184`：IP_FLOW_DS/US 的 `res_offset = classification_results + 7*4 = 380 = 0x17c`（results[7]）、`context_offset = classification_contexts_list + offsetof(tcam_ip_flow_result)` = 0x1f0、`scratch_offset = scratch + TCAM_IC_SCRATCH_KEY_OFFSET`=0xc0；`table->classification_result` 未在表参数里设 → 0。**与 dmem 完全一致（H）**。
- **关键结构不匹配（H，静态）**：`0x18a8 movi r23,0x1ae0` 是**硬编码**，force_ic 路径（0x18bc→0x2cb8）永远用 **IP_FLOW_DS（表 4）cfg 与其 cmd_table 0x1e80**；`0x18a4–0x18bc` 没有任何按入口方向/表号切换 r23 的指令（0x18a8 之后直到 0x2cb8 只有 0x18bc/0x18c0/0x18c4）。→ **p217u（默认 `e5_tcam_table=5` US，规则/cmd 写入表 5/0x1f00）在此路径永远不可见**；要从 force_ic 路径命中，必须用**表 4（DS）**。p217d（表 4）是有效对照，仍 0 出口 ⇒ 还有下一层原因。
- 初始化核对（H/M）：`rdd_data_structures_init`（`rdd_init.c:1064`）调用 `rdd_tcam_cmd_init`（:1339-1352）写 handler 表 0x2380；`rdd_tcam_module_init`（`rdd_tcam_ic.c:745-772`）：首次 `drv_tcam_mode_set(RDP_TCAM_KEY_256)`、`rdd_tcam_table_create`（`drv_tcam_keysize_get` 得 0x20=256bit）、`_rdd_tcam_fw_module_init`（:332-355）写 6 个 cfg 字段（`GROUP_MWRITE` → cores 4..15）并写空 cmd 表。实测：`p217o-rnr-dmem.txt:12` 0x2380 = `2d44 2d50 2d5c 2d68 2d88 2d94 2da8 2db8 2e10 2e1c 2e28 2e50`（12 项 handler，对应 12 种 `TCAM_IC_CMD_TYPE_*`，`rdd_tcam_cmd_init` 写的正是 12 个入口）✓；`p217o-rnr-dmem.txt:5` 0x1e00 = `02 10 00 9f 00…` 恰为表 2 的**空表终止项**（`src_offset=2`=table id、`size=1`、`terminator=1`、`dst_offset=0x1f=key_size-1`，对照 `rdd_tcam_ic.c:294-307`）✓。→ **TCAM 初始化与空表命令结构完好**（未发现缺失的 enable/reset 步骤，M）。但 **p217 日志没有导出 0x1e80/0x1f00**（dmem 窗口只到 0x1e00+0x22），无法确认 `rdd_tcam_rule_add(4,...)` 是否把命令写进 0x1e80 以及终止项是否正确（U，p218 必测）。

**循环 0x2cb8–0x2e50 结构（fw4.new.dis）**：
- 入口 `0x2cb8 movi r28,0x2380`（handler 表基址）；`0x2cbc ld.h r22,[r23+4]`（cmd_table）；`0x2cc0 ld.h r14,[r23+6]`（scratch 0xc0）；`0x2cc4 adds r21,r16,r0`；`0x2cc8 ld.w r27,[r22]`（首条 cmd）；`0x2ccc ext r26,r27,5,15,0`（`cmd[19:15]`，5 位，作 handler 索引，具体缩放/对应 U）；`0x2cd0 adds r20,r14,r16`（r20=PD+scratch）；`0x2cd4 adds r29,r20,r0`；`0x2cd8 addis r19,r20,0x40`（结果区在 key 后 0x40）。
- 循环体 `0x2cdc`：`addis r22,4`；`0x2ce0 ld.h r15,[r28+r26]`（handler 地址）；`0x2ce4 addis r14,r27,0`；`0x2ce8 ld.w r27,[r22]`（预取下条）；`0x2cec ins r21,r14,8,24,0`；**`0x2cf0 op=0x08 rA=r10 rB=r14`（U，疑为按 r26/r15 分派 handler）**；`0x2cf4 ins r29,r14,6,0,0`；`0x2cf8 ext r26,r27,5,15,0`；`0x2cfc ld.h r15,[r23+8]`（key_size=0x20，覆盖 r15）；`0x2d00 adds r14,r0,r14`；**`0x2d04 tcam_lkp.sync r20,r19,r15`（2 隐藏延迟槽 0x2d08 st.b 属 2ds）**；`0x2d10 ld.h r20,[r23+0]`（res_offset 0x17c）；`0x2d14 ld.h r21,[r23+2]`（0x1f0）；`0x2d18 ld.w r22,[r23+12]`（class_result=0）；`0x2d1c ld.w r23,[r19+16]`；`0x2d20 ld.d r14,[r19]`；`0x2d24 adds r21,r21,r16`；`0x2d28 andis r23,0x80000000`；`0x2d2c xors r22,r23,r22`；`0x2d30 st.d r14,[r21]`（ctx 前 8B → PD+0x1f0）；`0x2d34 ld.d r14,[r19+8]`；`0x2d38 op=0x04`(U)；`0x2d3c st.w r22,[r16+r20]`（**命中时 results[7] = 0 ^ 0x80000000 = 0x80000000**）；`0x2d40 st.d r14,[r21+8]`（ctx 后 8B → PD+0x1f8）；`0x2d44 jmp 0x2cdc`（2 ds：`0x2d48 ld.b r14,[r21]; 0x2d4c st.b r14,[r29]`）。
- handler/stub：0x2380 表 12 项分别落 `0x2d44`(1B 拷贝)、`0x2d50`(2B)、`0x2d5c`(4B)、`0x2d68`、`0x2d88`(8B)、`0x2d94`(movi r30,0x12 + op=0x13 系)、`0x2da8`、`0x2db8`、`0x2e10`(1B)、`0x2e1c`(1B)、`0x2e28`(op=0x0a)、`0x2e50`(op=0x0a)；它们都以 `jmp 0x2cdc` 回环或 `jmp.0 0x2cdc`（`0x2e4c/0x2e74`）。
- **循环终止机制 = U**：0x2cb8–0x2e50 内没有对 `cmd[31]`（TERMINATOR 位：`rdd_data_structures_auto.h:7144-7145` 在字节 3 bit7，即 32-bit LE 字的 bit31）的显式比较/跳出指令；`0x2cf0 op=0x08` 与 handler 内的 `op=0x0a/0x0e/0x13/0xea` 都未证。猜测终止由 `op=0x08`（或 handler 表第 12 项之后/`op=0x0a`）在读到终止项时跳出并走到 `0x1e8c` 或直接回分发器；**需要用 p218 的 dmem 命令表实测 + 反汇编对照确认**（U）。
- **命中后代码路径（H）**：`0x1e8c ld.w r30,[r16+380]`（读 results[7]）；`0x1e90 ext r28,r30,6,0,0`（bits[5:0]）；`0x1e94 shli r8,r28,3`；`0x1e98 andis r0,r30,0x80000000`；`0x1e9c beq 0x2674`（**bit31=0 → 走 0x2674 通用分发闸门=无出口释放链**）；`0x1ea0 bset r30,30,+101`；`0x1ea4 ld.w r8,[r4+r8]`；`0x1ea8 ors r14,r28,r1`；`0x1eac bset.1 r8,27,+7`；`0x1eb0 ins r12,r14,9,0,18`；`0x1eb4 st.h r14,[r16+342]`；`0x1eb8 st.b r0,[0x1bef]`；`0x1ebc jmp 0x149c`（2 ds）。→ `0x149c` 是**命中后的 egress/处理入口**：`0x149c ld.h r19,[r16+342]; 0x14a0 movi.hi r19,0x2200`（读 TX_FLOW 表，索引 `[342]`）`0x14a4 ld.b r18,[0x1b6e]`；`0x14a8 ext r20,r17,2,8,0`；`0x14ac cbz.2 r20,0x14e8`；`0x14b0 ins r19,r19,9,0,16`；`0x14b4 movi.lo r19,0x1800`；`0x14b8 cbnz r18,0x14e8`；`0x14bc ld.h r18,[r16+136]`；`0x14c0 ext r18,r18,3,13,0`；`0x14c4 ld.b.alt r20,[r19]`；`0x14c8 ins r19,r20,7,0,3`；`0x14cc adds r18,r19,r18`；`0x14d0 ld.b r19,[0x1a8a]`；`0x14d8 ld.b r18,[r18]`；`0x14dc op=0x04`；`0x14e0 adds r18,r18,r19`；`0x14e4 ins r10,r18,9,0,7`；`0x14e8..` 继续。
- **因此在 p217d（表 4 有效规则）下若命中，results[7] 应=0x80000000，PC 应进 0x1e8c→0x1ea0→0x149c→…；若未命中 results[7]=0 → 0x1e9c 跳 0x2674→0x2680→0x2380→0x23a8 静默释放（与 p217 观测 0 出口且 r56=0 完全吻合）。当前**无法区分"未命中"与"命中但 0x149c 后无出口"**（p217 未读 results[7]/0x1f0/TCAM counter）。

### 20.4 问题 4：TCAM 硬件前提与 scratch key 预期

(a) **写使能宏**：`RDD_TCAM_IC_CFG_*_WRITE_G` 与 `RDD_TCAM_IC_CMD_*_WRITE_G` 都用 `GROUP_MWRITE/MREAD`，`RDD_TCAM_IC_CFG_TABLE_ADDRESS_ARR`（4..15=0x1aa0）、`CMD_TABLE_ADDRESS_ARR`（4..15=0x1e00）、`HANDLER_TABLE_ADDRESS_ARR`（4..15=0x2380），索引 0..3=INVALID（`rdd_data_structures_auto.c:3912-3931,4396-4415,4528-4547`）；core 4..15 写使能与 p217 `force_ic` 写的 cores 4..15 一致（H，p217 实测 force_ic 生效 rb=1，TCAM cfg 在 dmem 亦实读到位）。

(b) **未发现缺失的使能步骤（M）**：`drv_tcam_mode_set(RDP_TCAM_KEY_256)`、`drv_tcam_keysize_get`（→0x20）、`_rdd_tcam_fw_module_init`（6 实例 cfg+handler 表 0x2380+表 2 空 cmd 表 0x1e00 全部实测正常）都已在 M8 路径执行（`evidence`：p217o dmem 0x1aa0/0x2380/0x1e00）。**尚未证实的两点（U）**：(1) `rdd_tcam_rule_add` 后 0x1e80 的命令表内容与 active 切表（`_rdd_tcam_fw_cmd_table_update`：`table->active_cmd_table` 初值=`table_id` 来自 `table_create`，每次 add 交换 shadow 并写 `ARR[i]+MAX_CMD_SET_SIZE*sizeof(CMD)*active`；table 4 首次 add 前 0x1e80 应为空/终止项，add 后应出现规则命令；p217 日志没抓这段 dmem）；(2) `drv_tcam_rule_add(prio,&key,&mask,&ctx)` 传入的 prio/key/mask/ctx 是否与硬件格式一致（p217 `ctx_match=1` 是 host 侧 `drv_tcam_rule_lkup/find` 回读一致，只证 host 写入与回读自身一致，不证硬件命中）。

(c) **scratch key 预期布局**：`TCAM_IC_SCRATCH_KEY_OFFSET` 需查 `rdd_tcam_ic.h`；fw4 在 `0x2cd0 adds r20,r14,r16`（r14=scratch 0xc0）→ key 位于 **PD 偏移 0x0c0 起**（`RDD_PACKET_BUFFER_DTS.scratch` = 184 = 0xb8；+8 → 0xc0），结果区在 0xc0+0x40=0x100；`tcam_lkp.sync r20,r19,r15` 用 key_size=0x20（32B，256-bit）。key 由 `rdd_tcam_rule_add` 生成的 cmds 逐字段从报文抽取（`cmd->src_offset`、`cmd->size`、`cmd->tcam_offset`，`rdd_tcam_ic.c:700-719`），终止项 dst_offset=31。**预期 key 字节序/顺序**由 `rdd_tcam_rule_add` 按 `rule_key_mask` 的字段顺序放置（p217 日志 `key=c0a801ab...0a000002 3040 d43c 0800 ... 01 1104` 即该序列；最终以 p218 `e5_dump_pb` 读 PD 0xc0..0xdf 与 debugfs 打印的 key/mask 逐字节对比为准；**U** 在字段偏移是否与 `fld_data->offset`/`tcam_offset` 一一对应）。

### 20.5 p218 实验矩阵建议（每项最小单变量）

1. **P218-0（诊断先导，必需）**：force_ic=1 + 表 4 规则（`e5_tcam_table=4`），`rnr_dmem` 增加窗口 `0x1e80:0x60`、`0x1f00:0x60`（表 4/5 cmd 表）与 `0x1e00:0x20`，rule add 前后各读一次；同时 `e5_dump_pb` 读 PD `0x0c0..0x0ff`（scratch key+结果）与 `0x17c`（results[7]）、`0x1f0..0x1ff`（ctx）。判读：0x1e80 是否出现规则命令+终止项（期望非空）；发 30 帧后 results[7] 是否=0x80000000、0x1f0 是否=ctx `000100a1…`。
2. **P218-1（区分未命中 vs 命中后无出口）**：表 4 规则 `action=host`（`e5_tcam_action=1`）或 `match=3`（`etype+vport` 极宽）各 30 帧；若 `r56`/`r2` 增或 results[7] bit31=1 → 命中，问题在 0x149c 之后（另查）；若仍全 0 且 0x1e80 有命令 → 命中判定/TCAM key 或 table 4 查找失败。
3. **P218-2（cmd 表归属）**：表 5 规则同时 dump 0x1e80/0x1f00，验证"force_ic 路径固定用 0x1ae0/0x1e80"结论；若 0x1f00 有命令而 0x1e80 空/旧，证实 p217u 无效原因。
4. **P218-3（force_ic 路径 cfg 写死验证）**：对比 force_ic=1 + **表 4** 与 force_ic=1 + 表 5 的 `results[7]`/r56；若仅表 4 有反应（哪怕 trap）→ 证实 r23=0x1ae0 硬编码。
5. **P218-4（TCAM counter / 命中计数）**：如 `drv_tcam_rule_lkup`/`xrdp_m3_p217_last` 回读能拿到 counter，或 `rdd_tcam_rule_find` 返回 count；否则加 debugfs 读 counter（p217 已分配 cntr_id），确认 TCAM 硬件是否真命中。
6. **P218-5（key/priority）**：把规则 key 简化为 `match=3`、`prio=63`（最高）、`in=1`，排除 key 字节序/字段顺序/mask 错误；再逐步恢复 5 元组。

### 20.6 结论（供 lead）

- **H**：force_ic 路径可达（p208–p216 NATC hit 反证 0x18a4 必执行）；force_ic=1 时必走 0x2cb8 且 `r23=0x1ae0`（**IP_FLOW_DS，表 4**）。
- **H**：0x1b6d 是独立字节表 `RDD_FORCE_IC_IP_FLOW`（全核同址、fw 整字节判非零），p217 写值生效。
- **H**：TCAM 初始化/空 cmd 表/handler 表 0x2380 实测正常；表 4/5 的 cmd_table 分别=0x1e80/0x1f00，force_ic 路径只用 0x1e80。
- **H**：未命中时 results[7]=0 → `0x1e9c beq 0x2674` → 0x2680/0x2380/0x23a8 静默释放（与 0 出口、0 trap 吻合）；命中应 results[7]=0x80000000 → 0x1e8c→0x1ea0→0x149c（TX_FLOW 0x2200 出口处理）。
- **U（p218 首要）**：(a) 0x2cb8 循环终止指令与 `op=0x08/0x0a/0x13/0xea` 语义；(b) p217d 后 0x1e80 命令表内容与 `drv_tcam_rule_add` 写表是否正确；(c) 命中/未命中现场（results[7]/0x1f0/scratch）；(d) `drv_tcam_rule_lkup/find` 回读一致但硬件不命中是否因 prio/key/tcam_offset 格式；(e) 0x1898 `mask=0x10`/op=0xa4–0xa7 精确语义。

## 21. p218f 后追加：force_ic 选择 module4/5 的 `r12[26]`、module5 规则错配与 key 布局差异（2027-01-01）

### 21.1 结论摘要（直接回答 p218f 四问）
1. **为何 scratch key 末字节是 0x05**：force_ic 分支在 `0x18a8 movi r23,0x1ae0` 后，`0x18bc jmp 0x2cb8` 的**延迟槽** `0x18c0 ins r23,r12,1,26,4` 把 `r12` 的 bit26 插入 `r23` 的 bit4。`0x1ae0` 的 bit4=0，所以：
   - `r12[26]==0` → `r23=0x1ae0` = `TCAM_IC_MODULE_IP_FLOW_DS`（module 4，表 4，cmd_table `0x1e80`）；
   - `r12[26]==1` → `r23=0x1af0` = `TCAM_IC_MODULE_IP_FLOW_US`（module 5，表 5，cmd_table `0x1f00`）。
   p217o DMEM `0x1aa0` 实测 6 个 cfg（每 16 字节）证实：cfg[4]=`017c 01f0 1e80 00c0 0020 …`，cfg[5]=`017c 01f0 1f00 00c0 0020 …`（res=0x17c→`classification_results[7]`，ctx=0x1f0，scratch=0xc0→PD+192，key_size=0x20）。观测 key `[29]=01 [30]=11 [31]=05` 中 `[31]` 是**终止命令的 table_id**、`[29]` 是实测 `in_vport=1`，因此 fw 执行的是 **module 5（IP_FLOW_US）的 0x1f00 命令表**，而 p218f 的测试规则加在 **表 4 且 in_vport=2**，module 与 in_vport 两处都不匹配 → 命中不了是预期结果，并非“TCAM 有 bug”。
2. **ingress vport 实测是 1**：`INGRESS_PORT` handler `0x2e10`：`ext r14,r12,8,18,0`（`r12[25:18]`）→ `st.b r14,[r29]`，写出 `key[29]=01`。p218f 的 `in=2` 规则从一开始就不可能匹配（p218f 日志 `POST_DEV` 也显示 in_vport=1 侧 `if14` 在收包）。因此 **p218 测试应把规则加在 `table=5` 且 `in_vport=1`**（脚本里虽列了 `us5_in1_*` 但 run-in 未走到或仍用 in=2，待核）。
3. **key 布局差异的原因不是 fw 固定重排**：fw 的 handler 确实按命令表 `dst_offset`（循环内 `0x2cf4 ins r29,r14,6,0,0`）写 key，没有固定字段重排。见 21.2 的 handler 逐条语义。观测 key 布局 `[sport@0,dport@2,src_ip@4,dst_ip@8,4B@12,in@29,proto@30,table@31]` 只可能来自 `0x1f00` 当时实际装入的命令表，而 host 对 debugfs 规则生成的命令表布局是 `[src_ip@0,dst_ip@4,sport@8,dport@10,etype@12,in@29,proto@30,table@31]` → **0x1f00 内容与 host 认为的不一致**（或因 `shadow_cmd_table` 全局轮换/切换/删除后未重建等）。`key[12..15]=52 c9 7d 3c` 恰是测试包源 MAC `20:78:52:c9:7d:3c` 的 bytes 2..5（对应 parser `SA1_2` 偏移 146），提示 0x1f00 里的表可能来自一条带 **SRC_MAC** 字段的规则，而不是 debugfs 规则 —— 也可能是 p218f 当次 c4b1 buffer 的残留（见 21.3 的保留）。
4. **可执行下一步**：p219 首先 dump `dmem 0x1e80 0x40` 与 `0x1f00 0x40`（加完表 5 规则后、发包前），并改测 `table=5, in_vport=1`；同时把 `tcam_flow` debugfs 增规则时打印 `table->num_cmds` 与每条 `cmds[]`（或 `_rdd_tcam_swap` 后的实际 4B 编码）。

### 21.2 fw TCAM 循环与 handler 语义（静态，高置信）
- 循环 `0x2cb8–0x2e50`：`r22=[r23+4]`(cmd_table)；`r14=[r23+6]`(scratch=0xc0)；`r20=r16+r14`(key 基址=PD+192)；`r19=r20+0x40`(result=PD+256，16B)；`r28=0x2380`(handler 表)。
- 每条命令：`r27=[r22]`；`r26=(word>>15)&0x1F = (cmdid<<1)|zero`；`r15=[0x2380+r26]`（2B 代码指针）；`r14=word`；`r22+=4`；`r21=r14>>24`(src_offset)；`ins r29,?,6,0,0`（低 6 位=dst_offset，高 26 位=key 基址）；`op=0x08`(U，执行 handler)；`ext r26,r27,5,15,0` 预取下条。
- handler（地址来自 `rdd_runner_4_labels.h:63-74` 与 p217o `0x2380` dump 一致）：
  - `0x2d44` PARSER_1：延迟槽 `ld.b r14,[r21]; st.b r14,[r29]`；
  - `0x2d50` PARSER_2：`ld.h/st.h`；`0x2d5c` PARSER_4：`ld.w/st.w`；`0x2d68` PARSER_6：6B（含 `ld.d`、`ins`、`st.h`+`st.w`）；`0x2d88` PARSER_8：`ld.d/st.d`；
  - `0x2d94` PACKET：`r30=0x12+src_off`、`r15=size` → `0x2dc4` 公共段；`0x2da8` L3：`r30=[r16+161]`（parser L3 偏移）+…；`0x2db8` L4：`[r16+160]`；
  - `0x2e10` INGRESS_PORT：`ext r14,r12,8,18,0`(=`r12[25:18]`)→`st.b r14,[r29]`；
  - `0x2e1c` GEM_FLOW：`ld.b r14,[r16+337]`→`st.b r14,[r29]`（PD+337 在 resolution_context[1] 附近，U 来源）；
  - `0x2e28` SOURCE_IP：`r14=PD+8+[r16+161]`（IP 头指针），`ins r14,r29,16,0,16`，`r15=0`，`op=0xea`（U，疑 4B 拷贝）→写 `key[r29]`；
  - `0x2e50` DESTINATION_IP：同上但 `addis r14,0x18`（IP 头+16=dst IP）。
- 终止命令：`_rdd_tcam_fw_cmd_table_update`（`rdd_tcam_ic.c:300-307`）写 `SRC_OFFSET=table->id, SIZE=1, TERMINATOR=1, CMDID=0, DST_OFFSET=key_size-1`；字节序 `[src, size<<4|cmdid, 0, term<<7|dst]`（fw 为 BE 读；`(word>>15)&0x1F` 与 `cmd` 结构 `rdd_data_structures_auto.h:7098-7135` 吻合）。p217o `0x1e00` 的 `02 10 00 9f` 正是 table_id=2 的终止命令，验证格式。**终止位如何让循环退出仍未在 fw 指令里定位**（`op=0x08` 内部？U）。
- `results[7]`（`0x17c`）由 `0x2d3c st.w r22,[r16+res_offset]`（`class_result ^ hitbit`）写入；`scr_hit=readl(PD+0x110 bit31)` 是 `tcam_lkp.sync` 写在 `result+16` 的状态字，与 `results[7]` 不同；p218f 两者均 0 → 确实 miss。

### 21.3 为什么 0x1f00 的表与 host 规则不符（候选与 U）
- **H-a（最可能）**：p218f 测试时 `table=5` 的 active cmd table（0x1f00）不是刚加的 debugfs 规则生成的，而是**残留/被别的规则覆盖**：
  - `shadow_cmd_table` 是**全局静态**（`rdd_tcam_ic.c:203`），每次任何 table 的 `_rdd_tcam_fw_cmd_table_update` 都写 `shadow_cmd_table*16` 再交换；`rdd_tcam_rule_add/delete` 按字段变化重建 cmd table。若该重建/交换与 cfg 更新不是原子的，或某条路径（如 `rdd_tcam_rule_delete`、init）只改名/清表未重写，`cfg[5].cmd_table` 可能指向旧槽位。
  - 观测布局含 `src MAC 2..5 @12`，更像 **stock/默认的 TCAM 规则**（带 L2 字段）而非 debugfs 的 L3/L4 规则。p218f 的 `e5_dump_pb` c4b1 buffer 也可能是此前某次处理的残留（`scr_hit=0`；该 buffer 同时带 NATC hit 标志 `res[2]=0x80000000`，可能来自先 TCAM miss 再 NATC hit 的同一次处理，也可能是旧包）。
- **H-b**：host 把表写进了错误的 **grouped segment**（`GROUP_MWRITE_8(g, idx*4, v)` 的 `g` 与 core4 的 DMEM 映射）。但 p217o `0x1e00` 看到 table2 终止命令正确落在 core4/5/6，说明至少该槽位写对了；仍应 dump `0x1e80/0x1f00` 实证。
- **H-c**：`_rdd_tcam_field_allocate` 的 `key offsets` 与 debugfs 打印的 `dbg key` 一致（打印就是 rule key），因此不是由 host 打包差异造成——除非 `tcam_flow` debugfs 走的是**另一套**字段分配（需确认 p217 debugfs 添加规则是否就是调用 `rdd_tcam_rule_add`；`add_rc=0 drv_rc=0 idx=0`）。
- **H-d**：`r12[26]` 的真实来源：`0x17e4 ld.d r12,[r16+328]`（pd W2:W3）→ `0x1838 ins r12,r14,8,11,18` → `0x1b20 bset r12,26,-165`（前一分支 `0x1b04 br.0 mask=0x10 inv=0 → 0x1b18`）。我们实测 `r12[26]=1`（选 US）。是否是“方向/端口类型”位待确证；**若固定为 1，则表 4 的 DS 规则永远不会被 fw 在 force_ic 路径用到**。

### 21.4 p219 最小实验（建议）
1. **P219-1（最高优先，零代码）**：加规则 `table=5 in_vport=1`（其余同 p218f），发包前 `dmem 0x1f00 0x40`、`dmem 0x1e80 0x40`，并 `echo "4 1" > e5_dump_pb` 取 `scr_key`；判据：key 尾 `01 11 05`、`key[0..3]=c0a801ab/0a000002`（若与 host key 一致）、`dmem` 前 4 条 cmd 的 dst 字节 = 00/04/08/0a/0c/1d/1e，且 `results[7]` bit31=1、TCAM counter +30、`m3lan*` 不增。
2. **P219-2**：同 P219-1 但 `in_vport=1` 且只看 `scr_key` 与 `dmem` 是否一致；若仍出现 `[sport@0..]` 旧布局 → 证明 0x1f00 未被 host 更新（H-a），改由新 debugfs 打印 `cfg[5].cmd_table`、`dmem` 表头 8 个字即可锁定。
3. **P219-3**：最小字段规则（只 `in_vport=1` + `table=5`，`key` 仅 1B）→ 期望 fw key = `00…00 01 …05`（byte29=01、byte31=05）；若成立，则证明 host→fw 命令表链路正常，前述差异纯属 0x1f00 内容问题。
4. **P219-4**：读回 TCAM entry / `tcam_cnt`：在 P219-1 命中后检查 counter 是否 +30；并确认 `drv_tcam_rule_lkup` 的 SRAM 写法与 `tcam_lkp.sync` key 字节序（`host key` 是 BE 显示，fw 写 key 用 `st` 到 PD+192，比较 `dmem`/PD dump 原始字节）。
5. **P219-5**：若 P219-1 命中后仍 0 出口，则再回 §15/§16 的 `cmd=8` 尾部问题（此时才轮到 TX_FLOW/尾字段）；同时强制 `in_vport=1` 也解释了为何此前 p214/p215/p217 的 DS key 命中而 TCAM 从未命中——**force_ic=1 时 NATC 规则仍会命中（res[2]=0x80000000），容易误以为 TCAM 命中了**。

### 21.5 附：关键地址/字节
- `0x18a8` `movi r23,0x1ae0`；`0x18ac cbnz r8→0x18bc`；`0x18b0 jmp 0x29b4`(ds `movi r19,0x1be8`/`movi.lo r8,0x1d94`)；`0x18bc jmp 0x2cb8`(ds `ins r23,r12,1,26,4`/`movi.lo r24,0x18b0`)。
- cfg `0x1ae0`(module4): `017c 01f0 1e80 00c0 0020`；`0x1af0`(module5): `017c 01f0 1f00 00c0 0020`（p217o-rnr-dmem.txt）。
- p218f `ds4_in2_host_E5 c4b1`：`scr_hit=0`，`scr_key=[3040 d43c c0a801ab 0a000002 52c97d3c … 01 11 05]`，`res[2]=0x80000000`。

---

## 23. p218f 复核（TCAM 命中真的发生了）+ p220 实验矩阵（2027-01-01）

### 23.1 结论摘要
1. **p218f 的 `us5_in1_host` 规则确实命中了 TCAM**。`scr_hit=0` 与 `res[7]=00000080` 都是 host 按小端 `readl` 读大端结果的显示 bug（`port/xrdp/xrdp_m3_probe_main.c:4773`、`:4759-4760`）：实测内存 `PD+0x17c..0x17f = 80 00 00 00`，即 fw 写入的 BE `0x80000000`（`0x2d3c st.w r22,[r16+r20]`，`res_offset=0x17c`）。
2. 命中后 fw 落入 `0x1ed8–0x1f04`（`rule_based_resolution_invoke_bridge_ds` 的 hit 分支）：`0x1edc ld.w r30,[r16+380]`（=`results[7]`）→ `0x1ee0 andis r0,r30,0x80000000` 非零 → `0x1ee8 ext r28,r30,6,0,0`(=0) → `0x1efc st.h r15,[r16+342]`（idx=0）→ `0x1f00 ins r12,r15,9,0,18`（r12[26:18]=0）→ `0x1f04 jmp 0x1660`（2 ds）。
3. **但 host 规则的动作没有生效**：`us5_in1_host` 轮 `m2_reason[56]=0`、`r2=0`、`r16=0`，只有 `r41`（ip_flow_miss）+18；`m3lan0 rxP+45 / br-lan rxP+45 / txP+0` 与无命中基线轮（`ds4_in2_host`：m3lan0+54、r41+75）同型。规则 ctx（`020308a1 01020000 00c0fe00 00000000`）确在 `PD+0x1f0`（`context_offset`），字段含 no_fwd/no_fwd_action/trap_reason（与 fwd ctx 的 `000100a1…` 差 3 位），但未被消费，或消费后没有产生 flow 原因 trap。
4. **p218f 的 `us5_in1_fwd`“命中后 0 出口”尚未被证实**：该轮 E5 捕获的 buffer（c4b1）key 是背景 DNS 包（`e4380035…`），不是测试流；测试流是否命中/出口须 p220 重测。
5. 同一 buffer 里 `res[2]`（PD+0x168）= BE `0x80000000`（NATC hit，`0x2a2c` 写 `[r16+0x168]`）→ force_ic=1 下 **NATC/flow 分支仍会命中**，不能当成 TCAM 命中的证据；反之 TCAM 命中的唯一硬证据是 `results[7]`（PD+0x17c）BE bit31。

### 23.2 A 的证据链（逐条）
- **host 字节序 bug**：`xrdp_m3_probe_main.c:4773` `scr_hit = (readl(pb + 0x110) >> 31) & 1;`、`:4759-4760` `r[i] = readl(pb + 352 + i*4)`。`readl` 小端；fw 以 BE 存 `0x80000000` → 读回 `0x00000080`，bit31=0。修正：对 `pb+0x113` 用 `readb` 取 bit7，或 `be32_to_cpu(readl(...))`；`res[]` 打印需注明内存为 BE。`scratch_res` 用 `%*phN` 按内存字节序打印，故 `PD+0x110..0x113 = 80 00 00 00`。
- **fw TCAM 结果段** `/tmp/fw4.new.dis` 0x2d18–0x2d40：`0x2d1c ld.w r23,[r19+16]`(TCAM status)→`0x2d28 andis r23,0x80000000`→`0x2d2c xors r22,r23,r22`（`cfg[module].+12=0`，hit 时 r22=0x80000000）→`0x2d3c st.w r22,[r16+r20]`（r20=`[r23+0]=0x17c`）；`0x2d30 st.d r14,[r21]`/`0x2d40 st.d r14,[r21+8]` 把 TCAM result 16B 拷到 `PD+ctx_off(0x1f0)`。
- **观测**（`port/owrt-test/logs/p218f-us5_in1_host-e5detail*.txt`、`p218f-us5_in1_host-E5*.txt`）：`scratch_res[256..277]=020308a1 01020000 00c0fe00 00000000 80000000 0000`；`PD[0x1f0..0x1ff]=020308a1 01020000 00c0fe00 00000000`（= host 打印的 rule ctx）；`res0..7(LE)=…00000080…00000080` → `res[2]=res[7]=0x80000000`（BE）。
- **ctx 语义**（`port/rdpa-core/rdd/rdd_ic_common.c:36-96` `rdd_ic_result_entry_compose`→`RDD_RULE_BASED_CONTEXT_ENTRY_DTS`）：forward→`no_fwd=0`、`flow_based_forward=(forw_mode==flow)`；host→`no_fwd=1,no_fwd_action=1,trap_reason=ctx->trap_reason`；`queue=priority`、`flow_or_port= to_lan? egress_port : tx_flow`、`rule=index`。p218f `us5_in1_host` ctx 与 `us5_in1_fwd` ctx 字节差：host=`02 03 08 a1…` vs fwd=`00 01 00 a1…` → byte0 bit1、byte1 bit1、byte2 bit3 三处，分别对应 no_fwd / no_fwd_action / trap_reason=rdpa_cpu_rx_reason_flow(2)（精确位偏移未逐宏核对，U）。两 ctx 尾部常量 `…0102000000c0fe0000000000` 相同（cntr_id/policer/qos 等）。
- **计数**（`p218f-summary.txt`）：us5_in1_host：DELTA total+49 r2+0 r16+0 r41+18 r56+0；DEV m3lan0 rxP+45 txP+0、m3lan1+4、m3lan4+4、br-lan rxP+45 txP+0；BBH core0/1 ddrpd 41、core4 55、srampd=0；PKTMON test UDP Tx=212 Rx=0 rewrites=0。us5_in1_fwd：total+53 r41+53，m3lan0 rxP+27。
- **force_ic 路径里 NATC 命中**：`0x2a2c st.w r8,[r16+r15]`（r8=0x80000000，r15=`[0x1be8+0]=0x168`）写 `res[2]`；p218f/p214 的 `res[2]=0x80000000` 与之吻合。

### 23.3 B：fwd 命中→0 出口的更新判断
- p218f 的 `us5_in1_fwd` 抓包是**背景包**，所以 **“TCAM fwd 规则命中后 0 出口”仍未被直接证实**；目前被证实 0 出口的只有 §14–§16 的 **flow-cache 注入**（NATC/流表）路径。
- TCAM 命中后 fw 走的是 **rule-based 路径**（`0x1ed8–0x1f04 → 0x1660`），而不是 flow-cache 的 `cmd=8` 尾（`0x2450–0x2684`、`0x2638–0x2658`）；因此 p215 的 B1/C1/Q 等尾旋钮对 TCAM fwd 不适用，TCAM fwd 的关注点应是 `0x1660` 之后如何按 `RDD_RULE_BASED_CONTEXT_ENTRY` 出口，以及 `e5_tcam_forw_mode`（默认 1=flow，`:524-526`）。
- 若 p220 证实 TCAM fwd 命中仍 0 出口，优先二分：(a) `forw_mode=0`（pkt）对 `forw_mode=1`（flow）；(b) `to_lan=1 egress_port=2` 与 `to_lan=0 tx_flow=2`；(c) vport 映射/隔离（`egress_isolation`、lport/vport 表）。

### 23.4 为什么 host 规则动作没生效（H 排序）
- **H6（最可能）**：`0x1ed4` 的标签是 `rule_based_resolution_invoke_bridge_ds`，该消费点可能只挂在 **bridge DS 路径**；US 方向是否经过它未证实（U）。若 US 方向不消费 `results[7]`，则 TCAM 命中只“记分”而包继续走普通桥接/CPU 路径——与 `m3lan0 rxP+45`、`r41+18` 而 `r2/r56=0` 的现象一致。
- **H7**：`m2_reason[2]` 是否就是 `rdpa_cpu_rx_reason_flow(2)` 的槽位未核实（p208 时 `m2_reason[56]=udef_0` 支持“槽位=enum 值”）；若 `trap_reason` 采用的不是 2 或 fw 另有映射，也会表现为无 `r2` 增量。p220 应 dump `m2_reason[0..63]` 全表。
- **H5**：hit 分支在 `0x1efc` 把 `[r16+342]` 置为 `r15 = r28|r1`；若 `r1` 在该上下文中非 0（或 `op=0x0a` 实际重新赋了 r15），会得到非预期的 flow idx，后续解析失败。需将 `r1` 的实际值和 `0x1ef8 op=0x0a` 一并核实（U）。
- **H4**：`RDD_RULE_BASED_CONTEXT_ENTRY` 的消费需要 `[r16+348]`（resolution_context[12]）等前置字段；`0x1ed8 ld.h r14,[r16+348]` 中若为零/未初始化，可能跳过 action。

### 23.5 p220 实验矩阵（单变量，按序）
| 编号 | 变更（参数以 `p218_variant.py` 变体为准） | 预期/判据 |
|---|---|---|
| P220-0 | 修 host e5 detail 打印：`scr_hit` 按 BE、`res[]` 注明字节序（仅调试打印） | hit 轮 `scr_hit=1`，miss 轮 0 |
| P220-1 | 重跑 `us5_in1_host`：读 `PD+0x1f0` 原始 ctx + `m2_reason[0..63]` 全表 | 期望 `m2_reason[2]+30`（flow trap）；若仍 0 → H6/H7 |
| P220-2 | `us5_in1_fwd`（table5,in=1,forward），重抓 E5 测试流 buffer（勿只看 c4b1） | 期望 TCAM hit + 测试 UDP 在 10.0.0.2 Rx=30、txP 增、bbh 计数增 |
| P220-3 | 同 P220-2 但 `e5_tcam_forw_mode=0`（flow→pkt） | 期望 ictx `flow_based_forward=0`，走非 flow 出口；用于区分 flow 路径死锁 |
| P220-4 | 同 P220-1 但 `action=drop`（无 no_fwd_action） | 若命中被消费：测试 UDP 0 到达且 m3lan 不增；若仍到 m3lan0 → 未消费（H6） |
| P220-5 | 同规则换 `table=4`(DS) vs `table=5`(US) | 区分 fw 方向选择（`r12[26]`）与表号；期望仅实际方向的表命中 |
| P220-6 | 同轮 `dmem 0x1e80/0x1ec0/0x1f00/0x1f40` + `e5_dump_pb` | 验证 host cmd table 与 fw/PD key 布局一致（解 §21 矛盾） |
| P220-7 | 静态：穷举 `0x1660–0x1700` 之后到 trap/punt/出口的全部分支（含 `r14` bit11、`[r16+348]` 来源） | 产出“hit 之后缺哪个前置条件”的候选清单 |

### 23.6 附：关键位置
- host：`port/xrdp/xrdp_m3_probe_main.c:4755-4773`（`e5_dump_pb` 读法）；`:1200-1320`（p218 `tcam_flow` 添加/打印；`e5_tcam_forw_mode` 默认 1 于 `:524-526`；`e5_tcam_queue` 于 `:523`）；`:757-760`（`tcam_trap` 默认 host ictx）。
- fw：`/tmp/fw4.new.dis` 0x2cb8–0x2d44（TCAM lookup 结果段）、0x2d44–0x2e6c（handler 表）、0x1ed4–0x1f04（hit 消费/分支）、0x1660–0x16a8（hit 后续）；`0x1be8` cfg 表 = `0168 0180 00b8 0004`。
- 数据：`port/owrt-test/logs/p218f-summary.txt`、`p218f-us5_in1_host-*.txt`、`p218f-us5_in1_fwd-*.txt`、`p219-dmem-*.txt`、`p219-rnr-dmem.txt`、`p217o-rnr-dmem.txt`、`p218f-run-in.txt`。

---

## 24. 定向 fw4 控制流/数据流分析：`results[7]`（IP_FLOW TCAM）的消费链、key 布局矛盾与 p220（2027-01-01，承接 m05243）

> 只读分析，基于 `/tmp/fw4.new.dis`、`/tmp/fw4.bin`、`port/rdpa-core/rdd/rdd_data_structures_auto.h`、`rdd_runner_4_labels.h` 与 p218f/p219 日志；`U`=未证实。

### 24.1 结论速览

- **T1（4 个 `results[7]` 读取点的身份）**：`0x1db4` 在 **`0x1d94` 块**（TCAM/NATC 统一后继）；`0x1e8c` 在 **`0x1e78` 块**；`0x1edc` 在 **`0x1ed4` 块**（标签 `rule_based_resolution_invoke_bridge_ds`，DS 桥接）；`0x1fa8` 在 **`0x1fa0` 块**（`op=0x13` 之后）。四个块均无静态分支直接指向，全部是 **`op=0x04`（间接调用）/`op=0x13`（间接跳转）的推测后继**（`U`，但 5 处同构 `ins→ld.h 表→op=0x04` 已证 `op=0x04` 为表项调用）。
- **T2（`0x1d94` 的入口 = TCAM 查表例程的后继）**：`0x2cb8` 例程尾部 `0x2d38 op=0x04 rA=r8` 调用 `r8`；`r8=0x1d94` 由 `0x18b8 movi.lo r8,0x1d94` 预置（`0x18b0 jmp 0x29b4` 的延迟槽，`0x18a4–0x18bc` 是 `FORCE_IC_IP_FLOW([0x1b6d])` 公共入口）。虽然 `0x18ac cbnz r8→0x18bc` 跳过 `0x18b0`，但 0x18b0 自身为 `jmp`(2 ds)，其延迟槽 `0x18b4/0x18b8` 仍执行（`[0x1b6d]!=0` 时 `0x18bc jmp 0x2cb8` 的 2 ds 又设 `r23|=dir`、`r24=0x18b0`）。⇒ **凡走 `0x18a4`→TCAM 查表的包，查表完成后经 `op=0x04 r8 → 0x1d94`**；`[0x1b6d]==0` 时 0x18b0 直接 `jmp 0x29b4`（NATC）也带 `r8=0x1d94`。故 **0x1d94 是 IP_FLOW/NATC 共用后继**。
- **T3（`0x1e30` = TCAM 命中消费块，读 rule ctx 的 bit17=`no_fwd_action`）**：`0x1dbc bset r8,31,+29`：`results[7].bit31==1` → **`0x1e30`**。`0x1e34 ld.d r14,[r16+496]` 读 16B rule ctx（`contexts_list[112..127]`）；`0x1e48 ext r15,r14,1,17,0` = **`r14` bit17 = `RULE_BASED_CONTEXT_ENTRY_NO_FWD_ACTION`**（`rdd_data_structures_auto.h:10330-10334`：OFFSET=1、MOD8=1；`trap_reason` 在 OFFSET=2、MOD8=2、宽 3，`:10345-10351`）。p218f 规则 ctx `02 03 08 a1 01 02 00 00 00 c0 fe 00 00 00 00 00` 按该结构解码：**`no_fwd=1`（b0 bit1）、`no_fwd_action=1`（b1 bit1）、`flow_based_forward=1`（b1 bit0）、`trap_reason=2`（b2[4:2]=010）、`to_lan=1`（b4 bit0）、`flow_or_port=2`（b5）** —— 与 host 设定 `action=host / trap_reason=flow(2)` 自洽。⇒ `0x1e50 cbz.1 r15,0x2674` **不跳**（r15=1），落 `0x1e54`：`r30=0x213 → r15=0x100|r14[12:10](=0) → 0x1e6c jmp 0x2674 (ds: r30=r15+0x38=0x138)`。`0x2674 ext r8,r30,8,8,0=0x01` → `cmpi 1` → **`0x278c` 发送块**（ds `ext r20,r30,8,0,0=0x38`，`0x278c cmpi r20,0x23` 不成立 → 0x2794 构描述符→`0x28d8 dma_wr mode=2`→`jmp 0x2638`）。
- **T4（0x1e8c/0x1edc/0x1fa8 的归属）**：
  - `0x1e78` 块：`results[1].bit31→0x2674`；`results[7].bit31==1` → `0x1e90 ext r28,r30,6,0,0`（rule idx=r30[5:0]）→`0x1ea4 ld.w r8,[r4+r8]`（`r4` 指向的 host 表）→ `0x1eb4 st.h r14,[r16+342]` → **`jmp 0x149c`**（`action_pbit_to_queue_local_switching`）。入口：`0x19c8 movi.hi r24,0x1e78 → 0x19cc jmp.0 0x18a4`，即 **`0x1990–0x19f8` 这组入口（含 ingress filter 分支 `0x199c jmp.1 0x23a8`）的返回点**。
  - `0x1ed4`：标签即 `rule_based_resolution_invoke_bridge_ds`，命中 → `0x1eec..0x1f00` 写 `ctx[342]`、`r12[26:18]` → **`jmp 0x1660`**；未命中 `0x1f10 cmpi r15,3` 等→`0x2674/0x1fd8`。按命名与 stock `rdd_bridge` 语义，**该块只服务 DS 侧 bridge 解析**（`U`：是否有 US 等价块未在 fw4 找到直接标签）。
  - `0x1fa0` 块：`0x1fa4 op=0x13 rA=r19,rB=r20` 后 `0x1fa8 ld.w r30,[r16+380]`；看 `results[7]` bit31 → `0x1fc0` 表。
- **T5（key 布局矛盾）**：p219-A 的 cmd 表（DMEM `0x1f40`，以 16B `RDD_TCAM_IC_CMD_DTS` 解码）dst=[0,4,8,12,29,30,31]、cmdid=[SRC_IP(10), DST_IP(11), PARSER_4(2), PARSER_2(1), INGRESS_PORT(8), PARSER_1(0), PARSER_1(0,term)]、src_off=[0xa8,0xac,0xa4,0x9a,0x00,0xa3,0x05]，即 **host key：src@0,dst@4,spdp@8,etype@12,in@29,proto@30,table@31**；而 p218f 实测 fw scratch key（PD+0xc0）：**spdp@0,src@4,dst@8,etype@12,in@29,proto@30,table@31**。前三个 dst 互相矛盾（`[12..]` 之后一致）。**最可能**：①抓到的 `PD+0xc0` 包 buffer 并非 table5 该包（buffer 池复用/轮询时机/别的方向或别的规则残留）；②fw4 实际读取的 cmd 表不是 dump 时刻的 `0x1f40`（采集在不同时刻）；③还有更早/更晚执行的模块用同一 scratch 覆盖，且其字段顺序是 spdp 在前的另一套 cmd 表（`U`）。p219-A 的 TCAM hit 证明当前 cmd 表至少有一组可用，但 **哪一个 dst 布局与命中包对应未被同一时刻的采证闭合**。
- **T6（r41 来源未闭合，`U`）**：p218f/p219 里 `m2_reason[41](ip_flow_miss)+18` 而 `r2/r56=0`。**静态上**：`0x18a4`→`0x2cb8`→`0x1d94`→`0x1e30` 链路在 `no_fwd_action=1` 时通向 `0x278c` 发送块，按理有 BBH 提交；但实验观测既无出口也无 flow trap。两种互斥假设待 p220 判别：
  - **H9a**：US 流量未走 `0x18a4/0x1d94` 链路（`0x18a4` 被 `0x1b6d` 控制且仅有特定入口进入；US 的 `FORCE_IC_IP_FLOW` 可能未置位 / 走了 `0x1990→0x19c8→0x1e78→0x1e8c→0x149c` 这组的“bridge/local switching”路径，其结果是 `r41` 计到 CPU 或落 `0x23a8` 回收）。
  - **H9b**：走了 `0x1e30`→`0x278c`，但 `0x278c` 的 TAIL 描述符里某些字段/`r8/r9`（→`bb_msg cmd 9/8` 的 payload）不满足出口条件/被 `0x2638` 尾段回收，CPU 最终以默认 reason 41 取到包（`r41` 是 CPU 侧缺省 reason，而非 fw 显式写入）；这需要看 `0x278c` 构出的描述符与 `0x2638` 的 `r8/r9` 具体值（目前未闭合）。
  - 判别法见 24.4（E1/E2 只需 host 侧改 `no_fwd_action` / action）。

### 24.2 `0x2cb8–0x2e74` TCAM 查表例程伪码（静态推断）

```
; 入口: r23 = cfg entry (rdd_tcam_ic_cfg: [+0]res_off,[+2]ctx_off,[+4]cmd_table,[+6]scratch,[+8]keysize,[+12]invert=0)
;       r16 = pkt buf base, r12 = per-pkt ctx, r24 = 返回/继续地址
2cb8  r28 = 0x2380                       ; handler 表（BE u16 ×12, cmdid 0..11）
2cbc  r26 = ld.h [r23+4]                 ; cmd 表指针
2cc0  r14 = ld.h [r23+6]                 ; scratch offset (0xc0)
2cc4  r27 = ld.w [r26]                   ; 第 1 条命令字（BE）
2cc8  r21 = ld.b [r23+8] & ...           ; keysize→r15
2ccc  r26 = cmdid(r27)                   ; bits[19:16]（见 24.3 注）
2cd0  r20 = r16 + r14                    ; key base = PD + scratch
2cd4  r29 = r20                          ; dst 基址 = key
2cd8  r19 = r20 + 0x40                   ; result   = key + 64
2cdc  loop:
2cdc    ld.b r14 = [r26]                 ; (进入时) 取首命令，随后 r26 已 +4
2ce0    r26 += 4
2ce4    r15 = ld.h [r28 + r26_prev_cmdid*2]   ; handler 地址
2ce8    r14 = ld.w [r26]                 ; 下一条命令字（超前读）
2cec    r21 = r16 + SRC_OFFSET(旧命令 byte0)
2cf0    op=0x08 rA=r10,rB=r14            ; U：疑为间接调用 r15（或 r15/r14 参数）
2cf4    r29 = key + DST_OFFSET(旧命令 byte3[5:0])
2cf8    r26 = cmdid(r14)
2cfc    r15 = keysize (0x20)
2d00    tcam_lkp.sync r20, r19, r15      ; TCAM 查表(多字指令, 2 ds)
2d18    st.b r14,[r29]                   ; 写 1B 到 key[dst]
...
2d20    r20 = ld.h [r23+0] (res_off)     ; ctx 结果拷贝
2d24    r21 = ld.h [r23+2] (ctx_off)
2d28    r22 = ld.h [r23+12] (=0)         ; invert
2d2c    r23 = ld.w [r19+16]              ; TCAM status 词
2d30    ld.d r14 = [r19] ; st.d [ctx]    ; 16B TCAM result → ctx
2d34    r23 &= 0x80000000
2d38    r22 = r23 XOR r22
2d3c    op=0x04 rA=r8,rB=r0              ; 调用/跳到 r8 (0x1d94) ；r8 由调用者预置
2d40    st.w r22,[r16+res_off]           ; results[7] @0x17c (TCAM hit bit31)
2d44    ld.d [r19+8] → st.d [ctx+8]      ; 结果后半
2d4c    jmp 0x2cdc                       ; 循环（终止/返回：terminator 命令如何退出未静态闭合，U）
```

- handler 表（`0x2380`，cmdid）：`2d44 PARSER_1`(1B 拷贝)、`2d50 PARSER_2`、`2d5c PARSER_4`、`2d68 PARSER_6`、`2d88 PARSER_8`、`2d94 PACKET`、`2da8 L3`、`2db8 L4`、`2e10 INGRESS_PORT`（`ext r14,r12,8,18,0; st.b → key[dst]`）、`2e1c GEM_FLOW`、`2e28 SRC_IP`、`2e50 DST_IP`。枚举见 `rdd_data_structures_auto.h:8600-8613`。
- `0x2e28`（SRC_IP）：`op=0x0a(U); ld.b r14,[r16+161]; addis r14,8; ins r14,r29,16,0,16` → 把 **4 字节**从 `PD + parser_result[33] + 8` 写到 `key + DST_OFFSET`；`0x2e50`（DST_IP）同理但 `addis r14,0x18`。⇒ **handler 按 `DST_OFFSET`（命令字 byte3[5:0]）写 key，不按字段名写固定偏移**。因此 key 布局完全由 cmd 表的 dst 列决定；若实测 key 为 spdp@0，则执行时表项 dst 也是 spdp→0（即 **当时另有 dst 布局不同的 cmd 表在生效**）。
- 命令字位域（`RDD_TCAM_IC_CMD_DTS`，`rdd_data_structures_auto.h:7094-7156`）：`byte0 SRC_OFFSET`、`byte1[7:4] SIZE`、`byte1[3:0] CMDID`、`byte2 bit7 ZERO`、`byte3 bit7 TERMINATOR`、`byte3[5:0] DST_OFFSET`；实测 7 条命令逐条验证 `cmdid=byte1&0xF`、`term=byte3&0x80`（term 命令 byte0=table_id，见 `port/rdpa-core/rdd/rdd_tcam_ic.c:281-324` 注释）。

### 24.3 注：`0x2ccc` 的 `ext r26,r27,5,15,0` 与实测 cmdid 不符（`U`）

反汇编打印 `ext r26,r27,5,15,0`（bits[19:15]，值 20 等），但 7 条实测命令 **只有 bits[19:16]（byte1 低半字节）= CMDID 全部吻合**（10,11,2,1,8,0,0）。可能 0xAD 型 `ext` 的宽度编码/位序与 0xAC 型不同（0xAC/0xAD 成对，类似 0xA8/0xA9 的 ins），**待 rnr-asm/decoder 侧确认**；不影响“handler index = cmdid”结论。

### 24.4 p220 最有判别力的实验（3–4 个）

| 编号 | 改动（单变量） | 观测量 | 判别 |
|---|---|---|---|
| **E1** | US(table5, in_vport=1) 规则仅改 **`no_fwd_action`：1→0**（其余同 us5_in1_host） | `m2_reason` 各 reason、丢包/出口计数、pktmon | `0x1e30` 若执行：bit17=0 → `0x2674` with `r30=0x213` → `0x2380`（丢弃/回收，**不会**出现 r41+18）；若仍 r41+18/照旧 → **0x1e30 未执行**（H9a 成立） |
| **E2** | US 规则改 **action=forward**（`no_fwd=0`，并给 `to_lan/tx_flow` 或 `flow_based_forward` 组合） | 是否出现出口帧/BBH 计数/natc | 若仍 0 出口且 r41 不变 → `0x18a4` 链路整体未服务于 US；若出口 → 链路通，问题在 host/trap 编码（H9b） |
| **E3** | 建两条单字段规则：**A 仅 `src_ip` 匹配**、**B 仅 `sport/dport` 匹配**（同 in_vport/table），分轮测 hit | 哪条规则能命中（`%*phN` 内存序）/`m2_natc hit` | 判别 fw 实际生效的 key 布局：若 **B** 命中→ fw 用 spdp@0 的表（与 host 写的 src@0 不一致 → 说明 host 写的 cmd 表未被 fw 使用）；若 **A** 命中→ key 布局一致、p218f 的 scratch 采样是别的 buffer（H9a 的采样伪影） |
| **E4** | us5_in1_host 命中后在同一轮**导出整个 64B PD+0xc0 key + PD+0x1d4..0x1ef(res_ctx/results) + PD+0x1f0(rule ctx)**（需 host 只读补丁，lead 决定） | 各段内容是否同包自洽 | 闭合：rule ctx `no_fwd_action` 是否=1；`[r16+337]`(res_ctx[1]) 与 `r12[26:18]` 在 0x1e58 查表时的实际索引 |

> 注：如 lead 不愿在 p220 打补丁，则 **E1+E3 两个纯 host 侧单变量（改 rule 字段，不改 ko）** 即可先判 H9a/H9b 与 key 布局，成本最低。

### 24.5 本节新增未知

- `op=0x04`（call r8）/`op=0x13`（jmp r？）/`op=0x08`（call handler）/`op=0xa0`/`op=0x0a`/`op=0xea`/`op=0xeb` 的精确语义（只从同构用法推断，`U`）。
- TCAM 例程的 **终止/返回路径**（term 命令后如何退出循环并“返回”调用者）未静态闭合。
- `0x1e30` 中 `0x1e68 ld.h.alt r8,[r9+r8]` 之表（`r9` 基址）内容未知。
- US 方向是否存在 `rule_based_resolution_invoke_bridge_ds` 的对应块（未找到标签）。
- CPU 侧 reason=41 的产生点（fw4 中未检索到直接写 41 的常量；疑为 CPU 侧缺省 reason）。
- 附：`movi.hi r24,0x1e78` 的实际数值语义（若为 0x1e78<<16，则 r24 不可能是 0x1e78；疑反汇编对 movi.hi 打印有误或 r24 另作他用，`U`）。

---

## 25. §25（p220 后）：host 规则为何 r58=+30、fwd 规则为何走不到 0x278c、results[2] 归属

证据基线：`/tmp/fw4.new.dis`（与 `port/rdpa-core/rdp_subsystem/runner_fw_4.c` 同源，md5 `66f8c286645ee10ac4ce4c75f7df4383`）、
`/tmp/fw4.bin`、`port/owrt-test/logs/p220-*`、`port/xrdp/xrdp_m3_probe_main.c`、`port/xrdp/gen-src/rdd/rdd_data_structures_auto.h`、
`kernel-4.1.45/kernel-include/sdk/rdp-include/target/rdd/rdd_ic_common.c`、`rdpa_cpu_basic.h`。

> **对 §24 的更正**：§24 把 `0x278c` 称为“发送块/BB/出口”是错误的。`0x278c` 是 **CPU trap / 上送路径**
> （把 reason 写进 CPU 消息并经 `bb_msg cmd=8` 发给 `BB_ID_DISPATCHER_REORDER`，最终进入主机 CPU ring，`m2_reason[58]` 计数）。
> §25.1 给出逐条证据。P220-1 的 `r58=+30` 正是 30 个 `action=host` 包经过 `0x278c` 上送的直接结果。

### 25.1 `r58` 是什么：fw reason 编码 = `0x38 + trap_reason`，经 0x278c→0x263c→0x2650 上送

1. **fw 把 reason 写在 CPU 消息 word2 的 bits[21:16]**：`0x27c0 ins r10,r20,6,0,16`（`/tmp/fw4.new.dis` 0x27c0；
   `r10` 是 `0x2650 bb_msg r12,r14,r10` 的第三操作数）。
2. **`r20` 的来源（host 规则）**：
   - `0x1e50 cbz.1 r15,0x2674`（`0x0247e99d`）：`r15 = ctx bit17`（见 25.2）。
   - host 规则 `bit17=1` → 不跳，继续 `0x1e54..0x1e6c`：
     `0x1e60 movi r15,0x0100` + `0x1e64 ins r15,r14,3,10,0` → `r15 = 0x100 | trap_reason`（`trap_reason` 取 `r14=ctx word0` 的 bits[12:10]）；
     `0x1e6c jmp.0 0x2674`（`0x06800618` 目标 0x2674）的 2 个延迟槽在顺序地址 `0x1e70/0x1e74`：
     `0x1e70 ins r12,r8,8,11,18`、`0x1e74 addis r30,r15,0x38` → **`r30 = 0x138 + trap_reason`**（trap=flow(2) → `0x13a`）。
   - `0x2674` 公共闸：`2674 ext r8,r30,8,8,0`（取 `r30[15:8]`）；`2678 cmpi r8,0x1`；
     **`267c beq.1 0x278c`**（1 延迟槽 `0x2680 ext r20,r30,8,0,0` → `r20 = r30 & 0xff = 0x38 + trap_reason`）。
     `0x13a[15:8]=1` → 命中分支 → `r20 = 0x3a = 58`。
3. **0x278c 段**（`0x278c..0x27d0`）：`cmpi r20,0x23`（若 0x23 走 `0x28ec` 特殊分支）；常规在 `0x2794..0x27c0` 从 `[r16+336]`（resolution_context[0]）、
   `r11`、`r12` 组 CPU 消息，`0x27c0 ins r10,r20,6,0,16` 写入 reason；`0x27c8 cmpi r20,0x37`（0x37 走 0x2928 特殊分支）→ `0x27d0 jmp 0x2638`。
4. **0x2638–0x2658 上送尾段**（与 `0x263c..0x2650` 同处一行区）：
   - `0x2638 subis r11,r11,4`；
   - `0x263c movi r14,0x12`；`0x2640 ins r14,r9,8,0,6`；`0x2644 bb_msg r0,r14,r0,b14=0,b13=0,cmd=0x09`（`DISPATCHER_PD_ACK`，BB_ID=0x12=DISPATCHER_REORDER）；
   - `0x2648 ins r14,r8,10,0,6`；`0x264c ctx_sleep 0x17e4,7`；**`0x2650 bb_msg r12,r14,r10,b14=1,b13=0,cmd=0x08`**；
   - `0x2658 jmp.0 0x23ac`。
   对照 `rdd_data_structures_auto.h:8727-8760`（`RDD_BBMSG_TYPE`）：`cmd=8 = BBMSG_TYPE_RUNNER_REORDER_PD_WRITE`，
   `cmd=9 = BBMSG_TYPE_RUNNER_DISPATCHER_PD_ACK`；`rdd_data_structures_auto.h:8896`：`BB_ID_DISPATCHER_REORDER = 18 (0x12)`。
   `cmd=8 b14=1` 的 `rA=r12`（消息 word0）、`rC=r10`（消息 word2，含 reason bits[21:16]）就是写给 CPU 的 PD/消息 →
   主机收包并计入 `m2_reason[reason]`。
5. **reason 编号表**：`rdpa_cpu_basic.h:43-70`：0=oam、1=omci、**2=flow**、…、56..63=udef_0..7。
   fw 内部用 `0x38 + trap_reason`（即 56+trap）编号：trap=flow(2) → **58**（在 `rdpa_cpu_rx_reason` 表里对应 58=udef_2 的名字，
   但 host 的 `m2_reason[]` 数组直接以 fw 写出的编号 58 计数；P220-1 的 `+30` = 30 个命中包 × 1 次）。
   → **`m2_reason[56+trap_reason]`** 是 host 规则触发的通用规则：trap=0→56，trap=2→58，trap=4→60。

### 25.2 `0x1e30` 分段：fw4 只分 **host（bit17=1）** vs **非 host（bit17=0）**

0x1e30 只由 `0x1dbc bset r8,31,+29`（`r8=results[7]`，目标 `0x1dbc+29×4=0x1e30`）进入——即 **`results[7].bit31==1`** 时。
进入后（`/tmp/fw4.new.dis` 0x1e30–0x1e6c）：

| 指令 | 语义 |
|---|---|
| `1e30 ld.b r8,[0x1bf7]` | `IMAGE_4_IC_DEBUG_COUNTER_MODE`（`rdd_runner_defs_auto.h:1128`），默认 0 |
| `1e34 ld.d r14,[r16+496]` | `r14 = TCAM rule ctx word0`（PD 0x1f0：host 写入的 16B `RDD_RULE_BASED_CONTEXT_ENTRY_DTS`，由 TCAM 引擎回填到 PD 496..511），`r15 = word1` |
| `1e38 cbz r8,0x1e48` | 调试计数器关（0）→ 跳过 0x1e3c–0x1e44（读 ctx word2 的 cntr_id `[r16+504]` + `op=0xa6`） |
| `1e48 ext r15,r14,1,17,0` | **`r15 = ctx word0 bit17 = no_fwd_action`**（`rdd_ic_common.c:84-91`：forward→0；host→1；drop/none→0） |
| `1e4c ld.b r8,[r16+337]` | `res_ctx[1]` |
| `1e50 cbz.1 r15,0x2674` | **`bit17==0`（forward 或 drop）→ 跳 0x2674**；延迟槽 `1e54 movi r30,0x213` **两种情况都先执行** |
| `1e54..1e6c`（host 路径） | `movi r30,0x213`；`ins r8,r12,1,26,8`；`shli r8,r8,1`；`movi r15,0x100`；`ins r15,r14,3,10,0`（`trap_reason`）；`ld.h.alt r8,[r9+r8]`；`jmp 0x2674`，延迟槽 `1e70 ins r12,r8,8,11,18`、`1e74 addis r30,r15,0x38` → `r30=0x138+trap` |

两条路在 `0x2674` 分流：
- **host → `r30[15:8]=1` → `0x267c beq 0x278c`** → reason=0x38+trap → CPU（25.1）。P220-1 实测走通。
- **forward/drop → `r30=0x213`（[15:8]=2）→ `beq` 不成立 → `0x2680 ext r20,r30,8,0,0=0x13` → `0x2684 jmp.1 0x2380`**。

### 25.3 forward（以及 drop）在 fw4 中实际走向：`0x2380` 回收循环——既不 trap 也不发 TX

`0x2380..0x23e0`（`/tmp/fw4.new.dis`）：
```
2380 ld.w r14,[r16+328]      ; pd W2（P220-3 buf0 W2=0x449c0081）
2384 ext r8,r14,9,18,0
2388 shli r15,r8,1
238c movi r8,0xa8
2390 bclr r14,26,+5          ; 测 pd W2 bit26
2394 ld.h.alt r8,[r9+r15]
2398 jmp 0x23a8              ; 2 ds：239c ext r8,r8,8,0,0；23a0 U
23a8 ext r8,r11,10,22,0
23ac ld.b r17,[r16+336]      ; res_ctx[0]
23b0 movi r18,0x12
23b4 bclr.2 r17,7,+8         ; bit7==0 → 0x23d4
23b8 ins r17,r0,1,0,7        ; bit7←0
23bc movi r14,0x30           ; BB_ID_SBPM
23c0 movi r18,0x0
23c4 ext r15,r11,7,14,0
23c8 subs r19,r15,r1
23cc bb_msg r0,r14,r18,b14=0,b13=1,cmd=0x07   ; SBPM free（RX_SBPM_BUFFER_FREE / BH_TX_REPORT_NACK）
23d0 movi r18,0x1e
23d4 call 0x0140
23d8 st.b r17,[r16+336]
23e0 jmp 0x263c              ; 2 ds → cmd=9、ctx_sleep、cmd=8 后 jmp 0x23ac 循环
```
要点：
1. `0x263c/0x2644/0x264c/0x2650` 这一段末尾的 `cmd=8`（`REORDER_PD_WRITE`）**不是给 CPU 的 reason 上送**：
   fwd 路径里 `r10/r11/r12/r13` 一直是 `0x17e4`/`0x2380` 读出的 PD 原值（`r10..r13 = PD W0..W3`，来自 `0x17e4 ld.d r12,[r16+328]`、`ld.d r10,[r16+320]`），
   `0x23a8 ext r8,r11,10,22,0` 取的是回到 `DISPATCHER_REORDER` 的 reorder 槽号，并没有 `0x27c0` 那样的 reason 写入。
   P220-2/3 的实测正是：`r58=0`、各 NIC `rx_packets` 0 增长。
2. **fw4 全局（51 个 `bb_msg`）没有任何发往 TX 端口的消息**：
   `rdd_data_structures_auto.h:8727-8760` 列出的 `bb_msg cmd` 语义 + 各站点 dest：
   - `cmd=1`：`0x01a8`/`0x106c` → dest `0x30`（SBPM alloc）；`0x0594`/`0x05d4`/`0x0678` → `r20=0x17`（FPM alloc，见 `0x056c movi r20,0x0017`）。均**不是** `BBMSG_TYPE_BBH_TX_PACKET_DESCRIPTOR` 的 TX 用法。
   - `cmd=2/3/6/7`：FPM/SBPM、`0x17`/`0x30`；`cmd=8`：dest `0x12`（DISPATCHER_REORDER）为多；`cmd=9`：同上；`cmd=0x0b`：`REORDER_TOKEN_REQUEST`。
   - **没有 dest ∈ {`BB_ID_QM_BBHTX(28)`、`BB_ID_TX_XLMAC0_0_10G(32)`、…、`BB_ID_TX_PON_ETH_PD(46)`}** 的 `bb_msg`。
   - 12 处 `dma_wr` 也只服务 RX 缓冲/头部搬移（如 `0x25f8`、`0x2768`、`0x28d8`、`0x2918`、`0x1cb4`），没有向 TX PD/BBH-TX FIFO 的写。
3. **结论**：在本 fw4 中，**TCAM IP_FLOW 规则命中后，`action=forward` 的 ctx（`no_fwd=0, no_fwd_action=0`）不会让 fw4 把包发往任何出口**；
   它和 `action=drop` 走完全相同的 `0x1e50→0x2674(r30=0x213)→0x2380` 回收路径（差异只在 ctx 的 `no_fwd` 位，fw4 此段未读 `no_fwd` 位）。
   因此 P220-2/3 的静默丢**不是**某个结果字段/counter 配错，而是 **fw4 的 TCAM 路径没有 forward 出口**。
   这一条解释了两个 P220 现象：`r58=0`（没走 0x278c）且 0 出口（没发 TX）。
4. **`0x1e78..0x1ebc` 块（看 cfg/结果后 `jmp 0x149c`）在静态反汇编中没有入口**：
   `grep "byte 0x1e78\|byte 0x1e70"` 无分支目标，只有顺序落入（`0x1e6c jmp` 之后）；
   它可能是死代码或经未识别计算跳转（`op=0x04/0xa0`，`U`）到达。若它是“真正的 forward 出口”，需解开 `0x1e00 ffs` 表之外的另一张 dispatch 表（`U`）。
5. **`flow_based_forward`（ctx bit16）在 0x1e30–0x1e6c 没被读**：P220-3 的 ctx `000100a1`（`flow_based_forward=1`）与 P220-2 的
   `400000a1`（`tc_to_q=1`, pkt 模式）在 fw4 这一段的表现相同（都因 `no_fwd_action=0` 进 0x2380）。
   ⇒ **仅凭 host 侧 ctx 字段（to_lan/tx_flow/queue/flow_based_forward/tc_to_q）无法让 TCAM forward 走到 0x278c**；
   能进 0x278c 的唯一 ctx 条件就是 `no_fwd_action(bit17)=1`（即 `action=host`）。
6. 关于 P220-4（drop）：`rdd_ic_common.c:91-95` drop→`no_fwd=1, no_fwd_action=0`，与 fwd 一样进 0x2380 → 预期同 P220-2（静默丢 + r58=0）。

### 25.4 附：P220-3 diff 的补充（`res7_b31=0` 的路径）

P220-3 dump buf0 是 `res0..7 = 0,0,80000000,0,0,0,0,0`（`res7_b31=0`，见 `p220-P220-3-e5all.txt:6-8`），
所以 P220-3 的包在 `0x1dbc` **未**进 0x1e30，而是走 `0x1dc0`（`results[2].bit31==1`）→ `0x1dcc..0x1dfc`
（`r25 = actions|0x10000`，`ffs` → 无 action → idx 16 → 表 `0x1fc0`[16]=`0x2450` header-update）→ `0x259c`（TX_FLOW[idx=[342]&0x1ff]）…
→ 最终仍在 `0x2638/0x23ac` 回收，无出口。这说明：**无论走 0x1e30 还是 action 表，fw4 都没有 TX 出口**。
（注：buf1 的 `res7=0x80000000`/ctx 内容是更早 p210/p216 实验残留；`e5_dump_pb` 打印未清零，因此 `res2_be=80000000` 在 P220 无 NATC 安装时也可能是残留，见 25.5。）

### 25.5 `results[2]`（PD 360）含义与写入者

`r[i]` 在驱动里读 PD `+352+i*4`（`xrdp_m3_probe_main.c:4773-4774`），故 `results[2] = [r16+360]`。fw4 写它的两处：
- **NATC 命中**：`0x2a24 op=0x04`（U）→ `0x2a28 movi.hi.z r8,0x8000` → **`0x2a2c st.w r8,[r16+r15]`**
  （`r15 = [0x1be8] 低 16 位 = 0x0168 = 360`，见 `0x29b8 ld.h r15,[r19+0]`、表 0x1be8 = `0168 0180 00b8 0004`）→ 写 `results[2] = 0x80000000`（bit31=1）。
  即 `results[2].bit31` = **NATC（flow cache）命中标志**，`0x1dc0` 用它做门。
- **TCAM/表查找完成**：`0x29a0 cbnz r8→0x29b0`；`0x29a4 movi r8,0x2`；`0x29a8 ins r30,r8,8,0,8`（`r30` 原值保留 bits[8:0]）；
  `0x29ac st.w r14,[0x23b0]` → 当 `[0x23b0]==0` 时把 `results[2][15:8]=2`（`r30` 的写回在未识别链上，`U`）。
  这与 `0x1f10 ext r15,r30,8,8,0; cmpi r15,0x3`（`0x1f14`，要求 [15:8]==3）等块配合，是 fw 内部“TCAM lookup 状态码”的用法。

**残留问题（U）**：P220 没有 `m2_natc_added`（`p220-P220-3-e5all.txt:4`），但 buf0/buf1 都显示 `res2=80000000`。
最可能是 **PB 未清零导致上一轮（p210/p216 NATC 实验）数据残留**；p221 第一次 dump 前应对 PB 的 0x160..0x17f / 0x0c0..0x11f 打快照或清 0 再复测以区分。

### 25.6 F2（`actions=0x200`）映射核对 + D/F 是否真进 entry2/3

- `rdpa_ip_class_basic.h` 的 `rdpa_fc_action`：bit9 = `dslite_tunnel`。
- `port/rdpa-core/rdd/rdd_ip_class.c` 的 `_map_rdpa_to_rdd_actions`（:39-98）：ds 方向 `dslite_tunnel` → **`ACTION_ID_DEFAULT`=14**（RDD bit14=0x4000）；
  反向 `_map_rdd_to_rdpa_actions`：`ACTION_ID_DEFAULT/GRE_TUNNEL` → rdpa bit11 = **`l2gre`=0x800**。
- 实测 F2 decode = `0x800` ⇔ RDD 写入 bit14 ⇒ **F2 走 handler 表 `0x1fc0`[14] = `0x12ac`（DEFAULT/NOP 类），不是 [11]=0x0dd8（IPBITS_US）**。
  F2 不是“映射错了”，而是 **dslite 在 ds 方向被映射成 DEFAULT**，仅证明该映射；它没有进入任何 TX 路径（同 25.3）。
- handler 表 `0x1fc0`（17 项 u16，来自 p213 dmem）：`[0]=0x0c00(TRAP),[1]=0x17c4(POLICER),[2]=0x0b80(TTL),[3]=0x12b0(SPDSVC),[4]=0x0cc4(DSCP),
  [5]=0x0a30(NAT_DS),[6]=0x0bfc(GRE),[7]=0x0d3c(OPBITS_DS),[8]=0x0ec4(IPBITS_DS),[9]=0x0ffc(PPPOE),[10]=0x0ad8(NAT_US),
  [11]=0x0dd8(OPBITS_US),[12]=0x0f60(IPBITS_US),[13]=0x1038(DS_LITE),[14]=0x12ac(DEFAULT),[15]=0x1674(LLC_SNAP),[16]=0x2450(header-update)`。
  `0x1e00 ffs r8,r25` 取最低置位（`0x1df8 movi.hi r25,0x10000` 保底 bit16）→ 无 action 时必进 [16] `0x2450`。
- D（TTL，RDD bit2=0x4）→ handler[2]=`0x0b80`；F（SPDSVC 0x2000 → 注意 SPDSVC 的 RDD 位是 bit3=0x8，见 `_map_rdpa_to_rdd_actions`
  `service_queue` 无映射、`spdsvc`→`ACTION_ID_SPDSVC`=3；host 日志 decode 的 `0x2000` 是 rdpa 位而 RDD 侧是 bit3）→ handler[3]=`0x12b0`；
  两者都不改变“无 TX 出口”的结论（P220-3 即便走 action 表最后仍回到 0x2638/0x23ac 回收，且 P220-D/F 实测 0 出口、r58=0）。

### 25.7 建议的 p221 变体（≤4 个，均只改参数/单变量；若允许改代码再加 T5）

| # | 规则 | 目的 | 预期/判定 |
|---|---|---|---|
| T1 | `add table=5 match=0 in=1 action=host trap=0`（再 `trap=4`）各 10 包 | 验证 reason = `56+trap`（25.1） | 预期 `m2_reason[56]+=10`、`m2_reason[60]+=10`，包上 CPU |
| T2 | `action=drop ...`（P220-4）与 `action=host` 各 10 包，先清 PB 后再 dump | 验证 drop 与 fwd 同走 0x2380；验证 `res2` 是否残留 | 预期 drop：r58=0、0 出口、清除后 res2 不含 0x80000000（除非 NATC hit） |
| T3 | `action=host` + `forw_mode=pkt`（host 语义=flow；修 bug 前）与 `forw_mode=flow`（host 语义=pkt），各 10 包 | 排除 `forw_mode` 字段对 host 路径影响；确认 `flow_based_forward` 不改变 0x278c 可达性 | 预期两者 r58 均 +10（host 只看 bit17） |
| T4 | `action=fwd to_lan=1 egress=2 tx_flow=2 queue=161 forw_mode=pkt`（=flow ctx） | 确认 P220-3 结果可重复，且 `res7_b31`、`res2` 在清 PB 后取值 | 预期 0 出口、r58=0；若 dump 仍见 `res2=0x80000000` 而 `m2_natc_added=0`，则确认是残留 |
| T5（需写代码，只读约束下仅建议） | debugfs 旋钮 `cpu_redirect_mode`（DMEM `0x1bf9`）与 `ctx word0` bit16/bit17/bit25 独立覆盖 | 验证 `0x262c [0x1bf9]` 分支、`no_fwd` bit25、`flow_based_forward` 是否影响 fw4 路径 | 若 0x1bf9≠0 时仍无 TX，则 fw4 确实无 TX 出口 |

**若 T1-T4 全部证实 25.3**：TCAM IP_FLOW 的 forward 在 fw4 下不可行，硬件加速路线应转回 **L2 ARL 硬件桥接（p206 已验证）** 或
**NATC flow-cache 路径**（需要另解 p208/p210 的 NATC hit 无出口问题——那属于 `0x2a0c→0x2a24` 后的另一条链，本 § 不展开）。

### 25.8 本节新增未知点
- `0x2380` 段在 P220-2/3 是否真的执行到（vs 在 `0x266c..0x2684` 之前别处退出）——静态路径支持，但未用未定义指令 `op=0x04/0x50/0xa0/0xeb` 的实际语义验证；
- `0x1e78..0x1ebc → 0x149c` 块的入口：反汇编无静态来路，疑为死代码或计算跳转；若它是 fwd 出口，入口条件未知；
- `[0x23b8]`（二次 lookup 使能）与 `0x1e30` 里 `[0x1bf7]`（调试计数）在现网是否被任何 host 路径改写；
- `0x2380` 中 `ld.h.alt r8,[r9+r15]` 的表基址 `r9` 与内容（`U`）；
- `results[7]` 的写入者与 bit31 含义（P220-1 host 时=1、P220-3 buf0=0，无法从 fw4 找到写点，`U`）。

---

## 26. §26：p206 硬件桥接 vs E5 flow-cache —— L2 路径为何成功、E5 为何失败、缺什么

> 起因：§25 末结论把 TCAM IP_FLOW 的"无 TX 出口"归为 fw4 无 TX 命令。但 p206（`tx_qos_map=1`）的 **硬件 L2 桥接转发** 是 100% 走通的（`docs/plans/M8-hwaccel-p206-results.md:46-76,100`；`docs/plans/M8-hwaccel-WRAPUP.md:13,16,18`：hw 909.36/909.86/916.84 Mbps、idle 99.5%、softirq 0%、netdev rx=0）。而 reconfig 显示 4.1.45 的 L2 桥接由 **ARL hash + forwarding matrix（硬件查表直出）** 完成，**不走 fw4**。于是必须逐段对照两条路径并回答四个问题。

### 26.0 结论摘要（先读）

1. **p206 的硬件 L2 桥接一次都不进 fw4**：
   - 4.1.45 `docs/plans/M8-hwaccel-recon-stock.md:18,79-88`：L2 跨 vport 转发 = 入口 vport → 硬件 `HASH_TABLE_ARL` 查表（key=vid/mac）→ result `vport=N` + `da_match_action_fwd=1` → **按 N 从出向调度直接发出**；不经 CPU host ring，也不经 TCAM/NATC。
   - fw4 反汇编无任何 ARL/hash/bridge 查表指令：`/tmp/fw4.new.dis` 全程只有 4 处 `natc_lkp`（`0x2a0c/0x2a20/0x2a7c/0x2a88` 一带）和 4 处 `tcam_lkp`（`0x2d04` 等），**hash 查表 0 处**（§25.1 已就地 grep）。
   - 因此 p206 的转发与 `0x2450` 之后的 header_update / `bb_msg cmd=8` / `[0x1be8]` / `results[2]` / `results[7]` / `CPU_REDIRECT_MODE` **全部无关**。p206 的成功只依赖：ARL 项 + 转发矩阵/桥 hash（vport1..5）+ DS TX qos mapper（`tx_qos_map=1`）。
2. **E5 flow-cache 的"无出口"不是"fw4 没 TX 命令"**：fw4 **确实有**发帧路径 —— `0x2a2c` 写 `results[NAT_CACHE]=0x80000000` → `0x1d90..0x1e2c` 分派 → handler 表 `0x1fc0`（DMEM，17×u16 BE；`0x1fc0[0]=0x0c00` TRAP、`[1]=0x17c4`、`[2]=0x0b80`(TTL)、`[3]=0x12b0`(SPDSVC->0x2944? 见 24.1)、`[5]=0x0a30`、`[7]=0x0d3c`、`[13]=0x1038`、`[14]=0x12ac`、`[16]=0x2450` header_update）→ 汇入 **`0x266c..0x2684` 公共闸** → `0x2380..0x23e8`（PD 组装 + `bb_msg cmd=7` SBPM free）→ **`0x23a8..0x2658` 回收循环** → `0x2644 bb_msg cmd=9`（DISPATCHER_PD_ACK，dest=`0x12|(r9<<6)`）、`0x2650 bb_msg cmd=8`（RUNNER_REORDER_PD_WRITE，`b14=1,b13=0`，rA=r12/rB=`0x12|(serial<<6)`/rC=r10）。
   - 也就是说 E5 缺的不是"TX 引擎"，而是**进入 `0x2380` 之后仍无帧出**的条件/字段；并且 §25.3 的"TCAM 路径无出口"结论需修正：**TCAM IP_FLOW（res7）与 NATC（res2）共用同一套 `0x266c→0x2380→0x23a8→0x2650` 出口机制**，区别只在进入 handler 前的 `r12`(tx_flow/tx 位) 与 `r10`(queue) 来源。
3. 真正卡点重新定位到三点（按证据强弱）：
   - **(A) `0x2380..0x23e8` 对 PD W2 的依赖**：`0x2380 ld.w r14,[r16+328]`（pd W2）；`ext r8,r14,9,18,0` 取 `(lan<<8)|ingress_port` 做 `r9+2*index` 的 u16 查表（`0x2394 ld.h.alt r8,[r9+r15]`）；`0x2390 bclr r14,26,+5` 判 `pd W2.bit26`(lan)；`0x23a8 ext r8,r11,10,22,0` 取 **serial_num**（pd W1[31:22]）作 reorder id（`0x2648 ins r14,r8,10,0,6`，r14=0x12|serial<<6，bit19:10 = `serial<<6` 的 bit13:4→ 实际 `0x12 | (serial & 0x3FF)<<6`）；`0x23c4 ext r15,r11,7,14,0`（bn_num）在 `0x23c8 subs r19,r15,r1` 与 SBPM free 的 `cmd=7`（`0x23cc bb_msg ... 0x30 ...`）配合。
   - **(B) `0x266c..0x2684` 公共闸的 `r30` 语义**：`r30[15:8]` ∈ {1 → `0x278c` CPU 流程, 2 → `0x2380` 回收/出口流程}`，`r30[7:0]` 是 reason/idx（host 路径 `0x1e6c` 组 `0x138+trap` → 0x13x；NATC 顶层分派给 `r30=0x249`（`0x1d90`）或 `r30=0x213`（TCAM 走 `0x2674` 时 `0x1e54` 赋））。**P220-3/A 的 value 若 r30 不是 0x2xx 而是 0x1xx，`0x267c` 会判 `r8==1` 走 `0x278c`（CPU 消息）而非 `0x2380`** —— 这是"hit 后 r58=0 且无出口"一条可能解释（U，需动态确认）。
   - **(C) `0x278c..0x27d0` 的 CPU 消息组装**：`0x278c cmpi r20,0x23; beq 0x28ec`（reason==35=udef_3 特殊），`0x27b8 ins r10,r20,6,0,16`（r20 低码进 r10[21:16]）、`0x27bc ins r10,r0,1,0,22`（bit22=0）、`0x27c4 cmpi r20,0x37; beq 0x2928`、`0x27cc jmp 0x2638` —— 走 `0x2638..0x2650` 的 `cmd=9`+`cmd=8` 是给 **dispatcher** 的；`r10` 的 bit22 与 `0x27d4 movi r14,0x010c; ins r10,r14,9,0,7`（queue=0x44? 0x010c 9 位=0x10c→r10[15:7]）说明 `0x278c` 路径复用同一 `0x2638` 尾段发 `cmd=8`。
4. **p206 路径给 E5 的启示（硬件直出 vs fw4 出口）**：
   - L2 ARL 直出 = **硬件管线在 fw4 之前（或并行）就把包发走**，因此**想绕开 fw4 的 CPU 往返，应把转发规则放进 ARL/forwarding matrix（L2）而不是 flow-cache/TCAM 结果**。E5 的 NATC/TCAM 结果即使正确命中，也必须经 fw4 的 `0x266c→0x2380→bb_msg cmd=8` 出口，而该出口机制当前的字段/条件未打通（p214/p220 六轮皆 0 出口）。
   - 若坚持 L3/L4 flow-cache 路线，下一轮必须验证 **(A)(B)(C)**（见 26.6 p221 建议）。

### 26.1 两条路径在 4.1.45 里的定位（不是猜测，来自源码/清单）

| 路径 | 入口查表 | 结果位置 | 谁完成"发" | 证据 |
|---|---|---|---|---|
| L2 硬件桥（p206 成功） | 硬件 ARL hash（`HASH_TABLE_ARL` 1024×60-bit key） | result `vport=N` + `da_match_action_fwd=1` | **RX/TX 管线内的 ARL 结果 → 出向调度直接发送**；不经过 fw4 | `M8-hwaccel-recon-stock.md:18,79-88`；`rdd_bridge.c` 泛洪/转发矩阵；fw4 无 hash 查表 |
| L3/L4 NATC flow-cache（p208/p210/p214/p220 失败） | `0x29c0..` `natc_lkp.sync` 查 `0x1be8` 指向的 cfg（`[+0]=res=0x168`→results[2]、`[+2]=ctx=0x180`→flow_cache[0]、`[+4]=key=0xb8`） | 命中：fw 写 `results[2]=0x80000000`（`0x2a2c`），`0x2a24 op=0x04` 跳 `0x1d90`→后续；未命中：`0x2a64` 二次查 `[0x23b8]`→`0x2a90` cache fill | fw4：`0x1d94..0x2668`（handler 表 `0x1fc0`）→ **`0x266c..0x2684` → `0x2380..0x23e8` → `0x23a8..0x2658` → `0x2650 bb_msg cmd=8`**（+`0x2644 cmd=9`） | §10–§25；`/tmp/fw4.new.dis`；b157–b266 |
| L3 TCAM IP_FLOW（res7） | `0x2cb8..` `tcam_lkp`（cfg=`0x1ae0` 硬编码 IP_FLOW_DS，cmd_table=`0x1e80`） | 命中：`results[7]` bit31=1（`0x1dbc bset r8,31,+29 → 0x1e30`）；`0x1e30 ld.d r14,[r16+496]`（IP_FLOW ctx word0/1）`0x1e48 ext r15,r14,1,17,0`（bit17=`no_fwd_action` 反向位） | 同 NATC 的 fw4 出口（`0x1e50 cbz.1 r15,0x2674` → 直接进 `0x266c`，**没有 header_update/L2 头改写**），因此 TCAM 的 forward 走 fw4 而非硬件直出 | §21/§24/§25；b313 |

**关键点**：recon-stock 说"hw L2 桥 = ARL 查表直接发出"，而 fw4 只做 `natc_lkp`/`tcam_lkp`/L2 header 改写/CPU 消息 —— 所以 **p206 与 E5 是两条完全不同的数据路径**，p206 的成功不能直接证明 fw4 出口机制可用；反过来，E5 的失败也不否定 p206 路线。

### 26.2 问题 1：p214-A / D / F / F2 与 p220-3 的 fw4 控制流

以下地址为 `/tmp/fw4.new.dis`（fw4 2.4.0.168516，md5 `66f8c286645ee10ac4ce4c75f7df4383`）。

**(1) 公共前缀（每包进入 fw4 的头部）：**
- `0x186c ld.w r17,[r16+128]`：parser_result 低字（`r17` = 包解析结果，含 `lan`/`proto`/`action` 等位；`0x18a0 bset r30,+180→0x1b70`，`0x18a4 ld.b r8,[0x1b6d]` FORCE_IC_IP_FLOW 全 0 → `0x18b0 jmp 0x29b4`，2 个延迟槽 `0x18b4 movi r19,0x1be8`、`0x18b8 movi.lo r8,0x1d94`）。
- `0x29b4 bclr.1 r17,11,+89`：若 parser_result bit11==1 → `0x2b18`（U 区）；否则 `0x29b8 ld.h r15,[r19+0]`（=0x168 res_offset）、`0x29bc bset r17,5,+29`（bit5==1 → `0x2a30`？ U 区 0x2a30 是 hit 后; 需核）。
- **NATC 查表**：`0x29c0` 组 key/ctx → `0x29f4 st.w` → `0x2a0c natc_lkp.sync r14,r21`（r21=`r16+0x180`，即 flow_cache[0] 被引擎写入/读取）→ `0x2a18 ld.w r20,[r21]`（control word）→ `0x2a20 bclr r20,30,+17`（bit30=0 → miss `0x2a64`）→ 命中 `0x2a24 op=0x04`（跳 `0x1d90`？U）→ `0x2a28 movi.hi.z r8,0x8000`（r8=0x80000000）→ `0x2a2c st.w r8,[r16+r15]`（r15=0x168 → **results[2]=0x80000000**）→ `0x2a30..0x2a5c` 读 `[r16+161]` 写 `0xa8/0xac`（`0x2a3c/0x2a4c movi.hi r14,0xa8/0xac`；`op=0xeb`×2）→ `0x2a60 jmp.0 0x29c0`（0 延迟槽）。
- **`0x1d90..0x1e2c` 分派**（`0x1d94 ld.h r8,[r16+442]; 0x1d98 st.h r8,[r16+344]`；`0x1d9c ld.w r30,[r16+352]` res0 bit31==1 → `0x2674`；`0x1da8 ld.w r30,[r16+356]` res1 bit31==1 → `0x2674`；`0x1db4 ld.w r8,[r16+380]; 0x1dbc bset r8,31,+29` → res7 bit31==1 → `0x1e30`；`0x1dc0 ld.w r30,[r16+360]; 0x1dc4 beq 0x2674` res2 bit31==0 → `0x2674`；否则 flow 路径：`0x1dcc ld.b r8,[r16+408]`（flow ctx +24 = **queue**）→ `0x1dd0 ins r10,r8,9,0,7`（r10[15:7]=queue）；`0x1dd4 ld.h r8,[r16+442]`（`to_lan<<8|tx_flow`）→ `0x1dd8 ins r12,r8,8,0,18`（r12[25:18]=tx_flow）；`0x1ddc ld.h r25,[r16+406]`（ctx +22 = **actions u16 BE**）；`0x1de0 ins r8,r0,22,0,9`（r8=低9位=to_lan<<8|tx_flow）→ `0x1de4 bset.1 r25,1,-426`（actions bit1==1 → 0x1d9c?）→ `0x1d94 st.h [344]`?）；`0x1de8 movi.lo r19,0x1dec`；`0x1dec andis r0,r17,0x800000; 0x1df0 bne.1 0x2664`（parser_result bit23==1 → `0x2664 jmp.1 0x278c` **CPU 消息**）；`0x1df4 st.h r8,[r16+342]`（**=to_lan<<8|tx_flow**，即 [342]）；`0x1df8 movi.hi r25,0x0001`（r25 |= 0x10000）；`0x1dfc movi r19,0x1fc0; 0x1e00 ffs r8,r25; 0x1e04 ins r19,r8,5,0,1`（handler 表 index = ffs bit）；`0x1e10 ld.h r8,[r19]`；`0x1e14..0x1e28 op=0xa0/op=0x04`（跳转，U）；`0x1e2c jmp.0 0x266c`。
- **结论**：p214-A（idx=0x102 valid、actions=0）：`r25=0x10000` → ffs=16 → handler `0x1FC0[16]=0x2450`（`processing_header_update`：L2 头改写 + `[342]=idx` + 尾部 `0x2668 movi r20,0x002a`？）；D（actions=TTL）→ `r25=0x10004` → ffs=2 → `0x1FC0[2]=0x0B80`（`action_ttl_decrement`）；F（SPDSVC）→ `r25=0x10000|0x2000=0x12000` → ffs=17? 表长 17（0..16），若 `ffs=17` 越界读 `0x1FC0+34`（=0x1FE2，sanity `0x1fe4` 前）→ 读到 0 会怎样 U；F2（`actions=0x200` → RDD `0x800`）→ 具体见 26.5。
- **汇总**：A 与 D/F/F2 都没到 `0x2644/0x2650` 的 `bb_msg`，故 0 出口的原因一致落在 **`0x266c..0x2684` 的闸**或更早的 handler 退出。A 走 header_update（`0x2450`），已知其尾部 `0x2668 movi r20,0x2a; 0x266c bset.1 r25,3,+182`——但执行到 `0x266c` 前需过 `0x2664 jmp.1 0x278c`、`0x25b4`、`0x25ec`、`0x261c`、`0x2624`、`0x2634` 等闸（见 26.2(2)）。

**(2) `0x266c..0x2684` 公共闸 + `0x2380` 出口块：**
- `0x266c bset.1 r25,3,+182`：r25 bit3（actions bit3=RDD `ACTION_ID_SPDSVC`？）==1 → `0x2944`（SPDSVC handler）。注意 **NATC/TCAM 分派也把 `r25` 装成 `0x10000|actions` 并单独 `r25` 用于 `0x266c`**，所以 `actions bit3` 会在此改道。
- `0x2674 ext r8,r30,8,8,0`（r30[15:8]）→ `0x2678 cmpi r8,1` → `0x267c beq.1 0x278c`（**==1 走 CPU 消息**）→ `0x2680 ext r20,r30,8,0,0`（r30[7:0]）→ `0x2684 jmp.1 0x2380`（**!=1 走 0x2380 回收/出口**）。
- 因此 **只要各 handler 以 `r30=0x2xx` 收尾，`0x2380` 必被执行**；若 handler 留下 `r30` 为 0x1xx（如 host trap 路径的 0x13x），则转 `0x278c` CPU。**p214-A 的 `r30` 由谁决定**：`0x2450` 途中未改 `r30`，而 `0x1dc0` 在 flow 路径时把 `r30 = results[2]`? 不，`0x1dc0 ld.w r30,[r16+360]` 确实 **把 r30 载成 results[2] 的值（0x80000000）**，然后 `0x1dc4 beq`（bit31==1 不跳），之后 **r30 再未见改写**（`0x2450` 前 `0x1d90 movi r30,0x249` 被 0x1dc0 覆盖；此后到 `0x266c` 只有 `0x1e14` 区可能改，但那在 TCAM 侧）→ 到 `0x2674` 时 **r30=0x80000000** → `r30[15:8]=0x00` ≠1 → `0x2680 r20=r30[7:0]=0` → `jmp 0x2380`！
  - **这是一个关键的自洽点**：flow 路径（res2.b31=1）经过 `0x1dc0` 后 `r30` = results[2]（0x80000000），于是 `0x2674` 判 `[15:8]` = 0 → 走 `0x2380`（不是 `0x278c`）。而 **`0x2380` 的 `0x2390 bclr r14,26,+5`（pd W2.lan）与 `0x23a8` 的 `ext r8,r11,10,22,0`（serial_num）用的是 PD 原值**，与我们写入的 ctx fields 无关 —— 因此 **flow 路径应该能进 `0x2380`**，26.0 的 (B) 猜测（r30 不对）**对 NATC 路径不成立**（只在 TCAM 的 `0x1e50` 强赋 `r30=0x213` 时成立，而 0x213 的 [15:8]=2 → 仍走 0x2380）。→ **卡点在更后：`0x2380..0x2658` 内部**。
- **`0x2380..0x23e8`**：
  - `0x2380 ld.w r14,[r16+328]`（pd W2）→ `0x2384 ext r8,r14,9,18,0`（index=(lan<<8)|ingress_port）→ `0x2390 bclr r14,26,+5`：pd W2 bit26（lan）==0 → 跳 `0x23a4`（U 以为 `0x23A4` 是 delay slot），否则 `0x2394 ld.h.alt r8,[r9+r15]`（表基址 r9 U）→ `0x2398 jmp 0x23a8`（ds `0x239c ext r8,r8,9,0,8`、`0x23a0 op=0x50`）。
  - `0x23a8 ext r8,r11,10,22,0`（**serial_num（pd W1[31:22]）**）→ `0x23ac ld.b r17,[r16+336]`（resolution_context[0]）→ `0x23b0 movi r18,0x12` → `0x23b4 bclr.2 r17,7,+8`：若 r17 bit7==1 → `0x23b8` 的 `ins r17,r0,1,0,7`（清 bit7），`0x23bc movi r14,0x30`（BB_ID_SBPM=48），`0x23c4 ext r15,r11,7,14,0`（bn_num），`0x23c8 subs r19,r15,r1`，`0x23cc bb_msg r0,r14,r18,b14=0,b13=1,cmd=0x07`（SBPM free）→ `0x23d0 movi r18,0x1e`；若 bit7==0 → `0x23d4 call 0x0140`（`0x0140 bset r13,30; ret.yield`，延迟槽 `movi r14,0x17; bb_msg ... 0x17 ... cmd=3` = 写 FPM 计数）。
  - `0x23d8 st.b r17,[r16+336]`（回写 resolution_context[0]）→ `0x23e0 jmp 0x263c`（ds `0x23e4 movi r14,0x12`、`0x23e8 ins r12,r1,1,0,31` → 置 **r12 bit31**）。
  - 注意：`0x23a8` 的 `ext r8,r11,10,22,0` 得到的 **serial_num** 只在 `0x2648` 被用（`ins r14,r8,10,0,6` → 作为 reorder id 低 10 位）；**r8 在 0x23cc 之后也没被改**。若 `pd W1` 的 serial_num 为 0（NIC 发来的包由 RX 填写，通常非 0），reorder id=0。
- **`0x2638..0x2658`**：
  - `0x263c movi r14,0x12` → `0x2640 ins r14,r9,9,0,6`：**r9 的 bit3:0？** 不——`ins r14,r9,9,0,6` = 把 r9[8:0] 插到 r14[14:6]；r14 原=0x12（二进制 `0..0 10010`），r14[14:6] 覆盖为 r9 低 9 位。**r9 从哪来？** 上面 `0x23a8` 区未改 r9；进入 `0x2380` 前 r9 应是 **flow ctx/queue** 或 **cmd 参数**（U；`0x29a0` 区曾 `movi r8,0x2`；r9 疑似由 `0x2a24`/`op=0x04` 设置）。若不设，r9 可能是残留值。
  - `0x2644 bb_msg r0,r14,r0,b14=0,b13=0,cmd=0x09`（DISPATCHER_PD_ACK；rA=0，rB=r14=`0x12|(r9&0x1ff)<<6`，rC=0）。
  - `0x2648 ins r14,r8,10,0,6`（r14=`0x12|(serial&0x3ff)<<6`）、`0x264c ctx_sleep 0x17E4,7`（延迟槽 7）、**`0x2650 bb_msg r12,r14,r10,b14=1,b13=0,cmd=0x08`**（RUNNER_REORDER_PD_WRITE；rA=`r12`、rB=`r14`、rC=`r10`）、`0x2658 jmp 0x23ac`（**循环**：回 0x23ac 重新做 resolution_context/SBPM/free）。
  - 循环条件由 `0x23b4 bclr r17,7,+8` 驱动的 **r17 bit7** 与 `0x23d8` 写回 `[r16+336]` 决定；`0x2658` 无条件回 `0x23ac`，因此该循环的退出只能在 `0x23ac..` 内的 `bclr`/`call` 分支（`0x23b4` 若 bit7=1 直接跳过 `0x23d4 call`，其跳 `0x23b8` 后走 `0x23e0 jmp 0x263c` → 回 0x263c → **`0x2644`/`0x2650` 再发一次 cmd**，仍回 0x23ac → **死循环 / 多帧发送** U）。
  - **`0x2650` 命令中 `r12` 的 bit31（`0x23e8 ins r12,r1,1,0,31` 置 1）** 很可能是 **bb_msg 的"write PD"标志位**（recon/6856 `bb_msg` 第 1 参数 rA 是 "data word w2"；`0x2650` rA=r12 即 data word，bit31 置 1 = PD write 的 valid/type 位）。**若 r12 的 bit31 不置 1 则 dispatcher 不写/丢弃**（U，但这是 p214-A 中 header_update 路径与 NATC 路径的共性：两条都经 `0x23e8` 置位）。
- **对 p214-A 的判定**：`0x1dcc..0x1e2c` → handler 16 = `0x2450`。`0x2450` 走到 `0x259c`（`processing_header_update_length_calc`）检查 `TX_FLOW[0x102]=0x81` VALID 后继续 → 其尾部 `0x2668 movi r20,0x2a` 后 **`0x266c`**：`bset.1 r25,3,+182` 难判（p214-A 的 r25=0x10000|0 → bit3=0 → 不跳）→ `0x2674`：r30=0x80000000 → [15:8]=0 → `0x2680 r20=0` → `0x2380` → `0x23a8` 等 → 应发 `cmd=8`。**所以 p214-A 的 0 出口意味着 `0x2450` 在到 `0x266c` 前已退出**，或在 `0x2380..0x2650` 被不发出去。
  - `0x2450` 内部关键分支（`/tmp/fw4.new.dis`）：
    - `0x259c ld.h r18,[r16+342]`（=to_lan<<8|tx_flow）；`0x25ac ld.b r15,[0x2200+r18]`（TX_FLOW 表）；`0x25b4 bclr r15,7,-114`（bit7(VALID)==0 → `0x23ec`）。p214-A idx=0x102 VALID=1，通过。
    - `0x25bc subs r15,0x6e-r8`、`0x25c0 ext r20,r11,14,0,0`（pkt len）、`0x25c4 cmp r20,r15; 0x25c8 ble → 0x25d4`；`0x25cc subis r19,r23,0x12`、`0x25d0 ext r15,r11,14,0,0`；**若 pkt len > (0x6e - r8) 且 r23-0x12 ≤ len → 走 `0x25d4 subis r15,0x12; ext r18,r13,9,18,0` 是"超长/不需要 TTL"路径**。普通 ICMP 64B：len=64，r8=[r16+304]（未知，U）→ `0x6e-r8` 若 0x6e=110、r8=0（常见）→ r15=110 > 64 → `ble → 0x25d4`。
    - `0x25f8 dma_wr r14,r18,r15,mode=2,flags=0x17`：**DMA 改写 L2 头到包缓冲 `r16+r14`**（r14=r16 + l2_offset? r14 在 0x25d8–0x25e0 计算：`0x25d8 ext r18,r13,9,18,0; 0x25dc adds r18,r18,r8; 0x25e0 adds r21,r18,r19` 等；r13 为...U）。
    - `0x2604 ins r12,r1,1,0,30`（r12 bit30=1）、`0x2610 subs r19,r14,r8`、`0x2614 ld.h r14,[r16+344]`（to_lan<<8|tx_flow）、`0x261c bset r14,15,+114`（bit15(?)==1 → `0x27e4`）、`0x2620 cmpi r19,0x40; 0x2624 bmi → 0x27dc`、`0x2628 ins r11,r19,14,0,0`（packet_len 更新）、`0x262c ld.b r15,[0x1bf9]`（`CPU_REDIRECT_MODE`，当前 0）→ `0x2634 cbnz r15 → 0x2744`；r15==0 → `0x2638 subis r11,4` 进入尾部循环。
    - **`0x2634 cbnz [0x1bf9]`**：若 `CPU_REDIRECT_MODE` 读 0 → 走 `0x2638`（公用尾段）；若 p214 时板端 `0x1bf9` 非 0（host 可写但默认 0；`rdd_data_structures_auto.h:8585-8593` `RDD_CPU_REDIRECT_TYPE{NONE=0,ALL=1,FLOW=2}`），则会走 `0x2744`（带 `ctx_sleep 0x17E4,6/7` 的另一循环）→ U。
  - 另：`0x1dec andis r0,r17,0x800000; 0x1df0 bne.1 0x2664`：**parser_result bit23==1 的包直接 `0x2664 jmp 0x278c`（CPU 消息）**。若 p214-A 的 ICMP 包被 parser 置了该位（如 ICMP error/特殊 proto），就会走 CPU 消息（但 p214-A 实测 r58=0 说明没走 CPU 消息）。→ 排除。
- **对 p214-D/F 的判定**：D（TTL）→ entries[2]=0x0B80；F（SPDSVC，若 idx=3）→ `0x12B0`；这两者在 §24 前的静态里都只看到通用尾段 `0x266c/0x2674`；**而 `0x266c` 的 `r25 bit3` 闸会把任何 `actions bit3=1`（=RDD 8?）改到 `0x2944`**。p214-F 的 `actions=0x2000`（rdpa bit13=spdsvc）映射到 RDD bit?（见 26.5）若映射到 RDD **3**（`ACTION_ID_SPDSVC=3`）→ `r25=0x10008` → `r25 bit3=1` → `0x266c` 跳 `0x2944`（SPDSVC handler）→ **不是 `0x12B0`**！这是个重要的映射/路由更正：`0x266c bset r25,3` 特判的是 **RDD action bit3**，RDD action bit3 = `ACTION_ID_SPDSVC`（3）或 `ACTION_ID_...`（见 driver `rdd_action_id` 枚举，`rdd_ip_class.c:20-38`：TRAP=0,POLICER=1,TTL=2,SPDSVC=3,DSCP=4,NAT_DS=5,GRE_TUNNEL=6,OPBITS_DS=7,IPBITS_DS=8,PPPOE=9,NAT_US=10,OPBITS_US=11,IPBITS_US=12,DS_LITE=13,DEFAULT_GRE_TUNNEL=14,LLC_SNAP=15）。所以 **F（SPDSVC=rdpa bit13=0x2000）** 经 `_map_rdpa_to_rdd_actions`（`rdd_ip_class.c:39-98`）：rdpa bit13 (spdsvc) → RDD `ACTION_ID_SPDSVC`(3) → `r25=0x10008` → `0x266c` 走 `0x2944`（SPDSVC handler，`0x2944..0x2998` 含 3 个 rd_sr/op=0x12，尾部 `0x2998 ld.w r8,[0x23b0]; 0x299c st.w r14,[0x23b4]` → `0x29a0..` 回 `0x2a1c/op=0x04`；**这条链最终回 `0x29c0`（NATC 查表循环）**）→ 这也解释了 p214-F "进 entry3 都无出口"：F 实际走 `0x2944`（SPDSVC）而不是 `0x12B0`（`0x12B0` 是 `action_default`/GRE 类）。**映射细节 U，但 `0x266c` 对 bit3 的特判是确凿证据**。

### 26.3 问题 2：对比"能出帧"的路径 —— L2 桥（p206）在 fw4 里怎么把包交给 BBH_TX？

**答案：p206 根本不经 fw4 把包交给 BBH_TX；4.1.45 的 L2 桥接由硬件 ARL 查表 + 出向调度直发，fw4 只在 TCAM `invoke bridge`（`0x1ED4 rule_based_resolution_invoke_bridge_ds`）时才介入 L2 头改写。**
- 证据 1：`/tmp/fw4.new.dis` 无 `hash`/ARL 查表指令；仅有 `tcam_lkp`/`natc_lkp`；`grep -n "jmp.*0x1fc0\|0x1e80\|0x1ec0\|0x1f80"` 显示 fw4 只使用 TCAM cmd_table（`0x1e80/0x1ec0/0x1f80`）。
- 证据 2：recon-stock `M8-hwaccel-recon-stock.md:18,79-88` 的 L2 跨 vport FWD 机制描述（ARL 查表 → 按 N 直发）。
- 证据 3：p206 实测（`docs/plans/M8-hwaccel-p206-results.md:46-76,100`）：`m3lan*` rx 0、r2=0、r16=9、r41=0、Rx#=0、`various[80/81]=0`，即 **fw4 侧计数器全 0**，说明包没进 fw4 也没进 CPU host ring；输出帧的特征只剩 L2 头改写（`tx_qos_map=1` 修复的是 DS TX qos mapper）。
- **E5 少什么**：若要对标 p206，E5 必须要么（a）把 L3 规则下沉到 **ARL/forwarding matrix（L2）** 层（p206 路线），要么（b）让 fw4 的 NATC/TCAM 结果真的执行到 `0x2650 bb_msg cmd=8` 并被 dispatcher 接收。当前证据：(b) 缺的是 `0x2380..0x2658` 出口链路的某个字段/前置（`r9`、`[r16+336]`、`r12` 的 PD/queue 位等），或 `cmd=8` 的 rB/rC 语义与 dispatcher 期望不符（这需要 6858 dispatcher 的 `RUNNER_REORDER_PD_WRITE` 解码，仓库内无源码，U）。
- 另：`0x1ed4 rule_based_resolution_invoke_bridge_ds` 存在，说明 TCAM 规则 `invoke bridge` 会把包交回 **bridge 解析**（`0x1f10..0x2278` 的 bridge 转发块，含 `0x2278 mcast_repl_0_header_update`、`0x2e14` TCAM cmd 等）；若想让 L3 flow 走"bridge 硬件转发"，可在 TCAM 规则里设 `invoke bridge` + host 侧 **ARL 表项**（p206 已能写 ARL + 配置 bridge hash 的 vport 项），让转发段由 ARL 完成而 fw4 不动 DAT，这是**最接近"混合方案"的已验证组合**。

### 26.4 问题 3：p221 单变量实验建议（≤4 个参数变体 + 1 个代码建议）

| # | 变体/操作 | 目的 | 判据（明确） |
|---|---|---|---|
| A | **p206 消融**：`arl_learn=0` 但保留 `bridge_iso_map=0x3f`/`tx_qos_map=1`，重跑 LAN↔LAN：预期回退化到 CPU 桥（p206c0 基线 839 Mbps、softirq~7%） | 证明 p206 的"hw FWD"确由 ARL 项完成、非 fw4 | 若 `arl_learn=0` 掉速 → 证 ARL 是唯一出口通道；同时 dump `r2/r16/r41` 与 `pktmon` |
| B | **NATC flow 路径出口探针：把 `e5_queue` 设为一个已知会发帧的 QM 队列（如 `txflow` 对应 qptr 的 DS TX 队列 0x160/0x161/0x164），并确保 `r12[25:18]`=tx_flow 与 `TX_FLOW[idx]` 的 qptr 一致**；`e5_actions=0`，`to_lan=1`，`tx_flow=2` | 区分"出口块没执行" vs "`cmd=8` 的 queue/tx_flow 无效" | 若仍 0 出口但 `bbh_cnt` 对 **未达 TX** 计数（BBH_TX ingress）不增 → 停在 `0x2650` 之前/参数被拒；若 bbh_tx ingress 计到但 **长包被丢** → tx 侧（`tx_qos_map`/qptr）。**需 p220 已有 bbh-hw dump 作对照** |
| C | **TCAM IP_FLOW forward：`tcam rule ... action=forward to_lan=1 egress=2 tx_flow=2 queue=161`**（TCAM 规则本身，`forw_mode` 按 RDD 正确值填）且 **`e5_enable=0`**（禁用 NATC，只让 TCAM 路径生效） | 单独验证 TCAM IP_FLOW 路径（`0x1e30`）是否能出口 | 若 TCAM forward 也 0 出口而 `res7.b31=1` → 证明**两条 flow 路径共用的 fw4 出口块**是共同卡点；若 TCAM forward 能出口 → 问题在 NATC 路径的 ctx/actions 映射 |
| D | **`CPU_REDIRECT_MODE` 读值核对**：从 p220 的 e5dump 已见 `0x1bf9=0`；再新增 debugfs 打印 `[0x1be8..0x1bf0]`（cfg 表）确认 p220-3 时 `+2 context_offset` 与 `+4 key_offset` 仍是 0x180/0xb8 | 排除 `0x262c/0x2634` 因 `0x1bf9≠0` 改道 `0x2744` | 若 `0x1bf9` 实测非 0 → 修正 §26.2 判读；均为 0 则排除 |
| T5（需改代码，只读下仅建议） | debugfs 旋钮：`0x1bf9` 可写（CPU_REDIRECT_MODE）；并在 `0x2380` 出口前插"是否到达 `0x2650`"的 DMEM 计数位 | 动态确认 `0x2380..0x2650` 是否执行、`cmd=8` 是否被 dispatcher 接收 | 计数增长到 1 → 卡在 dispatcher 不认 `cmd=8`；不增长 → 卡在 `0x2380` 之前的 `r9/r17` 分支（`0x2390/0x23b4`） |

**建议优先级**：先 C（最小改动、能一刀切分"NATC ctx 问题" vs "fw4 出口问题"），再 B、A。若 C 证明 fw4 出口块对 TCAM forward 也不发帧，则 **L3 flow-cache 路线在 fw4 层面整体不可行**，应转回 p206 L2 路线（ARL + 转发矩阵）或混合：TCAM 规则只做 `trap`/`invoke bridge`，转发由 ARL 完成。

### 26.5 问题 4：F2 映射与 D/F 入口核对

- **F2 `actions=0x200` → 打印 `actions_vector_rdd=0x800`**：
  - `0x200` 是 rdpa bit9 = `rdpa_fc_act_dslite_tunnel`（`rdpa_ip_class_basic.h:40-64` 枚举：forward=0,policer1,ttl2,reserved3,dscp4,nat5,gre6,opbit7,ipbit8,dslite9,pppoe10,l2gre11,service_q12,spdsvc13,llc_snap14，若该头文件枚举顺序如此）；`0x800` 是 rdpa bit11 = `l2gre_tunnel`。
  - `rdd_ip_class.c:39-98 _map_rdpa_to_rdd_actions`（见 §13/§21）：rdpa bit9（dslite）在 **ds** 方向映射到 RDD `ACTION_ID_DEFAULT`(14)（bit14=0x4000）；`_map_rdd_to_rdpa_actions`（:100-131）反解 RDD bit14 在 **ds** 方向映射回 rdpa `l2gre_tunnel`(bit11=0x800) —— 因此 **decode 打印的 0x800 是"回写成 rdpa 编号"的结果，不是 RDD 真值**；真实 RDD `actions_vector=0x4000` → `ffs(0x10000|0x4000)=14` → `0x1FC0[14]=0x12AC`（`action_l2gre`；**0x12AC 在 `/tmp/fw4.bin` 里是 `0x000000fc` = NOP 字**，即该 action handler 在本版可能是 NOP/跳 0x12B0？`0x12B0=0x0480001a`… U）。这解释了"不是预期的 entry13（0x1038）/0x2000"。
  - → **F2 判读修正**：F2 走 entry 14（`0x12AC`），不是 RDD DS_LITE(13)；无出口与 F/F2 同类（0x12AC 起点是什么需动 /tmp/fw4.bin 读 `0x12AC` 附近的字；上一轮只读了 `0x12A0..0x12C0` 的 `jmp 0x262c`，0x12AC 本身为 NOP 字 → 可能落空/0x12B0）。
  - **`e5_dir=0` 对应方向**：从 F2 打印 0x800 可知 `e5_dir=0` 是 **DS**（因为 ds 方向 dslite→DEFAULT→回写 l2gre），与 §21 前"e5_dir=0=US"的旧假设**相反**（§13 表格曾写 `e5_dir=0=US`，此处以 F2 实测回推 ds，需核对 `xrdp_m3_m2_e5_compose` 里 `dir = e5_dir ? rdpa_dir_ds : rdpa_dir_us` 到底如何传参；若代码是 `dir = e5_dir ? us : ds` 则一致）。
- **D（TTL `actions=0x4`）**：RDD bit2 = `ACTION_ID_TTL`(2) → `ffs(0x10004)=2` → `0x1FC0[2]=0x0B80`（`action_ttl_decrement`）；**`0x0B80` 确实是 TTL handler**（`rdd_runner_4_labels.h` `action_ttl_decrement=0xB80`）；其代码（0x0B80..0x0BFC）需核是否写 `results[2]` 或跳 `0x278c`（本轮未读，U）。D 的 `to_lan=0` 使其经过 `0x259c` 的 `bclr`/`0x25ec` 分支不同：`0x25b8` 后 `TX_FLOW[idx=0x100]=0x40` **VALID=0 → 0x23EC**（drop/异常路径）→ 这就是 D 无出口的**确证原因**（D 未 prefill idx 0x100；`e5_fill_txf1=1` 只填 idx1，`0x100` 仍为 0x40 INVALID）。**D 的 0 出口与 F2 的 0 出口原因不同**：D 是 TX_FLOW VALID=0 静默走 `0x23EC`，F/F2 是 action handler（需分列）。
- **F（`actions=0x2000`，rdpa bit13=spdsvc）**：`_map_rdpa_to_rdd_actions`：spdsvc → RDD `ACTION_ID_SPDSVC`(3)（bit3=0x8）→ 与 `0x266c bset.1 r25,3,+182` 对 bit3 特判吻合 → 走 `0x2944`（SPDSVC handler，而不是 `0x12B0`）。`0x2944..` 尾部回 `0x2a04/0x2a24/0x29c0`（NATC 循环）→ 最终仍经 `0x266c/0x2674/0x2380` 或 `0x29c0` 循环 → 无出口。**"F 进 entry3=0x12B0" 的旧判读错误**：entry3=0x12B0 对应 RDD `ACTION_ID_SPDSVC`? 0x1FC0[3]=0x12B0，但 `r25 bit3` 特判走 `0x2944` 说明 **handler 表在 `0x266c` 前已被短路**；`0x12B0` 是 `action_default`/`action_spdsvc`? 需要看 0x2944 与 0x12B0 的 label 归属（`rdd_runner_4_labels.h` 中 `action_spdsvc=` 的地址是哪一个；本轮只见 b315 摘要列 `action_spdsvc=0x…` 未展开）。**建议 lead 侧用 `grep -n "spdsvc" rdd_runner_4_labels.h` 核实**。

### 26.6 本节新增未知点

1. `op=0x04`（`0x2a24`、`0x056c` 等 9 处）语义未定：若 `0x2a24` 不是"跳 0x1d90"而是别的，则 26.2(2) 的"hit 后进分派块"需重算（§21/§22 曾以 `0x2a24` 为跳转点，标 U）。
2. `r9` 在 `0x2380` 块的来源与 `0x2394 ld.h.alt r8,[r9+r15]` 查的表（可能影响 0x2390 分支/0x2398 出口）；`0x2640 ins r14,r9,9,0,6` 用的是同一个 r9 → 该值决定 `cmd=9` 的 dest（`0x12|(r9&0x1ff)<<6`）。
3. `0x2658 jmp 0x23ac` 造成的循环是否会按 `r17`/`resolution_context` 位自然退出（若不能则多发 `cmd=8`/卡死，与实测 0 帧矛盾 → 说明执行未到 0x2658）。
4. `0x1ED4/0x1F10..0x2278` bridge 转发块与 `0x1660/0x149c` 的入口条件（无静态来路，可能靠计算跳转 `op=0x04`/`0xa0`）；若它是 L2 硬件转发在 fw4 内的对应体，则 E5 可通过 TCAM `invoke bridge` 走它——需动态确认。
5. `CPU_REDIRECT_MODE`（0x1bf9）在 p214/p220 每轮的实际值（p218f 曾读 0，p220 未见重读）；`0x2634` 分支是否被误触发。
6. `e5_dir` 与方向的真实对应（F2 反推 `e5_dir=0` 为 DS，与 §13 表格的 US 相反，需对 `xrdp_m3_m2_e5_compose` 传参核实）。
7. `0x1FC0` handler 表项 16 项（0x1fc0..0x1fe0）+ sanity `0x1fe4` 的含义：`0x2944`（SPDSVC）是否在表内、`0x12AC` 是否 NOP 落空。
