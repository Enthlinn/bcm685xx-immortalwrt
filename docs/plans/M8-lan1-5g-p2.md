# M8 LAN1-5G (port4/XFI/BCM54991L) P2 实施与验证记录（m8l1w3）

> 任务：`m8l1w3`（M8 树 P2：TX/RX + netdev `m3lan4`）。目标 C2：Windows USB 5G 网卡（`以太网 10`，ifIndex 12，192.168.2.104/24，00-E0-4C-68-00-20，5 Gbps）↔ 板 `m3lan4`（20:78:52:c9:7d:3e，192.168.2.77/24）ping 5/5。
> 前置：`M8-lan1-5g-recon.md`（C 调研）、`M8-lan1-5g-probe.md`（p184 只读）、`M8-lan1-5g-impl.md`（方案）、`M8-lan1-5g-a.md`（p185 P1）。

---

## 0. 结论（TL;DR）

1. **P2 数据面端到端打通（C2 达成）**：`p186` 冷启一次，`insmod bcm_lport_phys.ko` + `insmod xrdp_m3_probe.ko stage=3 enable_writes=1 lport_ports=0x10 phy_init=1 phy_poll=60 phy_poll_interval_ms=100 phy_wait_ms=30000 link_cfg=1 netdev_mode=1 nd_lport_mask=0x10 diag=1` 后：
   - EXT3 固件上传 PASS（Blackfin B0，294720 B / 73680 words）→ `EXT3:XFI:0x1e - Link Up 5 Gbps Full duplex`；
   - `LINKCFG port=4`：`cfg_set speed=5(5000) duplex=2(full)` → `pause_set`（SA=20:78:52:c9:7d:3e）→ `enable`；`LPORT bring-up done rc=0 (added=1 enabled=1)`；
   - `netdev: m3lan4 registered lport=4 carrier=on (link up already)`，mac `20:78:52:c9:7d:3e`（`kerSysGetMacAddress(ulId=5)`）；
   - TX：`tx: ready port=4 vport=5 qm_q=164 bbh_channel=4 sched=4 quantum=255 ds_start=160`、`flow[0x105] raw=c0 valid=1`；
   - RX flow：`rx_flow[287] after: dest=0 vport=5 cntr=167`（port4 → flow 287 → vport 5 → `m3lan4`）。
2. **最终测得（停板内默认防火墙后）**：
   - Windows → 板：`ping.exe -n 5` **5/5 0% 丢失，<1 ms，TTL=64**；`-l 1000` 3/3、`-l 1400` 3/3；
   - 板 → Windows：`ping -c 2 -I m3lan4 192.168.2.104` 2/2（9.7–11.1 ms）；
   - ARP：Windows `Get-NetNeighbor 192.168.2.77` → `20-78-52-C9-7D-3E Reachable`；板 `ip neigh` 学到 `00:e0:4c:68:00:20`；
   - `ip link show m3lan4`：`<BROADCAST,MULTICAST,UP,LOWER_UP> mtu 1500 qdisc fq_codel link/ether 20:78:52:c9:7d:3e`；
   - 计数器：Icmp `InEchos 0→5→11`、`OutEchoReps 0→5→11`；m3lan4 rx 34678 B/326 pkts、tx 10534 B/48 pkts，errors/drops 0 增量。
