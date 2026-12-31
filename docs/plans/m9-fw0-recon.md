# M9 CFE stock fw0 / fw1 / fw2 依赖点与最小改动路线复盘（静态）

- 日期：2026-12-29
- 角色：fw0-recon（只读静态调研；唯一产物本文件；未改源码、未构建、未碰板/HA）
- 基线：`work/m9-build/owrt-crysister` HEAD `d9559e98`（工作树有未提交驱动改动）；CFE 源码 `CFE-0034-source/`（`sdkroot/rdp/projects/XRDP_CFE`）
- 任务来源：lead 消息 m03969（时间线树 `m9-fw0-recon`；team 任务板无对应条目，不 claim）
- 约束：本报告只给依赖关系、证据与可执行的最小改动清单；所有写寄存器/上板动作留给 `s3b-impl`
- 标记：`[确]` 源码/反汇编/板测日志实证；`[推]` 由表结构或已证事实推导；`[待核]` 需只读核对
- 关联：`docs/plans/M9-WRAPUP.md`（§0 已把 Type B 收口为 warmup=1 路径，warmup=0 默认 58/59 好）、`docs/plans/M9-tx-stall-typeb-research.md`、`docs/plans/M9-stage2c-research-notes.md`、`docs/plans/M9-stage3-port-map.md`、`docs/plans/m9-irq-recon.md`

---

## 0. 结论速览

1. **三份 CFE stock 固件都是 ACE 编译的 8192-word 微码**（`runner_fw_0/1/2.c`，`firmware_bin/`），每字 32-bit BE；版本串都是 `2.4.0.00000` / `$Change: 00000 $`，非 NOP 字数 444/627/352，最后非 NOP 字 499/705/408（byte 0x7cc/0xb04/0x660）`[确]`（`firmware_bin/runner_fw_{0,1,2}.c:30-32` 及全数组统计）。它们不是 fork 自 SDK 生成物：CFE 自带 `BCM6858_B0_gpl_sources.list:42-44`，由 `data_path_init_basic_data.h` 的 **11745 条 access-log 恢复** 初始化；M9 日志实证 `data_path_init_basic: Restore HW configuration` + `access_log_restore: 11745 entries processed`（`M9-stage2c-research-notes.md:28`）。
2. **M9 现网（stage3=3）使用的是"CFE 已初始化好的三份 stock 固件 + 表"**：驱动不重装 fw，只做 FPM 基址迁移（QM/DQM/BBH_TX/RNR CFG_DDR_CFG、三核 FPM_GLOBAL_CFG `{0x2af0,0xd30,0x1670}`）、XLMAC1/SA、消费者式 RX（core1 ring0@0x3000 + feed@0x0ce0）、TX 写 core2 旧环（0x1380，8×16B 描述符）+ BBH_TX1 SRAM PD `[确]`（`bcm6858_xrdp_main.c:4425-4636, 3854, 4016`）。因此"CFE 依赖点"就是"驱动必须保留/不得误改的隐式契约"。
3. **三份 fw 的分工与入口（byte PC 标签，`rdd_runner_{0,1,2}_labels.h`）** `[确]`：
   - **fw0/core0/DS_TM**：`initialization_task 0x18`、`update_fifo_read_1st_wakeup_request 0x548`、`tx_task_1st_wakeup_request 0x178`、`flush_task_1st_wakeup_request 0x45c`（4 个 LAN tx_task 线程 4..10 共用 0x178；thread1/2 分别为 update_fifo/flush）、`debug_routine 0x8c`；另有 TM action 表三个回调 `scheduling_update_status 0x2c8`、`scheduling_action_not_valid 0x350`、`basic_scheduler_update_dwrr 0x44c`。
   - **fw1/core1/CPU_RX+COPY**：`direct_processing 0x8f8`、`cpu_rx 0x594`、`cpu_rx_update_fifo 0x55c`、`gpon_control 0x958`、`cpu_rx_meter_budget_allocator 0xa6c`、`cpu_rx_copy 0x1b0`、`cpu_rx_copy_update_fifo 0x178`、`debug 0x4c`。
   - **fw2/core2/CPU_TX**：仅 `initialization_task 0x18`、`cpu_tx_1st_wakeup_request 0x178`、`debug_routine 0x4c`。**旧 fw2 没有 thread0/1 的 update_fifo 线程**（`rdd_runner_2_labels.h:4-8`）——这是路线 B 的关键约束。
