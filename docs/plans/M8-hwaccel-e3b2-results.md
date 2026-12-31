# M8 硬件桥 E3b-2：VPORT_CFG / BRIDGE_CFG 运行时可写诊断（p205）

日期：2026-12-31
TAG：**p205**（未上板；构建完成）
基线：p204（p203 ko 含 M1 学习/aging + M2 E1/E2/E3 诊断 + E3b `bridge_iso_map=0x3f`）
产物：`port/owrt-test/k618p205.elf` / `k618p205.dtb`，已拷 `/mnt/c/tftproot`

## 1. 背景与 p204/E3 结论

- `docs/plans/M8-hwaccel-e3b-results.md`：p204 冷启后 4 条动态 ARL 项（da_fwd=1，vport=5/0/2/1）均写/读回正常并命中，但 if20↔if27、if14↔if20、if12→if20 的跨 vport 转发在出接口 pktmon 全 0，入口 netdev rx 增长（帧被 trap 到 CPU）。
- 已确认 ARL 静态/学习路径与 ARL key/ext 编码正确；剩余差异集中在**跨端口过滤/隔离相关的 vport 与 bridge 配置**，而不是 ARL 表本身。
- p204 的 E3b 已把 `result.port_isolation_map_15_0/23_16/31_24` 设为桥成员位图（`bridge_iso_map=0x3f`），并在 vport_cfg 设置处写了 `egress_isolation_map=0x3f`；但 **vport cfg 的 `ingress_isolation_en` / `egress_isolation_en` / `ingress_filter_method`** 仍为默认，且 `BRIDGE_CFG` 只看回读未做运行时可调；另外 stock 初始化里 `ingress_isolation_en` 与跨端口路由（method=1）可能并未由 M8 打开。
- p205 不再猜测未知寄存器，只开放 **已确认存在** 的 `RDD_VPORT_CFG_TABLE` 与 `RDD_BRIDGE_CFG_TABLE` 字段读写，供板测逐项开启/回滚以定位根因。

## 2. 寄存器/字段核对（源码证据）

### 2.1 VPORT_CFG（PON_6858 `rdd_data_structures_auto.h`）

- 结构 `RDD_VPORT_CFG_DTS` 单条有效但 `RDD_VPORT_CFG_TABLE` 的 `entry[]` 上限为 40；我们只使用 **vport 0..7**（`XRD_M3_M1_VPORT_MAX=8`）。
- AG 的 `..._vport_cfg_ex_entry_get/set` **只覆盖**：`discard_prty`、`sa_lookup_en`、`da_lookup_en`、`sa_lookup_miss_action`、`da_lookup_miss_action`（写入口只填这 5 字段，其余字段由 AG 内部读改写保留结构布局，但并非全部字段都有 get/set 参数）。
- 其余字段有**独立 AG getter/setter**（`rdd_ag_processing_vport_cfg_ex_*_get/set`）：
  - `ingress_filter_method`（取值 0/1，`set` 校验 >1 返回 `-EINVAL`）
  - `egress_isolation_en`、`ingress_isolation_en`
  - `egress_isolation_map`
  - `ingress_filter_profile`（真实 AG 读写，允许 0..63）
  - `protocol_filters_dis`、`flow_control_*`、`policer`、`viq`、`ls_fc_cfg`、`ls_fc_*`
- **重要核对结果：`RDD_VPORT_CFG_DTS` 中没有 `ingress_isolation_map` 字段**（只有 `ingress_isolation_en` 与 `egress_isolation_map`），因此 `set <v> ingress_map=...` 返回 `-EOPNOTSUPP`，不会静默忽略或误写其他字段。p205 的 `V3` 只做 per-vport `egress_isolation_map=0x3f` 并包含 vport0（若 `sfp_dp=1`）。
- `rdd_ag_processing_vport_cfg_ex_entry_set(vport, &cfg)` 包装：先按 `vport` 从 LS/US/DS 3 个 core 读取三份原始值，替换结构（保留非参数化字段的读回值），再写回三组表。p205 读写都复用该 AG 接口。
- 表地址数组 `RDD_VPORT_CFG_TABLE_ADDRESS_ARR[16]` 只有 core 4..15 有效（0..3 为 0）；`RDD_*_TABLE_PTR(core)` 宏为 `(T *)(DEVICE_ADDRESS(rdp_runner_core_addr[core] + ADDRESS_ARR[core]))`。直接指针访问时**必须给宏整体加括号** `(RDD_..._TABLE_PTR(c))->entry[...]`，否则 `->` 先于强制转换解析（p205 编译时已修）。

