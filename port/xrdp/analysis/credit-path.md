# M7 CPU_RX_COPY(t13) credit / coherency / PSRAM 路径分析（credit-path）

- 作者：rnr-fw-analyst（task-90，m7-credit-path，tree-80f0fbc091ccdf29）
- 日期：2026-12-25
- 范围：只读分析 `/home/enthlinn/BGW320` 源码、固件数组与 p129b/p130 日志；未改源码/ko/板子。
- 关联报告：`port/xrdp/analysis/rnr-fw-copy.md`、`t13-wait-decode.md`、`t13-wait-host-side.md`、`rnr-context.md`、`t13-resource-review.md`、`t13-resource-deep.md`。
- 说明：下文【事实】= 源码/日志/字节码可直接复核；【推断】= 有证据链但未直接验证；【猜测】= 需上板或补丁验证。

## 0. TL;DR（先看结论）

1. 【事实】VIQ28 的 `CREDIT_CNT`（`Q_INGRS_LIMITS` bits20..31，offset `0x300`，p129b raw=`0x014042b1` → credit=20 / common_max=689 / guaranteed=16）由 **dispatcher 硬件寄存器/FIFO 机制**维护，host 初始化只在 `drv_dis_reor_queues_init()` 把 32 个 VIQ 的 credit 写 0（`data_path_init.c:1389-1391`），之后软件无递增写点；stock 实测 RNR1 `0x13f4` 与 VIQ28 `CREDIT_CNT` 在 5 个采样点全部相等（6/138/496/598/650），说明 **dispatcher 通过 `QUEUE_MAPPING_CRDT_CFG` 的 target `0xd27e` 把 credit 消息写到 RNR1 SRAM `0x13f0` 表**。
2. 【事实】`0x13f0..0x13fb` 是 3×4B 大端表。stock：word0(`0x13f0`)=0，word1(`0x13f4`)=VIQ28 `CREDIT_CNT`，word2(`0x13f8` 低16)=`(credit - 16) mod 4096`（5/5 命中，16=`DSPTCHR_NORMAL_GUARANTEED_BUFFERS`，`rdp_drv_dis_reor.h:46-47`）。p112 stock 的 DHD_MCAST credit 表（`0x13e0`）为 logical 0/16/0，同样满足 word2=word1−16。【推断】word0 很可能是 coherency 计数（VIQ28 `coherency_en=0`，恒0）；word2 是“超过 guaranteed 的可用 credit”。
3. 【推断】`0x13f4` 的增长是 **t13 成功消费/归还 buffer 的下游结果**，不是 t13 停摆的直接原因。probe p129b：t13 处理约 25 个 PD 后停，credit 从 post-dpi 16 到 stage3 20 后冻结；随后 PDFIFO 2 槽满 → QM 不再 pop q268 → 不再写 update FIFO → t14 不再被唤醒 → t13 也不再有新的 QM 唤醒，形成闭环冻结。
4. 【事实+推断】helper `0xD1C` 不是“仅依赖 credit 表的 credit 返还”：t1/t10 也调用它，而 t1/t10 的上下文里根本没有 `0x13f0` 指针（t1 R11=`0x0E001740`, R12=`0x3000`, R14=`0x13D00400`；t10 R11=`0x17C0`）。helper 唯一含 `B143FFF4`（12-bit 立即数 `0xFFF`）与 `0x20000000`（疑似 RET），更像通用 ring/描述符计数回绕/清理例程。【猜测】其确切语义仍需 RNR ISA。
5. 【事实】t13 内部 `WAIT`（`0x1080→0x1064`、`0x10F4→0x10D8`）说明 blockA/B 是“检查就绪则继续，否则睡眠等待事件再回到检查点”的闸门；`0x110C→0xD94` 是主等待（等下一条 QM update/wakeup）。【推断】最可能的根因不是“credit 数值小”，而是 t13 在 blockA/B 的某个内部 `WAIT` 上永远等不到触发事件（PSRAM 命令完成 / dispatcher coherency / buffer 可用），因此连 trace 都抓不到它运行。
6. 【实验】p131 已有 `rnr_trace_auto`、`sample_*`、`exp_mode=1/2/3`（`xrdp_m3_probe_main.c:325-367, 5801-5870`）：先跑 E1 trace + E2 手动唤醒，再跑 E3 credit=256/240 写表，无需新补丁；若都阴性再考虑小补丁（见 §5）。

## 1. 证据基线

### 1.1 p129b（probe，stage3，全开 recycle/feed）

日志：`port/owrt-test/logs/p129b-insmod-console.txt`（sha256 `412ddd8307777ed608c11b596027528475c8782decce028ee461841c27ff5ed7`）、`p129b-summary.txt`（`2322eb46479510c5bd1909fd051f813166f8c68b7d96cba765bba89ed5c896da`）。

- 【事实】pre-enable VIQ28 credit=0；post-dpi（data_path_init 后）credit=16；post-rx/post-lport t13 尚能消费（q268 PDFIFO `0x808` 空、upd8=`0x402` 2/2、DQM tokens=289 pushed=2 popped=2）；stage3（t≈1023.47s）q268 PDFIFO=`0x109`（WR=9,RD=1 → 差 8 个 4B word = 2 个 16B PD=满），upd8=`0xe07`（WR=RD=7；t14 从 2 消费到 7，共 5 个 update entry），VIQ28 credit=20，DQM pushed=91 popped=25 queued=66，随后 pushed=516 popped=25 冻结。
- 【事实】stage3 `copy_pd[2]`@`0x14a0` raw=`00861085 4e40800b 17000844 17004840`（serial46 plen78，VALID=1），`copy_pd[3]`@`0x14b0` raw=`00861085 3c40400b 16000844 16004840`（serial45 plen60，VALID=1）；`copy_pd[0]/[1]`@`0x1480/0x1490` 空。q268 2 条 pending PD 均为 `first_level_q=268, second_level_q=272, target_mem_1=1, abs=0`。
- 【事实】RNR1 `pc_sts=0x044b1eb4`（高16 `0x044b` 在后续采样变动），`wake=3`，`prof_sts=0x0000e000`（idle=1, curr_thread=3）；即当前调度线程不是 t13/t14。

