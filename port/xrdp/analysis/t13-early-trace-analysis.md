# t13 早期 trace 与控制流深解（CPU_RX_COPY，0xD94..0x1138）

范围：BGW320 / BCM6858，M3 stage3 XRDP 数据面；只读源码/固件字节码/板端日志。本文件只回答 t13 控制流与等待条件、四张表语义、early trace/PC 证据、最小验证与探针 patch；不重复 `rnr-fw-copy.md`、`t13-wait-decode.md`、`t13-wait-host-side.md`、`credit-path.md` 的完整背景。

> **标记约定**：`[事实]` 有源码/日志/字节码直接证据；`[强推断]` 由多处模式/寄存器值一致推定；`[猜测]` 未证。

## 0. TL;DR（先看这五条）

1. **p133 的负结果把范围大幅收窄**：trace task13 在 `profiling_on=1`、1000ms 窗口内 `total_cnt=0`、buffer 全 `0xFF`；1ms sampler 500 行全为 `t13pc=t14pc=ffffffff n0`；显式写 `CPU_WAKEUP=13/14`（exp1）、把 `0x13f4/0x13f8` 持续改成 256/240（exp2）、清 0+wake（exp3）均不消费。`[事实]` 见 §4。
2. **t13 不是“在 0xD94..0x1138 内忙等”**：如果它在 blockA/B 内反复轮询，trace 应有大量样本。`total_cnt=0` 意味着它**根本没被调度执行**（停在 WAIT 且 wake 未生效/被覆盖），或者 trace/core1 采集本身有问题（task3 的统计在 stock 正常）。`[强推断]` 详见 §4.3。
3. **PC_STS 低 13 位在 idle 时是噪声，不能定位 t13**：stock pcsample 99536 样本、idle=99.99% 时 top PC 近均匀分布 0..0x1fff；p100pre 512 个 bin 全非零。probe 打印的 `pc=(pcs&0x1fff)<<2`（p133 `0x41e0` 等）不是可信任务 PC；此前“t13 pc window 有样本”的结论要作废。`[事实]` 详见 §4.1。
4. **early trace 代码已写进 probe，但 hook 没接上**：`xrdp_m3_post_enable_hook()` 定义在 `port/xrdp/xrdp_m3_probe_main.c:6743-6756`，但全树没有任何调用者；stage3 在 `main.c:7478-7479` 调完 `data_path_init()` 后直接返回，`port/xrdp/gen-src/rdp_subsystem/data_path_init.c:2533-2535` 只调 `xrdp_m3_pre_enable_hook()`。因此 p134 传 `early_trace=1` 也**不会 arm**，除非加一行调用（§5.2 给出具体 patch）。`[事实]` 详见 §4.4。
5. **t13 唯一可用的资源仍是 4 张表**：`R11=0x13f0_1480`（credit 表高半/PD FIFO 低半）、`R14=0x13d0_0400`（PSRAM_GET_NEXT 高半/scratchpad 低半）、`R12=0`、`R16=0x0D94_0000`；另外 t13 在 `0xE3C` 用 `B1116784` 把 `R1=0x1678`（CPU_RX_COPY_LOCAL_SCRATCH）装进寄存器。`[事实+强推断]` 详见 §2/§3。

## 1. 证据与哈希

| 证据 | 路径 | sha256 |
|---|---|---|
| image1 固件数组（8192 words） | `port/xrdp/gen-src/rdp_subsystem/runner_fw_1.c` | `222720bc494c8ea2d049a22dc2491cd10c770762377f80ebb1bf54683dc686d4` |
| image1 task 入口标签 | `port/xrdp/gen-src/rdd/rdd_runner_1_labels.h` | `2cad491e717521ccb05a2a71c382db8d00ea351653acff653e68a2ed2187406d` |
| probe 主源码（含 early_trace） | `port/xrdp/xrdp_m3_probe_main.c` | `9d921b4ac6c75e74134dfe090fa9c82a729aff8cba33030372adc0ce36623f29` |
| 板上 probe ko（p131） | `port/xrdp/xrdp_m3_probe.ko` | `7809c988b2954591e74cdd49ad3f6927d4a2a4983a051c23a329af9f20e7f19d` |
| gen-src data_path_init（含 hook 点） | `port/xrdp/gen-src/rdp_subsystem/data_path_init.c` | `46cfb073284c105a703561ca30d957424b04a638683af089e20040bcc6c563` |
| rdd_init（t1/t13/t14 context） | `port/xrdp/gen-src/rdd/rdd_init.c` | `9ec483f4e45230be4f0a3c8867c43b428d3fbc354583b04a37b430a907effa08` |
| RNR 寄存器文档 | `port/rdpa-core/rdp_subsystem/XRDP_RNR_REGS_AG.c` | `fe4d1e5c165984154af55c45473674671651f0f1dd1baab4c819d0e8341a6c6d` |
| RDD 自动数据结构 | `port/xrdp/gen-src/rdd/rdd_data_structures_auto.h` | `330bf6c16757b4dd7acbbca2bf877cdeefa2d37122c20f97a986d16f50c213ba` |
| pcsample 工具 | `port/xrdp/pcsample/pcsample.c` | `619c9f28af6d7bc977226c2bb311711e3629cc5439bc76b5ff9c9a82b31f3943` |
| p133 汇总 | `port/owrt-test/logs/p133-summary.txt` | `73f8f304836fbab56f112a730136fef6757d90b9d3e3e4c56c5fb0ce9b019c0f` |
| p133 exp1 | `port/owrt-test/logs/p133-exp1.txt` | `65d02cf36efbaf40b8f6d36e7023fb656ee7f2b933ccde47e799fc3db57b95d6` |
| p133 exp2 | `port/owrt-test/logs/p133-exp2.txt` | 见同目录文件（本次未另算，正文引用行号） |
| p133 exp3 | `port/owrt-test/logs/p133-exp3.txt` | 见同目录文件 |
| p134 状态 | `port/owrt-test/logs/p134-precheck-state.txt` | `a992e1198a031e0dd62b710673c37e3e258c6430f7b16efee58631e58ea00200` |
| stock pcsample r1 | `port/owrt-test/logs/p112-stock-pcsample-r1.txt` | `1ea4188a7a5ad94f79d19729990de3508a44c26bd343caecd6c1324f943a7478` |
| stock 动态 credit/流量 | `port/owrt-test/logs/stock-copycredit-traffic.txt` | `daca5f4b5b38a46098ebb86880ae97876ba6f6df5ce6909c48c9980762e9d9c0` |
| p100pre pcsample | `port/owrt-test/logs/p100pre-pcsample-v2-1.txt` | `fe122a21466f140d18ae55f90903fc7b6a8b6661abe41d1db27eede6be1fa662` |
| 既有 wait 解码 | `port/xrdp/analysis/t13-wait-decode.md` | `deb54a6e85adb70cfef57f4c60e5c022cec3f7e78c2693d7b50facfa2ea0249a` |
| 另一 agent 资源深挖 | `port/xrdp/analysis/t13-resource-deep.md` | `7ae2e32608c2368a799d680c5282424feb0dac718f9787a278e4652979a8ba10` |

