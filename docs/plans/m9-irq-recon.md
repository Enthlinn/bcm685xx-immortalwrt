# M9 RX 中断侦查（m9-irq-recon）

- 日期：2026-12-29；只读静态调研（未占板、未改驱动代码、未 commit）。
- 基线：`work/m9-build/owrt-crysister` HEAD `d9559e98`；工作区当前含 s3b-impl 的 m9w25 未提交改动（文中标注“工作区”的行号取自当前工作区，HEAD 行为单独说明）。
- 任务板：无 `m9-irq-recon` 任务（仅 `task-1` 归 s3b-impl，未触碰）。
- 相关文档：`docs/plans/M9-stage2-board-log.md`、`M9-stage3-board-log.md`、`M9-stage3b-rx-research.md`、`M9-stage2-research-notes.md`、`M9-stage2b-research-notes.md`、`M9-WRAPUP.md`。

---

## 0. 结论摘要（TL;DR）

1. **根因（决定性）**：CFE 启动时加载到 core1 的是 XRDP_CFE 项目的 **stock Reduced 固件 `runner_fw_1.c`**（版本 2.4.0.00000，与 PON_6858 的 2.4.0.168516 是两套 fw；见 `M9-stage3b-rx-research.md` §1）。这套 fw1 **没有中断合并任务**：
   - 入口符号表 `CFE-0034-source/sdkroot/rdp/projects/XRDP_CFE/drivers/rdd/rdd_runner_1_labels.h:4-22` 只有 initialization / cpu_rx(0x594) / direct(0x8F8) / debug / gpon / cpu_rx_update(0x55C) / meter(0xA6C) / rx_copy(0x1B0) / rx_copy_update(0x178)，**没有 `interrupt_coalescing_1st_wakeup_request`**（对比 PON_6858 `vendor/broadcom-sdk/rdp/projects/PON_6858/drivers/rdd/rdd_runner_1_labels.h:18-19` 有 `(0x1854)`；XRDP_CFE 的 `rdd_runner_2_labels.h` 同样缺 image2 coalescing）。
   - core1 CNTXT 只有线程 0/1/2/13/14 的上下文；**线程 3（`INTERRUPT_COALESCING_THREAD_NUMBER`）全 0**。CFE 的 `image_1_context_set()`（`CFE-0034-source/sdkroot/rdp/projects/XRDP_CFE/drivers/rdd/rdd_init.c:375-455`）只设 t0/t1/t2/t13/t14，根本不设 t3；恢复表对 core1 CNTXT 的 384 字写入也只在 t0/1/2/13/14 的槽位（`.../BCM6858/data_path_init_basic_data.h:2996` 起）。
   - 主机侧原本负责把 ITR 地址写进 runner 内存表的 `rdd_cpu_if_init()`（`CFE-0034-source/sdkroot/rdp/firmware/cpu/xrdp/rdd_cpu_rx.c:53-67`）在 CFE 的 `-D_CFE_REDUCED_XRDP_` 构建下是**空函数**（`make.proj_flags:26`；目标文件 `CFE-0034-source/sdkroot/cfe/cfe/xrdp/rdd_cpu_rx.o` 的 `.text.rdd_cpu_if_init` 只有 8 字节，coalescing 符号不存在）。恢复表对 core1 MEM `0x82220b28/0xb2c`（`RDD_CPU_RX_INTERRUPT_ID_DDR_ADDR`）、`0x82220bf0`（coalescing timer）、`0x82220300`（ring interrupt counter）**写入数为 0**。
   - 结论：**runner 侧没有任何代码会写 `UBUS_SLV.RNR_INTR_CTRL_ITR`**，`ISR` 永远不会被置位。这不是 M9 驱动“多配一个寄存器”能补的。
2. **驱动/CFE 的缺项（即使 fw 有 t3 也必须由 host 做）**：
   - IER (`0x82d2a088`) 在 stage3 路径从未置位 bit0，也从未 `request_irq`（`bcm6858_xrdp_main.c:4924-4933` 的 request_irq 在 `stage2` 块内；`:5428-5429` 只有 `stage2` 才执行 `bcm6858_stage2`；probe 只调用 `bcm6858_log_irq()` 打印 `:5346-5362,:5414`）。
   - host 未写 `0x82220b28=0x82d2a08c`、未写 coalescing timer (`0x82220bf0`=500)、未写 ring counter max_size、未 wake t3。
