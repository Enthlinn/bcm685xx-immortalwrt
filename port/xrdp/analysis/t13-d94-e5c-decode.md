# t13（CPU_RX_COPY）D94→E5C/D3/E68 解码与 p138 QUAD/PSRAM 判读

日期：2026-12-26（含 13:27-13:36 的 p138 实测与 stock QUAD 对照）  
范围：只读分析；未改源码/ko/板子。任务：task-105（m7-d3-decode，lead m05374/m05408）  
关联：`t13-E68-decode.md`、`t13-q268-stall.md`、`t13-wait-decode.md`、`t13-early-trace-analysis.md`、`t13-d94-e5c-decode.md`（本文）

## 0. TL;DR（先给结论）

1. **0xD3 指令族（尤其 0xE5C `D3142107`）是 t13 在 D94→E68 之间唯一的新增同步点**。stock p135 trace 每个周期固定 `Scheduler: DMA RD` → 14 ticks → `CS idle->active task13 PC=0xE68`；代码中没有任何分支/WAIT 以 0xE68 为目标，0xE68 只能从 0xE5C 顺序到达（E60/E64 是两条 NOP）。因此**高置信**：0xE5C 是一条发起/等待内存（DMA）读的阻塞式指令，E68 是 DMA RD 完成后的恢复 PC（PC=E5C+0xC，跨 2 条延迟槽 NOP）。“D3=阻塞 DMA RD”仍是推断而非 ISA 文档事实；RNR ISA/反汇编器全仓不存在。
2. **D94→E5C 只显式持有 4 张表基址**：R11=0x13F0_1480（高半 credit 0x13f0、低半 PD FIFO 0x1480），R14=0x13D0_0400（高半 PSRAM_GET_NEXT 0x13d0、低半 CPU_RX_SCRATCHPAD 0x400），R12=0；R1 在 0xE3C 被 `B1116784` 置 0x1678（CPU_RX_COPY_LOCAL_SCRATCH），紧接 0xE5C 的 D3 高半字节=1（R1）；0xE54 `8294A020` 的高半字节=9（R9=0x400，刚由 0xE30 置）。`0x82/0x8A` 指令族 byte1 高 4 位是**基址寄存器选择**（t2/t11/t14 同模板但 R11=0x1540/0x1640/0x16c0，足以证明）；具体 offset 无 ISA 不能完全拆出。
3. **p137/p138 的 12 条 trace 是同一状态**：`5×FW(ev3)`、`2×DMA RD(ev3 acc=0x400)`、`3×CS idle->active t13 PC=0xD94`、`2×CS ... PC=0xE68`；即捕获到 2 个完整 `D94→DMA RD→E68` 周期，第 3 次 D94 之后只有 2 条 FW、没有 DMA RD/E68。这不是“前 2 包完整成功、第 3 包一定卡死”的 1:1 映射；trace 是采样窗口，q268 累计消耗/队列状态见下。
4. **p138 新硬件窗口（决定下一步排查方向）**：probe 在卡死态 `QUAD0` 的 `psram_hdr/psram_data` 全空且 push/pop 计数=0；但 `ddr_hdr` 非空（push=3/pop=0/used=3，data1=08007274 data2=00018041），`ddr_data` 非空（wr=6/rd=5，read_addr=5，used_words=1，data status2=0x105）。同一时刻 stock 对照（`p138-stock-quad.txt`）四个 debug FIFO **全空**；stock 累计 `psram_data` push/pop=9/9、`ddr_data` wr/rd=367/367。⇒ 新异常聚焦于 **DDRA/DDR DMA FIFO 有未 pop 条目**，而 PSRAM FIFO 无在途请求；“t13 的 PSRAM DMA 卡在 PSRAM FIFO”这一旧表述不成立。但 QUAD0 为 RNR cores 0..3 共享，RNR2（core2/image2，TX）仍活跃，`ddr_hdr/ddr_data` 的 3/1 个未决条目不能只凭 quad0 归属 t13，必须先与“stock 同流量/同空闲”对照并尽量让 core2 静止。
5. **p138 的两个 pending PD 是真实组播包，不是坏数据**：copy_pd[2]=serial37 plen78 bn0=0x15，对应 PSRAM bn0=0x15 @0xA80，Ethernet dst=33:33:ff:4f:0a:99、etype=0x86dd（IPv6 mcast）；copy_pd[3]=serial36 plen60 bn0=0x14，对应 PSRAM bn0=0x14 @0xA00（psrampeek），dst=01:00:5e:00:00:16、etype=0x0800（IPv4 mcast）。0x12 字节前缀是陈旧 18B 文本（两缓冲相同），Ethernet 头从 +0x12 开始。它们不是 host ARP（6 个 host ARP 仍在 q268 的 186 个 DQM pending 里）；因此不能把“ARP 没 reply”直接等同于 q268 没有包，q268 先被组播包挂住了。
6. **最可能卡点排序（结合 p138）**：P0=A) 0xE5C D3 的 DMA 读请求/完成没走通，尤其 **DDR 方向 FIFO 未 pop**（但需排除 core2）；P0=B) 第 3 次 D94 的路径根本没到 0xE5C 或在前序阻塞读（0x82/0x8A 表访问）处挂住；P1=blockA 0x1064/blockB 0x10D8/主 WAIT 0x110C 条件不满足；已弱化/排除：PSRAM clock gate（p138 写 0xc801 回读一致）、VIQ28/flowctrl token 配置（stock 同值）、host feed/recycle 缺失（p116-p138 ring17/18+feed 均开）、q267 差异（q267 从未接包）、credit 表数值（p133 写 256/240 仍无效）。

## 1. 对象、哈希与证据清单

| 对象 | 路径/说明 | sha256 |
|---|---|---|
| 固件 image1 源数组 | `port/xrdp/gen-src/rdp_subsystem/runner_fw_1.c`（8192 words，地址=word_index×4） | `222720bc494c8ea2d049a22dc2491cd10c770762377f80ebb1bf54683dc686d4` |
| 当前 probe 源码 | `port/xrdp/xrdp_m3_probe_main.c`（含 P138 dump / p138_dump） | `24e241788e36aa5245c071481aaf4543f65ff392156c98b2962ade89d899edcf` |
| 当前 probe ko | `port/xrdp/xrdp_m3_probe.ko`（p138） | `5c7ea4373284cef0db63ace518de1f587be40fc8d7bb0036bbf0b023f5c60141` |
| 引导镜像 | `port/owrt-test/logs/p138-summary.txt` 记录 k618p138.elf / dtb | `34564069…` / `621fdcc9…` |
| p138 dmesg | `port/owrt-test/logs/p138-dmesg.txt`（46979B，含 P138 dump、earlytrace、baseline） | `889a371f0e4591d2bd127b6da7e7217158881d17c272376b121682a0a1b6c16e` |
| p138 summary | `port/owrt-test/logs/p138-summary.txt`（task-108 记录） | `392a3ffef973122092517d5f88ba88f75060aba5f022280cc31425006aa25739` |
| p138 quad diff | `port/owrt-test/logs/p138-quad-diff.txt` | `e0b4192df47eb2680b7eaf7c4c09cdbb113bb931d2177bac048e2dbc9997c91b` |
| p138 stock quad | `port/owrt-test/logs/p138-stock-quad.txt`（stock 栈 quadpeek 0x500..0x88f） | `783e2fc6b4aa3f840bb99e9d234e23ca1ddd16be456f1ff43b2d7ee3c399d696` |
| p138 psrampeek | `port/owrt-test/logs/p138-psrampeek-run.txt`（只读 PSRAM 0x9c0..0xbc0） | `3caf0d8a3318c7d9651e3536e6050a615606850ea43c6b08ed84e8a69667165e` |
| p137 summary/dmesg | `port/owrt-test/logs/p137-summary.txt` / `p137-dmesg.txt` | `a3d3788a…` / `ea23114cd72d87e3b35d2aee561d00c08c8974e25e0922d1d2df07d1f19d5659` |
| p135stock trace | `port/owrt-test/logs/p135stock-trace-dmesg.txt`（32 条 trace） | `ba9ad967e70261ba6f08c0fcb843e5640eec99644acc6211f372a9402d5f330d` |
| 数据路径源码 | `port/rdpa-core/rdp_subsystem/data_path_init.c` | `8d8f4c22e0afa116d3824fa4394b494d1b52f95c3f6c02789bf49405225cb147` |
| 上下文初始化 | `port/rdpa-core/rdd/rdd_init.c` | `9ec483f4e45230be4f0a3c8867c43b428d3fbc354583b04a37b430a907effa08` |
| PD 结构定义 | `port/rdpa-core/rdd/rdd_data_structures_auto.h` | `330bf6c16757b4dd7acbbca2bf877cdeefa2d37122c20f97a986d16f50c213ba` |

