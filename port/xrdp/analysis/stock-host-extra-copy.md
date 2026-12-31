# stock-host-extra-copy: stock 6.18 host 侧 PSRAM / free-list / CPU_RX_COPY 预初始化反查

任务：task-33 追加（lead 追问 m00612）。范围：只读反查 stock 6.18.69 全量 rdpa 栈是否在 `rdpa_system_init` / `system_post_init` / `cpu_host_cfg` / `rdpa_cpu` 等路径里初始化了 CPU_RX_COPY 依赖的 PSRAM packet buffer pool/free list、`RDD_CPU_RX_PSRAM_GET_NEXT_SCRATCHPAD`(0x13d0)、`CPU_RX_SCRATCHPAD`(0x400)、PSRAM `MEMORY_DATA`/psi allocation、`rdp_mm_psram`/psram pool、`CPU_RX_COPY` credit(0x13f0)，或 feed/data ring prefill。

只写本文件；不改业务源码/ko/板。前序报告见 `port/xrdp/analysis/stock-host-extra.md`。

## 0. 结论（先看这里）

1. **stock host 不初始化 PSRAM packet buffer pool / free-list 内容，也不写 `0x400`、`0x13d0`、`0x13f0`、`0x1480`、`0x16c0`、`0x1678` 等 image_1 表内容。** host 只做三件与 PSRAM 相关的事：
   - `sbpm_init()` 写 `SBPM REGS_INIT_FREE_LIST`（`base=0, init_offset=0xfff, bsy=0, rdy=0`）及 UG0/UG1 阈值；由硬件据此构建 PSRAM free list。随后 `rdp_block_enable()` 轮询 `ag_drv_sbpm_regs_init_free_list_get()` 等 `rdy`。
   - `runner_init()` 调 `drv_rnr_mem_init()` 把每个 RNR 的 `RNR_MEM`（0x4000B）与 `RNR_CNTXT`（0x800B）清零；`drv_rnr_load_microcode()` 载入 5 份 runner fw；`drv_rnr_dma_cfg()` 配置每核 DDR/PSRAM DMA base/size（PSRAM base=`0x82600000>>20`, size=128B, static_offset=0）；后面把 PSRAM UBUS slaves 16..19 的 RNR quad flow-control token 设为 8。
   - `system_attr_clock_gate_write()` → `drv_psram_config_clock_autogate()` 只写 PSRAM clock gate 寄存器（`0x8268000c`），不碰 PSRAM 数据。
2. **`drv_sbpm_default_val_init()`（写 `SP_RNR_LOW/HIGH`、`UG_MAP_LOW/HIGH` 初值）只在 `#ifdef RDP_SIM` 下调用。** 实际 stock `rdpa_core_probe.ko` 与当前 probe `.ko` 的 `_data_path_init`/`data_path_init` 都没有该 CALL26 重定位；两模块中也没有任何对它的调用重定位（函数本体存在，供 CLI/兼容路径）。因此 **stock kernel 也没有初始化这 4 个 SBPM 映射寄存器**；如果怀疑 probe 运行环境与 stock 不同，应比较两边 live 寄存器值（§6），而不是把它当作 probe 相对 stock 缺失的 host init。
3. **DQM tokens/pop 不是 host 写初值。** `dqm_init()` 只写 `fpm_addr`、`buf_base`、`buf_size`；`rdp_block_enable()` 只通过 `QM_ENABLE_CTRL` 打开 `fpm_prefetch_enable=1`、`reorder_credit_enable=1`、`dqm_pop_enable=1`、`rmt_fixed_arb_enable=1`、`dqm_push_fixed_arb_enable=1`。没有 host 调用 `ag_drv_dqm_dqmol_poptoken_set/pushtoken_set/tokens_used_set` 等 token 计数 setter。probe 的 DQM token 计数（p110=291，p96=295）与 stock（p96=296）差异是运行时硬件计数，不是静态 host 配置差异。
4. **feed/data ring 初始 prefill 在 stock/probe 都存在。** `rdp_cpu_ring_create_ring_ex()` → `rdp_cpu_ring_buffers_init()`：FEED ring 为 entries 0..N-2 分配 DDR packet buffer 并写入 feed descriptor，设置 `shadow_write_idx=N-1`；DATA ring 清零 descriptor；RECYCLE ring 清零 word0/1。probe 创建 feed16 走同一函数，p110/p111 日志 `feed16 widx=16383` 证明 prefill 已发生。**stock 相对 probe 多的是运行时 `rdp_cpu_fill_feed_ring()` 重填 kthread、ring17/18 + feed/recycle 线程和 ring3/4 host CPU 队列**，不是 PSRAM/CPU_RX_COPY 静态表初始化。
5. **`img1-diff-stock-vs-p86.txt` 直接证明关键字段 stock 也是 0/相同：** `0x13d0` stock=0、M3=0；`0x16c0` 两边全 0；`0x1480` entries 0/1 两边全 0（0x14a0/0x14b0 非空两边都有）；`0x13f0` 两边 0；`0x13f4/0x13f8` 为运行时 credit（stock 动态、M3 固定 20）；`0x13ec` stock=0 vs M3=1（scratch）；`0x400` p110 读 0。故 probe 的 0x13d0=0 / 0x16c0=0 不是缺少 host 预初始化，而是与 stock 一致的空闲/运行时状态。
6. **其他 stock 模块没有 PSRAM/SBPM 初始化。** 该目录下只有 `rdpa_core_probe.ko` 有 `sbpm`/`psram` 符号（277 个匹配）；`bcm_enet_probe.ko`、`rdpa_gpl_probe.ko`、`bcm_support_probe.ko`、`bdmf_probe.ko`、`bcm_lport_phys.ko`、`sdhci-bcm63xx.ko` 均无 SBPM/PSRAM 符号或字符串。
7. **没有 `rdp_mm_psram`/psram pool host 代码。** 对 `port/rdpa-core` 的 `*.c` 全量检索 `rdp_mm_psram|mm_psram|psram_pool|psram.*alloc` 无匹配；`PSRAM` 引用仅集中在寄存器驱动/CLI、RNR DMA 配置、clock gate、BBH RX/TX 寄存器定义及 `data_path_init.c:1216-1219` 的 DMA base 计算。stock 二进制中的 `ag_drv_psram_cfg_ctrl_set`/`ag_drv_psram_memory_data_set` 调用点位于 `bcm_psram_cli_set`（stock 0xbfa4c，调用点 0xbfa98/0xbfc0c），不是 init 路径。
8. **结论：probe 不需要补写 PSRAM pool/free-list 内容、0x400/0x13d0/0x13f0 初值或 DQM token 初值。** 若 probe q268 仍只消费 5 PD 后停住，优先验证的是 stock 的 host buffer 生命周期（ring17/18 + feed/recycle kthread、ring3/4、reason→TC/RXQ）与 live SBPM/PSRAM/DQM 寄存器状态，而不是再添加静态 PSRAM 表初始化。

