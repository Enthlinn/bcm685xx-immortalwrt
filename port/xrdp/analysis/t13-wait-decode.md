# t13/t14 固件等待点离线解码（task-70）

> 范围：仅离线分析固件数组 `port/xrdp/gen-src/rdp_subsystem/runner_fw_1.c`、源码表定义与既有 p104/p116/p118/p112 日志；不运行探针、不修改源码/ko。  
> 证据等级：**F**=源码/日志直接证实；**S**=多条事实互证的强推断；**H**=假设/待验证；**U**=未知（缺 RNR ISA 文档，不能当作已证事实）。

## 0. 给 lead 的短结论

1. **没有找到任何 Broadcom RNR/ACE 指令集文档、反汇编器、汇编器、模拟器或微码 C 源码**（vendor/broadcom-sdk、port、旧 CFE/kernel-4.1.45、bgw-cfe 均只有 firmware_bin 数组/labels/defs；web 搜索无结果）。因此指令语义只能按编码分布、跨线程模板、初始寄存器/p116 pre-enable 实测与行为反推；**本报告不会把猜测写成精确指令名**。
2. **t13 的主等待入口明确是 `0x110C WAIT -> 0xD94`，但另外有两个内部轮询等待**：`0x1080 WAIT -> 0x1064`（blockA）和 `0x10F4 WAIT -> 0x10D8`（blockB）。这两个 block 高度平行、立即数完全相同（`0x712`），失败路径都是 `82...2020`/`8A..3E09` 后 WAIT，成功路径分别落到 `0x108C`（blockA 后处理）与 `0x1100`（直接跳回任务入口 `0xD94`）。**最可能的现场状态是 t13 在这两个内部等待之一睡眠/卡住**，而不是简单停在主入口 `0xD94`；否则 t14 每次 drain update FIFO 后发 `C2062E02`（R12=`0xD9`）应能把它唤醒（同模板 t2→t1 路径正常）。
3. **t13 可访问的数据只有 4 个表**（由入口上下文 R11/R14 两半打包）：`CPU_RX_COPY_PD_FIFO(0x1480)`、`CPU_RX_COPY_DISPATCHER_CREDIT_TABLE(0x13F0)`、`CPU_RX_SCRATCHPAD(0x400)`、`CPU_RX_PSRAM_GET_NEXT_SCRATCHPAD(0x13D0)`；R12=0，故它**不直接访问** ring descriptor(0x3000)、recycle table 或 ring interrupt counter。块 A/B 轮询的资源只可能来自上述四表或 RNR 内部硬件状态/事件；**若阻塞在 blockA/B，最可疑的是 PSRAM_GET_NEXT 完成事件/PSRAM 通路（0x13D0）或 dispatcher credit 可用量（0x13F0+8），其次才是 scratchpad 握手(0x400)**。
4. **p118 新读数把“t13 从未运行”排除**：`DQM popped=8` 而 q268 PDFIFO 只有 2 个 pending → t13 至少消费了 6 个 PD 后停；`upd8` 被 t14 排空（wr=rd=6）。p116/p104 中 `wake_req[0xD94/0xD5C]=ffffffff` 是 probe 读 RNR_MEM 数据区 `0x82220D94/0xD5C` 的误称，不是固件代码/事件寄存器（F）。
5. **优先建议的三组最小验证**：(a) 在**有 ARP 流量**的窗口内，以 trace mode=1/task=13 且 `rnr_trace_wakeup_log=1` 抓 trace（p104 是空闲窗口捕获，不能证明流量下 t13 不调度）；(b) 1ms 级采样 `0x13d0`(PSRAM_GET_NEXT)、`0x13f0..0x13f8`、`0x400..0x410`、`0x1678`、`0x14a0/0x14b0` 以及 q268 PDFIFO 指针，观察 t13 卡死瞬间有没有半完成的命令/credit；(c) 用 `misc wakeup 1 14` / `misc wakeup 1 13` 在 q268 有 pending 时做定向唤醒，并同时抓 trace (`dis_wakeup_log=0`) 看唤醒是否被接收、PC 是否落到 0x1064/0x10D8/0x110C。
6. **不要**再围绕 0x13F0 直接 poke（p87 已证无效）、clock gate 写偏（p116 AG VA 回读 0xc801 仍冻）、QM ISR bit10（stock 也有）展开；这些均已有排除证据。

## 1. 对象、哈希与实测上下文

### 1.1 固件与表

- 固件数组：`port/xrdp/gen-src/rdp_subsystem/runner_fw_1.c`，`sha256=222720bc494c8ea2d049a22dc2491cd10c770762377f80ebb1bf54683dc686d4`；`fw_binary_1[]` 共 8192 words=32768B，非 `FC000000` 代码位于 `0x0..0x18D4`，其余全 NOP（F）。与 `port/rdpa-core/rdd/runner_fw_1.c`（若存在副本）、vendor `PON_6858/firmware_bin/runner_fw_1.c`、旧 CFE `kernel-4.1.45` 的数组逐字一致（F，前序结论）。
- 任务入口（F，`port/rdpa-core/rdd/rdd_runner_1_labels.h:6-35`）：`t1 CPU_RX=0x1178`、`t2 CPU_RX_UPDATE=0x1140`、`t3 INTERRUPT_COALESCING=0x1854`、`t4 BUDGET=0x1658`、`t8=0x254`、`t10 DHD_MCAST=0xB68`、`t11 DHD_MCAST_UPDATE=0xB30`、`t12 CPU_RECYCLE=0x16FC`、**`t13 CPU_RX_COPY=0xD94`、`t14 CPU_RX_COPY_UPDATE=0xD5C`**（`image_1_cpu_rx_copy_wakeup_request=0xD94`、`image_1_cpu_rx_copy_update_fifo_wakeup_request=0xD5C`）。
- image1 表地址/大小（F，`port/rdpa-core/rdd/rdd_runner_defs_auto.h:202-511`）：`CPU_RX_SCRATCHPAD=0x400,0x200`；`CPU_RING_INTERRUPT_COUNTER=0xB00`；`CPU_RECYCLE_SRAM_PD_FIFO=0xE00`；`CPU_RX_INTERRUPT_ID_DDR=0x13C8`；`CPU_RX_PSRAM_GET_NEXT_SCRATCHPAD=0x13D0,0x10`；`CPU_RX_COPY_DISPATCHER_CREDIT_TABLE=0x13F0,0x0C`（3×4B，`rdd_data_structures_auto.h:3276-3289`）；`TASK_IDX=0x13FC`；`CPU_RX_COPY_PD_FIFO=0x1480,0x40`（4×`RDD_PROCESSING_TX_DESCRIPTOR_DTS`、16B/项）；`CPU_RX_COPY_UPDATE_FIFO=0x16C0,0x20`（8×4B `RDD_UPDATE_FIFO_ENTRY_DTS`，`rdd_data_structures_auto.h:1451-1482,3765-3777`）；`CPU_RX_COPY_LOCAL_SCRATCH=0x1678`；`CPU_RING_DESCRIPTORS=0x3000`。
- 组 8 配置（F，`port/rdpa-core/rdp_subsystem/data_path_init.c:2248-2264`）：`start=267,end=268,pd_fifo_base=0x1480>>3,rnr_task=14,upd_fifo_base=0x16c0>>3,pd_fifo_size=2(entries),upd_fifo_size=8,rnr_bb_id=get_runner_idx(cpu_rx_runner_image),enable=1`。q267 用 `0x1480/0x1490`，q268 用 `0x14a0/0x14b0`（前序 qm-cm 结论 F+S）。PDFIFO 指针含义与字段见 `XRDP_QM_AG.c:2945-2960`、`XRDP_AG.h:1259-1286`；本文只引用已观测 raw 值，不依赖低2位语义。
- VIQ28 dispatcher credit（F，`data_path_init.c:1546-1548`，`rdp_drv_dis_reor.h:47,52`）：target=`(0x13F0>>3)|(13<<12)=0xD27E`，dest=reorder，delayed=1，guaranteed=16，common_max=689。`XRDP_DSPTCHR_AG.c:1021-1025` 注解：`CREDIT_CNT` 是累积信用，发给 BBH/RNR，**RNR 用它计算 available credits**；`:1133-1142`：credit 消息目标地址编码 RNR 时含 **RAM 地址(>>3) + task number to wakeup**；`:8126` wakeup request 在 credit 过阈值前锁存。

