# M8 总计划：BGW320-505 / ImmortalWrt 6.18 移植（数据面稳态、生产化、WiFi 共存）

- 生成：2026-12-26（lead 整合，基于 4 份只读调研 + 现有基线文档）
- 基线：M7 p140/p141（`k618p140.elf` 43,425,800 B，sha256 `e7ff4c91…be16d2`；`xrdp_m3_probe.ko` 6,422,800 B，sha256 `6043cb92…688395`；`xrdp_m3_probe_main.c` 333,677 B，sha256 `8c237463…35059e`；主分支 `main`）
- 细目（本计划不重复其内容，只引用并裁决）：
  - 数据面：[`M8-xrdp-data-plane.md`](</home/enthlinn/BGW320/docs/plans/M8-xrdp-data-plane.md>)
  - PHY/link/多口/netdev：[`M8-netdev-phy.md`](</home/enthlinn/BGW320/docs/plans/M8-netdev-phy.md>)
  - WiFi/WAN：[`M8-wan-wifi.md`](</home/enthlinn/BGW320/docs/plans/M8-wan-wifi.md>)
  - 测试台 runbook：[`M8-harness.md`](</home/enthlinn/BGW320/docs/plans/M8-harness.md>)
- 本轮交接只做规划：**不改代码、不构建、不上板**；板子当前断电，复测前须按本文件 §7 前置检查与用户确认项执行。

---

## 0. 一页结论

**M7 最小闭环成立，但比文档描述的窄得多。** 四个必须先纠正/先解决的事实：

1. **trap 来自 vport SA-miss，不是 TCAM**：p140 装了 `tcam_trap=2` 仍全 `reason=16 (UNKNOWN_SA)`，p141（`tcam_trap=0`）同样 16；TCAM 命中零证据。`m7-final-status.md:40` / `M3-DESIGN.md` §29.5 的归因要改。
2. **稳态数据面前提全部缺失**：SA/ARL 学习未实现（ARL `valid=0/1024`）；feed ring 填充坏（1395 次调用仅填 1 个描述符，`rw=0x0`，feed16/recycle17/18+IRQ52/53/54 全程 0）；`ring34=0` 的 ring0/q256 在 UBUS 修复后从未板测；TX 硬编码 LAN1（`lan=1`、`qm_q=160+port`）、FPM 硬件回收无计数；PHY/link 被 `phy_init=0 link_cfg=0` 跳过。另有 `lport[1] rx_pkt=43007` vs CPU 64 包未对账。
3. **WiFi 与有线共存有真实资源冲突**：GBPM 池上限 32768 buffer（×2368B），dhd 约占 ~16384；xrdp feed ring 默认 `feed_entries=16384` 预填 16383 个且 rmmod 不释放；p140 从未加载 dhd。**共存策略（feed_entries/启动顺序/IRQ 亲和）必须先定，再扩数据面 ring/queue。**
4. **测试台有一个会误操作的陷阱**：Windows 上另一台设备（if18，192.168.1.101，对端 MAC `0C-7C-28-1E-68-10`）正占着 `192.168.1.254`（`uname -r=4.19.183`，uptime 6 天）；if20 无链路时 `Find-NetRoute 192.168.1.254` 会选 if18，默认 `board.sh` 会打到错设备。**每次板端操作前必须核对：出口接口=if20、对端 MAC=板、`uname -r=6.18.69`。**

**M8 主线（推荐顺序，详见 §3–§4）**：
- **第一批（可立刻开，互不阻塞）**：静态调研 WP9（SA/ARL/feed/ring17-18/TCAM）；板测批次 B1（参数矩阵 A1/A4/A2/A3/A5/A6，复用 p140 ELF，零改码）；WiFi 快项 W1（wl0 ch36 吞吐）+ W2（hostapd 模板）。
- **第二批**：共存静态 E1–E3（GBPM 水位 / IRQ 亲和 / 启动顺序）；数据面改码 C1（feed 修复+可观测计数）、C2（TCAM 计数）、C7（诊断读数修复）；PHY/MDIO 根因 T1。
- **第三批**：C3（SA 学习/稳态，最大项）；C4（TX 多口/FPM）；T2/T3（`link_cfg` 生产化、多口队列）；W3/W4（dhd ready 化 + boot 自动起 WiFi）。
- **第四批**：T4 薄 netdev 接 `br-lan`（LAN1–3）；E4 WiFi+xrdp 并发压测；M8-F WAN/PON/SFP 只读基线归档。
- **明确不做（M9+）**：2.5G/BCM54991L EXT3 固件与 XFI、SFP/GPON 数据面（BBH_PON/OMCI/lport）、交换芯片（若存在）、WPA3/6G/WFD/Runner/BLOG 深水区、满吞吐性能调优。

