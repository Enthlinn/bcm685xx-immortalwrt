# M8 路线 C（p222）板测计划与脚本说明

状态：**准备完成，等待 p222 镜像**（截至 2027-01-01 14:35，`/mnt/c/tftproot/k618p222*` 尚未出现，`M8-hwaccel-C-results.md` 尚未落盘）。本轮只做了宿主机只读确认与脚本准备，**未启动板子、未改板子配置、未动 HA**。镜像到达后先核对 md5/DTB 再按本计划执行。

## 0. 目标与范围

验证 dp3b 的 **p222（路线 C：L2 ARL 硬件转发产品化）**：默认启用 ARL 直转/自学习/老化、bridge FDB 同步、未知 DA/BC/MC 上 CPU（泛洪/学习）、SFP vport0 直转、WiFi（wl0/wl2 在 br-lan）回归；并验证 `arl_learn=0`（CPU 桥）回退。

依据：`docs/plans/M8-hwaccel-recon-oss-refs.md` §3.4/§4/§4.3；对照基线 `M8-hwaccel-p206-results.md`（硬件 L2：909–917 Mbps / CPU idle 99.5%）与 p206c0 CPU 桥（839–903 Mbps / idle 86–88%）。

## 1. 当前宿主机/接线事实（只读检查 2027-01-01 14:10–14:19）

| 宿主机 NIC | MAC | IP（IPv4） | 当前状态 | 对应板端口（p206 已证） |
|---|---|---|---|---|
| if14 | 00-E0-4C-68-0D-D4 | 192.168.1.171/24 | Disconnected（板 off） | port0 / vport1 |
| if20 | 00-E0-1A-5C-24-A6 | 192.168.1.100/24，192.168.2.106/24 | Disconnected（板 off） | port1 / vport2 |
| if12 | 00-E0-4C-68-00-20 | 192.168.1.104/24 | Disconnected（板 off） | port4 / vport5 |
| if27 | 00-16-31-F0-79-8D | 192.168.1.101/24 | Disconnected（板 off） | SFP us / vport0 |

- 板 br-lan：192.168.1.77/24，MAC `20:78:52:c9:7d:3c`；串口 `/mnt/c/temp/serial.log`，HA 实体 `switch.giot_cn_1186852363_v8icm_on_p_2_1`（`hap.py`），断电 12s；TFTP `/mnt/c/tftproot`（Windows TFTP PID 600，勿杀）。
- 宿主机当前保留基线 IP 与 if20 `.254/32` 路由（CFE 上传用）；`if12/14/20/27` 到 `192.168.1.0/24` 均 on-link。无 iperf3/板端无 tc；板端有 `nc`/`wget`/`brctl`/`iw`。
- **启动后必须在 bootcheck 中重新记录实际 `ip -br link`、`arl_dump` vport↔端口、`brctl show`/FDB**，以实际接线为准；若与上表不符，以串口/驱动证据为准并在结果中注明。

## 2. 镜像与启动

- 镜像：`k618p222.elf` + `k618p222.dtb`（等待 dp3b/lead 提供 md5 与放置位置；需在 `/mnt/c/tftproot/`，必要时复制到路由器 `/tmp/tftp`）。
- 启动（默认）：
  ```bash
  TAG=p222 IFINDEX=20 SET_PORT=1 python3 port/owrt-test/p125_boot.py
  ```
  或 `python3 port/owrt-test/p222_round.py boot --tag p222 --elf k618p222.elf --dtb k618p222.dtb`。
- 核对：串口 `uname -r`=6.18.69、cmdline `root=` 无 `mmcblk`、`/etc/modules.d/60-xrdp-m3` 含 `arl_learn=1 arl_age_sec=300 bridge_iso_map=0x3f`（按 p222 实际 overlay 记录）、dmesg `m3-*-p222 loaded`、`m3lan0/1/4/m3sfp0` 与 `br-lan`/`wl0`/`wl2` 就绪、`arl_dump` 初始表、`m1_bridge`/`m2_fc` 参数。
- 零 eMMC 断言：启动前串口无 `mmcblk` 写入；每次执行后检查 `grep -i mmc /proc/mounts; grep -i mmcblk /proc/cmdline`。

