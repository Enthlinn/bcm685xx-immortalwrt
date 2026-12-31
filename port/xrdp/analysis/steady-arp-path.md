# M7 稳态 ARP/广播绕过分析：为什么 LPORT 后全部进 q268，以及可否强制走 q256

- 任务：task-87（`m7-steady-arp-path`）；分析范围：仅离线只读 `/home/enthlinn/BGW320` 源码与已有日志；未上板、未改 `main.c`/ko、未构建/烧写。
- 代码版本：当前 `port/xrdp/xrdp_m3_probe_main.c`（p126/p128 冻结 ko 对应的源码）；历史实测见 `port/owrt-test/logs/p118*`、`p122*`、`p124*`、`p125*`、`p125c*`、`p127*`、`p128*`。
- 标签：【事实】= 源码或日志直接证实；【强推断】= 多条证据闭合但未直接读固件/硬件语义；【未证】= 机制候选，不能当结论。

## 0. 结论先行

1. 【事实】**稳态 host ARP（广播）/未知单播/多播在 LPORT（XLMAC/PHY）成功 bring-up 后走的是桥 flood→CPU copy→`q268 (QM_QUEUE_CPU_RX_COPY_NORMAL)`，不是任何 host 可配的 trap 队列。** 现有探针可调项全部不能把它改到 `q256 (QM_QUEUE_CPU_RX)`：
   - `tcam_trap=1/2`（ARP ethertype/vport 规则，p118/p122/p124/p125/p125c）已装、命中计数增长，稳态仍无 RX#/ring3/ring4，q268 增长；
   - `include_mcast=1`、`forw_mode=pkt`（p124/p125 构建）仍阴性；
   - `tcam_icmp`（IPv4/ICMP 规则）与 `context_cfg=1` 未改变结论；
   - `ing_filter_mask=0x1000/action=0x1000`（ARP bit12→reason 34）p128 寄存器写入/回读正确，但 LPORT 后 host 20 ARP+10 ping 无任何 RX#/rx4/reason34；
   - `vport_sa_lookup=0` p127、`vport_da_lookup`/`vport_sa_lookup` 及 bridge hash 重写（p110-a/p127）只在 LPORT 前首帧看到 reason 16/17 进 ring3，LPORT 后仍 q268。
2. 【事实】**LPORT 完成前后是路径分水岭。** p118/p122/p124/p125/p125c/p127/p128 的所有 RX#（reason 16 `UNKNOWN_SA` 或 reason 17 `UNKNOWN_DA`）都发生在 XLMAC/PHY bring-up 完成之前（最早只有 1–2 帧 IPv6 RS/ARP/IPv4）；LPORT done 之后 host ARP/ICMP 全无新 RX#，q268 持续增加。
3. 【事实】**stock 的 q268 是正常工作的队列，不是探针专属错误队列。** p98 stock 在 host 24 ARP/6 reply 后 `q268 valid=0/0`、DQM `tokens=0x128 pushed=0x5ed popped=0x5ed`（完全均衡），copy_pd[2/3] 为旧 buffer；探针 p126/p128 的 q268 `pushed=384 popped=7 queued=377`、copy_pd[2]/[3] valid=1 冻结，t13/t14 不排空。故**根因不是“ARP 选错队列”，而是探针运行态没有消费 q268（t13/t14/VIQ 链）**；LPORT 后流量进入正常 flood copy 路径，暴露了这个既有缺口。
4. 【事实/强推断】源码内**没有**任何 host API、XRDP 属性或 probe 参数可以把桥 flood/unknown-DA 的 CPU copy 队列从 q268 改到 q256，也不能关闭 flood-to-CPU 后用 trap 取代（见 §2）。`rdd_bridge_flooding_cfg`/`rdd_us_unknown_da_flooding_bridge_port_cfg` 在本目标 PON_6858 树是 no-op stub。
5. 【未证候选，唯一新增可测方向】`RDD_CPU_REDIRECT_MODE`（runner image4 offset `0x1bf9`，stock `CONFIG_CPU_REDIRECT_MODE_SUPPORT` 已编入）：mode=1（ALL）/2（FLOW）可能让未命中/flow 报文以 `CPU_RX_REASON_CPU_REDIRECT=55` 直接送 CPU ring，绕过 q268。probe 尚未写该字节、未实测；给出最小实验矩阵见 §4。若 mode=1/2 仍阴性，则必须修 t13/t14 或改用 CPU_RX 路由，探针现有参数面内不可行。

## 1. LPORT 前后实测对照（事实）

