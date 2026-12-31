# M8 SFP-3 P1 板测结果：p199 `sfp_dp init ready=1` / m3sfp0 注册成功，但 PON RX 未观测到帧；p199off 零写对照通过

日期：2026-12-31 06:12–06:26（UTC+8）。两轮均为独立冷启：p199（SFP-3 P1，AE + PON data path）与 p199off（`sfp_dp=0`/`pon_mode=off` 对照）。全程只上板执行与日志归档，未改驱动源码、未构建、未 rmmod AE、未写 eMMC。

## 1. 产物与台架核对

| 文件 | md5 | sha256（与 lead 给定值一致） |
|---|---|---|
| `port/owrt-test/k618p199.elf` | `dcc66e959e0d54536fc29d7c6095c3e8` | `f29e31f6d1f412c115238a0f1692a8431454e5bf1dbfae6544e214c8a9111fdd` |
| `port/owrt-test/k618p199off.elf` | `788018c334ac8d17fdcc2be9719c9044` | `b5e56bbef1a92a3abe496dffc8f19c419f6bc44880fc008acb1c25b16f660934` |
| `port/owrt-test/k618p199.dtb` | `3e9ecab17c3cfdecfec12f151f0342bc` | `910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5` |
| `port/owrt-test/k618p199off.dtb` | `3e9ecab17c3cfdecfec12f151f0342bc` | 同 p190/p199 dtb |

- 以上 4 件已复制到 `/mnt/c/tftproot/` 并复算 md5 一致（`p199-artifacts-sha.txt`）。
- 台架：`p125_boot.py`（HA off→on + CFE `set_port 1`/`ldt`/`r`）；串口 Windows 桥接 `/mnt/c/temp/serial.log`，TFTP `C:\tftproot`，WSL `tsrv.py` 在跑。
- HA 冷启前：`entity=off / siblings on_p_2_1=off switch_p_7_1=off / V=236 W=0 mA=0`。

## 2. 两轮结果总表

| 项 | p199（SFP-3 P1） | p199off（零写对照） |
|---|---|---|
| 冷启 | `booted True panic False`（串口保存 30296 B，`board-p199.log`） | `booted True panic False`（保存 30305 B，`board-p199off.log`） |
| 内核/ cmdline | `6.18.69`；`root= rootwait ...`；`mmcblk`=0 | `6.18.69`；`root= rootwait ...`；`mmcblk`=0 |
| loaded marker | `m3-2026-12-31-p199 loaded` ×2（`17.574`） | 同 ELF 系列 marker `m3-2026-12-31-p199 loaded` ×2（`17.885`）；**无** `p199off loaded` 字符串，`sfp_dp=0`、`pon_mode=off` 确认身份 |
| `sfp_ae` dmesg 行数 | 18（`bring-up OK rc=0`、`SERDES_STATUS=0x7d` 6/6、`XPCSRX_RX_STATUS=0x20`、`CWLOCK=1`、`CWLOSS=0`） | **0** |
| `sfp_dp` dmesg 行数 | 12（含 `init done ... ready=1`、`rc=0`） | **0** |
| `p199 SFP` 打印 | 有（AE request / AE done / dp done） | 0 |
| `DIAG tx` 行数 | **0** | **0** |
| Oops/BUG/panic/Call Trace | **0** | **0** |
| `m3sfp0` | 已注册（ifindex 8，MAC `2e:bf:ca:5d:d0:9a`）；默认 DOWN，手动 `ip link set m3sfp0 up` 后 `UP,LOWER_UP state UP`、`operstate=up`、`carrier=1` | **不存在**（`ip: can't find device 'm3sfp0'`） |
| `if27`（以太网 9） | `Up / 10 Gbps / Connected`，IPv4 `192.168.1.101/24` | `Disconnected / 0 bps` |
| LAN 回归（host if20→.77，源 `-S 192.168.1.100`） | **5/5**（5 发 5 收 0% loss，<1ms TTL=64） | **5/5**（1ms/0ms TTL=64） |
| m3lan1 | `UP,LOWER_UP master br-lan` MAC `20:78:52:c9:7d:3c` | 同左 |
| ifstatus lan | `up=true pending=false l3_device=br-lan proto=static 192.168.1.77` | 同左 |
| hostapd | 3 进程（2555/2596/2652） | 3 进程 |
| `/proc/sfp_eeprom` | `eeprom_ok=1 byte0=03 byte2=21 byte8=04 vendor=OEM part=XP-DG10-1.5m` | 同左 |
| 收尾 HA off | off 前 `V=236 W=12 mA=50`；13 s 后 `entity=off / siblings on_p_2_1=off switch_p_7_1=off / V=236 W=0 mA=0`；host ping .77 不可达（Destination host unreachable） | off 前 `V=236 W=12 mA=50`；13 s 后 `entity=off / on_p_2_1=off switch_p_7_1=on / V=236 W=12 mA=50`（既有 W/sibling 异常）；host ping 不可达 |