4. **上下文约定**由 CFE `rdd_init.c` 写完（镜像恢复表也含 CNTXT 897 项/核）：`image_0_context_set`（`rdd_init.c:192-373`，线程 1,2,4..10）、`image_1_context_set`（`:375-468`，线程 0,1,2,13,14；`#ifdef G9991` 的 t0..3 分支不走）、`image_2_context_set`（`:469-551`，只有线程 3）；thread0 的 CPU_TX_UPDATE_FIFO_EGRESS 从未被 `rdd_init.c` 写过（`image_2_context_set` 无此段，旧 fw2 也无代码）`[确]`。
5. **CFE 恢复表对大表是"部分写"**（`[确]`，解析 `BCM6858/data_path_init_basic_data.h` 11745 项得出）：先对三核 MEM **整段清零**（`{2,16384,0x8220/0x8222/0x8224,0}`，各 32 KB）与 **CNTXT 清零**（`{2,2048,0x82218000/0x82238000/0x82258000,0}`，各 8 KB），再稀疏写：core0 MEM 写 127 项（仅 q160..166 调度描述符 0x1800..0x1835、0x1e00 basic sched 前 7 项、0x2a00..0x2a20 action ptr 17 项、0x2a60..0x2a7c global regs 8 项、0x2a95=0xa0、0x2c01..0x2c1e BBH queue 项）；core2 MEM 写 38 项（TX flow 表 0x1200..0x1208 与 0x1300..0x1308 各 9 字节=0x80（entry 0..8 与 256..264，即 port 0 与 port 1 的 flow）、0x1354/0x1360 阈值向量字段、0x1580..0x159c global regs 8 项）；core1 MEM 写 1511 项（RX flow 等）。**不写** core0 的 `0x0000` PD FIFO、`0x1400` complex sched、`0x2000`、`0x2a40` update FIFO、`0x2a80` flush vector、`0x2aa0` aging、`0x2ac0` agg、`0x2ae0`、`0x2af0`（FPM global，host 写）、`0x2a26/27/28/34/38`；也不写 core2 的 `0x15c0/0x1640`（g4 表）、`0x1600/0x1680`（g5 表）、`0x1670`（host 写）、`0x1370` pool map、`0x1368`、`0x1660`。这些"未写"项全是固件运行期状态或 host 负责项（见 §2.4）。
6. **QM 事件→core0 的绑定**（`data_path_init_basic_data.h:2980-2991`，`M9-stage3-port-map.md:37`）：恢复表只配 g0（q160..255，RNR=0/thread1 update_fifo）、g3（q256，core1/task2）、g8（q267-268，core1/task14）。**没有 g4/g5/g6/g7**——因为 CFE 构建定义 `-DCPU_TX_RING`（`make.proj_flags:25`），`data_path_init.c` 里 cpu_tx egress/forward 的 VIQ 与 g4/g5 配置全部包在 `#ifndef CPU_TX_RING` 下（`projects/XRDP_CFE/.../data_path_init.c:1076-1082, 1605-1632`），`rdd_init.c:644-646` 改为 `#ifdef CPU_TX_RING` 直接 wake core2 thread3 并走 CPU_TX ring。
7. **路线 B（QM g4/g5 + `QM_QUEUE_CPU_TX_EGRESS`）** 本质是把 M9 从"旧 fw2 ring DMA"切到"PON/new 设计与 QM doorbell"：需要 (a) 新 fw2（含 thread0 `CPU_TX_UPDATE_FIFO_EGRESS`/thread1 `INGRESS` 及对应新表地址 0x23c0/0x2480/0x2400/0x24c0、0x1e00/0x2340 布局），(b) 整个新布局的 core2 context + MEM 表，(c) g4/g5（驱动已有 `bcm6858_stage3_qm`，`bcm6858_xrdp_main.c:2160-2200`），(d) QB 门铃写 PD（驱动已有：`qm+0x600` indir ctrl / `qm+0x610` wr0..3，`bcm6858_xrdp_main.c:1427-1428, 1754-1768`；`drv_qm_cpu_tx` 见 `port/rdpa-core/rdp_subsystem/rdp_drv_qm.h:240-300`），(e) QM g4 的 `qr` 表（core2 新布局 PD FIFO 0x2480/update 0x23c0）。**不能只在旧 fw2 上补 g4/g5 就通**——旧 fw2 没有 t0/t1 代码（`rdd_runner_2_labels.h`、反汇编仅 t3）`[确]`。
8. **路线 A（自研 core0 微码）** 的现成资产：`rnr-asm.py`（1535 行，v41 汇编/反汇编；`vendor/crysister/bcm685xx-packages/bcm6856-rnr-offload/runner/rnr-asm.py`）、`docs/plans/M9-stage2-rnr-hb.S`（205 行→`bcm6858_rnr_hb_fw.h` 137 words，m9m/m9q 已验证 ITR/dma_wr/host-bridge/RNR→BBH,Q@QM 注入）、crysister 6856 参考 `rnr_host_bridge.S`（378 行）/`rnr_natc_fastpath.S`/`rnr_worker.S`。**缺口**：没有任何 6858 版 DS_TM 功能微码；要替代 fw0，必须重写 update_fifo_read/flush/tx_task/初始化/异常入口 + 与 `0x1800/0x1e00/0x2a00/0x2a40/0x2a80/0x1d00/0x1400/0x2000` 全部表契约及 QM `bb_msg` 协议（见 §2.1）。工作量估计见 §4.2。
9. **推荐顺序**：短期仍建议 **保持 stage3=3 + 用启动顺序/检测规避 Type B**（已由 warmup 路径解释 58/59 好）；若必须消除对旧 fw2 ring 的依赖，先做 **路线 B 的最小 PoC**（三个 fw/表/context 整体切换，风险集中）；路线 A 仅在"需要多口/新特性、或 CFE 不可控"时再做，且应以"仅替换 core0 + 保留 core1/2 stock"为第一阶段目标（不必一次重写两个核）。

---

## 1. CFE stock 固件概览与装载

### 1.1 二进制

| 项 | fw0 (image0) | fw1 (image1) | fw2 (image2) |
|---|---|---|---|
| 文件 | `firmware_bin/runner_fw_0.c` | `runner_fw_1.c` | `runner_fw_2.c` |
| 字数 | 8192 | 8192 | 8192 |
| 非 NOP 数 | 444 | 627 | 352 |
| 最后非 NOP 字 (byte) | 499 (0x7cc) | 705 (0xb04) | 408 (0x660) |
| 版本串 | 2.4.0.00000（`:30`） | 2.4.0.00000 | 2.4.0.00000 |
| 标签表 | `rdd_runner_0_labels.h`（20 行） | `rdd_runner_1_labels.h`（24 行） | `rdd_runner_2_labels.h`（12 行） |
| 运行核 | core0 | core1 | core2 |
| 线程数/线程号 | t1 update_fifo, t2 flush, t4..t10 LAN0..LAN6（t0 budget 在 G9991 分支外无上下文） | t0 direct, t1 cpu_rx, t2 rx_update_fifo, t13 copy, t14 copy_update_fifo（t3 meter 在 `#if 0`） | t3 cpu_tx（t0/t1 仅新/PON fw 有） |

- 装载：`drv_rnr_load_microcode()`（`drivers/rdp_subsystem/xrdp/rdp_drv_rnr.c:138-199`）先 `MEMSET_32(..., RNR_NOP_OPCODE=0xFC000000)` 填满 8192 字，再逐字写非 NOP；`drv_rnr_mem_init()`（`:121-136`）清零 `RNR_MEM` 和 `RNR_CNTXT`；`drv_rnr_load_prediction()` 装 predictor 固件；`rdd_init.c:177-189` 写 global_regs[1]=1（`global_regs[2]/[4]` 被注释，见 §2.4）。
- 在 GPL CFE（板上 stock）里，上述 mem/inst/ctx 初始化以 `data_path_init_basic_data.h` 的访问日志形式固化；由 `drivers/rdp_subsystem/xrdp/data_path_init_basic.c:51-62`（`#include "data_path_init_basic_data.h"` → `access_log_restore(init_data)`）执行。`BCM6858_B0_gpl_sources.list:42-44` 明确包含该表与 `data_path_init_basic.c`。非 GPL 构建则走 `data_path_init.c:1787-1870` 的完整软件初始化（`qm_init`/`runner_init`/`bbh_*`/`dispatcher_reorder_init` 等）；板端日志证明跑的是前者 `[确]`。

### 1.2 CFE 初始化链（非 GPL 路径，用于理解每块配置由谁做）

`_data_path_init(…,0)`（`data_path_init.c:1787-1836`）：`ubus_bridge_init → bbh_profiles_init → fpm_init → qm_init → runner_init → bbh_rx_init → bbh_tx_init → sbpm_init → cnpl_init → dma_sdma_init → dispatcher_reorder_init → (natc/hash) → rdp_block_enable`。
`runner_init`（`:836-1040+`）：`drv_rnr_cores_addr_init; drv_rnr_mem_init; drv_rnr_load_microcode; drv_rnr_load_prediction; drv_rnr_set_sch_cfg;`*[DS_TM core 用 4SP_12RR]* → `rdd_data_structures_init()`（`rdd_init.c:606-660`：`rdd_local_registers_init` → `rdd_cpu_if_init` → `rdd_ag_ds_tm_first_queue_mapping_set(160)` → `rdd_bbh_queue_init` → 使能 q256.. → `rdd_tx_flow_enable(0..8)` → `rdd_proj_init` → `rdd_tm_actions_proj_init` → `rdd_cpu_proj_init`）→ `rnr_frequency_set` → `parser_init` → powersave quad time_counter=0x20 → profiling → ...
`qm_init`（`:1902-2261`）配 QM 通用 + **g0（DS q160..255，core0/task1）、g3（CPU_RX q256，core1/task2）、g8（RX_COPY q267..268，core1/task14）**，另有 `#ifndef CPU_TX_RING` 的 g4/g5（CPU_TX_EGRESS/INGRESS q257/258，`:1605-1632`）、`#ifdef CONFIG_DHD_RUNNER` 的 g6/g7、`#ifdef CONFIG_BCM_SPDSVC_SUPPORT` 的 g9 与 `#ifdef G9991` 的 g10（第二 DS 组）；CFE 6858 板上实际生效的是 g0/g3/g8（GPL 恢复表 `:2980-2991` 同）。
**结论：这些不是 M9 驱动可随意重放的部分**；驱动若调用 `data_path_init()`（M8 probe 模式）会全套重来并顺带覆盖 CFE 遗留状态，风险大（M9 路线刻意避免）。

