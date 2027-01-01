# M8 路线 C1（p222）板测结果：L2 ARL 硬件桥产品化

状态：**板测完成（默认 p222 + 回退 p222c0 + SFP 专项复测）**；2027-01-01，board-b1。
对象：`k618p222.elf`（md5 `907df8eb63479a5cbc13ecb2c154bdd8`，sha256 `c12371d2…3398d050`）/ `k618p222c0.elf`（md5 `9506941241efab3e3c1c6ba73578baf0`）/ DTB `3e9ecab17c3cfdecfec12f151f0342bc`；实现与构建说明见 [M8-hwaccel-C-results.md](M8-hwaccel-C-results.md)，测试计划见 [M8-hwaccel-p222-board-test-plan.md](M8-hwaccel-p222-board-test-plan.md)。
板测配置：`TAG=p222/p222c0/p222s IFINDEX=20 SET_PORT=1`。宿主机接线按现状：if14（00-E0-4C-68-0D-D4，192.168.1.171）→板 port0/vport1；if20（00-E0-1A-5C-24-A6，192.168.1.100 + 192.168.2.106）→board LAN1/port1/vport2（引导口）；if12（00-E0-4C-68-00-20，192.168.1.104）→port4/vport5；if27（00-16-31-F0-79-8D，192.168.1.101）→SFP/vport0。所有轮次冷启均经 HA off 12s→on→CFE `set_port 1`+`ldt`+`r`；`uname -r=6.18.69`、cmdline `root=`（无 mmcblk）、`/dev/mmcblk*` 不存在（零 eMMC 断言通过）、不 rmmod。

## 0. 结论摘要（按需求映射）

| 需求 | 结论 | 关键证据 |
|---|---|---|
| (a) 默认多口已知单播硬件直转 | **LAN 口 PASS；SFP 未走硬件** | if14/if20/if12 三对已知流 824–927 Mbps，目的 NIC 收到全部/1G 限速内帧；板 `m3lan0/1/4` netdev 测试帧增量 0，IRQ36 +0…+6，CPU idle 99.94–100%。**SFP vport0 默认未直转**，见 (e) |
| (b) FDB/ARL 对照、station move、300s 老化 | **PASS（有测试工具/环境限制）** | 初始 ARL 3 项与 `brctl showmacs` 一致（MAC↔vport：if12→vport5、if20→vport2、if14→vport1）；动态/迁移/老化日志与 `arl_dump` 一致；move20↔12 后 ARL `moved=1` 且 A6 条目 vport 2→5，5/5 帧到新口；aging 300s 观察到 `removed tick=2 idx=572 mac=00:e0:1a:5c:24:a7`、kept=3/removed=1。板端无 `bridge` 命令，`bridge fdb show` 无法执行；`p222_move.ps1` 备份/恢复状态有缺陷（手工恢复） |
| (c) 未知 DA/BC/MC、管理与泛洪 | **回退路径已验；默认路径脚本/观测不完整** | 回退 p222c0b：BC/MC 10 帧由 CPU 桥泛洪（m3lan0 rx +10，br-lan rx +16，m3lan1/4 tx +26/28，m3sfp0 tx +32/33，IRQ36 +16/+15）；未知 DA 2 帧 m3lan0 rx+2、`unk_sa +2`；已知帧 5/5。默认 p222 首次 MC/BC 测试脚本 rc=1（旧 p222_udp.ps1 参数问题，后已修）；默认管理 host→板 ping 3/3、SSH TCP OPEN、打流中管理正常；板→host 仅 if20 通，if14/12/27 初次 100% loss（待查） |
| (d) 回退（arl_learn=0）CPU 桥 | **PASS** | 6 对性能全部通过；板 netdev rx/tx 与测试帧同量级，IRQ36 +30k…+50k，idle 92.6–96.1%（默认 99.9–100%）；SFP 双向经 CPU 桥也通 |
| (e) SFP 与 WiFi 回归 | **WiFi 成员/服务在；SFP 暴露出产品缺陷** | wl0/wl1/wl2 在 br-lan，hostapd 3 个 PID 在；未做 WiFi 客户端负载测试。SFP：默认 boot `m3sfp0` DOWN 且不在 br-lan，需手工 `ip link set m3sfp0 up` + `brctl addif br-lan m3sfp0`；加桥后已知流仍全部经 CPU 桥（m3sfp0 rx=724,770 / m3lan1 tx=724,791，IRQ36 +28k/8s，idle 89.8–90.6%），并伴随每帧 `arl_learn: skip same_vport` 日志刷屏（已溢出 dmesg 环，见 §4） |
| (f) 稳定性/零 eMMC/HA | **无 M3 Oops；HA metering 未归零（W=0–12）** | 默认/回退 postcheck Oops/BUG 计数 0（仅 boot 期 WiFi dhd WARN 与 PHY port4 轮询）；无 lockdep/panic；HA off entity/siblings off、板 ping FAIL；metering 默认 W=12 mA=50、p222s W=12、p222c0 W=12、最终 p222c0b W=0 mA=0（HA 电表在断电后未稳定归零） |

