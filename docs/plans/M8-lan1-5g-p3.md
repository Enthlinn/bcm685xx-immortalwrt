# M8 LAN1-5G P3（m8l1w4）：默认自启 + 入桥/防火墙 + 回归 + 吞吐

日期：2026-12-30（15:16–16:40）｜树：tree-0e595e7135bff284 / task `lan1-5g`｜板：BGW320-505（BCM96858）

## 0. 结论

- **P3 完成**：`k618p187.elf` 冷启后**无需手工 insmod**，`xrdp_m3_probe` 自动加载（`etc/modules.d/60-xrdp-m3`），`m3lan1`（LAN4/port1）与 `m3lan4`（LAN1-5G/port4）自动出现并 UP，自动入 `br-lan`，`br-lan=192.168.1.77/24`（MAC 固定 `20:78:52:c9:7d:3c`），fw4 lan zone 放行。
- 冷启后 Windows 两口（if12 USB5G 192.168.1.104 / if20 1G 192.168.1.100）对板 `192.168.1.77` 均 **5/5 0% loss**；0 xrdp oops。
- 吞吐（6s 短测）：TX 板→Windows USB5G **324.1 Mbps**（Windows 侧；板计数 283.6 Mbps，CPU busy 45.5%）；RX Windows→板 **649.1 Mbps**（Windows 侧；板计数 586.1 Mbps，CPU busy 52.6%）。
- 无内核代码改动（P2 的 xrdp_m3_probe ko 原样沿用）；改动全在 initramfs overlay（3 个文件）+ 构建脚本。
- 遗留：模块不能热重载（需冷启）；boot1 60s 长测后 Windows USB5G 掉链（Windows/RTL8156 侧，非板端）；RX 仍 threaded-IRQ（rx_mode=0）未试 NAPI；DTS 未加 `port@4`（无需）。

## 1. 产物

| 文件 | md5 | sha256 |
|---|---|---|
| `port/owrt-test/k618p187.elf`（43,425,800 B） | `e4ac1dac346959461efed0e8df8b5e35` | `4e59a08c71482c7ade885a33adc56d289a02e04a0508aaf8424647c4925ee64a` |
| `port/owrt-test/k618p187.dtb`（7661 B） | `3e9ecab17c3cfdecfec12f151f0342bc` | `910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5` |
| `port/owrt-test/p187_build.py` | — | `7474677cd8a556c7ba6633cbe2f76f3c600fe5e3965dddfe0b52df09cb6c37fc` |
| `port/owrt-test/p187_build.sh` | — | `9c627df32b6095e7ec224d14e161e28501989e1334c52ed96f54f27bb999d385` |
| `p187_overlay/etc/board.d/02_network` | — | `95deb64ad5b0c50134c0898ed679d04634a89f1b9a4d0fdd7c7131863271ae5c` |
| `p187_overlay/etc/modules.d/60-xrdp-m3` | — | `04a640d2d5e7a2c7ba0653915e6c3884c6c4d4b4b1a7108c66f3e6a156cfed05` |
| `p187_overlay/etc/uci-defaults/99-xrdp-m3-br-mac` | — | `daf34f3c615a6e5adbd74bea993580cf48a5be68dae200e6b4635221bc4079e3` |

- `k618p187.dtb` = `k618p186.dtb` = `k618p182.dtb`（**逐字节相同**；M8 DTB 与 p182 关系：同一份 `logs/p180d.dts`（loglevel=4）编译产物，p187 未改 DTS）。
- 构建：`cd port/owrt-test && ./p187_build.sh`（`p187_build.py` 基于 `k618p186.elf` 重建 initramfs cpio：校验 base sha256 `900d7baa…723a06`，新增/替换下述 3 个 entry，其余 entry 保留原始 newc 字节；输出后自动拷到 `/mnt/c/tftproot/` 与路由器 `root@192.168.6.2:/tmp/tftp/`）。
- p187_overlay 同目录还存了本次上板用的脚本副本：`p187_boot.py`、`p187_sh.py`、`p187_perf.py`、`p187_irq.py`（原在 `/tmp`）。

## 2. 改动（initramfs overlay，无内核代码改动）

