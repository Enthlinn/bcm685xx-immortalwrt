# M8 板测 B1 参数矩阵结果（A1/A4/A2/A3/A5/A6，p142–p147；追加 A4b/A4c/A2b/C1-param，p148–p151；DP2 回归/PH2，p152–p153；P1/P2/P3 WAN/p191 索引见 §4/§8.6）

- 执行者：board-b1（唯一板锁持有者）
- 时间：2026-12-26 17:53–18:27（Asia/Shanghai）
- 工作目录：`/home/enthlinn/BGW320`
- 对象：M8-DP1 参数矩阵 B1，复用已冻结的 p140 ELF/DTB，零改码、零重建、零 eMMC 写入
- 结论一句话：六轮冷启全部完成；**A1/A4/A2 成立**（trap 不依赖 TCAM/def_flow，原因 16 来自 vport SA-miss，ring34=0 时 ring0/q256 映射可用）；**A3/A5 去掉 `max_pkts=64` 后可长期收包、300+ 帧压力下 TX 100/100 无丢弃**；**A6 的 PHY 固定 30 次轮询内 link=0、未观察到 `link=1 speed=1000 duplex=2` 成功日志**（但稍后 raw `phy_scan` 见 link=1，链路可通，需 WP8 复核轮询时序）。
- 追加验证（board-b1，18:32–19:13）：p148–p151 见 §3.7–§3.10；A4b 成立（SA/DA miss 全 FORWARD 无 CPU trap）；A4c/D7 交付 CPU 成立但走 q256 而非 q268；A2b ring0 低速率长时 448 包无溢出（>64 突发未测）；C1-param `feed_entries=2048` 未消除 `various[6]` 且 `filled/calls` 低（43/5735），无 gbpm 行。
- DP2/PH2 追加（board-b1，19:15–19:29）：p152 DP2 新 ELF 回归通过（ring0/3=64、RX#32 reason=16、auto-reply 4、TX 8/8 与 p140 一致）；新 feed 计数证实 `full/short=1338` 是 ring-full `-18` 语义而非 GBPM 耗尽（`nomem=0 other=0 buff_err=0 gbpm_avail=30556/32768`），`filled=169` 为实际新填数，create 即预填 2047/2048；p153 PH2 异步 PHY 成功：`lport_ports=0x2` 仅起 port1，30 次固定 poll 全 link=0 后 async watcher 0.63 s 内 `Link Up`，`LINKCFG done rc=0 speed=1000 duplex=full pause rx=1 tx=1 xlmac_rx_max_size=1522`，数据面正常且 port0 未动。

## 0. 冻结产物与零 eMMC 断言

每轮均复制同一对产物（sha256 一致）：

| 产物 | sha256 | 大小 |
|---|---|---|
| `k618p14{2..7}.elf` = `port/owrt-test/k618p140.elf` | `e7ff4c9101fbfb59fd3f7bf6bdac484f9e69b9b3f8fef0ceb15eb2ca98be16d2` | 43,425,800 |
| `k618p14{2..7}.dtb` = `port/owrt-test/k618p140.dtb` | `621fdcc94c82684f4c4a5bf59a97e72b30a73cd6d732ca8e8219a3e54f63cf15` | 7,665 |

- 六轮冷启均由 `port/owrt-test/p125_boot.py TAG=p14N` 完成：HA off 12 s → on → CFE `set_port 1` → `ldt 192.168.1.100:k618p14N.dtb` → `r 192.168.1.100:k618p14N.elf`；每轮 `booted True panic False`。
- 六轮串口日志（`logs/board-p142.log` … `board-p147.log`）均核对：`mmcblk=0`、`EXT4=0`、`root=/dev/mmcblk=0`；串口 `uname -r` = `6.18.69`；`/proc/cmdline` = `root= rootwait console=ttyS0,115200 earlycon ignore_loglevel panic=10 clk_ignore_unused pd_ignore_unused`；`/proc/mounts` 无 `mmcblk`。模块加载行均打印 `m3-2026-12-26-p140 loaded (kernel 6.18.69, gcc 15.3.0)`（同一冻结二进制）。
- 仅新增 runner 脚本 `port/owrt-test/p142_run.py` … `p147_run.py` 与辅助脚本 `postcheck.py`、`ser_cmd.py`；未修改内核/模块源码、未重建、未 rmmod、未写 `/data` 或 eMMC、未碰 `if18`、未并行占板。
- 每轮 postcheck 后均执行 HA off + 12 s 等待。p142–p144 off 后 metering 为 `V=236 W=0 mA=0`；p145–p147 off 后数分钟内曾显示 `W=5 mA=21`（entity 确认为 off、板子 SSH/HTTP closed、ping FAIL、serial.log 不再增长；siblings `switch_p_7_1=on`），但 **2026-12-26 18:31:45 最终复查已回到 `V=236 W=0 mA=0`**，板子处于 off。详见 §5。

## 1. 口径与与报告的差异说明

- `reason=16` = `CPU_RX_REASON_UNKNOWN_SA`，`reason=17` = `CPU_RX_REASON_UNKNOWN_DA`（gen 头 `rdd_data_structures_auto.h:8506-8507`）。
- `total_tx` 与 `bbh_tx[1]`（tx_test 时刻）包含 tx_test 帧 + 期前 auto-reply 帧；本批 p142/p143/p147 的 auto-reply 比 p140 的 4 帧多/少，故 `total_tx` 不等于固定 12。
- 负载轮（p145/p146，`diag_ms=1000`）串口/dmesg 日志量过大：dmesg 环形缓冲区在保存前被刷爆（128,873 B / 128,808 B），**P139/earlytrace dump 结果行丢失**；console 在 quiet 后因 printk `1 4 1 7` 抑制了后续 auto-reply 行，故 p145 自动回复以 host pktmon 抓包为准。
- earlytrace 的 `result(pre-stop) total_cnt=0 est_total_from_cycles=4294967294` 在所有可保存行都出现，但 `rnrtrace dump done examined=128 printed=128`（32 个循环）证明 t13 循环未停；该计数器口径本身是已知观察项。
- **执行顺序/参数以 lead 2026-12-26 17:45 定稿为准**，与报告核对如下：
  - A1 = 报告定义（`tcam_trap=0 tcam_icmp=0 def_flow=0`，其余同 p140）。一致。
  - A4 取报告“保守分支” `vport_sa_miss=0`（`vport_da_miss` 保持默认 TRAP，不设 0），并沿用 A1 的 `tcam_trap=0 def_flow=0`；**报告主分支 `vport_sa_miss=2 vport_da_miss=2`（host action）本轮未测**，见 §6 下一步 A4b。
  - A2 = 报告定义（`ring34=0 recycle_rings=0`）。一致。
  - A3 = 报告定义（`max_pkts=0 rx_budget=16 dump_limit=0 diag_ms=1000 tx_test=0 tx_auto_reply=1` + host ARP/ICMP 持续压力）。host 压力为 ARP 120 次/250 ms + ICMP 20 次 + Hold 45 s；`p134_arp.ps1` 每次 `ping -w 200` 实际耗时使 burst 实际持续约 110 s（`P134_BURST_DONE elapsed_ms=111299`），长于计划的 30 s，属于加压更充分而非偏差。
  - A5 = 报告定义（`tx_test=100 tx_gap_ms=10 tx_auto_reply=1 max_pkts=0 diag=1 diag_ms=1000`，保留 `early_trace=1`）；报告预期 `total=104`，实测 `111` 是因为 tx_delay 10 s 期间又收到 11 个 auto-reply（`111 = 100 + 11`），无错误。
  - A6 = lead/报告风险建议“先只 `lport_ports=0x2`（只 LAN1/port1，不碰 port0）”，叠加 `phy_init=1 phy_poll=30 link_cfg=1`；报告 A6 主行写“保持 0xf”，但失败假设/风险条明确建议先用 0x2。本轮执行 0x2，port0 未初始化（见 §4.6）。
  - 六轮顺序实际为 A1(p142) → A4(p143) → A2(p144) → A3(p145) → A5(p146) → A6(p147)，与报告推荐顺序一致。

## 2. 参数矩阵与关键计数总表

### 2.1 配置差异（相对 p140 基线）

| TAG | 假设 | 相对 p140 的参数差异 | 其余 |
|---|---|---|---|
| p142 | A1 | `tcam_trap=0 tcam_icmp=0 def_flow=0` | 其余 p140：`lport_ports=0xf rx_budget=16 dump_limit=32 max_pkts=64 diag=1 recycle_rings=1 ring34=1 feed_entries=16384 diag_ms=2000 tx_test=8 tx_delay=10000 tx_auto_reply=1 early_trace=1 tcam_post_lport=1 context_cfg=1 def_flow_action=2 link_cfg=0 phy_init=0` |
| p143 | A4 | p142 + `vport_sa_miss=0`（`vport_da_miss` 默认 `-1`→实际 TRAP；`tcam_trap=0 def_flow=0` 保留） | 同上 p140 其余 |
| p144 | A2 | `ring34=0 recycle_rings=0`（p140 其余，`tcam_trap=2 def_flow=1`） | 同上 |
| p145 | A3 | `max_pkts=0 dump_limit=0 diag_ms=1000 tx_test=0 tx_auto_reply=1`；host `ARP_COUNT=120 ARP_GAP_MS=250 ICMP_COUNT=20 HOLD_MS=45000` | `rx_budget=16 ring34=1 recycle_rings=1 tcam=2 def_flow=1 early_trace=1` |
| p146 | A5 | `tx_test=100 tx_gap_ms=10 tx_auto_reply=1 max_pkts=0 diag=1 diag_ms=1000`；host `HOLD_MS=46000 ARP=20/1000ms ICMP=5` | `early_trace=1`（保留），其余 p140 |
| p147 | A6 | `lport_ports=0x2 phy_init=1 phy_poll=30 link_cfg=1`；`HOLD_MS=95000 ARP=20/4000ms ICMP=5 STAGE3_TIMEOUT=180 CAP_WAIT=130` | 其余 p140（`max_pkts=64 tx_test=8 tcam=2 def_flow=1 early_trace=1`） |

### 2.2 关键计数表（RX/LPORT/ring/feed/IRQ）

| TAG | 冷启/LPORT/stage3 | RX# 观测（dump_limit） | ring0 / ring34 / ring3/4（stage3 copystate） | feed16（stage3；early-dump） | 最终 IRQ（36/39/40/52/53/54） | postcheck |
|---|---|---|---|---|---|---|
| p142 A1 | LPORT done +4.83 s；stage3 complete +4.83 s | RX#32 全 `ring=3 vport=2(LAN1) src_port=43 reason=16 rdata=0x0` | `ring0 pkts=65 irqs=25`；`ring34 active=1 r3=1(idx 65/177) r4=1(0/0) pkts=65 irqs=25` | `idx=177/140 fill calls=705 filled=141 short=705 ier=1`；early `idx=196/159 calls=1104 filled=160` | 0/25/0/0/0/0 | 5 min，printk `1 4 1 7`，`ignore_loglevel=N`，lsmod xrdp_m3_probe 901120 + bcm_lport_phys + bcm_support_probe + bdmf_probe；IRQ 39=25，其余 0 |
| p143 A4 | LPORT done +4.83 s；stage3 +4.83 s | RX#32 全 `ring=3 vport=2 src_port=43 reason=17 rdata=0x0` | `ring0 pkts=67 irqs=34`；`ring34 active=1 r3=1(idx 67/172) r4=1(0/0) pkts=67 irqs=34` | `idx=172/129 calls=762 filled=130 short=762 ier=1`；early `idx=193/150 calls=1174 filled=151` | 0/34/0/0/0/0 | 2 min，printk `1 4 1 7`，lsmod 正常；IRQ 39=34，其余 0 |
| p144 A2 | LPORT done +3.33 s；stage3 +3.33 s | RX#32 全 `ring=0 vport=2 src_port=43 reason=16 rdata=0x0` | `ring0 pkts=64 irqs=29`；`ring34 active=0 r3=0 r4=0 pkts=0` | `idx=165/16383 calls=0 filled=0 short=0 ier=0`；early `idx=188/16383 filled=0`；`rec17/18 stop=1` | **36=29**；39/40/52/53/54 未注册（`recycle_rings=0`，无 rx3/4/feed/rec IRQ 行） | 2 min，printk `1 4 1 7`，lsmod 正常；仅 IRQ36=29（其余中断对象未创建） |
| p145 A3 | LPORT done +5.07 s；stage3 +5.07 s | 无 RX# 行（`dump_limit=0`） | stage3：`ring0 pkts=2 irqs=2`；`ring34 active=1 r3=1(idx 2/2) r4=1(0/0)` | stage3 `idx=2/16383 fill calls=136 filled=0`；post-lport `calls=36 filled=0`；早期 dump 缺失 | 0/170/0/0/0/0（postcheck 39=301，无风暴/无 mask 迹象） | 4 min，printk `1 4 1 7`，lsmod 正常；IRQ39=301，其余 0 |
| p146 A5 | LPORT done +5.17 s；stage3 +5.17 s | RX#32 全 `ring=3 vport=2 src_port=43 reason=16 rdata=0x0` | stage3：`ring0 pkts=266 irqs=205`；`ring34 active=1 r3=1(idx 10/10) r4=1(0/0) pkts=266 irqs=205` | stage3 `idx=266/157 fill calls=838 filled=30 short=838 ier=1`；early 缺失 | 0/234/0/0/0/0（postcheck 39=240） | 2 min，printk `1 4 1 7`，lsmod 正常；IRQ39=240，其余 0 |
| p147 A6 | LPORT done **+12.17 s**；stage3 +12.17 s | RX#32 全 `ring=3 vport=2 src_port=43 reason=16 rdata=0x0` | stage3：`ring0 pkts=64 irqs=29`；`ring34 active=1 r3=1(idx 64/144) r4=1(0/0) pkts=64 irqs=29` | stage3 `idx=144/101 fill calls=1119 filled=102 short=1119 ier=1`；early `idx=168/125 calls=1561 filled=126` | 0/29/0/0/0/0 | 3 min，printk `1 4 1 7`，lsmod 正常；IRQ39=29，其余 0 |