**最重要的发现（建议 dp3b 优先处理）**：
1. **SFP vport0 在 p222 默认配置下没有进入硬件 ARL 直转路径**（或每帧被复制上 CPU）：SFP↔LAN 流经 CPU 桥转发、IRQ36 大幅上升、idle 掉到 ~90%，并产生 1.38M 次 `arl_learn: skip same_vport` 日志；10G SFP 场景会持续写满 dmesg 环并拖累 CPU。
2. **`arl_learn: skip same_vport` 无速率限制/per-frame 打印**：8s SFP 打流即 717k–1.38M skips，128KB dmesg 环在数秒内被覆盖（boot 的 `p222 loaded` marker 也因 PHY port4 刷屏/环覆盖无法在后续 dmesg 中找到）。
3. **PHY port4 每 20ms 打印 `poll[..] rc=0 link=0 speed=unknown`**：boot 后持续刷屏，覆盖 dmesg 环；需限速或静默无 link 端口。
4. **板端缺 `bridge`（iproute2 bridge）命令**：`bridge fdb show` 不可测，只能 `brctl showmacs`；建议板端镜像补 `bridge` 或改用 netlink 工具。
5. **默认配置下板发起的 ICMP 到 host if14/12/27 失败**（host→板与主机侧 SSH 正常），回退下 if14/20/27 正常、if12 仍失败；需排查本地 MAC/未知 DA/ARP 回复路径或 Windows 防火墙差异。
6. **SFP 上电/入桥未自动化**：p222 默认 boot 无 m3sfp0 up/入 br-lan（members=0x26，仅 vport1/2/5），SFP 测试前必须手工 up+`brctl addif`（入桥后 members=0x27、iso=0x26/0x25/0x23/0x0/0x0/0x7）。

## 1. 默认 p222 启动与配置（冷启）

- 产物/版本：p222 ELF md5 `907df8eb63479a5cbc13ecb2c154bdd8`；overlay（见 `logs/p222-bootcheck-overlay.txt`）：`stage=3 enable_writes=1 lport_ports=0x13 nd_lport_mask=0x13 phy_init=1 phy_poll=60 phy_poll_interval_ms=100 phy_wait_ms=30000 link_cfg=1 netdev_mode=1 diag=0 pon_mode=ae10 pon_laser=1 sfp_dp=1 sfp_dp_mask=0xf sfp_rx_path=0 sfp_tx_path=1 sfp_us_queue=-1 sfp_fix_mask=0x3f sfp_dp_diag=1 arl_learn=1 arl_age_sec=300 bridge_iso_map=0x3f bridge_hash=1 bridge_lan_only=0 arl_bridge_sync=1 arl_fdb_sync=1 def_flow=1 def_flow_action=2 def_flow_mode=0 def_flow_sel=295 ffc=0 tx_qos_map=1 e5_enable=0 e5_cpu_redirect=0`。
- 链接：`m3lan0/m3lan1/m3lan4` UP（MAC 7d:37/7d:3c/7d:3e，均 master br-lan）；`m3sfp0` **DOWN**（无 master，MAC 随机 `76:d5:1b:4c:16:ca`，`m3sfp0` 无 carrier 读数 error）；`br-lan` UP 192.168.1.77/24，MAC 7d:3c。
- ARL/FDB 基线：`arl_dump` cfg `arl_learn=1 tracked=3 learned=3 skip=0 moved=0 age_sec=300 c1(bridge_iso_map=0x3f bridge_sync=1 lan_only=0 fdb_sync=1 members=0x26 iso=0x0/0x24/0x22/0x0/0x0/0x6 updates=3) rx(mc=0 bc=0 unk_da=0 unk_sa=286)`；ARL[0] if12→vport5，ARL[1] if20 A6→vport2，ARL[2] if14→vport1。`brctl showmacs` 同 3 个 host MAC（p1/p2/p3/5 对应 vport1/2/5）+ 各本地 MAC。`bridge fdb show` 报 command not found（板端仅 brctl）。
- dmesg marker：bootcheck 时 `dmesg | grep -Ei 'p222 loaded|m3-.*loaded'` 未命中（`p222 loaded` 行在启动早期已被 PHY port4 轮询/环覆盖）；当前可读的是 `arl_learn=1: software SA learn armed` 及运行日志。p222 身份由 overlay 参数、ELFM 文件 md5 与 `arl_dump` 的 C1 字段（`bridge_sync=1…`）确认；p222c0b 启动日志中可见 `p217 loaded ... version=m3-2027-01-01-p222`。
- WiFi：hostapd 3 进程（PID 2556/2597/2645）在；wl0/wl1/wl2 均 master br-lan；无 `iw`/`wifi` 工具，未做客户端关联/吞吐。

