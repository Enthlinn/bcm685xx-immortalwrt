# M8 上板测试台与安全纪律执行手册（只读调研产出）

- 生成时间：2026-12-26 17:17–17:26（Asia/Shanghai）
- 最近维护：**2026-12-30 11:10 CST**（H1 harness-runbook 维护；只读复核 + 只改写本文件，未上板、未改源码/服务/网络/电源）
- 初版作者：子代理 `harness-recon`（仅只读探测 + 只写本文件；未构建、未上板、未写 tftproot、未动串口/HA/代码）
- 工程根：`/home/enthlinn/BGW320`；辅助脚本：`/home/enthlinn/bgw-cfe/work/...`
  - 2026-12-30 11:10 复核：`BGW320/work/harness/` **不存在**；实际脚本在 `/home/enthlinn/bgw-cfe/work/winbridge/`（`board.sh`、`ser.sh`、`ser_win.ps1`、`tftp.sh`、`README.md`）、`/home/enthlinn/bgw-cfe/work/immortalwrt-port/hap.py` 以及 `port/owrt-test/` 下各 runner/repack/verify 脚本。
- 保留历史：2026-12-26 初版内容保留并标注“历史快照”；**现行状态以 §0 与 §1.0 为准**，执行前必须现场复核（HA/网卡/邻居/服务/TAG）。
- 适用对象：BGW320-505（BCM6858/96858，板端 2 号机/开发板）ImmortalWrt 6.18.69（分支 `main`）M8 上板测试
- 同目录已有兄弟文档（勿覆盖）：`docs/plans/M8-netdev-phy.md`、`docs/plans/M8-wan-wifi.md`

---

## 0. 结论速览（2026-12-30 11:10 更新；先看这个）

> 以下均来自 2026-12-30 11:08–11:11 的只读采样（HA/`ss`/`ls`/`stat`/PowerShell/`netsh`）；板上正在做 p182 收尾，**不许并发上板操作**，先确认 owner/锁已释放。

1. **板子当前上电且已进入 p183 上板（不是断电态）**：HA 实体 `switch.giot_cn_1186852363_v8icm_on_p_2_1 = on`（siblings on，`V=230 W=10–13 mA=43–47`）；`p182-final-state.txt` 首行显示板端 `uptime 836.85s`，`p182-tput-dl4.txt`（11:08）记录 phone DL4 `6000.0 MiB`、`wall=66.2s`、`phone_completed_mbps=760.7`（host 侧 797.4 Mbps），SSID `bgwtest`、BSSID `20:78:52:c9:7d:39`（wl0 ch36）。**11:13–11:14 复核：`p183-boot.txt`/`board-p183.log`/`/mnt/c/tftproot/k618p183.dtb` 已落盘，串口显示已冷启并走到内核 `Linux version 6.18.69 ... Press Enter to activate this console`；p182 已让位给 p183，勿并发抢串口/上板**。
2. **HA/网络判读的坑仍在**：`hap.py status` 的 `board:{...ping FAIL}` 是 WSL2 发起（无 192.168.1.0/24 路由），不能证明板子离线；11:10 只读实测 Windows `if20` 仍 `Up 1Gbps`（`192.168.1.100/24`，邻居 `.77→20-78-52-C9-7D-39`、`.145→22-56-B9-5D-9F-E6` 均 Stale），`if12` 仍 `Disconnected` 且仅有 `192.168.2.104/24`；`if18` 已从 `Get-NetAdapter` 消失（旧 25.12 设备不再出现）。
3. **物理接线变更（按 lead 2026-12-30 11:08 通报）**：网线**已从外壳 LAN4 改接外壳 LAN1(5G)**；Windows USB 5G 网卡 `if12`（MAC `00-E0-4C-68-00-20`，应有 `192.168.1.104/24`）成为**唯一有线出口**；LAN4（M8 port1/`m3lan1`）暂时无链路；**现有 xrdp 镜像在 LAN1 5G 链路未打通前无宿主机链路**。注意：该物理变更发生在上述 11:10 只读采样之后，采样时仍显示 if20 有链路/if12 断开，**执行前必须按 §1.0.2 重新核对**。
4. **TAG 现状（`port/owrt-test/logs/` 实际）**：`p180d`（E4 PASS + WF1 W1/W2，16 个文件）、`p181`（WF2 Phase1 离线 verify，已废弃/被 p182 取代，2 个文件）、`p182`（WF2 Phase2，9 个文件，最新 `p182-final-state.txt`/`p182-tput-dl4.txt`）、`p183`（p171 护栏补测，11:13 起已落盘 `p183-boot.txt`/`board-p183.log` 与 `/mnt/c/tftproot/k618p183.dtb`；ELF/日志产物以实际为准，**11:14 时仍在启动/占用板卡**）。下一新 TAG 不得凭记忆，按 §7.2 查重后取最大+1。
5. **宿主机服务（11:09–11:10）**：`tsrv` `0.0.0.0:8104` PID `658996`（07:23 起，`/home/enthlinn/srv4/tsrv.py`）；`upsrv` `0.0.0.0:8105` PID `676038`（10:09 起）；iperf3 监听 `192.168.6.165:5201`/`192.168.6.166:5201`；Windows relay PID `30652`（`C:\temp\com7relay.ps1`）、TFTP PID `600`（`C:\tftp_u2test\tftpd_win.ps1 -Root C:\tftproot -Port 69`，`0.0.0.0:69`）在线，另有 `192.168.6.180:69` UDP PID `12280`（勿动）。**不要重启 relay/TFTP/tsrv/upsrv**。
6. **端口代理与 `192.168.1.104`**：`netsh interface portproxy show v4tov4` 实测有 `192.168.1.104:8104→192.168.6.165:8104`、`192.168.1.100:8104→…`、`192.168.2.104:8104→…`、`192.168.2.106:8104→…` 等按源 IP 条目，以及 `0.0.0.0:5201→192.168.6.165:5201`，**但未列出 `0.0.0.0:8104` 行**。按 lead 口径需把 `0.0.0.0:8104→WSL 192.168.6.165:8104` 视为应有配置，缺失时经批准后补加并验证；Windows 侧目前没有任何接口持有 `192.168.1.104`（唯一有线出口切到 LAN1 后需给 if12 配 `192.168.1.104/24`）。
7. **零 eMMC 写入底线不变**：只走 `HA 冷启 → CFE → set_port 1 → ldt → r` 内存启动；不 `emmcr`、不写 `/data`、不挂 `mmcblk*`。已证风险：p180d WF1 中在 wl2 入桥/AP-ENABLED 时执行 `start-wifi.sh -i wl2 -b br-lan stop` 触发内核 `br_get_link_af_size_filtered` Oops/panic（串口实录 `port/owrt-test/logs/p180d-wf1-panic-2084.txt`）；p182 `wifi-autostart.sh` 在 bridge 尚未创建前启动三路 AP（`bridge br-lan not found; skip addif`），需手工建桥/加接口后才通 LAN。

### 0.1 历史快照（2026-12-26 17:26，保留备查）

1. **板子现在处于断电状态**：HA 实体 `switch.giot_cn_1186852363_v8icm_on_p_2_1`（`遥控用电源`）= `off`，`V=234 W=0 mA=0`（17:20 只读查询）。板口对应网卡 if20（Realtek，`00-E0-1A-5C-24-A6`，`192.168.1.100`）`Disconnected`。
2. **关键陷阱：本机 Windows 上有第二台设备也占着 `192.168.1.254`**。`以太网 3`（if18，宿主 `192.168.1.101`，对端 MAC `0C-7C-28-1E-68-10`）在线并响应 `192.168.1.254` 的 SSH/HTTP：`uname -r=4.19.183`、`ImmortalWrt 25.12-SNAPSHOT`、uptime 约 6 天、99 个模块。**这不是本次 6.18 板子**。`p125_boot.py` 会建 `192.168.1.254/32 via if20 metric 1` 路由；但**在 if20 无链路时 `Find-NetRoute 192.168.1.254` 会选中 if18**（17:22 实测），`board.sh ping/run` 默认会打到错设备。**每次板端操作前必须核对出口接口=if20 且对端 MAC 正确**。
3. **串口 relay 与 TFTP 服务都在线且被单独进程占用**：relay PID 30652（`C:\temp\com7relay.ps1`，持 COM9，自 2026-12-25 03:12:51 起）idle；`serial.log` 最后写入 2026-12-26 16:05:59（p141 postcheck 结束提示符），`serial.in` 不存在。TFTP PID 600（`tftpd_win.ps1`，绑 `0.0.0.0:69`，根 `/mnt/c/tftproot` = `C:\tftproot`）。**不要另开 COM9、不要重启 relay、不要动 `192.168.6.180:69` 的另一 UDP 69 服务（PID 12280）**。
4. **最近可复现基线是 p140/p141**：同一 ELF `k618p140.elf`（sha256 `e7ff4c91…be16d2`）在 p140 默认（`skip_ubus_reconfig=0`）下由 `xrdp_power_reset()` 后调用 `bcm_ubus_config()` 恢复 RQ0..3 UBUS 窗口，64 RX 走 ring3、q268 排空、4 条 auto-reply、`tx_test=8/8`（total_tx=12）；p141 仅置 `skip_ubus_reconfig=1` 精确复现旧 hang（q268/DQM popped 冻结、0 回复）。M8 新测试必须**全新冷启**（stage3 不可重入）。
5. **快路径/慢路径**：改 `port/xrdp/xrdp_m3_probe_main.c` 只重编 ko（`m3-build`，约 1–2 min）→ `repack_m3.py`（2–5 s）替换 ELF 内嵌 initramfs 的 ko → 拷进 `/mnt/c/tftproot`；只有改内核/包/基础文件/DTB 时才走 `immortalwrt` 全量 `make` → `mkelf.py`（耗时与风险显著更高）。**只改 insmod 参数不需要重打包**，复用同一 ELF + 新 runner 参数即可，但每次必须 HA 冷启。
6. **零 eMMC 写入的底线**：只用 CFE `r <elf>` 内存启动（ELF 内嵌 initramfs，rootfs 全在 RAM），**不敲裸 `emmcr`、不写 `/data`、不 `mount /dev/mmcblk*`、不加 `root=/dev/mmcblk0pX` 到 initramfs DTB**。p140/p141 启动日志中 `mmcblk`/`EXT4` 出现次数 = 0（仅 CFE 的 `!!! Resetting eMMC to idle state NOW 1!!!` 与 squashfs 驱动版本打印）。

---

## 1. 当前板卡与环境状态（2026-12-30 11:10 更新；1.1–1.6 为 2026-12-26 历史基线）

### 1.0 2026-12-30 11:10 只读快照（现行）

**采样时间**：2026-12-30 11:08–11:11 CST。只读命令：`hap.py status`、`ss -ltnp`、`ps -ef`、`ls/stat`、`powershell.exe Get-NetAdapter/Get-NetIPAddress/Get-NetNeighbor`、`netsh interface portproxy show v4tov4`、`Get-NetUDPEndpoint -LocalPort 69`。**未启动/停止任何服务，未写串口，未操作 HA on/off。**

#### 1.0.1 板卡电源、串口与当前占用

- HA：`entity switch.giot_cn_1186852363_v8icm_on_p_2_1 = on`，siblings `on_p_2_1=on switch_p_7_1=on`，`V=230 W=10–13 mA=43–47`（11:10）⇒ **板子上电**。
- 当前镜像/测试：p182（WF2 Phase2）正在收尾或刚结束；`port/owrt-test/logs/p182-final-state.txt` 显示板端 `uptime 836.85 3261.26`、`p182-tput-dl4.txt` 11:08 记录 phone DL4 `6000.0 MiB / 66.2s / 760.7 Mbps`（host 797.4 Mbps），BSSID `20:78:52:c9:7d:39`、SSID `bgwtest`；串口末尾 root shell 提示符正常。
- 串口：`/mnt/c/temp/serial.log` 最后写入 11:10:34（177,652 B）；`serial.in` 不存在；relay PID `30652` 为 `C:\temp\com7relay.ps1`。**同一时刻只允许一个执行者使用串口；操作前先确认 p182 owner 已释放锁。**
- p183：lead 11:08 通知为「p171 护栏补测（2 轮冷启），e4-build 进行中」；11:11 实查 `port/owrt-test/logs/p183*`、`port/owrt-test/k618p183.*`、`/mnt/c/tftproot/k618p183.*` 均无，且未发现构建进程 ⇒ **编号预留、产物未落盘**；需要时等待构建产物出现并查重。

#### 1.0.2 Windows 网卡、IP、路由、邻居与接线

11:09–11:11 实测：

| ifIndex | 名称 | 状态/速率 | IPv4（实测） | MAC | 说明 |
|---|---|---|---|---|---|
| 12 | 以太网 10（Realtek USB 5GbE） | **Disconnected** 0 bps | `192.168.2.104/24`（**无 192.168.1.104**） | `00-E0-4C-68-00-20` | 按 lead 交接：网线改接外壳 LAN1(5G) 后为**唯一有线出口**，应配 `192.168.1.104/24`；采样时物理变更尚未反映到网卡（见 §1.0.7） |
| 20 | 以太网（Realtek PCIe GbE） | **Up** 1 Gbps | `192.168.1.100/24` + `192.168.2.106/24` | `00-E0-1A-5C-24-A6` | 采样时仍接 LAN4（M8 port1/`m3lan1`）并承载 xrdp 测试；邻居 `.77`/`.145` Stale、`.254` Unreachable（目标 MAC 均为 00） |
| 18 | 以太网 3（旧 192.168.1.101/25.12 设备） | **已不在 Get-NetAdapter** | — | — | 2026-12-26 的 if18 干扰源当前不在线/已移除；旧“if18 串台”风险仍按 §1.2 校验原则防范 |
| 25 | vEthernet (lan) | Up 10 Gbps | `192.168.6.180/24` | `00-16-31-F0-79-8C` | WSL 宿主网络；默认路由 `192.168.6.4` |
| 27 / 47 / 21 / 16 | X520-2 #2 / WLAN / X520-2 / vEthernet 内部 | Down/Up | `.2.250` / `.2.200` / — / `10.10.10.1` | — | 与本任务无直接关系；`if12` 另有 `.2.104`、`if20` 另有 `.2.106`，须与 `192.168.1.x` 区分 |

