# XRDP M3 有线 RX q268 停滞 / t13 停摆复核（task-64）

日期：2026-12-25。范围：仅离线源码与既有板测日志复核；不改 probe/ko，不接触板子。
关联：`port/xrdp/analysis/rxcopy-analysis.md`（task-18）、`host-init-diff.md`、`rnr-fw-copy.md`、`sbpm-copy-analysis.md`。

## 0. 结论摘要（按置信度排序）

1. **高置信事实**：probe 的冻结点是 **t13 不再消费 q268 的 COPY_PD_FIFO**，不是 QM/DQM/group8/RNR 静态配置错。q268 DQM pushed=178、valid=173、q268 popped=5；`copy_pd[2]/[3]` 两个 VALID=1 的 PD 停在 t13 的 PD FIFO 里，`UPDATE_FIFO[08]` 5/5 已由 t14 消费完（`port/owrt-test/logs/p100-m3-start.txt:668-673,750-761,840-847`；`p104-summary.txt:8-13,18-20`）。
2. **“5 个”需要纠正**：5 是 q268 被 QM pop 进 RNR PD FIFO 的次数（= UPDATE FIFO 8 的 5 条通知），不是 5 个包完成。当前 PDFIFO 仍占 2 个 VALID 槽，因此 t13 实际只清掉/完成了约 **3 个** q268 PD；t14 不卡（5 条 update 全消费），卡的是 t13。
3. **最高优先新疑点（PSRAM 时钟/访问）**：probe 的 `xrdp_m3_apply_clock_gates()` 用**硬编码物理地址**写 `0x8268000c`（`port/xrdp/xrdp_m3_probe_main.c:5712-5744`），但 RU remap 后 PSRAM 的真实 AG 地址是 `0xffff800084600000`（`p100-m3-start.txt:90`；`XRDP_PSRAM_AG.c:3063-3071`，offset `0x8000c` 见 `XRDP_AG.h:16103`）。p112 stock 用 peek 读物理 `0x82600000`/`0x82680000` 返回相同的 **DDR 内容字符串**（`p112-stock-psram.txt:8-10`、`p112-stock-psramregs.txt:8-10`），说明物理 `0x826...` 是 RAM 别名，probe 的写很可能只改了 RAM，并未像 stock 那样经 AG 配置 PSRAM 时钟。q268 `ddr_copy_disable=1`，且停滞 PD 的 `target_mem_1=1`（PSRAM），因此 t13 卡在 PSRAM 资源路径的可能性最高。**此条仍需一次 AG 窗口/CLI 读回证实**。
4. **缺 host recycle/feed 不是率先卡死 t13 的直接原因**：t13 在无 ring17/18、无 `rdp_cpu_fill_feed_ring` 的情况下仍完成若干 PD，t14 也消费了 5 条 update；feed16 有 16383 个空项（`p111-summary`/`p104-summary.txt:13`），所以“首包即因无 host 回收而卡”不成立。它是**持续运行/后续恢复与吞吐的必需闭环**，会放大并锁死故障（无 buffer/credit 返还后无法恢复正常）。
5. **已排除/非根因**：0x0b90 FPM pool map 差异是 `Makefile:8` 去 `-DCONFIG_DHD_RUNNER` 的纯编译裁剪（`port/rdpa-core/rdd/rdd_common.c:388-436`、`rdd_init.c:981-994`）；0x1984/0x13e4 同裁剪。0x1880 TC_TO_CPU_RXQ probe 全 0 是 M3 有意把全部 TC 映射到 RXQ0，不是漏配（`p99-trace-A.txt:240-248`；probe `xrdp_m3_init_tables()` `xrdp_m3_probe_main.c:1908-1923`）。ring17/18 表项差异是因为 `recycle_rings` 默认 0。
6. **RNR 上下文 SRAM 读回 pattern 已作废**：post-enable 读 `RNR_CNTXT/RNR_INST` 的重复 pattern（p114 stock 自身也读到相同形状）不能用于判定 t13/t14 R11/R12/R14/R16 是否写错；且 `image_1_context_set()` 静态路径与 stock 相同（`port/rdpa-core/rdd/rdd_init.c:440-588`，t13/t14 见 :569-579）。

