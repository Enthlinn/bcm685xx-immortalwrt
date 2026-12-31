# M9 Stage3b RX 调研：stock fw 路线（只读调研，2026-12-28）

范围：只做源码/既有日志调研，不改源码、不构建、不上板。所有结论给出文件:行号；无法从源码或既有日志证明的点明确标注 **待实验**。
相关文档：`docs/plans/M9-stage3-port-map.md`、`docs/plans/M9-stage2-board-log.md`、`docs/plans/M9-stage2c-research-notes.md`、`docs/plans/M8-stageB-netdev-results.md`、`M8-WRAPUP.md`。

> **⚠ 口径更正（2026-12-29 m9w26 实测定案；历史原文保留）**：本文写于 m9w8 之前，当时把 LAN1 的 RX flow 记作 **295**。按 CFE 源码与 m9w26 实测：**LAN1 flow=289（vport=1）**，**295 属于 port4（vport=4）**；`RX_FLOW[n]` @ core1 MEM `0x82220000+2n`，`n=256+BB_ID_RX`，`m1+0x23e/0x242/0x246/0x24a/0x24e` = `0x0000/0x0800/0x1000/0x1800/0x2000` → vport 0/1/2/3/4。文中针对 LAN1 的 “flow 295 / `RX_FLOW[295]` / 写 `0x8222024e` / H1 vport=9” 等均应读作 “flow 289 / `m1+0x242`”。实际最终实现**未改写 flow 表**（CFE 已把 289/291/293 配成 vport 1/2/3 且 `VPORT_TO_CPU_OBJ=0`，CPU trap 路径天然成立），驱动仅消费 ring0。多口完成情况见 `M9-WRAPUP.md` §0.1、`m9-multiport-recon.md` §5.5。

---

## 0. 结论摘要（先看这里）

1. **板上 CFE 加载的 stock 固件是 XRDP_CFE 精简工程这套**（v2.4.0.00000，image0/1/2 分别载到 core0/1/2）：
   - `CFE-0034-source/sdkroot/rdp/projects/XRDP_CFE/firmware_bin/runner_fw_0.c`（DS_TM，8192 字，444 个非 NOP）、`runner_fw_1.c`（CPU_RX/CPU_RX_COPY，627 非 NOP）、`runner_fw_2.c`（CPU_TX，352 非 NOP）。
   - CFE 每次启动在 `dev_bcm63xx_eth_impl3.c:461` 调 `data_path_init_basic()`，后者用 `access_log_restore()` 回放 `data_path_init_basic_data.h` 中的 11745 条表项；m9j 读回的 core0 INST 内容（`0x06800006 0xfc000000 0xfc000000 0x06800023 ... 0x3212a642 0x3222a683`）与 `runner_fw_0.c` 逻辑字逐一相等（表里的非 NOP 值以字节交换形式存储，因为 CFE 写寄存器/内存带 swap；driver 用 `bcm6858_be32_write(addr, fw[i])` 写逻辑字即可复现板上字节）。
   - CFE 启动只做 `data_path_init_basic`（把 RDD 表/CNTXT/INST、RNR regs、QM g0/g3/g8、BBH_TX/RX 恢复为 stock），**不建 host ring/feed ring**（建 ring 的代码在 CFE eth 的运行时 `cpu_ring_and_scheduler_init()`，不在 basic restore 表里：`dev_bcm63xx_eth_impl3.c:255-350`）。

2. **M8 用的不是 CFE 这套固件，也不是 CFE 这套表布局**：
   - M8 加载的是 `port/rdpa-core/rdp_subsystem/runner_fw_0..4.c`（PON_6858 族，版本 2.4.0.168516，$Change: 168634$，913 个非 NOP），由 M8 自己的 `data_path_init()`（`port/xrdp/gen-src/rdp_subsystem/data_path_init.c:1190`）→ `drv_rnr_load_microcode()`（`port/rdpa-core/rdp_subsystem/rdp_drv_rnr.c:138-205`）载到全部 16 核；其后 M8 还跑了完整 PON RDD 的 `rdd_data_structures_init`/`rdd_proj_init`（含 vport_cfg、default-flow context、ARL/bridge hash、flow cache 等新表）。
   - **因此 M8 的表地址/队列组值与 CFE stock 固件不通用**：例如 M8 的 QM group4 是 `0x2480/0x23c0`（PON fw image2 的 FIFO 表地址 `0x12400/0x11e00 >> 3`），而 CFE stock image2 的是 `0x1640/0x15c0`。`M9-stage3-port-map.md` 建议的 group4 `0x00010002/0x01010101/0x00002480/0x000023c0` 只对 M8 PON fw 成立；**若走 CFE stock fw，group4 必须写 `0x00010002/0x01010101/0x00001640/0x000015c0`**。
   - CFE 的 stock RDD 是精简版：`XRDP_CFE/drivers/rdd/rdd_data_structures_auto.c` 只有 79 张表，**没有** `RDD_VPORT_CFG_TABLE`、`RDD_RX_FLOW_CONTEXT_DDR_ADDR`、ARL/TCAM/bridge-hash 表。M8 的 RX 控制面代码（`xrdp_m3_probe_main.c:3779-3935` 写 RX_FLOW / default-flow context / vport_cfg / bridge hash）**不能原样照搬到 CFE stock fw**，因为那些表在 CFE stock 布局里不存在。

3. **RX 最短路径（stock fw 路线）**：不动 core1/core2 固件；core0 若保持 s3-impl 的自研 hb/inj 微码只影响 TX，RX 只用 core1 的 stock image1。RX 需要补的是：
   - 把 LAN1 的 BB_ID_RX=39 对应的 flow 295 变成“进 CPU”的路径（CFE stock 默认 flow295→vport4 是转发路径；CPU trap 机制见 §2.6，**需要实验确认**，最高优先假设是 `RX_FLOW[295].vport = RDD_CPU0_VPORT(9)`）。
   - 在 core1 MEM 写 data ring0 描述符（`0x82223000`，16B BE）与 feed ring 描述符（`0x82220ce0`，16B BE），预填 feed ring 的 host DMA 缓冲（512B/个）。
   - 配 coalescing（core1 MEM `0x82220bf0` timer、`0x82220300` ring0 max_pkt）并唤醒 core1 线程（interrupt coalescing thread 3 等）。
   - 包到达后 core1 线程1/13 会往 ring0 写 16B RX 描述符（payload 在 host 缓冲，`abs=1`），清/触发 UBUS_SLV ITR bit0 → GIC SPI 128。

4. **ARL/SA 学习不是 RX 的前置**。M8 的 ping 5/5 配置里 ARL/bridge hash 是可选项，收包靠“未命中 SA/DA 就 trap 到 CPU”；而 CFE stock 精简 RDD 干脆没有 ARL 表，所以 M9 stock 路线的目标就是“把 LAN1 进来的帧直接 trap 到 q256”，不学 SA、不做 bridge。

5. **需要 s3-impl 立即知道的两点**：
   - 目前 `bcm6858_stage2`（`bcm6858_xrdp_main.c:2422`）会 halt core0、清零 core0 MEM/CNTXT、NOP 填充并覆盖为 hb 微码。走 stock 路线必须把这个动作改成“默认不碰 core0”（或从 `runner_fw_0.c` 恢复后再配置）；**同时注意**：恢复 core0 为 CFE stock image0（DS_TM）后，s3-impl 现有“自研微码 TX”路径失效，TX 要改为 stock 路线（group0 → DS queues 160..255 + image2 group4/5 + q257 门铃），这条 M8 已验证过（`xrdp_m3_probe_main.c:2052` `drv_qm_cpu_tx(..., QM_QUEUE_CPU_TX_EGRESS, ...)`）。
   - 若决定保留自研 core0 TX 微码，则 CFE stock image0 不再运行，DS_TM 路径（core0）不参与 TX；这时 RX 仍可走 core1 stock image1，但“收包后回 ARP/ICMP 回复”的 TX 仍由自研微码完成，两者可以共存，只是 TX 控制面要按 s3-impl 自己的方案来，**不要把 CFE-stock 的 DS_TM 表和自研 core0 微码混用**。

---

## 1. stock image0（DS_TM）出处与恢复方法

### 1.1 CFE 启动时到底加载了什么

证据：
- `CFE-0034-source/sdkroot/cfe/cfe/board/bcm63xx_ram/src/dev_bcm63xx_eth_impl3.c:396-470`：`xrdp_init()` 里 FPM pool = SDRAM 末 32MB（`rdp_ddr_pkt_base_virt = 0x0f000000`），`enabled_port_map=0xFF`，`fpm_buf_size=512`，随后 `data_path_init_basic(&xrdp_init_params)`（:461）。
- `CFE-0034-source/sdkroot/rdp/projects/XRDP_CFE/drivers/rdp_subsystem/BCM6858/data_path_init.c`：`data_path_init_basic` → `access_log_restore` 回放 `data_path_init_basic_data.h`（同一份文件也在 `CFE-0034-source/sdkroot/cfe/cfe/board/bcm63xx_ram/src/data_path_init_basic_data.h` 与 `vendor/broadcom-sdk/rdp/projects/XRDP_CFE/drivers/rdp_subsystem/BCM6858/data_path_init_basic_data.h`，md5 `a8f9a023...` 一致）。
- 回放表的 op 语义（由表内容与 m9 实读交叉验证）：op0 写 MMIO（`SET_CORE_ADDR` 类选择核）、op1 写内存（带 swap）、op2 memset、op3 在 `0x82210000/0x82230000/0x82250000` NOP 填充 8192 字、op4 选 QM/FPM 配置窗口、op5 选核。
- 各区域表项数（`data_path_init_basic_data.h` 统计）：
  | 区域 | 表项数 |
  |---|---|
  | QM（`0x8210xxxx`）| 2674 |
  | BBH_TX0..BBH_TX7（`0x82d00000 + i*0x4000`）| 512 / 1024 |
  | BBH_RX0（`0x82d02000`）| 512 |
  | core0 INST `0x82210000` | 445（1 条 NOP 填充 + 444 条字写）|
  | core1 INST `0x82230000` | 627+ |
  | core2 INST `0x82250000` | 352+ |
  | core0 MEM `0x82200000..0x82202fff` | 125 |
  | core1 MEM `0x82220000..0x82220d27` | 1509 |
  | core2 MEM `0x82241200..0x8224159c` | 36 |
  | RNR 寄存器（quad/core regs）| 26 |
  | UBUS/其它 MMIO | 1903+ |

