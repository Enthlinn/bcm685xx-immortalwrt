# M8 hwaccel M2/E5: NATC US 转发型 flow（p207）设计与板测判据

状态：**代码与 p207 镜像已构建；板上结果待 board-b1 运行后回填**（未上板）。
关联：`M8-hwaccel-recon-l3.md`（前期调研 §1.5/§3.3/§3.4/§5 E5）、
`M8-hwaccel-m2-spike-results.md`（E1/E2/E3 基线）、`M8-hwaccel-p206-results.md`（E3b-3）、
`M8-hwaccel-e3b3-results.md`。另按 lead 要求已更正 p206/E3b3 文档中的 `tx_qos` 预期值：
回读 `tc_q/pbit_q = 00/01/04` 正确（`QM_QUEUE_TO_BYTE_QUEUE(q)` 在 `rdd_qos_mapper.c:42`
对 `q >= ds_start(160)` 减去 `ds_start`），文档原预期 `a0/a1/a4` 错误，无需改代码。

## 1. 目标与关键结论

E3（p204/p202）已证明 NATC US 表项写入/读回/命中计数都工作，但 result 是 “trap to CPU”；
E3b-3（p206）补齐 DS TC/PBIT→queue QOS 映射后，本任务 E5 在 result 中补齐出向字段，让命中包由
XRDP 硬件直接从 LAN 口发出（L2 重写、不进 CPU）。

### 1.1 关键源码结论（与任务描述的差异，已按源码实现）

- **`rdpa_fc_action_forward` 是 `no_fwd`/异常位，不是“允许转发”位**：
  - `port/rdpa-core/rdpa/rdpa_ip_class.c:231` 枚举文本 `{"no_fwd", rdpa_fc_act_forward}`；
  - `rdd_ip_class.c:43-44` 把该 bit 映射成 `ACTION_ID_TRAP`；
  - stock 读回 `rdpa_ip_class_ex.c:142`：
    `actions_vector & rdpa_fc_action_forward ? (fwd_action == CPU ? host : drop) : forward`。
  - 因此**转发型 result 必须让 `actions_vector` 的 forward/no_fwd 位为 0**。p207 的 `addfwd`
    设 `actions_vector = 0`（或 `e5_ttl=1` 时只加 `rdpa_fc_action_ttl`），从而 `ACTION_ID_TRAP=0`，
    真正走转发；`fwd_action` 仍填 `RDD_FC_FWD_ACTION_CPU`（仅在 trap 位被置时有效，stock 同）。
  - 对照：p204 E3 的 result 置了 `rdpa_fc_action_forward` + `fwd_action=CPU`，这正是它只 trap 上 CPU 的原因。
- **表选择**：stock `ip_class_attr_flow_add_ex` 用 `info->key.dir` 选 NATC 表（US=1 / DS=0）；
  LAN 入口 flow 的 US 表项在 E3 已用 table 1 验证 hit=5/bytes=320，p207 沿用 `drv_natc_key_result_entry_add(1, ...)`。
- **`tx_flow`**：`rdd_fc_context_t.tx_flow` 是 8-bit，stock `ip_class_prepare_new_rdd_ip_flow_params_ex`
  （`rdpa_ip_class_ex.c:592-606`）对 LAN egress 写的是 egress vport（vport2→2），不是 `0x102`；
  8-bit 字段存 `0x102` 会截成 2。`to_lan=1` 时固件按 vport 推导 TX_FLOW 索引 `0x100|vport`
  （日志同时打印 `tx_flow=2 tx_flow_idx=0x102`）。
- **`phy_egress_port`**：stock 取 `result.phy_port`（`rdpa_emac`，0..5）。M8 端口映射
  port0→emac0、port1→emac1、port4→emac4，故默认 `tx_vport 1..5 → emac = tx_vport-1`
  （vport2→emac1）。
- **L2 重写**：`RDD_PACKET_HEADROOM_OFFSET=18`；`l2_offset=18`、`l2_size = l2_hdr_size - 14`
  （无 VLAN：size=0；1 tag：size=4）；`l2_header` 14B（无 VLAN）为 DA+SA+0x0800，带 VLAN 为
  DA+SA+0x8100+VID+0x0800 18B；`l2_hdr_number_of_tags=0/1`。
- **QOS**：`qos_method=rdpa_qos_method_flow(0)`、`traffic_class=0`，配合 p206 已写好的 DS TC/PBIT
  → queue 映射与 `qos_table_ptr`（port0/1/4 = 0/1/2，qm_q=160/161/164）。p206 已证 `tx_qos` 回读
  `tc_q/pbit_q=00/01/04` 正确（`qm_q-ds_start`）。
- **miss 行为不变**：仅增加一条已 match 的 NATC US 表项；未命中包仍是原有 flow 默认上下文
  （trap/CPU，reason flow 2 等），删除表项即恢复 E3 前行为。

## 2. 参数表（`xrdp_m3_probe_main.c`）

| 参数 | 类型/权限 | 默认 | 范围/说明 |
|---|---|---|---|
| `e5_enable` | int 0444 | **0** | 1 才允许 debugfs `m2_natc addfwd`（安全/回滚闸门；0 时返回 `-EPERM` 并打印） |
| `m2_flow_sel_mask` | uint 0444 | 0 | 额外强制 `forw_mode=flow` 的 lport 位掩码：bit0=port0/flow295/vport1，bit1=port1/flow289/vport2，bit2=port2/flow291，bit3=port3/flow293，bit4=port4/flow287/vport5；仅 `def_flow_mode=1` 生效（`def_flow_sel` 仍独立生效） |
| `e5_ttl` | int 0444 | 0 | 1=result 加 `rdpa_fc_action_ttl`（TTL 动作位）；0=仅转发（最小测试） |
| `e5_l2_dst_mac` | charp 0444 | `00:e0:1a:5c:24:a6` | 重写后 DA（测试台 host if20 MAC） |
| `e5_l2_src_mac` | charp 0444 | `20:78:52:c9:7d:3c` | 重写后 SA（板 br-lan/m3lan1 MAC） |

`addfwd` 的 key 字段来自 debugfs 参数：`src_ip dst_ip sport dport proto in_vport tx_vport [vlan]`；
缺省为 `192.168.1.171 10.0.0.2 12345 54321 17 1 2 0`（UDP vport1→vport2，无 VLAN）。
A/B/回滚仅需改 overlay：`e5_enable=0`（或 `ffc=0 def_flow_mode=0` 恢复 p206 的 E3b-3 配置）。

## 3. 代码改动（`port/xrdp/xrdp_m3_probe_main.c`，p207）

| 行号 | 改动 |
|---|---|
| 106 | `XRD_M3_VERSION` → `m3-2026-12-31-p207` |
| 408-423 | 新增参数 `e5_enable`、`m2_flow_sel_mask`、`e5_ttl`、`e5_l2_dst_mac`、`e5_l2_src_mac` |
| 1414-1454 | `struct xrdp_m3_m2_natc` 增加 `is_fwd/tx_vport/proto/vlan`；新增 `struct xrdp_m3_m2_e5_opts` |
| 2678-2698 | `xrdp_m3_flow_map`/`xrdp_m3_flow_maps[]` 前移（M2 代码需用） |
| 2709-2713 | `m2_fc cfg` 日志追加 E5 参数 |
| 2889-2946 | `xrdp_m3_m2_e5_compose()`：组 key（US/table1）与转发 result（to_lan=1、tx_flow=tx_vport、phy_egress_port=tx_vport-1、qos_method=flow、traffic_class=0、actions_vector=0 或 ttl、trap_reason=udef_0、l2_offset=18、l2_header 重写、可选 VLAN、NAT/校验和 0） |
| 2948-3020 | `xrdp_m3_m2_natc_do_add_fwd()`：e5_enable 闸门、NATC 表可用检查、ffc/def_flow_mode 与 ingress flow 选择告警、`drv_natc_key_result_entry_add(1,...)`、详细日志 |
| 3023-3080 | `m2_natc` 只读输出增加 `mode=e5_fwd/e3_cpu`、tx_vport/proto/vlan，并用 `rdd_ip_class_result_entry_decompose` 打印 fwd_action/actions_vector/to_lan/tx_flow/queue/l2_header 等回读 |
| 3245-3307 | debugfs `m2_natc` 写命令新增 `addfwd` 分支（参数解析/范围校验/强制 MAC 解析）；原 `add/get/del/counters` 兼容保留 |
| 3255-3356 | 未知命令错误文案更新；`addfwd` 要求 `e5_enable=1` |
| 6256-6293 | `def_flow` 设置处支持 `m2_flow_sel_mask`（`flow_mode_apply` 含 lport 位）、日志输出 mask/vport |
| 10097-10100 | `DIAG M2` 追加 mask/e5_enable/m2_natc_fwd/tx_vport |
| 13508 | `m2 loaded` 行追加 E5 参数与 version=p207 |
| 13310 | 既有早期版本 marker（`m3-2026-12-31-p207 loaded`） |

