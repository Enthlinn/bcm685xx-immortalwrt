# M8 HW accel — p215（E5 H-B / H-C / H-E / H-F 单变量 H 阶段）

日期：2027-01-01
基线：`k618p213.elf`（p213 arl_dump + p214 ko 改动均保留）→ 本 p215 ko（版本 `m3-2026-12-31-p215`）
前情：[M8-hwaccel-e5-rootcause.md](M8-hwaccel-e5-rootcause.md) §14–§15（p214 六变体全到公共尾 `0x2638–0x2658`，无出口帧，ARRIVED-FC 已证）。
构建记录：[p215-build.txt](../../port/owrt-test/p215-build.txt)

## 1. 本轮改动（`port/xrdp/xrdp_m3_probe_main.c`）

| 项 | 行号 | 说明 |
|---|---|---|
| 版本 | 106 | `XRD_M3_VERSION "m3-2026-12-31-p215"` |
| 参数 `e5_redirect_mode` | 477 | int，默认 **-1**（不写 DMEM）；0644；合法 -1/0/1/2。0=回滚，1/2=测试值。stage3 在 cores 4/5/6 的 runner DMEM `0x1bf9` 写该值（对应 `CPU_REDIRECT_MODE`），并打印 `0x1bf8..0x1bfa` before/after。**风险**：直接写运行中固件 DMEM，可能扰动控制流；只允许 0..2，`echo 0 > /sys/kernel/debug/xrdp_m3/redirect_mode` 可回滚（或重启）。 |
| 参数 `e5_ssid` | 480 | int，默认 0，合法 0..15；写入 FC result `ssid` 字段（`fc.ssid`，flow 上下文 byte 12 低 4 位）。0644。 |
| `e5_l2_hdr_size` | 3730 | 校验上限 30→**74**（保留位写 0；14→raw l2_size=0，74→raw l2_size=60）。用于 H-B 的非零 `l2_size`。 |
| `m2_fc cfg` 日志 | 2772 | 追加 `e5_redirect_mode=%d e5_ssid=%d`（原字段顺序不变） |
| `xrdp_m3_m2_e5_compose` | 2999 | 设置 `fc.ssid = e5_ssid & 0xf` |
| `addfwd` 日志 | 3108 | 保留原字段，**追加/修正**：`flow58=%#x flow59=%#x tx_flow_idx=%#x`（取自实际 `m2_natc.res[4+58]`、`res[4+59]`；idx 按 p214 反汇编公式 `(flow58 | ((flow59&1)<<8)) & 0x1ff`）、`ssid=%u`。 |
| `xrdp_m3_p215_set_redirect_mode()` | 3322 | 仅 cores 4/5/6；校验 `rdp_runner_core_addr[core] >= ctx.xrdp_virt`；写 0x1bf9、wmb、回读；日志 `p215 redirect_mode: core=%u addr=0x1bf9 mode=%d before=%02x %02x %02x after=%02x %02x %02x`；回读不等返回 -EIO。 |
| `rnr_dmem` 固定窗口 | 3409 | 增加 `0x23a0:0x18`（H-E 二次增长探针）；header 文案同步。 |
| debugfs `redirect_mode` | 3889 / 4922 | 0200 只写，echo 单个 0/1/2；走 `xrdp_m3_m2_lock` 调同一 helper。 |
| stage3 调用 | 13666 | `e5_fill_txf1` 之后、**netdev/桥初始化之前**：`if (e5_redirect_mode >= 0) xrdp_m3_p215_set_redirect_mode(e5_redirect_mode)`。 |

其余 p203/p204/p206/p209/p210/p211/p212/p213/p214 逻辑、参数默认值与 `e5_enable` 默认值均未改；未改 `xrdp_m3_netdev.c`/`sfp_dp.c`；未提交 git。

### 关于 H-F 的实际索引公式（重要）

p214 反汇编表明 `fw4` 的 `TX_FLOW` 查表索引由 flow context 的 byte58（`to_lan` 在 bit0）和 byte59（`tx_flow`）组合，而不是简单的 `0x100 | tx_vport`。`addfwd` 新日志打印 `flow58/flow59/tx_flow_idx` 用于实测核对；`p215HF` 的 `e5_tx_flow=1`（`to_lan=1`）按该公式得 `tx_flow_idx=0x101`，且 p210/p215 基线已把 `TX_FLOW[0x101]` 置 VALID（qptr0），用于验证“H1: hit 没写 ctx[342] 导致查默认 idx 0”与“确实查了构造索引”的分界。

