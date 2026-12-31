# t13(CPU_RX_COPY) 3 个 PD 后停摆的资源机制与 p116 probe 代码审查（task-67）

范围：离线读源码/日志，只写本文件；不改 probe/ko、不板测。证据格式 `文件:行` 或 `日志:行`。
基线：p110/p111（stage3 probe，无 recycle 环）、p112（stock 全量栈同硬件）、p116（probe 已加 ring17/18、feed/recycle kthread、ring3/4、coalescing 500/32、AG VA clock gate）。

## 0. 结论摘要

1. **直接“冻结”点是 q268 的 PDFIFO 满，不是 DQM 没数据、也不是 feed16 没 buffer。**
   - p110/p111 probe：DQM `pushed=193/243...` 持续增长，`popped=7` 恒定；`q268 valid` 持续增长；`q268 PDFIFO_PTR=0x901`（q256 为 0x808），`copy_pd[2]/[3]` 两个槽 `VALID=1` 冻结，`UPDATE_FIFO[8]` 为空（`p110-a-m3-full.txt:766-771,810,855+`；`p111-summary.txt`）。
   - `popped=7` 中 q256 消耗 2 个，q268 投递 5 个，其中 2 个仍 VALID 留在 q268 PDFIFO，因此 **t13 实际处理了 3 个 q268 PD 后不再消费**。q268 PDFIFO 只有 2 个槽（group8 pd_fifo_size=2 对应 0x40B/4 个 16B 描述符，q267 占 0/1、q268 占 2/3，见 `rdd_runner_defs_auto.h:364-368`、`rdd_data_structures_auto.c:1493-1511`、`xrdp_m3_probe_main.c:4548-4550`），两槽均 VALID 后 QM 无法再 pop q268，DQM popped / q268 valid 就表现为冻住。
2. **t13 停住不是 host buffer 耗尽，也不是“缺 ring17/18 + recycle kthread”单独造成。**
   - p116 已建 ring17/18、feed/recycle kthread、ring16 16384 项、ring3/4，但 q268 仍 `DQM pushed=432 popped=7`、`copy_pd[2]/[3] VALID=1`、q268 valid 增长（`p116-summary.txt:19-24`）。feed16 初始已填 16383 个空 buffer（`xrdp_m3_create_feed_ring`/`rdp_cpu_ring_buffers_init`，p116 日志 `feed16 ridx=2 widx=1`），host 空 buffer 并未耗尽。
   - 因此 **缺 recycle/feed 闭环是“不能长期运行”的必需项，但不是首卡原因**；p116 是这一点的反证。
3. **PSRAM clock gate 也不是首卡原因。** p116 用 remap 后的 AG VA `0xffff80008468000c` 写 PSRAM clock gate，读回 `0xc801` 成功（`p116-summary.txt:15-17`）；旧 task-66 已证明旧/新地址访问同一物理 `0x8268000c`（`clkgate-ag-addresses.md`）。p116 仍冻结。
4. **t13 停点最可能是在固件内部等待某个资源/握手**：其上下文只直接绑定 `0x1480`(COPY_PD)、`0x13f0`(COPY_DISPATCHER_CREDIT)、`0x400`(CPU_RX scratchpad)、`0x13d0`(PSRAM_GET_NEXT scratchpad)（`port/xrdp/gen-src/rdd/rdd_init.c:569-580`）。t13 固件在 `0x1064` 与 `0x10D8` 有两个“测试→命令/资源→wait 重试”循环，主等待在 `0x110C`（`rnr-fw-copy.md §3`）。现有证据还不足以把它定位到 VIQ28 credit、SBPM GET_NEXT、PSRAM 命令三者中的哪一个；需要在 p117 采 t13 的真实 PC/采样或相关资源寄存器。
5. **当前 p116 probe 代码有 1 个确定的回收唤醒 bug 和 3 个诊断/边界 bug**（详见 §3），它们不是 t13 首卡的直接原因，但会让 recycle/feed 闭环和后续定位失真，应先修：
   - recycle 硬中断返回 `IRQ_WAKE_THREAD`，但 thread handler 是空的，且没有调用 `xrdp_m3_rec_wakeup()`；rec17/18 只能靠 20ms delayed work 轮询（`xrdp_m3_probe_main.c:2978-2997,3108-3119`）。
   - `xrdp_m3_diag_feed_ring()` 对 DMA 物理基址每 2s `ioremap`，触发 `__ioremap_prot` WARNING（`xrdp_m3_probe_main.c:4414-4446`，调用点 `:5180,5703`）。
   - `xrdp_m3_diag_pd_fifo()` 对 readl 得到的 raw 直接做 LE 位域解码，和描述符实际 MGET 大端布局相反，日志中的 `flq/slq/tm1/bnnum` 等是错解（`:4458-4510`；`access_macros.h:311-313`、`rdd_data_structures_auto.h:388-520`）。
   - `xrdp_m3_dump_pkt()` 的类打印硬编码 ring0，导致 p116 两包实际在 ring3 却文本显示 ring0（`p116-summary.txt:12`）。