**M8 退出标准（DoD）**：B1 参数矩阵完成且归因闭环；feed 填充修复并有计数；SA 学习/稳态路径给出「可工作 or 有证据的阻塞结论」；ring0/q268 与 TX 多口/FPM 回收有板测结论；E1–E3 给出可执行的共存策略；W1–W4 完成；薄 netdev 至少在 LAN1 上有 `ip link`/ping/`br-lan` 证据（或记录阻塞与下一步）；WAN/PON 阻塞清单归档。

---

## 1. 已确认的硬约束（规划输入）

| 约束 | 事实 | 对计划的影响 |
|---|---|---|
| 每轮冷启一次 | `stage3` 不可重入；rmmod 不删 ring、不释放 GBPM/BPM、不回滚 LPORT/PHY；参数矩阵 N 组 = N 次 HA 冷启 | 所有板测按「冷启一次一测」排；参数矩阵也是每项 1 轮 |
| 单次冷启成本 | HA 冷启→root ≈2–3 min；runner ≈65 s；参数轮 ≈4–7 min；改码轮 ≈6–10 min（增量构建 10–20 s，全量 1–2 min，repack 2–5 s） | 一轮只放一个主变量；可合并且只读的诊断合并到同轮 |
| 唯一执行者锁 | 同一时刻只有 1 个执行者占有板子+COM9 relay+TFTP+HA+抓包+`serial.log/in` | 板测批次必须串行；README §5 写域与锁 |
| relay/TFTP 进程 | relay PID 30652（`C:\temp\com7relay.ps1`，COM9）、TFTP PID 600（`0.0.0.0:69`，`/mnt/c/tftproot`）在线 | 不另开 COM9、不重启、不动另一 UDP 69 服务 |
| repack 容量 | `capacity=31,570,436`，p140 仅剩 **68,612 B** | 新增代码/条目增长 >~67 KB 就会拒绝打包；netdev 胶水/大改需先解决基座（删条目或全量重建 ELF） |
| 零 eMMC 写入 | 只用 CFE `r` 内存启动；不 `emmcr`/不写 `/data`/不挂 `mmcblk` | 见 `M8-harness.md` §4 三重核对；eMMC 系统设备不是测试对象 |
| 工具链/构建 | 只改 ko 走快路径（`XRDP_BUILD_M3=1` + `m3-build` + `repack_m3.py`）；改内核/包/initramfs 才走 `immortalwrt` 全量 | 全量构建需独占锁与窗口；`/mnt/c` 46G、`/` 537G |
| 单源码热点 | 数据面改动全部落在 `port/xrdp/xrdp_m3_probe_main.c`（9,148 行；工作区非 git） | 数据面改码**单代码所有者串行队列**；并行只做只读/分析/参数轮 |
| 板端 IP | 板=192.168.1.254（`192.168.1.77`/host `192.168.1.100` 是探针测试地址）；宿主 if20=192.168.1.100 | 见 §7 前置检查；if18 误连为最高操作风险 |

---

## 2. M8 目标与里程碑

