# M8 硬件加速收口报告（p203–p216）

日期：2027-01-01  
范围：M8（Android/BCM6858 stock XRDP host-ring 移植）上的 L2 硬件桥与 NATC flow-cache 探索。  
代码基线：**p201**（M8 SFP+ AE10 TX/RX/桥接已通；归档 commit `bcd439c3`）。  
本文覆盖 p202 起点（E3 静态 ARL 证伪）之后的 **p203–p216** 实现、板测、镜像与结论。  
约束：全程 TFTP/串口冷启、**零 eMMC 写入**；每轮结束 HA off；未 commit 之前只改驱动/脚本/文档。

## 0. 一句话结论

- **已落地并板测通过**：
  1. **M1 ARL 软件学习/老化/station move/SFP vport0 学习**（p203、p203a，`arl_learn=1 arl_age_sec=300`；p203a 用 30 s 验证老化删除/活跃保持/重学；静态项 pinned 保护代码保留，但板测未加静态项，`static_kept` 未实测）。
  2. **L2 硬件桥直转**：`bridge_iso_map=0x3f`（bridge hash `port_isolation_map` + vport `egress_isolation_map`）+ p206 修复 **DS TX QOS mapper**（`tx_qos_map=1`，为 LAN DS `TX_FLOW_TABLE[0x100|vport]` 分配 qos table、建立 TC/PBIT→QM queue 映射）后，p206 四方向 `if14↔if20`、`if12↔if20` 目标 pktmon 各 5/5 命中，入口 netdev/CPU reason 不随数据帧增长，`Rx#=0`，`various[80/81]=0`。**吞吐/CPU 绕过量化（2027-01-01）**：硬件路径 909–917 Mbps（pps 77.2–77.9k，线速约 948–956 Mbps），CPU idle 99.5%、softirq 0%、IRQ36 仅背景（+1~5/32s）、netdev 0；对照 CPU 桥接（p206c0 `arl_learn=0`）839–903 Mbps、idle 86–88%、softirq ~7.1%、IRQ36 ~3.7k/s、约 0.5 核。
  3. **E1 `ffc=1` 安全性**：p204e2 在 cores 4..15 共 12 核写入 `SYS_CONF byte4=0x80`，读回一致，0 Oops。
  4. **NATC flow-cache 命中**：p204e2/p207c/p209–p216 均能 `addfwd` 并命中（`hit=30 bytes=1920`，DS 表；US 表 p208 也命中）；计数更新有 **8–15 s（最长 ~300 s）延迟**，早先"立即读 hit=0"结论已更正。
- **L2 吞吐量化（p206 / p206c0，2027-01-01）**：硬件 L2 桥（p206，`bridge_iso_map=0x3f arl_learn=1`，ARL 4 项）30 s 1472B UDP 三连 **909.36 / 909.86 / 916.84 Mbps**（均值 912.02，pps 77,221–77,857，线速约 **947.7–955.6 Mbps**），host `srcTx=dstRx` 0 丢包；板端 `m3lan0/1/4 rx=0`、`br-lan rx=0`、`m2_fc` 仅背景 +4~8、IRQ36 仅 +1~5/32.5s、`softirq=0.00%`、CPU idle **99.48–99.56%**（=空载 99.56%）。CPU 桥接对照（p206c0 overlay-only `arl_learn=0`，ARL 空）：**839.51 / 902.19 / 903.07 Mbps**（后两次 ~903），CPU idle **86.34–87.60%**、softirq **6.81–7.38%**、sys 5.38–6.13%、busy ~13%（约 **0.5 核**）、IRQ36 **~3,441–3,726/s**（约 21 包/中断）、每包约 6.8 µs 单核；未知 DA 仅 `m3lan0 rx`/`reason[17]`（5 帧，r16 不变，pktmon if20=0 为 NIC MAC 过滤，未观察到 CPU 泛洪）。详见 `docs/plans/M8-hwaccel-perf-results.md`。
- **已收敛但暂停**：NATC 命中后 **无硬件出口/L2 重写帧**。p211–p216 排除了 queue（8-bit 截断与 0/1/2/12）、TX_FLOW valid 预填（H1/H2）、SPDSVC 分支（p216SPD）、pkt mode（p216P）、TC/flows、l2_hdr_size、redirect_mode、TX_FLOW 索引等；根因收敛到 fw4 公共尾闸门 `results[2][15:8]==1`（0x2674）——NATC 命中只写 `results[2]=0x80000000`，fw4 内未见写 `0x00000100` / cmd=1 发帧路径，`0x278c` 后续无可见出口。按 U-A 记录，**M2/E5 暂停**，留作后续固件级/其他出帧入口研究。
- **未完成/风险**：SFP vport0 的 L2 硬件直转未通（p206 只打通 LAN vport1/2/5，bridge hash 只有 vport1..5 五条、**无 vport0**）；未知 DA/FDB 同步未实现（仅学习已知 SA/DA 路径，未知 DA 仍 trap 到 CPU，仅 `m3lan0 rx`/reason17）；吞吐/CPU 占比量化已量化（见 `M8-hwaccel-perf-results.md`：硬件路径 909–917 Mbps / idle 99.5% / IRQ36 仅背景 vs CPU 桥 839–903 Mbps / idle 86–88% / ~0.5 核），仍缺多口并发、2.5G/10G 量化与真实 `bridge_iso_map=0` 可控软件桥对照。

## 0.1 C 路线：L2 ARL 产品化（p222–p226，2027-01-01）

