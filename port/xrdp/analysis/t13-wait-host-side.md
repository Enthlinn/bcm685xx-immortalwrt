# task-78：t13 CPU_RX_COPY 内部等待（blockA 0x1064 / blockB 0x10D8）的 host 侧资源、调用链与最小验证

日期：2026-12-25（只读分析；未改源码、未构建、未上板）
范围：`port/rdpa-core`、`port/xrdp/gen-src`、既有日志 `port/owrt-test/logs`；只写本文件。

## 0. 结论摘要

1. **host 不直接写 t13 的任何运行期表**。除 `0x13C8`（`rdd_cpu_rx.c:53-67` 写 host 中断地址）外，全仓对 `RDD_CPU_RX_SCRATCHPAD`/`RDD_CPU_RX_PSRAM_GET_NEXT_SCRATCHPAD`/`RDD_CPU_RX_COPY_DISPATCHER_CREDIT_TABLE`/`RDD_CPU_RX_COPY_PD_FIFO_TABLE`/`RDD_CPU_RX_COPY_UPDATE_FIFO_TABLE`/`RDD_CPU_RX_COPY_LOCAL_SCRATCH`/`RDD_CPU_RX_INTERRUPT_SCRATCH` 的引用只在自动生成的地址表/结构定义与 `rdd_runner_reg_dump_addrs.c` dump 描述里；没有任何 host 运行期访问者。启动期唯一统一清零是 `drv_rnr_mem_init()`（`rdp_drv_rnr.c:118-136`）把每个 core 的 RNR_MEM 0x0000..0x3FFF 清零（另清 RNR_CNTXT 0x800B）。
2. **t13/t14 的唤醒源不在 host 侧**：
   - t14：QM group8 的 `rnr_task=14`，`RNR_TASK` 文档原话 “Runner Task number to be woken up when the update FIFO is written to.”（`XRDP_QM_AG.c:2735-2741`）；由 QM 硬件在写 update FIFO 时唤醒。
   - t13：两条路径，① t14 清空 update FIFO 后用 `R12=0xD9=((13<<4)+9)` 的 `C2062E02` 软件唤醒；② VIQ28 dispatcher 的 credit/wakeup 消息，目标编码 `(0x13F0>>3)|(13<<12)=0xD27E`（`data_path_init.c:1546-1548`），由 dispatcher 硬件写 `0x13F0` 并唤醒 task 13。
   - host 的 `CFG_CPU_WAKEUP` 只用于 t3（`rdd_cpu_rx.c:243`）和 t4（`rdd_init.c:940`）；`0x1570/0xB00` 是 t3 的中断合并配置，不是 t13/t14 的条件；host ring ISR 也不唤醒 t13。
3. **p118/p119 证明 t14/t13 在 init 阶段确实执行过**：p118 初始化后 group8 update 指针 `upd8=0xC06`（wr=rd=6，t14 消费 6 条），q268 PDFIFO=`0x8`（wr8/rd0，2 entries 满）；p119 q268 计数 `tot_pkts=411, pushed=422, popped=13`。因此不能把现象描述为“t13 从未被调度”；更准确是 **t13 执行若干次后在自身的 blockA/blockB 内部等待处停住，当前 PD 未完成，PDFIFO 2 槽被占满，QM 随之停止向 q268 推进**。p104 的 trace `total_cnt=0` 是空闲窗口 + `dis_wakeup_log=1`，不能推翻这一点。
4. **blockA/blockB 的精确轮询对象无法在无 RNR ISA 文档条件下证明**（全仓无 ISA/反汇编器/模拟器；见 `t13-wait-decode.md`）。从 t13 的 host 预置寄存器与 rest 状态看，只可能是 `R11` 高/低半（0x13F0 credit 表 / 0x1480 PD FIFO）、`R14` 高/低半（0x13D0 PSRAM_GET_NEXT / 0x0400 scratchpad），或固件用立即数/绝对地址访问的共享 SRAM（如 0x1678 local scratch）。**t13 的上下文没有 ring descriptor、BBH/ITR 地址或 host buffer 地址**（`rdd_init.c:569-579`，p116 pre-enable 实测一致）。
5. **host 侧排除了“漏写 t13 表初值/漏配置 QM group8/VIQ28/context”**：stock 与 probe 的 QM/DQM/group8/VIQ28/context 静态值相同；PSRAM clock gate 写偏已被 p116 的 AG-VA 写回读成功排除；p116/p118/p119 已开启 recycle rings/kthread 仍冻结，故缺 recycle 闭环不是**首卡**。“credit=20 太低”也非常可疑：stock 在 credit=6 时也能排空（p112），且 p87 按大端语义把 credit/returned 改为 256/240 一致后仍无效果。
6. **当前最值得验证的是 t13 卡在哪个内部 wait，以及等待的是哪类硬件完成事件**：P0 用带流量窗口的 RNR trace（区分 0x1064 / 0x10D8 / 0x110C 及其他 PC）；P0 同时做只读快照（RNR1 0x13F0/0x13F8/0x13D0/0x0400/0x1678/0x16C0 + VIQ28 coherency/wakeup/threshold + BBH/PSRAM 计数）；P1 再按 trace 结果决定是查 PSRAM/BBH get-next 完成，还是查 dispatcher coherency/wakeup；credit 表数值实验排在 P2，必须按大端原始字写入，且只在可断电复位的前提下做。

## 1. 证据、对象与哈希

### 1.1 新读日志（sha256）

