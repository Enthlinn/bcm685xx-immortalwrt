# XRDP CPU_RX_COPY 停摆诊断与 recycle ring 补齐计划

日期：2026-12-24；任务：task-21；范围：只读分析与后续离线实现建议（不碰板）。
结论先行：**先修诊断，不要把 q17/q18 当 P0 塞进核心路径**。

## 1. 结论（P0 / P1 / P2）

1. **P0（必须）**：修 `diag87_ctx` 的读地址。当前直接 `ioremap(0x82238000)` 读 core1 RNR context，p85 打印出的 t1/t2/t13/t14 全部是循环伪值（`port/xrdp/xrdp_m3_probe_main.c:3073-3106`）。必须改用 remap 后的 `RNR_CNTXT_BLOCK.addr[1]`（p85 证据 core0 `0x82218000 -> 0xffff800084218000`），并补 t13/t14 逻辑寄存器检查。
2. **P0（必须）**：在 live 诊断补 `QM grp8 raw`、`VIQ28 q_dest/crdt_cfg/credit_cnt`、`0x13f0` 3 words、`0x1480` 4 entries（按 struct bit31 判定 valid）、`0x16c0` 8 entries、`0xD94/0xD5C` 唤醒变量，并做时间序列采样。现在 p82/p85/p86 只有单次快照，无法区分“停住”与“在飞”。
3. **P1（stock parity，默认关）**：补建 host 侧回收环 q17（FEED_RCYCLE_RING_ID，16384×8B）与 q18（TX_RCYCLE_RING_ID，16384×8B），参数 `recycle_rings=0` 默认关闭，IRQ bit17/18、threaded handler 调 `rdp_cpu_ring_recycle_free_host_buf`。**q17 是长期稳态必须，但不足以解释首批 16 包的冻结；q18 本阶段可延后**（probe TX 走 FPM+q257，不经过 sysb/q18）。
4. **P2（禁止/待证）**：不要写 `0x13f0/0x1678/0x13d0/0x1480/0x16c0` 初值，不要抄 stock 运行期数值，不要改 q268 `ddr_copy_disable=1`（`port/xrdp/analysis/cfe-ref.md` §3/§5）。
5. **QM 队列/组不用补**：q256/q257/q258/q267/q268、QM rnr group3/group8、VIQ28 已由 `data_path_init()` 配置；缺的是 host 对 q17/q18 的消费，不是 QM 队列或 group8 配置。

## 2. 现有观测为何指向“信用在飞”而非“host 没还 buffer”

### 2.1 0x13f0 是什么

- `0x13f0` = `RDD_CPU_RX_COPY_DISPATCHER_CREDIT_TABLE_DTS`，3×4B（`port/xrdp/gen-src/rdd/rdd_data_structures_auto.h:3276-3289`），由 dispatcher/hardware/runner 运行期维护。
- host 只把地址编码进 VIQ28：`dispatcher_reorder_viq_init` 写 target `(0x13f0>>3)|(13<<12)=0xD27E`（`gen-src/rdp_subsystem/data_path_init.c:1548-1551`），**从不写表内容**。
- 读出的 `readl` 是字节反转值，需 `swab32` 才是逻辑值。三份快照：

| 快照 | raw words | swab 逻辑值 | 说明 |
|---|---|---|---|
| p86/probe | `00000000 14000000 00000400` | 0 / 20 / 0x00040000 (4<<16) | 20 与 4 差 16 |
| stock | `00000000 c80b0000 0000b80b` | 0 / 3016 / 0x0bb80000 (3000<<16) | 差 16 |
| oracle3 | `00000000 32080000 00002208` | 0 / 2098 / 0x08220000 (2082<<16) | 差 16 |

- 三组差值恒为 **16**，等于 `DSPTCHR_NORMAL_GUARANTEED_BUFFERS 16`（`gen-src/rdp_subsystem/rdp_drv_dis_reor.h:47`）。p86 同时 `popped=16`、VIQ28 `credit=20`，且差值 16 与 popped 完全对齐。**强假设**：这 16 个是已从 DQM 弹出、尚未归还信用的 in-flight 令牌；copy 管线在 16 个在飞后停住，DQM 队列从 127 继续增长，所以 q268 `valid=129`、`dqm_valid=127`、host ring0 不再收到后续帧。这是待 live 验证的主假设，不是定论。

