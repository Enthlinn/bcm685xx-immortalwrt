# M7 t13 / q268 停摆分析（task-102）

日期：2026-12-26（Asia/Shanghai）  
范围：离线源码、固件字节码、p134b/p135stock/p136 实机日志；**未改动源码/ko/板子**。  
结论级别：**[事实]** 有源码/日志/寄存器直接支撑；**[推断]** 由指令模板/文档/多份日志交叉推断；**[待证]** 需 p137 上板。

## 0. TL;DR

1. **[事实] q267 从未接包；q268/q267 唯一配置差异是 `ddr_copy_disable`（q268=1，q267=0）。** p136 及历史全部日志 q267 的 `total_pkts/dqm_valid/drop` 均为 0，PDFIFO_PTR=0。因此“前 2 次循环处理的是 q267 包”这一假设**被现有数据否定**（除非存在未打印的 q267 瞬时流量，但无证据）。
2. **[事实] q268 两个残留 PD 的字段与 stock 正常包一致。** p136 残留 `serial=37/36`、`first_level_q=268`、`second_level_q=272`、`plen=60`、`target_mem_1=1`、`target_mem_0=1`、`bn_num=1`、`bn0=0x16/0x15`、`color=1`；stock p96b 的有效 q268 PD **同样是 `slq=272`、`tm1=1/tm0=1`、`plen=60`**。`second_level_q=272` 不是 M3 损坏或布局错位。
3. **[事实] t13 代码/上下文里没有 queue 号或 QM queue context 指针。** t13 仅预置 `R11=0x13F01480`、`R14=0x13D00400`、`R12=0`、`R16=0x0D940000`。`copy_dec_profile`/`ddr_copy_disable` 是 QM 队列上下文（`QM_QUEUE_CONTEXT` bit4..6/bit8）在 **QM 侧**参与 copy decision；t13 只能间接看到写入 PDFIFO 的 PD（`target_mem_*`/`buffer_number`/`first_level_q`）。
4. **[事实] p136 计数表明 t13 不只是消费 2 个 PD：DQM popped=7，2 个仍在 PDFIFO，故 5 个已离开 PDFIFO；t14 update FIFO 5/5 亦证明 QM 写入过 5 次更新。** 但 trace 只有 3×`D94` + 2×`E68` 五次 CS 激活；说明**“一次 CS 激活/一次 DMA RD 事件”与“一个 PD”不是简单 1:1**，或部分 PD 在同一激活内被连续处理。
5. **[推断] 最可能停点：t13 在第 3 次 `0xD94` 激活后，停在一次未完成的 PSRAM DMA 读（`DMA RD`）上，即 `0xE68` 附近/等待 DMA 完成；随后 scheduler 即使有 FW 事件也没有 t13 的 CS。** 其次是处理完一批后停在 blockA/blockB/主循环 WAIT 等待内部条件（`0x1064`/`0x10D8`/`0xD94`）。
6. **[事实/待证] p136 时 RNR1 `gctl=0x01ffe701`（bit1 `DMA_ILLEGAL_STATUS=0`）**，不能从该位直接确认 DMA 是否被挂起（需确认该位语义是总线错误还是 >16 cycle 超时）。PSRAM clock gate 已写 `0xc801`、回读成功、`bypass=1 timer=200`，**PSRAM clock gate 写偏假说排除**。

## 1. 证据文件与哈希

| 文件 | SHA-256 | 用途 |
|---|---|---|
| `port/owrt-test/logs/p136-summary.txt` | `33b0c7110b6759f0cbd75ab316792ab6bf4cf5d99cc58dc90e963d04f617d917` | p136 时间线/参数/计数/trace 摘要 |
| `port/owrt-test/logs/p136-dmesg.txt` | `00f258011ea957e6dd941a842ca59b221697ce0772aa3ffbed0e2fc3cb5d4d6c` | p136 全部 dmesg/寄存器/PD/trace |
| `port/owrt-test/logs/p136-trace-raw.txt` | `dfc05073e570edd84dc48da5b59ce55f8c6ee2b5ec0c34fab929dafe54caa9a4` | p136 12 条 trace 原始行 |
| `port/owrt-test/logs/p135stock-trace-dmesg.txt` | `ba9ad967e70261ba6f08c0fcb843e5640eec99644acc6211f372a9402d5f330d` | stock 正常 8 周期 trace |
| `port/owrt-test/logs/p135stock-trace2_log.csv` | `cd090bfce3a5a5e4a0b4947d96c672fbd13d511a27d7a66106620997e94b080f` | stock 满 buffer 32 周期 trace |
| `port/owrt-test/logs/p96b-stockprobe.raw` | `94fc21fcaf93cf7f53377cda30ec9e166e562813f851e3931726f592b1a099f3` | stock q268 有效 PD 对照 |
| `port/owrt-test/logs/p134b-dmesg.txt` | `a821eaaf5af2851458c73f6b8e7003143acf2e38b7eff58be613fbd26886707d` | p134b 同状态基线 |
| `port/rdpa-core/rdp_subsystem/data_path_init.c` | `8d8f4c22e0afa116d3824fa4394b494d1b52f95c3f6c02789bf49405225cb147` | q268/q267/group8/DMA cfg |
| `port/rdpa-core/rdp_subsystem/XRDP_QM_AG.c` | `09f424bb87368531dba44e3409a744ff3ce7c242a88ca575454d93aaf9b00eee` | QM 字段文档 |
| `port/rdpa-core/rdp_subsystem/XRDP_AG.h` | `b755cab6522d7edf74466e3ef1301f8499ffb984acf1ba82edcd169672427776` | QM queue ctx / RNR 寄存器位域 |
| `port/rdpa-core/rdp_subsystem/XRDP_RNR_REGS_AG.c` | `fe4d1e5c165984154af55c45473674671651f0f1dd1baab4c819d0e8341a6c6d` | DMA/非法访问位域/文档 |
| `port/rdpa-core/rdp_subsystem/rdp_drv_rnr.c` | `283733cbd7d92eedde31c705673a28e51de02d400a8798194dea193f3a83e7c5` | RNR 驱动/context 写/UBUS decode |
| `port/rdpa-core/rdd/rdd_init.c` | `9ec483f4e45230be4f0a3c8867c43b428d3fbc354583b04a37b430a907effa08` | t13/t14 上下文预置 |
| `port/xrdp/gen-src/rdp_subsystem/runner_fw_1.c` | `222720bc494c8ea2d049a22dc2491cd10c770762377f80ebb1bf54683dc686d4` | image1 8192-word 固件 |
| `port/xrdp/gen-src/rdd/rdd_data_structures_auto.h` | `330bf6c16757b4dd7acbbca2bf877cdeefa2d37122c20f97a986d16f50c213ba` | PD/表结构 |
| `port/rdpa-core/rdp_subsystem/rdp_drv_shell.c` | `68ecea648dbcff94a6f86d1b31a8c11f09068cccba9213494dc0f86f5c0921dc` | trace/event/CS 解码 |