---

## 2. 依赖点清单（按固件）

### 2.1 fw0（core0，DS_TM）— CFE stock `runner_fw_0.c`

- **入口/线程**：`update_fifo_read_1st_wakeup_request 0x548`（t1）、`flush_task 0x45c`（t2）、`tx_task 0x178`（t4..t10，每线程 = 一个 LAN/BBH_TX 实例）、`initialization_task 0x18`、`debug_routine 0x8c`；trap 保存 r0..r31 到 `0x1d80..0x1df8`（`IMAGE_0_REGISTERS_BUFFER`），`rd_trap_sr`/`ext`，异常后 `trap_ret` 回入口 `0x0c`。
- **MEM 表（image0，`rdd_runner_defs_auto.h:42-160`）**：
  - `0x0000` PD FIFO 320×16B（2 槽/队列）；`0x1400` complex scheduler 16 项；`0x1800` 调度队列描述符 160×8B（q160..166 由 CFE 填 7 项，byte0 bit5=prefetch_pd、bit4=enable、byte1 bbh_queue_idx、byte2 sched idx、byte3 q bitmap、byte4 rate limiter idx、byte5 quantum、u16@6 deficit）；`0x1d00` flow cntr 64 项；`0x1d40` BBH TX egress counter 8 项；`0x1e00` basic scheduler 32 项（前 7 项由 CFE 填）；`0x2000` rate limiter 128 项；`0x2800` profiling trace；`0x2a00` TM action ptr 17×2B（[0]=0x44c,[1..15]=0x350,[16]=0x2c8，`rdd_init.c:664-682`）；`0x2a22` budget timer；`0x2a24` BB dest；`0x2a26/0x2a27` flush flags；`0x2a28` BBH TX queue ID 2×4B（bytes_in_bbh[31:8], queue[7:0]）；`0x2a30` flush dispatcher credit 3 项；`0x2a3c` task idx；`0x2a40` update FIFO 8×4B；`0x2a60` global regs 8×4B；`0x2a80` flush vector 5×4B；`0x2a94` dummy；`0x2a95` first queue mapping=160；`0x2aa0` aging vector 5×4B；`0x2ac0` aggregation context 5×4B；`0x2ae0` rate limiter valid 4×4B；`0x2af0` **FPM_GLOBAL_CFG（host 写：base_lo/hi + asr8=2）**；`0x2c00` BBH queue table 8×4B。
- **CNTXT 约定**（`rdd_init.c:197-300`）：t1 r16=0x548<<16、r14=complex_sched|aging<<16、r12=PD_FIFO<<16、r11=update_fifo、r10=BB_ID_QM_RNR_GRID(27)|BBH_QUEUE<<16、r9=sched_queue|basic_sched<<16；t2 r16=0x45c<<16、r12=PD_FIFO、r11=aging、r9=aggregation；t4..t10 r16=0x178<<16、r12=BBH_TX_EGRESS_COUNTER(每线程偏移)、r11=BB_ID_TX_XLMAC*|complex_sched<<16、r10=PD_FIFO|rate_limiter<<16、r9=sched_queue<<16、r8=BBH_QUEUE|basic_sched<<16。
- **固件依赖的外部配置**：QM g0（q160..255，bb=0/core0，task=1/update_fifo；`rdd_data_structures.c` / 恢复表 `data_path_init_basic_data.h:2980-2991` 三组 g0/g3/g8）、BBH_TX EGRESS 实例的 `RNRCFG_1/2`（`rdp_drv_bbh_tx.c:1350-1364,1450-1474` 取 `get_ds_tm_rnr_id * 2`）、dispatcher reorder 的 VIQ（CPU_TX egress VIQ 17 + DISP_REOR_VIQ_CPU_TX_FORWARD=18 被 `#ifndef CPU_TX_RING` 剪掉）等。
- **缺失后果**：无 fw0 或 fw0 表被清零 → DS 队列 q160..166 无法被调度/EBR；M9 里表现为 TX ring 被消费、q161 PDFIFO 不动、BBH_TX1 无包（与 Type B 坏 boot 现象同型，但坏 boot 时 fw0 仍在、仅状态坏）。`0x2a26`（flush flag）非 0 会走 flush 分支；`0x2a40` update fifo 环 wr/rd 失衡会让 t1 反复处理同一事件。

### 2.2 fw1（core1，CPU_RX + CPU_RX_COPY）

- **入口**：t0 direct 0x8f8、t1 cpu_rx 0x594、t2 rx_update_fifo 0x55c、t13 copy 0x1b0、t14 copy_update_fifo 0x178、t4 meter 0xa6c（`#if 0` 无上下文）、t? gpon_control 0x958（`rdd_runner_1_labels.h`）；debug 0x4c；trap handler 同型。
- **MEM 表（image1，`rdd_runner_defs_auto.h:162-370`）**：`0x0000` RX flow 320 项（LAN1 flow 289，vport 1；295 为 port4，见 `m9-multiport-recon.md` §0）、`0x0280`/`0x0700` meter 表、`0x0a00` copy PD FIFO 4 项、`0x0b80` update fifo、`0x0ba0` copy dispatcher credit、`0x0bc0` copy update fifo、`0x0c00` PD FIFO 2 项、`0x0c20/0x0c60/0x0ca0` reason/TC 表、`0x0ce0` **feed ring 描述符**、`0x0d00` vport→cpu obj、`0x0d30` **FPM_GLOBAL_CFG（host 写）**、`0x0d4a` feed int threshold、`0x0e00/0x0e80` recycle shadow rd/wr idx、**`0x3000` CPU ring descriptors 16 项**（ring0 描述符表，1 项=16B/描述符；实际 1024 槽 ring 由 `ring0` 基址指向 host 缓冲区，描述符表只存首址/大小等）。
- **CNTXT 约定**（`rdd_init.c:437-467`）：t0 r9=RX_FLOW<<16|0、r10=DISPATCHER_REORDER(18)、r11=QM_QUEUE_CPU_RX_COPY_EXCLUSIVE|EPON_SCRATCH<<16、r16=direct 0x8f8<<16|direct PD 0x3a0；t1 r16=0x594<<16、r14=00?（`CPU_RX_SCRATCHPAD(0x400)` | `PSRAM_GET_NEXT(0xb30)<<16`）、r12=`0x3000`、r11=`0x0c00` | `0x0600<<16`；t2 r16=0x55c<<16、r12=(1<<4)+9、r11=`0x0b80`；t13 r16=0x1b0<<16、r14=same、r12=0、r11=`0x0a00` | `0x0ba0<<16`；t14 r16=0x178<<16、r12=(13<<4)+9、r11=`0x0bc0`。
- **依赖的外部配置**：QM g3（q256→core1/task2，`RNR_CONFIG=0x00010201`? 板上 g3 RNRC=0x00010200 系列、`QCFG=0x01000100`、`PDFIFO=0x0c00>>3`、`UPDATE=0x0b80>>3`，见 `M9-WRAPUP.md` §3）、g8（q267-268→core1/task14，`PDFIFO=0xa00>>3`、`UPDATE=0x0bc0>>3`）、dispatcher reorder RX VIQ；XLMAC/BBH_RX 实例 0/1 的 `RNRCFG`（`cpu_rx_runner_image` core1）。
- **host 契约（M9 已在用）**：ring0 在 `core1 MEM+0x3000`（1024 desc，`size=16 num=32`? 见 `M9-WRAPUP.md:123`）；feed 在 `+0x0ce0`（512 desc，8B）；host 写 feed 槽前必须看 fw 消费指针（`fd+12`），`(W+1)%N != R` 才能写；满态 = `(W-R)%N == N-1`；写完推进 `fd+6` 的 W（`bcm6858_xrdp_main.c:4016-4200` 的 `feed_put`/`feed_flush`）。**不动 host 消费逻辑时 fw1 可继续跑**。
- **缺失后果**：无 fw1 或 context 被清 → LAN1 RX 停止（ring0 不再被写/回收环停）；M9 已实证 m9y 的 feed 满态 W=R 会让 fw 永停（`M9-WRAPUP.md:130-131`）。

