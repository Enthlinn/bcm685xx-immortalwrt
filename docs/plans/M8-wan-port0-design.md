# M8 WAN 口（LPORT port0 / EGPHY addr1）打通设计

- 日期：2026-12-30
- 性质：只读静态调研与设计（未改源码、未构建、未上板/串口/TFTP/HA；board-b1 当时正在跑 p188d2）
- 对象：M8 `xrdp_m3` 线（`port/xrdp/xrdp_m3_probe_main.c` 11289 行、`port/xrdp/xrdp_m3_netdev.c` 765 行）；以 p187 生产镜像 + p188a/p188d2 只读日志为实测依据
- 标签：`[实读]` 本次直接读源码/日志/文档；`[实测]` 已有板端日志或用户实测；`[推断]` 由源码/日志推导、未上板；`[待上板]` 需板端实测；`[待确认]` 需用户/硬件确认
- 关联：`docs/plans/M8-wan-baseline.md`（WAN 口位置更正注已追加）、`docs/plans/M8-WRAPUP.md`、`docs/plans/M8-lan1-5g-recon.md`、`docs/plans/m9-multiport-recon.md`、`port/owrt-test/logs/p188a-insmod-console.txt`、`port/owrt-test/logs/p188d2-insmod-console.txt`

## 0. 结论摘要

1. **WAN 口 = LPORT port0 = M8 驱动的 "port0"**（`flow_maps` 注释 `port0/XLMAC1_0_RGMII->LAN0`）：RX flow **295** → `RDD_LAN0_VPORT=1`（vport1）；TX `qm_q=160`、`sched=0`、`bbh_channel=0`、`tx flow index=1`。`[实测]`（`p188a-insmod-console.txt:310,435`；`p188a:525-595` 15+ 帧 WAN 报文以 `vport=1(LAN0)` 入 CPU；`p188d2-insmod-console.txt:524-580` 同样 15 帧）。
2. **M8 与 M9/CFE 映射不同，不能混用**：M9（`M9-WRAPUP.md:48`、`m9-multiport-recon.md §2.1`）按 CFE `flow_map` 编号把 flow295 归为 "port4"、flow287 归为 "port0"；M8 驱动把 flow295 写成 vport1、flow287 写成 vport5（`main.c:2545-2556`）。**物理 WAN RJ45 口在 M8 下就是 flow295→vport1（本驱动的 port0）**；本设计只按 M8 口径。
3. **port0 的 RX/流表/TCAM/PHY/MAC 路径已全部存在**：flow295→vport1、def_flow295 host+trap、vport1 SA/DA trap、bridge hash vport1、`tcam_trap=2` 的 `ingress_port=1` ARP/ICMP 规则、EGPHY addr1/GMII 映射、lport GPHY mux、`vport1→lport0` 的 netdev demux，均已在现有代码里 `[实读]`。
4. **真正缺的是 4 处 bit0 硬编码 + 配置**（见 §3）：`netdev.c:172` 掩码校验、`netdev.c:601/606/612` netdev_init、`main.c:2162/2168` `tx_setup`（`netdev_mode=1` 下 port0 根本不配 TX，xmit 会被 `tx_port_ready(0)` 丢弃）、以及 `lport_ports` 是否含 bit0（QEGPHY 上电掩码，见 §4）。
5. **命名按用户要求做端口通用**：沿用 `nd_name="m3lan"` + lport 号 → **`m3lan0`**（不引入 `m3wan`）。驱动不区分 WAN/LAN；WAN 或 LAN 角色完全由 OpenWrt `02_network`/`/etc/config/network` 决定，`nd_lport_mask` 允许任意 bits（含 bit0）。
6. **p188a 中 "auto-reply 只见 rx_vport=2" 与 port0 无关**：auto-reply 只应答 `target IP == board_ip` 的 ARP（`main.c:2196-2197`）与 dst==board_ip 的 ICMP，且回包固定从 `tx.port` 队列发（`xrdp_m3_tx_frame_port(tx.port,...)`）；if14 当时是 APIPA（169.254.240.42）、未 ping `board_ip=192.168.1.77`，所以没有 vport=1 的回包。`[推断]`（`p188a:12-25, 596`）
7. **推荐路径**：P0 只读核对 → P1a 驱动最小泛化（强制参数测试 `lport_ports=0x13 nd_lport_mask=0x13`、`netdev_mode=0` 的 `tx_test`/`auto-reply`）→ P1b `netdev_mode=1` 验证 `m3lan0` 双向收发 → P2 OpenWrt 配置（WAN zone / br-lan 两种角色）。步骤、判据、风险见 §5–§8。

## 1. 实测证据（p188a / p188d2）

| 事实 | 证据 |
|---|---|
| p188a 参数：`stage=3 enable_writes=1 lport_ports=0xf ... tx_port=1 tx_test=8 tx_auto_reply=1 link_cfg=0 phy_init=0 phy_poll=0 tcam_trap=2 tcam_post_lport=1 context_cfg=1 def_flow=1 def_flow_action=2 netdev_mode=0 nd_lport_mask=0x2` | `p188a-insmod-console.txt:12-25` |
| port0 上电/GPHY mux：`mac_dev_add(LPORT=2, port=0, mux=8 GPHY)`；`mac_dev_init ... port=0 rc=0`；`mac_dev_eee_set/ mtu_set/ enable port=0 rc=0` | `p188a:435, 454-457` |
| flow295 由软件写入为 vport1：`flow port0/XLMAC1_0_RGMII->LAN0: flow=295 -> vport=1`；flow289→vport2 | `p188a:308-310, 313` |
| def_flow：flow 295/289/291/293/287 由 `no_fwd=1` 改为 `action=host(2), trap_reason=2` | `p188a:323-337` |
| bridge hash：vport1、vport2 均写入 | `p188a:348-351` |
| TCAM：`tcam_trap=2` → `arp-vport` 规则 4 条（pri 0..3，`lport_ports=0xf`，含 `ingress_port=1`）；`mode=2 rules=4 rc=0` | `p188a:475, 478, 486`；代码 `main.c:662-706` |
| WAN 口（if14，`00:e0:4c:68:0d:d4`）帧以 `vport=1(LAN0)` 入 CPU（etype 0x0800/0x0806/0x86dd），`src_port=43 reason=16` | `p188a:525-595`；p188d2 同 `p188d2-insmod-console.txt:524-580` |
| `auto-reply sent` 仅 `rx_vport=2`（LAN1 口 `00:e0:1a:5c:24:a6`）；无 `rx_vport=1` | `p188a:596`；p188d2:588-590 |
| 运行参数 p188d2：`tx_port=1 tx_test=8 tx_auto_reply=1 lport_ports=0xf arl_add_extra=... nd_lport_mask=? (netdev_mode=0) ...`，结束 `RC=0` | `p188d2-insmod-console.txt:26-27`、日志尾部 |
| `tx: ready` 日志格式/port0 历史记录：`tx: ready port=1 vport=2 qm_q=161 bbh_channel=1 sched=1 quantum=255 ds_start=160`（p188a:274）；历史 port0：`tx: ready port=0 vport=1 qm_q=160 bbh_channel=0 sched=0 quantum=255 ds_start=160` | `p188a:274`；`p101-m3-start.txt:163`；`p87poke-step3a.txt:285`；`p75-m3-start.txt:145` |
| 历史 port0 仅到 `tx_test: port=0 vport=1 qm_q=160 ... count=3` 下发，未见对端收帧/收敛记录 | `p87poke-step3a.txt:683` |

