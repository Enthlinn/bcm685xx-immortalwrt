# M8 DP4-TX：p192 实现、审计与板测说明（含 p194 修订）

日期：2026-12-31（p194 修订：2026-12-31）
版本：`m3-2026-12-31-p194`（本文 §1–§8 为 p192 原始记录，p194 修订见 §9；版本/源码已升 p194）

> p194 修订摘要：`m3-2026-12-31-p194`；`port/xrdp/xrdp_m3_probe_main.c` 11814 行，sha256 `f19255f01450f48650aa4c32302cdb61ec13a76b3e2f575deed798bcb0849e03`；新增 `port/owrt-test/p194_build.py`、`p194_run.py`、`p194_overlay/`、`p194m_overlay/`、`p194-build.txt`；产物 `k618p194.elf/.dtb`、`k618p194m.elf/.dtb`。p190/p191/p192/p192m 及更早产物未改。
基线：p190 LAN 镜像（`k618p190.elf` / `k618p190.dtb`）+ p191 `bcm_lport_phys.ko`（板测已验证）
改动文件：仅 `port/xrdp/xrdp_m3_probe_main.c`（11733 行，sha256 `1f22a0e3fc826e66282fa50d1ad1756abba8e28662486b97b7ca55730d082dd9b`）
新增文件：`port/owrt-test/p192_build.py`、`port/owrt-test/p192_run.py`、`port/owrt-test/p192-build.txt`、本文档
未改动：`gen-src/`、`work/m9-build/`、p188/p189/p190/p191 及更早产物、p190 overlay 全部原始文件

## 1. 目标与范围

DP4（TX 路径可运营性）在 DP3b（ARL / DA 命中）之后的增量，只做 **CPU 主动发帧** 与可观测性：

1. 修复 `xrdp_m3_tx_frame_port()` 的分配/投递并发与错误统计，使其可由 netdev 与调试入口共用。
2. 增加 debugfs `xrdp_m3/m9_tx_test`（写：从指定 lport 发 N 帧 ARP 请求）与 `xrdp_m3/m9_tx_fpm`（读：FPM/驱动 SW 快照；**实际不含 BBH_TX 段**，BBH_TX 只在 `m9_tx_test` 前后差值与 `DIAG bbh_tx` 中输出，见 §4.2/§9），用于板测在不依赖对端主机发包的情况下触发并核对 DS 路径。
3. 增加 TX 统计（每端口 + 全局）与卸载时打印，保证分配失败、doorbell 失败、释放失败可计数、不 panic、不泄漏。
4. 保持 p191 netdev LAN 行为不变（默认 `DBG_TX_CMD=''` 时新代码路径零调用；debugfs 仅增加目录/文件）。
5. 不新增 module 参数；`60-xrdp-m3` 保持 p190 原样（`stage=3 enable_writes=1 lport_ports=0x13 nd_lport_mask=0x13 netdev_mode=1 diag=0`）。因此不需要 p192 overlay。

不作承诺：不实现 scatter-gather / 多 FPM buffer、不实现 TX checksum/GSO/VLAN offload、不实现硬件队列暂停/反压、不保证 FPM 耗尽时的重传；这些列为审计发现与后续项。

## 2. 与 p191 的默认等价性

- 默认 `netdev_mode=1`、其余参数不变；p192 与 p191w（p190 base + p191 lport + p191 xrdp）在默认配置下都走同一 `xrdp_m3_tx_frame_port()` 数据路径和 `nd_lport_mask=0x13` 网口创建/NAPI/LPORT bring-up。
- `xrdp_m3_tx_frame_port()` 字段语义、doorbell、descriptor 与 p191 一致；新增仅：`spin_lock_irqsave` 串行化 FPM 分配/拷贝/门铃、错误计数、返回码保持（成功 0，非法参数 `-EINVAL`，分配 `-ENOMEM`，doorbell 失败原错误码）。
- debugfs 仅在 `stage=3` 成功且 `netdev_mode=1` 时创建；默认无写操作，无后台轮询/定时器。卸载时删除目录并打印统计。
- 新增 `pr_info` 只在 debugfs 写/读、卸载统计时出现，不影响 LPORT/ARL 日志行。
- p192 复用 p191 `bcm_lport_phys.ko`（sha `ab17a5c4…ba4a`）而不是 p190 自带旧版；这是 p191 与 p192 的共同硬件依赖，p192 未重新编译/修改 lport 源码。

## 3. 改动行号清单（`port/xrdp/xrdp_m3_probe_main.c`）

