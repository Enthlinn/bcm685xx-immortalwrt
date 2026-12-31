# M9 Stage 2 静态设计：RNR Core0 / 自写微码 / BBH host ring / FPM-QM / 中断（6858）

> 性质：纯静态调研，未改源码、未构建、未上板。所有寄存器值均来自 6858 AG 源、6858 SDK、M8 6856 参考实现与
> `port/xrdp/analysis/` 既有 M7/M8 分析；上板结果以实机读回为准。
> 置信度标签：**[已确认]**（源码/头文件/既有实测日志直接证明）、**[推断]**（由多处一致证据推出）、**[未知]**。

## 0. 路径缩写与结论摘要

| 缩写 | 路径 |
|---|---|
| `MAP` | `docs/plans/M9-6856-to-6858-map.md` |
| `S1` | `work/m9-build/owrt-crysister/target/linux/bcmbca/files-6.18/drivers/net/ethernet/broadcom/bcm6856_xrdp/bcm6858_xrdp_main.c` |
| `D56` / `H56` | 同目录 `bcm6856_xrdp_main.c` / `bcm6856_xrdp.h` |
| `AG` | `port/rdpa-core/rdp_subsystem/XRDP_AG.h` |
| `RNRD` | `port/rdpa-core/rdp_subsystem/rdp_drv_rnr.c` |
| `DPI` | `port/rdpa-core/rdp_subsystem/data_path_init.c` |
| `RDDI` / `RDDRX` | `port/rdpa-core/rdd/rdd_init.c` / `rdd_cpu_rx.c` |
| `RDDA` / `RDDD` | `port/rdpa-core/rdd/rdd_data_structures_auto.h` / `rdd_runner_defs_auto.h` |
| `CTX` / `CTG` | `port/xrdp/analysis/rnr-context.md` / `clkgate-ag-addresses.md` |
| `TXA` / `TXPA` | `port/xrdp/analysis/tx-analysis.md` / `tx-path-audit.md` |
| `UC` / `ASM` | `vendor/crysister/bcm685xx-packages/bcm6856-rnr-offload/runner/rnr_host_bridge.S` / `rnr-asm.py` |
| `DTS` | `work/m9-build/owrt-crysister/target/linux/bcmbca/dts/bcm96858-bgw320-505.dts` |
| `P3` | `port/xrdp/xrdp_m3_probe_main.c`（6858 M3 探针） |

**结论摘要**
1. 6858 上电/复位走 PMB BPCM（非 MMIO）：6 个 PMB 设备（XRDP、QM、RC_QUAD0..3）→ zone 上电 → `SR_CONTROL` 清零/释放；之后才可碰 XRDP 寄存器 **[已确认]**（`P3:101-115,1229-1236,1760-1805`）。
2. RNR Core0 寄存器在 `0x82280000`；16 核不再连续：`quad*0x100000 + core*0x1000`（REGS）或 `+core*0x20000`（MEM/INST/CNTXT）；RNR_QUAD 在 `0x82288000 + quad*0x100000` **[已确认]**（`XRDP_RNR_REGS_AG.c:3032-3058`、`XRDP_RNR_QUAD_AG.c:9192-9201` 等）。
3. 启动 = `GLOBAL_CTRL.EN(bit0)=1`（RMW 保留 `MICRO_SEC_VAL[17:8]`）；`EN=0` 才能访问 INST/CNTXT，`EN=1` 后读 context 得到的是门控后的伪数据，判定运行态应读 `PC_STS(0x5c)` / `PROFILING_STS(0xb0)` **[已确认]**（`XRDP_RNR_REGS_AG.c:34-49,131-155`、`CTX:56-80`）。
4. 6858 每个 BBH core 窗口 0x4000，TX/RX 分离（`0x82d00000+0x4000*i` / `0x82d02000+0x4000*i`），无 6856 的窗口内 `+0x800/+0xc00` host ring：host ring 是 DDR 描述符环，由 RNR 线程表描述 **[已确认]**（`MAP:61-95`、`TXA:9-13`、`RDDRX:69-120`）。
5. Stage2 单核最小方案：只加载 Core0（`0x82200000/0x82210000/0x82218000`），用自写 host-bridge 微码在 Core0 RNR_MEM 自建 RX/TX 环表；**不要启用 core1/core2**，也不要跑 stock `RNR_LAST=2` → 16 核循环 **[推断]**。
6. RNR 中断出口是 `UBUS_SLV` 的 ITR/ISR/IEM（`0x82d2a000+0x80/0x84/0x88/0x8c`），GIC_SPI 160+ring_id（base 160） **[已确认]**（`XRDP_AG.h:16859-16868`、`DTS:315-350`、`P3`/`CTX`）。
7. FPM 池须在 DT 加 `memory-region`（现有 `dt_reserved_fpm_pool` 0x1e000000/32MiB 可用，但未在以太网节点引用、也未 `no-map`）；FPM 池初始化按 6856 参考顺序（XON_XOFF→INIT_MEM→POOL1_EN→INTR_STS/MSK）可复用 **[已确认]**（`D56:5761-5845`、`DTS:69-108`）。
8. Stage1 快照可判读：M7/M3 在 6858 实读 `rnr[0..4] gctl=0x01ffe701`（EN bit0=1）、`int_ctrl/int_mask/gen_cfg=0`、`wake` 各核 0/3/6/4/0、`idle` rnr0..3=0xffffff，`pc` low13 停在 1（idle 噪声）**[已确认]**（`port/xrdp/analysis/qm-cm-analysis.md:24,142`、`rnr-context.md:52`、`t13-d94-e5c-decode.md:316`）；说明 6858 上电后多核可能已被 enable，Stage2 必须逐核读 `GLOBAL_CTRL` 并先清 EN 再加载。

## 1. RNR Core0 上电 / 时钟 / 复位 / 启动精确序列

### 1.1 地址（core0 与全局）
- XRDP 窗口 `0x82000000`，size `0xe51000` **[已确认]**（`MAP:69`；`S1:76-82` 用 xrdp 基址 + 偏移）。
- Core0：`RNR_MEM=0x82200000`、`RNR_INST=0x82210000`、`RNR_CNTXT=0x82218000`、`RNR_REGS=0x82280000`；Quad0 `RNR_QUAD=0x82288000` **[已确认]**（`MAP:18-22`、`XRDP_RNR_MEM_AG.c:144-162` 等）。
- 16 核公式（`q=0..3, c=0..3`）：MEM/INST/CNTXT `0x82200000 + q*0x100000 + c*0x20000 (+0x10000/+0x18000)`；REGS `0x82280000 + q*0x100000 + c*0x1000`；QUAD `0x82288000 + q*0x100000` **[已确认]**（`XRDP_RNR_*_AG.c` 地址数组）。
- 大小：RNR_MEM 每核 `0x4000`（2×(0x7ff+1)×4）、INST `0x8000`（8192 words）、CNTXT `0x800`（16×0x80） **[已确认]**（`AG:15700,15710,15715`）。

### 1.2 电源/时钟/复位（BPCM，不可绕过）
1. **BPCM 布局**（PMB Adapter，`P3:101-115`）：`CAPABILITIES=1`，`SR_CONTROL=10`，`ZONE(i)=16+i*4`，`MAX_ZONES=16`；zone ctl 位：`DPG_CTL_EN=bit8`、`PWR_DN_REQ=bit9`、`PWR_UP_REQ=bit10`、`MEM_PWR_CTL_EN=bit11`、`BLK_RESET_ASSERT=bit12`、`PWR_OFF_STATE=bit25`、`PWR_ON_STATE=bit26` **[已确认]**。
2. **上电对象** `PMB_ADDR_XRDP, PMB_ADDR_XRDP_QM, PMB_ADDR_XRDP_RC_QUAD0..3` **[已确认]**（`P3:1229-1236`）。
3. **每设备**：读 CAPABILITIES→zones；对每个 zone，若 `PWR_ON_STATE` 未置则写 `DPG_CTL_EN|PWR_UP_REQ|MEM_PWR_CTL_EN|BLK_RESET_ASSERT`，再轮询 `PWR_ON_STATE` **[已确认]**（`P3:1620-1692`）。
4. **软复位**：`SR_CONTROL` 读后写 `reg & 0xffffff00`（清低 8 位），轮询 10×10ms 读回相等；再写 `0xffffffff` 释放，轮询 100×10ms 读回相等 **[已确认]**（`P3:112-115,1694-1758`）。
5. **UBUS token credit**：`MST_PORT_NODE_RQ0..3` 各 `ubus_master_set_token_credits(node, 20, 1)` **[已确认]**（`P3:1796-1805`）。
6. **时钟门控**（可选，建议 Stage2 明确写 bypass）：`BBH_RX+0x78`、`BBH_TX+0xb8`、`QM+0x500`、`DSPTCHR+0x0c`、`PSRAM+0x8000c`、`RNR_QUAD+0x570`（`POWRSAVE_CONFIG`，`TIME_COUNTER[7:0]`、`ENABLE_POWERSAVE_CORE_0..3[11:8]`）；stock 值 `auto_gate=0, timer=0xc8`，写值 `bypass bit0=1`、`timer=0xc8`（BBH/QM/DIS/PSRAM）或 `time=0xc8, powersave_core=0`（RNR） **[已确认]**（`CTG:15-60`、`AG:5108-5134`、`RNRD:654-677`）。注意 PON 的 BBH 物理窗口在 `0x80170000/0x80172000`，`BBH_*_ADDRS[8]` 未 remap 时不要跑 9 项循环 **[已确认]**（`CTG:80-130`）。

