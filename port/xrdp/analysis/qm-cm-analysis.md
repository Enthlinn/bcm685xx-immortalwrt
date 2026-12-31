# QM Copy Machine / q268(CPU_RX_COPY_NORMAL) 停摆离线分析

日期：2026-12-24（离线；只读源码/已有日志，未改 probe）  
范围：BGW320 6.18.69 k618p100/p102 在线日志（含 p104、p105-stock）与 `port/xrdp/gen-src`、`port/rdpa-core` 源码  
结论状态：**CM 本身空闲、不是 CM 内部卡死；停摆是 QM→PDFIFO 回压 + t13/t14 未运行导致 q268 满队列丢弃。** 关键谜团已缩小为“谁触发/调度 t13”的固件/闭环条件，而非 host 初始化漏配。

## 0. 结论先行

1. **QM Copy Machine(CM) 已把所有能做的都做了，当前处于空闲/回压态。**  
   - CM 内部四个 FIFO 状态寄存器 `0x1607c/0x16080/0x16084/0x16088` 在 p104 基线与风暴后**全是 `0x00010000`**（used_words=0，EMPTY=1，FULL=0），CM 内无在飞 PD；`QM_CM_STAT(0x160b8)=0x80000000`（`port/owrt-test/logs/p104-A-before-raw.txt:8-13`，`port/xrdp/gen-src/rdp_subsystem/XRDP_AG.h:15256-15296`）。  
   - 因停摆的是 **q268 的 2-entry PD FIFO**：group8 `pdfifo=0x1480`、`pd_fifo_size=0`（2 entries/queue；q267 占 0x1480/0x1490，q268 占 0x14a0/0x14b0，深度 2），当前 copy_pd[2]/[3] 都 `valid=1`，FIFO 已满。CM 在 PDFIFO 无空槽时不再从 DQM pop。  
   - 之后新到 q268 的 ARP 在 QM 入口/队列满路径被计 drop，DQM pushed/popped 与 CM 寄存器全部冻结（`p104-A-before-raw.txt:71-84`；`p104-storm-summary.txt:9-11`）。
2. **数值自洽：DQM popped=7 表示 q268 一共只出了 7 个 PD；其中 5 个已完成释放，最后 2 个（serial 36/37）卡在 PDFIFO。**  
   - 守恒关系（p100pre/p102/p104 全部成立）：`dqm_valid = pushed - popped`（p104：934-7=927），`total_valid = dqm_valid + 2`（929=927+2）。  
   - 多出的 2 就是 PDFIFO 里 2 个 `valid=1` 的 copy_pd[2]/[3]；Update FIFO[8] 的 WR=RD=5 与“已有 5 个 PD 完成”吻合。  
   - 所以问题不是“第6个 PD 特殊”，而是**第 6/7 个（serial36/37，len60）把 2 槽填满后，t13 再没有运行去消费**；FIFO 持续满导致后续 pop 全停。
3. **t13 曾经运行过并消费了 5 个 PD，随后停止；t13/t14 当前完全不执行。**  
   - 直接证据：p104 stage4 单任务 trace 对 t13/t14 均 `total_cnt=0`、buffer all-FF；all-task trace 只有 task3 的 idle loop（127×task3 + 1×task7），pcsample 的 t13/t14 窗口精确入口 PC 命中=0（`p104-summary.txt:17-21`；`p104-trace-all.txt`；`p100pre-summary.txt:9-17`）。  
   - 间接证据：`total_valid-dqm_valid=2` 与 Update FIFO[8] 5/5；stock 上同一组寄存器/密码保持活动：VIQ28 累计 credit 772→896(+124)，PDFIFO q268 0x808→0，copy_pd 内容持续更新（`p105-stock-pre.txt:17,23,26`；`p105-stock-post.txt:17,23,26`）。
4. **host 源码/上下文/gen-src 与 vendor 无 CPU_RX_COPY 初始化缺口。**  
   - `port/xrdp/gen-src/rdd/rdd_init.c` 与 `port/rdpa-core/rdd/rdd_init.c` `diff` 为空；`port/xrdp/gen-src/rdp_subsystem/data_path_init.c` 相对 vendor 只有 M2 稳定化/打印改动（usleep_range、FPM/SBPM bounded poll、`rdp_block_enable` 返回值、额外 bgw-rnr 初始化），无 QM/group8/q267/268/VIQ28/t13/t14 配置差异；`rdp_drv_rnr.c` 相同。  
   - t13/t14 的 R16/R14/R12/R11 全部由 `rdd_init.c:439-588` 原厂代码写入；t13 `R12=0` 也是 vendor 原件，不是 probe 漏设。PDFIFO/CREDIT/UPDATE/PSRAM scratch 地址均由 host 表决定、运行期由闭源 runner 固件维护，**不要再去猜写 0x1480/0x16c0/0x13f0/0x13d0/0x1678/0x13d0 的 host 初值**（`stock-host-extra.md`、`cfe-ref.md` 已反查无 host writer）。
5. **当前唯一有区分度的闭环差异是 VIQ28/RNR 调度触发器。**  
   - stock VIQ28 credit 增长而 probe 恒 20，说明 probe 的 CPU_RX_COPY/VIQ28 反馈/credit 路径冻结；RNR1 `gctl=0x01ffe701`、`wake=3`、context 表在 stock/probe 相同，差异在运行期“是否把 t13/t14 排程起来”，需板测触发/状态寄存器进一步定位。

## 1. QM Copy Machine(CM) 机制与停摆条件