- **C1 实现（p222，源码已入 `port/xrdp/`）**：默认 `arl_learn=1 arl_age_sec=300 bridge_iso_map=0x3f bridge_lan_only=0 arl_bridge_sync=1 arl_fdb_sync=1 bc_mc_to_cpu=1`；ARL 学习/老化/station move/FDB 同步统一 `g_arl_mtx`；动态桥成员隔离图（`NETDEV_CHANGEUPPER` 跟踪，iso[v]=其他成员位图）；ARL↔Linux bridge FDB 双向同步（switchdev atomic notifier + ordered workqueue，用户/静态 FDB pinned，ARL 学习/移动/老化通知 bridge）；`bc_mc_to_cpu` ingress filter bits21/22；SFP vport0 默认保留 stock bridge hash（`sfp_bridge_hash=0`）、可选 `sfp_arl_en/sfp_bridge_hash`；debugfs `arl_dump` 扩 stats。默认参数/回退/判据见 `M8-hwaccel-C-results.md`。
- **板测结论**：
  - **p224l 产品默认通过**：LAN 三对+双向硬件直转（CPU idle 99.9–100%、IRQ36 背景）、未知 DA 上 CPU、BC/MC 上 CPU、管理 SSH/ICMP/DHCP 正常、FDB/ARL 双向 sync、station move、300s aging 两轮过期删除+重学通过。
  - **p225 默认**等价 p224l；**p225s 严格 `bridge_lan_only=1`** 修复 FDB 非成员风暴（`skip nonmember` 按帧日志消除，`fdb_skip_nonmember` 计数），if14 按设计走 CPU。
  - **p225s 异常根因**：p225s 先 perf 跑 ~1.7M CPU-RX 帧后再测 SFP 27↔20，host dstRx=0、m3sfp0 0、IRQ36 0、ping 失败，无 Oops；核对所有 C overlay 均未开 `recycle_rings`（默认 0 → 无 ring17/18 feed/recycle kthread）。与 p192/p194 同类 CPU RX 回收耗尽；p194 已证 `recycle_rings=1 ring34=0` 10 分钟稳定。不是 lan_only=1 专属，产品默认在持续 CPU 回退流量下同样有风险。
  - **p226/p226s 修复镜像**：复用 p225 ko，仅 overlay 插入 `recycle_rings=1 ring34=0`（其余与 p225/p225s 一致）。ELF：`k618p226.elf` md5 `8a8b390082b49012fead98a1ab2ae122` sha `f06e3ccca9d08d4698f80a9702c0c09061c894b0dc3540eade4bfc343ee7af0c`；`k618p226s.elf` md5 `91b3f9974a94f78e5b19bb3ec9f8c2f3` sha `22277a8f5b206bac60eec1a2e3f8520c4d6d47a2b9bc3339b18ada71fcdc7d9f`；DTB sha `910816d4…0b7929c5`。已拷 tftproot 与路由器 /tmp/tftp；待板测（判据见 `M8-hwaccel-C-results.md` §13.5）。
- **风险/遗留**：SFP vport0 仍走 CPU（r58、US 路径，vport0 无 M1 LAN DS 硬件直转）；严格模式/台架 host MAC 迁移仍有 FDB 反复学习（控制面抖动，非 RX 停摆根因）；WiFi 长期并发与 2.5G/10G 吞吐未测；`C2/C3` 未做。

## 1. 背景与设计基座

- **M8 数据面**：CPU trap 慢路径 + 硬件 ARL 命中直转。入口 RX 默认 trap 到 CPU；SA 学习写 ARL（`da_fwd+sa_FWD`），双方都学到后单播帧由 XRDP 硬件 FWD、不再进 CPU。
- **p202 E3 发现**（`M8-hwaccel-e3-results.md`）：静态 ARL 写/读回正常且 `da_fwd=1`，但跨 vport 目标 pktmon 全 0、入口 netdev RX 增长（帧仍被 trap）。根因指向 M8 `xrdp_m3_add_vport_bridge_hash()` 未设置 stock 的 `port_isolation_map`（vport 位图）与 vport `egress_isolation_map`。
- **p203 达到目标**：M1 硬件学习闭环；跨 vport 硬件 FWD 在 p206 才闭环（中间 p204/p204b0/p205 逐步排除）。
- **约束**：不写 eMMC、不 commit 驱动（至本次归档）；`arl_learn` 默认 0 保持旧行为；E5 新参数默认关闭（`e5_enable=0` / `e5_redirect_mode=-1` 等）。

## 2. 实现清单（按模块）

### 2.1 M1：ARL 学习 / 老化 / station move / SFP vport0 学习

源码：`port/xrdp/xrdp_m3_probe_main.c`（`arl_learn`、`g_arl_mtx`、`g_arl_pinned[]`、`g_arl_track[]`、`xrdp_m3_arl_learn_*`、`xrdp_m3_arl_age_*`）；`port/xrdp/xrdp_m3_netdev.c`（SFP RX 调用顺序）；`port/xrdp/xrdp_m3_sfp_dp.c`（若需 demux 前 hook 字段防护）。

- **学习**：`arl_hook`（RX 路径）只做无锁/低开销入队；配置 `arl_learn=1` 时启动 ordered workqueue。`xrdp_m3_arl_learn_rx`/`xrdp_m3_arl_learn_workfn` 对每个 pending `(mac,vid,vport)` 用 `drv_hash_find(HASH_TABLE_ARL, key...)` 查表：
  - 未命中：按 `xrdp_m3_arl_ext_build()` 生成（SA=FWD、DA=FWD、vid/vport 编码）→ `drv_hash_rule_add`，记 `learned`。
  - 命中：读 context（`xrdp_m3_arl_read`/`drv_hash_get_context`）比对 vport；不同 → **station move**：`drv_hash_modify_context(HASH_TABLE_ARL, match_index, new_ext, NULL)`，记 `moved`（同时清 aging=0）；相同 → 记 `skip`。**移除 p203 之前永久缓存 skip 行为**。
- **并发**：所有 ARL 表写/改/删（静态添加、learn workfn、aging、cleanup、sa_flush、`arl_del_mac`）统一用 `DEFINE_MUTEX(g_arl_mtx)` 串行化；`arl_hook` 不碰表。
- **静态 pinned 保护**：`arl_add_mac`、`arl_add_extra[]`、`arl_mcast_fwd` 及默认 `arl_add_vid/vport/sa/da` 写入项登记到 pinned 列表（mac+vid）；学习/老化/cleanup 对 pinned 项跳过并记 `static_kept`。
- **SFP RX 学习**：`xrdp_m3_netdev_rx_one()` 把 `xrdp_m3_netdev_arl_hook(info)` 移到 `xrdp_m3_sfp_rx_demux()` 之前（或在 demux 内补调用），使 SFP/vport0 trap 帧可学 SA=vport0；对 `info->data/data_offset/size` 做防御检查。
- **老化 worker**（`arl_age_sec`，int 默认 300，0=关闭，可写 0644）：每 `arl_age_sec` 秒扫描 ARL 1024 项（rel_idx 0..1023，`cam_base=1024` 相对索引）：
  - 跳过 pinned；
  - `drv_hash_set_aging(HASH_TABLE_ARL, rel_idx, &prev)`：`prev==1` → `drv_hash_rule_remove_index(HASH_TABLE_ARL, rel_idx)` 删除并清 track，记 `removed`；`prev==0` → 保留（本轮写 1，硬件命中/学习会清 0），记 `kept`。
  - 每轮日志 `arl_age: scan=... pinned=... kept=... removed=... errors=...`（限频）；模块参数与 `arl_dump` 可读。