3. **UBUS/GIC 路由本身是通的，不是阻塞点**：m9k/m9l/m9n 板测已证明——`request_irq(15) rc=0`，主机写 `ITR=1` + `IER bit0=1` → `ISR=1, ISM=1`，`irq_count=1`，`/proc/interrupts` 出现 virq15（`M9-stage2-board-log.md:249,259,284,286`；DTS `GIC_SPI 128` → virq15，`M9-WRAPUP.md:180`）。注意 `M9-stage3-board-log.md:266` 的 `ISR=0x00000400` 是 **QM** ISR（`0x82100400` bit10 `QM_TARGET_MEM_ABS_CONTRADICTION`，sticky，与 UBUS_SLV `0x82d2a080` 无关；`port/xrdp/analysis/qm-cm-analysis.md:55-56,111-112`）。
4. **判定**：**m9w25 先不做中断**（stock CFE fw1 上中断不可实现）。m9w25 续排 + 提 cap 已经能解除 3.5 kpps 限制；若仍要降延迟，优先把 `schedule_delayed_work(..., msecs_to_jiffies(3))` 换成 `hrtimer`/kthread 轮询（纯软件、零 fw 风险）。只有明确需要 >50–100 kpps 或亚毫秒 RX 延迟时，才值得走“换 PON fw1 + 完整 PON core1 表布局移植（M8 路线）”或“自写微码”的高成本方案。

---

## 1. 根因：寄存器级证据链

### 1.1 中断是怎么产生的（机制）
- UBUS_SLV `0x82d2a000` 的四个寄存器（`vendor/broadcom-sdk/rdp/drivers/rdp_subsystem/BCM6858/autogen/XRDP_AG.h:9303-9321,16858-16868`；字段描述 `.../autogen/ubus_slv/XRDP_UBUS_SLV_AG.c:148-220`）：
  - `ISR +0x80`："32bit RNR INT"，w1c；
  - `ISM +0x84`：ISR 经 IER 屏蔽后的状态（只读）；
  - `IER +0x88`：使能掩码（rw）；
  - `ITR +0x8c`："Interrupt_simulation_test — each bit tests the corresponding interrupt source in the ISR"（rw，写即自清并把同位映射到 ISR）。
- 关键点：**runner 产生“RX 中断”的方式就是由微码向 host 预置的 ITR 物理地址做一次写**。host 把 `UBUS_SLV+RNR_INTR_CTRL_ITR`（`0x82d2a08c`）的地址写进 runner 内存表 `RDD_CPU_RX_INTERRUPT_ID_DDR_ADDR`，微码 t3 在满足合并条件时向该地址写 bit 掩码 → ISR 置位 → 经 IER 到 GIC（SPI 160+N，DT cell `GIC_SPI 128+N`）。
  - 证据：`CFE-.../firmware/cpu/xrdp/rdd_cpu_rx.c:53-67`（把 `RU_REG_OFFSET(UBUS_SLV, RNR_INTR_CTRL_ITR)` 的低/高 32 位写入 `RDD_CPU_RX_INTERRUPT_ID_DDR_ADDR` 与 `RDD_CPU_RECYCLE_INTERRUPT_ID_DDR_ADDR`）；M8 PON 版同一函数未裁剪（`port/rdpa-core/rdd/rdd_cpu_rx.c:53-67`）；M8 分析 `port/xrdp/analysis/rnr-context.md:92`（p116 读 `0x13c8` = BE `0x82d2a08c`）；M9 板测 m9n 用 `dma_wr` 向 `0x82d2a08c` 写入 1/2/0x01000000 → ISR 分别置 bit0/bit1/bit24，无字节交换（`M9-stage2-board-log.md:284,286`）。
- 中断源（M8 全量 PON fw 的 t3 coalescing 任务）：
  - data ring（ring0/3/4…）：t3 读/清 ring interrupt counter（`CPU_RING_INTERRUPT_COUNTER`，CFE 布局在 core1 MEM `0x82220300` 附近），累计包数 ≥ `max_size`（M8 默认 32）或 timer（`CPU_INTERRUPT_COALESCING` 表，CFE 布局 `0x82220bf0`，默认 500 µs）到期 → 写 ITR。证据：`port/xrdp/analysis/rnr-fw-copy.md:116-123,144-145,238`；`rdd_cpu_rx.c:121-124,226-244`。
  - feed ring：独立的阈值 `RDD_CPU_FEED_RING_INTERRUPT_THRESHOLD`（`0x82220d4a`，CFE 值 0x2000=8192；`rdd_cpu_rx.c:37,147-152`；板日志 `FEED_TH=8192`）与 `FEED_RING_INT_COUNTER`（`0x82220d4c`），用于通知 host 补 feed 缓冲；同样经 ISR 对应 bit 上报（M8 把 feed 的 `interrupt_id` 设为 16 → hwirq 176，`M9-stage3b-rx-research` 的 M8 p175 数据）。
- 所以“中断源”既是 data ring 新描述符（包计数/合并定时器），也有 feed 空槽阈值通知；两者都由 **t3** 上报，而 stock fw1 里没有 t3。

