# BGW320 6.18 XRDP M7 有线 RX 旁路分析：host LAN 流量为何进 q268、能否改走 q256

- 范围：只读源码/日志；未上板。
- 输入：`port/xrdp/xrdp_m3_probe_main.c`、`port/xrdp/gen-src/**`、`port/rdpa-core/rdpa/**`、`port/owrt-test/logs/{p91*,p102*,p100*,p96*,p98stock*}`、`port/xrdp/analysis/*.md`。
- 目标：在探针现有配置面内找可靠让 host LAN 流量进 q256（CPU_RX trap）的路径，或证明不可行。

## 0. 结论先行

1. **现有探针配置面内，没有已验证可行的、能让 host LAN 流量稳定进入 q256 的参数组合。** q256 与 q268 不是由 host 侧 `RDD_CPU_REASON_TO_TC`/`TC_TO_CPU_RXQ` 选出来的，而是**微码根据帧的处置方式选择**：显式 trap/redirect 走 CPU_RX(q256)，而在转发/泛洪同时“复制给 CPU”走 CPU_RX_COPY_NORMAL(q268)。探针没有写任何能把 copy 路径改成 trap 路径的队列/重定向寄存器；`rdd_cpu_rx.c` 也没有 CPU_RX_COPY 的选择 API。
2. **q268 的正常来源就是 bridge 泛洪/转发的 copy-to-CPU**（ARP 广播、未知单播等）。p102 在 `def_flow=0`（320 条默认 flow context 全非 host）时 host ARP 仍进 q268，说明 q268 不是 `def_flow_action=host` 造成，而是 L2 数据面 copy 路径的固有行为。p102 的 BBH INPKT/VIQ1/DQM push/q268 valid 同步 +109、drop=0（`p102b-drop-loc.txt`）与 p91 host 15 次 ARP 后 q268 增长而 ring0 无新 RX# 一致。
3. **现有参数最值得先打的是 TCAM 对照**：`tcam_trap=1`（仅 ethertype 0x0806，不限制 ingress_port）。p91 `tcam_trap=2` 的 ctx 编码本身正确、规则安装成功且覆盖 vport=1..4（若 key 是物理端口也覆盖 1..3），但 ARP 仍 `reason=16`，因此要么 TCAM FLOW_US 在该配置路径未被微码查询（p91 `ffc=0`、flow-based 标志未开等），要么 ingress key 不是 vport/物理端口。mode1 可以一眼区分；若 mode1 仍无 trap，则**现有参数面内 TCAM 路径也走不通**。
4. **`vport_sa_lookup/vport_da_lookup/vport_sa_miss/vport_da_miss/vport_bridge_method` 目前是“假参数”**：它们只改写 `VPORT_CFG`（`main.c:2331-2368`），而 `bridge_hash=1` 时微码实际查的 bridge hash 上下文由 `xrdp_m3_add_vport_bridge_hash()` 硬编码 `sa_lookup_en=1, da_lookup_en=1, sa_miss=TRAP, da_miss=TRAP, arl_lookup_method=0, ingress_filter_profile=0x3f`（`main.c:1953-2000`），完全忽略这些 override。要测试 `sa_lookup=0`/`da_lookup=0`/miss 组合，必须先改这个函数，或设 `bridge_hash=0` 让 hash 查表落空（后果未知，见 §4）。
5. **SA 学习/ARL 清除路径未证实**：`rdpa_bridge_ex.c` 的 ARL 条目是软件通过 `drv_hash_rule_add/modify_context(HASH_TABLE_ARL)` 写入、删除的（`bridge_mac_add_modify_ex` 等），未发现微码自动学习 API 或学习开关；p102 在 host ARP 后 ARL 扫描为 `valid=0/1024`，`sa_flush_all` 每 50ms 扫 1024 项也是 `scanned=0 removed=0`（`p102-m3-start.txt:912-914`、`p102-helpers-check.txt:14-17`）。因此 `sa_flush` 无法“清学习表让首帧反复走 unknown_sa trap”；p102 已实测该策略不能阻止 q268 增长。若硬件实际在别处学习，需要额外 dump 证据确认。
6. **不可行的路线**：依赖 q268/t13/t14 消费再收 RX# 不在本目标内（探针只建 ring0+feed ring16，缺 stock host 侧的 ring3/4、ring17/18、recycle/feed 等配套；见 `port/xrdp/analysis/rxcopy-analysis.md`）。不要修改 q268 的 `ddr_copy_disable`；q268 静态配置与 stock 一致。

