# M8 SFP-3 P1 实现记录（p199 / p199off：EPON AE 10G PON 最小 RX 数据面 + m3sfp0 netdev）

日期：2026-12-31。写域：`port/xrdp/`（新增 `xrdp_m3_sfp_dp.[ch]`，改 `xrdp_m3_probe_main.c`、`xrdp_m3_netdev.c`、`xrdp_poc_stubs.c`、`Makefile`）、`port/owrt-test/`（`p199_build.py`、`p199_overlay/`、`p199off_overlay/`、`k618p199*.elf`）、`docs/plans/`。未上板、未构建整机固件、未改 DTB/dhd/WiFi、不动 M9/DP4（p194/p194m/p198）产物、未改 eMMC/串口/TFTP。

## 1. 产物与校验

| 产物 | 大小 | md5 | sha256 |
|---|---|---|---|
| `port/owrt-test/k618p199.elf` | 43,425,800 B | `dcc66e959e0d54536fc29d7c6095c3e8` | `f29e31f6d1f412c115238a0f1692a8431454e5bf1dbfae6544e214c8a9111fdd` |
| `port/owrt-test/k618p199.dtb` | 7,661 B | `3e9ecab17c3cfdecfec12f151f0342bc` | `910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5` |
| `port/owrt-test/k618p199off.elf` | 43,425,800 B | `788018c334ac8d17fdcc2be9719c9044` | `b5e56bbef1a92a3abe496dffc8f19c419f6bc44880fc008acb1c25b16f660934` |
| `port/owrt-test/k618p199off.dtb` | 7,661 B | `3e9ecab17c3cfdecfec12f151f0342bc` | `910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5` |
| `port/xrdp/xrdp_m3_probe.p199.ko` | 1,698,544 B | — | `2d06c610c7cc82c7b56d59902938cecd230d58206a7cb02bb9fe993282ca2d92` |
| `port/support/bcm_support_probe.p198.ko` | 195,656 B | — | `ff01d1094b7bf98931fefb77ebbd2381f7a9adf04eb602ecf42320f2dbba50db` |
| `port/owrt-test/bcm_lport_phys.p191.ko` | 1,735,840 B | — | `ab17a5c4b8701a276072c271fda3a61b740975ba6512d23928f67cb21c55ba4a` |

- 基座：`k618p190.elf`（p190 LAN 参数/overlay，0x13），DTB 用 `k618p190.dtb`（=p192 dtb），与 p198 相同。
- 嵌入模块：`xrdp_m3_probe.p199.ko`、`bcm_support_probe.p198.ko`（p198 含 6858 gearbox `0x8014402c=0x1f` 修复与 sfp rescan；**不是** p195）、`bcm_lport_phys.p191.ko`。
- overlay：`p199_overlay`（=p198 参数 + `sfp_dp=1 sfp_dp_mask=0xf sfp_rx_path=0 sfp_tx_path=0`）；`p199off_overlay`（`pon_mode=off pon_laser=0 sfp_dp=0`，零 SFP AE/PON 写，对照用）。
- 打包校验：`repack_m3` 校验 base 负载前后不变、关键 overlay 条目（`02_network`、`99-xrdp-m3-br-mac`、firewall/dhcp/rc.local、`50-dhd`、`dhd.ko`、`wifi-autostart.sh`、`uci-defaults.sh`、`config_generate`）与 base 逐字节一致；801 entries / 800 real；slack 2,765,828 B。
- 构建日志：`port/xrdp/logs/m3-build-p199.log`（`XRDP_BUILD_RC=0`）；打包日志：`port/owrt-test/p199-build.txt`。

## 2. 参数（模块参数均 `0444`，只读，不提供运行时热改）

| 参数 | 默认 | 说明 |
|---|---|---|
| `pon_mode` | `off` | p198 已有：`off|ae10|ae1`，AE SerDes/link bring-up 由 `sfp_ae.c` 执行 |
| `pon_laser` | `0` | p198 已有：`1` 才授权 GPIO59 TX-enable / MISC_3.LASER_OE；`0` 拒绝 AE |
| `sfp_dp` | `0` | **p199 新增**：`1` 才在 AE 成功后启动 PON 数据面（`0` = p198 等价，零新增寄存器写） |
| `sfp_dp_mask` | `0xf` | bit0 flow/vport；bit1 `data_path_init_fiber`；bit2 EPN/LIF；bit3 `m3sfp0` netdev（可逐位跳过做 A/B） |
| `sfp_rx_path` | `0` | `0`=正常 VIQ8（`BBH_RX_WAN exc_en=0`，group0/core4 processing）；`1`=保留 `exc_en=1`（VIQ17/group1/core1 `wan_direct`）做 A/B |
| `sfp_tx_path` | `0` | `0` TX 丢弃（P1 仅 RX）；`1` 保留位，P1 未实现，仅 rate-limited 警告 |