## 1. 分析对象与 sha256

Stock 模块目录：
`immortalwrt/build_dir/target-aarch64_cortex-a53_musl/linux-bcm6858_generic/bcm6858-drivers/ipkg-aarch64_cortex-a53/kmod-bcm6858-drivers/lib/modules/6.18.69/`

| 文件 | 大小 (B) | sha256 |
|---|---:|---|
| stock `rdpa_core_probe.ko` | 4,466,984 | `375bbed7267e0a8bb788b1ede7e721cb8545f013c84bee864ecb89765bd2722d` |
| stock `rdpa_gpl_probe.ko` | 88,936 | `0c6268f7f31212ac1277a1deb4700ea726f8f1adf359d93de6489cf610192bcf` |
| stock `bcm_enet_probe.ko` | 147,496 | `4de6c120878e465f3f01f18b7b8455f495fcc345a51e4e812007c770c74e30f2` |
| 当前 `port/xrdp/xrdp_m3_probe.ko`（18:20 重建） | 6,160,520 | `a51816223f5e0d973b9f3f7caa3cfccec10ab49bc53a86d98d79bffb26529bc6` |

注：前序 `stock-host-extra.md` 记录的是旧 probe `a06a9160...`（6,093,648B）；本文件所有 probe 偏移均针对当前 `a5181622...`。

参考源码/日志：
- 源码：`port/rdpa-core/rdp_subsystem/data_path_init.c`、`rdp_drv_rnr.c`、`rdp_drv_psram.c`、`rdp_drv_sbpm.c`、`xrdp_drv_sbpm_ag.c`、`xrdp_drv_psram_ag.c`、`rdp_cpu_ring.c`、`rdp_cpu_ring_inline.h`、`rdp_drv_qm.c`、`rdd/rdd_init.c`、`rdpa/rdpa_cpu_ex.c`、`rdpa/rdpa_system_ex.c`。
- 日志：`port/owrt-test/logs/p110-a-m3-full.txt`、`p111-summary.txt`、`p112-probe-img1-0x400.txt`、`p112-probe-rnr1-regs.txt`、`img1-diff-stock-vs-p86.txt`、`p96-stockprobe-all.txt`、`p96-summary.txt`、`stock-copycredit-traffic.txt`。
- 前序报告：`port/xrdp/analysis/stock-host-extra.md`、`rxcopy-analysis.md`、`t13-analysis.md`、`cfe-ref.md`。

## 2. 源码证据：与 PSRAM/free-list/CPU_RX_COPY 相关的 host 初始化全量清单

### 2.1 `data_path_init()` 初始化顺序（stock/probe 共用）

`port/rdpa-core/rdp_subsystem/data_path_init.c` 的 `_data_path_init()`（行 2467-2520）顺序：
`fpm_init`(2488) → `qm_init`(?)（内含 `dqm_init` 1896-1907）→ `runner_init`(?) → `bbh_rx_init` → `bbh_tx_init` → `sbpm_init`(2496) → `cnpl_init` → `dma_sdma_init` → `dispatcher_reorder_init` → `natc_init` → `rdp_hash_init` → `rdp_block_enable`(2517)。

