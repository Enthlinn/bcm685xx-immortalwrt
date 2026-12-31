# p137 计数、ring0 与 feed16 精确记账审计

范围：只读 `port/owrt-test/logs/p137-*` 与当前源码，未改源码/ko/板卡。日志行号均指 `port/owrt-test/logs/p137-insmod-console.txt`（除特别注明）。

## 0. 结论速览

1. **q268 total_valid=176 与 dqm_valid=174 相差 2，正是 image1 PDFIFO 2 个 pending 槽（slots 2/3，serial 37/36）**；不是计数器矛盾。
2. **DQM global 197/23/174 可完全拆分**：q257（TX 8 帧）pushed/popped=8/8，q256（2 个 CPU_RX trap）2/2，q268（CPU_RX_COPY_NORMAL）187/13；全系统当前 queued 174 全在 q268。
3. **q268 累计有 13 个 PD 被 QM 从 DQM pop 并写入 PDFIFO**（PDFIFO WR 相位 1；UPDATE group8 WR/RD=5/5，13 mod8=5）。**t14 的 5 次可观测 update 写入均被及时读走；t13 只从 PDFIFO 读走 11 个相位，剩 slots 2/3 两个 valid PD 未清**，与 stock q268 消费后清 valid 的对照一致。
4. **ring0 `pkts=2 irqs=2` 是统计别名**：`m3_rx_packets`/`m3_irq_count` 被 ring0 与 ring3/4 的 ISR 共享累加。ring0 自身 r/w=0/0 且全程无 RX#3/#4，2 个包全在 ring3 trap（RX#1 415.896 size212、RX#2 420.496 size120）。
5. **feed16 `idx=2/0` 不是 feed 空或耗尽**：预填 16383 槽后硬件 read=2、write=0，仍有 16382 个已发布可用槽，**第 3 个条目（槽 2）可用**。`filled=1` 来自首次 fill 与首个 recycle 的竞态；之后每次消费都经 `rdp_recycle_buf_to_feed` 回填，硬件 write 要累计 128 次 recycle 才 flush，所以 `rdp_cpu_fill_feed_ring` 看到 shadow 满而在后续返回 `BDMF_ERR_NO_MORE`，不是 GBPM/内存不足。
6. **probe 的 ring16/feed 结构、容量、IRQ 与 stock 相同**；probe 缺的 `bdmf_pbuf_init`/`bdmf_sysb_headroom_size_set` 在 XRDP 下为空桩/写常量，feed 走 GBPM，不构成 feed 或冻结根因。

## 1. 口径与易误读的计数器

- `m3_rx_packets`、`m3_irq_count` 定义于 `port/xrdp/xrdp_m3_probe_main.c:702-704`；ring0 线程 `main.c:2101,2121` 与 ring3/4 线程 `main.c:2159,2183` 都自增同一对变量；`copystate` 在 `main.c:6662-6665` 把这对共享值打成“RX ring0 pkts/irqs”，是标签口径问题。真正的 ring0 状态应看 `data0 ridx/widx=0/0`（例如 `:1820`、`:904`）。
- `TOTAL_VALID_COUNTER` 与 `DQM_VALID_COUNTER` 由 QM 队列上下文提供（p137 打印 `:1821`、`:1846`），其差值代表该队列当前“已被 QM pop 到 runner/PDFIFO 但尚未回到 DQM 语义的 in-flight PD”；不能把 `total_valid` 当累计入队数。
- DQM global 的 tokens/pushed/popped/queued 是所有 DQM 队列合计（`XRDP_DQM_AG.c:247-278` 的注释语义；p137 `:1838` 为 293/197/23/174）；`queued = pushed - popped` 在这几个快照严格成立。
- trace 是调度/CS 事件采样，不是逐包完成日志：`rdp_drv_shell.h:42-48` 定义 event_id（0..3=CS active/active, idle/active, active/idle, SCHEDULER）；`rdp_drv_shell.c:113-140` 定义 scheduler acc 位图（bit1=FW, bit10=DMA RD 等）。`ev1` 是某任务被切换进来时的 PC（用于定位，不易直接换算完成数）；`ev3` 是 scheduler 事件。`total_cnt=0` 不可作“无事件”判据，应按 buffer 有效行读（p137 `:1819` 仍有 12 条有效行）。

