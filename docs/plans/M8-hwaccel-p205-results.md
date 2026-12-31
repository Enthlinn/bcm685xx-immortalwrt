# M8 硬件桥 E3b-2：p205 VPORT/BRIDGE 运行时诊断板测结果

日期：2026-12-31
TAG：**p205**（冷启上板；基于 p204 诊断镜像）
基线：p204（p203 ko + E3b `bridge_iso_map=0x3f` + M2 E1/E2/E3 诊断 + p205 debugfs）
产物：`k618p205.elf` md5 `bdd021d6c5b7993552f37b4956461fff`；`k618p205.dtb` md5 `3e9ecab17c3cfdecfec12f151f0342bc`；`xrdp_m3_probe.p205.ko` md5 `1ff39f83c5e17713f5dd7cd3b3b5c62a`
说明：`docs/plans/M8-hwaccel-e3b2-results.md` §3/§7/§8；本轮按 lead 更新计划（m05135）在 V1 未通后停止，不执行 V2/V3/V4，等待 p206 修复镜像。

## 1. 冷启与基线

- 冷启命令：`TAG=p205 IFINDEX=20 SET_PORT=1 python3 port/owrt-test/p125_boot.py`；CFE `ldt 192.168.1.100:k618p205.dtb` 7661 B、`booted True`，串口 `uname -r=6.18.69`，cmdline `root= rootwait console=ttyS0,115200 earlycon loglevel=4 panic=10 clk_ignore_unused pd_ignore_unused`（无 mmcblk/eMMC 痕迹）。
- **marker 正确**：`[17.724561] xrdp_m3: m3-2026-12-31-p205 loaded`（`loaded ... version=m3-2026-12-31-p205`）。
- 模块参数：`lport_ports=0x13 nd_lport_mask=0x13 netdev_mode=1 def_flow=1 def_flow_action=2 tcam_trap=0 diag=0 arl_learn=1 arl_age_sec=300 phy_init=1 phy_poll=60 recycle_rings=0 ring34=-1(active=0)`；`m2 loaded def_flow_mode=0 def_flow_sel=295 bridge_iso_map=0x3f ffc=0`；`LPORT added=3 enabled=3`、`stage3 complete RX ready + LPORT`、`netdev ready mode=1 mask=0x13 ports=3`。
- 链路：`lp link set m3sfp0 up` 后 m3sfp0 `UP/LOWER_UP`、MAC `c6:40:53:2f:e2:e7`；m3lan0/1/4 均 UP master br-lan，MAC 7d:37/7d:3c/7d:3e，br-lan 7d:3c `192.168.1.77/24`。
- **动态 ARP 现象（重要）**：host if20 `.100` 直接 ping `.77` 失败，host ARP 为 Incomplete；期间板 `m3lan1 rx` 不增、`br-lan rx` 不增（主机 txBcast 增加）。为 `.77→20-78-52-C9-7D-3C` 添加静态邻居 + `192.168.1.77/32` 路由后 ping 5/5，板 `m3lan1 rx`/`br-lan rx` 可观测到增量；测试后保留该静态邻居/路由以维持 `.77` 可达。说明当前镜像 LAN 侧未把广播 ARP 请求 trap 到 CPU 完整回复（或 bridge flood 走硬件泛洪，见 §2.5 `various[84]=2514`），待 p206 一并验证。
- 背景：m3sfp0 自 up 后持续有大量背景 RX（最终 `/proc/net/dev` `m3sfp0 rx_packets=194739 rx_bytes=463...`，另有 drop=453）；其流量也贡献 `BRIDGE_FLOODING`/`CPU_RX_FEED_RING_CONGESTION` 计数。

## 2. V0 只读基线（完整原始输出已落盘）

证据：`port/owrt-test/logs/p205-v0-vport.txt`、`p205-v0-bridge.txt`、`p205-v0-m2fc.txt`、`p205-v0-arl.txt`、`p205-various.txt`。