> 注意：p188a/p188d2 都是 `tx_port=1`（从 port1 发）；**port0 的启动/配置/log 都成功，但 port0 实际出帧尚无实测证据** `[待上板]`（§9 U1）。

## 2. 端口映射与源码依据

### 2.1 M8 映射表（驱动实际写入值）

| M8 port | lport | 驱动注释（`main.c:2545-2556`） | RX flow | vport（RDD_*） | TX qm_q | sched | bbh_channel | tx flow idx | MAC（ulid） |
|---|---|---|---|---|---|---|---|---|---|
| **0** | **0（WAN RJ45）** | `port0/XLMAC1_0_RGMII->LAN0` | **295** | **1（LAN0）** | **160** | **0** | **0** | **1** | `kerSysGetMacAddress(0)` → `20:78:52:c9:7d:37` |
| 1 | 1 | `port1->LAN1` | 289 | 2（LAN1） | 161 | 1 | 1 | 2 | ulid 4 → `7d:3c` |
| 2 | 2 | `port2->LAN2` | 291 | 3（LAN2） | 162 | 2 | 2 | 3 | ulid 3 → `7d:3b` |
| 3 | 3 | `port3->LAN3` | 293 | 4（LAN3） | 163 | 3 | 3 | 4 | ulid 2 → `7d:3a` |
| 4 | 4（LAN1 5G） | `port4/XLMAC0_0_10G->LAN4` | 287 | 5（LAN4） | 164 | 4 | 4 | 5 | ulid 5 → `7d:3e` |

依据链（`[实读]`）：

- RX flow→vport：`xrdp_m3_flow_maps[]` `main.c:2545-2556`（5 条：295→LAN0_VPORT=1、289→2、291→3、293→4、287→LAN4_VPORT=5）→ `xrdp_m3_vports[]` `main.c:2558-2561` → `xrdp_m3_init_flow_vport()` `main.c:3807`（`rdd_rx_flow_cfg(flow, FLOW_DEST_ETH_ID, vport, ...)` `:3818-3827`；前后 dump + 打印 `flow ... flow=%u -> vport=%u`）；def_flow 同函数 `:3839-3880`（`rdd_rx_default_flow_cfg(flow, ctx_index=i, &dctx)` `:3863-3869`）；vport cfg（SA/DA lookup/miss、bridge method）`:3889-3928`；`xrdp_m3_add_bridge_hashes()` `:3929-3933`。实测 `p188a:308-351` 与之一致。
- TX：`xrdp_m3_tx_port_setup_one(port)` `main.c:2087-2153`：`qbase = drv_qm_get_ds_start()` `:2094`，`txp[port].qm_q = qbase + port` `:2106`，`rdd_set_queue_enable(qm_q,1)` `:2107`，`rdd_tx_flow_enable(port+1, rdpa_dir_ds, 1)` `:2108`，`scfg.bbh_queue_index=(u8)port` + `rdd_basic_scheduler_cfg(ds, (u8)port, &scfg)` `:2125-2133`，`qcfg.qm_queue_index=qm_q` + `rdd_basic_scheduler_queue_cfg(ds, (u8)port, &qcfg)` `:2135-2144`，打印 `tx: ready port=%d vport=%u qm_q=%u bbh_channel=%d sched=%d ...` `:2150-2151`。`xrdp_m3_tx_setup()` `main.c:2155-2180`。
- 无 `xrdp_m3_tx_port_cfg_setup()` 函数（TX 配置全部在 `xrdp_m3_tx_port_setup_one`/`xrdp_m3_tx_setup`）。
- 发包路径：`xrdp_m3_tx_frame_port(port, frame, len)` `main.c:2032-2077`（`port<0||port>=XRD_LPORT_PORT_NUM||!txp[port].ready` → `-ENODEV`；`drv_fpm_alloc_buffer` → `drv_fpm_copy_from_host_buffer` → `drv_qm_cpu_tx(&desc, QM_QUEUE_CPU_TX_EGRESS, 0, 0)`）；`qm_q` 取 `txp[port].qm_q`；`wan_flow_source_port = port+1`、`lan = 1`。
- vport→lport：`xrdp_m3_nd_port_from_vport(vport)` `netdev.c:204-210`：`vport 1..5 -> lport 0..4`（**已包含 vport1→0**）。
- MAC：`nd_ulid(lport)` `netdev.c:485-492`：`static const unsigned long ulid_map[XRD_ND_LPORT_NUM] = { 0, 4, 3, 2, 5 };`；`nd_get_mac()` `netdev.c:494-521`（仅 `lport==1` 可用 `nd_mac` 覆盖 `:501`，否则 `kerSysGetMacAddress(mac, nd_ulid(lport))` `:507`，失败才 fallback `xrdp_m3_netdev_src_mac_get(base)` 并 `mac[5]-=(lport-1)` `:511-515`）。`kerSysGetMacAddress` `port/support/bcm_mac.c:240-268`：slot 由 `bcm_mac_resolve_locked` `:164-200` → `bcm_mac_eth_slot(index,count)` `:75-88`，**跳过 slot 2/6（保留 wl0/wl1）**，序列 0,1,3,4,5,7,8,9；MAC = base + slot（`bcm_mac.c:13-20, 256-265`）。base=`20:78:52:c9:7d:37`（`board-p187-boot1.log:437`）→ ulid0→slot0→`7d:37`；实网 MAC 验证：lport1=7d:3c、lport2=7d:3b、lport3=7d:3a、lport4=7d:3e（`grep 'netdev: .*mac lport='` 日志汇总，与上表一致）。`[实读]`/`[实测]`
- 5G（port4）另有 EXT3 逻辑，与本口无关；本设计不触碰（`xrdp_m3_port_mux()` `main.c:5305-5308` 仅 `port==4` 返回 XFI，**port0 返回 GPHY**）。

### 2.2 与 M9/CFE 口径的差异（必读，避免回归/联调打架）

- CFE 源码 `CFE-0034-source/.../dev_bcm63xx_eth_impl3.c:261-352` 的 `flow_map` 为 `{31,33,35,37,39,41,43}`，i=4→flow295、i=0→flow287，并带 B0 swap（i=4→q160、i=0→q164，vport 按 CFE `rdpa_emac_to_bb_id` 约定 i=4→vport4）。`m9-multiport-recon.md §2.1` 与 `M9-WRAPUP.md:48` 按此把 flow295 记作 "port4（LAN1 5G）"、flow287 记作 "port0"；M9 实测 `RX_FLOW[295]=0x2000`（vport4）是 **M9 驱动按 CFE 表写入**的结果。
- M8 驱动把同一批硬件 flow 改写成 M8 自己的 vport：flow295→vport1（`main.c:2546-2547`），flow287→vport5（`main.c:2554-2555`）。**物理口的归属由实测决定**：用户 WAN 口插入 if14 后，帧到达的 vport 正是 1（flow295），而 `lport_ports=0xf` 下只有 lport0..3 上电；因此**外壳 WAN RJ45 口 = LPORT port0 = M8 驱动 port0**，与 M9 的 "port4" 标签无关。
- 结论：M8 设计与日志一律用 §2.1 表；与 M9 联调/对照时不做编号换算，只按 `LPORT portN` 物理序号对齐。两个驱动的 vport/q 都是软件写入，谁加载谁覆盖，**不要同时加载 M8/M9 驱动**。`[实读]`

