# p117 tx_test / QM group4 / image_2 t0 核查报告

范围：只读源码与 p117 日志。结论基于 `port/rdpa-core`、`port/xrdp/gen-src`（probe 编译用）与 `port/owrt-test/logs/board-p117-*`、`port/xrdp/xrdp_m3_probe_main.c`。不涉及上板，也未改 probe 源码。

## 1. 结论摘要

1. **p117 的 8 个 TX 帧已进入 q257，且已离开 DQM；不是卡在 DQM 前。**
   - `xrdp_m3_tx_frame()` 每帧调用 `drv_qm_cpu_tx(&desc, 257, 0, 0)`（`port/xrdp/xrdp_m3_probe_main.c:1634-1677`），后者写 4 个描述符字再敲 q257 的 indirect doorbell（`port/rdpa-core/rdp_subsystem/rdp_drv_qm.h:240-298`）。
   - 8 帧全部成功，doorbell 回读 `queue_num=257 cmd=1 done=1 error=0 raw@600=01010101`（`board-p117-insmod.txt:647-654,689`）。
   - DQM 全局 `pushed 202->213 (+11)`、`popped 7->15 (+8)`、`queued 195->198 (+3)`（`board-p117-insmod.txt:643,661`）；新增 8 次 popped 正好对应 8 个 q257 帧。tx 后 q257 `total_valid=0 dqm_valid=0 head=tail=0`（`board-p117-insmod.txt:657,667`）。
2. **q257 离开 DQM 后，下一步只能经过 QM group4：q257 -> image_2 TX EGRESS PDFIFO(0x2480) / UPDATE FIFO(0x23c0) -> image_2 thread0(0) ->（R12 指向 thread3）-> thread3(3) -> dispatcher VIQ19 / credit table 0x21f0 / DS TM / BBH TX。**
   - group4 静态配置与 stock 源码完全同源：`start=end=257`、`pd_fifo_base=0x2480>>3=0x490`、`upd_fifo_base=0x23c0>>3=0x478`、`pd_fifo_size=qm_pd_fifo_size_2`、`upd_fifo_size=qm_update_fifo_size_8`、`rnr_task=IMAGE_2_CPU_IF_2_CPU_TX_UPDATE_FIFO_EGRESS_THREAD_NUMBER`、`bb=image_2`、`enable=1`（`port/rdpa-core/rdp_subsystem/data_path_init.c:2167-2176`）；p117 live 回读也是 `start=257 end=257 pd_base=0x490 pd_sz=0(2 ent) upd_base=0x478 upd_sz=0(8 ent) bb=2 task=0 en=1`（`board-p117-spoof-serial-n1.txt:97,228,359,490,621,752`）。
   - **p117 没有采 q257 的 `PDFIFO_PTR`/`UPDATE_FIFO_PTR[4]`，也没有采 image_2 thread0/3 上下文和 SRAM 表。** 因此当前数据只能证明“过了 DQM”，不能区分：
     - (A) 停在 QM group4 PDFIFO/UPDATE FIFO，t0 没有消费；
     - (B) t0 消费了，但卡在 t3 或 dispatcher/credit/DS TM 前；
     - (C) t0/t3 已消费，包在后端被丢弃或 BBH 未入队（TX 计数器不增长）。
3. **p117 的 `rnr2 wake=6` 不能解读成“thread0 未被唤醒”。**
   - `RNR_REGS_CFG_CPU_WAKEUP.THREAD_NUM` 是 4-bit **配置字段**（“The thread number to be invoked by the CPU”），不是 pending bitmap（`port/rdpa-core/rdp_subsystem/XRDP_RNR_REGS_AG.c:130-142`，`XRDP_AG.h:3398-3406,15726`）。
   - p117 `recycle_rings=1` 创建了 TX_RCYCLE ring18（`board-p117-insmod.txt:268`, `xrdp_m3_probe_main.c:2950` 附近），`rdd_cpu_rx.c:133-137` 在创建 TX_RCYCLE ring 时把 `RECYCLE_INTERRUPT_COALESCING_THREAD_NUMBER=IMAGE_2_CPU_IF_2_INTERRUPT_COALESCING_THREAD_NUMBER=6` 写入 RNR2 的该配置字段；rnr1 的 `3` 来自 `rdd_cpu_rx.c:243` 的 `INTERRUPT_COALESCING_THREAD_NUMBER`。
   - 源码没有暴露 RNR wake pending/status 寄存器，无法从 `0x82282004=6` 判断 t0 是否执行过。