| 函数 | 文件:行 | 实际动作 | probe 是否执行 |
|---|---|---|---|
| `fpm_init` | `data_path_init.c:641-678` | `drv_fpm_init(rdp_ddr_pkt_base_virt, fpm_buf_size)`；写 FPM xon/xoff、`init_mem=1` 并轮询 reset 完成、`pool1_en=1`、中断配置。**只初始化 DDR packet pool，不含 PSRAM pool。** | 是（同源，p110 init chain rc=0） |
| `dqm_init` | `data_path_init.c:1896-1907` | `ag_drv_dqm_fpm_addr_set(RU_BLK(FPM)+POOL1_ALLOC_DEALLOC)`；`ag_drv_dqm_buf_base_set(fpm_base_phys_addr)`；`ag_drv_dqm_buf_size_set(buf_size)`。**只写 3 个寄存器，无 token 计数、无 PSRAM 指针。** | 是（p110 q268 DQM CFG=00400003/00606480/80000000，与 stock 相同） |
| `runner_init` | `data_path_init.c:1160-1300` | `drv_rnr_cores_addr_init()`(1181)；`drv_rnr_mem_init()`(1182)；`drv_qm_update_queue_tables()`(1183)；`drv_rnr_load_microcode()`(1184)；`drv_rnr_load_prediction()`(1193)；scheduler cfg；填 `rnr_dma_cfg` DDR base/size (1204-1214) 和 PSRAM base/size (1215-1222)；`drv_rnr_dma_cfg()`(1224)；`rdd_data_structures_init()`(1265)；`rnr_frequency_set`；`parser_init`；每 quad profiling init(1282)；powersave/DMA arb；`ag_drv_rnr_quad_ext_flowctrl_config_token_val_set` 对 XRDP slave=1、PSRAM slaves 16..19=8 (1288-1292)。 | 是 |
| `drv_rnr_mem_init` | `rdp_drv_rnr.c:118-136` | 每核 `MEMSET(RNR_MEM.addr[rnr] + HIGH, 0, mem_byte_num=0x4000)` 与 `MEMSET(RNR_CNTXT.addr[rnr] + MEM_ENTRY, 0, mem_cntxt_byte_num=0x800)`。**image_1 RNR_MEM 内的 0x400、0xC00、0x13d0、0x13f0、0x1480、0x16c0、0x1678 都在清零范围内。** | 是（probe 二进制 memset_io 0x4000/0x800） |
| `drv_rnr_load_microcode` | `rdp_drv_rnr.c:138-...` | 写 `RNR_INST` 指令内存（5 份 fw），不写 RNR_MEM 数据表。 | 是 |
| `drv_rnr_dma_cfg` | `rdp_drv_rnr.c:55-70` | 每核 `ag_drv_rnr_regs_cfg_ddr_cfg_set(rnr_idx, ddr_base, ddr_buf_size, 0)`；BCM6858 额外 `ag_drv_rnr_regs_cfg_psram_cfg_set(rnr_idx, psram_base + rnr_idx/4, 128, 0)`。PSRAM base=`xrdp_virt2phys(PSRAM)+RU_REG_OFFSET(PSRAM,MEMORY_DATA)>>20`，static_offset=0。 | 是（p112 RNR1 PSRAM_CFG=0x826/0，DDR_CFG=0x380/4） |
| `rdd_data_structures_init` | `rdd/rdd_init.c:970-1072` | 初始化 context/local regs；`rdd_set_queue_enable(QM_QUEUE_CPU_RX,1)`、`QM_QUEUE_CPU_RX_COPY_NORMAL(268,1)`、`QM_QUEUE_CPU_RX_COPY_EXCLUSIVE(267,1)`(1015-1017)；timers、rx default flow、projections、`rdd_cpu_proj_init`（含 `ag_drv_rnr_regs_cfg_cpu_wakeup_set(get_runner_idx(cpu_rx_runner_image), CPU_RX_METER_BUDGET_ALLOCATOR_THREAD_NUMBER)`）。**不写 0x13d0/0x13f0/0x1480/0x16c0 内容，也不写 PSRAM 数据。** | 是 |
| `bbh_rx_init` | `rdp_drv_bbh_rx.c:116,141` | `ag_drv_bbh_rx_dispatcher_sbpm_bb_id_set`、`ag_drv_bbh_rx_general_configuration_sbpmcfg_set`；使能 BBH RX 使用 SBPM。 | 是（p110 DIAG bbh_rx[0..7] sbpmen=1, sbpm_bb=48） |
| `sbpm_init` | `data_path_init.c:761-794` | `base_addr=SBPM_BASE_ADDRESS(0)`、`init_offset=SBPM_INIT_OFFSET(0xfff)`（`rdp_platform.h:53-54`）；`ag_drv_sbpm_regs_init_free_list_set(0,0xfff,0,0)`(772)；UG0 `excl_low_thr=900`、`0x320/0x14`(774-778)；非 CFE 再设 UG1 `0x800/0x14`(780-785)。`drv_sbpm_default_val_init()` 只在 `#ifdef RDP_SIM`(787-789)。 | 是（p110 init chain sbpm_init rc=0） |
| `rdp_block_enable` | `data_path_init.c:2288-2344` | 轮询 `ag_drv_sbpm_regs_init_free_list_get()` 直到 rdy(2307-2311)；使能 XLIF/BBH RX、dispatcher reorder、QM（`qm_enable_ctrl`：`fpm_prefetch_enable=1, reorder_credit_enable=1, dqm_pop_enable=1, rmt_fixed_arb_enable=1, dqm_push_fixed_arb_enable=1`，2291-2297）、UBUS masters、TCAM invalidate、RNR enable。 | 是（p110 rdp_block_enable rc=0） |
| `system_attr_clock_gate_write` | `rdpa/rdpa_system_ex.c:78-101` | 7 个 clock-gate helper：BBH TX/RX、BACIF、runner、QM、dispatcher、PSRAM；wait=0xC8。PSRAM 只调 `drv_psram_config_clock_autogate`。 | 是（probe `xrdp_m3_apply_clock_gates`；p110 psram @0x8268000c new/rb=0xc801） |
| `drv_psram_config_clock_autogate` | `rdp_drv_psram.c:32-42` | 仅读写 `PSRAM CONFIGURATIONS_CLK_GATE_CNTRL`（bypass_clk_gate/timer_val），不写 `MEMORY_DATA`/`CFG_CTRL`。 | 是 |
| `system_post_init_ex` | `rdpa/rdpa_system_ex.c:270+` | 仅 full_flow_cache（if `rdpa_method_fc`）、64 项 `rdd_ag_cpu_rx_cpu_reason_to_tc_set`、auto_gate=0 与 clock gate；无 PSRAM pool。 | 部分：probe 未调该函数，但 clock gate 已单独做，其余非 PSRAM 初始化（见前序报告） |
| `system_attr_cfg_write_ex` | `rdpa/rdpa_system_ex.c:135+` | 只写 `RDD_FORCE_DSCP_ADDRESS_ARR[0]` 与 `RDD_CPU_REDIRECT_MODE_ADDRESS_ARR`；无 PSRAM/credit。 | probe 未调，但无 PSRAM 相关性 |