## 3. 测试矩阵

### (a) 默认参数 + 多口双向打流 + CPU 占用（`--phases boot,mgmt,perf`）

1. **空载基线**：bootcheck 后静置，读 `/proc/stat` 10s 计算 CPU idle/softirq，记录 netdev/IRQ36/ARL。
2. **多口单向/双向**（每对 15s 单向 + 20s 双向；中间采样 8s）：
   - `if14 ↔ if20`（LAN0 port0 / vport1 ↔ LAN1 port1 / vport2）
   - `if14 ↔ if12`（port0 ↔ 5G port4 / vport5）
   - `if12 ↔ if20`
   - `if20 ↔ if27`、`if27 ↔ if20`（LAN1 ↔ SFP vport0）
   - 双向：`if14→if20` 与 `if20→if14` 同时（`bidir-14-20`）。
3. **打流方式与说明**：本机四个 NIC 同属一台 Windows，目的 IP 若是本机另一个 NIC 的本地 IP 会被协议栈本地回环，TCP/HTTP 不能真实过板；因此硬件 L2 主测使用既有 `p222_udp.ps1`（1400B UDP、固定 dst MAC、合成目的 IP `192.168.1.222+`、源绑定指定 NIC，脚本自加/删 /32 路由与静态邻居、全 NIC 计数）在 Windows NIC 之间产生真实以太网帧：源 NIC 发帧 → 板 ARL 按 dst MAC 从目标 NIC 口直转 → 目标 NIC 收到（NDIS/统计/pktmon 可见）。若后续有第二台外部主机/手机，可改用 iperf3/HTTP 复测并叠加对比；板端无 iperf3。
4. **每对记录**：`HWPERF_SEND`（packets/pps/Mbps）、源/目的 NIC `Get-NetAdapterStatistics` 增量、pktmon（可选小流量/未知帧）；板端 `/proc/net/dev`（m3lan0/1/4/m3sfp0、br-lan、wl0/wl2 的 rx/tx bytes/pkts）、`/proc/interrupts` 36/39/40/52/53/54、`/proc/stat`（idle/softirq/system/irq）、`bbh_cnt`、`m2_fc` reason、`arl_dump`。
5. **判据**：
   - 功能：所有链路通的 pair 测试帧在目标 NIC 统计/pktmon 可见，吞吐达到 1G 线速量级（≥900 Mbps，1274B? 1400B payload 理论 ~948 Mbps @1G；SFP 10G 受 Windows NIC/发包速率限制，记录实测值，不要求 10G 线速）。
   - 硬件转发证据：测试帧期间入口/出口 `m3lan*`/`m3sfp0` 的 netdev **测试帧增量≈0**、IRQ36 不随测试帧增长、softirq≈0、CPU idle 目标 ≥99%（对照 CPU 桥 86–88%）；背景 WiFi/桥泛洪需在报告中扣除/单列（p206 已见 `txp[1]` 96k 背景）。
   - 记录 `arl_dump` 命中/学习项与 `bbh_cnt`；无 Oops/BUG/WARN/Call Trace/lockdep。
   - 若默认 idle 未达 99% 或 m3lan 计数随测试增长，则判路线 C 硬件未生效/部分生效，保留数据并与 fallback 对照。

### (b) `bridge fdb show` vs `arl_dump`、station move、老化 300s（`--phases boot,move` + 单独 `aging`）