`xrdp_m3_probe_main.c` 编译 0 error / 0 new warning；`nm -u` 154 项（仅既有内核/模块符号；
`debugfs_create_dir`/`debugfs_create_file_full` 已在 p206 验证由 vmlinux 导出）。

## 4. 构建与产物（p207）

- 构建：沿用 p206 内核树/工具链（`linux-6.18.69`，`aarch64-openwrt-linux-musl-`）：
  `make -C <linux-6.18.69> M=port/xrdp MO=port/xrdp/m3-build XRDP_BUILD_M3=1 ARCH=arm64 CROSS_COMPILE=... STAGING_DIR=... modules`
  结果 **BUILD_RC=0**，`xrdp_m3_probe_main.c` **0 warning/0 error**；日志
  `port/owrt-test/logs/p207-m3-build.log` sha256 `8f5847448c0982248739d620ce59857af6325c306cdb85a720b39ffd8ea9ebf3`。
  （全量编译仅既有 vendor 头 2 条 warning + modpost 既有 `missing MODULE_DESCRIPTION()`；未新增 warning。）
- ko：
  - unstripped 保留：`port/xrdp/m3-build/xrdp_m3_probe.ko` 7,108,320 B
    sha256 `feb1f000e02ef4b43ccb36593b1d9166b4de402e66aadf7fa4f34ba7edcd1215`
  - stripped：`port/xrdp/xrdp_m3_probe.p207.ko` 1,771,184 B
    md5 `c0889abb8b0dad79dd4eddd87fdff7dd`，sha256 `0b3b2812d66a911099f7951728d15e1c7bf554d0e6b2d42ed6ef989625b60a6b`
  - `modinfo`: depends `bcm_lport_phys,bcm_support_probe,bdmf_probe`；vermagic `6.18.69 SMP mod_unload aarch64`；
    包含新参数 `e5_enable/m2_flow_sel_mask/e5_ttl/e5_l2_dst_mac/e5_l2_src_mac`。
- 包（`port/owrt-test/p207_build.py`，base `k618p206.elf`，p206 输出不改）：
  - overlay `p207_overlay/etc/modules.d/60-xrdp-m3` 977 B sha256 `7c2fc33c4bdae870061bfedc136b02e1b4b16ed6242b781050257c2752d58841`
    参数：`... arl_learn=1 arl_age_sec=300 bridge_iso_map=0x3f def_flow_mode=1 def_flow_sel=295 m2_flow_sel_mask=0x2 ffc=1 tx_qos_map=1 e5_enable=1 e5_ttl=0 e5_l2_dst_mac=00:e0:1a:5c:24:a6 e5_l2_src_mac=20:78:52:c9:7d:3c`
  - `k618p207.elf` 43,425,800 B，md5 `3289eb5ea137d6a7fd333052629af99b`，
    sha256 `aa03d8134ec92108b19897939f9fb6ac4de9cf1c49c8fe05ffe02bfbf0712093`
    entries=801 real=800 raw=28,877,588 padded=28,877,824 slack=2,692,612
  - `k618p207.dtb` 7,661 B，md5 `3e9ecab17c3cfdecfec12f151f0342bc`，
    sha256 `910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5`（= p206/p205 DTB）
  - 回读：嵌入 `lib/modules/6.18.69/xrdp_m3_probe.ko` sha256 = stripped ko；嵌入 `60-xrdp-m3` = overlay 字节；
    其余 798 项与 base k618p206.elf 逐字节相同。
- 部署：`/mnt/c/tftproot/k618p207.{elf,dtb}` 与 router `root@192.168.6.2:/tmp/tftp/k618p207.{elf,dtb}`
  sha256 已核对一致。

## 5. 板测步骤与判据（待 board-b1 执行并回填）

前置：若冷启后 dmesg 已滚动，先执行 `diag_dump` 或查看 `/sys/module/xrdp_m3_probe/parameters/{e5_enable,m2_flow_sel_mask,ffc,def_flow_mode,def_flow_sel}`；
确认 `/lib/modules/6.18.69/xrdp_m3_probe.ko` md5 = `c0889abb8b0dad79dd4eddd87fdff7dd`；
确认拓扑 if14(192.168.1.171)→板 port0（vport1）、if20(00:e0:1a:5c:24:a6)→板 port1（vport2）。

1. 基线（不写 flow）：记录 `m3lan0/m3lan1 rx`、`m2_reason r2/r16/r41`、`Rx#`、`various[80]/[81]`、NATC counters、if20 pktmon。
2. 写转发型 flow（UDP 示例；ICMP 用 `proto=1 sport=0 dport=0`）：
   ```
   echo "addfwd 192.168.1.171 10.0.0.2 12345 54321 17 1 2" > /sys/kernel/debug/xrdp_m3/m2_natc
   cat /sys/kernel/debug/xrdp_m3/m2_natc
   ```
   期望日志/回读：`mode=e5_fwd in_vport=1 tx_vport=2 tx_flow=2 tx_flow_idx=0x102`，
   `decoded: fwd_action=0 actions_vector=0 to_lan=1 tx_flow=2 qos_method=0 traffic_class=0 phy_egress_port=1
   l2_offset=18 l2_size=0 l2_tags=0 l2_header=00e01a5c24a6 207852c97d3c 0800`；
   并看到 `ingress vport=1 default flow forw_mode=flow ready`。
   ICMP 示例：`echo "addfwd 192.168.1.171 10.0.0.2 0 0 1 1 2" > .../m2_natc`（Windows `ping -S 192.168.1.171 10.0.0.2`，
   需先把 10.0.0.2/32 路由经 192.168.1.77；或 UDP 用 Python 从 192.168.1.171:12345 发到 10.0.0.2:54321）。
3. 主机 if14 发 5 个匹配包（DA=板 br-lan MAC `20:78:52:c9:7d:3c`，由网关 ARP 自然得到）。
   **通过判据**：
   - if20 pktmon 收到 **5 个** 同一流、`DA=00:e0:1a:5c:24:a6`、`SA=20:78:52:c9:7d:3c`、EtherType 0x0800 的包；
   - 板 `m3lan0`/`m3lan1` 的 rx 计数不随这 5 个数据帧增长；
   - `m2_reason r2/r16/r41` 不因这 5 帧增长，`Rx#` 无新增，`various[80]/[81]` 不增长；
   - NATC `counters` 的 `hit` 与 `bytes` 增长（约 +5 与 +5×包长）；
   - `m9_tx_fpm`/`txp[1]` 发送计数增长、alloc_fail=0、errors=0；0 Oops/WARN/lockdep。
4. miss 回退：发不同 dst_ip（如 10.0.0.3）或 `echo del > .../m2_natc` 后再发同流：应回到 CPU trap（if20 无重写包），
   `m2_reason` 相应 reason 增长、NATC hit 不增。
5. `echo del > .../m2_natc` 清理表项；保留 `cat /sys/kernel/debug/xrdp_m3/m2_natc`、`diag_dump` 前后快照、
   `dmesg | grep -E "e5|addfwd|m2_natc|qos_map|tx_qos"`、if20 pktmon 文件。

注意：若日志显示 `mode=e3_cpu`，说明当前加了 E3 trap 项，先 `echo del`；若 `addfwd refused` 检查 `e5_enable=1`；
若 `WARNING ffc/def_flow_mode` 或 `NOT selected` 检查 overlay 的 `ffc=1 def_flow_mode=1 def_flow_sel=295 m2_flow_sel_mask=0x2`。
`def_flow_sel=0` 会令 5 个 LAN flow 全部 `forw_mode=flow`（更广但可用于排查）。

## 6. 风险与未决项

1. **`no_fwd` 语义**：本实现依据 stock 源码将 `rdpa_fc_action_forward` 解释为 `no_fwd`（置位=trap/drop，
   清零=forward），与任务初稿“actions_vector 含 forward 位”相反；依据充分（`rdpa_ip_class_ex.c:142`、
   `rdd_ip_class.c:43-44`、`rdpa_ip_class.c:231`）。若板测命中却仍 trap，首先回读 decoded 的 `actions_vector`。
2. **`phy_egress_port`**：按 vport→emac（vport-1）填；若命中转发但出口丢/挂起，需查 phy_egress_port 是否
   应为其它编码（当前写死，若需 A/B 需加参数/重编）。