## 2. p137 精确对账（问题 1）

### 2.1 DQM 全局 197 / 23 / 174 的拆分

依据 p137 的 TX 与 trap 数据：
- `tx_test`：`:473` 开始，`:482` `sent=8/8 total_tx=8 errors=0`；`:511` `bbh_tx[1] ddrpd=8 ddrpkt=8`，8 帧均过 BBH1。TX 8 帧走 q257（`tx.qm_q=ds_start+tx.port=160+1=161`；probe `xrdp_m3_tx_frame` 中 `drv_qm_cpu_tx(...,257,...)`），并受 DQM 记账（p117 同型实验已直接确认 q257 的 DQM 8/8）。
- CPU_RX trap 2 帧：`:373` RX#1（ring=3, size=212）、`:472` RX#2（ring=3, size=120）。两者的 `image1_pd_fifo` 证据在 `:618`（valid=0, serial=1, plen=212, bnnum=2）与 `:620`（valid=0, serial=30, plen=120, bnnum=2）；q256 PDFIFO 指针 `:771`/`:1837` 为 `0x808`（WR=RD=8，已完成 2 次写/2 次读）。即 q256 push/pop=2/2。
- 因此 q268：`pushed=197-8-2=187`，`popped=23-8-2=13`，`queued=187-13=174`；与 DQM global queued=174 及 `q268 total=176, dqm_valid=174` 自洽。q267 与 q258 当前无流量（`:1820` 的 q267 0/0；`:486` q258 0/0；`:1846` 未打印 q256 total，不能把摘要里缺失的 q256 total 当 0 依据，改用 PDFIFO/UPDATE 与 image1 PD 两项实证）。

可列成表：

| 队列 | 用途 | DQM pushed | DQM popped | 当前 DQM queued | 说明 |
|---|---|---:|---:|---:|---|
| q257 | CPU_TX_EGRESS | 8 | 8 | 0 | tx_test 8/8，bbh_tx[1]=8 |
| q256 | CPU_RX | 2 | 2 | 0 | 两个 trap；PDFIFO 0x808（2 写 2 读） |
| q268 | CPU_RX_COPY_NORMAL | 187 | 13 | 174 | total 176 = dqm 174 + PDFIFO pending 2 |
| 合计 | | 197 | 23 | 174 | `p137 :1838` global |

### 2.2 q268 PDFIFO / UPDATE / 冻结位置

- `:1837`：q268 `pdfifo=0x901` => WR=1、RD=9；`:1836` 注释“4 ptr units per 16B slot”，delta 以指针相位间接表示；2-entry ring 的相位编码为 Nw mod4（WR 低位）与 Nr mod4：13 mod4=1 -> WR=1，11 mod4=3 -> RD=9，pending=(13-11)=2 slots。
- `copy_pd[2]/[3]`（`:1830-1833`、`:1860-1861`）仍 valid=1：slot2 serial=37、len=60、flq=268、iport=2、tm1/tm0=1、abs=0；slot3 serial=36、len=60、flq=268。结合 `:770`/`:1836` 可确定它们即 2 个尚未被 t13 消费完成的 PD。
- `upd8=0xa05`（`:1837`，W=5,R=5；group8 UPDATE_FIFO_PTR）：13 mod8=5 -> WR=5；RD=5 => 到采样时 5 次能够被指针记录的 update 均已被 t14 读走，t14 侧没有 update FIFO 积压。也正因 update 表已空（`0x16c0` 8 words 均为 0，`:622`、`:940`），**当前直接卡点不是 t14 没取 update，而是 t13 没完成 PDFIFO slots 2/3 的消费/清 valid**。
- 时序证明冻结：stage3 `:772` t=436.27 已 `pushed=188`，`:1254` q268 `pdfifo=0x901`；到 early-dump t=448.9，`:1838` `pushed=197`（新增约 9 个 PD）、而 `popped=23` 不变、`:1837` PDFIFO 仍 `0x901`、`:1831/:1833` slots 2/3 valid=1 原样、`:1838` queued 增到 174。即流量继续进入 q268 DQM，但 QM 不再 pop（因 PDFIFO 已满且 t13 未腾槽）。

### 2.3 trace 记录如何解读