6. **对 probe 的未决 host 配置差异**仍有 `ffc=1 / system_attr_cfg_write_ex / rate_limit_overhead` 未写（`host-init-diff.md §0(A)`）以及 `data_path_init_fiber(GPON)` 未调（§0(D)）；它们不是 q268/PDFIFO 静态表的组成部分，但 p117 可作为隔离变量验证，优先度低于直接采 t13 状态。

## 1. 证据基线与“3 个 PD 后停住”的推导

### 1.1 probe（p110/p111 stage3，def_flow=0 也复现）
- p110 `port/owrt-test/logs/p110-a-m3-full.txt:766-771`：
  - `q256 PDFIFO_PTR off=0x6400 raw=00000808 WR=8 RD=8`；
  - `q267 raw=0`；`q268 off=0x6430 raw=00000901 WR=1 RD=9`。
- p110 `p110-a-m3-full.txt:810`：`q268 DQM poptok=0x809d0800 冻结，pushtok=0x809e0800→next 0x809f0800 仍前进`。
- p110 `p110-a-m3-full.txt:581-588`：8 个 BBH_RX `sbpmen=1 sbpm_bb=48 disp_bb=18`；q256/268 的 QM/DQM/RNR group 配置与 stock 相同（前言及 `host-init-diff.md §0`）。
- p111 `port/owrt-test/logs/p111-summary.txt`：stage3 后 `q268 valid 238→276`，`DQM pushed 243→281`，`popped 7` 不变，`PDFIFO 0x901`，`copy_pd[0..1]`（实为 q268 槽 2/3）仍 `0x00861085/0x00862285` 冻结，`VIQ28 credit 20`，`ring0 widx/ridx=2/2`，`feed16 ridx=2/widx=16383`。
- 结论：在 **没有主机发包、def_flow=0** 的 p110 启动后也复现，说明首卡在启动期数据面内部，而不是 ARP/experimental 回填触发。

### 1.2 stock（p112）行为对照
- p112 stock 有 ARP 时 q268 DQM `pushed/popped 同步增长`（934→1074），`q268 valid=0`、`drop=0`，VIQ28 credit 722→808（`p112-summary.txt`）。
- stock 的 `copy_pd[2]/[3]` 在快照时 `VALID=0`、slq=0、flq=0（消费者已清），但 `tm1=1,tm0=1,abs=0` 保留（`p112-summary.txt`；原始值 `00000000 8e808033 02000844 11004840`/`00000000 8e80c032 1f000844 0d004840`）。**stock 正常 q268 包同样是 target_mem=1、abs=0**，不是坏描述符。
- p112 stock SBPM `INIT_FREE_LIST=0x83ffc000 RDY=1/BSY=0`、`UG0_BAC=0x80`、`UG_STATUS=3`，无 NACK/阈值拥塞（`port/xrdp/analysis/sbpm-copy-analysis.md:7-9,95-139`）。
- stock pcsample 有流量时 t13 区（0x365..0x390 = byte 0xD94..0xE40）有 498-1045 样本，t14 区 154-327 样本；probe p97 无流量时 t13/t14=0（`p112-stock-pcsample-r1..r4`、`p97`）。p116 未跑 t13 采样。

### 1.3 “消费 3 个”的口径
- `DQM popped=7` 是 DQM 全局 pop 计数；q256 正常路径 consume 2 个（p110 q256 PDFIFO wr=rd=8、ring data0 widx/ridx=2/2，与 `host-init-diff.md` 一致），q268 得到 `7-2=5` 个。
- 其中 `copy_pd[2]/[3]` 两槽仍 VALID，所以 t13 已处理 = `5-2=3` 个。两槽占满后 QM 对 q268 的 PDFIFO 写不进去，DQM pop 停止，表现为 `pushed 增长、popped 冻结`。
- **严格说“PDFIFO 满”是背压结果，不是根因**；根因是 t13 在消费 3 个 PD 后没有回到消费循环，必须查它在固件内停在哪。