- 11:09:55 `if12` 尚无 IP；11:10:06 后出现 `192.168.2.104/24`（仍 Disconnected）。`netsh portproxy` 同时为 `.1.104` 与 `.2.104` 建了 8104 转发；**切 LAN1(5G) 后必须确认 if12 的地址是 `192.168.1.104/24`（lead 口径）还是 `.2.104`，并据此选源 IP/代理**。
- 采样时 `if20` 是唯一 Up 的 192.168.1.x 承载接口，`if18` 不在线；但**不要因此跳过校验**：每次操作前用 `Find-NetRoute`/`Get-NetNeighbor` 对目标接口（if20 或切换后的 if12）核对 `.254`（CFE）与 `.77`（xrdp netdev）的邻居 MAC 和 `uname -r=6.18.69`。
- 11:10 只读实测仍未见 LAN1(5G) 链路（if12 Disconnected）；**按 lead 11:08 通报，网线已从 LAN4 改接 LAN1(5G)**。两者时间差说明变更可能正在/尚未完成，执行前请以 `Get-NetAdapter`、接口 IP、`Get-NetNeighbor` 实测为准并回报。

#### 1.0.3 外壳端口口径与 M8/M9 关系

依据 `docs/plans/m9-multiport-recon.md:28-48`（M9 实测）与 lead 口径：

| 外壳丝印（面板） | 内部/驱动口径 | PHY / MDIO | 当前 M8 能力 |
|---|---|---|---|
| **LAN4** | lport **port1** / EGPHY addr2（`PhyId1=0x02→eth4`，flow 289） | EGPHY addr2 | p180d/p182 xrdp 用 `lport_ports=0x2` → `m3lan1`；CFE `set_port 1`/TFTP 也走此口；**当前 if20 接线处** |
| **LAN3** | lport **port2** / addr3（`eth3`，flow 291） | EGPHY addr3 | M8 未启用（M9 已验） |
| **LAN2** | lport **port3** / addr4（`eth2`，flow 293） | EGPHY addr4 | M8 未启用（M9 已验） |
| **LAN1(5G)** | lport **port4** / XFI-SERDES → 外部 **BCM54991L**（MDIO `0x1e`，`eth1`，flow 295） | 外部 2.5G/5G PHY | **M8 现有 xrdp 镜像未打通，无宿主机链路**；M9 级工作（`m9-multiport-recon.md:18,20,28-48,92`） |
| 无外壳 RJ45 | lport port0（管理候选） | GPHY addr1 | 不用于面板接线 |

- 旧版 §1.2 把 if20 描述为“port0(eth0/CFE 口)”是 2026-12-26 的历史表述，**以本表为准**：CFE `set_port 1` 与 xrdp `m3lan1` 均对应外壳 LAN4/port1（EGPHY addr2）。
- **重要操作影响**：网线改到外壳 LAN1(5G)/port4 后：
  1. M8 现有 xrdp `lport_ports=0x2`（仅 port1）没有宿主机链路；需要把网线切回 LAN4、或在 LAN1(5G) 上完成 port4/XFI/BCM54991L（M9 级）支持，二者都需 lead 决策，**不要在未确认链路时盲试板端网络/反复 HA**。
  2. CFE `set_port 1` 的 TFTP 下载路径依赖 port1/LAN4；LAN1(5G) 目前不是已证 CFE TFTP 路径。上板前先确认物理口/链路与 `set_port` 匹配。
  3. p180d/p182 镜像内参数 `board_ip=192.168.1.77`、`host_ip=192.168.1.100`（runner 参数）；若 LAN1 切换后宿主 IP 为 `192.168.1.104`，须同步调整 runner `host_ip`/板端 `src_mac`/路由，不能照搬旧值。

#### 1.0.4 宿主机服务、脚本、串口/TFTP、磁盘

| 项 | 11:09–11:11 实测 | 注意 |
|---|---|---|
| `tsrv`（HTTP 下载） | PID `658996`，`0.0.0.0:8104`，`python3 /home/enthlinn/srv4/tsrv.py`（07:23 起） | 不要重启；WSL 地址 `192.168.6.165`；Windows portproxy 见 §1.0.5 |
| `upsrv`（HTTP 上传） | PID `676038`，`0.0.0.0:8105`（10:09 起） | 手机测速上传用；可在 `port/owrt-test/logs`/`docs/plans/M8-wifi-tune.md` 查用法 |
| iperf3 | `192.168.6.165:5201` PID `694566`、`192.168.6.166:5201` PID `695324` | 仅宿主侧监听；板端/手机 iperf 非本 runbook 默认 |
| Windows TFTP | PID `600`：`C:\tftp_u2test\tftpd_win.ps1 -Root C:\tftproot -Port 69`；`0.0.0.0:69` PID `31816`/服务 | **另有 `192.168.6.180:69` UDP PID `12280`（勿动）**；PID 会变（12-26 是 600） |
| Windows 串口 relay | PID `30652`：`C:\temp\com7relay.ps1`；COM9 | 唯一允许碰 COM9 的进程；不要重启/不要开第二个 |
| `serial.log/in` | `/mnt/c/temp/serial.log` 177,652 B，mtime 11:10:34；`serial.in` 不存在 | 采样期间有 p182 写入，不是空闲证据；操作前看 owner |
| `work/harness` 与脚本 | `BGW320/work/harness` **不存在**；`BGW320/work/` 只有 `m9-build`/`m9-port`；实际脚本 `/home/enthlinn/bgw-cfe/work/winbridge/*`、`.../immortalwrt-port/hap.py`、`port/owrt-test/*.py` | 文档引用 `work/...` 处请按实际路径；不要新建/改脚本（H1 只改本文档） |
| 磁盘 | `/` 517G 可用（46%）；`/mnt/c` **34G 可用（84% 已用）** | 较 12-26 的 46G 减少；跑前 `df -h /mnt/c`，不要删非自己证据 |

#### 1.0.5 Windows portproxy 与 `192.168.1.104`（含 `0.0.0.0:8104` 核对）

11:10 `netsh interface portproxy show v4tov4` 实测（只列相关）：

```
192.168.1.104  8104 -> 192.168.6.165  8104
192.168.1.100  8104 -> 192.168.6.165  8104
192.168.1.2    8104 -> 192.168.6.165  8104
192.168.2.104  8104 -> 192.168.6.165  8104
192.168.2.106  8104 -> 192.168.6.165  8104
192.168.2.200  8104 -> 192.168.6.165  8104
192.168.6.180  8104 -> 192.168.6.165  8104
0.0.0.0        5201 -> 192.168.6.165  5201
192.168.1.104  5201 -> 192.168.6.165  5201
192.168.1.104  8105 -> 192.168.6.165  8105
192.168.1.100  8105 -> 192.168.6.165  8105
```

- **lead 口径**：端口代理为 `0.0.0.0:8104 → WSL 192.168.6.165:8104`。**实测未发现 `0.0.0.0:8104` 行**（只有 `0.0.0.0:5201`）；当前由逐源 IP 行覆盖（含 `.1.104`）。若验收要求 `0.0.0.0:8104`，需执行者/lead 确认后用 `netsh interface portproxy add v4tov4 listenaddress=0.0.0.0 listenport=8104 connectaddress=192.168.6.165 connectport=8104` 添加（会变更 Windows 网络配置，不在 H1 只读范围），并确保 Windows 防火墙放行 8104。
- **`192.168.1.104`**：portproxy 已有该源 IP；但 11:10 采样时无任何接口持有它（if12 仅 `.2.104`，且 Disconnected）。切 LAN1(5G) 后须给 if12 配 `192.168.1.104/24`（或核对 DHCP/现有配置）并 `Get-NetIPAddress -InterfaceIndex 12` 验证；不要把 `.1.100`（if20）与 `.1.104`（if12）混用。
- 旧 if20/源 IP `.100` 条目保留无妨（兼容旧 runner `host_ip=192.168.1.100`）；切换后板端 URL 目标/runner `host_ip` 需相应改为 `.1.104`。
- 端口验证应查 Windows 侧 `Get-NetTCPConnection -LocalPort 8104`（或 `curl http://192.168.1.104:8104/...`），不要只看 WSL `0.0.0.0:8104` 监听。

#### 1.0.6 最新 TAG/日志与状态表（以 `port/owrt-test/logs/` 实测为准，11:11 核对）

| TAG | logs 文件数（11:11） | 产物/最新证据 | 状态/说明 |
|---|---|---|---|
| `p180d` | 16 | `p180d-wf1-*`（baseline/W2/verify/panic）、E4 相关；`k618p180d.elf/dtb` 在 tftproot；`p180d-wf1-panic-2084.txt` 11:10 | **E4 PASS**（`docs/plans/M8-coex-e4.md`）；WF1 W1/W2 完成（`M8-wifi-tune.md`）；wl2 stop bridge panic 已留证 |
| `p181` | 2（`p181-verify.txt`、`p181-repack.txt`） | `k618p181.elf` 为 p182 repack 基座（`p182-repack.txt` base sha `b6f6146e…`） | **WF2 Phase1 离线版，已废弃/由 p182 取代**；无板上日志 |
| `p182` | 9（新增 `p182-final-state.txt` 11:10） | `p182-repack/verify/verify-w2/boot-console/board-state/xrdp-setup/serial-boot/tput-dl4/final-state`；tftproot 有 `k618p182.{elf,dtb}`（10:54） | **WF2 Phase2**：wl0/wl1/wl2 自动启动时序已验（autostart 23.81/30.92/38.00s，br-lan 未建导致 addif skip）；`tput-dl4` phone 760.7 Mbps（host 797.4）；串口 11:10 仍有输出，**收尾/断电状态由 owner 交接** |
| `p183` | 2（11:14：`p183-boot.txt` 777 B、`board-p183.log` 27KB+ 并增长） | tftproot 有 `k618p183.dtb`（11:12）；`p183-boot.txt` 记录 `ROUTE_OK`/冷启 `power off 12s`、CFE `set_port 1`/`ldt k618p183.dtb`、bootwait 到 125s；`board-p183.log` 已到 6.18.69 控制台 | **p171 护栏补测，11:14 正在板端启动/执行中（板卡被占用）**；未完成前不得并发上板，产物/结论待 owner 落 summary |
| 旧 `p140/p141` 等 | 保留 | Appendix A/B 仍有效作历史基线/回退 | 回退可用 `k618p140.elf/.dtb`；p182 基座是 p181（非 p140） |

- **TAG 查重/归档步骤（现行 §7.2 细则）**：任何新 TAG 必须先跑：

```bash
cd /home/enthlinn/BGW320
TAG=p<NNN>
ls -d port/owrt-test/logs/${TAG}-* 2>/dev/null
ls -l port/owrt-test/k618${TAG}.* /mnt/c/tftproot/k618${TAG}.* 2>/dev/null
grep -RIl "$TAG" docs/plans port/owrt-test 2>/dev/null | head
```

  三项都为空且确认无人占用该编号才可使用；编号取**现有最大 TAG +1**（不是旧文档写的 p141+1）。归档时把本轮 `logs/<TAG>-*`、`k618<TAG>.*`、runner/ko 的 sha256 记入 `<TAG>-summary.txt` 与 `sha256.txt`；不得删除/覆盖 p180d/p181/p182/p183 的证据。
- `p182` 之后下一新编号当前应为 `p184`（p183 已实际使用并占用板卡；**不要自行复用/覆盖**）。

#### 1.0.7 与 lead 11:08 交接描述的差异/待确认

1. **线缆/if12**：lead 称“网线已从 LAN4 改接 LAN1(5G)、if12 为唯一有线出口/192.168.1.104”；11:10–11:11 只读采样仍见 `if20 Up/192.168.1.100`、`if12 Disconnected/192.168.2.104`。需在真正执行前复核；可能是变更尚未完成/采样时间差。
2. **`0.0.0.0:8104`**：lead 口径有；实测 portproxy 无此行，仅有逐源 IP 行（含 `.1.104`）。需确认是否补加或接受按源 IP 转发。
3. **if12 的 IP**：实测只有 `.2.104`，无 `.1.104`；切 LAN1 时需配置/核对。
4. **p183**：lead 称 e4-build 进行中；11:11 无产物，但 11:13–11:14 已出现 `p183-boot.txt`/`board-p183.log`/`k618p183.dtb` 且板子已启动到内核控制台，说明 p183 已上板执行；TAG 表已更新，后续以 owner 的 summary 为准。
5. **p182 owner/电源**：板子 11:10 仍上电且串口活跃；HA on。H1 未改电源；下一位操作前须确认 p182/p183 owner 释放锁并按 §8 断电/冷启。
6. **`work/harness/`**：lead/旧文档引用的该目录不存在；脚本实际在 `/home/enthlinn/bgw-cfe/work/` 与 `port/owrt-test/`。
7. **`if18`**：已从适配器列表消失（不再有 192.168.1.101 干扰设备）；旧故障案例保留于 §1.2/§3，但校验原则不变。

> **历史基线更正注（2026-12-30 11:10）**：以下 §1.1–§1.6 保留 2026-12-26 17:17–17:25 原始采样供追溯，不应当作现行状态。已知需更正：① 旧 §1.2 将 if20 记为“板子 port0(eth0/CFE 口)”不准确，按 §1.0.3 应为外壳 LAN4 ↔ lport port1/EGPHY addr2；② 旧表 `if12 当前未插` 已被 lead 11:08 通报的“网线改接 LAN1(5G)、if12 唯一有线出口”取代（11:10 采样时尚未生效，见 §1.0.7）；③ `if18` 当前已不在 `Get-NetAdapter` 列表；④ 板卡现为上电/p182 状态而非 HA off；⑤ 最近基线不只有 p140/p141，已有 p180d/p181/p182（见 §1.0.6）。

### 1.1 板卡电源与 HA

只读命令：

```bash
cd /home/enthlinn/BGW320 && python3 /home/enthlinn/bgw-cfe/work/immortalwrt-port/hap.py status
```

实测（17:20）：

```
entity   : switch.giot_cn_1186852363_v8icm_on_p_2_1 = off (遥控用电源  开关 开关)
siblings : on_p_2_1=off  switch_p_7_1=off  toggle_button=unknown
metering : V=234 W=0 mA=0
board    : {'192.168.1.254:80': 'closed', '192.168.1.254:22': 'closed', '192.168.1.254:23': 'closed', 'ping': 'FAIL'}
```

