# M8 DP4-TX 上板验证结果（p192 / p192m）

日期：2026-12-31（Asia/Shanghai）
执行：board-b1（唯一板锁）；台架：BGW320-505，HA `switch.giot_cn_1186852363_v8icm_on_p_2_1`

## 0. 结论摘要

- **p192（0x13，3 口，netdev_mode=1）**：`m9_tx_test` / `m9_tx_fpm` debugfs 功能正常；port0/1/4 小批 8 帧、800 帧×60B、160 帧×1500B 全部 `sent=requested`，`failed=0`、`alloc_fail=0`、`db_err=0`、`free_fail=0`；并发 1600 帧突发无死锁/Oops，但并发 ping 出现 30% 丢包。**发现两个重要问题**：(1) `bbh_tx[0]` 与 `bbh_tx[4]` 计数通道互换（port0 帧记入 bbh_tx[4]，port4 帧记入 bbh_tx[0]），与审计项 CFE 的 queue 0↔4 交换一致；(2) 测试后段板端 **CPU RX 停止**（IRQ36 停在 391、m3lan1 RX 停在 1301、br-lan RX 停在 224），host↔board ping 失效，但板端 TX 仍增长、无 Oops。根因与默认 `feed_entries=2048 + recycle_rings=0`（无 ring17/feed 回收，RX 预算有限）高度一致，需要下一轮冷启以 `recycle_rings=1`（或更大 feed_entries）复测确认。
- **p192m（0x1f，5 口，无 PHY）**：启动正常，`netdev: ready ... mask=0x1f ports=5`，`tx: ready port=0..4`，`LPORT bring-up done added=5 enabled=5`，m3lan0..4 全部注册；port0..4 各 8 帧与 400 帧测试全部 `sent=... failed=0`，FPM `alloc_fail=0`，`global_total alloc_ok=4504`（等于各 txp sent 之和），`pool_full/ovrfl/undrfl/invalid_frees=0`。BBH 计数存在 read-clear 异步延迟；port1 精确 1:1，port2/3 分两次读取合计 400，port0/4 延续 p192 的 0↔4 互换。
- 文档与实现不符的两处以实测为准：`m9_tx_fpm` 实际**没有** BBH_TX 计数段；`m9_tx_test` 注入帧使用模块参数默认 `src_mac=02:00:00:00:00:01`、`board_ip=192.168.1.254`、`host_ip=192.168.1.100`，**不是** lport MAC。后者导致 host ARP 表学到 `192.168.1.254 -> 02-00-00-00-00-01`。

## 1. 被测产物与环境

| 项目 | p192 | p192m |
|---|---|---|
| ELF | `port/owrt-test/k618p192.elf`（43,425,800 B）md5 `431491b390d7bada198f4aea35ad4b38` sha256 `70f7f1df717789a0eb79721e59f288492fd2075d678619f89af08d071212a360` | `port/owrt-test/k618p192m.elf` md5 `09a1ac9252b8c46d72e1bbb0bc85a5a2` sha256 `dcb7f26f1af55dda6c51060e05e648e389a8d7081d010243d8cf661a7180a75e` |
| DTB | `k618p192.dtb` md5 `3e9ecab17c3cfdecfec12f151f0342bc` sha256 `910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5` | 同 p192 DTB |
| 启动 | CFE `set_port 1` → `ldt 192.168.1.100:k618p192.dtb` Finished 7661 B → `r k618p192.elf`；`p125_boot.py` `booted True` | 同，`k618p192m.*`；`booted True` |
| 内核 | 6.18.69，cmdline `root= rootwait ...`，无 mmcblk/EXT4 | 6.18.69，同 p192 |
| 模块参数 | `lport_ports=0x13 nd_lport_mask=0x13 netdev_mode=1 diag=0 tx_test=0`；`feed_entries=2048 recycle_rings=0 ring34=-1 rx_mode=0 napi_budget=64`；`phy_init=1 phy_poll=60` | `lport_ports=0x1f nd_lport_mask=0x1f netdev_mode=1 diag=0`；`phy_init=N phy_poll=0 link_cfg=Y`；其余同上 |
| 台架 | Windows if12/if14 Disabled，仅 if20（00-E0-1A-5C-24-A6）192.168.1.100/24 接板 port1；静态路由 `.1.0/24 metric10`、`.1.77/32 metric1` via if20；HA off W=0（`p192-host-pre.txt`） | 沿用 p192 台架；冷启前 HA off |

