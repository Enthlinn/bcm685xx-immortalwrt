# XRDP CPU TX path audit — p117/p118 negative TX vs stock GPL init chain

状态: task-71 只读分析；未修改 `port/xrdp/xrdp_m3_probe_main.c`、ko、immortalwrt、support、rdpa-core。
基线: `port/xrdp/xrdp_m3_probe.ko` 6,207,768 B sha256 `361be0c18740967985dbb2e1d55fa232f32c1ae844a630d17a22b440b8ead5a4` (m3-2026-12-24-ingf, 47 params, GPL)。

## 0. 结论先行

1. **p117/p118 的 TX 阴性结果不能判定为“CPU TX 软件路径坏了”**：两次运行中 `lport_ports=0xf` 的 4 个 PHY 全部走满 30 轮×100 ms 超时（p118 console 81-84 行每口约 7.4 s；p117 `board-p117-insmod.txt:401` 同样约 7.1 s），`phy->link=0`，`link_cfg` 全部跳过；`tx_test` 在 1237.49–1241.08 s 以无链路状态发出 8 帧。p118 主机侧 pktmon 同期发了 131 个 ARP，板上 ring3 只看到 1 个早期 IPv6（1212.67 s），未见 ARP；所以“无回包”至少被 PHY link=0 和 RX trap 两个问题叠加放大。
2. **静态对照没有发现 PD/QM 描述符层面的确定性错误**：`xrdp_m3_tx_frame()` 的字段、`drv_qm_cpu_tx(q257)` 内联实现、QM group4 配置（q257/bb2/task0/pd_base 0x490/upd_base 0x478/en1）以及 rnr2 预启用上下文都应与 stock 一致（详见 §1、§2）。8 帧发送后 `QM_PD_INDIRECT_CTRL[0]=0x01010101`（cmd=1/done=1/error=0），说明 QM 已接收间接写 doorbell。
3. **但现有诊断不足，不能证明 TX 到达 QM/RNR2/BBH**：`QM q257 total_valid pkt/byte=0/0`、`bbh_tx[0..8]` 全 0；DQM `popped` 在 p117 由 7→15、p118 由 8→16（均 +8），而 `pushed` 同期分别 +11、+18（夹有主机 ARP 流量），单看 DQM 不能区分这 8 帧是 tx_test 还是背景流量。关键是**没有读 `QM q257` 的 PDFIFO_PTR**，`rnr2` 的 `prof_sts=0x0001a000` 只打印了 raw，未解码；按位定义解码为 `idle_no_active_task=1`、`curr_thread=6`、`active=0`，说明此刻 rnr2 停在 thread 6（interrupt coalescing）而不是正在跑 thread 0，需进一步确认是“队列已空所以 idle”还是“t0 从未被唤醒”。
4. **建议 p119 的顺序**：先把目标口的 PHY link 拉起来并确认 `link_cfg` 生效（否则不上 TX 结论）；再加只读诊断（q257 PDFIFO_PTR、q161、QM group4/RNR2 PC/prof 解码、DS scheduler/BBH 映射回读、lport 计数器前后差），最后才在 link=1 下重跑 8 帧 + pktmon。

## 1. stock CPU TX 初始化链 vs probe 静态对照

### 1.1 stock 侧（GPL/vendor 路径）

