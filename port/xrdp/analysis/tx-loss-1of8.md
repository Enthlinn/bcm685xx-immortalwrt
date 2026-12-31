# p132/p133 TX 1/8（及 0/8）根因离线审计（task-98，m7-tx-loss）

范围：只读离线分析 `port/xrdp/xrdp_m3_probe_main.c`、LPORT/XLMAC/BBH 驱动源码、既有 p117/p118/p132/p133 日志；未改源码/ko、未占板、未改日志。仅写本报告。

## 0. 结论先行

1. **首因（高置信）：`tx_test` 发生在 LPORT bring-up 引发的 PHY/SerDes/XLMAC 链路重协商窗口内，发送时板端到 host 的链路尚未稳定/未 up。** 8 帧全部通过 QM q257→DQM→DS TM→BBH TX（p132 `bbh_tx[1] ddrpd=8 ddrpkt=8`、p133 同为 8/8），但 p132 host pktmon 只在 **22:42:54.279** 抓到 1 帧（tx_test done≈22:42:50.2，迟到约 4.0s），且恰在 host 网卡 link-up 的 DAD/ARP probe（22:42:54.274，`tell 0.0.0.0`）后 5ms；其余 7 帧在链路 up 前被丢弃/未上线。p133 中 8 帧同样在 host link 恢复前发完，结果 0/8。
2. **次因/待确认：BBH_TX→XLMAC 在 link-down 窗口的丢弃/滞留行为（为何 p132 仅留 1 帧、p133 留 0 帧）** 尚未由寄存器级读数区分：可能 XLMAC TX FIFO 深度不足/溢出，或 XLMAC 在 link 有效前直接丢包；唯一帧具体来自“滞留后释放”还是“最后一帧恰好赶上 link-up”需 p137 补读 XLMAC TX FIFO/MIB 才能区分。
3. **已排除（本段不是根因）：** QM q257/group4/DS TM/BBH TX 配置错误、FPM buffer_number 覆盖/复用、XLMAC 500ms 帧间隔 IFG/backoff、QM/RNR credit、TX_FLOW 未使能（p117/p118 的旧问题在 p132/p133 已跨过：`bbh_tx[1] ddrpd=8`）。p132 唯一帧能上线，也证明描述符格式、FPM 拷贝、LPORT/XLMAC 基本 TX 配置可用。
4. **次要真实缺陷：** `xrdp_m3_tx_frame()` 成功路径没有 `drv_fpm_free_buffer()`，每帧泄漏一个 FPM buffer（8 帧泄漏 8 个）；本次不是丢 7 帧的原因，但长期/重复发送会耗尽 FPM，须在验证通过后补释放（仅释放一次，避免页面回收竞态）。

## 1. 关键时间轴与证据

### 1.1 p132（k618p131，params 见 `port/owrt-test/p132_run-console.txt:1`）

- `port/owrt-test/p132_run.py:56-61`：pktmon 先启动，`time.sleep(7.5)` 后于 **22:42:43** 发 insmod。
- `port/owrt-test/logs/p132-insmod-console.txt:11`：module loaded，guest t=349.961872。
- `port/owrt-test/logs/p132-insmod-console.txt:353`：LPORT bring-up done t=353.020398 rc=0（约 host 22:42:46.5）。
- `port/owrt-test/logs/p132-insmod-console.txt:376`：`tx_test start t=353.473051`（约 host 22:42:46.9）。
- `port/owrt-test/logs/p132-insmod-console.txt:387`：`tx_test done sent=8/8 total_tx=8 errors=0 t=357.085046`（约 host 22:42:50.2）；8 帧从 46.9 到 50.2 每 500ms 一帧。
- `port/owrt-test/logs/p132-cap-pktmon-utf8.txt:69-70`：22:42:50.273 host 仍能发出 ARP who-has 192.168.1.77。
- 同文件 `:79`：**22:42:51.773195700** host Tx ARP 被 kpktmon 丢弃，`DropReason Media Disconnected`、`DropLocation 0xE0001005`——host if20 已进入 link-down。
- 同文件 `:84-89`：**22:42:54.274232700 / 54.274266200** host 发出 `who-has 192.168.2.106 tell 0.0.0.0`、`who-has 192.168.1.100 tell 0.0.0.0`，这是 Windows 网卡 link-up 时的 gratuitous ARP/DAD probe，证明 host 链路到 **54.274** 才恢复。
- 同文件 `:94-95`：**22:42:54.279977500**（DAD 后 5.7ms）host Rx 抓到唯一板帧：`20-78-52-C9-7D-3C > FF:FF:FF:FF:FF:FF, ARP Request who-has 192.168.1.100 tell 192.168.1.77`，60B（payload 46B+18B 零填充）。
- 同文件 `:100-101`：22:42:54.280034500 host 发 ARP Reply；`:105+` 继续 host ARP。p132 汇总 `board_req_any=1, board_mac_any=2`（`port/owrt-test/logs/p132-summary.txt`）。
- 同文件 `:1` 捕获启动于 22:42:38.258，因此“抓到 1 帧”不是抓包开始太晚造成的遗漏；直到 54.279 才出现第一帧板帧。

**结论（p132）：** 8 帧提交窗口为 46.9~50.2，全部早于 host/板端链路恢复点 54.27；7 帧没有上线。唯一帧在 host link-up 后 5ms 出现，最合理解释是 8th（或某帧）被板端 TX 路径滞留到 link-up 或恰在 link-up 重试；不是 host pktmon 过滤漏抓（同一过滤能抓到该板 MAC 及 ARP）。