`:1806-1819`：buffer 128 项、有效 12 项（其它 116 项全 FF）；`trace_wp=389`、`curr_thread=3`（不是 t13/t14）。12 条记录按任务分：
- 5 条 `ev=1 task=13`：pc 依次为 `0xD94, 0xE68, 0xD94, 0xE68, 0xD94`（`:1808,1810,1812,1814,1816`）。`ev=1` 是 CS idle→active 的进入 PC：t13 入口/回入口 0xD94 与成功路径上的 0xE68。
- 7 条 `ev=3 task=0` scheduler：5 条 `acc=0x2`（bit1 = FW，`:1807,1811,1815,1817,1818`）与 2 条 `acc=0x400`（bit10 = DMA RD，`:1809,1813`）；另有 `pc=0x1000`、`acc=0x400` 对应同一组 DMA RD 记录（`:1809,1813` 打印的 pc/acc 是 dump 字段组合，按 `RDD_TRACE_EVENT_ACC_TYPE_READ` + `rdp_drv_shell.c:125` 的口径解读）。
- 这 12 条是**调度/CS 事件**，不能当作“2 个 PD 完成”的计数：`ev1 task13` 只证明 t13 被切入（进入入口和成功中段），`ev3 acc=0x400` 只证明 scheduler 记到 2 次 DMA RD 类事件。能数字面熵的是 QM PDFIFO/UPDATE 指针与 copy_pd valid，结论仍为“13 个从 DQM 出队，11 个相位已被 t13 取走，2 个 slot 仍 pending”。`total_cnt=0` 与文件内 12 条有效记录不一致（`:1806` 的 profile 结果），不要用 `total_cnt` 判无事件。

## 3. ring0 pkts=2 irqs=2 但 r/w=0/0，且无 RX#3/#4（问题 2）

- 如 §1，`main.c:6663` 打印的是共享 `m3_rx_packets/m3_irq_count`。p137 的 2 次真实中断与包都在 ring3：`:373` RX#1（ring3, size212）、`:472` RX#2（ring3, size120）；`g_rx34_packets=2`、`g_rx34_irqs=2`（`:1820`）、ring3 r/w=`2/2`（`:770`）、ring4 `0/0`。
- ring0 s/w 描述符确实 `0/0`（`:1820` baseline：`ring0 r/w=0/0`；live timer `:904` 等也持续 `ridx=0 widx=0`），因此 ring0 没消费过包；没有 RX#3/#4（`SEQ` 由共享计数器分配，第 3/4 个包从未到手，dump 也不会出现）。所以 `pkts=2` 与 `ring0 r/w=0/0` 不矛盾，**不存在 ring0 丢包/回绕异常**。
- 要确认 ring0 真实收包，应读 `data0 ridx/widx` 与 RX 线程的 `g_rx0` 独立计数（当前 probe 只有共享计数）；本报告建议把 copystate 标签拆成 `shared seq/irq` 与 `ring0 data ring` 两项，避免误读。

## 4. feed16 剩余空间与“第 3 个条目”（问题 3）

### 4.1 结构基线

- probe 建 ring16：`main.c:2856-2940`，参数 `rdpa_ring_feed`、entries=16384、写初始化 `entries-1=16383`、`sizeof(CPU_FEED_DESCRIPTOR)=8`、IRQ16；与 stock `rdp_cpu_ring_create_ring_ex`/`rdd_ring_init` 同结构。
- `rdp_cpu_ring_buffers_init`（`port/rdpa-core/rdp_subsystem/rdp_cpu_ring_inline.h:545-640`）在 feed 分支预分配 `num_entries-1` 个 buffer（槽 0..16382），置 `shadow_write_idx=16383`；`ring_descr->shadow_read_idx=0`；`rdd_ring_init` 的 feed 分支把硬件 `WRITE_IDX=16383, READ_IDX=0`。所以刚初始化时 feed 环有 16383 个已发布可用槽（满阈值会因留空槽而保持）。
- p137 描述符 `0x15e0` 原始字 `10000041 00000000 0000000c 00000200`（`:1854`；`:790` 为 stage3 同值）。按 `RDD_CPU_RING_DESCRIPTOR_DTS` 大端宏解码（`rdd_data_structures_auto.h:3404-3468`）：size_of_entry=8、number_of_entries=256（每项 64 => 16384 slots）、irq=16、write_idx=0、read_idx=2、base=0x0c000000（`:1837` 的原始 view 是 readl 未字节交换，必须按 MREAD 宏解码；不要直接读 raw）。

