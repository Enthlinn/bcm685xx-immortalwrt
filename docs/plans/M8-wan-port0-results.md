# M8 WAN port0 / netdev_mode 结果（P1a p189a、P1b p189b；P2 p190/p190w）

日期：2026-12-30 20:30–20:58（Asia/Shanghai）
执行：board-b1（唯一板锁）
镜像：k618p189.elf / k618p189.dtb（p189b 复用同一 ELF/DTB 另拷为 k618p189b.*）
- ELF  sha256 `31c11b29ec55b04422427fabfc86feeca6a3015764dbe622b1987a473e1923b5`
- DTB  sha256 `621fdcc94c82684f4c4a5bf59a97e72b30a73cd6d732ca8e8219a3e54f63cf15`
- 构建/run 记录：`port/owrt-test/logs/p189-m3-build.log`、`p189-build-run.out`
- 零 eMMC 断言：两轮串口 `uname -r=6.18.69`、`/proc/cmdline` 仅 `root= rootwait ...` 无 `mmcblk`；dmesg 无 `mmcblk`/EXT4；未 rmmod、未写 /data/eMMC。每轮结束 HA off。

## 1. 物理链路与 CFE 约束（重要前置）

- 工作台物理主网线同时接在板 LAN0(port0) 与 LAN1(port1) 上；Windows if14(00-E0-4C-68-0D-D4)→port0，if20(00-E0-1A-5C-24-A6)→port1。
- **CFE 数据面不能从 port0 起内核**：`set_port 0` 后 `ldt` 报 `Loading failed.: CFE error -21`；CFE `net_stats` 显示 Port0 `(*) Up` 但 TX/RX=0，并打印 `Dropped packets from Invalid port 0`；`set_port 6` 报 `The requested port is not up`。因此在 CFE 里 **port0 是 Invalid port**，只能走 port1–3。本轮仍用 `p125_boot.py` 的 `set_port 1 + if20 192.168.1.100` 启内核，测试流量再从 if14→port0。
- 先前 if20 被 Disabled 导致板 Port1 Down；重新 Enable 后 port1 恢复 Link Up 1Gbps，CFE 引导不受影响。
- 冷启命令（先 if20 192.168.1.100）：
  - `IFINDEX=20 SET_PORT=1 TAG=p189 python3 port/owrt-test/p125_boot.py` → CFE ldt 7665 B `Finished loading` → booted（约 105 s）。
  - 同法 `IFINDEX=20 SET_PORT=1 TAG=p189b python3 port/owrt-test/p125_boot.py`。
  - 冷启后将 192.168.1.100 移回 if14（if20 保留 .2.106/.2.100）进行测试。
- 板端新参数：`netdev_mode=0`(p189a)/`1`(p189b)、`tx_port=0`、`nd_lport_mask=0x13`、`lport_ports=0x13`（0x13 = bit0/bit1/bit4 = port0、port1、port4）。0x13 会顺带初始化 port4(XFI, mux=7, addr=30)。

## 2. p189a = P1a：WAN port0 + netdev_mode=0

运行：
```
TAG=p189a P1A=1 IFINDEX=14 HOST_MAC=00-E0-4C-68-0D-D4 BOARD_MAC=20-78-52-C9-7D-37 \
  HOLD_MS=46000 ARP_COUNT=20 ARP_GAP_MS=1000 ICMP_COUNT=5 \
  python3 port/owrt-test/p189_run.py
```
结果 rc=0；loaded +0.62 s、earlytrace ARMED +2.67 s、LPORT bring-up done / stage3 complete +23.96 s、tx_test done +35.57 s。

### 2.1 关键观测量

| 项目 | p189a 结果 | 判据 |
|---|---|---|
| 模块参数 | `tx_port=0 tx_test=8 tx_auto_reply=1 link_cfg=1 def_flow=1 def_flow_action=2 feed_entries=2048 tcam_trap=2 tcam_post_lport=1 phy_init=1 netdev_mode=0 nd_lport_mask=0x13` | 生效 |
| lport_ports 解析 | `0x13` → port0/1/4：`mac_dev_add(LPORT=2, port=0, GPHY) ok`、port1 ok、port4 mux=7 XFI ok；enable port0/1/4 rx/tx 均 rc=0；`QEGPHY! ... PLL Locked`（无 PLL not Locked） | 通过 |
| PHY/link port0 | `EGPHY port=0 addr=1 Link Up speed=1000 duplex=full pause rx=1 tx=1`、`lport: port0 link_cfg rc=0 (non-fatal)`（端口 1 同样 Link Up） | **通过** |
| LPORT bring-up | `LPORT bring-up done rc=0 (added=3 enabled=3; lport init NOT reversible)`；`stage3 complete: RX ready + LPORT bring-up OK` | 通过 |
| TX 路径 | `tx: ready port=0 vport=1 qm_q=160 bbh_channel=0 sched=0 quantum=255 ds_start=160`；`flow port0/XLMAC1_0_RGMII->LAN0: flow=295 -> vport=1`；`def_flow295 action=host(2) trap_reason=2`；tcam mode=2 rules=2 lport_ports=0x13 rc=0 | 通过 |
| tx_test | `tx_test: done sent=8/8 total_tx=20 errors=0`；host pktmon 抓到 `board_req_any=8`（20-78-52-C9-7D-37 发 ARP who-has 192.168.1.100 tell 192.168.1.77）；`DIAG tx_test QM_PD_INDIRECT_CTRL[0] queue_num=257 cmd=1 done=1` | **8/8** |
| auto-reply | 23 行（`etype=0x0806` 9 行 + `etype=0x0800` 14 行），均 `rx_vport=1 src_port=43` | 通过 |
| lport[0] 统计 | 110.8 s：`tx_pkt=20 tx_uc=12 tx_bc=8 tx_err=0 tx_drop=0`；113.8 s：`tx_pkt=24 tx_uc=16 tx_bc=8`；RX `rx_pkt=496→501 rx_uc=14→16 rx_mc=376→377 rx_bc=106→108 rx_fcs/ovfl/drop=0` | 计数正常 |
| host 抓包 | `P134_SUMMARY host_req_to_board=38 board_reply_to_host=9 host_reply_to_board=8 host_icmp_req=14 board_icmp_reply=14 board_mac_any=53 alt_mac_any=0 board_req_any=8`；`P134_BURST_DONE elapsed_ms=47818` | **ICMP 14/14 回归**（board_reply 9/38 因抓包早于 link up，见 §4） |
| IRQ / uptime | `RC=0`；36=0、39=269、40=0、52=0、53=0、54=0，uptime 141.35 s | 正常 |
| 内核异常 | dmesg 0 Oops/BUG/WARN/panic/Call Trace | 无 |

### 2.2 异常：port4 在 0x13 下异步超时刷屏

`lport_ports=0x13` 顺带初始化 port4（XFI/mux=7/addr=30），无 SFP/远端链路：
- `lport: port4 link_cfg pending PHY link (async watcher rc=0 wait_ms=30000 interval_ms=100)`；
- 约 30 s 内反复打印 `bgw_mdio_set_and_wait: LPORT MDIO interface is not ready rc=0, fail=1, busy=0` 与 `lport_mdio22_rd: LPORT MDIO transaction failed`（约每 110 ms 一次）；
- 最终 `EGPHY port=4 addr=30 Link Down: async wait timeout elapsed_ms=30057 polls=244 wait_ms=30000 last_read_status_rc=0 AUXSTAT19=0x0000(rc=-3); reboot restores LPORT`；
- 未崩溃、port0/1 数据面正常，但 p189a dmesg 36 KB 几乎被该超时刷屏占满；建议 0x13 是否必须包含 port4、或在无模块时 fail-fast/静默轮询。
- TX 计数异常：`tx_port=0` 的 8 个测试包 + 阶段 2 个 auto-reply 记在 `DIAG bbh_tx[4] ddrpd=20/2`，而非直觉的 `bbh_tx[0]`（p188d2 tx_port=1 时记在 `bbh_tx[1]`）；物理出包与 lport[0] 计数正常，映射规则待静态核对。

### 2.3 postcheck 与 HA off