- CFE stock 固件文件（XRDP_CFE 工程）：
  - `CFE-0034-source/sdkroot/rdp/projects/XRDP_CFE/firmware_bin/runner_fw_0.c`（image0 = DS_TM）
  - 同目录 `runner_fw_1.c`（image1 = CPU_IF_1：CPU_RX、CPU_RX_COPY、coalescing、meter）
  - 同目录 `runner_fw_2.c`（image2 = CPU_IF_2：CPU_TX egress/ingress、reporting）
  - 三个数组都是 8192 字（32 KiB），版本字符串 `2.4.0.00000`，`$Change: 00000 $`。
- 核↔image 映射：`CFE-0034-source/sdkroot/rdp/projects/XRDP_CFE/drivers/rdd/rdd_map_auto.c:38-40`
  `rdp_core_to_image_map[] = { image_0, image_1, image_2 }` → core0=image0(DS_TM)，core1=image1(CPU_RX/COPY)，core2=image2(CPU_TX)。与 m9j 实读 `GLOBAL_CTRL` 只有 quad0 core0/1/2 EN=1 完全一致。
- 装载布局（CFE 参数与 M8 的 `runner_defs` 一致）：
  - INST：`core_base + 0x10000`（core0 `0x82210000`，core1 `0x82230000`，core2 `0x82250000`）
  - MEM：`core_base + 0x00000`（core0 `0x82200000`，core1 `0x82220000`，core2 `0x82240000`，每核 0x4000）
  - CNTXT：`core_base + 0x18000`（core0 `0x82218000`，core1 `0x82238000`，core2 `0x82258000`，每核 0x800）
  - 其中 core0 的 `core_base = 0x82200000`；core1 = `0x82220000`；core2 = `0x82240000`（driver 的 `bcm6858_rnr_*` helper 已按这个 stride）。
- CFE 这些表写完之后 RNR 的初始状态（m9 实读/表回放一致）：
  - core2 `GLOBAL_CTRL EN=1`，`CPU_WAKEUP=3`（image2 线程 0/1：CPU_TX egress/ingress update）；core0/core1 唤醒位 0。
  - RNR 公共寄存器：`CFG_DDR_CFG = 0x002000f0`（base `0x0f000000`，即 CFE FPM pool；M9 已迁到 `0x00380`，即 `0x38000000`）。
  - QM group：g0、g3、g8 已配；g4/g5（CPU_TX）为 0（**CFE basic restore 不配 group4/5**，因为它只做 LAN 交换转发；CPU TX 的 group4/5 在 `data_path_init()` 完整版才配，而 basic 模式直接 return：`rdd_init.c` `rdd_proj_init()` 在 `init_params->is_basic` 时直接返回）。
  - **重要**：`data_path_init.c` 的 group4/5 配置块在 `#ifndef CPU_TX_RING` 里，而 `qm_init()` 本身在 basic 模式会不会被调用？CFE restore 表 replay 显示 g0/g3/g8 有值而 g4/g5 为 0 → 实际 CFE basic 路径只配了 g0/g3/g8（可对照 `data_path_init_basic_data.h` 里的 `0x82100340/0x82100350` 写入次数为 0）。

### 1.2 M8 是另一套（别混用）

- M8 固件：`port/rdpa-core/rdp_subsystem/runner_fw_0.c`（及 1..4），`$Change: 168634 $`，版本 `2.4.0.168516`；`port/rdpa-core/rdp_subsystem/rdp_drv_rnr.c:138-205` 的 `drv_rnr_load_microcode()` 对 `_num_of_cores=GROUPED_EN_SEGMENTS_NUM` 所有核做 `MEMSET_32(..., RNOP, ...)` + 写非 NOP 字；`fw_binary_auto.c:43-50` 映射 core0..4→fw_binary_0..4，core5..15→fw_binary_4。
- M8 的 `data_path_init()`（`port/xrdp/gen-src/rdp_subsystem/data_path_init.c:1190`）会配全量 RDD 表（含 core1 的 RX_FLOW、core1 的 vport_cfg、core4 的 flow-context 等），M8 probe `xrdp_m3_probe_main.c:9834` 调它；M8 的 QM group 值来自 PON fw 的 `IMAGE_1/2_*` 表地址（g3 `0xc00/0xb80` 恰好与 CFE 相同，但 g8 `0xa00/0xbc0` 也相同；g4/g5 不同：M8 `0x2480/0x23c0`、`0x24c0/0x2400` vs CFE `0x1640/0x15c0`、`0x1680/0x1600`）。
- 结论：**M8 的“stock” = PON_6858 stock fw + PON RDD 表布局；板上 CFE 的“stock” = XRDP_CFE 精简 stock fw + XRDP_CFE 表布局。** 两者不能交叉套用。

### 1.3 恢复 core0 为 stock image0（DS_TM）的步骤与代码

前提：CFE 每次重启已经恢复好，driver 只要不破坏即可；若 s3-impl 仍要先 halt/测试 core0，则测试后用下面步骤恢复。

1. 选择 RNR core0 寄存器基址 `rnr = xrdp + 0x280000 + 0*0x100000 + 0*0x1000`（即 `0x82280000`；`bcm6858_rnr_reg_base(priv,0,0)`）。
2. 若 core0 仍在跑旧固件，先 halt：`GLOBAL_CTRL = 0`（`rnr+0x00`），等 EN 读 0；确保 `CPU_WAKEUP`（`rnr+0x04`）暂不唤醒。
3. 清零 core0 CNTXT `0x82218000..0x822187ff`（0x800 字节）与 core0 MEM `0x82200000..0x82203fff`（0x4000 字节）——如果目标是“纯 CFE stock 状态”，再按 §1.4 回放 core0 MEM 的 125 条表项；如果只恢复微码而保留当前 M9 其它表，则先只写 INST。
4. 写 INST：把 `CFE-0034-source/sdkroot/rdp/projects/XRDP_CFE/firmware_bin/runner_fw_0.c` 的 8192 个字按逻辑字序写入 `0x82210000`，每个字用 **`bcm6858_be32_write`**（即 `cpu_to_be32`，driver 现有函数），NOP 字就是 `0xfc000000`。
   等价伪代码：

```c
/* 复用 driver 现有 be32 辅助函数；fw0 即 runner_fw_0.c 的数组 */
for (i = 0; i < 8192; i++)
        bcm6858_be32_write(priv->xrdp + 0x210000 + i * 4, fw0[i]);
/* 可选校验：读回 be32_read(0x210000+0)=0x06800006, +0xc=0x06800023,
 * +末尾附近含 0x3212a642/0x3222a683（m9j 实读值） */
```

5. core0 CNTXT：CFE basic 只 memset 0（0x800 字节全 0，表里没有对 core0 CNTXT 的逐字写）。
6. core0 MEM（仅当要恢复到 CFE stock 语义时需要）：
   - CFE 在 `0x82200000..0x82202fff` 只写了 4 个页段：`0x82201800`、`0x82201e00`、`0x82202a00`、`0x82202c00`（共 125 字）；其余为 0。
   - 这些正是 image0 的表：`DS_TM_SCHEDULING_QUEUE @0x1800`、`BASIC_SCHEDULER_DS @0x1e00`、`TM_ACTION_PTR @0x2a00`、`BBH_TX_QUEUE_ID @0x2a28`、`UPDATE_FIFO @0x2a40`、`BBH_QUEUE_TABLE @0x2c00`、`DS_TM_PD_FIFO @0x0000`、`BBH_TX_EGRESS_COUNTER @0x1d40`、`TM_FLOW_CNTR @0x1d00`。
   - 恢复方式：从 CFE 的 `data_path_init_basic_data.h` 中筛选目标地址落在 `0x82200000..0x82203fff`、`0x82210000..0x82211fff`、`0x82218000..0x822187ff` 的条目，按原顺序回放（注意 op1 写值用 be32 写；op3 NOP 填充用 `writel(0xfc000000)` 或 `be32_write`，二者一致，因为观察到板上 NOP 区读回为 `0xfc000000`）。更稳妥的办法是把回放表离线编译成一个 `struct { u32 addr, val; }` 小数组（core0 部分不超过 ~600 条）放进 driver。
7. RNR core0 寄存器：CFE 表会写 `CFG_DDR_CFG` 为 `0x002000f0`；M9 已改成 `0x00200380`（FPM pool 迁到 `0x38000000` 之后），恢复 stock fw 时**不要写回 0x0f000000**，保持 `bcm6858_fpm_phys>>20` 的 base。其它 RNR 寄存器沿用 CFE 表中的值（`GLOBAL_CFG`、`INT_CTRL`、`INT_MASK` 等；参考 m9 实读）。
8. 唤醒：写 `GLOBAL_CTRL |= 0x1`（EN=1）；`CPU_WAKEUP` 置需要运行的线程位（stock 路线下 TX 需要的 image0 线程是 `DS_TM_UPDATE_FIFO_THREAD_NUMBER=1` 等；M8 的 ag `cfg_cpu_wakeup_set` 是按位或语义写该线程的位；**待确认** M9 直接写 `wakeup |= BIT(task)` 是否与 `ag_drv_rnr_regs_cfg_cpu_wakeup_set` 等价——port-map/m9r 里 per-task 的 wakeup 语义需用实验确认，与 core2 当前 `CPU_WAKEUP=3` 一致）。
9. 校验：读回 `GLOBAL_CTRL` EN=1，INST 首字 `0x06800006`，core0 不报 halt；其余 core1/core2 完全不动。