### 1.2 stock CFE fw1 没有 t3（三项独立证据）
| 证据 | 位置 | 事实 |
|---|---|---|
| runner 任务入口表 | `CFE-.../XRDP_CFE/drivers/rdd/rdd_runner_1_labels.h:4-22` | 无 `interrupt_coalescing_1st_wakeup_request`；只有 cpu_rx=0x594、cpu_rx_update=0x55C、rx_copy=0x1B0、rx_copy_update=0x178、direct=0x8F8、gpon=0x958、meter=0xA6C、init/debug |
| PON 对照 | `vendor/broadcom-sdk/rdp/projects/PON_6858/drivers/rdd/rdd_runner_1_labels.h:18-19` | 有 `interrupt_coalescing_1st_wakeup_request (0x1854)`；image2 同样有（`rdd_runner_2_labels.h` 0x1080） |
| CNTXT 上下文 | `CFE-.../rdd_init.c:375-455`（`image_1_context_set`） | 只设 t0/1/2/13/14；不设 t3 |
| 恢复表 | `.../BCM6858/data_path_init_basic_data.h:2996` 起 384 写 | 仅 t0/1/2/13/14 槽位非 0；t3 槽位全 0（t1 R16=0x5940000、t2=0x55c0000、t13=0x1b00000、t14=0x1780000，均与 labels 一致） |
| 编译裁剪 | `rdd_cpu_rx.c:31-42,53-67,128,226-254`；`XRDP_CFE/make.proj_flags:26` | `-D_CFE_REDUCED_XRDP_` 把 `rdd_cpu_if_init` 与 coalescing 配置整体裁掉 |
| 目标文件 | `CFE-.../sdkroot/cfe/cfe/xrdp/rdd_cpu_rx.o` | `.text.rdd_cpu_if_init` 大小 8（空），无 coalescing 符号 |
| 恢复表校验 | `data_path_init_basic_data.h` grep | 对 `0x82220b28/0xb2c/0xbf0/0x300/0x800/0xba8/0x7f8` 写入数均为 **0** |
| 板级实读 | `M9-stage3-board-log.md:174-175`（m9z ondemand） | `UBUS ISR/ISM/IER/ITR 全 0`、`IC_TIMER=0 IC_CNT0=IC_MAX0=0`；同期 `rx_pkts=31`（真实有包流过） |

> 注：`ISR` 是 sticky 原始状态（不受 IER 屏蔽），m9z 在 228 s 有 31 个 RX 包的运行后读到 `ISR=0`，直接证明整个运行期间 runner 从未写过 ITR。

### 1.3 M8 为什么有中断（对照）
- PON fw1 含 t3；且 M8 的 host 侧 `image_1_context_set` 设置了 t3 上下文：`port/rdpa-core/rdd/rdd_init.c:511-514`——R16=`ADDRESS_OF(image_1, interrupt_coalescing_1st_wakeup_request)<<16`，R13=`IMAGE_1_CPU_INTERRUPT_COALESCING_TABLE_ADDRESS`，R12=`IMAGE_1_CPU_RING_DESCRIPTORS_TABLE_ADDRESS | (IMAGE_1_CPU_RING_INTERRUPT_COUNTER_TABLE_ADDRESS<<16)`。
- M8 probe：`port/xrdp/xrdp_m3_probe_main.c:4120-4215` 建 ring 后调 `rdd_cpu_rx_interrupt_coalescing_config`（默认 500 µs / 32 包）；`:4574-4625` `request_irq`（NAPI 模式 `IRQF_SHARED`）或 `request_threaded_irq`（线程模式），RMW 置 `IER` bit0；`:2331-2360` hard handler 读 ISR bit `M3_RXQ`、写 ISR w1c、`napi_schedule`/`return IRQ_WAKE_THREAD`；`:1832-1855` `xrdp_m3_map_irq(rxq)` 构造 `GIC_SPI 128+rxq`。
- bit 映射：ISR/IER/ITR 32 bit，**每个 ring 独立**——ring 描述符里 `interrupt_id` 字段可编程（`RDD_CPU_RING_DESCRIPTOR_DTS`，`CFE-.../rdd_data_structures_auto.h:2208-2255`）；M8 约定 `interrupt_id=ring_id`（ring0=0、ring3=3、ring4=4、feed=16、rec17/18=17/18），对应 GIC ID 160+ring（DT cell 128+ring）；M8 p175 `/proc/interrupts` 的 hwirq 160/163/164/176 与 `port/xrdp/analysis/recycle-ring-plan.md:54,116`（bit17/18 分别对应两个 recycle ring）一致。CFE stock 的 `rdd_ring_init` 给 ring0 和 feed 传的 `irq` 都是 0（`CFE-.../cfe/board/bcm63xx_ram/src/dev_bcm63xx_eth_impl3.c:260-360`），所以两者都对应 bit0。

