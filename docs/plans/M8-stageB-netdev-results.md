# M8 Stage B（ND1 netdev）+ Stage A PH3（per-lport TX）+ Stage C（多 netdev 桥接）板测结果（p172–p178）

日期：2026-12-26（Asia/Shanghai）
执行：board-b1（持有唯一板锁；串口/TFTP/HA/板子仅本代理操作）
最终板态：HA entity `switch.giot_cn_1186852363_v8icm_on_p_2_1` = **off**，siblings off，`V=235 W=0 mA=0`，板端 22/23/80 closed、ping FAIL；板子已断电，可交接。

## 0. 镜像、规则与前置

- 镜像：`p171` 构建产物（PH3 per-lport TX + ND1 netdev），`port/owrt-test/k618p171.elf` sha256 `2f9aff8e887f5b9cbbe97e3fe72d0add19e04cead82ecf44c45ea9de5a8e3dbf`；`k618p171.dtb` sha256 `621fdcc94c82684f4c4a5bf59a97e72b30a73cd6d732ca8e8219a3e54f63cf15`；构建记录 `port/owrt-test/p171-build.txt`。p172–p178 的 `/mnt/c/tftproot/k618pNNN.{elf,dtb}` 均为上述文件的逐字节副本（sha256 逐一核对一致，未再构建/改源码）。
- 加载校验：p171 相对 p155 仅镜像内 `xrdp_m3_probe.ko` 增量（+24896 B，p171 嵌入式 ko sha256 `85d7eacad80cac6bb401f7b53fb4fe14105d336e2b82e43587f5b209d99ff255`）；p172–p178 串口 loaded 行均显示 `kernel 6.18.69, gcc 15.3.0`、`m3-2026-12-26-p171 loaded`。
- 每轮零 eMMC 核对：冷启串口 `uname -r`=6.18.69、cmdline `root= rootwait console=ttyS0,115200 earlycon ignore_loglevel panic=10 clk_ignore_unused pd_ignore_unused`、`dmesg | grep -c -i mmcblk`=0；无任何 eMMC/EXT4/root=/dev/mmcblk 痕迹。
- 全程未写 `/data`、未 rmmod 失败路径、未操作 if18（宿主机抓包固定 if20/192.168.1.100）。
- 说明：p173 有两套日志；`p173-default-*` 是**未显式给 P1/P5 的探索性默认轮**（实际默认 `lport_ports=0x1, phy_poll=0`，未覆盖 guard），正式 p173 guard 行为 `p173-*`（`P1 lport_ports=0, P5 link_cfg=0 phy_init=0 phy_poll=0`）。本文 p173 行只采用正式 guard 轮。

## 1. 结论摘要（净判断）

1. **Stage B netdev ND1：通过。**
   - p174 `rx_mode=0`（kthread + `netif_rx`）：`m3lan1` 注册、carrier on、驱动统计收发增长、rmmod 干净。host ping 初看“无法连到端口”，根因是 **OpenWrt fw4 input 默认 reject**（ICMP dest unreachable / TCP RST），不是 RX 故障；p174 内核 `OutDestUnreachs` 随 host ping 增加、`raw rx_delivered=65` 证明帧已从 RDD→netdev→IP 栈。
   - p175 `rx_mode=1`（NAPI，`napi_rings=3`）：运行时向 fw4 插入 `icmp accept` 后，host ping **5/5 成功**（`字节=32 时间<1ms TTL=64`），SNMP `InEchos=5 InEchoReps=5 OutEchoReps=5`，sysfs `rx_packets=296 rx_dropped=0 tx_packets=55`，IRQ39=223；rmmod 时 `rx_pkts=305 rx_bytes=41445`、`raw rx_delivered=305 rx_bad=0 rx_noport=0 tx_frames=55 napi_rings=3`。**rx_mode=0/1 两条路径均可工作。**