| 行号（约） | 内容 |
|---|---|
| 101 | `XRD_M3_VERSION` 升为 `m3-2026-12-31-p192` |
| 33–34 | 新增 `#include <linux/debugfs.h>`、`#include <linux/uaccess.h>` |
| 1322–1334 | `struct xrdp_m3_tx_port` 增加 `alloc_fail/db_err/free_fail`；`txp[]`、全局计数 atomics、`xrdp_m3_tx_frame_lock`、debugfs 状态 |
| 2055–2193 | `xrdp_m3_tx_frame_port()`：参数检查；spinlock 保护 FPM alloc/copy/desc/doorbell；失败路径正确释放 buffer；新增统计；`tx_diag` 打印保持原样 |
| 2195–2350 | `xrdp_m3_tx_setup()` 不变（使用 runtime `qbase=drv_qm_get_ds_start()`、flow/vport=port+1、queue=160+port、bbh=port、sched=port、quantum=255） |
| 2349–2397 | `xrdp_m3_tx_send_test()` 恢复为 p191 原逻辑（60B ARP，仅 `tx_test>0` 且非 netdev 时运行） |
| 2399–2470 | `xrdp_m3_fpm_snapshot()` / `xrdp_m3_fpm_format()`：读取 FPM pool1/pool2 统计、pool1 xon/xoff 阈值与驱动 SW 统计（**不读 BBH_TX**；BBH_TX 仅在 `m9_tx_test` 前后读） |
| 2470–2490 | `xrdp_m3_dbg_tx_fpm_read()`（0444，`m9_tx_fpm`） |
| 2490–2696 | `xrdp_m3_dbg_tx_test_write()`（0200，`m9_tx_test`）：参数校验、framing、锁内发送、前后快照、SW/BBH_TX/FPM 日志 |
| 2698–2748 | file_operations、`xrdp_m3_debugfs_init()`（创建 `/sys/kernel/debug/xrdp_m3/` 及两个文件）、`xrdp_m3_debugfs_exit()` |
| 11526–11540 | `init` case 3：`xrdp_m3_netdev_init()` 成功后，若 `netdev_mode` 则 `xrdp_m3_debugfs_init()` |
| 11581 | `init` 失败/退出路径顶部调用 `xrdp_m3_debugfs_exit()` |
| 11684–11695 | 卸载时打印 `tx exit fpm:`、每端口 `tx exit port=` 统计 |

## 4. Debugfs 接口（板测命令）

前提：`insmod` 参数 `stage=3 enable_writes=1 netdev_mode=1 ...` 且初始化成功。dmesg 应出现：

```
xrdp_m3: debugfs: /sys/kernel/debug/xrdp_m3/m9_tx_test (write, netdev_mode=1) and m9_tx_fpm (read-only) ready
```

### 4.1 `m9_tx_test`（root 写）

格式：`echo "<port> [count [len [batches]]]" > /sys/kernel/debug/xrdp_m3/m9_tx_test`

| 参数 | 范围 | 缺省 | 说明 |
|---|---|---|---|
| port | 0..4 | 必填 | lport（vport=port+1，qm_q=160+port）；须 `txp[port].ready=1` |
| count | 1..1000 | 1 | 每批帧数 |
| len | 60..1522 | 60 | 以太网帧长度（含 14B 头）；帧内容为 ARP request（src=nd_mac 或 lport MAC，dst=ff:ff:ff:ff:ff:ff） |
| batches | 1..1000 | 1 | 批次数；`count*batches <= 100000` |

校验失败返回 `-EINVAL` 并 `pr_err` 明确原因；`netdev_mode=0` 返回 `-EPERM`；端口未 ready 返回 `-ENODEV`；kmalloc 失败 `-ENOMEM`。成功返回写入字节数（不代表所有帧都发送成功，实际 sent/failed 见日志）。

日志（`dmesg | grep dbg_tx_test`）：

```
xrdp_m3: dbg_tx_test start: port=1 vport=2 qm_q=161 count=10 len=60 batches=1 src=... dst=ff:ff:ff:ff:ff:ff
xrdp_m3: dbg_tx_test result: port=1 ready=1 qm_q=161 requested=10 attempted=10 sent=10 failed=0 stop_rc=0
xrdp_m3: dbg_tx_test sw: port_delta[...] port_total[...] global_delta[alloc_ok=... alloc_fail=... free_ok=... free_fail=...] global_total[...]
xrdp_m3: dbg_tx_test bbh_tx[1]: srampkt_d=... ddrpkt_d=... srampd_d=... ddrpd_d=... pddrop_d=... stsdrop_d=... msgdrop_d=... lenerr_d=... aggrlenerr_d=... getnextnull_d=... stscnt_d=... msgcnt_d=... flshpkts_d=...
xrdp_m3: dbg_tx_test fpm[1]: avail=... (before=...) low_wtmk=... pool_full=... ovrfl=... undrfl=... invalid_frees=...
xrdp_m3: dbg_tx_test fpm[2]: ...
xrdp_m3: dbg_tx_test fpm[pool4-active]: dpi_buf_size=2048 => frames<=2048 use pool4; pool4_avail=UNKNOWN (...) pool1_xon_xoff rc=... xon=... xoff=...
```

