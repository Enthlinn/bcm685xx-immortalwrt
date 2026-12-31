# M8 hwaccel E5 p216 — P216-1 queue / P216-2 现场 dump / P216-3 公共尾验证

日期: 2027-01-01  
状态: 已构建并拷贝 tftproot + 路由器 /tmp/tftp；**板测已完成**（2027-01-01 02:19–03:02，结果见 §7）。  
基础: `k618p213.elf`（sha256 `0de8816b291789c933ce3159f2f7ae7492fd656bfc0b0fe0ec277809dbe2feb5`）+ `k618p216` ko
（`xrdp_m3_probe.p216.ko` sha256 `86f8aabf5071c8394503b1964d6886b792a27ced5ea5227552c3ba6824dd24a6`），
DTB 沿用 `k618p213.dtb`（sha256 `910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5`）。
构建记录见 `port/owrt-test/p216-build.txt`。

## 0. 背景（p215 六变体板测结论）
p215B1/C1/C2/F/HF/Q 全部 `m2_natc hit=30 bytes=1920`，出口 0 重写帧、无 trap、无 Oops。
`docs/plans/M8-hwaccel-e5-rootcause.md §17` 修正/结论：
- 0x2e8c 是 TCAM/GPE cmd 区，不是 L2 模板；p206 L2 ARL 转发不走 fw4。
- fw4 无 cmd=1 发帧；cmd=8 是 reorder（dest=`0x12|sub<<6`），cmd=9 是 credit 握手。
- dispatch 0x1dc0 从 packet buffer 读 `results[2]`，bit31=1 才继续；0x2674 要求
  `results[2][15:8]==1` 才进 0x278c 提交路径，否则 0x2380 释放/回环；NATC 命中只写
  `0x80000000`，fw4 内不可见写 `0x00000100` 的路径。0x278c 强制 `W0[15:7]=0x10c`。
- 0x2944 是 SPDSVC(action bit3) 分支，0x266c 在 dispatch 中 `bset r25,3` 后跳入。

## 1. p216 代码改动（`port/xrdp/xrdp_m3_probe_main.c`）
| 项 | 行号 | 说明 |
|---|---|---|
| 版本 | 106 | `m3-2026-12-31-p216` |
| `e5_queue` | 487-489 | int 默认 -1，0644；-1=沿用 `e5_tc`；0..0x1ff 接受，只取低 8 位写 flow[24]。**flow[24] 是 u8，0x10c 实写为 0x0c**；0x10c(268) 是 fw4 0x278c 的 9-bit W0[15:7] 硬编码，flow[24] 本身装不下。 |
| compose | 3000 | `fc.traffic_class=(u8)((e5_queue>=0?e5_queue:e5_tc)&0xff)`（RDD flow cache 的 byte24=queue；tc 是 flow[58] 高 3 bit，本 compose 路径始终为 0，因为 `to_lan && tx_flow>=0x100` 分支不成立且 `e5_tx_flow<=0xff`）。 |
| addfwd 日志 | 3117/3141 | 保留原字段，末尾追加 `e5_queue_req=%d queue_byte24=%#x flow_tc=%u`；`queue_byte24` 来自 `m2_natc.res[4+24]`，`flow_tc=(flow58>>4)&7`。 |
| read_state decoded | 3197 | 末尾追加 `queue_byte24=%u flow58=%#x flow59=%#x flow_tc=%u`；`m2_natc` 中 `traffic_class` 即 queue byte24 的解码值。 |
| 参数校验 | 3748 | `e5_queue < -1 || e5_queue > 0x1ff` 拒绝。 |
| `e5_dump_pb` | 3938-4142 | P216-2 现场 dump（见 §2）。 |
| 注册 | 5148 | `debugfs_create_file("e5_dump_pb", 0644, ...)`。 |
| 日志 | 2779 / 10895 / 14360 | `m2_fc cfg`、`DIAG M2`、`m2 loaded` 行末追加 `e5_queue=`，既有字段顺序不变。 |

`e5_actions=0x2000`（rdpa bit13 → ACTION_ID_SPDSVC bit3）无需新代码，p208/p210 已有通路。

## 2. `e5_dump_pb`（P216-2）
- 读取对象：runner data cores 4/5/6 的本地 packet buffer 区（`rdp_runner_core_addr[core]` + `buf*512`，buf 0..7，
  对应 image4 布局 0x000..0xfff，每项 512B）。
