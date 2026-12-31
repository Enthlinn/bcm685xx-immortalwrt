# rnr-fw-copy: BGW320 M3 有线 XRDP q268 / t13 / t14 停摆离线分析

任务：M7 有线 XRDP 调试（只读离线分析，未接触板子/串口/TFTP，未修改源码/未构建烧写）。
日期：2026-12-24。分析对象：`/home/enthlinn/BGW320`。

## 0. 结论摘要（事实 / 推断分开）

**事实（有源码或日志直接证据）**

1. `q268` 的 QM 静态配置、DQM 配置、group8 配置、t13/t14 上下文、VIQ28 配置在 probe 与 stock 相同；probe 已执行 `data_path_init()`、`rdd_data_structures_init()`、SBPM init、RNR microcode load、DMA cfg、PSRAM clock gate（`port/xrdp/analysis/stock-host-extra-copy.md` §2、§4；`port/xrdp/analysis/qm-cm-analysis.md`）。
2. probe 的 `q268` 在 **stage3 init 完成、尚未发 host ARP 之前** 就已经处于 `PDFIFO_PTR=0x901`（WR=1，RD=9，按 4-bit 半字指针解释为 2 个 16B PD pending），同时 `UPDATE_FIFO_PTR[8]=0xa05`（WR=5，RD=5），`copy_pd[2]/[3]` VALID=1 冻结（`port/owrt-test/logs/p100-m3-start-key.txt:30-49`，`p104-summary` baseline）。stock 空闲时 q268 `PDFIFO_PTR` 为 `0x808`（`p105`）或 `0x101`（`p112`），没有 pending（`p105` post=0，`p112` post=0）。⇒ **t13 在 init 阶段就已经只消费了 5 个 PD 后停住，而不是等 host ARP 之后才坏。**
3. RNR core1 的调度器是活的：stage4 all-task trace 在 2 秒 ARP storm 内记录到 127 次 task=3（PC=0x1888，t3 等待/唤醒循环）和 1 次 task=7；t13/t14 的 per-task trace `total_cnt=0`、buffer 全 `0xffffffff`；pcsample 也显示 `threads[13]=threads[14]=0`、`threads[3]≈97%`（`p104-trace-all.txt`、`p104-trace-t13.txt`、`p104-trace-t14.txt`、`p97-summary`）。⇒ **t13/t14 在观测窗口内从未被 RNR scheduler 调度。**
4. `R16` 中的 `0xD94/0xD5C` 是 image_1 **代码入口偏移标签**（`port/xrdp/gen-src/rdd/rdd_runner_1_labels.h:32-35`），不是 MMIO 事件寄存器，也不是 RAM 数据变量；`0xD94`/`0xD5C` 处就是固件指令（`port/xrdp/gen-src/rdp_subsystem/runner_fw_1.c` 的 `fw_binary_1[0xD94/4]`、`[0xD5C/4]`）。
5. host 写 `RNR1 CFG_CPU_WAKEUP(0x82281004)=13/14` 可回读 `0xd/0xe` 并保持 >2s，但 q268 popped、PD、VIQ28 credit 完全不变（p92/p94）；因此 **仅写 CPU_WAKEUP 不能使 t13/t14 恢复执行**（或者 t13/t14 卡在普通 wait 之外/被等待条件阻塞，见 §2/§3）。
6. stock host 源码/二进制 **不写** `0x400/0x13d0/0x13f0/0x1480/0x16c0/0x1678` 内容，不建 PSRAM pool/free-list，不调 `drv_sbpm_default_val_init`，不写 DQM token（`stock-host-extra-copy.md` §2、§3、§5；`host-init-diff.md`）。这些不是 probe 漏掉的 host 静态初始化。
7. stock 相对 probe 多出的 host 路径主要是 **CPU 对象/host buffer 生命周期**：`cpu_post_init_ex()`、`cpu_attr_int_connect_write()` → `cpu_rxq_feed_and_recycle_rings_init()`（ring16/17/18 + feed/recycle kthread）、`_rdpa_feed_thread_handler()` → `rdp_cpu_fill_feed_ring()`、ring3/4 与 TC→RXQ 映射、`system_post_init_ex()` 的 reason→TC/clock gate 等（`stock-host-extra-copy.md` §5）。probe 默认 `recycle_rings=0`，只建 feed16 + ring0，不调用 `rdp_cpu_fill_feed_ring`。

**推断（尚无直接 ISA/运行时证据，报告中标为“推断”）**

- t14 被 QM group8（`rnr_task=14`）在写 update FIFO 时唤醒；t14 消费 `0x16c0` 后通过 `R12=((13<<4)+9)=0xD9` 软件唤醒 t13（由 t14 固件模板和 t2/t11 同模板强推断）。
- t13 除了被 t14 唤醒，还可被 dispatcher VIQ28 的 credit 消息硬件唤醒（target `0xd27e` = `(0x13f0>>3)|(13<<12)`，写入 RNR SRAM `0x13f0` 并 wake task13）。
- t13 在内部 wait `0x1064`/`0x10D8` 之一等待某个资源/状态（最可能是 PSRAM 空闲链/PSRAM buffer 或 host buffer/credit），等待期间不清 PDFIFO VALID、不推进 RD；PDFIFO 2 槽满 → QM 不再 pop q268 → DQM pushed/popped 冻结、q268 满丢包 → QM 不再写 update FIFO → t14 不再被唤醒 → 形成闭环死锁。
- 缺失的 host buffer 回收闭环（ring17/18 + feed/recycle kthread + `rdp_cpu_fill_feed_ring`）是最可能让 t13 拿不到/还不回 buffer 或 credit 的原因；PSRAM clock gate/窗口别名问题（p112 观测矛盾）是第二候选，必须优先实测排除。

---

## 1. 关键对象与 sha256

| 文件 | sha256 |
|---|---|
| `port/xrdp/gen-src/rdp_subsystem/runner_fw_1.c` | `222720bc494c8ea2d049a22dc2491cd10c770762377f80ebb1bf54683dc686d4` |
| `port/xrdp/gen-src/rdd/rdd_init.c` | `9ec483f4e45230be4f0a3c8867c43b428d3fbc354583b04a37b430a907effa08` |
| `port/xrdp/gen-src/rdd/rdd_cpu_rx.c` | `c84bfbe5d2e6bdb2d2a44103b9eeabe7128ff83e212053998c2e979ab05b37be` |
| `port/rdpa-core/rdp_subsystem/data_path_init.c` | `8d8f4c22e0afa116d3824fa4394b494d1b52f95c3f6c02789bf49405225cb147` |
| `port/rdpa-core/rdp_subsystem/rdp_drv_rnr.c` | `283733cbd7d92eedde31c705673a28e51de02d400a8798194dea193f3a83e7c5` |
| `port/rdpa-core/rdp_subsystem/rdp_drv_psram.c` | `3346a96e6394c1dbb307cafe48452652628439822c2d1d38a500b34db774696c` |
| `port/xrdp/xrdp_m3_probe_main.c` | `4674db4be7230849298a9647eb7a9dc1f79084c7047e9b275f1cb33a0cb34a14` |
| `port/owrt-test/logs/p112-img1-diff.txt` | `28310d345e95295c35d28d7f20401913b534b8f69e387e7c8bc1e99361d3c1a5` |
| `port/owrt-test/logs/stock-copycredit-traffic.txt` | `daca5f4b5b38a46098ebb86880ae97876ba6f6df5ce6909c48c9980762e9d9c0` |

其他既有证据文件（sha256 见各自报告/日志）：stock `rdpa_core_probe.ko` `375bbed7267e0a8bb788b1ede7e721cb8545f013c84bee864ecb89765bd2722d`；stock `rdpa_gpl_probe.ko` `0c6268f7f31212ac1277a1deb4700ea726f8f1adf359d93de6489cf610192bcf`；stock `bcm_enet_probe.ko` `4de6c120878e465f3f01f18b7b8455f495fcc345a51e4e812007c770c74e30f2`；p104 trace 文件 sha256：t13 `091a7792fb942cbdde18b54561ffb4dbaca0807e4cbc2efbb3224ba4edf4d820`，t14 `078b52b55fe63182a3e4ffbe15ad8802a9c0a706b226a077c170a88dfbe97a99`，all `734530e7877365699be98b91951b95be9cace6e28caed0a9d5ba61167a70403d`。

