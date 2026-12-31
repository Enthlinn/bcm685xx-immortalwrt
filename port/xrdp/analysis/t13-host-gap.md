# t13-host-gap：CPU_RX_COPY t13 停摆的 host 侧缺失项审计（task-95）

- 日期：2026-12-26
- 范围：只读分析 `/home/enthlinn/BGW320` 源码、stock 模块、p112/p129b/p133 日志；**未修改** probe 源码、ko、内核或板卡；仅写本报告。
- 前序证据：`stock-host-extra.md`、`stock-host-extra-copy.md`、`sbpm-copy-analysis.md`、`credit-path.md`、`t13-resource-deep.md`、`p133-summary.txt`、`p133-exp1.txt`。

## 0. 结论摘要（先看这里）

1. **没有找到 probe 缺失的、t13/CPU_RX_COPY 专用的 stock host 初始化或表初值。** stock 同样不预写 `0x13d0`（PSRAM_GET_NEXT scratch）、`0x400`（RNR scratchpad）、`0x13f0`（dispatcher credit 镜像）、`0x1480`（copy PD FIFO）、`0x16c0`（copy update FIFO）、`0x1678`（copy local scratch）；这些表由 RNR 固件运行时写入/消费。p112 stock 与 p133 probe 实测这些表的空值/动态值形态一致（§4）。
2. **pbuf/headroom 不是差异原因。** stock `cpu_post_init` 确实调用 `bdmf_pbuf_init()` 与 `bdmf_sysb_headroom_size_set()`（`port/rdpa-core/rdpa/rdpa_cpu.c:282-289`），但 XRDP 下前者是**空 inline**（`vendor/broadcom-sdk/rdp/projects/PON_6858/target/rdpa_gpl/rdpa_cpu.h:539-543`），后者忽略入参固定写常量 `BCM_PKT_HEADROOM`（`port/bdmf/system/linux/bdmf_system_common.c:57-60`）；feed ring 走 GBPM 缓冲分配（`port/support/bcm_gbpm.c`），不经过 `sysb_headroom`。probe 不调用它们**没有数据面影响**（§2）。
3. **feed ring 结构/容量/中断号与 stock 一致。** p112 解码 0x15e0 描述符：stock=16384 槽、size=8、IRQ=16、`base_lo=0x0bfc0000`；probe=`base_lo=0x0bb40000`，其余相同；p133 probe `base=0xbf40000`、`chosen_entries=16384`、`feed_entries=16384`（`p133-exp1.txt:11-13`、`p112-stock-img1-0x1400.txt:40`、`p112-probe-img1-0x1400.txt:40`）。
4. **p133 `feed fill calls=312 filled=0 short=312` 是 host shadow 记账未随硬件 write_idx 刷新的假象，不是 GBPM/BPM 分配失败，也不是 t13 冻结原因。** `rdp_cpu_fill_feed_ring` 在满判定处直接返回；而回收路径只在每 128 次 recycle 时才把 write_idx 同步给硬件（`rdp_cpu_ring.c:88,1150-1168`），p133 只回收 2 个包，故 `shadow_write_idx=1`、硬件 read_idx=2，`fill` 永远看到 `(1+1)%16384==2` 判“满”。但初始化时已预填 16381 个有效 host buffer（槽 0..16382），故 feed 实际有 >16K 可用缓冲，**不会造成没有 host buffer**（§3）。
5. **microcode 无差异。** stock `rdpa_core_probe.ko` 与 probe 的 `fw_binary_0..4` 逐字节相同（image1 sha256 前 16 位 `398a50ef3c0ba869…`，各 0x8008 B；见 §2.3），排除固件版本差异。
6. **结论：host 侧没有可补的静态表/寄存器初值；最可能的冻结点仍在 t13 固件内部 WAIT（blockA/blockB 闸门）或 BBH→dispatcher coherency 事件，不在 host 初始化。** 可做的最低风险改动是仅添加只读观测/让 feed shadow 及时 flush（诊断用途，预期不能解冻），不建议硬编码写 `0x13d0/0x13f0/0x1678` 或改 pbuf/headroom（§5、§6）。

## 1. stock 模块证据与范围

