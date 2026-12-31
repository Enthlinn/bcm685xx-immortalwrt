# RNR core1 t13/t14 context 地址、post-enable 读取异常与 stock 只读观测方案

- 任务：task-86（`m7-context-addr`）；分析时间：2026-12-25；范围：仅离线读取 `/home/enthlinn/BGW320` 源码与已有日志，未上板、未改源码/ko、未构建/烧写。
- 标签约定：【事实】= 源码或日志直接证实；【强推断】= 多条独立证据闭合但未直接读取硬件语义；【猜测/未证】= 机制未证实，仅作候选解释。

## 0. 摘要（TL;DR）

- 【事实】RNR core1 的 context 窗口是 `RNR_CNTXT.addr[1]=0x82238000`，布局为 16 线程 × 32 words（每线程 `0x80`、每核 `0x800`）。t13 偏移 `0x680`，绝对物理地址 **0x82238680**；t14 偏移 `0x700`，**0x82238700**。
- 【事实】`misc sramr 1 0x18680` 与 diag87 的 `ioremap(0x82238000, 0x800)+0x680` 落到**同一个物理地址 0x82238680**，都读到 RNR core1 t13 的 post-enable 读回值；不是两个不同窗口，也不是 `misc sramr` 参数错位。
- 【事实】post-enable 读到的每 16B pattern 为：p84 M3 用 `readl` 得到 `00020000 28010000 8ca0d282 00020000`；p114 日志原始字节是 `00 00 02 00 00 00 00 08 82 d2 a0 8c 00 00 02 00`，若按大端字写成 `00000200 00000008 82d2a08c 00000200`。两者是**同一存储字节在不同字节序读法下的显示**；word1 在 M3 为 BE `0x128`，stock 为 BE `0x8`。
- 【事实】`rdp_block_enable` 之前（RNR 尚未 enable）读同一地址得到**真实 driver 写入值**：t13 w4/w5/w8/w10 = `13f01480 00000000 13d00400 0d940000`；t14 = `000016c0 000000d9 00000000 0d5c0000`（详见 §2）。
- 【强推断】根因不是地址算错/字节序/context 未写，而是 **RNR GLOBAL_CTRL.EN=1 后 CPU 不能再通过该窗口读取真实 context/instruction RAM**，返回的是硬件固定/总线回读 pattern。EN 字段文档明确写：只有当 runner pipe 处于 halted/reset 状态时，CPU 才能访问 instruction/context memory；`rdp_block_enable` 在初始化最后把 EN 置 1。pattern 的物理来源（总线残留、内部测试值或未定义行为）仍【未证】；其中 word2 `0x82d2a08c` 与 RNR_MEM `0x13c8` 中 host 写入的 UBUS ITR 地址相同，是值得注意的巧合，但不构成证明。
- 【事实】`0x1064`/`0x10D8` 是 t13 固件两个轮询块（blockA/blockB）中 `WAIT` 指令的 **image1 代码 PC 目标**，不是表地址、不是 MMIO 事件寄存器，也不是内存变量；t13 主入口 `0xD94` 与 t14 入口 `0xD5C` 同理是 image1 代码标签（`rdd_runner_1_labels.h`）。
- 【操作结论】stock 全栈运行态想纯只读看 t13/t14 **实际 context** 在 EN=1 后没有可用后门；`misc sramr 1 >=0x18000`、`driver/rnr_cntxt get mem_entry` 都只会返回 pattern。纯只读观测应改为：RNR_MEM 表（offset `<0x4000`）、RNR_REGS 状态（`CFG_PC_STS`/`CFG_PROFILING_STS`/`CPU_WAKEUP`）以及（已配置时的）RNR_MEM trace buffer；真实 context 只能在 **pre-enable 快照**获取（现有 probe copystate 已做，stock 需带 pre-enable 打印的调试模块/调试 build）。

## 1. RNR core1 地址、窗口与 layout

### 1.1 地址表（事实）