p136 使用的 probe ko：`xrdp_m3_probe.ko`（6,353,368 B，sha256 `abc5721e18a4f833ce25d3722622f20ef941189507048c5667c573230312c1bf`）；kernel/image `k618p134.elf`（sha256 `818dd74c9d9ac8cea454b6abe91d801be7f6293eca6e476fff5fd91640e961ff`）。注：当前工作区 `port/xrdp/xrdp_m3_probe_main.c` 已变为 `20f0c894…`（p136 时源码 sha 为 `d5573d1d…`），本报告引用 p136 时以 p136 的产物为准。

## 2. q267/q268 配置差异与 PD 字段

### 2.1 QM 队列上下文

- 字段位域（`port/rdpa-core/rdp_subsystem/XRDP_AG.h:1058-1081`）：`WRED_PROFILE` bits3..0，`COPY_DEC_PROFILE` bits6..4，`COPY_TO_DDR` bit7，`DDR_COPY_DISABLE` bit8，`AGGREGATION_DISABLE` bit9。
- 字段文档（`port/rdpa-core/rdp_subsystem/XRDP_QM_AG.c:4088-4160`）：`COPY_DEC_PROFILE` = 队列属于哪个 copy decision profile；`COPY_TO_DDR` = 该队列总是 copy 到 DDR；`DDR_COPY_DISABLE` = 该队列**从不 copy 到 DDR**；`AGGREGATION_DISABLE` = 不聚合 PD。
- 源码配置（`port/rdpa-core/rdp_subsystem/data_path_init.c:2085-2096`）：
  - q268 = `QM_QUEUE_CPU_RX_COPY_NORMAL`：`copy_dec_profile=QM_COPY_DEC_PROFILE_HIGH`、`wred_profile=QM_WRED_PROFILE_CPU_RX`、`ddr_copy_disable=QM_COPY_DEC_PROFILE_HIGH`（=1）。
  - q267 = `QM_QUEUE_CPU_RX_COPY_EXCLUSIVE`：沿用 `copy_dec_profile=HIGH`、`wred_profile=CPU_RX`、`copy_to_ddr=0`（generic 配置留下的初值）、`aggregation_disable=1`；仅把 `ddr_copy_disable` 清 0。
- 实测上下文（p136 dmesg:508-511 / 历史 p118/p134b 一致）：q268 raw `0x00000f1d`（wred=13、profile=1、copy_to_ddr=0、ddr_copy_disable=1、agg_disable=1）；q267 raw `0x00000e1d`（同值但 `ddr_copy_disable=0`）。**唯一差异就是 bit8。**
- Copy decision profile 阈值（`data_path_init.c:1978-1979`）：`LOW=(QM_COPY_DEC_MAX_QUEUE_OCCUPANCY=10240, psram_thr=0)`，`HIGH=(10240, psram_thr=1)`；文档（`XRDP_QM_AG.c:4613-4671`）说明 `PSRAM_THR` 选择 SBPM 给的 lower/higher PSRAM 阈值，超过阈值时包会被 copy 到 DDR。**这些逻辑在 QM copy machine 内部，发生在写 PDFIFO 之前。**
- 注意：`ddr_copy_disable=1` 只禁止 QM 把该队列包直接 copy 到 DDR；q268 因此需要后续 CPU_RX_COPY(t13) 处理 PSRAM 中的包。stock 同配置、q268 正常排空，所以该差异本身不足以解释 M3 停摆。

### 2.2 group8 与表/槽映射