3. **`tx_flow` 8-bit**：按 stock 填 vport(2)，日志打印逻辑索引 0x102；若固件实际要求 0x102 但字段截断会失败，
   需要改字段/固件结论（与 stock 一致，风险低但记录）。
4. **`def_flow_mode=1` 影响面**：overlay 使 port0/port1 两个 flow 的 forw_mode=flow；属 E3/E5 所需，
   对 ARL 命中直转/未命中 trap 的既有 L2 行为未改动；可用 overlay 改回 `ffc=0 def_flow_mode=0` 回退。
5. **VLAN/多 tag、TTL/checksum、IPv6、NAT、SFP vport0**：未实现或未覆盖；`addfwd` 仅最小 IPv4 无 NAT，
   `e5_ttl=0` 不改 TTL/校验和（测试用 ICMP/UDP 不会因 TTL=64 失效）；若需要长链路由需另测 `e5_ttl=1`。
6. **marker/dmesg ring**：p206 已知启动早期 marker 会被后续日志覆盖，p207 保留 13310 早期行但判据仍以
   ko md5 + 新 E5 日志/参数为准；serial loglevel=4 不显示 pr_info。

## 7. 板测结果（p207，2026-12-31，board-b1）

### 7.1 环境与产物校验

- 镜像：`k618p207.elf` md5 `3289eb5ea137d6a7fd333052629af99b`（与 tftproot 一致）；dtb 7661 B 继承 p204 dtb；
  板内 `/lib/modules/6.18.69/xrdp_m3_probe.ko` md5 = `c0889abb8b0dad79dd4eddd87fdff7dd`（= p207 ko）。
- 冷启：`TAG=p207 IFINDEX=20 SET_PORT=1 python3 p125_boot.py`（if20 .100 引导，CFE `set_port 1`→`ldt 7661 B`→
  `r` 成功）；串口 `uname -r`=6.18.69，cmdline `root= rootwait ...`（无 mmcblk）。
- dmesg 中 `m3-2026-12-31-p207 loaded` marker **未见**（ring 已被后续日志覆盖，serial `loglevel=4` 不打印）；
  以 ko md5 + p207 新增 `m2_natc`/`e5_*` 参数与 `ingress ... forw_mode=flow ready` 行确认版本。
- overlay 参数核对：`lport_ports=19(0x13)`、`nd_lport_mask=19`、`netdev_mode=Y`、`e5_enable=1`、
  `m2_flow_sel_mask=0x2`、`e5_ttl=0`、`e5_l2_dst_mac=00:e0:1a:5c:24:a6`、`e5_l2_src_mac=20:78:52:c9:7d:3c`、
  `ffc=1`、`def_flow_mode=1`、`def_flow_sel=295`、`tx_qos_map=1`；`m2_fc` 回读 `flow(r2)=0`、`ffc core4..15 byte4=0x80`、
  `dctx[295] byte1_bit0=1`、`dctx[289] byte1_bit0=1`；`tx_qos` port0/1/4 `tc_q/pbit_q=00/01/04`（与 p206 相同异常）。
- **debugfs 文件集合与文档/预期不同**：p207 实际只注册 9 个文件：`arl_dump, m1_bridge, m1_restore, m1_vport,
  m2_fc, m2_natc, m9_tx_fpm, m9_tx_test, tx_qos`；**没有 `diag_dump`/`p139_dump`**。`diag_dump`/`p139_dump` 是
  `/sys/module/xrdp_m3_probe/parameters/{diag_dump,p139_dump}` 模块参数（`xrdp_m3_probe_main.c:12525/12593`）。
- host 基线：if14=192.168.1.171/24、if20=192.168.1.100/24、if12=192.168.1.104/24、if27=192.168.1.101/24；
  board `m3lan0/1/4`、`br-lan` UP，`m3sfp0` DOWN（0 包），未加载 `m3sfp0` 测试。

### 7.2 基线（不写 flow）

- `m2_natc`：`added=0`，`read: not added`。
- `m2_fc`：`m2_reason total=1379 flow(r2)=0 unknown_sa(r16)=0 ip_flow_miss(r41)=939`（`r12=453 r42=8` 背景）。
- `arl_dump`：learned=4（if12→vport5、if27→vport0、if20→vport2、if14→vport1）。
- netdev：`m3lan0 rx 34436 B/321 pkt tx 65340 B/719`；`m3lan1 rx 31785/286 tx 49607/571`；
  `m3lan4 rx 22455/196 tx 50509/564`；`m3sfp0 0`；`br-lan rx 63262/662 tx 25744/267`；`Rx#=0`。
- `diag_dump`（module param）：`live[diag_dump] various all zero`（`[80]/[81]/[84]/[6]=0`）。

### 7.3 主测（addfwd，UDP 192.168.1.171:12345 → 10.0.0.2:54321，if14 发 5×8 B，抓 if20）

- 写表：`echo addfwd > .../m2_natc` rc=0；`state: added=1 idx=23897 mode=e5_fwd vport=1 tx_vport=2
  src=c0a801ab dst=0a000002 sport=12345 dport=54321 proto=17 vlan=0 add_rc=0`。
- `counters`：有 `idx=23897 key_get_rc=0 valid=1 res_get_rc=0 counters_rc=0`；测试前后 **`hit=0 bytes=0 control_raw=0x00000000`**。
- 日志 decoded：`fwd_action=0 actions_vector=0x0 to_lan=1 tx_flow=2 qos_method=0 traffic_class=0
  phy_egress_port=1 l2_offset=18 l2_size=14 l2_tags=0 l2_header=00e01a5c24a6207852c97d3c0800 ...`；
  `dmesg`: `ingress vport=1 default flow forw_mode=flow ready (ffc=1 def_flow_mode=1 def_flow_sel=295 m2_flow_sel_mask=0x2)`。
  **偏差**：文档 §5 期望 `l2_size=0`，实际回读 `14`；源码 `xrdp_m3_m2_e5_compose()` no-VLAN 分支 `fc.l2_hdr_size = 14`
  （VLAN 为 18），字段语义为完整 L2 header 长度，待确认是否需与文档对齐。
- 主机发送：`E5-main` 5 次 `P207_SEND`（UDP 8 B）均成功；`E5-src`（在 if14 抓）抓到 3/3 匹配 UDP：
  `00-E0-4C-68-0D-D4 > 20-78-52-C9-7D-3C, IPv4 50: 192.168.1.171.12345 > 10.0.0.2.54321: UDP, length 8`，
  证明主机确实发出测试帧。
- **结果：if20 pktmon 测试帧 0/5**（`P207_CAP udp_lines=0 match5=0`）。
- 板端计数（主测前后）：`m2_reason r2=0 r16=0 r41 1048→1076 r12 453→458`（+28 主要为背景泛洪/未知流，与 5 帧
  无法干净分离，但 `r2/r16` 仍 0）；`Rx#=0`；`m3lan0 41364/385→43797/410`（+43 帧背景）、
  `m3lan1 33736/299`（rx 帧数不变）、`m3lan4 23727/202`（不变）；`txp[1] sent 747→799`（背景），
  `alloc_fail=0 errors=0`。
- **结论：E5 主测未通过（NATC hit=0，if20 无重写帧）**。

### 7.4 对照实验

1. **ICMP（因特网控制报文协议）flow**：`echo del` + `addfwd 192.168.1.171 10.0.0.2 0 0 1 1 2` 回读合法
   （`idx=15726 valid=1`，`l2_size=14`）；host `ping -S 192.168.1.171 10.0.0.2` 得 **4/5 个“来自 192.168.1.77 的回复：
   无法访问目标网”**（1 个超时），证明帧已到板 CPU（br-lan .77 回 ICMP unreachable），但 **NATC hit 仍=0**。
2. **port1/vport2 UDP**：`addfwd 192.168.1.100 10.0.0.2 12345 54321 17 2 1`，host if20 发 5 UDP，if14 抓包 0，
   NATC hit=0（`idx=1523`）。
3. **精确复刻 p204e2 key**：`addfwd 10.0.0.1 10.0.0.2 12345 54321 17 2 1`（host if20 临时 10.0.0.1/24），
   key16=`800200113039d4310a0000010a000002`、idx=10045，与 p204e2 完全相同；发 5 UDP 后 if14 只有背景 mDNS，
   **NATC `hit=0`**。而 p204e2 同 key 同 ffc=1 曾得 `hit=5 bytes=320 control_raw=0x05000000`。
4. **miss 回退**：主 flow 保留（`addfwd default`），host 发 10.0.0.3:54321（临时 route 10.0.0.3/32 via if14 +
   邻居 10.0.0.3→20-78-52-c9-7d-3c）：if20 抓包 0，NATC hit=0，`Rx#=0`；符合 miss 不转发、走 CPU。