### 2.3 TX / auto-reply / P139 / earlytrace / host 抓包

| TAG | auto-reply（console / host 抓包） | tx_test | `bbh_tx[1]` | P139 q268 | earlytrace | host pktmon `P134_SUMMARY` |
|---|---|---|---|---|---|---|
| p142 | console 6（ARP×4+ICMP×2） | `done sent=8/8 total_tx=14 errors=0` | tx_test 时 14，stage3 后 0 | `qok=1 q268=0x00000808 pend=0 qdqm=0` | pre-stop `on=1`；rnrtrace `examined=128 printed=128 ff=0 zero=0 sentinel=0 all_ff=0`；cleanup rc=0 | host_req 35, board_reply 2, host_icmp_req 10, board_icmp_reply 2, board_req_any 8 |
| p143 | console 4（ARP×2+ICMP×2） | `done sent=8/8 total_tx=12 errors=0` | tx_test 时 12，后 0 | `qok=1 q268=0x00000101 pend=0 qdqm=0` | 同上（128/128，cleanup rc=0） | host_req 35, board_reply 2, host_icmp_req 10, board_icmp_reply 2, board_req_any 8 |
| p144 | console 4（ARP×2+ICMP×2） | `done sent=8/8 total_tx=12 errors=0` | tx_test 时 12，后 0 | `qok=1 q268=0x00000101 pend=0 qdqm=0` | 同上（128/128，cleanup rc=0） | host_req 35, board_reply 2, host_icmp_req 10, board_icmp_reply 2, board_req_any 8 |
| p145 | console（quiet 前）76（ARP×43+ICMP×33） | 无（tx_test=0，WARN 预期） | — | 预清空后被冲掉；补触发仅 state `qok=1 q268=0x00000909 pend=0 qdqm=0` | pre-stop 结果行丢失（dmesg 128,873 B 溢出） | host_req 131, board_reply **114**, host_icmp_req 124, board_icmp_reply **124**, board_req_any 0 |
| p146 | console 29（ARP×12+ICMP×17）；host 见 12 ARP + 18 ICMP | `done sent=100/100 total_tx=111 errors=0` | tx_test 时 111；后 stage3 `ddrpd=4` | 被冲掉（dmesg 128,808 B 溢出） | 仅见 `earlytrace dump done at t=97.166`；pre-stop 结果行丢失 | host_req 26, board_reply 12, host_icmp_req 18, board_icmp_reply 18, **board_req_any=100, host_reply_to_board=100** |
| p147 | console 2（ARP×1+ICMP×1） | `done sent=8/8 total_tx=10 errors=0` | tx_test 时 10 | `qok=1 q268=0x00000000 pend=0 qdqm=0` | 128/128，cleanup rc=0 | host_req 52, board_reply 1, host_icmp_req 7, board_icmp_reply 1, board_req_any 8 / host_reply_to_board 8 |

## 3. 逐行结果与判定

### 3.1 p142 = A1：`tcam_trap=0 tcam_icmp=0 def_flow=0`

- 参数日志确认：`def_flow=0 def_flow_action=2 tcam_trap=0 tcam_icmp=0`；并打印 `tcam_post_lport=1 ignored because tcam_trap=0`、`context_cfg=1 ignored because tcam_trap=0`、`def_flow=0: leaving all 320 RX default-flow contexts as drop (control run)`。
- `vport_cfg[1..4] before/after` 均为 `sa_en=1 da_en=1 sa_miss=1 da_miss=1 bridge_method=0`（无 override）。
- **RX#32 仍全部 `ring=3 vport=2(LAN1) src_port=43 reason=16`**；auto-reply 仍出现（console 6 条，host 抓到 2 ARP+2 ICMP）；`tx_test done sent=8/8 total_tx=14 errors=0`，`bbh_tx[1]=14`；stage3 `ring0 pkts=65 irqs=25`、ring3 正常；earlytrace 128/128，无 panic。
- **判定：A1 成立**。关闭 TCAM 安装、context 配置和 def_flow 改 flow 后，ARP/IPv4/IPv6 仍经 vport SA-miss 被 trap 到 ring3，auto-reply/TX 正常。M7 最小闭环**不依赖** TCAM/def_flow；`tcam_trap=2 tcam_post_lport=1 context_cfg=1 def_flow=1` 可从“生产必需”降级为实验项（与 p141 结论一致）。
- 与报告预期差异：报告预期 auto-reply 4 帧、`bbh_tx[1]=12`；本轮为 6 帧/14，原因只是 host 是否发来更多 ARP/ICMP 的时序差异（同一 p140 ELF 下 auto-reply 数随请求数浮动），非功能回归。

### 3.2 p143 = A4：`vport_sa_miss=0`（保守分支）

- 参数/配置日志：`vport_sa_miss=0`；`vport_cfg[1..4] before sa_miss=1 da_miss=1` → `override sa_miss=0 da_miss=1` → `after sa_miss=0 da_miss=1`（vport 1..4 均一致，写入 rc=0）。
- **RX#32 全部变为 `ring=3 vport=2 src_port=43 reason=17`**（不再有 reason=16）；ring3 收包和路径不变；auto-reply 4 条（2 ARP+2 ICMP）；`tx_test 8/8 total_tx=12 errors=0`，`bbh_tx[1]=12`；earlytrace 128/128；无 panic/oops。
- **判定：A4 保守分支成立，且给出关键因果**：把 `sa_miss` 从 TRAP(1) 改为 FORWARD(0) 后，帧没有再停在 SA-miss，而是继续查 DA 并落到下一层 DA-miss 默认 TRAP，reason 从 16 变为 17。这证明：
  1. p140/p141/p142 的 `reason=16` 确实是 `vport_sa_miss` 的 TRAP 动作触发的，不是 TCAM/default-flow；
  2. `vport_da_miss` 默认值（1=TRAP）在 DA 未命中时同样把帧送 ring3；
  3. 仅改 `sa_miss=0` 不会让帧绕过 CPU 进入 q268/host action（仍是 trap 到 ring3）。
- **未覆盖面（重要）**：报告主分支 `vport_sa_miss=2 vport_da_miss=2`（host action）本轮未执行；因此“host action 下帧是否走 q268/copy 路径、是否仍产生 reason”尚未回答（U1/D1/D7 的剩余部分），建议下一轮 A4b 补测。

### 3.3 p144 = A2：`ring34=0 recycle_rings=0`

- 参数/映射日志：`tables programmed: reason[0..63]=TC0, TC/EXC[0..63]=RXQ0, vport[0..39]=CPU_OBJ0`；`data ring0 idx after init: read=0 write=0`；未创建 ring3/ring4/feed/rec 相关对象；`R104`/失败均未出现。
- **RX#32 全部为 `ring=0 vport=2(LAN1) src_port=43 reason=16 rdata=0x0`**，即旧 ring0/q256 映射在 UBUS 修复后确实工作。
- stage3 copystate：`ring0 pkts=64 irqs=29 errs=0`；`ring34 active=0 r3=0 r4=0`；`feed16 irq_ok=0 idx=165/16383 fill calls=0 filled=0 stop=1`；`rec17/18 stop=1`。最终中断表中只出现 `36: 29 xrdp_m3_rx`（39/40/52/53/54 因未注册而不出现），证明 ring3/4/feed/rec 路径在该参数下完全未启用。
- `auto-reply 4`；`tx_test 8/8 total_tx=12 errors=0`，`bbh_tx[1]=12`；earlytrace 128/128；无 oops/panic。
- **判定：A2 成立**：`ring34=0 + recycle_rings=0` 时 ring0（64 项）/q256 映射可收包、可 trap、auto-reply/TX 正常；IRQ36 正常触发并可被 `max_pkts=64` 正常 mask（`pkts=64` 后正好停住，无误报错/卡死）。
- **未覆盖面**：本轮 `max_pkts=64` 与 ring0 容量 64 同时到顶，尚未验证 ring0 超过 64 项后的溢出/丢包行为；建议 A2b 用 `ring34=0 recycle_rings=0 max_pkts=0` 复测。

### 3.4 p145 = A3：`max_pkts=0 rx_budget=16 dump_limit=0 diag_ms=1000 tx_test=0 tx_auto_reply=1`

- 参数日志确认：`max_pkts=0 rx_budget=16 dump_limit=0 diag_ms=1000 tx_test=0 tx_auto_reply=1 ring34=1 recycle_rings=1`；`tx_test done` 行未出现（`tx_test=0`，属预期，runner 记 `WARN`）。
- host pktmon 抓包（持续约 110 s）：`P134_SUMMARY host_req_to_board=131 board_reply_to_host=114 host_reply_to_board=0 host_icmp_req=124 board_icmp_reply=124 board_mac_any=362 alt_mac_any=0 board_req_any=0 line_count=518`。
  - LPORT up 后，**124/124 个 ICMP echo request 得到 board ICMP reply**；131 个 host ARP request 中 114 个得到 ARP reply（缺失的 17 个与 LPORT up 前/初始窗口的请求吻合）。
  - 与 p140/p142 的 `max_pkts=64`（仅 2 ARP+2 ICMP 回复）形成强对照：去掉 mask 后，持续 100+ 帧的 ARP/ICMP 压力下 auto-reply 正常持续。
- 中断与路径：最终 `IRQ36=0 39=170 40=0 52=0 53=0 54=0`；postcheck（2 分多钟后）`39=301`，说明 LPORT 一直收包、无 mask/风暴/停摆。无 panic/oops/call trace。
- **新发现**：`live[timer] various[6]=4 (CPU_RX_FEED_RING_CONGESTION)` 持续=4（p146 达 6）；stage3 copystate `feed16 idx=2/16383 fill calls=136 filled=0 ier=1`→post-lport `fill calls=36 filled=0`。即 `max_pkts=0` 持续收包时 feed ring 仍几乎填不上（D3 未解决），并开始记录 `FEED_RING_CONGESTION`。
- **证据限制**：`diag_ms=1000` 的 `live[timer]` 大量输出把 128 KB 环形 dmesg 冲满（`p145-dmesg.txt` 126 KB，保存前清空后触发）；预清空后触发的 `p139_dump`/earlytrace dump 结果行未进入保存的 dmesg，console 中也没有 earlytrace dump done 行。后补一次 `p139_dump`（`logs/p145-supp-dump.txt`，t≈229 s）只得到状态 `qok=1 q268=0x00000909 pend=0 qdqm=0`（队列已空、qok=1）。
- **判定：A3 成立**：(1) host 100+ 帧在无 mask 下均能被处理并回复（ICMP 全回，ARP 除 up 前窗口外均回）；(2) 无 mask 无 IRQ 丢/风暴，ring3 持续增长（IRQ39 170→301）；(3) D3（feed ring 填充不足）依旧成立并伴随 congestion 计数；但 ring3 精确 `idx/overflow` 计数因 dmesg 溢出未完整保留，且 `lport[1] rx_pkt≈43k` 与 CPU 包数差异仍需按计义核对（U3）。

### 3.5 p146 = A5：`tx_test=100 tx_gap_ms=10 tx_auto_reply=1 max_pkts=0 diag=1 diag_ms=1000`（保留 early_trace=1）

- 参数日志确认 `tx_test=100 tx_gap_ms=10 tx_auto_reply=1 max_pkts=0 diag_ms=1000 early_trace=1`。
- TX 结果：`tx: ready ... qm_q=161 ...`；`tx_delay: sleeping 10000 ms before tx_test (100 frames)`；`tx_test: port=1 vport=2 qm_q=161 ... count=100 gap_ms=10`；**`tx_test: done sent=100/100 total_tx=111 errors=0`**；`DIAG tx_test bbh_tx[1] ... ddrpd=111 ddrpkt=111 pddrop=0 stscnt=0 stsdrop=0 msgcnt=0 msgdrop=0 getnextnull=0 lenerr=0 aggrlenerr=0 srampkt=0 flshpkts=0`。`total_tx=111 = 100 + 11 个期前 auto-reply`（tx_delay 期间到达的 ARP/ICMP），无 FPM alloc 失败、无 pddrop/msgdrop。
- host 抓包：**`board_req_any=100` 且 `host_reply_to_board=100`**，即 100 个 tx_test ARP request 全部被 host 抓到并全部被 host 回复；同时 board_reply_to_host=12（ARP）、board_icmp_reply=18（host_icmp_req=18），auto-reply 30 条均可解释；`board_mac_any=248`。这给出“100 帧 TX 突发→host 收齐并回包”的闭环证据。
- stage3 copystate：`ring0 pkts=266 irqs=205 errs=0`；`ring34 active=1 r3=1(idx 10/10) r4=1(0/0) pkts=266 irqs=205`——ring3 写指针回绕到 10/10（=256+10），说明 **>256 帧进入 ring3 且 errs=0**；`feed16 idx=266/157 fill calls=838 filled=30`。最终 IRQ `39=234`，postcheck `39=240`。earlytrace ARMED 与 stage3 active=1 正常；无 panic/oops。
- **判定：A5 成立**：(1) 100 帧突发 + auto-reply 全部成功，无 FPM alloc 失败、无 TX 丢弃；(2) 无 mask 下 ring3 容量 >256 帧仍无 errs，且 host 收到 100/100；
- **证据限制**：`diag_ms=1000` 同样导致 dmesg 128,808 B 溢出，`P139`/earlytrace pre-stop 结果行丢失（仅保存 `earlytrace dump done` 于 t=97.166 s）；`various[6] (CPU_RX_FEED_RING_CONGESTION)=6` 再次出现。
- FPM 真正回收仍未被本轮证明（无 `do_not_recycle=1`/host free/多轮复用计数），属于 C4 范围；本轮只能确认 100 帧突发无耗尽。