### 1.4 core1 / core2 与“重启重载”

- **m9r 的 hb 覆盖只在 core0**：`bcm6858_stage2`（`bcm6858_xrdp_main.c:2422-2840`）只用了 `bcm6858_rnr_reg_base(priv, 0, 0)` 与 `priv->xrdp + 0x210000`（core0 INST），没有写 core1/core2 的 INST/CNTXT/MEM；所以 core1/core2 的 CFE stock 固件在 m9r 里是完好的（m9j 读回 core1/core2 EN=1 也印证）。s3-impl 的 stage3 只改 RNR quad/core 的 `CFG_DDR_CFG`(+0x40)（7 个实例/各核），不动固件内容。
- **重启后 CFE 会重载 stock 固件**：`dev_bcm63xx_eth_impl3.c:461` 在每次 CFE 启动时调 `data_path_init_basic`，回放表里包含三核的 INST 填充与字写、三核 CNTXT 清零、三核 MEM 表。因此：**正常冷启动后，硬件就处于 CFE stock basic 状态**；只要 M9 驱动不 halt/覆盖 core0，也不破坏 core1/core2，就“天然是 stock fw 路线”。建议把驱动里对 core0 的破坏性测试全部收进显式模块参数（默认关闭），并保留一个显式“restore core0 stock fw0 + core0 MEM”函数（上面的代码）供实验后回滚。
- 若改用 M8 PON fw：必须同时替换三核固件**并且**用 M8 的 `rdd_data_structures_auto.c` 表布局初始化 MEM/CNTXT（不是 CFE 的表布局），工作量大得多；按当前信息，**不建议**在 M9 上直接搬 M8 PON fw，除非 CFE stock 的 CPU trap 实验证明走不通。

---

## 2. DS 表 / 数据面初始化

### 2.1 CFE stock 已经配好的（M9 不要重写，可读回校验）

| 项 | 位置/值 | 证据 |
|---|---|---|
| core1 MEM：`RX_FLOW[0..319]` | 313 项 = vport 8 / cntr 167；`287→vport0, 289→vport1, 291→vport2, 293→vport3, 295→vport4, 297→vport5, 299→vport6` | CFE restore 表回放；`rdd_init.c:94-105`、`dev_bcm63xx_eth_impl3.c:278-286,349` |
| core1 MEM `0xc00..0xcff` | `PD_FIFO`(0xc00? 实际 `REASON_TO_TC` 等)、`REASON_TO_TC` @0xc20、`TC_TO_CPU_RXQ` @0xc60、`EXC_TC_TO_CPU_RXQ` @0xca0、`FEED_RING_DESC` @0xce0、`FEED_RING_INT_THRESHOLD` @0xd4a、`FEED_RING_INT_COUNTER` @0xd4c、`MAC_TYPE` @0xd4e | CFE restore 回放；表地址见 `rdd_data_structures_auto.c`（CFE 版） |
| `REASON_TO_TC` | 首字 `0x0000003f`（reason 0..5 → TC0），其余 0 | 回放值；CFE reason 枚举 `CPU_RX_REASON_FLOW=2`（`rdd_data_structures_auto.h:3665`）→ 落 TC0 |
| `TC_TO_CPU_RXQ` | 全 0（所有 TC → RXQ0）；`EXC_TC_TO_CPU_RXQ` 全 0xff（无效） | 回放值；`rdd_cpu_rx.c:182-193`（`rdd_cpu_tc_to_rqx_init(0)`）|
| `VPORT_TO_CPU_OBJ[0..39]` | 全 0（所有 vport → CPU object 0） | 回放值；`rdd_cpu_rx.c:195-203`（`rdd_cpu_vport_cpu_obj_init(0)`）|
| `DS_CPU_RX_METER` / `US_CPU_RX_METER` / `REASON_TO_METER` 等 | CFE 表清零/meter disable | 回放值；`rdd_cpu_rx.c:205-223` |
| QM `ENABLE_CTRL`（`0x82100000`）| CFE 配好；`FPM_BASE_ADDR`（`+0x30`）原为 `0x000f0000`（0x0f000000>>8），M9 已改为 0x38000000>>8 | `bcm6858_xrdp_main.c:973`、m9r 日志 |
| QM group0（`0x82100300`）| `0x00010100 / 0x00ff00a0 / 0x00000000 / 0x00002a40`（DS queues 160..255 → core0 image0 task1）| CFE 回放；`data_path_init.c:1552-1609` |
| QM group3（`0x82100330`）| `0x00010201 / 0x01000100 / 0x00000c00 / 0x00000b80`（q256 → core1 image1 task2）| CFE 回放；`data_path_init.c:1612-1627` |
| QM group8（`0x82100380`）| `0x00010e01 / 0x010c010b / 0x00000a00 / 0x00000bc0`（q267/268 → core1 image1 task14）| CFE 回放；`data_path_init.c:1673-1689` |
| QM 队列使能 | queue threshold vector @ core2 MEM `0x1340`（`0x82241340`）：CFE 数据路径循环使能所有队列；`rdd_init.c:629-631` 再使能 256/267/268 | CFE `rdd_scheduling.c:200-217`（写 `QUEUE_THRESHOLD_VECTOR`，bit = `q & 31`，word = `q>>5`）|
| core2 MEM | `TX_FLOW @0x1200`, `QUEUE_THRESHOLD_VECTOR @0x1340`, `FPM_POOL_MAP @0x1370`, `CPU_TX_RING @0x1380`, `FPM_REPLY @0x15a0`, `EGRESS_UPDATE_FIFO @0x15c0`, `EGRESS_PD_FIFO @0x1640`, `INGRESS_PD_FIFO @0x1680`, `INGRESS_UPDATE_FIFO @0x1600` 等 | CFE 回放；`rdd_runner_defs_auto.h:421,439,452,466` |
| BBH_RX0（`0x82d02000`）| `ENABLE(+0x3c)=0x00000003`（PKTEN+SBPMEN），`SBPMCFG(+0x64)=0x0000000f`，`BBCFG(+0x00)=0x00301216`（SDMABBID/DISPBBID/SBPMBBID），`DISPVIQ(+0x04)` 等 | CFE 回放；driver decode `bcm6858_xrdp_main.c:1038-1061`；M9 S2-6b 读出 `ENABLE=3/SBPMCFG=0xf` |
| BBH_TX0..7（`0x82d00000+0x4000*i`）| CFE 配好；M9 已把 `DDRTMBASEL/H` 迁到 0x38000000 | `bcm6858_xrdp_main.c:2343-2395`（stage3 relocate）|
| UBUS_SLV（`0x82d2a000`）| `ISR+0x80 / ISM+0x84 / IER+0x88 / ITR+0x8c`；M9 S2-5 已验证 | `bcm6858_xrdp_main.c:111,1294`；m9o/m9r 日志 |
| FPM（`0x82a00000`）| CFE 配 pool4 等；`POOL4_ALLOC` @ `0x82a00218` 给 host 取 bn | `bcm6858_xrdp_main.c:1339,1610-1619` |

**注意（stock 路线“已配好”的局限）**：
- `RX_FLOW` 在 CFE stock 里 295→vport4（LAN4）而不是 M8 的 vport2（LAN1）；M9 若沿用 CFE flow→vport 表并把 vport4 当成 LAN1 的 vport，必须知道 **vport 编号只影响 vport 相关配置（VPORT_TO_CPU_OBJ 等），并不绑定到物理 LAN 口**，物理口由 BB_ID_RX 决定（39 → flow 295）。若走 CPU trap，建议直接把 flow 295 的 vport 改成 CPU vport（见 §2.6）。
- CFE stock 里没有 vport SA/DA lookup 表；也没有 `RDD_CPU_TX` 的 group4/5（见 §1.1）。TX 若走 stock 路线要补 group4/5 的 CFE-stock 值：

  | 组 | +0x00 RNR_CONFIG | +0x04 QUEUE_CONFIG | +0x08 PD_FIFO | +0x0c UPDATE |
  |---|---|---|---|---|
  | g3（q256, 已有）| `0x00010201` | `0x01000100` | `0x00000c00` | `0x00000b80` |
  | g4（q257, 需写）| `0x00010002` | `0x01010101` | **`0x00001640`** | **`0x000015c0`** |
  | g5（q258, 需写）| `0x00010102` | `0x01020102` | `0x00001680` | `0x00001600` |
  | g8（q267/268, 已有）| `0x00010e01` | `0x010c010b` | `0x00000a00` | `0x00000bc0` |

  值推导依据：`CFE .../BCM6858/data_path_init.c:1607-1689`（`start_queue/end_queue`、`rnr_bb_id=get_runner_idx(image)`、`rnr_task=IMAGE_*_THREAD_NUMBER`、`pd_fifo_base=TABLE_ADDRESS>>3`、`qm_pd_fifo_size_2/qm_update_fifo_size_8`），线程号见 `rdd_data_structures_auto.h:3160,3180,3185,3195,3196`，FIFO 表地址见 `rdd_runner_defs_auto.h:421,439,452,466`，`rnr_group_cfg` 位域布局由 CFE 回放值反推（+0: bb[5:0], task[11:8], en[16]; +4: start[8:0], end[24:16]; +8: base@[13:3], size@[17:16]; +0xc: base@[13:3], size@[18:16]）。**M8 的 `0x2480/0x23c0` 与 M8 自己 fw 的 `0x12400/0x11e00` 配套，CFE stock image2 下写成 0x2480 会让 runner 访问 `0x82240000+0x12400`（超出 core2 MEM 0x4000 范围），必须避免。**
