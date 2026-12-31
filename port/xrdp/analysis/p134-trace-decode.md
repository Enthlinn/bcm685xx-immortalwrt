# p134 early trace 事件语义与 t13 恢复点 0xD94/0xE68 解码

日期：2026-12-26；作者：rnr-fw-analyst（task-96）；范围：只读分析，本文件是唯一写入产物。
输入：port/owrt-test/logs/p134-earlytrace-dmesg.txt、p134b-earlytrace-dmesg.txt、p134-raw-rnrtracepeek.txt、p134-trace-raw-128words.txt、p134-summary.txt；固件 port/xrdp/gen-src/rdp_subsystem/runner_fw_1.c；probe port/xrdp/xrdp_m3_probe_main.c；权威打印参考 vendor/broadcom-sdk/rdp/drivers/rdp_drv/rdp_drv_shell.c。

## 0. TL;DR（结论先行）

1. **trace 的 CS `task_pc` 是任务被硬件恢复/切入（idle→active）时的 PC，也就是上下文里保存的“恢复 PC”**，不是切出时执行完的下一条指令地址。证据：vendor `print_cs_event()` 对 ev=0/1 使用 `INCOMING_TASK_NUM + TASK_PC`（`rdp_drv_shell.c:156-201`），且 p100-F all-task trace 中 t3 的 ev=1/ev=2 原始字段均为 `task=3, pc=0x1888`（即 t3 WAIT 指令 `0x18D4→0x1888` 的目标），不是 t3 循环体中间的随机 PC（`port/owrt-test/logs/p100-trace-F-raw.txt:114-115`，p104-trace-all 同）。
2. **t13 的 5 条有效 trace 全部是 ev=1（CS idle→active），PC 顺序为 `0xD94 → 0xE68 → 0xD94 → 0xE68 → 0xD94`**（p134 与 p134b 两次独立启动完全同构）。`0xD94` 是 t13 任务入口/主 WAIT 返回点（`rdd_runner_1_labels.h` 的 `CPU_RX_COPY` 入口），**0xE68 不是任何分支/WAIT/常量目标**，全 image1 只有顺序 fallthrough 能到达它（0xE50→0xE58→0xE5C→0xE60→0xE64→0xE68）。因此 **0xE68 是 t13 在一条非显式 WAIT 指令处被硬件切出（保存 PC=E68），之后又从 E68 恢复执行**；最强解释是该条指令 `0x82852020` 触发了硬件隐式阻塞/长延迟同步（CS 切走并在资源返回后以 E68 重执行），不是 `0x24` WAIT 指令语义。
3. **t13 在两次运行中总共只在早期被调度 5 次（约百微秒级的一个突发窗口内），此后即使 q268 从 55/244 pushed 增长到 275、PDFIFO 2 个有效 PD（serial 36/37，len 60）冻结、host 31~34 个 ARP+4 个 ICMP 全部无回复，也再没有第 6 条 t13 事件**。说明 t13 在初始化的首批处理中已经永久停摆；不是 ARP 流量之后的偶发丢唤醒。最后一轮从 `0xD94` 切入后停在内部路径：最可能是再次卡在 `0xE68` 的隐式访存/同步上（资源不返回），其次是在 `0x1064/0x10D8/0x110C` 的内部轮询 WAIT 上等待不再到来的事件（PDFIFO 满→QM 不再写 update FIFO→t14 空转 5/5→无人再唤醒 t13）。
4. **t14 UPDATE_FIFO 5/5 与 5 条 trace 不是一一对应**：5/5 是 QM→t14 update FIFO 的累计写/读指针（8 槽环），t14 只在把可读 update 条目排空后于循环外执行一次 `C2062E02`（R12=0xD9）唤醒 t13（`0xD80`），所以唤醒次数= t14 批次次数，而不是 update 条目数；5 条 trace 中只有 3 条是 `0xD94` 入口唤醒，另外 2 条是 `0xE68` 阻塞恢复，不能拿“5=5”作因果证明。
5. **probe `rnrtrace` 解码需要修正**：ev=3(SCHEDULER) 的 `task/pc` 字段是错位解释（实际是 `ACC_TYPE=bits11:0` + `BBHRX_SRC_ADDR=bits17:12`）；p134 的第 6 槽 `0xDEADDAED` 是固定无效/占位字（两次运行完全相同），被 probe 误印成 `task=7 pc=0x6bb4`。ev=2 的原始条目也带 task/pc，vendor 故意用 `prev_task/0xaaaa` 打印；12-bit timestamp 回绕需按 vendor 累加，但 p134b 存在 3688→3683 的 -5 tick 小倒挂，vendor 的朴素 `prev > cur` 会误加 4096 ticks；`trace_wp=386` 两次相同却只有 5 条事件，**不能作为 buffer 索引**。
6. **p135 最小实验（全部只读/低风险，优先用已有 module param，不改代码）**：先跑 `early_trace_wakeup_log=1`（task=13、wrap=1），用 ev=3 的 `ACC_TYPE` 位图直接读出每次 `0xD94`/`0xE68` 切换前是谁唤醒的（Timer/FW/FW wakeup/CPU/BBRX sync/BBRX async/BBTX/Parser/RAM RD/DMA WR reply/DMA RD/DMA WR）；再跑 `early_trace_mode=0 early_trace_wrap=0` 抓 t13 的 ev=1/ev=2 配对以看最后 active→idle 的 PC。若需要强制区分“停在显式 WAIT”还是“卡在 E68 隐式访存”，在 early trace 保持 armed 时用 `misc wakeup`/CPU_WAKEUP 对 t13 注入一次调度，随后再看 trace 是否新增 ev=1（以及 PC 是 D94 还是 E68）。

