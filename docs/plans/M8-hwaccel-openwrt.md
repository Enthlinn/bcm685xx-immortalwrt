# M8 硬件加速：驱动挂点与 OpenWrt 接入面调研（最小可行方案）

- 日期：2026-12-31
- 范围：只读调研（不上板、不改代码、不构建）；对象为 BGW320-505（BCM6858/BCM96858）M8 自研 6.18 驱动 `port/xrdp/` 与 OpenWrt（immortalwrt）接入面。
- 结论性质：基于现有代码/文档/日志的静态证据；凡标注「未验证/未知」的点，均未在板上实测，须在实现里程碑内先做实验确认。
- 唯一产物：本文件。

---

## 1. 结论摘要

1. **驱动当前是"全部 trap 到 CPU"的默认形态**：`def_flow=1/def_flow_action=2(host)`，所有 vport 的 SA/DA 查找开启但 miss 均为 `TRAP`（`port/xrdp/gen-src/rdd/rdd_bridge.c:91-119`、`port/xrdp/xrdp_m3_probe_main.c:207-213`、`4291` 起 `xrdp_m3_init_flow_vport`）。p201/p190 的 overlay 未开启 `arl_learn`、`arl_add_*`、`arl_mcast_fwd`、`recycle_rings`、`tcam_*`（`port/owrt-test/p201_overlay/etc/modules.d/60-xrdp-m3`），因此基线运行时 ARL 表有效项为 0，**不存在任何硬件转发路径**。
2. **硬件 L2 转发能力已被 DP3b 证明存在，但只验证了"同 vport 静态 DA"**：手工写 ARL 项后 DA 精确命中且 `da_fwd=1` 时硬件直接 FWD、不进 CPU（`docs/plans/M8-dp3b-results.md:223-262`，p188d2）；`arl_learn=1` 能从 trap 帧学习 SA/DA（`docs/plans/M8-dp3b-results.md:104-118`）。所有已验证的静态/学习项 egress vport 都等于 ingress vport（vport2），**跨 vport 转发（真正的多口桥接）尚未实测**。
3. **驱动有现成 ARL 读写/刷新/学习挂点，但缺 4 件关键件**：① 无 `ndo_setup_tc`、无 `ndo_get_port_parent_id`、无 switchdev 回调；② ARL 写路径没有互斥锁（TCAM 有）；③ 学习路径 `learn_workfn` 遇到已存在条目直接 skip，不做 station move 的 vport 更新（`port/xrdp/xrdp_m3_probe_main.c:3942-3953`），且 `g_arl_learn_cache` 永不清除/失效（`:778-784`、`:3788-3812`），老化/删除后会永久 skip 同一 (MAC,VID,vport)；④ `m3sfp0`（vport0）的 RX 在 `xrdp_m3_netdev_rx_one` 开头就被 `xrdp_m3_sfp_rx_demux` 提前 `return`，**绕过了 `xrdp_m3_netdev_arl_hook`**（`port/xrdp/xrdp_m3_netdev.c:422-437`、`port/xrdp/xrdp_m3_sfp_dp.c:787-835`）。
4. **OpenWrt 侧 flowtable 硬件卸载"配置已开、实际空转"**：板端 `/etc/config/firewall` 的 `defaults` 已有 `flow_offloading=1`、`flow_offloading_hw=1`（`port/owrt-test/logs/p190w-initial.txt:78-79`），fw4 2026.11.08 会据此生成 `flowtable ft { ... flags offload; }` 与 `meta l4proto { tcp, udp } flow offload @ft`（`port/owrt-test/logs/board-p187-console1.log:361-367`；`immortalwrt/build_dir/target-aarch64_cortex-a53_musl/firewall4-2026.11.08~3722eadc/root/usr/share/ucode/fw4.uc:532-546,582-631`、`.../root/usr/share/firewall4/templates/ruleset.uc:16-29,140-141`）。内核 `nft_try_hw_offload` 只做 `nft -c` 语法检查，不探测驱动，**所以 fw4 不会报"硬件卸载不可用"**；而驱动没有 `ndo_setup_tc(TC_SETUP_FT)`，内核 `nf_flow_table_offload_setup` 无法把流表下发到硬件，现状等于软件 flow offload。
5. **内核配置**：`NF_TABLES=m`、`NFT_FLOW_OFFLOAD=m`、`NF_FLOW_TABLE=m`、`NF_FLOW_TABLE_INET=m`、`NET_SWITCHDEV=y`、`BRIDGE=y`、`RPS/RFS_ACCEL/XPS=y` 已开；但 `NET_CLS_FLOWER`、`NET_CLS_ACT`、`NET_CLS_U32/BPF`、`NET_EMATCH`、`NET_SCH_INGRESS`、`NET_SCH_MQPRIO` 全部关闭，`BRIDGE_NETFILTER` 关闭，`PREEMPT_NONE=y`（`immortalwrt/build_dir/target-aarch64_cortex-a53_musl/linux-bcm6858_generic/linux-6.18.69/.config:107-114,427,1026-1028,1044-1103,1153-1155,1170-1244`）。这意味着**走 TC flower / ingress 的路子必须改内核配置并重编内核/模块；走 nft flowtable(TC_SETUP_FT) 或驱动自学习不依赖新内核配置**。
6. **推荐最小里程碑（M1）：不碰内核配置的"同桥有线口 L2 ARL 硬件转发 + 驱动自学习"**，限定在 `br-lan` 内 `m3lan1/m3lan4`（验证通过后加入 `m3sfp0`，`m3lan0` 仅在它属于同一 bridge 时启用）。未知 DA、组播/广播、管理流量继续 trap 上 CPU 交给 Linux bridge/fw4；新增一个可运行时开关的 module param，关闭即全量 flush ARL 回到 p201 基线。工作量约 1 个驱动改动批次 + 1 次冷启动板测；不动 fw4、不动 ring、不动内核配置。
7. **M1 的价值边界必须说清**：L2 硬件转发只加速**同一 bridge 内两个有线口之间的已知单播**（如 LAN1↔LAN4、LAN1↔SFP、两个下游主机/NAS 互传），**不加速** ① 到板子本机 IP 的流量（p187 的 nc/iperf 板↔Win 基线就是这一类，仍走 CPU host ring）；② LAN↔WAN 路由/NAT 流量（典型家庭上网路径，仍走 CPU）；③ WiFi↔有线（WiFi 口不是 XRDP vport，仍走 Linux bridge/CPU）；④ 广播/组播（ARP、DHCP、mDNS，仍上 CPU）。如果项目对"硬件加速"的验收目标是 LAN↔WAN NAT 转发，那 M1 不能达标，需要方案 2（见 §3、§4）；但方案 2 的驱动/固件风险与工作量高一个数量级，建议先用 M1 建立 ARL 生命周期、可观测性与回滚能力，再评估 M2。
8. **M2（L3/L4 flow offload）不建议作为首个里程碑**：需要在驱动实现 `ndo_setup_tc(TC_SETUP_FT)` 并把 `flow_cls_offload`（5 元组/连接跟踪/NAT mangle/redirect）翻译成 runner TCAM/flow 项；当前驱动只有 `xrdp_m3_tcam_add_rule`（`port/xrdp/xrdp_m3_probe_main.c:549`）这一条初级 TCAM 写入路径，且未接管路由/NAT/L3 查表/ARP/ND 硬件数据库，属于全新子系统。建议先做 1 个只读"可行性 spike"（确认 runner 硬件/L3 表、TCAM 容量、NAT 重写能力）再决定是否立项。

---

## 2. 驱动与 OpenWrt 现状（含 file:line）

### 2.1 硬件转发数据面技术事实（来自既有文档与代码）

- **ARL（L2 转发表）**：XRDP bridge 模块使用 `HASH_TABLE_ARL`，1024 项，键为 `(MAC, VID)`；`xrdp_m3_arl_read()` 用 `abs_idx = ((base + (rel>>2)) << 2) | (rel & 3)` 读回（`port/xrdp/xrdp_m3_probe_main.c:3199-3251`）。
- **vport 配置**：每个 vport 有 `SA_LOOKUP_EN`、`DA_LOOKUP_EN`、miss action、`BRIDGE_AND_VLAN_LOOKUP_METHOD` 等；`rdd_bridge_ports_init()` 给所有 vport 置 SA/DA lookup on、miss=`TRAP`、lookup_method=0（`port/xrdp/gen-src/rdd/rdd_bridge.c:91-119`）。SFP 口（vport0）另由 `sfp_dp` 单独初始化（`port/xrdp/xrdp_m3_sfp_dp.c:732-779`）。
- **ARL 项语义**（由 `xrdp_m3_arl_ext_build` + DP3b 读回确认，`port/xrdp/xrdp_m3_probe_main.c:3341-3352`）：
  - `ext[0] = vid & 0xff`；`ext[1] = da_action==0 ? (((vid>>8)&0x0f) | 0x80) : (da_action==1 ? 0x01 : 0x00)`；`ext[2] = (vport & 0x3f) | ((sa_action & 3) << 6)`。
  - `da_action`：0=FWD，1=no-fwd（→miss 动作 TRAP），2=DROP。**当前编码只支持单 vport，无多 vport 泛洪位**。
  - DA 命中 `da_fwd=1` 且 SA 命中时硬件直接把帧从该 vport 发出，不进 CPU；SA miss 会以 reason 16/17 trap（`docs/plans/M8-dp3b-results.md:189,194-196,206`）。
