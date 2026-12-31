# M9 Stage 2b 调研笔记（s2b-research）

> 只读调研，不改源码、不构建、不碰板。范围：6858 UBUS_SLV/ITR、RNR 6858 ISA 的 `dma_wr` 语义、host-bridge 最小微码、中断/多线程唤醒。
> 所有“实读”均来自 `docs/plans/M9-stage2-board-log.md`（m9f/m9g/m9i/m9j）；源码位置以本仓库当前树为准。
> 行号速查：`port/rdpa-core` 是 AG 源码副本，`vendor/.../BCM6858/autogen/XRDP_AG.h`/`XRDP_AG.c` 是 6858 生成版（`bcm6856_xrdp` 驱动编译时用的就是这一套 6858 头文件）。

## 0. 结论速览

| 问题 | 结论 |
|---|---|
| 6858 UBUS_SLV 基址/偏移 | `0x82d2a000`；`ISR +0x80`、`ISM +0x84`、`IER +0x88`、`ITR +0x8c`（`0x82d2a08c`）。m9j 地址本身没写错。 |
| m9j 写 ITR 无效根因 | **最可能是 `dma_wr.imm r8,r13` 用了奇数寄存器 r13 + 未配置 RNR_QUAD UBUS decode window0**；其次可能是 runner→UBUS 的字节序（`0x00000001` vs `0x01000000`）与 64-bit 地址对取值（CNTXT 偏移错误导致 r14 非 0）。 |
| `dma_wr.imm` 语义 | 64-bit 目标必须 **偶/奇寄存器对**，`rA`=源 RNR_MEM 偏移，`{rB+1:rB}`=目标地址；`flags=0x00` 用于 DDR/UBUS 寄存器，`flags=0x17` 用于 RNR 本地 MMIO；不校验偶对的汇编器会放过错误代码。*（“不校验”见 §2）* |
| 可行的探针通知方式 | 先“写 RNR_MEM 标志 + host 轮询 MEM”，这条路 m9j 已证明可用且无端序/地址风险；ITR 修好后再加 ITR；QM 寄存器不是 host 通知通道。 |
| host-bridge 最小 S2-6 | 先做 **host 写 RNR_MEM `0x82200800` ring + desc → Runner 读回并写回 `0x82200130` 闭环**；再做 16B desc 解析；最后才碰 BBH_TX/BBH_RX 与 DSPTCHR。 |
| 中断 | 硬件 SPI = `160 + ring`；DTS 的 GIC cell 必须写 **`GIC_SPI 128`**（`160-32`），当前 DTS 的 `GIC_SPI 160` 很可能打到 SPI192（需核对）。GIC 仍是 SPI160，GIC 等配置见 `port/xrdp/xrdp_m3_probe_main.c:1831-1853`。 |
| 多线程唤醒 | `CFG_CPU_WAKEUP(+0x04)` 写线程号（0..15）即可，stock 多处直接调用；不需要先清。每个线程的 entry 在 `CNTXT.thr*0x80 + 0x28`（R16，**不是 +0x20**）。 |

---

## 1. 6858 UBUS_SLV / ITR 真实基址与写生效条件

### 1.1 基址/偏移（实锤）

- `vendor/broadcom-sdk/rdp/drivers/rdp_subsystem/BCM6858/autogen/XRDP_AG.h:16847-16876`：
  `XRDP_UBUS_SLV` 在 6858 的基址是 `0x82d2a000`；`RNR_INTR_CTRL` 寄存器组内 `ISR=+0x80`、`ISM=+0x84`、`IER=+0x88`、`ITR=+0x8c`。
- AG 字段描述（`XRDP_AG.h` 同段）：
  - `ISR`：每个置位表示一个 active interrupt source，**software 写 1 清除**；在清除前保持 active。
  - `ITR`：software 置位某 bit，会令 `ISR` 对应 bit 变成 active；**保持 active 直到 software 清除 ITR 对应 bit**。
  - `IER`：中断使能 mask；`ISM` 是 `ISR & IER` 的只读镜像。