## 3. p199 关键 dmesg 摘录（全部 sfp_dp / sfp_ae 判据）

### 3.1 `sfp_dp` 全部行（dmesg `grep -c 'sfp_dp'`=12；连同 request/done 上下文共 14 行）

```text
[   34.208647] xrdp_m3: p199 SFP AE request pon_mode=ae10 pon_laser=1 sfp_dp=1
[   34.299271] xrdp_m3: p199 SFP AE done rc=0 (LAN/WiFi continue regardless)
[   34.299277] xrdp_m3: sfp_dp: p199 PON data path start mode=ae10 mask=0xf rx_path=0 tx_path=0
[   34.377224] xrdp_m3: sfp_dp: EPN/LIF up mode=ae10 RESET 0x000071->0x000077
[   34.377231] xrdp_m3: sfp_dp: EPN ctl0=0x60001173 ctl1=0x040006 up=0x000001 usfec=0x000001 max_frame=10000
[   34.377239] xrdp_m3: sfp_dp: LIF pon_ctl=0x10118a iop=0x2000206 fec=0x000007 sec=0xc4014c0c llid0=0x015555
[   34.377245] xrdp_m3: sfp_dp: EPN main_int_status(rd)=0x000001
[   34.377317] xrdp_m3: sfp_dp: data_path_init_fiber(MAC_TYPE_XEPON) rc=0
[   34.377322] xrdp_m3: sfp_dp: BBH_RX_WAN exc_en=0 (normal VIQ8 group0/core4)
[   34.377338] xrdp_m3: sfp_dp: flow0 -> vport0, def_flow ctx_index=16 action=host cntr=5
[   34.377365] xrdp_m3: sfp_dp: vport0 cfg sa_en=1 da_en=1 sa_miss=1 da_miss=1
[   34.377809] xrdp_m3: sfp_dp: m3sfp0 registered mac=2e:bf:ca:5d:d0:9a mtu=1500 (TX P2 not implemented; sfp_tx_path=0)
[   34.377818] xrdp_m3: sfp_dp: init done mode=ae10 mask=0xf ready=1
[   34.377822] xrdp_m3: p199 SFP dp done rc=0 (LAN/WiFi continue regardless)
```

与 `M8-sfp-sfp3-p199-code.md` 预期对照：`RESET 0x71->0x77`、`EPN ctl0=0x60001173 ctl1=0x00040006`（实读 `0x040006`，前导零省略）、`max_frame=10000`、`LIF fec=0x7 sec=0xc4014c0c llid0=0x15555`、`data_path_init_fiber rc=0`、`BBH_RX_WAN exc_en=0`、`flow0 -> vport0 ctx_index=16 action=host`、`vport0 sa_en=1 da_en=1 sa_miss=1 da_miss=1`、`init done ready=1` 全部出现；偏差仅 `EPN usfec=0x000001`（预期文本写 `0x00000000`，实际硬件读回 1，非错误）与 `EPN main_int_status(rd)=0x000001`。