### 1.1 源码可见的 CM 寄存器/语义（无 host 状态机）

- 仓库中**没有 CM 状态机的 C 实现**；`xrdp_drv_qm_ag.c` 只有寄存器 getter/CLI（字段由 `ru_field_rec` 自动生成，描述很薄）。CM 是硬件/runner 微码，host 只能配置 QM/group/DQM 并读状态。
- 关键寄存器（`port/xrdp/gen-src/rdp_subsystem/XRDP_AG.h:15101-15326`；getter `xrdp_drv_qm_ag.c:3444-3523`、`:3721-3735`、`:4845-4960`）：
  | 偏移 | 寄存器 | 观察/语义 |
  |---|---|---|
  | `0x1607c` | `QM_PRE_CM_FIFO_STATUS` | CM 前级 FIFO：USED[15:0]、EMPTY bit16、FULL bit17 |
  | `0x16080` | `CM_RD_PD_FIFO_STATUS` | Copy Machine 读 PD FIFO 状态 |
  | `0x16084` | `CM_WR_PD_FIFO_STATUS` | Copy Machine 写 PD FIFO 状态（SW_RST bit7/8 分别 reset RD/WR PD FIFO，bit6 reset pre-CM FIFO） |
  | `0x16088` | `CM_COMMON_INPUT_FIFO_STATUS` | CM 公共输入 FIFO 状态 |
  | `0x160b8` | `QM_CM_STAT` | “Holds the CM Status”，32-bit STAT（无字段分解；probe/stock 观测 `0x80000000`） |
  | `0x160d0` | `QM_ILLEGAL_PD_CAPTURE` | 3×32b；检测到非法 PD 时捕获（描述 `XRDP_QM_AG.c:16378-16406`） |
  | `0x160f0` | `QM_CM_PROCESSED_PD_CAPTURE` | 3×32b；“Last copy machine processed PD capture”（`XRDP_QM_AG.c:16440-16467`） |
  | `0x160e0` | `QM_INGRESS_PROCESSED_PD_CAPTURE` | 3×32b；最后 ingress 处理 PD |
  | `0x160cc` | `QM_ABS_REQUEUE_VALID_COUNTER` | [14:0] PDs currently in Absolute address drop queue（p104=0） |
  | `0x1605c` | `QM_ABS_REQUEUE_CNT` | absolute requeue 计数（p104=0） |
  | `0x16058` | `QM_QM_PD_CONGESTION_DROP_CNT` | QM PD congestion drop |
  | `0x16100` | `QM_FPM_POOL_DROP_CNT` | FPM pool priority threshold drop（3 words；p104 全 0） |
  | `QM_GLOBAL_CFG`（probe 经 `0x82100500` 读/写；p79 log 有读数 `0x0f200f01→0x0f20c801`） | `QM_SW_RST_CTRL` 字段 | bit6 PRE_CM_FIFO_SW_RST、bit7 CM_RD_PD_FIFO_SW_RST、bit8 CM_WR_PD_FIFO_SW_RST；`qm_reset_ctrl` 另有 FPM prefetch/BB/TM 等 reset 位（`xrdp_drv_qm_ag.h:397-431`；`XRDP_QM_AG.c:283-330`）。host 侧只有 CLI/reset，不在 probe 数据面调用；p79 只改写 0x500 且未解冻 q268，不代表已验证 CM FIFO reset（`p79-cgfix-irq.txt:29`） |
  | `0x6000+4*q` | `QM_PDFIFO_PTR` | 4-bit WR_PTR[3:0]、RD_PTR[11:8]，每队列 1 word，RAM_CNT=0x11f（287 queues），q268@0x6430、q256@0x6400 |
  | `0x6500+4*g` | `QM_UPDATE_FIFO_PTR` | 16 groups，WR_PTR[8:0]、RD_PTR[15:9]（7 bit）；group8@0x6520 |

### 1.2 从 DQM 到 runner 的数据流（源码+日志可证部分）

1. 入队：BBH RX/trap→QM queue。q268 属 runner group8（start_queue=267、end_queue=268，`qcfg=0x010c010b`，`power` 读取）；group8 `rnr=0x00010e01` 解出 enable=1、bb_id=1、rnr_task=14；`pdfifo=0x1480`（base=0x290×8=0x1480，size=0→2 entries/queue）；`upd=0x16c0`（Update FIFO base=0x2d8×8=0x16c0，size=0→8 entries）。字段定义/说明见 `xrdp_drv_qm_ag.h:130-180`（`pd_fifo_size 0-2/1-4/2-8 entries`、`upd_fifo_size 0-8…`）、`data_path_init.c:2243-2264`。
2. CM：从 DQM 弹出 PD 并写入 group8 的 **PDFIFO 表**（q267/q268 各 2 个 16B 槽）；完成后相应 `QM_PDFIFO_PTR` 前移、`QM total_valid` 扣减/入队转移、以及 Update FIFO 更新；当 group8 的 Update FIFO 被写时按 `rnr_task=14` 唤醒 runner t14。源码没有 CM 微码，但寄存器描述明确规则：
   - `QM_QM_ABS_REQUEUE_VALID_COUNTER` 统计绝对地址 drop 队列；
   - `ISR` bit10 `QM_TARGET_MEM_ABS_CONTRADICTION`：PD 同时置 `target_mem=1`（PSRAM）和绝对地址 `abs=1` 时告警（`XRDP_AG.h:839-858`，`XRDP_QM_AG.c:3284`）；
   - `ISR` bit11 `QM_TARGET_MEM_FORCE_COPY_CONTRADICTION`：`target_mem=0` 且 force_copy=1；
   - `QM_FORCE_COPY_ON_NON_DELAYED`：带 force_copy 的 PD 到 non-delayed 队列（该队列 bypass CM）；
   - `QM_FPM_POOL_SIZE_NONEXISTENT`：标记 copy 但无足够 FPM pool buffer；
   - `QM_NORMAL_QUEUE_PD_NO_CREDIT` / `QM_NON_DELAYED_QUEUE_PD_NO_CREDIT`、`DQM_POP_ON_EMPTY`、`PUSH_ON_FULL` 等。
