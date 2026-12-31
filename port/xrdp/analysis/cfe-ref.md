# BGW320 6.18 XRDP M7 旧 CFE 参考分析（rx-cfe-ref）

> 范围：只读分析 `vendor/broadcom-sdk/rdp/` 下旧 CFE 期 XRDP host 源码及 `port/xrdp/gen-src` 中对应的生成配置；不接触板子/串口/TFTP/HAP，不改 probe 源码。所有结论以源码行为为准；闭源 runner 固件只做地址/语义推断并明确标注不确定。

## 0. 结论速览

1. 旧 CFE host **已经完整配置了 CPU_RX_COPY 路径的静态部分**：q267/q268 队列、QM rnr group8、dispatcher VIQ28、runner thread13/thread14 上下文。旧 `firmware/cpu/xrdp/` 只包含 CPU_RX/CPU_RECYCLE/CPU_TX 的 host 侧辅助代码，**没有 CPU_RX_COPY 的 C 任务实现**；COPY 的 PD/UPDATE FIFO 消费、COPY_SCRATCH、credit 表内容由闭源 runner 固件在运行期维护，host 不写初值。
2. host ring 用 `rdp_cpu_ring_create_ring_ex()` 创建；其中 feed ring 在创建时由 `rdp_cpu_ring_buffers_init()` 自动预填 N-1 个 descriptor，所以 probe 只调 `create_ring_ex()`、没有显式调 `rdp_cpu_fill_feed_ring()` **不是 bug**。
3. **`0x82a00200` 不是 `PSRAM_GET_NEXT`**，它是 DQM 的 FPM 地址。`PSRAM_GET_NEXT`（probe/gen-src 布局 `0x13d0`，4 words）仅作为 t1/t13 的 R14 高 16 位指针交给 runner；host 源码没有任何地方写它的内容。
4. `COPY_DISPATCHER_CREDIT_TABLE`（`0x13f0`，3 words）与 dispatcher VIQ28/t13 的信用流控绑定，由硬件/dispatcher 与 runner 运行期更新；`COPY_LOCAL_SCRATCH`（`0x1678`，2 words）是 copy task 的运行期 scratch。旧 CFE host 均不写初值。probe 的 `0/0x14/0x400` 与 stock 的 `0/0x9c07/0x8c07`、`0x001d5a04/0x00010000` 与 `0xc0136712/0x00010000` 是**运行期状态差异**，不能据此判定 host 初值错误（而且旧 CFE 与当前 runner 固件版本不同）。
5. `QM_TARGET_MEM_ABS_CONTRADICTION` 的严格含义是：**`target_mem=1`（PSRAM）同时 `abs=1`（绝对地址）**；另一个 bit11 是 `target_mem=0`（DDR）同时 `force_copy=1`。`target_mem=0 + abs=1` 是合法组合（旧 `rdd_cpu_tx_ring.c` 自己就这么发 TX copy 包）。
6. **重要纠正**：任务背景里的“每线程 24 words=0x60B（R16@+0x20）”不准确。实际 RNR context 每线程 stride 为 `0x80`（32 words，其中 24 个有效 word、8 个空洞），**R14 在 +0x20、R16 在 +0x28**（R11 在 +0x10，R12 在 +0x14）。详见 §1.3。

---

## 1. 旧驱动中 CPU RX ring / feed / scratch / thread13/14 的语义与初始化

### 1.1 旧 CFE host 源码范围

- 旧 CFE 的 XRDP host 源码位于 `vendor/broadcom-sdk/rdp/projects/XRDP_CFE/`，其中 XRDP 固件 CPU 侧只有 6 个文件：`vendor/broadcom-sdk/rdp/firmware/cpu/xrdp/{rdd_cpu_rx.c,rdd_cpu_rx.h,rdd_cpu_tx_ring.c,rdd_cpu_tx_ring.h,rdd_cpu.h,rdd_cpu_tx.h}`；项目源列表 `vendor/broadcom-sdk/rdp/projects/XRDP_CFE/BCM6858_B0_sources.list:29-34` 包含它们，但**不包含 `rdp_cpu_ring.c` 或 `rdpa_cpu.c`**。
- 因此旧 CFE 树里能看到的是：host 的 QM/runner/dispatcher 配置（`projects/XRDP_CFE/drivers/rdp_subsystem/BCM6858/data_path_init.c`）、runner 上下文初始化（`projects/XRDP_CFE/drivers/rdd/rdd_init.c`）、以及 CPU_RX/CPU_TX 的低层 ring 辅助函数（`firmware/cpu/xrdp/`）。host ring 的动态创建实现在现代 `drivers/rdpa/` 与 `port/xrdp/gen-src/rdp_subsystem/rdp_cpu_ring.c` 中，见 §2.1。
- 旧 `firmware/cpu/xrdp/rdd_cpu_rx.c` 全文只处理 `CPU_RX`（queue 256）的 feed/data/recycle ring 与 coalescing；**全文没有 `CPU_RX_COPY`、thread13/14、COPY_PD_FIFO、COPY_UPDATE_FIFO、COPY_SCRATCH、copy credit 的处理代码**。`firmware/cpu/xrdp/rdd_cpu_tx_ring.c` 仅在 `CPU_TX_RING_COPY` 下工作，是 TX ring 的 host 拷贝发送路径，不是 RX copy 引擎。

### 1.2 CPU RX 的 ring/feed 结构与初始化

定义在 `vendor/broadcom-sdk/rdp/firmware/cpu/xrdp/rdd_cpu_rx.h`：