板端状态：p133 使用 image `k618p131.elf`（sha256 `369a9e73bfa323d9bed30ee443c3836a77fd74668ddbce02ab60b2d41db5c550`）与 p131 probe ko（`7809c988...`）；p134 未执行，只留草稿。

## 2. 问题 1：t13 0xD94..0x1138 的控制流与编码

### 2.1 指令编码（仓内无 RNR ISA/反汇编器，以下为逐字节码归纳）

`[事实]` 32 位固定长度、大端。image1 共 8192 words，非 NOP 1401 条。已稳定识别的模式：

- `0xFC000000`：NOP（占 83%）。
- `0x24xxxxxx`：WAIT。bits19..4 = 目标**字节地址**（如 `0x2400D5C7`→`0xD5C`，`0x24010647`→`0x1064`，`0x24010D87`→`0x10D8`）；低 nibble 多为 7、少数 6、init 为 0。低 nibble 语义未证。`[事实]`
- `0x06/0x07`：分支类。目标 = 低 12 位 × 4（字节地址）。`0x06` 是条件分支；`0x07` 只出现在指向 `0xD1C` 的调用点（`0xD0C`/`0x10B0`/`0x1120`/`0x1454`/`0x15BC`/`0x160C`），而 `0xD1C..0xD58` 末尾是 `0x20000000`（RET），因此 `0x07` 为 CALL 的 `[强推断]`。
- `0xB0/B1`：立即数装载。`bits23..20`=目标 R0..R15，`bits19..4`=16-bit 立即数，低 nibble=4（个别 8）。例：`B1116784`→`R1=0x1678`；`B0F07124`→`R15=0x712`；`B0F002E4`→`R15=0x2E`；`B08001B4`→`R8=0x1B`；`B143FFF4`→`R4=0x3FFF`。`[事实+强推断]`
- `0xC2xxxxxx`：任务唤醒/事件消息。`C2062E02` 只出现在 t2/t11/t14 尾部，三者唯一共同点是 `R12=((consumer<<4)+9)`；t1 用 `C2042E02`/`C2052E02`，t8 用 `C204AE02`。`[强推断]` 固定用 R12 作唤醒请求值。
- `0x82/0x8A`：成对出现（如 update 循环 `82B5A080`/`8AB5A408`，t13 `82A6A020`/`8AA53E09`），像 load/store 或 CSR 读-改。`[猜测]`
- `0x32/0x33/0x34/0x36/0x37`：ALU/比较/位测试族；`0x30/0x31` 同族。`[猜测]`

### 2.2 t13 上下文（p116/p126/p127 实测，pre-enable）

`[事实]` `port/xrdp/gen-src/rdd/rdd_init.c:569-579` 与 p116 `board-p116-load.txt:131-142` 一致：

```
t13 context 逻辑值：R11=0x13F01480  R12=0x00000000  R14=0x13D00400  R16=0x0D940000
                其余 R15/R17..R31=0（R8..R10 由代码内 B0 立即数覆盖：0xD9C R8=0x1B…）
t14 context 逻辑值：R11=0x000016C0  R12=0x000000D9  R16=0x0D5C0000
```

