# M8 路线 C（p224）板测计划与脚本说明

状态：**p224/p224s 已到（19:11，md5 已核对），开始执行**。2027-01-01 19:15 发现实际 `p224_overlay` 显式 `bridge_lan_only=1`（C-results §9 确认：源码默认 0，产品 overlay 固定 1 以排除 WAN vport1），与 lead m09921 的「bridge_lan_only=0/members=0x27」不同；lead 19:17 裁决：**先按当前 p224（lan_only=1）开测**，同时 dp3b 极速 repack 仅 overlay 不同的 `k618p224l.elf`（`bridge_lan_only=0`，同 p224 ko）到 tftproot，随后追加 A/B。顺序：p224（lan_only=1）→ p224s（SFP A/B）→ k618p224l（lan_only=0，等 dp3b 放到 tftproot）。`k618p222b` fallback 已落盘（md5 `dffa55c46f881ec70bc1a9b2d583f151`）。`p222c0b` 结果见 `M8-hwaccel-p222-results.md §5`。**未启动板子（p222 已 HA off）、未改板子配置、未动 HA**。

## 0. 目标与范围

验证 dp3b 的 **p224（路线 C：L2 ARL 硬件转发产品化）**：
- (a) 默认参数冷启，`br-lan` 内多口双向打流；**p224（lan_only=1）**：硬件直转主测 LAN 口对 **if12↔if20**（vport5↔vport2），if14↔if20（WAN vport1）预期走 CPU 记录对照；**p224l（lan_only=0）**：if14↔if20 应恢复硬件直转。断言 netdev `rx_packets`、IRQ36、softirq、CPU idle；
- (b) `brctl showmacs`/`bridge fdb show` 与驱动 `arl_dump` 对照、station move、老化 300s（实际窗口 480s）后重学；
- (c) 未知 DA 首帧上 CPU 并泛洪、后续硬件直转、BC/MC、跑流时 ARP/ICMP/SSH 正常；
- (d) `arl_learn=0` 回退 CPU 桥（`k618p222b.elf` 或 p224 fallback overlay）；
- (e) SFP（`m3sfp0`/vport0，if27）与 WiFi（wl0/wl2 在 `br-lan`）回归；
- (f) 0 Oops、HA off 记 W/mA/V 与板 ping FAIL、零 eMMC、不 rmmod/不杀 TFTP/relay、不改板子配置。

依据：`docs/plans/M8-hwaccel-p222-board-test-plan.md`、`M8-hwaccel-p222-results.md`、`M8-hwaccel-recon-oss-refs.md` §3.4/§4；对照基线 p222 默认（L2 直转 824–927 Mbps、idle 99.94–100%、IRQ+2..6）与 p222c0b/`p206c0`（CPU 桥 838–972 Mbps、idle 86–93%、IRQ/softirq 随数据增长）。

## 1. 当前宿主机/接线事实（延续 p222c0b）

| 宿主机 NIC | MAC | IP（IPv4） | 说明 |
|---|---|---|---|
| if12 | 00-E0-4C-68-00-20 | 192.168.1.104/24 | 5G port4 / vport5（ARL） |
| if14 | 00-E0-4C-68-0D-D4 | 192.168.1.171/24 | LAN0 port0 / vport1 |
| if20 | 00-E0-1A-5C-24-A6 | 192.168.1.100/24，192.168.2.106/24 | LAN1 port1 / vport2 |
| if27 | 00-16-31-F0-79-8D | 192.168.1.101/24 | SFP us / vport0 |

- 板 `br-lan`：192.168.1.77/24，MAC `20:78:52:c9:7d:3c`；串口 `/mnt/c/temp/serial.log`；HA 实体 `switch.giot_cn_1186852363_v8icm_on_p_2_1`（`hap.py`），断电 12s；TFTP `/mnt/c/tftproot`（Windows TFTP PID 600，勿杀）。
- 宿主基线已核对：四口 Link Up（if12 5G、if14/if20 1G、if27 10G），无 `.77/32` 残留路由；`p222_move.ps1` v2 已部署 `C:\temp\m8-e3\p222_move.ps1`。
- `p222c0b` 发现：`m3sfp0` 在 p222 冷启后默认 DOWN/未入桥；需 `ip link set m3sfp0 up`、`brctl addif br-lan m3sfp0`（或 `ip link set master br-lan`）、等待 `/sys/class/net/m3sfp0/brport/state == 3`（STP forwarding，约 15–20s）才通。加入后预期 ARL：
  - **p224 产品默认（bridge_lan_only=1）**：`members=0x25`（vport1/WAN 剔除），`iso[0]=0x24 iso[1]=0x0 iso[2]=0x21 iso[5]=0x5`；
  - **p224l（lan_only=0）**：`members=0x27`，`iso[0]=0x26 iso[1]=0x25 iso[2]=0x23 iso[5]=0x7`（含 vport1）。
  `p224_round.py` 的 `sfp_setup()` 按 `arl_dump` 的 `lan_only=` 动态推导 expected members/iso 并核实；p224s `sfp_bridge_hash=1 sfp_arl_en=1` 时另查 `sfp_arl_en: vport0 ... rc=0`、`bridge hash add vport=0`。
