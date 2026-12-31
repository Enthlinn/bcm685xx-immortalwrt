# BGW320 6.18 XRDP M7 host 初始化差异分析（stock 全量 rdpa 栈 vs xrdp_m3_probe）

范围：只看 host 侧（rdpa-core / rdpa_gpl / xrdp probe）初始化与运行时配置，不分析 QM/DQM 内部微架构。
结论优先级：**先说明哪些是已证的 host 配置差异，哪些不是差异**。所有引用为 `文件:行` 或 `日志:行`。

## 0. 结论摘要（先看这里）

1. **CPU_RX_COPY（q268 / thread13 / thread14 / VIQ28）的 host 初始化，probe 与 stock 已证相同，不是漏配。**
   - stock 与 probe 的 `data_path_init` 都会执行 `qm_init`、`dqm_init`、`dispatcher_reorder_init`、`rdd_data_structures_init`、`rdd_proj_init`、`rdd_cpu_proj_init`、`rdd_set_queue_enable(256/268/267,1)`（`xrdp/gen-src/rdp_subsystem/data_path_init.c:1265,1912-2096,1548-1550`；`xrdp/gen-src/rdd/rdd_init.c:1008-1019,1061,1066`）。
   - probe 与 stock 二进制反汇编核对：VIQ28 target=`0xd27e`、guaranteed=16、common_max_limit=0x2b1、bb_id=1、task=14 完全一致；q268 ctx=`0x00000f1d`（wred=13/copy_ddr=0/ddr_copy_dis=1/agg_dis=1）p85 与 stock diag87 完全相同；QM grp8（267..268、pd_fifo 0x1480、upd_fifo 0x16c0、task14、bb1）也相同（`p85-diag.txt:86,95,102`；`board-p65oracle2-diag87.txt:87-89,98`）。
   - **旧结论“q268 cfga probe=0x6480 vs stock=0x6900”是读取地址错位，不是真差异**：DQM 队列块 stride 0x20，q268 `SIZE/CFGA/CFGB` 在 `0x82184180/0x82184184/0x82184188`；stock diag87 则从 `0x4300` 读到 `0x00606900`（那是 q278 的块），而 probe 同时打印了 autogen@0x4180=0x00606480 与 legacy@0x4300=0x00606900（`p85-boot-console.txt:826-828`；`p85-diag.txt:101-103`）。**必须在 stock 上补读 0x82184184 才能定论**。
   - host 源码与 stock ko 反汇编中**没有任何代码写 DQM/VIQ 内部的 `0x13f0` credit 表、`0x13fc` TASK_IDX、`0x1470/0x1670` recycle 表**；`0x13f0` 只作为 thread13 上下文 w11 和 VIQ28 target 出现一次（stock `rdd_init` 0x4e45c，probe rdd_init 同构）。credit 回流是固件/硬件行为，host 初始化仅把 credit 表地址交给 VIQ28/thread13。