## 1. probe 初始化完成即出现 q268 2 个 pending/PD VALID 的机制

1. `data_path_init()` 在主初始化末尾调用 `rdp_block_enable()`（`port/rdpa-core/rdp_subsystem/data_path_init.c:2498-2528`），把 QM/RNR/BBH 数据通路使能。此时板上背景流量（广播/ARP/IPv6/管理帧）已经开始进入 BBH→CM→QM q268。
2. probe 的 stage3 在 `data_path_init()` 返回后还要跑 `apply_clock_gates`、`enable_cpu_queues`、`run_m3_rx`、`init_tables`、`create_rings/feed` 等（`xrdp_m3_probe_main.c:5759-5790` 及 `run_m3_rx` :2912-2960），而 **t13 从数据通路使能起就没有把 q268 PD 正常消费完**。到诊断打印时已经积压 173 个 q268 包（`p100-m3-start.txt:840`），头部的两个 PD 卡在 PDFIFO 槽 2/3（:671-673,752）。
3. 所以“init 完即 2 pending”不是初始化静态残留，而是**运行时头阻塞（HOL）**：t13 在启动后只处理了很少的 PD 就停住，其后到达的包占满 PDFIFO 的 2 个槽；DQM 继续 push 但 pop 停止，形成 `pushed 178 vs popped 7`。stock 空闲时 `copy_pd[2]/[3]` 仍保留上一次描述符但 **VALID=0**（`p114-summary.txt:16`，`p114-stock-bdmf-pte-pd.txt`），且 PDFIFO 无 pending；这与 probe 的 VALID=1 卡住形成对照。
4. p114 stock `CPU_RX_COPY_PD_FIFO_TABLE` 的 index/bytes：index2/3 的 `target_mem_1=1/0x10`、`VALID=0`；说明该槽的陈旧描述符不意味着有积压，必须以 VALID 位与 PDFIFO 指针为准。probe 槽 2/3 解码为 `target_mem_1=1,target_mem_0=1,abs=0`、`FIRST_LEVEL_Q=268`、`packet_length=60`、`bn_num=1`（原始 `00861085 3c404009 16000844 16004840` / `...15000844...`；结构见 `rdd_data_structures_auto.h:2230-2334`，字段访问器 :2412-2463；p100/p104 地址同）。

## 2. t13/t14 到底消费了什么；缺 recycle/feed 的影响

### 2.1 计数对账（p100/p104）

| 计数 | 值 | 证据/解释 |
|---|---|---|
| DQM global pushed / popped | 178 / 7 | `p100-m3-start.txt:842`；popped 是全部 CPU 队列合计 |
| q268 valid / dqm_valid | 173 / 171 | `p100-m3-start.txt:840`；q268 valid 与 dqm_valid 相差 2 = 已在 PDFIFO 但未回写的 2 个 PD |
| q268 popped | 5 | 178-173=5（另 2 个 popped 属 q256；q256 已有 2 个 trap 包送达 ring0） |
| PDFIFO q268 | `0x901` wr=1 rd=9 | `p100-m3-start.txt:752`；4-slot 表 0x1480 中 slot0/1 已清 0，slot2/3 VALID=1 |
| UPDATE_FIFO[08] | `0xa05` wr=5 rd=5 | `p100-m3-start.txt:761`；group8(q268) 的 5 条 update 均被 t14 取走 |
| q256 PDFIFO | `0x808` wr=8 rd=8 | `p100-m3-start.txt:750`；ring0 widx/ridx=2/2，收到 2 个 reason=16 包 |

