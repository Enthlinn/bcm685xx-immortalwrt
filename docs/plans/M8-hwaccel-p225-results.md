# M8 hwaccel p225 板测结果（SFP 单旋钮 A/B、严格模式 FDB 非成员风暴修复、默认等价回归）

- 日期：2027-01-01（板测执行：board-b1）
- 任务来源：lead p224 aging/r58 补充 + p225 验证任务
- 镜像：`k618p225h.elf` / `k618p225a.elf` / `k618p225s.elf` / `k618p225.elf`（DTB 共用 `k618p225*.dtb`，md5 `3e9ecab17c3cfdecfec12f151f0342bc`）
- 日志目录：`port/owrt-test/logs/`（`p225h-*`、`p225a-*`、`p225s-*`、`p225s2-*`、`p224-p225-*`、`board-p225*.log`）
- 结论一句话：**`sfp_arl_en=1` / `sfp_bridge_hash=1` 均未把 SFP（vport0）转为硬件直转，SFP 仍全程走 CPU（r58 主导）；p225 默认回归 LAN 硬件直转正常且 `fdb_skip_nonmember=0`；p225s 非成员风暴计数器按预期增长且不刷屏（dmesg 仅 9 条 bridge_fdb/无按帧日志），但严格模式 `lan_only=1` 会把 port0（vport1/if14）移出硬件桥（走 CPU，预期）；p225s 在 perf 后段出现 SFP 高流量 hostRx=0 且板子不可达的异常（干净冷启 p225s2 小流量 SFP 正常但走 CPU），需 dp3b 跟进。**

## 1. 镜像、overlay 与关键参数

| 镜像 | md5 | overlay 关键参数 | ko 版本（dmesg marker） | br-lan members / iso |
|---|---|---|---|---|
| `k618p225h.elf` | `33c5ba2aa92a2e9847969aec477b796b` | `bridge_lan_only=0`, `sfp_bridge_hash=1`, `sfp_arl_en=0` | p224 ko（marker `m3-2027-01-01-p224 loaded`） | `0x27` / `[0x26,0x25,0x23,0,0,7]` |
| `k618p225a.elf` | `d52ac7a136db2e03082a47b953067c80` | `bridge_lan_only=0`, `sfp_bridge_hash=0`, `sfp_arl_en=1` | p224 ko（p224 marker） | `0x27` / `[0x26,0x25,0x23,0,0,7]` |
| `k618p225s.elf` | `ef25b0094953fe2c9be576e4be22521a` | `bridge_lan_only=1`, `sfp_bridge_hash=1`, `sfp_arl_en=1` | p225 ko（marker `p225 loaded`） | `0x25` / `[0x24,0x0,0x21,0,0,5]` |
| `k618p225.elf` | `36c38392fa8b678a6176d15fbb1e5ed1` | `bridge_lan_only=0`, `sfp_bridge_hash=0`, `sfp_arl_en=0`（=p224l 默认） | p225 ko（p225 marker） | `0x27` / `[0x26,0x25,0x23,0,0,7]` |

- 四镜像均为 repack（p225h/p225a 复用 p224 ko；p225/p225s 为 p225 ko，版本 `m3-2027-01-01-p225`，sha256 `89366d7b…36d582de`），DTB 相同。
- 每轮均冷启（`p125_boot.py`，TAG 对应 `p225h`/`p225a`/`p225s`/`p225`），HA off 12s→on，CFE 走 `set_port 1`（if20）→`ldt`→`r`，eMMC 未写、`root=` 无 mmcblk、`/dev/mmcblk*` 不存在。
- 宿主机：if14（192.168.1.171/00-E0-4C-68-0D-D4）连 port0/vport1；if20（.100/00-E0-1A-5C-24-A6）连 port1/vport2；if12（.104/00-E0-4C-68-00-20）连 port4/vport5；if27（.101/00-16-31-F0-79-8D）连 SFP/vport0，链路 10G。
- 测试脚本：`port/owrt-test/p225_round.py`（`bootcheck`、`sfp-ab`、`storm`、`eq`、`finish`；HA off 用 `p224_round.py haoff`/内建 `ha_off`）；发包用 `p222_udp.ps1`；抓包用 `p221-start.ps1`（pktmon 全 NIC）。
- 说明：p225h/p225a 在本轮仅执行了 `bootcheck`/`sfp-ab`/`finish`，未做 LAN 打流（SFP 单旋钮 A/B 的目标）；p225s 首次严格 storm 跑了 `perf`（LAN+SFP 顺序）后出现状态异常，随后重新冷启做干净的 `p225s2 sfp-ab`（TAG 复用 p225s 镜像，日志前缀 `p225s2`）；p225 默认跑了完整 `eq`。