## 2. t13 停摆的资源机制分析

### 2.1 候选资源与现有证据

| 候选 | 证据 | 判断 |
|---|---|---|
| host 空 buffer / feed16 耗尽 | 初始填 `entries-1`=16383，p116 `feed16 ridx=2 widx=1`，ring17/18 无积压；q256 的 2 个包正常回 ring0 说明 feed 链可用 | **排除为首卡**；仍必须列长期闭环 |
| host recycle ring17/18 未建/未消费 | p116 已建并 arm kthread，q268 仍冻结；recycle 队列 `queued=0` | **排除为首卡**；是长期必需 |
| VIQ28 credit 表 0x13f0 | p116 probe `credit=20` 恒定；stock 6→138→496→598→650→722→808 动态。但 `0x13f0` 由 VIQ28 target `0xd27e` 在 RNR 处理时写入，host 无写者（`host-init-diff.md §0.1,§3.1`）；p87 poke 无效 | **结果而非静态配置**；若 t13 因缺 credit 停，则会停在 `0x13f0` 相关等待，需采 t13 PC/VIQ28 内部队列确认 |
| PSRAM clock gate / 窗口 | p116 AG VA 写 `0xc801` 成功；p112 stock 物理 `0x82600000`/`0x82680000` 读出同一 ASCII 内容，无 DDR 别名实证 | **基本排除 clock gate**；PSRAM 数据/映射仍可用 p117 读回验证 |
| SBPM GET_NEXT / 命令通道 | `0x13d0` 是 `CPU_RX_PSRAM_GET_NEXT_SCRATCHPAD`，与 SBPM `GET_NEXT/GET_NEXT_RPLY` 语义相邻；p110 copy_pd `bn_num=1`、p112 stock 残留 `bn_num=2`，单 buffer 包不一定需要 GET_NEXT；probe 未采 SBPM 运行时寄存器 | **未证实但优先级最高**：若 t13 对某 PD 发 GET_NEXT 后未收到 RPLY，会停在其两个 wait 循环之一 |
| PSRAM→DDR copy 引擎/CM | q268 `copy_to_ddr=0, ddr_copy_disable=1, agg_dis=1`；stock 同配置正常；q268 包数据留在 PSRAM，由 t13 copy；p116 没有单独采 CM/PSRAM copy 状态 | **未排除**：需要读 CM/QM copy 相关状态及 PSRAM 控制寄存器 |
| t13 上下文写错/未写入 | `image_1_context_set` 无条件写 t13/t14（`rdd_init.c:569-580`）；stock/probe 同一二进制逻辑；p112 stock post-enable RNR_SRAM 读回也出现相同 16B pattern，说明 post-enable 读回不可信 | 静态一致；**仍应核对 p110/p116 的 RNR group8 配置与 t13/t14 启动是否存在**（见 §4） |
| t14 未唤醒/未转发 | p110 `UPDATE_FIFO_PTR[08] raw=0x00000a05 wr=5 rd=5`、`copy_upd 全0`；t14 先处理过 5 条已清空 update，之后 t13 卡住 → QM 不再写 update → t14 睡 | 解释了 `t14 total_cnt=0` 的次生现象；不是 t14 主动阻塞 t13 |

### 2.2 固件等待点（离线静态，结合 `rnr-fw-copy.md §3`）
- t13：入口 `0xD94`；内部两处 wait：
  - `0x1064` 附近 `0x1074: 06800423` 满足时跳到 `0x108C`；不满足走 `0x1078/7C/80 24010647(wait→0x1064)`。
  - `0x10D8` 附近 `0x10E8: 06800440` 满足时跳到 `0x1100`；不满足走 `0x10F4 24010d87(wait→0x10D8)`。
  - 主循环 `0x110C: 2400d947` 等回 `0xD94`。
