# M8：XRDP 数据面执行计划（只读调研）

> 范围：BGW320-505（BCM6858/96858），ImmortalWrt 6.18.69 主线移植。
> 输入基线：M7 p140/p141（GPL XRDP 探针栈 `port/xrdp/xrdp_m3_probe.ko`，源码 `port/xrdp/xrdp_m3_probe_main.c`，9,148 行，`m3-2026-12-26-p140`；ko sha256 `6043cb92…688395`）。
> 证据：`port/owrt-test/logs/p140-*`、`p141-*`、`port/xrdp/analysis/m7-final-status.md`、`quad-dma-stall.md`、`p140-accounting.md`、`port/xrdp/M3-DESIGN.md` §3–§5/§28–§29。
> 本文只做计划与证据整理；不改代码、不构建、不上板。行号基于当前工作区文件（main.c = `port/xrdp/xrdp_m3_probe_main.c`，另有注明者除外）。上板纪律与 runbook 见 `docs/plans/M8-harness.md`（本文不重复命令，只引用其耗时/冷启约束）。

---

## 0. 结论摘要

1. **M7 的“RX→ring3 trap”闭环真实成立，但机制不是文档声称的 TCAM**：p140 安装 `tcam_trap=2` ARP+vport 规则后，RX#2–RX#32 仍全部 `reason=16 (UNKNOWN_SA)`，而不是 TCAM context 写的 `trap_reason=2 (FLOW)`；与 `tcam_trap=0` 的 p141 一致。实际 trap 来自 vport 的 `sa_lookup_miss_action=ACTION_TRAP`（`main.c:2796-2811`）。TCAM 规则是否命中、是否参与任何一帧，**目前零证据**。
2. **SA 学习/稳态转发完全未落地**：探针没有配置任何 SA/ARL 学习路径（`init_flow_vport` 只写 lookup enable/miss action/bridge method；gen-src 头无 learn 符号），p140 ARL 扫描 `valid=0/1024`。当前所有 LAN 业务帧都停在“CPU trap + 软件应答”的兜底路径，规模流量/生产转发无解。
3. **feed/recycle 闭环实际上是坏的/未通**：p140 整个会话 `rdp_cpu_fill_feed_ring` 累计只填进 1 个描述符（`filled=1`，`short=1395`，`feed rw=0x0`，`p140-insmod-console.txt:359,1553`），ring17/18 + kthread + IRQ52/53/54 全程 0；RX trap 路径不依赖 feed ring，所以 M7 没暴露。这是稳态转发（非 trap 路径）的前置阻塞项。
4. **TX 仅 LAN1 单口硬编码**：`desc.lan=1` 固定（`main.c:1861`）、`first_level_q=160+tx_port`、单队列/单流/单调度器，只有 port1 验证过；`do_not_recycle=0` 的 FPM 硬件回收无任何计数或耗尽验证；`bbh_tx[1]` 在 tx_test 时刻读 12、2.5 s 后读 0，原因未定。
5. **LPORT 生产路径（PHY/link）未板测**：p140/p141 都用了 `phy_init=0 phy_poll=0 link_cfg=0`，EGPHY 初始化与 MAC speed/duplex/pause 配置一行都没执行；1 Gbps Up 依赖 boot 遗留态。详见 `docs/plans/M8-netdev-phy.md`。
6. **`ring34=1` 双队列映射只走通了一半**：64 包全在 ring3/TC0；ring4/TC1 永远 0（原因是 reason=16 映射 TC0，且 TC1 对应的 ARP/ICMP/PPPoE 等 reason 都被 vport SA-miss trap 截胡，永远到不了分类层）。`ring34=0` 的 ring0/q256 默认映射在 UBUS 修复后**尚未板测**。
7. **同一 ELF 一次冷启只能跑一组 insmod 参数**：stage3 不可重入，rmmod 不删 ring0/16/17/18、不释放 FPM/GBPM、LPORT 不可逆（`M8-harness.md:332`；M3-DESIGN §3 退出行为）。参数矩阵 N 组 = N 次 HA 冷启；冷启约 2–3 min，`p140_run.py` 约 65 s。

**建议的前 3 个动作**（见 §2/§3）：
- **A1（参数，1 轮冷启）**：`tcam_trap=0 tcam_icmp=0 def_flow=0` 隔离复跑，坐实 reason=16 与 TCAM/default-flow 无关；同时保留 `vport_sa_miss` 语义探针（A4）。
- **A2（参数，1 轮冷启）**：`ring34=0 recycle_rings=0` 复跑旧 ring0/q256 映射，补齐 UBUS 修复后两条队列路径的对账。
- **C1（改码，1 轮冷启）**：修 feed ring 填充（`feed rw=0x0` / `filled=1`）并加 alloc 失败计数——这是 SA 学习之外第二个可独立闭环的数据面缺口。

---

## 1. 当前代码实际行为与设计预期差异

### 1.1 基线事实与时间线（p140，`p140-insmod-console.txt` / `p140-summary.txt` / `M3-DESIGN.md` §29）

运行参数（`p140-insmod-console.txt:25`）：`stage=3 enable_writes=1 tx_port=1 tx_test=8 tx_auto_reply=1 mtu_size=1522 link_cfg=0 tcam_trap=2 tcam_icmp=0 tcam_post_lport=1 context_cfg=1 skip_ubus_reconfig=0 recycle_rings=1 ring34=1(active=1) feed_entries=16384 def_flow=1 def_flow_action=2 phy_init=0 phy_poll=0 clk_gate_off=1 ic_timeout_us=500 ic_max_pkt=32 clean ep=16 tx_delay_ms=10000 lport_ports=0xf early_trace=1 early_trace_mode=1 early_trace_task=13 early_trace_wrap=1 wakeup_log=1`。

时间线（board t，秒）：

| 事件 | 证据 |
|---|---|
| UBUS pre `stock_match=0` → `bcm_ubus_config()` → post `stock_match=1` | `M3-DESIGN.md` §29.3.1，`p140-insmod-console.txt:111-119` |
| `data_path_init` rc=0；`tx: ready port=1 vport=2 qm_q=161 bbh_channel=1`；`flow[0x102] raw=c0 valid=1` | t≈419.95，`M3-DESIGN.md` §29.3.5 |
| feed16/rec17/rec18 kthread + 3 个 recycle IRQ 全部成功注册 | t=421.16–421.64（`:386`、§29.3 附近） |
| RX#1（ARP，60 B，ring3，vport=2，reason=16） | t=421.704299（`p140-insmod-console.txt:432`） |
| LPORT bring-up done rc=0（`link_cfg=0 phy_init=0`，仅 mac add/init/eee/mtu/enable） | t=421.893134 |
| `tcam_trap=2` 4 条 ARP+vport 规则写入，`add_rc=0 lkup_rc=0 find_rc=0 ctx_match=1` | t=421.908–422.163（`M3-DESIGN.md` §29.2/§29.3） |
| RX#2–RX#32（ARP/IPv4/IPv6，含单播）**全部 reason=16** | t=425.838–427.393（`p140-summary.txt`） |
| max_pkts=64 reached, masked RXQ3 | t=429.282 |
| tx_test 8/8（total_tx=12、errors=0）；bbh_tx[1] ddrpd=ddrpkt=12 | t=433.975–434.413 |
| stage3 diag：`bbh_tx[1] ddrpd=0 ddrpkt=0`；ARL valid=0/1024 | t=436.97 / 437.69 |

p141（A/B 负对照，`p141-insmod-console.txt:22`）：仅 `skip_ubus_reconfig=1 tcam_trap=0 tx_test=0 tx_auto_reply=0 max_pkts=32`，其余同 p140（含 `recycle_rings=1 ring34=1(active=1)`）。结果：Q268 堆积（`p141-summary.txt:32-38`：DQM popped 冻结 8、queued 197、PDFIFO wr=8 rd=0），ring3 只收到 2 个 IPv6 mcast（reason=16，`p141-insmod-console.txt:792,810`），0 auto-reply。证明 UBUS 窗口是必要条件，也说明**默认流 host 动作 → q268 copy 路径确实承接了一部分主机帧**（p141 中主机 ARP/ICMP 进 q268 而未见 ring3）。

### 1.2 差异清单

#### D1（P0）TCAM trap 未证实命中；实际 reason 来自 vport SA-miss trap
- **代码**：`tcam_setup` 在 `main.c:578-655`；mode=2 为每个使能口写 `etype=0x0806 + ingress_port=(port+1)` 规则，`ct_idx=port`，`context_cfg=1` 时写 `sw_ic_contexts[ct_idx]`（`action=host(2)`、`trap_reason=rdpa_cpu_rx_reason_flow(2)`、`us_vlan_cmd=128`，`main.c:468-576`）。vport 配置 `xrdp_m3_init_flow_vport` 在 `main.c:2796-2811` 写 `sa_lookup_en=1 da_lookup_en=1 sa_lookup_miss_action=ACTION_TRAP(1) da_lookup_miss_action=ACTION_TRAP(1)`，`bridge_and_vlan_lookup_method=0`。
- **设计预期**（M3-DESIGN §4.2 行 0b/0c）：default flow 写 `action=host(2) trap_reason=FLOW(2)`、TCAM context `trap_reason=flow(2)`，即期望 CPU 收到的 `reason` 为 2（FLOW）。
- **实际**：p140 写入 TCAM 后 RX#2–32 仍 `reason=16`（`gen-src/rdd/rdd_data_structures_auto.h:8506 CPU_RX_REASON_UNKNOWN_SA=16`）；`p141` 无 TCAM 也是 16。`reason=16` 经 `xrdp_m3_reason_tc()`（`main.c:2225-2242`）→ TC0 → ring3（`main.c:2244-2278`），所以 64 包都落在 ring3。
- **结论**：当前 trap 是 vport `sa_lookup_miss` 的 `ACTION_TRAP`，发生在 flow/TCAM 分类之前；TCAM ARP 规则即便在表内存在，也没有产生可观察效果。TCAM 规则“安装成功日志”不能当作 trap 生效证据。
- **影响**：`tcam_trap/tcam_icmp/context_cfg` 目前是冗余实验旋钮；§29.5 / `m7-final-status.md:40` 把 M7 达成的 trap 归因于 TCAM 窄规则，与日志矛盾（见 §5 X1）。