### 3.6 p147 = A6：`lport_ports=0x2 phy_init=1 phy_poll=30 link_cfg=1`

- LPORT：
  - `===== LPORT bring-up start (lport_ports=0x2, mux=GPHY) =====` → `mac_dev_add(LPORT=2, port=1, GPHY=8) -> ok rc=0` → `lport: mac_driver_init(LPORT) rc=0` → `LPORT mac_drv initialized=1` → `mac_dev_init(port=1) rc=0` → `mac_dev_mtu_set(port=1, mtu=1522) rc=0 xlmac_rx_max_size=1518->1522` → `mac_dev_enable(port=1, rx/tx=1/1) rc=0` → **`LPORT bring-up done rc=0 (added=1 enabled=1; lport init NOT reversible)`**；`stage3 complete` 于 +12.17 s（p140 为 +4.83 s，多出的 ~7.3 s 即为 PHY 轮询）。
  - **只添加/使能了 LPORT=2 / port=1；port0 未被初始化**：`DIAG lport[0] no mac_dev handle in this load`（3 次），`DIAG lport[1]` 才有 stats handle。`lport[0]` 没有任何 `mac_dev_add/LPORT=1` 记录（`DIAG phy_scan port=0 ...` 只是只读扫描）。满足“不碰 port0/CFE 口”的安全约束。
- PHY/link：
  - `PHY phy_driver_init(EGPHY) rc=0`；`PHY bring-up start port=1 addr=2 type=EGPHY(5) mii=GMII(3)`；`phy_dev_init pass1 rc=0`；MDIO before：`reg0=0x1140 reg1=0x79c9 reg9=0x0e00 reg10=0x0000`。
  - **两轮 `poll[0..29]` 全部 `rc=0 link=0 speed=unknown duplex=unknown`**（每轮约 3.3 s，两轮 poll 合计约 7 s；该窗口内未观察到 link 成立）。
  - `lport: port1 PHY bring-up rc=0 (non-fatal)`；`lport: port1 link_cfg rc=0 (non-fatal)`；**未出现 `link=1 speed=1000 duplex=2`、未出现成功 LINKCFG 行**。host 侧 `P134_ADAPTER ifIndex=20 ... status=Up speed=1 Gbps` 始终为 Up。
  - 后续只读诊断 `p147-insmod-console.txt:967-970`：`DIAG phy_scan port=1 addr=2 link=1 id=0xae025381 regs[0,1,2,3,9,10,17]=1000,79ed,ae02,5381,0f00,7800,0f01 ... phy_obj=present obj_link=0`。即 **link_cfg 决策时 link=0，但在约 15 s 后（t=78 s）raw MDIO reg1 bit2 已为 1（link=1）**，而驱动的 `obj_link` 仍缓存 0（没有再次轮询/配置）。
  - 在此“link_cfg 时 link=0”情况下，数据面仍通：RX#32 全 `ring=3 reason=16`（`max_pkts=64` 在 64 包后 mask）；auto-reply 2（1 ARP+1 ICMP）；`tx_test done sent=8/8 total_tx=10 errors=0`；`bbh_tx[1]=10`；host 抓到 1 ARP reply+1 ICMP reply 和 8/8 个 board ARP request 的 host 回复；stage3 `ring0 pkts=64 irqs=29`、`ring34 r3 idx 64/144`；earlytrace 128/128（`total_cnt=0` 口径同前），`P139 q268=0x00000000 pend=0 qdqm=0`；无 panic/oops；最终/postcheck 仅 IRQ39=29。
- **判定：A6 未达到报告“PHY 自行拉起 link → link=1 speed=1000 duplex=2 → LINKCFG 成功”的判据**：
  - 已证：`lport_ports=0x2` 可单独 bring-up LAN1/LPORT=2，不动 port0；LPORT/PHY/link_cfg 在 link=0 时均为 `rc=0 (non-fatal)`，不会中止 stage3；MAC/LPORT 数据面仍可 RX/TX（host 1 Gbps Up，auto-reply/TX 8/8）。
  - 未证/失败信号：`phy_poll=30` 的两次 30 轮轮询窗口内 EGPHY(addr=2) 一直 report link=0，link_cfg 在 link=0 时没有拿到有效 speed/duplex 配置；之后 raw `phy_scan` 才见 reg1 link=1。说明要么 PHY autoneg 完成时间 >6.6 s（轮询窗口太短/太早），要么驱动 poll 读取的 link 位与 `phy_scan` 路径不一致（需查 `phy_poll` 代码与 EGPHY link 判定位）。属于报告失败假设 (a)/(c) 方向的“PHY 驱动/时序缺陷”，不是 CFE 口失联（port0 未动）。另外 PHY bring-up/link_cfg 在 link=0 时仍 rc=0，**`rc=0` 不能作为 link 成立的判据**，判据必须是 `link=1`/`LINKCFG` 日志/host 速率。
- `DIAG lport[1] stats` 见 `rx_pkt=42908 tx_pkt=42611`（t=75.5），而 CPU ring0/ring3 仅 64 包；与 p140 的 43k vs 64 现象一致，说明 `lport[...] stats` 计的是整个 LPORT 端口流量（含背景多播/未被 trap 的流量），不是 CPU trap 计数。

### 3.7 p148 = A4b：`vport_sa_miss=0 vport_da_miss=0`（p142 基线，`tcam_trap=0 def_flow=0`）

- 配置：p142 基线 + `vport_sa_miss=0 vport_da_miss=0`；其余 p140（`lport_ports=0xf rx_budget=16 dump_limit=32 max_pkts=64 diag=1 recycle_rings=1 ring34=1 feed_entries=16384 diag_ms=2000 tx_test=8 tx_delay=10000 tx_auto_reply=1 early_trace=1 tcam_post_lport=1 context_cfg=1 def_flow_action=2 p5=link_cfg=0 phy_init=0 phy_poll=0`）；host ARP20/1000ms + ICMP5 + Hold46s。
- 零 eMMC：`board-p148.log` 无 `mmcblk/EXT4/root=/dev/mmcblk`；串口 `uname -r=6.18.69`，`/proc/cmdline` 同前（`root= rootwait ...`）；postcheck 时 `ignore_loglevel=N`（quiet 后恢复）、printk `1 4 1 7`、xrdp_m3_probe/bcm_lport_phys 仍加载。
- 运行（18:45:24–18:46:22）：stage3 +5.05 s；tx_test `done sent=8/8 total_tx=8 errors=0`（+16.66 s）；dmesg 91,508 B；console 205,520 B；final-state `uptime 217.10`，RC=0；**final-state 与 postcheck 的 IRQ36/39/40/52/53/54 全 0**；postcheck uptime 3:52。
- vport 日志：`bridge hash ctx vport=1..5 sa_en=1 da_en=1 sa_miss=1 da_miss=1` → 显式覆盖为 `vport_cfg[1..5] sa_miss=0 da_miss=0`（`rc=0`）→ `vport_cfg override ... sa_miss=0 da_miss=0`。
- host 抓包：`host_req_to_board=42 board_reply_to_host=0 host_reply_to_board=8 host_icmp_req=8 board_icmp_reply=0 board_mac_any=24 alt_mac_any=0 board_req_any=8 line_count=84`；板只发了 tx_test 的 8 个 ARP Request 并被 host 回复 8 个，板侧 ARP/ICMP 回复为 0。
- early-dump（uptime 197.57，p150 之前的 p148 runner 在 stage3+15 s 触发）：`RX ring0 pkts=0 irqs=0 errs=0 | ring34 active=1 r3=1(idx 0/0) r4=1(idx 0/0) pkts=0 irqs=0 errs=0 | feed16 irq_ok=1 irqs=0 idx=0/16383 fill calls=1162 filled=0 short=1162 ier=1 | rec17/18 freed=0/0 irqs=0/0 stop=0`；`q268 pdfifo=0x101 wr=1 rd=1`、`q256 pdfifo=0x0 wr=0 rd=0`；`upd8=0x201 wr=1 rd=1 diff=0`；`DQM global tokens=0x123(291) pushed=0x11(17) popped=0x11(17) queued=0`；`copy_pd FIFO nonempty=1/4 valid=0` 静态不变；**无 RX#、无 reason=、无 auto-reply、无 earlytrace dump**。
- **判定 A4b 成立**：`vport_sa_miss=0 vport_da_miss=0`（SA/DA miss 全 FORWARD）叠加 `tcam_trap=0 def_flow=0` 时，完全无 CPU RX trap（RX#=0、ring0/ring34=0、q256/q268 无负载增长、feed filled=0、IRQ 全 0、无回复），而 tx_test 8/8 与 host 对 TX 的回复仍正常。说明 trap 来源是 vport miss 而非 TCAM；A4 的主分支（全 FORWARD）在 A1 基线上同样“关掉 trap 路径”。

### 3.8 p149 = A4c/D7：p148 参数 + `def_flow=1 def_flow_action=2`

- 配置：p148 参数（`tcam_trap=0 vport_sa_miss=0 vport_da_miss=0`）+ `def_flow=1 def_flow_action=2`；其余 p140（`ring34=1 recycle_rings=1 feed_entries=16384 max_pkts=64 diag=1 diag_ms=2000 tx_test=8 early_trace=1`）；host ARP20/1000ms + ICMP5 + Hold46s。
- 冷启与零 eMMC：`board-p149.log` 无 mmcblk/EXT4；`uname -r=6.18.69`，cmdline 同前；模块 loaded 行 `tcam_trap=0 tcam_icmp=0 def_flow=1 def_flow_action=2`。
- 运行（18:51:30–18:52:30）：stage3 +5.16 s；tx_test `done sent=8/8 total_tx=12 errors=0`（+16.78 s）；dmesg 103,008 B；console 226,437 B；final-state `RC=0`，`uptime 99.71 373.34`，**IRQ36=0, 39=29, 40=0, 52=0, 53=0, 54=0**；postcheck `uptime 3:39` 同 IRQ（39=29）；printk `1 4 1 7`、`ignore_loglevel=N`。
- stage3（uptime≈70.56）：`RX ring0 pkts=64 irqs=29 | ring34 active=1 r3=1(idx 64/163) r4=1(idx 0/0) pkts=64 irqs=29 | feed16 irq_ok=1 irqs=0 idx=163/121 fill calls=774 filled=122 short=774 ier=1 | rec17/18 0`；`q268 pdfifo=0x101 wr=1 rd=1`；`q256 pdfifo=0x909 wr=9 rd=9`；`upd8=0xa05 wr=5 rd=5`；`stage3 DQM pushed/popped=0x19e(414)/0x19e(414)`。
- early-dump（79.06）：`RX ring0 pkts=64 irqs=29 | ring34 active=1 r3=1(idx 64/186) r4=1(idx 0/0) pkts=64 irqs=29 | feed16 idx=186/144 calls=1214 filled=145 short=1214 ier=1 | rec17/18 0`；**`q268 pdfifo=0x0 wr=0 rd=0`，`q256 pdfifo=0x808 wr=8 rd=8`，`upd8=0x20904 wr=260 rd=4 diff=256`**；`DQM global tokens=0x124 pushed=0x18e(398) popped=398 queued=0`。
- RX# 32 行（日志打印上限 32）：全部 `ring=3 vport=2(LAN1) src_port=43 reason=58 rdata=0x0`（p142 为 reason=16）；auto-reply 4 行 = 2 ARP + 2 ICMP（uptime 59.8/61.5 附近）；host 抓包 `host_req_to_board=36 board_reply_to_host=2 host_reply_to_board=8 host_icmp_req=10 board_icmp_reply=2 board_mac_any=30 alt_mac_any=0 board_req_any=8 line_count=80`（明细 host_arp_req=36, board_arp_reply=2, host_icmp_req=10, board_icmp_reply=2, board_arp_req=8, host_arp_reply=8）。
- `lport[1] stats`（t≈71 s）：`rx_pkt 42931→42945→42955`（`rx_uc=42605` 不变，`rx_mc 252→263→272`，`rx_bc 74→77→78`），`tx_pkt=42602`，`rx_fcs/rx_ovfl/rx_under/rx_over/rx_jabber/rx_fifo/rx_drop=0`；`copy_pd FIFO nonempty=2/4 valid=0`（entry[2]/[3] 非空，serial 递增 ~503→641）、`image1_pd_fifo nonempty=2/2`。
- **判定 A4c/D7：默认 flow host copy 确实把包交付到 CPU，但证据指向 q256/feed16+ring3 而非 q268→t13/t14。** vport 不 trap + `def_flow=1 def_flow_action=2` 时：ring0/ring3 64 包、feed filled 145、DQM 398/398、auto-reply 4、IRQ39=29、lport rx 增长；而 q268 在负载后的 early-dump 为 `0x0`（stage3 仅 0x101 初始化值），`q256=0x808 wr8/rd8`（stage3 0x909）。即 **A4c 的“交付 CPU”成立；“走 q268→t13/t14”被证伪/不成立**。另 RX reason 从 p142 的 16 变为 **58**，auto-reply 比 p142 少 1 对 ARP（2 vs 4），原因未单列，需注意不是路径失效（cap 有 board_arp_reply/board_icmp_reply 与 DQM 增长）。

