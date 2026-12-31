# BGW320 6.18 XRDP M7 有线 RX：q268(CPU_RX_COPY_NORMAL) 冻结、copy 路径与 QM ISR bit10 分析

> 范围：离线源码 + p84–p87 peek/diag 日志；不接触板子、不运行探针。  
> 证据标注：`VERIFIED`=源码/日志直接可证；`STRONG`=多条观测互证；`HYPOTHESIS`=需下一次 peek/AB 验证。  
> 同目录参考：`cfe-ref.md`（旧 CFE 对照）、`host-init-diff.md`（host 初始化差异）、`recycle-ring-plan.md`（recycle ring 方案）。

## 0. 给 lead 的短结论（对应 m01866 / m02217 提问）

1. **QM ISR bit10 不是根因。** 它只是锁存（latched）状态位：`TARGET_MEM_ABS_CONTRADICTION` = PD 的 target_mem=1(PSRAM) 同时又带 absolute address。健康 stock 全量栈日志里同一位也是 1（`stock-idle`/`copycredit`：ISR@0x82100400=`0x400`、IER=0）。probe 的 RX PD 与 stock oracle3 RX PD 都是 `target_mem_1=1,target_mem_0=1,abs=1`，且 bit10 之外 ISR 没有其它位。**不要围绕 bit10 改代码，也不要清 ISR 当作修复。**
2. **q268 的 QM/DQM/group8/VIQ28 静态配置与 stock 完全一致**：q268 DQM `cfga=0x00606480/cfgb=0x80000000`、QM en_ctl=`0x307`、group8 `start267/end268/pd_fifo=0x1480/upd_fifo=0x16c0/rnr_task=14/bb=1/en=1`、VIQ28 target=`0xD27E`/dest=reorder/delayed=1/guaranteed=16，probe 与 stock 相同。
3. **冻结点已缩到 group8 → runner t13/t14 的下游**，而不是 QM 不愿 pop：
   - 冻结时 q268 DQM `pushed=0x804(2052)`、`popped=0x10(16)`、`tokens_used=0x133(307)`、`valid` 持续增长；QM 侧 q268 `not_empty=1,pop_ready=1,full=0`，q268 `pddrop/drop=0`（不是 PD FIFO 丢包）。
   - group8 的 `COPY_PD_FIFO(0x1480)` 给 q268 的两个槽位是 `0x14a0/0x14b0`（e2/e3）；probe 在冻结后 **两槽都是 VALID=1 的待处理 PD**（raw w0=`0x00861085`，按 accessor `VALID`=byte0 bit7=1；`FIRST_LEVEL_Q`=268）。stock 空闲快照 e2/e3 的 w0=0（VALID=0）。
   - `COPY_UPDATE_FIFO(0x16c0)` probe/stock 都是全 0；它可能被 t14 清空，也可能 QM 未写，单看 0 不能证明 t14 从未运行，需要读 QM `UPDATE_FIFO_PTR` RAM（见 §4）区分。
4. **`0x13f0/0x13f4/0x13f8` 不是控制寄存器，不能靠 poke 解锁。** 0x13f4 是 dispatcher VIQ28 信用计数的 runner 侧镜像：root 是 `VIQ28 Q_INGRS_LIMITS@0x82d20000+0x300+4*28` 的 bits20-31。p87 直接改 SRAM 0x13f0/4/8 后，VIQ28 `lim` 仍 `0x014042b1`(credit=20)、DQM popped 仍 0xa、q268 valid 继续涨，**已实验证明 SRAM 不是控制源**（p87poke logs）。
5. **credit 低不是异常。** 健康 stock 运行中 VIQ28 credit 可以是 6/138/496/598/650；`0x13f4` = BE32(credit)，`0x13f8` = (credit - guaranteed16) mod 4096（BE16）。probe 的 `20/4` 落在健康范围，且是 t13/t14 不走之后“信用不归还”的结果，不是原因。
6. **最可疑的根因（STRONG/HYPOTHESIS）**：probe 只创建 `ring0(64)` + `feed ring16(16384)`，没有 stock host 栈的 **CPU RX 数据环 3/4、FEED_RCYCLE ring17、TX_RCYCLE ring18，以及 host recycle/feed kthread**；当 q268 需要 host-copy 路径搬运/回收（PSRAM→DDR 拷贝、释放 buffer、补 feed）时，open 的 runner microcode t13/t14 在初始资源耗尽后停住，group8 两个 PD 槽占满，QM 无法继续从 DQM pop，q268 因此积压。**证据是“静态 host 初始化缺口+下游两槽 VALID 占满”，但“究竟是哪一条 host 资源（recycle buffer / feed / 数据环 / ffc=0 / PSRAM pool）令 t13 停”仍需 §4 的下一次 peek 或 A/B 确认。**
7. **最小可验证改动顺序**：先只加可观测点（不改功能）确认 t13/t14 的 PC/上下文和 group8 实时状态；再 A/B 打开 recycle ring17/18 + host kthread + data ring3/4；再 A/B 试 stock 有而 probe 没有的 `ffc=1` 与 `system_attr_cfg_write_ex`。**不要改** q268 `ddr_copy_disable=1`（stock/CFE 正确配置）、不要写 0x13f0/0x13d0/0x1480/0x16c0、不要硬编码 stock 动态 scratch/credit 数值。

