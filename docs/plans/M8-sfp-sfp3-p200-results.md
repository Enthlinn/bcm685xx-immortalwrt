# BGW320 6.18 移植 — SFP-3 P2 板测结果（p200 / p200x / p200off）

- 日期：2026-12-31
- 执行：board-b1（唯一板锁）；只做板端执行与日志归档，**未改源码/未构建/未 rmmod AE/未写 eMMC**
- 结论：**p200 RX 路径打通并验证（PASS）**。Windows if27 强制发出的 513 帧在
  `XIF pmc_rx` → `EPN/BBH_RX[8] inpkt` → `DISP VIQ8 credit` → `m3sfp0 rx_packets`
  四段**1:1 增长（各 +513）**，BBH/XIF 错误计数全 0。p200off 对照干净。p200x 按
  lead 步骤 5“仅当 p200 仍 0 才跑”**未执行**（p200 已通）。

---

## 1. 产物与镜像校验

镜像均在 `/home/enthlinn/BGW320/port/owrt-test/`，已复制/核对 `/mnt/c/tftproot/`；
完整清单见 `port/owrt-test/logs/p200-artifacts-sha.txt`。

| 文件 | md5 | sha256 |
|---|---|---|
| `k618p200.elf` | `05cada17aca5f5d1b92d69e4ad627108` | `9b0ba89ed22b80830a356a19d222c9c7af07c597b1bf41b8bc839283ddd96cf9` |
| `k618p200x.elf` | `43e48403df05a94292c5a5199abbfcc9` | `917415ae20b4568c046c029d03592c2b6797dad0bd41eaa39a6e0bcbab7358e2` |
| `k618p200off.elf` | `c9037cf131cbf4cf36fc6d8e9a3b56c5` | `849aa28c5eb21c8aa22e1ff44f0b56da2fe3270f248ac2f84ea2f6bfab420731` |
| `k618p200.dtb` | `3e9ecab17c3cfdecfec12f151f0342bc` | `910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5` |
| `k618p200x.dtb` | `3e9ecab17c3cfdecfec12f151f0342bc` | 同 `k618p200.dtb` |
| `k618p200off.dtb` | `3e9ecab17c3cfdecfec12f151f0342bc` | 同 `k618p200.dtb` |

p200x/p200off 的 DTB 已补复制到 tftproot 并校验 md5 一致。

---

## 2. p200 冷启（2026-12-31 07:42–07:43）

命令：`TAG=p200 timeout 300 python3 port/owrt-test/p125_boot.py`

- `set_port 1` 成功；`ldt 192.168.1.100:k618p200.dtb` → `Finished loading 7661 bytes`；
  `booted True panic False`；`board-p200.log` 30279 B；`/tmp/serial_p200.log` 已保存（全量串口历史）。
- `uname -r` = `6.18.69`；cmdline `root= rootwait console=ttyS0,115200 earlycon loglevel=4 panic=10 ...`，`mmcblk`=0。
- **marker 缺失（非失败）**：`dmesg | grep -c 'm3-2026-12-31-p200 loaded'` = 0；
  `dmesg | head` 最早保留时间戳为 `[17.714274] xrdp_m3: WANBBH idx=4 ...`，p200
  `loaded` 行在 dmesg ring 覆盖前已丢失；串口 console `loglevel=4` 不输出 pr_info，故
  `board-p200.log` 也无该行。模块 autoload 证据为 34s 的 `sfp_dp`/`sfp_diag` 行与
  `lsmod` 中 `xrdp_m3_probe`。**建议下一轮在 10s 前抓 dmesg 或临时提高 console 级别保存 marker。**
- `dmesg | grep -c`：`sfp_ae`=18、`sfp_dp`=14（含 1 行 p199 AE request 上下文）、
  `sfp_diag[init]`=12、`DIAG tx`=0、`Oops|BUG:|panic|Call Trace`=0。
- `sfp_ae`（18 行，`p200-initial.txt`）：`SERDES_STATUS=0x7d ok_bits=6/6`、
  `XPCSRX_RX_STATUS=0x20 CWLOCK=1 CWLOSS=0`、`bring-up OK rc=0 mode=ae10 laser_oe=1 gpio59=1`。