## 2. p192 第 1 轮（0x13）

### 2.1 启动验收

- CFE 日志显示 Port0/Port1 均 Link Up 1000/full；`k618p192.dtb` 7661 B、ELF 43,421,704 B 加载成功。
- 串口/内核：`uname -r = 6.18.69`；`root= rootwait ...` 无 mmcblk。
- `xrdp_m3_probe` 由 overlay autoload（无需手动 insmod）：`lsmod` 显示 xrdp_m3_probe 966656、bcm_lport_phys、bdmf_probe。
- `netdev: ready mode=1 mask=0x13 ports=3 rx_mode=kthread-netif_rx(0) napi_budget=64 nd_name=m3lan`；`tx: ready port=0/1/4`（qm_q=160/161/164，bbh_channel=0/1/4）；m3lan0/1/4 注册，`br-lan 192.168.1.77/24`（brif 含 m3lan0/1/4 + wl0/1/2）。
- 端口链路：port1 `LINKCFG done rc=0 1000/full`；port0/port4 因 Windows if14/if12 为 Disabled 无链路 → `LINKCFG skipped: PHY link=0`、attempt failed rc=-11、async wait 30 s 超时（日志见 `p192` 串口/log）；因此本轮 port0/port4 仅验证 CPU TX 注入，不验证物理口回环/抓包。
- debugfs：`/sys/kernel/debug/xrdp_m3/m9_tx_test`、`m9_tx_fpm` 均存在。
- **异常**：dmesg/串口均未找到 `m3-2026-12-31-p192 loaded` marker（仅有命令回显）；但 autoload 参数、netdev ready、debugfs 和 txp 计数均证明 p192 驱动已运行，marker 缺失待核对 ELF 字符串/日志级别。
- 测试前 `ping 192.168.1.77 -n 5`：**5/5 成功**（<1ms）。

### 2.2 FPM / TX 功能测试

| 测试 | port0 | port1 | port4 | 备注 |
|---|---|---|---|---|
| FPM before | — | txp1 sent=213（boot 背景） | — | `fpm_alloc_ok=213 alloc_fail=0`；pool1 avail=62112 low=62103；pool2 avail=65536；pool4 UNKNOWN；`invalid_frees/ovrfl/undrfl=0` |
| `8 60 1` 小批 | sent 8/8 failed=0 | sent 8/8 failed=0 | sent 8/8 failed=0 | 均 `alloc_fail=0 db_err=0 free_fail=0`；port_total 8/241/8；global_total 8/29/37 |
| `8 60 100`（800 帧） | 800/800 failed=0 | 800/800 failed=0 | 800/800 failed=0 | port_total 808/1152/808；global_total 1163/1968/2775；alloc_fail/db_err/free_fail=0 |
| `8 1500 20`（160 帧×1472B） | 160/160 failed=0 | 160/160 failed=0 | 160/160 failed=0 | port_total 969/1389/968；global_total 2982/3149/3318；alloc_fail=0 |
| `1 8 60 200` 并发 1600 帧 | — | 1600/1600 failed=0 | — | port_total 3013；global_total 4950；无 Oops/BUG/deadlock；并发 ping **14/20（30% 丢包）** |
| FPM after all | — | txp1 sent=3625 | — | `fpm_alloc_ok=5562 alloc_fail=0 free_ok=0 free_fail=0`；pool1 avail=62096 low=61460；pool2 65536；`invalid_frees=0`；txp0/1/4 sent=969/3625/968，errors=0、alloc_fail=0、db_err=0、free_fail=0 |

说明：

- `fpm_free_ok=0` 为正常发送设计（仅错误路径显式 free；硬件正常回收）；`alloc_fail=0` 且无 `FPM alloc failed` 日志，未见池/描述符耗尽。pool4 无只读 STAT，按文档记录为 UNKNOWN。
- `m9_tx_test` 日志 `start` 显示 `src=02:00:00:00:00:01 dst=ff:ff:ff:ff:ff:ff`（ARP request：who-has 192.168.1.100 tell 192.168.1.254）。