### 2.3 fw2（core2，CPU_TX）— CFE stock `runner_fw_2.c`（旧）

- **反汇编事实**（`/tmp/fw2.dis` / `fw2_cfe.dis`，本仓库此前的 `/tmp` 产物；已逐条核对）`[确]`：
  - w0 `jmp 6`；w3 `jmp 0x13`；w6..trap/init：`ld.w r1,[0x1584]`（global regs r1=1）、`ld.d r2..r6`、`r8=0x01000100`(BX?), `io_cfg` 0x2402/0x2602 → `ctx_sleep 0`；`debug_routine` 0x4c 保存 r0..r30 到 `0x1500`（`IMAGE_2_REGISTERS_BUFFER`），读 trap SR 取 task idx → `0x1364`。
  - **t3（byte 0x178，w94）是唯一的业务线程**：`movi r11,0xc8`/`movi r12,0x128`（scratchpad 槽基址/步长？待核 `[待核]`）→ 读 `[r8]`/`[r8+8]`（`IMAGE_2_CPU_TX_RING_TABLE` 0x1380 中描述符）→ `bclr r20,31`（valid）→ `ext` 取字段 → `ld.b r11,[0x1200+r12]`（TX flow 表查 `lan`/flow）→ `dma_rd r20,r22,r19,flags=0x00/0x07`（从 host DDR 抬包数据；0x07 为 8B 对齐变体）→ `st.w r0,[r11+4]` 等写临时字段 → `bb_msg r0,r29,r14,b13=1,cmd=0x01`（r29=0x30；BB_ID 0x30?）→ `bb_msg …cmd=0x04` → `dma_wr r27,r20,r30,mode=2`（写 FPM/BBH）→ 循环 `ctx_sleep 0x02c0,6`（唤醒点 0x2c0=w176）→ 之后（w220+）`ffs` 找空槽、`ld.b r17,[0x1370+r17]`（FPM pool 映射）、`movi r18,0x12`(=18 `BB_ID_DISPATCHER_REORDER`) / `0x17` 等，`bb_msg r0,r18,r24,b13=0,cmd=0x01`，最后 `ctx_sleep 0x03b8,6`。
  - 结论：旧 fw2 t3 自己是"CPU_TX ring 消费 + DMA 拷贝 + 经 dispatcher/QM/BBH 发送"的一体化引擎，**不依赖 QM g4/g5**；它把描述符按 `first_level_q` 送进 dispatcher reorder（VIQ 17/18）→ QM → core0 DS_TM 的 q161 → BBH_TX1（这就是 M9 现路径 `M9-WRAPUP.md` §4 的机制）。
- **MEM 表（image2，`rdd_runner_defs_auto.h:362-480`）**：`0x0000` CPU_TX scratchpad 512×?、`0x1000` trace、`0x1200` TX flow 320 项（`0x1202`=flow 字段）、`0x1340` 阈值向量 9 项、`0x1364` task idx、`0x1368` recycle irq id、`0x1370` FPM pool map 16 项、`0x1380` CPU_TX ring 8×16B（旧布局；M9 用 ring，CFE 停机时消费指针停在 slot4，`M9-WRAPUP.md:120`）、`0x1400` recycle SRAM PD FIFO 16 项、`0x1500` regs buffer 32×4B、`0x1580` global regs 8×4B、`0x15a0` FPM reply、`0x15c0` **g4 egress update FIFO 8 项**、`0x15e0` egress dispatcher credit、`0x15f0` ingress dispatcher credit、`0x1600` **g5 ingress update FIFO 8 项**、`0x1620` recycle ring desc、`0x1630` recycle index、`0x1640` **g4 egress PD FIFO 2 项**、`0x1660` rx irq id、`0x1668` recycle irq counter、`0x1670` **FPM_GLOBAL_CFG（host 写）**、`0x1680` **g5 ingress PD FIFO 2 项**、`0x1700` recycle scratch、`0x1780/0x1800` recycle shadow rd/wr idx。
- **CNTXT 约定（旧）**（`rdd_init.c:482-488`）：仅 t3 —— r16=`0x178<<16`、r8=`IMAGE_2_CPU_TX_RING_TABLE_ADDRESS(0x1380)`、r9=`(BB_ID_DISPATCHER_REORDER + (DISP_REOR_VIQ_CPU_TX_EGRESS<<6))<<16`、r10=3。
- **fw2 依赖的外部配置**：core2 ring 0x1380（host 写描述符）、`0x1200` TX flow（CFE 恢复表写 9 项，其余由驱动/xrdp 配置；M9 驱动/CFE 恢复 `flow[0x1302]=0x80` 对应 port1）、`0x1300` 阈值向量、`0x1580` global regs r1=1、`0x1670` FPM global（host 写 base/asr8）、`0x1370` pool map（M9 驱动/CFE 写? `[待核]`，见 §2.4 表）、dispatcher VIQ 17/18、QM q161（DS_TM 出口）链、BBH_TX 实例（`RNRCFG` 取 `cpu_tx_runner_image` 的 RNR id）。
- **CFE `qm_init` 对 g4/g5 的字段编码与 M9 `stage3_qm` 对照**（`:1605-1632`，字段位来自 `XRDP_AG.h:703-796`）：`RUNNER_GRP_RNR_CONFIG` 在 `+0x0`（`RNR_BB_ID[5:0]`、`RNR_TASK[11:8]`、`RNR_ENABLE bit16`）、`QUEUE_CONFIG +0x4`（`START[8:0]`、`END[24:16]`）、`PDFIFO_CONFIG +0x8`（`BASE_ADDR` 位于 bit3，`SIZE` 位于 bit16）、`UPDATE_FIFO_CONFIG +0xc`（同）。CFE：`pd_fifo_base = IMAGE_2_CPU_TX_EGRESS_PD_FIFO_TABLE_ADDRESS >> 3`、`upd_fifo_base = ...UPDATE_FIFO_TABLE_ADDRESS >> 3`、`pd_fifo_size = qm_pd_fifo_size_2`（**枚举值 0**）、`upd_fifo_size = qm_update_fifo_size_8`（**枚举值 0**）、`rnr_bb_id = get_runner_idx(cpu_tx_runner_image)(=2)`、`rnr_task = 0`（g4）/`1`（g5）、`rnr_enable=1`。**结论**：`BASE_ADDR` 左移 3 后寄存器值恰为地址原值（如 0xc00），`SIZE=0` 是枚举默认（2 项/8 项），故 M9 驱动写 `0x1640/0x15c0`、`0x1680/0x1600` 与 `0x00010002`/`0x00010102`、`0x01010101`/`0x01020102` 与 CFE 编码**一致**（`[确]`；先前「漏写 size」的判断已更正为：无需写 size 位）。
- **新/PON fw2**（`port/xrdp/gen-src/rdp_subsystem/runner_fw_2.c`）：t0=`CPU_TX_UPDATE_FIFO_EGRESS`、t1=`CPU_TX_UPDATE_FIFO_INGRESS`，入口/新表地址 `0x1e00`（TX flow？）/`0x2340`（阈值）/`0x23c0`（egress update）/`0x2480`（egress PD FIFO）/`0x2400`（ingress update）/`0x24c0`（ingress PD FIFO）；新布局 core2 的 `0x1e00` 起才是 TX flow（旧 0x1200 空出）。**两套 layout 互不兼容**（见 `M9-WRAPUP.md` §3 表、`M9-stage2c-research-notes.md`、`bcm6858_xrdp_main.c:1860-1873` 的 `bcm6858_ds_old`/`bcm6858_ds_new`）。