- 偏移：`W0..W3` = +320..335；`results[0..7]` = +352..383（`results[2]`=+360）；`contexts_list` = +384..511，
  其中 flow[24]=+408（queue），flow[58]=+442（to_lan|tc<<4|egress_cpu_vport<<7），flow[59]=+443（tx_flow）。
- 用法（文件模式 0644；lead 建议的 0200 改 0644 以同时支持 cat 与 echo 触发打印）：
  - `cat /sys/kernel/debug/xrdp_m3/e5_dump_pb`：扫描 cores 4/5/6 × bufs 0..7 中的非零 buffer，每项一行：
    `W0/W1/W2/W3/res2/W0q/W2tx/done/f24/f58/f59/txidx`；同时打印当前 `m2_natc` 元数据。
  - `echo "scan" > e5_dump_pb`：同扫描，并按行打印到 dmesg（避免 printk 单条 1024B 截断）。
  - `echo "4 2" > e5_dump_pb`：选择 core4/buf2 并输出详细两行（W0..W3、res0..7、res2 高 8 位、W0q9、
    W2tx8、W2done、ctx[0..59] 十六进制），随后 `cat e5_dump_pb` 可重复读取该选中 buffer。
- 说明：读取 live runner DMEM 是快照诊断，可能遇到 firmware 正在写某 buffer；重复读取或冷却后重读用于核对。
- 关键观察量：`results[2]` 是 `0x80000000` 还是出现 `0x00000100`/`0x0000010x`；`W0q`（W0[15:7]）；
  `W2tx`（W2[25:18]）；`W2` bit31（done）；flow[24]/flow[58]/flow[59]。

## 3. 变体与预期判据（同 p216 ko，仅 60-xrdp-m3 不同）
公共栈 = p215 A 栈（p201 基础 + arl + bridge_iso_map=0x3f + def_flow_mode=1 def_flow_sel=0
m2_flow_sel_mask=0 + ffc=1 tx_qos_map=1 e5_enable=1 e5_l2_offset=18 e5_l2_hdr_size=14
e5_l2_dst_mac=00:e0:1a:5c:24:a6 e5_l2_src_mac=20:78:52:c9:7d:3c e5_phy_egress=0 e5_tx_flow=2
e5_to_lan=1 e5_fwd_action=0 e5_qos_method=0 e5_tc=0 e5_l2_tags=-1 e5_dir=1 e5_3tup=1
e5_fill_txf1=1 e5_redirect_mode=-1 e5_ssid=0），默认 `e5_queue=-1 e5_actions=0`。

| 变体 | 与 A 的差异 | 目的 / 预期 |
|---|---|---|
| p216A | 基线 | 复核 A 仍 hit=30/bytes=1920、0 出口；命中后 `cat e5_dump_pb` 取 `results[2]`/`W0`/`W2` 落盘值。 |
| p216Q0c | `e5_queue=0x10c` | P216-1 验证 byte24 只有 8 bit：`queue_byte24=0x0c`、decoded `traffic_class=12`（0x10c 被截断为 0x0c）。若出口帧出现，说明 queue 低 8 位+某路径生效；若仍 0，排除“低 8 位 queue 不足”。 |
| p216Q1 | `e5_queue=1` | 同上，queue=1。 |
| p216Q2 | `e5_queue=2` | 同上，queue=2；与 Q0c/Q1 对比 queue 是否影响 0x2674/0x278c。 |
| p216SPD | `e5_actions=0x2000`（SPDSVC bit13→ACTION_ID_SPDSVC bit3） | P216-3：dispatch 0x266c `bset r25,3` 后进 0x2944，尝试绕过 `results[2][15:8]==1` 闸门进 0x278c。注意 p215F 虽也带 0x2000，但 `to_lan=0 tx_flow=2` 使 `tx_flow_idx=0` 且 `fill=0`；本变体 to_lan=1/fill=1/idx=0x101，用于干净复核。若出口帧出现→SPDSVC 分支可出帧；若仍 0→记录 U-A 证据。 |
| p216P | `def_flow_mode=0` | P216-3：走 pkt/non-flow 默认上下文（非 flow 分支），看是否有默认 action/rule 路径进入 0x278c；若 hit 且出口 0 → 记录 U-A。 |

所有 ELF md5/sha256 见 `port/owrt-test/p216-build.txt`；DTB 统一 `3e9ecab1...`。

## 4. 板测建议（每次冷启/换覆盖层，等待 ≥15s；hit/bytes 更新延迟 8–15s）
1. 上电加载对应 overlay，`dmesg | grep -E "p216 loaded|m2_fc cfg|e5_queue|m2_natc addfwd"` 确认：
   `m3-2026-12-31-p216 loaded`、`e5_queue=` 值、`addfwd` 行尾 `e5_queue_req/queue_byte24/flow_tc`。
