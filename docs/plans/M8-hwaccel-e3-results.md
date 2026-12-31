# M8 hwaccel E3 板测结果：p202 静态 ARL 跨 vport 硬件 FWD 验证（含 p202f ffc=1）

日期：2026-12-31 09:54–10:25（Asia/Shanghai）  
执行：board-b1（唯一板锁）；Timeline tree-0e595e7135bff284 / task=hwaccel-e3（lead 任务 m04126）  
范围：只做测试镜像重打包（overlay 仅改 `etc/modules.d/60-xrdp-m3`，驱动 `.ko` 与 p201 逐字节一致）、冷启、板端/Windows 测试、日志归档；未改源码、未重建驱动、未 rmmod、未写 eMMC、未碰 if18。每轮结束 HA off。

## 0. 结论摘要

- **E3 主结论：跨 vport 硬件 ARL FWD 未成立（证伪）**。4 条静态 ARL 均成功写入并读回一致（`da_fwd=1, da_no_fwd=0`，vport=2/0/1/5）；但所有跨 vport 单播测试中，目标网卡 **pktmon 实收 0 帧**，而入口板端 netdev `rx_packets` 增量与测试帧数相当（帧被 trap 到 CPU 并交给 Linux netdev），对端 ping 0/5 或 5/5 loss。
  - A（LAN4/if20 vport2 → SFP/if27 vport0）：目标 if27 0；板 `m3lan1 rx +5`（测试 5 帧）而 `m3sfp0 tx 不变`。
  - B（SFP/if27 vport0 → LAN4/if20 vport2）：目标 if20 0（pktmon 已用 D1 验证有效）；板 `m3sfp0 rx +5`、`m3lan1 rx +0`。
  - C（if14 vport1 ↔ if20 vport2）：if20 目标 0；if14 目标 0（pktmon 已用 D2 验证有效）；入口 netdev rx 有增长/帧被 CPU 收下。
  - D 基线（if20/if14/if12 各自 ping 板 br-lan .77）：5/5、5/5、3/5（if12 前 2 帧 ARP 掉包后 3/5），pktmon 均能看到请求/回复，证明确实是“目标未收到跨 vport 转发帧”，不是 pktmon 无捕获能力。
- **根因判断（只读分析，未改源码）**：ARL 表现（写入/读回/`da_fwd=1`）与 p188d2 同 vport 项一致；跨 vport 失败点不在 ARL 表写入，而在 M8 尚未配置 stock 的 egress 转发矩阵/端口隔离（recon 文档 §3.3 前提 d：`bridge_set_fw_elig_to_rdd` → 闭源 `rdd_forwarding_matrix_cfg`；M8 目前 `port_isolation_map_*=0` 且未调用该路径）。也可能存在其他 bridge/vport 跨口隔离约束；需下一阶段在源码/微码侧确认并设计试验（不在本轮范围）。
- **E1 可选 ffc=1（p202f）通过**：`ffc` 参数为 Y，dmesg 对 core4..15 共 12 个核 `SYS_CONF@...+0x1b68 byte4 0x0→0x80 (rb=0x80)`；冷启 OK、`uname 6.18.69`、stage3/netdev ready、ARL 4 条 rc=0、host ping .77 5/5、0 Oops/BUG/panic/Call Trace；postcheck IRQ36=1010，其余中断未出现；HA off `V=232 W=0 mA=0`。
- **异常/注意**：
  - p202 冷启后 `m3sfp0` 初始为 `<BROADCAST,MULTICAST>` state DOWN，需要手动 `ip link set m3sfp0 up` 才 `UP,LOWER_UP`；p202 ELF 内驱动版本串仍是 `m3-2026-12-31-p199 loaded`（p201 ko 的 `XRD_M3_VERSION` 未变），不是 `p202 loaded`；`diag=0` 下 boot 不打印 `DIAG ARL` 表，仅 `ARL add` 读回行（这是 p188d2 同 vport 结论的不足：该表并非跨 vport FWD 证据）。
  - p202 的 `diag_dump` 写入后输出了 P138/P139/UBUS/QM/DQM/PSRAM 等 322 行 dump，但 `dmesg | grep 'DIAG ARL['` 为 0（`diag_dump` 不触发 ARL 表 dump；需 `diag_all` 才能打印，而 p202 是 `diag=0`）。
  - dmesg 扫描 `Oops|BUG:|kernel panic|Call Trace` 为 0；`WARNING:` 有 6 条（`dev_addr_check`、`wl_cfg80211_event`、`wl_inform_single_bss`、`wl_set_wsec_info` 等 WiFi/dhd 启动既有告警），p202f 相同，6 条均非 xrdp_m3 触发。
  - p202 HA off 后 12 s 读数为 `V=233 W=12 mA=51`（entity off、siblings off、board ping FAIL）——HA metering 滞后/异常；p202f off 后为 `V=232 W=0 mA=0`。
  - Windows 测试后已清理：临时 10.99.99.0/32 路由与临时永久邻居全部删除、`pktmon filter remove` 后 filter 列表为空；if12 `192.168.1.104/24` Manual、if14 DHCP（lease `192.168.1.171/24`）、if20 `192.168.1.100/24`+`192.168.2.106/24` Manual、if27 `192.168.1.101/24` Manual 均保持；板已 HA off，适配器 Disconnected。

