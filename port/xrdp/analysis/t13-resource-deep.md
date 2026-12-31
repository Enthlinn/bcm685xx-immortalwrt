# t13/t14 资源依赖深度分析：q268 CPU_RX_COPY 为何停在 0x1064/0x10D8（M7）

日期：2026-12-25（CST） 范围：离线源码 + p112/p118/p119/p126/p129b 既有日志与寄存器快照；未改 probe/ko，未占板。
证据基线：p129b 日志 `port/owrt-test/logs/p129b-insmod-console.txt`（sha256 `412ddd8307777ed6…`，p130 运行）；stock 对照来自 p112 同硬件完整 vendor rdpa 栈日志。
说明：RNR/ACE ISA 无官方文档，固件指令语义在本文均明确标注为推断；未经实测的修复均只作为实验建议。

## 1. 结论摘要

1. **q268 冻结点已可定位于 image1 t13 未消费 PDFIFO 中的 PD**：p129b 冻结态 `copy_pd[2]/[3]` 两槽 `VALID=1`（raw `00861085 4e40800b 17000844 17004840` / `00861085 3c40400b 16000844 16004840`，`first_level_q=268`、`serial=46/45`、`plen=78/60`、`target_mem_0/1=1`、`abs=0`，日志 `:4566-4569`），且 `q268 PDFIFO_PTR raw=0x109`（WR=9/RD=1）、`upd8 raw=0xe07`（WR=7/RD=7，t14 已读清）、`VIQ28 credit=20`（`:669`, `:1023.455`）。同一位置的 stock 在流量后把 `copy_pd` 首字清成 `0x00000000`、后三字保留上一 PD 内容（`p112-stock-img1-0x1400.txt:20-21`、`p112-stock-scan-pre.txt:49`），说明固件的“消费完成”动作是**清 valid 位**；probe 两槽 valid 仍在 = t13 没有完成这两个 PD 的消费。
2. **t14/update FIFO 链路是通的、不是首卡**：p117→p118→p129b 的 `UPDATE_FIFO_PTR` 多次采样均 WR==RD（`0x402`, `0xc06`, `0xe07`），而 `RNR_MEM 0x16c0..0x16df` 条目为 0（p129b `:523` `t14_cpu_rx_copy_update_fifo raw e0..7=全0`）——QM 写完 update FIFO 后已由 t14 读走并清 valid；p112 下 stock `copy_upd` 同样全 0。因而问题不在“QM 没写 update”或“t14 没醒”。
3. **t13 的结构是两段闸门轮询（固件推断）**：入口 `0xD94`，成功处理路径在 `0x1064`（blockA）后 `0x108C..0x10D4`，再落到 `0x10D8`（blockB），blockB 成功回 `0x1100→0xD94`；任一条件未满足分别 `WAIT` 在 `0x1080`（回到 `0x1064`）和 `0x10F4`（回到 `0x10D8`），低 nibble=7 表示事件类 wait（`port/rdpa-core/rdp_subsystem/runner_fw_1.c`；结构解码沿用 `t13-wait-decode.md` 方法）。**t13 卡在哪个闸门无法只靠现有静态证据区分**。
4. **t13 可访问的数据对象被上下文严格限定**：t13 context（p129b `:139-144`，与 p116/p126 一致）为 `R11=0x13F01480`（高16=0x13F0 dispatcher credit 表，低16=0x1480 PD FIFO）、`R14=0x13D00400`（高16=0x13D0 PSRAM_GET_NEXT scratchpad，低16=0x0400 CPU_RX scratchpad）、`R12=0`、`R16=0x0D940000`（高16=入口 `0xD94`）；t13 固件区的立即数仅有 `0x001B/0x1000/0x0400/0x1678/0x0080/0x0712/0x002E/0x0100` 等（`runner_fw_1.c` t13 区 `0xD94..0x1110`），**没有 0x15e0/0x3000（feed/ring 描述符）、没有 0x1540/0x16c0（update FIFO）、也没有 0x13C8/0x1470 等 ring/recycle 表字面量**。因此 t13 冻结所需的直接资源只可能落在以下集合：0x13F0 credit、0x1480 PD FIFO、0x13D0 get-next scratch、0x0400 scratch、0x1678 local scratch，外加固件内部状态/事件。
5. **已排除的常见假设**（逐项见 §2）：QM group8/DQM/QM ctx/VIQ28 配置、PSRAM clock gate、RNR DDR/PSRAM DMA cfg、host feed ring 初始化、host recycle rings/ring3/4、TX_FLOW、CPU reason→TC→RXQ/vport 表。以上或与 stock 同值，或已实测生效/非 t13 指针可达。
6. **当前最可能（仍待区分）的两类原因**：
   - **P0-A：t13 在 blockA/B 等一个“数据面资源事件”**，最可能是 **PSRAM_GET_NEXT 结果/PSRAM 缓冲可用**（0x13D0/0x0400，联动 0x1678）或 **BBH/dispatcher 对 q268 COPY PD 的 coherency/credit 放行**（0x13F0 与 VIQ28）；若是前者，属于 host 初始化/硬件配置遗漏；若是后者，需查 BBH RX/PSRAM 侧而非 host 表。
   - **P0-B：t13 其实已经跑到某条依赖 T13 内核资源（PSRAM/DMA）的指令上停住**，事件 trace 全 FF 是因为没有任务切换事件，不等于 t13 在 WAIT（`t13` 单任务 trace `total_cnt=0` 在 stock/p100 有正常事件时也会出现，见 §5）。现有 trace 无法把“停在 WAIT”与“停在单条访存”区分开。
   - 需要一次“冻结窗口内 t13 的 PC/trace + 0x13F0/0x13D0/0x0400 同步快照”才能二选一（§7/§8）。

