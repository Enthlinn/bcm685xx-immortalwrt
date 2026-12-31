# M8 E4：xrdp netdev + WiFi（wl0 5G）同载 30min 并发压测

> 目标（`docs/plans/M8-WRAPUP.md` §3）：xrdp netdev 与 WiFi 在 p180 镜像同载 30min 并发，验证
> ① 0 oops / 0 WARN / 0 soft lockup；② 吞吐衰减 ≤10%（首 5min vs 末 5min）；③ 宿主义务 ping 0% loss；
> ④ dhd 三接口与 GBPM 不耗尽、WiFi 不断连。
> 记录：2026-12-30；操作：s3b-impl（板测唯一执行者）。

## 1. 环境与镜像
| 项 | 值 |
|---|---|
| 镜像 | `k618p180.elf` + `k618p180d.dtb`（p180 initramfs；`docs/plans/M8-e4-image.md`） |
| DTB | `k618p180.dtb` → `k618p180d.dtb`：bootargs 由 `... earlycon ignore_loglevel panic=10 ...` 改为 `console=ttyS0,115200 earlycon loglevel=4 panic=10 clk_ignore_unused pd_ignore_unused`（md5 `3e9ecab17c3cfdecfec12f151f0342bc`） |
| 板端 | p180d 冷启；加载 `dhd.ko iface_name=wl dhd_mac_base=20:78:52:c9:7d:37` → `gbpmdiag.ko` → `bcm_lport_phys.ko` → `xrdp_m3_probe.ko`（`stage=3 enable_writes=1 lport_ports=0x2 rx_budget=256 dump_limit=0 max_pkts=0 diag=0 recycle_rings=1 feed_entries=2048 ring34=1 clk_gate_off=1 ic_timeout_us=500 ic_max_pkt=32 tx_port=1 tx_auto_reply=0 src_mac=20:78:52:c9:7d:3c board_ip=192.168.1.77 host_ip=192.168.1.100 link_cfg=1 phy_init=1 phy_poll=1 phy_wait_ms=30000 netdev_mode=1 nd_lport_mask=0x2 rx_mode=0`） |
| 拓扑 | 手机 Redmi Note 12 Turbo（adb）↔ wl0 5G AP `bgwtest`（ch36，20MHz 2SS 286Mbps，BSSID 20:78:52:c9:7d:39）↔ br-lan（192.168.1.77/24）↔ m3lan1（xrdp netdev，LAN4）↔ Windows 宿主机（Realtek PCIe GbE 192.168.1.100/24，ifIndex 20） |
| 宿主机 HTTP | `http://192.168.1.100:8104/big200.bin`（200MB；portproxy 到 192.168.6.165:8104 的 tsrv） |
| 负载 | 手机 4 并发 `curl -s -o /dev/null --max-time 30` 循环下载；Windows 每 2s `ping -n1 -w1000 192.168.1.77`；板→宿主 `ping -i 1 192.168.1.100`；每 60s 采 host tx 字节增量、板 `/proc/net/dev`、`/proc/interrupts`、`/proc/meminfo`、hostapd num_sta、手机 BSSID/RSSI/link speed |
| 运行时长 | 08:31:11 启动至 09:01:45 收尾（30.1min，采样/压测窗口 1803.8s，30 个 60s 采样） |

## 2. 前置发现（为何必须改 DTB）
- p180c 首测（原 DTB 带 `ignore_loglevel`）：phone→host 仅 **383 KB/s（~3 Mbps）**。原因：xrdp 驱动每帧 TX 打一条 `pr_info("xrdp-m3: DIAG tx QM_PD_INDIRECT_CTRL[0] ...")`，重载下 ~102 条/s、串口 115200 被占满（`ttyS ttyS0: input overrun`），CPU 在 uart console 上自旋；`ignore_loglevel` 使 `dmesg -n`/`console_loglevel` 全部失效。
- 改 DTB 为 `loglevel=4` 后（不 `ignore_loglevel`），pr_info 不进 console 只进 dmesg：单流 phone→host 立即 **207.44 Mbps**（200MB 10.1s），ping 板 6.9ms。
- `max_pkts=64`（E4 文档原建议）会让 RXQ3 在 64 包后被 mask、ping 回 1 帧即断 → 实测取 `max_pkts=0`（不限）。`dump_limit=0`。