- `hap.py` 仅允许操作该唯一实体，并要求 `friendly_name` 含“遥控用电源”；`off`/`on` 调 Home Assistant `/api/services/switch/turn_off|on`，`status` 是只读 GET。**严禁 toggle/批量/组调用**。
- `board:{...ping FAIL}` 是 WSL2 侧发起（本机 WSL 无 192.168.1.0/24 路由），**不能**据此判断板端网络；以 Windows 侧 `Find-NetRoute` + `Get-NetNeighbor` 为准。
- 断电复位窗口：HA `off` 后等 **12 s**（铁律 6–60 s）再 `on`；CFE 被 `phy`/`lport_*` 弄脏后必须 HA 断电，热重启无效。

### 1.2 Windows 网卡/邻居/路由（关键发现）

17:22–17:24 只读实测（PowerShell）：

| ifIndex | 名称 | 状态 | IPv4 | MAC | 用途 |
|---|---|---|---|---|---|
| 20 | 以太网（Realtek PCIe） | **Disconnected** | 192.168.1.100/24 | 00-E0-1A-5C-24-A6 | **板子 port0（eth0/CFE 口）**；断电故无链路 |
| 12 | 以太网 10（USB 5GbE） | Disconnected | 192.168.1.104/24 | 00-E0-4C-68-00-20 | 板子 port4/eth1（5G/lab 口），当前未插/无链路 |
| 18 | 以太网 3 | Up 1 Gbps | **192.168.1.101/24** | 00-0E-C6-C1-88-41 | **另一台设备**（对端 `0C-7C-28-1E-68-10`） |
| 25 | vEthernet (lan) | Up | (WSL 宿主网络) | 00-16-31-F0-79-8C | 默认路由 → 192.168.6.4 |

- `Get-NetRoute 192.168.1.0/24`：`if18 metric 25` 优先于 `if20 metric 100`；另有 `if20 192.168.1.254/32 metric 1`（p125_boot 添加/保留的 ActiveStore 路由），但 **if20 无链路时不生效**。
- 17:22 `Find-NetRoute -RemoteIPAddress 192.168.1.254` 返回 **InterfaceIndex 18**；`Get-NetNeighbor` 显示 `if18 192.168.1.254 → 0C-7C-28-1E-68-10 Reachable`，`if20 → 00-00-00-00-00-00 Unreachable`。
- 17:19 通过 `board.sh ping` / `board.sh run` 得到的“在线”响应实际来自 if18 那台设备：

```
Linux version 4.19.183 (enthlinn@X99) (gcc version 5.5.0 (GCC)) #1 SMP PREEMPT Sat Dec 19 20:40:58 CST 2026
uptime 519387s (~6 天); NAME="ImmortalWrt" VERSION="25.12-SNAPSHOT"; 99 modules (bcm_enet/bcmepon/dhd...)
```

  > 判定：**不是** 6.18 内存启动板（6.18 板 `uname -r` 应为 `6.18.69`，且模块只有 `bcm_support_probe`/`bdmf_probe`（+runner 预载 `bcm_lport_phys`）与 `xrdp_m3_probe`）。**不要对 if18 设备做任何写操作或 HA 操作。**

- **每次上板必须做的身份校验**（板子上电、if20 Up 之后）：

```powershell
Find-NetRoute -RemoteIPAddress 192.168.1.254 | Select-Object InterfaceIndex,InterfaceAlias,IPAddress
Get-NetNeighbor -InterfaceIndex 20 -AddressFamily IPv4 | Where-Object {$_.IPAddress -eq '192.168.1.254'}
```

  期望：`InterfaceIndex = 20`，邻居 MAC 为板口 MAC（按 runner `src_mac=20:78:52:c9:7d:3c` 推断应为 `20-78-52-C9-7D-3C`；最终以 CFE/板端实际为准）。若仍为 if18/MAC `0C-7C-28-1E-68-10`，**停止**，先解决路由/接口选择（不在本手册自动操作范围内，需执行者/用户确认，例如临时禁用 if18 或按接口绑源 IP），不要盲目 `board.sh run`。

### 1.3 板端最近状态（M7 末尾）

- `port/owrt-test/logs/p141-postcheck.txt`（16:06）显示：板端 root shell 在线、`RC=0`、`uptime 626.19s`、`ignore_loglevel=N`、`printk=1 4 1 7`、模块 `xrdp_m3_probe 901120 (0)`、`bcm_lport_phys 1318912`、`bcm_support_probe 110592`、`bdmf_probe 1245184`；IRQ：`36:0, 39:2, 40:0, 52:0, 53:0, 54:0`。
- 16:05:59 之后 `serial.log` 无新写入；17:20 HA 已 off、if20 无链路 ⇒ **板子其后被断电，当前无 root shell**。
- `port/owrt-test/logs/p140-summary.txt`、`p141-summary.txt`、`p141-sha256.txt` 为 M7 两份结果；`port/xrdp/analysis/m7-final-status.md` 记录 M7 状态与遗留（`ring34=0` 未复测、SA 学习/flow-cache/稳态大流量、feed/recycle 压测、PHY 集成、TX/auto-reply 仅 IPv4）。

### 1.4 宿主机 / 构建环境 / 磁盘

| 项 | 实测 | 备注 |
|---|---|---|
| 宿主 | Linux X99（WSL2），load ~2.1/2.9/3.0；当前**无** make/gcc 构建进程 | 17:24 |
| WSL 网络 | eth0 `192.168.6.165/24`，默认路由 `192.168.6.4`；**无 192.168.1.0/24 路由、无 /dev/ttyUSB\*** | 板端操作全走 Windows 侧封装 |
| `/` 磁盘 | 1007G 总，420G 已用，**537G 可用（44%）** | 富余 |
| `/mnt/c`（C:） | 200G 总，155G 已用，**46G 可用（78%）** | tftproot（约 4.29 GB）+ `C:\temp` 抓包/串口日志；注意增长 |
| 内核树构建目录 | `/home/enthlinn/BGW320/immortalwrt/build_dir/target-aarch64_cortex-a53_musl/linux-bcm6858_generic/linux-6.18.69` 存在 | 含 `Image`、`Image-initramfs`、`image-bcm96858-bgw320-505.dtb`、`nokia_bgw320-505-kernel.bin` |
| ImmortalWrt 产物 | `immortalwrt/bin/targets/bcm6858/generic/`：`immortalwrt-bcm6858-generic-nokia_bgw320-505-initramfs-kernel.bin` = 43,421,704 B（2026-12-22 20:23）；`...-kernel.bin` = 11,833,352 B；`sha256sums` 等 | 最近一次全量镜像构建在 12-22；之后未再全量构建 |
| 工具链 | `immortalwrt/staging_dir/toolchain-aarch64_cortex-a53_gcc-15.3.0_musl/bin/aarch64-openwrt-linux-*` 存在（OpenWrt GCC 15.3.0）；宿主 gcc 15.2.0 | 与 p140 日志 `aarch64-openwrt-linux-musl-gcc 15.3.0` 一致 |
| 外部模块工具链变量 | `KDIR`=上述 linux-6.18.69；`CROSS`=上述工具链前缀 `aarch64-openwrt-linux-musl-`；`STAGING`=`immortalwrt/staging_dir/target-aarch64_cortex-a53_musl` | 见 §2 Phase 1 |
| DTB 源 | `.../linux-6.18.69/arch/arm64/boot/dts/broadcom/bcmbca/bcm96858-bgw320-505.dtb`（sha `621fdcc9…3cf15`，= `k618p140.dtb`；= 2026-12-22 的构建产物） | 与 `k618p138.dtb`/`k618p140.dtb` 相同 |
| 现有模块 | `port/xrdp/xrdp_m3_probe.ko` 6,422,800 B（sha `6043cb92…88395`，15:27）；`port/xrdp/m3-build/xrdp_m3_probe.ko` 同尺寸（15:26）；`port/xrdp/modules.order` 存在（17 B，15:26） | 源码 `port/xrdp/xrdp_m3_probe_main.c` 333,677 B（sha `8c237463…5059e`） |
| 现有 ELF | `port/owrt-test/k618p140.elf` 43,425,800 B（sha `e7ff4c91…be16d2`，15:33）；`k618p138.elf` 为 repack 基座（sha `34564069…65368`） | ELF 头：`ET_EXEC`，AArch64，`e_entry=0x10000000` |

> 备注：`readelf -h` 对 `k618p140.elf` 会警告 “possibly corrupt ELF file header … non-zero section header offset, but no section headers” —— 这是 CFE `r` 所需的手工 ELF 布局（只有 1 个 `PT_LOAD`，`e_shoff` 置尾后），不是镜像损坏。

### 1.5 串口 relay / TFTP / tftproot

- **串口 relay**（Windows 侧，独占 COM9）：
  - 进程 PID **30652**：`C:\temp\com7relay.ps1`，启动于 2026-12-25 03:12:51；它是唯一允许碰 COM9 的进程。
  - 协议：WSL 写 `/mnt/c/temp/serial.in`（文本+`\r`，一次完整命令；relay 读完会删除它）→ relay 把串口输出追加到 `/mnt/c/temp/serial.log`。**不要写 serial.log，不要自己打开 COM9/建第二个 relay**。
  - 现状：`serial.log` 966,161 B，mtime 2026-12-26 16:05:59，尾部为 `P141POST_END` → `root@ImmortalWrt:~# echo __BGW_END__` → `__BGW_END__` → 空提示符；`serial.in` 不存在（空闲）。
  - 已知坑：`p140_run.py` 每次发送 48 B 分块写 `serial.in.tmp` 再 `os.replace`，等文件消失（≤1 s）+0.1 s；写太快/不分块会丢字符。`ser.sh` 与 `p125_boot.py`/`p*_run.py` 共用同一 `serial.log`/`serial.in`，**同一时刻只允许一个执行者**。
- **TFTP 服务**：Windows 侧 PID **600**（`tftpd_win.ps1 -Root C:\tftproot -Port 69 -Log C:\tftproot\tftpd.log`，自 2026-12-24 00:02 起）。`Get-NetUDPEndpoint`：`0.0.0.0:69 PID 600`；另有 `192.168.6.180:69 PID 12280`（WSL/其它服务，勿动，与本板 TFTP 无关）。
- **tftproot**（`/mnt/c/tftproot` = `C:\tftproot`）：最新 `k618p140.elf`/`k618p140.dtb`（15:33）；无 p141 专属镜像（p141 复用 p140）；历史 p16…p138 等约 4.29 GB。`tftpd.log` 最后记录 15:54–15:55 p141 启动（dtb 7665 B；elf 43,425,800 B，`blocks=42409`，`DONE`）。
- **抓包/主机侧脚本**：`port/owrt-test/p134_arp.ps1`（sha `3fe96fc4…21b7c`）被 runner 拷到 Windows `C:\temp\m7-arp\p134_arp.ps1`；主机侧 `pktmon` 产物位于 `/mnt/c/temp/m7-arp/`，再由 runner 复制回 `port/owrt-test/logs/<TAG>-cap-*`。`p140_run.py` 通过 `C:\temp\m7-arp\<TAG>cap.ready` / `.go` 与 PowerShell 同步并在 `C:\temp\m7-arp\<TAG>cap-*-report.txt` 产出报告。

### 1.6 无法只读确认/需执行者确认的事项

- HA 当前 off 是人为/上一轮收尾（p141 16:06 后）还是自动断电：**未确认**，仅记录事实（`serial.log` 16:05:59 后无写入，HA 17:20 读为 off）。
- if18 设备的身份/归属（非本手册任务）：**未确认**，判定为“另一台在线设备（ImmortalWrt 4.19.183）”，禁止对其操作。
- 当前 tftproot 中所有历史 ELF 的完整性：**未全量校验**；仅确认 `k618p140.{elf,dtb}` 与 `port/owrt-test` 同 sha。
- eMMC 是否有历史写入：只能按“本轮仅 TFTP 内存启动”的日志与操作纪律断言；本轮未上板，**不做** eMMC 读/写校验。

---

## 2. M8 上板 Runbook（可复现；绝对路径；每步含耗时/失败）

> **执行者前置**：必须独占“板子 + COM9 relay + TFTP + HA + Windows 抓包目录”这组资源（见 §5）。本手册中所有命令均假设在 `/home/enthlinn/BGW320` 下执行、Windows 侧 PowerShell 路径 `/mnt/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe` 可用、WSL 对 `/mnt/c` 可读写。
>
> **编号约定**：新测试编号取 `<NNN>`（如 p142、p143…），对应 `TAG=p<NNN>`；严禁覆盖已有 `p<NNN>-*` 日志/镜像/runner（`repack_m3.py` 默认拒绝覆盖，除非 `-f`）。

### Phase 0 前置检查（约 30–60 s；全只读，开始前每次必做）

```bash
# 0.1 工作区/脚本/工具链/磁盘
df -h / /mnt/c
ls -la /home/enthlinn/BGW320/port/owrt-test/k618p140.elf /home/enthlinn/BGW320/port/owrt-test/k618p140.dtb
ls -la /home/enthlinn/BGW320/immortalwrt/build_dir/target-aarch64_cortex-a53_musl/linux-bcm6858_generic/linux-6.18.69
ls -la /home/enthlinn/BGW320/immortalwrt/staging_dir/toolchain-aarch64_cortex-a53_gcc-15.3.0_musl/bin/aarch64-openwrt-linux-musl-gcc
# 0.2 串口 relay 与 TFTP 服务（只读 status；不要 kill/重启）
/mnt/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe -NoProfile -Command \
  "Get-Process -Id 600,30652 | Select-Object Id,StartTime,CPU; Get-NetUDPEndpoint -LocalPort 69 | Select-Object LocalAddress,OwningProcess"
stat -c '%y %s %n' /mnt/c/temp/serial.log 2>&1; ls -la /mnt/c/temp/serial.in 2>&1 || true
# 0.3 HA 状态
python3 /home/enthlinn/bgw-cfe/work/immortalwrt-port/hap.py status
# 0.4 确认没有别的构建/上板进程（有则停手沟通）
pgrep -af 'make|aarch64-openwrt|p125_boot|p140_run|p141_run|p142_run' | grep -v pgrep || true
# 0.5 2026-12-30 现行环境（只读；不要重启服务）
ls -d /home/enthlinn/BGW320/work/harness 2>/dev/null || echo "work/harness 不存在（正常；脚本在 bgw-cfe/work 与 port/owrt-test）"
ss -ltnp | grep -E ':8104|:8105|:5201' || true
ps -ef | grep -E 'tsrv|upsrv|p18[0-9]|p183|e4-build' | grep -v grep || true
ls -lt /home/enthlinn/BGW320/port/owrt-test/logs | head -12
/mnt/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe -NoProfile -Command \
  "Get-NetAdapter | Where-Object {\$_.ifIndex -in 12,20,18} | Select-Object ifIndex,Name,Status,LinkSpeed,MacAddress | Format-Table -Auto; \
   Get-NetIPAddress -AddressFamily IPv4 | Where-Object {\$_.ifIndex -in 12,20} | Select-Object ifIndex,IPAddress,PrefixLength | Format-Table -Auto; \
   Get-NetUDPEndpoint -LocalPort 69 | Select-Object LocalAddress,OwningProcess; \
   netsh interface portproxy show v4tov4 | Select-String '8104|5201'"
```