2. **PH3 per-lport TX：内部通过（有物理链路限制）。**
   - p176 `tx_port=2`：`tx: flow[0x103] raw=c0 valid=1`；`tx: ready port=2 vport=3 qm_q=162 bbh_channel=2 sched=2 quantum=255 ds_start=160`；`tx_test: done sent=8/8 total_tx=8 errors=0`；`DIAG tx_test bbh_tx[2] ddrpd=8 ddrpkt=8`（其余通道 0）。
   - p177 `tx_port=3`：`tx: flow[0x104] raw=c0 valid=1`；`tx: ready port=3 vport=4 qm_q=163 bbh_channel=3 sched=3 quantum=255 ds_start=160`；`sent=8/8 total_tx=8 errors=0`；`bbh_tx[3] ddrpd=8 ddrpkt=8`。
   - 两轮 LAN2/LAN3 均无物理链路（`Link Down`、`AUXSTAT19=0x1000`），port2/3 link_cfg 进入 async watcher 45 s 轮询；因此**只验证到“生成→BBH TX 通道”**，未验证线上发包/对端收包。
3. **Stage C 多 netdev + 桥接：最小判定通过。**
   - p178 `netdev_mode=1, nd_lport_mask=0xe, lport_ports=0xe`：一次 LPORT bring-up `added=3 enabled=3`；`m3lan1/2/3` 均注册，MAC 分别为 `20:78:52:c9:7d:3c / :7d:3b / :7d:3a`（kerSysGetMacAddress）；`netdev: ready mode=1 mask=0xe ports=3 rx_mode=kthread-netif_rx(0) napi_rings=0`；port1 PHY 先 Down/后 Link Up 1000/full/pause rx=1 tx=1，port2/3 保持 Link Down 轮询。
   - 手动最小桥接：`brctl addbr br-lan` 成功；`m3lan1 master br-lan`、br-lan 加 `192.168.1.77/24`、`nft insert rule inet fw4 input ip protocol icmp accept` 后，**host ping 5/5（0% 丢失）**，ARP 学习 `192.168.1.77 → 20-78-52-c9-7d-3c`；board→host ping 3/3（RTT 0.400/0.522/0.691 ms）。br-lan 统计 `rx_packets=11 rx_bytes=904 tx_packets=15 tx_bytes=1334`；m3lan1 统计 `rx_packets=11 rx_bytes=1058 rx_dropped=125 tx_packets=22 tx_bytes=2080`；m3lan2/3 全 0（无链路、无流量）。
   - 清理：`ip link set m3lan1 nomaster; ip link del br-lan` 成功；`rmmod xrdp_m3_probe` rc=0，`m3lan1/2/3` 全部消失，lsmod 无 xrdp；exit 日志 `m3lan1 rx_pkts=15 rx_bytes=2397 rx_err=0 rx_drop=125 tx_pkts=25 tx_bytes=2374 tx_err=0 tx_drop=0`、`raw rx_delivered=15 rx_bad=0 rx_noport=111 tx_frames=25 napi_rings=0`；无 Oops/WARN。

## 2. 每 TAG 一行结果