overlay 参数行（p199）：
```
xrdp_m3_probe stage=3 enable_writes=1 lport_ports=0x13 nd_lport_mask=0x13 phy_init=1 phy_poll=60 phy_poll_interval_ms=100 phy_wait_ms=30000 link_cfg=1 netdev_mode=1 diag=0 pon_mode=ae10 pon_laser=1 sfp_dp=1 sfp_dp_mask=0xf sfp_rx_path=0 sfp_tx_path=0
```
`p199off`：`... pon_mode=off pon_laser=0 sfp_dp=0`。

“默认 off 等价 p198”有两层保证：
1. `sfp_dp=0` 且 `pon_mode=off` → `xrdp_m3_sfp_ae_maybe()` 直接 return，无任何寄存器写、无 netdev；
2. `sfp_dp=0` 且 `pon_mode=ae10` → 只跑 p198 的 AE link，不调用 `xrdp_m3_sfp_dp_init()`（行为=p198）。
`sfp_dp=1` 但 `pon_mode=off` → 只打印警告并跳过，不写任何 PON 寄存器。
`sfp_ae_setup()` 返回非 0 时 `sfp_dp` 也跳过（`p199 SFP dp skipped: sfp_ae_setup rc=...`），避免 AE 未成功时写 EPN/LIF。

## 3. 流程与写域

统一调用点：`port/xrdp/xrdp_m3_probe_main.c` 中 `xrdp_m3_sfp_ae_maybe()`（stage2/3 之后、LAN/WiFi 网络栈已起之后）：
```
if pon_mode == off -> (sfp_dp? warn) return
pr_info p199 SFP AE request pon_mode=... pon_laser=... sfp_dp=...
rc = sfp_ae_setup(pon_mode, pon_laser)        // p198：SFP 在位/EEPROM/激光门禁 + SerDes/XPCS/link
pr_info p199 SFP AE done rc=%d
if (!sfp_dp) return
if (rc) { pr_warn p199 SFP dp skipped: sfp_ae_setup rc=...; return; }
dp_rc = xrdp_m3_sfp_dp_init(pon_mode)
pr_info p199 SFP dp done rc=%d
```
任何失败只打印日志并返回，**不阻塞 LAN/WiFi/XRDP 栈**；退出路径 `xrdp_m3_sfp_dp_exit()` 在 `xrdp_m3_netdev_exit()` 之前。

### 3.1 `port/xrdp/xrdp_m3_sfp_dp.c`（新增，~520 行）