| 里程碑 | 内容 | 退出判据（可验收） |
|---|---|---|
| M8.0 规划 | 本文件 + 4 份调研 + 静态/板测包拆分 | 用户确认范围与 §8 待确认项 |
| M8.1 归因闭环 + 基线冻结 | B1（A1–A6 参数轮）、WP9 静态结论、E1–E3 共存对照、WiFi W1–W2 | trap 归因（TCAM vs vport miss）有板测定论；ring0/q256 有无结论；PHY/link 首测结论；GBPM/IRQ/启动顺序策略落文档；wl0 吞吐基线与 hostapd 模板验证 |
| M8.2 稳态数据面 | C1+C2+C7（feed/诊断/TCAM 计数）→ C3（SA 学习/稳态）→ C4（TX 多口/FPM） | feed fill 正常且计数增长；SA 学习有结论；q268→ring0 稳态有流量证据；多口 TX 与 FPM 回收有计数 |
| M8.3 生产化接入 | T1/T2/T3（PHY/MDIO→`link_cfg`→多口队列）→ T4 薄 netdev → `br-lan` | PHY 可控、4 口/多口 link 可查询；LAN1 出现内核 netdev，`ip addr` 后 ping/ARP 通，`bridge link` 正常；probe 模式仍可回退 |
| M8.4 共存性能 + 归档 | W3/W4（WiFi ready/boot 自启）、E4 并发压测、M8-F WAN/PON 只读、文档收敛 | 冷启 40 s 内 WiFi 三 AP 自动就绪；WiFi+xrdp 并发 30 min 无 oops/0% loss/吞吐衰减 ≤10%；WAN/PON 阻塞表入档；`SOURCE-PREP.md` 收敛 |

---

## 3. 依赖关系（简图）

```
                ┌─ WP9 静态调研（SA/ARL/feed/ring17-18/TCAM）─┐
                │                                            ↓
B1 参数矩阵 ────┼─→ (归因结论) ───────────────→ C3 SA 学习/稳态 ─┐
  A1/A4         │                  └─→ C1 feed 修复(+C2/C7) ─→  │
  A2/A3         │                                             ├─→ T4 netdev/br-lan ─→ E4 并发压测
  A5/A6 ────────┼─→ C4 TX 多口/FPM ─────────────────────────────┤
                │                                             │
E1–E3 共存对照 ─┴─→ 定 feed_entries/启动顺序/IRQ 策略 ─────────┘
                     ↑
WiFi W1/W2 ─→ W3/W4 (boot 自启) ─────────────────────────────────→ E4
T1 PHY/MDIO ─→ T2 link_cfg ─→ T3 多口队列 ─→ T4 netdev
M8-F WAN/PON 只读归档（独立并行，不阻塞）
```

- B1 与 E1–E3 都占板子，必须串行；WP9 可完全并行（不占板、不改码）。
- C3 依赖 WP9 结论 + C1 回归；C4 依赖 A5/C4 预研；T3 依赖 T1/T2；T4 依赖 T3 + E1–E3 的 GBPM 策略 + C3/C4 的 ring/TX 语义。
- W1–W2 不依赖 xrdp；W3/W4 依赖 E3（启动顺序/自动加载表）；E4 最后。

---

## 4. 工作包清单（可直接建 Team 任务）

### 4.1 数据面（xrdp）— 写域集中 `port/xrdp/`