### 2.3 port0 与 port1/2/3 的差异

同构（EGPHY/GMII，q=160+port、sched=port、bbh=port、tx_flow=port+1），差异仅：

- flow/vport 号不同（295/1 vs 289/2、291/3、293/4）。
- `tx_port` 模块参数默认 0（`main.c:208-209` "default 0=port0/LAN0/vport1"），即默认就是 port0；p187/p188 显式用了 `tx_port=1`。
- `lport_ports` 默认 0x1（`main.c:166-168`），即单独 insmod 默认只上电 port0；p187/p188 用 0xf。
- `src_mac` 默认 `02:00:00:00:00:01`（`main.c:228-229`），`board_ip` 默认 `192.168.1.254`（`main.c:220-221`），`tx_auto_reply` 默认 0（`main.c:216-217`）。
- TCAM `tcam_trap=2` 循环 `port<4`（`main.c:662, 689`），**port0 已被覆盖**；port4 不在 TCAM trap 范围（与本口无关）。
- PHY：port0 → EGPHY MDIO addr **1**（`addr = port+1`，`main.c:5018-5021`）；port1 → addr2（p153 已实测 Link Up 1000/full，见 `M8-WRAPUP.md`）。

## 3. 现状逐项核对（port0 是否已通）

| 环节 | 现状（源码） | port0 可用？ | 证据 |
|---|---|---|---|
| LPORT GPHY mux | `xrdp_m3_port_mux(port)` 返回 GPHY；`lport_mux_init` 置 `gport_sel_0=EGPHY`、`p0_mode=GMII` | ✅（`lport_ports` 含 bit0 时） | `main.c:5305-5308`；`lport_drv.c:361-418`；`p188a:435` |
| QEGPHY 上电 | `qgphy_init` 由已使能 GPHY 口生成 `ext_pwr_down = ~ports_enabled & 0x0f` | ⚠️ 需 `lport_ports` 含 bit0 | `lport_drv.c:564-570, 596`；§4 |
| MAC/XLIF init+enable | `mac_dev_add/init/eee_set/mtu_set/enable` 循环按 `lport_ports` | ✅ 实测 port0 rc=0 | `main.c:5330-5390`；`p188a:454-457` |
| PHY addr1/link_cfg | `phy_bringup`：`addr=port+1=1`、`mii_type=GMII`、`meta_id=1\|XRD_MAC_IF_GMII`；`phy_dev_add(EGPHY,1)`；poll/link_cfg | ✅ 代码就绪；**port0 未实测**（p187/p188 用了 `phy_init=0 link_cfg=0`） | `main.c:4998-5091, 5410-5456`；`p188a:12-25` |
| link→netdev carrier | `link_cfg` 成功 `xrdp_m3_netdev_link_update(i, true)`；失败 false | ✅ | `main.c:5441-5450` |
| RX flow295→vport1 | `init_flow_vport` | ✅ 实测 | `main.c:3818-3827`；`p188a:310` |
| def_flow/vport SA-DA/bridge | 同上 | ✅ 实测 | `main.c:3839-3933`；`p188a:323-351` |
| TCAM ARP trap（ingress_port 1） | `tcam_trap=2` 循环 `<4` | ✅ 实测（rules=4 含 port0） | `main.c:662-677`；`p188a:475,486` |
| netdev demux | `port_from_vport(1)=0`；`rx_one` 按 `nd_lport_mask` 过滤 | ✅ 代码就绪 | `netdev.c:204-210, 448-451` |
| netdev 注册（mask bit0） | `validate` 拒绝 `~0x1e`；`netdev_init` `!(lports&0x1e)`、`mask &0x1e`、`for i=1` | ❌ **4 处 bit0 硬编码** | `netdev.c:172, 601, 606, 612` |
| netdev TX（`netdev_mode=1`） | `tx_setup` `mask &0x1e`、`for i=1` → port0 `txp[0].ready=false` → `nd_start_xmit` 被 `tx_port_ready(0)` 丢弃 | ❌ **3 处 bit0 硬编码** | `main.c:2162, 2168, 10632-10635`；`netdev.c:309, 339-341` |
| netdev MAC（lport0） | ulid_map[0]=0 → 7d:37；`nd_mac` 只对 lport1 生效 | ✅（7d:37 在 p187 镜像中未被占用） | `netdev.c:485-521`；`board-p187-console1.log:75-85`（无 eth0） |
| `tx_auto_reply` | 仅当 `tx_auto_reply=1` 且 `tx.ready`；只答 target==board_ip / dst==board_ip；从 `tx.port` 发 | ✅（测试态）；netdev 模式应保持 0 | `main.c:216-217, 2182-2307` |
| `netdev_mode` 下 TX 总控 | `tx_setup` 需 `tx_auto_reply||tx_test>0||netdev_mode` 才调用 | ✅ 调用条件已覆盖 netdev_mode | `main.c:10484-10489` |

## 4. `lport_ports` / QEGPHY 上电掩码与回归

- 链：`lport_ports`（`main.c:166, 10895` 校验 `& ~0x1f == 0`）→ `xrdp_m3_lport_bringup` 逐位 `mac_dev_add(LPORT, i, xrdp_m3_port_mux(i))`（`main.c:5330-5347`）→ `mac_driver_init` → `lport_mux_init`（`lport_drv.c:361-418`：`gport_sel_N=EGPHY`、`p0_mode/p4_mode=GMII` / XFI 时 XGMII）→ `qgphy_init`（`lport_drv.c:533-615`）：`for i=0..3 if prt_mux_sel[i]==PORT_GPHY ports_enabled |= 1<<i`；`qegphy_cntrl.ext_pwr_down = ~ports_enabled & 0x0f`（`:596`），随后释放 `phy_reset` 并读 `qegphy_status.pll_lock`（未锁打印 `LPORT QEGPHY PLL is not Locked!`）。
- `validate_lport_configuration`（`lport_drv.c:103-150`）：只拒绝 `port<4` 的 RGMII、`port>3` 的 GPHY、非 0/4 的 XFI，以及 serdes mux 冲突（只涉及 1/5、2/6、3/7），**无端口数限制** → `0x13` 合法。`[实读]`

| `lport_ports` | 使能 GPHY | `ports_enabled` | `ext_pwr_down` | 上电口 | 说明 |
|---|---|---|---|---|---|
| `0x1`（默认） | 0 | 0x1 | 0xe | port0 | 裸加载默认就是 WAN port0 上电 |
| `0x12`（p187 生产） | 1 | 0x2 | 0xd | port1 | **port0 被断电** → WAN 口无 PHY link（`[待上板]` 核对 §9 U2） |
| **`0x13`（建议）** | **0,1** | **0x3** | **0xc** | **port0,1** | 最小增量：加 WAN，不动 port2/3；`m3lan1`/`m3lan4` 不变 |
| `0x1f` | 0..3 | 0xf | 0x0 | port0..3 | 若同时要 LAN2/3（M9 port2/3）再用；p187 故意不含 port2/3 |