### 1.3 启动（Core0）
顺序（建议严格串行，插入 `wmb()`/`readl` 回读）：
1. `GLOBAL_CTRL(0x00)` 读后清 bit0（确保 halted） **[已确认]**（`D56:621-624` 同法）。
2. `RNR_MEM` 清零 0x4000、`RNR_CNTXT` 清零 0x800（16 线程×0x80） **[已确认]**（`RNRD:118-137`、`RDDI` 相关）。
3. `RNR_INST` 先填 `RNR_NOP_OPCODE=0xFC000000` 8192 words，再写微码非 NOP words（或先写全部 words） **[已确认]**（`RNRD:138-193`、`D56:660-666`；`RNRD:47` `RNR_NOP_OPCODE=0xFC000000`）。
4. 写 `RNR_CNTXT` 线程镜像（见 §2）。
5. 按需写 `RNR_REGS`：`DDR_CFG(0x40)`/`PSRAM_CFG(0x44)`（`DMA_BASE[19:0]` 为地址>>20、`DMA_BUF_SIZE[22:20]`、`DMA_STATIC_OFFSET[31:24]`；`PSRAM_CFG=0x826` 示例）、`SCH_CFG(0x4c)`、`GEN_CFG(0x30)` **[已确认]**（`D56:657-658`；`AG:15723-15802`；`RNRD:55-72`）。
6. **唤醒/门铃**：`CPU_WAKEUP(0x04).THREAD_NUM[3:0]` = CPU 要调用的线程号（字段原文 `"The thread number to be invoked by the CPU"`，位宽 4 bit）**[已确认]**（`XRDP_RNR_REGS_AG.c:130-146`）；写该寄存器是否立即触发线程唤醒 **[推断]**（`qm-cm-analysis.md:142` 仅确认读回值是线程号，不证明调度）。
7. `GLOBAL_CTRL(0x00)` RMW 置 bit0（保留 `MICRO_SEC_VAL` 等其余位）；`ag_drv_rnr_regs_rnr_enable_set` 即此 RMW **[已确认]**（`xrdp_drv_rnr_regs_ag.c:131-155`）。
8. 判定运行态：读 `GLOBAL_CTRL` bit0=1；读 `PC_STS(0x5c)`：`CURRENT_PC_ADDR[12:0]`、`PC_RET[28:16]`；读 `PROFILING_STS(0xb0)`：`IDLE_NO_ACTIVE_TASK(bit13)`、`CURR_THREAD_NUM[17:14]`、`PROFILING_ACTIVE(bit18)`；可选 `STALL_CNT1/2(0xc0/0xc4)`、`IDLE_CNT1(0xc8)` **[已确认]**（`AG` 字段定义；`S1:499-508` 快照覆盖 0x0-0x60，含 PC_STS）。
9. **ITR/门铃**：RNR 微码到 `UBUS_SLV` 写 `ITR`（`0x82d2a08c`）相应 bit；`INT_CTRL(0x08)`、`INT_MASK(0x0c)` 在 6858 标 UNUSED，主机侧看 `UBUS_SLV` `ISR(0x80)/ISM(0x84)/IER(0x88)/ITR(0x8c)` **[已确认]**（`XRDP_AG.h:16859-16868`；`AG` 中 INT_CTRL 注释 UNUSED）。
10. **只启用 Core0**：全程只写 `RNR_REGS[0]`；不写 `RNR_QUAD+0x570` 的 `ENABLE_POWERSAVE_CORE_1..3`；不跑 `for (idx=0; idx<=RNR_LAST; idx++) rnr_enable_set`（stock `RNR_LAST=2`，`DPI:105`）；不要创建 image1/image2 表到 core1/2 RNR_MEM；不要 enable core1/2 的中断位 **[推断]**。注意 6856 驱动 `bcm6856_xrdp_load_rnr_fw_name` 会写 `RNR_MEM[0][0x64]=1`（门铃/标志），Core0 RNR_MEM 属自写微码，可自行定义 **[已确认]**（`D56:816-820`）。

## 2. Context 结构（0x80 stride，带洞）与微码汇编器改动

### 2.1 6858 布局
- Core0 `RNR_CNTXT=0x82218000`；16 线程 × 32 words × 4B = 0x800；线程 stride `0x80`，`thread N = base + N*0x80` **[已确认]**（`CTX:1-80`、`XRDP_RNR_CNTXT_AG.c:93-111`）。
- 上下文 word→寄存器映射（`CTX`）：word0=R8、word1=R9、word2=R10、**word3=hole**、word4=R11、word5=R12、word6=R13、**word7=hole**、word8=R14、word9=R15、word10=R16、**word11=hole**、word12=R17…（每 4 word 的第 4 个为 hole；R0..R7 不在 context 镜像） **[已确认]**（`rdp_platform.c:106`、`RNRD:238-253` 写 context 时跳过 `(i&3)==3`、`CTX`）。
- 示例（stock，pre-enable 实读，逻辑值）：t13 = R11 `0x13f01480`（PD_FIFO 0x1480 | credit 0x13f0<<16）、R14 `0x13d00400`（scratch 0x0400 | psram_next 0x13d0<<16）、R16 `0x0d940000`（image1|wakeup 0xD94<<16）；t14 = R11 `0x000016c0`、R12 `0xd9`、R16 `0x0d5c0000` **[已确认]**（`CTX:34-56`、`RDDI:566-579`）。
- 端序：`MWRITE_32` 做 `swap4bytes`，设备存大端表示，LE `readl` 得 `swab32(logical)`；写 context 必须按 `BE32(logical)` 写 **[已确认]**（`CTX:20-40`）。
- **带洞规避**：只写 `(word & 3) != 3` 的 word；初始化后不要整段 memset 覆盖 hole **[推断]**（`RNRD:238-253`）。

### 2.2 与 6856 0x60 布局差异
| 项 | 6856（`UC`） | 6858 |
|---|---|---|
| stride / 核大小 | 0x60（16 线程；`UC` 用 `thr*0x60`，未处理 hole）**[已确认]**（`UC:1-40`） | 0x80，带 hole，每核 0x800 **[已确认]**（`CTX`） |
| context 基址 | `0x82c18000`（core0）**[已确认]**（`UC`） | `0x82218000`（core0）**[已确认]**（`MAP`） |
| 寄存器映射 | `thr*0x60 + (reg-8)*4`（R8..R23 连续）**[已确认]**（`UC`） | R8..R31 但每 4 word 有 hole，R17 后仍带洞；word 索引见 `CTX`（如 R8=w0,R9=w1,R10=w2,R11=w4,R12=w5,R13=w6,R14=w8,R15=w9,R16=w10,R17=w12）**[已确认]**（`CTX`） |
| 上下文大小 | 0x60*16=0x600（6856） | 0x80*16=0x800，每核清零 `0x800` **[已确认]**（`RNRD:121-136`） |

### 2.3 微码汇编器改动
`ASM` 输入为**大端 32-bit 字**序列，输出 C 数组（默认 `bcm6856_rnr_worker_fw`）或 `--symbol`；`NOP=0xFC000000`，`MAX_WORDS=8192`；支持 `--le-mmio`（ARM64 writel 用 LE，即把输出字做字节序处理） **[已确认]**（`ASM` 参数与常量；`rnr-test` README 已用 `--le-mmio`）。
需要改点：
1. 输出符号/文件名改 6858（如 `bcm6858_rnr_host_fw`），避免与 6856 混用 **[推断]**。
2. 现有 `UC` 的入口地址（向量 `0x055`/`0x0c2`）、`RNR_BB_ID`、`ITR` 地址（6856 `0x82d9808c`）全部是 6856 常量；6858 必须参数化：ITR 改为 `0x82d2a08c`（`UBUS_SLV+0x8c`），GIC 改为 SPI 160+ring **[已确认]**（`CTX`/`AG:16859-16868`）。
3. `UC` 使用 `RNR_MEM[0x100]`/`[0x104]`/`[0x10c]`/`[0x110]`/`[0x64..0x7f]` 作为自定全局区（ITR 标志、TX_RING_MODE、ring 偏移、r1..r7）；6858 Core0 RNR_MEM 0x4000 足够，可直接沿用同一偏移约定（自写微码自己读写） **[推断]**。
4. context 初始化代码（汇编器无 context 生成功能；C 侧生成 16×0x80 镜像）：需按 6858 带洞布局写线程镜像；若移植 `UC` 的 `t0/t1` 初始寄存器，按 `CTX` 的 word 索引换算，不要照搬 `0x60` 公式 **[已确认]**（`CTX`、`UC`）。
5. `BB` 号/队列号在 6858 语义不同（§3），`UC` 里与 6856 QM 队列号绑定的常量必须重查 6858 `QM_QUEUE_*` 与 image 线程 **[已确认]**（`RDDA:7755-7775`）。

