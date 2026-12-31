# task-76：M7 ARP TCAM trap 未触发与 ARL flush 恒 0 分析

范围：只读源码/日志；目标是为下一步探针验证 `tx_auto_reply` 找出一条稳定把 host ARP 送到 CPU RX（优先 TCAM reason=2 → TC0 → ring3）的最小方案。
关联：`port/xrdp/analysis/bypass-analysis.md`、`rxcopy-analysis.md`、`rx-stall-rootcause.md`、`trap-window.md`；日志 `port/owrt-test/logs/p118-*`、`p119-*`、`p91-*`。

## 0. 结论先行

1. **p118 的 TCAM 规则并非“没查到”。** `p118-tcampeek-run.txt:11` 显示 `srch256=1538 hit256=202`，说明 256-bit TCAM 查找发生并对 ARP 规则产生了 202 次命中；但 4 条规则的结果上下文 `ctx word2` 的 `include_mcast` 位全为 0（`p118-run-console.txt:48-51`，`p118-tcampeek-run.txt:15,18,21,24`）。
2. **最可能根因：probe 没给规则上下文置 `include_mcast=1`。** probe 在 `xrdp_m3_tcam_add_rule()` 里 `memset(&ictx,0)` 后只设 `action=host/trap_reason=flow/policer=-1/forw_mode=flow`（`port/xrdp/xrdp_m3_probe_main.c:385-390`），没有设置 `ictx.include_mcast`；虽然 `xrdp_m3_tcam_setup()` 调用了全局 `rdd_ic_mcast_enable(1)`（`main.c:466-468`），但 stock 只有在存在 `context->include_mcast` 的规则时才打开全局开关并写 context 位（`port/rdpa-core/rdpa/rdpa_ingress_class_ex.c:175-178,215-219`；`port/xrdp/gen-src/rdd/rdd_ic_common.c:63`）。ARP 广播属于 multicast/broadcast，规则命中但结果不作用于 mcast，帧继续走 bridge 泛洪 copy → q268。
3. **最小 ring3 方案（需一行 port/xrdp 探针改动）**：在 `xrdp_m3_tcam_add_rule()` 的 `ictx.is_vlan_action = 0;`（`main.c:390`）后加 `ictx.include_mcast = 1;`，先用 `tcam_trap=1`（仅 ethertype 0x0806，避免 ingress_port 变量）验证。成功判据：ctx word2 增加 bit20（`0x00100000`），ARP 出现新 `RX#` 且 `reason=2`（flow）在 ring3（`rx3 packet seq=… ring=3`），并打印 `tx: auto-reply sent`。
4. **零改代码的替代验证路径**：probe 已有 `ing_filter_mask=0x1000 ing_filter_action=0x1000` 启用 ingress_filter 的 ARP trap（bit12）；它产生 `reason=34`（etype_arp），按 probe 的 `xrdp_m3_reason_tc()` 映到 TC1 → **ring4**（`main.c:2025-2042,2044-2066`）。ring4 handler 同样调用 `xrdp_m3_tx_rx_reply()`（`main.c:2000-2002`），所以可用于验证 `tx_auto_reply`，但落点是 ring4 不是 ring3；若必须 ring3，需要把 reason=34 改映 TC0 或走 TCAM。
5. **p119 `sa_flush_all` 恒 0 是预期行为，不是 flush bug。** stock ARL 是 host 软件编程的 FDB（`rdpa_bridge_ex.c:352-393` 用 `drv_hash_rule_add(HASH_TABLE_ARL,…)`，删除用 `drv_hash_rule_remove_index(HASH_TABLE_ARL,…)` :333），探针从未添加 ARL 条目；`DIAG ARL valid=0/1024`（`p119-insmod-slice.txt:977`）和 `scanned=0 removed=0`（:991,1533,2102,2656）说明表本来就是空的。没有证据表明 ARL 是硬件自动学习；p119 ARP 仍进 q268 也说明 q268 不需要 ARL 命中。
6. **p118 仍存在时间因素干扰**：p118 唯一 RX# 是 stage3 期间（lport bring-up 前后）的 IPv6 RS，`reason=16` 落 ring3；host ARP 是在 `stage3 complete: RX ready + LPORT bring-up OK`（1237.4）之后才发，随后全进 q268（`p118-run-console.txt:80-89`）。p91 也是早期帧 reason=16、host 持续 ARP 后 q268。故“LPORT/SA 状态切换”和“include_mcast=0”可能叠加；下面的测试矩阵用 `tcam_trap=1`、`include_mcast=1`、`ing_filter` 三条正交路径区分。