- **诊断**：`xrdp_m3_diag_arl()` 追加 `extra=N`、`mcast_fwd=`、`keep=N`（原字段顺序不变）；新增 debugfs `arl_dump`（读 `cfg/table/age`，含每项 `static/aging/vport/ext`）；`DP3b loaded` 行/独立 pr_info 便于串口核对。
- **语义核对**：`drv_hash_rule_add`/`modify_context` 将 aging 清 0；老化每次扫描写 1，只有连续两轮（约 2×`arl_age_sec`）无硬件命中/学习才删除。p203a 实测 `arl_age_sec=30` 静默约 60 s 删除、活跃流量保持、重新学习计数增加；未见 ARL 跨 HA 断电残留（先前的“预置项”是日志限频 `n==1||n%64==0` 造成的误解）。
- **清理/退出**：删除动态学习项（track/扫描），不删 pinned；保持 `sa_flush_all`/`arl_del_mac`/exit 语义。

### 2.2 L2 硬件桥（E3b）：vport isolation map + TX QOS mapper

源码：`port/xrdp/xrdp_m3_probe_main.c`（`bridge_iso_map`、`tx_qos_map`、`xrdp_m3_add_vport_bridge_hash()`、`xrdp_m3_init_flow_vport()`、`xrdp_m3_tx_port_setup_one()`、`xrdp_m3_dump_vport_cfg()`、`xrdp_m3_diag_tx_qos()`、debugfs `tx_qos`）。

- **`bridge_iso_map`**（u32，默认 **0x3f**，0=恢复 p203 行为）：
  - `xrdp_m3_add_vport_bridge_hash()` 填 `result.port_isolation_map_15_0 = mask & 0xffff`、`_23_16 = (mask>>16)&0xff`、`_31_24 = (mask>>24)&0xff`，日志 `iso=%#x`；
  - `xrdp_m3_init_flow_vport()` 对 vport0..5 写 `egress_isolation_map=bridge_iso_map`（保持 `egress_isolation_en` 原值不动），打印回读；
  - `xrdp_m3_dump_vport_cfg()` 增加 `egress_isolation_en/map` 打印。
  - 注：`rdd_lan_vid_entry_cfg` 在 M8 为 stub（`rdd_stubs.h` 返回 0），未启用 `lan_vid_mask`。
- **p206 TX QOS mapper 修复**（`tx_qos_map` int 默认 **1**，0444；0=跳过恢复 p205 行为）：
  - 根因：`rdd_qos_mapper_init()` 把 `TX_FLOW_TABLE[0..319].qos_table_ptr` 全置 64（INVALID/drop）；M8 此前从未建立 DS TC/PBIT→QM queue 映射，也未给 `TX_FLOW[0x100|vport]` 分配有效表，因此硬件 FWD 到 DS TM 时读 `qptr=64` 被静默丢弃（无 trap、无出口）。CPU TX 直接带 `first_level_q` 绕过此表，所以 CPU 路径正常。
  - 修复：`xrdp_m3_tx_port_setup_one()` 在 `rdd_set_queue_enable(qm_q,1)` 之后、`rdd_tx_flow_enable` 之前，对实际启用的 LAN 口（p206 `lport_ports=0x13` → lport0/1/4 → vport1/2/5、qm_q 160/161/164）：
    - `sz=8`，循环 tc=0..7 调 `rdd_tc_to_queue_entry_set(port+1, rdpa_dir_ds, &sz, tc, txp[port].qm_q)`；
    - 循环 pbit=0..7 调 `rdd_pbit_to_queue_entry_set(port+1, rdpa_dir_ds, pbit, txp[port].qm_q)`；
    - 回读 `TX_FLOW[0x100|vport]` 的 valid/qptr，若 `qptr >= RDD_DS_QOS_MAPPER_ID_MAX_TABLES(32)`（含 64）或 setter 报错则 `pr_err` 并返回错误（不 panic）；
    - 打印 `tx: qos_map port=.. vport=.. qos_table_ptr=.. qm_q=..`；debugfs `tx_qos` 显示 `qptr` 与 `tc_q/pbit_q`（字节队列 = `qm_q - ds_start`，p206 回读 `00/01/04` 正确；此前文档预期 `a0/a1/a4` 是笔误，已在 p206 文档更正）。
- **p205 诊断**：debugfs `m1_vport` / `m1_bridge` / `m1_restore`；V0 只读、V1 `egress_en=1`、V2/V3/V4 计划因未通提前停止；`m1_bridge` 确认 bridge hash 只有 vport4/3/2/1/5 五项、无 vport0。

### 2.3 M2 / E5：NATC flow offload（命中通、出向未通，暂停）

源码：`xrdp_m3_probe_main.c`（p204e2 起持续扩展）；核心参数（默认值保持不启用）：
- `e5_enable`（默认 0）、`e5_dir`（0=US/1=DS，默认 0? overlay 用 1）、`e5_3tup`（默认 1）、`e5_fill_txf1`（默认 0）、`e5_redirect_mode`（默认 -1；0/1/2 写 DMEM 0x1bf9）、`e5_ssid`（0..15 默认 0）、`e5_queue`（默认 -1；-1..0x1ff；写 flow[24] 低 8 位，注释：flow[24] 是 u8，`0x10c` 实写 `0x0c`）。
- `m2_flow_sel_mask`、`def_flow_mode`、`def_flow_sel`、`def_flow_extra`、`ffc`（E1 full flow cache）、`tx_qos_map`。
- E5 result 字段旋钮：`e5_phy_egress`（默认 0；已修正为 0=eth_lan，不再 `tx_vport-1`）、`e5_tx_flow`（默认 -1=tx_vport；raw 覆盖）、`e5_to_lan`（默认 1）、`e5_actions`（默认 0；rdpa_fc_action 位掩码，曾试 0x2000 SPDSVC）、`e5_fwd_action`（默认 0）、`e5_qos_method`、`e5_tc`、`e5_l2_offset`（18）、`e5_l2_hdr_size`（14..74）、`e5_l2_tags`、`e5_l2_dst_mac`、`e5_l2_src_mac`、`e5_ttl`。
- debugfs：`m2_natc`（`add`/`del`/`read`/`addfwd [ds|us|in_vport] ...`/`state`）、`txflow_fill`、`txflow_dump`、`e5_dump_pb`（cores 4/5/6 × 8×512 B packet buffer 快照，0644，支持 `cat` 与 `echo "<core> <buf>"`/`scan`）、`rnr_dmem`（只读 DMEM 窗口，p213 修正大端 u16 判读：`FLOW_BASED_ACTION_PTR_TABLE` entry16 = `0x2450`；TX_FLOW baseline `0xa0 + 31×0x40`）。
- E1：`ffc=1` 调 `rdd_full_flow_cache_cfg(1)`，逐核写 SYS_CONF byte4=0x80，回读校验并打印；p204e2 12/12 核通过，0 Oops。
- E2：`def_flow_mode`/`def_flow_sel` 把指定 flow（如 295）写入 `forw_mode=flow`；p204e2 `flow295 flow_mode_apply=1 forw_mode=1`；但未知单播仍 r41（ip_flow_miss），r2 未观测到。
- E3 NATC：`g_natc_tbls_num=2`；key 构造、`drv_natc_sw_add`/`drv_natc_sw_del`/`drv_natc_sw_get`、`rdd_nat_c` 命中读回；p204e2 add idx=10045、hit=5 bytes=320；`del` 推后只删最近一条为已知限制，未修改。
- **E5 根因收敛**（`M8-hwaccel-e5-rootcause.md` §10/§17）：p207c/p208/p209/p210/p216 命中均成立（DS 表 `hit=30 bytes=1920`，`r56=0` 时无 CPU trap），但无出口/L2 重写；排除了 queue、TX_FLOW valid、actions/SPDSVC、pkt mode、redirect_mode、TX flow 索引、l2 长度、SPDSVC 分支等；fw4 中 `0x2674` 要求 `results[2][15:8]==1` 才进 `0x278c` 提交路径，否则 `0x2380` 释放/回环；NATC 命中只写 `results[2]=0x80000000`，fw4 内未找到写 `0x00000100`/cmd=1 发帧路径（U-A）。

