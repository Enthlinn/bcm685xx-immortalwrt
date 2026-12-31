# M9 Stage2c 调研笔记：BBH_RX0 / SBPM / QM 最小初始化、注入实验、RC_QUAD3

> 作者：s2c-research（只读调研）。时间：2026-12-28。依据：`docs/plans/M9-stage2-board-log.md`（m9k–m9n）、
> `port/owrt-test/logs/board-m9n.log`（SNAP 段 strings 行 629–750）、
> `port/rdpa-core/rdp_subsystem/*`、`vendor/broadcom-sdk/rdp/projects/XRDP_CFE/drivers/rdp_subsystem/BCM6858/data_path_init_basic_data.h`、
> `CFE-0034-source/sdkroot/cfe/cfe/board/bcm63xx_ram/src/dev_bcm63xx_eth_impl3.c`、`vendor/broadcom-sdk/shared/opensource/pmc/impl1/pmc_xrdp.c`。
> 未做任何板测/写硬件；所有“预期值”均需在 m9o 实测确认。

## 0. 给 s2c-impl 的 10 行结论

1. **m9n 的“BBH_RX/SBPM/QM 未初始化、不宜硬写”是保守误判**：m9n SNAP 实读值与 CFE `data_path_init_basic` 恢复的 stock 值逐项一致；CFE 已完整跑过 6858 的 stock data_path_init（BBH_RX0 ENABLE=3、SBPM RDY=1、QM ENABLE_CTRL=0x307、FPM POOL1_EN=1、DQM 288 队列全使能）。
2. 这几个块 **不需要 Linux 重新初始化**；唯一缺的软件层是 RNR 微码任务、XLMAC/LPORT/MAC、netdev。
3. 但有一个 **必须先处理的隐患**：CFE 把 DDR 包池硬编码在 **0x0f000000**（`rdp_ddr_pkt_base_virt`），而 Linux DTB 的 `dt_reserved_fpm_pool` 是 **0x38000000..0x3fffffff（128MiB）**，0x0f000000 在 Linux 里是普通可用 RAM（boot log：Memory 764MB）。在把 4 个基址改到 0x38000000 之前，**不要由 host 往 FPM buffer 写帧/不要触发 FPM DMA**。
4. 改基址（stock Linux 路径，4 写）：`QM.FPM_BASE_ADDR @0x82100030 = 0x00380000`、`DQM.BUF_BASE @0x8218005c = 0x00380000`、`BBH_TX.DDRTMBASEL @0x82d0002c = 0x38000000`、`BBH_TX.DDRTMBASEH @0x82d00034 = 0`。改后回读 4 个寄存器确认（或直接按 SNAP 复读）。
5. 最推荐的注入实验（S2-6b）：**Tx via QM CPU doorbell q257**（stock 唯一 CPU→数据面注入通道；M8 已验证）：`BN`（如 0x0100，512B 步长）处写 60B 帧 → 写 `CPU_PD_INDIRECT_WR_DATA_0..3`（`0x82100610..61c`）→ 写 CTRL（`0x82100600 = 257 | (1<<16)`）→ 读回 DONE(bit24)/ERROR(bit25)，再读 QM per-queue 计数（`0x82102000/0x82103000 + 4*q`）与 DQM global `NUM_PUSHED/NUM_POPPED`（`0x8218004c+0x1c/0x20`）。
6. 若 RNR CPU_TX 线程仍在跑（cores1..3 未被 m9n 破坏），PD 会被消费并走 DS 队列 → BBH_TX；否则 PD 停在 q257，DQM NUM_PUSHED/POPPED 不动。两种结果都可判读。
7. 低风险只读对照（最先做）：RNR 探针 `dma_rd` 读 `0x82d0002c`（期望 0x0f000000）、`0x82d00400`（期望 0x00090000）、`0x82d02000`（期望 0x00301216）、`0x82d02c00`（SBPM INIT_FREE_LIST 期望 0x81ffc000）→ 证明 Runner 经 VPB 窗口能访问 BBH/SBPM（m9n 只读了 `0x82d00000`=0=MACTYPE）。
8. **RC_QUAD3**：dev=0x111（quad0..3 = 0x10e..0x111），SR_CONTROL 是 BPCM reg10；`RNR_QUAD+0x570` 是 POWERSAVE_CONFIG（不是复位寄存器），挂总线是因为所在 RC_QUAD zone 仍在 logic reset（zone bit31 reset_state=1 / SR_CONTROL 低 8 位未释放）。m9n 的 SR toggle + ready mask 与 stock `pmc_xrdp_init()` 方向一致，但 stock 是 **6 个 dev 全部无条件 toggle** 且**轮询读回**；m9n 只在 reset_state=1 时 toggle 单个 quad、只 `udelay(100)` 无轮询——建议下轮改成 stock 式（6 dev + 轮询），并把 `bcm6858_quad_ready` 检查覆盖所有 RNR_QUAD 访问。
9. **QM FPM_BASE_ADDR=0xf0000 不是差异**：CFE 恢复数据 `0x82100030=0xf0000` 与 SNAP 一致；0xf0000×256 = 0x0f000000 = BBH_TX DDRTMBASEL，且和 CFE `rdp_ddr_pkt_base_virt=(void*)0x0f000000` 自洽。设计文档里的 0x1e0000/0x1e000000 是旧的猜测（实际 DTB 池 0x38000000）。
10. 到 LAN1 收发的缺口见 §5：RNR 微码任务/线程（最大项）、BBH_TX BBROUTE（存疑）、RNR RX/TX 描述符处理、FPM 回收、XLMAC/LPORT/MAC/DTS IRQ、netdev。