### 2.2 SBPM / PSRAM / DQM 关键源码片段

- `sbpm_init()` 的 `ag_drv_sbpm_regs_init_free_list_set` 最终在 `port/rdpa-core/rdp_subsystem/xrdp_drv_sbpm_ag.c:133-155` 设置 `REGS_INIT_FREE_LIST` 的 `INIT_BASE_ADDR`/`INIT_OFFSET`/`BSY`/`RDY` 字段（`XRDP_AG.h:16934` offset `0x0`）。硬件 free-list builder 是 PSRAM pool 的唯一初始化来源。
- `drv_sbpm_default_val_init()`（`rdp_drv_sbpm.c:152-165`）写 `REGS_SBPM_SP_RNR_LOW/HIGH`（offset `0x184/0x188`）、`REGS_SBPM_UG_MAP_LOW/HIGH`（offset `0x18c/0x190`），初值见 `rdp_drv_sbpm.h:36-39`（`SP_RNR_LOW=0xffff`, `SP_RNR_HIGH=0`, `UG_MAP_LOW=0x7ffb0000`, `UG_MAP_HIGH=0xffffd555`）。调用点只在 `data_path_init.c:787-789` 的 `#ifdef RDP_SIM` 内。
- `PSRAM_MEMORY_DATA_REG_OFFSET=0x0`（`XRDP_AG.h:16095`），`PSRAM_CONFIGURATIONS_CLK_GATE_CNTRL_REG_OFFSET=0x8000c`（`XRDP_AG.h:16103`）。`data_path_init.c:1216-1219` 只用 `RU_BLK(PSRAM)+MEMORY_DATA` 计算 RNR PSRAM DMA base，不写 PSRAM 数据。
- `xrdp_drv_psram_ag.c` 中 `ag_drv_psram_memory_data_set`/`cfg_ctrl_set` 只由 `bcm_psram_cli_set` 等 CLI/API 调用；stock 二进制调用点在 `bcm_psram_cli_set`（0xbfa4c）内部（0xbfa98/0xbfc0c），不在 init 链。
- `rdp_drv_qm.c:57-73 drv_qm_update_queue_tables()` 只写 `RDD_PROCESSING_QUEUE_DYNAMIC_MNG_TABLE`/`RDD_GENERAL_QUEUE_DYNAMIC_MNG_TABLE` 的 US/DS/EPON start/end（image_1），不写 PSRAM/free-list。
- `rdp_drv_qm.c:363,373` 只在队列初始化时 `ag_drv_qm_dqm_valid_cnt_set(i, 0)`（清 valid count），不是 token 初值。`rdp_drv_qm.c` 没有写 DQM tokens 的 host init。
- `rdp_drv_qm.c:449-466` 是队列 disable/enable 时 `ag_drv_dqm_dqmol_cfgb_set(q_idx, 0/1)`（队列上下文 DQM enable），不是全局 token 计数。
- `CPU_RX_COPY` 的 host 配置只在 `data_path_init.c:1544-1548`（dispatcher VIQ28 credit table address `IMAGE_1_CPU_RX_COPY_DISPATCHER_CREDIT_TABLE_ADDRESS>>3 | thread13<<12`）、`2085-2096`（q267/268 配置+使能）、`2239-2262`（QM group8）、`rdd_init.c:571-579,744-752`（RNR context t13/t14 地址编码）。这些只编码地址/队列参数，不写表内容。
- q268 NORMAL 配置：`copy_dec_profile=QM_COPY_DEC_PROFILE_HIGH`(=1)、`wred_profile=QM_WRED_PROFILE_CPU_RX`、`ddr_copy_disable=1`、`copy_to_ddr` 保持 0；q267 EXCLUSIVE：`ddr_copy_disable=0`。两者 `drv_qm_queue_enable`。p96/p110 q268 raw context `00000f1d` 与 stock 相同。

### 2.3 为什么 image_1 的 0x400/0x13d0/0x13f0 不由 host 初始化