| 对象 | core1 物理地址 | 布局/用途 | 源码依据 |
|---|---:|---|---|
| `RNR_MEM` | `0x82220000` | `rdp_runner_core_addr[1]` 基址；固件表/FIFO/scratch/trace 位于此窗口，表地址到 `~0x1b00` | `port/rdpa-core/rdp_subsystem/XRDP_RNR_MEM_AG.c:144-171`；`port/rdpa-core/rdp_subsystem/rdp_drv_rnr.c:73-82` |
| `RNR_INST` | `0x82230000` | image1 固件指令内存 | `port/rdpa-core/rdp_subsystem/XRDP_RNR_INST_AG.c:95-97` |
| `RNR_CNTXT` | `0x82238000` | 16 threads × 32 words，stride `0x80`，总计 `0x800`（512 words） | `port/rdpa-core/rdp_subsystem/XRDP_RNR_CNTXT_AG.c:93-111`；`port/rdpa-core/rdp_subsystem/XRDP_AG.h:15713-15715` |
| `RNR_REGS` | `0x82281000` | RNR 控制/状态寄存器（EN、PC_STS、PROFILING_STS、CPU_WAKEUP 等） | `port/rdpa-core/rdp_subsystem/XRDP_RNR_REGS_AG.c:3034-3035` |

- t13 context = `0x82238000 + 13*0x80 = 0x82238680`；t14 = `0x82238000 + 14*0x80 = 0x82238700`。
- `RNR_MEM` 的 HIGH/LOW 两个 RAM 区各由 `RAM_CNT=0x7ff` 描述（`port/rdpa-core/rdp_subsystem/XRDP_AG.h:15700-15703`），表/FIFO 都在低偏移；`sramr` 的 offset 是相对 `rdp_runner_core_addr[core]` 的**字节偏移**。
- `rdp_runner_core_addr[i] = RU_BLK(RNR_MEM).addr[i] + RU_REG_OFFSET(RNR_MEM, HIGH)`（`port/rdpa-core/rdp_subsystem/rdp_drv_rnr.c:73-82`），所以 core1 基址是 `0x82220000`，不是 `0x82238000`。运行时 `remap_ru_blocks` 会把该地址映射为内核 VA（p100 日志：`rnr_core1_mem phys=0x82220000 va=0xffff800084220000`）；`sramr 1 0x18680` 的 VA 就是 `0xffff800084220000 + 0x18680 = 0xffff800084238680`，phys 为 `0x82238680`。
- p127 日志的 pre-enable 快照打印 `rnr1_ctx phys=0x82238000 va=0xffff800084238000`（`port/owrt-test/logs/p127-insmod-console.txt:145`）；与上面的 `0xffff800084238680` 只差 `0x680`，再次证明两条读取路径命中同一个物理地址。

### 1.2 context word 布局与字节序（事实）

- `port/rdpa-core/rdd/rdd_common.h:59`：`RUNNER_CORE_CONTEXT_ADDRESS(rnr_idx) = RNR_CNTXT.addr[rnr_idx] + MEM_ENTRY offset`，每核 context 由 `rdd_init.c` 按 512 words 写入。
- `port/rdpa-core/rdp_subsystem/rdp_platform.c:106`：`reg_id[32]` 只映射 R8..R31，并且**每 4 个 word 跳过 word3/7/11/...**；即 context 是 16 个线程 × 32 words，但可用寄存器位置为：
  - word0=R8, word1=R9, word2=R10, word3=hole；
  - word4=R11, word5=R12, word6=R13, word7=hole；
  - word8=R14, word9=R15, word10=R16, word11=hole；
  - word12=R17, word13=R18, word14=R19, word15=hole；后续同样每 4 word 留 1 个 hole。
  - R0..R7 不在 context 镜像中。
- `port/rdpa-core/rdd/rdd_init.c:569-579`：t13 写入 `R16/R14/R12/R11`，t14 写入 `R16/R12/R11`；具体值见 §2 表。
- `rdp_rnr_write_context`（`port/rdpa-core/rdp_subsystem/rdp_drv_rnr.c:238-253`）：`n=0x800/4=512`，遍历 `i`，`if ((i & 3)==3) continue;` 跳过 hole，然后 `MWRITE_32(dst, src)`。
- `MWRITE_32`（`port/rdpa-core/rdp_subsystem/access_macros.h:331-335`）执行 `*(volatile u32*)a = swap4bytes(v)`。因此设备中存的是逻辑值的**大端字节表示**；在 LE CPU 上用 `readl()` 读回会得到 `raw = swab32(logical)`。例如逻辑 `0x13f01480` → raw `0x8014f013`。
- 这说明 pre-enable 日志里 p127:146-155 的 `logical=swab32(raw)` 是正确的；`p84` diag87 打印的 `raw` 与 `swab32(raw)` 也符合此字节序。

### 1.3 EN 位与 CPU 访问 context 的条件（事实 + 强推断）

- 【事实】`port/rdpa-core/rdp_subsystem/XRDP_RNR_REGS_AG.c:34-49` 对 `CFG_GLOBAL_CTRL.EN` 的字段原文是：
  > Runner enable. When reset runner pipe is halted, instruction memory and context memory can be accessed by the CPU. The CPU can reset or set this bit. The firmware can reset this bit by writing to the disable bit at the runner I/O control register.
  对应 `XRDP_AG.h:15723`（GLOBAL_CTRL offset 0），bit0 mask `0x1`。