- 回归依据：p188a/p188d2 已用 `lport_ports=0xf` 在同一板同一驱动上完整跑过 port0..3 的 `mac_dev_add/init/enable`（`p188a:435, 454-457`）且 port1/RX/TX 正常，说明 0x13/0x1f 的 lport 层路径是已验证的；回归风险只在 §3 的 bit0 硬编码处。`[实测]`
- 上电副作用：`lport_drv.c:585-596` 的断电流程（`!ports_enabled`）不会触发（0x13 有 GPHY 口）；`lport_init_driver` 不可逆（注释：`lport init not reversible (reboot restores)`，`main.c:5458` 附近）→ **改 `60-xrdp-m3` 必须冷启/整机重启，不能 rmmod/insmod 切换**。

## 5. 驱动最小改动清单（P1）

| # | 文件:行 | 现状 | 建议改动 | 不做的后果 | 阶段 |
|---|---|---|---|---|---|
| C1 | `port/xrdp/xrdp_m3_netdev.c:172` | `if ((nd_lport_mask & ~0x1e) \|\| !(nd_lport_mask & 0x1e))` + 报错文案 "bits 1..4" | 改为 `~0x1f` / `& 0x1f`；报错文案 "bits 0..4" | `nd_lport_mask=0x13` 被 validate 直接拒绝、`netdev_init` 返回 `-EINVAL` | P1b |
| C2 | `xrdp_m3_netdev.c:601` | `if (!(lports & 0x1e))` | `if (!(lports & 0x1f))` | 仅 bit0 使能时误报无 LAN lport | P1b |
| C3 | `xrdp_m3_netdev.c:606` | `mask = nd_lport_mask & lports & 0x1e;` | `& 0x1f` | 即使 mask 含 bit0 也被剥掉 | P1b |
| C4 | `xrdp_m3_netdev.c:612` | `for (i = 1; i < XRD_ND_LPORT_NUM; i++)` | `for (i = 0; ...)` | 跳过 lport0，不注册 `m3lan0` | P1b |
| C5 | `port/xrdp/xrdp_m3_probe_main.c:2162` | `mask = nd_lport_mask & lport_ports & 0x1e;`（文案 "LAN lport1..4"） | `& 0x1f`（文案 "lport0..4"） | netdev_mode 下 port0 不配 q/sched/tx flow | P1b |
| C6 | `xrdp_m3_probe_main.c:2168` | `for (i = 1; i < XRD_LPORT_PORT_NUM; i++)` | `for (i = 0; ...)` | 同上；`nd_start_xmit` 被 `tx_port_ready(0)` 丢弃（`netdev.c:309`） | P1b |
| C7 | `netdev.c:6` 头注释、`main.c:2546` 注释 | 旧文案（"lport1..3" / "port0/XLMAC1_0_RGMII"） | 仅更新注释；**不改 flow 表数值** | 无功能影响 | P1b |
| C8 | `port/owrt-test/p187_overlay/etc/modules.d/60-xrdp-m3`（或新 overlay） | `lport_ports=0x12 nd_lport_mask=0x12` | 测试/生产改 `lport_ports=0x13 nd_lport_mask=0x13`（其余保持 `netdev_mode=1 diag=0 link_cfg=1 phy_init=1`） | 只改代码不改参数：port0 仍不上电/不注册 | P1a/P2 |
| C9 | 可选（仅当 MAC 冲突）：`netdev.c:485-521` | `nd_mac` 只覆盖 lport1；lport0 用 ulid0=7d:37 | 若需换 MAC：扩展 `nd_mac` 为按 lport 或掩码覆盖；或改 `ulid_map[0]` 为未用 eth 索引（如 6→slot8→7d:3f） | 默认无冲突（p187 无 eth0，7d:37 空闲）；见 §9 U4 | P2 可选 |

不需要改的项（已 `[实读]` 核对）：

- `xrdp_m3_flow_maps[]`（`main.c:2545-2556`）已含 port0；`xrdp_m3_init_flow_vport()`（`:3807-3933`）循环覆盖 vport1..5；`tcam_trap=2` 循环 `port<4`（`:662, 689`）已含 port0；`xrdp_m3_tx_frame_port()`（`:2032-2077`）接受 `port` 0..4；`xrdp_m3_netdev_lport_ports_get/lport_ready/tx_port_ready`（`:10621-10635`）已泛型；`nd_port_from_vport`（`netdev.c:204-210`）已含 vport1→0；`xrdp_m3_netdev_validate_params` 之外的参数校验（`nd_name` 等）与 port 无关；DTS 不改（port0 走 LPORT/GPHY，不经 SerDes/EXT3）。
- 注意 `netdev.c:51` 已可用 `kerSysGetMacAddress`，无需额外导出。

## 6. OpenWrt 配置与自启（P2）

p187 现状（`port/owrt-test/p187_overlay/`，由 `p187_build.sh`/`p187_build.py` 叠加到 k618p186）：

- `etc/modules.d/60-xrdp-m3`：`bcm_lport_phys` + `xrdp_m3_probe stage=3 enable_writes=1 lport_ports=0x12 nd_lport_mask=0x12 phy_init=1 phy_poll=60 phy_poll_interval_ms=100 phy_wait_ms=30000 link_cfg=1 netdev_mode=1 diag=0`（开机 autoload，早于 netifd）。
- `etc/board.d/02_network`：`ucidef_set_interface "lan" device "m3lan1 m3lan4" protocol static ipaddr 192.168.1.77 netmask 255.255.255.0`。
- `etc/uci-defaults/99-xrdp-m3-br-mac`：把 `network.@device` 里 `br-lan` 的 `macaddr` 固定为 `20:78:52:c9:7d:3c`（m3lan1 的 MAC；防止 wl0 加入后桥 MAC 漂移）。
- 实测 `p187` `ip link`：只有 wl0/wl1/wl2、`m3lan1`、`m3lan4`、`br-lan`（`board-p187-console1.log:75-85`），无 eth0 → 7d:37 未被占用。

新配置（角色由 OpenWrt 决定，驱动不变）：

- **方案 W（port0 作 WAN）**：`02_network` 保留 lan=`m3lan1 m3lan4`（192.168.1.77/24），新增 `ucidef_set_interface "wan" device "m3lan0" protocol dhcp`（或 `static ipaddr ...`）。不把 `m3lan0` 放进 `br-lan`；OpenWrt 默认 firewall 的 `wan` zone 按接口名 `wan` 匹配（`[推断]`，需读镜像 `/etc/config/firewall` 确认，§9 U7）。
- **方案 L（port0 作 LAN）**：`ucidef_set_interface "lan" device "m3lan0 m3lan1 m3lan4" static ...`；`br-lan` 多一个成员，由 `99-xrdp-m3-br-mac` 固定桥 MAC 不变。
- 两种方案共用同一份 `nd_lport_mask=0x13`（都注册 `m3lan0`），切换只改 `02_network`/`/etc/config/network`；**不需要** `m3wan` 网卡名。若生产镜像要同时支持 LAN2/3 再把 `nd_lport_mask`/`lport_ports` 调到 `0x1f`（另立任务，本设计不动 port2/3）。
- 结果命名：`m3lan0`（`nd_name="m3lan"` + lport，`netdev.c:657`）；`netdev.c:6` 的注释需同步更新。
- 能力对齐（用户要求）：`m3lan0` 与 `m3lan1/4` 同代码路径——MTU 68..1500（`netdev.c:353-364`）、link/PHY（`link_cfg`）、802.1Q 由 Linux 软件 VLAN 支持（netdev features 全 0，`netdev.c:659-666`，无硬件 offload；与现有口一致）、可入桥（`netdev.c:247-277` open、`rx_one` 桥接经 Linux bridge）；pause 由 `link_cfg` 的 `set_mac_cfg_by_phy` 同路径处理。