- stock 模块：`/tmp/stockmods/rdpa_core_probe.ko`（not stripped，aarch64）。`llvm-nm` 实测：`cpu_attr_rxq_cfg_write=0xa00`、`cpu_post_init=0x19c0`、`cpu_post_init_ex=0x67d0`、`U bdmf_sysb_headroom_size_set`。
- stock 与 probe 源码对照目录：`port/rdpa-core/`（与 stock build_dir rdpa-core 同源）；probe 当前为 `port/xrdp/xrdp_m3_probe_main.c`（p133 构建，前面已核 sha）。
- 关键 stock host 额外路径的调用图：`rdpa_system_init` → `system_post_init` → `system_post_init_ex`(reason→TC/clock gate)、`system_data_path_init` → `data_path_init`；`rdpa_cpu` 对象 → `cpu_post_init` → `cpu_post_init_ex`；`cpu_attr_int_connect_write` → `cpu_rxq_feed_and_recycle_rings_init`。全部逐函数检查结论：**没有对 0x13d0/0x400/0x1678/0x13f0/0x1480/0x16c0 的直接写入**（同 `stock-host-extra-copy.md` §2）。

## 2. probe 是否缺 `bdmf_pbuf_init()` / `bdmf_sysb_headroom_size_set()`？

### 2.1 stock 调用点

- `port/rdpa-core/rdpa/rdpa_cpu.c:274`：`cpu_data->headroom_size = system_cfg.headroom_size;`
- `port/rdpa-core/rdpa/rdpa_cpu.c:284`：`cpu_data->headroom_size += RDD_PACKET_HEADROOM_OFFSET;`（18）
- `port/rdpa-core/rdpa/rdpa_cpu.c:285`：`bdmf_pbuf_init(rdpa_bpm_buffer_size_get(), headroom_size);`
- `port/rdpa-core/rdpa/rdpa_cpu.c:287-288`：循环 `bdmf_sysb_headroom_size_set(i, headroom_size)`；
- `port/rdpa-core/rdpa/rdpa_cpu_ex.c:1813-1830` 的 `cpu_post_init_ex` 仅做 `rdd_rxq_map_alloc` 与 8 次 `rdd_cpu_tc_to_rxq_set`。

### 2.2 两者在 XRDP probe 下的实际 effect

- `bdmf_pbuf_init`：`vendor/broadcom-sdk/rdp/projects/PON_6858/target/rdpa_gpl/rdpa_cpu.h:539-543` 在 `#ifdef XRDP` 分支是**空函数体**（`static inline void bdmf_pbuf_init(...) {}`）。
- `bdmf_sysb_headroom_size_set`：`port/bdmf/system/linux/bdmf_system_common.c:57-60` 的函数体只有 `sysb_headroom[sysb_type] = BCM_PKT_HEADROOM;`，完全忽略调用者传入的 headroom 参数。
- feed ring 的 buffer 分配走 `port/rdpa-core/rdp_subsystem/rdp_cpu_ring.c:1193-1214` 的 `rdp_databuf_alloc` → `bdmf_sysb_databuf_alloc` → `gbpm_alloc_mult_buf`（CE 分支 `port/bdmf/system/linux/ce/bdmf_system.h:160-194`，底层 `port/support/bcm_gbpm.c:75-106`），**不读取 `sysb_headroom[]`**。
- probe 已设 `dpi headroom_size = RDPA_DS_LITE_HEADROOM_SIZE`（`port/xrdp/xrdp_m3_probe_main.c:1255`，p133 日志打印 `headroom=40`），且 p129b `feed filled=1` 与 p133 预填 16383 个槽成功，反证 GBPM 分配正常。
- **判定**：这两项不属于 CPU_RX_COPY 缺失项，补调用只会引入无效代码；不修。

### 2.3 microcode 同一性

- `/tmp/stockmods/rdpa_core_probe.ko` 与 probe 的 `.data` 内 `fw_binary_0..4` 各 0x8008 字节逐字节比较，sha256 全部相同（image0 `801ba4902ec53122…`、image1 `398a50ef3c0ba869…`、image2 `343433708ab044e1…`、image3 `1a90945a4054ea03…`、image4 `da018930c71776e4…`）。
- 因此 t13/t14 的指令、立即数、WAIT 目标不存在 stock/probe 版本差异。

