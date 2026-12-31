# M8 hwaccel M1 板测结果：p203 ARL 学习 / Station Move / SFP 学习（p203a 老化待补）

日期：2026-12-31 10:38–10:58（Asia/Shanghai）  
执行：board-b1（唯一板锁）；Timeline tree-0e595e7135bff284 / task=hwaccel-m1（lead 任务 m04452）  
范围：只做 p203 冷启、板端/Windows 测试、日志归档；未改源码、未重建驱动、未 rmmod、未写 eMMC、未碰 if18。p203 收尾 postcheck 干净（`p203-postcheck.txt`：uname 6.18.69、uptime 10 min、4 模块在、Oops/BUG/panic/Trace=0），已 HA off 并核对 `entity off / siblings off / V=232 W=0 mA=0 / ping FAIL`（`p203-ha-off.txt`、`p203-ha-status-after.txt`）；Windows 已恢复基线（if12/20/27 Manual + 原 MAC，if14 DHCP，所有临时邻居/路由已清，`p203-host-restore.txt`）。等待 p203a/p204 产物，lead 通知后继续；p203a 老化结果待补。

## 0. 结论摘要

- **p203（M1 学习/搬移/SFP 学习）主判据通过**：
  - 冷启确认 `xrdp_m3: m3-2026-12-31-p203 loaded`（含 `arl_learn=1 arl_age_sec=300 ...`）与 `dp3b loaded ... arl_age_sec=300 arl_learn=1 version=m3-2026-12-31-p203`；`arl_age: armed age_sec=300 (scan 1024 ARL entries every 300s; pinned static protected)`；stage3 data_path + RX/LPORT 均完成，`netdev: ready mode=1 mask=0x13 ports=3`（m3lan0/1/4），flow port0→vport1、port1→vport2、port2→vport3、port3→vport4、port4→vport5；`vport_cfg[1..5] sa_en=da_en=1 sa_miss=da_miss=1 bridge_method=0`；`bridge hash add vport=1..5 vid=0 rc=0 ext=000035000000 int=003f00`。
  - **Station move 成功**：把 SFP 口 if27 的 MAC 临时改为 if20 的 MAC `00:e0:1a:5c:24:a6` 后，dmesg：`[475.389982] xrdp_m3: arl_learn: moved total=1 mac=00:e0:1a:5c:24:a6 vid=0 old_vport=2 new_vport=0 idx=696`；随后同 MAC 在 vport0 `skip same_vport`。恢复 if27 MAC 原值/if20 MAC `00:e0:1a:5c:24:a6` 后，dmesg `skip same_vport mac=00:e0:1a:5c:24:a6 vid=0 vport=2 idx=696`，说明反向 move 已回 vport2（`moved total=2` 未打印：源码仅在 `n==1 || n%64==0` 打印）。
  - **SFP（vport0）源 MAC 学习路径生效**：SFP 口 if27 帧进入 vport0 后 ARL 钩子命中其 MAC `00:16:31:f0:79:8d`（`skip same_vport ... vport=0 idx=236`）；station move 时 A6 从 vport2 迁到 vport0（`moved ... old_vport=2 new_vport=0`）也直接来自 SFP 口 vport0 帧。未见干净 `learned ... vport=0`：因为该 MAC 的 ARL 项在冷启时已存在（见 §2.5）。
  - **直转仍走 trap（p203 无 bridge_iso_map 修复，符合预期）**：if20（vport2）ping 192.168.1.222（静态邻居→if27 MAC）5 发 0 收（100% 丢失）；if27 pktmon `icmp_req=0 icmp_rep=0 total_icmp_lines=1`，目标口 0 帧；同 vport if20→br-lan .77 5/5 正常。