**判定标准**：
- `serial.log` 不应在你操作期间被其它进程追加；`serial.in` 不存在。
- UDP 69 至少有 `0.0.0.0:69`（PID 600）；不要动 `192.168.6.180:69`。
- 开始前 HA 可 on 可 off（p125_boot 自己会 off 12 s → on）。
- 若发现 sibling 正在跑上板/抓包/改 runner：**等待**，不要并发。
- **2026-12-30 追加判定**：
  - `if20` 与 `if12` 哪个 Up、持有何 IP 是动态的：采样时 `if20 Up/192.168.1.100`、`if12 Disconnected/192.168.2.104`；按 lead 交接切到 LAN1(5G) 后应为 `if12 Up/192.168.1.104`、`if20` 无链路。**不要把 if20/20 写死**，用 `Get-NetAdapter` 实测后决定验证/SSH 接口；`if18` 当前应“查无此接口”（若重新出现且占 .254，回到 §1.2 防串台）。
  - `tsrv`（`0.0.0.0:8104`，PID 658996）、`upsrv`（`0.0.0.0:8105`，PID 676038）、relay（PID 30652）、TFTP（PID 600/`0.0.0.0:69`）运行中属正常，**不要重启**；另见 UDP 69 PID 12280 是 `192.168.6.180:69`，不是板子 TFTP。
  - `serial.log` 采样时 mtime 11:10:34 且在增长（p182 收尾）**不是空闲证据**；必须确认 p182/p183 owner 已释放锁。
  - 端口代理：确认 `netsh interface portproxy show v4tov4` 有 `192.168.1.104:8104→192.168.6.165:8104`（或按 lead 要求补/核对 `0.0.0.0:8104`），并从 Windows 侧验证 `Get-NetTCPConnection -LocalPort 8104`；缺 `0.0.0.0:8104` 时不要假设已通。
  - 新 TAG 查重按 §7.2 三命令执行（logs / `k618<TAG>.*` / tftproot）；当前最大已用 TAG 为 p182，p183 已预留。

### Phase 1 改参/重建 ko（仅代码改动时；只改参数可跳过到 Phase 2 或直接复用 ELF）

1. 改源码：`/home/enthlinn/BGW320/port/xrdp/xrdp_m3_probe_main.c`（只改必要处；保留 p140 的 UBUS 恢复逻辑）。
2. 构建环境变量与命令（与 p140 一致；**注意 `modules.order` 陷阱**）：

```bash
cd /home/enthlinn/BGW320/port/xrdp
KDIR=/home/enthlinn/BGW320/immortalwrt/build_dir/target-aarch64_cortex-a53_musl/linux-bcm6858_generic/linux-6.18.69
CROSS=/home/enthlinn/BGW320/immortalwrt/staging_dir/toolchain-aarch64_cortex-a53_gcc-15.3.0_musl/bin/aarch64-openwrt-linux-musl-
STAGING=/home/enthlinn/BGW320/immortalwrt/staging_dir/target-aarch64_cortex-a53_musl
# 临时移走源码树 modules.order（否则 out-of-tree 构建报错），构建后原样放回
mv modules.order /tmp/modules.order.bak
# 全量重编（约 1–2 min：p140 完整 clean 113 CC，15:24:59→15:26:12 ≈ 73 s；增量 1 文件约 10–20 s）
rm -rf m3-build/*   # 保留隐藏文件 .gitignore（如有需要）
make -j8 -C "$KDIR" M=/home/enthlinn/BGW320/port/xrdp MO=/home/enthlinn/BGW320/port/xrdp/m3-build \
  XRDP_BUILD_M3=1 ARCH=arm64 CROSS_COMPILE="$CROSS" STAGING_DIR="$STAGING" modules \
  > /home/enthlinn/BGW320/port/xrdp/logs/m3-build.log 2>&1
echo BUILD_RC=$?
mv /tmp/modules.order.bak modules.order
cp -f /home/enthlinn/BGW320/port/xrdp/m3-build/xrdp_m3_probe.ko \
      /home/enthlinn/BGW320/port/xrdp/xrdp_m3_probe.ko
```

3. 编译结果与产物校验（约 5–10 s）：

```bash
tail -5 /home/enthlinn/BGW320/port/xrdp/logs/m3-build.log
grep -c '^  CC ' /home/enthlinn/BGW320/port/xrdp/logs/m3-build.log   # p140 clean 为 113
# 期望：BUILD_RC=0；0 error；main.c 0 warning；1 条 modpost missing MODULE_DESCRIPTION；modpost unresolved 0
grep -n 'unresolved\|forbidden\|NONE' /home/enthlinn/BGW320/port/xrdp/logs/m3-build.log | tail -10
# 标称模块要求（沿用 M3 冻结基线）：GPL；vermagic 6.18.69 SMP mod_unload aarch64；
# depends/softdep pre = bcm_lport_phys,bcm_support_probe,bdmf_probe；禁符号 NONE
modinfo /home/enthlinn/BGW320/port/xrdp/xrdp_m3_probe.ko | grep -E 'vermagic|depends|softdep|license|description'
nm -u /home/enthlinn/BGW320/port/xrdp/xrdp_m3_probe.ko | wc -l   # p138/p140 为 106；记录变化
sha256sum /home/enthlinn/BGW320/port/xrdp/xrdp_m3_probe.ko \
          /home/enthlinn/BGW320/port/xrdp/xrdp_m3_probe_main.c \
          /home/enthlinn/BGW320/port/owrt-test/m3-build/xrdp_m3_probe.ko 2>/dev/null
```

> 禁止 `make -n`（会破坏构建状态）；禁止 `eponmodbuild`（96858 impl1/2 路径 bug）；不要 `rmmod` 内核禁列模块。`
> 若还改了 `gen-src`/`data_path_init.c`：按 `port/xrdp/M3-DESIGN.md` §20.1 的 `gen-src.py` 流程先重新生成，再构建。

**耗时**：全量 ko ~1–2 min（-j8）；仅改参不涉及编译。**常见失败**：未移走 `modules.order` → make 报错；`m3-build` 混入旧对象 → 先清空再编；`modpost unresolved ≠ 0` → 不要上板，先修符号；STM32/工具链路径写错 → 检查 `$KDIR`/`$CROSS`/`$STAGING` 是否存在。

### Phase 2 重打包 ELF（快路径）或 全量构建 initramfs + mkelf + DTB（慢路径）

#### 2A 快路径：新 ko 替换进现有 ELF 的内嵌 initramfs（p140/p141 路径；约 2–5 s）

```bash
cd /home/enthlinn/BGW320
python3 /home/enthlinn/BGW320/port/owrt-test/repack_m3.py \
  /home/enthlinn/BGW320/port/xrdp/xrdp_m3_probe.ko \
  -b /home/enthlinn/BGW320/port/owrt-test/k618p140.elf \
  -o /home/enthlinn/BGW320/port/owrt-test/k618p<NNN>.elf \
  -d lib/modules/6.18.69/xrdp_m3_probe.ko \
  --remove-entry lib/modules/6.18.69/rdpa_gpl_probe.ko
# 若输入/输出同名会拒绝；不要加 -f 覆盖已有产物。
# DTB 不变时复制同名新编号（p140 dtb 与 p138 完全相同）：
cp -p /home/enthlinn/BGW320/port/owrt-test/k618p140.dtb \
      /home/enthlinn/BGW320/port/owrt-test/k618p<NNN>.dtb