---

## 1. 6858 data_path_init 的 BBH_RX0 / SBPM / QM 初始化：CFE 已做了什么

### 1.1 关键事实：CFE 跑的就是 stock data_path_init
CFE 启动日志（`board-m9n.log` strings 423–439）：
- `FPM_POOL memory allocation (MB) : 128`；`XRDP INIT FPM Address 000000003e000000`；`Toggle reset of XRDP core...`；`data_path_init_basic: Restore HW configuration` + `access_log_restore: 11745 entries processed`。
- CFE `xrdp_init()`（`CFE-0034-source/sdkroot/cfe/cfe/board/bcm63xx_ram/src/dev_bcm63xx_eth_impl3.c:384-437`）：
  - 分配 FPM 池后 **硬编码** `xrdp_init_params.rdp_ddr_pkt_base_virt = (void*)0x0f000000;`（`:437`，注释 `*** FIXME: RDP virtual memory workaround ***`），`fpm_buf_size = 512`（`:438`），`enabled_port_map = 0xFF`（`:439`），`bbh_id_gbe_wan = BBH_ID_NULL`（`:440`）。
  - CFE 的 `RDD_RSV_VIRT_TO_PHYS` 在 `_CFE_` 下是恒等（`port/rdpa-core/rdd/rdd_platform.h:50-60`）→ 硬件 FPM 基址确实等于 **0x0f000000**。
- 恢复数据 `data_path_init_basic_data.h` 共 11745 条写；关键块：
  - `:39-41` QM：`0x82100030=0xf0000`（FPM_BASE_ADDR）、`0x8210000c=0x100100`（FPM_CONTROL）、`0x82100038=0x120000`。
  - `:8439-8445` BBH_TX：`+0x0c=0x20200001`（DDRCFG）、`+0x2c=0x0f000000`（DDRTMBASEL）、`+0x10=0x545`（RNRCFG_1）、`+0x18=0x803ac`（RNRCFG_2）。
  - DQM（`0x8218xxxx`）291 条：`0x8218004c=0x82a00200`（FPM_ADDR）、`0x82180058=0x1`（BUF_SIZE）、`0x8218005c=0xf0000`（BUF_BASE），以及 **288 条** `0x82182008 + q*0x20 = 0x80000000`（q=0..287，末项 0x821843e8）→ **全部队列（含 q128..q223 DS、q256/257/258）CFG 使能位已置 1**。
  - BBH_RX（`0x82d02xxx`）97 条、BBH_TX 31 条、SBPM（`0x82d2cxxx`）52 条、FPM（`0x82a0xxx`）5 条、UBUS_SLV 4 条、UBUS_MSTR 2 条、QM 606 条。