- `data_path_init.c:2252-2262`（非 G9991）：group8 `start_queue=QM_QUEUE_CPU_RX_COPY_EXCLUSIVE(267)`、`end_queue=QM_QUEUE_CPU_RX_COPY_NORMAL(268)`、`pd_fifo_base=IMAGE_1_CPU_RX_COPY_PD_FIFO_TABLE_ADDRESS>>3`、`rnr_task=IMAGE_1_CPU_IF_1_CPU_RX_COPY_UPDATE_FIFO_THREAD_NUMBER(14)`、`upd_fifo_base=IMAGE_1_CPU_RX_COPY_UPDATE_FIFO_TABLE_ADDRESS>>3`、`pd_fifo_size=qm_pd_fifo_size_2`、`upd_fifo_size=qm_update_fifo_size_8`、`rnr_bb_id=get_runner_idx(cpu_rx_runner_image)`、`rnr_enable=1`。
- 一组 group8 的两个队列**共享** PDFIFO 表（4 槽×16B）：q267 占 `0x1480/0x1490`，q268 占 `0x14a0/0x14b0`。`rdd_init.c:1015-1017` 使能 q256/q267/q268。
- p136 的 `q268 pdfifo=0x901`：WR=1、RD=9（4-bit 环内 word 指针），`(1-9)&0xf=8 words = 2×16B entries` 满；`upd8=0xa05`：WR=5、RD=5（8 entries 环），表示 QM 写 5 次、t14 已读到 5。与两个残留 PD `valid=1` 一致。
- 对照：`copy_pd[0]/[1]`（q267 槽）全 0；`copy_pd[2]/[3]`（q268 槽）`valid=1`。

### 2.3 PD 字段（p136 冻结的两个 q268 PD）

结构 `RDD_PROCESSING_TX_DESCRIPTOR_DTS`：16B 大端（`port/xrdp/gen-src/rdd/rdd_data_structures_auto.h:278-386`；逻辑字 = `bswap32(raw)`）。p136 dmesg:493-496：

| 槽 | raw words（readl） | 逻辑解码 |
|---|---|---|
| `0x14a0` [2] | `00861085 3c404009 16000844 16004840` | valid=1, color=1, slq=272, flq=268, serial=37, bn_num=1, plen=60, tm1=1, tm0=1, abs=0, poff=0x12, bn0=0x16, lan=1, iport=2, union3=0x16 |
| `0x14b0` [3] | `00861085 3c400009 15000844 15004840` | 同上，serial=36，bn0=0x15，union3=0x15 |

- **[事实] 这些字段不是 M3 畸形数据。** stock p96b 中有效 q268 PD（`port/owrt-test/logs/p96b-stockprobe.raw:19-20`）raw 为 `00861085 4e404009 15000844 15004840` / `00861085 3c400009 14000844 14004840`，同样是 `slq=272`、`flq=268`、`plen=60`、`tm1=1/tm0=1`。`second_level_q=272` 是 stock 正常的固定硬件二级队列号，不是 QM_QUEUE 枚举值，也不是字段错位。
- **[事实] target_mem 语义**：`port/rdpa-core/rdp_subsystem/XRDP_QM_AG.c:3284` 明确 `target_mem=1 (located in PSRAM)`，`:3303` 明确 `target_mem=0 (located in DDR)`。两个 PD 的 `tm1=1` 且 `tm0=1`：当前 payload 与目标都在 PSRAM。
- **[事实] RNR DMA 地址计算**：`data_path_init.c:1204-1224` 配置 DDR base=0x380（`fpm` 物理基址>>20）、DDR buf_size=2048B；PSRAM base=0x826、PSRAM buf_size=`DMA_BUFSIZE_128=0`（128B，`port/rdp_common.h:75`）；`XRDP_RNR_REGS_AG.c:2397-2449` 文档说明 DDR/PSRAM 配置用于“DMA instruction addr_calc flag 置位时按 buffer number 计算地址”。按此计算：`bn0=0x15 → 0x82600A80`，`bn0=0x16 → 0x82600B00`。
- **[推断]** `bn_num=1` 表示一个 buffer number；若 t13 用 `target_mem_1=1` 选择 PSRAM DMA base，则这两个 PD 对应 PSRAM 低地址 2.6KB 附近；这不是越界地址。

## 3. t13 0xD94..0xE68 路径与 q267/q268 的关系

### 3.1 t13 的上下文与资源