## 2. 参数表（新增/修改）

| 参数 | 类型 | 默认 | 取值 | 作用 |
|---|---|---|---|---|
| `e5_redirect_mode` | int | -1 | -1/0/1/2 | -1 不写；>=0 在 stage3 写 runner cores 4/5/6 DMEM 0x1bf9；1/2 为测试值，0 回滚 |
| `e5_ssid` | int | 0 | 0..15 | FC result ssid（flow 上下文 byte12 低 4 位） |
| `e5_l2_hdr_size` | int | 14 | 14..74 | 原 14..30；74→raw l2_size=60（高字节保留位写 0），用于 H-B |
| `e5_tx_flow`（既有） | int | -1 | -1/0..255 | 写入 flow byte59；配合 to_lan（flow58 bit0）与公式决定 TX_FLOW idx |
| `e5_tc`（既有） | int | 0 | 0..255 | 写 flow byte 24（queue） |
| `e5_to_lan`/`e5_actions`/`e5_fwd_action`/`e5_phy_egress`/`e5_l2_offset`/`e5_l2_tags`/`e5_dir`/`e5_3tup`/`e5_fill_txf1` | 既有 | 同 p214 | 同 p214 | 未改默认与语义 |

`e5_enable` 默认仍为 0；所有 p215 变体 overlay 均继承 p214A/p214F 的 `e5_enable=1 ...` 栈（见 §3）。

## 3. 变体与单变量矩阵（全部 base `k618p213.elf`，overlay 附加于 p215 ko）

| 变体 | 目标假设 | 相对 p214A/F 的唯一改动 | 预期解读 |
|---|---|---|---|
| **p215B1** | H-B (`l2_size=0` 导致 `0x2638` 循环异常) | p214A + `e5_l2_hdr_size=74`（raw l2_size=60） | 若 pktmon 出现 5 个重写帧/BBH 计数增长 → H-B 成立；若仍 0/5 且 rnr_dmem/BBH 不变 → H-B 大幅弱化（l2 长度不是主因） |
| **p215C1** | H-C (`CPU_REDIRECT_MODE`=0 走错分支) | p214A + `e5_redirect_mode=1` | 出现出口/轨迹改变 → H-C 成立；仍 0 → H-C 弱化；先看 `p215 redirect_mode before/after` 日志确认写入生效 |
| **p215C2** | H-C | p214A + `e5_redirect_mode=2` | 同上，探测另一模式值；C1/C2 至少一个出帧即可证分支受该模式控制 |
| **p215F** | H-E (SPDSVC 路径) | p214F（`actions=0x2000 to_lan=0 tx_flow=2 fill_txf1=0`）+ 新增 rnr_dmem `0x23a0:0x18` | 轮询 NATC hit/bytes 二次增长 + `0x23a0..0x23b7` 变化 → F 走另一分支；不变 → F 路径不发送也不改计数 |
| **p215HF** | H-F (`to_lan/egress` 索引) | p214A + `e5_tx_flow=1`（log idx=0x101，基线有效 qptr0） | 出帧 → H-F（索引/队列）方向对；仍 0 但日志 idx 与预期不同 → 查 flow58/59 构造或 `ctx[342]` 源 |
| **p215Q** | H-F extra（queue/ssid） | p214A + `e5_tc=1 e5_ssid=1` | 若只换 queue/ssid 出帧 → 说明尾消费了这些字段；仍 0 → 问题在其前（ctx 索引/redirect/msg body） |

**关键观察点（每次冷启后）**：
1. `dmesg | grep -E 'p215|m2_fc cfg|m2_natc addfwd|m2_natc|redirect_mode'`，记录 `e5_redirect_mode`、`e5_ssid`、`flow58/flow59/tx_flow_idx`、`l2api/l2raw`。
2. `echo 5 > /sys/kernel/debug/xrdp_m3/m2_natc` 后等待 ≥360s（NATC hit/bytes 更新延迟 8–15s，p214 观测到最长约 300s），再看 `hit/bytes`。
3. 目标口 pktmon：`if14`/`if20` 各自抓 5 个（源 if14=192.168.1.171 → dst 10.0.0.2；或 if20 10.0.0.1 → 10.0.0.2）；记录是否收到 DA=`00:e0:1a:5c:24:a6`、SA=`20:78:52:c9:7d:3c` 的 L2 重写帧。
4. 入口 rx（`m3lan0/m3lan1`）、`m2_reason` r2/r16/r41、`Rx#`、`various[80/81]` 不增；0 Oops。
5. 任何 C1/C2 测试失败：`echo 0 > /sys/kernel/debug/xrdp_m3/redirect_mode` 回滚（或直接重启）；不要把 DMEM 写入当作永久状态。