## 2. 已排除项与证据

### 2.1 QM group8 / DQM q268 / QM ctx 静态配置一致
- group8（starts 267/268，end 268，`pd_fifo_base=0x1480>>3=0x290`，`upd_fifo_base=0x16c0>>3=0x2d8`，`pd_fifo_size=qm_pd_fifo_size_2=0`=2 entries，`upd_fifo_size=qm_update_fifo_size_8=0`=8 entries，`rnr_task=14`，`bb=1`，enable=1）：`port/rdpa-core/rdp_subsystem/data_path_init.c:2234-2264`（非 G9991 分支）；probe p129b live grp4 对照见 `p129b-insmod-console.txt:823`（q257；grp5/group8 未打印 raw）；q268 指针 `PDFIFO_PTR raw=0x109`、`UPDATE raw=0xe07`。
- q268 QM ctx raw=0x00000f1d（wred=13, copy_ddr=0, ddr_copy_dis=1, agg=1, fpm_ug=3）在 stock 日志多次出现（`p102b-idle1-raw.txt:19`、`p104-A-before.txt:81` 等），probe 一致（`p101-m3-start.txt:840`）；q268 DQM `size=0x00400003/cfga=0x00606480/cfgb=0x80000000` stock/probe 相同（`oracle-peek2.txt:13`、p129b `:386-423`）。
- 结论：q268 的 QM 侧配置不是差异项；PDFIFO 满后 QM 停止 pop 是结果，不是原因。剩余两个槽 valid=1 才是源头。

### 2.2 VIQ28 / dispatcher credit 配置一致，但运行期 credit 值不能单独定因
- VIQ28 target `(0x13F0>>3)|(13<<12)=0xD27E`，guaranteed=16、common_max=689、coherency_en=0（`data_path_init.c:1545-1548`）；probe p129b 回读 `lim raw=0x014042b1`（credit=20, cmn=689, grntd=16）、`crdt raw=0xd27e0001`（`p129b-insmod-console.txt:370`、`:671`），与 stock `p112` 相同。
- 0x13F0/4/8 是 VIQ28 credit 的**镜像**；p87 曾用 peek 写 0x13F0 附近无效果（`p87poke-summary.txt`）；stock 在低 credit（如 6/20）时仍正常；probe `0x13F4` 冻结为 20（大端），stock 流量时 746→808。**credit 不增长是 t13 不消费的结果**（无消费→dispatcher 不回收/不回补），不是已证的因。
- dispatcher group 配置非 CFE 路径由 `data_path_init.c:1557-1603` 产生（group0 mask 含 BBH RX 0..8 + CPU_TX_FORWARD；group1 = PON）；VIQ28 不在 group queues_mask，仅通过 `QUEUE_MAPPING_CRDT_CFG` 直发 RNR credit（`XRDP_DSPTCHR_AG.c:1018-1060, 1131-1147`）。p129b `dis group[0] qmask=0x001001ff, group[1]=0x00020000`，与源码一致。