4. **image_2 t0/t3 的静态上下文定义与 stock 同一份源码，但运行时 R8/R15 等“ACE 继承字段”以及 QM 实际是否写 UPDATE FIFO 尚未对照 stock。**
   - `rdd_init.c` 在 `port/xrdp/gen-src/rdd` 与 `port/rdpa-core/rdd` 字节相同；probe 从 `data_path_init -> rdd_data_structures_init -> rdd_local_registers_init` 走到 `image_2_context_set(2)`（`data_path_init.c:1265`、`rdd_init.c:885-914,977`、`rdd_map_auto.c:38-39`）。
   - 预期 image_2 t0 写入值：R9=257、R10=27、R11=0x23c0、R12=0x39、R16=0x09e40000；t3 写入值：R8=0x2480、R9=0x04d20101、R10=0x21f00003、R16=0x0a240000（推导见第 3 节）。
5. **当前最优先的动作不是改队列配置，而是补采 q257 指针 + image_2 t0/t3 上下文/表 + 前后时间点对比。** probe 源码已存在 `xrdp_m3_diag_e6_qm_ptrs()`（`xrdp_m3_probe_main.c:5077-5132`，调用点 `:5184`），但 p117 只走了 `DIAG tx_path`（`board-p117-insmod.txt:656-688`），日志里没有 `E6 PDFIFO_PTR` 输出，所以 p117 的 q257 状态不可反推。

## 2. p117 tx_test 证据链：8 帧确实进入 q257 且 DQM 已 pop

### 2.1 TX 路径
- `xrdp_m3_tx_frame()`（`xrdp_m3_probe_main.c:1634-1677`）：FPM 分配并拷贝帧；描述符 `first_level_q=tx.qm_q=161`、`packet_length=len`、`buffer_number_0_or_abs_0=fpm_bn`、`lan=1`、`wan_flow_source_port=port+1=2`、`abs=0`、`valid=1`；随后 `drv_qm_cpu_tx(..., QM_QUEUE_CPU_TX_EGRESS=257, 0, 0)`。
- `tx_setup()`（`xrdp_m3_probe_main.c:1679-1720`）：`drv_qm_get_ds_start()=160`，`tx.qm_q=160+1=161`；`rdd_set_queue_enable(161,1)`；`basic_scheduler_cfg(ds port1, bbh_queue_index=1)`；`basic_scheduler_queue_cfg(q=161, sched=0, quantum=255)`。
- `drv_qm_cpu_tx()`（`rdp_drv_qm.h:240-298`）：`QM_PD_CPU_INTERFACE` 阈值检查；BCM6858 固定 `local_qm_interface=0`；持锁写 `QM_CPU_PD_INDIRECT_WR_DATA_0..3`，再写 `QM_CPU_INDR_PORT_CPU_PD_INDIRECT_CTRL(queue=257, cmd=write)`。没有额外 doorbell 寄存器。
- p117 8 次循环（`board-p117-insmod.txt:646-654`）全部 `done sent=8/8 total_tx=8 errors=0`（`:655`）；每次 `DIAG tx QM_PD_INDIRECT_CTRL[0]` 的 raw 为 `01010101`：`QUEUE_NUM[8:0]=257`、`CMD[17:16]=1`、`DONE[24]=1`、`ERROR[25]=0`（字段定义 `XRDP_AG.h:983-1011,14980`）。

### 2.2 DQM 计数与 q257 状态
| 采样 | tokens | pushed | popped | queued | 证据 |
|---|---:|---:|---:|---:|---|
| tx 前 post-lport (236.120s) | 291 | 202 | 7 | 195 | `board-p117-insmod.txt:643` |
| tx 后 tx_test (239.824s) | 292 | 213 | 15 | 198 | `board-p117-insmod.txt:661` |
| 差值 | +1 | +11 | +8 | +3 | — |