固件布局：`fw_binary_1[]` 在 `port/xrdp/gen-src/rdp_subsystem/runner_fw_1.c:34`，8192 words；数组下标 = byte address/4（例如 t13 入口 0xD94 = `fw_binary_1[0xD94/4]`）。RNR 32-bit big-endian 指令；无公开 ISA/模拟器/反汇编器（已搜索 vendor、SDK、CFE 参考，均无）。

---

## 2. Q1：t13/t14 被谁、按什么条件唤醒

### 2.1 上下文寄存器与 `0xD94/0xD5C` 的真实身份

`port/xrdp/gen-src/rdd/rdd_init.c:495-590`（image_1_context_set）与 `port/rdpa-core/rdd/rdd_init.c:569-580` 相同：

- t13 `CPU_RX_COPY_FIFO_READ`（thread 13）：
  - `R16 = ADDRESS_OF(image_1, cpu_rx_copy_wakeup_request) << 16 = 0xD94 << 16`
  - `R14 = 0x400 | (0x13D0 << 16)`（低半字 CPU_RX_SCRATCHPAD，高半字 PSRAM_GET_NEXT_SCRATCHPAD）
  - `R12 = 0`
  - `R11 = 0x1480 | (0x13F0 << 16)`（低半字 COPY_PD_FIFO_TABLE，高半字 COPY_DISPATCHER_CREDIT_TABLE）
- t14 `CPU_RX_COPY_UPDATE_FIFO_READ`（thread 14）：
  - `R16 = 0xD5C << 16`
  - `R12 = ((13 << 4) + 9) = 0xD9`
  - `R11 = 0x16C0`（COPY_UPDATE_FIFO_TABLE）
- `rdd_runner_1_labels.h:32-35`：`image_1_cpu_rx_copy_wakeup_request=0xD94`、`image_1_cpu_rx_copy_update_fifo_wakeup_request=0xD5C`；`rdd_runner_tasks_auto.c:40` 的 image1 task 表第 13/14 项为 `CPU_IF_1_CPU_RX_COPY`、`CPU_IF_1_CPU_RX_COPY_UPDATE_FIFO`。

**结论（事实）**：`0xD94/0xD5C` 是 ACE 编译器生成的 runner image1 代码入口/唤醒恢复标签（label），放在 `R16` 高 16 位作为线程入口；它既不是 MMIO 事件寄存器，也不是可读写的 RAM 变量。`0xD94`/`0xD5C` 处就是指令（见 §3.2/§3.3）。wait 指令 `0x2400d947`/`0x2400d5c7` 的目标也是入口（`(w & 0x00fffff0) >> 4`，低 nibble=7），与“等待被唤醒后从入口继续”一致（推断）。

### 2.2 唤醒路径 A：QM group8 → t14

`port/rdpa-core/rdp_subsystem/data_path_init.c:2240-2264`（非 G9991 分支，CPU_RX_COPY group 8）：

- `start_queue=QM_QUEUE_CPU_RX_COPY_EXCLUSIVE(267)`，`end_queue=QM_QUEUE_CPU_RX_COPY_NORMAL(268)`
- `pd_fifo_base=0x1480 >> 3`，`pd_fifo_size=2`（`qm_pd_fifo_size_2` → 每队列 2 个 16B PD，`rdp_drv_qm.h:149-154`）
- `upd_fifo_base=0x16C0 >> 3`，`upd_fifo_size=8`
- `rnr_bb_id=get_runner_idx(cpu_rx_runner_image)`，`rnr_task=14`，`rnr_enable=1`
- 实机 QM group8 寄存器：`port/owrt-test/logs` p96/p110/p104 读到 `0x82100000+...` group8 raw `00010e01`（enable=1，rnr_bb_id=1，rnr_task=14）、qcfg `010c010b`、`pd_fifo_base=0x00001480`、`upd_fifo_base=0x000016c0`（`qm-cm-analysis.md`；`stock-host-extra-copy.md` §4）。

机制：QM 在 q267/q268 有 PD 需要交给 RNR 时，将 PD 写入 image1 SRAM 的 PDFIFO（q267 用 `0x1480/0x1490`，q268 用 `0x14a0/0x14b0`），并在 UPDATE FIFO（`0x16c0` 起 8×4B）写入 update entry（含 `queue_number` 和 `pd_fifo_write_ptr`），同时按 group8 的 `rnr_task=14` 唤醒 t14。`RDD_UPDATE_FIFO_ENTRY_DTS` 布局见 `port/xrdp/gen-src/rdd/rdd_data_structures_auto.h:1451-1482`：

- 4B，大端；word0 bit0 `valid`；bits2..15 `pd_fifo_write_ptr`（14b）；bits16..22 reserved；bits23..31 `queue_number`（9b）。
- `VALID_READ_G = MREAD_8(byte0) bit7`（大端 word0 的 bit7），即 raw byte0 最高位。
- QM `UPDATE_FIFO_PTR` 寄存器（`XRDP_QM_AG.h:1278-1286`，offset `0x6500`，`RAM_CNT=0xf`）只读：`WR_PTR` bits0..8（9b），`RD_PTR` bits9..15（7b）；q268 对应 `0x82106500+4*8=0x82106520`。

**p104 baseline**：`UPDATE_FIFO_PTR[8]=0x00000a05`（WR=5，RD=5），`0x16c0` 起全 0；说明 init 期间 QM 写入了 5 个 update entry，t14 已经消费/确认了 5 个，随后停在 wait（推断：RD 指针由 RNR/t14 消费后硬件更新，host 只读；观测 RD=WR 证明 t14 曾运行）。

**为什么后来 t14 不再被唤醒**：p104 baseline q268 已经 `valid=929`（DQM pushed=934，popped=7），PDFIFO 2/2 满；之后 ARP storm 2s 内 q268 valid 保持 929 不变，只有 drop 增加（+53），DQM pushed/popped 全不变（p104-summary）。PDFIFO 满 → QM 无法再 pop q268 → 不再写 update FIFO → 不再唤醒 t14。因此 t14 不运行是 **t13 卡住的后果，不是首个原因**（高置信推断）。

### 2.3 唤醒路径 B：dispatcher VIQ28 credit → t13；t14 → t13

1. **dispatcher 硬件路径**：`data_path_init.c:1544-1548` 对 VIQ28（`DISP_REOR_VIQ_CPU_RX_COPY`）调用 `dispatcher_reorder_viq_init()`：
   - `credit_target = (IMAGE_1_CPU_RX_COPY_DISPATCHER_CREDIT_TABLE_ADDRESS >> 3) | (IMAGE_1_CPU_IF_1_CPU_RX_COPY_THREAD_NUMBER << 12)` = `(0x13f0>>3) | (13<<12)` = `0xd27e`（与 `rdp_drv_dis_reor.h:52` `DISP_REOR_CREDIT_CFG_TARGET_ADDRESS` 一致；`rdp_drv_dis_reor.h:47` `DSPTCHR_NORMAL_GUARANTEED_BUFFERS=16`）。
   - VIQ28 `Q_INGRS_LIMITS` 寄存器 @`0x82d20370`（`xrdp_drv_dsptchr_ag.c:175-219`），字段：`CMN_MAX` bits0..9（stock/probe 实测 689）、`GURNTD_MAX` bits10..19（16）、`CREDIT_CNT` bits20..31（stock 动态 6→138→496→598→650；probe 恒 20）（`XRDP_DSPTCHR_AG.c:978-1035`、`XRDP_AG.h:7621/7626/7631`；`stock-copycredit-traffic.txt`）。
   - `XRDP_DSPTCHR_AG.c:1021-1025` 对 `CREDIT_CNT` 的原文说明："Holds the value of the accumulated credits. this is sent to the BBH/RNR. BBH disregards the value. RNR uses it to calculate the amount of available credits."
   - `XRDP_DSPTCHR_AG.c:1133-1142` 对 `QUEUE_MAPPING_CRDT_CFG_TRGT_ADD` 的说明："Target address within the BB agent where the credit message should be written to. In case of RNR: 27:16 - Ram address; 31:28 - Task number to wakeup"。
   - `XRDP_DSPTCHR_AG.c:8126` `WAKEUP_CONTROL_WKUP_REQ`：每队列一位，RNR→dsptchr 唤醒请求，消息发出后锁存直到 credits 过阈值。
   - ⇒ **事实**：VIQ28 的 credit 消息被硬件写入 RNR SRAM `0x13f0` 并携带 task=13 唤醒 t13；这是 host 不参与、由 dispatcher/RNR 硬件完成的路径（强推断；target 编码和字段文档直接支持）。