## 3. BBH TX/RX 6858 host ring 模型

### 3.1 BBH 窗口寄存器（per-core）
- 地址：TX `0x82d00000+0x4000*i`（8 项，PON `0x80170000`）；RX `0x82d02000+0x4000*i`（8 项，PON `0x80172000`） **[已确认]**（`XRDP_BBH_TX_AG.c:6419-6435`、`XRDP_BBH_RX_AG.c:6343-6359`；`MAP`）。
- **BBH_TX 每核窗口精确偏移** **[已确认]**（`AG:17699-17872`）：
  - `+0x00` `MACTYPE`(`MACTYPE[2:0]`)；`+0x04` `BBCFG_1_TX`(`DMASRC[5:0]`, `SDMASRC[13:8]`, `SBPMSRC[21:16]`)；`+0x08` `BBCFG_2_TX`(`PDRNR0SRC[5:0]`, `PDRNR1SRC[13:8]`, `STSRNRSRC[21:16]`)；`+0x0c` `DDRCFG_TX`(`BUFSIZE[2:0]`, `BYTERESUL bit3`, `DDRTXOFFSET[12:4]`, `HNSIZE0[22:16]`)；`+0x10` `RNRCFG_1`(`TCONTADDR[15:0]`, `SKBADDR[31:16]`)；`+0x18` `RNRCFG_2`(`PTRADDR[15:0]`, `TASK[19:16]`)；`+0x20` `DMACFG_TX`(`DESCBASE[5:0]`, `DESCSIZE[11:6]`, `MAXREQ[21:16]`)；`+0x24` `SDMACFG_TX`；`+0x28` `SBPMCFG`；`+0x2c/0x34` `DDRTMBASEL/H`；`+0x3c` `DFIFOCTRL`(`PSRAMSIZE[9:0]`, `DDRSIZE[19:10]`, `PSRAMBASE[29:20]`)；`+0x40` `ARB_CFG`；`+0x44` `BBROUTE`(`ROUTE[9:0]`, `DEST[15:10]`, `EN bit16`)；`+0x48` `Q2RNR`(`Q0 bit0`, `Q1 bit1`)；`+0xb0` `TXRSTCMD`；`+0xb4` `DBGSEL`；`+0xb8` `CLK_GATE_CNTRL`。
  - **WAN 配置**（`AG:17763-17818`）：`PDBASE 0x100`、`PDSIZE 0x150`、`PDWKUPH 0x200`、`PD_BYTE_TH 0x250`、`PD_BYTE_TH_EN 0x300`、`PDEMPTY 0x304`、`STSRNRCFG_1 0x310`、`STSRNRCFG_2 0x320`、`MSGRNRCFG_1 0x330`、`MSGRNRCFG_2 0x340`、`EPNCFG 0x350`、`FLOW2PORT 0x354`、`TS 0x358`。
  - **LAN 配置**（`AG:17818-17845`；即 `S1:492-493` 快照区间）：`PDBASE 0x400`（`FIFOBASE0[8:0]`, `FIFOBASE1[24:16]`，队列 0/1 的 PD FIFO 基址）、`PDSIZE 0x450`（`FIFOSIZE0[8:0]`, `FIFOSIZE1[24:16]`）、`PDWKUPH 0x500`、`PD_BYTE_TH 0x550`、`PD_BYTE_TH_EN 0x600`、`PDEMPTY 0x604`（`EMPTY[7:0]`）、`TXTHRESH 0x608`、`EEE 0x60c`、`TS 0x610`。`FIFOBASE/FIFOSIZE` 单位推断为 8 字节/条目（与 QM 的 `>>3` 一致）[推断]。
  - **调试计数器**：`0x700 SRAMPD`、`0x704 DDRPD`、`0x708 PDDROP`、`0x710 STSCNT`、`0x714 STSDROP`、`0x718 MSGCNT`、`0x71c MSGDROP`、`0x720 GETNEXTNULL`、`0x724 FLUSHPKTS`、`0x728 LENERR`（`AG:17845-17872`）。
- **BBH_RX 每核窗口精确偏移** **[已确认]**（`AG:17904-17994`）：`0x00 BBCFG`(`SDMABBID[5:0]`, `DISPBBID[13:8]`, `SBPMBBID[21:16]`)、`0x04 DISPVIQ`(`NORMALVIQ[4:0]`, `EXCLVIQ[12:8]`)、`0x08/0x0c PATTERNDATALSB/MSB`、`0x10/0x14 PATTERNMASKLSB/MSB`、`0x18 EXCLQCFG`、`0x1c SDMAADDR`、`0x20 SDMACFG`、`0x24 MINPKT0`、`0x28 MAXPKT0`、`0x2c MAXPKT1`、`0x30 SOPOFFSET`、`0x34 FLOWCTRL`、`0x38 CRCOMITDIS`、`0x3c ENABLE`（`PKTEN bit0`, `SBPMEN bit1`；`DPI:2320-2323` `bbh_rx_general_configuration_enable_set(idx,1,1)` 即置两位）、`0x40 G9991EN`、`0x44 PERFLOWTH`、`0x48 PERFLOWSETS`、`0x50-0x5c MIN/MAXPKTSEL0/1`、`0x60 MACMODE`、`0x64 SBPMCFG`、`0x68 RXRSTRST`、`0x6c RXDBGSEL`、`0x70 BBHRX_RADDR_DECODER`、`0x74 NONETH`、`0x78 CLK_GATE_CNTRL`。
- Stage1 快照覆盖对照：`S1:490-493` 的 `BBH_TX 0x000-0x060` = 公共配置；`0x400-0x50c` = LAN PDBASE/PDSIZE/PDWKUPH；`0x600-0x618` = PD_BYTE_TH_EN/PDEMPTY/TXTHRESH/EEE/TS；`BBH_RX 0x000-0x060` = 通用配置（含 ENABLE/FLOWCTRL/SBPMCFG），`+0x78` = 门控 **[已确认]**。
- BBH_TX 关键字段含义：`RNRCFG_1.TCONTADDR` 与 `RNRCFG_2.PTRADDR/TASK` 指向 RNR 表（`DPI:1013` `tcont_addr = IMAGE_0_DS_TM_BBH_TX_QUEUE_ID_TABLE_ADDRESS >> 3 = 0x2aa8>>3`，即 8B 单位）；`Q2RNR` 选择两个 BBH TX 队列各自唤醒的 RNR 队列/线程；`BBROUTE.dest` 对应 §3.2 的 BBH queue index（0..7 → 40/34/36/38/32/42/44/52）；`DFIFOCTRL` 配置 PSRAM/DDR 缓冲 **[已确认]**（字段定义；dest 映射见 `rdd_scheduling.c:42-109`）。
- **6858 无 6856 的窗口内 host ring**：6856 把 RX ring 放 `0x82c00800`、TX ring 放 `0x82c00c00` 或 legacy `0x82c00050/0xdc`；6858 BBH 内 0x800/0xc00 无 AG/源码证据，host ring 必须放 DDR 并由 RNR 线程表描述 **[已确认]**（`MAP:61-95`、`TXA:9-13`、`cfe-ref.md:114-116`）。
- Stage1 快照判读：`BBH_TX core0` 的 0x0-0x60、0x400-0x50c、0x600-0x618 与 `BBH_RX core0` 0x0-0x60、0x78 是只读快照；应检查 `config` 的 enable 位、`BBROUTE.dest`（=BBH queue index，见下）、`DFIFOCTRL.PSRAM/DDR` 尺寸是否被 stock 配置过 **[推断]**。