### 2.1 `m1_vport`（`/sys/kernel/debug/xrdp_m3/m1_vport`）

- vport0..5 全部：`rc=0 sa_en=1 da_en=1 sa_miss=1 da_miss=1 egress_en=0 ingress_en=0 egress_map=0x3f method=0 profile=0x3f ls_fc=0 raw4=035000000000003f raw15=035000000000003f`（raw4/raw15 一致）。
- vport6/7：`egress_map=0x0 raw4=raw15=0350000000000000`。

### 2.2 `m1_bridge`（关键）

```
m1_bridge[0](LS): rc=0 hit=1 avail=1 failed=0 agg=0 res_off=0x17c ctx_off=0x0   raw4=8001017c00000000
m1_bridge[1](US): rc=0 hit=1 avail=1 failed=0 agg=0 res_off=0x17c ctx_off=0x1f8 raw4=8001017c01f80000
m1_bridge[2](DS): rc=0 hit=1 avail=0 failed=0 agg=0 res_off=0x17c ctx_off=0x1f8 raw4=8000017c01f80000
m1_bridge_hash: table=3 entries=256
```

有效 hash 项 **5 项**：`rel=52 vport=4`、`rel=80 vport=3`、`rel=156 vport=2`、`rel=200 vport=1`、`rel=248 vport=5`；每项 `vid=0 key=0000000000{4,3,2,1,5}0000 int=003f00 ext=000035003f00 sa_en=1 da_en=1 sa_miss=1 da_miss=1 method=0 agg=0 profile=0x3f iso=0x3f`。

- **确认无 `vport=0`（SFP）bridge/VLAN 上下文 hash 项**；与 e3b2 §7.3 风险一致，完整原始输出已保留。
- LAN 侧 vport1..5 的 hash 项均存在且 `iso=0x3f`。

### 2.3 `m2_fc`

- `ffc_param=0 def_flow_mode=0 def_flow_sel=295 bridge_iso_map=0x3f`；core4..15 `byte4=0x0 full_flow_cache=0 byte5=0x0 force_ic_ip_flow=0`。
- `RX_FLOW_CONTEXT_DDR_ADDR core4@0x82401a90 hi=0x00200006 lo=0x00000000`；`dctx[295] raw16=42020800000000000000fe0000000000 byte1_bit0=0 struct_fb=0`（289/291/293/287 同）。
- `m2_reason total=228 flow(r2)=0 unknown_sa(r16)=10 ip_flow_miss(r41)=0`；`reason[16]=10`、`reason[58]=218`（背景）。

### 2.4 `arl_dump`

- cfg：`arl_learn=1 tracked=4 learn(learned=4 fail=0 skip=140 moved=0) extra=0 mcast_fwd=0 keep=4/512 add_fail=0 del_err=0 static_n=0 static_kept=0 arl_age_sec=300 age(ticks=0 kept=0 removed=0 errors=0)`。
- 4 项：`00:e0:4c:68:00:20 vport=5 idx20`、`00:16:31:f0:79:8d vport=0 idx236`、`00:e0:1a:5c:24:a6 vport=2 idx696`、`00:e0:4c:68:0d:d4 vport=1 idx776`，均 `vid=0 da_fwd=1 sa_act=0 aging=0 static=0`。

### 2.5 various 计数器（`diag_dump` 触发，V1 restore 后抓取，累计自冷启）

- `live[diag_dump] various[6]=2514 (CPU_RX_FEED_RING_CONGESTION)`
- `live[diag_dump] various[84]=2514 (BRIDGE_FLOODING)`
- **`various[80]`（COUNTER_DROP_DISABLED_QUEUE）=0、`various[81]`（COUNTER_DROP_DISABLED_TX_FLOW）=0**（仅非零项打印，故 80/81 未出现）。
- 说明：未取得独立的 V0 前快照（`diag_dump` 在 V1 restore 后才触发），6/84 值包含 V0/V1 测试期间背景流量（m3sfp0 洪水）；但 80/81 均为 0 是本轮关键基线。触发方式：`echo 1 > /sys/module/xrdp_m3_probe/parameters/diag_dump`（模块 parameters 路径是 `xrdp_m3_probe`；p205 `diag=0` 只读）。