- 【事实】`port/rdpa-core/rdp_subsystem/data_path_init.c:2288-2344` 的 `rdp_block_enable()` 在末尾 `:2338-2340` 对 idx `0..RNR_LAST`（`RNR_LAST=2`，`data_path_init.c:105`）调用 `ag_drv_rnr_regs_rnr_enable_set(idx, 1)`；即 RNR0/1/2 在初始化最后被 enable。
- 【事实】p127/p118 运行时 `rnr1 gctl=0x01ffe701`（bit0=1，RNR1 已 enable）；pre-enable 时 `pc_sts=0x00000001`、`prof_sts=0`、`wake=4`。
- 【强推断】`rdp_block_enable()` 执行之前的 context 读取是真实值；执行之后 CPU 对 `RNR_CNTXT` 的直接读取返回 pattern，正是字段文档所述“仅在 runner pipe halted/reset 时 CPU 可访问 context/instruction memory”的硬件行为。`0x13f0`/`0x1480` 等表地址和 `0x82238680` 等 context 地址没有变化，变化的是 RNR 是否运行。

## 2. pre-enable 真实 context（事实）

### 2.1 p127/p126/p116 pre-enable 快照

`port/owrt-test/logs/p127-insmod-console.txt:143-155`（另见 `p126-insmod-console.txt:130-142`、`board-p116-load.txt:130-142`）是在 `rdp_block_enable` 之前由 `xrdp_m3` pre-enable hook 读的（`port/xrdp/xrdp_m3_probe_main.c` 的 copystate 实现）。三次启动结果一致：

| 线程 | context 偏移 | raw w4 | raw w5 | raw w8 | raw w10 | 逻辑值（swab32） |
|---|---:|---|---|---|---|---|
| t13 | `0x680` | `8014f013` | `00000000` | `0004d013` | `0000940d` | R11=`13f01480`，R12=`00000000`，R14=`13d00400`，R16=`0d940000` |
| t14 | `0x700` | `c0160000` | `d9000000` | `00000000` | `00005c0d` | R11=`000016c0`，R12=`000000d9`，R14=`00000000`，R16=`0d5c0000` |

- 其余 words 在快照中均为 `0`；p127:146-151 可见 t13 的 hole word7 重复读回 w4 值、w11 重复读回 w8 值（t14 的 w7 也重复 w4），这是 pre-enable 的原始 dump 观察，**不影响** R11/R12/R14/R16 的取值；不能把 hole 内容当作寄存器。
- 对照源码 `port/rdpa-core/rdd/rdd_init.c:569-579`：
  - t13: `R11 = IMAGE_1_CPU_RX_COPY_PD_FIFO_TABLE_ADDRESS (0x1480) | (IMAGE_1_CPU_RX_COPY_DISPATCHER_CREDIT_TABLE_ADDRESS (0x13f0) << 16)` → `0x13f01480`；`R14 = CPU_RX_SCRATCHPAD (0x0400) | (CPU_RX_PSRAM_GET_NEXT_SCRATCHPAD (0x13d0) << 16)` → `0x13d00400`；`R12=0`；`R16 = image_1|cpu_rx_copy_wakeup_request (0xD94) << 16` → `0x0d940000`。
  - t14: `R11 = CPU_RX_COPY_UPDATE_FIFO_TABLE (0x16c0)`；`R12 = ((13 << 4) + 9) = 0xD9`；`R16 = image_1|cpu_rx_copy_update_fifo_wakeup_request (0xD5C) << 16` → `0x0d5c0000`。
- 【事实】这里 `R16` 的高 16 位只是 `ADDRESS_OF(image_1, *_wakeup_request)` 的**固件代码标签偏移**（`port/xrdp/gen-src/rdd/rdd_runner_1_labels.h`），不是事件寄存器；`R11`/`R14` 是固件使用的表基址打包（低 16 位 + 高 16 位），不是 CPU 直接写入的 MMIO。
- 【事实】同样在 p127:142，stock/debug 构建显示的 `pre-enable core2 ctx[0..16]` 也是真实 image2 context 的 bswap（例如 `0000e409` 为逻辑 `0x09e40000`），说明这套 context 写入硬件在 enable 前是可读的；不是只读 probe hook 的假象。

### 2.2 post-enable 读回 pattern（事实）