### 2.3 BBH_TX 计数与映射（关键发现）

- `m9_tx_fpm` **不输出 BBH_TX 段**（与 M8-dp4-code §4.2 不符）；BBH 计数只能在 `m9_tx_test` 的 `dbg_tx_test bbh_tx[port]` 行读取。
- 计数器是 read-clear 且硬件异步更新：本批 `b1-b0` 常显示 0 或部分值，下一次测试的 `b0` 会读到上一批残留，表现为负数（如 4294966888 = -408）。
- **port0 ↔ port4 通道互换**：p192 中 port0 的 800 帧记入 `bbh_tx[4]`（port4 批次 `ddrpkt_d=-800`）；随后 port0 1 帧探针在 `bbh_tx[0]` 读到 `-800`（port4 上一批 800 帧）；port1 正常记入 `bbh_tx[1]`（800 帧批次 `ddrpd_d=+490`，受背景流量影响）。p192m 同样复现 port0/4 计数字段异常，port1 精确 +8/+400，port2/3 两次读取合计约 400。
- 该现象与 M8-dp4-code 审计项 2（CFE 参考 6858B0 queue 0↔4 交换）一致，建议列为 DP4 后续修复/确认项（代码配置 `bbh_channel=port`，硬件实际 queue 0↔4 语义与本映射不一致）。

### 2.4 回归与重大异常：测试后段 CPU RX 停止

- WiFi：`/tmp/wifi-autostart.log` 尾部显示 `start-wifi wl1 rc=0`、`wl1 hostapd pid=2624`、`done`；`ps | grep hostapd` 计数 **3**（wl0/wl1/wl2 三个 hostapd 在跑）；wl0/wl1/wl2 均 UP 并已加入 br-lan。`AP-ENABLED` 关键字因 dmesg 预先清空/日志级别未取得（记录为未直接验证，非失败）。
- **RX 停止现象**：在并发 1600 帧测试之后：
  - 板端 `cat /proc/interrupts`：`36: 391 ... xrdp_m3_rx`，之后 host 多次 ping/ARP 不再增长；
  - `m3lan1`：`carrier=1`、UP/RUNNING、br-lan 仍含 m3lan1；但 `rx_packets` 固定 1301、`rx_dropped` 24；`tx_packets` 仍随板端 ARP 请求增长（732→736→846），host 侧收到板端广播（RB +1）；
  - `br-lan` `rx_packets` 固定 224；`/proc/net/arp` 中 192.168.1.100 flags=0x0（incomplete）；
  - host→board `ping` 从 5/5 变为 4/4 "Destination host unreachable"/100% loss；Windows `Get-NetNeighbor` 192.168.1.77 为 Incomplete/Unreachable；host adapter `SentUnicastPackets` 仍增长；将 if20 Disable/Enable 复位后仍不恢复；
  - 无 Oops/BUG/panic；serial 仍有 prompt，dmesg 仅剩 tx_test 行。
- **根因判断（高置信）**：p192 overlay 使用默认 `feed_entries=2048`、`recycle_rings=0`。源码 `M3_DATA_ENTRIES=64`，`recycle_rings=0` 时不创建 ring17/18 与 feed/recycle kthread（`recycle_rings=0` 无 feed refill）；启动 prefill `queued=2047/2048`。CPU RX 可消费的 feed/ring 预算有限，累计接收量达到上限后硬件不再把帧送 CPU（无 IRQ、无计数增长）。p192 启动期间 Windows 的 IPv6 ND/ARP/广播及测试前流量已消耗大量 feed，随后测试/并发阶段耗尽，属**配置性/容量性 RX 停止**，不是 Oops，也不是单纯 TX 通道损坏。需要在下一轮冷启以 `recycle_rings=1`（或 `feed_entries=16384`）复测：若持续 ping + 大流量后 RX/IRQ 继续增长，则结论坐实。
- 该风险同样适用于 p190/p191/p192 生产 overlay（默认未开 `recycle_rings`），建议在 DP4/生产配置中明确开启 recycle 或评估 feed 容量。
- 其它异常：注入 ARP 帧使用默认 `board_ip=192.168.1.254`、`src_mac=02:00:00:00:00:01`，导致 Windows ARP 表出现 `192.168.1.254 -> 02-00-00-00-00-01`；测试应通过模块参数指定 `src_mac`/`board_ip`/`host_ip` 或 host_ip 避开网关地址，避免污染 host ARP/路由。