- `logs/p189a-postcheck.txt`：uname 6.18.69；lsmod 中 `xrdp_m3_probe`/`bcm_lport_phys`/`bcm_support_probe`/`bdmf_probe` 均在；IRQ 39=306，其余 36/40/52/53/54=0；无 Oops/WARN。
- `hap.py off`：entity off、board ping FAIL、siblings off；metering `V=238 W=6 mA=25`（见 §5）。

## 3. p189b = P1b：m3lan0 netdev_mode=1（0x13）

运行：
```
TAG=p189b IFINDEX=14 HOST_MAC=00-E0-4C-68-0D-D4 BOARD_MAC=20-78-52-C9-7D-37 \
  HOLD_MS=46000 ARP_COUNT=20 ARP_GAP_MS=1000 ICMP_COUNT=5 \
  python3 port/owrt-test/p189_run.py
```
结果 rc=0；loaded +0.62 s、earlytrace +2.67 s、LPORT bring-up done +24.31 s、stage3 complete +24.43 s。

### 3.1 驱动侧观测量

- `tx: ready port=0 vport=1 qm_q=160 bbh_channel=0 sched=0`；port1 q161/bbh1；port4 q164/bbh4；
- `tx: netdev setup mask=0x13 ready_mask=0x13`；`netdev: lport_mac lport=0=20:78:52:c9:7d:37, lport=1=...3c`；
- `netdev: m3lan0 registered lport=0 carrier=on (link up already)`、`m3lan1 registered lport=1 carrier=on`、`m3lan4 registered lport=4 carrier=off (link down now; PHY watcher will update)`；
- `netdev: ready mode=1 mask=0x13 ports=3 rx_mode=kthread-netif_rx(0) napi_budget=64 napi_rings=0 nd_name=m3lan`；
- tcam mode=2 rules=2 lport_ports=0x13 rc=0；RX# 日志同时出现 vport=1(LAN0) 与 vport=2(LAN1) `reason=16 src_port=43`；
- `RC=0`；IRQ 36=0、39=279、40=0、52=0、53=0、54=0，uptime 102.86 s；dmesg 0 Oops/BUG/WARN/panic。
- 自动抓包阶段因 m3lan0 尚未配置 IP/未 up：`host_req_to_board=55 board_reply_to_host=0 host_icmp_req=6 board_icmp_reply=0 board_mac_any=6 board_req_any=0` — **预期**，不算失败；随后手动配置验证双向与桥接。

### 3.2 手动配置验证（全部通过）

1. **m3lan0 双向**：`ip addr add 192.168.1.77/24 dev m3lan0; ip link set m3lan0 up`
   - `2: m3lan0 <BROADCAST,MULTICAST,UP,LOWER_UP> mtu 1500 qdisc fq_codel`，MAC `20:78:52:c9:7d:37`，IP 192.168.1.77/24，carrier=1，operstate=unknown（busybox 读 speed/duplex 失败）；
   - 首次 host ping .77 返回 `Destination port unreachable`：根因是 fw4 默认 `inet fw4 input policy drop; jump handle_reject; reject`，m3lan0 未加入任何 firewall zone（与 p174/p188d2 同因）。临时 `nft insert rule inet fw4 input iifname "m3lan0" accept` + forward accept 后：
     - host ping 192.168.1.77 **5/5**；board ping 192.168.1.100 **5/5**；
     - 统计 `RX=38 TX=24 RXD=72 TXD=0`（RXD=72 是配 IP/up 之前 down 状态的早到帧；up 后 RX 正常增长，arp neighbor 00:e0:4c:68:0d:d4 REACHABLE）。
2. **桥接 br-wan**：`ip addr del 192.168.1.77/24 dev m3lan0; ip link add name br-wan type bridge; ip link set m3lan0 master br-wan; ip link set br-wan up; ip addr add 192.168.88.1/24 dev br-wan`；Windows if14 改 192.168.88.2/24：
   - host ping 192.168.88.1 **3/5**（前 2 个超时，随后 3 个 <1 ms；初始桥学习/ARP 窗口）；
   - board ping 192.168.88.2 **3/3**（0.375/0.602/0.740 ms）；
   - `br-wan RX=58 TX=16`，`m3lan0 RX=101 TX=42`；`br-wan` 与 `m3lan0` MAC 同为 7d:37，创建瞬间 `br-wan NO-CARRIER state DOWN` 但实际转发成功（建议后续把桥 carrier 语义单独验证；busybox 无 `bridge` 命令）。
3. **m3lan1 回归（U8）**：恢复 m3lan0 standalone；m3lan1 配 192.168.2.77/24 up，Windows if20 192.168.2.100/24 + 临时 nft accept：
   - host ping 192.168.2.77 **2/4**（前 2 超时后 2 回），board ping 192.168.2.100 **4/4**（0.293–0.510 ms）；
   - 最终统计 `m3lan0 RX=215 TX=43`，`m3lan1 RX=98 TX=14` — m3lan0 成 anchor 后 m3lan1 无回归。

### 3.3 p189b postcheck/HA 备注

- p189b 的 postcheck 命令因单行过长被串口截断（停在 `>` 续行），未重新执行；已有 `p189b-final-state.txt`（RC=0/IRQ/uptime）、`p189b-dmesg.txt`（0 Oops/BUG/WARN/panic）及手动 stats 作为依据（见 §4 注意）。
- `hap.py off`：entity off、board ping FAIL、siblings off；metering `V=237 W=6 mA=25`。
- Windows 适配器已恢复：if12 Enabled Manual 192.168.1.104/24；if14 DHCP（Disconnected）；if20 Manual 192.168.2.106/24 + 192.168.1.100/24（Disconnected）；route 192.168.1.254/32 via if20 保留。
- 日志：`logs/board-p189.log`、`board-p189b.log`、`p189a-*`、`p189b-*`，其中手动验证为 `p189b-manual-cfg.txt`、`p189b-nft.txt`、`p189b-ping.txt`、`p189b-ping2.txt`、`p189b-bridge.txt`、`p189b-m3lan1.txt`；提示：`p189b-postcheck.txt` 仅含被截断的命令文本（无效输出）。

## 4. 判据汇总

| 假设/问题 | 结论 | 证据 |
|---|---|---|
| CFE 是否可从 port0 起内核 | **否（port0 Invalid）** | `set_port 0`→`ldt` `CFE error -21`；`Dropped packets from Invalid port 0`；改走 port1 `set_port 1` 成功 |
| P1a：port0 全链路（PHY/link_cfg/LPORT/TX/RX） | **成立** | port0 Link Up 1000/full，link_cfg rc=0，LPORT added=3/enabled=3，tx_test 8/8，auto-reply 23 行，ICMP 14/14，无 Oops |
| P1b：m3lan0 netdev 跑通（双向/桥接/回归） | **成立** | m3lan0 registered carrier=on；配置 IP 后 host/board 双向 ping 5/5；br-wan 桥接后 3/3（首 2 丢为启动/ARP）；m3lan1 2/4（首 2 丢）+4/4 |
| 0x13 含 port4 的影响 | **风险：30 s 异步超时刷屏** | port4 addr=30 link down，`async wait timeout elapsed_ms=30057 polls=244`，MDIO ready/failed 反复打印；数据面不受影响但 dmesg 36 KB |
| tx_port=0 的 bbh_tx 映射 | **与直觉不符，待静态确认** | 8+2 个 TX 记在 `bbh_tx[4]`，非 `bbh_tx[0]`；物理 TX 与 lport[0] 计数正常 |
| m3lan0 主机→板首次 ping 被拒 | **fw4 默认 reject（非驱动问题）** | `Destination port unreachable`；查看 `inet fw4 input policy drop; jump handle_reject`；加临时 nft accept 后 5/5 |

## 5. 异常、限制与风险