5. `echo 1 > /sys/module/xrdp_m3_probe/parameters/e5_ttl` → **Permission denied**（e5_ttl 0444），运行期无法改。

### 7.5 关键假设与下一步 A/B 建议

- **最强差异点：ingress flow 的 `forw_mode`**。p204e2 中 flow289 为 **pkt mode**（`dctx[289] raw16=420208... byte1_bit0=0`），
  同 key 命中 NATC hit=5；p207 的 `m2_flow_sel_mask=0x2` + `def_flow_sel=295` 将 flow289/295 都设为
  **flow mode**（`raw16=020308... byte1_bit0=1`，`struct_fb=1`，`ffc=1`）后，port0 与 port1 相同 key 均 hit=0；
  另外 p207 将 result 改为 `actions_vector=0`（forward）而非 p204e2 的 trap，且启用 `tx_qos_map=1`。
- 推测：**flow-based 入口路径在 FFC 未命中/未命中的 flow cache 分支下没有执行 NATC US lookup，或 forward result
  未触发计数/未被硬件接受**；文档“需要 flow mode 才能走 NATC”与 p204e2 实测（pkt mode 命中）存在张力。
- 建议由驱动侧做 overlay-only A/B（不改源码、不必重编内核，只重打 p207 ELF overlay）：
  1) `m2_flow_sel_mask=0`、`def_flow_mode=0`（port0/port1 pkt mode）保持 `ffc=1` + 相同 `addfwd` → 看 NATC hit 是否恢复 5 且 if20 抓到重写帧；
  2) 若仍 hit=0，再试 `ffc=0` + pkt mode；3) 若 hit 恢复但不出帧，查 `phy_egress_port`/`tx_qos_map`/`actions_vector` 的影响。
- 本次未修改棋子/源码，p207 镜像原样测试；表项已 `echo del` 清空（`added=0`），host 临时路由/邻居/10.0.0.1 IP 已清理，
  if12/14/20/27 回到基线（1.104/1.171/1.100+2.106/1.101）。

### 7.6 收尾/最终状态

- 最终 `m2_natc`：`added=0`，`read: not added`；`m2_fc`：`total=2460 r2=0 r16=0 r41=1873 r12=579 r42=8`；`arl_dump` 4 项。
- postcheck：`uname -r` 6.18.69，cmdline `root=` 零 eMMC；`lsmod` xrdp_m3_probe/bcm_lport_phys/bcm_support_probe/bdmf_probe 在；
  `IRQ36=1583`（xrdp_m3_rx），`dmesg | grep -icE 'Oops|BUG:|kernel panic|Call Trace'` = **0**；uptime 15 min。
- HA off：entity off、siblings `on_p_2_1=off` / `switch_p_7_1=on`、board ports closed/ping FAIL；
  metering **`V=235 W=12 mA=51`**（未归零，和 p202/p205 相同量级，待复查）。
- 证据：`port/owrt-test/logs/p207-*`（`p207-base-*`、`p207-natc-*`、`p207-cap-*`、`p207-post-*`、`p207-m2fc-full.txt`、
  `p207-miss-flow.txt`、`p207-host-ping-icmp.txt`、`p207-host-cleanup.txt`、`p207-postcheck.txt`、`p207-ha-off.txt` 等）。

## 8. A/B 诊断补测（p207a/b/c/d，overlay-only，2026-12-31 12:50–14:40）

> **重要更正（§7 结论需按本节修正）**：`m2_natc` 的 `hit/bytes` 计数更新存在明显滞后（约 8–15 s）。
> §7 以及 p207a/b 初次测试中“发完立即读 `hit=0`”得到的否定结论**不成立**；p207c 复测等待后确认
> **E5/E3 的 NATC 命中计数都能正常增长**。当前失败点收窄为：**命中后没有把重写帧转发出去**。

### 8.1 实验矩阵（均复用 p207 ELF 的 overlay-only 重打包，DTB 不变）

| 轮次 | overlay 参数（相对 p207 默认） | ELF sha256 | 观测 |
|---|---|---|---|
| p207a | `m2_flow_sel_mask=0`、`def_flow_mode=0`、`def_flow_sel=0`、`ffc=1` | `ec955d26…38b9` | pkt-mode；`dctx[295]/[289] raw16=4202… byte1_bit0=0`；key1/key2 立即读 hit=0（无效），if20 无重写帧；p207 源码 warning `WARNING ffc=1 def_flow_mode=0` |
| p207b | `m2_flow_sel_mask=0`、`def_flow_mode=0`、`ffc=0` | `9df00a65…79e2` | `dctx byte1_bit0=0`；key1 5 UDP 被 CPU 收走（m3lan1 rx +5 帧/300B、`m2_reason[17]=5`），if20 无重写帧；立即读 hit=0（无效） |
| p207c | `m2_flow_sel_mask=0`、`def_flow_mode=1`、`def_flow_sel=295`、`ffc=1`、`tx_qos_map=1` | `bb06c095…dc5d` | `dctx[295] raw16=020308… byte1_bit0=1`（与 p204e2 相同），flow295 flow-mode；**延时读 hit=5，key1/key2 均命中**；**仍无重写帧** |
| p207d | p204e2 默认参数（`def_flow_sel=295`/`mask=1`/`tx_qos_map=0`）+ p207 ko | `b311fdbc…94de` | E3 `echo add` 后**延时读 hit=5→10→30、bytes=320→640→1920**；验证延迟更新与 E3 命中；对照 `m2_fc` 仅 `RX_FLOW_CONTEXT_DDR_ADDR core4 hi` 不同 |

### 8.2 p207c（E5，flow mode + ffc=1）关键结果

- **key1**（if20 `10.0.0.1:12345 → 10.0.0.2:54321`，`addfwd … 17 2 2`）：
  `idx=10045`、`mode=e5_fwd vport=2 tx_vport=2`、`result64` `actions_vector=0 to_lan=1 tx_flow=2
  phy_egress_port=1 l2_offset=18 l2_size=14 l2_header=00e01a5c24a6207852c97d3c0800`；
  if20 发 5 UDP：立即读 hit=0，**约 15 s 后读回 `hit=5 bytes=320 control_raw=0x05000000`**。
  pktmon(if20) 只见 5 条 host→board 原始帧，**无 L2 重写回帧**。
- **key2**（if14 `192.168.1.171:12345 → 10.0.0.2:54321`，`addfwd … 17 1 2`）：
  `idx=23897`、`mode=e5_fwd vport=1 tx_vport=2`；if14 发 5 UDP，pktmon(if20) 0/5；
  延时 15 s 读 `hit=5 bytes=320`。再发 20 帧（含 if14 抓包）：if14 仅见 20 条原始发出帧，
  if20 pktmon 0/20，**均无重写帧**；延时后 `hit=30 bytes=1920`（30/30 命中）。
- 命中后 `r2=r16=0`、`r41` 随背景增长；无 Oops。

### 8.3 根因强假设：`xrdp_m3_m2_e5_compose()` 的 `phy_egress_port` 填错

- `rdd_egress_phy_t`（`port/xrdp/gen-src/rdd/rdd_defs.h:238-246`）：
  `0 = eth_lan`、`1 = eth_wan/gpon`、`2 = dsl`、`3 = wlan`。
- E5 结果组装（`port/xrdp/xrdp_m3_probe_main.c` 约 2914 行，`xrdp_m3_m2_e5_compose`）写的是
  `fc.phy_egress_port = tx_vport - 1;`。当 `tx_vport=2`（LAN1/port1）时得到 **1 = eth_wan/gpon**，
  而不是 LAN 出口 0；`tx_vport=1` 时碰巧为 0。这可以解释“NATC hit 正常增长但硬件不出帧/不重写”。
- 待下一版驱动修复：LAN 方向把 `phy_egress_port` 改为 `rdd_egress_phy_eth_lan`（0），
  并同时用 p204e2 正例核对 `to_lan/tx_flow/fwd_action/actions_vector` 的组合语义：
  recon-l3 §3.5 认为前转需 `rdpa_fc_action_forward`（bit0=1），但实测 E3 中 bit0=1 会走 CPU trap
  （reason 42/56），E5 当前 `actions_vector=0`；两者需下版 A/B 确认。

### 8.4 p207a/b 重评与安全边界

- p207a（pkt+ffc=1）：key1/key2 立即读 hit=0 不可用；但 if20/if14 pktmon 均未见重写帧，
  与 p207c 失败现象一致（仍受 `phy_egress_port=1` 影响）。
- p207b（pkt+ffc=0）：key1 的 5 帧在 CPU 侧出现（`m3lan1 rx +5`、`m2_reason[17]=5`），
  说明 pkt-mode 下默认 miss/trap 路径会把包送 CPU，未产生硬件转发；key2 仅背景 mDNS。
