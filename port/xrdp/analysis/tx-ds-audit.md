# CPU TX 路径审计：TX_FLOW[258] VALID 未置位导致 DROP_DISABLED_TX_FLOW（p117–p119）

分析对象：`port/xrdp/xrdp_m3_probe_main.c`（M3 独立探针）、`port/rdpa-core` stock 6.18 rdpa 栈、旧 CFE `vendor/broadcom-sdk/rdp`。  
分析方式：只读离线源码、既有 p117/p118/p119 板测日志；未改 probe 源码、未重新编译 ko、未触碰板子。  
关联任务：task-75（tree tree-80f0fbc091ccdf29）。

## 0. 结论（先看这里）

1. **p119 的 4 帧 CPU TX 确实已经离开 DQM/QM q257**：QM doorbell done=1 error=0，q257 `total_valid=0`，DQM global `popped` 从 9 增到 13（+4），与 `sent=4/4` 一致。
2. **但这 4 帧随后在每个 CPU TX 处理实例上都被拒绝并计入 `DROP_DISABLED_TX_FLOW`（various[81] = 4）**。`bbh_tx[0..7]` 全部计数器为 0、host 侧无任何帧，说明它们没有走到 DS TM→BBH TX 发射阶段。
3. 根因：**LAN1 的 DS TX flow 使能位 `RDD_TX_FLOW_TABLE[0x102]` 的 VALID(bit7) 为 0**。p119 的 xrdpeek 实读 core2/4..15 的 TX_FLOW 表 `entry[0x100..0x107]` 全是 `0x40`（即 `qos_table_ptr=64`、valid=0），core3 全 0。
4. stock 6.18 有两条路径使能 TX_FLOW：非 CFE 由 `rdpa_port_ex.c:516` 在 port 创建时逐 port 调 `rdd_tx_flow_enable(vport, rdpa_dir_ds, 1)`；旧 CFE 由 `rdd_init.c:1050-1057` 的 `#else` 分支批量置 0..8 的 DS/US flow。**probe 是非 CFE 构建、又只调 `data_path_init()`，两条路径都没走到**，且 `xrdp_m3_tx_setup()` 没有调用 `rdd_tx_flow_enable()`，所以 TX flow valid 永远为 0。
5. 最小修复建议（仅建议，未改代码）：在 `xrdp_m3_probe_main.c` 的 `xrdp_m3_tx_setup()`（当前 `:1694` 的 `rdd_set_queue_enable()` 之后）增加一行：
   ```c
   rdd_tx_flow_enable((u16)(tx.port + 1), rdpa_dir_ds, 1);  /* vport=2 -> TX_FLOW[0x102] valid=1 */
   ```
   预期 core2 的 `0x82241f02` 由 `0x40` 变为 `0xC0`；随后 4 帧不再计入 `various[81]`，应开始出现 BBH TX 计数和主机侧可见帧。
6. **边界**：q268 的 RX 积压（`t13/t14` 停摆、DQM pushed 增长而 popped 停滞）是另一个独立问题，本修复只解开 CPU TX/ARP 回复路径的 TX_FLOW 校验，不应当作 q268 RX 积压的修复。

## 1. p117/p118/p119 现象与本路径定位