- 驱动当前常量正确：`XRDP_OFF_UBUS_SLV=0xd2a000`、`XRDP_OFF_ITR=0xd2a08c`（`bcm6858_xrdp_main.c:100-115`）；m9f 读全 0 不说明基址错（空闲时 ISR/IER/ITR 本来就可全 0）。
- 注意：`port/rdpa-core` 里的 AG 源码被写成了 6856/6858 混合体，**不能**拿旧的 6856 基址 `0x82d98000` 套到 6858 上（6856 是 `0x82d9808c`）。6858 的 `0x82d2a08c` 也被 stock 6858 RDD 写死在 `RDD_CPU_RX_INTERRUPT_ID_DDR_ADDR` 数据里（`port/rdpa-core/rdd/rdd_cpu_rx.c:51-66`），是 stock 也在用的地址。

### 1.2 m9j 为什么 ITR/ISR 仍为 0

m9j 的探针只有一条写外设的 `dma_wr`：

```
# docs/plans/M9-stage2-rnr-probe.S 当前文件（m9j 时）
movi.hi.z r12,0x82d2
movi.lo r12,0xa08c
movi r8,0x10
dma_wr.imm r8,r13,mode=1,len=4,flags=0   # <-- 目标寄存器对用的是 r12/r13 中的奇数起始？见下
```

按 `rnr-asm.py` 的编码，`dma_wr rb` 的 64-bit 目标寄存器对由 `(rb, rb+1)` 组成。`r13` 是奇数寄存器（r13/r14 配对）且不满足 64-bit register pair 的偶对齐约定；6856 的所有同类代码都写 `movi r13,0` 并以 `r12` 作为 `rb`（如 `rnr_worker.S:1967-1971`）。所以 m9j 这条 `dma_wr` 至少把目标地址寄存器选错了；并且 r13 在 m9j 的代码里也没有被清 0。**最直接的修复：把 `dma_wr.imm r8,r13` 改成 `dma_wr.imm r8,r12`，并加 `movi r13,0`。**

第二个独立原因：6858 Runner 访问 UBUS 外设需要经过 `RNR_QUAD` 的 **UBUS SLV decode window**；m9j 时只有 stage2=2 的探针在跑，S2-5 的 UBUS decode 配置还不存在（`docs/plans/M9-stage2-board-log.md` m9j §4）。S2-5 应配置：

```c
/* RNR_QUAD UBUS decode window 0: 0x0 - 0x40000000 -> B53 PID 2, cache coherent */
/* rdp_drv_rnr.c:624-651; attr = 0x00081e02 = (1 << 19) | (1 << 17) | (size << 8) | pid */
writel(0x00000000, rnr_quad + 0xa40 + 0x10); /* WIN0_LOW  */
writel(0x40000000, rnr_quad + 0xa40 + 0x14); /* WIN0_HIGH */
writel(0x00081e02, rnr_quad + 0xa40 + 0x18); /* WIN0_ATTR */
writel(0x10000000, rnr_quad + 0xa40 + 0x24); /* WIN1_HIGH: FPM window，按需 */
...
```

（`rnr_quad` 是 global 基址 `0x82288000`；每核再 `+ 0x100000 * core`。）

第三，字节序要实测确认（不要直接假定）。m9j 的 `st.w r12,[0x108]` 写 `1` 后宿主机 `BE32` 读回 1，即内存字节为 `00 00 00 01`；若 runner `dma_wr` 原样拷贝到 UBUS 寄存器，而 6858 上宿主 AG 的 `WRITE_32` 是 native little-endian（`access_macros.h` 非 `RDP_SIM` 分支是直接 store，无 swap），则寄存器会得到 `0x01000000`，bit0 不置位。反之 6856 stock 的 `rnr_worker.S` 用 `flags=0` 把 `BE32(1)` 写到 6856 的 ITR 能工作，说明 dma 通道在 UBUS 上可能做过端序转换、或者 6856/6858 的 UBUS 寄存器端序不同。**S2-5 应先以 host 侧 `writel(1, itr)` + 清 ISR 验证通路的极性，再分别试两种 source 值。**

### 1.3 推荐的 Host 侧验证序列（最小、无风险）

当前驱动已有 S2-5 自测（`bcm6858_xrdp_main.c:1372-1425`），逻辑是：

```c
/* 1. 清 ISR/ITR，开 IER bit0 */
writel(0, u + 0x8c);            /* ITR = 0 */
writel(1, u + 0x80);            /* ISR = 1: write-1-to-clear */
writel(1, u + 0x88);            /* IER bit0 = 1 */
/* 2. 触发 */
writel(1, u + 0x8c);            /* ITR bit0 = 1 */
/* 3. 读 */
isr = readl(u + 0x80);          /* 期望 bit0 = 1 */
ism = readl(u + 0x84);          /* 期望 bit0 = 1 */
/* 4. 清 */
writel(0, u + 0x8c);            /* ITR = 0 */
writel(1, u + 0x80);            /* ISR = 1, write-1-to-clear */
```