### 2.5 p192 postcheck / HA

- `p192-postcheck.txt`：uname 6.18.69、uptime 15 min、xrdp_m3_probe 及依赖模块在、IRQ36=391；无 Oops/BUG/WARN 证据（dmesg 已在测试前清空，boot 段未保留 WARNING 列表）。
- HA off：`p192-ha-off` 状态 entity off、siblings `switch_p_7_1=on`（未动）、board closed/ping FAIL、metering **V=233 W=11 mA=47**（W≠0，旧问题）；随后冷启 p192m 前 HA 状态 entity off。
- Windows 台架在 p192m 结束后已恢复：if12 `192.168.1.104/24`（DHCP Disabled，已移除 APIPA）、if14 `169.254.240.42/16`（DHCP Enabled）、if20 `192.168.2.106/24 + 192.168.1.100/24`；移除 192.168.1.77 静态邻居/路由（`p192-host-restore.txt`）。

## 3. p192m 第 2 轮（0x1f，5 口，无 PHY）

### 3.1 启动验收

- 复制产物：`k618p192m.elf/.dtb` → tftproot；md5 与 port 侧一致（`p192m-artifacts-sha.txt`）。
- 冷启：`IFINDEX=20 SET_PORT=1 TAG=p192m p125_boot.py` → CFE `set_port 1`、`ldt` Finished 7661 B、`r`；`booted True`（`board-p192m.log`）。
- 启动日志（`p192m-boot.txt`）：`uname 6.18.69`、uptime 35s；`xrdp_m3_probe` 966656；
  - `tx: ready port=0..4`（qm_q=160..164，bbh_channel=0..4），`tx: netdev setup mask=0x1f ready_mask=0x1f`；
  - `LPORT bring-up start (lport_ports=0x1f, mux=GPHY 0..3 / XFI port4)` → `LPORT bring-up done rc=0 (added=5 enabled=5)`；`stage3 complete: RX ready + LPORT bring-up OK`；
  - `netdev: mac mac lport=0..4=20:78:52:c9:7d:37/3c/3b/3a/3e`；`m3lan0..4 registered ... carrier=off (link down now)`；`netdev: ready mode=1 mask=0x1f ports=5 rx_mode=kthread-netif_rx(0)`；
  - `netdev: open dev=m3lan0/1/4 lport=0/1/4 link=0`（m3lan2/3 不在 LAN bridge，未 open）；
  - 无 `LINKCFG skipped` 行（phy_init=N/link_cfg=Y，实际日志未见 5 条 skipped；以观测记录）；carrier 均 off；`m9_tx_test/m9_tx_fpm` debugfs 存在；
  - 发现 WiFi/dhd 既有 WARNING：`dev_addr_check`、`wl_cfg80211_event`、`wl_inform_single_bss`、`wl_set_wsec_info`（共 6 条，属 p191/p190 已知 dhd 既有警告，不是 DP4 引入；无 Oops/BUG/panic）。
- 测试前 `dmesg` 已保存；测试期间反复 `dmesg -c`，无 Oops/panic。

### 3.2 五口 TX 测试结果

每口按 `8 60 1`（8 帧）与 `8 60 50`（400 帧）执行；`dbg_tx_test result` 均 `ready=1`、`sent=requested`、`failed=0`、`stop_rc=0`，`sw` 均 `errors=0 alloc_fail=0 db_err=0 free_fail=0`。

| 端口 | 小批（8 帧） | 大批（400 帧） | bbh_tx 观测（read-clear/异步） | 最终 `txp[p] sent` |
|---|---|---|---|---|
| port0 (qm160) | sent 8/8 failed=0 | sent 400/400 failed=0 | 小批 `bbh_tx[0]` ddrpkt_d=-408（上一轮残留）；大批 0（残留已清/异步）；0/4 映射见 p192 | 1224（含额外前测 408） |
| port1 (qm161) | sent 8/8 failed=0 | sent 400/400 failed=0 | 小批 `bbh_tx[1]` +8；大批 +400（1:1 精确） | 816 |
| port2 (qm162) | sent 8/8 failed=0 | sent 400/400 failed=0 | 小批 -264（残留）；大批 +129/+127（部分）；补测 8 帧读到 -263，129+263+8≈400；分两批回读 | 824 |
| port3 (qm163) | sent 8/8 failed=0 | sent 400/400 failed=0 | 小批 -263；大批 +129/+127；补测 8 帧读到 -263，合计≈400 | 824 |
| port4 (qm164) | sent 8/8 failed=0 | sent 400/400 failed=0 | 小批 ddrpkt_d=-408（0↔4 互换残留）；大批 0 | 816 |