2. **t14 软件唤醒路径**：t14 固件模板末尾 `0xD80: c2062e02` 使用 `R12=0xD9`（高 4 位 13=目标任务号，低 4 位 9=update→consumer 变体），随后 `0xD88: 2400d5c7` wait 回 `0xD5C`；t2/t11 同模板分别用 `R12=0x19`/`0x1A` 唤醒 t1/t10。vendor `rdd_runner_defs.h:152-158` 定义 `THREAD_WAKEUP_REQUEST(x)=(((x)<<4)+1)`、`SELF_FIRMWARE_WAKEUP_REQUEST_BIT=2`；`rdd_rx_dispatch.c:49-52` 用 `THREAD_WAKEUP_REQUEST(processing_tasks_arr[i])`。`+9` 比 `+1` 多 bit3(0x8)，精确语义未在源码文档化，**强推断**为 update-FIFO 线程对 consumer 线程的软件 wakeup 请求编码。

**为什么 t13 在 5 个 PD 后停住（结合 credit）**：VIQ28 credit 在 probe 恒 20，`0x13f4=20`、`0x13f8=4=(20-16)`；stock 随流量增长到 650 且 q268 持续排空。若 t13 每处理一个/一批 PD 需要消耗 credit，并在 credit 不足或需要等新 credit 消息时进入 wait，则 20 个初始 credit 用完后会停；p87 直接 poke `0x13f0/0x13f4/0x13f8` 不恢复（190s 内固件不读/不改，VIQ28 仍 20、popped 仍 10），说明 **单改表值不能代替 dispatcher 的 credit 唤醒消息**；这也符合“t13 在 wait，host 写表不会产生唤醒事件”的解释。

### 2.4 `0x13f0` 三个 word 的实际语义与谁递增

`0x13f0` 是 `IMAGE_1_CPU_RX_COPY_DISPATCHER_CREDIT_TABLE`（`rdd_runner_defs_auto.h:337-342`：3 words，12B；`rdd_data_structures_auto.h:3276-3289`），由 dispatcher credit 消息写入、t13 读取；host 源码不写（`host-init-diff.md` §3.1；`stock-host-extra-copy.md` §2）。stock 动态观测（`stock-copycredit-traffic.txt`；p112 diff）：

| word | 地址 | 实测 raw/大端解释 | 语义（事实/高置信推断） | 谁写/递增 |
|---|---|---|---|---|
| word0 | `0x13f0` | 恒 0（stock/probe 全部快照） | 消息头/保留字；未见变化 | 未观察到写入者（可能硬件消息头固定 0） |
| word1 | `0x13f4` | stock raw `d2020000`→byteswap=`0x2d2=722`；随 VIQ28 `CREDIT_CNT` 精确相等（6/138/496/598/650 均相等） | 32-bit 大端“累计 credits 计数” = dispatcher VIQ28 credit_cnt 的镜像；RNR 用它算 available credits | dispatcher/RNR 硬件 credit 消息递增；host 不写；t13 不递减它（否则不会恒等于 VIQ28） |
| word2 | `0x13f8` | stock raw `0000c202`→low16 swab16=`0x02c2=706`；等于 `(credit-16) mod 4096`（credit=722→706；credit=6→4086；probe credit=20→4） | 16-bit 大端（放在低 16 位）的“可用/超出保证阈值 credits” = `(credit - GURNTD_MAX=16) mod 4096`（12-bit 自由回卷） | 同上，由 dispatcher credit 消息/RNR 更新；host 不写 |
| `0x13fc` | `0x13fc` | 恒 0 | `TASK_IDX`（`rdd_runner_defs_auto.h:342`），非 credit 表 | 未观察到变化 |

**注意**：word0/1/2 是 dispatcher 消息写入后的布局（未找到 RNR 消息格式源码，字段命名属高置信推断）；可确定的是：`0x13f4==VIQ28 CREDIT_CNT`、`0x13f8==(CREDIT_CNT-16) mod 4096`、`0x13f0/0x13fc==0`，且 **host 无写入者，递增来自 dispatcher/RNR 硬件 credit 消息**。M3 冻结在 20/4 说明 dispatcher 之后没有再产生/更新 credit 消息，或 RNR 不再处理。

### 2.5 `0x1570` / `0xB00` 中断合并的作用

- `0x1570` = `IMAGE_1_CPU_INTERRUPT_COALESCING_TABLE`（`rdd_runner_defs_auto.h:384`；`rdd_data_structures_auto.h:2979-3020` 定义 entry 4 words）：`0x1570 timer_period`（32-bit BE）、`0x1574 timer_armed`、`0x1578 scratch`、`0x157c reserved0`。
- `0xB00` = `IMAGE_1_CPU_RING_INTERRUPT_COUNTER_TABLE`（`rdd_runner_defs_auto.h:245-249`，18 entries × 8B；`rdd_data_structures_auto.h:2686-2718`）：每 ring entry = `counter`(word0) + `max_size`(word1)，即 ring r 的 `max_size` 在 `0xB00 + r*8 + 4`。
- host 写入者：`rdd_cpu_rx_interrupt_coalescing_config(ring_id, timeout_us, max_packet_count)`（`port/rdpa-core/rdd/rdd_cpu_rx.c:226-244`）写 `0x1570=timer_period=timeout_us`、`0xB00+ring*8+4=max_packet_count`，并在首次调用时 `ag_drv_rnr_regs_cfg_cpu_wakeup_set(cpu_rx_runner_image, INTERRUPT_COALESCING_THREAD_NUMBER=3)` 唤醒 t3。
- t3 上下文（`rdd_init.c:512-515`）：`R16=0x1854<<16`、`R13=0x1570`、`R12=0x3000 | (0xB00<<16)`（低半字 CPU_RING_DESCRIPTORS_TABLE，高半字 ring interrupt counter 表）。t3 固件循环 `0x1854..0x18D8`（见 §3.4）读取这些表并决定何时给 host 发 RX 中断；中断合并作用 = 在“达到每 ring 包数阈值 `max_size`”或“定时器 `timer_period` 到期”之前累积中断，避免每包一次 host IRQ。
- 实测差异：stock `0x1570=500`（raw `f4010000`→BE 500）、`0x1578=8`；probe `0x1570=10`（raw `0a000000`→BE 10，probe `xrdp_m3_probe_main.c:2693` 调 `rdd_cpu_rx_interrupt_coalescing_config(M3_DATA_RING=0, 10, 1)`）、`0x1578=0`；`0xB04` probe raw `01000000`→BE 1，stock 为 0（p112 diff）。
- **结论**：t3 在 p104 all-task trace 中持续活动（127 次事件，PC=0x1888），说明中断合并任务本身正常；0x1570/0xB00 的差异是 host 配置值不同（probe 10us/1 包，stock 500us），可以影响 host 中断节奏，但 **不是 t13/t14 停摆的原因**（t3 运行正常，且 t13/t14 trace 为 0）。

### 2.6 host `CFG_CPU_WAKEUP` 的语义