- p84 M3 `diag87`（`port/owrt-test/logs/p84-m3-key.txt:21-41`）在 stage3 之后（`t≈236.6s`，post-enable）对 `0x82238000` 的 threads 1/2/13/14 全部读到同样的 16B pattern；t13 原始 `readl` 值逐 16B 为：
  - `00020000 28010000 8ca0d282 00020000`（raw readl，LE CPU）
  - 同一存储字节按大端字重排为：`00000200 00000128 82d2a08c 00000200`
- p114 stock `misc sramr 1 0x18000 512`（`port/owrt-test/logs/p114-stock-sramr-core1-0x18000.txt:2-12`）和 `0x18600`（`p114-stock-sramr-core1-0x18600.txt:5-22`）的原始 hex dump 每 16B 字节为：
  - `00 00 02 00 00 00 00 08 82 d2 a0 8c 00 00 02 00`
  - 即按大端字为 `00000200 00000008 82d2a08c 00000200`；`0x18680` 所在行（`p114-stock-sramr-core1-0x18600.txt:13`）也是同样的 16B pattern。
- 两个结果的差别只在 word1（M3 为 BE `0x128`，stock 为 BE `0x8`），不是两个不同的读法错误；p114 的 `0x186e0` 行（`:19`）是该 512B 范围中的一个例外：`00 00 08 00 00 00 00 00 00 00 00 00 00 00 02 00`；oracle 的 pscan 0x4000 范围也仅有少数 16B 例外（`port/owrt-test/logs/oracle-peek2.txt:27-28`），说明该 pattern 并非严格常量，而是 post-enable 读取路径的读回结果。

### 2.3 为什么两条路径结果完全一致

- 【事实】`diag87` 的路径（`port/xrdp/xrdp_m3_probe_main.c:4945-4993`）：`#define XRD_DIAG87_CTX_PHYS 0x82238000`、`#define XRD_DIAG87_CTX_BYTES 0x800`；`ioremap(0x82238000, 0x800)` 后按 `t * 0x80 + w * 4` 读取；t13 读取地址是 `0x82238000 + 0x680 = 0x82238680`。
- 【事实】`misc sramr` 的路径（`port/rdpa-core/rdpa/misc_shell.c:905-916,1272-1275`）：`start_addr = DEVICE_ADDRESS(rdp_runner_core_addr[core]) + addr`；core1 基址 `RNR_MEM.addr[1]=0x82220000`，offset `0x18680` → `0x82238680`。运行时 VA 值为 `0xffff800084238680`（前轮 p100/p127 已核）。
- 【结论】两条路径的物理地址、映射对象、读取时机（都是 post-enable）都相同，因此都必须得到同一个硬件读回 pattern。**不能把该 pattern 解释为 t13 context 的内容，也不能据此推断 t13/t14 的 R11/R12/R14 等被破坏。**
- 【排除】不是 `diag87` 代码特有的 ioremap/偏移 bug：stock 的 `misc sramr 1 0x18680` 与 stock 原生 peek 读 `0x82238000` 也得同样结果（p114/p86/oracle）；也不是 `misc sramr` 参数错位：handler 的参数顺序就是 `core, address, size`（`misc_shell.c:905-915`）。

### 2.4 pattern 的可能来源（未证）

- 【事实】pattern 的 word2（按 BE 为 `0x82d2a08c`）与 RNR_MEM core1 offset `0x13c8` 的值相同：`rdd_cpu_if_init` 把 `UBUS_SLV.RNR_INTR_CTRL_ITR` 地址写入 `RDD_CPU_RX_INTERRUPT_ID_DDR_ADDR`（`port/rdpa-core/rdd/rdd_cpu_rx.c:53-67`；表定义 `port/rdpa-core/rdd/rdd_data_structures_auto.h:3216-3227`），p116 读 `0x13c8` 为 raw `8ca0d282:0` → BE `0x82d2a08c:0`。
- 【猜测/未证】`0x82d2a08c` 出现在每个 pattern 中，可能与 RNR 内部总线/上一笔 RNR_MEM 写访问的残留或硬件默认回读有关；但源码中没有任何地方定义这个 4-word pattern，也没有文档说明 post-enable 读 CNTXT 的返回值，故无法确认。
- 【已排除的候选】地址别名/错误页映射：pre-enable 用同一地址能读到真实的 t13/t14 context，且 `misc sramr` 与直接 `ioremap` 的物理地址一致；**不支持**“读到了其他设备窗口”的说法。字节序错误：p127 的 raw→logical swab32 与源码 `rdp_rnr_write_context`/`MWRITE_32` 完全一致，不能用字节序解释 pattern 本身。