## 1. 动作、trap、bridge/flood 与队列映射

### 1.1 队列身份（`port/xrdp/gen-src/rdd/rdd_data_structures_auto.h`）

- `QM_QUEUE_CPU_RX=256`（:7757）：显式 CPU_RX trap/redirect 队列；RNR group1 task1 消费 → ring0 → IRQ36。探针正是从 q256/t1/ring0 打印 `RX#`。
- `QM_QUEUE_CPU_RX_COPY_NORMAL=268`（:7770）：microcode 在 L2 转发/泛洪时“copy to CPU”的普通队列；RNR group8 task13（q268）消费。q267 是 `CPU_RX_COPY_EXCLUSIVE=267`（:7769），同 group8 task14。
- `data_path_init.c:2030-2100`：q256 wred=CPU_RX、copy_to_ddr=0、ddr_copy_disable=0；q268 `copy_dec_profile=HIGH`、wred=CPU_RX、`ddr_copy_disable=HIGH(=1)`；q267 ddr_copy_disable=0。group8 配置在 `data_path_init.c:2243-2264`（start=267,end=268, rnr_task=14/13, enable=1）。
- `rdd_cpu_rx.c:184-193` 只配置 `TC→默认 rxq`、`EXC→0xff`；:315/:322 写 `RDD_TC_TO_CPU_RXQ`/`EXC_TC_TO_CPU_RXQ`；:330 写 `RDD_VPORT_TO_CPU_OBJ`；:342-395 的 `reason_to_cpu_rx_meter` 只配 per-port meter（mcast/bcast/unknown_da），不选 q256/q268。**没有 CPU_RX_COPY 队列选择代码**。

### 1.2 各触发落到哪个队列

| 触发/动作 | 微码处置 | 队列 | 证据 |
|---|---|---|---|
| unknown_sa（SA miss trap，reason=16） | 显式 trap/redirect，reason→TC→CPU_RXQ | **q256** | p91 `RX#1/RX#2` reason=16，走 q256→t1→ring0（`p91-m3-start-key.txt:17-18`）；p102 早帧同 |
| SA/DA miss action=TRAP，且显式 trap 生效 | 同上 | q256 | `rdd_bridge.c:110-170` forward/drop/flood/host 映射；VPORT_CFG sa/da_miss=TRAP |
| bridge 泛洪/广播/未知单播 copy-to-CPU | 转发/泛洪同时复制 | **q268 (CPU_RX_COPY_NORMAL)** | p91 host ARP 后 q268 增、DQM push 增、ring0 无新 RX#；p102 +109 守恒 |
| DA miss action=flood（`ACTION_MULTICAST`） | L2 泛洪 + copy | q268（copy 路径） | `rdd_bridge.c:110-170`；rdpa `rdpa_forward_action` flood=8（DA miss only） |
| flow context `action=host`（trap） | trap/reason→TC→CPU_RXQ | q256 理论上 | `rdd_ic_common.c:36-140`；探针 def_flow ctx 设置 action=host/trap_reason=flow |
| TCAM FLOW_US 规则命中，ctx action=host/no_fwd/trap | 分类阶段 trap | q256 理论上 | ctx 编码见 §2.1；但 p91 规则未命中（§2） |
| ingress_filter L2 filter（如 ETYPE_ARP）action=host | filter trap（reason 34） | q256 理论上 | `rdd_ingress_filter.c:39-70`；但探针未启用任何 filter（mask=0） |
| default flow（320 条）action=drop | 丢弃 | 不进队列 | p102 `def_flow=0` 下 host ARP 仍进 q268，故 copy 路径不受 default flow 控制 |