- `sfp_dp` 全部关键行（`p200-initial.txt`）：
  - `p200 PON data path start mode=ae10 mask=0xf fix_mask=0x3f rx_path=0 tx_path=0 diag=1`
  - `p200 fix=0x3f EPN/LIF up mode=ae10 RESET 0x000071->0x000077`
  - `EPN ctl0=0x60000173 ctl1=0x040006 up=0x000001 usfec54=0x000000 fb50=0x000001 max_frame=10000 spare=0x000002 rptlen=0x000054 mingnt=0x000064 l1rst=0x000000 l2rst=0x000000 int_mask=0x000000`
  - `EPN onu_mac=0x83d9acb1/0x002210 (link0 LO/HI) mac=22:10:83:d9:ac:b1`
  - `LIF pon_ctl=0x10118a iop=0x2000206 fec=0x000007 sec=0xc4014c0c llid0=0x015555 mpcp_off=0xf4`
  - `XIF llid0(rd)=0x015555 (fix bit0=1)`
  - `EPN main_int_status(rd)=0x000001`
  - `data_path_init_fiber(MAC_TYPE_XEPON) rc=0`
  - `BBH_RX_WAN exc_en=0 (normal VIQ8 group0/core4)`
  - `flow0 -> vport0, def_flow ctx_index=16 action=host cntr=5`
  - `vport0 cfg sa_en=1 da_en=1 sa_miss=1 da_miss=1`
  - `m3sfp0 registered mac=22:10:83:d9:ac:b1 mtu=1500 (TX P2 not implemented; sfp_tx_path=0)`
  - `init done mode=ae10 mask=0xf ready=1`；`p199 SFP dp done rc=0 (LAN/WiFi continue regardless)`
- `sfp_diag[init]` 12 行（`p200-initial.txt`）：
  - `LIF pon=0x10118a iop=0x2000206 fec=0x000007 sec=0xc4014c0c int=0x000010 llid0=0x015555 mpcp_off=0x000024`；`LIF RX agg_good=0 agg_mpcp=0 agg_err=0 undersz=0 oversz=0 crc8=0 line_err=0`
  - `EPN ctl0=0x60000173 ctl1=0x040006 up=0x000001 fb50=0x000001 usfec54=0x000000 spare=0x000002 rptlen=0x000054 mingnt=0x000064 l1rst=0x000000 l2rst=0x000000 int_st=0x000001 int_mask=0x000000`
  - `EPN onu_mac=0x83d9acb1/0x002210 (link0 LO/HI)`
  - `XIF ctl=0x0240f3 llid0=0x015555 mac_mode=0x000002 sec=0x00004a pmc_rx=0 xpn_data=0 xpn_mpcp=0 xpn_oam=0 xpn_ovs=0 sec_abort=0`（`mac_mode=2` 与 p199 一致；代码文档预期 `1`，记为文档/实测差异，非故障）
  - `XPCSRX int=0x000060 fr_ctl=0x000094 fec_ctl=0x000014 status=0x000020 cwlock=1 cwloss=0 state=0x000006 misbrst=0 idle_good=0 idle_err=0 fec_nq=0/0 cw_fail=0 cw_tot=0 fec_cor=0/0`
  - `XPCSTX ctl=0x004263 mac_mode=0x000002`
  - `BBH_RX[8] get_rc=0 pkten=1 sbpmen=1 mac=1/gpon=1 pat_en=1 exc_en=0 viq=8/17 disp_bb=18 sbpm_bb=48 sop=18 flowth=255 crc_omit=0 excl(ploam=0 prio3=0 pause=0 pfc=0 ctrl=0) min=64/16/64/64 max=1536/1536/1536/1536`
  - `BBH_RX[8] pattern data=0x88080000/0x000000 mask=0xfffe0000/0x000000 off=1`
  - `BBH_RX[8] PM inpkt=0 crc=0 short=0 long=0 no_sbpm=0 disp_cong=0 no_sdma=0 ploam_nosdma=0 ploam_cong=0 err(...)=0`
  - `BBH_RX[8] raw ... bbhcfg=0x301215 dispviq=0x001108 patlsb=0x88080000 patmsb=0x000000 masklsb=0xfffe0000 maskmsb=0x000000 exclq=0x010100 enable=0x000003 macmode=0x000003 inpkt=0x000000 dispcong=0x000000 nosbpm=0x000000 nosdma=0x000000`
  - `DISP vq_en=0x30ffffff viq8=1/17=1 viq8(credit=16 bb=45 trgt=2 dest=0 rc=0) viq17(credit=4 bb=45 trgt=3 dest=0 rc=0)`