- QM 队列门铃：`QM+0x600`（`CPU_INDIR_CTRL`，写 `queue | (1<<16)` 触发 write 命令）、`QM+0x610..0x61c`（4 个 BE 字 WR_DATA）；M9 s3-impl 已对 q257 验证（`bcm6858_xrdp_main.c:1340-1341,2239-2252`）。q256 的“入队”不是用这个 indirect 命令（那个是 CPU_TX 专用），而是 runner 处理完 DS 后自动进 QM 队列。

### 2.2 M9 需要补的配置（RX，按顺序）

1. **flow 295 → CPU**：把 core1 MEM `0x82220000 + 295*2 = 0x8222024e` 的 2 字节 BE RX_FLOW 项改成 CPU trap 目标（见 §2.6，先用 vport=9 做实验；vport 字段是 byte0 的 bit7:3，flow_dest=bit2，cntr 字段 byte1）。写之前先读回原值（应为 `vport4/dest0/...`：回放值 byte0=0x20, byte1=0x00）。**不改 flow 295 时，帧会按 vport4 走转发/丢弃，永远不进 CPU。**
2. **store-forward 的 DS 默认行为**：CFE stock 的 core1 没有 flow-context/ARL，只要 flow 命中 CPU vport 就应直接以 reason=FLOW 送 CPU；若实验证明 vport=9 不行，回退方案见 §2.6。
3. **core1 data ring0 描述符**：写 core1 MEM `0x82223000`（`RDD_CPU_RING_DESCRIPTORS_TABLE_ADDRESS`，ring 0），4 个 BE 字（假设 entries=64, size=16, irq=0，按 M8 调用 `rdd_ring_init(0, CPU_IF_RDD_DATA, base, 64, 16, 0, 0, rw)`）：
   - word0 = `(size_of_entry=16 << 27) | (((entries+31)>>5) << 16) | interrupt_id(0)` = `0x80020000`（`16<<27=0x80000000`，`(64+31)>>5=2` → `2<<16=0x20000`）
   - word1 = `(drop_counter=0 << 16) | write_idx=0` = 0（**硬件写**）
   - word2 = `base_addr_low`（ring 内存物理低 32 位）
   - word3 = `(read_idx=0 << 16) | (low_prio_thr=0 << 8) | base_addr_high`
   - 编码依据：`RDD_CPU_RING_DESCRIPTOR_DTS` 位域（`port/rdpa-core/rdd/rdd_data_structures_auto.h`；M8 `rdd_cpu_rx.c:84-97` 用 `size_of_entry` 原值、`(number_of_entries+31)>>5`、`irq`）。注意该描述符在 runner MEM 里是 **BE 存储**，driver 用 `cpu_to_be32` 写 4 个字。
4. **core1 feed ring 描述符**：写 core1 MEM `0x82220ce0`（`RDD_CPU_FEED_RING_DESCRIPTOR_TABLE_ADDRESS`，固定 slot 0；M8 `rdd_cpu_rx.c:132-148`）：
   - word0 = `(8<<27) | (((entries+31)>>6) << 16) | interrupt_id`（feed ring id=16；`CPU_RING_SIZE_64_RESOLUTION=6`，entries 如 256 → `(256+31)>>6=4` → word0 `0x40040000`）
   - word1 = `write_idx_init_val` = `entries-1`（M8 `xrdp_m3_probe_main.c:3997-4000` 传 `entries-1`）
   - word2/3 = ring 物理地址；另把 `FEED_RING_INTERRUPT_THRESHOLD`（core1 MEM `0x82220d4a`，2 字节 BE）写成 `FEED_RING_INTERRUPT_THRESHOLD` 常量（看 `rdd_cpu_rx.h` 的值，M8 无覆盖）。
5. **环内存**：`data ring` 64×16B=1KiB，`feed ring` 256..2048×8B=2..16KiB；用 `dma_alloc_coherent()` 拿物理地址，内存放任意 <1GiB DDR（`s2_5_ubus` 已把 UBUS win0 设为 DDR 0..1GiB coherent；M8 p175 的 ring 在 `0x05203000`/`0x0b490000`，说明并不要求放在 0x38000000 FPM pool 里）。
6. **feed ring 预填**：为每个 feed slot 分配一块 512B host DMA 缓冲（`BCM_PKTBUF_SIZE`），写 feed 描述符到 feed ring 内存（8B/项，LE 还是 BE 见下），并把 feed ring 写指针推进到 `entries-1`（M8 的做法：`rdp_cpu_fill_feed_ring(s)`；`rdp_cpu_ring.c:1113-1147` 循环 `alloc_and_assign_packet_to_feed_ring()`）。简化版：先只预填 `N=64` 个（不必 2048），每个 feed desc：
   - 8 字节结构：`word0 = ptr_low`，`byte6 bit0 = abs(1)`，`byte7 = ptr_hi`（注意 M8 `rdp_cpu_ring_inline.h:221-296` 写 feed desc 时对 `word0` 做 `swap4bytes64`，即 feed ring 内是 **BE/字节序交换后的 64 位**；M9 用 `writeq(cpu_to_be64(...))` 或按 M8 的逐字 swap 即可）。
   - 同时 `rdd_ring_init` 的 `write_idx_init_val = entries-1` 与随后“填 N 个”的关系：**照抄 M8 的 `rdp_cpu_fill_feed_ring` 顺序即可，不要自己重推**——M8 先 `rdd_ring_init(...entries-1...)`，再填 feed ring（每次 `rdd_cpu_inc_feed_ring_write_idx`）。若 M9 只填 64 个，就在 `write_idx` 上从 `entries-1` 起按 M8 的 increment 逻辑推进到 `64-1`。
7. **coalescing**：core1 MEM `0x82220800`（`CPU_RING_INTERRUPT_COUNTER` ring0）的 `max_size` 字段写 32；`0x82220bf0`（`CPU_INTERRUPT_COALESCING` timer）写 500；然后唤醒 core1 的 `INTERRUPT_COALESCING_THREAD_NUMBER=3`（`rdd_cpu_rx.c:226-248`）。
   - 注意 `rdd_cpu_rx.c:226-236`：coalescing 只对 ring id `<= DATA_RING_ID_LAST`（ring0..3/4），ring0 可用；且 `rdd_ring_init` 对 data ring 会把 `read_idx/write_idx/size/number/irq/base` 全写好，所以 coalescing 配置必须在 ring 描述符之后、唤醒之前。
8. **唤醒 core1 所需线程**：image1 线程号（CFE `rdd_data_structures_auto.h:3174-3186`）：0=WAN_DIRECT、1=CPU_RX、2=CPU_RX_UPDATE、3=INTERRUPT_COALESCING、4=RX_METER、12=RECYCLE、13=CPU_RX_COPY、14=CPU_RX_COPY_UPDATE。CFE restore 对 core1 的 `CPU_WAKEUP` 初值是 0，**M9 需至少唤醒 CPU_RX(1)/CPU_RX_UPDATE(2)/INTERRUPT_COALESCING(3)**（M8 在 `rdd_cpu_rx_interrupt_coalescing_config` 里至少唤醒 3；`rdd_init` 的 `rdd_data_structures_init` 不负责 core1 唤醒）。若用 q268 copy 路径，还要唤醒 13/14。
   - **待实验**：`CPU_WAKEUP` 是“按位 or 的持久使能”还是“W1S 脉冲”；m9r 读到 core2=3（CFE 表写 3，thread0/1 使能），M8 用 `ag_drv_rnr_regs_cfg_cpu_wakeup_set(core, task)`；按同一语义，M9 写 `CPU_WAKEUP = (1<<1)|(1<<2)|(1<<3)` 或逐位或读改写，读回确认。
9. **UBUS ITR/ISR/IER**：`UBUS_SLV + 0x80` ISR bit0 = RXQ0（有包/需要处理）；`+0x8c` ITR（读挂起位，写 0 清）；`+0x88` IER 使能对应 bit。M8 `xrdp_m3_map_irq`/`irq_hard`（`xrdp_m3_probe_main.c:1832,2331-2360`）显示：`ISR` bit0 检测→写 1 清 ISR（M9 driver `bcm6858_s2_irq` 已有 `writel(isr, u+0x80)`，m9 已验证 w1c 语义）→ 写 `0` 到 ITR（`m01296`/driver:1303 注释“ITR holds ISR active until cleared”）→ 处理 ring → IER 控制。
10. **QM q256 已使能**（`rdd_init.c:629`），不要重复 enable，也不要用 q257 的方式给 q256 打门铃；q256 由 DS/CPU_RX 路径驱动。

### 2.3 包路径、描述符格式

- 接收方向（BBH_RX → host ring）：
  `LAN1 MAC (XLMAC1_0_RGMII, BB_ID_RX=39)` → `BBH_RX0`（`0x82d02000`，SBPM 从 FPM pool 分配 512B 缓冲）→ dispatcher → RDD DS：`RX_FLOW[256+39=295]` 得 vport/dest →（CPU trap）→ reason=`CPU_RX_REASON_FLOW(2)` → `REASON_TO_TC[2]`（0x3f 的低位 → TC0）→ `TC_TO_CPU_RXQ[0]` = 0 → QM q256（group3，runner core1 image1 task2/thread1）或 q268（group8，image1 task14/thread13）；runner 取 feed ring 的 host 缓冲把帧写入，并往 data ring0 写 16B RX 描述符，然后由 coalescing (thread3) 置 UBUS ITR bit0。