- 常量：`HOST_BUFFER_SIZE=2048`、`CPU_RING_SIZE_32_RESOLUTION=5`、`CPU_RING_SIZE_64_RESOLUTION=6`（`:39-42`）。
- `ring_id_t`（`:44-53`）：`DATA_RING_ID_FIRST=0`、`DATA_RING_ID_LAST=RDD_CPU_RING_DESCRIPTORS_TABLE_SIZE-1`，随后是 `FEED_RING_ID`、`FEED_RCYCLE_RING_ID`、`TX_RCYCLE_RING_ID`。
- 访问器（`:62-117`）：DATA ring 用 `CPU_RING_DESCRIPTORS_TABLE[ring_id]`；FEED ring 固定用 `CPU_FEED_RING_DESCRIPTOR_TABLE`（表项 0，不按 ring_id 索引）；RECYCLE ring 按 runner 的 recycle 表项访问。
- 写指针更新：`rdd_cpu_inc_feed_ring_write_idx()` 对 feed 以 `(size<<6)` 取模（`:125-136`）；`rdd_cpu_inc_read_idx()` 对 FEED 返回 `BDMF_ERR_INTERNAL`，DATA/RECYCLE 以 `(size<<5)` 取模（`:138-175`）。
- 初始化语义集中在 `rdd_ring_init()`（`rdd_cpu_rx.c:69-156`）：
  - `:78-80` 注释明确说明 **`write_idx_init_val` 当前未使用，改用 `ring_id`**（旧驱动遗留字段）。
  - DATA（`:82-94`）：read/write_idx 初值 0，`num_entries` 按 32 分辨率换算，`size_of_entry`、`irq=ring_id`、descriptor 基址。
  - RECYCLE（`:95-139`）：写/读初值 0，`size_of_entry=8`，`num_entries` 按 32 分辨率，写 per-runner 物理索引地址、`threshold=256`、`coalescing=500`，带 WMB；仅 TX recycle 路径设置 wakeup coalescing。
  - FEED（`:140-153`）：固定写 `CPU_FEED_RING_DESCRIPTOR_TABLE[0]`，read_idx=0，write_idx=`write_idx_init_val`，`num_entries` 按 64 分辨率（`(n+31)>>6`），`size_of_entry`、`irq`、base，中断阈值 `0x2000`（`FEED_RING_INTERRUPT_THRESHOLD`，`rdd_cpu_rx.c:37-39`）。
- `rdd_cpu_if_init()`（`rdd_cpu_rx.c:53-67`）把 `RNR_INTR_CTRL_ITR` 的物理地址写入 CPU_RX/RECYCLE 的 DDR interrupt ID 表。
- 队列到 CPU 对象的映射表：`rdd_cpu_tc_to_rqx_init()` 将所有 `TC_TO_CPU_RXQ[0..RDD_CPU_REASON_TO_TC_SIZE-1]` 设为默认 rxq，EXC 表设 UNASSIGNED（`:188-192`）；`rdd_cpu_vport_cpu_obj_init()` 将所有 `VPORT_TO_CPU_OBJ[0..39]` 设为默认 CPU obj（`:195-203`）。
- coalescing 配置：首次配置时调用 `ag_drv_rnr_regs_cfg_cpu_wakeup_set(cpu_rx, INTERRUPT_COALESCING_THREAD_NUMBER)`（`rdd_cpu_rx.c:226-247`）。

**结论**：旧驱动中 CPU_RX 的“host ring/feed + PSRAM/CSR 地址表 + TC/vport 映射”是分层的：`firmware/cpu/xrdp` 只定义 runner 侧共享的 descriptor 布局和索引管理器；实际的 ring/feed 分配、预填、映射写入由 host driver（现代 `rdp_cpu_ring.c`/`rdpa_cpu.c`）完成；QM 队列与 runner 的绑定由 `data_path_init.c` 的 `rnr_group_cfg` 完成，而不是 QM queue context 里直接填 CPU obj。

### 1.3 thread13/thread14 上下文与唤醒规则

旧 CFE `projects/XRDP_CFE/drivers/rdd/rdd_init.c` 与当前 probe 对应的生成版 `port/xrdp/gen-src/rdd/rdd_init.c` 一致地初始化 image1 的 t13/t14：

| 线程 | 旧 CFE `rdd_init.c` | gen-src `rdd_init.c` | 寄存器期望值（逻辑值） |
|---|---|---|---|
| t13 `CPU_RX_COPY_FIFO_READ` | `:448-453` | `:569-574` | R16 = `ADDRESS_OF(image_1, cpu_rx_copy_wakeup_request) << 16`；R14 = `CPU_RX_SCRATCHPAD | (PSRAM_GET_NEXT_SCRATCHPAD << 16)` = `0x13d00400`；R12 = `0`；R11 = `COPY_PD_FIFO_TABLE | (COPY_DISPATCHER_CREDIT_TABLE << 16)` = `0x13f01480` |
| t14 `CPU_RX_COPY_UPDATE_FIFO_READ` | `:455-458` | `:576-579` | R16 = `ADDRESS_OF(image_1, cpu_rx_copy_update_fifo_wakeup_request) << 16`；R12 = `((t13<<4)+9)` = `0xD9`；R11 = `COPY_UPDATE_FIFO_TABLE` = `0x16c0` |

具体地址：

- 线程号：`port/xrdp/gen-src/rdd/rdd_data_structures_auto.h:7802-7815`：`CPU_RX=1`、`CPU_RX_UPDATE_FIFO=2`、`CPU_RX_COPY=13`、`CPU_RX_COPY_UPDATE_FIFO=14`。
- wakeup request：`port/xrdp/gen-src/rdd/rdd_runner_1_labels.h:32-35`：`image_1_cpu_rx_copy_wakeup_request=0xD94`、`image_1_cpu_rx_copy_update_fifo_wakeup_request=0xD5C`；`rdd_defs.h:46` 的 `ADDRESS_OF(image, task_name)` 展开为 `image##_##task_name`。因此 t13 的 R16 = `0xD94 << 16 = 0x0D940000`，t14 的 R16 = `0xD5C << 16 = 0x0D5C0000`（低 16 位为 0）。
- 旧 CFE runner 布局的 label 值不同（`projects/XRDP_CFE/drivers/rdd/rdd_runner_1_labels.h:18-21`：copy wakeup `0x1B0`、update `0x178`），**不能把旧 CFE 的数字直接套到 probe**；probe 用自己 `gen-src` 的 0xD94/0xD5C。
- t14 的 `R12=((t13<<4)+9)=0xD9` 是“唤醒目标 PD FIFO 线程”的编码，同一模式在 DHD/PON 路径也出现（如 `port/xrdp/gen-src/rdd/rdd_init.c:508,546,555,560,578`）；QM group8 的 `rnr_task` 指向 t14（update 线程），t14 再通过 R12 指向 t13，形成 `QM → t14(update FIFO) → t13(PD FIFO)` 的两级唤醒。
- **物理布局纠正**：`port/xrdp/gen-src/rdp_subsystem/rdp_platform.c:106` 的 `reg_id[32]` 为 `{[8]=0,[9]=1,[10]=2,[11]=4,[12]=5,[13]=6,[14]=8,[15]=9,[16]=10,[17]=12,...}`；`XRDP_AG.h:15715` 的 `RNR_CNTXT_MEM_ENTRY_REG_RAM_CNT=0x1ff` 说明每个 CPU image 的 context 为 512 words（0x800B）；`NUM_OF_MAIN_RUNNER_THREADS=16`（`rdd_runner_proj_defs.h:34`）给出每线程 stride `0x800/16=0x80`。`rdp_drv_rnr.c:238-253` 写入时跳过 `(i&3)==3` 的空洞（w3/w7/w11/w15/w19/w23/w27/w31），`access_macros.h:331-335` 的 `MWRITE_32` 做 4 字节交换；所以寄存器映射是：R11=w4(+0x10)、R12=w5(+0x14)、R14=w8(+0x20)、**R16=w10(+0x28)**。任务背景中“24 words=0x60B，R16@+0x20”把有效字数和物理 stride 混在一起了；probe 的 `diag87_ctx`（`port/xrdp/xrdp_m3_probe_main.c:3057-3106`）按 stride 0x80 读 32 words，并用 `swab32` 打印 R11/w4、R12/w5、R14/w8、R16/w10，**诊断解码位置本身是对的**。