## 1. 输入、对象与哈希

| 对象 | 路径 | 大小/关键值 | sha256 |
|---|---|---|---|
| image1 固件数组 | `port/xrdp/gen-src/rdp_subsystem/runner_fw_1.c` | 8192 words（32KB） | `222720bc494c8ea2d049a22dc2491cd10c770762377f80ebb1bf54683dc686d4` |
| vendor 权威解码 | `vendor/broadcom-sdk/rdp/drivers/rdp_drv/rdp_drv_shell.c` | print_cs_event/print_scheduler_event/dump | `68ecea648dbcff94a6f86d1b31a8c11f09068cccba9213494dc0f86f5c0921dc` |
| probe 主源码（p134） | `port/xrdp/xrdp_m3_probe_main.c` | 291978B | `d5573d1d83b6d7cffaea29e9f9c3e0d25900806d634a3be5f17fe886e7a6228b` |
| p134 模块 | `port/xrdp/xrdp_m3_probe.ko`（p134 构建） | 6353368B | `abc5721e18a4f833ce25d3722622f20ef941189507048c5667c573230312c1bf` |
| p134 image | `port/owrt-test/k618p134.elf` | 43425800B | `818dd74c9d9ac8cea454b6abe91d801be7f6293eca6e476fff5fd91640e961ff` |
| p134 trace dmesg | `port/owrt-test/logs/p134-earlytrace-dmesg.txt` | 6 个非 FF 槽 | `e96a9e2b60f0089dac9f75c4cbfefbbc87b23329eeda61ba74432684bf94ee68` |
| p134b trace dmesg | `port/owrt-test/logs/p134b-earlytrace-dmesg.txt` | 6 个非 FF 槽 | `f434ea81ab0e6880514fa2d266dc5dbb4b54469d63b534363dcefc9f74605818` |
| p134 raw 128 字 | `port/owrt-test/logs/p134-raw-rnrtracepeek.txt` | word0..5 与 dmesg 一致 | `e80bdb8b17483ad482d0746326be119a0f943a0fb9ef78bb65177f035d96ebd3` |
| p134 汇总 | `port/owrt-test/logs/p134-summary.txt` | 时间线/基线 | `f2e146b30d50d14b37c846568fd1b814f5bf53e0a0dab333b8c6cf2b235bb007` |
| p100-B（scheduler 例） | `port/owrt-test/logs/p100-trace-B-raw.txt` | mode1/task3/wakeup_log1 | `9e67bc174895f05395a28929242003a4f8c15aad4fa69b5454a79eed8983d103` |
| p100-F（all-task 例） | `port/owrt-test/logs/p100-trace-F-raw.txt` | mode0 ev1/ev2 | `cfcbb7c6538f04ebdd59e1ff8cae9faa696ca6a57853c8712cb50f2f15a6d1f9` |
| p104 all-task | `port/owrt-test/logs/p104-trace-all.txt` | 128条，仅 t3 0x1888 | `734530e7877365699be98b91951b95be9cace6e28caed0a9d5ba61167a70403d` |

运行配置与时间线（p134 / p134b）：
- 两次均为 `early_trace=1 early_trace_mode=1(single) early_trace_task=13 early_trace_wakeup_log=0(禁用 scheduler 事件) early_trace_wrap=1`；p134 还开了 `diag=1 diag_ms=2000` 并 `tx_auto_reply=1`，p134b 干净跑 `diag=0 diag_ms=0`。
- p134：module loaded t=148.44s，earlytrace ARM t=149.914→ARMED 149.975s（在 `rdp_block_enable` 之后、data_path_init 内），stage3 data_path_init+token OK t=150.374s，LPORT OK t=151.956s，RX#1 t=155.862s（ring3 IPv6 mcast size120），RX#2 t=155.997s（size145），manual dump t=417.619s；q268 pushed 55@158.7s→275@dump，popped=7 恒，tokens 290→292；host ARP 34 req/0 reply，ICMP 4 req/0 reply。
- p134b：ARMED t=82.688s，stage3 OK t=83.077s，LPORT OK t=84.658s，RX#1 t=88.586s，RX#2 t=88.754s，manual dump t=267.307s；q268 pushed=244、popped=7、tokens=291、queued=237；host ARP 31 req/0 reply，ICMP 4 req/0 reply。
- 两次 dump 时状态一致：`q268 pdfifo=0x901`（WR=1，RD=9，2 个 16B PD 满），`q256 pdfifo=0x808`（空），`upd8=0xa05`（WR=5，RD=5），`copy_pd[2]` raw=`00861085 3c404009 16000844 16004840`（serial=37，plen=60，valid=1），`copy_pd[3]` raw=`00861085 3c400009 15000844 15004840`（serial=36，plen=60，valid=1），`VIQ28 credit=20`，`0x13f4 swab32=20`，`0x13f8 low16 swab16=4`，`0x16c0` 全 0，`0x400=0`，`0x13d0=0`，PSRAM clock gate=0xc801。
- 两次 dump 的 RNR1 状态：`prof_sts=0x0000e182`（`trace_wp=386`，idle=1，curr_thread=3，active=0，overrun=0），`wake=0x3`，`pc_sts` 低 13 位在 idle=1 时是噪声（p134 `0xe94`，p134b `0xfc`；见 task-94 结论）。

