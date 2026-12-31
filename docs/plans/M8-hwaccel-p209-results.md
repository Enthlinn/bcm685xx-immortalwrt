# M8 hwaccel p209 板测结果（NATC DS/US 表 + SFP flow0，2026-12-31）

## 0. 镜像与版本

- `k618p209.elf`：md5 `e5e14feb606ff706a9e442dab8a94a72`（仓库/tftproot 一致）；`k618p209.dtb` = p208 dtb，md5 `3e9ecab17c3cfdecfec12f151f0342bc`；ko `xrdp_m3_probe.p209.ko` md5 `9c3b9a621b7950fba38bd29245c2ded5`。
- 冷启 `IFINDEX=20 SET_PORT=1 TAG=p209 python3 port/owrt-test/p125_boot.py`：CFE `set_port 1` → `ldt k618p209.dtb`（7661 B）→ `r k618p209.elf` → `booted True`，`board-p209.log` 30,336 B。
- 板内验证：`uname -r` = **6.18.69**；`/proc/cmdline` = `root= rootwait console=ttyS0,115200 earlycon loglevel=4 panic=10 clk_ignore_unused pd_ignore_unused`（**无 root=/dev/mmcblk**，零 eMMC）；lsmod：xrdp_m3_probe 1,024,000 / bcm_lport_phys / bcm_support_probe / bdmf_probe。
- **marker 说明**：dmesg 中 `m3-2026-12-31-p209` 计数=0（klog 环已被启动期 P140/diag 日志覆盖，head 首行即 17.68 s 的 P140 RQ 行）；版本由 p209 新增参数与配置证明：`/sys/module/xrdp_m3_probe/parameters/{e5_dir,def_flow_extra}` 存在；`m2_fc cfg: ffc_param=1 def_flow_mode=1 def_flow_sel=0 def_flow_extra=0x0 bridge_iso_map=0x3f e5_enable=1 m2_flow_sel_mask=0x0 e5_ttl=0 e5_l2_dst_mac=00:e0:1a:5c:24:a6 e5_l2_src_mac=20:78:52:c9:7d:3c e5_phy_egress=0 e5_tx_flow=-1 e5_to_lan=1 e5_actions=0x0 e5_fwd_action=0 e5_qos_method=0 e5_tc=0 e5_l2_offset=18 e5_l2_hdr_size=14 e5_l2_tags=-1 e5_dir=1`。
- flow0 readiness：`sfp_dp: flow0 -> vport0, def_flow ctx_index=16 action=host forw_mode=flow cntr=5`；`sfp_diag[init] TX path=1 ready=1 us_q=0 txflow0_raw=0xa0`；m3sfp0 初始 down，`ip link set m3sfp0 up` 后 `carrier=1 up`，MAC `12:e1:d4:ac:c3:76`；br-lan `192.168.1.77/24`、MAC `20:78:52:c9:7d:3c`；m3lan1 MAC `20:78:52:c9:7d:3c`。
- 主机基线：if12=.104/24 (5Gbps Up)、if14=.171/24 (1Gbps Up)、if20=192.168.2.106 + 192.168.1.100/24 (1Gbps Up)、if27=192.168.1.101/24 (10Gbps Up)；测试前 HA off `V=238 W=0 mA=0`。

## 1. T-DS（DS 表 table0：SFP vport0 → LAN1 vport2）

命令：
```
echo 'addfwd ds 192.168.1.101 10.0.0.2 <sport> <dport> 17 0 2' > /sys/kernel/debug/xrdp_m3/m2_natc
```
Windows：`route 10.0.0.2/32 via 192.168.1.77 dev if27`（NextHop=192.168.1.77，InterfaceIndex=27，Metric=1）+ 静态邻居 `192.168.1.77 → 20-78-52-C9-7D-3C`（Permanent）；PowerShell `UdpClient` 绑定本机 `192.168.1.101:<sport>` 向 `10.0.0.2:<dport>` 发 30×16B UDP（与 Python 绑定等价；Windows Store python 为占位 stub 无输出）。每次发送时 pktmon 抓 4–5 s（全接口），发送后多次等时读 debugfs。

