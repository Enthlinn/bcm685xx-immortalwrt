# XRDP QUAD0 DDR DMA 停滞 — UBUS 静态审计、根因实锤与 p140 修复

日期：2026-12-26（task-110 初稿；15:25 更新 p139probe 实锤与 p140 修复）；基于 p138 冻结态（ko `5c7ea437…`，main.c 8,725 行）与 p138/p139 板测日志。
范围：静态审计 vendor 4.1.45 / port/support / gen-src；p139probe 板端对照；p140 最小修复。未改镜像、未由本代理上板。

## 0. 结论先行

1. **`bcm_ubus_config()` 在板端确实执行了**，且执行的字节码与当前 `port/support/bcm_ubus_credits.c` 逐值一致；不存在“UBUS master 未配置”这一大类原因。
   - `bcm_gbpm_init()` 在 `module_init` 路径中无条件调用 `bcm_ubus_config()`（`port/support/bcm_gbpm.c:411-451`，`bcm_ubus_config()` 在 `:450`，仅之后才可能失败返回）。
   - 交叉 objdump `port/support/bcm_support_probe.ko` 的 `bcm_ubus_config`（0x9a80）：`g_board_size_power_of_2=30`；12 条 token1 credit；17 个 master 节点 WIN0/WIN1；BIU 0x810a0000 的 LUT/DEPTH/CBS/CIR/REF 立即数与源码完全一致。
2. **与 stock Linux（非 CFE）相比，probe 没有缺失的 UBUS token/BIU/decode 写入**：
   - stock Linux 分支的 `ubus_master_port_node_cfg()` 只写 12 个 token1（`vendor/broadcom-sdk/shared/opensource/drivers/bcm_ubus_impl1.c:872-883`）；`bcm_ubus_config()` 再写 WIN0/WIN1 + BIU（`:1197-1212`）。RQ0..3/PMC 的 token20/32..35 与 `set_rte_addr` 仅在 `_CFE_` 分支（`:885-932`），Linux 不走。
   - probe 额外写的 RQ0..3 token20=1（`port/xrdp/xrdp_m3_probe_main.c:1608-1615`）与 stock PMC SR 释放后 `pmc_xrdp.c:177-180` 等价，合法。
   - `DRIVER_CFG token[1]=8` 与 stock `rdpa_system_hw_cfg.c:329-339`（`system_data_path_init` 设置 `DECODE_CFG_PID_MEMC=1` 为 8，并 `ubus_master_set_token_credits(RQ0,1,8)`）一致；token16..19=8、20=1 由 stock `data_path_init.c:1270-1286` 写入，probe `gen-src/rdp_subsystem/data_path_init.c:1294/1298` 相同。
   - `DMA0/DMA1`：6858（非 63158）stock 没有任何额外 DMA0/1 配置；`pmc_xrdp.c:337-348` 的 `apply_ubus_credit_each_master(DMA0)` 在 `#if defined(CONFIG_BCM963158)` 内。UBUS master 表里 DMA0 映射 BIU/SYSXRDP，RNR QUAD 自身使用 RQ0..3 master，无证据表明 RNR DMA 走 DMA0/1。
3. **仍未被任何 dump 覆盖、必须实测的配置只有两处**（p138 只读了 0x500..0x63f 与 0x800..0x88f）：
   - RQ0（以及 RQ1..3）UBUS master node 的 `decode_cfg.window[0..3]`（0x83480000 + 0x600/0x610..0x62c）与 token 数组（+0x400）；
   - RNR_QUAD0 的 `UBUS_DECODE_CFG_PSRAM_UBUS_DECODE`（+0xa00，16 words）与 `..._DDR_UBUS_DECODE`（+0xa40，16 words）。
   - 期望值（按 `drv_rnr_quad_ubus_decode_wnd_cfg` 编码，`gen-src/rdp_subsystem/rdp_drv_rnr.c:624-650`）：DDR 表 word4/5=0（base/remap）、word6=`0x000a1e02`（cache 0x80000 | enable_addr_only 0x20000 | size 30<<8 | PID_B53=2）；word7/8=`fpm_phys>>8`、word9=`0x00021b02`（size 27<<8 | 0x20000 | 2）。PSRAM 表 stock 无任何代码写入（只有 autogen CLI）。