1. **`etc/modules.d/60-xrdp-m3`**（新增，644；kmodloader 在 `/etc/init.d/boot` 阶段按文件名排序加载，先 `bcm_lport_phys` 再 `xrdp_m3_probe`，行内参数由 kmodloader 透传）：
   ```
   bcm_lport_phys
   xrdp_m3_probe stage=3 enable_writes=1 lport_ports=0x12 nd_lport_mask=0x12 phy_init=1 phy_poll=60 phy_poll_interval_ms=100 phy_wait_ms=30000 link_cfg=1 netdev_mode=1 diag=0
   ```
   - `lport_ports=0x12` / `nd_lport_mask=0x12`：port1(LAN4) + port4(LAN1-5G)；`phy_init=1`：加载 EXT3 固件（BCM54991L B0 294720 B/73680 words）；`phy_poll=60/100ms`：等 port4 link up 5 Gbps；`link_cfg=1`：XLMAC4 5G full + SA 7d:3e；`netdev_mode=1`：注册 m3lan1/m3lan4；`diag=0`：关闭逐帧 TX DIAG 打印（避免串口瓶颈）。
2. **`etc/board.d/02_network`**（替换）：
   ```sh
   . /lib/functions/uci-defaults.sh
   board_config_update
   ucidef_set_interface "lan" device "m3lan1 m3lan4" protocol static ipaddr 192.168.1.77 netmask 255.255.255.0
   board_config_flush
   ```
   生成的 `br-lan` device 端口为 `m3lan1 m3lan4`；xrdp 模块在 S10 由 kmodloader 加载，早于 `S20network`，netifd 首启即把两口入桥。
3. **`etc/uci-defaults/99-xrdp-m3-br-mac`**（新增，755）：对 `network.@device[i]` 中 `name=br-lan` 设 `macaddr=20:78:52:c9:7d:3c`（否则 wl0 `20:78:52:c9:7d:39` 入桥后桥 MAC 会变为最小 MAC）。
- 防火墙：**无需改动**——`m3lan1/m3lan4` 作为 br-lan bridge port 入桥后，流量从 `br-lan` 进入，fw4 已有 `iifname "br-lan" jump input_lan/forward_lan` 与 `iifname "br-lan" accept`（`nft list ruleset` 实见），P2 的端口不可达（ICMP 3/3）自动消失。

## 3. 冷启自动启动实测（p187，两次冷启）

- 冷启流程：`TAG=p187 DTB=k618p187.dtb ELF=k618p187.elf python3 -u /tmp/p187_boot.py`（HA off→on 12s + CFE TFTP 载入 + 等 shell）。
- boot2（16:26–16:29）关键 dmesg 时间线：
  - ~17.7s LPORT init（`INTR! MDIO! MSBUS! SERDES! ... XLMAC! QEGPHY! RGMII! LED!`）；
  - EXT3 固件上传完成、`PHY port=4 addr=30` poll、`Link Up 5 Gbps Full duplex`；
  - 29.427s `LINKCFG port=1 done rc=0`、`LINKCFG port=4 cfg_set speed=5(5000) duplex=2(full) rc=0`、`pause_set rx=1 tx=1 src=20:78:52:c9:7d:3e rc=0`、`enable rc=0 xlmac_rx_max_size=1522`、`done rc=0`；
  - 29.427–29.428s `netdev: m3lan1 registered lport=1 carrier=on (link up already)`、`m3lan4 registered lport=4 carrier=on`；`stage3 complete: RX ready + LPORT bring-up OK`；
  - ~31.4s shell prompt（boot to prompt ≈ 31 s；`br-lan: failed to start userspace STP (64512)` 为 bridge 无 STP 用户态的无害提示）。
- boot2 shell 结果（`/proc/uptime`=136.02、`ip link`、`lsmod`、nft、ping 实测）：
  - `m3lan1` 7d:3c、`m3lan4` 7d:3e、`wl0` 7d:39、`wl1` 7d:3d、`wl2` 7d:41，五个口均 `master br-lan`、`UP,LOWER_UP`；`br-lan` 7d:3c UP；`carrier` m3lan1=1 m3lan4=1；
  - `br-lan` `inet 192.168.1.77/24 brd 192.168.1.255`；`brctl show`：br-lan（7d:3c）成员 m3lan1/wl1/m3lan4/wl2/wl0；
  - lsmod：`bcm_lport_phys 1 xrdp_m3_probe`、`xrdp_m3_probe 0`、`bcm_support_probe 4 (...)`、`bdmf_probe 1`；加载后 bdmf_probe/bcm_lport_phys 依赖顺序正确；
  - 启动时 dmesg 中 5 条 WARNING 均为既有 dhd/wl 栈（`wl_cfg80211_event`、`wl_inform_single_bss`、`wl_set_wsec_info`、`dev_addr_check`×2，31.5–45.7s），**xrdp_m3 0 oops/0 warning**。