例：`echo '1 10 60' > /sys/kernel/debug/xrdp_m3/m9_tx_test`；`echo '0 1 60 3' > ...`（3 批各 1 帧，便于抓包/日志）；`echo '4 5 100' > ...`。

指标判读：
- `result sent=count*batches, failed=0`：驱动成功完成 alloc/copy/doorbell/free。
- `bbh_tx[port]` 的 `srampkt`/`ddrpkt`/`msgcnt`/`flshpkts` 增量反映 BBH TX 侧计数（不同帧长走 SRAM/DDR，可能只动其中一类）；`msgdrop/stsdrop/lenerr` 非零表示硬件侧丢弃/错误。
- `fpm[1]/fpm[2]` 为对应 FPM pool 可用 token 变化；`invalid_frees`、`pool_full`、`ovrfl/undrfl` 可辅助判断泄漏/耗尽。
- **pool4 没有只读 STAT 寄存器**（仅有读写触发式 ALLOC_DEALLOC），代码不读取它，故 `pool4_avail=UNKNOWN`。M8 `fpm_buf_size=2048`，60..1522 帧全部走 pool4，因此 `fpm[1]/[2]` 变化预期为 0 属正常，不可据此判定失败；判断以 `sw sent/failed` + `bbh_tx` + 外部抓包/对端响应为准。
- BBH_TX 计数器为读清（read-clear）语义（见 RDD 文档），读取快照会清掉累计值，因此快照前后差值反映两次读之间的事件；不要与另一个读线程并发比较。
- p194 起 `bbh_tx[...]` 打印硬件 BBH block 索引并附 `lport=`：lport0→block4（XLMAC1 RGMII）、lport4→block0（XLMAC0 10G）、lport1..3→block1..3；`start` 行同时打印 `bbh_blk`、`src_from`、`board_ip_from`。

### 4.2 `m9_tx_fpm`（只读，0444）

`cat /sys/kernel/debug/xrdp_m3/m9_tx_fpm` 实际输出若干行 `xrdp_m3: m9_tx_fpm:`：runtime `dpi.fpm_buf_size`、`pool_cfg_get`、pool1/pool2 STAT、pool4 `active_pool_avail=UNKNOWN` 与 pool1 xon/xoff、SW `fpm_alloc_ok/alloc_fail/free_ok/free_fail`、每个有效 `txp[i]` 的 sent/errors/alloc_fail/db_err/free_fail。**没有 BBH_TX 段，也不会读清 BBH_TX 计数**；BBH_TX 观测请用 `m9_tx_test` 的 `bbh_tx[...]` 差分行或 `DIAG bbh_tx`。

## 5. 审计（硬编码/魔数/语义风险）