- p224 可能修 `dmesg` 刷屏/`arl_learn: skip same_vport` 日志等；脚本在 boot/perf/post 记录 dmesg 大小和关键字计数，以实际为准，不把背景 WiFi `dhd` 固件 WARN 误判 M3 Oops（判据：`Oops|BUG:` 计数与 Call Trace 中是否有 `xrdp_m3`/M3 函数）。

## 2. 镜像与启动

- 已落盘 `/mnt/c/tftproot/`（19:11）并核对：
  - `k618p224.elf` md5 `7a0efe6bff879077e9b6e90b978640e5`；`k618p224.dtb` md5 `3e9ecab17c3cfdecfec12f151f0342bc`；内嵌 overlay **`bridge_lan_only=1`**（其余 `arl_learn=1 arl_age_sec=300 bridge_iso_map=0x3f bridge_hash=1 arl_bridge_sync=1 arl_fdb_sync=1 sfp_bridge_hash=0 sfp_arl_en=0 bc_mc_to_cpu=1 ...`）。
  - `k618p224s.elf` md5 `6819bca941cadb64ced82f86e67f6278`；DTB 同上；内嵌 overlay 与 p224 相同仅多 **`sfp_bridge_hash=1 sfp_arl_en=1`**。
  - `k618p224l.elf`：dp3b 极速 repack 中（仅 overlay `bridge_lan_only=0`，同 p224 ko）；抵达后先核对 md5 再跑 A/B。
  - `k618p222b.elf` fallback 18:32：ELF md5 `dffa55c46f881ec70bc1a9b2d583f151`、DTB `3e9ecab17c3cfdecfec12f151f0342bc`（p223 ko + overlay `arl_learn=0 arl_bridge_sync=0 arl_fdb_sync=0 bridge_lan_only=1 sfp_bridge_hash=0 bc_mc_to_cpu=1`）。
- 启动（冷启，HA on 后）：
  ```bash
  TAG=p224 IFINDEX=20 SET_PORT=1 python3 port/owrt-test/p125_boot.py
  # 或
  python3 port/owrt-test/p224_round.py boot --tag p224 --elf k618p224.elf --dtb k618p224.dtb
  ```
- 核对：串口 `uname -r`=6.18.69、cmdline `root=` 无 `mmcblk`；`/etc/modules.d/60-xrdp-m3` overlay 为 p224 参数（含 `arl_learn=1 arl_age_sec=300 bridge_iso_map=0x3f` 等，按实际记录）；`dmesg` 有 `m3-*-p224 loaded`/`p224 loaded`；`m3lan0/1/4/m3sfp0`、`br-lan`、`wl0/wl1/wl2` 就绪；`arl_dump`/`m1_bridge`/`m2_fc` 参数与 reason 基线；`dmesg | wc -c`、skip/poll/WARN 基线。
- 零 eMMC 断言：启动前/后串口与 postcheck 检查 `grep -i mmc /proc/mounts; grep -i mmcblk /proc/cmdline`。

## 3. 测试矩阵与判据

### (a) 默认参数 + 多口双向打流 + CPU/IRQ/netdev 断言（`run --tag p224 --phase default`，boot+mgmt+perf+mcbc+unknown+sfp+fdb+move+aging+postcheck+haoff）