- **CPU TX 发包入口/描述符**：`kernel-4.1.45/kernel-include/sdk/rdp-include/target/rdpa/rdpa_cpu_ex.c:1400-1538`；`CPU_MAP_DS_INFO_TO_RDD` 宏在 `:742-760`，用 `_rdpa_egress_tm_lan_port_queue_to_rdd()` 把 `info->port`/`queue_id` 映射成 `first_level_q`；`:1478` 调 `rdd_cpu_tx_set_packet_descriptor()`；`:1493` 调 `drv_qm_cpu_tx(..., QM_QUEUE_CPU_TX_EGRESS/INGRESS, ...)`。FPM 分支字段在 `port/rdpa-core/rdp_subsystem/rdd_cpu_tx.h:84-118`（`packet_length`、`first_level_q`、`lan=1`、`wan_flow_source_port`、`buffer_number_0_or_abs_0=pbuf->fpm_bn`、`payload_offset_or_abs_1=pbuf->offset`、`abs=0`、`valid=1`）。
- **QM group4 → image_2 t0（CPU_TX_UPDATE_FIFO_EGRESS）**：`port/xrdp/gen-src/rdp_subsystem/data_path_init.c:2168-2191`（`#ifndef CPU_TX_RING`）：`start_queue=end_queue=QM_QUEUE_CPU_TX_EGRESS(257)`、`pd_fifo_base=IMAGE_2_CPU_TX_EGRESS_PD_FIFO_TABLE_ADDRESS>>3`、`upd_fifo_base=IMAGE_2_CPU_TX_EGRESS_UPDATE_FIFO_TABLE_ADDRESS>>3`、`rnr_task=IMAGE_2_CPU_IF_2_CPU_TX_UPDATE_FIFO_EGRESS_THREAD_NUMBER(0)`、`rnr_bb_id=get_runner_idx(cpu_tx_runner_image)`、`rnr_enable=1`，随后 `ag_drv_qm_rnr_group_cfg_set(qm_rnr_group_4, ...)`。DS 队列 160..end 在 `:2028-2051` 逐个 `drv_qm_queue_config/enable`（257 不在 skip 列表内）。
- **image_2 上下文**：`port/xrdp/gen-src/rdd/rdd_init.c:590-635`；thread1（CPU_TX_UPDATE_FIFO_EGRESS）写 R9=257、R10=`BB_ID_QM_RNR_GRID(27)`、R11=`IMAGE_2_CPU_TX_EGRESS_UPDATE_FIFO_TABLE_ADDRESS(0x23c0)`、R12=`(thread3<<4)+9(0x39)`、R16=`image_2.cpu_tx_update_fifo_wakeup_request<<16`；thread3（CPU_TX_EGRESS）写 R9=257 | ((`BB_ID_DISPATCHER_REORDER` + (`DISP_REOR_VIQ_CPU_TX_EGRESS`<<6))<<16)、R10=3 | (credit_table<<16)、R8=`IMAGE_2_CPU_TX_EGRESS_PD_FIFO_TABLE_ADDRESS`。`data_path_init.c:1181` 调 `drv_rnr_cores_addr_init()`；`data_path_init.c:1460-1461` 调 `dispatcher_reorder_viq_init(DISP_REOR_VIQ_CPU_TX_EGRESS)`。
- **DS 调度器 → BBH 映射**：`port/xrdp/gen-src/rdd/rdd_scheduling.c:42-116` 的 `rdd_bbh_queue_init()`（由 `rdd_init.c:1012` 从 `rdd_data_structures_init()` 调，`data_path_init.c:1269` 进入）在 `XRDP_BBH_PER_LAN_PORT` 下写 DS BBH destination：q0=40, q1=34, q2=36, q3=38, q4=32, q5=42, q6=44, q7=46；`rdd_scheduling.c:215-233` 的 `rdd_set_queue_enable()` 写 runner 阈值向量位。`rdd_basic_scheduler.c:45-100` 的 `rdd_basic_scheduler_cfg()` 把 `bbh_queue_index` 转成 BB id（如 1→34，字段 bits25-30），并写 BBH queue descriptor（`rdd_ag_ds_tm.c:74-85` 只写 scheduler index/type 两字段）；`rdd_basic_scheduler.c:130-172` 的 `rdd_basic_scheduler_queue_cfg()` 写 QM 队列表（q161 对应 sched1/slot0/bbh_queue1/quantum 255）并 enable。
- **r18 初始化后的 wake 值**：`port/xrdp/gen-src/rdd/rdd_cpu_rx.c:133-136` 在 `ring_id == TX_RCYCLE_RING_ID` 时写 `ag_drv_rnr_regs_cfg_cpu_wakeup_set(cpu_tx_runner_image, RECYCLE_INTERRUPT_COALESCING_THREAD_NUMBER=6)`；`CFG_CPU_WAKEUP.THREAD_NUM` 是 4-bit 线程号，不是位图，故 stock 初始化后 rnr2 wake 也应是 6（与 p117/p118 一致）。

### 1.2 probe 侧逐项对照