1. **硬编码寄存器地址 `0x82241e00`**（`main.c:2151`）：p191 遗留的 TX flow table 回读窗口（`+0x100+vport`），仅用于打印 `flow[...]` 调试，不参与 TX 功能；SoC 固定映射，风险低。另一个 `0x82242340`（RNR 阈值，p191 已有）同样只读/调试。未新增硬编码基地址。
2. **端口/vport/queue 映射**（p194 实际行号见 §9；p192 约 2055–2193）：`port 0..4 -> vport=port+1, qm_q=160+port, bbh_channel=port, sched=port`。与 CFE 参考实现（`dev_bcm63xx_eth_impl3.c`：6858B0 上 queue 0↔4 交换、quantum=1）不完全一致；p189/p191/p192 实测 port0/1/4 均可发帧且 netdev 流量通过，故保持数据面映射不改。**p194 已查明 p192 的 “BBH 0↔4 对调”是诊断读索引问题而非数据面问题**：`rdpa_emac_to_bb_id_tx[]` 将 emac0→BB_ID40(XLMAC1 RGMII)=BBH block4、emac4→BB_ID32(XLMAC0 10G)=BBH block0，CFE `normal_viq=(bbh==0||bbh==4)?4-bbh:bbh` 同样表明物理映射为 lport0↔block4 与 lport4↔block0；`m9_tx_test` 原先用 `ag_drv_bbh_tx_debug_counters_get((u8)port)` 错读了相反 block，p194 改为按 hardware block 读取并打印 `lport=`（详见 §9.2）。
3. **descriptor `lan=1` 与 `wan_flow_source_port=port+1`**（p192 约 2089–2095）：按 vendor LAN/switch egress 语义；对 port0（WAN 角色口）同样置 `lan=1, flow=1`。CFE 参考路径这两字段为 0，但 p191/p192 实测 port0 可发（p192m 全口 sent=requested），保留。
4. **`xrdp_m3_tx_frame_lock` 保护范围**：覆盖 FPM 分配/拷贝/descriptor 构造/doorbell/失败释放。`tx_diag` 的 `DIAG QM_PD_INDIRECT_CTRL` 寄存器读取放在解锁后（只读诊断，可能看到并发发送后的最新状态，可接受）。debugfs 读统计/快照不加锁（原子读/快照），属于观测接口，允许轻微不一致。
5. **netdev xmit 遇错行为**（`xrdp_m3_netdev.c:341`）：`xrdp_m3_tx_frame_port()` 失败时仅 `tx_errors++` 并返回 `NETDEV_TX_OK`，skb 被释放，不重试/不反压；极端 FPM 耗尽会丢包。符合当前 best-effort 设计，已记录，不在 DP4 改动。
6. **Frame 长度/线性化**：`m9_tx_test` 用 `kmalloc(1522)` 单缓冲构造 ARP 请求（60B 起），不处理非 ARP/多 buffer；netdev 路径要求 skb linear 长度 `<=1522`（`XRD_ND_MAX_FRAME` 14+1500+8），超长在 netdev 层 drop 计数。无 GSO/TSO/checksum offload，VLAN 标签作为普通以太网负载透传（需调用方自行插入/剥离）。
7. **FPM 统计读取**：使用只读的 `pool_stat_get` / `pool2_stat_get` / `pool1_count_get` / `pool2_count_get` / `pool1_xon_xoff_cfg_get`；未触碰触发性 ALLOC_DEALLOC 读取。若某 API 返回非 0 则对应字段打印 unavailable，不影响其他字段。编译期结构体字段来自 `PON_6858 .../rdp_drv_fpm.h` 与 `xrdp_drv_fpm_ag.h`，已 0 warning 通过。
8. **debugfs 生命周期**：`init` 只在 `stage=3` 且 `netdev_mode=1` 时创建；`init` 其他 stage 失败不创建；`exit` 顶部无条件 `xrdp_m3_debugfs_exit()`（空目录安全）。并发卸载时 `xrdp_m3_dbg_removing` + mutex 防止写入 use-after-free；正在进行的 write 持有 mutex，卸载等待其结束再删除目录并释放模块（debugfs 文件 fops 持 module ref）。已确认 6.18 `debugfs_remove_recursive` 映射为 `debugfs_remove`，不需要额外符号。
9. **内存/泄漏**：`m9_tx_test` 的 `frame` 在函数尾部 `kfree`；所有提前返回均在其分配前（分配失败返回 -ENOMEM）；`xrdp_m3_tx_frame_port` 在 doorbell 失败路径调用 `drv_fpm_free_buffer`，成功/失败释放计数均已接线。卸载打印 `free_ok/free_fail` 可核对。
10. **日志长度**：单行 `dbg_tx_test ...` 最长约 500B（sw/bbh_tx 行），小于串口控制台 1024B 截断阈值；`m9_tx_fpm` 输出约 600B。仍建议板测同时保留 `dmesg` 文件。

## 6. 构建与产物（详见 `port/owrt-test/p192-build.txt`）

- 编译：`xrdp_m3_probe.ko` 未 strip 6,758,096 B（`m3-build/`），`BUILD_RC=0`、主文件 warning=0、modpost 无 unresolved（仅既有 `missing MODULE_DESCRIPTION` 警告）；`nm -u` 149 行，debugfs 符号由内核导出。
- strip：`aarch64-openwrt-linux-musl-strip --strip-debug` → `port/xrdp/xrdp_m3_probe.p192.ko` 1,679,416 B，sha256 `d02b4467a74a215bd118150b683c31503bac8b0fc4098abccedf89e7ac4f2767`。
- repack：`p192_build.py`，base `k618p190.elf`（sha `9ebb1735…a66f`），dtb=`k618p190.dtb`（sha `910816d4…29c5`），嵌入 `xrdp_m3_probe.p192.ko` 与 `bcm_lport_phys.p191.ko`（sha `ab17a5c4…ba4a`）；`k618p192.elf` 43,425,800 B sha256 `70f7f1df…a360` md5 `431491b390d7bada198f4aea35ad4b38`；`k618p192.dtb` 7,661 B sha256 `910816d4…29c5`；archive 801 entries（800 real），raw=28,735,876 padded=28,736,000 slack=2,834,436；嵌入 ko/dtb 回读 sha 与源一致；p190 overlay 原始条目逐一字节一致；p187..p191、base p190 均未变。
- 未复制到 `/mnt/c/tftproot`（交由 board-b1/lead 处理）。

## 7. 板测建议（p192）

默认推荐命令（保持 p191 netdev 回归）：

```bash
python3 p192_run.py                       # P1 默认（netdev_mode=1, lport_ports=0x13）
DBG_TX_CMD='1 10 60' python3 p192_run.py  # 发 10 帧到 port1（vport2）
DBG_TX_CMD='4 5 60'  python3 p192_run.py  # 发 5 帧到 port4（vport5）
DBG_TX_CMD='0 5 60'  WANT_PORT=0 python3 p192_run.py
```