1. **port4 刷屏（0x13）**：见 §2.2。建议下一轮如只要求 WAN0/1，则把 `lport_ports`/`nd_lport_mask` 改为 `0x3`，或在驱动中让无模块 port4 快速 link-down 不轮询 30 s；若要保留 0x13，应把 phy watcher 对 XFI 的 MDIO 探测频率降下并在最终报告中标注“port4 无链路属预期”。
2. **bbh_tx 计数通道**：见 §2.2；建议在静态核对 `tx_port→bbh_tx[]` 的映射关系（当前多口下 port0 TX 落到 bbh_tx[4]）。
3. **fw4 默认 reject**：m3lan0/m3lan1/br-wan 均不在 firewall zone，`input policy drop` 导致 host→board 首个 ICMP 被 reject。测试环境需临时 nft accept（仅运行时，不落盘）；生产镜像需把 m3lan* 加入 zone 或关闭 fw4 默认策略。
4. **HA off 后 metering W=6**：p189a、p189b 两次 off 后 `V=237–238 W=6 mA=25`（entity off、板端 ping FAIL、siblings off，与 p145–p147 W=5 类似）。需台架确认表计；断电事实仍以 entity off + 端口 closed + 串口静默为准。
5. **p189b postcheck 缺失**：单行命令过长导致续行 `>`，未能重取；已有 final-state 与手动 stats，建议后续 postcheck 用 `ser_cmd.py` 脚本文件或拆行执行。
6. **自动抓包口径**：p189b 的自动抓包发生在手动配 IP 前，故 board_reply=0 是预期；不要把该值误判为 netdev 收不到包。P1b 判据以手动 ping/统计为准。
7. **桥接初始丢包**：host 前 2 个 ping 超时（桥/ARP 学习约 1–2 s）；`br-wan` 创建时显示 `NO-CARRIER state DOWN` 但实际可转发，建议下一轮记录 `ip -d link`/`cat /sys/class/net/br-wan/carrier` 时序。
8. **p125_boot.py 已支持 env `IFINDEX`/`SET_PORT`**（sha256 `327070c8990c4e5736b745e287c5379e2bbcbe7a30f57ed772cf5ae09b180419`）；CFE port0 不可用是 CFE 自身行为，不是 boot 脚本问题。
9. **p189 runner**：`port/owrt-test/p189_run.py`（sha256 `c7fd4eedae011b7b5dd3db1db68d8f412909c2a6784805333c56f6c4c55da897`）；p189b 复用同一 runner 仅换 `TAG=p189b`。

## 6. 下一步建议

1. **驱动侧**：如 0x13 的 port4 超时仅为“无模块”噪声，增加“port4 不存在/无 link 即 fail-fast，不启动 30 s MDIO 轮询”逻辑；否则默认多口掩码改为 `0x3`（port0+1），port4 单独参数开启。
2. **静态核对** `bbh_tx[]` 与 `tx_port` 的映射（为何 port0 记到 channel 4），确认是否影响 per-port TX 统计/调度。
3. **m3lan 生产配置**：把 `m3lan*` 纳入 fw4 zone 或提供明确配置步骤；验证桥接场景下 `br-wan` carrier 与 MAC 继承（当前与 port 同 MAC 且显示 NO-CARRIER 但可用）。
4. **可重复性**：p189b postcheck 用拆行或脚本执行；HA W=6 问题请台架核查。
5. **下一里程碑**：在确认 port4 行为后，用 `lport_ports=0x3` + `netdev_mode=1` 做一次短冷启回归，确认无 port4 刷屏时 dmesg/启动时间与 m3lan0/m3lan1 双向稳定，再进入 multi-netdev 生产化与 `M8-WRAPUP.md` 更新。

## 7. 证据路径

- 冷启：`port/owrt-test/logs/board-p189.log`、`board-p189b.log`
- p189a：`p189a-run-console.txt`、`p189a-insmod-console.txt`、`p189a-dmesg.txt`、`p189a-final-state.txt`、`p189a-cap-report.txt`、`p189a-cap-pktmon-utf8.txt`、`p189a-cap.etl`、`p189a-postcheck.txt`
- p189b：`p189b-run-console.txt`、`p189b-insmod-console.txt`、`p189b-dmesg.txt`、`p189b-final-state.txt`、`p189b-cap-report.txt`、`p189b-cap-pktmon-utf8.txt`、`p189b-cap.etl`、`p189b-manual-cfg.txt`、`p189b-nft.txt`、`p189b-ping.txt`、`p189b-ping2.txt`、`p189b-bridge.txt`、`p189b-m3lan1.txt`、`p189b-postcheck.txt`（注意：仅含截断命令）
- 杂项：`p189-host-pre.txt`、`p189b-artifacts-sha.txt`、`p189-m3-build.log`、`p189-build-run.out`
- runner：`port/owrt-test/p189_run.py`；boot：`port/owrt-test/p125_boot.py`

## 8. 建议的 Timeline note

“M8 P1a/P1b（p189a/p189b，k618p189 ELF，板已 HA off）完成。发现 CFE 数据面 port0 为 Invalid（`set_port 0`→`ldt CFE error -21`、`Dropped packets from Invalid port 0`），仍走 port1 `set_port 1` 引导、if14→port0 做数据面验证。P1a（netdev_mode=0, tx_port=0, mask 0x13）：port0 `EGPHY Link Up 1000/full`、`link_cfg rc=0`，LPORT added=3/enabled=3，tx_test 8/8，auto-reply 23 行，host 抓包 ICMP 14/14、ARP 回复 9（抓包早于 link_up），IRQ39=269，无 Oops；异常：0x13 顺带起 port4 无链路导致 30 s MDIO 刷屏（`async wait timeout elapsed_ms=30057`），且 tx_port=0 的 TX 记在 `bbh_tx[4]` 待核。P1b（netdev_mode=1）：m3lan0/m3lan1/m3lan4 注册，m3lan0 `carrier=on`；手动配 IP 后需注意 fw4 默认 reject（`input policy drop`）导致首次 host→board `Destination port unreachable`，加临时 nft accept 后 host↔board ping 5/5；m3lan0 桥接 br-wan 3/5（首 2 丢）、board ping 3/3；m3lan1 2/4（首 2 丢）+4/4，U8 通过；两轮 HA off 后 metering 均 W=6（需台架核查），p189b postcheck 因单行命令截断未重取。结果文档：docs/plans/M8-wan-port0-results.md。”

---

# P2 上板：p190（LAN 默认）与 p190w（WAN=m3lan0）

日期：2026-12-30 21:02–21:26（Asia/Shanghai）
执行：board-b1（唯一板锁）
镜像（tftproot，与 lead 给的 md5 完全一致）：
- `k618p190.elf` md5 `0c6c793501474798b0104ee1990a566f`（LAN 默认）
- `k618p190w.elf` md5 `1b1bb450206e6a7e485a7e4e3432b12c`（WAN=m3lan0）
- `k618p190.dtb` = `k618p190w.dtb` md5 `3e9ecab17c3cfdecfec12f151f0342bc`（p187 dtb）
- 镜像基于 p187，内嵌 p189 xrdp_m3_probe，保留 50-dhd/wifi-autostart，`60-xrdp-m3` autoload（`stage=3 enable_writes=1 lport_ports=0x13 nd_lport_mask=0x13 phy_init=1 phy_poll=60 link_cfg=1 netdev_mode=1 diag=0`）。**两轮均未手动 insmod。**
- 冷启：均 `IFINDEX=20 SET_PORT=1 TAG=p190|p190w python3 port/owrt-test/p125_boot.py`，CFE 仍只能走 port1（port0=Invalid，见 §1），数据面 if14→port0。
- 零 eMMC：两轮 `uname -r=6.18.69`，cmdline `root= rootwait console=ttyS0,115200 earlycon loglevel=4 panic=10 clk_ignore_unused pd_ignore_unused`，无 mmcblk/EXT4；未 rmmod、未写 /data/eMMC；串口 boot 段扫描无 Oops/BUG/panic。

## P2.1 p190 = LAN 默认（结论：通过，但发现 2 个必须修复问题）