### 3.2 `sfp_ae` verdict / 链路

```text
[   34.287568] sfp_ae: p198[X] idle-RAM INIT DONE; running tail
[   34.299245] sfp_ae: verdict(mid=00000043) SERDES_STATUS=0000007d ok_bits=6/6(PLL0=1 RXCLK=1 TXCLK=1 RX_LOCK=1 ENERGY=1 SIGDET=1 PMI_ERR=0) PLL0_CAL=0x108 XPCSRX_RX_STATUS=0x20 CWLOCK=1 CWLOSS=0 XPCSRX_INT_STAT=0x60
[   34.299256] sfp_ae: bring-up OK rc=0 mode=ae10 laser_oe=1 gpio59=1 SERDES_STATUS=0000007d XPCSRX_RX_STATUS=0x20
```

- 全 18 行：`port/owrt-test/logs/p199-sfpae-all.txt`；`sfp_ae` 仅 34s 初始化触发一次，后续无重复写。
- `sfp_dp` 行数 12（`p199-initial.txt`）；`m3sfp0` 注册在 `34.377809`；`up` 动作日志在 `[73.699929] xrdp_m3: sfp_dp: m3sfp0 up`。

## 4. m3sfp0 状态与 RX 验证

### 4.1 接口状态与统计

- 初始化后（未 up）：`8: m3sfp0: <BROADCAST,MULTICAST> mtu 1500 qdisc noop state DOWN qlen 1000; link/ether 2e:bf:ca:5d:d0:9a`。
- `ip link set m3sfp0 up` 后（`p199-regression.txt`）：
  - `8: m3sfp0: <BROADCAST,MULTICAST,UP,LOWER_UP> mtu 1500 qdisc fq_codel state UP qlen 1000`
  - `/sys/class/net/m3sfp0/address` = `2e:bf:ca:5d:d0:9a`；`operstate`=`up`；`carrier`=`1`。
  - `statistics/`: `rx_packets=0`、`rx_bytes=0`、`rx_dropped=0`、`rx_errors=0`、`tx_packets=0`（另有 `tx_dropped=7`，为接口 up 后内核自身 IPv6/ND 发送尝试被无 TX 实现路径丢弃）。

### 4.2 从 Windows if27 注入帧（发送端证据）

- if27 状态：`Status=Up`、`LinkSpeed=10 Gbps`、`MediaConnectionState=Connected`、IPv4 `192.168.1.101/24`。
- `ping -n 6 -S 192.168.1.101 192.168.1.77`：6 发全部 `无法访问目标主机`（ARP 未解析）；`ping -n 4 -S 192.168.1.101 192.168.1.255`：4 发 4 超时。
- if27 TX 计数（`p199-host-stats-tx.txt`）：`SentUnicastPackets=149766` 不变；`SentBroadcastPackets`：
  - 首次 `arp -d` + ping .77 + ping .255 阶段 454 → 458（**+4** ARP 请求）；
  - 随后 20 个 UDP 广播（`UdpClient` 绑定 192.168.1.101 → 192.168.1.255:9，`p199-host-udp-bcast.txt`）阶段 466 → 486（**+20** 广播帧）。
  - 合计发送端确认至少 24 个广播/ARP 帧离开发卡口（另有组播永久条目 ARP/ICMP 等）。

### 4.3 板侧 RX 计数与 dump