- p117 `port/owrt-test/logs/board-p117-insmod.txt:646-655`：`tx_test port=1 vport=2 qm_q=161 count=8`，每帧后 `QM_PD_INDIRECT_CTRL[0] queue_num=257 cmd=1 done=1 error=0 raw@600=01010101`，`sent=8/8`；`:657-661` q257/q258 `total_valid=0/dqm_valid=0`，DQM global pushed/popped 同步变化（tx 前后 popped +8）。
- p118 `port/owrt-test/logs/p118-run-console.txt:97-125`：同路径 `sent=8/8`，q257/q258 `total_valid=0`，DQM popped +8；`:114-121` `bbh_tx[0..7]` 全计数器为 0。
- p119 `port/owrt-test/logs/p119-insmod-slice.txt:651-656`：`tx_test count=4 gap_ms=800`，4 次 doorbell 均 `done=1 error=0`，`sent=4/4 total_tx=4 errors=0`；`:658-661` q257/q258 `total_valid=0`；`:662` DQM global `pushed=264 popped=13 queued=251`。
- p119 `port/owrt-test/logs/p119-insmod-slice.txt:682-689`：`DIAG tx_test bbh_tx[0..7]` 所有 `srampd/ddrpd/pddrop/stscnt/stsdrop/msgcnt/msgdrop/.../srampkt/ddrpkt/flshpkts` 全 0。
- p119 `port/owrt-test/logs/p119-insmod-slice.txt:1199-1201`（tx_test 后首个 live[timer]）：
  - `various[6]=2 (CPU_RX_FEED_RING_CONGESTION)`
  - `various[81]=4 (DROP_DISABLED_TX_FLOW)`
  - 此后 `:1333/:1465/:1598/...` 多次采样 `various[81]` 恒为 4（累计计数未清零，与 4 个 TX 帧吻合）。
- `port/owrt-test/logs/p119-summary.txt:50-56`：补充确认 `host_req_to_board=131、board_reply_to_host=0`、q268 持续增长（`tot_pkts=411、pushed=422、popped=13、queued=409`），且 rnr1 `copy_pd_fifo[2]/[3]` 仍非空。
- `port/owrt-test/logs/p119-xrdpeek-txflow.txt`：p119 之后的 xrdpeek 直读 TX_FLOW 表：
  - `core2 txflow@0x82241e00 e[0x101..0x104]=40 40 40 40 valid: (none)`
  - `core2 ... e[0x100..0x107]=40 40 40 40 40 40 40 40`
  - core4..core15 同样全 `0x40`、无 valid；core3 全 `0x00`。

**由此形成的因果链**：4 个 PD → QM q257 → 离开 DQM（popped +4）→ CPU TX 路径检查该帧对应的 TX flow → `TX_FLOW[0x102].valid=0` → 计入 `DROP_DISABLED_TX_FLOW=4` → 无 BBH TX 帧。

## 2. TX_FLOW 表结构与硬件语义

- 表项 `RDD_TX_FLOW_ENTRY_DTS`（`port/rdpa-core/rdd/rdd_data_structures_auto.h:4432-4454`）仅 1 字节：
  - bit7：`valid`；在非 `FIRMWARE_LITTLE_ENDIAN` 布局下就是 byte 的 bit7（`RDD_TX_FLOW_ENTRY_VALID_READ/WRITE` 使用 offset=7、width=1，见 `:4446-4449`）。
  - bits6..0：`qos_table_ptr`（`:4450-4453`）。
- 表大小 320 项（`rdd_data_structures_auto.h:4457-4462`），按 core 映射到不同地址：`RDD_TX_FLOW_TABLE_ADDRESS_ARR`（`rdd_data_structures_auto.c:2284-2303`）中 core2=`0x1e00`、core4..15=`0x2200`、core0/1/3=`INVALID_TABLE_ADDRESS`。
- core2 RNR 内存基址 `0x82240000`（`port/rdpa-core/rdp_subsystem/XRDP_RNR_MEM_AG.c:144-162` 的 `RNR_MEM_ADDRS` 每 core stride 0x20000），故 core2 TX_FLOW 表物理基址 = `0x82240000 + 0x1e00 = 0x82241e00`；LAN1 vport2 的 DS TX flow = `(LANBIT<<8)|vport2 = 0x102`，对应物理地址 `0x82241f02`。p119 xrdpeek 读的正是 `0x82241e00` 起始表。
- 初始值来源：`rdd_qos_mapper_init()`（`port/rdpa-core/rdd/rdd_qos_mapper.c:49-74`，由 `rdd_init.c:987-997` 在 `!is_basic` 时调用）把所有 320 个 TX_FLOW 项的 `qos_table_ptr` 写为 `RDD_QOS_MAPPER_INDEX_UNASSIGNED`（`= RDD_TC_TO_QUEUE_TABLE_SIZE - 1 = 65 - 1 = 64 = 0x40`，见 `rdd_qos_mapper.h:11-15`、`rdd_data_structures_auto.h:6079`），但**不置 valid**。因此未使能的表项原始值正是 `0x40`，与 p119 xrdpeek 完全一致。
- 固件侧语义：仓库里没有 runner 固件 C 源码（`runner_fw_*.o` 为二进制镜像），无法给出反汇编码级证明。但硬件/调试计数命名和定义清楚表明这是 TX 帧进入 DS 发送前的 flow 有效性检查：
  - `COUNTER_DROP_DISABLED_TX_FLOW = 81`（`rdd_data_structures_auto.h:8107`）
  - 调试名 `"TX flow disabled"`（`port/rdpa-core/rdp_subsystem/rdp_drv_shell.c:680`）
  - probe 内部名称表也有 `case 81: return "DROP_DISABLED_TX_FLOW";`（`port/xrdp/xrdp_m3_probe_main.c:5629`）
  - rdpa API 注释 `disabled_tx_flow; /**< tx flow is not defined */`（`port/rdpa-core/rdpa/rdpa_system_ex.h:124`）。
  - 全仓 grep `RDD_TX_FLOW_ENTRY_VALID_WRITE` 只有 `rdd_common.c:384` 一处写入者；没有任何 C 代码读取该表，说明读取/判定在 runner 固件内。