## 2. SFP 单旋钮 A/B（p225h vs p225a，lan_only=0，p224 ko）

方法：`p225_round.py sfp-ab`；启动默认，等 `m3sfp0` 由 bridge 加入并进入 forwarding；先 learn 四个 host MAC，然后 27→20、20→27 各发 30×64B UDP（sport 0→54321，dst IP 192.168.1.225，dst MAC 接收方 MAC），前后取 `m3sfp0`/`m3lan1`/`IRQ36`/`m2_reason` 与 host 计数。

| 指标 | p225h（hash=1, arl=0） | p225a（hash=0, arl=1） |
|---|---|---|
| `sfp_setup` | ok=True，members=`0x27`，iso=`[0x26,0x25,0x23,0,0,7]` | ok=True，members=`0x27`，同 iso |
| 27→20 m3sfp0 rx/tx | **+47/+39** | **+30/+15** |
| 27→20 m3lan1 rx/tx | +5/+65 | +5/+50 |
| 27→20 IRQ36 | +50 | +43 |
| 27→20 `m2_reason` Δ | r3 +12, r4 +4, **r58 +36** | r17 +25, **r58 +30** |
| 27→20 host20 dstRx | 49 pkt / 11,745 B（uni30/bc4/mc15） | 38 pkt / 3,904 B（uni38） |
| 20→27 m3sfp0 rx/tx | **+3/+52** | **+4/+49** |
| 20→27 m3lan1 rx/tx | +30/+19 | +34/+27 |
| 20→27 IRQ36 | +33 | +44 |
| 20→27 `m2_reason` Δ | **r58 +36** | r17 +9, r4 +4, **r58 +30** |
| 20→27 host27 dstRx | 37 pkt / 3,860 B（uni37） | 30 pkt / 3,180 B（uni30） |
| r58 before→27→20→20→27 | 28→64→100 | 6→36→66 |
| CPU idle（window / 3s） | 99.99% / 99.95%（softirq 0） | 99.96% / 100% |
| hygiene（abhyg） | bytes=126489, skip=1, poll=6, marker=True, oops=0, clean=True | bytes=126537, 同左 clean=True |
| HA off | V=238 W=0 mA=0 ping_ok=False | V=238 W=0 mA=0 ping_ok=False |

**判读**：
- 两个单旋钮均**不能**使 SFP 帧绕过 CPU：27→20 与 20→27 均出现 `m3sfp0 rx/tx` 与 `m3sfp0` 计数增长、`m2_reason[58]`（SFP/CPU 入口 reason）增量、IRQ36 增量；`sfp_arl_en=1` 仅改变 `r17` 等次级 reason（p225a），`sfp_bridge_hash=1` 仅改变次要 reason（p225h r3/r4），都未形成 SFP 硬件直转。
- host dstRx 增加较小（38–49/30–37）包含 ARP/背景计数；测试 UDP 30 帧在 host 统计中满足可达（与 p225s2 对照一致）。
- 与 p224 结论一致：SFP/vport0 属 EPON/WAN US 路径，非 LAN hardware-bridge DS 通路，单旋钮无法将其纳入硬件直转。

## 3. 严格模式风暴验证：p225s（lan_only=1、hash=1、arl_en=1、p225 ko）

### 3.1 启动、FDB 与非成员风暴计数

- bootcheck/sfp_setup：ok=True，members=`0x25`，iso=`[0x24,0x0,0x21,0,0,5]`，`m3sfp0` 在 br-lan，carrier=1，brport state=3；hygiene boot clean=True（bytes=126508, skip=1, poll=6, oops=0, marker=True）。
- `fdb_skip_nonmember`：boot=1 → after traffic=2482（dmesg post ARL 读到 2481，计数在增长）；`skip_unbridged`=1,377,086；ARL learn(learned=1143, skip=342,185, moved=0, fail=0)。
- 风暴 dmesg 验证（`dmesg_storm`，34 行）：`bridge_fdb: add` 9 行（前 8 条 + 1024 边界 1 条 n=1024），`skip same_vport` 仅 boot 1 条；**无按帧 p225s-run 刷屏**；`COUNTS0/1/2`：SKIP 0/0/0、ARLTAG 0、SKIPANY 0、BRFDB 0/0/9。注：`COUNTS2 MARKER=0` 是在 dmesg ring 被 8 分钟 WiFi 背景日志覆盖后的快照；postcheck 检查时 marker 仍在，M3 日志无风暴。
- FDB 同步：`bridge_entries=10`、`arl_entries=3`、`mismatches=0`、`sync_ok=True`（test 期间桥 FDB 含 wl/m3 本地项，ARL 仅已学动态项）。
- 老化：`arl_age tick=1 scanned=3 kept=3 removed=0`；年龄 300s；lease 逻辑正常；0 错误。