如果第 2 步后 ISR bit0 仍不置位，问题就在 GIC/UBUS 时钟门控或 U-Bus 地址空间（先查 `UBUS_SLV` 是否在 host 端被 clock gate；m9f 读 `QM/CLKGATE` 只证明 BBH/QM/DSPTCHR 的 gate，没看到 UBUS_SLV gate）。如果 host 侧可置位而 runner `dma_wr` 不行，那就是 runner 的 decode window/端序/寄存器对问题，不是地址问题。

### 1.4 6858 上还需确认的 UBUS 相关寄存器

- `UBUS_SLV` 的 `RNR_INTR_CTRL` 外，AG 还提供 `RNR_INTR_CTRL_IER`、`..._ISR` 等；`RDD_CPU_RX_INTERRUPT_ID_DDR_ADDR`（`rdd_cpu_rx.c:51-66`）存的是低/高 32 位 ITR 地址，说明 stock 微码是通过写内存中的 ITR 地址触发中断，而不是硬编码。
- `UBUS_SLV_RES_CNTRL` 有 `DEV_CLKEN`、`REQOUT_ESWAP`、`REPIN_ESWAP` 等字段（`port/rdpa-core/rdp_subsystem/XRDP_AG.h`），但 stock host 的 `ubus_bridge_init` 只配 VPB/APB window + MSTR hysteresis（`rdpa/rdpa_init.c:626-642` 附近，`data_path_init.c`）。**不要**在没读回实值前盲写 `DEV_CLKEN=1`；如果 S2-5 host 测试发现 UBUS 读全 0，再检查这个寄存器。

---

## 2. RNR 6858 ISA 的 `dma_wr` / 访存语义

### 2.1 指令编码与操作数

`vendor/crysister/bcm685xx-packages/bcm6856-rnr-offload/runner/rnr-asm.py:966-983`：

- `dma_wr` 的 opcode 在 `0xD0..0xD7`；imm 形式使用 `rA` 为源操作数（RNR_MEM 偏移或 RNR 地址），`rb` 为 64-bit 内存/寄存器目标的低半，`(rb+1)` 为高半；`mode` 决定长度/方向，`len` 字节数，`flags` 为传输属性。
- 汇编器只对 `ld.d/st.d` 做偶对齐检查，**不检查 dma 的 `rb` 奇偶**，所以 `rb=r13` 会静默通过。
- 目标地址是一个 32-bit 低 + 32-bit 高（`r13` 在正确代码里恒为 0）；源是 RNR_MEM offset（如 0x10c、0x108）。
- 6856 实际用例：`dma_wr.imm r8,r12,mode=1,len=4,flags=0`，`movi r12,0x82d9; movi.lo r12,0x808c; movi r13,0` → 把 RNR_MEM[0x108] 的 4 字节拷到 0x82d9808c（ITR）。`flags=0x00`；`dma_rd` 用 `flags=0x07`；写 RNR 本地寄存器（CNPL/SBPM）用 `flags=0x17`。

### 2.2 地址限制 / 是否需要 SBPM/AXI 翻译

- 6858 Runner 对 **DDR、RNR_MEM（0x82200000 起）、RNR 本地寄存器、UBUS 外设** 的访问都通过 RNR 的系统互连；不是只能写 DDR。m9j 已经证明 `st.w` 写 `RNR_MEM` 0x100..0x108 成功（host 读回 `5a5a1234/0000beef/1`）。
- `UBUS_SLV`（0x82d2a000）是 CPU/UBUS 地址空间的外设，runner 想通过 `dma_wr` 写它，需要 RNR_QUAD 的 UBUS decode window 放行（§1.2），否则该地址在 Runner 侧是未映射/翻译失败，写入被丢弃，ITR 仍是 0。
- 6858 上 SBPM 是 BBH RX 的包缓冲池，与 runner 的 `dma_wr` 外设访问无关；m9f 实读 `SBPM INIT_FREE_LIST=0x81ffc000`，不代表已初始化；不要在 S2-5/S2-6 的最小实验里假设 SBPM 可用。
- 字节序：见 §1.2 第三点。验证最小化：先用 `flags=0` + source 字节 `00 00 00 01`；若不置位，再写 `0x01000000` 到 MEM（BE 字节 `00 00 00 01` 的字节序反向）重试，或给 `flags` 加 swap 位（需查 `rnr-asm.py` flag 位定义，当前源码里 flag 只是传给 dma 指令的立即数，没有文档化位含义）。