### 2.4 关键参数/默认值总表（归档口径）

| 参数 | 默认 | 取值/语义 | 引入 |
|---|---|---|---|
| `arl_learn` | 0 | 1=启用 CPU trap 学习（ordered workqueue） | M1 |
| `arl_age_sec` | 300 | 0=关闭；>0 每 N 秒扫描，约 2N 秒无命中删除动态项；p203a 用 30 | M1 |
| `bridge_iso_map` | 0x3f | 桥成员 vport0..5 位图；0=回退 p203 | p204 |
| `tx_qos_map` | 1 | 1=建立 DS TC/PBIT→QM queue 与 TX_FLOW qptr；0=回退 p205 | p206 |
| `ffc` | 0 | 1=full flow cache（SYS_CONF byte4=0x80，cores 4..15）；E1 安全 | E1/p202f |
| `def_flow_mode` | 0 | 1=default flow 写 `forw_mode=flow` | E2/p204e2 |
| `def_flow_sel` | 295 | 0=all flows；295=port0/vport1；289=port1/vport2；287=port4/vport5 | E2 |
| `e5_enable` | 0 | 1=启用 addfwd NATC flow 构造 | E5/p207 |
| `e5_dir` | 1（overlay） | 0=US/1=DS（无 `ds|us` token 时默认）；`addfwd ds|us` 可覆盖 | p209 |
| `e5_phy_egress` | 0 | 0=eth_lan（修正）；1=eth_wan/gpon | p208/p209 |
| `e5_tx_flow` | -1 | -1=tx_vport；可 raw 覆盖（如 2、0x102） | p208 |
| `e5_actions` | 0 | rdpa_fc_action 位掩码（SPDSVC=0x2000 等） | p208/p214 |
| `e5_queue` | -1 | -1=沿用 e5_tc；-1..0x1ff 接受但只写 flow[24] 低 8 位 | p216 |
| `e5_l2_hdr_size` | 14 | 14..74；公开 API 值 14=raw 14（无 tag） | p208/p215 |
| `e5_fill_txf1` | 0 | 1=启动预填 TX_FLOW[1] valid qptr1 | p214 |
| `e5_3tup` | 1 | 1=调 `rdd_3_tupples_ip_flows_enable(1)` | p210 |
| `e5_redirect_mode` | -1 | -1=不写；0/1/2 写 core4/5/6 DMEM 0x1bf9 | p215 |

（其余 p203 既有 `arl_add_mac/arl_add_extra/arl_add_vid/vport/sa_action/da_action/arl_mcast_fwd/arl_del_mac` 保持原语义；详见 `M8-dp3b-design.md`。）

## 3. 板测证据表（p203–p216）