- `m3sfp0` 自 `up` 后（多次采集 `p199-rx-board1.txt` / `p199-rx-board2.txt` / `p199-postcheck.txt`）：`rx_packets=0`、`rx_bytes=0`、`rx_dropped=0`、`rx_errors=0`、`tx_packets=0`、`tx_dropped=7` **始终无增长**（0 增长）。
- `/proc/net/dev`：`m3sfp0` RX 0、TX dropped 7；同期 `m3lan0/1`、`br-lan` 正常递增（LAN/WiFi 流量），说明不是全局 RX 中断停摆（`/proc/interrupts` `36: xrdp_m3_rx` 在 p199 结束为 1213）。
- **注意**：`p199` 的 `diag=0` 不打印逐包 `BBH_RX`/`dispatcher VIQ` 计数；现成只读入口 `p139_dump`/`p138_dump`/`diag_dump` 仅输出 RQ/RNR/ring0/feed16/DQM/VIQ28 等，未暴露 PON `BBH_RX inpkt/PM` 或 dispatcher `VIQ8/17` 包计数（见 `p199-live-dump.txt`、`p199-dumps.txt`）。因此该部分只能给出现有可观测项：

| dump/计数 | `t=302 s`（`p139_dump`） | `t=303 s`（`p138_dump`） | `t=344 s`（`diag_dump`+live） |
|---|---|---|---|
| `q268` / `RNR1 state` | `qok=1 q268=0x00000909 pend=0 qdqm=0`；`rnr1 pcs=0x19f4 cur_pc=0x67d0 idle=1 active=0 wake=3` | `rnr1 pc_sts cur_pc=0x15d0 prof=0xe000 trace_wp=0 idle=1 active=0 overrun=0` | `qm q=268 tot_pkts=0 tot_bytes=0 not_empty=0`；`q268_pdfifo=0x909 wr=9 rd=9`；`q256_pdfifo=0x909 wr=9 rd=9` |
| `ring0`（64 项） | `host_feed16 ridx=0 widx=0 shadow=1664/1663`；`host_ring0 r/w=0/0 shadow=0/0` | `host_ring0 shadow=0/0`；`host_ring0[0..3]` 为 PG 指针（无 SFP vport0 帧描述符）；`ring0_rdd 0/0` | **`host_ring0 shadow=43/43`；ring0 data `widx=43 ridx=43`；`ring0_rdd r/w=43/43`**（43 帧为 LAN/WiFi vport1..5 的普通广播/组播，非 vport0；`m3sfp0` 统计仍 0） |
| `feed16` | `rnr1 feed16 raw ... widx=1663 ridx=1664 entries=2048 drop=0 occupancy=2047`；`host_feed16 ridx=0 widx=0 shadow=1664/1663` | 同上 `widx=1663 ridx=1664` | `widx=1663 ridx=1707 shadow=1707/1706`，`feed_rdd 1707/1663` |
| `DQM` | `tokens=0x126(294) pushed=popped=8700 queued=0` | 同左 | `pushed=popped=9126 queued=0 tokens=294`，fpm `tokens=294`、`queued=0` |
| dispatcher / VIQ | — | `VIQ28 credit 3344`（控制面信用，非 VIQ8/17 包计数） | `dis vq_en=0x30ffffff`，`rnr grp0..5`、`rnr[0..4] pc` 正常；无 VIQ8/17 包计数可读 |

- 结论：**p199 P1 bring-up 全链成功（sfp_ae OK、sfp_dp rc=0/ready=1、m3sfp0 注册且可 up），但 RX 入口在本轮未观测到任何帧交付给 m3sfp0**；0 增长不是计数读取时机问题（持续 ~3 分钟后仍 0，且 if27 发送端确认 +24 广播/ARP 帧）。`ring0=43` 为既有 LAN/WiFi 流量，不可误算作 SFP RX。
- 已有现场保存：`p199-dmesg-tail.txt`（`dmesg | tail -n 300`，300 行）、`p199-dumps.txt`（p139+p138 dump）、`p199-live-dump.txt`（diag_dump），`p199-postcheck.txt`（postcheck + tail 300）。

## 5. p199off 零写对照