2. **确定存在、且可能影响 CPU_RX_COPY/收包路径的 host 侧差异**（按相关性排序）：
   - **(A) RDD 系统级 attr 漏写**：stock `system_post_init_ex` 在默认 `ip_class_method=FC` 下写 `RDD_SYSTEM_CONFIGURATION.FULL_FLOW_CACHE_MODE=1`，随后 `system_attr_cfg_write_ex` 写 `RDD_FORCE_DSCP=0`、`RDD_CPU_REDIRECT_MODE=CPU_REDIRECT_TYPE_NONE`，并写 `rdd_rate_limit_overhead_cfg(0)`（`rdpa-core/rdpa/rdpa_system.c:306,313,317,321,325`；`rdpa-system_ex.c:135-158,270-318`；`bcm_rdpa_mw_sys_init.c:686,727,748-754`）。probe p85 加载参数 **`ffc=0`**，因此 **p85 没开 FFC**；probe 全文件也没有 `cpu_redirect_mode/force_dscp/rate_limit_overhead` 写入（`xrdp_m3_probe_main.c:207-213,3688-3710,3786-3794` 及全文件 grep）。这是 p85 与 stock 之间一个明确、可复现的 host 配置差异。
   - **(B) probe 未走 `rdpa_cpu`/`rxq_cfg` 对象，缺 feed/recycle 子系统**：stock 在 `rdpa_cpu_int_connect_set` 首次触发 `cpu_rxq_feed_and_recycle_rings_init`，创建 q17(FEED_RCYCLE)、q18(TX_RCYCLE)、q16(FEED) 三个 ring、`recycle_sysb`/`feed_sysb` 两个 kthread、并把 **q16 feed ring 的 IRQ 52 接上使能**（`rdpa_core/rdpa/rdpa_cpu_ex.c:405-489,507-611,614-630,309-347`；`board-p57.log:950-963`）。probe 只直接创建 feed16 与 data ring0，**没有 ring17/18、没有 recycle/feed kthread、没有 feed ring16 的 IRQ/handler、没有 RX ring recycle 描述符表提交**（`xrdp_m3_probe_main.c:1798-1927`；ISR 直接 `rdp_recycle_buf_to_feed`，`:1460-1515`）。
     - 这直接解释 `0x1470/0x1670` stock 非零、p86 全 0（`img1-diff-stock-vs-p86.txt:38-39`）：它们是 image1 的 **FEED_RCYCLE ring 描述符表/中断计数表**（`rdd_data_structures_auto.c:1470-1489,1734-1753`）。thread13/14 上下文不引用 `0x1470`，所以**不能仅凭 0x1470=0 断言 thread13/14 卡死**；但若固件在 PSRAM/DDR 拷贝或 feed buffer 回收时依赖 host 的 feed-recycle ring 完成闭环，缺它会形成待验证风险。
   - **(C) ring 编号/拓扑不同**：stock 数据环用 ring3/ring4（reason LOW→TC0→ring3，HIGH→TC1→ring4，size 256，各带中断），probe 用 ring0（size 64），所有 reason→TC0、所有 (port,tc)→RXQ0、vport→obj0（`mac-cleanup-build/enet/runner.c:72-75,142-160,363-395,424-488`；`board-p57.log:1288-1296,1313-1334`；`xrdp_m3_probe_main.c:1518-1542,1886-1927`）。probe 的 ring0 已收到 2 个 trap 包（RX#），说明 CPU RX 中断/数据环本身通；但 q268 是 CPU_RX_COPY，不经普通 TC→ring 的表，是否依赖 ring 编号需固件侧确认。
   - **(D) probe 未调用 `data_path_init_fiber(MAC_TYPE_GPON)`**：stock 在 GPON 初始化时调用，配置 PON BBH、group1(US TM) 及 `rdd_mac_type_cfg`（`rdpa-core/rdpa/rdpa_system_ex.c:320-336`；`rdpa_system_hw_cfg.c:343-354`；`rdp_subsystem/data_path_init.c:2347-2416,1771-1892`）。它不碰 QM grp8/q268/thread13/14；**可作为排除项**，但 stock 确实执行而 probe 不执行，应列为确认项（尤其 `rdd_mac_type_cfg` 和 PON 相关表）。
   - **(E) clock gate 是手写等价实现（仅 `clk_gate_off=1` 时）**：stock 通过 `system_attr_clock_gate_write` 对 bbh_rx/bbh_tx/bac_if/rnr/qm/dis_reor/psram 逐模块写 `auto_gate=0`（`rdpa_system_ex.c:78-102,270-318`）；probe 在 `clk_gate_off=1` 时 `xrdp_m3_apply_clock_gates()` 硬编码 RMW 同值（`xrdp_m3_probe_main.c:3732-3762`）。按源码字段等价，但**必须与 stock 对照读回**（尤其 RNR powersave、PSRAM、DISP/BBH RX/TX），因为只要有一个 mask/基址偏差，PSRAM→DDR copy 引擎时钟被门控就足以让 q268 卡住。p85 用 `clk_gate_off=1`。
3. **不是差异或已被证据排除的项**：pbuf/FPM（`bdmf_pbuf_init` 在 XRDP 为空桩、headroom 一致）、clock gate auto 值（两方均 auto_gate=0）、VIQ28 参数、q268 QM ctx/grp8、RNR context 写入（stock/probe `rdd_init` 同一二进制逻辑）、`target_mem`（host 仅在 TX 置 0，RX PD 由固件/BBH 填）、`0x13e4`（DHD_MCAST credit，probe 因 `CONFIG_DHD_RUNNER` 被滤掉，与 VIQ28 无关）、`0x15f0/0x1678/0x13ec`（固件 scratch/中断状态，无 host 写入者，stock 也会随快照变）。

## 1. stock 全量 vendor 栈：启动到 host RX 可用的 host 初始化路径