| TAG | 假设/目的 | 结论 | 关键数据 | 证据文档/日志 |
|---|---|---|---|---|
| p202 / p202f | E3 静态 ARL 跨 vport；E1 ffc 安全（起点） | 跨 vport 未通；ffc 安全 | 静态 ARL `da_fwd=1` 写入/读回成功，4 方向目标 pktmon 0，入口 netdev rx 增；`ffc=1` 12 核 `byte4=0x80`、0 Oops | `M8-hwaccel-e3-results.md`；`port/owrt-test/logs/p202*` |
| **p203** | M1 学习 + station move + SFP vport0 | **通过**（无 bridge_iso_map 时直转 trap，符合预期） | `m3-2026-12-31-p203 loaded`；`arl_learn=1 arl_age_sec=300`；`moved total=1 mac=00:e0:1a:5c:24:a6 old_vport=2 new_vport=0 idx=696`；if20 ping .77 5/5；vport0 学习日志；无跨 HA 残留 | `M8-hwaccel-m1-results.md`；`logs/board-p203*.log` |
| **p203a** | `arl_age_sec=30` 老化 | **通过**（静态保护未测 `static_n=0`） | T0 `learned=4`、`aging=0 static=0`；静默 ~60 s tick7 `removed=4`、valid=0；重新启用 `learned=8`；仅 if20 持续 ping 90 s `kept=44 removed=7`，idx696 `aging=0`；`arl_dump` 实测 | `M8-hwaccel-m1-aging-results.md`；`logs/p203a-*` |
| **p204** | E3b `bridge_iso_map=0x3f` | **未通过**（map 非充分条件） | vport_cfg `egress_isolation_map=0x3f`、bridge hash `iso=0x3f` 写入；if20→if27 入口 m3lan1 rx +5、目标 0；if27→if20/if14→if20 目标 0 | `M8-hwaccel-e3b-results.md`；`logs/p204-*` |
| **p204b0** | E3b 对照 `bridge_iso_map=0` | 未通过 | 目标 0；无 FWD | 同上 |
| **p204e2** | E1/E2/E3 基线 | **E1/E3 通过；E2 flow 配置生效但 r2 trap 未观测** | ffc 12/12 核；`dctx[295] byte1_bit0=1`；NATC US key16 `80020011...` hit=5 bytes=320，del rc=0；m2_reason r41 增加（未知目的仍 CPU） | `M8-hwaccel-m2-spike-results.md`；`logs/p204e2-*` |
| **p205** | E3b-2 VPORT/BRIDGE 运行时诊断 | V1 `egress_en=1` 未通；V0 确认 bridge hash 无 vport0 | V0 vport0..5 `egress_en=0 map=0x3f`；hash 仅 5 项（vport4/3/2/1/5）；V1 四方向 pktmon 0、r2=0、`various[80/81]=0`；已 restore；HA off W=12（未归零） | `M8-hwaccel-p205-results.md`；`logs/p205-*` |
| **p206** | E3b-3 DS TX QOS mapper 修复 | **通过（核心里程碑）** | `tx: qos_map` port0/1/4 qptr=0/1/2、qm_q=160/161/164；`tx_qos` `00/01/04` 正确（文档预期 a0/a1/a4 已更正）；四方向 if14↔if20、if12↔if20 目标 pktmon 各 5/5（连续测累计 100 ICMP 全到）；入口 rx 增量 0；r2/r16/r41 不变、Rx#=0、various[80/81]=0；`alloc_fail=0`；0 Oops；SFP vport0 对照 0 | `M8-hwaccel-p206-results.md`；`logs/p206-*` |
| **p207 / p207a–d** | E5 首次 addfwd/方向 A-B | 命中（更正后）；出向 0；计数延迟发现 | p207c（`m2_flow_sel_mask=0 def_flow_mode=1 def_flow_sel=295 ffc=1`）key1/key2 等待后 `hit=5→30 bytes=1920`；p207d E3 hit 5→10→30；pktmon 无重写帧；`addfwd` 参数与 `decoded` 打点建立 | `M8-hwaccel-e5-results.md §7–§9`；`logs/p207*` |
| **p208** | E5 phy_egress_port 修正（0=eth_lan）+ 单变量旋钮 | 命中；r56 出现（US 组合 trap）；仍 0 出口 | key2 hit=5 bytes=320、`r56=5`；key1 hit=0；扫 `to_lan/tx_flow/l2_size/tags/qos/tc/actions/fwd_action/ttl` 均无重写帧；5 条 dhd WARN（非 M3） | `M8-hwaccel-e5-results.md §10.5`；`logs/p208-*` |
| **p209** | DS/US 表方向 + SFP flow0 | DS 命中且无 trap；仍 0 出口；计数延迟 137–281 s | T-DS 三 key `hit=30 bytes=1920`、`r56=0`；T-US-WAN `hit=30 r56=0`；if20 pktmon 全为原始帧；E-A in_vport=1 400 s hit=0（无效）；`del` 仅删最近一条 | `M8-hwaccel-p209-results.md`；`logs/p209-*` |
| **p210** | H1/H2：TX_FLOW fill + 3tup enable | H1/H2 均被证伪；命中但 0 出口 | `three_tuple_enable=1`；`txflow_fill 1..319` filled=316 valid_count=320（保留 0/0x101/0x102/0x105）；A/B 均 hit=30 bytes=1920、r56=0、0 重写；MA 测试（if20 MAC 改为板 MAC）仍 0 Rx 测试帧 → 非 MAC 过滤 | `M8-hwaccel-p210-results.md`；`logs/p210-*` |
| **p211** | 结果写回/BBH 计数判别 | BBH 无 +30；命中但无出口 | BBH read-clear 计数无 +30，r56=0 | `M8-hwaccel-p210-results.md` 后续/`M8-hwaccel-p212-results.md`；`logs/p211*` |
| **p212** | 纯 overlay A/B（d0/d1/b/c） | 4 变体全 hit=30、0 出口、r56=0、BBH 无 +30 | `d0/d1`（to_lan/tx_flow）、`b` POLICER、`c` SPDSVC 均未打破闸门；0 Oops | `M8-hwaccel-p212-results.md`；`logs/p212-*` |
| **p213** | H7 只读 RNR DMEM | 动作表/TX_FLOW 已正确初始化，H7 证伪 | core4/5/6 `FLOW_BASED_ACTION_PTR_TABLE entry16=24 50`（大端 0x2450）；TX_FLOW 0x2200 baseline `a0+31×0x40`；0x1bf9=0 | `M8-hwaccel-p213-results.md`；`logs/p213-*` |
| **p214** | E5 单变量矩阵（TX_FLOW idx/actions） | 6 变体全 hit=30、0 出口/无 trap；动作码映射确认 | A/B/C/D/F/F2 全 hit=30 bytes=1920；action 8 未映射→0，2=POLICER、4=TTL、0x20=NAT、0x2000=SPDSVC→RDD bit3；0x200=NAT default 仅 DS | `M8-hwaccel-p214-results.md`；`logs/p214-*` |
| **p215** | H-B/C/E/F 单变量 | 6 变体全 hit=30、0 出口、无 trap；根因修正 | l2=74/redirect_mode 1,2/SPDSVC/tx_flow=1/tc1 ssid1 全无出口；固件 `0x2e8c` 误认作废；`0x2674` 闸门 `results[2][15:8]==1` 定位；NATC hit 只写 0x80000000 | `M8-hwaccel-p215-results.md`；`M8-hwaccel-e5-rootcause.md §17`；`logs/p215-*` |
| **p216** | P216-1 queue / P216-2 现场 dump / P216-3 公共尾 | 全部无出口；确认 U-A | 6 变体 A/Q0c/Q1/Q2/SPD/P 均 hit=30 bytes=1920、0 出口、0 重写、0 BBH +30；`e5_queue=0x10c` 截断为 `0x0c`、decoded tc=12；Q1/Q2 tc=1/2；SPD actions=0x2000、P pkt mode 均不改变；`e5_dump_pb` 只扫到背景缓冲（res2=0x29010000/0x80），未见 0x80000000/0x100；0 M3 Oops | `M8-hwaccel-p216-results.md`；`logs/p216-*` |
| **p206 / p206c0** | L2 硬件桥吞吐与 CPU 绕过量化（2027-01-01） | **通过：硬件路径接近线速且 CPU/IRQ/netdev 完全绕过；CPU 路径 ~0.5 核** | 硬件三连 909.36/909.86/916.84 Mbps（pps 77.2–77.9k，线速 948–956 Mbps），idle 99.48–99.56%、softirq 0%、IRQ36 +1~5/32.5s、netdev rx=0、0 丢包；CPU 桥（p206c0 `arl_learn=0`）839.51/902.19/903.07 Mbps（后两次 ~903），idle 86.34–87.60%、softirq 6.81–7.38%、IRQ36 ~3.4–3.7k/s、~0.5 核；未知 DA 仅 `m3lan0 rx`/reason17（r16 不变）；0 Oops，HA off W=0 | `M8-hwaccel-perf-results.md`；`M8-b1-results.md §8.19`；`logs/hwperf-*` |