**冷启判据**：`ctl0=0x60000173`（bit12=0）、`XIF llid0=0x15555`、`EPN onu_mac` 与
`m3sfp0` 一致、`BBH_RX[8]` `pkten/sbpmen/mac/gpon/pat_en` 全 1 且 `exc_en=0`、
`viq=8/17`、`DISP VIQ8/17=1`、`init done ready=1` —— **全部命中**。

---

## 3. LAN / WiFi 回归（p200）

- host `ping -n 5 -S 192.168.1.100 192.168.1.77`：**5/5，0% loss，TTL=64**（`p200-host-pre.txt`）。
- `m3lan1`: `UP,LOWER_UP master br-lan`，MAC `20:78:52:c9:7d:3c`。
- hostapd：3 个进程（PID 2554/2595/2650）；`/proc/sfp_eeprom`：`eeprom_ok=1`，`part=XP-DG10-1.5m serial=L519A26082700021`。
- if27（Windows「以太网 9」）：`Up / 10 Gbps / Connected`，IP `192.168.1.101/24`。
- 测试后再次 host ping `.77`：**5/5**；if27 仍 `Up 10 Gbps Connected`；`p200-lan-regression2.txt`。

---

## 4. `m3sfp0` up 与 RX 计数链（核心）

### 4.1 `m3sfp0` 状态
- `ip link set m3sfp0 up` 后：`UP,LOWER_UP state UP`，MAC `22:10:83:d9:ac:b1`，`operstate=up`，`carrier=1`。
- 刚 up 时出现短暂 stats 同步差异：sysfs `rx_packets=0`，`/proc/net/dev` 已是
  `rx_bytes=4872 rx_packets=4`；至 137 s 两者均为 `7 / 5441`（后续一致）。记录为观测差异，非丢包。
- 运行期 `m3sfp0` 无 IP（预期；本轮只做二层 RX 计数）。

### 4.2 `sfp_diag[diag_dump]` 与 `m3sfp0` 计数对照

> 注：`XIF pmc_rx` 与 `BBH_RX[8] PM inpkt` 为**读清零**计数器；表中“本段增量”为
> 本次读取值（即上次读取后新增帧数），`DISP viq8 credit` 为累计值。

| 时刻 / 采样 | 事件 | XIF `pmc_rx`（增量） | BBH_RX[8] `inpkt`（增量） | DISP `viq8 credit` | `m3sfp0` rx_packets / rx_bytes | 错误计数 |
|---|---|---|---|---|---|---|
| 137.35 s 基线1 | `m3sfp0` up 后 | 273（自 init 累计，读清） | 273（同） | 289 | 7 / 5441 | 全 0 |
| 192.56 s 基线2 | 空闲 55 s（背景流量） | 18 | 18 | 307（+18） | 25 / 17029（+18） | 全 0 |
| 247.78 s after1 | 首次尝试（route 仍经 if20；未验证 host 计数） | 15 | 15 | 322（+15） | 40 / 27193（+15） | 全 0 |
| **290.06 s after2** | **if27 强制 500 UDP 广播 + 3 ARP** | **513** | **513** | **835（+513）** | **553 / 62605（+513）** | **全 0** |
| postcheck（5:52） | 背景流量继续 | — | — | — | 565 / 73197（+12） | 全 0 |

- **after2 证据（决定性）**：
  - Windows if27 `Get-NetAdapterStatistics -Name`：`SentBroadcastPackets` 560 → **1073（+513）**；
    `SentUnicastPackets` 149766 不变；`udp_sent=500`，另 3 个 ARP 请求（`ping -S 192.168.1.101 192.168.1.77`，
    无 IP 故 ARP 未获应答，ping 返回“无法访问目标主机”属预期）+ 约 10 帧背景。
  - 板侧 `dmesg`（`p200-diag-after2.txt`）：
    - `sfp_diag[diag_dump] XIF ... pmc_rx=513 xpn_data=0 xpn_mpcp=0 xpn_oam=0 xpn_ovs=0 sec_abort=0`
    - `sfp_diag[diag_dump] BBH_RX[8] PM inpkt=513 crc=0 short=0 long=0 no_sbpm=0 disp_cong=0 no_sdma=0 ploam_nosdma=0 ploam_cong=0 err(crc_ploam=0 third_flow=0 sop_sop=0 nosbpm_ploam=0)`
    - `sfp_diag[diag_dump] DISP vq_en=0x30ffffff viq8=1/17=1 viq8(credit=835 bb=45 trgt=2 dest=0 rc=0) viq17(credit=4 bb=45 trgt=3 dest=0 rc=0)`
    - `sfp_diag[diag_dump] XPCSRX ... status=0x000020 cwlock=1 cwloss=0 state=0x000006 ... cw_fail=0 cw_tot=0 fec_cor=0/0`
  - `m3sfp0`: `rx_packets 40→553 (+513)`，`rx_bytes 27193→62605 (+35412)`，`rx_dropped=0`，`rx_errors=0`；
    `tx_packets=0`，`tx_dropped=7`（内核 IPv6/ND 发送尝试，非 RX 故障）。