| 文件 | 关键内容 | sha256 |
|---|---|---|
| `port/owrt-test/logs/p118-run-console.txt` | probe `copystate[pre-enable]`、post-lport q268 PDFIFO=`0x8`、`upd8=0xC06`、DQM tokens/pushed/popped、VIQ28 credit=20、RNR1 状态、AG-VA clock gate 写成功 | `43bd63adb6dd45e5b2fa8af3a0f4b520e809d4f428f00d46ef16980a3d4e58d7` |
| `port/owrt-test/logs/p119-summary.txt` | recycle/feed 全开仍冻结；q268 PDFIFO=`0x109`、popped=13；copy_pd[2/3] VALID=1 | `2f78c1b078592ed8ef0b9c9ce288ee32d0300faed0c2c4cbb015c22b509fc5ff` |
| `port/owrt-test/logs/p119-insmod-slice.txt` | insmod 阶段 RNR1 regs/init 片段 | `000103adba199289b689f8b96c58f3df62d55a2893f39fa2b85d0223f0cde0ab` |
| `port/owrt-test/logs/p116-summary.txt` | AG-VA 写 PSRAM clock gate `0xC801` 回读成功；q268 仍冻结；0x400/0x13D0=0 | `58dfbe9e3891b94d8064cab8c9a6d2d0023eb34ebee45576f190a8951e5e9ace` |
| `port/owrt-test/logs/board-p116-load.txt` | `:128` stock core2 pre-enable ctx 真值；`:131-142` probe core1 t13/t14 pre-enable ctx 真值；`:148-149` rdp_block_enable 完成 | `0e8a07ea625eccf13bf3b3b923b78312a8d6d042dda649c2c8f92a16bcfa102f` |
| `port/owrt-test/logs/p112-stock2-boot-tool.txt` | stock int_connect/int_enable IER 位、`0x1570=500`、credit 动态 6→650、q268 排空 | `7369da70e9320dd5f27dc442cfdb036a5ca5620d9cde79efb08740f938425ebf` |
| `port/owrt-test/logs/p87poke-step3a.txt` | p87 对大端 credit 表的原始 readl/poke/回读值 | `1c172288bec44eba4f9e9a78a7e94848c3b8552c970a4dc692730274bf9ccec1` |
| `port/owrt-test/logs/p87poke-summary.txt` | 三次 poke 后 190s 内 0x13F0/0x13F4/0x13F8 均不被固件改写、popped 不动 | `b88efb523f6a9ec4eb496cff19a90e078296cc38ac20840c00e284cae417725f` |
| `port/owrt-test/logs/stock-copycredit-traffic.txt` | stock `0x13F4/0x13F8` 与 VIQ28 credit 的对应、0x13F0=0、0x1678 动态 | `daca5f4b5b38a46098ebb86880ae97876ba6f6df5ce6909c48c9980762e9d9c0` |

### 1.2 源码/固件对象（sha256）

- `port/xrdp/gen-src/rdp_subsystem/runner_fw_1.c`：`222720bc494c8ea2d049a22dc2491cd10c770762377f80ebb1bf54683dc686d4`（8192 words，image1 固件；反汇编/指令分析见 `port/xrdp/analysis/t13-wait-decode.md`，sha256 `deb54a6e85adb70cfef57f4c60e5c022cec3f7e78c2693d7b50facfa2ea0249a`）
- `port/rdpa-core/rdd/rdd_init.c`：`9ec483f4e45230be4f0a3c8867c43b428d3fbc354583b04a37b430a907effa08`
- `port/rdpa-core/rdd/rdd_cpu_rx.c`：`c84bfbe5d2e6bdb2d2a44103b9eeabe7128ff83e212053998c2e979ab05b37be`
- `port/rdpa-core/rdd/rdd_data_structures_auto.c`：`039e011fcaec18b60c04091033c0f42023ef1238137d25488516460b74fa9482`
- `port/rdpa-core/rdp_subsystem/data_path_init.c`：`8d8f4c22e0afa116d3824fa4394b494d1b52f95c3f6c02789bf49405225cb147`
- `port/rdpa-core/rdp_subsystem/rdp_drv_dis_reor.c`：`914ac432be3116b466577e1560049b5b1168e7b7698279a9dcf70abf74951473`
- 既有参考：`port/xrdp/analysis/rnr-fw-copy.md`（`9a530e10...`）、`bdmf-rnr-plan.md`（`94262cd2...`）、`t13-resource-review.md`、`rx-stall-rootcause.md`。

## 2. RNR1 目标表的 host 读写调用链与所有权

### 2.1 host 启动期对 RNR1 做了什么

1. `rdp_drv_rnr.c:73-82` `drv_rnr_cores_addr_init()`：`rdp_runner_core_addr[i] = RU_BLK(RNR_MEM).addr[i] + RU_REG_OFFSET(RNR_MEM,HIGH)`。core1 基址是 `RNR_MEM[1]=0x82220000`；所以 `misc sramr 1 0x400` 读的是 `0x82220400`，`misc sramr 1 0x18000` 读的是 `0x82238000`（RNR_CNTXT[1]）。
2. `rdp_drv_rnr.c:118-136` `drv_rnr_mem_init()`：对每个 core，`MEMSET` 清零 RNR_MEM 的 `mem_byte_num = 2*(RU_REG_RAM_CNT(RNR_MEM,HIGH)+1)*4 = 0x4000` 字节；清零 RNR_CNTXT 的 `0x800` 字节。**这是 host 对 0x400/0x13C8/0x13D0/0x13F0/0x1480/0x14A0/0x1678/0x16C0 的唯一批量初始化**。
3. `rdp_drv_rnr.c:138+` `drv_rnr_load_microcode()`：把 `fw_binary_0..4` 写 RNR_INST（逐字 `rev32`），与 RNR_MEM 表无关。
4. `rdd_init.c:927-944` `rdd_cpu_proj_init()`：只做 tc/vport/meter 初始化并 `ag_drv_rnr_regs_cfg_cpu_wakeup_set(..., CPU_RX_METER_BUDGET_ALLOCATOR_THREAD_NUMBER=4)`；**没有 t13/t14 wake**。
5. `rdd_init.c:970-1017` `rdd_data_structures_init()`：`rdd_local_registers_init()`（:977）生成并写 image1 全部线程 context（:495-588），`rdd_cpu_if_init()`（:979）写 0x13C8，最后 :1015-1017 enable q256/q267/q268 的 QM 队列。
6. `rdd_init.c:569-579` 给 t13/t14 预置：t13 `R16=(cpu_rx_copy_wakeup_request=0xD94)<<16`、`R14=0x0400|(0x13D0<<16)`、`R12=0`、`R11=0x1480|(0x13F0<<16)`；t14 `R16=(0xD5C)<<16`、`R12=((13<<4)+9)=0xD9`、`R11=0x16C0`。
7. `data_path_init.c:2252-2262` 配 QM group8：`start_queue=267, end_queue=268, pd_fifo_base=0x1480>>3, rnr_task=14, upd_fifo_base=0x16C0>>3, pd_fifo_size=2 entries, upd_fifo_size=8 entries, rnr_bb_id=runner1, rnr_enable=1`。`rdd_init.c:2085-2090` 配 q268：`copy_dec_profile=HIGH`、`ddr_copy_disable=HIGH(1)`、`wred=CPU_RX`；q267 的 `ddr_copy_disable=0`（`data_path_init.c:2092-2095`）。
8. `data_path_init.c:1544-1551` 配 VIQ28：target=`(0x13F0>>3)|(13<<12)=0xD27E`、guaranteed=`DSPTCHR_NORMAL_GUARANTEED_BUFFERS=16`（`rdp_drv_dis_reor.h:47`）、common_max=689。`data_path_init.c:1212-1224` 配 RNR DMA（PSRAM base=`phys>>20`、bufsize=`DMA_BUFSIZE_128`、static_offset=0）。
9. 直到 `rdp_block_enable()`（`data_path_init.c:2288-2342`）最后对 RNR 0..2 写 `rnr_enable=1`（:2339-2340）。**post-enable CPU 读 RNR_CNTXT/RNR_INST 返回固定 pattern**，不可作为 t13/t14 的真实 context；p116 `board-p116-load.txt:131-142` 是 enable 前真值（与 `rdd_init.c:569-579` 逐字段吻合）。