## 3. Feed ring：0x15e0 描述符、`filled=0` 机理与影响

### 3.1 描述符结构/解码

- 表地址：`port/rdpa-core/rdd/rdd_runner_defs_auto.h` 中 `IMAGE_1_CPU_FEED_RING_DESCRIPTOR_TABLE_ADDRESS=0x15e0`；image1 RNR_MEM 物理基址 core1=`0x82220000`，故 host 读取位置 `0x822215e0`（`XRDP_RNR_MEM_AG.c:144-162`）。
- 结构 `RDD_CPU_RING_DESCRIPTOR_DTS`：`port/rdpa-core/rdd/rdd_data_structures_auto.h:3404-3468`（FIRMWARE 大端布局；16B：word0 wire16 `[15:11]=size_of_entry`、`[10:0]=number_of_entries`，wire16 `interrupt_id`；word2 wire16 `write_idx`，wire32 `base_addr_low`；wire16 `read_idx`，byte `low_priority_threshold`，byte `base_addr_high`）。
- 表项 `p112-stock-img1-0x1400.txt:40`：`+15e0: 10000041 ff000000 0000fc0b 00006101` → 解码：`size_of_entry=8`、`number_of_entries=256`（单位 64B，共 16384 entries）、`interrupt_id=16`、`write_idx=0x00ff`、`base_lo=0x0bfc0000`、`read_idx=0x0161`、`lowprio=0`、`base_hi=0`。
- 表项 `p112-probe-img1-0x1400.txt:40`：`+15e0: 10000041 ff3f0000 0000b40b 00000200` → 解码：`size_of_entry=8`、`number_of_entries=256`（16384）、`interrupt_id=16`、`write_idx=0x3fff`、`base_lo=0x0bb40000`、`read_idx=0x0002`、`lowprio=0`、`base_hi=0`。
- 判定：结构、槽数、IRQ、size 全一致；唯一差异是运行期物理基址（不同 boot 的 GBPM DDR 分配，p133 probe base=`0xbf40000`，见 `p133-exp1.txt:13`）及 read/write 指针（存量 boot 已回绕 vs probe 刚启动）。**不是 feed 配置缺失**。

### 3.2 `filled=0` 的准确机理

- 预填：`rdp_cpu_ring_buffers_init`（`port/rdpa-core/rdp_subsystem/rdp_cpu_ring_inline.h:545-637`）对 feed ring 分配 `num_entries-1 = 16383` 个 DDR buffer 并写入槽 0..16382，最后设 `shadow_write_idx = num_entries - 1 = 16383`（:636），槽 16383 留空；硬件 `write_idx` 初始也是 16383、`read_idx=0`（`rdd_ring_init` `port/rdpa-core/rdd/rdd_cpu_rx.c:142-152`，feed 的 write_idx_init_val 由调用方传 entries-1）。所以初始化后 feed 环是“满”的但已有 16381 可消费 buffer。
- 回收：probe `run_m3_rx` 在收到包后调用 `rdp_recycle_buf_to_feed`（`port/xrdp/xrdp_m3_probe_main.c:2123`、`:2188`）。实现 `port/rdpa-core/rdp_subsystem/rdp_cpu_ring.c:1150-1171`：`__rdp_recycle_buf_to_feed` 把回收 buffer 写到槽 `shadow_write_idx=16383` 并把它推进到 1（inline `:164-212`），但**只有累计 128 次成功 recycle 才调用 `rdd_cpu_inc_feed_ring_write_idx(threshold_recycle)` 刷新硬件 write_idx**（`rdp_cpu_ring.c:88` `WRITE_IDX_UPDATE_THR=128`；:1160-1166）。
- 补填：`rdp_cpu_fill_feed_ring(budget)`（`rdp_cpu_ring.c:1113-1147`）每轮先 `rdp_cpu_get_read_idx` 把硬件 read_idx 拷入 `shadow_read_idx`；`alloc_and_assign_packet_to_feed_ring`（`rdp_cpu_ring_inline.h:221-276`）入口条件是 `(shadow_write_idx + 1) % num_entries == shadow_read_idx` 即判满并返回 `BDMF_ERR_NO_MORE`。
- p133 实况：ring0 收到 2 个包（`p133-exp1.txt:11` `feed16 ridx=2 widx=16383`），回收 2 个 buffer → `shadow_write_idx=1`；但硬件 write_idx 仍是 16383（未达 128 次 flush）；`fill` 每轮读回硬件 `read_idx=2`，于是 `(1+1)%16384==2` 立即判满返回 0；所以 `fill calls=312 filled=0 short=312`（`p133-insmod-console.txt` stage3 段，等价 `p133-exp1` 尾部）。
- **影响评估**：`fill` 只是“向环尾补充刚回收/新分配的槽”，环内仍有 16381 个预填槽（0..16382）可供 RNR 使用，所以 **feed 环并不空**，不是 q268/t13 停摆的原因。p129b 出现 `filled=1` 是当时 recycle 次数/状态不同触发了 flush 或初始缓存剩余，说明机制本身正常。
- **读数/打印纠偏**：p133 `feed[0..3]` 日志中 `ptr=0x1ded06`/`abs_b8=0` 是诊断函数未按小端转大端显示（`RDD_CPU_RING_DESCRIPTOR_DTS` 及 `CPU_FEED_DESCRIPTOR` 写入时用 `swap4bytes64`/wire 大端，`rdp_cpu_ring_inline.h:252-260`）。raw `001ded06 00010000` 按大端解码是 `word0=0x06ed1d00`、`word1=0x00000100`，即 `abs=1`、`host_buffer_data_ptr_lo=0x06ed1d00`、`hi=0`。**4 个槽都是有效 host buffer（abs=1）**，不是无效描述符。

