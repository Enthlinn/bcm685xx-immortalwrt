# XRDP clock-gate AG 地址核对：probe 的 ioremap 是否写错到 DDR 别名

- 任务：task-66（owner rx-qm-analyst，tree tree-80f0fbc091ccdf29）
- 日期：2026-12-25
- 范围：仅核对 `drv_*_config_clock_autogate` 的 AG 块/寄存器地址与 probe `xrdp_m3_apply_clock_gates` 的物理/虚拟地址关系；不改代码、不碰板子。

## 0. 结论（先看）

1. **probe 当前使用的 AG VA 与旧版 `ioremap(物理地址)` 访问的是同一个物理地址**，只是经过 XRDP 的公共 ioremap 窗口；这不是“避开 DDR 别名”的修复。旧版也不是 DDR 别名：p90 日志里 27 个非 PSRAM 寄存器读到了合理的硬件复位值并成功回读写入值（见 §3）。
2. **PSRAM 的物理地址从旧版到新版没有变化**：旧版 `ioremap(0x8268000c,4)` 与新版 `PSRAM_BLOCK.addr[0]+0x8000c` 都落到物理 `0x8268000c`。当前代码第 6112 行是正确的 `0xffff80008468000c`（`0xffff800084600000 + 0x80000 + 0xc`）；task 描述里的 `0xffff80008460000c` 少算了 `0x80000`。
3. p112 stock 读物理 `0x82600000` 与 `0x82680000` 得到完全相同的 16 字节数据（`0x8268000c=0x353a3061`，看起来是 IPv6 ASCII 负载），说明 **CPU 视角的 PSRAM 窗口在 0x80000 间隔镜像/别名到数据**，不能据此说它是 DDR；无论它是什么，新旧 probe 访问的是同一物理位置，PSRAM 地址改写不会改变行为。
4. stock 默认 `auto_gate=0` 时，7 类块的写入效果为：BBH_RX `bypass=1, keep_alive_en=0, timer=0xc8`（写后低 17 位 `0xc801`）；BBH_TX/BAC_IF/QM/DIS/PSRAM `bypass=1, timer=0xc8`（保持原有 keep_alive 字段，写后若原 bit16=0 则也是 `0xc801`）；RNR `powersave_core0..3=0, time_counter=0xc8`（`0xc8`）。当前 probe 基本一致，**仅 BAC_IF 的 mask 仍为 `0x0001ff01`，会错误清掉 bit16(keep_alive_en)，应改为 `0x0000ff01`**。
5. **PON 注意事项**：stock 循环 `BBH_RX/TX_BLOCK.addr_count=9`（含 PON 第 9 项）。probe 仅在 `ctx.wan_map_ok=1` 时 remap PON；当前 p100 是 `wan_map_ok=1`，所以没问题。但若 `wan_map_ok=0`，`drv_bbh_rx_config_clock_autogate` / AG BBH_TX 循环会直接访问尚未 remap 的物理 `0x80172078`/`0x801700b8`，必须加 guard。
6. **对 task-64 的意义**：clock gate 地址/字段不是 q268/t13 停摆根因；新版 AG 改写至多是与 stock 对齐、消除逐寄存器 ioremap，并顺带把 PON BBH 纳入配置（stock 行为），不应期待它单独恢复 CPU_RX_COPY。

## 1. 地址映射证明：AG VA 与物理 ioremap 是同一物理地址

- 启动时把 `bcm_io_blocks[XRDP_IDX]`（物理 `0x82000000`，size `0xe51000`）做 `ioremap`：
  - `port/support/bcm_legacy_io_map.c:40-43`：`bcm_io_block_address[index] = (unsigned long)ioremap(bcm_io_blocks[i].address, bcm_io_blocks[i].size)`。
  - 启动日志 `port/owrt-test/logs/p57-raw-boot-tail.txt:333-341`：`phys 0x82000000 -> virt 0xffff800084000000 size 0x00e51000`。
  - probe 日志 `port/owrt-test/logs/p100-m3-start.txt:21`：`XRDP idx=5 phys=0x82000000 size=0xe51000 virt=0xffff800084000000 map_ok=1`。