### 1.2 m9n SNAP 实读 vs CFE stock 期望（只列要点）
| 块 | 寄存器 | CFE 写入值（stock） | m9n SNAP | 差？ |
|---|---|---|---|---|
| SBPM 0x82d2c000 | INIT_FREE_LIST +0x00 | 0x81ffc000（base=0, offset=0x7ff） | 0x81ffc000 | 无 |
| SBPM | free list 其它 (+0x04/+0x10/+0x18/+0x20/+0x28/+0x34) | 0x000fc000 / 0x810fc000 / 0x00400000 / 0x00004000 / 0x00004000 / 0x800fc000 | 与 stock 同（SNAP 行 678-679） | 无 |
| SBPM | RDY/BSY | RDY=1 BSY=0（Stage1.5 log） | RDY=1 BSY=0 | 无 |
| FPM 0x82a00000 | CTL/POOL1_EN/STAT2 | 0x00010000, POOL1_EN=1, tokens=62120 | 同 | 无 |
| FPM | POOL1_CFG1/CFG2/CFG3/XON_XOFF | 0x01000000 / 0 / 0 / 0x10001040 | 同 | 无 |
| QM 0x82100000 | ENABLE_CTRL +0x00 | 0x00000307 | 0x00000307 | 无 |
| QM | FPM_CONTROL +0x0c | 0x00100100 | 0x00100100 | 无 |
| QM | FPM_BASE_ADDR +0x30 | 0x000f0000 | 0x000f0000 | 无（见 §1.4） |
| QM | PDFIFO_PTR256 +0x6400 | 0x00000808（m9n）/ 0x909（早轮） | 0x808 | 无/以 CFE 数据为准 |
| DQM 0x8218004c | FPM_ADDR/BUF_SIZE/BUF_BASE | 0x82a00200 / 1 / 0xf0000 | 未打印 SNAP，但 CFE 数据如此 | 无 |
| DQM | CFGB[q] 全 288 队 | 0x80000000（ENABLE bit31） | 未读，按 CFE 数据应仍为 1 | 无 |
| BBH_RX 0x82d02000 | BBCFG +0x00 | 0x00301216 | 0x00301216 | 无 |
| BBH_RX | DISPVIQ +0x04 | 0x00000004 | 0x4 | 无 |
| BBH_RX | SDMACFG +0x20 | 0x00000808 | 0x808 | 无 |
| BBH_RX | MIN/MAXPKT (+0x24..2c), +0x30/+0x34 | 0x40404040 / 0x5ee05ee / 0x5ee05ee / 0x12 / 0 | 同 | 无 |
| BBH_RX | ENABLE +0x3c | 0x00000003（PKTEN|SBPMEN） | 0x3 | 无 |
| BBH_RX | PERFLOWTH +0x44 / +0x64 | 0x000000ff / 0x0000000f | 0xff / 0xf | 无 |
| BBH_RX | CLK gate +0x78 | 0x0f200f01（bypass=1） | 0x0f200f01 | 无 |
| BBH_TX 0x82d00000 | MACTYPE +0x00 | 0（EMAC） | 0 | 无 |
| BBH_TX | BBCFG_1 +0x04 / BBCFG_2 +0x08 | 0x17301614 / 0 | 0x17301614 / 0 | 无 |
| BBH_TX | DDRCFG_TX +0x0c | 0x20200001 | 0x20200001 | 无 |
| BBH_TX | RNRCFG_1 +0x10 / RNRCFG_2 +0x18 | 0x00000545 / 0x000803ac | 同 | 无 |
| BBH_TX | DMACFG +0x20 / SDMACFG +0x24 | jest 0x00100400 / 0x00100400 | 同 | 无 |
| BBH_TX | SBPMCFG +0x28 | 0x00000c02 | 0xc02 | 无 |
| BBH_TX | DDRTMBASEL +0x2c / DDRTMBASEH +0x34 | 0x0f000000 / 0 | 同 | 无 |
| BBH_TX | DFIFOCTRL +0x3c | 0x1805fcbf | 0x1805fcbf | 无 |
| BBH_TX | BBROUTE +0x44 / Q2RNR +0x48 | 0 / 0 | 0 / 0 | 无（stock 默认即 0；g_lan_queue_to_rnr={RNR0,RNR0}，`data_path_init.c:131`） |
| BBH_TX | PDBASE +0x400 / PDSIZE +0x448 | 0x00090000 / 0x00080008 | 0x00090000 / 0x00080008 | 无（`board-m9n.log` DEC 行 741-742；PDSIZE 实际地址 0x448，设计文档写 0x450 应更正） |
| BBH_TX | PDEMPTY / TXTHRESH / EEE / TS | 1 / 0x009f015f / 1 / 1（+0x604..0x610） | 同 | 无 |
| BBH_TX | DBG 计数 +0x700.. | 全 0 | 全 0 | 无 |

**结论：m9n 的“未初始化”不成立**；SNAP 已是 stock CFE data_path_init 状态。stock `data_path_init.c` 中的 `fpm_init()`（`:648-690`）、`dqm_init()`（`:1893-1908`）、`qm_init()`（`:1910+`）、`bbh_rx_init()`/`bbh_rx_cfg()`（`:469-612`）、`bbh_tx_init()`（`:980-1090`）的产物就是这些值，全部由 CFE 恢复数据灌入（11745 条写），无需 Linux 重做。

### 1.3 若要从零初始化（仅作参考/校验顺序）
stock 顺序（`data_path_init.c:2494-2495` 附近及 §2 的清单）：BPCM 上电（XRDP 0x10c、XRDP_QM 0x10d、RC_QUAD0..3 0x10e..0x111）+ SR_CONTROL 释放 → 时钟门控 bypass → `sbpm_init`（INIT_FREE_LIST=0x81ffc000、RDY）→ `fpm_init`（XON_XOFF=`0x10001040`、INIT_MEM=1 轮询、POOL1_EN=1、INTR_STS/MSK）→ `dqm_init`（FPM_ADDR=0x82a00200、BUF_BASE、BUF_SIZE）→ `qm_init`（ENABLE_CTRL=0x307、FPM_BASE_ADDR、FPM_CONTROL、PDFIFO_PTR）→ `bbh_rx_cfg`（BBCFG/SDMACFG/SBPMCFG/ENABLE）→ `bbh_tx_init`（MACTYPE/RNRCFG/DMACFG/SDMACFG/DDRCFG/DFIFO/TXTHRESH/PDBASE/PDSIZE/EEE/TS）→ `dma_sdma_init` → `ubus_bridge_init` → RNR 线程配置。**M9 现状：上述全部已完成（CFE），Linux 不应重复写**。