## 3. 结果（30min 并发，08:31:11 起 30.1min，1803.8 s，30 个 60s 采样）

### 3.1 吞吐（Windows 网卡 SentBytes 增量，手机 4 并发 HTTP 下载）
- 30min 总发送 **49.80 GB**（host TX 900.5 MB → 50.70 GB；RX 增量 326.6 MB），平均 **229.2 Mbps**。
- 29 个完整 60s 区间：均值 **229.2 Mbps**，最低 212.3，最高 239.3，σ=8.4。
- 5 分钟分段均值：233.4 / 230.8 / 231.7 / 222.0 / 227.4 / 230.9 Mbps。
- **首 5min 233.43 → 末 5min 230.86 Mbps，衰减 −1.1%**（要求 ≤10% ✓）。
- 单流对照：并发前 207.44 Mbps（200MB/10.1s）；并发后单流 205.0 Mbps（25.6 MB/s，200MB/8.18s）。

### 3.2 延迟与丢包
| 方向/工具 | 样本 | 结果 | 备注 |
|---|---|---|---|
| Windows→板 `ping -n1 -w1000 192.168.1.77`（每 2s） | 901 | **901/901，0% loss** | RTT ≤1ms 817 次（90.7%），最大 15ms（负载中） |
| Windows→板 并发后复查 `-n 5` | 5 | 5/5，0% loss | 平均 0ms |
| 板→Windows `ping -c 160 -i 1`（150s 追加压测，228.0 Mbps 并发） | 160 | **160/160，0% loss** | RTT min/avg/max = 0.339/0.993/6.869 ms |
| 追加压测期间 Windows→板 `ping -n1` | 141 | 141/141，0% loss | RTT max 6ms |

> 主跑时板→宿主 ping 未起（busybox 无 `nohup`，`(nohup ping ... &)` 失败：`-ash: nohup: not found`）；已用 150s 追加压测补测，同时把 console loglevel 提到 5 复验 WARN。

### 3.3 稳定性与资源
- **异常：0**。主跑 serial 窗口 51,675 字节（仅有 shell 回显），无 Oops/BUG/soft lockup/Call trace/panic/RCU stall（loglevel=4 可见级别 0–3）；追加 150s 把 `printk` console level 提到 5（可见 KERN_WARNING）仍 **0 条**（无 WARN、无 dhd/wlan 告警、无 tty overrun）。
- 内存：MemFree 570,624 → 567,612 kB（min 565,368 / max 570,624）；Slab 152,512 → 153,376 kB（+864 kB）；无增长趋势。
- 负载：load 0.08/0.01/0.00 → 0.45/0.38/0.29；uptime 23min → 52min。
- hostapd：`state=ENABLED`、`num_sta[0]=1` 在 30/30 采样不变；wl1/wl2 未关联（IRQ 12→12 不变）。
- 手机：BSSID 全程 `20:78:52:c9:7d:39`（30/30），IP 192.168.1.145（不变），RSSI −18…−19 dBm，Link speed 286 Mbps；无断连。
- Windows 网卡：RX errors 0、RX discarded 0。

### 3.4 计数（30min 增量）
- 中断：`rx3` 10,597 → 968,666（**+958,069**，活跃）；`wl0` 11,535 → 649,670（**+638,135**）；`wl1`/`wl2` 12→12（0）；`xrdp_m3_rx(36)`、`rx4(40)`、`xrdp_m3_feed16/rec17/rec18` 全程 **0**（p180 走 stock ring3/4 收包，rx3 用于 LAN1 口）。
- `m3lan1`（xrdp netdev，/proc/net/dev）：RX **49.80 GB / 32,993,088 包**（rx_errors 0、rx_dropped 增量 0）；TX **328.80 MB / 4,955,106 包**（tx_errors 0、tx_dropped 0）；rx/tx 计数稳定增长。
- `wl0`：RX **328.75 MB / 4,954,394 包**（与 m3lan1 TX 一一对应：手机 ACK/请求），rx_errors 0；TX 统计异常见 §5。
- `br-lan`：仅计本机终结流量（RX 178 KB/1,934 包、TX 87 KB/1,220 包），转发流量不进该计数（属正常）。