- `remap_ru_block_single()` 实际给每个块加的是 `virt_base - phys_base`：
  - `port/support/bcm_ru_map.c:56-58`、`:69-77`：`bcm_io_block_virt_base_get(idx, phys_base) = bcm_io_block_address[idx] - phys_base`，`remap_ru_block_single_virtbase()` 把该偏移加到块内每个 `addr[i]`。
  - 因此 XRDP 块的统一偏移 = `0xffff800084000000 - 0x82000000 = 0xffff800002000000`；p100 `p100-m3-start.txt:81` 打印 `remap virt_base XRDP=0xffff800002000000`。
- 对任意 XRDP 物理地址 `P`（`0x82000000 <= P < 0x82e51000`）：
  - 旧版：`ioremap(P, 4)` → 新建一个 4 字节宽的 device mapping，目标物理地址仍是 `P`。
  - 新版：`bcm_io_block_address[5] + (P - 0x82000000)` = `0xffff800084000000 + (P - 0x82000000)` = `P + 0xffff800002000000`，位于同一 XRDP ioremap 窗口。
  - 两者都使用 `ioremap` 的 Device 属性；区别只是“另建一个临时 PTE 映射”还是“复用启动时的映射”。**硬件看到的是同一个物理地址 `P`，不可能是新的总线窗口或不同的 DDR/寄存器目标。**
- 旁证：仓库 `kernel-4.1.45/kernel-include/shared/opensource/include/bcm963xx/bcm_hwdefs.h:59,75-82` 的 `PHYS_DRAM_BASE=0x0`、`DRAM_BASE=0x80000000|PHYS_DRAM_BASE`（MIPS  cached view），不能因为 `0x826xxxxx` 落在 `0x8xxxxxxx` 就直接称其为 DDR。

## 2. 各 clock-gate 块地址、字段与寄存器表

按下表，旧 probe 用 `ioremap(phys,4)`，新 probe 用 `AG_VA + off`（AG_VA 均落于 XRDP 窗口 `0xffff800084000000..0xffff800084e51000`，PON 除外，见 §2.1）。

| 块 | 物理基址（p100/p57） | 个数/步长 | 寄存器 offset | 旧物理地址示例 | 新 AG VA 示例 | stock 字段引用 |
|---|---|---|---|---|---|---|
| BBH_RX | `0x82d02000`（LAN 8），`0x80172000`（PON） | 8×`0x4000` + PON；`addr_count=9` | `0x78` | `0x82d02078` | `0xffff800084d02078` | `XRDP_AG.h:17991,14314-14331`；`rdp_drv_bbh_rx.c:184-199` |
| BBH_TX | `0x82d00000`（LAN 8），`0x80170000`（PON） | 8×`0x4000` + PON；`addr_count=9` | `0xb8` | `0x82d000b8` | `0xffff800084d000b8` | `XRDP_AG.h:17760,13149-13166`；`rdp_drv_bbh_tx.c:461-474` |
| BAC_IF | `0x82e40000` | 5×`0x1000` | `0x0c` | `0x82e4000c` | `0xffff800084e4000c` | `XRDP_AG.h:17472,11675-11695`；`rdp_drv_bac_if.c:32-50` |
| RNR_QUAD | `0x82288000` | 4×`0x100000` | `0x570` | `0x82288570` | `0xffff800084288570` | `XRDP_AG.h:16038,5109-5134`；`rdp_drv_rnr.c:654-677` |
| QM | `0x82100000` | 1 | `0x500` | `0x82100500` | `0xffff800084100500` | `XRDP_AG.h:14977,944-961`；`rdp_drv_qm.c:489-500` |
| DSPTCHR(DIS) | `0x82d20000` | 1 | `0x0c` | `0x82d2000c` | `0xffff800084d2000c` | `XRDP_AG.h:16450,7459-7476`；`rdp_drv_dis_reor.c:276-286` |
| PSRAM | `0x82600000` | 1 | `0x8000c` | `0x8268000c` | `0xffff80008468000c` | `XRDP_AG.h:16103,5529-5550`；`rdp_drv_psram.c:32-42` |