## 7. 测试矩阵与通过判据（供 board-b1 执行，避开其正在跑的时段）

> 驱动参数以 `insmod` 覆盖 `/etc/modules.d/60-xrdp-m3` 的临时测试为准；**每次改 `lport_ports`/`nd_lport_mask` 后必须冷启**（§4）。所有 `stage=3 enable_writes=1` 都会重写 flow/vport/TCAM，这是既有路径。

### 7.1 P0/P1a：PHY/link + RX/TX 最小验证（`netdev_mode=0`）

命令（p187 镜像启动后）：

```
insmod /lib/modules/6.18.69/xrdp_m3_probe.ko stage=3 enable_writes=1 \
  lport_ports=0x13 nd_lport_mask=0x13 phy_init=1 phy_poll=60 phy_wait_ms=30000 \
  link_cfg=1 tcam_trap=2 tcam_post_lport=1 context_cfg=1 def_flow=1 def_flow_action=2 \
  tx_port=0 tx_test=8 tx_delay_ms=10000 tx_auto_reply=1 \
  board_ip=192.168.1.77 host_ip=192.168.1.100 src_mac=20:78:52:c9:7d:37 \
  diag=1 diag_ms=0 early_trace=0 netdev_mode=0 diag87=0
```

Windows if14：静态 `192.168.1.100/24`（先清除 APIPA 169.254.240.42）；`ping 192.168.1.77`；Wireshark/tcpdump 抓 if14。

| 判据 | 期望 | 依据/备注 |
|---|---|---|
| dmesg `mac_dev_add(LPORT=2, port=0, mux=8 GPHY)`、`mac_dev_init/enable port=0 rc=0` | 出现 | 已有 p188a 先例 |
| dmesg 无 `LPORT QEGPHY PLL is not Locked!` | 不出现 | `lport_drv.c:608-612` |
| PHY：EGPHY addr1 `Link Up speed=1Gbps duplex=full` | 出现 `EGPHY port=0 addr=1 Link Up ...` | `main.c:5441-5446`；需 if14 侧 Up 1Gbps |
| `tx: ready port=0 vport=1 qm_q=160 bbh_channel=0 sched=0 quantum=255 ds_start=160` | 出现 | `main.c:2150-2151`；p101:163 先例 |
| `flow port0/XLMAC1_0_RGMII->LAN0: flow=295 -> vport=1`；def_flow 295 host/trap | 出现 | `p188a:310, 323-337` |
| `tcam_trap: mode=2 ... rules=4 ... lport_ports=0x13`（含 `arp-vport` vport 0..3 中启用口：port0/1+port4 无 tcam） | rules 数量随 `lport_ports&0xf` 变化（0x13 → port0、port1 共 2 端口规则） | `main.c:662-684` |
| RX：if14 广播/ARP/ICMP 以 `vport=1(LAN0) src_port=43` 打印 | 出现 | `p188a:525-595` |
| `tx_test`：if14 抓到 8 个 ARP who-has `192.168.1.100`，src MAC `20:78:52:c9:7d:37` | 8 帧（gap 100ms）；`DIAG tx QM_PD_INDIRECT_CTRL[0] ... done=1 error=0` | 这是 port0 TX 的**首次出帧验证**（§9 U1） |
| auto-reply：`auto-reply sent etype=0x0806 rx_vport=1` 与 `etype=0x0800 rx_vport=1`；Windows `arp -a` 见 `192.168.1.77 -> 20-78-52-c9-7d-37`；ping 通 | 均满足 | 需要 Windows 侧 ARP target=board_ip；if14 静态 192.168.1.100 + ping 192.168.1.77 |
| 回归：`m3lan1`/`m3lan4` 相关流程（若 `netdev_mode=0` 则无 netdev）或 port1 帧（若接了 LAN1 口设备）仍 `vport=2` | 不回归 | `p188a` 基线 |

> 若 auto-reply 仍只见 `rx_vport=2` 而 `RX#` 有 `vport=1 etype=0x0806`：先确认 if14 的 ARP target 是否等于 `board_ip`（`main.c:2196-2197`）；必要时临时把 `board_ip` 设为 if14 当前 ping 的地址（如 `192.168.1.100`）复测。

### 7.2 P1b：`netdev_mode=1`（`m3lan0` netdev）

```
insmod .../xrdp_m3_probe.ko stage=3 enable_writes=1 lport_ports=0x13 nd_lport_mask=0x13 \
  phy_init=1 link_cfg=1 netdev_mode=1 tx_test=0 tx_auto_reply=0 \
  tcam_trap=2 tcam_post_lport=1 context_cfg=1 def_flow=1 def_flow_action=2 diag=1
```

| 判据 | 期望 |
|---|---|
| `ip -br link` | 新增 `m3lan0`（`20:78:52:c9:7d:37`）；`m3lan1`（7d:3c）、`m3lan4`（7d:3e）不变 |
| dmesg | `netdev: ready mode=1 mask=0x13 ports=...`；`netdev: mac ... lport=0=20:78:52:c9:7d:37 source=kerSysGetMacAddress`；`netdev: open dev=m3lan0 lport=0 link=1`；`tx: netdev setup mask=0x13 ready_mask=0x13`（含 port0） |
| 最小静态互通 | `ip addr add 192.168.77.1/24 dev m3lan0; ip link set m3lan0 up`；Windows if14 静态 `192.168.77.2/24`；`ping 192.168.77.1` 通；if14 抓到 ARP/ICMP 源 MAC 7d:37 |
| 容器/桥接（方案 L） | `02_network` 用 `m3lan0 m3lan1 m3lan4`；if14 加入 192.168.1.0/24 后 ping 192.168.1.77 通；`brctl show` / `bridge link` 见 m3lan0 成员；`br-lan` MAC 仍 7d:3c（被 uci-defaults 固定） |

### 7.3 P2：OpenWrt WAN 场景（方案 W）与 LAN 场景（方案 L）

| 场景 | 配置 | 判据 |
|---|---|---|
| WAN（port0），最小静态 | `02_network`：`ucidef_set_interface "wan" device "m3lan0" protocol static ipaddr 192.168.77.1`；if14 设 `192.168.77.2` | `ip addr` 见 m3lan0 192.168.77.1；ping 7.2；`/etc/config/network` 有 `wan`；`/etc/config/firewall` 有 wan zone（默认） |
| WAN（port0），DHCP client | `protocol dhcp`；**需要上游 DHCP server**：Windows ICS 或外接路由器，或临时在 Windows 上跑 DHCP server；否则一直 DISCOVER 超时（用户此前 APIPA 即因无 server） | `udhcpc`/netifd 获租约；`ip route` 默认路由经 m3lan0；if14 抓包见 DISCOVER/OFFER |
| LAN（port0 入 br-lan） | `02_network`：`lan` device `m3lan0 m3lan1 m3lan4`；`protocol static ipaddr 192.168.1.77/24` | if14 配 192.168.1.100/24 后 ping 192.168.1.77 通；板内 dnsmasq（若启用）可发 DHCP；`br-lan` 端口含 m3lan0；从 LAN1 口主机 ping if14 通（桥转发/ARL） |
| 回归 | 两个场景都跑一遍 m3lan1/m3lan4 现有流程（p187 基线） | 5G/1G 口原有 ping/转发不回归；`/proc/interrupts` 无新异常；dmesg 无 Oops/WARN |