### 1.2 p133（cold boot，tcam_trap=0；`port/owrt-test/p133-run-console.txt:1`）

- `port/owrt-test/p133_run.py:58-63`：同样 pktmon 先起，7.5s 后于 **22:58:30** 发 insmod。
- `port/owrt-test/logs/p133-insmod-console.txt:13`：loaded t=392.059373。
- `:353-354`：LPORT done t=395.120258（约 host 22:58:33.1），stage3 complete t=395.129675。
- `:364`：`tx_test start t=395.310252`（约 host 22:58:33.3）。
- `:373`：`tx_test done sent=8/8 total_tx=8 errors=0 t=398.915019`（约 host 22:58:36.9）。
- `port/owrt-test/logs/p133-cap-pktmon-utf8.txt:84`：**22:58:39.231091500** host Tx ARP 被丢，`DropReason Media Disconnected`；host 链路在 8 帧发完后约 1.6~2.3s 进入 down 事件。
- 同文件 `:90-95`：**22:58:42.732797100** host 发出 `who-has 192.168.2.106 tell 0.0.0.0` / `who-has 192.168.1.100 tell 0.0.0.0`，host link-up DAD 在 tx_test done 后约 5.8s。
- `port/owrt-test/logs/p133-cap-report.txt:7`：`board_mac_any=0, board_req_any=0`；全程 0 帧板帧。
- `port/owrt-test/logs/p133-insmod-console.txt:419-420,653-658,678-683`：lport[1] `tx_pkt=42598 tx_byte=2738106` 在 tx_test 前后及后续多次读数完全不变（没有帧经过 XLMAC TX MIB）。
- `:684-760`：phy_scan 在 guest t=402.5~403.3（host≈22:58:40.5~41.3，晚于 txdone 398.9、早于 host DAD 42.73）读 port1 addr2 regs[1]=0x79ed（BMSR link bit2=1），说明板端 PHY 链路至少此时已声称 up；但 8 帧已在 398.9 发完，没有残留帧可出。

### 1.3 两次共同规律

- tx_test 都在 LPORT bring-up 完成后 **0.2~0.5s 内**启动（p132: 353.020→353.473；p133: 395.120→395.310），且 `phy_init=0、phy_poll=0、link_cfg=0`。
- host Media Disconnected 都发生在 tx_test done 后约 **1.6~1.7s**，host DAD/link-up 在 done 后约 **4~6s**；p132 唯一板帧正好在 DAD 后 5ms。
- 板端 LPORT bring-up 调 `lport_init_driver()`，其中 `lport_reinit_driver()`（SerDes/lane 复位）→ `xlmac_init()` → `qgphy_init()`（`port/drivers/lport/lport_drv.c:780-835`）会重置 LPORT/SerDes/PHY 链路状态；probe 没有等待 host 或板端 link 稳定就发 tx_test。

## 2. 各段丢点排查与证据

| 段/候选丢点 | 证据（文件:行） | 判定 |
|---|---|---|
| QM q257 入队 | p132 `p132-insmod-console.txt:423` doorbell `queue_num=257 cmd=1 done=1 error=0 raw@600=01010101`；8 帧 `sent=8/8 total_tx=8`（:387）；p133 `:413` 同 | 已通过 |
| DQM 消费 | p132 `:393` DQM `pushed=0x1d popped=0x19`（diag 时）；p117/118 对照 `popped+8`；p132 summary q257 8 帧被 pop | 已通过 |
| DS TM q161 | `xrdp_m3_tx_setup()` `main.c:1865-1905` 设 `qm_q=160+port=161`、`rdd_set_queue_enable(161,1)`、`rdd_basic_scheduler_cfg(ds,sched=1,{bbh_queue_index=1,dwrr=0})`、`rdd_basic_scheduler_queue_cfg(ds,sched=1,qm_queue=161,quantum=255)`；p132 `bbh_tx[1]` 已收 8 | 已通过（能到 BBH TX） |
| BBH_TX→XLMAC/PHY | p132 `:415-422` `bbh_tx[1] ddrpd=8 ddrpkt=8`、`pddrop=0 stsdrop=0 msgdrop=0 srampd=0 ddrpd=8`；p133 `:405-412` 同 8/8；p132 lport[1] `tx_pkt=42600` 在 `:430,664,689` 不变；唯一出线帧在 host DAD 后 5ms | **丢点所在段（高置信）** |
| FPM alloc/copy/bn 覆盖 | `main.c:1820-1863` 每帧 `drv_fpm_alloc_buffer(len,&bn)` 后立即 `drv_fpm_copy_from_host_buffer`，`bn` 随描述符提交；p132/133 `bbh_tx[1] ddrpd=8/ddrpkt=8` 说明 8 帧的数据都被 BBH 读到 | 不是主因；但成功路径未 `drv_fpm_free_buffer`，每帧泄漏 1 个 buffer（次要真实 bug） |
| XLMAC 帧间隔/backoff/50B 小帧 | `tx_gap_ms=500`，8 帧跨度 3.5s（p132 t=353.473~357.085），远大于 IFG；q161 无拥塞/backlog | 排除 |
| QM/RNR credit | `bbh_tx[1] ddrpd=8` 证明 8 帧已被 BBH TX 消费；p117 的 credit/TX_FLOW 问题已不在 | 排除 |
| host pktmon 过滤漏抓 | p132 过滤 `comp=460` 能抓到 host 自己的 42B ARP（`:4-78`）、板 MAC 60B 帧（`:94`）与 host Reply（`:100`）；`board_req_any=1` | 排除（非过滤假阴性） |
| TX 描述符/队列字段错误 | 同一套 `tx_setup/desc` 在 p132 出了一帧；p132/133 bbh_tx[1] 8/8；p117/p118 对照为 TX_FLOW 问题 | 排除 |