### 1.2 p116 pre-enable 的真实 t13/t14 上下文（F）

`port/owrt-test/logs/board-p116-load.txt:131-142`，`sha256=0e8a07ea625eccf13bf3b3b923b78312a8d6d042dda649c2c8f92a16bcfa102f`；对应 probe ko `sha256=361be0c18740967985dbb2e1d55fa232f32c1ae844a630d17a22b440b8ead5a4`、image `k618p116.elf sha256=5978b54d030b1a293e77cd3377289d384e3591aa8a27eb16e3fa87716e07f2f4`（`port/owrt-test/logs/p116-summary.txt:1-10`，`sha256=58dfbe9e3891b94d8064cab8c9a2d2d0023eb34ebee45576f190a8951e5e9ace`）。

| 线程 | context word（raw 大端，CPU 读出后 swab32 得逻辑值） | 逻辑值（F） | 语义（S/F） |
|---|---|---|---|
| t13 | w4=`8014f013`、w5=`0`、w8=`0004d013`、w10=`0000940d`（其余有效字=0） | `R11=0x13F01480`、`R12=0`、`R14=0x13D00400`、`R16=0x0D940000` | **R11=PD_FIFO(0x1480) \| CREDIT_TABLE(0x13F0)<<16；R14=SCRATCHPAD(0x400) \| PSRAM_GET_NEXT(0x13D0)<<16；R16 高16位=`ADDRESS_OF(cpu_rx_copy_wakeup_request)=0xD94`**（注意：**不是 MMIO 事件寄存器，也不是 RAM 变量**，是 firmware image1 内代码入口标签的左移；`rdd_init.c:569-574`；`rdd_init.c:239-242` 同构） |
| t14 | w4=`c0160000`、w5=`d9000000`、w10=`00005c0d`（其余=0） | `R11=0x000016C0`、`R12=0x000000D9`、`R16=0x0D5C0000` | **R11=UPDATE_FIFO(0x16C0)；R12=((13<<4)+9)=0xD9；R16 高16位=入口标签 0xD5C**（`rdd_init.c:576-579`）。0xD9 比 `THREAD_WAKEUP_REQUEST(x)=((x)<<4)+1`（`vendor/.../rdd_runner_defs.h:152-158`）多 bit3(8)；强推断是 update-fifo 线程唤醒 consumer 的 wakeup 请求编码（S；语义未证，U） |

上下文 word 与架构寄存器映射（F，`port/rdpa-core/rdp_subsystem/rdp_platform.c:106`）：`reg_id[32]` 中 `[8]=0(w0),[9]=1(w1),[10]=2(w2),[11]=4(w4),[12]=5(w5),[13]=6(w6),[14]=8(w8),[15]=9(w9),[16]=10(w10)...`，即 word3/7/11/15... 是跳过孔位；R0..R7 不存 context（scratch）。每条线程 32 words=0x80，t13 偏移 `0x680`，t14 `0x700`（`NUM_OF_MAIN_RUNNER_THREADS=16`，`rdd_runner_proj_defs.h:34`）。**留意** p116 原日志在 t13 的 w7/w11 出现与 w4/w8 相同的值（如 w7=`8014f013`）；这属于 `rdp_rnr_write_context` 跳过孔位后的读回/打印现象，不影响 w4/w5/w8/w10；t14 无此现象。

**重要**：p116 里 `rnr1 pc_sts=0x1, cur_pc=0x1` 是 pre-enable 停机态；主入口 `0xD94` 是固件地址不是数据。`wake_req[0xD94/0xD5C]=ffffffff` 来自 `xrdp_m3_probe_main.c:4470-4555` 的 `xrdp_m3_diag_rnr_core1_mem`，实际读的是 `RNR_MEM_BLOCK.addr[1]+offset` 的 **数据区**（这两个偏移正好是代码入口标签数值），该诊断标签是误称（F）。

### 1.3 现场冻结关键值（F）

