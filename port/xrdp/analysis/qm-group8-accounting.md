# QM group8 记账核对：PDFIFO/UPDATE 指针、DQM 计数与 t13 冻结位置

日期：2026-12-26（CST）。作者：rx-qm-analyst（task-103）。范围：只读离线源码与既有板测日志，未改 probe 源码/ko，未接触板卡。
主要证据日志：`port/owrt-test/logs/p136-insmod-console.txt`、`p136-summary.txt`、`p133-insmod-console.txt`、`p119-insmod-slice.txt`、`p126-summary.txt`、`p118-run-console.txt`，以及 stock 对照 `oracle2-baseline.txt`、`p100-m3-start.txt`、`p101b-Apre-raw.txt`、`p102-summary.txt`、`p104-A-before.txt`、`p112-stock-scan-*`。

## 0. 一句话结论

- probe 的 QM group8（q267/q268）静态配置、q268 队列上下文、`DQM_CFG` 与 stock 对照完全一致（§1），固件 image1 与 stock 逐字节相同（`p136-summary.txt`/前序 task-95）。
- p136 早期冻结快照可以精确对账：q268 累计从 DQM pop 5 个 PD、向 PDFIFO 写入 5 次（UPDATE FIFO 5/5 已被 t14 取走），其中 t13 只消费 3 个：前 2 个完成（trace `0xD94→0xE68` 各 2 次并清 valid），第 3 个进入 `0xD94` 后卡住，余下 2 个占满 PDFIFO 的两槽（serial 37/36，slots 2/3），此后 DQM 继续 push、pop 停在 7（全局；q256 占 2，q268 占 5）（§3、§4）。
- `PDFIFO_PTR` 的 4-bit 字段不是线性“差 8 = 2 slot”的普通计数器：2-entry FIFO 下累计第 N 次写/读的编码为 `N mod 4 = 0,1,2,3 → 0x0,0x1,0x8,0x9`。`0x901` 是 Nw≡1、Nr≡3（差 2 项，满），`0x808`/`0x101` 是空，`0x109` 也是满（1 槽相位差 2）；`0xa05` 属于 `UPDATE_FIFO_PTR`（8-entry，WR=5/RD=5），两者不可混用 `wr-rd` 直接读数（§2）。
- 槽 0/1（`0x1480/0x1490`）全 0、槽 2/3（`0x14a0/0x14b0`）有效，与 group8 同时覆盖 q267/q268、每队列 2-entry 的使用方式相符（q267 全程 `total_valid=0`，q268 使用 slots 2/3 的 2 项）；这是推断性解释，手册未明文写“按队列切 4 槽表”（§2.2）。
- 当前冻结不是 group8 指针/更新 FIFO 账本卡住：UPDATE FIFO WR==RD 且 t14 已消费 5/5；核心仍是 t13 在第 3 个 `0xD94` 后未能继续到 `0xE68`（§4）。

## 1. 静态配置、表布局与上下文对照（全与 stock 一致）

### 1.1 group8 / group3 配置