### 1.4 驱动当前状态（stage3 不注册、不使能）
- `bcm6858_s2_irq`（`bcm6858_xrdp_main.c:1381-1393`）：读 `+0x80`，非 0 时写回 ISR（w1c）并写 `ITR=0`（`+0x8c`），只 `atomic_inc` 计数。
- `request_irq`（`:4924-4933`）在 `bcm6858_stage2()` 内部（`if (stage2)`，`:5428-5429`）；stage3 路径只调用 `bcm6858_s2_5_ubus()`（`:4487`，配置 UBUS VPB/APB/主端口/RQ token，不写 IER）和 `bcm6858_log_irq()`（`:5346-5362`，仅打印 `platform_get_irq_optional=15`，明示 “printed only, not requested/enabled”；板日志 `M9-stage3-board-log.md:395`）。
- 生产路径（stage3）下 IER 保持 0（m9z ondemand 实测），即使 ISR 被某来源置位也会被 IER 屏蔽（ISM=0），GIC 不会触发。

---

## 2. 使能方案与可行性

### 2.1 在现有 stock fw1 上，只写 host 寄存器能不能收到真 RX 中断？
**不能。** host 能做的全部动作：
1. 写 core1 MEM `0x82220b28`（lo=`0x82d2a08c`，BE）、`0x82220b2c`（hi=0）——给不存在的工作提供目标地址；
2. 写 `0x82220bf0`（coalescing timer）、`0x82220300`（ring interrupt counter max_size）；
3. 写 UBUS `IER |= 1`；
4. 读/清 ISR（w1c）。

前 3 项都只是“给 t3 准备参数”，但 fw1 里没有 t3 代码（1.2 的符号表/对象证据），因此不会有任何 ITR 写入。**host 写 ITR 只能验证 GIC 链路（已验证），不能产生真 RX 中断。**

- 不能通过 wake thread3 碰运气：core1 CNTXT t3 全 0，R16(PC)=0；唤醒后 runner 会从 PC=0 取指，极可能跑飞/冻结 core1，而 RX 依赖 core1（高风险，不做）。
- 若一定要“真中断”，只有两条路：
  - **(A) 把 core1 换成 PON_6858 fw1**（含 t3 0x1854），并按 PON 布局重写 core1 全部 MEM 表（CFE 布局的 `0x280/0x300/0x390/0x3a0/0x3c0/0x400/0x600/0x700/0x780/0x7f8/0xa00/0xa40/0xb00/0xb28/0xbac/0xbb0/0xbc0/0xbe0/0xbf0/0xc00/0xc20/0xc60/0xca0/0xce0/0xcf0/0xd00/0xd28/0xd40/0xd4a/0xd4c/0xd4e/0xd80/0xe00/0xe80/0x3000` 与 PON 的 `0x780/0x800/0xb00/0x13c8/0x1570/0x15e0/0x15f0/0x1840/0x1880/0x18c0/0x1900/0x3000` 等不同），并把 RX_FLOW/vport/host ring/feed/recycle 全套迁到 M8 已验证配置。工作量大、风险高，等于把 M9 已稳定的 stock-CFE RX 链换成 M8 链。
  - **(B) 自研微码**：在 core0/其它核加一段“看到 ring0 write_idx 前进就写 ITR”的轮询逻辑（只是把轮询搬到 runner 核，收益有限）；或自写 core1 RX 线程（长期）。

### 2.2 若未来有可用中断（新 fw 或 PON 移植），驱动接法
- **hard handler**（推荐 NAPI 模式，无需 threaded）：
  ```c
  isr = readl(u + 0x80);
  if (!(isr & BIT(0))) return IRQ_NONE;
  writel(BIT(0), u + 0x80);          /* ISR w1c；不要写 ITR（ITR 是测试寄存器且自清） */
  napi_schedule(&priv->napi);
  return IRQ_HANDLED;
  ```
- IRQ 申请：`request_irq(irq, hard, IRQF_SHARED, "bcm6858_xrdp_rx", priv)`（M8 同款，`:4592-4613`）；需要 `request_threaded_irq(..., IRQF_ONESHOT)` 仅在 handler 要睡眠时使用（M8 线程模式）。
- NAPI：`netif_napi_add_weight(ndev, &priv->napi, poll, 64)`、open 时 `napi_enable`、stop 时 `napi_disable` 并 `free_irq`；poll 内用 `netif_receive_skb(skb)`（当前 `bcm6858_rx_consume` 用 `netif_rx`，NAPI 下建议在交付分支改 `netif_receive_skb`）。
- IER：`IER` 是全局 32-bit 掩码，必须 RMW：先读保存，`writel(ier | BIT(0), u+0x88)`；关闭/卸载时恢复。不要像当前 S2-5 测试那样强写 `|=1` 后忘记还原（`:4935-4946` 已在 stage2 还原，`:5325-5331`）。
- 无需再清 ITR：当前 `bcm6858_s2_irq` 的 `writel(0, u+0x8c)` 是 S2-5 自测的清理动作（测试时写 ITR 会保持 ISR 直到 ITR 清零，m9k/m9l 实测）；真实硬件事件不经过 ITR 位，正式 handler 只清 ISR（M8 `xrdp_m3_irq_hard:2331-2346` 只写 ISR）。