### 3.2 TX egress 队列 / PD 映射（host→wire）
- 6858 TX 路径：host 写 `QM_PDFIFO_PTR`/indirect PD → QM `CPU_TX_EGRESS` 队列 **q257**（`QM_QUEUE_CPU_TX_EGRESS=257`）→ BBH_TX → LPORT/XLMAC **[已确认]**（`RDDA:7755-7775`、`TXA:9-13`）。
- QM group4（`DPI:2166-2176`）：`start=end=257`，`pd_fifo_base = IMAGE_2_CPU_TX_EGRESS_PD_FIFO_TABLE_ADDRESS>>3 = 0x2480>>3 = 0x490`，`upd_fifo_base = 0x23c0>>3 = 0x478`，`rnr_task = IMAGE_2_CPU_IF_2_CPU_TX_UPDATE_FIFO_EGRESS_THREAD_NUMBER = 0`，`rnr_bb_id = get_runner_idx(cpu_tx_runner_image) = 2`，`rnr_enable=1`；group5(258) 同型 task=1 **[已确认]**（`DPI:2166-2176`、`RDDA:7821-7840`）。
- image_2 线程号：0=CPU_TX_UPDATE_FIFO_EGRESS、1=INGRESS、2=CPU_RECYCLE、3=CPU_TX_EGRESS、4=INGRESS **[已确认]**（`RDDA:7821-7840`）。即 stock TX 走 core2 的 image2；Stage2 若要自写 Core0 方案，需自己在 Core0 RNR_MEM 复制等价表（`0x2480/0x23c0/0x21f0` 布局）并在 Core0 微码响应 QM 通知 **[推断]**。
- DS 调度器→BBH queue 映射：`BBH_QUEUE_TABLE[0..7].bb_destination = {40,34,36,38,32,42,44,52}`（按 bbh_id 0..7）；`port0 → entry0 → 40`，`BB_ID_TX_XLMAC1_0_RGMII=40`；`BB_ID_DISPATCHER_REORDER=18`、`BB_ID_FPM=23`、`BB_ID_SBPM=48` **[已确认]**（`rdd_scheduling.c:42-109`、`rdd_basic_scheduler.c:45-100`、`RDDA:8897-8927`）。
- 6858 与 6856 的 TX 差异：6856 单 BBH 窗口 + 8 核；6858 8 组 per-core BBH + 16 核 4 quad，且 6858 stock 用 QM/DS 间接 FIFO（`0x2480/0x23c0`）+ BBH queue table，不是 6856 直接写 host ring 模式 **[已确认]**（`MAP:61-95`、`TXA:53-61`）。
- PD 门铃观察：`QM_PD_INDIRECT_CTRL[0]` 若读到 `0x01010101` → 解码 `queue_num=257, cmd=1, done=1, error=0`；`QM_PDFIFO_PTR` 偏移 `0x6000 + q*4` **[已确认]**（`xrdp_drv_qm_ag.c:2807-2830`、`TXA:111-124`）。

### 3.3 RX 队列 → host ring / CPU 队列号
- 6858 RX 全链路（stock）：LPORT/XLMAC → XLIF → BBH_RX → Runner（image1，core...）→ `reason_to_tc` → `TC_TO_CPU_RXQ` → CPU RXQ0 → data ring0 → RNR ISR bit0 → GIC SPI160 → virq（Linux 侧 `irq = 160 + ring_id`） **[已确认]**（`MAP` M3 链路；`DTS:315-350` `GIC_SPI 160`）。
- CPU RX 队列：`QM_QUEUE_CPU_RX=256`，`CPU_RX_COPY_NORMAL=268`、`EXCLUSIVE=267`，`CPU_TX_INGRESS=258`，`DROP=259` **[已确认]**（`RDDA:7755-7775`）。
- 6856 参考：q268→ring0 的对应关系在 6858 同样由 `rdpa_cpu_ex.c` 的 `rxq_to_rdd_rxq` 映射完成：`rdd_rxq_map_alloc` 把首个 CPU RX queue 映射到首个空闲 RDD ring（通常 ring 0），`rdd_ring_init(ring_id=rdd_rxq_idx, ...)` 在 Core0 RNR_MEM `0x3000` 写 ring descriptor 表项；注意 6858 image1 表在 core1 RNR_MEM（`0x82220000+0x3000`），若只启用 Core0 必须在 `0x82203000` 自建或改由 Core0 微码直接轮询 **[已确认]**（`rdd_cpu_ex.c:214-227,2207-2211`、`rdapa_cpu.c:745-816`、`RDDRX:69-120`）。
- Host RX ring descriptor（`RDD_CPU_RING_DESCRIPTOR_DTS`, 16B BE，写于 image1 RNR_MEM `0x3000` + ring_id*16）字段：`NUMBER_OF_ENTRIES`(byte0,11b)、`INTERRUPT_ID`(byte2..3)、`SIZE_OF_ENTRY`(byte3 bits3..7)、`DROP_COUNTER`(byte4..5)、`WRITE_IDX`(byte6..7)、`BASE_ADDR_LOW`(byte8..11)、`READ_IDX`(byte12..13)、`LOW_PRIORITY_THRESHOLD`(byte14)、`BASE_ADDR_HIGH`(byte15) **[已确认]**（`RDDA:3404-3467`、`RDDRX:69-120`）。
- RX 数据描述符（16B BE，`RDD_CPU_RX_DESCRIPTOR_DTS`）：W0 `host_buffer_data_ptr_low`（或 `fpm_idx:18`）；W1 `host_buffer_data_ptr_hi:8`、`abs:1`、`plen:14`、`is_chksum_verified:1`；W2 `is_src_lan:1`、`color:1`、`vport:5`、`wan_flow_id:12`（或 `ssid:4`）；W3 `data_offset:7`、`reason:6`、`is_exception:1`、`is_rx_offload:1`、`is_ucast:1`、`mcast_tx_prio:3`、`dst_ssid_vector/equeue` **[已确认]**（`RDDA:13504-13596`）。偏移细节见 `RDDA:13598-13696`：`host_buffer_data_ptr_hi`@byte4、`abs`@byte5 bit0、`plen`@byte6..7 shift2、`is_chksum_verified`@byte7 bit1、`is_src_lan`@byte8 bit7、`color`@byte8 bit6、`vport`@byte8 shift1、`wan_flow_id`@byte8..11 shift13、`ssid`@byte8..9 shift5、`data_offset`@byte10..11 shift6、`reason`@byte11 bits0..5 **[已确认]**。
- TX 描述符（16B BE，`RDD_CPU_TX_DESCRIPTOR_DTS`）：W0 `valid:1`、`first_level_q:9`、`abs_data1:22`；W1 `abs_data0:18`、`packet_length:14`；W2 `drop:1`、`flag_1588:1`、`color:1`、`do_not_recycle:1`、`reserved1:1`、`lan:1`、`wan_flow_source_port:8`、`bn1_or_abs2_or_1588:18`（其中 `ssid:4`/`fpm_fallback`/`sbpm_copy`/`bn1:12`）；W3 `agg_pd:1`、`target_mem_0:1`、`abs:1`、`payload_offset_or_abs_1:11`、`buffer_number_0_or_abs_0:18` **[已确认]**（`RDDA:10685-10770`、`rdd_cpu_tx.h:84-118`）。
- 6856 对照（`UC` 的设计仍可复用思路）：RX ring 64×16B 在 `0x82c00800`，RX 描述符 W0..W3 大端；TX ring `0x82c00c00`（64×16B）或 legacy `0x82c00050/0xdc`；BB_ID 取值见 `UC` 常量（6858 需用 `RDDA:8897-8927` 重查）**[已确认]**（`UC`、`RDDA:8897-8927`）。

### 3.4 Stage1 快照寄存器判读
- `S1:488-523` 只读打印：`SNAP BBH_TX+0x...`、`SNAP BBH_RX+0x...`、`SNAP RNR_REGS+0x...`（0x0-0x60 覆盖 `GLOBAL_CTRL/CPU_WAKEUP/INT_CTRL/INT_MASK/GEN_CFG/CAM_CFG/DDR_CFG/PSRAM_CFG/RAMRD_RANGE/SCH_CFG/BKPT_*/PC_STS`）、`SNAP CNTXT_CORE0`（t0..t3 各 8 words）、`SNAP SBPM`（0x0-0x40）、`SNAP ITR`、`SNAP QM`（0x0-0x1c）、`SNAP FPM`（0x0-0x1c）**[已确认]**。
- 既有 6858 运行态实测（M3/M7，作 Stage1 快照对照）**[已确认]**（`qm-cm-analysis.md:24,142`、`rnr-context.md:52`、`t13-d94-e5c-decode.md:316`）：`RNR[0..4].GLOBAL_CTRL=0x01ffe701`（bit0=1，DMA_ILLEGAL bit1=0）；`CPU_WAKEUP`: rnr0=0, rnr1=3, rnr2=6, rnr3=4, rnr4=0；`INT_CTRL/INT_MASK/GEN_CFG=0`；`IDLE`(0xc8?) rnr0..3=0xffffff、rnr4=0；所有核 `PC_STS` low13 显示变化（idle 噪声）；QUAD0 `psram_base = 0x826000/0x827000/0x828000/0x829000`（mask 0xfffff000），`ddr_base = 0x000000/0x010000`（mask 0xff800000），`powersave enable_core=0/0/0/0`，`DMA_ARB_CFG` congest=2。另 pre-enable 时 `pc_sts=0x00000001`、`wake=4`（`rnr-context.md:52`）。
- 判读要点：`GLOBAL_CTRL` bit0 是否 1（stock 曾运行则 1）；`PC_STS.CURRENT_PC` 是否停在合法 INST 范围（0..8191）；`DDR_CFG/PSRAM_CFG.DMA_BASE` 是否指向 0x1e0/0x826；`RNR_REGS[0]` 的 `CPU_WAKEUP` 是否被写过；`SBPM INIT_FREE_LIST.RDY`（bit31）与 `BSY`（bit30）；`FPM CTL.POOL1_EN`（bit16）；`BBH_TX` 窗口 `0x400` 区（`PDBASE`）是否清零；`ITR` 是否为 1（stock 未清） **[推断]**（`AG` 字段、`S1`）。

## 4. FPM / SBPM / QM / PSRAM 初始化