## 2. (a) 默认 p222 多口已知单播硬件桥性能

源文件 `logs/p222-pairs-result.txt`、`logs/p222-run-p222-part1.txt`（每对 15s，双向 20s；发包 1400B UDP，宿主机 PowerShell UDP 脚本 + pktmon 校验；板侧 CPU 为 5s `/proc/stat` 采样）。板侧 netdev 增量只统计 `m3lan0/1/4/m3sfp0` 与 `br-lan`，括号为背景流量。

| 方向/时长 | 发送 | 目的主机收帧 | 板 netdev 测试帧增量 | IRQ36 Δ | CPU idle / softirq / sys | 判定 |
|---|---|---|---|---|---|---|
| if14→if20 15s | 1,104,267 帧 / 824.52 Mbps | 1,592,354,882 B（=全部帧，100%） | 0（m3lan 仅 28 帧背景） | +6 | 100.00 / 0.00 / 0.00 | **HW PASS** |
| if12→if20 15s | 1,241,093 帧 / 926.68 Mbps | 1,717,824,318 B（~96%，受 if20 1G） | 0 | +2 | 99.97 / 0.00 / 0.03 | **HW PASS** |
| if14→if12 15s | 1,144,926 帧 / 854.88 Mbps | 1,650,983,292 B（100%） | 0 | +2 | 99.94 / 0.00 / 0.03 | **HW PASS** |
| if14↔if20 双向 20s | A→B 1,594,559 帧 / 892.95 Mbps；B→A 0.479s 仅 32,385 帧后 PS 异常中止 | host20 rx 2,299,355,026 B；host14 rx 46,699,344 B | 0 | 0 | 99.98 / 0.00 / 0.02 | **A→B PASS；B→A 测试工具中止** |
| if20→if27 0.271s | 23,594 帧后 PS error `An`（m3sfp0 未 up/未入桥） | host27 rx 0 B | m3sfp0 0；m3lan1 rx 背景 1,311 | +21 | 99.81 / 0.06 / 0.12 | 默认失败（SFP 未启用） |
| if27→if20 15s | 1,560,740 帧 / 1165.35 Mbps | host20 rx 1,868 B（无测试帧） | m3sfp0 0 | 0 | 99.97 / 0.00 / 0.03 | 默认失败（SFP 未启用） |

说明：
- 三对 LAN 已知单播均实现硬件直转：目的主机收满（或 1G 限速内），板 CPU 侧 netdev 计数与 IRQ36 基本不随数据帧增长（+0…+6/15s 采样），CPU idle≈100%，与需求 (a) 判据一致（p206 基线 ~900Mbps/idle≥99% 量级）。
- 默认 if14↔if20 双向 B→A 在 0.479s 后由宿主机 UDP 发送端异常中止（`An` 错误，疑 SendAsync 缓冲/端口问题），非板丢包；需修 PS 脚本后重测双向 B→A 满速。
- 默认 SFP 失败是**部署配置现状**（m3sfp0 DOWN/未入 br-lan），不是 ARL LAN 直转失败；SFP 手工入桥后的复测见 §4。

## 3. (b) FDB/ARL 对照、station move、aging