## 4. t13 需要的 PSRAM_GET_NEXT(0x13d0)/SCRATCHPAD(0x400)/0x1678：host 需要预置什么？

### 4.1 表语义与 stock/probe host 写入情况

- `0x13d0` = `RDD_CPU_RX_PSRAM_GET_NEXT_SCRATCHPAD_DTS`，4×4B opaque 表（`port/rdpa-core/rdd/rdd_data_structures_auto.h:3230-3243`）；`0x400` = `RDD_CPU_RX_SCRATCHPAD_DTS`，64×8B opaque（`:2501-2514`）；`0x1678` = `RDD_CPU_RX_COPY_LOCAL_SCRATCH_DTS`，1×8B opaque（`:3707-3718`）；`0x13f0` = `RDD_CPU_RX_COPY_DISPATCHER_CREDIT_TABLE`，3×4B（`rdd_runner_defs_auto.h:324-340`）；`0x1480` = `RDD_CPU_RX_COPY_PD_FIFO_TABLE`（4×16B，`rdd_data_structures_auto.h:3483-3496`）；`0x16c0` = `RDD_CPU_RX_COPY_UPDATE_FIFO_TABLE`（8×4B，`:3765-3778`）。
- host 只做两件事：`rdd_init.c:491-580` 把 `0x13F0`、`0x1480`、`0x13D0`、`0x400`、`0x16C0` 等**表地址写入 t13/t14 上下文**（t13：R11=`0x13F01480`、R14=`0x13D00400`、R12=0；t14：R11=`0x16C0`、R12=`0xD9`、R14=0）；`drv_rnr_mem_init`（`port/rdpa-core/rdp_subsystem/rdp_drv_rnr.c:118-136`）把整块 RNR_MEM 0x4000 清零。没有任何 host C 代码写这 6 张表的数据内容。
- SBPM/PSRAM 初始化只在 `data_path_init()` 路径：`sbpm_init` 写 `INIT_FREE_LIST(base=0, init_offset=0xfff, bsy=0, rdy=0)` 与 UG0/UG1 阈值（`port/rdpa-core/rdp_subsystem/data_path_init.c:761-790`），随后 `rdp_block_enable()` 轮询 `INIT_FREE_LIST.RDY`；`drv_rnr_dma_cfg` 写每核 DDR/PSRAM DMA base/size（`port/rdpa-core/rdp_subsystem/rdp_drv_rnr.c:55-71`）；probe 走同一 `data_path_init()`，p112 实测 RNR1 `DDR_CFG +0x40=00400380`、`PSRAM_CFG +0x44=00000826` 与 stock 完全一致。
- PSRAM clock gate：stock `system_attr_clock_gate_write`（`port/rdpa-core/rdpa/rdpa_system_ex.c:78-101`）写 7 个 gates，其中 PSRAM `0x8268000c` 只调 `drv_psram_config_clock_autogate`（`port/rdpa-core/rdp_subsystem/rdp_drv_psram.c:32-42`，写 bypass/timer，保留其余位）；probe p133 已写 `0xc801` 并回读 `0xc801`。注意 `0x82680000` 的 CPU 窗口读回 IPv6 ASCII 是 PSRAM 数据别名，不能据此判定控制器配置坏；地址差异分析见 `clkgate-ag-addresses.md`。