### 2.4 依赖矩阵：各块由谁写（CFE 恢复表 / 运行期 / host）

| 资源 | CFE 恢复表（GPL） | CFE 运行期（非 GPL） | M9 host（stage3=3） | 缺了会怎样 |
|---|---|---|---|---|
| core0..2 INST (8192 字) | 445/628/353 条（含 NOP 填充的 sparse 写） | `drv_rnr_load_microcode` | 不重写 | 无固件/错固件 |
| core0..2 CNTXT (t0..15 + t128..143 模板，各 897) | 有 | `rdd_local_registers_init` | 不重写（m9j/m9n 有快照/恢复） | 线程入口丢失；EN=1 时不可读 |
| core0 MEM：0x1800/0x1e00/0x2a00/0x2a60/0x2a95/0x2c00（部分） | 127 项 | `rdd_data_structures_init` 等 | 不改（stage3_tbl=0） | DS 调度错/不调度 |
| core0 MEM：0x0000 PD FIFO、0x1400、0x2000、0x1d00、0x1d40、0x2a28、0x2a40、0x2a80、0x2aa0、0x2ac0、0x2ae0 | **不写**（运行时由 fw/QM 演进；0x1d00/0x1d40 等为 fw 维护） | 同左（运行时写） | 仅诊断读（0x2a28 只读不改） | 非致命（fw 初始为 0、运行中填充）；但 **0x1808 的 prefetch_pd 若在写入前被半写/半翻 → 症状** |
| core0 MEM：0x2af0 FPM_GLOBAL_CFG | 不写 | `fpm_init`/初始化设置 | **host 写**（`stage3` 迁 FPM，`bcm6858_xrdp_main.c:4490-4560`） | fw0 dma 地址换算错 → TX 不到 DDR/FPM |
| core0/c1/c2 global_regs 0x2a60/0x0b40/0x1580 | 写（r1=1） | `rdd_global_registers_init` | 不写 | fw init 读到 0（可能走异常） |
| core1 MEM 0x0000 RX flow/0x0a00/0x0b80/0x0bc0/0x0c00/0x0ce0/0x0d00/0x0e00/0x0e80/0x3000 | 1511 项 | `rdd_data_structures_init`/`rdd_cpu_if_init` | 只写 ring0/feed 内容 + 读 | RX 停/丢包 |
| core1 MEM 0x0d30 FPM_GLOBAL_CFG | 不写 | 初始化 | **host 写** | fw1 回收/FPM 错 |
| core2 MEM 0x1200/0x1300 TX flow、0x1354/0x1360 阈值、0x1580 global regs | 38 项 | 初始化 | 只读诊断 | TX flow/阈值错 |
| core2 MEM 0x1380 ring | 不写（空） | 初始化（0） | **host 写描述符**（`stage3_send_arp` 等；最终 netdev tx 用 ring） | 不消费/无 TX |
| core2 MEM 0x1670 FPM_GLOBAL_CFG | 不写 | 初始化 | **host 写** | fw2 dma 地址错 |
| core2 MEM 0x15c0/0x1640/0x1600/0x1680 (g4/g5) | **不写** | `#ifndef CPU_TX_RING` 才写 | 只有 `stage3_tbl=1` 写（`bcm6858_stage3_qm`） | 旧 fw2 不读它们；路线 B 必须 |
| QM g0/g3/g8 群组寄存器 | 写（`data_path_init_basic_data.h:2980-2991`：g0 RNRC=0x00010100, QCFG=0x00ff00a0, PD=0, UPD=0x2a40；g3 RNRC=0x00010201, QCFG=0x01000100, PD=0xc00, UPD=0xb80；g8 RNRC=0x00010e01, QCFG=0x010c010b, PD=0xa00, UPD=0xbc0） | `qm_init`/`bbh_*_init` | 不写（stage3_tbl=0） | DS/RX 路断 |
| QM g4/g5 | **不写**（`#ifndef CPU_TX_RING` 剪掉） | 同上 | `stage3_tbl=1` 写；但 fw2 旧无 t0/t1 → 无效 | 路线 B 需 fw2 新 |
| QM `ENABLE_CTRL=0x307`/`FPM_BASE`/`DQM BUF_BASE` | 写（0x307 等） | `qm_init` | `stage3_reloc` 迁 FPM base | FPM 池错 |
| BBH_TX 实例 RNRCFG/PDBASE/DDRTMBASE | 写（DDRTMBASEL=0x0f000000） | `bbh_tx_init` | host 迁 DDRTMBASEL/H（`:4560` 前）+ `bcm6858_stage3_lport` | 无 TX |
| XLMAC1 SA/MAC | 不写（0） | — | host 写（`stage3` `XLMAC1 TX_MAC_SA/RX_MAC_SA`） | 帧被丢/错源 MAC |
| dispatcher VIQ 17/18 | 写 | `dispatcher_reorder_init` | 不写 | 调度缺环 |
| DQM 288 队列 CFGB 使能 | 写（全 0x80000000） | `dqm_init` | 局部（`stage2_s2_6b` 才动） | pop 回调不触发 |
| RNR `CFG_DDR_CFG`（DDR dma base） | 写 | `drv_rnr_dma_cfg` | host 写（`stage3` 循环） | dma_rd/wr 地址错 |