`[事实]` p116 raw 读：t13 `w4=8014f013→0x13f01480`、`w8=0004d013→0x13d00400`、`w10=0000940d→0x0d940000`；t14 `w4=c0160000→0x16c0`、`w5=d9000000→0xd9`、`w10=00005c0d→0x0d5c0000`；CPU readl 与逻辑值相差 `bswap32`，因 `rdp_rnr_write_context` 写入前 `swap4bytes`（`port/rdpa-core/rdp_subsystem/rdp_drv_rnr.c:238-253`）。

`[事实]` context word 映射（`port/rdpa-core/rdp_subsystem/rdp_platform.c:106` reg_id[32]）：w0=R8,w1=R9,w2=R10,**w4=R11,w5=R12,w6=R13,w8=R14,w9=R15,w10=R16**；w3/w7/w11/... 为空洞（写 context 时跳过），R0..R7 不保存。p116 raw 看到 w7=w4、w11=w8 的重复是空洞读回，不是寄存器。

`[事实]` `R16` 高 16 位是入口标签 `ADDRESS_OF(image_1, *_wakeup_request)`（`rdd_runner_1_labels.h`: t13=0xD94，t14=0xD5C），**不是 MMIO 事件寄存器，也不是 RAM 变量**。probe 诊断打印的 `wake_req[0xD94/0xD5C]=ffffffff` 是读了 RNR_MEM 数据区偏移 0xD94/0xD5C，与入口无关（`xrdp_m3_probe_main.c` 的 diag rnr1 代码按 RNR_MEM 读）。

### 2.3 主流程结构

入口 `0xD94`（`80D5A000 A8D60404 B08001B4 ...`）先做初始化/校验，经 `0xDBC 06400377→0xDDC` 条件跳过 else 块；`0xDDC..0xDEC` 与 t1 `0x11A0..0x11B0` 同构（解析 PD FIFO 描述符）；随后 `0xDF4..0x105C` 是长 body，含多组条件分支与至少 4 组 `0xE2C/0xE38→0x1118` 异常/清理出口。关键节点：

- `0xE2C/0xE38 06010446→0x1118`：错误/回退路径；`0x1118` 先 `B0800064`（R8=6），`50140409`，`0x1120 07800347` CALL `0xD1C`，`0x1124 B0F002E4`（R15=0x2E），`0x112C 06800365→0xD94` 回到主循环。
- `0xE24 B0910004`（R9=0x1000）、`0xE30 B0904004`（R9=0x400）、`0xE3C B1116784`（**R1=0x1678**，CPU_RX_COPY_LOCAL_SCRATCH）、`0xE40 9C852100`、`0xE48 32915EF0` 等：`[强推断]` 为 descriptor/scratch 构造段。
- `0x105C 0600042C→0x10B0`：条件进入 blockA 或异常清理。

**blockA（第一个资源闸门，0x1060..0x1088）**：

```
0x1060 B1100004        R1=0
0x1064 32A5C026        <- 轮询起点 / WAIT 目标
0x1068 32D5C045
0x106C B0F07124        R15=0x712 (1810)
0x1070 12053404
0x1074 06800423 -> 0x108C   ; 条件满足：去 blockA success
0x1078 82A6A020        ; 失败路径：加载/更新
0x107C 8AA53E09
0x1080 24010647 WAIT -> 0x1064
0x1084 CC07800D
0x1088 FC000000 NOP
```

**blockA success（0x108C..0x10B4）**：

```
0x108C 8F4C2143  81502320  A9540BD6 A954A018  AD647800 8F79A403
0x10A4 0680042F -> 0x10BC    ; 条件满足：去 blockB
0x10A8 36A5C045  CD67C28A
0x10B0 07800347  CALL 0xD1C
0x10B4 B0F002E4  R15=0x2E
```

**blockB（第二个资源闸门，0x10BC..0x10F8）**：

```
0x10BC A9240FA0 A924A003 A9347400 A9389800 B0801004 A930841D A9842407
0x10D8 3285C026        <- 轮询起点 / WAIT 目标
0x10DC 32A5C045
0x10E0 B0907124        R9=0x712 (1810)
0x10E4 12042804
0x10E8 06800440 -> 0x1100   ; 条件满足：回主入口
0x10EC 82852020
0x10F0 8A843E09
0x10F4 24010D87 WAIT -> 0x10D8
0x10F8 CC04800D
0x10FC FC000000 NOP
```

**blockB success（0x1100..0x110C）**：

```
0x1100 06800365 -> 0xD94    ; 条件满足：回主入口
0x1104 3685C045
0x1108 CD24C30A
0x110C 2400D947 WAIT -> 0xD94 ; 不满足：主入口等待
```

**冷尾 0x1138/0x113C**：`0x1138 0640039D→0xE74`；`0x113C 36015EC1` 后直接落到 `0x1140`（t2 入口）。全文件没有指向 0x1138/0x113C 的分支；`[猜测]` 0x1138 的条件不会失败，或 0x113C 是不可达填充；**t13 实际工作在 0xD94..0x112C 闭环**。