`xrdp_m3_sfp_dp_init(pon_mode)`：
1. 校验 `sfp_dp` 与 `pon_mode ∈ {ae10, ae1}`（其它 `-EINVAL`）。
2. 先置 `xrdp_m3_sfp_ae_mode=1`、`xrdp_m3_sfp_ae_1g`（供 `xrdp_poc_stubs.c` 的 `rdpa_is_epon_ae_mode()`/`rdpa_wan_speed_get()` 返回真/10G 或 1G），再按 `sfp_dp_mask` 顺序执行：
   - bit2 `sfp_dp_epn_lif_up(is_1g)`：EPON 块 `0x80140000`（`ioremap 0x2000`，覆盖 EPON_TOP/EPN/LIF）；
     - `EPON_TOP.RESET(0x4)` 读改写：置 `BIT(0)`(EPN)+`BIT(2)`(NCO)，保留其它位（含 p198 的 XIF/XPCSRX/XPCSTX 位 4/5/6），`BIT(1)`(LIF) 拉低 20ms 再拉高 20ms（4.1.45 `EponTopClearReset(EponTopLifR)`）。
     - EPN 寄存器（`0x80141000 + off`）：`CONTROL_0=0x60001173`（AE：FCS append/replace、rptsel、`utxloopback`、utx/drx rst_pre+en）、`MAX_GNT_SIZE=20000`、`MAX_FRAME_SIZE=10000`、`TIME_STAMP_DIFF=64`、`MAIN_INT_STATUS=0xffffffff`、`GNT_TIME_START_DELTA=1000`、`DN_RD_GNT_MARGIN=1023`、`DN_GNT_MISALIGN_THR=2`、`PAUSE=300`、`GNT_INTERVAL=3816`、`SPARE_CTL=1`、`CONTROL_1=0x00040006`、`ENABLE_US_FEC=0`、`PERSISTENT_REPORT_CFG=0xffffffff`、`DROP_DISC_GATES=0xffffffff`、`PASS_GATES=0`、`RESET_L2_RPT_FIFO=0xffffffff`、`ENABLE_GRANTS=0`、`ENABLE_UPSTREAM=1`。
     - LIF 寄存器（`0x80141800 + off`）：`PON_CONTROL` = AE10 `0x0010118a`（rxbitflip/ppsclkrbc/cfp2pmode/cfp2pshortpre/txrstn_pre/txen）/ AE1 `0x0010118f`（多 rxrstn_pre|rxen）；`INTER_OP = BIT(25)|0x206`（promisc）；`FEC_CTL=7`；`SEC_CTL` 读改写 `|0xc`（up/dn rst_pre）+ `|0xc0000000`（禁用 MPCP/OAM 加密）；`LASER_ON_DELTA=32`、`LASER_OFF_IDLE=0x002000a0`、`SEC_UP_MPCP_OFF=36`、`LLID0(0x40)=0x00015555`（phy=0x5555|LlidEn bit16；4.1.45 `AeDriver.c` `LifCreateLink(0,0x5555)`）；`INT_STATUS=0x003fffff`。
     - 全部写后回读并打印 `sfp_dp: EPN/LIF up mode=... RESET old->new`、`EPN ctl0/ctl1/up/usfec/max_frame`、`LIF pon_ctl/iop/fec/sec/llid0`、`EPN main_int_status(rd)`。
   - bit1：`data_path_init_fiber(is_1g ? MAC_TYPE_EPON : MAC_TYPE_XEPON)`（gen-src `rdp_subsystem/data_path_init.c:2357`；参数为 **MAC_TYPE**，不是 BBH 号；LAN 的 `data_path_init()` 已初始化 BBH_RX/TX core0、QM、dispatcher；fiber 只追加 `BBH_ID_PON=8` 的 `bbh_rx_pon_init`/`bbh_tx_pon_init`、`dispatcher_reorder_wantype_init`、`qm_wantype_init`、EPON 的 `rdd_tm_epon_cfg`/`BB_ID_TX_PON_ETH_STAT` 等）。随后按 `sfp_rx_path` 调 `ag_drv_bbh_rx_exc_en_set(BBH_ID_PON, 0|1)`（0=正常 VIQ8；默认 0，与 4.1.45/`data_path_init_fiber` `bbh_rx_cfg` 的正常路径一致）。
   - bit0 `sfp_dp_flow_vport_init()`：
     - `rdd_rx_flow_cfg(0, FLOW_DEST_ETH_ID, 0, RX_FLOW_CNTR_GROUP_INVLID_CNTR)`（PON flow 0 → vport 0）；
     - `rdd_cpu_vport_cpu_obj_set(0, 0)`（vport 0 → CPU_OBJ 0；M3 已把 vport 0..39 全部映射到 CPU_OBJ 0）；
     - `rdd_rx_default_flow_cfg(0, 16, &dctx)`：host trap、`trap_reason=rdpa_cpu_rx_reason_flow`、`policer=-1`；`ctx_index=16` 避开 LAN 流使用的 0..4；counter 由 `drv_cntr_counter_alloc(TCAM_IPTV_DEF_CNTR_GROUP_ID)` 分配（失败回退 0 并告警）；
     - `rdd_ag_processing_vport_cfg_entry_get/set(0)`：`sa_lookup_en=1, da_lookup_en=1, sa/da_lookup_miss_action=ACTION_TRAP`；`rdd_ag_processing_vport_cfg_table_bridge_and_vlan_lookup_method_set(0, 0)`；
     - 打印 `sfp_dp: flow0 -> vport0, def_flow ctx_index=16 action=host cntr=...`、`sfp_dp: vport0 cfg sa_en=... da_en=... sa_miss=... da_miss=...`。
   - bit3 `sfp_dp_netdev_init()`：`m3sfp0`（`alloc_etherdev`、随机 MAC、`netif_carrier_off`、`needs_free_netdev`），`ndo_open/stop/start_xmit/get_stats64`；RX 由 demux 送入；**TX 一律丢弃**（`sfp_tx_path=1` 仅打印 rate-limited 警告）。