### qos_table_ptr 需要改吗？

**不需要作为本次最小修复的一部分，也不应手工硬编码写表项。**
- stock 的非 CFE 路径：`rdpa_port_ex.c:516` 只调用 `rdd_tx_flow_enable(vport, ds, 1)`，该函数仅对 bit7 做 read-modify-write，保留 `qos_table_ptr` 原值（初始为 `0x40`）。stock 在 port 创建阶段同样尚未给 LAN1 分配 TC→queue 映射表，因此正常情况下该表项就是 `0xC0`（valid=1、qos_ptr=64/unassigned）。
- 所以修复只需调用 `rdd_tx_flow_enable()`，让 helper 做 bit7 RMW：`0x40 → 0xC0`；不要写 `RDD_TX_FLOW_ENTRY_QOS_TABLE_PTR`，也不要直接覆盖整字节为 `0x80`（会把 qos_table_ptr 清 0，改变 stock 语义）。
- 若后续要做完整 DS QoS/TC 分类，再由 QoS mapper API 分配 table 并更新 `qos_table_ptr`，那是独立的功能扩展，不是当前 4 帧被丢的原因。

## 3. stock / probe 初始化链差异（为什么 probe 漏了）

### 3.1 stock 6.18（非 CFE）

- `port/rdpa-core/rdpa/rdpa_port_ex.c:502-516`：port 创建时先 `port_flow_add(port->index)`，然后 LAN port 走 `else` 分支：`rdd_tx_flow_enable(rdpa_port_rdpa_if_to_vport(port->index), rdpa_dir_ds, 1);`。WAN gbe/epon 走 US flow `rdd_tx_flow_enable(0, rdpa_dir_us, 1)`。
- LAN1 的 vport 为 2，因此调用 `rdd_tx_flow_enable(2, rdpa_dir_ds, 1)`，内部经 `PORT_OR_WAN_FLOW_TO_TX_FLOW` 算出 `tx_flow = (LANBIT<<8)|2 = 0x102`（`rdd_common.h:36-41`：WANBIT=0、LANBIT=1；`:55-57` 宏；`rdd_defs.h:51` `RDD_LOG2_NUM_OF_WAN_FLOWS=8`）。
- `port/rdpa-core/rdd/rdd_common.c:378-385` 实现：`RDD_TX_FLOW_ENTRY_VALID_WRITE_G(enable, RDD_TX_FLOW_TABLE_ADDRESS_ARR, tx_flow)`。
- 该宏经 `_rdd_field_write()`（`port/rdpa-core/rdd/rdd_platform.h:270-303`）遍历所有有效 core（`addr_arr[mem_id] != INVALID_TABLE_ADDRESS`），对 core2、core4..15 写同一个 entry；core3 因地址 INVALID 被跳过。这与 xrdpeek 看到 core2/4..15 表对称、core3 为 0 完全一致。

