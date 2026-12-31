# M8 E3b-3：DS TX QOS mapper 映射修复与只读诊断（p206）

日期：2026-12-31。写域：`port/xrdp/xrdp_m3_probe_main.c`、`port/owrt-test/p206_build.py`、
`port/owrt-test/p206_overlay/`、`port/owrt-test/p206-run.log`、本文件。未上板、未写 eMMC、未 commit。

## 1. 根因复述与确认

- p204 B3（E3b 桥修复已生效仍不通）的帧在入口 netdev RX 可见，但目标 pktmon 为 0，CPU TX 路径正常。
- 对照 `rdd_qos_mapper_init()`（stock `port/rdpa-core/rdd/rdd_qos_mapper.c:45-74`，
  由本模块 `data_path_init -> rdd_data_structures_init` 在同一模块实例内调用）：
  - `RDD_TC_TO_QUEUE_8_TABLE[0..63]`、`RDD_PBIT_TO_QUEUE_8_TABLE[0..63]` 全部填入 drop 队列 0；
  - `TX_FLOW_TABLE[0..319].qos_table_ptr` 全部置 64（`RDD_TX_FLOW_QOS_TABLE_PTR_INVALID`），valid 清零。
- p192/p205 建链只调用了 `rdd_basic_scheduler_cfg/queue_cfg`、`rdd_set_queue_enable`、
  `rdd_tx_flow_enable`，**从未建立 DS TC/PBIT→QM queue 的 QOS mapper 表**，也没有给
  `TX_FLOW_TABLE[0x100|vport].qos_table_ptr` 分配有效表。CPU TX 路径因直接携带
  `first_level_q` 绕过 TX_FLOW/QOS mapper，所以正常；硬件 FWD 走 DS TM 时读到
  `qos_table_ptr=64`（drop/invalid）→ 静默丢弃，无 trap、无入口 RX，与 p204 B3 吻合。
- 本模块内 `data_path_init()` 调用的 `rdd_qos_mapper_init()` 和 `rdd_tc_to_queue_entry_set()`
  使用同一份静态状态（已确认 `data_path_init`、`rdd_data_structures_init`、`rdd_qos_mapper_init`、
  `rdd_tc_to_queue_entry_set` 均在 `xrdp_m3_probe.ko` 内定义，stage3 中 `data_path_init`
  先于 `xrdp_m3_tx_setup()` 执行），因此不需要跨模块共享表号。

## 2. 代码改动（`port/xrdp/xrdp_m3_probe_main.c`）

| 行号 | 改动 |
|---|---|
| 85 | `#include "rdd_qos_mapper.h"` |
| 106 | `XRD_M3_VERSION` 升为 `m3-2026-12-31-p206` |
| 396-401 | 新模块参数 `tx_qos_map`（int，默认 **1**，0444）：1=建立 DS TC/PBIT 映射与 TX_FLOW qptr；0=跳过（恢复 p205 行为，A/B 用） |
| 2282-2327 | `xrdp_m3_tx_port_setup_one()` 在 `rdd_set_queue_enable(qm_q,1)` 之后、`rdd_tx_flow_enable()` 之前：`sz=8`；对 tc=0..7 调 `rdd_tc_to_queue_entry_set(port+1, rdpa_dir_ds, &sz, tc, txp[port].qm_q)`；对 pbit=0..7 调 `rdd_pbit_to_queue_entry_set(port+1, rdpa_dir_ds, pbit, txp[port].qm_q)`；随后用 `RDD_TX_FLOW_ENTRY_VALID_READ_G` / `RDD_TX_FLOW_ENTRY_QOS_TABLE_PTR_READ_G` 回读 `TX_FLOW_TABLE[0x100|vport]`，打印 `xrdp_m3: tx: qos_map port=.. vport=.. qos_table_ptr=.. qm_q=.. tc0..7/pbit0..7->q..`；若回读 `qptr >= RDD_DS_QOS_MAPPER_ID_MAX_TABLES(32)`（含 64=drop）或 setter 返回错误，打印 `pr_err` 并返回错误（不 panic） |
| 8882-8934 | 只读 `xrdp_m3_tx_qos_format()` / `xrdp_m3_diag_tx_qos(tag)`：逐 ready 口输出 TX_FLOW valid/qos_table_ptr、qm_q、tc_q[0..7]、pbit_q[0..7]；`qos_table_ptr==64` 标记 `(INVALID/drop)`，>=32 标记 `(OUT_OF_RANGE)`，并给 `qptr` 初值 `RDD_QOS_MAPPER_ID_MAX_TABLES` 防编译未初始化 |
| 8945、12248 | `xrdp_m3_diag_tx_path()` 与 `xrdp_m3_live_dump()`（`echo 1 > /sys/module/xrdp_m3_probe/parameters/diag_dump`）均调用 `xrdp_m3_diag_tx_qos()` |
| 3366-3398、4090-4092 | debugfs 只读文件 `/sys/kernel/debug/xrdp_m3/tx_qos`（0444，`xrdp_m3_tx_qos_format`，快照到 2048 B 缓冲） |