说明：p138 的 early trace 与 p137 完全同型；p137/p138 的 `total_cnt=0/trace_wp=389` 与缓冲中 12 条有效记录不一致，`trace_wp` 在 p137/p138 中静态不变，不能作为“已写条数”判据。

## 2. t13 0xD94..0x113C 指令流与关键指令族（无 ISA 文档，按实测+对照解码）

### 2.1 已明确的编码规律（事实/强证据）

- 指令固定 32-bit 大端；`0xFC000000`=NOP；`0x24` 高字节=WAIT，位[19:4] 给出目标字节地址（如 `2400D5C7`→0xD5C），低 4 位多为 7（少数 6）。
- `0x06`/`0x07`=分支/调用族：低 12 位为 word 目标（×4），如 `06800357`→0x357×4=0xD5C；`0x07` 形式跳到共享例程 0xD1C（t1/t10/t13 共用），例 0x10B0/0x1120 `07800347`；0xD1C..0xD58 末尾 `20000000` 极像返回。
- `B0`/`B1`：byte1 高 4 位=目标寄存器 R0..R15，bits[19:4]=16-bit 立即数，低 4 位 4（少数 8）。例：`B1116784`→R1=0x1678；`B0910004`→R9=0x1000；`B0904004`→R9=0x400；`B0F07124`→R15=0x712；`B143FFF4`→R4=0x3FFF（shared 0xD1C 内）。
- `0x82`/`0x8A` 族：byte1 高 4 位是基址寄存器。**决定性证据**：t2/t11/t14 的 update 循环代码逐字相同（`82B5A080 8AB5A408`），但三者 R11 分别为 0x1540/0x1640/0x16c0；同一指令必须通过 R11 取不同表基址。`0x82` 更像读/测试，`0x8A` 更像写/清/提交；精确偏移字段仍未证。
- `D3` 族（image1 共 5 条）：`0x75C D3A92207`、`0x7A0 D34D2047`、`0x97C D3372087`、`0xE5C D3142107`、`0x17D4 D31B2047`。多带 2 条 NOP 延迟槽；byte1 高 4 位与紧前刚装载的基址寄存器吻合：0x75C 前 0x754 `B1A17004`→R10=0x1700；0x17D4 前 0x17CC `B111A804`→R1=0x1A80；0xE5C 前 0xE3C `B1116784`→R1=0x1678。
- `C2` 族：t2/t11/t14 的 `C2062E02` 固定出现，使用 R12=((consumer_thread<<4)+9)；t1 用 `C2042E02/C2052E02`，t8 用 `C204AE02`。与 t14 写 update FIFO 后唤醒 t13 的链路一致（强推断）。

### 2.2 t13 关键地址/指令（runner_fw_1.c 行号按 word 顺序）

```
0xD94 (line904) 80D5A000  A8D60404  B08001B4(R8=0x1B)  82A5A400  A8A60604 ...
0xDBC 06400377 -> 0xDDC（跳过 0xDC0..0xDD8 分支块）
0xDDC..0xDF0  AD5C24E0 A95CB810 A9598FAD A950840C AD498A00 CC042280
0xE18 06210388 -> 0xE20；0xE1C 80F7A1A0；0xE20 0A8C6004
0xE24 B0910004(R9=0x1000)；0xE28 8407A120；0xE2C 06010446 -> 0x1118
0xE30 B0904004(R9=0x400)； 0xE34 8407A120；0xE38 06010446 -> 0x1118
0xE3C B1116784(R1=0x1678 COPY_LOCAL_SCRATCH)
0xE40 9C852100  0xE44 32F15E82  0xE48 32915EF0  0xE4C 808421E0
0xE50 06220396 -> 0xE58；0xE54 8294A020；0xE58 NOP；0xE5C D3142107 (D3)
0xE60 NOP；0xE64 NOP；0xE68 82852020；0xE6C 36815EC1；0xE70 1626A0B2 ...
0xE9C 066203AA -> 0xEA8；0xEEC B0A00004(R10=0)；... 0x105C 0600042C -> 0x10B0
blockA 0x1060 B1100004(R1=0)；0x1064 32A5C026；0x1068 32D5C045；
       0x106C B0F07124(R15=0x712)；0x1070 12053404；0x1074 06800423 -> 0x108C；
       0x1078 82A6A020；0x107C 8AA53E09；0x1080 WAIT->0x1064；0x1084 CC07800D
blockB 0x10BC A9240FA0 A924A003 A9347400 A9389800 B0801004(R8=0x100) ...
       0x10D8 3285C026；0x10DC 32A5C045；0x10E0 B0907124(R9=0x712)；0x10E4 12042804；
       0x10E8 06800440 -> 0x1100；0x10EC 82852020；0x10F0 8A843E09；0x10F4 WAIT->0x10D8
       0x1100 06800365 -> 0xD94；0x1104 3685C045；0x1108 CD24C30A；0x110C WAIT->0xD94
0x1118 B0800064(R8=6)；0x111C 50140409；0x1120 07800347(call 0xD1C)；0x1124 B0F002E4(R15=0x2E)；0x112C 06800365 -> 0xD94
0x1138 0640039D -> 0xE74；0x113C 36015EC1
```

- E68 不是任何分支/WAIT 目标；它只能由 0xE50 顺序落入 0xE54→0xE58→0xE5C→NOP→NOP→0xE68 到达。
- `0xE5C D3142107` 之前 0xE3C 把 R1 置为 0x1678；D3 byte1=0x14 高 4 位=1，与 R1 对应。同一指令族在 0x17D4 前把 R1 置 0x1A80，在 0x75C 前把 R10 置 0x1700。这支持“D3 用基址寄存器指向本地命令/元数据表，发起某种内存/DMA 读”。
- 0xE54 `8294A020` 的基址寄存器高 4 位=9，前面 0xE30 刚把 R9 置 0x400（CPU_RX_SCRATCHPAD @0x400，64×8B）；它很可能是一次针对 CPU_RX_SCRATCHPAD 的读（或带偏移的读），但 offset 未解。

## 3. t13 循环中的表/FIFO 访问与资源状态

### 3.1 上下文固定提供的表基址（事实）

- `rdd_init.c:569-580`（`image_1_context_set`）：
  - t13：R11=0x13F0_1480，R12=0，R14=0x13D0_0400，R16=0x0D94_0000。
  - t14：R11=0x16c0，R12=0x000000D9，R16=0x0D5C_0000。
  - 高/低 16 位打包是 RNR 表地址编码（如 t1 R11=0xE00_1740、t3 R12=0xB00_3000）；p116/p126/p127 的 pre-enable 实测 raw 字节交换后完全吻合（t13 w4=13f01480,w5=0,w8=13d00400,w10=0d940000）。
- image1 表地址（`port/rdpa-core/rdd/rdd_runner_defs_auto.h:202+` / p138 baseline）：
  - 0x0400 CPU_RX_SCRATCHPAD（0x200）；0x13c8 CPU_RX_INTERRUPT_ID_DDR（8B）；0x13d0 CPU_RX_PSRAM_GET_NEXT_SCRATCHPAD（0x10）；0x13ec CPU_RX_INTERRUPT_SCRATCH（4B）；0x13f0 CPU_RX_COPY_DISPATCHER_CREDIT_TABLE（3×4B）；0x13fc TASK_IDX；0x1480 CPU_RX_COPY_PD_FIFO（4×16B；group8 中 q267=0x1480/0x1490，q268=0x14a0/0x14b0）；0x1540 UPDATE_FIFO(t2) 与 0x16c0 UPDATE_FIFO(t14)（各 8×4B）；0x15e0 CPU_FEED_RING_DESCRIPTOR_TABLE（16B）；0x15f0 CPU_RX_LOCAL_SCRATCH（16B）；0x1678 CPU_RX_COPY_LOCAL_SCRATCH（8B）；0x30xx ring descriptor（t1 使用，R12=0x3000）。