AG 源码里的基址/个数：`port/xrdp/gen-src/rdp_subsystem/XRDP_BBH_RX_AG.c:6343-6359`（`BBH_RX_ADDRS` 9 项 + `BBH_RX_BLOCK`）、`XRDP_BBH_TX_AG.c:6419-6435`；`XRDP_PSRAM_AG.c:3065`（`0x82600000`）。

旧 probe 与 p100 的精确 VA：

- BBH_RX `0x78`：`0xffff800084d02078, 0xffff800084d06078, 0xffff800084d0a078, 0xffff800084d0e078, 0xffff800084d12078, 0xffff800084d16078, 0xffff800084d1a078, 0xffff800084d1e078`；PON `0xffff800082d12078`（p100 的 WANBBH virt `0xffff800082d10000` + 0x2078；WANBBH virt 随 boot 的 vmalloc 分配而变，不能写死）。
- BBH_TX `0xb8`：`0xffff800084d000b8, 0xffff800084d040b8, 0xffff800084d080b8, 0xffff800084d0c0b8, 0xffff800084d100b8, 0xffff800084d140b8, 0xffff800084d180b8, 0xffff800084d1c0b8`；PON `0xffff800082d100b8`。
- BAC_IF `0x0c`：`0xffff800084e4000c, 0xffff800084e4100c, 0xffff800084e4200c, 0xffff800084e4300c, 0xffff800084e4400c`。
- RNR_QUAD `0x570`：`0xffff800084288570, 0xffff800084388570, 0xffff800084488570, 0xffff800084588570`。
- QM `0x500`：`0xffff800084100500`；DIS `0x0c`：`0xffff800084d2000c`；PSRAM `0x8000c`：`0xffff80008468000c`。

### 2.1 两个易错的边界

- **PON 的 VA 比 `ctx.xrdp_virt` 小**：p100 的 WANBBH mapping `0xffff800082d10000` 小于 XRDP `0xffff800084000000`。因此 `xrdp_m3_cg_read()` 的 `if (base < ctx.xrdp_virt)` 检查会把 PON 判错，读日志中会出现 `clkgate bb* VA ... not in remapped XRDP window` 并返回 0；但 `drv_*`/AG get/set 直接访问 `BBH_*_ADDRS[8]`（已被 `wan_map_ok` 正确 remap 到 `0xffff800082d1...`），写入仍然成功。当前 p100 `wan_map_ok=1`（`p100-m3-start.txt:22`）。
- **`wan_map_ok=0` 时不能调用会把 9 项都遍历的驱动/AG 循环**：`xrdp_m3_probe_main.c:1190-1192` 只在 `ctx.wan_map_ok` 时给 `BBH_RX_ADDRS[8]/BBH_TX_ADDRS[8]` 加 WANBBH 偏移；否则第 8 项仍是物理 `0x80172000/0x80170000`。此时 `rdp_drv_bbh_rx.c:189` 的 `for (block_id < RU_BLK(BBH_RX).addr_count)` 与 `ag_drv_bbh_tx_*` 的 9 项循环会直接解引用物理地址。

## 3. 实际写值：stock 与 probe 的等价性

### 3.1 stock 的调用点与参数

- `port/rdpa-core/rdpa/rdpa_system_ex.c:78-100`：`system_attr_clock_gate_write()` 中 `wait_counter = 0xC8`，依次调用 `drv_bbh_tx`(86)、`drv_bbh_rx`(88)、`drv_bac_if`(90)、`drv_rnr`(92)、`drv_qm`(94)、`drv_dis_reor`(96)、`drv_psram`(98)。
- `port/rdpa-core/rdpa/rdpa_system_ex.c:305-315`：6858 非 BCM63158 时 `auto_gate = 0`，随后 `system_attr_clock_gate_write(...,&auto_gate,0)`。
- `port/rdpa-core/rdpa/rdpa_system.c:313`：`system_post_init -> system_post_init_ex(mo)`。

### 3.2 各驱动的 get/set 与最终寄存器效果（`auto_gate=0, timer=0xc8`）