- `UPDATE_FIFO` 是 **QM 向 RNR 投递/更新通知**，t14 消费它并在固件 `0xD80` 用 `R12=0xD9` 唤醒 t13（`rnr-fw-copy.md` §3；runner label `rdd_runner_1_labels.h:32-35`）。因此 5/5 只证明 t14 把 5 条通知处理完，不能证明 5 个包都完成。
- 5 个 q268 PD 中，2 个仍 VALID 卡在槽 2/3；已清掉/进入完成路径的是其余约 3 个。因 PDFIFO 已回收/覆盖了这些槽，日志中没有那 3 个包的描述符内容，**无法离线指认具体源 MAC/包类型**。它们**不是** feed ring 或 ring0 条目：ring0 的 2 个条目来自 q256，feed16 只是空闲描述符环（`widx=16383,ridx=2`）。

### 2.2 缺 host recycle/feed 的作用判定

1. **直接性**：不是首卡原因。stock 的 `cpu_rxq_feed_and_recycle_rings_init()` 创建 ring17/18、feed/recycle kthread，并在 `cpu_attr_int_connect_write()` 后启动（`port/rdpa-core/rdpa/rdpa_cpu_ex.c:507-611,614-630`）；probe 确实缺这些（`recycle_rings=0`，`p110` ring17/18 created=0）。但 p100 现场在完全没有这些 host 线程时已经完成了 3 个左右 q268 PD + t14 处理 5 条 update，说明 t13/t14 的最初执行不依赖 host 回收。
2. **间接性/锁死性**：q268 的 copy 若走 PSRAM/host 缓冲，buffer/credit 必须在完成后返还（stock 靠 ring17/18 → recycle handler → `rdp_cpu_ring_recycle_free_host_buf`，以及 feed handler → `rdp_cpu_fill_feed_ring`，`rdpa_cpu_ex.c:405-480`；`rdp_cpu_ring.c:1113-1147`）。probe 缺返还通道，一旦初始资源（PSRAM 缓冲/credit/描述符）耗掉，t13 等待的等待条件就永远不会被外部满足；即使 t13 曾恢复，也没有后续 host 消费/回收闭环。
3. **修复优先级**：应在确认 t13 首卡点后补 ring17/18+feed/recycle（最小复用现有 `rdp_cpu_ring_recycle_free_host_buf()`/`rdp_cpu_fill_feed_ring()`，不要新造协议），但**不要把它当作唯一修复**；先查 PSRAM 真实时钟与 t13 wait 条件。

## 3. probe 与 stock 初始化链逐项差异（task-64 复核）