- `RDD_CPU_RX_DESCRIPTOR_DTS`（16B，runner MEM 内为 BE 字，host 按 LE 读回时需 `le32_to_cpu`/`REV32`；M8 `rdp_cpu_ring_inline.h:330-430` 对 4 个字做 `REV32` 后按位域解码）：
  - word0：`size_of_entry:5, number_of_entries:11, interrupt_id:16`（**host 只读数据环描述符；RX 数据描述符的 word0 是别的内容**）——更正：16B 的 **RX 数据描述符**不是 ring descriptor；其字段（`RDD_CPU_RX_DESCRIPTOR_DTS`，M8 `rdp_cpu_ring_inline.h:330-430` 解码）：payload 长度字段 `abs.packet_length`、`abs.host_buffer_data_ptr_low/high`、`abs.data_offset`（`wan.data_offset`）、`wan.reason`、`wan.source_port`、`cpu_vport.vport/ssid`、`wan_flow_id`、`is_ucast/is_exception/is_rx_offload`、`mcast_tx_prio`、`wl_nic/wl_metadata`、`from_feed_ring`（free 时若 `from_feed_ring` 则回收到 feed ring，否则 `bdmf_sysb_free`）。**M9 必须 `abs=1`**：M8 `ReadPacketFromRing` 若发现 `!abs.abs` 直接报 `bgw-rdd: invalid rx desc` 返回空。
  - 具体位偏移建议直接照 M8 `port/rdpa-core/rdp_subsystem/rdp_cpu_ring_inline.h:330-430` 的解码代码（含逐字字节序处理）移植，避免手推位域出错。
- `RDD_CPU_FEED_DESCRIPTOR_DTS`（8B）：`ptr_low`、`type(abs)`、`ptr_hi`；写 feed ring 时 M8 做 `swap4bytes64`（`rdp_cpu_ring_inline.h:221-296`）。
- `RDD_CPU_RING_DESCRIPTOR_DTS`（16B，BE）：见 §2.2 第 3 条；`rdd_ring_init`（M8 `rdd_cpu_rx.c:69-149`）是权威写法。
- `RDD_CPU_TX_DESCRIPTOR_DTS`（16B）仅 TX 用：M9 `bcm6858_stage3_send_arp`（driver:2219-2252）可作参考（`w0=BIT(31)|(first_q<<22)`, `w1=len`, `w2=BIT(26)|((lan_port+1)<<18)`, `w3=bn`）。

### 2.4 FPM 分配与回收

- CFE stock 的 FPM 缓冲大小 512B；`bn` 编码：`FPM pool4 alloc` 原始字 `raw = readl(fpm+0x218)`，`idx=(raw>>12)&0x1ffff`，`bn = (((raw>>29)&1)<<16) | (idx & 0xffff)`（driver:1610-1612）；地址 `fpm_phys + bn*512`。**bn 低 18 位**即 `bn`。
- M9 已把 FPM pool base 从 0x0f000000 迁到 DT reserved `dt_reserved_fpm_pool`（0x38000000,128MiB），并同时改 QM `0x30/0x34`、DQM `+0x10`、BBH_TX 8 个实例 `+0x2c/+0x34`、RNR 各核 `CFG_DDR_CFG +0x40`（driver:2343-2395；S2-6b 同逻辑 :1438-1575）。**stock RX 路线必须保留这段 relocation**；注意 BBH_RX 没有 DDR base 寄存器（decode :1038-1061），它经 SBPM 从 FPM 池取缓冲，靠上述寄存器链一致。
- RX 的 host 缓冲（feed ring 里的指针）不是 FPM 缓冲，是 host 用 `dma_alloc_coherent` 分配的 512B DDR 缓冲（`abs=1`，RNR 不负责分配），`ReadPacketFromRing` 会把它交给协议栈（`skb_put_data` 复制或 page 引用，具体看 M8 `xrdp_m3_netdev_rx_one` :421-480：用 `netdev_alloc_skb` + `skb_put_data` 复制后 `netif_receive_skb`/`netif_rx`，因此**host 缓冲可以在处理完后立刻放回 feed ring**，无需 zerocopy）。
- 回收：每处理一个 RX 描述符，若 `from_feed_ring` 为真，把这块 host 缓冲重新写成 feed 描述符放回 feed ring（推进 feed ring write idx；M8 `rdp_recycle_buf_to_feed`，`rdp_cpu_ring.c:1149`）；**不要**对 feed 缓冲调 `bdmf_sysb_free`。`do_not_recycle` 只在 M8 诊断/异常路径使用（port-map 提到），正常 RX 必须回收，否则 feed ring 耗尽后 RNR 停止投递（表现为 ring0 write_idx 不再前进、q256 积压/丢弃）。
- 注意：如果 q256 用“abs=1 的 host 缓冲”机制，RNR 线程需要先从 feed ring 拿缓冲；所以**先预填 feed ring，再唤醒 core1** 是关键顺序。

### 2.5 ARL / SA 学习

- M8 `xrdp_m3_init_flow_vport`（`:3779-3935`）在 `bridge_hash` 打开时才加静态 bridge hash；`arl_learn` 默认关；ping 5/5 依赖的是“vport SA/DA lookup miss → `ACTION_TRAP`”（`e.sa_lookup_en=1, da_lookup_en=1, sa_lookup_miss_action=ACTION_TRAP, da_lookup_miss_action=ACTION_TRAP`，`:3823-3847`）+ def_flow（`action=host, trap_reason=flow`，`:3798-3821`）+ bridge method 0（`:3849-3851`）。也就是说 **M8 收包本来就是靠 miss→trap，不靠 ARL 学会目的 MAC**。
- CFE stock 的 RDD **没有这些表**。因此 M9 stock 路线不需要 ARL/SA；只需要“flow 295 → CPU trap”这一件事（§2.6）。若未来要交换转发/学 MAC，再考虑加载 M8 PON fw 或自研微码，不在 RX 最短路径上。

### 2.6 CPU trap 机制：CFE 精简 RDD 的关键未知与最优先假设

已知事实：
- CFE XRDP_CFE 的 RDD 只有 79 张表（`rdd_data_structures_auto.c` 的 `>>>...ADDRESS_ARR` 统计），**无** `VPORT_CFG`、无 `RX_FLOW_CONTEXT`、无 ARL/bridge/TCAM 表。
- 但有 `RDD_VPORT_TO_CPU_OBJ`（40 字节，`V PORT_TO_CPU_OBJ_DTS`；`rdd_cpu_rx.c:195-203` 用 `rdd_cpu_vport_cpu_obj_init(0)` 把 0..39 全填 0）。
- RDD 枚举 `RDD_CPU0_VPORT = RDD_LAN_VPORT_LAST+1 = 9`（`rdd_runner_proj_defs.h:45-75`：LAN0..7 = vport 1..8，CPU0.. = 9..17）；`RDD_VPORT_LAST=40`（`rdd_data_structures_auto_gpl_6858.h:765+`）。
- reason 枚举 `CPU_RX_REASON_FLOW=2`（`rdd_data_structures_auto.h:3665`），`REASON_TO_TC[0..5]` = TC0（word0=0x3f），`TC_TO_CPU_RXQ[0]=0`（全 0），`EXC_TC_TO_CPU_RXQ` 全 0xff。
- `rdpa_port_ex.c:352`：`_port_cpu_obj_set()` 调 `rdd_cpu_vport_cpu_obj_set(port_vport, cpu_obj_idx)`；说明在旧 RDD 语义里，“vport → CPU object”就是主机收包的目的映射（value 0 = CPU object 0）。
- M8（新 RDD）不同：它用 flow cache/default-flow context 决定 action=host，再通过 vport_cfg SA/DA miss trap；CFE stock 没有这些。

**最优先实验假设（H1）**：在旧 RDD 中，`RX_FLOW[flow].virtual_port = RDD_CPU0_VPORT(9)` 即为“该 flow 送 CPU0”，DS 会产生 reason=FLOW(2)，查 `VPORT_TO_CPU_OBJ[9]=0` 得 CPU object 0，再经 `REASON_TO_TC[2]`→TC0→`TC_TO_CPU_RXQ[0]`→RXQ0→q256。
- 支持证据：vport 枚举 CPU vport 从 9 开始（vport 0..8 是 LAN/保留，0..6 被 CFE 的 LAN 映射使用，7/8 未用；9..17 是 CPU）；`VPORT_TO_CPU_OBJ` 40 项全 0；`CPU_RX_REASON_FLOW=2` 在 `REASON_TO_TC` 有效范围内；CFE 自己的 `rx_flow_to_vport` 只用了 1..7（`rdd_init.c:94-105`），从没给任何 flow 配过 9+，因为 basic restore 只做交换转发。
- 反向风险：若旧 RDD 的 DS 只按 vport 做bridge/lookup 而不识别 CPU vport，则会丢包/转发到未知 vport，需要在实验里读回 `RX_FLOW` 生效值、QM q256 DQM 计数、q268 计数、ring0 write_idx 来判断。
- 实验步骤（在 s3-impl TX 出包后，或独立于 TX 做）：
  1. 写 `RX_FLOW[295]` = vport 9 / flow_dest 0 / cntr 0（2 字节 BE；vport 字段 byte0 bits7:3：`9<<3 = 0x48` → byte0 `0x48`，byte1 `0x00`；即 16 位 BE 值 `0x4800`，用 `writew(cpu_to_be16(0x4800), mmio+0x24e)` 或 `writeb(0x48, ...+0x24e); writeb(0, ...+0x24f)`）。先读回原值（预期 `0x2000` 附近：byte0=0x20 (vport4), byte1=0x00）。
  2. 建 ring/feed（§2.2 3-7），唤醒 core1，登记 IRQ。
  3. 宿主 `ping`/`arping` 到板 192.168.1.77（LAN1 口）；同时看：`/proc/interrupts` 里 GICv2 160（xrdp）计数、driver 打印的 `ISR/ITR`、ring0 描述符 write_idx、`QM q256 TOTAL_VALID/POPPED`、`DQM q256` 统计。
  4. 若 H1 无效：试 H2（把 LAN 默认 flow/vport 配置成别的值，如 vport 0 / vport=17 CPU vport flood / `VPORT_TO_CPU_OBJ` 改非 0），H3（用 CFE 自带 `rdd_rx_flow_cfg` 语义：`dest` 字段选 IPTV=1？在旧 RDD `FLOW_DEST_IPTV_ID=1` 可能意味着 CPU/IPTV 通路，同样试 `0x4` bit2），H4（local IP/ICMP/ARP 由 MAC 层分类直接到 CPU 的 reason 路径，可能不需要 flow：见下）。