### 2.3 与 3 ms poll 并用（混合模式）是否安全
- **当前不安全**：`bcm6858_rx_consume()`（工作区 `:4013-4130`）没有任何锁；它读/写 ring0 `read_idx`（`r0d+12`）、读/写 feed `write_idx`（`fd+6`）、维护 `priv->rx_hold[]`。如果 workqueue poll 和 NAPI poll 并行运行，会重复消费同一描述符、写乱 ring/feed 索引、泄漏/重复释放 feed slot。
- 若将来启用 IRQ，必须二选一：
  1. **NAPI 独占消费**：IRQ 生效后停掉 `rx_poll_work`（或降频为 watchdog 且用 `spin_trylock` 跳过），所有 `rx_consume` 都在 NAPI poll 中；或
  2. 加 `spinlock_t rx_lock`（`irqsave`）保护整个 consume + feed flush + rx_hold 操作，poll 与 NAPI 都拿锁。
- 另外 open/stop 与 `delayed_work`/NAPI 的生命周期需要 `cancel_delayed_work_sync` + `napi_disable` 顺序化（当前 stop 已 cancel work `:5487` 附近）。
- 结论：**在 stock fw1 上这部分是死代码**，现在做纯属引入风险；m9w25 不应引入 IER/NAPI/锁。

### 2.4 若 stock fw 永不发中断，从 ring valid 轮询触发是否“等于无意义”？
- 当前 M9 已经这样做了：驱动读 core1 MEM ring0 描述符（`0x82223000`）的 `write_idx`（`r0d+6`）与 `read_idx`（`r0d+12`）、feed 描述符（`0x82220ce0`）；ring0 有数据时消费。
- 在这套 stock fw 上，“中断”唯一的价值是**省掉等待 3 ms delayed_work 的延迟**。这可以纯软件解决：
  - `schedule_delayed_work(..., msecs_to_jiffies(3))` 在 `HZ=100`（`target/linux/generic/config-6.18:2776`）下等于 1 jiffy=10 ms，实测 ~18–20 ms/次（`M9-stage3-board-log.md:471`，`rx_polls≈43k/871s`）；
  - 改成 `hrtimer`（例如 500 µs–1 ms）或 dedicated kthread（`wait_event_interruptible_timeout(..., 1ms)`）轮询 `write_idx`，即可把唤醒延迟降到 1 ms 量级，且不用碰 fw；
  - backlog 存在时 m9w25 已经 `schedule_delayed_work(..., 0)` 连续续排，不需要中断就能打满 CPU 允许的 pps。
- 因此：在 stock fw1 上，**IRQ 无意义**；“从 ring valid 轮询触发”就是现状的软件优化路线。

---

## 3. 与 m9w25 的关系与判定

### 3.1 现状与上限
- HEAD `d9559e98` 的 `bcm6858_net_rx_poll_work`：每次只 `bcm6858_rx_consume(priv, true, 64)`，然后无条件 `schedule_delayed_work(..., msecs_to_jiffies(3))`（`git show HEAD:...bcm6858_xrdp_main.c` 对应函数；HEAD 行 4135 为 3 ms 重排）。
- `HZ=100` → `msecs_to_jiffies(3)`=10 ms；实测每次 poll 间隔 ~18–20 ms（board log §32:471），排空能力 ≈ 64/0.0185 s ≈ **3.5 kpps**；m9w19 0ms 档 4.8 kpps（2000 帧）只收 782–1218 帧（丢 40–60%）。
- 工作区 m9w25（s3b-impl 进行中）：`BCM6858_RX_POLL_CAP=256`、`BCM6858_RX_POLL_BUDGET=1024`、`BCM6858_RX_POLL_MS=4`、循环 `bcm6858_rx_consume`；ring 非空且未超预算时 `schedule_delayed_work(..., 0)` 立即续排；`rx_hold` 扩到 512 项、满时保留 `r0ri` 不丢（`:275-281,4013-4110,4158-4210`）。这把基线限制（64 desc/次、10 ms jiffy 粒度）解除了；在 4.8 kpps 小帧负载下，瓶颈转为每包拷贝/skb/netif_rx 的 CPU 成本（60B 帧每包数 µs，理论上限远高于 4.8 kpps）。