- 8 帧全部发往 q257；DQM `popped` 恰好 +8，且 tx 后 q257 `total_valid=0 dqm_valid=0 head=tail=0`（`board-p117-insmod.txt:657,667`）。因此 8 帧从 DQM 离队的结论成立。`pushed +11` 多出的 3 次属于并发/背景流量（queued +3，且 q268 RX 侧一直在有流量），不影响这 8 帧的 popped 对应关系。
- 注意：DQM pushed/popped 是全局聚合计数（`XRDP_DQM_AG.c:247-278`），不是 q257 独占；但 p117 只有 tx_test 的 8 帧走 q257，q257 后续 dqm_valid=0 且 `head=tail=0`，与 +8 一致。
- doorbell/队列状态说明 q257 控制面寄存器正常：q257 `ctx raw@c04=00000e00`（`board-p117-insmod.txt:658`）；q257/q258 `total_valid=0`（`:657,659`）。

## 3. QM group4/5、PDFIFO/UPDATE FIFO 与 image_2 线程配置

### 3.1 QM group4/5 寄存器配置
- QM RUNNER_GRP 每 0x10 字节一组：`RNR_CONFIG` 0x300+0x10*g、`QUEUE_CONFIG` 0x304+、`PDFIFO_CONFIG` 0x308+、`UPDATE_FIFO_CONFIG` 0x30c+；字段文档见 `XRDP_QM_AG.c:2740`（`RNR_TASK`: “Runner Task number to be woken up when the update FIFO is written to.”）、`XRDP_QM_AG.c:2907-3065`（`BASE_ADDR`: “Byte_addr = BASE_ADDR*8”；`PDFIFO SIZE 0=2 entries`；`UPDATE SIZE 0=8 entries`）。
- group4 配置来源：`data_path_init.c:2167-2176`；group5：`data_path_init.c:2179-2188`。
  - group4：queue257，PDFIFO base=0x2480>>3=0x490，UPDATE base=0x23c0>>3=0x478，sizes 2/8，`rnr_task=IMAGE_2_CPU_IF_2_CPU_TX_UPDATE_FIFO_EGRESS_THREAD_NUMBER=0`，`bb=get_runner_idx(cpu_tx_runner_image)=2`，enable=1。
  - group5：queue258，PDFIFO base=0x24c0>>3=0x498，UPDATE base=0x2400>>3=0x480，sizes 2/8，`rnr_task=IMAGE_2_CPU_IF_2_CPU_TX_UPDATE_FIFO_INGRESS_THREAD_NUMBER=1`，bb=2，enable=1。
- p117 live 回读完全匹配：`rnr_grp[4] start=257 ... pd_base=0x490 pd_sz=0(2 ent) upd_base=0x478 upd_sz=0(8 ent) bb=2 task=0 en=1`（`board-p117-spoof-serial-n1.txt:97`）；`rnr_grp[5] start=258 ... pd_base=0x498 upd_base=0x480 bb=2 task=1 en=1`（同文件 `:98`）。
- QM 全局 `qm_enable_ctrl=0x307` 已置 bit0 fpm_prefetch、bit1 reorder_credit、bit2 dqm_pop、bit8 rmt_fixed_arb、bit9 dqm_push_fixed_arb（位定义 `XRDP_AG.h:49-51` 等；p86/前序日志）。其中 bit2 `dqm_pop_enable` 的硬件文档明确写：“When this bit is set the QM will pop PDs from the DQM and place them in the runner SRAM”（`xrdp_drv_qm_ag.h:372-373`，`XRDP_QM_AG.c:80-86`）。

### 3.2 PDFIFO / UPDATE FIFO 实际布局与容量
| 对象 | 地址（相对 image_2/core2） | 物理地址 | 大小/容量 | 证据 |
|---|---:|---:|---|---|
| TX_EGRESS PD FIFO | 0x2480 | 0x82242480 | 0x20B = 2×16B | `rdd_runner_defs_auto.h:728-732` |
| TX_EGRESS UPDATE FIFO | 0x23c0 | 0x822423c0 | 0x20B = 8×4B | `rdd_runner_defs_auto.h:683-687` |
| TX_EGRESS DISPATCHER CREDIT | 0x21f0 | 0x822421f0 | 0x0cB = 3 words | `rdd_runner_defs_auto.h:607-611` |
| TX_INGRESS PD FIFO | 0x24c0 | 0x822424c0 | 0x20B = 2×16B | 由 group5 与 `rdd_runner_defs_auto.h` 对应项推导 |
| TX_INGRESS UPDATE FIFO | 0x2400 | 0x82242400 | 0x20B = 8×4B | 同上 |
| RUNNER core2 SRAM 基址 | — | 0x82240000 | `RNR_MEM.addr[2]` | `XRDP_RNR_MEM_AG.c:144-162`（第3项=0x82240000） |