- 0x82/8A 可能实际访问的表（按基址寄存器推断，**不是 ISA 确认**）：
  - 0x13f0/0x1480 via R11（高/低半字）：t13 的整个循环均可访问 credit / PD FIFO；holm 0x23 在 t14 用 R11=0x16c0 访问 update FIFO 已被同模板证明。
  - 0x13d0/0x400 via R14（高/低半字）：t13 与 t1 共用 R14；0xE54 用 R9=0x400 而非 R14 高半；因此 t13 使用 R14 的低半（0x400）和/或高半（0x13d0）需要在指令级进一步确认，不能仅凭上下文断定。
  - 0x1678 via R1：0xE3C 紧前装载、0xE5C D3 紧跟使用；高度可疑为 DMA/RD 命令表（local scratch 8B）。

### 3.2 p138 快照的各资源实测（事实）

来源：`p138-dmesg.txt:3-87, 170-265`（t=169.36 dump，171.8 early-dump）。

| 表/寄存器 | p138 实测（raw/解码） | 说明 |
|---|---|---|
| 0x0400 scratchpad 0x400..0x43f | 全 0 | 64×8B 大部分未用/为 0 |
| 0x13c8 ITR id | 8ca0d282:0 | 与历史一致；UBUS RNR_INTR_CTRL_ITR 写入值 |
| 0x13d0 PSRAM_GET_NEXT | 0 | 与 stock idle 相同（不能单独作故障证据） |
| 0x13ec INTR_SCRATCH | 0 | — |
| 0x13f0/13f4/13f8/13fc | 0x0；raw 0x14000000→swab32=20；raw 0x400→low16_swab=4；0 | 与 AG VIQ28 credit=20 一致；0x13f8=(20-16)&0xfff=4 |
| 0x1480/1490 (q267 slots) | 全 0 | q267 total=0 |
| 0x14a0 PD[2] | raw 00861085 4e404009 15000844 15004840；valid=1 serial=37 plen=78 bnnum=1 tm1=1 tm0=1 slq=272 flq=268 iport=2 bn0=0x15 | 对应 PSRAM bn0=0x15 的 IPv6 mcast |
| 0x14b0 PD[3] | raw 00861085 3c400009 14000844 14004840；valid=1 serial=36 plen=60 bn0=0x14 | 对应 PSRAM bn0=0x14 的 IPv4 mcast |
| 0x1678 COPY_LOCAL_SCRATCH | raw 001d3c04 00010000（swab 0x043c1d00/0x00000100） | 动态首字；与 0x15f0 首字相同（stock 也如此） |
| 0x15f0 LOCAL_SCRATCH | 001d3c04 f0000100 100000c4 00000080 | 动态 |
| 0x15e0 feed ring desc | raw 10000041 01000000 0000f40b 00000200；widx=1 ridx=2 base=0xbf40000 occ=16383 | host feed16 ridx/widx=0/0 shadow=2/1；ring0 empty |
| 0x16c0 UPDATE FIFO | 全 0；QM upd8 ptr 0xa05 wr=rd=5 | t14 已消耗 5/5；当前无 pending |
| 0x1540 (t2 update) | 全 0 | 注意不是 t14 的表（历史 probe 误打印过 0x1540） |
| QM q268 PDFIFO | ptr 0x901 wr=1 rd=9 delta_words=8 (2×16B slots full) | 2 个 pending PD 冻结 |
| QM q268 total/dqm | total=188/19247，dqm_valid=186/19109，drop=0/0，ne=1 pr=1 | 186 仍在 DQM；2 在 PDFIFO；q267=0 |
| DQM global | tokens=291 pushed=193 popped=7 queued=186 | q268 head/tail API rc=-8（旧API） |
| VIQ28 | credit=20 cmn=689 grntd=16 trgt=0xd27e qsize=0 | 与 stock 相同配置；credit 静止 |
| RNR1 DMA cfg | DDR raw 0x00400380 (base0x380 buf4=2048B static0)；PSRAM raw 0x00000826 (base0x826 buf0=128B static0) | 与 stock 完全相同；DMA 地址 = base + bn×bufsize |
| RNR1 GLOBAL_CTRL | 0x01ffe701；DMA_ILLEGAL bit1=0 | 没有“DMA 非法访问”粘滞位 |
| RNR1 stall1/stall2/idle/jmp | 0/0/0/0xffffff/0x0873ffff（p137）或对应 p138 值 | stall 计数器未计到任何阻塞（可能未使能/不可信） |

### 3.3 0x13f0/0x13f4/0x13f8 与 credit 的语义（事实+推断）

- 事实（stock `stock-copycredit-traffic.txt`）：stock 的 `0x13f4` raw swab32 等于 VIQ28 `CREDIT_CNT`（6/138/496/598/650）；`0x13f8` raw 低16 swab16 等于 `(credit-16) mod 4096`；`0x13f0` 恒 0；`0x13fc` 恒 0。
- 文档（`XRDP_DSPTCHR_AG.c:1021-1045`）：CREDIT_CNT “accumulated credits sent to BBH/RNR; RNR uses it to calculate available credits”；CHRNCY_CNT “BBH sends coherency message per PD; only if at least 1 coherency message can a PD be forwarded to the RNR for processing”。VIQ28 目标地址编码：`target=(ram_addr>>3)|(task<<12)`，ram=0x13f0、task=13 → 0xd27e（`rdp_drv_dis_reor.h:52`；`data_path_init.c:1544-1551`）。
- 因此 0x13f0..0x13fb 是 dispatcher→RNR 的 3-word 信用状态；word1=当前可用 credit，word2=(credit−guaranteed 16)&0xfff 的回卷镜像，word0 在观测中恒 0（不能证明是无用保留；也可能是 coherency/状态字，未证）。
- 事实：p133 试验写 `0x13f4=256`、`0x13f8=240` 后无恢复；写 0 + kick t13 也无效；AG credit 恒 20。⇒ 单改 credit 数值不能让 t13 继续，credit 冻结是下游结果，不是唯一闸门（除非还缺写 coherency/TASK_IDX 等其他条件）。

## 4. 0xE5C、DMA RD 事件与 E68 的因果（按 fact/inference 分层）

### 4.1 已证事实

1. stock（p135 `p135stock-trace-dmesg.txt`）配置 task13 single trace：每个正常周期严格 `Scheduler: FW`→14 ticks→`CS idle->active CPU_IF1_CPU_RX_COPY 0x0d94`；`Scheduler: DMA RD`→14 ticks→`CS idle->active ... 0x0e68`；8/8 周期（trace1）与 32/32（trace2）同样配对。
2. probe p137/p138 同一 t13 trace 配置（mode=1, task13, wakeup_log=1, wrap=1）：12 条中 5 条 FW(acc=0x2)、2 条 DMA RD(acc=0x400)、3 条 CS→D94、2 条 CS→E68；没有 ev=2；#9 D94 之后仅 #10/#11 两条 FW，无 DMA RD/CS。
3. t13 代码从 D94 到 E5C 顺序执行；E68 不是分支/WAIT 目标；E5C 与 E68 之间只有两条 NOP；D3 指令族全部带 2 个 NOP 延迟槽，且前面刚加载基址寄存器。
4. `DMA RD` 的调度事件位（`rdp_drv_shell.c:114-153`）events[12]={Timer,FW,FW wakeup,CPU,BBRX sync,BBRX async,BBTX,Parser,RAM RD,DMA WR reply,DMA RD,DMA WR}; acc=0x400=bit10=DMA RD。

### 4.2 强推断

