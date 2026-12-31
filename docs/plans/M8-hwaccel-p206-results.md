# M8 硬件桥 E3b-3：p206 DS TX QOS mapper 修复板测结果

日期：2026-12-31
TAG：**p206**（冷启上板）
基线：p205（E3b-2 诊断；V1 不通）；修复见 `docs/plans/M8-hwaccel-e3b3-results.md`
产物：`k618p206.elf` 43,425,800 B md5 `9de9d47d36aa9965541c0e2a7aa10ef3`、sha256 `a7414990…989f`；`k618p206.dtb` = `k618p204.dtb` md5 `3e9ecab17c3cfdecfec12f151f0342bc`；`xrdp_m3_probe.p206.ko` md5 `a84189ba04d639c8d3c3527588336707`。tftproot / repo 产物核对一致。

## 1. 冷启与基线

- 冷启：`TAG=p206 IFINDEX=20 SET_PORT=1 timeout 280 python3 port/owrt-test/p125_boot.py`；CFE `ldt 192.168.1.100:k618p206.dtb` 7661 B、`booted True`（saved 30143 B）；串口 `uname -r=6.18.69`，cmdline `root= rootwait console=ttyS0,115200 earlycon loglevel=4 panic=10 clk_ignore_unused pd_ignore_unused`，无 mmcblk/eMMC 痕迹。
- **marker 限制**：dmesg 中 `grep -c 'm3-2026-12-31-p206 loaded'` = **0**；dmesg 最早保留行 `[17.364906] PMB sr_control...`，加载行（约 17.3x）已被 128 KB dmesg ring 覆盖；serial `loglevel=4` 不打印该 pr_info 行，serial.log 中也无 marker。板内 `/lib/modules/6.18.69/xrdp_m3_probe.ko` md5 = `a84189ba04d639c8d3c3527588336707`，与 p206 ko 完全一致；且存在 p206 新增的 `tx: qos_map` 与 `tx_qos` 日志（见 §2.1），证明运行的是 p206 代码。**无法像 p205 那样以 dmesg marker 行直接确认版本，这是本轮证据限制。**
- 链路：`m3lan0` 7d:37、`m3lan1` 7d:3c、`m3lan4` 7d:3e 均 `UP,LOWER_UP master br-lan`；`br-lan` 7d:3c，`brif` 目录含 `m3lan0 m3lan1 m3lan4 wl0 wl1 wl2`；由 3 个 LAN 口 + qos_map 3 行确认 `lport_ports=0x13`（m3lan2/3 不存在）。`m3sfp0` 初始 `DOWN/noop`，手动 `ip link set m3sfp0 up` 后 `UP,LOWER_UP carrier=1`（MAC 92:10:37:f3:5a:51），用于 if27 对照。
- 主机：if12 5Gbps (`00-E0-4C-68-00-20`)、if14 1Gbps (`00-E0-4C-68-0D-D4`, 192.168.1.171/24)、if20 1Gbps (`00-E0-1A-5C-24-A6`, 192.168.1.100/24 + .2.106/24)、if27 10Gbps (`00-16-31-F0-79-8D`, 192.168.1.101/24) 全部 Up；if20 到 `.77` 的静态邻居 20-78-52-C9-7D-3C + `.77/32` 路由维持可达，ping `.77` 3/3。
- **测试前基线**（`port/owrt-test/logs/p206-baseline.txt`）：
  - `m2_fc`: `m2_reason total=200 flow(r2)=0 unknown_sa(r16)=9 ip_flow_miss(r41)=0`；`reason[16]=9`、`reason[58]=191`。
  - `arl_dump`: `tracked=4 learn(learned=4 fail=0 skip=137 moved=0) extra=0 mcast_fwd=0 keep=4/512 add_fail=0 ...`；4 项为 vport5/0/2/1。
  - 各 netdev：m3lan0/1/4 rx=0（m3lan4 rx_drop=2），m3sfp0 down rx=0，br-lan rx=1434；dmesg `Rx#` 计数=0。
  - `diag_dump` various：`various[6]=908 (CPU_RX_FEED_RING_CONGESTION)`、`various[84]=908 (BRIDGE_FLOODING)`，**`various[80]=0`、`various[81]=0`**（仅非零项打印）。
