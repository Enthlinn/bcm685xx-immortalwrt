# M8 SFP-3 P3 板测结果：p201（sfp_dp TX）与 p201off 对照

日期：2026-12-31 08:22–08:42（Asia/Shanghai）
执行：board-b1（唯一板锁）；Timeline tree-0e595e7135bff284 / task=sfp-sfp3-p201（lead 任务 m03997）
范围：只做板端冷启/测试/日志归档；未改源码、未构建、未 rmmod AE、未写 eMMC、未碰 if18。每轮结束 HA off（记录 V/W/mA）。

## 0. 结论摘要

- **p201 冷启 OK**：`sfp_ae` bring-up OK（SERDES 0x7d，CWLOCK=1，ok_bits 6/6），`sfp_dp` `init done ... ready=1 tx_path=1 tx_ready=1 us_q=0`，US TX setup 5 条调用全部 `rc=0`，`DIAG tx=0`，0 Oops。
- **TX 双向 ping PASS**：
  - 板→Windows：`ping -I m3sfp0 -c 5 192.168.1.101` **5/5，0% loss，0.574–0.824 ms**；m3sfp0 TX +5 帧（5×98B，+490B）。
  - Windows→板：先因板侧同网段路由选中 `br-lan` 而丢在错误出口；加 `/32` 路由后又被 `fw4` input reject 回 `ICMP port unreachable`（与 p189 m3lan0 同因）；临时 `nft insert rule inet fw4 input iifname "m3sfp0" accept` 后 `ping -S 192.168.1.101 -n 5 192.168.1.60` **5/5，<1ms，TTL=64**，m3sfp0 TX +6（5×74B echo reply + 1×42B ARP reply，+412B），`BBH_TX[8]`/`XIF xpn_data` 与 netdev 计数 1:1；临时规则测后已删除。
- **RX 回归 PASS（p201rx 冷启复测）**：if27 发 500 UDP 广播 + 3 ARP（`SentBroadcastPackets` +513）；板 `XIF pmc_rx=613`、`BBH_RX[8] inpkt=613`、`DISP viq8 credit 246→859 (+613)`、`m3sfp0 rx 4→617 (+613)`，`rx_dropped=0`；613 中 513 为本次注入，约 100 为窗口内背景广播（基线到注入前 `m3sfp0 rx` 已由 4 增至 98），四组计数严格 1:1。
- **桥接 PASS**：`m3sfp0` 加入 `br-lan` 后，`brctl show`/`showmacs` 确认端口 7 学习到 host if27 MAC `00:16:31:f0:79:8d`；Windows if27 `ping -S 192.168.1.101 192.168.1.77` **5/5，<1ms，TTL=64**。
- **p201off 对照干净**：无 `m3sfp0`、无 `sfp_ae/sfp_dp/sfp_diag/DIAG tx`、0 Oops；LAN ping 5/5、hostapd×3、EEPROM ok=1。
- **读回差异（非失败，需 lead 知悉）**：`txflow0_raw=0xa0 (valid=1 qos_ptr=32)`（文档预期 `0x80/qos_ptr=0`）；`US_TM bbhq[8]: type=0 bs0.exist=0 tmd.bs_exist=0`（文档预期 `type=1/exist=1`）；`XIF mac_mode=2`（文档预期 1）；`XIF xpn_data` 在 RX 路径保持 0（AE10 用 `pmc_rx`）。setup 全部 rc=0 且 TX 实际工作。
- **HA 计量**：p201 off `V=233 W=0 mA=0`（siblings off，正常）；p201off off `V=233 W=9 mA=38`（sibling `switch_p_7_1=on`）；p201rx off `V=231 W=12 mA=51`（sibling on）。既有 HA W/sibling 异常仍在。

## 1. 镜像、冷启与日志