3. **关键排障发现（非数据面问题）**：板内 ImmortalWrt 默认防火墙 `fw4`（`nft list ruleset`：`table inet fw4`，`chain input policy drop` + `jump handle_reject`，`handle_reject: meta l4proto tcp reject with tcp reset; reject`）对**未加入任何 firewall zone 的 netdev**（`m3lan4`）入向一律 REJECT（nft `icmpx` → ICMP type 3 **code 3** "port unreachable"，对任何 L4 协议都回 code 3）。因此 Windows ping 显示"**无法连到端口**"、TCP SYN 超时、UDP 也只是 DestUnreach，而**板的 ICMP 统计 InMsgs/InEchos 完全不增**（帧到 netdev 后内核协议栈前被 nf 丢弃）。**`/etc/init.d/firewall stop` 后 ping 立即 5/5 全通**；ARP（L2）与板→Windows（OUTPUT accept + 回包 `ct state established` accept）一直正常。pktmon 抓包（`board-p186-pktmon-icmp.txt`）证实板回的是 `ICMP 03 03 ... quoted echo request`，与 xrdp 驱动无关。
   - 结论：**M8 树 port4 数据面（PHY→XLMAC→TX flow→RX flow→netdev→内核栈）全部正确**；生产/后续测试需把 `m3lan4`（及 `m3lanX`）加入 firewall lan zone，或运行时停/改 fw4。

---

## 1. 产物与构建

| 文件 | md5 | sha256 | 说明 |
|---|---|---|---|
| `port/owrt-test/k618p186.elf` | `f645229cf57ab24baab8f302817ae06c` | `900d7baaa0a613814c8460784d57ed84c215e1e8f958c7a538a661105b723a06` | 43425800 B，base = `k618p184.elf`，仅替换 initramfs 内 `lib/modules/6.18.69/xrdp_m3_probe.ko` |
| `port/owrt-test/k618p186.dtb` | `3e9ecab17c3cfdecfec12f151f0342bc` | `910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5` | 与 p184/p185 相同（未改 DTS） |
| `port/xrdp/xrdp_m3_probe.ko` | `a878a15938a7916c47a29ce2c6768346` | `defa5d805a875261a448fb2f27244991a127947fa20fc08f3ed9c80ca78e4e98` | strip --strip-debug 后 1663752 B（嵌入 p186 的正是此文件；`m3-build/xrdp_m3_probe.ko` 未 strip 6704384 B） |
| 内嵌 `bcm_lport_phys.ko` | `b58515e78777…` | — | 与 p182/p184/p185 相同（**未重建**，P1 已含 P1 改动） |

构建：`port/owrt-test/p186_build.sh`（= p184 流：`make -C immortalwrt/.../linux-6.18.69 M=port/xrdp MO=m3-build modules` → `strip --strip-debug` → `repack_m3.py` 替换 ko → 拷贝 DTB 到 `/mnt/c/tftproot` 与 192.168.6.2 `/tmp/tftp`）。日志 `port/owrt-test/logs/board-p186-build.log`（`BUILD_RC=0`，repack 校验 `ELF prefix OK; cpio entries OK; post-initramfs bytes OK`，initramfs `__initramfs_size 28680192 → 28686336`，slack 2884100）。

---

## 2. P2 代码改动（M8 树 `port/xrdp/`，未 commit）

### 2.1 `xrdp_m3_netdev.c` / `xrdp_m3_netdev.h`
| 位置 | 改动 |
|---|---|
| `xrdp_m3_netdev.c:58` | `#define XRD_ND_LPORT_NUM 5`（原 4；数组 `nd_ports/nd_link_up/nd_napis` 等随之扩到 5） |
| `:172` | `nd_lport_mask` 校验 `~0x1e / & 0x1e`（原 `0x0e`）：允许 bit4（port4），非法报错文案更新为 lport1..4 |
| `:487` | `ulid_map[XRD_ND_LPORT_NUM] = { 0, 4, 3, 2, 5 }`（新增 lport4 → ulid 5；`kerSysGetMacAddress(5)` → `20:78:52:c9:7d:3e`） |
| `:525` | 新增导出 `int xrdp_m3_netdev_lport_mac(int lport, u8 mac[6])`（复用 `xrdp_m3_nd_get_mac`，供 link_cfg 拿 per-port SA） |
| `xrdp_m3_netdev.h:48` | 原型声明 |
| `:601, :606` | `xrdp_m3_netdev_init` 的 lports mask `0x1e`（原 `0x0e`）；`netdev_init` 遍历 `i=1..4` |
| `:204-210`（原已支持） | `port_from_vport()` 对 vport 1..5 → lport vport-1（vport5 → port4），RX 投递无需再改 |
| `xrdp_m3_nd_name()`（原已支持） | 命名 `<nd_name><port>` → `m3lan4`（`nd_name` 默认 `m3lan`） |