- **FDB ↔ ARL**：`brctl showmacs br-lan` 与 `arl_dump` 在初始/打流后 MAC↔port 一致（if12 00:e0:4c:68:00:20→port3/vport5；if20 00:e0:1a:5c:24:a6→port2/vport2；if14 00:e0:4c:68:0d:d4→port1/vport1）。`bridge fdb show` 无法执行（板端无 bridge 命令）；`arl_dump` 的 `c1` 计数 `updates=3/4`、`ev=4/0/0`、`notify=4/0/0` 表明 ARL→bridge 通知在跑。动态学习项未 pin（`fdb_pins=0`），符合“动态学习不写 pin”预期。
- **station move（20↔12）**：`p222_move.ps1` 首次 20↔27 首轮因 PowerShell 属性/参数问题失败（`找不到与参数名称“InterfaceIndex”匹配的参数`、自动恢复 `Hashtable→Int32` 错误；日志 `p222-move-*`）；修改脚本用 `-Name`/`$ad.Name` 后 move20↔12 成功：
  - `move`：if20 MAC 改临时 A7、if12 改 A6；`P222_MOVE_DONE`（`logs/p222-move12-move.txt`）。
  - 触发：从 if14 发 5 帧目的 A6 到 192.168.1.230（邻居静态指向 if12）；全部 5/5 收到（`dstRxPkts=5`，`logs/p222-move12-check-ps.txt`）。
  - ARL：`arl_learn: moved total=1 mac=00:e0:1a:5c:24:a6 old_vport=2 new_vport=5 idx=696`；`bridge_fdb: del ... vport=2`、`add ... vport=5 by_user=0 rc=0`；`arl_dump` 中 A6 项由 rel=572/vport2 变 rel=696/vport5，`moved=1`（`logs/p222-move12-d1.txt`/`p222-move12-after-arl.txt`）。
  - 恢复：`restore` 操作读取了**上次 20↔27 的旧备份**（把 if27 设为 A6）导致 MAC 冲突报错，需手工 `Set-NetAdapter` 恢复 if12/if20/if27 原 MAC 与静态路由；属测试脚本备份文件管理缺陷，不涉及驱动；最终 host MAC/路由已恢复基线（已核对 if12=00-E0-4C-68-00-20、if20=00-E0-1A-5C-24-A6、if27=00-16-31-F0-79-8D、IP 正常）。
- **aging（300s）**：默认 p222 静默后每约 31–32s 观察：
  - 0/31/62/95/127/159/191/223s：`learned=4 kept=4 removed=0`（ARL 含 A7）；
  - 255s 左右：`arl_age: removed tick=2 idx=572 mac=00:e0:1a:5c:24:a7 vid=0 aged_removed=1`、`scanned=4 pinned=0 kept=3 removed=1 errors=0`；ARL valid 4→3（A7 被老化删除）。A6/D4/20 等活跃/近期项保留。
  - 重学检查：A7 删除后触发 ping `.100/.104`，dmesg 未出现新 learn 日志（当时 host if20 仍处于迁移后的临时 MAC/恢复流程，源 MAC 与预期不符，重学未完成）；clean 状态下的 aging 后重学需在下一轮修复 host MAC 恢复后复测。`arl_age_sec=300` 老化功能本身已验证生效。
  - 备注：老化期间 P222 C1 `age` 计数：`kept=7 removed=1`（累计）；`arl_learn: skip same_vport` 也在 SFP 测试中大量出现（见 §4）。

## 4. (e) SFP vport0 回归（p222 默认 + p222s 手工入桥）

### 4.1 默认 boot（未手工配置）
- `m3sfp0` DOWN、无 carrier、不在 br-lan；`members=0x26`、`iso=0/0x24/0x22/0/0/0x6`。
- 此时 if20↔if27 SFP 失败（见 §2 两行）；同时 `PHY port4 ... poll[..] link=0 speed=unknown` 每 20ms 刷屏（bootcheck 早段即覆盖 dmesg 环）。