- 源码（BCM6858 非 G9991 分支）：group8 覆盖 `start_queue=267,end_queue=268`、`pd_fifo_base=IMAGE_1_CPU_RX_COPY_PD_FIFO_TABLE_ADDRESS(0x1480)>>3=0x290`、`upd_fifo_base=0x16c0>>3=0x2d8`、`pd_fifo_size=qm_pd_fifo_size_2(0)`、`upd_fifo_size=qm_update_fifo_size_8(0)`、`rnr_task=14`、`rnr_bb_id=get_runner_idx(cpu_rx_runner_image)=1`、`enable=1`（`port/rdpa-core/rdp_subsystem/data_path_init.c:2252-2262`；枚举值见 `port/rdpa-core/rdp_subsystem/rdp_drv_qm.h:151,159`）。
- group3 单队列 q256：`start=end=256`、`pd_fifo_base=0x1740>>3=0x2e8`、`upd_fifo_base=0x1540>>3=0x2a8`、`rnr_task=2`（`data_path_init.c:2152-2162`）。
- 实测原始值：group8 `rnr=00010e01`、`qcfg=010c010b`（start267/end268）、`pdfifo=00001480`、`upd=000016c0`（`p100-m3-start.txt:830-831` 附近；stock 同 `oracle2-baseline.txt:81`；probe p136/p133 live 同）。
- 表大小：image1 copy PD FIFO 表 0x1480 共 4×16B（`rdd_runner_defs_auto.h:364-368`，结构 `rdd_data_structures_auto.h:3483-3496`）；copy update FIFO 0x16c0 共 8×4B（`rdd_runner_defs_auto.h:447-451`，结构 `RDD_UPDATE_FIFO_ENTRY_DTS` `rdd_data_structures_auto.h:1451-1482`）；dispatcher credit 表 0x13f0 共 3×4B（`rdd_runner_defs_auto.h:337-341`）。
- `QM_RUNNER_GRP` 字段文档：`pd_fifo_base/upd_fifo_base` 是 8-byte 地址（`Byte_addr=BASE_ADDR*8`），`pd_fifo_size` 0=2 entries，`upd_fifo_size` 0=8 entries；`rnr_task` 为“update FIFO 被写入时唤醒的 runner task”（`port/rdpa-core/rdp_subsystem/xrdp_drv_qm_ag.h:158-175`）。即 group8 每队列 2 个 PD FIFO 槽、8 个 update 项，符合观察到的 pending=2。

### 1.2 q268 队列上下文与 target_mem 语义

- 队列上下文 raw（`p100-m3-start.txt:833,839-841`；stock `oracle2-baseline.txt:86-90`）：q256=`0x00000e0d`（wred=13、copy_dec=0=low、copy_to_ddr=0、ddr_copy_dis=0、agg_dis=1、fpm_ug=3）；q257/q258=`0x00000e00`；q267=`0x00000e1d`（wred13、copy_dec=1=high、ddr_copy_dis=0、agg_dis=1）；**q268=`0x00000f1d`（wred13、copy_dec=1、ddr_copy_dis=1、agg_dis=1、fpm_ug=3）**。字段布局见 `XRDP_AG.h:1058-1091,1113-1116`，字段描述 `XRDP_QM_AG.c:4071-4199`（`DDR_COPY_DISABLE`：never copy to DDR；`AGGREGATION_DISABLE`：never aggregated PDs）。
- 配置来源：`port/rdpa-core/rdp_subsystem/data_path_init.c:2079-2096`：CPU_RX 队列继承 copy_ddr=0/aggregation_disable=1；COPY_NORMAL 设 `copy_dec_profile=HIGH`、`wred_profile=CPU_RX`、`ddr_copy_disable=1`；随后 COPY_EXCLUSIVE 只改 `wred_profile` 与 `ddr_copy_disable=0`（`copy_dec=HIGH` 保留），与 q268=`0xf1d`、q267=`0xe1d` 完全一致。
- `RDD_PROCESSING_TX_DESCRIPTOR_DTS` 的 `target_mem_1` 在 offset8 bit6、`target_mem_0` 在 offset12 bit6、`abs` 在 offset12 bit5（`rdd_data_structures_auto.h:278-386,456-459,520-523`；该结构用于 `RDD_CPU_RX_COPY_PD_FIFO_TABLE`，见 `rdd_data_structures_auto.h:3483-3496`）。字段本身无文字定义；结合 QM ISR 位描述（bit10：PD 标了 target_mem=1（位于 PSRAM）却同时置 abs；`xrdp_drv_qm_ag.h:598-600`）与 q268 的 `ddr_copy_disable=1`，p136 的 `copy_pd[2]/[3]` 解出 `tm1=1、tm0=1、abs=0` 正好对应 q268 的 PSRAM copy 路径，是预期状态，不构成 target_mem/abs 冲突；并且 stock 同 ctx 下该字段正常流动。
- 驱动侧没有 host 写 PDFIFO/UPDATE/credit 的内容：`rdd_cpu_rx.c` 只写 CPU_RX/RECYCLE 中断 DDR 地址（`0x13c8` 等）及 ring 描述符，`AG` 只有 getter 读 `PDFIFO_PTR/UPDATE_FIFO_PTR`（`XRDP_QM_AG.c:2737-2782`）；这解释了为什么上板只能看到框架状态，真正的消费发生在 t13/t14。