### 4.2 实测数值（stock vs probe）

- p112 stock：`0x15f0=802f7506 38020100 290000c4 00000080`、`0x1678=802f7506`（与 `0x15f0` 首字相同；`p112-stock-img1-0x1400.txt:41`、`p112-summary.txt:28`）；`0x13d0=0`、`0x400=0` 同见 `stock-host-extra-copy.md` 与 `img1-diff-stock-vs-p86.txt`。
- p112 probe / p133 probe：`0x15f0=001ded06 44020100 100000c4 00000080`、`0x1678=001ded06 00010000`（`p133-exp1.txt:14,27`）；`0x13d0=00000000`、`0x13ec=0`、`0x400..0x43f` 全 0（`p133-exp1.txt:21-26`）；`0x13f0=0`，`0x13f4` 为 VIQ28 大端 credit=20，`0x13f8` 为 `(credit-16)=4`（`p133-exp1.txt:769,1017`）。
- 关键对照：**stock 的 `0x1678` 也等于 `0x15f0` 首字（每 boot 动态）；probe 亦如此。** 这是两边共有的运行时 scratch 复制一致性，而非 host 需要预填的常量；`0x13d0`/`0x400` 在 stock 健康时同样为 0，`0x13f0` 在 stock 初始也为 0。
- **判定**：host 不需要、也不应该预置 `0x13d0/0x400/0x1678`；probe 现有清零+上下文指针配置与 stock 等价。若 t13 要使用 `0x13d0`/`0x400`，它们应由 RNR/固件的 `B0/B1` 立即数 0x400、0x1678 与 R14=0x13D00400 访问并在执行时生成内容，p133 停在 WAIT 时这些表为空是**结果**而非原因。

## 5. 仍需上板只读核对的最小清单（不改数据面）

1. feed 记账真值（解释 `filled=0`，用于排除诊断）：读 `host_ring[16]` 的 `shadow_read_idx/shadow_write_idx/stats_buff_err`、`rdp_cpu_get_read_idx(16, rdpa_ring_feed)` 硬件 read_idx、`gbpm` avail/alloc 失败计数。若 software `shadow_write_idx=1` 而 hardware `write_idx=16383`，即证实 §3.2。
2. RNR1 运行时寄存器（`0x82281000`）：`+0x40 DDR_CFG`、`+0x44 PSRAM_CFG`、`+0x5c CFG_PC_STS`、`+0xb0 PROFILING_STS`、`+0x04 CFG_CPU_WAKEUP`；以 `PROFILING_STS` 的 `CURR_THREAD_NUM` 判断是否落在 t13/t14，`CFG_PC_STS` 的 word index（byte=raw<<2）确认是否停在 0x1064/0x10D8/0x110C/0xD94。
3. 表只读同步快照（RNR1）：`0x822213d0..dc`（`0x13d0` 4 words）、`0x82220400..43f`（scratch）、`0x822213f0..fb`（credits）、`0x82221480..14bf`（copy PD FIFO）、`0x822216c0..16df`（update FIFO）、`0x82221678..87`（copy local scratch）；与 `0x82106430`（q268 PDFIFO_PTR）、`0x82106520`（group8 UPDATE_FIFO_PTR）同瞬采样。
4. SBPM 分配计数：`0x82d2c000+0x78`(UG0_BAC)、`+0x7c`(UG1_BAC)、`+0x98`(GL_BAC)、`+0x104/0x108`(UG0/UG1_EXCL_LOW，p133 未读)、`+0x11c`(UG_STATUS)；判断是否触达 UG 阈值导致 PSRAM BN 供给不足。
5. VIQ28/dispatcher：`0x82d20000` 基址下 `Q_INGRS_LIMITS`（credit=20/common_max=689/guaranteed=16）、`Q_INGRS_COHRENCY`、`QUEUE_MAPPING_CRDT_CFG`（target 0xD27E）、`WAKEUP_CONTROL_WKUP_REQ`；对照 stock 同流量期间 credit 是否上升、CHRNCY_CNT 是否 >0。
6. 若做 t13 trace：使用 p126 已有 `rnr_trace_ms`/`rnr_trace_mode=1`/`rnr_trace_task=13`/`rnr_trace_wakeup_log=1` + sysfs `rnr_trace_run` 在**有流量且 q268 DQM pushed 增长**的 1s 窗口触发；不要用空闲窗口全 FF 作结论。