- `p192m-fpm-after.txt`：`runtime fpm_buf_size=2048 -> pool4`；pool1 avail=62080 low=61787 pool_full=0 ovrfl=0 undrfl=0 invalid_frees=0 invalid_multi=0 recover_exp=0 count_rc=0；pool2 avail=65536 pool_full=1；pool4 UNKNOWN；`sw fpm_alloc_ok=4504 fpm_alloc_fail=0 fpm_free_ok=0 fpm_free_fail=0`；`txp[0..4] sent=1224/816/824/824/816`，全部 errors=0 alloc_fail=0 db_err=0 free_fail=0。
- 合计 `global alloc_ok=4504` 与五个 txp sent 之和一致；无 FPM alloc fail、无描述符卡死。
- 测试中 `cat /sys/class/net/m3lan*/carrier` 在部分 down 口返回 EINVAL（与 carrier off 状态一致）；接口状态以 boot 日志 `carrier=off` 为准。

### 3.3 p192m postcheck / HA

- `p192m-postcheck.txt`：uname 6.18.69、uptime 4 min、xrdp_m3_probe + bcm_lport_phys/bcm_support_probe/bdmf_probe 在、IRQ36=154；无 Oops/BUG/panic。
- HA off：entity off、siblings `switch_p_7_1=on`、board closed/ping FAIL、metering **V=234 W=10 mA=42**（W≠0，旧问题）；HA 当前 off。

## 4. 判据表

| 判据 | 要求 | p192 | p192m | 结论 |
|---|---|---|---|---|
| debugfs 就绪 | m9_tx_test/m9_tx_fpm 存在 | ✓ | ✓ | 通过 |
| 每口 setup | tx ready/ready_mask 覆盖目标口 | 3 口 0x13 | 5 口 0x1f | 通过 |
| 小批 | 每口 `8 60 1` sent=req, failed=0 | 8/8 ×3 | 8/8 ×5 | 通过 |
| 多批回收 | 800/400 帧 failed=0、alloc_fail=0、FPM 无 alloc fail/invalid free | 800/800×3、160/160×3、1600/1600 | 400/400×5 | 通过 |
| FPM 状态 | pool4 记录 UNKNOWN；pool1/2 无 ovrfl/undrfl/invalid_frees；txp errors=0 | ✓ (`alloc_ok=5562`) | ✓ (`alloc_ok=4504`) | 通过（注意 pool4 不可观测） |
| BBH 计数 | bbh_tx 随 TX 增长 | 增长但 **port0↔port4 互换** | port1 精确；port2/3 分次回读；0/4 互换 | **部分通过（0↔4 映射异常）** |
| 并发 | 无死锁/Oops、ping 仍通 | 无 Oops/死锁；ping 14/20（30% 丢包） | 不适用（无 IP/carrier off） | **有保留（30% 丢包）** |
| 回归 | WiFi、LAN/WAN0 ping、无 Oops | host ping 初 5/5；hostapd×3 在跑；随后 RX 停止（见 §2.4）；无 Oops | 无 Oops；dhd/dev_addr_check 既有 WARN | **发现 RX 停止重大风险** |
| 结束状态 | HA off 记录 V/W、无 eMMC 写入 | V=233 W=11 mA=47 | V=234 W=10 mA=42 | 通过（W≠0 记录在案） |

## 5. 日志与文件索引

