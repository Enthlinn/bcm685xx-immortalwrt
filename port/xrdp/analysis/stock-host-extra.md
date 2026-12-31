# stock-host-extra: stock 6.18 全量 rdpa 栈对 CPU_RX_COPY / q268 / t13 / t14 的 host 初始化反查

任务：task-33。只读反查 stock 6.18.69 全量模块，对比 probe 的 `run_m3_rx`/`init_tables`/`tx_setup`，找出 probe 可能缺失的 CPU_RX_COPY(267/268)、QM group8、RNR core1 t13/t14、PSRAM/DDR copy、DQM tokens/pop、dispatcher VIQ28/credit、image_1 0xC00-0xDFF、wakeup_request 相关 host 初始化或触发动作。

## 0. 结论（先看这里）

1. **没有发现 probe 缺失的、q268/CPU_RX_COPY 专用的 stock host 寄存器常量或额外配置动作。** 所有 CPU_RX_COPY 的 host 配置都在 `rdd_init.c` 与 `data_path_init.c` 的固定路径内；probe 调用同一份 `rdd_data_structures_init()` 与 `data_path_init()`，且 p96 实测 q268 QM 上下文/DQM CFG/QM en_ctl/group8 与 stock 完全一致。
2. **q268 路径在 probe 上确实运行了**：p96 读到 q268 valid=679、DQM pushed=684。缺少的不是 t13/t14 的启动或 QM group8 的配置，而是**主机侧接收缓冲生命周期**：probe 默认 `recycle_rings=0`，没有 stock 的 ring17/18 + feed/recycle kthread，也没有调用 `rdp_cpu_fill_feed_ring()`；因此 DQM 只推/少量 pop（popped=7），host 缓冲没有归还，q268 状态/credit 与 stock 不同（VIQ28 credit probe 固定 20，stock 动态 6..650）。
3. **stock 在 q268 之外多出的 host 初始化**主要是：`cpu_post_init`/`cpu_post_init_ex`（CPU 对象、rxq 映射、TC→RXQ、pbuf headroom）、`cpu_attr_int_connect_write` → `cpu_rxq_feed_and_recycle_rings_init`（创建 ring17/18/16 和 kthreads）、bcm_enet 的 ring3/4 和 reason→TC/RXQ 映射、`system_post_init_ex` 的 reason→TC 64 项与 clock gate、系统属性/TPID/rate-limit-overhead。它们不是 q268 专用常量，但属于 probe 未走的 stock 全量初始化路径，优先级见 §5。
4. **image_1 0xC00-0xDFF 不是 host 初始化表，而是 core1 runner profiling trace buffer**（128×8B，0xC00..0xFFF）；stock/probe 都通过 `rdp_drv_rnr` 配置同一 trace base。`image_1_cpu_rx_copy_wakeup_request=0xD94` / `update_fifo_wakeup_request=0xD5C` 是 runner 上下文标签，不是 host 写入的数据字段。
5. **runner firmware 无差异**：stock 与当前 probe 内嵌的 runner_fw_0..4 与 `port/xrdp/gen-src/rdp_subsystem/runner_fw_*.c` 逐字节一致，版本都是 2.4.0.168516。
6. **bcm_enet / rdpa_gpl 无 CPU_RX_COPY 初始化**：`readelf -sW` 与 `strings` 在 `bcm_enet_probe.ko`、`rdpa_gpl_probe.ko` 中均无 `CPU_RX_COPY`/`cpu_rx_copy` 符号或字符串；只有 `rdpa_core_probe.ko` 有 CPU_RX_COPY 四个表地址数组和字符串。bcm_enet 只创建普通 host CPU 队列（HI=ring4 / LOW=ring3）。

## 1. 分析对象与 sha256

Stock 模块目录：
`immortalwrt/build_dir/target-aarch64_cortex-a53_musl/linux-bcm6858_generic/bcm6858-drivers/ipkg-aarch64_cortex-a53/kmod-bcm6858-drivers/lib/modules/6.18.69/`
（同一组文件也出现在 `root-bcm6858/root.orig/rootfs-cache`；大小与板端 p92 日志一致）