| 块 | 驱动如何改字段 | 实际被改的 bit（RMW 保留其余位） | `auto_gate=0` 时结果 | p90 旧 probe 读→写→回读 |
|---|---|---|---|---|
| BBH_RX | `rdp_drv_bbh_rx.c:186-197` | bypass bit0、timer[15:8]、keep_alive_en bit16；保留 keep_alive_intrvl/cyc/高 16 | bit0=1, bit16=0, timer=0xc8 → 低 17 位 `0x0c801` | `0x0f200f01 -> 0x0f20c801` |
| BBH_TX | `rdp_drv_bbh_tx.c:461-474` | bypass bit0、timer[15:8]；保留 keep_alive_en bit16 及其它 | bit0=1, timer=0xc8；若原 bit16=0 则 `0x0c801` | `0x0f200f01 -> 0x0f20c801` |
| BAC_IF | `rdp_drv_bac_if.c:32-50` | bypass bit0、timer[15:8]；保留 keep_alive 字段；6858 不跳 block3 | 同上 | `0x0f200f01 -> 0x0f20c801` |
| RNR_QUAD | `rdp_drv_rnr.c:654-677` | time_counter[7:0]、enable_powersave_core0..3 [11:8]；6858 不改 core4/5 | core0..3=0, timer=0xc8 → `0x000000c8`（保留 bit12+） | `0x00000f20 -> 0x000000c8` |
| QM | `rdp_drv_qm.c:489-500` | bypass bit0、timer[15:8]；保留 keep_alive | `0x0c801` | `0x0f200f01 -> 0x0f20c801` |
| DIS | `rdp_drv_dis_reor.c:276-286` | bypass bit0、timer[15:8]；保留 keep_alive | `0x0c801` | `0x0f201401 -> 0x0f20c801` |
| PSRAM | `rdp_drv_psram.c:32-42` | bypass bit0、timer[15:8]；保留 keep_alive | `0x0c801` | `0x00000000 -> 0x0000c801` |

字段掩码证据：`BBH_RX` 0x00000001/0x0000ff00/0x00010000（`XRDP_AG.h:14314,14324,14329`）；`BBH_TX`（`:13149,13159,13164`）；`BAC_IF`（`:11675,11685,11690` 附近，注释见 `xrdp_drv_bac_if_ag.h:46-59`）；`QM`（`:944,954,959`）；`DIS`（`:7459,7469,7474`）；`PSRAM`（`:5529-5550`）；`RNR`（`:5109-5134`）。

### 3.3 p90 旧 ioremap 实证：它命中了寄存器，不是 DDR

`port/owrt-test/logs/p90-m3-load.txt:145-172`：

- 8 个 BBH_RX `old=0x0f200f01 new=0x0f20c801 rb=0x0f20c801`；
- 8 个 BBH_TX、5 个 BAC_IF、QM 全部读回相同复位值与写入值；
- 4 个 RNR_QUAD `old=0x00000f20 new=0x000000c8 rb=0x000000c8`；
- DIS `old=0x0f201401 new=0x0f20c801 rb=0x0f20c801`；
- PSRAM `old=0x0 new=0x0000c801 rb=0x0000c801`。

若物理 `0x82d0..../0x82e4..../0x8228..../0x8210....` 是普通 DDR，不可能 27 个点同时读出各硬件块的合理复位形态并在写后精确回读；这证明旧版 `ioremap(物理地址)` 确实命中了对应 MMIO 寄存器。

### 3.4 PSRAM 的异常读数与“DDR 别名”说法的来源

`port/owrt-test/logs/p112-stock-psram.txt` / `p112-stock-psramregs.txt`（stock 6.18，peek.ko 直接 `ioremap` 物理地址，`port/xrdp/peek/peek.c:27-42`）：

- 物理 `0x82600000` 和 `0x82680000` 读出的前 16 字节完全相同：
  `39303432 3261383a 38613a38 353a3061` / `00013635 1600005e 5c1ae000 0008a624`；
