# M7 wired RX：RNR core1 t13/t14 不消费 q268 的 interim 分析

任务：task-32（wake-analyst）；时间：2026-12-24 08:50（interim，≤5 分钟回执版）；范围：只读分析，不改源码/ko/板。
来源：port/xrdp/gen-src、port/rdpa-core、port/xrdp/analysis 既有报告、port/owrt-test/logs p85–p96。

## 0. 一句话结论

**q268 卡在 DQM pop 这一级**：QM 仍把包 push 进 q268 的 DQM（pushed 持续 +，q268 valid/dqm_valid≈pushed-popped，notempty=1、popready=1、full=0），但 DQM popped 冻在 7（stock p93 则是 pushed=popped 同步增长、q268 valid=0）。DQM 之下的 t13/t14、PD FIFO、update FIFO、credit 表因此全部冻结；**清 copy_pd valid 不会让 DQM pop**，说明 PD FIFO 的 valid 描述符不是 DQM pop 的闸门，t13/t14 停摆是“下游不取”，不是“上游把 PD FIFO 判满”。当前最可能：**RNR core1 的 t13/t14 从未被调度到（或 context/唤醒入口不对）**，或者 **DQM 自身在 q268 的 per-queue 状态/令牌上与 stock 不同**。下一步用 PC_STS 采样 + 单任务 profiling 区分这两者。

## 1. 对 lead 三个问题的直接回答

### 1.1 已排除 / 未排除

**(a) QM group8 / PD FIFO 0x1480 配置：已排除“配错”，并纠正 slot2/3 误读。**
- QM grp8 raw=`00010e01`（enable=1, task=14, bb=1, start=267, end=268）；qcfg=`010c010b`；pdfifo=`0x1480`；upd=`0x16c0`（p96-stockprobe-all.txt:114-119；xrdp_drv_qm_ag.h:158-180）。
- **q268 的 PD FIFO 不在 0x1480 起头，而在 0x14a0/0x14b0**：group8 跨两条队列 267/268，`pd_fifo_size=0` 表示**每队列 2 entries**，q267 占 entry0/1（0x1480/0x1490），q268 占 entry2/3（0x14a0/0x14b0）。这与 `RDD_CPU_RX_COPY_PD_FIFO_TABLE_SIZE=4`（rdd_data_structures_auto.h:3483-3496；rdd_runner_defs_auto.h:364-368）一致；q256 单队列 group3 的 4-entry 表只有 0/1 非零（p96-stockprobe-all.txt:136-139）也反证“每队列 2 entries”。
- 因此 copy_pd[2]/[3] 的 `00861085 4e404009...`、`00861085 3c400009...` 有效描述符（word0 bit7/bit31 的 valid 位于字节0 bit7，见 rdd_data_structures_auto.h:378-391）就是 **q268 自己的 2 个 pending PD**，不是越界/错位；probe 的 q268 确实有 2 个包停在这里。q267 的 0x1480/0x1490 为空。
- QM q268 flags=`full=0/notempty=1/popready=1`，QM enable_ctl=0x307 五位全开（含 DQM_POP_ENABLE），group3/8/VIQ28/dispatcher 静态值与 stock p93 完全相同（p93stock-baseline.txt:7-11；p94-peek-wake 摘要）；**不是 QM 队列/POP 使能/VIQ28 静态配置漏配**。

**(b) t13/t14 上下文/唤醒：未直接证实，当前升为第一嫌疑。**
- t13/t14 上下文的 R16 高16位是入口 PC（0xD94/0xD5C 是 image_1 代码偏移，不是数据字），低16位为0；t13 R11=0x13F01480、R12=0、R14=0x13D00400；t14 R11=0x16C0、R12=0xD9（rdd_init.c:569-579；image_1_context_set:440-588）。这两个“wakeup_request”不是可读回 0xffffffff 的数据字；p96 清 0x82220d94/0x82220d5c 与 p92 读 0xffffffff 均不能判断唤醒状态；0xC00–0xDFF 的周期 pattern 是 trace/profiling 区与读端 ioremap 字节序造成的产物，p95 trace 的 all-task 数据不可作为 t13/t14 未运行证据。
- CPU_WAKEUP（RNR_REGS+0x04，4-bit thread number；XRDP_RNR_REGS_AG.c:310-350）写 13/14 后读回 0xd/0xe 证明写进了寄存器，但 p92 观察 q268/DQM popped/copy_pd 全不变。**这不能证明唤醒路径坏**：若 t13/t14 被 invoke 后因入口条件立即返回，同样没有可见变化；也可能唤醒的 thread 枚举/映射或 context 没被 RNR 装载。需要用 PC_STS/单任务 trace 判定。
- host 侧无 CPU_RX_COPY C 任务代码（cfe-ref.md §1.6；gen-src 只有 context+静态 QM/dispatcher），PD 消费与 credit 归还是闭源 runner 固件；所以“host 要额外写 0x1480/0x16c0/0x13f0 初值”不成立（cfe-ref §3/§5）。