| 日志 | probe 参数/写入 | LPORT 前 | LPORT 后（host ARP/ICMP） | q268/ring 结果 |
|---|---|---|---|---|
| p118 (`p118-run-console.txt`,`p118-insmod-console.txt`) | `stage=3 enable_writes=1 ring34=1 tcam_trap=2 def_flow=1`；t=1208.37 装 4 条 ARP-vport TCAM，t=1208.64-717 `mac_dev_enable`，t=1237.39 LPORT done | t=1212.67 仅 RX#1 IPv6 RS reason=16 (`rx3 ... ring=3`) | 0 新 RX#/0 reply | q268 增；tcam hit256=202（p118-tcampeek-run.txt:8-25） |
| p122 (`board-p122-insmod.txt:296-308`, `p122-run-console.txt`) | TCAM 4 条 ctx 含 `include_mcast=1`（word2=`00b0fe00/00d0fe00/00f0fe00/0110fe00`），t=171.69-171.91；LPORT start 171.951→200.843 | t=171.693 RX#1 ARP reason=16、t=171.786 RX#2 IPv4 unicast reason=16（均早于规则/LPORT） | host 540 ARP 无新 RX# | q268 增；stage3 `pushed=277 popped=13 queued=264` |
| p124 (`p124-run-console.txt:376-794`) | `tcam_trap=2 include_mcast=1 forw_mode=pkt`，4 条 ARP 规则在 t=378.67-794 装好；LPORT t=378.834→407.854 | t=382.96/383.10 仅 2 帧 IPv6 RS reason=16 | host 193 ARP 无新 RX#/reply | q268 `pushed=534 popped=25 queued=509`；规则命中但无 RX# |
| p127 (`p127-summary.txt`) | `vport_sa_lookup=0`，bridge hash ext `0x35→0x15` | LPORT done 前 2 帧 IPv6 RS reason=17 (`UNKNOWN_DA`) 进 ring3 | 20 ARP+10 ping 全无 RX#/reply | q268 `total=311 DQM pushed=316 popped=7`；`various[84]=304 BRIDGE_FLOODING` |
| p128 (`p128-summary.txt`,`p128-insmod-console.txt:259,286-287,382,385,666`,`p128-diag-and-irq.txt:360,387-388,483,486,767,1150`) | `ing_filter_mask=0x1000 ing_filter_action=0x1000`：t=160.611 写入并回读 `rb_enable=0x1000 rb_action=0x1000 cpu_bypass=0`，vport1..5 `ing_profile=0` | t=165.21/165.35 仅 2 帧 IPv6 RS reason=16 进 ring3 | t=190.054 LPORT done 后 host 20 ARP+10 ping：0 新 RX#/0 rx4/0 reason34/0 auto-reply | q268 `total=379 pushed=384 popped=7 queued=377`；copy_pd[2/3] valid 60B ARP iport2 |
| p98 stock oracle (`p98stock-stockprobe.txt:23-26`) | stock 全量固件；host 24 ARP/6 reply | — | ARP 正常轮询（ITER7-12 `SENDARP_RC=0 LEN=6 MAC=20-78-52-C9-7D-3C`） | q268 `valid=0/0 pushed=0x5ed popped=0x5ed`；DQM 均衡 |

### 1.1 对“LPORT 切换”的解释边界

- 【事实】`run_stage3()` 顺序为 `data_path_init()`→`xrdp_m3_enable_cpu_queues()`（冗余，见下）→token credits→`run_m3_rx()`（建 ring/IRQ/tables/bridge hash/ing filter）→`xrdp_m3_tcam_setup()`（tcam_trap 非 post）→`xrdp_m3_lport_bringup()`（`main.c:6438-6538`；lport 内 `mac_driver_init`/`mac_dev_enable`/PHY/link_cfg/`mac_dev_pause_set`）。
- 【强推断】LPORT bring-up 打开了 XLMAC/桥端口转发状态后，host 帧不再走早期的 unknown-SA/DA trap（可能是端口尚未 ready 时的保守 trap 分支），而被桥 flood 路径复制到 CPU copy 队列 q268。具体微码分支未在源码中（image4 无 flood 标签），故只能确认“LPORT 完成”这个时间相关性，不能声称已证明 XLMAC 某寄存器就是开关。
- 【已排除的“探针忘开 q268”解释】`xrdp_m3_enable_cpu_queues()`（`main.c:368-380`）默认不调用（`qenable=0`）；但 stock 与 probe 的 `rdd_init.c:1015-1017` 初始化路径本身已调用 `rdd_set_queue_enable` 使能 q256/q267/q268，且 p128 diag 显示 `q268 cfg enable=1`。故 `qenable=0` 不是根因。