说明：0x2480 等偏移是相对 core2 的 RNR_MEM（`rdp_runner_core_addr[2] = RU_BLK(RNR_MEM).addr[2] + RNR_MEM.HIGH`，`rdp_drv_rnr.c:73-81`；`RNR_MEM.HIGH` offset=0）。所以物理地址按 0x82240000+offset 计算。上下文表则独立在 `RNR_CNTXT.addr[2]=0x82258000`（`XRDP_RNR_CNTXT_AG.c:93-111`）。

- **group4 PDFIFO 容量只有 2 条 16B 描述符（0x20 字节）；UPDATE FIFO 容量为 8 条 4B 记录。** 若 t0 完全不消费，8 个 q257 PD 在结构上不可能全部长期停留在 2 条 PDFIFO 槽里；QM 必须存在反压、内部暂存或覆盖/丢弃中的一种。文档只描述“pop 后放入 runner SRAM”，未细化满时行为。因此**不能仅凭 DQM popped=8 就断言 t0/t3 已执行完毕**，必须读 q257 指针和表内容。
- `RDD_UPDATE_FIFO_ENTRY_DTS`（`rdd_data_structures_auto.h:1451-1482`）字段为 `valid:1, pd_fifo_write_ptr:14, queue_number:9`；含义是 QM 在写入组 PDFIFO/推进队列后，把对应 `queue_number + pdfifo_write_ptr` 投递给 runner 更新 FIFO。结合 `RNR_TASK` 文档（`XRDP_QM_AG.c:2740`），group4 的 UPDATE FIFO 被写入时，QM/RNR 机制应唤醒 `task=0`（image_2 t0）。此“写 UPDATE -> 唤醒 t0”是 AG 字段文档给出的契约；Linux 驱动源码不包含 QM/RNR 内部 RTL，无法从源码进一步证明逐 cycle 时序。
- PDFIFO/UPDATE FIFO 计数器布局：`QM_PDFIFO_PTR` 在 0x6000+4*q，字段 `WR_PTR[3:0]`、`RD_PTR[11:8]`；`QM_UPDATE_FIFO_PTR` 在 0x6500+4*n，字段 `WR_PTR[8:0]`、`RD_PTR[15:9]`（`XRDP_AG.h:1259-1285`，`XRDP_QM_AG.c:14420-14500`）。**字段文档只写“PDFIFO/UF RD/WR pointers”，没有说明指针单位与模数**；probe 的 `copystate` 用 `(wr-rd)&0xf` 直接显示 `pending`（`xrdp_m3_probe_main.c:5294-5307`），只能作粗判，必须同时读 SRAM 表内容确认。
- p117 里唯一可见的 PDFIFO 指针是 RX copy 的 q268：`copystate[post-lport] QM q268 pdfifo=0x00000901 wr=1 rd=9 pending=8 | q256 pdfifo=0x00000808 wr=8 rd=8 | upd8=0x00000a05 wr=5 rd=5`（`board-p117-insmod.txt:642`）。同一时刻 rnr1 image1 的 RX_COPY PD FIFO 中 slot2/3 可见 `valid=1` 描述符（`board-p117-insmod.txt:811-815`），证明 QM 确实会向组 PD FIFO 写入描述符且 runner 侧可见；但这属于 RX copy(q268/image1) 路径，不能代替 q257/image2 的读数。

### 3.3 image_2 的枚举与线程 0/3 上下文预期值
- image_2 线程枚举（`rdd_data_structures_auto.h:7821-7838`）：
  - `0 = CPU_TX_UPDATE_FIFO_EGRESS`、`1 = CPU_TX_UPDATE_FIFO_INGRESS`、`2 = CPU_RECYCLE`、`3 = CPU_TX_EGRESS`、`4 = CPU_TX_INGRESS`、`5 = REPORTING`、`6 = INTERRUPT_COALESCING`、`13 = SPDSVC_GEN`、`14 = TX_ABS_RECYCLE`。
  - 注意 `rdd_init.c:599` 等处注释中的 “thread 0/1/2” 标签已过时，真实线程号以枚举为准。