### 3.2 旧 CFE / 全量栈对照

- `port/rdpa-core/rdd/rdd_init.c:1032-1057`：非 CFE 分支（`#ifndef _CFE_`）执行 flush/budget timer、`rdd_rx_default_flow_init()` 与 `rdd_ingress_qos_drop_miss_ratio_set(2)`，**不做 TX flow 使能**；`#else`（定义了 `_CFE_`）才执行批量 `for (i=0; i<=8; i++) { rdd_tx_flow_enable(i, rdpa_dir_ds, 1); rdd_tx_flow_enable(i, rdpa_dir_us, 1); }`。
- 旧 CFE 构建 (`-D_CFE_`) 即使没有 `rdpa_port_ex.c` 的 port 创建路径，也能靠上述 `#else` 循环使能全部 TX flow；这也是旧 CFE 参考实现中 TX 能工作的原因之一。
- stock 6.18 全量栈是非 CFE 构建，走 `rdpa_port_ex.c:516` 的逐 port 使能路径，所以同样正常。

### 3.3 probe 实际走了什么

- `port/xrdp/Makefile:19`、`gen-src/objects.mk:1` 显示 probe 链接 `rdd/rdd_common.o`、`rdd/rdd_init.o`、`rdd/rdd_qos_mapper.o`，且没有定义 `_CFE_`（`port/xrdp/Makefile` 的 `ccflags-y` 中无 `-D_CFE_`；`rdd_init.c:973` 的 `#ifdef _CFE_ int i;` 在 probe 中不编译）。
- probe stage3：`xrdp_m3_probe_main.c:6153` 调 `data_path_init(&ctx.dpi)`；`data_path_init()` 调 `_data_path_init(dpi_params, 0)`（`data_path_init.c:2555`），is_basic=0 → `rdd_data_structures_init()` 中执行到非 CFE 分支（`rdd_init.c:987-997` 调 `rdd_qos_mapper_init()`；`:1032-1049` 不做 TX flow 使能），因此只把 valid 留在 0、qos_ptr 写成 0x40。
- probe 没有调用 rdpa port 创建 API，也没有调用 `rdd_tx_flow_enable()`（`grep -n rdd_tx_flow_enable port/xrdp/xrdp_m3_probe_main.c` 无结果）。
- probe 的 TX 初始化 `xrdp_m3_tx_setup()`（`xrdp_m3_probe_main.c:1679-1720`）只做：设置 `tx.qm_q = qbase + tx.port`（`qbase=160`, port1→161）、`rdd_set_queue_enable(161,1)`、`rdd_basic_scheduler_cfg(ds, sched=1, bbh_queue=1)`、`rdd_basic_scheduler_queue_cfg(ds, sched=1, qm_queue=161, quantum=255)`；没有 TX flow 使能。调用点在 `:6183-6188`，位于 `run_m3_rx()`（`:6192`）及 ARP 自动回复之前，所以只要在 `tx_setup()` 里补上，就能同时覆盖 `tx_test` 与 ARP reply。
- `xrdp_m3_tx_frame()`（`:1634-1677`）填的 `desc.wan_flow_source_port = tx.port + 1 = 2`（`:1660`）、`desc.lan=1`（`:1659`），与 stock 的 LAN1 vport2/TX_FLOW[0x102] 对应；`desc.first_level_q=161`（`:1654`）是 DS 队列，不是 TX flow 索引。

## 4. 最小可验证修改建议（仅设计，尚未改 probe 源码）

### 4.1 单点修改

文件：`port/xrdp/xrdp_m3_probe_main.c`，函数 `xrdp_m3_tx_setup()`（当前行 `:1679-1720`）。

在 `:1694` 的 `rdd_set_queue_enable(tx.qm_q, 1);` 之后、`:1696` 的 `scfg` 配置之前（或 `:1716` `tx.ready = true;` 之前）插入：

```c
/* mirror stock rdpa_port_ex.c:516: enable LAN vport DS TX flow */
rdd_tx_flow_enable((u16)(tx.port + 1), rdpa_dir_ds, 1);
```