**结论**：q256 vs q268 的分界不是“某个 RDD 配置位选队列”，而是**帧是否走了 trap/redirect 路径**。只要帧进入 bridge 的 flood/forward 并触发 copy-to-CPU，就由微码送 q268，host 侧无法用现有探针参数改到 q256。

### 1.3 探针里真正写下去的分类配置

- VPORT_CFG：`rdd_bridge.c:88-108` 默认 sa_miss/da_miss=ACTION_TRAP、sa/da lookup enable=1、method=0、ingress_filter_profile=0x3f；`rdd_bridge.c:170-215` 组成 bridge hash 的 `ext_ctx/int_ctx`（ext[2]=sa_en/da_en/sa_miss/da_miss/agg/method 等，p102 值 `0x35`；int[1]=ingress_filter_profile=0x3f）。
- `xrdp_m3_add_vport_bridge_hash()`（`main.c:1953-2000`）硬编码上述字段并写 `HASH_TABLE_BRIDGE_AND_VLAN_LKP`（vport1..5, vid=0）；调用点 `main.c:2380` 仅在 `bridge_hash && g_rx_flow_context_ptr` 时执行。p102 日志 `bridge hash add vport=1..5 ext=000035000000 int=003f00 rc=0` 是此函数输出。
- `xrdp_m3_init_flow_vport` 的 vport override（`main.c:2331-2368`）只调 `rdd_vport_cfg_set` 改 `VPORT_CFG`，随后才调用 `xrdp_m3_add_bridge_hashes()`；由于 hash context 硬编码，**override 对实际 hash 查表无效**。
- RX_FLOW_TABLE：`main.c:2251-2375` 将 port0..3 映射到 flow295/289/291/293 和 vport1..4（+port4/vport5），并调 `rdd_rx_flow_cfg(flow, FLOW_DEST_ETH_ID, vport, INVALID_CNTR)`；没有写 flow-based 分类使能标志。

## 2. TCAM（tcam_trap）分析

### 2.1 p91 实际写入的 key/ctx 是否正确

- p91 日志（`port/owrt-test/logs/p91-m3-start-key.txt:12-16`）：4 条规则 `arp-vport pri=0..3 ct_idx=0..3 mask=0x44000 etype=0x0806 vport=1..4`，`key=0806...0101/0201/0301/0401`，`mask=ffff...ffff`，`ctx=02030800 00000000 0000fe00 00000000`（后面 ct 规律 +rule，+0x20）；`add_rc=0 lkup_rc=0 idx=0 find_rc=0 fidx=0 ctx_match=1`。
- ctx 解码（`port/xrdp/gen-src/rdd/rdd_ic_common.c:36-140` + `rdd_data_structures_auto.h:10400-10484` 小端）：word0 bit9 policer_enable=0；bit10-12 trap_reason=`2`(flow)；bit16 flow_based_forward=1；bit17 no_fwd_action=1；bit25 no_fwd=1；bit29 pbit_to_q=0；bit30 tc_to_q=0；word1 rule=ct_idx、flow_or_port=0、to_lan=0；word2 policer_id=127。`rdd_tcam_ic.c:1246` 用 `index` 作为 rule 字段。**ctx 编码符合“action=host、no_fwd、trap_reason=flow”的预期，不是 ctx 写错。**
- key 打包（`rdd_tcam_ic.c:420-450`、:561）：2B ethertype 从左 byte0-1；1B ingress_port 从 `key_size-2=30` 起写入 → byte30=vport(1..4)，byte31=0x01（table/US 标志）；mask=0x44000 对应的字段为 ethertype+ingress_port。`rdd_tcam_ic.c:171` `RDPA_IC_INGRESS_PORT` 来源 `RDD_TCAM_FLD_INGRESS_PORT`“taken from PD”；微码 PD 上送的 ingress_port 到底是 vport 还是物理端口/其他值，源码未给出。

### 2.2 为什么 p91 规则没有生效