## 1. 处理链、队列映射与 p118 TCAM 规则

### 1.1 规则安装与 ctx 编码（p118）

- probe 安装日志：`port/owrt-test/logs/p118-run-console.txt:48-52`，4 条 `arp-vport` 规则在 1208.368–1208.498 安装，`mask=0x44000`（ethertype+ingress_port），`etype=0x0806`，`vport=1..4`，`add_rc=0 lkup_rc=0 ctx_match=1`。key 末两字节依次 `0101/0201/0301/0401`（byte30=vport，byte31 表/元数据），与 `p118-tcampeek-run.txt:13-24` 的 `keyout` 一致。
- `xrdp_m3_tcam_add_rule()`（`port/xrdp/xrdp_m3_probe_main.c:370-456`）构造 `rdd_ic_context_t ictx`：`action=rdpa_forward_action_host`、`trap_reason=rdpa_cpu_rx_reason_flow`、`policer=-1`、`forw_mode=flow`、`is_vlan_action=0`、分配 `cntr_id`；然后 `rdd_tcam_ic_result_entry_compose(ct_idx,&ictx,entry)`（:399）。**没有设置 `ictx.include_mcast`**（`memset` 后为 0）。
- 上下文小端布局见 `port/xrdp/gen-src/rdd/rdd_data_structures_auto.h:10400-10484` 的 `RDD_RULE_BASED_CONTEXT_ENTRY_DTS`（`FIRMWARE_LITTLE_ENDIAN` 分支）：
  - word0：bit0-8 queue、bit9 policer_enable、bit10-12 trap_reason、bit13-15 gem、bit16 flow_based_forward、bit17 no_fwd_action、bit18-23 dscp、bit24 dscp_remark、bit25 no_fwd、bit26 dei、bit27 vlan_action、bit28 pbit_remark、bit29 pbit_to_q、bit30 tc_to_q、bit31 pbit_to_gem。
  - word1：bit0-15 rule、bit16-23 flow_or_port、bit24 to_lan、bit25-31 reserved3。
  - word2：bit0-2 inner_pbit、bit3-5 outer_pbit、bit6 ipbit、bit7 opbit、bit8 qos_overrun、bit9-15 policer_id、bit16-19 reserved4、**bit20 include_mcast**、bit21-31 cntr_id。
- p118 4 条 ctx：word0=`0x02030800`（trap_reason=2、flow_based_forward=1、no_fwd_action=1、no_fwd=1、policer_enable=0），word1=`0x0..0x3`（rule=ct_idx），word2=`0x00a0fe00/0x00c0fe00/0x00e0fe00/0x0100fe00`（policer_id=127，cntr_id=5/6/7/8，**bit20 全 0**），word3=0。tcampeek 按硬件大端打印为反序 `ctx_raw=00000000 0100fe00 00000003 02030800`（`p118-tcampeek-run.txt:15`），与之一致。
- `rdd_tcam_ic_result_entry_compose()`（`port/xrdp/gen-src/rdd/rdd_tcam_ic.c:1246`）最终调用 `rdd_ic_result_entry_compose()`（`rdd_ic_common.c:35-110`）：`context_entry.include_mcast = ctx->include_mcast`（:63）；host action 设置 `no_fwd=1,no_fwd_action=1,trap_reason`（:90-95）。因此探针 ctx 的其它字段正确，唯一缺失的就是 `include_mcast`。

