# trap-result-audit — TCAM ARP/ICMP trap 已命中但不触发 ring3/ring4 根因审计

Task: task-80（trap-result-audit）。只读分析，未修改 main.c / ko / 板子。
证据时间窗：p118/p122/p124/p125/p125c 日志与当前 probe 源码。

## 1. 结论先行

1. **TCAM 规则安装和硬件命中都正常，但 LAN→CPU 稳态流量不消费 FLOW_US 命中结果**：
   - p118 `tcampeek` 读回 4 条 ARP 规则 valid、key/ctx 配对正确，且计数器 `srch256=1538 hit256=202`（`port/owrt-test/logs/p118-tcampeek-run.txt:8-25`）。
   - p122/p124/p125/p125c 的规则 ctx 均为正确编码：`action=host`、`trap_reason=2`、`no_fwd=1,no_fwd_action=1`、`include_mcast=1`（word2 bit20=0x00100000）。
   - 但 p125c 干净冷启一次加载中同时装 4 条 ARP + 4 条 ICMP 规则（`port/owrt-test/logs/p125c-icmp.txt:3-9`），全程只有 lport 完成前 1 帧 IPv6 RS `reason=16`（`:19`），之后 host ARP/ICMP 均无 RX#/ring3/ring4/auto-reply，全部落入 q268（`:21-25`）。
   - 由此排除“ARP 专属/组播/单播/include_mcast/forw_mode=flow vs pkt/规则装太晚”几个单因假设：当前 probe 同时满足 ARP、ICMP、cast 两类、flow+pkt 两种编码、且规则早于流量，仍不 trap。

2. **p124 “缺 def_flow/bridge hash/CPU RX 日志”是测试脚本串口筛选假象，不是 probe 没执行**：
   - `port/owrt-test/p124_run.py:52` 只筛选 `m3-2026/data_path_init/stage3/tcam_trap/arp-vport/RX#/auto-reply/tx_test/tx: ready/tx: flow/LPORT/lport bring/COPYSTATE/post-lport/bbh_tx/TX flow` 等关键字，故 `p124-run-console.txt` 不含 `def_flow`、`bridge hash`、`CPU RX ready` 行；`strings xrdp_m3_probe_p124.ko` 仍含这些日志串。

3. **q268 是广播/未知 DA 的 L2 flood CPU copy 队列，不由 TC/TCAM/SA-DA miss 决定**：
   - `QM_QUEUE_CPU_RX_COPY_NORMAL=268`、`CPU_RX_COPY_EXCLUSIVE=267`、`CPU_RX=256`（`port/xrdp/gen-src/rdd/rdd_data_structures_auto.h:7757,7769-7770`）。
   - gen-src 中 q268/q267 只在 `rdd_init.c:490,714,721,1016-1017` 初始化 WAN direct/copy 线程，host 没有把 LAN 流重定向到 q268 的 API；probe 只改 vport/bridge hash/TC 映射。
   - `RDD_CPU_REDIRECT_MODE` 仅在 `rdd_runner_defs_auto.h:1132` 定义（image4 0x1bf9），probe 未写。
   - 早期 1–2 帧 `reason=16/17` 全部出现在 lport bring-up 完成前或旧 lport 状态残留期；lport 完成后端口进入正常 bridge/flood 路径，ARP 广播与未知单播即产生 q268 copy，与 `TC_TO_CPU_RXQ` 无关。

4. **现有 probe 配置面内仍有两条未实测的零改代码路径（按优先级）**：
   - **A（最优先，零改代码）ingress_filter ARP trap**：`ing_filter_mask=0x1000 ing_filter_action=0x1000`。ARP ethertype bit12（`rdd_ingress_filter.c:39-48`）→`CPU_RX_REASON_ETYPE_ARP=34`（`rdd_data_structures_auto.h:8524`）→probe `reason_tc` 把 34 映 TC1→`ring34 active` 时落 ring4/q256（`xrdp_m3_probe_main.c:2025-2066`）。p118/p124/p125c 都未传 ing_filter（p124 `p124-run-console.txt:104` 明示 disabled）。
   - **B（零改代码，修正旧结论）当前 probe 的 vport_* override 会同时写 `vport_cfg`（`main.c:2632-2640`）和 bridge hash ctx（`main.c:2202-2240`）**；历史 p110-a 跑的是旧 build，其 `add_vport_bridge_hash()` 把 SA/DA/miss 硬编码为 1/1/TRAP/TRAP（`port/xrdp/m3-build-pre-cdly/xrdp_m3_probe_main.c:1953-1990`），override 只改了 `vport_cfg` 表，没改 hash ctx。因此 “sa_lookup=0 也走 q268” 的旧结论对当前 probe 不成立，必须重测。且 p110-a 日志恰有早期 `RX#1 reason=17`（IPv6 mcast）与 `RX#2 reason=17`（ARP 广播）（`port/owrt-test/logs/p110-a-m3-full.txt:296-297`），说明 DA miss trap 在 bridge hash 真正生效时**可以**生成 q256/ring0 trap。