3. t13：CPU_RX_COPY 线程，context（`rdd_init.c:569-574`）绑定 `R11 = COPY_PD_FIFO_TABLE(0x1480) | (COPY_DISPATCHER_CREDIT_TABLE(0x13f0)<<16)`、`R14 = CPU_RX_SCRATCHPAD(0x400) | (PSRAM_GET_NEXT_SCRATCHPAD(0x13d0)<<16)`、`R16 = ADDRESS_OF(image_1,cpu_rx_copy_wakeup_request)<<16 (0xD94<<16)`、`R12=0`。它从 PDFIFO 取 PD（`0x14a0/0x14b0`），消费后更新 PDFIFO/释放 total_valid/产生 Update FIFO 项，并经 VIQ28（`DISP_REOR_VIQ_CPU_RX_COPY`，target=0xd27e，thread13）反馈 credit。
4. t14：CPU_RX_COPY_UPDATE_FIFO，context `R16=0xD5C<<16`、`R12=(13<<4)+9=0xD9`（producer t13 的 update/通知值）、`R11=0x16c0`（COPY_UPDATE_FIFO 8 entries）。它消费 t13 产生的 update 项。

### 1.3 哪些条件会让 CM 停止弹 q268（按当前证据排序）

1. **PDFIFO full（已证）**：q268 PDFIFO 只有 2 槽，`copy_pd[2]/[3]` 都 valid=1；CM 写完第 2 项后无空槽，不能继续从 DQM pop。于是 DQM popped 停、q268 total/dqm_valid 停涨、新帧在 QM 端 drop（p104 风暴 `drop +53`、pushed/popped 不动；`p104-storm-summary.txt:9-11`）。
2. **下游 t13/t14 不运行（已证）**：没有消费者释放 PDFIFO，因此 full 是稳定状态而不是瞬态；t13/t14 trace/pcsample 零执行（p104-summary:17-21）。
3. **CM 内部阻塞/排空条件（当前排除）**：CM 4 个 FIFO status 全 `0x00010000`（EMPTY），非法/processed capture 均不是当前 copy_pd[2/3]；ISR `0x400` 是旧的 stale PD 触发的 sticky 位（见 §2.4），不是当前 CM stall。FPM pool/drop 计数=0。
4. **边界/credit 条件**：VIQ28 累计 credit 冻结 20（stock 772→896）表示 dispatcher/RNR credit 返回链停；host 配的 `common_max_limit=689`、`guaranteed=16` 正确（p104-A-before-raw:61）。`ddr_copy_dis=1` 是 stock/CFE 同值（`rxcopy-analysis.md`），不是 bug。

## 2. probe 数值自洽性、PD 6/7、stock 解码

### 2.1 守恒模型与 p104/p100pre 数值

- DQM q268 block / global：`pushed` 累计入队，`popped` 累计出 DQM 到 CM，`dqm_valid` 当前仍在 DQM 的 PD 数；`total_valid` = DQM + 已弹出但尚未完成的 PDFIFO PD 数。
- p104 baseline：`total=929/333599`，`dqm_valid=927/333479`，`drop=816/384101`，`DQM pushed=934, popped=7, tokens=297`，`BBH_RX[1] INPKT=8`，`VIQ1 credit=1764`；storm 后：`INPKT=53`、`VIQ1 credit=1817`(+53)、`drop=869/394551`(+53)、`q268 total/dqm_valid/DQM pushed/popped/tokens/copy_pd/VIQ28 credit/IRQ36/ring0 全部不动`（`p104-A-before-raw.txt:71-88`，`p104-storm-summary.txt:9-11`）。
- 验算：`934-7=927`=dqm_valid；`927+2=929`=total_valid；`7-2=5`=已完成 PD 数；Update FIFO[8] WR=RD=5 与 5 个完成 PD 一一对应（`p104-A-before-raw.txt` 与 `p104-storm-summary.txt:9-10`）。
- p100pre before/mid/after 同样：`dqm_valid=633/717/748`，`total=635/719/750`，恒差 2；`pushed=640/724/755`，`popped=7`，差分别 633/717/748；`copy_pd[2/3]` 始终有效（`p100pre-summary.txt:19-32`）。p91 也有 `valid 336, dqm_valid 334` 差 2（`p91-summary.txt`）。
- 注意旧摘要 p100pre/p102b 写 `drop=0/0`，而 p104 同一 QM q268 读到 `drop=816/384101→+53`；p104 是较新 stockprobe 直接读 `QM_QM_DROP_CNT` 偏移（`p104-A-before-raw:81`），且 +53 精确等于 VIQ1/BBH 增量，故以 p104 的 drop 为准；p100pre/p102b 的 0 可能是旧读法/错误偏移，不应作为“未 drop”证据。
- 注：p104 同时观测 `q268 full flag(0x60)=0`、`notempty=1`、`popready=1`（`p104-A-before-raw:82`），但 `total_valid` 固定在 929、后续 ARP 只令 `drop` 增 53 且 DQM pushed 不增；说明“入队丢弃”由 q268 的队列/策略门限（如 qsize/occupancy 或 copy 路径决策）触发，并非 `QM full` 这一个状态位。该门限细节可用 q268 ctx/DQM qsize 进一步读回校准，但不影响“CM 因 PDFIFO 满停止 pop、新帧在 QM 侧丢弃”的因果链。