| 项 | stock | probe 实际 | 结论 |
|---|---|---|---|
| QM group4 | `data_path_init.c:2168-2191` 配 q257/bb2/task0/en1 | `data_path_init()` 走同一生成文件；p118 live 打印 `rnr_grp[4] start=257 end=257 pd_base=0x490 upd_base=0x478 bb=2 task=0 en=1` | 一致（只读回读确认） |
| image_2 上下文 | `rdd_init.c:590-635` | p118 console:13 预启用 core2 raw `01010000 1b000000 ... c0230000 39000000 ... 0000e409`；按 MWRITE_32 swap 还原后 R9=257,R10=27,R11=0x23c0,R12=0x39,R16=0x09e40000 | 一致 |
| DS 队列/调度器 | 遍历 160..end 配置；`_rdpa_rdd_sched_alloc` 首个空闲 sched | `xrdp_m3_tx_setup()` `main.c:1679-1720`：qbase=`drv_qm_get_ds_start()=160`，`tx.qm_q=160+tx_port=161`，`rdd_set_queue_enable(161,1)`，`rdd_basic_scheduler_cfg(ds, tx_port=1, {bbh_queue_index=1,dwrr=0})`，`rdd_basic_scheduler_queue_cfg(ds, 1, {qm_queue_index=161, queue_scheduler_index=0, quantum=255})`；p117:195 日志 `tx: ready port=1 vport=2 qm_q=161 bbh_channel=1 sched=1 quantum=255 ds_start=160` | 结构一致；**未回读 DS 调度器/BBH 表**，且硬编码 sched index=tx_port，需 p119 回读验证 |
| PD 构造 | `rdd_cpu_tx_set_packet_descriptor` + `rdpa_cpu_ex.c:1435,1478,1493` | `xrdp_m3_tx_frame()` `main.c:1634-1677`：`drv_fpm_alloc_buffer\(len,&fpm_bn\)`，`drv_fpm_copy_from_host_buffer(frame, fpm_bn&0xffff, len,0)`，`first_level_q=tx.qm_q`、`packet_length=len`、`buffer_number_0_or_abs_0=fpm_bn&0x3ffff`、`payload_offset_or_abs_1=0`、`bn1=0`、`lan=1`、`wan_flow_source_port=tx.port+1`、`do_not_recycle=0`、`color=0`、`abs=0`、`valid=1`；`drv_qm_cpu_tx(&desc, QM_QUEUE_CPU_TX_EGRESS=257,0,0)` | 字段与 stock 一致；**注意**：`drv_fpm_copy_from_host_buffer` 返回值被忽略，p119 应检查返回值，避免拷贝失败时把旧/未初始化 FPM 数据送入 TX |
| 队列使能 | enet `rdpa_egress_tm_ex.c:1381/1435` 使能 DS 队列 | `rdd_set_queue_enable(161,1)` `main.c:1699` | 调用存在；建议读 runner 阈值向量 word5 bit1 回读 |
| TX 测试帧 | enet 通过 pbuf/sysb 发 | `xrdp_m3_tx_send_test()` `main.c:1849-1883`：广播 ARP request，src=`02:00:00:00:00:01`，who-has `host_ip`；`tx_test` 8 帧间隔 500 ms | 测试帧合法；但 p118 捕获中 `board_mac_any=0`，证明没有帧上线 |
| PHY/link | stock enet 正常 link 后发送 | `xrdp_m3_phy_bringup()` `main.c:3548-3610`：port0..3 各 30×100 ms，超时再 pass2+30×100 ms；p118 各口约 7.4 s 全超时，link_cfg 跳过 | **未满足 TX 前提** |

### 1.3 已排除的伪问题

- `wake=6` 不是“t1+t2 位图”，而是 `CFG_CPU_WAKEUP.THREAD_NUM=6` 的 4-bit 线程号（`rdd_cpu_rx.c:133-136`；`XRDP_RNR_REGS_AG.c:310-326`），stock 初始化也写 6。
- `ring=0` 的 RX 行是 `xrdp_m3_dump_pkt()` 硬编码 `M3_DATA_RING`（`main.c:1494-1513`）打印的，不是重复处理 ring3 包；p118 的两个计数来自同一 ring3 帧（`main.c:1984-1985` 同时累加 ring34 与总 `m3_rx_packets`）。
- `xrdp_m3_diag_feed_ring()` 对 DDR feed base `0xbdc0000` 做 `ioremap` 会周期性触发 `__ioremap_prot` WARNING（p118 console 及旧串口 1207.27-1207.39），是诊断路径问题，与 TX 无直接关系，p119 应改为 virt_to_phys/跳过 DDR 映射，避免刷屏。

## 2. p117 / p118 证据对照（数据与日志位置）

### 2.1 两次运行共同点