### 2.1 映射写入细节

- 仅对 `xrdp_m3_tx_port_setup_one()` 实际启用的 LAN lport（p206 overlay `lport_ports=0x13
  nd_lport_mask=0x13` → lport 0/1/4，对应 vport 1/2/5、qm_q 160/161/164）建立映射；未启用口不建。
- 入口参数沿用 p205 已验证的 `port+1`（vport，stp 0..5）与 `rdpa_dir_ds`；内部宏
  `PORT_OR_WAN_FLOW_TO_TX_FLOW(port+1, rdpa_dir_ds)` → `0x100|vport`，与 p205 `tx_flow` 回读地址一致。
- `_rdd_qos_mapping_entry_set()` 对同一 tx_flow 重复调用时直接返回已分配表号，幂等；3 个口只占
  DS qos mapper 的 3 个表项（DS 上限 32 个，`RDD_QOS_MAPPER_ID_MAX_TABLES=64`，`qptr=64` 表示 invalid/drop）。
- setter 在分配失败时仍返回 BDMF_ERR_OK，因此显式做 **TX_FLOW 回读自检**（`qos_table_ptr < 32`），
  不依赖 setter 返回值。
- 调用顺序：queue 使能 → qos 表与 TX_FLOW qptr 写入 → `tx_flow_enable` 置 valid。
  `rdd_tx_flow_enable()` 只写 valid 位，不清 qptr。
- 未覆盖：SFP/vport0 的 US 路径及 vport3/4 未启用的口；本次仅解决 E3b 的 LAN→LAN DS 硬件转发。

## 3. 诊断使用与预期值

- dmesg 自检行（stage3 tx setup 后，p206 冷启应出现三行）：
  `xrdp_m3: tx: qos_map port=0 vport=1 qos_table_ptr=0 qm_q=160 tc0..7/pbit0..7->q160`（qptr 实际值可能为
  0/1/2，三个口互不相同且均 < 32；只需 `<32` 且非 64）。
- `cat /sys/kernel/debug/xrdp_m3/tx_qos`（或 `echo 1 > /sys/module/xrdp_m3_probe/parameters/diag_dump`
  后 dmesg `live[...] tx_qos[...]`）应显示对每个 ready 口：
  `tx_flow=0x101 valid=1 qos_table_ptr=0 qm_q=160 tc_q=... pbit_q=...`，其中 `tc_q[0..7]`、
  `pbit_q[0..7]` 每个字节都等于 `QM_QUEUE_TO_BYTE_QUEUE(qm_q) = qm_q - ds_start`（160/161/164 → `00`/`01`/`04`；
  `rdd_qos_mapper.c:42` `QM_QUEUE_TO_BYTE_QUEUE(q) = (q < ds_start ? q : q - ds_start)`），无 `(INVALID/drop)`/`(OUT_OF_RANGE)`。
  （p206 板测曾把 `00/01/04` 误记成与“预期 a0/a1/a4”偏差；已按 `rdd_qos_mapper.c:42` 更正，回读正确，无需改代码。）
- p204 已纳入现有 `diag_dump` 的 various 计数器：`various[80]`(DROP_DISABLED_QUEUE)、
  `various[81]`(DROP_DISABLED_TX_FLOW)、`various[84]`(BRIDGE_FLOODING) 等。p206 板测前后对比。

## 4. 构建与产物

- 构建方式沿用 p205 内核树/工具链：
  `make -C <linux-6.18.69> M=port/xrdp MO=port/xrdp/m3-build-p206 XRDP_BUILD_M3=1 ARCH=arm64 CROSS_COMPILE=aarch64-openwrt-linux-musl- STAGING_DIR=<staging> modules`。
- 结果：**BUILD_RC=0**；`xrdp_m3_probe_main.c` **0 warning / 0 error**。全量编译有 6 条既有 vendor 头
  warning（2 类 × 3 个 TU：`bdmf_system_common.h` ignored-qualifiers、`access_macros.h` FIELD_GET redefined），
  非本次引入；最终仅 main.o 增量重编后为 2 条同源 vendor header warning。`nm -u` 未解析符号 **154 个**。
- 未 strip 原件：`port/xrdp/m3-build-p206/xrdp_m3_probe.ko`（7,093,568 B，md5 见构建日志）。
- strip（`--strip-debug`）：`port/xrdp/xrdp_m3_probe.p206.ko`
  - 大小 **1,763,168 B**
  - md5 `a84189ba04d639c8d3c3527588336707`
  - sha256 `62f0fe5bc3b0441771c081465f2b37bc91f9c62093cf6df17d0539307a9441f8`
  - 含 `m3-2026-12-31-p206` 字符串。