## 1. 镜像与构建

| 项 | 值 |
|---|---|
| 基础 p201 ELF | `port/owrt-test/k618p201.elf` md5 `ea28348c57aeaea9a894715b2dc862be`，sha256 `b9d32506415ddea8d1130684c825eb8176707680d218ec96f1c93e6de1ff10d3` |
| 基础 p201 DTB | `port/owrt-test/k618p201.dtb` md5 `3e9ecab17c3cfdecfec12f151f0342bc`，sha256 `910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5` |
| p202 ELF | `port/owrt-test/k618p202.elf`（tftproot 同）md5 `4507e964b028b1691a3037903dcaa3b5`，sha256 `1a7f8d7eb859c79de49121f24e6e29dc08f575682102ae777048992598a03e94`，43,425,800 B |
| p202 DTB | md5 `3e9ecab17c3cfdecfec12f151f0342bc`（与 p201 同） |
| p202f ELF | `port/owrt-test/k618p202f.elf`（tftproot 同）md5 `94503798028114c369bc858b159d0c6f`，sha256 `353200ecee8e341b15567e4e21f30fb8228613467086adb916eaec908db4078e`，43,425,800 B |
| p202f DTB | md5 `3e9ecab17c3cfdecfec12f151f0342bc` |
| 构建脚本 | `port/owrt-test/p202_build.py`（p202）、`p202f_build.py`（p202 + `ffc=1` 可选 E1） |

- 构建只替换 `etc/modules.d/60-xrdp-m3`，`p202_build.py` 校验 `driver modules: byte-identical to k618p201.elf`、`p201 base unchanged`；`entries=801 real=800 padded=28824576 slack=2745860`。
- p202 overlay 参数行：

```
xrdp_m3_probe stage=3 enable_writes=1 lport_ports=0x13 nd_lport_mask=0x13 phy_init=1 phy_poll=60 phy_poll_interval_ms=100 phy_wait_ms=30000 link_cfg=1 netdev_mode=1 diag=0 pon_mode=ae10 pon_laser=1 sfp_dp=1 sfp_dp_mask=0xf sfp_rx_path=0 sfp_tx_path=1 sfp_us_queue=-1 sfp_fix_mask=0x3f sfp_dp_diag=1 arl_add_extra=00:e0:1a:5c:24:a6:0:2:0:0;00:16:31:f0:79:8d:0:0:0:0;00:e0:4c:68:0d:d4:0:1:0:0;00:e0:4c:68:00:20:0:5:0:0
```