1. 安装时间早于早帧：规则在 t=182.4~182.53 装好（`p91-m3-start-key.txt:12-16`），RX#1/RX#2 在 t=186.796/186.840（:17-18），ARP 广播仍是 `reason=16 UNKNOWN_SA`，没有任何 TCAM 命中迹象。说明不是“规则装晚了”。
2. **规则覆盖已足够宽**：mode2 安装 ingress_port=vport 1..4。若微码 key 用物理端口 0..3，host 所在 LAN1=port1 → 值 1，仍会命中现有规则（pri0/ct0, ingress_port=1）；若用 vport，宿主 vport2 → 命中 pri1/ct1。两种常见解释都解释不了完全未命中。
3. 因此只剩两类根因：
   - **(A) TCAM FLOW_US 表在该配置路径没有被微码查询**：p91 使用 `def_flow=0`、默认 `ffc=0`，且探针只写 `RX_FLOW_TABLE` 的 port→vport 映射、未配置任何 flow-based forwarding/flow classifier 使能。TCAM 模块在 `rdd_init.c:1088-1102` 初始化、`rdd_init.c:1325` `_rdd_module_init(&tcam_ic_flow_us_module)`、`rdd_init.c:1339` 调 `rdd_tcam_cmd_init` 写 handler table；`rdd_tcam_rule_add` 只写 key/mask/cmd/ctx 槽位与 `TCAM_IC_CFG_CMD_TABLE`/`CLASSIFICATION_RESULT`，未发现独立 enable 位。是否在 `ffc=0`、非 flow-based 时被查询，源码未直接说明。
   - **(B) ingress port 字段实际值既不是 vport 1..4，也不是物理端口 1..3**（例如内部 src_port/端口号编码/带其他高位，p91 RX 日志 `src_port=43` 只是软件显示，非 TCAM key 原值），或 key 的 `byte31=0x01` 标志位不对。
4. 推荐先跑 **`tcam_trap=1`**（仅 mask ethertype 0x0806，不含 ingress_port，`main.c:433-439`）：
   - 若 ARP 出现新 RX# 且 reason 变为 flow/trap（而非 16），说明 TCAM 表被查询、只是 `ingress_port` key 不对 → 再做 mode3 试物理端口/其他 ingress_port 值，或查微码 PD 字段定义。
   - 若仍只有 reason=16/无新 RX#，说明该配置下 TCAM FLOW_US 根本未被查询（再试 `ffc=1` 或 flow-based 标志；或改用 ingress_filter）。
5. `tcam_trap=1` 时注意 `def_flow=0`，避免 ct_idx=0/rule=0 与默认 flow context 0 冲突/被后续阶段覆盖；并确认 `tcam_setup` 在 `run_m3_rx` 之后、`lport_bringup` 之前执行（p91 时序即是如此）。

## 3. q268 触发条件与“早期 q256、后期 q268”

### 3.1 日志事实

- 早期 RX# 均发生在 **LPORT bring-up 完成之前**：p91 t=186.796/186.840 vs `stage3 complete: RX ready + LPORT bring-up OK` t=212.774（`p91-m3-start-key.txt:17-19`）；p102 t=112.558/112.691 vs complete t=137.205；p100 RX#1/#2 t=102.657/102.788 vs lport done t=127.815；p101 t=119.11 vs done t=144.15。
- 早期两帧均为 `reason=16 UNKNOWN_SA`（IPv6 RS 组播/ARP 广播），从 q256→t1→ring0 产生 RX#。
- p91 host 15 次 ARP（host MAC 00:e0:1a:5c:24:a6）之后：IRQ36=2 不变、无新 RX#、q256 total=0；q268 valid 198→454（含背景），DQM pushed 增长而 popped 冻结，copy_pd[2]/[3] 冻结，VIQ28 credit=20。q268 没有到 ring0。
- p102 `def_flow=0`（默认 flow context 非 host）同样：stage3 host ARP30+ping10 后 `BBH INPKT +109 = VIQ1 credit +109 = DQM pushed +109 = q268 valid +109`，`drop=0`（`port/owrt-test/logs/p102b-drop-loc.txt`）。**因此 host ARP 确实进入 q268，不是没收到；也不是默认 flow action=host 造成。**
- `port/xrdp/M3-DESIGN.md:329` 声称 p90–p92 已证实“SA 学到后进入 bridge/flood→q268”，但 p92 无 ARL dump，该结论是推断，不能作为因果证据。