## 1. QM ISR bit10：定义、描述符字段、谁置位、为什么不是根因

### 1.1 位定义与掩码
- `port/rdpa-core/rdp_subsystem/xrdp_drv_qm_ag.h:577-640`：QM IRQ status/error 位表；`QM_TARGET_MEM_ABS_CONTRADICTION`（bit10）原文：**“A PD was marked with a target_mem=1 (located in PSRAM) and on the other hand, the absolute address indication was set.”** 相邻 bit11 是 `TARGET_MEM_FORCE_COPY_CONTRADICTION`（target_mem=0(DDR)+force_copy）。
- `port/rdpa-core/rdp_subsystem/XRDP_QM_AG.c:3284` 与 `port/xrdp/gen-src/rdp_subsystem/xrdp_drv_qm_ag.h:598-602` 同定义；`port/rdpa-core/rdp_subsystem/XRDP_AG.h` 中 QM ISR mask `0x00000400` shift=10（BCM6858 见 `xrdp_drv_qm_ag.h` 及 vendor BCM6858 同文件）。
- probe 日志 `p86-peek-summary.txt`：QM global ISR@`0x82100400`=`0x00000400`，IER=`0`，en_ctl=`0x307`；只有 bit10，无 bit11（target_mem=0+force_copy）等其它错误位。

### 1.2 描述符里 target_mem/abs 的位置与含义
- `port/rdpa-core/rdd/rdd_data_structures_auto.h:2390-2482`（`RDD_PROCESSING_RX_DESCRIPTOR_DTS` accessor）：
  - `TARGET_MEM_1` = byte8 bit6；`TARGET_MEM_0` = byte12 bit6；`ABS` = byte12 bit5；`ABS1/BN1_LAST` = p+8 的低 18bit（不是独立 bit）。
  - `packet_length` = MREAD16(p+6,0,14)；`error_type/cpu_tx` 在 byte12 bits1..4；`sop` 在 byte12 bits2..8。
  - RX/TX 描述符 accessor 是 **大端字段约定**（`access_macros.h` + `_BYTE_ORDER_LITTLE_ENDIAN_`/`__AARCH64EL__` 下 MGET/MREAD 做 rev16/rev32）；直接 `readl` 打印的 raw word 与 byte 布局要按此换算。
- probe RX_PD FIFO(`0x1740` e0/e1)：e0 raw `00000000 3c40c008 00000444 40262f64` → byte8=`0x44`(target_mem_1=1,lan=1)，byte12=`0x64`(target_mem_0=1,abs=1,cpu_tx=1)；e1 raw `00000000 d8800009 00000444 001d2f64` 同样 tm1=1/tm0=1/abs=1。
- stock oracle3 RX_PD e0 raw `00000000 3c408099 00000444 80545e65` → byte8=`0x44`，byte12=`0x65`，同样 **target_mem_1=1,target_mem_0=1,abs=1**。

### 1.3 谁设置 RX 描述符的 target_mem/abs
- 全树 host C 没有写 RX `target_mem`/`abs` 的赋值点；grep 只在 `rdd_data_structures_auto.h` 的 accessor/结构定义中出现。对比 TX 路径只有 `rdd_cpu_tx.h:97`/`rdp_drv_dhd.c:422` 写 `target_mem_0=0`。
- RX `target_mem_0/target_mem_1/abs` 由**闭源 runner microcode**（`port/xrdp/gen-src/rdp_subsystem/runner_fw_0..4.c`，版本 2.4.0.168516，与 PON_6858 stock firmware_bin 相同）在 packet processing 阶段根据 ingress target memory 填入；host 只能通过 flow/IH/vport 的 target-memory 策略间接影响（例如 `rdpa/rdp/rdpa_port_ex.c:1036-1045` 的 per-SP target_memory、`rdpa_iptv_ex.c:180-181` 的 class target_memory override、`rdp_subsystem/BCM96838/rdp_drv_ih.h:714-717` 的 `DRV_IH_TARGET_MEMORY_DDR/SRAM` 枚举）。
- 因此这是 **hardware/runner 事实**：PSRAM PD 带 abs 位时 ISR 就会置 bit10。它是告警/状态，不是“QM 配置错”。

### 1.4 健康 stock 也有 bit10；结论
- `stock-idle-probe.txt`/`stock-copycredit-idle.txt`：健康 stock 的 QM ISR@0x400 也是 `0x00000400`，IER=0，同时 stock q268 的 DQM pushed==popped、无积压。
- probe 与 stock 的 RX PD 都是 target_mem_1/target_mem_0/abs 全 1，bit10 在两边都锁存。**VERIFIED：bit10 与 q268 冻结无因果关系；不要改 IQ/IH target memory 来追这个位；也不要因 ISR 只有 bit10 就认为 QM 硬件挂了。**

## 2. probe vs 完整 rdpa/旧 CFE host 初始化链