- `port/rdpa-core/rdd/rdd_init.c:569-574`：`R16=0x0D94<<16`（入口标签，不是 MMIO/数据指针）、`R14=0x0400|(0x13D0<<16)`（`CPU_RX_SCRATCHPAD`/`CPU_RX_PSRAM_GET_NEXT_SCRATCHPAD`）、`R12=0`、`R11=0x1480|(0x13F0<<16)`（`CPU_RX_COPY_PD_FIFO`/`CPU_RX_COPY_DISPATCHER_CREDIT_TABLE`）。
- **[事实] t13 没有**：ring descriptor 地址、feed ring 地址、QM queue context 地址、host buffer 地址、ITR 地址。因此 t13 不可能直接读取 q267/q268 的 `ddr_copy_disable`/`copy_dec_profile` 来分支；它只能通过 PDFIFO 里的 PD 字段和共享表状态间接感受差异。
- 预 enable 实测（p116 `board-p116-load.txt:131-142`；p127 复测）：t13 raw w4=`8014f013`（logical 0x13F01480）、w5=0、w8=`0004d013`（logical 0x13D00400）、w10=`0000940d`（0x0D940000）；t14 w4=`c0160000`(0x16C0)、w5=`d9000000`(0xD9)、w10=`00005c0d`(0x0D5C0000)。
- **[事实/强证据] stock 的 E68 是正常每轮路径**：p135stock trace（32 条 = 8 个完整周期）每周期 `Scheduler: FW →(14 ticks) CS idle->active task13 PC 0x0D94`，随后 `Scheduler: DMA RD →(14 ticks) CS idle->active task13 PC 0x0E68`；p135stock trace2 满 buffer 为 32 周期（`D94`/`E68` 各 32 次，`FW`/`DMA RD` 各 32 次）。**证据文件 p135stock-trace-dmesg / trace2_log.csv。**
- **[推断] `0xE68` 不是分支/WAIT 目标**：t13 0xD94..0x113C 全部分支/WAIT 目标不含 0xE68，0xE68 只能顺序到达（0xE50→0xE58→0xE5C→0xE60→0xE64→0xE68）。它前面的 0xE54=`8294A020`、0xE68=`82852020` 与 t14/t2/t11 的 update 循环模板同族（`82..` 访问类，byte1 高 nibble 疑为基址寄存器；但无 RNR ISA 文档，不能断言精确地址）。E68 紧随 `DMA RD` 完成唤醒，强烈指示它是 DMA 读完成后的恢复点。

### 3.2 q267/q268 如何影响 t13（事实/推断分界）

| 差异项 | 生效位置 | 对 t13 的可能影响 | 级别 |
|---|---|---|---|
| `copy_dec_profile=HIGH`（q268） | QM copy decision | 决定何时把包 copy 到 DDR；只改变写入 PDFIFO 的 PD/包所在内存 | 事实（字段定义） |
| `ddr_copy_disable=1`（q268） | QM copy machine | 禁止 QM 直接 DDR copy，q268 包保留在 PSRAM，必须由 CPU_RX_COPY 处理 | 事实（文档）+ 推断（路径） |
| `target_mem_1/0=1` | PD 字段 | 选 PSRAM DMA 地址（0x826 + bn×128）而非 DDR（0x380 + bn×2048） | 推断（基于 RNR DMA 文档；PD 字段映射事实） |
| `bn0=0x15/0x16` | PD 字段 | PSRAM 读地址 0x82600A80/0x82600B00 | 推断 |
| `slq=272` | PD 字段 | 与 stock 相同，不构成异常 | 事实 |
| q267 自身 | 独立队列 | 无流量；p136 及历史 total=0、PDFIFO=0 | 事实 |

**核心判断**：q268 的配置差异不会直接让 t13 进入不同的代码分支；它最多改变 PD 的内存位置（PSRAM vs DDR）与进入 t13 的时机/批次。stock 用**相同 q268 配置、相同 PD 字段**可以排空，所以不是 q268 profile 配置写错，而是 M3 环境下的运行时状态/时序问题（DMA/PSRAM 访问、t14 唤醒、或某个表/队列状态）。

## 4. p136 停摆时序与最可能停点

### 4.1 实测时间线（p136）

- t=172.986898：post-enable hook（`rdp_block_enable rc=0`）；t=172.993221 ARM early trace（mode=1 single task=13，wakeup_log=1，wrap=1）；t=173.053 ARMED；t=173.442 stage3 complete；t=175.024 RX ready+LPORT。
- t=179.019/179.170：仅两个 IPv6 mcast 进入 ring3（RX#1/#2）；host ARP 33 个请求，0 reply；ARP 帧确实进入 q268（q268 total 0→169/179）。
- t=190.38–190.60：early trace dump（12 条非 FF，116 条 FF）；t=192.58–193.52 diag：q268 PDFIFO=`0x901`（WR1/RD9，2 槽满）、upd8=`0xa05`（WR5/RD5）、`copy_pd[2]/[3]` valid=1（serial37/36）；DQM tokens=291、pushed=174、popped=7、queued=167；q268 `total=169/17990`、`dqm_valid=167/17870`、`drop=0/0`、`not_empty=1`、`pop_ready=1`；t=193.01 pushed=184、popped=7、queued=177。
- post-lport 时（t=175.07）q268 PDFIFO=0、upd8=0、DQM pushed=0/popped=0；说明残留 2 PD 与 5 次 DQM pop 都发生在本次 burst 期间。

### 4.2 trace 序列

p136 12 条 trace（`p136-trace-raw.txt`）：

| # | 原始事件 | 解码 |
|---|---|---|
| 0 | ev3 acc=0x2（FW），ts3179 | scheduler FW |
| 1 | ev1 task13 PC 0xD94，ts3193 | CS t13 恢复 |
| 2 | ev3 acc=0x400（DMA RD），ts3472 | scheduler DMA RD |
| 3 | ev1 task13 PC 0xE68，ts3486 | CS t13 恢复（DMA 后） |
| 4-7 | 同上序列（FW→D94→DMA RD→E68），ts 2061/2075/2362/2376 (mod 4096) | 第 2 个完整周期 |
| 8-9 | FW→D94，ts3101/3115 | 第 3 次进入 D94 |
| 10-11 | FW→FW，ts3725、83(+4096) | 之后仅 FW，无 DMA RD/无 CS |