5. **TCAM hit 增但 action 不落 trap 的根因尚未单点证实；目前最强候选（按可能性）**：
   - **(a) FLOW_US 分类结果只服务 WAN US/flow-based 转发上下文，LAN→CPU 分支仅执行 search、不消费 context 的 no_fwd/trap 动作**。p125c 中 ARP/ICMP、单/组播都无 trap，p122 `def_flow_action=host` 也无 trap，且默认 flow=drop 时 host ARP 仍走 q268（p102），均支持“LAN 帧不走 RX flow / TCAM 结果动作”的判断。
   - **(b) probe 未调用 stock 的 `rdpa_ic_rdd_context_cfg()` / `rdpa_ic_rdd_port_action_cfg()`**：stock 每次 `rdpa_ic_rdd_rule_add` 成功后都会写 `ic_contexts[ctx_idx]` 与 US NATC tuple lkp（`port/rdpa-core/rdpa/rdpa_ingress_class_ex.c:175-184,427-458,495-578`）；probe 的 `xrdp_m3_tcam_add_rule`（`main.c:373-463`）只写 TCAM key/context 与 software readback，软件 `ic_contexts` 为空。虽然 probe 设 `is_vlan_action=0`、`vlan_command_id=0`，仍不能排除微码/驱动状态依赖 context_cfg。
   - **(c) key 的 ingress_port 与 table_id 语义需逐字段核对**：stock `configure_rdd_flow` 把 `rdpa_if` 转 vport（`rdpa_ingress_class_ex.c:606-712`，`rdpa_port_ex.c:319-329,1359`），probe mode=2 写 `vport=port+1`、key byte30=vport、byte31=table_id=1（`main.c:400-410,465-541`），与 stock 一致；但尚未做 `tcam_trap=1`（仅 ethertype，不带 ingress_port）单变量验证。
   - **(d) lport bring-up 完成前后存在状态切换**：所有早期 reason=16/17 帧都在 lport 完成前（p122 t=171.69/171.79 早于 LPORT start 171.951；p124 RX 382.96/383.10 在 LPORT 378.834–407.854 内；p118 RX 1212.67 在 LPORT 1208.5–1237.39 内；p125c RX 118.53 早于 done 144.384；p110 RX 262.52/262.56 早于 stage3 complete 288.085）。目前没有在 lport 完成后重新写 bridge hash/TCAM context 或在 lport 完成后 dump 规则的实验，不能排除 lport/XLMAC 初始化覆盖或切走了入口分类状态。

## 2. TCAM 结果编码与 stock 对照

- 结果布局（LE，`rdd_data_structures_auto.h:10400-10484`，`rdd_ic_common.c:36-96`）：
  - word0：bits0-8 queue；bit9 policer_enable；bits10-12 trap_reason；bits13-15 gem；bit16 flow_based_forward；bit17 no_fwd_action；bits18-23 dscp；bit24 dscp_remark；bit25 no_fwd；bit26 dei；bit27 vlan_action；bit28 pbit_remark；bit29 pbit_to_q；bit30 tc_to_q；bit31 pbit_to_gem。
  - word1：bits0-15 rule(index)；bits16-23 flow_or_port；bit24 to_lan；其余保留。
  - word2：bits0-2 inner_pbit；3-5 outer_pbit；6 ipbit；7 opbit；8 qos_overrun；9-15 policer_id；16-19 保留；20 include_mcast；21-31 cntr_id。