- 打包脚本：`port/owrt-test/p206_build.py`（基于 `p205_build.py`，base=`k618p205.elf`，校验
  base sha256=`70748ac0…15e0e`、base ko sha=`b2cf71db…c7e7`，替换 `etc/modules.d/60-xrdp-m3`
  与 `lib/modules/6.18.69/xrdp_m3_probe.ko`，其余 cpio 条目逐字节保留，回读校验）。
- 构建日志：`port/owrt-test/p206-build.log`。
- **`k618p206.elf`**（43,425,800 B）：
  - md5 `9de9d47d36aa9965541c0e2a7aa10ef3`
  - sha256 `a74149907e10338d2df71cc209215e74e4a794e7c59760b26a931c6604a8989f`
  - entries=801 real=800 raw=28869152 padded=28869632 slack=2700804
  - 回读 embedded ko sha256=`62f0fe5b…441f8`（等于 stripped ko）。
- **`k618p206.dtb`**（7,661 B，= `k618p152.dtb` / `k618p205.dtb`）：
  - md5 `3e9ecab17c3cfdecfec12f151f0342bc`
  - sha256 `910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5`
- overlay 参数行（`p206_overlay/etc/modules.d/60-xrdp-m3`，sha256 `5fedb8aa…67d9`）：
  `xrdp_m3_probe stage=3 enable_writes=1 lport_ports=0x13 nd_lport_mask=0x13 phy_init=1 phy_poll=60 phy_poll_interval_ms=100 phy_wait_ms=30000 link_cfg=1 netdev_mode=1 diag=0 pon_mode=ae10 pon_laser=1 sfp_dp=1 sfp_dp_mask=0xf sfp_rx_path=0 sfp_tx_path=1 sfp_us_queue=-1 sfp_fix_mask=0x3f sfp_dp_diag=1 arl_learn=1 arl_age_sec=300 bridge_iso_map=0x3f def_flow_mode=0 ffc=0 tx_qos_map=1`
- 部署：`/mnt/c/tftproot/k618p206.{elf,dtb}` 与 router `root@192.168.6.2:/tmp/tftp/k618p206.{elf,dtb}` 均已就位，
  md5 与本地一致（`9de9d47d…10ef3` / `3e9ecab1…42bc`）；router `/tmp` 67% 使用。

## 5. 风险与回退

- **回退**：`tx_qos_map=0` 跳过映射（不分配表、不改 `TX_FLOW` qptr），恢复 p205 行为；可重建 overlay 做 A/B。
- **表资源**：占用 DS QOS mapper 表 0..2；只要 3 个 LAN vport，不会触及 64 上限。重复 tx setup 幂等。
  当前未调用 `rdd_qos_mapper_invalidate_table()`；模块卸载未释放表号（与 p205 的 TX_FLOW/scheduler 资源
  同样依赖重启或 stock reset，本阶段接受）。
- 仅 LAN vport 1/2/5 路径；SFP vport0（US）未处理，若 B3 后续涉及 SFP→LAN 需另行映射。
- 诊断读取 `txp.ready` 未加锁（只读快照，最坏略旧，不影响数据面；写映射在 setup 时单线程执行）。
- 本修复针对“TM 因 `qos_table_ptr=64` 丢弃”的假设；若 p206 B3 仍失败，需抓 `various[80]/[81]/[84]`
  增量与 bridge cfg（`m1_bridge`）判断是 QOS 映射未生效（看 qptr 回读）还是后续桥/VLAN 路径问题。

## 6. 板测判据（REF，供 board-b1）

1. 冷启确认 dmesg `m3-2026-12-31-p206 loaded`，并确认 3 条 `tx: qos_map ... qos_table_ptr=<32` 日志；
   `cat debugfs/xrdp_m3/tx_qos` 三个口 valid=1 且 tc_q/pbit_q 全等该口 `qm_q - ds_start`（0/1/4；见 §3 更正）。
2. 记录 `various[80]/[81]/[84]` 与 if12/14/20/27 的 netdev rx / pktmon 基线。
3. 跑 E3 同一组流：if20↔if27、if14↔if20、if12→if20（各 5–20 包），预期：
   - 目标 pktmon 正常 count、ping 通；
   - 入口 netdev rx 不再随后续包持续增长（硬件 FWD）；
   - `various[80]`（DROP_DISABLED_QUEUE）、`various[81]`（DROP_DISABLED_TX_FLOW）不增长；
   - 若 `various[84]` 增长，说明卡在 bridge flooding（与本修复正交，需进一步查桥/学习项）。
4. 若仍 fail：保留 `tx_qos` 快照、`diag_dump` 前后 various、bridge dump，回报 board-b1。