| 文件 | 大小 | sha256 |
|---|---:|---|
| stock `rdpa_core_probe.ko` | 4,466,984 | `375bbed7267e0a8bb788b1ede7e721cb8545f013c84bee864ecb89765bd2722d` |
| stock `rdpa_gpl_probe.ko` | 88,936 | `0c6268f7f31212ac1277a1deb4700ea726f8f1adf359d93de6489cf610192bcf` |
| stock `bcm_enet_probe.ko` | 147,496 | `4de6c120878e465f3f01f18b7b8455f495fcc345a51e4e812007c770c74e30f2` |
| 当前 `port/xrdp/xrdp_m3_probe.ko` | 6,093,648 | `a06a9160a2ee525c9d2a5ffb774976d3a3379678a9065c043bb56f74bd11067f` |

参考源码：`port/rdpa-core/`（与 stock build_dir rdpa-core 逐文件一致）、`port/enet/runner.c`、`port/xrdp/xrdp_m3_probe_main.c`。
参考日志：`port/owrt-test/logs/p96-stockprobe-all.txt`、`p96-summary.txt`、`stock-copycredit-traffic.txt`、`img1-diff-stock-vs-p86.txt`（以及既有报告 `host-init-diff.md`、`rxcopy-analysis.md`、`t13-analysis.md`、`cfe-ref.md`）。

## 2. stock 关键函数/偏移与 probe 是否存在

`readelf -sW` 实测（FUNC，节偏移，单位字节）：

| stock 函数 | stock 偏移/大小 | probe 同名符号 |
|---|---|---|
| `system_post_init` | 0x3a548 / 2432 | **无** |
| `system_post_init_ex` | 0x39dc0 / 240 | **无** |
| `system_data_path_init` | 0x3b6c8 / 376 | **无** |
| `cpu_post_init` | 0x19c0 / 652 | **无** |
| `cpu_post_init_ex` | 0x67d0 / 396 | **无** |
| `cpu_attr_int_connect_write` | 0x4fa0 / 84 | **无** |
| `system_attr_clock_gate_write` | 0x39aa0 / 128 | **无** |
| `system_attr_cfg_write_ex` | 0x39b28 / 252 | **无** |
| `rdd_init` | 0x4d6c0 / 8 | 0x80c0 |
| `rdd_data_structures_init` | 0x4d6cc / 5856 | 0x80cc |
| `rdd_ring_init` | 0x47eb0 / 1856 | 0x6290 |
| `rdd_cpu_rx_interrupt_coalescing_config` | 0x48a88 / 356 | 0x6c60 |
| `rdd_scheduling_flush_timer_set` | 0x59600 / 320 | 0xbd20 |
| `rdd_ds_budget_allocation_timer_set` | 0x59848 / 204 | 0xbf20 |
| `rdd_ic_debug_mode_enable` | 0x5e400 / 156 | 0xe9e0 |
| `rdd_full_flow_cache_cfg` | 0x45288 / 168 | 0x4ae0 |
| `rdd_rate_limit_overhead_cfg` | 0x46840 / 156 | 0x5880 |
| `data_path_init` | 0x62b48 / 300 | 0x12620 / 308 |

说明：stock 中 `system_*`/`cpu_*` 是 RDPA BDMF 对象层的完整初始化，probe 不创建 RDPA system/cpu BDMF 对象，只直接调用 RDD 底层；因此这些符号在 probe 中不存在是预期现象。**关键不是它们缺席，而是它们里面是否含 q268 专用写入**；经逐函数检查，答案是没有（见 §3、§4）。

## 3. stock 全量初始化调用链与逐函数审查

### 3.1 `system_post_init` → `system_post_init_ex` / `system_data_path_init`