建议核对：
1. 启动后 `ls /sys/kernel/debug/xrdp_m3/` 存在两文件；dmesg 有 `debugfs: ... ready`。
2. `echo '1 10 60' > .../m9_tx_test`：`result sent=10 failed=0`，`global_delta alloc_ok=10 free_ok=10`；`bbh_tx[1]` 至少一个计数增量非零（记录具体字段）；主机/对端 `tcpdump` 观察 port1 对端是否收到 ARP 请求（若网口未 up/对端未接，抓包可能看不到，需先 `ip link set ... up` + 对端监听）。
3. 发送前后 `cat m9_tx_fpm` 对比 `txp sent`、FPM 统计；确认无 `alloc_fail/db_err/free_fail`。
4. 错误路径：`echo '9'`、`echo '1 0'`、`echo '1 10 40'`、`echo '1 2000'`、`echo '1 1 60 1001'`、`echo 'x'` 均应 `-EINVAL` 并打印原因，不崩溃、不改变计数。
5. 并发：netdev 模式下发起 `ping` 或 `iperf` 同时连续写 100 帧/秒到 `m9_tx_test`，确认无 hang/panic，`tx exit port=` 统计中 `sent=alloc_ok`、`free_ok+free_fail=alloc_ok`（近似，含 netdev 包）一致。
6. `rmmod xrdp_m3_probe`：确认 `debugfs: ...` 目录被删除、无 debugfs 残留、卸载日志统计正确；重新 insmod 后恢复。
7. 与 p191 对比 P1–P5：`loaded` 行、ARL 行为、netdev 创建与 NAPI 收包计数应一致。

未验证项/风险：p192 尚未上板；debugfs 写路径、BBH_TX 计数增量含义、port0 在 `lan=1/flow=1` 下注入、并发/耗尽场景均需板测确认；FPM pool4 无直接可读水位，只能通过 `alloc_fail`/发送结果间接判断。若 port0 注入失败而 port1/4 成功，需按审计项 3 对比 `lan/wan_flow_source_port` 取值（可加临时 diag 参数，不在 p192 默认改动）。

## 8. p192m 全口变体（仅 overlay 参数变化）

产物：`port/owrt-test/k618p192m.elf`（43,425,800 B，sha256 `dcb7f26f1af55dda6c51060e05e648e389a8d7081d010243d8cf661a7180a75e`，md5 `09a1ac9252b8c46d72e1bbb0bc85a5a2`）、`k618p192m.dtb`（= `k618p192.dtb`，sha256 `910816d4…29c5`）；构建记录 `port/owrt-test/p192m-build.txt`，脚本 `p192m_build.py`，overlay `p192m_overlay/`。**p192 产物未改**。

目的：在 p192 同一内核模块（`xrdp_m3_probe.p192.ko` + `bcm_lport_phys.p191.ko`）上，用 `lport_ports=0x1f nd_lport_mask=0x1f` 一次拉齐 5 个 lport 的 TX 队列/flow 与 `m3lan0..m3lan4`，同时跳过 PHY 初始化与轮询，用于全口 TX/FPM 注入测试与快速迭代。

`p192m_overlay/etc/modules.d/60-xrdp-m3`：

```
bcm_lport_phys
xrdp_m3_probe stage=3 enable_writes=1 lport_ports=0x1f nd_lport_mask=0x1f phy_init=0 phy_poll=0 link_cfg=1 netdev_mode=1 diag=0
```

- 与 p190 overlay 的差异只有该参数行：`lport_ports/nd_lport_mask` 由 `0x13` 改为 `0x1f`；`phy_init=1→0`、`phy_poll=60→0`，并去掉 `phy_poll_interval_ms/phy_wait_ms`（使用默认 100/30000，但不触发任何 PHY 等待）；`link_cfg` 保持 1；`02_network` 及 overlay 其余文件逐字节不变。
- **`link_cfg=1` 在 `phy_init=0` 下不会等待/超时**：`xrdp_m3_phy_bringup()` 在 `!phy_init` 时直接返回且 `xrdp_m3_phys[]` 保持 NULL；`xrdp_m3_lport_bringup()` 中 `if (!xrdp_m3_phys[i])` 分支仅打印 `xrdp-m3: LINKCFG port=N skipped: no PHY handle (phy_init=0)` 后 `continue`，不会调用 `xrdp_m3_link_cfg_retry()` 或 `xrdp_m3_phy_watch_start()`，也不会启动任何 delayed work/轮询。无 `PHY bring-up start` / `PHY port=... poll` / 30s 等待。若后续需要完全静默可把 `link_cfg` 置 0，但本版保持 1 以便日志明确显示每个端口被跳过。
- 5 个端口仍执行 `mac_dev_add(0..4)`、`mac_driver_init(LPORT)`、`mac_dev_init/enable`、`xrdp_m3_tx_setup()`（`mask=0x1f ready_mask=0x1f`，`port0..4 → vport1..5, qm_q160..164, bbh/sched0..4`）与 `xrdp_m3_netdev_init()`（注册 `m3lan0..m3lan4`）；不调用 `xrdp_m3_phy_drivers_init()`（因此不加载 EXT3 294KB 固件，port4 SerDes/PHY 可能无 carrier，但不影响 TX flow 建立与 DEBUGFS 注入；`m9_tx_test` 只看 `txp[port].ready`）。
- 注意 `02_network` 未改：LAN 仍为 `m3lan0 m3lan1 m3lan4`，`m3lan2/m3lan3` 会被创建但不在 LAN bridge 中；如需使用 `m3lan2/m3lan3` 需手工 `ip link set up`/加入网桥（本变体只改 `60-xrdp-m3`）。
- 预期新日志：
  - `lport_ports=0x1f`；5 条 `tx: ready port=0..4 ... qm_q=160..164`；`tx: netdev setup mask=0x1f ready_mask=0x1f`；
  - 5 条 `xrdp-m3: LINKCFG port=0..4 skipped: no PHY handle (phy_init=0)`；
  - `LPORT bring-up done rc=0 (added=5 enabled=5 ...)`；`netdev: register ... m3lan0..m3lan4`；`stage3 complete: RX ready + LPORT bring-up OK`；`debugfs: ... ready`；
  - 无 `PHY bring-up start`、无 `PHY port=... poll`、无 `link_cfg pending PHY link`、无 30s 等待。