## 2. 事件格式与权威解码（事实）

### 2.1 32-bit trace 条目位域（设备大端字节序存储）

定义位置 `port/xrdp/gen-src/rdd/rdd_data_structures_auto.h:1103-1247`，生成的读取宏（对 `uint8_t *p` 原始字节操作）：
- `timestamp`: `FIELD_MREAD_16((u8*)p, 4, 12)`，即 BE32 的 bits31..20（12-bit，单位 32ns；回绕周期 4096 ticks=131.072µs）。
- `event_id`: `FIELD_MREAD_8((u8*)p+1, 2, 2)`，即 BE32 的 bits19..18。
- `trace_event_info`: `FIELD_MREAD_32((u8*)p, 0, 18)`，即 BE32 的 bits17..0。
- CS 事件（ev=0/1/2）字段复用：`incoming_task_num=bits17..14`（4-bit）；`reserved=bit13`；`task_pc=bits12..0`（13-bit word 地址，显示时 `<<2` 为字节 PC）。对应宏 `RDD_TRACE_EVENT_INCOMING_TASK_NUM_READ`（`FIELD_MREAD_32(p,14,4)`）和 `RDD_TRACE_EVENT_TASK_PC_READ`（`FIELD_MREAD_16(p+2,0,13)`）。
- scheduler 事件（ev=3）字段复用：`acc_type=bits11..0`（12-bit 事件位图：`ACC_TYPE` 宏 `FIELD_MREAD_16(p+2,0,12)`）；`incoming_bbhrx_src_addr=bits17..12`（6-bit，`INCOMING_BBHRX_SRC_ADDR` 宏 `FIELD_MREAD_32(p,12,6)`）；bits17..14/13..12 此时不是 task/pc。
- event_id 枚举（vendor `rdp_drv_shell.c:156-201`：`events[]={CS active->active, CS idle->active, CS active->idle}`；`TRACE_EVENT_SCHEDULER` 在 `:247`）：0=active→active，1=idle→active，2=active→idle，3=SCHEDULER。

### 2.2 vendor 解码规则（权威参考）

`vendor/broadcom-sdk/rdp/drivers/rdp_drv/rdp_drv_shell.c`：
- `print_scheduler_event()` `:114-153`：`events[12]` 顺序为 `Timer, FW, FW wakeup, CPU, BBRX sync, BBRX async, BBTX, Parser, RAM RD, DMA WR reply, DMA RD, DMA WR`；读取 `INCOMING_BBHRX_SRC_ADDR` 与 `ACC_TYPE`，循环 `while (acc && acc != 0xaed)` 对每个置位 bit 打印（`0xaed` 视为无事件/占位，不打印）；BBRX sync/async（bit4/5）附加打印 `0x%2x` src addr。
- `print_cs_event()` `:156-201`：ev=2（active→idle）**刻意使用 `*prev_task` 和 `INVALID_PC=0xaaaa`**，不使用条目内字段；ev=0/1 读取 `INCOMING_TASK_NUM` 与 `TASK_PC<<2` 并更新 `prev_task`。注意：p100-F 实测 ev=2 原始条目里确实有 `task=3, pc=0x1888` 字段，vendor 只是显示时替换。
- `rdp_drv_profiling_trace_dump()` `:198-260`：停止条件是 `event_info==0x3FFFF && timestamp==0xFFF`（即全 FF 条目）；若 `prev_timestamp > timestamp` 则 `timestamp_wraparound_counter += 1<<12`，打印 `edited_timestamp=timestamp+counter`，表头 `Timestamp [32ns]`；对 ev=3 调 print_scheduler_event，其余调 print_cs_event。

## 3. p134 / p134b trace 精确解码

原始 word 为 probe `readl` 得到的 32-bit LE 值；在内存中其 4 字节顺序与设备大端 word 字节序一致，因此按 `RDD_TRACE_EVENT_*_READ` 宏从 4 字节解码是正确的。手动把 raw `w` 写成 BE32 后解码：

| 槽 | p134 raw w | BE32 | ts | ev | info | 正确解码 | probe 当前输出 |
|---|---|---|---|---|---|---|---|
| #0 | `6543d74f` | `4fd74365` | 0x4fd=1277 | 1 | 0x0365 | idle→active task=13 pc=0x365<<2=**0xD94** | task13 pc0xd94 acc0x365（acc 是 task_pc 低 12 位，非 scheduler 字段） |
| #1 | `9a432762` | `6227439a` | 0x622=1570 | 1 | 0x039a | task=13 pc=0x39a<<2=**0xE68** | task13 pc0xe68 acc0x39a |
| #2 | `65437780` | `80774365` | 0x807=2055 | 1 | 0x0365 | task=13 pc=0xD94 | task13 pc0xd94 acc0x365 |
| #3 | `9a43a792` | `92a7439a` | 0x92a=2346 | 1 | 0x039a | task=13 pc=0xE68 | task13 pc0xe68 acc0x39a |
| #4 | `65435769` | `69574365` | 0x695=1685 | 1 | 0x0365 | task=13 pc=0xD94 | task13 pc0xd94 acc0x365 |
| #5 | `eddaadde` | `DEADDAED` | 0xDEA=3562 | 3 | 0x1DAED | scheduler：acc=0xAED（无事件/占位）；bbhrx src=0x1D=29；**不是 task/pc** | 误印 `ev=3 task=7 pc=0x6bb4 acc=0xaed` |