| 包 | 内容 | 依赖 | 写域（具体路径） | 板测轮 | 验收/判据 |
|---|---|---|---|---|---|
| **M8-DP0** | 静态调研 WP9：stock 4.1.51/GPL `rdd_tcam_ic`/`rdd_bridge`/`rdd_ag_processing`/`rdp_cpu_ring` 的 SA 学习、ARL 布局、feed 分配、ring17/18、TCAM context；复核 `analysis/steady-arp-path.md`、`host-init-diff.md`、`trap-*.md`；核对 `diag_arl` 几何 | 无 | `port/xrdp/analysis/m8-sa-feed-static.md`（新） | 0 | 回答 U1/U2/U6/U7/U10；给 C1/C3 的实现方案与替代假设 |
| **M8-DP1** | 参数矩阵 B1（复用 p140 ELF）：A1 `tcam_trap=0 def_flow=0`；A4 `vport_sa_miss=2`（先确认 host 枚举）；A2 `ring34=0 recycle_rings=0`；A3 `max_pkts=0` 压力+`lport` 对账；A5 `tx_test=100`/FPM；A6 `phy_init=1 link_cfg=1 lport_ports=0x2`（先 LAN1，不碰 port0） | 无（A6 需先确认 CFE 口安全） | 新 runner `port/owrt-test/p<NNN>_run.py`、`logs/p<NNN>-*`；分析 `port/xrdp/analysis/m8-trap-attribution.md`、`m8-ring-mapping.md`、`m8-tx-stress.md` | 6 轮（p142–p147 起，查重后分配） | 每轮对照 §0 目标出判据行（reason/ring/IRQ/计数原文） |
| **M8-DP2** | C1+C2+C7：feed fill 根因（`main.c:3272-3302`、`gen-src/rdp_subsystem/rdp_cpu_ring.c:1113-1147/1193-1214`）并加 alloc/fill 计数；TCAM/IC 命中只读计数；修 DQM per-q `-8`、`copystate` 标签、ARL 几何、`bbh_tx`/`lport` 读数说明 | DP0（可先写诊断） | `port/xrdp/xrdp_m3_probe_main.c`（及必要 `gen-src.py`/生成层，按仓库流程） | 1 轮（改码） | `feed16 filled` 随 calls 增长；`rw≈0` 修复；跑通后回归 p140 最小闭环 |
| **M8-DP3** | C3：SA 学习/稳态（`init_flow_vport :2705-2864`、`add_vport_bridge_hash :2357-2415`；新参数默认关）；先 A/B `sa_miss` 与学习开关，再验证第二帧不再进 ring3、ARL `valid>0`、q268→ring0 交付 | DP0 + DP2 | `port/xrdp/xrdp_m3_probe_main.c`（+ 可能的 `gen-src/rdd/rdd_bridge.c`、`rdd_ag_processing.c`） | 2–3 轮（改码） | ARL valid 增长或给出「GPL 下不可行」的阻塞证据；默认 `sa_learn=0` 不破坏 p140 |
| **M8-DP4** | C4：TX 去硬编码（`desc.lan=1 :1861`、`qm_q=160+port`、`scheduler/bbh=port`、`quantum=255`），多口 `tx_test`，FPM alloc/free 计数与 `do_not_recycle` 验证 | DP1(A5) + T1/T2（多口 link） | `port/xrdp/xrdp_m3_probe_main.c`（tx 段） | 1–2 轮（改码） | 每口 tx_setup/tx_test 成功；重复 N 批无 FPM alloc 失败 |
| **M8-DP5** | C5：PHY/link 生产化（协同 T1/T2） | T1/T2 | `port/xrdp/xrdp_m3_probe_main.c`（lport 段）或 `port/drivers/phys/*` | 1–2 轮 | `link=1 speed=1000` 自主起链路；4 口可控 |
| **M8-DP6** | C6 生命周期（可选，低优先）：rmmod+insmod 安全或固化「每轮冷启」；ring/FPM/GBPM 释放 | DP2/DP4 | `port/xrdp/xrdp_m3_probe_main.c`（exit） | 1 轮（可选） | 若不做，在 runbook 固化约束即可 |

### 4.2 生产化（PHY/link、多口、netdev）— 路线 A 为唯一主线

| 包 | 内容 | 依赖 | 写域 | 板测轮 | 验收/判据 |
|---|---|---|---|---|---|
| **M8-PH1**（T1） | PHY/MDIO 根因：`phy_dump_mdio` 读 port0..3 reg0/1/9/10 对拍 boardparms `PhyId0..3`；解释 p117–p138 `link=0`；确认 port↔PHY 地址与 CFE 口（port0）风险 | 无（可先静态读 `port/drivers/phys/`、`port/drivers/lport/`） | `port/xrdp/analysis/m8-phy-mdio.md`（新）+ 必要时只读诊断参数 | 1–2 轮 | 每口 MDIO reg 值合理且与对端 link 一致；根因定位 |
| **M8-PH2**（T2） | 打开 `link_cfg=1`（需 `phy_init=1`），验证 `cfg_set(speed/duplex)`、`pause_set`、`XLMAC RX_MAX_SIZE`；先 `lport_ports=0x2`，再扩 0xf | PH1 | `port/xrdp/xrdp_m3_probe_main.c`（link_cfg 路径）+ 新 runner/logs | 1–2 轮 | 日志 `LINKCFG rc=0`；host 侧 1000Mb/s Full；ARP/ICMP 正常；`link_cfg=0` 可回退 |
| **M8-PH3**（T3） | 多口队列/调度表抽象 + 薄 netdev 准备：把 `qm_q=160+port` 等变每口表；为 netdev 定义 RX ring→NAPI 接口 | PH2 + DP3 结论（ring 语义） | `port/xrdp/xrdp_m3_probe_main.c` + `port/xrdp/analysis/m8-multiport-queues.md` | 1–2 轮 | 4 口 tx_setup/tx_test 与 RXQ 对应；队列表可查 |
| **M8-ND1**（T4） | 薄 netdev：`ndo_open/stop/start_xmit/change_mtu/get_stats64` + NAPI + carrier；TX 复用 FPM/RDD_CPU_TX；接 `br-lan`/netifd | PH3 + E1–E3 策略 + DP2 | 新增 `port/xrdp/xrdp_m3_netdev*.c/.h`（待基线冻结后命名）+ `immortalwrt` target 包/设备树（仅必要时） | 2–3 轮 | `ip link`/`ip addr`/ping/`bridge link` 通；无 WARNING；`mode=probe` 可回退 |
| **M8-EN1**（可选） | 路线 B 评估（`bcm_enet_probe` 未定义符号/首次失败点） | 仅当 PH1/PH2 在限定步数内失败或 lead 批准 | `port/enet/`、`port/xrdp/analysis/m8-enet-eval.md` | 可选 | 只评估不承诺；不替换主线 |