- 固定调度延迟：FW→D94 和 DMA RD→E68 均 14 ticks（448ns）；D94→DMA RD 279/287 ticks、D94→E68 293/301 ticks，与 p134b 291/293 ticks、stock 330–334 ticks 同量级（不同 run/负载）。
- 两次完整周期后，第 3 次 D94 之后没有第 3 次 DMA RD 完成事件，也没有第 3 次 E68；#10/#11 是 FW 事件但 t13 没有 CS。

### 4.3 计数与 5 次更新的关系

- **[事实] DQM popped=7，PDFIFO 剩 2 个 VALID，因此有 5 个 PD 已离开 PDFIFO。** t14 update FIFO WR=5/RD=5，说明 QM 写了 5 条 update entry、t14 均消费；5 条 update 与 5 个离开 PDFIFO 的 PD 数量一致。
- **[事实] trace 只记录 3 次 D94 和 2 次 E68。** 因而不能把“CS 事件数”直接当作“PD 完成数”。可能解释：
  - (a) 一次 CS 激活内 t13 循环处理多个 PDFIFO PD（比如从 E68 恢复后继续消费，不需要每次重新调度）；DMA RD 只在这 5 个中的前 2 个上真正睡眠等待/完成；
  - (b) 部分 PD 处理不经过 `DMA RD`（例如目标在 DDR 的 PD 走不同复制路径，或 chain/聚合路径）；
  - 无论 (a)/(b)，**不能由 trace 断言 t13 只处理了 2 个 PD**；同样，不能由“5 次 FW”断言 5 个 PD 各对应一个完整 D94→E68 周期。
- **[待证]** 需记录每个离开 PDFIFO 的 PD 的 `target_mem_*`/`bn0`/`serial`（例如在 probe 中加只读快照或通过 p137 更细粒度采样）才能把 5 个 PD 与 2 次 DMA RD 一一对应。

### 4.4 最可能停点（按概率排序）

**P0（最高）：t13 卡在等待一次未完成的 PSRAM DMA 读（DMA RD）。**
- 支撑：stock 正常 trace 中每轮 D94 后必有一次 DMA RD（间隔约 280–330 ticks），E68 是 DMA RD 完成唤醒后的恢复点；p136 第 3 次 D94 后没有 DMA RD 完成、没有 E68、之后只有 FW 且无 CS。
- 物理地址线索：若第 3 个待处理 PD 的 `target_mem_1=1`，则 DMA 读目标为 PSRAM `0x82600000 + bn×128`（残留 PD bn=0x15/0x16 → `0x82600A80/0x82600B00`）；`RNR_REGS_CFG_PSRAM_CFG` 的 DMA base=0x826/buf_size=128 来自 `data_path_init.c:1218-1222`（probe 与 stock 同一函数）。
- 反向证据/疑点：p136 时 `rnr[1] gctl=0x01ffe701`，bit1 `DMA_ILLEGAL_STATUS=0`（文档说非法 DMA 访问 >16 cycles 会置 sticky bit）。若读请求真的挂死，该位是否应置位取决于硬件语义（是总线错误还是响应超时），需 p137 在停摆后读 `driver/rnr_regs get cfg_dma_illegal RNR_1`/gctl 并对照 stock。不能仅凭 bit1=0 排除 P0。
- 可能触发条件：PSRAM 时钟/电源/UBUS decode 配置、DMA 目标 buffer 落在未初始化/越界/别名区域、或之前成功的是 DDR 目标而首次 PSRAM 目标读挂起（**需证**：p136 未记录前 2 个已处理 PD 的 `target_mem`/`bn`）。

**P1：t13 处理完当前批次后停在 blockA/blockB/主循环内部 WAIT。**
- 位置：`0x1064`（blockA 轮询入口，失败路径 `0x1080 WAIT→0x1064`）、`0x10D8`（blockB 轮询入口，`0x10F4 WAIT→0x10D8`）、`0x110C WAIT→0xD94`（主循环等待）。这些 WAIT 会让 t13 回到空闲；若无新的合适事件，scheduler 可能记录 FW 但不产生 t13 CS。
- 支撑：t13 在 5 个 PD 离开 PDFIFO 后可能已消费完当前批次，然后进入轮询等待下一个 update/credit 条件；此时 q268 的 2 个 pending PD 仍在 PDFIFO，但 QM 不会再次唤醒 t13（PDFIFO 已满，且 QM update 只在新写入时触发）。
- 与 P0 区分：P1 的 PC 应在 `0x1064/0x10D8/0xD94` 这些 WAIT 目标；P0 的 PC 应在 `0xE68` 或 DMA 指令附近。p136 未取得 t13 的真实停住 PC（`cfg_pc_sts` 在 idle=1 时是噪声，不可用）；p137 需靠 scheduler trace/更细事件或 stall counter 区分。

**P2（低）：q268 特有字段（HIGH profile / ddr_copy_disable）导致 QM/RNR 行为不同。**
- 现有证据**不支持**该假设为主因：q268 与 stock 用同一配置、同一 PD 字段（含 slq=272、tm1/tm0=1），stock 可排空；q267 无流量；t13 代码无 q268 专用分支。仍需 p137 用“把 q268 临时改成 `ddr_copy_disable=0`/其余不变”的 A/B 对照（风险：改 QM 队列上下文，仅作为最后手段、需确认不影响其他路径）来彻底排除。

### 4.5 为什么后续 FW 不产生 t13 的 CS