### 4.1 基址与窗口
- `FPM=0x82a00000`、`SBPM=0x82d2c000`、`SBPM 缓冲=0x82600000/2MiB`、`QM=0x82100000`、`PSRAM 块=0x82600000`（4 quad 依次 `0x82600000/0x82700000/0x82800000/0x82900000`，stock QUAD0 实测；寄存器镜像 `+0x80000`，`PSRAM+0x8000c` 时钟门控）、`DSPTCHR=0x82d20000`、`UBUS_SLV=0x82d2a000`、`LPORT=0x80138000/0x6000`、`LPORT_MDIO 真址=0x8013d400`（Stage1 用了 `0x8013c000`，Stage1.5 需纠正）**[已确认]**（`MAP:69-79`、`CTG:80-130`、`docs/plans/M9-stage3-lport-mac-design.md`）。
- `rdp_ddr_pkt_base`：DTS `dt_reserved_fpm_pool` `0x1e000000/32MiB`；`TOTAL_FPM_TOKENS=(64*1024)-1`，`FPM_MIN_POOL_SIZE` 32MiB、2MiB 对齐 **[已确认]**（`DTS:69-108`、`D56:5761-5790`、`rdp_drv_fpm.h:47-54`）。

### 4.2 FPM 初始化（Stage2 移植）
参考 6856 驱动 `bcm6856_fpm_init`（`D56:5761-5845`）与 6858 AG：
1. DT `memory-region` 取 reserved_mem，校验 `size>=32MiB && (base & 0x1fffff)==0`，`devm_memremap(..., MEMREMAP_WC)` 映射池；`devm_ioremap(0x82a00000, ...)` 映射 FPM MMIO **[已确认]**。
2. 若 `FPM_CTL.POOL1_EN(bit16)` 未置：写 `FPM_XON_XOFF(0xc0) = (0x21b8<<16)|0x1f81`；`FPM_CTL |= INIT_MEM(bit4)`；50000×10µs 轮询 `INIT_MEM` 清 0；`FPM_CTL |= POOL1_EN`；`FPM_INTR_STS(0x14)=0x7fff`；`FPM_INTR_MSK(0x10)=0`；`wmb()` **[已确认]**。
3. 读 `FPM_STAT2(0x54) & 0x3ffff >= 1024` 才允许 FPM host TX，否则保留 SBPM 路径 **[已确认]**。
4. 配置 FPM 池：`ag_drv_fpm_pool_cfg_set` 写 `POOL1_CFG1(0x40).FPM_BUF_SIZE[26:24]`、`POOL1_CFG2(0x44).POOL_BASE_ADDRESS`（`base>>2`）、`POOL1_CFG3(0x48).POOL_BASE_ADDRESS_POOL2`；`TOTAL_FPM_TOKENS` 不能超过池大小/`fpm_buf_size`（非 jumbo 池≥32MiB 可选 256/512/1K/2K）**[已确认]**（`xrdp_drv_fpm_ag.c:400-428`、`rdp_system_hw_cfg.c` 校验）。
5. 6858 还需把 BBH_TX 的 DDR 包缓冲基址指向该池：对应 6856 的 `DDR_CFG`/`DDRTMBASEL0/1`/`DDRTMBASEH0` 写法（`D56:5838-5850`），6858 上为 `BBH_TX+DDRCFG_TX(0x0c)`（`BUFSIZE[2:0]` 选 512B 等）、`DDRTMBASEL(0x2c)`/`DDRTMBASEH(0x34)`，以及 `DFIFOCTRL(0x3c)` 的 `DDRSIZE/DDRBASE` 和 RNR `DDR_CFG(0x40).DMA_BASE`；同时 QM `fpm_base` 必须等于池基址/256。具体组合以实机读回 stock 值为准 **[推断]**（`AG:17699-17872`、`DPI:1912+`、`D56:5838-5850`）。
6. 顺序建议（内核态）：BPCM 上电/复位 → 时钟门控 bypass → map FPM/SBPM/QM/PSRAM/BBH/RNR → `sbpm_init`（`INIT_FREE_LIST` = base 0/offset 0xfff/0/0，等 `RDY`；`SBPM_THR_UG0/UG1` 阈值）→ `fpm_init`（上述 1-5）→ `qm_init`（`QM_ENABLE_CTRL`、`QM.FPM_BASE_ADDR`、`FPM_CONTROL`、`qm_enable_ctrl_set`）→ RNR Core0 加载 → 开中断 **[推断]**（`DPI:641-795,1920+`、`RDDRX:53-130`）。
7. **no-map / DT**：当前 `dt_reserved_fpm_pool` 无 `no-map` 且 `ethernet@82000000` 无 `memory-region` 属性；Stage2 需在 DTS 给以太网节点加 `memory-region = <&dt_reserved_fpm_pool>`，并建议给 pool 加 `no-map`（防止内核把 FPM DMA 池当普通内存分配）**[已确认]**（`DTS:69-108,315-350`；`D56:5761-5790` 依赖 `memory-region`）**[推断]**（`no-map` 副作用需实机验证）。

### 4.3 SBPM/QM/PSRAM 要点与 6856 差异
- SBPM：`INIT_FREE_LIST(0x0)`: `INIT_BASE_ADDR[13:0]`、`INIT_OFFSET[27:14]`、`BSY bit30`、`RDY bit31`；`SBPM_THR_UG0_TRSH`/`UG1` 阈值；stock 用 `SBPM_BASE_ADDRESS=0, SBPM_INIT_OFFSET=0xfff` **[已确认]**（`DPI:761-795`、`rdp_platform.h:53-54`）。6856 驱动 host TX 也走 SBPM 保底（无 FPM 时）。
- QM：`QM_GLOBAL_CFG.QM_ENABLE_CTRL 0x0`；`QM.FPM_BASE_ADDR 0x30`、`FPM_CONTROL 0xc`；`QM.PDFIFO_PTR 0x6000+q*4`；6858 qm_init 中 `fpm_base=(addr_hi<<24)|(addr_lo>>8)`（256B 精度）**[已确认]**（`DPI:1920+`、`xrdp_drv_qm_ag.c:2807-2830`）。
- PSRAM：块基址 `0x82600000`（quad0..3 = 0x82600000/0x82700000/0x82800000/0x82900000，`QUAD0+0x504..0x510`），stock `PSRAM_CFG=0x826`（`DMA_BASE = 0x82600000>>20`，`rnr_idx/4` 选 quad 基址，`RNRD:55-72`）；`dxp` 需 `DMA_BUF_SIZE`；6858 stock `RNRD:55-72` 按 `dma_base + (rnr_idx/4)` 配 PSRAM **[已确认]**（`D56:657-658`、`CTX`、`RNRD`）。
- `dt_reserved_rnr_tbls`（0x1dc00000/8MiB）是 RDD 表区（`rnr_tbls`），Stage2 自写微码可在 Core0 RNR_MEM 内建表，不必动 DDR 表区；若走 stock RDD 表路径则需映射该区 **[推断]**（`DTS:69-108`、`RDDI`）。

## 5. 中断

- **GIC SPI**：`GIC_SPI 160..191` = XRDP queue 0..31；`rdpa_cpu.c` 用 `platform_get_irq` 取得 base（160），`rdd_ring_init(..., irq)` 中 `irq` 是相对 ring 号，`irq = base + ring_id`（6856 参考 `irq < 16`，`bcm6856_xrdp_main.c` 用 `irq = 160 + ring`）**[已确认]**（`DTS:315-350`、`rdd_cpu_ex.c`、`UC`）。`INTERRUPT_ID_XRDP_QUEUE_0=0`（`rdd/dhd_defs.h:42`）。
- **ITR 寄存器写法**：`UBUS_SLV` 基址 `0x82d2a000`；`RNR_INTR_CTRL_ISR +0x80`（IST，RW/写1清）、`ISM +0x84`、`IER +0x88`（IEM）、`ITR +0x8c`（写位触发 ISR，直到写 0 清除）**[已确认]**（`XRDP_AG.h:16859-16868`）。
  - 写序列：软件/微码 `writel(1<<q, UBUS_SLV+0x8c)` 触发；读 `ISR` 判定；处理完写 `ITR` 对应位 0 / 写 `ISR` 清除（依 AG 文档原文："Bit is set by software to indicate interrupt... asserted until cleared"）；`IER` 控制是否上报 GIC **[推断]**（精确 ISR 清除语义 6858 未实机验证：[未知]）。
  - Stage2 建议：先 `IER` 屏蔽全部 → 配置/加载 → 清 `ISR/ITR` → `IER` 打开 ring0（bit0）→ request_irq(SPI160) **[推断]**。
  - 与 6856 差异：6856 ITR 在 `0x82d9808c`/`0x82d9808c` 窗口内（`UC` 用 `0x82d9808c`），GIC SPI128；6858 ITR 在 `0x82d2a08c`，SPI160；地址和 GIC 号都必须改 **[已确认]**（`CTX`、`AG:16859`、`UC`、`DTS:315-350`）。