### 2.2 PDFIFO_PTR q268 raw `0x901` 与 UPDATE_FIFO[8] `0xa05`

- 字段：PDFIFO_PTR WR_PTR[3:0]、RD_PTR[11:8]（4-bit）；UPDATE_FIFO_PTR WR_PTR[8:0]、RD_PTR[15:9]（7-bit）。q268 raw `0x901` → WR=1、RD=9（mod16 diff=8）；q256 raw `0x808` → WR=RD=8；q267=0。UPDATE_FIFO[8] raw `0xa05` → WR=5、RD=5（无 pending update）；UPDATE[3]=`0x402` → 2/2。
- 编码判读：PDFIFO 一项是 16B=4 words；**若 WR/RD 是 word-offset 指针**，则 q268 pending = `(1-9)&0xf = 8` words = **8/4 = 2 entries**，正好等于 copy_pd[2]/[3] 两个 valid 项，也等于 q268 的 2-entry 深度 → **已满回压**。q256 diff=0 → 空；stock p105 的 q268 `0x808→0` 变化 8 words=2 entries，与 ARP 2 个 reply 量级一致。
- 但**绝对低 2 位为 1（1/9 不是 4 对齐）**，且 stock 空闲时为 0x808 而非 0，说明至少初始偏移或字段编码还可能含 base/相位；**不能仅凭 raw 推出绝对事件数**。结论仍稳：diff=8 且 FIFO 两项均 valid，指示 full/pending 2；建议板测用逻辑分析/controlled 1/2/3 帧校准（见 §5）。
- Update FIFO 的 9/7-bit 指针在 p105 stock 上出现 0x20502（WR=258,RD=2）等大数，说明它是自由累计指针（不同位宽 wrap），而 probe [8]=5/5 是“只有 5 次完成、已被 t14 清空”。

### 2.3 第 6/7 个 PD 及 stock p98 copy_pd 解码

描述符按 `RDD_PROCESSING_TX_DESCRIPTOR_DTS`（`rdd_data_structures_auto.h:276-386`；`FIELD_MGET` 对 16/32 位做 byte-swap，`access_macros.h:311-313,570-578`）解码：

| 项 | probe copy_pd[2] | probe copy_pd[3] | stock p98 [2] | stock p98 [3] |
|---|---|---|---|---|
| raw W0..W3 | 00861085 3c404009 16000844 16004840 | 00861085 3c400009 15000844 15004840 | 00000000 d48040e7 81001444 0e004840 | 00000000 d48080e6 09000844 05004840 |
| valid | 1 | 1 | 0 | 0 |
| first/second_level_q | 268 / 272 | 268 / 272 | 0 / 0 | 0 / 0 |
| serial_num | 37 | 36 | 925 | 922 |
| bn_num / packet_length | 1 / 60 | 1 / 60 | 2 / 212 | 2 / 212 |
| ingress_port / lan_vport / lan | 2 / 2 / 1 | 2 / 2 / 1 | 5 / 5 / 1 | 2 / 2 / 1 |
| union3(=bn1/first/abs3) | 22 | 21 | 129 | 9 |
| target_mem_1 / target_mem_0 / abs | 1 / 1 / 0 | 1 / 1 / 0 | 1 / 1 / 0 | 1 / 1 / 0 |
| bn0 | 22 | 21 | 14 | 5 |
| payload_offset | 18 | 18 | 18 | 18 |

- probe [2]/[3] 是合法、正常的 q268→q272 copy PD：`len=60`、`serial 37/36`、`bn_num=1`、`target_mem_1=1`（PSRAM）且 `abs=0`，**不触发 target_mem_abs 矛盾**；`force_copy=0`、`drop=0`。它们是该队列 burst 最后的连续两块，恰好填满 2-entry PDFIFO；本质没有“坏包”，只是无人消费。
- stock p98 的 `word0=0` 清掉了 valid/first_level_q/second_level_q/color 等（所以 `valid=0, q=0, color=0`），但 W1..3 仍保留上一次完成的 stale 字段（serial925/922、len212、bn2、ports5/2）。p105 stock 的同一位置又变成 `00000000 8e80004d 1b000844 19004840` / `... 8e80c04d 1d000844 1f004840`（pre）以及 `a2030295 81000844 1f004840` 等（post），说明 stock PDFIFO 槽在持续复用、CM 处理完后 word0 清 valid；probe 的 slot 从早期起一直 valid=1 冻结。
- probe `image1_pd_fifo`（0x1740，ring16/feed 用的另一表）两条 `valid=0` stale：`[0]=00000000 78804000 00000844 4026ab64`（serial1,len120,bn2,abs=1,tm1=1），`[1]=00000000 91808007 00000844 001dab64`（serial30,len145,bn2,abs=1,tm1=1）。它们不是当前 q268 的 copy_pd，而是 stale SRAM/历史 PD。

### 2.4 ISR/非法捕获的含义