2. 按 p215 命中的 DS 表流程写入测试 key（`addfwd ds ...`，沿用 p215/p216 key；overlay 默认 `e5_dir=1` 仅当无 `ds|us` token 时生效），
   从入口口发 5（或 30）个匹配 UDP，**等待 ≥15 s** 再 `cat m2_natc` 看 `hit/bytes`（p215 实测延迟 8–15 s，最长 ~300 s）。
3. 命中后立刻：
   - `cat /sys/kernel/debug/xrdp_m3/e5_dump_pb` 或 `echo "scan" > .../e5_dump_pb` + `dmesg`；
   - 若扫描到 active buffer，再 `echo "<core> <buf>" > e5_dump_pb` 取详细 res0..7/ctx[0..59]；
   - 目标口 pktmon 计数、入口 `m3lan0/m3lan1 rx`、`r2/r16/r41`、`various[80/81]`、`0 Oops`。
4. 判据：Q 变体若出现出口重写帧→queue 路径是关键；若 SPD 出现出口帧→0x278c/SPDSVC 可出帧；若全部 0 出口且 dump 显示
   `results[2]=0x80000000`（byte1 从未被置 1），则按 lead 要求把“fw4 无路径写 results[2][15:8]=1 / 无公共尾 cmd=1 发帧”
   记为 **U-A**，E5 出向转发改为寻找 0x263c 公共尾之外的 dispatcher/BBH 出帧入口。

## 5. 已知限制/风险
- `e5_dump_pb` 读 live runner 内存可能跨核/跨时刻读到不一致快照；只读，不写 DMEM。
- `flow[24]` 只有 8 bit，无法直接表达 0x10c；`e5_queue=0x10c` 日志显示截断为 0x0c，不要误判为写入 268 成功。
- `e5_tc` 与 `e5_queue` 都写 flow[24]；未设 `e5_queue`（-1）时行为与 p215 完全一致。
- `tc`(flow[58] bit4..6) 在本 compose 路径恒 0（受 `to_lan && tx_flow>=0x100` 条件限制），日志用 `flow_tc` 明示实测。
- p216P 的 `def_flow_mode=0` 可能使 addfwd 的 `forw_mode=flow` 提示不成立；仍按 hit/出口实测判定。
- 未改 p206 L2 ARL / bridge_iso_map / T-DS / T-US 代码；未 commit、未写 eMMC。


## 7. 板测结果（board-b1，2027-01-01 02:19–03:02）

### 7.1 方法与环境
- 六变体均独立 HA off 12s → 冷启 `TAG=p216<V>`（`p125_boot.py IFINDEX=20 SET_PORT=1`），booted True；六轮 dmesg 均见
  `m3-2026-12-31-p216 loaded`、`uname -r=6.18.69`、cmdline `root= rootwait ...`（零 eMMC），启动参数为
  p216 公共栈（`def_flow_mode=1 def_flow_sel=0 m2_flow_sel_mask=0 ffc=1 tx_qos_map=1 e5_enable=1 ... e5_l2_hdr_size=14`），
  仅 60-xrdp-m3 overlay 不同（A 默认 `e5_queue=-1 e5_actions=0`；Q0c `e5_queue=268`；Q1 `e5_queue=1`；Q2 `e5_queue=2`；
  SPD `e5_actions=0x2000`；P `def_flow_mode=0`）。
- 每轮流程：`ip link set m3sfp0 up` → 基线 `bbh_cnt/txflow_dump/m2_fc/rnr_dmem//proc/net/dev/e5_dump_pb` →
  `addfwd ds 192.168.1.101 10.0.0.2 12352 54332 17 0 2`（`idx=22745`）→ host if27 发 30×16B UDP（`C:\temp\m8-e3\p216-maxtest.ps1`，
  pktmon 抓 20 s，发送前 4.5 s 起抓）→ 每 1.5 s 轮询 `m2_natc read` 直到 hit≥30 → **命中后立即** `cat e5_dump_pb` +
  `echo '4 2' > e5_dump_pb`（取 res2/W0/W2/ctx）+ `bbh_cnt` → 等到发送后 ≥15.5 s 复核 hit/bytes → 完整 `post` 读取 →
  host 清理/HA off。