- RNR 侧中断：`RNR_REGS INT_CTRL(0x08)/INT_MASK(0x0c)` 在 6858 为 UNUSED，不要依赖；`RNR_REGS` 内的 `INT_CTRL_INT0_STS` 字段存在但 stock 路径不用 **[已确认]**（`AG:15723-15802` 与 INT_CTRL 注释）**[推断]**。

## 6. Stage 1.5 / Stage 2 实验清单与 C 代码组织

### 6.1 Stage 1.5（只读+低风险，逐条可回滚）
| # | 改哪里 | 预期信号（dmesg/寄存器） | 失败假设 | 回滚 |
|---|---|---|---|---|
| 1.5a | `bcm6858_xrdp_main.c`：修 LPORT_MDIO 为 `0x8013d400`（Stage1 用 0x8013c000） | MDIO 读 PHY ID 成功（dmesg `lport-mdio`） | 真址仍错/时钟未开 | 还原 DTS reg |
| 1.5b | 增加 BPCM 只读 dump（用 P3 的 `ReadBPCMRegister`+`BPCM_REG_SR_CONTROL`/zone，不写） | 打印 6 个 PMB 的 caps/zones/sr_control | PMB API 在内核不可用/需锁 | 删除函数 |
| 1.5c | RNR_REGS 全量只读快照（0x0-0xc8，含 PC_STS/PROFILING_STS/IDLE_CNT）+ 每核 `GLOBAL_CTRL` 判读 | 16 核 EN 位分布、PC 值、IDLE 计数 | 16 核地址公式错（quad 映射） | 仅只读 |
| 1.5d | 读 `RNR_QUAD[0..3]+0x570/0x574/0x800` 与 `UBUS_SLV+0x80..0x8c`、`DSPTCHR+0xc`、`QM+0x500` | 门控/中断现状（should be stock 值） | 非 remap 访问 PON 窗口 → 异常 | 只读 |
| 1.5e | 读 `SBPM INIT_FREE_LIST`、`FPM CTL/STAT2`、`QM FPM_BASE_ADDR/ENABLE_CTRL`、`PSRAM+0x8000c` | RDY/BSY、POOL1_EN、pool token 数 | 读 FPM 触发错误？无 | 只读 |
| 1.5f | 只读 `BBH_TX/RX core0` 的 0x0-0x60、0x400-0x50c、0x600-0x618、0x78 并打印解码（BBROUTE.dest、DFIFOCTRL 等） | 与 stock 配置对照 | 窗口 0x400 非 PDBASE（需 M7 再核） | 只读 |

### 6.2 Stage 2（按序，每步独立可回滚）
| # | 改哪里（新文件 `work/m9-port/stage2/`） | 预期信号 | 失败假设 | 回滚 |
|---|---|---|---|---|
| S2-0 | `stage2/rnr_regs.h`：6858 偏移/位域/常量（纯头文件，照 `AG` 抄，不 include 6858 SDK 大链） | 编译通过 | 偏移抄错 | N/A |
| S2-1 | `stage2/rnr_core.c`：BPCM 上电/复位（复用 P3 的 `bpcm_*` 精简版）+ 时钟门控 bypass + `GLOBAL_CTRL` 清 EN | dmesg BPCM sr_control 回读、上电后 RNR_REGS 可读 | BPCM 在 6.18 无导出（需自实现 PMB 读写/查 ATF）；XPU 限制 | 只做只读/跳过写 |
| S2-2 | `stage2/rnr_fw.c` + 汇编产物 `bcm6858_rnr_nop_fw.h`（先 NOP 固件：全 0xFC000000，验证启动） | `GLOBAL_CTRL.EN=1`、`PC_STS.CURRENT_PC=0`、`PROFILING_STS.IDLE=1` | 启动需要 `DDR_CFG`/`GEN_CFG` 正确；core0 被 stock 占用 | 写 EN=0 |
| S2-3 | 自写最小 host bridge 微码（RX 轮询 `RNR_MEM[0x100]`、写 ITR；TX 读 `RNR_MEM[0x110]` 回写） | RNR 起来后 `RNR_MEM` 标志被改写、`ITR` 置位、GIC SPI160 触发 | 检测不到 `ITR`→GIC（IER 未开）；微码出口/向量语义错 | 停 EN、恢复 NOP 固件 |
| S2-4 | `stage2/rnr_ring.c`：在 Core0 `RNR_MEM 0x82200000` 建 RX/TX ring（按 `RDD_CPU_RING_DESCRIPTOR_DTS` 布局自建表，或先用 6856 `UC` 的 `0x800/0xc00` 思路改用 DDR 地址并让微码用 `RNR_MEM` 中基址） | `RNR_MEM` 出现描述符/读写索引变化；写一帧后 RX 描述符 `reason/plen` 有效 | 6858 微码对描述符字节序/BB 号错；DMA 地址未在池内 | 停 EN |
| S2-5 | `stage2/rnr_irq.c`：`request_irq(160)`、`IER` 开 bit0、处理中清 `ITR/ISR` | `/proc/interrupts` SPI160 计数增长；dmesg 无 stall | 中断极性/清除错→风暴或不来；共享中断 | free_irq、IER=0 |
| S2-6 | `stage2/fpm.c`：DTS 加 `memory-region=<&dt_reserved_fpm_pool>`（+考虑 `no-map`），FPM 初始化 1-5；先只读 pool token 数 | `FPM_STAT2 & 0x3ffff >=1024`，dmesg fpm ready | FPM INIT_MEM 超时；池大小/对齐不对；`no-map` 与 RSV 冲突 | 还原 DTS、不启用 FPM TX |
| S2-7 | `stage2/bbh.c`：BBH_TX/RX core0 编程（`config/BBROUTE/Q2RNR/DFIFOCTRL`、`PDBASE+0x400` 待 M7 确认偏移） | BBH 寄存器读回；TX 帧从 QM/环发出 | `PDBASE` 偏移不是 0x400；BBH PON 窗口问题；BBH 时钟未开 | 写回 stock 值 |
| S2-8 | `stage2/qm.c`：QM q256/257 配置（FPM base、PD FIFO 校验）；先不接 Linux netdev | `QM_PDFIFO_PTR` 反映 q257、`PD_INDIRECT_CTRL` done=0/err=0 | QM 需要 DS/BBH 全链路才有 done；`local_qm_interface` 差异 | 只读 |
| S2-9 | 接 netdev 收发（最后）：`ndo_start_xmit` 走 TX ring，NAPI 走 RX ring | 100M/1G 线速、tcpdump 见包 | 环形回绕/回收泄漏；中断合并；DMA 缓存一致（`MEMREMAP_WC`） | 停用 netdev |

### 6.3 代码组织与构建树接入点
- 建议新目录 `work/m9-port/stage2/`（源 + 头 + 生成固件），通过 `work/m9-port/stage2.patch`（或直接补丁到 `files-6.18/.../bcm6856_xrdp/`）接入；沿用 `work/m9-port/README.md` 的 stage mirror 流程。
- 接入点：`work/m9-build/owrt-crysister/target/linux/bcmbca/files-6.18/drivers/net/ethernet/broadcom/bcm6856_xrdp/Makefile` 增 `obj-y` 文件（现有 Stage1 单文件编入但 `CONFIG_BCM6858_XRDP` 未使能；Stage2 需在 OpenWrt config 开 `CONFIG_BCM6858_XRDP=y`，`Kconfig` 加对应 entry）**[已确认]**（`work/m9-port/README.md`、Stage1 报告）；DTS 修改 `work/m9-build/owrt-crysister/target/linux/bcmbca/dts/bcm96858-bgw320-505.dts`：`memory-region`、可选 `no-map`、修正 LPORT_MDIO reg **[已确认]**（`DTS:69-108,315-350`）。
- 固件生成：把 `UC`/`rnr-asm.py` 复制进 `work/m9-port/stage2/fw/`，新增 `make_fw.sh` 调 `rnr-asm.py --symbol bcm6858_rnr_host_fw` 生成头文件；不修改 vendor 原文件 **[推断]**。
- 不建议在 Stage2 引入 6858 SDK 的 `rdpa`/`rdd` 内核模块：`port/rdpa-core` 是用户态/闭源 SDK，依赖 BDMF；自写最小驱动更可控 **[推断]**。

## 7. 未知清单与最大风险（≤12 条）