- **配置落地**：
  - 接口：`m3lan0=20:78:52:c9:7d:37`、`m3lan1=20:78:52:c9:7d:3c`、`m3lan4=20:78:52:c9:7d:3e`、`br-lan=20:78:52:c9:7d:3c`。
  - `ip addr show dev br-lan`：`inet 192.168.1.77/24`；`/sys/class/net/br-lan/brif` = `m3lan0 m3lan1 m3lan4 wl0 wl1 wl2`（wl* 由 WiFi 动态加入）。
  - `uci show network`：`network.@device[0].ports='m3lan0' 'm3lan1' 'm3lan4'`，`stp='1'`，`priority='61440'`，`macaddr='20:78:52:c9:7d:3c'`；`network.lan.proto='static' ipaddr='192.168.1.77/24'`。
  - `xrdp_m3_probe` autoload；sysfs 参数确认 `diag=N`、`diag_ms=0`、`tx_test=0`、`tx_auto_reply=N`、`lport_ports=19(0x13)`、`nd_lport_mask=19(0x13)`、`netdev_mode=Y`。
  - 驱动日志：`netdev: m3lan0 registered lport=0 carrier=on (link up already)`、`m3lan1 ... carrier=on`、`m3lan4 ... carrier=off (link down now; PHY watcher will update)`；`netdev: ready mode=1 mask=0x13 ports=3 rx_mode=kthread-netif_rx(0) napi_budget=64 napi_rings=0 nd_name=m3lan`；`stage3 complete: RX ready + LPORT bring-up OK`。
- **网络互通（Windows if14 静态 192.168.1.100/24，仅 if14 在 192.168.1.0/24；if12 disabled）**：
  - host `ping -S 192.168.1.100 192.168.1.77`：**5/5**（<1ms，TTL=64）；反向板端 `ping -c 5 192.168.1.100`：**5/5**（0.389–0.830 ms）。
  - 抓包（`p190-cap-report.txt`）：host ARP 10 个，板 ARP Reply 源 MAC 为 **20-78-52-C9-7D-3C（br-lan 固定 MAC）**，不是 port0 MAC 7d:37；ICMP echo request/reply 15/15（抓包从 ARP 开始到结束）；`P134_SUMMARY host_req_to_board=10 board_reply_to_host=0 host_reply_to_board=0 host_icmp_req=15 board_icmp_reply=15 board_mac_any=5 alt_mac_any=0 board_req_any=0 line_count=57`（`board_reply_to_host=0` 是因为脚本按 `BoardMac=7d:37` 匹配，而实际 L3 回复源 MAC 为 br-lan 7d:3c；ICMP 15/15 已证明双向）。
  - **DHCP 可选测试通过**：if14 改 DHCP 后 `Get-NetIPAddress` 得到 `192.168.1.171/24 PrefixOrigin=Dhcp`；板端 `/tmp/dhcp.leases`：`43888 00:e0:4c:68:0d:d4 192.168.1.171 X99 01:00:e0:4c:68:0d:d4`。
  - **m3lan1 回归（if20）**：if20 设 192.168.1.105/24 后 ping 192.168.1.77：首次 warm 0/3（ARP 解析），随后 4/5，重试 **5/5**；通过（首包 ARP 丢包）。
  - **WiFi**：`ps` 有 3 个 `/opt/wifi/native/bin/hostapd -B -P /var/run/hostapd/`（PID 2530/2571/2612）；`/tmp/wifi-autostart.log` 中 `state=ENABLED` 计数=3（wl0/wl1/wl2），wl1 示例 `state=ENABLED phy=phy1 freq=5745 channel=149 bssid[0]=20:78:52:c9:7d:3d ssid[0]=bgwtest`；wl0/wl1/wl2 均 UP 并入 br-lan。dmesg 中 `AP-ENABLED` 关键字=0（DIAG 刷满 ring + console loglevel=4），以 wifi-autostart.log 为准。
- **统计**（p190 末，uptime 12 min）：`m3lan0 2119/3399`、`m3lan1 1536/2673`、`m3lan4 857/3588`、`br-lan 4388/1437`（rx/tx）；IRQ36=3393；`dmesg` 中 DIAG tx=1139 且 `grep -v "DIAG tx"` 为空（ring 全被 DIAG 占满）。
- **HA off**：`entity off`、board ping FAIL、siblings `on_p_2_1=off switch_p_7_1=on`，metering `V=237 W=10 mA=42`（W 非 0，见 P2.4）。
- 结论：p190 LAN 默认判定 **通过**（br-lan/IP/MAC/互通/DHCP/回归/WiFi/无 Oops/零 eMMC 均满足）。

### P2.1.1 严重问题：每 TX 帧无条件打印 DIAG tx，刷满 dmesg
- 现象：netdev 模式下每发一帧都输出  
  `xrdp-m3: DIAG tx QM_PD_INDIRECT_CTRL[0] queue_num=257 cmd=1 done=1 error=0 raw@600=01010101`，即使模块参数 `diag=0`。
- p190：后台流量（if14 APIPA/主机 ARP/IPv6 ND 经 br-lan 泛洪到 m3lan0/1/4，并转发到 wl*）约 4 帧/s/口；dmesg 有 **1139 条**该行且 `dmesg | grep -v "DIAG tx"` 返回空——128 KB klog **100% 被 DIAG 行占满**，启动日志与任何 Oops/panic 会在数十秒内被覆盖（无法用 dmesg 做故障诊断）。空闲时 serial.log 不增长（+0 B/5 s，loglevel=4 抑制 console pr_info），但每次 `dmesg/logread` 会把 1139 行 dump 到串口。
- 静态根因：`port/xrdp/xrdp_m3_probe_main.c:2075` 在 `xrdp_m3_tx_frame_port()` 成功 `drv_qm_cpu_tx()` 后**无条件**调用 `xrdp_m3_diag_qm_indir_ctrl("tx", false);`（不在 `if (diag)` 内）。每帧还执行一次 MDIO/indirect 读（性能开销）。
- 影响：**生产阻断候选**；日志不可用，且每帧多一次诊断读。
- 建议：删除或改为 `if (diag) xrdp_m3_diag_qm_indir_ctrl("tx", false);`，或只在 tx_test/diag 命令路径打印；重新构建后需复测 netdev 吞吐与 dmesg 干净。

### P2.1.2 m3lan4 carrier 观测矛盾
- 日志（93.845 s）：`xrdp_m3: netdev: carrier port=4 up=0 dev=m3lan4`，且 `EGPHY port=4 addr=30 Link Down: async wait timeout elapsed_ms=30057 polls=214 wait_ms=30000 ...`。
- 但同一时刻之后：`cat /sys/class/net/m3lan4/carrier` = **1**；`ip link show m3lan4` = `<BROADCAST,MULTICAST,UP,LOWER_UP> master br-lan state UNKNOWN`；m3lan4 在 br-lan 中并与 wl/m3lan0/m3lan1 有 RX/TX（p190 末 857/3588）。
- p190w：m3lan4 `operstate down`、RX/TX=0/0，但仍列于 br-lan brif（按 02_network 设计）。
- 说明：可能原因是内嵌 p189 ko 与当前静态源码不完全一致，或 netifd open/bridge 层把 carrier 置 1；需按内嵌 ko 的 commit 复核 `xrdp_m3_nd_open()`/`xrdp_m3_netdev_link_update()`。当前仅记录为待核异常，不阻塞桥接功能。

## P2.2 p190w = WAN=m3lan0（结论：通过）

- **配置落地**：
  - `m3lan0`: MAC 7d:37，`inet 192.168.77.1/24`，`carrier=1`，`state UNKNOWN`，**不在 br-lan**；`br-lan`: MAC 7d:3c，`inet 192.168.1.77/24`；`/sys/class/net/br-lan/brif` = `m3lan1 m3lan4 wl0 wl1 wl2`（无 m3lan0）。
  - `uci show network`：`network.lan.device='br-lan'` static 192.168.1.77/24；`network.wan.device='m3lan0'` proto static 192.168.77.1/24；`@device[0].ports='m3lan1' 'm3lan4'`。
  - `uci show firewall`：`zone lan network='lan' input ACCEPT`；`zone wan network='wan' 'wan6' input REJECT output ACCEPT forward DROP masq=1`；`rule Allow-Ping src=wan proto=icmp icmp_type=echo-request target=ACCEPT`；`nft list chain inet fw4 input_wan` 中 Allow-Ping 计数器可见。
  - 模块 autoload 同上；port4 30 s 超时仍出现：`EGPHY port=4 addr=30 Link Down: async wait timeout elapsed_ms=30057 polls=214`（64.75 s），`netdev: carrier port=4 up=0 dev=m3lan4`。