- `image_2_context_set()` 实际写（`rdd_init.c:590-775`，重点 t0/t3/t1/t4）：
  - **thread0 (TX_UPDATE_FIFO_EGRESS)**：R16=`ADDRESS_OF(image_2, cpu_tx_update_fifo_wakeup_request)<<16` = `0x9E4<<16 = 0x09e40000`；R12=`((IMAGE_2_CPU_IF_2_CPU_TX_EGRESS_THREAD_NUMBER)<<4)+9` = `(3<<4)+9 = 0x39`；R11=`IMAGE_2_CPU_TX_EGRESS_UPDATE_FIFO_TABLE_ADDRESS`=`0x23c0`；R10=`BB_ID_QM_RNR_GRID`=`27`；R9=`QM_QUEUE_CPU_TX_EGRESS`=`257`。**该分支没有写 R8、R14、R15。**
  - **thread1 (TX_UPDATE_FIFO_INGRESS)**：R16=0x09e40000；R12=`(4<<4)+9=0x49`；R11=0x2400；R10=27；R9=258。
  - **thread3 (TX_EGRESS)**：R16=`0xA24<<16=0x0a240000`；R10=`3 | (0x21f0<<16)=0x21f00003`；R9=`257 | ((18+(19<<6))<<16)=0x04d20101`；R8=`0x2480`。（`BB_ID_DISPATCHER_REORDER=18`，`DISP_REOR_VIQ_CPU_TX_EGRESS=19`：`rdd_data_structures_auto.h:8897,7664`；`QM_QUEUE_CPU_TX_EGRESS=257`：`:7759`）
  - **thread4 (TX_INGRESS)**：R16=0x0a240000；R10=`4|(0x22e0<<16)=0x22e00004`；R9=`258 | ((18+(20<<6))<<16)=0x05120102`；R8=0x24c0。
  - 标签地址来源：`rdd_runner_2_labels.h`（`cpu_tx_wakeup_request=0xA24`、`cpu_tx_update_fifo_wakeup_request=0x9E4`）。
- 上下文存放：core2 的 `RNR_CNTXT` 物理基址 0x82258000，每线程步长 0x80B（32 words）；但 BCM6858 的 `rdp_rnr_write_context()` 只写每 4 个 word 中的前 3 个（`rdp_drv_rnr.c:238-253`），所以 `reg_id[32]` 做压缩映射：R8->w0、R9->w1、R10->w2、R11->w4、R12->w5、R14->w8、R15->w9、R16->w10（`rdp_platform.c:106-107`）。读物理上下文得到的是字节序相反的 raw word；p117 已用 `swab32(raw)` 得到逻辑值。
- **R12 语义**：R12=`(目标线程号<<4)+9` 的模式在三个线程重复：t0 的 R12=0x39 指向 t3；t1 的 R12=0x49 指向 t4；image1 t14 的 R12=(t13<<4)+9=0xd9（`rdd_init.c:604-620,760-768`）。这强烈提示 t0 消费完 UPDATE FIFO 后通过 R12 链式唤醒 t3，但固件二进制无源码，**“R12 低 4 位=9 的精确门铃语义”只能标注为推断，需 rnr trace 验证**。
- **R15 与 R8 的 stock 对比缺口**：`image_2_context_set` 对 t0 不写 R15（w9）和 R8（w0）；它们是先 `MREAD_BLK_32()` 从 ACE 初始化的上下文读出后原样保留（`rdd_init.c:602-606`）。stock 与 probe 是否相同取决于 ACE context 初始内容/固件下载；必须直接 dump 物理 0x82258000 的 t0/t3 raw words 与 stock 对照。