- 补充：`rdd_init.c` 的 `global_regs[2]`（`CPU_RECYCLE_SRAM_PD_FIFO_ADDRESS`）与 `global_regs[4]`（`VPORT_CFG_TABLE`）在 CFE 被注释（`rdd_init.c:180-183`），在 gen-src/new 里被置位——两版 fw 对这两个 global 用法不同，跨版本混用会异常 `[待核]`。
- M9 驱动 `stage3=3` 实际不写 core0 DS 表（`stage3_tbl=0` 默认，`bcm6858_xrdp_main.c:263, 4599-4605`）；仅 `stage3_reloc=1` 时改 FPM 基址族 + BBH_TX DDRTMBASE + RNR CFG_DDR_CFG（`bcm6858_stage3` `:4425-4590`）。

---

## 3. 对 M9 现状的映射（为什么 stage3=3 能跑、哪里脆）

1. stage3=3 依赖 CFE 已装好：fw0/fw1/fw2 + CNTXT + core0 7 个 schedq 描述符/3 个 action 指针/7 个 basic sched、core1 RX flow/ring0/feed、core2 TX flow 9 项/阈值/global、QM g0/g3/g8、DQM 288 队列使能、BBH_RX0/1、dispatcher VIQ。驱动只做 `bcm6858_stage3_setup()` 的 FPM 迁移 + XLMAC1 + 消费者/生产者 + `bcm6858_stage3_qm`（仅 `stage3_tbl=1`）`[确]`（`bcm6858_xrdp_main.c:4425-4636`）。
2. 这也是为什么 **不能随手调 `xrdp_power_reset()` 或 vendor `data_path_init()`**：会重写/覆盖 CFE 遗留（且 M9 驱动没有调用 `ag_drv_*` 系列 QM/DQM/BBH 初始化的代码路径）；`M9-WRAPUP.md` §3 已记录 `xrdp_power_reset` 后需重跑全套初始化链。
3. Type B 现有两类恢复失败（`M9-tx-stall-typeb-research.md` §7、`M9-WRAPUP.md` §0）：① 0x1808 prefetch_pd 与 0x2a28 是 fw 私有运行态，不是配置，写回无因果；② QM q161 的 PDFIFO WR≠RD（**QM 持有的 PDFIFO 指针**，不是 core0 MEM）指向 QM→fw 的 `bb_msg` 协议中"已发未回收"的半截；③ 坏 boot 时 core0 `THR=1`、`PROF=0x6000` 正是 q161 的 update_fifo 线程（t1），说明事件已到 core0 但未完成回程。
4. `m9-irq-recon.md` 结论（可引用）：stock CFE fw1 无 t3 `interrupt_coalescing`（`rdd_runner_1_labels.h` 无符号、`image_1_context_set` 只设 t0/1/2/13/14、`-D_CFE_REDUCED_XRDP_` 使 `rdd_cpu_if_init` 空），真中断需 PON fw1 + core1 表移植；当前 3 ms poll 在 ~3.5 kpps 下足够。本报告不改变该结论。
5. **fw0 的哪些线程实际在动**：M9 现网 TX 路径经 `dispatcher reorder VIQ 17/18 → QM q161 → core0 t1 update_fifo（0x548）→ DS_TM 出口 → BBH_TX1`；`tx_task 0x178`（t4..t10）是每个 BBH_TX1 口自己的取包线程（LAN1=t5 之一）；`flush_task 0x45c` 只在 flush 事件时唤醒（m9 系列日志 0x45c 唤醒记录可作证）。因此 **fw0 的 t1 与 t4..t10 都参与 LAN1 TX**，路线 A 不能只实现一个偷懒路径。

---

## 4. 两条路线的最小改动清单

### 4.1 路线 B：QM g4/g5 + CPU_TX_EGRESS（切到 PON/new 设计）

**目标**：host 写 PD 到 QM q257（`QM_QUEUE_CPU_TX_EGRESS`）doorbell → core2 新 fw2 t0（`CPU_TX_UPDATE_FIFO_EGRESS`）经 `0x23c0` update FIFO/`0x2480` PD FIFO → `bb_msg` 让 QM 出 BBH_TX1；不再依赖 core0 DS_TM 与旧 ring。

**最小必需清单**（按依赖顺序）：
1. **固件与布局成套切换**：core2 换 `port/xrdp/gen-src/rdp_subsystem/runner_fw_2.c`（新 fw2，t0=CPU_TX_UPDATE_FIFO_EGRESS、t1=CPU_TX_UPDATE_FIFO_INGRESS、t2=CPU_RECYCLE、t3=CPU_TX_EGRESS…）；同时 core2 MEM 表地址使用 new 布局（`bcm6858_ds_new`: flow 0x1e00、thresh 0x2340、g4 PD 0x2480/upd 0x23c0、g5 PD 0x24c0/upd 0x2400）。**若只换 core2，core0/core1 是否需同步换新 fw？** 从 `data_path_init.c:2170-2196`（gen-src）看 g4/g5 配置引用 `IMAGE_2_CPU_TX_EGRESS_PD_FIFO_TABLE_ADDRESS` 与 `IMAGE_2_CPU_IF_2_CPU_TX_UPDATE_FIFO_EGRESS_THREAD_NUMBER`，core1 的 RX 表（flow/ring/feed）在新布局下地址不同（需整体 new 布局）；因此**建议三核/new 布局整体切换**，至少 core2 的 CNTXT+表须全套 new `[推]`。
2. **core2 CNTXT**（`image_2_context_set` new 版，参考 `port/rdpa-core/rdd/rdd_init.c` 对应段）：t0/t1 的 r16 = 各自 wakeup 标签（新 fw2 0x9e4 / 0xa24 等）、r8/r9/r10/r11/r12/r16 依新表地址；**旧 fw2 CNTXT 仅 t3 有效**（§2.3）。
3. **QM g4/g5**：驱动已有 `bcm6858_stage3_qm`（`bcm6858_xrdp_main.c:2160-2200`）写 g4/g5 的 `PDFIFO/UPDATE/QCFG/RNRC`（旧值为 g4 `0x00010002`/`0x01010101`、g5 `0x00010102`/`0x01020102`）；需确认 `PDFIFO_CONFIG` 编码（base>>3）与 new 布局地址对应（补充：g4 的 `rnr_task` 必须为 0（t0），g5 为 1（t1）；`rnr_bb_id=2` 是 core2 的 BB_ID_RNR? 还是 QM 的 BB_ID_QM_BBHTX=28? **先核对** `rnr_bb_id` 取值：M9 驱动写法与 CFE `get_runner_idx(cpu_tx_runner_image)` 对应（CFE 函数返回 core→BB_ID_RNR 索引，见 `data_path_init.c:1613-1618`）`[确]` — M9 的 `2` 即 core2 的 RNR 索引）。
4. **host TX**：把 `bcm6858_stage3_send_arp`/`tx_ring` 改成对 q257 写 PD（参考驱动已有的 S2-6b doorbell 代码 `bcm6858_xrdp_main.c:1754-1768`：4×BE word 写 `qm+0x610..0x61c`，`qm+0x600` 写 `q | (1<<16)`（QUEUE_NUM[8:0], CMD=1 write），轮询 DONE bit24/ ERROR bit25）。`RDD_CPU_TX_DESCRIPTOR_DTS` 布局：`w0 = valid|first_level_q<<22|…`、`w1 = len`、`w2 = lan<<26 | wan_flow_source_port<<18`、`w3 = bn0`（见 M8 `xrdp_m3_probe_main.c:2052` 与 M9 S2-6b）。**反向路径**：需要 core2 t2/t3 + BBH_TX1 + recycle 链路（recycle ring 0x1620、irq id 0x1660 等），不要只做去程。
5. **QM 队列 257/258 自身**：需配置 `QM_QUEUE_CPU_TX_EGRESS`（257）的 q context（`QM+0x800+257*4`? 间接配置 `ag_drv_qm_q_context_set`）以及 `DQM` 队列使能、`QM_EGRESS_FLUSH_QUEUE`；CFE 恢复表是否覆盖 q257/258 的 q_context（`M9-stage3-port-map.md:37` 只列 group 寄存器；需要补查 `data_path_init_basic_data.h` 中 q257/258 的 q_context 与 DQM CFGB 项）`[待核]`。
6. **风险**：new 布局与旧 QM/BBH/DS_TM 表地址、旧 CFE 的 BBH_TX/DS_TM 初始化可能不兼容（core0 若仍用旧 fw0，而 core2 用新 fw2，new fw2 的 `0x1e00` 等表与 core0 的旧表重叠冲突？core2 的 `0x1e00` 与 core0 的 `0x1e00` 是不同物理 SRAM（不同核），冲突不存在；但 core2 旧的 `0x1380` ring 不再被使用）。**必须先在 M8/gen-src 环境里把 core0/core1/core2 三份 new fw 的 context+表跑通**（M8 probe 已跑过 full `data_path_init()`；可复用其寄存器轨迹），再迁到 M9 驱动 `[推]`。