| 项 | stock 源码/行为 | probe 行为 | 判定 |
|---|---|---|---|
| data_path 主链 | `_data_path_init` fpm→qm→runner→bbh_rx→bbh_tx→sbpm→cnpl→dma→dispatcher_reorder→natc/hash→rdp_block_enable（`data_path_init.c:2498-2528`） | gen-src 同文件逐行同源，仅 M2 超时/打印/返回码小改 | 一致，无缺失 |
| QM q268/group8 | q268 copy profile HIGH、`ddr_copy_disable=1`、`copy_to_ddr=0`；group8（267/268）pd/base 0x1480、upd 0x16c0、rnr_task=14、bb=1（`data_path_init.c:1978-2104,2190-2270`） | 同一 data_path_init.c 执行；日志 q268/group8 配置吻合 | 一致 |
| RNR context t13/t14 | t13 R16=0xD94, R14=0x400|0x13d0<<16, R12=0, R11=0x1480|0x13f0<<16；t14 R16=0xD5C, R12=0xD9, R11=0x16c0（`port/rdpa-core/rdd/rdd_init.c:569-579`） | gen-src `rdd_init.c` 同；`image_1_context_set` 无条件写 t13/t14 | 静态一致；post-enable 读回 pattern 不可信，勿据此判错 |
| TC→RXQ / reason→TC | stock `system_post_init_ex`/`cpu_post_init_ex` 写全表；stock 有 ring3/4 | probe `xrdp_m3_init_tables()` 写 reason→TC0、所有 port/TC→RXQ0、vport→obj0（`xrdp_m3_probe_main.c:1908-1923`）；日志 0x1880 为 0 即全映射 RXQ0 | 对“最小 M3 单 ring0”是有意设计，不是漏配；ring3/4 未建是另一项可选能力 |
| `cpu_post_init_ex` / `cpu_attr_int_connect_write` | stock 后续创建/配置：`rdd_rxq_map_alloc`、`_cpu_tc_to_rxq_set`（`rdpa_cpu_ex.c:1795-1830`）；ring17/18+feed/recycle kthread+`sysb_recycle_to_feed_cb`（:507-630） | probe 只手工写 TC→RXQ0；`recycle_rings=0` 时 ring17/18 不建；无 feed/recycle kthread，无 `rdp_cpu_fill_feed_ring` 运行期调用 | **缺 host 回收/feed 闭环**（非 t13 首卡直接原因，是持续运行必需）；建议后续补 |
| FPM pool map 0x0b90 | `rdd_fpm_pool_number_mapping_cfg()`（`rdd_common.c:388-436`）写 CPU_RX/TX 与 DHD 两段 | Makefile:8 filter-out `-DCONFIG_DHD_RUNNER`，DHD 段在 `#if defined(CONFIG_DHD_RUNNER)&&!defined(_CFE_)` 内（:426-435），probe 只有 CPU 段 | 纯编译裁剪，非根因；不要补写 0x0b90/0x1984 |
| PSRAM 时钟门控 | `system_post_init_ex()` 在 `rdpa_system_ex.c:270-316` 设 `auto_gate=0` 后调用 `system_attr_clock_gate_write()`，经 AG 写 `PSRAM_CONFIGURATIONS_CLK_GATE_CNTRL`（offset `0x8000c`，`XRDP_AG.h:16103`；`rdp_drv_psram.c:32-42`） | `xrdp_m3_apply_clock_gates()`（`xrdp_m3_probe_main.c:5712-5744`）用 `ioremap(0x82600000+0x8000c)` 物理地址写；remap 后 `PSRAM_BLOCK.addr[0]` 已是 `0xffff800084600000`（`p100-m3-start.txt:90`） | **疑似最高优先根因**：写偏到 RAM 别名，PSRAM 未真正配置；需 AG 读回验证 |
| RNR wakeup 与 dispatcher credit | VIQ28 target=(0x13f0>>3)|(13<<12)=0xd27e，guaranteed=16，common_max=689（`data_path_init.c:1317-1333,1535-1548`）；stock VIQ28 CREDIT_CNT 随流量增长 | 静态配置同；运行期 VIQ28 恒 20，0x13f4=20、0x13f8=4（`p112` diff；`rnr-fw-copy.md` §3.5） | 静态一致；运行期无 credit 回传与 t13 停摆相符，但可能是 t13 卡住后的**结果**而非首因 |

补充：RNR DMA DDR/PSRAM cfg 与 stock 一致（`data_path_init.c:1200-1226`；p94-rnrdma core1 +40=00400380/+44=00000826/+b0=e000/+b4=01bf0180，stock 同）；RNR 外部寄存器不再作为静态上下文真值（post-enable SRAM 读回为固定 pattern）。SBPM 初始化同为 `sbpm_init()`（`data_path_init.c:761-794`），p112 stock SBPM INIT_FREE_LIST RDY=1、计数健康；probe p110 `sbpm_init rc=0`、`rdp_block_enable rc=0`；不能以 SBPM 缺 init 解释。

## 4. 关键新分析：PSRAM 物理地址别名与时钟门控

### 4.1 证据链