### 2.2 `xrdp_m3_probe_main.c`
| 位置 | 改动 |
|---|---|
| `:168` | `MODULE_PARM_DESC(lport_ports, "... bits 0..4 ... 0x10=port4/LAN1-5G; 0x12=ports1+4")` |
| `:209` | `MODULE_PARM_DESC(tx_port, "... 0..4 ... 4=port4/LAN1-5G/vport5")` |
| `:2087` `xrdp_m3_tx_port_setup_one(port)` | 支持 port 0..4：`qm_q = qbase + port`（port4 → **q164**；qbase=160）；`rdd_tx_flow_enable(port+1=5)` → 读回 `flow[0x105] raw=c0 valid=1`；`rdd_basic_scheduler_cfg(ds, sched=port=4, bbh_queue_index=4)` → `rdd_basic_scheduler_queue_cfg(ds, sched=4, qm=164, quantum=255)`；`ready` 日志打印 qm_q/bbh/sched/quantum |
| `:2162` `xrdp_m3_tx_setup()` | `mask = nd_lport_mask & lport_ports & 0x1e`（原 `0x0e`），循环 `i=1..4` |
| `:5156` `xrdp_m3_mac_link_cfg()` | `pause_set` 的 SA 改用 `xrdp_m3_netdev_lport_mac(port, sa)`（原用 `tx.src_mac`，对 port4 是错的 7d:3c；改成 per-port 后 XLMAC4 SA=7d:3e 与 `m3lan4` 一致，避免主机 ARP 学习到错误 MAC） |
| 其余（P1 已有，未动） | `xrdp_m3_flow_maps[]` 含 `{256+31, RDD_LAN4_VPORT(5), "port4/XLMAC0_0_10G->LAN4"}`（RX flow 287 → vport 5）；`XRD_LPORT_PORT_NUM 5`；`lport_ports` 默认仍 `0x1`（**未改默认**，仍靠 insmod 参数启用 port4）；`xfi_probe` 节点未动 |

### 2.3 与 impl 文档 §3.3 计划的差异
- 计划里 port4 `qm_q` 写 "按 CFE B0 swap → q160"；实际实现沿用 M8 现有的统一映射 `qm_q = qbase + port`（port4 → **q164**，sched=4，bbh_queue_index=4，quantum=255）。实测 TX flow 0x105 + q164 的 `rdd_basic_scheduler_cfg/queue_cfg` 组合**双向 ping 通过**，故未引入 swap 特判（少一处特判）。`rdd_basic_scheduler_cfg(ds,4)` 取 `rdpa_emac_to_bb_id_tx[4]=32`（XLMAC0_0_10G）写 basic scheduler desc 并设 `bbh_queue_desc[4]`，与 port4 BBH 实例=4 一致；`schedq[4]` 指向 q164（slot0、qbm=1、quantum 255）。
- `xrdp_m3_tx_setup()` 等对 port4 不设 `tx_port` 特判，`netdev_mode=1` 下由 `nd_lport_mask & lport_ports & 0x1e` 驱动。

---

## 3. 上板过程与命令（1 次冷启；14:51–14:54 boot）

HA on → `p186_boot.py`（= p185 流：`serial_arc_p186` + `p125_boot.py` + prompt 等待，TAG=p186）→ CFE TFTP 载入 `k618p186.elf`/`k618p186.dtb` → `root@ImmortalWrt:~#`。
串口命令（`p186_sh.py`，LOG=`/tmp/p186_console.log` → 归档 `board-p186-console.log`）：