| # | key (sport→dport) | idx | addfwd state | hit/bytes/control_raw | hit=30 出现延迟（从发送算） | if20 rxU 变化 | if20 重写帧 |
|---|---|---|---|---|---|---|---|
| T-DS-1 | 12345→54321 | 8565 | `dir=ds tbl=0 mode=e5_fwd vport=0 tx_vport=2 add_rc=0` | `hit=30 bytes=1920 control_raw=0x1e000000` | 88 s 读=0 → **137 s** 读=30 | 477326→477337 (+11，背景) | **0**（180 行均为原始帧） |
| T-DS-2 | 12347→54323 | 10969 | 同上 | 同上 | 139 s 读=0 → **198 s** 读=30 | 477345 不变 | **0**（180 行原始帧） |
| T-DS-3 | 12349→54325 | 13869 | 同上 | 同上 | 182 s 读=0 → **248 s** 读=30 | 477345 不变 | **0**（180 行原始帧） |

- `decoded`（三次一致）：`fwd_action=0 actions_vector_rdd=0x0 to_lan=1 tx_flow=2 qos_method=0 traffic_class=0 phy_egress_port=0 l2_offset=18 l2_hdr_size_api=14 l2_raw_size=0 l2_tags=0 l2_header=00e01a5c24a6207852c97d3c080000000000 ip_version=0 ip_family_ipv4_enum=0 nat_ip=0x0 nat_port=0 csum=0/0`。
- **m2_reason**：三次 T-DS 全程 `m2_reason[56]` **未出现（r56=0）**；仅背景 r12/r41/r42（如 18:33:49 `total=1520 r2=0 r16=0 r41=1102 r12=410 r42=8`，18:42:44 `total=1968 r41=1493 r12=467 r42=8`）。对比 p208 US 表（to_lan=1 tx_flow=2）命中 5 帧即 `m2_reason[56]=5`（`udef_0`）。
- **抓包**：每次 30 帧在 pktmon 中记录为 180 条（Windows 多层重复），全部为原帧 `00-16-31-F0-79-8D > 20-78-52-C9-7D-3C ... 192.168.1.101:<sport> > 10.0.0.2:<dport>: UDP, length 16`；**无任何 `00-E0-1A-5C-24-A6` 目的重写帧**（T-DS-1/2/3 = 0 条）。主机 if20 `ReceivedUnicastPackets` 在发送后无对应 +30（三次合计只 +19 且全为背景/无后续增长），可确认重写帧未到达 if20。
- 入口计数：`m3sfp0` rx 14→66→74→113→169 pkts（背景 + 测试帧；`m3sfp0` 无 drop/err）；`m3lan1` rx 156→230→247→259、br-lan rx 341→613→648→779 增加主要来自背景泛洪（br-lan 含 WiFi 客户端/Windows IPv6 msftncsi 等）。
- **T-DS 判读**：DS 表 **命中 hit=30/bytes=1920 成立**且 **r56 不增**（说明 p208 的 `udef_0` trap 确实由“US 表 + to_lan=1 + tx_flow=LAN vport”组合触发，而非 E5 全路径必 trap）；但 **if20 未见 L2 重写帧**（发送窗口 4–5 s 与后续 if20 rxU 均无），即“DS 命中 → LAN 出口转发”**未观测到**，判据未完全满足。故障点从“命中/ trap”推进到“DS result 命中之后 egress 执行/字段或 DS 表动作配置”。

## 2. T-US-WAN 对照（US 表 table1，stock WAN 组合）

- 旋钮：`e5_to_lan=0`、`e5_tx_flow=0`、`e5_phy_egress=1`（0644 模块参数，`/sys/module/xrdp_m3_probe/parameters/`）；`e5_actions=0`、`e5_fwd_action=0` 保持默认；`e5_dir=1`。
- key：`addfwd us 192.168.1.100 10.0.0.2 12346 54322 17 2 2` → `dir=us tbl=1 idx=2953 mode=e5_fwd vport=2 tx_vport=2 add_rc=0`；
  `decoded: fwd_action=0 actions_vector_rdd=0x0 to_lan=0 tx_flow=0 phy_egress_port=1 l2_offset=18 l2_hdr_size_api=14 l2_raw_size=0 l2_tags=0 l2_header=00e01a5c24a6207852c97d3c0800...`。