1. PSRAM 的 AG 基址/寄存器：`PSRAM_ADDRS[] = {0x82600000}`（`port/rdpa-core/rdp_subsystem/XRDP_PSRAM_AG.c:3063-3071`），`PSRAM_CONFIGURATIONS_CLK_GATE_CNTRL_REG_OFFSET = 0x0008000c`（`XRDP_AG.h:16103`），字段 `bypass_clk_gate/timer_val/keep_alive_*`（`xrdp_drv_psram_ag.h:110-130`）。
2. probe 在 `remap_ru_blocks_m2()` 中把 `PSRAM_BLOCK` 的地址从 `0x82600000` 重映射为 `0xffff800084600000`（`p100-m3-start.txt:90`；remap 日志同处 :81-95），所有 AG 驱动均通过 `RU_REG_*` 用这个重映射后的地址访问。
3. probe 的 `xrdp_m3_apply_clock_gates()` 在 `data_path_init` 后才运行（`xrdp_m3_probe_main.c:5766-5771`），却把 PSRAM 基址硬编码为物理 `0x82600000`，调用 `xrdp_m3_cg_rmw()` → `ioremap(base+0x8000c)`（同文件 :5685-5710 的 `xrdp_m3_cg_rmw`）。p95 日志 `clkgate psram @0x8268000c old=0x0 new=0xc801 rb=0xc801`（`p95-m3-start.txt:159`）。
4. p112 stock 在 CPU 侧直接 peek 物理 `0x82600000`（`p112-stock-psram.txt:8-10`）与 `0x82680000`（`p112-stock-psramregs.txt:8-10`），两处均返回同一组 ASCII/数据字 `39303432 3261383a ...`，且 `0x8268000c` 处是 `0x353a3061` 而不是 `0xc801`。这说明 **CPU 物理地址 `0x826...` 落在 DDR/RAM 别名**，不能代表 PSRAM 寄存器。
5. stock 的 PSRAM 门控不是 `data_path_init()` 写的，而是 `system_post_init_ex()` 调 `system_attr_clock_gate_write(auto_gate=0)`（`rdpa_system_ex.c:270-316`）→ `drv_psram_config_clock_autogate()`（`rdp_drv_psram.c:32-42`）→ AG 访问重映射后的 PSRAM block。它同时配置 BBH_TX/BBH_RX/BAC_IF/RNR/QM/DISPATCHER/PSRAM 全套，且 `auto_gate=0` 时 `bypass_clk_gate=1`、timer=0xC8（0xC8 与 probe 的 0xc801 数值上一致，但访问地址空间不同）。

### 4.2 为什么这与 t13 停摆强相关

- q268 的 `cfg` 明示 `copy_ddr=0`、`ddr_copy_dis=1`、`agg_dis=1`（`p100-m3-start.txt:841`），即 q268 不走 DDR copy，而是走 **PSRAM copy**；probe 停滞的 2 个 PD `target_mem_1=1`、`target_mem_0=1`、`abs=0`（`p104-summary`/`p112-summary` 原始字解码；`rdd_data_structures_auto.h:2230-2334`），其目标内存正是 PSRAM。
- t13 上下文直接绑定 `0x1480`(COPY_PD_FIFO)、`0x13f0`(dispatcher credit)、`0x400`(CPU_RX_SCRATCHPAD)、`0x13d0`(PSRAM_GET_NEXT_SCRATCHPAD)（`rdd_init.c:569-574`；offset 定义见 `rdd_runner_defs_auto.h:220-328`）；t13 的 `0x1064/0x10D8` 等待很可能是在等 PSRAM GET_NEXT/缓冲/credit（`rnr-fw-copy.md` §3.4：t13 内部 wait 0x1064/0x10D8）。若 PSRAM 时钟未开或 AG 窗口不可用，t13 会停在 PSRAM 取数/取缓冲步骤，不清 PD VALID，PDFIFO 两槽占满后 QM pop 停止，DQM pushed 冻结、q268 valid 涨到满、update FIFO 不再有新通知 → t14 无新工作，形成完整闭环。
- 为什么 p100 能看到 t13 已经清掉约 3 个 PD：可能前几个 PD 的 copy 目标/路径不同（例如 DDR 或已由更早的初始化窗口完成），到第一个真正需要 PSRAM 的 PD 时卡住；也可能是 PSRAM 初始尚有少量可用资源，耗尽后停顿。**现有日志无法区分这两种子情形**，但都指向 t13 内部资源等待，而非 QM/DQM 静态配置。