- **[事实]** p136 trace #10/#11 是 scheduler FW 事件，之后直到 dump 没有 t13 的 CS（CS 只在任务 idle→active 或 active→active 时产生）。
- **[推断]** 两种可能：
  1. **t13 正阻塞在不可被普通 FW 唤醒的硬件/内存等待**（如 P0 的 DMA RD 未完成）。此时 scheduler 可能仍记录其他任务或广播的 FW 事件，但 t13 无法被调度，故无 CS。
  2. **#10/#11 的 FW 事件并非发给 t13**（single-task 模式的 wakeup_log 仍可能记录其他唤醒事件）；t13 实际处于 idle，等待的事件（DMA RD 或 update FIFO 写）没有发生。p136 single-task trace 只过滤 CS 事件到 task13，不保证 scheduler 事件全是 task13 的唤醒源。
- **[待证]** 用 p135stock 同款 `trace_config` 在 probe 上抓 task14 trace + `wakeup_log=1`，或修正 probe decoder 打印 ev3 的 `acc` 字段与 `INCOMING_TASK_NUM`，可区分 FW 目标；若 FW 的 acc=2 是发给 task13 而 CS 不出现，则更支持 P0（任务被硬件 wait 挂住）。

## 5. p137 最小可验证实验/探针建议

### 5.0 只读优先（不改 ko，现有 probe 参数/日志）

1. **P137-A（最高信息量）**：沿用 p136 insmod 参数（early_trace=1, mode=1, task=13, wakeup_log=1, wrap=1），但把 `early_trace_task=14` 另跑一次，抓 t14 的 update 处理 trace；同时在 ARP burst 前后以 100ms 采样 `q268 DQM pushed/popped`、`q268 PDFIFO wr/rd`、`upd8 wr/rd`、`VIQ28 credit`、RNR1 `gctl`/`cfg_pc_sts`/`cfg_profiling_sts`。目的：确认 t13 停后 t14 是否仍响应 update、以及 q268 是否不再有新 update。
2. **P137-B（确认 DMA 完成缺失）**：用现有 diag/sysfs 在停摆后读：`q268 PDFIFO 4 槽 raw`、`q267/q268 QM total/dqm/drop`、`DQM tokens/pushed/popped/queued`、`RNR1 gctl`（bit1 DMA_ILLEGAL）、RNR1 `cfg_stall_cnt1/2`、`cfg_idle_cnt1`、`cfg_jmp_cnt`、`cfg_pc_sts`、`cfg_profiling_sts`、SBPM `GET_NEXT(+0x24)`/`GET_NEXT_RPLY(+0x28)`/`ISR(+0x200)`。已有日志显示 probe 的 stall counters 恒 0（p119/p133），因此该组值是“有增量为佐证、全 0 不能反证”。
3. **P137-C（流量/批次扫描）**：把 ARP 次数从当前 24 降到 1/2/3/4（或只发 1 个 ARP 后等待 5s 再 dump trace），观察：t13 是否仍出现 D94→DMA RD→E68；第几个 PD 后停；`q268 pushed/popped` 与 PDFIFO 槽变化。用于判断是“首批固定 2 个后停”还是“按流量递增到某阈值停”，以及把 5 个离开 PDFIFO 的 PD 与 trace 对应起来。
4. **P137-D（对照 stock）**：同流量在 stock 全量栈上读 q268 `PDFIFO/upd8/DQM` 与 `copy_pd[0..3]`（已知 stock 正常），确认 stock 的 PD 字段（tm1/tm0/bn0/serial）序列；尤其确认 stock 前几个 PD 是否与 M3 残留 PD 同 `bn` 范围与 `tm1` 模式。可在 p135stock 框架下完成。

### 5.1 最小 probe 只读 patch（如 P137-A/B 现有输出不够）

- 在 `xrdp_m3_diag_dump()`/sysfs 现有只读诊断里增加（**只读，不写寄存器**）：
  - dump `RNR1` `CFG_DDR_CFG`/`CFG_PSRAM_CFG`（base/buf_size/static_offset）与 `gctl` bit1，核对 probe 运行时 DMA 配置是否与 stock（0x380/buf4、0x826/buf0）一致；
  - dump SBPM `GET_NEXT`/`GET_NEXT_RPLY`/`ISR`（source `XRDP_SBPM_AG.c` 偏移；或通过 RU block 偏移读取）与 `PSRAM_GET_NEXT` scratch 0x13d0；
  - dump `q267` 与 `q268` 的 QM total/dqm/PDFIFO 指针与 4 个 PD 槽 raw（逐次快照），以及 `upd8` 8 entries；
  - 在 N=1/2/3 ARP 模式下，每次 burst 后自动打印上述快照 + early trace，以确定第 1/2 个 PD 与 DMA RD 的对应。
- 若需更直接判因，可加一个 **sysfs 只读**开关输出早期 trace buffer + `trace_wp` + RNR1 `pc_sts/prof_sts`（probe 已有类似 dump，新增只需核对字段/不重复触发 diag4s 大打印）。

### 5.2 不建议/高风险操作（p137 禁止或最后手段）

- 禁止用物理地址 `misc mr/mw`（已知 external abort/panic）；只允许 `sramr` 或已知 kernel VA（且 p137 不推荐 `mw`）。
- 不建议写 `0x13f0/0x13f4/0x13f8`、`0x13d0`、`0x400`、`0x1480/0x14a0` 表；p87/p133 已证明 poke credit/表无效。
- 不建议 bkpt/停核读 context（post-enable CNTXT 读 pattern，见 `rnr-context.md`）。
- 改 QM queue context `ddr_copy_disable` 属于写硬件配置，只在 P0/P1 都无进展且能精确回滚时考虑；优先用只读/参数实验。