- p202f 在同一行尾部追加 `ffc=1`。测试期间未修改任何源码；`p202_build.py`/`p202f_build.py` 为新增测试 harness 脚本。

## 2. 冷启与静态 ARL

- 冷启：`IFINDEX=20 SET_PORT=1 TAG=p202 timeout 320 python3 port/owrt-test/p125_boot.py`。CFE：Port0/Port1 均 Link Up 1Gbps，`set_port 1` → `ldt 192.168.1.100:k618p202.dtb`（Finished 7661 B）→ `r 192.168.1.100:k618p202.elf`；`booted True panic False saved 30296`，串口日志 `logs/board-p202.log`。
- 串口 `uname -r=6.18.69`，cmdline `root= rootwait console=ttyS0,115200 earlycon loglevel=4 panic=10 clk_ignore_unused pd_ignore_unused`，无 mmcblk 痕迹。
- 启动日志关键行（`logs/p202-dmesg-arl.txt`、`p202-baseline.txt`）：
  - `ARL add` 4 条全部 `rc=0 match=1 rd_ok=1`：

| tag | MAC | vid | vport | sa_act | da_act | idx | ext | 解码 |
|---|---|---|---|---|---|---|---|---|
| static1 | `00:e0:1a:5c:24:a6`（if20） | 0 | 2 | 0(FWD) | 0(FWD) | 696 | `008002` | da_fwd=1, da_no_fwd=0, vport=2 |
| static2 | `00:16:31:f0:79:8d`（if27） | 0 | 0 | 0 | 0 | 236 | `008000` | da_fwd=1, da_no_fwd=0, vport=0 |
| static3 | `00:e0:4c:68:0d:d4`（if14） | 0 | 1 | 0 | 0 | 776 | `008001` | da_fwd=1, da_no_fwd=0, vport=1 |
| static4 | `00:e0:4c:68:00:20`（if12） | 0 | 5 | 0 | 0 | 20 | `008005` | da_fwd=1, da_no_fwd=0, vport=5 |

  - `stage3 complete: RX ready + LPORT bring-up OK`、`netdev: ready mode=1 mask=0x13 ports=3 rx_mode=kthread-netif_rx(0)`；`m3sfp0` 注册后初始为 DOWN，手动 `ip link set m3sfp0 up` 后 `state UP`（rx=4 tx=7 背景流量）。
  - `sfp_ae` bring-up OK（`SERDES_STATUS=0000007d`）；`sfp_dp` `init done ... ready=1 tx_path=1 tx_ready=1 us_q=0`；EPN `ctl0=0x60000173`，`LIF/XIF llid0=0x15555`；flow0→vport0，LAN 5 流→vport1..5；`def_flow action=host(2)`，`vport_cfg[1..5] sa_en=da_en=1 sa_miss=da_miss=1 bridge_method=0`；`bridge hash add vport=1..5 vid=0 ext=000035000000 int=003f00`。
  - `p202` 的 `loaded` 版本串实际为 `m3-2026-12-31-p199 loaded`（p201 驱动编译版本串），不是 `p202 loaded`；`p202f` dmesg 已确认该版本串与 `ffc` 行。
- 板基线（uptime ~1 min，`logs/p202-baseline2.txt`）：`m3lan0 rx=434 tx=689`、`m3lan1 rx=258 tx=505`、`m3lan4 rx=195 tx=521`、`m3sfp0 rx=0 tx=0`（down 时）、`br-lan rx=774`；`m3lan0/1/4` carrier=1。

## 3. E3 测试与结果

测试方法：Windows 侧 `p202_e3_cap.ps1` 在目标 NIC 用 pktmon 抓 ICMP（`pktmon filter add p202icmp -t ICMP`），源 NIC 加临时永久邻居 + 临时 `/32` 路由，`ping -n 5 -w 1000 -S <src_ip> <dst_ip>`；板侧用 `/sys/class/net/*/statistics/rx_packets|tx_packets` 前后对账。