1. **FDB/ARL 对照**：`brctl show br-lan`、`brctl showmacs br-lan`、`bridge fdb show br br-lan`、`cat arl_dump`、`cat m1_bridge`、`iw dev`；按 MAC 建立集合比较，核对 vport 映射（port0→vport1、port1→vport2、port4→vport5、SFP→vport0），记录 offload/notified/static/aging 字段（按 p222 实际输出）。
2. **Station move**：`p222_move.ps1` 将 if20 原 MAC `00-E0-1A-5C-24-A6` 移到 if27（if20 先改临时 `...-A7`，if27 改 `...-A6`），随后 `arl_dump`/dmesg 应见 `arl_learn: moved ... old_vport=2 new_vport=0`（或等价），从 if14 向该 MAC 发 5 帧确认目的口到 SFP；恢复：if27 先回 `00-16-31-F0-79-8D`，if20 回 `00-E0-1A-5C-24-A6`，再查 `moved`/vport2。备份/恢复由脚本 `finally` 保证，失败会输出手工恢复命令。
3. **老化（默认 `arl_age_sec=300`）**：停止宿主机测试流量（保留管理），每 30s 采 `arl_dump` + dmesg `arl_age/removed/learned`，最长等 720s（p203a 经验 `arl_age_sec` 生效约 300–600s，且活跃流量会刷新 aging；WiFi/桥背景可能保活部分 MAC，需在结果中区分“有活跃项”与“全静默”）；观察到 `removed`/valid 下降后，用 if20 ping/ARP 或发包重新触发，确认再次 `learned` 且 `idx/vport` 正确、FDB/ARL 仍一致。若 720s 无移除，记录背景活跃项与限制，不伪判通过。

### (c) 未知 DA 首帧 CPU/泛洪、BC/MC、管理流量（`--phases boot,mcbc,unknown,mgmt`）

1. **未知 DA**：新鲜单播 MAC `02-00-00-00-00-99`（不在 ARL/FDB），从 if14 发 2 帧：预期首帧/未知 DA 上 CPU 并泛洪：`m3lan0 rx`、`br-lan`、`m3lan1/4/m3sfp` 的 tx 增量、IRQ36/softirq 增量；ARL 只学习 if14 源 MAC，未知目的不入表；dmesg/arl 日志记录 unknown/flood/trap 行为。
2. **后续硬件直转**：让 if20 先有源流量（板 ping 192.168.1.100 或 if20 发包）使 ARL 学到 if20 MAC，随后 if14→if20 已知 MAC 发 5 帧（带 pktmon）：目标 if20 捕获 5/5，板侧测试帧 netdev/IRQ 不随数据增长（与未知帧对比）。
3. **BC/MC**：`p222_udp.ps1 -Broadcast -Packets 10`（dst `FF-FF-FF-FF-FF-FF`、192.168.1.255）与 `-Multicast`（dst `01-00-5E-01-01-01`、239.1.1.1）：应上 CPU/泛洪、目标 NIC/pktmon 可见、不丢；记录 netdev/IRQ/ARL。
4. **ARP/ICMP/SSH/DHCP**：
   - 板 `ping -c 3` 四个宿主 IP（.171/.100/.104/.101）；宿主 `ping -S 192.168.1.100 192.168.1.77`（默认路由）与 TCP 22 连通性（PowerShell TcpClient）；记录 ARP 表/FDB。
   - **打流期间管理**：在 bidir-14-20 打流同时执行板 ping 宿主 20 帧与宿主 ping 板；期望 0 丢或仅背景允许误差，IRQ36 的增量仅来自管理帧而非数据帧。
   - DHCP：检查板 DHCP 服务监听/进程（dnsmasq/odhcpd，UDP 67）与租约日志；若宿主 NIC 保持静态，无法做真实 DHCP 客户端租约（避免断主机网络），在报告注明“仅服务/监听检查，客户端租约未测”；如 lead 允许可临时用一间接口切 DHCP 做 lease 并恢复。

### (d) 回退 `arl_learn=0` 回 CPU 桥（`p222_round.py run --tag p222c0 --phase fallback`）