#### D2（P0）SA 学习 / 稳态转发未实现，且与当前 trap 配置互斥
- **代码**：`init_flow_vport` 未写任何 SA/ARL 学习使能/老化/学习模式字段（`main.c:2705-2864` 仅 flow map、def_flow context、vport 三项、bridge hash）；`add_vport_bridge_hash`（`main.c:2357-2415`）只有 `sa_lookup_en/da_lookup_en/miss action/method` 与 `drv_hash_find/add/modify_context`，无学习标志。gen-src/rdd 头中搜不到 learn API（仅有桩 `rdd_unknown_sa_mac_cmd_cfg()`，`gen-src/rdd/rdd_stubs.h:50`）。
- **预期**：M7 遗留清单（`m7-final-status.md:40`）明确“SA 学习与稳态路径未验证”。如果 vport 永远 `sa_lookup_miss=ACTION_TRAP`，硬件永远不会进入学习路径；表显示 ARL `valid=0/1024`（p140/p141 均如此）。
- **待定**：ARL 全 0 究竟是“没学”（配置缺 learning enable），还是 `diag_arl` 读 geometery 读错（`arl_geom` 在 `main.c:2432-2509` 里走 `g_hash_cfg.tbl_num>1` 分支，p140 打印 `tbl_num=3 tbl_size=256 base_per_engine=256 entries=1024 table_id=2`）。两者都要在 M8 定论。
- **影响**：所有 LAN1 帧走 CPU trap；生产网桥/路由的 L2 查表、DA 命中转发、ARP 抑制、多口互转都未验证。这是 M8 数据面最大缺口。

#### D3（P0）feed ring 填充失败（`filled=1`），feed16 kthread/IRQ 形同虚设
- **代码**：`feed_taskfn` 每 20 ms 或 wake 调 `rdp_cpu_fill_feed_ring(M3_FEED_RING_BUDGET=1024)`（`main.c:3272-3302`，调用点 `:3287`）；实现见 `gen-src/rdp_subsystem/rdp_cpu_ring.c:1113-1147`，内部反复调 `alloc_and_assign_packet_to_feed_ring()`（`gen-src/rdp_subsystem/rdp_cpu_ring_inline.h:221-238` → `databuf_alloc` → `rdp_databuf_alloc`/`bdmf_sysb_databuf_alloc`，`rdp_cpu_ring.c:1193-1214`），第一次失败即 `break` 并返回已填个数 `i`。
- **实际**：p140 `fill calls=2/36/779/1395`，`filled=1` 恒定，`short=2/36/779/1395`（`p140-insmod-console.txt:393,481,880,1553`），即每次调用最多填 0 个（唯一 1 个是首调成功）；`feed ring id=16 chosen_entries=16384 base=0xbec0000 rw=0x0`（`:359`）——`rw=0x0` 也异常。feed16 IRQ 从未触发（`irqs=0`）。
- **为什么 M7 能用**：ring3 trap 包直接由 RNR 写入 CPU data ring，不经过 feed ring；RX 线程回收走 `rdp_recycle_buf_to_feed()`（`main.c:2212` 附近、`gen-src/rdp_subsystem/rdp_cpu_ring.c:1150-1171`）把缓冲回写 feed ring（`copystate` 的 `feed idx 208/173` 来自这条回收计数，不是 fill）。
- **影响**：非 trap 的 CPU 交付路径（默认流 host 动作 → q268 → t13/t14 copy → feed/ring）在真实规模流量下没有可用 feed 描述符，M7 无法暴露、M8 必然撞上。**需先定位 `alloc_and_assign` 失败原因（GBPM/pool 未初始化、`feed rw` 无效、host 缓冲池缺失等）并加计数**。

#### D4（P1）recycle ring 17/18 + kthread + IRQ52/53/54 未压测，且“谁向 ring17/18 投递”未闭环
- **代码**：`create_recycle_ring`（`main.c:3005-3043`）+ `rec_taskfn`（`:3216-3258`）+ `rec_irq_setup`（`:3338-3443`）；`create_rings` 在 `recycle_rings && stage==3` 时建 ring17(FEED_RCYCLE)/18(TX_RCYCLE)（`:3091-3180`，`:3172` 起）。
- **实际**：p140 两者 `created=1`、IRQ 注册成功，但全程 `freed=0/0 irqs=0/0 poll=0`（`p140-insmod-console.txt:702,1553`）；p141 同。`p140-final-state.txt` IRQ 52/53/54=0。
- **未知**：探针没有任何把“硬件回收缓冲”路由到 ring17/18 的额外配置；TX 侧走 `do_not_recycle=0`（硬件直接回收 FPM），RX 侧走 `rdp_recycle_buf_to_feed`，因此 ring17/18 可能永远无机投递。若生产要由 host 回收 FPM/GBPM，需要确认 stock/vendor：何时产生 recycle descriptor、ring17/18 的 consumer 期望什么。**不能把“ring 建好 + IRQ 挂上”当作 recycle 路径可用**。

#### D5（P1）TX 路径硬编码单口/单队列，FPM 硬件回收无验证
- **代码**（`main.c:1836-2099`）：
  - `xrdp_m3_tx_frame`（`:1836-1880`）：`drv_fpm_alloc_buffer(len,&fpm_bn)` → `drv_fpm_copy_from_host_buffer` → 16B `RDD_CPU_TX_DESCRIPTOR_DTS`：`first_level_q = tx.qm_q`（`:1856`）、`lan = 1`（**硬编码 :1861**）、`wan_flow_source_port = tx.port+1`（`:1862`）、`do_not_recycle = 0`（`:1863`）→ `drv_qm_cpu_tx(&desc, QM_QUEUE_CPU_TX_EGRESS=257)`（`:1868`）。**成功路径不再 `drv_fpm_free_buffer`**，失败才 free（`:1870`）——回收完全依赖硬件（`do_not_recycle=0`），而探针无 FPM free/alloc 计数。
  - `xrdp_m3_tx_setup`（`:1881-1938`）：`qbase=drv_qm_get_ds_start()`；`tx.qm_q=qbase+tx_port`（`:1895`）；`rdd_set_queue_enable(tx.qm_q,1)`（`:1896`）；`rdd_tx_flow_enable(tx.port+1, rdpa_dir_ds,1)`（`:1897`）；`rdd_basic_scheduler_cfg(ds, sched=tx_port, bbh_queue_index=tx_port)`（`:1916`）；`rdd_basic_scheduler_queue_cfg(ds, tx_port, {qm_q, sched=0, quantum=255})`（`:1927`）。失败时不回滚已使能的 queue/flow，且 `tx_setup` 失败仅 `pr_err` 继续 RX/LPORT（`run_stage3` `:8508-8513`）。
  - 自动应答仅在 `xrdp_m3_tx_rx_reply`（`:2044-2065`）处理 `ARP who-has board_ip`（`:1939-1975`）与 `ICMPv4 echo`（`:1976-2043`）；无 VLAN、无 ICMPv6/ND、无 SA 学习、无 ARP 缓存。
  - 参数校验：`tx_port` 只允许 0..3（`:1786-1787`），`tx_test` 0..100（`:1789-1790`），`tx_gap_ms` 0..5000（`:1791-1794`），`tx_delay_ms<=60000`。
- **实际**：p140 只验证 port1：`tx_test: 8/8 total_tx=12 errors=0`、`bbh_tx[1] ddrpd=ddrpkt=12 pddrop=0 stsdrop=0`（t=434.412596）；host 抓到 2 ARP reply + 2 ICMP reply + 8/8 主机回 ARP。其余 `bbh_tx[0,2..7]=0`。
- **问题**：`desc.lan=1` 与 `tx_port` 无关；对于 port0/2/3 是否必须改 `lan`、`first_level_q` 该填绝对 160+port 还是 DS 相对值（M3-DESIGN §4.4 自注“是否需改填 DS 相对值需板测确认”）、`bbh_queue_index=tx_port` 的端口映射，都只有 port1 样本。`bbh_tx[1]` 12→0（t=436.968740 的 stage3 diag）无解释：可能读清/寄存器瞬时值/被清，需确定后才能用该计数器做判据。