- 0xE5C `D3142107` 是 D94→E68 之间唯一的**阻塞式内存/DMA 读命令**；它提交/触发读请求，任务等待完成；完成后调度器以 `DMA RD` 事件唤醒 t13，恢复 PC=0xE68（跳过 2 个延迟槽 NOP）。这解释了为什么 stock 正常流中 E68 只在 DMA RD 事件后出现、为什么 trace 没有“0xE5C CS”事件（阻塞不会切出/切回用户可见的 D3 入口 PC，而是直接从 E68 恢复）。
- 第 3 次 D94 后无 DMA RD 事件：可能 (a) 第 3 次到达 0xE5C 但 DMA 请求未完成/未产生事件（请求卡在 quad FIFO 或 AAA）；(b) 第 3 次在 D94..E5C 之间的阻塞读（例如 0xE54 或更早的 0x82 表读）处挂住，未到 0xE5C；(c) 走了 0xE2C/0xE38→0x1118 的错误/特殊分支，绕过 E5C 后在后面等待。仅凭现有 trace 无法在这三者间唯一裁决。
- “E5C 一定访问 PSRAM” **未有直接证据**：其基址 R1=0x1678 是本地 scratch（8B），不是 PSRAM 地址；D3 可能从本地命令/元数据表取参数，再让 DMA 按参数去向 PSRAM 或 DDR。p138 PSRAM FIFO 计数=0 进一步说明不能简单假设它是 PSRAM 数据读。

## 5. p138 QUAD0 新证据：与 stock 的差异及解释

### 5.1 寄存器域与位域（源码依据）

- `XRDP_AG.h:5204-5396`：
  - PSRAM_DATA_FIFO_STATUS（quad+0x608）：FULL bit0、EMPTY bit1、ALMOST_FULL bit2、PUSH_WR_CNTR [8:4]（5b）、POP_RD_CNTR [16:12]（5b）、USED_WORDS [24:20]（5b）。
  - DDR_HDR_FIFO_STATUS（+0x60c）与 PSRAM_HDR 同布局。
  - DDR_DATA_FIFO_STATUS（+0x610）：FULL bit0、EMPTY bit1、ALMOST_FULL bit2、WR_CNTR [12:4]（9b）、RD_CNTR [24:16]（9b）；STATUS2（+0x614）：READ_ADDR [7:0]、USED_WORDS [16:8]。
- `XRDP_RNR_QUAD_AG.c` 仅给字段名/无更多语义（`DEBUG_*_FIFO_STATUS`、`DMA_ARB_CFG_USE_FIFO_FOR_DDR_ONLY` 文档只注明“Select whether to use DDR FIFO only for DDR accesses”，`XRDP_RNR_QUAD_AG.c:3374-3386`）。

### 5.2 stock vs probe 原始值对照（事实）

| 偏移/字段 | stock（`p138-stock-quad.txt`） | probe（`p138-dmesg.txt:16-17`，AG 解码见 :30-33） | 判读 |
|---|---|---|---|
| 0x604 PSRAM_HDR_STATUS | 0x00000002 | 0x00000002 | 两边 EMPTY=1，push/pop/used=0 |
| 0x608 PSRAM_DATA_STATUS | 0x00009092 | 0x00000002 | stock：EMPTY=1，push=pop=9（累计 9 次）；probe：EMPTY=1，push=pop=0 |
| 0x60c DDR_HDR_STATUS | 0x00000002 | 0x00300030 | stock EMPTY=1；probe FREE=0/EMPTY=0，PUSH=3、POP=0、USED=3 |
| 0x610 DDR_DATA_STATUS | 0x016f16f2 | 0x00050060 | stock EMPTY=1，wr=rd=367；probe EMPTY=0，wr=6、rd=5 |
| 0x614 DDR_DATA_STATUS2 | 0x0000006f | 0x00000105 | stock read_addr=0x6f、used_words=0；probe read_addr=5、used_words=1 |
| 0x630/0x634 DDR_HDR_DATA1/2 | 00000000/00000000 | 08007274/00018041 | probe 的 DDR hdr FIFO 有未消费头数据 |
| 0x800..0x88f flowctrl_token[0..35] | token1=8,2=4,8=2,9=2,11=1,12=1,16..19=8,20=1,21=1,22=2,27=4 | 与 stock **逐字相同** | p138 源码内“stock 只设 16..20”的备注与实际 stock raw 不符，以 raw 为准 |
| 0x500..0x533 / 0x53c..0x607 / 0x618..0x627 / 0x638..0x63f | — | 「与 stock 完全一致」（p138-quad-diff） | 除 profiling 计数（early trace 使能）与运行态 FIFO 外无静态配置差异 |
| 其他静态 | DMA_ARB_CFG use_fifo_for_ddr_only=0 rr=0 chicken=0 congest=2；psram base=826/827/828/829 mask fffff000×4；ddr base=0/01000000 mask ff800000×2 | 相同 | 未发现配置偏差 |

### 5.3 PSRAM 数据与 pending PD 的对应（事实）

- p138 dump 用 ioremap(0x82600000, 0x2000) 读：+0x0c 得 0xc801（clock gate 已置）；+0x12 起的字节显示 bn0=0x15 @0xA80 的 Ethernet dst=33:33:ff:4f:0a:99、src=00:e0:1a:5c:24:a6、etype=0x86dd；bn0=0x16 @0xB00 dst=33:33:00:00:00:02、etype=0x86dd。
- 独立只读 psrampeek 读 0xA00（bn0=0x14，对应 copy_pd[3]）：dst=01:00:5e:00:00:16、src=00:e0:1a:5c:24:a6、etype=0x0800（IPv4 组播 60B）。
- copy_pd[2] 解码：valid=1、serial=37、plen=78、bn0=0x15、flq=268、slq=272、tm1=1、tm0=1、iport=2、lan=1、color=1；copy_pd[3]：serial=36、plen=60、bn0=0x14、同其它字段。两个 buffer 与数据完全对上；不是 PSRAM 数据损坏/错位。
- q268 此时 186 个在 DQM、2 个在 PDFIFO；6 个 host ARP 仍在 186 个 DQM pending 中（ARP 尚未被 t13 取到，不能从当前两个 PD 判断 ARP trap 是否最终成功）。
- 注意：p138 的 `tcam_trap=2` 配置了 4 条 arp-vport 规则（summary §3，add_rc=0 lkup_rc=0 find_rc=0），但 host 6 个 ARP 仍未进入当前 PDFIFO；当前两个 PD 是 IPv4/IPv6 组播包。

### 5.4 对“卡住硬件条件”的新判读（强推断/待验证）

1. **PSRAM FIFO 方向基本洗清**：probe `psram_hdr` 与 `psram_data` 都 empty，且 push/pop=0；若 t13 的阻塞读是 PSRAM DMA 且已提交到 QUAD0，至少应看到在途/累计 push；但 stock 同样 PSRAM_HDR empty/push0 而 PSRAM_DATA push=pop=9，说明 PSRAM 数据确实可能走 data FIFO。两侧比较，probe 可能**从未通过 QUAD0 PSRAM 数据 FIFO 发起/完成任何 PSRAM 数据事务**（或该数据事务不走 QUAD0 PSRAM FIFO）。
2. **DDR 方向出现唯一未清空 FIFO**：probe 的 DDR HDR 有 3 个推入、0 pop、3 used；DDR DATA 有 6 write、5 read、1 word 未读、read_addr=5。可能对应 t13 的 D3 读（若从 DDR 读）卡在 quad DMA 引擎，也可能是 RNR2/core2 TX 的 DDR 访问残留（QUAD0 服务 cores0..3，core2 TX 活跃）。在未区分来源前，优先级高但非定论。
3. **一个关键替代解释**：如果当前两个 PD 的 buffer 已在 PSRAM、且 t13 之前 2 次 DMA RD 完成过，那第 3 次 D94 后无 DMA RD 可能是 t13 在 **D94..E5C 之间的非 DMA 阻塞读**（0x82/0x8A 表访问或 0xE54 对 0x400 的读）中卡住，或者由于分支（0xE2C/0xE38→0x1118）未到 E5C。p138 QUAD0 中 PSRAM 全空与“无新 DMA 请求”一致；DDR pending 需要归属验证。
4. **flowctrl token 不是差异**：实测 0x800..0x88f 与 stock 逐字相同（含 token1=8、16..19=8、20=1 等）；`p138_dump` 的 note 只反映源码作者预期，与 stock raw 对照不一致，不能据此怀疑 probe 配错 token。

## 6. “前 2 个成功、第 3 个卡住”的 per-packet 状态分析

### 6.1 trace 与队列计数不一一对应（必须区分）