## 2. 指针编码：为什么 0x901/0x808/0x101/0x109 不是普通差值

### 2.1 寄存器字段

- `QM_PDFIFO_PTR`（offset 0x6000 + 4*q，RAM_CNT 0x11f=287）：`WR_PTR` bits0..3（mask 0xf）、`RD_PTR` bits8..11（mask 0xf00）（`XRDP_AG.h:1258-1291,15101-15109`；AG getter `XRDP_QM_AG.c:2737-2782`）。
- `QM_UPDATE_FIFO_PTR`（offset 0x6500 + 4*n，RAM_CNT 0xf=15）：`WR_PTR` bits0..8（mask 0x1ff）、`RD_PTR` bits9..15（mask 0xfe00）（同处 `XRDP_AG.h:1258-1291`）；offset 定义见 `XRDP_AG.h:15101-15109`。
- 驱动只给字段名（`XRDP_QM_AG.c:4845-4960`），没有单位说明；单位由队列容量和观测反推。probe 现有 helper 已注明“4 ptr units per 16B slot, not raw PD count”（`p136-insmod-console.txt:473`）；不要把 `(wr-rd)&0xf` 当精确 PD 数。

### 2.2 4-bit PDFIFO 指针的实测编码（2-entry/null 指针）

若累计写次数为 Nw、读次数为 Nr，观察值（probe 多点，跨 p118/p119/p126/p133/p136）与 `N mod 4` 对应为：

| N mod 4 | WR/RD 字段值 | 观察例 |
|---|---|---|
| 0 | 0x0 | 初始 `q267=0`、`q257/q258=0` |
| 1 | 0x1 | `0x101`（Nw=1,Nr=1，空）；`0x901` 的 WR=1（Nw=5≡1） |
| 2 | 0x8 | `0x808`（Nw=2,Nr=2，空） |
| 3 | 0x9 | `0x109`（Nw=7≡3，Nr=5≡1 → 满）；`0x901` 的 RD=9（Nr=3≡3） |

- 满条件是两个 4-bit 字段的“相位”差 2 项（各 2-entry ring 占满）：`0x901`（1 vs 9）与 `0x109`（9 vs 1）都对应 pending=2，而不是 `0x8` 个字面差值。
- 空条件为相位相同：`0x101`、`0x808`、`0x109` 之前一点 p133 的 `0x101→0x808→0x109` 是环回绕，不是单调增长；q256 p133/p136 的 `0x808` 表示 2 次写入 2 次读出后的空。
- 这条编码规则来自行为反推（软件文档未定义 bit 语义），但能同时解释 p136、p133、p126、p119 全部观察；若后续读到与规则冲突的值，应优先怀疑读取时序/寄存器位宽，而不是用 `wr-rd=8` 下结论。

### 2.3 8-entry UPDATE FIFO 指针

- 观测到的低字段为 0..7 的项索引，WR==RD 表示空（至少在线性区）：p136 `0xa05`→WR=5/RD=5（t14 已把 5 次写入全部读走）；p133 `0xe07`（7/7）；`0x402`（2/2）；`0x201`（1/1）。
- 高 wrap 位未在样本出现（只看到 0..7），报告不臆造 9-bit/7-bit 高位语义；用 `(raw&0x1ff, (raw>>9)&0x7f)` 即可核对已观测状态。

### 2.4 为什么 slots 0/1 空、2/3 有数据

- group8 同时覆盖 q267 和 q268，共 2 个队列；表 0x1480 物理上有 4 个 16B 槽，每队列 2-entry（来自 `pd_fifo_size=0` 即 2 entries）。实测 `copy_pd[0]/[1]`+`0x1490` 为 0，`copy_pd[2]/[3]`（0x14a0/0x14b0）为 q268 的两个有效 PD（`p136-insmod-console.txt:462-469`；p133 同），且 q267 全程 `total_valid=0`（`p133-insmod-console.txt` live）。
- 因此“slots 0/1 空、2/3 有效”不是槽位分配 bug，而是 q267 未用、q268 占满自己的 2 项。**注意**：C 头文件/驱动没有明说每队列如何切分 4 槽，以上是按行为+容量+双队列同组的推断；验证时以 q267 无流量、q268 p136 对账闭环为准（§3）。