### 1.2 p130（probe，stage3 + tx_test + 150s 抓包）

日志：`port/owrt-test/logs/p130-insmod-console.txt`（sha256 `7beb96daf3d345f97c7a2e9641f12ff2fb23452d5dddf41d0fef5dfed2e45df6`）、`p130-late-irq-console.txt`（`79824568a9df40ad552c6e53c7104b7fe438da83a4cac91fa61fbcf809cdc953`）、`p130-diag-late-raw-console.txt`（`c99687b5920339f45cb6566a0c32cee9948d61354c1bddc3bb6500a1db00e3c1`）、`p130-summary.txt`。

- 【事实】冻结态（t≈1125s）：q268 `tot_pkts=607`, `tot_bytes=69344`, `not_empty=1`；DQM tokens=296 pushed=631 popped=26 queued=605；`copy_pd[2]`@`0x14a0` raw=`00861085 3c40c00b 18000844 18004840`（serial47 plen60），`copy_pd[3]`@`0x14b0` raw=`00861085 3c40000c 19000844 19004840`（serial48 plen60），均 VALID=1；[0]/[1] 为 0。
- 【事实】`0x13d0`（PSRAM_GET_NEXT_SCRATCHPAD 4×4B）=0；`0x400..0x430` scratchpad=0；`0x13c8`=`8ca0d282:0`；`0x13ec`=0；`0x15f0` local scratch=`001d3504 44020100 100000c4 00000080`；`0x16c0` t14 update FIFO 全0；`0x146c`=`0x20`。
- 【事实】feed16：ridx=2 widx=1，feed_entries=16384，`base=0xcac0000`；recycle ring17/18 created=1，r=w=0，freed=0，irq_ok=1；IRQ 39(rx3)=1，36(rx)=0，40(rx4)=0，52(feed16)=0，53/54(rec17/18)=0。
- 【事实】dispatcher：`disp_en=1 rdy=1 vq_en=0x30fdfeff`；`tsk_to_rg[13]=0`（rnr group 映射全0）；`rg0..7=96 1 0 0 0 0 0 0`；VIQ28 未在 late 日志单独列出（p129b 已知 crd=20, limits 689/16, coh 0/0, target `0xd27e`）。
- 【事实】p130 `cpu_redirect_mode=2`（FLOW）对 q268 无影响，host ARP/ICMP 仍 1:1 进 q268，DQM popped 仍冻结 26；tx_test 8 包正常（TX 正常）。

### 1.3 stock（k618p65）credit→RNR 表对应关系

日志：`port/owrt-test/logs/stock-copycredit-traffic.txt`（sha256 `daca5f4b5b38a46098ebb86880ae97876ba6f6df5ce6909c48c9980762e9d9c0`）。

| 采样 | t(s) | VIQ28 CREDIT_CNT | RNR1 `0x13f4` raw→swab | `0x13f8` low16 swab | `(credit-16)&0xfff` | DQM global pushed 增量 |
|---|---:|---:|---|---|---:|---:|
| 最早 idle | 4088.89 | 6 | `06000000`→6 | `0x0ff6`=4086 | 6 | — |
| idle2 | 4257.35 | 138 | `8a000000`→138 | raw `00007a00`→122 | 138 | +300 |
| traffic1 | 4570.64 | 496 | `f0010000`→496 | raw `0000e001`→480 | 496 | +712 |
| traffic2 | 4649.59 | 598 | `56020000`→598 | raw `00004602`→582 | 598 | +195 |
| after | 4686.32 | 650 | `8a020000`→650 | raw `00007a02`→634 | 650 | +94 |

注：上表 `0x13f8` 的“low16 swab”列是 `swab16(raw & 0xffff)`，即 4086/122/480/582/634；它们分别 +16 回卷后等于 credit（6/138/496/598/650），即 `(credit-16) mod 4096`。【事实】恒等式 `swab16(raw&0xffff) == (credit-16) mod 4096` 在全部 5 个点成立。

- 【事实】stock 所有采样 `0x13f0=0`、`0x13fc=0`（`0x13fc` 是独立 `IMAGE_1_TASK_IDX`）；`DHD_MCAST_CREDIT_TABLE`（`0x13e0` 起 3 words）在 stock p112 为 raw `00000000 10000000 00000000` → logical 0/16/0（word2=16−16=0）。
- 【事实】stock q268 全程 `pushed==popped`、PDFIFO 空；credit 从 6 一路升到 650；DQM pushed 增量大（含其他队列/ping/ARP），credit 增量约为 pushed 增量的 0.44–0.55 倍，非严格 1:1。

## 2. 问题 1：VIQ28 CREDIT_CNT 谁递增？是否 BBH/RNR credit return？

### 2.1 寄存器/文档语义（事实）

- `port/rdpa-core/rdp_subsystem/XRDP_DSPTCHR_AG.c:1018-1033`（sha256 `99bead9f2eb6febfdff9f914c06819960c543a977af88adbb70631d559a1c3f5`）：`Q_INGRS_LIMITS.CREDIT_CNT`（bits20..31, 12bit, `ru_access_rw`）文档原文：
  > Holds the value of the accumulated credits. this is sent to the BBH/RNR. BBH disregards the value. RNR uses it to calculate the amount of available credits.