**若不做全套 new，替代的"半路 B"**：在旧 fw2 上自写 t0/t1 微码实现 QM q257/258 的 update_fifo/PD_FIFO 处理（沿用旧布局 0x15c0/0x1640/0x1600/0x1680 地址与旧 fw2 t3 的 `bb_msg` 约定）。这等于路线 A 的缩小版，需要自行实现 QM↔RNR `bb_msg` cmd=0xa/0x3 协议（参考 fw0 t1 disasm 与新 fw2 t0 disasm），**不推荐作为第一步**。

### 4.2 路线 A：自研 core0 微码（替代 CFE stock fw0）

**可用资产** `[确]`：
- `vendor/crysister/bcm685xx-packages/bcm6856-rnr-offload/runner/rnr-asm.py`（1535 行；`asm`/`disasm` 子命令，支持 `.org`、标签、`--pad-words`、`--symbol`、`-f c` 输出 C 数组；CFE 三份 fw 的反汇编即出自它，opcode 表来自 clean-room v41 ISA；`bset/bclr` 等少数 op 标注 `UNVERIFIED`）。
- `docs/plans/M9-stage2-rnr-hb.S`（205 行）→ `bcm6858_rnr_hb_fw.h`（137 words；`bcm6858_xrdp_main.c:...` 内联为 `bcm6858_rnr_hb_fw`）：已验证 core0 装载、入口/trap、`dma_rd/wr`、`bb_msg` 注入 BBH/QM、IRQ 触发等（m9m/m9q/m9r）。
- crysister 6856 参考：`rnr_host_bridge.S`（378 行：vec_boot/trap/rx_entry/tx_entry，RX/TX ring、host tx ring 64×16、SBPM free、WAN T-CONT、IRQ via UBUS）——展示了"用自研微码完整接管数据面"的规模；`rnr_natc_fastpath.S`（2599 行）、`rnr_worker.S`（3820 行）为更大参考。
- 已有 M9 驱动 `mw`/`rw`/`wake`/`c0snap`/`c0restore`/`c0dump`/`bcm6858_rnr_load_fw()`?（`bcm6858_rnr_hb_fw` 的下载封装见 `bcm6858_xrdp_main.c` `stage2` / S2 系列）——自研微码的"装载/引导/诊断"链路已经打通。

**必须实现的 fw0 等价行为（若替代 fw0）**：
1. 入口/trap：w0/3 向量、init（读 global regs 0x2a64..、io_cfg 0x2402/0x2602、sleep）、debug/trap（保存 r0..31→0x1d80..、读 SR、按 task idx 分发、trap_ret）。
2. t1 `update_fifo_read`：读 `0x2a95`(=160 first_q)、`0x2a26` flush flag、`0x2a40` update FIFO；normal 路径消费 update 事件→更新 0x1800 desc/aging；flush 路径遍历 0x2a80 5×32 word、`ffs`、更新 0x1800/0x1e00/0x2aa0、PD 校验/翻转 prefetch_pd、`call 0x4c` 子程序、`bb_msg`(QM) cmd=0x03/0x01/0x00；`ctx_sleep 0x54c,7`。
3. t2 `flush_task`（0x45c）与 t4..t10 `tx_task`（0x178）：tx_task 读 BBH egress desc/`0x1808` desc、PD 槽选取、翻转 prefetch_pd、`0x2a95`/0x1d00 counter、`bb_msg`(BBH TX) cmd=0x01、`ctx_sleep`。
4. 表契约：§2.1 全部表地址/字段编码（尤其 `0x1800` 的 8B 描述符 b0 bit5 prefetch_pd/bit4 enable、`0x2a00` action ptr [0..16]、`0x2a28` bb_tx queue id、`0x2a60` global regs、`0x2a80` flush vector、`0x1e00` basic sched、`0x1400` complex sched、`0x2000` rate limiter）。
5. `bb_msg` 协议（QMB/BBH/TX 的 b14/b13/cmd 编码）与 `dma_rd/wr` 标志（0x00/0x07）、`ctx_sleep` 恢复点约定。

**工作量评估**：fw0 代码 499 words ≈ 数周级重写 + 硅上调试；crysister 6856 host-bridge（不实现完整 DS_TM 调度）已 378 行，完整 6858 DS_TM 等价至少 2–3 倍。**不建议**为首选；如必须做，建议先做"保留 CFE 旧 fw0，只把需要新增的旁路（如多口/新特性）做成第二微码/注入"的增量模式，而不是替换 fw0。

### 4.3 不建议/注意

- **不要**在未备好全套 new 布局前单独写 `stage3_tbl=1`（M9 已有此参数但实验未通：`M9-WRAPUP.md` §4 m9s/m9t）。
- **不要**用"写 0x1808 的 prefetch_pd=0"或写 0x2a28=0 作为修复（已被证明无效且是语义错误，见 `M9-tx-stall-typeb-research.md` §7）。
- 路线 B 若做，必须同时处理 **host 门铃的字节序**（M9 驱动 S2-6b 用 `cpu_to_be32(wN)` + QM 端可能按 LE 解释——`M9-WRAPUP.md` §4 提到 BPCM 字节序/0x30 doorbell 的经验）；先做**只读** doorbell 回环验证（写 PD 后读 QM `total_valid`/DQM 计数，不依赖 BBH_TX 成功）再上 BBH。