`XRDP_RNR_REGS_AG.c:130-142`：`CFG_CPU_WAKEUP.THREAD_NUM` 4-bit；`:2205-2234` 说明 "Writing to this register generates a request towards the runner scheduler." 即 host 可以直接 kick 某线程。p92/p94 写 13/14 后回读 `0xd/0xe` 并保持，但 q268 popped/PD/credit 不变，pcsample/trace 仍无 t13/t14 事件。**事实**：仅写该寄存器不足以恢复；**推断**：要么 t13/t14 当前并非处于可被 CPU_WAKEUP 唤醒的普通 wait 状态，要么该 kick 路径在此固件/配置下不生效（需 §5 P0-2 实验区分）。正常 host 启动链只对 t3（coalescing）、t4（meter budget）、t12/TX recycle、TM flush、DHD 等发 wakeup，没有对 t13/t14 的额外 host wakeup（`host-init-diff.md`；`stock-host-extra.md` §3.5）。

---

## 3. Q2：t13/t14 固件循环读写的表和 FIFO；消费 5 个后卡住的最可能条件

### 3.1 表/FIFO 地图（事实：定义/地址；访问关系：源码绑定 + 固件推断）

| 地址 | 名称/大小 | 定义位置 | host 写入 | t13/t14 访问（证据/推断） |
|---|---|---|---|---|
| `0x400` | `CPU_RX_SCRATCHPAD` 64×8B | `rdd_data_structures_auto.h:2501-2514`；`rdd_runner_defs_auto.h:220` | 无（`drv_rnr_mem_init` 清零） | t13 `R14` 低半字直接绑定；t1 同样绑定。推断 t13 用它保存 PD/拷贝上下文 |
| `0x13c8` | `CPU_RX_INTERRUPT_ID_DDR_ADDR` 8B | `rdd_data_structures_auto.h:3216-3227` | 有：`rdd_cpu_if_init()`（`rdd_cpu_rx.c:53-67`）写 UBUS_SLV+RNR_INTR_CTRL 物理地址 | 不是 t13 上下文直接绑定；是 host RX/recycle 中断 ID 的 DDR 地址，供 runner 发中断；p112/p86 stock=probe 相同（`8ca0d282` 类） |
| `0x13d0` | `CPU_RX_PSRAM_GET_NEXT_SCRATCHPAD` 4×4B | `rdd_data_structures_auto.h:3230-3243`；`rdd_runner_defs_auto.h:324` | 无 | t13/t1 `R14` 高半字直接绑定；推断为 PSRAM 空闲链“取下一个 buffer”的 scratch/链表指针；stock 空闲=0，M3=0，不能据此判错 |
| `0x13ec` | `CPU_RX_INTERRUPT_SCRATCH` 8B | `rdd_data_structures_auto.h:3262-3273` | 无 | 运行期 scratch；stock 空闲 0、M3 初值 `01000000`（p112 diff），运行态差异，非 host 初值 |
| `0x13f0` | `CPU_RX_COPY_DISPATCHER_CREDIT_TABLE` 3×4B | `rdd_data_structures_auto.h:3276-3289`；`rdd_runner_defs_auto.h:337-342` | 无 | t13 `R11` 高半字直接绑定；word1/2 为 dispatcher credit 镜像（见 §2.4） |
| `0x1480` | `CPU_RX_COPY_PD_FIFO_TABLE` 4×16B | `rdd_data_structures_auto.h:3483-3496`；`rdd_runner_defs_auto.h:364-368` | 无 | t13 `R11` 低半字直接绑定；q267 占 `0x1480/0x1490`，q268 占 `0x14a0/0x14b0`（每队列 2 槽）。t13 读 PD、清 VALID、推进 QM PDFIFO RD；PD word0 byte0 bit7=VALID，字段 `first_level_q=268`、`second=272`、`len=60`、`bn=1`、`target_mem_1=1`、`abs=0` |
| `0x15e0` | `CPU_FEED_RING_DESCRIPTOR_TABLE` 1 entry（`0x15e0`） | `rdd_data_structures_auto.h:3561-3572`；`rdd_runner_defs_auto.h:397-400` | 有：`rdd_ring_init(..., CPU_IF_RDD_FEED, ...)`（`rdd_cpu_rx.c:137-153`）写 read/write idx、size、entry 数、irq、base lo/hi、threshold | 不是 t13 上下文绑定；t1/CPU_RX 的 feed ring 描述符表（host buffer 池，ring16）；t13 无 `R12` 环表，推断 t13 不直接读 0x15e0（t13 的 copy 目标 buffer 可能来自 PSRAM free list/host buffer 链） |
| `0x15f0` | `CPU_RX_LOCAL_SCRATCH` 2×8B | `rdd_data_structures_auto.h`（`rdd_runner_defs_auto.h:400-405`） | 无 | 运行期 scratch；p112 stock 与 `0x1678` 同值（`802f7506`），probe 冻结；不能硬编码 |
| `0x1678` | `CPU_RX_COPY_LOCAL_SCRATCH` 8B | `rdd_data_structures_auto.h:3707-3718`；`rdd_runner_defs_auto.h:433-436` | 无 | t13/t14 运行期 scratch；stock 动态（随快照变），probe 冻结；推断保存 copy task 状态 |
| `0x16c0` | `CPU_RX_COPY_UPDATE_FIFO_TABLE` 8×4B | `rdd_data_structures_auto.h:3765-3777`；`rdd_runner_defs_auto.h:447-451` | 无 | t14 `R11` 直接绑定；8 entries `RDD_UPDATE_FIFO_ENTRY_DTS`；t14 逐项读 VALID、清 VALID、推进 RD；空则唤醒 t13 并 wait |
| `0x3000` | `CPU_RING_DESCRIPTORS_TABLE` | `rdd_runner_defs_auto.h:511` | 有：`rdd_ring_init` 对 DATA/FEED/RECYCLE 写各 ring descriptor | t1 `R12=0x3000`、t3 `R12` 低半字=0x3000；**t13 R12=0，不直接绑定**（强证据：t13 不直接写 host data ring descriptor） |
| `0x0B00` | `CPU_RING_INTERRUPT_COUNTER_TABLE` 18×8B | `rdd_runner_defs_auto.h:245-249` | 有：`rdd_cpu_rx_interrupt_coalescing_config` 写 ring max_size | t3 `R12` 高半字=0xB00；t3 中断合并循环读/清零 counter、比较 max_size |
| `0x1570` | `CPU_INTERRUPT_COALESCING_TABLE` 16B | `rdd_runner_defs_auto.h:384` | 有：`rdd_cpu_rx_interrupt_coalescing_config` 写 timer_period | t3 `R13=0x1570`；t3 读 timer_period/timer_armed |

### 3.2 t14 固件（`0xD5C..0xD90`）原始字与结构

`fw_binary_1[0xD5C/4..]`（`runner_fw_1.c:34` 数组）：

```
0D5C: 30958002  0D60: b08001b4  0D64: 0a24fc09  0D68: 34058002
0D6C: ac94a400  0D70: cc040121  0D74: 82b5a080  0D78: 8ab5a408
0D7C: 06800357  0D80: c2062e02  0D84: fc000000  0D88: 2400d5c7
0D8C: fc000000  0D90: fc000000
```

- 分支 `0x06800357` 的目标按 `(w & 0x1fff)*4` 解释 = `0x357*4 = 0xD5C`（回循环入口）；若条件成立则继续处理下一项，否则落入 `0xD80`。
- `0xD80: c2062e02`：使用 `R12=0xD9`（`((13<<4)+9)`）发起对 t13 的软件唤醒（推断；同模板 t2→t1、t11→t10 逐字同构，仅 `word4` 与 wait 目标不同：t2 `0x1140`、t11 `0xB30`）。
- `0xD88: 2400d5c7`：wait 指令，目标 `(0x00d5c0)>>4 = 0xD5C`，低 nibble=7；即“无更多 update entry 时唤醒 t13，然后睡到下次被 QM group8 唤醒并从 `0xD5C` 继续”。
- 与 t2/t11 对照（`port/xrdp/gen-src/rdp_subsystem/runner_fw_1.c`）：`t2 0x1140`、`t11 0xB30` 与 t14 除 `word4` 和 wait 地址外逐字相同，说明这是所有 update-FIFO 线程的通用模板。

### 3.3 t13 固件（`0xD94..0x1114`）结构与 wait

入口 `0xD94` 起，共约 0x380 字节。无 ISA，指令语义只能从控制流/已知寄存器/同源固件推断；可确定的结构事实：