| 项 | 值 |
|---|---|
| p201 ELF | `k618p201.elf` md5 `ea28348c57aeaea9a894715b2dc862be`，sha256 `b9d32506415ddea8d1130684c825eb8176707680d218ec96f1c93e6de1ff10d3` |
| p201off ELF | `k618p201off.elf` md5 `2510afe934985c013869f73a1bc640ba`，sha256 `d32b034239a207823a204ed055d7e425e37d3efeadac4a6890409c7d048236d8` |
| DTB（p201/p201off） | md5 `3e9ecab17c3cfdecfec12f151f0342bc`，sha256 `910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5` |
| tftproot 校验 | `port/owrt-test` 与 `/mnt/c/tftproot` 四文件 md5 全部一致（`logs/p201-artifacts-sha.txt`） |
| p201rx（RX 回归复测） | tftproot 复制 `k618p201.elf/.dtb` 为 `k618p201rx.elf/.dtb`，md5 同 p201（`logs/p201rx-artifacts-md5.txt`）；仅用于 RX 1:1 回归，未改镜像 |
| 冷启方式 | `IFINDEX=20 SET_PORT=1 TAG=<p201|p201off|p201rx> python3 port/owrt-test/p125_boot.py`；CFE `set_port 1` → `ldt`（7661 B）→ `r`；三次均 `booted True panic False` |
| p201 冷启日志 | `logs/board-p201.log`（30280 B）、`/tmp/serial_p201.log`、`logs/p201-boot.out` |
| p201off 冷启日志 | `logs/board-p201off.log`（30152 B）、`/tmp/serial_p201off.log`、`logs/p201off-boot.out` |
| p201rx 冷启日志 | `logs/board-p201rx.log`（30302 B）、`/tmp/serial_p201rx.log`、`logs/p201rx-boot.out` |
| 内核/cmdline | `uname -r = 6.18.69`；cmdline `root= rootwait console=ttyS0,115200 earlycon loglevel=4 panic=10 clk_ignore_unused pd_ignore_unused`；`/proc/cmdline` 与 `/proc/mounts` 中 `mmcblk` 计数 0 |

p201 冷启 dmesg 关键行计数：`sfp_ae` 18 行、`sfp_dp` 20 行、`US TX` 2 行、`sfp_diag[init]` 16 行、`DIAG tx` 0 行、`Oops/BUG/panic/Call Trace` 0 行。`p201 loaded` 短行未保留（dmesg ring 被 init 大量 pr_info 覆盖；非失败，`sfp_ae/sfp_dp/sfp_diag` 与 `xrdp_m3_probe` 参数均在）。

## 2. p201 冷启读回表（§4 预期 vs 实测）

| 段 | 实测读回 | 预期/说明 |
|---|---|---|
| `sfp_ae` verdict | `SERDES_STATUS=0x7d ok_bits=6/6 (PLL0=1 RXCLK=1 TXCLK=1 RX_LOCK=1 ENERGY=1 SIGDET=1 PMI_ERR=0) CWLOCK=1 CWLOSS=0 PLL0_CAL=0x108 XPCSRX_RX_STATUS=0x20 XPCSRX_INT_STAT=0x60` | 符合 |
| `sfp_ae` bring-up | `bring-up OK rc=0 mode=ae10 laser_oe=1 gpio59=1` | 符合 |
| `sfp_dp` start | `mode=ae10 mask=0xf fix_mask=0x3f rx_path=0 tx_path=1 diag=1` | 符合 |
| EPN/LIF | `EPN ctl0=0x60000173 ctl1=0x040006 up=0x000001`；`onu_mac=0x128cde53/0x006a97 mac=6a:97:12:8c:de:53`；`LIF pon_ctl=0x10118a iop=0x2000206 fec=0x7 sec=0xc4014c0c llid0=0x015555` | 符合 |
| XIF | `XIF llid0(rd)=0x015555`；`ctl=0x0240f3 mac_mode=0x000002 sec=0x00004a` | `llid0` 符合；`mac_mode=2` 与 p200 同（文档预期 1） |
| 数据面 init | `data_path_init_fiber(MAC_TYPE_XEPON) rc=0`；`BBH_RX_WAN exc_en=0`；`flow0 -> vport0`；`vport0 sa_en=1 da_en=1 sa_miss=1 da_miss=1` | 符合 |
| m3sfp0 | `registered mac=6a:97:12:8c:de:53 mtu=1500 (sfp_tx_path=1 us_q=-1 tx_ready=0)` | 符合 |
| US TX setup | `US TX setup begin us_q=0 (us=0..127 ds_start=160)`；`tc_to_queue_set(flow0,tc0,q=0) rc=0`；`basic_scheduler_cfg(us,0,bbh=8) rc=0`；`basic_scheduler_queue_cfg(us,0,q=0,quantum=255) rc=0`；`budget_allocation_timer_set rc=0`；`US TX setup done flow0/tc0->q0->US BS0->BBH_TX[8] flow2port(wdata=0x0 a=0 cmd=1) ready=1` | 全部 rc=0，符合 |
| init done | `init done mode=ae10 mask=0xf ready=1 tx_path=1 tx_ready=1 us_q=0` | 符合 |
| `sfp_diag[init] TX` | `path=1 ready=1 us_q=0 us_range=0..127 ds_start=160 txflow0_raw=0xa0(valid=1 qos_ptr=32)` | **偏差**：预期 `0x80 (valid=1 qos_ptr=0)`；实际 qos_ptr=32，TX 正常 |
| `sfp_diag[init] US_TM` | `q_en=1 quantum=255 first_q_map=0 bbdest=0x2e fifo_sz=19 bbhq[8]:sched=0 type=0 bs0(enable=1 exist=0 sched_idx=0 dwrr=0) tmd(enable=1 bs_exist=0)` | **偏差**：预期 `type=1, bs0.exist=1, tmd.bs_exist=1`；实际 type=0/exist=0，但 `q_en=1`、`bbdest=0x2e`、`bs0.enable=1`、`tmd.enable=1` 且 TX 正常 |
| `sfp_diag[init] BBH_TX[8]` | `flow2port(wdata=0x0 a=0 cmd=1) pdempty=1 cnt(all 0)` | 符合 |
| `sfp_diag[init] TX netdev` | `tx_pkts=0 tx_bytes=0 tx_drop=0 tx_err=0` | 符合 |
| 其他 init 行 | `LIF RX agg_*` 全 0；`EPN int_st=0x000001 int_mask=0x000000`；`XPCSRX cwlock=1 state=6 idle_good=0`；`XPCSTX ctl=0x004263 mac_mode=2`；`BBH_RX[8] get_rc=0 pkten=1 sbpmen=1 viq=8/17 disp_bb=18 sbpm_bb=48 sop=18 flowth=255 excl=0 min=64/16/64/64 max=1536`；`pattern data=0x88080000/0 mask=0xfffe0000/0 off=1`；`PM inpkt=0 err=0`；`DISP viq8(credit=16 bb=45 trgt=2 dest=0 rc=0) viq17(credit=4 bb=45 trgt=3 dest=0 rc=0)` | 与 p200 一致 |