- `rdd_init.c:571-579` 仅把地址编码进 RNR context：t13 R14=`0x400 | (0x13d0<<16)`（`CPU_RX_SCRATCHPAD` + `PSRAM_GET_NEXT_SCRATCHPAD`），R11=`0x1480 | (0x13f0<<16)`（`PD_FIFO` + `CREDIT_TABLE`）；t14 R16=`0xD5C<<16`、R11=`0x16c0`（`UPDATE_FIFO`）。这些是 runner 上下文寄存器值，不是对 0x400/0x13d0 等数据内存的写操作。
- `drv_rnr_mem_init()` 已把整个 RNR_MEM 0x4000 清零，因此 init 后这些位置本来就是 0；`drv_rnr_load_microcode()` 只写 `RNR_INST`。后续 `0x13f0` credit、`0x1480` PD FIFO、`0x16c0` update FIFO、`0x1678` local scratch 的非零值是 runner/硬件运行时写入。
- p86 镜像对比（`port/owrt-test/logs/img1-diff-stock-vs-p86.txt`）显示：`0x13d0` stock=0、M3=0；`0x13f0` stock=0、M3=0；`0x16c0` 两边全 0；`0x1480` entries0/1 两边 0，而 0x14a0/0x14b0 非空两边都有；`0x13f4/0x13f8` 是运行时动态 credit（stock `c80b0000`/`0000b80b` 等，M3 `14000000`/`00000400` = 20）；`0x13ec` stock=0 vs M3=1（CPU_RX_INTERRUPT_SCRATCH）；`0x1678` stock 动态、M3 冻结（CPU_RX_COPY_LOCAL_SCRATCH）。
- 因而 **不能把 0x13d0=0 或 0x16c0=0 当作缺少 host 初始化的证据**；stock 空闲时同样为 0。若 probe q268 的 t13 只消费 5 PD 后停住，原因在运行时（host buffer 生命周期、credit/thread 状态或 PSRAM free list 状态），不是这些表缺初值。

### 2.4 feed/data ring prefill（源码 + 实测）

- `rdp_cpu_ring_create_ring_ex()`（`rdp_cpu_ring.c:462-611`）在 line 571 调 `rdp_cpu_ring_buffers_init()`。
- `rdp_cpu_ring_buffers_init()`（`rdp_cpu_ring_inline.h:545-640`）：
  - 非 FEED/非 RECYCLE 的 DATA ring：清零 4 words × entries，cache clean，`shadow_write_idx=0`（550-565）；
  - RECYCLE ring：清零 word0/1（566-579）；
  - FEED ring：对 entries 0..num_of_entries-2 调 `databuf_alloc` 分配 DDR packet，写 swapped feed descriptor，cache clean，`shadow_write_idx=num_of_entries-1`（580-637）。
- `rdp_cpu_fill_feed_ring()`（`rdp_cpu_ring.c:1113-1147`）只是运行时重填（`alloc_and_assign_packet_to_feed_ring` + feed ring lock/idx 更新），由 stock feed kthread `_rdpa_feed_thread_handler`（`rdpa_cpu_ex.c:455-480`，line 464）调用；stock recycle kthread 在 405-444，`cpu_rxq_feed_and_recycle_rings_init` 在 507+ 创建。
- probe `xrdp_m3_create_feed_ring` 调 `rdp_cpu_ring_create_ring_ex`；p110 日志 `feed ring id=16 chosen_entries=16384 ... widx=16383`，p111 日志 `feed16 ridx 2 / widx 16383`，证明 prefill 已发生。probe 默认 `recycle_rings=0`，未调用 `rdp_cpu_fill_feed_ring`；这是运行时重填/生命周期差异，不是初始 prefill 缺失。

### 2.5 其他 stock 模块检查

- 遍历 stock 模块目录 `*.ko`：只有 `rdpa_core_probe.ko` 定义 `sbpm`/`psram`/`data_path_init` 符号（277 个匹配）；`bcm_enet_probe.ko`、`rdpa_gpl_probe.ko`、`bcm_support_probe.ko`、`bdmf_probe.ko`、`bcm_lport_phys.ko`、`sdhci-bcm63xx.ko` 匹配数均为 0；`bcm_enet_probe.ko`/`rdpa_gpl_probe.ko` 的 `strings` 也无 SBPM/PSRAM/init free list 字样。
- `port/rdpa-core` 全量 C 源中 `PSRAM` 相关主机代码仅：`rdpa_system_ex.c`（clock gate）、`rdd_init.c`（4 处，context 编码）、`rdp_drv_rnr.c`（DMA cfg）、`rdp_drv_psram.c`（clock gate）、`data_path_init.c`（DMA base + sbpm）、`rdp_drv_bbh_tx.c`（仅 CLI 打印）、`xrdp_drv_psram_ag.c`/`xrdp_drv_sbpm_ag.c`（寄存器驱动/CLI）。无 `rdp_mm_psram`/`psram_pool`/`psram.*alloc`。

## 3. 二进制证据（AArch64 .ko，`llvm-objdump -dr`）

注：本环境 GNU `objdump` 不识别 AArch64 .ko，需用 `llvm-objdump`。以下偏移为节内地址（stock/probe 各自 `.text` 基址 0）。