- 同文件 `:1038-1045`：`CHRNCY_CNT` 文档：BBH 每个 PD 发一个 coherency message，计数至少为 1 才允许 PD 转发给 RNR。
- 同文件 `:1133-1147`：`QUEUE_MAPPING_CRDT_CFG_TRGT_ADD` 文档：
  > Target address within the BB agent where the credit message should be written to. In case of RNR: 27:16 - Ram address; 31:28 - Task number to wakeup
  （实际 16bit 编码见 `rdp_drv_dis_reor.h:52`：`((ram_target_address >> 3) | (thread_num << 12))`；VIQ28 = `(0x13f0>>3)|(13<<12)=0xd27e`。）
- 同文件 `:3019-3033`：`WKUP_THRSHLD` 文档：当 guaranteed buffer 计数超过阈值且存在 pending wakeup request 时，dispatcher 会按预配置地址向对应 runner 发 wakeup message。
- 同文件 `:8121-8139`：`WAKEUP_CONTROL.WKUP_REQ` 每队列 1bit，是 RNR→dispatcher 的唤醒请求，消息发出后锁存直到 credits 超过阈值。
- 寄存器偏移：`XRDP_AG.h:16489` `Q_INGRS_LIMITS=0x300`，`:16569` `WKUP_REQ=0x770`，`:16572` `WKUP_THRSHLD=0x774`。
- host 初始化：`data_path_init.c:1389-1391` 只把所有 VIQ `credit_cnt` 写 0；`:1544-1551` 配置 VIQ28：target `0xd27e`、guaranteed=16、common_max=689、`coherency_en=0`、`bb_id=get_runner_idx(cpu_rx_runner_image)`；`rdp_drv_dis_reor.c:146-207`（sha256 `914ac432be3116b466577e1560049b5b1168e7b7698279a9dcf70abf74951473`）写 cngs、queue mapping、q_limits、coherency、fll，**不写 wakeup threshold**（`:161` TODO）。全仓没有 `ag_drv_dsptchr_wakeup_control_wkup_thrshld_set` 的调用者，故 `WKUP_THRSHLD` 依赖硬件复位值，stock/probe 相同。

【事实】p129b 实测：pre-enable credit=0 → post-dpi credit=16 → post-rx 后 stage3 credit=20 冻结。VIQ28 raw `0x014042b1` 拆位：credit=20, cmn=689, grntd=16。

### 2.2 谁递增？（结论与边界）

- 【事实】没有任何 host C 代码在运行期递增 `CREDIT_CNT`；唯一运行期写点是 `drv_dis_reor_queues_init()` 的清零，另有 shell `set`（测试用）。
- 【推断（高）】递增来自 **dispatcher 硬件/gateware 的 credit-return 消息处理路径**：每次 BBH/RNR 归还一个 credit（或每收到一个 RNR/BBH credit return 事件），dispatcher 硬件递增 `Q_INGRS_LIMITS.CREDIT_CNT`，并在满足 `WKUP_REQ`/阈值条件时向 `TRGT_ADD` 指定的 `0xd27e`（RNR task13 + SRAM 0x13f0）发送 credit/wakeup 消息，更新 RNR1 SRAM 的 credit 表。
- 【推断】credit 计数的源头是 **BBH/RNR 的 buffer 归还/credit return**，而不是 host 的 ring feed/recycle 直接写；但在本平台中，host 不提供/回收 buffer 的话 RNR 也没有可归还的 buffer，所以 host 的 ring 闭环（feed16 + recycle17/18 + ring0/3/4）是 credit 能持续增长的**必要条件**（虽然未必充分，见 §5 null 结果：p116/p130 已开 ring17/18 仍冻）。
- 【猜测】是否“每个成功处理的 PD 返还 1 个 credit”无法从日志精确验证：stock 采样区间含其他队列流量，credit 增量只有 DQM global pushed 增量的约一半；可能 (a) 仅部分队列/部分 PD 走 VIQ28 credit return；(b) credit 计数单位与 DQM token 不同；(c) credit 由 BBH 侧的 buffer 计数汇总而非逐包。
- 【事实】p87 曾手动 poke `0x13f4=0x100`（256）与 `0x13f8=0xF0`（240），两值保持 190s 不被改写；但当时 q268 已满、t13/t14 无新唤醒、trace 中 t13 total_cnt=0。因此 **p87 结果不能证明“credit 数值不是根因”**：当时固件根本没有运行/重写 credit 表，poke 后若 t13 没被调度也不会起效。p131 的 `exp_mode=2` 在写表后会显式 `CFG_CPU_WAKEUP(1,13)`，才是有效的信用阈值判别实验。

### 2.3 CREDIT_TABLE 三个 word 的语义（事实 + 推断 + 猜测）

- 【事实】表定义：`rdd_runner_defs_auto.h:337-341` `RDD_CPU_RX_COPY_DISPATCHER_CREDIT_TABLE_SIZE=3`；`rdd_data_structures_auto.h:3276-3289` `RDD_BYTES_4_DTS entry[3]`（无字段名）；dump 地址 `rdd_runner_reg_dump_addrs.c:670-679`；紧随 `0x13fc` 是 `IMAGE_1_TASK_IDX`（`:681-690`），不是 credit 表的一部分。
- 【事实】stock 5 个点 + p112 DHD mcast 表：word0 恒 0；word1 = dispatcher `CREDIT_CNT`；word2 低16 = `(word1 - 16) mod 4096`。
- 【推断（中-高）】word0 = coherency/保留字段（VIQ28 `coherency_en=0`、`CHRNCY_CNT=0`，故恒 0；DHD mcast 表也为 0，未反证）；word1 = dispatcher credit 累计值（12-bit 回卷）；word2 = 超出 guaranteed(16) 的可用 credit，或 dispatcher 同时下发的第二字段（`credit = word1 - guaranteed`）。
- 【猜测】如果 `coherency_en=1` 的 VIQ（如 VIQ0..15）对应 credit 表被观测，word0 可能是 `CHRNCY_CNT`；本任务未取得该表实测值，故仅为猜测。
- 【事实】p87 poke 后 word1/word2 未被改写：硬件只在 credit 事件发生时写表；t13 自身是否也写表无法由现有数据区分（若 t13 每次跑都会重写 word2=word1−16，则 t13 停摆时也不更新）。【推断】更可能是 dispatcher 直接写 3 个 word（一次 12B credit 消息），因为 host 从未写该表而 stock 的 word1/word2 始终与 dispatcher 寄存器一致。