### 3.1 测试 A：LAN4/if20（vport2）→ SFP/if27（vport0）

- 配置：src if20 `192.168.1.100`，dst IP `192.168.1.222`，dst MAC `00:16:31:F0:79:8D`，目标捕获 if27 comp1。
- A1（m3sfp0 尚未 up）：ping 5/5 loss；if27 pktmon `icmp_req=0`；板计数器无测试对应增长（`m3sfp0 rx=0 tx=0`）。
- **A2（`m3sfp0` up 后）**：ping 5 发 0 收；if27 pktmon `icmp_req=0`；板前后（`logs/p202A2-board-before2.txt` → `p202A2-board-after.txt`）：

  | 计数 | before | after | delta |
  |---|---|---|---|
  | m3lan0 rx/tx | 649/1057 | 669/1107 | +20/+50（含背景） |
  | m3lan1 rx/tx | 304/742 | 309/775 | **+5**/ +33 |
  | m3lan4 rx/tx | 206/742 | 206/780 | 0/+38 |
  | m3sfp0 rx/tx | 4/7 | 4/7 | **0**/0 |
  | br-lan rx | 1041 | 1061 | +20 |

- 判读：5 个 ICMP 请求全部进入 vport2 并被 CPU 交付到 Linux netdev（m3lan1 rx +5），没有从端口 SFP 发出（m3sfp0 tx 不变、if27 无帧）。

### 3.2 测试 B：SFP/if27（vport0）→ LAN4/if20（vport2）

- 配置：src if27 `192.168.1.101`，dst IP `10.99.99.223`（if27 `/32` 路由），dst MAC `00:E0:1A:5C:24:A6`，目标捕获 if20 comp747。
- 结果：ping 5/5 loss；if20 pktmon `icmp_req=0`；板前后：`m3sfp0 rx 4→9`（**+5**），`m3sfp0 tx=7→7`，`m3lan1 rx=315→315`（0），`m3lan4 rx=206→206`，`br-lan rx=1095→1122`。日志 `p202B-*`。
- 判读：SFP 入向 5 帧被 CPU 收下（m3sfp0 rx +5），未硬件转发到 if20。

### 3.3 测试 C：if14（vport1）↔ if20（vport2）与 if12（vport5）→ if20

| 子测 | 源 | 目标/捕获 | ping | 板入口 rx 实测（before→after） | 目标 pktmon | 判读 |
|---|---|---|---|---|---|---|
| C1 | if14 `.171` → dst `10.99.99.224` | if20 comp747 | 5 发 0 收 | m3lan0 `759→771`（+12，含背景）；m3lan1 `319→319`（0） | 0 | 目标未收到；入口 trap |
| C2 | if20 `.100` → dst `10.99.99.225` | if14 comp916 | 5 发 0 收 | m3lan0 `771→793`；m3lan1 `319→319`（该次未逐帧归因） | 0 | 目标未收到 |
| C2b | if20 `.100` → dst `10.99.99.225` | if14 comp916 | 5 发 0 收 | m3lan1 `337→341`（+4）；m3lan0 `987→1000`（+13，含背景） | 0 | 入口有 CPU 收包；目标未收到 |
| C3 | if12 `.104` → dst `10.99.99.226` | if20 comp747 | 5 发 0 收 | m3lan4 `226→226`（当次 17 s 窗口）；after D3 后 `226→238`（含 D3/DHCP 等） | 0 | 目标未收到；if12 链路本身正常（见 D3） |

- 日志：`p202C1-*`、`p202C2-*`、`p202C2b-*`、`p202C3-*`。

### 3.4 必做基线 D（排除 pktmon/Windows 路由原因）