- p118 ctx `02030800` = flow_based_forward=1、no_fwd_action=1、no_fwd=1、trap_reason=2、queue=0；word1=ct_idx；word2=`...fe00` include_mcast=0（p118 失败版）；p122/p124/p125 ctx `42020800`/`02030800` + word2 `00b0/00d0/00f0/0110fe00` include_mcast=1。两版均正确，但都未 trap。
- 当前 probe `xrdp_m3_tcam_add_rule`（`port/xrdp/xrdp_m3_probe_main.c:373-463`）：`forw_mode=pkt`、`is_vlan_action=0`、`include_mcast` 可参数化；`tcam_setup` 先调 `rdd_ic_mcast_enable(1)`（`:478-479`）；尚未调用 `rdpa_ic_rdd_context_cfg`。
- `rdd_ic_mcast_enable` 写 image4 `IMAGE_4_IC_MCAST_ENABLE_ADDRESS=0x1bf8`（`rdd_runner_defs_auto.h:1131`，`rdd_tcam_ic.c:1261-1267`）；stock 仅在存在 include_mcast context 时开/关（`rdpa_ingress_class_ex.c:175-182,215-219`）。
- `tcampeek` 的 hit256 只是搜索命中计数，不等于结果动作已执行；p118 无 p124/p125 的 tcampeek，hit 证据只覆盖 p118 那一组规则。

## 3. p118/p122/p124/p125/p125c 证据摘要

| 运行 | 规则/参数 | 早帧 RX# | 稳态 host 流量 | q268 |
|---|---|---|---|---|
| p118 | tcam_trap=2，4 ARP，include_mcast=0 | RX#1 IPv6 RS reason=16（1212.67） | 无 RX# | 增长；tcampeek hit256=202 |
| p122 | tcam_trap=2，4 ARP，include_mcast=1，forw_mode=flow，def_flow=host | RX#1 ARP reason16（171.693）、RX#2 IPv4 unicast reason16（171.786） | 540 ARP 无 RX# | pushed 277→?；ARP 落 q268 |
| p124 | tcam_trap=2，4 ARP，include_mcast=1，forw_mode=pkt | RX#1/RX#2 IPv6 RS reason16（382.96/383.10） | host ARP req193/reply0，无 RX# | pushed 225→273，popped 25 |
| p125 | hot reload，8 规则（ARP+ICMP） | 单播 ARP reason16×2（606.35/606.86） | 无 RX#/reply | 增长 |
| p125c | 冷启，8 规则 | 仅 IPv6 RS reason16（118.53） | ARP+ICMP 到板，无 RX#/reply | pushed 216→424，popped 23 |

证据路径：`port/owrt-test/logs/p118-tcampeek-run.txt:8-25`、`p118-run-console.txt:48-51,80-81`、`board-p122-insmod.txt:296-308,697-702`、`p122-summary.txt`、`p124-run-console.txt:59-60,69,104,135`、`p124-capture-report.txt`、`p125c-icmp.txt:3-25`、`port/owrt-test/logs/p125-summary.txt`。

## 4. 最小可验证下一步（按顺序）

### Test A（零改代码，先做）：ingress_filter ARP trap
- 参数：在原 stage3 insmod 参数上追加 `ing_filter_mask=0x1000 ing_filter_action=0x1000`（tcam_trap=0 或保持）；确保 `ing_filter_action` 是 base0 且是 mask 子集（`main.c:2419-2450` 解析；`main.c:2668-2698` 写 profile 0 并回读 rb_enable/rb_action/cpu_bypass）。
- 期望：`ing_filter profile=0x0 mask=0x1000 action=0x1000 ... rb_enable=0x00001000 rb_action=0x00001000`；host ARP 每帧 `rx3 packet seq=... ring=4` 或 RX# `reason=34`，落 q256/ring4；ring4 IRQ 线程会调用 `tx_auto_reply`。
- 判定：若 ARP 仍无 ring4 且 q268 增长，则 ingress_filter 同样不作用于 LAN-to-CPU 稳态（与 TCAM 同层 blocker），需转 Test E/F。

### Test B（零改代码）：当前 probe 正确重测 vport override
- 参数：`stage=3 ... tcam_trap=0 vport_sa_lookup=0 vport_da_lookup=1 vport_sa_miss=1 vport_da_miss=1 vport_bridge_method=0`。
- 先核对日志 `bridge hash ctx vport=2 ... sa_en=0 da_en=1 sa_miss=1 da_miss=1`（`main.c:2236-2244` 打印），确认 override 已进 hash ctx。
- 期望：不再出现早期 1-2 帧后转 q268；ARP 广播至少稳定触发 `reason=17`（UNKNOWN_DA）→ring0/q256。若仍只前 1-2 帧 trap，则证明“后段状态变化”（lport 完成/硬件 SA 学习）覆盖了 hash 配置，记录每帧时间戳与 LPORT done 对比。
- 对照：C1 `vport_sa_lookup=1 vport_da_lookup=0`（只 SA miss trap，期望 reason=16）；C2 `vport_sa_lookup=0 vport_da_lookup=0`（无 lookup）看是否纯 flood q268；C3 `vport_sa_miss=0`（drop）看是否真正 drop 或仍 flood。