### 1.2 为什么命中仍不 trap：include_mcast 与 stock 对照

- stock 添加 IC 规则 `rdpa_ic_rdd_rule_add()`（`port/rdpa-core/rdpa/rdpa_ingress_class_ex.c:153-190`）在 `drv_tcam_rule_add()` 后：`if (context->include_mcast) { number_of_mcast_flows++; rdd_ic_mcast_enable(1); }`（:175-178）；删除规则时仅当计数归零才 `rdd_ic_mcast_enable(0)`（:215-219）。这证明 `include_mcast` 是逐规则属性，且全局 enable 是“有 mcast 规则时才开”的配套开关。探针反了：全局 `rdd_ic_mcast_enable(1)` 已开（`main.c:466-468`），但规则位为 0。
- 硬件证据：`p118-tcampeek-run.txt:11` `srch256=1538 hit256=202`；在 0x0806 规则已安装后仍只有 IPv6 RS 产生 RX#，所有 ARP 无 RX#，且 q268 持续增长。最合理解释是 TCAM 查找/命中发生，但广播/组播帧的 flow context 必须带 `include_mcast=1` 才把 `no_fwd/trap` 结果应用到该帧；否则继续走 bridge 泛洪/转发 copy 到 q268。
- 旁证：`def_flow=1 def_flow_action=2`（host）时 p118 的 host ARP 也进 q268（`p118-run-console.txt:9`，默认 flow 的 `dctx` 同样 `memset` 且未设 `include_mcast`，`main.c:2554-2571`）；`def_flow=0`（全 drop）时 p102 ARP 仍进 q268。说明广播 ARP 在 `include_mcast=0` 下既不被 flow/TCAM trap 也不被 default-flow drop 拦住。
- 说明：microcode 中 `include_mcast` 的确切判定点未反汇编逐条证实（image4 仅已知 `RDD_IC_MCAST_ENABLE` 地址 0x1bf8，`rdd_runner_defs_auto.h:1131`），但 stock 代码结构、字段名、p118 ctx 位值与 hit256=202 互相吻合，列为**高置信根因候选**，下一步一行改动即可证伪。

### 1.3 下一步最小代码改动（仅 port/xrdp 探针）

文件 `port/xrdp/xrdp_m3_probe_main.c`，`xrdp_m3_tcam_add_rule()`：

```c
ictx.action = rdpa_forward_action_host;
ictx.trap_reason = rdpa_cpu_rx_reason_flow;
ictx.policer = -1;
ictx.forw_mode = rdpa_forwarding_mode_flow;
ictx.is_vlan_action = 0;
+ ictx.include_mcast = 1;   /* ARP broadcast must include mcast; global rdd_ic_mcast_enable(1) already on */
```

或更保守地加参数 `tcam_include_mcast=1` 只在 ARP 规则设置。预期日志中 `ctx` 的 word2 增加 `0x00100000`（如 p118 entry1 `00c0fe00`→`00d0fe00`），`add_rc=0 lkup_rc=0 ctx_match=1`。

## 2. p119 ARL flush 恒 0：表几何正确，只是表为空