- **已澄清（原 §2.5 疑点被 p203a 证伪）**：p203 冷启看起来有 3/4 预置项，实为 `arl_learn: learned total=%d` 只在 `n==1 || n%64==0` 打印导致 `total=2,3,4` 无日志；p203a `arl_dump` 读回冷启 `learned=4`、四项 `static=0 aging=0`（同为动态新学习），老化删除后重新学习 `learned` 4→8。索引 20/236/696/776 由 MAC+VID hash 确定性决定，与 p202 静态表相同只是哈希位置一致；**无 ARL 跨 HA 断电/重启残留**。详见 `M8-hwaccel-m1-aging-results.md` §5。
- **DIAG ARL 全表在 p203 运行时不可触发**：p203 overlay 为 `diag=0`，`diag` sysfs 只读；`diag_dump` 只调用 `live_dump`+`p138_dump`，不调用 `xrdp_m3_diag_all()`；`p139_dump` 不含 ARL；debugfs 仅 `m9_tx_fpm`/`m9_tx_test`。因此本报告无法给出 `DIAG ARL cfg` 的 aging/static_kept/static 字段读回，只能给出 ARL 事件日志（learned/moved/skip）与 idx/vport。这是 p203 观测能力的限制，建议下一版加运行时 ARL dump 触发（如 debugfs 或 diag sysfs 可写）或在 p203a 用 `diag=1` 冷启抓启动时全表（注意启动 dump 在学习前）。
- **其他异常/限制**：`m3sfp0` 的 `/sys/class/net/m3sfp0/statistics/rx_packets` 在 p203 运行中始终为 0（但 ARL 日志证明 SFP vport0 帧确实被 netdev RX 路径处理并通过 `xrdp_m3_netdev_arl_hook` 进入学习队列）；p201 曾见 m3sfp0 rx=86，疑 SFP netdev 统计计数路径未更新或开发版计数差异。`skip same_vport` 每 64 次打印，背景流量下每秒数条，会把早先的 `loaded` 行冲出 dmesg ring（run1 即因此丢失 loaded 行；run2 通过静默冷启立即抓 dmesg 才拿到）。`m3lan4` carrier=1、本轮到 p203 运行 8 min 时 `dmesg | grep -c 'LPORT MDIO'` 为 0、无 port4 async timeout 行（与 p189/p190 的 30 s 超时不同，记录备查）。

## 1. 镜像与参数

| 项 | 值 |
|---|---|
| p203 ELF | `port/owrt-test/k618p203.elf`（tftproot 同，md5 一致）md5 `2e1c9674f4d4533158b6017234dfc129`，sha256 `cdc3f61cb8b80e25a9f7b1e80fd8298a28a1c55e775c86be5e4a7f059dd29223`，43,425,800 B |
| p203 DTB | `port/owrt-test/k618p203.dtb`（md5 同）md5 `3e9ecab17c3cfdecfec12f151f0342bc`，sha256 `910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5` |
| 宿主中继/环境 | if20 `以太网` 00-E0-1A-5C-24-A6 / 192.168.1.100；if14 `以太网 2` 00-E0-4C-68-0D-D4 / 192.168.1.171；if27 `以太网 9` 00-16-31-F0-79-8D / 192.168.1.101；if12 00-E0-4C-68-00-20 / 192.168.1.104；TFTP `C:\tftproot`；HA 唯一实体 `switch.giot_cn_1186852363_v8icm_on_p_2_1` |

p203 内嵌 overlay 参数行（`etc/modules.d/60-xrdp-m3`）：

```
xrdp_m3_probe stage=3 enable_writes=1 lport_ports=0x13 nd_lport_mask=0x13 phy_init=1 phy_poll=60 phy_poll_interval_ms=100 phy_wait_ms=30000 link_cfg=1 netdev_mode=1 diag=0 pon_mode=ae10 pon_laser=1 sfp_dp=1 sfp_dp_mask=0xf sfp_rx_path=0 sfp_tx_path=1 sfp_us_queue=-1 sfp_fix_mask=0x3f sfp_dp_diag=1 arl_learn=1 arl_age_sec=300
```