- 参数：`stage=3 enable_writes=1 lport_ports=0xf rx_budget=16 dump_limit=16 max_pkts=64 diag=1 recycle_rings=1 feed_entries=16384 ring34=1 clk_gate_off=1 ic_timeout_us=500 ic_max_pkt=32 diag_ms=2000 tx_port=1 tx_test=8 tx_gap_ms=500 tx_auto_reply=1 board_ip=192.168.1.77 host_ip=192.168.1.100 link_cfg=1`（p117 还带 `ring34=0`/无 tcam；p118 带 `def_flow=1 def_flow_action=2 tcam_trap=2`）。
- `data_path_init` 返回 0；`rdd_ic_debug_mode_enable(1)` 回读 1；token credits rc=0/ret=0；`run_m3_rx()` 成功，ring3/4 IRQ 建好（p118 console:45 `ring34 irq setup done rx3=39 rx4=40 bits=0x18 rc=0 ier=0x19`）。
- `LPORT bring-up done rc=0 (added=4 enabled=4)`（p117:638；p118 console:92 附近），但 PHY 全部超时。p118 CFE 启动日志曾有 `CFE> Port 1: EGPHY:GMII:0x2 - Link Up 1000 Mbps Full duplex`（`board-p118-insmod.txt:6515`），说明启动阶段 port1 有过 link，Linux probe 初始化后反而全 0，优先排查 PHY/XLMAC 复位/初始化顺序与主机实际插口对应关系。
- 8 帧都“发送成功”：`tx_test: done sent=8/8 total_tx=8 errors=0`（p117:655；p118 console:98）。

### 2.2 TX 栈读数（p117 与 p118 一致）

- QM q257：`total_valid pkt/byte=0/0 dqm_valid=0/0 ... raw f@060=0`（p117:657；p118 console:100）；q257 ctx raw@c04=`0x00000e00`（`agg_dis=1,fpm_ug=3, copy_ddr=0,ddr_copy_dis=0,excl=0`）。
- QM 间接写：`QM_PD_INDIRECT_CTRL[0] raw@600=0x01010101`，解码 `queue_num=257 cmd=1 done=1 error=0`（p117:689；p118 console:129）。这只证明 doorbell 被 QM 接收。
- DQM 全局：p117 post-lport `pushed=0xca(202) popped=7` → tx 后 `pushed=0xd5(213) popped=0xf(15)`（p117:643,661；+11/+8）；p118 post-lport `pushed=0xfa(250) popped=8` → tx 后 `pushed=0x10c(268) popped=0x10(16)`（p118 console:103-104；+18/+8）。`popped` 恰好 +8，但 `pushed` 增量大于 8，说明测试期间仍有背景包（或 DQM 计数包含其他队列），**不能据此判断 8 帧 TX 成功**。
- `bbh_tx[0..7]` 在 p117（p117:681 起）与 p118（console:115 起）全部计数器为 0（`srampd/ddrpd/pddrop/stscnt/msgcnt/...` 全 0）。
- `rnr2`：`gctl=0x01ffe701 wake=6 int_ctrl=int_mask=0 pc_sts=0x00001ddb`（p117:679）或 `0x00000c6f`（p118 console:112），`prof_sts=0x0001a000`。按 `RNR_REG_PROFILING_STS` 字段（trace_write_pnt bits0..12, idle bit13, curr_thread bits14..17, active bit18, overrun bit19）：`0x1a000` → trace_wp=0, **idle=1**, **curr_thread=6**, active=0, overrun=0。当前 probe `xrdp_m3_diag_rnr_core_detail()`（`main.c:4736-4787`）只打印 raw/AG 未解码，p119 应直接解码该值。
- `lport[1]` 计数：p117 `rx_pkt=42863 tx_pkt=42435 tx_byte=2716000`（p117:695-696）；p118 `rx_pkt=44708 tx_pkt=44382 tx_byte=3199314`（console:132-133）。数值在万级且并非按本次 8 帧变化，明显是启动/CFE 或旧配置遗留计数（lport0/2/3均为0），p119 必须做发送前后 delta、并在测试前清零/记录基线。

### 2.3 主机侧与链路