1. **BPCM API 在 6.18 的可用性**：`P3` 的 `ReadBPCMRegister/WriteBPCMRegister` 来自 CFE 侧符号；6.18 内核需自实现 PMB 访问（或 ATF SMC）——[未知]。（风险：S2-1 阻塞）
2. **Core0 是否被 CFE/ATF 预先 enable 或运行 stock 微码**：Stage1 快照显示 `GLOBAL_CTRL=0x01ffe701`，需实机确认 EN 位/PC；若已运行需先清 EN 再加载 [未知]。
3. **`GLOBAL_CTRL.EN=1` 后寄存器可读性**：`CTX` 已示 context 读回伪数据；`PC_STS/PROFILING_STS` 是否可读、`ISR/ITR` 是否可读需实机验证 [未知]。
4. **`GLOBAL_CTRL=0x01ffe701` 各位含义**：`MICRO_SEC_VAL[17:8]` 高值来源（是否 stock 写）未定；写 EN 必须 RMW 保留 [推断]。
5. **BBH_TX LAN `PDBASE/PDSIZE` 的单位与用法**：偏移已锁定（`PDBASE=+0x400`、`PDSIZE=+0x450`，字段 `FIFOBASE0/1`、`FIFOSIZE0/1` 各 9 bit，`AG:13384-13421`）；但其单位（8B 条目/相对哪个基址）及与 QM group4 `pd_fifo_base=0x490` 的关系仍需上板对照 [推断]/[未知]；`PDBASE` 并非 6856 语义的 DDR 描述符环地址。
6. **`UC` 微码在 6858 的指令/向量兼容性**：clean-room 输出目标标称 `RNR-GEN4-v41`（`vendor/crysister/.../README.md:24`）；6858 RNR 是否同 ISA/同异常向量语义未实机验证 [未知]。
7. **6858 上下文带洞的真实语义**：`(i&3)==3` 为 hole 由 `RNRD:238-253` 与 `CTX` 推出；微码执行时 R11/R14 等是否还有隐藏映射需波形/实机确认 [推断]。
8. **RX 队列号映射**：6856 q268→ring0 在 6858 是否仍由 `rxq_to_rdd_rxq` 一一对应（stock `CPU_RX_COPY_NORMAL=268`）以及单 Core0 自建环的 `reason`/`vport` 语义 [推断]。
9. **中断清除语义**：`ITR` 写 1 触发、`ISR` 写 1 清 vs 写 0 清，AG 文档字面为"until cleared"，具体清除需要读 `XRDP_UBUS_SLV_AG.c` 完整字段描述 + 实机 [未知]。
10. **FPM 池 `no-map`**：`dt_reserved_fpm_pool` 加 `no-map` 会否与 `devm_memremap`/CMA 冲突；以及 `FPM_BUF_SIZE` 在 6858 是 256 还是 512（32MiB/64K tokens 边界）[推断]/[未知]。
11. **BBH PON 窗口（0x80170000/0x80172000）remap**：图 6858 有 9 个 BBH（8 LAN+PON），Stage2 用 LAN core0 可不碰 PON，但 stock/驱动初始化循环需避开 [已确认]（`CTG:80-130`）→ 风险：误访问导致 bus error [推断]。
12. **Stage1 已映射 `LPORT_MDIO=0x8013c000`、`lport=0x80138000/0x6000`** 的真假址与时钟门控未在 Stage1 关闭；LPORT 寄存器访问是否需先开 LPORT 时钟 [未知]。

**最大风险排序**：BPCM 上电路径（1）> Core0 EN 现状与寄存器可读性（2/3）> 微码 ISA/上下文带洞（6/7）> BPCM/BBH 偏移细节（5/9）。

## 8. m9j 实读修订（2026-12-28，s2b-research 追加；保留 §0–§7 原文不改写）

> 以下为 m9f/m9g/m9i/m9j 上板后的修订注记。与上文旧结论冲突处，以本节和 `docs/plans/M9-stage2-board-log.md` 的实读为准。

### 8.1 三个偏移修正（`bcm6858_xrdp_main.c`）
- 旧 Stage 1 偏移错误导致 m9e 快照读取假值，已实测/核对修正为：
  - `XRDP_OFF_ITR = 0xd2a08c`（物理 `0x82d2a08c`）
  - `XRDP_OFF_SBPM_REGS = 0xd2c000`（物理 `0x82d2c000`）
  - `XRDP_OFF_UBUS_SLV = 0xd2a000`（物理 `0x82d2a000`）
- 依据：`XRDP_AG.h:16847-16876`（6858 `XRDP_UBUS_SLV=0x82d2a000`，ISR/ISM/IER/ITR = +0x80/+0x84/+0x88/+0x8c）、stock 6858 RDD 把 ITR 地址 `0x82d2a08c` 写入 `RDD_CPU_RX_INTERRUPT_ID_DDR_ADDR`（`rdd_cpu_rx.c:51-66`）。

### 8.2 R16 / CNTXT 偏移修订（关键）
- 6858 CNTXT stride 仍为 `0x80` 且每 4 个 word 带洞（`rdp_platform.c:106`）；**R16 位于 `thread*0x80 + 0x28`**，thread1 为 `+0xa8`；`+0x20` 是 R14。
- m9j 的 S2-4 代码写 `cntxt + thr*0x80 + 0x20` 实为写 R14，不是 R16。§2.2 对比表的字面值是对的，但 §1.3 步骤与本轮实现需按 `+0x28` 修正。
- m9j 仍能打印 SUCCESS 的解释：微码 word0=`jmp boot_main`（word6），R16=0 时从 word0 顺序执行也能到 body；因此“MEM[0x100]==0x5a5a1234”不能单独证明 R16 正确，应同时核对 `PC_STS` 停点（body 自旋 word23 / `0x5c`）。

### 8.3 ITR/ISR 语义与 m9j ITR 无效根因（修订 §5）
- AG 字面语义：`ISR` **写 1 清**；`ITR` 由 software 置位后保持 active，直到 software 清除 ITR 对应 bit（`XRDP_AG.h:16859-16868`；M3 探针 `xrdp_m3_probe_main.c:2330-2344` 以写 1 清 ISR）。
- m9j 探针源码实际为 `movi.hi.z r13,0x82d2; movi.lo r13,0xa08c; movi r8,0x108; dma_wr.imm r8,r13,...`：`dma_wr` 的 64-bit 目标应以**偶寄存器对**（如 r12:r13，r13=0）给出；r13 是奇数寄存器，且未清零高半，违反约定（全部 6856 stock 微码都用 `r12/r13, r13=0`）。这是一处直接缺陷。
- 另一条件：Runner 访问 UBUS 外设需 RNR_QUAD UBUS decode window 放行（S2-5 的 `win0 0..1GiB → B53 PID2, attr=0x00081e02`）；m9j 时尚未配置。
- 字节序：m9j 的 `st.w 1` 使内存字节为 `00 00 00 01`；6858 host AG `write32` 为 native LE 无 swap。runner `dma_wr` 是否对 UBUS 做 swap 需在修好偶对+decode 后实测（先试 source=1，再试 source=`0x01000000`）。ITR 本身不写成功前，不应断言地址错。
- DTS 修订：M3 探针已验证 DT cell 为 `GIC_SPI 128 + rxq`（`160 - 32`），硬件 SPI 仍是 `160 + ring`；当前 DTS 的 `GIC_SPI 160`（`bcm96858-bgw320-505.dts:328`）很可能映射到 SPI192，需在启用中断前修正/核对。

### 8.4 CNTXT + CFG_CPU_WAKEUP 唤醒机制（实读确认）
- m9j 实测：Stage 2 先写 `CNTXT[Thread].r16 = (bytePC<<16)`（m9j 用 `0x00180000`），置 `CNTXT.EN=1`（`+0xc`），再向 `RNR_REGS.CFG_CPU_WAKEUP`（`0x82280004`，`thread` 写 0/1）写线程号，即可让对应 Runner 线程从 entry 开始执行；m9j thread1/thread0 均达到 SUCCESS（`board-log.md` §4）。
- stock 依据：`CFG_CPU_WAKEUP` 的 `THREAD_NUM[3:0]` 为“写入即向 runner scheduler 发请求”（`XRDP_RNR_REGS_AG.c:130-142,2205-2225`）；stock 多处直接 `ag_drv_rnr_regs_cfg_cpu_wakeup_set(core, thread)`，无需预清。