### 2.2 0x1480 / 0x16c0 与 t13/t14

- `0x1480` = `COPY_PD_FIFO`，4×16B `RDD_PROCESSING_TX_DESCRIPTOR_DTS`（`rdd_data_structures_auto.h:276-386`）；QM group8 `pd_fifo_base=0x290` 即 `0x1480>>3`。t13（CPU_RX_COPY）从该 FIFO 取 PD。
- `0x16c0` = `COPY_UPDATE_FIFO`，8×4B（`0x20B`），t14（CPU_RX_COPY_UPDATE_FIFO）消费；`upd_fifo_base=0x2d8` 即 `0x16c0>>3`。
- p85/p86 `0x1480` entries 0/1 全 0，entries 2/3 仅 `w0=0x00861085` 等 stale 字段；`LE struct` 的 valid 在 **word0 bit31**（0），所以**当前没有有效 pending PD**。注意生成宏 `RDD_PROCESSING_TX_DESCRIPTOR_VALID_READ`（`auto.h:390`）读 byte0 bit7，与 LE struct 定义矛盾，不能拿它判 valid。stock 同一时刻 entries 2/3 也是 `w0=0` 的 stale，不能据此说 t13 被 PD 堵住。
- `0x16c0` 8 entries 也全 0；`0x1678`（COPY_LOCAL_SCRATCH）在 p85 为 `0x001d5a04 0x00010000`，说明 t13 至少运行过并留下了状态，但单靠此不能证明其持续运行。
- `CPU_WAKEUP` 是 4-bit 线程号而不是位图（`XRDP_AG.h:3398-3406`），所以 p82 的 `wake=0x3` 不能说明 t13/t14 是否被唤醒。注意：无 host CPU_RX_COPY 任务代码：`gen-src` 只有 `rdd_init.c:569-579` 写 t13/t14 上下文和 `data_path_init.c` 静态配置 q267/268/group8/VIQ28；PD 取出、copy、credit 归还均由闭源 runner 固件执行。

### 2.3 t13/t14 为什么可能停（按证据强度排序）

| 优先级 | 假设 | 支持证据 | 反证/缺口 | 验证 |
|---|---|---|---|---|
| H1 | 诊断误报：t13/t14 并未停，只是 context 读法错误（物理 ioremap 伪值） | p85 t1/t2/t13/t14 输出重复且 `R1/R2` 明显不合理；CPU_RX t1/t2 实际能收 2 帧 | 尚无正确 VA 下的 context | 修 `diag87_ctx` 用 remap VA；读 t13/t14 逻辑 R11/R12/R14/R16 |
| H2 | copy 队列 16 个在飞信用未归还，runner 停摆 | `0x13f0` 20/4 差值 16 = `popped 16` = VIQ28 credit 20；q268 `pushed 140/popped 13`、`dqm_valid 127`；q268 DQM 持续积压 | 尚无两次间隔采样证明 0x13f0/popped 不再变化；不知哪一方负责还 credit | live 2 次采样（间隔 1–2s）：popped/0x13f0/VIQ28 credit 是否冻结 |
| H3 | t13/t14 context 被覆盖/未初始化，或 QM group8 与 VIQ28 参数不匹配 | p85 显示 context 读法错，group8 配置本身正确（start=267 end=268 pd=0x1480 upd=0x16c0 task=14 en=1） | 正确 VA 下才能判 context | 修诊断后对照 `rdd_init.c:569-579` 的期望值 |
| H4 | 缺 q17/q18 回收环 | stock 主机创建 q17/q18；probe `0x1470` 全 0、`0x1560` 全 0、`0x1670` 全 0 | 首批仅 16 包，远小于 q17 容量 16384；q17 不在 QM group8/VIQ28/0x13f0 唤醒链上；缺 q17 只会在 runner 真正归还/丢弃 feed buffer 时泄漏 | 先修 P0 诊断；P1 再加 q17 验证长期稳态 |

因此：**H1/H2 必须先证伪/证实**。在正确 context 与滚动采样出来前，直接改 q17 很可能把问题变成“更复杂的稳定假象”（q17 只解决 buffer 归还，不解决信用回收）。