### 2.1 为什么 p132 是 1/8、p133 是 0/8

- 8 帧提交时 vport 已 enable 且 lport tx_en=1（`mac_drv_lport.c:56-67` → `lport_set_port_rxtx_enable` `:983-995`），但 XLMAC/SerDes 链路在 LPORT init 后尚在重协商；帧到达 BBH TX 后，在 XLMAC 侧因 link-down/未就绪被丢弃。
- p132 有一帧在 host link-up（54.274）后 5.7ms 出现，说明存在少量滞留/重试/最后一帧赶上的可能；p133 8 帧全部在 host DAD 前更久（done 36.9 vs DAD 42.73）发完，滞留缓冲为空或也被清掉，故 0 帧。**具体 XLMAC TX FIFO 深度/清空条件未在现有日志中读出，列为 p137 读点。**
- p133 的 `phy_scan` 在 40.5s 左右已经读到 link=1，而 host DAD 在 42.73：说明板端 PHY 链路恢复本身也晚于 tx_test done，且 host 协议栈就绪更晚；不能以“host 之前能发 ARP”推断板端 TX 已可用，host 自身 ARP 在 board link 未就绪时只是单向进入线缆。

## 3. p117/p118/p132/p133 对照

| 实验 | tx_test | QM/DS/BBH 结果 | 链路/抓包 | 结论 |
|---|---|---|---|---|
| p117/p118（旧） | sent=8/8 | q257 total_valid=0、DQM popped+8，但 `bbh_tx[0..7]` 全 0；`TX_FLOW[258] VALID=0`（见 `tx-ds-audit.md`、`tx-path-audit.md`） | link=0，host 无板帧 | 丢在 TX_FLOW 校验，未到 BBH；与 p132 不同 |
| p132（本任务） | sent=8/8（353.47~357.09） | `bbh_tx[1] ddrpd=8 ddrpkt=8`；q257 已清空；lport tx_pkt 未增 | host Media Disconnected 51.77 → DAD 54.274 → 唯一板帧 54.279 | 已到 BBH，丢在 link 恢复前的 XLMAC/PHY 段 |
| p133（本任务） | sent=8/8（395.31~398.92） | `bbh_tx[1] ddrpd=8 ddrpkt=8`；lport tx_pkt 42598 不变 | host Media Disconnected 39.23 → DAD 42.733 → 板帧 0 | 同 p132，全部丢在 link 恢复前 |

`xrdp_m3_tx_frame()` 当前泄漏点：`port/xrdp/xrdp_m3_probe_main.c:1830-1836` alloc、`:1837` copy、`:1839-1852` 构造+doorbell，成功返回 `:1862` 前无 `drv_fpm_free_buffer(len, fpm_bn)`；仅错误路径 `:1854` 释放。8 帧 → 泄漏 8 个 FPM buffer。

## 4. p137 最小验证设计（不改稳定路径；只读/单变量）

### 4.1 单变量实验：`tx_delay_ms`（默认 0）

在 `port/xrdp/xrdp_m3_probe_main.c` 增加 int module_param `tx_delay_ms`（0..30000，默认 0），在 `xrdp_m3_tx_send_test()` 调用前加 `if (tx_delay_ms > 0) msleep(tx_delay_ms);`（`main.c:7576` 附近），其余代码/参数不变。

- **p137-A（对照）**：沿用 p132 全部参数，`tx_delay_ms=0`，预期复现 `sent=8/8`、host 仍只 1/8 或 0/8。
- **p137-B（单变量）**：其余参数与 p132 完全一致（`stage=3 enable_writes=1 lport_ports=0xf rx_budget=16 dump_limit=16 max_pkts=64 diag=1 recycle_rings=1 feed_entries=16384 ring34=1 clk_gate_off=1 ic_timeout_us=500 ic_max_pkt=32 diag_ms=2000 tx_port=1 tx_test=8 tx_gap_ms=500 tx_auto_reply=1 board_ip=192.168.1.77 host_ip=192.168.1.100 src_mac=20:78:52:c9:7d:3c def_flow=1 def_flow_action=2 link_cfg=0 tcam_trap=2 tcam_post_lport=1 context_cfg=1 phy_init=0 phy_poll=0 cpu_redirect_mode=0`），仅加 `tx_delay_ms=12000`（≥ 观测到的 host/board link-up 最晚时间；p132 从 load 到 DAD 约 11.3s、p133 约 12.7s，延迟 12s 留足余量）。
- **判定标准**：若 p137-B host pktmon 抓到 8 帧板 MAC ARP Request（间隔约 500ms、60B）、host 逐帧回 Reply、lport[1] tx_pkt 前后 +8，则首因（link-up 前发送）实证成立；若延迟 12s 后仍 ≤1/8，则查 XLMAC TX FIFO/端口配置，不再归因时序。
- **抓包窗口**：`p130_capture.ps1` 至少覆盖 insmod 前 10s 到 tx_test done 后 15s；日志单独记录 host 出现 `tell 0.0.0.0`（link-up DAD）的绝对时刻，与 guest tx_test start/done 对齐。