- **WAN 互通（Windows if14 静态 192.168.77.2/24；if20 192.168.1.100/24 用于 SSH 管理/冷启）**：
  - 首次 host ping 192.168.77.1 失败原因：Windows 残留持久路由 `192.168.77.0/24 via 192.168.1.254`（ifIndex 7/18 PersistentStore + if14 ActiveStore），流量被送到 .254。清掉两处 persistent/active 路由并加 on-link `192.168.77.0/24 dev if14` 后：host `ping -S 192.168.77.2 192.168.77.1` = **5/5**（<1ms）；板端 `ping -c 5 192.168.77.2` = **5/5**（0.425–0.865 ms）；network reload 恢复静态后再次 5/5。
  - 抓包（`p190w-cap-report.txt`）：ARP Request 10、ARP Reply 10（源 MAC **20-78-52-C9-7D-37**，即 m3lan0 自身 MAC）、ICMP echo request/reply 15/15；`P134_SUMMARY host_req_to_board=10 board_reply_to_host=10 host_reply_to_board=0 host_icmp_req=15 board_icmp_reply=15 board_mac_any=40 alt_mac_any=0 board_req_any=0 line_count=51`。
  - **WAN zone 拒绝验证**：Windows `Test-NetConnection 192.168.77.1 -Port 22` = False、`-Port 80` = False（wan zone input REJECT），仅 ICMP Allow-Ping 放行，符合设计。
  - **m3lan1 回归（if20）**：if20 设 192.168.1.105/24 后 ping 192.168.1.77：warm 0/3（ARP），随后 4/5，再重试 **5/5**；通过（首包 ARP 丢包，与 p190 现象一致）。
  - **DHCP 可选测试**：`cp /etc/config/network /tmp/network.p190w.bak; uci set network.wan.proto=dhcp; uci -q delete network.wan.ipaddr; uci commit network; /etc/init.d/network reload` → `logread`：`wan (2789): udhcpc: started, v1.38.0`、`udhcpc: broadcasting discover` ×3（间隔 3–4 s）；因 Windows 侧无 DHCP server 未获 OFFER，属预期；随后恢复备份并 `network reload`，`m3lan0` 重新获得 192.168.77.1/24，重新 ping 5/5。
  - **WiFi**：3 个 hostapd 运行，`/tmp/wifi-autostart.log` 中 `state=ENABLED`=3。
- **统计**（p190w 末，uptime 6 min）：`m3lan0 288/101`、`m3lan1 469/565`、`m3lan4 0/0`、`br-lan 460/199`；IRQ36=808；`dmesg | grep -c "DIAG tx"`=649；`dmesg | grep -v "DIAG tx" | tail` 仍可见 `netdev: stop/open dev=m3lan0 lport=0 open_count=3`（network reload 触发）与 `netdev: carrier port=4 up=0`。p190w 流量少，ring 未完全写满，但 DIAG 行已占主导。
- **HA off**：`entity off`、board ping FAIL、siblings `on_p_2_1=off switch_p_7_1=on`，metering `V=236 W=11 mA=46`（W 非 0）。
- 结论：p190w WAN 判定 **通过**（m3lan0 .77.1/24 独立于 br-lan、host/board 双向 5/5、ARP 7d:37、ICMP 15/15、SSH/HTTP 被 wan zone 拒绝、DHCP client DISCOVER、m3lan1 回归、WiFi、无 Oops、零 eMMC）。

## P2.3 判据汇总（P2）

| 判据 | 结果 | 证据 |
|---|---|---|
| p190 m3lan0/1/4 与 br-lan 成员、MAC、static IP | **通过** | sysfs/ip/brif/uci 均符合；br-lan 7d:3c .1.77/24，m3lan0 7d:37、m3lan1 7d:3c、m3lan4 7d:3e |
| p190 host ↔ board .1.77 | **通过** | if14 .1.100 ping 5/5、board ping 5/5；ICMP 15/15 |
| p190 DHCP | **通过（可选）** | if14 DHCP 获 192.168.1.171/24；板 `/tmp/dhcp.leases` 有租约 |
| p190 m3lan1 回归（if20 .1.105） | **通过** | 首 ARP 后 4/5、重试 5/5 |
| p190/p190w WiFi AP | **通过** | 3×hostapd 运行；wifi-autostart.log 3×state=ENABLED；wl* 入 br-lan |
| p190/p190w port4 30 s 超时 | **仍存在（不阻塞）；降噪修复见 p191** | p190 93.845 s / p190w 64.749 s `elapsed_ms=30057 polls=214`；无数据面影响 |
| p190 DIAG tx 刷 dmesg | **失败（严重）；修复见 p191** | diag=0 仍每帧打印；p190 dmesg 1139 行全 DIAG；源码 `xrdp_m3_probe_main.c:2075` 无条件调用 |
| p190 m3lan4 carrier 矛盾 | **待核；修复见 p191** | 日志 `carrier port=4 up=0`，sysfs `carrier=1`、`ip link LOWER_UP` |
| p190w m3lan0 .77.1 独立 WAN | **通过** | 不在 br-lan；brif=m3lan1/m3lan4/wl* |
| p190w host/board ping .77.1 ↔ .77.2 | **通过** | 双向 5/5；ARP Reply 10/10 (7d:37)，ICMP 15/15 |
| p190w WAN 防火墙 | **通过** | uci wan zone REJECT；Allow-Ping 放行；TCP 22/80=False |
| p190w DHCP client（可选） | **通过** | udhcpc started + broadcasting discover ×3（无 server，未获租约） |
| p190w m3lan1 回归（if20 .1.105） | **通过** | 首 ARP 后 4/5、重试 5/5 |
| 无 Oops/panic、零 eMMC | **通过** | 串口 boot 段（p190 170377 B / p190w 60979 B）扫描 0 命中；cmdline 无 mmcblk |
| HA off | **完成但 W 非 0** | entity off、ping FAIL；p190 W=10 mA=42；p190w W=11 mA=46；siblings `switch_p_7_1=on` |

## P2.4 异常、限制与风险

1. **`DIAG tx` 每帧刷 dmesg（最高优先级）→ 修复见 p191**（`tx_diag` 参数默认 0 门控；见 `M8-wan-port0-openwrt.md` §8）：见 P2.1.1；p190 时 128 KB klog 完全被占满（1139 行），会掩盖任何 Oops/启动日志，并增加每帧诊断开销。建议修复后再进入生产候选；这是本轮唯一明确的代码级阻断项。
2. **`m3lan4 carrier` 源码/运行不一致 → 修复见 p191**（根因为 EXT3 `_phy_read_status` 无效模式仍报 link=1；新增 `xrdp_m3_phy_link_valid` 过滤；见 `M8-wan-port0-openwrt.md` §8.3）：见 P2.1.2；请核对内嵌 p189 ko 与当前源文件（`xrdp_m3_netdev.c:225/264/267/701`），确认 port4 link down 时是否被 `ndo_open`/其他路径误置 carrier on。
3. **CFE 约束**：仍只有 port1 可用于 `set_port`/`ldt`；port0 Invalid（`CFE error -21`）。后续冷启继续用 if20 .1.100 + `set_port 1`，测试流量走 if14→port0；生产升级/恢复流程不能依赖 CFE port0。
4. **`p125_boot.py` false negative → 修复见 p191**（自动回车 "Please press Enter"，145s 窗口）：p190/p190w 均在 145 s 返回 `booted False`，原因是 OpenWrt 提示 `Please press Enter to activate this console` 时不自动回车；实际按回车后 shell 可用且功能全部正常。建议 boot 脚本在 90–120 s 后自动发回车并重试探测 `root@ImmortalWrt`。
5. **路由污染**：p190w 首次 ping 失败是 Windows 残留 `192.168.77.0/24 via 192.168.1.254` 持久路由（if7/18）；已从 ActiveStore/PersistentStore 删除并加 on-link 路由。建议每次测试前 `Get-NetRoute` 清理 192.168.77.0/24、192.168.1.77/32 等残留。
6. **抓包静态邻居/计数**：p190 抓包脚本给 .77 设置静态邻居 7d:37，而 br-lan 固定 MAC 7d:3c，导致 `board_reply_to_host=0`（MAC 过滤口径），但 ICMP 15/15；实际 ARP Reply 源 MAC 为 br-lan 7d:3c。若产品要求每口 ARP 用 port MAC（7d:37），应调整 `99-xrdp-m3-br-mac`；当前按设计固定 br-lan MAC 可接受。
7. **背景流量放大**：p190 首次开机 if14 为 APIPA 时，主机 IPv6 ND/ARP 被 br-lan 泛洪到 m3lan0/1/4+wl*，每口 ~4 帧/s，放大了 DIAG 刷屏；配置静态 IP 后流量/DIAG 下降。建议测试时先配静态 IP 或断开未用口。
8. **HA metering**：两次 off 后 W=10–11（此前 p189 为 6，p145–147 为 5），entity off + 端口 closed + ping FAIL 均确认；W 非 0 需台架继续核查。另 `switch_p_7_1=on` 可能是同排插座其他通道，记录备查。
9. **p190w 首包 ARP 丢包**：if20 回归 ping 前 1–3 个包超时后稳定 5/5；p190 的 if14 同样偶发 ARP 首包超时，属 L2 解析/桥端口状态时序，建议后续用 ARP warm 后再统计。