## 3. 回收环 q17/q18：作用、与首包冻结的因果边界

- stock 流程（`port/rdpa-core/rdpa/rdpa_cpu_ex.c:507-609`）：先建 q17（feed recycle）、q18（tx recycle），再建 q16 feed，并分别 `int_enable(17/18)`；q16 只 `int_connect`、不 enable。q17/q18 是 host 消费的回收环，runner 把归还/回收的 buffer 写入，host 读到后：
  - q17：`from_feed_ring && CONFIG_BCM_BPM` → `rdp_recycle_buf_to_feed(PDATA_TO_PFKBUFF(...))`（`gen-src/rdd/rdp_cpu_ring.c:1025-1060`），把 buffer 还回 feed ring；
  - q18：`bdmf_sysb_free` 类，释放 TX sysb；
  - 每环独立 ISR（非 XRDP_EMULATION 直接 `rdp_cpu_ring_recycle_free_host_buf(priv,2048)`；XRDP 版本 disable/clear→wake kthread），thread 在两环 queued<64 时再 enable IER bit17/bit18（`rdpa_cpu_ex.c:418-434,496-499`）。
- 结论：q17/q18 **不在 q268→DQM→group8→VIQ28→t13/0x1480→t14/0x16c0→CPU RX ring 的路径上**。缺 q17 的可见后果是 feed buffer 泄漏/最终 feed 耗尽；缺 q18 的后果是 TX sysb 回收停住。当前 p82 是“q268 首次 16 包后不再前进”，q17 的 16384 深度不可能在 16 包时就满，所以它**不是**首包冻结的 P0 根因。
- 但仍建议长期补齐 q17：一旦 H1/H2 解决，CPU_RX_COPY 正常流转后，runner 每次 copy 仍需归还临时 buffer；若无 host 消费 q17，16384 次后必然再次停摆。q18 对当前 probe TX（FPM abs=0 + QM q257）无直接依赖，可放到后续。

## 4. Stock q17/q18 精确参数与 probe 最小补齐伪代码（P1，默认关）

### 4.1 stock 参数（由日志与源码反推）

| 项 | q17 FEED_RCYCLE | q18 TX_RCYCLE | 依据 |
|---|---|---|---|
| ring_id | 17 | 18 | `rdd_cpu_rx.h:44-56`；stock dmesg ring17/18 |
| ring_type | `rdpa_ring_recycle` (=1) | 同 | `rdpa_types.h:858-860`；与 `CPU_IF_RDD_RECYCLE` 数值相同纯属巧合，应传枚举名 |
| entries | 16384 | 16384 | `RECYCLE_RING_SIZE=1024*16`（`rdp_cpu_ring.h:82`）；stock dmesg size=16384 |
| size_of_entry | 8 | 8 | `rdd_ring_init` 对 recycle 强制 8（`gen-src/rdd/rdd_cpu_rx.c:95-139`）；stock dmesg |
| irq/rxq | 17 | 18 | stock int_connect irq=53/54、IER bit17/18；`xrdp_m3_map_irq(17)`→SPI `128+17=145`? 实板见 §6 待核对 |
| write_idx 初值 | 0 | 0 | stock dmesg；`cpu_rxq_cfg_params_init_ex` 对非 feed 返回 0（`rdpa_cpu_ex.c:2164-2172`） |
| ring base | 归还 buffer 的描述符环，stock 为 `0xc080000`/`0xc0c0000` | 同左 | stock dmesg RDD Base；probe **不得硬编码**，用 `create_ring_ex` 返回的 `ring_head` |
| rw idx 物理地址 | stock `0xc0a0000`（base+0x20000） | 同左 | stock `0x1560` raw swab=0x0c0a0000；probe 由 `create_ring_ex` 返回 `rw_idx_addr` |
| core1 descriptor 地址 | `0x1470` | core2 的 recycle descriptor 表/对应索引 | stock dmesg + `rdd_cpu_rx.c`；p85 probe 0x1470 全 0 证明未建 |
| core1 索引表地址 | `0x1560` | — | p85 0x1560 全 0 |
| core1 中断计数表 0x1670 | 初始化 counter/ max_size=256 | — | stock 0x1670 logical `counter=1,max=0x100`；probe 全 0 |
| coalescing | 500 / 8（0x1570/0x1578） | rdd_ring_init 另置 cpu_wakeup | stock raw swab 500/8；仅作参考，probe 现有 data ring0 写 10 不要被覆盖 |