## 2. 为什么现有 trap/过滤/查找开关都不能改变稳态队列（源码核对）

### 2.1 bridge/flow/ingress_filter 的队列来源

- `port/xrdp/gen-src/rdd/rdd_bridge.c:91-110 rdd_bridge_ports_init()`：所有 vport 默认 `sa_lookup_en=1, sa_lookup_miss_action=ACTION_TRAP(1), da_lookup_en=1, da_lookup_miss_action=ACTION_TRAP(1), ingress_filter_profile=0x3f`。probe 的 `xrdp_m3_init_flow_vport()` 只是复写这些默认值（`main.c:2581-2738`）。
- `rdd_bridge.c:172-219` 的 hash context 只编码：`sa_en/da_en/sa_miss/da_miss/bridge_method/agg/ingress_filter_profile/isolation`；没有 flood 目标队列字段。
- `RDD_VPORT_CFG_ENTRY_DTS`（`rdd_data_structures_auto.h:7487-7533`）只有 `flow_control_unknown_da/broadcast/multicast/all_traffic`（BBH 流控）与 `ls_fc_cfg`（WLAN local switching flow cache），均不是 CPU 队列选择；override 这些字段不会把帧送去 q256。
- ingress_filter：`rdd_ingress_filter.c:34-79` 把 `INGRESS_FILTER_ETYPE_ARP(12)` 映射到 `CPU_RX_REASON_ETYPE_ARP(34)`；profile enable/action 表在 image4 `0x1700`，probe p128 写入 `0x1000/0x1000` 并读回正确，vport profile=0 也正确；但 p128 LPORT 后无 reason34/无 RX#。结合 p127/p128，即使过滤器/TCAM 在分类链中生效，稳态 ARP 也没有走 CPU_RX trap 出队，而是走 q268 copy；或 flood copy 覆盖了 trap 结果。
- `rdd_init.c:1075` 分类链注释：1 Ingress Filter → 2 Ingress flow classifier（TCAM FLOW_US）→ 3 QoS → 4 tunnel → 5 NATC → 6 IPTV；bridge/module init 中 `bridge_module_ds.lkps_ready=0, us/ls.lkps_ready=1`，`bridge_module_ls` 注释 `context_offset used for flooding in case of DA miss, in which case we can't go to local switching path`（`rdd_init.c:1200-1276`，本树摘要）。host 未编程 flood vector，但 flood 是桥微码内建路径。

### 2.2 TCAM ARP trap 为什么命中计数增长却无 RX#

- probe `xrdp_m3_tcam_add_rule()`（`main.c:392-508`）装规则、`rdd_tcam_rule_add`/`drv_tcam_rule_add` 后读回 `ctx_match=1`；p118 `tcampeek` 显示 `hit256=202`、entry0..3 key/vport 配对、ctx `include_mcast` 正确（p122/p124 均含 `0x100000`）。
- 现 probe 已补 `ictx.include_mcast` 与 `forw_mode=pkt`；stock 仅在 `rdpa_ingress_class_ex.c:175-182` `include_mcast` 时调用 `rdd_ic_mcast_enable(1)`，probe `tcam_setup` 已有全局 `rdd_ic_mcast_enable(1)`。即使如此，p122/p124 仍无 ring3/4 新帧。
- probe 未像 stock 一样在 `rdpa_ic_rdd_rule_add()` 后调用 `rdpa_ic_rdd_context_cfg()`→`rdpa_ic_rdd_port_action_cfg()`（`rdpa_ingress_class_ex.c:427-578`），但该路径对 US transparent VLAN 仅写软件 `ic_contexts[]`/可选 NATC；当前 probe 已加 `context_cfg` 参数（`main.c:268-270`）可测，但 p125 系列仍未观察到 ring3/4。故不能把它当作“缺一个 host API 就能生效”的已证补救。
- 【结论】TCAM 硬件查找/命中确实发生，但在 LPORT 后的稳态广播流量上，结果没有生成 ring3/ring4 的 RX descriptor；与 p127/p128 一同说明这是**队列/微码分支覆盖问题**，不是规则字段或 include_mcast 写错。

### 2.3 为什么不能把广播/未知 DA 从 q268 改到 q256