- **DP3b 已验证**（`docs/plans/M8-dp3b-results.md:223-262`，p188d2）：静态写 `01:00:5e:7f:ff:fa`（idx372，vport2）+ 主机 SA（idx696，vport2），`valid=2/1024`；if20 注入 SSDP 突发后 `RX# 0`、IRQ 无增长、自动回包正常；结论为"静态 DA 命中后 FWD 到 vport2（不 trap）"。同时 p179c 写入的 `ff:ff..`/`01:00:5e:00:00:00`/`33:33:00:00:00:00` 带有 `da_fwd=1`、`ext=008002`，说明全 1/多播 MAC 的 ARL 项也能以单 vport "精确匹配并转发"的方式工作（未证明泛洪），`arl_mcast_fwd` 默认 0（`port/xrdp/xrdp_m3_probe_main.c:370`）。
- **p188d2 的局限**：所有已验证项 egress vport 都等于 ingress vport（vport2），**跨 vport 转发=0 验证**（`docs/plans/M8-dp3b-results.md:206,262`）。
- **cleanup/refcount**：`track=1` 的项记入 `g_arl_track`（512 项上限），`xrdp_m3_arl_cleanup_tracked()` 在模块退出时删除（`port/xrdp/xrdp_m3_probe_main.c:779,3354-3379,4000-4040`），p179e 验证 cleanup 5 项全成功（`docs/plans/M8-dp3b-results.md:118`）。
- **`sa_flush_all` 隐患**：`xrdp_m3_sa_flush_all_once()` 以**相对索引 i**（0..1023）调用 `drv_hash_rule_remove_index(HASH_TABLE_ARL, (u16)i)`（`port/xrdp/xrdp_m3_probe_main.c:3294-3321`），而同文件 `arl_read` 明确用 `abs_idx=((base+(rel>>2))<<2)|(rel&3)`；二者是否等价取决于 `HASH_TABLE_ARL` base 是否为 0，**未验证，列为未知点**。

### 2.2 驱动硬件挂点盘点表（main.c = `port/xrdp/xrdp_m3_probe_main.c`）

| 能力 | 代码位置 | 现状/默认开关 | 备注 |
|---|---|---|---|
| ARL 读（单索引） | `main.c:3199-3251` `xrdp_m3_arl_read` | 仅 diag/实验使用 | 读 `sa_fwd/da_fwd/vport/sa_act/ext` 等 |
| ARL 写入/修改 | `main.c:3382-3462` `xrdp_m3_arl_write` | 无默认项；由参数/学习触发 | 流程：find→HASH_MISS 则 rule_add+refind→非 miss 则 modify_context；再 get_context 比对读回，失败返回 `-EIO`；**整条路径无 mutex** |
| ARL 删除 | `main.c:3651-3721` `xrdp_m3_arl_parse_del` + cleanup | 参数 `arl_del_mac`（`:372-374`）默认 NULL；退出时 `cleanup_tracked`（`:11816`） | track 仅记录 `track=1` 的项 |
| ARL 静态写参数 | `main.c:349-374,3722-3787` | `arl_add_mac/vid/vport/sa_action/da_action` 均未设置；`arl_add_vport` 默认 2；`arl_add_extra`（CSV，1..16 项）默认 NULL；`arl_del_mac` 默认 NULL | 由 `xrdp_m3_arl_apply_static()` 在 init 时按 del→add_mac→add_extra→mcast 顺序应用（`:4062-4160`） |
| ARL 表诊断 | `main.c:3253-3292` `xrdp_m3_diag_arl` | 仅加载时由 `diag=1`（默认 1，`:199`）触发；**无运行时接口** | 输出 `DIAG ARL geom ... entries=1024`、`DIAG ARL summary valid=n/1024`、`DIAG ARL cfg ... tracked= keep= keep_max=512`、逐项明细 |
| ARL 全表 flush | `main.c:3294-3321` `xrdp_m3_sa_flush_all_once` | 参数 `sa_flush_all`（`:344-345`）默认 0；`sa_flush_ms`（`:338-339`） | 仅做动态实验，risk 见上 |
| 软件学习（trap 帧 → ARL） | `main.c:3811-3886` `xrdp_m3_arl_learn_rx`；`:3888-3998` `xrdp_m3_arl_learn_workfn`；`:3788-3812` 去重 cache | `arl_learn`（`:364-365`）**默认 0** | 只在 `xrdp_m3_netdev_arl_hook()`（`:11155-11159`）中、且 `arl_learn!=0` 时才调用；只解析 `0x8100` 单 tag、vid 否则 0；vport=`info->vport & 0x3f`；pending 队列 16、cache 64、track 512（`:778-784`） |
| 学习缓存/存在项语义 | `main.c:3942-3953` | — | 命中已有 ARL 项直接 skip，不更新 vport（**无 station move**）；cache 永不清除（**老化/删除后永久 skip 风险**） |
| 学习老化/定时刷新 | 无 | — | 无硬件 SA 老化接口，也无软件定时器/超时回收 |
| vport/flow 初始化 | `main.c:4291-4460` `xrdp_m3_init_flow_vport`；rdd_bridge.c:91-119；sfp_dp.c:732-779 | `def_flow=1`、`def_flow_action=2(host)`（`:207-213`）；`vport_*` 覆盖参数默认 -1=沿用默认（lookup on / miss TRAP / method 0，`:466-486`） | `CDLY` 可延迟 init；`bridge_hash=1`（`:284-285`）走 `xrdp_m3_add_vport_bridge_hash`（`:3100-3172`） |
| TCAM（L3/L4 规则） | `main.c:549` `xrdp_m3_tcam_add_rule`；锁 `:605-629`；调用点 `:679,699,726` | `tcam_trap=0`、`tcam_icmp=0`、`tcam_post_lport=1`（`:300-307`） | 仅实验级规则写入，非完整 L3/NAT 流引擎 |
| SFP 数据面（vport0） | `port/xrdp/xrdp_m3_sfp_dp.c:575-580` netdev ops；`:732-779` flow0/vport0 配置；`:787-835` RX demux；`:507` 发送；`:1188` `sfp_dp_init` | `sfp_dp=1 sfp_dp_mask=0xf sfp_rx_path=0 sfp_tx_path=1`（p201 overlay） | RX 在 demux 命中 vport0 后 `return`，**不经过 arl_hook**（`xrdp_m3_netdev.c:435-437`） |
| 调试接口 | `main.c:2788-2811` `xrdp_m3_debugfs_init` | debugfs 目录 `xrdp_m3`：`m9_tx_test`（0200）、`m9_tx_fpm`（0444）；**无 sysfs 属性**（全文件无 `sysfs_emit/DEVICE_ATTR/attribute_group`） | 所有 module_param 均为 0444（只读） |

### 2.3 netdev 能力与 offload/queue（`port/xrdp/xrdp_m3_netdev.c`）

- 每个 lport 一个单队列 netdev：vport1..5 → lport0..4，`m3lan0..m3lan4`（`:6-8,206-212`）；默认 `nd_lport_mask=0x2` 只暴露 lport1，`netdev_mode=1` 才注册 netdev（`:52-69`）。SFP 是独立 netdev `m3sfp0`（`sfp_dp.c`）。
- `xrdp_m3_netdev_ops` 只有 `open/stop/start_xmit/get_stats64/change_mtu/validate_addr`（`:368-374`）：**无 `ndo_setup_tc`、无 `ndo_get_port_parent_id`、无 `ndo_bridge_setlink/dellink`、无 `ndo_set_vf`、无 `ndo_features_check`**。SFP netdev ops 仅 `open/stop/start_xmit/get_stats64`（`sfp_dp.c:575-580`）。
- 队列/特性：`alloc_etherdev_mqs(sizeof, 1, 1)`（`:642`）；`features/hw_features/vlan_features/hw_enc_features/mpls_features` 全部置 0（`:666-671`）→ **无 checksum offload、无 GSO/TSO/SG/UFO、无 VLAN tag offload**；RX 侧 `skb->ip_summed = CHECKSUM_NONE`。
- TX：`xrdp_m3_nd_start_xmit`（`:298-353`）直接调 `xrdp_m3_tx_frame_port(priv->lport, ...)`（`:342`，实现见 `main.c:2117`）。
- RX：`rx_one`（`:422-487`）先 `sfp_rx_demux` 提前返回（`:435`），再 `arl_hook`（`:437`）；`rx_mode=0` 默认=threaded-IRQ kthread + `netif_rx()`，`rx_mode=1`=NAPI + `netif_receive_skb`（`:71-73,164-170,635,716-718`）；`napi_budget` 默认 64（`:75-77`）；`netdev_mode=0` 默认（overlay 置 1）。
- 统计：`get_stats64`（`:233`）仅软件计数；硬件 MIB（vport/BBH_RX/XIF 等）只在加载时 `diag` 打印（p201 日志：`BBH_RX[8]`、`XIF` 等）。
- bridge 相关：没有任何 bridge/switchdev 事件订阅或 `netdev_master_upper_dev_get` 使用（需新增）。