#### D6（P1）ring34 双映射只验证了 TC0→ring3；ring0/TC1 未验证；TC1 reason 不可达
- **代码**：`xrdp_m3_ring34_active()`（`main.c:730-738`）：`stage!=3` 必关；`ring34>=0` 按值；`-1` 时仅在 `recycle_rings!=0` 才开。`init_tables`（`:2244-2278`）用 `reason_tc` 把 `{32,33,34,37,45,6,5,11,51}` 映射 TC1，其余 TC0；`use34` 时 `TC0→RXQ3 (M3_CPU_LOW_RING)`、`TC1→RXQ4 (M3_CPU_HIGH_RING)`，否则全 `RXQ0`（`M3_RXQ=0`）。ring 实体：ring0 固定 64 项（`M3_DATA_ENTRIES=64`，`:3100-3121`），ring3/ring4 各 256 项（`:3045-3089`，`:3133` 起）。
- **实际**：p140/p141 均 `ring34=1`；64 包全部 ring3（TC0）。ring4 始终 0。原因：reason=16 ∈ TC0；TC1 集合里的 ARP(34)/ICMP(45)/DHCP(11) 等永远被更早的 vport SA-miss trap 截成 16；其它报文没有进入分类层。
- **未测**：`ring34=0`（`recycle_rings=0` + `ring34=-1` 或显式 0）时 64 项 ring0 + IRQ36(bit0) + `max_pkts` mask 行为，在 UBUS 修复后从未上板；M7 遗留清单第 2 条承认（`m7-final-status.md:41`）。
- **风险**：ring0 只有 64 项（远小于 stock 256），且 `xrdp_m3_irq_thread`（`:2115-2157`）在排空后写 ISR 清位再返回，期间新帧可能造成边缘丢失（ONESHOT 释放后补一次 hard 是否必然，未压测）；ring0 满载 64 项后的溢出/drop 计数未看。

#### D7（P1）`q268` 实际承接了默认流 COPY 路径；trap 与 copy 两条路径的分工没有对账
- **证据**：
  - p140：DQM 全局 `pushed=popped` 增长到 443/443、queued=0（`p140-accounting.md` §1），q268 PDFIFO 在 `0x808/0x909/0x101` 间以 WR==RD 变化；但探针只读 ring3/ring0，CPU 栈里看到的 64 包全是 reason=16 trap。Q268 上的数百帧去了哪里（t13/t14 copy 到哪条 ring/feed 缓冲）没有日志。
  - p141：主机 ARP/ICMP 进 q268 并堆积（`p141-summary.txt:32-38`），证明默认流 host 动作走 `CPU_RX_COPY_NORMAL` → q268 → t13/t14 搬运，与 trap 路径并行。
- **设计预期**：M3-DESIGN §4.2 行 0b 就是 `def_flow_action=host(2)` 的 default flow 设计，但 M7 只验证了“q268 被消费至空”，没有验证“q268 帧最终交付到 host 的哪条 ring、如何被用户态/协议栈看到”。
- **影响**：M8 若做“非 trap 的 host 交付”（例如让 CPU 收单播/协议报文而不是全 trap），必须先把 q268→copy→feed→ring 这条链讲清楚；当前 feed fill 又不通（D3），二者耦合。

#### D8（P1）LPORT/PHY/link_cfg 生产路径未执行
- **代码**：`lport_bringup`（`main.c:3936-4072`）先 `mac_dev_add/init/eee_set(0)/mtu_set/mac_dev_enable`；`if (phy_init)`（`:4028-4044` 附近）才 `phy_drivers_init()` + `xrdp_m3_phy_bringup()`（`:3770-3836`）；`if (link_cfg)` 才 `xrdp_m3_lport_link_cfg()`（`:3877-3927`）。默认 `phy_init=true`、`phy_poll=30`、`link_cfg=true`、`lport_ports=0x1`（`:161-179`）。
- **实际**：p140/p141 全部显式关掉（`link_cfg=0 phy_init=0 phy_poll=0`），`lport_ports=0xf` 把 port0..3 都做了 mac enable，但只有 LAN1 有链路/流量；`lport[0,2,3]` stats 全 0，`lport[1] rx_pkt=43007 tx_pkt=42603`（`:4079` 起的 `diag_lport_stats`）。EGPHY MDIO 写、auto-mdix、EEE、暂停帧、speed/duplex 均未在 p140 覆盖。详见 `docs/plans/M8-netdev-phy.md`（本文件不重复）。
- **异常**：`lport[1] rx_pkt≈43007` 与 CPU 只看到 64 帧严重不符，见 §4 U3。

#### D9（P2）stage3 顺序与文档 §3 表描述不完全一致（以代码为准）
- 文档 §3 描述：`…→tx_setup→run_m3_rx→lport_bringup→tx_test→diag_all`。
- 实际 `run_stage3()`（`main.c:8439-8617`）：`data_path_init`（`:8473`）→ post-enable hook（`:8479`）→ `cpu_redirect_apply`（`:8480`）→ clock gates（`:8482`）→ `ffc`（`:8484`）→ `enable_cpu_queues`（`:8486`）→ token credits（`:8496-8500`）→ `tx_setup`（`:8509`）→ `run_m3_rx`（`:8517`，内部 `init_tables/create_rings/irq_setup`，`M3-DESIGN.md` §3；`main.c:3569-3617`）→ 回收 kthread/work arm（`:8522-8533`）→ `tcam_setup`（仅 `tcam_trap && !tcam_post_lport`，`:8534-8542`）→ `lport_bringup`（`:8548`）→ `tx_reply_ready`（`:8550`）→ `tcam_setup`（`tcam_post_lport=1`，`:8556-8562`）→ `p139_rq0_probe`（`:8565`）→ `msleep(tx_delay_ms)`（`:8566-8570`）→ `tx_send_test`（`:8571-8572`）→ `sa_flush` dwork（`:8573-8583`）→ `diag_all`（`:8585`）→ live work（`:8586-8592`）→ trace/sample/exp arm（`:8593-8615`）。
- 差异意义：p140 的 `tx_test` 实际发生在 `stage3-complete` 之后 10 s（`tx_delay_ms=10000`），TCAM 实际在 LPORT 之后安装；`def_flow` 只存在于 stage3（stage5 因 `g_rx_flow_context_ptr==NULL` 跳过并 warn，`main.c:2739` 附近）——所以 stage5 复跑不能验证 def_flow 行为。

#### D10（P2）诊断/日志字段有会误导的读数
- `copystate` 的 `RX ring0 pkts=64` 是 `m3_rx_packets` 共享计数别名，实际 ring0 `idx=0/0`（`p140-accounting.md:110` 已注）；在 ring34 模式下看 `ring0 pkts` 会误以为 ring0 收到包。
- DQM 每队列诊断报 `gen-src/rdp_subsystem/xrdp_drv_dqm_ag.c:366/390 err=Out of range (-8)`（p140 DIAG tx_test/stage3 每行），该 diag 读 q256/257/258/267/268 的每队原始字段不可用，只能用全局 DQM 计数与 QM PDFIFO；`p140-accounting.md` 已把它当“已知 getter 越界读错误”。M8 若要以 per-q 计数作判据，必须先修这个 getter/换算。
- `bbh_tx[1]` 12→0（D5）；`lport[1] rx_pkt` 量级异常（D8/U3）；ARL `valid=0` 可能是几何读错（D2）。
- 文档小疵：`port/owrt-test/logs/p141-sha256.txt:13` 自记 `8a82d5ef…0cab9`，实际文件 sha256 为 `8f179087…ffe22e8`（自引用文件无法自洽，其他 p141 文件 sha 均与 `p141-summary.txt` 一致）；p140 清单全一致。

#### D11（P2）模块生命周期与可迭代性
- `xrdp_m3_exit()`（`main.c:9019-9139`）只停 work/kthread、清 IER/ISR、free_irq(0/16/17/18)，**不删除 ring0/16/17/18、不释放 BPM/GBPM、不回滚 LPORT/PHY/时钟门/data_path_init**（M3-DESIGN §3；`:9100-9108` 注释：ring17/18 被 RNR core1/core2 descriptor 引用，vendor delete 会释放 bogus DMA 地址，故保留）。`stage5` 明确假设冷启不可用（只能当 stage3 的补丁运行）。
- 后果：同一次上电 `rmmod`+`insmod` 未验证（重复创建 ring、LPORT 二次 init 风险）；M8 参数矩阵必须按“一次 HA 冷启 = 一次 insmod”规划（与 `M8-harness.md:332` 一致）。若 M8 要提升迭代效率，必须专门做 C6（ring 回收/重复加载）验证。

---

## 2. 实验与修改清单（按优先级）

> 通用约束：每次测试**全新 HA 冷启**（`M8-harness.md` Phase 4，约 2–3 min）→ CFE → `set_port 1` → `ldt`/`r` → runner insmod → 抓串口/日志 → postcheck → 断电。所有参数实验复用 `p140` ELF/ko（`k618p140.elf`，无需重打包）；改码实验重建 `m3-build`（全量 1–2 min、增量 10–20 s）+ `repack_m3.py`（2–5 s）。风险回滚的通用兜底：**硬件态不可软回滚，只能 HA 断电冷启**；保留 p140 ELF/ko 作为基线；任何新 ko 先过 `modpost unresolved=0`、main.c 0 warning、modinfo/vermagic 检查。
> 日志/证据落盘到 `port/owrt-test/logs/`（新文件，勿覆盖 p140/p141），做 sha256 清单；分析结论写 `port/xrdp/analysis/`（新文件）。

### 2.1 只需模块参数改动的板测（复用 p140 ko，零改码）