**(c) copy_pd 槽位含义：见 (a)。补充语义：**
- `RDD_PROCESSING_TX_DESCRIPTOR_DTS` 16B/entry，合法 valid 是 raw word0 bit7（byte0 bit7；diag 的 raw_valid7=1 即有效；raw_valid31 是 LSB 端序的检查，不适用此固件布局）。q268 有效 PD 在 slot2/3 完全正常。
- p96 清两槽 word0 后 `copy_pd[2/3]` word0 保持 0、DQM pushed/popped/valid/dqm_valid 全不变（p96-copypd-clear.raw；p96d），说明 **清 valid 不等于消费/归还 PD FIFO 槽位，也不解锁 DQM**。真正闸门在更上游 DQM pop 或 runner 取 PD 的 ring 指针/令牌。

### 1.2 stock 是否真消费 q268

- **是，stock 确实排空 q268**：p93 stock（k618p65 全量 stock 驱动）xrdp_stockq 多快照显示 DQM global `pushed==popped` 且随流量同步增长、q268 `valid=0/0, dqm_valid=0/0`；例：b0 `pushed=popped=0x4f8`、ARp1 `0x5a9`、burst pre/post `0x96f`、bpre2 `0xa59`、bpost2 `0xd6b`（port/owrt-test/logs/p93stock-baseline.txt、p93stock-after-arp1.txt、p93stock2-burst2-post.txt；p93-stock-arpq.txt）。同时间 probe（同一套静态 QM/RNR 寄存器）popped 冻在 7/10、q268 valid 持续增长（p94-before-arp.txt；p96-stockprobe-all.txt）。
- 消费路径由 t13/t14 承担，逻辑上应是 t13 取 PD、清 valid、copy/交给 t14，t14 写 update FIFO 释放 credit；但 **stock p93 日志没有直接 dump copy_pd/update FIFO 的变化序列**，因此“消费后清 valid 并写 0x16c0”目前是架构+寄存器冻结反推，不是直接观测证据。若要闭环，需 stock 上跑只读 stockprobe 的 copy_pd/16c0 时间序列（见 §2 实验 E4）。

## 2. 最小上板验证实验（按性价比排序；均为只读或单次采样）

**E1（最高优先，5 分钟）：采样 RNR1 PC_STS，做 PC 分布，判定 t13/t14 是否真被执行。**
- 寄存器：RNR1 base=0x82281000；`CFG_PC_STS +0x5c`（CURRENT_PC_ADDR bits0..12，PC_RET bits16..28；注意 RDD 发射地址常为 `pc<<2`）；同时读 `CFG_PROFILING_STS +0xb0`（CURR_THREAD_NUM bits14..17、IDLE_NO_ACTIVE_TASK bit13、PROFILING_ACTIVE bit18、TRACE_FIFO_OVERRUN bit19）。
- 方法：在 probe 与 stock 上各以尽量小的间隔读 10k 次 +0x5c（和 +0xb0），统计 raw PC 落在 t13 代码窗口（0xD94..约0xE00，按 word 地址判断）与 t14 窗口（0xD5C..约0xDA0）的命中数，并统计 CURR_THREAD_NUM==13/14 的次数。
- 预期判别：probe 若 0 次命中且 CURR_THREAD_NUM 从不 13/14 → t13/t14 完全没被调度（context/唤醒/RNR task mask 问题）；若命中但 DQM 不 pop → 任务在跑但条件退出（PD FIFO 空/credit=0/queue 状态判断），转查任务入口条件与 DQM。
- 同时读 `CFG_IDLE_CNT1 +0xc8`、`CFG_STALL_CNT1/2 +0xc0/+0xc4`（probe 当前 +0xc8=00ffffff 只说明计数值，不能判空转）。

**E2（次高）：单任务 profiling trace 只追 task13、再追 task14（不要用 all-task 模式）。**
- 参数：`rnr_trace_ms=1000` 但 trace_cfg 设 `trace_mode=1`（single task）、`trace_task=13`，先 `reset_fifo=1, clr_overrun=1, wrap=0`，trace base=0xC00/max=0xDFF；增加 `dis_wakeup_log=0` 先看 task 切入/切出（event1/2），再设 `dis_wakeup_log=1` 看 scheduler wakeup（event3）。随后 host 发 ARP 风暴（≥50 发）。
- 预期：single-task 模式下若 t13 从未切入则 buffer 无 event；若只看到 wakeup(ev3) 无 CS 切入 → wakeup 被记录但未调度（优先级/context）；若看到 ev1/ev2 则记录其 task_pc（期望 0xD94 附近）；对 t14 重复（期望 0xD5C）。注意 p95 的 all-task trace 只记 task3 不能作为反证，且其 ts 滚动/未 reset_fifo，已作废。