- QM ISR `0x400` 只对应 bit10 `QM_TARGET_MEM_ABS_CONTRADICTION`（PD `target_mem_1=1` 且 `abs=1`）；IER=0，故只记录不产生中断。
- `QM_ILLEGAL_PD_CAPTURE(0x160d0)` 寄存器读得 `[0x64ab1d00,0x44080000,0x07808091]`；按捕获寄存器存放的是描述符 W3/W2/W1 的 byte-swapped 大端值，反向解码得到 `abs=1,target_mem_1=1,serial=30,packet_length=145,bn_num=2,ingress_port=2,bn0=204032,payload_offset=298`，**与 stale `image1_pd_fifo[1]`（serial30,len145,abs1,tm1）逐字段完全一致**（raw：`p104-A-before-raw.txt:16-19,75`；decode 见本报告验证）。因此 ISR bit10 是这条 stale PD 留下的 sticky 记录，不是当前 copy_pd[2/3]（它们 abs=0）。
- `QM_CM_PROCESSED_PD_CAPTURE(0x160f0)` 原始 `[0x604b1d00,0x04ab1d00,0x00008091]`（p104 基线/风暴不变；p105 stock pre `[0x604a4200,0x06f64200,0x0000808e]`、post `[0x6048b100,0x06f8b100,0x000203a2]`）；同样不是当前两个 pending 描述符，不能当作当前被处理 PD 的 live 证据。
- 综上：`0x901` + 2 valid copy_pd 已足以判定“PDFIFO 满”；ISR/captures 只提供 stale 诊断背景，不改变停摆结论。

## 3. t13/t14 上下文、gen-src 与 vendor 差异、硬件条件推测

### 3.1 上下文与写点（与 vendor 相同）

| 线程 | 上下文写入（`port/xrdp/gen-src/rdd/rdd_init.c`） | 值（probe/stock 同） |
|---|---|---|
| t13 CPU_RX_COPY | `:569-574` | `R16 = ADDRESS_OF(image_1,cpu_rx_copy_wakeup_request)<<16 = 0xD94<<16`（这是 image_1 代码入口偏移标签，不是可读 RAM 字）；`R14 = CPU_RX_SCRATCHPAD(0x400) | (PSRAM_GET_NEXT_SCRATCHPAD(0x13d0)<<16)`；`R12=0`；`R11 = COPY_PD_FIFO_TABLE(0x1480) | (COPY_DISPATCHER_CREDIT_TABLE(0x13f0)<<16)` |
| t14 CPU_RX_COPY_UPDATE_FIFO | `:576-579` | `R16=0xD5C<<16`；`R12=(13<<4)+9=0xD9`；`R11=0x16c0` |

- 这些 `ADDRESS_OF(image_*, wakeup_request)` 在 `rdd_runner_1_labels.h:32-35` 是 **runner 固件入口/标签偏移**，不是 host 数据字段；probe 的 `diag87 wake_req[0xD94/0xD5C]` 读的是 core1 RAM 地址（trace buffer/垃圾值 ffffffff/22c6xxxx），**不能解释为 t13/t14 唤醒状态**（`t13-analysis.md`、`wake-analysis.md`、`stock-host-extra.md` 已多次纠正）。
- `R12=0` 不是漏配：vendor `rdd_init.c` 本来就这么写；t13 通过 R11 中的 `0x1480/0x13f0` 与 R14 的 scratchpad 工作，不靠 R12。
- `IMAGE_1_CPU_RX_COPY_LOCAL_SCRATCH_ADDRESS=0x1678`（8B，`rdd_data_structures_auto.h:3707-3718`）没有被 host 初始化写入；stock/probe 运行期值不同（stock `c0136712/00010000` 类、probe `001d5a04/00010000`），属于闭源 runner 运行期 scratch，不能硬编码。
- `VIQ28` 配置在 `data_path_init.c:1548-1551`：target=`(0x13f0>>3)|(thread13<<12) = 0xd27e`，guaranteed=16，common_max=0x2b1=689；实测 probe/stock（除累计 credit 外）相同（`p104-A-before-raw:61`，`p105-stock-pre:26`）。

### 3.2 gen-src vs vendor 差异

- `port/xrdp/gen-src/rdd/rdd_init.c` vs `port/rdpa-core/rdd/rdd_init.c`：`diff` 空（包括 `image_1_context_set` 439-588、`rdd_local_registers_init`、queue enable 1016-1018）。
- `port/xrdp/gen-src/rdp_subsystem/data_path_init.c` vs vendor：仅 M2 修复/打印（bounded `SBPM ready`/FPM poll、`usleep_range`、`rdp_block_enable` 返回值检查、额外 bgw-rnr 初始化打印），无 QM/DQM/group/VIQ28/t13/t14 功能差异。
- `port/xrdp/gen-src/rdp_subsystem/rdp_drv_rnr.c` vs vendor：`diff` 空。
- 结论：**不存在“probe 少配了 t13/t14 某个寄存器/表”的 host 代码缺口**；`host-init-diff.md`/`stock-host-extra.md` 的“无 q268/QM/RNR 专用额外写入”检查在此再次成立。

### 3.3 硬件条件推测：t13 卡在第几个 PD？