- t14：`0xD80 c2062e02` 用 `R12=0xD9` 软件唤醒 t13；`0xD88 2400d5c7` 等回 `0xD5C`。
- t3 在 p110 期间 `pc=0x1888` 持续活跃（p110 `p110-a-m3-full.txt:811-812` 及 p104 trace），说明 RNR 核心本身没有死、t3 的 interrupt/coalescing 路径仍跑。
- 观察到的 t13 状态：无 trace、无 pcsample（p116 未采）；host 写 `CFG_CPU_WAKEUP=13/14` 可回读但不恢复；t13 在 p110 后没有新的入口事件（p104 stage4 trace total_cnt=0）。
- 结论：**t13 最可能阻塞在 t13 固件的两个内部 wait 之一，或被调度器永久停住**。这两个 wait 前的命令序列需要结合 `0x13d0`(PSRAM GET_NEXT scratchpad)、`0x13f0`(credit) 和 `0x1480`(PDFIFO) 的内容判断。当前 probe 只采到 `0x13d0=0`、`0x1480` 两槽 VALID、`0x13f0` 未直接采到（p116 只采了 VIQ28 credit=20），**还缺 t13 内部 scratchpad/PC 的直接观测**。

### 2.3 为什么 `0x13d0` 值得优先查
- `0x13d0` 是 `IMAGE_1_CPU_RX_PSRAM_GET_NEXT_SCRATCHPAD_ADDRESS`（`rdd_runner_defs_auto.h:3230-3243`，4×4B），t13 上下文 `R14=0x400|(0x13d0<<16)`（`rdd_init.c:572-573`）。
- SBPM 寄存器有 `GET_NEXT(0x024)`/`GET_NEXT_RPLY(0x028)`，字段 `NEXT_BN/BN_NULL/BUSY/RDY`（`sbpm-copy-analysis.md §2.2`）；t13 若对多 BN 链或空闲链执行 GET_NEXT，会用该 scratchpad 存命令/结果。
- p110/p116 `0x13d0` 全 0，可能表示“没有发出的 GET_NEXT”也可能是“等待结果但 scratchpad 已清/未被写入”。**仅凭 0 不能判定**，需要采 SBPM `0x82d2c000+0x24/0x28` 的 BUSY/RDY/NEXT_BN 以及 pcsample PC。

## 3. p116 probe 回收/feed/ring34/coalescing 代码审查（对照 stock）

### 3.1 已实现与 stock 对齐的部分
- ring3/4：`xrdp_m3_create_r34_ring()` 用 `rdp_cpu_ring_create_ring_ex(ring_id,rdpa_ring_data,256,...)` + `rdd_ring_init(...,sizeof(RDD_CPU_RX_DESCRIPTOR_DTS),ring_id,0,rw)` + `rdd_cpu_rx_interrupt_coalescing_config(ring_id,ic_timeout_us,ic_max_pkt)`（`xrdp_m3_probe_main.c:2828-2872`，当前 `ic_timeout_us=500,ic_max_pkt=32` 在 `:260-265`）。p116 两包在 ring3，说明 TC0→ring3 映射和 t1 路径可用（`p116-summary.txt:8-12`）。
- ring17/18：`xrdp_m3_create_recycle_ring()` 建 `rdpa_ring_recycle` 16384 项，`rdd_ring_init(...,CPU_IF_RDD_RECYCLE,base,16384,8,ring_id,0,rw)`（`:2788-2825`）；p116 已注册 irq17/18（`:3121-3210`）。
- feed16：`xrdp_m3_create_feed_ring()` 创建 16384 项、`rdd_ring_init(...,CPU_IF_RDD_FEED,...)`（`:2649-2786`），初始由 `rdp_cpu_ring_buffers_init()` 填满 `entries-1`。
- coalescing：`rdd_cpu_rx_interrupt_coalescing_config` 首次调用写 timer/max_size 并唤醒 t3（`port/rdpa-core/rdd/rdd_cpu_rx.c:226-248`）；p116 两个参数与 stock p112 的 500/32 对齐。

### 3.2 确定 bug / 风险（非 t13 首卡，但应先修）