- 即 `0x8260000c == 0x8268000c == 0x353a3061`，按小端是 ASCII `"2409:8a2..."` 的 IPv6 字符串，明显不是 clock-gate 寄存器内容。
- 这说明 CPU 视角下 `0x82680000` 与 `0x82600000` 两处呈现相同数据（0x80000 间隔的镜像/别名），或者该物理窗口在 96858 上不是 clock-gate 寄存器的 CPU 可读窗口；它不能证明“DDR 别名”。
- 但无论原因是什么：旧 `ioremap(0x8268000c,4)`、新 `PSRAM_BLOCK.addr[0]+0x8000c=0xffff80008468000c`、以及 stock `drv_psram` 的 `RU_REG_WRITE(0,PSRAM,...)` 都映射物理 `0x8268000c`。**改 VA 不会改变行为**。
- 另注：`drv_psram_config_clock_autogate` 以 get/set 方式保留其他位；若把 p112 读到的 `0x353a3061` 当寄存器内容，按 `mask=0x0000ff01` 写入后应为 `0x353ac861`。p112 在 stock 启动/收包后读到的仍是 `0x353a3061`，也旁证该位置呈现的是 PSRAM 数据窗口内容而非稳定寄存器状态。

## 4. 当前 probe 代码逐项核对（`port/xrdp/xrdp_m3_probe_main.c:6007-6112`）

| 块 | 当前实现 | 与 stock 等价性 | 结论 |
|---|---|---|---|
| BBH_RX | `xrdp_m3_cg_read` 循环 + `drv_bbh_rx_config_clock_autogate(false,0xc8)`（6053-6056） | 驱动本身与 stock 相同，循环 9 项 | 等价；但 PON 读日志会因 `base < ctx.xrdp_virt` 报错（见 §2.1） |
| BBH_TX | `xrdp_m3_cg_read` + `ag_drv_bbh_tx_*_get/set`（6063-6078） | get 后只改 bypass/timer，等价 stock | 等价；可直接调 `drv_bbh_tx_config_clock_autogate`（该函数未被 `USE_BDMF_SHELL` 包住，旁注注释不准确） |
| BAC_IF | 手写 `xrdp_m3_cg_rmw(...,0x0001ff01,0x0000c801)`（6080-6081） | **不等价**：stock 只改 bit0+timer[15:8]，保留 bit16(keep_alive_en)；probe mask 含 bit16，会清零它 | 需改 mask 为 `0x0000ff01` |
| RNR_QUAD | `drv_rnr_config_clock_autogate(false,0xc8)`（6085） | 与 stock 相同 | 等价 |
| QM | `drv_qm_config_clock_autogate(false,0xc8)`（6096） | 与 stock 相同 | 等价 |
| DIS | `drv_dis_reor_config_clock_autogate(false,0xc8)`（6106） | 与 stock 相同 | 等价 |
| PSRAM | 手写 `xrdp_m3_cg_rmw(PSRAM_BLOCK.addr[0], 0x8000c, 0x0000ff01, 0x0000c801)`（6112） | mask 0x0000ff01 与 stock 改的 bit 范围一致（保留 bit16/keep_alive 字段） | 等价；`rdp_drv_psram.o` 不在 `gen-src/objects.mk`，不能直接 link 驱动 |

`gen-src/objects.mk:1` 已含 `rdp_drv_bbh_rx.o rdp_drv_bbh_tx.o rdp_drv_qm.o rdp_drv_rnr.o rdp_drv_dis_reor.o XRDP_PSRAM_AG.o`，**不含** `rdp_drv_psram.o`、`rdp_drv_bac_if.o`、`XRDP_BAC_IF_AG.o`；所以 BAC_IF/PSRAM 手写 RMW 是必要的。

## 5. 最小修改建议（若只保留最小改动）

1. **继续使用 AG VA 方案，不要回退**（复用同一 mapping、减少 ioremap 更干净），但把 `port/xrdp/xrdp_m3_probe_main.c:6000-6006` 注释中对“DDR alias”的断言改成“复用启动时 XRDP RU remap VA，与旧物理 ioremap 指向同一物理寄存器”。
2. **修 BAC_IF mask**：`port/xrdp/xrdp_m3_probe_main.c:6081`
   - 现状：`xrdp_m3_cg_rmw("bac_if", bac_if_phys[i] + xb, 0x0c, 0x0001ff01, 0x0000c801);`
   - 建议：`xrdp_m3_cg_rmw("bac_if", bac_if_phys[i] + xb, 0x0c, 0x0000ff01, 0x0000c801);`
   - 理由：与 `rdp_drv_bac_if.c:43-45` 只改 `bypass_clk_gate`/`timer_val`、保留 `keep_alive_en` 对齐。