4. **p138 的新异常是 DDR FIFO 未排空，PSRAM FIFO 全空**：`QUAD0` ddr_hdr `push=3/pop=0/used=3` 且 `data1=0x08007274 data2=0x00018041`；ddr_data `wr=6/rd=5/read_addr=5/used_words=1`；psram_hdr/psram_data `push=pop=0`；stock 空闲对照四 FIFO 全空（`port/owrt-test/logs/p138-dmesg.txt:9-43`，`p138-quad-diff.txt`）。
   - 这与 t13 trace“第 3 次 D94 后无 DMA RD 完成”一致，但**不能单独归因 t13**：QUAD0 由 core0..3 共享，core2(TX)/core3 仍可能发起 DDR 访问；且 stock 对照采于空闲态，未在“卡住瞬间”采样。
   - 已知可排除项：token 数组 0x800..0x88f 与 stock 逐字一致；0x500..0x533/0x53c..0x607/0x618..0x627/0x638..0x63f 配置寄存器与 stock 逐字一致；RNR1 全套寄存器与 stock 一致；probe 的 `data_path_init returned 0` 表示 RQ decode window 写入调用未返回错误。
5. **p139 目的**：把未覆盖的 RQ0/RNR_QUAD 0xa00/0xa40 窗口实测出来，并提供两个显式、默认关闭的实验钩子：`exp_mode=4`（软复位 QUAD0 DDR header FIFO）、`exp_mode=5`（按 stock 算法重写 RQ0..3 UBUS 窗口 + RNR_QUAD 0xa40 DDR 窗口）。二者与已有 `exp_run=1`（wake t14→t13）组合即可区分“窗口配置错误”与“FIFO 状态卡死/固件未发请求”。
6. **根因已实锤（pcie-radios p139probe，15:25）**：① stock 板 RQ0..3 四个 master 的 0x610..0x62f 全部相同且已配置（WIN0=0/0/0x000a1e02，WIN1=0x380000/0x380000/0x00021b02；`p139-stock-quad-ubus-rq.txt` sha `109bddac…`）；② 冷启 probe 仅加载 bcm_support_probe/bdmf_probe、未加载 xrdp_m3_probe 时 RQ0..3 同样全部已配置（`p139-probe-before-stage2-rq.txt` sha `2af358c0…`）；③ 加载 p138 ko 只跑 stage=2（仅 `xrdp_power_reset`：BPCM power + SR clear/release + token20；不调用 data_path_init/LPORT）后，RQ0..3 的 0x610..0x627 全部变 0（`p139-probe-after-stage2-rq.txt` sha `6fab8fdb…`）。结论：`xrdp_power_reset()` 的 XRDP/QM/RC_QUAD SR reset 清零 Runner-quad UBUS master decode windows；stock 只在 boot 先 reset 再 `bcm_ubus_config()`，所以窗口保留。t13/t14 的 D3 DMA RD 因此无法译码 DDR/FPM，已在第 3 包前卡死。p139probe 同时证实 QUAD0 0xa40 WIN0/WIN1 与 stock 完全一致、BIU 逐值一致；只有 RQ0..3 master windows 缺失。
7. **修复（p140，task-112）**：`run_stage3()` 在 `xrdp_power_reset(false)` 成功后、`remap_ru_blocks_m2()`/`data_path_init()` 前调用已导出的 `bcm_ubus_config()`，并 ioremap 只读回读 RQ0..3 0x600..0x627；新增 `skip_ubus_reconfig`（bool，默认 0；=1 为 A/B 对照，保留窗口被清零）。pcie-radios 的 `ubusrestore.ko` 已验证单调用 `bcm_ubus_config()` 即可恢复 RQ0..3 全部窗口（`p139-probe-after-ubusrestore-rq.txt` sha `33beb9da…`）。p140 产物：`port/xrdp/xrdp_m3_probe.ko` 6,422,800 B sha256 `6043cb92a2bbbab20e9051be8dfa23c9afb09427472f02154f884fd788688395`；main.c 9,148 行 333,677 B sha256 `8c2374632ad8f3dc2e670a46c1395fc5346b8f0def47db9b24176c117e35059e`。

## 1. 静态审计证据

### 1.1 bcm_ubus_config 运行链与字节码一致性