- **首个不增长段**：**无**。从 XPCSRX（cwlock=1）→ XIF `pmc_rx` → EPN/BBH_RX[8] `inpkt`
  → DISP VIQ8 `credit` → `m3sfp0 rx_packets` 全部逐帧 1:1 增长。
- **注意**：`XIF xpn_data/xpn_mpcp/xpn_oam/xpn_ovs` 始终为 0，不能作为数据帧判据；
  AE10 模式下有效计数是 `XIF pmc_rx`。`XIF mac_mode=2` 与 p199 一致（文档预期 1 的差异见 §2）。
- **P138 `diag_dump` 观测**：290 s（513 帧之后）`host_ring0 va=... entries=64 ... ridx=0 widx=0 shadow=51/51`；
  `idx ring0_rdd r/w=51/51 | feed16_rdd r/w=243/127`。**该值远小于 `m3sfp0 rx_packets=553`，
  未体现 513 帧**（仅此一次采样，未取得更早的 P138 对照）；说明 p200 的 SFP RX 交付到
  `m3sfp0` 的路径不体现为 P138 的 `host_ring0` 计数（或该 dump 的 ring0 只覆盖 LAN/vport1+
  流量）。这是与代码文档 §6.2“ring0 出现 PON 帧”判据的差异，需源码侧确认 SFP RX 的
  CPU 环/交付路径；但端到端二层 RX 已由 `m3sfp0` 与 XIF/BBH/DISP 1:1 证据证实。

### 4.3 基线 diag_dump 其他段（空闲）
- `sfp_diag[diag_dump]` 每次 12 行；4 次触发共 48 行（`dmesg | grep -c 'sfp_diag\[diag_dump\]'`=48）。
- `live[diag_dump]`：`dis gbl disp_en=1 rdy=1 vq_en=0x30ffffff`；`qm q=160/256/257/258/267/268 tot_pkts=0`；
  `qm cfg256 rc=0 wred=13 copy_ddr=0 ddr_copy_dis=0 agg_dis=1 fpm_ug=3`；`various all zero`；
  `rnr[0..4]` 正常（`gctl=0x01ffe701`、`chg=1`、`idle=0->0`）；`dis tsk_to_rg[07..31]=0`。
- 注意：`diag_dump` 不输出 `p139_dump` 的 `ring0/feed16` 旧格式行（p200 改为 `P138 diag_dump`）。

### 4.4 发帧前 host 路由注意（重要方法学）
- Windows 默认 `Find-NetRoute -RemoteIPAddress 192.168.1.77` 选 **if20**（metric 10），
  不是 if27（metric 256）；直接 `ping 192.168.1.77` 走 LAN/if20，不能测 PON。
- 本轮发帧强制走 if27 的方法：`ping -S 192.168.1.101 192.168.1.77` 和
  `UdpClient` 绑定本地端点 `192.168.1.101:0` 后发送 `192.168.1.255:5000`；同时
  if27 `SentBroadcastPackets` 实测 +513 证实帧确从 if27 发出。第一次尝试临时
  `New-NetRoute 192.168.1.77/32 InterfaceIndex 27` 已验证 `Find-NetRoute` 选 if27，随后删除。
- `Disable-NetAdapter -InterfaceIndex 20` 报参数不支持（该 cmdlet 需 `-Name`）；if20 始终 Up，
  `Find-NetRoute` 默认仍回 if20；未影响已强制走 if27 的测试。

---

## 5. p200 收尾

- 运行约 5 分 52 秒后：`m3sfp0 rx=565 / 73197 bytes`、`rx_dropped=0`、`tx_dropped=7`；
  IRQ `36: xrdp_m3_rx = 1418`（`/proc/interrupts` 仅 36 属于 xrdp；无 39/40/52/53/54 行，
  WiFi 为 95/96/97 dhdpcie，与 p199 的 IRQ 表一致）。