### 4.2 手工 `ip link set m3sfp0 up` + `brctl addif br-lan m3sfp0`（p222s）
- 状态：m3sfp0 carrier=1、operstate up、MAC 随机 `4e:21:9c:9b:3c:5a`（后续一次为 `de:b2:a2:3b:68:64`）；约 2.4s 后 br-lan port7 forwarding；`bridge sync` members 0x26→**0x27**，iso=`0x26/0x25/0x23/0x0/0x0/0x7`；`arl_dump` 学到 if27 `00:16:31:f0:79:8d → vport=0`（rel=236）。
- `ping -S 192.168.1.101`（板源 SFP）在入桥前 100% loss；入桥后 ping .101/.100 均通，host→板 ping `.77` 通（`logs/p222-p222s-after-pingS.txt`）。
- 单向 1000 帧 UDP 27→20：host20 `ReceivedUnicastPackets +1000`、`ReceivedBytes +1,443,118 B`；`P222_MOVE`/HWPERF 校验通过；`m3sfp0` rx 相应增长；SFP 转发可用。
- 8s 双向压测（`logs/p222-p222s-sfp20-27-pair-result.txt`、`logs/p222-sfp27-20-result.txt`）：
  - **if27→if20 8s**：host27 txB 1,048,016,824；host20 rxB 969,344,646；板 `m3sfp0` rx **724,770 帧 / 1,045,117,744 B**、`m3lan1` tx **724,791 帧 / 1,045,118,857 B**；IRQ36 **+28,233**；CPU idle **90.57%**（soft 2.63/sys 6.80）。
  - **if20→if27 8s**：host20 txB 974,034,950；host27 rxB 974,036,809；板 `m3lan1` rx **675,475 帧 / 974,034,950 B**、`m3sfp0` tx **675,518 帧 / 974,038,214 B**；IRQ36 **+28,487**；CPU idle **89.84%**（soft 2.67/sys 7.49）。
- **问题证据**：
  - 板 netdev `m3sfp0 rx / m3lan1 tx` 与测试帧同量级、每 8s IRQ36 约 +28k、idle 仅 ~90% → **SFP 帧全程走 CPU bridge，而不是硬件 ARL 直转**（与 LAN 0 计数/99.9–100% idle 形成对比）。
  - dmesg 被 `xrdp_m3: arl_learn: skip same_vport` 淹没（if27 MAC vport=0、if20 MAC vport=2，`skips` 递增到 1,380,864+，累计 `arl_learn` skip=1,382,760，dmesg 环覆盖；见 `logs/p222-p222s-dmesg_tail.txt`、`p222-p222s-skipcount.txt`、`p222-p222s-all.txt`）。说明 SFP 帧在 CPU 路径被 `arl_learn_rx` 再次处理并每帧打日志（同一 vport 已学 → skip）。
  - p222s 全轮 postcheck：`Oops|BUG` 计数 **0**；IRQ36=57,271；ARL valid=4；`m2_fc` 正常；无 eMMC；`uname 6.18.69`。HA off p222s `W=12 mA=50 V=238`，板 ping FAIL。

**SFP 结论**：SFP 物理/驱动链路和跨桥转发可工作，但 p222 C1 当前实现**没有把 vport0 纳入硬件直转**（或 SFP 默认流仍 trap CPU），且逐帧 skip 日志导致 CPU 负载与 dmesg 刷屏；应作为产品阻断缺陷修复（建议：查 vport0 bridge hash/egress/iso 与 flow0 路由、ARL 学习是否对 vport0 误判/CPU 拷贝路径；把 skip same_vport 改为限速/计数汇总）。

## 5. (c) 未知 DA/BC/MC、管理与泛洪

### 5.1 回退 p222c0b（`arl_learn=0`，CPU bridge 路径；`logs/p222-c0b-*`、`p222-c0b-summary.txt`）
- 环境：p222c0 ELF md5 `9506941241efab3e3c1c6ba73578baf0`；overlay `arl_learn=0 arl_bridge_sync=0 arl_fdb_sync=0 bridge_lan_only=0 bridge_iso_map=0x3f`（其余同 p222）；boot 见 `m3-2027-01-01-p222 loaded`；`arl_dump valid=0, tracked=0`（无学习）；m3sfp0 手工 up+bridge add（同上，入桥后 members=0x27）。
- **管理面**：空载板→host14/20/12/27 中 14/20/27 3/3（0% loss），if12 100% loss（同默认 p222 的 if12 现象，疑 host12 防火墙/ICMP 策略）；host→板 `.77` 3/3 0% loss（`-S 192.168.1.100`）、SSH TCP OPEN。打流（if14→if20 15s 880.69 Mbps，1,179,492 帧）期间 host→板 ping 3/3、SSH OPEN、板→host .100/.101 均 3/3 0% loss。
- **MC/BC（10 帧，来源 if14 → br-lan 泛洪）**：
  - Broadcast：m3lan0 rx 10P/14k B（测试帧到 CPU）、br-lan rx +16P、m3lan1 tx 26P、m3lan4 tx 26P、m3sfp0 tx 32P；IRQ36 +16；pktmon dstRxB 14,420；CPU bridge 泛洪符合预期。
  - Multicast：m3lan0 rx 10P、br-lan rx 15P、m3lan1 tx 28P、m3lan4 tx 28P、m3sfp0 tx 33P；IRQ36 +15；pktmon dstRxB 174。
  - 说明：发 10 帧而 tx 增量 26/28/32/33 含背景（WiFi/桥控帧），关键观测是 m3lan0 rx 精确 +10P 且 IRQ36 增长。