### 2.2 t13 相关 SRAM 表：定义、host 访问、实际 owner

| RNR1 地址 / 符号 | 大小/结构（`rdd_data_structures_auto.h`） | host 访问链 | 硬件/固件 owner | stock vs probe 观测 | 备注 |
|---|---|---|---|---|---|
| `0x0400` `CPU_RX_SCRATCHPAD` | `64×8B`（:2501-2514；`rdd_runner_defs_auto.h:220-221`） | 无。全仓无 `RDD_CPU_RX_SCRATCHPAD_*` 使用者；仅由 t1/t13 的 `R14` 低半传入 | RNR 固件 / PSRAM 路径 | p116 `0x400..0x430` 全 0；p118 同样 0 | t13/t1 共用；不是 host 写的表 |
| `0x13C8` `CPU_RX_INTERRUPT_ID_DDR_ADDR` | `8B`（:3216-3223） | **唯一直接 host 写**：`rdd_cpu_rx.c:53-67` 把 `UBUS_SLV.RNR_INTR_CTRL_ITR` 物理地址高低写入 `0x13C8` 和 recycle 的 ID 表 | 由 CPU_RX/CPU_RECYCLE 固件读后写 host 中断 ID | probe 读 `0x82d2a08c:0`（raw `8ca0d282 00000000`）；stock 同 | 不是 t13 表；t13 context 无此指针 |
| `0x13D0` `CPU_RX_PSRAM_GET_NEXT_SCRATCHPAD` | `4×4B`（:3230-3241） | 无 host 访问者；t1/t13 的 `R14` 高半=0x13D0 | RNR/PSRAM DMA 固件 | stock 空闲亦为 0；probe 0 | blockA/B 候选之一（“get next PSRAM buffer 完成/非空”） |
| `0x13EC` `CPU_RX_INTERRUPT_SCRATCH` | `4B`（:3262-3269） | 无 host 访问者 | 固件/中断合并路径 | p111 probe=0x01000000；stock=0 | 属 t3/t1 中断路径，t13 context 无引用 |
| `0x13F0..0x13FB` `CPU_RX_COPY_DISPATCHER_CREDIT_TABLE` | `3×4B`（:3276-3285），无字段名；另有 `0x13FC TASK_IDX`（:1435-1444） | host 不在表内写；VIQ28 `credit_cnt` 初值由 `rdp_drv_dis_reor.c:55` 写 0（是 dispatcher 寄存器，不是 RNR SRAM）；运行时由 dispatcher 硬件按 target=0xD27E 写 0x13F0 区 | **dispatcher 硬件** | stock：0x13F0=0、0x13F4(bswap32)=VIQ28 `CREDIT_CNT`、0x13F8 低 BE16=`(credit-16) mod 4096`、0x13FC=0；probe：20/4 冻结（p86/p118/p119） | blockA/B 候选之一；p87 大端 poke 后仍无效 |
| `0x1480..0x14BF` `CPU_RX_COPY_PD_FIFO_TABLE` | `4×16B`（:3483-3494）；q267=0x1480/0x1490，q268=0x14A0/0x14B0 | host 只通过 QM group8 配置 `pd_fifo_base=0x1480>>3`；不写表内容 | QM 硬件写；t13 读/清 VALID | p118 q268 PDFIFO=`0x8`（满 2 entries）；p119=`0x109`；copy_pd[2]/[3] `VALID=1` 冻结 | `first_level_q=268, second_q=272, len=60, bn=1, target_mem_1=1, abs=0` |
| `0x1678` `CPU_RX_COPY_LOCAL_SCRATCH` | `8B`（:3707-3716） | 无 host 访问者；t13 context 寄存器**没有**指向它的 R 寄存器 | 推断为固件按绝对地址/指令立即数访问（未证） | stock 动态（如 `4026aa04`→`809eb304`，且与 0x15F0 同步变化）；probe 冻结 `001d4e04 00010000` | 需 trace 证是否在 t13 路径上 |
| `0x16C0..0x16DF` `CPU_RX_COPY_UPDATE_FIFO_TABLE` | `8×4B`（:3765-3776；每项 `RDD_UPDATE_FIFO_ENTRY_DTS`，`rdd_data_structures_auto.h:1451-1482`） | host 只通过 group8 配置 `upd_fifo_base=0x16C0>>3`；不写表内容 | QM 写；t14 读/清 VALID | p118 `upd8=0xC06`（wr=rd=6）；probe diag 常打印的 `0x1540` 是 t2 的 update FIFO，不是本表 | t14 的消费对象；信号给 t13 的间接来源 |
| `0x15F0` `CPU_RX_LOCAL_SCRATCH`（2×8B） | 表定义; t13 无指针 | 无 host 访问者 | 推断固件/PSRAM 共享 | stock 动态；probe 冻结（`001d4206 44020100 100000c4 00000080`） | 不是 t13 上下文显式寄存器，但需观测 |

补充事实：