1. **recycle IRQ 硬中断不唤醒 kthread**（确定 bug）
   - 位置：`port/xrdp/xrdp_m3_probe_main.c:2978-2997`；`xrdp_m3_rec_irq_hard()` 清 IER/ISR、`atomic_inc(irqs)`、返回 `IRQ_WAKE_THREAD`；`xrdp_m3_rec_irq_thread()` 直接 `return IRQ_HANDLED`，**没有调用 `xrdp_m3_rec_wakeup()`**（该函数在 `:3049-3053`）。结果 rec17/18 中断只会消耗硬中断，kthread 只能等 `xrdp_m3_rec_workfn()` 的 20ms 轮询（`:3108-3119`）。
   - 影响：p116 ring17/18 `irqs=0 queued=0` 是因为本来就没有包需要回收；但一旦持续流量把 ring17/18 填起来，回收延迟可达 20ms，可能制造新的拥塞/丢包。不是当前 q268 冻结的直接原因。
   - 最小修法：在 `xrdp_m3_rec_irq_thread()` 调 `xrdp_m3_rec_wakeup()`（或在 hard 里直接 wake + 返回 `IRQ_HANDLED`，去掉空 thread）。
2. **两个 ring 单独 rearm 与 stock 不同**（风险）
   - probe `xrdp_m3_rec_taskfn()` 对 ring17、ring18 分别判断 `queued < M3_RECYCLE_INTERRUPT_THRESHOLD` 并单独清 ISR/置 IER（`:3030-3038`）；stock 在 `rdpa_cpu_ex.c:405-444` 中是两 ring 都消费后按双方条件统一 rearm。
   - 影响：一个 ring 空、另一个仍有积压时 probe 会提前重开空 ring 的中断，可能产生多余中断；不阻塞消费，但建议改为 `(q17 < thresh && q18 < thresh)` 才 rearm，和 stock 一致。
3. **feed task/poll 丢弃/延迟**
   - `xrdp_m3_feed_taskfn()` 每次被唤醒只调一次 `rdp_cpu_fill_feed_ring(1024)`，再根据 `rc<budget && queued>low` 重新 arm feed IRQ（`:3055-3085`）。stock `_rdpa_feed_thread_handler` 在 `rdpa_cpu_ex.c:455-480` 是循环直到 fill 满或无需 fill。当前 p116 `fill calls=1447 filled=2 short=1447` 是“初始 16383 个空闲 buffer 足够”的正常表现，但在高流量下每次最多补 1024 且依赖 20ms 轮询/中断，可能成为长期吞吐瓶颈。建议循环 fill 直到 `rc < budget` 或 `rc==0` 再重 arm。
   - `feed_irq_thread` 同样为空（`:3103-3106`），但 `feed_irq_hard` 已直接 `xrdp_m3_feed_wakeup()`（`:3087-3101`），功能上可用；可清理空 thread。
4. **`xrdp_m3_diag_feed_ring()` 对 DMA 物理基址 ioremap**（确定日志噪声/WARNING）
   - 位置：`xrdp_m3_probe_main.c:4414-4446`，调用 `:5180,5703`。它用 `ioremap((phys_addr_t)g_feed_base, bytes)` 试图直接映射 DMA 物理地址（p116 `0xbdc0000`），每 2s 触发 `__ioremap_prot` 警告。应改为使用驱动已建立的 VA（ring descriptor 的 `base` 或通过 `rdd` accessor 读），或直接跳过该 dump。
5. **PD FIFO 诊断大端/小端错解**（确定诊断 bug）
   - `xrdp_m3_diag_pd_fifo()` 位置 `:4458-4510`，对 `readl` 的 w0 做 LE 位移（`w0>>31 valid31`、`w0>>7 flq` 等）。实际描述符用 `FIELD_MREAD`/`MGET` 大端字段布局：`MGET_16=swap2bytes(*p)`、`MGET_32=swap4bytes`（`port/rdpa-core/rdp_subsystem/access_macros.h:311-313`；`rdd_data_structures_auto.h:388-520`）。
   - 因此 p116 日志 `slq=134 flq=33 plen=9 bnnum=1 iport=128 ...` 都是错的；只有 `raw_valid7` 恰好等于正确 VALID（byte0 bit7）以及原始 raw 十六进制可供人工解码。正确做法：对 raw word 先 `swab32` 再用字段偏移，或直接按 byte 读 `p+0` bit7、`p+1` 等。
   - 正确解码 p110/p116 的两个 VALID PD（供对照）：`raw w0=0x00861085` → BE `0x85108600`：byte0=0x85（VALID=1,color=1）、slq=0x110=272（p110 为 273/290，随包变化）、flq=268；`w1=0x3c404009` 解码 bn_num=1/plen=60（p110 有 78/60）；`w2=...` tm1=1；`w3=...` tm0=1,abs=0,poff=72。**PD 本身合法，属于 q268，target_mem_1/0=1、abs=0**。