### 2.4 OpenWrt / fw4 / 内核接入面现状

**fw4 版本与硬件 flow offload 行为**

- 板端镜像 fw4 版本 `2026.11.08~3722eadc-r1`（manifest 第 7 行；源码树 `immortalwrt/build_dir/target-aarch64_cortex-a53_musl/firewall4-2026.11.08~3722eadc/`）。
- `fw4.uc:2199-2200` 默认 `flow_offloading=0`、`flow_offloading_hw=0`；`fw4.uc:532-546` `nft_try_hw_offload()` 仅用 `nft -c 'add table ... flowtable ... flags offload'` 探测**语法**；`fw4.uc:582-631` `resolve_offload_devices()` 从 zone 的 `related_physdevs + related_l3devs`（含 ubus network.device 的下层设备）收集卸载设备；若 `flow_offloading_hw=1` 且语法检查失败才告警并回退软件 offload（`... unavailable, falling back to software offloading`）。
- 模板生成：`root/usr/share/firewall4/templates/ruleset.uc:2,16-29` 生成 `flowtable ft { hook ingress priority 0; devices={...}; counter; [flags offload;] }`，`:140-141` 在 forward 链生成 `meta l4proto { tcp, udp } flow offload @ft;`。`root/usr/share/ucode/fw4.uc:458` 注释说明 flowtable 需要 Linux 6.17+。
- 内核侧：`net/netfilter/nf_tables_api.c:9133-9145` 只校验 `flags offload` 位；`nf_flow_table_offload.c:1251-1273` `nf_flow_table_offload_setup()` 在 `nf_flowtable_hw_offload()` 时调用 `ndo_setup_tc(TC_SETUP_FT)`（或 `nf_flow_table_indr_offload_cmd`）；驱动无 `ndo_setup_tc` → 返回不支持，**只有软件 flowtable 生效**（相关内核源码位于 `immortalwrt/build_dir/target-aarch64_cortex-a53_musl/linux-bcm6858_generic/linux-6.18.69/`）。
- **板端实据**：`port/owrt-test/logs/p190w-initial.txt:78-79` 显示 `firewall.@defaults[0].flow_offloading='1'`、`flow_offloading_hw='1'`；`port/owrt-test/logs/board-p187-console1.log:361-367` 显示实际加载了 `flowtable ft { hook ingress priority filter; devices = { "m3lan1", "m3lan4" }; flags offload; counter }`。说明 **`config flowtable` 段并非 fw4 硬件 offload 的必要条件**（`docs/plans/M8-wan-port0-openwrt.md:55-130` 中"无 flowtable 段则选项惰性"的描述与 fw4 2026.11.08 行为不符）。p190_build.py:396-404 反而会硬断言"不得出现 flowtable 段"。
- 注意：`flowtable` 的 devices 来自 fw4 运行时解析，当前只含 `m3lan1/m3lan4`（当时 br-lan 的成员）；后续加入 WAN（`m3lan0`）或 `m3sfp0` 后需用 `nft list flowtable inet fw4` 复核 devices 是否齐全。

**OpenWrt 防火墙/网络配置现状**

- p201 overlay 无 `etc/config/firewall`，沿用基础镜像同名文件：`lan` zone ACCEPT（input/output/forward），`wan` zone input REJECT / output ACCEPT / forward DROP + masq/mtu_fix，flow offload 开关如上（证据见 `docs/plans/M8-wan-port0-openwrt.md:55-130`）。
- p201 网络：`br-lan` 成员 `m3lan0 m3lan1 m3lan4 m3sfp0 wl0 wl1 wl2`，`br-lan` IP `192.168.1.77/24`，br MAC `20:78:52:c9:7d:3c`（`port/owrt-test/logs/p201-bridge-config.txt:21-31`）；p190w 的 WAN 变体 `lan = m3lan1 m3lan4`、`wan = m3lan0` 192.168.77.1/24（`docs/plans/M8-wan-port0-openwrt.md:55-130`）。
- 目前没有 `tc` 包、没有 `kmod-sched-*`/`kmod-cls-*`（manifest 第 23、33 行只有 `kmod-nf-flow`、`kmod-nft-offload`）；`/sbin/tc` 存在性未验证（`tc` 是 busybox 还是 iproute2 需确认，未知点）。

**内核配置（`immortalwrt/build_dir/target-aarch64_cortex-a53_musl/linux-bcm6858_generic/linux-6.18.69/.config`）**

| 配置 | 行号 | 值 | 对方案的意义 |
|---|---|---|---|
| `CONFIG_PREEMPT_NONE` | 109（`PREEMPT_RT/VOLUNTARY/DYNAMIC` 均 off，107-114） | y | 无实时抢占，CPU 忙时管理/控制帧延迟大；线程/队列优化空间受限 |
| `CONFIG_NR_CPUS` | 427 | 4 | 4 核可选 RPS 目标 |
| `CONFIG_NETFILTER` / `CONFIG_NF_TABLES` | 1026 / 1071 | y / m | 基础 |
| `# CONFIG_BRIDGE_NETFILTER` | 1028 | 未开 | 桥接流量本身不经过 inet netfilter（现状）；打开它才能做 bridge netfilter，但会降低性能 |
| `CONFIG_NF_CONNTRACK` | 1044 | m | 已具备 |
| `CONFIG_NFT_FLOW_OFFLOAD` | 1077 | m | nft flow offload 语句可用 |
| `CONFIG_NF_FLOW_TABLE` / `_INET` | 1101 / 1100 | m | 软件 flowtable 已可用（硬件挂钩需驱动） |
| `# CONFIG_NF_FLOW_TABLE_PROCFS` | 1102 | 未开 | 无 procfs 调试 |
| `# CONFIG_NETFILTER_XTABLES` | 1103 | 未开 | 无 xtables，fw4 用 nft |
| `CONFIG_BRIDGE` / `BRIDGE_VLAN_FILTERING` | 1153 / 1155 | y / y | 支持 bridge 与 VLAN filtering（但 `vlan_filtering` 默认 0，需确认用户态不会开启） |
| `CONFIG_NET_SCHED` | 1170 | y | |
| `CONFIG_NET_SCH_MQPRIO` | 1190 | 未开 | 无硬件队列优先级映射 |
| `CONFIG_NET_SCH_FQ_CODEL` | 1195 | y | 软件 AQM |
| `NET_CLS_BASIC/ROUTE4/FW/U32/FLOW/CGROUP/BPF/FLOWER/MATCHALL` | 1211-1219 | 全未开（`# CONFIG_NET_CLS_FLOWER is not set` 1218） | **TC flower 方案不可用，需改内核配置** |
| `# CONFIG_NET_EMATCH` / `# CONFIG_NET_CLS_ACT` | 1220 / 1221 | 未开 | **无 TC action（mirred/gact 等），无 cls 框架**；`NET_SCH_INGRESS` 在 .config 中不存在（同样未启用） |
| `CONFIG_NET_SWITCHDEV` | 1232 | y | **switchdev 框架已编译，方案 1b 无需改内核配置** |
| `CONFIG_RPS` / `RFS_ACCEL` / `XPS` | 1238 / 1239 / 1241 | y | CPU 侧软件优化可用（但单队列限制收益） |
| `CONFIG_NET_RX_BUSY_POLL` | 1244 | y | 可选低延迟读 |

（`NET_TC_SKB_EXT` 在上述 `.config` 中不存在；`CONFIG_SWITCHDEV` 独立符号未列，相关能力随 `NET_SWITCHDEV=y`。）

**既有性能/基线（用于判据对照）**