- 已发生：q268 共 pop 7 个 PD；其中 5 个被消费完成（update FIFO 5/5，total_valid 释放 5 个）；**第 6/7 个（serial 36/37，len60）留在 PDFIFO，之后 t13 不再运行**。所以可以说 t13 停在“消费完 5 个之后、准备消费第 6 个”的边界；由于两个 pending 填满 PDFIFO，后续 pop 全部停止。
- 为什么 t13 在 5 个之后停？当前最可疑不是 PD 内容，而是 **t13 的调度/唤醒闭环**：
  1. q268 的 QM group8 只把 `rnr_task=14` 作为 Update FIFO 写唤醒目标；t13 不是由 group8 的 rnr_task 直接唤醒，而是 CPU_RX_COPY dispatcher/VIQ28（thread13）与 QM/CM 的 PDFIFO 可用通知链。VIQ28 累计 credit 恒 20（probe）而 stock 随运行增长（p105 772→896），指向 **VIQ28/RNR 的 credit/notification 或 dispatcher 调度停滞**。
  2. stock/probe 的 RNR1 `gctl=0x01ffe701`、`wake=3`、`ictl/imsk/gcfg=0` 相同；`wake=3` 是 `CFG_CPU_WAKEUP.THREAD_NUM=3` 这个 4-bit 线程号字段，不是“task13/14 使能位”。所以不能用 `wake=3` 断言 t13 被调度。
  3. 其他可能：RNR task scheduling group/mask 或 dispatcher qdest/VIQ28 的 task-to-group 映射在运行期某状态不满足；或 t13 依赖的 host 数据环/feed/recycle 返回路径缺失导致其在第 6 个 PD 前停。p92 poke `CPU_WAKEUP=14/13`、p96 poke copy_pd word0、p87 poke 0x13f0/13f4/13f8 均无效，说明不是简单写一个寄存器能强迫 t13 消费；p96 清 word0 也不解冻，符合“t13 没有被排程，而非 t13 读到了坏 PD”。

## 4. p105 stock 新证据与 lead 三问

（`p105-stock-pre.txt:7-28`，`p105-stock-post.txt:7-28`）

1. **stock 的 CPU RX trap 到底走哪个 QM 队列？**
   - 源码：`rdpa_cpu_ex.c:143-260` 的 `rdd_rxq_map` 只把 **ring id**（FEED_RING_ID/FEED_RCYCLE/TX_RCYCLE 等）映射到 CPU object，`rdpa_cpu_ex.c:245-261`；`bcm_enet`/`rdpa_cpu` 不直接写 QM queue 编号（全仓 host 对 `QM_QUEUE_CPU_RX=256`/`CPU_RX_COPY_NORMAL=268` 的引用只在 data_path_init/rdd_init、调试、枚举中，无 per-packet queue 选择常量）。选择发生在闭源 runner 固件按 flow/trap/ingress_class 结果路由。
   - 设计上：CPU_RX_COPY(268/267) 是 flow action=host/copy 路径；普通 L2/vport miss CPU trap 应走 normal CPU RX q256（stock 默认 320 条 flow context 全 drop，ARP 属 L2/vport lookup miss ACTION_TRAP；见 `t13-analysis.md:248-263`；`data_path_init.c:2081-2098,2241-2264`）。
   - p105 实测：stock pre/post DQM q256/q268 block tokens **都前进**（q256 `80a28800/80a38800→80a38800/80a50800`；q268 `80a20800/80a30800→80a30800/80a48800`），PDFIFO q256/q268 都由 `0x808` 变为 `0x0`，copy_pd[2/3] 内容从 `8e80004d...` 变为 `a2030295...`；说明 stock 的 q268（以及 q256）都在被正常消费，不能仅凭 p105 快照把 ARP 唯一归因给 q256 或 q268。要定论需在 stock 上对单个注入 ARP 做原子前后 delta（§5 P1）。
   - `p91 tcam_trap=2` 的负结果也要记住：规则 add/lookup/readback 都成功，但 ARP 仍走 `reason=16(unknown_sa)`、ring0 无新包，说明“加一条 ingress_class TCAM 规则”不是必然改走 q256；p90 `def_flow=0` 仍进 q268。
2. **为什么 stock VIQ28 credit 增长而 probe 冻结？**
   - `XRDP_DSPTCHR_AG.c:1018-1029`：VIQ `CREDIT_CNT` = “accumulated credits. this is sent to the BBH/RNR… RNR uses it to calculate the amount of available credits”。`rdp_drv_dis_reor.c:55` 初始化把各 VIQ credit 清 0，之后随每次 credit 授予/返还累计。
   - stock p105：VIQ28 `0x304042b1`(credit 772)→`0x380042b1`(credit 896)，+124；同时 q268/q256 DQM tokens、PDFIFO 指针、copy_pd 内容推进 → CPU_RX_COPY/VIQ28/RNR 反馈闭环正常，或有大量 CPU_RX_COPY 流量在跑。
   - probe：VIQ28 credit 恒 20（p100pre/p102/p104 多次前后不变），尽管 BBH_RX INPKT/VIQ1 credit 增、q268 有 929 个 PD 在排；说明 **probe 的 QM/q268→t13→VIQ28 credit 返回闭环从未继续推进**（只有初始/历史 20），与 t13/t14 零执行、PDFIFO 满、Update FIFO 5/5 停滞一致。