- `dmesg`：`Oops|BUG:|panic|Call Trace`=0，`DIAG tx`=0。
- **HA off**（`p200-ha.txt`）：off 前 `entity=on / siblings on_p_2_1=on switch_p_7_1=on / V=233 W=12 mA=51`；
  `AFTER: off -> OK`；13 s 后 `entity=off / on_p_2_1=off / switch_p_7_1=on / V=233 W=12 mA=51`；
  `board ping FAIL`。**W=12、mA=51 未归零，且 sibling `switch_p_7_1` 仍 on**（既有 HA 计量/联动异常，与 p199off 相同）。

---

## 6. p200off 对照（2026-12-31 07:50–07:52）

- 冷启：`TAG=p200off`，`booted True panic False`，`board-p200off.log` 30288 B；
  `/tmp/serial_p200off.log` 已保存。
- `uname -r=6.18.69`，cmdline 同上；`mmcblk`=0。
- `dmesg | grep -c`：`sfp_ae`=0、`sfp_dp`=0、`sfp_diag`=0、`DIAG tx`=0、`Oops|BUG:|panic|Call Trace`=0。
- `/sys/class/net`：`br-lan lo m3lan0 m3lan1 m3lan4 wl0 wl1 wl2` —— **无 `m3sfp0`**。
- `lsmod`：`xrdp_m3_probe` 自动加载（与 p200 相同）；hostapd 3 个（2502/2581/2617）；EEPROM ok。
- LAN 回归：host ping `.77` **5/5**；if27 `Disconnected / 0 bps / Disconnected`；if20 `Up 1 Gbps Connected`。
- **HA off**（`p200off-ha.txt`）：off 前 `V=233 W=7 mA=30`；`off -> OK`；13 s 后
  `entity=off / on_p_2_1=off / switch_p_7_1=on / V=233 W=7 mA=30`；`board ping FAIL`（W 异常同前）。

---

## 7. 判据结论

| 判据 | 结果 | 证据 |
|---|---|---|
| p200 冷启 `sfp_ae` 18 行 / `CWLOCK=1` / `SERDES 0x7d` / `bring-up OK` | **PASS** | `p200-initial.txt` |
| p200 `sfp_dp` 全部行、`ctl0=0x60000173`、`XIF llid0=0x15555`、`EPN onu_mac`、`init done ready=1` | **PASS** | `p200-initial.txt` |
| p200 `sfp_diag[init]` 12 行、`BBH_RX[8]` 配置 / `DISP VIQ8/17` | **PASS** | `p200-initial.txt` |
| p200 marker 行 | **未见（dmesg ring 覆盖；非加载失败）** | `p200-loaded.txt`、`p200-dmesg-head.txt` |
| p200 LAN/WiFi 回归 | **PASS** | `p200-host-pre.txt`、`p200-lan-regression2.txt` |
| `m3sfp0 up`（carrier=1/UP） | **PASS** | `p200-regression.txt` |
| if27 发帧后 RX 链各段增长 | **PASS（无断点；各 +513）** | `p200-host-tx2.txt`、`p200-diag-after2.txt` |
| `m3sfp0 rx_packets` > 0 | **PASS（0 → 565）** | `p200-postcheck.txt` |
| BBH/XIF 错误计数（crc/short/long/no_sbpm/disp_cong/no_sdma/ploam） | **全 0** | `p200-diag-after2.txt` |
| P138 `host_ring0` 出现 PON 帧 | **未见增长（290 s 时 r/w=51/51，远小于 m3sfp0 553）；与 `m3sfp0` +513 不一致，待源码确认** | `p200-dumps2.txt` |
| Oops/BUG/panic | **0** | `p200-initial.txt`、`p200-postcheck.txt`、`p200off-initial.txt` |
| p200off 无 sfp_ae/sfp_dp/sfp_diag/DIAG tx/m3sfp0、LAN 5/5 | **PASS** | `p200off-initial.txt`、`p200off-host.txt` |
| HA off（p200/p200off） | **执行成功；W 未归零且 sibling on（既有异常）** | `p200-ha.txt`、`p200off-ha.txt` |