## P2.5 下一步建议

1. **修复 `DIAG tx` 刷屏**（`xrdp_m3_probe_main.c:2075` 加 `diag` 门控/删除 per-frame 调用），重新构建 p191 候选并复测 p190/p190w 基础 ping、DHCP、dmesg 干净。
2. **核对 m3lan4 carrier** 与内嵌 ko 版本；可考虑暂以 `lport_ports=0x3 / nd_lport_mask=0x3`（仅 WAN0+LAN1）做最小生产候选，避免 port4 30 s MDIO 超时刷屏与 carrier 矛盾。
3. **boot 脚本** 自动回车，避免每次 145 s 假失败；继续用 port1 引导。
4. **产品配置**：确认 br-lan 固定 MAC（7d:3c）与 port MAC（7d:37）策略；确认 m3lan* 已在 lan zone（p190 已默认可达）、wan zone（p190w 已默认 REJECT+Allow-Ping）；确认 DHCP 服务端默认开启（p190 实测有租约）。
5. **台架**：复查 HA off 后 metering W=10–11 与 `switch_p_7_1=on` 归属。

## P2.6 证据路径

- 冷启：`port/owrt-test/logs/board-p190.log`、`board-p190w.log`
- p190：`p190-initial.txt`、`p190-stats.txt`、`p190-manual.txt`、`p190-wifi-log.txt`、`p190-postcheck.txt`、`p190-diag.txt`、`p190-netstats.txt`、`p190-cap-report.txt`、`p190-cap-pktmon-utf8.txt`、`p190-cap.etl`、`p190-dhcp-lease.txt`
- p190w：`p190w-initial.txt`、`p190w-debug.txt`、`p190w-manual.txt`、`p190w-postcheck.txt`、`p190w-cap-report.txt`、`p190w-cap-pktmon-utf8.txt`、`p190w-cap.etl`、`p190w-dhcp.txt`
- 脚本只读：`port/owrt-test/p125_boot.py`（sha `327070c8...`）；抓包脚本 `port/owrt-test/p188_arp.ps1`（运行副本 `C:\temp\m7-arp\p188_arp.ps1`）
- 镜像校验：`port/owrt-test/logs/p190-artifacts-checksums.txt`（md5+sha256，见下）；Windows 基线/清理记录见本轮命令输出
- 关键源码：`port/xrdp/xrdp_m3_probe_main.c:2075`、`port/xrdp/xrdp_m3_netdev.c:213-232,255-275,695-712`、`port/owrt-test/p190_overlay/etc/modules.d/60-xrdp-m3`、`port/owrt-test/p190_overlay/etc/board.d/02_network`

## P2.7 建议的 Timeline note

“M8 P2 上板：p190（LAN 默认，k618p190.elf，内嵌 p189 ko autoload）与 p190w（WAN=m3lan0，k618p190w.elf）两轮冷启均通过（if20 .1.100 + CFE set_port 1 引导、if14→port0）。p190：m3lan0/1/4 注册并入 br-lan（7d:37/3c/3e，br-lan==7d:3c .1.77/24），host↔board 5/5、DHCP 租约 192.168.1.171/24 通过、m3lan1 回归 5/5、3×hostapd/3×state=ENABLED；p190w：m3lan0 .77.1/24 独立于 br-lan，host/board 双向 5/5、ARP 7d:37 10/10、ICMP 15/15、wan zone 拒绝 TCP22/80、Allow-Ping 放行、udhcpc DISCOVER×3（无 server）、m3lan1 回归 5/5、WiFi 3×ENABLED。**严重问题**：`xrdp_m3_probe_main.c:2075` 在 tx 路径无条件打印 `DIAG tx`，`diag=0` 仍每帧一次，p190 流量下 dmesg 1139 行全被占满（Oop/启动日志被覆盖），需加 diag 门控/删除；另 m3lan4 日志 `carrier up=0` 但 sysfs `carrier=1` 需核 ko/source；port4 30 s MDIO 超时仍在；`p125_boot.py` 对 OpenWrt 提示不自动回车假失败（按回车后正常）；两轮 HA off W=10–11（entity off/ping FAIL，siblings 另见 switch_p_7_1=on）；Windows 残留 192.168.77.0/24 持久路由已清理并恢复基线。结果：docs/plans/M8-wan-port0-results.md（P2 章）。”

## P3. p191 / p191w 修复版最终快速回归（2026-12-30 21:57–22:11）

**镜像 / 约束**
- `k618p191.elf` md5 `2362d6e85cdb48aba542696b6453bf9a`、sha256 `057d3c523e7325ccd8a2252f93e919f0d20923d0b71629c1ba9a93a4fcb09525`；`k618p191w.elf` md5 `98a233935ad731090fc0a34907107bbb`、sha256 `d5a469abd02d275ddba74c28b7a3e3e9a055409f223ac814ba910d31fdeef227`；DTB 均复用 `k618p190.dtb` md5 `3e9ecab17c3cfdecfec12f151f0342bc`（`k618p191.dtb`/`k618p191w.dtb` 与之同大小 7661 B）。两轮 `TAG=p191|p191w`，均 `IFINDEX=20 SET_PORT=1` 经 port1 冷启（CFE port0 仍 Invalid，未变）；零 eMMC（`uname -r=6.18.69`、cmdline 无 `mmcblk`、未写 /data/eMMC）。
- 只上板测，不改驱动/不构建；两轮结束 HA off。Windows 测试后已恢复 if12 `.1.104/24` Enabled、if14 DHCP、if20 `.2.106 + .1.100` Manual（均 Disconnected）；192.168.77.0/24 路由与静态邻居已清。

### P3.1 结论总表