### 2.4 共用 helper 0xD1C 是否 credit 返还？（事实 + 推断）

helper 字节码（image1，`port/xrdp/gen-src/rdp_subsystem/runner_fw_1.c`，sha256 `222720bc494c8ea2d049a22dc2491cd10c770762377f80ebb1bf54683dc686d4`，0xD1C..0xD58）：

```
0xD1C 0A09F806  AD59C000  B1400004  20800000  B0F00174  CC0782A3  AD59B800
0xD38 B143FFF4  840AA280  06008356  0xD58 A957980E  B1400004  20800000
0xD50 B0F00304  CC07A286  20000000
```

- 【事实】全 image1 只有此例程含 `B143FFF4`（按目前最强推断的 B1 编码，低16 `0xFFF4` 的 bits15..4=0xFFF，12-bit 立即数 0xFFF）以及结尾 `0x20000000`（疑似 RET）。
- 【事实】调用点：`0x10B0` 与 `0x1120`（t13 `07800347`）、`0x1454`（t1）、`0xD0C`（t10）、`0x15BC/0x160C`（GPON/direct）。
- 【事实】上下文：t1 的 R11=`0x0E001740`（PD FIFO + SRAM PD FIFO）、R12=`0x3000`（ring desc）、R14=`0x13D00400`；t10 的 R11=`0x17C0`；两者都没有 `0x13F0` 指针。只有 t13 的 R11 高16位=`0x13f0`。
- 【推断（高）】因此 `0xD1C` **不可能是“只操作 credit 表”的 credit 返还例程**；它应为跨消费者复用的通用例程（例如 12-bit 环索引回绕、描述符/credit 计数清理、buffer 释放记账等，参数由调用前寄存器传入）。
- 【猜测】`0xFFF` 很可能是 **4096 回绕掩码**（如 ring/credit 索引 `& 0xFFF`），与 `0x13f8=(credit-16) mod 4096` 的 12-bit 概念一致；但 `t1` 同样调用，说明它针对的是各消费者自己的 ring/credit 计数，而非 VIQ28 的 RNR credit 表。没有 ISA 前不能定论。

## 3. 问题 2：t13 blockA/B 到底等什么？

### 3.1 代码结构（事实）

- t13 入口 `0xD94`，主循环尾部 `0x110C 2400D947 WAIT→0xD94`（等下一次任务唤醒，来源为 t14 的 `C2062E02`（R12=`0xD9`=((13<<4)+9)）或 dispatcher credit target `0xd27e`）。
- blockA `0x1060..0x1088`：
  `B1100004 32A5C026 32D5C045 B0F07124 12053404 06800423(→0x108C) 82A6A020 8AA53E09 24010647(WAIT→0x1064) CC07800D FC`
- blockB `0x10D8..0x10F8`：
  `3285C026 32A5C045 B0907124 12042804 06800440(→0x1100) 82852020 8A843E09 24010D87(WAIT→0x10D8) CC04800D FC`
- 两段完全平行：先 2 条 `32??C0xx` 比较/测试，随后立即数 `0x712`（1810，疑超时/spin 计数），条件分支到成功路径；失败路径成对 `82??2020`/`8A??3E09` 后执行 `WAIT`，被唤醒后回到本段起点重试。成功：blockA 跳 `0x108C` 处理并最终 `0x10B4` 进 blockB；blockB 成功后 `0x1100→0xD94` 或失败 `0x1104..0x110C` 走 `WAIT→0xD94`。
- 【事实】image2 `CPU_TX_EGRESS`（t3, 入口 `0xA24`，上下文持有 credit table `0x21F0`）具有同构的等待块：`0xE3C..0xEF4`（`33254026 33654045 96B48201 12095828 34040002 AD34A400 ... 失败 82CB2020/8B663E09 ... WAIT 0xEE8→0xE3C`，主 WAIT `0xEF4→0xA24`）。
- 【事实】t13 上下文只有 4 个显式表指针：`R11=0x13F01480`（high: credit table `0x13F0`，low: PD FIFO `0x1480`）、`R14=0x13D00400`（high: PSRAM_GET_NEXT_SCRATCHPAD `0x13D0`，low: CPU_RX_SCRATCHPAD `0x0400`）、`R12=0`、`R16=0x0D940000`（入口标签）。t13 **没有** ring descriptor/feed ring/host buffer 地址寄存器（t1 才有 `R12=0x3000`；t12 才有 `R8=0xE00`）。
- 【推断】blockA/B 是“资源尚未就绪就睡眠，事件到来后重查”的闸门，且所用资源必须在 t13 的 4 个显式表 + 代码内可编码的 SRAM 表范围内。

### 3.2 blockA/B 可能等待的对象（按可能性排序）

