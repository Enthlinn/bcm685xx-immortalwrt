# M8 硬件加速：路线 B 前期准备（6856 式自研 Core0 微码 + natc kmod → 6858/M8）

- 日期：2027-01-01
- 输入：用户 m09440「那就先把 C 做了，B 也准备上」；lead 任务 m05717。
- 范围：**只读调研**；唯一写文件本文件。不改代码、不构建、不上板、不加载任何东西。所有寄存器读写/上板动作均为给后续实施者的计划。
- 基线文档：`docs/plans/M8-hwaccel-recon-oss-refs.md`（主线 bcm_sf2/CFP 与 6856 开源 xrdp 对照；本文件是其路线 B 的展开）、`M8-hwaccel-recon-crysister.md`（6856 源码结构/许可/接入面）、`M8-hwaccel-recon-crysister-egress.md`（**当前不存在**，未纳入）、`M8-hwaccel-WRAPUP.md`、`M8-hwaccel-e5-rootcause.md`、`M9-6856-to-6858-map.md`、`M9-WRAPUP.md`、`M9-stage2-rnr-bbh-design.md`、`M9-stage2-rnr-hb.S`、`m9-fw0-recon.md`。
- 标记：`[确]` 源码/汇编/板测证据；`[推]` 由结构/已证事实推断；`[待核]` 需只读核对；`[U]` 未知。

---

## 0. 结论摘要

1. **M8 stock 实际运行 16 核、不是只跑 3 核**：`rdp_core_to_image_map[]` 为 `core0..3 = image0..3`、`core4..15 = image4`；`drv_rnr_load_microcode()` 对 16 核全部装 `fw_inst_binaries[]`（`core0..3=fw_0..3`，`core4..15=fw_4`）；`RNR_LAST` 只在 `_CFE_REDUCED_XRDP_` 下才是 2，M8 驱动未定义该宏，默认 `RNR_LAST=15`，`rdp_block_enable` 走 `for idx 0..RNR_LAST rnr_enable_set(idx,1)` → **16 核全 enable**。即：core0=fw0(DS_TM)、core1=fw1(CPU_RX+copy)、core2=fw2(CPU_TX)、core3=fw3(US_TM)、core4..15=fw4(processing)。
2. **p206 L2 硬件桥接依赖 core0 (fw0, DS_TM) 的出向调度**：p206 的 ARL 查表/转发矩阵由 XRDP 硬件完成（fw4 计数 0 是事实，见 `e5-rootcause.md` §26），但 p206 同时配置了 **DS TX QOS mapper**（`tx_qos_map=1`）把 LAN vport 的 `TX_FLOW_TABLE[0x100|vport]` 指向 **QM DS 队列 q160/161/164**（`M8-hwaccel-WRAPUP.md:56-62`）；这些 DS 队列由 **core0 fw0 的 thread1(update_fifo)+thread4..10(tx_task) 调度到 BBH_TX**（`m9-fw0-recon.md` §2.1；M9 实证：覆盖 core0 固件后失去 DS_TM，`BBH_TX1` 计数全 0，见 `M9-WRAPUP.md:219,234`）。因此 **不能直接把 core0 换成 6856 式 fastpath 微码**，否则 p206 L2 吞吐与 LAN TX 会停摆（[推]，强证据：M9 m9r）。
3. **可行的共存路线是"不碰 core0/1/2，占用 12 个 processing 核中的 1 个"**（例如 core15）：6856 微码的新栈放在一个 `image_4` 核上（reset 该核 → 清 MEM/CNTXT → 载 6858 版 host-bridge+natc 微码 → 经 QM 组/dispatcher VIQ 只接管指定队列/端口）。这保留 p206 L2、CPU RX/TX、fw4 的 11 个核不动，且天然是"只接管部分队列/部分端口"（QM group 按 (bb,core,task) 绑定；dispatcher reorder VIQ 按 runner 核/线程绑定）。
4. **6856 微码/驱动不能整包照搬**，需改：
   - RNR context 布局：6856 stride `0x60`（无洞）→ 6858 stride `0x80`（每 4 word 留 1 洞，`R16` 在 `thread*0x80+0x28`，`R14` 在 `+0x20`）〔`M9-WRAPUP.md:198`；(m9m)〕；
   - 启动/唤醒：6858 上 `GLOBAL_CTRL.EN=1` 不取指，需写 `CNTXT[t].r16=(bytePC<<16)` 再写 `RNR_REGS.CFG_CPU_WAKEUP(+0x04)=thread`；**自旋线程无法被 EN=0 抢占/复位**（`M9-WRAPUP.md:199`）；
   - 通知/中断：6856 `UBUS_SLV_ITR=0x82d9808c` + SPI 128 → 6858 `UBUS_SLV=0x82d2a000, ITR=+0x8c` + `GIC_SPI 160/161`；6858 `dma_wr` 必须用偶寄存器对且 `rX+1=0`，写 UBUS 为原样字节序，且 RNR_QUAD UBUS decode `win0` 要先放行（`M9-WRAPUP.md:210`）；
   - NATC 结果/key 布局：6856 natc 用自定的 16B key/32B res 与自己的寄存器定义（`NATC_ENG_*`），6858 stock 已由 `natc_init()` 配好 **2 表×16B key/80B total（16B key+64B result）/32768 项/8 bins、`cache_update_on_reg_ddr_lookup=1`**，结果=4B wrapper+60B `RDD_FLOW_CACHE_CONTEXT`（`data_path_init.c:1673-1772`；`e5-rootcause.md` §13）。**推荐保留 6858 NATC 初始化与结果布局，改微码适配它**（而不是在 6858 上重配 6856 的 NATC 布局）。
   - 许可：6856 全链 **GPL-2.0-or-later**（`bcm6856_natc.c:1,6855` 等），M8 `port/xrdp` 是 GPL-2.0，兼容；移植需保留 SPDX/版权。
5. **B0/B1 建议顺序**：B0（离线映射+6858 版 `.S/.bin` 草案）→ B1-0（只读摸清 16 核占用/QM 组/VIQ，选备核）→ B1-1（备核加载 probe 微码+回退）→ B1-2（备核 NATC 查表+改写+注入一帧）→ B1-3（接一条队列/一个端口）。**任何一步都不能动 core0/1/2 与已存 p206 表**；板测用冷启恢复，全部可回退。

---

## 1. 组件映射表（6856 → 6858 / M8）

### 1.1 寄存器 / 基址