- 未验证：尚未上板；5 口同时 `tx_setup` 与 `m3lan0..4` 注册、`phy_init=0` 下 `m3lan0..4` open/TX、port4 无 EXT3 固件时的发送行为均需板测确认。`p192m` 与 p192 使用同一模块/version，`p192_run.py` 的 loaded marker 未变，可直接使用（TAG 可设 `TAG=p192m`）。


## 9. p194 修订（RX 停止修复、BBH 诊断映射、tx 默认值、p194/p194m 构建）

### 9.1 p192 板测结论与根因

p192/p192m 板测（`docs/plans/M8-dp4-results.md`）：TX/FPM 基本通过（全口 `sent=requested`、`failed=0`、`alloc_fail=0`、无 FPM 异常；pool4 无只读 STAT 不可观），但后段 RX 全停：IRQ36 停止增长（391）、`m3lan1 rx` 停 1301、`br-lan rx` 停 224、宿主 ping 不通、无 Oops。另外观测到 port0 帧计入 `bbh_tx[4]`、port4 计入 `bbh_tx[0]`，以及 `m3-2026-12-31-p192 loaded` marker 未在串口/dmesg 中看到。

**RX 停止审计（feed/recycle 语义）**：
- `feed_entries` 默认 2048；`xrdp_m3_create_feed_ring()` 用 `rdp_cpu_ring_create_ring_ex(...2048...)` 预填 2047 个 buffer（`entries-1`），每 buffer 2048B → 约 4 MiB GBPM。`feed_entries=16384` 需要 32 MiB GBPM，p146 日志证实曾可成功创建（`feed_entries=16384`），因此 16384 可行但非必要；p194 保持 2048 以隔离变量。回退顺序 8192/4096/2048/1024 不变。
- `recycle_rings=0` 时，`xrdp_m3_netdev_rx_one()` 的所有正常/错误路径仍调用 `rdp_recycle_buf_to_feed()` 直接归还 feed 表，因此 netdev 模式下并非“自 p192 起完全不回收 feed”。`recycle_rings=1` 额外创建 ring17(FEED_RCYCLE)/ring18(TX_RECYCLE)、启动 feed refill kthread（`rdp_cpu_fill_feed_ring(1024)`）与 rec IRQ；`ring34=-1` 在 `recycle_rings=1` 时会自动启用 stock ring3/4，改变 TC→RXQ 拓扑。p194 overlay 显式设 `ring34=0`，保持已验证的 ring0 RX/NAPI 路径，只启用 recycle rings 与 feed refill。
- 更直接的缺陷：RXQ0/ring34 的 **threaded handler 末尾再做一次 `isr_set(W1C)`**。若在最后一次取队列空之后、W1C 之前硬件又置起 pending 位，该次中断会被清除；当 ring 满/无新包再触发时硬件不再重新置位，RX 永久停住（`rx_budget=64` 恰等于 ring0 深度，突发时容易命中）。p194 删除两个 threaded handler 末尾的 W1C，仅保留 hard handler 入口的 clear；新包到达会再次置位并触发 hard IRQ。NAPI 路径原有 ack 语义不变。
- `max_pkts` 默认值为 0（不限制），p192 冷启 overlay 未设 `max_pkts=64`，故不是 p192 RX 停止原因；p194 runner 仍保留 `P2_EXTRA='max_pkts=0'` 默认。