### 3.9 p150 = A2b：`ring34=0 recycle_rings=0 max_pkts=0` + 长时 host 压力

- 配置：p144 的参数（`ring34=0 recycle_rings=0`）+ `max_pkts=0`（p1 其余同 p140：`lport_ports=0xf rx_budget=16 dump_limit=32 diag=1`；p2 `feed_entries=16384 diag_ms=2000 tx_test=8 tx_auto_reply=1`；p4 `tcam_trap=2 tcam_post_lport=1 context_cfg=1 def_flow=1 def_flow_action=2`；`early_trace=1`）；host ARP120/250ms + ICMP20 + Hold45s。runner `p150_run.py` 改为“负载中每 8 s `dmesg -c` 窗口 + capture 结束后再触发 P139/early dump”，以观察完整 113 s 负载后的 ring0 状态。
- 冷启与零 eMMC：`board-p150.log` 无 mmcblk/EXT4；`uname -r=6.18.69`，cmdline 同前；`k618p150.{elf,dtb}` 与 p140 sha256 一致。
- 运行（18:58:30–19:01:56）：stage3 +3.27 s；tx_test `done sent=8/8 total_tx=24 errors=0`（+14.48 s）；capture 实际持续 **113.4 s**（`ARP_LAUNCH iter=120 elapsed_ms=112136; BURST_DONE arp_count=120 icmp_sent=20 elapsed_ms=113381; HOLD_DONE 113383`）；dmesg 窗口总 768,989 B（w00=124,119；w01–w11 约 38–50 KB/8 s；w99=109,117），**w00 起始即模块 loaded 行，未溢出；各窗口未见 overflow/oops/panic**。
- final-state（仅 107 B，因 `ring34=0` 后只有 36 被注册，grep 其余 IRQ 行无输出）：`RC=0`、`36: 362`、`uptime 152.78 587.48`；postcheck（uptime 5:28）**仅 IRQ36=391**，39/40/52/53/54 无注册行；模块仍加载、printk `1 4 1 7`、`ignore_loglevel=N`。
- host 抓包：`host_req_to_board=124 board_reply_to_host=110 host_reply_to_board=8 host_icmp_req=130 board_icmp_reply=130 board_mac_any=386 alt_mac_any=0 board_req_any=8 line_count=531`。
- stage3（uptime 54.66）：`RX ring0 pkts=172 irqs=110 errs=0 | ring34 active=0 r3=0 r4=0 idx 0/0 r4 0/0 pkts=0 irqs=0 errs=0 | feed16 irq_ok=0 irqs=0 idx=173/127 fill calls=0 filled=0 short=0 ier=0 | rec17/18 stop=1`；`q268 pdfifo=0x909 wr=9 rd=9 | q256 pdfifo=0x101 wr=1 rd=1 | upd8=0x20f07 wr=263 rd=7 diff=256`；DQM tx_test pushed/popped=0x14c(332)；stage3 DQM pushed/popped=0x19e(414)；lport[1] `rx_pkt 42931→42951→42962`（`rx_uc 42610→42612→42613`，`rx_mc 244→260→269`，`rx_bc 77→79→80`），`tx_pkt 42619→42625`，全部 `rx_fcs/ovfl/under/over/jabber/fifo/drop=0`。
- 负载后 w99（uptime 153.77–156.3）：P139 `qok=1 q268=0x909 pend=0 qdqm=0`；early-dump **`RX ring0 pkts=448 irqs=363 errs=0 | ring34 active=0 r3=0 r4=0 pkts=0 | feed16 irq_ok=0 irqs=0 idx=449/383 calls=0 filled=0 short=0 ier=0 | rec17/18 0 stop=1`**；`q268 pdfifo=0x909 wr=9 rd=9 | q256 pdfifo=0x101 wr=1 rd=1 | upd8=0x603 wr=3 rd=3 diff=0`；`DQM global tokens=0x124 pushed=0x574(1396) popped=1396 queued=0`；earlytrace dump done；`live[timer] various[6]=2 (CPU_RX_FEED_RING_CONGESTION)` 持续出现。
- **判定 A2b**：`ring34=0 + recycle_rings=0 + max_pkts=0` 时，ring0 的 64 项队列可长时间单独收包：累计 **448 包（stage3 172）** 经 ring0，IRQ36 从 110→362/363（postcheck 391）持续生效，无“IRQ 停/队列失能”迹象；无 `rx_ovfl/rx_drop`、无 overflow/oops，feed16 与 ring34 均停止（stop=1/calls=0），q268/q256 保持静态 `0x909/0x101`，DQM 1396/1396 queued=0。**限制：host 侧 `ping -w200` 开销使 ARP 实际约 0.93 s/包，113 s 仅 ~124 请求，始终是“低速率长时间”而非 >64 突发堆积；因此“64 项 ring0 在突发溢出/丢包”的 U8 边界仍未测到。**

### 3.10 p151 = C1-param：p140 基线 + `feed_entries=2048 max_pkts=0`

- 配置：p140 基线（`lport_ports=0xf rx_budget=16 dump_limit=32 diag=1 recycle_rings=1 ring34=1 feed_entries=2048 max_pkts=0 diag_ms=2000 tx_test=8 tx_auto_reply=1 tcam_trap=2 tcam_post_lport=1 context_cfg=1 def_flow=1 def_flow_action=2 early_trace=1 early_trace_mode=1 task=13 wakeup_log=1 wrap=1 p5=link_cfg=0 phy_init=0 phy_poll=0`）；host ARP120/250ms + ICMP20 + Hold45s；`p151_run.py` 沿用 p150 的“8 s 窗口 + 负载后 P139/early dump”结构。
- 冷启与零 eMMC：`k618p151.{elf,dtb}` sha256 同 p140；`board-p151.log` 无 mmcblk/EXT4；`uname -r=6.18.69`，cmdline 同前。
- 运行（19:07:08–19:10:34）：stage3 +5.07 s；tx_test `done sent=8/8 total_tx=26 errors=0`（+17.29 s）；capture 113.9 s（`ARP_LAUNCH iter=120 elapsed_ms=112598; BURST_DONE 113857; HOLD_DONE 113858`）；console 904,132 B；dmesg 窗口 758,782 B（w00=127,937；w01–w10 40.9–55.6 KB；w99=102,169）。**w00 在 128 KiB klog ring 临界溢出**：最早仅到 uptime 39.945 s（模块 loaded 36.523 s 与 earlytrace ARMED 38.512 s 被覆盖），但串口实时 console 完整保留这两行；w01–w99 未溢出。
- final-state（523 B）：`RC=0`；**IRQ36=0, 39=358, 40=0, 52=0, 53=0, 54=0**；`uptime 152.97 583.34`；postcheck（uptime 5:11）**IRQ39=386**、其余 0；模块仍加载、printk `1 4 1 7`、`ignore_loglevel=N`。
- host 抓包：`host_req_to_board=123 board_reply_to_host=108 host_reply_to_board=8 host_icmp_req=128 board_icmp_reply=128 board_mac_any=380 alt_mac_any=0 board_req_any=8 line_count=541`；console auto-reply 220 行（etype `0x0806` ARP×105、`0x0800` ICMP×115）。
- RX#：实时打印 32 行（console 含 dmesg cat 共 64 次匹配），全部 `ring=3 vport=2 src_port=43 reason=16`（tcam trap 仍生效，与 p140 一致）。
- stage3（uptime 56.59）：`RX ring0 pkts=181 irqs=111 | ring34 active=1 r3=1(idx 181/181) r4=1(idx 0/0) pkts=181 irqs=111 | feed16 irq_ok=1 irqs=0 idx=181/158 fill calls=769 filled=31 short=769 ier=1 | rec17/18 0`；`q268 pdfifo=0x101 wr=1 rd=1 | q256 pdfifo=0x101 wr=1 rd=1 | upd8=0x20301 wr=257 rd=1 diff=256`；DQM pushed/popped=430/430 queued=0；lport[1]（57.15 s）`rx_pkt=42966`（uc=42614 mc=267 bc=85）、`tx_pkt=42628`，丢包/溢出计数全 0。
- 负载后 early-dump（uptime 156.309）：`RX ring0 pkts=458 irqs=358 errs=0 | ring34 active=1 r3=1(idx 202/202) r4=1(idx 0/0) pkts=458 irqs=358 | feed16 irq_ok=1 irqs=0 idx=458/426 fill calls=5735 filled=43 short=5735 ier=1 | rec17/18 freed=0/0 irqs=0/0 stop=0`；**`q268 pdfifo=0x808 wr=8 rd=8 | q256 pdfifo=0x808 wr=8 rd=8 | upd8=0x20d06 wr=262 rd=6 diff=256`**；`DQM global tokens=0x124 pushed=0x580(1408) popped=1408 queued=0`；P139 `qok=1 q268=0x808 pend=0 qdqm=0`；earlytrace dump done。
- `live[timer] various[6]=4 (CPU_RX_FEED_RING_CONGESTION)` 从 ~61 s 持续到 165 s（dmesg 48 次），**未消失/未下降**；无任何 `bcm_gbpm`/`gbpm` 行（dmesg 窗口/console 关键计数中 `bcm_gbpm=0`）；无 oops/panic/WARN/mmcblk/EXT4，`rx_drop/rx_ovfl/tx_drop=0`。
- **判定 C1-param：预期未全部成立。**
  - “feed fill calls/filled 同步健康增长” **不成立**：stage3 `calls=769/filled=31`，负载后 `calls=5735/filled=43/short=5735`，idx=458/426；filled 仅 43，绝大部分 fill 仍是 short；虽然 `feed_entries=2048` 已被模块接受（loaded 行与 post-rx idx 0/2047），但未出现健康填充。
  - “`various[6]` congestion 消失/下降” **不成立（仅部分相对 p140 低）**：全程 residual `various[6]=4`；对照各轮（行数/值）：p140=17(8 行)、p142=1(7)、p144=4(6)、p145=4(24)、p146=6(16)、p147=3(6)、p148=1(6)、p149=2(6)、p150=2(51)、p151=4(49)、p152=2(7)、p153=2(7)（各轮 host 压力/ring34 不同，不可直接横比，但 p151 本轮的预期“消失”未出现）。
  - “ring3 RX 正常、auto-reply/TX 正常” **成立**：ring3 pkts=458（idx 202/202 回绕）、IRQ39=358（postcheck 386）、RX#32 正常、tx_test 8/8 errors=0、host ARP/ICMP 回复 108/128、lport 无丢包；`rec17/18` 仍 0（与基线一致）。
  - 无 gbpm 行可统计（0 行）；`P139 q268=0x808`、`q256=0x808`。

### 3.11 p152 = DP2 回归 + feed 新计数验证（新 ELF）