## 3. LAN / WiFi / EEPROM 回归（p201）

- host ping `192.168.1.77`（if20 源 .100）：5/5，0% loss（`logs/p201-host-pre.txt`）。
- `m3lan1`：`UP,LOWER_UP master br-lan`，MAC `20:78:52:c9:7d:3c`。
- hostapd：3 个进程（PID 2556/2597/2656），`/opt/wifi/native/bin/hostapd -B -P /var/run/hostapd/`。
- EEPROM：`eeprom_ok=1 byte0=03 byte2=21 vendor=OEM part=XP-DG10-1.5m serial=L519A26082700021`（`logs/p201-regression.txt`）。
- Windows if27：Up 10Gbps Connected，`192.168.1.101/24`（`logs/p201-host-pre.txt`）。
- `ip link set m3sfp0 up`：`UP,LOWER_UP`，operstate up，carrier 1，MAC `6a:97:12:8c:de:53`；刚 up 时 rx=0、tx=3（内核 IPv6 ND，346 B），`tx_dropped=0`。
- `bridge` 命令不存在；桥表用 `brctl show`/`brctl showmacs` 与 `/sys/class/net/br-lan/brif` 检查。

## 4. RX 回归（p201rx 冷启，if27 强制源 .101）

方法：Windows 加临时 `/32` 路由 `192.168.1.77/32` 与 `192.168.1.255/32` 走 if27；`ping -S 192.168.1.101 -n 3 192.168.1.77` 产生 ARP 广播；源绑定 `.101` 的 `UdpClient` 向 `192.168.1.255:9999` 发 500 个 32B UDP 广播；测后删除临时路由。

| 项 | 基线（57.98 s） | 注入后（142.37 s） | 变化 |
|---|---|---|---|
| if27 `SentBroadcastPackets` | 1198 | 1711 | **+513** |
| `m3sfp0` rx_packets（/proc/net/dev） | 4 | 617 | **+613** |
| `m3sfp0` rx_dropped | 0 | 0 | 0 |
| `XIF pmc_rx` | 230（上次 dump 后） | 613 | **+613**（dump 读清后） |
| `BBH_RX[8] PM inpkt` | 230 | 613 | **+613**，crc/short/long/no_sbpm/disp_cong/no_sdma 全 0 |
| `DISP viq8 credit` | 246 | 859 | **+613** |
| `XIF xpn_data`（TX） | 3 | 4 | +1（期间 m3sfp0 tx 3→7，xpn_data 为读清后计数） |