## 3. p136 精确记账（冻结快照）

### 3.1 p136 冻结时原始数据链

- t=190.63 baseline (`p136-insmod-console.txt:457`)：`q268 total_valid=169/17990, dqm_valid=167/17870, drop=0, not_empty=1, pop_ready=1`。
- t=190.65 (`:460`)：DQM global `tokens=291, pushed=174, popped=7, queued=167`。
- t=190.84 (`:473`)：`q268 PDFIFO_PTR=0x901 (WR=1, RD=9)`；helper 提示 `ptr_delta_words=8, pd_slots_hint=2`；q256 `PDFIFO_PTR=0x808 (WR=8,RD=8)`；`UPDATE_FIFO_PTR[group8]=0xa05 (WR=5,RD=5)`。
- t=190.74–190.78 (`:467,469`)：`copy_pd[2] valid=1, flq=268, serial=37, plen=60, bnnum=1, tm1=1, tm0=1, abs=0, bn0=0x16`；`copy_pd[3] valid=1, flq=268, serial=36, plen=60, tm0/tm1=1, abs=0, bn0=0x15`。slots0/1 全 0（`:462-465`）。

### 3.2 记账闭环

1. q256 有 2 个 CPU_RX PD（p136 的 image1 `pd_fifo` @0x1740 slots 0/1：serial 1/plen 120、serial 30/plen 145，`valid=0` 已清，`abs=1/tm1=1/tm0=1/bnnum=2`，`p136-insmod-console.txt:523-527`），其 `PDFIFO_PTR=0x808` 表示 q256 写了 2 次、读了 2 次，已空。计数上 q268 的 Nw 为 4k+5（余 1，因 pending=2 且 RD=9≡3 → Nr≡1）、q256 的 Nw 为 4k+2（0x808 双 8≡2）；又 global pushed 174 = (167 q268 queued + Nw_q268) + Nw_q256，仅有 5+2=7 这一组小解，因此 q256=2、q268=5 唯一确定（q267=0）。p133 另一次启动中 q256 同样 2 个 PD，解出 serial 31/40（`p133-insmod-console.txt:511-515`）。
2. DQM global popped=7；扣除 q256 的 2 次，**q268 累计 popped=5**；DQM queued=167 与 q268 `dqm_valid=167` 相等，说明当前 DQM 队列里剩余 167 个都属于 q268。
3. q268 cumulative pushed = queued 167 + popped 5 = **172**；加上 q256 的 2 次 push，global pushed=174 ✓（与 `:460` 完全一致）。
4. q268 `total_valid=169 = dqm_valid 167 + 2`，`bytes 17990 = 17870 + 2×60`，正好对应 PDFIFO 里 2 个 pending PD（`copy_pd[2]/[3]`，各 60B）。
5. q268 UPDATE FIFO WR=RD=5：q268 累计 5 次 QM pop→PD写入PDFIFO，产生 5 次 update；t14 全部取走（NRM 0x16c0 全 0，`p136-summary`/`p136` 日志）；**UPDATE FIFO 无积压**。
6. PDFIFO：累计 Nw=5（≡1→WR=1），Nr=3（≡3→RD=9），pending = 5-3 = 2 项（满）。即 q268 的 5 个 PD 中，t13 整体“读/取走”3 个，前 2 个完成，第 3 个尚未完成消费；待处理 2 个是 slots 2/3 的 serial 37/36。

### 3.3 p133 对照（同类闭环）

- `p133-insmod-console.txt:663`：q268 `PDFIFO_PTR=0x109`（Nw=7≡3→9，Nr=5≡1→1，pending=2 满）、q256 `0x808`（2/2 空）、`UPDATE_FIFO_PTR[group8]=0xe07`（WR=RD=7）；`:664` DQM `pushed=73, popped=25, queued=48`；`:597` 另有 `UPDATE_FIFO_PTR[group3]=0x402`（q256 2/2）。
- 核算：q268 popped=25-2=23，q268 update WR=23 mod8=7 ✓；PDFIFO Nw=23 mod4=3→9、Nr=21 mod4=1→1，pending=2 ✓；queued=71-23=48 ✓（73-2(q256)）。说明同一套编码在 p133 也自洽。