`[事实]` blockA/B 完全平行：都是 `32 x5 C0 26` / `32 y5 C0 45` 两组测试 → `B0/1` 装 0x712（1810 次上限，像超时/spin 计数）→ `12 xx xx 04` → 条件分支；失败路径都是 `82..2020` + `8A..3E09` + WAIT 回轮询点。image2 `CPU_TX_EGRESS`（入口 0xA24，带 credit 表 R10=thread|0x21F0<<16）在 0xE3C..0xEF4 有一模一样的结构（`33254026/33654045/96B48201/12095828/34040002/AD34A400 ... 82CB2020/8B663E09 ... 37654045 2400E3C7 WAIT→0xE3C`）。`[强推断]` **blockA/B 是“带 dispatcher credit 表的 consumer 任务通用资源闸门”，第一段查一种资源，第二段查另一种/下一描述符**。

`[强推断]` 0xD1C 不是 credit 归还专用：t1/t10 也 CALL 0xD1C，但 t1/t10 上下文没有 0x13f0 指针（t1 R11=0x0E001740，t10 R11=0x17C0）；0xD1C 内唯一特殊常量是 `B143FFF4`（R4=0x3FFF，12-bit 可掩码是 0xFFF）和末尾 RET，较像通用 PD/ring 清理或计数回绕例程。`[事实]` 0xD1C 内不含 R11/R14 以外的地址常量。

## 3. 问题 2：四张表/资源语义与“消费 5/6 个后卡住”的条件

### 3.1 四表打包与字段

| 寄存器高/低半 | image1 地址 | 结构 | 大小/项 | 字段 |
|---|---|---|---|---|
| R11 低半 | `0x1480` CPU_RX_COPY_PD_FIFO_TABLE | `RDD_PROCESSING_TX_DESCRIPTOR_DTS` 16B 大端 | 4 项（q267 占 0x1480/0x1490，q268 占 0x14a0/0x14b0） | word0: valid=bit31(raw byte0 bit7)、headroom30、dont_agg29、mc_copy28、reprocess27、color26、force_copy25、second_level_q[24:16]、first_level_q[15:7]、flag_1588 6、coherent5、hn[4:0]；word1: serial_num[30:21]、priority20、packet_length[19:6]、drop5、target_mem_1 4、…；word2/3: target_mem_0/abs/union3/buffer_number 等 |
| R11 高半 | `0x13F0` CPU_RX_COPY_DISPATCHER_CREDIT_TABLE | 3×4B | `0x13f0/4/8` | stock 实测 `0x13f4=bswap(raw)==VIQ28 CREDIT_CNT`；`0x13f8 low16 swab16 == (credit-16) & 0xfff`；`0x13f0` 恒 0（`[猜测]` 可能 coherency/保留）；`0x13fc` 是另一个表 `CPU_RX_COPY_TASK_IDX`（恒 0），不在 R11 指向的 3 words |
| R14 低半 | `0x400` CPU_RX_SCRATCHPAD | 64×8B | 0x200 | t13 的通用暂存；p116/p133 全 0 |
| R14 高半 | `0x13D0` CPU_RX_PSRAM_GET_NEXT_SCRATCHPAD | 4×4B | 0x10 | PSRAM 拷贝链的“下一个描述符”指针/索引；stock/probe 空闲全 0 |
| （代码内 R1） | `0x1678` CPU_RX_COPY_LOCAL_SCRATCH | 2×4B | 8B | t13 `0xE3C` 显式装 R1=0x1678；probe/stock 均 `word1=0x00010000`，word0 动态；exp3 时 word0=`0x001ded06` 与 feed ring[0] 的 `w0` 相同 → `[强推断]` 是复制本地描述符/当前 feed 描述符影子 |

`[事实]` `port/xrdp/gen-src/rdd/rdd_data_structures_auto.h`: PD FIFO `:3483-3496`，credit 表 `:3276-3289`，scratchpad `:2501-2514`，PSRAM_GET_NEXT `:3230-3243`，COPY_LOCAL_SCRATCH `:3707-3718`，UPDATE_FIFO `:3765-3778`，TASK_IDX `:3216-3227`（另一表）。

`[事实]` RDD_PROCESSING_TX_DESCRIPTOR_DTS（`:278-386`）word0..3 共 16B，**没有 12-bit 字段**；因此 `0x13f4` 12-bit credit 与 helper 的 0x3FFF 掩码不是同一个 PD 字段。

`[事实]` host 侧访问：全 port 无代码直接读写 `0x400/0x13d0/0x13f0/0x1480/0x14a0/0x1678/0x16c0`（除 rdd_init 把地址装进 t13/t14 上下文）；`rdd_cpu_rx.c:53-67` 只写 `0x13c8`（UBUS ITR 地址 `0x82d2a08c`）和 recycle 表；`0x13c8` 不在 t13 上下文。`[事实]`

### 3.2 谁写、谁读