- `port/rdpa-core/rdpa/rdpa_system.c`：`system_post_init()` 调 `system_data_path_init()`，再调 `rdd_ic_debug_mode_enable(system->cfg.ic_dbg_stats)`（rdpa_system.c:306），再创建 CPU 对象（其 `cpu_post_init` 触发 host queue 初始化），随后 `system_post_init_ex()`，再写 TPID、`system_attr_cfg_write_ex()`、`rdd_rate_limit_overhead_cfg()`（rdpa_system.c:325 附近）。
- `system_data_path_init()`（rdpa_system.c）调用 `data_path_init()`；之后执行与 probe stage3 相同的 token 设置：`token_val_set(0, DECODE_CFG_PID_MEMC, 8)` 与 `ubus_master_set_token_credits(MST_PORT_NODE_RQ0, DECODE_CFG_PID_MEMC, 8)`。probe stage3 已做，**不是缺失项**。
- `system_post_init_ex()`（rdpa_system_ex.c:270）：
  - 若 `ip_class_method == rdpa_method_fc`，调用 `rdd_full_flow_cache_cfg(1)`；probe 只有可选 `ffc=1` 分支（`xrdp_m3_apply_ffc`，main.c:4555、212），默认不写。
  - 循环 64 个 reason，调用 `rdd_ag_cpu_rx_cpu_reason_to_tc_set(i, cpu_reason_to_tc[i])`；probe 不调用 `system_post_init_ex`，故这一步缺席。该表也可能影响 q268 入队后选择的 TC/RXQ。
  - 在非 BCM63158 上设 `auto_gate=0` 并调用 `system_attr_clock_gate_write()`，内部 7 个 clock-gate helper（BBH TX/RX、BACIF、runner、QM、dispatcher、PSRAM；等待参数 0xC8=200）。probe 只有可选 clock-gate 参数，默认不调用。
  - 无 q268/CPU_RX_COPY 专用写入。
- `system_attr_cfg_write_ex()`（rdpa_system_ex.c:135）只写 `RDD_FORCE_DSCP_ADDRESS_ARR[0]` 和 `RDD_CPU_REDIRECT_MODE_ADDRESS_ARR` 的 mode 字节；无 q268、无 dispatcher credit。
- `rdd_ic_debug_mode_enable(enable)`（rdd_tcam_ic.c:1254）为 `GROUP_MWRITE_8(RDD_IC_DEBUG_COUNTER_MODE_ADDRESS_ARR, 0, enable)`；`system->cfg.ic_dbg_stats` 默认 **0**（rdpa_system.c:120），所以 stock 写 0；probe 仅在可选 diag 分支调用 `rdd_ic_debug_mode_enable(1)`（main.c:4665）。这是诊断计数模式差异，不是 q268 初始化。

### 3.2 `cpu_post_init` / `cpu_post_init_ex`（probe 未走）

- `cpu_post_init()`（rdpa_cpu.c:227）：分配 CPU 对象索引，`cpu_rxq_cfg_max_num_set()`（rdpa_cpu_ex.c:2191）确定队列数；初始化 `bdmf_pbuf` headroom（`bdmf_pbuf_init`、`bdmf_sysb_headroom_size_set`，非 `RUNNER_CPU_DQM_RX` 时）；设置默认 ISR priv；最后 `cpu_post_init_ex()`。
- `cpu_post_init_ex()`（rdpa_cpu_ex.c:1813）：调 `rdd_rxq_map_alloc()`（rdpa_cpu_ex.c:202）从 `rdd_rxq_map[]` 池给本 CPU 对象分配 RDD data ring ID（`FEED_RING_ID`/`FEED_RCYCLE_RING_ID`/`TX_RCYCLE_RING_ID` 已在 `rdd_rxq_map_reset()` 固定为 `rdpa_cpu_host`，rdpa_cpu_ex.c:245-262）；再对每个 TC 调 `_cpu_tc_to_rxq_set()`，最终 `rdd_cpu_tc_to_rxq_set()` 写 `RDD_TC_TO_CPU_RXQ` 表。
- 这解释了 stock/probe 的 `RDD_TC_TO_CPU_RXQ` 差异（旧 `host-init-diff.md`：stock ring3/4，probe 全 RXQ0）。它属于 host 队列分配/映射，不是 q268 初始化。
- `cpu_attr_int_connect_write()`（rdpa_cpu_ex.c:614，stock 0x4fa0）：第一次被调用时执行 `cpu_rxq_feed_and_recycle_rings_init()`，创建 ring16 feed、ring17 FEED_RCYCLE、ring18 TX_RCYCLE，并启动 stock 的 feed/recycle kthread。后续按队列连接 IRQ。