- p118 pktmon 捕获正常：`P117_ADAPTER ifIndex=20 ... status=Up speed=1 Gbps`，ETL 61582 B，76 轮探测，`P117_ARP_SUMMARY host_req_to_board=131 board_reply_to_host=0 board_req_tx_test=0 board_mac_any=0`（`port/owrt-test/logs/p118-capture-console.txt:1,5,7,12`）；所有 ARP 为 `00-E0-1A-5C-24-A6 > FF-FF-FF-FF-FF-FF` 请求 `192.168.1.77`。主机确实发出了帧，但没有看到板的 `02:00:00:00:00:01` 或任何板 MAC。
- p117 捕获工具失败：`P117_ERROR pktmon start failed rc=87`（`p117-capture-console.txt`），p117 无线上抓包，不能单独推出“没发包”；p118 抓包成功但仍无板帧。
- 板上 RX 侧：p118 `RX#1 ring=0 vport=2(LAN1) src_port=43 reason=16 size=120 dst=33:33:00:01:00:02 src=00:e0:1a:5c:24:a6 etype=0x86dd`（console:80 附近，时间 1212.67 s），之后无 ARP；与主机 131 ARP 不符。结合 PHY link 全 0，最可能是 PHY 初始化后链路断开，主机 ARP 根本没到达 XLMAC。

### 2.4 日志文件不一致提醒

- `p118-run-console.txt` 的 p118 新运行时间轴为 1205.875–1241.76 s；但 `board-p118-insmod.txt` 时间轴为 1109.987–1261.69 s，文件中没有 `1205.875` 的 loaded 行，`grep 'data_path_init returned'` 也无结果，包含的是**另一份更早的模块运行**日志（如 1207.245 的 live timer 与 p118 新运行时间重叠不一致）。本报告的 p118 新运行证据一律以 `port/owrt-test/logs/p118-run-console.txt` 为准，`board-p118-insmod.txt` 仅引用 CFE 启动行和旧实例尾部作旁证；后续请让测试脚本给每次 p118 日志唯一文件名并校验 `loaded` 时间戳，避免拿错日志。

## 3. 仍不能下结论的事项（按优先级）

1. **P0 — 目标口 link=0 的原因**：所有 4 口 PHY bring-up 都走满 30+30 轮轮询且 `link=0`，但 CFE 启动时 port1 曾 link up。需确认主机实际插在哪个口（CFE `Port 1` 是 0-based 还是 1-based、板口丝印与 lport/portindex 对应），并对比 stock/Linux enet 对 LPORT/PHY 的初始化顺序（`mac_driver_init` 后 PHY 驱动 `phy_dev_init`、`bus_drv_get`、MDIO 地址/`meta_id`，以及 `lport_mdio22_rd` 两次 `LPORT MDIO transaction failed`）。
2. **P1 — QM q257 PDFIFO 是否被 RNR2 t0 消费**：当前没读 `QM_PDFIFO_PTR(q257)`。若 tx 后 wr/rd 不变化或 pending>0，说明卡在 QM→RNR2 group4；若 PDFIFO 已清空但 bbh_tx=0，则卡在 RNR2 t0→DS→BBH。
3. **P1 — RNR2 是否真正执行 thread0**：`prof_sts=0x1a000` 显示 idle/curr_thread=6；需要确认这是空闲态还是 thread0 未被唤醒。可先只读回读 rnr2 `CFG_CPU_WAKEUP/PC_STS/STALL/IDLE` 并解码，并在受控 `enable_writes` 下尝试通过 `ag_drv_rnr_regs_cfg_cpu_wakeup_set(2,0)` 手动唤醒 t0 观察 PDFIFO 是否流动（需单独参数开关）。
4. **P2 — DS queue 161 → sched1 → BBH q1(34) → LPORT1 映射是否实际生效**：当前没有回读 `RDD_DS_TM_SCHEDULING_QUEUE_TABLE`、`RDD_BASIC_SCHEDULER_DESCRIPTOR`、`RDD_DS_TM_BBH_QUEUE_TABLE` 和 `RDD_QUEUE_THRESHOLD_VECTOR`；另需核对 `rdd_bbh_queue_init()` 的 `q1=BB_ID_TX_XLMAC0_1_2P5G(34)` 与板载 port1 实际 XLMAC 是否一致（老 `tx-analysis.md` 的 R1 端口映射疑点未完全消除）。
5. **P2 — TX 诊断自扰**：`diag_feed_ring` ioremap DDR WARN、`lport` 累计计数非零、`tx_test` 期间背景 ARP 进入 DQM，都会污染读数；p119 应分离：先清基线、只发 8 帧、前后各 dump 一次，避免 `diag_ms` 定时器同时跑。