- if20 加 `10.0.0.2/32 via 192.168.1.77` 路由 + 永久邻居 .77；向 `10.0.0.2:54322` 发 30×16B UDP（源 `192.168.1.100:12346`）。
- 计数：198 s 读 hit=0；**281 s 读 `hit=30 bytes=1920 control_raw=0x1e000000`**；`m2_reason[56]` **仍未出现（=0）**（r41 等为背景）。
- 抓包：180 条全为 if20 原帧 `00-E0-1A-5C-24-A6 > 20-78-52-C9-7D-3C ... 192.168.1.100.12346 > 10.0.0.2.54322`；if27 rxU 保持 0；**未观测到 WAN 出口重写帧**（可能 egress 物理端口非 if27/capture 窗口，但主机四口均 Up 且 pktmon 全接口抓包无 10.0.0.2:54322 重写帧）。
- **T-US-WAN 判读**：US 表在 stock WAN 组合（`to_lan=0 tx_flow=0 phy_egress_port=1`）下命中 30 且 **无 udef_0 trap**；与 p208（US + to_lan=1 + tx_flow=2 → r56=5）对照，支持“US 表错误组合被 trap、WAN 组合被接受”的假设；egress 同样未在主机抓到。

## 3. 异常与重要发现

1. **NATC hit/bytes 计数更新延迟远超 60 s**：三次 DS 命中分别延迟 137 s / 198 s / 248 s，US-WAN 延迟 281 s；多次在 60–182 s 读到 `hit=0` 均为假阴性。后续建议等待 ≥300 s 或循环读到非零/稳定，不能以 60 s 读 0 判无效。`control_raw=0x1e000000` 与 hit=30 同步出现。
2. **`del` 只能删除“最后一次 addfwd 的 state idx”**，且对已有 key 重新 `addfwd` 返回 `add_rc=-1`、`del` 报 `nothing added (last_add_rc=-1)`，无法借此清理旧表项；本次 US key 已 `del`（`added=0`），后续新增 idx=15745 也已 del；先前 DS 三键（idx 8565/10969/13869）无法经 debugfs 单独删除，随 **HA off 断电清 RAM** 清除（未写 eMMC）。后续测试若要“删旧 key”，应在启动单元内或换新 key，不能依赖 del 后再 add 同 key。
3. e5_actions 等旋钮位于 `/sys/module/xrdp_m3_probe/parameters/`（非 `/sys/kernel/debug/xrdp_m3/`），写 debugfs 路径会静默失败（本次首次写入未生效，后用模块参数确认 e5_actions=0；未改变 actions_vector 极性）。
4. 命中后无 CPU trap 但仍无 egress 帧：可能原因待查——DS NATC result 除 `actions_vector=0` 外还需特定 egress/DS flow 字段（如 `tx_flow` 映射、`to_lan`/`phy_egress_port`、`fwd_action` 极性、NAT/checksum 或 DS flow 已安装状态）；p204e2 E3 `actions_vector=rdpa_fc_action_forward` 与本轮 E5 `actions=0` 在 DS 表的差异建议下一步做单变量（新 key）对照（勿改 actions 极性 `1=no_fwd/trap`）。
5. dmesg 0 Oops/BUG/panic；无 eMMC 写入；`m2_fc cfg` 等显示 p209 参数生效；DHD/cfg80211 既有 WARN 本轮未额外处理。

## 4. 清理与收尾

- 板：恢复 `e5_to_lan=1`、`e5_tx_flow=-1`、`e5_phy_egress=0`、`e5_actions=0`、`e5_fwd_action=0`；`e5_enable=1`、`e5_dir=1`、`def_flow_extra=0` 保持 overlay 默认；`echo del` 删除 idx=15745/US；HA off 后 RAM 表清空。
- Windows：`pktmon stop` + `pktmon filter remove`；删除 if20/if27 的 `10.0.0.2/32` 路由与 10.0.0.2 邻居；四个网卡恢复原基线 IP（if12=.104、if14=.171、if20=.2.106+.1.100、if27=.101），全部 Up（5Gbps/1Gbps/1Gbps/10Gbps）；保留 `.77` 永久邻居。
- postcheck：uname 6.18.69、cmdline `root=`（零 eMMC）、uptime 23:57、4 个模块在载、IRQ36（xrdp_m3_rx）=1647、0 Oops；dmesg 相关行 22。
- HA off：entity off、siblings off、board ping FAIL、**metering V=239 W=0 mA=0**（本轮 W 归零）；串口日志另存 `/tmp/serial_p209.log`（3,699,024 B）与 `port/owrt-test/logs/board-p209.log`。

## 5. 证据路径