1. **PSRAM/复制路径事件（最高疑）**：q268 为 `CPU_RX_COPY_NORMAL`，`copy_dec_profile=QM_COPY_DEC_PROFILE_HIGH(1)` 且 `ddr_copy_disable=1`（`data_path_init.c:2085-2096`），即不走 QM 直接 DDR copy，而由 RNR t13 做 copy。`CPU_RX_PSRAM_GET_NEXT_SCRATCHPAD`（`0x13D0`）与 `CPU_RX_SCRATCHPAD`（`0x0400`，64×8B）正是 t13 的 R14 两张表。若 t13 写命令/描述符到 `0x400` 或 `0x13d0` 后等 PSRAM 引擎完成/回写，而 PSRAM 相关路径未就绪（SBPM/PSRAM buffer 未分配、PSRAM DMA/coherency 配置、PSRAM 控制器初始化不完整），blockA/B 的内部 WAIT 将永远等不到事件。
   - 反证/限制：p116/p130 已确认 PSRAM clock gate AG VA 写入 `0xc801` 并回读成功仍冻结（`t13-resource-deep.md` 已排除 clock gate）；SBPM `INIT_FREE_LIST/RDY/UG_MAP_HIGH` 健康（`sbpm-copy-analysis.md`）；stock 空闲与 probe 空闲 `0x13d0` 都是 0，因此“0x13d0=0”本身不区分故障。
2. **dispatcher credit/coherency 阈值事件（次高）**：t13 持有 `0x13F0` credit 表；`WKUP_REQ`/`WKUP_THRSHLD` 文档表明 dispatcher 在 credit 过阈值且有 RNR wakeup 请求时向 task13 发 wakeup message。若 t13 在 blockA/B 里等某个 credit 阈值/coherency 事件，而 VIQ28 的 `wakeup_thrs` 软件未写（`rdp_drv_dis_reor.c:161` TODO，实际依赖硬件复位值，stock/probe 相同），或 RNR 从未发 `WKUP_REQ`（因为上一条 PD 未完成、PDFIFO 满），就会互锁。
   - 限制：stock 与 probe 的 VIQ28 静态配置（0xd27e/689/16/coh 0）完全相同，不能解释 stock 正常而 probe 异常；且 `0x13f4` 是 dispatcher 写、t13 读，不能单凭数值 20 判死。
3. **PD FIFO 槽位/描述符释放（中）**：t13 的 R11 低16位指向 `0x1480`；正在处理的 2 条 PD 若必须等某个“已提交/已释放”标志（例如 `copy_pd` 的 word1..3 由硬件/DMA 回写），但 DMA 没完成，也会卡在 blockA/B。p96 清 PD VALID 不恢复，说明问题可能在 t13 已取走的在途 PD/描述符，而不只是 FIFO 里的 2 条。
4. **host buffer / feed ring（较低，作为独立首卡）**：t13 上下文没有 feed ring/ring0 地址，无法直接读 host ring 描述符；host buffer 只能通过 PD 中的 buffer_number/PSRAM 元数据间接引用。p116/p130 已开 ring17/18 + feed/recycle 仍冻（`port/xrdp/analysis/t13-resource-review.md` 称缺 recycle 非首卡），因此**缺 recycle 不是首卡**，但持续运行必须有它。

### 3.3 为什么“消费若干 PD 后卡住”及冻结闭环（事实 + 推断）

- 【事实】不同 probe 日志的消费数不同：p118 post-lport `upd8=0xc06`（t14 消费 6 个 update entry）且 q268 DQM popped=8；p129b stage3 popped=25、upd8=0xe07（t14 消费 7 个 update entry）；p130 popped=26、t14 update FIFO 7/7 空。差别来自启动阶段 host 流量/时间窗，不是固定“5 个”。
- 【事实】`qm-cm-analysis`/p118 解释：PDFIFO 每队列 2 槽（`pd_fifo_size=qm_pd_fifo_size_2=0`），q268 一旦 2 条 pending（VALID=1）即满；QM 不再 pop q268 的新包，也就不再写 update FIFO（`QM_RUNNER_GRP_RNR_CONFIG.RNR_TASK` 文档：写 update FIFO 时唤醒 task14）。t14 无新 entry 后停在 `WAIT→0xD5C`；t13 的主唤醒源（t14 的 `C2062E02` R12=0xD9、dispatcher credit target 0xd27e）不再产生，于是 t13 永久停在 `WAIT`。
- 【推断】因此“0x13f4 冻结 20”与“0x13d0/0x400 全 0”都是停摆后的静止快照：t13 停 → 没有新 PD 完成 → dispatcher 收不到 credit return/没有新 credit 事件 → 0x13f4 不再增加；不是因为 20 小于阈值才不跑。反证：p129b stage3 在 credit=20 时 q268 popped 已经到 25，说明 t13 并不是“credit 到 20 就必然不能用”；stock 最早采样 credit=6 时系统仍能正常排空队列。

## 4. 问题 3：stock `0x13f4` 动态与 host feed/recycle/ring 的因果

### 4.1 事实链

- stock 的运行期链路：host 通过 `rdp_cpu_fill_feed_ring()` 向 feed ring16 补充 host buffer（`rdp_cpu_ring.c:1113-1147`、`rdp_cpu_ring_inline.h:545-636`）；RX→BBH→dispatcher→QM→t13/t1/TX 等完整路径产生 PD 与 buffer 归还；stock 的 q268 每次采样 `pushed==popped`（`stock-copycredit-traffic.txt:46-62`），VIQ28 credit 单调增长 6→650（中间有 ping/ARP 流量），同时 RNR1 `0x13f4/0x13f8` 同步。
- stock 与 probe 的 host 代码在 CPU_RX_COPY 表/SRAM 初值上无差异：`drv_rnr_mem_init()` 对每个 RNR core 清零 `RNR_MEM[0..0x3fff]` 与 `RNR_CNTXT[0..0x7ff]`（`rdp_drv_rnr.c:118-136`），随后 `rdd_data_structures_init()` 按 `image_1_context_set()` 在 pre-enable 窗口写 t13/t14 context（`rdd_init.c:440-588`，stock 二进制同样有这段，见 `rnr-context.md`）；host 不写 `0x13f0/0x13f4/0x13f8/0x13d0/0x400/0x1480/0x16c0` 等表（`t13-wait-host-side.md` 全仓搜索无 accessor）；SBPM/PSRAM/SBPM 阈值初始化 stock 与 probe 相同（`data_path_init.c:761-794`，`rdp_platform.h:55-59`）。
- stock 多出的 host 初始化（`stock-host-extra.md`/`stock-host-extra-copy.md`）：`cpu_post_init_ex(rdpa_cpu_ex.c:1813)`、`cpu_attr_int_connect_write(:614)`→`cpu_rxq_feed_and_recycle_rings_init(:507-611)`、`system_post_init_ex(rdpa_system_ex.c:270-318)`、ring17/18、feed/recycle kthread、feed16 IRQ 使能（IER bit3/4/17/18）。但 probe 在 p116/p130 已通过参数打开 ring17/18+feed/recycle，仍冻；说明缺的若在 host 侧，不是“有没有 ring”，而可能是 **recycle/feed 的实际环地址/描述符与 RNR/RX copy 的匹配、或某个 post_init 写表/中断配置**。