1. `rdpa_init_system()`（`port/rdpa_gpl/bcm_rdpa_mw_sys_init.c:655-841`）：
   - 默认 `sys_init_cfg.ip_class_method = rdpa_method_fc`（:686），随后 `ipclass_method_get()` 从 scratchpad 读取并默认 FC（:467-485）；写 system attrs 后 `bdmf_new_and_set` 创建 system 对象（:748-754），触发 `system_pre/post_init`。
   - `system_post_init`（`rdpa-core/rdpa/rdpa_system.c:282-328`）顺序：`system_post_init_enumerate_emacs` → `system_data_path_init`（:297，`rdpa_system_hw_cfg.c:239-341`：取 DT reserve、remap、fpm buf size、`_data_path_init`、rnr token/ubus credits）→ `system_post_init_def_vlan_actions_cfg`（:302）→ `rdd_ic_debug_mode_enable(ic_dbg_stats=1)`（:306）→ `system_post_init_cpu_host_cfg`（:309，创建 cpu host 对象，`rdpa_system.c:264-281`）→ `system_post_init_ex`（:313）→ `system_post_init_tpid_detect_cfg`（:317）→ `system_attr_cfg_write_ex`（:321）→ `rdd_rate_limit_overhead_cfg`（:325）。
   - `system_post_init_ex`（`rdpa_system_ex.c:270-318`）：若 FC，`rdd_full_flow_cache_cfg(1)`（:276-277）；所有 reason→TC=LOW（:279-280）；`auto_gate=0` + `system_attr_clock_gate_write`（:308-315）。
   - 创建 `rdpa_port(index=rdpa_if_cpu)`（`bcm_rdpa_mw_sys_init.c:762-768`）；`rdpa_cpu_get(rdpa_cpu_host)`（:771）；`rdpa_cpu_int_connect_set(cpu,1)`（:775）；`rdpa_port_cpu_obj_set(cpu_port,cpu)`（:783）；创建 filter/tc_to_queue/pbit_to_queue 等。
2. CPU 对象创建/首连：
   - `cpu_post_init`（`rdpa_core/rdpa/rdpa_cpu.c:227-295`）：`cpu_rxq_cfg_max_num_set` 决定 host `num_queues`、`rdd_rxq_map_reset` 把 data ring 全部置 cpu_obj=FF/rxq=FF，FEED/FEED_RCYCLE/TX_RCYCLE 固定 host（`rdpa_cpu_ex.c:245-280`）；`bdmf_pbuf_init`/`bdmf_sysb_headroom_size_set`（在 XRDP 路径为空桩，`kernel-4.1.45/kernel-include/sdk/rdp-include/target/rdpa_gpl/rdpa_cpu.h:539-543`）；`cpu_post_init_ex`→`rdd_rxq_map_alloc`（`rdpa_cpu_ex.c:202-243,1813-1830`）。
   - 首次 `rdpa_cpu_int_connect_set` → `cpu_attr_int_connect_write` → `cpu_rxq_feed_and_recycle_rings_init`（`rdpa_cpu_ex.c:614-630,507-611`）：
     * `recycle_sysb` kthread（绑定 `num_online_cpus()-1`）；建 FEED_RCYCLE ring q17（`RECYCLE_RING_SIZE`，type recycle，isr `_recycle_isr_wrapper`）并直接 `__rdpa_cpu_int_enable(17)`；建 TX_RCYCLE ring q18 并使能；
     * `feed_sysb` kthread（绑定 `num_online_cpus()-2`）；`get_feed_ring_size` 由 `gbpm_get_avail_bufs()` 选 FEED_RING_MIN/MID/MAX（p57 实际 16384），low_watermark=3/4 size，建 FEED ring q16（type feed，isr `_feed_isr_wrapper`，初始 write_idx=size-1，预填 entries-1 个 bdmf sysb）；`#if 0` 跳过初始化时使能 q16 中断；设置 `sysb_recycle_to_feed_cb = rdp_recycle_buf_to_feed`。
     * 每个 ring 经 `cpu_attr_rxq_cfg_write`（`rdpa_cpu.c:665-862`）：`rdp_cpu_ring_create_ring_ex` → `rdd_ring_init` →（ic_enable 时）interrupt coalescing → 若 size!=0，`rdpa_cpu_int_connect_ex`（`rdpa_cpu_ex.c:309-347`）：`bdmf_int_connect(INTERRUPT_ID_XRDP_QUEUE_0+rdd_rxq_idx,...,BDMF_IRQF_DISABLED)` + `bdmf_int_enable` + affinity。
     * 用户态 eth 队列：`enetxapi_queues_init`（`runner.c:424-488`）创建 q4(HI)/q3(LOW) 各 size256（`runner.c:72-73,83,363-395`；p57:1288-1296），`_rdpa_map_reasons_2_queue` 把少数 reason 映射到 TC1→q4，其余 TC0→q3（`runner.c:142-160`）；eth0/eth1 open 后再次 int_enable q3/q4/q17/q18（p57:1313-1334）。