- 配置/工件：`port/owrt-test/k618p152.elf` = `/mnt/c/tftproot/k618p152.elf`，sha256 `0e3747588d0c370dacada62076ea9b40a026d4f14a6ae9c2a04aff347b53faed`（与 p140 不同，repack slack 35,844 B；细节 `port/owrt-test/p152-build.txt`）；dtb `621fdcc94c82684f4c4a5bf59a97e72b30a73cd6d732ca8e8219a3e54f63cf15`。`p152_run.py` 默认参数 = p140 基线（`lport_ports=0xf rx_budget=16 dump_limit=32 max_pkts=64 diag=1 recycle_rings=1 ring34=1 feed_entries=2048 diag_ms=2000 tcam_trap=2 def_flow=1 def_flow_action=2 early_trace=1`，p5 `link_cfg=0 phy_init=0 phy_poll=0`）；host ARP 20/1000 ms + ICMP 5 + Hold 46 s；沿用 p140 单次 stage3+15 s dump（无窗口），runner sha256 `a8ba1709e4fda8a32c049bf7fca1320ca88efabc605cc8640f4e4dcc474f828c`。
- 冷启与零 eMMC：19:18:01 起冷启 `TAG=p152 p125_boot.py`（`booted True panic False`）；串口 `uname -r=6.18.69`，cmdline 同前；`board-p152.log` 中 `mmcblk/EXT4/root=/dev/mmcblk`=0。模块 loaded `m3-2026-12-26-p152` @35.412653（`feed_entries=2048`，`early_trace=1`，`link_cfg=0`）；earlytrace ARMED +2.73 s；stage3 complete @55.19 s（+5.25 s）；tx_test `done sent=8/8 total_tx=12 errors=0` @51.925 s。
- 运行（19:18:17–19:19:22）：console 248,748 B；dmesg 104,189 B（`<128 KiB`，头为 p139_dump start、尾为 live timer @76.6 s，含完整 P139/early dump）；无 overflow/oops/panic/WARN。final-state：`RC=0`；IRQ `36:0 39:30 40:0 52:0 53:0 54:0`；`uptime 88.86 327.79`。postcheck（uptime 2:49）：`39=30` 其余 0、printk `1 4 1 7`、`ignore_loglevel=N`、`xrdp_m3_probe 909312`。HA off + 14 s：entity off、W=0 mA=0、sibling off（首查 `switch_p_7_1=on` 后恢复）、board closed/ping FAIL。
- **新 feed 计数（DP2）**：
  - create：`feed: create feed_entries=2048 chosen_entries=2048 base=0xb780000 prefill_est=2047 queued=2047 buff_err=0 gbpm_total=32768 gbpm_avail=30720`；`feed: kthread xrdp_m3_feed created (ring16 entries=2048)`；`first fill failure calls=1 rc=0 last_rc=-18 queued=2047 entries=2048 base=0xb780000 buff_err=0`。
  - post-rx：`calls=3 ok=0 full=3 nomem=0 other=0 short=3 filled=0 min_queued=2047 queued=2047 gbpm_avail=30720`；post-lport：`calls=34 full=34 filled=0 queued=2046`。
  - stage3：`ring0=64 irqs=30 | ring3 idx=64/169 pkts=64 irqs=30 | feed16 idx=169/128 calls=708 filled=129 short=708 ier=1`；detail `calls=709 ok=0 full=709 nomem=0 other=0 short=709 filled=133 min_queued=2011 queued=2011 buff_err=0 gbpm_total=32768 gbpm_avail=30588`。early-dump（+32.6 s）：`ring0=64/30 | ring3 idx=64/205 pkts=64/30 | feed16 idx=205/168 calls=1338 filled=169 short=1338`；detail `calls=1338 ok=0 full=1338 nomem=0 other=0 short=1338 filled=169 min_queued=2011 queued=2011 buff_err=0 gbpm_total=32768 gbpm_avail=30556`；`rec17/18` written/read/freed/alloc_fail/queued/irqs 全 0。
  - `various[6]=2 (CPU_RX_FEED_RING_CONGESTION)` 7 次（60.03–76.61 s）；`q268=0x909 wr=9/rd=9`、`q256=0x101 wr=1/rd=1`（stage3 与 early-dump 同），`upd8` stage3 `wr=259 rd=3 diff=256`、early `wr=263 rd=7 diff=256`；但 P139 state @65.667 s 报 `q268=0x00000000`，2.5 s 后 early-dump 为 `0x909`（瞬态快照，不能单点判路径）。
- 功能面：RX#32 全 `ring=3 vport=2(LAN1) src_port=43 reason=16`；auto-reply 4（ARP×2+ICMP×2）；tx_test 8/8 total_tx=12 errors=0；tx_test `bbh_tx[1] ddrpd=12`；host cap `ARP20 elapsed=33397 ms burst=37129 hold=46001; host_req_to_board=35 board_reply_to_host=2 host_reply_to_board=8 host_icmp_req=10 board_icmp_reply=2 board_mac_any=30 line_count=79`；lport[1] 无丢包/错包。
- **判定 DP2：回归通过；GBPM 耗尽假说被 p152 新计数证伪。** `ok=0/full=1338/short=1338` 在 ring 已预填 2047/2048 时是正常的“本次 `fill_feed_ring` 未达预算、以 ring-full `-18` 收尾”语义（源码 `xrdp_m3_probe_main.c:3408-3445`：`rc==1024`→ok；`last_rc==BDMF_ERR_NO_MORE`→full+short），不是 GBPM NOMEM：`nomem=0 other=0 buff_err=0`，`gbpm_avail=30556/32768`（仅比 create 30720 少 164）；`filled=169` 才是实际新填描述符。p152 与 p140 功能计数同量级但有差异：p140 early `ring0=64/23, ring3 idx64/207, feed calls=1395 filled=174, q268=0x101 q256=0x0, various[6]=17(8 行)`；p152 `ring0=64/30, idx64/205, calls=1338 filled=169, various[6]=2(7 行)`；不能把 calls/filled 直接当异常判据。q268/q256 在 p152 三个阶段间翻转，印证单次 P139 `q268` 快照失真。

### 3.12 p153 = PH2：`lport_ports=0x2` + `link_cfg=1 phy_init=1 phy_poll=30 phy_wait_ms=45000 phy_poll_interval_ms=100`

- 配置/工件：复用 p152 新 ELF/dtb 复制为 `/mnt/c/tftproot/k618p153.{elf,dtb}`（sha256 elf `0e374758…faed`、dtb `621f…cf15`）；`port/owrt-test/p153_run.py` 由 `p152_run.py` 仅改 TAG=`p153`、P1 `lport_ports=0x2`、P5 `link_cfg=1 phy_init=1 phy_poll=30 phy_wait_ms=45000 phy_poll_interval_ms=100` 及标记，其余同 p152（`FEED_ENTRIES=2048 max_pkts=64 ring34=1 tcam_trap=2 def_flow=1 def_flow_action=2 early_trace=1 diag_ms=2000`；host ARP 20/1000 ms + ICMP 5 + Hold 46 s）；runner sha256 `9fc852d3f9760b7e94a60527c17d8793b68d23a8a0a9f1acaf0ac5f5bfc9a6fc`。
- 冷启与零 eMMC：19:25:24 起冷启 `TAG=p153 p125_boot.py`（booted、panic False）；串口 `uname -r=6.18.69`、cmdline 同前；`board-p153.log` 的 mmcblk/EXT4/root 检查=0。运行 19:25:45–19:26:49（GO 19:25:51）；模块 loaded @38.414793 打印 build tag `m3-2026-12-26-p152 loaded`（同一 ELF），参数 `link_cfg=1 diag=1 feed_entries=2048 def_flow=1 action=2 tcam_trap=2`；earlytrace ARMED +2.64 s；`tx_test done sent=8/8 total_tx=12 errors=0` @58.365 s；console 248,965 B；dmesg 116,960 B（清空后含 P139/early dump 与 live timer @67.3–79.8 s，`<128 KiB`）；无 oops/panic/WARN。final-state：`RC=0`；IRQ `36:0 39:23 40:0 52:0 53:0 54:0`；`uptime 91.83 339.88`。postcheck（uptime 3:13）：39=23 其余 0；printk `1 4 1 7`、`ignore_loglevel=N`、`xrdp_m3_probe 909312`。HA off + 14 s：entity off、`V=236 W=0 mA=0`、sibling off、board closed/ping FAIL。
- **PHY/link 时间线（uptime s）**：
  - 42.839 LPORT bring-up start；42.851 `mac_dev_add(LPORT=2, port=1, GPHY=8) ok rc=0`（仅 port1）；`lport[0]/[2]/[3] no mac_dev handle in this load`；42.966 `phy_driver_init(EGPHY) rc=0`；42.971 PHY bring-up start `port=1 addr=2 EGPHY(5) GMII(3)`；30 次 100 ms poll 全 `link=0 speed=unknown duplex=unknown`（MDIO before: reg0=0x1140 reg1=0x79c9 reg9=0x0e00 reg25 AUXSTAT=0x0000）。
  - 46.525 `lport: port1 PHY bring-up rc=0 (non-fatal)`；46.531 `LINKCFG port=1 skipped: PHY link=0 (pending async link wait)`；46.538 `LINKCFG attempt 1/3 failed rc=-11`；46.546 `EGPHY ... Link Down: async wait armed wait_ms=45000 interval_ms=100`；46.554 `link_cfg pending PHY link (async watcher rc=0)`；46.5687 `LPORT bring-up done rc=0 (added=1 enabled=1)`；46.5739 `stage3 complete: RX ready + LPORT bring-up OK`。
  - **47.1477 async watcher**：`EGPHY port=1 addr=2 Link Up polls=1 elapsed_ms=602 speed=1000 duplex=full pause rx=1 tx=1 read_status_rc=0 AUXSTAT19=0x871f(rc=0)`；47.186 `LINKCFG disable rc=0`；47.227 `cfg_set speed=3(1000) duplex=2(full) rc=0`；47.247 `pause_set rx=1 tx=1 src=20:78:52:c9:7d:3c rc=0`；47.268 `enable rc=0 xlmac_rx_max_size=1522`；47.288 `LINKCFG port=1 done rc=0`；**47.2927 `EGPHY port=1 addr=2 Link Up + LINKCFG done rc=0 speed=1000 duplex=full pause rx=1 tx=1 xlmac_rx_max_size=1522`**。DIAG `phy_scan`（62.14–）复核 port0/addr2 `link=1 id=0xae025381 reg1=0x79e9 obj_link=1 status_obj link=1 speed=1000 duplex=full pause rx=1 tx=1 AUXSTAT19=0x871f`。
- **port0 未动/端口状态**：仅 `mac_dev_add` port=1；`lport[1] stats`（58.95/61.48/62.09）`rx_pkt=42946→42953→42954`、`rx_uc=42604 rx_mc=264→268 rx_bc=78→82`、`tx_pkt=42606 tx_byte=2738646 tx_uc=42597 tx_bc=9`；所有 rx/tx fcs/ovfl/under/over/jabber/fifo/drop/err=0；`lport[0]/[2]/[3] no mac_dev handle`。`DIAG phy_scan` 顺带扫到 addr2 link=1 只是只读复核，不是 port0 bring-up。
- **数据面**：RX#32 全 `ring=3 vport=2(LAN1) src_port=43 reason=16`（最后 @48.958）；auto-reply 4（ARP×2+ICMP×2）；tx_test 8/8 total_tx=12 errors=0；tx_test `bbh_tx[1] ddrpd=12`；stage3 `ring0=64 irqs=23 | ring3 active=1 idx=64/181 pkts=64/23`；early-dump `idx=64/203 pkts=64/23`；feed stage3 `idx=181/135 calls=869 filled=136`（detail `calls=871 full=871 filled=136 min_queued=2002 gbpm_avail=30579`）→ early `idx=203/157 calls=1298 filled=158`（`full=1298 filled=158 min_queued=2002 gbpm_avail=30579`）；`q268=0x909/q256=0x101`（stage3）→ P139 `q268=0x808` → early `q268=0x101/q256=0x909`；`various[6]=2` 7 次（dmesg 67.3–79.8 s）；`rec17/18=0`。host cap：`ARP20 burst=36853 hold=46002; host_req_to_board=33 board_reply_to_host=2 host_reply_to_board=8 host_icmp_req=9 board_icmp_reply=2 board_mac_any=29 board_req_any=8 line_count=76`。
- **判定 PH2：成立（异步链路完成）；但 `LPORT bring-up done`/`stage3 complete` 不能当 link up 判据。** 30 次固定 poll 仍全 link=0，其后 `LPORT bring-up done rc=0` 与 `stage3 complete` 在 46.57 s 打印，而 link 到 47.1477 s 才由 async watcher 发现并在 47.2927 s 完成 `LINKCFG done rc=0`；watcher 仅 1 次 poll（`polls=1 elapsed_ms=602`）、发现 link 总耗时约 4.18 s（42.97→47.15）。`lport_ports=0x2` 安全：只起 port1，port0 无 handle、未初始化；`lport[1]` 收发与丢包/错包全正常。失败路径（45 s 仍无 link 的回滚）本轮未触发，未验证。
- 异常/限制：`bgw_mdio_set_and_wait LPORT MDIO interface is not ready` + `lport_mdio22_rd LPORT MDIO transaction failed` 在 p153 console 共 68 行（42.86–42.89 首段 2 对；62.25–63.17 `DIAG phy_scan` 扫 absent addr 时 30+ 对）；p147=60、p152=68 行同样存在，属既有 DIAG 只读扫描噪声，不影响 PHY bring-up（bring-up 30 次 poll 均 rc=0）。`LINKCFG attempt 1/3 failed rc=-11` log 是 pending async 前的预期尝试，不是最终失败。

## 4. 假设判定汇总