- 无 `arl_add_extra` / `arl_add_mac`（loaded 行 `arl_add_extra=-`、`arl_add_mac=`），无 mcast/静态项。
- 驱动 `.ko` 与 p201/p202 保持一致（dp3b 构建）；未改源码、未重建驱动。

## 2. 冷启与基线

### 2.1 冷启（run1 与静默 run2）

- 板先前由 `p125_boot.py` 误冷启 p125 后 HA off；`TAG=p203 IFINDEX=20 SET_PORT=1 timeout 280 python3 port/owrt-test/p125_boot.py` 冷启 p203 run1（CFE Port0/Port1 Link Up 1Gbps，`set_port 1` → `ldt 192.168.1.100:k618p203.dtb` Finished 7661 B → `r 192.168.1.100:k618p203.elf`，`booted True panic False saved 30080`；`logs/board-p203-run1.log`）。
- run1 运行 ~8 min 后，为抓取未被 `skip same_vport` 冲掉的 loaded 行/干净基线，再次 HA off 冷启 p203 run2（`logs/board-p203.log`、`p203-boot-run2.out`）；run2 在启动后立即读 dmesg 成功抓到完整 loaded 行。
- 串口 `uname -r = 6.18.69`；cmdline `root= rootwait console=ttyS0,115200 earlycon loglevel=4 panic=10 clk_ignore_unused pd_ignore_unused`；无 mmcblk 痕迹。`lsmod`：`xrdp_m3_probe 991232`、`bcm_lport_phys 1318912`、`bcm_support_probe 126976`、`bdmf_probe 1245184`。

### 2.2 loaded / stage3 / netdev 关键日志（run2）

```
[   17.434251] xrdp_m3: m3-2026-12-31-p203 loaded
[   17.434273] xrdp_m3: m3-2026-12-31-p203 loaded (kernel 6.18.69, gcc 15.3.0) stage=3 enable_writes=1 tx_port=0 ... diag=0 def_flow=1 def_flow_action=2 diag_ms=0 feed_entries=2048 ... tcam_trap=0 ... phy_init=1 phy_wait_ms=30000 ... netdev_mode=1 nd_lport_mask=0x13 rx_mode=0 napi_budget=64 ... arl_add_extra=- arl_add_extra_cnt=0 mcast_fwd=0 arl_del_mac=- arl_age_sec=300 arl_learn=1 version=m3-2026-12-31-p203
[   17.434308] xrdp_m3: dp3b loaded arl_add_extra=- cnt=0 mcast_fwd=0 arl_del_mac=- arl_age_sec=300 arl_learn=1 version=m3-2026-12-31-p203
[   17.501463] xrdp_m3: stage3 complete: data_path_init + token credits OK
[   17.504657] xrdp_m3: arl_age: armed age_sec=300 (scan 1024 ARL entries every 300s; pinned static protected)
[   33.907524] xrdp_m3: stage3 complete: RX ready + LPORT bring-up OK
[   33.908546] xrdp_m3: netdev: ready mode=1 mask=0x13 ports=3 rx_mode=kthread-netif_rx(0) napi_budget=64 napi_rings=0 nd_name=m3lan
```

- `arl_learn=1: software SA learn armed (ordered workqueue; ...)`（run1 dmesg）；flow 映射 `port0→vport1 flow295`、`port1→vport2 flow289`、`port2→vport3 flow291`、`port3→vport4 flow293`、`port4→vport5 flow287`；`vport_cfg[1..5] sa_en=da_en=1 sa_miss=da_miss=1 bridge_method=0`；`bridge hash add vport=1..5 vid=0 rc=0 ext=000035000000 int=003f00`；`sfp` 路径在 p203 下 m3sfp0 注册为独立 netdev。
- 接口状态：`br-lan` 192.168.1.77/24 MAC `20:78:52:c9:7d:3c`，brif `m3lan0 m3lan1 m3lan4 wl0 wl1 wl2`；m3lan0 MAC `...7d:37`、m3lan1 `...7d:3c`、m3lan4 `...7d:3e`；`m3sfp0` MAC `ea:6c:b0:a4:7d:42` 初始 `DOWN`（`<BROADCAST,MULTICAST>`），`ip link set m3sfp0 up` 后 `UP,LOWER_UP` state UP operstate up carrier 1（`logs/p203-sfp-up.txt`、`p203-links.txt`）；`m3lan4 carrier=1`。
- host 侧：if14 静态 .171/24、if20 .100/24、if27 .101/24、if12 .104/24 均 Up；基线 if20→.77 3/3、if14→.77 3/3；if27→.77 因 m3sfp0 无 IP 仅本地不可达（但 ARP 广播进入板端 vport0）。基线计数（某时刻）m3lan0 rx788 tx1330、m3lan1 431/1039、m3lan4 294/1040、m3sfp0 86/7、br-lan 1400/512（`p203-stats.txt`）。