- **H4 补充**：旧 RDD 的 reason 枚举包含 `CPU_RX_REASON_ARP?` 等，CFE 的 `REASON_TO_TC` word0=0x3f 使 reason 0..5→TC0；但 BBH_RX/MAC 层是否会把 ARP/ICMP/broadcast/multicast 直接送 CPU 而不经 RX_FLOW，取决于旧 fw 实现（`runner_fw_1.c` 是二进制数组，无法静态确认）——可先不写 RX_FLOW，直接建 ring/feed 后从宿主发广播 ARP/ICMP，看是否已有 reason 6+ 或直接进 ring0（**最省事的旁路实验**；若广播已能进 CPU，则至少证明 ring/feed 路径通，再解决 unicast flow 295）。M8 的经验是 broadcast/multicast/ARP 走 `CPU_RX_REASON_ARP/BCAST/MCAST` 等（M8 probe 里有 reason 名称表和 `xrdp_m3_build_reason_table`），CFE stock 的 `REASON_TO_TC` 只有 0..5 有效（reason>5 的 TC 映射全 0），可能仍有其他 reason→TC0 的默认行为（表中 reason_to_tc 共 6 个字，覆盖 64 个 reason 的 4 位打包？需回放时确认——**注意** `REASON_TO_TC` 是 4bit/entry 打包，首字 0x3f 的含义是 reason 0..5 各 1? 还是 reason 0..5 映射到 TC0/TC1/...? 见下）。
  - 更正/细化：CFE 表写 `0x82220c20` 首字 `0x3f` = 二进制 `0011 1111`：每 4 bit 表示一个 reason 的 TC 值；因此 reason0→0xF? 不，小端位打包：`REASON_TO_TC[0] = 0x3f` 意味着 reason0（bits0-3）=0xF？15 无效；这个打包解读要对照 `RDD_CPU_REASON_TO_TC` 宏（`rdd_cpu_rx.h`）。**M9 在实验前应用宏/表回放确认 reason→TC 的准确打包方向**（`rdd_data_structures_auto.h` 中 `RDD_CPU_REASON_TO_TC_*` 宏给出 byte/word offset）。若 `0x3f` 实际是 reason0→TC0? 那也只有首个 reason 有效；但 fact 是 CFE 自己回放的值，无需改，只要实验时读 `q256` 与 `q268` 计数。
  - 为降低不确定性，**H1 实验时同时在 dmesg 读回**：`UBUS_SLV ISR/ITR`、`QM+0x2000`（TOTAL_VALID_CNT q256/q268）、`DQM` `PUSHED/POPPED`、`BBH_RX0` `RXRSTRST`、`SBPM INIT_FREE_LIST` 的 BSY/RDY 变化（BBH_RX 收包会消耗 SBPM 缓冲）。

---

## 3. 中断与 netdev

### 3.1 M8 的做法（已验证）

- GIC 中断号：`xrdp_m3_map_irq(rxq)`（`xrdp_m3_probe_main.c:1832`）用 `irq_create_of_mapping()` 对 `arm,gic-400` 的 `GIC_SPI 128+rxq` 生成 virq；p175 现场：ring0 → virq 36 / hwirq 160 = SPI 128，ring3 → 39（SPI 131? 实际 163），ring4 → 40，feed16 → 52/176（SPI 144）。M9 DTS 已有 `interrupts = GIC_SPI 128`（xrdp 节点），`platform_get_irq_optional` 在 6.18 得 virq 15（S2-5 实测），**正好是 RXQ0 的 SPI 128**，无需新增 DTS 项（若要 ring3/4/feed 中断才需补）。
- M8 两种收包模式（`xrdp_m3_netdev.c` 头注释 :1-12）：
  - `rx_mode=0`：线程化 IRQ（kthread）里循环 `rdp_cpu_ring_get_packet(M3_DATA_RING)`，每包 `xrdp_m3_netdev_rx_one()`，用 `netif_rx()`；
  - `rx_mode=1`：非线程化硬中断 + NAPI（`netif_napi_add_weight`、`netif_receive_skb()`）——p175 的 ping 5/5 是 `rx_mode=1`（NAPI）。
- 中断处理（`xrdp_m3_probe_main.c:2331-2360` + `xrdp_m3_ier_modify :1023`）：hard IRQ 读 `UBUS_SLV + 0x80`（ISR），只处理本卡位 `M3_RXQ`（bit0）；清 ISR（写 1 到对应位），禁止/调度；thread/NAPI 里循环取 ring0 包直到空或 `rx_budget`，随后 `rdp_recycle_buf_to_feed()`；`ITR`（+0x8c）写 0 清挂起（M9 S2-5 `bcm6858_s2_irq` 的 `writel(0, u+0x8c)`、`writel(isr, u+0x80)`、IER 写位已实测）。
- M8 netdev 收包：`xrdp_m3_netdev_rx_one`（`xrdp_m3_netdev.c:421-480`）解出 `info`（len/daddr/saddr/ethertype/vport/reason/...），`netdev_alloc_skb`+`skb_put_data`，按 `rx_mode` 调 `netif_receive_skb`/`netif_rx`；`ndo_start_xmit` 调 `xrdp_m3_send_tx`（probe main:2052 走 `drv_qm_cpu_tx(..., QM_QUEUE_CPU_TX_EGRESS,...)`）。
- netdev 注册与测试前置：`register_netdev`（`xrdp_m3_netdev.c:682`），`netif_napi_add_weight` :567；M8 文档（`M8-stageB-netdev-results.md`）记录 ICMP ping 5/5 需要内核 bridge/nft 放行（`nft add rule ... accept`），且需 `rx_mode=1`；`p174` rx_mode=0 也观察到 `netif_rx` 路径。**M9 最小阶段不用 nft**：用 `netif_receive_skb`/`netif_rx` 把帧送到内核协议栈，ARP 请求由内核 `arp_process` 直接回复（不需要 nft/桥），ping 回复由内核 ICMP 栈生成（TX 由 s3-impl/stock TX 送回），所以**到 ARP 回复这一步完全不需要 nft accept；ping 通过 host→board 的 ICMP echo request 进内核后回 echo reply 也不需要 nft**（M8 的 nft 是因为它走了 bridge/forward 链，或 M8 netdev 的包被 nft forward drop；M9 若只是设备本身的 IP，走 input 链，规则默认 accept）。

### 3.2 M9 在 crysister 驱动里的最小接入

- `bcm6858_xrdp_main.c` 现状（3293 行）：`probe` 在 :3170，`remove` :3262；已有 `platform_get_irq_optional`（返回 15）、`request_irq` 仅 Stage2 S2-5 用到（:2734）；**无 netdev/NAPI/RX 代码**。DTS 节点已有 `reg = xrdp 0x82000000 0xe51000` + `bbh-tx 0x82d00000 0x2000` + `bbh-rx 0x82d02000 0x2000` + `interrupts GIC_SPI 128`（`M9-stage3-port-map.md` 与 m9 日志；LAN1 的 BBH_TX 实例1 `0x82d04000` 尚未映射，需要补，或按 `bcm6858_bbh_tx_inst` 用 xrdp+offset）。
- 最小接入点（新建 `bcm6858_rx.c` 或加在 main.c 末尾，不碰 s3-impl 的 TX 函数）：
  1. `probe` 末尾（TX/UBUS 初始化之后）：如果 `rx_enable` 模块参数=1，分配 coherent ring/feed buffers，写 ring 描述符（§2.2），配 coalescing，写 `RX_FLOW[295]`（H1），唤醒 core1 线程，`request_irq(irq, handler, IRQF_SHARED, "xrdp_rx", priv)`，`register_netdev`。
  2. `ndo_open`：清 ISR/ITR、`writel(ier | 1, u+0x88)`；`ndo_stop`：关 IER、清 ring。
  3. IRQ：hard handler 读 ISR bit0 → 清 ISR & ITR → `napi_schedule` 或线程化处理；poll 每次最多 64 包（M8 `napi_budget`），取包→`netif_rx`/`netif_receive_skb`→回收 feed 缓冲，直到空或预算用完；返回 `napi_complete_done` 前重查 ISR 防丢。
  4. `ndo_start_xmit`：先可直接返回 `NETDEV_TX_OK` 且 `dev_kfree_skb`（最小 RX 实验只要收包，不需要回复）；等 TX 接入后再把 skb 交给 s3-impl 的 CPU_TX（或 stock q257 路径）。MAC 地址用 DT/常量或 `eth_hw_addr_random`；IP 由用户态 `ip addr add 192.168.1.77/24 dev xrdp0` 配，或 netdev 不做 ARP 回复仅做抓包验证。
  5. 调试：netdev 注册名为 `xrdp0`，`ethtool -S`/debugfs 暴露计数：ISR 次数、ring0 read/write idx、q256/q268 DQM 计数、RX 描述符字节 dump（前 16B+前 64B payload），便于 H1 判断。
- `xrdp_m3_netdev.c`（约 760 行）可复用比例：
  - 可复用（概念/结构）：netdev 注册/注销、`rx_mode`/NAPI 配置、`netif_rx`/`netif_receive_skb` 分支、`xrdp_m3_netdev_rx_one` 里“描述符→skb”的字段组装（需按 M9 的 16B RX 描述符解码重写，不能直接用 `RDD_CPU_RX_DESCRIPTOR_DTS`？可以复用同一结构体定义：字段布局一致；只是别依赖 rdpa 的 `rdp_cpu_ring_*` API）。
  - 不复用：`rdp_cpu_ring_get_packet`/`rdp_recycle_buf_to_feed`/`rdd_ring_init`/`request_irq` 的 rdpa 封装——M9 需自写直接 MMIO 版本（约 200-300 行）。综合复用度约 40–50%（netdev/NAPI/协议栈侧约 150 行，ring/寄存器侧重写）。