| 函数 | stock `rdpa_core_probe.ko` | 当前 probe `xrdp_m3_probe.ko` | 说明 |
|---|---:|---:|---|
| `data_path_init` | 0x62b48 | 0x12620 | wrapper；stock 0x62bf0 `bl 0x61a40`（内联主体）；probe 0x126c4 `bl 0x10830`（`_data_path_init`） |
| `_data_path_init` / inline body | 0x61a40 | 0x10830 | 共同初始化主体 |
| `drv_rnr_mem_init` | 0x740a8 | 0x1c328 | 调用点 stock 0x62028，probe 0x11494；内部 memset 0x4000 + 0x800 |
| `drv_rnr_load_microcode` | 0x74140 | 0x1c3c0 | 调用点 stock 0x62030，probe 0x1149c |
| `drv_rnr_dma_cfg` | 0x73e84 | 0x1c104 | 调用点 stock 0x62168，probe 0x115d0；内部调用 ddr_cfg_set + psram_cfg_set（stock 0x73ef4） |
| `ag_drv_rnr_regs_cfg_ddr_cfg_set` | 0xe9ba0 | 0x4cd40 | RNR DDR DMA 配置 |
| `ag_drv_rnr_regs_cfg_psram_cfg_set` | 0xe9cf0 | 0x4ce90 | RNR PSRAM DMA 配置 |
| `ag_drv_sbpm_regs_init_free_list_set` | 0xedb08 | 0x4e348 | 调用点 stock 0x62484，probe 0x117d0 |
| `ag_drv_sbpm_regs_init_free_list_get` | 0xedba0 | 0x4e3e0 | 调用点 stock 0x62904，probe 0x12014 |
| `rdd_data_structures_init` | 0x4d6cc | 0x80cc | 调用点 stock 0x621b0，probe 0x11600 |
| `system_data_path_init` | 0x3b6c8 | —（probe 主流程直接调 `data_path_init`） | stock `system_post_init` 链 |
| `system_attr_clock_gate_write` | 0x39aa0 | —（probe `xrdp_m3_apply_clock_gates`） | stock 0x39b08 调 `drv_psram_config_clock_autogate` 0x71ea0 |
| `drv_psram_config_clock_autogate` | 0x71ea0 | — | 只写 clock gate |
| `_rdpa_feed_thread_handler` | 0x3b60 | —（probe 无） | stock feed refill 线程；引用 `rdp_cpu_fill_feed_ring` 0x63d2c |
| `rdp_cpu_fill_feed_ring` | 0x63d2c | 0x130ac | stock 由 feed 线程运行时调用；probe 仅有符号，无调用 |
| `rdp_cpu_ring_create_ring_ex` | 0xcc | 0x64 | 共同 create/buffers_init |
| `rdp_cpu_ring_create_ring` | 0x4cc | 0x464 | 共同 |
| `cpu_attr_rxq_cfg_write` | 0xa00 | —（probe 无） | stock 0xf88 调 `rdp_cpu_ring_create_ring_ex` |
| `drv_sbpm_default_val_init` | 0x75b20 | 0x1d744 | 函数本体存在，但两模块均 **无任何 CALL26 重定位引用** |

### 3.1 stock/probe 的 SBPM 初始化指令级证明

stock `data_path_init` 内联主体：
```
0x6246c: mov w3, #0
0x62470: mov w2, #0
0x62474: mov w1, #0xfff
0x62478: mov w0, #0
0x62484: bl ag_drv_sbpm_regs_init_free_list_set   ; 0xedb08
0x62490: mov w0, #0x384  ; 900
0x62494: mov w1, #0x14   ; 20
0x624a0: bl ag_drv_sbpm_regs_sbpm_ug0_excl_low_trsh_set
...
0x62904: bl ag_drv_sbpm_regs_init_free_list_get  ; 0xedba0
0x6290c: mov x21, #0xc8   ; 200 次轮询
0x62918: bl __const_udelay
```
probe `_data_path_init`：
```
0x117b8: mov w3, #0
0x117bc: mov w2, #0
0x117c0: mov w1, #0xfff
0x117c8: mov w0, #0
0x117d0: bl ag_drv_sbpm_regs_init_free_list_set   ; 0x4e348
0x117dc: mov w0, #0x384 ; 900
0x117e0: mov w1, #0x14  ; 20
0x117ec: bl ag_drv_sbpm_regs_sbpm_ug0_excl_low_trsh_set
...
0x12014: bl ag_drv_sbpm_regs_init_free_list_get  ; 0x4e3e0
0x1201c: mov x0, #0xc8
0x12028: bl usleep_range_state
```
结论：两者参数、顺序、轮询完全一致。

### 3.2 无 DQM token setter 调用

- stock/probe 都有 DQM token setter 符号（`ag_drv_dqm_dqmol_poptoken_set`/`pushtoken_set`/`tokens_used_set`/`num_popped_set` 等），但 `llvm-objdump -r` 全模块检索中 **没有** 对这些 setter 的 CALL26 调用；只有 getter 在 CLI/诊断路径被调用。
- 唯一的 `ag_drv_qm_dqm_valid_cnt_set` CALL26 在 stock 0x73158 / probe 0x1bb34，来自 `rdp_drv_qm.c:363/373` 的队列初始化 `valid_cnt=0`，不是 token 计数。
- probe `_data_path_init` 里可见的 DQM 调用仅为 `ag_drv_dqm_fpm_addr_set`(0x11b50)、`ag_drv_dqm_buf_base_set`(0x11b60)、`ag_drv_dqm_buf_size_set`(0x11b70)，与 stock `dqm_init()` 源码一致；stock 编译器将这三者内联进 `_data_path_init`，无独立 CALL26 符号。
- `ag_drv_qm_enable_ctrl_set` 调用点 stock 0x62a40 / probe 0x12194，位于 `rdp_block_enable()` 路径，参数含 `dqm_pop_enable=1`、`dqm_push_fixed_arb_enable=1` 等。

### 3.3 无 `drv_sbpm_default_val_init` 调用

- 两模块 `llvm-objdump -r | grep drv_sbpm_default_val_init` 输出为空（0 条重定位）；`_data_path_init` 也无该调用。
- 该函数只写 `SP_RNR_LOW/HIGH`、`UG_MAP_LOW/HIGH` 四个 SBPM 寄存器；正常 kernel/CFE 构建均未调用，RDP_SIM 才调用。

### 3.4 PSRAM 数据/控制 setter 只出现在 CLI

- stock `rdpa_core_probe.ko` 中 `ag_drv_psram_cfg_ctrl_set`/`ag_drv_psram_memory_data_set` 的 CALL26 在 `bcm_psram_cli_set`（0xbfa4c）内部（0xbfa98、0xbfc0c），以及其它 PSRAM CLI/诊断函数；不在 `data_path_init`/`system_post_init` 调用链。
- probe 模块（裁剪了 CLI）仅有 `ag_drv_rnr_regs_cfg_psram_cfg_set`(0x1c174) 的 DMA 配置调用，无 PSRAM memory_data/cfg_ctrl setter。