#### A1【P0】隔离 TCAM/default-flow 归因（1 轮冷启）
- **改动**：insmod 参数在 p140 基础上改：`tcam_trap=0 tcam_icmp=0 def_flow=0`，其余不变（保留 `tx_auto_reply=1 tx_test=8 link_cfg=0 phy_init=0`、`recycle_rings=1 ring34=1 max_pkts=64 diag=1 diag_ms=2000`、`early_trace=1 ...`）。
- **期望信号**：`init_flow_vport` 日志 `def_flow=0 control-run：default flow left all-drop` 类提示（`main.c:2705-2864` 中 def_flow=0 分支）；`tcam_trap=0` 跳过 tcam；RX#1..N 仍 `ring=3 vport=2 reason=16`；auto-reply 仍出现 4 帧；`tx_test 8/8`；`bbh_tx[1]=12`。
- **判定**：若 reason 仍全为 16 且 auto-reply/TX 正常 → 证明 M7 闭环**不依赖** TCAM/def_flow，D1 成立，可把 `tcam_*`/`context_cfg` 从“生产必需”降级为实验项；若出现 reason 变化或 RX 消失 → 证明 def_flow/TCAM 对当前路径有隐含作用，需回查默认流/TCAM 顺序。
- **失败假设**：(a) 无 TCAM 时 ARP 不再进 CPU（reason 非 16 或 RX 减少）→ trap 并非单纯 vport miss，或存在 TCAM/flow 联动；(b) `def_flow=0` 导致 default flow 全 drop 且 trap 包被丢 → 说明 vport trap 与 flow 分类有先后依赖。
- **风险/回滚**：无写风险（少写表）；只是参数不同，断电即回基线。**成本**：1 轮冷启（≈4–6 min 端到端，含 runner 65 s）。

#### A2【P0】旧 ring0/q256 映射复测（`ring34=0`，1 轮冷启）
- **改动**：p140 参数集 + `ring34=0`（同时建议 `recycle_rings=0` 或保留 1 均可；若保留 1，验证 `ring34=0` 时 ring17/18 仍创建但 ring0 映射生效）。
- **期望信号**：`xrdp_m3: tables programmed: reason[0..63]=TC0, TC/EXC[0..63]=RXQ0, vport[0..39]=CPU_OBJ0`（`main.c:2272-2277`）；`data ring0 ... entries=64`（`main.c:3100-3121`）；无 ring3/ring4 创建日志；`irq setup ... rx0` 只挂 virq36/bit0；RX 打印 `ring=0 ... reason=16`；`copystate` 中 `ring0 idx` 递增、`r3/r4=0`；IRQ36>0、IRQ39/40=0；auto-reply/TX 仍成立。
- **判定**：ring0 收满 ≥64 包且 `max_pkts` 正常 mask、无误报错、无卡死 → 旧映射路径在 UBUS 修复后成立；否则 ring0 是独立缺陷（容量 64、IRQ 逻辑、q256 路径）。
- **失败假设**：(a) 64 项 ring0 在 `max_pkts=64` 前被硬件覆盖/丢包（无 overrun 计数可看，仅凭 lport stats 与 RX 数对账）；(b) q256 路径或 IXR0 中断未触发（`q256 pdfifo` 停留）；(c) `rdd_cpu_rx_interrupt_coalescing_config(0,500,32)` 与 ring0 配合异常。
- **风险/回滚**：同 A1。**成本**：1 轮冷启。

#### A3【P0】关闭 mask + 加压：ring3 溢出、IRQ 再武装、lport 计数对账（1 轮冷启）
- **改动**：p140 参数集 + `max_pkts=0`（不再 mask IRQ）、`rx_budget=16`、`dump_limit=0`（少打印）、`diag_ms=1000`、`tx_test=0`、`tx_auto_reply=1`；host 侧连续 ARP/ICMP（如 100+ 帧、持续 30 s）与背景广播。
- **期望信号**：`copystate[stage3]` / `live[timer]` 的 `ring3 idx` 持续增长（读/写指针差接近 256 上限）、`rx_pkts` 与 host 发送数对账、`irqs` 随 coalescing(500 µs/32) 变化、无 `errs`；`lport[1] rx_pkt` 与 host 发包数、`ring3 idx` 三者可对账；`feed16` 水位与 `filled` 仍不动（D3 预期现象）。
- **判定**：(1) host 发 N 帧能全部被 ring3 收走（N>64，>256 时看溢出表现）；(2) IRQ 在无 mask 下不丢/不风暴；(3) 解决 `p140` 的 `lport rx_pkt=43007` vs CPU 64 的差异（是背景流量/mask 后仍入 ring 溢出、还是 lport 计数语义不同）。
- **失败假设**：(a) 无 mask 后 256 项 ring3 写满 → 硬件丢包/反压导致 lport `rx` drop/overrun 上升，或 t13 停；需看 `RAM` 中 ring3 `widx`、lport stats、`diag` 里 `RX_FLOW`/`DQM` 是否异常；(b) `max_pkts=0` 下 `xrdp_m3_r34_irq_thread`（`:2174-2238`）出现 ISR 清位竞态丢中断（RX 数 < host 发数、`irqs` 停滞）。
- **风险/回滚**：不加 mask 可能让 ring3 满并影响 CPU 收帧；但无写寄存器越权（仅参数）。断电回基线。**成本**：1 轮冷启（可把 host 压力脚本与 diag_ms 放长到 60 s，仍 1 轮）。

#### A4【P0】vport miss 动作语义探针（1 轮冷启）
- **改动**：p140 参数集 + `vport_sa_miss=2 vport_da_miss=2`（若 2=host；允许值 -1..3，`main.c:404-408`；先确认 2 在 RDPA 枚举里对应 host，p140 日志 `def_flow_action=2` 打印 `host(2)`，1=ACTION_TRAP）——或保守先用 `vport_sa_miss=0`（forward）与 `vport_da_miss=0` 对照。仅动 LUT 映射，保留 `tcam_trap=0 def_flow=0` 以减少变量（或按 A1 结论）。
- **期望信号**：`vport_cfg before/after` 行显示新 miss 值（`main.c:2796-2811` + `xrdp_m3_dump_vport_cfg`）；观察 RX 是否仍有包、`reason` 是否变化（host action 是否给 `reason=16/2`、是否改走 q268 copy）、ARP/ICMP auto-reply 是否还触发、`DQM/q268/DQM` 是否开始堆积。
- **判定**：明确 `sa_miss` 与 `reason` 的映射（16 是否专属 miss trap；host action 走哪条 reason）；若 `sa_miss=2` 时主机帧不再进 ring3 → 印证 D1/D7 的分工。
- **失败假设**：(a) `vport_sa_miss=2` 触发 copy 路径但 feed ring 不通（D3）→ 帧进 q268 后堆积/丢失（与 p141 类似）；(b) `sa_miss` 改变影响 `bridge_hash` 行为，导致丢帧；(c) 0/2 写入被 `rdd_ag_processing_vport_cfg_entry_set` 拒绝（rc 打印）。
- **风险/回滚**：仅写 VPORT_CFG 两个字段；断电复位。**成本**：1 轮冷启（可与 A1 合并为同一轮？**不能**——不同参数必须不同 insmod，而 stage3 不可重入，故各自 1 轮）。

#### A5【P1】TX 放大 + FPM 回收初探（1 轮冷启）
- **改动**：p140 参数集 + `tx_test=100 tx_gap_ms=0`（或 10）+ `tx_auto_reply=1`、`max_pkts=0`、`diag=1 diag_ms=1000`；注意 `tx_test=100` 会先发 100 帧再做 diag。
- **期望信号**：`tx_test: done sent=100/100 total_tx=104 errors=0`；`bbh_tx[1]` 在 tx_test 时刻应 ≈104；`tx: FPM alloc ... failed` 不出现；`DIAG tx_path`/`QM q257`/`DQM` 无丢弃；`early trace` 仍循环（t13/t14 未受干扰）。
- **判定**：100 帧突发 + 4 auto-reply 不出现 FPM alloc 失败、无 pddrop/stsdrop（若 diag 里可读）、host 抓到对应 ARP 请求/回包 → TX 队列/门铃在突发下可用；但 FPM 是否真被硬件回收仍需 C4（多轮复用/计数）。
- **失败假设**：(a) FPM 池在少量帧后耗尽（`drv_fpm_alloc_buffer` 失败）→ 证明 `do_not_recycle=0` 并没有回收，必须改 `do_not_recycle=1` + host free 或修回收；(b) 突发 100 帧压垮 QM 256 队列/DS 调度（`drv_qm_cpu_tx` 背压返回错）；(c) `bbh_tx[1]` 读数仍 12→0 之类的读清异常，无法记账。
- **风险/回滚**：多发包会短暂占用 FPM/队列；不发网络广播风暴；断电复位。**成本**：1 轮冷启。