3. 结果：stock host RX 环从 ring0 变为 ring3/ring4；其中 ring3/4 是 data ring，ring16 是 feed ring，ring17/18 是 feed/tx recycle ring；r/X 路径上 host 还负责 feed buffer 预填、recycle ring 回收（`rdp_cpu_ring.c:982-1111,1115-1171`）。

## 2. probe 已做/未做逐项对照

| 项目 | stock | probe | 依据 |
|---|---|---|---|
| `data_path_init` 主体（fpm/qm/dqm/dispatcher/rdd_init） | 做 | 做（stage3） | `xrdp_m3_probe_main.c:3786`；p85 init chain 全 rc=0（p85-boot-console:159-174） |
| QM q256/267/268 ctx、grp8 | 做 | 做（data_path_init 内） | `data_path_init.c:2081-2098,2248-2265`；diag 实测一致 |
| VIQ28/thread13/14/RDD queue enable | 做 | 做（二进制一致） | 反汇编核对；`rdd_init.c:569-580,1008-1019,1061,1066` |
| `ffc`（SYSTEM_CONFIGURATION FULL_FLOW_CACHE_MODE） | FC 默认=1 | p85 **ffc=0 未写**（可用参数开） | `rdpa_system_ex.c:276-277`；`xrdp_m3_probe_main.c:207-213,3688-3710,3792`；p85-load `ffc=0` |
| `system_attr_cfg_write_ex`（FORCE_DSCP=0、CPU_REDIRECT_MODE=NONE） | 写 | **未写**（全文件无调用） | `rdpa_system_ex.c:135-158`；probe grep 无 |
| `rdd_rate_limit_overhead_cfg(0)` | 写 | **未写** | `rdpa_system.c:325`；`data_path_init` 无此调用 |
| `rdd_ic_debug_mode_enable(1)` | 总是（ic_dbg_stats=1） | 仅 `diag=1` 时（p85 是） | `rdpa_system.c:306`；`xrdp_m3_probe_main.c:3795-3802` |
| `system_post_init_def_vlan_actions_cfg` / `tpid_detect_cfg` | 做 | 未做（probe 自建 flow/vport 表） | `rdpa_system.c:302,317` |
| `system_post_init_wan` → `data_path_init_fiber(MAC_TYPE_GPON)` | 做（GPON） | **未做** | `rdpa_system_ex.c:320-336`；probe 全文件无 |
| clock gate auto_gate=0 | 通过 system_post_init_ex | `clk_gate_off=1` 时手写等价 | `rdpa_system_ex.c:308-315`；`xrdp_m3_probe_main.c:3732-3762`；p85-load `clk_gate_off=1` |
| `cpu_rxq_cfg`/`rdpa_cpu` 对象、data ring q3/q4 | 创建 + 中断 + coalescing | 直接建 ring0，`rdd_ring_init`+coalescing(10,1) | `rdpa_cpu.c:665-862`；`xrdp_m3_probe_main.c:1886-1927` |
| FEED ring q16 | 创建+预填+**接 IRQ 使能** | 创建+预填，**无 IRQ/未使能** | `rdpa_cpu_ex.c:570-609,835-852`；probe `:1798-1884,1929-1966` |
| FEED_RCYCLE q17 / TX_RCYCLE q18 | 创建 + kthread + ISR | **无** | `rdpa_cpu_ex.c:513-568`；`img1-diff-stock-vs-p86.txt:38-39` |
| recycle/feed kthread & recycle ring 消费 | 做 | 无；ISR 直接 `rdp_recycle_buf_to_feed`（仅 feed 缓冲回收） | `rdpa_cpu_ex.c:405-489`；`xrdp_m3_probe_main.c:1498` |
| `rdd_rxq_map_alloc` / host num_queues | 做（ring3/4 映射到 host） | 未走该对象；直接写 TC→RXQ=0/vport→obj0 | `rdpa_cpu_ex.c:202-243`；probe `:1518-1542` |
| bdmf pbuf/FPM/CNPL 额外 host 设置 | pbuf 空桩，无额外 | 同 | `rdpa_gpl/rdpa_gpl_cpu.c` 仅 69 行 shim；`bdmf` 空桩 |
| `target_mem` RX PD | 固件/BBH 填 | 同（host 无 RX 写入） | 源码搜索仅 TX 置 0 |
| PSRAM/RNR DMA 配置 | data_path_init 内 | 同（data_path_init） | `xrdp/gen-src/rdp_subsystem/data_path_init.c:1195-1230` |
| `set_fpm_budget`（仅 XEPON+DHD） | 无（非 XEPON） | 无 | `data_path_init.c:2405-2412` |