| 假设/问题 | 结论 | 本轮证据 |
|---|---|---|
| A1：p140 闭环是否依赖 TCAM/def_flow | **不依赖（成立）** | p142 全 `reason=16`、auto-reply、tx 8/8，且日志显式 ignored/control-run |
| A4：vport miss 动作语义 | **保守分支成立；主分支待测** | p143 `sa_miss=0` 使 reason 16→17（DA-miss TRAP），帧仍到 ring3；`sa_miss=2/da_miss=2` 未测 |
| A2：ring34=0 旧 ring0/q256 映射 | **成立（64 包内）** | p144 RX#32 全 `ring=0 reason=16`，ring0 pkts=64/IRQ36=29，ring3/4/feed 未启用，auto-reply/TX 正常；>64 溢出未测 |
| A3：max_pkts=0 无 mask 压力 | **成立** | p145 host ICMP 124/124 回复、ARP 114/131（17 个在 up 前窗口）；IRQ39 170→301；`various[6]=4` 出现 |
| A5：TX 100 突发 | **成立** | p146 100/100，errors=0，pddrop/msgdrop=0；host 100/100 replies；ring3 回绕 10/10（>256 无 errs）；FPM 真回收待 C4 |
| A6：PHY/link 生产路径 | **部分成立；link_cfg 未成功判据** | p147 `lport_ports=0x2` 只起 port1，port0 未动；PHY 两轮 30 poll 全 link=0，无 `link=1 speed=1000 duplex=2`；稍后 phy_scan 才 link=1/obj_link=0；数据面仍通 |
| D1/U1（trap 归因） | **进一步坐实：vport miss trap**，TCAM 规则无证据 | p141/p142/p143 三者 reason 16/16/17 的跳变只随 `vport_sa_miss` 改变；TCAM 是否命中仍无任何证据（C2 仍待做） |
| D3（feed ring 填充坏） | **仍存在** | p145/p146 `filled` 远小于 `fill calls`（p146 stage3 838 calls/30 filled；p145 stage3 0 filled），`feed_rw=0x0`，load 下 `CPU_RX_FEED_RING_CONGESTION`=4→6；recycle17/18 IRQ53/54=0 |
| U3（lport 43k vs CPU 64） | **部分解释：计义不同** | lport[1] 计全部端口流量（rx_pkt≈42.9k），CPU 只计 trap；精确差值/是否另有丢包仍需逐口对账 |
| U8（ring0 容量） | **64 项内可用；超 64 未测** | p144 ring0 pkts=64/irqs=29；`max_pkts=64` 正好 mask，未见溢出 |
| U13（PHY/link 首测） | **首测完成：固定 poll 窗口内 link=0；port0 安全** | p147 PHY 日志与 `phy_scan` 时间差；port0 未初始化 |
| A4b：vport SA/DA miss 全 FORWARD | **成立** | p148 sa/da miss=0 + tcam_trap=0 def_flow=0：RX#=0、ring0/34=0、q256=0、feed filled=0、IRQ 全 0、cap board reply=0；tx 8/8 |
| A4c/D7：vport 不 trap + def_flow=1 action=2 | **交付成立；q268 路径被证伪** | p149 RX#32 reason=58、ring0=64、feed filled=145、auto-reply 4；early-dump `q268=0x0` vs `q256=0x808 wr8/rd8` |
| A2b：ring34=0 + max_pkts=0 长时压力 | **低速率长时成立；>64 突发未测** | p150 ring0 172→448 包、IRQ36 110→363（postcheck 391）持续、feed16 stop=1、无 ovfl/drop；host ARP 约 0.93 s/包 |
| C1-param：feed_entries=2048 | **部分不成立** | p151 `filled=43/calls=5735`、`various[6]=4` 持续、无 gbpm 行；ring3=458/IRQ39=358/自动回复/ TX 8/8 正常，rec17/18=0 |
| DP2（新 feed 计数/回归） | **成立；GBPM 耗尽假说证伪** | p152：`nomem=0 other=0 buff_err=0 gbpm_avail=30556/32768`、`full=short=1338` 为 ring-full `-18` 收尾；`filled=169` 实际新填；create 预填 `queued=2047/2048`；功能/抓包与 p140 同 |
| PH2（异步 PHY/link_cfg） | **成立（link_cfg 最终 rc=0）** | p153：30 次固定 poll link=0 → async armed → 0.63 s 后 `EGPHY Link Up polls=1 elapsed_ms=602`，`LINKCFG done rc=0 speed=1000 duplex=full pause rx=1 tx=1 xlmax=1522`；`lport_ports=0x2` 仅 port1，数据面正常；失败 45 s 路径未触发 |
| P1a：WAN port0 + netdev_mode=0 | **成立；CFE 不能走 port0；port4 0x13 超时刷屏** | p189a：port0 Link Up 1000/full、link_cfg rc=0、LPORT added=3/enabled=3、tx 8/8、auto-reply 23、ICMP 14/14、IRQ39=269、无 Oops；`set_port 0`→`ldt CFE error -21`/`Invalid port 0`；port4 30 s MDIO 超时，TX 记在 `bbh_tx[4]` |
| P1b：m3lan0 netdev_mode=1（0x13） | **成立（手动配 IP/桥接/m3lan1 回归通过）** | p189b：m3lan0/m3lan1/m3lan4 注册，m3lan0 carrier=on；fw4 默认 reject 致首次 host→board `Destination port unreachable`，临时 nft accept 后双向 5/5；br-wan 桥接 3/5（首 2 丢）、board 3/3；m3lan1 2/4（首 2 丢）+4/4；两轮 HA off 后 metering W=6 |
| P2：p190 生产 overlay（LAN 默认，autoload） | **通过；DIAG tx 刷屏与 m3lan4 carrier 矛盾待修** | p190：m3lan0 7d:37/m3lan1 7d:3c/m3lan4 7d:3e/br-lan 7d:3c，192.168.1.77/24，brif 含 m3lan0/1/4+wl0/1/2；if14→.1.77 5/5（ARP reply 源 7d:3c）、反向 5/5、DHCP 发 .1.171、hostapd×3 ENABLED、if20 .1.105 回归 5/5、IRQ36=3393、0 Oops；dmesg 被 DIAG tx 1139 行占满；m3lan4 sysfs carrier=1 与日志 up=0 矛盾 |
| P2：p190w WAN=m3lan0 生产 overlay | **通过（WAN 192.168.77.1 双向/防火墙/回归均正常）** | p190w：m3lan0 .77.1/24（WAN）、br-lan .1.77/24（m3lan1/m3lan4/wl*）；if14 .77.2↔.77.1 5/5、反向 5/5、ARP 10/10 源 7d:37、ICMP 15/15；SSH/HTTP 被 wan REJECT；udhcpc broadcast DISCOVER×3；if20 .1.105 回归 5/5；port4 timeout 64.7 s；DIAG tx=649；0 Oops；HA off W=11 |
| P3：p191（LAN 默认 + 修复） | **通过** | `k618p191.elf` md5 `2362d6e8…`：DIAG tx=0/auto-reply=0（dmesg 1589 行，无 Oops/BUG/panic）、`p125_boot` 自动回车生效（enter@119..135，booted True）；if14/if20/反向 ping 5/5、ARP 10/10 源 7d:3c、ICMP 15/15、DHCP 租约 .1.171、hostapd×3 ENABLED；m3lan4 实测 `PHY addr=30 link=1 speed=5000`、carrier=1（与日志一致但非预期 0，待确认台架 5G 模块/AE）；MDIO 错误仅 1 行（未触发 30 s 超时）；dmesg 可见 dhd 既有 WARN（12 条，非回归）；HA off W=12 |
| P3：p191w（WAN=m3lan0 + 修复） | **通过** | `k618p191w.elf` md5 `98a23393…`、DTB 复用 p190：m3lan0 .77.1/24（WAN，不在 br-lan）、br-lan .1.77/24（m3lan1/m3lan4/wl0/1/2）；if14 .77.2↔.77.1 5/5、反向 5/5、ARP 10/10 源 7d:37、ICMP 15/15、TCP22/80=False、DHCP DISCOVER×3、if20 .1.105 回归 5/5、hostapd×3 ENABLED；DIAG=0、auto-reply=0、MDIO 错误=1、dhd WARN=6、0 Oops；m3lan4 link=1 5000/carrier=1 同 p191；最终 postcheck 串口截断未重取；HA off W=12 |
| DP4-TX：p192（0x13，m9_tx_test / m9_tx_fpm，netdev_mode=1） | **TX/并发通过；BBH 0↔4 互换与 RX 停止为重大风险** | p192：debugfs 就绪；port0/1/4 小批 8/8、800×60B、160×1500B、1600 并发全部 sent=req failed=0 alloc_fail=0；FPM alloc_ok=5562、invalid_frees=0；**bbh_tx[0]↔bbh_tx[4] 计数互换**（port0 记入 bbh4，port4 记入 bbh0）；并发 ping 14/20（30% 丢包）；测试后段 host↔board ping 断、IRQ36 停 391、m3lan1 RX 停 1301、br-lan RX 224，板 TX 仍增、无 Oops → 根因指向默认 `feed_entries=2048 + recycle_rings=0` RX 预算耗尽，需 `recycle_rings=1` 复测；注入 ARP 默认 `board_ip=192.168.1.254` 污染 host ARP；HA off W=11 |
| DP4-TX：p192m（0x1f，5 口无 PHY，m9_tx_test / m9_tx_fpm） | **通过（0↔4 映射与 read-clear 异步同 p192）** | `k618p192m.elf` md5 `09a1ac92…`：`netdev ready mask=0x1f ports=5`、tx ready port0..4、LPORT added=5/enabled=5、m3lan0..4 注册(carrier off)、无 Oops（dhd/dev_addr_check 既有 WARN 6）；每口 8/8 与 400/400 sent=req failed=0 alloc_fail=0；port1 bbh1 精确 +8/+400，port2/3 分次回读合计≈400，port0/4 延续 0↔4；txp sent=1224/816/824/824/816、FPM alloc_ok=4504 alloc_fail=0；`m9_tx_fpm` 实测无 BBH_TX 段（文档不符）；HA off W=10 |
| DP4-TX 复测：p194（0x13，`recycle_rings=1`，m9_tx_test / m9_tx_fpm） | **通过：`recycle_rings=1` 修复 RX 停止；BBH 标签正确；负 delta 仍可复现** | `k618p194.elf` md5 `7a43723c…`；ring17/18 entries=16384、kthreads rec=on/feed=on + 20ms fallback；tx_test 源 MAC 取 lport（p0 7d:37/p1 7d:3c/p4 7d:3e），board_ip=.77；port0/1/4 8/8 与 400/400 sent=req failed=0 alloc_fail=0；`bbh_tx[4]/[1]/[0]` ↔ port0/1/4 标签正确；p1 小批仍 -152（复跑 -129，read-clear delta 缺陷），大批 p0 +126/p1 +243/p4 +400；10 min host ping **618/618（100%）**、板 ping **600/600（0% loss）**、两次 1600 帧突发全部 sent=1600 failed=0，IRQ36 322→1871、m3lan1 RX 486→3032、br-lan 471→3017、FPM alloc_ok=6873 alloc_fail=0、0 Oops；host ARP 学 .77=20-78-52-C9-7D-3C、无 .254 污染；HA off W=0 |
| DP4-TX 复测：p194m（0x1f，5 口无 PHY，m9_tx_test / m9_tx_fpm） | **通过（5 口标签 0..4 全部正确、增量非负）** | `k618p194m.elf` md5 `552e62f3…`；`lport_ports=31 nd_lport_mask=31 netdev ready mask=0x1f ports=5`、LPORT added=5/enabled=5、tx ready port0..4；干净基线 FPM alloc_ok=0；每口 8/8 `bbh_tx[4,1,2,3,0]` 均 **+8**（p2/p3 lport MAC 7d:3b/7d:3a）；每口 400/400：p1 +400、p4 +400，p0/p2/p3 回读 +127/+128/+127（部分读数），FPM alloc_ok=2040 alloc_fail=0、txp0..4 sent=408 errors=0；0 Oops；postcheck uname 6.18.69/cmdline root=/IRQ36=137；HA off W=4 |

## 5. 异常、限制与风险