### 1.4 FPM 基址与池的两个重要澄清
- **QM.FPM_BASE_ADDR 字段**（`XRDP_QM_AG.c:1646-1658`）："32-bit MSBs out of 40-bit address. Multiply by 256." → `0xf0000 << 8 = 0x0f000000`，与 BBH_TX DDRTMBASEL=0x0f000000、CFE `rdp_ddr_pkt_base_virt=0x0f000000` 三处自洽。**所以 SNAP 的 0xf0000 就是 stock 值，不是和 “0x1e0000” 的差异**；0x1e0000 来自设计文档对 `0x1e000000>>8` 的猜测。
- **boot log 实际预留**（`board-m9n.log` strings 510-516）：
  - `dt_reserved_fpm_pool 0x38000000..0x3fffffff`（128MiB，map non-reusable）——这才是 Linux DTB 的 FPM 池；
  - `dt_reserved_cfe_rdp 0x01000000..0x03ffffff`（48MiB nomap）；
  - **0x0f000000..0x10ffffff 没有任何预留**，而 CFE 把 FPM/DQM/BBH_TX 硬件基址设在这里（FPM BN 地址 = base + bn×512，最大 65536×512=32MiB：`rdp_drv_fpm.c:166-170`、`rdp_drv_fpm.h:45-52` fpm_buf_size=512、`dev_bcm63xx_eth_impl3.c:438`）。Linux 可用 764MB 里包含这段 → **host 往 FPM 写帧或让 BBH/QM DMA 读写 0x0f000000 会踩 Linux 内存**。这是 S2-6b 前必须解决的第一风险。
  - 处理方案（二选一）：
    - **A（不改硬件，推荐先做）**：DT 增加 reserved-memory `0x0f000000, size 0x02000000`（32MiB，`no-map` 或 `reusable` 均不行，要 map non-reusable），随后 host 用 `memremap`/`phys_to_virt(0x0f000000 + bn*512)`；硬件保持 CFE 状态零改动。
    - **B（stock Linux 式）**：把数据面基址改到已预留的 0x38000000：`QM.FPM_BASE_ADDR=0x00380000`、`DQM.BUF_BASE=0x00380000`、`BBH_TX.DDRTMBASEL=0x38000000`、`BBH_TX.DDRTMBASEH=0`（4 写；建议先确认 BBH_TX/RX 无活跃 DMA）。FPM 空闲链表/BN 数与基址无关，无需改 FPM。改完 SNAP 回读确认。注意 RNR 的 UBUS decode win0 覆盖整个物理空间（S2-5 已配 win0 attr=0x000a1e02），因此 host 对 0x38000000 的访问不受影响。

---

## 2. “BBH_RX/SBPM 未初始化不宜硬写”具体指什么 / 安全写风险

- m9n 阶段的谨慎（`board-log.md:288`）基于“BBH_RX/SBPM 还没初始化”；但 SNAP 证伪。真正存在的风险只剩三类：
  1. **DDR 包池落在 Linux 普通 RAM（0x0f000000）**：任何激活 FPM/DDR DMA 的动作（QM doorbell 里非 drop 的 PD、BBH_RX 收包、BBH_TX 发包）都可能读写这段内存。→ 在方案 A/B 落地前，只做**纯寄存器读写/无 DMA 的探测**。
  2. **直接写正在运行的块**：BBH_TX/RX、QM、SBPM 当前都处于 CFE 置好的使能态（BBH_RX ENABLE=3、DQM 全队列使能、QM 0x307、SBPM RDY=1）。乱写 ENABLE/CFG 可能让内部状态机不一致（如 BBH_RX sdma/free-list 指针）。**不要清 ENABLE、不要重置 SBPM INIT_FREE_LIST、不要动 DQM CFGB**——除非准备整块按 stock 顺序重来且先停 RNR/时钟。
  3. **RNR cores 1..3 状态未知**：m9n 只停/写 Core0（`bcm6858_xrdp_main.c:1564-1675`、CNTXT/INST/MEM 均 Core0），若 INST 是按核独立的（`core*0x20000` 注释 `:23`），cores 1..3 仍在跑 CFE 的 stock RNR 固件/线程；若共享则已被覆盖。**先读 RNR cores 1..3 的 PC/IDLE/GLOBAL_CTRL 再决定**（只读，安全：RNR_REGS+core*0x1000 或 quad 内）。若它们仍在跑 stock 线程，q257 doorbell 可能被真实消费；否则不会。这一未知直接决定 §3 实验 #1 的预期。
- **安全写序（若必须写 BBH/QM）**：
  1. 先只读 SNAP 当前值（已具备 m9n 的函数）。
  2. 停机路径：`BBH_RX.ENABLE=0`（0x82d0203c）、`BBH_TX?`（BBH_TX 无显式 ENABLE；以 BBROUTE/Q2RNR/PD 队列空 + RNR 线程停为条件；至少确认 `PDEMPTY=1`、`DQM NUM_PUSHED==NUM_POPPED`）、`QM.ENABLE_CTRL=0`（0x82100000）——**在没确认 RNR 线程停止前不建议做**。
  3. 写配置（基址等）→ 回读核对 → 恢复使能（QM ENABLE_CTRL=0x307，BBH_RX ENABLE=3）。
  4. 只读测试寄存器优先：BBH_RX BBCFG/ENABLE/SDMACFG、SBPM INIT_FREE_LIST/RDY、QM ENABLE_CTRL/FPM_*、DQM CFGB[q] 都是可读的；写测试只碰“读回可验证且无副作用”的：例如 QM `CPU_PD_INDIRECT_CTRL`（写 cmd 前先读 DONE/ERROR 基线）或 BBH_TX `CLK_GATE_CNTRL` 的 bypass 位（m9n 已做过）。

---

## 3. 最小 BBH 注入实验（S2-6b）

### 3.1 首选：#1 TX via QM CPU doorbell（q257）
依据：stock 里 CPU/host 往数据面注入的**唯一合法通道**就是 QM CPU indirect port + 16B `RDD_CPU_TX_DESCRIPTOR`（M8 `port/xrdp/xrdp_m3_probe_main.c:2021-2060` 的 `xrdp_m3_tx_frame_port()` 在同一颗 6858 上跑通；DHD 也走它）；`bbh_rx`/`bbh_tx` 无 stock 暴露的“注入/loopback 测试位”（BBH_TX BBROUTE=0、无 loopback 字段；BBH_RX RXRSTRST 为复位态位）。脚本：