- **方法修正记录**：首轮 A/Q0c 用旧版脚本（先阻塞等 PS1 20 s 抓包完成才 poll，dump 已是命中后 ~29 s），缓冲被背景流量覆盖；
  已把 `p216_variant.py` 改为后台线程启动 PS1 并并发轮询，命中后立即 dump，A/Q0c 用新版重跑，下表全部为最终版数据。
- 六轮 host 清理均确认：临时 IP/路由/邻居/过滤器清空，if12=.104、if14=.171、if20=.100+.2.106、if27=.101 保持；
  HA off 全部 entity off/siblings off/board ping FAIL（W 见下表，未归零现象仍在）。

### 7.2 六变体汇总
| 变体 | 关键 overlay | addfwd 日志 `queue_byte24` | decoded `traffic_class` / 追加 `queue_byte24` | `hit/bytes` | pktmon 测试 UDP Tx/Rx/测试重写 | `bbh_cnt` +30 | `e5_dump_pb` 命中即时观测 | postcheck / HA off W |
|---|---|---|---|---|---|---|---|---|
| A（基线） | `e5_queue=-1` | `0x0` | `0` / `224` | 30 / 1920（14 s 首次读到） | 180 / **0** / **0**（背景重写 42） | 无（post [0]/[1]/[4] 各 +2–3 背景） | 命中时 active：core4 buf0/1/2 + core5 buf0，均背景缓冲（`res2=0x00000080` 或 `0x29010000`，`f24=0 f58=0 f59=0 txidx=0`）；选 4/2 为零 | 0 Oops；W=6 mA=25 |
| Q0c | `e5_queue=268`(0x10c) | `0xc`（截断） | `12` / `224` | 30 / 1920（14 s） | 180 / **0** / **0**（背景 42） | 无（+2–3 背景） | 命中时 active=2：core4 buf0/1 `res2=0x29010000`，`f24=0 f58=0 f59=0`；选 4/2 为零 | 0 Oops；W=0 mA=0 |
| Q1 | `e5_queue=1` | `0x1` | `1` / `224` | 30 / 1920（14 s） | 180 / **0** / **0**（背景 48） | 无（+2 背景） | active=2：core4 buf0 `0x29010000`、buf1 `0x00000080`；`f24=0`；选 4/2 为零 | 0 Oops；W=5 mA=21 |
| Q2 | `e5_queue=2` | `0x2` | `2` / `224` | 30 / 1920（14 s） | 180 / **0** / **0**（背景 48） | 无（+2–3 背景） | active=2：core4 buf0 `0x29010000`、buf1 `0x00000080`；`f24=0`；选 4/2 为零 | 0 Oops；W=10 mA=42 |
| SPD | `e5_actions=0x2000` | `0x0` | `0` / `224`；decoded `actions_vector_rdd=0x2000` | 30 / 1920（14 s） | 180 / **0** / **0**（背景 48） | 无（+2–3 背景） | active=2：core4 buf0/1 均 `0x00000080`；`f24=0`；选 4/2 为零 | 0 Oops；W=5 mA=21 |
| P | `def_flow_mode=0` | `0x0` | `0` / `224`；addfwd 日志 `uses pkt mode (def_flow_mode=0; NATC lookup still reached when ffc=1)` | 30 / 1920（14 s） | 180 / **0** / **0**（背景 48） | 无（+2–3 背景） | active=2：core4 buf0/1 均 `0x00000080`；`f24=0`；选 4/2 为零 | 0 Oops；W=12 mA=51 |

所有变体 `m2_natc decoded` 一致：`fwd_action=0 actions_vector_rdd=0x0（SPD 为 0x2000） to_lan=1 tx_flow=2 qos_method=0 traffic_class=0/12/1/2 phy_egress_port=0 l2_offset=18 l2_hdr_size_api=14 l2_raw_size=0 l2_tags=0 l2_header=00e01a5c24a6207852c97d3c0800...`；`control_raw=0x1e000000`；`POST_REASON` 四元组（total | 0 | 0 | r41）分别为 A 1189\|0\|0\|1148、Q0c 1125\|0\|0\|1089、Q1 1063\|0\|0\|1024、Q2 1078\|0\|0\|1039、SPD 1103\|0\|0\|1062、P 1103\|0\|0\|1067（r2/r16 均 0；r56 未单独打印/未见异常增长）。

### 7.3 关键发现
1. **P216-1（queue 8 位截断）已确认**：`e5_queue=0x10c` 在 addfwd 日志为 `queue_byte24=0xc`，decoded `traffic_class=12`；
   `e5_queue=1/2` 对应 `traffic_class=1/2`。**但 queue 取 0/1/2/12 出口仍全部 0 帧、0 重写、无 BBH +30** → 排除
   "queue 低 8 位不足/0x10c 需 9 bit" 是 0 出口的直接原因。