- p187 LAN1(5G) 基线（2 次冷启动；见 `docs/plans/M8-WRAPUP.md:5`）：板端 `br-lan` 192.168.1.77；nc 吞吐 board→Win **324.1 Mbps**（板端计数 283.6 Mbps，CPU 45.5%），Win→board **649.1 Mbps**（板端计数 586.1 Mbps，CPU 52.6%）；60s 长测 board→Win 320.8/313.8、Win→board 251.8/258.5 Mbps（Win 侧 USB 5G 掉链）。`rmmod/insmod` 不可重载，改参数需冷启动。
- p201 SFP/桥接（`docs/plans/M8-sfp-sfp3-p201-results.md:1-60`）：SFP+ AE10 正常（6/6 AE 通道、CWLOCK=1）；`m3sfp0` 加入 `br-lan`；if27 500 UDP 包后 `m3sfp0 rx 4→617 (+613)`、`BBH_RX[8] inpkt 613`、`rx_dropped=0`（严格 1:1）；ping 5/5 <1ms；SFP 光口收发双向均 OK（Win→板端需临时 nft accept，测试后已删除）。
- p201 桥接配置、温度日志：`port/owrt-test/logs/p201-bridge-config.txt:21-31`；`p201-bridge-config.txt` 未记录 `bridge vlan_filtering`/`isolated` 状态，需板上确认（未知点）。

### 2.5 差距（Gap）小结

| 需求 | 现状 | 缺口 |
|---|---|---|
| L2 硬件转发 | ARL 写/读/学习已有骨架；默认全 trap；无跨 vport 实证 | 学习/老化/迁移/cache 失效/互斥锁；同桥成员判定；vport→bridge 隔离；SFP hook；运行时观测 |
| Linux bridge FDB ↔ 硬件同步 | 无任何 switchdev/notifier 接入 | 需驱动实现 switchdev（方案 1b）或选择驱动自学习（方案 1a，推荐先做） |
| TC flower offload | 无 `ndo_setup_tc`；内核无 cls/act/sch_ingress | 内核配置 + 驱动解析 flower 规则（方案 1c，工作量大） |
| nft flowtable 硬件 offload | fw4 已生成 `flags offload`；无 `ndo_setup_tc(TC_SETUP_FT)` | 驱动实现 TC_SETUP_FT + runner L3/NAT/TCAM 流引擎（方案 2，大） |
| CPU 侧优化 | rx_mode=0/1、napi_budget、RPS/RFS/XPS 可调；PREEMPT_NONE；单队列 | 只能缓解 CPU 分布/延迟，不能突破单 host ring 与单核协议栈上限；p194 实验（recycle_rings/ring34）已放弃，不建议重启 |

---

## 3. 候选方案对比

> 所有方案共同的**管理面兜底**：vport miss=TRAP、`def_flow_action=2(host)` 保持不动，ARP/ICMP/SSH/DHCP/未知 DA/组播/广播继续走 CPU 上 Linux bridge/fw4。

### 方案 1a（推荐 M1）：驱动自学习 L2 ARL 硬件转发

- **做法**：驱动在 RX trap 路径（`arl_hook`）对所有 XRDP 口（含 SFP）学习 SA；对同一 Linux bridge（`netdev_master_upper_dev_get` 相同）内的 XRDP 口，把 `(MAC,VID=0)` 以 `(vport=ingress vport, da_action=FWD, sa_action=0)` 写入 ARL；硬件对已知 SA+DA 做线速转发；未知 DA/组播/广播仍 trap 给 Linux bridge 泛洪。学习项按时间老化；station move（同 MAC 出现在新 vport）改写 ARL vport；关闭开关即删除全部硬件项。
- **改动范围**：仅 `port/xrdp/xrdp_m3_probe_main.c` + `xrdp_m3_netdev.c` + `xrdp_m3_sfp_dp.c`（少量）；不动内核配置、不动 fw4、不动 ring。
- **工作量**：中（约 200–400 行净增，1–2 个驱动迭代 + 1 次板测冷启动）。
- **风险**：中低。主要风险在驱动并发/缓存失效/老化（可控）与"L2 旁路 Linux bridge 语义"（需限定同桥有线口、尊重 `isolated`，见 §5）。不依赖 switchdev/TC/内核模块。
- **判据**：同一 bridge 内两个有线口 iperf3/nc 打流时，**ingress 口 `rx_packets` 增量≈0、`/proc/interrupts` xrdp IRQ 不增长、`tcpdump` 看不到数据帧**，同时吞吐显著高于 p201 基线且管理口可达；关闭开关后恢复上 CPU。

### 方案 1b：switchdev / bridge FDB offload

- **做法**：驱动实现 `ndo_get_port_parent_id`（同 switch id）、注册 switchdev notifier（atomic/blocking nb），在 bridge port join 时调 `switchdev_bridge_port_offload(brport_dev, dev, ctx, nb, nb, tx_fwd_offload=false, extack)`，接收 `SWITCHDEV_FDB_ADD_TO_DEVICE/DEL_TO_DEVICE` 编程 ARL；bridge 的 FDB 成为唯一真相，支持 `bridge fdb show` 查看 offloaded 项；内核 `NET_SWITCHDEV=y` 且 bridge 已编译（`br_switchdev.c` 存在），**无需改内核配置**。
- **改动范围**：驱动新增 switchdev 子模块（约 300–600 行），需把 bridge 的 FDB 事件（含 `BR_FDB_LOCAL`、`added_by_user`、VLAN、`locked`、`ext_learn` 语义）映射到 ARL；硬件学习事件（若有）回注 bridge 需 `SWITCHDEV_FDB_ADD_TO_BRIDGE`（当前驱动软件学习不产生异步 FDB 事件，需额外设计）。
- **工作量**：中高（比 1a 多 2–3 倍；需处理 FDB replay、删除竞态、`offload_count` 引用、port unoffload 时批量删 ARL、brport flags 变化）。
- **风险**：中高；语义面比 1a 大（bridge 会对 offload 端口有假设，如 `tx_fwd_offload`、硬件转发时 bridge 收不到包导致 STP/学习/端口状态同步问题）。
- **何时选**：需要 `bridge fdb show` 可观测、或要与 Linux bridge 的 VLAN filtering / MDB offload 完整对齐时；可作为 M2 或在 1a 稳定后的增强。
- **判据**：同 1a，外加 `bridge fdb show br br-lan` 能看到 offloaded 标记、`bridge fdb add/del` 与硬件 ARL 项同步、端口 down/unoffload 后 ARL 项自动删除。

### 方案 1c：TC flower ingress（`tc filter ... flower skip_sw`）

- **现状阻碍**：内核 `NET_SCH_INGRESS`、`NET_CLS_FLOWER`、`NET_CLS_ACT`、`NET_EMATCH` 全部未启用（`.config:1211-1221`），需改内核配置并重编内核/模块；还需 `tc` 用户态及 per-port 的 bridge FDB→tc 同步脚本。
- **工作量**：高（内核配置+编译+驱动实现 `ndo_setup_tc(TC_SETUP_CLSFLOWER)` 解析 flower match/action + 用户态同步）。
- **风险**：高；且仍无硬件泛洪动作（`flow_action` redirect 单目标可用，广播/组播仍需软件）。
- **结论**：**不推荐**。多改一层内核与用户态仅换来与 1a 相近的 L2 转发能力，且把运维复杂度引入到 fw4 之外。

### 方案 2：L3/L4 flow offload（nft flowtable → TC_SETUP_FT → runner）

- **做法**：驱动实现 `ndo_setup_tc(TC_SETUP_FT)`，接 `nf_flow_table_offload_setup()` 下发的 `flow_cls_offload`（匹配：iif/ethertype/IP/端口/连接跟踪状态；动作：redirect、mangle(NAT)、csum 等），翻译为 runner/TCAM 硬件流表项；fw4 侧**已就绪**（`flow_offloading=1/flow_offloading_hw=1` + `flowtable ft flags offload` 已在板端生效，无需用户态改动，只需确保 flowtable devices 包含 LAN/WAN 设备）。
- **驱动真实缺口**：① 无任何 `ndo_setup_tc`/flow_cls 解析；② 无 runner 路由/NAT/ARP/ND 硬件数据库接管；③ `xrdp_m3_tcam_add_rule`（`main.c:549`）只是单条实验路径，TCAM 容量/键/动作是否足以承载 5 元组+NAT 重写未知；④ 需要硬件校验和/分片/连接跟踪表老化与协同；⑤ 硬件 L3 转发与 Linux conntrack/fw4 同步（首包 CPU 建流、卸载、老化）。
- **工作量**：高（数个迭代到数周；需要 BCM runner/XRDP L3 数据面文档与逆向）。
- **风险**：高（涉及 WAN/NAT 正确性、TCP/UDP 校验和、分片、aging 竞态、LAN↔WAN 安全旁路 fw4 的语义问题更严重：硬件 NAT 转发会绕开 fw4 的 forward 链规则）。
- **判据**（若立项）：LAN 主机↔WAN 主机 iperf3/NAT 测试中，WAN 口 `rx_packets` 与板端 CPU 占用稳定在极低值、conntrack 项标记 `offload`/`hw_offload`、`nft list flowtable` 计数增长；`LAN→WAN` 端口扫描/新流仍经 CPU 正常建连和丢弃。