- 主入口 wait：`0x110C: 2400d947` → 目标 `0xD94`，低 nibble=7（睡到下次唤醒从 `0xD94` 继续）。
- 两个内部轮询 wait：
  - `0x1080: 24010647` → 目标 `0x1064`（低 nibble=7）；前置 `0x1074: 06800423` → `0x108C`，条件成立时跳过 wait。
  - `0x10F4: 24010d87` → 目标 `0x10D8`（低 nibble=7）；前置 `0x10E8: 06800440` → `0x1100`，条件成立时跳过 wait。
- 主要分支（`(w&0x1fff)*4` 解释）：`0x0DBC 06400377→0x0DDC`；`0x0E18 06210388→0x0E20`；`0x0E2C 06010446→0x1118`；`0x0E50 06220396→0x0E58`；`0x0E9C 066203AA→0x0EA8`；`0x0EC8 062203B4→0x0ED0`；`0x0EE8 066183F7→0x0FDC`；`0x0EFC 062203C1→0x0F04`；`0x0F20 062203CA→0x0F28`；`0x0F44 062203D3→0x0F4C`；`0x0F74 062203DF→0x0F7C`；`0x0F84 062203E3→0x0F8C`；`0x0F98 062203E8→0x0FA0`；`0x0FAC 062203ED→0x0FB4`；`0x0FC8 062203F4→0x0FD0`；`0x1004 06220403→0x100C`；`0x1024 0622040B→0x102C`；`0x1044 06220413→0x104C`；`0x105C 0600042C→0x10B0`；`0x10B0 07800347→0xD1C`（公共错误/返回路径）；`0x1100 06800365→0xD94`（重启主循环）。
- 指令流显示大量对 R11/R14 高低半字所绑定表（0x1480/0x13f0/0x400/0x13d0）的访问和 PD 字段处理；`0x0E68..0x1058` 是多个共享子块/循环（`0x0E68` 起多次条件分支回跳，末尾 `0x0FD0` 等）。
- **强推断**：t13 处理一个 PD 时，在 `0x1064`/`0x10D8` 两个轮询 wait 之一等待某个资源/状态（例如 PSRAM 空闲链/PSRAM buffer 或 host buffer/credit 就绪），条件不满足就 wait 并重试；在等待期间它不会清 PDFIFO VALID/推进 RD，所以 PDFIFO 2 槽被占满。
- 注意：t13 的 `R12=0`，上下文没有直接给出 `0x15e0`/`0x3000`/`0x13c8`；它只直接绑定 `0x1480`、`0x13f0`、`0x400`、`0x13d0`。因此“t13 直接写 host ring0/feed ring”的说法缺乏上下文证据；t13 更可能做“PD 处理 + PSRAM buffer/credit 交互”，host ring 交付由 t1/共享路径完成（推断，需 ISA 才能完全确认）。

### 3.4 t3 固件（对照，证明调度器活着）

`fw_binary_1[0x1854/4..0x18D8/4]`：

```
1854: 32868006  1858: b0a00004  185C: b0901284  1860: a8950402
1864: a8950421  1868: b0b01244  186C: a8b50800  1870: b0a000c4
1874: 8ea52060  1878: c0040121  187C: c0050160  1880: 80e6a000
1884: 82e72100  1888: 32f68026  188C: 36068026  1890: a3178002
1894: 97288060  1898: 96888080  189C: 80c62242  18A0: 0a48940c
18A4: 32a13c83  18A8: 30860107  18AC: 36064006  18B0: 84c62242
18B4: 94908220  18B8: ac844000  18BC: 94808100  18C0: 88f7a128
18C4: 06800624  18C8: 34870002  18CC: d6e52080  18D0: 84c62242
18D4: 24018887  18D8: fc000000
```

- `0x18C4 06800624` → `0x624*4 = 0x1890`（条件分支回循环体，不重走 `0x1888/0x188C`）；`0x18D4 24018887` → wait 目标 `0x1888`（`(0x18880)>>4=0x1888`，低 nibble=7）。
- 与 p104 all-task trace 的 `task=3 pc=0x1888` 完全对应；t3 每次被定时器/事件唤醒执行 `0x1888..0x18D0`，无工作时 wait 回 `0x1888`。

### 3.5 冻结现场与“最可能条件”排序

**冻结现场（p100/p104/p86 等事实）**：

- q268 `PDFIFO_PTR=0x901`（WR=1，RD=9；4-bit 指针差 8 words = 2×16B entries，高置信；低 2 位编码待校准）；`0x14a0=00861085 3c404009 16000844 16004840`、`0x14b0=00861085 3c400009 15000844 15004840`，VALID=1（word0 byte0 bit7）冻结。
- `UPDATE_FIFO_PTR[8]=0xa05`（5/5），`0x16c0..0x16dc` 全 0；CM 4 FIFO 全 EMPTY（`0x1607c/80/84/88=0x00010000`），`QM_CM_STAT=0x80000000`；q268 DQM ctx @`0x82184180` = `00400003 00606480 80000000`；DQM global tokens=297、pushed=934、popped=7；q268 valid=929、dqm_valid=927（p104 baseline）。
- ARP storm 后 q268 valid 保持 929，drop +53；DQM pushed/popped 不变；VIQ28 credit 恒 20；copy_pd 冻结（p104）。
- 初始 `0x13f4=20`、`0x13f8=4`（即 credit=20，available=4）；stock 同偏移动态增长到 650 且 q268 排空（`stock-copycredit-traffic.txt`）。

**最可能条件（按优先级）**：

1. **t13 在内部 wait 等资源/状态，导致 PDFIFO 满并形成闭环（最高置信）**：t13 未完成当前 PD（不清 VALID/不推进 RD）→ q268 PDFIFO 2/2 满 → QM 无法 pop q268（DQM popped 冻 7）→ QM 不再写 update FIFO → t14 不再被唤醒；而 t13 的另一个唤醒源 dispatcher VIQ28 credit 消息也不再产生（因为没有处理完成/host buffer 归还），于是 t13/t14 都停在 wait。这个机制同时解释：q268 满、DQM popped 冻、UPDATE FIFO 空、trace t13/t14 零事件、t3 仍活。
2. **host buffer 回收/credit 闭环缺失（probe 已知缺失，强候选）**：probe 默认 `recycle_rings=0`，只有 feed16 + ring0，无 stock 的 ring17/18 + feed/recycle kthread，未调用 `rdp_cpu_fill_feed_ring`（`stock-host-extra-copy.md` §5 P0-1）。若 t13 需要 host 归还 buffer/feed 重填才能继续分配/拷贝或产生 credit，则只消费 5 个后耗尽可用的 host buffer/credit。p94 打开 ring17/18 仍冻结，说明仅建 ring 不够，必须有完整 kthread/重填路径（或还有 PSRAM 因素）。
3. **PSRAM 时钟/窗口别名/空闲链状态异常（必须实测）**：probe `xrdp_m3_apply_clock_gates` 写 `0x8268000c=0xc801` 并回读一致（`xrdp_m3_probe_main.c:5446-5476`；`rdp_drv_psram.c:32-42`），但 stock p112 在 `0x8268000c` 读到 PSRAM 数据 `0x353a3061`，且 `0x82680000` 前 8 words 与 `0x82600000` 完全相同（`p112-stock-psram.txt`/`p112-stock-psramregs.txt`）。这可能是 PSRAM 512KB 窗口镜像/peek 映射问题，也可能 probe 的写落在 PSRAM 数据/错误窗口；若真实 PSRAM 时钟被门控或 PSRAM free list 不可用，t13 的 `0x13d0 PSRAM_GET_NEXT` 路径会一直等。p110 SBPM init rc=0、p112 SBPM `INIT_FREE_LIST=0x83ffc000 RDY=1`、`UG_MAP_HIGH=0xfff7d555 bit19=0`（`sbpm-copy-analysis.md`），所以 SBPM 缺 init 证据不足，但不能排除 PSRAM 窗口/时钟问题。
4. **credit 表数值/唤醒消息问题（次候选）**：初始 credit 20、available=4；p87 poke `0x13f0/0x13f4/0x13f8` 无效，证明不是“表值写错”而是没有 credit 唤醒/处理循环。若 dispatcher 的 credit 消息目标 `0xd27e` 或 VIQ28 配置在运行期未生效，也会导致 t13 不再被唤醒；但静态配置与 stock 相同，且 p104 后无 credit 变化符合“无处理→无返还”的闭环，优先级低于 1/2。
5. **已排除/低优先**：q268 QM/DQM/group8 静态配置（与 stock 相同）；DQM token 初值（host 无 setter）；`0x13d0/0x13f0/0x1480/0x16c0/0x1678` host 初值（stock 同样不写）；固件二进制（stock/probe 逐字节一致）；`CPU_REDIRECT_MODE`/`FORCE_DSCP`/FFC（前序已排除）；VIQ28 参数（target/guaranteed/common_max 与 stock 相同）。