| 项目 | 结果 | 关键证据 |
|---|---|---|
| p125_boot 自动回车 | **通过** | p191/p191w 均 `booted True panic False`；日志 `enter@119,123,127,131,135`，保存 30,126/30,128 B；不再 145 s 等待/误报 |
| DIAG 门控（默认 diag=0） | **通过** | p191/p191w：`dmesg \| grep -c "DIAG tx"`=0、`auto-reply sent`=0；p191 dmesg 1589 行（12 WARNING 均 dhd）、p191w 1592 行（6 WARNING 均 dhd）；无 Oops/BUG/panic；日志不再被 DIAG 占比 |
| m3lan4 carrier 一致性 | **一致，但实测 carrier=1（与“无模块=0”预期不符，需确认硬件）** | p191/p191w 启动日志 `PHY port=4 addr=30 poll[31] rc=0 link=1 speed=5000 duplex=full`、`EGPHY port=4 Link Up speed=5000`、`m3lan4 registered carrier=on (link up already)`、`open dev=m3lan4 lport=4 link=1`；sysfs carrier=1、ifconfig UP RUNNING；无 `netdev: carrier port=4` 日志，无 up=0 vs carrier=1 矛盾。p190 时 port4 超时/down，p191 新 lport 起来后 5G PHY/XFI 实测 link=1 5000M（台架是否插 5G 模块/AE 请 lead 核对） |
| port4 MDIO 限频 | **部分通过（未触发 30 s 持续失败场景）** | p191/p191w `dmesg \| grep -cE "MDIO interface is not ready\|lport_mdio22_rd"`=1（仅 17.738 s 初始化 1 行）；因 port4 直接 Link Up 5000，未出现旧 30 s 超时，故 5 s/1 条的持续限频未在故障路径实测 |
| p191 LAN 功能 | **通过** | 冷启 autoload；m3lan0/1/4 7d:37/3c/3e、br-lan 7d:3c、192.168.1.77/24；if14 .1.100↔.1.77 5/5、if20 .1.105↔.1.77 5/5、反向 5/5；抓包 ARP 10/10 源 7d:3c、ICMP 15/15；DHCP 获 .1.171 + lease；hostapd×3 / state=ENABLED×3；IRQ36 573→974 |
| p191w WAN 功能 | **通过** | m3lan0 192.168.77.1/24（wan，不在 br-lan，br-lan 192.168.1.77 含 m3lan1/m3lan4/wl0/1/2）；if14 .77.2↔.77.1 5/5、反向 5/5；ARP 10/10 源 7d:37、ICMP 15/15；TCP22/80=False、ICMP 放行；if20 .1.105↔.1.77 5/5；udhcpc DISCOVER×3 且已恢复 static；hostapd×3 / ENABLED×3；IRQ36 496→959 |
| p191/p191w Oops/panic/零 eMMC | **通过** | `dmesg \| grep -cE "Oops\|BUG:\|kernel panic"`=0 两轮；串口 boot 无 panic；uname 6.18.69、cmdline `root= rootwait...`；无 mmcblk/EXT4；未 rmmod、未写 /data/eMMC |
| 回归 | **未发现 p191 引入回归** | m3lan1/if20 回归 5/5；WiFi 3 hostapd+3 ENABLED（wl1 在 wifi-autostart 58 s 后入桥，见 P3.4 时序） |
| 结束状态 | **HA off 完成（W=12）** | p191/p191w 均 entity off、board ping FAIL（V=235 W=12 mA=51，siblings `switch_p_7_1=on`）；仅记录，不深究 |

### P3.2 p191（LAN 默认）详细观测

- 冷启：`TAG=p191 IFINDEX=20 SET_PORT=1 p125_boot.py` 成功；CFE `Port0/Port1 Link Up 1Gbps`，`set_port 1`→`ldt k618p191.dtb` 7661 B→`r k618p191.elf`；自动回车后 shell 可用；`uname -r=6.18.69`。
- 模块加载：`lsmod` 有 `xrdp_m3_probe`、`bcm_lport_phys`、`dhd` 等；参数 `lport_ports=19`(0x13)、`nd_lport_mask=19`、`diag=N`（默认 diag=0）；`lport` 日志：`mac_dev_add(LPORT=2, port=4, mux=7 XFI)->ok rc=0`、`port4 PHY bring-up rc=0`、`PHY port=4 addr=30 poll[31] rc=0 link=1 speed=5000 duplex=full (pass2 removed; async_wait=armed)`、`EGPHY port=0/1 Link Up 1000/full`、`LINKCFG port=4 done rc=0`；`m3lan0/m3lan1/m3lan4 registered carrier=on (link up already)`。
- 网口/桥：br-lan 7d:3c、192.168.1.77/24；`cat /sys/class/net/{m3lan0,m3lan1,m3lan4,br-lan}/carrier` = `1 1 1 1`；operstate `unknown unknown unknown up`；MAC 7d:37/7d:3c/7d:3e/7d:3c。首次查 `ls br-lan/brif` 为 `m3lan0 m3lan1 m3lan4 wl0 wl2`（wl1 尚未入桥）；`/tmp/wifi-autostart.log` 最终 3 条 `state=ENABLED`、hostapd×3。**证据缺口**：p191 LAN 未在 58 s 后重查 brif；p191w 已确认 wl1 在 57.9 s 后入桥（见 P3.3）。
- DNS/DHCP：dnsmasq/odhcpd 运行；if14 切 DHCP 后 Windows 获 `192.168.1.171/24`，板 `/tmp/dhcp.leases`：`43463 00:e0:4c:68:0d:d4 192.168.1.171 X99 01:00:e0:4c:68:0d:d4`。已恢复 if14 static .1.100。
- 连通性与抓包：
  - if14 `.1.100` ↔ `.1.77` ping **5/5**（TTL=64，<1ms）；if20 `.1.105` ↔ `.1.77` ping **5/5**；板端 `ping -c 5 192.168.1.100` **5/5**。
  - pktmon（if14，14 s）：`P134_SUMMARY host_req_to_board=10 board_reply_to_host=10 host_reply_to_board=1 host_icmp_req=15 board_icmp_reply=15 board_mac_any=42 alt_mac_any=0 board_req_any=1 line_count=53`；ARP Reply 源 MAC 为 `20-78-52-C9-7D-3C`（br-lan 固定 MAC，7/7 捕获样本）；ICMP 15/15。
- 统计：m3lan0 RX/TX 472/282、m3lan1 418/351、m3lan4 279/275、br-lan 1056/300；IRQ36 从 573 增至 974；`dmesg` 1589 行、`DIAG tx`=0、`auto-reply sent`=0、Oops/BUG/panic=0、MDIO 错误行=1（17.738 s）；`WARNING`=12（见 P3.4）。
- 结束时 `HA off`：entity off、board ping FAIL、端口 closed；metering `V=235 W=12 mA=51`，siblings `on_p_2_1=off switch_p_7_1=on toggle_button=unknown`。

### P3.3 p191w（WAN=m3lan0）详细观测

- 冷启：`TAG=p191w IFINDEX=20 SET_PORT=1 p125_boot.py`；CFE `set_port 1`→`k618p191w.dtb` 7661 B→`k618p191w.elf`；自动回车 `enter@119..135`，`booted True panic False`，saved 30,128 B；`uname -r=6.18.69`，cmdline 无 mmcblk。
- 地址/桥：`m3lan0` 192.168.77.1/24、MAC 7d:37（wan）；`br-lan` 192.168.1.77/24、MAC 7d:3c；`ls /sys/class/net/br-lan/brif`（WiFi 完成后）= `m3lan1 m3lan4 wl0 wl1 wl2`；`m3lan0` 不在 br-lan。`uci show firewall`：wan zone input REJECT、Allow-Ping rule 存在、default input REJECT/lan ACCEPT。
- 载波：m3lan0/1/4/br-lan carrier 均=1；port4 日志 `PHY port=4 addr=30 poll[31] rc=0 link=1 speed=5000 duplex=full`、`EGPHY port=4 Link Up 5000/full`、`registered carrier=on (link up already)`、`open dev=m3lan4 lport=4 link=1`；与 sysfs 一致（但非 0，原因见 P3.4）。
- 连通性/防火墙：
  - if14 `.77.2` ↔ `.77.1` ping **5/5**（<1ms，TTL=64）；板端 `ping -c 5 192.168.77.2` **5/5**。
  - pktmon（if14）：`P134_SUMMARY host_req_to_board=10 board_reply_to_host=10 host_reply_to_board=1 host_icmp_req=15 board_icmp_reply=15 board_mac_any=42 alt_mac_any=0 board_req_any=1 line_count=53`；ARP Reply 源 MAC `20-78-52-C9-7D-37`；ICMP 15/15。
  - `Test-NetConnection 192.168.77.1 -Port 22` = **False**、`-Port 80` = **False**（wan REJECT 生效）；ICMP Allow-Ping 正常。
  - if20 `.1.105` ↔ `.1.77` ping **5/5**（m3lan1 回归）。