3. 成功置 `sfp_dp_ready=true`，打印 `sfp_dp: init done mode=... mask=... ready=1`；任一步失败打印 `-EPERM/-ENODEV/...` 并返回（LAN/WiFi 继续）。

### 3.2 RX demux 与状态

- `xrdp_m3_netdev.c` 的 `xrdp_m3_netdev_rx_one(ring_id, info, from_napi)`（M3 统一 RX 入口，ring0/ring3/ring4 共用）在 `if (!info) return;` 后调用 `xrdp_m3_sfp_rx_demux(ring_id, info, from_napi)`；返回 true 即消费（不再走 LAN vport 逻辑）。
- demux 条件：`sfp_dp_ready && priv->up && info->vport == 0`（LAN vport 1..5 仍归 m3lanN）；`info->data` 非空；`data_offset ≤ 2048 && size ≤ 2048-data_offset && ETH_HLEN ≤ size ≤ 1522`（`PKTBUF 2048`，`m3sfp0` MTU 1500）；`netdev_alloc_skb(size+NET_IP_ALIGN)` → `skb_put_data` → `eth_type_trans` → NAPI 中 `netif_receive_skb`，否则 `netif_rx`；然后 `rdp_recycle_buf_to_feed(PDATA_TO_PFKBUFF(info->data, BCM_PKT_HEADROOM))`（与 M3 `nd_raw_rx_noport` 相同的回收；**未**做 ARP/ICMP auto-reply）。
- 计数器：`m3sfp0` 的 `rx_packets/rx_bytes/rx_multicast/rx_dropped`、`tx_dropped` 在 `get_stats64` 暴露（`rx_multicast` 映射到 `st->multicast`；注意 `rtnl_link_stats64` 无 `rx_multicast` 字段）。
- M3 flow 表覆盖：`xrdp_m3_init_tables()` 的 `rdd_cpu_tc_to_rxq_set` 覆盖全部 8 CPU port × 8 TC（64 项），做 vport 0..39 映射，因此 PON 的 vport 0 不需要额外表；`BBH_ID_NUM=9`，PON 的 BBH 是 id 8。

### 3.3 修改的已有文件

- `xrdp_m3_probe_main.c`：版本 `m3-2026-12-31-p199`；include `xrdp_m3_sfp_dp.h`；`xrdp_m3_sfp_ae_maybe()` 加 `sfp_dp` 分支（见上）；exit 增加 `xrdp_m3_sfp_dp_exit()`。未改 LAN/XRDP 初始化序列。
- `xrdp_poc_stubs.c`：`rdpa_wan_speed_get()`：`xrdp_m3_sfp_ae_mode` 时返回 `ae_1g?rdpa_speed_1g:rdpa_speed_10g`，否则 `rdpa_speed_1g`；`rdpa_is_epon_ae_mode()` 返回 `xrdp_m3_sfp_ae_mode?1:0`。
- `Makefile`：`$(XRDP_PROBE_MOD)-y += xrdp_m3_netdev.o xrdp_m3_sfp_dp.o`。
- `xrdp_m3_sfp_dp.h`（新）：extern 变量 + `xrdp_m3_sfp_dp_init/exit`、`xrdp_m3_sfp_rx_demux` 原型。

## 4. 预期 dmesg（p199，成功路径）