### 3.2 NAPI/IRQ 相比 m9w25 能提高多少？
| 维度 | 3ms delayed_work（HEAD） | m9w25 续排（纯 poll） | 中断+NAPI（若 fw 支持） |
|---|---|---|---|
| 唤醒延迟 | 10–20 ms（jiffy 粒度） | 空 ring 时同样 10–20 ms；有 backlog 时立即续排 | <1 ms（coalescing 500 µs/32 包） |
| 峰值 pps 上限 | ≈3.5 kpps（64 desc/次 × ~50 次/s） | 受 CPU 成本限制（≥数十 kpps；1024 desc/4 ms 预算 ≈ >256 kpps 理论上限） | 与 m9w25 相同的 CPU 成本上限；NAPI budget 64 在 softirq 中自动续排，无 jiffy 等待 |
| 空闲 CPU | ~50 wake/s（可忽略） | 空 ring 回退 3 ms（工作区代码回退 3 ms，但会按 jiffy 变 10 ms） | 零周期唤醒 |
| 依赖 | 无 | 无 | **必须换 PON fw1 或自写微码**（stock CFE fw1 无 t3） |
- HZ=100 对 NAPI 无影响（softirq 在硬中断退出/ksoftirqd 里运行，不受 timer jiffy 限制）；对 delayed_work 影响是 3 ms 请求变成 10 ms 节拍。m9w25 的“backlog 时 0 延迟续排”已能绕过 jiffy 等待，所以**峰值 pps 上 NAPI 相对 m9w25 没有本质提升**，主要收益是首包延迟和空闲功耗。

### 3.3 判定
- **先不做中断**（本轮 m9w25 及后续稳定的 RX 工作都不应动 IER/NAPI/fw）：
  - 真中断在 stock CFE fw1 上静态不可达（无 t3、无 ITR 地址写入、无 coalescing 配置）；
  - m9w25 续排已针对 4.8 kpps 目标解除瓶颈；
  - 改 fw 会破坏当前已验证的 stock RX 链（CFE 布局 vs PON 布局差异大），风险/收益不划算。
- 若 m9w25 后还嫌延迟大（ping RTT / ARP 响应），做**低风险方案**：把 `delayed_work` 的 3 ms 定时换成 `hrtimer`（如 500 µs 或 1 ms）唤醒同一个 work，或 kthread `wait_event_timeout(..., 1ms)` 轮询 `write_idx`；不改 fw、不改寄存器布局。
- 只有未来需求明确为“>50–100 kpps 或亚毫秒 RX 延迟”时，才立项做**PON fw1 + core1 表布局移植**（M8 路线）或自研微码；届时可复用 §2.2/§2.3 的 NAPI+锁接法。

---

## 4. 最小上板验证实验（后续可做；只读优先，写前备份）

> 这些实验用于最终闭环“stock fw1 不产生中断”。其中 E1/E2 纯只读，最安全；E3 是已有 m9k/m9l 自测的复验；E4 需要写 runner MEM 与 IER（中高风险，需备份并在 RX 静默时做）。