## 3. wait 0x1064 / 0x10D8 的目标语义复核

- 【事实】t13 相关 `WAIT`（操作码高字节 `0x24`，低 nibble 7；目标由 bits19..4 给出）在 `port/xrdp/gen-src/rdp_subsystem/runner_fw_1.c` 中有：
  - `0x1080: 24010647` → 目标 `0x1064`（blockA 轮询失败回起点）
  - `0x10F4: 24010d87` → 目标 `0x10D8`（blockB 轮询失败回起点）
  - `0x110C: 2400d947` → 目标 `0xD94`（t13 主入口）
  - 对比 t14：`0xD88: 2400d5c7` → `0xD5C`（t14 主入口）；t3：`0x18D4 → 0x1888`；t1：`0x1494 → 0x1464`。
- 【事实】`0x1060..0x1088` 为 blockA：入口 `0x1064: 32a5c026`、`0x1068: 32d5c045`、`0x106c: b0f07124`、`0x1070: 12053404`、`0x1074: 06800423`（条件分支到 `0x108C`）、失败路径 `0x1078: 82a6a020`、`0x107c: 8aa53e09`、`0x1080: 24010647` WAIT→`0x1064`。
- 【事实】`0x10D8..0x10F8` 为 blockB（与 blockA 平行）：`0x10d8: 3285c026`、`0x10dc: 32a5c045`、`0x10e0: b0907124`、`0x10e4: 12042804`、`0x10e8: 06800440`（到 `0x1100`）、失败 `0x10ec: 82852020`、`0x10f0: 8a843e09`、`0x10f4: 24010d87` WAIT→`0x10d8`。
- 【结论】`0x1064`/`0x10D8` 是 **image1 指令流中的 PC/代码偏移**，不是表、FIFO 或事件寄存器地址，也不是“等待某个地址”的地址操作数。`WAIT` 的目标只说明被再次调度时从该 PC 继续执行；`0x1064`/`0x10D8` 恰好是两段轮询段的起点。
- 【强推断】t13 只能访问上下文中打包的四个表基址（R11 低=PD FIFO `0x1480`、高=credit `0x13f0`；R14 低=scratchpad `0x400`、高=PSRAM_GET_NEXT `0x13d0`）以及硬件事件/调度唤醒；不能直接访问 ring descriptor（那是 t1 的 R12=`0x3000`）或 host buffer。blockA/blockB 的 `0x12/0x32/0xB0/0x82/0x8A` 指令序列具体读写哪张表、判定哪个事件，因缺少 RNR ISA/ACE 文档仍无法逐指令解码；本报告只确认 WAIT 目标不是资源地址。
- 详细指令清单与模板对照见 `port/xrdp/analysis/t13-wait-decode.md`（sha256 `deb54a6e85adb70cfef57f4c60e5c022cec3f7e78c2693d7b50facfa2ea0249a`）和 `port/xrdp/analysis/t13-wait-host-side.md`。

## 4. stock 全栈运行态只读观测方案

### 4.1 关键限制（事实）

- 【事实】stock 原生 `misc`/`driver` 没有在 RNR EN=1 后读取真实 `RNR_CNTXT` 的后门；所有 CPU 读 `0x82238000` 的路径（`misc sramr 1 >=0x18000`、`driver/rnr_cntxt get mem_entry`）最终都走同一 CPU 窗口。
- 【事实】`driver/rnr_cntxt get mem_entry <rnr_id> <word_index>` 调用 `ag_drv_rnr_cntxt_mem_entry_get`，其底层是 `RU_REG_RAM_READ(RNR_CNTXT, MEM_ENTRY)`（`port/rdpa-core/rdp_subsystem/xrdp_drv_rnr_cntxt_ag.c:57-77`）；post-enable 同样只会得到 pattern，**不要花时间把它当作独立后门**。
- 【事实】`misc sramr <core> <offset> <size>` 是安全的线性访问；`size` 限制 1..512（`misc_shell.c:1272-1275`），但它只对 RNR_MEM 数据区（offset `<0x4000`；实际表到 ~`0x1b00`）有意义；offset 到 `0x18000` 会落到 RNR_CNTXT。
- 【事实】`misc mr/mw` 把输入参数直接当 kernel virtual address 解引用（`misc_shell.c:427,1191,1200`），没有任何 ioremap/phys 转换；**禁止用 `misc mr 0x82238680` 之类物理地址**，前次 `misc mr 0x82238680` 已触发同步 external abort/Oops。
- 【事实】`misc rmd/rsmd` 只在 `BDMF_SYSTEM_SIM` 编译（`misc_shell.c:469-550,1208-1210`），stock 运行时不可用；不要依赖。