**E3：对照读 t13/t14 context，并检查 RNR 是否真装了 image_1 context。**
- 用已 remap 的 RNR_CNTXT core1 基址（RU_BLK(RNR_CNTXT).addr[1]，物理 0x82238000；t13 偏移 13×0x80=0x680→0x82238680，t14=0x82238700；每线程 32 words、步长 0x80，w3/7/11/...为硬件空洞；rdp_platform.c:106：R11=w4(+0x10),R12=w5(+0x14),R14=w8(+0x20),R16=w10(+0x28)）。
- 不要用 ioremap 物理地址/错误步长读；读回需按固件字序 swab32。对照期望 t13 `R11=0x13f01480,R12=0,R14=0x13d00400,R16=0x0d940000`，t14 `R11=0x16c0,R12=0xd9,R16=0x0d5c0000`。
- 风险：p85/p92 用错误方式读到的每4字循环值在 t1/t2/t13/t14 全相同（00020000 28010000 8ca0d282 00020000），不能据此判 context 损坏；若正确 VA 下读回仍不可信，改用 **RNR 暂停时钟/停止 RNR 后读**，或看 `SW_IF` 读取路径；不要盲写 context。

**E4（stock 对照，只读）：stock 上对 copy_pd 0x14a0/0x14b0 与 0x16c0 做 100ms 间隔快照（带 ARP 风暴），同时记录 DQM pushed/popped 与 q268 valid。**
- 目的：直接确认 stock 中 q268 有包时 PD FIFO slot2/3 的 valid 是否周期性置位/清除、0x16c0 是否出现非零 update 条目、credit 表 0x13f4 是否随 pops 回补。p93 只读了 QM/DQM 全局，缺这一条直接证据。
- 改 probe 只读诊断增加该采样即可，不写寄存器；对比对象是 stock p93 同地址。

**E5（排查 DQM 自身，只读）：解码 DQM q268 context 与全局状态，与 stock p93 对齐。**
- 地址：DQM global 0x8210xxxx？按现有 stockprobe 读 +0x50 irq_sts、+0x64 tokens_used、+0x68 pushed、+0x6c popped、+0x800 status；q268 DQM ctx 0x82184180（8 words）。p96 与 stock p93 对比：
  - probe (`p96`): `00400003 00606480 80000000 00000000 80a08800 80a10800 809d0800 809e0800`；
  - stock b0 (`p93`): `00400003 00606480 80000000 00000000 80a10800 80a48800 80a10800 80a48800`。
  - word4-7 是动态 head/tail 指针，不能直接比数值；需要连续两次采样看是否推进，并查 DQM per-queue 寄存器字段定义（XRDP_DQM_AG.c 中 DQM_QM_* / q context 字段）判断是否因令牌/空间不足停在 pop。另读 `QM global +0x90/+0xc0` 等与 stock 逐字对比（p94 已证仅 deadbeef padding 差异）。
- 关键点：q268 popready=1、notempty=1、DQM queued 巨大而 popped 恒 7，说明不是“没包可 pop”，需确认 **DQM queue 是否因 token 用尽/credits 为 0 而拒绝 pop**。若是，则根因可能在 DQM token 初始化/归还，而不是 RNR context。

## 3. 当前根因排序（暂定）

1. **DQM pop 被自身状态/ token/ credit 闸住**（最贴合观测：q268 有 677+ 包、popready=1、QM DQM_POP_ENABLE=1，却 popped 恒 7；清 copy_pd valid 不影响；t13/t14 是否跑尚未用 PC/trace 证实）。**DQM 冻结比 t13/t14 停摆更上游**，不能只盯 runner。
2. **t13/t14 未被调度/入口 context 未生效**（次高；若 E1 显示 PC 从不进 0xD94/0xD5C、单任务 trace 只有 wakeup 或空 buffer 即坐实；可能涉及 RNR 场景的 context 装载、thread/runner core 映射、或 CPU_RX_COPY 依赖的某个 host 初始状态）。
3. **VIQ28 dispatch credit 不归还/0x13f0 信用表冻结**（现象清楚，但更像结果：credit=20、diff=16 与 popped=7 并不完全一一对应，且表由 runner/硬件运行期维护，host poke 无效，不应作为根因直接改）。
4. **recycle ring17/18 / ffc=0 / ring topology / data_path_init_fiber**：p94 已带 `recycle_rings=1` 创建 ring17/18、IRQ53/54 注册，q268 仍冻；且缺 ring17 首批不可能在 7 包时满（容量 16384），故排除为首包根因。ffc/data_path_init_fiber 无证据直接作用于 DQM pop，列为后续。
5. **PD FIFO slot2/3 误判**：已排除；slot2/3 是 q268 正常位置。

## 4. 证据清单（sha256 随日志文件）