- 所有临时 NATC 表项已 `echo del` 清空（p207c2 `added=0`、`read: not added`），host 临时
  `10.0.0.x` IP/路由/邻居与 pktmon 过滤已清理；if12/14/20/27 恢复 `192.168.1.104/192.168.1.171/
  192.168.1.100+192.168.2.106/192.168.1.101`。

### 8.5 p207c2 收尾状态

- postcheck：`uname -r=6.18.69`、cmdline `root=`（零 eMMC）、xrdp_m3_probe/bcm_lport_phys/bdmf_probe/
  bcm_support_probe 已载、IRQ36=891、`m2_reason total=1412 r2=0 r16=0 r41=1038 r12=366 r42=8`、uptime 7:30。
- **Call trace 已核清**：5 处 `Call trace:` 是 `dev_addr_check` 的 WiFi `wl0: Incorrect netdev->dev_addr`
  WARNING（dhd 启动/改 MAC 阶段：`dev_addr_check`/`wl_cfg80211_event`/`wl_inform_single_bss`/
  `wl_set_wsec_info`）；**无 Oops/BUG/kernel panic**，与 M3 数据面无关。
- HA off：entity off、siblings on_p_2_1=off / switch_p_7_1=on、board ports closed/ping FAIL；
  metering **`V=237 W=12 mA=50`**（W 仍未归零，与 p207/p202/p205 同量级）。
- 证据：`port/owrt-test/logs/p207a-*`、`p207b-*`、`p207c-*`、`p207c2-*`、`p207d-*`、
  `p207ab-build.out`、`p207ab-artifacts-sha.txt`、`p207d-artifacts-sha.txt`、`board-p207a..d.log`。

## 9. 下一步（给驱动/下一轮板测）

1. 修复 `xrdp_m3_m2_e5_compose()`：`phy_egress_port` 对 LAN vport 固定 `0`（`eth_lan`），
   重新构建 p208/p207e 并验证 key2（vport1→tx_vport2）if20 抓到重写帧、key1（vport2→tx_vport2）
   同口/hairpin 行为；同时确认 `actions_vector`/`fwd_action`/`to_lan`/`tx_flow` 组合。
2. 所有 `m2_natc hit/bytes` 断言今后必须**先发帧、等待 ≥15 s 再读**，或连续读两次取稳定值；
   立即读的 0 不能作为失败判据（p207a/b/c、p207d 均复现延迟）。
3. 确认 E5 转发正确后，再回归 E3 p204e2 基线，并评估 p206 `tx_qos_map`/QoS 与 WiFi 回归。

## 10. p208（E5 修正 + 单变量旋钮，2026-12-31）

### 10.1 板测结论更正与根因

- `m2_natc hit/bytes` 计数更新滞后约 8–15 s：p207c（`def_flow_mode=1 def_flow_sel=295
  m2_flow_sel_mask=0 ffc=1`）key1/key2 等待后均 `hit=5 bytes=320`，30 帧为 `hit=30 bytes=1920`；
  p207d（p204e2 参数 + p207 ko）E3 `add` 亦 `hit=5→10→30`。立即读 0 不能作失败判据。
- NATC 命中与默认 flow 的 `forw_mode` 无关：p207a（`def_flow_mode=0 pkt` + `ffc=1`）延时读也能命中；
  `flow mode` 不会绕过 NATC。失败点收窄为**命中后无硬件转发/L2 重写帧**。
- 根因：`rdd_egress_phy_t`（`rdd_defs.h:238-246`）**0=eth_lan、1=eth_wan/gpon**。p207
  `xrdp_m3_m2_e5_compose()` 写 `phy_egress_port = tx_vport - 1`，`tx_vport=2`（LAN1/port1）
  得到 **1=eth_wan**，故 NATC 命中但 LAN 不出帧。p208 默认改为 `0=eth_lan`（`e5_phy_egress` 可覆盖）。
- 字段语义复核（stock `rdd_ip_class.c:137-176,317-395`、`rdd_ip_class_result_entry_decompose`）：
  - `actions_vector=0` 即 forward；`rdpa_fc_action_forward` 是 forward 异常/no_fwd 位，置位会映射为
    `ACTION_ID_TRAP`（`rdd_ip_class.c:43-44`）；`fwd_action` 仅在异常时生效（0=CPU、1=drop）。
    可按需加 `rdpa_fc_action_ttl`（bit2）做 TTL 减一。
  - `l2_hdr_size` API 语义是**完整 L2 头长度**（无 VLAN 14，VLAN 18），`rdd_ip_class_result_entry_compose`
    写入编码字段时做 `l2_size = l2_hdr_size - 14`；`l2_offset = 18`（`RDD_PACKET_HEADROOM_OFFSET`）。
    **p207 回读日志把 API 字段 `l2_hdr_size` 误标为 `l2_size=14`**（实际编码 raw l2_size=0）；
    p208 日志拆分为 `l2_hdr_size_api` 与 `l2_raw_size`（=API-14），不再混淆。
  - p207 的 `tx_flow=2` 是 8-bit 字段截断，资源索引按 `to_lan=1` 推导为 `0x100|vport`（`tx_flow_idx`）。

### 10.2 p208 代码改动（`port/xrdp/xrdp_m3_probe_main.c`）

- `XRD_M3_VERSION` → `m3-2026-12-31-p208`；`e5_enable/e5_ttl/e5_l2_dst_mac/e5_l2_src_mac`
  模块参数由 0444 改为 **0644**；新增 0644 单变量旋钮（`m2_natc addfwd` 写表时生效，
  改旋钮后需 `del` 再 `addfwd` 才重组 result；非法值返回 `-EINVAL` 并打印原因）：

| 参数 | 默认 | 范围 | 作用 |
|---|---|---|---|
| `e5_phy_egress` | 0 | 0..15 | `physical_egress_port`（0=eth_lan，1=eth_wan/gpon） |
| `e5_tx_flow` | -1 | -1 或 0..255 | -1 用 `tx_vport&0xff`；可强制 raw 值（如 `e5_tx_flow=0` 映射 0x100） |
| `e5_to_lan` | 1 | 0/1 | `to_lan` |
| `e5_actions` | 0 | 0..0xffff | `rdpa_fc_action_vec_t` 位（bit0=forward/no_fwd 异常、bit2=TTL） |
| `e5_fwd_action` | 0 | 0/1 | `fwd_action`（0=CPU、1=drop，仅异常位生效时） |
| `e5_qos_method` | 0 | 0/1 | 0=flow(QOS map table)、1=pbit |
| `e5_tc` | 0 | 0..255 | `traffic_class/queue` |
| `e5_l2_offset` | 18 | -128..127 | `l2_hdr_offset`（headroom=18） |
| `e5_l2_hdr_size` | 14 | 14..30 | API 完整 L2 头长度（无 VLAN 14；VLAN 时默认自动 18） |
| `e5_l2_tags` | -1 | -1 或 0..3 | -1=按 vlan 自动 0/1；显式 tag 数 |
| `e5_ttl` | 0 | 0/1 | 置位时 OR `rdpa_fc_action_ttl` |
| `e5_l2_dst_mac` / `e5_l2_src_mac` | 00:e0:1a:5c:24:a6 / 20:78:52:c9:7d:3c | MAC | 重写 DA/SA |
| `e5_enable` | 0 | 0/1 | addfwd 总闸门 |

- `xrdp_m3_m2_e5_compose()`：`phy_egress_port=0`；以上旋钮全部生效；日志打印 effective 值
  （`l2off/l2api/l2raw/tags/phy_egress/to_lan/actions/fwd_action/qos_method/tc`）。
- `read_state` decoded：打印 `actions_vector_rdd`、`l2_offset`（signed）、`l2_hdr_size_api`、
  `l2_raw_size`、`l2_tags`、`ip_version` 与 `ip_family_ipv4_enum`（`bdmf_ip_family_ipv4`）。
- `m2_fc cfg`、`m2 loaded`、`DIAG M2` 行追加全部旋钮值。
- addfwd 在 `ffc=0` 时给出 warning；`def_flow_mode=0` 时提示 pkt mode 仍可命中，不再误报必须 flow mode。

### 10.3 p208 构建与 overlay

- ko：`port/xrdp/xrdp_m3_probe.p208.ko`（stripped）1,776,568 B，
  md5 `7c8053ed5c3118bed33ba550c3b04a65`，
  sha256 `98bb7acea8bba6d36cdcbb1d1182bd5c03e68bfcafef0f6284484997493e2b29`；
  kernel build log `port/owrt-test/logs/p208-m3-build.log`（0 error，main.c 0 新 warning），
  `nm -u` 154 项，`modinfo` parm 含新增旋钮。