### 8.5 Stage 1.5 / m9j 实读值摘要
- **寄存器/地址**：6858 `RNR_MEM=0x82200000`、`RNR_INST=0x82210000`、`RNR_CNTXT=0x82218000`、`RNR_REGS=0x82280000`、`BBH_TX=0x82d00000+0x4000*i`、`BBH_RX=0x82d02000+0x4000*i`、`UBUS_SLV=0x82d2a000`。16 核仅 Core0 的 `GLOBAL_CTRL=0x01ffe701`（EN=1），其余 `0x01fd5e00`。
- **BPCM**：XRDP dev=0x10c zone0 ON；QM(0x10d) caps=0x08c70f60 但 zone0=0x2c001000 ON，q1..15 读 0（不是有效 zone）。
- **QM**：`ENABLE_CTRL=0x307`（FPM_PREFETCH_EN、REORDER_CREDIT_EN、DQM_POP_EN、RMT_FIXED_ARB_EN、DQM_PUSH_FIXED_ARB_EN）；`FPM_CONTROL=0x00100100`、`FPM_BASE_ADDR=0x000f0000`、`PDFIFO_PTR256=0x909`。
- **FPM**：`CTL=0x10000`，`STAT2` 剩余 tokens≈62120，`INTR_MSK=0x7fff`、`STS=1`。
- **SBPM**：`INIT_FREE_LIST=0x81ffc000`（RDY=1, BSY=0）。
- **时钟门控**：BBH_RX/QM 读 `0x0f200f01`（bypass=1），DSPTCHR+0xc=`0x0f201401`，PSRAM+0x8000c=0；RNR_QUAD0+0x570=`0x00000f20`、+0x574=7、+0x800=0，quad1..3=0。
- **UBUS_SLV**：m9j Stage2 前 ISR/ISM/IER/ITR 全 0（正常空闲态）。
- **BBH_TX**：`BBCFG_1=0x17301614`、`DDRCFG=0x20200001`、`DMACFG=0x00100400`、`PDBASE(0x400)=0x00090000`、`PDSIZE(0x450)=0x00080008`、`BBROUTE(0x44)=0`、`Q2RNR=0`、`PDEMPTY=1`、TXTHRESH=`0x9f015f`、gate=`0x0f200f01`。
- **BBH_RX**：`BBCFG=0x00301216`、`DISPVIQ=4`、`ENABLE=3`（PKTEN|SBPMEN）、`SBPMCFG=0x0f`、gate=`0x0f200f01`。
- **RNR_REGS(q0c0)**：+0x14=`0x2a1`、+0x20=`0x12`、+0x24=`0x8000002e`、+0x28=`0x4001d`、+0x2c=`0x8ff`、+0x40=`0x002000f0`、+0x44=`0x826`、+0x4c=`1`。
- **m9j 结论**：RNR Core0 探针固件执行成功（MEM `0x100/0x104/0x108 = 5a5a1234/0000beef/00000001`），但 `dma_wr` 以 r13 奇对写 ITR 未生效（ITR/ISR=0）；S2-5（ITR/中断）、S2-6（host-bridge）尚未完成。
- **后续最优先实验**：先做 host↔RNR_MEM ring 的纯 MEM 闭环（不碰外设）验证 R16=`+0x28` 与线程唤醒；再修 `dma_wr` 偶寄存器对 + UBUS decode window，并实测 ITR 端序；最后接 BBH/QM。
- 详细分析、证据行号与可照抄片段见 `docs/plans/M9-stage2b-research-notes.md`。

### 8.6 m9l–m9n 实测校验（2026-12-28，s2b-impl 追加）
- **ITR 打通（m9n）**：探针 `dma_wr.imm`（偶对 `r12:r13`、`r13=0`、src 为 RNR_MEM 词、flags=0x00）写 `0x82d2a08c` 后，IER masked 读 `ISR=0x01000003`（bit0/bit1/bit24 分别对应 src `1`/`2`/`0x01000000`），ITR 读 0（写即自清）；unmask IER|3 后 `ISR=0`、`irq_count=1`（GIC SPI128→virq15 → handler 写 ISR 清）。→ **字节序为原样（无 swap）**；`flags=0x00` 与 `0x17` 均可达 UBUS_SLV；`dma_rd` 用 `flags=0x07`，读 `0x82d2a008=0xffe00000`、`0x82d2a004=0x82d00000`、`0x82d28000=0x1`；读 `0x82d00000` 得 0（RNR DMA 经 VPB 窗口不可达）。m9j 失败根因＝奇数 r13 未清零 + UBUS decode win0 未配（+旧版把目标放 rB 以外的假设）。
- **S2-6a 闭环（m9l 首通、m9n 复验）**：host 写 MEM `0x120/124/128/12c`，微码（`docs/plans/M9-stage2-rnr-hb.S`，`rnr-asm.py ... -f c --pad-words 128 --symbol bcm6858_rnr_hb_fw` 生成 `bcm6858_rnr_hb_fw.h`）读回算 sum/xor、拼 16B BE 描述符 W0=`bn<<14`、W1=`len<<2`、W2=`BIT31|port<<25`、W3=0，host 校验全部 PASS。
- **RC_QUAD 上电陷阱（m9m 挂死）**：RC_QUAD3 偶发冷启动 zone0 OFF；仅置 zone `pwr_up_req/mem_pwr_ctl_en/dpg_ctl_en/blk_reset_assert` 后 `reset_state`(bit31) 仍=1，访问 `RNR_QUAD3+0x570` 挂总线。修复：按 vendor `pmc_xrdp_init()` 做 `SR_CONTROL`（BPCM reg10）`sr&=~0xff→write; sr|=0xff→write` 释放，并把 reset_state 仍=1 的 quad 从 `bcm6858_quad_ready` 剔除、跳过其寄存器访问（m9n 已加入，本轮未触发）。
- **m9n 镜像**：`work/m9-build/k618m9n.{elf,dtb}`（elf md5 `9dfa7d9fa7df470bfeebb5fc9b3b87dc`），板测无 Oops/panic、3.55s 到 `Run /init`，测后 HA 已 off。
- **尚未完成**：S2-6b BBH/QM 注入（需先初始化 BBH_RX core0/SBPM/QM；原始 reg dump 在 board-log §1 与 m9n 日志 SNAP 段）与 S2-7 驱动化。

## §9 m9n 后修订（s2c-research，2026-12-28；保留上文原文不改）

> 详细依据见 `docs/plans/M9-stage2c-research-notes.md`（CFE `data_path_init_basic` 恢复数据 11745 条 vs m9n SNAP 逐项对照）。

1. **BBH_RX0/SBPM/QM 并非“未初始化”**：CFE 启动执行了 stock `data_path_init_basic`（日志 `Restore HW configuration` + `11745 entries processed`），SNAP 实读值与 CFE 写入值逐项一致——BBH_RX `ENABLE=3`、`BBCFG=0x00301216`；SBPM `INIT_FREE_LIST=0x81ffc000`、RDY=1；QM `ENABLE_CTRL=0x307`；DQM 288 队列 `CFGB[q]=0x80000000` 全使能；FPM `POOL1_EN=1`。Linux 无需重做 §4 的初始化，只缺 RNR 微码线程/XLMAC/LPORT/MAC/netdev。
2. **修正 §4 的 FPM 池结论**：本设计前文记的“FPM 池 0x1e000000 / QM.FPM_BASE_ADDR=0x1e0000 与 CFE 0xf0000 不一致”系误记。stock CFE 把包池硬编码在 **0x0f000000**（`dev_bcm63xx_eth_impl3.c:437` `rdp_ddr_pkt_base_virt=(void*)0x0f000000`，`fpm_buf_size=512`；`0xf0000<<8=0x0f000000`，与 BBH_TX `DDRTMBASEL=0x0f000000` 自洽）。Linux DTB 实际预留的 `dt_reserved_fpm_pool` 是 **0x38000000..0x3fffffff（128MiB）**，而 0x0f000000 在 Linux 是可用 RAM（764MB）→ **S2-6b 前必须**：DT 预留 0x0f000000（32MiB，`no-map` 不可用需 map non-reusable），或 stock Linux 式改写 4 个基址到 0x38000000：`QM.FPM_BASE_ADDR@0x82100030=0x00380000`、`DQM.BUF_BASE@0x8218005c=0x00380000`、`BBH_TX.DDRTMBASEL@0x82d0002c=0x38000000`、`BBH_TX.DDRTMBASEH@0x82d00034=0`。未处理前不得触发任何 FPM/DDR DMA 或 host 写帧。
3. **偏移更正**：BBH_TX `PDSIZE` 在 **+0x448**（m9n 读 0x00080008），不是 +0x450。DQM block 基址 0x8218004c（`XRDP_DQM_AG.c:1574`），与 CFE 数据一致。
4. **BBH_TX `BBROUTE=0`/`Q2RNR=0` 是 stock 默认**（`data_path_init.c:131` `g_lan_queue_to_rnr[1]={{RNR0,RNR0}}`），不是遗漏；stock `data_path_init` 运行期未见设置 BBROUTE。
5. **注入路径澄清**：stock 唯一 CPU→数据面注入口是 QM CPU indirect port（`0x82100600` CTRL，`+0x610..61c` 16B `RDD_CPU_TX_DESCRIPTOR`，q257 `QM_QUEUE_CPU_TX_EGRESS`）；`rdp_drv_bbh_tx.c` 无 host 注入/loopback 寄存器。S2-6b 首选此路径（细节见 research-notes §3.1）；前提仍是第 2 条的池安全化 + 确认 RNR cores1..3 是否仍在跑（m9n 只停了 Core0）。
6. **RC_QUAD3**：`RNR_QUAD+0x570` 是 `POWERSAVE_CONFIG`（非复位寄存器），挂总线根因是 quad zone 仍在 logic reset（`reset_state=1` / `SR_CONTROL` 低 8 位未释放）。m9n 的 `SR_CONTROL` toggle+ready mask 方向与 stock `pmc_xrdp_init` 一致；stock 对 6 个 dev（XRDP、XRDP_QM、RC_QUAD0..3）无条件 `sr&=~0xff`→`sr|=0xff` 并轮询读回，m9n 仅对 `reset_state=1` 的单个 quad 做且只有 `udelay(100)` 无轮询——冷启动时建议改为 stock 式 6-dev 轮询，并确保 `bcm6858_quad_ready` 覆盖所有 RNR_QUAD 访问（含 +0x570 与 S2-5 的 +0x440/+0x500/+0x570 读）。