- QM/QM group8/DQM/copy_pd/RNR1 快照：port/owrt-test/logs/p96-stockprobe-all.txt；port/owrt-test/logs/p96cd-stockprobe.raw；port/owrt-test/logs/p96base-stockprobe.raw；port/owrt-test/logs/p96-copypd-clear.raw；port/owrt-test/logs/p96-wakezero.raw；port/owrt-test/logs/p96-summary.txt。
- stock 排空直接证据：port/owrt-test/logs/p93stock-baseline.txt；port/owrt-test/logs/p93stock-after-arp1.txt；port/owrt-test/logs/p93stock2-burst-pre.txt；port/owrt-test/logs/p93stock2-burst-post.txt；port/owrt-test/logs/p93stock2-burst2-pre.txt；port/owrt-test/logs/p93stock2-burst2-post.txt；port/owrt-test/logs/p93stock2-qmsample-arpfast.txt；port/owrt-test/logs/p93-stock-arpq.txt。
- probe 冻结与 recycle 排除：port/owrt-test/logs/p94-summary.txt；port/owrt-test/logs/p94-before-arp.txt；port/owrt-test/logs/p94-after-arp.txt；port/owrt-test/logs/p94-arp2-pre.txt；port/owrt-test/logs/p94-arp2-post.txt。
- 源码：port/xrdp/gen-src/rdd/rdd_init.c:440-588（image_1_context_set）；port/xrdp/gen-src/rdd/rdd_runner_defs_auto.h:364-368,447-450；port/xrdp/gen-src/rdd/rdd_data_structures_auto.h:276-391,3483-3496,3765-3776；port/xrdp/gen-src/rdp_subsystem/data_path_init.c:1898-1910,2241-2264；port/rdpa-core/rdp_subsystem/xrdp_drv_qm_ag.h:152-180；port/rdpa-core/rdp_subsystem/XRDP_RNR_REGS_AG.c（PROFILING/PC 偏移）；port/rdpa-core/rdp_subsystem/XRDP_DQM_AG.c（DQM 寄存器）；port/xrdp/analysis/cfe-ref.md；port/xrdp/analysis/recycle-ring-plan.md；port/xrdp/analysis/host-init-diff.md。
- 旧报告已更正：p95 trace（`port/owrt-test/logs/p95-trace.txt`）不用于结论；p92 的 0x82220d94/0x82220d5c poke 无唤醒意义（是 trace buffer 地址巧合）。


## 5. task-35 复核更新（2026-12-24 09:55）

本节是 p97/p97b/p98 与源码逐字段核对后的结论，**取代并更正 §2/§3 中与本节冲突的推断**（特别是“DQM 自身拒 pop”、p95 all-task trace 可证 t13/t14 未运行、pcsample 可判 t13/t14 未调度）。

### 5.1 QM_GLOBAL_CFG_DQM_* 的 0xa0 越界核验与 q268 popready/notempty 真实来源

- 驱动读法：port/rdpa-core/rdp_subsystem/xrdp_drv_qm_ag.c:126/150/174 用 RU_REG_RAM_READ(0, q_idx/32, QM, QM_GLOBAL_CFG_DQM_*)；RU_REG 步长 4 字节。第 9 批（q256..q287）实际地址：
  - FULL：0x40 + 4*(q/32)，q268→0x82100040+0x20=0x82100060；
  - NOT_EMPTY：0x70 + 0x20=0x82100090；
  - POP_READY：0xa0 + 0x20=0x821000c0。
- XRDP_QM_AG 的 RAM_CNT=8 比硬件批数少 1，但寄存器描述明确“9 Batches are needed for 288 queues... last batch 287-256”。所以 probe 读 0xc0/0x90/0x60 不是越界 bug，而是正确位置；p98 stock 三处全 0（q268 空）；probe 0x60=0、0x90=0x1000、0xc0=0x1000（bit12=q268），即 full=0/notempty=1/popready=1 是 DQM 状态字真实值。
- 端序：LINUX_KERNEL 分支的 READ_32 是 native little-endian 无 swap（access_macros.h:272-276）；probe 的 raw readl 0x1000 bit12 就是 q268 对应位，不需要再 swap。
- 结论：q268 的 full/notempty/popready 没有越界误读；但 popready=1 只表示 DQM 侧有可 pop 队列项，不代表 QM 会 pop（见 5.2 的 PD FIFO 满）。

### 5.2 DQM 全局/q268 解码与 popped≡7 的守恒关系