### 4.2 `read=2 / write=0 / filled=1` 的精确机理

- 关键点：probe 的 RX 线程在取包后对每个已消费包调用 `rdp_recycle_buf_to_feed`（`main.c:2129` 和 `:2194`）。该函数与 feed kthread 的 `rdp_cpu_fill_feed_ring` 共用 feed ring 锁和 `shadow_write_idx`，但 `__rdp_recycle_buf_to_feed`（`rdp_cpu_ring_inline.h:164-215`）**只推进 host `shadow_write_idx` 并把旧的已消费 buffer 写回环槽，不立即推进硬件 write_idx**；只有每累计 `WRITE_IDX_UPDATE_THR=128` 次成功 recycle 才 `rdd_cpu_inc_feed_ring_write_idx`（`rdp_cpu_ring.c:88,1150-1170`）。
- p137 实测：初始 shadow_write=16383、硬件 write=16383、read=0。RX#1 被 RNR 从槽0取走 -> 硬件 read=1；随后第一次 `fill_feed_ring` 抢在第一次 recycle 前运行：`fill` 把 `shadow_read=1`，写新 buffer 到槽16383，`shadow_write=0`，`rdd_cpu_inc_feed_ring_write_idx(1)` 把硬件 write 16383→0；记录 `filled=1`。这一步之后硬件 read=1/write=0。
- 紧接着第一个 recycle 调用 `__rdp_recycle_buf_to_feed`：此时 `(shadow_write+1)%N=1 == shadow_read=1`（判满），它读硬件 read=1 后与 shadow_read 相等，于是把该回收 buffer 直接 `gbpm_free_buf` 并返回1（`rdp_cpu_ring_inline.h:173-187`）；随后第二次包及后续每次 recycle 都把 shadow_write 推到“硬件 read-1”附近，fill 再次看到 `(shadow_write+1)%N == shadow_read` 就返回 `BDMF_ERR_NO_MORE`（`rdp_cpu_ring_inline.h:232-235`），因此 `filled` 停在1、`fill_short` 持续增长（p137 `:770` `calls=955 filled=1 short=955`、`:1836` `calls=1554 filled=1 short=1554`）。
- 所以 `fill calls` 大量 `short` **不是分配失败、也不是 NOMEM/GBPM 耗尽**，而是“shadow 认为满”；实际硬件发布区是 read=2 到 write=0（回绕），有 `(0-2) mod 16384 = 16382` 个已发布可用槽（`:904` live timer 也显示 `feed16 ridx=2 widx=0`；`:1836`）。其中：槽1 被 RX#2 取走后由 recycle 写回槽0（shadow_write 继续前推），槽16383 已由首次 fill 填新 buffer；**第 3 个未读条目就是槽 2，原本由预填覆盖，可直接被 RNR 取用**。
- 这同时解释了 p133 的 `filled=0`（第一次 fill 输给第一次 recycle，之后一直 shadow 满）与 p129b 的 `filled=1`（首次 fill 赢）的差异：都是同一条 fill/recycle 竞态和 128-recycle 阈值记账，不是环空/环满导致丢包。

### 4.3 feed 槽内容与端序注意

- `xrdp_m3_diag_feed_entry`（`main.c:4618-4629`）直接 `readl` 后按小端拼 `ptr` 并打印 `abs_b8=(w1>>8)&1`，**没有对 `CPU_FEED_DESCRIPTOR` 的大端 wire 存储做 swap**。`rdp_cpu_ring_inline.h:205-210`/`:620-621` 在 ARM64 用 `swap4bytes64` 写入。因此 p137 日志 `feed[0] raw=001dcd06 00010000`（`:591`）的真实逻辑是 `word0=swap32(0x001dcd06)=0x06cd1d00`、`word1=swap32(0x00010000)=0x00000100`（`ptr_lo=0x06cd1d00, ptr_hi=0, abs=(word1>>8)&1=1`）；`feed[1..3]` 同理均 abs=1。不要按 diag 的未 swap 值判断 feed 内容/abs。
- 这也说明 feed 里确有预填 DDR 缓冲，且第3项所在槽2不是空闲无效项。