1. **dmesg 环形缓冲溢出（p145/p146）**：`diag_ms=1000` + `live[timer]` 每秒大量行 + auto-reply 行，在保存前刷爆 128 KB（p145 128,873 B；p146 128,808 B）。后果：预清空后触发的 `P139 p139_dump` 与 `earlytrace result(pre-stop/post-stop)` 行丢失；p145 runner 的 `earlytrace dump done` 也未见（可能打印被 quiet/时序吞掉）。实际业务结论不受影响（IQR/IRQ/TX/host 抓包独立可证），但 U3/ring 对账的精确 `idx/widx` 证据不足。**建议**：负载轮把 `diag_ms` 上调（如 5000–10000）或专项只触发 `p139_dump`/early dump 前后清空 dmesg，降低 `live[timer]` 刷屏；或在 runner 中暂存到串口/console 而不是依赖 klog ring。
2. **HA off 后 metering 短暂非 0（p145/p146/p147 期间）**：entity `on_p_2_1=off`，board 端口 closed/ping FAIL，`/mnt/c/temp/serial.log` mtime 停在 off 前；但 18:15–18:27 轮询时 metering 显示 `V=236 W=5 mA=21`（siblings 显示 `switch_p_7_1=on`，p142–p144 时为 off）。**18:31:45 最终复查已恢复 `V=236 W=0 mA=0`**，说明 W=5 是暂时/残留计量（或同表计瞬时负载），不是持续故障。结论：socket 确实处于 off、板子不再响应；断电判断应以 entity off + 板端 port/ping + serial 静默为准；可请台架确认 W=5 暂时值的来源，但当前已 W=0。p146→p147 冷启也在该状态后成功完成。
3. **p147 PHY link 竞态/时序**：见 §3.6；`phy_poll=30` 两轮共 ~6.6 s 内 link=0；t≈78 s 时 `phy_scan` 读 port1 addr2 `reg1=0x79ed`（bit2=1）且 `obj_link=0`。可能轮询过早或 poll 读取路径与 phy_scan 不同；此外 `link_cfg` 在 link=0 时仍 rc=0（non-fatal），没有显式 LINKCFG 失败日志。需要在 WP8 里明确“link 成立”的判定字段并避免 non-fatal 掩盖失败。
4. **p147 `lport_ports=0x2` 安全性验证**：只 `mac_dev_add(LPORT=2, port=1, GPHY=8)`，`lport[0] no mac_dev handle`；CFE/TFTP/管理口未受影响（测试期间 host 仍在 if20 1 Gbps Up，无失联）。后续扩展到 port0 需单独批准与恢复演练（报告 R6）。
5. **autoreply 计数口径**：console 行在 runner quiet（printk `1 4 1 7`）后被抑制，且不同轮 host ARP/ICMP 数量/时序不同；p145 的 76 条 console auto-reply 只是 quiet 前，真实 host 抓包为 238 条 board 回复（114 ARP+124 ICMP）。判定 auto-reply 应以 host pktmon 的 `board_reply_to_host`/`board_icmp_reply` 或 quiet 前/全量 console 结合为准。p145 ARP 114/131 与 p146 ARP 12/26 的未回包部分是 LPORT bring-up 前的请求（或首次解析窗口），不是 mask 丢包（p145 无 mask；p146 ICMP 18/18 全回）。
6. **earlytrace 计数器口径**：全部正常轮 `result(pre-stop) total_cnt=0 est_total_from_cycles=4294967294`，但 `rnrtrace dump done 128/128` 与 32 个完整循环（FW pc8→t13 0xd94→DMA RD pc0x1000→t13 0xe68）均正常；该 `total_cnt=0` 很可能是采样/计数器启用时序或读清语义，不应作为“trace 没运行”的判据（需静态确认）。
7. **其它**：p145 `sleep: invalid number '0.5'`（busybox sleep 不支持小数，仅影响补采脚本等待，不影响结果）；所有 runner 的 `P14N` 标记与参数替换已核对；本批未做源码修改、未 rmmod、未写 eMMC。
8. **p150/p151 dmesg 窗口**：`p150_run.py` 改为负载中每 8 s `dmesg -c` 窗口并在 capture 结束后再触发 P139/early dump；p150 窗口完整（w00=124,119 B，首行即模块 loaded，w99=109,117 B）。p151 w00=127,937 B 已触及 128 KiB klog ring，**丢失 36.5–39.9 s 的最早 dmesg 行**（`module loaded`/`earlytrace ARMED` 仅存于串口 console）；w01–w10 每 8 s 40.9–55.6 KB 正常，w99=102,169 B。读取 p151 dmesg 对账时不要用 w00 证明最早阶段日志缺失；console 904,132 B 仍完整。
9. **p150 IRQ 注册**：`ring34=0` 时 39/40/52/53/54 未注册（postcheck 只出现 `36: 391`），与 p144 一致；不能把“无 39 行”理解为丢中断，它是未创建 rx3/rx4/feed/rec 中断对象。
10. **host 压力实际间隔**：p134_arp.ps1 每轮 `ping -n1 -w200` 执行开销使 `ARP_GAP_MS=250` 实际约 0.93 s/包（p150 120 轮 112.1 s；p151 112.6 s），因此 p150 的 448 包是低速率累计，不能证明 >64 突发溢出/丢包；p150 `HOLD_MS=45000` 也在 burst 结束前已超时（Hold=113.38 s 仅随 burst 结束）。后续 >64 突发需直接快速发包（不走逐次 ping 或并行）。
11. **p151 feed/C1 观察**：`feed_entries=2048` 已被加载（post-rx idx `0/2047`），但 `fill calls` 与 `filled` 分别为 5735/43、`short=5735`，`various[6]=4 (CPU_RX_FEED_RING_CONGESTION)` 全程存在；console 与 dmesg 均无 `bcm_gbpm`/`gbpm` 行（0 行）。p151 postcheck IRQ39=386 比 early-dump 时的 358 多 28（uptime 5:11，capture 已结束），原因未定位（可能有残留背景/收尾帧；`printed=32` 上限后不再打印 RX#），不影响 feed/C1 主要结论。`rec17/18` 仍 freed=0/irqs=0。
12. **p148–p151 HA off / 板状态**：每轮 postcheck 后 `hap.py off` + 12 s；p148–p151 最终 status entity off、W=0 mA=0、board 端口 closed/ping FAIL（p151 首次 14 s 时曾短暂 `W=6 mA=25` 且 sibling `switch_p_7_1=on`，约 10 s 后复查恢复 `W=0 mA=0`、sibling off，与 §5.2 同源）。当前板子 off。
13. **p152/p153 dmesg 口径**：p152 沿用 p152/p140 runner 在 dump 前清空 dmesg，saved dmesg 含 P139/early dump 与 post-clear live timer（104,189 B）；p153 runner 在 19:26:24 清空 dmesg（丢掉实时 PHY/Link Up/RX#/tx_test 的 printk 副本），saved dmesg 116,960 B 仅含清空后的 live timer + P139/early dump，因此 p153 的 `Link Up`/`stage3`/`RX#`/`tx_test` 必须从 `p153-insmod-console.txt`（248,965 B，完整）取，不能以 `p153-dmesg.txt` 缺失判为未发生。两轮均无 128 KiB 溢出、无 oops/panic/WARN。
14. **PH2 观测粒度/QA**：`LPORT bring-up done rc=0`（added=1 enabled=1）与 `stage3 complete: RX ready` 在 46.57 s 打印时 link 仍为 0（47.15 s 才异步 Link Up）；即原有 stage3 判据不包含 PHY link。`lport[1] stats` 无 `rx_err`/`tx_drop`，且 `tx_test done`（58.3 s）在 link up 后 11 s。PH2 ELF 的 build tag 仍是 `m3-2026-12-26-p152`（因复用同一 p152 ELF），不是异常。`bgw_mdio_set_and_wait` 68 行为 DIAG phy_scan 扫 absent addr 噪声（p152 同 68、p147 60）。
15. **PH2 失败路径未测**：本轮 link 在 0.6 s 内恢复，因此 `phy_wait_ms=45000` 超时、失败回滚/`LINKCFG` 3 次重试耗尽、PHY 掉链后重连均无证据。`cfg_get rc=-1 (ignored)`、`PHY bring-up rc=0 (non-fatal)`、`attempt 1/3 failed rc=-11` 表明初始失败被记录后由 async watcher 接管；若链路 actually down，需另测 45 s 超时行为与 `phy_poll_interval_ms=100` 的轮询开销。
16. **postcheck.py 文件覆盖**：`port/owrt-test/postcheck.py` 写死标记 `POSTp142` 与输出文件 `logs/p142-postcheck.txt`；p143–p153 每次运行都覆盖该文件，因此当前 `p142-postcheck.txt` 内容是 p153 的最后一次结果（已另存 `p153-postcheck.txt`）。p142–p152 的 postcheck 值见对应逐行记录/本报告；未修改 postcheck.py 源码。**建议**把 postcheck.py 的保存名改为按 TAG 生成。

## 6. 下一步建议

1. **A4b（补报告主分支）**：`vport_sa_miss=2 vport_da_miss=2`（host action）+ 可选 `vport_sa_miss=0 vport_da_miss=0`；基线 `tcam_trap=0 def_flow=0`；用 `dump_limit=32 diag_ms=2000` 避免 dmesg 溢出；观察 RX 是否离开 ring3 进入 q268/copy、q268 `pdfifo wr/rd` 与 `copy_pd valid`、reason 16/17/？、auto-reply/TX 是否还触发。这是 D1/D7 语义闭环的最后一格。
2. **A2b（ring0 超容量）**：`ring34=0 recycle_rings=0 max_pkts=0` + host 持续 ARP/ICMP；观察 64 项 ring0 是否 overrun/丢包、IRQ36 是否再武装、ring0 idx 与 q256 pdfifo；同时记录 `lport[1]` stats 与 CPU 对账。`diag_ms=2000` 或更低频、不要把 `live[timer]` 刷爆。
3. **A6 后续（WP8 PHY 专项）**：
   - 把 `phy_poll` 加长到覆盖 autoneg 完成（先测 100–200 次或 10–15 s），或在第一次 `link=0` 后延时/重试再 `link_cfg`；打印实际 poll 时长与 `phy_scan` 复核时间；
   - 核对 EGPHY `addr=2` 的 link 位读取（为何 bring-up `poll` 读 0x79c9、约 15 s 后 `phy_scan` 读 0x79ed）、`phy_dev_init` 两轮与 `link_cfg` 的调用顺序；确认 `link=1` 后是否能打印 `LINKCFG rc=0 speed=1000 duplex=2`、XLMAC `RX_MAX_SIZE=1522`；
   - `lport_ports=0x2` 保持；port0 需另行批准。
4. **日志/测量改进**：对 `diag_ms=1000` 的压力轮，优先用 `p139_dump`/early dump 定点快照并清空前后 dmesg，或提高 `diag_ms` 到 5000；同时保留 console 全量（避免 quiet 后丢失 auto-reply 计数）；如需要 ring3 溢出精确认证，可在无 mask 压力轮专门用 `dump_limit` 较大 + `diag_ms` 低频。
5. **feed/D3**：静态 WP9 继续核对 `feed16 filled` 与 `fill calls` 的比值、`feed_rw=0x0`、recycle17/18 IRQ53/54 始终为 0 的原因，以及 load 下 `CPU_RX_FEED_RING_CONGESTION`（4→6）的触发条件；在 C 路线修 feed 之前，A3/A5 的“能收能发”只覆盖 ring3/tx 路径，不等于稳态生产可用。
6. **HA 表计**：请环境/台架确认 off 后 W=5 mA=21 的来源及 `switch_p_7_1=on` 状态；后续断电视觉确认继续以 entity off + 端口/串口静默为准。
7. **U3 对账**：获取 `lport[1]` 寄存器计数语义说明，或做一轮“无背景流”对照（隔离 host 只发 N 帧），把 `lport rx_pkt` 与 CPU `ring3 pkts`、host 帧数三者拆账。
8. **A2b 边界**：若需证伪/证实 U8“>64 溢出”，用非逐次 `ping -w200` 的快速 ARP/ICMP 突发（例如 200 帧/10 ms 级），观察 ring0 64 项 overrun、rx_drop、IRQ36 失能/再武装；现 p150 仅覆盖低速率长时。
9. **C1-param / feed**：`feed_entries=2048` 未使 filled/calls 健康（43/5735），且 `various[6]` 仍为 4；需结合静态报告核对 `fill calls/filled/short` 语义与 `CPU_RX_FEED_RING_CONGESTION` 置位条件，并确认是否存在 `bcm_gbpm` 日志开关（本轮 0 行）。`q268=0x808`/`q256=0x808` 在 p151 均增长，p149 仅 q256 增长，需在 wp 中与 default flow host-copy 路径对账。
10. **p151 dmesg 采集**：若后续负载轮保留 earlytrace/COPYSTATE 大量 printk，缩短窗口到 2–4 s 或提高 `diag_ms`/降低 dump，避免 w00 触顶丢失最早日志（或只保留 console 关键行）。
11. **DP2 feed 语义落地**：p152 已证明 `ok=0/full=short` 是 ring-full 语义、`filled` 是真实填充数、`nomem=0`、`gbpm_avail=30556/32768`；建议把 `feed first fill failure`/`calls/filled/short`/`gbpm_avail` 的读法写入 WP 报告，避免再把 `filled/calls` 低直接当成 D3 故障。仍需确认 `filled=169` 与 `ring0/ring3=64` 的逐包对账（为何 >64，是否预填/回收路径）、`min_queued=2011` 与 `gbpm_avail` 消耗，以及 `various[6]=2` 相对 p140=17 下降是否仅因 `feed_entries=2048`/时序；若需证明“ring-full 是正常稳态”，可加静态/计数说明。
12. **PH2 失败路径与判据**：p153 仅覆盖 link-up 成功路径。需另测（a）PHY 持续 link=0 时 `phy_wait_ms=45000` 超时后的 rc/回滚/日志；（b）link 掉线后 async watcher 重连/停止条件；（c）`lport_ports=0x2` 下 port0 的 `no mac_dev handle` 是否预期、port0 后续若需启用需单独批准。另建议给 `LPORT bring-up done`/`stage3 complete` 增加 PHY link 状态字段，避免把 bring-up done 误读为 link up（本轮 link 晚 0.58 s）；`postcheck.py` 固定文件名 `p142-postcheck.txt` 也应改为按 TAG 保存。
13. **p152/p153 观测**：p153 的 live 关键日志（PHY/Link Up、RX#、tx_test）被 `dmesg -c` 从 saved dmesg 清掉，只存 console；后续 PH2 轮如要离线 grep dmesg，应在清空前另存一份或不要清空。`postcheck.py` 的 `POSTp142` 标记/输出名需修正。

## 7. 证据路径与复现

- 冷启：`port/owrt-test/logs/board-p142.log` … `board-p147.log`（含 `booted True panic False`、串口 `uname -r=6.18.69`、零 eMMC 检查）
- 运行日志：`port/owrt-test/logs/p14N-insmod-console.txt`、`p14N-dmesg.txt`、`p14N-final-state.txt`、`p14N-run-console.txt`、`p14N-cap-report.txt`、`p14N-cap.etl`、`p14N-postcheck.txt`；p145 补采 `p145-supp-dump.txt`
- runner：`port/owrt-test/p142_run.py` … `p147_run.py`；工具 `postcheck.py`、`ser_cmd.py`
- 复现命令：
  - 冷启：`cd /home/enthlinn/BGW320 && TAG=p14N python3 port/owrt-test/p125_boot.py`
  - 运行：`cd /home/enthlinn/BGW320 && TAG=p14N python3 port/owrt-test/p14N_run.py`
  - postcheck：`TAG=p14N python3 port/owrt-test/postcheck.py`；随后 `python3 /home/enthlinn/bgw-cfe/work/immortalwrt-port/hap.py off`，等 12 s，再 `hap.py status`