- trace（p137/p138）:`3×D94、2×E68、2×DMA RD、5×FW`。FW 是调度事件，未必每个都对应 t13 被成功调度（可能来自 t14/QM group8 rnr_task=14）；t13 的 CS 只看到 3 次进入 D94、2 次恢复 E68。
- 队列：q268 PDFIFO 2/2 满（PD[2]/[3] valid）且 `q268 total=188、dqm=186`；DQM `pushed=193,popped=7,queued=186`（global，含 q256 2 个 boot 包，q267=0）。`upd8=5/5` 被 t14 消费；但 **5 次 FW 不等于 5 个包**，`5/5` 是 update FIFO 累计读写指针，`PDFIFO 0x901` 也只能表明当前 2 槽满载。
- 之前报告中“q268 5 个 PD 被消费”应降级为：**确定的是当前 2 个 pending PD 未被 t13 释放；累计已弹出/消耗数量需结合 q268 的推入基线与 DQM 计数另行核对**。现有 trace 只证明至少出现过 2 个完整 `D94→DMA RD→E68` 周期与第 3 个 D94，不足以断言恰好只处理 2 个包。

### 6.2 每包/每轮状态逐项检查

| 状态项 | p138 值/变化 | 是否可解释第 3 次停 |
|---|---|---|
| credit 0x13f4/0x13f8 | 20 / 4 恒；p133 写 256/240 无效；AG VIQ28=20 | 不是单一闸门；但 t13 可能在 blockA/B 等 credit/wakeup 阈值；p133 只改表值未改 VIQ28/coherency，不能完全排除 |
| PSRAM_GET_NEXT 0x13d0 | 全 0；stock idle 也 0 | 单独看不像“耗尽”；若是 t13 的队列指针需要非 0 才可能，需 ISA/更细实验 |
| CPU_RX_SCRATCHPAD 0x400 | 全 0 | 若 t13 用其保存逐包状态，全 0 可能是“未写入/已清零”；不能证明耗尽 |
| COPY_LOCAL_SCRATCH 0x1678 | raw 001d3c04 00010000（p137 001dcd06/100）；首字随时间/流量变 | 动态状态；需确认是否与 D3 的 DMA 命令/描述符相关 |
| feed16 指针 | ridx=2 widx=1，占 16383/16384，host shadow=2/1；ring0 empty | 正常预填满环；t13 上下文无 feed/ring 指针，不能直接操作；不是 t13 内部首卡 |
| update FIFO ptr | 0xa05 wr=rd=5 | t14 已取空，t13 侧无 update pending 可解释“停住”；不是 t13 读 update 阻塞 |
| PDFIFO slot 2/3 | 均 valid，PD serial37/36，数据在 PSRAM 完好 | QM 已交付 2 个可处理 PD；t13 未释放它们，PDFIFO 满后 QM 停止继续下推（popped 停），与队列冻结自洽 |
| QUAD0 DDR HDR/DATA | 3 hdr未pop、1 data word未读；PSRAM 空 | **新异常**；但 QUAD0 共享 cores0..3，可能 core2 TX 残留；需归属 |
| RNR1 stall 计数器 | stall1/2=0（p119/p137/p138 也 0） | 不能用于“load/IO stall”判别（可能未使能/不清零语义未知） |
| RNR1 DMA_ILLEGAL | GCTL bit1=0 | 尚无 DMA 非法访问标志；但发生在 E5C 前的普通请求丢失不会置该位 |

### 6.3 最可能停点（按优先级，明确标注推断）

- **P0-A（可解释 p138 DDR FIFO 未清空）**：0xE5C 的 D3 已发出（或尝试发出）一次读请求，请求在 QUAD0 **DDR hdr/data FIFO** 中未被处理完（3 hdr entries pop=0，1 data word 未读），因此没有 DMA RD 完成事件，t13 不能恢复到 E68。若 D3 读取 DHD/其他本地元数据需从 DDR 取指/取描述符，也可能走 DDR FIFO。
  - 反证/限制：p138 PSRAM FIFO 全 0 表示前两次“DMA RD”可能根本没有走 PSRAM 数据 FIFO，或 D3 不是 PSRAM 读；QUAD0 的 DDR pending 也可能来自 core2 TX。
- **P0-B（可解释 PSRAM 空且无 DMA 请求）**：第 3 次 D94 在到达 0xE5C 之前停在某个阻塞读/分支路径，例如 0xE2C/0xE38→0x1118 的错误/特殊分支，或 0xE54 `8294A020`（基址 R9=0x400）处等待本地/总线读；于是没有 DMA RD 事件。该情形下 QUAD0 PSRAM 应为空（实测符合），DDR FIFO 未清空只是并行事件/其它核活动。
- **P1**：t13 实际在 blockA（0x1078/0x1080 WAIT）或 blockB（0x10EC/0x10F4 WAIT）/主 WAIT（0x110C）等条件未满足；但 trace 没有出现以 0x1064/0x10D8 为恢复 PC 的 CS 事件，且第 3 次 D94 后又收到 FW 事件却无 CS，这更像“任务被硬件阻塞或不在可调度状态”而非停在普通 WAIT（WAIT 应被 FW 类调度事件恢复并产生 CS）。
- **P2**：PDFIFO/队列指针语义或 q268/q267 共享槽配置问题；但 stock 在相同 group8/2-slot 配置下能持续排空（p135stock），且 p138 两个 pending 槽数据真实；作为首卡可能性低。

## 7. 下一步：p138/p139 只读检查与最小 p139 实验

以下均为只读/已有参数，不写表、不写寄存器；**禁止** `misc mr/mw` 传物理地址（会直接解引用成 kernel VA 导致 external abort；22:25 事故已证）。

### 7.1 立刻可做的只读/对照（优先级高）

1. **stock 同流量/同阶段 QUAD0 对照**：现有 `p138-stock-quad.txt` 是 stock 空闲/旧流量状态（psram push/pop=9、ddr wr/rd=367，但全 empty）。建议在 stock 全栈 + 相同 tcam_trap/ARP burst 后，用只读 quadpeek 再采一次 0x600..0x63f；若 stock ARP 流量后 `ddr_hdr`/`ddr_data` 也出现非空，说明这是正常在途/或 core2，否则强化 P0-A。
2. **先让 core2(TX) 静止再采一次**：p138 TX_TEST=0 但 FPM/BBH 可能仍有背景 TX；读 RNR2 `driver rnr_regs get cfg_pc_sts RNR_2` / profiling_sts / general_config_profiling_config 等只读状态；若 RNR2 活跃，ddr_hdr pending 不能归因 t13。可在 shell 静默时重复 `echo 1 > p138_dump`（p138 已在 ko 实现，纯只读）或运行 stock quadpeek 对照；观察 `ddr_hdr push/pop` 是否随时间变化。
3. **检查 p138/p139 的 `p138_dump` sysfs 是否可重复触发判据**：p138 source `main.c:6242-6570` 已实现 `P138 dump`；`p138_dump` 写 1 只调用 `xrdp_m3_p138_dump("p138_dump")`，不写 RNR 表/FIFO（仅 ioremap PSRAM 读）。重复 `echo 1 > /sys/module/xrdp_m3_probe/parameters/p138_dump` 即可采样 `ddr_hdr push/pop` 是否停滞不变；若 push/pop 完全不增长且 `psram_data` 恒 0，支持“DMA 引擎未消费/未提交”而非持续在途。
4. **只读检查 SBPM/DQM/QM 状态**：p138 baseline 已有 SBPM +0x78/+0x7c/+0x98/+0x11c；继续读 SBPM GET_NEXT/REPLY 状态和 `driver qm get ... q268` 只读计数（`driver/qm get q_context 268`、`total_valid_cnt`/`dqm_valid_cnt`/`is_queue_full` 等）；目的：确认 QM/BBH 是否因 PDFIFO 满停止、而非另有 QM/DQM 阻塞。p138 已经显示 `ne=1 pr=1`。
5. **用现有 stock BDMF 只读命令查 RNR1 与 RNR2 的 PC/stall**：`driver rnr_regs get cfg_stall_cnt1 RNR_1` / `cfg_stall_cnt2` / `cfg_idle_cnt1` / `cfg_jmp_cnt`（枚举名需 RNR_1 而非数字 1，p135 已验证）；同时读 `RNR_2` 对照。注意 p119/ealier probe 侧 stall 恒 0，不能单靠它否定阻塞。
6. **复核 `p138_dump` 的 PSRAM 数据**：核对 bn0=0x14/0x15 数据完整（已做），并记录两个 PD 的 target_mem/iport/flq/slq 字段；若后续看到 q268 PDFIFO 槽被替换，可判断 t13 是否曾短暂取走又放回。