### 4.3 WiFi、共存与 WAN

| 包 | 内容 | 依赖 | 写域 | 板测/手机测 | 验收/判据 |
|---|---|---|---|---|---|
| **M8-WF1** | W1 wl0 ch36 吞吐测 + W2 hostapd 模板 HT/VHT/HE 与 `wmm_enabled=1` 调优 | 无 | `port/wifi/REPORT.md`、`immortalwrt/files/etc/wifi/hostapd-*.conf`（模板改动另开代码评审） | 手机测 + 板测 | wl0/wl1/wl2 DL/UL 对照表；`wifi-userland/verify.sh` 仍 PASS=243；wl1 4 并发 DL ≥203 Mbps 不退化 |
| **M8-COEX** | E1 GBPM 水位（dhd 单载 / xrdp→dhd / dhd→xrdp，`feed_entries=16384/8192/4096` 各冷启）；E2 IRQ 亲和（MSI 96–98 vs virq 36/39/40/52–54）；E3 启动顺序（是否带 `bcm_enet_probe` 同载） | 无（用 p140 ELF + insmod 组合即可，先确认 p140 镜像内含 `dhd.ko`） | `port/xrdp/analysis/m8-coexistence.md`（新）+ 新 runner/logs | 4–6 轮冷启 | 给出 `feed_entries` 默认策略、启动顺序、IRQ 亲和与 GBPM 安全水位（建议 avail≥4096）；记录 `dhd_databuf_alloc failed` 与否 |
| **M8-WF2** | W3 `msleep(2000)`→ready 化；W4 boot 自动起 dhd+start-wifi+hostapd | COEX（E3 结论） | `port/wifi/`（dhd 补丁/构建）、`immortalwrt/files/usr/sbin/start-wifi.sh`、`etc/init.d` 或 `modules.d` | 2–3 轮 | 冷启 40 s 内三 wl + 三 AP `AP-ENABLED`；boot 就绪时间 −≥1.5 s；p65 三 AP 回归 |
| **M8-COEX2** | E4 并发压测：手机 4 并发 + xrdp 小流量 30 min | ND1 + WF2 + COEX | `port/xrdp/analysis/m8-coexist-perf.md` + logs | 1–2 轮 + 手机 | 0 oops/0% ping loss/吞吐衰减 ≤10%；GBPM 不耗尽；IRQ 计数增长 |
| **M8-WAN0** | WAN/PON/SFP 只读基线归档：核查 boot 日志 `wan_serdes/auto init/PLL0_LOCK=1/RX_DSC_LOCK=0x1`；lport/PHY/GPIO/DTS 清单；阻塞表 | 无 | `port/xrdp/analysis/m8-wan-baseline.md`（新） | 0（必要时补 1 次纯日志采集） | 阻塞清单 + 后续里程碑建议；不改代码、不承诺 PON 数据面 |

### 4.4 测试台、文档与收尾