- p206 是内置使能，没有 V0 关闭态可测；以上为四方向测试前基线。

## 2. QOS mapper 自检

### 2.1 `tx: qos_map`（dmesg，stage3 tx setup 后）

```
[   17.426377] xrdp_m3: tx: qos_map port=0 vport=1 qos_table_ptr=0 qm_q=160 tc0..7/pbit0..7->q160
[   17.426427] xrdp_m3: tx: qos_map port=1 vport=2 qos_table_ptr=1 qm_q=161 tc0..7/pbit0..7->q161
[   17.426473] xrdp_m3: tx: qos_map port=4 vport=5 qos_table_ptr=2 qm_q=164 tc0..7/pbit0..7->q164
```

- 三个口 `qos_table_ptr=0/1/2` 均 <32 且互不相同，`qm_q=160/161/164` 正确，符合文档预期。

### 2.2 `debugfs/tx_qos` 回读（**已更正：00/01/04 为正确值**）

```
tx_qos[port=0 vport=1]: tx_flow=0x101 valid=1 qos_table_ptr=0 qm_q=160 tc_q=0000000000000000 pbit_q=0000000000000000
tx_qos[port=1 vport=2]: tx_flow=0x102 valid=1 qos_table_ptr=1 qm_q=161 tc_q=0101010101010101 pbit_q=0101010101010101
tx_qos[port=4 vport=5]: tx_flow=0x105 valid=1 qos_table_ptr=2 qm_q=164 tc_q=0404040404040404 pbit_q=0404040404040404
```

- `tx_flow` valid=1、qptr=0/1/2、qm_q=160/161/164 正常；`tc_q`/`pbit_q` 字节回读为 `00/01/04` **是正确的**：`QM_QUEUE_TO_BYTE_QUEUE(q) = (q < ds_start ? q : q - ds_start)`（`port/rdpa-core/rdd/rdd_qos_mapper.c:42`，ds_start=160），故 160/161/164 → 0/1/4。**更正**：原文档预期 `a0/a1/a4` 写错了，无需修改 getter/setter 或代码。
- `diag_dump` 的 `tx_qos` 三行与 `debugfs` 一致（dmesg 快照）。

## 3. E3 跨口硬件转发主测

方法：复用 `port/owrt-test/p202_e3_cap.ps1`（Windows 侧静态邻居映射测试目的假 IP 到目标 NIC MAC，5 发 ping + 目标网卡 pktmon 抓包）；目标 IP（.224-.230）故意不配置在本机，故 host ping 本身 0/5（无 echo reply），判据以**目标网卡 pktmon 收到测试 ICMP 请求 + 入口 netdev rx 不随测试帧增长 + CPU reason 不随数据帧增长 + Rx# 不新增**为准。证据 `p206-E3-*-{report,pre-board,post-board}.txt`。