#### A6【P1】LPORT/PHY 生产路径首测（1 轮冷启；建议放在 A1–A5 结论之后）
- **改动**：p140 参数集 + `phy_init=1 phy_poll=30 link_cfg=1`（保持 `lport_ports=0xf`；`link_cfg=1` 时必须 `phy_init=1`，代码只在 PHY 成功时 link_cfg）。
- **期望信号**：按 `main.c:3770-3836` 的日志：每口 MDIO reg0/1/9/10 前后值、`phy_dev_init` 两轮、`link=1 speed=1000 duplex=2`、`LINKCFG port=... rc=0`、`XLMAC RX_MAX_SIZE=...`（`main.c:3877-3927`）；`lport_bringup rc=0`；随后 RX/TX 仍通。
- **判定**：PHY 驱动能自行拉起 LAN1 link 并配置 MAC；否则 p140 的 Up 只是遗留态，生产不可依赖。
- **失败假设**：(a) EGPHY reset 后 link 不再起（PHY 驱动寄存器序列/时钟/GPIO 漏配，属于 `M8-netdev-phy.md` 的 PHY 专项）；(b) `cfg_set` 失败或 pause/EEE 写错；(c) 只有 port0 link=1、port1..3 link=0（p72 历史）；(d) PHY reset 影响 CFE/TFTP 口（LAN0=port0 是 CFE 口，注意避免把自己的管理口搞断——**建议不要对 port0 做 `link_cfg=1`/PHY reset 除非已确认 CFE 口不依赖它或采用可恢复流程**；若需测 port0，先与 harness/lead 确认，风险是失联只能 HA 断电）。
- **风险/回滚**：PHY/link 配置不可软回滚，且可能影响 CFE 口；断电复位。**成本**：1 轮冷启（建议先只 `lport_ports=0x2` 针对 LAN1，减少对 port0 的影响，再扩 0xf）。

> 说明：A1–A6 全是参数级，但每个参数集**各自需要 1 次冷启**；A2 与 A5 在时间上无依赖，可排不同板测轮次但受“唯一执行者锁”（`M8-harness.md` §5）串行。A1→A4→A2→A3→A5→A6 为推荐顺序。

### 2.2 需改码重建的项（按优先级）

#### C1【P0】定位并修复 feed ring 填充失败 + 加可观测计数
- **文件/模块**：主改 `port/xrdp/xrdp_m3_probe_main.c`（`feed_taskfn` `:3272-3302`、`xrdp_m3_diag_feed_ring`/copystate `:7029`/`:3328-3348` 附近）；若根因在生成层则涉及 `port/xrdp/gen-src/rdp_subsystem/rdp_cpu_ring.c`、`rdp_cpu_ring_inline.h`（通过 `port/xrdp/gen-src.py` 重新生成；这是 `rdp_subsystem` 一侧，不能直接手改生成物，需按仓库生成流程改源/补丁）。
- **要查**：`feed rw=0x0` 的原因（`rdp_cpu_ring_create_ring_ex` 返回的 rw 窗口是否该由 `rdd_ring_init`/驱动映射得到；对照 stock 的 feed ring `rw` 读数）；`alloc_and_assign_packet_to_feed_ring` 失败 rc（是 `bdmf_sysb_databuf_alloc` 无 pool、GBPM 未 reserve、还是 `feed_ring_descr->databuf_alloc` 未设/`buff_cache` 空）。建议先加只读诊断：打印 `feed_ring_descr->databuf_alloc`、第一次分配 rc、GBPM pool 统计，再决定改初始化还是改回收。
- **期望信号**：`copystate` 中 `feed16 filled` 随 `fill calls` 增长（每轮 ≥1 直至 1024/次，`short` 不再恒等于 calls）；`idx` 读写差反映水位；`feed16 irq_ok=1 irqs>0`（当水位低于低水位 12288 时触发，需要先把 16384 项填满）；`feed ring ... rw=!=0`。
- **判定**：`fill calls` 之后 `filled` 累计 ≥ `feed_entries`（16384）且 ring16 不丢描述符；kthread 20 ms 轮询下无长期饥饿。
- **失败假设**：池资源不足（GBPM 池被 p140 的 16383 线性缓冲占满/需额外 reserve）、`rdp_databuf_alloc` 依赖的 `bdmf_sysb` 未在 GPL 环境初始化、或 `rw` 窗口需通过 `bcm_ubus_config`/`rdp_cpu_ring_*` 映射。
- **风险/回滚**：feed ring 一旦真填满 16384 缓冲，会在 GBPM 池占 16383 个线性 buffer（M3-DESIGN §3/§6.4 已记录泄漏与池耗尽风险）；M8 应同时加卸载/重置时的缓冲释放策略或在测试后仅靠冷启清理。保留 p140 基线 ko；新 ko 只在 `m3-build` 新目录构建。**成本**：1 次增量构建（~10–20 s 若只改 main.c，改 gen-src 则 1–2 min）+ 1 轮冷启。

#### C2【P0/P1】TCAM 命中可观测化与路径归因工具
- **文件**：`port/xrdp/xrdp_m3_probe_main.c`（只读 diag 增加 TCAM/IC 计数）、`port/xrdp/gen-src/rdp_subsystem/`（若需读 IC debug counter 寄存器则改生成层/新增只读 helper）。
- **内容**：利用 stage3 `diag=1` 已开启的 `rdd_ic_debug_mode_enable(1)`（`main.c:8490`），加只读读取 TCAM/IC hit counter（US flow 表 / IC debug counters）的 dump；或在 `xrdp_m3_tcam_add_rule` 后打印 context/ct_idx 表与命中前后计数；不改 RX 主路径。
- **期望信号**：`DIAG tcam ... hits` 在 ARP 流量前后变化；若 hits=0 → D1 实锤；若 hits>0 但 reason 仍为 16 → 揭示 TCAM 与 vport miss 的动作覆盖关系（context/priority/trap_reason 字段语义）。
- **判定**：能解释“规则在表里、lookup ctx_match=1，但 CPU reason 不变”。
- **失败假设**：debug counter 地址/使能未知（需要读 stock `rdd_tcam_ic.c`/寄存器文档）；`rdd_ic_debug_mode_enable` 只影响计数不影响行为。
- **风险/回滚**：只读诊断，不改写集；保留 p140 行为。**成本**：1 次构建 + 1 轮冷启。

#### C3【P0，长期核心】SA 学习 + 稳态转发路径落地
- **文件**：`port/xrdp/xrdp_m3_probe_main.c`（`init_flow_vport` `:2705-2864`、`add_vport_bridge_hash` `:2357-2415`，新增参数如 `sa_learn`/`arl_learn`、可选 `vport` 字段配置）；必要时 `port/xrdp/gen-src/rdd/rdd_bridge.c`、`rdd_ag_processing.c`（了解 vport cfg/ARL 学习字段；改生成层需走 gen-src.py 与符号审计）。
- **内容**：对照 stock/vendor 初始化顺序（roadmap：GPL `rdd_bridge_ports_init`、`rdd_ag_processing`、`rdd_tcam_ic`、`rdd_common`、`rdp_cpu_ring` 的学习/aging/hash 配置；参考既有分析 `analysis/steady-arp-path.md`、`stock-host-extra*.md`、`host-init-diff.md`、`trap-result-audit.md`、`trap-trigger.md`、`trap-window.md`：这些文件就是为 SA/trap 归因准备的，M8 需由他人复核后引用）。设计步骤：
  1. 先只读核对 ARL 读取（`arl_geom` 是否用对表；p140 `tbl_num=3 tbl_size=256 base=256 entries=1024` 是否与 `g_hash_cfg` 一致）→ 排除“假 valid=0”；
  2. 找出 host 侧让 vport 进入 learning 的配置（可能是 `vport_cfg` 的 lookup/learn 组合、`hash` context、或 flow cache 启用；目前代码完全没写）；
  3. 加参数 `vport_sa_miss`/`sa_learn` 等做 A/B；先在 `tcam_trap=0 def_flow=0` 下验证“同源 MAC 第二帧不再进 ring3、而是被硬件转发/学习”；
  4. 然后验证 ARL `valid` 增长、`reason=16` 计数下降、`lport`/bridge 转发计数变化，以及 host↔LAN 端到端（非 trap 的 L2/L3 转发）。
- **期望信号**：`DIAG ARL summary valid>0`；同一流第二帧不再 `RX#` 打印（`rx_pkts` 不随之增长）或被分类到预期队列；`q268/copy` 路径按设计承载 host 帧；无异常丢包。
- **判定**：在保留 p140 最小闭环回归通过（`stage3` + ring3 trap 仍可作为兜底）的前提下，开启学习后实现稳态转发；否则明确“SA 学习需 stock 额外 host 配置/当前 GPL 探针无法独立完成”，把缺口登记为 M8 阻塞项。
- **失败假设**：(a) ARL 表更新需要 hw flow-cache/SA 状态机由 RNR 固件在特定 flow 配置下写入，当前 `def_flow=host` 把所有帧截走导致永不学习；(b) 学习字段在 `rdd_bridge` 生成层缺失/需修改 RDD 写集；(c) 学习与 `ACTION_TRAP` 不兼容，需要改为 `sa_miss=forward+learn` 并重新验证 trap 兜底路径；(d) ARL 读几何问题（diag 误报）。
- **风险/回滚**：learning 写硬件表/可能改变转发行为；一旦开启后链路行为变化需 HA 断电；保留 `sa_learn=0` 默认保持 M7 基线。**成本**：静态调研（读 stock/GPL 源，不占板）+ 1–2 次构建 + 至少 2–3 轮板测（先学习开关，再稳态端到端）。建议与 `M8-netdev-phy.md` 的 netdev 包装分工：始终用探针模块做底层实验，不先接 netdev。