## 3. 重点疑点专项分析

### 3.1 VIQ28 / credit 0x13f0 / TASK_IDX 0x13fc / PSRAM_NEXT 0x13d0 / UPDATE_FIFO 0x16c0
- 源码：thread13 (CPU_RX_COPY) 上下文 `w16=wakeup<<16`、`w14=0x400|(0x13d0<<16)`、`w12=0`、`w11=0x1480|(0x13f0<<16)`；thread14 上下文 `w16=wakeup<<16`、`w12=(13<<4)+9`、`w11=0x16c0`（`xrdp/gen-src/rdd/rdd_init.c:569-580`）。
- VIQ28 配置（`data_path_init.c:1546-1551,1319-1374`）：bb_id=1、viq=28、target=`0x13f0>>3 | (13<<12)=0xd27e`、guaranteed=16、common_max_limit=0x2b1。**stock/probe 二进制核对完全相同**（见下节）。
- **host 不初始化 0x13f0/0x13fc/0x13d0/0x16c0 的值**（它们是 runner/firmware data memory）：stock 反汇编中 `0x13f0` 只用于拼 thread13 ctx，`0x13fc` 没有立即数；`0x1470/0x1670/0x13e4/0x13ec` 也仅经 rodata 地址数组访问。probe 反汇编同构。
- 运行时：p85/p86（probe 镜像）0x13f0 恒 `00000000 14000000 00000400`（raw LE，逻辑约 0x14/0x400），0x13fc=0；stock live 0x13f0 `00000000 c80b0000 0000b80b`、早先 `00000000 32080000 00002208`（动态），0x13fc 两侧均 0（`img1-diff-stock-vs-p86.txt:36-37,99`；`p86-peek-summary.txt:28-30`；`p85-diag.txt:105`）。
- **判断**：credit 值差异是“结果”而非“配置输出”。host 把同一张 0x13f0 表地址、同一 target/guaranteed、同一 thread13/14 上下文交给了硬件；credit 停滞或仅剩 20 只能是固件/硬件没有归还，或 thread13/14 没被调度/被阻塞（而 host 侧初始化它们所需的寄存器已与 stock 等价）。dqm popped=16 与 guaranteed=16 接近这一点值得 QM 分析员重点验证，但**根因不在 host 的 VIQ28/credit 初始化字**。

### 3.2 FEED_RCYCLE/TX_RCYCLE（q17/q18，0x1470/0x1670）与 CPU_RX_COPY 的关系
- `rdd_ring_init` 对 RECYCLE 环写 `CPU_RECYCLE_RING_DESCRIPTOR_TABLE_PTR`（ring idx 选 `get_recycle_ring_entry(ring_id)`：FEED_RCYCLE→cpu_rx_runner_image，否则 tx image；fe=17 → image1 偏移 0x1470）、`CPU_RECYCLE_RING_INTERRUPT_COUNTER_TABLE`（image1 偏移 0x1670，`RECYCLE_RING_INTERRUPT_THRESHOLD`），`rdd_cpu_rx.h:45-62`；`rdd_cpu_rx.c:70-180`。
- thread13/14 上下文只引用 `0x1480/0x13f0/0x13d0/0x16c0`，**不引用 0x1470/0x1670**；host kthread `recycle_sysb` 通过 `rdp_cpu_ring_recycle_free_host_buf(ring_id,budget)` 从 q17/q18 读出待回收描述符，再 `rdp_recycle_buf_to_feed`（feed buffer）或 `bdmf_sysb_free`（DDR buffer）（`rdpa_core/rdpa/rdpa_cpu_ex.c:405-444`；`rdp_cpu_ring.c:982-1111`）。
- **结论**：`0x1470/0x1670` 为 0 是 probe 不建 q17/q18 的必然结果，不能直接推出 thread13/14 停摆；但若固件在 PSRAM 拷贝/DDR buffer 归还时向 q17/q18 发描述符而 host 从未配置该 ring 的 base/irq，可能造成 buffer 不回收，需在板上验证（见验证清单）。