### 3.3 `rdd_init` / `rdd_data_structures_init`（stock/probe 都走）

`rdd_init.c:970-1072` 顺序（两边同一份源码）：
- local registers/context、cpu_if、fpm mapping、bridge/FPM 配置、BBH queue init；
- `rdd_set_queue_enable(QM_QUEUE_CPU_RX,1)`、`(QM_QUEUE_CPU_RX_COPY_NORMAL,1)`、`(QM_QUEUE_CPU_RX_COPY_EXCLUSIVE,1)`（rdd_init.c:1016-1018）。注意 `rdd_set_queue_enable()`（rdd_scheduling.c:215）只是置位 **`cpu_tx_runner_image` 的 `RDD_QUEUE_THRESHOLD_VECTOR`**，不是写 QM queue enable；真正的 QM 使能由 `data_path_init.c` 完成。probe `xrdp_m3_enable_cpu_queues()`（main.c:277-284）又在 stage3（main.c:4661/4897）重复使能 256/267/268，无害重复。
- `rdd_scheduling_flush_timer_set()`（rdd_scheduling.c:152-158）：写 US TM flush timer 并 `ag_drv_rnr_regs_cfg_cpu_wakeup_set(us_tm_runner_image, US_TM_FLUSH_THREAD_NUMBER)`，对 DS TM 图像写 `DS_TM_FLUSH_THREAD_NUMBER`。
- `rdd_ds_budget_allocation_timer_set()`（rdd_scheduling.c:187-211）：对 DS TM 写 rate-limiter timer，并 `ag_drv_rnr_regs_cfg_cpu_wakeup_set(core_index, IMAGE_0_DS_TM_BUDGET_ALLOCATION_THREAD_NUMBER)`。
- `rdd_rx_default_flow_init()`、`rdd_ingress_qos_drop_miss_ratio_set(2)`、L2 header copy init；
- `rdd_proj_init(init_params)`、`rdd_actions_proj_init()`、`rdd_tm_actions_proj_init()`、`rdd_tcam_cmd_init()`；
- `rdd_cpu_proj_init()`（rdd_init.c:930-944）：`rdd_cpu_tc_to_rqx_init(def_idx)`、`rdd_cpu_vport_cpu_obj_init(def_idx)`、`rdd_cpu_rx_meters_init()`，并 `ag_drv_rnr_regs_cfg_cpu_wakeup_set(get_runner_idx(cpu_rx_runner_image), CPU_RX_METER_BUDGET_ALLOCATOR_THREAD_NUMBER)`（即 image1 thread4，不是 t13/t14）。probe 同一函数存在并执行。

### 3.4 `data_path_init.c` 中 CPU_RX_COPY 全部引用

全源码 grep（排除自动生成的 descriptor/dump 文件）CPU_RX_COPY 只出现在：
- `rdd_init.c:490`：WAN_DIRECT 流程里编码 q267 queue id；
- `rdd_init.c:569-579`：编码 image1 dispatcher credit / PSRAM / update fifo / scratch 地址；
- `rdd_init.c:742-752`：编码 CPU_RX_COPY 相关 qid/地址；
- `rdd_init.c:1016-1017`：`rdd_set_queue_enable` 使能 q267/q268（阈值向量，非 QM enable）；
- `data_path_init.c:1515-1518`（G9991）/`1545-1548`（非 G9991）：配置 dispatcher **VIQ28**：`RDD_CPU_RX_COPY_DISPATCHER_CREDIT_TABLE` 基址 `0x13f0>>3`、`(0x13f0>>3)|(thread13<<12)`、reorder/delayed、guaranteed 16；
- `data_path_init.c:2089-2096`：q267/q268 队列配置与 enable；
- `data_path_init.c:2240-2264`：QM **group8** 配置（G9991 与非 G9991 两分支）。