- 冷启/验证：`port/owrt-test/logs/board-p209.log`、`/tmp/serial_p209.log`、`p209-boot-verify1..5.txt`、`p209-sfp-up.txt`、`p209-baseline.txt`
- T-DS：`p209-tds-pre.txt`、`p209-tds-add.txt`、`p209-tds-read60.txt`、`p209-tds-read120.txt`、`p209-tds2-add.txt`、`p209-tds2-read.txt`、`p209-tds2-read2.txt`、`p209-tds3-read.txt`、`p209-tds3-read2.txt`、`p209-tds-actions-add.txt`、`p209-params-check.txt`
- T-US-WAN：`p209-tus-setup.txt`、`p209-us-send.txt`、`p209-us-read1.txt`、`p209-us-read2.txt`
- Host：`p209-host-pre.txt`、`p209-ds-send.txt`、`p209-ds-send2.txt`、`p209-ds2-send.txt`、`p209-ds3-send.txt`、`p209-neighbor-fix.txt`、`p209-host-stats-after.txt`、`p209-host-cleanup.txt`、`p209-capture-filtered.txt`、`p209_*.ps1`
- 抓包原始：`C:\temp\m8-e3\p209-ds2.txt`、`p209-ds2b.txt`、`p209-ds3.txt`、`p209-us.txt`（ETL 同目录，约 5–39 MB；过滤摘要见 `p209-capture-filtered.txt`）
- 清理/收尾：`p209-cleanup1.txt`、`p209-cleanup-ds.txt`、`p209-cleanup-check.txt`、`p209-cleanup2.txt`、`p209-postcheck.txt`、`p209-postcheck-irq.txt`、`p209-ha-off.txt`、`p209-ha-pre.txt`

## 6. E-A（in_vport=1 快速判别，2026-12-31 19:13–19:25 补充）

- 配置：冷启 p209；host if14=192.168.1.171/24（port0）、if20=192.168.1.100/24（port1）、if27=192.168.1.101/24（SFP），板 m3lan0/m3lan1/m3sfp0 up、br-lan=.77。
- 表项：`addfwd ds 192.168.1.171 10.0.0.2 12350 54330 17 1 2`（in_vport=1，tx_vport=2）→ `dir=ds tbl=0 added=1 idx=25082 mode=e5_fwd vport=1 tx_vport=2 add_rc=0`，decoded `to_lan=1 tx_flow=2 l2_header=00e01a5c24a6207852c97d3c080000000000`。
- 主机：if14 加 `10.0.0.2/32 via 192.168.1.77` + Permanent 邻居 `192.168.1.77=20-78-52-C9-7D-3C`；绑定 `192.168.1.171:12350` 发 30×16B UDP 到 `10.0.0.2:54330`；pktmon 全接口 5 s 捕获（`p209-ea.etl/txt`）。
- 结果：约 400 s（read7，发送后 ~427 s）内 `hit=0 bytes=0`；`m2_reason total=1661 flow(r2)=0 unknown_sa(r16)=0 ip_flow_miss(r41)=1236 r12=417 r42=8`，**r56=0**。
- 抓包（UTF-16 解码）：测试流 596 行均为 if14 原始帧 `00-E0-4C-68-0D-D4 > 20-78-52-C9-7D-3C ... 192.168.1.171.12350 > 10.0.0.2.54330`，**0 重写帧**；板从 br-lan 回 `192.168.1.77 > 192.168.1.171: ICMP net 10.0.0.2 unreachable`（10 帧/14 行含删除重复）→ 说明帧实际到达板 CPU/br-lan 路径，但未命中 DS NATC。host if27 txU 115→145（+30），if20 rxU 562300→562345（+45 背景，非 +30），if27 rxU 恒 0。
- 判读：按 lead 判据（400 s 仍 hit=0）**E-A 无效**，不能据此区分“vport0/SFP 特有”与“DS egress 通用缺陷”。观察：in_vport=1（port0/vport1）目的地 10.0.0.2 的帧走了 br-lan/CPU（ICMP net unreachable），未进入 DS NATC；p209 T-DS 命中仅发生在 in_vport=0（SFP flow0）。
- 清理：`echo del` 删 key（`not added`）；host pktmon/route/if14 永久邻居已清、四网卡恢复基线；HA off **V=235 W=0 mA=0**、ping FAIL；postcheck 6.18.69、root=、IRQ36=1048、0 Oops；日志 `p209-ea-*`（`p209-ea-boot.txt`、`p209-ea-setup1.txt`、`p209-ea-baseline.txt`、`p209-ea-add.txt`、`p209-ea-send.txt`、`p209-ea-read0..7.txt`、`p209-ea-reason.txt`、`p209-ea-stats-*.txt`、`p209-ea-capture-summary.txt`、`p209-ea-cleanup.txt`、`p209-ea-host-cleanup.txt`、`p209-ea-ha-off.txt`），抓包 `C:\temp\m8-e3\p209-ea.txt/.etl`，串口 `/tmp/serial_p209_ea.log`。