| 包 | 内容 | 写域 | 判据 |
|---|---|---|---|
| **M8-H1** | 测试台状态与 runbook 维护；每次上板前 Phase 0 检查（含 if20/if18 出口核对）；新 TAG 查重与归档 | `docs/plans/M8-harness.md`、`port/owrt-test/logs/` | 每轮 `summary`+sha 清单齐全；零 eMMC 写入三重核对通过 |
| **M8-DOC1** | 纠正 M7 文档矛盾（X1–X9）：`m7-final-status.md:40`、`M3-DESIGN.md` §29 的 TCAM 归因改为 vport SA-miss + 待证；`p141-sha256.txt` 注记 | `port/xrdp/analysis/m7-final-status.md`、`port/xrdp/M3-DESIGN.md`、`port/owrt-test/logs/p141-sha256.txt`（仅注记） | 文档与日志一致；M8 各结论回写 |
| **M8-DOC2** | 里程碑收敛：更新 `SOURCE-PREP.md` §8、分析档案索引、最终交接摘要 | `SOURCE-PREP.md`、`docs/plans/` | 新人可按 SOURCE-PREP 直接接手 |

---

## 5. 板测批次与 TAG 规划

> 编号规则：新 TAG 从当前最大 +1（已知 p141 → 首轮 **p142**）；开始前必须查重 `ls port/owrt-test/logs/ | grep '^pNNN-'`、`port/owrt-test/k618p*.{elf,dtb}`、`/mnt/c/tftproot/k618p*`。每轮必须记录镜像/ko/main.c/runner sha256 与参数原文。

| 批次 | 轮次内容 | 类型 | TAG 预段 | 预计 | 前置 |
|---|---|---|---|---|---|
| B1 | A1（tcam/def_flow 隔离）、A4（vport miss 语义）、A2（ring34=0）、A3（无 mask 压力）、A5（TX 放大/FPM 初探）、A6（PHY/link，先 LAN1） | 参数（复用 p140 ELF） | p142–p147 | 6×4–8 min | 无（A6 先确认 CFE 口安全）；board lock |
| B2 | E1 GBPM 三组/多档 feed、E2 IRQ 亲和、E3 启动顺序（是否带 enet/rdpa 自动加载） | 参数+镜像选择 | p148 起（查重） | 4–6×5–8 min | B1 之后（同板串行）或交错；p140 镜像含 dhd 需先确认 |
| B3 | W1 wl0 吞吐 + W2 模板验证 | 手机+板测 | p155 起 | 0.5 天 | 无需 xrdp 参数；需手机与宿主 L2/L3 环境确认 |
| B4 | C1+C2+C7 构建与上板（feed 修复+计数+诊断） | 改码×1 | 下一可用 TAG | 1 轮 6–10 min | modpost 审计通过；C1 增量构建 |
| B5 | C3a/C3b SA 学习开关/稳态端到端 | 改码×2–3 | 顺序分配 | 2–3 轮 | WP9 结论 + B4 回归 |
| B6 | C4 多口 TX/FPM | 改码×1–2 | 顺序分配 | 1–2 轮 | B1 A5 + T1/T2 多口 link |
| B7 | T1/T2 PHY/MDIO + link_cfg；T3 多口 | 改码/参数 | 顺序分配 | 2–3 轮 | PH1 静态预研 |
| B8 | T4 薄 netdev + br-lan | 改码×2–3 | 顺序分配 | 2–3 轮 | T3 + COEX + C1/C3 |
| B9 | W3/W4 WiFi ready/boot 自启 | 改码/镜像 | 顺序分配 | 2–3 轮 | COEX E3 |
| B10 | E4 并发压测 | 综合 | 顺序分配 | 1–2 轮 | B8 + B9 |
| B11 | C6 可选 | 改码 | 仅按需 | — | 低优先 |

> 说明：B4 起可能需要新的镜像基座（repack 68,612 B 余量）；若新 ko 增长超限，优先 `--remove-entry` 精简或走一次全量构建换更大基座（需独占锁并提前预算 `/mnt/c`）。任何全量构建/DTB 改动先评审 diff。

---

## 6. 子代理/并发模型与写域

**角色与并发度（最多 1 个板测执行者 + 若干只读/分析/手机测试）**：