| 组件 | 6856 源码值 | 6858 / M8 实测或源码值 | 差异/结论 | 证据 |
|---|---|---|---|---|
| RNR Core0 MEM | `0x82c00000`（`RNR_MEM`；ring 放 `0x82c00800/0x82c00c00`） | `0x82200000`（core0）；16 核：`0x82200000 + quad*0x100000 + core*0x20000`，每核 `0x4000` | **需改**（基址、核数 16 vs 8、MEM 16KB） | `M9-6856-to-6858-map.md`；`M9-stage2-rnr-bbh-design.md:39-41`；`bcm6856_natc.h:31,93,97` |
| RNR Core0 INST | `0x82c10000`（推断自 6856 `0x82d00000` regs 体系） | `0x82210000`；`INST = MEM+0x10000`，每核 `0x8000`（8192 words） | **需改** | `rdp_drv_rnr.c:138-199`；`86d...` `XRDP_RNR_INST` |
| RNR Core0 CNTXT | `0x82c18000`；16 线程×32 word，stride `0x60` | `0x82218000`；16 线程×32 word，**stride `0x80`**（R8..R31 每 4 word 留 1 hole） | **需改（关键）** | `rnr_host_bridge.S` 注释；`rnr-context.md:21-25,31-33`；`M9-WRAPUP.md:198` |
| RNR REGS（全局/核） | `0x82d00000`（`BCM6856_RNR_REGS_BASE`） | `0x82280000 + quad*0x100000 + core*0x1000`；全局属性 `RNR_QUAD=0x82288000+quad*0x100000` | **需改**（6856 单窗 vs 6858 每核窗+quad） | `bcm6856_natc.h:93,97`；`M9-stage2-rnr-bbh-design.md:37-41` |
| RNR_QUAD | `0x82d08000`；power_save 在单窗偏移 | `0x82288000+quad*0x100000`；`+0x570/0x574` 为 `POWERSAVE_CONFIG/STATUS`（**不是复位**） | **需改**；复位需 BPCM `SR_CONTROL` toggle（M9 坑） | `bcm6856_natc.h:97`；`M9-WRAPUP.md:217` |
| UBUS_SLV / ITR | `0x82d98000`；`ITR=+0x8c`（`0x82d9808c`），SPI 128 | `0x82d2a000`；`ISR+0x80/ISM+0x84/IER+0x88/ITR+0x8c`；`GIC_SPI 160=XRDP_QUEUE_0`、`161=XRDP_QUEUE_1` | **需改**（地址/中断号不同）；6858 `dma_wr` 写 ITR 需偶寄存器对、win0 放行 | `bcm6856_natc.h:101`；`M9-6856-to-6858-map.md`；`6858_intr.h:41,143-158`；`M9-WRAPUP.md:210` |
| QM | `0x82100000` | `0x82100000`（**同址**）；6858 stock 已配 g0/g3/g8（g0 q160..255→core0 t1、g3 q256→core1 t2、g8 q267-268→core1 t14；g4/g5 未配） | **地址相同，实例配置需按 6858** | `bcm6856_natc.h:27`；`M9-WRAPUP.md:207` |
| FPM | `0x82a00000` | `0x82a00000`（**同址**）；6858 池 0x0f000000 在 Linux RAM → 须迁到 `0x38000000`（`QM.FPM_BASE_ADDR=0x380000` 等） | 地址同，池不同 | `bcm6856_natc.h:29`；`M9-WRAPUP.md:205` |
| PSRAM / SBPM 缓冲 | `0x82d99000` 等 | PSRAM 四 quad：`0x82600000/0x82700000/0x82800000/0x82900000`；SBPM 寄存器 `0x82d2c000`（6856 SBPM `0x82d99000`） | **需改** | `bcm6856_natc.h:109`；`M9-stage2-rnr-bbh-design.md:130,146` |
| TCAM | `0x82e00000`（`BCM6856_TCAM_BASE`） | `0x82e00000`（`port/xrdp/tcampeek/tcampeek.c:13`） | **地址碰巧相同**，但 6858 TCAM 表/命令格式须用 `rdd_tcam`（`tcam_flow` 已有） | `bcm6856_natc.h:111`；`tcampeek.c:13` |
| HASH | `0x82e20000`（`BCM6856_HASH_BASE`） | 6858 HASH 基址未在源码确认（M8 用 `drv_hash_*` 访问 ARL/HASH 表） | **[U]** 需从 `rdd_hash`/AG 常量取 | `bcm6856_natc.h:113` |
| CNPL | `0x82e48000` | 未确认；M8 有 `cnpl_init`（`data_path_init`） | **[U]** | `bcm6856_natc.h:115` |
| NATC | `0x82e50000`（`BCM6856_NATC_BASE`）；寄存器：`NATC_ENG_BASE(e)=0x10+e*0xa0`（`CMD_STATUS+0`、`HASH+8`、`HIT_COUNT+0xc`、`BYTE_COUNT+0x10`、`PKT_LEN+0x14`、`KEY_RESULT+0x20+w*4`）；`NATC_CFG_BASE(t)=0x290+t*0x10`（KEY/RES ADDR LO/HI）；`NATC_CTRS_BASE(t)=0x310+t*0x14` | **`0x834a0000`**（`6858_map_part.h:172-173`，size `0x1000`）；6858 stock `natc_init()`：2 表、16B key、80B total、32k 项、8 bins、`cache_update_on_reg_ddr_lookup=1`、`natc_enable=1`、`ddr_enable=1`；key/res 在 DDR `rdp_ddr_rnr_tables_base_virt`（0x37800000 区） | **地址/寄存器布局/NATC 结果格式均不同**（6856 16B key+32B res vs 6858 16B key+64B res）；**建议保留 6858 NATC init，微码适配 6858 布局** | `bcm6856_natc.h:117,182-221`；`6858_map_part.h:172-173`；`data_path_init.c:1673-1772`；`e5-rootcause.md` §13 |
| BBH_TX / BBH_RX | 单窗 `0x82c00000`；host ring 在 `+0x800`(RX)/`+0xc00`(TX)，64×16B | 8 组 per-core：`TX 0x82d00000+0x4000*i`、`RX 0x82d02000+0x4000*i`；**无窗口内 host ring**；stock host ring 在 DDR/描述符环（`rdd_cpu_ring_descriptor`） | **需重写 BBH/ring 模型**（6856 直接写窗口 ring，6858 走 QM → BBH_TX PD FIFO） | `M9-6856-to-6858-map.md:61-95`；`M9-stage2-rnr-bbh-design.md:102,110`；`cfe-ref.md:114-116` |
| DSPTCHR | 6856 未细列 | `0x82d20000`（`DSPTCHR`） | host 侧用现有 `rdd` | `M9-stage2-rnr-bbh-design.md:130` |
| LPORT / XLMAC | n/a（6856 为 UNIMAC） | LPORT `0x80138000`（MDIO 真址 `0x8013d400`）；XLMAC 寄存器见 `M9-stage3-port-map.md` | 6858 专用；自有微码若要发到 LAN 口需走 BBH_TX→XLMAC（bb_id） | `M9-stage2-rnr-bbh-design.md:130` |
| GIC | SPI 128 | `GIC_SPI 160/161`（`XRDP_QUEUE_0/1`）；LPORT 58/60；SYSPORT 192/FPM193/HASH194/QM195/DSPTCHR196/SBPM197 | **需改** | `6858_intr.h:41,143-158` |
| GPIO / LED | 无（6856 驱动不碰 GPIO） | 6858 GPIO `0xff800500`（`port/support/bcm_gpio_impl1.c`）；LED 由 OpenWrt 用户态 | 路线 B 用不到（开关那步才用 GPIO 复位 PHY） | `M9-6856-to-6858-map.md` |
| RNR 调度/IRQ | 6856 驱动用 `UBUS_SLV` ITR；RNR 内 INT_CTRL 未用 | 6858 `RNR_REGS INT_CTRL/INT_MASK(0x08/0x0c)` 为 UNUSED；host 通知用 `UBUS_SLV.ITR`；RNR 侧中断不用 | **同思路需改地址** | `M9-stage2-rnr-bbh-design.md:156`；`M9-WRAPUP.md:199` |