## 4. 构建产物（详见 p215-build.txt）

- stripped ko：`port/xrdp/xrdp_m3_probe.p215.ko`
  - 1,793,016 B，md5 `9b29a6b01d852eb81f1fb49b272056c6`，sha256 `5b9f70fdeac04957630450b89114edd795d69d1317ea00510d5b6e2b958d5db9`
  - 未 strip 原件 `port/xrdp/m3-build/xrdp_m3_probe.ko` 7,153,536 B，md5 `28a3a3309f80b98a14efe19cfde267a8`，sha256 `83ba361dcb41b67f536fe927176f55a3787f6443b43a52c12df72d93a7cbb181`
- 源码 `port/xrdp/xrdp_m3_probe_main.c` sha256 `0c4bf6315f58d69d2dc627854d392c9c5aeaf9d3b7225212a184a27b781170de`
- 六 ELF 各 43,425,800 B；DTB 各 7,661 B sha256 `910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5`（= k618p213.dtb）
- 六个 ELF 的 md5/sha256/raw/padded/slack 见 p215-build.txt；回读嵌入 ko sha 均等于 stripped ko，嵌入 overlay 等于各自 overlay 文件，entries=801/real=800 不变。
- 已拷 `/mnt/c/tftproot/k618p215{B1,C1,C2,F,HF,Q}.{elf,dtb}`（cmp 通过）；已拷路由器 `192.168.6.2:/tmp/tftp/`（远端 md5 一致；为腾空间删了自家旧 p214A/B/C/D ELF+DTB，p214F/F2 及 p213 保留）。

## 5. 风险与未决

- **H-C DMEM 写入风险**：写活固件 0x1bf9 可能使 runner 行为异常（包括 RX/TX 停或需重启恢复）；写入范围仅 1 字节、值限 0..2，helper 校验映射并回读，debugfs 提供 0 回滚。C1/C2 仅用于单变量诊断，不建议常态开启。
- H-B 的 `l2_hdr_size=74` 会把 `l2_hdr_offset..+14` 之外当作 header 长度 74（raw size=60），依赖固件对 l2_size 与 payload 的边界处理；若固件按 60 字节访问越界，可能出现 dropped/异常而非正常发送——这本身也属于 H-B 诊断信息，但需关注 Oops/计数异常（最大风险为固件异常，重启恢复）。
- 尚未在板验证任何 p215 变体（本任务禁止上板）；板测由 board-b1 执行。若全部变体仍 0 出口，下一优先是 H-A（flow 版 `cmd=8` 消息体/不可见操作数）与是否存在 canonical copy / 其他 flow 索引。
- `m2_natc` 的 `del`/同 key 重加已知缺陷仍存在，未改。
- p215 只改诊断/单变量开关；未修复 E5 本身，p207/p209 E5 默认关闭，L2 桥/离线卸载行为不应受影响（所有新参数默认 -1/0）。

## 6. 板测结果（2027-01-01 00:23–01:30，board-b1）

### 6.1 执行与基线

- 六个 ELF/DTB 从 `/mnt/c/tftproot/k618p215{B1,C1,C2,F,HF,Q}.{elf,dtb}` 冷启（每轮独立 HA off→on→CFE `set_port 1`→`ldt`→`r`，TAG=`p215<V>`，实际文件名与 lead 给定逐一一致）；六轮 boot 均见 `m3-2026-12-31-p215 loaded`，`uname -r=6.18.69`、cmdline `root=`、无 eMMC 痕迹。
- 六轮 `m2_natc addfwd: dir=ds tbl=0` 均 `rc=0 idx=22745 mode=e5_fwd vport=0 tx_vport=2`（`key16=800000113040d43cc0a801650a000002 res16=00000000000000000000000000000000`）；if27 发 30×16B UDP（12352→54332）均在 ~17 s 读到 **hit=30 bytes=1920 control_raw=0x1e000000**，365 s 后仍 30/1920。
- pktmon 全 NIC 六轮完全一致：测试 UDP **Tx(layer hits)=180 行、Rx=0**；测试重写帧 **=0**（总“SA=20-78-52-C9-7D-3C”重写帧 B1 42 / C1 42 / C2 36 / F 48 / HF 42 / Q 36，全部为 host IPv6 NA/DNS 背景，`test_udp=0`）；`bbh_cnt`（read-clear）hit 窗口 [1]=27–32，365 s 后 [1]=462–507（背景速率），**无 +30**；[2]/[3] 恒 0，`pddrop/stsdrop/msgdrop/lenerr/aggrlenerr/flshpkts` 全 0；`m2_reason r2=0 r16=0`（r41 1454–1603 背景）。→ 六变体出口仍全为 0。