## 4. p119 最小诊断 + 修复草案（本任务未实施）

### 4.1 先决条件（不改 TX 代码也应先做）

1. 在主机侧确认网卡 carrier=1、对端板口与 `tx_port` 对应；板上用 `diag=1` 只跑 LPORT/PHY（可先 `stage=3` 到 LPORT 后 `rmmod`，或加参数跳过 TX/加 `lport_only`），确认 `PHY port=N ... link=1 speed=1000 duplex=full` 且 `link_cfg` 真执行（日志不应只因 link=0 跳过）。
2. 修复/绕开 `lport_mdio22_rd` 失败：确认 PHY 地址（port1 应是 addr 2，与 `p72` 的 port0 addr1 一致）、`meta_id`、MDIO 总线初始化顺序；p118 的两次 MDIO failure 发生在 `mac_driver_init` 前后，需定位是哪个读操作失败以及是否影响 EGPHY 配置。
3. 给 `tx_test` 加链路门禁：若选中 `tx_port` 的 `phy->link==0` 或 `link_cfg` 未生效，打印 `TX skipped: link down` 并跳过，避免再次产生“sent=8/8 但无链路”的假阳性。

### 4.2 只读诊断增量（不改数据面语义）

- **QM q257 PDFIFO**：`ag_drv_qm_pdfifo_ptr_get(257,&wr,&rd)` 或原始读 `QM_BLOCK.addr[0]+0x6000+257*4`（`XRDP_AG.h` QM_PDFIFO_PTR 偏移 0x6000；`port/xrdp/gen-src/rdp_subsystem/xrdp_drv_qm_ag.c:2807-2830`）。同时在 `tx_test` 前后打印 q161、q257、q268 的 `pdfifo` 和 `QM_PD_INDIRECT_CTRL`。
- **RNR2 解码**：在 `xrdp_m3_diag_rnr_core_detail()` 增加 `prof_sts` 解码（trace_wp/idle/curr_thread/active/overrun）及 `CFG_CPU_WAKEUP` 线程号语义打印；tx 前后各一次。
- **DS/BBH 回读**：在 `xrdp_m3_diag_tx_path()` 增加 `RDD_QUEUE_THRESHOLD_VECTOR`（word5 bit1 对应 q161）、DS scheduling queue table q161（sched1/slot0/bbh_queue1）、`RDD_BASIC_SCHEDULER_DESCRIPTOR` entry1（bb=34）、BBH queue table q1 destination=34 的只读回读（用生成 AG getter 或 raw）。
- **VIQ/credit**：保留并打印 `DISP_REOR_VIQ_CPU_TX_EGRESS(19)` 与 `CPU_TX_INGRESS(20)` 的 credit/qsize/trgt/dest（`port/xrdp/xrdp_m3_probe_main.c:4192-4197` key_viqs 已含 19/20，但 p118 console 未见 `DIAG dis viq` 段，需确保完整日志落盘）。
- **统计 delta**：`tx_test` 前后各读一次 `bbh_tx[0..7]`、`lport[0..3] stats`、DQM global、QM q257；发送前记录/清零 `lport` 计数并只比较差值。建议 `tx_test` 时暂停 `diag_ms` 定时器或设 `diag_ms=0`，避免 live 日志混入。
- **修复 `diag_feed_ring` 的 DDR ioremap**：对 DDR 地址不要 `ioremap`（`virt_addr_valid`/直接 `memcpy` 或跳过），消除 `__ioremap_prot` WARNING。

### 4.3 条件式修复候选（按 p119 读数决定）