### 4.2 p137 上板只读诊断读点（不改数据面）

1. **链路状态（tx_test 前/后各采一次）**：`lport_get_port_link_status(tx_port,&up)`（`lport_drv.c:1361-1375`，读 `qegphy_status.recovered_clk_lock & (1<<port)`）与 PHY addr=port+1 的 MII BMSR bit2（p133 现有 phy_scan）；避免只在 txdone 后单点读。
2. **LPORT XLMAC 控制/发送配置**：`ag_drv_lport_xlmac_ctrl_get(1,&ctrl)` 打印 `rx_en/tx_en`（确认 mac_dev_enable 后 tx_en=1）；`ag_drv_lport_xlmac_tx_ctrl_get(1,&tx_ctrl)` 打印 `pad_en`、`crc_mode`、`tx_threshold`、`average_ipg`（`xlmac_init` 设为 pad_en=1、CRC_PERPKT，`lport_drv.c:253-258`）；`lport_get_port_link_status` 前后对比。
3. **XLMAC TX MIB delta**：tx_test 前、done 后 +1s、link-up 后 +1s 分别采集 `lport[1] tx_pkt/tx_byte/tx_err/tx_fcs/tx_fifo/tx_drop`（现有 `xrdp_m3_diag_lport_stats` `main.c:4063-4105`）。若延迟到 link-up 后仍 `tx_pkt` 不增，则包未过 XLMAC MAC；若 `tx_pkt` 增但 host 无边，则问题在 PHY/SerDes/LPORT mux，不在 XLMAC。
4. **BBH TX 计数器**：沿用 `bbh_tx[0..7]` 全部字段（`ddrpd/ddrpkt/pddrop/stscnt/stsdrop/msgcnt/msgdrop/srampkt/flshpkts`），确认 link-down 前后 `ddrpd=8` 而 `srampkt/flshpkts` 变化；必要时在 `tx_test` 前后读 BBH TX 队列状态。
5. **QM q257/q161 的 PDFIFO/UPDATE_FIFO 与 DQM**：`q257` 旧 diag 只读 total_valid/ctx；补读 PDFIFO wr/rd、DQM pushed/popped、q161 DS 调度器回读（参照 `tx-qm-group4.md:114-128` 与 `tx-ds-audit.md`）。本任务已由 `bbh_tx[1] ddrpd=8` 证明不卡此处，补读仅用于回归确认。
6. **FPM 泄漏回归**：若改 `tx_frame`，在成功路径最后 `drv_fpm_free_buffer(len, fpm_bn)` 前确认 BBH 已取走数据（当前 `drx_qm_cpu_tx` 只是把描述符送 QM，异步 BBH 读取；不能安全直接 free，需等 BBH TX 完成/回收信号），故本次不把“直接加 free”作为 p137 改动，只列为后续设计项。

## 5. 次要问题清单

- **FPM leak**：`main.c:1820-1863` 成功不 free；每帧 1 buffer，p132/p133 各泄漏 8 个。属于真实 bug，非本次 1/8 首因；修复需引入 TX 完成回收/引用计数，不能简单在 `drv_qm_cpu_tx` 返回后立即 free。
- **q257 diag 不完整**：现有 `xrdp_m3_diag_tx_path` 未打印 q257 PDFIFO/UPDATE_FIFO 指针与 image_2 t0/t3 上下文（p117 遗留），p132/p133 靠 `bbh_tx[1] ddrpd=8` 间接证明TX路径到底，后续可补齐。
- **p132/p133 日志时间对齐**：脚本仅记录 host `sending insmod` 秒级与 guest monotonic t，且 `tx_test done seen after 7.5s` 是轮询时刻；本报告对 host 墙钟采用 pktmon 原始时间戳（54.279/54.274 等）与 guest t 的锚点推算（~0.3-0.5s 对齐误差），不影响“帧在 link-up 前数秒发完”的结论。

## 6. 证据索引（关键文件）

- probe 源码：`port/xrdp/xrdp_m3_probe_main.c:1820-1863`（tx_frame）、`:2050-2081`（tx_send_test）、`:1865-1905`（tx_setup）、`:3820-4060`（lport bringup/link_cfg/mtu/enable）、`:7519-7577`（stage3 顺序）。
- LPORT/XLMAC：`port/drivers/lport/lport_drv.c:220-299`（xlmac_init）、`:780-835`（lport_init_driver）、`:970-995`（rxtx enable）、`:1361-1385`（link status）；`port/drivers/phys/mac_drv_lport.c:56-67,342-406`。
- p132 日志：`port/owrt-test/logs/p132-insmod-console.txt:11,353,376,387,415-426,429-430,661-668`；`p132-cap-pktmon-utf8.txt:69,79,84-101`；`p132-summary.txt`；`port/owrt-test/p132_run.py:56-61`。
- p133 日志：`port/owrt-test/logs/p133-insmod-console.txt:13,353-354,364,373,405-413,419-420,653-658,678-760`；`p133-cap-pktmon-utf8.txt:84,90-95`；`p133-cap-report.txt:7`；`port/owrt-test/p133_run.py:58-63`。
- 旧对照：`port/xrdp/analysis/tx-ds-audit.md`、`tx-path-audit.md`、`tx-qm-group4.md`（p117/p118 TX_FLOW/BBH 全 0）；`tx-analysis.md`（RX/LPORT/BBH 初始化）。

## 7. FPM buffer 回收时机与 p137 TX 8/8 验收判据（task-104）