3. **PDFIFO_PTR wr/rd 4-bit 指针语义与 probe 0x901 是否代表满回压？**
   - 字段确定性：`WR_PTR[3:0]`、`RD_PTR[11:8]`（`XRDP_AG.h:1258-1276`），4-bit 可表示 0..15；q268=0x901（WR1,RD9），q256=0x808（WR8,RD8）。
   - 最合理编码：16B PD=4 words，指针是 **word offset（每项 +4 words，mod16）**；则 q268 `(1-9)&0xf=8` words = **2 entries**，与 2 个 valid copy_pd、group8 2-entry/queue 深度、PDFIFO full 完全吻合；q256 diff0=0 entries；stock `0x808→0` 变化 8 words=2 entries。**因此 0x901 指向“q268 PDFIFO 满回压”**。
   - 保留意见：1/9 低 2 位为 1（不是 4 对齐）、stock 空闲为 0x808，说明绝对偏移/base 或字段相位仍未知；raw 不能单独证明绝对事件数。需要一次可控校准（stock 注入 0/1/2 个已知 PD 后立即读 0x6430），但满/回压结论已由 2 个 valid copy_pd 独立坐实。

## 5. 按优先级排序的下一步验证/修复建议

### P0（最高，先做；只读诊断，不改 probe 数据面）
1. **在 q268 满/回压现场读 CM 状态并做时间序列**：`0x1607c/80/84/88`（CM FIFO 状态，目前全 0x00010000 空闲）、`0x160b8`（CM_STAT=0x80000000）、`0x160cc`（abs requeue valid=0）、`0x16058/16048/16100`（各类 drop/FPM pool=0）、`0x160d0/160e0/160f0`（capture）、`0x16058`，同时对照 stock p105 同一批寄存器。若 probe CM 一直空闲而 stock 有活动，进一步坐实问题在 t13 调度/PDFIFO 消费，不在 CM 前端。
2. **读 VIQ28 全状态**：`0x82d20370`（lim/credit）、`0x82d20470`（crdt target）、`0x82d20000+` q destination/queue head/descriptor count；`p104-A-before-raw:60-61` 已有基线（credit20、target0xd27e、limits689/16）。建议读 DIS VIQ28 的 `q_dest_head/tail/count` 及全局 reorder 配置，与 stock p105 对应值比较；若 probe VIQ28 永远空/无 credit 更新，检查 dispatcher→VIQ28 的 credit 回路和任务映射。
3. **在 stock 与 probe 上做单 ARP 原子差分**：清空/记录基线后只发 1 个 ARP，等 100ms 立即同时读 q256/q268 的 `total_valid/dqm_valid/drop`、DQM tokens、PDFIFO q256/q268、BBH_RX/VIQ1/VIQ28 credit。目的：确认 stock ARP 到底进 q256 还是 q268（p105 快照因背景流量与 28 请求无法定论）；同时验证 probe 中单个 ARP 在 q268 满时是否只增加 `drop`、不增加 pushed。
4. **读 RNR1 任务调度/唤醒相关状态**：`gctl(0x0)=0x01ffe701`、`wake(0x4)=3`、`ictl/imsk`、RNR1 当前 task trace（已有 p104 zero event）；用 `rnr_trace`/pcsample 在 t13/t14 入口做精确采样；若 stock 的 trace/pcsample 在 ARP 时能看到 t13/t14 事件，而 probe 看不到，即可确定是调度/唤醒而非上下文值。

### P1（高价值、可逆实验；最小配置/单变量）
5. **校准 PDFIFO_PTR 语义**：在 stock（可控、正常消费）上用诊断模块注入/发送 N=1、2 个已知帧并在紧邻时刻读 `0x6430` 与 `0x642c`、`0x6400`，确定指针是 4-word step 还是其它编码；顺便解释 `0x808` 空闲基值/低2位。该实验只读/单变量，不会破坏当前板。
6. **尝试重置 CM FIFO/状态（诊断性）**：`QM_SW_RST_CTRL` bit6/7/8（`pre_cm/cm_rd/cm_wr`）当前 host 不调用；可在确认无关键状态后做一次软件复位（或仅在 stock/独立重启上验证），观察是否把 2 个 pending 释放、以及复位后第一个 ARP 是否还能拉起 t13。注意这是试验，可能丢当前待处理 PD；不要在未保存日志前做。
7. **检查/试验 q268 bypass 到 q256（不改 QM 代码，仅配置实验）**：
   - 已知负结果：`def_flow=0` 后仍进 q268（p90/p102/p104）；`tcam_trap=2`（ARP+vport）规则安装成功但 ARP 仍 reason=16、未改队列（p91）。
   - 下一步单变量：先做 **tcam_trap=1（仅 ARP ethertype，不带 vport）**，观察规则命中计数和 q256/q268 delta；检查 stock 的 ingress_class/TCAM 是否有真实命中规则（`rdd_tcam_rule` dump/对照 `RDD_CPU_REASON_TO_TC`），并验证 probe 的 vport/SA/DA miss/`bridge_hash` 状态（`vport_sa_lookup/vport_da_lookup/vport_sa_miss/vport_da_miss/bridge_hash` 已有参数）。
   - 若想强制走普通 CPU RX 路径，优先尝试**改变入口 classification**（ingress_class TCAM 命中后 action=TCPU/normal CPU_RX），而不是继续改 QM group/t13 上下文；同时将 `TC_TO_CPU_RXQ`/`VPORT_TO_CPU_OBJ` 映射对照 stock 的 ring3/4 拓扑（`host-init-diff.md` 已列 P1/P2；当前 probe 全→ring0/obj0，stock ring3/4）。
   - 明确不要：直接把 stock 的动态值 `0x1678/0x13f0/0x13d0/0x1480/0x16c0` 硬编码进 probe；不要靠 `q268 disable` 宣称修好根因（`rxcopy-analysis.md` 已警告）。