> 更贴近真实 WAN：**板作 DHCP client，Windows 不能直接当上游**——要么 Windows 开 ICS（共享其上行给 if14），要么用外部路由器/光猫 LAN 口接 WAN。DHCP 矩阵里必须写清谁是 server，避免再出现"DHCP 无应答"的误判（本次 APIPA 是无 server，不是口不通）。

## 8. 风险与禁区

1. **参数生效方式**：`60-xrdp-m3` 是开机 autoload；`lport init` 不可逆（`main.c:5458` 注），**不要用 rmmod/insmod 做 lport_ports 切换**；必须整机重启。改 `60-xrdp-m3` 的镜像构建沿用 `p187_build.sh`/`p187_build.py` 模式（overlay 烘焙 `/etc/modules.d` + `/etc/board.d/02_network`）。
2. **写寄存器范围**：本设计不引入任何新寄存器写；port0 的写入全部是 p188a/p188d2 已跑过的既有路径（flow295/vport1、def_flow、vport1、bridge hash、TCAM ingress_port=1、lport0 MAC/PHY init）。不触碰 port4/XFI/EXT3、不写 PON/SerDes。
3. **QEGPHY 断电副作用**：`ext_pwr_down` 是 4-bit，`lport_ports=0x12` 时 port0 被断电；若"上电时 if14 Up 1Gbps"是**内核启动后**观测到的，则与 `qgphy_init` 的 `ext_pwr_down=0xd` 行为矛盾，需读 QEGPHY 状态/寄存器核实（§9 U2），在验证前不要假设"port0 PHY 已上电"。
4. **不建议同时开 `tx_auto_reply=1` 与 `netdev_mode=1`**：netdev 模式下 auto-reply 仍从 `tx.port` 出；`tx_setup` 会在 `netdev_mode` 分支按 mask 逐个 setup，若 `tx_port` 未 ready 则 `tx.ready=false`，auto-reply 不触发，且会与 netdev 抢同一 q/sched。测试二选一（P1a 用 netdev_mode=0，P1b 用 netdev_mode=1 且 tx_auto_reply=0）。
5. **MAC 复用**：`ulid_map[0]=0` 取的是 base MAC `7d:37`；当前 M8 镜像无 eth0（`board-p187-console1.log` 接口表无 eth0/eth1），与 wl0/wl1（slot2/6 → 7d:39/7d:3d）、m3lan1（7d:3c）、m3lan4（7d:3e）不冲突；但若后续引入用 base 的接口（如以太网驱动/其他子系统），需改用 `ulid_map[0]=6`（slot8→7d:3f）或扩展 `nd_mac`（§9 U4）。
6. **命名/口径**：不在驱动里引入 `m3wan`/角色判断；不把 M9/CFE 的 port 编号带进 M8 参数/日志（`tx_port`、`nd_lport_mask` 的位是 M8 port 0..4）；与 M9 联调时以 LPORT 物理口对齐。
7. **边界**：不改 `work/m9-build`、不写 eMMC、不碰 if18；本文件仅只读调研产物，上板由 board-b1/lead 排期，不与进行中的 p188d2 抢板/抢串口。
8. **`netdev.c:560-583` ring 共享 anchor**：`nd_ring_add` 以第一个有 dev 的 `nd_ports` 为 anchor；`m3lan0` 加入后它将是最小 lport → anchor 从 `m3lan1` 变为 `m3lan0`。共享 NAPI/ring 是设计如此，但这是 p187（anchor=m3lan1）未出现过的新状态，P1b 需观察 RX 收包/计数正常（§9 U8）。

## 9. 未决问题（需上板/用户确认）

| # | 问题 | 现状/影响 | 验证方式 |
|---|---|---|---|
| U1 | **port0 TX 实际出帧未验证**：`tx_port_setup_one(0)` 的 q160/sched0/bbh_channel0/tx_flow1 仅有配置日志（p101:163、p87:285、p87:683），无对端收帧记录 | 本设计核心风险：若 q/sched/bbh 号不对，P1a `tx_test` 会 0 帧 | P1a：`tx_port=0 tx_test=8` + if14 tcpdump；若 0 帧，对照 p188a 的 port1（q161/sched1/bbh1）检查是否需将 port0 的 sched/bbh 映射换成其它号（[推断] 按驱动规律 0/0 应正确，因 port1/2/3/4 均按 port 编号一致） |
| U2 | **`ext_pwr_down=0xd` 与观测"上电时 if14 Up 1Gbps"是否矛盾** | `lport_drv.c:596` 在 `lport_ports=0x12` 时把 port0 断电；若内核启动后 if14 仍 Up，则需确认该位实际语义或 CFE 遗留状态 | 读 QEGPHY cntrl/status 与 LPORT_CNTRL（p187 启动后、p188a 加载后各读一次）；或 P1a `lport_ports=0x13` 前后对比 if14 状态 |
| U3 | p188a auto-reply 只见 `rx_vport=2` 的真实原因 | 推断为 if14 ARP target 不是 `board_ip=192.168.1.77`（if14 在 APIPA 阶段自探 169.254.240.42），未见包的 target IP 字段 | 抓包确认 target IP；P1a 以 if14 静态 192.168.1.100 ping board_ip 复测 |
| U4 | `m3lan0` 用 base MAC `7d:37` 是否与其他子系统冲突 | p187 镜像仅 wl0-2/m3lan1/m3lan4/br-lan，无 eth0；未见冲突；但 base 常被"eth0/管理口"约定占用 | 上板 `ip -br link` 检查全集；若有冲突改 `ulid_map[0]` 或扩 `nd_mac` |
| U5 | 外壳丝印与 lport 编号对应：WAN=port0（用户实测 if14 通/断电即断 + p188a vport1）；p187 overlay 注释称 lport1="LAN4 jack"、lport4="LAN1-5G" | 影响 02_network 的接口列表与产线贴纸，不影响驱动 | 用户看外壳丝印/照片确认；p188a 已锁定 WAN=port0、port1=其 RJ45 |
| U6 | p188d2 已结束（RC=0，仍 `tx_port=1`、netdev_mode=0），无 port0 出帧步骤 | 下一板测窗口由 lead 安排 | — |
| U7 | 镜像默认 `/etc/config/firewall` 是否已有 `wan` zone（按接口名匹配） | 方案 W 依赖它；p187 overlay 未带 firewall 配置 | 上板 `uci show firewall`；若无则 P2 增加 overlay `etc/config/firewall` 或 uci-defaults |
| U8 | `m3lan0` 成为 NAPI ring anchor 后的共享 ring 行为（`netdev.c:560-583`） | p187 anchor=m3lan1；新增 lport0 改变 anchor | P1b 观察 `m3lan0` RX 计数/`/proc/interrupts`（rx3 等）与 `m3lan1` 无回归 |
| U9 | `lport_ports=0x13` vs `0x1f`（是否同时上电 port2/3） | 0x13 最小改动、不动未插线的 LAN2/3；0x1f 是全部四口 GPHY | 由 lead 结合 M9 多口计划决定；本设计默认 0x13 |
| U10 | P1a `src_mac` 与 netdev MAC 一致性：netdev `m3lan0` MAC=7d:37（kerSys），P1a auto-reply/tx_test 用 `src_mac` 参数 | P1a 必须 `src_mac=20:78:52:c9:7d:37`，否则对端 ARP 缓存两套 MAC | 测试命令已写定；P1b 核对 `ip link show m3lan0` = 7d:37 |