### 2.2 BRIDGE_CFG（PON_6858 `rdd_data_structures_auto.h` + `rdd_bridge.h/.c`）

- 结构 `RDD_BRIDGE_CFG_DTS` 8 字节：byte0 bit7=`hit`、bit6=`fw_failed`、bit5=`vlan_agg`；byte1 bit0=`results_available`；bytes2-3=`res_offset`；bytes4-5=`ctx_offset`。
- 3 个模块实例：`RDD_BRIDGE_CFG_TABLE_LS_0=0`、`US_1=1`、`DS_2=2`；`RDD_BRIDGE_CFG_TABLE_ADDRESS_ARR` 同样仅 core 4..15 有效；宏 `RDD_BRIDGE_CFG_TABLE_READ_G/WRITE_G` 会遍历所有有效 core 写入相同值。
- M8 bridge 模块初始化（`port/xrdp/gen-src/rdp_subsystem/rdd_bridge.c`）当前写入：DS 模块 `hit=1 fw_failed=0 vlan_agg=0 results_available=0`（`lkps_ready=0` 是 stock 设计），US/LS `results_available=1`；同时写入 res/ctx offset。p205 的 `V4/fix` 以“保留 lsb 之外位、重写 hit=1/failed=0/agg=0，LS/US avail=1、DS avail=0”为原则重写这 3 条，与原初始化值一致，便于排除初始化竞态/被覆盖。
- Bridge/VLAN hash 表：`drv_hash_key_get/get_context` 支持 `HASH_TABLE_BRIDGE_AND_VLAN_LKP`；key 字节 4..7 为 little-endian：`vid` 在 bits 0..11，`vport` 在 bits 12..17；ctx 的 ext[2] 为标志位，ext[3]=iso bits16..23（ext[4]=iso bits0..7，ext[5]=iso bits8..15，int[2]=iso bits24..31，int[1]=profile）。p205 `m1_bridge` 只读扫描 `tbl_size`（每引擎 64，4 引擎合计 256 个相对索引），有效项打印 `vport/vid/flags/iso` 与原始 key/ctx。**p205 不修改 hash 表项**；当前 M8 只对 vports 1..5 写了 bridge hash，若板测发现 hash 表缺 vport0，则属后续补充项（见 §7 风险）。

### 2.3 与 p204 的关系

- p205 **不改** p204 的 `vport_cfg` 初始化值、`bridge hash` 生成逻辑或 `bridge_iso_map=0x3f` 默认值；仅在 `XRD_M3_VERSION` 升为 `m3-2026-12-31-p205`，并新增运行时 debugfs 控制。因此 p205 默认行为 = p204 默认行为。
- 生产 overlay 保留 p204 的 eth 产线参数（`lport_ports=0x13 nd_lport_mask=0x13 phy_init=1 phy_poll=60 phy_poll_interval_ms=100 phy_wait_ms=30000 link_cfg=1 netdev_mode=1 diag=0`）以及 `pon_mode=ae10 pon_laser=1 sfp_dp=1 sfp_dp_mask=0xf sfp_rx_path=0 sfp_tx_path=1 sfp_us_queue=-1 sfp_fix_mask=0x3f sfp_dp_diag=1 arl_learn=1 arl_age_sec=300 bridge_iso_map=0x3f def_flow_mode=0 ffc=0`。

## 3. 新增 debugfs 接口（`/sys/kernel/debug/xrdp_m3/`）

`netdev_mode=1` 时由 `xrdp_m3_debugfs_init()` 注册（:3960，注册行 :3998/:4003/:4008；ready 行 :4013）。所有读写共用 `xrdp_m3_dbg_tx_lock` 互斥锁；所有表访问前检查 `rdp_runner_core_addr[core]` 与 address_arr 非零，防未 remap 时 fault。

### 3.1 `m1_vport`（0644，rw）

读：对 vport 0..7 逐条打印：

```
m1_vport[<v>]: rc=<0|err> sa_en=<0|1> da_en=<0|1> sa_miss=<0|1> da_miss=<0|1> egress_en=<0|1> ingress_en=<0|1> egress_map=<hex> method=<0|1> profile=<hex> ls_fc=<0|1> raw4=.. raw15=..
```

`raw4`/`raw15` 为直接读取 core4 与 core15 表项的 8 字节原始值，用于核对各 runner core 是否一致（p204 结论：AG set 会写全部有效 core 4..15）。

写命令（`echo` 一行）：