### 1.4 初始化顺序

旧 CFE `_data_path_init()`（`projects/XRDP_CFE/drivers/rdp_subsystem/BCM6858/data_path_init.c:1787-1831`）：

```
ubus_bridge_init()        (:1797)
bbh_profiles_init()       (:1799)
fpm_init()                (:1808)
qm_init()                 (:1809)  // 内含 q256/267/268 配置、group3/group8 配置、DQM init、FPM base
runner_init()             (:1810)  // :836 起，:902 调 rdd_data_structures_init()
bbh_rx_init()             (:1811)
bbh_tx_init()             (:1812)
sbpm_init()               (:1813)
cnpl_init()               (:1814)
dma_sdma_init()           (:1815)
dispatcher_reorder_init() (:1816)  // 含 VIQ28 credit table 配置
rdp_block_enable()        (:1828)
```

`rdd_data_structures_init()`（`rdd_init.c:606-654`）的顺序：`:611 rdd_local_registers_init()`（写所有 runner context，含 t13/t14）→ `:613 rdd_cpu_if_init()` → `:629-631` 显式使能 q256、q268、q267 → `:640 rdd_proj_init()` → `:643 rdd_cpu_proj_init()`。当前 gen-src 的 `data_path_init.c:2473-2535` 保持同样顺序，并在 `:1267` 调 `rdd_data_structures_init()`。

probe 的 stage3（`xrdp_m3_probe_main.c:3764-3849`）是：`power_reset → remap_ru_blocks_m2 → data_path_init(:3786) → clk_gate/ffc → enable_cpu_queues(:3794，只使能 q256/267/268) → token credits(:3804-3809) → 可选 tx_setup → run_m3_rx(:3823，内部 init_flow_vport/init_tables/create_rings/irq_setup) → lport_bringup(:3831) → diag`。从静态配置顺序看，与旧 CFE 一致：**先 data_path_init（含 QM/group/VIQ/runner context），再创建 host ring/feed**；这与 CFE 参考不矛盾。

### 1.5 COPY 相关 FIFO/scratch 的表义

`port/xrdp/gen-src/rdd/rdd_runner_defs_auto.h`（当前 probe 使用的 runner 布局）：

| 对象 | 地址/大小 | 说明 |
|---|---|---|
| `CPU_RX_SCRATCHPAD` | `0x400`，`0x200`B（`:220-224`） | t1/t13 R14 低 16 位 |
| `PSRAM_GET_NEXT_SCRATCHPAD` | `0x13d0`，`0x10`B（4 words，`:324-328`） | t1/t13 R14 高 16 位；runner 的 PSRAM 空闲链/取下一个 buffer 的 scratch，host 不写 |
| `COPY_DISPATCHER_CREDIT_TABLE` | `0x13f0`，`0xc`B（3 words，`:337-341`） | t13 R11 高 16 位；dispatcher VIQ28 的信用表，运行期流控 |
| `COPY_PD_FIFO_TABLE` | `0x1480`，`0x40`B（4 entries，`:364-368`） | t13 R11 低 16 位；条目类型是 **TX descriptor**（`rdd_data_structures_auto.h:3483-3490`），不是 RX descriptor |
| `COPY_LOCAL_SCRATCH` | `0x1678`，`8`B（2 words，`:433-435`） | t13/runner copy task 的运行期 scratch，host 不写 |
| `COPY_UPDATE_FIFO_TABLE` | `0x16c0`，`0x20`B（8 entries，`:447-451`） | t14 R11；条目类型 `RDD_UPDATE_FIFO_ENTRY_DTS`（`rdd_data_structures_auto.h:3765-3772`） |

旧 CFE 项目使用另一套 runner 布局（`projects/XRDP_CFE/drivers/rdd/rdd_runner_defs_auto.h`）：PD FIFO `0x0a00`（`:218-222`）、PSRAM_GET_NEXT `0x0b30`（`:241-245`）、credit `0x0ba0`（`:261-265`）、update FIFO `0x0bc0`（`:272-276`）、local scratch `0xd40`（`:327-329`）。**地址只是随 runner 镜像版本不同，语义一一对应**；probe 必须使用自身 `gen-src` 的 `0x1480/0x13f0/0x1678/0x16c0/0x13d0`。

从数据类型看：`COPY_PD_FIFO` 使用 `RDD_PROCESSING_TX_DESCRIPTOR_DTS`（`rdd_data_structures_auto.h:3483-3490`），即 QM/copy 引擎把来自 QM 的 PD 按 TX PD 格式写入 4 项 FIFO；`COPY_UPDATE_FIFO` 使用 `RDD_UPDATE_FIFO_ENTRY_DTS`（`:3765-3772`），用于 update 事件。

### 1.6 旧驱动是否处理 CPU_RX_COPY（qm267/268）？

- **host 配置：是**。`data_path_init.c` 明确配置 q267/q268、group8、VIQ28，并初始化 t13/t14 上下文，见 §2.3/§2.4。
- **旧 `firmware/cpu/xrdp` C 任务：否**。该目录只有 `rdd_cpu_rx.c`（q256 feed/recycle）和 `rdd_cpu_tx_ring.c`（`CPU_TX_RING_COPY`，TX 拷贝）。没有 t13/t14 的任务函数、没有 COPY_PD/UPDATE FIFO 消费代码、没有 COPY_SCRATCH/credit 表初值代码；这些在闭源 runner 固件镜像中。
- 版本差异佐证：旧 CFE `projects/XRDP_CFE/firmware_bin/runner_fw_{0,1,2}.c` 为 `2.4.0.00000`，当前 `port/xrdp/gen-src/rdp_subsystem/runner_fw_{0..4}.c` 为 `2.4.0.168516`；两者 md5 均不同。因此**旧 CFE 期运行期 scratch/credit 的值不能直接与 probe/stock 当前值比较**。

---

## 2. host ring 创建、QM 到 CPU/runner 的绑定、feed/PSRAM 初始状态

### 2.1 host ring 的创建与 feed 预填