## 10. 阶段与工作量（建议顺序）

| 阶段 | 内容 | 改文件 | 退出判据 |
|---|---|---|---|
| P0（只读） | 读 p188a/p188d2 的 QEGPHY/LPORT_CNTRL、EGPHY addr1 状态；核对 U2/U5 | 无 | 记录到 `analysis/` 或板日志；U2/U5 有结论 |
| P1a（~小） | 驱动 C1–C6 泛化 + 参数测试 `lport_ports=0x13 nd_lport_mask=0x13 phy_init=1 link_cfg=1 netdev_mode=0 tx_port=0` | `xrdp_m3_netdev.c`、`xrdp_m3_probe_main.c`（共 6 处）+ 构建 | §7.1 全表；U1/U3 定案 |
| P1b（~小） | `netdev_mode=1` + `m3lan0`；静态互通 + 桥接（方案 L） | 驱动（无新改）+ `02_network` 测试 overlay | §7.2 全表；U8/U4 定案 |
| P2（~中） | `60-xrdp-m3` 新参数（冷启验证）；`02_network` 方案 W/L；firewall/DHCP 矩阵 | `p187_overlay`（或新 p19x overlay）、`p1xx_build.py` | §7.3 全表；回归通过 |
| 后续（不在本设计） | LAN2/3（port2/3，M9）、5G port4（M8-lan1-5g）、PON/SFP | — | 另立项 |

## 11. p189 实现记录（2026-12-30，P1a/P1b 代码泛化 + 构建）

> 只做 C1–C6 的端口掩码泛化与版本串；未改 flow 表数值、未改任何寄存器序列、未动 port4/XFI 逻辑，未动 p188 的 DP3b parser（ARL CSV）代码。p188 及更早 ELF/DTB 均未覆盖。

### 11.1 源码改动（逐行）

| 文件:行（改后） | 改前 → 改后 | 作用 |
|---|---|---|
| `port/xrdp/xrdp_m3_netdev.c:6-7` | 注释 "lport1..3" → "One single-queue netdev per enabled LPORT lport (lport0..4, vport1..5; default …)" | 头注释 |
| `port/xrdp/xrdp_m3_netdev.c:67` | `MODULE_PARM_DESC(nd_lport_mask)` 由只提 bits1..4 → "bits 0..4; default 0x2=lport1; 0x1=lport0/port0; 0x10=lport4/LAN1-5G" | 文案（默认值仍 `0x2`，`:66`） |
| `port/xrdp/xrdp_m3_netdev.c:173-174` | `if ((nd_lport_mask & ~0x1e) \|\| !(nd_lport_mask & 0x1e))` → `& ~0x1f` / `& 0x1f`；err 文案 "LPORT lport1..3 (bits 1..3)" → "allowed LPORT lport0..4 bits: 0x1,0x2,0x4,0x8,0x10 combos" | C1：validate 允许 bit0 |
| `port/xrdp/xrdp_m3_netdev.c:602-604` | `if (!(lports & 0x1e))` → `if (!(lports & 0x1f))`；文案 "LPORT lport1..3" → "LPORT lport0..4" | C2 |
| `port/xrdp/xrdp_m3_netdev.c:607` | `mask = nd_lport_mask & lports & 0x1e` → `& 0x1f` | C2 |
| `port/xrdp/xrdp_m3_netdev.c:613` | `for (i = 1; i < XRD_ND_LPORT_NUM; i++)` → `for (i = 0; i < XRD_ND_LPORT_NUM; i++)` | C2：注册循环含 lport0 |
| `port/xrdp/xrdp_m3_probe_main.c:98` | `XRD_M3_VERSION "m3-2026-12-30-p188"` → `"m3-2026-12-30-p189"` | 版本串（LOADED_MARKER 对应） |
| `port/xrdp/xrdp_m3_probe_main.c:1086` | `XRD_LPORT_PORTS_MASK 0x0f` → `0x1f` | 供 `:11069` 合法位校验含 bit0（mask 仅用于校验，不改变 port4 行为） |
| `port/xrdp/xrdp_m3_probe_main.c:2162-2168` | `mask = nd_lport_mask & lport_ports & 0x0e` → `& 0x1f`；文案 "lport1..3" → "lport0..4"；`for (i = 1; …)` → `for (i = 0; i < XRD_LPORT_PORT_NUM; i++)` | C3：`netdev_mode=1` 下 `tx_setup` 为 port0 配 q160/sched0/tx_flow1 并置 `txp[0].ready` |
| `port/xrdp/xrdp_m3_probe_main.c:11069-11070` | `if (lport_ports & ~0x0f)` → `& ~0x1f`；文案 "only LPORT ports 0..3" → "in no LPORT lport0..4" | C4：模块参数校验允许 bit0（其余位仍拒绝） |

逐条 grep 核对（C4）：`grep -n "0x1e\|0x1E\|lport1\|LAN lport\|0x0e" port/xrdp/xrdp_m3_netdev.c port/xrdp/xrdp_m3_probe_main.c` 剩余命中仅为：① EXT3 PHY MDIO 地址 `0x1e`（`main.c:4971-5062`、`7519-7530`、`8873` 等，与 port0 无关，未动）；② 运行时 `nd_mac` 的 lport1 提示头（`netdev.c:505` 附近，非掩码）。`xrdp_m3_netdev.c` 中 `XRD_ND_LPORT_NUM` 保持 `5`，`ulid_map`/`port_from_vport` 未动。

### 11.2 静态兼容性核对（代码走读）

- 默认行为不变：`lport_ports` 默认 `0x1`（`main.c:166`）、`nd_lport_mask` 默认 `0x2`（`netdev.c:66`）、`netdev_mode` 默认 `0`；只有显式 `lport_ports=0x13 nd_lport_mask=0x13` 时 port0 进入 netdev 与 `tx_setup`。`0x12` 旧组合仍可用（结果同 p188）。
- `tx_setup`（`netdev_mode=1`）：`mask=0x13` 时循环 i=0..4，port0/1 进入 `xrdp_m3_tx_port_setup_one(i)`（`main.c:2087`：`qm_q=qbase+i` 即 q160、`rdd_tx_flow_enable(i+1, ds, 1)`、`bbh_queue_index=i`、`quantum_number=255`），成功置 `txp[0].ready`；`nd_start_xmit`（`netdev.c:296` 起）先查 `tx_port_ready(lport)`（即 `txp[lport].ready`）再调 `xrdp_m3_tx_frame_port`，故 `m3lan0` 不再被 `tx_port_ready(0)` 丢弃。
- `nd_ring_add` anchor 取 `nd_ports[]` 中最小 i 的 hash 环（`netdev.c:485-492` 一带）：`nd_lport_mask=0x13` 时 anchor 从 `m3lan1` 变为 `m3lan0` → 板端日志/按名匹配需按 m3lan0 观察（不改代码，属上板观察项）。
- `xrdp_m3_netdev_lport_ports_get()` 直接返回 `lport_ports`（`main.c:10621` 附近）；`rx_one` 用 `port_from_vport(vport)`（vport1..5→lport0..4，`netdev.c:204-210` 未改），flow295→vport1→lport0 成立。
- QEGPHY 上电掩码（`lport_drv.c:596`）由 `ports_enabled=lport_ports` 决定：`0x13` → `ext_pwr_down=~0x13 & 0xf = 0xc`（port0/1 上电、port2/3 断电，U2 的预期）。
- `tcam_trap=2` 的 vport 规则循环为 `vport < 4`（`main.c:662-677`，覆盖 vport1..4 → port0..3），port0 在 p188 已含；本次未改。