p134b（独立启动）同样 6 个非 FF 槽：
`#0 654357d4 ts=3397 D94`、`#1 9a4387e6 ts=3688 E68`、`#2 654337e6 ts=3683 D94`、`#3 9a4387f8 ts=3976 E68`、`#4 65437707 ts=119 D94`、`#5 eddaadde`（与 p134 完全同字）。槽 6..127 全 `ffffffff`。

关于 #5：`0xDEADDAED` 的高 16 位恰为 `0xDEAD`，两次运行位置和内容逐字节相同，且 `acc=0xAED` 被 vendor 明确定义为“不打印”；因此它是硬件/固件写入的固定无效/占位帧（或 trace FIFO 初始化填充），不是 t13/t14 的真实调度事件。probe 对 ev=3 套用 CS 的 `task/pc` getter 才印出 `task=7`（bits17..14=7）和 `pc=0x6bb4`（bits12..0=0x1AED<<2）；正确 scheduler 解读见上表。

关于 timestamp 回绕：按事件顺序，p134 的最后一个 `1685` 小于前一个 `2346`，应 +4096 得 5781；p134b 的 `119` 小于前一个 `3976`，应 +4096 得 4215。但 p134b 中 `#1 ts=3688 → #2 ts=3683` 出现 **-5 ticks 小幅倒挂**，vendor 的 `prev>cur` 算法会误判为一次完整 4096 回绕（多算 131µs）。所以 12-bit 时间戳只能用于“事件间隔的量级/回绕辨别”，不能把累计和当绝对时间；更不能用它确定 5 条事件相对 init/LPORT/RX 的绝对时刻。

## 4. 问题 1：0xD94 / 0xE68 交替的含义，task_pc 是恢复 PC 还是切出 PC

### 4.1 结论（区分事实与推断）

**事实 A（vendor 定义 + p100 实证）**：`task_pc` 是事件记录中被切入任务的 PC（idle→active 的恢复 PC）；vendor 把 ev=1 的字段称为 `INCOMING_TASK_NUM/TASK_PC`。p100-F all-task 中 t3 的每一对 ev=1/ev=2 的原始字段都是 `task=3, pc=0x1888`；0x1888 正是 t3 WAIT 指令 `0x18D4 24018887` 的目标（`port/xrdp/gen-src/rdp_subsystem/runner_fw_1.c` 0x18D4），而 t3 循环体跨 `0x1888..0x18D0`。如果硬件记录的是“切出时正在执行的 PC”或“循环内任意 PC”，不可能全部恰好为 0x1888；只有“WAIT 把恢复 PC 设为 0x1888，任务再次被调度时硬件读取该恢复 PC”才能解释。p104-trace-all 的 127 条仍是 0x1888，也支持这一点。

**事实 B（t13 控制流）**：`0xD94` 是 image1 `CPU_RX_COPY` 任务入口（`port/xrdp/gen-src/rdd/rdd_runner_1_labels.h`）；t13 主 WAIT 在 `0x110C 2400D947`，该指令 bits19..4=0x0D94，即 WAIT 返回 0xD94。`0xE68` 位于 t13 中段，前驱是 `0xE64 NOP`，在 t13 0xD94..0x113C 全范围内**没有任何分支/WAIT 以 0xE68 为目标**（分支目标均按低 12 位×4 计算，逐一核过 0xD94..0x113C 所有 0x06/0x07 指令）；image1 中也不存在把 0xE68 当数据常量加载的 `B0/B1` 立即数（0xE68 不出现在任何 B0/B1 的低 16 位被解释为地址的情形）。0xE68 所在基本块的顺序路径：`0xE50 06220396→0xE58`（条件分支），`0xE58 NOP`，`0xE5C D3142107`，`0xE60 NOP`，`0xE64 NOP`，`0xE68 82852020`。

**强推断（核心）**：`0x82852020` 是一条会触发硬件隐式阻塞/同步的指令（最像长延迟访存/表读取/同步原语，而不是普通 ALU），当它不能立即完成时，CS 把 t13 切出并在上下文保存 PC=0xE68；当资源/数据返回时 CS 把 t13 从 0xE68 重新置为 active，于是 trace 记下 ev=1、task=13、pc=0xE68。随后 t13 再次走到主路径并进入 WAIT（恢复 PC=D94），下一次外部唤醒又记录 pc=0xD94。两次运行都出现 `D94→E68→D94→E68→D94` 的**确定性相同序列**，且两次 D94→E68 时间间隔相近（p134: +293、+291 ticks；p134b: +291、+293 ticks），强烈支持这是指令 0xE68 的确定性行为，而不是随机时间片抢占。

**支持性弱证据**：同一条 word `0x82852020` 也出现在 t13 blockB 失败路径 `0x10EC`（后随 `0x10F0 8A843E09`、`0x10F4 WAIT→0x10D8`）；image1 的 0x82/0x8A 常成对用于 update FIFO 的读-改-写模板（t14 0xD74/0xD78 `82B5A080/8AB5A408`）。若 0x82 族是 load（带 MC/表地址/字段），则 0xE68 是读操作；它是否就是访存、读哪张表、等哪条总线，仍需 p135 wakeup_log=1 的 scheduler 事件来确认。

**替代解释（较弱，需实验排除）**：(a) 硬件时间片在固定周期抢占；但若真如此，在 t13 两次 150µs 突发运行及之后若有运行，会看到多条不同 PC 的事件，而实测仅 5 条、E68 两次完全一致；(b) 0xE68 其实不是阻塞而是某个事件驱动的隐式 yield 指令（仍属硬件隐式切换，不等同于 0x24 WAIT）。