- 板侧四组计数（pmc_rx / BBH_RX inpkt / viq8 credit / m3sfp0 rx）增量均为 +613，**严格 1:1**；`rx_dropped=0`。
- 613 = 本次注入 513（500 UDP + 3 ping 触发的 ARP 广播） + 约 100 窗口内背景广播（基线 58 s 时 `m3sfp0 rx=4`，注入前 80 s 已到 98，背景约 4 帧/s，来自 LAN/WiFi 广播与 Windows IPv6 ND）。与 p200 的 1:1 对账方式一致。
- 证据：`logs/p201rx-baseline.txt`、`logs/p201rx-host.txt`、`logs/p201rx-after.txt`、`/tmp/p201rx-xif0.txt`。

## 5. TX 双向 ping（核心）

### 5.1 基线（p201 首次冷启，m3sfp0 up 后 93.96 s，`logs/p201-diag-baseline.txt`）

- `XIF pmc_rx=295 xpn_data=7`；`BBH_RX[8] inpkt=295`；`DISP viq8 credit=311`。
- `TX path=1 ready=1 us_q=0 ... txflow0_raw=0xa0(valid=1 qos_ptr=32)`；`US_TM q_en=1 ... type=0 ...`。
- `BBH_TX[8] flow2port(wdata=0x0 a=0 cmd=1) pdempty=1 cnt(srampkt=0 ddrpkt=7 srampd=0 ddrpd=7 pddrop=0 stsdrop=0 msgdrop=0 lenerr=0 aggrlenerr=0 getnextnull=0 stscnt=7 msgcnt=7 flshpkts=0)`。
- `TX netdev tx_pkts=7 tx_bytes=826 tx_drop=0 tx_err=0`；`m3sfp0` rx=9 / tx=7。

### 5.2 板 → Windows

- `ping -I m3sfp0 -c 5 192.168.1.101`：**5/5，0% loss，RTT 0.574/0.670/0.824 ms**（`logs/p201-reverse-ping.txt`）。
- `m3sfp0` tx 8→13（+5），bytes 868→1358（+490 = 5×98B），tx_errors=0，tx_dropped=0；`ICMP OutEchoReps=5`、`InEchoReps=5`。
- 板 `ip neigh`：`192.168.1.101 lladdr 00:16:31:f0:79:8d STALE`（`/proc/net/arp` flags 0x2，device m3sfp0）。

### 5.3 Windows → 板（先定位两处环境因素，再验证真实 echo reply）

1. **首次 `ping -S 192.168.1.101 -n 5 192.168.1.60`：0/5**（`logs/p201-host-ping.txt`）。if27 rx 仅 +1（板 ARP reply），板 `m3sfp0` tx 7→8（+42B，ARP reply）。原因：板 `br-lan`（192.168.1.77/24）与 `m3sfp0`（192.168.1.60/24）同网段，`ip route get 192.168.1.101` 选 **`dev br-lan src 192.168.1.77`**；板内核实际发出的 5 个 ICMP echo reply 走了 `br-lan`，未从 m3sfp0 出。非 TX 数据面失败。
2. 板加临时 `ip route add 192.168.1.101/32 dev m3sfp0` 后，Windows ping `.60` 显示 5/5 但每条都是 **`192.168.1.60: 无法访问端口`**（`logs/p201-host-ping2.txt`）；板 `ICMP OutDestUnreachs 19→24`（+5），`m3sfp0` tx 13→22（+9：含 5 个 fw4 reject + 背景/ARP），`XIF xpn_data`/`BBH_TX[8]` 同步增长。原因：`m3sfp0` 不在 fw4 zone，`inet fw4 input policy drop` + `jump handle_reject` 对入向 echo 回 ICMP port unreachable（与 p189 m3lan0 根因相同）。
3. 临时 `nft insert rule inet fw4 input iifname "m3sfp0" accept`（handle 121）后，Windows `ping -S 192.168.1.101 -n 5 192.168.1.60`：**5/5，<1ms，TTL=64**（`logs/p201-host-ping3.txt`）。if27 `txpkt +5`、`rxpkt +6`、`txbcast +5`。
   - 板计数（`logs/p201-after-host-ping3.txt`）：`m3sfp0` tx 22→28（+6：5×74B echo reply + 1×42B ARP reply），bytes 2036→2448（+412）；`XIF xpn_data=6`；`BBH_TX[8] cnt(srampkt=0 ddrpkt=6 srampd=0 ddrpd=6 pddrop=0 stsdrop=0 msgdrop=0 lenerr=0 aggrlenerr=0 getnextnull=0 stscnt=6 msgcnt=6 flshpkts=0)`；`TX netdev tx_pkts=28 tx_bytes=2448 tx_drop=0 tx_err=0`；`ICMP InEchos 5→10 (+5)`、`OutEchoReps 5→10 (+5)`。
   - 测后已 `nft delete rule inet fw4 input handle 121`，`nft -a list chain inet fw4 input | grep m3sfp0` 为空（恢复原防火墙）。