- **所有 t13 相关 `RDD_*_ADDRESS_ARR` 的全局搜索**（`port/rdpa-core` + `port/xrdp/gen-src/rdd`，排除 `rdd_data_structures_auto.[ch]` 与 `rdd_runner_reg_dump_addrs.c`）只命中 `RDD_CPU_RX_INTERRUPT_ID_DDR_ADDR_ADDRESS_ARR` 在两处 `rdd_cpu_rx.c:61-62`。其余 7 张表（0x400/0x13D0/0x13F0/0x1480/0x1678/0x16C0/0x13EC）**零 host 使用者**。
- host 对 `0x1570`/`0xB00` 的写确实存在，但在 `rdd_cpu_rx.c:226-248` `rdd_cpu_rx_interrupt_coalescing_config()`：写 `CPU_INTERRUPT_COALESCING_TABLE.timer_period` 与 `CPU_RING_INTERRUPT_COUNTER_TABLE[ring_id].max_size`，并在首调时只唤醒 `INTERRUPT_COALESCING_THREAD_NUMBER`（t3）。t13/t14 不读这两张表。
- `0x1470` recycle ring descriptor / `0x1670` recycle interrupt counter 由 `rdd_cpu_rx.c` 的 ring 初始化路径写（仅当 host ring17/18 创建时），属于 t12/CPU_RECYCLE，不是 t13 内部等待的输入。
- `0x13F0..0x13FC` 三字（+ TASK_IDX）无字段命名字段；stock 的实测只支持“word1=credit, word2=(credit-16)&0xfff, word0/word3=0”。**谁递增**：只有 VIQ28 dispatcher 的硬件 credit 消息与硬件返回路径（`XRDP_DSPTCHR_AG.c:1018-1033` 文档：CREDIT_CNT 累计 credit 送给 BBH/RNR，RNR 用它算可用 credit）。host 只在队列 init 把 dispatcher `credit_cnt` 置 0，从不写 RNR 0x13F0 表。

### 2.3 host 没做的初始化与 stock 额外动作（为什么不是“表初值缺失”）

- stock host 与 probe 的静态 QM/DQM/group8/VIQ28/VIQ28 target/guaranteed/common_max/context 完全相同（记录在 `stock-host-extra*.md`、`rnr-fw-copy.md` 与 p118 对照）。`data_path_init.c` 与 `rdd_init.c` 源码里也没有针对 q268 的额外表初始化。
- **逐项核对 stock 的 post-init 路径**（`rdpa_core_probe.ko` 对应的 `port/rdpa-core/rdpa` 源码）后，没有发现任何一项写 t13 的表：
  - `cpu_post_init_ex()`（`rdpa/rdpa_cpu_ex.c:1813-1830`）：仅 `rdd_rxq_map_alloc(cpu_data)` 与循环 `_cpu_tc_to_rxq_set()`（TC→RXQ 映射，属于 host CPU 对象/rxq 表），不碰 RNR1 的 0x400/0x13D0/0x13F0/0x1480/0x1678/0x16C0。
  - `cpu_attr_int_connect_write()`（`rdpa/rdpa_cpu_ex.c:614-630`）→ 首次调用 `cpu_rxq_feed_and_recycle_rings_init()`（`:507-611`）：建 `recycle_sysb`/`feed_sysb` kthread，创建 `FEED_RCYCLE_RING_ID`/`TX_RCYCLE_RING_ID`/`FEED_RING_ID`，使能 feed recycle/tx recycle 中断，设置 `sysb_recycle_to_feed_cb`；对 RNR SRAM 的影响仅限 ring descriptor / recycle 表（t1/t3/t12 路径）和 QM/DQM，不写 t13 表。
  - `system_post_init_ex()`（`rdpa/rdpa_system_ex.c:270-318`）：按 `cpu_reason_to_tc` 写 `rdd_ag_cpu_rx_cpu_reason_to_tc_set()`，并调用 `system_attr_clock_gate_write()` 配置各 block 时钟门控；不写 t13 表。p113 的 stock 调试 build 正是在这条 `system_post_init_ex`→`system_attr_clock_gate_write` 链上的 `ag_drv_bbh_tx_common_configurations_clk_gate_cntrl_get` 处发生了 external abort（p114 修复后才到 shell）；该崩与 t13 context 读取无关。
  - `system_post_init()`（`rdpa/rdpa_system.c:313-321`）只额外调用 `system_post_init_ex` 与 `system_attr_cfg_write_ex`（`rdpa_system_ex.c:135+` 写 system cfg），不触及 t13 表。
  - 其余 stock 差异（ring3/4、feed16 IRQ 等）都在 CPU ring/中断初始化路径；它们能让 host 收发启动，但没有一条写 t13 的 0x13F0/0x1480/0x16C0/0x0400/0x13D0。
- stock 相比 probe 多出的 host 流程主要是：ring17/18 + feed/recycle kthread、ring3/4、feed16 IRQ 使能、`cpu_post_init_ex`/`system_post_init_ex` 等。**p116 已开 recycle rings/kthread 且 ring3 收到 2 个 boot 包仍冻结**；p118/p119 亦同。因此这些缺失不能解释 t13 的**首次**内部等待（它们更适合解释长期运行后回收/feed 断流）。
- p118 的 `feed16 fill_calls=1463 filled=1 short=1463` 不是 feed 故障：`rdp_cpu_ring_buffers_init()`（`rdp_cpu_ring_inline.h:545-636`）会预填 `num_of_entries-1` 条使 ring 近满；`rdp_cpu_fill_feed_ring()`（`rdp_cpu_ring.c:1113-1147`）检测 `(write+1)%num==read` 即返回 NO_MORE，因此每次尝试通常只成功 1 条，其余计入 short。

## 3. 唤醒与中断：谁能让 t13/t14 离开 WAIT

### 3.1 t14（CPU_RX_COPY_UPDATE_FIFO）

- 唯一配置点：QM group8 `rnr_task=14`。`XRDP_QM_AG.c:2735-2741` 对 `QM_RUNNER_GRP_RNR_CONFIG_RNR_TASK` 的说明：写 update FIFO 时唤醒该 task。事实链：QM 把新 PD 写入 PDFIFO 后，用 update FIFO 通知 t14；t14 的循环 0xD5C..0xD90 消费 8 项 update entry，fallthrough 到 `0xD80 C2062E02`（用 `R12=0xD9` 唤醒 t13），再 `WAIT 0xD88→0xD5C`。p118 的 `upd8=0xC06`（wr=rd=6）证明 t14 至少被唤醒并消费 6 条。
- update entry（大端 `RDD_UPDATE_FIFO_ENTRY_DTS`，`rdd_data_structures_auto.h:1451-1482`）：raw byte0 bit7 = VALID（BE32 bit31）；byte0..1 的 bits0..13 = `pd_fifo_write_ptr`；byte2..3 bits0..8 = `queue_number`。每项表示某队列的 PDFIFO 写指针推进事件，可覆盖多个 PD，不是“每个 PD 一个 ack”。