### 4.3 还需要实测（peek/CLI）的关键点

1. **PSRAM 真实门控寄存器**：必须经重映射 AG 窗口（`PSRAM_BLOCK.addr[0] + 0x8000c`）读，不能用 peek 的物理 `0x8268000c`。在 stock 上可用 bdmfcli 的 PSRAM driver get 路径（`XRDP_PSRAM_AG.c:1164-1180` 注册了 `configurations_clk_gate_cntrl` get；实际根命令以可执行文件 `bdmfcli` 帮助为准），或在 probe 的 `diag` 中加只读 `readl((void __iomem *)(PSRAM_BLOCK.addr[0] + 0x8000c))`；比较 stock/probe 的 `bypass_clk_gate` 和 timer 位。
2. **stock/probe `PSRAM_BLOCK.addr[0]` 实际虚拟地址**：在 probe 日志已见 `0xffff800084600000`；stock 可由 `driver rdd`/RU 读回或内核打印确认。若 stock 的 AG 读 `PSRAM_CONFIGURATIONS_CLK_GATE_CNTRL` 为 bypass=1，而 probe 该窗口读为 0/不可访问，即可实锤。
3. **PDFIFO 指针语义**：p115 stock idle `PDFIFO_PTR q268`（以及 q256/q267）与 `copy_pd[2/3]` VALID 一起采，确认健康态应为「2 槽 VALID=0 且 PDFIFO wr==rd」。
4. **t13 停住时的真实等待点**：用 RNR pcsample（只读采样 PC 字段，注意 stock pcsample 的 PC 是 **word index**，t13 窗口约 `0x365..0x390`）在 probe 有流量时确认 t13 是否在 `0xD94..0xE40` 的 0x1064/0x10D8 处；当前 probe 的 t13=0 说明它甚至未被调度/停在不可采样状态，需要先保证 PSRAM 时钟与 host wake 后重采。
5. **若 PSRAM 读回证明时钟已开**，再测第二个候选：`0x13f4/0x13f8` 与 VIQ28 credit（stock 动态 grow、probe 恒 20）+ 缺 recycle/feed；不得只凭静态相同排除 credit 消息目标/唤醒路径问题。

## 5. 最小可验证的 probe 修改建议（只改分析文档，供实现者参考）

### P0：修正 PSRAM 时钟访问路径（先不盲目补表）

文件：`port/xrdp/xrdp_m3_probe_main.c:5712-5744`（`xrdp_m3_apply_clock_gates`）。最小伪代码：

```c
/* after remap_ru_blocks_m2(): PSRAM_BLOCK.addr[0] is the AG virtual window */
void __iomem *psram = (void __iomem *)PSRAM_BLOCK.addr[0];
u32 v = readl(psram + 0x8000c);
pr_info("xrdp-m3: PSRAM_CLK before=%#x (bypass=%u timer=%u)\n",
        v, v & 1, (v >> 8) & 0xff);
/* stock system_post_init_ex: auto_gate=0 -> bypass_clk_gate=1, timer=0xc8 */
writel((v & ~0x0000ff01u) | 0x0000c801u, psram + 0x8000c);
/* read back and compare with the old physical write */
pr_info("xrdp-m3: PSRAM_CLK after=%#x\n", readl(psram + 0x8000c));
```

- 不要再用 `ioremap(0x82600000 + 0x8000c)`；若保留其他块的手写门控，建议一并改为经对应 `*_BLOCK.addr[]` 的已重映射地址，避免同类地址空间错误。
- 如果 `readl(psram+0x8000c)` 读到的是设备寄存器（非 DDR 内容），再与 stock 的 AG 读回值比较；若 stock bypass=1 而 probe before=0，则直接坐实。

### P1：验证 PSRAM 时钟修正是否解除 t13 停顿