### 1.2 微码（`rnr_*.S`）可复用度

| 6856 微码 | 规模 | 6858 可复用性 | 必改项 |
|---|---|---|---|
| `rnr_host_bridge.S`（`vec_boot`/`vec_trap`/`rx_entry`/`tx_entry`；CNTXT 0x60；RX/TX ring 0x800/0xc00；ITR 0x82d9808c） | 378 行 | **思路/结构可复用**；M9 已有实证的 6858 PoC `docs/plans/M9-stage2-rnr-hb.S`（205 行→137 words：ITR、`dma_wr`、host↔MEM 闭环、`dma_rd`） | CNTXT stride 0x60→0x80、地址/基址（CNTXT 0x82218000、ITR 0x82d2a08c、SPI 160）、ring 从"窗口 0x800/0xc00"改为"本核 MEM / DDR 描述符"、`dma_wr` 偶对+0；唤醒写 `CNTXT.r16`+`CFG_CPU_WAKEUP` |
| `rnr_natc_fastpath.S`（2599 行；SRAM 表 `RX_FLOW_TABLE 0x400`、`ENCAP_TBL 0x80`、`FP_NATC_IN 0x2c0`、`FP_NATC_OUT 0x2f0`、`FP_TCAM_KEY 0x1180`、`FP_TCAM_RES 0x11c0`、`FP_FREE_RING 0x320`、`FP_ENABLE 0x19c`、`PORT_SMAC_TBL 0x240`、`FP_INIT_DONE 0x198`、`TX_RING_MODE 0x10c`、`TX_RING_CONS 0x110`、`FP_BLK0_BUF 0x1000` 等；IPv4 parse → `natc_lkp.sync` → TTL/NAT/csum 改写 → egress L2 build → `fp_tx_emit` 写 Core1 TXQ 环 `0x82c22000` + 写 `0x82d01004` 唤醒 Core1→BBH_TX） | 2599 行 | **ISA 可复用**（GEN4 相同：`rnr-asm.py` 已验证可解码 6858 stock `runner_fw_1`，亦已汇编 M9 的 6858 hb 微码并上板）；**表偏移是核内 SRAM 相对偏移，可沿用（须落在 6858 MEM 0x4000 内，当前最大 0x11c0/0x1000 尚可，U 需穷举最大偏移）** | **BBH 出口段/ `fp_tx_emit`/Core1 通信/ `0x82c22000` 地址/ `0x82d01004` 唤醒位 → 必须按 6858 QM/BBH_TX 重写**；NATC result 布局改 6858（见 §1.1）；6858 上无 `Core1 = 6856 tx_qos_engine` 角色，需要决定"由哪个核/队列把 PD 送 BBH_TX"（推荐直接写 QM doorbell/DS 队列或 6858 的 `BBH_TX PDBASE` 机制，[待核]）；IP/端口解析按 6858 parser_result 位域重对；Fake-IP/QUIC 分支可先不搬 |
| `rnr_worker.S`（Cores1..7：tx_qos/l7_dpi/rx_dma/hash_l2_fdb/dos/m2u/pktgen…；`rnr_worker.S:346` Core1 tx_qos，`:2587` Core4 hash_l2_fdb） | 3820 行 | **不建议复用**（6856 多核角色模型与 6858 完全不同：6858 core1=fw1 CPU_RX、core2=fw2 CPU_TX、core4..15=fw4 processing） | 若走 6858 自研栈，需要自写"TX 发包线程"或接入 6858 现有 QM/BBH 机制；L2 FDB/hash 用 6858 现成 ARL（路线 C）而不是 6856 hash 微码 |
| 汇编器 `rnr-asm.py`（1535 行，v41 GEN4） | — | **可直接复用**：已成功汇编 6856 三份（host_bridge 230 words/1176B、natc_fastpath 1877/7748B、worker 2919/11792B，`M9-build-recon.md:44`）与 6858 `M9-stage2-rnr-hb.S`（137 words）；8058 未定义 op（`0x04/0x13/0xa0/0xa6/0x50/0x58/0xe2/0xeb/0x12`）需注意（stock fw4 有；自研微码只用已定义指令即可） | 伪指令/寄存器名一致；**无 6858 专有差异**；注意 `rnr-asm.py` 缺 `jmp` 默认 2 delay slot、`natc_lkp.sync` 为多字指令（`0x2a10/0x2a14` 是隐藏 delay slot）等已总结语义（b206/b210）。 |

### 1.3 host 侧：`bcm6856_natc.c` 初始化序列 vs M8 已有能力