非 G9991 的 q267/q268 配置（stock 与 probe 同源、同一 `data_path_init`）：
- q268 NORMAL：`copy_dec_profile=QM_COPY_DEC_PROFILE_HIGH`、`wred=QM_WRED_PROFILE_CPU_RX`、`ddr_copy_disable=QM_COPY_DEC_PROFILE_HIGH`、`copy_to_ddr=0`；
- q267 EXCLUSIVE：`ddr_copy_disable=0`（CFE 时代同样如此；CFE `q268 ddr_copy_disable=1` 是有意设计）；
- `dqm_init()`（data_path_init.c:1896-1907）只写 DQM `fpm_addr`/`buf_base`/`buf_size`；
- QM group8 非 G9991：`start=267, end=268, pd_fifo_base=0x1480>>3, rnr_task=14, upd_fifo_base=0x16c0>>3, pd_fifo_size=2, upd_fifo_size=8, rnr_bb_id=get_runner_idx(cpu_rx_runner_image), enable=1`。

**结论：没有任何 host 代码写 `0x13d0`、`0x13f0`、`0x1480`、`0x16c0`、`0x1678` 的内容域**（只写描述符/基址配置）；这些区域由 runner/hardware 在运行时填充。`0x13d0` PSRAM_GET_NEXT、`0x13f0` credit table、`0x1480` PD FIFO、`0x16c0` update FIFO、`0x1678` local scratch 的 host 初始化不存在，不是 probe 漏掉。

### 3.5 RNR core1 t13/t14 与 wakeup_request

`rdd_data_structures_auto.h:7814-7815`：
- `IMAGE_1_CPU_IF_1_CPU_RX_COPY_THREAD_NUMBER = 13`
- `IMAGE_1_CPU_IF_1_CPU_RX_COPY_UPDATE_FIFO_THREAD_NUMBER = 14`

host 不单独“启动 t13/t14”：t13 由 dispatcher VIQ28 配置（`data_path_init.c:1545-1548`，`thread13<<12`）使用，t14 由 QM group8 的 `rnr_task=14` 触发（`data_path_init.c:2240-2264`）；两者都在 `data_path_init()` 内，probe 已调用。全部 `ag_drv_rnr_regs_cfg_cpu_wakeup_set` host 调用点（grep）只有：
- `rdd_init.c:940`（core1 thread4 CPU_RX_METER_BUDGET_ALLOCATOR），
- `rdd_scheduling.c:152/156/177-178/205`（US/DS TM flush、budget allocation、US budget），
- `rdd_cpu_rx.c:135`（TX_RCYCLE ring 首次初始化 wake `cpu_tx_runner_image` 的 RECYCLE_INTERRUPT_COALESCING_THREAD），
- `rdd_cpu_rx.c:243`（首次 coalescing 配置 wake `cpu_rx_runner_image` 的 INTERRUPT_COALESCING_THREAD），
- `rdd_dhd_helper.c:106`、`rdd_dhd_helper.h:62/64`、`rdd_ghost_reporting.c:49`、`rdd_spdsvc.c:256`（DHD/ghost/spdsvc 非 CPU_RX_COPY 主路径）。
没有按 t13/t14 名字发 wakeup 的额外 host 写。

**image_1 0xC00-0xDFF**：`rdd_data_structures_auto.c:217-235` `RDD_RUNNER_PROFILING_TRACE_BUFFER_ADDRESS_ARR[1]=0xc00`，`rdd_data_structures_auto.h:1238-1247` 大小 128 项 × 8B `RDD_TRACE_EVENT_DTS`，即 0xC00..0xFFF；`rdp_drv_rnr.c:100-103` 设置 `trace_base_addr = 0xc00>>3`, `trace_buff_len=128` 并调 `ag_drv_rnr_regs_cfg_profiling_cfg_0_set`。probe 的 `xrdp_m3_rnr_trace_dump()`（main.c:4017-4078）读的就是这块。`rdd_runner_1_labels.h:32-35` 的 `image_1_cpu_rx_copy_wakeup_request=0xD94`、`image_1_cpu_rx_copy_update_fifo_wakeup_request=0xD5C` 是 runner 代码/上下文标签（如 `R16=0xD94<<16`），不是 host 应写的数据内存；`cfe-ref.md:131` 也明确说明直接读 `0x82220D94/0xD5C` 无意义。