### 4.2 纯只读观测（P0，可直接用）

1. **读 RNR_REGS 状态和真实 PC**：
   - `driver/rnr get rnr_enable 1`（确认 EN 位；预期 bit0=1）
   - `driver/rnr get cfg_pc_sts 1`：`CFG_PC_STS` 字段 `CURRENT_PC_ADDR` bits0..12 mask `0x1fff`、`PC_RET` bits16..28 mask `0x1fff0000`（`port/rdpa-core/rdp_subsystem/XRDP_AG.h:3733-3751`）。
   - `driver/rnr sts 1`：只读 profiling_active（`reset_trace_fifo` get）+ `cfg_pc_sts` 读取当前 PC/线程信息（`rdp_drv_rnr.c:693-707`；输出格式按 shell help 为准）。
   - 注意 `cfg_profiling_sts` 不在 `driver/rnr get` 的 selector 清单里（`xrdp_drv_rnr_regs_ag.c:2104-2132`）；不要凭记忆敲不存在的 selector；`driver/rnr get` 的其他安全只读 selector 包括 `rnr_enable`、`cfg_cpu_wakeup`、`cfg_pc_sts`、`clear_trace_fifo_overrun` 等，**不要用任何 `set/test`**。
2. **读 RNR_MEM 表/FIFO（post-enable 仍可读；只看 offset < 0x4000）**：
   - credit 表：`misc sramr 1 0x13f0 16`（word0 通常 0；0x13f4 与 stock 动态 `VIQ28 CREDIT_CNT` 的 SWAB 对应；0x13f8 为 `(credit-16) mod 4096`；0x13fc TASK_IDX）。
   - q268 PD FIFO 相关：`misc sramr 1 0x1480 64`（q267 在 `0x1480/0x1490`，q268 在 `0x14a0/0x14b0`；valid 是 raw byte0 bit7，即大端 word0 的 bit31）。
   - update FIFO：`misc sramr 1 0x16c0 32`（8 项 ×4B；q268 通过 t14/0x16c0 的更新路径观察）。
   - scratchpad/PSRAM 等：`misc sramr 1 0x400 512`、`misc sramr 1 0x13d0 16`、`misc sramr 1 0x15f0 16`、`misc sramr 1 0x1678 16`、`misc sramr 1 0x13c8 16`、`misc sramr 1 0x13ec 16`。
   - `0x13c8` 预期为 raw `8ca0d282 00000000`（BE `0x82d2a08c:0`），这是 `rdd_cpu_if_init` 写进去的 UBUS ITR 地址，不是异常 pattern 的表兄弟。
3. **读 RNR_MEM trace（如果 profiling trace 已被配置）**：
   - core1 trace buffer 位于 RNR_MEM offset `0xC00`（`port/rdpa-core/rdd/rdd_runner_reg_dump_addrs.c:510-517`）；`RDD_RUNNER_PROFILING_TRACE_BUFFER_SIZE=128`（`rdd_data_structures_auto.h:1238-1247`），每项 `RDD_TRACE_EVENT_DTS`（`:1103-1157`，含 timestamp/event_id/trace_event_info，含 incoming_task_num/task_pc 等 union 字段）。
   - `misc sramr 1 0xC00 512`（上限 512，若缓冲超过 512B 再读 `0xE00`）；全 `0xFF` 表示尚未配置/已 clear（`drv_rnr_profiling_core_init` 会 `MEMSET 0xFF`，`rdp_drv_rnr.c:84-105`）。
   - 配置 trace 需要使用 `driver/rnr ct` 或驱动 `xrdp_rnr_profiling_set_config`（写 RNR 寄存器/清 trace，**不是纯只读**）；在 lab 上做需明确批准，且不要在业务流量下随意 reset。
4. **可安全使用的 QM/DQM/RDD/cpur 只读辅助**：`driver/qm get q_context 268`、`driver/qm get total_valid_cnt 268`（及 `dqm_valid_cnt`/`is_queue_*`）、`driver/dqm get tokens_used`/`num_pushed`/`num_popped`（全局无队列参数）、`driver/rdd ptl 1`、`driver/rdd pte ...`、`driver/cpur sar`/`vrpd`、`driver/system sanity`。这些不依赖 RNR context。

### 4.3 如果必须拿到 t13/t14 的真实 context（只读模块/调试方案）