### 4.2 0xE68 附近固件片段（供人工复核）

```
0d94: 80d5a000 ... 0dbc: 06400377->0ddc ...
0e50: 06220396 -> 0e58
0e54: 8294a020
0e58: fc000000  (NOP)
0e5c: d3142107
0e60: fc000000  (NOP)
0e64: fc000000  (NOP)
0e68: 82852020
0e6c: 36815ec1
0e70: 1626a0b2
0e74: 30888003
0e78: a8900408
0e7c: aca9ae40
0e80: 0a99f878
... 0e9c: 066203aa -> 0ea8 ...
```
（t13 完整范围 0xD94..0x113C 及分支表见既有 `port/xrdp/analysis/t13-wait-decode.md`/`t13-early-trace-analysis.md`；0xE68 之后的下一次分支在 0xE9C，0xE68 本身不是分支。）

## 5. 问题 2：t13 何时/为何停止被调度；t14 5/5 与 trace 5 条关系；0xE68 是否内部访存/块内等待

### 5.1 时间线事实

- early trace 在 data_path_init 内、`rdp_block_enable` 之后立刻 ARM（p134 t=149.975s；p134b t=82.688s），覆盖了 stage3 初始化、LPORT、后续 host ARP/ICMP 全部时期，直到手动 dump（417.6s / 267.3s）。
- 整个 ARM→dump 期间，t13 的 CS 事件只有 5 条，且都按顺序写在槽 0..4，没有任何回绕覆盖；按 12-bit 时间戳（即使有 -5 tick 小倒挂），5 条事件全部落在一个极短时间窗口（若按一次 12-bit 回绕计约 140~160µs；p134b 存在 -5 tick 倒挂，此处仅作量级参考，至少远小于 1s）。此后 100+ 秒没有任何 t13 事件。
- 与此同时 q268：p134 pushed 55@158.7s→275@dump，popped=7 恒；p134b pushed=244、popped=7；PDFIFO 0x901（2 个有效 PD serial 37/36）从初始化晚期到 dump 完全不变；update FIFO `0x16c0` 全 0、指针 5/5。
- 初始化阶段 p100/p129b 已显示：stage3 完成后（host ARP 之前）q268 PDFIFO 就出现 pending（p100 阶段 q268=0x901、UPDATE[8]=0x402/0xa05 等；p129b post-rx upd8=0x402→traffic 后 0xe07）。⇒ t13 的停摆发生在 host 流量之前/初始首批处理中，host ARP 只是把已经停摆的队列继续填满。

### 5.2 与 t14 UPDATE FIFO 5/5 的关系（推断与事实）

- 事实：update FIFO 表 `IMAGE_1_CPU_RX_COPY_UPDATE_FIFO_TABLE` @0x16c0，8×4B，条目含 valid(bits31) + pd_fifo_write_ptr(14b) + queue_number(9b)（大端）。QM 配置 group8：q267/q268、rnr_task=14、pd_fifo_base=0x1480>>3、upd_fifo_base=0x16c0>>3（`data_path_init.c:2239-2264`）。`QR_RUNNER_GRP_RNR_CONFIG_RNR_TASK` 文档（`XRDP_QM_AG.c:2740`）：当 update FIFO 被写入时唤醒该 task。
- 事实：t14 入口代码 0xD5C..0xD88（image1）是固定模板：读/清 0x16c0 表中的 valid 项，循环直到没有 valid 项，然后 `0xD80 C2062E02` 用 R12=0xD9（=((13<<4)+9)）向 t13 发 wakeup，随后 `0xD88 WAIT→0xD5C`。t2 0x1140（R9=0x100=256，q256）、t11 0xB30（R9=0x10A=266，q266）是同一模板，唯一差别 word4；t14 用 `AC94A400`（可能因它服务 q267、q268 两队列）。
- 推断：`wr=rd=5` 表示自初始化以来 QM 向 update FIFO 写了 5 项、t14 已全部读完并清空（当前 full=0、valid 位清 0），所以 dump 时 `0x16c0` 全 0 是正常“t14 已排空”的状态，不是 t14 停摆。t14 的唤醒（`C2062E02`）发生在每次 `while(valid)` 循环退出后一次，所以 **不能把 5 个 update 项直接等价为 5 次 t13 调度**；5 条 trace 里只有 3 条 `0xD94` 是入口唤醒，另 2 条 `0xE68` 是内部阻塞恢复。
- 反向因果：t13 停住→PDFIFO 的读指针不前进→PDFIFO 2 槽满（0x901）→QM 无法再把 q268 的新 PD 写入 PDFIFO、也就不再产生新的 update FIFO 写入→t14 没有新工作、回到 `WAIT 0xD5C`→不再有 t13 的入口唤醒。此时即使 host 继续发 ARP（q268 pushed/DQM 增），也只是在 DQM 里排队（pushed 275 / queued 268），无法进入 PDFIFO 或唤醒 t13。

### 5.3 0xE68 是否“停在内部访存/块内等待”