### 3.2 为什么 q268 不是 q256

- q268 是微码在 L2 泛洪/转发时“复制给 CPU”的普通 copy 路径（CPU_RX_COPY_NORMAL）；ARP 广播天生是广播/泛洪，未知单播也是泛洪/转发候选，因此进入 copy-to-CPU 路径，而非 trap 路径。q256 是显式 trap/redirect 专属队列。
- 早期帧触发 `unknown_sa` 的显式 SA-miss trap（reason=16 → TC→CPU_RXQ→q256）；**LPORT bring-up 完成后**（link/PHY/MAC RX 全使能，host 开始持续发帧），后续 host 帧不再表现为 q256 trap，而走 q268 copy。具体切换点/触发条件源码未定位：LPORT bring-up 代码只写 XLMAC/PHY/SERDES/LPORT（`port/vendor-spike/drv-mod/phys/mac_drv_lport.c:41-79,341-351`），不写 RDD/BBH/VPORT/hash；但时间上切换点与它重合。可能解释：LPORT/link 完成后的 ingress 元数据或分类状态变化、或 stock host 侧/微码自身的首帧 trap 一次性行为；现有日志不足以定论。
- `port/xrdp/analysis/rxcopy-analysis.md` 已证明 q268 静态配置与 stock 完全一致，QM/DQM/group8/VIQ28 上下文与 stock 相同；t13/t14 停摆是探针缺少 host 侧配套（ring3/4、ring17/18、recycle/feed kthread、ffc/system_attr 等）或资源耗尽，不是 q268 配置错误。**不要去改 q268 的 `ddr_copy_disable`**；QM ISR bit10 也不是根因。
- `rdd_cpu_rx.c` 中 `reason_to_cpu_rx_meter` 仅对 mcast/bcast/unknown_da 做 per-port meter，不负责在 q256/q268 之间选择；`RDD_CPU_REDIRECT_MODE` 也未在源码/配置中发现可把 copy 改 trap 的入口（p103 已排除）。

## 4. 现有配置面测试矩阵（不改代码可先跑）

说明：所有用例建议保持 `diag=1 diag87=1 lport_ports=0xf`（除非特别说明），host 接 LAN1/port1；判读看 `q256 total`、`q268 total`、新 `RX#`、`DQM pushed/popped` 与 `BBH INPKT`。**`vport_*` override 在 `bridge_hash=1` 下无效，不要单独作为结论依据。**