| 项 | 证据 |
|---|---|
| 调用点 | `port/support/bcm_gbpm.c:411-451` `bcm_gbpm_init()` → `:450 bcm_ubus_config()`；`module_init(bcm_gbpm_init)` `:471` |
| 板端加载 | `port/owrt-test/logs/p138-summary.txt:13` 初始只加载 `bcm_support_probe`/`bdmf_probe`；无 `bcm_ubus:` 日志因 `pr_debug`（`bcm_ubus_credits.c:253-255`） |
| 字节码 | `objdump -d port/support/bcm_support_probe.ko`：`bcm_ubus_config` @0x9a80；`g_board_size_power_of_2` @0x125c；BIU 写值 0x11110000/0x53432000、0x08081010/0x00000808、0x01000100/0x04001000/0x10000400、0x04040101/0x00000302、0x00232247 与源码 `bcm_ubus_credits.c:167-222` 完全一致 |
| 17 节点 WIN0 | `bcm_ubus_credits.c:239-240`：phys=0, pow2=30, PID_B53=2, cache=1（`ubus_master_decode_wnd_cfg` 写 base=0, remap=0, attr=0x000a1e02） |
| 17 节点 WIN1 | `bcm_ubus_credits.c:209-217`：`virt_to_phys(fpm_pool)`、pow2=`log2_32(size)`=27、PID_B53=2、cache=0；FPM `ctx.fpm_size=0x8000000`（p138 console:44） |
| 节点基址表 | `bcm_ubus_credits.c:40-58` 与 `vendor/.../6858_map_part.h:144-176` 相同；RQ0=0x83480000 |
| 导出符号 | `port/support/Module.symvers:45/49` 导出 `g_board_size_power_of_2`/`bcm_ubus_config`；`ubus_master_decode_wnd_cfg`、`ubus_master_set_token_credits`、`log2_32` 在 `bcm_ubus_credits.c:80/104/144/257` EXPORT_SYMBOL |

### 1.2 stock Linux 与 probe 的差异核对

| 项目 | stock Linux (96858) | probe p138 | 结论 |
|---|---|---|---|
| 12 个 master token1 | `bcm_ubus_impl1.c:872-883` | `bcm_ubus_credits.c:149-160` 相同 | 一致 |
| RQ0..3 token20=1 | `pmc_xrdp.c:177-180`（SR 释放后） | `main.c:1608-1615`（power_reset） | 一致 |
| RQ0 token1(MEMC)=8 | `rdpa_system_hw_cfg.c:337` | `main.c:8077-8079` | 一致（RDPA 层） |
| QUAD token16..19=8,20=1 | `data_path_init.c:1270-1286`（stock） | `gen-src/.../data_path_init.c:1294/1298` | 一致；p138 token[1]=8/16..19=8/20=1 与 stock 相同 |
| RQ0..3 token32..35 与 rte_addr | 仅 `_CFE_`（`bcm_ubus_impl1.c:892-923`） | 未写 | Linux stock 也不需要 |
| DMA0/DMA1 额外配置 | 无（63158 才有 `pmc_xrdp.c:337-348`） | 无 | 一致 |
| PCIe master token32..35 | `pmc_pcie.c:149-158`（PCIe up 时） | 未写 | 属 PCIe WiFi 路径，与 RQ0/RNR 无关 |
| UBUS master 表布局 | `6858_map_part.h:3852-3886`：token@+0x400、window@+0x610 stride 12、attr：size<<8 | bit17 enable_addr_only、bit19 cache、pid=2 | p139 实测 |

### 1.3 RNR_QUAD 内部 UBUS decode 表

- 寄存器偏移：`XRDP_AG.h:16084-16092`，PSRAM 表 0xa00（RAM_CNT 15），DDR 表 0xa40（RAM_CNT 15），AG getter/setter 在 `xrdp_drv_rnr_quad_ag.c:4240-4345`（index<16）。
- 写路径：`gen-src/rdp_subsystem/data_path_init.c:2543-2577`（`CONFIG_BCM_UBUS_DECODE_REMAP`+`CONFIG_BCM_FPM_COHERENCY_EXCLUDE` 已确认编入 `.data_path_init.o.cmd`）→ `drv_rnr_quad_ubus_decode_wnd_cfg(win0, 0, g_board_size_power_of_2, PID_B53, 1)`、`(win1, fpm_phys, fpm_pow2, PID_B53, 0)`；函数实现 `rdp_drv_rnr.c:624-650` 对 4 个 quad 写 DDR 表 0xa40。
- stock 全源码检索：只有 `data_path_init` 这一处调用 `drv_rnr_quad_ubus_decode_wnd_cfg`；PSRAM 表 0xa00 无任何 stock host 写（仅 autogen CLI）。
- `port/owrt-test/logs/p138-dmesg.txt:68` 的 `PSRAM phys=0x82600000` 与 `PSRAM_BLOCK.addr[0]=0xffff800084600000`（`xb=0xffff800002000000`）相符，不存在旧“物理/重映射别名”问题。

### 1.4 p138 QUAD0 FIFO 数据要点