## 3. 逐项测试结果

### 3.1 ARL 学习 / 初始表状态（M1-A）

- 冷启加载后 `learned total=1 mac=00:e0:4c:68:0d:d4 vid=0 vport=1`（if14）于 [20.764956]；随后同 MAC skip same_vport。
- 其余 MAC 直接出现 `skip same_vport`（未打印 learned）：
  - if20 `00:e0:1a:5c:24:a6` vport=2 idx=696（28.764 起）
  - if27 `00:16:31:f0:79:8d` vport=0 idx=236（41.472 起）
  - if12 `00:e0:4c:68:00:20` vport=5 idx=20（run1 44.8s 等）
- 另外 station move 期间 if20 临时 MAC `00:e0:1a:5c:24:a7` 新学习到 `idx=572 vport=2`（`skip same_vport ... skips=3072`）。`skips` 计数每 64 次打印一条 `skip same_vport`。

### 3.2 Station move（M1-C）

- 首次直接 `Set-NetAdapter` 将 if27 MAC 改为 `00-E0-1A-5C-24-A6` 被 Windows 拒绝：`The network address 00E01A5C24A6 is already used on a network adapter with the name '以太网'`。
- 规避：临时将 if20 MAC 改为 `00-E0-1A-5C-24-A7` 并重启；释放 A6 后把 if27（SFP）MAC 改为 `00-E0-1A-5C-24-A6`（if27 Up 10Gbps）。
- 清 dmesg 后 if27 ping -S 192.168.1.101 192.168.1.77（5 发 2 收/3 失；SFP 无 IP，ARP/ICMP 非成功判据），dmesg 关键行：
  - `[475.389982] xrdp_m3: arl_learn: moved total=1 mac=00:e0:1a:5c:24:a6 vid=0 old_vport=2 new_vport=0 idx=696`
  - 之后 `skip same_vport mac=00:e0:1a:5c:24:a6 vid=0 vport=0 idx=696 skips=3136`
- **恢复**：if27 恢复 `00-16-31-F0-79-8D`、if20 恢复 `00-E0-1A-5C-24-A6`（Restart 后均 Up，if27 10Gbps/if20 1Gbps）；清邻居后 if20 ping .77 **5/5（0% 损失）**；dmesg 显示 `skip same_vport mac=00:e0:1a:5c:24:a6 vid=0 vport=2 idx=696 skips=4032`、if27 `vport=0 idx=236`，表明反向 move 已发生（A6 回到 vport2）；`moved total=2` 因日志限频未打印。Windows 原 MAC 已恢复。

### 3.3 SFP vport0 学习（M1-D）

- p203 的 `xrdp_m3_netdev_arl_hook` 对 SFP RX 帧（vport0）生效，证据两条：
  1. if27 原 MAC `00:16:31:f0:79:8d` 在 vport0 被记录：`arl_learn: skip same_vport mac=00:16:31:f0:79:8d vid=0 vport=0 idx=236 skips=1088/...`（其 ARL 项冷启已存在，故走同 vport skip）。
  2. Station move 中 A6 帧从 SFP 口（vport0）进入后，ARL 把 A6 从 vport2 迁到 vport0：`moved ... old_vport=2 new_vport=0`，随后 SFP 上 `skip same_vport ... vport=0`。