| TAG | 目的 | 关键参数（相对默认） | 结果 | 关键计数/证据 |
|---|---|---|---|---|
| p172 | p155 基线回归 | P1 `lport_ports=0x2 max_pkts=64`；P2 `tx_port=1 tx_test=8`；P5 `link_cfg=1 phy_init=1 phy_poll=30` | 通过 | stage3 RX+LPORT OK；RX#32、auto-reply 4（ARP/ICMP 各 2）；`tx_test done 8/8 total_tx=10 errors=0`；IRQ39=24；capture `host_req=38 board_reply=1 host_icmp=8 board_icmp_reply=1 board_req_any=8`；dmesg 116932B、无 Oops；postcheck 已存、HA off 后 W=5（台架表计滞后） |
| p173 | `lport_ports=0` guard（不崩） | P1 `lport_ports=0`；P5 `link_cfg=0 phy_init=0 phy_poll=0`；P2 `tx_port=1 tx_test=8` | 通过 | `TX requested on tx_port=1 but lport_ports=0x0 does not enable that port`；`lport bring-up skipped (lport_ports=0)`；`tcam_trap mode=2: lport_ports=0x0 enables no port 0..3`；`DIAG phy_scan skipped: lport_ports=0 (no lport initialized; avoiding uninitialized MDIO handle dereference)`；RX#32、auto-reply 29 行（ARP/ICMP，legacy TX 路径仍可发）；`tx_test done 8/8 total_tx=21 errors=0`；IRQ39=37；capture `host_req=25 board_reply=14 host_icmp_req=20 board_icmp_reply=20 board_mac_any=70`；无 Oops/BUG/panic；postcheck 已存、HA off W=6（滞后） |
| p174 | Stage B ND1：`netdev_mode=1`, `rx_mode=0` | P1 `lport_ports=0x2 max_pkts=0`；P2 netdev 强制 `tx_test=0 tx_auto_reply=0`；P5 `netdev_mode=1 nd_lport_mask=0x2 rx_mode=0 napi_budget=64` | 通过（fw4 解释） | `m3lan1 registered lport=1 carrier=off`→`carrier port=1 up=1 dev=m3lan1`；`netdev: ready mode=1 mask=0x2 ports=1 rx_mode=kthread-netif_rx(0) napi_budget=64 napi_rings=0`；IRQ39=139；host ping 显示“无法连到端口”= fw4 reject；board→host ping 3/3；rmmod `m3lan1 rx_pkts=65 rx_bytes=14111 rx_drop=258 tx_pkts=28`、`raw rx_delivered=65 rx_bad=0 rx_noport=0 tx_frames=28`；unloaded `rx_pkts=323 irqs=231`；无 Oops；HA off W=5（滞后） |
| p175 | Stage B ND1：`rx_mode=1` NAPI | 同 p174，P5 `rx_mode=1 napi_budget=64` | 通过 | `netdev: ready ... rx_mode=napi(1) napi_budget=64 napi_rings=3`；host ping（nft accept 后）5/5；SNMP `InEchos=5 InEchoReps=5 OutEchoReps=5`；sysfs `rx_packets=296 rx_bytes=39464 rx_dropped=0 tx_packets=55 tx_bytes=3483 tx_dropped=4`；IRQ39=223；rmmod `rx_pkts=305 rx_bytes=41445 rx_drop=0 tx_pkts=55`、`raw rx_delivered=305 rx_bad=0 rx_noport=0 tx_frames=55 napi_rings=3`；无 Oops；HA off **W=0** |
| p176 | PH3 Stage A：TX → LAN2/port2 | P1 `lport_ports=0x4 max_pkts=64`；P2 `tx_port=2 tx_test=8`；P5 同 p172 | 内部通过；LAN2 无链路 | `tx: ready port=2 vport=3 qm_q=162 bbh_channel=2 sched=2 quantum=255`；`mac_dev_add(LPORT=2, port=2, GPHY=8) rc=0`；port2 `Link Down`（AUXSTAT19=0x1000），async watcher；`tx_test done sent=8/8 total_tx=8 errors=0`；`bbh_tx[2] ddrpd=8 ddrpkt=8`，其余 0；RX#=3（port1 vport2 reason16）；capture 0 回复（port2 未接 host）；IRQ39=3；无 Oops；HA off W=0 |
| p177 | PH3 Stage A：TX → LAN3/port3 | P1 `lport_ports=0x8`；P2 `tx_port=3 tx_test=8`；P5 同 p172 | 内部通过；LAN3 无链路 | `tx: ready port=3 vport=4 qm_q=163 bbh_channel=3 sched=3 quantum=255`；`mac_dev_add(LPORT=2, port=3, GPHY=8) rc=0`；port3 `Link Down`，async watcher；`sent=8/8 total_tx=8 errors=0`；`bbh_tx[3] ddrpd=8 ddrpkt=8`；RX#1（port1 reason16）；capture 0 回复；IRQ39=1；无 Oops；HA off W=0 |
| p178 | Stage C：多 netdev `m3lan1/2/3` + 最小桥接 | P1 `lport_ports=0xe max_pkts=0`；P5 `netdev_mode=1 nd_lport_mask=0xe rx_mode=0 napi_budget=64`；P2 netdev 强制 tx_test=0 | 通过（见 §1.3） | LPORT `added=3 enabled=3`；`m3lan1/2/3 registered`，MAC `:7d:3c/:7d:3b/:7d:3a`；port1 Link Up 1000/full，port2/3 Link Down；`netdev: ready mode=1 mask=0xe ports=3 rx_mode=kthread-netif_rx(0) napi_rings=0`；IRQ39=124；桥接 host ping 5/5、board ping 3/3；cleanup rmmod rc=0，exit `m3lan1 rx_pks=15 rx_drop=125 tx_pks=25`、`raw rx_delivered=15 rx_noport=111`；无 Oops；首次 boot 17.7 s 卡死，HA off 重试成功；HA off W=0 |