旧 CFE 树没有包含 `rdp_cpu_ring.c`/`rdpa_cpu.c`（`BCM6858_B0_sources.list:29-34`），因此 host ring 创建以现代对应实现为规范参考：

- `port/xrdp/gen-src/rdp_subsystem/rdp_cpu_ring.c:462-611` 的 `rdp_cpu_ring_create_ring_ex()`：固定用 `host_ring[FEED_RING_ID]` 作为 feed ring；设置 ring_id、num_entries、size_of_entry（feed=`sizeof(CPU_FEED_DESCRIPTOR)`，recycle=`sizeof(CPU_RECYCLE_DESCRIPTOR)`，data=`sizeof(CPU_RX_DESCRIPTOR)`）；XRDP/!CFE 情形下 recycle base 额外分配 `RW_INDEX_SIZE*2` 并返回 `rw_idx_addr`；分配 descriptor 数组并 `*ring_head=phy_addr`；`:571` 调用 `rdp_cpu_ring_buffers_init(pDescriptor, ring_id)`。
- **关键**：`rdp_cpu_ring_buffers_init()`（`port/xrdp/gen-src/rdp_subsystem/rdp_cpu_ring_inline.h:545-640`）对 **FEED** ring 在创建时就循环预填 `0..num_entries-2` 个 feed descriptor：逐项分配 buffer、取物理地址，word0=物理地址低 32 位，word1 的 bit23（abs）=1、bits24-31=物理地址高位，word0/word1 都用 `swap4bytes` 写入，最后 `bgw_rdp_cache_clean()` 清理整个 ring，并把 `shadow_write_idx=num_entries-1`。
- `rdp_cpu_fill_feed_ring()`（`rdp_cpu_ring.c:1113-1147`）用于运行期补充 feed，内部同样调 `alloc_and_assign_packet_to_feed_ring()` 并 `rdd_cpu_inc_feed_ring_write_idx()`；**创建时已经预填，所以 probe 没有调用它并不是缺口**。
- probe 的实际调用（`xrdp_m3_probe_main.c:1798-1928`）：先 `create_ring_ex(M3_FEED_RING, rdpa_ring_feed, entries, &base, &rw, BCM_PKTBUF_SIZE, NULL)` → `rdd_ring_init(M3_FEED_RING, CPU_IF_RDD_FEED, base, entries, sizeof(RDD_CPU_FEED_DESCRIPTOR_DTS), M3_FEED_RING, entries-1, rw)`；再创建 data ring `M3_DATA_RING=0`（64 entries）并 `rdd_ring_init(..., sizeof(RDD_CPU_RX_DESCRIPTOR_DTS), M3_DATA_RING, 0, data_rw)` 加 coalescing(10,1)。`entries-1` 与官方 `rdpa_cpu_ex.c:2039,2050` 用法一致。
- probe feed entries 默认 16384，失败回退 8192/4096/2048/1024（`xrdp_m3_probe_main.c:203-206`）；`M3_DATA_RING=0`、`M3_FEED_RING=FEED_RING_ID`（`:267-268`）。

### 2.2 QM 队列如何绑定到 host/CPU/runner

QM queue context 本身没有“CPU obj”字段；绑定分三层：

1. **TC → CPU RX queue 的映射**：`TC_TO_CPU_RXQ[]`（`rdd_cpu_rx.c:188-192` 的全量默认初始化）与 `EXC_TC_TO_CPU_RXQ`；vport → CPU obj 由 `VPORT_TO_CPU_OBJ[40]` 表（`:195-203`）。CPU_RX_COPY 的入口是 QM q267/268 经 dispatcher/VIQ28 到 runner t13/t14，不是直接由 host ring 映射。
2. **QM rnr group → runner task**：group 把队列区间与 PD FIFO / UPDATE FIFO 地址、目标 runner task 绑定。`port/xrdp/gen-src/rdp_subsystem/xrdp_drv_qm_ag.h:158-180` 定义：`pd_fifo_base`/`upd_fifo_base` 是 `BASE_ADDR`（物理地址>>3）；`rnr_task` 注释为“update FIFO 被写入时要唤醒的 Runner Task 号”；`rnr_bb_id` 是 runner BB ID。`xrdp_drv_qm_ag.c:241-280` 校验 base<2048、task<16。
3. **dispatcher VIQ 信用表**：VIQ28 的 target address 编码 `credit_table>>3 | thread<<12`（见 §2.5），把 dispatcher 信用流控和 t13 绑定。

### 2.3 q256/q267/q268 的队列配置（CFE 与 gen-src 对照）

旧 CFE `data_path_init.c:1413-1534`：

- 全局 `copy_decision_profile`：LOW = `(MAX_QUEUE_OCCUPANCY, 0)`，HIGH = `(MAX_QUEUE_OCCUPANCY, 1)`（`:1428-1429`）。
- 默认 queue_cfg：`wred=0`、`copy_dec=LOW`、`fpm_ug=FPM_US_UG`、`ddr_copy_disable=0`、`copy_to_ddr=US_DDR_COPY_ENABLE`（`:1436-1440`）；CFE 下 `aggregation_disable=1`（`:1441-1445`）；随后 `fpm_ug=FPM_ALL_PASS_UG`（`:1473`）并把 `wred=0, copy_to_ddr=0, aggregation_disable=1`（`:1475-1477`）。
- 最终配置：

| 队列 | `copy_dec_profile` | `wred_profile` | `copy_to_ddr` | `ddr_copy_disable` | `aggregation_disable` | `fpm_ug` | 旧 CFE 行号 | gen-src 行号 |
|---|---|---|---|---|---|---|---|---|
| q256 `CPU_RX` | LOW (0) | CPU_RX | 0 | 0 | 1 | ALL_PASS | `:1517-1521` | `:2081-2085` |
| q268 `CPU_RX_COPY_NORMAL` | HIGH (1) | CPU_RX | 0 | **1** | 1 | ALL_PASS | `:1523-1528` | `:2087-2092` |
| q267 `CPU_RX_COPY_EXCLUSIVE` | HIGH (1) | CPU_RX | 0 | 0 | 1 | ALL_PASS | `:1530-1534` | `:2094-2098` |

注意：`q268` 的 `ddr_copy_disable=1` 是 CFE 明确设置（`data_path_init.c:1525`），**不是 probe 配错**；`xrdp_drv_qm_ag.h:677-678` 的字段注释是 `copy_to_ddr`“always copy to DDR”、`ddr_copy_disable`“never copy to DDR”，两者是独立策略位。旧 CFE 对 q268 取 `copy_to_ddr=0, ddr_copy_disable=1`，q267 取 `0/0`，复现时不要“自作聪明”改成同一值。