- **未知 DA（2 帧，目的 02-00-00-00-00-99 / 192.168.1.229）**：srcTxPkts 2；m3lan0 rx +2P、br-lan rx +9P、m3lan1/4 tx +18P、m3sfp0 tx +19P（含背景）；IRQ36 +9；`arl rx(... unk_sa=6,571,577→6,571,579 +2)`；因 `arl_learn=0`，`unk_da=0`（不建表/不区分），全部由 CPU bridge 泛洪；**已知帧随后 5 帧 if14→if20 5/5 收到**（dstRxPkts 5）。
- **注意**：默认 p222 路径的 MC/BC 脚本首次运行 rc=1（旧 `p222_udp.ps1` `-Broadcast/-Multicast` 启动参数问题，后修）；默认 p222 未知 DA 初次测试 `unk_da` 未随 2 帧增长（脚本只发 2 帧且当时 ARL 计数/路径待核）；**默认路径的 BC/MC/未知 DA 需用修好的脚本重测**（p222c0b 结果不作为默认 HW 路径的 BC/MC 行为证明）。
- **DHCP**：本板固定 IP + 静态路由，未运行 DHCP server/client；DHCP 回归未覆盖（仅 ARP/ICMP/SSH 管理面验证）。

## 6. (d) 回退 p222c0b（arl_learn=0）CPU 桥性能

每对 10–15s，1400B UDP；fallback 模式下板 `m3lan0/1/4/m3sfp0` netdev rx/tx 与测试帧同量级、IRQ36 大幅增加、CPU idle 降至 92.6–96.1%（5s 采样；p206c0 历史整段 15s 观测约 86–88%，本轮采样口径不同但方向一致；默认 p222 为 99.9–100%）：

| 方向/时长 | 发送 | 目的主机收 | 板 netdev 增量（测试帧同量级） | IRQ36 Δ（全时长） | idle / soft / sys |
|---|---|---|---|---|---|
| if14→if20 15s | 1,125,316 帧 / 840.24 Mbps / err0 | host20 rx 1,622,708,645 B | m3lan0 rx 1,125,321P/1,622,706,663B；m3lan1 tx 1,125,364P/1,622,715,782B | +50,137 | 96.05 / 2.49 / 1.46 |
| if12→if20 12s | 1,096,936 帧 / 1023.81 Mbps | dstRx 1,020,281（93%，1G 限速） | m3lan4 rx 1,096,913P/1,581,748,546B；m3lan1 tx 1,096,938P/1,581,749,871B | +46,629 | 94.24 / — / — |
| if14→if12 12s | 983,291 帧 / 917.74 Mbps | dstRx 983,291（100%） | m3lan0 rx 983,293P；m3lan4 tx 983,323P | +45,643 | 94.31 / — / — |
| if14↔if20 10s 双向 | A→B 847,052 帧/948.70Mbps/err0；B→A 527,608 帧/618.76Mbps/err57 | host20 rx 1,194,960,718B；host14 rx 737,980,824B | m3lan0 rx 828,684P/tx 511,800P；m3lan1 rx 511,773P/tx 828,707P | +29,964 | 92.59 / — / — |
| if20→if27 10s | 847,275 帧 / 948.92 Mbps / err680 | host27 dstRx 845,917（99.8%） | m3lan1 rx 845,916P；m3sfp0 tx 845,958P/1,219,809,948B | +39,654 | 94.89 / — / — |
| if27→if20 10s | 1,012,702 帧 / 1134.23 Mbps / err0 | dstRx 858,280（受 if20 1G） | m3sfp0 rx 1,008,580P/1,454,357,377B；m3lan1 tx 1,008,592P/1,454,357,549B | +39,740 | 94.33 / — / — |