- 【结论】**不要**写一个 post-enable 调用 `ioremap(0x82238000)` 读 CNTXT 的模块并期望得到真值：它会得到与 `diag87`/`sramr` 相同的 pattern。
- **方案 A（推荐，已被验证思路）：pre-enable 快照**。
  - 现有 `xrdp_m3_probe` 已在 `rdp_block_enable` 前调用 copystate 并读到真实值（p127:143-155）；这是对 probe 全栈的验证。
  - 若要在 **stock 全栈** 取同一快照，最小改动是在 lab 专用的调试版 `rdpa_core_probe`（当前 bgw-rnr 调试模块已有 `pre-enable core2 ctx[0..16]` 打印）里，在 `rdp_block_enable` 之前增加对 core1 `RNR_CNTXT + 13*0x80`/`+14*0x80` 的只读打印；不改数据面逻辑。因 `runner_fw` 与 init 路径 stock/probe 相同（前轮已核），这能直接给出 stock 全栈 t13/t14 context 证据。
  - 一个独立内核模块若能在 **rdpa_core_probe 加载前**运行，也可以轮询 `RNR_REGS.GLOBAL_CTRL.EN` 或 t13 context 是否写入，在 EN 仍为 0 时读 `0x82238000`；但要注意：RNR 时钟/复位可能尚未由驱动配好，过早 `ioremap`+读可能 external abort（p113 的 clock gate 异常即提示此风险），且 pre-enable 窗口可能只有毫秒级。此方案需要 lab 验证，不建议作为首次上板动作。
  - 更稳的 kprobe 方案（可选）：在已加载的 `rdpa_core_probe` 中，`ag_drv_rnr_regs_rnr_enable_set` 是非导出局部符号（当前 build_dir 模块 `llvm-nm` 为 `t ag_drv_rnr_regs_rnr_enable_set`，地址 `0xe8fe0`）；若在调试内核上开启 kprobe 并能解决模块加载/符号注册时序，可在其入口（EN 尚为 0）做只读快照。注意：RDMA 初始化期间调用它，模块必须先于 `rdpa_core_probe` 存在且符号必须已可解析；这不是纯 stock 可直接依赖的只读路径。
- **方案 B（只读观测替代，不取 context）**：使用 §4.2 的 `driver/rnr get cfg_pc_sts`/`driver/rnr sts` + RNR_MEM 表 + trace buffer。对“t13 停在哪个轮询点”应看 `CFG_PC_STS`/trace（若 trace 已开），而不是读取 context。
- **方案 C（不要默认做）**：停止/清除 RNR core1 的 EN 位再读 CNTXT，然后恢复 EN。EN 清除会使 runner pipe halted/reset，可能丢弃当前 firmware 状态/流量，不是只读；只有在专门实验、允许断流且已评估恢复/重初始化风险时才考虑，不能作为 stock 运行态只读方案。

### 4.4 与最小上板实验的关系

- P0（纯只读，立刻可做）：在 stock 或 M3 上执行 §4.2 的 `driver/rnr get rnr_enable 1`、`driver/rnr get cfg_pc_sts 1`、`driver/rnr sts 1`；`misc sramr 1 0x13f0 16`、`0x1480 64`、`0x16c0 32`；若 `driver/rnr sts 1` 显示 profiling active 或 trace buffer 非 `0xFF`，读 `misc sramr 1 0xC00 512`（必要时 `0xE00`）。这些命令不写数据面、不用 `misc mr`，也不会触碰 RNR context 窗口。
- P1（lab，带调试 build）：在 stock debug `rdpa_core_probe` 的 `rdp_block_enable` 前打印 core1 t13/t14 context（与 p127 同格式）；只观察一次 pre-enable 快照，不修数据面。
- P2（仅当 P0/P1 不足且经批准）：启用 RNR profiling trace（`driver/rnr ct` 等写寄存器配置，会清 trace），结合 `CFG_PC_STS` 追踪 t13/t14 在 blockA/B（`0x1064`/`0x10D8`）或主入口 `0xD94` 的停留位置；不要通过 `misc mr` 读物理地址。
- 现有已有证据不需重复：p116 写 PSRAM clock gate（AG VA）回读 `0xc801` 后 q268 仍冻；p127/p116 pre-enable t13/t14 值已证明 context 正确；继续把时间花在 post-enable CNTXT 读取上不会得到新信息。

## 5. 证据文件与 sha256

### 5.1 关键日志 sha256