```sh
# （shell 环境）lport/bcm_lport_phys 加载 + probe（第一次 phy_poll=100 被拒，改 60）
insmod /lib/modules/6.18.69/bcm_lport_phys.ko          ; echo LP_RC=$?
insmod /lib/modules/6.18.69/xrdp_m3_probe.ko stage=3 enable_writes=1 \
  lport_ports=0x10 phy_init=1 phy_poll=60 phy_poll_interval_ms=100 \
  phy_wait_ms=30000 link_cfg=1 netdev_mode=1 nd_lport_mask=0x10 diag=1 ; echo INS_RC=$?
ip link set m3lan4 up
ip addr add 192.168.2.77/24 dev m3lan4
# （Windows 侧 if12 USB 5G 网卡 192.168.2.104/24，Neighbor 清空后 ping）
# 失败排查：pktmon 抓包 → 看到板回 ICMP type3 code3（port unreachable）但板 Icmp 统计不增
#   → nft list ruleset 显示 fw4 input policy drop + handle_reject (reject) 且 m3lan4 不在任何 zone
/etc/init.d/firewall stop
# 然后 Windows ping 5/5 通过；板→Windows ping 2/2
```

- `phy_poll` 合法范围 0..60（`:xxxx` `invalid phy_poll=100 (allowed 0..60, 0=skip polling)`，insmod 返回 255；`phy_poll=100` 为笔误，改 60 后成功）。
- 上板全程 1 次冷启，无 panic/oops/WARN/soft lockup；`dmesg` 正常。

---

## 4. 关键日志读值（`board-p186-console.log` 原文摘录）

```
[  101.645618] xrdp_m3: tx: ready port=4 vport=5 qm_q=164 bbh_channel=4 sched=4 quantum=255 ds_start=160
[  101.660649] xrdp_m3: stage3 complete: data_path_init + token credits OK
[  101.756964] xrdp_m3: rx_flow[287] after: dest=0 vport=5 cntr=167        (port4 XLMAC0_0_10G -> vport5)
[  102.229074] xrdp-rx0: virq=36 hwirq=160 (SPI 128) rxq=0
[  102.239992] xrdp-rx0: requested irq=36, RNR ier set rc=0 ier=0x1 isr=0x0
[  102.836090] EXT3-FW: blob "Blackfin B0 v01-00-12-2019-06-06" 294720 bytes / 73680 words ...
[  107.092655] EXT3-CMD: code=0x8017 status=0x0004 polls=0 -> PASS
[  107.098633] EXT3-CMD: code=0x8001 status=0x0004 polls=0 -> PASS
[  107.104558] EXT3-CMD: code=0x802e status=0x0004 polls=0 -> PASS
[  107.119074] EXT3-CMD: code=0x8008 status=0x0004 polls=0 -> PASS
[  107.183931] EXT3-CMD: code=0x8009 status=0x0004 polls=0 -> PASS
[  110.774817] EXT3:XFI:0x1e - Link Up 5 Gbps Full duplex
[  110.798067] xrdp-m3: LINKCFG port=4 disable rc=0
[  110.802642] xrdp-m3: LINKCFG port=4 cfg_get rc=0 (ignored) old speed=6 duplex=0
[  110.809917] xrdp-m3: LINKCFG port=4 cfg_set speed=5(5000) duplex=2(full) rc=0
[  110.823379] xrdp_m3: netdev: lport_mac mac lport=4=20:78:52:c9:7d:3e source=kerSysGetMacAddress
[  110.832027] xrdp-m3: LINKCFG port=4 pause_set rx=1 tx=1 src=20:78:52:c9:7d:3e rc=0
[  110.839537] xrdp-m3: LINKCFG port=4 enable rc=0 xlmac_rx_max_size=1522
[  110.846010] xrdp-m3: LINKCFG port=4 done rc=0
[  110.850335] xrdp-m3: EGPHY port=4 addr=30 Link Up speed=5000 duplex=full pause rx=1 tx=1 rc=0
[  110.864327] xrdp_m3: ===== LPORT bring-up done rc=0 (added=1 enabled=1; lport init NOT reversible) =====
[  110.873750] xrdp_m3: stage3 complete: RX ready + LPORT bring-up OK
[  110.888479] xrdp_m3: netdev: m3lan4 registered lport=4 carrier=on (link up already)
[  110.896014] xrdp_m3: netdev: ready mode=1 mask=0x10 ports=1 rx_mode=kthread-netif_rx(0) napi_budget=64 napi_rings=0 nd_name=m3lan
[  146.406610] xrdp_m3: netdev: open dev=m3lan4 lport=4 link=1 open_count=1
```

