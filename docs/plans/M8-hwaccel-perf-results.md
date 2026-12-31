# M8 L2 硬件桥吞吐与 CPU 绕过量化结果（board-b1）

- 日期：2027-01-01（板测时段 03:17–03:55，Asia/Shanghai）
- 板子：BGW320-505（BCM96858），内核 6.18.69，`k618p206.elf` / `p206c0` 内存启动（CFE `set_port 1` → `ldt` → `r`，未写 eMMC）
- 结论一句话：**L2 硬件桥（p206，`bridge_iso_map=0x3f arl_learn=1`，ARL 有 4 项）在 1GbE 上跑满 ~910–917 Mbps（payload；pps 77.2k–77.9k，线速约 948–956 Mbps），板端 CPU/IRQ/netdev 完全绕过（idle 99.5%，softirq 0%，IRQ36 仅背景 +1~5/32s）；同流量的 CPU 桥接路径（p206c0，`arl_learn=0` 强制 unknown_sa trap→Linux bridge）在 ~903 Mbps（pps 76.6k）下 idle 86.3–87.6%、softirq 6.8–7.4%、sys 5.4–6.1%，约 **0.5 个核**（4 核总 busy ~13%）与 ~3,700 IRQ36/s。硬件绕过在 ~1Gbps 下节省约 0.5 核 CPU、~3,600 IRQ/s，吞吐几乎相同（CPU 路径并非 CPU 瓶颈）。**

## 1. 测试环境与方法

### 1.1 板端

- 第一次冷启 `k618p206.elf`（md5 `9de9d47d36aa9965541c0e2a7aa10ef3`）+ `k618p206.dtb`，overlay `port/owrt-test/p206_overlay`（`bridge_iso_map=0x3f arl_learn=1 arl_age_sec=300 tx_qos_map=1 ffc=0 def_flow_mode=0`，实际模块参数无 `ffc_param` 名称，回读 `ffc_param=0`）。
- 硬件路径确认：`br-lan` MAC `20:78:52:c9:7d:3c`、192.168.1.77/24；`brif = m3lan0 m3lan1 m3lan4 wl0 wl1 wl2`；`m3lan0/1/4 carrier=1`；`arl_dump` 4 项 learned：`00:e0:4c:68:00:20→vport5`、`00:16:31:f0:79:8d→vport0`、`00:e0:1a:5c:24:a6→vport2`、`00:e0:4c:68:0d:d4→vport1`；`txp[0/1/4] ready=1 qm_q=160/161/164`。
- CPU 路径对照（见 §6 方法说明）：`p206c0` = p206 ELF 的 overlay-only 重打包，仅 `arl_learn=0`（其余 p206 参数不变），ELF md5 `b986f0ad78a326bafd486bdbf9d1ea2d`，overlay 557B sha `a225f173…`，DTB 同 p206；冷启后 `arl_dump valid=0/1024 tracked=0`，所有已知 DA 帧以 `m2_reason[16]=unknown_sa` trap 到 CPU，由 Linux bridge 转发到 m3lan1。
- `p206` 无 `bbh_cnt` debugfs 节点（p192/p210 的 bbh_cnt 在 p206 debugfs 不存在）；p206 使用 `txp[]`、netdev、m2_fc 与 pktmon 代替。
- 温度：p206 无 `thermal_zone`/`hwmon`（`temp=NA`），未获得板端温度；空载负载 `load average` 0.07–0.19。

### 1.2 宿主机与流量

- Windows 宿主机：if14（`以太网 2`，00-E0-4C-68-0D-D4，192.168.1.171）连板 port0/vport1；if20（00-E0-1A-5C-24-A6，192.168.1.100/24 + 192.168.2.106/24）连板 port1/vport2；if12（192.168.1.104）连 port4；if27（192.168.1.101）连 SFP。四条链路基线均 Up（1G/1G/5G/10G）。
- 流量构造（`C:\temp\m8-perf\hwperf_udp.ps1`）：
  - if14 上添加静态邻居 `192.168.1.225 → 00-E0-1A-5C-24-A6`（if20 的 MAC），并添加 `192.168.1.225/32` 经 if14 的 /32 路由（metric 1）；Windows 选择 if14 发送、帧到达板 port0 时目的 MAC 是 if20 的 MAC（板 ARL 记录在 port1/vport2）。
  - C# UDP Socket 绑定源 IP 192.168.1.171，1472B payload、目的 192.168.1.225:54321、`SendBufferSize=4MB`，30.000s 紧密 `Send()` 循环；同时记录源/目的 NIC 单播包与字节。
  - 发送成功后统计 `HWPERF_SEND`：`payload_bytes=packets*1472`，`mbps = payload_bytes*8/elapsed/1e6`，`pps=packets/elapsed`；`HWPERF_STATS` 给出 `srcTxPkts`（if14 发出）与 `dstRxPkts`（if20 收到）。
  - 30s 内约 2.3M 个 1514B 帧；payload 1472B/帧，L2 帧 1514B，另加 8B preamble + 12B IFG，线速 = pps×1534×8。