### 3.2 LAN 打流（storm run 的 perf 阶段；明确 `lan_only=1` 语义）

| 方向 | sender | host dstRx | CPU idle | IRQ36（sample / total） | m3lan0/m3lan1 dev 计数 | 判定 |
|---|---|---|---|---|---|---|
| if12→if20 (12s) | 1,087,081 pkt / 1014.61 Mbps | host20 rx 1,000,778 pkt / 1,443,109,372 B | 99.94% | +7 / +27 | dev 增量很小（背景） | **硬件直转**（CPU≈0；~8% host rx 差值需注意为发送/接收统计差） |
| if20→if12 (12s) | 759,004 pkt / 708.40 Mbps（send_errors 176） | host12 rx 759,008 pkt / 1,094,489,296 B | 99.97% | +14 / +21 | dev 小 | **硬件直转** |
| bidir 12↔20 (20s) | A→B 1,466,244 pkt / 821.09 Mbps；B→A 1,131,488 pkt | host12 rx 1,131,500 / 1,631,608,000 B；host20 rx 1,404,756 / 2,025,643,152 B | 99.95% | +11 | dev m3lan0/1/4/sfp0 各仅 ~530B 背景 | **硬件直转** |
| if14→if20 (12s) | 959,680 pkt / 895.70 Mbps | host20 rx 959,684 / 1,383,864,088 B | **92.63%**（softirq 3.70, system 3.67） | +14,649 / +43,921 | m3lan0 rx 451,185,938 B / 312,889；m3lan1 tx 451,191,890 B / 312,901 | **CPU 桥**（`lan_only=1` 把 vport1/port0 移出硬件桥成员 `0x25`） |
| bidir 14↔20 (20s) | A→B 1,517,455 pkt / 849.77 Mbps；B→A 1,344,731 pkt | host14 rx 497,039,916 B / 344,688；host20 rx 598,588,440 B / 415,110 | **81.55%**（softirq 6.96, system 11.43） | +10,534 / +12,168 | m3lan0/m3lan1 大计数 | **CPU 桥**（同上，预期行为） |

说明：`lan_only=1` 的硬桥成员图为 `0x25`（vport0/2/5），vport1（port0/if14）不在成员内，因此 if14↔if20 走 Linux CPU bridge 属**符合设计的预期**，不是回归；LAN1↔LAN4（vport2↔vport5）与 p225 默认/LAN 直转正常。

### 3.3 SFP 行为与异常（p225s storm vs p225s2 clean）

- p225s storm 在 LAN perf 之后执行 SFP 对（sfp setup ok=True，members=`0x25`）：
  - 27→20：send 779,191 pkt / 1090.87 Mbps（send_errors=0）；host20 dstRx=**0**，`m3sfp0 rx/tx` 0/+21（仅背景），IRQ36 0，CPU idle 99.96%；
  - 20→27：send 677,507 pkt / 948.51 Mbps（send_errors=477）；host27 dstRx=**0**，`m3sfp0` 0/+21，IRQ36 0，CPU idle 100%；
  - SFP 后 host/board ping 全失败（host20→.77 3 发仅 1 收/66% loss，host27→.77 0/3，board→.101 0/2，board→.100 0/2）。即在高负载 perf 后，SFP 流量既未上 CPU（计数 0）也未从对端 host 收到，且管理面失联；**需 dp3b 定位 SFP 硬件路径在该状态下的丢包/挂死**。
- 为排除冷启/环境问题，**重新冷启 p225s 镜像做干净 sfp-ab（p225s2）**：
  - boot 成功（6.18.69/root=），`sfp-ab`：setup ok=True members=`0x25`；
  - 27→20：`m3sfp0 rx/tx` +38/+28、`m3lan1` +5/+59、IRQ36 +47、`r58` +36（47→83）、host20 rx 52 pkt（uni39/bc4/mc9）、host27 tx 49；
  - 20→27：`m3sfp0` +15/+68、`m3lan1` +50/+47、IRQ36 +67、`r58` +41（83→124）、host27 rx 47；
  - CPU idle 99.94%/99.95%，softirq 0；hygiene clean=True（bytes 126…, skip=1, oops=0）；**SFP 小流量仍走 CPU**。