1. **bootcheck**：`p224_round.py` 自动记录 uname/cmdline/overlay/loaded/params/debugfs 列表/links/br/wl/tools/ARL/m1_bridge/m2_fc/IRQ/netdev/oops/mmc/fdb；随后 `sfp_setup`（自动 up/addif/wait forwarding；按 `arl_dump` 的 `lan_only=` 动态检查 `members/iso`，p224 预期 `lan_only=1 members=0x25 iso=0x24/0/0x21/0/0/0x5`，p224l 预期 `lan_only=0 members=0x27 iso=0x26/0x25/0x23/0/0/0x7`；查 master=br-lan、dmesg bridge sync/sfp_arl/sfp_bridge）。
2. **多口单向/双向打流**（每对单向 12s、采样 6s；双向 20s、采样 8s；背景 WiFi 泛洪单列）：
   - **p224 硬件直转主测**：`if12→if20`、`if20→if12`（5G vport5 ↔ LAN1 vport2；两向分别 12s）、`bidir-12-20`（20s）
   - **p224 WAN 排除对照**：`if14→if20`（WAN vport1 → LAN1；预期 CPU，记录 dev/IRQ/idle 增长）、`bidir-14-20`（记录 CPU 行为）
   - `if27↔if20`、`if20↔if27`（SFP vport0 ↔ LAN1；`sfp` phase 8s/5s；p224 与 p224s 各测一次 A/B）
   - **p224l（lan_only=0）**：重点重测 `if14↔if20`（应恢复硬件直转：板 dev/IRQ 0 增量、idle≈100%）+ SFP 默认通/CPU；可根据实际情况只跑 `if14-if20`/`bidir-14-20`/`sfp` 关键路径。
   - 判定提示：p224 下 `if12↔if20` 硬件直转（板 dev/IRQ 0 增量、idle≈99.9%+）；若走 CPU（IRQ/softirq 增、idle ~90%）说明 LAN ARL 直转未生效。p224 下 `if14↔if20` 预期 CPU（参考 p222c0b：909 Mbps/idle 93.3/IRQ+14.4k per sample）；若反而硬件直转则与 lan_only=1 矛盾，需报异常。
3. **发包方式**：Windows 单机多 NIC 的 TCP/HTTP 到另一本地 IP 会被协议栈本地回环，无法真实过板；硬件 L2 主测沿用 `p222_udp.ps1`（1400B UDP、固定 dst MAC、合成目的 IP `192.168.1.222+`、源绑定指定 NIC、自动加/删 /32 路由与静态邻居、全 NIC 统计/pktmon）。若有第二台外部主机/手机可追加 iperf3/HTTP 复测（板端无 iperf3）。
4. **每对采集**：`HWPERF_SEND`（packets/pps/Mbps/errors）、源/目的 NIC 统计增量（rxB/rxP/rxUni/rxBC/rxMC/txB/txP）、pktmon（小流量/未知帧）、板 `/proc/net/dev`（m3lan0/1/4、m3sfp0、br-lan、wl0/wl2 的 rx/tx bytes/pkts）、`/proc/interrupts` 36/39/40/52/53/54、`/proc/stat`、`bbh_cnt`、`m2_fc` reason。
5. **判据**：
   - 功能：pair 测试帧在目标 NIC 统计/pktmon 可见、丢包 0 或背景可解释；1G 口吞吐≥900 Mbps 量级（1400B payload 理论~948 Mbps）；SFP 10G 口记录实测（Windows NIC/发包速率限制，不要求 10G 线速）。
   - 硬件转发证据：默认 p224 测试期间 m3lan/m3sfp0 的 netdev 增量≈0、IRQ36 不随数据增长、softirq≈0、CPU idle 目标≥99%（p222 基线 99.94–100%、IRQ 仅 +2..6）；对照 fallback 应见 netdev/IRQ36/softirq 随数据明显增长、idle 86–93%。
   - 无 Oops/BUG/Call Trace/lockdep；非 M3 WiFi 固件 WARN 单列。
   - 若默认 idle 未达 99% 或 m3lan 计数随测试帧增长，判硬件未生效/部分生效，保留数据并与 fallback 对照。

### (b) FDB/ARL、station move、老化（`fdb`/`move`/`aging`）