### 2.4 QM rnr group3（CPU_RX）与 group8（CPU_RX_COPY）

- group3（q256）旧 CFE `data_path_init.c:1580-1600`：start=end=q256，pd_fifo_base=`IMAGE_1_PD_FIFO_TABLE_ADDRESS>>3`，rnr_task=t2，upd_fifo_base=`IMAGE_1_UPDATE_FIFO_TABLE_ADDRESS>>3`，sizes `qm_pd_fifo_size_2/qm_update_fifo_size_8`，bb_id=`get_runner_idx(cpu_rx_runner_image)`，enable=1。
- group8（q267/q268）旧 CFE `data_path_init.c:1672-1682`（G9991 `:1659-1670` 用 image2）：`start_queue=QM_QUEUE_CPU_RX_COPY_EXCLUSIVE(267)`、`end_queue=QM_QUEUE_CPU_RX_COPY_NORMAL(268)`、`pd_fifo_base=IMAGE_1_CPU_RX_COPY_PD_FIFO_TABLE_ADDRESS>>3`（probe 值 `0x290`）、`rnr_task=IMAGE_1_CPU_IF_1_CPU_RX_COPY_UPDATE_FIFO_THREAD_NUMBER(14)`、`upd_fifo_base=IMAGE_1_CPU_RX_COPY_UPDATE_FIFO_TABLE_ADDRESS>>3`（`0x2d8`）、`pd_fifo_size=qm_pd_fifo_size_2`、`upd_fifo_size=qm_update_fifo_size_8`、`rnr_bb_id=get_runner_idx(cpu_rx_runner_image)`、`rnr_enable=1`。gen-src `data_path_init.c:2254-2264` 同。

### 2.5 dispatcher VIQ28 与信用表

- 旧 CFE `data_path_init.c:1145-1150`：`dispatcher_reorder_viq_init(&cfg,&congs_init,get_runner_idx(cpu_rx_runner_image), (IMAGE_1_CPU_RX_COPY_DISPATCHER_CREDIT_TABLE_ADDRESS>>3 | IMAGE_1_CPU_IF_1_CPU_RX_COPY_THREAD_NUMBER<<12), dsptchr_viq_dest_reor, dsptchr_viq_delayed, DISP_REOR_VIQ_CPU_RX_COPY, DSPTCHR_NORMAL_GUARANTEED_BUFFERS, common_max_limit, 0)`。
- probe 地址值：credit table `0x13f0`，`0x13f0>>3=0x27e`，`13<<12=0xd000`，or 后 **target encoded address = `0xD27E`**。VIQ 号是 28（`DISP_REOR_VIQ_CPU_RX_COPY=28`）。
- gen-src 对应 `port/xrdp/gen-src/rdp_subsystem/data_path_init.c:1546-1551`，initializer `:1319-1335` 把 bb_id/target_address 等写入 `cfg.dsptchr_viq_list[28]`。
- **需要如实指出**：`dispatcher_reorder_init()` 生成 runner group 的 queues_mask 时（gen-src `data_path_init.c:1607-1640`，旧 CFE `:1215-1231`）覆盖的是 BBH/CPU_TX 等 VIQ，旧 host 源码里没有看到把 VIQ28 加进某个 dispatcher rn groups mask 的语句。不能仅据此断言缺配置（可能是 dispatcher 默认/独立路径），但 probe 的 `diag_dispatcher` 已读 VIQ28（`xrdp_m3_probe_main.c:2716-2826`），建议把读回值与 `0xD27E` 断言，而不是从 host 侧另行“补写” VIQ。

### 2.6 feed buffer / PSRAM 初始状态与 0x82a00200

- **feed descriptor 初始状态**：由 `rdp_cpu_ring_buffers_init()` 预填 N-1 个物理地址 descriptor（`abs=1`，指向 host 分配的 buffer）；这是 DDR 单播 feed 链。probe 已经走 `create_ring_ex()`，所以 feed ring 的初始 `write_idx=entries-1`、descriptor 0..N-2 应该已填好，`read_idx=0`。若 probe 观察到 feed 空/索引不对，应查 ring 创建/回退 entries 和 cache 清理，而不是 CFE 初始化。
- **`PSRAM_GET_NEXT` 的初始值**：旧 CFE host 代码**没有**写 `IMAGE_1_CPU_RX_PSRAM_GET_NEXT_SCRATCHPAD_ADDRESS` 的内容；仅把它放入 t1/t13 的 R14 高 16 位（`rdd_init.c:431-432,450-451`）。它的 4 words 是 runner 固件在运行期维护的 PSRAM buffer 链/“取下一个”状态。旧 CFE 树没有其初值定义，也没有证据支持“初值必须为 0x82a00200”。
- **`0x82a00200` 的真实身份**：`vendor/broadcom-sdk/rdp/projects/XRDP_CFE/drivers/rdp_subsystem/BCM6858/data_path_init_basic_data.h:2399` 的 `{0,4,0x8218004c,0x82a00200}` 是 DQM 的 `FPM_ADDR` 寄存器初始化项（地址 `0x8218004c`、值 `0x82a00200`）；`port/xrdp/gen-src/rdp_subsystem/XRDP_DQM_AG.c:1572-1575` 的 `DQM_ADDRS[]={0x8218004c}` 对应 DQM；`XRDP_AG.h:15605` 的 `DQM_FPM_ADDR_REG_OFFSET=0`。旧 CFE `dqm_init()`（`data_path_init.c:1351-1364`）设置 `ag_drv_dqm_fpm_addr_set(RU_BLK(FPM)+POOL1_ALLOC_DEALLOC)`，`buf_base=pkt_phys>>8`，`buf_size=bbh_tx_ddr_cfg[BBH_ID_FIRST].bufsize`。所以 **0x82a00200 是 DQM 的 FPM 基地址，与 PSRAM_GET_NEXT 无关**。

---

## 3. COPY_SCRATCH / credit 表 / 0x13f0 的含义与合法初值；probe 初值是否错误

### 3.1 旧驱动中的语义

1. **`0x13f0`（`COPY_DISPATCHER_CREDIT_TABLE`，3 words）**：
   - 由 VIQ28 的 target address（`0xD27E`）引用，是 dispatcher 与该 runner task（t13）之间的信用/流控表。
   - 旧 CFE host **只把地址编码进 VIQ 配置**（`data_path_init.c:1147-1148`）和 t13 的 R11 高 16 位（`rdd_init.c:453`），**没有 host 初始化这 3 个 word 的代码**。
   - 内容由硬件 dispatcher/runner 在流量过程中更新；probe 2000+ 包进入 q268 而只 pop 16 个时，信用表停在低位是预期现象，不能直接推断“初值应为某个常量”。