---

## 4. Q3：stock 全量栈相对 probe 多做了哪些 CPU_RX_COPY 相关初始化

### 4.1 两边都执行的初始化（源码与二进制一致）

`data_path_init()` / `_data_path_init`（`data_path_init.c:2467-2520`；stock `0x62b48`/`0x61a40`，probe `0x12620`/`0x10830`）：

- `fpm_init()`（`data_path_init.c:641-678`）：只初始化 DDR FPM packet pool，不含 PSRAM pool。
- `dqm_init()`（`data_path_init.c:1896-1907`）：只写 DQM `fpm_addr`/`buf_base`/`buf_size` 三个寄存器；无 token 计数。
- `runner_init()`（`data_path_init.c:1160-1300`）：`drv_rnr_cores_addr_init`、`drv_rnr_mem_init`（`rdp_drv_rnr.c:118-136`：清零 RNR_MEM 0x4000 + RNR_CNTXT 0x800，涵盖 `0x400/0x13d0/0x13f0/0x1480/0x16c0/0x1678`）、`drv_qm_update_queue_tables`、`drv_rnr_load_microcode`（`rdp_drv_rnr.c:138+`）、DMA cfg（`rdp_drv_rnr.c:55-70`：DDR base/size + BCM6858 PSRAM cfg）、`rdd_data_structures_init`、scheduler/parser/profiling 等。
- `sbpm_init()`（`data_path_init.c:761-794`）：`ag_drv_sbpm_regs_init_free_list_set(0, 0xfff, 0, 0)` + UG0/UG1 阈值；`drv_sbpm_default_val_init()` 只在 `#ifdef RDP_SIM` 调用（`:787-789`），正常 kernel/CFE 不调。
- `rdd_data_structures_init()`（`rdd/rdd_init.c:970-1072`）：`rdd_cpu_if_init()`（写 `0x13c8`/recycle 中断 ID DDR 地址）、image1/2/3 context、`rdd_set_queue_enable`（注意它写的是 `RDD_QUEUE_THRESHOLD_VECTOR`，不是 QM queue enable；`rdd_scheduling.c:215`）、timers/projections，并 `ag_drv_rnr_regs_cfg_cpu_wakeup_set(cpu_rx_runner_image, CPU_RX_METER_BUDGET_ALLOCATOR_THREAD_NUMBER=4)`（`rdd_init.c:940`），**不唤醒 t13/t14**。
- `rdp_block_enable()`（`data_path_init.c:2288-2344`）：轮询 SBPM rdy，写 QM `enable_ctrl`（`fpm_prefetch=1, reorder_credit=1, dqm_pop=1, rmt_fixed_arb=1, dqm_push_fixed_arb=1`），使能 RNR/BBH/QM。
- `system_attr_clock_gate_write()` / `drv_psram_config_clock_autogate`（`rdpa_system_ex.c:78-101`；`rdp_drv_psram.c:32-42`）：只写 `PSRAM CONFIGURATIONS_CLK_GATE_CNTRL`（`0x8268000c`），不写 PSRAM `MEMORY_DATA`/`CFG_CTRL`。probe 用 `xrdp_m3_apply_clock_gates` 完成。
- 源码中 CPU_RX_COPY host 配置仅：`data_path_init.c:1544-1548`（VIQ28）、`:2085-2098`（q267/268 配置+使能）、`:2239-2264`（QM group8）、`rdd_init.c:569-579`（t13/t14 上下文）。

### 4.2 stock 多出的 host 路径（probe 默认未执行）

| 功能 | stock 函数/文件:行 | stock 偏移 | probe 状态 | 与 CPU_RX_COPY 的关系 |
|---|---|---|---|---|
| 系统 post init | `system_post_init_ex()` `port/rdpa-core/rdpa/rdpa_system_ex.c:270+`；`system_attr_cfg_write_ex()` `:135+`；`rdpa_system.c:264/309` | `system_post_init_ex` 0x39dc0；`system_attr_cfg_write_ex` 0x39b28 | probe 未调（clock gate 单独做） | reason→TC 64 项、full_flow_cache、auto_gate=0；无 q268/PSRAM pool 写入 |
| CPU 对象 post init | `cpu_post_init()` `rdpa_cpu.c:227` → `cpu_post_init_ex()` `rdpa_cpu_ex.c:1813` | `cpu_post_init` 0x19c0；`cpu_post_init_ex` 0x67d0 | probe 无 BDMF CPU 对象 | `rdd_rxq_map_alloc()` 分配 ring、`_cpu_tc_to_rxq_set()` 写 `RDD_TC_TO_CPU_RXQ`（stock ring3/4，probe 全 RXQ0） |
| host buffer/回收闭环 | `cpu_attr_int_connect_write()` `rdpa_cpu_ex.c:614`（首次调 `cpu_rxq_feed_and_recycle_rings_init()` `:507`） | `cpu_attr_int_connect_write` 0x4fa0 | probe 未调 | 创建 ring16 feed、ring17 FEED_RCYCLE、ring18 TX_RCYCLE，启动 `feed_sysb`/recycle kthread（`rdpa_cpu_ex.c:573`）；**最关键差异** |
| feed ring 重填 | `_rdpa_feed_thread_handler()` `rdpa_cpu_ex.c:455-480`（line 464 调 `rdp_cpu_fill_feed_ring(FEED_RING_BUDGET)`）；`rdp_cpu_fill_feed_ring` `rdp_cpu_ring.c:1113-1147` | `_rdpa_feed_thread_handler` 0x3b60；`rdp_cpu_fill_feed_ring` 0x63d2c（probe 0x130ac，有符号无调用） | probe 默认 `recycle_rings=0`，未调 `rdp_cpu_fill_feed_ring` | host 运行期归还/重填 host buffer，维持 t13 的 buffer/credit 闭环 |
| recycle ring 初始化 | `rdd_cpu_rx_ring_init` / `rdd_ring_init` 对 RECYCLE 写 `0x1470/0x1670`（`rdd_cpu_rx.c:92-152`） | `rdd_ring_init` 0x47eb0（probe 0x6290） | probe 默认未建 ring17/18 | 与 host 回收/重填配套 |
| coalescing 配置 | `cpu_post_init_ex`/`rdpa_cpu.c:825` 调 `rdd_cpu_rx_interrupt_coalescing_config`；`rdd_cpu_rx.c:226-244` | 0x48a88（probe 0x6c60） | probe 只对 ring0 调 `(10,1)`（`xrdp_m3_probe_main.c:2693`） | stock 0x1570=500us，probe=10us；影响 host IRQ 合并，不影响 t13/t14 唤醒 |
| 系统属性 | `system_attr_cfg_write_ex()`（`rdpa_system_ex.c:135+`） | 0x39b28 | probe 未调 | 只写 FORCE_DSCP/CPU_REDIRECT_MODE；前序已排除 |
| ring3/4 与 reason 映射 | `bcm_enet_probe.ko` 创建普通 CPU 队列 ring3/4；`rdd_ag_cpu_rx_cpu_reason_to_tc_set`（`rdpa_system_ex.c:270+`） | `bcm_enet_probe.ko` sha256 `4de6c120...` | probe 只有 ring0/feed16 | 影响 host 收包队列分布，不直接初始化 q268/t13 |

**明确不存在的 host 初始化（不要再补）**：