## 5. 与 stock rdpa_cpu_ex.c / pbuf / headroom 初始化差异（问题 4）

### 5.1 ring16/feed ring 创建路径

- stock 在 `port/rdpa-core/rdpa/rdpa_cpu_ex.c:507-607` 初始化 feed/recycle 环：`get_feed_ring_size`（`:159-179`）读 `gbpm_get_avail_bufs()` 选择 8192/16384/32768；随后 `feed_ring_low_watermark=FEED_RING_LOW_WATERMARK(...)`，`feedq_cfg.type=rdpa_ring_feed`，`feedq_cfg.rx_isr=_feed_isr_wrapper`，`cpu_attr_rxq_cfg_write(FEED_RING_ID)` 内经 `rdp_cpu_ring_create_ring_ex` 建环，最后设 `sysb_recycle_to_feed_cb=rdp_recycle_buf_to_feed`（`:600-604`）并启动 `feed_sysb` kthread。
- probe：`xrdp_m3_create_feed_ring`（`main.c:2856-2940`）也调用 `rdp_cpu_ring_create_ring_ex(M3_FEED_RING, rdpa_ring_feed, entries=16384, ..., BCM_PKTBUF_SIZE, NULL)` 并 `rdd_ring_init(..., entries-1, ...)`；自己的 `xrdp_m3_feed_taskfn`（`:3262-3293`）按 1024 budget fill 并在低水位时置 feed IRQ；用 `m3_feed_irq`/RX 线程循环直接回收。
- **差异**：(a) stock 由 `get_feed_ring_size` 按 GBPM 可用量选择，probe 固定 16384；对 p137 池上限 32768（`bcm_gbpm` 默认 cap=32768），stock 的严格大于判断会走 `>16K -> 16384` 档或按实际可用量选择，p137 实测 chosen=16384 与 stock 的 16K 档同容量；(b) stock 用 `sysb_recycle_to_feed_cb` 桥接 sysb 回收路径，probe 直接在 RX 线程调同函数；语义一样但 probe 对每包即时回收容易触发 shadow/hw 指针只推进 host 指针、硬件 write 要 128 次才 flush的现象；(c) probe 的 diag 打印未对 feed descriptor 做端序解码（§4.3）。**结构/大小/IRQ/容量/描述符格式与 stock 相同，且 p137 pbuf 之下 ring 确实能工作**（filled=1、read=2、16382 available）。

### 5.2 pbuf/headroom、pbuf init 与共享路径

- stock `cpu_post_init`（`port/rdpa-core/rdpa/rdpa_cpu.c:274-289`）先 `cpu_data->headroom_size += RDD_PACKET_HEADROOM_OFFSET`，再调用 `bdmf_pbuf_init(rdpa_bpm_buffer_size_get(), headroom_size)` 和 4 个 `bdmf_sysb_headroom_size_set(i, headroom)`。
- 在 XRDP 构建中 `bdmf_pbuf_init` 是空 inline：`vendor/broadcom-sdk/rdp/projects/PON_6858/target/rdpa_gpl/rdpa_cpu.h:539-543`（`bdmf_pbuf_init`/`bdmf_pbuf_size_set`/`bdmf_pbuf_offset_set` 都是空函数）；`bdmf_sysb_headroom_size_set` 的实现（`port/bdmf/system/linux/bdmf_system_common.c:57-60`）忽略入参，固定写 `sysb_headroom[type] = BCM_PKT_HEADROOM`。所以 **stock 调用与 probe 未调用的实际效果一致（headroom 固定 BCM_PKT_HEADROOM）**；probe 自身也通过 dpi 参数设置 headroom=40（`:49`），且 feed ring/GBPM 分配使用固定 `BCM_PKT_HEADROOM`，不经过 sysb headroom 数组（`bdmf_system.h`/`bcm_gbpm` 路径）。
- 结论：**缺少 `bdmf_pbuf_init`/`bdmf_sysb_headroom_size_set` 不是 feed 环填不满或 q268/t13 冻结原因**。它们不写 ring16、0x15e0、0x1678 或 0x16c0。

### 5.3 与 0x1678 / 0x15f0 / 0x15e0 的关系