- 结论：**Windows→板真实 echo reply 5/5**，TX/RX 双向数据面均 PASS；首次 0/5 是板侧同网段路由 + fw4 环境因素，不是驱动失败。

## 6. 桥接测试（m3sfp0 → br-lan）

- 板操作：`ip route del 192.168.1.101/32 dev m3sfp0`、`ip addr del 192.168.1.60/24 dev m3sfp0`、`ip link set m3sfp0 nomaster`、`ip link set m3sfp0 master br-lan`（`logs/p201-bridge-config.txt`）。
- `ip link show m3sfp0`：`master br-lan state UP`；`br-lan`：`192.168.1.77/24`，MAC `20:78:52:c9:7d:3c`；`/sys/class/net/br-lan/brif` = `m3lan0 m3lan1 m3lan4 m3sfp0 wl0 wl1 wl2`；`brctl show` 确认 `br-lan` 端口含 `m3sfp0`。
- Windows if27 加临时 `/32` 路由 `192.168.1.77/32` 走 if27；`ping -S 192.168.1.101 -n 5 192.168.1.77`：**5/5，<1ms，TTL=64**（`logs/p201-bridge-ping.txt`）。if27 `txpkt +9`、`txbcast +5`、`rxpkt +10`。
- 板桥表（`logs/p201-bridge-stats.txt`）：`brctl showmacs br-lan` 端口 7（m3sfp0）学习到 host `00:16:31:f0:79:8d`；`ip neigh`：`192.168.1.101 lladdr 00:16:31:f0:79:8d REACHABLE`。
- 板计数：`m3sfp0` rx 76→139（+63，窗口含背景）、br-lan rx 1013→1291（+278，含背景/WiFi）；`m3sfp0` tx 98（10996B），`rx/tx errors=0`；0 Oops；uptime 6:14。
- 测后 Windows 临时 `/32` 路由已删除。

## 7. p201off 对照（冷启，`logs/board-p201off.log`）

- 冷启 `booted True panic False`；`uname -r=6.18.69`；uptime 58 s；cmdline/mmcblk 计数 0。
- `/sys/class/net`：`br-lan lo m3lan0 m3lan1 m3lan4 wl0 wl1 wl2`，**无 `m3sfp0`**（`ls /sys/class/net/m3sfp0` 报 No such file）。
- `dmesg | grep -cE 'sfp_ae|sfp_dp|sfp_diag|m3sfp0|DIAG tx'` = **0**；`dmesg | grep -cE 'Oops|BUG:|kernel panic|Call Trace'` = **0**。
- `/sys/module/xrdp_m3_probe/parameters/sfp_dp` 与 `sfp_tx_path` 不存在（空输出）。
- LAN 回归：host ping `.77` **5/5**；`m3lan1` MAC `20:78:52:c9:7d:3c`、carrier=1；hostapd 3 个（PID 2538/2579/2621）；EEPROM `eeprom_ok=1 vendor=OEM part=XP-DG10-1.5m serial=L519A26082700021`（`logs/p201off-post.txt`、`p201off-hostapd.txt`、`p201off-eeprom.txt`、`p201off-lan-ping.txt`）。
- `lsmod`：`xrdp_m3_probe`（987136）加载，依赖 `bcm_lport_phys/bcm_support_probe/bdmf_probe`；IRQ 仅 `36: 840 xrdp_m3_rx`（无 SFP RX/TX 中断）。

## 8. HA 计量与收尾

| 轮次 | HA off metering | siblings | 备注 |
|---|---|---|---|
| p201 | **V=233 W=0 mA=0** | `on_p_2_1=off switch_p_7_1=off` | 正常；board closed/ping FAIL（`logs/p201-ha-off.txt`） |
| p201off | **V=233 W=9 mA=38** | `on_p_2_1=off switch_p_7_1=on` | W/sibling 既有异常（`logs/p201off-ha-off.txt`） |
| p201rx | **V=231 W=12 mA=51** | `on_p_2_1=off switch_p_7_1=on` | W/sibling 既有异常（`logs/p201rx-ha-off.txt`） |