- DQM 寄存器块基址 0x8218004c（p97 boot 日志 remap 0x8218004c）。按 XRDP_AG.h:15608-15643：IRQ_STS=+0x04(0x82180050)、IRQ_MSK=+0x08(0x82180054)、TOKENS_USED=+0x18(0x82180064)、NUM_PUSHED=+0x1c(0x82180068)、NUM_POPPED=+0x20(0x8218006c)、STATUS=+0x7b4(0x82180800)。
- 观测值：probe tokens_used=0x127(295)、pushed=0x2ac(684)、popped=0x07(7)，并持续增长 pushed；stock p93/p98 tokens=0x128(296)、pushed=popped（p98 为 0x5ed）且随流量同步增长；两边 irq_sts/irq_msk=0。
- STATUS=0x00040000：按 XRDP_DQM_AG.c:418-450，字段 Q_AVL_TKN_SPACE mask=0x0fffffff bits0..27，语义“Queue Available Unused Token Space”，0x40000 表示约 262144 可用 token，**不是错误位**；DQM 并未 token 耗尽/满。TOKENS_USED 296 是队列结构当前已用 token，稳定正常。
- DQMOL q268 队列上下文 @0x82184180（p96/p97/p98 一致可读；字段见 XRDP_DQM_AG.c:553-780 与 XRDP_AG.h:3279-3336）：
  - w0=0x00400003：MAX_ENTRIES=(w&0x7ffff0)>>4=0x40000=262144；Q_DISABLE_OFFLOAD(bit3)=0；Q_TKN_SIZE(bits1..0)=3（token 为 4 words）。
  - w1=0x00606480：Q_SIZE(bits31..16)=0x60=96 words；Q_START_ADDR(bits15..0)=0x6480（QSM 基址 0x4000 byte）。
  - w2=0x80000000：CFGB_ENABLE(bit31)=1；w3=0。
  - w4=PUSHTOKEN、w5=PUSHTOKENNEXT、w6=POPTOKEN、w7=POPTOKENNEXT（32-bit token 指针）。
- probe w4..7=80a08800 80a10800 809d0800 809e0800：push 链明显领先 pop 链，与 q268 dqm_valid=677 一致。stock p98 w4..7=80a40800 80a60800 80a40800 80a60800（w4==w6、w5==w7），即 DQM 排空时 push==pop 指针；这是 stock 正常排空的直接硬件证据。w0..w3 两者完全相同，排除 q268 DQM 配置差异。
- 守恒：pushed 684 − popped 7 = 677 = DQM 中排队数（q268 dqm_valid=677）= QM q268 total_valid 679 − 2 个 PD FIFO 有效槽（0x14a0/0x14b0）。因此 **popped 停在 7 的原因是：DQM 已把 7 个 PD 交给 QM，其中 5 个后续被释放（probe stage3 曾收到 rx_pkts=2，说明早期确有消费），另有 2 个一直占在 q268 的 2-entry PD FIFO 里**；PD FIFO 满后 QM 不能再 pop，所以 popped 恒 7、QM valid 继续只增不减。
- 由此，p96 清 copy_pd slot2/3 的 VALID 位不改 QM/DQM 数，是因为 **QM 的“PD FIFO 满”条件由 QM 内部/硬件 FIFO 指针与 credit 判定，不回头读 copy_pd VALID**；清 VALID 既不归还槽位也不发 QM_PD_FIFO_CREDIT_FREE，故不 pop 是预期的。**根因不在 DQM 拒 pop，而在 q268 PD FIFO 的消费者 t13/t14 未把这两个槽消化/释放。**
- popped 恒 7 的硬件条件候选：QM q268 pop 需同时满足 (a) DQM q268 非空且 pop_ready=1（已满足），(b) DQM/QM token 可用（status 显示可用，tokens_used 稳定，已满足），(c) q268 PD FIFO 有空槽（当前 2/2 满，**唯一不满足项**），(d) QM 全局 enable/arbitration（en_ctl=0x307 与 stock 同，已满足）。排除 (a)(b)(d)，锁定 (c)。

### 5.3 RNR 任务调度/唤醒：QM group8→t14→t13 两级链（含不确定点）