- base = `k618p207.elf`（sha256 `aa03d813…2093`），DTB = `k618p207.dtb`
  （`910816d4…29c5`，7661 B，md5 `3e9ecab17c3cfdecfec12f151f0342bc`）。
- `k618p208.elf` 43,425,800 B，md5 `464dd1ce378766dc4c99c0bb4e6b3ea2`，
  sha256 `3cd78c7c0e1cfda18873c6745297fcbd9940f20f9800b1b66ad8eef0549d6b7b`；
  entries=801 real=800 raw=28,883,144 padded=28,883,456 **slack=2,686,980**；
  嵌入 ko 回读 sha256 与 stripped ko 一致，`60-xrdp-m3` 1151 B sha256 `2594967a…8e09`。
- overlay `port/owrt-test/p208_overlay/etc/modules.d/60-xrdp-m3`：
  p207 基栈 + `def_flow_mode=1 def_flow_sel=0 m2_flow_sel_mask=0 ffc=1 tx_qos_map=1 e5_enable=1`
  及全部 E5 旋钮显式默认值。`def_flow_sel=0` 使 5 个 LAN 默认 flow（295/289/291/293/287）
  全部 `forw_mode=flow`，覆盖 key1（vport2/flow289）与 key2（vport1/flow295）；若板测疑 flow
  模式影响，可回退 `def_flow_sel=295` 或直接 `def_flow_mode=0` 对比（pkt mode 已证可命中）。
- 已拷贝 `/mnt/c/tftproot/k618p208.{elf,dtb}` 与路由器 `root@192.168.6.2:/tmp/tftp/`，
  两端 sha256 与仓库一致。

### 10.4 p208 板测判据

1. 冷启加载，确认 `dmesg` 有 `m2 loaded ... version=m3-2026-12-31-p208` 及各旋钮值。
2. `echo addfwd ...` 写 key（如 if20 `10.0.0.1:12345→10.0.0.2:54321` proto 17 in_vport 2 tx_vport 2，
   或 if14 `192.168.1.171→10.0.0.2` in_vport 1 tx_vport 2）；`cat m2_natc` 核对
   `phy_egress_port=0`、`l2_hdr_size_api=14`、`l2_raw_size=0`、`to_lan=1`、`actions_vector_rdd=0`。
3. 发 5 个匹配 UDP，**等待 ≥15 s** 后读 `m2_natc`：`hit=5 bytes=320`；再发 25 个等待后 `hit=30 bytes=1920`。
4. 目标口 pktmon 抓到 5 个 **L2 重写帧**：DA=`00:e0:1a:5c:24:a6`、SA=`20:78:52:c9:7d:3c`、EtherType 0x0800，
   src/dst IP 保持不变；入口 `m3lan*` rx 数据帧不增、`m2_reason r2/r41` 不增、`Rx#=0`、
   `various[80]/[81]` 不增、0 Oops。
5. 若仍不出帧：读 `m2_natc` 核对 `phy_egress_port=0`；然后按单变量依次在 addfwd 前改写
   `e5_actions=1`、`e5_fwd_action=1`、`e5_to_lan=0`、`e5_l2_hdr_size=18`（VLAN 测例）等，
   每次 `del` + 改参数 + `addfwd` 并记录 decoded/result64 与 pktmon。

### 10.5 p208 板测结果（2026-12-31，TAG=p208）

**结论：仍未实现跨口硬件转发；关键新证据是 NATC 命中帧被 trap 到 CPU（reason=56=udef_0），并非仅“无 egress”。**

- 冷启：`k618p208.elf` md5 `464dd1ce…` 加载，dmesg marker `m2 loaded ... version=m3-2026-12-31-p208`（因 early 日志量大，dmesg 首部保留的是 17s 之后内容；模块参数与 ko 版本可证）；`lport_ports=0x13 nd_lport_mask=0x13`，m3lan0/1/4 + br-lan + m3sfp0 正常，if12=.104、if14=.171、if20=.100、if27=.101。
- **key2（if14 vport1 192.168.1.171:12345→10.0.0.2:54321 proto17；`addfwd ... 17 1 2`）**：默认参数（`e5_actions=0 e5_fwd_action=0 e5_to_lan=1 e5_tx_flow=-1 e5_phy_egress=0 e5_l2_offset=18 e5_l2_hdr_size=14`）写入 rc=0，decoded `fwd_action=0 actions_vector_rdd=0x0 to_lan=1 tx_flow=2 l2_offset=18 l2_hdr_size_api=14 l2_raw_size=0 l2_tags=0 l2_header=00e01a5c24a6207852c97d3c0800…`；发 5 UDP 并等待（计数更新延迟 >20 s）后 `m2_natc read: hit=5 bytes=320 control_raw=0x05000000`；但 **if20 pktmon 0 个重写帧**，且 `m2_reason[56]` 由 0 变 **5**。按 `rdpa_cpu.c` 字符串表顺数，index 56 = `rdpa_cpu_rx_reason_udef_0`，即 `xrdp_m3_m2_e5_compose()` 设置的 `fc.trap_reason`，说明这 5 帧**命中 NATC 后被送入 CPU trap**，而非硬件直转。
- **key1（if20 vport2 10.0.0.1→10.0.0.2；`addfwd ... 17 2 2`）**：写入 rc=0，`mode=e5_fwd vport=2 tx_vport=2`，5 UDP 后等待 ≥2 min 仍 **hit=0 bytes=0**；if20 抓包仅 5 个原始出向帧（00-E0-1A-5C-24-A6→20-78-52-C9-7D-3C），无重写/回环帧，`if20 rxU` 不增；`m2_reason[56]=5` 未变（该 5 为更早 key2 的 trap）。key1 需单独复核端口1 ingress flow/NATC key 匹配（本轮未确认 5 帧是否到达 m3lan1；p207b 同配置曾见 m3lan1 5 帧上 CPU）。
- **旋钮矩阵（均在 key2 上逐项 `del`+改参数+`addfwd`）**：`e5_to_lan=0`、`e5_tx_flow=0`、`e5_l2_hdr_size=18`（含 `e5_l2_tags=1`）、`e5_qos_method=1`、`e5_tc=2`、`e5_actions=1`（forward/trap 位）、`e5_actions=1 + e5_fwd_action=1`（drop）、`e5_ttl=1`、`e5_fwd_action=1`（`actions=0`）、`e5_actions=0 + fwd_action=1` 等均 **无任何重写帧/无 egress**；`e5_l2_offset` 默认 18 与 stock `RDD_PACKET_HEADROOM_OFFSET(18)` 一致，已排除 offset 错误。
- **源码核对**：`ip_class_prepare_new_rdd_ip_flow_params_ex()` 设置 `phy_egress_port`、`tx_flow=(dir==ds ? vport : lan_or_wifi ? vport : wan_flow)`、`to_lan=(vport==wan0)?0:1`、`l2_hdr_offset=api+18`；`ip_class_prepare_rdd_ip_flow_params()` 再设 `trap_reason`、`actions_vector`、`l2_hdr_size`、`l2_header`。p208 默认 E5 result 已与 stock LAN forward 语义一致（除未能解释的 trap）；**actions_vector bit0=0 本应 forward，但硬件仍按 trap_reason=udef_0 trap**。推测 NATC 结果对“无 trap 位”的解释/其他必需字段（或该平台 NATC result 路径仅支持 trap/drop、需 stock 专有 bit/`fwd_action` 组合或硬件限制）仍待进一步查证；建议后续直接对照 stock RDPA 写 NATC 的实机/二进制行为，或检查 `natc_control`/`fwd_action` 位定义、flow cache 结果映射与 p204e2 差异。
- **异常/背景**：dmesg 5 条 `WARNING`/`Call trace`（`dev_addr_check`、`wl_cfg80211_event [dhd]`、`wl_inform_single_bss [dhd]`、`wl_set_wsec_info [dhd]`，36.9–51.2s）属既有 DHD/cfg80211 WiFi 警告，**非 xrdp_m3**；`dmesg` Oops/BUG/panic 计数=0。p208 运行约 40 min，无 xrdp_m3 异常。
- 清理/收尾：`echo del > m2_natc`（added=0，read not added）、`e5_enable=0`、`e5_actions=0 e5_fwd_action=0`、其余旋钮恢复默认；host 删除 `10.0.0.x` 临时 IP/路由/邻居与 `k1udp/k2udp` pktmon filter，恢复 if12=.104、if14=.171、if20=.100+.2.106、if27=.101 及 .77 永久邻居；postcheck：uname 6.18.69、cmdline `root= rootwait ...`（零 eMMC）、lsmod 正常、IRQ36=2251、uptime 40min、0 Oops；HA off entity/siblings off、ping FAIL、metering **W=12 mA=50**（未归零，同 p205/p207 现象）。
- 证据：`port/owrt-test/logs/p208-*`（natc-add、cap-k2、default-egress-post、scan-*-post、key1-*、fwdact1-*、ct、postcheck*、ha-off、host-cleanup）；抓包 `C:\temp\m8-e3\p208-*.etl/.txt`；runner/脚本见 `port/owrt-test/logs/p208-*`。