- **能确定**：t13 最后可见的状态是第 5 条事件（ev=1, pc=0xD94）之后没有再被调度；它曾两次在 0xE68 处被切出并从 0xE68 恢复；0xE68 是非分支、非显式 WAIT 的普通指令位置，且两次运行 PC 序列一致。
- **最可能**：第 3 次从 0xD94 激活后，t13 在内部路径中再次执行到 0xE68（或相关 0x82 访存/同步），此次请求不再完成/不再返回 wakeup，于是永久停在 0xE68 的隐式阻塞上。理由：前两次同一位置都能恢复，说明 E68 是已知的阻塞/同步点；最后一次调用后没有任何后续事件，符合“资源/响应丢失”而非“任务正常走到 WAIT 后偶发丢唤醒”。
- **不能排除**：第 3 次激活后 t13 走到 blockA `0x1080 WAIT→0x1064`、blockB `0x10F4 WAIT→0x10D8` 或主 `0x110C WAIT→0xD94`，然后因 PDFIFO 满、无新 update 通知而永久等待；或内部轮询在 0x1064/0x1068/0x10D8/0x10DC 的自旋超时后走失败路径（`0x10A8`/`0x10F8`）再次 WAIT。仅靠当前 single-task ev=1 trace 无法区分最后是 E68、blockA/B 还是主 WAIT，因为 single-task mode 不记 ev=2 active→idle，也没有 scheduler wakeup 事件。
- **判定关键**：p135 E1（wakeup_log=1）看 E68 激活前的 scheduler acc bit（若有，说明 E68 唤醒来自 RAM RD/DMA/B RX 等具体资源，直接指向硬件阻塞类型）；p135 E2（all-task、wrap=0）看 t13 最后的 ev=2（active→idle）的 PC：若为 0xE68/0xE6C 则停内部阻塞点，若为 0x1064/0x10D8/0xD94 则是显式 WAIT 等待。

## 6. 问题 3：p135 最小可区分实验（只读/低风险，先现有参数）

前提：p134 已证明 early trace 在 post-enable hook 生效且 raw 读取与 dmesg 一致；p135 继续使用同一 k618p134.elf + ko abc5721e...（或等同构建），只在 insmod 参数/只读查询上变化，不修改源码/板卡状态。

### E1（最高优先级，零代码改动）：`early_trace_wakeup_log=1`，single task=13
- 参数：`stage=3 ... early_trace=1 early_trace_mode=1 early_trace_task=13 early_trace_wakeup_log=1 early_trace_wrap=1`（其余同 p134b；`diag=0` 避免串口打印淹没 sysfs 触发，dump 用 p134b_dump_now.py 的 quiet 读法）。
- 原理：`early_trace_wakeup_log=1` 会写 `trace_disable_wakeup_log=0`（`xrdp_m3_probe_main.c:6578-6584`；`early_trace_wakeup_log` 定义 `:335-337`），于是单任务模式也会记录 scheduler ev=3 条目（p100-B 对 t3 已验证为 ev=3+ev=1 交替）。
- 预期判别：
  - 若 `0xE68` 的两次 ev=1 前各有一条 ev=3，且 `ACC_TYPE` 含 `RAM RD`(bit8)/`DMA RD`(bit10)/`BBRX sync/async`(bit4/5)/`BBTX`(bit6) 之一（或 `Timer`(bit0)），即可定位 0xE68 等待的是哪类资源；对 `0xD94` 的 ev=1 前应有 `FW wakeup`(bit2) 或 `BBRX`/`CPU`（来自 t14 的软件唤醒/VIQ credit 唤醒）。
  - 若 `0xD94` 前是 `FW wakeup`（bit2），则确认 t14 `C2062E02` 唤醒 t13；若前是 `BBRX` 且带 src addr，可能是 VIQ28 credit 消息（target 0xd27e）触发。
  - 若 5 条 t13 事件后没有任何 scheduler 事件，说明最后停住不是等事件唤醒（支持卡在 E68 隐式访存或显式 WAIT）。
- 备注：probe 当前对 ev=3 的 task/pc 打印错误，但 **`acc=%#x` 仍等于正确 `ACC_TYPE=bits11:0`**（见第 7 节），p135 先按 raw word 手工解 `info=BEBits17:0`、`acc=info&0xFFF`、`bbhrx_src=(info>>12)&0x3F` 即可，不依赖 probe 修正。

### E2（次优先，零代码改动）：`early_trace_mode=0 early_trace_wrap=0` all-task
- 参数：`early_trace=1 early_trace_mode=0 early_trace_wrap=0 early_trace_task=13 ...`（wakeup_log 可同时=1）。
- 原理：all-task 模式在 p100-F 中产生成对 ev=1(active→active? 实际 t3 是 ev1 idle→active)/ev=2(active→idle)；ev=2 的原始字段保存了切出时的 PC（与 ev=1 一样读 `INCOMING_TASK_NUM/TASK_PC`；不要被 vendor 打印的 `0xaaaa` 误导，需直接看 raw word 解码）。wrap=0 保证 buffer 满 128 条后停止，保留最早事件。
- 预期判别：若在 128 条内捕获到 `task=13` 的 ev=2，其 `task_pc<<2` 就是 t13 最后一次 active→idle 时保存的恢复 PC：0xE68/0xE6C ⇒ 停在 0xE68 的内部阻塞点；0x1064/0x10D8/0xD94 ⇒ 停在显式 WAIT 轮询/主等待。
- 风险：post-enable 之后有 t3/t4/t1/t2/t12 等任务切换，128 槽可能被其他任务（尤其 timer 驱动的 t3）先填满，甚至看不到 t13；若 E2 未命中，改用 E1（单任务不会丢 t13），或做小 patch（见 E4）仅在 t13 首次事件附近 dump。