## 4. 实测日志/镜像对比证据

| 证据 | 值 | 说明 |
|---|---|---|
| p110 init chain | `sbpm_init rc=0`、`rdp_block_enable rc=0`、`fpm_init rc=0`、`runner_init rc=0` 等 | probe 确实跑完 SBPM/PSRAM 相关初始化，无错误 |
| p110 PSRAM clock gate | `@0x8268000c old=0x0 new=0xc801 rb=0xc801` | PSRAM clock gate 已配置并回读一致 |
| p110 rnr1 scratch | `scratchpad[0x400]=00000000 ...`；`psram_next_scratch[0x13d0]=00000000`；`intr_scratch[0x13ec]=01000000` | 0x400/0x13d0 为 0，与 stock 空闲值一致（见 p86 diff） |
| p112 RNR1 regs | DDR_CFG @+0x40: base=0x380, buf_size=4；PSRAM_CFG @+0x44: base=0x826, buf_size=0, static_offset=0 | 与 stock `runner_init` 计算的 PSRAM/DDR DMA 配置一致 |
| p112 image1 | 0x13f0=`00000000/14000000/00000400`（credit=20）、0x14a0/0x14b0 PD FIFO 非空、0x16c0 全 0、0x1678=`001d4e04 00010000` | 与 stock 空闲/动态特征一致；0x16c0=0 非异常 |
| p86 img1 diff | `0x13d0` stock=0/M3=0；`0x16c0` 两边 0；`0x1480` entries0/1 两边 0；`0x14a0/0x14b0` 两边非空；`0x13f4/0x13f8` stock 动态 vs M3 固定 20；`0x1678` stock 动态 vs M3 冻结 | 直接排除“0x13d0/0x16c0/0x13f0 表内容缺少 host 初始化”的假设 |
| p110/p96 DQM | p110 tokens=0x123(291)、pushed=0xc1(193)、popped=7；p96 probe tokens=295、stock=296；q268 raw context/DQM CFG/QM en_ctl/group8 stock=probe | token 计数差异是运行时；host 无 token setter 调用 |
| p111 feed ring | `feed16 widx=16383`，`occupancy=16381`，IRQ36 2 次 | feed16 prefill 正常 |
| p110 ring17/18 | `recycle_rings=0`，ring17/18 created=0 | probe 默认未建 stock 的 recycle rings/kthreads |

## 5. probe 缺失项清单（相对 stock，按优先级；聚焦 PSRAM/CPU_RX_COPY）

### P0-1：host CPU 缓冲/回收生命周期（最优先，但非 PSRAM pool 静态初值）

- stock：`system_post_init_cpu_host_cfg` 创建 CPU 对象；`cpu_attr_int_connect_write` 首次调用 `cpu_rxq_feed_and_recycle_rings_init`，创建 ring17/18/16 及 feed/recycle kthread；`_rdpa_feed_thread_handler` 运行时调 `rdp_cpu_fill_feed_ring`。
- probe：只建 feed16 + ring0；`recycle_rings` 默认 0；未调用 `rdp_cpu_fill_feed_ring`；无 ring17/18 + feed/recycle 线程（可选 `recycle_rings=1` 时才有简化 work）。
- 验证：`recycle_rings=1` 并在 CPU_RX 消费后观察 feed16 widx 是否由 host 重填；同时读取 ring17/18 descriptor 与 IRQ；对比 stock p96/p110 ring0/17/18 计数。

### P0-2：验证 SBPM/PSRAM 外部状态（不是补写 host init）

- stock host 也不写 `SP_RNR/UG_MAP`（`drv_sbpm_default_val_init` 未调用），因此若 probe t13 停住与 PSRAM free list 有关，优先比较 stock/probe 的 live SBPM 寄存器与 PSRAM 内容，而不是改 probe host 代码。
- 验证：读 SBPM 基址 `0x82d2c000`（probe 映射 `0xffff800084d2c000`）偏移 `0x0`(INIT_FREE_LIST)、`0x104`(UG0_EXCL_LOW_TRSH)、`0x54`(UG1_TRSH)、`0x184/0x188/0x18c/0x190`(SP_RNR/UG_MAP)；读 PSRAM `0x82600000` 起始 16 words（`MEMORY_DATA`）与 `0x8268000c` clock gate。stock 侧用 bdmf CLI/诊断或同地址 devmem 抓同一组值。若 SBPM `RDY=0` 或 UG_MAP 不同，再查 CFE/启动状态；若相同，则排除 PSRAM free-list 状态差异。

### P1-1：DQM/QM 运行时状态验证

- 静态 q268/DQM CFG/QM en_ctl/group8 已证明 stock=probe（p96/p110）；host 不写 DQM token 计数。仍需验证 `QM_ENABLE_CTRL` 的 `dqm_pop_enable`/`dqm_push_fixed_arb_enable`/`fpm_prefetch_enable`/`reorder_credit_enable`/`rmt_fixed_arb_enable` 在 probe 是否与 stock 一致（p110 仅打印 q268 raw context/DQM CFG，未打印 enable_ctrl 全字段）。
- 验证：在 probe diag 增加 QM_ENABLE_CTRL 与 DQM `tokens/pushed/popped/valid_cnt`、VIQ28 credit 的同一时刻快照，与 stock `stock-copycredit-traffic.txt` 对比；不要通过写 token setter 模拟。