| 子测 | 源→目标 | ping | pktmon 实抓 | 结论 |
|---|---|---|---|---|
| D1 | if20 `.100` → 板 br-lan `.77`（MAC `20:78:52:c9:7d:3c`），捕获 if20 comp747 | **5/5**（0% loss） | 5 echo request + 5 echo reply（`src_mac_lines=10`） | if20 通路和 pktmon 正常 |
| D2 | if14 `.171` → 板 `.77`，捕获 if14 comp916 | **5/5** | 5 req + 5 rep | if14 通路和 pktmon 正常 |
| D3 | if12 `.104` → 板 `.77`，捕获 if12 comp899 | **3/5**（前 2 帧丢失，随后 3/5） | 5 req + 3 rep | if12/LAN（m3lan4）链路正常；前 2 帧 lost 与 ARP/首包建立相关，不作为 E3 判据 |

- 日志：`p202D1-host.txt`、`p202D2-host.txt`、`p202D3-host.txt`。
- 结合 D1/D2/D3：A/B/C 的 0 帧不是抓包组件无效或 Windows 未发包（各子测 ping 均显示 5 sent、源 NIC stats/脚本调用均执行）；跨 vport 帧确实未被目标口收到。

### 3.5 E3 判读与根因分析

1. **ARL 静态表写入成功且语义正确**：4 条项 `rc=0/rd_ok=1`，`da_fwd=1, da_no_fwd=0`，目的 MAC 与 vport 映射无误（if20→2、if27→0、if14→1、if12→5）。
2. **跨 vport 不转发的直接证据**：
   - A/B/C 目标端全部 0 帧（if27/if20/if14，其中 if20/if14 的 pktmon 已分别由 D1/D2 证明可用）；
   - 入口端 netdev `rx_packets` 增加（A2 m3lan1 +5、B m3sfp0 +5、C2b m3lan1 +4），说明帧进入 CPU 路径（被 trap 并交付 netdev），而不是硬件 FWD 失败丢帧；
   - 对端 ping 0/5 或 5/5 loss（无 auto-reply/ICMP 回复，因 Linux 内核未把该目的 MAC 当本机且未在目标口转发）。
3. **与 p188d2 的关系**：p188d2 只验证 **egress vport == ingress vport（vport2）** 的静态 DA+SA 项“SSDP 不进 CPU”；其结论不能外推到跨 vport。本测试补齐 recon §3.3 前提 (d) 的缺口：M8 的 vport/bridge hash 虽然 `sa/da lookup en=1, miss=trap, bridge_method=0, bridge hash ext/int` 写得一致，但当前没有调用 stock 的 `rdd_forwarding_matrix_cfg`/`bridge_set_fw_elig_to_rdd` 或设置有效的 egress 转发矩阵/隔离映射，跨 vport 硬件转发被阻止（帧落回 CPU trap）。另有 `def_flow=1 def_flow_action=2`（host trap）默认存在，但 p188d2 同样如此且同 vport 可绕过，故不是唯一原因；需在后续源码/微码任务中确认到底是 egress forwarding matrix 未配置、vport bridge 成员关系还是硬件 ARL 同口限制。
4. **M8 当前软件 bridge（Linux br-lan）不受影响**：p202 运行期间 m3lan0/1/4 均挂在 br-lan，D1/D2/D3 验证 Linux 软件转发/本机协议栈工作正常；本结论只针对**硬件 L2 跨 vport offload**。

## 4. 可选 E1：p202f（p202 + ffc=1）