**(0) 前置检查（只读）**
- 读 RNR cores 1..3 GLOBAL_CTRL/PC/IDLE，记录是否在跑（见 §2-3）。
- 读并记录：`QM.TOTAL_VALID_COUNTER[257] @0x82102000+4*257`、`QM.DQM_VALID_COUNTER[257] @0x82103000+4*257`（0x82102404 / 0x82103404）、`DQM.NUM_PUSHED @0x8218004c+0x1c=0x82180068`、`NUM_POPPED @0x8218006c`、`DQM CFGB[257] @0x82184028`（期望 0x80000000）。
- 确认 FPM 调用前先把包池安全化（§1.4 A 或 B）。

**(1) 准备帧（host，在 FPM 池内）**
- BN 选一个未被占用的小号（如 `0x0100`；FPM tokens≈62120，BN<62120 安全；测试后不 free 也不影响）。
- 帧内容：dst `ff:ff:ff:ff:ff:ff`、src=板 MAC `20:78:52:c9:7d:37`、ethertype 0x0800（或 0x0806 ARP 更容易被对端看到）、payload 填充；长度 60B。写物理 `fpm_base + BN*512`（`fpm_base`=0x0f000000 方案 A 或 0x38000000 方案 B）。注意 D-cache：写前/后 `dma_wmb()`，必要时按 `rdp_drv_fpm.c:176-188` 做 `FLUSH_FPM_RANGE`（对 0x0f000000 的 `virt_to_phys` 段做 clean，或写后 `__clean_dcache_area`）。

**(2) 写 16B 描述符（LE，4 个 32-bit 字，手工拼避免位域端序）**
`RDD_CPU_TX_DESCRIPTOR_DTS`（`rdd_data_structures_auto.h:10612-10682`、`:10696-10767`）：
- W0 = `(1<<31)` valid | `(first_level_q & 0x1ff)<<22` | abs_data1(0)
- W1 = `(len & 0x3fff)` packet_length | `abs_data0(0)<<14`
- W2 = `(bn & 0x3ffff)` buffer_number_0 | `(wan_flow_source_port & 0xff)<<18` | `1<<26` lan | `0<<27` reserved1 | `0<<28` do_not_recycle | `0<<29` color | `0<<30` flag_1588 | `0<<31` drop
- W3 = `(bn1=0)` | `(payload_offset=0)<<18` | `0<<29` abs | `0<<30` target_mem | `0<<31` agg_pd
- `first_level_q`：DS 队列 = `ds_start + tx_port`。6858 默认 US=128、DS=96（`rdp_drv_qm.c:80-121`；`rdd_data_structures_auto.h:7755-7756`：`QM_QUEUE_US_DEFAULT_QUANTITY=128, QM_QUEUE_DS_DEFAULT_QUANTITY=96`）→ `ds_start=128`（CFE `_CFE_` 下无 EPON 区间；`rdp_drv_qm.c:110-121`），DS 队列 128..223。**LAN1 对应的 `tx_port` 需由 M8 映射确认（未知；先试 128，再 129..131）**。`wan_flow_source_port = tx_port+1`（M8 传 `port+1`）。
- `QM_QUEUE_CPU_TX_EGRESS=257`（`rdd_data_structures_auto.h:7759`）；`QM_QUEUE_CPU_TX_INGRESS=258`（`:7760`，不是本实验要用的）。

**(3) 写 QM 间接端口（MMIO，QM block 0x82100000）**
- 载荷：`writel(W0, 0x82100610)`, `W1@0x82100614`, `W2@0x82100618`, `W3@0x8210061c`（`QM_CPU_INDR_PORT_CPU_PD_INDIRECT_WR_DATA_0..3_REG_OFFSET=0x610..`，`XRDP_AG.h:14985` 起）。
- 门铃：`writel((257 & 0x1ff) | (1u<<16), 0x82100600)`（`QM_CPU_INDR_PORT_CPU_PD_INDIRECT_CTRL_REG_OFFSET=0x600`，`XRDP_AG.h:14980`；CMD=1 write，bit16-17；QUEUE_NUM bit0-8 `:983-996`）。
- 轮询 0x82100600 的 DONE(bit24=0x01000000) 与 ERROR(bit25=0x02000000)（`XRDP_AG.h:1003+`；M8 `drv_qm_cpu_tx` 后 `xrdp_m3_diag_qm_indir_ctrl("tx",false)` 即读它）。期望 DONE=1 ERROR=0。注意：DONE/ERROR 可能是写前清除/写后读清，按 M8 的 `rdp_drv_qm.h:240-289` 顺序照抄即可。