> 行号说明：本章按当前工作树复核。当前 `xrdp_m3_tx_frame` 为 `port/xrdp/xrdp_m3_probe_main.c:1826-1869`，`xrdp_m3_tx_setup` 为 `:1871-1927`，`xrdp_m3_tx_send_test` 为 `:2056-2088`，stage3 调用为 `:7582-7588`；较原 §3/§4 的旧行号后移 6~11 行。当前工作树已有 `tx_delay_ms`（`:222-224`、`:7582-7588`），本章仅记录现状，未改 probe 源码。

### 7.1 tx_frame/tx_test 路径与 FPM 生命周期复核

1. `xrdp_m3_tx_send_test()`（`main.c:2056-2088`）每次构造 60B 广播 ARP（`:2061-2072`），对 `i=0..tx_test-1` 调 `xrdp_m3_tx_frame(frame, sizeof(frame))`（`:2079`），帧间隔 `msleep(tx_gap_ms)`（`:2082-2083`）；p132/p133 的 `sent=8/8 errors=0` 表示 8 次 `tx_frame` 返回 0，但不代表已上线。
2. 单帧 `xrdp_m3_tx_frame()`（`main.c:1826-1869`）：
   - `drv_fpm_alloc_buffer(len, &fpm_bn)`（`:1836`；实现 `port/xrdp/gen-src/rdp_subsystem/rdp_drv_fpm.c:93-139`）：从 FPM 池取一个 token，`fpm_bn` 低 16 位为 token index，高 16 位携带 pool/ddr 信息；alloc 失败 `:1837-1842` 使 `tx.errors++` 并返回 `-ENOMEM`。
   - `drv_fpm_copy_from_host_buffer((void *)frame, fpm_bn & 0xffff, len, 0)`（`:1843`；实现 `rdp_drv_fpm.c:172-189`）：把 60B 从 host 拷入 FPM 对应 token 的 virtual 地址，末尾做 cache flush。
   - 清零描述符后填 `first_level_q=tx.qm_q`、`packet_length=len`、`buffer_number_0_or_abs_0=fpm_bn & 0x3ffff`、`payload_offset=0`、`lan=1`、`wan_flow_source_port=tx.port+1`、`do_not_recycle=0`、`color=0`、`abs=0`、`valid=1`（`:1845-1856`）。
   - 门铃 `drv_qm_cpu_tx((uint32_t *)&desc, QM_QUEUE_CPU_TX_EGRESS /*257*/, 0, 0)`（`:1858`；实现 `port/xrdp/gen-src/rdp_subsystem/rdp_drv_qm.h:240-298`）。该函数通过 AG 写 QM indirect doorbell，返回 0 只表示门铃/寄存器写被接受，**不是** BBH/DS 已消费的完成信号。
   - 仅门铃失败路径调用 `drv_fpm_free_buffer(len, fpm_bn)`（`:1859-1864`）；成功路径直接 `tx.sent++ ; return 0`（`:1866-1868`），无软件 free。
3. **FPM 的真正消费/回收时机在门铃之后**：QM q257 入队 → DQM priority queue 弹出 → DS TM q161 调度到 BBH_TX → BBH 读取描述符所指的 FPM 数据并送 XLMAC。p132 `bbh_tx[1] ddrpd=8 ddrpkt=8`（`port/owrt-test/logs/p132-insmod-console.txt:415-422`）与 p133 同字段 8/8（`p133-insmod-console.txt:405-412`）证明 8 个描述符已到 BBH TX 并被消费；因此 `tx_test done` 时 buffer 很可能仍处于 BBH/DS 异步偏程中，不能在 `drv_qm_cpu_tx` 返回后立即释放。

**do_not_recycle 语义与 stock/CFE 对照（证据）**

- `desc.do_not_recycle=0`（`main.c:1853`）：允许硬件在完成读取/发送后回收该 FPM buffer。当前 probe 的 `abs=0` 且使用 FPM token，正对应这一路径。
- stock `rdpa_cpu_send_pbuf()`（`port/rdpa-core/rdpa/rdpa_cpu_ex.c:1476-1657`）描述符先零初始化（`:1480`，故 `do_not_recycle=0`），成功路径无 `cpu_tx_free_buffer`，仅在 `rdd_rc` 失败时调用（`:1642-1651`）；`cpu_tx_free_buffer()`（`:708-717`）对 `!pbuf->abs_flag` 才调用 `drv_fpm_free_buffer(pbuf->length, pbuf->fpm_bn)`。即 **stock 的 FPM 成功路径同样不软件 free**。
- stock `rdpa_cpu_send_raw()`（`rdpa_cpu_ex.c:1666-1694`）先检查 FPM 水位（`:1677-1680`），置 `pbuf.abs_flag=0`（`:1685`）、alloc FPM（`:1688`）、copy（`:1692`），再 `rdpa_cpu_send_pbuf`（`:1693`）；成功也不 free。probe 的路径与之等价，只是缺少该 xon/xoff 水位检查（8 帧场景非主因，但池紧张时应补/记录）。
- 描述符构造 `rdd_cpu_tx_set_packet_descriptor()`（`port/rdpa-core/rdd/rdd_cpu_tx.h:84-118`）：`abs=pbuf->abs_flag`、`packet_length`、`valid=1`、`agg_pd=0`、`target_mem_0=0`；非 abs 时写 `payload_offset=pbuf->offset`、`buffer_number_0=pbuf->fpm_bn`，且不显式清 `do_not_recycle`，沿用零初始化 0。stock 与 probe 同为“FPM + 0”。
- CFE 对照 `vendor/broadcom-sdk/rdp/firmware/cpu/xrdp/rdd_cpu_tx_ring.c:151` 明确 `RDD_CPU_TX_DESCRIPTOR_DO_NOT_RECYCLE_WRITE(1, tx_pd)`，其使用 host ring 自持缓冲 + `ABS=1`（`:108-165`），需 host 自己回收，故置 1。这反证 0=由硬件回收，1=禁止硬件回收/由 host 负责。
- 仅 abs 路径有 host 侧 recycle 环：`port/rdpa-core/rdd/rdd_init.c:757-765` 与 `port/rdpa-core/rdp_subsystem/data_path_init.c:2276-2288` 配置 image_2 thread14 的 TX_ABS_RECYCLE（`QM_QUEUE_TX_ABS_RECYCLE=269`），`port/xrdp/gen-src/rdp_subsystem/rdp_cpu_ring.c:975-1080` 只处理 abs sysb。该回收环不能当作 FPM 的软件回收路径；stock FPM 成功路径没有对应的 host free。
- FPM AG 文档（`port/xrdp/gen-src/rdp_subsystem/xrdp_drv_fpm_ag.h:62-112,251-267,497-529`）只描述 pool/token、aging/recycle timer 与 token recovery；**TX 后具体由哪个硬件模块在何时回收 FPM token 未在 GPL host 代码中给出**。因此本报告的“硬件自动回收”依据是 `do_not_recycle=0` 字段语义与 stock/CFE 的成功路径行为，具体回收时刻需上板 FPM 计数验证。