- `mode=1`：`netdev_mode=1` + `lport_ports=0x10` + `nd_lport_mask=0x10`，仅启用 port4（单口）；`rx_mode=kthread-netif_rx(0)`（轮询/软中断投递，与 P1/既有路径同）。
- 未用的 `xfi_probe` 本轮未开；`diag=1` 下 `diag_phy_scan` 的 c22 `fail` 日志（ports0..3 无响应）仍为已知无害噪音。

---

## 5. 验证结果

### 5.1 初始状态（IP 192.168.2.77/24 on m3lan4，Windows if12 192.168.2.104/24）
| 测试 | 结果 |
|---|---|
| ARP（Windows `Get-NetNeighbor 192.168.2.77`） | `20-78-52-C9-7D-3E Reachable` ✅（板收到 ARP request 并回 Reply） |
| 板 → Windows `ping -c 2 -W 2 -I m3lan4 192.168.2.104` | 2/2，9.7–11.1 ms ✅；`ip neigh` 学到 `00:e0:4c:68:00:20` |
| Windows → 板 `ping.exe -n 3 -S 192.168.2.104 192.168.2.77` | 3/3 回复"**无法连到端口**"（0% 丢失但 ICMP Destination Unreachable/Port Unreachable）❌ |
| 板 `/proc/net/snmp` Icmp（失败时） | `InMsgs=4`、`InEchos=0`、`OutDestUnreachs` 随每次 ping +1；`/proc/net/dev` m3lan4：rx +74 B/1 pkt（ping 帧确实到达 netdev），tx +102 B/1 pkt（14+20+8+60，板回 ICMP 3/3 + 引用原 echo request） |
| 同上，`ping -l 0` | rx +60 B/1 pkt（Windows 42B 帧补零到 60），tx +70 B/1 pkt（14+20+8+28），同样"无法连到端口" |
| Windows TCP connect :80 | 超时（被 fw4 reject with tcp reset 或 drop；非驱动问题） |

**定位**：Windows 侧 pktmon 抓包（`board-p186-pktmon-icmp.txt`，hex）：
```
20-78-52-C9-7D-3E > 00-E0-4C-68-00-20 ... IPv4 proto ICMP 192.168.2.77 > 192.168.2.104: ICMP 03 03 (port unreachable) + quoted echo request
  0x0000: 00e0 4c68 0020 2078 52c9 7d3e 0800 45c0
  0x0010: 0058 cf43 0000 4001 249c c0a8 024d c0a8
  0x0020: 0268 0303 fcfc 0000 0000 4500 003c 9402   <- ICMP type=3 code=3 csum=fcfc
```
板内 `nft list ruleset`（`board-p186-console.log:1504+`）：
```
table inet fw4 {
  chain input { type filter hook input priority filter; policy drop;
    iif "lo" accept; ct state vmap { established : accept, related : accept }
    tcp flags & (fin|syn|rst|ack) == syn jump syn_flood
    jump handle_reject }
  chain handle_reject {
    meta l4proto tcp reject with tcp reset
    reject }          # nft 默认 icmpx reject → IPv4 ICMP type 3 code 3
}
```
`m3lan4` 未加入任何 firewall zone（不是 `br-lan`/`lan`），命中 `input policy drop → handle_reject`；nft reject 用 `icmpx` 对任何 L4 协议都回 type 3 code 3（所以 ICMP/TCP/UDP 全回 port unreachable，且协议栈计数不增）。**不是 xrdp/port4 数据面问题**。