- QM RUNNER_GRP_RNR_CONFIG（XRDP_QM_AG.c:2732-2786；xrdp_drv_qm_ag.h:158-180）：只有 rnr_bb_id / rnr_task / rnr_enable 三个字段；rnr_task 唯一语义为“Runner Task number to be woken up when the update FIFO is written to”。group8 raw=0x00010e01 → enable=1、bb_id=1、rnr_task=14。它直接唤醒 t14（CPU_RX_COPY_UPDATE_FIFO），**没有独立的 PD FIFO 唤醒任务字段，也不是直接唤醒 t13**。
- 固件入口与上下文（rdd_runner_1_labels.h:1-38；rdd_init.c:440-588）：0xD94 是 image_1 cpu_rx_copy(t13) 代码入口偏移，0xD5C 是 cpu_rx_copy_update_fifo(t14) 入口偏移；R16 高 16 位是入口 PC（word 索引为 0xD94/4=0x365、0xD5C/4=0x357）。这两者不是数据字，p96 对 0x82220d5c/0x82220d94 的 poke 打在 RNR trace buffer（0xC00..0xDFF，128×4B）上，读回的 22c6xxxx 是 trace event，不是 wakeup_request 初值；p92 从这些地址读 0xffffffff 无唤醒含义。
- image_1 更新线程模式：t2 R12=0x19、t8=0x59、t10=0x89、t11=0xA9、t14=0xD9（rdd_init.c），即 R12=((consumer_thread<<4)+9)；配套 rdd_defs.h:58 有 THREAD_WAKEUP_REQUEST(x)=((x)<<4)+1。形态强烈表明 t14 在消费 update FIFO 后负责唤醒 t13（其 R11=0x16c0 指向 UPDATE_FIFO，t13 的 R11=0x13F01480 指向 credit 表+PD FIFO；t13 R14=0x13D00400 为 PSRAM_GET_NEXT+CPU_RX_SCRATCHPAD，R12=0）。**精确语义待证**：固件用 +9 而非宏的 +1，+8 位（wakeup 请求的某种条件/批量标志）需在 runner_fw_1.c 反汇编 t14 循环确认；暂作为强推断而非已证事实。
- host 侧从未直接触发 t13/t14：grep ag_drv_rnr_regs_cfg_cpu_wakeup_set 全部调用只出现在 cpu_rx coalescing（t3）、TM flush、DHD TX/RX complete、misc_shell 调试等；rdd_cpu_proj_init 初始化写的是 t4(CPU_RX_METER_BUDGET_ALLOCATOR)，运行后实测 RNR1 wake=3 是 t3 后续覆盖。因此 p92 向 RNR1+0x04 写 13/14 是“host 手动 kick 任务”，不是 QM 的正常消息路径；它只把线程置为可跑，若线程因 FIFO/credit/入口条件不满足立刻退出，或需要 BBH/update FIFO 的消息，就不会有可见变化。**p92 无效不能推出 t13/t14 未调度，也不能推出唤醒链断。**
- 当前能确定的调度关系：PD 从 DQM→QM PD FIFO 后，QM 写 q268 的 update FIFO（0x16c0）并唤醒 t14；t14 消费 update FIFO 并应转发唤醒 t13；t13 消费 PD FIFO 并归还 credit / 写回 0x13f0，再由 dispatcher/VIQ28 补 credit。0x16c0 全 0 在 stock/probe 快照都成立，可能是 t14 已消费掉（瞬时非空）也可能是 QM 未写，单看快照不能区分，需要 UPDATE_FIFO_PTR（见 §6）。
- VIQ28/0x13f0 不是根因：0x13f0 是 dispatcher credit 镜像，RQ credit=20 与 stock 静态 target/common_max 相同；stock 流量下 0x13f4=credit_cnt 动态增长且 0x13f8=(credit-16) mod 4096；probe 冻结是 DQM pop 停止后的结果，p87 poke 0x13f0 无效符合其硬件镜像语义。

### 5.4 p95/p97 trace 与 pcsample 判读修正

- p95 all-task trace（stage4 rnrtrace，mode=0、task=0、dis_wakeup_log=0、wrap=1、未 reset_fifo）：128 条全部 task=3（INTERRUPT_COALESCING）、ev=1/2、pc word=0x622（打印 byte 0x1888，*4 换算正确）、acc=0x622，无 t13/t14、无 ev=3。按 rdp_drv_shell.c 的解析：ev1/ev2 是线程上下文切入/切出事件；ev3(wakeup) 只在 single-task 模式且未禁用 wakeup log 时记录。p95 的窗口内约 18 个 ARP 请求、无回包，q268 total 只增 3 包；且 t3 是定时 coalescing 线程，因此“只有 t3”不能证明 t13/t14 从未执行（stock 未做同窗口 all-task 对照），**p95 只能作为弱线索，不能作为根因证据**。
- p97/p97b stage4 单任务 trace t13/t14（mode=1、task=13 或 14）返回 buffer 全 0xFF、printed=0；但该 stage **没有新流量**（前后 q268 total 不变、popped=7 不动），无包进入时 t13/t14 本就不应运行；且 mode/task 极性尚未用 stock 单任务 trace 标定（只验证了 p95 mode=0 能出事件）。因此 p97 stage4 的全 0xFF 不能判“t13/t14 从未调度”，需带流量的 p99 和 stock 对照。
- p97 pcsample（500ms，约 95k 次采样）：core1 threads=0,0,0,47752,25,0...，idle≈47684，active=0，top PC 0x640..0xf80；p98 stock 对照同样 t13=t14=0（core1 t3=97.5%、t4=2.5%，PC 同样分散 0x37..0x161c，idle 47784/active0），而 stock q268 正常排空。说明 **pcsample 采样不到短任务 t13/t14，thread 直方图不能用来判 t13/t14 未运行**；且 pcsample 每轮先读 PC_STS 再读 PROFILING_STS 有撕裂，idle 与 t3=99.9% 同时出现也说明 bit13/CURR_THREAD 在读瞬时不一致。pcsample 的 win[0xD5C..]/exact_0xD5C 用 byte 地址比 word PC，必然误判；top24 PC 需要 *4 才能对应 byte 地址。
- 结论：现有日志尚不能区分“t13/t14 没被调度”与“t13/t14 被调度但在入口/资源检查处退出或阻塞”。需要 §6 的带流量 PC 直方图 / FIFO 指针 / stock 对照。