1. 仅当 p222 镜像到达后，用 `p222_fallback_build.py --base-elf /mnt/c/tftproot/k618p222.elf --base-dtb /mnt/c/tftproot/k618p222.dtb --expect-md5 <p222_md5> --expect-dtb-md5 <dtb_md5> --install` 生成 `k618p222c0.elf/.dtb`（只把 overlay `arl_learn=1` 改为 `0`，ko 字节不变并校验）；**不改源码、不重建内核/ko**。
2. `TAG=p222c0 ELF=k618p222c0.elf DTB=k618p222c0.dtb IFINDEX=20 SET_PORT=1 python3 port/owrt-test/p125_boot.py`；确认 loaded `arl_learn=0`。
3. 同样跑 if14-if20 单向/双向、if20-if27 与管理 ping；预期流量仍通（CPU 桥/软件桥），`m3lan0/1` rx/tx 与 IRQ36 随测试帧明显增长、softirq 上升、CPU idle 约 86–88%、吞吐 ≥ p206c0 对照（839–903 Mbps 参考）；0 Oops。
4. 备注：`bridge_iso_map=0` 在 p206b0 是黑洞（不通），**不作为回退项**；若 p222 文档明确修复了 `bridge_iso_map=0` 语义才补测，否则仅在报告中注明该风险。`arl_learn=0` 若运行期可写可另做热切测试（先查参数权限 0444/0644，再决定是否冷启）。

### (e) SFP（if27）与 WiFi（wl0/wl2）回归（并入 boot/perf）

- SFP：`ip link set m3sfp0 up`、确认 `m3sfp0` carrier/link 10G 与 ARL vport0 学习；`if20↔if27`、`if27↔if20` 双向 raw UDP；检查 SFP netdev/PKT 计数、`bbh_cnt`、无丢；若 SFP 链路不稳，记录并降级为管理可达/ARL 学习证据。
- WiFi：`iw dev`、`wifi status`、`pgrep hostapd`、`brctl show br-lan` 确认 `wl0/wl2` 仍在桥内、hostapd 正常；记录 WiFi 背景流量（p206 已知泛洪大）；有 STA 客户端时（手机/其它）做一次 STA↔有线 ping/HTTP；当前无手机连接时明确记录“仅 AP/桥成员回归，未测 STA 数据面”。
- 回归：p222 后原有 `br-lan` .77 管理、m3lan0/1/4 注册、`m3sfp0` 注册、hostapd、SSH/HTTP/ICMP 正常；若与路线 C 冲突（例如 WAN/vport 隔离），报告并给出建议。

### (f) 收尾与安全

- 0 Oops/BUG/WARNING/Call Trace/lockdep；`dmesg` 尾部、`uname`、`uptime`、IRQ、netdev、ARL、`m2_fc` 存证。
- `python3 port/owrt-test/p222_round.py ha-off`（`hap.py off` + status）记录 W/mA/V、板 ping FAIL；确认宿主机路由/邻居/临时防火墙恢复（p222_udp 自清理；p222_move restore；`p222_host_cleanup` 删除测试残留 /32 路由与邻居）。
- 不写 eMMC、不 rmmod、不杀 TFTP/relay、不改板子配置、不 commit；所有日志 `port/owrt-test/logs/p222-*`、`board-p222*.log`、pktmon `C:\temp\m8-e3\p222*`；结果写入 `docs/plans/M8-hwaccel-p222-results.md` 并在 `M8-b1-results.md` 加索引。

## 4. 脚本清单与用法

| 文件 | 用途 |
|---|---|
| `port/owrt-test/p222_round.py` | 主测试编排：`preflight`（仅宿主/镜像校验）、`boot`、`run --phase default --phases boot,mgmt,perf,mcbc,unknown,move`、`run --tag p222c0 --phase fallback`、`postcheck`、`ha-off` |
| `port/owrt-test/p222_udp.ps1`（副本 `C:\temp\m8-e3\p222_udp.ps1`） | Windows 侧 UDP 发包/接收统计/pktmon：`-SrcIf/-SrcIp/-DstIf/-DstMac/-DstIp/-PayloadBytes/-DurationSec/-Packets/-Pktmon/-Broadcast/-Multicast/-Tag`；自动加删 /32 路由+静态邻居；C# 紧循环、`HWPERF_SEND/STATS` |
| `port/owrt-test/p222_move.ps1`（副本 `C:\temp\m8-e3\p222_move.ps1`） | station move：`-Action status/move/restore`，备份 `C:\temp\m8-e3\p222-move-backup.txt`，异常自动尝试恢复 |
| `port/owrt-test/p222_fallback_build.py` | 仅 overlay `arl_learn=1→0` repack `p222c0`（保留 ko 字节）；镜像到后执行 |
| `port/owrt-test/p125_boot.py`、`hap.py`、`ser_cmd.py`、`p220_variant.py` | 既有冷启/HA/串口/解析工具，复用 |