### E3（可选，只读/低风险诊断）：在 E1 armed 状态下注入 wakeup 并再次 dump
- 目的：区分“t13 停在显式 WAIT，只是没人唤醒”与“t13 卡在指令级 E68 访存，CPU wakeup 也救不了”。
- 做法：E1 正常启动（early trace 在 post-enable armed，dump 用 quiet 串口）；在 stage3/LPORT 完成后的安静时刻先 `dmesg -c`/记下 trace 已含 6 槽，再执行 `misc wakeup 1 14` 和 `misc wakeup 1 13`（或 probe exp_mode=1 的 CPU_WAKEUP 路径；p133 exp1 已验证写后 `wake=0x3→0xd` 回读 13），等待 1s，再 `echo 1 > rnr_trace_early_dump` 并 dump。
- 预期：若 t13 原在显式 WAIT（blockA/blockB/main）且 CPU wakeup 能让它进入 scheduler，trace 会新增 task=13 ev=1（PC 直接告知在哪个 WAIT 目标上被唤醒）；若 q268 仍冻且无新 ev=1/或新事件停在 E68，则支持 E68 指令级阻塞/更深层失联。注意：`misc wakeup` 只是给 scheduler 发请求（`XRDP_RNR_REGS_AG.c` CFG_CPU_WAKEUP 文档“Writing to this register generates a request towards the runner scheduler”），不保证能强制唤醒任意事件等待中的任务，因此结果只作辅助判断。

### E4（可选，最小 host 侧 patch，不改固件/不写板寄存器）：修正 probe 解码并在 p135 使用
- 非必需，但能让 E1/E2 的打印自解释；只改 `port/xrdp/xrdp_m3_probe_main.c` 的 `xrdp_m3_rnr_trace_dump()`（纯打印逻辑，无硬件写）。具体修正见第 7 节。
- 更“零代码”的替代：p135 保存原始 dmesg 后，用本报告第 3 节的位域手工/脚本解码；对 ev=3 只取 `acc` 与 `bbhrx_src`，对 ev=2 从 raw 重新算 task/pc。

### E5（不推荐首步）：硬件断点/暂停 RNR 核读 context
- `driver/bkpt`/停核后读 `RNR_CNTXT` 能直接拿到 t13 保存上下文，但涉及暂停/复位 RNR 核与整机流量中断风险，且 post-enable `RNR_CNTXT` 的 CPU 读路径有 pattern 问题（task-86 报告 `rnr-context.md`）。仅当 E1~E3 仍无法区分 E68 vs WAIT 时再评估。

## 7. 问题 4：probe `rnrtrace` 解码校对与修正建议

位置：`port/xrdp/xrdp_m3_probe_main.c:6336-6418`（`xrdp_m3_rnr_trace_dump`）。当前逻辑逐槽 `readl` → 跳过 `0xFFFFFFFF`/`0` → `memcpy(&ev,&raw,4)` → 统一用 getter 读 `info/ts/eid/task/pc/acc` → 同一格式打印。存在问题：

1. **ev=3 误当 CS 事件解码**：对 ev=3，`task=(info>>14)&0xF`、`pc=(info&0x1FFF)<<2` 不成立；正确为 `acc=info&0xFFF`、`bbhrx_src=(info>>12)&0x3F`。`0xDEADDAED` 因此被误印 `task=7 pc=0x6bb4`；vendor 对 `acc=0xAED` 不打印任何 scheduler 事件。
2. **ev=2 的 task/pc**：vendor `print_cs_event` 故意用 `*prev_task`/`0xaaaa`；若 probe 目标是诊断，建议 ev=2 打印 raw 字段（本报告已确认 raw `task=3 pc=0x1888` 是有效保存 PC）并标注“raw task/pc（vendor 显示语义为 prev_task/INVALID_PC）”，避免丢失切出 PC 信息。
3. **timestamp 12-bit 回绕**：应像 vendor 一样累计 `wrap_counter += 4096` 得编辑后时间；但需处理 p134b `3688→3683` 的 -5 tick 小倒挂（建议若 `cur < prev && (prev-cur) < 阈值(如 64 ticks)` 视为小抖动不加 4096，或同时打印原始 ts/相邻差，标注不确定）；否则会错误多算 131µs。
4. **trace_wp 不可当写索引**：`prof_sts=0xe182` 高/中位 idle=1、curr_thread=3、active=0、overrun=0 可用；但 `trace_wp=386` 在两次独立运行中相同且实际仅 5 条有效事件写入，不能解释为“已写 386 个条目”。建议打印 `trace_wp_raw` 并注明“本平台用途待核，勿用于定位最后一条”。
5. **sentinel 停止语义**：vendor 的停止条件是 `info==0x3FFFF && ts==0xFFF`（全 FF），并把 `0xDEADDAED` 当普通条目（decoder 输出空 scheduler 事件后继续）；probe 当前把 sentinel 打印后 `continue` 扫描，结果合理，但建议按 vendor：遇到全 FF 立即停止统计（因为 wrap=0 时后续仍 FF），并单独统计/忽略 `0xDEADDAED` 这类 `acc=0xAED` 的占位 scheduler 条目。
6. **probe 打印字段名**：CS 事件的 `acc` 字段实际是 `task_pc` 的低 12 位（bit12 截断），对 ev=1/0/2 不应叫 `acc`，应改名 `raw_pc_low12` 或仅在 ev=3 打印 `acc`。