### 2.3 PSRAM clock gate / RNR DMA cfg / TX 路径
- PSRAM `0x8268000c` 预为 0，probe 写 0xc801 后回读 0xc801（bypass=1,timer=200），与 stock `system_attr_clock_gate_write` 的 `drv_psram_config_clock_autogate` 等价（`port/rdpa-core/rdpa/rdpa_system_ex.c:78-100`，`rdp_drv_psram.c:32-42`；`p129b-insmod-console.txt:160,194,209,371,672`）。`+0x80000` 读 0 是 CPU 数据窗口镜像，不能据此判 PSRAM 控制器异常（`port/xrdp/analysis/clkgate-ag-addresses.md`）。
- RNR core1 `+0x40 DDR_CFG=0x00400380`、`+0x44 PSRAM_CFG=0x00000826`，stock/probe 完全一致（`p112-stock-rnr1-regs.txt:14` vs `p112-probe-rnr1-regs.txt:14`；`XRDP_RNR_REGS_AG.c` DMA_CFG 字段）。
- TX 侧已由 `rdd_tx_flow_enable` 修复（`xrdp_m3_probe_main.c` `xrdp_m3_tx_setup`，report `tx-ds-audit.md`）；p129b 8 帧 TX 后 `bbh_tx[1] ddrpd=ddrpkt=8`（`:413`），不涉及 q268 RX copy。

### 2.4 host feed ring / recycle ring / ring34
- feed ring 初始“满”（`rdp_cpu_ring_inline.h:545-650` 预分配 `entries-1` 个 buffer，写索引=entries-1），因此 `rdp_cpu_fill_feed_ring` 前 333 次 short 是正常的；stage3 `fill calls=334 filled=1`（`p129b-insmod-console.txt:668`）证明 host 环被消费后可以补充，BPM/`gbpm_*` 正常（probe Makefile 链接 `bdmf/system/linux/ce`，`port/xrdp/Makefile:44-46`，非 cm 的 stub 实现）。
- p116/p118/p119/p129b 都已开 `recycle_rings=1`/ring17/18/ring34 且 t13 仍冻结；p129b `rec17/18 freed=0/0` 只是没有包进入回收路径。**host 消费闭环不是 t13 的直接首卡**（t13 尚未把任何 q268 PD 交给 host 侧）。

### 2.5 CPU reason→TC/TC→RXQ/vport→CPU_OBJ 表
- probe `xrdp_m3_init_tables`（`xrdp_m3_probe_main.c`，函数名锚定）显式写 reason_to_tc、tc/exc_to_rxq、vport_to_cpu_obj；p129b diag `:1022.293-494` 可见表非零（与 stock p112 值不同但均有效）。这些表在 image1 但 **不在 t13 上下文指针内**，也不会造成 t13 不消费 PDFIFO；仅在 t1 的 CPU delivery 阶段相关，列为次要差异。

## 3. t13/t14 固件控制流与上下文（源码/固件证据）

### 3.1 上下文与寄存器（p129b 真值）
- 真实 context 只在 `RNR_REGS.GLOBAL_CTRL.EN=0` 时可读；enable 后回读是固定 pattern（`rnr-context.md`；`XRDP_RNR_REGS_AG.c:34-49`）。p129b `:139-149`：
  - t13：`w4(R11)=0x13f01480`、`w5(R12)=0`、`w8(R14)=0x13d00400`、`w10(R16)=0x0d940000`；
  - t14：`w4(R11)=0x000016c0`、`w5(R12)=0x000000d9`、`w8(R14)=0`、`w10(R16)=0x0d5c0000`。