## 6. 明确结论（给 lead）

1. **q267 不是前两个包的来源**：q267 所有实测 `total/dqm/drop/PDFIFO=0`；前 2 次完整 D94→E68 周期来自 q268 的流量（或与 q268 同组的其它 PD），不是 q267 EXCLUSIVE。
2. **q268/q267 唯一配置差别 `ddr_copy_disable` 不直接进入 t13 代码**；t13 没有 queue context 指针，只通过 PDFIFO PD 字段（target_mem、buffer number 等）间接受到影响。
3. **残留 PD（serial37/36, plen60, tm1=1, tm0=1, slq272, bn0=0x16/0x15）在 stock 中同样有效且能正常处理**；所以不是 PD 字段非法/布局错误。
4. **t13 第 3 次 D94 后最可能卡在未完成的 PSRAM DMA RD（0xE68 附近恢复点）**；其次是在 blockA 0x1064/blockB 0x10D8/主 0x110C 的 WAIT。后续 FW 无 t13 CS 可用“t13 正卡硬件等待”或“FW 事件非 t13 唤醒”解释。
5. **p136 计数（popped=7、PDFIFO 2、update 5/5）说明已有 5 个 PD 离开 PDFIFO，而 trace 只有 2 次 DMA RD 完成**；二者不是 1:1，需 p137 以更细 trace/快照/clarify batch 循环来闭合。

## 7. 未决问题

- t13 停住瞬间的真实 PC 无法用 `cfg_pc_sts`（idle=1 时低 13 位噪声）确认；需 trace / 修正 decoder / stall counter 增量。
- 前 2 个已处理 PD 的 `target_mem`/`bn` 未记录；若后续证明它们为 `target_mem=0`（DDR）而残留 2 个为 `target_mem=1`（PSRAM），则“首次 PSRAM DMA 读挂起”将上升为强假设。
- `gctl.DMA_ILLEGAL_STATUS` 精确语义（>16 cycles 是响应超时还是总线非法地址）需查 RNR 文档/实测；bit1=0 暂不能排除 P0。
- stock 是否在 q268 配置/初始化中有 probe 缺失的某项（现有 `t13-host-gap.md`/`rnr-context.md` 结论为无直接表初值/专用 host 动作；建议 p137 对照 RNR DMA cfg/SBPM/UBUS decode 实测值）。


## 8. 追加：p140 闭环验证（task-115，2026-12-26 15:48）

- 产物与证据：`port/owrt-test/k618p140.elf` sha256 `e7ff4c9101fbfb59fd3f7bf6bdac484f9e69b9b3f8fef0ceb15eb2ca98be16d2`；`port/xrdp/xrdp_m3_probe.ko` sha256 `6043cb92a2bbbab20e9051be8dfa23c9afb09427472f02154f884fd788688395`；`port/owrt-test/logs/p140-dmesg.txt` sha256 `5f2e03368eb6c2c8d70c64b5858de41abdddb2c9a9eeb1bc3f912b7410b83240`；`p140-summary.txt` sha256 `a5de4a283b2af08a408dc5a790d3b36eb1ac713dc8d305c695468d9959bbf3a5`；`p140-insmod-console.txt` sha256 `3daf808afaa4bb3a5f54cf4facec7fe5823f6b1e39f20758da3decedbbc5f634`；`p140-cap-report.txt` sha256 `de570a7ebd836a15f16954dd2af0779a2cd114bccb99bcdcdc2f67e1f412f076`。
- 根因与修复（事实）：p140 在 stage3 的 `xrdp_power_reset()` 之后、`remap_ru_blocks_m2()`/`data_path_init()` 之前重调 `bcm_ubus_config()`（`port/xrdp/xrdp_m3_probe_main.c:8414-8456`）。复位后 pre-ubus-reconfig（t=418.209..418.269s）RQ0..3 `0x610..0x627` 全 0、`stock_match=0`；restore 后 post-ubus-reconfig（t=418.299..418.359s）四 RQ `win0=00000000/00000000/000a1e02`、`win1=00380000/00380000/00021b02`、`stock_match=1`，并保持至 stage3-complete（`p140-dmesg.txt:109-119,149,223,265`；`p140-insmod-console.txt:111-119`）。即 `xrdp_power_reset()` 的 SR 软复位清除了 RQ master decode windows，D3 DMA RD 无 UBUS 译码。
- q268/队列行为（p140 实测，与 p136/p137/p138 停摆态相反）：
  - post-lport：`q268 pdfifo=0x00000909`（wr=rd=9，ptr_delta_words=0）、`q256=0x808`、`upd8=0x603`（wr=rd=3）、DQM `pushed=21 popped=21 queued=0`、VIQ28 credit=20、copy_pd[2]/[3] valid=0（`p140-dmesg.txt:482-486`）。
  - p139_dump t=447.594s：`qok=1 q268=0x00000101 pend=0 qdqm=0`；四只 EC FIFO 全空（psram push=pop=0；ddr_hdr push=pop=0 used=0；ddr_data wr=167 rd=167 used=0；`p140-dmesg.txt:4,40-41`）。
  - live timer t=447.975s：DQM `pushed=443 popped=443 queued=0 tokens=292`，q268 head/tail rc=-8/-8；VIQ28 credit=418，RNR1 `0x13f4` swab32=418、`0x13f8` low16=402 与 `(418-16)&0xfff=402` match=1（`p140-dmesg.txt:95` 及 p140-summary）。
  - 业务面：RX#32/64（ring3 trap）、ARP Reply/ICMP Reply、tx_test 8/8、总 tx 12/12（8 tx_test + 2 ARP reply + 2 ICMP reply），host pktmon 捕获 2 ARP Reply + 2 ICMP Reply + 8/8 board ARP Request 正常应答（`p140-cap-report.txt`）。