**板测元结论**：
- p206 之前 E3b 失败由两层问题叠成：缺 vport 隔离 map（p204/p205 部分修复）与 **DS TX QOS mapper 未初始化**（p206 真正修复）。
- p207–p216 的 E5 失败不是"未命中"：命中计数稳定 30/1920；故障在命中后的 fw4 公共尾/结果语义（`results[2][15:8]`），以 U-A 记录并暂停。
- 仪表注意：NATC `hit/bytes` 更新延迟 8–15 s（偶尔 137–281 s），判定必须等待 ≥15 s（建议 ≥120 s 复核）；marker 在 dmesg 环中常被启动日志覆盖（`m3-2026-12-31-pNNN loaded` 不可见时以 ko md5/新增参数/新日志判定）；HA metering 个别轮次 W 不归零（6–13），entity/siblings/ping 已确认 off，属台架留存问题。

## 4. 镜像与哈希表（p203–p216）

通用：所有 ELF 大小均为 **43,425,800 B**；所有 `k618pNNN.dtb` 均为 **7,661 B**，md5 `3e9ecab17c3cfdecfec12f151f0342bc`，sha256 `910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5`（= `k618p152.dtb` / `k618p190.dtb`，p213 起沿用），**DTB 表只列一次**。镜像未随仓库归档（体积大），存于 `port/owrt-test/`、`/mnt/c/tftproot/` 与测试路由器 `/tmp/tftp/`；本表 md5 为本地文件实测。

### 4.1 ELF md5

| TAG | ELF md5 | 说明/变体 |
|---|---|---|
| p203 | `2e1c9674f4d4533158b6017234dfc129` | M1 base（p203 ko） |
| p203a | `deef6167d0632bb7467e7dd65f4955ab` | `arl_age_sec=30`，p204 ko、p204 overlay（`bridge_iso_map=0 def_flow_mode=0 ffc=0`） |
| p204 | `2774171d4a169695b0cb8a1661eac40b` | `bridge_iso_map=0x3f` |
| p204b0 | `4bcb082da3cd2fd7e42a755e0ade897f` | `bridge_iso_map=0` |
| p204e2 | `180742d650bca0838e80a964ffd0d00f` | `ffc=1 def_flow_mode=1 def_flow_sel=295` |
| p205 | `bdd021d6c5b7993552f37b4956461fff` | VPORT/BRIDGE 诊断 |
| p206 | `9de9d47d36aa9965541c0e2a7aa10ef3` | DS TX QOS mapper 修复 |
| p207 | `3289eb5ea137d6a7fd333052629af99b` | E5 base（addfwd） |
| p207a | `05e8c42be226f5101a0ecf766840fedc` | 纯 overlay A/B |
| p207b | `eab5434fcb8538fbb126d14d2c03484c` | 纯 overlay A/B |
| p207c | `9a4e00370c9b3cc9c915faf83fc74386` | `m2_flow_sel_mask=0 def_flow_mode=1 def_flow_sel=295 ffc=1` |
| p207d | `804a41777c92ac3303dca38f441bb342` | p204e2 参数 + p207 ko，`tx_qos_map=0` |
| p208 | `464dd1ce378766dc4c99c0bb4e6b3ea2` | phy_egress=0 + 单变量旋钮 |
| p209 | `e5e14feb606ff706a9e442dab8a94a72` | DS/US 表方向 + SFP flow0 |
| p210 | `ce1305c895b0d4129902b6e6e1f49049` | txflow_fill/dump + 3tup |
| p211 | `dc31111d6d67870908a8e7ec3329e9c3` | 结果写回/BBH 计数诊断 |
| p212d0 | `cbe0078b9668dd4cb6ea07c1096d0dc2` | to_lan=0 tx_flow=0 |
| p212d1 | `88e96c414d4d22ecfaaa66971df2360f` | to_lan=0 tx_flow=2 |
| p212b | `1315bf19868f4bff12643a6eab3984df` | actions=2（POLICER） |
| p212c | `090b7b5f7e3655fafc4673a5b1864f91` | actions=8（SPDSVC） |
| p213 | `b48c64ace415346f9cea6aad607c5a20` | rnr_dmem 只读 |
| p214A | `951a8ff8c626da283cc23452040cf21c` | to_lan=1 tx_flow=2 actions=0 fill=1 |
| p214B | `c33d8e43f43caab05403c2f3136753f5` | 负对照 tx_flow=3 |
| p214C | `a0098a06228db6acc54f30544cbd34a9` | tx_flow=3 不 fill |
| p214D | `54e243898854962aac890d06d69ef8f7` | to_lan=0 actions=4（TTL） |
| p214F | `4ec0bb7c6f8cadc6a0cdfd25a922916f` | to_lan=0 actions=0x2000（SPDSVC） |
| p214F2 | `e2f44eccf8d9a5f9d21f8a673e54c1c3` | to_lan=0 actions=0x200（default/DS） |
| p215B1 | `56586ad979d6af9408c0eb7a8d7e353c` | l2_hdr_size=74 |
| p215C1 | `4ff2cacb6d08b9b69ce04f2be74788b9` | redirect_mode=1 |
| p215C2 | `28f2e34cd1e37b2d75f55a8cfa55fe93` | redirect_mode=2 |
| p215F | `4170c2cf9a24a7e7972c6b289e5d6a4a` | to_lan=0/SPDSVC + rnr_dmem 轮询 |
| p215HF | `97bf3fe0729fd74b6ddd659bc21836b1` | tx_flow=1 |
| p215Q | `9b02b7f6327ff99b27991813477fb668` | tc=1 ssid=1 |
| p216A | `35c39e578a398aaf01c8e4fd586c09e4` | 基线 |
| p216P | `0d357701a3c8c25009452a5f49724857` | def_flow_mode=0（pkt mode） |
| p216Q0c | `b8b2a028ff0db74e2d8aa1aa558b87bb` | e5_queue=0x10c→byte24 0x0c |
| p216Q1 | `ab23222339956cecb8bbec06d7bff10e` | e5_queue=1 |
| p216Q2 | `04c896e1e71e10dddac5cbb40c2c5621` | e5_queue=2 |
| p216SPD | `4d8f66b68b4011362ad4a94423743b85` | e5_actions=0x2000 |