1. **FDB/ARL 对照**：`brctl show br-lan`、`brctl showstp br-lan`、`brctl showmacs br-lan`、`bridge fdb show br br-lan`（若有 bridge 工具）、`arl_dump`、`m1_bridge`、`iw dev`。`parse_brctl` 以 `showstp` 的 `port N (ifname)` 或 local MAC 映射到 ifname/vport（m3lan0=1、m3lan1=2、m3lan4=5、m3sfp0=0）；输出 portmap、brctl 条目、ARL 条目、mismatches/sync_ok、dmesg。注意 p222 busybox `brctl show` 是折行接口列表、无端口号，`showmacs` 才是 `port/mac/local/age`。
2. **Station move**：`p222_move.ps1`（v2，独立备份 `p222-move-backup-20-12.txt`，恢复校验后才删备份）将 if20 MAC `00-E0-1A-5C-24-A6` 与 if12 MAC `00-E0-4C-68-00-20` 交换（A=20,B=12；p222 实测 move 成功，从 if12 发 2 帧后 ARL 出现 A6→vport2、A7→vport5，dmesg `get_mac vport mismatch`/`learned`）；脚本 `finally` 恢复并校验 MAC 状态、备份清理、reping、重学。恢复失败必须报告手工命令，不能留改 MAC。
3. **老化 300s**：默认 `arl_age_sec=300`，脚本每 20s 采 ARL/brctl/dmesg 最长 480s，找 `00:e0:1a:5c:24:a7`（p222 move 后有效 MAC）被移除（或 `removed` 计数/valid 下降），随后从 if20 发 2 帧/ping 触发重学；不清 dmesg 以保留 `arl_age` 日志；背景 WiFi 泛洪可能保活部分 MAC，如 480s 无移除则记录背景活跃项与限制，不伪判。p222c0b 实测 `arl_learn: skip same_vport=1,117`、move 后 `moved ... old=4 new=0`、删除/重学均正常，p224 应更干净（`dmesg` 无 skip 刷屏/无 `poll[`）。

### (c) 未知 DA / BC / MC / 管理

1. **未知 DA**：先 `learn_hosts`（4 口各 2 帧到板 IP 学习 SA），`02-00-00-00-00-99` 从未表；从 if14 发 2 帧，记录 ARL `rx(mc/bc/unk_da/unk_sa)` 增量、是否学未知 MAC、dev/IRQ 增量、host 统计、pktmon、dmesg。p222c0b 实测 `rx(mc/bc/unk_da/unk_sa)` 的未知 DA 不进 ARL、`unk_da` 计数是否增加需以 p224 实际为准（p222 首轮 `unk_da=1402` 不随新未知帧变化是未学习/未记录；p224 需确认是否按预期 `unk_da` 增/上 CPU 泛洪）。
2. **后续已知 DA 硬件直转**：`learn_hosts` 后向 if20 MAC 发 5 帧，目标 if20 捕获 5/5，且板 netdev/IRQ 不随数据增长。
3. **BC/MC**：`p222_udp.ps1 -Broadcast -Packets 10`（FF:FF..、192.168.1.255）与 `-Multicast`（01-00-5E-01-01-01、239.1.1.1）：应上 CPU/泛洪、目标 NIC/pktmon 可见、不丢；记录 dev/IRQ/ARL（`mc/bc` 计数）、host 统计。
4. **管理**：板 `ping -c 3` 四宿主 IP；宿主四源 IP `ping -S ... 192.168.1.77`（含 SFP if27）；if20 源 IP TCP 22 连通；ARP 表检查。打流期间管理：可在 pair 运行期间手工从宿主 ping 板（或 p224_round 后续补）；至少记录 management 轮次与 pair 前后管理可达性。DHCP：仅检查 dnsmasq/odhcpd 监听/release（不改宿主静态 IP）。

### (d) 回退 `arl_learn=0`（`--tag p222b --phase fallback`，或 p224 fallback overlay）

1. 回退镜像 **`k618p222b.elf/.dtb` 已在 `/mnt/c/tftproot/`（18:32，md5 `dffa55c46f881ec70bc1a9b2d583f151` / DTB `3e9ecab17c3cfdecfec12f151f0342bc`）**：同 p223 ko，overlay `arl_learn=0 arl_bridge_sync=0 arl_fdb_sync=0 bridge_lan_only=1 sfp_bridge_hash=0 bc_mc_to_cpu=1`；按 lead 指令先冷启 p224/p224s，再冷启 p222b 做 fallback 对照（如需从 p224 base 重新 repack 才用 `p224_fallback_build.py --base-elf /mnt/c/tftproot/k618p224.elf ...`，仅改 overlay，不改 ko）。
2. 跑 `fallback` phases（boot,mgmt,perf,mcbc,unknown,sfp,fdb,postcheck,haoff）：不要求 SFP setup 成功（`expect_sfp_bridge=False`，若 p222b 仍带 SFP 自动则按实际记录）；预期流量仍通（CPU 桥，软件桥），m3lan0/1 的 netdev rx/tx 与 IRQ36、softirq 随测试帧明显增长，CPU idle 下降至 ~86–93%（参照 p222c0b：if14-if20 909 Mbps/idle 93.3/IRQ+14.4k/sample，max idle 93.06、IRQ+56k；bidir 938/828 Mbps、idle 91/soft 4.96、IRQ+47.8k；pair 20-27 950 Mbps）；无 Oops。`bridge_iso_map=0` 在 p206b0 是黑洞、p222c0b 未见修复 → 不作回退项，只在报告注明风险；若 p224 文档明确修复才补测。