### 2.1 已确认与 stock/PON_6858 相同的部分（VERIFIED）
- `port/xrdp/gen-src/rdd/rdd_init.c` 与 `port/rdpa-core/rdd/rdd_init.c` 基本一致（probe 仅多 threshold debug print）；`rdd_data_structures_init` 顺序（`:970-1073`）先 `rdd_local_registers_init`→`rdd_cpu_if_init`→FPM/SBPM/BBH→queue 配置/`rdd_set_queue_enable`→`rdd_rx_default_flow_init`→`rdd_cpu_proj_init`；`image_1_context_set`（`:440-590`）与 stock 相同。
- `data_path_init.c` probe 版与 vendor PON_6858/rdpa-core 仅差内核适配（`usleep_range`、有界 FPM/SBPM 轮询、`rdp_hash_init` 改名、debug print），queue/VIQ/group8 初始化逻辑一致。
- q268/267/256 QM 配置：`data_path_init.c:2033-2096` 跳过通用 loop 中 CPU_RX/COPY 队列，随后显式配：q256 wred=`QM_WRED_PROFILE_CPU_RX`；q268 copy_dec_profile=`HIGH`、wred=`CPU_RX`、`ddr_copy_disable=HIGH(1)`、`copy_to_ddr=0`；q267 `ddr_copy_disable=0`。`xrdp_drv_qm_ag.h:675-694` 明确 `ddr_copy_disable`=never copy to DDR，故 **probe q268 ddr_copy_dis=1 与 stock/CFE 相同，不是 bug**。
- group8：`data_path_init.c:2252-2264`（非 G9991）`start=267,end=268,pd_fifo_base=0x1480>>3,upd_fifo_base=0x16c0>>3,pd_fifo_size=2(entries),upd_fifo_size=8,rnr_task=14,rnr_bb_id=get_runner_idx(cpu_rx),enable=1`；probe raw=stock `00010e01/010c010b/00001480/000016c0`（`p86-peek-rnr-regs.txt`、oracle）。
- VIQ28：`data_path_init.c:1546-1548` target=(`0x13f0>>3`) | (thread13<<12) = `0xD27E`，dest=reorder(1)，delayed=1，guaranteed=16；probe `p85/p87` 与 stock 一致。
- 镜像/固件：probe `runner_fw_*.c` sha256 与 PON_6858 stock firmware_bin 相同；`rdp_drv_rnr.c`（microcode 加载、context 写入）与 `port/rdpa-core` 一致。

### 2.2 probe 相对完整 stock 栈缺少/不同的 host 初始化（VERIFIED，来自源码+`host-init-diff.md`）
| 项目 | stock 全量 `rdpa_core` 栈 | probe `xrdp_m3_probe_main.c` | 影响评估 |
|---|---|---|---|
| CPU RX 数据环 | `port/enet/runner.c` 创建 ring3/4（`RDPA_CPU_QUEUE_LOW=3/HIGH=4`，各 size256，entry16；`board-oracle-peek2.log:766-771`） | 只建 `ring0` size64（`:1908`）+ feed ring16 size16384 | 可能影响 host CPU RX 数据面/回收；**待 A/B** |
| FEED_RCYCLE/TX_RCYCLE | `rdpa/rdpa_cpu_ex.c:493-590` 创建 ring17/18 size16384，entry8，并建 recycle kthread | 无 ring17/18，无 recycle kthread | **高可疑**：回收/补 feed 缺失 |
| feed ring 创建 | `cpu_attr_rxq_cfg_write` 走 `rdd_ring_init` 并注册 int；`rdp_cpu_ring.c:462-611` 预填 DDR feed buffers | 自己 `rdp_cpu_ring_create_ring_ex`+`rdd_ring_init`，预填了 feed16（probe feed read_idx=2，非空） | feed 初始化本身正常；缺的是补填/回收循环 |
| CPU attr/system extra | `system_attr_cfg_write_ex`(FORCE_DSCP=0, CPU_REDIRECT_MODE=NONE)、`rdd_rate_limit_overhead_cfg(0)`、`data_path_init_fiber(GPON)` | 无（`host-init-diff.md`） | 可能是 QoS/前向分类差异；**中低优先 A/B** |
| ffc | stock `ffc=1` | probe 默认 `ffc=0`（`xrdp_m3_probe_main.c:122-235`） | stock 一致化测试项；**P1** |
| host CPU kthread | `rdpa_cpu_ex` recycle/feed 线程 | 无 | 与 ring17/18 配套；**P1** |

- 另：`host-init-diff.md` 指出 probe 的 `rdd_data_structures_init` 中 `system_attr_cfg_write_ex`、`data_path_init_fiber` 等未调用；`clock gates` 目前用的是 RMW 猜测写入，需读回验证（`xrdp_m3_probe_main.c:3732-3762` 的 clock gate 序列）。
- **host 从未写** `0x13d0`(PSRAM_GET_NEXT)、`0x13f0`(COPY_CREDIT_TABLE)、`0x1678`(COPY_LOCAL_SCRATCH)、`0x15f0`(LOCAL_SCRATCH)、`0x1480/0x16c0`（COPY PD/UPDATE FIFO）——旧 CFE `firmware/cpu/xrdp/rdd_cpu_rx.c:53-156`、`rdd_cpu_tx_ring.c:108-165` 也只写 RNR INTR DDR 地址、ring16/17/18 ring descriptor、0x1470/0x1670 recycle table 和 TX ring；这些 SRAM 是 runner 运行期维护，**不能把 stock 动态值硬编码进 probe**（`cfe-ref.md`）。
- `cfe-ref.md` 还指出：probe 调用 `rdp_cpu_ring_create_ring_ex` 已预填 feed buffers，不调用 `rdp_cpu_fill_feed_ring` 本身不是 bug；`0x82a00200` 是 DQM FPM_ADDR 不是 PSRAM_GET_NEXT。