- **异常**：p203 run2 中 m3sfp0 `/sys/class/net/m3sfp0/statistics/rx_packets` 持续读 0（即便 ARL 日志显示 vport0 帧进入），而 p201 曾读 m3sfp0 rx=86；说明 SFP netdev 的 rx_packets 计数可能未更新或该统计路径缺失，ARL 学习队列由 `xrdp_m3_netdev_arl_hook` 独立驱动。未做干净 `learned total=N ... vport=0`（因 idx236 已存在；Windows MAC 修改二次失败）。

### 3.4 同 vport 基线 / 直转（M1-B）

- if20→br-lan .77 5/5、if14→.77 3/3；m3lan0/1/4 与 br-lan 计数增长正常（`p203-ping-base.txt`、`p203-ping-base2.txt`）。
- 直转 p203：`p202_e3_cap.ps1 -Title p203dir -SrcIf 20 -DstIf 27 -SrcIp 192.168.1.100 -DstIp 192.168.1.222 -DstMac 00-16-31-F0-79-8D -Count 5 -OutDir C:\temp\m8-m1`：
  - 目标 if27 pktmon：`icmp_req=0 icmp_rep=0 src_mac_lines=0 dst_mac_lines=0 total_icmp_lines=1`；ping 5 发 0 收（100% 丢失）；p203 无 bridge_iso_map 修复，跨 vport 仍 trap/未硬件转发，符合预期（`p203-dir-cap-report.txt`、`p203-dir-host.txt`、`p203-dir-board.txt`）。临时邻居/路由已清。

### 3.5 DIAG ARL / 老化接口（观测限制）

- p203 `diag=0`；`/sys/module/xrdp_m3_probe/parameters/diag` 为 `N` 且 0444 只读。`echo dump > diag_dump` 只触发 `xrdp_m3_live_dump`+`p138_dump`，不含 `xrdp_m3_diag_all()`/`xrdp_m3_diag_arl()`；`p139_dump` 无 ARL；debugfs 仅 `m9_tx_fpm`/`m9_tx_test`。
- 结果：无法在 p203 运行时抓 `DIAG ARL cfg` 的 `static_n`、`learned/learned moved`、`static_kept`、`age(ticks/kept/removed/errors)`、每项 `aging=/age_rc=` 字段；本报告 ARL 表仅由事件日志重建。建议后续提供运行时 ARL dump 触发（debugfs/sysfs）或在 p203a 用 `diag=1` 冷启（只看到学习前表）。

### 3.6 冷启后 ARL 项预存（§2.5 单列）

见下节。

### 3.7 p203a 老化（`arl_age_sec=30`）

**已补测**（2026-12-31，`k618p203a.elf`、`arl_age_sec=30`、含 p204 ko + `arl_dump`）：详见 `docs/plans/M8-hwaccel-m1-aging-results.md`。结果：T0 `learned=4 valid=4 aging=0 static=0`；有背景流量时 tick1–5 均 `kept=4 removed=0`（硬件命中清 aging）；禁用全部 host 网卡静默后 tick7 `scanned=4 kept=0 removed=4`、`age(ticks=9 kept=24 removed=4 errors=0)`、`valid=0`；重新启用后 `learned=8` 四项重新学习（idx/vport 不变）；活跃保持（仅 if20 每 4–5s ping 17 轮 90s）tick16 `valid=1 idx696 aging=0`，其余 3 项 removed 4→7；`static_n=0` 静态保护未测。结论：**M1-E 通过**；并更正 §2.5（无残留）。

## 2.5 冷启后 ARL 项观察（已由 p203a 澄清：非残留）