- 全树 grep：`CPU_RX_COPY_NORMAL/EXCLUSIVE` 仅出现在 `rdd_init.c`/`data_path_init.c` QM 初始化和枚举，没有 host 配置 API。
- XRDP `rdpa_bridge_ex.c:68-149` 只有 `bridge_set_fw_elig_ex`（更新隔离/转发向量）和 ARL add/delete；`rdpa_port_ex.c:1235-1291` 的 `port_flow_control_cfg_ex` 只改 BBH 流控位；`rdpa_ingress_class_ex.c` 的 flow/context_cfg 只影响 TCAM 分类结果。
- 本目标 PON_6858 的 `rdd_stubs.h:43-50` 把 `rdd_bridge_flooding_cfg`、`rdd_us_unknown_da_flooding_bridge_port_cfg`、`rdd_forwarding_matrix_cfg`、`rdd_local_switching_filters_cfg` 全部实现为 no-op；旧 BCM96838 的 `rdpa_system_hw_cfg.c:463-468` 调用在 6858 不会生效。没有可写寄存器/表来关闭 LAN→CPU flood copy。
- bridge flood 目标 CPU 队列名 `RDD_CPU_VPORT_FLOOD=16` 仅见 `rdd_runner_proj_defs.h:61-80` 定义与 `RDD_CPU_VPORT_MASK`，源码无消费者/配置入口；`RDD_VPORT_TO_CPU_OBJ` 映射的是普通 vport→CPU_OBJ，不等于 flood 目标队列；stock 的 p98 均衡排空说明差异在消费端。

## 3. q268 与 t13/t14 现状（与 task-86 衔接）

- q268 是 QM `CPU_RX_COPY_NORMAL`（`rdd_data_structures_auto.h:7769-7770`）；后续消费需要 runner image1 `t13`（`CPU_RX_COPY_FIFO_READ`）/`t14`（`UPDATE_FIFO`）+ VIQ28 dispatcher。
- p128/p126 的 q268 DQM `pushed=384 popped=7`、`tokens=293`，`copy_pd[2]/[3]` valid 冻结，`VIQ28 credit=20`；stock p98 同队列 `pushed=0x5ed popped=0x5ed`。故探针运行态 q268 消费链（t13/t14/VIQ）停摆是**并行存在的独立问题**。
- `port/xrdp/analysis/rnr-context.md` 已确认 t13/t14 pre-enable context 真值正确（`0x13f01480/0x13d00400/0x0d940000` 与 `0x16c0/0xd9/0x0d5c0000`），t13/t14 并非未初始化；`0x1064/0x10D8` 是固件 WAIT 的 PC 不是表地址。不能把根因归为“queue 未开启”。

## 4. 最小可验证实验：CPU redirect mode（唯一新增方向，尚未实测）

### 4.1 源码依据

- `RDD_CPU_REDIRECT_MODE_ADDRESS_ARR` 对 runner core ≥4 指向 image4 `0x1bf9`（`port/xrdp/gen-src/rdd/rdd_data_structures_auto.c:4331-4348`；`rdd_runner_defs_auto.h:1134`）。
- 写宏 `RDD_CPU_REDIRECT_MODE_ENTRY_MODE_WRITE_G(v, RDD_CPU_REDIRECT_MODE_ADDRESS_ARR, 0)`（`rdd_data_structures_auto.h:7007-7014`）；`_rdd_i_write()` 对 addr_arr 中有效项循环写（`vendor/broadcom-sdk/rdp/projects/PON_6858/target/rdd/rdd_platform.h:207-235`），与 probe 已成功使用的 `rdd_ic_mcast_enable()` 同机制。
- 值枚举：`CPU_REDIRECT_TYPE_NONE=0`、`ALL=1`、`FLOW=2`（`rdd_data_structures_auto.h:8585-8592`）；driver 映射 `rdpa_system_ex.c:115-158` 写同一表；`rdpa_system.c:585` 属性 `rx_cpu_redirect` 文本 `disable/trap_all/trap_flows`；`rdpa_gpl/rdpa_system.h:85-88`：`all`=重定向所有包到 CPU，`trap_flows`=flows action=trap 在包修改后送 CPU。
- CPU 收到重定向包时 reason=`CPU_RX_REASON_CPU_REDIRECT=55`；只有 reason=55 会解析扩展字段 `egress_queue/wan_flow`（`rdpa_cpu_ex.c:1914-1950`；`rdp_cpu_ring_inline.h:303-423`）。probe 的 reason→TC 表未显式列 55，因此默认 TC0；`ring34=1` 时 TC0→ring3，预期 `r34` 线程打印 `RX#`（`main.c:2120-2175`）。

### 4.2 建议补丁（仅 probe，测试用；本次任务未改）