| 命令 | 动作 | 保存/回滚 |
|---|---|---|
| `V0` | 只读（重新打印） | - |
| `V1` | 对 vport1..5：`egress_en=1`、`ingress_en=0`、`method=0`、`egress_map=0x3f`；首次修改前保存原值 | 可用 `restore` 或 `m1_restore` |
| `V2` | 同 V1 但 `ingress_en=1`、`method=1`（开启 hash/端口路由 method 后默认 `ingress_isolation_en`） | 同上 |
| `V3` | 同 V2 且若 `sfp_dp=1` 额外对 vport0 做同样设置（map=0x3f） | 同上 |
| `set <v> key=val ...` | 对单 vport 写指定字段；key 支持 `egress_en`、`ingress_en`、`method`、`map`/`egress_map`/`vport_map`/`iso_map`、`profile`、`ls_fc`、`sa_en`、`da_en`、`sa_miss`、`da_miss`；`ingress_map` 明确返回 `-EOPNOTSUPP` | 首次写前保存原值；非法 key/值返回 `-EINVAL` |
| `restore` | 回滚所有已保存 vport + bridge 原值，并清 saved 标志 | - |

实现要点：`get` 先调用 AG 的 5 字段 entry_get，再逐项调用独立 getter（filter method、egress/ingress en、egress map、ingress_filter_profile、ls_fc）；`put` 仅写这些已知存在的字段，其余字段保持 get 读回值不动。

### 3.2 `m1_bridge`（0644，rw）

读：打印 DS/US/LS 三模块：

```
m1_bridge[<0..2>](<LS|US|DS>): rc=<0|err> hit=<0|1> avail=<0|1> failed=<0|1> agg=<0|1> res_off=<hex> ctx_off=<hex> raw4=.. raw15=..
m1_bridge_hash: table=<n> entries=<总项数>
```

随后逐项打印 bridge hash 表有效项（跳过 `skp`/`cfg==0`，最多打印前 32 项）：

```
m1_bridge_hash[<shown>]: rel=<rel> vport=<n> vid=<n> key=<16 hex> int=<6 hex> ext=<12 hex> sa_en=<0|1> da_en=<0|1> sa_miss=<0|1> da_miss=<0|1> method=<n> agg=<n> profile=<hex> iso=<hex>
```

（`rel` 为 `drv_hash_*` 逻辑相对索引，`vport/vid` 由 key bytes[4..7] 小端解析；`iso` 解析自 ext[3..5]/int[2]；若表空打印 `m1_bridge_hash: empty`。）

写命令：
- `V4` 或 `fix`：重新写 DS/US/LS 三模块 bridge cfg（只写 hit/avail/failed/agg 四个字段，`res_off/ctx_off` 不写、保持原值；置 hit=1、fw_failed=0、vlan_agg=0；LS/US 置 `avail=1`，DS 保持 stock 的 0）；首次写前保存原值并打印 `m1_bridge[...]`。
- `restore`：回滚所有已保存 vport/bridge 原值。

### 3.3 `m1_restore`（0200，wo）

任意写（如 `echo 1 > m1_restore`）触发 `xrdp_m3_m1_restore_all()`，立即回滚所有本次开机后通过 `m1_vport`/`m1_bridge` 改动并保存的原值。模块退出（`xrdp_m3_debugfs_exit()`）时也会自动调用该回滚。

### 3.4 推荐的板测命令顺序（每次只加一步，逐步判读）

```bash
D=/sys/kernel/debug/xrdp_m3
cat $D/m1_vport; cat $D/m1_bridge        # baseline 抓取（保存到串口日志）
echo V1 > $D/m1_vport                    # Test 1: 仅 egress_en + egress_map
cat $D/m1_vport
# 发 ping / 看 pktmon 目标接口计数；读 arl_dump、入口 rx
echo restore > $D/m1_vport               # 不满意即回滚
echo V2 > $D/m1_vport                    # Test 2: 再开 ingress_en + method=1
cat $D/m1_vport; cat $D/m1_bridge
# 复测；读 $D/arl_dump
echo restore > $D/m1_vport
echo V3 > $D/m1_vport                    # Test 3: 含 vport0（sfp_dp=1）
cat $D/m1_vport
# 复测 if27(SFP, vport0) 相关流
echo V4 > $D/m1_bridge                   # Test 4: 仅当 m1_bridge 的 hit/fw_failed/agg 异常时执行
cat $D/m1_bridge
# 复测；最后可 echo 1 > $D/m1_restore 回滚全部
```

如果某一步后转发成功并持续，再按 lead 的板测判据验证：100fps 小包 30s 时源/目的 MAC 不变（无 CPU 改写）、ARP 缓存正常、CPU RX/Bridge trap reason 计数不随数据帧持续增长、FPM pool 无 alloc_fail、dmesg 无 Oops/lockdep。