### 3.4 时序与快照边界

- p136 后续 t=190.87 的 `:474` 读到 `pushed=175, popped=7, queued=168`（因每行独立读寄存器，期间又到 1 个包）；而 `:457/:460` 是同一 early-post 段的 t=190.63–190.65 读数。**引用对账应使用 :457 + :460 + :473 + :467/:469 这组；不要把 :474 的 175/168 混进 174/167 的等式中**。summary 行的 169/167、174/7/167 与前者一致。

## 4. 3×D94、2×E68 与两次额外 wakeup-log、UPDATE FIFO 5/5 的对应

### 4.1 trace 原始事件（p136，1ms 早期窗口）

- 有效记录 12 条（buffer 128 项、116 项 0xFF，非覆盖丢失；`p136-insmod-console.txt:441-455`）：
  - task13：`#1 D94`、`#3 E68`、`#5 D94`、`#7 E68`、`#9 D94`，即 3 次入口 `0xD94`、2 次完成点 `0xE68`；线程内没有第 3 次 `0xE68`。
  - ev3 task0（wakeup_log 记录）：`#0 pc=8`、`#2 pc=0x1000`、`#4 pc=8`、`#6 pc=0x1000`、`#8 pc=8`，以及末尾 `#10 pc=8`、`#11 pc=8`。前 5 条与 D94/E68 交错；**末尾 2 条位于第 3 次 D94 之后**。
- 与 wakeup_log=0 对照：p134b 同流量窗口下只保留 5 条 task13 事件（3 D94 + 2 E68），多加的 2 条是 wakeup_log=1 带来的 ev3 task0 记录，**不是 t13 执行，也不是第三次完成**。
- `total_cnt=0` 是 idle 计数（trace 结果字段）而不是事件计数，不能拿它判“无事件”；有效证据是 buffer 里的 12 条记录（`p136-summary`/前序 t13 报告已澄清）。

### 4.2 与 UPDATE FIFO 5/5 的关系

- t14 的设计是：QM 每把一个 PD 从 DQM pop 放进 PDFIFO，就写一次 UPDATE FIFO 并唤醒 t14；t14 读 update FIFO 后尝试唤醒 t13（T14 模板以 `R12=0xD9; C2062E02` 唤醒 thread13，上下文 `t13 R11=0x13F01480, R14=0x13D00400, R12=0, R16=0x0D940000`）。
- p136 冻结时 UPDATE WR=RD=5：累计 5 次写入都已被 t14 读走；q268 PDFIFO Nr=3（t13 取了 3 个）、Nw=5（5 个进入），pending=2。因此第 4、5 次 update 发生在第 3 个 PD 卡在 `0xD94` 之后，t14 仍正常消费了它们（5/5，且 0x16c0 为 0），但 t13 没有从卡住的位置回到 `D94→E68` 的完成路径，所以 trace 里只剩两次 wakeup-log 记录（`#10/#11 pc=8`），不再出现第 3 次 `E68`。
- 严格边界：这 5 次 QM→PDFIFO 与 update WR 5 是计数闭环；两条额外 wakeup-log 是 t14/dispatcher 路径唤醒钩子的记录，与“第 4/5 次 update 到达”时间上一致，但**不能仅凭这 2 条 pc=8 证明二者一一因果**；且不能把 wakeup-log 的 ev3 task0 当作 t13 已完成 5 个。q267 全程无包（total_valid=0），不参与这 5 个计数。
- 冻结物理位置：t13 的上下文只指向 `0x13F0`（credit 表）、`0x1480`（PDFIFO）、`0x13D0`（PSRAM_GET_NEXT scratch）、`0x400`（CPU_RX scratchpad）、`0x1678`（COPY_LOCAL_SCRATCH），固件字数不含 0x16c0/0x15e0/0x3000 字面量（`port/rdpa-core/rdp_subsystem/runner_fw_1.c` image1 代码区 + `rdd_init.c:501-572`）。故 t13 第 3 个 PD 卡在 `0xD94` 后的某个依赖条件（不是 UPDATE FIFO 入口；UPDATE 已被 t14 读空）。