- 板端采样器：`port/owrt-test/hwperf_sampler.sh`（RAM `/tmp`，1Hz）读取 `/proc/stat` 总计（4 核）、`/proc/interrupts` IRQ36、`/proc/net/dev`（m3lan0/1/4/sfp0、br-lan 的 rxp/rxb/txp/txb）、`m2_fc`（total/r2/r16/r41）、`m9_tx_fpm`（txp sent、sw alloc），同时记录 `cores` 每核和 uptime。
- 采样窗口：PowerShell 启动 + Add-Type 编译约 5–6s，因此采样器取 44s（45 点，45s 内 30s 发送 + 前后余量）；**CPU 百分比取活动窗口**：以相邻样本间 m3lan0 rxp 增量 >5000 的区间为活动段，再取其中 rx>50,000/s 的稳态区间（29.72s 左右）计算 `/proc/stat` 差；同时报告全活动窗口（含首尾斜坡）数值。硬件路径发送不引起板端 m3lan0 rx，活动窗口以发送器 30s 为准（板端 32.49s 采样窗内发送可能只覆盖约 24–25s；CPU 处于空载噪声水平，结论不受影响）。
- 每次发送前/后记录主机背景：Windows 侧 if14 5s 空闲 tx=0；板端背景约 1 pkt/s/口（`hw-idle0`：m3lan0/1/4 tx 各 +32/32.49s、fc total +4）。

### 1.3 公理与单位

- CPU % 为 `/proc/stat` 第一行 `cpu`（4 核总和）；busy = user+nice+sys+irq+softirq；idle = idle+iowait。
- 所有 `mbps` 为 **UDP payload** 口径；线速换算见上。pps 为 1472B 帧数/秒。
- `irq36` 为 `/proc/interrupts` 中 `xrdp_m3_rx`（GICv2 160 Level）。

## 2. 硬件路径结果（p206，ARL 4 项）

| 运行 | 采样窗/发送 | 发送端 | pps | payload Mbps | 线速估算 | host srcTxPkts | host dstRxPkts | host dstRxB | 板 m3lan0/1/4 rx | 板 IRQ36 Δ | CPU idle% | softirq% | sys% | user% | fc Δ (total/r2/r16/r41) | txp[0/1/4] Δ |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| idle0 基线 | 32.49s 无流量 | — | — | — | — | — | — | — | 0/0/0 | +1 | 99.56 | 0.00 | 0.28 | 0.16 | +4/0/0/0 | +32/+32/+32（背景） |
| hw1 | 30.000s | 2,316,634 pkts / 3,410,085,248 B | 77,221 | 909.36 | 947.7 Mbps | 2,316,634 | 2,316,634 | 3,507,384,134 | 0/0/0 | +1 | 99.56 | 0.00 | 0.31 | 0.13 | +4/0/0/0（背景） | +33/+33/+33（背景） |
| hw2 | 30.000s | 2,317,919 pkts / 3,411,976,768 B | 77,264 | 909.86 | 948.3 Mbps | 2,317,919 | 2,317,919 | 3,509,332,254 | 0/0/0 | +5 | 99.48 | 0.00 | 0.38 | 0.15 | +8/0/0/0（背景） | +32/+32/+32（背景） |
| hw3 | 30.000s | 2,335,712 pkts / 3,438,168,064 B | 77,857 | 916.84 | 955.6 Mbps | 2,335,712 | 2,335,712 | 3,536,268,570 | 0/0/0 | +2 | 99.52 | 0.00 | 0.32 | 0.16 | +4/0/0/0（背景） | +33/+33/+33（背景） |