### 5.5 更新后的根因候选排序（09:55）

1. **t13/t14 消费链未推进（最高）**：q268 PD FIFO 的 2 个槽被持续占用（VALID=1，payload 不变），DQM 中 677 包积压，QM popped 恒 7。分支：
   - 1a QM 因 PD FIFO 指针/credit 满不再 pop（最符合守恒；见 §6 读 PDFIFO_PTR 验证）；
   - 1b QM 已写 update FIFO 唤醒 t14，但 t14→t13 的转发/唤醒或 t13 入口条件有问题（需看 UPDATE_FIFO_PTR、PC_STS 直方图、带流量单任务 trace）；
   - 1c t13 被调度但阻塞在 host 资源（feed buffer / recycle ring / PSRAM_GET_NEXT=0 / scratchpad）；p97b 已加 recycle ring17/18 仍冻，且缺少 feed 缓冲闭环可致 t13 等 buffer，需查 host ring 状态。
2. **host 运行时缓冲/回收闭环缺失**（中高，与 1c 相关）：recycle ring17/18 已排除为唯一首包原因，但 feed ring 补给、CPU RX 数据环 3/4 的映射/描述符、以及 rdd_data_path_init 后 host 侧使用的 buffer 生命周期仍可能让 t13 在取到 2 个 PD 后卡住；支持证据是 p96 清 VALID 不恢复，说明卡在消费/FIFO 指针而非描述符有效位。
3. **RNR image_1 context/唤醒配置未生效**（中）：host 读 RNR_CNTXT 得到 t1/t2/t13/t14 相同的 4-word 周期模式，不能证明 context 正确或错误；需用正确 stride 0x80 + swab32 复核或停 RNR 后读，不能盲写。
4. **DQM 令牌/使能问题**（低，基本排除）：tokens_used 稳定 295/296、STATUS Q_AVL_TKN_SPACE=0x40000、w0..w3 与 stock 一致、push 领先 pop 指针守恒；DQM 不是瓶颈。
5. **VIQ28/0x13f0 credit 配置**（低，排除为根因）：0x13f0 是 dispatcher credit 表，20 是有效 credit；stock 动态增长而 probe 冻结是下游不 pop 的结果。

## 6. 最省板测/源码验证步骤（任务 4，均为只读或最小风险）

### E6（最先做，零改写、只读）：读 QM FIFO 指针与 DQM 动态
- QM PDFIFO_PTR：基址 QM=0x82100000，PDFIFO_PTR offset 0x6000，每队列 1 word，q268=0x82106430，q267=0x8210642c，q256=0x82106400；字段 WR_PTR bits0..3、RD_PTR bits8..11（XRDP_AG.h:1258-1276，以本文件寄存器定义为准）。若 q268 的 (WR_PTR-RD_PTR) mod 16 == 2 → PD FIFO 满，坐实 QM 因无空槽不 pop；同时读 q267/q256 作对照。
- QM UPDATE_FIFO_PTR：offset 0x6500，16 项 stride 4（0x82106500..0x8210653c）；WR_PTR bits0..8、RD_PTR bits9..15。遍历找 image_1 / group8 对应项：若 wr!=rd → 有 update entry 未被 t14 取走；若全等 → update FIFO 为空（t14 已取完或 QM 未写，两者需结合 PDFIFO_PTR 与 wakes 判断）。
- 在 probe 与 stock（p98）各用同一只读 peek 在 ARP 洪泛前后采样 2-3 次，记录 DQM q268 qctx w4..7（0x82184180）、QM PDFIFO_PTR、UPDATE_FIFO_PTR、copy_pd[2/3] word0；同时保存 DQM pushed/popped。期望 stock 的 PDFIFO_PTR 随流量推进，probe 的 WR_PTR 单调到满、RD_PTR 不动。
- 说明：driver 的 peek 读 MMIO 应保持与 stockprobe 一致的 raw/native endian 口径；不要用 pcsample 的 word/byte 混用方式解析。