- 生成代码 `port/rdpa-core/rdd/rdd_init.c:499-580`（image1 context set）：t13 R11=RDD_CPU_RX_COPY_PD_FIFO_TABLE(0x1480)|CREDIT_TABLE(0x13F0)<<16、R14=SCRATCHPAD(0x400)|PSRAM_GET_NEXT_SCRATCHPAD(0x13D0)<<16、R12=0、R16=cpu_rx_copy_wakeup_request_label<<16；t14 R11=COPY_UPDATE_FIFO(0x16C0)、R12=`((13<<4)+9)=0xD9`（唤醒 t13 的编码）、R14=0、R16=label<<16。
- `0x13D0` 表名 `RDD_CPU_RX_PSRAM_GET_NEXT_SCRATCHPAD`（4×4B）、`0x0400` `CPU_RX_SCRATCHPAD`（0x200B）、`0x1678` `COPY_LOCAL_SCRATCH`（8B）见 `rdd_runner_defs_auto.h:300-515`；这些均无 host 写入者（`t13-wait-host-side.md`）。

### 3.2 t13 固件（byte 地址；`runner_fw_1.c` 数组 index=byte/4）
- 入口 `0xD94`；preamble `0xD94..0x105C` 对 R11/R14 拆高低16位并执行多组循环；`0x1060 B1100004`（R1=0）。
- **blockA `0x1064`**：`32A5C026 32D5C045 B0F07124 12053404 06800423 → 条件成立跳到 0x108C；否则 0x1078 82A6A020 0x107C 8AA53E09 0x1080 24010647 WAIT 回 0x1064；0x1084 CC07800D；0x1088 FC000000`。
- blockA 成功路径 `0x108C..0x10D4`（构造/搬移寄存器，含 `0x10B0 07800347` CALL `0xD1C` helper；helper 返回后到 `0x10D8`）。
- **blockB `0x10D8`**：`3285C026 32A5C045 B0907124 12042804 06800440 → 条件成立跳到 0x1100；否则 0x10EC 82852020 0x10F0 8A843E09 0x10F4 24010D87 WAIT 回 0x10D8；0x10F8 CC04800D；0x10FC FC000000`。
- `0x1100 06800365 → 0xD94`；`0x110C 2400D947 WAIT 回 0xD94`。
- 立即数（B0/B1 编码，bits23..20=reg，bits19..4=imm16）：`0xD9C R8=0x001B`、`0xDB8 R9=1`、`0xDD4 R9=0`、`0xE24 R9=0x1000`、`0xE30 R9=0x0400`、`0xE3C R1=0x1678`、`0xEB0 R7=0`、`0xED8 R13=0x0080`、`0xEEC R10=0`、`0x106C R15=0x0712`、`0x10B4 R15=0x002E`、`0x10CC R8=0x0100`、`0x10E0 R9=0x0712`。
- **语义推断**：blockA/B 都是“先测一个就绪条件，失败就 WAIT event7 后在原位重试；成功才推进/退出”。blockA 成功会执行一段处理并调用 helper 0xD1C（helper 内含 `B143FFF4`=0x3FFF 掩码循环与 `0x20000000` RET，像 credit/budget 扣减/回卷）；blockB 成功后回入口继续取下一个 PD。
- **0x0712（1810）不是任何 image1 表地址/大小**（表均在 0x0000..0x3000 的特定偏移），更像常量/掩码/超时/阈值；`0x1000` 也不能直接等同 image1 `WLAN_MCAST_DHD_STATION_TABLE`，更像是固件内部 `RDD_CPU_RX_PSRAM_GET_NEXT` 命令字或 scratch 偏移——**无 ISA 文档，不能当定论**。

### 3.3 t14 固件（`0xD5C..0xD88`）
- `30958002 B08001B4(R8=0x1B) 0A24FC09 34058002 AC94A400 CC040121 82B5A080 8AB5A408 06800357(→0xD5C) C2062E02(wake) FC000000 2400D5C7(WAIT→0xD5C)`。
- `82B5.../8AB5...` 以 B nibble 作为基址（对应 R11=0x16C0 update FIFO）读出条目，清 valid 后 `C2062E02` 唤醒 t13；`06800357` 无条目则跳回 `0xD5C` 睡眠。这与运行期 `upd8 WR==RD`、0x16C0 表条为 0 的观测一致。

## 4. 资源依赖矩阵：host 初始化 vs 固件内部