#### C4【P1】TX 多口泛化 + FPM 回收验证 + 可重复压测钩子
- **文件**：`port/xrdp/xrdp_m3_probe_main.c`（`tx_frame` `:1836-1880`、`tx_setup` `:1881-1938`、`tx_send_test` `:2066-2099`、新增 sysfs/参数 `tx_loop`/`tx_port` 多口支持、FPM alloc/free 计数、失败回滚）。
- **内容**：确认 `desc.lan=1`（`:1861`）语义并改为按 `tx_port`/配置；确认 `first_level_q` 需绝对或 DS 相对值（M3-DESIGN §4.4）；多口循环 `tx_port=0..3`（各自 `qm_q=160+port`、flow `port+1`、scheduler/bbh=`port`，先确认端口物理映射与 link）；加 FPM alloc/free 计数与可重复触发（sysfs 写 N 次或 `tx_test` 多批），验证 `do_not_recycle=0` 是否真回收（若失败则评估 `do_not_recycle=1` + host `drv_fpm_free_buffer` 的替代路径）。
- **期望信号**：多口 `tx: ready port=... qm_q=...` + 对应 `flow[0x10x] valid=1`；每口 `tx_test` 成功、`bbh_tx[port]` 有计数；重复 N 批（如 10×100 帧）无 FPM alloc 失败、FPM 池水位稳定；`bbh_tx` 读数重复性可解释（明确是否 read-clear，若是则在 tx_test 后立刻读并记录）。
- **判定**：至少 LAN1 稳定，port0/2/3 的 `lan/first_level_q/bbh` 语义被板测验证；FPM 回收有正面证据（或不通过则改用 host free 路径）。
- **失败假设**：`lan=1` 对其它口错误（无出帧/计数在别的 `bbh_tx[n]`）；`first_level_q` 非绝对（队列不消费）；FPM 不回收导致池耗尽；不同口 PHY/link 未起（依赖 A6/PHY 专项）。
- **风险/回滚**：多发帧/改 TX 描述符可影响出线流量；保留 `tx_test=0 tx_auto_reply=0` 默认关；断电复位。**成本**：1 次构建 + 1 轮冷启（含多口参数矩阵则 2–3 轮）。

#### C5【P2】LPORT/PHY 生产化（与 `docs/plans/M8-netdev-phy.md` 协同）
- **文件**：`port/xrdp/xrdp_m3_probe_main.c` 中 `lport_bringup`/`phy_bringup`/`lport_link_cfg`（`:3770-4072`）或 `port/drivers/phys/*`（若根因在驱动）。
- **内容**：按 `M8-netdev-phy.md` 的 A 路线，在探针栈上补齐 PHY/link/multi-port，更新默认参数（`phy_init=true/link_cfg=true/phy_poll=30`，`lport_ports` 改为生产掩码）。本文只给数据面依赖：LPORT 路径必须可重复冷启验证；与 A6 参数测试互补（A6 只验证现有代码，C5 修缺陷）。
- **判定/信号**：见 A6；另需端口 up/down 重协商、EEE/暂停帧、MTU 与 XLMAC `RX_MAX_SIZE` 一致、4 口同时 link。
- **风险**：CFE 管理口风险（见 A6）；不重复展开。

#### C6【P2】rmmod/重复加载与 ring/FPM/GBPM 资源回收
- **文件**：`port/xrdp/xrdp_m3_probe_main.c`（`xrdp_m3_exit` `:9019-9139`、ring 删除路径）、`gen-src/rdp_subsystem/rdp_cpu_ring.c`（ring delete）。
- **内容**：评估恢复 ring0/16/17/18 删除（注意 M3-DESIGN `:9100-9108` 的 vendor delete bogus DMA 风险注释）、FPM/GBPM 缓冲释放、LPORT 不可逆边界文档化；至少提供“检测到已有 ring 则复用/报错”的保护，避免同启动二次 insmod 静默破坏。
- **判定**：同一次冷启内 `rmmod+insmod` 后 stage3 可重复且无新 error/无环泄漏；否则把“每轮冷启”固化为正式约束并在 runbook 强化。
- **风险**：删 ring 可能触发 RNR descriptor 悬挂→hlist/panic；需在冷启试验；**高优先仅在未来需要提高迭代效率时做**。

#### C7【P2】诊断缺陷修复（让判据可信）
- **文件**：`port/xrdp/gen-src/rdp_subsystem/xrdp_drv_dqm_ag.c`（或生成源）修 DQM per-q 越界 `-8`（`:366/390`）；`port/xrdp/xrdp_m3_probe_main.c`（`copystate` 标签 `:7029`、`diag_arl` 几何 `:2432-2509`、`diag_lport_stats` `:4079`、`bbh_tx` 读清说明、`diag_tx_path` `:5253`）。
- **内容**：DQM 每队字段按实际 AG 结构/偏移读取；把 `RX ring0 pkts=64` 改名或单列 `m3_rx_packets`；ARL 读表几何与 `g_hash_cfg`/stock oracle 对齐并打印实际基址/索引计算；lport stats 明确是否含 trap 前/接收全量并加只读说明；BBH_TX 计数器明确读语义（读清？双采样）。
- **判定**：M8 各实验判据不再依赖已知坏读数（DQM per-q、bbh_tx 12→0、lport 43007）。
- **风险**：改生成层需重新生成并重跑符号审计；纯只读诊断，无行为风险。**成本**：1 次构建 + 可与 C1/C2 同轮验证。

---

## 3. 子任务包（并行/串行、写域、板测轮次与成本）

### 3.1 写域与串行约束（关键）
- **所有代码改动都落在同一个 `port/xrdp/xrdp_m3_probe_main.c`**（9,148 行）——这决定“改码任务”默认必须**串行**（单一所有者），或分 git worktree 并行后按序 rebase/合并（本工作区当前不是 git 仓库，`git status` 报 not a git repository；并行改同文件风险极高，**建议 M8 初期采用单代码所有者串行队列**）。
- 可并行的只有**无共享写域**的只读/分析/上板通道：分析文档（`port/xrdp/analysis/m8-*.md`）、上板日志（`port/owrt-test/logs/*` 新文件）、只读 stock/GPL 源码调研（不写 `main.c`）、参数级板测（不改码）。
- board 资源（板子+COM9 relay+TFTP+HA+Windows 抓包）是**唯一执行者锁**（`M8-harness.md` §5）；所有板测轮次串行执行，不能并行上板。
- 代码构建写域：`port/xrdp/m3-build*/`（构建输出）、`port/xrdp/xrdp_m3_probe.ko`、`port/owrt-test/k618p*.elf`（repack 产物）；构建期间不要与其它代理并发改 `port/xrdp/modules.order`（harness 提示临时移走再放回）。

### 3.2 子任务包清单

| 包 | 内容 | 依赖 | 写域（仅列具体路径） | 建议所有者/并行性 | 板测轮次 |
|---|---|---|---|---|---|
| WP0 | 冻结 M8 参数矩阵、日志判据与证据清单；核对本文引用；协调 board 锁 | 无 | `docs/plans/M8-xrdp-data-plane.md`（仅本文件，已交付） + `port/xrdp/analysis/m8-*.md`（新文件） | lead/分析者；可并行 | 0 |
| WP1 | 参数级归因 A1 + A4（TCAM/def_flow 隔离；vport miss 语义） | 无（复用 p140 ELF） | `port/owrt-test/logs/p140*-m8-a1*`、`m8-a4*`（新文件）；`port/xrdp/analysis/m8-trap-attribution.md` | 板测执行者（串行占锁） | R1, R2（各 1 冷启） |
| WP2 | 参数级 ring0 映射 A2 + 无 mask 压力 A3 | WP1/A1 结论可并读（A2 独立） | 新日志 `m8-a2*`、`m8-a3*`；`analysis/m8-ring-mapping.md` | 板测执行者（串行） | R3, R4 |
| WP3 | 参数级 TX 放大 A5 + PHY/link 首测 A6 | A5 独立；A6 建议在 WP8/PHY 所有者确认后 | 新日志 `m8-a5*`、`m8-a6*`；`analysis/m8-tx-stress.md` | 板测执行者（串行） | R5, R6 |
| WP4 | **C1** feed ring 根因 + 计数（+ C7 中 feed/DQM 读修复可合并） | 无（可先写码，板测排后） | `port/xrdp/xrdp_m3_probe_main.c`（`:3272-3302` 等）、若需生成层 `port/xrdp/gen-src/rdp_subsystem/rdp_cpu_ring*.{c,h}` + `port/xrdp/gen-src.py`（按仓库流程） | 代码所有者（串行队列 1）；编译产物 `m3-build-m8-c1/` | 改码后 1 轮（R7） |
| WP5 | **C2** TCAM 命中计数只读诊断 | 可与 WP4 合并避免两次构建；或独立 | `port/xrdp/xrdp_m3_probe_main.c`（tcam/diag 段）、gen-src 只读 helper | 代码所有者（串行） | 可并入 R7 或单独 1 轮 |
| WP6 | **C3** SA 学习/稳态路径（最大项） | 需 stock/GPL 静态调研（WP9）先出结论；改码排 WP4/WP5 后 | `port/xrdp/xrdp_m3_probe_main.c`（`init_flow_vport`/hash/参数）、可能 gen-src/rdd 生成层 | 代码所有者（串行）；建议拆成“静态调研(可并行) + 改码(串行)” | R8（参数/首次学习）+ R9（稳态端到端） |
| WP7 | **C4** TX 多口 + FPM 回收验证 | 改码排 WP6 后或独立分支 | `port/xrdp/xrdp_m3_probe_main.c`（tx 段） | 代码所有者（串行） | R10 |
| WP8 | **C5** PHY/link 生产化 + netdev 接口输入 | 与 `docs/plans/M8-netdev-phy.md` 对接 | `port/xrdp/xrdp_m3_probe_main.c`（lport 段）或 `port/drivers/phys/*`、`port/xrdp/xrdp_m3_netdev*`（新文件，若走 netdev） | 独立所有者（与 WP4-7 写域不重叠时并行） | R11（与 A6 错开/合并） |
| WP9 | 只读源调研：stock 4.1.51/GPL `rdd_tcam_ic`/`rdd_bridge`/`rdd_ag_processing`/`rdp_cpu_ring` 中 SA 学习、ARL、feed 分配、ring17/18、TCAM context 语义；复核 `analysis/steady-arp-path.md`、`host-init-diff.md`、`trap-*.md` | 无 | `port/xrdp/analysis/m8-*.md`（新文件，只读） | 分析者；**完全可并行**，不占板、不改码 | 0（纯静态） |
| WP10 | **C6/C7** 生命周期/诊断清理（按需） | C1/C4 之后 | `port/xrdp/xrdp_m3_probe_main.c`（exit/diag） | 代码所有者（低优先） | R12（可选） |