**(4) 预期现象与判读**
- host 写后：`DONE=1, ERROR=0` → CPU→QM indirect 通路 OK（这本身即 S2-6b 的一半）。
- `QM.DQM_VALID_COUNTER[257]` 递增（或 `TOTAL_VALID_COUNTER[257]` 变 1）→ PD 已进入 DQM 队列 257。
- 若 RNR CPU_TX 线程在跑：q257 被消费 → `DQM_VALID_COUNTER[257]` 回落 0、`NUM_POPPED` 上升、目标 DS 队列 valid 计数（`0x82102000+4*first_level_q`）出现脉冲 → 后续 BBH_TX 计数（`0x82d00700+` SRAMPD/DDRPD/STSCNT/MSGCNT）或 LAN 端口 TX 计数变化；对端/抓包应看到一个 src=20:78:52:c9:7d:37 的 60B 帧从对应 LAN 口发出。
- 若 RNR 线程不在：PD 停在 q257（valid=1），DONE 仍可能=1；此时**不要**继续塞第二个 PD（防队列堆满）；改用“确认 RNR 线程状态 → 由我们自己的 host-bridge 微码在 Core0 挂 CPU_TX_EGRESS 线程”路线。
- 常见失败：ERROR=1 → 队号/端口/QM 状态问题；DONE 永不置位 → QM 时钟/使能或地址错；valid 增但无 BBH_TX 计数 → DS 队列 `first_level_q` 错（换 128..131）、或 BBH_TX BBROUTE=0 导致丢包（待查 stock 是否运行期设 BBROUTE；`data_path_init` 中未见设置，CFE 恢复值也是 0，推测 BBROUTE=0 是 NOP/直通或由 RNR 微码写，需由 m9o 的 RNR 线索确认）、或 TX 端口/XLMAC 未使能。

**(5) 配套微码（与 M8 一致，仅作备用）**
若 cores1..3 不消费 q257，则让 Core0 微码实现 CPU_TX_EGRESS 的极简版：轮询 q257 valid → 从 RNR_MEM/DQM 取描述符 → 按 `first_level_q` 进 DS 队列（需要 QM CPU pop/reorder 寄存器语义）。这属于后续阶段，先不做。

### 3.2 备选（不碰 DDR，最低风险）：RNR 只读探针 + 寄存器写入见证
- 探针 `dma_rd`：`0x82d0002c`→期望 0x0f000000；`0x82d00400`→0x00090000；`0x82d02000`→0x00301216；`0x82d0203c`→0x3；`0x82d02c00`→0x81ffc000；`0x82100000`→0x307；`0x82100030`→0xf0000；`0x82184028`→0x80000000。若这些读回正确，则证明 Runner 经 VPB 窗口能看到 BBH/SBPM/QM（比 m9n 只读 0x82d00000=0 更有说服力）。
- 写见证（谨慎）：RNR `dma_wr` 写 BBH_TX `CLK_GATE_CNTRL +0xb8` 的 timer 位（0x0f200f01→0x0f20c801 之类，已在 m9n 由 host 做过，可回读验证）或 QM `CPU_PD_INDIRECT_CTRL` 写一个 queue 不存在的读命令（cmd=2 read，q=某个空队，读回 RD_DATA 全 0/错误）。只证明 dmawr→外设寄存器可达，不产生数据面动作。
- RX 方向（host 预置 RX ring 描述符）不建议现在做：BBH_RX SNAP 只读了 +0x0..0x78；RX ring/PD 基址在 +0x400 区未 dump（CFE 数据里 0x82d02xxx 仅 97 条，集中于 +0x0..0x78 与 +0x3xx..?），且需要 SBPM free-list/RNR RX 线程配合；预期收益低。

### 3.3 为什么不用 TX 方向直接写 BBH_TX 寄存器
stock 无 CPU→BBH_TX 寄存器注入位；BBH_TX 的 PD FIFO 由 RNR 的 DS_TM 线程按 DS 队列填充（PDBASE/PDMARK 为状态，不是提交口）。直接改 PDBASE/Q2RNR 只会破坏 RNR 状态。

---

## 4. RC_QUAD3 冷启动上电路径

### 4.1 对应关系
- BPCM dev：`XRDP=0x10c`、`XRDP_QM=0x10d`、`RC_QUAD0=0x10e`、`RC_QUAD1=0x10f`、`RC_QUAD2=0x110`、`RC_QUAD3=0x111`（`bcm6858_xrdp_main.c:680-687`；m9n log 行 2.064-2.096）。SR 即各 dev 的 `SR_CONTROL`（BPCM reg 10，`BPCM_REG_SR_CONTROL=10`）；zone0 = reg 16（`bcm6858_xrdp_main.c:201-212`）。RC_QUAD3 对应 quad3 的 RNR/RC 寄存器块（`RNR_QUAD3` = 0x82288000 + 3*0x100000 的 quad regs 区 + RNR_QUAD+0x570 等在 `0x82288000+q*0x100000`？见 `XRDP_OFF_RNR_QUAD_REGS=0x288000` + `q*0x100000`，实际 0x82b88000? 需以驱动宏为准：`XRDP_OFF_RNR_QUAD_REGS + q*RNR_QUAD_STRIDE`，`:102` 注释 `0x82288000 + quad*0x100000` 系驱动注释，其 `priv->xrdp` 基址需核对）。
- `RNR_QUAD+0x570` = **POWERSAVE_CONFIG**（`TIME_COUNTER[7:0]`、`ENABLE_POWERSAVE_CORE_0..3[11:8]`），`+0x574` = POWERSAVE_STATUS（design doc §2-6、`board-log.md:136,170`）。**不是复位寄存器**。