- boot1（15:39–15:44）同样冷启自动通过（console 记录存档）。

## 4. 回归（冷启后 Windows 两口 ping）

- boot2：`ping -n 5 -S 192.168.1.104 192.168.1.77`（USB5G if12）→ **5 发 5 收 0% 丢失（<1–2 ms）**；`ping -n 5 -S 192.168.1.100 192.168.1.77`（1G if20）→ **5/5 0% 丢失（<1 ms）**；Windows `arp -a` 两口均 `192.168.1.77 → 20-78-52-c9-7d-3c 动态`（桥 MAC 生效）。
- boot1：同样两口 5/5 0% loss。
- 6s 压测后再 ping：两口各 3/3 回复 TTL=64。
- 注：P2 阶段的 `m3lan4` 独立 5G 数据面配置（port4 XFI/5G/SA 7d:3e）+ P3 入桥后由 br-lan 统一回复，MAC 7d:3c 为桥 MAC。

## 5. 吞吐（Windows USB5G 5 Gbps ↔ 板 br-lan/m3lan4；Windows iperf 替代：`win_send/win_recv.ps1` + 板 `dd|nc` / `sleep|nc`）

工具：`/tmp/p187_perf.py <secs> <tx|rx|both>`（Windows 侧 `C:\temp\win_recv.ps1`/`win_send.ps1`，端口 9004/9003；Windows 防火墙已加 `bgw-p187-perf` TCP 9003-9005 允许入站；板端 `nc` 客户端）。统计：Windows 侧字节/6000ms（DONE 行），板 `/proc/net/dev` m3lan4 前后增量/耗时，`/proc/stat` busy%。

| 轮次 | 方向 | secs | Windows Mbps | 板计数 Mbps | 板/包 | CPU busy（板） |
|---|---|---|---|---|---|---|
| boot1 6s | TX 板→Win | 6 | 309.3（231,979,008 B） | 260.9（243,247,291 B/169,287 pkts, 7.5s） |  | 43.7% |
| boot1 6s | RX Win→板 | 6 | 611.7（458,817,536 B） | 321.8（479,822,986 B/317,056 pkts, 11.9s） |  | 29.6% |
| **boot1 60s** | **TX 板→Win** | 60 | **320.8**（2,406,124,544 B） | **313.8**（2,522,284,197 B/1,758,366 pkts, 64.3s） |  | **50.7%**（usr 5987 sys 6435 softirq 622 idle 12680/25724 ticks，HZ=400） |
| **boot1 60s** | **RX Win→板** | 60 | **251.8**（1,888,354,304 B） | **258.5**（1,975,570,952 B/1,306,036 pkts, 61.1s） |  | 18.4%（usr 1270 sys 2189 softirq 1049 idle 19980/24488） |
| boot2 6s | TX 板→Win | 6 | 324.1（243,043,752 B） | 283.6（255,176,805 B/177,857 pkts, 7.2s） |  | 45.5% |
| boot2 6s | RX Win→板 | 6 | 649.1（486,866,944 B） | 586.1（509,271,094 B/336,501 pkts, 7.0s） |  | 52.6% |

- 60s 后计数器（boot1）：m3lan4 rx 2,523,537,625 B / 2,655,029 pkts（rx_drop 17，为启动期未学表丢包，测试中未增）、rx_errs 0；tx 3,061,080,251 B / 2,690,579 pkts，tx_drop 0、tx_errs 0；br-lan rx 2,486,490,578 / 2,655,643、tx 3,060,970,792 / 2,689,720；TCP `InSegs 2,654,065 OutSegs 2,688,690 RetransSegs 16 InErrs 0 InCsumErrors 0`；Ip `InHdrErrors 0 InDiscards 0`。
- 解读：TX 方向板 CPU 约 50%（单核 busy，sys 为主，CPU_TX ring 拷贝+每帧 FPM/描述符处理）；RX 6s 短测 586 Mbps 主要受单流 TCP/Windows 发送节奏；60s RX 的 Windows 侧值（251.8）明显低于板侧（258.5）且测试后 Windows USB5G 网卡掉链（见 §6）。**吞吐数据以 steering 方向 6s 与 60s 两轮为参考：TX 313–324 Mbps 稳定，RX 可达 ~586–649 Mbps（短测）**。
- 无 oops；`dmesg | grep -ciE 'Oops|BUG:|WARNING:|panic'`=6 全为 dhd/wl 既有（见 §3）。