| 6856 步骤（`bcm6856_natc.c` / `bcm6856_xrdp_main.c`） | 6858/M8 现状 | 需补 |
|---|---|---|
| probe：ioremap `natc/qm/fpm/cnpl/tcam/hash/sbpm/rnr_regs/rnr_quad`（`bcm6856_natc.c:6577-6627`） | M8 已有 AG/RU 映射（`XRDP_AG.h`，M9 已验证 `0x82d2a000` 等直接 ioremap） | 写新模块时用 `ioremap` + `6858_map_part.h` 地址；M8 `port/xrdp` 里 `bcm_ru_map.c` 可参考 |
| `bcm6856_natc_init_table0()`（`:225`）+ table1：写 `NATC_CFG_*`(key/res LO/HI)、`NATC_CTRL_STATUS`（`DDR_EN|MULTI_HASH|NATC_EN`、`CACHE_UPD_ON_MISS=0`、age timer）、清 `WSRAM`（实测 1940+） | **6858 stock 已做**：`natc_init()`（`data_path_init.c:1673-1772`）→ `drv_natc_init` 写 `RDD_NAT_CACHE_CFG`（`0x1be8`: res=0x168/ctx=0x180/key=0xb8/flag=0x4，`rdd_data_structures_auto.c:4176-4195`、`rdd_tuple_lkp.c:36-43`；`rdd_init.c:1294`）并配两表 | **不需要重做 init**；若照 6856 用自有键值格式，则要重配 NATC（与 stock fw4 冲突，不建议）。只做表项 add/del 即可（`drv_natc_key_result_entry_add` 已有，p208–p221 用过） |
| `bcm6856_cnpl_init`（`:2041`）/`bcm6856_hash_init`（`:2317`）/`bcm6856_tcam_init`（`:4918`） | M8 `data_path_init` 已有 `cnpl_init`、hash/ARL（`drv_hash_*`）、TCAM（`rdd_tcam`，`tcam_flow` 用过） | 路线 B 最小版可不动 CNPL/HASH/TCAM（NATC 单表先跑 UDP）；需要 TCAM 时用 6858 现成接口 |
| QM/FPM/SBPM/BBH/DSPTCHR 初始化 | M8 `data_path_init` 全套已完成；p206 已配 DS TX QOS mapper（`tx_qos_map`）、`queue_enable`、`TX_FLOW` | **几乎全部现成**；B 只需"新核"的 QM 组/PD FIFO/唤醒或直接接管某一队列的入口（见 §3） |
| RNR 固件加载：`request_firmware` + 写 `INST0/CNTXT0` + 清 fastpath 计数 + 置 `FP_ENABLE`（`bcm6856_xrdp_main.c:434-458`） | M8 `drv_rnr_load_microcode()`（`rdp_drv_rnr.c:138-199`）对 16 核写 `INST` MEM 字、`data_path_init` `runner_init`→`rdp_block_enable` 置 EN（`:2348`）；已有 `M9-stage2-rnr-probe.S` 演示 6858 载 Inst+NOP+CNTXT+EN/wake | 写"在备核上加载自研微码"的驱动路径（可仿 `M9` `stage2` 的 `rnr_probe`）；**不能动 core0/1/2** |
| 中断：`request_irq(SPI128)`、`bcm6856_rx_irq_handler`→NAPI（`bcm6856_xrdp_main.c:949,967,3013`） | 6858 host NETDEV IRQ 仍是 `GIC_SPI 160/161`（`xrdp_m3_netdev.c` 已注册）；M9 用 `UBUS_SLV.ITR` bit0 触发 | 新核若要"发帧"不需要中断；若做"接收/回报"用 `UBUS_SLV.ITR bit0`→现有 `IRQ`（或自注册 SPI） |
| `bcm6856_xrdp_register_offload(&bcm6856_natc_offload_ops)`（`bcm6856_natc.c:6699`）；`bcm6856_rnr_setup_tc`（FT/CLSFLOWER→flow_block_cb，`:1838-1966`）；`ndo_setup_tc`（`xrdp_main.c:1802-1834`）；`NETIF_F_HW_TC`（`:2616-2617`） | M8 `netdev_ops` 无 setup_tc、features=0（`xrdp_m3_netdev.c:368-375,671-675`）；内核 `NF_TABLE`/`NFT_FLOW_OFFLOAD`/`NF_FLOW_TABLE`/`NET_SWITCHDEV` 已开、`NET_CLS_*` 关（`M8-hwaccel-openwrt.md:16`） | B 后期加：`NETIF_F_HW_TC` + `ndo_setup_tc(TC_SETUP_FT)` + `flow_block_cb`（nft flowtable 路径）；`TC_SETUP_BLOCK` 需自补（6856 不支持，见 `recon-oss-refs` §2.3） |
| 固件用户态：`/lib/firmware/bcm6856/*.bin`、`bcm6856-rnr-ctl`、`/etc/init.d/bcm6856-rnr` | M8 无；`port/owrt-test/p201_build.py` / `p201_overlay/60-xrdp-m3` 可放 overlay | B 期新建 overlay 条目（如 `90-xrdp-b`）带 `.bin` 与开关参数；默认不启用 |
| GPIO / LED / PHY | 6856 xrdp 不碰 GPIO（GPIO 在 `bcm6856_xrdp_main.c` 的 MDIO/PHY 复位才用？U） | M8 `xrdp_m3_netdev.c`/`bcm6856` 各自管 PHY/GPIO | 与 B 无关 |

---

## 2. Core0 控制权与共存（关键风险）

### 2.1 stock 6858 的 16 核与固件加载链（`[确]`，M8 6.18 驱动）
- 镜像→核：`rdp_core_to_image_map[]`（`port/xrdp/gen-src/rdd/rdd_map_auto.c:38-46`）：
  - core0 = `image_0`（`ds_tm_runner_image`）
  - core1 = `image_1`（`cpu_rx_runner_image` + copy）
  - core2 = `image_2`（`cpu_tx_runner_image`）
  - core3 = `image_3`（`us_tm_runner_image`）
  - core4..15 = `image_4`（`processing_runner_image`）
- 二进制映射：`fw_binary_auto.c:36-49` `fw_inst_binaries[]` 前 4 项 `fw_binary_0..3`，索引 4..15 全 `fw_binary_4`。
- 加载：`data_path_init` 的 `runner_init`（`data_path_init.c:1186-1200`）调 `drv_rnr_cores_addr_init(); drv_rnr_mem_init(); drv_qm_update_queue_tables(); drv_rnr_load_microcode();`（`rdp_drv_rnr.c:138-199` 对 `_num_of_cores=GROUPED_EN_SEGMENTS_NUM=16` 逐核 `MEMSET(INST)` 后逐字写非 NOP 固件）。
- 使能：`data_path_init.c:2348-2349` `for (idx=0; idx<=RNR_LAST; idx++) ag_drv_rnr_regs_rnr_enable_set(idx,1)`；`RNR_LAST` 在 M8 编译下为 15（`#define RNR_LAST 2` 只在 `#ifdef _CFE_REDUCED_XRDP_`，`data_path_init.c:110-111`，M8 驱动未定义该宏；枚举默认 `RNR_LAST=15` 见 `rdd_data_structures_auto.h:8870`）→ **16 核全使能**。
- 上下文：`rdd_local_registers_init()`（`rdd_init.c:883-913`）按 `rdp_core_to_image_map` 调 `image_0..4_context_set()` 写各核 CNTXT；`image_0_context_set` 见 `rdd_init.c:224-373`。
- 结论：M8 的 stock 环境**不只是 3 核**；core0..2 是业务核，core4..15 是 12 个 processing 核（fw4）。