2. **`0x1678`（`COPY_LOCAL_SCRATCH`，2 words）**：
   - 是 runner copy task 的运行期本地 scratch（由 `RDD_CPU_RX_COPY_LOCAL_SCRATCH_DTS` 定义，`rdd_data_structures_auto.h:3707-3716`，类型 `RDD_BYTES_8_DTS`）。
   - 旧 CFE host 没有任何初始化写（连 `rdd_init.c` 都不引用它；CFE 旧地址是 `0xd40`）。
3. **`0x13d0`（`PSRAM_GET_NEXT`，4 words）**：t1/t13 R14 高 16 位指针，host 不写；见 §2.6。

### 3.2 probe 与 stock 观测值对照

| 位置 | probe 观测 | stock 观测 | CFE 解读 |
|---|---|---|---|
| `0x13f0` credit[0..2] | `0 / 0x14 / 0x400` | `0 / 0x9c07 / 0x8c07` | 都是“第 0 项 0，后两项为运行期信用/计数”的形态；差异反映流量/调度阶段不同。没有 CFE host 初值可对照。 |
| `0x1678` scratch[0..1] | `0x001d5a04 / 0x00010000` | `0xc0136712 / 0x00010000` | 第 2 个 word 相同（`0x10000`），第 1 个 word 是运行期残留/任务状态；probe 的 copy 路径只处理了很少包，不能据此判错。 |

**结论**：probe 的 `0/0x14/0x400` **不是“明显错误的初值”**；它是运行期状态，而且 probe 当前根本没有写这三处（也没有应从 CFE 抄的“合法初值”）。如果后续要判断它们是否被正确初始化，唯一可靠方法是：**同一 runner 固件镜像、同一流量阶段下 probe 与正常基线对比**，或从 runner 固件反汇编/符号确认其初始化和更新逻辑；不应在 host probe 里硬编码 stock 数值。

---

## 4. TARGET_MEM_ABS_CONTRADICTION 的规则与判断方法

### 4.1 官方定义

`vendor/broadcom-sdk/rdp/drivers/rdp_subsystem/BCM6858/autogen/qm/xrdp_drv_qm_ag.h:598-603` 的 QM 文档：

- `QM_TARGET_MEM_ABS_CONTRADICTION`：“A PD was marked with a target_mem=1 (located in PSRAM) and on the other hand, the absolute address indication was set.”
- `QM_TARGET_MEM_FORCE_COPY_CONTRADICTION`：“A PD was marked with a target_mem=0 (located in DDR) and on the other hand, the force copy indication was set.”
- 状态定义在结构体字段 `:630-642`（错误位在 `:635-636`）；旧 CFE `rdp_drv_qm.c:642-643` 在 sanity check 打印 `qm_target_mem_abs_contradictio`。
- QM ISR 位：`port/xrdp/gen-src/rdp_subsystem/XRDP_AG.h:853-861`，bit10 mask `0x400` 对应 TARGET_MEM_ABS_CONTRADICTION，bit11 mask `0x800` 对应 FORCE_COPY_CONTRADICTION。

### 4.2 组合合法性

| `target_mem_0/1` | `abs` | 是否合法 | 含义 |
|---|---|---|---|
| 0（DDR） | 1 | **合法** | DDR 物理绝对地址（常见：host feed/PD 指向 host DDR buffer） |
| 0（DDR） | 0 | 合法 | 基于 DDR 窗口/offset/BN 的相对寻址 |
| 1（PSRAM） | 1 | **非法 → bit10** | PSRAM 只能用 PSRAM 相对/偏移寻址，不能带绝对地址 |
| 1（PSRAM） | 0 | 合法 | PSRAM 相对地址 |

补充：`target_mem=0` 且 `force_copy` 置位不是 bit10，而是 bit11（FORCE_COPY_CONTRADICTION）。
旧 CFE 自己的 TX copy 路径（`firmware/cpu/xrdp/rdd_cpu_tx_ring.c:148`）先 `RDD_PROCESSING_TX_DESCRIPTOR_ABS_WRITE(1)`，默认 `target_mem_0=0`（`rdd_cpu_tx.h:91-97` 对非 PSRAM buffer 设 target_mem_0=0 并使用物理/偏移规则），**直接证明 `target_mem=0 + abs=1` 不是矛盾**。

### 4.3 对 probe 的判断建议

1. **不要按位猜字段**：COPY PD FIFO 条目是 TX 格式（`rdd_data_structures_auto.h:3483-3490`），应直接用官方宏读：`RDD_PROCESSING_TX_DESCRIPTOR_TARGET_MEM_1_READ`（byte8, bit6, width1，`:456-459`）、`...TARGET_MEM_0_READ`（byte12, bit6, width1，`:520-523`）、`...ABS_READ`（byte12, bit5, width1，`:524-527`）、`...FORCE_COPY_READ`（byte0, bit1, width1，`:412-415`）。其中 `FIELD_GET(v,lsbn,fw)=((v>>lsbn)&mask)`（`access_macros.h:570`），`FIELD_MREAD_8` 先 `MGET_8()` 再按 LSB 编号提取（`:574-577`）。
2. **probe 的 PD FIFO 0x1480 entries 0/1 全 0**：用 TX 宏解读就是 `target_mem=0, abs=0, force_copy=0, valid=0`，这是**空条目**，本身不构成 bit10 矛盾。它只说明 QM 还没有把有效 PD 写进 COPY PD FIFO（或写入但 runner 未消费/已清空）。如果 ISR bit10 仍置位，应：
   - 检查该位是 sticky 的历史状态还是当前 q268 触发；清中断/记录前后快照；
   - 检查 QM 写入 COPY PD FIFO 前使用的 PD 来源（q267/q268 的包对应的 PD/描述符），而不是只看 0x1480 的 0/1；
   - 检查 host 自己构造的 RX/TX/feed PD 是否有 `target_mem=1` 且 `abs=1`；尤其是某个 copy/redirect 路径把 PSRAM 包标记成 PSRAM 却填了物理地址；
   - 检查 `target_mem=0 & force_copy=1` 是否触发 bit11（两者规则不同）。
3. 旧 CFE host 源码中没有比 QM 头文件/驱动打印更细的“target_mem 组合表”；以上规则就是旧 CFE 可提供的判定依据。

---

## 5. 基于旧 CFE 的 probe 最小补齐/修改清单

> 原则：**先验证/增量诊断，不照抄 stock 运行期数值，不添加无来源的 host 初值写**。旧 CFE 已证明 host 静态配置路径存在；当前最缺的是对 COPY 路径运行期状态的观测与断言。