| 文件 | sha256 |
|---|---|
| `port/owrt-test/logs/p127-insmod-console.txt` | `2eadb292a63a29b5a3e13136ac277e51b2c4bb989794f74b8c2a25cb243524e6` |
| `port/owrt-test/logs/p126-insmod-console.txt` | `2ee1acf492bc017baf9168b585a41f740acb1f139bba905f4763dd683dad810f` |
| `port/owrt-test/logs/board-p116-load.txt` | `0e8a07ea625eccf13bf3b3b923b78312a8d6d042dda649c2c8f92a16bcfa102f` |
| `port/owrt-test/logs/p84-m3-key.txt` | `d3838a4f0a0f412311094b8d85ceeb683c45000584f482de2c5fca6b87714cef` |
| `port/owrt-test/logs/p114-stock-sramr-core1-0x18000.txt` | `fe1633acc9a8ccf269abac704eb5bce4b58ce172ba64a9b38de24bd34cbbb773` |
| `port/owrt-test/logs/p114-stock-sramr-core1-0x18600.txt` | `a8ca68b6fbc5601be790a9ab99aaf0be9e9ba3908a7e7213244f4f6868fb54a9` |
| `port/owrt-test/logs/oracle-peek2.txt` | `973e7665eb762d5c9ee5b7f52f3de2d01eee28e13fc70765c9fdbe0fb834d882` |
| `port/owrt-test/logs/p86-peek2.txt` | `16dba8b869b84587ffe5be0258dc002f7566a35ada16eeca6aac790cd54366d7` |
| `port/owrt-test/logs/p118-run-console.txt` | `43bd63adb6dd45e5b2fa8af3a0f4b520e809d4f428f00d46ef16980a3d4e58d7` |
| `port/owrt-test/logs/p112-stock2-boot-tool.txt` | `7369da70e9320dd5d27dc442cfdb036a5ca5620d9cde79efb08740f938425ebf` |

### 5.2 关键源码/二进制（本报告主要引用时核过）

| 文件 | sha256 |
|---|---|
| `port/rdpa-core/rdd/rdd_init.c` | `9ec483f4e45230be4f0a3c8867c43b428d3fbc354583b04a37b430a907effa08` |
| `port/rdpa-core/rdp_subsystem/rdp_drv_rnr.c` | `283733cbd7d92eedde31c705673a28e51de02d400a8798194dea193f3a83e7c5` |
| `port/rdpa-core/rdp_subsystem/data_path_init.c` | `8d8f4c22e0afa116d3824fa4394b494d1b52f95c3f6c02789bf49405225cb147` |
| `port/xrdp/xrdp_m3_probe_main.c` | `fc6793d087c2a3dd2a2d4eaae6e9dddde7dd6860fa94ad1d3b2d04566f22c88b` |
| `port/rdpa-core/rdp_subsystem/XRDP_RNR_REGS_AG.c` | `fe4d1e5c165984154af55c45473674671651f0f1dd1baab4c819d0e8341a6c6d` |
| `port/rdpa-core/rdp_subsystem/XRDP_RNR_CNTXT_AG.c` | `803f8a39ee0dbeab8d459ac1ce185c916d8f7d1136efc1287b0c277cf8f7be9f` |
| `port/rdpa-core/rdp_subsystem/XRDP_RNR_MEM_AG.c` | `cc22c2ca4b10ab75670a967ae2595f0b31c76e3000d1d01a30e2ad373bde6ecb` |
| `immortalwrt/build_dir/target-aarch64_cortex-a53_musl/root-bcm6858/lib/modules/6.18.69/rdpa_core_probe.ko`（4,466,984B；带 bgw-rnr 调试打印的 debug build） | `375bbed7267e0a8bb788b1ede7e721cb8545f013c84bee864ecb89765bd2722d` |

- 说明：`p114` 日志采集于带 bgw-rnr 调试打印的 stock 基线调试模块（运行时模块 size 不同，见前轮 p114-state）；其中 `misc sramr` 映射/读取代码与 stock 相同，且 p86/p112 的原生 stock 读取 pattern 一致，因此本报告对 post-enable CNTXT 读取异常的结论不依赖调试打印。

## 6. 待确认/未决

1. pattern 的物理来源（固定测试值/总线回读/RAM 访问阻断后的默认值）没有硬件文档；只能确定它不是 driver 写入的真实 context。
2. 是否能通过关闭 RNR1 EN 再读 CNTXT 获得真实 context、以及恢复 EN 后 firmware 是否保持状态，未测试且不是只读操作；不建议在 stock 运行态做。
3. t13 blockA/blockB 每条指令映射到哪张表/哪个硬件条件，仍受缺少 RNR ISA/ACE 编码文档限制；本报告只确认 WAIT 目标是代码 PC，不把 `0x1064`/`0x10D8` 当事件地址。