| # | 目的 | 参数 | 预期/判读 |
|---|---|---|---|
| 0 | 基线 | `stage=3 enable_writes=1 def_flow=0 tcam_trap=0 bridge_hash=1 sa_flush_ms=0` | host ARP 全部进 q268；q256 仅早期首帧 |
| 1 | TCAM 是否被查询（关键） | `... def_flow=0 tcam_trap=1 bridge_hash=1 ffc=0` | 若 host ARP 产生新 `RX#`（reason≈flow 而非 16）→ TCAM 可用，问题在 ingress_port key；若仍只有 reason=16/无新 RX# → TCAM 在该路径未查询 |
| 2 | TCAM+flow cache | `... def_flow=0 tcam_trap=1 ffc=1` | ffc 改变 FULL_FLOW_CACHE_MODE；若 #1 失败而本条成功，说明 TCAM 依赖 flow-cache 路径 |
| 3 | TCAM mode2 对照 | `... def_flow=0 tcam_trap=2 ffc=0/1` | 与 p91 同；若 mode1 命中而 mode2 不中，确认 ingress_port 字段值问题；若都不中，TCAM 未查询 |
| 4 | 去掉 bridge hash | `... def_flow=0 bridge_hash=0 tcam_trap=1` | hash 表未写时看 ARP 是否落到其他 trap/默认行为；可能完全不通或仍 q268（需实测，勿先假设） |
| 5 | 只拉 LAN1，减少干扰/时序 | `lport_ports=0x2`（仅 port1）配合 `tcam_trap=1`、`bridge_hash=1` | 排除其他口 PHY bring-up 时间对早期/后期行为的影响；host LAN1 应仍出帧 |
| 6 | 强制 sa_flush 提前/高频（低概率） | `sa_flush_ms=5 sa_flush_all=1` 且 `def_flow=0 tcam_trap=0 bridge_hash=1` | 若硬件真在 ARL 学习且 sa_flush 能删，q256 应持续出现；**p102 已证 ARL scanned=0 且 q268 仍增，故预期失败**，仅作为复核 |
| 7 | 需改代码后才能测的 vport 组合 | `bridge_hash=1` + 补丁让 hash ctx 使用 override：A) `sa_lookup=0 da_lookup=1 da_miss=1`；B) `sa_lookup=1 da_lookup=0 sa_miss=1`；C) `sa_lookup=0 da_lookup=1 da_miss=0/2` 对照 | A：SA 不查、DA 广播/未知单播 miss 直接 TRAP → 理论应持续 q256；B：DA 不查、SA miss→trap，仅首帧/未知 SMAC 命中；C 对照验证 miss action 语义 |

## 5. 只改 `port/xrdp` 的小改动建议

### 5.1 让 bridge hash 使用 vport override（最小、最有信息量）

改 `xrdp_m3_add_vport_bridge_hash()`（`main.c:1953-2000`），把硬编码字段替换为 `vport_*` 全局 override，例如：
```c
result.sa_lookup_en = vport_sa_lookup >= 0 ? (vport_sa_lookup ? 1 : 0) : 1;
result.da_lookup_en = vport_da_lookup >= 0 ? (vport_da_lookup ? 1 : 0) : 1;
result.sa_lookup_miss_action = vport_sa_miss >= 0 ? vport_sa_miss : ACTION_TRAP;
result.da_lookup_miss_action = vport_da_miss >= 0 ? vport_da_miss : ACTION_TRAP;
result.arl_lookup_method = vport_bridge_method >= 0 ? vport_bridge_method : 0;
```
注意 `xrdp_m3_add_bridge_hashes()` 在 vport 循环之后调用（`main.c:2380`），因此 override 已解析。先测 A 组合（`sa_lookup=0 da_lookup=1 da_miss=TRAP`）：SA 不参与判定，DA miss 的广播/未知单播若仍按 hash ctx 的 `da_miss_action=TRAP` 走显式 trap，则 ARP 广播应持续进 q256（期望 `RX#` 持续增长、q268 不增长）；再测 B（`sa_lookup=1 da_lookup=0 sa_miss=TRAP`）判断哪一维决定 q268。

### 5.2 启用 ingress_filter 的 ARP trap（不依赖 TCAM）

`rdd_ingress_filter.c:39-70` 已定义 `l2_filter_reasons[INGRESS_FILTER_ETYPE_ARP]=CPU_RX_REASON_ETYPE_ARP(34)`；模块 init 清了所有 `PROFILE_TABLE` 的 enable/action；`rdd_bridge_ports_init` 给 vport 设 `ingress_filter_profile=0x3f`。探针目前没调 `rdd_ingress_filter_profile_cfg(profile, filter_mask, action_mask)`（`rdd_ingress_filter.c:84`），所以 mask=0。可加一个 probe 参数（如 `ingress_filter_arp=1`），在 `bridge_hash` 初始化后对 profile 0x3f 设置 ETYPE_ARP filter bit 的 enable + action=host/trap（对应 `rdpa_filter_ex.c:195-252` 的逻辑），然后看 ARP 是否得到 reason=34 的 trap 并进 q256。这比走 TCAM 少一层未知（不需要 flow-based/TCAM 查询），且完全在 port/xrdp 探针内。