### 2.3 6858 上可行的“探针通知 host”方式

| 方式 | 可行性 | 说明 |
|---|---|---|
| 写 RNR_MEM 标志（0x100..） | **已证明可用（m9j）** | 无端序/地址翻译风险；host 轮询 `0x82200100`。适合 S2-6a 最小实验的第一阶段。 |
| 写 UBUS_SLV.ITR（0x82d2a08c） | 修好 §1.2 后可用 | 需要 UBUS decode window + 正确偶寄存器对 + 端序；用于中断。 |
| 写 QM 寄存器 | 不推荐 | QM 的 ENABLE_CTRL=0x307（bit0 FPM_PREFETCH_ENABLE、bit1 REORDER_CREDIT_ENABLE、bit2 DQM_POP_ENABLE、bit8 RMT_FIXED_ARB_ENABLE、bit9 DQM_PUSH_FIXED_ARB_ENABLE，`XRDP_AG.h:38-73`）是队列使能，不是 host 通知通道；m9f 读回 QM FPM_CONTROL=0x00100100、FPM_BASE_ADDR=0xf0000、PDFIFO_PTR256=0x909。 |
| 写 BBH_TX `bb_msg` | 后续可做 | 6858 BBH_TX 支持 host 发命令（M3 探针路径）；但需要 BBH 初始化，不适合作为第一步验证。 |

---

## 3. 6858 host-bridge 最小微码（S2-6）

### 3.1 6856 ↔ 6858 适配清单

| 项 | 6856 值（`rnr_host_bridge.S` / 6856 kmod） | 6858 值 | 依据 |
|---|---|---|---|
| RNR_MEM 基址 | `0x82c00000` | `0x82200000` | `XRDP_AG.h` 6858；m9f 实读 |
| RNR_INST | `0x82c10000` | `0x82210000` | m9f S2-3 载入 |
| RNR_CNTXT | `0x82c18000` | `0x82218000` | m9j 实读 |
| RNR_REGS | `0x82c80000` | `0x82280000` | m9f 实读 |
| CNTXT 线程 stride | `0x60`，无洞（`rdp_platform.c:106` 全寄存器偏移连续） | `0x80`，有洞：R8 +0x00, R9 +0x04, R10 +0x08, R11 +0x10, R12 +0x18, R13 +0x1c, R14 +0x20, R15 +0x24, R16 +0x28, R17 +0x30（`rdp_platform.c:106`、research notes §2.5） | 6858 带洞；m9j 用 +0x20 实为 R14 |
| thread0 entry (R16) | +0x20 | **+0x28**（thread1 是 `0x80+0x28=0xa8`） | 同上 |
| thread0 R17 | +0x24 | +0x30 | 6858 带洞 |
| thread1 R8/R9 | +0x60 / +0x64 | +0x80 / +0x84 | 6858 带洞 |
| UBUS_SLV ITR | `0x82d9808c` | `0x82d2a08c` | §1 |
| CFG_CPU_WAKEUP | `0x82c80004` | `0x82280004` | 6858 `RNR_REGS` |
| BBH_TX core i | `0x82c00000 + 0x4000*i` | `0x82d00000 + 0x4000*i` | 6858 top AG |
| BBH_RX core i | `0x82c02000 + 0x4000*i` | `0x82d02000 + 0x4000*i` | 6858 top AG |
| QM | 6856 自己的 QM | `0x822f8000`（q0），与 BBH/QM 配置分开 | `XBUS`/M9 设计 §4 |
| 线程/向量 | 0 启动、trap 向量、`thr1_entry` | ISA 相同（GEN4 v41），但 6858 上 `trap` 向量位置需实测；不要假设 6856 的 `0x0c/0x18/0x1c` 向量在 6858 同样有效 | 6858 汇编器同 `rnr-asm.py` |