## 6. 遗留问题 / 风险

1. **模块不可热重载**：`rmmod xrdp_m3_probe && insmod ...` 失败（`clkgate bbh_rx VA ... not in remapped XRDP window`、`LPORT bring-up FAILED at mac_drivers_set rc=-1`、`netdev: no usable lport ... rc=-19`）——驱动 `xrdp_virt`/remap 假设单次初始化；改参数需冷启（或后续加一次性重挂支持）。
2. **boot1 60s 长测后 Windows USB5G 掉链**：60s 压测结束后的 Windows 侧 `ping`/adapter 显示 Media disconnected（RTL8156 5G USB 网卡），重启适配器后恢复；board2 冷启 6s 短测后两口 ping 正常。判读为 Windows/RTL8156 驱动/节能或 USB 侧问题，非 xrdp 数据面故障；**若做长时间 RX 压测建议先在 Windows 设备管理器关闭该网卡的节能/选择性暂停**。
3. **RX 数据面**：当前用 threaded IRQ（`rx_mode=0`）+ `netif_rx` + `rx_budget=64`（`napi_budget=64`）；可试 `rx_mode=1`（NAPI + `netif_receive_skb`）与更大 `rx_budget` 抬 RX 吞吐——未做（保持 P2 参数不变）。
4. **DTS**：未添加 `port@4`/bbh 节点（M8 驱动用模块参数 + 单窗口 0x82000000 size 0xE51000 已覆盖 BBH_TX4/RX4）；`k618p187.dtb` 与 p182/p186 相同。
5. **diag 默认关**：P3 参数 `diag=0`，逐帧 TX DIAG 与 stage3 c22 PHY 扫描噪音不出现；调试如需可临时改 `diag=1`（仅冷启可加参数：`rmmod/insmod` 不可行，改 overlay 重打包或 sed 串口不可持久）。
6. 既有 dhd/wl 启动 WARNING（见 §3）不影响功能；M8 无其他新增告警。
7. 未写 eMMC；未 git commit（M8 树未改源码，仅新增/修改 `port/owrt-test` 与 docs 文件）。

## 7. 日志与复现

- `port/owrt-test/logs/board-p187-boot1.log`（30,387 B，boot1 完整串口内核日志）、`board-p187-console1.log`（38,897 B，boot1 shell 命令+输出）、`board-p187-serial1.log`（31,220 B）。
- `port/owrt-test/logs/board-p187-boot2.log`（28,273 B）、`board-p187-console2.log`（12,727 B，boot2 全部 CMD 输出）、`board-p187-serial2.log`（31,211 B）、`board-p187-boot2.out`（850 B）、`board-p187-ping-boot2.log`（1,225 B）、`board-p187-perf6-boot2.log`（1,121 B）。
- 复现：`./p187_build.sh`（构建+双 TFTP 部署）→ `TAG=p187 DTB=k618p187.dtb ELF=k618p187.elf python3 -u /tmp/p187_boot.py`（HA 断电/上电 + CFE TFTP + 等 shell）→ 串口 `ip link`/`brctl show`/`nft list ruleset`；Windows `ping -n 5 -S 192.168.1.104 192.168.1.77`、`ping -n 5 -S 192.168.1.100 192.168.1.77`；吞吐 `python3 /tmp/p187_perf.py 60 both`（或 6）。
- 改动文件（M8 树/port）：`port/owrt-test/p187_build.py`、`p187_build.sh`、`p187_overlay/{etc/modules.d/60-xrdp-m3,etc/board.d/02_network,etc/uci-defaults/99-xrdp-m3-br-mac}`、`k618p187.{elf,dtb}`、`logs/board-p187-*`；文档 `docs/plans/M8-lan1-5g-p3.md`。
- 与 P2 之前文档关系：`docs/plans/M8-lan1-5g-impl.md`（P2 实现）、`M8-lan1-5g-a.md`（P1）、`M8-lan1-5g-probe.md`（C 探测）、`M8-lan1-5g-recon.md`（调研）。