## 4. 验收对照（`M8-WRAPUP.md` §3 E4）
| 标准 | 实测 | 结论 |
|---|---|---|
| 0 oops / 0 WARN / 0 soft lockup | serial 窗口 0；loglevel=5 追加压测 0 WARN | **PASS** |
| 宿主 ping 0% loss | 901/901（+141/141；板→宿主 160/160） | **PASS** |
| 吞吐衰减 ≤10%（首 5min vs 末 5min） | 233.43 → 230.86 Mbps（−1.1%） | **PASS** |
| IRQ 计数增长 | rx3 +958,069、wl0 +638,135 | **PASS** |
| GBPM 不耗尽 | 无 GBPM 告警/失败；MemFree/Slab 稳定（dhd 3072 + xrdp feed 2048，余 27648） | **PASS** |
| WiFi 不断连 | BSSID 固定、状态 ENABLED、286 Mbps、RSSI −19 | **PASS** |
| 4 并发 + xrdp 同载 30min | 完成 30.1min，49.8 GB，~250 次 200MB 下载 | **PASS** |

**E4 结论：PASS**（p180d 配置：DTB `loglevel=4`、xrdp `max_pkts=0 dump_limit=0 rx_budget=256 ring34=1`、phone 4 并发 HTTP + Windows ping 2s；30min 零异常、零丢包、衰减 1.1%、吞吐 230 Mbps）。

## 5. 观察与风险
- **`wl0` netdev TX 统计不可靠**：30min 内 dhd `wl0` 报告 TX 0.62M 包/0.93 GB、`tx_dropped` +33.8M，而 `m3lan1` RX 34.4M 包/51.9 GB 且手机实际收到 49.8 GB（230 Mbps 稳定）——即 dhd 在桥转发 TX 路径上把绝大多数帧计成 `tx_dropped`/不计入 tx 包数。**属统计口径问题，不是真实丢包**（手机吞吐/丢包/m3lan1 RX 均正常）；判读 WiFi 实际吞吐应以 `wl` 命令/PHY 计数或宿主机/手机端字节为准，勿用 `wl0` netdev tx 字段。
- **DTB 陷阱**：`k618p180.dtb` 带 `ignore_loglevel`，会让 console 被 `pr_info` 打满（每 TX 帧一条 DIAG）并把吞吐拖到 ~3 Mbps；必须用 `k618p180d.dtb`（`console=ttyS0,115200 earlycon loglevel=4 panic=10 ...`）。loglevel=4 会屏蔽 KERN_WARNING，本次用追加 150s（console level 5）验证了 WARN 也为 0；后续长测若需捕获 WARN 可设 `loglevel=5`（pr_info 仍不打印）。
- xrdp `max_pkts` 必须为 0（E4 原建议的 64 会在 64 包后 mask RXQ3，ping 仅回 1 帧）。
- 未覆盖：多客户端/2.4G 并发、WPA2 重连、信道切换、长时间（>30min）内存/泄漏、GBPM 用尽场景（需 >32768 feed）、与 DP3/FLOW 卸载同载。
- 配套：`wl0` 20MHz 2SS 286Mbps PHY、实测 ~230 Mbps 并发（约 80% 效率，符合预期）；未做 hostapd 模板调优。

## 6. 证据与产物
- `port/owrt-test/logs/p180d-e4.json`（30 采样：host/mbps/board dev+irq+mem/phone；901 ping 行）
- `port/owrt-test/logs/p180d-e4-ping.csv`（Windows ping 每 2s 结果）
- `port/owrt-test/logs/p180d-e4-run.log`（runner 实时日志）；`p180d-e4-run.py`、`p180d-e4-followup.py`、`p180d-e4-sh180.py`
- `port/owrt-test/logs/board-p180d-e4-serial-window.log`（E4 串口窗口 58 KB，仅 shell 回显/0 异常）
- `port/owrt-test/logs/p180d.dts`、`p180-boot.out`、`p180b-boot.out`、`board-p180c.log`、`board-p180d.log`
- 镜像：`k618p180.elf` + `k618p180d.dtb`（md5 `3e9ecab17c3cfdecfec12f151f0342bc`，已在 `/mnt/c/tftproot/` 与 router `/tmp/tftp/`）
- 时间线：`perf-e4`（lead/timeline 维护）