### Test C（1 行代码）：排除 mode=2 ingress_port key 错配
- 改动：`xrdp_m3_probe_main.c:390` 后加 `ictx.include_mcast = 1;`（若参数化已存在可传 include_mcast=1）；跑 `tcam_trap=1`（仅 ethertype 0x0806，不带 INGRESS_PORT key）。
- 期望：若 mode=1 开始 trap，则根因是 mode=2 的 ingress_port key/byte30/table_id 与硬件期望不一致；若仍不 trap，则确认问题在结果消费/分类阶段而非 key。

### Test D（小改代码，stock 对齐）：补 context_cfg
- 在每条 `rdd_tcam_rule_add` 成功后，按 stock `rdpa_ingress_class_ex.c:181-184` 调 `rdpa_ic_rdd_context_cfg(rdpa_dir_us, ct_idx, &context)`（或等价的 gen-src `rdd_tcam_ic_context_cfg`/写 `ic_contexts` + NATC tuple）。需从 gen-src 头文件确认签名；probe 目前只写 TCAM key/ctx，未写 `ic_contexts[ct_idx]`。
- 同时可把 `tcam_setup` 改为在 lport bring-up **之后**执行一次（或 lport 完成后重新装规则），排除 lport 初始化覆盖状态。

### Test E（诊断，不改行为）：lport 前后 dump
- 在 `xrdp_m3_lport_bringup()` 前后各调用 `rdd_tcam_rule_find` / `tcampeek` 读回规则与 counters，并读 `RDD_INGRESS_FILTER_PROFILE_TABLE`、`RDD_IC_MCAST_ENABLE`（0x1bf8）、`RDD_CPU_REDIRECT_MODE`（0x1bf9）；确认 lport 完成后配置未被清/改。

## 5. ARL / SA 学习与清除

- 源码中 **没有硬件自动学习 API**；host 软件 ARL 唯一写路径是 `rdpa_bridge_ex.c:352-411` `bridge_mac_add_modify_ex()` → `drv_hash_rule_add(HASH_TABLE_ARL,...)`，删除为 `drv_hash_rule_remove_index`（`:313-333`）。
- p119 `sa_flush_all=1` 扫描 1024 项恒 `scanned=0 removed=0 errors=0`（`port/owrt-test/logs/p119-summary.txt`），且 `DIAG ARL valid=0/1024`；这证明 **host 软件 ARL 表为空**，与“首帧后 SA miss 不再出现”并不矛盾（后者的 SA 状态不在该软件表，可能由微码/硬件维护，或首帧后走了不同入口路径）。
- 探针当前没有任何参数可写 ARL/SA 表（`sa_mac` 只用于 flush 匹配，`bridge_hash` 只写 `BRIDGE_AND_VLAN_LKP`）；若要通过 host 编程 ARL 验证，需要在 port/xrdp 内新增调用 `rdpa_bridge` MAC/FDB API 或直接 `drv_hash_rule_add(HASH_TABLE_ARL)` 写一条 host MAC 表项，再测 SA hit 与 flush。

## 6. Blocker 与未证实点

- 未上板读回 image4 的 `IC_MCAST_ENABLE`(0x1bf8)、`CPU_REDIRECT_MODE`(0x1bf9)、TCAM/IC 相关 CFG 与 lport 完成前后状态，无法单凭源码把“TCAM hit 但无 action”定位到寄存器级单点。
- 没有 stock 的 LAN→CPU(ARP/ICMP) trap 抓包基线（stock oracle p98 只证明正常 bridge ARP req24/reply6，未经过 CPU trap），所以无法二选一判断“LAN 不走 FLOW_US action”是 stock 设计还是 probe 缺 `context_cfg`。
- p118 的 tcampeek hit256 是唯一 hit 证据，p124/p125/p125c 没有 tcampeek；若需确认 p125c 规则也命中，需要补一次 tcampeek。
- 时间线：lead 要求 08:30 交付；本报告先落盘已确认证据和最小验证路径，Test A/B 未执行（只读分析范围，不改板/ko）。