### 2.2 p206 L2 硬件直转由谁完成、是否依赖 core0
- **ARL 查表与转发裁决**：硬件管线（XRDP 入口→`HASH_TABLE_ARL`→result `vport`+`da_match_action_fwd`→转发矩阵）完成，不经过 fw4（`M8-hwaccel-e5-rootcause.md` §26.0、§26.1；`recon-stock.md:18,79-88`）；p206 实测 fw4/计数为 0。
- **出向调度到 BBH_TX**：p206 的 LAN DS 路径通过 **`TX_FLOW_TABLE[0x100|vport]`→QM DS 队列 q160/161/164** 送出（`M8-hwaccel-WRAPUP.md:56-62`：port0/1/4→qm_q=160/161/164）。6858 的 DS 队列 (q160..255, QM 组 g0) 绑定 **core0/image0 的 thread1 `update_fifo` + thread4..10 `tx_task`**，再走向 BBH_TX（`m9-fw0-recon.md` §2.1：g0 `q160..255→core0/task1`；fw0 线程 t1 update_fifo、t2 flush、t4..t10 LAN tx_task；`data_path_init` QM g0 配置 `:2214` 附近）。
- **M9 实证**：m9r 用自研 hb 微码覆盖 core0 后，**失去 DS_TM → `BBH_TX1` 全部计数 0、TX 停摆**（`M9-WRAPUP.md:219,234`；`m9p` 也因 core0 thread 自旋无法抢占）。
- **推断（强）**：在 M8 上把 core0 换成 6856 式 fastpath 微码（不实现 DS_TM），会使 q160.. 的 DS 调度停止 → **p206 L2 不转发、CPU 发出的 LAN 帧也不出**。**必须先只读确认**（§2.4 清单）：p206 发流时 core0 的 PC/PROF/q160.. 计数是否活动（预期是）。
- 所以：**"只换 core0 同时保留 p206 L2" 需要新微码重新实现 DS_TM 调度器（update_fifo/flush/tx_task/q160..255 队列/BBH_TX 输出）——工作量与风险巨大；不建议作为 B 的第一阶段。**

### 2.3 共存方案对比（`[推]`，需 B1-0 只读验证）

| 方案 | 做法 | 对 p206/CPU RX/CPU TX 影响 | 可行性/代价 |
|---|---|---|---|
| **B-α：替换 core0**（6856 式 core0 微码接管全套） | core0 换成自研 core0 microcode（DS_TM + NATC fastpath + host bridge） | 需在新微码里**重写 DS_TM 全部调度**，否则 p206/LAN TX 停（M9 m9r 已证） | 代价极高（DS_TM 全重写）；不推荐首阶段 |
| **B-β：占用 1 个 processing 核（推荐）** | 选 core15（或 core4..15 中一个），停该核→清 MEM/CNTXT→载 6858 版 host-bridge+natc fastpath（或先 hb）→配置该核的 QM 组/dispatcher VIQ，只喂"选定队列/端口"；发帧走 6858 BBH_TX 机制 | core0/1/2 与其余 11 个 fw4 核不动；p206 L2/CPU 路径保留；该核原承担的 fw4 数据流（若有）少 1/12 | 中低；**关键前提**：该核当前是否被 dispatcher/QM 使用（B1-0 必查）；若 fw4 仍参与正常路径，先把它从 VIQ/组里摘除（写配置）再占 |
| **B-γ：纯离线/注入验证（B1 第一阶段）** | 在备核上只跑"host 写 MEM 触发→备核读→NATC 查表→改写→写回 MEM/BBH 注入"，不接真实队列 | 无影响 | 低风险，用于验证微码在 6858 的 ISA/上下文/NATC/BBH 出口；进入真实流量前必经 |

### 2.4 上板前只读检查清单（`[待核]`，B1-0 用 debugfs/现有 probe，不写表）
1. 16 核占用：`RNR_REGS[core 0..15]` 的 `GLOBAL_CTRL(EN)`、`PC_STS`、`PROFILING_STS/IDLE`；idle 及 p206 发流时各核 `PC_STS` 采样（判断哪些 fw4 核空闲、可做备核）。
2. core0 在 p206 流量中是否活跃：`q160/161/164` 的 QM `PDFIFO wr/rd`、`DQM push/pop`、`BBH_TX` 计数、core0 PC 是否在 tx_task/update_fifo（确认 p206 依赖 core0）。
3. QM 组与 VIQ：读 QM 各组（g0/g3/g8…）(`RNRC/QCFG/PDFIFO/UPDATE`) 与 dispatcher reorder VIQ 表；确认哪些队列/VIQ 绑定到 core4..15（若 fw4 被使用，摘除其中 1 个核的绑定）。
4. BBH_TX 机制：`BBH_TX_i` 的 `config/BBROUTE/PDBASE(+0x400)/PDSIZE(+0x448)/PDWKUPH(+0x500)/DDRTMBASE`（`M9-stage2-rnr-bbh-design.md:102,139`；`PDSIZE+0x448` 由 M9 stage2c 修正）与 `QM` 关系；确认"自研核发一帧"应走"写 QM DS 队列 doorbell"还是"写 BBH_TX PD 环"（[U]，需只读对照 stock `bbh_tx_init`）。
5. NATC 状态：`NATC 0x834a0000` 读回当前两表 key/res 地址、`RDD_NAT_CACHE_CFG`(每核 MEM `0x1be8` = `0168 0180 00b8 0004`)、`natc` key/res DDR 区域；确认 B 微码应读的 result 布局（4B wrapper+60B flow context）与 `natc_lkp` 指令参数（`0x1be8` 的 res/ctx/key offset 语义）。
6. RNR 内存保护：备核 `RNR_MEM/INST/CNTXT` 大小（0x4000/0x8000/0x800）与现有 fw4 镜像备份路径（用于回退）。

---

## 3. 最小 spike 计划（B0 离线 / B1 上板）

> 总原则：B0 不改任何文件系统里的运行镜像，只产草案；B1 全部用**模块参数/独立 overlay** 控制、**不覆盖 eMMC**，每步可冷启恢复 stock；先备核、后真实流量；任何时刻不写 core0/1/2 的 REGS/MEM/CNTXT。

### B0（离线，只读；输出草案，不加载）