### 方案 3：混合/分阶段（先 L2 后 L3）

- 即按 **M1（1a）→ 可选 1b → M2（2）** 推进；M1 建成的 ARL 项管理、vport/bridge 映射、老化/互斥、可观测性（ARL/trap 计数）可直接复用于 M2 的 L2 重写与调试，且 M1 的回滚开关可独立关闭硬件加速、保留软件基线。**推荐方案 = 方案 3 的第一阶段（即 1a）作为最小里程碑**；M2 需先做独立可行性 spike（见 §6）。

### 对比表

| 维度 | 1a 驱动自学习 L2（推荐 M1） | 1b switchdev L2 | 1c TC flower | 2 nft flowtable L3/L4 |
|---|---|---|---|---|
| 内核配置改动 | 无 | 无（NET_SWITCHDEV=y） | 需开 SCH_INGRESS/CLS_FLOWER/CLS_ACT/EMATCH 等 | 无（NF_FLOW_TABLE/NFT_FLOW_OFFLOAD 已 m） |
| fw4/用户态改动 | 无（或仅测试脚本） | 无 | 需 tc + FDB 同步脚本 | 无（fw4 已生成 flowtable；需复核 devices） |
| 驱动净增 | ~200–400 行 | ~300–600 行 | 高 + 内核配置 | 很高（新子系统） |
| 加速对象 | 同桥有线口间已知单播 | 同左 | 同左 | LAN↔WAN 路由/NAT、本机转发 |
| 广播/组播/未知 DA | 仍 CPU（安全兜底） | 同左 | 同左 | 首包 CPU |
| 管理流量上 CPU | 保留（ARP/ICMP/SSH/DHCP） | 保留 | 保留 | 保留（首包/未命中） |
| 安全旁路面 | 仅 L2 同桥（fw4 本来不滤桥内；需尊重 isolated，不跨到 WAN） | 同左 | 同左 | 大：绕 fw4 forward/NAT 规则 |
| 主要风险 | 驱动并发/缓存/老化、bridge 语义 | 同左 + switchdev 语义 | 改动面大、收益重叠 | NAT/分片/校验和/TCAM 能力未知 |
| 工作量/风险等级 | 中 / 中低 | 中高 / 中高 | 高 / 高 | 高（周级+） / 高 |

---

## 4. 推荐最小里程碑（M1：1a 驱动自学习 L2 硬件转发）

### 4.1 目标与边界

- **目标**：在 `br-lan` 内、仅针对 `m3lan1`/`m3lan4`（并尽快扩到 `m3sfp0`）的已学习单播流量，让硬件 ARL 直接 FWD，包不进 CPU host ring；同时 ARP/ICMP/SSH/DHCP、未知 DA、广播/组播、WiFi、WAN/L3 流量保持上 CPU。
- **非目标**：LAN↔WAN 路由/NAT 加速（方案 2）；广播/组播硬件泛洪；VLAN-aware bridge；switchdev 完整语义；`br-lan` 成员变更自动热切换；checksum/GSO 等 netdev offload。
- **命名（建议）**：新 module param `hw_l2_switch`（0/1，默认 0），并设为 **0644 可写**（`module_param(hw_l2_switch, int, 0644)`，与 `arl_learn` 的 0444 不同，便于免冷启动回滚/验证；若团队要求参数全 0444，则需用 debugfs 控制文件，见 4.2-8）。新增 `arl_learn_port_mask`（或复用现有 `nd_lport_mask` 语义）控制允许学习的 lport。

### 4.2 驱动改动点（逐项，均以现有函数/行号为挂点）

1. **同桥成员判定与启用条件（新函数，建议放 `xrdp_m3_netdev.c`）**
   - 获取每个 XRDP netdev 的 `netdev_master_upper_dev_get(dev)`（需持 `netdev_master_upper_dev_get_rcu` 或 `rtnl_lock` 保护），仅当两个口 `upper` 相同且非空（属于同一 Linux bridge）时，才允许把 A 口学到的 SA 安装为指向 A 的 ARL 转发项；同时检查口在 `br-lan` 的 `isolated`/`brport` 标志（`netif_is_bridge_port` + `br_port_get_rtnl`/`br_port_flag_is_set(BR_ISOLATED)`），被隔离的端口不参与硬件转发。
   - `m3sfp0` 也要纳入 member 判定（它由 `sfp_dp.c` 注册）。
   - 只做 L2：不要给非 bridge 成员（WAN 口的 `m3lan0`、未入桥口）安装或接受转发项；`m3lan0` 若不在 bridge 中，其学到的 MAC 不写入指向其他口的 ARL 项。
2. **打开发送给 CPU 的 trap 帧学习路径（除 SFP 外）**
   - 保持 `xrdp_m3_netdev_rx_one` 中 `xrdp_m3_netdev_arl_hook(info)`（`xrdp_m3_netdev.c:437`）在 `hw_l2_switch` 有效时驱动学习；不要用现有 `arl_learn`（0444，默认 0）作为唯一开关——新增 `hw_l2_switch` 并让 `xrdp_m3_netdev_arl_hook`（`main.c:11155-11159`）在 `hw_l2_switch` 或 `arl_learn` 任一开启时工作。
   - 或把 hook 内部条件改为 `(arl_learn || hw_l2_switch) && info`，同时保留原实验开关行为不变。
3. **补 SFP（vport0）学习挂点**
   - `xrdp_m3_sfp_rx_demux`（`xrdp_m3_sfp_dp.c:787-835`）命中 vport0 后直接 `return true`，导致 `arl_hook` 永不执行（`xrdp_m3_netdev.c:435-437`）。需在 demux 交付 vport0 帧的路径里显式调用学习（或在 `xrdp_m3_netdev_rx_one` 中把 `arl_hook` 移到 demux 之前的公共路径——但需确认 vport0 的 `info->vport` 与 vlan 字段也可用）。**先验证 vport0 的 ARL 查表确实开启且能以 `(MAC,0)` 查找**（`sfp_dp.c:732-779` 只写了 vport0 lookup 配置，需读回核对与 `rdd_bridge.c:91-119` 的一致性，见 §6）。
   - `vport0` 项的 `arl_ext_build` 编码（`vport&0x3f=0`）未被 DP3b 实证，M1 中 SFP 部分应作为独立子项后置启用，先验证 LAN 口互转后再加。
4. **修复 `learn_workfn` 的"已存在即 skip"（station move）**
   - 现状（`main.c:3942-3953`）：`find` 命中已有项直接 `continue` + `cache_add`，不更新 vport。需改为：若命中项属于本驱动 track 的学习项且其 vport ≠ 新 ingress vport（或 da 动作非 FWD），调用 `xrdp_m3_arl_write(mac, vid, new_vport, 0, 0, true, ...)` 走 modify_context 更新 vport；若命中项不是本驱动所管/非学习项（如静态项），保留 skip 并计数。
   - modify 前需读回当前项确认是否本驱动条目，避免误改静态/其他用途项。
5. **修复 `g_arl_learn_cache` 失效语义**
   - 现状（`main.c:778-784,3788-3812`）：cache 以 `(mac,vid,vport)` 去重、上限 64、**永不清除**；`learn_workfn` 中 skip 时会写入 cache，之后同一 key 的 trap 帧被 `learn_rx` 直接过滤（不会重新入队）。一旦 ARL 项被老化/删除/`sa_flush`，该 MAC 将**永久无法重新学习**。
   - 改动：① cache 命中只抑制短时间重复入队（加时间戳，或在 `xrdp_m3_arl_write` 删除/失败/老化删除时按 `(mac,vid)` 清除所有匹配 cache 项）；② 任何删除路径（学习老化、显式删除、flush、station move 的旧项）都调用 cache 失效函数；③ 加锁保护（见 6）。
6. **ARL 操作互斥与并发安全**
   - 现状：`xrdp_m3_tcam_add_rule` 有 `xrdp_m3_tcam_lock`（`main.c:605-629`），但 `xrdp_m3_arl_write`/`cleanup_tracked`/`sa_flush_all_once`/`learn_workfn`/`arl_parse_*` 均无锁；`g_arl_track` 有 spinlock（`:3354-3379`），而学习 cache 在工作队列写、RX 上下文读，存在竞态。`arl_hook` 运行在 RX 交付路径，不能持有可睡眠锁。
   - 改动：新增一把 `mutex` 序列化所有 ARL 设备操作（`arl_write`、删除、flush、老化扫描、static apply、工作队列的 learn/add/modify），`learn_rx` 只做无锁的待学队列入队（可保留现有 pending 环 + 自旋锁/无锁）。若在 RX 软中断上下文直接调用 `arl_hook`，其只入队不触碰硬件；所有硬件访问在 `learn_workfn`（可睡眠）里持锁执行。`cleanup_tracked` 退出路径同样持锁。