参数语义与限制：
- 第二个实参必须是 **vport（LAN1=2）**，不是 DS 队列号（161）也不是最终 tx_flow（258）；`rdd_tx_flow_enable()` 内部会通过 `PORT_OR_WAN_FLOW_TO_TX_FLOW()` 转成 `(1<<8)|2 = 0x102`。
- 返回类型是 `void`（`gen-src/rdd/rdd_common.c:378`），不要写 `rc = rdd_tx_flow_enable(...)`。
- 声明来自 `gen-src/rdd/rdd_common.h:139`；probe 已在 `xrdp_m3_probe_main.c:74` `#include "rdd_common.h"`；实现 `rdd_common.o` 已在 `gen-src/objects.mk:1` 链接，无需新增链接项。
- 调用时机在 `tx_setup()` 中、`run_m3_rx()` 之前，早于任何 ARP reply/`tx_test`；无并发写风险（与 stock port create 时的调用上下文一致）。

### 4.2 可选：对齐旧 CFE 的批量使能

若后续 probe 要作为多 vport/多端口最小栈使用，可在 `xrdp_m3_tx_setup()` 里模仿 CFE 写 DS/US 0..8 全量：
```c
for (int i = 0; i <= 8; i++) {
    rdd_tx_flow_enable((u16)i, rdpa_dir_ds, 1);
    rdd_tx_flow_enable((u16)i, rdpa_dir_us, 1);
}
```
但对 LAN1 单端口 TX/ARP 验证而言，4.1 的单 vport 调用**改动面最小、与 stock `rdpa_port_ex.c:516` 语义完全一致**，建议先只加 4.1。

### 4.3 不建议的改法
- 不要直接 poke `0x82241f02 = 0x80`：会丢失 `qos_table_ptr=0x40`，且只改 core2，无法覆盖多核表和后续复现；
- 不要改 `qos_table_ptr` 或 `rdd_qos_mapper` 表项来绕过 valid 检查；
- 不要动 q268 的 `ddr_copy_disable`/`copy_ddr` 来试图解决 TX 丢帧——两者分别位于 RX copy 队列与 CPU TX flow，排查对象不同。

## 5. 修复后的验证与 peek 对比建议

1. **构建 probe ko 前**：确认 `port/xrdp/xrdp_m3_probe_main.c:1679-1720` 已加入 4.1 调用；可同时把 `rdd_tx_flow_enable` 调用结果用 `RDD_TX_FLOW_ENTRY_VALID_READ_G(v, RDD_TX_FLOW_TABLE_ADDRESS_ARR, 0x102)` 读出并打印（只读调试可选）。
2. **最小功能验证**：stage3，`tx_test=4 tx_auto_reply=1`（或原 p119 参数）。预期：
   - `tx_test: done sent=4/4 total_tx=4`（与 p119 相同），但 `live[timer] various[81]` 不再增加（应为 0 或与 tx_test 前基线相同；注意该计数是否累加，需比较修复前后同一时刻的差值）；
   - `bbh_tx[0..7]` 计数（`pddrop/msgcnt/srampkt/ddrpkt/flshpkts` 等）开始增长；
   - 若测 ARP reply，主机应看到来自 `02:00:00:00:00:01` 的 ARP 响应帧。
3. **TX_FLOW 表直接核对（只读 peek，建议复用/扩展现有 xrdpeek 模块，不触碰板外资源）**：
   - 修改前 probe 已实测：`0x82241f02`（core2 e[0x102]）= `0x40`；core4..15 的 `RNR_MEM_ADDRS[core] + 0x2200 + 0x102` 亦为 `0x40`；core3 为 `0x00`。
   - 修改后预期：`0x82241f02`（core2）= `0xC0`；core4..15 对应地址也变为 `0xC0`；core3 仍 `0x00`。
   - 若要和 stock oracle 对照：stock 同一物理地址（core2 `0x82241f02`、core4 `0x82302302` 等）在 port 创建后应至少 valid=1（可能为 `0xC0` 或 `0x80|allocated_table_idx`，取决于是否已完成 QoS mapper 分配）。