| 步骤 | 动作 | 产出/判据 | 风险 |
|---|---|---|---|
| B0-1 | 读 `rnr_natc_fastpath.S`/`rnr_host_bridge.S` 全部常量，列 6858 映射表：SRAM 表偏移（0x400/0x80/0x2c0/0x2f0/0x1180/0x11c0/0x320/0x19c/0x240/0x198/0x10c/0x110/0x1000/0x150 等）→ 是否在 6858 MEM 0x4000 内；外部依赖（NATC 表地址/DDR、BBH_TX PD/队列、QM 组、VIQ） | `docs/plans/M8-hwaccel-B0-const-map.md`（或本文件附表）：每常量 6856 值→6858 值/待定 | 常量遗漏（如 0x82c22000 Core1 TXQ 环只存在于 6856） |
| B0-2 | 写 6858 版 `rnr_host_bridge.S` 草案（基于 6856 hb + M9 `M9-stage2-rnr-hb.S` 成功经验）：CNTXT stride `0x80`、CNTXT 基址 `0x82218000+core*0x20000`、REGS 基址 `0x82280000+quad*0x100000+core*0x1000`、ITR `0x82d2a08c`、ring 放入本核 MEM；入口/线程约定 | `.S` + `rnr-asm.py asm` 通过的 `.bin`（不加载）；反汇编回读一致；字节数/字数记录 | 不可用 op 需避开（只使用 `rnr-asm.py` 已支持指令） |
| B0-3 | 写 6858 版 `natc_fastpath.S` 草案：保留解析/改写逻辑；NATC 结果改 6858 布局（control@res+4? 以 `0x1be8` 偏移为准；flow context 在 result+4: actions[22]、queue[24]、to_lan/tx_flow[58/59]）；出口改为 6858 机制（先只"写回本核 MEM/注入一个测试描述符"，不依赖 BBH_TX）；`natc_lkp.sync` 调用按 6858 fw4 写法（r14 key、r21 flow_cache、0x1be8 配置） | 6858 `.S` + `.bin` 草案；静态检查（无 6856 绝对地址残留：`0x82c0xxxx`/`0x82d98xxx`）；依赖表清单（`ENCAP_TBL`、`PORT_SMAC_TBL`、`RX_FLOW_TABLE`、`FP_ENABLE`、`FP_NATC_IN/OUT`、`FP_TCAM_KEY/RES`、`FP_FREE_RING`、host ring、`TX_RING_MODE`、`TX_RING_CONS`） | 6858 `natc_lkp` 语义与 6856 是否完全一致（[U]，需 B1-2 验证） |
| B0-4 | 检查 `rnr-asm.py`：汇编/反汇编两向一致；记录 `natc_lkp.sync` 多字+2 delay slot、`ctx_sleep` 2 ds、`dma_wr` 偶寄存器对等约束；确认 6858 虚拟地址/物理地址（DDR 表 0x37800000、NATC 0x834a0000） | 工具/约束备忘；汇编产物 SHA256 | 低 |

依赖表清单（B0 必须逐项填 6858 地址/行为）：`ENCAP_TBL`（6856 `0x80`，6858 用 NATC 结果/VLAN 改写还是另表？[U]）、`PORT_SMAC_TBL`（`0x240`，6858 SA 在 XLMAC/lport，需查是否要固化到微码）、`RX_FLOW_TABLE`（`0x400`，6858 用 QM/flow 映射）、`FP_ENABLE`/`FP_INIT_DONE`/`TX_RING_MODE`/`TX_RING_CONS`（核内状态，6858 自定即可）、`FP_NATC_IN/OUT`、`FP_TCAM_KEY/RES`、`FP_FREE_RING`、`FP_BLK0_BUF`（核内缓冲，需 ≤0x4000）、`PORT_SMAC_TBL`、`FP_POLICY_FLAGS`。

### B1（上板验证，分级开关；每步独立可回退）

| 步骤 | 改动/寄存器 | 镜像/加载 | 板测判据 | 失败回退 | 风险 |
|---|---|---|---|---|---|
| **B1-0 只读侦察** | 不改任何寄存器（仅 debugfs/ioremap 读） | 现有 M8 镜像（p206/p221 同款）+ 新 debugfs 只读命令（方案阶段才写代码） | 16 核 PC/PROF/EN、core0 活跃证据、QM 组/VIQ、BBH_TX 机制、NATC/0x1be8、备核候选（如 core15 空闲）全部记录 | 无（只读） | 读 RNR 寄存器需确保 quad ready（BPCM `reset_state=0`，`M9-WRAPUP.md:217`）否则挂总线 |
| **B1-1 备核运行 probe 微码** | 选 `coreX`（如 15）：`RNR_REGS[coreX].GLOBAL_CTRL.EN=0` → 清 `MEM[coreX]`/`CNTXT[coreX]` → 写 `INST[coreX]` = B0-2 `.bin`（或 M9 137-word hb）→ 写 `CNTXT[coreX]` 线程 r16=(pc<<16) → `EN=1` → 写 `CFG_CPU_WAKEUP=thread`；host 轮询 MEM 心跳/回写 | 独立模块参数（如 `bX_core=15 bX_stage=1`）+ overlay 内的 `rnr_b1_probe.bin` | ① 备核 PC 进合法入口、MEM 心跳递增（host 可读）；② host→核→host 闭环（MEM 变量回写/ITR bit0 置 ISR）；③ **p206 ping/iperf 同基线、core0/1/2 计数不变、无 Oops/挂死**；④ 冷启后 stock 恢复 | 写 `EN=0`？若备核线程在自旋则**无法抢占**（`M9-WRAPUP.md:199`）→ 只能冷启（或回到该核载入前状态）；备核 fw4 可重新由 `data_path_init` 载入（冷启最稳）；不做持久化 | 停备核前确认它不在 dispatcher VIQ/ QM 组中（B1-0 证据）；否则先摘除绑定；误碰 core0..2 = 不可接受，驱动侧只允许 `core>=4` |
| **B1-2 备核 NATC 查表+改写（离线触发）** | 用 `drv_natc_key_result_entry_add`（或 debugfs 已有 `e5` 表写入路径）插 1 条 UDP 规则（DS 表，命中字段按 6858 `RDD_FLOW_CACHE_CONTEXT`）；驱动把构造好的 16B key+包模板写进备核 MEM 的 RX 描述符（模拟 RX 环），唤醒备核；备核执行 `natc_lkp.sync` → 读 result → 改写 L2/L3 → 写回 MEM 输出区 | B0-3 `.bin`（仅查表+改写+写回，**不直接发 BBH_TX**，先验证内容） | ① 备核返回 hit（如 result control hit 置位）、改写后的字节与预期一致（MAC/源端口/TTL）；② 用现有 `m2_natc` debugfs 查 NATC 计数/命中；③ 不命中不崩、超时回退；④ p206/CPU 正常 | 清该 NATC 表项（`entry_delete`）、停备核、冷启恢复；NATC 规则与 stock fw4 共用→**测试期间 e5_enable=0** 避免 fw4 抢读同表项；测试完删 | NATC 命中延迟（p208–p221 见 8–360s 延迟）；备核 6858 `natc_lkp` 语义/结果偏移若有误会读错包（U）→ 先在 MEM 用假 key 验证 |
| **B1-3 备核发帧到 BBH_TX（单条 UDP flow）** | 备核出口按 6858 方式把 16B/PD 交给 BBH_TX（优先"写 QM DS 队列 doorbell/PD FIFO"（`M9-stage2-rnr-bbh-design.md:110,139`，`m9w` mp_tx 已证 `QM→BBH_TX` 可行）或直接 `BBH_TX_i` PD 机制，B1-0 决定）；入口仍先 host 注入（不接真实 RX） | B0-3b `.bin` | ① 对端（pktmon/另一口）收到 1 帧且字段正确；② BBH_TX 计数 +1、无 LENERR；③ p206 流量同时跑不退化；④ 重复 N 帧稳定、无泄漏 | 停备核、删规则、清 QM/BBH 测试项；冷启 | QM/BBH TX 队列选择、PD 描述符格式（6858 16B PD 位域与 6856 不同，[U]）；可能影响同 BBH 实例的队列 → 先选空闲 BBH_TX 实例/队列；若 BBH_TX 共享需用 `M9-stage3-port-map` 的实例映射 |
| **B1-4 接真实入口（按队列/端口）** | 在 B1-3 成功后，把某测试流（例如 1 个 vport/1 个队列或 1 条既有 E5 规则命中方向）的入口从 stock 改为备核：写 dispatcher reorder VIQ 的 runner 核/线程、QM 组把指定队列投给备核；**保留 core0 DS_TM 负责其余队列** | 备核 `.bin` + 驱动配置 | 单条 UDP 流经备核硬件完成（CPU/RX 计数不增、l2 改写正确、目标口收到）；其余 LAN/管理流仍正常；p206 不退化；可一键关闭 | 恢复原 VIQ/QM 归属（记原值）；停备核；冷启 | 写 VIQ/QM 组错误 → stock 包丢失/CPU 收不到；需先在 B1-0 抄原值；建议仅择空闲/未用队列做首测 |