6. **dump_pkt 硬编码 ring0**（低危显示 bug）
   - p116 `p116-summary.txt:12`：实际 ring3 的两个包打印成 ring0；诊断时别被误导。
7. **ring0 在 ring34=1 时仍被创建**（非 bug，但与 stock 拓扑不同）
   - `xrdp_m3_create_rings()` 无论 `ring34` 都先创建/初始化 ring0（`xrdp_m3_probe_main.c:2874-2900`），`ring34` 只是额外建 3/4。p116 实际包在 ring3，ring0 idle；不影响 t13/t14 的 PDFIFO 路径，但会多占一个 ring/中断并让 dump 混淆。若要严格复刻 stock，建议 `ring34_active` 时跳过 ring0 创建或至少不 arm ring0 IRQ。
8. **stage4 不能测 rec kthread**：`xrdp_m3_rec_irq_setup()` 只在 `stage3` 末尾 `recycle_rings && stage==3` 调用（`:3328`），stage4 重载会不创建 kthread（p104 的 trace 是在 stage4 基线，无法观察 rec/feed）。若 p117 想把 trace/诊断放到 stage4，需要注意这一点，或让 stage4 继承现有 kthread。

## 4. probe vs stock 其余 host 配置差异（非静态表，但建议隔离）

1. **FFC/系统 attr 未写**：stock 默认 `ip_class_method=FC`，`system_post_init_ex` 写 `FULL_FLOW_CACHE_MODE=1`（`port/rdpa-core/rdpa/rdpa_system_ex.c:270-318`），`system_attr_cfg_write_ex` 写 `FORCE_DSCP=0/CPU_REDIRECT_MODE=NONE`，`rdd_rate_limit_overhead_cfg(0)`（`rdpa_system.c:321-325`）；probe 默认 `ffc=0`、无这些调用（`xrdp_m3_probe_main.c:207-213,3688-3710`；`host-init-diff.md §0(A)`）。p116 未传 `ffc=1`。它与 q268 PDFIFO 直接关系弱，但会改变 flow/trap 行为和 CPU 队列负载；p117 可对照试 `ffc=1`。
2. **`data_path_init_fiber(MAC_TYPE_GPON)` 未调**：stock GPON 启动会调（`rdpa_system_ex.c:320-336`、`rdpa_system_hw_cfg.c:343-354`），probe 无。它配置 PON BBH/group1 和 `rdd_mac_type_cfg`，与 LAN q268 的 copy 路径关系待确认（`host-init-diff.md §0(D)`）。
3. **`system_post_init_def_vlan_actions_cfg`/`tpid_detect_cfg` 未做**：probe 自建 flow/vport 表；p110 def_flow=0 仍挡 q268，不是直接首卡。
4. **RNR/AG 读回不可信**：stock 自身 post-enable 读 `misc sramr 1 0x18000` 也得重复 16B pattern（`p114`），因此 p110/p116 `rnr1` 读回的 R11/R12/R14/R16 模式不能证明 t13/t14 上下文没写。要验证请用 RNR trace/profiling 或未覆盖前的读回。
5. **SBPM 运行时未采**：p110 probe 只采了 SBPM 初始化 rc 和 BBH `sbpmen`，没有采 `BN_ALLOC/GET_NEXT/UG_STATUS`；这是 p117 必补项。

## 5. p117 检查清单（只读、逐项对照 stock）

按优先级排列：

1. **t13 真实停点**
   - stage3 加载后（probe 冻结态，先不 unload），重新以 stage4 重载并设置 `rnr_trace_ms=1000 rnr_trace_mode=1 rnr_trace_task=13 rnr_trace_wakeup_log=1`，抓 `rnrtrace dump`；若 t13 阻塞在 wait，无 event 只能确认“无调度”；需要 **PC 采样**（stock `rnr pcsample` 同路径）或 RNR profiling sample，转成 byte PC 对照 `0xD94..0x1114` 的 wait 地址（0x1064/0x10D8/0x110C）。若无法加采样，至少采 **RNR core1 `pc_sts/current PC` + 线程 wakeup 状态**并对比 stock p112 pcsample。
   - 同时采 `rnr1 gctl/wakeup`、`rnr1 scratchpad[0x400..0x5ff]`、`psram_next_scratch[0x13d0..0x13df]`、`intr_scratch[0x13ec]`、`copy_pd[0..3]`（用正确大端解码）。