### 4.3 为什么不能把 0xD94 解读为“读 UPDATE FIFO”

- 在 BCM6858 image1 中，`0x16c0` 是 t14 的 COPY_UPDATE_FIFO，context 中 t14 的 `R11=0x16c0`；t13 的 `R11=0x13F01480` 指 credit/PDFIFO，`R14=0x13D00400` 指 PSRAM_GET_NEXT/SCRATCH。若说“t13 在 0xD94 读 update”与上下文地址不符；它更可能是在等待/检查 dispatcher credit 或 PSRAM/scratch 返回，或无 ISA 文档时只能定到“0xD94 入口后未回到 0xE68”。

## 5. 上板只读对照清单（stock 健康 vs probe 冻结）

以下均为只读；**不要**再写 0x13F0/0x13F4/0x13F8、不要改 q268 `ddr_copy_disable=1` 或 q267/q268 配置。建议在同一采样程序里一次性读（或尽量短窗口），并同时记录 DQM pushed/popped 作为流量相位。

### 5.1 QM（基址 0x82100000，可由 probe 现有 diag 读）

| 地址/偏移 | 内容 | 预期 probe | stock 健康对照（见 §1 引用） |
|---|---|---|---|
| 0x82100380..38c | group8 RNR/QCFG/PDFIFO/UPD | `00010e01/010c010b/00001480/000016c0` | 同（`oracle2-baseline.txt:81`） |
| 0x82100c00+4*(q-256) | q256/267/268 ctx | `e0d/e1d/f1d` | 同（`oracle2-baseline.txt:86-90`） |
| 0x82106400 (q256), 0x82106404 (257), 0x82106408 (258), 0x8210642c (267), 0x82106430 (268) | QM PDFIFO_PTR WR[3:0]/RD[11:8] | q268 冻结 `0x901`/`0x109`；q256 `0x808`；q267 0 | stock 稳定流量：q268 在空/半满间随读写变化（常见 WR/RD 相等或 `0x101`；p112 曾见 `0x101` 空），**不得长期停在 pending=2** |
| 0x8210650c / 0x82106520 | UPDATE_FIFO_PTR group3/group8 | group8 `0xa05` (5/5) | stock 随 pushed 增长而 WR/RD 同步推进；空闲相等 |
| QM global enable/ISR | 0x82100000=0x307；0x82100400 bit10 | 0x307；bit10 锁存（stale 旧 PD） | stock 也可能 0x400；不能拿 bit10 作当前错误 |

- DQM（由 `xrdp_m3_diag_dqm` 的 AG getter 读，不手算偏移）：global `tokens/pushed/popped/queued`、q268 `total_valid/dqm_valid/drop/not_empty/pop_ready`、`cfga/cfgb`。p136 冻结对照值：`tokens=291, pushed=174(+1), popped=7, queued=167`；`q268 total=169, dqm_valid=167, drop=0, ne=1, pr=1`；`cfga=0x00606480`（size96, start0x6480）、`cfgb=0x80000000`。stock 健康时应看到 pushed/popped 同步增长、queued 不长期堆积（oracle2 累积到大数后仍 close）。
- q257/q258 `total_valid=0`：p136/p133 均证明只有 q256（2 次）和 q268 在走该账本；若 stock 下 q257/258 也 0 则行为一致。

### 5.2 RNR1/表与 dispatcher（只读已映射/AG 路径）