7. **老化与删除（学习项生命周期）**
   - 现状无任何老化：静态项留在表里直到 flush/卸载；学习项只增不减（512 track + 1024 表）。M1 必须加：给每个学习项记录 `last_seen/last_trap`（工作队列在 trap 学习时刷新），起一个 delayed work（如 1s 粒度，超时默认 `hw_l2_aging=300s`，参数化），扫描并删除超时项 + 清 cache。
   - 注意：**纯硬件转发的流不会再 trap 上 CPU**，因此无法靠 trap 刷新 `last_seen`；超时时间到后删除，下一帧重新 trap 学习（对长连接会产生每 300s 一次的单包 CPU 抖动，可接受；或后续确认硬件是否有 SA 老化/事件）。不要在没有依据前假定硬件会自动老化/学习（DP3b 只证明了软件写入项保持有效）。
   - 删除路径要复用 `drv_hash_rule_remove_index`（注意相对/绝对索引问题，见 §6）；删除后校验 `valid` 计数下降。
8. **运行时观测接口（验收必需，建议随 M1 一起加）**
   - 现状仅有加载时 `diag=1` 的输出与一个 tx 测试 debugfs（`main.c:2788-2811`）；运行期读不到 ARL 表或 trap reason 计数，无法验收"包没进 CPU"。
   - 改动（推荐）：在 `xrdp_m3_debugfs_init`（`main.c:2788`）增加 `hw_l2_stats`（0444，读取：ARL 有效项数、学习项数、add/modify/del 计数、skip/move 计数、cache 失效计数），或至少让新增参数/调试文件能打印当前配置与统计；若可访问，再增加按 reason 的 trap 计数读回（如 `BBH_RX`/reason 寄存器）。同时可复用 `xrdp_m3_diag_arl()` 的输出格式做一次运行期 dump（只读、持 ARL 锁）。
   - 若不愿新增 debugfs：把 `hw_l2_switch` 设为 0644 并用 dmesg 统计（`pr_info` 限流）也能做初步验收，但 proof 强度较弱（见 §5）。
9. **不修改项（明确保留基线）**
   - `def_flow=1/def_flow_action=2`（`main.c:207-213`）不动；vport SA/DA lookup on、miss=TRAP（`rdd_bridge.c:91-119`、`main.c:466-486`）不动；`xrdp_m3_init_flow_vport`（`:4291`）不动；`bridge_hash` 不动；`mtu_size`/ring 参数（`recycle_rings`/`ring34`）不动；`netdev ops` 不新增 `ndo_setup_tc`（M1 不需要）。
   - 只写 ARL 表（`HASH_TABLE_ARL`）；**不要改动任何 vport cfg 或 flow（def_flow）配置**，这样即使 ARL 项全部删除，系统也自动回到"全 trap 上 CPU"的原始行为（最安全的回滚面）。
   - 不触碰 `m3lan0` 作为 WAN 的场景（若其不在 bridge）。
10. **参数与开关汇总（M1 建议新增）**
    - `hw_l2_switch`（默认 0，0644，写入 1 启动学习/转发、写入 0 停止学习并删除所有本驱动学习项与 cache，读回 0）。
    - `hw_l2_aging`（默认 300 秒，可调）。
    - `hw_l2_ports`（可选 bitmask，默认 0x3→lport1/lport4 或按需；SFP 用单独位，验证后再开）。
    - 保留原 `arl_learn` 等实验参数原语义（避免破坏既有脚本/DP3b 复现）。

### 4.3 OpenWrt / 用户态改动

- **fw4：无改动**（L2 硬件转发与 nft flowtable 无关；保持 `flow_offloading=1/flow_offloading_hw=1` 不变，软件 flow offload 仍在）。
- **网络配置**：测试时保持 `m3lan1`/`m3lan4`（及可选 `m3sfp0`）在同一 `br-lan`（p201 现状即如此；p190w WAN 变体 lan=`m3lan1 m3lan4` 也可测）。
- **overlay**：在 `port/owrt-test/p201_overlay/etc/modules.d/60-xrdp-m3`（或新建测试 overlay/参数）追加 `hw_l2_switch=1`（若采用 0644 参数，则无需改 overlay，开机后 `echo 1 > /sys/module/xrdp_m3_probe/parameters/hw_l2_switch`，但注意 p201 是 CFE/TFTP 冷启动、无法 rmmod/insmod——参数改为可写后即可免重启切换，仅初始值需冷启动）。
- **测试工具**：板上 `tc`/`iperf3` 不一定存在（manifest 未见 tc/iperf3 包，未知点）；可用 `nc`（p187 基线即用 nc）+ `tcpdump`/`ip -s link`/`/proc/interrupts`。若缺 `tcpdump`，用 `ip -s link` 与 `ethtool`/`/sys` 计数验证。
- **回滚**：`echo 0 > .../hw_l2_switch`（立即删学习项、停止学习；客流回到 CPU trap，bridge 不受影响）；若驱动异常，冷启动不带 `hw_l2_switch=1`（p201 基线镜像/参数即回滚）。由于不改 flow/vport，无半配置残留。

### 4.4 实施前置验证（M1 开工前必须在板上确认的 3 件事）

1. **跨 vport 硬件转发**：写两条 ARL 项（lan1 主机 MAC → vport2；lan4 主机 MAC → vport5 或按实际 lport 映射），从 lan1 发往 lan4 的已知 DA 帧，确认 `rx_packets`/IRQ 不增且对端收到（DP3b 尚未验证跨 vport，`docs/plans/M8-dp3b-results.md:206,262`）。
2. **vport0/SFP 的 lookup 状态与 ARL 编码**：读回 vport0 cfg 确认 SA/DA lookup 开启、miss=TRAP；写一条 vport0 的 ARL 项验证 lookup 命中（vport0&0x3f=0 编码）。
3. **`drv_hash_rule_remove_index` 的相对/绝对索引语义**：用 `arl_add_extra` 写一项后调用 flush/删除，确认删除的是目标项且 `valid` 归零（排查 `sa_flush_all_once` 的 `(u16)i` 是否与 `arl_read` 的 `abs_idx` 等价）。

---

## 5. 判据设计（如何证明"包不进 CPU"且管理可用）

### 5.1 核心证明（硬件转发旁路 CPU）

测试拓扑：Win/主机A 接 `m3lan1`（192.168.1.x），主机B 接 `m3lan4`（或 `m3sfp0`），板子 `br-lan` 192.168.1.77。先 `ping` 互通触发学习，再打流（iperf3 若板端无包则用两台主机间 iperf3/nc；如只有一台 Win，可用 Win 侧两个网卡/命名空间或 LAN1↔SFP 各接一台主机）。

| 指标 | 采集方式 | 硬件转发通过条件 | 说明/兜底 |
|---|---|---|---|
| ingress/egress netdev RX/TX | 板上 `ip -s link show m3lan1`、`m3lan4`（或 `m3sfp0`）前后对比 | 打流期间各 XRDP 口 `rx_packets` 增量≈0（仅 ARP/ICMP 等控制帧），`tx_packets` 亦不应随数据流增长（硬件 FWD 不经过 netdev 计数） | 任何 trap 帧都会经驱动 RX 路径计入对应 netdev（`xrdp_m3_netdev.c:452-487`），故这是最直接的旁路判据 |
| 中断 | 板上 `cat /proc/interrupts` 中 xrdp 相关 IRQ（p201 见 IRQ39；p188d2 IRQ39=251） | 打流前后增量≈0（控制帧允许少量） | 结合 netdev 计数双保险 |
| CPU | 板上 `top`/`/proc/stat`，与 p187 基线 CPU 45.5%/52.6% 对比 | 打流期间 board 侧 CPU 显著低于基线（目标 <10–15%，且不随吞吐线性上升） | CPU 还可以被管理/shell 占用，需同时看 netdev/IRQ |
| 抓包 | 板上 `tcpdump -i m3lan1`（若可用）或在板子做镜像/看驱动 dmesg；收端主机 `tcpdump` | 板子抓包只见 ARP/ICMP/未知 DA，不见数据帧；收端主机完整收到数据流 | 证明数据确实经过板子且没被上送 |
| 吞吐 | 两主机间 iperf3/nc 对比 p187 基线（board↔Win 324/649 Mbps） | 目标：≥1 Gbps 线速（被测链路 1G 时）或显著高于 p187 基线（≥2×）；无丢包、无重传异常增长 | 需区分板↔主机（不加速，作对照）与主机A↔主机B（加速） |
| ARL 统计 | 运行期 debugfs `hw_l2_stats`（新增）或 `dmesg` 统计；加载时 `diag=1` 的 `DIAG ARL summary valid=n/1024` | 打流前 `valid≥2`（A、B 各一项，包含 LAN 口）；学习/修改/删除计数增长；`tracked` 在 `skip`/`move` 后行为正确 | 作为"硬件表确实被编程"的直接证据 |
| vport MIB/BBH_RX | 若运行时能读（新增 debugfs 或实验读回）；否则仅加载时 diag | egress vport 的硬件 TX/BBH 计数随吞吐增长，而 CPU 入队计数不增长（p201 的 `BBH_RX[8] inpkt` 即 CPU 侧入队计数） | 需先确认可读接口（未知点） |