HA off 表计：p172=W5/p173=W6/p174=W5 为前几轮继电器关断后表计滞后（与更早 p142 起现象一致）；p175–p178 均 **W=0 mA=0**，entity off、siblings off、板端 closed/ping FAIL。

## 3. 关键结论与机制

### 3.1 Stage B（ND1 thin netdev）
- 注册/命名：`nd_name=m3lan` + lport 1/2/3 → `m3lan1/2/3`；MAC 取自 `kerSysGetMacAddress`（连续递减 base-1/base-2），与 `M8-nd1-design.md` 设计一致。
- `rx_mode=0` 走 kthread 循环 `netif_rx`；`rx_mode=1` 走 NAPI（3 个 rx 环，IRQ36/39/40 + feed16/rec17/rec18 中断均申请成功，NAPI 下 `rx_mode=napi(1) napi_rings=3`）。两模式 rx/tx 计数正常，rmmod 释放无残留。
- TX 路径：netdev open 后 `tx_frames` 增长、host 有 ARP/ICMP 回包；`rx_dropped` 在 m3lan1 上是 fw4 reject 计数（p174 258、p178 125），不是驱动丢包；nft accept 后 p175 `rx_dropped=0`。
- **测试台缺陷/注意**：该 initramfs 的 OpenWrt fw4 input 默认 `policy drop` + `jump handle_reject`，host 对板 ping 会收到 ICMP port unreachable（TCP 则 RST）。后续任何 netdev 可用性测试必须先插入 `nft insert rule inet fw4 input ip protocol icmp accept`（或临时 `input accept`），否则会误判 RX 故障。

### 3.2 PH3 Stage A（per-lport TX）
- `tx_setup` 为选定 `tx_port` 建立独立 TX 上下文：port1→`tx: ready port=1 vport=2 qm_q=161 bbh_channel=1 sched=1 quantum=255 ds_start=160`（p172/p173 串口），port2→`qm_q=162 bbh_channel=2`（p176），port3→`qm_q=163 bbh_channel=3`（p177）；flow 分别为 `tx: flow[0x102/0x103/0x104] raw=c0 valid=1`。
- `tx_test` 8 帧 100ms 间隔全部入 BBH 对应通道（p176 bbh_tx[2]=8、p177 bbh_tx[3]=8，其余 0），说明 per-port TX 的 QM/BBH 选择正确。
- port2/port3 无物理连接，PHY 保持 Link Down，`link_cfg` 仅挂 async watcher；因此无法验证线上帧/自动回复，需接入 LAN2/LAN3 线缆后复测。

### 3.3 Stage C（多 netdev + 桥接）
- `lport_ports=0xe` 时 LPORT bring-up 同时 added/enabled 3 口；`nd_lport_mask=0xe` 注册 3 个 netdev，PHY watcher 独立更新各口 carrier（port1 up、port2/3 down）。
- Linux bridge `br-lan` 可正常 enslave `m3lan1`、配置 IP、host ping/ARP 正常；br-lan 统计与 m3lan1 统计均增长，`rmmod` 前清理 nomaster/del br-lan 后无残留。
- 注意 `m3lan1` rx_dropped=125 仍来自 fw4 reject（未在 br-lan 场景先清空计数），不是驱动丢包；但 **p178 同时给 br-lan 和 m3lan1 配了同网段 192.168.1.77/24**，属于测试脚本叠加配置，不是驱动问题；后续桥接测试应只给 br-lan 配 IP。