注意：stock 的 `0xc080000` 间距 0x40000 是分配器对其对齐结果，不同 boot 会变；probe 必须打印运行期 `base`/`rw_idx_addr`，不能抄常量。

### 4.2 probe 最小补齐（P1，`recycle_rings=0` 时零行为变化）

新增参数 `recycle_rings`（int，0444，默认 0；位图：bit0=q17，bit1=q18；建议只支持 `1` 和 `3`，非法值 `-EINVAL`）；放在 `stage3` 的 `data_path_init` + `run_m3_rx` 之后、`lport_bringup` 之前。

```c
/* 1) 创建/初始化，仅当 stage3 且 ctx.remapped 且 recycle_rings & 1 */
static int xrdp_m3_create_recycle_ring(u32 ring_id, u32 entries /*16384*/)
{
    bdmf_phys_addr_t base = 0, rw_idx = 0;
    int rc;

    rc = rdp_cpu_ring_create_ring_ex(ring_id, rdpa_ring_recycle, entries,
                                     &base, &rw_idx, BCM_PKTBUF_SIZE, NULL);
    if (rc < 0) { pr_err("recycle ring %u create failed rc=%d\n", ring_id, rc); return rc; }
    if (rc == 1) pr_warn("recycle ring %u created, shell register failed rc=1\n", ring_id);

    rc = rdd_ring_init(ring_id, CPU_IF_RDD_RECYCLE, base, entries, 8, ring_id, 0, rw_idx);
    if (rc) { /* 若 init 失败，rdp_cpu_ring_delete_ring(ring_id) 释放 */ ... }
    pr_info("xrdp_m3: recycle ring %u base=%pa rw=%pa entries=%u irq=%u\n",
            ring_id, &base, &rw_idx, entries, ring_id);
    return 0;
}
```

2) 注册硬/软 IRQ（复用 `xrdp_m3_map_irq(ring_id)` 与现有 irq 框架；**不要**把它并入 M3 ring0 的 irq 变量）：

```c
static irqreturn_t xrdp_m3_recycle_irq(int irq, void *priv)
{
    u32 ring_id = (u32)(uintptr_t)priv; /* 17 or 18 */
    rdp_cpu_ring_recycle_free_host_buf(ring_id, 2048);
    return IRQ_HANDLED;
}
/* request_threaded_irq(irq17, xrdp_m3_irq_hard, xrdp_m3_recycle_irq, IRQF_ONESHOT, ...) */
/* 或 XRDP_EMULATION 风格：hard 里 clear 对应 IER bit，thread 调 rbuf 后若 queued<64 再 enable bit */
```

3) 使能 IER bit17/18：用 `ag_drv_ubus_slv_rnr_intr_ctrl_ier_get/set` 或现有 `__rdpa_cpu_int_enable` 等价只写位操作（确认不覆盖 probe 已置的 bit0/其它 bit；建议 RMW）。q16 feed 的 IER 位保持 stock 行为（不 enable）。

4) 退出清理：`module_exit` 需禁用 bit17/18、释放 IRQ，并在安全时 `rdp_cpu_ring_delete_ring`（若实现）；同时确保 `xrdp_m3_live_stop=true` 的 delayed work 已 cancel。

5) 调试输出：`live_dump` 增加 q17/q18 的 `read_idx/write_idx/queued` 与一次 `recycle_free` 计数；但不要把 P1 的写操作放进 `stage4` 只读诊断。

### 4.3 为什么 P1 不先做 q18

- probe 的 TX 路径：`FMEM_ALLOC`→`drv_fpm_copy_from_host_buffer`→`drv_qm_cpu_tx(q257)`，描述符 `abs=0`，无 `bdmf_sysb`；q18 只回收 sysb。
- q17 的 P1 价值是先验证“runner recycle 事件是否到达 host”；若 q17 建好后 q17 `write_idx` 始终为 0，说明 runner 根本没走到 recycle 归还阶段，进一步支持 H2（卡在更早的 credit/update 环节），而不是 host 漏消费。

## 5. P0 诊断实现清单（不改 stage3 写序列）