| 角色 | 可并行 | 写域 | 约束 |
|---|---|---|---|
| 板测执行者（唯一） | 否（独占锁） | `port/owrt-test/p<NNN>_run.py`、`port/owrt-test/logs/p<NNN>-*`、`port/owrt-test/k618p<NNN>.{elf,dtb}`、`/mnt/c/tftproot/k618p<NNN>.*` | 串行执行 B1→…；结束必须 HA 断电 + postcheck + sha 清单；不动他人 TAG/文件 |
| 数据面代码所有者（串行） | 与只读/板测可并行，但改码与构建需持有 `port/xrdp/xrdp_m3_probe_main.c` 单锁 | `port/xrdp/xrdp_m3_probe_main.c`、`port/xrdp/m3-build*/`、`port/xrdp/xrdp_m3_probe.ko`、必要时 `gen-src*` | 同一时刻仅 1 人改 main.c；构建时先处理 `modules.order`；改码前先有静态方案，改后先离线审计（0 error/0 warning/modpost unresolved 0/vermagic） |
| 静态分析师（可 1–3 并行） | 是 | `port/xrdp/analysis/m8-*.md`（各自文件） | 不占板、不改代码；只读 vendor/stock/GPL 与日志；引用 file:line |
| PHY/netdev 所有者 | 与数据面并行时不得碰 main.c 冲突段（须先与数据面所有者串行交接 main.c） | `port/xrdp/analysis/m8-phy*.md`、未来 `port/xrdp/xrdp_m3_netdev*` | T4 新增文件应尽量独立于 main.c，接口点由 lead 评审后合入 |
| WiFi/手机测试者 | 与板测串行（共用板子）或独立 p65 基线镜像；手机侧需 `bgw320-phone-adb` 技能 | `port/wifi/REPORT.md`、`immortalwrt/files/etc/wifi/hostapd-*.conf`、`immortalwrt/files/usr/sbin/start-wifi.sh` | 改模板/start-wifi 需评审；手机测锁 BSSID/MTU1500/portproxy |
| 文档/归档 | 是 | `docs/plans/M8-*.md`、`SOURCE-PREP.md` | 每轮结束回写；不覆盖兄弟文档 |

**TAG 与文件隔离**：每个执行者固定唯一 TAG；日志/脚本/ELF 全部带 TAG；不改/不覆盖 p140/p141 及已有证据。**任何破坏性清理需用户确认。**

---

## 7. 风险登记、回滚与中止条件

| # | 风险 | 影响 | 缓解/触发条件 |
|---|---|---|---|
| R1 | **if18 设备占 `192.168.1.254` 被误操作** | 对未知设备发命令/重启 | 每次板端命令前核对出口=if20（`Find-NetRoute`）、邻居 MAC、`uname -r=6.18.69`；if20 无链路时禁止运行 `board.sh`；不自动改 Windows 路由/防火墙/禁用 if18（需用户确认） |
| R2 | **GBPM 双吃**（dhd ~16384 + xrdp feed 16383 / 32768） | dhd RX 分配失败 / xrdp 回退 / 资源耗尽 | E1 先定 `feed_entries` 策略（如 4096/2048）与加载顺序；默认不改 dhd 池百分比；E1 未过前不扩大 xrdp ring/feed |
| R3 | **不可回滚/泄漏**：rmmod 不释放 GBPM/ring、stage3 不可重入 | 同启动重载会污染结果/panic | 强制「每轮 HA 断电冷启」；runner 显式冷启；不并发上板；失败只采证后断电 |
| R4 | **repack 余量仅 68,612 B** | 新 ko 无法打包 | 新代码尽量精简；若超限，停下评估改 `--remove-entry` 或全量重建基座，不在未测基座上盲目上板 |
| R5 | **PHY/link 根因未知**（p117–p138 link=0） | 路线 A 卡住、无法可控多口 | PH1 先用 `phy_dump_mdio` 读寄存器对拍；限定 2 轮内出结论，否则启用 M8-EN1 路线 B 评估并记阻塞 |
| R6 | **A6 影响 CFE 管理口**（port0） | 失联 | 先只 `lport_ports=0x2`（LAN1）；port0 需单独批准与恢复演练；失联只 HA 断电 |
| R7 | **`rx_pkt=43007` 级量级差/读数不可信**（DQM -8、bbh_tx 12→0、ARL 几何） | 判据误读 | C7 与 C1 同轮修读数；每轮判据用多源对账（ring idx、IRQ、host 抓包、lport stats） |
| R8 | **宿主↔板 L2/L3 未通**（Windows 防火墙/portproxy、p65 记录） | 任何宿主打流/抓包/手机回传失败 | 作为 M8-COEX2 前置环境项；只改宿主配置并留档，不绕进板端代码 |
| R9 | **initramfs 体积/磁盘** | 加载失败/空间不足 | 每轮前 `df -h /mnt/c`；不删旧证据；增量改 ko 优先；必要时评审裁剪 |
| R10 | **范围蔓延** | M8 拖期 | 2.5G/SFP/PON/交换/WPA3/6G/WFD/BLOG 明确留到 M9+；WAN 只归档；W6–W8 不与主线抢资源 |
| R11 | **文档/归因漂移**（X1–X9 已发现） | 后续判断建立在错误前提上 | M8-DOC1 先纠正 M7 归因；每轮结论只认日志原文+sha |