**更正（p203a 结果）**：本节原判断「冷启已有预置项/疑硬件保留」**已被证伪**。源码 `port/xrdp/xrdp_m3_probe_main.c:4671-4676` 的成功打印条件为 `n == 1 || n % M3_ARL_LEARN_LOG_EVERY == 0`，所以 `total=2,3,4` 不打印；p203a `arl_dump` 实测冷启 `learned=4`、四项 `static=0 aging=0`，老化删除后再学 `learned=8`，即四项均为冷启后动态新学习。索引相同只是因为 MAC+VID hash 位置确定。详见 `M8-hwaccel-m1-aging-results.md` §5。下表保留原始观察供追溯。

**原现象**：p203 以 `arl_add_extra=-`（无静态项）冷启后，dmesg 仅打印一条 `learned total=1`（if14）；但 if20/if27/if12 立即出现 `skip same_vport`，当时推测其 ARL 项在首次学习前已存在。

| MAC | 归属 | ARL idx | vport | 冷启日志行为 | idx 与 p202 静态表对照 | aging/static 字段 |
|---|---|---|---|---|---|---|
| `00:e0:4c:68:0d:d4` | host if14 | 776 | 1 | `learned total=1`（20.764）后 skip | p202 static3（idx776 vport1） | 运行时不可读（DIAG ARL 未触发） |
| `00:e0:1a:5c:24:a6` | host if20 | 696 | 2 | 无 learned，直接 `skip same_vport`（28.764 起） | p202 static1（idx696 vport2） | 同上 |
| `00:16:31:f0:79:8d` | host if27(SFP) | 236 | 0 | 无 learned，直接 `skip same_vport`（41.472 起） | p202 static2（idx236 vport0） | 同上 |
| `00:e0:4c:68:00:20` | host if12 | 20 | 5 | 无 learned，直接 `skip same_vport`（run1 44.8s 等） | p202 static4（idx20 vport5） | 同上 |
| `00:e0:1a:5c:24:a7` | if20 临时 MAC | 572 | 2 | 新 `learned`（move 期间由 skip 可见） | 无（新学） | 同上 |

**判读/疑点**：
- idx/vport 与 p202 的 4 条静态 ARL 完全对应，且 p125（误启）与 p203 均无 `arl_add_extra`；这强烈提示 **ARL 硬件表在 HA off/重新加载驱动后可能未被清空**（或 p125/某路径未清表）。也有可能是其它未观测路径写入，需 p203a 老化或专门的清表/读表实验确认。
- 只有 if14（static3）被重新 `learned`，其余三项跳过；若硬件 ARL 跨断电保留，则 M1 生产启动必须显式老化/清理陈旧项，否则跨网口 station 移动/安全隔离风险（MAC 出现在错误 vport 上直到老化或再次流量触发 move）。
- p203a `arl_age_sec=30` 是验证关键：若 60–70 s 后陈旧 idx696/236/20 出现 `removed` 并被清除、再次 ping 产生新 `learned`，则确认老化有效且残留可清；若陈旧项未进入老化（如 aging 标志为 0/pinned）或误删活跃项，需列为风险。

## 4. 假设/判据汇总