1. **修 `diag87_ctx`（最高优先）**：用 `RNR_CNTXT_BLOCK.addr[1]`（或 `RU_BLK(RNR_CNTXT).addr[1]`）读取，而不是 `ioremap(0x82238000)`；验证入口须 guard `addr_count>1` 且地址已被 `remap_ru_blocks_m2` 重映射。打印 16 线程×32 word 的 **logical 值**（`swab32(readl)`），并额外打印 t13/t14 的 R11/R12/R14/R16（按 `port/rdpa-core/rdp_subsystem/rdp_platform.c:106` 的 `reg_id[]` 映射：R11=word[4], R12=word[5], R14=word[8], R16=word[10]）。
2. **对照期望值**（`gen-src/rdd/rdd_init.c:569-579`）：
   - t13：R11=`0x13F01480`，R12=0，R14=`0x13D00400`，R16=`0x0D940000`；
   - t14：R11=`0x000016C0`，R12=`0x000000D9`，R14=0，R16=`0x0D5C0000`。
3. **补 group8 + VIQ28 断言**（放 `live_dump`，不要放 destructive 路径）：
   - `ag_drv_qm_rnr_group_cfg_get(8)` 的 start/end/pd_base/upd_base/bb/task/en 期望 267/268/0x290/0x2d8/1/14/1；raw `0x380..0x38c` 一起打印；
   - `ag_drv_dsptchr_queue_mapping_q_dest_get(28)`、`_crdt_cfg_get(28)`、`credit_cnt(28)`；期望 target 低 16 位 0xD27E；
   - 打印 `0x13f0` ioremap 物理读 raw + swab 逻辑 3 words（`live_dump` 已是只读上下文，可以安全 map/read；或复用 `diag87_mem` 的 map）；
   - 打印 `0x1480` 4 entries 的 raw words，并明确输出 `valid31 = w0>>31`；同时标注 `VALID_READ` 宏矛盾，禁止用 byte0 bit7 判断；
   - 打印 `0x16c0` 8×4B 与 `0xD94/0xD5C`（t13/t14 wakeup 变量）。
4. **间隔采样**：`live_dump` 已有 `diag_ms` 定时器；`diag87` 开关要允许在 `stage4` 只读下也调用（保持 `ctx.remapped` guard，另需 `rdp_runner_core_addr` 初始化）。建议间隔 2000ms 连打 3 次，观察 `q268 valid/dqm_valid/pushed/popped/tokens`、VIQ28 credit、0x13f0 words 是否完全不变。
5. **修复 `diag87_ctx` 之前，不要向 lead 汇报 t13/t14 的错误 context 值**；p85/p86 的 `t1/t2/t13/t14` dump 应从分析结论中剔除或标注无效。

## 6. 验证步骤（待 pcie-radios 执行，本代理只读）

1. p0 诊断版：`insmod xrdp_m3_probe.ko stage=3 enable_writes=1 lport_ports=0xf def_flow=1 def_flow_action=1 diag=1 diag87=1 diag_ms=2000`（若需隔离 ffc，先 `ffc=0`），等首次 live 后 `echo 1 > /sys/module/xrdp_m3_probe/parameters/diag_dump` 再抓 2–3 次。
2. 判读 A：正确 context 是否与 t13/t14 期望一致；若不一致，先修 context（这是 P0-1），不要动 q17。
3. 判读 B：`q268 valid/dqm_valid/pushed/popped/tokens` 是否在 >=2 次采样中冻结；若是，且 `0x13f0` 的 word1/word2 与 `popped` 同步停在 20/4、`credit_cnt=20`，即 H2 成立。
4. 判读 C：`0x1480` 是否真的没有 bit31=1 的有效 PD；`0x16c0` 是否保持 0；若是，记录为“t13 没有拿到 PD/没有产生 update”，下一步应查 context/唤醒（H3），而不是 q17。
5. 若 A/B/C 都正常但长期运行后 feed 耗尽/回收异常，再启用 P1：`recycle_rings=1`（先只建 q17），观察 q17 ring write_idx 是否随 copy 前进、feed 缓冲是否恢复；稳定后再评估 `recycle_rings=3`。
6. 任何 P1 试跑必须全新启动 `stage3`（不可重复 insmod stage3），并保持零 eMMC 写入、由 pcie-radios 单执行。