- 不写 PSRAM pool/free-list 内容：`drv_sbpm_default_val_init()`（`rdp_drv_sbpm.c:152-165`）只在 `RDP_SIM` 调用；stock/probe 二进制均无 CALL26 引用；`ag_drv_psram_cfg_ctrl_set`/`memory_data_set` 只在 `bcm_psram_cli_set`（stock `0xbfa4c`）等 CLI 路径。
- 不写 `0x400/0x13d0/0x13f0/0x1480/0x16c0/0x1678`：stock/probe 都只有 `drv_rnr_mem_init` 清零；p86/p112 对比 stock 空闲 `0x13d0=0`、`0x16c0=0`、`0x1480[0..1]=0`、`0x13f0=0`，`0x13f4/0x13f8` 是运行期动态 credit，`0x1678` 是运行期 scratch。
- 不写 DQM token：stock/probe 二进制无 `ag_drv_dqm_*token*_set` CALL26 调用；只有 `ag_drv_qm_dqm_valid_cnt_set(q,0)` 在队列初始化时清零 valid count（`rdp_drv_qm.c:363,373`）。
- `drv_rnr_dma_cfg` 的 PSRAM 配置：源码 `rdp_drv_rnr.c:55-70` 传 `128`，但寄存器 `CFG_PSRAM_CFG.DMA_BUF_SIZE` 是 3-bit（`XRDP_AG.h:3564-3579`），实际 p112 stock/probe 都是 `0x00000826`（base 0x826，size 0）；两边相同，不是差异。

### 4.3 PSRAM clock gate 的观测矛盾

- 源码：`rdp_drv_psram.c:32-42` `drv_psram_config_clock_autogate(auto_gate, timer)` 读改写 `PSRAM_CONFIGURATIONS_CLK_GATE_CNTRL`；`bypass_clk_gate = auto_gate ? 0 : 1`；`rdpa_system_ex.c:311-315` 非 63158 设 `auto_gate=0`；`XRDP_AG.h:16103` offset `0x8000c`，`XRDP_PSRAM_AG.c:3063` base `0x82600000`；`ru.c:707-713` 写 `base+offset=0x8268000c`。probe 写值 `0xc801`（bypass=1, timer=0xc8）并回读一致（p110）。
- 但 p112 stock 用 `peek.ko` 读 `pa=0x82680000` 前 8 words 与 `pa=0x82600000` 完全相同，且 `0x8268000c=0x353a3061`（PSRAM 数据内容，不是 0xc801）。**两种可能**：(a) PSRAM 512KB 窗口在 CPU 侧镜像/`peek` 映射问题，stock 实际写的是另一个窗口；(b) probe 的写落到 PSRAM 数据 offset 0xc（若真，可能破坏 PSRAM 内容），且真实 clock gate 未被配置。无论哪种，都需用 §5 P0-1 实测确认，**不能凭 p112 断言 stock 没写 clock gate**。

---

## 5. Q4：按优先级的可上板最小实验与探针最小改动

> 约束：只读分析报告；以下实验建议由 lead/上板执行。优先使用现有参数/现有 diag/`peek.ko`；若需小 patch，只加观测/单个开关，不写死 stock 动态值、不改固件、不改 q268 `ddr_copy_disable`。

### P0-1：确认 PSRAM clock gate/窗口别名（只读，无 patch）

- **假设**：probe 写 `0x8268000c` 实际落到 PSRAM 数据/错误窗口，或真实 clock gate 未配置；PSRAM 时钟/空闲链异常导致 t13 在 `0x13d0 PSRAM_GET_NEXT`/PSRAM buffer 路径卡住。
- **实验**：同一 boot/同一 `peek.ko`（或现有 diag）分别读：`0x82600000` 前 16 words、`0x82680000` 前 16 words、`0x8268000c`；M3 与 stock 各一次；再在 M3 上先 `rmmod`/重载 stage3 前后对比。判据：若 M3 的 `0x82680000` 与 `0x82600000` 也完全镜像且 `0x8268000c` 为 PSRAM 数据，说明 CPU 窗口别名或写错位置；若 M3 的 `0x8268000c` 读到 `0xc801` 而 stock 读到数据，说明两边映射/写行为不同，需核对 `ru.c` 映射和 PSRAM 基址/实例。
- **最小改动**：无（用现有 `peek.ko`/diag）；若现有 diag 不打印，给 `xrdp_m3_probe_main.c` 的 diag 增加只读打印 `0x82600000/0x82680000/0x8268000c`（小 patch，不改功能）。

### P0-2：在 stage4 trace 下 kick t13/t14，区分“scheduler 不调度”与“卡在内部 wait”

- **假设**：t13/t14 停在 wait，host CPU_WAKEUP 应产生 trace 事件；若仍无事件，则 wake 路径/线程状态异常。
- **实验**：stage3 加载后，用 p104 相同 stage4 `rnrtrace` 参数（`mode=1 task=13` 或 `14`、`wrap=1`、`dis_wakeup_log=1`；all-task 模式同时开），先读 RNR1 `CFG_PC_STS(+0x5c)`、`CFG_PROFILING_STS(+0xb0)`、`CFG_CPU_WAKEUP(+0x4)`、`0x13f4/0x13f8`、`PDFIFO_PTR`、`UPDATE_FIFO_PTR[8]`；然后用现有 poke 写 `RNR1+0x4=13`（再试 14），等 1–2s，读 trace buffer、pcsample 和 q268 popped/credit。判据：若 trace 出现 task13 事件且 PC 落在 `0x1064/0x10D8` 附近，直接定位内部 wait；若 total_cnt 仍 0，说明 CPU_WAKEUP 未使 t13 进入调度（或 t13 在不可唤醒状态），需检查 RNR scheduler/线程状态寄存器。
- **最小改动**：若 probe 现有 diag 不支持写 RNR1+4/读 trace，可加一个只读+单次 poke 的 diag 子命令（类似 p92 已有 poke 工具，尽量复用）。

### P0-3：补/验证 host buffer 回收闭环（使用现有 `recycle_rings` 参数 + 最小 host 路径）

- **假设**：t13 只消费 5 个后停住是因为没有 host buffer/credit 返还；stock 的 ring17/18 + feed/recycle kthread + `rdp_cpu_fill_feed_ring` 是闭环关键。
- **实验**：probe 用现有 `recycle_rings=1` 参数启动 stage3（先确认该参数在当前 probe 中创建 ring17/18 并启动简化 work；`xrdp_m3_probe_main.c` 中 `recycle_rings` 默认 0，p110 ring17/18 created=0），发 ARP 后同时读：`PDFIFO_PTR`、`UPDATE_FIFO_PTR[8]`、VIQ28 credit、`0x13f4/0x13f8`、feed16 `widx/ridx`、ring17/18 descriptor/IRQ。判据：若 feed16 有消费/重填且 q268 popped/credit 增长，闭环假设成立；若 ring17/18 建了但 feed16 不重填，需补 `rdp_cpu_fill_feed_ring`/recycle handler 调用（最小 patch：在已有 recycle work 中调用现有 `rdp_cpu_ring_recycle_free_host_buf`/`rdp_cpu_fill_feed_ring`，不新写协议）。
- **注意**：p94 已试过“加 recycle ring17/18 仍冻结”，所以本实验必须核对 **是否真正运行了 feed 重填/recycle kthread**，而不仅是 ring 存在；若 p94 只有 ring 无 kthread，则不能否定此假设。

### P1-1：在 stage3 init 完成瞬间抓取“为什么 2 个 PD 一开始就 pending”

- **事实**：p100 显示 stage3 init 完成即 q268 `PDFIFO_PTR=0x901`（2 pending）、UPDATE[8]=5/5；stock idle 无 pending（p105 `0x808`、p112 `0x101`）。
- **实验**：fresh boot，stage3 加载后、不发任何 host 帧前，立刻做一次完整快照：`PDFIFO_PTR`/`0x14a0/0x14b0`/`UPDATE_FIFO_PTR[8]`/`0x16c0`/`0x13f4/0x13f8`/VIQ28/`DQM pushed/popped`/RNR1 trace all-task（`dis_wakeup_log=1`，短窗口）；再对比 stock 同一时刻。判据：若 trace 在 init 阶段就有 t13 事件并在某 PC 停止，直接定位；若没有，说明 t13 在 init 第一次被唤醒前就卡住/从未调度，需检查 t13 初始上下文和 wait 入口。
- **最小改动**：无（用现有 stage3 diag + rnrtrace 参数）；可把快照打印加进现有 diag，减少手工步骤。