### 5.2 管理/兜底路径判据（必须同时通过）

- 板上 `ping 192.168.1.77`、`ssh root@192.168.1.77`、DHCP（客户端从板子获取地址）、`arp`/`ip neigh` 正常；ping 延迟与基线一致（无因硬件学习丢失控制帧）。
- 未知 DA：主机 A 首次 ping 一个未通信过的板内/同网段 IP（或新主机 B 首次接入），首包应 trap→Linux bridge 泛洪→对端应答→后续走硬件；`tcpdump`/`dmesg` 应见学习日志（前 8 条/每 64 条，`main.c:3955-3995` 日志节奏）。
- station move：把主机 A 从 `m3lan1` 换到 `m3lan4`（或改动 MAC 所在端口），ping 应在理论老化时间内恢复，或由 trap 帧触发 move 立即改写（取决于实现：SA 出现在新 vport 时新帧原本会 trap 还是被旧项硬件转发？若被旧项转发到旧口则不会 trap，必须等老化——这是设计选择，见 §6）；判据：恢复后 `hw_l2_stats` 的 move/aging 计数体现，且 A 正常通信。
- 回滚：`echo 0 > hw_l2_switch` 后打流，`rx_packets` 立即恢复增长（回到 CPU 路径），吞吐回落到基线水平；`echo 1` 后重新进入硬件路径。
- 负例：端口 `isolated`（`bridge link set dev m3lanX isolated on`）、VLAN-tagged 流量、WiFi↔有线流量不走硬件（应仍由 CPU 处理且功能正常）。

### 5.3 与 p201 基线对比方法

- p187 基线数字（`docs/plans/M8-WRAPUP.md:5`）：board↔Win nc 324.1/649.1 Mbps（CPU 45.5%/52.6%）；p201 SFP rx 严格 1:1（`m3sfp0` 613 包、`BBH_RX[8]` 613、`rx_dropped=0`，`docs/plans/M8-sfp-sfp3-p201-results.md:1-60`）。
- 测试脚本应同时记录：`/proc/interrupts` 快照、各 `m3lanX` 的 `rx_packets/tx_packets/rx_bytes/tx_bytes`、`top` 采样、`iperf3/nc` 两端速率、`dmesg` 中 `arl_learn`/`DIAG ARL` 行、`nft list flowtable inet fw4`（确保软件 flowtable 未干扰判断，也记录其计数变化）。
- 预期：同一台板子上，**板↔主机**（到本机 IP）吞吐仍约 324/649 Mbps（不走 L2 硬件），**主机A↔主机B**（跨 `m3lan1`/`m3lan4`）吞吐应显著提升且 rx/IRQ 不变；对照说明加速生效范围。

---

## 6. 未知点与风险

### 6.1 必须先在板上确认的未知（影响 M1 可行性）

1. **跨 vport ARL 转发的真实行为未实测**（DP3b 所有项 egress vport=ingress vport，`docs/plans/M8-dp3b-results.md:206,262`）：写 DA→vport5（lan4）后从 vport2（lan1）进入是否真的 FWD 到 vport5 且不进 CPU？是否存在 egress isolation/port matrix 限制？需 `diag` 读回 + 对端收包确认。
2. **ARL 表的行为细节**：同一 MAC 多 VID、表满/冲突时 `rule_add` 失败后的回退（会否 trap？）；hash 桶冲突/桶内覆盖；硬件的 `cfg`/`keep`/`age` 字段是否会自动老化（`ard` 表项是否带 age 位，驱动是否读取）；SA/DA lookup 结果与 `da_fwd` 的优先级（DP3b 证明 SA miss 仍 trap）。
3. **多 vport 泛洪能力**：`xrdp_m3_arl_ext_build` 只编码单 vport；`ACTION_MULTICAST→rdpa_forward_action_flood` 在 `da_action` 编码中的对应位（`ext[1]` 的 bit0/bit1）未在 DP3b 验证；若硬件支持一条目泛洪到多 vport，未来可加速广播/组播（M1 不依赖）。
4. **`sa_flush_all_once` 的相对/绝对索引**（`main.c:3294-3321` vs `:3199-3251`）与 `xrdp_m3_arl_write` 删除路径的正确性；删除不存在项时的 rc/幂等性。
5. **vport0（SFP）的 lookup 配置与 ARL 编码**：`sfp_dp.c:732-779` 对 vport0 的设置是否包含 SA/DA lookup 与 miss 动作，与 `rdd_bridge_ports_init` 的差异；写 vport0 项能否命中；SFP RX 路径能否在不破坏现有 demux（p201 严格 1:1 计数回归）前提下加入 arl_hook。
6. **运行时硬件计数/表读取接口**：目前只有加载时 `diag` 与 debugfs tx 测试（`main.c:2788-2811`）；DP3b 的 reason 16/17 计数是如何在运行中读取的（脚本/寄存器路径）需确认并复用，否则验收只能依赖 netdev rx_packets/IRQ 间接证据。`BBH_RX`/`XIF` 运行时读回是否安全（读-清/副作用）待确认。
7. **`rmmod/insmod` 不可重载**（`docs/plans/M8-WRAPUP.md:5`）：任何参数变化需 TFTP 冷启动（p201 冷启动 ~31s 到 prompt）或改为 0644 可写参数；驱动调试节奏受此制约。
8. **`tc`、`iperf3`、`tcpdump` 是否在板端镜像中**：manifest 只确认了 `kmod-nf-flow`、`kmod-nft-offload` 等，未见 tc/iperf3 包；可能需要 Win 侧工具或临时 overlay 包。

### 6.2 设计/安全风险与缓解