| 方向 | 入口/出口 vport | 目标 pktmon 测试 ICMP | host ping | 入口 netdev rx 变化（测试期间） | m2_fc（r2/r16/r41 不变；仅 r58 背景） | Rx# | 结论 |
|---|---|---|---|---|---|---|---|
| if14→if20 (.171→.224, DA A6) | vport1→vport2 | if20 **icmp_req=5**（src D4→dst A6 ×5） | 0/5（.224 未配） | m3lan0 **0/0→0/0**、m3lan1 **282B/4pkt→282B/4pkt**、m3lan4 0/0→0/0 | total 222→226；r2=0 r16=9 r41=0；r58 209→213 | 0 | **通过** |
| if20→if14 (.100→.225, DA D4) | vport2→vport1 | if14 **icmp_req=5** | 0/5 | m3lan1 **282B/4pkt→282B/4pkt**、m3lan0 0/0→0/0、m3lan4 0/0→0/0 | total 226→232；r2=0 r16=9 r41=0；r58 213→219 | 0 | **通过** |
| if12→if20 (.104→.226, DA A6) | vport5→vport2 | if20 **icmp_req=5** | 0/5 | m3lan4 **0/0→0/0**、m3lan1 282B/4pkt→282B/4pkt、m3lan0 0/0→0/0 | total 232→240；r2=0 r16=9 r41=0；r58 219→227 | 0 | **通过** |
| if20→if12 (.100→.227, DA 00-20) | vport2→vport5 | if12 **icmp_req=5** | 0/5 | m3lan1 **282B/4pkt→282B/4pkt**、m3lan4 0/0→0/0、m3lan0 0/0→0/0 | total 240→248；r2=0 r16=9 r41=0；r58 227→235 | 0 | **通过** |

- 每方向 `P202_CAP` 均为 `icmp_req=5 icmp_rep=0 src_mac_lines=5 dst_mac_lines=5 total_icmp_lines=6`（目标 NIC 抓到且只抓到 5 条测试 ICMP 请求；`total_icmp_lines=6` 含 1 条背景）。
- 入口 netdev 读数说明：`/proc/net/dev` 为 `rx_bytes/rx_pkts`。基线时 m3lan0/1/4 rx 均为 0/0；首个主测 pre 时 m3lan1 为 282B/4pkt（冷启后 host 管理与 ARP/管理流量，非测试帧），从第一个方向到最后一个方向 **282B/4pkt → 282B/4pkt 完全不变**；m3lan0 恒 0/0、m3lan4 恒 0/0（rx_drop=2 为基线既有）。
- **SFP vport0 对照**（`m3sfp0` 手动 up 后）：if20→if27（.100→.222, DA 8D）与 if27→if20（.101→.223, DA A6）目标 pktmon 均 **icmp_req=0**，属于 p206 未覆盖的 SFP/US 路径；期间 m3sfp0 背景 rx 5188→11737、m3lan1 rx 282→652（背景泛洪，非测试帧），`r16/r2/r41` 不变。证据 `p206-CTRL-*`。

## 4. 小流量连续性与计数复核

- `p206-small-if14-if20`（20 发）与 `p206-small-if12-if20`（20 发）及先前的 40 发（if14→if20）连续性测试：
  - if14→if20：40 发 `P202_CAP icmp_req=40`、20 发 `icmp_req=20`，MAC 行数=包数（无 MAC 改动）；
  - if12→if20：20 发 `icmp_req=20`，MAC 行数=包数；
  - 合计 **100 条测试 ICMP**（4×5 主测 + 40+20+20 连续测）全部被目标 NIC 抓到，入口 netdev 测试帧 0 增量。
- 板端计数（20 发两轮，`p206-small-*-pre/post.txt`）：
  - if14→if20：m3lan0 rx 0→0、m3lan1 rx_pkts 9→9、m3lan4 0→0；`m2_reason total 323→335`、`r2=0 r16=9 r41=0` 不变；`fpm_alloc_ok 1840→1996`、**`fpm_alloc_fail=0`**；`txp[0] sent 614→666 errors=0 alloc_fail=0 db_err=0 free_fail=0`；`Rx#=0`、`oops/WARN=0`。
  - if12→if20：m3lan0/1/4 rx 不变；`m2_reason total 335→339`；`fpm_alloc_ok 2005→2158`、**`fpm_alloc_fail=0`**；`txp[0] sent 669→720 errors=0 alloc_fail=0`；`Rx#=0`、`oops=0`。
  - 注意：`fpm_alloc_ok` 与 `m2_reason r58` 的增长来自 br-lan+WiFi 背景泛洪（见 §5.2），与测试流无关；测试期间入口 rx 无数据帧增量。