### 2.3 旧 CFE 的 `rdd_cpu_rx.c` / `rdd_cpu_tx_ring.c` 能说明什么
- 旧 CFE `rdd_cpu_rx.c`（与 probe `gen-src/rdd/rdd_cpu_rx.c` diff 为空）只做：`rdd_cpu_if_init` 写 `CPU_RX_INTERRUPT_ID_DDR_ADDR`/`CPU_RECYCLE_INTERRUPT_ID_DDR_ADDR` 的 UBUS 物理地址；`rdd_ring_init` 对 DATA 写 read/write idx=0、size、entry 数、irq、base_lo/hi，对 FEED 写 read_idx=0、write_idx=`size-1`、entry数、irq、base、`FEED_RING_INTERRUPT_THRESHOLD(0x2000)`，对 RECYCLE 写 `0x1470` descriptor + `0x1670` interrupt counter/coalescing；`rdd_cpu_tx_ring.c` 只构造 TX descriptor（VALID/ABS/PACKET_LENGTH/FIRST_LEVEL_Q/LAN/ABS_DATA0/1/SBPM_COPY=1）。**它不能给出 t13/t14 COPY 路径的 host 初始化序列**，因为旧 CFE 同样把 0x13d0/0x13f0/0x1678 留给 runner。
- `rdd_cpu_rx_init()`（legacy `rdd_cpu_dqm.c` 中写 `DS_CPU_REASON_TO_CPU_RX_QUEUE` 的表、`rdd_cpu_tx_init`）只存在于旧通用 driver，**PON_6858 target 的 `rdd_init.c` 不调用**；probe 也不调用，因此不是已证根因（版本布局差异）。

## 3. image_1_context_set 与 PSRAM/CREDIT/COPY 表语义

### 3.1 上下文映射与 t13/t14 字段（VERIFIED）
- `port/rdpa-core/rdd/rdd_init.c:440-590`：`local_regs[16][32]` 从 `RUNNER_CORE_CONTEXT_ADDRESS` 以 `(RAM_CNT+1)*4` 读出；`port/rdpa-core/rdp_subsystem/rdp_platform.c:106` 的 `reg_id[]` 将逻辑寄存器号映射到硬件上下文槽位（`[11]=4,[12]=5,[13]=6,[14]=8,[15]=9,[16]=10,[17]=12`；槽位 3/7/11... 被 `rdp_drv_rnr.c:238-253` 跳过写入，`reg_id` 中有对应空隙，**不是 bug**）。
- 物理上下文布局：每 core 512 words = 16 threads × 32 slots，**每 thread stride 0x80 字节**（lead 校正：t1@0x82238080, t2@0x82238100, t13@0x82238680, t14@0x82238700；R11@+0x10,R12@+0x14,R14@+0x20,R16@+0x28）。旧 diag 以 0x10 步长读得到重复值，不能用于判断上下文。
- t13（CPU_RX_COPY，`rdd_init.c:569-574`）：
  - `R16 = 0xD94 << 16`（wakeup request，`image_1` wake label `0xD94` 对应 `data_path_init_basic_data.h:9850/9864` 的 runner wake 变量）；
  - `R14 = 0x400 | (0x13D0 << 16)`：低16=`CPU_RX_SCRATCHPAD 0x400`（64B），高16=`PSRAM_GET_NEXT_SCRATCHPAD 0x13D0`（4×4B）；
  - `R12 = 0`；`R11 = 0x1480 | (0x13F0 << 16)`：低=COPY_PD_FIFO `0x1480`，高=COPY_DISPATCHER_CREDIT_TABLE `0x13F0`。
- t14（CPU_RX_COPY_UPDATE_FIFO，`rdd_init.c:576-579`）：`R16=0xD5C<<16`，`R12=(13<<4)+9=0xD9`（producer task 13 的 update-fifo 通知值），`R11=0x16C0`（COPY_UPDATE_FIFO 8×4B）。
- t1（CPU_RX）：`R16=0x1178<<16`，`R14=0x400|(0x13D0<<16)`，`R12=0x3000`（ring descriptor table），`R11=0x1740|(0xE00<<16)`（PD FIFO + recycle SRAM PD FIFO）。t2（CPU_RX_UPDATE_FIFO）：`R12=0x19`、`R11=0x1540`。t12（CPU_RX_RECYCLE）：`R8=0xE00`。
- 结论：probe 的 t13/t14 上下文赋值与 stock/PON_6858 **文字级相同**，host 侧没有漏写 R11/R12/R14/R16。