### 3.2 t13（CPU_RX_COPY）

- t13 的唤醒输入：
  1. **t14 软唤醒**：`C2062E02` + `R12=0xD9=((13<<4)+9)`。vendor 的 `THREAD_WAKEUP_REQUEST(x)=((x)<<4)+1`（`vendor/.../rdd_runner_defs.h:152-158`）和 `SELF_FIRMWARE_WAKEUP_REQUEST_BIT=2`；所有 update-FIFO→consumer 线程的 R12 都是 `(consumer<<4)+9`（bit3 变体，精确语义无文档，但 0xD9 与 task13 的对应是确定的）。
  2. **VIQ28 dispatcher credit/coherency 唤醒**：`QUEUE_MAPPING_CRDT_CFG_TRGT_ADD` 文档（`XRDP_DSPTCHR_AG.c:1133-1142`）说 RNR 场景 27:16=RAM address、31:28=task number；实际 `data_path_init.c:1546` 的最常见 16-bit 编码是 `(ram>>3)|(task<<12)`，VIQ28 得到 `0xD27E`（ram 0x13F0，task 13）。`data_path_init.c:1547` 传 `DSPTCHR_NORMAL_GUARANTEED_BUFFERS=16`、common_max=689。`rdp_drv_dis_reor.c:55` 把 0..31 队列的 dispatcher credit_cnt 清 0；`rdp_drv_dis_reor.c:146-207` 的 VIQ 配置**没有写 `WKUP_THRSHLD`**（`:161 TODO`）。
- dispatcher 文档语义（这是“唤醒”与“credit”耦合的关键）：
  - `CREDIT_CNT`（`XRDP_DSPTCHR_AG.c:1018-1033`）：“Holds ... accumulated credits. this is sent to the BBH/RNR. BBH disregards ... RNR uses it to calculate the amount of available credits.”
  - `CHRNCY_CNT`（`XRDP_DSPTCHR_AG.c:1038-1045`）：“BBH sends a coherency message per PD. Coherency messages are counted and only if there is at least 1 coherency message can a PD be forwarded to the RNR for processing.”
  - `WKUP_THRSHLD`（`XRDP_DSPTCHR_AG.c:3019-3033`）：“Once number of Guaranteed buffer count crosses the threshold and there is a pending wakeup request, the dispatcher will issue a wakeup message to the appropriate runner according to a predefined address configuration.”
  - `WAKEUP_CONTROL_WKUP_REQ`（`XRDP_DSPTCHR_AG.c:8121-8139`）：“Bit per queue, wakeup request from RNR to a specific Q. Once a wakeup request message is sent to dsptchr it will be latched until the amount of credits pass a threshold.”
  事实：dispatcher 的 credit 计数是 **RNR 侧递增可用 credit** 的输入；`0x13F4=bswap(CREDIT_CNT)` 在 stock 随流量增长（6→138→496→598→650），在 probe 停 20。`rdp_drv_dis_reor.c` 未设置 `WKUP_THRSHLD`，因此无法从驱动源码确认其有效阈值/默认值；需读 VIQ28 `+0x774`。
- host 对 RNR `CFG_CPU_WAKEUP` 的写（p92 写 1/13 与 1/14 后回读保持）没有让 t13 前进一步；这与“t13 不是停在外层 WAIT 0x110C，而是已进入内部 wait 0x1064/0x10D8；或单次 host kick 被内部等待吞掉/无可用资源”一致，不能据此排除唤醒链。

### 3.3 host IRQ 边界

- `0x13C8` 和 `CPU_RECYCLE_INTERRUPT_ID_DDR_ADDR`（`rdd_cpu_rx.c:61-65`）是 RNR 主动向 host 写中断 ID 的目的地址（指向 UBUS_SLV 的 ITR），不是 host 给 RNR 的唤醒通道。
- host 侧已有中断映射：p112 stock `int_connect q3 rdd_rxq3 irq39`，`int_enable` 对应 ring4/3/17/18 的 IER（`0x00060010/0x00060018/0x00020018/0x00060018`）。这些只唤醒 host CPU（t1/t3 路径），不会唤醒 t13。t13 的 context 中没有 ring descriptor/ITR 指针，**t13 无法直接触发 host IRQ**；它只能通过 RNR 内部状态/credit 反馈影响上游。

## 4. blockA / blockB 与“消费若干 PD 后卡住”的资源条件

### 4.1 指令事实（详见 `t13-wait-decode.md`）

- t13 入口 0xD94，主循环 `0x110C WAIT→0xD94`；内部轮询：blockA `0x1064..0x1088`（`0x1080 WAIT→0x1064`），blockB `0x10D8..0x10F8`（`0x10F4 WAIT→0x10D8`）。
- blockA：`B1100004 32A5C026 32D5C045 B0F07124 12 053404 06800423(→0x108C) 82A6A020 8AA53E09 24010647(WAIT→0x1064) CC07800D FC`。blockB 平行：`3285C026 32A5C045 B0907124 12042804 06800440(→0x1100) 82852020 8A843E09 24010D87(WAIT→0x10D8) CC04800D FC`。两者都用立即数 `0x712`（1810），失败/忙路径是 `82..2020`+`8A..3E09`+WAIT，成功/就绪分别跳 0x108C / 0x1100（→回 0xD94）。
- 无 RNR ISA/ACE 文档与反汇编器（全仓搜索 + web 搜索均无）；以上操作码语义是结构/模式推断（WAIT=0x24、NOP=0xFC、条件分支高字节 0x06、疑 call=0x07、疑 wakeup=0xC2）。**不能把 `0x712` 当成地址**；也不能直接把 `0x82/8A` 对应到某个表。

### 4.2 从 host 预置寄存器可确定的访问面