### 4.2 因果假设（按优先级）

- **H1（最可能，下游效应）**：`0x13f4` 增加是 t13 持续成功复制/交付 PD 的结果，而不是启动复制的前置条件。probe 的 t13 卡在内部 WAIT/PSRAM 事件后 credit 停止增长；stock 因为完整初始化使 t13 持续运行，credit 随流量增长。支持：probe stage3 在 credit=20 时已处理 25 个 PD；stock 在 credit=6 时也正常排空；credit 停滞与 popped 冻结同时发生。
- **H2（次可能，PSRAM buffer/copy 路径缺失）**：host 少做的不是表初值，而是让 PSRAM copy 引擎/DMA/coherency 工作的某个 post_init 或依赖（例如 `rdp_system_post_init_ex`/`rdp_cpu_post_init_ex` 中某个对 PSRAM/SBPM/BBH/RNR DMA 的配置，或 ring17/18 与 q268 copy 的关联）。证据方向：q268 是 `CPU_RX_COPY_NORMAL` 且 `ddr_copy_disable=1`，强制走 PSRAM copy；t13 的显式表集中在 PSRAM scratchpad/command（`0x400`,`0x13d0`）与 credit（`0x13f0`）；p116 只排除了 clock gate，未验证 PSRAM DMA/PSRAM buffer 实际分配成功。
- **H3（低，纯 credit 阈值）**：`0x13f4=20` 卡在某个阈值以下，导致 t13 不发下一批。反证：stock 起点 6<20 仍正常；p87 手动改 256/240 无效（但 p87 未显式唤醒 t13，不能完全排除）；p131 exp_mode=2 将直接验证。
- **H4（低，QM 配置/redirect）**：已排除 —— q268 QM/DQM/group8 静态配置与 stock 相同；p130 `cpu_redirect_mode=2` 也不改变 q268 结果。

## 5. 问题 4：p131 可上板最小实验（只用现有参数）

> p131 探针源码版本 `m3-2026-12-25-p131`（`port/xrdp/xrdp_m3_probe_main.c:93`，sha256 `c2b8257fbe4b36801f83b0dccf93e8db4ecada82b151d4266c403890db1ceb8f`；ko sha256 `7809c988b2954591e74cdd49ad3f6927d4a2a4983a051c23a329af9f20e7f19d`）。p131 已有 `exp_mode` 1/2/3、`exp_auto`、`rnr_trace_run/auto`、`sample_*` 参数，无需新补丁即可完成以下判别。

### E0（必做，只读基线，约 30s）：credit 镜像 + 冻结快照

- 加载参数：`stage=3 enable_writes=1 diag=1 diag_ms=2000 rnr_trace_ms=300 recycle_rings=1 feed_entries=16384 ring34=1 clk_gate_off=1`（沿用 p130 实测可启动组合即可）。
- 观察：`xrdp-m3: DIAG ... VIQ28 credit compare: AG credit=... | RNR1 0x13f4_raw=... swab32=... | 0x13f8_raw=... low16_swab16=... expected=(credit-16)&0xfff=... match=...`（`xrdp_m3_probe_main.c:5512-5539`），以及 `copystate[stage3]` 中 q268 PDFIFO/upd8/copy_pd/0x13f0/0x13d0/0x400/0x1678。
- 期望（验证基线）：credit 冻结值 = 20 或 16 + 少量；`match=1`；q268 PDFIFO 2 entries VALID=1；`0x16c0` 全0；`0x13d0`=0；`0x400`=0。若 `match=0`，先查写表/读表字节序问题再谈其他。

### E1（最高优先级，只读）：流量窗口 t13/t14 trace

- 参数：在 E0 基础上加 `rnr_trace_ms=300 rnr_trace_mode=1 rnr_trace_task=13 rnr_trace_wakeup_log=1 rnr_trace_auto=1 rnr_trace_auto_delay_ms=3000`（`xrdp_m3_probe_main.c:309-342, 6864-6903`），并在 stage3 完成后持续发 host ARP/ICMP 2–3s（保证 q268 有流量）。
- 备选：加载后用 sysfs `echo 13 > /sys/module/*/parameters/rnr_trace_run`（或 `14`）在流量中手动触发（`:6798-6862`）。
- 判读：
  - 若 `rnrtrace buffer ... no valid entries` / t13 计数为 0（与 p104 all-task 一致）→ t13 根本没有被调度，最可能是停在 WAIT；结合 `wakeup_log=1` 看是否记录了唤醒事件。
  - 若出现 t13 事件，记录 `pc`：`0x1064` 附近=blockA 循环；`0x10D8` 附近=blockB；`0xD94..0x1058`=主处理体；`0x110C`=主 WAIT。若 PC 长时间停在某个内部 WAIT 的恢复点（`0x1064`/`0x10D8`），则 blockA/B 等待事件就是首卡。
  - 若 t14 有事件、t13 无事件 → 偏向 t13 自身等待/未被 `C2062E02` 唤醒；若 t14 也无事件 → 检查 QM 是否真的在写 update FIFO（需先让 q268 有 pending）。