### 3.6 stock-only host 队列/ring 路径

- `rdd_ring_init()`（rdd_cpu_rx.c）：DATA 写 ring descriptor；RECYCLE 写 `CPU_RECYCLE_RING_DESCRIPTOR_TABLE`、选 FEED_RCYCLE→cpu_rx / TX_RCYCLE→cpu_tx 的 `CPU_RECYCLE_RING_INDEX_DDR_ADDR_TABLE`、写中断计数阈值 256 和 coalescing timer 500、仅 TX_RCYCLE wake；FEED 写 feed descriptor 和阈值 0x2000。`rdd_cpu_rx_interrupt_coalescing_config()` 写 timer/max count，首次调用 wake CPU_RX thread。
- 与 probe 的差别（来自 `img1-diff-stock-vs-p86.txt` 及源码）全部可由 stock 多出的 ring3/4、ring17/18、enet coalescing 解释：
  - 0x1560 `CPU_RECYCLE_RING_INDEX_DDR_ADDR_TABLE`：stock `00000a0c`，probe 0；
  - 0x1570 `CPU_INTERRUPT_COALESCING` timer：stock `f4010000`（500），probe 0；
  - 0x1578 `CPU_RING_INTERRUPT_COUNTER` max size：stock `08000000`，probe 0；
  - 0x1470/0x1478 recycle descriptors：stock 非零，probe 0；
  - 0x15e4/e8/ec feed descriptor、0x15f0/0x1678 动态区：stock 动态，probe 冻结；
  - 0x13ec `CPU_RX_INTERRUPT_SCRATCH`：stock 0 / probe `01000000`；0x13e4 DHD_MCAST 字：stock `10000000` / probe 0（DHD 运行时）；0x13f4/f8 credit 为动态 credit。
  **没有映射到 q268 专属常量差异。**

## 4. 实测对比（p96 与 stock 日志）

来自 `p96-stockprobe-all.txt`/`p96-summary.txt`、`stock-copycredit-traffic.txt`：

| 项目 | stock | probe p96 | 判读 |
|---|---|---|---|
| q268 QM 上下文 | `00000f1d` | `00000f1d` | 相同 |
| q268 DQM CFG | `00400003 00606480 80000000` | 同 | 相同 |
| QM en_ctl | `0x307` | `0x307` | 相同 |
| QM group8 表 | `00010e01/010c010b/00001480/000016c0` | 同 | 相同 |
| DQM 全局 tokens | `0x128` (296) | `0x127` (295) | 差 1，运行时状态非 host 配置 |
| q268 valid | 0（drop=0） | 679 | probe q268 已处理包 |
| DQM pushed/popped | 相等 | 684 / 7 | probe 缺的是 host 消费/归还，不是初始化 |
| VIQ28 credit | 动态 6..650 | 固定 20 | probe 队列未被持续消费回收 |

即：**q268 静态配置全同，且 probe 有 679 个有效 q268 包**；差异集中在主机队列/缓冲回收与 credit 演进。

## 5. probe 缺失项（按对 CPU_RX_COPY 复现的重要性排序）与验证方法

### P0：主机 CPU 缓冲生命周期（ring17/18 + feed/recycle）——最高优先
- 证据：stock `cpu_attr_int_connect_write`（0x4fa0）首次调用 → `cpu_rxq_feed_and_recycle_rings_init()` 创建 ring17/18/16 和 kthread；probe `create_rings` 中 `recycle_rings && stage==3` 才创建 ring17/18（main.c:2276 附近），默认 `recycle_rings=0`；`xrdp_m3_rec_workfn` 只处理回收，probe 全工程**没有调用 `rdp_cpu_fill_feed_ring`**。p96 的 DQM pushed 684 / popped 7、q268 状态及 VIQ28 credit 固定 20 与此一致。
- 验证：stage3 打开 `recycle_rings=1`（确认 ring17/18 描述符、0x1560/0x1570/0x1578 与 stock 一致），并补一个 host feed 填充/回收循环（或直接调用 `rdp_cpu_fill_feed_ring` + 消费 ring0/17/18）。读 q268 `valid/pushed/popped`、DQM tokens、VIQ28 credit、ring17/18 头尾指针，确认 popped 增长且 tokens/credit 回落接近 stock。不要先把问题归因于 q268 寄存器。