---

## 5. 推荐的只读验证（先不改任何东西）

1. **核对 q257/258 的 q_context/DQM 使能与 new 布局表的 CFE 恢复表覆盖**：在 `data_path_init_basic_data.h` 搜 `0x82100800+257*4`、`0x8218004c+0x1fbc+257*32`（DQM CFGB q257=0x33fc? 计算 `0x1fbc+257*32`）等，确认 M9 驱动 `stage3_tbl=1` 还缺哪些 host 写。
2. **`bcm6858_stage3_qm` 与 CFE 编码对照**（已在 §2.3 完成）：`RNR_BB_ID[5:0]/RNR_TASK[11:8]/RNR_ENABLE bit16`、`START[8:0]/END[24:16]`、`PDFIFO/UPDATE BASE_ADDR bit3 / SIZE bit16（枚举 0=默认 2/8 项）`；M9 写 0x1640/0x15c0/0x00010002/0x01010101 与 CFE 一致。剩余待核：g4/g5 的 `rnr_bb_id=2` 即 core2 的 `get_runner_idx(cpu_tx_runner_image)` ✓。
3. 读板上（不写）`QM+0x300+4*0x10..` 对应 g4/g5 的 4 个字，确认 `stage3_tbl=1` 后的回读与 CFE 造 table 的语义（待 s3b-impl 空档）。
4. `cat docs/plans/M9-stage2c-research-notes.md` §"恢复表关键块"核对本报告 §2.4 的"不写"项清单（已与 11745 项解析交叉验证）。

---

## 6. 引用索引（file:line）

- CFE 固件与装载：`CFE-0034-source/sdkroot/rdp/projects/XRDP_CFE/firmware_bin/runner_fw_{0,1,2}.c:30-32`（版本/数组）；`.../firmware_bin/fw_binary_auto.c:37-49`；`.../drivers/rdp_subsystem/xrdp/rdp_drv_rnr.c:121-136`（mem init）、`:138-199`（load microcode）；`.../drivers/rdd/rdd_init.c:177-189`（global regs）、`:192-373`（image0 ctx）、`:375-468`（image1 ctx）、`:469-551`（image2 ctx）、`:606-660`（rdd_data_structures_init）、`:664-682`（tm action ptr）。
- 固件入口标签：`.../drivers/rdd/rdd_runner_{0,1,2}_labels.h`；线程号 `.../drivers/rdd/rdd_data_structures_auto.h:3195-3198`（IMAGE_2 线程号）与 image0/1 上下文宏（同文件）。
- BB_ID / QM 枚举：`.../drivers/rdd/rdd_data_structures_auto.h:3930-3985`（RNR0..15=0..15, DISPATCHER_REORDER=18, QM_RNR_GRID=27, QM_BBHTX=28, TX_XLMAC1_0_RGMII=40, SBPM=48）；`port/rdpa-core/rdd/rdd_data_structures_auto.h:7759`（QM_QUEUE_CPU_TX_EGRESS=257）。
- image0/1/2 表定义：`.../drivers/rdd/rdd_runner_defs_auto.h:42-160`（image0）、`:162-370`（image1）、`:362-480`（image2）。
- CFE 构建/恢复：`.../projects/XRDP_CFE/make.proj_flags:25-26,54,56`；`.../projects/XRDP_CFE/BCM6858_B0_gpl_sources.list:42-44`；`CFE-0034-source/sdkroot/rdp/drivers/rdp_subsystem/xrdp/data_path_init_basic.c:51-62`；`.../projects/XRDP_CFE/drivers/rdp_subsystem/BCM6858/data_path_init_basic_data.h`（11745 项，QM 群组 `:2980-2991`，core0 INST `:2999-3443`，BBH_TX1 `:8462-8492`）；`.../projects/XRDP_CFE/drivers/rdp_subsystem/BCM6858/data_path_init.c:1076-1082,1605-1632`（CPU_TX_RING 剪裁）、`:1787-1870`（初始化链）、`:836-905`（runner_init）。
- CFE 运行期：`.../projects/XRDP_CFE/drivers/rdp_subsystem/BCM6836/../BCM6858/data_path_init.c` 同；`sdkroot/rdp/projects/XRDP_CFE/drivers/rdpa/rdpa_system_hw_cfg.c:239-294`（`system_data_path_init` 调 `data_path_init`）。
- 驱动侧（M9）：`work/m9-build/owrt-crysister/target/linux/bcmbca/files-6.18/drivers/net/ethernet/broadcom/bcm6856_xrdp/bcm6858_xrdp_main.c`：`:263`（`stage3_tbl` 默认 0）、`:1427-1429`（QM cpu indirect 0x600/0x610、DQM CFGB 0x1fbc）、`:1866-1875`（`ds_old`/`ds_new`）、`:2069-2098`（layout detect）、`:2100-2160`（`stage3_tables`）、`:2160-2192`（`stage3_qm` g4/g5）、`:2310-2340`（旧 ring 0x1380 + `stage3_send_arp`）、`:3801-3840`（`feed_put`/`feed_flush`）、`:3855`（ring tx）、`:4008-4140`（ring0/feed 消费）、`:4425-4636`（`stage3` FPM/XLMAC/BBH 迁移）、`:4599-4605`（`stage3_tbl` 分支）、`:5161`（自研 hb fw 装载）；`bcm6858_rnr_hb_fw.h`（137 words，自研 hb）。
- 自研微码工具与样例：`vendor/crysister/bcm685xx-packages/bcm6856-rnr-offload/runner/rnr-asm.py`；`.../runner/rnr_host_bridge.S`；`docs/plans/M9-stage2-rnr-hb.S`（+ `M9-stage2-rnr-inj.S`、`M9-stage2-rnr-probe.S`）。
- 现场数据与既有结论：`docs/plans/M9-WRAPUP.md` §0/§3/§4/§5；`docs/plans/M9-tx-stall-typeb-research.md` §7；`docs/plans/M9-stage2c-research-notes.md`；`docs/plans/M9-stage3-port-map.md:37,150,223,279,290,302`；`docs/plans/m9-irq-recon.md`；`docs/plans/m9-multiport-recon.md` §0；`docs/plans/M9-stage3-board-log.md` §26-§34。
- M8 参考（路线 B 的已验证路径）：`port/xrdp/xrdp_m3_probe_main.c:2052-2058`（`drv_qm_cpu_tx(desc, QM_QUEUE_CPU_TX_EGRESS, …)`）、`port/rdpa-core/rdp_subsystem/rdp_drv_qm.h:240-300`（`drv_qm_cpu_tx` 实现）、`port/rdpa-core/rdp_subsystem/xrdp_drv_qm_ag.c:1230-1279`（`qm_reset_ctrl_set`，无 caller）。