### 3.2 表/scratch 的实际语义与观测
| 地址/表 | 定义 | 谁写/用途 | probe 观测 | stock 观测 |
|---|---|---|---|---|
| `0x400` CPU_RX_SCRATCHPAD | `rdd_data_structures_auto.h` 附近，64B | runner t1/t13 共用 scratch；无 host 写点 | 未 dump | 未 dump（**下次要补**） |
| `0x13D0` PSRAM_GET_NEXT_SCRATCHPAD | `rdd_data_structures_auto.h:3230-3243` 4×4B | runner 维护 PSRAM next 指针链；无 host 写点 | 全 0 | 也全 0（空闲快照）；**不能以 0 判错** |
| `0x13F0..0x13FB` COPY_DISPATCHER_CREDIT_TABLE | `rdd_data_structures_auto.h:3276-3289` 3×4B | runner 镜像；无 host 写点 | raw `00000000 14000000 00000400` | 随 VIQ28 credit 变：`06000000/0000f60f` 等（BE32 credit / BE16 credit-16） |
| `0x1470` CPU_RECYCLE_RING_DESCRIPTOR_TABLE | `rdd_runner_defs_auto.h:334-440` | `rdd_cpu_rx.c` 在创建 recycle ring 时写 | 全 0（没有建 ring17/18） | 非 0（`11000042 ...`，stock `oracle-peek2-img1-full.txt`） |
| `0x1480` COPY_PD_FIFO_TABLE | `rdd_data_structures_auto.h:3483-3496` 4×16B | QM 写、t13 读；q267=e0/e1,q268=e2/e3 | e2/e3 raw `00861085 ...` VALID=1; `FIRST_LEVEL_Q=268` | 空闲 e2/e3 w0=0（VALID=0），e0/e1=0 |
| `0x1540` UPDATE_FIFO_TABLE | 8×4B | t2/t1 CPU_RX update FIFO | diag 读 0 | 0 |
| `0x1670` CPU_RECYCLE_RING_INTERRUPT_COUNTER_TABLE | 2×4B | `rdd_cpu_rx.c` recycle init 写 | 全 0 | `01000000 00010000` |
| `0x1678` COPY_LOCAL_SCRATCH | `rdd_data_structures_auto.h:3765-3778` 附近 2×8B? | runner t13/t14 本地 scratch；无 host 写点 | word0 动态（`001d2f04 00010000`） | 动态（`c0a79304 ...`/`80545e05 ...`）；不要硬编码 |
| `0x16C0` COPY_UPDATE_FIFO | 8×4B `RDD_UPDATE_FIFO_ENTRY_DTS`（VALID=byte0 bit7） | QM 写 update、t14 读/清 | 全 0 | 全 0（空闲快照） |
| `0x15F0` LOCAL_SCRATCH | 32B? | runner 运行期维护 | 动态 | 动态 |

### 3.3 dispatcher credit vs SRAM mirror（VERIFIED）
- `port/rdpa-core/rdp_subsystem/rdp_drv_dis_reor.c:49-56`：初始化时把每个 VIQ 的 `ag_drv_dsptchr_credit_cnt_set(i,0)` 清零；`:172-180` 配置 VIQ destination/delayed/limits；`xrdp_drv_dsptchr_ag.c:175-216` 是 credit get/set；`XRDP_DSPTCHR_AG.c:1016-1029` 文档：`CREDIT_COUNTER` 保存累计的 credits，送给 BBH/RNR，BBH 忽略，RNR 用它计算可用 credits。
- host 无其它 credit 写入点；运行期由 hardware dispatcher 累加，RNR/SRAM `0x13f4` 是其镜像，`0x13f8` = `(credit - 16) mod 4096`。
- probe 冻结时 VIQ28 `lim@0x82d2370=0x014042b1`：credit bits20-31=`0x14=20`，guaranteed bits10-19=`0x10=16`，cmn_max=`0x2b1=689`；`0x13f0`=`[0,0x14000000,0x00000400]` 与之一致。
- **p87 poke A/B**：把 `0x13f4` 改成 BE32=0x100、`0x13f8` low16=0xf0、`0x13f0` BE32=1 后保持 >30s，VIQ28 `lim` 仍 `0x014042b1`，DQM popped 仍 `0xa`，q268 valid 从 231 继续涨到 351，ARP45 无回包，COPY_PD e2/e3 不变。=> **SRAM 0x13f0 区不是 live control；不能用 poke 0x13f0 解锁 t13/t14。**