**对原 §0.4 / §5 的修正**

- 原句“每帧泄漏一个 FPM buffer / 8 帧泄漏 8 个”**不能仅凭成功路径没有软件 free 判定**。准确结论是：成功路径无软件 free 与 stock 一致；`do_not_recycle=0` 时由硬件回收（具体时刻未在 host 源码中）。若硬件未回收、或帧在硬件回收前被丢弃/出错，才可能残留 token。8 帧的 8 个 token 相对整池很小，且 `errors=0` 说明 8 次 alloc 均成功，**不是本次丢帧的原因**；但仍应在 p137 记录 FPM 可用 token 变化以验证回收。
- 安全释放原则：
  1. 当前 probe 应保持 `do_not_recycle=0` 且成功路径不 free；不能为“修泄漏”在 doorbell 返回后直接 `drv_fpm_free_buffer()`。
  2. 若改成 `do_not_recycle=1`（或未来需要显式释放），必须等硬件不再读取该 FPM buffer 的完成信号后再 free；现有 probe 没有 FPM 完成/回收通知，也没有可用的 FPM recycle ring（`QM_QUEUE_TX_ABS_RECYCLE` 仅 abs sysb），因此不建议在 p137 顺手改 `do_not_recycle` 或加立即 free。
  3. 错误路径（alloc 失败、doorbell rc!=0）可按当前逻辑处理；若门铃写失败但 QM 可能已部分接收，需避免双释放——p137 只读验证阶段不改此路径。

### 7.2 p137 板测判据（tx_delay_ms=12000，host link-up 后发送）

**实验参数与前提**：其余参数沿用 p132（`stage=3 enable_writes=1 lport_ports=0xf rx_budget=16 diag=1 recycle_rings=1 feed_entries=16384 ring34=1 clk_gate_off=1 tx_port=1 tx_test=8 tx_gap_ms=500 tx_auto_reply=1 board_ip=192.168.1.77 host_ip=192.168.1.100 src_mac=20:78:52:c9:7d:3c def_flow=1 def_flow_action=2 link_cfg=0 tcam_trap=2 tcam_post_lport=1 context_cfg=1 phy_init=0 phy_poll=0 cpu_redirect_mode=0`），只增加 `tx_delay_ms=12000`。抓包窗口至少覆盖 insmod 前 10s 至 `tx_test done` 后 15s。

**host 何时才算 link up（验收门）**

- 以 host pktmon 中 `Media Disconnected` 之后出现的 link-up 事件为门：Windows 网卡 link-up 的 gratuitous ARP/DAD，即 `who-has 192.168.1.100 tell 0.0.0.0`（或 `who-has 192.168.2.106 tell 0.0.0.0`）；等价地可用 host `if20 Up`/link-up 日志时间。p132 参考为 22:42:54.274，p133 为 22:58:42.732。
- 记录该事件的第一时间戳 `T_up`，并与 guest 日志的 `tx_test start`/`done` 对齐（两者时钟仅有亚秒级误差；p137 以 host 抓包时间戳为准，guest console 做辅助）。
- **有效实验条件**：`T_txstart > T_up`（建议至少晚 1s；理论上 12s 延迟应满足）。若 `T_up` 仍晚于 `tx_test done`，则该次不能用于“link up 后发 8 帧仍丢”的结论，应增大 `tx_delay_ms`（模块允许上限 60000，见 `main.c:222-224,7947-7950`）重跑。

**帧匹配与通过判据**