- p137 `:1857` 的 RNR1 `0x1678 copy_scratch raw=001dcd06 00010000` 未 swap 显示，真实逻辑首字同 feed[0] 的物理地址域（`0x06cd1d00` 这类动态值；`:591` feed[0] 同 raw），不是配置初值；stock 同样不写该表，由固件动态使用。
- 0x15e0 至 0x15ef 为 feed ring descriptor 表项，p137 值已按 §4.2 解码为 WRITE=0/RD=2/16384/IRQ16/8B，与 stock 的结构一致；0x15f0 等 `CPU_RX_LOCAL_SCRATCH` 是固件工作区，不是 host 漏配的表。
- 因此本审计对问题 4 的答案是：**probe 与 stock 在 ring16/pbuf/headroom 初始化上的差异不构成 p137 q268 冻结或 feed16 异常的原因；唯一实质差异是 stock 的 ring-size 动态选择和回收桥接，且 p137 的容量仍在 stock 可用档位内**。

## 6. 给下一次上板的只读核对清单（不改代码）

1. 在 stage3 稳态同时采：`copystate`（显示共享 pkts 与 ring0 data r/w 需分开看）、`data0 ridx/widx`、`ring3 r3/r4 r/w`、`feed16 ridx/widx`、`g_feed_fill_calls/filled/short`。已由 p137 证明 ring0=0/0、ring3=2/2、feed16=2/0。
2. 采 q268：`QM_PDFIFO_PTR` @`0x82106430`（p137=0x901）、`UPDATE_FIFO_PTR group8` @`0x82106520`（p137=0xa05）；采 RNR1 `0x822214a0/0x822214b0` 的 copy_pd[2]/[3] valid、serial、plen；若预期复现，三者应保持 0x901/0xa05 且 slots2/3 valid=1，而 DQM pushed 继续增长、popped 停在23附近。
3. 若要验证 ring0 计数独立，需在源码增加单独的 ring0 原子计数，不能从当前 `m3_rx_packets` 反推（本任务未改码）。
4. feed 诊断若需真实验证可用条目，应在 `xrdp_m3_diag_feed_entry` 对 `word0/word1` 做 `swap32` 后用 `CPU_FEED_DESCRIPTOR` 字段解读，并打印 host `shadow_read_idx/shadow_write_idx` 与硬件 read/write 两个视角；可验证“硬件发布 16382 项、第 3 项槽2有效”。
5. stock 对照只读：`rdpa_cpu_ex` 的 feed 初始化见 `rdpa_cpu_ex.c:507-607`、feed 大小选择 `:159-179`、初始化写索引 `:2158-2171`；`rdpa_cpu.c:274-289` 的 pbuf/headroom 调用在 XRDP 下效果等价。

## 7. 证据索引

- p137 原始日志：`port/owrt-test/logs/p137-insmod-console.txt`（`sha256` 以实际文件为准）：计数 `:1836-1846`、PDFIFO/UPDATE `:771/:1254/:1837`、copy_pd `:1830-1833/:1860-1861`、DQM `:1838`、trace `:1806-1819`、RX `:373/:472`、ring `:1820/:770`、feed `:770/:790/:904/:1836`、TX `:482/:511`、image1 PD `:618/:620`。
- p137 摘要：`port/owrt-test/logs/p137-summary.txt`（实验参数、TX 8/8、trace 12 条与 early baseline）。
- 源码：`port/xrdp/xrdp_m3_probe_main.c`（当前 sha256 `9ba45e54b4b00997b80665f6dd5ee69f0e991d0962e865bf1a8080e6962dad7a`；p137 时为 `20f0c894...`，本节引用的函数位置均按当前文件定位）；`port/rdpa-core/rdp_subsystem/rdp_cpu_ring_inline.h:164-215,221-276,545-640`；`rdp_cpu_ring.c:88,1113-1170`；`rdd/rdd_cpu_rx.h:119-136`；`rdd/rdd_data_structures_auto.h:3404-3468`；`rdp_cpu_ring_defs.h:238-253`；`rdp_drv_shell.c:113-140`；`rdp_drv_shell.h:42-48`；`rdpa_cpu_ex.c:159-179,507-607,2158-2171`；`rdpa_cpu.c:274-289`。