### 11.3 构建结果（host，不改板）

- 脚本：`port/owrt-test/p189_build.sh`（基于 `p186_build.sh`；BASE_ELF=`k618p188.elf`，BASE_DTB=`k618p188.dtb`；有 modules.order trap 恢复；未 scp）。日志：`port/owrt-test/logs/p189-m3-build.log`、`logs/p189-build-run.out`（exit 0，BUILD_RC=0）。
- 源码：`xrdp_m3_probe_main.c` 11289 行 sha256 `afd53f10…6d6758`；`xrdp_m3_netdev.c` 766 行 sha256 `6056338e…61898f1`。
- ko：未 strip `port/xrdp/m3-build/xrdp_m3_probe.ko` 6704968 B sha256 `a6b67735…e25283`；strip 后 `port/xrdp/xrdp_m3_probe.ko` 1664560 B sha256 `b748df56d519bfb83de611a16b70d9c572afccb53e699a4adbae750d00a3362b`（md5 `4626e78d…`；text 607631 / data 198026 / bss 33805；vermagic `6.18.69 SMP mod_unload aarch64`；depends `bcm_lport_phys,bcm_support_probe,bdmf_probe`）。`nm -u` 140 项与 p188 完全一致（归一化 ` U ` 前缀后 diff 为空）。
- 编译告警：共 195 条，全部来自 `gen-src/` 或 SDK 头（99×`FIELD_GET` redefined、70×qualifiers、函数指针/枚举 cast、无原型）；`xrdp_m3_probe_main.c`/`xrdp_m3_netdev.c` 本体 0 条新告警（仅头文件追溯上下文）。
- 打包：`k618p189.elf` 43425800 B sha256 `31c11b29ec55b04422427fabfc86feeca6a3015764dbe622b1987a473e1923b5`（md5 `00484aa043142e80cab6a4640dcc15d9`）；`k618p189.dtb` 7665 B sha256 `621fdcc94c82684f4c4a5bf59a97e72b30a73cd6d732ca8e8219a3e54f63cf15`（与 p188 dtb 字节相同，未改 DTS）。repack：entries 795，raw 26743132→padded 26743296，capacity 31570436，slack **4827140**，`__initramfs_size` 26743296→26743296；独立 readback `lib/modules/6.18.69/xrdp_m3_probe.ko` size 1664560 sha `b748df56…` = stripped ko。`k618p188.elf`（sha `27951f45…`）未被覆盖。
- 记录文件：`port/owrt-test/p189-build.txt`；tftproot 已放 `/mnt/c/tftproot/k618p189.elf` 与 `k618p189.dtb`（仅拷贝，未做 TFTP/CFE 动作）。

### 11.4 上板 runner（`port/owrt-test/p189_run.py`，供 board-b1）

基于 `p188_run.py` 复制改造（`p188_run.py` 未改；host 抓包仍用 `p188_arp.ps1`，报告前缀 `<TAG>cap-*` → `logs/p189-cap-*`；LOADED_MARKER=`m3-2026-12-30-p189 loaded`；保留 `GO_AFTER_LPORT`/`P2_EXTRA`/`HOLD_MS`/`P3`/`P4`）。

- 默认（P5 面向 `netdev_mode=1`，design §7.2 的 `m3lan0/m3lan1/m3lan4`）：
  `stage=3 enable_writes=1 lport_ports=0x13 nd_lport_mask=0x13 phy_init=1 phy_poll=60 phy_poll_interval_ms=100 phy_wait_ms=30000 link_cfg=1 tcam_trap=2 tcam_post_lport=1 context_cfg=1 def_flow=1 def_flow_action=2 netdev_mode=1 tx_test=0 tx_auto_reply=0 diag=1 diag_ms=0`（`max_pkts=0` 由 P2_EXTRA 默认保留；`diag=0` 可按刷屏情况覆盖）。
- `P1A=1`（`netdev_mode=0`，§7.1 port0 出帧/auto-reply）：
  `…（同前段：stage/enable_writes/lport_ports=0x13/nd_lport_mask=0x13/phy_init/phy_poll*/link_cfg/tcam_*/context_cfg/def_flow*）… netdev_mode=0 tx_port=0 tx_test=8 tx_delay_ms=10000 tx_auto_reply=1 src_mac=20:78:52:c9:7d:37 board_ip=192.168.1.77 host_ip=192.168.1.100 diag=1 diag_ms=0`
- `P5_OVERRIDE='...'` 优先级最高（高过 P1A 与默认），会整行替换 P5；`log()` 首行打印 `P1A=... P5=...` 便于留档。
- 启动前 `bcm_lport_phys` 预加载、日志级别设置、`dmesg -c` 清空等沿用 p188。

### 11.5 静态风险与注意事项（上板观察项）

1. `lport_ports`/`nd_lport_mask` 改动需冷启：避免旧模块未卸载干净；p189 run 前先确认 `lsmod` 无残留 xrdp_m3_probe。
2. `0x13` 会同时上电 port0（WAN RJ45）与 port1；port2/3 仍断电（`ext_pwr_down=0xc`）。若 `link_cfg=1` 对 port0/1 任一超时，`r = -ETIMEDOUT` 路径（`main.c:5372-5388`）会返回错误；先看 EGPHY addr1/addr2 的 `phy id/read/link` 日志与 `RX ready + LPORT bring-up OK` 标记。
3. anchor 变化：环分配从 m3lan1 迁到 m3lan0；p189 日志 key count 已加入 `netdev:`/`m3lan`/`tx: ready port=0`/`auto-reply sent`/`EGPHY port=0`。
4. `tx_port_ready(0)` 已解除，但 p189 尚未上板，U1（port0 真的能出帧？）/U3（p188a 无 auto-reply 原因）仍以 §7.1 的抓包结果为准；p188a 只观察到 port0 RX+trap。
5. 0400 权限/参数只读：`lport_ports` 等为 0444/0444，改参数需重启 insmod（不能 sysfs 写）。
6. 本表 6 处（C1–C6）之外的 `m3lan0` OpenWrt 配置（P2：`60-xrdp-m3`、`02_network`、防火墙/zone）不在 p189 代码/构建范围内，见 §6。

### 11.6 未决（与 §9 对应）

- U1/U3：待 board-b1 跑 `P1A=1` 与默认 netdev 模式后关闭；本文只给静态判据。
- U2：`lport_ports=0x13` 下 QEGPHY `ext_pwr_down=0xc` 为代码推导，仍需 p189 日志里 QEGPHY/LPORT_CNTRL 只读值验证。
- U4/U5/U6/U8/U10：仍按 §9 原表跟踪，p189 构建/runner 未关闭任何一项。

> 后续 p190/p190w OpenWrt overlay、firewall 检查与两角色用法见 [M8-wan-port0-openwrt.md](M8-wan-port0-openwrt.md)；
> 构建记录见 `port/owrt-test/p190-build.txt`（tentative，待 board-b1 P1b 确认）。