- stock ARL（FDB）是 host 编程表：`bridge_mac_add_modify_ex()`（`port/rdpa-core/rdpa/rdpa_bridge_ex.c:352-393`）构造 key/ext_ctx 后 `drv_hash_rule_add(HASH_TABLE_ARL,…)`；`bridge_mac_delete_ex()`（:313-333）用 `drv_hash_rule_remove_index(HASH_TABLE_ARL, index)`。`rdpa_bridge_ex.c` 未见使能硬件自学习的 API/开关。
- 探针的 `xrdp_m3_arl_geom()`（`port/xrdp/xrdp_m3_probe_main.c:2244-2254`）取 `g_hash_cfg.tbl_cfg[1].tbl_size` 和 `hash_base_addr`；`HASH_TABLE_ARL=2` 且 `GET_SW_TABLE_ID(table)=table-1`（`rdd_data_structures_auto.h:7893`，`rdp_drv_hash.h:60`），故 index1 即 ARL；`data_path_init.c:727-748` 先 IPTV(tbl_size=256) 后 ARL(tbl_size=256)，与日志 `tbl=256 base=256 n=1024`（4 engines）一致。
- `xrdp_m3_arl_read()`（`main.c:2256-2310`）的 `abs_idx=((base+(rel_idx>>2))<<2)|(rel_idx&3)` 与 stock `GET_ABS_INDEX_IN_HASH(idx)=(idx)+(base<<2)`、engine 低 2bit 编码一致；有效性用 `cfg && !skp`（同 `port/rdpa-core/rdp_subsystem/rdp_drv_hash.c:405-408`）。因此读回路径没有明显错位。
- p119 证据：`port/owrt-test/logs/p119-insmod-slice.txt:975-977`（DIAG sa_flush all ticks=0 scanned=0；DIAG ARL summary valid=0/1024），:991/1533/2102/2656（tick=1/64/128/192 均 `scanned=0 removed=0`）；host ARP req=131/reply=0，q268 继续增长（`p119-summary.txt`）。探针只有 bridge hash（`bridge_hash=1`）、vport、flow，没有写 ARL。
- 结论：`sa_flush_all` 本身不能制造 SA miss，也不能阻止 q268；**除非先由 host 编程至少一条 ARL 记录**。若要验证 flush 功能，可用 `drv_hash_rule_add(HASH_TABLE_ARL,…)` 或 stock bridge API 添加 host MAC `00:e0:1a:5c:24:a6`/board MAC 后再看 `DIAG ARL summary valid>=1` 与 `sa_flush_all removed`。

## 3. q256 vs q268 与 ring3/ring4 映射

| 路径 | 触发条件 | 队列/后续 | 证据 |
|---|---|---|---|
| SA miss trap（reason=16 unknown_sa） | vport SA lookup miss + `sa_miss=TRAP(1)` | reason16→TC0→ring3(q256)，t1→ring0/ring3 | p118 早期 IPv6 RS `rx3 packet seq=1 ring=3`、`reason=16`（`p118-run-console.txt:80-81`）；p91 `RX#1/#2 reason=16` |
| TCAM flow host（reason=2 flow） | TCAM 命中且 ctx `no_fwd=1/no_fwd_action=1` 对帧生效 | reason2→TC0→ring3(q256) | ctx `0x02030800`（`p118-run-console.txt:48`），reason 映射 `main.c:2025-2042` |
| ingress_filter ARP（reason=34 etype_arp） | profile enable bit12 + action bit12 | reason34→TC1→ring4(q256) | `rdd_ingress_filter.c:45`，`main.c:2028-2040,2044-2066` |
| bridge flood/forward copy-to-CPU | 广播/未知单播走 L2 泛洪/转发 copy | **q268 CPU_RX_COPY_NORMAL**；t13/t14 消费，探针缺 host 回收配套会冻结 | p118/p119 q268 增长、无 RX#；`rxcopy-analysis.md`、`rx-stall-rootcause.md` |

- 两个队列不是由 `RDD_CPU_REASON_TO_TC`/`TC_TO_CPU_RXQ` 选择；`reason_to_tc` 只决定 q256 包去 ring3 还是 ring4。`main.c:2047-2066`：ring34 active 时 TC0→ring3、TC1→ring4，否则全部→ring0；两个 ring 的 IRQ 线程都调用 `xrdp_m3_tx_rx_reply()`（`main.c:1937` ring0，`:2002` ring34）。
- `xrdp_m3_reason_tc()` 将 `34(etype_arp)`、`32/33/37/45/6/5/11/51` 映到 TC1；`2(flow)`、`16(unknown_sa)` 等 default→TC0（`main.c:2025-2042`）。故：TCAM reason=2 落 ring3；ingress_filter reason=34 落 ring4。若必须用 ingress_filter 且落 ring3，需把 reason34 从 TC1 列表移出（或改 ring 映射），属于额外代码改动，对验证 `tx_auto_reply` 不必要。
- p118 时间线：t=1205.875 加载；1208.37–1208.50 装 4 条 TCAM 规则；1208.5–1208.7 lport mac_dev_enable；1212.67 IPv6 RS（ring3, reason16）；1215.9–1237.4 PHY bring-up/link_cfg；1237.4 `stage3 complete`；之后 host ARP 131 全部无新 RX#，q268 增长。说明早期阶段 QEMU/CPU trap 链本身是通的（rx3 收到过包），问题在持续 ARP 的处置路径。