- runner sha256：
  - p142 `d15011bd2c4c5b85f57264b77293f9a3b453054c251177be692771e0a4b1455d`
  - p143 `b0aad86e7c62184d38ce954a3c3df5de082d1be2fca10ac0d1dfbd68a6e1d8cc`
  - p144 `02de7e08bc9172e540bd3d91f2e53bd027c66fe88709bcca1ae404dc4f264cca`
  - p145 `112a739421396876fac63e48304f52b0fb245959e43d922d1cb30fdf9037b0e9`
  - p146 `c945d4a1f98f7f7b649ab055138003ad116c91941eb33014f424f01186b78dba`
  - p147 `163e847e63079fc9f7b5af48673290a0c5e53a519574ebb173935dbeb087e0ef`
  - p148 `780abbcf5b5fcd919a14c991b70ea909cfb1165371878c5a726e05e0acb9d57d`
  - p149 `2d64c2a07cb3d665892440e9d192436794549363aeb6ef453b8cbeaba650b5cf`
  - p150 `7cfbb6fb568a85248a1d68cbf66cd7a15d00385b765b7da947409fa8a5d21109`
  - p151 `6bed1103b806d36c3102cf3e58ec6ec0120b8a449ca7508fd861bc46e7fc735c`
- 追加验证路径（p148–p151）：`port/owrt-test/logs/board-p148.log` … `board-p151.log`；`p148/p149-insmod-console.txt`、`p148/p149-dmesg.txt`、`p150/p151-dmesg-windows.txt`、`p148–p151-final-state.txt`、`p148–p151-postcheck.txt`、`p148–p151-cap-report.txt`；runner `port/owrt-test/p148_run.py` … `p151_run.py`；TFTP 源 `/mnt/c/tftproot/k618p148.{elf,dtb}` … `k618p151.{elf,dtb}`（sha256 与 §0 相同）。
- 追加复现：
  - 冷启：`TAG=p14N python3 port/owrt-test/p125_boot.py`（或 p150/p151）；运行：`TAG=pNNN python3 port/owrt-test/pNNN_run.py`；postcheck：`TAG=pNNN python3 port/owrt-test/postcheck.py`；HA off：`python3 /home/enthlinn/bgw-cfe/work/immortalwrt-port/hap.py off` -> 等 12 s -> `hap.py status`。
  - p150/p151 runner 使用 8 s dmesg 窗口；p151 另含 `early_trace=1` 与 `feed_entries=2048`。
- 追加验证路径（p152–p153，DP2/PH2 新 ELF）：
  - 冷启 `port/owrt-test/logs/board-p152.log`、`board-p153.log`；运行日志 `p152/p153-insmod-console.txt`、`p152/p153-dmesg.txt`、`p152/p153-final-state.txt`、`p152/p153-cap-report.txt`、`p152/p153-cap-pktmon-utf8.txt`、`p152/p153-cap.etl`、`p152/p153-run-console.txt`、`p153-postcheck.txt`；`p152/p153` 的 postcheck 运行结果（p152 未另存独立文件，值见 §3.11；`p153-postcheck.txt` 为 tee 副本，`p142-postcheck.txt` 已是 p153 末次结果）。
  - runner：`port/owrt-test/p152_run.py`（sha256 `a8ba1709e4fda8a32c049bf7fca1320ca88efabc605cc8640f4e4dcc474f828c`）、`port/owrt-test/p153_run.py`（sha256 `9fc852d3f9760b7e94a60527c17d8793b68d23a8a0a9f1acaf0ac5f5bfc9a6fc`）；TFTP 源 `/mnt/c/tftproot/k618p152.{elf,dtb}`、`k618p153.{elf,dtb}`（elf sha256 `0e3747588d0c370dacada62076ea9b40a026d4f14a6ae9c2a04aff347b53faed`、dtb `621fdcc94c82684f4c4a5bf59a97e72b30a73cd6d732ca8e8219a3e54f63cf15`；`port/owrt-test/k618p152.elf` 同 elf；repack slack 35,844 B；详见 `port/owrt-test/p152-build.txt`）。
  - 复现：`TAG=p152 python3 port/owrt-test/p125_boot.py` → `TAG=p152 python3 port/owrt-test/p152_run.py`；p153 同样以 p153_run.py 运行（先复制 p152 ELF/dtb 为 k618p153.*）；每轮 `postcheck.py` 后 `hap.py off` 等 12–14 s 再 `hap.py status`。

## 8. 建议的 Timeline note（dp1-params）

“M8-B1（p142–p147）六轮完成：A1 证 reason16 不依赖 TCAM/def_flow；A4 保守分支 sa_miss=0 使 reason 16→17 仍 trap 到 ring3（主分支 sa_miss=2/da_miss=2 待补）；A2 ring34=0 时 ring0/q256 收满 64 包/IRQ36=29 正常；A3 max_pkts=0 下 host ICMP 124/124、ARP 114/131 回复、IRQ39 170→301；A5 tx_test 100/100 errors=0、host 100/100 回包、ring3 >256 无 errs；A6 lport_ports=0x2 只起 port1/不动 port0，但 PHY 两轮 30 poll 全 link=0、无 link_cfg 成功日志（约 15 s 后 phy_scan 才 link=1/obj_link=0），需 WP8 查 PHY 轮询时序。D3 feed 填充仍坏且 load 下 FEED_RING_CONGESTION=4–6；diag_ms=1000 导致 p145/p146 dmesg 溢出丢 dump；p145 起 HA off 后 entity off 但 metering W=5（p142–144 为 0）需台架确认。结果文档：docs/plans/M8-b1-results.md。”

### 8.1 追加验证（p148–p151）建议的 Timeline note

“M8-B1 追加（p148–p151）完成（板子已 HA off，W=0）：A4b p148（vport_sa_miss=0 da_miss=0 + tcam_trap=0 def_flow=0）完全无 CPU RX trap（RX#/ring0/34/IRQ 全 0，q256/q268 静态，无回复），tx 8/8；A4c/D7 p149（p148 + def_flow=1 def_flow_action=2）默认 flow host copy 交付 CPU（ring0/3=64、feed filled=145、DQM 398/398、auto-reply 4、reason=58、IRQ39=29），但负载后 q268=0x0/仅 q256=0x808 wr8/rd8，证伪“走 q268→t13/t14”；A2b p150（ring34=0 recycle=0 max_pkts=0）ring0 低速率长时累计 448 包、IRQ36 110→363（postcheck 391）无 ovfl/drop，feed16 stop=1，>64 突发未测；C1-param p151（p140 基线 + feed_entries=2048 max_pkts=0）ring3=458/IRQ39=358（postcheck 386）/tx 8/8/自动回复正常，但 feed filled=43/calls=5735、various[6]=4 全程未消、无 bcm_gbpm 行，预期未全成立；rec17/18 仍 0。p151 w00 dmesg 触顶丢最早 3 s 行（console 完整）。结果文档：docs/plans/M8-b1-results.md §3.7–§3.10。”

### 8.2 追加验证（p152–p153，DP2/PH2）建议的 Timeline note

“M8-B1 DP2/PH2 完成（板子已 HA off，W=0）：p152 新 ELF 回归通过，ring0/ring3=64、RX#32 全 reason=16、auto-reply 4、tx 8/8 total_tx=12、host 抓包与 p140 一致；DP2 新 feed 计数 `nomem=0 other=0 buff_err=0 gbpm_avail=30556/32768`、`full=short=1338` 证实是 ring-full `last_rc=-18` 语义（create 预填 2047/2048），**GBPM 耗尽假说证伪**，`filled=169` 为实际新填；`various[6]=2`(7 行) 较 p140=17 下降但未消；q268/q256 在阶段快照间翻转，单点 P139 不可判路径。p153 PH2：`lport_ports=0x2` 仅起 port1/port0 无 handle；30 次固定 poll link=0 后约 0.58 s 由 async watcher 发现 `Link Up polls=1 elapsed_ms=602`，~0.78 s 内 `LINKCFG done rc=0 speed=1000 duplex=full pause rx=1 tx=1 xlmac_rx_max_size=1522`（总 link 发现 4.18 s）；LPORT bring-up done/stage3 complete 早于 link up，故旧判据不能当 link up；数据面 RX#32 reason=16、auto-reply 4、tx 8/8、lport[1] 无错包，port0 未动；45 s 失败超时路径未测。结果文档：docs/plans/M8-b1-results.md §3.11–§3.12。”

### 8.3 E1 共存/启动顺序（p156–p160）结果文档索引

dhd.ko 与 xrdp_m3_probe 共存、GBPM 占用（dhd=3072、feed_entries=2048/4096/16384）、启动顺序对照（p157/p158 xrdp→dhd，p159 feed=4096/0x2，p160 dhd→xrdp）、p157a `lport_ports=0 + diag=1` phy_scan Oops 与修复建议，见 [M8-coex-e1.md](M8-coex-e1.md)。

### 8.4 DP3 Stage A（p161–p165）结果文档索引

`p155` 镜像 Stage A 单口/静态 ARL/学习 ARL/仅 port2/多口 port1+2+3 五轮结果、异常（max_pkts=64 提前 mask 解释 p165 auto-reply=0；p164 HA metering 滞后）与下一步建议，见 [M8-dp3-stageA-results.md](M8-dp3-stageA-results.md)。板子当前已 HA off（entity off、siblings off、W=0、ping FAIL），可交接下一批 p171。


### 8.5 Stage B / PH3 / Stage C（p172–p178）结果文档索引

ND1 thin netdev（p174 rx_mode=0、p175 rx_mode=1 NAPI）、PH3 per-lport TX（p176 tx_port=2、p177 tx_port=3）、Stage C 多 netdev/桥接（p178 lport_ports=0xe、nd_lport_mask=0xe）与 p172 回归、p173 `lport_ports=0` guard 结果、fw4 默认 reject 发现及遗留项，见 [M8-stageB-netdev-results.md](M8-stageB-netdev-results.md)。板子当前已 HA off（entity off、siblings off、W=0、ping FAIL），可交接下一批。

### 8.6 WAN port0 / netdev_mode=0 与生产 overlay（p189a/p189b/p190/p190w/p191/p191w）结果文档索引

P1a（p189a netdev_mode=0、tx_port=0、mask 0x13，port0 PHY/link_cfg/LPORT/TX/RX）与 P1b（p189b netdev_mode=1，m3lan0 手动 IP/双向/br-wan 桥接/m3lan1 回归）结果、CFE port0 Invalid 约束、port4 30 s MDIO 超时刷屏、`bbh_tx[4]` 映射异常、fw4 默认 reject 与 HA off W=6，见 [M8-wan-port0-results.md](M8-wan-port0-results.md)。

P2（p190 LAN 默认生产 overlay、p190w WAN=m3lan0 生产 overlay）结果：两轮均通过主要判据（p190 if14 双向 5/5、DHCP、WiFi hostapd×3 ENABLED、if20 回归；p190w WAN .77.1 双向 5/5、SSH/HTTP 被 wan REJECT、ICMP/ARP 正常、DHCP DISCOVER、m3lan1 回归），但发现 **生产阻断项 DIAG tx 无条件打印**（`xrdp_m3_probe_main.c:2075`，p190 dmesg 被 1139 行 DIAG 占满、启动/Oops 日志被覆盖；p190w 649 行）、**m3lan4 sysfs carrier=1 与日志 up=0 矛盾**、port4 30 s 超时仍存在、p125_boot 对 OpenWrt 提示不回车导致 `booted False` 误报；两轮 HA off 后 metering W=10–11，siblings `switch_p_7_1=on`。详见 [M8-wan-port0-results.md](M8-wan-port0-results.md) P2 章。

P3（p191 LAN 默认、p191w WAN=m3lan0，修复版快速回归）结果：DIAG 门控生效（两轮 `DIAG tx=0`、`auto-reply sent=0`，dmesg 1589/1592 行，无 Oops/BUG/panic）；`p125_boot.py` 自动回车生效（`enter@119..135`、`booted True`）；p191 LAN 双向/反向 ping 5/5、ARP 10/10 源 7d:3c、ICMP 15/15、DHCP 租约 .1.171、hostapd×3 ENABLED；p191w WAN .77.1 双向 5/5、ARP 10/10 源 7d:37、ICMP 15/15、TCP22/80=False、DHCP DISCOVER×3、m3lan1 回归 5/5、hostapd×3 ENABLED。**待确认/异常**：port4 实测 `PHY port=4 addr=30 link=1 speed=5000`、m3lan4 carrier=1 与日志一致但与“无 5G 模块 carrier=0”预期不符（疑似台架有 5G 模块/AE）；MDIO 错误仅 1 行（port4 直接 Link Up，30 s 超时/5 s 限频故障路径未实测）；dmesg 现可见 dhd 既有 WARN（wl0 dev_addr_check/field-spanning memcpy，12/6 条，非 p191 回归）；p191w 最终 postcheck 串口截断未重取；两轮 HA off W=12（entity off/ping FAIL，`switch_p_7_1=on`）；Windows 基线已恢复。详见 [M8-wan-port0-results.md](M8-wan-port0-results.md) P3 章。