- 产物/哈希：`port/owrt-test/logs/p192-artifacts-sha256.txt`、`p192m-artifacts-sha.txt`、`p192m-repack.log`、`p192-m3-build.log`
- 启动：`board-p192.log`、`board-p192m.log`、`p192m-boot.txt`
- 台架：`p192-host-pre.txt`、`p192-host-restore.txt`、`p192-params.txt`、`p192-procnetdev.txt`、`p192-postcheck.txt`、`p192m-postcheck.txt`、`p192m-ha-off.txt`
- FPM：`p192-fpm-before.txt`、`p192-fpm-after-800.txt`、`p192-fpm-after-1500.txt`、`p192-fpm-after-all.txt`、`p192m-fpm-after.txt`
- TX：`p192-small-batches.txt`、`p192-multibatch-800-60B.txt`、`p192-multibatch-1500B.txt`、`p192-bbh-probe.txt`、`p192-concurrent-tx.txt`、`p192m-tx-port0..4.txt`、`p192m-tx-tail.txt`
- RX/回归/其它：`p192-reverse-ping.txt`、`p192-rxdiag1/2/3.txt`、`p192-wifi.txt`、`p192-dmesg-scan.txt`、`p192m-bbh-probe-port2/3.txt`（内容见 `p192m-tx-tail.txt`）

## 6. 建议下一步

1. **复测 RX 停止**：冷启 `p192` 同参数但增加 `recycle_rings=1`（或 `feed_entries=16384`），重复 host ping + 并发 1600 帧测试，确认 IRQ36/RX 是否持续；若恢复，把 `recycle_rings=1` 纳入生产 overlay/DP4 配置。
2. **修正 BBH 0↔4 映射**：核对 `xrdp_m3_tx_frame_port` 的 `bbh_channel`/`bbh_queue_index` 与硬件 queue 0↔4 交换（CFE 6858B0 参考），或至少在文档/diag 中映射 port0→BBH4、port4→BBH0，避免误判。
3. **文档/工具对齐**：`m9_tx_fpm` 增补 BBH_TX 快照或修正文档；`m9_tx_test` 支持/文档化 `src_mac`/`board_ip`/`host_ip` 参数并在测试时避免默认 `board_ip=192.168.1.254` 污染 host ARP；核对 `p192 loaded` marker 缺失。
4. **并发丢包**：30% 丢包在 1600 帧突发 + ping 下出现，需评估 TX 突发对 RX/管理口的影响（是否同一 BBH/中断/NAPI 竞争），必要时限速或队列隔离。
5. **p192m 的 `carrier=off`/`LINKCFG skipped` 与 p192 的 `p192m` 启动一致**；后续 0x1f 物理口测试需打开 PHY/phy_init 并接齐 5 口。

## 7. 复测 p194 / p194m（DX4 修复版：`recycle_rings=1` + `gbpm` 计数）

### 7.1 产物与配置

- `k618p194.elf` md5 `7a43723c6e895f7f2bdc78d02772cd77`（3 口 0x13 外层 + `recycle_rings=1`）；`k618p194m.elf` md5 `552e62f3bf158438c3bc06408a3a9cef`（5 口 0x1f）；DTB 复用 p192 `k618p192.dtb`（md5 `3e9ecab1…`）。
- 实际 runner 文件名为 `port/owrt-test/p194_run.py`（任务书写成 `p194-run.py` 为笔误）；设计见 `docs/plans/M8-dp4-code.md` §9。
- p194 启动参数：`recycle_rings=1 ring34=0 feed_entries=2048 lport_ports=19 nd_lport_mask=19 netdev_mode=Y phy_init=Y phy_poll=60 diag=N`；`ring17(FEED_RCYCLE)`/`ring18(TX_RECYCLE)` entries=16384、irq=17/18、`kthread rec created`、`feed16 virq=52`、`rec17=53 rec18=54`、`recycle: kthreads rec=on feed=on + 20ms fallback work armed`。
- p194m 启动参数：`lport_ports=31 nd_lport_mask=31 recycle_rings=1 ring34=0 feed_entries=2048 netdev_mode=Y phy_init=N`；`netdev: ready mode=1 mask=0x1f ports=5`、`LPORT bring-up done rc=0 (added=5 enabled=5)`、`tx ready port=0..4`。

### 7.2 `m9_tx_test` 修复判据（源 MAC、BBH 标签、增量）