1. 只做 P0，不补 host recycle/feed、不改 credit 表，stage3 启动后发/等流量。验收：`copy_pd[2]/[3]` VALID 能随 q268 popped 推进并最终清 0；q268 DQM popped 随 pushed 增长；`0x13f4/0x13f8` 随流量变化；`rnr-fw-copy` trace 中出现 t13 事件且 PC 不进 0x1064/0x10D8 长期等待。
2. 若 P0 后仍卡，再加只读 diag：`PSRAM_BLOCK.addr[0]+0x8000c`、`DQM/q268`、`PDFIFO_PTR q268`、`UPDATE_FIFO_PTR[8]`、`VIQ28 CREDIT_CNT`、`copy_pd[0..3]`、`0x13d0/0x13f0`（注意 0x13f0 是动态 credit 镜像，**不要**静态硬编码写表）。

### P2：补 host 回收/fill feed 闭环（P0 确认后再做）

- 在 probe `run_stage3`/`run_m3_rx` 中复用 stock 语义：
  - 创建 ring17（FEED_RCYCLE）/ring18（TX_RCYCLE）并启用 IRQ（对应 `rdpa_cpu_ex.c:507-568`；probe 已有 `recycle_rings` 但默认 0）。
  - 在实际收到 host buffer 释放事件时调用 `rdp_cpu_ring_recycle_free_host_buf()`（`rdpa_cpu_ex.c:405-444`），并触发 `rdp_cpu_fill_feed_ring(FEED_RING_BUDGET)`（`rdp_cpu_ring.c:1113-1147`；`rdpa_cpu_ex.c:455-480`）。
  - 不要为了让 probe 跑起来而把 `ddr_copy_disable` 改 0 或硬写 `0x1480/0x16c0/0x13f4/0x13f8/0x13d0`；probe 静态已对齐，错误路径是 PSRAM/资源闭环。

### P3：仅用于诊断的最小读点（不改功能）

- 在 `xrdp_m3_diag_rnr()` 增加 `PSRAM_BLOCK.addr[0]+0x8000c` 与 `0x8268000c`（物理）两个只读值，日志中并列，明确区分 RAM 别名 vs AG 窗口。
- 读 `DQM pushed/popped` 时同时打印 q268 `valid`、`popped`（可由 pushed-valid 推），避免再把 pop 数误当完成数。

## 6. 仍需用 peek.ko 采的对比寄存器（汇总）

| 对象 | 地址/用法 | 目的 | 备注 |
|---|---|---|---|
| PSRAM 门控（真实） | 经虚拟 `PSRAM_BLOCK.addr[0]+0x8000c`；stock CLI/AG get；**不要**只 peek 物理 0x8268000c | 看 bypass/timer 是否匹配 stock | 物理 0x82600000/0x82680000 在 p112 已证是 DDR 别名；若只能 peek 物理地址，此路无效，需 probe AG 读/CLI |
| q268 PDFIFO 指针 | QM `0x82186430`（物理）或 AG QM block `+0x6430`；p115 stock idle 与流量后各一次 | 判 pending 数/wr==rd | 同时读 `copy_pd[2]/[3]` VALID 位 |
| `copy_pd[0..3]` | RNR core1 `0x82221480..0x14bc`（经 RNR_MEM 映射；或 RDD 表 API） | 看 VALID/queue 号/target_mem_1 | 不要把陈旧无效描述符当 pending |
| DQM q268 pushed/popped/valid | `0x8218004c` 区 DQM 寄存器（或 QM q268 `0x6430` 的 diag） | 确认时间点扩大量 | 使用 QM/DQM 寄存器而非 RNR_SRAM |
| VIQ28 credit | DSPTCHR `0x82d20370` 的 `CREDIT_CNT`/limits，及 RNR `0x13f4/0x13f8` | stock 动态 vs probe 恒定 | 只读；不要用 poke 写表 |
| `0x1678` COPY_LOCAL_SCRATCH | RNR core1 `0x82221678`（注意 post-enable 读 SRAM pattern/别名风险） | 仅作辅助 | 优先用 RNR_MEM offset <0x10000 表与 QM/DQM 寄存器；SRAM 读回值慎用 |