## 4. 建议测试矩阵（下一步探针验证；均只读观察，不改 q268）

基线建议保持：`stage=3 enable_writes=1 lport_ports=0xf tx_port=1 tx_auto_reply=1 board_ip=192.168.1.77 host_ip=192.168.1.100 link_cfg=1 diag=1 ring34=1 recycle_rings=1`（或按现用）。

| 步骤 | 参数/改动 | 预期日志（成功） | 判定/下一步 |
|---|---|---|---|
| T1 零改代码，先验证 ingress_filter ARP trap | `def_flow=0 tcam_trap=0 bridge_hash=1 ing_filter_mask=0x1000 ing_filter_action=0x1000 tx_auto_reply=1` | 加载日志 `ing_filter profile=0x0 mask=0x00001000 action=0x00001000 … rb_enable=0x00001000 rb_action=0x00001000 cpu_bypass=0`；host ARP 出现 `RX#… vport=2(LAN1) reason=34 … etype=0x0806`，`rx4 packet seq=… ring=4`；`tx: auto-reply sent etype=0x0806`；q268 增量应显著减少 | 若成功：证明 ingress_filter 能兜住 ARP（落 ring4），`tx_auto_reply` 可用；若要 ring3 再做 T2/T3 |
| T2 一行改动：TCAM include_mcast | 探针加 `ictx.include_mcast=1;`；`tcam_trap=1 def_flow=0 bridge_hash=1 ing_filter_mask=0` | 规则日志 `arp-any pri=0 ct_idx=0 mask=0x4000 … ctx=02030800 00000000 0010fe00 00000000`（word2 bit20=1，cntr 变化）；host ARP 新 `RX#` `reason=2`，`rx3 packet seq=… ring=3`；`tx: auto-reply sent` | 成功→最小 ring3 方案确认；若 hit256 增长但仍无 RX#，看 T4 |
| T3 确认 TCAM key（mode2） | 在 T2 基础上 `tcam_trap=2`（4 条 arp-vport） | 4 条规则 `ctx_match=1`；vport2 的 entry 命中；新 `RX# reason=2` | 若 T2 成功而 T3 失败，说明 ingress_port key 取值问题；需核对实际 PD ingress_port（vport2）并试 key=0/1/2 |
| T4 区分 timing vs 规则 | 在 T2 参数下等 lport/link 完全稳定（约 35s）后再发 host ARP；同时用 tcampeek 读 srch256/hit256 | 若 hit 增但无 RX#，且 T1 成功，则 mcast TCAM 结果路径仍有问题，改用 T1/ing_filter；若早期能 trap 后期消失，则是 SA/LPORT 状态切换问题（需查 SA 学习/ARL/硬件表） | 不建议靠 `sa_flush_all` 解决（表空，见 §2） |
| T5 vport lookup override（可选） | `vport_sa_lookup=0 vport_da_lookup=0 vport_sa_miss=1 vport_da_miss=1 bridge_hash=1`（或 `sa_lookup=0 da_lookup=1 da_miss=1`） | 看 q268 是否停止、是否出现 reason=16/其它 trap | 如需验证“首个帧 trap 后 SA 学习导致后续 q268”的假设；注意 bridge_hash=1 会按 override 重写 vport hash ctx |
| T6 ARL flush 功能验证（独立实验） | 先由 host 用 `drv_hash_rule_add(HASH_TABLE_ARL,…)`/bridge API 添加一条 FDB；`sa_flush_ms=200 sa_flush_all=1` | 添加后 `DIAG ARL summary valid>=1`；flush 后 `removed>=1`，下一 tick `valid=0` | 仅验证 flush 代码，不指望它触发 q256 |