### E7（次优先，判“是否调度”）：带流量采 PC_STS 直方图 + 同窗口单任务 trace
- 现有 probe 模块若已有单任务 trace stage（p97 stage4 的 mode=1/task=13,14），需在 stage 期间持续发 ARP/ICMP 流量（≥1 分钟或 ≥100 包），并补一个 stock p98 同参数对照；另确认 mode 字段极性（stock 上 mode=1 task=3 应能记录 t3 事件，mode=0 为 all-task）。
- 更直接：只读采样（基于 pcsample 改两点：先读一次 PROFILING_STS 后立刻读 PC_STS，或只取 PC_STS 低 13 位），在 ARP 洪泛期间统计 PC 的 13-bit word 值直方图，重点窗口：
  - t13：word PC 0x365..0x390 左右（byte 0xD94..0xE40）；
  - t14：word PC 0x357..0x365 左右（byte 0xD5C..0xD94）；
  并统计 PROFILING_STS.CURR_THREAD_NUM==13/14 次数。stock 必须能看到命中；probe 若 0 命中且 PDFIFO_PTR 满 → t13/t14 未运行；若 probe 看到 t13 入口但 PC 停在等待循环 → 阻塞在资源。

### E8（host 侧，纯源码/日志）：核对 feed/recycle 与数据环
- 检查 probe host 侧 RX ring0 的描述符/包计数、feed ring（rx feed）补给线程、ring17/18 recycle 回收，以及 CPU RX data ring3/4 是否被初始化/映射/填充；在流量下看 feed 缓冲是否耗尽。
- 重点对比 p94（recycle_rings=1）与 stock 的 host ring 使用数：若 feed free 归零、recycle 不回补或 ring3/4 无 ring，则支持 1c（t13 等 buffer）。若 feed 充足，则转向 1a/1b。

### E9（仅在 E6/E7 需要二分时，最小风险 poke）
- 先记录 t13/t14 scratch 与 PD FIFO 当前值，然后向 RNR1 CFG_CPU_WAKEUP(0x82281004) 写 14、再写 13，同时用 E7 的 PC_STS 高频采样观察是否进入入口、PDFIFO_PTR.RD_PTR 是否推进；之后读 0x82106430、0x82184180、0x13f0..0x13fc、0x1678、0x13d0。p92 已做过写 13/14 但未配 PC 采样，故不能区分“未进入”与“进入即退”。
- **不要盲写**：RNR_CNTXT（0x82238000+thread*0x80）、0x16c0、0x1480、0x13f0、trace buffer（0xC00..0xDFF）；这些写会破坏 runner 状态或误改 trace。p99 若要做单任务 trace，先确认 mode/task/wakeup_log 极性，避免重复 p97 的无流量空转。

## 7. 证据与 sha256（截至 09:55）

- 本报告：port/xrdp/analysis/wake-analysis.md（sha256 见回执；本轮写入后重算）
- 既有报告：port/xrdp/analysis/rxcopy-analysis.md（cec9a864ebee87b5030b5fb5bc3a6d7925b6f10cc6da4ab5bc6eed74cf9fcc4a）
- 源码：
  - port/xrdp/gen-src/rdd/rdd_runner_1_labels.h（2cad491e717521ccb05a2a71c382db8d00ea351653acff653e68a2ed2187406d）
  - port/xrdp/gen-src/rdd/rdd_defs.h（ebfffd9ff6b042a171647becb3429b6c397fda5b715797c463075e8492f4c727）
  - port/xrdp/gen-src/rdd/rdd_init.c（9ec483f4e45230be4f0a3c8867c43b428d3fbc354583b04a37b430a907effa08）
  - port/rdpa-core/rdp_subsystem/xrdp_drv_qm_ag.c、XRDP_DQM_AG.c、XRDP_QM_AG.c、XRDP_RNR_REGS_AG.c、access_macros.h（行号见正文）
- 日志：
  - port/owrt-test/logs/p96-stockprobe-all.txt（b951e76a8b80b712d52f79c8e84f1d87b903145e6b92c0da540a24f61f1b1ead）
  - port/owrt-test/logs/p97-summary.txt（d04001c2707e3b53409b872f5fcef6b04161f865c1fab262f02472b83f8270e8）
  - port/owrt-test/logs/p98stock-summary.txt（5dffc427c3d59bb2193b0381b74e5cf3d5c5b852f421e4255119cbf6976217e9）
  - port/owrt-test/logs/p97-pcs1-clean.txt（4c0bf1f968c0993e0f25a1366b2034fb29924e570cbb6f72c6d44f16cb1bcd27）
  - port/owrt-test/logs/p97-pcs2-clean.txt（e18d3a680a4622e587c33e5e9e68c6273924f0bdbf3160d1ff7640fc08ddf114）
  - port/owrt-test/logs/p98stock-stockprobe.txt、p98stock-pcsample-c1-1.txt、p97-stage4-t13.txt、p97-stage4-t14.txt、p96base-stockprobe.raw、p96-copypd-clear.raw、p93stock*.txt（记录台账）

（本文件为 task-35 09:55 更新版；§2 的 E1–E5 与 §3 旧排序中与 §5 冲突处以 §5 为准。）