## 11. p209（NATC DS/US 表方向 + SFP flow0 forw_mode，2026-12-31）

### 11.1 背景与假设（源自 `M8-hwaccel-e5-rootcause.md`）

- p208 default result 字段与 stock LAN forward 语义一致（`actions=0/fwd_action=0/raw l2_size=0` 均正常）；
  但 **US 表 + `to_lan=1` + `tx_flow=LAN vport(2)` 是非 stock 组合**。stock `rdpa_ip_class_ex.c:594-620`：
  US 表 egress 只有 WAN（`to_lan=0, tx_flow=wan_flow`）或 WLAN（`to_lan=1, tx_flow=CPU vport 9..16` +
  `egress_cpu_vport=1`）；**LAN 出口只能来自 DS 表**（`to_lan=1, tx_flow=LAN vport`）。
- 假设：fw4 US handler 校验该组合后按 result 的 `trap_reason=udef_0` trap → 与 p208 观测
  `m2_natc hit=5 bytes=320` 且 `m2_reason[56]=5` 一致。**不要改 `actions_vector` 极性**（bit0=no_fwd/trap 位）。
- 表映射源码确认：`kernel-4.1.45/kernel-include/sdk/rdp-include/target/rdp_subsystem/data_path_init.h:220-221`
  `tuple_lkp_ds_tbl = 0`、`tuple_lkp_us_tbl = 1`；`rdpa_types.h:43` `rdpa_dir_ds=0, rdpa_dir_us=1`。

### 11.2 p209 代码改动（`port/xrdp/xrdp_m3_probe_main.c`、`port/xrdp/xrdp_m3_sfp_dp.c`）

- `XRD_M3_VERSION` → `m3-2026-12-31-p209`。
- `struct xrdp_m3_m2_natc` 新增 `u8 dir`（0=ds/table0，1=us/table1）；静态初值 `.dir=1`（兼容旧状态）。
- `m2_natc` debugfs `addfwd` 语法变为：
  `addfwd [ds|us] <src_ip> <dst_ip> <sport> <dport> <proto> <in_vport> <tx_vport> [vlan]`；
  省略方向 token 时用模块参数 `e5_dir`（int，0644，默认 1=us；0=ds；非法返回 `-EINVAL`）。
  方向 token 优先级高于 `e5_dir`；原 0 参数/7–8 参数行为保留（默认 us/table1）。
  DS 使用 table 0，`rdd_ip_class_result_entry_compose(..., rdpa_dir_ds)`；US 用 table 1，`rdpa_dir_us`。
  key 仍由 `rdd_ip_class_key_entry_compose(t, key, in_vport)` 生成（stock 同函数，key 不含 dir）。
- `m2_natc state/read/decoded/del/counters` 全部按记录方向/表工作；日志打印 `dir=us|ds tbl=0|1`；
  `addfwd` 日志增加 `dir/tbl`；`m2_fc cfg`、`DIAG M2`、`m2 loaded` 增加 `e5_dir` 与 `def_flow_extra`。
- 新增只读模块参数 `def_flow_extra`（uint，0444，默认 0）：`def_flow_mode=1` 时 bit0 选择
  SFP flow0/vport0（ctx_index 16）为 `forw_mode=flow`；当 `def_flow_sel=0` 时 flow0 也自动纳入。
  实现为 `bool xrdp_m3_m2_flow0_flow_mode()`，`xrdp_m3_sfp_dp.c:sfp_dp_flow_vport_init()` 在
  `dctx` 填充后按此设置 `dctx.forw_mode = rdpa_forwarding_mode_flow`，日志打印 `forw_mode=flow|pkt`。
  默认（`def_flow_mode=0` 或 `def_flow_sel!=0 && def_flow_extra=0`）保持原 pkt/flow0 行为。
- 原有 0644 单变量旋钮（`e5_phy_egress/tx_flow/to_lan/actions/fwd_action/qos_method/tc/l2_offset/l2_hdr_size/l2_tags`）
  及 `e5_enable/e5_ttl/e5_l2_dst_mac/e5_l2_src_mac` 不变；`e5_enable=0` 默认仍关闭 E5。
- 回滚：`e5_enable=0`（或 `ffc=0`）回 L2-only；`def_flow_mode=0` 回 pkt mode；`def_flow_sel=295` 只保留 flow295。

### 11.3 p209 构建与 overlay

- ko：`port/xrdp/xrdp_m3_probe.p209.ko`（stripped）1,778,664 B，
  md5 `9c3b9a621b7950fba38bd29245c2ded5`，
  sha256 `7b9aaa052ce1b05eb9f95bfd03fa00f0329ff9800c227d34f9af9fd750b20f7d`；
  unstripped `port/xrdp/m3-build/xrdp_m3_probe.ko` 7,121,464 B sha256 `e66d31b3…58af`；
  kernel build log `port/owrt-test/logs/p209-m3-build.log`（rc=0，main.c/sfp_dp.c warning=0，3 条 vendor header warning）；
  `nm -u`=154，vermagic `6.18.69 SMP mod_unload aarch64`，新增 parm `e5_dir:int`、`def_flow_extra:uint`。
- base = `k618p208.elf`（sha256 `3cd78c7c…6b7b`，未改动），DTB = `k618p208.dtb`
  （sha256 `910816d4…29c5`，7661 B，md5 `3e9ecab17c3cfdecfec12f151f0342bc`）。
- `k618p209.elf` 43,425,800 B，md5 `e5e14feb606ff706a9e442dab8a94a72`，
  sha256 `1de82e752591d360f4aa0c8ac94601cfe5015cda5e5e789fa903fe3d521e1a3c`；
  entries=801 real=800 raw=28,885,272 padded=28,885,504 **slack=2,684,932**；
  嵌入 ko 回读 sha256 = stripped ko；`60-xrdp-m3` 1151→1182 B sha256 `ebbef507…b90`；
  `port/owrt-test/p209_build.py` 与 `p209-build.txt` 已记录。
- overlay `p209_overlay/etc/modules.d/60-xrdp-m3`：p208 基栈 +
  `def_flow_mode=1 def_flow_sel=0 def_flow_extra=0 m2_flow_sel_mask=0 ffc=1 tx_qos_map=1 e5_enable=1`
  及全部 E5 旋钮默认值 + `e5_dir=1`。
- 已拷贝 `/mnt/c/tftproot/k618p209.{elf,dtb}` 与 `root@192.168.6.2:/tmp/tftp/`，两端 sha256 核验一致。

### 11.4 p209 板测计划与判据（board-b1）

> 注意：`m2_natc hit/bytes` 更新滞后 **≥20 s**（p208 观测）；删除重加同一 key 后 hit 可能保持 0/旧值，
> **不要用 del→addfwd 同 key 做矩阵**；每次改旋钮/方向后换新 key 或等待 ≥60 s，并记录 `cat m2_natc` decoded。
> 实验先后顺序避免用同 key 连续删加；DS 用 in_vport=0、US 用 in_vport=1/2 的 key 天然不同。

- **T-DS（SFP vport0 → LAN1 vport2）**：
  `echo 'addfwd ds 192.168.1.101 10.0.0.2 12345 54321 17 0 2' > /sys/kernel/debug/xrdp_m3/m2_natc`
  （`in_vport=0` = SFP vport0/m3sfp0；`tx_vport=2` = LAN1/m3lan1；key 为 if27→10.0.0.2 UDP 12345→54321）。
  核对 `cat m2_natc`：`dir=ds tbl=0`、`phy_egress_port=0`、`to_lan=1`、`tx_flow=2`、`l2_raw_size=0`、
  flow0 readiness 日志 `ingress vport=0 default flow forw_mode=flow ready`（overlay `def_flow_sel=0` 应满足）。
  从 Windows if27（192.168.1.101）发 30 帧 UDP 源端口 12345 到 10.0.0.2:54321，等 ≥60 s：
  判据：`hit=30 bytes=1920`；`m2_reason[56]` 不增（或远小于 30）；if20 pktmon 抓到 30 个 L2 重写帧
  DA=`00:e0:1a:5c:24:a6`、SA=`20:78:52:c9:7d:3c`、EtherType 0x0800、IP 头不变；
  入口 m3sfp0/m3lan* rx 数据帧不随命中帧增长、`various[80/81]`/`Rx#`/r2/r41 不增；0 Oops。