> 关键结论：`rnr_host_bridge.S` 里的 **所有 0x82cxxxxx 地址常量都是 6856 专用，不能直接搬到 6858**；寄存器偏移也因 CNTXT 带洞而移位。内部 ring 指针（如 `r17=0x800`）如果按 RNR_MEM 相对偏移使用，可继续用 `0x800`，但其物理地址变为 `0x82200800` 而不是 `0x82c00800`。

### 3.2 6856 host-bridge 协议（作为 6858 蓝本）

来自 `vendor/.../bcm6856-rnr-offload/runner/rnr_host_bridge.S`：

- **Thread0（RX 轮询）**：
  - 入口 `entry0_pc=0x154`（w85），thread1 `entry1_pc=0x308`（w194），trap 向量 `0x0c`/`0x18`。
  - 读 `R16`（低 16 位）作为 PD 表偏移：`r16` 低 16 位对应 `RNR_MEM` 中 offset `0x140` 处一组 DSPTCHR PD（每条 8B：`w0`=buffer ptr，`w1`=flags）。若 `w1 & 0x8000` 有效，取 `w0 & ~0xf` 作为包在 RNR_MEM 里的位置。
  - 源包在 RNR_MEM 里：`pkt[0..1]` 为发送元数据；`pkt[2..]` 是从 RX 收到的帧（offset +4 起）。`first_bn = pkt[1]`（w1 高 16 位，first buffer number）。
  - 轮询 `r17` 指向的 host RX ring（`0x800..0xbff`，64×16B，`widx` 用 `r21`/`r22` 计算 32-byte 粒度）。每次把 `r12` 作 `idx`、`r13 = idx<<4`，从 RNR_MEM 取 16B 帧并写入 ring：
    - `W0 = (first_bn << 14) | (valid << 30)`（即 `r12=(w1&0xffff)<<14; r13=r12|0x40000000`，随后取 `r13` 高位做 OR）
    - `W1 = (pkt_len << 2) | 0x80000000`（`r9` 在 6856 中是 64×4=0x100，`r9<<2` 得到 0x400，再 `|0x80000000`；注意 6856 代码里 `r9` 的高位来源于 `w2` 的低位）
    - `W2 = (valid << 30) | (src_port << 25)`：`r9 = 0x40000000 | (src_port << 25)`；`src_port` 在 6856 是 `20 + lport_idx`（从 0x14 起）
    - `W3 = 0`
  - 更新 host ring 的 `write_idx += 32` 字节（64B? 见源码 `entry0_rx_done`，`r10` 指向 ring 的 `widx`；实际 host ring 头为 16B 控制块，数据从 +0x10 起，宏 `MB_RX_RING_WIDX`）。
  - 清 DSPTCHR PD 的 valid 位后继续轮询。`ring` 写满时用 `ctx_sleep ...,7` 让出 Runner 给其它线程（`entry0_done` 调 `ctx_sleep`）。
- **Thread1（TX 注入/回收）**：
  - `r8` 指向 TX 描述符区（6856 `0x50` 或 `0xc00` ring），先清 `w0`，再轮询 `w0 & 0x80000000` 等 host 置 valid。
  - 16B TX slot 布局（自定义、不是 stock RDD 格式）：
    - `+0 W1`：`valid` + `pkt_len<<2`（例：81B 帧 → `0x80000144`）
    - `+4 egress word`：`0x20 | (port << 6)`（port 0→0x20，port 1→0x60）
    - `+8 W2`：`valid` + `src_port<<25`
    - `+12 W3`：0
  - 写 `w0=0` 后等下一个 host 包，`ctx_sleep ...,7` 让出 CPU。
- **唤醒**：host 在写完 ring/desc 后写 `CFG_CPU_WAKEUP(+0x04)` = 线程号（6856 是 1）。线程运行完通过 `dma_wr` 写 ITR 或（我们的最小方案）写 RNR_MEM 标志；host 轮询。
- **6858 上不要把 `rnr_host_bridge.S` 的 0x82cxxxxx 值直接照抄**。建议做法：保留微码逻辑，把地址常量全部替换为 6858 值；`entry0_pc=0x154`/`entry1_pc=0x308` 只需与 `CNTXT.r16` 的 `bytePC<<16` 一致即可（`<bytePC>` 是**字节 PC**，不是 word PC；6856 的 `0x154`=word 85）。由于 6858 汇编器生成相同 word 编码，这两个 word 偏移仍可用，但要按你的微码实际布局重算。m9j 的 `entry_pc=0x00180000` 向上取 16 位表示 byte PC `0x18` 所在 64KB 区域；若微码放在 `0x1800` 字节处，需用 `0x18<<16` 且前 0x18 字节到 `0x1800` 间的执行路径必须能到达 body。