| # | 操作 | 寄存器/地址 | 预期值 | 判读/失败判据 |
|---|---|---|---|---|
| E1 | 基线只读采集（驱动 stage3=3 运行时，debugfs `bcm6858_rx_state` / ondemand） | UBUS_SLV `0x82d2a080/84/88/8c`；core1 MEM `0x82220b28/2c`、`0x82220bf0`、`0x82220300`、`0x82223000`（ring0 desc，16B BE）、`0x82220ce0`（feed desc）、`0x82220d4a/d4c`；`/proc/interrupts` | ISR/ISM/IER/ITR 全 0；`0x82220b28/2c`=0；`0x82220bf0`=0；ring0 `interrupt_id`（w0 低 16 位）0；`/proc/interrupts` 无 xrdp/virq15 | 若 `0x82220b28` 非 0，说明有代码写了 ITR 地址（与静态推断冲突，需复查）；若 `/proc/interrupts` 已有 virq15 则当前已有 handler（与代码不符） |
| E2 | 只读流量验证：宿主 `ping -f -c 2000 192.168.1.77` 或既有 4.8 kpps flooder 制造 RX；结束后立刻读 UBUS `ISR`（sticky 原始位，不经过 IER 屏蔽） | `0x82d2a080` 及同组 3 个；对照 `ring0 widx/ridx`、`rx_pkts` | `ISR` 仍 = 0（其余 0）；`ring0 widx` 前进、`rx_pkts` 增长 | `ISR` 仍 0 → 证明 stock fw1 在真实 RX 流量下从未写 ITR（与 m9z 228 s ondemand `ISR=0` 一致，board-log:174）。若 `ISR` 出现 bit0 → 推翻静态结论，需立刻查 fw/内存表 |
| E3 | 读后写、写完还原：复验 GIC 链路（如驱动有改动或新镜像）；先保存 IER/ISR；`writel(0xffffffff, ISR)` 清；`writel(ier|1, IER)`；`writel(1, ITR)`；等待后读 `ISR/ISM/ITR` 与 `/proc/interrupts`（virq15），然后 `writel(1, ISR)` 清并写回原 IER | `0x82d2a080..8c`、`/proc/interrupts` | 写 ITR=1 后 `ISR=1`、`ISM=1`、`ITR=0`（自清）、virq15 计数+1、handler 执行 | ISR 仍 0 → 查 DTS cell 是否 `GIC_SPI 128`、`bcm6858_s2_5_ubus` 是否执行、GIC/UBUS 路由；handler 未进 → 查 request_irq 返回值与共享中断 |
| E4 | （中风险，可选）人为补齐“t3 应具备的参数”后看 RX 流量是否出现 ITR：备份后写 core1 MEM `0x82220b28=0x82d2a08c`(BE)、`0x82220b2c=0`、`0x82220bf0=500`、ring0 interrupt counter 的 `max_size`（需先按 `RDD_CPU_RING_INTERRUPT_COUNTER` 字段布局解码 `0x82220300` 区）、开 `IER bit0`；跑 E2 流量；观察 ISR/ITR；最后恢复所有 MEM 与 IER | 同上 | `ISR` 仍 0（无 t3 执行，参数无人消费） | 若 ISR 变 1 → 说明存在未知路径消费了这些表（意外发现）；**禁止 wake thread3**（CNTXT t3=0，PC=0 会跑飞 core1） |
| E5 | （可选，需先有可靠中断源）用 E3 的 ITR 注入在 ring0 有包时模拟中断，测试 NAPI poll + 锁 + `netif_receive_skb` 的正确性（不丢/不重/不泄漏 feed） | 驱动软件路径 | 每次注入只消费当前 pending，无重复/泄漏 | 仅验证 NAPI 实现，不证明 fw 真中断 |

**注意**：E1/E2 已经足够回答“stock fw 是否发中断”；E4 只是把静态结论在板级再闭环一次，非必需。

---

## 5. 证据索引（file:line）

- CFE stock fw/factory：
  - `CFE-0034-source/sdkroot/rdp/projects/XRDP_CFE/drivers/rdd/rdd_runner_1_labels.h:4-22`（无 coalescing）；
  - `CFE-0034-source/sdkroot/rdp/projects/XRDP_CFE/drivers/rdd/rdd_runner_2_labels.h`（无 image2 coalescing）；
  - `vendor/broadcom-sdk/rdp/projects/PON_6858/drivers/rdd/rdd_runner_1_labels.h:18-19`（有 coalescing 0x1854）；
  - `CFE-0034-source/sdkroot/rdp/projects/XRDP_CFE/drivers/rdd/rdd_init.c:375-455`（`image_1_context_set` 只设 t0/1/2/13/14）、`:606-654`（`rdd_data_structures_init`→`rdd_cpu_if_init`）、`:671-675`（basic 时 `rdd_proj_init` 早退）；
  - `CFE-0034-source/sdkroot/rdp/projects/XRDP_CFE/drivers/rdp_subsystem/BCM6858/data_path_init_basic_data.h:2996`（CNTXT memset）、全文无 `0x82220b28/0xb2c/0xbf0/0x300/0x800/0xba8/0x7f8` 写入；
  - `CFE-0034-source/sdkroot/rdp/projects/XRDP_CFE/make.proj_flags:26`（`-D_CFE_REDUCED_XRDP_`）；
  - `CFE-0034-source/sdkroot/rdp/firmware/cpu/xrdp/rdd_cpu_rx.c:31-42,53-67,69-100,121-124,128,147-152,226-254`；
  - `CFE-0034-source/sdkroot/cfe/cfe/xrdp/rdd_cpu_rx.o`（`.text.rdd_cpu_if_init` 大小 8）；同目录 `REDUCED_XRDP_README`；
  - `CFE-0034-source/sdkroot/cfe/cfe/board/bcm63xx_ram/src/dev_bcm63xx_eth_impl3.c:260-360,461`（ring 创建时 ring0/feed 的 `irq=0`；`data_path_init_basic` 调用点）。
- UBUS_SLV 寄存器/PON fw：
  - `vendor/broadcom-sdk/rdp/drivers/rdp_subsystem/BCM6858/autogen/XRDP_AG.h:9303-9321,16858-16868`；
  - `vendor/broadcom-sdk/rdp/drivers/rdp_subsystem/BCM6858/autogen/ubus_slv/XRDP_UBUS_SLV_AG.c:148-220`；
  - `vendor/broadcom-sdk/rdp/projects/PON_6858/drivers/rdd/rdd_init.c` 对应 t3 上下文（M8 树 `port/rdpa-core/rdd/rdd_init.c:511-514`）。