**总体**：p200 的 PON RX 数据面（SERDES→XPCS→XIF→EPN/BBH_RX[8]→dispatcher VIQ8→
`m3sfp0`）**打通并验证**；p200 对比 p199 的 `sfp_fix_mask=0x3f`（bit12=0、XIF llid0
修 bit0）解决了 RX 0 增长问题。p200x 按 lead 条件未跑；若需验证 exclusive VIQ17
（`exc_en=1`/VIQ17/group1/core1）可后续单独一轮。

---

## 8. 异常、限制与下一步建议

1. **marker 未保存**：p200 `m3-...-loaded` 在 dmesg ring 覆盖前丢失（dmesg 最早 17.714s），
   `board-p200.log` 因 loglevel=4 也无该行；模块身份由 `sfp_dp`/`sfp_diag`/lsmod 证明。
   建议后续冷启在 12–15 s 内抓一次 `dmesg | grep loaded`，或临时提高 console 级别。
2. **P138 `host_ring0` 不增长**：513 帧全部到达 `m3sfp0`，但 `P138 diag_dump` 的
   `host_ring0 r/w=51/51`、`feed16_rdd r/w=243/127` 未同步 +513；需核对 p200 的 SFP RX
   交付路径（是否直接 `netif_rx`/专用 ring，P138 ring0 是否只统计 LAN ring），并在
   下一轮补充 `rdd_rx_flow`/vport0 计数或对应 SFP ring dump。
3. **`XIF mac_mode=2`**：实测 `XIF ctl=0x0240f3 mac_mode=0x000002`，代码文档预期 1；
   p199 同值且 RX 正常，建议以实测为准修正文档。
4. **`XIF xpn_*` 恒 0**：数据帧计数用 `XIF pmc_rx` / `BBH_RX[8] inpkt`；`xpn_data` 在 AE10
   模式下不计数，文档判据中不应把它当帧计数。
5. **Windows 路由/统计方法**：默认 `Find-NetRoute .77` 走 if20（LAN）；测 PON 必须绑定
   源 `.101` 或临时 `/32` 路由经 if27，并核对 `SentBroadcastPackets` 增量；`Get-NetAdapterStatistics`
   用 `-Name` 而非 `-InterfaceIndex`。
6. **`m3sfp0` sysfs/proc 初始不同步**：刚 up 时 sysfs `rx_packets=0`、`/proc/net/dev` 已
   4/4872；数秒后一致（7/5441）。报告以最终一致值为准。
7. **HA 计量异常**：p200 off 后 `V=233 W=12 mA=51`、p200off off 后 `V=233 W=7 mA=30`，
   sibling `switch_p_7_1=on` 未随 off 关闭；与 p198/p199off 相同，属既有 HA 问题，
   非本轮镜像引入；建议 lead 另行处理 HA 计量/联动。
8. **p200x 未执行**：因 p200 已通过；若 lead 仍需 normal VIQ8 vs exclusive VIQ17 对照，
   可安排单独一轮（镜像/DTB 已在 tftproot，sha 已记录）。
9. **建议下一轮**：若要继续验证 RX 路径稳定性/多流，做长时间 if27 单播/组播/广播混合压力
   + `m3sfp0` RX/`BBH_RX[8]` 错误计数 + `rdd_rx_flow` vport0 计数；并确认 `m3sfp0` 是否
   需要 `br-lan`/IP 配置做三层测试（当前仅二层 RX）。

---

## 9. 日志与文件清单

板端/主日志（`port/owrt-test/logs/`）：
- `board-p200.log`、`board-p200off.log`、`p200-boot.out`、`p200off-boot.out`
- `p200-artifacts-sha.txt`
- `p200-initial.txt`、`p200-loaded.txt`、`p200-dmesg-head.txt`
- `p200-host-pre.txt`、`p200-regression.txt`、`p200-lan-regression2.txt`
- `p200-host-routes.txt`、`p200-host-tx.txt`、`p200-host-tx2.txt`
- `p200-diag-baseline.txt`、`p200-diag-baseline2.txt`、`p200-diag-after1.txt`、`p200-diag-after2.txt`
- `p200-dumps.txt`、`p200-dumps2.txt`、`p200-postcheck.txt`、`p200-ha.txt`
- `p200off-initial.txt`、`p200off-host.txt`、`p200off-ha.txt`
- `/tmp/serial_p200.log`、`/tmp/serial_p200off.log`（全量串口日志）

关键 dmesg 原文摘录见 `p200-initial.txt`、`p200-diag-baseline2.txt`、
`p200-diag-after2.txt`、`p200-dumps2.txt`；p200off 见 `p200off-initial.txt`。