```
xrdp_m3: p198 SFP AE request pon_mode=ae10 pon_laser=1
sfp_ae: ... (p198：SFP present, gearbox 0x2c=0x1f, SERDES_STATUS=0x7d, XPCSRX RX_STATUS=0x20 ...)
xrdp_m3: p199 SFP AE request pon_mode=ae10 pon_laser=1 sfp_dp=1
xrdp_m3: p199 SFP AE done rc=0 (LAN/WiFi continue regardless)
xrdp_m3: sfp_dp: p199 PON data path start mode=ae10 mask=0xf rx_path=0 tx_path=0
xrdp_m3: sfp_dp: EPN/LIF up mode=ae10 RESET 0x00000071->0x00000077
xrdp_m3: sfp_dp: EPN ctl0=0x60001173 ctl1=0x00040006 up=0x00000001 usfec=0x00000000 max_frame=10000
xrdp_m3: sfp_dp: LIF pon_ctl=0x0010118a iop=0x02000206 fec=0x00000007 sec=0x... llid0=0x00015555
xrdp_m3: sfp_dp: EPN main_int_status(rd)=...
xrdp_m3: sfp_dp: data_path_init_fiber(MAC_TYPE_XEPON) rc=0
xrdp_m3: sfp_dp: BBH_RX_WAN exc_en=0 (normal VIQ8 group0/core4)
xrdp_m3: sfp_dp: flow0 -> vport0, def_flow ctx_index=16 action=host cntr=...
xrdp_m3: sfp_dp: vport0 cfg sa_en=1 da_en=1 sa_miss=... da_miss=...
xrdp_m3: sfp_dp: m3sfp0 registered mac=... mtu=1500 (TX P2 not implemented; sfp_tx_path=0)
xrdp_m3: sfp_dp: init done mode=ae10 mask=0xf ready=1
xrdp_m3: p199 SFP dp done rc=0 (LAN/WiFi continue regardless)
```
关键判据：
- `sfp_ae` 的 p198 判据保持：`SERDES_STATUS=0x7d`、`XPCSRX.RX_STATUS bit5 (CWLOCK)=1`，对端 X520-2 if27 Up 10Gbps。
- `sfp_dp: init done ... ready=1`；`data_path_init_fiber(MAC_TYPE_XEPON) rc=0`；`m3sfp0` 注册成功。
- 若某步失败会看到 `sfp_dp: ... failed rc=`，`p199 SFP dp done rc=<0`；LAN/WiFi 仍正常（不阻塞验证）。

## 5. 板测（板子由 lead 安排，p199/p199off 对照）

准备：`k618p199.elf` + `k618p199.dtb`（按既有 CFE/TFTP 内存启动流程；不写 eMMC；串口带外；不改 WiFi/hostapd）。先验证 p199off（零 SFP 写）或先 p199 由 lead 定。

1. 启动后：
   - `dmesg | grep -E 'p199 SFP|sfp_dp|sfp_ae|sfp:'` 查看上述行与 `rc`。
   - `ip -s link show m3sfp0`（应存在，carrier off 直到 `ip link set m3sfp0 up`，但 RX 仍按 `priv->up` 条件；如需收包请 `ip link set m3sfp0 up`）。
   - `ip -s link show m3lan1`（LAN 回归：仍 Up、仍可 XRDP 探针/ARP）。
   - `iw dev` / `wl0/1/2`（WiFi 回归：三 radio、AP 均不受影响；`dmesg | grep -i dhd` 无异常）。
   - "cat /proc/sfp_eeprom"（sfp 仍在位，EEPROM 可读，SCL23/SDA24）。
2. 对端（Windows 以太网 9 / if27, X520-2，10G DAC `XP-DG10-1.5m`）：
   - 看 if27 是否仍 10Gbps（p199 不碰 X520/光模块 SerDes 的链路侧；p198 已 Up 10Gbps）。
   - 先短 MAC 环回/本机发包到对端？P1 TX 禁用，**m3sfp0 不能发送**；RX 验证需由**对端发帧**（例如 Windows 从 if27 对 m3sfp0 MAC 发 ARP/ping 或 `arp -s` 后 ping）：
     - 记录 `m3sfp0` MAC（`ip link show m3sfp0`）。
     - 从 Windows：`arp -s <m3sfp0-ip> <m3sfp0-mac>`（或直接 ping 一个同网段 IP 触发 ARP request 广播/单播；仅需拿到 RX 帧），观察板端 `cat /sys/class/net/m3sfp0/statistics/rx_packets` 是否随发送增长；或 `tcpdump -i m3sfp0 -n -c 10`（若镜像有 tcpdump）。
   - 若 `rx_packets` 一直 0：按 §7 顺序做 A/B（`sfp_rx_path=1`；`sfp_dp_mask` 单步；`diag=1` 看 BBH/QM/live）。