- `0x1480` PD FIFO：**QM 写**（当 QM copy machine 把 PD 放入 2 槽环，写 VALID 并推进 `QM_PDFIFO_PTR`），**t13 读/清 VALID**（消费 PD）。`[事实]` QM_PDFIFO_PTR 是 4-bit word 指针+wrap：`q268=0x901`（WR1/RD9，差 8 words=2×16B 满）或 `0x109`（WR9/RD1，差 8 满），`q256=0x808` 空；`[强推断]` 解释来自 4B word 指针。
- `0x13f0` credit 表：**dispatcher/BBH 硬件写**（VIQ28 `QUEUE_MAPPING_CRDT_CFG_TRGT_ADD=0xd27e`=(0x13f0>>3)|(13<<12)，即写 RNR SRAM 0x13f0 并唤醒 task13；`XRDP_DSPTCHR_AG.c:1021-1025/1133-1147`），`[事实]` stock 下 `0x13f4` 随 VIQ28 CREDIT_CNT 动态（6/138/496/598/650），`0x13f8=(credit-16)&0xfff`；probe 恒 20/4。t13 上下文把 0x13f0 放 R11 高半，说明 **t13 会读 credit 表**；firmware 的具体读指令在 blockA/B 内，无法从无 ISA 的字节码精确落到哪一条。`[事实+强推断]`
- `0x400` scratchpad：**t13 自己读写**，host/QM/dispatcher 均不写；p116/p133 全 0（未展开或 t13 停在写前）。`[事实]`
- `0x13d0` PSRAM_GET_NEXT：`[强推断]` **t13 与 PSRAM DMA/BBH 拷贝引擎之间共享**：t13 把当前 PSRAM 描述符/下一个指针写这里，硬件拷贝完成后回写/消费；host 无直写、stock 空闲也全 0，所以看不到非零。`[猜测-强]` 它是 P0 首卡最大嫌疑资源（PSRAM 拷贝/BBH 回写未发生）。
- `0x1678` local scratch：t13 自己用；p116 `0x15f0`（CPU_RX_LOCAL_SCRATCH，另一个表）静态动态值与 0x1678 不同；stock 0x1678 word0 与 0x15f0 word0 同动态值，`[猜测]` 0x1678 可能被两处共享/拷贝。
- `0x13c8`（UBUS ITR 控制）：`rdd_cpu_rx.c:53-67` 写 `0x82d2a08c:0`（p116 raw `8ca0d282:0`），供 **t1/CPU_RX** 的 ring 中断，不在 t13 寄存器。

### 3.3 “消费 5/6 个后停”最可能的硬件/内存条件

`[事实]` p129b：q268 PDFIFO 从 `0x808` 到 `0x109`（WR9/RD1，2 pending），UPDATE FIFO[8] `0x402→0xe07`（t14 消费 5 项），VIQ28 credit 16→20，DQM popped 2→25 后冻结；p133 同（popped 25 冻结，PDFIFO 0x109，copy_pd[2]/[3] VALID=1）。p118 曾见 `upd8=0xc06`（消费 6）与 popped 8/16。`[事实]`

结合 blockA/B 平行模板、`0x13d0` 无进展、credit 冻在 20、以及 trace `total_cnt=0`：

1. **P0（最高）：t13 在 blockA（0x1064）或 blockB（0x10D8）的等待条件永不满足**，条件可能是 PSRAM/BBH 拷贝完成事件、`0x13d0` 描述符回写、或 credit/coherency 阈值。`[强推断]` 依据：p87/p133 把 `0x13f4` 改成 256、把 `0x13f8` 改成 240（满足 `credit>=16` 与 expected=(256-16)&0xfff=240）仍完全不消费；`0x13f0` 改 1 也无用；所以**仅 credit 数值不够**，还需要 coherency（`CHRNCY_CNT`/`CHRNCY_EN`）或 PSRAM/DMA 侧状态。`[事实]`
2. **P0 并列：t13 根本没被成功调度**（停在 WAIT 0x110C/0x1080/0x10F4，而 wake 请求被清/被覆盖）。`[事实]` exp1 写 `CPU_WAKEUP=13` 后 `wake_raw=0xd` 回读确认，但 trace total_cnt=0、q268 不变；说明 RNR 调度器收到 wake 位，但 task13 的 WAIT 可能在等一个与 CPU_WAKEUP 不同的复合条件，或 t13 的 wake 在进入 wait 前已被消费。p118/stock `wake=3`（bit0 t0? bit1 t1?）常态，t13 从未出现在 `PROFILING_STS.CURR_THREAD`（stock/probe 都是 thr=3）。`[强推断]`
3. **P1：PSRAM 路径/DMA 描述符未建立**。`0x13d0` 恒 0、`0x1678` 与 feed 描述符同值但没进展、`0x400` 全 0；若 t13 需要 PSRAM 池/host buffer 初始化，host 侧可能缺 stock 的某些 post_init（但 `stock-host-extra` 已证 stock host 也不写这些表初值，只有 `rdp_cpu_fill_feed_ring` 与 ring17/18 kthread 差异；而 p116 开 recycle 仍冻，故不是唯一原因）。`[事实+推断]`
4. **P2：blockA/B 的 0x712（1810）计数是“自旋上限”而非等待条件**：如果条件长期不满足，t13 应反复 WAIT 并被调度；trace total_cnt=0 反而说明它在**主 wait 0x110C**（或其他 wait）上完全睡眠，不是自旋。`[强推断]`

因此目前最合理的因果链：**t13 在 blockA/B 的某个状态检查后进入 WAIT（0x1080/0x10F4/0x110C），等待事件（PSRAM 拷贝完成、coherency/credit 消息、或硬件外设）从未到达；于是 t14 仍能消费 update FIFO（QM 只写 update FIFO，t14 不需要 t13），但 t13 不再从 PDFIFO 取 PD → 2 槽满 → QM 停写 update FIFO → DQM popped 冻结**。`[强推断]`

## 4. 问题 3：p133 early trace/PC 证据的正确解释