### 7.2 最小 p139 实验（不修改源码或仅一个诊断 patch，优先零改动 module params）

**E1（零代码，任务 trace 判读）**：`early_trace_mode=1 early_trace_task=13 early_trace_wakeup_log=1 early_trace_wrap=1` 已做 p137/p138。下步把 `early_trace_wakeup_log=0` 与 `=1` 各跑一次：
- 判据：若 wakeup_log=0 时 buffer 仍是 3 个 D94 + 2 个 E68，说明 CS 事件本身完整；若 5 个 FW 消失，确认 FW 是 scheduler 全局事件（包含 t14/QM wakeup），不是 t13 5 次被调度。

**E2（零代码，all-task 切出点）**：`early_trace_mode=0 early_trace_wrap=0 early_trace_wakeup_log=1`，少量 ARP/组播流量，dump 后看 ev=2（active->idle）事件。
- 判据：若 t13 在 D3 处阻塞，可能只有 ev=1 E68 恢复而无 ev=2；若在第 3 次 D94 后停在某条内存/WAIT，ev=2 记录可显示切出时间；128 槽可能被 t3 占满，需在 burst 刚开始 1-2ms 内 dump 或减少流量。

**E3（只读，确认 DDR FIFO 归属）**：在 probe 运行期 TX 完全空闲时（可不带 tx_test、无 host ping），重复 p138_dump + 读 RNR2 状态；同时让 pcie-radios 在 stock 相同流量后补采 quadpeek。
- 判据：若 probe 的 ddr_hdr used=3/ddr_data used=1 在静默时仍存在且 stock 同流量后为空 → 强烈指向 t13 D3 的 DDR 读未完成（P0-A）；若 stock 流量后也有 → 正常在途；若随 TX 活动出现 → core2。

**E4（最小 probe patch，仅诊断只读，不改数据面）**：在 `xrdp_m3_p138_dump` 里增加只读打印（不写任何寄存器）：
- RNR1 `GLOBAL_CTRL` 已有；补 `RNR_QUAD_0 DEBUG_*_FIFO_DATA1/2`（p138 已打印部分）；再读 `RNR2` 的 `pc_sts/profiling_sts/enable` 和 quad0 FIFO 在两次 dump（间隔 1s）的变化。
- 可选：给 probe 增加 `early_trace` 的 PSRAM/DMA FIFO 采样打印；不改流水线功能。
- 若需要 task13 真实 PC：只能在 post-enable 不可读 CNTXT 的限制下使用 trace；不要启 `bkpt`/停核写寄存器；可在 stock 上用 `driver rnr_regs get cfg_pc_sts RNR_1` 在活跃时读 PC（p135 已验证有非噪声值），但 probe t13 一旦停在 D3 则 PC_STS 可能不可靠。

**E5（不建议先做）**：继续写 credit 0x13f4/0x13f8、写 `CPU_WAKEUP`、清 VALID、停/启 RNR 核等；p133 和 p87 已证无效或有风险。

### 7.3 命令参考（stock BDMF shell，只读）

```
## 注意：参数枚举名用 RNR_1 / RNR_QUAD_0（数字 1 会失败）
/tmp/bdmfcli "driver rnr_regs get cfg_pc_sts RNR_1"
/tmp/bdmfcli "driver rnr_regs get cfg_profiling_cfg_0 RNR_1"
/tmp/bdmfcli "driver rnr_regs get rnr_enable RNR_1"
/tmp/bdmfcli "driver rnr_regs get cfg_stall_cnt1 RNR_1"
/tmp/bdmfcli "driver rnr_regs get cfg_stall_cnt2 RNR_1"
/tmp/bdmfcli "driver rnr_regs get cfg_idle_cnt1 RNR_1"
/tmp/bdmfcli "driver rnr_regs get cfg_jmp_cnt RNR_1"
/tmp/bdmfcli "driver rnr_regs grc RNR_1"
## QUAD FIFO/token（get；绝不要 set/test/wakeup）
/tmp/bdmfcli "driver rnr_regs rnr_quad get debug_psram_hdr_fifo_status RNR_QUAD_0"
/tmp/bdmfcli "driver rnr_regs rnr_quad get debug_psram_data_fifo_status RNR_QUAD_0"
/tmp/bdmfcli "driver rnr_regs rnr_quad get debug_ddr_hdr_fifo_status RNR_QUAD_0"
/tmp/bdmfcli "driver rnr_regs rnr_quad get debug_ddr_data_fifo_status RNR_QUAD_0"
/tmp/bdmfcli "driver rnr_regs rnr_quad get debug_ddr_data_fifo_status2 RNR_QUAD_0"
## probe 侧只读采样（p138 ko 已含）
echo 1 > /sys/module/xrdp_m3_probe/parameters/p138_dump
echo 1 > /sys/module/xrdp_m3_probe/parameters/rnr_trace_early_dump
```
（具体 selector 名以 `driver rnr_regs rnr_quad`/`driver rnr_regs` CLI help 为准；p138-summary §4 已确认 rnr_quad 的 `get` 方法与 raw register 对应。）

## 8. 事实 / 强推断 / 未决清单

### 8.1 事实（可直接引用）

- 0xE5C=`D3142107`；E68=`82852020`；0xE5C 后 E60/E64 两条 NOP；无分支/WAIT 以 E68 为目标。
- 0xD94..E5C 的 B0/B1 立即数装载及 R11/R14/R16/R1 基址表；0x82/0x8A 高半字节基址规律（t2/t11/t14 对照）。
- stock trace 每个正常周期 DMA RD→14 ticks→CS E68；probe p137/p138 只记录 2 个 DMA RD 与 3 个 D94；第 3 个 D94 后无 DMA RD/E68。
- p138 PDFIFO 2 pending serial37/plen78/bn0=0x15、serial36/plen60/bn0=0x14；PSRAM 数据分别为 IPv6/IPv4 组播包；q268 total=188/dqm=186，DQM pushed=193/popped=7/queued=186。
- p138 probe QUAD0: psram_hdr/data empty 且 push=pop=0；ddr_hdr push=3/pop=0/used=3 data1=08007274 data2=00018041；ddr_data wr=6/rd=5/read_addr=5/used_words=1；stock QUAD0 四 FIFO 全 empty，psram_data push/pop=9，ddr_data wr/rd=367；flowctrl_token[0..35] 与 stock 逐字一致。
- p138 `0x13f0/13f4/13f8/13fc`=0/20/4/0，`0x13d0=0`，`0x400` scratchpad 全 0，`0x1678`=001d3c04 00010000，`0x15f0`=001d3c04 f0000100 100000c4 00000080，`0x16c0` 全 0，`0x1540` 全 0。
- p138 `feed16` ridx=2/widx=1，base=0xbf40000，16383 occupied；host ring0 empty；SBPM +78/+7c/+98/+11c=0x80/0xef/0x16f/3；RNR1 GCTL=0x01ffe701（DMA_ILLEGAL=0）。

### 8.2 强推断（可作假设，未证实）

- D3（0xE5C）是阻塞式 DMA/内存读指令；E68 是其完成后的恢复 PC；第 3 轮无 DMA RD 意味着该读未完成或未发出。
- 0x82/0x8A 为表/内存读-写（或读-清）指令；byte1 高 4 位是基址寄存器；0x82 偏移字段仍未解。
- 5 条 FW 事件中可能包含 t14/QM group8 唤醒或 scheduler 全局事件，不应直接当作“t13 被调度 5 次”；仅 CS 反映 t13 实际切入。
- p138 DDR hdr/data 未清空可能与 t13 的第 3 次 D3 有关，但 QUAD0 共享 cores0..3，core2 TX 也可能贡献，需对照。

### 8.3 未决/不能下结论