建议的打印伪代码（仅 host 打印逻辑，p135 可选 patch）：
```c
if (eid == 3) {
    u32 acc = info & 0xFFF;          /* ACC_TYPE bits11:0 */
    u32 src = (info >> 12) & 0x3F;   /* BBHRX src addr bits17:12 */
    if (acc == 0xAED) { /* placeholder, skip/report separately */ }
    else print ts, ev=3, acc bitmap names (vendor events[12]), src if BBRX bits set;
} else {
    u32 task = (info >> 14) & 0xF;
    u32 pc = (info & 0x1FFF) << 2;   /* 13-bit word addr -> byte PC */
    /* ev=2: 说明 vendor 显示用 prev_task/INVALID_PC，但 raw task/pc 可作保存PC参考 */
    print ts, ev, task, pc;
}
```

## 8. 事实/推断/未决清单

**已证事实**
- ev=1 task_pc 是切入时的恢复 PC；t3 的 ev1/ev2 原始 PC 均等于其 WAIT 目标 0x1888；t13 的 ev=1 序列为 D94,E68,D94,E68,D94。
- 0xE68 不是 t13 内任何分支/WAIT 的目标，只能顺序执行到达；0xE68 word=0x82852020，后随 0x36815EC1/0x1626A0B2；该 word 在 0x10EC 再次出现。
- 整个 p134/p134b 运行期 t13 只有 5 条有效事件，无回绕覆盖；q268 pushed 增长到 275，但 PDFIFO 0x901（2 个有效 PD serial37/36）与 popped=7 全程冻结。
- t14 update FIFO 5/5 为空且 0x16c0 全 0，说明 t14 已排空 5 个 update 条目并回到 WAIT；t14 的唤醒发送在排空循环之外，每次只发一次 `C2062E02 (R12=0xD9)`。
- 0xDEADDAED 是固定占位/无效 scheduler 条目（acc=0xAED），不是 task7 事件；probe ev=3 的 task/pc 打印是字段错位。
- trace_wp=386 两次相同但与 5 条写入不符，不能作写入索引；`total_cnt`/idle counters 在 p134 earlytrace 均为 0，亦不可作为覆盖证据。

**高置信推断**
- 0xE68 处的 0x82852020 触发一种硬件隐式阻塞/同步，CS 在指令级保存 PC=0xE68 并切出，资源返回后从 E68 恢复；两次运行重复同一序列支持其确定性。
- t13 在第三次从 D94 激活后永久停摆，最可能再次卡在 0xE68（等待的资源/响应未返回）；次要可能是在 0x1064/0x10D8/0x110C 的显式 WAIT 上等不到事件，因 PDFIFO 满导致无新 update 通知。
- 5 条事件与 5 条 update 条目只是数量巧合，不构成 1:1 因果；t13 实际只发生 3 次 D94 入口激活和 2 次 E68 恢复。

**未决（需 p135）**
- 0xE68 具体在等什么资源（RAM RD / DMA RD / BBRX / BBTX / Parser / PSRAM / dispatcher credit / 表访问）——E1 scheduler 位图直接回答。
- t13 最后停在 E68、blockA/B 还是主 WAIT——E2 all-task ev=2 或 E3 CPU wakeup 回答。
- 为什么同一实现 stock 能持续排空而 probe 首批即停——若 E68 等的是某硬件资源，下一步需对照 stock 与 probe 的该资源初始化/credit/表状态（本轮未展开；相关已有分析见 `port/xrdp/analysis/credit-path.md`、`t13-wait-host-side.md`、`rnr-context.md`）。

## 9. 附：关键代码位置

- 固件：`port/xrdp/gen-src/rdp_subsystem/runner_fw_1.c`（fw_binary_1，image1 32KB）；t13 0xD94..0x113C，t14 0xD5C..0xD8C，t2 0x1140..0x116C，t11 0xB30..0xB5C。
- t13 入口/WAIT：`0xD94` 入口、`0x110C 2400D947→0xD94` 主 WAIT；blockA `0x1080 24010647→0x1064`；blockB `0x10F4 24010D87→0x10D8`；blockA 成功 `0x108C..0x10A4`；blockB 成功 `0x1100`；0xE68 位于 `0xE50` 条件分支后 fallthrough 路径。
- probe early trace 参数：`port/xrdp/xrdp_m3_probe_main.c:326-340`；启动/配置：`:6528-6625`（`trace_wraparound/mode/disable_wakeup_log/disable_idle_in/trace_task/reset` 见 `:6578-6585`）；dump：`:6628-6715` 与 sysfs `:7199-7246`；`xrdp_m3_rnr_trace_dump`：`:6336-6418`。
- 寄存器位域：`port/rdpa-core/rdp_subsystem/XRDP_AG.h:3753-3771`（CFG_PROFILING_STS：TRACE_WRITE_PNT[12:0]，IDLE bit13，CURR_THREAD[17:14]，PROFILING_ACTIVE bit18），`:3803-3826`（PROFILING_CFG_1：wrap bit0，mode bit1，disable_idle_in bit2，disable_wakeup_log bit3，trace_task[7:4]）。
- 驱动 trace 初始化：`port/rdpa-core/rdp_subsystem/rdp_drv_rnr.c:84-105`（buffer 清 0xFF；trace_base=buffer_addr>>3，len=512>>3=64，max=base+63）。
- 权威解码：`vendor/broadcom-sdk/rdp/drivers/rdp_drv/rdp_drv_shell.c:114-153`、`:156-201`、`:198-260`。

（完）