推荐执行顺序（镜像到达、md5 核对后）：
1. `p222_round.py preflight --elf k618p222.elf --dtb k618p222.dtb --expect-elf-md5 <md5> --expect-dtb-md5 3e9ecab17c3cfdecfec12f151f0342bc`
2. `TAG=p222 IFINDEX=20 SET_PORT=1 python3 port/owrt-test/p125_boot.py`（或 `p222_round.py boot`）
3. `p222_round.py run --tag p222 --phases boot,mgmt,perf,mcbc,unknown,move`（结束后做 aging，`--phases boot,aging` 或单独一段；老化需 10 分钟级静默）
4. 构建 `p222c0`、冷启、`p222_round.py run --tag p222c0 --phase fallback`
5. `p222_round.py postcheck --tag p222`、`p222_round.py ha-off --tag p222`；汇总写 `M8-hwaccel-p222-results.md`。

## 5. 已知限制/风险与待确认

1. **同机多 NIC 的 TCP/HTTP 限制**：硬件 L2 主测用 raw L2 UDP（`p222_udp.ps1`）；iperf3/HTTP 需要第二台端点，若 lead 有第二主机/手机可追加。板端无 iperf3，`wget` 可做宿主 HTTP 下载但走 CPU 端点，不作为 L2 HW 主判据。
2. **背景 WiFi/桥泛洪**：p206 已见大量广播背景，可能污染 netdev/IRQ/ARL 计数与老化保活；测试前后取基线并在报告中区分测试帧与背景；必要时以 SFP pair 与 `bidir-14-20` 交叉验证，不静默关 WiFi（除非 lead 批准临时停 hostapd 并记录）。
3. **p222 具体 debugfs/overlay 名称**：等待 `M8-hwaccel-C-results.md` 后以实际为准（脚本 bootcheck 会把 `/sys/kernel/debug/xrdp_m3` 列表、overlay、params、`arl_dump`、`m1_bridge` 全部留存；若 p222 新增 `arl_clear`/`arl_add`/`bridge` 控制文件，再在第一轮补用）。
4. **Windows 删除 NIC / 路由残留**：`p222_udp.ps1` 每次自加/删 /32 路由与邻居（异常 finally 清理）；`p222_move.ps1` 备份/恢复 MAC；测试结束由 `p222_host_cleanup` 检查无残留（不删除基线 if20 .254/32 与基线 IP）。
5. **HA 计量偶发 W 不归零**：记录实际 W/mA/V 与 siblings/entity 状态，不伪造 W=0；板 ping 必须 FAIL。
6. **SFP 链路/驱动**：p222 需确认 vport0 直转与 bridge hash；若 SFP 未 link/未通，记录为阻塞/部分通过，不能把 SFP 失败算成 LAN 通过。
7. **老化 300s 测试耗时**：默认 `arl_age_sec=300`，实际观察窗口约 5–10 分钟；期间保持板子在线并避免测试流量保活（背景 WiFi 无法关时如实记录）。

## 6. 待办（镜像到达后）

- [ ] 核对 `k618p222.elf`/`k618p222.dtb` md5 与 DTB（预计 `3e9ecab17c3cfdecfec12f151f0342bc`，以 lead 提供为准），检查 tftproot/路由器 `/tmp/tftp`。
- [ ] 冷启 p222 并完成 bootcheck/零 eMMC/overlay/ARL 基线。
- [ ] 执行 (a)-(c)(e)(f)，记录结果与日志。
- [ ] 构建并执行 (d) `p222c0` fallback 对照。
- [ ] 写 `docs/plans/M8-hwaccel-p222-results.md`、更新 `M8-b1-results.md` 索引、汇报 lead。