p116 pre-enable 实测（`board-p116-load.txt:131-142`）与 `rdd_init.c:569-579` 一致（raw 为 CPU little-endian readl，需 bswap32 得逻辑值）：

| 线程 | raw word4/5/8/10 | 逻辑值 |
|---|---|---|
| t13 | `8014f013 / 00000000 / 0004d013 / 0000940d` | R11=`0x13F01480`（PD FIFO 0x1480 + credit 0x13F0）；R12=0；R14=`0x13D00400`（PSRAM_GET_NEXT 0x13D0 + scratchpad 0x0400）；R16=`0x0D940000`（入口 0xD94） |
| t14 | `c0160000 / d9000000 / 00000000 / 00005c0d` | R11=`0x000016C0`（update FIFO）；R12=`0x000000D9`（唤醒 t13 的请求值）；R16=`0x0D5C0000`（入口 0xD5C） |

结论（事实）：t13 能直接寻址的 SRAM 状态集合就是 {0x13F0 credit, 0x1480 PD FIFO, 0x13D0 PSRAM_GET_NEXT, 0x0400 scratchpad}；若 blockA/B 访问其他 SRAM（如 0x1678/0x15F0），只能通过绝对地址立即数或未在 context 中保存的方式，**没有证据**。t13 没有 ring descriptor/BBH/ITR/host buffer 地址。

### 4.3 候选等待资源排序（按现有证据）

| 优先级 | 假设 | 支持证据 | 反证/削弱 | 需要的判定实验 |
|---|---|---|---|---|
| **P0** | blockA/B 等待 PSRAM/BBH get-next clone/完成事件（`0x13D0` / `0x0400` / 可能 `0x1678`） | t13 的 R14 显式绑定 0x13D0 与 0x0400；`0x1678` stock 动态、probe 冻结；p116 AG-VA 已排除 clock gate；q268 在 `copy_dec_profile=HIGH` + `ddr_copy_disable=1` 下必须经 RNR copy 路径，PSRAM 是其中间层 | stock 空闲时 `0x13D0=0` 且 `0x0400=0`，单独快照不能证明；0x1678 不在 t13 context | 带流量 trace 得到停住 PC；在 trace 窗口同步读 0x13D0/0x0400/0x1678；查 BBH/PSRAM get-next 计数 |
| **P1** | blockA/B 等待 dispatcher coherency/credit 消息或可转发 PD（`0x13F0` 表 / VIQ28 `CHRNCY_CNT` / `WKUP_THRSHLD`） | t13 的 R11 显式绑定 0x13F0；VIQ28 文档明确 CREDIT/COHERENCY/WAKEUP 是 RNR 可用 credit 与唤醒输入；probe VIQ credit 恒 20，stock 动态；驱动没写 `WKUP_THRSHLD`；p87 credit 被改大仍无效，说明可能缺 coherency/wakeup 而非数值 | p87 把 credit/returned 改成 256/240 一致后仍无进展；stock 在 credit=6 时仍能排空，所以简单“credit>=16”不成立；p92 host wake 无效 | 读 VIQ28 `+0x3F0`(CHRNCY_CNT)/`+0x770`(WKUP_REQ)/`+0x774`(WKUP_THRSHLD)；结合 trace 看是停等还是唤醒丢失 |
| **P2** | 注册/coherency 源（BBH RX）未向 q268 提供足够 coherency，导致 dispatcher 不转发 PD 给 RNR | VIQ28 文档“只有至少 1 个 coherency 才能转发 PD 给 RNR”；probe 的 q268 push 正常（PDFIFO 满），但 t13 停住；stock 排空 | probe 初始 5~13 个 PD 确实被 t13 消费，说明早期 coherency 足够；如果 tracer 显示停在 blockA/B 而非外层 WAIT，则 coherency 不足无法直接解释已开始的 PD 内部等待 | 读 VIQ28 coherency 计数随 host ARP 的变化，与 PDFIFO update 事件对齐 |
| **P3** | host 未配置/未运行某个 ring/buffer 回收闭环，间接耗尽 RNR 侧可用 buffer | stock 多 ring17/18/feed 等；probe 早期缺 | **p116/p118/p119 已开启 recycle_rings/ring34 仍冻结**，故不是首卡；t13 尚未把包交给 host，host 也无线索回收这些 PD | 只作为后续持续运行必须补齐项，不作为当前首卡修复 |

对“消费若干 PD 后卡住”的机制，事实层面的自洽解释是（推断，待 trace 确认）：t13 在某个成功复制的 PD 进入 blockA/B，等待一个 **RNR 侧硬件/固件事件**；该事件未发生，因此它不回到 0xD94 读取下一个 PD，也不释放当前 PD；PDFIFO 2 槽随之被占满（q268 PDFIFO=`0x8`/`0x109`，wr-rd=2 entries），QM 因为 PDFIFO full 不再 pop 新包/不再产生 update entry，形成上游冻结。credit 停 20、`0x1678` 停住更可能是 **t13 停摆的结果/同一闭环断开**，而不是独立的 host 初值 bug。

### 4.4 p87 的大端解释（避免误判）

`p87poke-step3a.txt` 中 host `readl` 看到 raw `0x14000000`，对应内存 bytes `[00,00,00,14]`，按设备大端逻辑是 20；poke 写 `0x00010000`（bytes `[00,00,01,00]`）后逻辑 credit=256；同时 `0x13F8` 仍是 raw `0x00000400`（低 BE16=4=20-16），之后 step3b 才把它改成 raw `0x0000F000`（低 BE16=240=256-16）。两者一致保持 190s，仍无进展。这说明：① host 应当用 `writel(swab32(logical_credit))` 和 `0x13F8` 的低 BE16 写；② 即使 credit/returned 数值足够且一致，t13 也没动，故 **纯 credit 数值不足不是充分解释**。

## 5. stock / probe 对照（与 t13 卡点直接相关）