| 寄存器 | probe p138 卡住态 | stock 空闲对照 |
|---|---|---|
| 0x604 psram_hdr status | 0x00000002（empty=1 push=0 pop=0 used=0） | 0x00000002（empty） |
| 0x608 psram_data status | 0x00000002 | 0x00009092（累计 push/pop=9/9） |
| 0x60c ddr_hdr status | 0x00300030（push=3 pop=0 used=3） | 0x00000002（empty） |
| 0x610 ddr_data status | 0x00050060（wr=6 rd=5） | 0x016f16f2（wr=rd=367） |
| 0x614 ddr_data status2 | 0x00000105（rd_addr=5 used_words=1） | 0x0000006f（used_words=0） |
| 0x630/0x634 ddr_hdr data1/2 | 0x08007274 / 0x00018041 | 0x00000000 / 0 |

### 1.5 假设裁决

- **H1 窗口未生效/写错 → 已证实（根因）**：p139probe 冷启 before/after stage2 对照显示 RQ0..3 0x610..0x627 在 `xrdp_power_reset()` 后被清零；QUAD0 0xa40 与 stock 一致；`ubusrestore.ko` 单独调用 `bcm_ubus_config()` 恢复窗口。p139 板测日志（`p139-probe-quad-ubus.txt`）亦显示 probe RQ0 window 为 0 而 stock 为 `00000000 00000000 000a1e02 / 00380000 00380000 00021b02`。
- **H2 DDR FIFO 状态卡死**：作为次生/伴随现象保留（窗口恢复后应自然消失）；`exp_mode=4` 仍可用于排除残留 FIFO 状态。
- **H3 并非 RQ0/t13 的请求**：FIFO 的 push=3/pop=0 可由 t13 第 3 个 D94 后未被 UBUS 受理解释；仍建议 TX 静默条件下复采。
- **H4 请求从未被 DMA 引擎受理**：与 H1 一致——UBUS decode 窗口缺失使 DMA 请求无法完成；p140 恢复窗口后观察 t13/t14 是否继续 E68 / q268 是否消费即可最终确认。

### 1.6 p139probe 补充证据文件

- `port/owrt-test/logs/p139-stock-quad-ubus-rq.txt`（sha `109bddac…`）：stock RQ0..3 四窗口全配。
- `port/owrt-test/logs/p139-probe-before-stage2-rq.txt`（sha `2af358c0…`）：仅 support/bdmf 时 RQ0..3 已配。
- `port/owrt-test/logs/p139-probe-after-stage2-rq.txt`（sha `6fab8fdb…`）：仅 p138 stage2（power_reset）后 RQ0..3 0x610..0x627 全 0。
- `port/owrt-test/logs/p139-probe-after-ubusrestore-rq.txt`（sha `33beb9da…`）：`ubusrestore.ko`（sha `2819a451…`）调用 `bcm_ubus_config()` 后恢复全部 RQ0..3 窗口。
- `port/owrt-test/logs/p139-summary.txt`（sha `78194308…`）：task-109 汇总与 sha 清单。

## 2. p139/p140 实验钩子与默认修复

- `exp_mode` 扩展为 0..5（`exp_run` 同步接受 1..5）；仍受 q268 pending 守卫，`exp_force=1` 可绕过。
  - `4`：读 `debug_fifo_config`（0x600）→ 仅置 `ddr_hdr_sw_rst=1` → `ag_drv_rnr_quad_debug_fifo_config_set(0,&cfg)` → 打印 config/回读 + `ddr_hdr/psram_hdr/psram_data/ddr_data` 状态与 raw 0x604..0x634 → 保持 20 ms → 清除 `ddr_hdr_sw_rst` 并回读状态；不改 PSRAM reset 位。之后可由操作者 `echo 1 > exp_run`（wake t14→t13）观察。
  - `5`：`fpm_phys=virt_to_phys(ctx.fpm_va)`、`pow2=log2_32(ctx.fpm_size)`；对 `MST_PORT_NODE_RQ0..RQ3` 依次调用导出的 `ubus_master_decode_wnd_cfg(node, WIN0, 0, g_board_size_power_of_2, PID_B53=2, cache=1)` 与 `WIN1, fpm_phys, pow2, 2, 0`；再调用 `drv_rnr_quad_ubus_decode_wnd_cfg(WIN0,0,g_board_size_power_of_2,2,1)` 与 `WIN1,fpm_phys,pow2,2,0)` 重写 QUAD0..3 的 0xa40 表；每次打印 rc 与回读（0xa40 16 words）。