3. **PON 缺失时的 guard**（当前 p100 `wan_map_ok=1`，属于健壮性修复）：
   - 在 `xrdp_m3_apply_clock_gates()` 调用 `drv_bbh_rx_config_clock_autogate` / BBH_TX 循环前，若 `!ctx.wan_map_ok`，改为只对 `i=0..7` 用 AG get/set（或临时不调用驱动、只用 LAN 8 项），避免访问物理 `0x80172078/0x801700b8`。
   - `xrdp_m3_cg_read()` 对 PON 的 `base < ctx.xrdp_virt` 检查需放宽为“属于 XRDP 或 WANBBH 任一已映射窗口”，或跳过 PON 的读日志；否则日志会误报。
4. **校验 PSRAM VA**：保持 `PSRAM_BLOCK.addr[0] + 0x8000c`（p100 得 `0xffff800084600000 + 0x8000c = 0xffff80008468000c`），不要按 task 文本写 `0xffff80008460000c`。
5. **可选**：`drv_bbh_tx_config_clock_autogate` 实际在 `port/rdpa-core/rdp_subsystem/rdp_drv_bbh_tx.c:461`，不在 `#ifdef USE_BDMF_SHELL` 内（该宏从 :480 才开始），且 `rdp_drv_bbh_tx.o` 已链接；可直接调用以简化 BBH_TX 手写 AG 块，但不影响功能。

## 6. 结论对 q268/t13 排查的意义

- 不要把 p90 之后的行为变化归因于 clock-gate 地址改写；地址改写前后命中同一物理地址，且旧版在 27 个点已被回读证实命中寄存器。
- 如果新版 p11x 仍在 q268 积压/t13 不醒，应回到 task-64 的根因：q268 DQM popped 停、`COPY_PD_FIFO` 槽 2/3 VALID 卡住、t13 不再被唤醒；clock-gate 不是该路径的缺失初始化。
- 仍需用 peek.ko/板测核对的对比点：若想验证 PSRAM clock-gate 是否真的生效，不能读物理 `0x8268000c`（stock 自己读到的也是 IPv6 负载数据），应读 **AG 映射后的 `0xffff80008468000c`** 或通过 RNR/PSRAM 行为验证；同时确认 stock 与 probe 的 `0x82680000` 区域是否都由 PSRAM 数据镜像。

## 7. 证据索引

- `port/support/bcm_legacy_io_map.c:40-43`；`port/support/bcm_ru_map.c:56-58,69-77`
- `port/owrt-test/logs/p57-raw-boot-tail.txt:333-341`；`port/owrt-test/logs/p100-m3-start.txt:21-22,81-120`（remap 表）
- `port/owrt-test/logs/p90-m3-load.txt:145-172`
- `port/owrt-test/logs/p112-stock-psram.txt`、`p112-stock-psramregs.txt`；`port/xrdp/peek/peek.c:27-42`
- `port/rdpa-core/rdpa/rdpa_system_ex.c:78-100,305-315`；`port/rdpa-core/rdpa/rdpa_system.c:313`
- `port/rdpa-core/rdp_subsystem/rdp_drv_{bbh_rx,bbh_tx,bac_if,rnr,qm,dis_reor,psram}.c`（各 `config_clock_autogate` 行见 §3.1/§3.2）
- `port/xrdp/gen-src/rdp_subsystem/XRDP_AG.h:944-961,5109-5134,5529-5550,7459-7476,11675-11695,13149-13166,14314-14331,14977,16038,16103,16450,17472,17760,17991`
- `port/xrdp/gen-src/rdp_subsystem/XRDP_BBH_RX_AG.c:6343-6359`、`XRDP_BBH_TX_AG.c:6419-6435`、`XRDP_PSRAM_AG.c:3065`
- `port/xrdp/xrdp_m3_probe_main.c:6007-6112,1180-1204`；`port/xrdp/gen-src/objects.mk:1`
- `port/xrdp/analysis/rx-stall-rootcause.md`（task-64 的 q268/t13 根因分析）