| 资源 | 位置/语义 | 谁初始化/维护 | probe 状态 | 是否可解释 t13 冻结 |
|---|---|---|---|---|
| QM group8 PDFIFO/UPDATE 指针 | 0x82106430（PDFIFO q268）/0x82106520（UPDATE grp8） | QM 硬件 | WR=9/RD=1、WR=RD=7 | 满 2 槽是结果；t14 侧已清 |
| PD FIFO 0x1480 slots 2/3 | q268 的 16B PD（BE 字段） | QM 写入；t13 清 valid | valid=1 未清 | 直接现象 |
| Dispatcher credit 表 0x13F0..0x13FC | t13 R11 高16；镜像 VIQ28 credit | dispatcher 硬件累加，host 仅初始清零/配置 | 0x13F4≈20 恒定 | 未消费导致不增长；不能单独定因 |
| PSRAM_GET_NEXT scratch 0x13D0 | t13 R14 高16；4×4B | 固件/RDD 私用，无 host 写入 | 恒 0（p129b `:504`） | 若 t13 需要它返回非0则可能卡住 |
| CPU_RX scratch 0x0400 | t13 R14 低16；0x200B | 固件私用，无 host 写入 | 0x400..0x43f 全0 | 同上一行 |
| COPY_LOCAL_SCRATCH 0x1678 | t13 立即数 0x1678 引用 | 固件私用；p129b 与 0x15f0 同值（`001d6506 f0000100 100000c4 00000080`） | 非0且逐次稳定 | 是 copy 状态，不是静态配置缺失 |
| PSRAM 控制器/时钟 | 0x8268000c | host/system clock gate | 已写 0xc801 回读一致 | 已排除配置缺失 |
| RNR DMA cfg | core1 +0x40/+0x44 | data_path_init runner_init | 与 stock 相同 | 已排除 |
| host feed ring / BPM | 0x15e0 描述符表、ring0/34 | host probe | 初始满正常；可补 1；rec17/18 未用 | 非 t13 直接依赖（t13 无 0x15e0 指针） |
| CPU reason/TC/RXQ/vport | 0x1840..0x1924 | host 初始化，t1 用 | probe 已写（与 stock 值略异） | 仅 t1 阶段相关 |

**关键含义**：host 侧对 q268 的静态配置已全部与 stock 对齐或已生效；剩余差异集中在 t13/t14 固件运行期依赖的 **PSRAM/get-next 类资源** 或 **dispatcher/BBH coherency-credit 事件**，这两者均不是简单“漏写一张 host 表”。

## 5. 实测对照与读法纠正

### 5.1 stock 健康 vs probe 冻结（关键判据）
- stock p112：15 个 ARP 流量中 q268 PDFIFO 从 `0x101`→`0x000`（空），`copy_pd` 两槽 processed 后首字变 0（`p112-stock-img1-0x1400.txt:20-21`、`p112-stock-scan-pre.txt:49`），`copy_upd[0..7]` 全0，BBH_RX1 INPKT 170→27，VIQ28 credit 746→808，22s 内 `DQM pushed==popped==0x432(1074)` 全 drain。
- probe p129b：PDFIFO `0x808`（空）→ 2 个 copy PD 后在 `0x109` 满住；`copy_pd[2]/[3]` valid=1 原样不动；`upd8 0xe07 WR==RD=7`；VIQ28 credit 20 不动；DQM pushed 持续增长、popped 停在 25（`p129b-insmod-console.txt:669`, `:4566-4574`；后续 live 采样同）。
- 说明：**PDFIFO 满不是 QM 指针单位/配置问题**。`PD_FIFO_TABLE_SIZE=4`（`rdd_runner_defs_auto.h:364-368`），`copy_pd` 的 4 槽中 q268 使用 0x14a0/0x14b0（stock 与 probe 相同位置），槽被清后只清字0；probe 两个槽恰好是被填满且未清。