- 硬件三连：**909.36 / 909.86 / 916.84 Mbps，均值 912.02 Mbps，最大 916.84 Mbps；pps 77,221 / 77,264 / 77,857（均值 77,447）**；host `srcTxPkts == dstRxPkts` 逐次完全相等，丢包为 0。
- 板端 `m3lan0/1/4 rx=0`、`br-lan rx=0`、`m2_fc` 仅背景 +4~8 total（r2/r16/r41 均 0）、`txp[1]` 仅背景 +32~33、IRQ36 仅 +1~5/32.49s、**softirq=0.00%**、CPU idle 99.48–99.56%（空载基线 99.56%）；硬件路径完全不进 CPU/NDEV/IRQ36。
- 背景：`hw-idle0` 与三次发送的 CPU、IRQ、fc、txp 增量一致，证明发送流量未进入任何 CPU 统计。

## 3. CPU 路径结果（p206c0，`arl_learn=0`，ARL 空）

说明：每个测试独立冷启/或同一 p206c0 引导（同一次板子运行内连续 3 次发送；每次发送前 5s 空闲检查、发送间等待采样结束/下一轮采样器启动）。`cpu1-partial` 因采样窗 32s 未覆盖 PowerShell 6s 启动+30s 发送而丢弃，不计入均值；下表使用 44s 采样器重新采集的 `cpu1b/cpu2/cpu3`。

| 运行 | 发送端 | pps | payload Mbps | 线速估算 | host srcTxPkts | host dstRxPkts | host dstRxB | 活动窗口 | IRQ36 Δ（速率） | CPU steady busy%（idle%） | steady softirq% | steady sys% | steady user% | 全活动窗 busy%（idle%） |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| cpu1b | 2,138,696 pkts / 3,148,160,512 B | 71,290 | 839.51 | 875.0 Mbps | 2,138,711 | 2,138,696 | 3,237,985,744 | 31.77s（样本 7..37） | 103,459（3,441/s steady） | 12.40（87.60） | 6.81 | 5.38 | 0.00 | 11.78（88.22） |
| cpu2 | 2,298,379 pkts / 3,383,213,888 B | 76,613 | 902.19 | 940.3 Mbps | 2,298,392 | 2,298,379 | 3,479,747,819 | 30.75s（样本 7..36） | 111,695（3,718/s steady） | 13.66（86.34） | 7.38 | 6.13 | 0.00 | 13.30（86.70） |
| cpu3 | 2,300,622 pkts / 3,386,515,584 B | 76,687 | 903.07 | 941.2 Mbps | 2,300,637 | 2,300,622 | 3,483,141,708 | 30.75s（样本 7..36） | 112,083（3,726/s steady） | 13.04（86.96） | 7.14 | 5.76 | 0.00 | 12.76（87.24） |

- CPU 三连（完整 30s）：**839.51 / 902.19 / 903.07 Mbps，均值 881.59 Mbps，最大 903.07 Mbps**；pps 71,290 / 76,613 / 76,687（均值 74,863）。`cpu1b` 发送端 pps 明显偏低（71.3k vs 76.6k），其 CPU busy 也较低（12.4% vs 13.0–13.7%），属于发送端/主机侧波动，而非 CPU 饱和；后两次已达 ~903 Mbps（与硬件均值差 ~1%）。
- 板端转发计数与发送端对齐（steady 窗口，括号为全活动窗口）：
  - cpu1b：m3lan0 rx +2,138,711（vs sender 2,138,696 + 背景），m3lan1 tx +2,138,727，txp[1] +2,138,727，m2_fc total +2,138,715，**r16(unknown_sa) +2,138,711**，r2/r41=0；m3lan0 tx 仅 +46、m3lan4 tx +31、br-lan rx +15（仅本地/ARP，转发流量不经过 br-lan 本地上送计数）。
  - cpu2：m3lan0 rx +2,298,397，m3lan1 tx +2,298,420，txp[1] +2,298,420，fc total +2,298,415，r16 +2,298,406，r2/r41=0。
  - cpu3：m3lan0 rx +2,300,637，m3lan1 tx +2,300,653，txp[1] +2,300,653，fc total +2,300,641，r16 +2,300,637，r2/r41=0。
- IRQ36：活动窗口 ~3,256–3,645/s（steady 3,441 / 3,718 / 3,726/s），对应每包约 3,600/s÷76,600pps ≈ 0.047 中断/包（约 21 包/中断，与 NAPI budget 64/批量收包一致）。
- CPU 占用（4 核总和；steady 区间为主）：
  - 全活动窗口 mean：idle 87.35%，softirq 6.87%，sys 5.58%，user 0.17%，busy ~12.7%（含采样首尾斜坡与启动/收尾）。
  - 稳态 mean：idle 86.97%，softirq 7.11%，sys 5.76%，user 0.15%，**busy ~13.03%**（约 0.52 个核 busy；其中 softirq 0.28 核、sys 0.23 核）。
  - 相对空载（p206c0 `cpuidle`：idle 99.42%，softirq 0.01%，user 0.21%，sys 0.36%；IRQ36 +50/32s；m3lan0 rx +41，r16 +68）CPU 增加约 13 个百分点。