## 3. V1（egress_en=1）四方向试探

按更新计划仅做 V1：
- `echo V1 > m1_vport` 后回读：vport1..5 变为 `egress_en=1 ingress_en=0 method=0 egress_map=0x3f raw4=raw15=0b5000000000003f`；**vport0 保持原值** `egress_en=0 raw=0350…003f`。
- 四方向各 5 发 ping + 目标接口 pktmon（报告 `port/owrt-test/logs/p205-V1-*-report.txt`）：

| 方向 | 源→目的 | host ping | 目标 pktmon 测试帧 | 目标 netdev | 结论 |
|---|---|---|---|---|---|
| if20→if27 | 192.168.1.100→.222 | 0/5（100% 丢） | `icmp_req=0` | if27 `rx=0` | 无 FWD |
| if27→if20 | .101→.223 | 0/5 | `icmp_req=0` | if20 `rx=5`（与 V0 相同背景值） | 无 FWD |
| if14→if20 | .171→.224 | 0/5 | `icmp_req=0` | if20 `rx=5`（背景） | 无 FWD |
| if12→if20 | .104→.225 | 0/5 | `icmp_req=0` | if20 `rx=5`（背景） | 无 FWD |

- 板端 `m2_reason`：V0 `total=228 r2=0 r16=10 r41=0` → V1 后 `total` 随背景增长到 636，但 `flow(r2)=0`、`unknown_sa(r16)=10`、`ip_flow_miss(r41)=0` 不变；`r17=6`、`r58` 随背景增长；入口 netdev 无测试帧增量。V1 前后 `p205-V1-pre/post-board` 已保存。
- **V1 未实现跨口硬件转发**；按 lead 更新计划停止，未执行 V2/V3/V4。

## 4. 回滚与收尾

- `echo restore > m1_vport` 后 vport0..5 回到初始 `egress_en=0 raw=0350…003f`；`echo 1 > m1_restore` 后再次核对 vport0..5 同上，`m1_bridge` 与初始一致（hash 5 项，无 vport0）。证据：`p205-V1-restore.txt`、`p205-final-restore.txt`、`p205-postcheck.txt`。
- postcheck：`uname 6.18.69`、uptime 1016s、`xrdp_m3_probe` 在载、IRQ36=509（39/40/52/53/54 无计数行=0）、`dmesg` Oops/BUG/WARN/panic 计数 0、m3lan1/m3sfp0 UP/LOWER_UP；`/proc/net/dev`：m3lan0 rx=0 tx=54807/1012B、m3lan1 rx=1600/22B、m3lan4 rx=0、m3sfp0 rx=194739/463 drops、br-lan rx=692 tx=2432。
- 主机清理（`p205-host-cleanup.txt`）：删除 `.222/.223/.224/.225` 临时路由与邻居；保留 if12 `.104/24`、if14 `.171/24`、if20 `.100/24 + .2.106/24`、if27 `.101/24`；保留 if20 到 `.77/32` 路由与 `.77` 静态邻居，ping `.77` 5/5；四口 Link Up（if27 10Gbps/if20 1Gbps/if14 1Gbps/if12 5Gbps）。
- HA：entity off、siblings `on_p_2_1=off`、板端口 closed/ping FAIL；metering **`V=234 W=12 mA=51`**（12:48:13、12:48:45、12:50:29 三次均 W=12/mA=51，尚未回到 0，类似 p202/p204 的计量滞后；下次上板前复查）。证据 `p205-ha.txt`。

## 5. 结论与风险