4. **同一轮日志中补采 q257 TX 后继链路证据**（用于区分修复后是否仍有 DS TM/BBH 问题）：
   - `bbh_tx[0..7]` 全量计数器（p118 已有 diag，但此前全 0）；
   - QM q257 `total_valid/drop` 与 `DQM popped` 前后差；
   - 若修复后 `various[81]` 归零但帧仍未出，再沿 `DS_TM`（image0/sched1/q161）与 BBH TX 查，不应再回退到 TX_FLOW。
5. **不要混入 RX 结论**：修复后仍需分别记录 q268 `tot_pkts/pushed/popped/queued`、`various[6]`（`CPU_RX_FEED_RING_CONGESTION`）与 rnr1 `copy_pd_fifo`；这些是 RX q268 侧现象，和 TX flow 无关。

## 6. 证据索引

| 主题 | 证据位置 |
|---|---|
| p119 tx_test 4 帧均成功入 QM 门铃 | `port/owrt-test/logs/p119-insmod-slice.txt:651-656`、`:690` |
| p119 4 帧计入 DROP_DISABLED_TX_FLOW | `port/owrt-test/logs/p119-insmod-slice.txt:1199-1201`（及后续恒 4） |
| p119 xrdpeek TX_FLOW 表全 0x40/无 valid | `port/owrt-test/logs/p119-xrdpeek-txflow.txt` |
| stock LAN port 创建使能 DS TX flow | `port/rdpa-core/rdpa/rdpa_port_ex.c:502-516` |
| TX flow 编号编码 | `port/rdpa-core/rdd/rdd_common.h:36-41,55-57`；`port/rdpa-core/rdd/rdd_defs.h:51` |
| TX flow 使能实现 | `port/rdpa-core/rdd/rdd_common.c:378-385`；多核写 `port/rdpa-core/rdd/rdd_platform.h:270-303` |
| 旧 CFE 批量使能（`#else`） | `port/rdpa-core/rdd/rdd_init.c:1032-1057` |
| probe 非 CFE、is_basic=0 | `port/xrdp/Makefile:19`；`port/rdpa-core/rdp_subsystem/data_path_init.c:2555`；`port/rdpa-core/rdd/rdd_init.c:987-997,1032-1049` |
| probe tx_setup 无 TX flow 使能 | `port/xrdp/xrdp_m3_probe_main.c:1679-1720`；调用点 `:6183-6188` |
| probe tx desc 使用 vport2/LAN | `port/xrdp/xrdp_m3_probe_main.c:1654-1666` |
| TX_FLOW 表项结构/表大小/地址 | `port/rdpa-core/rdd/rdd_data_structures_auto.h:4432-4466`；`rdd_data_structures_auto.c:2284-2303` |
| qos_table_ptr 初值 0x40 来源 | `port/rdpa-core/rdd/rdd_qos_mapper.c:49-74`；`rdd_qos_mapper.h:11-15`；`rdd_data_structures_auto.h:6079` |
| core2 RNR 内存基址 | `port/rdpa-core/rdp_subsystem/XRDP_RNR_MEM_AG.c:144-162` |
| 计数器 81 名称/含义 | `port/rdpa-core/rdd/rdd_data_structures_auto.h:8107`；`port/rdpa-core/rdp_subsystem/rdp_drv_shell.c:680`；`port/xrdp/xrdp_m3_probe_main.c:5629`；`port/rdpa-core/rdpa/rdpa_system_ex.h:124` |

## 7. 局限

- runner 固件（`runner_fw_*.o`）为二进制，仓库无对应 C 源码；TX flow 校验的具体固件指令位置未做反汇编级确认，结论基于表布局、唯一 C 写入点、stock/CFE 初始化差异及 p119 计数/实时表的强一致证据。
- p117/p118 已确认 8 帧能进入 q257 并离开 DQM，但由于当时尚未读 TX_FLOW 表，不能区分丢帧发生在哪个精确处理任务；p119 的 `various[81]=4` 与 xrdpeek `valid=0` 已将丢帧点定位到 TX flow 校验。
- 修复建议未在板验证；需由 lead/上游按现有 p119 流程重新构建探针并验证。