### 3.4 为什么 `RNR2 wake=6` 与 t0 无关
- p117：`DIAG tx_test rnr2 ... wake=0x00000006 ... pc=0x74f`，p117 同时 `rnr2` raw `pc=0x74f`（`board-p117-insmod.txt:679-680`）；这被早先误读为“thread0/1/2 未 pending”。
- 实际 `0x82282004`（`RNR_REGS` core2 base 0x82282000 + offset 0x04）中的 `CFG_CPU_WAKEUP.THREAD_NUM[3:0]` 是配置“CPU 唤醒时调用哪个线程号”，字段说明为 “The thread number to be invoked by the CPU.”，不是状态位图（`XRDP_RNR_REGS_AG.c:130-142`；`XRDP_AG.h:15725-15726`）。
- 写入者为 `rdd_cpu_rx.c:133-137`（TX_RCYCLE ring）与 `:243`（数据 ring 首次 coalescing 配置）；p117 创建 ring17/18 的日志见 `board-p117-insmod.txt:265-268`，因此 rnr2=6 是正常配置值。`CFG_CPU_WAKEUP=6` 既不表示 t0 正在运行，也不表示 t0 未被调度。

## 4. 8 个 q257 PD 的可能去向与判别方法

1. **停在 DQM**：已排除（DQM popped +8、q257 dqm_valid=0、q257 head=tail=0；`board-p117-insmod.txt:657,661,667`）。
2. **已离开 DQM、但停在 QM group4 内部/PDFIFO/UPDATE FIFO，t0 未消费**：无法排除。判据：tx 后 `QM_PDFIFO_PTR[257]` 的 WR-RD 非空、UPDATE_FIFO_PTR[4] WR-RD 非空，且 `0x82242480..0x8224249f` 有有效 PD。
3. **t0 已消费，但 t3 未运行**：判据：`PDFIFO_PTR[257]` 空、t0/t3 的 PC 或 profiling trace 显示 t0 访问过 UPDATE FIFO/触发过 t3；UPDATE FIFO_PTR[4] 可能已回落到空，但 PD FIFO 和 credit table 0x21f0/VIQ19 状态可区分。
4. **t0/t3 都运行了，但包未到 BBH TX**：判据：PDFIFO/UPDATE 空，但 VIQ19 dispatcher credit 表/queue 映射异常，或 DS TM q161 队列/调度器/BBH TX 通道未配置；BBH TX 计数全 0（`board-p117-insmod.txt:681-688`）只说明“没有经过 BBH TX 的可见包”，不能定位卡在 BM 前还是后。
5. **其它**：probe 的 TX 描述符是手工构造，虽然 doorbell 成功，但 `first_level_q=161`、`lan/wan_flow_source_port` 以及后续 DS TM 配置是否足以让包进入 BBH TX，需要对照 stock 的 `rdd_cpu_tx_set_packet_descriptor()` / `rdpa_cpu_ex.c:1551-1608`；本报告任务聚焦 QM group4，不先假定描述符字段有错。

## 5. 现有 probe diag 与下一轮建议采集清单（不改源码；可在 E6/peek 中读）

### 5.1 p117 为什么没有 E6 数据
- probe 当前已有 `xrdp_m3_diag_e6_qm_ptrs()`（`port/xrdp/xrdp_m3_probe_main.c:5077-5132`），负责读：
  - `QM_BLOCK.addr[0]+0x6000+4*q` 的 `PDFIFO_PTR`（q=256,257,258,267,268）；
  - `QM_BLOCK.addr[0]+0x6500+4*i` 的 `UPDATE_FIFO_PTR[0..15]`；
  - group4/5 的 raw/AG 配置回读。
- 它在 `xrdp_m3_diag_all()` 的 `:5184` 被调用；但 p117 日志只有 `DIAG tx_path start/done`（`board-p117-insmod.txt:656-692`），没有 E6 行，说明 p117 走的是 tx_path 窄诊断而非完整 `diag_all`（或当时 ko 未包含 E6）。下一轮务必在 tx_test 前后都跑 E6，或把 `xrdp_m3_diag_e6_qm_ptrs()` 调到 tx_path 的前/后。