### 3.3 由实读出发的 1–2 个最小可验证实验

**实验 A（S2-6a，先做；强烈建议）：host→RNR_MEM ring 写、Runner 读回并回写校验和。**

1. host 把 `0x11223344` 写到 `0x82200120`，`0x55667788` 写到 `0x82200124`（已由 m9j 证明 RNR_MEM 可读写）。
2. host 写 `CNTXT[0]`：
   - `R16 (+0x28) = 0x00180000`（entry byte PC 0x18；用新微码）
   - `R17 (+0x30) = 0x00000800`（指向 `0x82200800` 的 RX ring）
   - `R9 (+0x04) = 0`（自循环，不走 DSPTCHR；若要模拟 DSPTCHR，置 `0x0400 << 16`）
   - `R10 (+0x08) = 0x12`（BB_ID_DISPATCHER_REORDER），其余 0。
3. 微码入口只做：从 `0x82200120/0x82200124` 读两个 word，`sum = 0x6698aaCC`、`xor = 0x44444444`（或任意可计算值）写到 `0x82200130/0x82200134`，再写 `0x82200128 = 0x0000c0de` 完成标志并自旋。**不做任何 DMA/外设访问**。
4. host 写 `0x82280004 = 1`（wake thread0），轮询 `0x82200128`。
5. 通过后，再把 `R17` 换成 16B BE 描述符布局（`0x140..0x14c`），微码把它读到 `0x82200140`，验证字段拆包（`W0` 高 18/valid、`W1 len`、`W2 src_port`）。这是 S2-6b。
6. **最后**才让 Runner 从 `0x82200800` ring 读 64B 帧并 `dma_wr` 到 `BBH_TX` 或写 `UBUS_SLV.ITR` 触发中断。

**实验 B（S2-6c，次选）：Runner 向 BBH_RX0 注入 64B 帧。**
- 6858 没有发现 `BBH_RX` 的显式 inject/loopback 测试寄存器（AG 只有正常配置寄存器），不建议直接在未初始化 BBH_RX 时硬写。可等 S2-6a 闭环成功、并确认 `BBH_RX.ENABLE`/`SBPM` 状态后，再让 host 通过 `BBH_TX` `bb_msg` 路径或 Runner 写 `BBH_RX` PD 模拟收包。首先应做的是 host→MEM ring 的闭环（实验 A）。

---

## 4. 中断与多线程唤醒

### 4.1 GIC SPI 映射与 DTS

- 硬件 SPI = `160 + ring`（6858 RNR RX q0 ring0 → SPI160）。
- M3 探针的 DT 映射代码（**stock 已验证路径**）：
  `port/xrdp/xrdp_m3_probe_main.c:1831-1853`：
  ```c
  a.args[0] = GIC_SPI;
  a.args[1] = 128 + rxq;          /* 160 - SPI_TABLE_OFFSET(32) */
  a.args[2] = IRQ_TYPE_LEVEL_HIGH;
  irq = irq_create_of_mapping(&a);
  ```
  即 **DTS 的 GIC cell 应写 `128 + rxq`**，而不是 `160 + rxq`。
- 当前 DTS `work/m9-build/owrt-crysister/target/linux/bcmbca/dts/bcm96858-bgw320-505.dts:328` 写的是 `interrupts = <GIC_SPI 160 IRQ_TYPE_LEVEL_HIGH>`。若沿用该值，Linux 会申请 hwirq 192（SPI192），SPI160 上不会收到中断；当前驱动 S2-5 的 `platform_get_irq_optional(pdev, 0)`（`bcm6858_xrdp_main.c:1388-1393`）就会拿到错误 IRQ（或静默无中断）。
- 修正建议（代码改动留给实现代理，本文只记录）：S2-5 自测阶段临时用 `irq_create_of_mapping` 按 `128 + rxq` 映射，与 M3 探针一致；或把 DTS 改成 `<GIC_SPI 128 IRQ_TYPE_LEVEL_HIGH>`。注意确认板上 GIC 的 `#interrupt-cells=3` 和 `GIC_SPI` 宏定义（标准 `GIC_SPI=0`，cell 值 = hwirq - 32）。
- IRQ 处理流程（M3 probe 已验证）：`ag_drv_ubus_slv_rnr_intr_ctrl_isr_get(&isr)` → 若 `isr & bit(ring)` → `ag_drv_ubus_slv_rnr_intr_ctrl_isr_set(bit)`（**写 1 清**）→ `atomic_inc`；`xrdp_m3_probe_main.c:2330-2344`。IER 通过 `xrdp_m3_ier_modify()` 设置 bit0（`:2387-2390`）。
- 如果 host ITR 写入读回 bit0 但不产生 GIC：先确认 IER/IER bit0 已开、`ISR` 在清之前为 1、`ISM` 为 1，再确认 DTS cell 修正；最后才查 GIC distributor/route。