### 4.2 ko md5（strip 后；未 strip 原件在 `port/xrdp/m3-build*` 或构建日志）

| ko | md5 | ko | md5 |
|---|---|---|---|
| p203 | `ac3e67c23d68c36a1916e7d146b72baa` | p204 | `eab6638c0df5f9fd1a4ce2ddda2a33b5` |
| p205 | `1ff39f83c5e17713f5dd7cd3b3b5c62a` | p206 | `a84189ba04d639c8d3c3527588336707` |
| p207 | `c0889abb8b0dad79dd4eddd87fdff7dd` | p208 | `7c8053ed5c3118bed33ba550c3b04a65` |
| p209 | `9c3b9a621b7950fba38bd29245c2ded5` | p210 | `39d4e18ccdbc4bc61b3185c775c24493` |
| p211 | `8cc55ade231e6394cd1453414284cd90` | p212 | 复用 p211 |
| p213 | `a5fa3437a1e767c22dc9b20ab89bb8f7` | p214 | `9e92298f0b635832eb7200b58ce23864` |
| p215 | `9b29a6b01d852eb81f1fb49b272056c6` | p216 | `53ed63fd61450fedee0720d35bd75e99` |

注：`k618p216*` 基镜像为 `k618p213.elf`（sha256 `0de8816b291789c933ce3159f2f7ae7492fd656bfc0b0fe0ec277809dbe2feb5`），p213 基镜像为 `k618p211.elf`（sha256 `fa89d51bcec47308747ddb7028f51a2b1edeee200495089e0b0f616037ca3067`）；p206 基镜像 `k618p205.elf`。p216 构建脚本校验了 base/DTB/历史产物 sha256，且每个 ELF 回读嵌入 ko/overlay 后与输入一致。

## 5. 改动/新增文件清单（本次归档）

驱动（相对 p201 基线，仅 3 个 .c 有差异）：
- `port/xrdp/xrdp_m3_probe_main.c`（M1/ARL、bridge ISO、TX QOS、E1–E5、debugfs）
- `port/xrdp/xrdp_m3_netdev.c`（ARL learn hook on SFP RX、bridge/offload 相关）
- `port/xrdp/xrdp_m3_sfp_dp.c`（SFP/vport0 支持）
- `port/support/*`：无差异（`sfp_ae.c`、`bcm_support_probe.c` 与归档 p201 相同；前者 sysfs 由 main.c 提供 alias）

构建/测试脚本与 overlay（`port/owrt-test/`，新增 p203–p216）：
- `p203_build.py`、`p203_overlay/`、`p203a_overlay/`
- `p204_build.py`、`p204_overlay/`、`p204b0_overlay/`、`p204e2_overlay/`
- `p205_build.py`、`p205_overlay/`
- `p206_build.py`、`p206_overlay/`
- `p207_build.py`、`p207_overlay/`、`p207a_overlay/`、`p207ab_build.py`、`p207b_overlay/`、`p207c_overlay/`、`p207d_build.py`、`p207d_overlay/`
- `p208`/`p209`/`p210`/`p211`/`p213`/`p214`/`p215`/`p216` 的 `*_build.py`、`*_overlay`（含变体）与 `*_variant.py`、`*_round.sh`；`p212_build.py`+`p212_overlay_{b,c,d0,d1}`+`p212_variant.py`
- `p208-build.txt` … `p216-build.txt`（构建/哈希/回读记录；p203–p207 无独立 build.txt，哈希见对应文档）

文档（`docs/plans/`）：
- 新增 24 篇 `M8-hwaccel-*.md`（`recon-stock`、`recon-crysister`、`recon-l3`、`m1`、`m1-results`、`m1-aging-results`、`m2-spike`、`m2-spike-results`、`openwrt`、`e3-results`、`e3b-results`、`e3b2-results`、`e3b3-results`、`e5-results`、`e5-rootcause`、`p205-results`、`p206-results`、`p209-results`、`p210-results`、`p212-results`、`p213-results`、`p214-results`、`p215-results`、`p216-results`）
- 新增本篇 `M8-hwaccel-WRAPUP.md`
- 更新 `M8-b1-results.md`（§4 表新增 p201–p216 行、§8.7–8.13 结果文档索引）
- 更新 `M8-WRAPUP.md`（顶部状态 + §1 表新增"硬件加速"行/指南）
- 更新 `README-M8.md`（硬件加速摘要 + `M8-hwaccel-WRAPUP.md` 指引）

未入库（体积/测试产物）：所有 `k618p*.elf/.dtb`、`*.ko`、测试日志与截图（保留在本机 `port/owrt-test/` 与 `/mnt/c/tftproot`）。

## 6. 构建方法（可复现）

- **环境**（p208–p216 口径，KDIR 为本机 ImmortalWrt 6.18 构建树）：
  ```bash
  export PATH=/home/enthlinn/BGW320/immortalwrt/staging_dir/toolchain-aarch64_cortex-a53_gcc-15.3.0_musl/bin:$PATH
  K=/home/enthlinn/BGW320/immortalwrt/build_dir/target-aarch64_cortex-a53_musl/linux-bcm6858_generic/linux-6.18.69
  make -C $K M=/home/enthlinn/BGW320/port/xrdp MO=/home/enthlinn/BGW320/port/xrdp/m3-build \
    XRDP_BUILD_M3=1 ARCH=arm64 CROSS_COMPILE=aarch64-openwrt-linux-musl- modules
  # 产物 port/xrdp/m3-build/xrdp_m3_probe.ko（保持未 strip 原件）
  aarch64-openwrt-linux-musl-strip --strip-debug -o port/xrdp/xrdp_m3_probe.pNNN.ko \
    port/xrdp/m3-build/xrdp_m3_probe.ko
  nm -u port/xrdp/xrdp_m3_probe.pNNN.ko | wc -l   # 154（p208–p216）
  ```
  注：p208 曾出现旧 `.o`/modpost 异常（`Module.symvers`/modpost error 2），清理 `m3-build` 内 `.o/.cmd` 后完整重建解决；每次构建 log 在 `port/owrt-test/logs/pNNN-m3-build.log`；p211/p213/p215/p216 的主机 main.c warning=0/error=0（仅 vendor/modpost 提示）。