- **T-US-WAN（US 表 WAN 出口，stock 组合）**：
  先 `echo 'addfwd us 10.0.0.1 10.0.0.2 12345 54321 17 2 1'` 前需把旋钮改为 `e5_to_lan=0 e5_tx_flow=0 e5_phy_egress=1`
  （WAN/GPON；`tx_vport` 仅作占位；US table1）。从 if20 发 10.0.0.1→10.0.0.2 30 帧 UDP，等 ≥60 s，
  比较 `hit/bytes` 与 `m2_reason[56]`，用于验证“US 表仅 WAN/WLAN 组合被接受”的边界。
- 若 **DS 也 trap r56**：说明还有其它条件；保留同一 image 用 `cat m2_natc` 的 decoded 与 pktmon 记录，
  再按单变量（`e5_to_lan/e5_tx_flow/e5_phy_egress/e5_l2_*`）调整；不要先改 `actions_vector=1`。
- 回归：确认 L2 桥（if14↔if20）仍命中硬件 ARL、不进 CPU；p209 默认 `e5_enable=0` 可完全回 p206 行为。

## 12. p210（E5 H1/H2 护栏：TX_FLOW fill/dump + three_tuple_enable）

板测 p209（T-DS hit=30/r56=0 但无出口帧；T-US-WAN 同）后，`docs/plans/M8-hwaccel-e5-rootcause.md §10`
把根因收窄到 fw4 命中后的 `processing_header_update`：它用 `ctx[342]` 作索引检查 `TX_FLOW[idx]`
的 VALID 位（bit7），无效则静默丢包（不 trap）。默认工厂 TX_FLOW 仅 0/0x101/0x102/0x105 有效；
若 NATC result 的 `to_lan/tx_flow` 未写回 ctx[342]，idx 落回 0 或其它无效项即被丢。
另外 stock `rdpa_ip_class.c:501` 在 `ip_class_post_init` 调 `rdd_3_tupples_ip_flows_enable(1)`，
M8 从未调用（`RDD_NAT_CACHE_CFG.three_tuple_enable` 未置）。p210 只加护栏/诊断，不改 E5 result 语义：

### 12.1 改动（`port/xrdp/xrdp_m3_probe_main.c`）

- `XRD_M3_VERSION` → `m3-2026-12-31-p210`。
- 新增模块参数 `e5_3tup`（int，0644，默认 **1**）：stage3 在 `data_path_init`/`ffc` 后调用
  `rdd_3_tupples_ip_flows_enable(1)`（写所有 core `RDD_NAT_CACHE_CFG.three_tuple_enable`），
  立即用 `RDD_NAT_CACHE_CFG_THREE_TUPLE_ENABLE_READ_G` 读回并打印
  `xrdp_m3: 3tup: ... readback three_tuple_enable=1`；`m2_fc cfg` 行追加 `e5_3tup=%d three_tuple_enable=%u`。
  `e5_3tup=0` 可回退（不写该位）。
- 新增 debugfs：
  - `/sys/kernel/debug/xrdp_m3/txflow_dump`（0444）：汇总 320 项有效数 `valid_count`，并逐项打印
    `idx={0,1,2,3,0x100,0x101,0x102,0x105}` 的 `valid=%u qptr=%u raw=%#x`
    （`raw = qptr | valid<<7`，即 TX_FLOW 单字节）。
  - `/sys/kernel/debug/xrdp_m3/txflow_fill`（0200）：写 `fill [start end qptr]`（可省略 `fill` 和参数），
    默认 `start=1 end=319 qptr=1`；用 `RDD_TX_FLOW_ENTRY_QOS_TABLE_PTR_WRITE_G` +
    `RDD_TX_FLOW_ENTRY_VALID_WRITE_G(1,...)` 填表并逐项读回计 errors；**始终跳过 0、0x101、0x102、0x105**
    （保留 US flow0 与 LAN vport1/2/5 原值），日志 `txflow_fill: start end qptr filled skipped_reserved errors
    idx0(v,q) idx101(v,q) idx102(v,q) idx105(v,q)`。注意 0x100 在默认范围 1..319 内会被填为 valid/qptr=1。
- 保留 p209 全部命令/参数与 `e5_enable=0` 默认关闭；`m2_natc del/同 key 重加` 滞后限制未改。
- 副作用说明：TX_FLOW 是 flow-cache 出口公共表；fill 会让原本无效的 idx（含 WAN vport0 的 0x100）有效并
  指向 qos_table_ptr=1。仅在 p210 调试/板测镜像中手动执行；重启即恢复，勿在正式镜像调用。

### 12.2 构建与产物

- base = `k618p209.elf`（sha256 `1de82e75…1a3c`，md5 `e5e14feb…a72`，未改动）；
  DTB = `k618p209.dtb`（sha256 `910816d4…29c5`，7661 B，md5 `3e9ecab17c3cfdecfec12f151f0342bc`）。
- ko（stripped）：`port/xrdp/xrdp_m3_probe.p210.ko` 1,784,480 B，
  md5 `39d4e18ccdbc4bc61b3185c775c24493`，sha256 `f3afd7045397118cf18a76cf68bd7bb8855cd907cf1f593b20d61d874178128a`；
  unstripped `port/xrdp/m3-build/xrdp_m3_probe.ko` 7,134,216 B sha256 `b73d4e42e0822bdbf387039af0badd8bca9d7263d578c683c280109743305046`；
  kernel build log `port/owrt-test/logs/p210-m3-build.log`（rc=0，main.c 0 warning，日志 2 条 vendor warning），
  `nm -u`=154，`e5_3tup:int` 参数。
- overlay `p210_overlay/etc/modules.d/60-xrdp-m3` 1372 B sha256 `97d69dabb4c2503fe30b1e5a15c04359efe9be6cb1d223bf4204ec08286306bd`：
  p209 参数栈 + `e5_3tup=1`。
- `k618p210.elf` 43,425,800 B，md5 `ce1305c895b0d4129902b6e6e1f49049`，
  sha256 `8f84bdfd9526f0635ff236adb067a93afc1280446203a5c2f23abf45e6a2adcf`；
  entries=801 real=800 raw=28,891,276 padded=28,891,648 **slack=2,678,788**；
  嵌入 ko 回读 sha256 = stripped ko；`60-xrdp-m3` 1182→1372 B。
- 已拷贝 `/mnt/c/tftproot/k618p210.{elf,dtb}` 与 `root@192.168.6.2:/tmp/tftp/`，sha256 核验一致；
  构建记录 `port/owrt-test/p210-build.txt`、脚本 `port/owrt-test/p210_build.py`。

### 12.3 板测顺序与判据（board-b1）

1. 启动 p210，确认 `m3-2026-12-31-p210 loaded`、`xrdp_m3: 3tup: ... readback three_tuple_enable=1`、
   `cat /sys/kernel/debug/xrdp_m3/m2_fc` 中 `e5_3tup=1 three_tuple_enable=1`。
2. `cat /sys/kernel/debug/xrdp_m3/txflow_dump` 记录 fill 前基线（应 `valid_count=4`：
   0/0x101/0x102/0x105，0 的 qptr=32，0x101/102/105 qptr 来自 tx_qos_map）。
3. 做 H2 最小测试：先 **不 fill** 运行 T-DS（`addfwd ds 192.168.1.101 10.0.0.2 12345 54321 17 0 2`，
   等待 ≥60 s 看 hit/bytes，pktmon if20 看重写帧）——验证 `three_tuple_enable` 是否单独足够。
4. 若仍无出口帧：`echo 'fill 1 319 1' > /sys/kernel/debug/xrdp_m3/txflow_fill`，核对日志
   `filled=316 skipped_reserved=3 errors=0`、`cat txflow_dump` 应 `valid_count=320`，且
   0/0x101/0x102/0x105 原值不变。再发 T-DS（新 key 或等 ≥120 s，避免同 key del/add 限制）：
   - H1 成立（ctx[342] 索引默认无效项）：fill 后 if20 pktmon 应出现 L2 重写帧
     （DA=`00:e0:1a:5c:24:a6`、SA=`20:78:52:c9:7d:3c`、0x0800、IP 不变），命中数增长、r56 不增。
   - 仍无帧：说明丢失点在 TX_FLOW 之后（TX_FLOW[0] 队列链 / qptr / phy_egress / actions），
     记录 fill 后 `txflow_dump`、`m2_natc` decoded、r56/r2/Rx#/various[80/81] 与 pktmon 再定位。
5. 回归：不执行 fill 时 L2 桥（if14↔if20）行为应与 p206/p209 相同；`e5_3tup=0` 可回退 H2 初始化。