- Windows 恢复（`logs/p201-windows-restore.txt`）：if12 Admin Up `192.168.1.104/24`；if14 Admin Up DHCP（Disconnected，无 IPv4）；if20 Admin Up `192.168.2.106/24 + 192.168.1.100/24`；if27 保持 `192.168.1.101/24`；临时 `/32` 路由均已删除（`Enable-NetAdapter -InterfaceIndex` 报参数不支持，但三网卡已为 Up，无需再启用）。
- 未写 eMMC、未 rmmod AE、未改源码/未构建、未碰 if18。

## 9. 异常与失败检查清单

- **读回偏差（非失败）**：
  1. `txflow0_raw=0xa0 (valid=1 qos_ptr=32)` vs 文档预期 `0x80/qos_ptr=0`；
  2. `US_TM bbhq[8]: type=0, bs0.exist=0, tmd.bs_exist=0` vs 预期 `type=1/exist=1`；但 `q_en=1`、`bs0.enable=1`、`tmd.enable=1`，US TX setup 全 rc=0，TX 计数与 ping 均正常；
  3. `XIF mac_mode=2` vs 文档预期 1（p200 相同）；
  4. `XIF xpn_data` 在 RX 路径恒 0（AE10 用 `pmc_rx`）。
- **环境因素（已定位并绕过，非驱动失败）**：
  1. 板 `br-lan` 与 `m3sfp0` 同为 `192.168.1.0/24` 时，`ip route get 192.168.1.101` 选 `br-lan`，导致 Windows→板 ICMP echo reply 走错出口；用 `/32 dev m3sfp0` 临时路由规避。
  2. `m3sfp0` 不在 fw4 zone，`inet fw4 input` 默认 drop + `handle_reject` 回 ICMP port unreachable；临时 `nft insert ... accept` 后 5/5，测后删除。生产若需 m3sfp0 接受入向，需要在 firewall 配置中显式处理。
- **背景广播**：p201rx RX 回归窗口内约 100 帧背景广播（Windows IPv6 ND / LAN 广播），四组板侧计数仍严格 1:1；p200 的纯 513 帧对账在 p201 需按增量看。
- **HA**：p201 off 正常 W=0；p201off/p201rx off W=9/12、`switch_p_7_1=on`，既有 HA sibling 异常复现。
- **未发现**：panic、Oops、BUG、Call Trace、`DIAG tx` 打印（p201 `diag=1` 但 TX 路径未打印 `DIAG tx` 行；`sfp_diag[diag_dump]` 仅在手动触发时输出）。
- 失败检查清单：无“US setup rc!=0 / tx_ready=0 / m3sfp0 注册失败 / TX 计数不增 / BBH_TX 不增 / RX 不增 / panic/Oops”命中；读回偏差与路由/fw4 两项需 lead 决定是否在驱动/overlay 中修正。

## 10. 日志索引（`port/owrt-test/logs/`）

- 冷启/镜像：`board-p201.log`、`board-p201off.log`、`board-p201rx.log`、`p201-boot.out`、`p201off-boot.out`、`p201rx-boot.out`、`p201-artifacts-sha.txt`、`p201rx-artifacts-md5.txt`、`p201-host-pre.txt`。
- p201 初始化/回归：`p201-initial.txt`、`p201-regression.txt`、`p201-tx-config.txt`、`p201-diag-baseline.txt`、`p201-route.txt`、`p201-tx-route.txt`。
- TX 双向 ping：`p201-reverse-ping.txt`、`p201-host-ping.txt`、`p201-host-ping2.txt`、`p201-host-ping3.txt`、`p201-after-host-ping.txt`、`p201-after-host-ping2.txt`、`p201-after-host-ping3.txt`。
- RX 回归：`p201rx-baseline.txt`、`p201rx-host.txt`、`p201rx-after.txt`。
- 桥接：`p201-bridge-config.txt`、`p201-bridge-ping.txt`、`p201-bridge-stats.txt`。
- p201off：`p201off-post.txt`、`p201off-lan-ping.txt`、`p201off-hostapd.txt`、`p201off-eeprom.txt`、`p201off-ha-off.txt`。
- HA/收尾：`p201-ha-off.txt`、`p201rx-ha-off.txt`、`p201-windows-restore.txt`；串口副本 `/tmp/serial_p201.log`、`/tmp/serial_p201off.log`、`/tmp/serial_p201rx.log`。