- `diag_dump` various 复核：主测后 `[6]=[84]=1192`、连续测后 `[6]=[84]=1624`（相对基线 908 的增长来自背景泛洪），**`various[80]=0`、`various[81]=0` 全程始终未增长**（仅非零项打印，故未出现）。

## 5. 异常、现象与限制

1. ~~`tx_qos` 回读 tc_q/pbit_q 与文档不符~~ **已更正**：见 §2.2；`00/01/04` 是 `QM_QUEUE_TO_BYTE_QUEUE` 减去 ds_start(160) 后的正确值，原文档预期 `a0/a1/a4` 有误，不需要代码改动；E3 硬件转发符合此映射。
2. **背景泛洪/广播量很大**：p206 启动后 br-lan 含 m3lan0/1/4+wl0/1/2；测试期间 m3lan1/m3lan0/m3lan4 的 TX 计数持续增长（`txp[1] sent=95931` 最终，`txp[0]/[4]=938`，`fpm_alloc_ok=97807` 最终，alloc_fail=0），host if20 抓包 `P202_DST_STATS rx=42k+`；`various[6]=[84]` 同步增长（908→1624）。这是 WiFi/桥泛洪背景，非 E3 测试帧；入口 netdev 无测试帧增量。
3. **吞吐对照（替代方法，非直接可比）**：未找到 lead 所述 `p187_perf`/`p202` 现成吞吐脚本（仓库仅 `p65perf-*` WiFi 工具）。用 PowerShell TcpListener（Windows if14 192.168.1.100:53211，临时防火墙规则，测后已删除）+ 板端 `dd if=/dev/zero bs=65536 count=2048 | nc 192.168.1.100 53211` 实测 board→Win **128 MiB / 13.85 s = 77.5 Mbps**（1G LAN0，背景泛洪同时存在；接收端为 PowerShell 单线程）。p187 基线（LAN1 5G，nc，无本背景）board→Win 324.1 Mbps、Win→board 649.1 Mbps。板端 busybox nc 无 listen 模式，Win→board 未测；该数字只作对照参考，不用于 E3 通过判定。
4. **SFP vport0 仍未覆盖**：if20↔if27 双向 pktmon 0，符合 e3b3 文档范围（仅 LAN lport 0/1/4 vport1/2/5）。
5. **marker 与日志覆盖**：见 §1；dmesg ring 在启动后仅保留 17.364s 以后内容，marker/启动参数不可见；`/sys/module/xrdp_m3_probe/parameters/various` 文件不存在（用 `diag_dump` 触发），这属 p205/p206 已有实现限制。
6. postcheck：`uname 6.18.69`、uptime 951.68s、`xrdp_m3_probe` 在载、brif 6 项、IRQ36=4618（39/40/52/53/54 无计数=0）、`arl_dump valid=4`、`m9_tx_fpm: alloc_ok=97807 alloc_fail=0`、txp0/1/4 sent=938/95931/938 errors=0 alloc_fail=0、`Oops/BUG/WARNING/Call Trace/lockdep=0`、`Rx#=0`；`p206-postcheck.txt`。`cat various` 路径报 `No such file` 已记录。
7. 主机清理（`p206-host-cleanup.txt`）：临时防火墙规则 `p206-tput-temp` 已删除；p202 测试邻居 .222-.230 均已为 Unreachable（无 MAC），保留基线 IP（if12 .104、if14 .171、if20 .100+.2.106、if27 .101）、if20 `.77/32` 路由与 `.77→20-78-52-C9-7D-3C` 静态邻居；无残留监听进程。
8. HA：测试前 status entity/siblings off、W=0/mA=0；结束 `hap.py off` 后 entity off、siblings off、板 ping FAIL；metering **`V=233 W=0 mA=0`**（本轮首次干净归零；`p206-ha-off1.txt`）。

## 6. 结论