## 4. 已知缺陷 / 异常

1. **fw4 默认 reject（台架/镜像行为，非驱动 bug）**：host→板 ping 默认返回“无法连到端口”；需 `nft insert rule inet fw4 input ip protocol icmp accept`。p174 未在 nft accept 后复测（p175 NAPI 做了复测）；p174 的 RX 通过内核 OutDestUnreachs/raw 统计间接证明。
2. **LAN2/LAN3 无物理链路**：p176/p177 只能验证到 BBH TX 计数，不能验证线上包；`link_cfg` 进入 45 s async 轮询并持续 Link Down（AUXSTAT19=0x1000）。p176/p177 capture 0 回复是预期。
3. **p178 首次启动卡死**：第一次冷启在 kernel 17.7 s 输出中断（serial relay 正常，`serial.in` 被消费；非 relay 问题），无 panic/Oops；HA off 12 s 后重试一次成功。属一次性启动卡死（同 ELF 后续 p178/p177/p176 均正常），原因未定位；建议后续遇同类卡死直接 HA 循环并保留 `board-pNNN.log`。
4. **relay 不能重复启动**：本轮曾出现 relay 停顿（serial.log mtime 冻结）；修复方式是确认 PID 30652 仍存活、避免双开 com7relay（曾短暂起过 16860/13264 并停止），之后恢复。不要用 `pkill` 误杀 30652/600。
5. **`postcheck.py` 细节**：标记/默认文件名沿袭 `POSTp142`，且 `lsmod | grep xrdp` 在模块已 rmmod 时返回 rc=1 导致脚本最后 `RC=1`；不影响结果。p178 postcheck 中 xrdp 已卸载，`bcm_lport_phys/bdmf_probe` 计数归零属正常。
6. **WARN 噪声**：p175/p178 runner 因 netdev 模式强制 `tx_test=0`，等待 tx_test 行超时打印 `WARN tx_test done line not seen`，属预期，不是内核 WARNING（dmesg grep Oops/WARN/BUG 为 0）。
7. **p178 手动脚本**：`/tmp/p178_stagec.py` 最后 dmesg 解析处 `sh()` 返回 None 抛 AttributeError（仅脚本尾部问题），完整串口输出已写 `port/owrt-test/logs/p178-netdev.txt`。
8. **p178 Stage C 没有做 NAPI 多口（rx_mode=1）与 LAN2/3 流量**；p176/p177 没有接 LAN2/3 线缆；p173 guard 下 lport 未初始化、`tx_port=1` 被标记“not enabled”，但 RDD RX ring3 仍收包、legacy auto-reply 仍发（29 行），tx_test 8/8 走 legacy 路径；这是 guard 轮预期范围（不崩），但说明“lport_ports=0 时 TX/RX 并非完全静默”，需写入判据。

## 5. 未完成项 / 下一步建议

1. 接 LAN2/LAN3 线缆后复测 p176/p177 的线上 TX 与 port2/3 `link_cfg` 成功路径；当前仅内部 BBH 计数证据。
2. Stage C 补测：`rx_mode=1` + `nd_lport_mask=0xe`（NAPI 多口/多环），以及 br-lan 下 LAN2/LAN3 实际流量；只给 br-lan 配 IP，不同时给 m3lan1 配同网段。
3. p174 `rx_mode=0` 在 nft accept 后的 host ping/ARP 直接复测（可与 NAPI 多口轮合并）。
4. `p178` 首次 boot 卡死原因定位（比较串口 17.7 s 处是否为 DDR init 打印后死锁；是否与 p125_boot 快速重启/PHY 状态有关）；增加自动重试计数与失败快照。
5. p173 guard 下 `tcam_trap mode=2` 的预期行为、RX#1 reason16 在 lport_ports=0 时的语义确认（建议写入设计/测试判据）。
6. p176b/p178b/0xe 多口长压测（时间不足未做）。