- 镜像：`k618p202f.elf` md5 `94503798028114c369bc858b159d0c6f`（与 p202 同驱动 ko，overlay 追加 `ffc=1`）；冷启 `IFINDEX=20 SET_PORT=1 TAG=p202f` → `booted True`，`uname -r=6.18.69`，cmdline 无 mmcblk，board 日志 `logs/board-p202f.log`。
- 运行参数：`/sys/module/xrdp_m3_probe/parameters/ffc` = `Y`；dmesg（`logs/p202f-key.txt`、`p202f-dmesg-ffc.txt`）：
  - 版本串 `m3-2026-12-31-p199 loaded`；
  - `ffc core4 SYS_CONF@0x82301b68 byte4=0x0 -> 0x80 (rb=0x80)` … `ffc core15 SYS_CONF@0x82561b68 byte4=0x0 -> 0x80 (rb=0x80)`，共 12 个核（core4–15）全部读回 0x80；
  - `stage3 complete: data_path_init + token credits OK`、`stage3 complete: RX ready + LPORT bring-up OK`、`netdev: ready mode=1 mask=0x13 ports=3`、4 条 `ARL add` rc=0。
- 回归（`p202f-host-ping.txt`）：Windows if20 `ping -S 192.168.1.100 192.168.1.77` **5/5**，0% loss。
- 错误扫描（`p202f-oops-scan.txt`/`p202f-postcheck.txt`）：`Oops|BUG:|kernel panic|Call Trace` **0**；`WARNING:` 6 条与 p202 相同的 WiFi/dhd 启动既有告警；postcheck uptime 1 min、printk `4 4 1 7`、`ignore_loglevel=N`、lsmod 正常、IRQ36=1010，其余 39/40/52/53/54 未出现；无 xrdp Oops。
- 结论：**ffc=1 未引入 boot/ping/Oops 回归**；本轮只读观察 `SYS_CONF` 写入/读回，不涉及 NATC 表项与 flow-cache 数据面行为（无 NATC 项时预期无命中流量）。
- HA off（`p202f-ha-off.txt`）：entity off、siblings off、board closed/ping FAIL，metering **V=232 W=0 mA=0**。

## 5. 结果与建议

| 判据 | 结果 | 证据 |
|---|---|---|
| p202 冷启、p201 ELF 驱动字节不变 | PASS | `p202-build.txt`、`board-p202.log`、`p202-uname.txt` |
| 4 条静态 ARL 写入/读回 | PASS | `p202-dmesg-arl.txt`（rc=0/rd_ok=1，da_fwd=1） |
| A if20→SFP 跨 vport 硬件 FWD | **FAIL（证伪）** | `p202A2-*`：目标 0，m3lan1 rx +5，m3sfp0 tx 不变 |
| B SFP→if20 跨 vport 硬件 FWD | **FAIL（证伪）** | `p202B-*`：目标 0，m3sfp0 rx +5 |
| C if14/if20/if12 跨 vport 补测 | **FAIL（目标 0）** | `p202C1/C2/C2b/C3-*`；D1/D2 验证捕获有效 |
| D 基线互通/抓包 | PASS | `p202D1/D2/D3-*` |
| E1 ffc=1 boot/ping/0 Oops | PASS（可选） | `p202f-*`、12×`SYS_CONF byte4=0x80` |
| 零 eMMC / 不 rmmod / 不碰 if18 | PASS | 每轮 cmdline 无 mmcblk；未 rmmod；未操作 if18 |

**建议下一步**（交由 lead/源码线决定，本轮未改代码）：

1. **E3 失败原因定位**：对照 stock `rdpa_bridge_ex.c` 的 `bridge_set_fw_elig_to_rdd`/`rdd_forwarding_matrix_cfg` 与 M8 的 `xrdp_m3_add_vport_bridge_hash()`（`port_isolation_map_15_0/23_16/31_24=0`、`ingress_filter_profile=0x3f`、vport bridge_hash ext/int），确认跨 vport egress 是否因 forwarding matrix/port isolation 未配置而被拒；同时验证 `port_isolation_map` 是否需要按 M8 的 vport 集合（vport1..5）填 `0x3e/0x1f` 等值；必要时设计最小单参数试验（不直接改生产源码）。
2. **验收口径修正**：将 E3 记录为“静态 ARL 跨 vport 硬件 FWD 未成立”；p188d2 的 D2 只能作为“同 vport ARL 项不 trap”的证据，不应被引为跨 vport 转发/多口硬件桥已闭环。
3. **E1 ffc=1**：本轮只验证 `SYS_CONF` 写入与 boot/ping/无 Oops；后续若要验证 flow-cache/NATC 行为，需单独设计带 NATC 表项/flow-cache context 的只读实验。
4. **文档/驱动小问题（非本轮阻断）**：p202 驱动版本串仍为 `m3-2026-12-31-p199`，建议后续构建统一 `XRD_M3_VERSION` 便于 boot 日志辨认；`m3sfp0` 未默认 up，测试脚本需显式 `ip link set m3sfp0 up`；`diag_dump` 不含 ARL 表，若需运行时读 ARL 需在后续版本提供专用只读 trigger 或 `diag_all`；HA off metering 偶发滞后（p202 出现 `W=12 mA=51`，p202f 为 `0`），归档时需同时记录 entity off/ping FAIL 与延迟复测值。