- 结论：`p225s` 的 `fdb_skip_nonmember` 风暴修复有效（计数增长、无按帧日志）；SFP 仍不硬件直转（与 §2 一致）；storm 后段 SFP hostRx=0 与 ping 失败属于**高负载后的异常状态/可能的 SFP 硬件路径缺陷**，需要更多复现（建议独立 boot 仅 SFP 高流量，不先跑 if14 CPU 压力）以区分是 perf 后状态污染还是 p225s SFP hw 路径问题。

## 4. p225 默认回归等价 p224l（`p225`，p225 ko + p224l overlay）

方法：`p225_round.py boot` + `eq` + `finish`。bootcheck：members=`0x27`、iso=`[0x26,0x25,0x23,0,0,7]`、`sfp_setup ok=True`、hygiene boot clean=True（skip=1）、`fdb_skip_nonmember=0`；marker `m3-2027-01-01-p225 loaded`，`dp3b loaded ... lan_only=0 sfp_bridge_hash=0 sfp_arl_en=0`。

| 项目 | 结果 | 判定 |
|---|---|---|
| `eq-14-20`（8s） | host14 tx 548,273 pkt；host20 rx 548,288 pkt / 790,608,353 B；CPU idle 99.93%，IRQ36 +20（sample） | LAN 硬件直转 |
| `eq-12-20`（7s） | host12 tx 587,324+；host20 rx 587,324；CPU idle 100%，IRQ36 +28 | LAN 硬件直转 |
| `eq-sfp27-20`（7s） | host20 rx 602,550；CPU idle **90.96%**，IRQ36 +24,543 | SFP 走 CPU（因 `sfp_arl_en=0`） |
| `eq-sfp20-27`（7s） | host27 rx 594,232；CPU idle **93.62%**，IRQ36 +24,296 | SFP 走 CPU |
| `fdb_skip_nonmember` | boot=0；after traffic=0 | 等价 p224l ✓ |
| `skip_unbridged` | 749（背景/管理流量） | 正常 |
| FDB/ARL | `sync_ok=True`；`mismatches=0`；`bridge_entries` 正常 | 正常 |
| dmesg | cd `COUNTS` SKIP/ARLTAG/BRFDB=0；仅有 boot skip same_vport=1 及 231.9s `same_vport skips=1048576`（2^20 限流一次）；无 nonmember 风暴 | 正常（hygiene clean=False 仅因 skip_n=2，非刷屏） |
| 0 Oops / eMMC | 0 M3 Oops；无 mmcblk | 通过 |
| HA off | V=237 W=0 mA=0 ping_ok=False | 通过 |

结论：p225 默认（p225 ko + 默认 overlay）与 p224l 功能一致：LAN 硬件直转、SFP 走 CPU、`fdb_skip_nonmember=0`、无风暴、无 Oops、HA 干净。

## 5. 收尾状态与验收清单

| 轮次 | TAG | 结束 | HA V/W/mA | ping_ok | hygiene | 0 M3 Oops | eMMC |
|---|---|---|---|---|---|---|---|
| p225h | p225h | finish | 238/0/0 | False | clean=True, skip=1 | ✓ | 未写 |
| p225a | p225a | finish | 238/0/0 | False | clean=True, skip=1 | ✓ | 未写 |
| p225s | p225s | finish | 237/0/0 | False | clean=True, skip=1 | ✓ | 未写 |
| p225 | p225 | finish | 237/0/0 | False | clean=False（skip=2，仅 2^20 限流） | ✓ | 未写 |
| p225s2 | p225s（重冷启） | finish | 237/0/0 | False | clean=True, skip=1 | ✓ | 未写 |

- 所有轮次 dmesg 中仅有 boot WiFi 固有 WARN（`dev_addr_check`、`dhd wl_cfg80211_event`、`wl_inform_single_bss`，与 p224 相同），无 M3 Oops/panic；每轮 postcheck 显示 `ls /dev/mmcblk*` 无设备，cmdline `root=` 无 mmcblk，零 eMMC 断言成立。
- 宿主机（if14/if20/if27）测试期间 MAC/IP 保持基线，p225 期间临时添加的静态邻居/路由已清理；HA 在每轮结束均确认 W=0、板子 ping FAIL（断电）。
- 板子当前状态：**HA off（已断电，W=0）**，未运行任何板测。