## 7. 未决与风险

1. **PSRAM 物理别名尚未用 AG 读回实锤**：p112 的 peek 只读了物理 `0x826...`；本报告的“probe 写偏到 RAM”是高可信推断（日志+映射地址+stock AG 路径），需 P0/CLI 一次读回验证。若 AG 读回显示 probe PSRAM bypass 已为 1，则 PSRAM 时钟不是根因，转回 t13 内部缓冲/credit 与 PSRAM 空闲链状态。
2. **t13 的内部 wait 条件仍无 ISA 级定论**：0x1064/0x10D8 是 PSRAM GET_NEXT/缓冲/credit 等待只是控制流推断；当前缺 t13 直接 trace/pcsample，无法在日志中把停点钉到具体寄存器。
3. **t14/t13 静态上下文**只能靠源码/标签与 remap 前的已知映射判断；RNR post-enable SRAM 读取固定 pattern 不可用作寄存器真值（`rnr-fw-analyst` task-62；`XRDP_RNR_REGS_AG.c:34-49`）。
4. **host recycle/feed 缺失**本身不是立刻卡死原因，但若不补，即使 P0 让 t13 恢复也只能短时工作；建议 P0 验证后立即作为 P2 补闭环。

## 8. 文件行号索引（本报告新增/引用）

- probe 门控/阶段/表/环：`port/xrdp/xrdp_m3_probe_main.c:1908-1923`（init_tables）、`:2484-2570`（feed ring）、`:2663-2727`（data ring/coalescing）、`:2912-2960`（run_m3_rx）、`:5712-5744`（apply_clock_gates）、`:5759-5771`（remap/data_path/clock）、`:1020-1085`（build_dpi）。
- stock 时钟门控：`port/rdpa-core/rdpa/rdpa_system_ex.c:78-101,270-316`；`port/rdpa-core/rdp_subsystem/rdp_drv_psram.c:32-42`；`port/rdpa-core/rdp_subsystem/xrdp_drv_psram_ag.c:323-350,1164-1180`；`port/rdpa-core/rdp_subsystem/XRDP_PSRAM_AG.c:3063-3071`；`port/rdpa-core/rdp_subsystem/XRDP_AG.h:16103`。
- data_path/group/QM/copy：`port/rdpa-core/rdp_subsystem/data_path_init.c:1978-2104`（q268/q267）、`:2190-2270`（group8）、`:1317-1333,1535-1548`（VIQ28）、`:2498-2528`（主链）。
- stock host 闭环：`port/rdpa-core/rdpa/rdpa_cpu_ex.c:405-480`（feed/recycle handler）、`:507-611`（ring17/18/feed create）、`:614-630`（int_connect）；`port/rdpa-core/rdpa/rdpa_cpu.c:665-845`（rxq_cfg）；`port/rdpa-core/rdp_cpu_ring.c:1113-1147`（fill feed）、`rdpa_cpu_ex.c:1795-1830`（cpu_post_init）。
- RNR 上下文/表：`port/rdpa-core/rdd/rdd_init.c:440-588`（image1 context）、`:569-579`（t13/t14）；`port/rdpa-core/rdd/rdd_runner_defs_auto.h:220-328`（0x400/0x13d0 等）；`port/rdpa-core/rdd/rdd_data_structures_auto.h:2230-2334,2412-2463`（RX PD 结构/accessor）。
- DHD 裁剪：`port/xrdp/Makefile:8`；`port/rdpa-core/rdd/rdd_common.c:388-436`；`port/rdpa-core/rdd/rdd_init.c:981-994`。
- 板测日志：`port/owrt-test/logs/p100-m3-start.txt:668-673,750-761,840-847`；`p104-summary.txt:8-13,18-20`；`p111-m3-start.txt`；`p112-img1-diff.txt:3-95`；`p112-stock-psram.txt:8-10`；`p112-stock-psramregs.txt:8-10`；`p114-summary.txt:14-16`；`p99-trace-A.txt:240-263`。