### (e) SFP 与 WiFi 回归

- SFP：`p224_round.py run --tag p224 --phase sfp`（或默认流程内 `sfp` phase）：`m3sfp0` up/addif/wait forwarding（~15–20s）、host if27 统计、if20/27 ping 板、板 ping if20/if27、ARP/ARL 学习、27↔20 与 20↔27 raw UDP（8s/5s）、dmesg/hygiene/ARL 后快照；检查无丢/低丢、vport0 ARL 项与动态 members/iso（p224: 0x25 / iso0 0x24 等；p224s 另查 `sfp_arl_en` 与 `bridge hash add vport=0`）；p222c0b 已证此路径可通（27→20 host 1,272,337 pkts、0 丢、idle 99.94、IRQ+23；20→27 860k-1.26M pkts 0 丢）。
- WiFi：bootcheck 输出 `iw dev`/`wifi status`/hostapd；确认 `wl0/wl2`（及 wl1）在 `br-lan`；记录 WiFi 背景流量；若无 STA 手机，明确“仅 AP/桥成员回归，未测 STA 数据面”。p224 若 `br-lan` 默认不收 WiFi（vport 不在 members），记录并作为阻塞/回归失败。
- 回归：br-lan .77 管理、m3lan0/1/4/m3sfp0 注册、hostapd、SSH/TCP22、ICMP；dmesg 无刷屏（以 boot/perf/post dmesg 字节/关键字对比）。

### (f) 收尾与安全

- 0 M3 Oops/BUG/Call Trace/lockdep；记录 `dmesg` 尾、uname/uptime、IRQ、netdev、ARL、m2_fc；`dmesg | wc -c` 和 `arl_learn: skip`/`poll[`/`p224 loaded` 计数。
- 每轮结束 `p224_round.py ha-off --tag p224`（或流程内 `haoff`）：记录 HA status 的 V/W/mA、板 ping FAIL、串口尾部；若 W 不归零如实记录（p222 末轮 W=12 但 mA=50 稳定）。
- 宿主清理：`p222_udp.ps1` 自删临时 .224–.235 路由/邻居；`p222_move.ps1` 恢复 MAC 并删备份；`p224_round.py preflight` 检查异常邻居/路由；如需手动删除残留测试邻居（IP 192.168.1.222–.235）与临时路由（不删基线 if20 `.254/32`），记录清理动作。
- 不写 eMMC、不 rmmod、不杀 TFTP/relay、不改板子配置、不 commit；日志 `port/owrt-test/logs/p224-*`、`board-p224*.log`、pktmon `C:\temp\m8-e3\p224*`；结果写 `docs/plans/M8-hwaccel-p224-results.md` 并在 `M8-b1-results.md` 加 §8.2x 索引。

## 4. 脚本与用法

| 文件 | 用途 |
|---|---|
| `port/owrt-test/p224_round.py` | 主测试编排：`preflight`（仅宿主/镜像/脚本检查，不烧板）、`boot --tag p224 --elf k618p224.elf --dtb k618p224.dtb`（调 p125_boot + HA on）、`run --tag p224 --phase default`（或 `--phases` 子集）、`run --tag p224 --phase sfp`、`run --tag p222b --phase fallback`、`postcheck --tag p224`、`ha-off --tag p224` |
| `port/owrt-test/p222_udp.ps1`（同步 `C:\temp\m8-e3\p222_udp.ps1`） | Windows 发包/统计/pktmon：`-SrcIf/-SrcIp/-DstIf/-DstMac/-DstIp/-DurationSec/-Packets/-Pktmon/-Broadcast/-Multicast/-Tag` |
| `port/owrt-test/p222_move.ps1`（同步 `C:\temp\m8-e3\p222_move.ps1`） | station move：`-Action status/move/restore -A 20 -B 12`；v2 独立备份、恢复校验、冲突拒绝 |
| `port/owrt-test/p222_fallback_build.py`（可选） | 仅 overlay `arl_learn=1→0` repack（保留 ko 字节） |
| `port/owrt-test/p125_boot.py`、`p220_variant.py`、`p218_variant.py`、`hap.py`、`ser_cmd.py` | 既有冷启/HA/串口/解析工具 |