### 5.2 `/etc/init.d/firewall stop` 后（`nft list ruleset` 清空）
| 测试 | 结果 |
|---|---|
| Windows → 板 `ping.exe -n 5 -S 192.168.2.104 192.168.2.77` | **5/5 已接收，0% 丢失，<1 ms，TTL=64** ✅ |
| Windows → 板 `ping -n 3 -l 1000` / `-l 1400` | 各 **3/3，0% 丢失** ✅ |
| 板 Icmp（`/proc/net/snmp`） | 停 fw 前 `4 0 0 2 0 0 0 0 0 2 … 14 0 0 12 … 2 0`；5 包后 `9 0 0 2 0 0 0 0 5 2 … 19 0 0 12 … 2 5`（`InEchos +5`、`OutEchoReps +5`）；全部测试后 `15 0 0 2 0 0 0 0 11 2 … 25 … 2 11`（`InEchos=11`、`OutEchoReps=11`） |
| m3lan4 `/proc/net/dev` | 停 fw 前 rx 26316 B/307 pkt、tx 2628 B/35 pkt；5 包后 rx 26686/312、tx 2998/40；全部后 rx 34678 B/326 pkt、tx 10534 B/48 pkt；`rx_dropped=106`（全程常量，非增量）、`tx_errors=0` |
| `ip link show m3lan4` | `5: m3lan4: <BROADCAST,MULTICAST,UP,LOWER_UP> mtu 1500 qdisc fq_codel state UNKNOWN qlen 1000 / link/ether 20:78:52:c9:7d:3e` |

---

## 6. 判读

- **C2 达成**：port4（XFI/BCM54991L EXT3，5 Gbps）在 P2 代码下可：PHY link up → XLMAC4 link_cfg（5000/full，SA 7d:3e）→ `m3lan4` UP/LOWER_UP → ARP/ICMP 双向；TX 走 `qm_q=164/bbh4/sched4/quantum255` + `flow 0x105`，RX 走 `flow 287 → vport5 → m3lan4`；ping 0 ms，1400 字节大包正常。
- C2 验证的"无法连到端口"是**板内默认 fw4 对未入 zone 接口的 reject**，与驱动/硬件无关；在测试环境需停 fw4 或把 `m3lan4` 纳入 lan zone。此发现同时解释了 P1 期间"板→Windows 通、Windows→板 ICMP 不回"类现象（只要接口不在 zone 即会被 REJECT）。
- P2 改动对 port1..3 路径保持同一逻辑（仅常量 `XRD_ND_LPORT_NUM`、mask 0x0e→0x1e、ULID 表扩 1 项、per-port SA 使用同一 MAC 源）；port1 的 `tx.src_mac`/`ulid_map` 值不变。

---

## 7. 未做 / 剩余风险 / 建议

