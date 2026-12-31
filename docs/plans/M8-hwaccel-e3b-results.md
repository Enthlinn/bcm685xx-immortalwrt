# M8 硬件加速 E3b（跨 vport 硬件 FWD）板测结果

日期：2026-12-31
板测代理：board-b1（唯一板锁）
相关镜像：`k618p204.elf`（md5 `2774171d4a169695b0cb8a1661eac40b`）、`k618p204b0.elf`（md5 `4bcb082da3cd2fd7e42a755e0ade897f`）、DTB `k618p204.dtb`（md5 `3e9ecab17c3cfdecfec12f151f0342bc`）
前置基线：p202 跨 vport 静态 ARL FWD 已验证为 **目标 0 帧、入口 trap**（见 [M8-hwaccel-e3-results.md](M8-hwaccel-e3-results.md)）。

## 1. 配置与冷启确认

- 测试 `p204`：`bridge_iso_map=0x3f`（p203 基线 + `bridge_iso_map=0x3f def_flow_mode=0 ffc=0`），`egress_isolation_en` 未改（=0）。
  - 冷启 `booted True`（`logs/board-p204.log`），`uname -r=6.18.69`，cmdline `root= rootwait ...`。
  - dmesg：`m3-2026-12-31-p204 loaded`；`m2 loaded def_flow_mode=0 def_flow_sel=295 bridge_iso_map=0x3f e3_vport=2 ffc=0`；`vport_cfg[1..5] after ... egress_isolation_map=0x3f`；`vport_cfg[0] ... egress_isolation_map=0x3f`；`bridge hash add vport=1..5 iso=0x3f ... ext=000035003f00 int=003f00`。
  - `arl_dump`（冷启 ~50 s）：4 项 valid（if12 vport5、if27 vport0、if20 vport2、if14 vport1，均 `aging=0 static=0`），`learned=4`。
- 对照 `p204b0`：`bridge_iso_map=0`（p203 基线 + `bridge_iso_map=0 def_flow_mode=0 ffc=0`）。
  - 冷启 `booted True`（`logs/board-p204b0.log`），`uname -r=6.18.69`。
  - dmesg：`m2 loaded ... bridge_iso_map=0x0`；`vport_cfg[1] after ... egress_isolation_map=0x0`；`bridge hash add vport=1 vid=0 iso=0x0 ... ext=000035000000`；`arl_dump` 同样 4 项 valid。
- 主机：if20=192.168.1.100/24（00-E0-1A-5C-24-A6，LAN1/port1）、if27=192.168.1.101/24（00-16-31-F0-79-8D，SFP/X520）、if14=192.168.1.171/24（00-E0-4C-68-0D-D4，LAN0/port0）；`m3sfp0` 手动 `ip link set up` 后 UP/LOWER_UP。
- 测试工具：`port/owrt-test/p202_e3_cap.ps1`（加 Permanent 邻居→源网卡发 `ping -n 5`→目的网卡 `pktmon` 抓 ICMP→读目的网卡统计并清理邻居）。报告位于 `C:\temp\m8-e3\p204*-report.txt`，已拷入 `port/owrt-test/logs/`。

## 2. 测试结果