### 3.3 板测轮次与单次成本

单次成本（来自 `M8-harness.md` 实测）：
- **HA 冷启到 root**：约 2–3 min（off 12 s + on→CFE ≈23 s + `ldt` ≈2–5 s + TFTP 43 MB + 内核 ≈70–90 s）。
- **runner 执行**：`p140_run.py` ≈65 s（含 HOLD_MS=46 s）；抓包/日志落盘另计。
- **构建**：全量 ko 1–2 min（p140 clean 113 CC ≈73 s）；增量单文件 10–20 s；`repack_m3.py` 2–5 s；参数实验 0。
- 结论：**参数级一轮（不改码）≈4–7 min 端到端**；**改码一轮 ≈6–10 min**（含 10 s–2 min 构建）。每轮必须 HA 冷启（`stage3` 不可重入，`rmmod` 不能替代），且一次冷启只能测一组 insmod 参数。

| 轮次 | 内容 | 类型 | 预计耗时 | 前置 |
|---|---|---|---|---|
| R1 | A1（tcam_trap=0 def_flow=0 隔离） | 参数 | ~5–7 min | p140 ELF |
| R2 | A4（vport_sa_miss 语义） | 参数 | ~5–7 min | R1 结论（可调整取值） |
| R3 | A2（ring34=0 ring0/q256） | 参数 | ~5–7 min | p140 ELF |
| R4 | A3（max_pkts=0 压力 + lport 对账） | 参数 | ~6–8 min（HOLD 加长） | R3 可并行读 |
| R5 | A5（tx_test=100 突发/FPM 初探） | 参数 | ~5–7 min | p140 ELF |
| R6 | A6（phy_init=1 link_cfg=1，建议先 `lport_ports=0x2`） | 参数 | ~6–9 min（PHY 轮询 +30 s×2/口，注意 phy_poll=30 会 sleep） | WP8 确认端口安全 |
| R7 | C1+C2+C7（feed 修复 + TCAM 只读计数 + 诊断修复） | 改码 | ~8–10 min | 构建完成、modpost 审计通过 |
| R8 | C3a（SA 学习开关/第一帧学习验证） | 改码 | ~8–10 min | WP9 调研结论 + R7 回归通过 |
| R9 | C3b（稳态端到端：非 trap 转发/学习后流量） | 改码/参数 | ~10–15 min（需 host 生成 L2/L3 流量、长 HOLD） | R8 |
| R10 | C4（TX 多口/重复批/FPM 回收） | 改码 | ~8–10 min | 至少 A5 完成；多口需 R6/PHY |
| R11 | C5/A6 回归（PHY/link 生产参数、4 口） | 参数/改码 | ~8–12 min | WP8 |
| R12 | C6（可选，重复 insmod） | 改码 | ~8–10 min | 仅当需要提高迭代效率 |

> 可合并/拆分说明：每轮只应有一个主变量，否则判据不可归因；R7 可以把纯只读 diag 合并是为减少冷启次数，但须在日志里按块区分。R9/R10 若需多次注入流量，可在同一轮用 sysfs/diag_timer（`diag_ms`）延长 HOLD 采集，避免多次冷启。

---

## 4. 现存未知（需上板/查寄存器才能定论）

| 编号 | 未知问题 | 需要什么才能定论 | 关联 |
|---|---|---|---|
| U1 | TCAM `tcam_trap=2` 规则是否命中？若无，是规则 key（`ingress_port` 编码/vport 字段）、优先级、`context_cfg` 还是 vport SA miss 先于 TCAM 生效？ | TCAM/IC hit counter 只读 dump（C2），或 A4 改 `vport_sa_miss` 后观察 reason | D1 |
| U2 | ARL `valid=0/1024` 是真无学习，还是 `diag_arl` 几何/基址读错？ | 对照 `g_hash_cfg` 与 stock oracle 重新算 arl_geom；读实际 ARL 槽位；查 stock `rdd` ARL 表布局 | D2 |
| U3 | `lport[1] rx_pkt=43007 / tx_pkt=42603`（p140）与 CPU 仅 64 包 / TX 12 帧的量级差；是否背景流量、`max_pkts` mask 后 ring 溢出、或 lport stats 计数语义/偏移问题？ | A3 同时记录 host 发帧数、lport stats、ring3/ring0 指针、diag 时间；查 `mac_dev->stats_get` 偏移 | D8/D10 |
| U4 | `bbh_tx[1]` 12（t=434.412596）→0（t=436.968740）：读清？硬件清零？还是 diag 抓取了不同实例/队列？ | 连续两次紧邻采样；查 BBH_TX debug counter 读语义/stock 用法；C7 | D5 |
| U5 | `do_not_recycle=0` 的 FPM 缓冲是否真被硬件回收？池耗尽阈值与实际回收路径？ | A5 突发 + C4 的 FPM alloc/free 计数/水位；失败则评估 `do_not_recycle=1` + host free | D5 |
| U6 | feed ring `rw=0x0` 与 `alloc_and_assign_packet_to_feed_ring` 失败的根因；GBPM/缓冲池初始化缺什么？feed ring 是否真正被 t13/t14 copy 路径依赖？ | C1 只读诊断 + 对照 stock `rdp_cpu_ring`/GBPM reserve；查 `bdmf_sysb_databuf_alloc` 前置条件 | D3 |
| U7 | ring17/18（FEED_RCYCLE/TX_RCYCLE）的合法生产者是谁？当前是否根本没有硬件路径向它们投递？ | 静态调研 WP9 + 运行中观察 QM/RNR recycle ring 配置；stock/vendor 驱动中 ring17/18 的配置调用 | D4 |
| U8 | `ring34=0` 的 ring0(64 项)+q256 映射在 UBUS 修复后是否工作；ring0 是否容量不足；q256/IRQ36 是否正常？ | A2 | D6 |
| U9 | TC1→ring4 是否有实际可达的 reason？若 SA-miss trap 存在，ARP(34)/ICMP(45) 等永远被截为 16，ring4 永不使用；生产是保留 stock 映射还是统一到 ring3？ | C3 之后复测；作为架构决策由 lead 定 | D6 |
| U10 | q268/默认流 host 动作的帧最终去往哪条 ring/缓冲？p140 的 443 个 DQM 帧与 ring3 的 64 个 trap 帧为何并存、如何分流？ | 跟踪 t13/t14 copy 至 host ring、feed ring 读写指针（`copystate`/`live` feed idx 与 q268/PDFIFO 同步采样）；C1 修复后复测 | D7 |
| U11 | `desc.lan=1`、`first_level_q=160+port`、`bbh_queue_index=port` 对 port0/2/3 是否正确；`first_level_q` 该用绝对值还是 DS 相对值？ | C4 + 多口 `tx_test`/`bbh_tx[n]` | D5 |
| U12 | `dqm` per-q getter `-8` 是偏移/宽度错还是队列索引越界？修复后 per-q `dqm_valid` 是否与全局一致？ | C7；对照 AG 生成头 `xrdp_drv_dqm_ag.c` 与 stock diag | D10 |
| U13 | PHY 初始化/link_cfg 在 4 口上是否可控，尤其 port0（CFE/TFTP 口）是否会被 EGPHY reset 影响管理链路？`phy_poll/phy_init` 默认路径的真实行为？ | A6（先 LAN1 only）+ WP8 的 PHY 专项；`M8-netdev-phy.md` 并行 | D8 |
| U14 | 同一冷启内 `rmmod`+`insmod` 是否安全；ring/FPM/GBPM 泄漏量；stage5 补丁路径是否可用于后续实验？ | C6；或明确固化为每轮冷启 | D11 |
| U15 | `p140`/`p141` 的 `early_trace` 128/128 32 周期说明 t13/t14 循环正常；但“q268 已排空”是否足以推出“稳态转发/大流量不丢”？ | 需 A3/R9 持续流量下看 DQM/PDFIFO/RIX/trace 和丢包计数 | D2/D7 |

---

## 5. 文档与日志证据矛盾（明确标注）