## 4. 源码改动清单（仅 `port/xrdp/xrdp_m3_probe_main.c`）

| 行号 | 内容 |
|---|---|
| 105 | `XRD_M3_VERSION` 更新为 `m3-2026-12-31-p205` |
| 3319–3958 | 新增 p205 E3b2 诊断块：`xrdp_m3_m1_*` 状态/读写/保存/恢复、V1/V2/V3/V4 命令、`m1_vport`/`m1_bridge`/`m1_restore` debugfs 文件操作原型 |
| 3960–4014 | `xrdp_m3_debugfs_init()` 注册 `m1_vport`(:3998)、`m1_bridge`(:4003)、`m1_restore`(:4008)，更新 ready 行(:4013) |
| 4289 / 4314 / 5872 | `xrdp_m3_dump_vport_cfg()`、`xrdp_m3_add_vport_bridge_hash()`、`xrdp_m3_init_flow_vport()`：沿用 p204，未改语义 |

编译修复记录：`RDD_VPORT_CFG_TABLE_PTR(c)->entry[v]` 必须写成 `(RDD_VPORT_CFG_TABLE_PTR(c))->entry[v]`（或先赋局部指针），否则强制转换后的 `->` 被解析为对 `DEVICE_ADDRESS(...)` 结果取成员，导致 `-EINVAL/-Werror` 类编译错误。最终代码已按此修正。

## 5. 构建与产物

沿用 p203/p204 构建链（base = `k618p203.elf`，不动 p203/p204 产物）：

- 编译目录：`port/xrdp/m3-build-p205/`（全新构建；`BUILD_RC=0`）
- 未 strip ko：`port/xrdp/m3-build-p205/xrdp_m3_probe.ko`（7,083,160 B）
- strip 后：`port/xrdp/xrdp_m3_probe.p205.ko`
  - size **1,758,336 B**
  - md5 **1ff39f83c5e17713f5dd7cd3b3b5c62a**
  - sha256 **b2cf71dbec3dc879958d8b2db5cb9a6fb4928c2fe12da25f1b3d177fda18c7e7**
- 打包脚本：`port/owrt-test/p205_build.py`；overlay：`port/owrt-test/p205_overlay/etc/modules.d/60-xrdp-m3`（547 B，sha256 `0dc31af35d7d00f6eec17dbfb2c7e5a6d4281c0a7cf0fc1709f1dc69756482b3`）
- 打包输出：
  - `k618p205.elf`：43,425,800 B，md5 **bdd021d6c5b7993552f37b4956461fff**，sha256 **70748ac0de6b1ed542f505f981b3d9218defad173be0c209523275a6def15e0e**
  - `k618p205.dtb`：7,661 B，md5 **3e9ecab17c3cfdecfec12f151f0342bc**，sha256 **910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5**（= k618p152.dtb）
  - repack 统计：`entries=801 real=800 raw=28,864,308 padded=28,864,512 slack=2,705,924`
  - 回读校验：嵌入 `lib/modules/6.18.69/xrdp_m3_probe.ko` 回读 sha256 = `b2cf71db…`（与 strip 后 ko 一致）；`/etc/modules.d/60-xrdp-m3` 回读 sha256 = `0dc31af3…`
- 日志：`port/owrt-test/p205-build.log`
- tftproot：`/mnt/c/tftproot/k618p205.elf`、`/mnt/c/tftproot/k618p205.dtb` 已拷贝并校验 sha256/md5 一致。

## 6. 静态自检

- `make`：`BUILD_RC=0`。
- `xrdp_m3_probe_main.c`：**0 warning / 0 error**；netdev.c / sfp_dp.c 自身 0 warning。
- 全构建仅 6 条告警，均为既有 vendor 头文件告警（2 类 × 3 个翻译单元）：
  - `bdmf_system_common.h:254` `-Wignored-qualifiers`（2 次重复于 main/netdev/sfp 的 include）
  - `access_macros.h:570` `FIELD_GET redefined`（同上）
- `nm -u xrdp_m3_probe.p205.ko`：**154** 个未解析符号（与 p204 同量级，均为内核/厂商导出；新增仅 `debugfs_create_file_full`、`debugfs_create_dir`、`debugfs_remove` 等内核 debugfs 符号）。
- `nm` 确认 p205 新增符号已链接：`xrdp_m3_dbg_m1_vport_{read,write}`、`xrdp_m3_dbg_m1_bridge_{read,write}`、`xrdp_m3_dbg_m1_restore_write`、`xrdp_m3_m1_vport_{get,put}`、`xrdp_m3_m1_bridge_{get,write,fix}`、`m1_vsaved`、`m1_bsaved`。
- 全部 ARL 入口沿用 p203 的 `g_arl_mtx`；p205 仅新增 VPORT/BRIDGE 表访问，全部走 `xrdp_m3_dbg_tx_lock` 并做 `table_ok` 检查。