> 说明：B1-1/B1-2 若不想先做 code 改动，可要求实施者先只做 **B1-0 只读**；B1-1 的 probe 微码可直接复用 `docs/plans/M9-stage2-rnr-probe.S` 或 `M9-stage2-rnr-hb.S` 的 6858 已验证版本（不同核偏移由公式计算）。

---

## 4. 工作量 / 风险 / 回滚

### 4.1 人天估算（1 人，含离线开发与板测；不含 stock 路线）
| 工作包 | 估算 | 说明 |
|---|---|---|
| B0 常量映射 + 6858 hb/natc 草案汇编（不加载） | 3–5 d | 主要是读 6856 2599 行汇编逐段对表，无硬件风险 |
| B1-0 只读侦察（核占用/QM/VIQ/BBH_TX/NATC 状态） | 1–2 d | 需写只读 debugfs（小改动）与上板 |
| B1-1 备核 probe 微码加载/唤醒/回退 | 2–4 d | M9 已有 stage2 经验，主要是换核/换地址与回退测试 |
| B1-2 NATC 查表+改写（离线触发、内容核对） | 5–10 d | 6858 result 布局适配、NATC 延迟、字节序 |
| B1-3 备核经 BBH_TX 发帧（单 UDP flow） | 5–10 d | 6858 QM/BBH_TX PD 机制；最大不确定点 |
| B1-4 接真实入口（1 队列/端口） | 5–10 d | VIQ/QM 组改造、共存回归 |
| natc kmod 框架（`ndo_setup_tc`、flow_block_cb、flow 翻译、用户态/overlay） | 10–15 d | 可复用 `bcm6856_natc.c:1362-1966` 的翻译/绑定逻辑，改为 6858 结果格式 |
| 稳定化/回归（p206 共存、多流、MTU/分片、内存/中断、许可合规） | 8–12 d | 贯穿；GPL-2.0 声明/独立模块 |
| **B0+B1 最小 spike 合计** | **约 16–31 人天（3–6 周）** | 到 B1-3 成功；到 B1-4 约 4–8 周 |
| **完整产品化（L3/L4 offload + natc kmod + fw4 接入）** | **约 40–60 人天（8–12 周）** | 不含长期维护与多平台 |

### 4.2 最高风险 5 项与缓解
| # | 风险 | 影响 | 缓解 |
|---|---|---|---|
| R1 | **core0 (fw0 DS_TM) 被替换 → p206 L2/LAN TX 停摆**（M9 m9r 已证） | 高：一上板就断网 | 不换 core0/1/2，只占 `core4..15` 中的 1 个（§2.3 B-β）；B1-0 先证 core0 在 p206 中活跃；B1-1 起就并行验证 p206 ping/iperf |
| R2 | **NATC 结果/表布局与 6858 stock 不一致**（6856 16B+32B vs 6858 16B+80B/64B；`0x1be8` 偏移语义；命中延迟 8–360s） | 高：查表结果错/不命中/误读 | 保留 6858 `natc_init`/`0x1be8` 配置，微码按 `RDD_FLOW_CACHE_CONTEXT` 布局读（`e5-rootcause.md` §13：control@0、actions@22、queue@24、to_lan@58、tx_flow@59）；B1-2 先离线注入验证再改真流量；e5_enable=0 防 fw4 抢表项 |
| R3 | **RNR 6858 上下文/启动差异**（stride 0x80、R16 在 +0x28、EN=1 不取指、需 WAKEUP、自旋不可抢占） | 高：微码跑飞或停核不可恢复 | B0 严格按 6858 stride/奇偶槽；B1-1 用已验证的 M9 hb/probe 作第一次；每次只碰 `core>=4`；板测均"冷启恢复"；代码里写死"禁止 core<4" |
| R4 | **6858 无 6856 的窗口内 host ring / Core1 TXQ 环**（`0x82c00800/0xc00`、`0x82c22000`、`0x82d01004`） | 中高：出口路径全要重写 | B0-3 出口改为 6858 QM/BBH_TX（B1-0 读清 `bbh_tx_init`/`qm` 机制后定稿）；`fp_tx_emit` 不照搬；先"写回主机 MEM"验证内容 |
| R5 | **写坏 dispatcher VIQ/QM 组/BBH 配置导致 stock 丢包/挂总线** | 中：影响整机网络 | 所有写配置先读原值并记录（可恢复）；B1-1/B1-2 不写这些；B1-3/4 只选未用/空闲实例与队列；BPCM `reset_state` 检查后再访问 RNR quad；全程用 `p206` 回归作守门；最坏冷启 |