| # | 镜像 | 方向（源→目的） | 主机 ping | 目的端 pktmon/统计 | 板端入口计数 | m2_fc reason 变化 | 判定 |
|---|---|---|---|---|---|---|---|
| B1 | p204 | if20→if27（.100→.222，目的 MAC 00:16:31:F0:79:8D） | 5 发 0 收 | `P202_CAP icmp_req=0`；if27 rx/tx=0/0（rx=0 不变） | m3lan1 rx **0→5 packets**（370 bytes，入口 trap）；m3sfp0/br-lan 无对应增加 | 测试后 `total=385 flow(r2)=0 r16=6 r41=0`，`reason[58]=379`（未取测试前基线，r16=6 与 5 帧量级相符但不能排除背景） | **未 FWD**（trap 到 CPU，目标 0） |
| B2 | p204 | if27→if20（.101→.223，目的 MAC 00:E0:1A:5C:24:A6） | 5 发 0 收 | 源 if27 tx=5；目的 if20 rx 保持 42678 不变；`P202_CAP icmp_req=0` | m3lan1 rx 保持 370/5 不变；m3sfp0 rx 增加（背景+入口，28→42 pkts）；m2_reason `total 385→396`、r16=6 不变、r41=0、r58=379→390 | 增量落在 r58（SFP 背景未知 DA/SA），无目标转发 | **未 FWD**（目标 0） |
| B3 | p204 | if14→if20（.171→.224，目的 MAC 00:E0:1A:5C:24:A6） | 5 发 0 收（r1 因 if14 掉 DHCP 成 APIPA 无效；恢复 .171/24 + 静态路由/邻居后 r2 仍 0/5）；`SRC_STATS if14 rx=157 tx=164`（+6，包确实发出） | `P202_CAP icmp_req=0`；目的 if20 rx 保持 42678 不变 | **m3lan0 rx 始终 0/0**；m2_reason `total 406→500` 增量全在 `reason[58]`（400→494，SFP if27 背景），**r16 保持 6**（无新增 trap） | 无入口 trap、无目标 FWD → 帧在硬件内被丢弃或路径异常 | **未 FWD（且无 trap）** |
| C1 | p204b0 | if20→if27（同上） | 5 发 0 收 | `P202_CAP icmp_req=0`；`DST_STATS if27 rx=0 tx=5` | m3lan1 rx 219→264（+45，背景 DHCP/IPv6/ARP 混入，未能干净取 5 帧）；m3sfp0 rx 13→30（+17 背景） | `cfg bridge_iso_map=0x0`；`total 1320→1574`、**r16=11→11 不变**、r17 1068→1283、r58 241→280；无对应新 trap | **未 FWD**；`bridge_iso_map=0` 同样无法跨口转发 |
| C2（附加） | p204b0 | if27→if20（.101→.223） | 5 发 0 收 | `P202_CAP icmp_req=0`；目的 if20 rx 85145→85154（+9，背景）/tx +8；无 ICMP | 源 if27 tx=10（5 ping + ARP） | 未单独取 m2_fc 差值；目标 0 帧 | **未 FWD** |

补充：p204 三方向测试中板端 m3lan1/m3sfp0/m3lan0 的 `/proc/net/dev` 计数与 `m2_fc` 均取自测试前后（`logs/p204-b0-stats.txt`、`p204-if20-if27-board.txt`、`p204-if27-if20-post.txt`、`p204-if14-if20-post3.txt`、`p204-m2fc-after-if20-if27.txt`）。p204b0 的 `m3lan1` 初始即有 219 packets（DHCP/邻居发现背景远高于 p204 的 0），这是 C1 入口计数不干净的原因。

## 3. 结论与分析

1. **E3b 未通过（硬件跨 vport FWD 未观测到）**：p204 在 `bridge_iso_map=0x3f` 下，三个跨口方向均未在目的网卡抓到任何测试帧；`if20→if27` 仍以 CPU trap 处理（m3lan1 rx +5 包、目标 0）；`if27→if20` 目标 0；`if14→if20` 甚至未见 m3lan0 入口计数增加与 reason16 增量。
2. **`bridge_iso_map=0x3f` 不是充分条件**：p204b0 将 map 设为 0 后，`if20→if27` 与 `if27→if20` 仍目标 0 帧。因此不能简单归因于 0x3f 的隔离位；更可能是 `egress_isolation_en=0`（未使能隔离/转发矩阵）、bridge hash/VLAN 结果字段或 stock egress forwarding matrix 缺失导致跨口 FWD 路径被丢弃或回落到 trap。
3. **`if14→if20` 的特殊现象**：p204 下主机 if14 确实发出 5 个包（tx +6），但 m3lan0 rx 保持 0、m2 reason16 不增、目标 if20 0 帧；说明同子网跨口流量既未硬件转发也没有以 reason16 trap。结合 p204e2 的 E2 测试（if14 发未知网段 192.168.99.99，帧进入 CPU 路由并回 ICMP net unreachable，`reason[41] ip_flow_miss` 增加），port0 的接收/上 CPU 路径本身是通的，因此 p204 的 if14→if20 更像硬件 DA 命中（已知目的 vport2/1）后尝试 bridge FWD，却因 egress 隔离/转发矩阵配置不完整被静默丢弃，未落到 CPU trap。
4. **p204 的 m2_fc 基线**：`cfg def_flow_mode=0 def_flow_sel=295 bridge_iso_map=0x3f`，`flow(r2)=0`；reason 以 `ip_flow_miss(r41)`、`unknown_sa(r16)` 及 `reason[58]` 为主。p204b0 的 `bridge_iso_map=0` 使 `r16` 保持 11（未因测试增加），`r17/r58` 随背景增长；无证据表明 map=0 可恢复 FWD。
5. **与任务预期差异**：任务预期 p204b0 对照“0 帧、入口 rx +5”；实测 p204b0 目标 0 帧成立，但入口计数受背景流量污染未能干净分离 +5，且 `reason16` 未增。p204b0 的 `m3lan1` 背景来自 hosts/Windows 的 DHCP/IPv6/ARP，非测试包。