### 5.2 明确寄存器/内存地址表（core2=image_2）
| 目标 | 访问方式 | 地址/偏移 | 期望/说明 |
|---|---|---|---|
| QM_PDFIFO_PTR q257 | QM RU block + offset 0x6000+4*257；或 ioremap QM | phys 0x82106404；raw `WR[3:0], RD[11:8]` | tx 前后各读一次；若 tx 后 WR!=RD 且 SRAM 有对应 PD，t0 未消费或 QM 积压 |
| QM_PDFIFO_PTR q258 | 同上 | phys 0x82106408 | group5 对照 |
| QM_PDFIFO_PTR q268 | 同上 | phys 0x82106430 | RX copy group8 对照 |
| QM_UPDATE_FIFO_PTR[4] | QM + 0x6500+4*4 | phys 0x82106510；raw `WR[8:0], RD[15:9]` | group4 update FIFO 待消费数；非空说明 t0 尚未消费完 UPDATE |
| QM_UPDATE_FIFO_PTR[5] | 同上 | phys 0x82106514 | group5 对照 |
| QM_UPDATE_FIFO_PTR[8] | 同上 | phys 0x82106520 | RX copy group8 |
| QM_ENABLE_CTRL | QM base+0x0 | phys 0x82100000 | 期望 0x307（已含 dqm_pop bit2）；核对 bit2 没被清 |
| QM_CPU_INDR_PORT_CPU_PD_INDIRECT_CTRL | QM+0x600 | phys 0x82100600 | p117 回读 01010101 (q257 write done error0) |
| image2 TX egress UPDATE FIFO | RNR_MEM core2 + 0x23c0 | phys 0x822423c0，8×4B（0x20） | tx 后逐 4B 打印 raw；按 `RDD_UPDATE_FIFO_ENTRY_VALID/PD_FIFO_WRITE_PTR/QUEUE_NUMBER_READ_G` 宏解码（`rdd_data_structures_auto.h:1471-1482`） |
| image2 TX egress PD FIFO | RNR_MEM core2 + 0x2480 | phys 0x82242480，2×16B（0x20） | 打印 raw & `RDD_CPU_TX_DESCRIPTOR_DTS` 解码，确认是否为 tx_test 的 FPM bn/len/port |
| image2 TX egress credit table | RNR_MEM core2 + 0x21f0 | phys 0x822421f0，3×4B | 对照 p86/stock；若 t3 因 credit=0 停，会留在这里 |
| image2 TX ingress UPDATE/PD FIFO | core2 + 0x2400/0x24c0 | phys 0x82242400/0x822424c0 | 不属 q257，但可确认 image2 表布局/START 正常 |
| image2 t0 context | RNR_CNTXT core2 base+0x000 | phys 0x82258000，stride 0x80/线程 | 读 raw w0..w31；`swab32` 后核对 w1=R9=0x101、w2=R10=0x1b、w4=R11=0x23c0、w5=R12=0x39、w10=R16=0x09e40000；w0/w8/w9(R8/R14/R15) 与 stock 对照 |
| image2 t3 context | RNR_CNTXT core2 base+0x180 | phys 0x82258180 | 核对 w0=R8=0x2480、w1=R9=0x04d20101、w2=R10=0x21f00003、w10=R16=0x0a240000 |
| RNR2 CFG_CPU_WAKEUP | RNR_REGS core2 + 0x04 | phys 0x82282004 | 预期 6；只是配置字段，不能当 pending 位图 |
| RNR2 PC/status | 递归读 `ag_drv_rnr_regs_pc_status_get` 或 W1 | — | 需在 TX 前后短间隔采样；配合 `rnr_trace` 查 t0/t3 是否执行。p117 只有单次 pc=0x74f，不足以证明 |
| Dispatcher VIQ19（不是 VIQ28） | `ag_drv_dsptchr_credit_cnt_get(19, ...)`；queue mapping 19 | — | p117 之前只读 VIQ28（RX copy）；TX egress 用的是 VIQ19（`rdd_init.c:619-621`），应补读 VIQ19 credit/qsize/mapping（p117 仅读过 VIQ28） |
| DS TM q161 / BBH TX queue1 | 现有 `xrdp_m3_diag_tx_path`/lport 统计 | — | p117 BBH[0..7] 全 0；需要与 q257 path 同时读，排除 t3 后丢弃或 DS TM 未取包 |

注意：若用裸 `ioremap` 读 QM 0x82106000 区间，必须映射到至少 0x524 字节（0x6500+4*15=0x653c 附近），不要沿用 diag87 的 0x5000 映射长度（`xrdp_m3_diag87_qm` 的 QM_BYTES=0x5000 不覆盖 0x6000）。probe 现有 E6 走 `QM_BLOCK.addr[0]` 已映射的 RU block，是更安全的方式。