- RNR_MEM core1 基址 0x82220000：`0x1480..0x14bf`（4×16B PDFIFO，slots 2/3 = `0x822214a0/14b0`）；`0x16c0..0x16df`（8×4B UPDATE FIFO）；`0x13f0..0x13fb`（3×4B dispatcher credit 表）；`0x1678`（COPY_LOCAL_SCRATCH，8B）；`0x15f0`（CPU_RX_LOCAL_SCRATCH，16B）。
- 判读：stock 正常时 copy PD 被消费后首字 valid 清零（p112-stock `copy_pd` word0=0，后三字动态，`p112-stock-scan-pre/post`）；UPDATE FIFO 条目在 t14 消费后清零；`0x16c0` 长时间为 0 不是“坏了”，关键是 QM UPDATE WR 是否有推进以及 PDFIFO valid 是否被清。p136 probe 冻结：slots 2/3 `valid=1` 保持不变，`0x16c0` 已清。
- RNR1 `PC_STS`（0x8228105c）与 `PROF_STS`（0x822810b0）：仅在 `curr_thread==13` 时 PC 才能归因 t13；idle 时 `PC_STS` 可能是噪声/上次值，勿把 `0x1c1c`、`0x389` 直接当 t13 地址。t13/t14 的真上下文（core1 0x82238680/0x82238700）**必须在 enable 前读**；enable 后返回固定 pattern，不是配置/故障证据（`rnr-context.md`）。
- Dispatcher VIQ28：用现有 `xrdp_m3_diag_dispatcher_viq`（DSPTCHR 基址 0x82d20000，日志按 `lim[0x370]/size[0x2f0]/crdt[0x470]/qdest[0x4c0]` 的既有 diag 偏移打印）读 AG credit（p136=20，guaranteed=16、common=689）与 `crdt=0xd27e0001`（bb=1、target=0xd27e）、`qdest=0x30ec0000`（dest=1）。stock 在流量下 credit 动态（p112 746→808；p136 的 probe 一直 20），这是运行时相位差，不是静态配置差。

### 5.3 一次完整 stock/probe 对照快照（同一硬件、同一流量窗口）

1. 记录 DQM `pushed/popped/queued/tokens` 两次（间隔 ≥2s）确定流量相位。
2. 同时读 q268 `total_valid/dqm_valid`、q268 `PDFIFO_PTR`、`UPDATE_FIFO_PTR[8]`、q268 4×16B `copy_pd` raw、q268 `cfga/cfgb`。
3. 读 core1 RNR_MEM `0x14a0/0x14b0`、`0x16c0..df`、`0x13f0..fb`、`0x1678`；VIQ28 AG credit/lim/crdt/qdest；RNR1 wake/PC_STS/PROF_STS（仅辅助，不作 pending 位图；`CFG_CPU_WAKEUP` 是配置字段）。
4. 判定标准：stock 在持续流量下 q268 `pending∈{0,1,2}` 动态变化且 `copy_pd` valid 被周期性清/换；probe 冻结表现为 `pending=2` 连续多窗口 + `copy_pd[2]/3` valid=1 不变 + `UPDATE WR==RD` 继续随新写入推进（说明 t14 不是瓶颈）。

## 6. 结论、未证事项与不建议动作

- **已确定**：p136 冻结瞬间 q268 5 次 QM→PDFIFO、5 次 UPDATE 全被 t14 取走；t13 记录 3 次 D94、仅 2 次 E68，PDFIFO 满 2 项（serial 37/36），DQM 继续 push 而 pop 停止。配置/上下文/copy_pd 编码/q268 ddr_copy 均与 stock 逐项吻合。
- **未证**：固件无 ISA 文档，`0xD94` 后具体阻塞事件、`0x13D0` PSRAM_GET_NEXT 返回和 `0x13F0` credit 交互不能仅凭 C 源码证明；需要固件 trace 或上板只读快照交叉（本报告 §5）。
- **不要做**：不要为了“让 PDFIFO 不满”把 q268 的 `ddr_copy_disable` 改 0 或把 2-entry 组大小改为 4/8；不要往 `0x13f0/0x13f4` 或 `0x1480` 手写固定值（既会导致反压/数据丢失，也会把真实冻结状态掩盖）；不要用 `(wr-rd)&0xf` 当精确槽数。
- **建议**：继续沿用“只读 QM/RNR_MEM/VIQ28 同步采样 + 短窗口 trace（task13, wakeup_log=0 以去噪）”验证第 3 个 D94 卡住的资源条件；若要修，应定位 t13 等待的 credit/PSRAM GET_NEXT 返回（查看 RNR1 SBPM `+0x7c/+0x98` 与 PSRAM 运行计数，注意 PSRAM 0x8268000C 在 CPU 侧为数据窗口别名，AG 可写 0xc801 不代表可读到实际控制器状态——详见 `clkgate-ag-addresses.md`）。