- **并发/锁**：ARL 无互斥（TCAM 有 mutex，`main.c:605-629`）；学习 cache 无锁、RX 上下文与 workfn 共享；多口同时 trap/老化/手动 flush 会竞争。缓解：单 mutex 覆盖所有 ARL 设备操作 + RX 只入队；track 表已有 spinlock 可复用。
- **学习 cache 失效缺失**：删除/老化后同 `(mac,vid,vport)` 永远 skip（`main.c:3788-3812,3942-3953`），必须在所有删除路径清理 cache；否则表现为"老化一次后再也学不回来"。
- **station move 缺实现**：`learn_workfn` 命中即 skip（`main.c:3942-3953`）；若主机换口，旧 ARL 项把帧继续送到旧口直到老化（流量黑洞/误投递）。缓解：SA 来自新 vport 时（需确保该帧能 trap——若旧项 `da_fwd=1` 且 SA 已知，从新口进的帧因 DA 命中旧项会直接硬件转发到旧口而不 trap，**驱动根本看不到 move**，直到老化；所以 move 只能依赖 aging 兜底，或周期性双向探测），M1 需把老化超时设得合理（如 300s）并在判据中接受此延迟。
- **超时/黑洞期**：主机下线后 ARL 项保留到老化，期间发往该 MAC 的帧被硬件转发到空口而丢弃（不会 trap，不会重定向到 CPU）；Linux bridge FDB 也有 aging（默认 300s），同类现象但丢弃前 bridge 会泛洪一旦 FDB 老化；ARL 的 `da_fwd` 项不会泛洪，故需将 `hw_l2_aging` ≤ bridge 老化，确保最终恢复。对短连接/单包类业务影响小。
- **L2 绕过 Linux bridge/netfilter/监控**：硬件 FWD 的帧不经过 bridge 的 netfilter、不产生 `bridge fdb` 学习事件、不被端口镜像/`tc` ingress 看到；对依赖端口隔离（`isolated`）、`bridge vlan_filtering`、STP、主机侧抓包/计费/家长控制的场景需限制硬件转发范围（M1：仅同桥、未隔离、非 VLAN、有线口）；`BRIDGE_NETFILTER` 关闭意味着现状桥内流量也不进 inet netfilter，所以这不是新增的 fw4 绕过面（fw4 主要管 lan↔wan 路由/NAT，M1 不涉及），但**一旦未来把硬件转发扩到跨 zone/跨 VLAN，就会实质绕开 fw4**。
- **VLAN**：`learn_rx` 只识别 0x8100 单 tag，否则 vid=0（`main.c:3811-3886` 附近）；ARL 以 `(MAC,VID)` 为键。若 bridge 开 `vlan_filtering=1` 或端口有 PVID/trunk，按 vid=0 编程会跨 VLAN 泄漏。M1 必须显式拒绝带 VLAN tag 的帧学习（已含 0x8100/0x88a8 的帧不学），并仅对 untagged 端口启用。`CONFIG_BRIDGE_VLAN_FILTERING=y` 已在（.config:1155），需确认用户态是否启用。
- **广播/组播/未知 DA 仍上 CPU**：ARP 风暴、DHCP、mDNS、SSDP 在 M1 下仍经 CPU，且 ARP 请求本身会触发学习；对高广播负载环境加速有限。若需 BUM 加速，需方案 1b/2 或硬件泛洪（未知，§6.1-3）。
- **每流首包/超时后单包上 CPU**：ARP/学习路径本身需要 trap，首包延迟略增（kthread/threaded IRQ + netif_rx，`xrdp_m3_netdev.c:71-73`），但不影响稳态。
- **MTU/分片**：L2 转发对帧长透明（到 XLMAC RX_MAX_SIZE，默认 `mtu_size=1522`，见 `main.c:190-192`），jumbo 帧（>1522）会被硬件截断/丢弃或需要增大 `mtu_size`；IP 分片在 L2 只是普通帧，不影响；L3/L4（M2）才需处理分片/校验和。
- **CPU 端口/管理队列**：硬件 FWD 完全不经 CPU 端口；trap 包仍走 host rings（`rx_mode=0` kthread/threaded IRQ），控制面负载高时可能丢 trap 帧（学习丢弃→不学习，但下一帧再试）。不要为 M1 改 ring/recycle 参数（p194 已因风险回退，`docs/plans/M8-WRAPUP.md:5`）。
- **回滚残留**：ARL 项属于持久表，若驱动异常崩溃，表项可能残留到下次冷启动；由于未改 vport/flow，残留 `da_fwd` 项仍可能把流量送错口（需冷启动或 flush）；M1 应保证任何删除失败都记录并尽量重试/全表 flush，且开关关闭必清理。
- **fw4 flowtable 的误判风险**：板上 `flow_offloading_hw=1` 已生效但无硬件驱动；若后续有人打开/关闭 `flow_offloading_hw` 或增加 `config flowtable`，需按 fw4 2026.11.08 行为验证（当前 `config flowtable` 非必需，且 p190_build.py:396-404 的硬断言与 fw4 行为冲突，若 M2 启动需审视该断言）。
- **M2 专属高风险（提前列出）**：NAT 重写/校验和/分片/TCP options/PMTU；硬件 conntrack 表老化与 Linux conntrack 一致性；TCAM 容量/优先级与现有 `tcam_*` 实验规则冲突；fw4 规则（port forward、drop）在硬件流建立后失效导致安全旁路（首包必须继续经 CPU 与 fw4 判定，只有已 ESTABLISHED 且被允许的流才可硬件卸载）；BT 等非 TCP/UDP 流量与 ICMP 错误报文路径。
- **已知遗留**：p201 读数偏差（`txflow0_raw=0xa0`、US_TM `bbhq[8]` type/bs0.exist、XIF `mac_mode=2`、HA metering off 时 W=0、switch_p_7_1=on）与硬件加速无直接关系，但做硬件转发时会涉及 TX flow/vport 配置，需以 p201 读回为准基线（`docs/plans/M8-sfp-sfp3-p201-results.md:1-60`）。

---

## 7. 证据索引（按文件汇总）

**文档（docs/plans/）**
- `docs/plans/M8-dp3b-results.md`：p179c 多播/全 1 ARL 写入（:12-38）；p179e 学习/cleanup（:104-118）；p188b 静态 DA 验证（:143-214）；p188d 多播+SA miss reason16（:194-196）；p188d2 静态 DA 命中 FWD 不进 CPU、RX#/IRQ、同 vport 局限（:223-262,206,262）。
- `docs/plans/M8-sfp-sfp3-p201-results.md`：p201 SFP/AE10、m3sfp0 br-lan、RX 613 严格 1:1、bridge ping、dmesg 计数、读数偏差（:1-60）。
- `docs/plans/M8-WRAPUP.md`：p187 基线吞吐/CPU、p190/p191 SFP 状态、p194 ring 实验回退、p201 最新状态（:3,5,29）。
- `docs/plans/M8-wan-port0-openwrt.md`：p190/p190w 网络/防火墙配置、overlay、build 断言（:55-130）。
- `docs/plans/M8-harness.md`、`docs/plans/M8-xrdp-data-plane.md`：数据面/测试台背景（未逐条引入本文件）。

**驱动代码（port/xrdp/）**
- `port/xrdp/xrdp_m3_probe_main.c`：参数与默认（:190-225,263,284-307,317-374,462-486,779-784）；TCAM（:549,605-629）；debugfs（:2788-2811）；vport bridge hash（:3100-3172）；ARL read/diag/flush/ext/track/write（:3199-3462）；parse（:3530-3787）；learn cache/rx/workfn（:3788-3998）；cleanup/apply_static（:4000-4160）；init_flow_vport（:4291-4460）；arl_hook（:11155-11159）；模块退出清理（:11816）。
- `port/xrdp/xrdp_m3_netdev.c`：rx_mode/napi_budget/netdev_mode/nd_lport_mask 等参数（:52-85）；vport↔lport 映射（:206-212）；netdev ops（:368-374）；start_xmit（:298-353）；rx_one 与 SFP demux/arl_hook（:422-487）；alloc_etherdev_mqs 与 features=0（:642,666-671）；NAPI/ready 日志（:635,716-718）。
- `port/xrdp/xrdp_m3_sfp_dp.c`：netdev ops（:575-580）；发送（:507）；flow0/vport0 配置（:732-779）；RX demux（:787-835）；sfp_dp_init（:1188）。
- `port/xrdp/gen-src/rdd/rdd_bridge.c`：`rdd_bridge_ports_init` 默认 vport 配置（:91-119）；`rdd_action2rdpa_forward_action`（:122-144）。

**OpenWrt / fw4 / 内核**
- `immortalwrt/build_dir/target-aarch64_cortex-a53_musl/firewall4-2026.11.08~3722eadc/root/usr/share/ucode/fw4.uc`：默认值（:2199-2200）；`nft_try_hw_offload`（:532-546）；`resolve_offload_devices`（:582-631）；Linux 6.17 注释（:458）。
- 同树 `root/usr/share/firewall4/templates/ruleset.uc`：flowtable 输出（:2,16-29）；forward offload 规则（:140-141）。
- `immortalwrt/build_dir/target-aarch64_cortex-a53_musl/linux-bcm6858_generic/linux-6.18.69/net/netfilter/nf_tables_api.c`（:9133-9145）；`nf_flow_table_offload.c`（:1251-1273）；`nf_flow_table_core.c`（:345-357）；`nf_flow_table_path.c`（:171）。
- 同内核树 `net/bridge/br_switchdev.c`（:12,110-186,255-359,844-910）；`net/bridge/br.c`（:218-265）；`net/bridge/br_fdb.c`（:186,1030）；`net/switchdev/switchdev.c`（:993-1037）；`drivers/net/ethernet/mscc/ocelot_net.c`（:1374-1410 作为 switchdev 桥口 offload 示例）；`include/net/netfilter/nf_flow_table.h`（:89,339,349）。
- `immortalwrt/build_dir/target-aarch64_cortex-a53_musl/linux-bcm6858_generic/linux-6.18.69/.config`：关键项与行号见 §2.4 表（:107-114,427,1026-1028,1044-1103,1153-1155,1170-1244）。
- `immortalwrt/bin/targets/bcm6858/generic/` manifest：fw4 版本（第 7 行）、`kmod-nf-flow`（第 23 行）、`kmod-nft-offload`（第 33 行）。

**板端日志与 overlay（port/owrt-test/）**
- `port/owrt-test/logs/p190w-initial.txt:78-79`（flow_offloading=1 / flow_offloading_hw=1）。
- `port/owrt-test/logs/board-p187-console1.log:361-367`（实际 flowtable ft devices={m3lan1,m3lan4} flags offload）。
- `port/owrt-test/logs/p201-bridge-config.txt:21-31`（br-lan 成员、IP、MAC、路由）。
- `port/owrt-test/p201_overlay/etc/modules.d/60-xrdp-m3`（p201 加载参数，无 ARL/ring/tcam 参数）；`port/owrt-test/p190_overlay/...`、`p194_overlay/...` 对照。
- `port/owrt-test/p201_build.py`、`port/owrt-test/p190_build.py:396-404`（overlay 构建/保留与防火墙断言）。

---

*本文件仅为调研与方案设计，不代表已完成任何驱动/配置修改或板测验证。*