3. 回归判定（必须全部成立才可继续）：
   - p199off：LAN1/2/3 + WiFi（wl0/1/2/wlan0）与 p190/p198 等价，无新增 dmesg 错误。
   - p199：上述 `sfp_dp: init done ... ready=1`、`data_path_init_fiber` rc=0，且 LAN/WiFi 不回归。
4. 记录采回：完整 dmesg（`dmesg -c > ...` 或 `dmesg | tail -n 300`）、`/proc/sfp_eeprom` 当前内容、`ip -s link show m3sfp0 m3lan1`、`/sys/class/net/m3sfp0/statistics/*`。

## 6. 风险与已知未验证项

- **`data_path_init_fiber` 与 LAN `data_path_init` 共存**：静态上它只追加 PON BBH (id 8)/QM group1/dispatcher VIQ8,17、`qm_wantype_init`/`dispatcher_reorder_wantype_init` 会重写 WAN type 相关表；可能影响 LAN 已有 VIQ/table（例如 dispatch wantype 表或 `BB_ID_TX_WAN` 目标）。首次板测必须同时验证 LAN 回归；若 LAN 回归失败，把 `sfp_dp_mask` 置 0x7（跳 bit1 不行，因 PON 依赖 fiber）或进入 C2b（手工 PON 最小初始化、不调 `data_path_init_fiber`），需重新设计。
- **flow/vport/默认流**：`rdd_rx_flow_cfg(0, FLOW_DEST_ETH_ID, 0, ...)`、`rdd_rx_default_flow_cfg(0, 16, ...)`（`ctx_index=16`）、vport0 `ACTION_TRAP`、`rdd_ag_processing_vport_cfg_table_bridge_and_vlan_lookup_method_set(0,0)` 的语义来自 M7/LAN 经验，PON vport 0 未验证。若收不到 RX：按顺序 A/B（i）`sfp_rx_path=1`（`exc_en=1` VIQ17/group1/core1 还是 VIQ8/group0/core4），（ii）`ctx_index` 改回 0（在 `sfp_dp_flow_vport_init` 中替换 `16`），（iii）检查 `rdd_rx_flow_cfg` 返回值（当前未检查，失败仅 dmesg 无提示；可在下一版加打印）。
- **EPN/LIF 值**：全部来自 4.1.45 6858A0 AG 头 + `EponMac.c`/`Lif.c` 静态序列，未在 6.18 板端回读验证；`EPON_TOP.RESET` 位定义来自 6856 `bcm6856_pon_epon.c`，6858 `EPON_EPON_TOP_AG.h` 的 bit 编号可能不同（p198 的 `0x71` 已含 XIF/XPCSRX/XPCSTX 复位位 4/5/6；若 6858 EPN/LIF 复位位是别的 bit，`RESET 0x71->0x77` 会不对——见预期值与实际值对比）。`EPN_CONTROL_0=0x60001173` 的 `utxloopback` 位是 AE 测试态，P2 TX 前需评估是否保留。
- **未调用 `rdpa_gpl_init()` / `sfp_dp` 参数外的初始化**：PON `rdpa_gpl` 里的 `rdpa_if`/port/lport/mtu/link 配置、`bcm_lport_phys` 未覆盖 PON；`m3sfp0` 不依赖 lport，仅走 BBH_RX_WAN → RNR/XRDP → CPU RX ring → netdev demux。`EPN_CONTROL_1` 的 VLAN/PAUSE 等位、`EPN_ENABLE_GRANTS=0`、EPON MPCP/OAM 登录、LIF 流控等未配置；对端发普通以太网帧测试够用，但真正 PON 网络（ONU 注册/MPCP）不在本期范围。
- **RX 形态**：`data_path_init_fiber` 路径按 4.1.45 `rdpa_init_system_fiber` 只做 `bbh_rx_pon_init` + `bbh_tx_pon_init` + `rdd_tm_epon_cfg` + `BB_ID_TX_PON_ETH_STAT`（upstream TM 相关）；若 `rdd_tm_epon_cfg` 依赖本 board 未使能的 `us_tm`/TM worker（stock CFE 固件可能无 PON US TM worker），它可能在初始化阶段只写表不报错，但 RX 路径中 BBH_RX_WAN `exc_en=0` 走 group0/core4 processing（有 M8 runner 固件已有 core4 处理），不依赖 US TM（US TM 只影响 TX）。这与 C2 设计一致；如需验证能否不调 `rdd_tm_epon_cfg`，可将 `data_path_init_fiber` 内 EPON 分支临时摘除（非本期）。
- **TX 未实现**：P1 明确 TX-only P2。`m3sfp0` 发包会被丢弃；不要用 m3sfp0 作 ping 源验证（除对端主动送帧测 RX）。P2 候选：4.1.45 `EPON_UPSTREAM` US TM + 16 CU（需确认 stock CFE runner firmware 是否有 PON US TM worker）、或 `xepon`/RNR core1 Q7 类 6856 方案（6856 用的自定义 RNR worker `bcm6856_natc` 不在 6858 CFE 固件中），以及 `bcm_enet` 的 AE `epon_ae_us_tm_ensure` 类比。`sfp_tx_path` 预留参数。
- **资源/冲突**：`m3sfp0` 的 RX 复用了 `rdp_recycle_buf_to_feed`（GBPM）——与 LAN 共用 feed ring/GBPM 池；默认 feed_entries 未在 p190 overlay（p199 沿用 p190 base 参数；如 GBPM 压力/池不足，需另加 `feed_entries` 或减小 feed）。`xrdp_m3_sfp_dp` 未申请新 DMA/IRQ（RX 走既有的 ring0/3/4 与 IRQ36/39/40；TX 无）。`data_path_init_fiber` 可能触发 `QFQ`/QM group1 分配（对已运行 LAN 的 QM 写入需验证不冲突）。
- **`xrdp_m3_sfp_ae_mode` 对 stubs 的影响**：`rdpa_wan_speed_get()` 会被 GPL 初始化路径用于读取 PON 速率（例如 `data_path_init_fiber`/`wdm` 等）；p199 在 `data_path_init_fiber` 前已置位，匹配 10G。若未置位/ae1，相应路径行为不同；这是本版预期。
- **无脚本自动化测试**：未在板上验证；不得把静态构建成功当作功能成功。