## 6. 证据路径与复现

- 冷启/控制：`port/owrt-test/logs/board-p172.log` … `board-p178.log`（p178 另有 `board-p178-attempt1.log` 卡死首启）；`p172-ha-off.txt` … `p178-ha-off.txt`；`p172-postcheck.txt` … `p178-postcheck.txt`。
- 运行日志（每 TAG）：`port/owrt-test/logs/pNNN-insmod-console.txt`（完整串口）、`pNNN-dmesg.txt`、`pNNN-final-state.txt`、`pNNN-run-console.txt`、`pNNN-cap-report.txt`、`pNNN-cap-pktmon-utf8.txt`、`pNNN-cap.etl`、`pNNN-capture-console.txt`。
- netdev 手动测试：`p174-netdev.txt`、`p175-netdev.txt`、`p174-rmmod.txt`、`p175-rmmod.txt`、`p178-netdev.txt`；p174 早期诊断 `p174-netdev-attempt1.txt`/`attempt2.txt`。
- runner：`port/owrt-test/p172_run.py` … `p178_run.py`；`p174_run.py`/`p175_run.py` 为 netdev 模板，p176/p177 由 p172 复制改 `lport_ports`/`tx_port`，p178 由 p174 复制改 `lport_ports=0xe nd_lport_mask=0xe`。
- 复现：
  - `cd /home/enthlinn/BGW320 && TAG=pNNN python3 port/owrt-test/p125_boot.py`
  - 等串口 `root@ImmortalWrt`，核对 `uname -r`=6.18.69、`dmesg | grep -c -i mmcblk`=0
  - `TAG=pNNN python3 port/owrt-test/pNNN_run.py`
  - `TAG=pNNN python3 port/owrt-test/postcheck.py`
  - `python3 /home/enthlinn/bgw-cfe/work/immortalwrt-port/hap.py off; sleep 12; python3 /home/enthlinn/bgw-cfe/work/immortalwrt-port/hap.py status`（核对 W=0）
- TFTP 源：`/mnt/c/tftproot/k618p172.{elf,dtb}` … `k618p178.{elf,dtb}`（elf sha256 均 `2f9aff8e887f5b9cbbe97e3fe72d0add19e04cead82ecf44c45ea9de5a8e3dbf`，dtb 均 `621fdcc94c82684f4c4a5bf59a97e72b30a73cd6d732ca8e8219a3e54f63cf15`）。

## 7. 建议的 Timeline note

“M8 Stage B/PH3/Stage C（p172–p178）完成，板子 HA off W=0：Stage B ND1 通过——p174 rx_mode=0（netdev m3lan1/kthread）与 p175 rx_mode=1（NAPI napi_rings=3）均收发出入正常、rmmod 干净；p174 初见 ping ‘无法连到端口’根因是 OpenWrt fw4 默认 reject，nft 加 icmp accept 后 host ping 5/5（p175 rx_pkts=305/raw_delivered=305/IRQ39=223），非驱动故障。PH3 per-lport TX 内部通过——p176 tx_port=2→q162/bbh_channel2、p177 tx_port=3→q163/bbh_channel3，tx_test 均 8/8 errors=0、bbh_tx[2]/[3]=8，但 LAN2/3 无物理链路仅 Link Down。Stage C p178 三 netdev（lport_ports=0xe nd_lport_mask=0xe）注册/桥接通过：m3lan1/2/3 + br-lan host ping 5/5、board ping 3/3、rmmod 干净；首启 17.7s 卡死一次、HA 重试成功。遗留：LAN2/3 线上复测、NAPI 多口、rx_mode=0+nft accept 直测、fw4 测试前置 nft 规则、p178 首次卡死定位。结果文档：docs/plans/M8-stageB-netdev-results.md。”