### 5.2 读法纠正（避免误判）
- `RNR_REGS.CFG_CPU_WAKEUP`（+0x04）是**配置字段** THREAD_NUM（“The thread number to be invoked by the CPU”，`XRDP_RNR_REGS_AG.c:130-142`），p129b `wake=3/6` 不代表 t13/t14 pending；不是故障点。
- `CFG_PC_STS`（+0x5c）字段 `CURRENT_PC_ADDR` 为 **word index**，字节地址=`raw<<2`（`p112-stock-rnr1-regs.txt:15` `+05c=0x56` 对应 t14 入口 0xD5C 附近；`RD` 字段同理）。`run` 期采样到 thread3/4 活动不等于 t13 运行。
- `RDD_TRACE_EVENT_ACC_TYPE_READ` 与 `TASK_PC` 在 `RDD_TRACE_EVENT_DTS` 中重叠读同一 13-bit（`rdd_data_structures_auto.h:1103-1157, 1175-1178, 1231-1234`）；probe dump 的 `pc=raw<<2` 与 `acc=raw` 是同一字段的两种解释。
- trace buffer 全 FF 只能说明当前 1s 窗口没有任务事件/写入；**在 stock p100 正常事件下 `profiling total_cnt` 也常为 0**，不要用 `total_cnt=0` 排除 t13 执行。判断依据应改为“buffer 是否有有效行 + 同步读 PC_STS/PROF_STS + 同步读 0x13F0/0x13D0/0x0400/0x1678/PDFIFO wr/rd”。

## 6. 根因候选排序（尚需一次实测区分）

1. **P0-A｜PSRAM_GET_NEXT / PSRAM 缓冲或拷贝完成事件未就绪**：t13 上下文只有 0x13D0 get-next scratch 和 0x0400 scratch；若固件在 blockA 等待 get-next/PSRAM 命令完成或可用 buffer，则 `0x13D0` 恒 0、`0x0400` 全 0、`0x1678` 不变即可解释冻结。旁证：probe 与 stock 的 `0x1678` 动态值不同（probe `0x001d6506…`，stock `0x802f7506…`），说明 copy 流程进入过不同状态；但 stock 在没有 flow 时也可能非0，需要冻结窗口对照。
2. **P0-A'｜dispatcher/BBH RX coherency 或 credit 事件未到达 t13**：t13 blockA/B 可能以 0x13F0 credit 字/阈值或 coherency 事件为闸门；VIQ28 `coherency_en=0`、stock 相同配置却工作，说明若这是原因，则差异在 **BBH RX 侧的 coherency 产生/队列映射**（BBH RX 给 q268 的路径/BBH 配置），而非 VIQ28 静态字段。
3. **P1｜t13 卡在单条 PSRAM/DMA 访存指令**：无任务切换事件可观测，需同步 PC_STS + 0x13D0/0x1678/PSRAM 状态判别。
4. **P2｜CPU delivery 表差异（reason_to_tc/TC_TO_RXQ/VPORT_TO_CPU_OBJ）**：只影响 t1 把已消费 PD 送到 host ring 的选择，不能解释 t13 不消费；即使修复也不解决 q268 冻结。
5. **已排除**：静态 QM/DQM/VIQ28 配置、PSRAM clock gate、RNR DMA、feed ring/BPM、recycle/ring3/4、TX_FLOW、TX 8 帧（BBH1 已过）。

## 7. 最小可验证修改/诊断建议

以下均建议在 **probe 诊断层** 做，不改数据面；每个实验都要求 p130 或下一版重跑 `stage3` + 流量窗口。

### 7.1 优先级最高：冻结窗口同步快照（只读，零风险）
在 `xrdp_m3_diag_rnr_core1_mem()`（`xrdp_m3_probe_main.c:4723`）与 `xrdp_m3_diag_copy_state()`（`:5972`）中补打（行号以当前 p130 文件为准）：
```c
/* 0x13F0 copy dispatcher credit 镜像 + 0x13EC intr scratch */
u32 cr0 = readl(rnr1 + 0x13f0), cr1 = readl(rnr1 + 0x13f4), cr2 = readl(rnr1 + 0x13f8);
pr_info("DIAG rnr1 copy_credit[0x13f0..f8] raw=%08x %08x %08x log(be)=credit=%u returned=%u\n",
        cr0, cr1, cr2, be16(swab32(cr1) & 0xffff), be16(swab32(cr2) >> 16));
/* PSRAM get-next scratch 4 words（目前只读了 0x13d0 一字） */
for (i = 0; i < 4; i++) ... readl(rnr1 + 0x13d0 + 4*i)
/* 同步快照：q268 PDFIFO_PTR / upd8 / VIQ28 credit / RNR1 PC_STS+PROF_STS 打在同一 tag/time */
```
判据：若 `0x13f4` 在 stock 应为动态增长（746→808），probe 冻结态 20；若 `0x13d0` 四字在流量时仍全 0（当前仅见首字），指向 PSRAM get-next 未返回。