### 4.1 PC_STS 在 idle 时是噪声（重要修正）

`[事实]` `PROFILING_STS` 低/高字段（`XRDP_AG.h:3734-3781`）：`CURRENT_PC_ADDR` bits0..12（13-bit）、`PC_RET` bits16..28（13-bit）、`IDLE` bit13、`CURR_THREAD` bits14..17、`PROFILING_ACTIVE` bit18、`OVERRUN` bit19。文档 `XRDP_RNR_REGS_AG.c`: `Current program counter address`、`No active task`、`Current thread num`、`Status of profiling ON/OFF`。

`[事实]` pcsample（`port/xrdp/pcsample/pcsample.c:91-107`）在连续采样中只读 `PC_STS(+0x5c)`，当低 13 位当 PC；stock `p112-stock-pcsample-r1.txt` 95536 样本：threads t3=93101、t4=2435、t13/t14=0；idle=95526、active=0、overrun=0；top32 PC 计数 37–43 且散布 0..0x1fff，**接近均匀随机**。`p100pre-pcsample-v2-1.txt` 512 个 bin 0x000..0x1fff 全部非零（平均 ~93）。`[事实]`

`[事实]` p133 1ms sampler 500 行 `rnr1_pcs=0x044b0xxx→0x044b1xxx`：高 13 位 0x044b 恒定，低 13 位随机变化；打印 `pc=0x1120/0x41e0/0x60d8` 等是 `(pcs&0x1fff)<<2` 的伪值；`psts=0x0000e000` 解出 `idle=1, curr_thread=3`，`wake=3`。`[事实]` 见 `p133-exp1/2/3`。

**结论**：`[事实]` 在 `IDLE=1`（无活动任务）时，`CURRENT_PC_ADDR` **不是有效任务 PC**（硬件返回自由运行/未定义值）；probe 用它打印 `cur_pc`/`cur_pc_x4` 以及早期把 t13/t14 归到 pc=0x365/0x357 的统计都不能作为“t13/t14 运行过/没运行过”的单独证据。可用的定位手段只有：
- `rnr_trace_*` / early trace buffer（按 task 过滤的 trace FIFO，128×8B@RNR_MEM core1+0xC00）；
- `PROFILING_ACTIVE=1` 且 `IDLE=0` 时的 `CURRENT_PC_ADDR`/`CURR_THREAD`；
- `CPU_WAKEUP` 与 `PROFILING_STS` 的寄存器直接读（只能证明 wake 被写入，不证明 task 运行）。

### 4.2 p133 trace 结果

`[事实]` `p133-summary.txt:27-29`：
- task13 `rnr_trace_auto`：run 409.751903→411.645332（~1.9s），`profiling config enable_quads={1,0,0,0} num_cycles=1e9 ms=1000`，pre-stop `profiling_on=1 total_cnt=0 idle0..3=0/0/0/0`，stop 后 buffer `core=1 off=0xc00 entries=128 all 0xFF printed=0 all_ff=1`。**profiling 确实开启（on=1、cycles=543539973）但 128 槽 trace 一个事件都没有**。
- task14 `rnr_trace_auto`：run 412.588→417.909，`profiling_on=0`、`idle=FFFFFF`、buffer all FF、total_cnt=7135174（无效计数）→ **这次 task14 的 trace 根本没有启用成功**，不能据此说 t14 未运行。
- sampler 500 行：`t13pc/t14pc=ffffffff n0` 全为 0 次命中（该字段来自 trace/sampler 的 t13/t14 统计，不是 PC_STS），进一步说明采集窗口内没有 t13/t14 trace event。

### 4.3 exp1/exp2/exp3 的含义

`[事实]`：
- **exp1（mode=1）**：写 `CPU_WAKEUP` 先 t14 后 t13，`wake_raw 0x3→0xd`、回读 thread=13；`qdqm 239→240`；但 q268 仍 `0x109`、popped 25、copy_pd[2]/[3] 不消费；后续 pushed 263→267→270 增而 popped 仍 25。→ 写 wake 被寄存器接受，但 task13 没有执行任何 PD 消费。
- **exp2（mode=2）**：直接把 `0x13f4` 从 raw `0x14000000` 改为 `0x00010000`（逻辑 256）、`0x13f8` 从 `0x400` 改为 `0x0000f000`（逻辑 240），回读保持；`AG_viq28=20` 不变；4s 内 popped 仍 25。→ **仅把 credit 表改成 256/240 不能让 t13 前进**；也说明 VIQ28 CREDIT_CNT 不是由 RNR 读 0x13f4 后自动回写/更新的（AG 仍 20，RNR 0x13f4 仍 256，二者脱钩）。
- **exp3（mode=3）**：清 `0x13f0/0x13f4/0x13f8=0`（回读 0）并 wake t13，仍不消费；`q268=0x109`。→ credit=0 也不是唯一停因。

**`[强推断]`**：如果 t13 在 `WAIT` 上等的是 `0x13f0` credit 表某个阈值，exp1/2/3 的组合早应让它跑起来；它没有。剩下两种可能：（a）t13 的 WAIT 等待的是 **CPU 无法通过 `CPU_WAKEUP` 单独触发的硬件事件**（PSRAM/DMA 完成、BBH coherency、dispatcher 特定 wakeup 编码）；（b）t13 被卡在 `0xD1C`/`0x82..` 访存上（trace 无样本也可能是 t13 在按 task 过滤的 trace 机制下未被记录，如果 filtering/trace core 配置有 bug；需用 all-task trace 交叉验证）。