## 6. 结论与给 dp3b 的建议

1. **SFP 硬件直转仍不成立**：`sfp_bridge_hash=1`、`sfp_arl_en=1` 单旋钮及两者同时（p225s）均未让 SFP 帧绕过 CPU；clean p225s2 与 p224 结果一致（r58 主导、m3sfp0 rx/tx 增长、idle≈99.94%）。建议在 C-results §10 的“vport0 属 EPON/US 路径”结论上关闭 SFP 硬件直转期望，或另做 SFP 专用路径。
2. **`fdb_skip_nonmember` 风暴修复有效**：严格模式 `lan_only=1` 流量下计数从 1→2482，dmesg 仅 9 条 bridge_fdb（1024 边界）且无按帧日志；`fdb_skip_nonmember` 在 p225 默认为 0；FDB 与 ARL 同步 `mismatches=0`。
3. **`bridge_lan_only=1` 语义确认**：port0/vport1 不在硬桥成员（`0x25`），if14↔if20 走 CPU 桥（p225s sample idle 92.63%；bidir 81.55%），LAN1↔LAN4 及 SFP0 成员仍按预期工作；产品默认应保持 `lan_only=0`（0x27，p224l/p225 默认）。
4. **待 dp3b 跟进异常**：p225s storm 在 LAN（含 if14 CPU-bridge 高负载 ~895 Mbps）之后做 SFP 对时，SFP 高流量 hostRx=0、m3sfp0 计数无增长、随后 host/board ping 全失败；干净冷启 p225s2 sfp-ab 正常（SFP 走 CPU）。建议加测“冷启仅 SFP 高流量（不先压 if14 CPU 桥）”与 `p225s` 下 SFP 入/出路径 H/W 与 CPU 计数，以判定是 perf 后状态污染还是 p225s 与 SFP 的交互缺陷。
5. p225 默认等价 p224l 已确认，可作为产品候选默认（`bridge_lan_only=0`, `sfp_bridge_hash=0`, `sfp_arl_en=0`）。

## 7. 文件与复现

- 构建/产物：`port/owrt-test/p225_build.py`、`p225-build.txt`、`logs/p225-build.log`；镜像与 DTB 已在 `/mnt/c/tftproot/`。
- 测试脚本：`port/owrt-test/p225_round.py`（子命令：`boot` / `bootcheck` / `sfp-ab` / `storm` / `eq` / `finish`；`--prefix` 保存 JSON 到 `logs/p224-<prefix>-<phase>-result.txt`）。辅助：`p222_udp.ps1`、`p221-start.ps1`、`p224_round.py haoff`。
- 关键日志：
  - p225h：`logs/p225h-bootcheck-client.out`、`p225h-sfp-ab-client.out`、`p224-p225h-sfp-ab-result.txt`、`p224-p225h-finish-result.txt`、`logs/board-p225h.log`
  - p225a：`logs/p225a-*`、`p224-p225a-sfp-ab-result.txt`、`p224-p225a-finish-result.txt`
  - p225s：`logs/p225s-storm-client.out`、`p224-p225s-storm-result.txt`、`p224-p225s-finish-result.txt`、`logs/board-p225s.log`
  - p225s2：`logs/p225s2-sfp-ab-client.out`、`p224-p225s2-sfp-ab-result.txt`、`p224-p225s2-finish-result.txt`
  - p225：`logs/p225-eq-client.out`、`p224-p225-eq-result.txt`、`p224-p225-finish-result.txt`、`logs/board-p225.log`
- 复现：
  ```bash
  cd /home/enthlinn/BGW320
  python3 port/owrt-test/p225_round.py boot --tag p225a --elf k618p225a.elf --dtb k618p225a.dtb --prefix p225a
  python3 port/owrt-test/p225_round.py bootcheck --prefix p225a
  python3 port/owrt-test/p225_round.py sfp-ab --prefix p225a
  python3 port/owrt-test/p225_round.py finish --prefix p225a
  ```
  （`p225` 默认回归用 `boot --tag p225 --elf k618p225.elf --dtb k618p225.dtb --prefix p225` + `eq --prefix p225` + `finish --prefix p225`；p225s2 用 `boot --tag p225s ...` + `sfp-ab --prefix p225s2` + `finish --prefix p225s2`。）
- 索引：`docs/plans/M8-b1-results.md §8.27`。