### 6.2 逐变体关键字段

| 变体 | overlay / 关键 cfg | addfwd 日志 `flow58/flow59/tx_flow_idx` | decoded | hit/bytes | 1bf8 / 回滚 | bbh[1] base→hit→post | postcheck / HA off |
|---|---|---|---|---|---|---|---|
| **B1** | `e5_l2_hdr_size=74`；`tx_flow=2 to_lan=1 actions=0 redirect=-1` | `0x1 / 0x2 / 0x1`；`l2api=74 l2raw=60` | `l2_hdr_size_api=74 l2_raw_size=60` | 30/1920；post 30/1920；0 出口 | 1bf8 全 `00 00 00` | 95→35→462 | OOPSLIKE14 IRQ36=945；W=0 mA=0，siblings 全 off |
| **C1** | `e5_redirect_mode=1`；`tx_flow=2 to_lan=1 actions=0` | `0x1 / 0x2 / 0x1` | `to_lan=1 tx_flow=2` | 30/1920；post 30/1920；0 出口 | 写入 `core4/5/6: 00 00 00→00 01 00`；464.88s `echo 0` 回滚 `00 01 00→00 00 00` | 63→28→507 | OOPSLIKE16 IRQ36=950；W=12 mA=47，switch_p_7_1=on |
| **C2** | `e5_redirect_mode=2`；`tx_flow=2 to_lan=1 actions=0` | `0x1 / 0x2 / 0x1` | `to_lan=1 tx_flow=2` | 30/1920；post 30/1920；0 出口 | 写入 `core4/5/6: 00 00 00→00 02 00`；467.99s 回滚 `00 02 00→00 00 00` | 179→28→496 | OOPSLIKE16 IRQ36=1086；W=13 mA=55，switch_p_7_1=on |
| **F** | `e5_to_lan=0 e5_actions=0x2000`；`tx_flow=2 redirect=-1` | `0x0 / 0x2 / 0x0`；`l2api=14 l2raw=0` | `actions_vector_rdd=0x2000 to_lan=0 tx_flow=2` | 30/1920；post 30/1920；0 出口 | 1bf8 全 0；0x23a0..0x23b7 core4/5/6 在 t=3..185s 每 ~17s 轮询均全 0 | 64→27→489 | OOPSLIKE14 IRQ36=976；W=12 mA=51，switch_p_7_1=on |
| **HF** | `e5_tx_flow=1`；`to_lan=1 actions=0 redirect=-1` | `0x1 / 0x1 / 0x101`；`l2api=14 l2raw=0` | `to_lan=1 tx_flow=1` | 30/1920；post 30/1920；0 出口 | 1bf8 全 0；TX_FLOW[0x101] `valid=1 qptr=0 raw=0x80` | 93→32→468 | OOPSLIKE16 IRQ36=985；W=12 mA=51，switch_p_7_1=on |
| **Q** | `e5_tc=1 e5_ssid=1`；`tx_flow=2 to_lan=1 actions=0 redirect=-1` | `0x1 / 0x2 / 0x1`；`tc=1 ssid=1` | `traffic_class=1` | 30/1920；post 30/1920；0 出口 | 1bf8 全 0 | 78→30→499 | OOPSLIKE16 IRQ36=953；W=12 mA=51，switch_p_7_1=on |