- M8 参考：
  - `port/xrdp/xrdp_m3_probe_main.c:1023-1036`（IER RMW）、`:1832-1855`（`GIC_SPI 128+rxq`）、`:2331-2360`（hard/thread handler）、`:4120-4215`（ring + coalescing config）、`:4574-4625`（recycle/IRQ setup）；
  - `port/rdpa-core/rdd/rdd_init.c:511-514`（t3 上下文）；
  - `port/rdpa-core/rdd/rdd_cpu_rx.c:53-67,226-244`（ITR 地址表、coalescing 配置）；
  - `port/xrdp/analysis/rnr-fw-copy.md:116-123,144-145,238`；`rnr-context.md:92`；`cfe-ref.md:37,197`；`qm-cm-analysis.md:55-56,111-112`；`recycle-ring-plan.md:54,116`；`host-init-diff.md:34,52,77`。
- M9 驱动（工作区 = HEAD `d9559e98` + m9w25 未提交改动）：
  - `work/m9-build/owrt-crysister/target/linux/bcmbca/files-6.18/drivers/net/ethernet/broadcom/bcm6856_xrdp/bcm6858_xrdp_main.c`：`:275-281`（poll 常量）、`:1379-1393`（`bcm6858_s2_irq`）、`:2510-2511`（ring0/feed 描述符偏移）、`:4013-4130`（`bcm6858_rx_consume`）、`:4158-4210`（工作区 m9w25 `bcm6858_net_rx_poll_work`）、`:4924-4933,5325-5333`（stage2 S2-5 request_irq/清理）、`:5346-5362,5414`（`bcm6858_log_irq` 仅打印）、`:5428-5429`（`if (stage2)`）；
  - HEAD 版 poll（`git show HEAD:...bcm6858_xrdp_main.c`）：单次 `bcm6858_rx_consume(priv, true, 64)` + `schedule_delayed_work(..., msecs_to_jiffies(3))`（HEAD 行 4135）。
- 板级记录：
  - `docs/plans/M9-stage2-board-log.md:241-287`（m9k/m9l/m9n：ITR/ISR/ISM/IER 与 virq15 实测；m9n 结论 `:286`）；
  - `docs/plans/M9-stage3-board-log.md:174-175`（m9z ondemand：UBUS 全 0、IC_TIMER/IC_CNT 全 0、rx_pkts=31）、`:266`（m9z5 WEDGE：QM ISR=0x400）、`:395`（IRQ0 仅打印）、`:471`（m9w19 3.5 kpps 归因）；
  - `docs/plans/M9-WRAPUP.md:16,136,180`；
  - `docs/plans/M9-stage2-research-notes.md:455`；
  - `target/linux/generic/config-6.18:2776`（CONFIG_HZ=100）。

---

## 6. 风险与遗留

1. **stock fw1 无法产生 RX 中断**（静态符号/对象 + 恢复表 + 板级 228 s 运行 ISR=0 三重证据）；中断方案必须换 fw 或自写微码，成本高。勿在 m9w25 中混入 IER/NAPI 代码。
2. **混合 poll+NAPI 竞争**：当前 `bcm6858_rx_consume` 无锁；未来若接中断，必须加 `spin_lock_irqsave` 或让 NAPI 独占消费并停/降频 poll（§2.3）。
3. **当前 handler 的 `writel(0, ITR)`**：只是 S2-5 自测的清理；若未来做真中断路径，正式 handler 只应清 ISR（w1c），不写 ITR。
4. **ISR 与 QM ISR 混淆**：`0x82100400` bit10 是 QM 的 `TARGET_MEM_ABS_CONTRADICTION`（sticky，stock 也可能置位），不是 UBUS_SLV ISR；不要把它当 RX 中断证据。
5. **未在板日志直接读到的值**：core1 MEM `0x82220b28` 的实际读值（由对象裁剪 + 恢复表推断为 0）、`RDD_CPU_RING_INTERRUPT_COUNTER` 在 CFE 布局的 entry 字段布局（0x300 起，`max_size` 的精确位偏移未读透）。E1/E4 上板时顺带确认；做 E4 前需先读 `CFE-.../rdd_data_structures_auto.h` 的 `RDD_CPU_RING_INTERRUPT_COUNTER` 字段定义。
6. **若未来真要做 PON fw1 移植**：注意 M9 当前 LAN1 RX/TX 的稳定性来自 CFE stock 布局；替换 core1 表/g3/g8/ring/feed 是“重做 M8 数据面”，需完整回归（含 q256/q257/q268、ARP/ICMP、ping 12 轮）。
7. **任务板**：`m9-irq-recon` 任务不存在于共享任务板，未 claim/edit 任何任务；本文件为唯一产出。