2. **P216-2（e5_dump_pb）**：`cat e5_dump_pb` 与 `echo '4 2'` 均工作，0644 可读可写；但在六个变体命中后即时扫描（以及 15 s 后
   二次扫描），所有 active 缓冲都是背景流量（`res2=0x29010000` 或 `0x00000080`，`W0q` 各不相同，`f24=f58=f59=txidx=0`），
   `echo '4 2'` 选中的 core4/buf2 在六轮均全 0；**从未观测到 `results[2]=0x80000000`、`0x00000100`、`byte1=1`，也从未观测到
   `f24=0x0c/1/2` 或非零 f58/f59/txidx**。自由运行/命中后 NATC 结果写入不落在 cores{4,5,6}/bufs{0..7} 的可扫描 active 缓冲中
   （或测试帧在写入 context/res2 前已被丢弃/释放），与 "命中只计 hit、未产生可观测公共尾结果" 一致。
   **注意**：`e5_dump_pb` 本身只读快照；`res2=0x00000100` 一类值未出现，不能误读 `res2_hi8=0`。
3. **P216-3 全部不通过**：SPD（`actions=0x2000`）decoded `actions_vector_rdd=0x2000`、P（`def_flow_mode=0`）NATC 仍 hit=30，
   均 0 出口、0 BBH；加上 p212/p214/p215，E5 出口失败对 queue/actions/def_flow_mode/SPDSVC/tx_flow/tc 均不敏感，按 lead 判据
   记录 **U-A**（fw4 无可见路径把 `results[2][15:8]` 置 1 / 无公共尾 cmd=1 发帧的证据继续累积；详见
   `docs/plans/M8-hwaccel-e5-rootcause.md`）。
4. **仪表小问题**：`m2_natc decoded` 末尾追加的 `queue_byte24=224` 在六轮（含 A=0）恒为 224，与 `traffic_class`（0/12/1/2）
   对不上；p216 文档说明追加值取 `m2_natc.res[4+24]`，疑似读取偏移/结果条目字段不对；判定 queue 是否生效应以
   `traffic_class`（以及 addfwd 日志 `queue_byte24=`）为准，建议 dp3b 复核该 debug 字段。
5. **其他**：六轮 dmesg 均有 14–16 条 boot WiFi `dhd`/`dev_addr_check` WARNING（`OOPSLIKE` 14–16 即来自此），无 M3 Oops/BUG/panic；
   postcheck uptime 2:09–2:34、IRQ36 619–773、uname 6.18.69、4 模块在。HA off 的 W 不归零仍在（0/5/6/10/12，与 p205/p207 等一致），
   需继续记录为电源计量异常。

### 7.4 证据路径
- 汇总：`port/owrt-test/logs/p216-<V>-summary.txt`（A/Q0c/Q1/Q2/SPD/P）
- 关键：`p216-<V>-add.txt`、`dmesg-add.txt`、`natc-hit.txt`、`natc-wait.txt`、`bbh-*.txt`、`e5-dump-hit-cat.txt`、
  `e5-dump-hit-42.txt`、`e5-dump-scan-dmesg.txt`、`e5-dump-c4b2-*`、`post1.txt`、`post2.txt`、`postcheck.txt`、`haoff.txt`、
  `host-cleanup.txt`、`capture-summary.txt`、`p216-<V>-run-console.txt`、`boot.out`
- pktmon：`C:\temp\m8-e3\p216-<V>.{etl,txt}`；串口：`logs/board-p216<V>*.log`、`/tmp/serial_p216<V>.log`
- 脚本：`port/owrt-test/p216_variant.py`（含并发 PS1 + 立即 dump 修正）、`p216_round.sh`、`C:\temp\m8-e3\p216-maxtest.ps1`

### 7.5 下一步建议
- 按 U-A 方向：继续定位 E5 公共尾/结果写回前的丢弃点（0x25b8–0x2668、`results[2][15:8]`、BBH_TX 前路径）；
  `e5_dump_pb` 可扩展扫描所有 data cores（0..6）与更多 buf，或改为抓 `results[0..7]` 写回瞬间的快照以确认测试帧是否分配了 PB。
- 复核 `e5_dump_pb`/`m2_natc decoded` 的 `queue_byte24` 读取偏移；HA 计量 W 不归零问题继续留观。