| 编号 | 判据 | 结果 | 证据 |
|---|---|---|---|
| M1-A1 | p203 冷启 loaded 行含 arl_learn=1 arl_age_sec=300；arl_age armed | **通过**（run2；run1 被 skip 日志冲掉） | `p203-run2-dmesg-head.txt` |
| M1-A2 | station move：SFP/if27 改 A6 后 ARL vport2→0，`moved` 计数增、aging 清零 | **通过**（moved total=1 old=2 new=0；aging 字段不可读） | `p203-move1-dmesg.txt` |
| M1-A3 | 恢复 if27/if20 原 MAC 后反向 move 回 vport2，Windows 互通恢复 | **通过（间接）**：if20 ping .77 5/5，skip A6 vport2；moved total=2 未打印 | `p203-move2-dmesg.txt` |
| M1-A4 | SFP 帧学习到 vport=0 | **通过（hook 生效）**：vport0 skip/move 证据；无干净 learned（项已存在） | `p203-sfp-check.txt`、`p203-move1-dmesg.txt` |
| M1-B | 学习后跨 vport 直转（if20→if27）仍 trap/不直达 | **符合预期**：目标 pktmon 0 帧、ping 100% 丢失 | `p203-dir-cap-report.txt` |
| M1-C | DIAG ARL 全表/aging/static 字段 | **未取得（运行时不支持）** | §3.5 |
| M1-D | 冷启 ARL 残留疑点 | **证伪（日志限频误读）**：p203a 冷启 `learned=4`、四项 `static=0 aging=0` 均为新学；无跨断电残留 | `M8-hwaccel-m1-aging-results.md` §5、`p203a-t0-arl.txt` |
| M1-E | 老化 tick=1 kept/tick=2 removed、活跃保留、静态保护 | **通过（静态未测）**：静默后 tick7 removed=4/valid=0；活跃 if20 90s 保留 aging=0；`static_n=0` 未测 | `M8-hwaccel-m1-aging-results.md` §2–§4、`p203a-age-t1.txt`、`p203a-keep-after.txt` |

## 5. 异常、限制与风险

1. **ARL 残留疑点已排除；真实风险是老化窗口**：p203 的 3/4「残留」实为 `learned total=2..4` 日志限频；p203a 确认冷启四项均新学习、无跨断电残留。老化按 2 tick（`arl_age_sec*2`，p203a=30s→约 30–60s，生产 p203=300s→约 10min 静默）删除不活跃项；有流量命中则重置 aging。需按业务静默时长评估。详见 `M8-hwaccel-m1-aging-results.md`。
2. **DIAG ARL 运行时不可用**：`diag_dump` 不调 `diag_all`；p139_dump 无 ARL；p203 `diag=0` 只读。M1 无法提供表项 aging/static 字段的读回；建议增加 debugfs/sysfs ARL dump 或 diag 触发；后续 p203a 可试 `diag=1` 冷启抓启动表（仅学习前）。
3. **m3sfp0 rx_packets 读 0**：ARL hook 已见 vport0 帧，但统计计数不变；与 p201 rx=86 不一致，需确认 SFP netdev 统计是否漏计（不影响本次学习/move 结论）。
4. **skip 日志刷屏**：`skip same_vport` 每 64 次打印，背景流量下 10+ 条/s，dmesg ring 约数十秒被冲掉（run1 loaded 行丢失）；`dmesg -c` 可用于分段抓取；重要启动日志需静默/立即抓取或提高 ring。
5. **station move 主机侧限制**：Windows 拒绝重复 MAC（`00-E0-1A-5C-24-A6` 在 if20 上），临时改 if20 MAC 为 A7 后成功；已恢复两个适配器原 MAC。反向 move 日志限频（n=2 不打印），需借助 skip 或 DIAG ARL 验证。
6. **Windows 命令注意**：`Disable-NetAdapter -InterfaceIndex` 不识别（需 `-Name` 或管道）；`Set-NetAdapter -Name` 遇中文名在 `-Command` 下曾报 EndProcessing 错，pipeline `Get-NetAdapter -InterfaceIndex | Set-NetAdapter` 对 A6 可用；临时 `192.168.1.222/32` 邻居/route 已清。
7. **port4 / m3lan4**：p203 运行 8 min 未见 `LPORT MDIO` 错误/async wait timeout（0 行）；`m3lan4 carrier=1`，与 p189/p190 的 port4 30 s 超时表现不同，记录待后续对照。
8. **p125 误启教训**：不能 `import p125_boot`（顶层会执行冷启）；仅 CLI 调用。p203 run2 静默冷启后已恢复。

## 6. 下一步建议