### 4.2 为什么会挂总线
- `RC_QUAD3` zone0 冷启动偶发 OFF（m9m）；只置 zone 的 `pwr_up_req|mem_pwr_ctl_en|dpg_ctl_en|blk_reset_assert` 后，zone 的 `reset_state`（bit31）仍=1，块仍在 logic reset；此时访问该 quad 域内任何寄存器（包括 `RNR_QUAD3+0x570`）→ UBUS 无应答/挂死。m9m 末行即 `RNR_QUAD2+0x570 ok` 之后 `RNR_QUAD3+0x570` 挂死（`board-log.md:266-271`）。
- 释放方法是 BPCM `SR_CONTROL` 的低 8 位：stock `pmc_xrdp_init()`（`vendor/broadcom-sdk/shared/opensource/pmc/impl1/pmc_xrdp.c:123-175`）在 PowerOnDevice 6 个 dev 之后，对每个 dev：`Read sr; reg &= 0xFFFFFF00; Write`（清低 8 位，侵入复位）→ 之后 `Read sr; reg |= 0xff; Write`（释放）。注意 stock 对 XRDP_QM 的第二次写是字面 `0xff`（`:141` 附近），是个 quirk。
- stock 还做 `ubus_master_set_token_credits(RQ0..RQ3, 20, 1)`（`pmc_xrdp.c:177-181`），对应 m9n S2-5 里补写的 `token[1]/[20]/[32..35]` 与路由表（m9n log 2.266-2.552）。

### 4.3 m9n 做法与 stock 的差异（`bcm6858_xrdp_main.c:1356-1436`）
- 相同：清低 8 位→写→置 0xff→写（`sr0&~0xff` → write → `sr1|0xff` → write），再做 zone 读回并检查 `PWR_ON && !RESET_STATE`；把未就绪 quad 从 `bcm6858_quad_ready` 剔除，Core0 不 ready 则中止。
- 差异/可改进：
  1. stock 对 **6 个 dev 全部无条件**做 `sr_control` 清-放；m9n 只对 `reset_state=1` 的 RC_QUAD 做，且不碰 XRDP/XRDP_QM。m9n 本轮因所有 zone 已 ON 且 reset_state=0 未触发，冷启动时 XRDP/XRDP_QM 若也 rest_state 残留则无保护 → 建议冷启动一律对 6 个 dev 执行 stock toggle。
  2. stock 每次写后轮询读回（清低 8 位后 10×10ms 轮询相等；置 0xff 后 100×10ms 轮询相等）；m9n 仅 `udelay(100)` + 单次读。冷启动电源稳定时间可能更长 → 建议改成轮询（fail 后仍降级为 quad mask）。
  3. stock 顺序：PowerOnDevice 全部 6 个 → 清所有 SR → 放所有 SR → 设置 RQ token credits。m9n 是每个 zone 单独 power-on 后立即 toggle 该 quad；只要 `bcm6858_quad_ready` 覆盖所有 RNR_QUAD 访问（含 `+0x570` 与 S2-5 的 RNR_QUAD 读）就没问题；核对驱动中是否所有 `RNR_QUAD` 访问都判 mask（S2-5 里 `readl(qb+0x440/500/570)` 目前应加 `if (quad_ready & BIT(i))`，否则若某 quad 不可用仍会碰它 → **需确认**）。
  4. `SR_CONTROL` 写回值：m9n 用读-改-写（保留高位）；stock 在清步骤保留高位，置步是 `reg|0xff`；一致。m9n 的 0x10c 写测试仅读回原值（无副作用）。
  5. 冷启动 quad3 OFF 概率/原因：`PowerOnDevice` 在 CFE 上电时会一起上电；偶发 OFF 可能是 CFE `pmc_xrdp_init` 的 `sr_control` 对 XRDP_QM 写字面 0xff / 时序或电源时序边界；我们的防护覆盖即可（属环境偶发，无需深究根因）。m9n 本轮未复现，下轮多冷启动验证。

---

## 5. 到 LAN1 收发（ping）还差什么