### 3.4 ring0 vs stock ring3/4，以及 ring16/17/18
- **probe**：`xrdp_m3_probe_main.c` 只创建 data ring0（size64，entry16；`rdd_ring_init(0, CPU_IF_RDD_DATA, ..., 64,16,0,0,...)`）和 feed ring16（size16384，entry8，write_idx=entries-1=`0x3fff`，是 feed ring 正常初始 fill；`rdd_ring_init` 见 `rdd_cpu_rx.c:69-156`）。不做 ring17/18，不建 host CPU RX 数据环3/4。
- **stock 全量栈**：`port/enet/runner.c` 用 `RDPA_CPU_QUEUE_LOW=3`/`HIGH=4` 创建 host CPU 数据环3/4（各 size256，entry16，`board-oracle-peek2.log:766-771`，ring3 active write/read idx=0x86，ring4 idle）；`rdpa_cpu_ex.c:493-590` 创建 FEED_RCYCLE ring17/TX_RCYCLE ring18 size16384 entry8，建立 recycle kthread；`rdpa_cpu.c:665-866` 的 `cpu_attr_rxq_cfg_write` 调 `rdd_ring_init`，因此 `0x1470/0x1670` 被写。
- `port/rdpa-core/rdp_subsystem/rdd_cpu_rx.c` 的 `rdd_ring_init` recycle 分支只会在**显式创建 recycle ring** 时写 `0x1470/0x1670`；probe 不创建，因此这两处 0 是**初始化缺口的结果**，不是随机坏值。
- 旧 CFE 也从不创建 ring3/4/17/18（它用老 ring 布局），但旧 CFE 有自己完整栈且无 probe 的现代 `CPU_RX_COPY` 路径调用环境；**不能仅凭“旧 CFE 不建 ring3/4”就断定 ring3/4 与问题无关**，需要下一轮 A/B。

## 4. 根因判断、最小可验证修改和下一次 peek

### 4.1 已证实的因果链（VERIFIED/STRONG）
1. 进入 q268 的 LAN 流量持续增长（p85 DQM `pushed` 增长到 2052），但 DQM `popped` 停在 16（p87 另一轮停在 10）后不变，tokens_used=307（q268 队列本身未满，`full=0`，pddrop=0）。
2. QM q268 `not_empty=1,pop_ready=1` 说明 DQM 有包可 pop；QM 无法继续 pop 的原因是 **group8 的 q268 COPY_PD 两槽（0x14a0/0x14b0）都 VALID=1** 且 t13 未消费，group8 PD FIFO 满（`pd_fifo_size=2`）→ QM 不能 push 新 PD 到 group8。
3. `VIQ28` credit 冻结在 20/4，是 t13/t14 不走之后信用不归还的**结果**；直接改 SRAM `0x13f0` 区无效；低 credit 在 stock 健康样本也出现（6/138）。
4. QM ISR bit10 是 descriptor target_mem/abs 的锁存状态，stock 也置位，**非根因**。
5. QM/DQM/group8/VIQ/q268 配置、t13/t14 上下文赋值与 stock 一致；因此问题不在静态 QM 配置，而在 **host 侧缺少某个使 t13/t14 持续运行的配套初始化/资源**（或该资源被 probe 运行期耗尽）。

### 4.2 最可能缺失项（按可疑度排序）
1. **RECYCLE/FEED 配套（STRONG）**：probe 没有 ring17/18、没有 recycle/feed kthread、没有把已用 buffer 还给 feed/回收。q268 的 copy 路径（t13/t14）若依赖 host 侧 DDR/PSRAM 缓冲区回收或 feed 注入，初始资源用完后 t13 就会停；此时两槽 COPY_PD 占满，正符合观测。
2. **CPU RX 数据环 3/4 缺失（STRONG）**：stock host 栈有 ring3/4；probe 只 ring0。若 t13/t14 的 copy/completion 路径通过 host CPU 数据环 descriptor 表（或需要 host 消费完成 PD）才释放 credit/PD FIFO，缺 ring3/4 会卡住。
3. **probe `ffc=0` / 缺 `system_attr_cfg_write_ex`、`data_path_init_fiber(GPON)`（HYPOTHESIS）**：`host-init-diff.md` 列出的 stock-only host 初始化；可能影响流分类/copy 决策，但目前证据弱于 1/2。
4. **`0x400` scratchpad 初始化/PSRAM pool（HYPOTHESIS，信息不足）**：host 无写点，但 probe 还没 dump `0x400` 和 PSRAM/SBPM 空闲计数；需要下一轮确认是否有资源为 0。

### 4.3 最小 probe 修改清单（按顺序，先观测后功能）