## 4. 异常与风险

- p204/p204b0 两个 ELF 的版本串/loaded 仍为 `m3-2026-12-31-p204`（p204b0 是同一 ko 加不同 overlay），无法从 dmesg marker 区分 b0，只能靠 `bridge_iso_map=0x0` 行确认；测试时已记录 `m2 loaded` 与 vport_cfg 行。
- p204 测试中 if14 一度从静态 .171 掉成 DHCP APIPA（Windows 侧），补齐静态 IP/邻居/路由后才重测；`Find-NetRoute 192.168.1.77` 在 Windows 上优先命中 if25 默认路由（`ping -S .171 .77` if14 tx=0），不能用作 if14 路径判断；这些已记录并通过 `SRC_STATS`/`P202_CAP` 复核。
- p204 HA off 后 metering `V=236 W=12 mA=50`；p204b0 HA off `metering V=234 W=0 mA=0`（正常）。
- p204e2 的 E2 测试证明 if14 帧可上 CPU（r41 +11，板回 ICMP net unreachable），因此 B3 的“m3lan0 rx=0、无 r16”不是主机未发包或 port0 PHY 断，而是 p204 配置下跨口转发路径的结果。

## 5. 下一步建议

1. 在 p204b0 之上单独打开 `egress_isolation_en=1`（或按 stock 配置补齐 egress forwarding matrix / bridge hash result 映射），复测 `if20→if27`、`if27→if20`、`if14→if20`，区分“0x3f 隔离位”与“隔离未使能/矩阵缺失”。
2. 增加对照：从 if14 发**学习不到目的 MAC 的未知单播/跨网段**流（如 p204e2 E2 的 99.99），同时记录 `m2_reason` 与桥 FDB；确认同子网 DA 命中时硬件是 FWD-drop 还是 trap。
3. 在 `p204` 下补 p204→p204b0 的 `m2_fc` 逐字段对比（`egress_isolation_en`、`bridge hash` 的 `ext/int`、`cpi`/`tbl`）并核查 stock 驱动是否要求 `egress_isolation_en=1` 或 `port_isolation_map` 全 1 之外的 enable 位。
4. p204b0 复测时先禁用 host 侧背景 IPv6/ARP（或等待安静窗口），以获得干净的入口 +5 计数。

## 6. 证据与日志索引

日志目录：`port/owrt-test/logs/`
- p204：`board-p204.log`、`p204-boot-dmesg.txt`、`p204-b0-stats.txt`、`p204-if20-if27-board.txt`、`p204-if27-if20-post.txt`、`p204-if14-if20-post3.txt`、`p204-m2fc-after-if20-if27.txt`、`p204-link-check.txt`、`p204-phy-check.txt`、`p204-postcheck.txt`、`p204-ha-before.txt`、`p204-ha-after.txt`、`p204-if20-if27-*report.txt`、`p204-if27-if20-*report.txt`、`p204-if14-if20r2-*report.txt`。
- p204b0：`board-p204b0.log`、`p204b0-boot.out`、`p204b0-verify.txt`、`p204b0-before.txt`、`p204b0-setup2.txt`、`p204b0-m2-after.txt`、`p204b0-after.txt`、`p204b0-if20-if27-*report.txt`、`p204b0-if27-if20-*report.txt`、`p204b0-postcheck.txt`、`p204b0-ha.txt`。
- 主机临时配置已清理：删除 if14 的 192.168.99.99/32 路由/邻居与 if20 的 10.0.0.1/10.0.0.2 临时项；if14 已恢复 DHCP；if12/if20/if27 保留 192.168.1.104/192.168.2.106+192.168.1.100/192.168.1.101 基线；板子两轮均 HA off（p204 W=12、p204b0 W=0）。