### 4.3 回滚
- B1-0：无写操作，无需回滚。
- B1-1/B1-2：备核为 `core4..15` 之一；停用用模块参数关闭（不唤醒该核即不执行）；彻底恢复 = **冷启**（`data_path_init` 重装 16 核 stock 固件与表）。代码中不带任何持久化写（不写 flash/DTB）。
- B1-3/B1-4：驱动保留原 VIQ/QM 配置快照，debugfs 一键还原；规则删除走 `drv_natc_entry_delete`；同样冷启兜底。
- 生产回退：overlay 开关（模块参数默认关闭/0），卸载/禁用驱动即回到 p201/p206 基线。

---

## 5. 未知点（U）与只读待核项
1. **6858 HASH 引擎地址与 6856 hash 表模型是否一致**（`6856 0x82e20000`）；若 B 后要做 L2 FDB 需另查。
2. **6858 CNPL 地址/映射**（6856 `0x82e48000`）——B 最小版不动。
3. **6858 `natc_lkp` 指令对自研微码是否可直接使用**（stock fw4 用 `natc_lkp.sync r14,r21` + `0x1be8` 配置；需 B1-2 动态证）；6856 fastpath 用 `natc_lkp.sync r14,r13` 带 key/result 在 SRAM 的语义是否与 6858 相同。[U]
4. **6858 NATC 引擎寄存器映射是否与 6856 `NATC_ENG_*`（0x10+0xa0*e / 0x290 / 0x310）相同**；若移植 6856 natc 模块的 add/del 需查 `rdd_natc` 的 AG 寄存器定义（`XRDP_AG.h` 里 NATC 段）。[U]
5. **6858 BBH_TX 的入口方式**（QM DS 队列门铃 vs 直接写 `BBH_TX+0x400 PDBASE`）+ PD 16B 格式/唤醒位（`PDWKUPH+0x500`），以及"备核发一帧"最简路径。[U]（B1-0 必查）
6. **core4..15 (fw4) 在 M8 正常路径（CPU trap / ping / p206）中的实际负载**：若 12 核并非全闲，占用 1 核对基线吞吐/时延影响需量化（B1-0 采样）。
7. **备核的线程/上下文约定**：若备核不使用 stock `image_4_context_set`，其 CNTXT 由我们自写；若它与 fw4 共享某种 dispatcher 环，需确认停核后该环无悬空引用（[U]，B1-0 读 VIQ）。
8. **microwire 权限/许可**：复制的 6856 源码需带 SPDX/版权（GPL-2.0-or-later），作为独立 GPL 模块发布；与 M8 `port/xrdp` GPL-2.0 兼容。
9. **`docs/plans/M8-hwaccel-recon-crysister-egress.md` 未产出**，B 相关 egress 细节以 `M8-hwaccel-e5-rootcause.md` §26 与 `recon-crysister.md` 为准。
10. **M8 的 `data_path_init` 是否 100% 启用 16 核**：源码（16 核 load + RNR_LAST=15 enable）如此；建议 B1-0 用 `RNR_REGS[0..15]` 读 `GLOBAL_CTRL.EN/PC_STS` 实证（[待核]）。

---

## 6. 证据索引
- **M8 stock 核/固件**：`port/xrdp/gen-src/rdd/rdd_map_auto.c:38-46`；`rdd_map_auto.h:40-57`；`port/xrdp/gen-src/rdd/rdd_init.c:224-373`(image_0 ctx)、`883-913`(local_registers_init)；`port/xrdp/gen-src/rdd/rdd_data_structures_auto.h:8870`(RNR_LAST=15)、`6818-6842`(NAT_CACHE_CFG)；`rdd_data_structures_auto.c:4176-4195`；`rdd_tuple_lkp.c:36-43`；`port/xrdp/gen-src/rdp_subsystem/fw_binary_auto.c:36-49`；`rdp_drv_rnr.c:50,73-81,138-199`；`data_path_init.c:110-111,1157,1186-1200,1673-1772,2348-2349`；`port/xrdp/xrdp_m3_probe_main.c:15159`(data_path_init 调用)。
- **M9 6858 RNR/BBH/QM 实证**：`docs/plans/M9-WRAPUP.md:198,199,205,207,210,217,219,234,245`；`M9-6856-to-6858-map.md`；`M9-stage2-rnr-bbh-design.md:27-41,49-67,102,110,130,139-147,156`；`M9-stage2-board-log.md:1-60`；`M9-stage2c-research-notes.md`；`docs/plans/M9-stage2-rnr-hb.S`（6858 137-word host-bridge PoC）；`m9-fw0-recon.md` §0,§2.1–2.3；`M9-build-recon.md:44`。
- **6856 源码**：`vendor/ref/crysister-bcm685xx/bcm6856_xrdp/bcm6856_xrdp_main.c:42-44,434-458,678,949,967-1230,1299-1350,1365,1802-1834,1836-1845,2616-2617,2940,3013-3040`；`vendor/crysister/bcm685xx-packages/bcm6856-rnr-offload/kmod/bcm6856_natc.h:27,29,31,33,93,97,101,109,111,113,115,117,182-221`；`bcm6856_natc.c:225,366,1362-1966,2041,2317,2353-2356,4918,6550-6627,6699`；`runner/rnr_host_bridge.S`（378 行）、`runner/rnr_natc_fastpath.S`（2599 行）、`runner/rnr_worker.S`（3820 行）、`runner/rnr-asm.py`（1535 行）；`files/etc/config/bcm6856_rnr`、`files/etc/init.d/bcm6856-rnr`、`files/usr/sbin/bcm6856-rnr-ctl`；`Makefile`。
- **M8 硬件/基线**：`docs/plans/M8-hwaccel-WRAPUP.md:13,16,18,22-24,56-62,123`；`M8-hwaccel-e5-rootcause.md` §13（result64 布局）、§25、§26；`M8-hwaccel-recon-stock.md:18,79-88`；`M8-hwaccel-recon-crysister.md`；`M8-hwaccel-recon-oss-refs.md` §2–§4；`port/xrdp/gen-src/rdp_subsystem/data_path_init.c:1673-1772`（natc_init）；`port/xrdp/tcampeek/tcampeek.c:13`（TCAM 0x82e00000）；`vendor/broadcom-sdk/shared/opensource/include/bcm963xx/6858_map_part.h:172-173`（NATC 0x834a0000）；`port/xrdp/xrdp_m3_netdev.c:368-375,671-675`；`port/owrt-test/p201_build.py`、`p201_overlay/60-xrdp-m3`。
- **主线对照（为何不抄 bcm_sf2 CF/TC）**：`docs/plans/M8-hwaccel-recon-oss-refs.md` §1–§2（`bcm_sf2.c:1231-1271`、`bcm_sf2_cfp.c:212-260`、`bcm6856_natc.c:1838-1966` 等）。