### P1-2：验证 QM group8 → t14 的唤醒是否实际发生

- **实验**：在 q268 未满的瞬间（fresh boot/init 期间或先通过现有 diag 只清一个 PDFIFO 槽后，**不推荐直接改表，优先用新 boot 抓早期窗口**）开 t14 trace（`dis_wakeup_log=0` 捕获 sleep/wake 事件），发单个 ARP，观察 QM 是否写 `0x16c0`/推进 `UPDATE_FIFO_PTR[8].WR` 并产生 t14 事件。判据：若 QM WR 增加但 t14 trace 无事件，问题在 QM group8 唤醒/RNR task14 入口；若 QM WR 不增，则确认 q268/PDFIFO 满导致上游不写 update。
- **最小改动**：无；若 trace 参数当前只能 per-task，复用 p104 已有 `rnrtrace` 接口。

### P2：把 host 中断合并参数对齐 stock（低成本，非根因验证）

- **实验**：把 `xrdp_m3_probe_main.c:2693` 的 `rdd_cpu_rx_interrupt_coalescing_config(M3_DATA_RING, 10, 1)` 临时改为 `(500, ...)`（或增加模块参数），观察 `0x1570/0xB00` 与 t13/t14 是否变化。预期：t3 仍正常、t13/t14 仍冻结；用于排除 coalescing 参数干扰，不作为修复。

### P3：明确不要做

- 不要写 `0x13f0/0x13f4/0x13f8/0x13d0/0x1480/0x16c0/0x1678/0x400` 的 stock 动态值（p87 已证 poke 无效；stock host 也不写）。
- 不要改 q268 `ddr_copy_disable=1`（stock/CFE 正确配置，`data_path_init.c:2085-2098`）。
- 不要改 runner 固件（stock/probe 内嵌固件逐字节一致）。
- 不要加 host PSRAM pool/free-list 软件初始化（stock 不调 `drv_sbpm_default_val_init`，无 host writer）。

---

## 6. 事实 / 猜测清单（便于复核）

| 编号 | 内容 | 性质 | 证据 |
|---|---|---|---|
| F1 | `0xD94/0xD5C` 是 image1 代码入口标签，不是寄存器/变量 | 事实 | `rdd_runner_1_labels.h:32-35`；`runner_fw_1.c` 指令；`rdd_init.c:569-579` |
| F2 | t14 由 QM group8 `rnr_task=14` 在 update FIFO 事件时唤醒 | 事实（配置/机制）/强推断（硬件时序） | `data_path_init.c:2240-2264`；QM group8 raw `00010e01`；update FIFO 定义 |
| F3 | t13 可由 dispatcher VIQ28 credit 消息（target `0xd27e`=RAM `0x13f0`+task13）唤醒 | 强推断（字段文档+target 编码） | `data_path_init.c:1544-1548`；`rdp_drv_dis_reor.h:52`；`XRDP_DSPTCHR_AG.c:1021-1025,1133-1142` |
| F4 | `0x13f4==VIQ28 CREDIT_CNT`；`0x13f8==(CREDIT_CNT-16) mod 4096`；`0x13f0/0x13fc==0` | 事实（stock 动态采样） | `stock-copycredit-traffic.txt`；p112 diff；`rdp_drv_dis_reor.h:47` |
| F5 | host 不写 `0x13f0` 表；p87 poke 无效；credit 由 dispatcher/RNR 运行期更新 | 事实 | `host-init-diff.md` §3.1；`p87poke-summary` |
| F6 | `0x1570` timer_period + `0xB00` ring max_size 由 host coalescing 配置写入，t3 使用 | 事实 | `rdd_cpu_rx.c:226-244`；`rdd_init.c:512-515`；`rdd_data_structures_auto.h:2686-2718,2979-3020` |
| F7 | t13/t14 在 p104/p97 观测窗口内从未被调度；t3 正常循环 | 事实 | p104 trace 三份；p97 pcsample |
| F8 | stage3 init 完成即 q268 PDFIFO 2 pending、UPDATE FIFO 5/5；stock idle 无 pending | 事实 | p100；p105；p112 |
| F9 | probe 默认缺 host buffer 回收闭环（ring17/18+kthread、`rdp_cpu_fill_feed_ring`） | 事实 | `stock-host-extra-copy.md` §5；p110/p112 |
| F10 | stock host 不写 PSRAM pool/free-list、0x400/0x13d0/0x13f0/0x1480/0x16c0/0x1678、DQM tokens | 事实 | 源码 grep + stock/probe 二进制无调用 |
| G1 | t13 在内部 wait（`0x1064`/`0x10D8`）等待 PSRAM buffer/host buffer/credit 等资源 | 推断（无 ISA，仅控制流/上下文/冻结现场） | `runner_fw_1.c` t13 代码；PDFIFO 满/闭环 |
| G2 | t14 的 `c2062e02` 用 R12=0xD9 软件唤醒 t13 | 强推断（模板同构 + 上下文 + vendor wakeup 编码） | t14/t2/t11 固件；`rdd_init.c:578`；`rdd_runner_defs.h:152-158` |
| G3 | PSRAM 窗口/clock gate 异常导致 t13 卡住 | 待验证猜测（p112 观测矛盾，可能只是 peek 别名） | p112 psram 日志；`rdp_drv_psram.c:32-42`；probe clock gate 日志 |
| G4 | 缺失 host buffer 回收/credit 返还是 t13 停住的首要原因 | 高置信猜测（与 p94 不完全矛盾，需完整 kthread 实验） | stock/probe 差异；credit 冻 20；PDFIFO 满闭环 |

---

## 7. 局限

1. 无 RNR ISA/模拟器/反汇编器（vendor/SDK/CFE 均无），t13/t14 指令语义只能由控制流、上下文寄存器绑定、同模板固件和硬件文档推断；`0x1064/0x10D8` 具体等待的寄存器/状态位无法仅靠离线静态分析确定。
2. p104 per-task trace 只覆盖 stage4 安装后的 2 秒窗口；t13/t14 在 stage3 init 期间是否运行过、停在哪个 PC 无 trace 记录（p100 只显示结果 2 pending/5 update 已消费）。
3. p112 PSRAM `0x82600000`/`0x82680000` 镜像矛盾未实测解决；不能据此断言 stock 未写 clock gate，也不能断言 probe 写坏 PSRAM。
4. 各日志来自不同 boot/时间点，DQM popped 有 7/10/16 等不同值；本报告用同一 boot 的 p104 baseline（popped=7、q268 valid=929、UPDATE 5/5）作为主证据。
5. `0x13f8` 的 16-bit 字段布局由 stock 原始 readl 值反推，未找到 RNR credit 消息格式文档；但 5 个采样点与 `(credit-16) mod 4096` 完全一致。

---

## 8. 附：本报告使用的关键日志/分析文件

- `port/xrdp/analysis/stock-host-extra-copy.md`（240 行，stock/probe host 初始化逐函数审查）
- `port/xrdp/analysis/stock-host-extra.md`（207 行，stock 函数偏移/调用链）
- `port/xrdp/analysis/host-init-diff.md`、`cfe-ref.md`、`qm-cm-analysis.md`、`t13-analysis.md`、`wake-analysis.md`、`rxcopy-analysis.md`、`sbpm-copy-analysis.md`
- `port/owrt-test/logs/p100-m3-start-key.txt`、`p104-summary`、`p104-trace-all.txt`、`p104-trace-t13.txt`、`p104-trace-t14.txt`、`p112-img1-diff.txt`、`p112-stock-psram.txt`、`p112-stock-psramregs.txt`、`p112-stock-rnr1-regs.txt`、`p112-probe-rnr1-regs.txt`、`stock-copycredit-traffic.txt`

（报告完）