结论：`arl_learn=0` 时流量走 CPU bridge、双向与 SFP 均通；吞吐接近线速（10G SFP→1G LAN、1G LAN→10G SFP 等），性能/CPU 行为与默认 HW 直转形成清晰对照；满足回退判据（板计数器/IRQ 增长、idle 明显下降）。

## 7. (f) 稳定性、零 eMMC、HA 与收尾

- **默认 p222**：两次 postcheck（`p222-postcheck-*`、`p222-run-p222-part1.txt`）`Oops|BUG` 计数 0；仅 boot 期 WiFi `dhd` WARNING/Call trace 与 PHY port4 轮询；无 lockdep/panic；`/dev/mmcblk*` 不存在、cmdline 无 mmcblk。
- **回退 p222c0b**：postcheck `Oops/BUG` 0（`p222-c0b-postcheck-run.out` 中只有 WiFi dhd WARN + PHY port4 轮询）；IRQ36=306,836；`m3lan0 rx 5,934,755,527B/4,116,025P`、`m3lan1 tx 7,553,076,060B/5,239,060P`；`m2_reason full total=7,580,774`（arl_learn=0 下 `unknown_sa=6,571,600` 累积，符合 CPU 全量路径）；无 M3 Oops、无 panic。
- **HA off**：默认 p222 多次断电 entity/siblings off、板 `ping FAIL`，metering 曾 W=12 mA=50（`p222-p222final.txt`、`p222-p222c0.txt`、`p222-p222s.txt`）；回退 p222c0b `W=0 mA=0 V=237`（`p222-c0b-haoff-run.out`）。HA 电表在部分轮次熄屏后 W/mA 未立即归零，需按现场计量窗口解读。
- **宿主机恢复**：if12/14/20/27 MAC、IP、路由恢复基线（if20 有基线 192.168.1.77/32 路由）；测试用静态邻居/路由已删；残留 Unreachable 邻居 .222–.234 为 Windows 缓存项（Remove-NetNeighbor 对其不立即清理），无永久的测试路由/静态邻居。pktmon 会话结束。
- **未覆盖/限制**：
  1. 默认 p222 的双向 B→A 完整 15s 与 MC/BC/未知 DA 默认路径未重测（脚本中止/旧脚本 bug）。
  2. WiFi 仅验证 hostapd 3 进程与 wl0/1/2 在 br-lan；未做客户端关联/吞吐。
  3. DHCP、静态 FDB pin、`arl_fdb_sync=0`、`arl_bridge_sync=0`、`bridge_lan_only=1` 等单变量未逐一测试。
  4. SFP 默认 boot 需要人工 up+入桥；未自动配置。
  5. 板端无 `bridge` 命令，FDB 对照仅用 `brctl showmacs`。
  6. 老化后 clean re-learn、板→host if14/12/27 初始 ping 失败原因待复测。

## 8. 复现/日志索引

- 默认 p222：`port/owrt-test/logs/board-p222.log`、`p222-run-p222-part1.txt`（完整 JSON：bootcheck/fdb_compare/management/pairs/mc_bc/unknown/station_move/postcheck）、`p222-pairs-result.txt`、`p222-bootcheck-*`、`p222-postcheck-*`、`p222-move*`、`p222-aging*`、`p222-fdb-arl-arl.txt`、`p222-p222final.txt`。
- SFP 专项：`board-p222s.log`、`p222-p222s-*`（boot/br/arl/dev/all/dmesg/skipcount/sfp-udp-result/sfp20-27-pair-result）、`p222-sfp27-20-result.txt`、`p222-p222s.txt`。
- 回退 p222c0/p222c0b：`board-p222c0*.log`、`p222-p222c0.txt`、`p222-p222c0b.txt`、`p222-c0b-*`、`p222-c0b-summary.txt`、`p222-c0b-postcheck-run.out`、`p222-c0b-haoff-run.out`、`p222-p222c0b.txt`。
- 测试脚本：`port/owrt-test/p222_round.py`、`p222_udp.ps1`、`p222_move.ps1`、`p222_fallback*`、`p222_c0b_run.py`、`p222_pairs.sh`；计划 [M8-hwaccel-p222-board-test-plan.md](M8-hwaccel-p222-board-test-plan.md)。
- 历史/实现： [M8-hwaccel-C-results.md](M8-hwaccel-C-results.md)、[M8-hwaccel-p206-results.md](M8-hwaccel-p206-results.md)、[M8-hwaccel-recon-oss-refs.md](M8-hwaccel-recon-oss-refs.md)。