- 不要复制 `xrdp_m3_probe_main.c` 的 1 万行（它包含大量 PON RDD 依赖、`data_path_init()`、旧版面 QM/RDD 表地址，与 CFE stock 不兼容）；只抄它 q257 门铃片段（:2239-2252）、M8 ring/feed 描述符初始化语义（`rdd_cpu_rx.c:69-149`）和中断位操作（`bcm6858_s2_irq` 已有）。

---

## 4. 最小 RX 验证实验（S3b-1）

前置：s3-impl 完成“TX 出包”或至少不破坏 core1；板子 LAN1 接宿主；已知宿主机到板子的路径（192.168.1.x）。**全程只读寄存器+写本实验自己的 ring/表项，不动 core1/2 固件。**

### 4.1 步骤 0：确认 stock 状态（不建 ring 也能看）

读回并记录（一次 dmesg dump 或现有 S2 decode）：
- `RNR core0/1/2 GLOBAL_CTRL` EN=1；core1/2 INST 首字 = `0x06800006`/`0x06800006`?（core1 fw 首字？看 runner_fw_1.c；至少 core0/1/2 均非 hb 特征字）。
- `QM 0x330/0x334/0x338/0x33c` = g3 值；`0x380..0x38c` = g8 值；`0x30` = `0x00380000`（0x38000000>>8，若 relocation 已做）。
- `BBH_RX0 0x3c` = 3, `0x64` = 0xf。
- `UBUS_SLV 0x80` ISR、`0x88` IER、`0x8c` ITR。
- `core1 MEM 0x8222024e`（RX_FLOW 295）原值（应 vport4：byte0=0x20, byte1=0x00）。

### 4.2 步骤 1：建 ring/feed（不发包）

按 §2.2 写：ring0 描述符 @`0x82223000`，feed 描述符 @`0x82220ce0`，`FEED_RING_INT_THRESHOLD` @`0x82220d4a`，coalescing @`0x82220800`/`0x82220bf0`，预填 feed（64 个 512B 缓冲）；唤醒 core1 线程 1/2/3；IER bit0 置位。预期（无包时）：
- `rdd_cpu_get_read_idx/write_idx` 均可读，ring0 write_idx=0，read_idx=0；
- 无 ISR bit0、无 IRQ；`BBH_RX0 ENABLE=3`；`SBPM INIT_FREE_LIST` RDY=1 且 BSY 不增长（没有被 RX 消耗）。
- 若 feed 预填后 SBPM BSY 立即增长/报错，说明 feed 缓冲不被 BBH_RX 接受（检查物理地址窗口/字节序）；若 ITR 立刻置位但无包，检查是否历史遗留 ISR 未清。

### 4.3 步骤 2：H1（flow 295 vport=9） + 宿主发包

1. 写 `RX_FLOW[295]` = vport 9、cntr 0（见 §2.6；`writew(cpu_to_be16(0x4800), 0x8222024e)`，写前先读回）。
2. 宿主发：`arping -I ethX -c 3 192.168.1.77`（或 `ping -c 3 192.168.1.77`；ARP 未解析会先发 ARP 广播）。更精确的触发：在宿主用 `arp -d 192.168.1.77; ping -c 1 192.168.1.77` 制造 ARP request（广播帧，DA=ff:ff:ff:ff:ff:ff，EtherType 0x0806，SPA=宿主 IP，TPA=192.168.1.77），观察板子是否收到并（若建了 netdev+IP）内核回 ARP reply。
3. **同时观测（每次发包前后各读一次；M9 可按 `bcm6858_stage3` 的日志方式打印）**：

| 观测点 | 地址/来源 | 期望（H1 成立） |
|---|---|---|
| UBUS_SLV ISR/ITR | `0x82d2a080`/`0x8c` | ISR bit0=1（ITR 置位），IRQ 计数 +1；处理完驱动清后回 0 |
| ring0 write_idx | core1 MEM `0x82223004` 低 16 位（BE 读回） | 从 0 → 1（每收 1 帧 +1，模 entries） |
| ring0 首描述符 | core1 MEM `0x82223000` 指向的 host ring 内存 | 16B RX desc：`abs=1`、`packet_length=60`、`reason` 非 0（期望 2=FLOW 或广播/ARP 对应 reason）、`from_feed_ring=1`、`host_buffer_data_ptr` 落在预填 feed 缓冲物理地址集合内；payload 前 6 字节 = 宿主 MAC，EtherType 0x0806 |
| QM q256 队列计数 | `QM+0x2000 + (2*256)*4 = 0x82102000+0x800 = 0x82102800`（TOTAL_VALID_CNT 第 0 字）| 入队计数增加（若驱动在 poll 前停顿）；与 `QM+0x6000+256*4` PDFIFO 指针变化 |
| QM q268 计数 | `0x82102800 + (2*268)*4` | 若路径落到 copy 队列，则 q268 增而 q256 不增（“接收落在哪个队列”的判据）|
| QM q256/q268 PDFIFO | `0x82106000+256*4` / `+268*4` | wr/rd 指针前进 |
| BBH_RX0 | `0x82d02000+0x3c`=3；SBPM/BFM 分配计数 | BBH_RX 无直接包计数寄存器（decode 无 PKT_CNT），用 SBPM `INIT_FREE_LIST`/`FPM STAT2 tokens` 的可用缓冲数减少来间接确认“BBH_RX 确实收到帧” |
| DQM 统计 | `0x8218004c+0x1c/+0x20/+0x18` | PUSHED/POPPED/TOK_USED 随收包变化（M9 `bcm6858_stage3` 已有打印）|
| `/proc/interrupts` | 行 `xrdp`/GICv2 160 | 每包 +1（NAPI 合并可能 <1 包/irq，注意 coalescing 500us/32pkt）|

4. 判读：
   - **q256/PDFIFO 动但 ring0 不动**：core1 线程 1 没跑/没唤醒，或 feed ring 空/描述符无效（检查 feed 描述符字节序、`number_of_entries` 字段、`write_idx` 初值）。
   - **q256 不动、q268 动**：flow 落到了 copy 路径（与 q256 的差别：q268 是 CPU_RX_COPY，可能要求 descriptor `abs`/copy 配置不同）；优先按 q256 调（`TC_TO_CPU_RXQ[0]` 应为 0 而不是 3/4）。
   - **ring0 动、ISR 不动**：coalescing 线程 3 未唤醒或 timer 未配；先轮询 ring0 write_idx 判断“数据面通了”，再修中断。
   - **全部不动**：BBH_RX 是否真收到（SBPM 是否消耗）→ 若 SBPM 也不动，检查 LAN1 的 MAC/XLMAC 是否已由 CFE/TX 配好（LPORT、XLMAC 模式、M9 stage3_lport）；若 SBPM 动但 q256/q268 不动，H1 失败 → 试 H2/H3/H4。

### 4.4 步骤 3：回 ARP 的端到端（stock TX 路线）

- 只有在 §4.3 能收到 ARP 帧后才做：确认 `netif_rx` 后内核生成 ARP reply（需给 `xrdp0` 配 192.168.1.77/24 和 MAC；用 `ip link set xrdp0 up`），内核发出的 ARP reply skb 进 `ndo_start_xmit` → s3-impl TX（自研微码或 stock q257）。
- 若走 stock TX：必须写 g4/g5（CFE-stock 值，§2.1 表），使能 q257/q258 在 `0x82241360` 的 bit1/bit2（CFE 已使能，读回确认），并确认 core0 image0（DS_TM）与 core2 image2 均在跑、`CPU_WAKEUP` 含 core2 thread0/1 与 core0 thread1。**若 core0 仍是 hb 自研微码，stock TX 的 DS 队列不会工作**，此时只能由 s3-impl 的自研 TX 负责回包。
- 宿主看到 ARP reply（`arping` 显示 reply）→ `ping -c 5 192.168.1.77` 5/5 → 达成“LAN1 ping”。

---

## 5. 回到 LAN1 ping 的检查单