**P0-1 只加观测，不改行为（先做，确认 t13/t14 停在哪里）**
- 文件：`port/xrdp/xrdp_m3_probe_main.c`/`diag/diag.c` 的 dump 逻辑（参考 `recycle-ring-plan.md` P0）
  - 修正 RNR context 读取地址/步长：读 core1 线程上下文 `0x82238000 + thread*0x80`，至少 dump `t13@0x82238680`、`t14@0x82238700`（32 words 每线程），打印 R11/R12/R14/R16；**不要再用 0x10 步长或 0x82238000 单地址重复读**。
  - 实时 dump group8 QM 寄存器（peek raw，非 cached）：`0x82100380..0x8210038f`（rnr cfg/qcfg/pd_base/upd_base），确认冻结后仍是 `00010e01/010c010b/00001480/000016c0`。
  - dump QM `UPDATE_FIFO_PTR` RAM：`0x82100000+0x6500` 起 16×4B（字段：wr_ptr bits0-8，rd_ptr bits9-15，`XRDP_AG.h:1278-1291/15106-15109`），重点看 group8 对应 fifo 是否 wr==rd、rd 是否前进；区分“QM 没写 update”与“t14 已消费清空”。
  - dump `0x400` CPU_RX_SCRATCHPAD（64B）、`0x13d0` PSRAM_GET_NEXT（4×4B）、`0x13f0` credit 表（3×4B）、`0x1480` 4 个 COPY_PD（重点 e2/e3 的 VALID/FIRST_LEVEL_Q/SECOND_LEVEL_Q）、`0x16c0` 8 个 update FIFO 项（VALID/PD pointer/queue），以及 `0x1470/0x1670/0x15f0/0x1678`；全部打印 **BE 字段解码后的语义值**，避免 raw readl 误判。
  - dump SBPM/PSRAM 池空闲计数（至少 stock peek 同点位）与 q268 `full/not_empty/pop_ready`（已有）+ DQM `tokens/pushed/popped`；保留 q268 `valid` 计数。
  - 可选：在 probe 读 `ag_drv_qm_update_fifo_ptr_get(0..15)` 和 `ag_drv_rnr_regs_cfg_cpu_wakeup_get`/RNR live counter，避免只靠 raw peek。

**P0-2 最小功能 A/B（若 P0-1 显示 t13 停但 CPU 仍在运行）**
- 先把 stock `cpu_rxq_feed_and_recycle_rings_init` 的最小等价物搬进 probe（不要全搬 rdpa_cpu 栈）：
  - `xrdp_m3_probe_main.c` 新增 `recycle_rings_enable` 参数（默认 0，先 A/B=1），顺序：创建 `ring17`（FEED_RCYCLE, size=16384, entry8, type=recycle）→ `ring18`（TX_RCYCLE, size=16384, entry8, type=recycle）；调用 `rdd_ring_init(17, CPU_IF_RDD_RECYCLE, ...)` 和 `rdd_ring_init(18, CPU_IF_RDD_TX_RECYCLE, ...)`；这会写 `0x1470/0x1670`（`rdd_cpu_rx.c:69-156`）。
  - 创建 host recycle 线程（伪代码）：`while (!kthread_should_stop()) { rdp_cpu_ring_recycle_free_host_buf(17, budget); rdp_cpu_ring_recycle_free_host_buf(18, budget); rdp_cpu_ring_fill_feed_ring(16, ...); enable_ring_irq(17/18/16); schedule_timeout(...); }`（参考 `port/rdpa-core/rdpa/rdpa_cpu_ex.c:400-437` 与 `rdp_cpu_ring.c:982-1171`；域内核 6.18 需用 compat 头）。
  - 创建 host CPU 数据环3/4（stock `port/enet/runner.c` 同参）：`rdd_ring_init(3, CPU_IF_RDD_DATA, buf_base, 256, 16, 0, 0, ...)`、`rdd_ring_init(4, ..., 256, 16, ...)`，并注册对应 IRQ/消费者；先只加 ring3/4 观察 q268 是否恢复。
  - **注意**：只创建 ring、不配套消费/回收，可能只是把卡点移到别处；A/B 必须同时观察 `0x1470/0x1670`、COPY_PD VALID、DQM popped。

**P1（与 stock 对齐的其它 host 初始化）**
- `xrdp_m3_probe_main.c:3732-3762`：clock gate 改为 read-modify-write 并 **读回验证**（host-init-diff 已指出）；确认 RNR/QM/PSRAM/BBH gate 实际值。
- `ffc=1` A/B（stock `ffc=1` vs probe 默认 0），随后加 `system_attr_cfg_write_ex`（`FORCE_DSCP=0,CPU_REDIRECT_MODE=NONE`）、`rdd_rate_limit_overhead_cfg(0)`、`data_path_init_fiber(GPON)`；每次只改一项，记录 q268 DQM pushed/popped。
- `rdd_set_queue_enable(CPU_RX_COPY_NORMAL,1)`/`copy` 队列已有；不要再调用 `rdd_set_queue_enable(...0)` 关 q268 来“绕过”，这会改变现象但无法证明根因；若仅做诊断，可临时 `q268 disable` 看流量是否回 q256/是否丢包。

### 4.4 **不要改**的项（避免踩坑）
- 不要改 `q268 ddr_copy_disable=1`（stock/CFE 正确配置；q267 才是 0）。
- 不要把 `0x13f0`/`0x13d0`/`0x1480`/`0x16c0`/`0x1678` 写成 stock 常量（动态 runner 状态，且 poke 实验证明 SRAM 0x13f0 不是控制源）。
- 不要根据 QM ISR bit10 改 IH/target_memory；健康 stock 也置位。
- 不要用错端读取描述符：`COPY_PD` 的 VALID 是 accessor 定义的 **byte0 bit7**（raw w0=`0x00861085` 是 VALID=1），不要用 FIRMWARE_LITTLE_ENDIAN 结构体 bit31=0 判断无效；FIRST_LEVEL_Q=bits(byte2 bit7..byte3) = 268。
- 不要用 `0x82238000` 单地址反复读来断言上下文错；用 `0x82238680/0x82238700` + stride0x80。