**BBH 0↔4 映射根因**：
- 数据路径：`xrdp_m3_tx_port_setup_one(port)` 写 `bbh_queue_index=port`、`sched=port`、`qm_q=160+port`、`flow=vport=port+1`；`rdd_basic_scheduler_cfg` 经 `rdpa_emac_to_bb_id_tx[]` 将 emac0 映射到 BB_ID40(`XLMAC1_0_RGMII`, BBH block4)、emac4 到 BB_ID32(`XLMAC0_0_10G`, BBH block0)。CFE `data_path_init`/`dev_bcm63xx_eth_impl3.c` 对 block 0/4 的物理映射为 `normal_viq=(bbh==0||bbh==4)?4-bbh:bbh`，与 ko 内 `.data` 的 `rdpa_emac_to_bb_id_tx[0..] = {0x28,0x22,0x24,0x26,0x20,...}` 一致；p187/p190/p191 板测证实 port4=LAN1-5G=BBH0、port0=WAN/EGPHY=BBH4 物理可通。故 p192 观测到的 port0→`bbh_tx[4]`、port4→`bbh_tx[0]` 是**硬件实例索引与 lport 号的真实对应**，不是数据面错位；错误只在诊断 `m9_tx_test` 用 `(u8)port` 读 counters。
- 修复：新增 `xrdp_m3_bbh_block_for_lport(lport)`（0→4，4→0，1..3 不变）；`m9_tx_test` 前后快照用该 block 读取，打印 `bbh_tx[<block>] lport=<port>:` 与 start 行 `bbh_blk=`；`xrdp_m3_diag_bbh_tx()` 原本已按 block 枚举并打印 `lport=`（`lport=(i==0)?4:(i==4)?0:i`），保持不变。数据面映射未改。port2/3 分次回读≈400 是 read-clear 异步特性，属正常。

**tx_test 默认值污染修复**：
- `board_ip` 默认由 `192.168.1.254`（网关地址）改为 `192.168.1.77`（当前 netdev/br-lan 地址）；`host_ip` 保持 `192.168.1.100`。
- `src_mac` 默认改为空串 `""`；新增 `tx_src_mac`（默认 `""`，优先于 `src_mac`）。二者都空时自动按目标 lport 调 `xrdp_m3_netdev_lport_mac()`（`kerSysGetMacAddress`，与 netdev/link_cfg 同源）取源 MAC；失败才回落 `02:00:00:00:00:01`。
- 新增 `tx_board_ip`（默认 `""`）：仅覆盖 `tx_test`/`m9_tx_test` 构造 ARP 请求的源 IP；为空时用 `board_ip`。auto-reply 仍匹配 `board_ip`（现默认 .77）。
- `m9_tx_test` start 行与 `tx_test` start 行打印 `src_from=lport-mac|override`、`board_ip_from=board_ip|tx_board_ip`、实际 src/board IP/host IP；`tx_rx_reply` 按 `info->vport-1` 取对应 lport MAC。
- 默认不再向宿主 ARP 表注入 `.254 -> 02:00:..`；板测若需显式 MAC/IP 可 `tx_src_mac=...` / `tx_board_ip=...`。

**marker**：`xrdp_m3_probe_init()` 第一条语句增加短 `pr_info("xrdp_m3: %s loaded\n", XRD_M3_VERSION)`（位于所有参数校验/长日志之前），保证冷启串口/dmesg 可见 `m3-2026-12-31-p194 loaded`；原长 loaded 行保持字段顺序不变（dmesg 中仍完整）。版本号升为 `m3-2026-12-31-p194`。

### 9.2 p194 源码改动行号（`port/xrdp/xrdp_m3_probe_main.c`，11814 行）

| 行号 | 内容 |
|---|---|
| 101 | `XRD_M3_VERSION` → `m3-2026-12-31-p194` |
| 227–245 | `board_ip` 默认 `.77`；新增 `tx_board_ip`、`tx_src_mac`；`src_mac` 默认 `""` |
| 1311–1330 | `struct xrdp_m3_tx_state` 增加 `auto_src_mac`、`test_board_ip`、`test_board_ip_override` |
| 2012–2034 | 新增 `xrdp_m3_tx_get_lport_mac()`、`xrdp_m3_bbh_block_for_lport()` |
| 2036–2075 | `xrdp_m3_tx_parse_params()` 解析 auto MAC / `tx_src_mac` / `tx_board_ip` |
| 2272–2375 | `arp_reply`/`icmp_reply` 增加 `smac[6]` 参数；`xrdp_m3_tx_rx_reply()` 按 vport 取 per-lport MAC |
| 2404–2434 | `xrdp_m3_tx_send_test()` 使用解析后的 lport MAC 与 `test_board_ip`，日志打印来源 |
| 2643–2742 | `m9_tx_test` 使用 per-port MAC、`test_board_ip`，BBH 读取改 `bbh_blk` 并打印 `bbh_tx[block] lport=port` |
| 2865–2870 | RXQ0 threaded handler 删除末尾 W1C（保留注释与 max_pkts 逻辑） |
| 2942–2943 | ring34 threaded handler 删除末尾 W1C |
| 11130–11140 | `xrdp_m3_netdev_src_mac_get()` 对 auto 模式回落安全默认值 |
| 11185–11188 | `xrdp_m3_probe_init()` 开头新增短 early loaded marker |