- 板帧过滤：`src_mac = 20:78:52:c9:7d:3c`（p132 原始抓包为 `20-78-52-C9-7D-3C`），EtherType ARP、ARP Request、`who-has 192.168.1.100 tell 192.168.1.77`；必须保留 60B 填充帧，避免只匹配 42B 裸 ARP 的过滤。
- host 回包：host 发往 `20:78:52:c9:7d:3c` 的 ARP Reply（sender 192.168.1.100、target 192.168.1.77）；与板帧逐帧对应（500ms 间隔）。
- **通过（8/8）**：`T_up` 后抓到 **8 个板 ARP Request**（60B，约每 500ms 一帧）+ **8 个 host ARP Reply**；对应 `bbh_tx[1] ddrpd=8 ddrpkt=8`、`pddrop/stsdrop/msgdrop=0`、`lport[1] tx_pkt` 相对 tx_test 前 +8；无重复/重试；packet capture 与 guest 日志均齐全。
- 若抓到 k/8 板帧或 0/8，先确认 `T_up` 已早于 txstart、host pktmon 未因过滤/开始时间漏抓，再按 7.3 差分表读数。若板帧 8/8 但 host Reply 不足 8，问题在 host 应答侧而非板 TX（记录为另一类）。

### 7.3 若仍少于 8 帧：按 QM / DS / BBH / XLMAC / FPM 的差分排查表

以下均为只读计数（tx_test 前、done 后、以及 link-up 后各采一次，避免单点时序误判）。

| 观测（是否抓到板帧） | 优先读点/计数器 | 期望/通过值 | 判读与下一步 |
|---|---|---|---|
| host 已 link-up（`T_up<T_txstart`）但 0/8 | 先看 probe `tx.sent/errors` 与 `bbh_tx[1] ddrpd/ddrpkt` | `sent=8 errors=0`；`ddrpd=8 ddrpkt=8` | 若已到 BBH，按 XLMAC/link 方向；若 `ddrpd=0`，按 QM/DS 方向（下两行） |
| 板帧 <8 且 BBH 未收到 | **QM q257**：q257 入队/PDFIFO/UPDATE_FIFO 计数、DQM `pushed/popped`；**RNR group4/image_2 CPU_TX_EGRESS** wake 计数；`qm_q=160+port=161` 与 `rdd_set_queue_enable(161,1)` 状态 | q257 接受 8 次、DQM pop 8、RNR1 wake 有增量；q161 enabled | QM 0→检查 doorbell/desc（`first_level_q=257`、valid、fpm_bn、abs=0）及 RNR 配置；QM 8 但 DS/BBH 0→检查 q161 DS TM 使能、basic scheduler `qm_queue_index=161` 与 `bbh_queue_index=1`、BBH 通道映射 |
| BBH 收到 8 但无输出 | **BBH TX**：`bbh_tx[1] ddrpd/ddrpkt`、`pddrop/stsdrop/msgdrop/srampd`、`flshpkts/srampkt/msgcnt` | `ddrpd=8`，各 drop=0，flshpkts/srampkt 有对应增量 | `ddrpd=8` 但 drop>0→BBH 丢包（查 drop reason/端口映射）；drop=0 且 lport tx 计数不增→BBH→XLMAC 映射/使能问题（BBH_TX port0 与 XLMAC0/1、BB_ID_XLMAC1_0_RGMII、tx_en/tx_ctrl） |
| BBH 已转发 8 但 host 0/8 | **XLMAC TX**：`lport[1] tx_pkt/tx_byte/tx_err/tx_fcs/tx_fifo/tx_drop`；link 状态（BMSR bit2、`xlmac_ctrl.tx_en`、`xlmac_tx_ctrl.pad_en/crc_mode`、`tx_max_size`）；PHY/SerDes | `tx_pkt` +8（或至少非 0 增量），无 err；link up | `tx_pkt` 不增→XLMAC 前/入口未转发或 tx 被阻塞（查 tx_en/tx_ctrl/link）；`tx_pkt` +8 但 host 0→PHY/SerDes/LPORT mux/线缆或抓包过滤；需同时核对 host 唯一能抓到的帧的链路一致性 |
| 需判断是否 FPM 耗尽/回收异常 | **FPM**：`ag_drv_fpm_pool_stat_get()` 的 `num_of_tokens_available`、overflow/underflow、pool_full；token recovery/recycle 中断状态（`xrdp_drv_fpm_ag.h:62-112,251-267,497-529`） | tx_test 前可 alloc；8 次 alloc 成功（当前 `errors=0`）；可用 token 不应在 8 帧后持续只降不升 | alloc 失败/`pool_full`→池耗尽（查是否有残留/他处占用）；available 降 8 后长期不恢复且硬件未回收→需确认 FPM 回收机制；出现 overflow/underflow 或非法 free→检查是否误加 `drv_fpm_free_buffer`/双释放。**8 帧本身不足以耗尽大池，不得把丢帧首因归为 FPM 泄漏** |
| 8 帧都到线但帧数/时序不符 | 抓包时间轴与 `tx_gap_ms=500`、`lport tx_pkt` | 8 帧约 3.5s 发完；end 后无残留 | 对照 T_up 与 txstart；若发得比 T_up 早，实验门无效；若全在 T_up 后仍少，查 XLMAC TX FIFO/丢包计数器 |

**p137 最小只读诊断清单（不改数据面/驱动）**