1. **B1/P3（未做）**：`m3lan4` 加入 `br-lan`/WiFi 回程、board.d/network/firewall 配置、开机自动加载（modprobe.d/参数默认值）；本轮只做到 C2（直连单口 ping）。
2. **防火墙（重要）**：默认 fw4 `input policy drop + reject` 会拒掉未入 zone 的 `m3lanX`；P3 需在 `/etc/config/firewall`/`/etc/config/network` 把 `m3lan4`（及未来 m3lanX）加入 lan zone（或提供 `eth0..eth4` 设备覆盖），测试时临时 `/etc/init.d/firewall stop`。
3. **port1..3 回归（未做）**：本轮线在 LAN1-5G（port4），只验证了 `lport_ports=0x10`；未在 `lport_ports=0x1f` 下验证多口共存与 LAN4（port1）管理口/ TFTP 不受影响（建议下一轮在 LAN4 线插上时补做）。
4. **加载耗时**：EXT3 固件上传 + 校准约 9–10 s（101.6 s → 110.8 s，从 boot 计）；`phy_wait_ms=30000`、`phy_poll=60`。若 P3 设默认自启，需评估阻塞 probe 对启动时间影响（可异步/延后）。
5. **参数默认未改**：`lport_ports` 默认仍 `0x1`，P2 仍依赖 insmod 参数（`lport_ports=0x10 nd_lport_mask=0x10` 等）；`diag=1` 时 TX 每帧打印 `DIAG tx QM_PD_INDIRECT_CTRL...`（测试用，勿在生产开）。
6. **性能/多口**：未测吞吐/CPU 占用（本轮仅 ping）；`txp[port]` 按端口建 `qm_q=160+port`，`sched=port`，`bbh_queue_index=port`（port4→q164/bbh4），与 CFE B0 的 swap（q160/bbh4）不同但经实测可用；如需与 stock 行为完全一致可在 P3 复核。
7. **源码未提交**：项目约定本机 switch 后方可提交；改动在 `port/xrdp/xrdp_m3_netdev.c`、`xrdp_m3_netdev.h`、`xrdp_m3_probe_main.c`（及 `port/owrt-test/p186_build.sh`），未 commit/push。
8. **清理**：Windows pktmon 已 stop 并清 filter；`C:\temp\pkt.etl`+`pkt.txt` 保留（证据可删）；`/tmp/p185_*`、`/tmp/p186_*` 脚本已归档 logs。

---

## 8. 证据 / 脚本 / 状态

| 文件 | 说明 |
|---|---|
| `port/owrt-test/logs/board-p186-console.log` | 串口全量（137 KB）：boot 后 insmod、stage3/LINKCFG/EXT3/XFI、netdev、所有串口命令（含 fw4 ruleset、firewall stop 后 ping 前后计数器） |
| `port/owrt-test/logs/board-p186-serial.log` | 本次冷启原始串口（29 KB） |
| `port/owrt-test/logs/board-p186-boot.log` | p186_boot 输出（CFE/TFTP/启动） |
| `port/owrt-test/logs/board-p186-build.log` / `board-p186-build.sh` | 构建输出与脚本 |
| `port/owrt-test/logs/board-p186-pktmon-icmp.txt` | Windows pktmon 抓包摘录（echo request + 板回 ICMP 3/3 的 hex） |
| `port/owrt-test/logs/p186_boot.py` / `p186_sh.py` | 本轮上板/命令脚本 |
| `port/owrt-test/k618p186.elf` / `.dtb` | 产物（md5 见 §1） |
| `port/xrdp/xrdp_m3_probe_main.c`、`xrdp_m3_netdev.c`、`xrdp_m3_netdev.h` | P2 改动（未 commit） |

**板子/环境状态**：p186 1 次冷启（14:51→14:54 boot）；全部验证后 `python3 hap.py off` → `off -> OK`；`board: 192.168.1.254:80/22/23 closed, ping FAIL`；`ip neigh`/Windows 邻居 `192.168.2.77 → 20-78-52-c9-7d-3e` 保留、Windows if12 `以太网 10` 仍 192.168.2.104/24（协商 5 Gbps）；未写 eMMC/flash；M9 树未动；串口中继 `com7relay.ps1` 仍在 Windows 上运行（COM9 115200）。

**复现命令（p186 串口 shell）**：
```sh
insmod /lib/modules/6.18.69/bcm_lport_phys.ko
insmod /lib/modules/6.18.69/xrdp_m3_probe.ko stage=3 enable_writes=1 \
  lport_ports=0x10 phy_init=1 phy_poll=60 phy_poll_interval_ms=100 \
  phy_wait_ms=30000 link_cfg=1 netdev_mode=1 nd_lport_mask=0x10 diag=1
ip link set m3lan4 up
ip addr add 192.168.2.77/24 dev m3lan4
/etc/init.d/firewall stop        # 测试必需（否则默认 fw4 对未入 zone 的 m3lan4 回 ICMP 3/3）
# Windows: ping -n 5 -S 192.168.2.104 192.168.2.77   → 5/5
```