## 7. 风险与边界

- **不要用 `stage4` 验证 P1 写操作**：stage4 是只读诊断；q17/q18 必须在 stage3 完整初始化后创建。
- **IRQ 映射待核实**：stock dmesg 的 int_connect irq=53/54/52 是内核 virq 还是 SPI 不能仅凭日志假定；probe 应沿用 `xrdp_m3_map_irq(ring_id)` 并打印 `irq`、`rxq`、`args[1]`，以实际 p88 日志核对，再 enable IER 位。不要照抄 145/146 这样的推算值。
- **0x1570 coalescing 冲突**：`rdd_ring_init` 对 recycle 会写 500/8 到对应表；probe 当前 data ring0 用 10/1（`create_rings`）。P1 插入后若观察到 ring0 中断频率变成 500，需确认这两张表是否共用地址；若共用，调整顺序或恢复 data ring0 coalescing。
- **q17 的释放/清理**：`create_ring_ex` 的返回码 0/1 都要处理；初始化失败时调用 `rdp_cpu_ring_delete_ring` 避免泄漏 0x20000 字节 DDR。`module_exit` 必须先停中断、停 work、再删除 ring，避免 UAF。
- **许可证与符号**：q17/q18 的 API 在 GPL 闭包内（`rdp_cpu_ring.c`/`rdd_cpu_rx.c` 已编译），不引入 rdpa 专有符号；仍需保证 modpost 0 unresolved、禁止符号 NONE。
- **本任务未修改任何代码、未上板、未触 TFTP/串口/eMMC**。

## 8. 参考索引

- 回收环 host 实现：`port/rdpa-core/rdpa/rdpa_cpu_ex.c:507-609, 418-434, 496-499`；ring 创建/初始化：`gen-src/rdp_subsystem/rdp_cpu_ring.c:462-611, 1025-1111`，`gen-src/rdd/rdd_cpu_rx.c:69-165`；`rdd_ring_init` 声明 `gen-src/rdd/rdd_cpu_rx.h:181`。
- stock 创建调用链：`port/rdpa-core/rdpa/rdpa_cpu.c:760-830`（`rxc.ring_head`、`rw_idx_addr`、`rdd_ring_init(..., rxc.size, size_of_entry, rdd_ring_idx, write_idx, rw_idx_addr)`）；参数初始化 `rdpa_cpu_ex.c:2164-2172`；ring type 枚举 `vendor/broadcom-sdk/rdp/drivers/rdpa_gpl/include/rdpa_types.h:858-860`。
- CPU_RX_COPY 上下文与静态配置：`gen-src/rdd/rdd_init.c:448, 490, 500-586, 714, 742-752, 1016-1017`；`gen-src/rdp_subsystem/data_path_init.c:1518-1519, 1548-1551, 2045, 2091-2098, 2243-2264`；context 期望值 `rdd_init.c:569-579`；`reg_id[]` `port/rdpa-core/rdp_subsystem/rdp_platform.c:106`。
- 内存/结构：`gen-src/rdd/rdd_runner_defs_auto.h`（COPY 0x13D0/0x13F0/0x1480/0x1678/0x16C0）；`gen-src/rdd/rdd_data_structures_auto.h:276-390, 3276-3289, 7998-8000`；`gen-src/rdd/rdd_runner_1_labels.h:32-35`（0xD94/0xD5C）；`XRDP_AG.h:3398-3406`（CPU_WAKEUP 4-bit thread 号）。
- 诊断现状：`port/xrdp/xrdp_m3_probe_main.c:2982-3214, 3285-3308, 3379-3625, 3851-3966`；旧证据 `port/owrt-test/logs/p85-boot-console.txt:73,130,751-769`、`.../p82-diag83-load.txt:87-108`、`.../p82-diag84-key.txt:6-8`、`.../board-oracle-peek2.log:428-441,766-809`；旧 CFE 分析 `port/xrdp/analysis/cfe-ref.md` §2.4-2.6/§3/§5。
- 本计划约束：不修改 `main.c`；不改 `immortalwrt/`、`port/support`、`port/enet`、`port/rdpa-core`；不执行上板/TFTP/串口/eMMC 操作。