2. **SBPM / PSRAM / CM 运行时**
   - SBPM `0x82d2c000`：`+0x00 INIT_FREE_LIST`（BSY/RDY）、`+0x04 BN_ALLOC`、`+0x08 BN_ALLOC_RPLY`、`+0x24 GET_NEXT`、`+0x28 GET_NEXT_RPLY`、`+0x4c GL_TRSH`、`+0x50/54 UG0/1_TRSH`、`+0x78/7c UG0/1_BAC`、`+0x98 GL_BAC`、`+0x11c UG_STATUS`。与 p112 stock 正常值对照（`INIT_FREE_LIST=0x83ffc000`、`UG_STATUS=3`、`GL_BAC=0x80`）。
   - PSRAM `0x82600000`（AG VA `0xffff800084600000`）的 copy/控制寄存器、clock gate `0x8268000c` 读回（p116 已是 0xc801），以及 stock p112 的 SBPM/PSRAM 对照值。
   - QM q268 `PDFIFO_PTR`、`UPDATE_FIFO_PTR[8]`、DQM block 的 pushtok/poptok/queued/tokens，确认每次增加 ARP 前后只有 pushed/valid 变、popped 不变。
3. **VIQ28 / dispatcher**
   - VIQ28 `credit_cnt`、`q_ingrs_limits`、`q_size`、`dest/bb/trgt`（p116 `credit=20` 恒定 vs stock 动态 722/808）；读 VIQ28 内部队列/BB 状态，确认 credit=20 是“未处理”还是“已还但阈值卡”。
4. **隔离实验（每次只改一个变量）**
   - `ffc=1`（调 `rdd_full_flow_cache_cfg(1)` 等）后重跑 p110 同样 def_flow=0 流量，观察 t13 是否仍 3 PD 停；用于排除 FFC。
   - 只保留 ring3/4（`ring0` 不建/不 arm）复测，排除 ring0 拓扑影响。
   - 把 p116 的 `rec_irq_thread` 修成 wake 后再压测，确认 ring17/18 中断路径不会引入新的 20ms 回收延迟（不预期改变 t13 首卡）。
   - 用 `tcam_trap=1` 窄 trap（只 ARP）配合 `def_flow=0`，减少启动期无关包，确认 q268 仍 3 PD 停。
5. **最小代码修改（仅建议，不在本任务实施）**
   - 修 recycle 唤醒：`xrdp_m3_rec_irq_thread()` 调 `xrdp_m3_rec_wakeup()`；两 ring rearm 改联合条件（对齐 `rdpa_cpu_ex.c:405-444`）。
   - feed task 循环 fill 到不足再重 arm（对齐 `rdpa_cpu_ex.c:455-480`）。
   - 修 `xrdp_m3_diag_feed_ring()` 不再 ioremap DMA 物理地址（用 `rdd` VA 或跳过）。
   - 修 `xrdp_m3_diag_pd_fifo()` 大端解码（`swab32` 或字段访问器）。
   - 修 `dump_pkt` ring 号参数；ring34 active 时不要建/arm ring0。
   - 新增只读诊断：SBPM/PSC/PSRAM/VIQ28/RNR t13 scratchpad；不要写 `0x13f0/0x13d0/0x1480` 等内部表。

## 6. 仍未决的问题
- t13 的 wait 到底是 `0x1064`（对应资源 A）还是 `0x10D8`（资源 B），以及其条件测试读取的是 `0x400`/`0x13d0`/`0x13f0` 哪个位，需要 PC/scratchpad 直接证据；现有静态固件没有 ISA 文档。
- SBPM GET_NEXT 是否被 t13 在单 BN 包上使用尚未证实；p110 copy_pd `bn_num=1` 只能说明不需要链式 NEXT。
- stock 与 probe 在 p116 后是否仍有 `0x15f0/0x1678` 动态 scratch 差异（stock 0x802f7506 vs probe 0x001d4206 等）尚未确定是固件版本/运行阶段差异还是根因；p117 对照读即可。
- q268 包在 stock 的 `target_mem_1=1,target_mem_0=1,abs=0` 与 probe 相同，说明 QM ISR bit10 是锁存状态，不是本路径的首卡证据（rxcopy-analysis.md §1）。