### P1-2：stock host RXQ/ring3/4 与 reason→TC/RXQ 映射

- stock `bcm_enet_probe.ko` 创建普通 CPU 队列 ring3/4（HI=4/LOW=3，256 entries，base 0x04726000/0x04724000，irq3/4），并把 reason 映射到 TC/RXQ；probe 只有 ring0/feed16。
- p86 镜像 diff 中 `0x1560`（CPU_RECYCLE_RING_INDEX_DDR_ADDR_TABLE）、`0x1570`（coalescing timer 500）、`0x1578`（interrupt counter max 256）差异可由 stock 的 ring17/18 + enet coalescing 解释，不是 q268/PSRAM 静态初始化。
- 验证：probe 启用 ring17/18 后复读 0x1560/0x1570/0x1578；在 stock/probe 同流量下比较 ring3/4 descriptor 与 reason→TC/RXQ 表（如 probe 后续实现）。

### P2：系统属性/clock gate（已基本验证，无 PSRAM 缺失）

- PSRAM clock gate 已回读 `0xc801`，与 stock 同一 helper（`system_attr_clock_gate_write`）；`system_post_init_ex` 的 auto_gate=0、reason→TC 64 项、full_flow_cache、`system_attr_cfg_write_ex` 等属于非 PSRAM 初始化，前序 `stock-host-extra.md` 已列出。

### P3：明确不需要做的项

- 不要添加 PSRAM pool/free-list 软件分配器或写 `PSRAM MEMORY_DATA`/`0x400`/`0x13d0`/`0x13f0` 初值；stock 不这样做，且 `drv_rnr_mem_init` 会清零 RNR_MEM。
- 不要写 DQM token 初值；stock 不调用 token setter。
- 不需要改 runner firmware：stock/probe 内嵌 runner_fw_0..4 与 `runner_fw_*.c` 逐字节一致（前序报告 §6）。

## 6. 每项验证方法（汇总）

| 假设 | 验证动作 | 期望/判据 |
|---|---|---|
| SBPM free-list 未构建/未 ready | probe 读 SBPM `0x82d2c000+0x0` 的 `RDY(bit31)`、`BSY(bit30)`、`INIT_BASE_ADDR/INIT_OFFSET`；stock 同地址抓值 | 两边 `RDY=1` 且 base/offset 相同；若 probe RDY=0，检查 `rdp_block_enable` 轮询返回值/地址映射 |
| SBPM UG 映射/SP_RNR 不同 | 读 `+0x184/0x188/0x18c/0x190` 与 `+0x104/+0x54`，stock/probe 对比 | 相同则排除；不同则说明 boot/CFE 外部状态差异（非 host init 缺失，因 stock host 也不写） |
| PSRAM free list 内容/clock 异常 | 读 `0x8268000c` 与 `0x82600000..0x8260003c`；stock/probe 对比 | clock gate 两边 `0xc801`；PSRAM 首部内容结构相同/可分配 |
| RNR DMA/PSRAM 配置错误 | 读 RNR1 `0x82281000+0x40`(DDR_CFG)、`+0x44`(PSRAM_CFG)、`+0x0/+0x4`(GCTL/WAKE) | 期望 DDR base=0x380/buf=4；PSRAM base=0x826/buf=0/static=0；与 stock 一致 |
| 0x400/0x13d0/0x13f0/0x1480/0x16c0 需 host 写初值 | 直接读 stock/probe 同偏移（p86 diff 已给空闲对比） | stock 空闲 `0x13d0=0`、`0x16c0=0`、`0x1480[0..1]=0`；两边一致 → 不需补写 |
| feed ring prefill/重填 | p110/p111 读 feed16 widx/ridx；运行后观察 widx 是否回到 16383/是否消费后重填 | 初始 widx=16383 已满足；重填需 `rdp_cpu_fill_feed_ring`/stock feed 线程 |
| DQM token/pop 差异 | 读 QM_ENABLE_CTRL、DQM tokens/pushed/popped/valid、q268 raw context、group8、VIQ28 credit；stock/probe 同流量对比 | 静态配置应相同；token/pushed/popped 随流量动态变化；无 host setter |
| stock 是否有其他 PSRAM 初始化 | 二进制静态检查：`llvm-nm` 符号、`llvm-objdump -r` 调用点、`strings`；源码 grep | 仅 `rdpa_core_probe.ko` 有 SBPM/PSRAM；无 init 路径写 pool；CLI setter 不参与 init |

## 7. 局限与未验证点

- 未找到 stock 运行时的 SBPM 寄存器 dump（`SP_RNR/UG_MAP/INIT_FREE_LIST`），因此无法直接给出 stock 这些寄存器的 live 值；只能从源码/二进制证明 stock host 不调用 `drv_sbpm_default_val_init`，且 `sbpm_init` 只写 `INIT_FREE_LIST` + 阈值。
- 未反汇编 CFE 4.1.51 镜像本身；从同源 `data_path_init.c` 看 CFE 构建同样不调用 `drv_sbpm_default_val_init`（`RDP_SIM` only），但 CFE 是否通过其他私有路径/启动 ROM 设置 `SP_RNR/UG_MAP` 未实测；p86 diff 中 `0x13d0` 两边为 0 是现有最直接的 stock/probe 对比证据。
- 本报告不能单独解释 t13/t14 为何只消费 5 PD；只能排除“缺少 host PSRAM pool/0x13d0/0x13f0/DQM token 静态初始化”。剩余排查应转向 host ring/buffer 生命周期与 live SBPM/PSRAM/DQM 状态对比。