- DHCP 可选：`uci set network.wan.proto=dhcp; uci -q delete network.wan.ipaddr; uci commit network; /etc/init.d/network reload` → logread `wan (2807): udhcpc: started, v1.38.38? / broadcasting discover`×3（v1.38.0，时间 00:03:03/06/09，无 server 未获 OFFER）；恢复 `/tmp/network.p191w.bak` 并 reload 后 m3lan0 重新 `192.168.77.1/24`。
- 统计：m3lan0 RX/TX 288/46、m3lan1 437/401、m3lan4 270/435、br-lan 619/96；IRQ36 496→959；hostapd×3、`state=ENABLED`×3；`DIAG tx`=0、`auto-reply sent`=0、Oops/BUG/panic=0、MDIO 错误行=1、`WARNING`=6（初始计数，均 dhd）。
- 结束时 `HA off`：entity off、board ping FAIL、端口 closed；metering `V=235 W=12 mA=51`，siblings 同上。
- **postcheck 限制**：p191w 最终 postcheck 串口命令过长被 shell 续行截断（停在 `>`），未能重取；`p191w-postcheck.txt` 仅含回显。上述判据由 `p191w-initial.txt`、`p191w-reverse-stats.txt`、`p191w-dhcp.txt`、`p191w-cap-report.txt` 与 boot 日志覆盖。

### P3.4 异常、风险与说明

1. **port4 实测 link up 5000（与“无 5G 模块 carrier=0”预期不符）**：p190 时 port4 `addr=30` 为 `Link Down/timeout`；p191 新 lport ko（sha `ab17a5c4…`）启动后 `PHY port=4 addr=30 poll[31] rc=0 link=1 speed=5000 duplex=full`，随后 `EGPHY port=4 Link Up speed=5000`、`m3lan4 carrier=1`，p191w 同样如此。有两种解释：台架 port4 实际插有 5G 模块/AE，或新 lport 改变了 XFI/PHY 探测使内部链路报 up；请 lead 核对台架与 `xrdp_m3_phy_link_valid` 逻辑。无论是哪种，**p190 的“日志 up=0 vs sysfs carrier=1”矛盾在 p191 已消失**（日志与 sysfs 均为 1），但“无模块 carrier=0”在本机未复现，因此不能算该项通过。port4 Link Up 也使 30 s MDIO 超时/限频故障路径未被触发。
2. **MDIO 限频未在故障路径验证**：两轮 MDIO 错误/相关日志均仅 1 行（17.738 s 初始化），远低于 ≤6 行/30 s，但这是因为 port4 快速 Link Up、未超时；无法据此证明持续失败下 5 s/1 条限频有效。建议在无 5G link 的台架或把 port4 置 Down 的条件下再验一次。
3. **dmesg 现在可见 dhd WiFi WARN（非 p191 回归）**：p191 `WARNING`=12、p191w=6（均为 `dhd`/`wl_cfg80211`）：
  - `netdevice: wl0: Incorrect netdev->dev_addr` + `WARNING at dev_addr_check`（init 设置 wl0 MAC 方式触发）；
  - `memcpy: detected field-spanning write ... wl_cfg80211.c` 多条（`wl_cfg80211_event`、`wl_inform_single_bss`、`wl_set_wsec_info`）；
  - `MALLOC warning: allocations are persistent by default in attach phase`（wl1/wl2 CONSOLE 输出）。
  这些是 dhd 驱动既有告警，p190 时因 DIAG 刷屏不可见；`Oops/BUG:/kernel panic`=0，xrdp/lport 无 WARN。是否需要后续清理 dhd 告警由 lead 决定。
4. **wl1 入桥时序**：p191w 首次查 brif（boot 后约 1 min）仅 `m3lan1 m3lan4 wl0 wl2`，但 `wifi-autostart` 在 57.94 s 打印 `start-wifi wl1 rc=0`，kernel 日志 `br-lan: port 5(wl1) entered forwarding state`（60.007 s），稍后重查 brif 为 `m3lan1 m3lan4 wl0 wl1 wl2`，hostapd×3、3×ENABLED；p191 LAN 初始查 brif 时同样 wl1 尚未入桥（后续 `state=ENABLED`=3），推断同因，无 WiFi 回归。建议测试脚本在 boot 后等待 WiFi autostart 完成再查 brif。
5. **p191w 最终 postcheck 截断**：详见 P3.3 末尾；下次避免单行 >~300 字符串口命令（本环境串口会在编辑行溢出后进入 `>` 续行）。
6. **HA off metering W=12**：两轮 entity off、端口 closed、ping FAIL 均确认；W=12 mA=51（上一轮 W=10–11），仅记录不深究；siblings `switch_p_7_1=on` 仍存在。
7. **p190w 路由残留复发防护**：本轮已清 `192.168.77.0/24` PersistentStore/ActiveStore 路由并加 on-link route，p191w 首次 ping 直接 5/5；抓包结束后 `p188_arp.ps1` 会移除该路由，如需再 ping 需重加。

### P3.5 下一步建议

1. 确认台架 port4 是否实际有 5G 模块/AE；若预期是无模块 carrier=0，请检查 p191 lport 的 `xrdp_m3_phy_link_valid` 对 `PHY port=4` link=1 speed=5000 的判定，并在无 link 条件下复测 MDIO 5 s 限频与 carrier=0。
2. p191 在默认 diag=0 下 DIAG/auto-reply 均 0、日志完整，可作为候选；如需验证 `tx_diag=1` 路径，可后续单独带模块参数冷启一次（本轮未做，默认态干净）。
3. 测试脚本补充：boot 后等待 `wifi-autostart` 完成再检查 brif/ENABLED；串口命令保持单行 <300 字符；每轮结尾先完成 postcheck 再 HA off。
4. dhd 既有 WARN（wl0 dev_addr_check 等）建议另立任务处理；当前不影响功能。
5. HA metering W=12 与 `switch_p_7_1=on` 留台架核查。

### P3.6 证据路径

- 冷启：`port/owrt-test/logs/board-p191.log`、`board-p191w.log`（各 ~30,126/30,128 B，含 CFE/内核/自动回车/shell）
- p191：`p191-initial.txt`、`p191-port4.txt`、`p191-warnings.txt`、`p191-splat.txt`、`p191-lan-cap-report.txt`、`p191-reverse-stats.txt`、`p191-postcheck.txt`
- p191w：`p191w-initial.txt`、`p191w-wifi.txt`、`p191w-reverse-stats.txt`、`p191w-dhcp.txt`、`p191w-cap-report.txt`、`p191w-postcheck.txt`（截断记录）
- 镜像校验：`k618p191.elf` md5 `2362d6e85cdb48aba542696b6453bf9a`、`k618p191w.elf` md5 `98a233935ad731090fc0a34907107bbb`、`k618p190.dtb` md5 `3e9ecab17c3cfdecfec12f151f0342bc`（本轮 `md5sum`/`sha256sum` 已核对，见 P3 开头）

### P3.7 建议的 Timeline note

“M8 P3 回归：p191（LAN，k618p191.elf md5 2362d6e8…）与 p191w（WAN=m3lan0，k618p191w.elf md5 98a23393…，DTB 复用 p190）两轮冷启均通过。DIAG 门控生效（两轮 `DIAG tx=0`、`auto-reply sent=0`，dmesg 1589/1592 行，无 Oops/BUG/panic）；p125_boot 自动回车生效（enter@119..135、booted True）；LAN 双向/反向 ping 5/5、ARP 10/10 源 7d:3c、ICMP 15/15、DHCP 租约 .171、hostapd×3 ENABLED；p191w WAN .77.1 双向 5/5、ARP 7d:37、TCP22/80 False、DHCP DISCOVER×3、m3lan1 回归 5/5。**待确认**：port4 实测 `PHY addr=30 link=1 speed=5000`，m3lan4 carrier=1 与日志一致但非预期 0（疑似台架有 5G 模块/AE），MCU MDIO 错误仅 1 行（未触发 30 s 超时，5 s 限频未实测）；另 dmesg 现可见 dhd 既有 WARN（wl0 dev_addr_check/field-spanning memcpy，非 p191）；p191w 最终 postcheck 串口截断未重取；两轮 HA off W=12（entity off/ping FAIL，switch_p_7_1=on）；Windows 基线已恢复。结果：docs/plans/M8-wan-port0-results.md（P3 章）。”