| 编号 | 文档说法 | 日志/代码事实 | 结论/处理 |
|---|---|---|---|
| X1 | `port/xrdp/analysis/m7-final-status.md:40` 与 `M3-DESIGN.md` §29.5：“p140 依赖 `tcam_trap=2 tcam_post_lport=1 context_cfg=1` + unknown-SA/trap 路径把 ARP/IPv4/IPv6 送 ring3”；§29.4/§29.3 把 TCAM 规则安装列为证据链 | p140 TCAM 规则安装于 t=421.908–422.163，之后 RX#2–#32（t=425.838–427.393）全部 `reason=16`（非 context 的 `trap_reason=2`）；p141 `tcam_trap=0` 同样 reason=16；M3-DESIGN §4.2 行 0b 明确 def_flow host 动作预期 `trap_reason=flow(2)` | **TCAM 在当前配置下未被证明参与任何一帧 trap**；实际是 vport `sa_lookup_miss=ACTION_TRAP`。文档应改为“vport miss trap 生效；TCAM 规则存在但效果未观测到（待 C2 定论）”，M8 以 A1+A4 验证。 |
| X2 | p140 文档/日志把 `copystate` 的 `RX ring0 pkts=64` 与 ring0 关联 | `p140-accounting.md:110` 已注：是 `m3_rx_packets` 共享计数别名；`copystate[early-dump]` 里 `ring0 idx 0/0`、`r3=1(idx 64/207)`（`p140-insmod-console.txt:1553`） | 文档已自我更正；M8 不要把 ring0 计数当真实收包证据；建议 C7 改标签。 |
| X3 | p140 TX 记账以 `bbh_tx[1] ddrpd=ddrpkt=12` 作为 12 帧全部出线证据（`p140-accounting.md:85`） | 2.5 s 后 stage3 diag 读 `bbh_tx[1] ddrpd=0 ddrpkt=0`（`p140-accounting.md:87` 括号保留）；代码/诊断无清零调用记录 | `p140-accounting.md:87` 已承认差异但未解决；12 的“瞬时快照”只能证明 tx_test 时刻计数，不可作长期稳定判据，需 U4/C7。 |
| X4 | `M3-DESIGN.md` §3 表把 stage3 顺序写为 `data_path_init→…→tx_setup→run_m3_rx→lport_bringup→tx_test→diag` | 代码 `main.c:8439-8617` 在 `run_m3_rx` 之后有 recycle arm、tcam（可前可后）、`tx_reply_ready`、`p139_rq0_probe`、`msleep(tx_delay_ms)`（p140 为 10 s）再 tx_test；TCAM 默认 `tcam_post_lport=1` 在 lport 后（`:8556`） | 文档顺序为简化描述，非错误但会误导读时间线（如 RX#1 早于 TCAM 安装、早于 LPORT done）。M8 引用时间线时以代码行号/日志时间戳为准（D9）。 |
| X5 | `M3-DESIGN.md` §4.2 行 0b/0c 设计 default flow/TCAM 为 reason 来源（`trap_reason=flow(2)`） | 实测全部 CPU RX 为 reason=16；def_flow 日志写入的 `trap_reason=2` 未在任何 RX 帧上体现 | 设计意图与实际到达路径不一致；D1/D2 需在 M8 定论是“未命中”还是“被更早 trap 覆盖”。 |
| X6 | `m7-final-status.md:40` 把 SA 学习列为“未验证”，但同上把 trap 归因于 TCAM，暗示 TCAM 是送 CPU 主因 | 代码 `xrdp_m3_init_flow_vport` 里 `sa_lookup_miss=ACTION_TRAP` 是送 CPU 的直接可见配置；gen-src 无 learn API；ARL valid=0 | 应把 SA 学习缺失与 TCAM 归因分开记录；M8 的 C3 是主项，A1/C2 是其归因前提。 |
| X7 | `M3-DESIGN.md` §3 退出行为：“不删除 ring（feed/data/17/18）……不释放 BPM/GBPM” | 与代码 `main.c:9100-9108` 注释一致（ring17/18 保留，vendor delete 风险）；`M8-harness.md:332` 也写 rmmod 不可替代冷启 | 无矛盾；但 M8 计划必须把“每轮冷启”当硬约束（§3.3），否则参数矩阵无法执行；C6 仅作为提高效率的可选项。 |
| X8 | `p141-sha256.txt:13` 自记 `8a82d5ef…0cab9` | 实际文件 sha256 `8f179087…ffe22e8`（`sha256sum` 核对）；p141 其余文件与 `p141-summary.txt` 一致 | 文档瑕疵（自引用文件不可能自洽）；不影响 p140/p141 结论；M8 证据清单对脚本自身只记实际 sha 或排除自引用。 |
| X9 | `M3-DESIGN.md` §29.3 引 p140 `lport[1]` stats 与 §29.4 判据只列“RX/IRQ/q268/TX/auto-reply/host 抓包”，未提 `lport[1] rx_pkt=43007` | 同一日志 `diag_lport_stats` 显示 lport[1] rx_pkt=43007 / tx_pkt=42603，而 CPU RX=64、TX=12 | 未被文档讨论的量级异常（U3）；可能说明大量帧未进 CPU（未 trap/在 mask 后仍被硬件处理/计数语义不同），M8 A3 必须对账，否则“最小闭环”的覆盖范围会被高估。 |

---

## 附：本文引用行号索引（便于复核）

- `port/xrdp/xrdp_m3_probe_main.c`：参数 `:141-423`（`lport_ports :161-163`、`phy_init :165-167`、`phy_poll :169-171`、`link_cfg :177-179`、`def_flow :185-187`、`def_flow_action :189-191`、`tx_port :194-196`、`tx_test :198-200`、`tx_auto_reply :202-204`、`tx_gap_ms :218-220`、`tx_delay_ms :222-224`、`feed_entries :232-234`、`clk_gate_off :245-247`、`skip_ubus_reconfig :248-250`、`bridge_hash :253-255`、`tcam_trap :269-271`、`tcam_icmp :272-274`、`tcam_post_lport :275-277`、`context_cfg :279-281`、`recycle_rings :287-289`、`ic_timeout_us :294-296`、`ic_max_pkt :298-300`、`ring34 :301-303`、`sa_flush_ms :308-310`、`CDLY :414-416`）；`ring34_active :730-738`；`tcam_add_rule :468-576`；`tcam_setup :578-655`；`enable_cpu_queues :444-456`；`tx_parse :1785-1806`；`tx_frame :1836-1880`（`lan=1 :1861`、`do_not_recycle=0 :1863`、`wan_flow_source_port :1862`、`drv_qm_cpu_tx :1868`）；`tx_setup :1881-1938`（`qm_q :1895`、`queue_enable :1896`、`tx_flow_enable :1897`、`sched :1916`、`queue_cfg :1927`）；`arp_reply :1939-1975`；`icmp_reply :1976-2043`；`tx_rx_reply :2044-2065`；`tx_send_test :2066-2099`；`irq_hard :2101-2113`；`irq_thread :2115-2157`；`r34_irq_hard :2159-2172`；`r34_irq_thread :2174-2238`；`reason_tc :2225-2242`；`init_tables :2244-2278`；`bridge_hash :2357-2415`；`diag_arl :2432-2509`；`init_flow_vport :2705-2864`（`def_flow skip :2739`、ctx :2766、vport :2796-2811、bridge hash :2827）；`create_feed_ring :2866-2952`；`create_recycle_ring :3005-3043`；`create_r34_ring :3045-3089`；`create_rings :3091-3180`；`rec_taskfn :3216-3258`；`feed_taskfn :3272-3302`；`feed_irq_hard :3304-3318`；`rec_irq_setup :3338-3443`；`irq_setup :3445-3547`；`run_m3_rx :3569-3617`；`phy_bringup :3770-3836`；`lport_link_cfg :3877-3927`；`lport_bringup :3936-4072`；`diag_lport_stats :4079`；`diag_cpu_rings :4330`；`diag_bbh_tx :5131`；`diag_tx_path :5253`；`diag_all :5590`；`run_stage3 :8439-8617`（`data_path_init :8473`、`tx_setup :8509`、`run_m3_rx :8517`、`tcam_post_lport :8556`、`tx_test :8571`、`diag_all :8585`）；`xrdp_m3_init` 校验 `:8619-9017`（`enable_writes :8949-8952`；`ring34` 校验 `:8887-8892`）；`xrdp_m3_exit :9019-9139`。
- `port/xrdp/gen-src/rdp_subsystem/rdp_cpu_ring.c`：`rdp_cpu_fill_feed_ring :1113-1147`；`rdp_recycle_buf_to_feed :1150-1171`；`rdp_databuf_alloc :1193-1214`；`alloc_and_assign_packet_to_feed_ring` 调用 :1126；`rdp_cpu_ring_inline.h:221-238`。`gen-src/rdd/rdd_data_structures_auto.h:8506`（`UNKNOWN_SA=16`）；`gen-src/rdd/rdd_stubs.h:50`（`rdd_unknown_sa_mac_cmd_cfg`）；`gen-src/rdp_subsystem/xrdp_drv_dqm_ag.c:366,390`（`-8` diag 读错）。
- 证据文件：`port/owrt-test/logs/p140-insmod-console.txt:25,183,277,359,383,386,393,481,702,880,1013,1553`；`p141-insmod-console.txt:22,181,273,379,389,459,728,792,810`；`p140-summary.txt`；`p141-summary.txt:32-38,47,59`；`p140-final-state.txt`；`p141-sha256.txt:13`；`port/xrdp/analysis/m7-final-status.md:40-41`；`p140-accounting.md:6,80,85,87,95-96,104,108-113`。