- host 侧：`pktmon` 记录 `Media Disconnected`、DAD/`if20 Up`、板 MAC 60B ARP Request、host ARP Reply；保存原始 pcap 和过滤统计（含 60B）。若现有过滤只看 42B，允许漏板帧，必须用 60B/任意长度匹配复核。
- guest 侧：`tx_test start/done`、`tx.sent/errors`、QM q257 入队/PDFIFO、DQM `pushed/popped`、DS q161、`bbh_tx[1]` 全字段、`lport[1]` tx 计数、link/PHY 状态、FPM pool stat；前/后各一份。
- 结论判定顺序：先 `T_up < T_txstart`（否则实验无效）→ 再按 QM→DS→BBH→XLMAC→FPM 从上游到下游定位首个零增量点；FPM 仅作资源/回收验证，不作首因假设。

## 8. p140 最终闭环结论（task-117，m7-tx-final）

**结论：p132 的 1/8 不是 TX 驱动缺陷，而是 `tx_test` 早于 host/PHY link-up；p140 在 `tx_delay_ms=10000` 下延后到 host link-up 之后发送，`tx_test` 8/8 与 auto-reply 全部上线，共 12/12 帧被 BBH TX 消费并出线。**

### 8.1 p140 实测结果

- **参数与时序**：`port/owrt-test/logs/p140-run-console.txt:1` 为 `TX_TEST=8 tx_delay=10000 HOLD_MS=46000`；`p140-insmod-console.txt:15` 参数含 `tx_delay_ms=10000 tx_auto_reply=1`。guest t=422.706 打印 `tx_delay: sleeping 10000 ms before tx_test (8 frames)`（`p140-insmod-console.txt:514`），tx_test start t=433.175（`p140-summary.txt:43`），done t=433.975 `sent=8/8 total_tx=12 errors=0`（`p140-insmod-console.txt:595`）。
- **host link-up 先于发送**：`p140-cap-pktmon-utf8.txt:54` 于 15:42:54.978 出现 `DropReason Media Disconnected`；`:69-70` 于 15:42:58.479 出现 host DAD `who-has 192.168.1.100 tell 0.0.0.0`（host link-up）。tx_test 延后至 t=433.175（约 host 15:43:04 之后），满足 §7.2 的 `T_up < T_txstart` 验收门。
- **host pktmon 汇总**（`p140-cap-report.txt:14`）：`host_req_to_board=35 board_reply_to_host=2 host_reply_to_board=8 host_icmp_req=10 board_icmp_reply=2 board_mac_any=30 alt_mac_any=0 board_req_any=8`。
  - board ARP Reply：`p140-cap-pktmon-utf8.txt:85,135`，`20-78-52-C9-7D-3C > 00-E0-1A-5C-24-A6, ARP Reply 192.168.1.77 is-at 20-78-52-C9-7D-3C`（2 帧）。
  - board ICMP echo reply：`p140-cap-pktmon-utf8.txt:98,148`，`192.168.1.77 > 192.168.1.100: ICMP echo reply`（seq 34888/34889，2 帧）。
  - board ARP Request：`p140-cap-pktmon-utf8.txt:225,243,254,265,283,294,305,316`，均 `20-78-52-C9-7D-3C > FF:FF:FF:FF:FF:FF, ARP Request who-has 192.168.1.100 tell 192.168.1.77`（60B，8 帧）；逐帧对应 host Reply `:238,249,260,271,289,300,311,322`（`host_reply_to_board=8`，8/8）。
- **数据面计数闭合**：`p140-insmod-console.txt:624` `DIAG tx_test bbh_tx[1] ... ddrpd=12 ddrpkt=12 pddrop=0 stsdrop=0 msgcnt=0 msgdrop=0 lenerr=0`；`:601` DQM `pushed=0000015b(347) popped=347 queued=0 tokens=292`；`p140-summary.txt:43-44` 确认为 8 tx_test + 2 ARP reply + 2 ICMP reply = 12 帧通过 BBH TX。
- **FPM 8 帧未释放不阻塞本结果**：`xrdp_m3_tx_frame` 仍按 §7.1 成功不调用 `drv_fpm_free_buffer`，但 p140 `errors=0`（`:595`）、DQM `queued=0`（`:601`）、`bbh_tx[1] ddrpd=12 ddrpkt=12`（`:624`），且 FPM 可用 token 读数 `tokens=292`（`:601`；pre-enable 为 288，见 `:185`），未出现 FPM 耗尽/丢帧。`do_not_recycle=0` 使 FPM buffer 可由硬件回收；保持“门铃返回后不立即 free”，p137/p140 的 8 帧不释放不构成收官阻塞，长跑/高包率再按 §7.3 监控 FPM pool。

### 8.2 前文结论定稿

- **首因确认**：p132 1/8、p133 0/8 的根因是 `tx_test` 在 LPORT bring-up 后 link 重协商窗口内发送（原 §0.1、§1、§2；p132 唯一帧在 host link-up 后约 5ms 出现）。p140 将发送延后 10s 后 `tx_test` 8/8 出线、host 8/8 应答，证明 TX 描述符/QM/DS/BBH/XLMAC 路径本身无缺陷。
- **次要项收口**：§0.2 的“BBH_TX→XLMAC 在 link-down 窗口不计入上线”只是链路未就绪现象，link-up 后不再发生，无需改 BBH/XLMAC 配置；§0.4/§5 的 FPM 泄漏表述以 §7.1 为准（成功路径无软件 free 与 stock 一致；p140 实测未耗尽，不作为收官阻塞项）。
- **范围说明**：p140 同时包含 UBUS decode window 恢复等 RX 修复（`p140-summary.txt:67`）；本章对 TX 的定稿结论是：在 host link-up 后发送时，TX 8/8 tx_test + 4 auto-reply 合计 12/12 全部上线，p132 的 1/8 属于发送时序问题。