- D3 指令的精确操作数/地址指向（是否 PSRAM、DDR、本地表、SBPM 命令）缺 ISA 文档。
- 第 3 次 D94 是否到达 0xE5C（P0-A vs P0-B），以及 0xE2C/0xE38→0x1118 分支是否被触发。
- DDR FIFO 3 hdr/1 data 的归属 core（t13 vs core2 TX）。
- 0x13f0 word0 与 TASK_IDX 的真实用途；0x13f4/0x13f8 的精确更新时序（dispatcher 硬件 vs RNR）。
- p135 “q268 DQM popped=5” 与 p138 “DQM popped=7（含 q256?）”、PDFIFO 2-slot 指针计数之间的精确换算；需要逐包/逐队列的 DQM 计数器解码。

## 9. 关键源码行号与引用

- `port/rdpa-core/rdd/rdd_init.c:569-580`：t13/t14 上下文；`:440-588` image_1_context_set；`:501-502` t1 R14；`:226-235` MREAD_BLK_32 预读。
- `port/rdpa-core/rdp_subsystem/data_path_init.c:1200-1224` RNR DMA cfg（DDR base 0x380/buf2048B，PSRAM base 0x826/buf128B）；`:1287-1292` quad dma_arb/token 配置；`:1978-1979/2085-2096` copy decision profile/q268/q267；`:2240-2264` QM group8；`:2253-2262` pd/upd base、size、task=14。
- `port/rdpa-core/rdp_subsystem/XRDP_QM_AG.c:3284/3303` target_mem=1 PSRAM / 0 DDR；`:4613-4671` copy decision profile/PSRAM_THR；`:2740` group8 rnr_task 唤醒语义。
- `port/rdpa-core/rdp_subsystem/XRDP_AG.h:5204-5396` QUAD debug FIFO 字段掩码；`:3374-3386`（XRDP_RNR_QUAD_AG.c）DMA_ARB_CFG 字段说明。
- `port/rdpa-core/rdp_subsystem/rdp_drv_shell.c:114-153` scheduler/CS 事件解码；`port/xrdp/xrdp_m3_probe_main.c:6242-6570` P138 dump；`:7651` diag hook；`:7670-7705` p138_dump sysfs。
- PD 位域：`port/rdpa-core/rdd/rdd_data_structures_auto.h:278-386`（RDD_PROCESSING_TX_DESCRIPTOR_DTS）；`:438` serial_num、`:446` bn_num、`:458` target_mem_1、`:522` target_mem_0。
- 0x13f0/PD/update/scratch 定义：`port/rdpa-core/rdd/rdd_data_structures_auto.h:2501-2514` CPU_RX_SCRATCHPAD；`:3216-3243` 0x13c8/0x13d0；`:3276-3289` credit；`:3483-3496` PD FIFO；`:3707-3718` 0x1678；`:3765-3777` update FIFO。
- fw label：`port/xrdp/gen-src/rdd/rdd_runner_1_labels.h:30-35`；主轴指令行号见 §2.2（`runner_fw_1.c` 0xD94 起 line 904，0xE5C line 954，0xE68 line 957）。

## 10. 追加：p139 静默期两次只读重采（E3，2026-12-26 13:46）

来源：pcie-radios 提供的 `port/owrt-test/logs/p138-idle-redump.txt`（24573B，sha256 `5c79c878e35a62b2639ee44e60984593bb68ce700c21ef8981721015b38e7c`；板端原始 `/tmp/p139idleA.raw` 23870B、`/tmp/p139idleB.raw` 86240B，未重启/未改状态，p138 板 online quiet，host capture 结束约 10min 后）。

### 10.1 观测（事实）

- 两次只读 `p138_dump` 间隔 9.55s（t=1188.546s 与 t=1198.099s），与 p138 原 t≈169s dump 完全一致：
  - `QUAD0+600`: 00000000 00000002 00000002 00300030 00050060 00000105；`+620`: 00000000 00000000 00000000 00000000 08007274 00018041。
  - AG 解码：psram_hdr empty=1 push=0 pop=0 used=0；psram_data empty=1 push=0 pop=0 used=0；ddr_hdr full=0/empty=0 push=3/pop=0/used=3 data1=08007274 data2=00018041；ddr_data full=0/empty=0 wr_cntr=6 rd_cntr=5 read_addr=5 used_words=1。
  - `q268_pdfifo=0x901` wr=1 rd=9 delta_words=8；`q256=0x808`；`upd8=0xa05` wr=5 rd=5；两次均不变。
  - `copy_pd[0]/[1]` 全 0；`copy_pd[2]` raw 00861085 4e404009 15000844 15004840；`copy_pd[3]` raw 00861085 3c400009 14000844 14004840（与 p138 相同，仍 VALID=1）。
  - feed16 `0x15e0` raw 10000041 01000000 0000f40b 00000200（widx=1 ridx=2），ring0 empty。
- RNR 实时只读状态：`rnr[0..4]` gctl=0x01ffe701；wake：rnr0=0x0、rnr1=0x3、rnr2=0x6、rnr3=0x4、rnr4=0x0；int_ctrl/int_mask/gen_cfg=0；idle：rnr0..3=16777215(=0xffffff)，rnr4=0；所有核 `pc` low13 显示 chg=1（idle 噪声）。
- QUAD0 其他配置未变：psram_base=00826000/00827000/00828000/00829000 mask=fffff000×4；ddr_base=00000000/01000000 mask=ff800000×2；DMA_ARB_CFG use_fifo_for_ddr_only=0 token_arbiter_is_rr=0 chicken_no_flowctrl=0 congest_threshold=2；flowctrl_token[0..35] 与 stock 一致。
- `QUAD0 AG profiling_config enable_trace_core=0/0/0/0`（p138 的 t=169 dump 时为 1/1/1/1，early trace 结束后关闭，符合预期）；powersave enable_core=0/0/0/0；exception_en=0x3c8f。

### 10.2 判读（更新 §5/§6）

1. **DDR FIFO 的 3 hdr/1 data 是静止残留**：跨越 ~10min 与两次重采计数不变，说明它们不是持续吞吐，也不像“正在进行的请求被长期挂起并不断有后续进入”；更像引擎/消费者没有 pop 这些残留条目，或来自某个已停止/空闲核的旧条目一直留在 FIFO。
2. **core2 归属仍未定论**：RNR2 的 `wake=0x6`（bit1+bit2，image2 对应 CPU_TX 相关线程）非零，但 idle=0xffffff、profiling off、无独立 wake/profiling 证据；仅凭 `chg=1` 不能证明 RNR2 活跃（PC_STS low13 在 idle=1 时为自由计数/噪声，见 task-94/stock pcsample）。
3. **对 P0-A/P0-B 的影响**：静止残留支持“DMA 引擎没有消费这些 DDR FIFO 条目”这一异常状态，但既可能是 t13 的第 3 次 D3 请求未被处理，也可能是更早的 core2/TX 残留或硬件未清（stock 同流量后是否会出现同类条目是决定判据）。PSRAM FIFO push=0 依然洗清“PSRAM 数据 FIFO 有在途请求”的假说。
4. **下一步判据**：优先做 (a) stock 全栈同流量（tcam_trap + 组播 + ARP）后只读 QUAD0 dump；若 stock 流量后四个 FIFO 仍全空且 ddr push/pop 相等，则 probe 的 3/1 静止残留高度指向 t13/前序 D3 的 DDR 请求未决或 DMA_ILLEGAL 未置位的静默异常；(b) 只读 RNR2 `driver rnr_regs get cfg_pc_sts RNR_2` + `general_config_profiling_config` 在 TX 完全静息时连续多次读取，确认其是否真正 idle（wake=0x6 是否 pending）；(c) 在 probe 加只读 `debug_fifo_config`/`DDR_HDR_DATA` 解码打印无法区分来源，若要归属需 core2 trace（stock 侧 `driver rnr_regs ct RNR_2 ...` 或 probe early_trace on task2 image2 由后续任务评估）。
5. 仍不建议写/清/复位 QUAD FIFO 或 credit（只读证据不足且可能破坏 core2 TX 状态）。


## 11. 追加：p140 闭环验证（task-115，2026-12-26 15:48）

### 11.1 实测（事实）