### 4.4 early_trace 代码状态（p134 的关键坑）

`[事实]` probe 源码已包含 p134 的 early trace 实现：
- 参数：`port/xrdp/xrdp_m3_probe_main.c:326-340` `early_trace`(0)、`early_trace_mode`(1=single)、`early_trace_task`(13)、`early_trace_wakeup_log`(0)、`early_trace_wrap`(1)；
- 启动函数：`:6528-6625`（trace_config + quad0 profiling enable + ubus profiling start `cfg_set(1,1,1,0)`）；
- 停/转储：`:6628-6715`，sysfs `rnr_trace_early_dump`（`:7199-7246`）；
- 钩子：`:6743-6756` `xrdp_m3_post_enable_hook(int rc)`。

`[事实]` **但全 port 没有任何地方调用 `xrdp_m3_post_enable_hook()`**（`grep -rn post_enable_hook port/` 只命中定义两行）；stage3 `main.c:7477-7480`：
```c
pr_info("xrdp_m3: stage3: calling data_path_init (first XRDP datapath writes)\n");
rc = data_path_init(&ctx.dpi);
pr_info("xrdp_m3: stage3: data_path_init returned %d\n", rc);
if (rc)
    return -EIO;
```
`port/xrdp/gen-src/rdp_subsystem/data_path_init.c:2533-2535` 只有 `xrdp_m3_pre_enable_hook(); rc = rdp_block_enable();`，没有 post hook。→ **p134 即便在 `P134_TRACE_PARAMS` 传 `early_trace=1`，early trace 也不会 arm**；`rnr_trace_early_dump` 会打印 “early trace not active”。

`[事实]` p134_run.py（08:27 草稿，未跑）默认 `TRACE_MODE=after`、`TRACE_PARAMS=''`；after 模式会等 `ARM_CONFIRM_PATTERN`（需要 lead 通过 env 设置，如 `earlytrace ARMED`）后启动 pktmon+ARP，再 `sleep TRACE_DELAY_MS`，写 `rnr_trace_early_dump=1` 转储。当前 hook 未接，此流程必停在“not active”。

## 5. 问题 4：最小验证与探针改动（按优先级）

### 5.1 P0：先修 hook（一行 patch）+ p134 early trace

**最小 patch（只加一行调用；无需改 gen-src/重建 stock ko）**：在 `port/xrdp/xrdp_m3_probe_main.c` 的 stage3 里，`data_path_init()` 返回后、`if (rc) return -EIO;` 之前加：
```c
xrdp_m3_post_enable_hook(rc);
```
位置：`main.c:7478-7480`（`rc = data_path_init(&ctx.dpi);` 之后）。`xrdp_m3_post_enable_hook` 的声明在 `main.c:6743`，stage3 函数在 ~7467，声明已在前，无需额外 forward declaration。

**上板参数示例**（配合 `p134_run.py`）：
```
P134_TRACE_PARAMS='early_trace=1 early_trace_mode=1 early_trace_task=13 early_trace_wakeup_log=0 early_trace_wrap=1' \
TRACE_MODE=after TRACE_SYSFS=rnr_trace_early_dump TRACE_VAL=1 \
ARM_CONFIRM_PATTERN='earlytrace ARMED' TRACE_DELAY_MS=2000 \
python3 port/owrt-test/p134_run.py
```
期望：insmod 后 dmesg 出现 `earlytrace ARMED core=1 task=13 ...`；ARP 前若有 stage3 内部流量，trace 从 enable 后立即记录。dump 后看 buffer 是否有非 FF entry；若 `total_cnt=0` 且 all_ff，说明 t13 确实从未离开 WAIT/未被调度；若有 PC 样本，按 0xD94 基准映射到 blockA/B/入口。

**注意时序**：`xrdp_m3_post_enable_hook` 在 `data_path_init` 全返回后才 arm，比 `rdp_block_enable` 完成晚若干毫秒；若 t13 在 RNR enable 后头几毫秒执行过，可能漏掉首次启动。要抓 enable 瞬间，需要把 hook 放到 `gen-src data_path_init.c:2534` 的 `rc = rdp_block_enable();` 之后（需重建模块），作为 P1。

### 5.2 P0：交叉验证 trace 本身（all-task 模式）

用 `early_trace_mode=0`（all tasks）+ `early_trace_wakeup_log=1` 重跑：若 t13 无样本但 t3 有大量样本且 wakeup 日志显示 task13 被调度，说明 t13 进入即 WAIT；若所有 task 都无样本，则 profiling/quad 配置或 `xrdp_m3_rnr_trace_dump` 过滤逻辑有问题（task14 trace on=0 已经暴露一次配置失败）。`[事实]` task14 的 `profiling_on=0` 说明 trace 配置路径存在竞态/写序问题。

### 5.3 P1：在 trace 确认 t13 曾运行后，检查 blockA/B 目标