## 7. 下一步（按优先级）

1. （板测）先 p199off 回归，再 p199：按 §4/§5 收集 dmesg + `m3sfp0` 统计；若 RX 不通，按 §6 的 `sfp_rx_path`/`ctx_index` 做下一迭代（p200）。
2. 若 RX 通：先 `m3sfp0` 承接对端 ARP（`sa/da` miss trap），检查能否收到普通 IPv4 帧并统计；再决定 P2 TX（US TM vs RNR core1 Q7 + worker，需要 stock CFE 固件/PON worker 状态）。
3. 若 LAN 回归失败或 `data_path_init_fiber` 冲突：转 C2b（手工 PON 最小 BBH_RX/TX_WAN + QM/dispatcher 配置），避免 `data_path_init_fiber` 全局重配；需新设计条目。
4. WiFi 侧共存实验（p56–p65 的待办）继续单独安排，不与 p199 板测同轮混测。

## 8. 复现

```sh
KDIR=/home/enthlinn/BGW320/immortalwrt/build_dir/target-aarch64_cortex-a53_musl/linux-bcm6858_generic/linux-6.18.69
CROSS=/home/enthlinn/BGW320/immortalwrt/staging_dir/toolchain-aarch64_cortex-a53_gcc-15.3.0_musl/bin/aarch64-openwrt-linux-musl-
STAGING_DIR=/home/enthlinn/BGW320/immortalwrt/staging_dir/target-aarch64_cortex-a53_musl
make -j8 -C $KDIR M=$PWD/port/xrdp MO=$PWD/port/xrdp/m3-build-p199 XRDP_BUILD_M3=1 ARCH=arm64 CROSS_COMPILE=$CROSS STAGING_DIR=$STAGING_DIR modules
cp port/xrdp/m3-build-p199/xrdp_m3_probe.ko port/xrdp/xrdp_m3_probe.p199.ko
$CROSSstrip --strip-debug port/xrdp/xrdp_m3_probe.p199.ko
python3 port/owrt-test/p199_build.py > port/owrt-test/p199-build.txt
```
（support 用已构建的 `bcm_support_probe.p198.ko`，本 p199 未改 support 源码；`Module.symvers` 保持 78 行含 `sfp_ae_setup`/`sfp_eeprom_snapshot`，否则 xrdp modpost 失败。）