- early trace：128 槽满（回绕）为 32 个连续周期 `FW pc=0x8 acc=0x2 → t13 pc=0xd94 acc=0x365 → ev3 pc=0x1000 acc=0x400(DMA RD) → t13 pc=0xe68 acc=0x39a`，D94/E68/DMA RD/FW 各 32 条（`p140-dmesg.txt:265-394`）。
- 对本报告 §6 的闭合：
  1. q268 停摆不是 q267、PD 字段、queue context 或 host 表初值问题，而是 t13 的 D3 DMA RD 因 RQ0..3 decode windows 被 SR 清零而无法译码，属下游/总线根因；§6 的“PD 合法、q267 无关”仍成立。
  2. 原“最可能停点=第 3 次 D94 后 PSRAM/DDR DMA RD 未完成（E68 附近）”方向正确，p140 闭环将其精确化为“D3 DMA RD 无 UBUS 译码”，而不是 RNR 硬件/PSRAM FIFO 故障。
  3. p138 中“前 2 次 DMA RD 完成、第 3 次失败”的时序细节仍未单独拆解；不影响根因与修复结论。
  4. 修复后队列与业务面恢复，故 §5 中的 p137 只读补采与 EC FIFO soft reset 等后续实验可降级为历史记录，无需再执行。


## 9. 追加：p141 A/B 对照（skip_ubus_reconfig=1，2026-12-26 16:10）

- 证据：同 p140 镜像/模块（`k618p140.elf` sha `e7ff4c91…`、`xrdp_m3_probe.ko` sha `6043cb92…`）；p141 仅设 `skip_ubus_reconfig=1`（`p141-summary.txt` sha `e9c130504c6bdc97e0fea7dc5f794cefff87b074ea18087e3cff0a8e7df1cd0b`；`p141-insmod-console.txt` sha `a242c4c46b08b82fe9eab8c766cbd8b57f9cef5eef61a0e4790dc935c46ac320`；`p141-dmesg.txt` sha `c83fbb8f41b545fe552f7acdf472977304b6aa51855ec5e70011acd3c5851486`；`p141-cap-report.txt` sha `63431ad05683269ee8d4cedc48cbea358ae0959146c9089b0359b5e6401c2f8a`）。
- 复位后不恢复窗口（事实）：stage3-entry `stock_match=1`；`xrdp_power_reset()` 后至 stage3-complete，RQ0..3 `0x610..0x62f` 全程保持 0（`stock_match=0`；RQ0 `0x600..0x60f=00000004 00000000 deafdeaf deafdeaf`）；data_path_init rc=0、LPORT rc=0。
- q268 精确复现旧停摆（t=236.153..238.501）：`q268 pdfifo=0x00000008`（wr=8/rd=0，delta_words=8，pd_slots_hint=2）、q256 `0x808`、`upd8=0x00000c06`（wr=rd=6）；DQM global `tokens=0x123 pushed=205 popped=8 queued=197`（popped 恒 8 冻结）；qm valid `q268 total=199 dqm_valid=197`，q267=0；copy_pd[0]/[1] empty，`copy_pd[2] raw=00861085 3c404009 16000844 16004840 valid=1 serial=37 plen=60 iport=2 bn0=0x16`、`copy_pd[3] raw=00861085 3c408009 17000844 17004840 valid=1 serial=38 plen=60 iport=2 bn0=0x17`，`nonempty=2/4`；host pktmon `board_reply_to_host=0 board_icmp_reply=0 board_req_any=0`（本 run `tx_auto_reply=0`、`tx_test=0`，RX# 仅 2 个 bring-up IPv6 组播）。
- early trace：128 槽 `examined=128 printed=6 ff=122`，6 条全为 task13 ev=1：**4×D94（acc=0x365）+ 2×E68（acc=0x39a）**；本 run `wakeup_log=0` 抑制 scheduler ev3（故看不到 DMA RD acc=0x400 属预期，不能单独据此断定事件未发生），主证为 q268 `0x8`、DQM `205/8`、`copy_pd[2]/[3] valid=1` 与 host 0 回复。
- 与 p140 对照：p140（恢复窗口）`pdfifo=0x909 wr=rd=9`、DQM 443/443、copy_pd valid=0、32 周期 `D94→DMA RD→E68`、host 2 ARP Reply + 2 ICMP Reply + 8/8 请求应答；p141 仅把 `skip_ubus_reconfig` 置 1 就逐项退回旧停摆态。必要/充分 A/B 成立，进一步确证本报告 §6/§8 的 q268 停摆根因是 D3 DMA RD 无 RQ UBUS 译码，而非 q267/PD 字段/host 表初值。