| 项 | p194（0x13，跨轮背景仍有累计） | p194m（0x1f，干净基线 `alloc_ok=0`） |
|---|---|---|
| 小批 8/口 | p0 8/8 bbh_tx[4] lport=0 **+8**；p1 8/8 bbh_tx[1] lport=1 **-152**；p4 8/8 bbh_tx[0] lport=4 **+8** | p0 +8 ([4])、p1 +8 ([1])、p2 +8 ([2])、p3 +8 ([3])、p4 +8 ([0]) |
| 大批 400/口 | p0 400/400 ([4]) +126；p1 400/400 ([1]) +243；p4 400/400 ([0]) +400 | p0 ([4]) +127；p1 ([1]) **+400**；p2 ([2]) +128；p3 ([3]) +127；p4 ([0]) **+400** |
| sent/failed/alloc | 全部 `sent=req`、`failed=0 alloc_fail=0 db_err=0 free_fail=0` | 同左 |
| 源 MAC | p0 7d:37、p1 7d:3c、p4 7d:3e（`src_from=lport-mac`） | p0 7d:37、p1 7d:3c、p2 7d:3b、p3 7d:3a、p4 7d:3e（各自 lport MAC） |
| 帧字段 | `board_ip=192.168.1.77 board_ip_from=board_ip host_ip=192.168.1.100` | 同左；host ARP 学到 `.77 -> 20-78-52-C9-7D-3C`，`.254` 为 Unreachable，无 `02-00-..` 污染 |
| FPM | `alloc_ok=1468 alloc_fail=0 free_ok=0`；txp0/1/4 sent=408/652/408 | 基线 `alloc_ok=0`，测试后 `alloc_ok=2040 alloc_fail=0`，txp0..4 各 sent=408、errors/alloc_fail/db_err/free_fail=0 |

**结论**：

1. **BBH 标签/映射修复成立**：5 口 `bbh_tx[4,1,2,3,0] ↔ port [0,1,2,3,4]`，与 lead 给定映射一致；p194m 小批全口 +8 且无负值。
2. **负增量在 p194 仍可复现**：p1 小批 -152；复跑 8 帧仍为 `ddrpkt_d=4294967167`（-129），因为前后快照对 read-clear 计数器做 `after-before`（start 已清掉 boot/背景累计 160/137，之后仅 8 帧 → 8-137=-129）。根因属 `m9_tx_test` 的 delta 计算/清读方式（不是 BBH 计数丢失）；p194m 干净基线（before=0）时 5 口均为正。**建议**：start 快照后不要再减去被清掉的值，或改用两次非清读/基准重读。
3. **大批增量部分读数**：p194m port1/port4 精确 +400，port0/2/3 为 +127/+128/+127；p194 的 p0/p1 也为 +126/+243。均为非负、且 `sent=400 failed=0`、FPM `alloc_ok` 每口 +400，说明差值为回读快照/清读时机造成，非发送丢失。若要精确对账需改为无清读快照或延迟重读。

### 7.3 RX 持续性复测（p194：`recycle_rings=1`，10 分钟）

- 台架：Host `p194_ping.ps1`（`System.Net.NetworkInformation.Ping.Send`，1 s 间隔，620 s，日志 `p194-host-ping.log`）；板端后台连续 3×`ping -c 200 192.168.1.100`；期间在 ~60 s 与 ~03:16 各注入一次 `echo '1 8 60 200'`（1600 帧，port1）。
- 结果：

| 时刻/事件 | host ping | IRQ36 | m3lan1 rx | br-lan rx |
|---|---|---|---|---|
| t0（uptime 3:29） | 61–62/62 起 | 322 | 486 | 471 |
| +60 s | 69/69 | 503 | 667 | 652 |
| 注入 1600 帧 | `sent=1600 failed=0`，`bbh_tx[1] ddrpkt_d=1248` | 552 | 1243 | — |
| +4.5 min（03:15:34） | 273/273 | 1013 | 1705 | 1690 |
| 第 2 次 1600 帧（kernel 497.36） | `sent=1600 failed=0`，`bbh_tx[1] ddrpkt_d=883` | 1065 | — | — |
| 结束 03:21:18（host 620 s） | **618/618，0 fail（100%）**；末 10 发 10/10 | **1871**（+1549） | **3032**（+2546） | **3017**（+2546） |
| 板端 ping 循环 | — | — | — | — |