### 4.5 下一次 peek 必须采的对比点（probe vs stock 同点位）
| 地址/寄存器 | 内容 | 判断标准 |
|---|---|---|
| `0x82238680`, `0x82238700`（+0x10/14/20/28） | t13/t14 上下文 R11/R12/R14/R16 | 与 `rdd_init.c:569-579` 期望值一致（R11=0x13f01480/0x16c0，R12=0/0xd9，R14=0x13d00400，R16=0x0d940000/0x0d5c0000） |
| `0x82238400` 起 64B | CPU_RX_SCRATCHPAD `0x400` | probe/stock 差异；是否全0 |
| `0x822213d0` 起 16B | PSRAM_GET_NEXT `0x13d0` | 与 stock 空闲/运行对比；0 不单独判错 |
| `0x822213f0` 起 12B | credit 表 | 与 VIQ28 `0x82d2370` BE32 对照；非控制源 |
| `0x82221480..0x822214bf` | 4×COPY_PD（e0–e3） | VALID/FIRST_LEVEL_Q/ SECOND_LEVEL_Q；probe q268=e2/e3 是否仍 VALID=1 |
| `0x822216c0..0x822216df` | 8×COPY_UPDATE_FIFO | VALID/字段；全0需配合 QM UPDATE_FIFO_PTR |
| `0x82100380..0x8210038f` | QM group8 实时寄存器 | 是否仍 267/268/pd0x1480/upd0x16c0/task14/en1 |
| `0x82106500..0x8210653f` | QM UPDATE_FIFO_PTR RAM（16×4B） | wr/rd 指针；看 group8 对应 fifo 是否 rd 停滞 |
| `0x8218004c` 起 DQM 区 + `0x82184180` | q268 DQM tokens/pushed/popped + DQMOL cfg | popped 是否仍 16/10；full/valid |
| `0x82d2370` (VIQ28 lim) | bits20-31 credit、bits10-19 guar、bits0-9 common max | 与 0x13f4 镜像对照 |
| `0x82100400`/`0x82100404`/`0x82100020` | QM ISR/IER/en_ctl | 仅 bit10 锁存不追；IER=0 |
| `0x82100380` 对应 group8；RNR1 `0x82281000` gctl/wake | RNR live | 确认 core1 仍在跑；wake 是字段不是位图 |
| stock 同点位（`stockprobe`） | 同表 | stock 空闲 e2/e3 valid=0；q268 DQM popped==pushed；0x1470/0x1670 非0；ring3 active |

## 5. 尚未闭环的未知与建议判定实验

1. **t13 冻结时具体停在哪个资源**（`0x13d0`/`0x400`/PSRAM/SBPM/credit update）尚未直接观测；P0-1 的上下文/scratchpad/UPDATE_FIFO_PTR 能给出下一步。
2. **`0x16c0` 全 0 的解释**：若 QM `UPDATE_FIFO_PTR` wr==rd 且 rd 不前进 → QM 未写；若 wr>rd 或 rd 在动 → t14 在消费。两者对应不同修法：前者查 QM→group8 路径，后者查 t14→t13 copy 资源。
3. **A/B 判据**：打开 ring17/18+recycle kthread 后，若 `DQM popped` 持续增长且 `COPY_PD e2/e3` 不再常驻 VALID=1，则根因落在回收/补 feed；若仍停，则查 `0x400`/PSRAM buffer/ffc；若只有加 ring3/4 才恢复，则根因是 host CPU RX 数据环的完成/回收链路。
4. 所有修改建议先做 **单变量 A/B**，并优先保留 probe 的现有安全路径（不要一上来搬完整 `rdpa_core` 栈，也不要改 `port/rdpa-core` 共享源码；probe 生成源改动需重新生成/编译）。

---
主要证据路径与行号：`port/rdpa-core/rdd/rdd_init.c:440-590,927-1073`；`port/rdpa-core/rdd/rdd_cpu_rx.c:53-156`；`port/rdpa-core/rdd/rdd_data_structures_auto.h:390,418-426,2390-2482,3230-3289,3483-3496,3765-3778`；`port/rdpa-core/rdd/rdd_runner_defs_auto.h:334-440`；`port/rdpa-core/rdp_subsystem/data_path_init.c:1546-1548,2033-2096,2241-2264`；`port/rdpa-core/rdp_subsystem/xrdp_drv_qm_ag.h:151-180,303,577-640,675-694`；`port/rdpa-core/rdp_subsystem/XRDP_AG.h:1278-1291,15106-15109,15595-15643`；`port/rdpa-core/rdp_subsystem/rdp_drv_dis_reor.c:49-56,172-180`；`port/rdpa-core/rdpa/rdpa_cpu.c:665-866`；`port/rdpa-core/rdpa/rdpa_cpu_ex.c:400-437,493-590`；`port/rdpa-core/rdd/rdp_cpu_ring.c:462-611,982-1171`；`port/xrdp/xrdp_m3_probe_main.c:122-235,1518-1560,1798-1908,3732-3762`；`port/owrt-test/logs/` 下 p84–p87/stock 日志；`port/xrdp/analysis/{cfe-ref.md,host-init-diff.md,recycle-ring-plan.md}`。