### P2（若 P0/P1 证明是 host 配套缺失）
8. **补齐 host 侧 CPU_RX_COPY 依赖闭环**：`FEED_RCYCLE/TX_RCYCLE` ring17/18 + recycle/feed kthreads + feed ring16 IRQ（`t13-analysis.md`、`recycle-ring-plan.md`、`host-init-diff.md`）。当前 ring0 仅 2 个普通 trap 包，无法证明 copy 交付目标能用；若最终确认 t13 停在第 6 个 PD 与 ring/feed 返回有关，这是需要补的 host 工作。
9. **比较 stock/probe 的 RNR task group / dispatcher 任务映射运行值**：RNR task-to-group masks、DIS `_drv_dis_reor_runner_group_cfg`/VIQ qdest、`rdd_ax`/`rnr` 运行期寄存器；只做读取对照，确认是否有未初始化/被 probe 覆盖的调度位。

## 6. 限制与未解问题

- **PDFIFO_PTR 绝对编码未完全定论**：`(WR-RD)/4=2` 与两项 valid 完美吻合，但 1/9 低2位为1、stock 空闲为0x808；本报告将其标为“高置信 word-offset 解释 + 待校准”。
- **“t13 为什么恰好在第 5 个之后停”仍未定位到单一硬件位**：现有数据证明 t13/t14 零执行、VIQ28 credit 冻结、PDFIFO 满，且 host/vendor 配置一致；剩余可能是 RNR 运行期调度/credit 事件或闭环依赖，需 P0/P1 的板测寄存器与 stock delta 实验定案。
- **stock p105 的 ARP 队列归属未唯一归因**：p105 快照中 q256 和 q268 都在动（背景流量+多帧 ARP），单 ARP delta 才能区分；设计上普通 L2 miss trap 倾向 q256，而 q268 是 copy/host-flow 路径。
- **p100pre/p102b 旧 `drop=0/0` 与 p104 `drop=816/384101` 不一致**：p104 新鲜直接读并随 ARP +53，采用 p104；旧摘要的 0 值需视为工具读法问题，不作证据。
- p104 的 pcsample `t13/t14` 范围非零计数是背景/非采样误差；精确入口 PC 命中=0 且 stage4 trace all-FF；该结论与 p104-summary 一致，不采信早期误读的 `wake_req`/trace all-task。

## 7. 关键证据索引

- 板测日志：
  - `port/owrt-test/logs/p104-A-before-raw.txt`（CM/FIFO/PDFIFO/UPDATE/DQM/q268/group8/RNR/DIS raw；行 8-19、55-85）
  - `port/owrt-test/logs/p104-A-before.txt`、`p104-A-after.txt`（stockprobe 可读摘要；行 78-85）
  - `port/owrt-test/logs/p104-storm-summary.txt:9-11`（host 31 ARP，BBH_RX +53、q268 drop +53、DQM/CM 全冻结）
  - `port/owrt-test/logs/p104-trace-t13.txt`、`p104-trace-t14.txt`、`p104-trace-all.txt`、`p104-summary.txt:17-21`（trace/pcsample 判读）
  - `port/owrt-test/logs/p100pre-summary.txt:19-32`（before/mid/after 守恒：dqm_valid=total-2，popped=7，copy_pd 冻结，VIQ28=20）
  - `port/owrt-test/logs/p105-stock-pre.txt:7-28`、`p105-stock-post.txt:7-28`（stock pre/post：VIQ28 772→896，PDFIFO q256/q268 0x808→0，copy_pd 更新，DQM tokens 前进）
  - `port/owrt-test/logs/p91-summary.txt`（tcam_trap=2 负结果；reason=16）与 `p90-e0-summary.txt`（def_flow=0 仍 q268）
- 源码：
  - `port/xrdp/gen-src/rdp_subsystem/XRDP_AG.h:804-909`（ISR 位定义）、`:1258-1276`（PDFIFO_PTR 字段）、`:15101-15326`（QM/CM 寄存器偏移/RAM_CNT）
  - `port/xrdp/gen-src/rdp_subsystem/XRDP_QM_AG.c:283-330`（SW_RST 描述）、`:3284`（target_mem_abs 矛盾）、`:16378-16467`（illegal/processed capture）、`:1018-1029` 等价字段见 `XRDP_DSPTCHR_AG.c`
  - `port/xrdp/gen-src/rdp_subsystem/xrdp_drv_qm_ag.h:130-180`（group config 语义）、`xrdp_drv_qm_ag.c:3444-3523`（FIFO status getters）、`:4845-4960`（PDFIFO/UPDATE ptr getters）
  - `port/xrdp/gen-src/rdd/rdd_init.c:439-588`（image_1 context set/t13/t14）
  - `port/xrdp/gen-src/rdp_subsystem/data_path_init.c:1548-1551`（VIQ28 初始化）、`:2081-2098`（q256/268 配置）、`:2241-2264`（group3/8）
  - `port/xrdp/gen-src/rdp_subsystem/rdp_drv_dis_reor.c:47-55,153-174`（dispatcher credits/FLL init）
  - `port/rdpa-core/rdpa/rdpa_cpu_ex.c:143-260`（ring→CPU object 映射；无 QM queue 选择常数）
  - `port/xrdp/gen-src/rdd/rdd_data_structures_auto.h:276-386,3276-3289,3707-3718`（PD 描述符/credit/scratch）
  - `port/owrt-test/logs/p105-stock-pre.txt:18` 的 UPDATE[8]=0x20502 与 probe `0xa05` 对照（累计指针/活动差异）

（本报告仅离线分析；未修改 probe 源码/未改板状态。）