1. p203a 到位后立即做：冷启确认 `arl_age_sec=30`；观察陈旧项（idx696/236/20）在 2 个 tick 后被 aging 移除（`removed+1`）；活跃项持续 ping 保留；随后重新 ping 产生新 `learned` 并核对 idx/vport；可选 pinned 静态保护（需 repack `arl_add_extra`，时间允许再做）。
2. 请 dp3b/lead 提供运行时 ARL dump 触发（debugfs/sysfs 或 diag 可写）以补齐 `DIAG ARL cfg`/static/aging 字段证据；若只能 `diag=1` 冷启，注意 dump 在学习前。
3. p204（E3b 跨 vport hardware FWD + E2/E3）到位后按 lead 计划继续：`bridge_iso_map=0x3f`/`def_flow_mode`/`ffc` 对照、pktmon 目标帧数与入口 netdev rx 增量对比。
4. p203 已 HA off（W=0）且 Windows 已恢复基线；p203a/p204 测试完成后同样 HA off 并恢复 Windows 适配器/路由/邻居/过滤器，归档全部 `logs/p203*`/`p204*`。

## 7. 证据路径

- 冷启/加载：`port/owrt-test/logs/board-p203-run1.log`、`board-p203.log`、`p203-boot.out`、`p203-boot-run2.out`、`p203-run2-dmesg-head.txt`、`p203-run2-dmesg-first.txt`、`p203-run2-arl.txt`、`p203-uname.txt`、`p203-params.txt`、`p203-loaded.txt`。
- 基线/接口：`p203-links.txt`、`p203-addr.txt`、`p203-sfp-up.txt`、`p203-stats.txt`、`p203-ping-base.txt`、`p203-ping-base2.txt`、`p203-netdev-sfp.txt`、`p203-dmesg-head.txt`、`p203-dmesg-after-base.txt`、`p203-dmesg-key.txt`、`p203-dmesg-extra.txt`。
- Station move：`p203-clear-move*.txt`、`p203-move-if20mac.txt`、`p203-move1-host.txt`、`p203-move1-dmesg.txt`、`p203-move2-host.txt`、`p203-move2-dmesg.txt`。
- 直转：`p203-dir-host.txt`、`p203-dir-board.txt`、`p203-dir-cap-report.txt`（原始抓包 `C:\temp\m8-m1\p203dir-20261231-104741*`）。
- SFP/ARL：`p203-sfp-clear.txt`、`p203-sfp-check.txt`、`p203-run2-stats.txt`、`p203-route-board.txt`。
- 收尾/恢复：`p203-postcheck.txt`、`p203-ha-off.txt`、`p203-ha-status-after.txt`、`p203-host-restore.txt`。
- 镜像：`port/owrt-test/k618p203.elf`、`k618p203.dtb`；构建脚本 `p203_build.py`；overlay `p203_overlay/`（dp3b 提供，未改动）。

## 8. 建议的 Timeline note

“M8 hwaccel M1（p203）板测完成并已 HA off（V=232 W=0 mA=0，ping FAIL，Windows 已恢复）：确认 loaded `m3-2026-12-31-p203`（arl_learn=1 arl_age_sec=300）、stage3/netdev ready（m3lan0/1/4 mask0x13）、arl_age armed；station move 成功 `moved total=1 old_vport=2 new_vport=0 idx=696`，恢复原 MAC 后回 vport2（if20 ping .77 5/5）；SFP 口 vport0 源 MAC 学习钩子生效（vport0 skip 与 moved→vport0 证据）；跨 vport 直转 if20→if27 目标 pktmon 0 帧/100% 丢失（符合未修 bridge_iso_map 预期）。重要疑点：p203 无 arl_add_extra 冷启后 if20/if27/if12 的 ARL 项（idx 696/236/20 与 p202 静态完全一致）直接 skip same_vport、仅 if14 learned total=1，疑硬件 ARL 跨断电保留；DIAG ARL 全表运行时不可触发（diag_dump 不含 diag_all），aging/static 字段缺失；m3sfp0 rx_packets 读 0 但与 ARL vport0 日志矛盾。待 p203a arl_age_sec=30 验证老化清表；结果：docs/plans/M8-hwaccel-m1-results.md。”