- **打包/嵌入**：复用 `port/owrt-test/repack_m3.py`；`p216_build.py` 以 `k618p213.elf` 为 base，替换 `lib/modules/6.18.69/xrdp_m3_probe.ko` 与 `etc/modules.d/60-xrdp-m3`（每个变体一个 overlay），DTB 用 `k618p213.dtb`；对每份输出校验：
  - 除替换路径外所有条目字节与 base 一致（`entries=801, real=800`）；
  - 回读嵌入 ko 的 sha256 == stripped ko；回读 overlay == 对应 overlay 文件；DTB sha256 一致；
  - 记录 `raw/padded/slack` 与 ELF md5/sha256（p216 slack 2,681,652 B；p213 slack 2,674,692 B）。
- **上板方式**：`port/owrt-test/p125_boot.py`（`IFINDEX=20 SET_PORT=1 TAG=pNNN`，CFE set_port 1 → ldt dtb → r elf）冷启；每轮 HA off、0 eMMC 写入；板测由 board-b1 执行。p216 有 `p216_variant.py`/`p216_round.sh` 自动化六变体。

## 7. 遗留问题与下一步

1. **M2/E5（暂停，U-A）**：NATC 命中已证（US/DS 表），但无出口 L2 重写帧。下一步方向（按 `M8-hwaccel-e5-rootcause.md`）：
   - 继续追 0x263c 公共尾之前的丢点（`results[2][15:8]` 写回、cmd=8 消息体/不可见操作数、canonical copy）；
   - 找 0x278c/0x263c 之外真正发帧入口（dispatcher → BBH / host TX ring? 参考 p206 L2 ARL 路径绕过 fw4）；
   - 修正 `e5_dump_pb` 对命中帧 packet buffer 的采样时点（命中瞬间抓写回前后）；
   - 修复 `m2_natc` 的 `del`/同 key 重加只删最近一条的已知限制；复核 `queue_byte24=224` debug 字段偏移（p216 文档 §7.3 第 4 点）。
2. **SFP vport0 L2 硬件直转未通**：p206 只验证 LAN vport1/2/5（bridge hash 只有 vport1..5 五条，无 vport0）；`M8-hwaccel-p205-results.md` V0 确认缺 vport0 项。需补 vport0 bridge hash + 隔离 map + US/DS 路径验证（p209 已使 SFP flow0 `forw_mode=flow`，但未完成桥接）。
3. **未知 DA/FDB 同步**：M1 只学习 SA + 配套 da_fwd ARL；未知 DA 仍 trap 到 CPU 做软件桥/ARP；未实现 FDB 同步到 ARL / 泛洪控制。ARP 广播在 p205 期间观察到动态 `.77` 需要静态邻居（桥泛洪/ARP trap 行为待定）。
4. **吞吐/CPU 占比量化**：**已量化（2027-01-01，见 `M8-hwaccel-perf-results.md`）**：硬件路径 909–917 Mbps（pps 77.2–77.9k，线速 ~948–956 Mbps）、CPU idle 99.5%/softirq 0%/IRQ36 仅背景、netdev 0；CPU 桥接（p206c0）839–903 Mbps、idle 86–88%、softirq ~7.1%、IRQ36 ~3.7k/s、~0.5 核；未知 DA 仅 `m3lan0 rx`/reason17。剩余：多口并发（port0/1/2/4/SFP）、2.5G/10G 场景、真实 `bridge_iso_map=0` 可控软件桥对照，以及温度/功耗（当前 `temp=NA`）。
5. **计量与日志**：HA metering W 在 p204/p205/p207/p208/p215/p216 多轮不归零（6–13 mA），entity/siblings/ping 已 off，属台架问题待查；dmesg marker 被启动日志覆盖（可提高 loglevel/提前打印或依赖 ko md5）。
6. **运行期配置**：`arl_learn=1` 默认关闭，生产镜像需在 overlay 显式开启（p203/p203a/p204+ overlay 已带 `arl_learn=1 arl_age_sec=300`）；`bridge_iso_map=0x3f`、`tx_qos_map=1` 为 L2 直转必需；E5 参数必须保持默认关闭，避免影响 L2 路径。

## 8. 关键文档索引

| 文档 | 内容 |
|---|---|
| `docs/plans/M8-hwaccel-recon-stock.md` | stock/Xrdp 硬件路径调研（L2/L3/flow cache/NATC 基线） |
| `docs/plans/M8-hwaccel-recon-crysister.md` | crysister 开源 6858 对照 |
| `docs/plans/M8-hwaccel-recon-l3.md` | L3/NATC flow offload 调研（§3.5/§5 E5） |
| `docs/plans/M8-hwaccel-openwrt.md` | OpenWrt 侧接线（fw4/桥/系统） |
| `docs/plans/M8-hwaccel-m1.md`、`M8-hwaccel-m1-results.md`、`M8-hwaccel-m1-aging-results.md` | M1 设计/学习+move+老化板测（p203/p203a） |
| `docs/plans/M8-hwaccel-m2-spike.md`、`M8-hwaccel-m2-spike-results.md` | M2 E1–E3 spike（p204e2） |
| `docs/plans/M8-hwaccel-e3-results.md` | p202 E3 静态 ARL 证伪 + E1 ffc |
| `docs/plans/M8-hwaccel-e3b-results.md`、`M8-hwaccel-e3b2-results.md`、`M8-hwaccel-e3b3-results.md`、`p205-results.md`、`p206-results.md` | E3b p204/p204b0/p205 诊断、p206 QOS 修复与通过 |
| `docs/plans/M8-hwaccel-e5-results.md`、`M8-hwaccel-e5-rootcause.md` | E5 p207–p216 全记录与固件反汇编根因（U-A） |
| `docs/plans/M8-hwaccel-p209-results.md` … `p216-results.md` | p209–p216 各轮板测（DS/US、txflow、DMEM、单变量矩阵、e5_dump_pb） |
| `docs/plans/M8-hwaccel-perf-results.md` | p206 / p206c0 L2 硬件桥吞吐与 CPU 绕过量化（方法、全表、未知 DA、局限） |
| `docs/plans/M8-b1-results.md` | M8 板测总表（§4 含 p201–p216；§8.7–8.13 索引） |
| `docs/plans/M8-WRAPUP.md` | M8 总收尾入口（状态/表格/续做提示） |
| `docs/plans/M8-dp3b-design.md`、`M8-dp4-results.md`、`M8-sfp-*.md` | 前置：ARL/静态组播、DP4 TX/FPM、SFP+ AE10 |