### E2（功能判别，写操作：仅 RNR wakeup）：手动唤醒 t14→t13

- 参数：`exp_mode=1 exp_auto=1 exp_auto_delay_ms=1000 exp_poll_ms=500 exp_timeout_ms=30000 exp_gap_ms=200 exp_observe_ms=3000 exp_force=0`（`:345-367, 5801-5870`）。`exp_auto` 会先等 q268 pending，再执行 `CFG_CPU_WAKEUP(1,14)`（t14）→200ms→`CFG_CPU_WAKEUP(1,13)`（t13），前后各打印 `exp[before/after]`（q268/pend、0x13f0/4/8/fc、AG_viq28、rnr1 pcs/pc/thr/wake）。
- 期望与判读：
  - 若 t13/t14 只是缺软件唤醒：唤醒后 q268 popped 增加（至少 2 个 pending 被消费）、PDFIFO 空出、credit 增加、`exp[after]` 的 rnr1_pc/psts 显示线程 13/14 活动 → 说明 t13 代码可运行，根因在唤醒链/上游事件（QM update FIFO 因 PDFIFO 满而不再写）。
  - 若仍无变化且 trace 仍无 t13 → t13 被内部 WAIT 卡死或硬件门控（PSRAM/DMA/credit）未满足，不是单纯缺 wakeup。注意 p92 曾直接写 `CFG_CPU_WAKEUP=13/14` 无效，需用 p131 的完整环境（ring17/18/feed/clk_gate 全开）复核，并同时看 trace。

### E3（判别 credit 阈值假设）：写 credit 表 256/240 再唤醒 t13

- 参数：`exp_mode=2 exp_auto=1`（其余同 E2）。`xrdp_m3_exp_do()`（`:5843-5865`）会把 `0x13f4` 写成大端 `0x100`（256）、`0x13f8` 写成大端低16 `0xF0`（240），打印 old/new/readback 后 `CFG_CPU_WAKEUP(1,13)`。
- 判读：
  - 若 q268 开始排空且 `0x13f4` 被硬件继续改写/增长 → credit 阈值是闸门（H3 成立）。
  - 若写入成功但无任何变化 → H3 基本排除（与 H1/H2 一致）；随后跑 E4 做零值对照。
- 备选 E4（负对照）：`exp_mode=3` 写 0/0 后唤醒；预期无变化，用于排除写表本身副作用。

### E5（只读采样，抓阻塞瞬间）：1ms sampler

- 参数：`sample_dur_ms=30000 sample_interval_ms=1 sample_max_lines=500`（`:325-334, 5541-5742`）在 stage3 完成后、持续 ARP/ICMP 流量期间运行。它会采样 `0x1678/0x13d0/0x13f0/0x400..43f/q268 PDFIFO/rnr1 pc,psts/VIQ28` 并只打印发生变化/关键行。
- 判读：若 `0x400` 或 `0x13d0` 在流量期间从 0 变成非 0 后不再归零（卡在某个 PSRAM 命令/描述符中间态），直接支持 H2/blockA-B 等 PSRAM 事件；若它们在流量期间始终为 0，说明 t13 根本没进入写 scratchpad 的步骤（更早停在 blockA 或未调度）。

### E6（若 E1–E5 仍阴性，最小补丁建议，先请 lead 评估）

1. **首选最小补丁（只读，不改控制流）**：在 p131 的 `xrdp_m3_copystate()` 增加对 `0x1678`（CPU_RX_COPY_LOCAL_SCRATCH，2×8B）、`0x15f0`（CPU_RX_LOCAL_SCRATCH，4×8B）、`0x146c`（feed interrupt threshold）和 `0x1740`（image1 PD FIFO）的同步打印（`xrdp_m3_probe_main.c:6037` 附近已有读取框架，只加 readl 即可），用于对比 stock 与 probe 这些“代码内间接访问”表的动态值。
2. **第二补丁（判别内部事件）**：在 `xrdp_m3_exp_do()` 增加 mode 4：写 `0x13d0`/`0x400` 前先记录其原始值，尝试只清除 `copy_pd[2]` 的 VALID（与 p96 相同）并连续 3 次 `CFG_CPU_WAKEUP(1,14)/(1,13)`，观察 QM 是否重新 pop；若仍不恢复，说明卡点在 in-flight PD/DMA，而非 PDFIFO 槽位。**注意：此为写操作，需 lead 确认风险，不建议首次上板就跑。**
3. **第三补丁（stock 对照，非 probe）**：在 stock 全量栈的 `rdpa_core_probe.ko`（当前 build_dir modified stock `375bbed7...`）中于 `rdp_block_enable()` 之后只读打印 RNR1 `pc_sts/wake/cfg_profiling_sts` 与 RNR_MEM `0x13f0/0x13d0/0x400/0x1678`（类似 `bgw-txd_summary`，`rdpa_cpu_ex.c:1290-1400`），在流量窗口采 5–10 点，与 probe 的 E0/E5 逐字段对比；不要用 `misc mr` 访问物理地址。

## 6. 结论与未决

### 6.1 已确认（事实）