1. **若 q257 PDFIFO pending>0 且 `wr` 随 8 帧增长**：QM 已入队但 RNR2 t0 不消费。检查 image_2 t0 context 是否在 `rdp_block_enable` 后被改写（读回只读寄存器/预启用仅能证明启用前）；对比 stock `data_path_init` 后 `rnr_group_4` 的 `pd_fifo_base/upd_fifo_base` 与 image_2 PD FIFO 表物理地址（`0x23c0` etc）；在受控参数下测试手动 wake thread0。
2. **若 PDFIFO 清空、rnr2 曾运行 thread0 但 bbh_tx=0**：检查 DS q161 调度器/BBH 映射回读；重点核对 `rdd_basic_scheduler_cfg` 写入的 BBH destination 是否被 `rdd_ag_ds_tm_bbh_queue_descriptor_set` 或后续 init 覆盖，以及 `rdd_bbh_queue_init()` 的 q1→BB34 是否适合板载 port1 的实际 XLMAC。
3. **若 BBH TX counter 增加但主机无帧**：再查 XLMAC/LPORT MAC TX enable、端口 mux、`link_cfg` 是否写入正确 speed/duplex（当前 link=0 时全部跳过），以及 `cf_pkt`/XLMAC 统计；不要先改 RNR 固件。
4. **若 PDFIFO 根本没有写入**：核对 `drv_qm_cpu_tx()` 的 `QM_PD_INDIRECT_CTRL` 队列号与 descriptor 字序；probe 与 stock 用同一内联，但需确认 `qm_pd_cnt`/门铃路径在 6.18 下的 `writel` 顺序与 stock 运行结果一致（可对照 p89 stock oracle 的 q257 状态日志）。

### 4.4 p119 验收矩阵（建议）

| 测试 | 条件 | 通过标准 |
|---|---|---|
| A: link 修复 | 只跑 LPORT/PHY + 主机 pktmon | 选中 `tx_port` 的 `phy->link=1`、`link_cfg` 执行、主机看到板 LINK/ARP |
| B: TX 单帧/8 帧 | link=1、`diag_ms=0`、`tx_test=8` | `q257` PDFIFO wr/rd 变化可解释；`bbh_tx` 计数 +8；主机 pktmon 看到 8 帧 src `02:00:00:00:00:01`（或至少 1 帧） |
| C: RX trap/回复 | `tcam_trap=2`、`tx_auto_reply=1`；主机 `arping 192.168.1.77` | ring3 收到 ARP、`tx.arp_replies` 增加、主机见 reply；再测 ring0/ring34 两条路径 |
| D: 回退 | 失败后 `rmmod` / 重启；不写 eMMC | 无 eMMC 写入、LPORT 不可逆时以重启恢复 |

## 5. 关键源码/日志索引

- Probe TX：`port/xrdp/xrdp_m3_probe_main.c:1634-1677`（`xrdp_m3_tx_frame`）、`:1679-1720`（`xrdp_m3_tx_setup`）、`:1722-1825`（ARP/ICMP 回复）、`:1849-1883`（`tx_send_test`）、`:4829-4846`（`diag_tx_path`）、`:4736-4787`（`diag_rnr_core_detail`）、`:3548-3610`（`phy_bringup`）、`:6184/6221/6228-6230`（stage3 顺序）。
- Probe 配置/构建：`port/xrdp/Makefile:6-9,54-58`；`port/rdpa-core/sdk-flags.mk:30-34`（`XRDP_BBH_PER_LAN_PORT`、`BCM6858`、`FIRMWARE_LITTLE_ENDIAN` 等；仅过滤 `CONFIG_DHD_RUNNER`）。
- Stock CPU TX：`kernel-4.1.45/kernel-include/sdk/rdp-include/target/rdpa/rdpa_cpu_ex.c:742-760,1400-1538`；`port/rdpa-core/rdp_subsystem/rdd_cpu_tx.h:84-118`；`port/xrdp/gen-src/rdp_subsystem/data_path_init.c:1181,1460-1461,2028-2051,2168-2191`；`port/xrdp/gen-src/rdd/rdd_init.c:590-635,1012`；`port/xrdp/gen-src/rdd/rdd_cpu_rx.c:124-136`；`port/xrdp/gen-src/rdd/rdd_scheduling.c:42-116,215-233`；`port/xrdp/gen-src/rdd/rdd_basic_scheduler.c:45-100,130-172`；`port/xrdp/gen-src/rdd/rdd_ag_ds_tm.c:74-85`。
- p118 新运行：`port/owrt-test/logs/p118-run-console.txt:9,13,59-88,92,97-98,100-133`；`port/owrt-test/logs/p118-capture-console.txt:1-14`。
- p117：`port/owrt-test/logs/board-p117-insmod.txt:195,401,638,643,646,655,657,661,679,681,689,695-696`；`port/owrt-test/logs/p117-capture-console.txt`（pktmon start rc=87）。
- CFE 启动 port1 link：`port/owrt-test/logs/board-p118-insmod.txt:6515`（注意 2.4 的日志时间轴不一致提醒）。