| 观测项 | stock (k618p65/p112) | probe (p116/p118/p119) | 结论 |
|---|---|---|---|
| q268 PDFIFO | idle `0x808`（wr=rd=8 空）→ traffic 排空为 0/回到空 | init/post-lport `0x8`（wr8/rd0，满）或 `0x109`（wr9/rd1，满） | probe 2 entries 卡满；t13 未消费完 |
| group8 update FIFO | wr/rd 随流量推进 | `0xC06`（wr=rd=6） | t14 被调度过；随后无新 update（PDFIFO 满） |
| q268 popped | 持续增长至约 934+ | 8（p118）/13（p119）后冻结 | t13 实际执行过，随后卡在内部 |
| VIQ28 CREDIT_CNT | 6→138→496→598→650 动态 | 恒 20 | 上游 credit 反馈停止/未产生 |
| RNR1 0x13F4/0x13F8 | bswap=credit/(credit-16) | 20/4 冻结 | 与 VIQ 一致；同一冻结表现 |
| RNR1 0x13F0 | 0 | p87 poke 后保持 1 达 190s | 固件未写/未使用？至少未改变它 |
| RNR1 0x13D0 / 0x0400 | 0（空闲样本） | 0 | 无区分度，需 trace 窗口 |
| RNR1 0x1678 | 动态（与 0x15F0 同步变化） | 冻结 `001d4e04 00010000` | stock 复制/回收路径在跑，probe 停；需确定 owner |
| PSRAM clock gate 0x8268000C | p112 物理窗口读到 PSRAM 数据（窗口别名未决） | p116 用 AG-VA `0xffff80008468000c` 写 `0xC801` 回读成功 | clock gate 不是 probe 首卡 |
| ctx pre-enable t13/t14 | 同源码定义（p113 image2 真值校验写法） | p116 真值与 rdd_init.c:569-579 完全一致 | context 写入正确 |
| host IRQ | ring0/3/4/17/18 等，t3 活跃 | ring0/3/34 有中断；t3 活跃 | host IRQ 不覆盖 t13 |
| recycle rings | 有 | p116/p118/p119 已开仍冻结 | 不是首卡 |

## 6. 最小验证实验（按优先级）

### E0（P0，只读，无需改代码）—— 带流量快照 + 修复读法

目标：在 q268 live freeze（有 host ARP 流量）时，同一时刻抓齐 t13 可访问的 SRAM/VIQ28 状态，排除“快照间变化/地址读错”。

1. 用 probe 现有的 core1 RNR_MEM 读取路径（`RNR_MEM[1] phys=0x82220000`，即 `misc sramr 1 <offset>` 或 probe 的 `xrdp_m3_diag_rnr_core1_mem`），**只读**：
   `0x13F0..0x13FC`（4 words）、`0x13D0..0x13DC`（4 words）、`0x0400..0x043F`（8 words）、`0x1678`（8B）、`0x16C0..0x16DF`（8 words）、`0x1480..0x14BF`（16 words）。
   注意：不要用 `misc sramr 1 0x18000+` 读 post-enable context（返回固定 pattern）；不要用 `misc mr/mw` 物理地址（裸 VA 解引用会 Oops）。
2. 只读 VIQ28 与 QM/DQM：
   - QM q268 `PDFIFO_PTR` `0x82106430`；group8 update ptr `0x82106520`；DQM 全局 `0x8218004c`（tokens/pushed/popped 的地址以现有 diag 为准）。
   - VIQ28（DSPTCHR base `0x82d20000`）：`+0x370` Q_INGRS_LIMITS（credit/common_max/guaranteed）、`+0x3F0` Q_INGRS_COHRENCY、`+0x470` QUEUE_MAPPING_CRDT_CFG（target 编码 `0xd27e`）、`+0x770` WAKEUP_CONTROL_WKUP_REQ、`+0x774` WAKEUP_CONTROL_WKUP_THRSHLD。
   - RNR1 regs：`+0x04` CFG_CPU_WAKEUP、`+0x5C` CFG_PC_STS、`+0xB0` CFG_PROFILING_STS（RNR_REGS base 0x82281000；driver/rnr get 只读命令也可用）。
3. 判读：若 VIQ28 `CHRNCY_CNT`/`WKUP_REQ` 在流量下增长而 t13 PC 仍在 blockA/B，则问题在 RNR→dispatcher 或 RNR 内部；若 coherency 不增长，则上游 BBH/queue 转发链断路。

### E1（P0，probe 一个小只读 patch）—— 修正 diag 误标签并增加关键表

现有 probe 相关代码位置：`port/xrdp/xrdp_m3_probe_main.c:4470-4555`（core1 RNR_MEM diag）、`:5196-5322`（pre/post-lport copystate）。

- 把 `p119` 中 `upd_fifo[0x1540]` 的读取改为 group8 的 `0x16C0`（`0x1540` 是 t2 `CPU_RX_UPDATE_FIFO` 的表，误导根因判断）；把 `wake_req[0xD94/0xD5C]` 的标签改成“RNR_MEM data @0xD94/0xD5C（非事件寄存器；这是固件入口偏移）”，或者直接删除。
- 在现有 2s/10s diag 输出中增加（全部只读）：`0x13F0..0x13FC`、`0x13D0..0x13DC`、`0x0400` 前 8 words、`0x1678` 8B、`0x16C0` 8 words、VIQ28 `+0x3F0/+0x770/+0x774`、`rnr1 cfg_pc_sts/cfg_profiling_sts`。不增加任何写操作。
- 这是最小 patch；无需改数据面/驱动初始化。

### E2（P0，最关键的区分实验）—— 流量窗口 RNR trace（t13 与 t14 分开）

现有 `port/xrdp/pcsample` 与 `t13-trace-plan.md` 的经验：idle 窗口 trace 是无效的（p104 total_cnt=0；p112 stock trace13 为空）。步骤：

1. 触发持续 host ARP 流量（或至少连续发出能进入 q268 的帧，确认 q268 pushed 增长）。
2. 立即对 core1 task13 开启 RNR trace（`rnr_trace_ms` 建议 2000~5000，`rnr_trace_mode=1`，`rnr_trace_task=13`，`rnr_trace_wakeup_log=1`；按现有 sysfs 接口/`t13-trace-plan.md`）。
3. 读取 trace：重点看 `task=13` 的 PC 分布与最后一个 PC：
   - 若停在 **0x1064 附近** → blockA；若停在 **0x10D8 附近** → blockB；若停在 **0x110C / 0xD94** → 外层 WAIT（未被唤醒/唤醒丢失）；若根本没出现 task13 → 连入口都没到。