- 六轮 BASE CFG 均 `ffc_param=1 def_flow_mode=1 def_flow_sel=0 e5_enable=1 m2_flow_sel_mask=0x0 e5_l2_dst_mac=00:e0:1a:5c:24:a6 e5_l2_src_mac=20:78:52:c9:7d:3c`，`m2_natc` read 均 `valid=1 hit=0 bytes=0`（add 前后一致）。
- 六轮 `dmesg` 均见 `m2_natc addfwd: ingress vport=0 default flow forw_mode=flow ready (...)`；C1/C2 的 `p215 redirect_mode` 行：core4/5/6 写入 after=`00 01 00`/`00 02 00`，回滚 after=`00 00 00`。B1/F/HF/Q 见 `cpu_redirect_mode=off (-1); image4 0x1bf9 untouched readback=0`。
- postcheck（`p215_<V>_postcheck.sh`）：uname 6.18.69、cmdline `root= rootwait console=ttyS0,115200 earlycon root...`、4 模块均在、uptime 7–8min、IRQ36 945–1086；`OOPSLIKE` 14–16 全为 boot 阶段已有 WiFi `dhd`/`dev_addr_check` WARN（`wl_inform_single_bss`、`wl_cfg80211_event`、`wl_set_wsec_info`、`dev_addr_check`），无 M3 Oops/BUG/panic/softlockup。
- HA off：entity off、board ping FAIL、siblings `switch_p_7_1=on`（C1/C2/F/HF/Q）或全 off（B1）；metering B1 `V=234 W=0 mA=0`，C1 `W=12 mA=47`，C2 `W=13 mA=55`，F/HF/Q `W=12 mA=51`（既有插座计量/联动波动）。Windows 基线未变（if12 .104、if14 .171、if20 .100+.2.106、if27 .101）；临时 10.0.0.2/32 路由与 if27 `.77` 邻居已清（`Get-NetRoute` 空），if20 的 `.77` Permanent 邻居保留为基线。

### 6.3 判据与结论

- **H-B（l2_hdr_size=74）**：固件接受 cfg、decoded `l2_hdr_size_api=74 l2_raw_size=60`，addfwd 成功、hit=30，但出口 0、BBH/drop 无异常、无 Oops → 长 L2 不是唯一阻塞，且**未出现越界崩溃/丢包灾难**，H-B 大幅弱化。
- **H-C（redirect_mode=1/2）**：DMEM `0x1bf9` 写入与回读生效（`00 01 00`/`00 02 00`），`echo 0` 回滚成功；hit=30 仍 0 出口 → H-C 弱化/基本排除。
- **H-F（tx_flow=1）**：日志证实 `TX_FLOW_IDX = 0x100 + tx_flow = 0x101`，该槽 `valid=1 qptr=0 raw=0x80`，仍 0 出口 → H-F 索引/槽位方向排除。
- **F（to_lan=0 + actions=0x2000 + 0x23a0 窗口）**：decoded `actions=0x2000 to_lan=0` 生效；3 min 每 ~17 s 轮询 `hit=30` 恒不变，`0x23a0..0x23b7` 全 0，无二次 hit/无计数变化 → 尾路径不发送、也不改写计数，H-E 进一步弱化。
- **Q（tc/ssid）**：decoded `traffic_class=1`、cfg `e5_tc=1 e5_ssid=1` 生效，仍 0 出口 → 尾消费字段不是卡点。
- **总判据**：六变体（含 p214 的 prefill actions/TTL/SPDSVC/INVALID 负对照）全部 hit=30 且 0 出口、BBH 无 +30、无 Oops；与 p214 一致，**失败不在 L2 header 长度、DMEM redirect、TX_FLOW 索引/预填、actions handler、to_lan 或尾字段，而在六者共享的公共路径/尾门**（与 p214 报告“分派前/公共闸”结论一致）。建议后续优先按 H-A 方向（flow 版 `cmd=8` 消息体/不可见操作数、canonical copy、其他流索引/队列 0xe 映射）继续；不建议常态开启 C1/C2 写活固件。

### 6.4 日志索引

- 板端/主机日志：`port/owrt-test/logs/board-p215{B1,C1,C2,F,HF,Q}*.log`、`/tmp/serial_p215*.log`、`p215-<V>-{baseline,summary,post,postcheck,dmesg-*,haoff,host-cleanup,f-poll}.txt`、`p215-run-all.log`。
- pktmon：`C:\temp\m8-e3\p215-<V>.{etl,txt}`、`p215-C1-C2.etl`。
- 脚本：`port/owrt-test/p215_variant.py`、`port/owrt-test/p215_round.sh`（测试辅助，未改驱动/未 commit）。