`p224_round.py` 关键 helper（已离线验证解析器）：
- `parse_arl()`：解析 `cfg`（`arl_learn/learned/skip/moved/age_sec/age(ticks/kept/removed)/members/iso/updates/cleared/fdb_pins`、`rx(mc/bc/unk_da/unk_sa/flow)`）与 `ARL[i] ... mac=.. vport=.. static=.. aging=..` 条目；`compact_arl()` 去 raw。
- `parse_brctl()` / `bridge_view()`：以 `brctl showstp br-lan` 的 `port N (ifname)` 优先，回退 local MAC→接口 MAC 映射，输出 portmap 与每个 MAC 的 port/ifname/vport/local；`fdb_test` 记录 `brctl_show/showstp/showmacs`、portmap、brctl_entries、mismatches、sync_ok、m1_bridge。
- `sfp_setup()` / `wait_br_forward()`：up→addif→等 `brport/state==3`（35s 上限）→按 `arl_dump` 的 `lan_only` 动态核 expected members/iso（p224: 0x25 / iso `0x24,0,0x21,0,0,0x5`；p224l: 0x27 / iso `0x26,0x25,0x23,0,0,0x7`）、master=br-lan；记录 `forwarding_ok/wait_s/state/lan_only/expected_iso` 与 `dmesg_sfp`（bridge sync/sfp_arl/bridge hash）。
- `pair_bench()`：后台 `p222_udp.ps1` 单向/双向 + 板端 `counters_cmd` 采样 + 宿主 adapter 统计（rxP 由 uni+bc+mc 求和）+ 板 dev/IRQ 前后 + 结果 json。
- `mc_bc_test()` / `unknown_da_test()` / `station_move_test()` / `aging_test()`：见 §3；未知 DA 目标 `02-00-00-00-00-99`，已知目标 if20 MAC；move A=20/B=12。
- `dmesg_hygiene()`：`dmesg | wc -c`、`arl_learn: skip`/`poll[` 计数、loaded marker、`Oops|BUG:` 计数、head/tail；`clean` 定义为 skip=0 & poll=0，供 p224 干净度判据。
- `preflight()`：检查 ELF/DTB 存在与 md5、脚本同步存在、宿主四口与 IP/路由、HA 状态；**不启动板子**。
- 运行前确认 `k618p224l.elf` 到达（md5 以 dp3b/lead 通知为准）；`sfp_setup` 动态支持 `bridge_lan_only=1/0`。

推荐执行顺序（镜像到达、md5 核对后）：
1. `python3 port/owrt-test/p224_round.py preflight --tag p224 --expect-elf-md5 <md5> --expect-dtb-md5 3e9ecab17c3cfdecfec12f151f0342bc`
2. `TAG=p224 IFINDEX=20 SET_PORT=1 python3 port/owrt-test/p125_boot.py`（或 `p224_round.py boot --tag p224 --elf k618p224.elf --dtb k618p224.dtb`）
3. `python3 port/owrt-test/p224_round.py run --tag p224 --phase default`（默认含 boot/mgmt/perf/mcbc/unknown/sfp/fdb/move/aging/postcheck/haoff；若时间不足可先用 `--phases boot,mgmt,perf,mcbc,unknown,sfp,fdb`，再单独 `move,aging` 与 `postcheck,haoff`）
4. （若提供/构建 fallback）冷启 `p222b`/`p224c0`，`run --tag p222b --phase fallback`
5. `postcheck --tag p224`、`ha-off --tag p224`（若流程内已做则复核）；汇总写 `M8-hwaccel-p224-results.md`、更新 `M8-b1-results.md` 索引、汇报 lead。

## 5. 已知限制/风险