1. **p206 E3 主判据全部通过**：四个方向（if14↔if20、if12↔if20）目标 NIC 各抓到 5 条测试 ICMP 请求（另加连续测合计 100 条全部抓到），入口 netdev 测试帧增量 0（m3lan0 0/0、m3lan1 282B/4pkt 恒定、m3lan4 0/0），`flow(r2)=0`、`unknown_sa(r16)=9`、`ip_flow_miss(r41)=0` 均不随数据帧增长，`Rx#=0`，`various[80]/[81]=0`。
2. **`tx: qos_map` 三行/`tx_qos` 的 qptr<32 与 qm_q=160/161/164 正确**；`tc_q`/`pbit_q` 回读 `00/01/04` 亦正确（`QM_QUEUE_TO_BYTE_QUEUE` 减 ds_start；原文档预期 a0/a1/a4 错误，已更正，无代码改动）。
3. 小流量连续性/计数正常：100 帧无丢、MAC 不改、`fpm_alloc_fail=0`、txp errors/alloc_fail=0、0 Oops/WARN/lockdep。
4. 背景 WiFi/桥泛洪很大（`txp[1] sent≈96k`、various[6]/[84]=908→1624，host if20 rx 42k+），SFP vport0 双向仍不通（p206 未覆盖）。

## 7. 证据路径

- 冷启/自检：`port/owrt-test/logs/board-p206.log`、`p206-boot-check.txt`、`p206-dmesg-head.txt`、`p206-ko-md5.txt`、`p206-loaded-grep.txt`、`p206-baseline.txt`、`p206-base-{m2fc,arl,txqos,various,netdev}.txt`、`p206-host-links.txt`
- 主测：`p206-E3-{if14-if20,if20-if14,if12-if20,if20-if12}-{report,pre-board,post-board}.txt`；SFP 对照：`p206-CTRL-{if20-if27,if27-if20}-*`；`p206-sfp-up.txt`
- 连续测：`p206-small-if14-if20-*`、`p206-small-if12-if20-*`、`p206-various-after-{main,small}.txt`
- 吞吐：`p206-tput-tx.txt`、`p206-tput-post.txt`、`p206-tools.txt`、`p206-nc-help.txt`
- 收尾：`p206-postcheck.txt`、`p206-postcheck-main.txt`、`p206-host-cleanup.txt`、`p206-ha-pre.txt`、`p206-ha-off1.txt`
- 脚本/设计：`port/owrt-test/p125_boot.py`（IFINDEX/SET_PORT）、`port/owrt-test/p202_e3_cap.ps1`、`docs/plans/M8-hwaccel-e3b3-results.md`

## 8. 建议的 Timeline note（简体中文）

p206（E3b-3 DS TX QOS 修复）板测通过：ko md5 与 p206 一致（dmesg marker 0：ring 已被 17.364s 以后日志覆盖，serial loglevel=4 不打印，由 ko md5+新 qos_map/tx_qos 证明）；`tx: qos_map` 三行 port0/1/4 qptr=0/1/2<32 qm_q=160/161/164 正确，`tx_qos` valid=1 且 `tc_q/pbit_q=00/01/04` 正确（减 ds_start，原预期 a0/a1/a4 有误，已更正）；E3 四方向 if14↔if20、if12↔if20 全通：目标 pktmon 各 5/5（连续测合计 100 ICMP 全到）、入口 netdev 测试帧增量 0、r2=0 r16=9 r41=0 不变、Rx#=0、various[80]/[81]=0；小流量 FPM alloc_fail=0、txp errors=0、0 Oops/WARN/lockdep；SFP vport0 对照仍 0（未覆盖）；背景 WiFi 泛洪大（txp1≈96k、various[6]/[84]908→1624）；吞吐替代法 board→Win 77.5Mbps（无 p187_perf 脚本，非直接可比）；主机临时规则/邻居已清、基线保留；HA off entity/siblings off、ping FAIL、W=0/mA=0；证据 `port/owrt-test/logs/p206-*`，文档 `docs/plans/M8-hwaccel-p206-results.md`。