- `sfp_ae`=**0**、`sfp_dp`=**0**、`p199 SFP`=**0**、`DIAG tx`=**0**、`Oops/BUG/panic/CallTrace`=**0**；`/sys/module/xrdp_m3_probe/parameters/sfp_dp`=`0`、`pon_mode`=`off`；`dmesg | grep 'm3-2026-12-31-p199 loaded'` 仍为 2（该对照 ELF 复用 p199 构建 marker，故 `p199off loaded` 计数为 0，属正常；其 `sfp_dp=0/off` 证明身份）。
- 无 `m3sfp0` 设备；`m3sfp0` sysfs 不存在；`ls /sys/class/net` 只有 `br-lan lo m3lan0 m3lan1 m3lan4 wl0 wl1 wl2`；`if27` 为 `Disconnected / 0 bps`（对照无 AE 写，不建 10G 链路）。
- LAN ping host→`192.168.1.77` **5/5**；m3lan1/hostapd 3/EEPROM 均正常；`mmcblk`=0；`sfp:` 驱动 EEPROM 扫描行存在（WiFi autostart 的只读 `sfp_eeprom`，非 `sfp_ae`/写操作）。

## 6. 判据对照

| 判据 | 结果 | 说明 |
|---|---|---|
| p199 冷启成功、无 panic | 通过 | `booted True panic False` |
| `sfp_ae` p198 判据保持 | 通过 | `0x7d` 6/6、`RX_STATUS=0x20`、`CWLOCK=1`、`bring-up OK rc=0` |
| `EPN/LIF up`（RESET `0x71->0x77`） | 通过 | `0x000071->0x000077` |
| `data_path_init_fiber(MAC_TYPE_XEPON) rc=0` | 通过 | dmesg 原文 rc=0 |
| `flow0 -> vport0, def_flow ctx_index=16 action=host` | 通过 | `cntr=5` |
| `vport0 cfg sa_en=1 da_en=1 sa_miss=1 da_miss=1` | 通过 | dmesg 原文 |
| `m3sfp0` 注册 / MTU 1500 / MAC | 通过 | `2e:bf:ca:5d:d0:9a`；可 `ip link set up`，carrier=1 |
| `init done mode=ae10 mask=0xf ready=1`；`p199 SFP dp done rc=0` | 通过 | dmesg 原文 |
| LAN/WiFi 回归 | 通过 | ping 5/5、m3lan1 UP/LOWER_UP、hostapd 3、EEPROM OK |
| `DIAG tx`=0 / Oops=0 | 通过 | 两轮均 0 |
| RX 入口收到帧（m3sfp0 rx_packets 增长） | **未通过/未观测** | 发送端 +24 帧确认，板侧 m3sfp0 `rx_packets=0`、`rx_bytes=0`；需下一轮排查 PON RX 路径 |
| p199off 零写对照 | 通过 | 无 sfp_ae/sfp_dp、无 m3sfp0、if27 Disconnected、LAN ping 5/5、0 Oops |
| HA off | 通过（p199 W=0；p199off W=12 既有异常） | p199 off 后 entity/siblings off、V236 W0 mA0；p199off off 后 entity off 但 sibling `switch_p_7_1=on`、W=12 不变（既有 HA 现象） |

## 7. 异常、风险与下一步建议

1. **RX 0 增长（本任务唯一未通过判据）**：硬件链路（if27 10Gbps/Connected）、AE（`sfp_ae bring-up OK`）、PON data path 初始化（`sfp_dp rc=0/ready=1`）、`m3sfp0 up`（carrier=1）均成功，但 if27 发出的 ARP/广播帧未出现在 m3sfp0（`rx_packets=0`）；同时 ring0 43 帧均为 LAN/WiFi，不涉 vport0。可能原因（需下一轮验证，非本轮盲改）：
   - `EPN usfec=0x000001`（实际读回 1，文档预期 0）或 EPN/LIF RX 配置/使能位与真实 PON RX 不符；
   - `sfp_rx_path=0`（normal VIQ8/group0/core4）路径下 BBH_RX_WAN 未真正把帧送 dispatcher（`exc_en=0` 与 `sfp_rx_path=1` 的 A/B 是 p199 code 预留开关）；
   - 需要 `diag=1` 或新增只读 dump 查看 PON `BBH_RX inpkt/PM`、dispatcher `VIQ8/17`、PON ingress/PM 计数——当前 p199 只读入口未覆盖这些计数（`diag_dump`/p138/p139 无 BBH_RX PON/VIQ8/17 包计数），无法区分“未进 MAC”“进 MAC 未进 BBH”“进 BBH 未进 CPU”。