| # | 缺口 | 状态 | 证据/备注 |
|---|---|---|---|
| 1 | BPCM 上电 + SR 释放（RC_QUAD0..3、XRDP、XRDP_QM） | 已有（m9n；建议按 §4.3 补成 stock 式） | `bcm6858_xrdp_main.c:1298-1436` |
| 2 | UBUS: UBUS_SLV VPB/APB base/mask、UBUS_MSTR EN/HYST、RQ0..3 token+路由+decode win | 已有（S2-5） | `bcm6858_xrdp_main.c:1074-1200`；m9n log |
| 3 | BBH_TX0 / BBH_RX0 寄存器配置 | 已有（CFE stock 值）；无需重写 | §1.2；`data_path_init_basic_data.h` |
| 4 | SBPM free-list/RDY | 已有（RDY=1） | SNAP |
| 5 | QM ENABLE_CTRL/FPM_BASE/FPM_CONTROL；DQM 288 队列使能 | 已有（CFE）；**FPM/DDR 基址需安全化（方案 A/B）** | §1.4 |
| 6 | FPM 池/BN 访问 + 回收（host 侧） | 待做（最小：BN 选择 + 写帧；完整：FPM alloc/free 轮询） | `rdp_drv_fpm.c:85-170`；`fpm_init` XON_XOFF/POOL1_EN |
| 7 | RNR 微码：Resident 任务、线程表镜像（IMAGE_0 等 RNR_MEM 表）、线程调度配置 | 未知/待做（m9n 仅 Core0 host-bridge；cores1..3 状态未确认） | §2-3；`RNR_REGS` SNAP 值（+0x24=0x8000002e 等）是否仍有效待查 |
| 8 | RNR CPU_TX_EGRESS 线程（q257 消费）、DS_TM/DS 队列 → BBH_TX 映射 | 未知/待做（S2-6b 的核心问题） | §3.1；stock 线程/任务：`data_path_init.c:980-1063`（bbh_tx_init 的 rnr task 号） |
| 9 | BBH_TX BBROUTE（当前 0）与 BBH_TX 使能/队列唤醒 | 未知（先确认 BBROUTE=0 在 stock 运行态是否允许发包） | 需看 `rdpa_tc`/`rdpa_emac` 对 `BBROUTE` 的运行时设置；`rdp_drv_bbh_tx.c` 未见 bbroute setter |
| 10 | BBH_RX RX ring/描述符基址（+0x400 区未 dump）、RNR RX 线程 | 未知/待做 | 若做 RX 注入需先 dump BBH_RX+0x400..+0x700 与 SBPM 队列 |
| 11 | RNR→QM/BBH DMA 地址映射（VPB 窗口、DDR decode win、FPM window） | 部分（S2-5 已配 win0/win1；m9n dma_rd 0x82d00000=0 与 MACTYPE=0 一致，非不可达；§3.2 可复核） | `bcm6858_xrdp_main.c:1130-1160` |
| 12 | XLMAC（LAN 口 MAC/流控/使能）、LPORT（0x82d30000?） | 未知/待做 | M8 经验可复用；需对照 CFE `MAC and PHY Init`（log 行 441-443）与 stock rdpa `rdpa_emac` 初始化 |
| 13 | DTS：中断 `GIC_SPI 128`（virq15）已加；FPM/RNR_TBLS/DHD 预留内存已存在（boot log 510-516） | 已有 | m9n DTS；RDP 存量与 `memory-region` 引用需核对 |
| 14 | netdev 驱动（bcm6858_xrdp 从 probe-only 到 net_device 注册、TX/RX NAPI、PHY/MDIO、ethtool） | 待做 | 后续 Stage3 |
| 15 | 多队列/多核 RNR 使能策略（stock 会 enable 多个 core；m9n 只启用 Core0） | 设计决定/待做 | 设计文档 §2-10；Phase1 可先单核 |

**最短可验证路径（建议）**：S2-6b 先做 §3.2 只读对照（1 轮，零风险）→ 同轮落地 §1.4 方案 B（4 写改基址 0x38000000）或方案 A（DTS 预留）→ 做 §3.1 doorbell 实验（读 DONE/ERROR + q257 计数，判读 RNR 是否在消费）→ 再决定是补 RNR 微码线程还是先做 XLMAC/LPORT/MAC。**在基址未安全化前，任何引起 FPM/DDR DMA 的操作都必须避免**。

---

## 6. 证据索引（文件:行）
- 设计/日志：`docs/plans/M9-stage2-rnr-bbh-design.md`（§2、§4、§7、§8.5-8.6）、`docs/plans/M9-stage2-board-log.md:130,136,142,160,170,266-288`、`port/owrt-test/logs/board-m9n.log`（strings 423-439 CFE、510-516 预留、614-750 SNAP/DEC）。
- CFE 基址与恢复：`CFE-0034-source/sdkroot/cfe/cfe/board/bcm63xx_ram/src/dev_bcm63xx_eth_impl3.c:384-440`；`vendor/broadcom-sdk/rdp/projects/XRDP_CFE/drivers/rdp_subsystem/BCM6858/data_path_init_basic_data.h`（`:39-41`、`:8439-8445`、`:2399-2977` DQM）。
- data_path_init：`port/rdpa-core/rdp_subsystem/data_path_init.c:131`（queue_to_rnr）、`:469-612`（bbh_rx_cfg）、`:648-690`（fpm_init）、`:980-1090`（bbh_tx_init）、`:1893-1938`（dqm_init/qm_init）、`:2494` 起调用顺序。
- AG/驱动：`XRDP_AG.h:14980-15010`（CPU indr port）、`:15065,15070`（QM 计数 RAM 0x2000/0x3000）、`:17699-17760`（BBH_TX）、`XRDP_QM_AG.c:1646-1658`（FPM_BASE_ADDR 描述）、`XRDP_DQM_AG.c:1574`（DQM_BLOCK=0x8218004c）。
- 驱动函数：`rdp_drv_qm.h:240-289`、`rdp_drv_qm.c:80-121,155`、`rdp_drv_bbh_tx.c:67-105,128-178`、`rdp_drv_fpm.c:85-170,176-188,297`、`rdp_drv_fpm.h:45-52`、`rdd_data_structures_auto.h:7755-7760,10612-10682,10696-10767`。
- BPCM 上电：`vendor/broadcom-sdk/shared/opensource/pmc/impl1/pmc_xrdp.c:79-181`。
- 驱动：`work/m9-build/owrt-crysister/target/linux/bcmbca/files-6.18/drivers/net/ethernet/broadcom/bcm6856_xrdp/bcm6858_xrdp_main.c:680-690,1070-1215,1290-1490,1564-1675`。
- M8：`port/xrdp/xrdp_m3_probe_main.c:2021-2060`。