- 每包成本（稳态，按 4 核合计）：0.52 核 / 76,600 pps ≈ **6.8 µs 单核时间/包**（softirq ~3.7 µs/pkt，sys ~3.0 µs/pkt）。CPU 路径仍有大量余量，不是吞吐瓶颈。

## 4. 对比与量化结论

| 指标（约 1GbE，30s，1472B UDP） | 硬件 L2 桥（p206，ARL 4 项） | CPU 桥路径（p206c0，`arl_learn=0`） | 差异 |
|---|---|---|---|
| payload 吞吐 | 909.36 / 909.86 / 916.84 Mbps（均值 912.02） | 839.51 / 902.19 / 903.07 Mbps（均值 881.59；后两次 ~902–903） | 硬件约高 1–3%（均值 +3.4%，排除低 pps 的 cpu1b 后 +1.0%） |
| pps | 77,221 / 77,264 / 77,857 | 71,290 / 76,613 / 76,687 | 硬件达 77.2–77.9k |
| 线速估算 | 947.7–955.6 Mbps（~95% 1GbE） | 875.0–941.2 Mbps（后两次 ~940） | 发送端/1GbE 线速上限约 950 Mbps |
| host 丢包 | srcTx = dstRx（0 丢） | srcTx ≈ dstRx（差异 ≤15 包 ARP/背景） | 均无丢包 |
| CPU idle（4 核） | 99.48–99.56%（=空载 99.56%） | 86.34–87.60%（steady），空载 99.42% | CPU 路径多占 ~13% 总 CPU（~0.5 核） |
| CPU softirq | 0.00% | 6.81–7.38% | CPU 路径 0.28 核用于 softirq |
| CPU sys | 0.31–0.38% | 5.38–6.13% | CPU 路径 0.23 核用于 sys/中断/桥接 |
| IRQ36（xrdp_m3_rx） | +1~5 / 32.5s（背景） | +103k–112k / 活动窗（~3,441–3,726/s） | 硬件绕过全部 3.6k IRQ/s |
| m3lan0 rx / m3lan1 tx | 0 / 0 | +2.14M–2.30M / +2.14M–2.30M | 硬件路径不经过 netdev |
| m2_fc | 仅背景 +4~8 total，r16=0 | +2.14M–2.30M total，其中 r16(unknown_sa) 全量 | CPU 路径每包 trap |
| txp[1] sent | 仅背景 +33 | +2.14M–2.30M | CPU 路径全部走 txp[1] 软件发送 |
| 每包 CPU | 0（实测噪声水平） | ~6.8 µs 单核（4 核总计 0.52 核） | **硬件路径节省约 0.5 核 @ ~77k pps（~1Gbps 线速）** |

- 结论：硬件桥在 ~1GbE 线速下完全绕过 CPU/IRQ/NAPI/软件 TX；软件桥在相同流量下约消耗 0.5 个核（13% of 4 核）+ 3.6k IRQ/s，但 SoC 仍有 87% idle，CPU 不是 1GbE 吞吐瓶颈（可保持 ~900 Mbps）。若多口同时满载或叠加 WiFi/crypto，硬件桥的 0.5 核/口节省才有实际意义。
- **未知 DA 行为**（p206 硬件路径，ARL 4 项；if14 发 5 个 ICMP 到 192.168.1.226，静态邻居 MAC `02:00:00:00:00:99`；`logs/hwperf-10-unknownDA-cap.txt` / `hwperf-11-unknownDA-post.txt`）：
  - pktmon if20：`icmp_req=0`（NIC 过滤未知目的 MAC，不能据此判断丢包点）；if14 host ping 5 发 0 收。
  - 板端（`hwperf-11-unknownDA-post.txt`）：`m3lan0 rx 370B/5pkt`、m3lan1/4 rx 0、`br-lan rx 0`、`IRQ36 +5`；**`m2_reason[17]=5`**（非 r16；r16 保持背景 14 不变；unknown_sa 是 p206c0 ARL=0 的原因）；`arl_dump` 仍 `valid=0`（未学到 `02:00:00:00:00:99`）；p206 未出现 CPU 泛洪到 if20 的证据（pktmon 因 MAC 过滤为 0；m3lan1/4 rx 0）。
  - 结论：未知 DA 会进入 CPU（reason[17]）与 IRQ，但未观察到向非目标口的 CPU 泛洪；该 5 帧实验不能区分“硬件丢弃”或“CPU 只上送本地/未泛洪”，记录为局限。