2. **可观测性缺口**：建议下一轮镜像增加（或允许模块参数 `diag=1`）PON BBH_RX inpkt/PM、dispatcher VIQ8/17、ring0 vport/flow/reason 的周期/一次性只读打印；否则 RX 未到 CPU 时无法定位环节。
3. **p199off marker 复用 p199 字符串**：对照轮 `p199off loaded`=0，但 `sfp_dp=0 / pon_mode=off` 参数与无 `m3sfp0`/无 `sfp_ae`/无 `sfp_dp` 可证明身份，无功能影响。
4. **HA**：p199 off 正常回到 `V=236 W=0 mA=0`；p199off off 后 13s 出现 `W=12` 不降且 sibling `switch_p_7_1=on`（与既往多轮 W/sibling 异常一致）。
5. **m3sfp0 `tx_dropped=7`**：接口 up 后内核 IPv6/ND 发送尝试所致，符合 P1 无 TX 实现；TX 留待 P2。

## 8. 日志索引（`port/owrt-test/logs/`）

- `board-p199.log`（p199 冷启串口 30296 B）、`board-p199off.log`（30305 B）、`p199-boot.out`、`p199off-boot.out`
- `p199-artifacts-sha.txt`
- `p199-initial.txt`（p199 初始化 dmesg 计数与 full lines）
- `p199-sfpae-all.txt`（18 行 `sfp_ae`）、`p199-regression.txt`（EEPROM/hostapd/m3lan1/ifstatus/m3sfp0 up 与 stats）
- `p199-host-pre.txt`、`p199-host-stats-tx.txt`、`p199-host-udp-bcast.txt`、`p199-rx-host.txt`
- `p199-rx-board1.txt`、`p199-rx-board2.txt`、`p199-dmesg-tail.txt`、`p199-dumps.txt`、`p199-live-dump.txt`
- `p199-postcheck.txt`（postcheck + dmesg tail 300）、`p199-ha-off.txt`
- `p199off-checks.txt`、`p199off-dmesg.txt`（p199 loaded marker + params）、`p199off-host-ping.txt`、`p199off-ha-off.txt`
- `/tmp/serial_p199.log`（p199 阶段完整 Windows 桥接串口副本，2.27 MB）；`/tmp/serial_p199_full.log`（含 p199off 的完整串口副本，2.30 MB）

## 9. 结论

p199 的 SFP-3 P1 bring-up **通过**：`sfp_ae` 全判据保持、`sfp_dp` 的 EPN/LIF up（`RESET 0x71->0x77`）、`data_path_init_fiber rc=0`、`flow0->vport0`、`vport0 cfg`、`m3sfp0 registered`（MAC `2e:bf:ca:5d:d0:9a`）、`init done ready=1` 全部成功；`m3lan1`/LAN ping/hostapd/EEPROM 回归通过、`DIAG tx`=0、0 Oops；p199off 零写对照干净（无 sfp_ae/sfp_dp/m3sfp0，if27 Disconnected，LAN 5/5，0 Oops）。遗留问题：**RX 入口未观测到帧**（发送端 +24 帧确认、m3sfp0 `rx=0`），需在下一轮以 `sfp_rx_path=1` A/B 或 `diag=1` + PON BBH_RX/VIQ8/17 计数进一步定位。