1. **marker 正确** `m3-2026-12-31-p205 loaded`；p205 默认行为与 p204 一致，debugfs `m1_vport/m1_bridge/m1_restore/m2_fc/arl_dump` 均可读。
2. **bridge hash 确认缺 vport0（SFP）**：5 个有效项只覆盖 vport1..5；SFP vport0 虽在 ARL 中有 `7d8d→vport0` 项，但 bridge/VLAN hash 无 vport0 上下文（若 SFP 出向依赖 bridge hash，这是 vport0 egress 的直接缺口）。
3. **V1（egress_en=1, method=0, ingress_en=0）不足**：即使 vport1/vport2 的 bridge hash 项存在，if14↔if20 双向仍 100% 丢包、pktmon 0 帧、`flow(r2)=0`、入口无测试帧增长；说明仅开 egress_en 不能打通硬件 FWD，需 p206 修复（可能涉及 method/ingress isolation、TX flow 或 bridge 完整路径）。`various[80]/[81]=0` 表明没有“disabled queue/TX flow”丢包计数增长。
4. **`m3sfp0` 背景 RX 洪水与各类计数**：m3sfp0 up 后 RX 持续高（约 194k 包/17min），`various[6]` 与 `various[84]` 同步到 2514；可能与 SFP 口未过滤/泛洪/回环有关，建议 p206 加入背景隔离或明确 `m3sfp0` 是否应默认 up/抓包对照。
5. **动态 ARP `.77` 失败**：host 未加静态邻居时 ping `.77` 失败、board RX 无增量；静态邻居后 5/5。结合 `BRIDGE_FLOODING` 计数，提示广播/ARP 未上 CPU 或回复路径异常；后续需确认 p206/生产镜像是否需要恢复 ARP 广播 trap。
6. **HA metering W=12 未归零**：entity/siblings 已 off、板不可达；需台架侧复核 W 值来源（p202/p204 也出现 W=12/6 延迟归零）。
7. if20 临时 down 后板 m3lan1 carrier 未随 PHY 变化（驱动 carrier 仍 1）；驱动 link 状态上报依赖，非本轮阻断。

## 6. 证据路径

- V0：`port/owrt-test/logs/p205-v0-{vport,bridge,m2fc,arl}.txt`、`p205-various.txt`
- V0 四方向：`p205-V0-{if20-if27,if27-if20,if14-if20,if12-if20}-{report,pre-board,post-board}.txt`
- V1：`p205-V1-vport.txt`、`p205-V1-bridge.txt`、`p205-V1-m2fc.txt`、`p205-V1-restore.txt`、`p205-V1-{if20-if27,if27-if20,if14-if20,if12-if20}-{report,pre-board,post-board}.txt`
- 回滚/收尾：`p205-final-restore.txt`、`p205-postcheck.txt`、`p205-host-setup.txt`、`p205-host-cleanup.txt`、`p205-ha.txt`、`p205-params.txt`、`p205-boot.out`、`p205-boot-check.txt`、`p205-board-*.txt`
- 测试脚本：`port/owrt-test/p125_boot.py`（`IFINDEX`/`SET_PORT`）、`port/owrt-test/p202_e3_cap.ps1`（host 抓包模板，本轮复用）
- 构建/设计：`docs/plans/M8-hwaccel-e3b2-results.md`、`port/owrt-test/p205-build.log`

## 7. 建议的 Timeline note（简体中文）

p205（V0+仅 V1）板测完成：marker `m3-2026-12-31-p205` 确认；V0 确认 bridge hash 仅 5 项（vport4/3/2/1/5），**无 vport0**；`various[80]=0 [81]=0`，`various[6]=[84]=2514`；V1（egress_en=1）四方向均 100% 丢包、pktmon 0 帧、r2=0，未通；按更新计划未做 V2/V3/V4，已 restore/m1_restore 回滚并核对；动态 ARP `.77` 失败（静态邻居后 5/5）；host 清理完成保留 .77 可达；HA off entity/ping FAIL，metering W=12 待复查；证据 `port/owrt-test/logs/p205-*`，文档 `docs/plans/M8-hwaccel-p205-results.md`；等 p206。