### 4.2 多线程唤醒（CFG_CPU_WAKEUP）

- `RNR_REGS.CFG_CPU_WAKEUP` 偏移 `+0x04`；`THREAD_NUM` 字段 bits[3:0]，描述为写该寄存器即向 Runner scheduler 发请求（`XRDP_RNR_REGS_AG.c:130-142,2205-2225`）。
- stock 多处（`rdd_init.c:940`、`rdd_cpu_rx.c:243`、`rdd_scheduling.c`）直接调用 `ag_drv_rnr_regs_cfg_cpu_wakeup_set(core, thread)`，**每次准备好一个线程的 CNTXT（EN、R16/R17 等）后写一次线程号即可，不需要先清**。m9j 实测先写 1 后写 0，thread1 成功（`board-log.md` §4），与这个语义一致。
- 每个线程独立 CNTXT：`CNTXT + thread * 0x80`（6858 带洞，见 §3.1）；线程 N 的入口 `R16 = CNTXT + N*0x80 + 0x28`，需先写 `EN=1`（`+0xc`）再 wake。m9j 的错误是把 entry 写到 `+0x20`（R14），修成 `+0x28` 后才真正设置 R16。
- 线程间不要共用 `R16/R17` 之外的暂存寄存器；6856 host-bridge 通过 `ctx_sleep ...,7` 让出，6858 同 ISA 可继续用，前提是 `trap` 向量和 S2-3/S2-6 的向量表一致。
- m9j 的成功还说明：**若 entry 的 `word0 = jmp body`，即使 R16 指向错误区域，CPU 仍可能从 word0 执行 body**，所以“MEM[0x100]==5a5a1234”不能作为 R16 正确的证据；S2-6a 必须校验 `PC_STS` 中的执行地址（停在 word 23/0x5c 或对应 spin），并同时检查求和/闭环结果。
- BBH/QM 中断（若有）与 RNR `RNR_INTR_CTRL` 不同：BBH 有自身 `BBH_TX`/`BBH_RX` IRQ 状态寄存器，M8 的 GIC 配置只覆盖了 Ring/CPU 中断；S2-6 阶段先只用 `RNR_INTR_CTRL` bit0（ITR→ISR→SPI160）即可，不要混用 `BBH` IRQ。

---

## 5. 与旧设计文档的差异（给 §8 修订用）

- 旧 `M9-stage2-rnr-bbh-design.md` §5 写“ITR 写 1 触发；ISR 写 1 清或写 0 清未定”；实际 AG 语义明确：**ISR write-1-to-clear；ITR 置位后保持 active 直到 software 清 ITR 对应 bit**（`XRDP_AG.h` 同段；M3 探针用写 1 清 ISR）。
- 旧文 §1.3/§2.2 及代码里使用 `+0x20` 作 R16；6858 带洞布局下正确是 **`+0x28`**（R16），thread1 `+0x80+0x28=0xa8`；`+0x20` 是 R14（设计文档 §2.2 表格里已写对，但步骤/代码没同步）。
- DTS `GIC_SPI 160` 与 M3 已验证的 `GIC_SPI 128` 不一致（`160-32=128`）；需在集成时修正。
- m9j 3 个修正偏移（`0xd2a08c`/`0xd2c000`/`0xd2a000`）及唤醒机制见 `M9-stage2-board-log.md` §0、§4；Stage 1.5 实读摘要在同文件 §1。
- 以上均已按“重新注明”形式追加到 `M9-stage2-rnr-bbh-design.md` 的 §8，不改写原文。