用 trace PC 落点判断停在 0x1064/0x10D8/0x110C 哪一段：
- 若在 `0x1064`：blockA 等待资源 A（优先查 `0x13d0`/PSRAM 描述符与 `0x13f4`）；
- 若在 `0x10D8`：blockB 等待资源 B（查 PD/credit/`0x1678`）；
- 若在 `0x110C` 或 0x1080/0x10F4：说明等待事件，未进入下一阶段。

同时对比 stock 流量下 `0x13d0`、`0x1678`、`0x13f4` 与 trace：stock 0x13f4 动态而 probe 冻 20 是**结果**（stock t13 运行后消费 PD/归还 credit），不一定 root cause；但 stock 是否有 `0x13d0` 非零尚未抓到（stock 空闲=0），建议 stock 抓流量时读 `misc sramr 1 0x13d0 4` 与 `0x1678`。

### 5.4 P1：若 trace 仍 total_cnt=0，检查 wait 机制与唤醒源

`[事实]` t14 循环尾部 `C2062E02` 使用 R12=0xD9 唤醒 t13；t2/t11 同模板用 0x19/0xA9。`[猜测]` 0xD9=((13<<4)+9) 中 bit3=8 可能是“update FIFO→consumer 专用 wakeup 类型”。如果固件/硬件要求该类型，**host 写 `CPU_WAKEUP=13` (raw=13, 无 bit3) 可能不被 t13 的 WAIT 接受**；p133 exp1 `wake_raw=0xd` 回读只是 CPU_WAKEUP 寄存器保存写入值，不代表 t13 的 wait 条件。验证方法：在 trace/寄存器可控下，由 t14 自然发出 0xD9（在 q268 有 update entry 时）——p129b 证明 t14 能消费 update FIFO 5 项，说明 t14 的 0xD9 已经发过，但 t13 仍未跑；因此“wake 值类型不对”不能解释全部。

### 5.5 P2：credit/PSRAM 观察

- `misc sramr 1 0x13f0 12`（RNR_MEM core1 数据区，安全只读）：确认 probe/stock 0x13f4/0x13f8 值与 VIQ28 `driver/dsptchr get ...` 是否一致；p133 已看到 exp2 后 RNR 256/240、AG 20 脱钩。
- `misc sramr 1 0x1678 8`、`misc sramr 1 0x13d0 16`、`misc sramr 1 0x400 32`：流向中变化可判断 t13 是否走到 0xE3C 之后。
- 不要在软件上继续盲写 `0x13f0` 表：stock 的 0x13f4/0x13f8 由 BBH/dispatcher 写，p133 exp2 表明强写只会制造不一致。

## 6. 未决与低置信项

- **RNR ISA 缺失**（`[事实]` 仓内、vendor、web 均无 ISA/反汇编器/微码 C 源）：0x32/0x12/0x82/0x8A/0xB0 的精确语义、WAIT 低 nibble 6/7 差异、0x24 的等待条件均未 100% 证实。本文用寄存器上下文、stock 行为、跨 task 同构模板做约束，所有推断已标 `[强推断]`/`[猜测]`。
- **0xD1C 性质**：非 credit-only（t1/t10 也调用且无 0x13f0 指针）；`0x3FFF` 掩码与 0x13f4 12-bit credit 是否相关未证。
- **0x13f0 word0=0**：stock/probe 恒 0；是 coherency 计数还是保留未证。
- **PC_STS 低 13 位在 idle 下为何随机**：硬件文档未说明；可能是 free-running counter 或采样窗口；不影响“不可用作任务 PC”的结论。
- **p133 trace task14 `profiling_on=0`**：说明 `rnr_trace_auto` 对 task14 的配置未生效（`enable_quads` 或并发写问题），p134 单 task13 时应确认 `profiling_on=1` 且 `total_cnt` 与 buffer 一致。

## 7. 一页结论

1. t13 入口 0xD94，主闭环 0xD94..0x110C；blockA 0x1064、blockB 0x10D8 是两个平行资源闸门，失败都回 WAIT；主 WAIT 0x110C→0xD94。
2. 四张表：0x1480 PD FIFO（QM 写/t13 读清）、0x13f0 credit 表（BBH/dispatcher 写 0x13f4/0x13f8，host 不写）、0x400 scratchpad（t13 自用）、0x13d0 PSRAM_GET_NEXT（PSRAM 拷贝共享，首卡最大嫌疑）；t13 另在 0xE3C 使用 0x1678 LOCAL_SCRATCH。
3. p133 trace task13 `profiling_on=1 total_cnt=0 all_ff`、exp1/2/3 全负、sampler t13pc=-1：t13 当前不在运行/不消费 PD；PC_STS 在 idle 时是噪声，不能用来反驳或证明；“消费 5/6 个”是历史（init 阶段 t14 处理 update 项），之后 t13 停在 WAIT 或资源条件。
4. p134 的 early trace 代码已具备，但 `xrdp_m3_post_enable_hook` **没有调用者**；在 `main.c:7479` 加一行 `xrdp_m3_post_enable_hook(rc);` 即可用 p134 的 after 模式抓 enable 后 t13 trace。
5. 如果 trace 确认 t13 从未执行，下一步不是继续改 credit 数值，而是查 wait 唤醒编码/硬件事件（0x13d0/PSRAM 拷贝、t14 的 0xD9 唤醒是否真正送达 t13、all-task trace 与 wakeup log）。

