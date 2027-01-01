# M8 路线 C：p224 / p224s / p224l 板测结果（L2 ARL 硬件转发产品化 + SFP + 回退）

- 日期：2027-01-01（19:23–20:22，Asia/Shanghai）
- 执行：board-b1（板锁独占）；串口 `/mnt/c/temp/serial.log`；HA 实体 `switch.giot_cn_1186852363_v8icm_on_p_2_1`
- 构建：dp3b；`port/owrt-test/p224_build.py`（基 `k618p223.elf` + p224 ko；p224l/p224s 仅 repack）
- 计划：[M8-hwaccel-p224-board-test-plan.md](M8-hwaccel-p224-board-test-plan.md)；设计/判据：[M8-hwaccel-C-results.md](M8-hwaccel-C-results.md) §8–§10；索引：[M8-b1-results.md](M8-b1-results.md) §8.26

## 0. 结论摘要（TL;DR）

1. **p224l（`bridge_lan_only=0`，产品默认候选）LAN 硬件 L2 直转通过**：if12↔if20、if14↔if20、if14↔if12 及双向流均走硬件 ARL；if14↔if20 单向 952.35 Mbps、host 接收 100%，板 netdev 测试帧增量≈0、IRQ36 仅 +14、CPU idle 99.94%；对比 p224 严格模式同一对（CPU 旁路）935.34 Mbps、idle 93.5%、IRQ36 +46,635，双向时 host 接收掉到 6–8%。产品默认 `lan_only=0` 使 WAN-RJ45 port0/vport1（if14）真正加入硬件桥。
2. **p224 严格模式（`lan_only=1`）会剔除 vport1**，if14↔if20 必然走 CPU；且 Linux 桥仍把 `m3lan0`（vport1）当成员，导致 `bridge_fdb: skip add nonmember vport=1` / `ARL add tag=fdb` **FDB 事件风暴**（p224 日志出现 477 次 ARL add、77 次 skip nonmember；p224l 为 25/0），持续刷新 ARL，是 p224 aging 480 s 未删表的主因，也刷满 128KB dmesg。
3. **SFP（`m3sfp0`/vport0）在 p224 默认（`lan_only=1, sfp_bridge_hash=0`）失败**（host27→host20、host20→host27 均 0 接收、m3sfp0 rx/tx 测试帧增量 0）；**p224s（`lan_only=1, sfp_bridge_hash=1, sfp_arl_en=1`）与 p224l（`lan_only=0, flags=0`）SFP 均可通，但两方向都经 CPU 桥**：8 s 流 IRQ36 约 +27k，CPU idle 88–90%（对比 LAN 硬件 99.9%+）。SFP 失败与 `lan_only`/SFP flags 存在交互，需单旋钮 A/B 与 `m2_reason[58]` 复核（见 §6）。
4. **p224l 的 ARL/FDB/move/未知 DA/BC/MC/mgmt 回归通过**：FDB sync_ok=True，station move（if20↔if27）`move_rc=0`、ARL 学到 A7 vport2、A6 迁移到 vport5、`restore_rc=0/restore_verified=True`；未知 DA 2 帧 → `unk_da+2`、随后 known 5 帧 if12→if20 全收；BC/MC 4 组均对端可达；host→board、board→host（if14/20/12/27）及 SSH 均通。
5. **安全/稳定性**：三组均 `uname 6.18.69`、cmdline `root=` 无 mmcblk、无 `/dev/mmcblk*`、0 M3 Oops/BUG/panic、零 eMMC；HA off 均 **W=0**（p224 V=234；p224s V=236；p224l V=237），板 ping FAIL；HA 12 s 断电规则与串口窗口流程保持。

## 1. 镜像与 overlay

| TAG | ELF md5 | overlay 关键参数 | DTB md5 |
|---|---|---|---|
| p224（严格测试模式） | `7a0efe6bff879077e9b6e90b978640e5` | `bridge_lan_only=1, arl_learn=1, arl_age_sec=300, fdb_sync=1, sfp_bridge_hash=0, sfp_arl_en=0, bc_mc_to_cpu=1` | `3e9ecab17c3cfdecfec12f151f0342bc` |
| p224s（+SFP ARL 测试） | `6819bca941cadb64ced82f86e67f6278` | 同 p224 + `sfp_bridge_hash=1, sfp_arl_en=1` | 同上 |
| p224l（**产品默认**） | `90c124f6045d2ad080fe5115baf77bd3` | 同 p224 仅 `bridge_lan_only=0`（同一 p224 ko） | 同上 |