### P0-1 校验 t13/t14 上下文与物理布局（防被任务背景的 +0x20 误导）

- 现状：`xrdp_m3_probe_main.c:3057-3106` 的 `diag87_ctx` 已按 stride 0x80、w4/w5/w8/w10 读取，读法正确。
- 需确认：probe 若自己写 context（或依赖 `data_path_init → rdd_data_structures_init → rdd_local_registers_init`），写入值与 `port/xrdp/gen-src/rdd/rdd_init.c:569-579` 完全一致，且使用相同 `rdp_rnr_write_context()`（`rdp_drv_rnr.c:238-253`）跳过空洞/swab，不被后续 stage 覆盖。
- 期望逻辑值（image1）：
```
t13: R11=0x13F01480, R12=0x00000000, R14=0x13D00400, R16=0x0D940000
t14: R11=0x000016C0, R12=0x000000D9, R14=0x00000000, R16=0x0D5C0000
```
- 追加诊断：逐 word 打印 t13/t14 的 raw 32 words，并同时打印 `swab32(raw[w])` 后的逻辑值，避免误读大小端。

### P0-2 在 `live_dump` 中加入 QM group8，并断言 group8/VIQ28 读回值

- `xrdp_m3_probe_main.c:3377-3500` 的 `rnr_groups[]` 只包含 `{0,3,4,5}`，**漏了 8**。把 8 加进去即可，不需要改初始化。
- 读回 group8 期望：`start_queue=267`、`end_queue=268`、`pd_fifo_base=0x290`（`0x1480>>3`）、`upd_fifo_base=0x2d8`（`0x16c0>>3`）、`rnr_task=14`、`rnr_enable=1`、`pd_fifo_size=2`、`upd_fifo_size=8`、`rnr_bb_id` 与 cpu_rx runner 一致（参考 `data_path_init.c:1672-1682`）。
- VIQ28 读回：target address 应为 `0xD27E`，runner 为 cpu_rx image；`diag_dispatcher`（`:2716-2826`）已经会读 VIQ 配置，只需增加断言/日志；**不要**在没有源码依据的情况下手动重写 VIQ28 或 dispatcher 配置。
- 队列读回断言（CFE 期望）：q268 `copy_dec=HIGH, ddr_copy_disable=1, copy_to_ddr=0, wred=CPU_RX, aggregation_disable=1, fpm_ug=ALL_PASS`；q267 `ddr_copy_disable=0` 其余同；q256 `copy_dec=LOW, ddr_copy_disable=0`。`diag87_qm_dqm`（`:3135-3210`）已有 `drv_qm_queue_get_config`，补 print/assert 即可。

### P0-3 补齐 COPY 路径的只读诊断（当前有明确读错/漏读）

- `xrdp_m3_probe_main.c:3048` 读的是 **0x1540（image1 的 UPDATE_FIFO）**，不是 COPY UPDATE FIFO `0x16c0`；请改为/新增读取 `0x16c0` 的 8 个 entry（`RDD_UPDATE_FIFO_ENTRY_DTS` 格式），保留 0x1540 作为普通 CPU_RX 参考。
- 增加读取 `0x13f0` 3 words、`0x1678` 2 words、`0x13d0` 4 words、`0xD94/0xD5C` wakeup request（`diag87_mem` :3108-3133 现在只扫 0x13c0..0x177c raw，0x13d0/0x13f0/0x1678 虽在范围内但没有语义打印）。
- 对 `0x1480` 4 个 entry 用 TX descriptor accessors 解析 `valid/target_mem_0/target_mem_1/abs/force_copy`，并打印原始 32-bit words；现在只 dump raw 值（`:3046`）。
- 在 `diag87_qm_dqm` 中把 QM ISR bit10/bit11 明确翻译为 `abs_contradiction`/`force_copy_contradiction`，并记录读取前后是否 sticky。

### P1-1 t13/t14 唤醒链验证

```
// 只读检查（伪代码）
g8 = qm_rnr_group_cfg_get(8);
assert(g8.rnr_task == 14 && g8.rnr_enable == 1);
assert(g8.pd_fifo_base == (0x1480>>3) && g8.upd_fifo_base == (0x16c0>>3));
t14 = rnr_context_read(core1, 14);
assert(swab32(t14[reg_id[11]]) == 0x000016c0);
assert(swab32(t14[reg_id[12]]) == 0x000000D9);
t13 = rnr_context_read(core1, 13);
assert(swab32(t13[reg_id[11]]) == 0x13F01480);
assert(swab32(t13[reg_id[14]]) == 0x13D00400);
// 运行期：读 0x16c0 是否出现有效 update entry；读 0xD5C/0xD94 wakeup 状态
```

旧 CFE 没有 t13/t14 的 C 处理代码，因此如果 context 正确、group8 正确、q268 也正确，而 t14 从未消费 0x16c0 或 t13 从未写 0x1480，则问题更可能在：runner 固件版本/入口配置、RNR wakeup 使能/聚合、或上游分类/PSRAM 数据路径，而不是“host 少写某个初值”。

### P1-2 RNR/irq 与初始化顺序核对

- 旧 CFE `rdd_data_structures_init()` 在 `data_path_init` 内执行（含 context 写入、q256/267/268 enable，`rdd_init.c:611-631`）；probe stage3 已调用 `data_path_init`（`:3786`）之后再 `enable_cpu_queues`（`:3794`），顺序正确。
- 需核对 probe 的 `irq_setup`（`:1929-1966`）只使能 M3_RXQ=0 的 RNR 聚合中断；t13/t14 的 wakeup 由 QM group8 在写 update FIFO 时触发，不要求单独 request t13/t14 中断（旧 CFE `rdd_cpu_if_init` 也只写 CPU_RX/RECYCLE 的 interrupt ID，`rdd_cpu_rx.c:53-67`）。但要确认 `data_path_init` 中的 `rdd_local_registers_init` 确实没有被 probe 随后用自己的“最小 context 初始化”覆盖；若 probe 有单独写 context 的代码，逐项比对 §1.3。
- 检查 `rdd_cpu_tc_to_rqx_init/vport_cpu_obj_init` 或 probe 的 `init_tables`（`xrdp_m3_probe_main.c:1968-1988`）是否在 q256/267/268 使能后把相应 TC/vport 映射到正确 CPU 队列/对象；旧 CFE 在 `rdd_data_structures_init` 中完成全量默认映射（`rdd_cpu_rx.c:188-203`）。

### P1-3 feed/ring 检查