### 7.2 事件级 trace 正确用法（需在下一版带 `rnr_trace_run` 的 ko）
- 在 **q268 有流量（ARP/ping）的同一秒** 触发 `rnr_trace_run=1`，分别采：
  - `rnr_trace_mode=1 rnr_trace_task=13 rnr_trace_wakeup_log=1 rnr_trace_wrap=1`（t13 入口/唤醒事件）；
  - `rnr_trace_mode=0`（全任务）对照，确认 core1 是否仍有 activity；
- 同时每个 200ms shell 轮询 `peek` 读：`0x8228105c`(PC_STS)、`0x822810b0`(PROF_STS)、`0x822213f0..fc`(credit)、`0x822213d0..dc`(get-next)、`0x82220400`(scratch)、`0x82221678`(local scratch)、`0x822214a0/14b0`(copy_pd slots)。
- **判读要点**：只有当 `PROFILING_STS.CURR_THREAD_NUM==13` 时 `PC_STS.CURRENT_PC_ADDR` 才是 t13 的 PC；t13 的 WAIT 目标按 raw word index 为 `0x419`（0x1064）、`0x436`（0x10D8）、`0x443`（0x110C）、`0x365`（0xD94），若 raw 实际为 byte 地址则分别为 0x1064/0x10D8/0x110C/0xD94（单位待一次实测确认，`t13-wait-decode.md`）。

### 7.3 一次性可逆实验（仅当 7.1/7.2 指向特定资源时）
- **若指向 credit**：不要写 0x13F0（p87 已证无效）；在 `post-rx` 用 peek 按大端成对写 `0x13F4=700`、`0x13F8=(700-16)<<16`，观察 PDFIFO RD 是否前进；**不要**改 `q268 copy_ddr_dis=1`（与 stock 相同）。
- **若指向 PSRAM get-next**：先只读确认 `0x13d0` 非0需求；可尝试检查 SBPM get-next 初始化是否被覆盖——目前 `data_path_init()` 已调 `sbpm_init()`（`data_path_init.c:761-790, 2487-2498`），`drv_sbpm_default_val_init` 仅 RDP_SIM 调用（`:787-789`），与 stock 相同，**不建议盲改**。
- **若指向 dispatcher/BBH coherency**：加只读 dump（不写）BBH RX1 的 INPKT/COHERENCY/credit 相关计数，并与 BBH0/2/…对照；检查 q268 的 `second_level_q=272` 在上游 BBH RX 的映射是否与 stock 一致（当前只证实 PD 内部字段）。

### 7.4 不建议的“修补”
- 不要修改 QM group8 / DQM / q268 ctx 静态配置（与 stock 一致）；不要把 q268 `copy_ddr_dis` 从 1 改 0（stock 同为 1）。
- 不要手写 QM group PDFIFO 寄存器或 PDFIFO 内容；不要直接写 RNR 内部 scratch/credit 表作为正式修复（仅可作上述一次性可逆实验）。

## 8. 还需用 peek.ko 采的对比寄存器（优先级从高到低）