- p224l 与 p224 复用同一 ko，启动 marker / version 仍打印 `m3-2027-01-01-p224` / `lan_only` 以实际 overlay 为准；三组冷启均确认 loaded 行（p224 boot 16.7 s；p224s 17.2 s；p224l 17.7 s）。
- 构建与 sha 详见 `port/owrt-test/p224-build.txt`、`p224l-build.txt`；overlay 目录 `port/owrt-test/p224_overlay`、`p224s_overlay`、`p224l_overlay`。

## 2. 测试环境与方法

- 宿主机 NIC：if14 192.168.1.171（`00-E0-4C-68-0D-D4`，连 port0/vport1，测试中充当 WAN-RJ45 LAN 口）；if20 192.168.1.100 + 192.168.2.106（`00-E0-1A-5C-24-A6`，port1/vport2）；if12 192.168.1.104（`00-E0-4C-68-00-20`，port4/vport5）；if27 192.168.1.101（`00-16-31-F0-79-8D`，SFP/vport0）；板 br-lan 192.168.1.77，MAC 20:78:52:c9:7d:3c。
- 冷启：每轮 HA off 12 s → on → CFE `set_port 1` → `ldt` p224 DTB → `r` p224 ELF（p125_boot.py，`TAG=p224/p224s/p224l IFINDEX=20 SET_PORT=1`），不写 eMMC、不 rmmod。
- 流：`port/owrt-test/p222_udp.ps1`（UDP 1400 B，15 s 单向/双向；p224s/l SFP 为 8 s），宿主机发送侧绑定源 IP；前/后板 `/proc/net/dev`、`/proc/stat`、`/proc/interrupts`、`bbh_cnt`、`m2_fc`、`arl_dump`、`m1_bridge`，宿主机 `Get-NetAdapterStatistics`。SFP 轮由 p224_round 的 `sfp_setup` 执行 `ip link set m3sfp0 up` + `brctl addif br-lan m3sfp0`（仅测试脚本动作，不改板子配置/驱动）。
- 每轮日志：`port/owrt-test/logs/{board-p224,p224s,p224l.log,p224-run-*.txt,p224-*}`；pktmon ETL/TXT 在 `C:\temp\m8-e3\`。

## 3. 三组性能总表

| 变体 | 流量对 | 发送/接收 | Mbps | host dst 接收 | CPU idle | IRQ36 Δ/样本 | 板 netdev 测试帧 | 路径结论 |
|---|---|---|---|---|---|---|---|---|
| p224 (lan_only=1) | if14→if20 | 1,002,147 帧 / err0 | 935.34 | — | 93.50%（softirq 3.61） | +46,635 | m3lan0 rx 288k 量级 | **CPU** |
| p224 | if12→if20 | 1,060,360 帧 | 989.67 | host20 rx 987,335（93.1%，1G 限） | 100.0% | +5 | ≈0 | 硬件 |
| p224 | if20→if12 | 647,936 帧 / err33 | 604.74 | host12 rx 647,940（100%） | 100.0% | +3 | ≈0 | 硬件 |
| p224 | if12↔if20 双向 | 1,499,657 / 1,249,322（err237） | 839.81 / 699.62 | host20 rx 1,473,774；host12 rx 1,249,338 | 99.95% | +16 | ≈0 | 硬件 |
| p224 | if14↔if20 双向 | 1,573,536 / 1,468,325（err270） | 881.18 / 822.26 | **host20 rxUni 123,423（8.4%）；host14 rx 97,514（6.2%）** | 94.16% | +3,587 | CPU 桥 | **CPU 拥塞** |
| p224l (lan_only=0) | if12→if20 | 1,099,997 帧 / err0 | 1026.66 | host20 rx 976,576（88.8%，1G 出口限） | 99.97% | +18 | ≈0 | 硬件 |
| p224l | if20→if12 | 768,687 帧 / err169 | 717.44 | host12 rx 768,691（100%） | 99.97% | +9 | ≈0 | 硬件 |
| p224l | if12↔if20 双向 | 1,612,196 / 1,175,716（err466） | 902.83 / 658.40 | host20 rx 1,433,976；host12 rx 1,175,732 | 99.98% | +36 | ≈0 | 硬件 |
| p224l | **if14→if20** | 1,020,378 帧 / err0 | **952.35** | host20 rx 1,020,382（100%） | **99.94%** | **+14** | m3lan0 rx 1,226 B/13 p（背景） | **硬件（vport1 纳入）** |
| p224l | if14↔if20 双向 | 1,690,245 / 1,187,695（err362） | 946.54 / 665.11 | host20 rx 1,690,254；host14 rx 1,187,714（≈100%） | 100.0% | +22 | ≈0 | **硬件** |
| p224s | SFP 27→20（8 s） | 763,145 帧 / err0 | 1068.40 | host20 rx 681,200（89.3%，1G 限） | 89.16%（soft 2.55/sys 8.28） | +27,712 | m3sfp0 rx 763,149；m3lan1 tx 763,170 | **CPU 桥** |
| p224s | SFP 20→27（8 s） | 678,329 帧 / err412 | 949.66 | host27 rx 678,329（100%） | 88.22% | +27,682 | m3lan1 rx 678,329；m3sfp0 tx 678,350 | **CPU 桥** |
| p224l | SFP 27→20（8 s） | 711,876 帧 / err0 | 996.63 | host20 rx 655,931（92.1%，1G 限） | 90.46% | +27,470 | m3sfp0 rx 711,887；m3lan1 tx 711,901 | **CPU 桥** |
| p224l | SFP 20→27（8 s） | 675,415 帧 / err0 | 945.58 | host27 rx 675,426（100%） | 89.25% | +27,273 | m3lan1 rx 675,415；m3sfp0 tx 675,451 | **CPU 桥** |
| p224 | SFP 27→20 / 20→27 | 27→20: 799,725；20→27: 678,826 | — | **0 / 0** | — | — | m3sfp0 rx Δ=0；tx Δ=1,113（背景） | **失败** |

说明：`err0/err33/err362` 为 Windows PS `Send()` 的发送侧错误（WSAENOBUFFER/缓冲），非板丢包；实际接收的丢包发生在 5G/10G→1G 汇聚口（host20 接收 89–93%）或 CPU 桥过载（p224 if14↔if20 双向 host 仅 6–8%）。

### 3.1 管理面（mgmt）

- p224 / p224l：host→board ping（.1.77，if12/if14/if20/if27 四源）全通，板→host 192.168.1.100/101/104/171 全通，SSH 192.168.1.77:22 OPEN；br-lan 地址 .77/24。
- p224s：mgmt 同上全通；板→192.168.1.104 首次应答 1028 ms（WiFi/背景抖动，无丢包）。
- p224 默认/严格模式 SFP 后板 ARP `.100` 为 `00:e0:1a:5c:24:a6` flags 0x0（因 SFP 路径未通/无回包），p224l/p224s SFP ARP 正常 flags 0x2。
- 未覆盖：DHCP 客户端/S=打流**期间**的 SSH/DHCP 测试；WiFi STA 负载（仅确认 wl0/wl1/wl2 在 br-lan 且 hostapd/日志正常）。

## 4. ARL / FDB / station move / aging / BC-MC / 未知 DA

### 4.1 FDB 与 ARL 同步

- p224 / p224s：`fdb.sync_ok=True`、`mismatches=[]`；ARL learned 3 项（if12→vport5、if14→vport1、if20→vport2、if27→vport0 中 p224 无 if27；p224 默认 learn has_if `{12:True,14:False,20:True,27:True}`，p224s 同）。p224 严格模式 excluded vport1（if14）符合 lan_only=1。
- p224l：`fdb.sync_ok=True`、`mismatches=[]`、`learn has_if {12/14/20/27:True}`；br-lan 成员 m3lan0/1/4/m3sfp0 + wl0/wl1/wl2（7 端口），ARL 4 项与 `brctl showmacs` 一致。
- 注意板端无 `bridge` 命令（`bridge fdb show` 返回 not found），只能以 `brctl showmacs` 对照；`fdb_sync` 的 Linux→ARL 方向已验证，反向（ARL→FDB）没有直接表项对比。

### 4.2 Station move（host MAC 互换）

- p224l：`host_macs_mid` if20=00-E0-1A-5C-24-A7、if12=00-E0-1A-5C-24-A6；ARL mid valid=5（A7 vport2、A6 vport5）；`move_rc=0`、`restore_rc=0`、`restore_verified=True`；日志 `arl_learn: moved total=1 A6 old_vport=2 new_vport=5 idx=696`、`bridge_fdb del/add rc=0`；最终 host MAC/IP 恢复一致。
- p224 严格模式首轮：`move_rc=0`、`restore_rc=0`、`restore_verified=True`，但 mid ARL valid=3，A7 未被捕获（A6→v5 有记录）；mid 时 dmesg 已被 344–345 s 的 `ARL add tag=fdb`/`bridge_fdb` 风暴刷满，无法看到 A7 迁移细节；视为 p224 严格模式+旧脚本的中间态数据，p224l 已补全证明。
- `p222_move.ps1` 早期版本在恢复 MAC 时有 `$b/$B` 大小写变量冲突（System.Collections.Hashtable→Int32 转换失败），p224 轮已将脚本修复为 `AIdx/BIdx`（p224l 验证 restore_ok）。

### 4.3 Aging（仅 p224 默认跑了 480 s）

- p224 默认 `arl_age_sec=300`，480 s 静默期 4 个 tick（120/151/183/216/249/282/315/… s）均 `kept=3, removed=0`（p224 aging 最终 `ticks kept=12 removed=0`），target `00:e0:1a:5c:24:a6` 始终在 ARL/brctl 中，`removed_seen=False`。
- 原因判断：p224 严格模式存在持续 `bridge_fdb` 非成员事件（`skip add nonmember vport=1`）及 `ARL add tag=fdb` 刷新（477 次/77 次），且 WiFi/背景学习不断刷新 age；**不是“aging 机制失效”的干净结论**——p222 默认曾观测 `arl_age: removed tick=2`（见 p222 报告），但 p224 轮未出现删除。p224l（产品默认）本轮未跑 aging（时间原因），需单独干净环境复测。
- p224s 未跑 aging。

### 4.4 BC / MC（p224l，修正测量后）

- 四组（if12 发广播/组播各 10 帧；if20 发广播/组播各 10 帧，1400 B）：
  - broadcast-12：对端 host20/14/27 RxBC 均 +10；板 m3lan4 rxP +15、br-lan rxP +44，IRQ36 Δ+30；ARL `unk_da+10`、`bc+14`、`mc+20`（含背景）。
  - multicast-12：host27 RxMC +10、host20 RxMC +4（背景）；板 m3lan4 rxP +10、br-lan rxP +17，IRQ36 Δ+17；ARL `mc+10`。
  - broadcast-20：host12/14/27 RxBC 均 +10；板 m3lan1 rxP +10，IRQ36 Δ+16；ARL `bc+10`。
  - multicast-20：host27 RxMC +23、host20 RxMC +15、host14 RxMC +13；板 m3lan1 rxP +10，IRQ36 Δ+19；ARL `mc+10`。
- 结论：BC/MC 在 p224l 正常泛洪/送达各端口并触发 CPU 一次处理（IRQ36 Δ16–30/10 帧），未见 p222c0 CPU 模式下每 10 帧固定 +10 netdev 收包的 CPU 转发链；与硬件泛洪一致。`m2_reason` 计数含背景扫描（r3/r4/r17 等），未单独清零，需精确归因时可加专用计数。
- p224 默认（严格模式）首测 mc_bc 的 host/dev/ARL 字段全部为 0，是旧测量脚本坐标系/接口统计读取问题，无有效驱动结论；p224 轮未重测。p224s 未跑 MC/BC。

### 4.5 未知 DA / 已知 DA（p224l）

- `unknown`：if12 发 2 帧到未学 MAC `02:00:00:00:00:99`（dst IP 192.168.1.229，源 if12），板 `arl unk_da` 406→408（**+2**）、ARL learned 不变、`bytes_trapped`/IRQ36 +33（含背景）；随后 `known`：if12 发 5 帧到 `00-E0-1A-5C-24-A6`（if20 MAC），host20 `RxUniPkts +5`、板 m3lan0 rx 0（首帧之前已学）、硬件直接转发。
- 结论：未知 DA 首包上 CPU（unk_da+2，ARL 不学习未知目的 MAC），后续已知 DA 直转，符合预期。p224 默认严格模式的 `unknown` 首测数据全 0（旧脚本），未重测；p224s 未跑 unknown。
- 已知 DA 反向负载 p224l 在 perf pairs 验证：if14↔if20 双向 100%；if12↔if20、if14↔if12 也通过。

## 5. SFP（m3sfp0 / vport0）

- 三组均通过 `sfp_setup` 手动 `ip link set m3sfp0 up` + `brctl addif br-lan m3sfp0`；p224s/p224l `sfp_setup ok=True`（link up、carrier=1、入桥、brport state forwarding、br-lan 成员含 m3sfp0）。p224 默认 `ok=False` 仅因脚本 `ok_master` 用 `cat /sys/class/net/m3sfp0/master` 读目录报错（p224l 已改 `readlink`），实际 `brctl show` 已含 m3sfp0、bridge hash `members=0x25`/`iso=0x24/0/0x21/0/0/0x5`，SFP 测试有效。
- 桥成员同步：
  - p224 默认（初始）+SFP：members `0x25`（bit0=vport0、bit2=vport2、bit5=vport5；不含 vport1），iso `[0x24,0,0x21,0,0,0x5]`（`iso[k]=members & ~(1<<k)`，vport0 入桥后排除自身 0x24）。
  - p224s：同 p224 默认（SFP flags 只影响 sfp hash/vport0 ARL，不改 members）。
  - p224l（lan_only=0，SFP 入桥）：members `0x27`（加 vport1/port0），iso `[0x26,0x25,0x23,0,0,0x7]`；C-results §9.6 文中的 `iso[2]=0x25, iso[5]=0x25` 与按位公式不符，实测 `0x23/0x7` 正确。
- 结果：
  - **p224 默认 SFP 失败**：`host ping board` 27→77 丢 66%（首包可达后不通）、板→host if27/if20 均 100% loss；SFP 对 host 统计 27→20 发送 799,725 包但 host20 接收 0，20→27 发送 678,826 包 host27 接收 0；m3sfp0 rx 测试增量 0、tx 仅背景；ARL 有 if27（vport0，00:16:31:f0:79:8d）项。
  - **p224s（lan_only=1 + sfp_bridge_hash=1 + sfp_arl_en=1）通**：mgmt 全通；27→20 host20 rx 681,200/982,289,804 B（89.3%，1G 限）、m3sfp0 rx 763,149P/1,100,460,262 B、m3lan1 tx 763,170；20→27 host27 rx 678,329（100%）；CPU idle 88.2–89.2%，IRQ36 Δ27.7k/8 s；走 CPU。
  - **p224l（lan_only=0 + flags=0）通**：27→20 host20 rx 655,931（92.1%）、m3sfp0 rx 711,887；20→27 host27 rx 675,426（100%）；CPU idle 89.3–90.5%，IRQ36 Δ27.3k/8 s；走 CPU。
- 结论：SFP vport0 即便在 p224s 的 sfp_bridge_hash/sfp_arl_en 下仍是 **CPU 默认流/trap 路径（vport0 非 M1 LAN DS bridge 成员）**，与 [C-results §10](M8-hwaccel-C-results.md) 的静态分析一致；p224 默认失败说明 `lan_only=1` 或 sfp flags 组合影响 SFP 入桥/默认流，需补单旋钮（见 §6）。10G SFP 经 CPU 桥不可产品化（8 s 流即把 idle 拉到 ~89%、IRQ+27k）。

## 6. 关键发现与产品意见

### 6.1 产品默认必须是 `bridge_lan_only=0`（p224l）

- p224l 满足用户/lead 要求：WAN-RJ45 port0/vport1（if14）真正成为硬件桥成员，与 if12/if20 之间的跨口流量硬件直转（99.94–100% idle、IRQ 仅 +14~+36/15 s、host 接收≈100%），双向 1G 不再 CPU 崩塌。
- p224 严格模式（lan_only=1）下 if14↔if20 CPU 单向 935 Mbps、idle 93.5%、IRQ+46k；双向 host 接收崩到 6–8%，与产品目标矛盾。严格模式仍有价值（WAN 隔离），但需修 FDB 非成员风暴：
  - 现象：Linux 桥仍把 `m3lan0` 列在 br-lan，ARL bridge members 却排除 vport1；桥 FDB 事件被驱动反复 `skip add nonmember vport=1` / `bridge_fdb del` / `ARL add modify`。p224 日志 477 次 ARL add/77 次 skip nonmember（p224l 25/0）。
  - 影响：dmesg 128KB 环被刷满（淹没 boot marker/诊断）；aging 条目不断刷新无法过期；CPU 忙。
  - 建议：严格模式下不要保持 m3lan0 加入 br-lan（独立 WAN netdev），或驱动对非成员 vport 事件去重/限速与不刷新 ARL；若严格模式不作为产品默认，至少加降噪开关。

### 6.2 SFP 与 `bridge_lan_only`/SFP flags 的交互（与 C-results §10 的差异）

- C-results §10 预期“p224 默认 `sfp_bridge_hash=0` 仅让 SFP 走 CPU/default-flow，不影响入桥转发”，但实测 p224 默认（lan_only=1, flags=0）SFP RX=0；p224s（lan_only=1, flags=1）和 p224l（lan_only=0, flags=0）均通（CPU）。
- 两个可能的单变量交点未测：**lan_only=0 + sfp flags=1**。建议 dp3b 构建一个 overlay 变体（或运行时参数）验证：
  1. SFP 通/不通是否由 `bridge_lan_only` 控制（p224l 通说明 lan_only=0 已足够）；
  2. 或由 `sfp_bridge_hash`/`sfp_arl_en` 控制（p224s 通）；
  3. 在 p224 默认失败时读 `m2_fc` 全 64 reason（尤其 `m2_reason[58]`）确认 vport0 默认流 trap 是否触发；
  4. 若目标是让 SFP 走硬件 ARL，需另立项（US 侧硬件转发或换 LAN vport DS 路径），**当前 C 路线只应承诺 SFP 经 CPU 桥可通**。
- 注意 p224 默认 `sfp_setup` 的 `ok_master` 失败是脚本问题（已修）；重跑 p224 默认 SFP 时可用 `readlink` 重测确认不是空配置。

### 6.3 FDB/ARL aging 与旧 p222 结论

- p224 轮 aging 未删（480 s，kept=3/removed=0）与 p222 默认曾出现 `arl_age removed` 不一致；差异可能为：p224 的严格模式 FDB 事件风暴/背景持续学习、p222 默认无 watchdog 或额外配置。需在 p224l 安静环境重测 aging（拒绝 if12/14/20/27 背景与 hostapd 流量，仅留 target MAC 后等 330 s），并检查 `arl_age_sec` 生效值。
- p224l FDB 与 ARL 同步 `sync_ok=True`、move 通过；p224s 未测 move/aging；p224 默认旧 mcbc/unknown 需重测（脚本已修）。

## 7. 稳定性、安全与收尾

- 三组：`uname 6.18.69`；cmdline `root= rootwait`，无 mmcblk；`/dev/mmcblk*` 不存在；`lsmod` xrdp_m3_probe 在；0 M3 Oops/BUG/panic（dmesg 中 WiFi `dhd`/`dev_addr_check` WARN 为已知 boot 背景）；无 lockdep。
- postcheck IRQ36：p224 51,050；p224s 56,312；p224l 57,321；uptime 分别 ~23/5/14 min。
- HA off 12 s 后均 entity/siblings off、板 ping FAIL：**W=0**（p224 V=234 W=0 mA=0；p224s V=236 W=0；p224l V=237 W=0）；板串口/网口活动停止；零 eMMC。
- p224/p224s 的 postcheck `marker` 命令输出为空（dmesg 环被背景/风暴覆盖导致 grep 命中窗口变化），但 `hygiene.marker_present=True`；p224l 直接打印 marker 行。三组 boot hygiene `clean=True`（p224 skip=1，p224s/l skip=1；post skip=1/2），skip 是每 MAC 首包 1 次日志，属设计行为，不是风暴；p224 默认风暴表现为 `ARL add`/`skip nonmember` 数百次（见 §6.1）。
- host 测试后：MAC/IP 恢复基线、临时路由/邻居由脚本清理；残留 192.168.1.222–.234 `Unreachable`（零 MAC，ActiveStore 不可 Remove-NetNeighbor，无害）；if12 因板断电 Disconnected 属正常。

## 8. 未覆盖/下一步

1. **p224l 单点补测**：aging 300 s 干净复测；BC/MC 与未知 DA 在 p224l 已测，但 p224/p224s 未重测（可选）；确认 p224l `sfp` 下 host20/27 TCP/SSH/iperf3 真实吞吐（当前只 UDP 单流+ICMP）。
2. **SFP 单旋钮 A/B**：p224 默认（lan_only=1,flags=0）失败 vs p224s（1,1）通 vs p224l（0,0）通；建议补 p224ls（lan_only=0, flags=1）与 p224 默认 m2_reason[58]/m2_fc 全量 reason，定论是 lan_only 还是 sfp flags 决定 SFP 入桥/默认流；不要在 vport0 上继续堆 ARL/iso 作为硬件直转方案。
3. **严格模式 FDB 风暴修复**：若保留 `bridge_lan_only=1` 模式，限制非成员 FDB 日志并禁止其刷新 ARL（或严格模式不把 m3lan0 放 br-lan）。
4. **`bridge fdb show` 对照**：板端无 `bridge` 工具；建议构建/安装 `bridge`（iproute2）或用自写 helper 导出 bridge FDB（netlink/`brctl showmacs` 已可用，但异步 aging 字段缺失）。
5. **WiFi/SFP 背景流量**：p224l 测试期间 WiFi 背景使 r58/other 持续累计，aging/未知 DA 精确计数建议停 WiFi 或专用 filter；WiFi STA 吞吐未测。
6. **产品默认决策**：按本轮数据建议产品默认 `p224l` 配置（`bridge_lan_only=0`）；SFP 产品化需单独解决 CPU 路径性能，不阻塞 LAN L2 硬件转发交付。

## 9. 文件索引

- 构建：`port/owrt-test/p224_build.py`、`p224-build.txt`、`p224l-build.txt`、`p224_overlay/`、`p224s_overlay/`、`p224l_overlay/`
- 脚本：`port/owrt-test/p224_round.py`、`p222_udp.ps1`、`p222_move.ps1`
- 报告：本文件；设计/判据 [M8-hwaccel-C-results.md](M8-hwaccel-C-results.md) §8–§10；计划 [M8-hwaccel-p224-board-test-plan.md](M8-hwaccel-p224-board-test-plan.md)；索引 [M8-b1-results.md](M8-b1-results.md) §8.26
- 日志：`port/owrt-test/logs/p224-run-p224.txt`、`p224-run-p224s.txt`、`p224-run-p224l.txt`、`board-p224.log`、`board-p224s.log`、`board-p224l.log`、`p224-*`、pktmon `C:\temp\m8-e3\`。

## 10. 复现命令

```bash
# 冷启（每次 HA off 12s → on → CFE；TAG 对应镜像已在 /mnt/c/tftproot）
TAG=p224  IFINDEX=20 SET_PORT=1 python3 port/owrt-test/p125_boot.py   # 同 p224s/p224l
# 测试（各轮执行前确认 p224_round preflight、零 eMMC、HA 状态）
python3 port/owrt-test/p224_round.py p224  --phases boot,mgmt,perf,mcbc,unknown,move,aging,fdb,sfp,postcheck,haoff
python3 port/owrt-test/p224_round.py p224s --phases boot,mgmt,sfp,fdb,postcheck,haoff
python3 port/owrt-test/p224_round.py p224l --phases boot,mgmt,perf,mcbc,unknown,move,fdb,sfp,postcheck,haoff
```