## 6. 最小可验证的 host 修复建议（按优先级）

### P0（不建议当作修复）：无 host 静缺可修

- 没有任何一项 stock host 初始化在 probe 中缺失且能解释 t13 冻结：pbuf/headroom 为空桩/常量、DMA cfg 相同、RNR1 MEM/CNTXT 同样清零、microcode 相同、feed/recycle rings 在 p133 已创建并运行、TX_FLOW 修复已使 TX 通。**不要**在 probe 中硬写 `0x13d0=...`、`0x13f0=...`、`0x400=...`、`0x1678=...`，也不要改 `copy_ddr`、`qb` 或 `q268 ddr_copy_disable`。

### P1（仅诊断，预期不能解冻）：让 feed 记账与硬件同步

- 目的：消除 `filled=0` 的假象，避免后续误判。方案（仅当下一版允许改 probe 时）：在 `run_m3_rx` 成功 `rdp_recycle_buf_to_feed(pdata)` 后，如果当前 `host_ring[16]` 的 `shadow_write_idx` 与硬件 write_idx 未同步，主动调用 `rdd_cpu_inc_feed_ring_write_idx(1)`（或把 `WRITE_IDX_UPDATE_THR` 临时降为 1）；不改变 q268/t13 数据路径。**在证明 t13 冻结根因前不要把它列为修复。**

### P2（诊断增强）：精确采集 t13 卡点

- 在 probe 的 `xrdp_m3_diag_rnr_core1_mem` 增加只读 `0x13d0`/`0x400`/`0x13f0`/`0x1480`/`0x16c0`/`0x1678` 同步打印（本报告未改码）；在 diag feed 打印 `host_ring[16]` 内部 shadow/rw/stats 与 GBPM avail；在 `rnr_core_detail` 中明确 `PROFILING_STS.CURR_THREAD_NUM`、`CFG_PC_STS` word/byte 两形式。
- 在 `xrdp_m3_feed_taskfn` 打印每轮 `rc` 与 `shadow_write/read`，区分 `BDMF_ERR_NO_MORE(-18)` 与 `BDMF_ERR_NOMEM(-2)`，避免把记账满当成 BPM 耗尽。

### P3（若后续证明是 feed/coherency 路径）

- 再考虑把 `rnr_trace` 与 q268 DQM/VIQ28/SBPM 快照联动；若仍无 t13 事件，需固件 ISA/厂商寄存器文档或模拟器才能解码 blockA/B 条件，源码层无法再缩小。

## 7. 附：本报告引用的关键证据文件

- `port/xrdp/analysis/stock-host-extra-copy.md`（stock 全量 host 调用与 PSRAM/DQM/feed 反查）
- `port/xrdp/analysis/sbpm-copy-analysis.md`（SBPM/PSRAM 语义与 p112 实测）
- `port/xrdp/analysis/credit-path.md`（VIQ28 credit 与 `0x13f4/0x13f8` 关系）
- `port/owrt-test/logs/p112-stock-img1-0x1400.txt:40-41`、`p112-probe-img1-0x1400.txt:40-41`（0x15e0/0x15f0）
- `port/owrt-test/logs/p133-exp1.txt:11-35,769,1017`（feed/0x400/0x13d0/0x13f0/0x1678）
- `port/owrt-test/logs/p133-insmod-console.txt`（p133 stage3 q268/upd8/VIQ28/SBPM/feed 实测）
- `/tmp/stockmods/rdpa_core_probe.ko`（stock 6.18.69 rdpa_core_probe，`llvm-nm` 符号地址）