在 `port/xrdp/xrdp_m3_probe_main.c` 增加模块参数并在 `data_path_init()` 后、`run_m3_rx()` 前写入：

```c
static int cpu_redirect_mode = -1;  /* -1=off, 0=disable, 1=all, 2=trap_flows */
module_param(cpu_redirect_mode, int, 0444);
MODULE_PARM_DESC(cpu_redirect_mode, "Stage3 RDD CPU redirect mode: -1=off,0=disable,1=all,2=trap_flows");

static void xrdp_m3_cpu_redirect_apply(void) {
    u8 v, rb = 0xff;
    if (cpu_redirect_mode < 0) return;
    v = (u8)cpu_redirect_mode;
    RDD_CPU_REDIRECT_MODE_ENTRY_MODE_WRITE_G(v, RDD_CPU_REDIRECT_MODE_ADDRESS_ARR, 0);
    RDD_CPU_REDIRECT_MODE_ENTRY_MODE_READ_G(rb, RDD_CPU_REDIRECT_MODE_ADDRESS_ARR, 0);
    pr_info("xrdp_m3: cpu_redirect_mode write=%u readback=%u\n", v, rb);
}
```

调用点放在 `run_stage3()` 的 `data_path_init()` 返回后（`main.c:6447-6460` 附近，`xrdp_m3_enable_cpu_queues()` 前后均可；不要早于 `data_path_init`，否则表被初始化覆盖）。也可以先用现有源码树编写小模块测试，但本次未构建。

### 4.3 测试矩阵与每步预期

固定其余参数为 p128 稳定基线：`stage=3 enable_writes=1 lport_ports=0xf ring34=1 qenable=0 tcam_trap=0 def_flow=1 def_flow_action=2 ing_filter_mask=0`（先关闭 TCAM/ing_filter，避免混淆），host 10–20 次 ARP 后观察 `irqs`/RX#/reason/q256/q268/DQM。

| 步骤 | `cpu_redirect_mode` | 关键读回/观察 | 预期（若假设成立） | 若阴性的含义 |
|---|---:|---|---|---|
| A | 0 | `readback=0`；基线 host ARP | 无新 RX#，q268 增长（复现 p128） | 基线确认 |
| B | 2 (FLOW) | `readback=2`；先 `def_flow=1 action=2` 写 5 条 LAN RX_FLOW（host/trap_reason2）再打 ARP | 出现新 `RX#` 且 `reason=55`，落 ring3（TC0）；q268 增量为 0 或明显下降；检查 `rx3 ... ring=3` | 说明 FLOW 重定向不覆盖 ARP 广播/未知 DA，或仅对已有 flow 生效 |
| C | 1 (ALL) | `readback=1`；host ARP + 广播 | 所有入站包 reason=55 进 CPU ring3；若仍无 RX#/q268 继续增长，则 redirect mode 未拦到桥 flood，或仍需先修 ring/t13 | 直接否定 CPU redirect 作为旁路 |
| D | 2 + `tcam_trap=2` + `include_mcast=1` | TCAM 4 条 ARP-vport | 若 B 有效，应出现 reason=55 而非 reason=2；若 B 无效，本步也不应期待 | 区分 TCAM 结果与 redirect 的优先级 |
| E | 复位 0 | `readback=0` | 恢复 p128 行为 | 确认无残留 |

注意：mode=1 可能影响该板上所有入站端口，测试时仅接测试 host/minimal link；若板上有管理/串口链路，先确认只作用于数据通路。若 B/C 仍阴性，结论就是：**在探针现有配置面及可预见的 bridge/ingress_filter/TCAM 写面上，无法绕过 q268；必须让 t13/t14/VIQ28 消费 q268，或在硬件/固件层改变 flood copy 目标（不在当前 XRDP host API 内）**。

## 5. 报告边界与未解项

- 【事实】本报告未上板，所有 p118/p122/p124/p125/p125c/p127/p128/p98 结论来自已有日志；新增 CPU redirect 实验为未验证建议。
- 【未解】LPORT 内部究竟哪个 XLMAC/桥状态位把流量从 trap 切到 flood copy，源码树无微码实现，未证明；【未解】t13/t14 在探针中为何不排空（rnr-context 已排除 context 写错/地址错，仍需 RNR ISA/固件 trace）。
- 【参考】M7 总状态见 `port/xrdp/analysis/m7-final-status.md`；TCAM 见 `trap-result-audit.md`；ing_filter 见 `ingfilter-audit.md`；RNR context 见 `rnr-context.md`。