- 产物与证据：`port/owrt-test/k618p140.elf` sha256 `e7ff4c9101fbfb59fd3f7bf6bdac484f9e69b9b3f8fef0ceb15eb2ca98be16d2`（43425800B）；`port/xrdp/xrdp_m3_probe.ko` sha256 `6043cb92a2bbbab20e9051be8dfa23c9afb09427472f02154f884fd788688395`（6422800B）；`port/owrt-test/logs/p140-dmesg.txt` sha256 `5f2e03368eb6c2c8d70c64b5858de41abdddb2c9a9eeb1bc3f912b7410b83240`；`p140-summary.txt` sha256 `a5de4a283b2af08a408dc5a790d3b36eb1ac713dc8d305c695468d9959bbf3a5`；`p140-insmod-console.txt` sha256 `3daf808afaa4bb3a5f54cf4facec7fe5823f6b1e39f20758da3decedbbc5f634`；`p140-pre-quad.txt` sha256 `84b2fb6c4d2fa4e1db13bed1515afff17b4a78ec94d95e1ecb41805c124d9e49`。
- 修复点（p140）：stage3 在 `xrdp_power_reset()` 之后、`remap_ru_blocks_m2()`/`data_path_init()` 之前调用 `bcm_ubus_config()`（`port/xrdp/xrdp_m3_probe_main.c:8414-8456`，`skip_ubus_reconfig` 默认 0，参数定义 `:248-250`）。
- 复位前后证据（`p140-dmesg.txt:80,109-119,149,223,265`；`p140-insmod-console.txt:80-119`）：stage3-entry 时 RQ0..3 的 windows 仍为 stock 值（`stock_match=1`）；post-power-reset 与 pre-ubus-reconfig（t=418.209..418.269s）四 RQ 的 `0x610..0x627` 全 0（`win0=0/0/0`、`win1=0/0/0`，`stock_match=0`），`0x600` 段仍为 `ctrl=4/cache=0/deafdeaf`；post-ubus-reconfig（t=418.299..418.359s）四 RQ 恢复 `win0=00000000/00000000/000a1e02`、`win1=00380000/00380000/00021b02`、`stock_match=1`；post-remap、post-data_path_init、post-clock-gates、stage3-complete 均保持 `stock_match=1`。
- early trace（`p140-dmesg.txt:265-394`）：128 槽全部写满并回绕（`examined=128 printed=128 ff=0 zero=0 sentinel=0`，`wrap=1`），回绕对齐后是 32 个完整周期，每周期严格为 `FW ev3 pc=0x8 acc=0x2` → `t13 ev1 pc=0xd94 acc=0x365` → `ev3 pc=0x1000 acc=0x400`（DMA RD）→ `t13 ev1 pc=0xe68 acc=0x39a`；四类事件各 32 条（D94 ×32、E68 ×32、DMA RD acc=0x400 ×32、FW acc=0x2 ×32）。与 stock oracle（p135stock 8 周期/32 周期 trace）同构，彻底取代 p134/p136/p137/p138 的“5 次 D94 + 2 次 DMA RD 后停摆”。
- 队列与业务面（p140）：post-lport q268 `pdfifo=0x00000909`（wr=rd=9，delta=0）、q256 `0x808`、upd8 `0x603`（3/3）、DQM `pushed=21 popped=21 queued=0`（`p140-dmesg.txt:482-483`）；p139_dump t=447.594s q268=`0x101` pend=0、四只 EC FIFO 全空（`p140-dmesg.txt:4,40-41`）；live timer dqm `pushed=443 popped=443 queued=0`、q268 head/tail=-8/-8（`:95`）；RX#32/64、ring3 trap、ARP/ICMP auto-reply、tx 12/12（`p140-cap-report.txt` sha256 `de570a7ebd836a15f16954dd2af0779a2cd114bccb99bcdcdc2f67e1f412f076`）。

### 11.2 判读（闭合 §4/§6）

1. **根因（因果闭环）**：`xrdp_power_reset()` 对 RC_QUAD0..3（PMB 0x10e..0x111）的 SR 软复位清除了 RQ0..3 UBUS master decode windows（`0x610..0x627`，同时 RQ0 token1 8→4）；t13 的 3 条 D3 DMA RD 在 UBUS 上无译码/无法完成，t13 停在 D94→E5C 之后，q268 只消费前面已完成的 2 笔后停摆。修复后在 reset 后重跑 `bcm_ubus_config()`，四 RQ 恢复 stock 窗口，D3 DMA RD 恢复，trace 连续、q268 排空。
2. **原 D3/E68 语义保持不变**：§4 的 `0xE5C D3142107`=阻塞式 DMA/内存读、`0xE68=82852020`=DMA 完成后恢复 PC 被 32 个连续周期直接证实；D3 后 ev3 `pc=0x1000 acc=0x400`（DMA RD）与 E68 严格交替出现，D3 读对象仍由本地表/scratch 内容决定（本轮未改此判读）。
3. **边界**：p138 为何曾出现“前 2 次 DMA RD 成功、第 3 次卡住”的精确时序未被 p140 单独拆解（可能与前两笔在 reset 时序/不同路径上已取到译码有关）；但 pre/post `stock_match`、恢复后 32 连续周期 trace、q268 排空及业务出线已构成完整因果闭环，不影响本报告 §2/§4 的指令语义结论。


### 11.3 追加：p141 A/B 对照（skip_ubus_reconfig=1，2026-12-26 16:10）

- 证据：同 p140 镜像/模块（`k618p140.elf` sha `e7ff4c91…`、`xrdp_m3_probe.ko` sha `6043cb92…`）；p141 仅设 `skip_ubus_reconfig=1`（其余参数见 `p141-summary.txt`，sha `e9c130504c6bdc97e0fea7dc5f794cefff87b074ea18087e3cff0a8e7df1cd0b`）；`p141-insmod-console.txt` sha `a242c4c46b08b82fe9eab8c766cbd8b57f9cef5eef61a0e4790dc935c46ac320`；`p141-dmesg.txt` sha `c83fbb8f41b545fe552f7acdf472977304b6aa51855ec5e70011acd3c5851486`；`p141-cap-report.txt` sha `63431ad05683269ee8d4cedc48cbea358ae0959146c9089b0359b5e6401c2f8a`。
- 硬件状态：stage3-entry 时 RQ0..3 windows 仍为 stock 值（`stock_match=1`）；`xrdp_power_reset()` 后清零（`stock_match=0`）；因 `skip_ubus_reconfig=1`，从 pre-ubus-reconfig 到 post-remap/post-data_path_init/post-clock-gates/stage3-complete 四 RQ `0x610..0x62f` 始终保持全 0（RQ0 raw `0x600..0x60f=00000004 00000000 deafdeaf deafdeaf`，data_path_init rc=0、LPORT rc=0）。
- 行为复现旧卡死：q268 `pdfifo=0x00000008`（wr=8/rd=0，delta_words=8，pd_slots_hint=2）、q256 `0x808`、upd8 `0x0c06`（6/6）；DQM global `pushed=205 popped=8 queued=197 tokens=0x123`（popped 自 8 冻结）；copy_pd[2]/[3] valid=1（serial 37/38，plen=60，bn0=0x16/0x17）；qm valid q268 total=199、dqm_valid=197，q267=0；host pktmon `board_reply_to_host=0 board_icmp_reply=0 board_req_any=0`（本 run `tx_auto_reply=0`、`tx_test=0`）。
- early trace（t=238.496..238.500）：128 槽 `examined=128 printed=6 ff=122`，6 条非 0xFF 全为 task13 ev=1：**4×D94（pc=0xd94 acc=0x365）+ 2×E68（pc=0xe68 acc=0x39a）**（修正 p141-summary 中“3 each”的口径）。本 run `wakeup_log=0`（early trace 默认），scheduler ev3（含 DMA RD acc=0x400）被抑制，因此 p141 trace 中缺少 ev3 **不能单独**作为“DMA RD 事件从未发生”的证据；主证为 q268 `0x8`/`DQM 205/8`/`copy_pd valid=1` 冻结，以及 host 0 回复。
- 结论：p141 与 p140 构成必要/充分 A/B——仅跳过 reset 后的 `bcm_ubus_config()` 就精确复现 t13 停摆（RQ0..3 windows 保持 0），恢复窗口则 32 周期 `D94→DMA RD→E68` 连续循环并排空 q268；强化 §11.1/§11.2 根因，D3=阻塞 DMA RD、E68=完成恢复点的语义不变。p138 “前 2 次 DMA RD 成功”的时序细节仍属未解边界，但没有影响上述 A/B 与修复结论。