- VIQ28 credit 配置 target=`0xd27e`（RNR1 task13 + SRAM 0x13f0），guaranteed=16，common_max=689，coherency_en=0；host 只在 init 清零 credit，不负责递增。
- stock `0x13f4`（swab32）=VIQ28 `CREDIT_CNT`，`0x13f8` low16（swab16）=`(credit-16)&0xfff`，`0x13f0=0`，`0x13fc=0`；probe 冻结在 credit=20 / word2=4。
- t13 blockA/B 是两个平行闸门（`0x1064`/`0x10D8`），失败路径 `82..2020`+`8A..3E09`+`WAIT`，成功路径分别到 `0x108C`/`0x1100→0xD94`；立即数 `0x712`。
- t13 上下文只有 `0x13F0/0x13D0/0x0400/0x1480` 四张显式表；helper `0xD1C` 被 t1/t10/t13 共用，而 t1/t10 没有 credit 表指针。
- p116/p130 已排除 PSRAM clock gate 写入失败；p130 已确认 `cpu_redirect_mode=FLOW` 不影响 q268 冻结；probe 的 TX/tx_test 正常。

### 6.2 仍属推断/未决（需上板/ISA/补丁）

- 【未决】t13 到底是停在 blockA（`0x1064`）、blockB（`0x10D8`），还是更早的主处理体/主 WAIT（`0x110C` 或 `0xD94` 之后）？现有 trace 只在空闲窗口采到 t3，没有 t13 流量窗口 PC；E1 是最直接的判别。
- 【未决】`0x13f0` word0 是否确实为 coherency count（需观测 coherency_en=1 的 VIQ 对应表，或 ISA）；word2 是 dispatcher 直接写还是 t13 计算写，未证明。
- 【未决】stock `CREDIT_CNT` 的精确增量规则（每 PD/每 buffer/每若干 PD）与 host feed/recycle 的精确因果；目前只有强相关（stock 排空时 credit 随流量增长，probe 停摆时 credit 冻结）。
- 【未决】probe 缺的究竟是 PSRAM copy/DMA/coherency 路径的哪一步，还是 host post_init 的哪一项（ring 已开仍冻，指向更底层的 PSRAM/DMA 或 dispatcher coherency，而非单纯 ring 缺失）。
- 【未决】`t13` 的 blockA/B 所读硬件寄存器/内存的确切地址，受限于没有 Broadcom RNR ISA/反汇编器；需要更多字节码模式或 Broadcom 内部文档。

## 7. 附：文件/哈希清单

| 文件 | sha256 |
|---|---|
| `port/rdpa-core/rdp_subsystem/data_path_init.c` | `8d8f4c22e0afa116d3824fa4394b494d1b52f95c3f6c02789bf49405225cb147` |
| `port/rdpa-core/rdp_subsystem/rdp_drv_dis_reor.c` | `914ac432be3116b466577e1560049b5b1168e7b7698279a9dcf70abf74951473` |
| `port/rdpa-core/rdp_subsystem/XRDP_DSPTCHR_AG.c` | `99bead9f2eb6febfdff9f914c06819960c543a977af88adbb70631d559a1c3f5` |
| `port/rdpa-core/rdp_subsystem/XRDP_QM_AG.c` | `09f424bb87368531dba44e3409a744ff3ce7c242a88ca575454d93aaf9b00eee` |
| `port/rdpa-core/rdp_subsystem/rdp_drv_dis_reor.h` | `d3f4710377f19b26bc581095fae02d0b15a3047ddf3b485173ae904af1c422ae` |
| `port/rdpa-core/rdd/rdd_init.c` | `9ec483f4e45230be4f0a3c8867c43b428d3fbc354583b04a37b430a907effa08` |
| `port/xrdp/gen-src/rdp_subsystem/runner_fw_1.c` | `222720bc494c8ea2d049a22dc2491cd10c770762377f80ebb1bf54683dc686d4` |
| `port/xrdp/xrdp_m3_probe_main.c` | `c2b8257fbe4b36801f83b0dccf93e8db4ecada82b151d4266c403890db1ceb8f` |
| `port/owrt-test/logs/stock-copycredit-traffic.txt` | `daca5f4b5b38a46098ebb86880ae97876ba6f6df5ce6909c48c9980762e9d9c0` |
| `port/owrt-test/logs/p129b-insmod-console.txt` | `412ddd8307777ed608c11b596027528475c8782decce028ee461841c27ff5ed7` |
| `port/owrt-test/logs/p129b-summary.txt` | `2322eb46479510c5bd1909fd051f813166f8c68b7d96cba765bba89ed5c896da` |
| `port/owrt-test/logs/p130-insmod-console.txt` | `7beb96daf3d345f97c7a2e9641f12ff2fb23452d5dddf41d0fef5dfed2e45df6` |
| `port/owrt-test/logs/p130-late-irq-console.txt` | `79824568a9df40ad552c6e53c7104b7fe438da83a4cac91fa61fbcf809cdc953` |
| `port/owrt-test/logs/p130-diag-late-raw-console.txt` | `c99687b5920339f45cb6566a0c32cee9948d61354c1bddc3bb6500a1db00e3c1` |
| `port/xrdp/analysis/t13-wait-decode.md` | `deb54a6e85adb70cfef57f4c60e5c022cec3f7e78c2693d7b50facfa2ea0249a` |
| `port/xrdp/analysis/t13-wait-host-side.md` | `92a67b1a0ddd29e0c82a02dca0b456f852f118dab9da52b4c3166eda123b7abf` |
| `port/xrdp/analysis/t13-resource-review.md` | `80d9d1e3a204a92064f012f6f316c1703204975d463df671b2f98afb9ee68feb` |
| `port/xrdp/analysis/t13-resource-deep.md` | `7ae2e32608c2368a799d680c5282424feb0dac718f9787a278e4652979a8ba10` |

（注：上表 `0x13f8` 的 idle2 raw 以 `stock-copycredit-traffic.txt:31` 原文 `00007a00` 为准；`0000f60f` 为最早 idle 原文。）