- 新增 `p139_dump` sysfs（0644，写非零同步打印，读返回 0）：
  - RNR_QUAD0 0xa00 / 0xa40 各 16 words raw + 4 个窗口解码（base=w[4+3n]<<8、remap=w[5+3n]<<8、attr=w[6+3n]，enabled=attr&0x20000、cache=attr&0x80000、size=(attr>>8)&0xff、pid=attr&0xff）；
  - RQ0 master node（ioremap 0x83480000, 0x1000）：token[0..35] raw 8/行、decode cfg/win0..3（0x600/0x610..0x62c）解码；RQ1..3 各打印 window0/window1 attr 与 token[1]/token[20]；
  - QUAD0 debug FIFO 状态（同 §1.4）与 q268/DQM/RNR1 摘要（复用现有只读 helper），便于和 p138_dump 分开采样。
- 与 `p138_dump` 独立：p139 只读 dump 不修改任何状态；exp_mode 4/5 才写寄存器，且仅在显式参数或 sysfs exp_run 时执行。

## 3. 建议 p139 上板流程（不代执行）

1. 冷启同一测试镜像，加载 p139 ko（参数沿用 p138，tx_test=0，early_trace=1 mode=1 task=13 wakeup_log=1 wrap=1）。
2. 等 t13 卡住（q268 pending>0，如 3~8 个 ARP/组播后），先 `echo 1 > /sys/module/xrdp_m3_probe/parameters/p139_dump` 采一次只读基线（看 0xa40/RQ0 window 是否已是期望值、ddr_hdr push/pop 是否静止）。
3. 间隔 10 s 再采一次 `p139_dump`：若 push/pop/used 全不变，支持“请求未决/引擎停”；若增长，说明仍有活动请求，需先让 core2 静默再判断。
4. 若 0xa40/RQ0 窗口与期望不符 → `echo 5 > exp_run`，随后 `echo 1 > exp_run`（wake t14/t13），观察 q268/pend、DDR FIFO、RNR trace。
5. 若窗口正确但 DDR FIFO 仍卡 → `echo 4 > exp_run`（复位 DDR header FIFO），打印状态后再 `echo 1 > exp_run`，观察是否出现第 3 次 DMA RD/E68 与 q268 消费。
6. 若复位后仍无进展，则优先怀疑 t13 之后的固件等待条件（blockA 0x1064 / blockB 0x10D8 / main wait 0x110C）而非 UBUS 配置；保留 p139_dump 与 early trace 证据供 firmware 侧继续解码。

## 4. 产物与后续

- 报告：本文件 `port/xrdp/analysis/quad-dma-stall.md`。
- p140 产物（task-112，覆盖 p139 计划中的最小修复）：`port/xrdp/xrdp_m3_probe.ko` 6,422,800 B sha256 `6043cb92a2bbbab20e9051be8dfa23c9afb09427472f02154f884fd788688395`；`port/xrdp/xrdp_m3_probe_main.c` 9,148 行 333,677 B sha256 `8c2374632ad8f3dc2e670a46c1395fc5346b8f0def47db9b24176c117e35059e`（`m3-2026-12-26-p140`）；`port/xrdp/logs/m3-build.log` sha256 `31804debd8c98681a39e0cdc80b0d7a64271ea64e33d56b20a2815cb1ce4f1bb`；M3-DESIGN.md §28。
- 默认行为变更（p140）：stage3 的 `xrdp_power_reset(false)` 后新增一次 `bcm_ubus_config()`（`main.c:8455-8463`，默认 `skip_ubus_reconfig=0`）；新增只读阶段探测 `xrdp_m3_p139_rq0_probe`（main.c:6344）与 `xrdp_m3_p140_rq_windows`（main.c:6386）在 stage3 入口/post-power-reset/pre-ubus/post-ubus/post-remap/post-dpi/post-clock-gates/stage3-complete 打印 RQ0..3 0x600..0x627（`stock_match`）；`skip_ubus_reconfig=1` 保留清理后状态作 A/B。
- `p139_dump` sysfs（main.c:8072-8113）与 `exp_mode=4/5`、`exp_run=4/5` 仍可用于显式实验，但 p140 默认路径已不再需要手动 exp_run=5。
- 剩余状态：p140 尚未由本代理上板；pcie-radios task-113 冷启验证。修复验证判据：`P140 post-ubus-reconfig RQ0..3 ... stock_match=1`，q268 PDFIFO 恢复流动，t13 trace 出现多次 D94/E68 循环，host ARP 经 ring3/ring0 得到 auto-reply 并收到 ping。