### 3.3 0x13ec / 0x13e4 / 0x15f0 / 0x1678 / 0x13c8 / 0x1480 / 0x1740
- `0x13c8`（INTERRUPT_ID_DDR_ADDR）两方均 `8ca0d282`，由 `rdd_cpu_if_init` 写入同一个 UBUS_SLV+RNR_INTR_CTRL 物理地址；相同，非差异（`rdd_cpu_rx.c:56-67`；`img1-diff-stock-vs-p86.txt:92`）。
- `0x13e4`：DHD_MCAST_DISPATCHER_CREDIT_TABLE(0x13e0) word1，只有 `#ifdef CONFIG_DHD_RUNNER` 的 VIQ27 会配置。probe `xrdp/Makefile:6-10` 滤掉 `-DCONFIG_DHD_RUNNER`，所以 0/非0 差异已解释，**与 VIQ28/CPU_RX_COPY 无关**；同样解释 stock grp6/7 非零、probe 为 0。
- `0x13ec`：CPU_RX_INTERRUPT_SCRATCH，host 无写入者，仅宏/结构定义；p86=0x01000000（raw）而 stock diag=0，属于固件 scratch 运行时值，不是 host 配置项。
- `0x15f0`（LOCAL_SCRATCH）/`0x1678`（COPY_LOCAL_SCRATCH）：无 host 写入者；stock 快照间会变化，p85/p86 各自冻结。p85 0x15f0=`001d5a04 e4010100...`/0x1678=`001d5a04 00010000`，stock=c0136712/...；这是运行时 scratch 值差异，不能当作“probe 漏写某寄存器”。
- `0x1480`（COPY_PD_FIFO）与 `0x1740`（RX_PD_FIFO）两侧都曾出现非空 entries（`img1-diff-stock-vs-p86.txt:40-41,44-47`；p86-peek-summary:33-37,44-47），说明 FIFO 有硬件活动；p86 的 `0x1480 e2/e3` pending 是 QM 分析员关注点。
- `0x13d0`（PSRAM_GET_NEXT_SCRATCHPAD）与 `0x16c0`（COPY_UPDATE_FIFO）在 host 无写入；0x16c0 两侧快照都全 0（空闲时正常），不能作为差异。

### 3.4 pbuf/FPM / headroom / FPM 阈值
- stock `cpu_post_init` 调 `bdmf_pbuf_init`/`bdmf_sysb_headroom_size_set`，但 `rdpa_cpu.h:539-543` 在 XRDP 下把 `bdmf_pbuf_init` 定义为空；`port/bdmf-probe/bdmf_system_common.c:57-60` 只写 BCM_PKT_HEADROOM；probe `xrdp_build_dpi` headroom 与 stock 相同（p85 log `headroom=40`），故 **pbuf/headroom 不是差异**。
- FPM 池：probe `fpm_init` 调 `drv_fpm_init`、pool1 xon/xoff、`pool1_en=1`，与 stock 同（`data_path_init.c:643-673`）；FPM 128M reserve、token 2048 等参数见 p85 与 p57 启动日志，均一致。
- DQM 全局 FPM 寄存器（0x8218004c FPM_ADDR、0x58 BUF_SIZE、0x5c BUF_BASE）：p85 读回 `fpm=0x82a00200 buf_size=3 buf_base=0x380000`（`p85-boot-console.txt:823`；`XRDP_AG.h:15604-15670` 偏移）——stock 当前日志未记录这三项，**应补 peek**（若 stock 不是 0x380000/3/0x82a00200 则是重大 host 差异；从 `dqm_init` 与 fpm reserve 相同推算应一致）。