## 7. 风险与未决项

1. **ingress isolation 的 method 语义**：`ingress_filter_method=1` 是 M8 stock 的 hash 端口路由模式；`V2` 打开它可能同时改变普通桥接/VLAN 行为，因此板测必须先 `V0→V1→V2→V3` 逐级加、每级观察不通过即 `restore`。p205 回滚已保存首次修改前的完整字段，但**模块卸载不会恢复硬件寄存器**（需重启/重新加载 baseline 镜像），文档已明确。
2. **`ingress_isolation_map` 不存在**：`RDD_VPORT_CFG_DTS` 只有 `ingress_isolation_en` 与 `egress_isolation_map`；若主板硬件过滤实际由其他表（如 bridge hash 的 ext iso 位或 vport 的 `viq`/policer）控制，需后续以 `m1_bridge` hash 读回与 stock 对比继续定位。
3. **bridge hash 缺 vport0 的疑点**：p204 只给 vports 1..5 添加了 bridge/VLAN 上下文 hash 项（p205 只读扫描，不补写）；如果 `m1_bridge` 输出确认没有 vport0 项且 `V3` 仍不能使 SFP(vport0) 出向转发，则下一步需加 `HASH_TABLE_BRIDGE_AND_VLAN_LKP` 的 vport0 项（需确认 stock bridge 的 vport0/VLAN 上下文）。
4. **直接 raw 指针**：`raw4/raw15` 仅在 `table_ok` 时读取；实际写入通过 AG 的循环 core4..15 完成，若板测两核不一致属硬件/remap 问题，需抓 `m1_vport` 的 raw4/raw15 判断。
5. **`m1_bridge` hash 扫描解码**：ext/int 字段为 p203 已确认布局（`iso` → ext[3..5] + int[2]）；若某些 ARL/bridge context 走不同 layout，打印的 `flags/iso` 可能为 0，但 raw key/ctx 仍在，可用于人工比对；`rel` 序号为逻辑相对索引（0..255），与 `drv_hash_*` 的 rel_idx 一致。
6. **运行时写表与 p204 默认路径的并发**：`init_flow_vport` 只在加载时执行；debugfs 修改的是同一组 AG 表。若模块在 `m1_*` 写表同时触发 netdev 流量，可能短暂出现配置中间态；建议每次 echo 后待 1–2s 再发测试包。
7. **无 p205 专用 runner**：本次仅提供 debugfs 命令与镜像；板测脚本由 board-b1 侧按上表命令执行，避免覆盖已有 p204/p204e2 runner。

## 8. 板测计划（lead 交接）

1. 用 `/mnt/c/tftproot/k618p205.elf` + `k618p205.dtb` 冷启（CFE 内存启动，不写 eMMC），确认 `m3-2026-12-31-p205 loaded`、debugfs 目录 `/sys/kernel/debug/xrdp_m3/{m1_vport,m1_bridge,m1_restore}` 存在。
2. 先抓 baseline：`cat m1_vport`、`cat m1_bridge`、`cat arl_dump`、`ip -s link` 与 p204 对照（确认 p205 默认与 p204 一致）。
3. 在已知 E3 流（if20↔if27、if14↔if20、if12→if20）上按 `V1 → restore → V2 → restore → V3 → restore → V4` 顺序执行并记录每次：目标接口 pktmon 计数、入口 netdev rx、`arl_dump` 命中计数、`m1_vport`/`m1_bridge` 回读、dmesg 尾部。
4. 关键判据：
   - `m1_vport` 中 `egress_map=0x3f`、`method`、`ingress_en/egress_en` 在每次写入后与命令一致；`raw4` 与 `raw15` 应一致。
   - 若某命令后 FWD 成功：记录命令与回读值，保持该状态 30s/100fps 验证源/目的 MAC、ARP 正常、CPU RX 计数不随数据帧增长、FPM `alloc_fail=0`、无 Oops。
   - 若 V1/V2/V3 均不通且 `m1_bridge` 显示 bridge hash 无 vport0 或 `hit/fw_failed/agg/avail` 异常：保留完整 `m1_bridge` 日志并回报，按 §7 第 3 项进入下一步。