## 6. 日志索引（均在 `port/owrt-test/logs/`）

- 构建/哈希：`p202-build.txt`、`p202-artifacts-md5.txt`、`p202f-build.txt`、`p202f-artifacts-md5.txt`。
- p202 冷启/基础：`board-p202.log`、`p202-boot.out`、`p202-uname.txt`、`p202-baseline.txt`、`p202-baseline2.txt`、`p202-dmesg-arl.txt`、`p202-dmesg-flow.txt`、`p202-sfp-link.txt`、`p202-sfp-up.txt`、`p202-host-pre.txt`、`p202-host-adapters.txt`。
- p202 测试：`p202A-host.txt`、`p202A-board-before2.txt`、`p202A-board-after.txt`、`p202A-rxlog.txt`、`p202A2-host.txt`、`p202A2-route.txt`、`p202A2-board-after.txt`、`p202B-host.txt`、`p202B-board-before.txt`、`p202B-board-after.txt`、`p202C1-*`、`p202C2-*`、`p202C2b-*`、`p202C3-*`、`p202D1-host.txt`、`p202D2-host.txt`、`p202D3-host.txt`。
- p202 运行/收尾：`p202-current-stats.txt`、`p202-final-state.txt`、`p202-postcheck.txt`、`p202-oops-scan.txt`、`p202-rxcount.txt`、`p202-diag-trigger.txt`、`p202-diag-tail.txt`、`p202-diagdump.txt`、`p202-diag-arl.txt`、`p202-ha-off.txt`、`p202-windows-restore.txt`。
- p202f（E1）：`board-p202f.log`、`p202f-boot.out`、`p202f-uname.txt`、`p202f-key.txt`、`p202f-dmesg-ffc.txt`、`p202f-host-ping.txt`、`p202f-postcheck.txt`、`p202f-oops-scan.txt`、`p202f-ha-off.txt`。
- 抓包 ETL/报告：`C:\temp\m8-e3\p202{A,A2,B,C1,C2,C2b,C3,D1,D2,D3}-*-report.txt` / `.etl`（Windows 侧）。

## 7. 建议 Timeline note

“M8 hwaccel E3（p202）完成，跨 vport 静态 ARL 硬件 FWD 证伪：4 条静态 ARL 写入/读回正常（da_fwd=1，vport 2/0/1/5），但 if20↔if27、if14↔if20 及 if12→if20 测试目标 pktmon 均 0 帧（if20/if14 捕获已由 D1/D2 验证），入口 netdev rx 增（A2 m3lan1 +5、B m3sfp0 +5）表明帧被 CPU trap，未硬件转发；原因指向 M8 未配 stock egress forwarding matrix/隔离（recon §3.3 d）。p202f 可选 ffc=1 通过：core4–15 SYS_CONF byte4 0→0x80、boot/ping 5/5、0 Oops，HA off W=0。文档 docs/plans/M8-hwaccel-e3-results.md，日志 logs/p202*；板已 HA off、Windows 已恢复、pktmon filter 已清。”