### 5.3 TCAM 路径的后续改动（若 #1 证明表被查询）

- 增加 mode3：分别允许 `ingress_port = port`（物理 0..3）、`ingress_port = port+1`（vport 1..4）、以及只 mask ethertype；逐个测出微码 PD 的 ingress port 编码。
- 检查 RX_FLOW_TABLE/RX_DEFAULT_FLOW 是否需要 `flow_based_forward`/flow classifier 使能位；`ffc=1` 作为对照。
- 保留 ctx 的 `no_fwd=1/no_fwd_action=1/trap_reason=flow/flow_based_forward=1/rule=ct_idx`；若命中后仍落 q268，再查 `reason_to_tc`/`tc_to_rxq` 是否把 reason=flow 映射到了 q256（`rdd_cpu_rx.c:184-193` 默认 TC→默认 rxq；可用已有 stage4 diag 打印 `reason_to_tc`/`tc_to_rxq` 对照）。

### 5.4 不建议的改动

- 不要为“让 q256 收到”而改 q268 的 `ddr_copy_disable` 或 QM/DQM 配置：q268 是 copy 路径，改它只会重现“停摆/丢帧”问题，不会把帧变到 q256。
- 不要依赖 `sa_flush`：p102 已证 ARL 扫描 0 项且 q268 仍增；除非先证明学习表在别处并有删除 API。
- 不要试图在探针里直接消费 q268：需要重建 stock 的 t13/t14 + host 侧 ring/线程/资源闭环（rxcopy-analysis.md），超出“q256 旁路”目标且风险大。

## 6. SA/DA lookup 与 ARL 是硬件自动学习还是 host 编程

### 6.1 VPORT_CFG 与 bridge hash

- `rdpa_port_ex.c:600-720` 的 `rdpa_cfg_sa_da_lookup_ex` 写 `VPORT_CFG` 的 `sal_enable/sal_miss_action/dal_enable/dal_miss_action` 并同步 bridge hash；`rdd_bridge.c:88-108` 初始化 vport 默认 sa/da en=1、miss=TRAP；`rdd_bridge.c:170-215` 把这些字段拼进 bridge hash ext/int ctx；`rdd_bridge.c:273-309` 把 ARL 查询结果（lan_vid、da_match_action_fwd、da_no_fwd_action、vport、sa_match_action）映射到 bridge result。
- 探针 `bridge_hash=1` 时微码按 `HASH_TABLE_BRIDGE_AND_VLAN_LKP` 中的 ctx 执行（key=vport+vid，`main.c:1953-2000` 写 vport1..5, vid=0）。`vport_*` 仅改 VPORT_CFG 未必影响 hash 查表，需按 §5.1 改 compose。

### 6.2 ARL（SA 表）学习与清除