**中止/切换门**：若 B1 的 A1/A4 显示当前 trap/路径与预期完全不符 → 暂停改码，先回到 WP9 静态；若 E1 无可行 `feed_entries` 令 dhd+xrdp 共存（dhd 持续 alloc 失败）→ 改「分时冷启」策略并升级用户决策；若 PH1/PH2 限定轮次内仍 link=0 → 路线 B 评估或改由用户决定是否投入 EXT3/PHY 深挖；若 T4 netdev 改动导致 repack 超限且全量基座未就绪 → 先交接口设计与离线构建方案，不强行上板。

---

## 8. 需用户/硬件确认的开放项（不阻塞 B1/WP9/W1 启动）

1. **if18 上的 192.168.1.254 设备是什么、是否长期在线**？是否允许在测试时临时禁用 if18 或绑定源地址（宿主网络改动）？在此之前严格按 §7 R1 核对。
2. **目标 WAN 形态**：板载 GPON BOSA 还是 SFP cage？决定 M9+ 方向；M8 不承诺 PON 数据面。
3. **5 口物理拓扑**（5 口交换 + XFI vs 4 GPHY + 1 外部 PHY）与 `eth0` 是否 WAN：影响 T3/T4 多口模型；需 DTS/boardparms/实测定稿。
4. **M8 是否允许改宿主 Windows 网络配置**（防火墙/portproxy/路由）用于宿主↔板打流与 WiFi 测速。
5. **手机测试可用窗口**（W1/W2/E4 依赖手机 adb 与锁 BSSID 流程，需按 `bgw320-phone-adb` 执行）。
6. **是否接受新镜像 TAG 与全量构建窗口**（repack 超限时）。
7. **M8 是否包含 W5–W8 深水区**（本计划默认不包含，留到后续里程碑）。
8. 全量构建/DTB 改动涉及 `target/linux/bcm6858/config-6.18` 等共享文件时，是否会与用户本地其它改动冲突（当前工作区非 git）。

---

## 9. 建议的第一周执行顺序

| 时段 | 动作 | 依赖/说明 |
|---|---|---|
| Day 1 AM | 启动 WP9（静态，2–3 个分析师并行）；M8-DOC1 纠正 M7 归因；MC/用户确认 §8 项 | 不占板；可同时确认 p140 镜像内 `dhd.ko` 存在与 runbook |
| Day 1 PM | 板测 B1 起（board lock）：p142 A1 → p143 A4 → p144 A2（每轮 4–7 min） | 上板前 Phase 0 核对 if20/MAC/uname；先跑 A1/A4 归因，再 A2 |
| Day 2 AM | B1 续：p145 A3 → p146 A5 → p147 A6（先 LAN1；与 harness 确认 CFE 口） | A2 结论决定 ring0 路线；A6 产 PHY 首测信号 |
| Day 2 PM | U 盘/手机：W1 wl0 吞吐 + W2 模板（若手机可用）；或并行做 B2/E1 第一组 | B3 与板测串行；手机环境先按技能检查 |
| Day 3 | B2 共存 E1–E3（4–6 轮）；同时启动 C1+C2+C7 增量改码与离线审计 | E1 结论冻结 `feed_entries`/启动顺序策略 |
| Day 4 | B4（C1+C2+C7）上板；PH1 MDIO 预研/首测；W3/W4 视 E3 | 根据 feed 修复结果决定 C3 设计 |
| Day 5 | B5 (C3) 预研/首版；T2 link_cfg；开始 M8-F WAN 归档 | 里程碑 M8.1 评审：确认下一阶段（C3/C4/T3/T4） |

> 所有板测轮次由**同一执行者**串行持有 board lock；每轮结束 HA off + 证据落盘 + sha 清单。计划评审与用户确认后即可把 §4 各包按写域建立 Team 任务开始执行。