### 3.5 ring 拓扑（ring3/4 vs ring0）与 feed ring IRQ
- stock 数据环为 q3、q4（size 256），feed 环 q16（16384），feed recycle q17/tx recycle q18（16384）；probe data ring0（64），feed16（16384），无 q17/q18。
- probe 的 ring0 已正常收 2 个 trap 包（p85-diag:97,844-846），说明 TC→RXQ0、IER bit0、ISR 回收链路可用；q268 在 DQM 层就未 pop，**问题发生在到达 CPU ring 之前**，因此 ring0/3/4 编号本身不像直接原因，但若固件 CPU_RX_COPY 目的值写死了某个 TC/ring 或依赖 ring3/4，仍需验证（可在 probe 尝试改用 ring3/4 测试）。
- **feed ring16 IRQ**：stock 对 q16 调了 `rdpa_cpu_int_connect_ex`（bdmf_int_connect+enable，p57:963），虽然 `#if 0` 不在 init 中主动 enable，但连接/使能已建立；probe 完全没有 q16 的 IRQ 处理。当前 feed16 还有 16383 空闲描述符（ridx=2，p85-diag:844-846），所以“feed 耗尽”不成立；但若 CPU_RX_COPY 会把 DDR buffer 放回 feed 并依赖 feed 中断，此差异需补测。

## 4. 建议板上验证的地址/检查清单（按优先级）

注：RDD/RNR data memory 需按 `access_macros.h` 的 `swap2/swap4` 读；`readl` 原始值需特别标注。

| 优先级 | 地址/寄存器 | stock 期望/已知 | probe 已测 | 目的 |
|---|---|---|---|---|
| P0 | `0x82184184` DQM q268 CFGA（q268 块基址 0x82184180：+0 SIZE、+4 CFGA、+8 CFGB、+0x10 PUSHTOKEN、+0x18 POPTOKEN） | **未测**（旧 0x4300 读到的是 q278） | 0x00606480 | 直接证伪/证实 q268 `q_start` 差异；同时读 `0x82184180`(size)、`0x82184188`(cfgb)、`0x82184190/94/98/9c`(pushtok/next/poptok/next) |
| P0 | `0x82180050/54/64/68/6c` DQM 全局 irq_sts/msk/tokens/pushed/popped | stock 动态（diag87: pushed=popped=0x3be2,tokens=0x12a） | 0x00040000/0/0x133/0x804/0x10 | 对比同流量时刻的 pop 行为；同时读 `0x82184190/98` q268 PUSHTOKEN/POPTOKEN |
| P0 | `0x8218004c/58/5c` DQM fpm_addr/buf_size/buf_base | **未测** | 0x82a00200 / 3 / 0x380000 | 验证 DQM FPM/PSRAM 缓冲区基址是否一致（致命配置） |
| P0 | `0x82184180/84` q268 size/cfga + `0x82184190/98` q268 pushtok/poptok（p85 已读 pushtok 0x80a00800/poptok 0x809d0800） | stock 同地址补读 | p85:poptok 0x809d0800 | 判断 q268 是否卡在 token 比较/空队列检查，配合 QM 分析员 |
| P0 | RDD SYS_CONF/redirect/dscp（image4+）`0x82301b68` 字节4 bit7(FFC)、`0x82301b6e`(force_dscp)、`0x82301bf9`(CPU_REDIRECT_MODE) | stock 默认 FFC=1、dscp=0、redirect=NONE(0) | probe p85 未写（ffc=0） | 验证 (A) 的 RDD 系统级 attr 漏写；core4 基址来自 `RNR_MEM_ADDRS` (`XRDP_RNR_MEM_AG.c:145-164`) |
| P1 | RNR clock gate 全部读回：BBH RX `0x82d02000+0x4000*i+0x78`、BBH TX `+0xb8`、BAC_IF `0x82e40000+...+0x0c`、RNR `0x82288000/0x82388000/0x82488000/0x82588000+0x570`、QM `0x82100000+0x500`、DIS `0x82d20000+0x0c`、PSRAM `0x82600000+0x8000c` | stock auto_gate=0 对应 bypass=1/timer=0xC8 | p85 apply_clock_gates 已写但未全部回读 | 排除 PSRAM/DISP/RNR copy 引擎被时钟门控（只读，对比 stock） |
| P1 | `0x82221470`（image1+0x1470 FEED_RCYCLE 描述符表首4字）、`0x82221670`（中断计数表）、ring17/18 描述符 | stock 非零、含 ring 描述符 | p86 全 0 | 确认 q17/q18 缺失是否让固件 copy/feed 回收异常；可在 probe 补建 q17/q18 并接 ISR 测试 |
| P1 | `0x82221880` TC_TO_RXQ、`0x82221900` VPORT_TO_CPU_OBJ、`0x82221840` REASON_TO_TC | stock 为 q3/q4 映射 | probe 全→0 | 若怀疑 CPU_RX_COPY 依赖特定 RXQ 映射，对照后尝试改为 ring3/4 |
| P1 | `0x822213f0` credit 表、`0x822213fc` TASK_IDX、`0x822216c0` UPDATE_FIFO、`0x82221480` PD_FIFO（image1 基址 0x82220000） | stock 动态 credit；taskidx=0 两侧同 | probe credit 恒20/4 | 配合 thread13/14 状态；若需验证 host credit 是否参与，可在 probe `data_path_init` 前后各读一次 |
| P2 | FEED ring16 中断：RNR IER bit16（`0x82d2a000` 区域）与 GIC SPI 176(=160+16) 是否接 handler；stock q16 已 bdmf_int_connect/enable | stock 已接 | probe 未接 | 若前项均正常仍卡，补 feed16 IRQ 与 feed_sysb/recycle kthread 做 A/B |
| P2 | `0x822213c8`（INTERRUPT_ID_DDR_ADDR）及 `0x822213ec`、`0x822215f0`、`0x82221678` | stock/probe 13c8 同；后三者为固件 scratch | 已在 p85/p86 采集 | 只需在同流量同一时刻再采，确认冻结与 QM 卡死同步 |
| P2 | 尝试 `ffc=1` 重载 probe（既有 module param，不改代码）并在同流量下比较 q268 valid/DQM popped 与 stock | stock 默认 ffc=1 | p85 ffc=0 | 最低成本验证 FFC 是否让大量流不再落入 q268/CPU_RX_COPY 路径，或反而恢复 |