### 9.3 p194/p194m overlay 与构建

- `p194_overlay/etc/modules.d/60-xrdp-m3`：`stage=3 enable_writes=1 lport_ports=0x13 nd_lport_mask=0x13 phy_init=1 phy_poll=60 phy_poll_interval_ms=100 phy_wait_ms=30000 link_cfg=1 netdev_mode=1 diag=0 recycle_rings=1 ring34=0 feed_entries=2048`（`02_network` 与 p190 逐字节相同）。
- `p194m_overlay/etc/modules.d/60-xrdp-m3`：`lport_ports=0x1f nd_lport_mask=0x1f phy_init=0 phy_poll=0 link_cfg=1 netdev_mode=1 diag=0 recycle_rings=1 ring34=0 feed_entries=2048`（`02_network` 与 p190 逐字节相同）。
- 说明：`recycle_rings=1` 完整创建 ring17/ring18、启动 rec IRQ 与 feed refill kthread；显式 `ring34=0` 避免自动启用 ring3/4 改变 RX 拓扑（`ring34=-1` 自动 on 是 p192 测试口 P2 的用法，p194 为隔离 RX ISR 修复与 recycle/feed 变量而关闭；若需验证 ring34+recycle_rings 再另行给 overlay）。
- 构建：`p194_build.py` 以 `k618p190.elf` (sha256 `9ebb1735…a66f`) 为 base、`k618p190.dtb` (`910816d4…29c5`) 为 dtb，嵌入 `xrdp_m3_probe.p194.ko` + `bcm_lport_phys.p191.ko` (`ab17a5c4…ba4a`) 及 overlay 的 `60-xrdp-m3`。Build 详情/回读/slack 见 `port/owrt-test/p194-build.txt`。
- p194 产物：`k618p194.elf` 43,425,800 B sha256 `183ffbf2d47556dea15e0b850d5180c98c638770a1b6258216428b568a8d124b` md5 `7a43723c6e895f7f2bdc78d02772cd77`；`k618p194.dtb` sha256 `910816d4…29c5`；raw=28,738,632，padded=28,739,072，slack=2,831,364。
- p194m 产物：`k618p194m.elf` 43,425,800 B sha256 `4c01cfbb1aa1b2445b9667917d959ffb2257eb5a6dc83b7fad37719f64f6d223` md5 `552e62f3bf158438c3bc06408a3a9cef`；`k618p194m.dtb` sha256 `910816d4…29c5`；raw=28,738,564，padded=28,739,072，slack=2,831,364。
- `xrdp_m3_probe.p194.ko`：1,681,936 B sha256 `d3b41648dde8fbbf68c9dc40a5ddb027bf4483517464be14d845fee327cffc05`；未 strip `m3-build/xrdp_m3_probe.ko` 6,766,072 B sha256 `1cbebe0e3480459f738ec15a3764fc28a3e4956562b158dd35764e2e235e0422`；`BUILD_RC=0`、主文件 warning=0、`nm -u` 149 行（无新增未解析符号）。

### 9.4 p194 板测判据（供 board-b1）

1. `dmesg`/串口出现短行 `m3-2026-12-31-p194 loaded`；长 loaded 行字段顺序与 p192 相同。
2. 冷启 + 长时间 ping/流量（`p194_run.py`，默认 combined P1..P5 已含 `recycle_rings=1 ring34=0 feed_entries=2048`）：观察 `IRQ36`、`m3lan* rx`、`br-lan rx`、`ping` 不再停滞；`ps`/`cat /proc/interrupts | grep xrdp` 可见 ring16/17/18 IRQ 计数；`dmesg` 无 Oops/lockup。
3. `DBG_TX_CMD='0 5 60'` / `'4 5 60'`：`dbg_tx_test` start 打印 `bbh_blk=4`/`0` 与 `src_from=lport-mac`、`board_ip=192.168.1.77`、`board_ip_from=board_ip`；`bbh_tx[4] lport=0` 或 `bbh_tx[0] lport=4` 增量出现；宿主 ARP 表不再被 `.254→02:00:..` 污染。
4. 如设置 `tx_src_mac=...`/`tx_board_ip=...`，start 行分别显示 `src_from=override`、`board_ip_from=tx_board_ip`。
5. 回归 p192 已过项：全口 sent=requested、alloc_fail=0、FPM 无异常；p194m 用 `TAG=p194m` 可直接复用 runner。
6. 注意：p194 overlay 默认 `recycle_rings=1 ring34=0`；若需验证 p192 原 `ring34=1` 行为，可用 `P5_OVERRIDE` 显式加 `ring34=1`。