- p118（`port/owrt-test/logs/p118-run-console.txt`，`sha256=43bd63adb6dd45e5b2fa8af3a0f4b520e809d4f428f00d46ef16980a3d4e58d7`）：pre-enable q268 `pdfifo=0`、`upd8=0`；post-lport `q268 pdfifo=0x8 (wr=8,rd=0,pending=8)`、`q256=0x808(empty)`、`upd8=0xc06(wr=6,rd=6)`、`DQM tokens=291,pushed=250,popped=8,queued=242`、`VIQ28 credit=20`；rnr1 `wake=3, pc_sts=0x044b1b32 (cur_pc=0x4fa), prof_sts=0x0000e000(idle=1,curr_thread=3)`。**popped=8 且 PDFIFO 2 pending 说明 t13 曾消费过至少 6 个 PD，而不是从未运行**（S/F；按 popped 为 QM 弹入 PDFIFO 计数理解，若 DQM popped 语义有偏差请以 QM 计数交叉验证）。
- p116（`p116-summary.txt:22-32`）：q268 持续冻（pushed 432→增，popped=7，tokens=293），copy_pd[2]@0x14a0=`00861085 3c404009 16000844 16004840`、copy_pd[3]@0x14b0=`00861085 3c400009 15000844 15004840`（VALID=raw byte0 bit7=1）；`0x400..0x430=0`；`0x13c8=8ca0d282:0`；`0x13d0=0`；`0x15f0=001d4206 44020100 100000c4 00000080`；`0x16c0/0x1540` 全 0；AG VA 重映射后 PSRAM clock gate `0xffff80008468000c old=0 new=0xc801 rb=0xc801`，bbh/bac_if/qm/dis=0xf20c801、rnr=0xc8→**clock gate 写偏假说排除**。
- stock 对照（`port/owrt-test/logs/p112-stock-img1-0x1000.txt`、`oracle-peek2-img1-full.txt`、`stock-copycredit-traffic.txt`）：空闲 q268 PDFIFO `0x808`（空）；copy_pd[2]/[3] word0=`00000000`（VALID=0），words1..3 动态；`0x13d0=0`；`0x13f0=0`；`0x13f4` 大端-bswap == VIQ28 credit（6/138/496/598/650/722/3016/...动态）；`0x13f8` 低16-bswap == `(credit-16) mod 4096`（如 credit=3016→`0xbb8`=3000）；`0x13fc=0`；QM ISR bit10 stock 也常置位；p112 空闲 q268 `0x101` 后随流量回 0。

## 2. RNR/ACE 指令编码证据与限制（F/S/U）

### 2.1 已确认或高置信的编码