### P1：host RXQ 分配与 ring3/4 / TC→RXQ 映射
- 证据：stock `cpu_post_init` → `rdd_rxq_map_alloc` / `cpu_post_init_ex` → `_cpu_tc_to_rxq_set` 写 `RDD_TC_TO_CPU_RXQ`；bcm_enet `enetxapi_queues_init`（0x4e80）用 `_create_rdpa_queues` 创建 HI=ring4、LOW=ring3，并做 reason→TC→RXQ 映射（二进制字符串：`failed to set Map TC to RXQ`、`configured RDPA CPU queues`；本地 helper `runner_ring_create_delete` 0x5c4c）。probe 只建 ring0（data）+ ring16，且旧 diff 显示 probe `TC_TO_RXQ` 全 0。
- 验证：从 stock live 读 `RDD_TC_TO_CPU_RXQ` 与 ring3/4 配置（base 0x04726000/0x04724000，256 项，irq3/4），在 probe stage3 复刻 ring3/4 并把 q268 相关 TC/原因映射到 stock 相同 RXQ；再用 egress/ARP 同流量比较 ring 计数。
- 注意：port/enet/runner.c 源码调 `rdpa_cpu_rxq_cfg_get/set`，但 stock 二进制 `readelf -sW bcm_enet_probe.ko` 未导入这两个符号（仅有 `rdpa_cpu_get/int_connect/int_enable` 等和本地 `runner_ring_create_delete`），说明 stock bcm_enet 与 port 源码版本/封装路径可能有差异；结论以 stock 二进制符号和字符串 + 实测寄存器为准。

### P1：`system_post_init_ex` 的 reason→TC 64 项映射与 full-flow-cache
- 证据：stock `system_post_init_ex`（0x39dc0）循环 64 reason 调 `rdd_ag_cpu_rx_cpu_reason_to_tc_set`；`ip_class_method==rdpa_method_fc` 时 `rdd_full_flow_cache_cfg(1)`。probe 无该函数符号；`ffc` 仅可选、默认 0；probe 未写 `RDD_CPU_REASON_TO_TC`。
- 验证：读 stock vs probe `RDD_CPU_REASON_TO_TC_ADDRESS_ARR` 的 64 字节 dump；依次测试 `ffc=1` 与补写 reason→TC 表（至少 WAN_DIRECT/CPU_RX_COPY 使用的 reason 对应项），观察 q268 入队和 RXQ 是否维持。

### P1/P2：默认流与 TCAM / ingress_class 行为（结合既有 t13-analysis §8）
- 证据：t13-analysis §8 指出 stock 的 320 个默认 flow context 都是 drop 但 stock ARP 正常，提示 ARP trap 可能走 L2 vport/bridge SA/DA miss ACTION_TRAP 或 ingress_class TCAM，而非默认 flow host action；probe 有 `def_flow=1`（5 条 LAN 流，action host，main.c:162-168/2072），但没有 ingress_class TCAM 规则。probe 无 `system_post_init_ex`/reason→TC 也与此相关。
- 验证：先按既有建议做 `def_flow=0` 控制实验；再对比 stock `RDD_CPU_REASON_TO_TC`、IC TCAM 配置和 L2 miss action。此项未必是 q268 自身初始化，但会决定 q268 是否收到/如何路由 ARP 等控制包。

### P2：系统时钟门控/属性
- 证据：stock `system_post_init_ex` 调 `system_attr_clock_gate_write`（7 个门控 + 等待 0xC8）；`system_attr_cfg_write_ex` 写 FORCE_DSCP/REDIRECT_MODE；`rdd_rate_limit_overhead_cfg` 写 overhead 表；还有 TPID/def-vlan 配置。probe 仅有可选参数。
- 验证：读 stock/probe 各 clock gate 寄存器与 `RDD_FORCE_DSCP`/`RDD_CPU_REDIRECT_MODE`/`RDD_RATE_LIMIT_OVERHEAD`、TPID 表；若 q268 在 p96 能 valid=679 则这些不是首要阻塞，但若补主机队列后 credit/clock 停滞，逐项复刻并观察 BBH/QM/dispatcher/PSRAM 时钟状态。