## 5. 二进制核对记录（stock ko vs probe 源码/二进制）

- stock 对象：`port/rdpa-core/rdpa_core_probe.ko`（15,508,080 bytes，AArch64 relocatable，未 strip，BuildID 694b3aa308cbd19866db52c21795770ffe5f8694）。默认 objdump 不支持架构，改用 llvm-objdump。
- `dispatcher_reorder_init`：stock 0x622b0-0x622e8 循环找到 image1（index=1）→ w2=1(bb_id)、w5=1、w7=16(guaranteed)、w6=28(viq)、w3=0xd27e(target)、bl 0x61e00；probe 0x10530-0x10568 同。`viq_init` stock 0x61e00 / probe 0x10180：common_max_limit=0x2b1 存 [x8,#0x20] 前，guaranteed [x8,#0x2e]，target [x8,#0x28]。
- stock `rdd_init` 0x4e1a0 起的 image1 context 设置（0x4e23c-0x4e490）与 probe rdd_init 0x80c0 同构；`0x13f0` 仅 0x4e45c 处 `movk w5` 拼 `0x13f01480`；`0x13fc` 立即数 0 次；`0x13d0/0x16c0/0x1480` 仅上下文立即数；`0x1470/0x1670/0x13e4/0x13ec` 无立即数，均通过 rodata 地址数组访问。
- 结论：**stock/probe host 初始化对 CPU_RX_COPY/VIQ28/credit target/RNR context 无差异**；不能再用“stock 二进制有额外写入”解释 q268 卡死。

## 6. 未决与局限

1. stock 当前没有 `0x82184184`(q268 CFGA)、`0x8218004c/58/5c`(DQM FPM/BUF)、clock gate 全量读回；本报告中这些为“待验证”，不是已证差异。
2. p85 是 `xrdp_m3_probe` 加载后跑 diag87 的启动（带 `ffc=0, clk_gate_off=1, def_flow=0`）；p86 是另一次启动：`p86-pre.txt` 采集时 `xrdp_m3_probe` 已加载并运行 `xrdp_m3_live_workfn` / live timer，`p86-peek2.txt` 采集时该模块已卸载（配置保留），模块头明确写 “p86 (M3 image, xrdp_m3_probe unloaded)”。两者 feed base 不同（p85 0xc7c0000，p86 0xbb00000），**不能混用同一次启动的因果**。
3. p85 日志文件头含 `xrdp_poc_probe_main.c` 的 reserve/ru 打印；`m3` 模块相关行以 `xrdp_m3:` 前缀为准。
4. `0x15f0/0x1678/0x13ec` 是固件 scratch，非 host 寄存器；解释其值需 QM/固件上下文，本报告只排除了 host 写入。