| # | 步骤 | 照抄/参考 | 对 M9 需改什么 | 风险/验证 |
|---|---|---|---|---|
| 1 | LAN1 L2 出包（TX） | s3-impl 现有 hb/inj TX 或 stock q257（`bcm6858_stage3_send_arp :2188-2270`） | 若转 stock：写 g4/g5 用 **CFE-stock 值** `0x1640/0x15c0`、`0x1680/0x1600`（不是 M8 的 0x2480/0x23c0）；核心0 恢复 stock image0；核心2 保持 CFE stock image2 并唤醒 thread0/1 | 高风险点：混用 M8/PON 与 CFE 表地址；验证 `BBH_TX0 DDRTMBASEL=0x38000000`、`DS_TM SCHEDQ`、q257 `TOTAL_VALID`/BBH_TX DBG `PDDROPT/STSCNT`、宿主 tcpdump 见 ARP |
| 2 | LPORT/XLMAC 初始化 | M9 `bcm6858_stage3_lport` 已做；参考 `M9-stage3-lport-mac-design.md` | 确认 LAN1（XLMAC1_0_RGMII）的 port enable、速率、MAC 配置在每次 probe 后保持；BBH_TX 实例1 `0x82d04000` 需要映射（DTS 目前只 map 实例0） | 风险：实例1 的 DDRTM relocation 已在 stage3 循环 0..7 覆盖（`bcm6858_xrdp_main.c:2343-2395`），但 DTS/`bbh_tx` 指针只给实例0；需扩展 map 或 `ioremap` |
| 3 | 保留/恢复 RX stock 固件 | 不碰 core1/core2；core0 不 halt 或从 `runner_fw_0.c` 恢复（§1.3） | `bcm6858_stage2` 默认不跑并改模块参数守卫；保留 FPM relocation（QM/DQM/BBH_TX/RNR）；RDD 表保持 CFE-stock 布局（`bcm6858_ds_old` 分支） | 验证：core1/2 EN=1；core1 INST 首字=runner_fw_1 首字；core0 若恢复则=0x06800006 |
| 4 | flow 295 → CPU trap | H1：`RX_FLOW[295]` vport=9（§2.6）；备选 H3 dest bit/ `VPORT_TO_CPU_OBJ`；H4 广播/ARP 直通 | 新写 2B 表项；读回验证；实验日志记录 ISR/q256/q268/ring0 | 最大未知；失败时不要动 core1/2，改试下一假设 |
| 5 | QM 组/队列 | g0/g3/g8 已由 CFE 配好（读回校验）；q256 已 enable（`0x82241360` bit0）；不要重配 g3/g8 | 若顺带做 stock TX，补 g4/g5；不要用 M8 的 g4/g5 地址 | 验证 g3/g8 读回=表值；q256 门铃不走 `QM+0x600`（仅 TX 用） |
| 6 | host ring0 / feed ring | M8 `rdd_cpu_rx.c:69-149`、`rdp_cpu_ring_inline.h:221-296,330-430`、`rdp_cpu_ring.c:1113-1147` | 直接 MMIO 实现 ring/feed 描述符（16B/8B BE）与预填 feed（64 个 512B DMA 缓冲）；coalescing 500/32；唤醒 core1 thread1/2/3 | 风险：feed 描述符字节序/`number_of_entries` 单位（`(N+31)>>5` data / `(N+31)>>6` feed）、`write_idx_init=entries-1`；验证：ISR bit0 + ring0 write_idx 前进 |
| 7 | IRQ/NAPI | M8 `xrdp_m3_probe_main.c:1832,2331-2360`、`xrdp_m3_netdev.c:421-480,567,682` | 复用 DTS `GIC_SPI 128`（=virq15）；`request_irq(IRQF_SHARED)`；hard+thread/NAPI；ITR 写 0、ISR w1c | 验证 `/proc/interrupts` 计数、`ITR` 读回 |
| 8 | netdev 收包 | M8 netdev 框架；M9 新建最小 netdev（register_netdev，ndo_open/stop，xmit stub/接 s3-tx） | 不需要 nft/bridge；`netif_receive_skb`（NAPI）或 `netif_rx`；给设备配 IP/MAC（或至少抓包打印） | 验证：宿主 arping 到 192.168.1.77 时 dmesg 打印收到的 ARP 帧（src/dst/len/reason）|
| 9 | ARP/ICMP 回复 | 内核栈自动回复（dev 有 IP）；TX 用 #1 | 若用 stock TX：先确保 #1 的 g4/g5/core0 恢复；若用自研 TX：保持一致 | 验证：`arping` 收到 reply；`ping -c 5 192.168.1.77` 5/5；失败时先确认帧已进内核（rx_one 打印）再查 TX 路径 |
| 10 | 回归/清理 | 模块参数（rx_enable、restore_core0、stock_tx）默认值要保守；移除/隔离 S2 破坏性步骤 | m9r 的 hb core0 覆盖不默认执行；每次启动 CFE 已恢复 stock，所以“默认不碰 core0”即天然 stock | 掉电重启后重复 #3/#4 验证 |

---

## 6. 风险与未决

1. **最大未决：CFE stock 精简 RDD 如何把 LAN1 帧 trap 到 CPU**。CFE stock 没有 M8 的 vport_cfg/default-flow/ARL；H1（flow→CPU vport 9）是最有根据的假设，但需实验确认；H3/H4 为备选。若全部失败，再考虑：(a) 加载 M8 PON fw 并移植 M8 RDD 表初始化（代价大），(b) 自研 RX 微码（s3-impl 已有 hb/inj 框架，可在 core3..15 跑 RX 微码，但需要实现 BBH_RX 描述符→host ring，工作量高）。
2. **`REASON_TO_TC` 打包/位序**：CFE 值 `0x3f` 的位域语义需要用 `RDD_CPU_REASON_TO_TC` 宏确认（不能想当然按“reason 2→TC0”），实验时直接观察 q256 vs q268 落点最可靠。
3. **`CPU_WAKEUP` 语义**：按位使能还是 W1S；M9 现有 m9r 对 core0 用 `CPU_WAKEUP` 的方式（见 driver stage2）可作参考；唤醒 core1 后需读回/看线程 PC 是否前进（`RNR core1 +0x5c` PC_STS）。
4. **FPM/SBPM 窗口**：relocation 后 RNR `CFG_DDR_CFG` base=0x38000000；host ring/feed 缓冲在任意 <1GiB DDR（UBUS win0=1GiB coherent，`bcm6858_xrdp_main.c:1104,1217-1221`）。若 BBH_RX/RNR 拒绝访问（SBPM 不消耗/描述符无效），先把 ring 缓冲挪到 0x38000000 pool 内做对照（**待实验**）。
5. **TX/RX 路线耦合**：core0 自研微码与 stock image0 二者只能选一；若选 stock image0，s3-impl 的 TX 要重做（M8 的 `drv_qm_cpu_tx` 路线）；若保留自研 TX，RX 只依赖 core1，二者可解耦，但“回 ARP”依赖自研 TX 正确。
6. **DTS/LAN1 实例**：BBH_TX 实例1（0x82d04000）与可能的 QM/RNR 没在 DTS `reg` 里；driver 用 `priv->xrdp + offset` 即可访问（xrdp 窗口 0xe51000 覆盖 0x82d04000? xrdp base 0x82000000 + 0xe51000 = 0x82e51000，包含 0x82d04000，是的），但 `priv->bbh_tx` 只 map 了实例0；需用 `priv->xrdp + (0x82d04000-0x82000000)` 或 ioremap 实例1。
7. **M9 现有 stage2 破坏性代码**：`bcm6858_stage2`/`stage2_6b` 会 halt core0，若在 probe 默认执行会破坏 stock 路线；必须改成 opt-in 并确保实验后可从 `runner_fw_0.c` 恢复。
8. **MMIO 互斥**：s3-impl 正在上板做 TX，本调研所有寄存器写都未执行；待 TX 稳定后由同一驱动/单串行流程做 RX 实验，避免并发写 QM/RNR。

---

## 附：关键文件与行号索引

- CFE stock fw：`CFE-0034-source/sdkroot/rdp/projects/XRDP_CFE/firmware_bin/runner_fw_0.c`（以及 `_1/_2`）
- CFE restore 表：`CFE-0034-source/sdkroot/cfe/cfe/board/bcm63xx_ram/src/data_path_init_basic_data.h`（及 `.../rdp/projects/XRDP_CFE/drivers/rdp_subsystem/BCM6858/data_path_init_basic_data.h`）
- CFE 启动调用：`CFE-0034-source/sdkroot/cfe/cfe/board/bcm63xx_ram/src/dev_bcm63xx_eth_impl3.c:396-470`（`data_path_init_basic` 在 :461）；flow 映射 :278-286, :349；host ring 运行时 init :255-350
- CFE QM group 配置：`CFE-0034-source/sdkroot/rdp/projects/XRDP_CFE/drivers/rdp_subsystem/BCM6858/data_path_init.c:1371-1690`（g0 :1552-1609、g3 :1612-1627、g4/5 :1629-1654、g8 :1673-1689）；线程号 `CFE-0034-source/sdkroot/rdp/projects/XRDP_CFE/drivers/rdd/rdd_data_structures_auto.h:3160-3196`；FIFO 表地址 `.../drivers/rdd/rdd_runner_defs_auto.h:218,256,272,285,421,439,452,466`；vport 定义 `.../drivers/rdd/rdd_runner_proj_defs.h:45-73`；core↔image `.../drivers/rdd/rdd_map_auto.c:38-40`；queue enable `.../drivers/rdd/rdd_scheduling.c:200-217`；rdd init :566-579, :625-632；`rdd_cpu_rx.c:182-223,226-248`
- CFE 精简 RDD 表：`.../drivers/rdd/rdd_data_structures_auto.c`（79 表）
- M8 PON stock fw：`port/rdpa-core/rdp_subsystem/runner_fw_0..4.c`；loader `port/rdpa-core/rdp_subsystem/rdp_drv_rnr.c:138-205`、`fw_binary_auto.c:43-50`；M8 完整 data_path_init：`port/xrdp/gen-src/rdp_subsystem/data_path_init.c:1190`
- M8 RX 控制面：`port/xrdp/xrdp_m3_probe_main.c:3779-3935`（RX_FLOW/def_flow/vport_cfg/bridge hash）；ring/feed：`:3942-4035`（feed）、`:4174-4235`（data ring+coalescing）；IRQ：`:1023,1832,2331-2360`；netdev：`port/xrdp/xrdp_m3_netdev.c:421-480,567,682`
- M8 环描述符/取包/回收：`port/rdpa-core/rdd/rdd_cpu_rx.c:69-149`、`port/rdpa-core/rdp_subsystem/rdp_cpu_ring_inline.h:221-296,330-430`、`port/rdpa-core/rdp_subsystem/rdp_cpu_ring.c:1113-1147`
- M9 driver：`work/m9-build/owrt-crysister/target/linux/bcmbca/files-6.18/drivers/net/ethernet/broadcom/bcm6856_xrdp/bcm6858_xrdp_main.c`（decode :895-1061；QM/ITR :111,:730-760,:1294-1310；S2-6b :1336-1705；DS 布局 :1775-1786；stage3 :2160-2400；probe :3170）
- 既有日志：`docs/plans/M9-stage2-board-log.md`（m9f–m9r）、`docs/plans/M9-stage3-port-map.md`（§4 已写的 RX 草案）、`docs/plans/M8-stageB-netdev-results.md`