## 5. 方法偏差 / 异常与修正

1. **`bridge_iso_map=0` 不能作为 CPU 路径**（p206b0 尝试，`logs/hwperf-12/13/14`）：仅 `bridge_iso_map=0`（ARL 4 项保留）时，E3 5 ICMP 出现 m3lan0 rx +5（trap），但紧接着 5s 846 Mbps UDP blast（359,315 pkts）板端 m3lan0 rx 仅 +7（背景）、m3lan1/4 rx 0、IRQ36 +7、CPU idle 99.61%，host dstRxPkts=0；**bulk 流量未进 CPU 也未到 if20**。因此 CPU 对照改用 **p206c0（overlay-only 设 `arl_learn=0`）**：`arl_dump valid=0`，所有帧 reason16 unknown_sa trap 进 CPU，由 Linux bridge 转发到 m3lan1，host dstRx 与 sender 对齐。p206c0 的 ELF 仅替换 overlay 参数、未改源码/未重新编译内核（`logs/hwperf-17-p206c0-build.txt`）。注意这改变了“为何 trap 到 CPU”（unknown SA 而非 bridge_iso_map=0 的隔离策略），但 CPU 路径的 netdev/IRQ/TX/CPU 成本计量目标等价，报告按此口径给出。
2. **PowerShell 启动延迟**：首次 `cpu1` 使用 32s 采样器，实际只覆盖 24.5s 活动段（PowerShell + Add-Type 启动约 6s），导致板端 CPU/IRQ 计数偏低；已改名 `logs/hwperf-cpu1-partial-*` 并弃用，重新以 44s 采样器采集 `cpu1b/cpu2/cpu3`。硬件三连的采样窗同样为 32.49s，但硬件路径不产生板端事件，host 统计为完整 30s。
3. **`br-lan` rx 计数不代表转发量**：CPU 路径下 2.3M 帧全部 m3lan0 rx→m3lan1 tx，但 `br-lan rx` 仅 +15–27（仅本地/ARP/未知单播上送），Linux bridge 内部转发不计入 br-lan netdev rx；以 m3lan0 rx、m3lan1 tx、txp[1]、fc r16 为准。
4. **p206 无 `bbh_cnt` debugfs**（p210 等版本才出现），无法给出 bbh_cnt 增量；改用 txp[]/netdev/pktmon。
5. **无温度传感器**：`temp=NA`，未测板端/WiFi 温度；背景 WiFi 泛洪存在（txp[0/4] 各 ~1 pkt/s，fc total +4/32s，p206c0 空载 m3lan0 rx +41/32s），在报告中单列为空载基线。
6. **host 发送端波动**：`cpu1b` 发送 71.3k pps（839.5 Mbps）低于后两次 76.6k pps（902–903 Mbps）；与 CPU busy 下降一致（12.4% vs 13.0–13.7%），判断为 PowerShell/主机侧速率波动，非板端 CPU 饱和。
7. **Windows pktmon 过滤**：对 02:00:... 等非本机 MAC 目的帧，if20 filter 不计数（`icmp_req=0`）；判断未知 DA 到 if20 需用板端计数，本报告已注明。

## 6. 证据与产物