4. 另做一次 `rnr_trace_task=14`（同样带流量），确认 t14 是否被 QM update FIFO 唤醒。
5. 若 trace 硬件/驱动不支持 task 过滤，退化为全 task trace + 在 host 侧记录 q268 push 周期脉冲，排除 idle 段；不要重复 p104 的 idle-only 误判。

### E3（P1，仅在 E0/E2 指向 credit/coherency 后，字节正确的 credit 表实验）

风险：会修改 RNR SRAM 的 dispatcher credit 表；只应在可断电复位、且知道 p87 已做过类似操作的前提下执行，不作为第一步。

- 目标：验证 t13 是否停在“可用 credit/returned credit 数值不足”这个条件。
- 写入必须按设备大端：host `writel(value, base+offset)` 写入的是 LE 数值 value 到内存，设备读到的是 `swab32(value)`。
  - 示例（逻辑 credit=700，超过 stock 实测最高 650）：`0x13F4` 写 `writel(0xbc020000, base+0x13F4)`（bytes `[00,00,02,bc]` → BE 0x2bc=700）；`0x13F8` 写 `writel(0x0000ac02, base+0x13F8)`（bytes `[02,ac,00,00]` → 低 BE16=0x2ac=684=700-16）。
  - 先用逻辑 credit=256/returned=240 的已知值做对照（与 p87 一致）：`0x13F4` 写 `writel(0x00010000, ...)`（bytes `[00,00,01,00]` → BE 0x00000100=256）；`0x13F8` 写 `writel(0x0000f000, ...)`（bytes `[00,f0,00,00]` → 低 BE16=0x00f0=240）。
  - 是否同时写 `0x13F0` 未证；p87 把逻辑 1 写到 `0x13F0` 未改变行为。建议只测试 `0x13F4/0x13F8` 成对值，不改 `0x13F0`，并在实验前/后抓 `0x13F0`。
- 判读：若 700/684 后 t13 恢复并 PDFIFO 排空，则 credit 数值是限制条件（但还需解释为何 stock 在 6 时也能动）；若仍不动，则 credit 数值非阻塞点，回到 E2 定位的 blockA/B 实际资源。

### E4（P1，仅在 E2 指向 PSRAM/BBH 时）

- 在 trace 窗口同步读 `0x13D0/0x0400/0x1678`，并比较读前后是否变化；若能访问 BBH/PSRAM 计数器（stock `misc` 或 probe 现有 AG-VA 读），比较 q268 包量、BBH/PSRAM get-next/free 计数。
- 复核 `rdd_init.c`/`data_path_init.c` 中 RNR DMA PSRAM 配置是否 W1C/readback 与 stock 相同（p1224 `drv_rnr_dma_cfg`），以及 PSRAM `MEMORY_DATA` 物理窗口是否被 `0x8268000C` 写别名（p112 遗留问题）。

### E5（P2，后续）—— host 侧补全不是首卡，但需保留

- 保持 `recycle_rings=1`、ring34、feed kthread、ring17/18 与 feed16 IRQ 等闭环；验证 `0x1470/0x1670`、`0x3000` ring descriptor 与 p119 无 WARNING（`diag_feed_ring` 的 `ioremap(0xbdc0000)` 是 probe bug，应修）。

## 7. 未决与需要纠正的既有表述

1. **没有 RNR ISA 文档**，blockA/B 每条指令的具体操作数（哪个寄存器做地址、比较对象是 `0x13F0` 还是 `0x0400`）无法最终定论；只能通过 E2 trace 的停留 PC + 现场数据闭合。
2. **p119 的两处 diag 误导**：`upd_fifo[0x1540]` 是 t2 `CPU_RX_UPDATE_FIFO`，不是 t14 的 `0x16C0`；`wake_req[0xD94/0xD5C]` 是 probe 读 RNR_MEM 数据区 offset 0xD94/0xD5C（显示 `ffffffff`），不是 RNR 事件寄存器，也不是 RNR_INST 指令内存。任何基于这些标签的“t14 没消费/唤醒寄存器未置位”结论都不可靠。
3. **t13/t14 不是从未调度**：p118 `upd8=0xC06` 与 p119 `q268 popped=13` 证明运行过；p104/p112 的 idle trace/pcsample 的 0 样本不能否定这一点（`dis_wakeup_log=1` 与空闲窗口）。
4. **“credit=20 太低”目前不被支持**：stock 在 credit=6 时也正常排空；p87 逻辑 256/240 一致后仍无效。VIQ28 的 coherency/wakeup 状态比单纯 credit 数字更值得先读。
5. **p112 的 0x8268000C 窗口别名**仍未解释清楚，但 p116 已用 AG-VA 写 `0xC801` 回读一致且 q268 仍冻结，故它不是 t13 首卡的必要解释；不要再用“PSRAM clock gate 写错”作为首要假设。
6. `0x1678`/`0x15F0` 的 owner 未证；`0x1678` 不在 t13 上下文显式寄存器集中，但 stock 动态 vs probe 冻结使它成为 E2 trace 窗口的高价值观测点。

## 8. 给下一班的最短行动清单

1. 先跑 E2（带流量的 task13 trace，必要时 task14 trace），拿到停住 PC；这是唯一能把“wait on credit / wait on PSRAM / wait on coherency / 唤醒丢失”区分开的证据。
2. 同窗口跑 E0/E1 的只读快照（修正 0x16C0 与 0xD94/0xD5C 标签，增加 VIQ28 `+0x3F0/+0x770/+0x774` 与 `0x1678/0x13D0/0x0400`）。
3. 若 trace 指向 blockA/B 且 VIQ 的 coherency/wakeup 无变化，优先查 BBH RX/PSRAM→dispatcher 的 PD 转发/coherency 链（P0/P2）；不要在 host 侧新增对 t13 表的直写。
4. 只有前述步骤指向 credit 数值时，才做 E3 的成对大端写入，并在实验前后保存完整快照。

---

**验证说明**：本报告全部路径相对 `/home/enthlinn/BGW320`；sha256 为本次分析时读取的文件摘要。`t13-wait-decode.md` 给出 t13/t14 固件指令的逐条 dump/模式推断；`bdmf-rnr-plan.md` 给出 stock shell 安全命令矩阵与 post-enable CNTXT pattern 的证据；`rnr-fw-copy.md` 给出 t13/t14 与 QM/DQM 的早期证据链。