```

- 脚本行为（已读源码核对）：保留 base ELF `0x1000` 前包装与 post-`__initramfs_size` 字节；删除 dest 同名旧条目与其它 `lib/modules/*/xrdp_*.ko`（以及显式 `--remove-entry` 的条目），插入新 ko；按 512 B 对齐；更新 `__initramfs_size`（位于 `SIZE_OFF=42147168`）与 post-initramfs 保留字节；打印 base/new sha256、entries、capacity/slack、抽样验证 `ELF prefix OK; cpio entries OK; post-initramfs OK`。
- 容量：`capacity=SIZE_OFF-CPIO_START=31570436`，p140 实测 `used=31501824 slack=68612`（**仅剩 ~67 KB 余量**！ko 尺寸/压缩若显著增长需 `--remove-entry` 或增大基座，超限脚本会拒绝）。记录新 ELF/DTB/ko 的 sha256 到新日志 `<TAG>-repack.txt`。

> **2026-12-30 更新**：容量/余量随基座变化，不再是固定 68 KB：p182 以 `k618p181.elf`（sha `b6f6146e…`）为 base，`entries=798 slack=2913284`（`logs/p182-repack.txt`）。新 TAG 请以实际 `repack_m3.py` 输出/新 `<TAG>-repack.txt` 为准；p140 仍是可用历史回退基座（`e7ff4c91…`）。

```bash
sha256sum /home/enthlinn/BGW320/port/owrt-test/k618p<NNN>.elf \
          /home/enthlinn/BGW320/port/owrt-test/k618p<NNN>.dtb \
          /home/enthlinn/BGW320/port/xrdp/xrdp_m3_probe.ko \
  | tee /home/enthlinn/BGW320/port/owrt-test/logs/<TAG>-repack-sha256.txt
```

#### 2B 慢路径：重建 initramfs-kernel.bin → mkelf.py（仅在改内核配置/补丁/基础文件/包/DTB 时）

```bash
# 1) 全量构建（耗时显著；p41/p44 历史用 make -j24 V=s。预计数分钟到更久，取决于改动是否触及内核）
cd /home/enthlinn/BGW320/immortalwrt
FAKEROOTDONTTRYCHOWN=1 make -j24 V=s \
  > /home/enthlinn/BGW320/port/owrt-test/logs/<TAG>-build.log 2>&1
echo BUILD_RC=$?
ls -la /home/enthlinn/BGW320/immortalwrt/bin/targets/bcm6858/generic/immortalwrt-bcm6858-generic-nokia_bgw320-505-initramfs-kernel.bin
# 2) 包装为 CFE ELF（entry 必须 0x10000000）
python3 /home/enthlinn/BGW320/port/owrt-test/mkelf.py \
  /home/enthlinn/BGW320/immortalwrt/bin/targets/bcm6858/generic/immortalwrt-bcm6858-generic-nokia_bgw320-505-initramfs-kernel.bin \
  /home/enthlinn/BGW320/port/owrt-test/k618p<NNN>.elf 10000000
# 3) DTB：若 DTS 改了，从内核树取新产物并核对 bootargs
cp -p /home/enthlinn/BGW320/immortalwrt/build_dir/target-aarch64_cortex-a53_musl/linux-bcm6858_generic/linux-6.18.69/arch/arm64/boot/dts/broadcom/bcmbca/bcm96858-bgw320-505.dtb \
      /home/enthlinn/BGW320/port/owrt-test/k618p<NNN>.dtb
dtc -I dtb -O dts /home/enthlinn/BGW320/port/owrt-test/k618p<NNN>.dtb 2>/dev/null | grep -A3 'bootargs'
```

- **DTB 约束（TFTP 内存启动专用）**：`bootargs` 当前为 `console=ttyS0,115200 earlycon ignore_loglevel panic=10 clk_ignore_unused pd_ignore_unused`；**不要为 initramfs 启动加 `root=/dev/mmcblk0pX`**（那是 eMMC rootfs 路径的规则，会把启动引向 eMMC 分区；initramfs 启动靠内嵌 `/init`，CFE `Setting ROOTFS: root=` 为空是正常的）。DTB 必须单独 `ldt`（CFE 跳转时 `x0` 指向 `dtb@0xf00000`）；不要用 appended DTB。
- **2026-12-30 现状**：p180d/p182 使用 `k618p182.dtb`（7,661 B，p180d 7,661 B）；E4/WF1 实证 `ignore_loglevel` 会让 xrdp per-frame `pr_info` 灌满串口并把吞吐拖到 ~3 Mbps，实板 DTB 采用 `loglevel=4`（见 `docs/plans/M8-coex-e4.md`、`M8-wifi-tune.md`）；改 DTB 后同时核对 `bootargs` 与 loglevel。
- 改内核配置时：`cd /home/enthlinn/BGW320/immortalwrt && yes '' | FAKEROOTDONTTRYCHOWN=1 make kernel_oldconfig` 后再构建。
- 全量构建后先保留旧 p140 `k618p140.elf/.dtb` 作为已知可用回退基座；新 ELF 需校验 `readelf -h`：`Machine: AArch64`、`Type: EXEC`、`Entry point address: 0x10000000`。
- 新增文件放 `immortalwrt/files/...`（如曾于 p65 用于 `dhd.ko`）时需同步 `sha256`/体积记录。

### Phase 3 放 tftproot 并校验（约 5–10 s）

```bash
# 只拷贝新文件（覆盖同名前确认无其它执行者正在用）
cp /home/enthlinn/BGW320/port/owrt-test/k618p<NNN>.elf /mnt/c/tftproot/
cp /home/enthlinn/BGW320/port/owrt-test/k618p<NNN>.dtb /mnt/c/tftproot/
sha256sum /home/enthlinn/BGW320/port/owrt-test/k618p<NNN>.elf /mnt/c/tftproot/k618p<NNN>.elf \
          /home/enthlinn/BGW320/port/owrt-test/k618p<NNN>.dtb /mnt/c/tftproot/k618p<NNN>.dtb
# 确认 TFTP 服务仍绑 0.0.0.0:69（只读）
/mnt/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe -NoProfile -Command \
  "Get-NetUDPEndpoint -LocalPort 69 | Select-Object LocalAddress,OwningProcess; Get-Process -Id 600 | Select-Object Id,StartTime"
```

- 期望：源/目标 sha256 成对一致；`0.0.0.0:69 PID 600` 在；`tftpd.log` 可读。
- 常见失败：TFTP 服务绑定在错误 ifindex/网卡重连后失效（`tftp.sh` 可查/起，但**不要在别人用 TFTP 时重启**）；文件名大小写/后缀不一致；`/mnt/c` 写入权限/空间不足。
- 注意：Windows 侧 TFTP 根是 `C:\tftproot`，WSL 只通过 `/mnt/c/tftproot` 访问；**不要**在 WSL 里起 69/UDP 服务（WSL NAT 收不到 CFE 请求）。

### Phase 4 冷启动并进入 CFE，`set_port 1` → `ldt` → `r`

#### 4A 自动（推荐；等价于手工序列）

> **2026-12-30 接线注意（重要）**：CFE `set_port 1`/TFTP 与 M8 xrdp `m3lan1` 走的是外壳 **LAN4**（lport port1/EGPHY addr2）。若网线已按 lead 通报改接外壳 **LAN1(5G)**（port4/XFI/BCM54991L），现有 M8 镜像/CFE 路径没有宿主机链路，`p125_boot.py` 的 TFTP/SSH 不会成功；先按 §1.0.3/§1.0.7 确认物理口与链路，或在 lead 批准后把线切回 LAN4，勿盲跑。

```bash
TAG=p<NNN> python3 /home/enthlinn/BGW320/port/owrt-test/p125_boot.py
```

`p125_boot.py` 实际流程（已读源码）：
1. Windows 侧确认/添加 `192.168.1.254/32 via ifIndex 20 metric 1`（已存在打印 `ROUTE_OK`）。**注意：脚本不检查 if18 是否也响应 .254；上电前/后按 §1.2 用 `Find-NetRoute`/`Get-NetNeighbor` 复核。**
2. `hap.py off` → 等 12 s → `hap.py on`。
3. 每 0.5 s 向 `/mnt/c/temp/serial.in` 写 `\r` 灌 CR，最多 420 s，等 `serial.log` 尾部出现 `CFE>`（同时监控是否直接 `root@ImmortalWrt` 或 `Kernel panic`）。
4. 看到 `CFE>` 后：等 0.5 s 发 `\r`；等 0.8 s 发 `set_port 1\r`；等 1.5 s；`ldt 192.168.1.100:k618<TAG>.dtb\r`（最多 3 次，每次 4 s；检查 `Finished loading`）。
5. 成功后 `r 192.168.1.100:k618<TAG>.elf\r`，等 1.5 s，然后最多 115 s 轮询 `root@ImmortalWrt` 或 `cfg80211` 或 `Kernel panic`。
6. 全量串口捕获写到 `/home/enthlinn/BGW320/port/owrt-test/logs/board-<TAG>.log`（p140 为 47,334 B / p141 为 47,336 B）；stdout 打印 `ROUTE_OK / power off 12s... / cfe True waited ~35 / after ldt tail / booted True panic False / saved ...`。

**实测耗时（p140/p141）**：off 12 s + on→CFE ~23 s（脚本 `waited 35` 含 off 12 s）→ `ldt` ~2–5 s → `r`+TFTP 加载+内核启动到 `root@ImmortalWrt` 约 70–90 s（tftpd 日志里 43 MB ELF 单次传输约 20–60 s，p141 记录 15:54:30 RRQ → 15:55:31 DONE ≈ 61 s，含 `stale ACK` 重传）。**合计约 2–3 分钟**。

#### 4B 手工兜底（仅当 p125_boot 未抓到且人守串口日志；仍不直接开 COM9）

```bash
# 断电/上电（唯一实体）
python3 /home/enthlinn/bgw-cfe/work/immortalwrt-port/hap.py off; sleep 12
python3 /home/enthlinn/bgw-cfe/work/immortalwrt-port/hap.py on
# 上电后 t=15–45 s 窗口：每 0.5 s 写 CR 到 serial.in（不要用 ser.sh 并发，不要开串口设备）
for i in $(seq 1 80); do printf '\r' > /mnt/c/temp/serial.in; sleep 0.5; tail -c 300 /mnt/c/temp/serial.log | tr -d '\r' | tail -2; done
# 看到 "CFE> " 后：
printf 'set_port 1\r' > /mnt/c/temp/serial.in; sleep 1.5
printf 'ldt 192.168.1.100:k618p<NNN>.dtb\r' > /mnt/c/temp/serial.in; sleep 4
printf 'r 192.168.1.100:k618p<NNN>.elf\r' > /mnt/c/temp/serial.in
```

**CFE 期望输出**（见 `logs/board-p140.log`）：
`Port 1: EGPHY:GMII:0x2 - Link Up 1000 Mbps Full duplex` / `Setting as Active` / `BGW rescue DHCP server ready on 192.168.1.254` → `CFE> set_port 1` → `*** command status = 0` → `Loading 192.168.1.100:k618p<NNN>.dtb ... Finished loading 7665 bytes` → `r ...` → `Entry at 0x0000000010000000` / `Starting program at 0x0000000010000000` / `/memory = 0x40000000 bytes @ 0x0` / `Setting ROOTFS: root=` / `Appending CFE version/NVRAM to dtb` / `!!! Resetting eMMC to idle state NOW 1!!!` → `Linux version 6.18.69 ...`。
**注意**：CFE 在此期间还会自己广播 `BGW rescue DHCP server ready on 192.168.1.254`，与 if18 设备同名 IP，更凸显 §1.2 的接口/邻居校验必要；不要用 `board.sh ping` 的“成功”判断 CFE/板端。

**常见失败（Phase 4）**：见 §3 表。

### Phase 5 等待 shell 与身份校验（约 20–40 s）

```bash
# 1) 串口日志里确认 shell 提示符与内核版本
grep -a -m3 'root@ImmortalWrt\|Linux version 6.18.69' /home/enthlinn/BGW320/port/owrt-test/logs/board-<TAG>.log
# 2) Windows 路由/邻居（2026-12-30：接口动态；示例用 if20，若网线切到 LAN1(5G) 应改用实测 Up 的 if12；先 Get-NetAdapter 确认）
/mnt/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe -NoProfile -Command \
  "Find-NetRoute -RemoteIPAddress 192.168.1.254 | Select-Object InterfaceIndex,InterfaceAlias; Get-NetNeighbor -InterfaceIndex 20 -AddressFamily IPv4 | Where-Object {\$_.IPAddress -eq '192.168.1.254'} | Select-Object InterfaceIndex,IPAddress,LinkLayerAddress,State"
# 3) 只读身份校验（必须 6.18.69；不得是 4.19.183）
bash /home/enthlinn/bgw-cfe/work/winbridge/board.sh run 'echo __ID__; uname -r; cat /proc/uptime; lsmod; echo __END__'
```

**判定**：`uname -r = 6.18.69`；初始 `lsmod` 仅 `bcm_support_probe`、`bdmf_probe`（p140 记录；`bcm_lport_phys` 由 runner 在 insmod 前预载）；`uptime` 为数十秒级；**若 `uname -r = 4.19.183` 或 uptime ~6 天 → 打到了错设备（if18），立即停手**，按 §1.2 重查路由（不要对错设备做任何写操作，也不要复位 HA 以“重试”直到确认原因）。
另（2026-12-30 更新）：按 lead 11:08 通报，USB 5G 网卡 `if12`（Windows `192.168.1.104/24`）将成为唯一有线出口，对应板端**外壳 LAN1(5G)=lport port4/XFI/外部 BCM54991L（MDIO 0x1e）**；但 11:10 实测 if12 仍 Disconnected/仅有 `.2.104`，且 **M8 现有 xrdp 镜像只启 `lport_ports=0x2`（port1/LAN4），在 LAN1 5G 未打通前无宿主机链路**。执行前必须核对实际 Up 的接口/IP/邻居（§1.0.2），必要时改 runner `host_ip=192.168.1.104` 并确认 portproxy；不要假设 if20 永远在线。

### Phase 6 执行 M8 测试（runner 驱动串口 + 主机抓包）

#### 6A 复用现有 runner 跑参数矩阵（不改代码；最省时）

`p140_run.py`（sha `63e3a379…d9127`）与 `p141_run.py` 是现成模板；每次测试前复制为新文件（保留旧文件），按测试目的改 `TAG` 默认值与 insmod 参数，再运行。**TAG 必须新编号**；runner 会写 `logs/<TAG>-*.txt` 并接管串口与主机抓包。若使用 `p140_run.py` 直接跑，务必 `TAG=p<NNN> python3 ...` 且改参数（p140 的 `P1..P5` 写死在文件中，**只改 TAG 会得到与 p140 相同参数**）。

`p140_run.py` 流程与耗时（15:42:39–15:43:44 ≈ 65 s，HOLD_MS=46 s）：
1. 等 shell 提示符 → 预载 `bcm_lport_phys.ko`（p140 有 “lport preload ok”，并加载依赖）→ 设串口日志/printk（`ignore_loglevel=Y`、`printk 7 4 1 7`）→ `dmesg -c` 清屏。
2. 复制/启动 Windows 抓包 `C:\temp\m7-arp\p134_arp.ps1`（ARP=12/20、ICMP=2/5 等由 PS1 参数；`C:\temp\m7-arp\<TAG>cap.ready`）→ 写 `GO`（`<TAG>cap.go`，p140 在 insmod **前** 写 GO，让主机发包与 insmod 并行）。
3. 后台 `insmod /lib/modules/6.18.69/xrdp_m3_probe.ko <P1> <P2> ...`（分块 48 B 写 `serial.in`）。
4. 轮询等 stage3 / `RX ready + LPORT bring-up OK`（timeout 150 s；p140 于 insmod 后 +5.08 s 命中）→ p140 还有 `tx_delay_ms=10000` 等主机链路与抓包就绪 → 等 HOLD 结束（p140 约 insmod 后 46 s）。
5. quiet 清屏（循环 `echo N` / `echo 1 4 1 7`，确认 `N_1 4 1 7` 最多 8 次）→ `dmesg -c` → 写 sysfs dump：`echo 1 > /sys/module/xrdp_m3_probe/parameters/p139_dump`（`HW_DUMP_SYSFS`）与 `rnr_trace_early_dump` → 等 2 s → `dmesg -c` 到 `/tmp/<TAG>_dmesg.txt` 再 `cat` 回串口（**115200 8N1 约 11.5 KB/s，p140 dmesg 115,604 B 需 ~10–15 s**）→ final-state（RC、`/proc/interrupts`、uptime）。
6. 等抓包脚本收尾（`CAP_WAIT=80`）→ 把 `/mnt/c/temp/m7-arp/<TAG>cap-*-report.txt`、`.utf8.txt`/`.etl` 复制到 `port/owrt-test/logs/<TAG>-cap-*`；串口关键计数打印（`stage3 complete / RX# / earlytrace / P140 / P139 / tx_test / bbh_tx / COPYSTATE / LPORT bring-up done`）。

#### 6B M8 三类测试的建议起点（参数基于 p140 已验证集合，须按实测微调）

> 所有测试每次**全新 HA 冷启**（stage3 不可重入；`rmmod xrdp_m3_probe` 也不可替代冷启）。
> p140 完整参数（P1..P5）原文见 `logs/p140-summary.txt` 与 `port/owrt-test/p140_run.py`；关键项：
> `stage=3 enable_writes=1 lport_ports=0xf rx_budget=16 dump_limit=32 max_pkts=64 diag=1 recycle_rings=1`
> `feed_entries=16384 ring34=1 clk_gate_off=1 ic_timeout_us=500 ic_max_pkt=32 diag_ms=2000 tx_port=1 tx_test=8 tx_delay_ms=10000 tx_auto_reply=1`
> `src_mac=20:78:52:c9:7d:3c board_ip=192.168.1.77 host_ip=192.168.1.100 early_trace=1 early_trace_mode=1 early_trace_task=13 early_trace_wakeup_log=1 early_trace_wrap=1`
> `tcam_trap=2 tcam_post_lport=1 context_cfg=1 def_flow=1 def_flow_action=2 link_cfg=0 phy_init=0 phy_poll=0`
> 注：`enable_writes=1` 是 xrdp 硬件寄存器写使能，不是 eMMC 写入。

> **2026-12-30 现状补充（p180d/p182）**：① p182（WF2 Phase2）由 p181+W2 模板+`wifi-autostart.sh` 打包；冷启日志显示 `wifi-autostart` 在 uptime 23.81/30.92/38.00s 起 wl0(ch36)/wl2(ch6)/wl1(ch149 `hostapd-5g-ch149-ht20.conf`)，但 `br-lan` 尚未创建，日志 `bridge br-lan not found; skip addif`；要数据面须手工 `brctl addbr br-lan; ip addr add 192.168.1.77/24 dev br-lan; brctl addif br-lan m3lan1; brctl addif br-lan wl0` 等（见 `logs/p182-xrdp-setup.txt`、`p182-board-state.txt`）。② 现行 xrdp 参数（p180d/p182）已非 p140 起点：`stage=3 lport_ports=0x2 rx_budget=256 feed_entries=2048 diag=0 max_pkts=0 dump_limit=0 netdev_mode=1 nd_lport_mask=0x2 tx_port=1`，详见 `logs/p182-xrdp-setup.txt` / `p180d-e4-run.py`。③ **P1 风险**：wl2 入桥且 AP-ENABLED 时执行 `start-wifi.sh -i wl2 -b br-lan stop` 触发 `br_get_link_af_size_filtered` 内核 panic（`logs/p180d-wf1-panic-2084.txt`）；自动脚本/手工测试勿在 wl2 上做桥内 stop，若需切换用 HA 冷启或先在测试方案中评审。

1. **ring34=0（默认旧 ring0/q256 路径）**
   - 目的：p140 修复（UBUS 恢复）后复测 `ring34=0`，确认走 ring0 时 q268/q256 是否正常、IRQ 36(rx0) 是否计数、是否出现旧 hang 或丢包。
   - 起点：同 p140 参数，仅设 `ring34=0`；`tx_test=0` 先看 RX/t13 是否恢复（或与 p140 一致的 `tx_test=8 tx_auto_reply=1`）。期望日志：`ring34=0` 时不再建 ring3/4 特殊路径/或按当前代码创建 ring0 + ring3/4 仍建；用 `p139_dump`/`COPYSTATE` 对 IRQ 36/39/40 与 q268/q256 pdfifo 判读。
   - 风险：`ring34=0` 下若 RQ0..3 窗口仍有问题需继续查 `bcm_ubus_config()` 覆盖范围；若 packet 走 ring0 时 t13 仍 hang，收集 early trace 与 `q268` 计数后断电，不改 eMMC。
2. **SA 学习 / 稳态转发**
   - 现状：p140 仅证明 64 包/12 帧，无 SA 自动学习证据（ARL 表为软件写入）；需更长、双向、混合（ARP/ICMP/TCP/UDP、单播/组播、未知 DA/广播）流量。
   - 起点：p140 参数 + `tx_test=0` 或加大 `tx_test`（视 runner 支持），`tx_auto_reply=1`；主机侧 `p134_arp.ps1` 延长 HOLD 并提高 ARP/ICMP 次数（或用独立抓包/发包脚本，**同一时刻只一个主机抓包**）；观察 `COPYSTATE`（`RNR_QUANT`、`copy_pd`、`DQM pushed/popped/queued`、`VIQ28 credit`）、`rnr_trace_early_dump`、`p139_dump` 以及 `/proc/interrupts`（36/39/40/52/53/54）与 `tx_test` 统计。注意 `tcam_trap`/`def_flow`/`ing_filter_mask` 变体（见 `M3-DESIGN.md` 相关章节），避免一次改多个变量。
   - 判据：DQM pushed≈popped、q268 pdfifo 清空（`wr=rd`）、主机 pktmon 看到对应 ARP/ICMP/TCP 回复；SA 学习需 TCAM/ARL/counter 读值与发包序列对应，**不得仅凭 2 帧回复推断“已学习”**。
3. **feed/recycle 压测（ring16/17/18，IRQ 52/53/54）**
   - 现状：p140 中 feed16/rec17/rec18 IRQ 计数均 0（64 包/12 帧未达回收/重填水位）；kthread 绑定/水位/公平性未验。
   - 起点：`recycle_rings=1 feed_entries=16384 ring34=1 clk_gate_off=1 ic_timeout_us=500 ic_max_pkt=32`；加大流量（持续 ARP/ICMP/TCP/UDP 或 `tx_test` 多次/大包），长时间 HOLD（分钟级），监控串口 `feed16/rec17/rec18` IRQ、`ring17/18 freed`、ring16 水位、`DQM`、`VIQ28 credit`、内存与是否 panic；同时保留 early trace（注意 `early_trace_wrap=1` 与 128 槽长度，避免溢出丢证据）。
   - 安全：压测期间若看到 q268 冻结/持续增长或 IRQ 风暴，立即停止抓包并按 §6 收尾；**不 rmmod xrdp_m3_probe、不 rmmod 内核禁列模块**；若需结束只能 HA 断电。
   - 注意：长时间测试会大幅增加 `serial.log` 体积与 dmesg cat 时间；把 `dump_limit/max_pkts/diag_ms` 调到够用即可，避免 115200 串口成为瓶颈。

#### 6C 抓包脚本注意

- `p134_arp.ps1` 位于 `C:\temp\m7-arp\`（源 `port/owrt-test/p134_arp.ps1`）；修改 Windows 侧脚本需同步回源或记录差异。抓包用 `pktmon`（文件名含 `.etl`、`-report.txt`、`-utf8.txt`）。
- runner 依赖 `C:\temp\m7-arp\<TAG>cap.go` 触发发包、`<TAG>cap.ready` 同步；若上次异常退出残留 go/ready 文件会误触发，**运行前检查/清理本 TAG 的 `cap.*`（仅限自己 TAG；不要删别人的）**。
- 若 runner 的 PowerShell 抓包启动失败：`p140_run` 会打印 `pktmon ready=False`；先看 `logs/<TAG>-capture-console.txt` 与 `/mnt/c/temp/m7-arp/`，不要在板子仍 insmod 后重复无抓包跑（浪费一次启动，但仍零 eMMC 写入）。

### Phase 7 采证与 quiet 收尾

`p140_run.py` 已自动完成 quiet 与 dmesg/sysfs dump；手工兜底时在板端串口 shell 执行：

```sh
# 仅在 shell 确实无大输出时；先 quiet 清屏
echo N; echo 1 4 1 7
# 关键证据（p140 用法）
echo 1 > /sys/module/xrdp_m3_probe/parameters/p139_dump   # 等待约 2 s
echo 1 > /sys/module/xrdp_m3_probe/parameters/rnr_trace_early_dump
dmesg -c > /tmp/<TAG>_dmesg.txt
cat /tmp/<TAG>_dmesg.txt                                     # 串口切片回收（<TAG>DM_BEGIN/END）
cat /proc/interrupts | grep -E 'xrdp_m3|rx3|rx4|rx0|feed16|rec17|rec18|36:|39:|40:'
cat /proc/uptime; echo RC=$?
```

- **不要** `dmesg -c` 后不落盘就断电；不要把大文件经串口无限 `cat`（注意超时）；采集完做一次 **postcheck**（如 `p140-postcheck.txt` / `p141-postcheck.txt` 样式的只读命令：`RC`、`ignore_loglevel`、`printk`、`uptime`、`lsmod | grep xrdp\|bcm_\|bdmf`、`/proc/interrupts` 相关行）并保存到 `logs/<TAG>-postcheck.txt`。
- p141 经验：postcheck 在测试后约 6 分钟内仍可做；板子保持 quiet root 在线、无 rmmod。runner 结束默认 `printk 1 4 1 7`、`ignore_loglevel=N`；`tx_auto_reply`/`tx_test` 等行为结束不影响继续只读采集。

### Phase 8 HA 断电并确认状态（约 5–10 s）

```bash
python3 /home/enthlinn/bgw-cfe/work/immortalwrt-port/hap.py off
sleep 2
python3 /home/enthlinn/bgw-cfe/work/immortalwrt-port/hap.py status
# 期望：entity ... = off；metering W=0 mA=0；对应有线口（当前 if20，切 LAN1 后为 if12）随后 Disconnected（读 Windows Get-NetAdapter）
```

- **2026-12-30 注**：11:10 只读实测 HA 仍为 `on/W=10–13`（p182 测试收尾中），H1 未执行断电；下一位执行者完成交接前应按本节确认 off，并核对对应接口状态。若正在构建 p183/上板，不要抢断。
- 是否每轮必断电：**建议每轮证据落盘 + postcheck 后断电**，保持“上电即干净冷启”，避免长时间空转/被后来的执行者误判在线；且断电 6–60 s 可稳定复位。不得用 toggle/组操作；若 HA status 与预期不符（如 already on/灰状态），**停手报告**，不要反复点开关。
- 若 M8 需要连续多次测试：每次从 Phase 4 重新 HA 冷启（不要热复位/不要 `reset` 代替冷启；CFE 脏时只能 HA 断电）。断电间隔保持 ≥6 s（推荐 12 s）。

---

## 3. 常见失败速查表（上板/串口/TFTP/HA）

| 现象/日志 | 原因 | 处置 |
|---|---|---|
| `Find-NetRoute 192.168.1.254` 返回 if18 / SSH 到 4.19.183、uptime 6 天 | if20 无链路或 /24 路由 metric 让 if18 抢占；另有设备占 .254 | **停止**；确认 if20 Up 与邻居 MAC；不操作错设备。恢复 if20 后仍错 → 需执行者/用户决定临时禁用 if18 或绑定源地址（不自动动手） |
| `board.sh ping` 显示 reachable 但板子其实关机 | 同上报到 if18；`board.sh` 不校验 MAC/uname | 只用 §1.2 校验 + `uname -r=6.18.69` 判断；不要用 ping 作为在线判据 |
| CFE 里 `ldt`/`r` 超时或 `CFE error -21`；`Dropped packets from Invalid port 0` | 忘 `set_port 1`（CFE 默认 active=port0，收发 0）；或 TFTP 服务未绑 0.0.0.0:69 / 网线不在 port0 / if20 无链路 / 文件名不符 | 顺序必须 `set_port 1` → `ldt` → `r`；查 `Get-NetUDPEndpoint -LocalPort 69` 与 `tftpd.log`、`ls /mnt/c/tftproot`；确认板口接 port0（if20）。重试前先 `set_port 1`，不要乱敲 `net_stats`/不改动串口 relay |
| `CFE error -21` 反复重试后仍失败 | TFTP 端口被另一服务占/绑定过期、Windows 防火墙、NAME 大小写不符、CFE 网口脏（敲过 `phy`/`lport_*`） | 停止发命令；检查 tftpd 日志（missing RRQ/blocked）；若此前敲过 `phy`/`lport_*` → HA 断电 12 s 冷启（热重启无效）；重新核对 §1.2 路由 |
| 上电后抓不到 `CFE>` | CR 灌得太早/太晚（窗口约上电后 15–45 s）；relay 未运行/`serial.in` 未生效；reset 后直接进了 eMMC 系统 | 查 relay PID 30652 与 `serial.log` mtime 是否在增长；不要直接开 COM9；HA off 12 s → on 重试；`serial.log` 有时用分块/单字节写入（`send_chunked` 48 B）；若见 `*** Press any key to stop auto run ***` 需更快灌 CR |
| `serial.log` 不更新、`serial.in` 堆积 | relay 进程挂了/COM9 被别的程序占用（如手工开串口） | 只读查进程与 COM9 占用；**不要** kill 别人/重启 relay，报执行者/用户；不要尝试自己打开 COM9 |
| 串口字符丢失/乱码/命令没执行 | 写入过快未分块（>48 B）、CR 时机不对、板子输出过多抢占串口 | 用 48 B 分块 + 等 `serial.in` 被删（≤1 s）+0.1 s；先 quiet（`echo N`/`echo 1 4 1 7`）；避免同时跑两个 runner |
| 板端 hang：DQM `pushed >> popped` 冻结、q268 `pdfifo wr!=rd`、无 RX#/auto-reply | 旧 hang（p134–p138）：未恢复 RQ0..3 UBUS 窗口；`skip_ubus_reconfig=1` 会精确复现；p141 已 A/B 证明 | 收集 `p139_dump`/COPYSTATE/early-trace 后 HA 断电；确保下次用默认 `skip_ubus_reconfig=0`（p140 修复） |
| `rnr1 wake=3 pc=0x10c8->0x18f4` / 停 `0x18f4` | 旧 hang 时 t13 卡在 RNR1 轮询路径（p128 观测） | 属旧 hang 症状，不是新独立故障；统计证据、HA 断电，勿改用 eMMC/恢复脚本写 `/data` |
| `Kernel panic` / `booted False panic True` | 镜像/DTB/内核配置不匹配、ko vermagic/符号不对（在 insmod 前 panic 则多为内核/DTB；insmod 后 panic 多为模块内存写坏/寄存器） | `panic=10` 会自动重启并可能落回 eMMC 系统（零写入）；HA 断电 12 s → on，重抓 CFE；回退上一已知可用 `k618p140.{elf,dtb}`；检查 `vermagic`/`nm -u`/构建日志 |
| `modpost unresolved` 或 `Unknown symbol` 在板端 | 依赖 ko（`bcm_lport_phys` 等）未先加载或符号版本/内核不匹配 | 先 `insmod bcm_lport_phys.ko`（runner 有 preload）；确认 ELF 内版本与模块一致；不要带病上板 |
| 串口 `dmesg` 采集超时/截断 | 115200 串口速率 ~11.5 KB/s；`dmesg -c` 转储 100 KB+ 需 10–20 s；可能被 `early_trace` 大日志拖慢 | 降低 `dump_limit/max_pkts/diag_ms` 或分批 `cat` 切片；给 runner 足够 `CAP_WAIT/DUMP_WAIT`；不要中途误判 hang |
| 主机抓包无报告/残留 GO 误触发 | `C:\temp\m7-arp\` 残留 `<TAG>cap.go/.ready`；PowerShell 脚本未启动/被杀 | 运行前清理**自己 TAG** 的 cap 文件；查 `logs/<TAG>-capture-console.txt` 与 `m7-arp` 目录；每个 runner 只用一个 TAG |
| `repack_m3.py` 报容量不足 | `capacity=31570436` 固定；p140 仅剩 68,612 B slack | 换更大基座/移除冗余条目/确认 ko 大小；不要 `-f` 盲目覆盖已有 ELF；不要改 ELF 包装结构（入口/布局被 CFE 依赖） |
| 全量构建失败/超时 | `immortalwrt` 全量构建耗时且依赖构建目录状态；`make -n` 会破坏状态；并行构建与内核树/模块树冲突 | 先只走快路径；全量构建参考 `SOURCE-PREP.md` §8.11（`FAKEROOTDONTTRYCHOWN=1 make -j24 V=s`，日志重定向）并记录 rc/warning；不在别人构建时改共享 `build_dir` |
| `/mnt/c` 空间不足（46G 可用） | tftproot 4.29 GB + pXX ELF 每份 43 MB + `.etl`/pktmon utf8 日志 + 串口日志增长 | 跑前 `df -h /mnt/c`；不要删除非自己产生的证据/镜像；归档/清理需用户确认 |
| **2026-12-30 新增**：LAN1(5G) 口接线后无宿主机链路 | 现有 M8 xrdp 仅 `lport_ports=0x2`（port1/LAN4）；LAN1(5G)=lport port4/XFI/BCM54991L（MDIO 0x1e）未打通；若 if12 仅 `.2.104` 或未配 `.1.104` 更无 192.168.1.x 链路 | 先按 §1.0.2/§1.0.3 核对实际接线和接口 IP；不要反复 HA 或盲跑 runner；由 lead 决定切回 LAN4 或走 M9 LAN1 5G bring-up |
| **2026-12-30 新增**：`start-wifi.sh -i wl2 -b br-lan stop` 触发内核 panic | WF1 p180d 实录 `br_get_link_af_size_filtered+0x148` Oops/panic（`p180d-wf1-panic-2084.txt`），板 halted | 不在 wl2 入桥/AP-ENABLED 时执行桥内 stop；需切换用 HA 冷启或先修/绕开；影响自动脚本和 W3/W4 |
| **2026-12-30 新增**：p182 boot 自动 AP 已起但无 LAN 数据面 | `wifi-autostart.sh` 在 `br-lan` 创建前执行，日志 `bridge br-lan not found; skip addif` | 手工建 `br-lan` 并 `brctl addif` m3lan1/wl0/wl2（注意上述 wl2 stop 风险）后再测吞吐；日志见 `p182-board-state.txt`/`p182-xrdp-setup.txt` |
| **2026-12-30 新增**：portproxy 8104 只按源 IP 命中，`0.0.0.0:8104` 缺失；if12 无 `.1.104` | Windows 板端/手机 HTTP 拉流失败但 WSL 8104 在听；或接口切换后源 IP 不匹配 | 核对 `netsh interface portproxy show v4tov4` 与 `Get-NetTCPConnection -LocalPort 8104`；按 lead 口径补/验证 `0.0.0.0:8104→192.168.6.165:8104`；给 if12 配 `192.168.1.104/24` 后再测（需授权） |

---

## 4. 零 eMMC 写入断言与核对方法

**断言**：M8 上板只通过 `HA 冷启 → CFE → set_port 1 → ldt <dtb> → r <elf>` 内存启动，**不**修改 eMMC（bootfs/rootfs/`p14`/`/data`）上的任何字节；不写 `/data`、不 `mount /dev/mmcblk*`、不 `emmcr`（裸敲=直接引导当前提交镜像）、不 `dd`/`mke2fs`/`bgw-wan-mode`/恢复脚本。

**核对方法（逐条留证）**：
1. **命令轨迹**：整个过程只出现 `bgwboot` 之外的 CFE 命令 `set_port 1` / `ldt` / `r`；**不出现** `emmcr`、`nandwrite`、`/data` 写命令。串口日志 `logs/board-<TAG>.log` 为直接证据。
2. **启动日志核对（对照 p140 基线）**：
   - `logs/board-<TAG>.log` 中 `mmcblk` 出现 0 次、`EXT4` 0 次（p140/p141 实测均为 0）；`squashfs` 仅驱动版本行（`squashfs: version 4.0 ...`，非挂载）；有 `!!! Resetting eMMC to idle state NOW 1!!!`（CFE 将 eMMC 置 idle，不是写入）与 `Setting ROOTFS: root=`（initramfs 启动，不指定 root）。
   - 不应出现 `VFS: Mounted root (squashfs filesystem) on device 179:3/179:7`、`EXT4-fs (mmcblk0p14)` 等 eMMC 挂载行；出现任一项 = 异常，立即停止并 HA 断电。
   - 命令：`grep -ac 'mmcblk' logs/board-<TAG>.log`（期望 0）、`grep -ac 'EXT4' ...`（0）。
3. **DTB 核对**：`dtc -I dtb -O dts` 查看 `chosen.bootargs` 不含 `root=/dev/mmcblk*`；只保留 initramfs 启动所需 `console/earlycon/ignore_loglevel/panic/clk_ignore_unused/pd_ignore_unused`。
4. **板端只读核对（shell）**：`cat /proc/mounts | grep -E 'mmcblk|/data'` 应无输出；`cat /proc/cmdline` 无 `root=/dev/mmcblk`；`ls /data` 不写；**禁止**调用 `dumpe2fs` 以外的写工具；不做 `sync`/写文件到非 `/tmp` 的持久路径（initramfs 的 `/tmp`、`/run` 是 RAM；**绝不写 `/data`**）。
5. **操作侧核对**：不对 `port/xrdp` 之外的构建产物/`tftproot` 做删除式修改；不执行技能 `bgw320-board` §6.1 的 `/data` 写恢复命令（那是 eMMC 系统恢复路径，**内存启动不适用且会破坏零写入断言**）；内存启动板子若失联，直接 HA 断电重启进 CFE，不通过 eMMC 修复。
6. **limitation**：无法从宿主侧读取 eMMC 写计数做独立证明；上述为“命令轨迹 + 启动日志 + 挂载状态”三重一致性核对。若未来需要更强证明，可在后续专用任务中比较 eMMC 分区哈希（**本次只读调研未做，且不得在测试中顺手做写操作**）。

---

## 5. 并发执行约束（子代理排队与写域）

1. **唯一执行者锁**：同一时刻只有 1 个执行者拥有“板子 + COM9 relay + TFTP 服务 + HA 唯一实体 + `C:\temp\m7-arp` 抓包 + `serial.log/in`”。共享资源包括：
   - `/mnt/c/temp/serial.log`、`/mnt/c/temp/serial.in`（全局单例）
   - `C:\temp\m7-arp\` 的 go/ready/etl/report（runner 以 TAG 区分，但 PowerShell/pktmon 实例不能并发）
   - TFTP `0.0.0.0:69` 与 `/mnt/c/tftproot`（同一时刻只应一个板子/一次 `r` 加载）
   - HA `switch.giot_cn_1186852363_v8icm_on_p_2_1`（只有唯一实体；绝不批量）
   - 串口 relay PID 30652（不重启、不接管 COM9）
2. **写域建议（Team 任务记录）**：
   - 新增测试脚本/日志：`port/owrt-test/p<NNN>_run.py`、`port/owrt-test/logs/p<NNN>-*`（每个执行者用自己的 `<NNN>`，不复用/不覆盖）
   - 镜像/repack 产物：`port/owrt-test/k618p<NNN>.{elf,dtb}` + `tftproot/k618p<NNN>.*`
   - 模块构建：`port/xrdp/`（`xrdp_m3_probe_main.c`、`m3-build/`、`logs/m3-build.log`）——若多个子代理要改同一源码需先串行/分文件，不并发 `rm -rf m3-build/*` 或 `modules.order` 移动
   - 共享构建目录 `immortalwrt/`：全量构建是重量级共享写域，同一时刻仅 1 人且需先声明
   - 文档：`docs/plans/M8-*.md` 按文件名隔离（本文件 `M8-harness.md` 为独占写域）
3. **等待/交接**：执行者在 Phase 0 记录当前串口/HA/路由/TFTP 状态；结束后完成 Phase 8（HA off）+ 证据落盘 + sha256 清单，再释放锁；若中途失败，保留现状与 `serial.log`/`tftpd.log` 并报告，不擅自清理别人的文件/进程。
4. **只读探测也尽量避让**：不要在上板/抓包/insmod 进行中并发 `board.sh run` 重命令或写串口（会扰动 BURST/HOLD 时序、抓包窗口与 quiet 判定）。只读 `hap.py status`、`pgrep`、`ls` 安全，但仍不宜频繁刷。

5. **2026-12-30 11:10 现行共享资源/锁（补充）**：
   - 板子当前由 p182（WF2 Phase2）占用/收尾，lead 通报 p183（p171 护栏补测）e4-build 进行中；**不得并发上板或抢串口**。执行前确认 owner 交接并等待 HA/串口空闲。
   - 共享 Windows 侧服务：relay PID 30652（COM9）、TFTP PID 600（`0.0.0.0:69`，另有 UDP69 PID 12280 在 `192.168.6.180` 勿动）、Windows portproxy（8104/8105/5201 等，多次切换接口后易残留/缺项，改前备份 `netsh interface portproxy show all`）。WSL 侧 `tsrv` PID 658996/`upsrv` PID 676038/iperf3 也属共享服务，不重启不 kill。
   - 物理接线/接口（LAN4↔if20 vs LAN1(5G)↔if12）变更期间，所有执行者须以 `Get-NetAdapter`/`Get-NetIPAddress`/`Get-NetNeighbor` 实测为准并在交接中记录；不要把 `.1.100` 与 `.1.104` 混用。
   - `port/owrt-test/logs/` 与 `/mnt/c/tftproot` 的证据/镜像只增不删（除自己 TAG 的临时 cap 文件）；新的 TAG 需查重并登记。

---

## 6. 事故恢复路径

| 阶段/场景 | 恢复步骤 |
|---|---|
| 抓不到 CFE / 误进 eMMC 系统 | `hap.py off` → 等 12 s → `hap.py on` → t=15–45 s 灌 CR（确认 relay 活跃、`serial.log` mtime 更新）；可重复 1–2 次；仍不行则停手报告（不要开 COM9、不要连 if18 设备发命令） |
| CFE 脏（曾误敲 `phy`/`lport_*`，端口丢失/重启后网络异常） | 必须 HA 断电 12 s 冷启；**不要**热重启/`reset` 代替；不写 eMMC |
| TFTP -21 / 加载失败但板子仍在 CFE | 保持在 CFE（零损伤）：核对 `set_port 1`、if20、TFTP 绑定/文件；重发 `ldt`/`r`；多次失败 → HA 断电冷启 |
| 加载后 `Kernel panic`（`panic=10` 重启） | 板子自动重启可能落回 eMMC 系统（零写入，但会丢测试现场）；此时 HA 断电 12 s → on，重抓 CFE；回退上一已知可用 `k618p140.elf`；检查本次新 ko/构建日志；不要用 eMMC 修复 |
| 板子 hang 但串口有输出 | 先按 runner 采证（`dmesg -c` 已清则 `cat /tmp/...`、写 sysfs dump、early trace、interrupts）→ 没救或需结束测试则 HA 断电；**不 rmmod** 任何禁列模块；不改用 `/data` 修复脚本 |
| 板子串口无输出且网络不通 | 先确认 relay 进程与 HA 状态；不直接开 COM9；HA `off` 10–12 s → `on`；若仍无输出，报告用户/执行者（可能硬件/供电/串口 relay 故障） |
| 网络断但板端 shell 在（RAM 启动场景） | 优先只读采证并 HA 断电；**不要**按 eMMC 系统恢复手册写 `/data/ae-tools` 或 `echo gbe > /data/bgw-wan-mode`（内存启动下无必要且违背零 eMMC 写入）；更不要批量重启/动 if18 设备 |
| 错连/误操作 if18 设备风险 | 立即停止任何板端脚本；只做只读检查；不向 192.168.1.254 发写命令、不重启 HA 去“碰运气”；报告用户/执行者并等待明确指示 |
| 串口 relay 被别人抢占/挂掉 | 不杀进程、不重启、不自己开 COM9；记录 PID/状态并报告，交执行者/用户协调；等待期间不要跑 HA/TFTP 以免留半截状态 |
| 构建失败/磁盘告警 | 不动已有可用镜像与 tftproot 旧文件；清理空间需用户确认；失败日志保存到 `port/owrt-test/logs/<TAG>-build.log`；必要时回退 p140 基座继续上板 |
| **2026-12-30**：网线接到 LAN1(5G) 后板端无宿主机链路/SSH 不可达 | 检查是否仍按 LAN1(5G)=port4（XFI/BCM54991L）而 M8 镜像仅 `lport_ports=0x2`（port1/LAN4）；不要反复 HA/TFTP 或盲改接口；给 if12 配 `192.168.1.104/24` 并核对 route/neighbor/portproxy 后由 lead 决定切回 LAN4 或等 M9 port4 打通 |
| **2026-12-30**：wl2 入桥时 `start-wifi.sh ... stop` 后板 panic/halted | 属已知内核 bridge bug（`p180d-wf1-panic-2084.txt`）；HA `off` 12 s → `on` 冷启，停止在 wl2 上做桥内 stop；检查自动脚本是否触发并报告 |
| **2026-12-30**：p182 自动 AP 已起但客户端无 LAN 数据面 | `wifi-autostart.sh` 早于 br-lan 创建（`bridge br-lan not found; skip addif`）；手工 `brctl addbr br-lan`/配 `.77`/`addif m3lan1 wl0` 后再测；勿随意 addif/stop wl2（见上条 panic） |

---

## 7. 产物与证据归档规范

### 7.1 输入/产物（每轮 `<TAG>=p<NNN>`，全部记录 sha256）

| 类别 | 路径/命名 | 说明 |
|---|---|---|
| 内核模块 | `port/xrdp/xrdp_m3_probe.ko`、`port/xrdp/xrdp_m3_probe_main.c` | 记录 sha256、大小、`modinfo`/`nm -u` 摘要 |
| 构建日志 | `port/xrdp/logs/m3-build.log` | 记录 `BUILD_RC`、`CC` 数、warning/error、modpost unresolved |
| 打包镜像 | `port/owrt-test/k618p<NNN>.elf`、`port/owrt-test/k618p<NNN>.dtb`（+ `tftproot/` 副本） | 记录 sha256、大小；`readelf -h` 核心字段；repack 输出保存 `logs/<TAG>-repack.txt` |
| runner | `port/owrt-test/p<NNN>_run.py`（从 p140/p141 派生） | 记录 sha256；不得覆盖旧 runner |
| 串口/板端 | `logs/board-<TAG>.log`（p125_boot 自动）、`logs/<TAG>-boot-console.txt`（可从 board log 转录）、`logs/<TAG>-insmod-console.txt`、`logs/<TAG>-run-console.txt`、`logs/<TAG>-dmesg.txt`、`logs/<TAG>-final-state.txt`、`logs/<TAG>-postcheck.txt` | 命名沿用 p140/p141 格式；`*_predump.raw`、`<TAG>DM_BEGIN/END` 切片如 runner 产生也保留 |
| 主机抓包 | `logs/<TAG>-cap-pktmon-utf8.txt`、`logs/<TAG>-cap-report.txt`、`logs/<TAG>-cap.etl`、`logs/<TAG>-capture-console.txt` | runner 从 `C:\temp\m7-arp\` 复制；若需原始 `C:\temp\m7-arp\<TAG>cap-*` 另行说明 |
| 摘要/清单 | `logs/<TAG>-summary.txt`、`logs/<TAG>-sha256.txt`（如 p141 风格） | 摘要含：时间、TAG、板端 uptime/boot_id（如有）、镜像/ko/main.c/runner sha256、测试参数、关键证据索引、结论、遗留；sha 清单覆盖全部 `<TAG>-*` 文件及产物（参照 `p141-sha256.txt`） |
| 文档 | `docs/plans/M8-*.md`（专属写域）、`port/xrdp/analysis/...`（如需分析文档，按现有格式） | 本文件为 `docs/plans/M8-harness.md` |

### 7.2 命名与生成

- **2026-12-30 修正**：新 TAG 取现有最大编号 +1 并从 logs/产物/tftproot/docs 四处**先查重**（当前已知最大已落盘 TAG 为 p183；p183 已由 lead 用于 p171 护栏补测并已上板，**不得自行复用/覆盖 p183**；下一可用为 p184，由 lead 裁定）。
  - 查重：`ls -d /home/enthlinn/BGW320/port/owrt-test/logs/p<NNN>-*`、`ls /home/enthlinn/BGW320/port/owrt-test/k618p<NNN>.* /mnt/c/tftproot/k618p<NNN>.*`、`grep -RIl 'p<NNN>' docs/plans port/owrt-test`；任一命中即不可复用，除非 lead 明确批准。
  - 归档：本轮 `p<NNN>-*` 全部文件与 `k618p<NNN>.*`、runner/ko/main.c 的 sha256 写入 `<TAG>-summary.txt` 与 `sha256.txt`；**保留** `p180d/p181/p182/p183` 既有证据；不删除/覆盖他人文件；写清测什么、判据、结果、零 eMMC 断言与遗留。
- 归档时执行（只列命令，不在本调研中运行）：

```bash
cd /home/enthlinn/BGW320/port/owrt-test/logs
sha256sum p<NNN>-* > /tmp/<TAG>-sha256.txt   # 或按 p141 方式显式列全（含 summary 自身后补一行）
# 把产物 sha256 另记入 <TAG>-summary.txt 的 Artifacts 节
```

- 判定摘要必须写清：**本轮测什么参数、预期判据、实际结果、是否零 eMMC 写入、是否满足 M8 目标、遗留/下一步**。禁止只写“跑通了”而不附可复核的日志行号/计数（参考 `p140-summary.txt`、`p141-summary.txt` 的写法：引用精确时间戳、计数器原文、sha256）。

---

## 8. 构建环境/磁盘/工具链风险

1. **`/mnt/c` 仅余 46G（78% 已用）**：tftproot 已 4.29 GB，每份 ELF 43.4 MB；主机抓包 `.etl`/`pktmon-utf8` 与串口日志（p140 console 254 KB、`serial.log` 近 1 MB 且随运行增长）会增长；**全量重建后旧镜像/新日志继续累积**。建议每轮前 `df -h /mnt/c`，清理历史镜像/中间文件需用户确认，避免误删别人证据。WSL `/` 537G 充裕。
2. **固定 repack 容量仅剩 68,612 B（p140 实测）**：`capacity=31,570,436` 由旧基座 ELF 布局决定，`k618p140.elf` 内嵌 cpio 已用 31,501,824。新 ko 增长超过 ~67 KB（未压缩）或新增条目就会拒绝打包。若 M8 需要增大模块/多文件，需用 `--remove-entry` 精简或换更大基座（重走全量构建/ELF 包装），这是**最先会撞到的硬约束**。
3. **`immortalwrt` 全量构建未在本轮验证**：当前产物固定为 2026-12-22 20:23（initramfs 43,421,704 B），之后无全量构建；全量 `make -j24 V=s` 可能耗时较长且受共享 `build_dir` 状态影响，且 `make kernel_oldconfig` 会改写 `target/linux/bcm6858/config-6.18`（需评审 diff）。构建期间切勿与其它代理并发修改 `immortalwrt/` 或 `port/xrdp/modules.order`。历史曾有工具链/缺失 host 包（m4/flex/bison）问题，当前工具链/KDIR 已就绪（已只读确认路径存在），但全量构建本身未在本轮执行。
4. **`port/xrdp/Makefile` 选择逻辑**：`XRDP_BUILD_M3=1` → `xrdp_m3_probe.o`；`XRDP_BUILD_M2` → `xrdp_m2_probe.o`；默认 `xrdp_poc_probe`。**构建 M3 必须显式 `XRDP_BUILD_M3=1`**，否则会编错对象；同时清理 `m3-build/*` 防旧对象混入。`modules.order`（17 B，sha 未变动）必须构建后恢复。
5. **工具链/内核版本对齐**：ko 必须 `vermagic 6.18.69 SMP mod_unload aarch64`，依赖/软依赖 `bcm_lport_phys,bcm_support_probe,bdmf_probe`；符号只允许从 kernel/support/bdmf/lport_phys 解析，禁符号 NONE（M3 冻结规则）。若内核树/配置变化后未同步重编 ko，会导致 `Unknown symbol` 或 insmod 失败（而非 eMMC 风险）。
6. **串口/取证链路脆弱点**：115200 串口需 48 B 分块写入且不能并发；`pktmon`/PowerShell 抓包依赖 Windows 侧环境；TFTP 43 MB 传输曾有 `stale ACK` 重传；任一环节慢都会拉长总耗时。证据文件会大量占用 `/mnt/c` 与 `/home/enthlinn/BGW320/port/owrt-test/logs`。
7. **共享环境/其它代理**：`docs/plans` 已有兄弟 M8 文档；Windows 上还有第二个 `192.168.6.180:69` UDP 服务与 if18 的 `192.168.1.254` 设备（可能是另一测试台/板），必须避免波及。主机 load ~2–3，构建/抓包并发会互相干扰。
8. **现有 `module.order`/构建产物时间差**：`port/xrdp/m3-build/xrdp_m3_probe.ko` 15:26 与 `port/xrdp/xrdp_m3_probe.ko` 15:27 同大小同 sha（`6043cb92…`），源码 `xrdp_m3_probe_main.c` 15:24:59；`k618p140.elf` 15:33（repack 后），说明当前树处于 p140 冻结/可复现状态；M8 改代码后这份基线仍应保留可回退。
9. **2026-12-30 磁盘更新**：`/mnt/c` 可用降至 **34G（84% 已用，200G 总）**；`/` 可用 517G（46%）。tftproot 已含 p180/p180d/p182 等 ELF（每份约 43.4 MB），`logs` 目录约 247 MB；跑前检查并避免新抓包/日志写满 C 盘，清理需用户确认。
10. **2026-12-30 现行构建/打包链已变化**：p182 基座为 `k618p181.elf`（非 p140），基座 capacity/slack 随之变化（见 `p182-repack.txt`）；p180d/p182 的内嵌 initramfs 已含 `dhd.ko`/`wifi-autostart.sh`/W2 模板；只改 xrdp 参数时走 `p180d-wf1-run.py` 类 runner 而不必重打包；新 W3/W4/E4 镜像需按 `M8-wifi-boot.md`/`M8-e4-image.md` 检查条目完整性。
11. **2026-12-30 环境一致性风险**：`if12`/`if20` 与 `192.168.1.104`/`.100` 正处切换窗口，`netsh portproxy` 未见 `0.0.0.0:8104`；若切换后未同步 runner `host_ip`/端口代理/防火墙，会出现“板子启动成功但 HTTP/测速不通”的假故障。每次先做 §1.0.2/§1.0.5 只读核对。

---

## 9. 开放问题（需执行者/用户确认）

1. **if18 的 `192.168.1.254` 设备是什么、是否长期在线**？若长期在线，M8 期间必须确保 Windows 选路/邻居不会串台；可能需要临时禁用 if18 或绑定源 IP（涉及网络配置变更，需用户授权/执行者决定，本手册不做）。
2. **M8 是否有新代码改动**（ring34=0 修复、SA/flow、feed/recycle 调参）？若有，先确认改动的源码与预期行为，再决定快路径（ko+repack）或慢路径（全量构建）。本手册只描述流程，不替 M8 业务做设计。
3. **每轮结束后板子是否保持断电**？本手册默认“证据落盘 + postcheck 后 HA off”，与当前 off 状态一致；若执行者希望保持在线做只读补充，需在交接中明确，避免下一位误判。
4. **全量构建耗时/是否触及内核配置**：若 M8 不需要改内核/包/基础文件，建议坚持快路径，避开全量 `immortalwrt make` 与 repack 容量/磁盘风险；若需要，请预留构建窗口并在独占锁下执行。
5. **p141 之后的断电是谁操作的**：未确认（仅观测到 16:06 后无串口输出、17:20 HA off）；若期间还有未落盘的板端状态/日志，执行者需先确认再冷启。

**2026-12-30 11:10 新增开放问题（需 lead/执行者确认）**：
6. **网线究竟何时完成 LAN4→LAN1(5G) 切换、`if12` 是否已配 `192.168.1.104/24`？** 11:10–11:11 只读采样仍为 `if20 Up/192.168.1.100` + `if12 Disconnected/192.168.2.104`；若已切换，现有 xrdp 镜像在 LAN1(5G) 无宿主机链路，后续测试是否改用 LAN4 或先做 M9 port4/XFI bring-up？请明确。
7. **`0.0.0.0:8104→192.168.6.165:8104` 是否必须？** 实测只有逐源 IP 8104 转发（含 `.1.104`/`.1.100`/`.2.104`/`.2.106` 等）；是否补加 `0.0.0.0:8104` 及放行防火墙，需授权（H1 未改网络配置）。
8. **p183（p171 护栏补测）e4-build 的 owner/进度/产物时间表？** 11:11 logs/ELF/进程均无；TAG p183 是否仍占用、下一新 TAG 是用 p183 还是 p184，需 lead 明确。
9. **p182 是否已正式结束并断电？** 11:10 串口仍活跃、HA on/W=10–13；`p182-final-state.txt` 只表明板端采样，未代表已收尾。谁负责 p182 收尾、何时 HA off/释放板锁？
10. **p180d/p182 与 p183 的启动参数/DTB 版本差异**：p180d/p182 DTB 均为 7661 B；p183 若用 p171 ELF + 独立 DTB，需在交接里写明 `set_port`/lport 配置与回退镜像，避免套用 p182。
11. **`work/harness/` 缺失**：后续是否需要在仓库内固化脚本快照（只读复制/文档引用），还是继续使用 `/home/enthlinn/bgw-cfe/work/winbridge` 与 `port/owrt-test`？H1 未创建/修改任何脚本。

---

## 附录 A：本次可复用的关键文件与实测 sha256（2026-12-26 17:22，历史初版；2026-12-30 现行产物/TAG 见 §1.0.6）

| 文件 | 大小 | sha256 |
|---|---|---|
| `port/owrt-test/k618p140.elf`（= `/mnt/c/tftproot/k618p140.elf`） | 43,425,800 | `e7ff4c9101fbfb59fd3f7bf6bdac484f9e69b9b3f8fef0ceb15eb2ca98be16d2` |
| `port/owrt-test/k618p140.dtb`（= `/mnt/c/tftproot/k618p140.dtb`） | 7,665 | `621fdcc94c82684f4c4a5bf59a97e72b30a73cd6d732ca8e8219a3e54f63cf15` |
| `port/owrt-test/p140_run.py` | 11,530 | `63e3a37998c0341b3059868a42854fc1269225682122510c708a56f0d7dc9127` |
| `port/owrt-test/p141_run.py` | 9,559 | `0ea05dbe061b2b029b295e2f188967968337b8f1b605d76240035849ebc95b84` |
| `port/owrt-test/p125_boot.py` | — | `6b300dbb32d8d449adb8ae1df2c45eebf1310ab932d1e218fe4a0fc181f088b9` |
| `port/owrt-test/repack_m3.py` | 20,310 | `793de858f94d608a2d6e39e7d93beee241e8b0928e5492aaf73e265d810d5136` |
| `port/owrt-test/mkelf.py` | 1,024 | `33ffdd45e29d033bcfc8f24052acb5b1ffaabc73a8e3560665bde08677de523e` |
| `port/owrt-test/p134_arp.ps1` | — | `3fe96fc4c320e99c21f3930d51fb1fe69dcbbdd27fa92d606a4549b22b221b7c` |
| `port/xrdp/xrdp_m3_probe.ko` | 6,422,800 | `6043cb92a2bbbab20e9051be8dfa23c9afb09427472f02154f884fd788688395` |
| `port/xrdp/xrdp_m3_probe_main.c` | 333,677 | `8c2374632ad8f3dc2e670a46c1395fc5346b8f0def47db9b24176c117e35059e` |
| `port/owrt-test/k618p138.elf`（repack 基座） | 43,425,800 | `3456406929a8a3a5f5d98cc8cb9e5c96bf756905d0a09d4bb4d1c63a91865368` |
| ImmortalWrt initramfs-kernel.bin（当前最新构建） | 43,421,704 | 见 `immortalwrt/bin/targets/bcm6858/generic/sha256sums`（`d12f366a…`） |
| `port/owrt-test/logs/p141-summary.txt` | 7,093 | `e9c130504c6bdc97e0fea7dc5f794cefff87b074ea18087e3cff0a8e7df1cd0b` |

## 附录 B：p140 已验证参数（历史基线；原文见 `logs/p140-summary.txt`；2026-12-30 现行 p180d/p182 参数见 `logs/p182-xrdp-setup.txt`、`p180d-e4-run.py`）

```
P1='stage=3 enable_writes=1 lport_ports=0xf rx_budget=16 dump_limit=32 max_pkts=64 diag=1 recycle_rings=1'
P2='feed_entries=16384 ring34=1 clk_gate_off=1 ic_timeout_us=500 ic_max_pkt=32 diag_ms=2000 tx_port=1 tx_test=8 tx_delay_ms=10000 tx_auto_reply=1'
P3='src_mac=20:78:52:c9:7d:3c board_ip=192.168.1.77 host_ip=192.168.1.100 early_trace=1 early_trace_mode=1 early_trace_task=13 early_trace_wakeup_log=1 early_trace_wrap=1'
P4='tcam_trap=2 tcam_post_lport=1 context_cfg=1 def_flow=1 def_flow_action=2'
P5='link_cfg=0 phy_init=0 phy_poll=0'
```

- p141 对照仅在 P4 追加 `early_trace=1 early_trace_wrap=1 skip_ubus_reconfig=1`（其 P1..P4 另有 `dump_limit=16 max_pkts=32 tx_test=0 tx_auto_reply=0 tcam_trap=0` 差异，见 `logs/p141-summary.txt`）。
- M8 测试新参数请记录在对应 `p<NNN>-summary.txt`；若新增模块 param，先确认 `modinfo`/sysfs 参数名与默认值，避免写错参数被忽略而不自知。