- 板端/主机日志（全部在 `port/owrt-test/logs/`）：
  - 构建/引导：`hwperf-00-preflight.txt`、`hwperf-01-p206b0-build.txt`、`hwperf-02-p206-boot.txt`、`hwperf-03-bootcheck.txt`、`hwperf-04-baseline-links.txt`、`hwperf-05-baseline-counters.txt`、`hwperf-05b-baseline-debugfs.txt`、`hwperf-05c-bbh.txt`、`hwperf-13-p206b0-boot.txt`、`hwperf-14-p206b0-bootcheck.txt`、`hwperf-17-p206c0-build.txt`、`hwperf-18-p206c0-boot.txt`、`hwperf-19-p206c0-bootcheck.txt`
  - 硬件路径：`hwperf-hw-idle0-raw.txt`、`hwperf-hw1-raw.txt`/`-sender.txt`、`hwperf-hw2-raw.txt`/`-sender.txt`、`hwperf-hw3-raw.txt`/`-sender.txt`、`hwperf-hw-parsed.txt`、`hwperf-09-host-idle5s.txt`
  - 未知 DA：`hwperf-10-unknownDA-cap.txt`、`hwperf-11-unknownDA-post.txt`；ETL `C:\temp\m8-perf\hwperf-unknownDA-if14-if20-20270101-033417.etl`
  - p206b0/bridge_iso_map=0：`hwperf-15-cpu-e3-cap.txt`、`hwperf-16-p206b0-arl.txt`、`hwperf-cpu-e3-raw.txt`、`hwperf-cpu-probe-raw.txt`/`-sender.txt`；`hwperf-06-host-route.txt`、`hwperf-07-e3-cap.txt`（p202 硬件 5/5 对照）
  - p206c0 E3 验证：`hwperf-20-p206c0-e3-cap.txt`（P202_CAP `icmp_req=5`，ETL `C:\temp\m8-perf\hwperf-p206c0-unknownDA-if14-if20-20270101-034537.etl`）
  - CPU 路径：`hwperf-cpuc0-e3-raw.txt`、`hwperf-cpuidle-raw.txt`、`hwperf-cpu1-partial-*`（弃用）、`hwperf-cpu1b-raw.txt`/`-sender.txt`/`-parsed.txt`、`hwperf-cpu2-raw.txt`/`-sender.txt`、`hwperf-cpu3-raw.txt`/`-sender.txt`、`hwperf-cpu23-parsed.txt`
  - 清理/后检：`hwperf-22-host-cleanup.txt`、`hwperf-23-host-verify.txt`、`hwperf-24-host-adapter-verify.txt`、`hwperf-25-postcheck.txt`、`hwperf-26-oops-scan.txt`、`hwperf-27-ha-off.txt`、`hwperf-28-ha-status.txt`
- 脚本/overlay：`port/owrt-test/hwperf_sampler.sh`、`hwperf_upload.py`、`hwperf_parse.py`、`p206c0_build.py`、`p206c0_overlay`、`p206_overlay`；Windows `C:\temp\m8-perf\hwperf_udp.ps1`、`hwperf_host_cleanup.ps1`、`p202_e3_cap.ps1`。

## 7. 板子状态与清理 / 合规

- 板端 postcheck（`hwperf-25-postcheck.txt`/`hwperf-26-oops-scan.txt`）：`uname -r=6.18.69`，cmdline `root= rootwait ...`（无 mmcblk），`dmesg` OOPS/panic/soft lockup/Call Trace 计数 **0**；`mount` 无 mmcblk/root；运行 9min 无异常；`m3lan0 rx 9,062,343`、`m3lan1 tx 9,062,687`、`txp[1] sent=9,062,687`、`arl_dump valid=0/1024`、`m2_reason r16=9,063,164`、`bridge_iso_map=63`、`arl_learn=0`（p206c0，符合测试配置）。
- 宿主机清理（`hwperf-22/23/24`）：删除 if14/20 .225/.226 静态邻居与 /32 路由；IP 恢复基线 if12 `.104`、if14 `.171`、if20 `.100`+`.2.106`、if27 `.101`；适配器 Up（1G/1G/5G/10G）；无临时 /32 路由残留（仅原有 `192.168.1.254/32` metric1 保留）。
- HA：`hap.py off` → off，12s 后 status `W=0 mA=0 V=233`，`switch.giot_cn_1186852363_v8icm_on_p_2_1=off`，board 端口全 closed / ping FAIL。
- 未修改源码、未重建内核、未写 eMMC、未 rmmod、未杀 relay/TFTP；板锁已释放。

## 8. 下一步建议

1. 若需验证真实 `bridge_iso_map=0` 的软件桥性能，需要能在线写参数或重新打包含 `bridge_iso_map=0` 且 `arl_learn=1` 的可控引导（当前 sysfs 0444；p206b0 在已知 DA 下不转发且不进 CPU），并注意确认 host 是否收到泛洪。
2. 多口并发（port0/1/2/4/SFP 同时 1G/2.5G）下复测 CPU 路径，量化 0.5 核/口的线性度；当前仅单流 if14→if20。
3. 如需温度/功耗，需换带 thermal/hwmon 的 DTS 或外部供电测功（当前 `temp=NA`，无 bbh_cnt）。
4. 未知 DA 泛洪的最终行为建议用 promiscuous/monitor 抓包或板端 m3lan1/4 tx 增量、pktmon 关闭 MAC 过滤后复核，区分硬件泛洪与 CPU 丢弃。