- **源码中没有微码自动学习 API/学习开关**：`port/rdpa-core/rdpa/rdpa_bridge_ex.c:240-415` 的 `bridge_mac_add_modify_ex`/`bridge_mac_delete_ex` 通过 `drv_hash_rule_add/modify_context/remove_index(HASH_TABLE_ARL)` 软件维护 ARL；`rdpa_bridge.c:656` 是 `rdpa_bridge_mac_add` 调用点；`rdd_bridge.c` 中未见 learn enable 字段（`learning_mode` 只是 SVL/IVL VLAN 学习模式，`rdpa_bridge.c:829-858`，不是开关）。
- ARL 表几何：`HASH_TABLE_ARL=2`（`rdd_data_structures_auto.h:7893`），`GET_SW_TABLE_ID=table_id-1`（`rdp_drv_hash.h:60`）→ sw idx=1；`data_path_init.c:737-745` 配 `p_dpi_cfg->arl_table_size`（p102 为 256/engine）、base=256（由 `rdp_drv_hash.c:205-218` 顺序累加 IPTV 256），总 1024 项；`main.c:2028-2085` 的 `xrdp_m3_arl_geom/xrdp_m3_arl_read` 扫描几何与 `GET_ABS_INDEX_IN_HASH` 一致（`abs_idx=((base+(rel>>2))<<2)|(rel&3)`，对应 `ag_drv_hash_ram_eng_low_get` 的 `(en_idx<<2)|eng`）。
- p102 实测：host ARP 之后仍 `DIAG ARL summary valid=0/1024`（`p102-m3-start.txt:912-914`），`sa_flush_all` tick 4416+ 连续 `scanned=0 removed=0`（`p102-helpers-check.txt:14-17`）。=> **至少在扫描的 ARL 区域内没有学习到任何条目**；这与“硬件自动学习 ARL”矛盾，说明要么没有 HW 学习，要么学习写到了别处/扫描覆盖有漏（现有源码没有第二种表）。建议补一个“host ARP 前后立即 dump ARL + `drv_hash_find(HASH_TABLE_ARL, host_mac)`”实验来封口。
- 清除方法：若 ARL 中确实有条目，可用 `drv_hash_rule_del(HASH_TABLE_ARL, idx)`（或 rdpa_bridge 的 mac delete 路径）删除；探针 `sa_flush_all` 当前遍历 ARL、对 valid 项调用删除（`main.c:2040-2085` 与 sa_flush 定时器），但 p102 `scanned=0`，实际无项可删；`sa_mac` 指定单 MAC 时同样先 find 再删（p102 日志 `attempts=0 flushed=0 misses=0`）。源码中没有“禁止学习”的 RDD 寄存器；若确需防止 SA 生效，只能像 §5.1 那样在 bridge hash ctx 里设置 `sa_lookup_en=0`（不查 SA），而不是清表。

## 7. 证据索引

- 队列/配置：`port/xrdp/gen-src/rdd/rdd_data_structures_auto.h:7757,7769-7770`；`port/xrdp/gen-src/rdp_subsystem/data_path_init.c:717-759,2030-2100,2243-2264`；`port/xrdp/gen-src/rdd/rdd_cpu_rx.c:184-193,315-395`。
- 动作映射/hash：`port/xrdp/gen-src/rdd/rdd_bridge.c:88-108,110-170,170-215,273-309`；`port/rdpa-core/rdpa/rdpa_port_ex.c:600-720`；`port/rdpa-core/rdpa/rdpa_bridge_ex.c:240-415`。
- 探针实现：`port/xrdp/xrdp_m3_probe_main.c:284-299`（参数）、:2028-2085（ARL geom/read）、:2251-2375（init_flow_vport）、:2331-2368（override）、:1953-2000（add_vport_bridge_hash）、:2380（调用点）、:335-425（tcam_add_rule）、:433-472（tcam mode1/2）、:5280-5400（stage3 顺序）。
- TCAM/ctx：`port/xrdp/gen-src/rdd/rdd_tcam_ic.c:171,420-450,561,1246`；`rdd_ic_common.c:36-140`；`rdd_data_structures_auto.h:10400-10484`；`rdd_init.c:1075-1102,1325,1339`。
- ingress_filter：`port/vendor (rdp/firmware/classification/xrdp/ingress_filter/rdd_ingress_filter.c:39-98)` 及 host 版 `port/xrdp/gen-src/rdd/rdd_ingress_filter.c`；`port/rdpa-core/rdpa/rdpa_filter_ex.c:78-105,182-252`。
- 日志：`port/owrt-test/logs/p91-m3-start-key.txt:12-19`（TCAM 规则、早期 RX#、lport 完成）；`p91-m3-start.txt`（host 后 q268/DQM）；`p102-m3-start.txt:912-914`（ARL 0/1024、sa_flush）；`p102-helpers-check.txt:14-17`（tick scanned=0）；`p102b-drop-loc.txt`（+109 守恒）；`p100*`/`p101*`（早期 RX# 均在 lport 完成前）。
- 既有分析：`port/xrdp/analysis/{rxcopy-analysis,t13-analysis,wake-analysis,host-init-diff,cfe-ref,stock-host-extra}.md`；`port/xrdp/M3-DESIGN.md:329`（“SA 学到”推断）。