### 5.3 建议的最小观测序列（只读，不改队列/表）
1. 在 tx_test 前（q257 为空时）读 E6：`PDFIFO_PTR[257]`、`UPDATE_FIFO_PTR[4]`、t0/t3 context、SRAM 0x2480/0x23c0、VIQ19 credit。
2. 发 1 帧后立刻读同一组；再发 7 帧后再读。
3. 若 tx 后 `PDFIFO_PTR[257]` 非空或 `UPDATE_FIFO_PTR[4]` 非空：优先查 t0 是否被调度（rnr2 PC trace/context，以及 `0x822423c0` UPDATE 记录），并对比 stock 同位置。
4. 若两者都空但 BBH TX 仍 0：查 t3（PC=0x0A24 附近/是否读 VIQ19）与 dispatcher VIQ19 credit（0x822421f0）、DS TM q161。
5. 若 `UPDATE_FIFO_PTR[4]` 显示多条未消费且 t0 PC 卡在 `0x9E4` 或固件 wait：对比 stock 的 t0 context R8/R12/R15 与 `RDD_UPDATE_FIFO_ENTRY_DTS` 实际内容，考虑是否为 ACE 初始上下文差异或 QM update FIFO 写指针/格式问题。

## 6. 最小修改/后续验证建议

- **不改 QM group4/5 配置**：`data_path_init.c:2167-2188` 与 p117 live 均正确；`qm_enable_ctrl=0x307` 已开 dqm_pop。当前没有源码级别证据需要改这些值。
- **不改 image_2_context_set 的静态字段**：与 stock 同源码；在未拿到 stock t0/t3 运行态前，改 R15/R8 属于猜测。
- **不要用 `rnr2 wake=6` 判断 t0 未跑**；也不要尝试用 RNR wake 寄存器强制唤醒（源码无该状态寄存器，硬件路径不明）。
- **必须补的 probe 诊断**（不改变数据面）：
  1. 将 `xrdp_m3_diag_e6_qm_ptrs()` 扩到打印 q257/q258 的 `PDFIFO_PTR`、`UPDATE_FIFO_PTR[4]`/`[5]`、t0/t3 context raw+swab（当前 E6 只读 QM 指针，不读 context 与 SRAM 0x2480/0x23c0）。
  2. 在 `xrdp_m3_tx_frame()` 成功后增加一次性/条件式只读 dump（或 tx_test 前后调用）打印 `0x82242480` 2×16B、`0x822423c0` 8×4B、`0x822421f0` 3×4B、`0x82258000` t0/w0..31、`0x82258180` t3。
  3. 增加 VIQ19（CPU_TX_EGRESS）credit/mapping dump；现有 p117 仅打印 VIQ28（RX copy），不能替代 TX egress 的 credit 观测。
  4. 增读 DS TM q161 队列/调度状态与 BBH TX pending/`msgcnt`，确认 t3 后是否卡在调度/BBH。
- **建议的最小判断实验（下一版 ko）**：保持 `tx_test=1`、`recycle_rings=1`，运行后执行一次完整 `diag87`/E6（不要只走 tx_path）。若 `PDFIFO_PTR[257]` 与 `UPDATE_FIFO_PTR[4]` 在 tx 后仍非空 → 根因锁定 t0 未消费；若为空 → 根因在 t3/dispatcher/DS TM/BBH，再逐步补采对应表。

## 7. 局限与未证实项
- 未找到 QM/RNR 内部 RTL 或 runner 微码源码；`R12` 的门铃/链式唤醒含义、UPDATE FIFO 写入触发 t0 的精确时序为**文档+编码模式推断**，不是从二进制逆向所得。
- p117 没有 q257 的 E6 指针和 image2 t0/t3 上下文，因此无法在本报告中直接判定 8 帧是“t0 未消费”还是“t3/后级未完成”；这需要 5.2/5.3 的只读补采。
- p117 的 `bbh_tx[0..7]` 全 0 只能说明该时刻 BBH TX debug counter 为 0；不能单独定位丢包点；`lport[1] tx_pkt=42435` 是单次累计快照（`board-p117-insmod.txt:695`），需与发送前基线差值比对。
- 本报告没有改 probe 源码/ko，也没有进行板级写入。