- 板端 ping：`600 packets transmitted, 600 packets received, 0% packet loss`；`/proc/net/arp` 中 `192.168.1.100` 一直为 complete。
- 全程序无 `Oops/BUG:/panic/Call Trace`（dmesg 扫描=0）；FPM 终态 `alloc_ok=6873 alloc_fail=0 free_ok=0`，txp sent：p0=408、p1=6057、p4=408。
- **结论：`recycle_rings=1` 修复有效**，10 分钟持续 RX + 两次 1600 帧突发下 host/board 双向 100% 通、IRQ36 与 m3lan1/br-lan RX 持续增长，p192 的 RX 停止（IRQ36 停 391、m3lan1 RX 停 1301）未复现。
- 观测：IRQ52/53/54 全程计数 0；`recycle: kthreads rec=on feed=on + 20ms fallback work armed`，说明 refill/recycle 由 20 ms fallback work 承担；`feed16` 在 boot 后 `calls=889 filled=0 short=889`（分类语义与 p192 相同）；`rnr_trace_early_dump` 在 `early_trace=0` 时不输出。

### 7.4 其它观测与异常

- **dmesg ring 被每个 TX 的 DIAG 行刷满**：p194 冷启后 dmesg ring 已被早期日志覆盖，`m3-2026-12-31-p194 loaded` 不可见（ko strings 证明存在）；同 ko 的 p194m 冷启 `dmesg` 可见短/长 marker 各 1 行（`p194m-boot.txt`），但执行 2040 帧 tx_test 后 marker 计数又变回 0。证实 `xrdp_m3_tx_frame_port()` 每帧无条件打印 `DIAG tx QM_PD_INDIRECT_CTRL`（即使 `diag=0`）→ 高流量下 dmesg ring 迅速回卷，**会抹掉启动/Oops 证据**（建议后续将 DIAG tx 改为受 diag 控制或限频）。
- p194m postcheck：`uname 6.18.69`，uptime 约 2 min，`xrdp_m3_probe/bcm_lport_phys/bcm_support_probe/bdmf_probe` 已加载，cmdline `root= rootwait …`（无 mmcblk）；IRQ36=137、52/53/54=0；Oops=0；`m3lan0/1/4 carrier` 读数 0/0/0（p194m 无 host ping 测试，phy_init=N）；`p194m-postcheck.txt`。
- 结束状态：p194 HA off `V=234 W=0 mA=0`；p194m HA off `V=234 W=4 mA=17`；两次 `entity off/siblings off/board ping FAIL`。Windows 已恢复（if12 `.1.104` Manual Disabled→Enabled Disconnected；if14 DHCP Disabled→Enabled Disconnected；if20 `.2.106`+`.1.100`；临时 `.77/32` 路由与 `.254/.77` 邻居已清；if20 on-link `.1.0/24` 保留）。

### 7.5 日志索引（p194 / p194m）

- 启动：`board-p194.log`、`board-p194m.log`、`p194-boot-check.txt`、`p194-marker.txt`、`p194-ko-sha.txt`、`p194m-boot.txt`
- 台架：`p194-host-pre.txt`、`p194-host-neigh.txt`、`p194-final-host-ping10.txt`、`p194-host-ping-full.log`、`p194-ha-off.txt`、`p194m-postcheck.txt`、`p194m-ha-off.txt`、`p194m-windows-restored.txt`
- FPM：`p194-fpm-before.txt`、`p194-fpm-after-tx.txt`、`p194-fpm-after-long.txt`、`p194m-fpm-before.txt`、`p194m-fpm-after.txt`
- tx_test：`p194-tx-p{0,1,4}-s8.txt`、`p194-tx-p{0,1,4}-s400.txt`、`p194-tx-p1-s8-retest.txt`、`p194m-tx-p{0..4}-s8.txt`、`p194m-tx-p{0..4}-s400.txt`
- RX 长测：`p194-long-t0.txt`、`p194-long-t1.txt`、`p194-long-t2.txt`、`p194-long-tx1.txt`、`p194-long-tx2.txt`、`p194-long-tfinal.txt`、`p194-final-post.txt`、`p194-long-state.txt`、`p194-params-list.txt`、`p194-p139-after.txt`