- `create_ring_ex` 已自动预填 feed ring；不要额外调 `rdp_cpu_fill_feed_ring()`，也不要手动重写 feed descriptor。
- 诊断：读取 feed ring `read_idx/write_idx`、descriptor 前几项（word0/word1，确认 abs=1、物理地址在 DDR）、data ring 的 read/write/valid 状态；如果有空 feed 项，优先查 `rdp_cpu_ring_buffers_init()` 是否成功分配/clean cache、entries 是否回退，而不是查 QM。
- `rdd_cpu_inc_read_idx` 对 FEED 返回 `BDMF_ERR_INTERNAL`（`rdd_cpu_rx.h:138-175`），这是旧设计；不要尝试让 host 用该 API“推进 feed read_idx”，runner 固件负责。

### P2 不应做的改动

1. **不要**在 host probe 写 `0x13f0`（credit）、`0x1678`（COPY_SCRATCH）或 `0x13d0`（PSRAM_GET_NEXT）的初值；旧 CFE 没有这些写。
2. **不要**按 stock 的 `0/0x9c07/0x8c07` 或 `0xc0136712/0x00010000` 覆盖 probe 的运行期值；两者 runner 固件/流量阶段不同。
3. **不要**改 q268 的 `ddr_copy_disable=1` 或把 q267/q268 合并；这是 CFE 的原始策略。
4. **不要**把旧 CFE 的 runner 表地址（0x0a00/0x0ba0/0x0bc0/0x0d40、wakeup 0x1B0/0x178）硬编码进 probe；probe 必须用自己的 `port/xrdp/gen-src` 地址。

---

## 6. 给 rx-qm-analyst / rx-host-diff 的关键关联点

1. **reg_id/物理偏移纠正**（最影响上下文判读）：每线程物理 stride 是 `0x80`（32 words，含 8 个空洞），`R14@+0x20`、`R16@+0x28`。任务背景中“24 words=0x60B，R16@+0x20”只对“有效 24 words”成立，不能直接用来算物理偏移；`diag87_ctx` 的读法（w8/w10）正确，但任何外部 diff 脚本若按 +0x20 读 R16 会误判。
2. **`0x82a00200` 不是 PSRAM_GET_NEXT**，而是 DQM FPM_ADDR（`data_path_init_basic_data.h:2399`、`XRDP_DQM_AG.c:1572-1575`）。PSRAM_GET_NEXT 在 probe 布局是 `0x13d0`，host 不初始化；如果诊断/对比脚本把 `0x82a00200` 当 PSRAM/feed 地址，会得到错误结论。
3. **q268 `ddr_copy_disable=1` 是 CFE 正常配置**（`data_path_init.c:1523-1528`），q267 为 0；不要把 q268 的 copy 行为“修正”为和 q267 相同。
4. **COPY PD FIFO 是 TX descriptor 格式**；判 `target_mem/abs/force_copy` 请用 TX accessors。`QM_TARGET_MEM_ABS_CONTRADICTION` 只对应 `target_mem=1 & abs=1`；`target_mem=0 & abs=1` 合法；全 0 的 PD FIFO entry 只是空，不是矛盾。
5. **feed 预填已由 `create_ring_ex` 完成**，probe 没有显式 `fill_feed_ring` 不是缺项；如果 rx-host-diff 正建议“补调 fill_feed_ring”，可排除。
6. **host 静态配置在 probe 里已经存在**（`data_path_init` 内的 q267/268、group8、VIQ28、t13/t14 context；stage3 也 enable 了 q256/267/268、创建了 feed/data ring 并配置 coalescing）。probe 当前更明显的问题是**诊断遗漏**：`live_dump` 没 dump group8、`diag_rnr_core1_mem` 读的 0x1540 不是 COPY update FIFO、没有把 0x13f0/0x1678/0x13d0 纳入读回，也没有断言 VIQ28。应先补齐这些观测，再结合 QM/DQM 冻结（pushed=2052/popped=16）判断是 t14/t13 没被唤醒/没消费，还是更上游没有可用的 copy buffer/credit。
7. **旧 CFE 与当前 runner 固件不是同一版本**（2.4.0.00000 vs 2.4.0.168516，旧 CFE 的 runner 表地址也不同）；任何“stock 值”对比都应注明镜像版本和采集阶段。

---

## 7. 关键源码索引（便于复核）

- `vendor/broadcom-sdk/rdp/firmware/cpu/xrdp/rdd_cpu_rx.c:53-67,69-156,188-203,226-247`：CPU_RX ring/feed/recycle 初始化、TC/vport 表、coalescing。
- `vendor/broadcom-sdk/rdp/firmware/cpu/xrdp/rdd_cpu_rx.h:37-175`：ring id、访问器、feed/data 取模规则。
- `vendor/broadcom-sdk/rdp/firmware/cpu/xrdp/rdd_cpu_tx_ring.c:82-165`，`rdd_cpu_tx.h:84-118`：TX copy 路径（合法 target_mem=0 + abs=1）。
- `vendor/broadcom-sdk/rdp/projects/XRDP_CFE/drivers/rdd/rdd_init.c:429-466,522-541,606-654`：t1/t2/t13/t14 上下文、初始化顺序。
- `vendor/broadcom-sdk/rdp/projects/XRDP_CFE/drivers/rdp_subsystem/BCM6858/data_path_init.c:1145-1150,1351-1364,1413-1534,1580-1600,1659-1682,1787-1831`：VIQ28、DQM、队列、group3/8、_data_path_init 顺序。
- `port/xrdp/gen-src/rdd/rdd_init.c:499-509,565-587`：当前 runner 镜像对应的 t1/t2/t12/t13/t14 上下文。
- `port/xrdp/gen-src/rdd/rdd_runner_defs_auto.h:220-224,324-328,337-341,364-368,433-435,447-451`：COPY 相关表地址/大小。
- `port/xrdp/gen-src/rdd/rdd_data_structures_auto.h:412-415,456-459,520-527,2240-2334,2412-2463,3483-3490,3707-3716,3765-3772`：PD/UPDATE FIFO/scratch 数据类型与 TX 字段访问宏。
- `port/xrdp/gen-src/rdp_subsystem/xrdp_drv_qm_ag.h:673-702`：q_context 字段含义；`xrdp_drv_qm_ag.h:158-180`：rnr_group_cfg 字段含义。
- `port/xrdp/gen-src/rdp_subsystem/rdp_cpu_ring.c:462-611,1113-1147`，`rdp_cpu_ring_inline.h:545-640`：host ring 创建、feed 预填。
- `port/xrdp/xrdp_m3_probe_main.c:1798-1928,1968-1988,3010-3133,3135-3210,3377-3500,3764-3849`：probe ring/诊断/stage3。

（完）