| 物理地址 | 含义 | 冻结期期望（probe/stock 对照） |
|---|---|---|
| `0x822213f0..fc` | image1 copy dispatcher credit 表（3×4B，BE） | probe 当前未采；stock 应随流量变化，probe 冻结应恒定 |
| `0x822213d0..dc` | PSRAM_GET_NEXT scratchpad（4×4B） | 冻结期 probe 是否仍全0（目前只读首字） |
| `0x82221678` + `0x82220400` | COPY_LOCAL_SCRATCH / CPU_RX scratchpad | stock/probe 动态值对照（probe 0x001d6506… vs stock 0x802f7506…） |
| `0x8228105c` / `0x822810b0` | RNR1 PC_STS / PROF_STS | 冻结时 curr_thread 是否为13、PC 是否靠近 0x1064/0x10D8/0x110C/0xD94 |
| `0x822214a0` / `0x822214b0` 首字 | q268 copy_pd valid 位 | 冻结期 valid 仍=1；stock 消费后首字=0 |
| `0x82106430` / `0x82106520` | QM q268 PDFIFO_PTR / group8 UPDATE_FIFO_PTR | WR=9/RD=1、WR=RD=7（已有）；有效清零后应回到 WR==RD |
| `0x82d20370` / `0x82d20470` / `0x82d20770` | VIQ28 limits / credit cfg / wakeup req | 验证 credit 是否只读冻结（p129b `lim=0x014042b1`） |
| `0x82282004` | RNR2 CFG_CPU_WAKEUP | 配置字段=6（非 pending，别误读） |
| `0x82680000` / `0x8268000c` | PSRAM cfg / clock gate（控制器寄存器须按正确 AG 窗口，不是数据窗口镜像） | clock gate 已确认 0xc801；如工具能读控制器真寄存器再核 bypass/state |
| `0x82100000` / `0x82100004` / `0x82100008` | QM enable/ctrl/ISR | 确认 q268 已 enable、ISR bit10 是否新置（bit10 是粘滞状态，stock 也会置） |

采证注意：`peek.ko` 读 `0x82281000+` 的 RNR 寄存器当前可用（p112 已用）；读 RNR_MEM 时 cache 需 bypass（`cache=0`），且不要用 `misc mr` 直接写物理地址；读 `0x82106430` 若需覆盖 `0x6500` 区，ioremap 范围至少 ≥0x7000。

## 9. 证据索引（文件:行号/日志行）

- QM group8 配置：`port/rdpa-core/rdp_subsystem/data_path_init.c:2234-2264`；非 G9991 分支；PDFIFO/UPDATE 表大小 `rdd_runner_defs_auto.h:364-368`、`rdd_data_structures_auto.h:3483-3496, 3707-3718`。
- QM 指针字段：`port/rdpa-core/rdp_subsystem/XRDP_AG.h:1258-1291, 15101-15109`；`XRDP_QM_AG.c:2735-2741`（rnr_task 描述）、`:4845-4960`。
- t13/t14 context 生成：`port/rdpa-core/rdd/rdd_init.c:499-580`；image1 表布局：`port/xrdp/gen-src/rdd/rdd_runner_defs_auto.h:300-515`。
- dispatcher VIQ28/credit：`data_path_init.c:1545-1548`；`XRDP_DSPTCHR_AG.c:1018-1060, 1131-1147`；`rdp_drv_dis_reor.c:146-207`。
- RNR 上下文/寄存器：`rdp_drv_rnr.c:238-253`、`rdp_platform.c:106-107`；`XRDP_RNR_REGS_AG.c:130-142, 2173-2234`；`rdd_init.c:499-580`。
- 固件：`port/rdpa-core/rdp_subsystem/runner_fw_1.c` t13 区 0xD94..0x1110、t14 区 0xD5C..0xD88；结构解码参照 `port/xrdp/analysis/t13-wait-decode.md`。
- probe 诊断函数（行号随 p130 编辑漂移，函数名为准）：`xrdp_m3_diag_rnr_core1_mem` `:4723`、`xrdp_m3_diag_copy_state` `:5972`、`xrdp_m3_diag_e6_qm_ptrs` `:5313`、`xrdp_m3_rnr_trace_run` `:6314`；当前文件 sha256 `995aa886…`（2026-12-25 21:53）。
- 实测日志：`port/owrt-test/logs/p129b-insmod-console.txt`（sha `412ddd83…`）`:139-154`（pre context）、`:204-209`、`:298-302`、`:366-370`、`:504-512`（rnr1 mem）、`:667-669`（stage3 copystate）、`:4561-4574`（copy_pd/update）；stock 对照 `p112-stock-scan-pre.txt:49`、`p112-stock-img1-0x1400.txt:20-21`、`p112-stock-rnr1-regs.txt:14-15,21`；`p112-probe-rnr1-regs.txt:14-15,21`。
- 相关前置报告：`port/xrdp/analysis/t13-wait-decode.md`、`rnr-context.md`、`t13-wait-host-side.md`、`steady-arp-path.md`、`qm-cm-analysis.md`、`rnr-fw-copy.md`、`tx-ds-audit.md`、`t13-trace-plan.md`。