说明：T1 的 `ing_filter` 结果需在 `stage=3` 才编程（`main.c:6348-6350` 对非 stage3 会告警）；`vport_ingress_filter_profile` 已在 `main.c:2615-2643` 设为 0 并写 profile 0；`bridge_hash` 因 `ing_filter_mask!=0` 会自动把 vport hash 的 `ingress_filter_profile` 改为 0（`main.c:2180-2181`）。若 T1 中 ARP 仍无 RX#，先看加载日志里 `rb_enable/rb_action` 是否回读为 `0x1000`，并确认 ARP 报文是否在 vport2（LAN1）而非其它口。

## 5. 结论与风险/边界

- **当前配置面内（零改代码）**：没有已验证可用的纯参数组合能让持续 host LAN 流量稳定进 ring3；最接近的是 p118 的 TCAM 规则（已命中但 ctx 缺 `include_mcast`）与 probe 已有的 ingress_filter ARP trap 参数（未在板上测过，理论落 ring4）。
- **最小稳定路径**：优先 T1（ingress_filter，零改代码）验证 `tx_auto_reply`；同时/随后 T2 一行 `ictx.include_mcast=1` 验证 ring3 TCAM。若 T2 证实，则以后探针以 `tcam_trap=1` + include_mcast 即可让 ARP 走 q256/ring3，不依赖 q268/t13。
- **不要做**：不要改 q268 `ddr_copy_disable`/QM 配置来“解锁”q268；不要把 `sa_flush_all` 当作让 host 帧重新走 SA-miss trap 的手段；不要在未加 host 回收/ring 配套前期待 q268 恢复 ring0 RX。
- **未决**：microcode 中 `include_mcast` 的精确门控位置（建议下一步 T2 通过 ctx bit20 与 RX# reason=2 直接证伪/证实）；p118 q268 在容错下的 ARP 与 SA 状态/ARL 关系（ARL 表为空说明 q268 不依赖 ARL 命中，但硬件是否有其它 SA 缓存位仍未确认）。

## 6. 证据索引

- 探针：`port/xrdp/xrdp_m3_probe_main.c:370-456`（tcam_add_rule）、`:458-516`（tcam_setup/rdd_ic_mcast_enable）、`:2025-2066`（reason→TC、TC→RXQ、ring3/4）、`:1937,2002`（tx_auto_reply 调用）、`:2180-2181,2615-2643`（ingress_filter）、`:2244-2310`（ARL geom/read）、`:2341-2375`（sa_flush_all）、`:2554-2571`（def_flow）。
- 生成源码：`port/xrdp/gen-src/rdd/rdd_ic_common.c:35-140`；`port/xrdp/gen-src/rdd/rdd_data_structures_auto.h:10400-10484`（ctx 布局）、`:7893-7894`（hash table id）；`port/xrdp/gen-src/rdd/rdd_tcam_ic.c:1246,1261-1267`；`port/xrdp/gen-src/rdd/rdd_ingress_filter.c:36-80`；`port/xrdp/gen-src/rdp_subsystem/rdp_drv_hash.h:60`；`port/xrdp/gen-src/rdd/rdd_runner_defs_auto.h:1131`。
- stock：`port/rdpa-core/rdpa/rdpa_ingress_class_ex.c:153-219`；`port/rdpa-core/rdpa/rdpa_bridge_ex.c:313-333,352-393`；`port/rdpa-core/rdp_subsystem/data_path_init.c:721-748`。
- 日志：`port/owrt-test/logs/p118-run-console.txt:9,48-52,80-89,136`；`p118-tcampeek-run.txt:9-24`；`p119-insmod-slice.txt:975-991,1533,2102,2656`；`p119-summary.txt`；`p91-m3-start-key.txt:12-18`。