1. **同机多 NIC 的 TCP/HTTP 限制**：硬件 L2 主测用 raw L2 UDP（`p222_udp.ps1`）；iperf3/HTTP 需第二台端点，当前无；板端无 iperf3。
2. **背景 WiFi/桥泛洪**：p222 始终有 `wl0/wl2` 背景流量（p206/p222 都见 `txp[1]` 约 96k、host 背景 ~1.4k 帧/秒）；会污染 netdev/IRQ/ARL 计数并可能保活老化项。结果中单列测试帧 vs 背景，不静默关 WiFi（除非 lead 批准临时停 hostapd 并记录）。p222c0b 的 baseline host20 背景流量 ~10–20 帧/秒，极低但仍有。
3. **SFP 链路/STP**：p222c0b 加 `m3sfp0` 到 `br-lan` 后 port state 从 2→3 约 15–20s，必须等 forwarding；`m3sfp0` 刻画 MAC 可能随驱动/加载变化；若 p224 冷启后 `m3sfp0` 未自动 up/入桥，脚本手动 up/addif，并在报告区分“自动”与“脚本补做”。p224/p224s 若默认 lan_only=1 则预期 `members=0x25`、iso `0x24/0/0x21/0/0/0x5`；p224l（lan_only=0）预期 `members=0x27`、iso0 含 0x26；脚本按 `arl_dump` lan_only 动态判定，若不符记为失败/阻塞并记录。
4. **p224 具体 debugfs/overlay/镜像名**：等 lead 给 md5 与文件名；脚本 bootcheck 保存实际 `/sys/kernel/debug/xrdp_m3` 列表、overlay、params、`arl_dump`、`m1_bridge`、`m2_fc`；若 p224 新增 `bridge_fdb`/`arl_*` 控制文件，再在第一轮补记录。
5. **dmesg 刷屏与 WiFi 固件 WARN**：p224 目标之一是 dmesg 干净；`dhd`/`wl_cfg80211` 的 WARN 可能依旧存在，报告单列不计入 M3 Oops，但 `arl_learn: skip`/`poll[` 计数必须为 0 才算干净（以 p224 实际为准）。p222c0b 曾见 `arl_learn: skip same_vport=1,117`，p224 应消失。
6. **HA W 不归零**：p222 末轮偶发 W=12 但 mA=50 稳定；记录实际 V/W/mA 与 siblings/entity 状态，不伪造 W=0；板 ping 必须 FAIL。
7. **老化 300s**：实际窗口最长 480s（8 分钟）；期间背景流量可能保活部分 MAC（p222c0b 中 A7 在 ~3 分钟内因背景/移动被刷新），如无移除需附 `arl_age` 计数与 ARL 条目 evidence，不伪判。
8. **Windows NIC 状态/路由残留**：`p222_udp.ps1` 正常会自清理；若中断可能留下 192.168.1.222–.235 邻居/路由（p222 曾留），结束用 preflight/清理脚本检查并在报告记录；`p222_move.ps1` v2 恢复校验失败会保留备份并给出手工命令，需处理干净。

## 6. 执行顺序与待办（lead 19:17 裁决）

- [x] 核对 p224/p224s md5/DTB/内嵌 overlay；确认 `p224_overlay` 实际 `bridge_lan_only=1`。
- [ ] **p224（lan_only=1）冷启**：bootcheck/零 eMMC/overlay/ARL/SFP forwarding 基线；核对 `members=0x25`、`iso`、日志降噪（无 skip 逐包刷屏、无 PHY poll 刷屏、marker `p224 loaded` 可见）。
- [ ] 跑 p224：perf（if12↔if20 直转重点 + if14↔if20 CPU 对照）、mcbc、unknown、sfp（8s×2）、fdb、move、aging(300s)、postcheck/HA off。
- [ ] 完成后先发 lead 核心数字（不等待全套收尾）。
- [ ] **p224s** 冷启：同样 up/addif 入 br-lan；核对 `sfp_arl_en`/`bridge hash add vport=0`；跑 SFP 27↔20/20↔27 各 8s A/B；确认 m3sfp0 RX 是否通/是否直转；postcheck/HA off。
- [ ] **k618p224l（lan_only=0）** 到达后跑关键路径：`members=0x27/iso[0]&0x26`、if14↔if20 硬件直转、SFP 默认通/CPU；postcheck/HA off。
- [ ] （可选/若时间）p222b fallback 对照。
- [ ] 写 `docs/plans/M8-hwaccel-p224-results.md`（记录各镜像 overlay 参数与结论）、更新 `M8-b1-results.md` 索引、汇报 lead。