- 指令固定 32-bit、大端字（F：数组为 host CPU 字节序大端读取；`rdp_rnr_write_context` 写入时 `rev32`；p113/p116 pre-enable 读回为 swab32）。opcode 家族统计（F，image1 非 NOP 约 1401 条）：`FC`=NOP（6791）；`06`=135、`B0`=107、`32`=74、`A9`=73、`B1`=59、`AC`=56、`A8`=55、`80`=53、`36`=51、`82`=49、`33`=48、`0A`=47、`83`=40、`30`=39、`81`=35、`84`=34、`AD`=34、`34`=27、`37`=25、`50`=22、`24`=21、`31`=21、`96`=17、`CC`=17、`D6`=14、`86`=14、`12`=12、`94`=12、`C2`=11、`13`=10、`8A`=10、`97`=9、`54`=9、`D7`=9、`8E`=8、`35`=8、`02`=8、`D4`=8、`85`=7。
- **WAIT：`0x24xxxxxx`**（F+S）：全部 21 条 image1 见 §4.4；bits19..4=目标字节地址（如 `24010647`→`0x1064`、`2400D5C7`→`0xD5C`）；低 nibble 几乎全为 `7`，少数 `6`（`0678→0650`、`0A94→0A6C`、`1494→1464`），init `0040 24000000→0x0` 为 `0`。若低 nibble 是 wait 类型/事件选择，`6/7` 差异语义**未知(U)**；但“唤醒/重试后从目标地址继续”有强证据：trace 中 t3 的 `pc=0x1888` 正是其 wait 目标 `0x1888`（p104-trace-all.txt:113-246），且文件内 wait 目标都是循环顶/入口。**不能仅凭现场零散寄存器证明 WAIT 是否有硬件超时/回退到 PC+4**；从 blockA/B 在 WAIT 后还有 `CC...800D` 指令看，H2 假设“事件唤醒→目标，超时→下一条”合理但未证。
- **`0x06` 条件分支 / `0x07` 疑似 CALL**（F+S）：低12位=目标字索引（PC/4，示例 `06800357→0x357*4=0xD5C`、`06800423→0x108C`、`06800440→0x1100`、`06800365→0xD94`）；bits27..20 为条件/predicate（0x00/0x40/0x80/0x62/0x61等，未解析具体条件码）。`0x07` 出现 `07800347→0xD1C`（t13 0x10B0/0x1120、t1 0x0D0C/0x1454、t10 0x15BC、0x160C），而 0xD1C 末尾 `20000000` 很像 RETURN → **0x07 很可能是带链接调用**（S）。
- **`C2` 家族疑为任务唤醒/事件发送**（S）：`C2062E02` 只在 t2(0x1164)/t11(0xB54)/t14(0xD80) 三个 update-fifo 模板退出处出现，且三线程 R12 分别为 `0x19`/`0xA9`/`0xD9`（各自 consumer 线程）；t1 用 `C2042E02`/`C2052E02`、t8 用 `C204AE02`、init 用 `C2042402`/`C2042602`。结合 update FIFO 模板“drain 完→C2062E02→WAIT”，强推断 `C2` 是**用 R12 wakeup 请求唤醒目标线程**的指令；byte1（04/05/06/07）与 byte2（24/26/2E/AE）可能是 source/target 或事件类型，未证（U）。
- **`B0`/`B1` 家族疑为 12-bit 立即数装载/位域操作**（S）：bits15..4 很像立即数（`B143FFF4`→`0xFFF`，与 credit 12-bit 回卷掩码高度吻合；`B0F07124`/`B0907124`→`0x712`；`B08001B4`→`0x1B`；(B0/B1 低字节几乎总以 4/8 结尾）。byte1 高 nibble 可能编码目标寄存器（`B0F0`→R15、`B090`→R9、`B080`→R8、`B0B0`→R11、`B140`→R4……），但低 nibble/byte3 具体位域未证；**不得用其低16位直接当地址**。
- **`32/30/34/35/36/37` 家族疑为 ALU/测试/条件准备**（S）：t13 轮询用 `32A5C026`/`32D5C045`、`3285C026`/`32A5C045`；t14 用 `30958002`/`34058002`；t1 tail 用 `30A5C002`/`3485C003`/`3725C047`；`0x12` 家族（`12053404`、`12042804`、`120504C3`…）可能也是条件/寄存器操作（U）。
- **`82` load / `8A` store/ack 类内存访问**（S）：成对出现且 byte1 低 nibble 很可能是**scratch 寄存器号**（R4/R5/R6），高 nibble 可能编码 space/half/mode。`82B5A080`/`8AB5A408` 在 t14 循环内是唯一内存对，t14 唯一表基址是 `R11=0x16C0`，且 `b1=0xB5` 的高 nibble=0xB 对应 R11 → 支持“`b1` 高 nibble 也参与基址/模式”；t1 用 `82B5A202`/`8AB5A02B`（同样 b1=B5，R11 low=PD FIFO 0x1740）。t13 blockA 为 `82A6A020`/`8AA53E09`（b1=A6/A5），blockB 为 `82852020`/`8A843E09`（b1=85/84）；其具体地址寄存器/偏移**未解析(U)**。
- 其他：`A8/A9/AC/AD` 多为 load/store/mov/多字操作（t13 成功路径 `A954.../AD64...` 明显像搬运 PD/描述符字段）；`8F/81/96/97/94/86/85/80` 疑为比较/字段提取/DMA/系统操作；`CC/CD` 疑为标志/清事件/分支辅助（t14 循环 `CC040121`、helper `CC0782A3`、t13 `CC07800D`）；`D0/D3/D4/D6/D7` 疑为位域/状态测试（t12 recycle 与 t3 大量使用）。**除 NOP/WAIT/条件分支/C2 外，不把具体助记符当事实。**

### 2.2 ISA 缺失的证明

- `port/rdpa-core/rdd`、`vendor/broadcom-sdk/rdp`、`kernel-4.1.45`、`bgw-cfe/work` 只有 `runner_fw_*.c` 数组、`rdd_runner_*_labels.h`/`defs_auto.h`/`tasks_auto.c`；无 `.lst/.map`、无反汇编工具、无 RNR/ACE 模拟器；`port/xrdp/gen-src/rdp_subsystem/runner_fw_1.c` 是唯一微码形态。
- `vendor/broadcom-sdk/rdp/firmware/cpu/xrdp` 只有旧代 host driver（`rdd_cpu_rx.c` 等），不含 CPU_RX_COPY 微码；旧 `rdd_init.c` 只写 context，不暴露指令语义。
- 结果：**“0x1064 判定字段的精确位/地址”在现有材料下不可严格证明**；下文给出可证部分、强推断与可证伪假设。

## 3. t13 完整控制流与块 A/B 结构（F=流，S=语义）

### 3.1 反汇编清单（关键区，按地址）

```
0xD94: 80d5a000 a8d60404 b08001b4 82a5a400   ; 入口/第一轮初始化
0xDA4: a8a60604 31868003 33268047 0a2c7c05
0xDB4: 92c62020 b0900014 06400377 34068002   ; 0xDBC 06400377 -> 0xDDC（条件/跳过 0xDC0..0xDD8）
0xDC4: 31850003 33250047 0a2c7cd0 92c62022
0xDD4: b0900004 34050002 ad5c24e0 a95cb810
0xDE4: a9598fad a950840c ad498a00 cc042280
0xDF4: 32f15e02 33115e61 32a15ec1 ac87ae00
0xE04: 96d400c0 ac879760 120544c3 0264e38f
0xE14: 84f8a140 06210388 80f7a1a0 0a8c6004   ; 0xE18 -> 0xE20
0xE24: b0910004 8407a120 06010446 b0904004   ; 0xE2C/0xE38 06010446 -> 0x1118(旁路出口)
0xE34: 8407a120 06010446 b1116784 9c852100
0xE44: 32f15e82 32915ef0 808421e0 06220396   ; 0xE50 -> 0xE58
0xE54: 8294a020 fc000000 d3142107 fc000000
0xE64: fc000000 82852020 36815ec1 1626a0b2   ; 与 blockB 同款 82852020
0xE74: 30888003 a8900408 aca9ae40 0a99f878
0xE84: ad69c800 adacb800 80d02140 8ad6a3e0
0xE94: 8316a400 81442220 066203aa 8154a000   ; 0xE9C -> 0xEA8
0xEA4: 8154a020
0xEA8: 32f16680 acdb4000 b1700004 33616603
0xEB8: 9cd6a1e0 96d68100 80d6a140 816b21a0
0xEC8: 062203b4 837ba020 80f72000 81ad2000   ; 0xEC8? -> 0xF??（此四字节条件跳目标=0xED0 一带）
0xED4: 81ad2000 b0d00804 8aa521e0 85b6a140
0xEE4: 840d2360 066183f7 b0a00004 d0fb2360   ; 0xEE8/0xF08/0xF2C/0xF50 -> 0xFDC
0xEF8: 85ad2360 816b2360 062203c1 837ba020
0xF04: 840d21a0 06a183f7 80f7a360 80a52360
0xF14: d0fb21a0 85ad21a0 816b21a0 062203ca
0xF24: 837ba020 840d21a0 06a183f7 80f7a1a0
0xF34: 80a521a0 d0fb21a0 85ad21a0 816b21a0
0xF44: 062203d3 837ba020 840d21a0 06a183f7
0xF54: 80f7a1a0 80a521a0 d0fb21a7 fc000000
0xF60: fc000000 85ad21a0 80a72000 816b21a0
0xF70: 062203df 837ba020 d4aa2360 814a2360  ; 0xF74 -> 0xF7C?；下面重复 0x1010/1030->0x1050
0xF80: 062203e3 835aa020 80a52360 d4aa21a0
0xF90: 814a21a0 062203e8 835aa020 80a521a0
0xFA0: d4aa21a0 814a21a0 062203ed 835aa020
0xFB0: 80a521a0 d4aa21a7 fc000000 fc000000
0xFC0: 814a21a0 062203f4 835aa020 068003b9  ; 0xFD0 -> 0xEE4
0xFD4: 81b6a000 80f72000 fc000000 d0fb2347
0xFE4: fc000000 fc000000 80f72000 02456414
0xFF4: 80a52340 d4fa2360 84a52360 814a2360
0x1004: 06220403 835aa020 840521a0 06618414  ; 0x1004/0x1024/0x1044 条件跳 0x100C/0x102C/0x104C
0x1014: 80f7a360 d4fa21a0 84a521a0 814a21a0
0x1024: 0622040b 835aa020 840521a0 06618414
0x1034: 80f7a1a0 d4fa21a0 84a521a0 814a21a0
0x1044: 06220413 835aa020 80f7a1a0 d4fa2147
0x1054: fc000000 fc000000 0600042c b1100004  ; 0x105C 0600042C -> 0x10B0（旁路 blockA，若条件成立）
0x1064: 32a5c026 32d5c045 b0f07124 12053404  ; blockA 轮询 0x1064
0x1074: 06800423 82a6a020 8aa53e09 24010647  ; 0x1074 -> 0x108C(ready)；0x1080 WAIT->0x1064
0x1084: cc07800d fc000000 8f4c2143 81502320  ; 0x1084/0x1088 仅超时/回退路径可达
0x1094: a9540bd6 a954a018 ad647800 8f79a403  ; blockA ready 后处理（搬运/更新字段）
0x10A4: 0680042f 36a5c045 cd67c28a 07800347  ; 0x10A4 -> 0x10BC(blockB)；否则辅助路径 call 0xD1C
0x10B4: b0f002e4 fc000000 a9240fa0 a924a003  ; blockB setup 从 0x10BC 开始
0x10C4: a9347400 a9389800 b0801004 a930841d
0x10D4: a9842407 3285c026 32a5c045 b0907124  ; 0x10D8 blockB 轮询；0x10E0 load 0x712
0x10E4: 12042804 06800440 82852020 8a843e09  ; 0x10E8 -> 0x1100(ready)；fail: load/store + WAIT
0x10F4: 24010d87 cc04800d fc000000 06800365  ; 0x10F4 WAIT->0x10D8；0x1100 -> 0xD94(入口)
0x1104: 3685c045 cd24c30a 2400d947 fc000000  ; 0x110C WAIT->0xD94 主循环等待
0x1114: fc000000 b0800064 50140409 07800347  ; 0x1118 备用出口：load imm + call 0xD1C
0x1124: b0f002e4 fc000000 06800365 fc000000  ; 0x112C -> 0xD94
```

> 注：上面个别 `0x06` 条件跳的目标是“低12位×4”，如 `0xE18` 的 `06210388`→`0x388*4=0xE20`（S，分支目标公式高置信；`0xE2C/0xE38` 的 `06010446`→`0x1118`、`0xE9C` `066203aa`→`0xEA8`、`0xEE8` `066183f7`→`0xFDC`）。0xEC8 处 `062203b4` 之后紧接 0xED0 附近 `81ad2000`，若目标=0xED0 则像条件跳过一两条；未逐位验证。

### 3.2 块 A 的判定与资源（F/S/H）

- **判定指令序列**（F）：`0x1060 B1100004` → `0x1064 32A5C026` → `0x1068 32D5C045` → `0x106C B0F07124`（立即数 `0x712`，S）→ `0x1070 12053404` → `0x1074 06800423`（ready 则跳 `0x108C`）。
- **失败/重试路径**（F）：`0x1078 82A6A020`（load 类）→ `0x107C 8AA53E09`（store/更新/ack 类）→ `0x1080 24010647`（WAIT→`0x1064`）。`8A..3E09` 在整个 image1 只出现在 blockA(0x107C) 和 blockB(0x10F0)，说明两者是同一种“资源等待失败处理”模板（S）。
- **就绪路径**（F）：`0x108C 8F4C2143 81502320 A9540BD6 A954A018 AD647800 8F79A403` → `0x10A4 0680042F` → `0x10BC`；这 6 条是典型的多字 load/store/mov/字段搬运，作用应是**把 PD/缓冲信息推进到下一阶段**（S）。
- **资源候选（按可能性）**：t13 入口只持有 `R11={0x1480,0x13F0}`、`R14={0x400,0x13D0}`，因此 blockA 的 `82A6A020/8AA53E09` 访问对象必是这四表之一或 RNR 内部寄存器/PSRAM 命令口。最小充分假设：**blockA 在等待“一个可用的 packet buffer / PSRAM allocation”**，即：从 PD FIFO 取到 PD 后，用 `PSRAM_GET_NEXT_SCRATCHPAD(0x13D0)`（或等价硬件命令）取下一块 PSRAM 缓冲；若 PSRAM 命令不完成/返回 no-buffer，就 `0x1078/0x107C` 处理事件并 `0x1080` 睡眠重试（S/H）。这解释了为什么 blockA 只在 t13 独有、且 p116 写 clock gate 不能恢复：**PSRAM 控制器/命令通路/缓冲池问题**，而不是简单寄存器值。
- **备选**：blockA 可能在等 **dispatcher credit 可用**（`0x13F0` word2/可用额度）；现行 credit=20→word2=4，如果条件要求 `>某阈值` 或 `credit` 字段被高/低位掩码读取，则 4 可能不满足。但 p87 已把 0x13F0/4/8 强改仍不恢复，说明**如果**卡在这里，原因不是“表值低”而是“credit 更新事件未到达/阈值判定读的是别的字段”（H）；且健康 stock 在 credit=6 时也能排空 q268，故“低 credit 本身必卡”不成立。
- **还需要解释**：为什么 blockA 的 `0x712` 重试/超时没有救活？H：0x712 可能不是超时，而是某 mask/状态轮询次数；或 WAIT 是无限等事件；或触发条件需要 host 侧完成一次 buffer recycle/credit 归还，而 probe host 没做（例如缺 ring17/18、ring3/4 初始化或 feed 补给缺陷），硬件不产生事件。

### 3.3 块 B 的判定与资源（F/S/H）

- **前导设置**（F）：`0x10BC A9240FA0 A924A003 A9347400 A9389800 B0801004 A930841D A9842407` → `0x10D8 3285C026 32A5C045` → `0x10E0 B0907124`（`0x712`）→ `0x10E4 12042804` → `0x10E8 06800440`（ready 则 `0x1100`）。
- **失败路径**（F）：`0x10EC 82852020`→`0x10F0 8A843E09`→`0x10F4 24010D87`（WAIT→`0x10D8`）；**注意 B 的 load/store 用 `85/84`，A 用 `A6/A5`**，说明 A/B 改用了不同 scratch 寄存器/字段（S）。
- **完成路径**（F）：`0x1100 06800365`（无条件? 目标 `0x365*4=0xD94`）回到任务入口；`0x1104 3685C045 CD24C30A 2400D947`（WAIT→`0xD94`）是主等待。`0x10F8 CC04800D`/`NOP` 在 WAIT 之后，可能是超时/错误回退路径（H）。
- **判断**：blockB 更像是 **确认 PD/credit 的最终状态（例如 PD valid 或 credit 计数一致）后结束本 PD**；若就绪直接回 `0xD94` 等待下一轮。A/B 组合可看作：**A 获取/准备缓冲 → 成功搬运字段 → B 检查/完成并回入口**，或者反过来（先检查 credit，再提交/搬运）。精确方向因 ISA 未證（U），但两 block 是同一轮处理中两次独立等待（F）。

### 3.4 共享出口/helper（0xD1C）与控制旁路

- t13 的 `0xE2C/0xE38 06010446 -> 0x1118`：备用出口，执行 `B0800064 50140409`（立即数 `6`、操作 `0x50`）→`07800347` call `0xD1C`→`B0F002E4`（立即数 `0x2E`）→`0x112C 06800365 -> 0xD94`。可能对应“异常/错误完成/直接释放”的快速出口（S）。
- `0x105C 0600042C -> 0x10B0`：跳去 `07800347` call `0xD1C`→`B0F002E4`→ fallthrough 到 blockB `0x10BC`。若 `0x06` 是条件分支，则某些状态下**跳过 blockA**（例如首轮初始化/无缓冲）直接 helper+blockB；若它是无条件，则 blockA 只由其它路径进入（但 0x1060 是紧邻 fallthrough，故更可能是条件跳转，S）。
- helper `0xD1C..0xD58` 特征（F）：`0A09F806 AD59C000 B1400004 20800000 B0F00174 CC0782A3 AD59B800 B143FFF4 840AA280 06008356->0xD58 A957980E B1400004 20800000 B0F00304 CC07A286 20000000`。其中 `B143FFF4` 的 `0xFFF` 极像 **12-bit 信用回卷掩码**（S），`0x06008356` 形成内部循环，末尾 `20000000` 像 RET（S）。helper 被 t13/t1/t10 共用，最可能做 **credit/可用额度更新或 buffer 释放记账**（S/H）；若其依赖的计数字段/事件未初始化，也可能导致 A/B 等待失败。

## 4. 对照 t2/t11/t14、t12、t3（F 模板，S 语义）

### 4.1 update-fifo 线程统一模板（t2/t11/t14）

```
t2  0x1140: 30958002 b08001b4 0a24fc09 34058002 b0901004 cc040121 82b5a080 8ab5a408 06800450 c2062e02 fc000000 24011407
t11 0x0B30: 30958002 b08001b4 0a24fc09 34058002 b09010a4 cc040121 82b5a080 8ab5a408 068002cc c2062e02 fc000000 2400b307
t14 0x0D5C: 30958002 b08001b4 0a24fc09 34058002 ac94a400 cc040121 82b5a080 8ab5a408 06800357 c2062e02 fc000000 2400d5c7
```

- 三者 word0/1/2/3、word5..word10 完全逐字相同（F）；仅 word4 与 branch/wait 目标不同：t2 `B0901004`→0x19 唤醒 t1；t11 `B09010A4`→0xA9 唤醒 t10；t14 `AC94A400`→0xD9 唤醒 t13（F：R12 在 rdd_init 分别写入）。
- **为什么 t14 word4 与 t2/t11 不同仍是未决(U)**：若 `B0/B1` 是立即数装载，t2/t11 的立即数 `0x100`/`0x10A` 可能编码 update FIFO 表项字段/队列数，而 `AC94A400` 是负载类指令（byte1=0x94 高 nibble=9 仍指向 R9）。**不能把 word4 当作 update 表地址**（表地址已在 R11=0x1540/0x1640/0x16C0）。
- 循环中 `82B5A080/8AB5A408` 后 `0680xxxx` 回入口，全部处理完后 `C2062E02`（用 R12 唤醒 consumer）→`NOP`→WAIT 回入口。**如果 t14 被 QM 唤醒并 drain，它就会执行这条唤醒链**；p116/p118 的 `upd8 wr=rd` 证明 t14 实际排空过 update FIFO（F）。
- **t1/t2 是已知工作链参照**：p118 ring0 `pkts=1`（post-lport 有 1 个包到 ring0），说明同模板的 t2→t1 唤醒、PD 消费、credit 机制在这个板上至少工作过一次（F/S；ring0 是否来自 q256 需与 host 计数核对）。

### 4.2 t12 recycle（对照）

- 入口 `0x16FC`、主 WAIT `0x1848->0x16FC`；内容含 `B091B004`（立即数 `0xB00`=CPU_RING_INTERRUPT_COUNTER 高半 R12）、`B0F1A004`/`B0D1A004`（0xA00）、`82A52020/82A52040`、`D6952057/D6F52117/D6D52080/D69B2057/D31B2047/D71B2080` 等（F）。与 t13 的 `82..2020` 共享部分 op 形态，但 t12 **使用 R12 的 ring 表/计数地址（0x3000|(0xB00<<16)）**，t13 的 R12=0 且无 ring 表；因此 t13 阻塞**不是缺 recycle ring 本身直接导致**（p94/p116 已 A/B 证明开 ring17/18 仍冻）。
- p116 `cpu_rx_ring_create` 后 `rec17/18 freed=0`、feed16 填充 `short=1447` 等现象属于 host 配套缺口，可能**间接**导致 t13 的 buffer/credit 事件不产生（H），但不是 t13 blockA/B 代码直接访问的表。

### 4.3 t3 coalescing（对照）

- 入口 `0x1854`，entry 设置含 `B0A00004 B0901284 B0B01244 B0A000C4`，主循环 `0x1888..0x18D4`（WAIT→`0x1888`）；p104 trace 显示它持续运行（pc=`0x1888`，ev=1/2，累计 127 条），p118 `prof_sts curr_thread=3,idle=1`（F）。t3 正常说明 RNR core1 调度、clock、WAIT/唤醒硬件本身没有整体坏；问题局限于 t13/t14 的外部事件依赖或 t13 内部等待（S）。
- t3 使用的 `R13=0x1570`（INTERRUPT_COALESCING table）、`R12=0x3000|(0xB00<<16)` 与 t13 完全不同；host `rdd_cpu_rx_interrupt_coalescing_config` 写 0x1570 timer/0xB00 max_size 并首次 wake t3（`rdd_cpu_rx.c:121-152,226-244`）。stock 0x1570=500、probe=0/10 的差异只影响 coalescing timer，不应阻塞 t13 的 PD 消费（除非 host 的 t3/t12/feed 联动间接影响；H）。

### 4.4 image1 全部 WAIT（F，供 PC 对照）

```
0x0040 -> 0x0000 low0 (init)
0x0248 -> 0x0164 low7 | 0x02A0 -> 0x0254 low7 | 0x0678 -> 0x0650 low6 | 0x06C8 -> 0x02AC low7
0x0A94 -> 0x0A6C low6 | 0x0B5C -> 0x0B30 low7 | 0x0CEC -> 0x0B68 low7 | 0x0CF8 -> 0x0C84 low7
0x0D88 -> 0x0D5C low7 (t14) | 0x1080 -> 0x1064 low7 (t13 A) | 0x10F4 -> 0x10D8 low7 (t13 B)
0x110C -> 0x0D94 low7 (t13 main) | 0x116C -> 0x1140 low7 (t2) | 0x13E8 -> 0x1178 low7 (t1)
0x1494 -> 0x1464 low6 (t1 tail) | 0x1534 -> 0x14E0 low7 | 0x159C -> 0x1540 low7 | 0x16F0 -> 0x1680 low7
0x1848 -> 0x16FC low7 (t12) | 0x18D4 -> 0x1888 low7 (t3)
```

## 5. 现场卡点与等待模型的耦合判断

1. **可证链条（F）**：q268 的 PDFIFO 长期停 2 个 VALID PD（`0x14a0/0x14b0` raw word0=`00861085`，VALID=raw byte0 bit7=1）；UPDATE FIFO[8]（0x16c0..0x16dc）全 0、`Qm upd8 ptr` 为 `5/5`/`6/6`（wr=rd，t14 已排空）；VIQ28 credit 恒 20（0x13f4=20, 0x13f8=4）；QM q268 `not_empty=1,pop_ready=1`；DQM pushed 持续涨但 popped 冻结（p118 8、p116 7、p104 7）。→ QM 不是不愿 pop，而是 **PDFIFO 满且 t13 不再消费/归还**。
2. **t13 至少消费过若干 PD（S）**：p118 popped=8 而 PDFIFO depth=2（2 pending）→ 至少 6 个 PD 曾被移出/处理；p100/init 完成时 PDFIFO 已是 `0x901`（2 pending），说明停滞发生在 **初始化阶段或启动后第一批包**，不是 ARP 后才突然发生。与 t14 已排空 5/6 个 update entry 一致（F）。
3. **停滞形态（H1，最可能）**：t13 在 blockA 或 blockB 的 `WAIT` 上睡眠（`0x1080`/`0x10F4`），等待一个由硬件/host 侧动作产生的事件（PSRAM 命令完成、credit 到达阈值、buffer 可回收等）。此时 t14 后续即使排空 update FIFO 并执行 `C2062E02`（R12=0xD9）发出主唤醒，也**无法**把它从内部等待中救出；它不返回 `0xD94` 主等待，因此 QM 再也没有可写空间，t14 也因 update FIFO 空而没有新工作（与 upd8 wr=rd、t14 后续 trace 无活动吻合，S）。
4. **停滞形态（H2）**：t13 实际停在主等待 `0x110C->0xD94`，但 t14 的主唤醒编码/RNR 唤醒屏蔽/context（例如 `R12=0xD9` 与普通 `THREAD_WAKEUP_REQUEST=+1` 的 bit3 差异）在 CPU_RX_COPY 路径不被硬件识别，导致后续唤醒全部丢失；首次启动能处理 5-6 个 PD 可能因为 QM 启动阶段直接发过 `wakeup` 或第一次唤醒有效。若是 H2，则 **driver/rnr 只读观测 `CFG_CPU_WAKEUP`/`wake` 与 trace wakeup_log** 就能区分：H1 会在 blockA/B PC 有等待记录，H2 在 `0xD94` 等待且 wake 位被置但 task 不进入。
5. **H3（需排除）**：t13 在 blockA/B 等的是 `CPU_RX_SCRATCHPAD(0x400)` 或 `CPU_RX_PSRAM_GET_NEXT(0x13D0)` 的特定握手，而 probe 只 dump 了 0x13D0 的**首字**/空闲时刻（全 0）；若命令/结果在 0x13D0+0x4..0xC 或 0x400+偏移，或只在微秒级存在，当前日志看不见。需高频率全 16B/512B 抓取。
6. **已排除/降权**：0x13F0 poke（p87 写入后固件不回写、VIQ28 仍 20、popped 不变→不能靠写解锁）；PSRAM clock gate 写偏（p116 AG VA 回读 0xc801 仍冻）；QM ISR bit10（stock 也置位）；缺 ring17/18 单独导致（p94/p116 开启仍冻）；`wake_req=ffffffff` 误读；t3 心跳正常。

## 6. 最小可验证实验（按优先级，均由已有参数/小 patch 完成）

### P0（不改固件，只用现有 probe 参数/日志）
1. **在有 ARP/ICMP 流量时抓 t13/t14 trace**（不要把 trace 放在空闲窗口）：
   - 参数：`rnr_trace_ms=2000 rnr_trace_mode=1 rnr_trace_task=13 rnr_trace_wakeup_log=1`（注意 p104 打印 `dis_wakeup_log=1`，请确认该位为 0 时才记录唤醒事件；用 `rnr_trace_wakeup_log=0/1` 对照），同时从 host 侧持续发 ARP/ICMP 使 q268 `DQM pushed` 增长。
   - 预期：若 trace 仍 all_ff/total_cnt=0，而 t14 task=14 trace 有记录，则 t13 确实在“不触发采样的事件等待”或代码未调度；若出现 pc 落点 `0x1064/0x1078/0x10D8/0x10EC/0x110C`，即直接证实 H1/H2。
2. **抓 t13/t14 的当前 PC/状态**：`driver/rnr get cfg_pc_sts 1`（只读）与 `driver/rnr sts 1` 在流量前后各读几次；`CFG_PC_STS` 字段（`XRDP_AG.h:3734-3781`）`CURRENT_PC_ADDR bits0..12`、`PC_RET bits16..28`；`PROFILING_STS`（`XRDP_RNR_REGS_AG.c`）：`IDLE bit13, CURR_THREAD bits14..17, PROFILING_ACTIVE bit18, OVERRUN bit19`。p118 post-lport `curr_thread=3` 说明当时 CPU 正在跑 t3；若流量瞬间抓到 `curr_thread=13` 则 t13 至少被调度过。
3. **高频率 dump 关键表**（已有 diag 机制采样间隔调小到 1ms 或事件触发一次）：`0x400..0x41F`、`0x13D0..0x13DF`、`0x13F0..0x13FB`、`0x13C8..0x13CF`、`0x13EC..0x13F3`、`0x1480..0x14BF`、`0x16C0..0x16DF`、`0x1678..0x1687`、q268 PDFIFO (`QM+0x6000+4*268`) 与 q268 DQM pushed/popped。重点看 `0x13D0` 是否出现非零命令/状态，`0x400` 是否出现非零握手，`0x1678` 是否变化。
4. **在 q268 有 pending 时做定向唤醒**（`misc wakeup 1 14` 先、`misc wakeup 1 13` 后；等价写 RNR1+0x4=14/13，已有 p92 证明该寄存器写保留但未配合流量/wakeup blob；注意这是写 RNR，需 lead 批准上板）：若 `popped/PDFIFO` 立即前进，说明 t13 只是缺唤醒（H2）；若仍不变，说明内部等待/事件（H1）。
### P1（小 patch，需下一次构建）
5. **在 probe 的 `rdp_block_enable` 前 dump 全 16 线程 context**（当前 p116 hook 只 dump t13/t14；同代码可扩展循环 `thread=0..15, offset=thread*0x80`，32 words raw + logical w4/w5/w8/w10）。作用：验证 stock/后续 build 的 t13/t14 与 p116 一致，并看其它线程是否有非零 scratch/等待状态；注意**必须在 enable 前**（enable 后读 RNR_CNTXT/INST 返回每核固定 pattern，p113/p116 证据；`XRDP_RNR_REGS_AG.c:34-49` GLOBAL_CTRL.EN 文档说明 reset 时 CPU 才能访问 instruction/context memory）。
6. **在 t13/t14 被 enable 后立即读 `cfg_pc_sts` 并在每次 q268 push 后记录一次**，另增加一个 `rnr_dump_t13_state` 诊断：输出 `0x400` 全 512B、`0x13D0` 全 16B、`0x13F0..0x13FC`、`0x1480..0x14BF`、`0x16C0..0x16DF`、`0x1678` 与 `QM q268 bell`。
7. **trace 时关闭 normal sampling、只记录 wakeup 事件/分支**：确认 `trace_config` 的 `mode`/`dis_wakeup_log`/`task`/`wrap` 位域（`xrdp_drv_rnr_regs_ag.c:2104-2132`）设置；p104 的 `dis_wakeup_log=1` 很可能正是看不到唤醒类记录的原因（H）。
8. **（条件允许时）A/B host 配套补全**：在 probe 已打开 ring17/18 的基础上，检查 feed16/ring3/4 是否真正被 `rdp_cpu_fill_feed_ring` 填满（p116 `fill calls=1463 filled=1 short=1463` 很可疑），确认 host 侧确实提供并回收 PSRAM/host buffers；若 t13 等的是 buffer 回收事件，这会直接消除阻塞。不要硬编码 stock 的 `0x13f4/0x1678` 等动态值。

## 7. 未决问题（必须诚实保留）

- **0x1064/0x10D8 的精确判定位/寄存器**：缺 RNR ISA/ACE 编码文档，无法把 `32A5C026/32D5C045/B0F07124/12053404` 的每个字段映射到架构寄存器名或 SRAM 地址；现有证据只能证明它们构成 A/B 两个平行轮询状态机、并在就绪时分别跳 `0x108C`/`0x1100`。
- **0x712 的精确语义**：可能是超时计数、轮询次数、位掩码或事件选择；`B143FFF4` 的 `0xFFF` 很像 credit 12-bit 回卷掩码（S），但非直接证明。
- **`C2062E02` 是否真正被 RNR 调度器识别为 wakeup**：模板/semantics 强但未直接在 t14→t13 链路上观测到 PC=0xD94 唤醒；p92 写 `CFG_CPU_WAKEUP` 13/14 无效果只证明该寄存器写不会立即让处于内部等待的线程运行（或写路径不对）。
- **0x1084/0x10F8 的 `CC...800D`**：可能是 WAIT 超时后的处理，也可能是异常出口；需 ISA 或 trace 才能定。
- **p116/p118 的 `copy_pd[2]/[3]` 字段解码**：本报告只采用 `VALID=byte0 bit7` 与 raw 值；字段位域见前序 qm-cm/rxcopy 报告，不在此重复。

## 8. 参考文件与哈希

| 文件 | 说明 | sha256 |
|---|---|---|
| `port/xrdp/gen-src/rdp_subsystem/runner_fw_1.c` | image1 微码数组（分析主体） | `222720bc494c8ea2d049a22dc2491cd10c770762377f80ebb1bf54683dc686d4` |
| `port/owrt-test/logs/board-p116-load.txt` | p116 pre-enable t13/t14 真值、init 链 | `0e8a07ea625eccf13bf3b3b923b78312a8d6d042dda649c2c8f92a16bcfa102f` |
| `port/owrt-test/logs/p116-summary.txt` | p116 现场总结（q268 冻结/clock gate 排除） | `58dfbe9e3891b94d8064cab8c9a2d2d0023eb34ebee45576f190a8951e5e9ace` |
| `port/owrt-test/logs/p118-run-console.txt` | p118 pre/post-lport 状态、popped=8、upd8 | `43bd63adb6dd45e5b2fa8af3a0f4b520e809d4f428f00d46ef16980a3d4e58d7` |
| `port/owrt-test/logs/p112-stock-img1-0x1000.txt` | stock image1 表值（0x13c0-0x13ff） | `bd7b94800804f4bffbd0477d90520ac6cbcd18f5d989961cb4c1318cd3d96e5b` |
| `port/owrt-test/logs/p116-live-query.txt` | p116 live 诊断（timer 等） | `b8bf238d21a21d526aca2a321728c98db5909f65a0638ad1d25eef37745540b4` |

源码依据行号：`rdd_init.c:440-590`（image1 context），`:569-579`（t13/t14）；`rdd_runner_1_labels.h:32-35`；`rdd_runner_defs_auto.h:202-511`（表地址/大小）；`rdd_data_structures_auto.h:1451-1482,3276-3289,3483-3496,3561-3572,3707-3718,3765-3777`；`rdd_runner_reg_dump_addrs.c:420,640,670,740,910,950`（RDD 表 dump 描述，仅字节/结构无寄存器语义）；`data_path_init.c:1546-1548,2248-2264`；`rdp_platform.c:106`；`XRDP_RNR_REGS_AG.c:34-49`（EN 文档）；`XRDP_QM_AG.c:2740`（rnr_task 注释）；`XRDP_DSPTCHR_AG.c:1021-1025,1133-1142,8126`；`rdp_drv_dis_reor.h:47,52`；`xrdp_m3_probe_main.c:4470-4555`（diag wake_req 误称）、`:5196-5322`（p118 copystate hook 区域，当前版本可能已变）。