### P2/P3：其他 stock-only 细节（低优先，不针对 q268 初始化）
- `rdd_ic_debug_mode_enable`: stock 默认写 0；probe 可选 diag 写 1。只影响 ingress-class 调试计数，验证时保持 stock 0。
- stock `cpu_post_init` 的 `bdmf_pbuf_init` / headroom 设置：probe 手工建 ring，需确认 headroom/缓冲大小一致，否则即使 DQM pop 也可能出现帧长度/头部异常。验证：对比 stock/probe `bdmf_sysb_headroom_size`、ring0 缓冲大小与 `rdd_packet_headroom_offset`。
- token credits：`system_data_path_init` 的 `token_val_set`/`ubus_master_set_token_credits` 已在 probe stage3 执行，**无缺失**。
- 无 CFE 4.1.51 专用 CPU_RX_COPY host 初始化缺口：CFE 侧同样无 CPU_RX_COPY C 任务，旧 CFE q268 `ddr_copy_disable=1`、wakeup 标签偏移 0x1B0/0x178 与 probe 0xD94/0xD5C 不同是不同版本标签/静态路径差异，不是 probe 漏写 host 字段；runner fw 版本差异（2.4.0.00000 vs 2.4.0.168516）也由本报告 §6 确认当前 stock/probe 已一致。

## 6. runner firmware 逐字节比对

解析 `port/xrdp/gen-src/rdp_subsystem/runner_fw_0..4.c` 的 8192 个 LE word 数组，在 stock 与当前 probe ko 中均找到唯一精确字节匹配：

| fw | stock 文件偏移 | probe 文件偏移 | 源 blob sha256 前缀 |
|---|---:|---:|---|
| fw0 | 1400168 | 400712 | `cc978b2ae71afaa4` |
| fw1 | 1432944 | 433488 | `3425a2eed2706be4` |
| fw2 | 1465720 | 466264 | `1815e3d28517b964` |
| fw3 | 1498496 | 499040 | `e5c6643b0c30ff1c` |
| fw4 | 1531272 | 531816 | `3726fca56b9df2db` |

两者都嵌入版本 `2.4.0.168516`。**排除 runner firmware 差异导致 q268/t13/t14 行为不同。**

## 7. 建议的下一步顺序（最小改动验证）

1. 先做 p96 复现基线核对：确认用的是当前 probe sha `a06a9160...`，再跑 `recycle_rings=1` stage3，确认 ring17/18/0x1560/0x1570/0x1578 与 stock 一致。
2. 补 host feed 填充 + ring17/18 回收消费（P0），观察 q268 valid/pushed/popped 与 DQM tokens、VIQ28 credit。
3. 若仍未达 stock 消费率，再补 ring3/4 与 TC→RXQ/reason→TC 映射（P1），并做 `def_flow=0` 控制实验。
4. 最后再逐项复刻 clock gate、force_dscp/redirect、ffc 等（P2）；不要先盲改 q268 静态寄存器，因为 p96 已证明其与 stock 一致。

## 8. 局限与未验证点

- 本报告为离线源码/二进制/既有日志反查，未在本轮重新上板采集寄存器；p96/stock 数值来自已有日志文件。
- stock bcm_enet 二进制导入符号与 port/enet 源码调用方式存在差异（见 §5 P1），未反汇编 `enetxapi_queues_init` 逐指令确认 reason→TC→RXQ 的寄存器地址；如需精确复刻 enet 映射，建议下一步对 bcm_enet `0x4e80` 做 objdump/REA 反汇编。
- `rdd_data_structures_auto.*` 中大量表地址只代表描述符布局；除源码明确写点外，未将 runner/hardware 运行时填充视为 host 初始化。
