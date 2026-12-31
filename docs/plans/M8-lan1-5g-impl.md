# M8 LAN1(5G) XFI/2.5G（BCM54991L）实现方案（路线 A：接到 M8 xrdp 主线）

> 只读静态调研产出（2026-12-30）；**未改任何代码、未构建、未上板**。所有结论带 `文件:行` 证据；
> 标注 `[源码]`=读过源码，`[日志]`=p65/p180d/p184 日志实测，`[未决]`=需上板只读探针或后续确认。
> 目标：在 `port/xrdp/xrdp_m3_probe_main.c`（11084 行，当前 HEAD 已含 lead 的 `xfi_probe` 只读探针）
> 路线上，把**外壳 LAN1(5G) = LPORT port4 / XLMAC1_0_RGMII / 外部 BCM54991L（C45 addr 0x1e）/ XFI** 起起来并接入 netdev。
> 关联文档：`docs/plans/M8-lan1-5g-recon.md`（现状）、`docs/plans/m9-multiport-recon.md` §5（端口映射与未决）。

---

## 0. 结论速览

1. **EXT3/SerDes 代码已经在现成 ko 里**：`bcm_lport_phys.ko` 用 `-DPHY_EXT3 -DPHY_LPORT_SERDES` 编译，包含 `phy_drv_ext3`、`phy_drv_serdes`、
   `lport_mux_init`/`lport_serdes_init`/`lport_init_driver`（`port/drivers/Makefile:12,22`；`nm bcm_lport_phys.ko` 有
   `phy_drv_ext3`/`lport_serdes_init`/`merlin_direct_lane_init`/`bgw_bf_order`）。**不需要移植 enet 的 ext3 源码**，只需从 M8 xrdp 驱动里
   按正确顺序调用 PHY 框架 + 给 port4 正确的 mux（`PORT_XFI`）。
2. **p65 已证明该链路在本板可跑通**：enet 路线上 `EXT3-CMD 0x8017/0x8001/0x802e/0x8008/0x8009 status=0x0004 polls=0 PASS`
   且 `eth1` 注册成功（`port/owrt-test/logs/board-p65.log:1096-1113,1275-1279`）。
3. **M8 当前为什么起不来 port4**：① `XRD_LPORT_PORT_NUM=4`、`XRD_LPORT_PORTS_MASK=0x0f`、数组 `[4]` 把 port4 直接排除；
   ② `xrdp_m3_lport_bringup()` 给所有口写死 `XRD_LPORT_MUX_GPHY=8`（`xrdp_m3_probe_main.c:5247-5248`），port4 需要 `PORT_XFI=7`；
   ③ `xrdp_m3_phy_bringup()` 写死 `PHY_TYPE_6858_EGPHY` + `addr=port+1` + `PHY_MII_TYPE_GMII`（`:4955,4965,4979`），port4 需要
   `PHY_TYPE_EXT3` + `addr=0x1e` + `PHY_MII_TYPE_XFI`；④ `xrdp_m3_phy_drivers_init()` 只 `phy_driver_init(EGPHY)`（`:4947`），
   从不 `phy_driver_init(PHY_TYPE_EXT3)`、从不 `phy_dev_add(EXT3,0x1e)` → `enabled_phys` 没有 bit30 → `_phy_cfg()` 直接 `return 0`，
   **EXT3 固件根本不会上传**。
4. **最重要的未决（写寄存器前必须先只读实测）**：port4（XLMAC1_0）的 **BBH 实例编号**。按 `bbh_id_e` 枚举
   （`CFE/drivers/rdp_subsystem/BCM6858/rdp_platform.h:136-152`：`BBH_ID_XLMAC1_0_RGMII=0`、`BBH_ID_XLMAC0_0_10G=4`），
   port4 应是 **BBH_TX0 `0x82d00000` / BBH_RX0 `0x82d02000`**，而不是 M8/M9 文档里常写的实例 4（`0x82d10000/0x82d12000`）。
   当前 `xfi_probe` 读的是 `BBH_TX_ADDRS[4]/BBH_RX_ADDRS[4]`（`:7110,7231`）；**应先补读 `[0]` 做对比**，再决定写哪一组。
5. **最小实施路线**：先 P0 只读实测（现有 `xfi_probe` + 读 BBH_TX0/4、RX0/4、schedq、C45 状态），再 P1 只起 link（mux=XFI + EXT3 固件 +
   `_phy_read_status` link=1 + `link_cfg`），P2 接 TX/RX/netdev（`m3lan4`），P3 收尾（DTS/board.d/自启）。全部改动落在
   `port/xrdp/xrdp_m3_probe_main.c` + `xrdp_m3_netdev.c`；`bcm_lport_phys.ko` 与 `bcm_support_probe/bdmf_probe/rdpa_*` 无需重编。

---

## 1. 精确代码路径与行号

### 1.1 PHY 框架 / EXT3 / SerDes / LPORT（`port/drivers/`，编入 `bcm_lport_phys.ko`）

| 环节 | 函数/定义 | 行号 | 要点 |
|---|---|---|---|
| PHY 驱动注册 | `phy_driver_set()` | `port/drivers/phys/phy_drv.c:82` | 把 `phy_drv_t` 挂到 `phy_drivers[type]` |
| 驱动级初始化 | `phy_driver_init(phy_type_t)` → `phy_drv->drv_init` | `phy_drv.c:102-111` | **EXT3 在此触发 `_phy_drv_init` → `_phy_cfg(enabled_phys)`** |
| 全量注册 | `phy_drivers_set()` | `phy_drv.c:113-168` | `#ifdef PHY_EXT3 → phy_driver_set(&phy_drv_ext3)`；同时注册 EGPHY/LPORT_SERDES 等；重复调用非 0（已注册）但无害 |
| 设备添加 | `phy_dev_add(PHY_TYPE_EXT3, 0x1e, priv)` | `phy_drv.c:341-382` | 依赖 `phy_drivers[PHY_TYPE_EXT3]` 已注册；调 `_phy_dev_add` 置 `enabled_phys` 位（bit30=0x40000000） |
| 设备获取 | `phy_dev_get(type, addr)` | `phy_drv.c:298-330` | 幂等检查用 |
| 设备初始化 | `phy_dev_init(phy)` | 由 M8 驱动 `:4992` 调用；`bcm_lport_phys` 导出 | 调 `phy_drv->init`（EXT3 `_phy_init`）并按 `mii_type` 配置线速；**调用前必须设 `mii_type`、`meta_id`、`bus_drv`** |
| EXT3 驱动结构 | `phy_drv_ext3` | `phy_drv_ext3.c:3600-3630` | `.phy_type=PHY_TYPE_EXT3(11)`、`.dev_add/_phy_dev_add`、`.drv_init/_phy_drv_init`、`.init/_phy_init`、`.read_status`、`.eee_set`、`.power_set` |
| EXT3 设备计数 | `_phy_dev_add()` | `phy_drv_ext3.c:3580` | `enabled_phys |= 1 << addr` |
| EXT3 固件/探测入口 | `_phy_drv_init()` | `phy_drv_ext3.c:3576-3598` | 打印 `EXT3: clause-45 only ... enabled_phys=0x%08x` 并调 `_phy_cfg(enabled_phys)` |
| EXT3 固件加载 | `_phy_cfg(uint32_t enabled_phys)` | `phy_drv_ext3.c:3458-3575` | `if (!enabled_phys) return 0;`；扫 ID；**无条件** 加载 0x3590 固件（见 §2） |
| Blackfin 上传 | `_firmware_load_blackfin()` | `phy_drv_ext3.c:2662+` | 默认 `bgw_bf_order=3` 走 `_bf_vendor_seq()`（`:2436`），否则 `v_load_5499x()`（`:2275`） |
| EXT3 控制 | `_phy_init()` | `phy_drv_ext3.c:1168-1243` | 复位 + 设 speed：`SGMII→1000 / HSGMII→2500 / XFI→10000`；**`mii_type` 必须为 `PHY_MII_TYPE_XFI`** |
| EXT3 读状态 | `_phy_read_status()` | `phy_drv_ext3.c:865-926` | 读 C45 dev30 状态得到 link/speed/duplex（决定 `phy->link/speed`） |
| EXT3 BGW 参数 | `bgw_bf_order=3`、`bgw_bf_skipreset=0`、`bgw_bf_local_dev=0x1e`、`bgw_bf_start`、`bgw_phy_vendor` 等 | `phy_drv_ext3.c:276-329,1368-1463,1619-1645` | 全部 `EXPORT_SYMBOL`；p65 用的是默认值 |
| SerDes PHY 驱动 | `phy_drv_lport_serdes` | `phy_drv_lport_serdes.c`（`_phy_init` return 0，`_phy_read_status` 用 `lport_get_port_status()`） | 不是必需：EXT3 的 link 由 C45 状态寄存器给出；SerDes 状态用于辅助诊断（`[未决] U11`） |
| 6858 总线 | `bus_drv_get(BUS_TYPE_6858_LPORT)` | `bus_drv_6858.c:44-66` | C22→`lport_mdio22_rd/wr`，C45→`lport_mdio45_rd/wr` |
| C45 访问 | `lport_mdio45_rd(phyid,devid,addr,*data)` / `wr` | `lport_mdio.c:1007-1074 / 1077-1143` | 原生探测见 `:364-366`：`lport_mdio45_rd(0x1e, 0x01, 0x0002/0x0003)` |
| LPORT mux 校验/枚举 | `LPORT_PORT_MUX_SELECT`：`UNAVAIL=0, SGMII=1..AN=5, HSGMII=6, PORT_XFI=7, PORT_GPHY=8, PORT_RGMII=9`；`LPORT_IS_SERDES_PORT(_p_)=(_p_!=UNAVAIL && _p_<=PORT_XFI)` | `lport_defs.h:49-50,78-90` | 0 是 UNAVAIL，不是 EGPHY；`XRD_LPORT_MUX_GPHY=8=PORT_GPHY` |
| LPORT 校验 | `validate_lport_configuration()` | `lport_drv.c:100-152` | RGMII 仅 port4..7；GPHY 仅 port0..3；XFI 仅 port0/4；port1↔5、2↔6、3↔7 互斥 |
| LPORT 速度映射 | `lport_speed_to_xlmac()` | `lport_drv.c:153-178` | 100→1、1000→2、2500→3、10G→4 |
| XLMAC 初始化 | `xlmac_init()` | `lport_drv.c:220-300` | XFI 口：`ag_drv_lport_xlmac_mode_set(port, lport_speed_to_xlmac(10G)=4, 0,0)`，即 **10G/XGMII 固定**；按 `prt_mux_sel[]` 遍历 8 口 |
| MSBUS 初始化 | `msbus_init()` | `lport_drv.c:303-358` | XFI 口：`xgmii_rst=0`、`wrr.p4_weight=2`；其余口 `gmii_rst &= ~(1<<j)`、`p{4+j}_weight=1`；`arb_mode=1` |
| LPORT mux 写 | `lport_mux_init()` | `lport_drv.c:361-418` | `p0_mode/p4_mode = (mux==PORT_XFI) ? XGMII : GMII`；`gport_sel_0..3 = SERDES?1:0(EGPHY)`；`gport_sel_4..7 = SERDES?1:0(RGMII)`；只写 `ag_drv_lport_ctrl_control_set(&control)`（一次写 LPORT_CNTRL） |
| LPORT 驱动初始化序 | `lport_reinit_driver()`；`lport_init_driver()` | `lport_drv.c:739-778`；`:780-850` | `validate → lport_mux_init("MDIO!") → msbus_init("MSBUS!") → lport_serdes_init("SERDES!") → xlmac_init("XLMAC!") → qgphy/rgmii/led`；`lport_init_driver` 开头调 `lport_serdes_drv_register()`（`:780+`） |
| SerDes 初始化 | `lport_serdes_init()`；`port_2_lane_idx[]` | `serdes_access.c:498-560`；`:487-496`（注释 `:477-484`） | 8 口→lane：`{0,1,2,3,1,2,3,0}`，即 **port4 = lane1（core0 lane1）**；`PORT_XFI` → `merlin_core_init(core0, VCO_103125)` + `merlin_callbacks.merlin_lane_init(lane1, PORT_XFI)`；仅当 `LPORT_IS_SERDES_PORT(mux)` 才做。注释 `:477-484` 说明：port4 不在 `prt_mux_sel[]` 或被判为非 SERDES 时，其 lane 不点亮，所有 MERLIN 寄存器读 0 |
| Merlin lane 写 | `merlin_direct_lane_init(lane, mux)` | `merlin_direct_access.c:232+` | XFI 时写：`0x3 lane 0xc30b`（speed_force_en + actual_speed=0xf）、`0xc450`、`0xc30b` mac_creditenable、`0xc457` rx_rstb、`0xc433` tx_rstb/enable、`0x1 0xd081` ln_dp_s_rstb |
| SerDes 注册 | `lport_serdes_drv_register()`；`postcore_initcall(..., !MODULE)` | `merlin_direct_access.c:673`；`:683-692` | 作为模块不跑 `postcore_initcall`；由 `lport_init_driver` 显式注册 |
| MAC 驱动 (LPORT) | `port_lport_dev_add`（`prt_mux_sel[port]=priv`）；`port_lport_drv_init`（调 `lport_init_driver`）；`mac_drv_lport` | `mac_drv_lport.c:324-331`；`:342-353`；`:389-408` | `mac_dev_add(MAC_TYPE_LPORT, port_id, (void*)mux)` 的 `mac_id` 就是 **LPORT 端口号 0..7**；`mac_driver_init(MAC_TYPE_LPORT)` 才真正调 `lport_init_driver` |
| 使能/配置 | `port_lport_enable()` / `cfg_get()` | `mac_drv_lport.c:56-67` / `:82-118` | `cfg_get` 的 `switch` 映射 10M/100M/1000M/2500M/10G（速度 5000 走 `tx_throttling` 分支）；`speed==2500` → `MAC_SPEED_2500` |
| 编译 | `ccflags-y += -DPHY_6858_EGPHY -DPHY_EXT1 -DPHY_EXT2 -DPHY_EXT3 -DPHY_LPORT_SERDES`；`phys/phy_drv_ext3.o` | `port/drivers/Makefile:12,22` | 已含 EXT3/SerDes |

### 1.2 M8 xrdp 驱动内相关路径（`port/xrdp/xrdp_m3_probe_main.c`，11084 行）

| 项 | 行号 | 现状 |
|---|---|---|
| 入口参数 `lport_ports`（默认 0x1） | `:166`；校验 `lport_ports & ~XRD_LPORT_PORTS_MASK` `:10690` | 只允许 bits0..3 |
| 常量 `XRD_LPORT_PORT_NUM=4`、`XRD_LPORT_PORTS_MASK=0x0f`、`XRD_MAC_TYPE_LPORT=2`、`XRD_LPORT_MUX_GPHY=8` | `:1085-1088` | 常量 4 硬上限 |
| `XRD_MAC_SPEED_*` | `:1089-1095` | 2500=4、5000=5、10000=6 |
| 句柄数组 | `xrdp_m3_lport_devs[4]` `:1171`、`xrdp_m3_phys[4]` `:1172`、`txp[4]` `:1319` | 须扩到 5 |
| `xrdp_m3_lport_bringup()` | `:5224-5390` | `mac_drivers_set()` → 逐口 `mac_dev_add(LPORT,i,GPHY=8)`（`:5244-5260`）→ `mac_driver_init(LPORT)`（`:5262`）→ 逐口 `mac_dev_init/eee_set(0)/mtu_set(mtu_size)/enable`（`:5277-5308`）→ `phy_init` 分支（`:5310-5322`）→ `link_cfg` 分支（`:5323-5369`） |
| `xrdp_m3_phy_drivers_init()` | `:4940-4948` | `phy_drivers_set()` + `phy_driver_init(PHY_TYPE_6858_EGPHY)`；**无 EXT3** |
| `xrdp_m3_phy_bringup(port,&out)` | `:4951-5015` | `addr=port+1`（`:4955`）；`phy_dev_add(PHY_TYPE_6858_EGPHY,addr,NULL)`（`:4965`）；`mii_type=PHY_MII_TYPE_GMII`（`:4979`）；`meta_id=addr\|XRD_MAC_IF_GMII`（`:4980`，`:4863` 值 `3<<23`）；`bus_drv_get(BUS_TYPE_6858_LPORT)`（`:4981`）；`phy->phy_drv->bus_drv=bus`（`:4989`）；`phy_dev_init`（`:4992`）→ `phy_poll`（`:4997`） |
| `xrdp_m3_lport_link_cfg()` / `_retry()` | `:5058-5112` / `:5115-5132` | 需 `phy->link`；`mac_dev_disable` → `cfg_get` → **强制用 `phy->speed/duplex` 覆写 cfg**（`:5082-5087`）→ `cfg_set` → `pause_set` → `enable` |
| `xrdp_m3_phy_watch_workfn()` / `watch_start` | `:5134+` / `:5193+` | 异步等 link；成功后调 `link_cfg_retry` |
| `xrdp_m3_mac_dev_init` / `cfg_set` | `:4794` / `:4823` | 封装 `mac_dev->mac_drv->cfg_set` 等 |
| `xrdp_m3_xlmac_rx_max_size_read(port)` | `:5025-5037` | 已支持 port<8：`port<4 → port*0x400`，`port≥4 → 0x2000+(port-4)*0x400`，读 `+0x40 & 0x3fff` → **port4 直接可用** |
| `xrdp_m3_mac_speed_from_phy()` | `:5039-5050` | 支持 2500/5000/10000 |
| TX 帧路径 `xrdp_m3_tx_frame_port(port,...)` | `:2030-2077` | `desc.first_level_q = txp[port].qm_q`（`:2051`）；`wan_flow_source_port = port+1`；`rdd_tx_flow_enable(port+1, dir_ds, 1)` 由 setup 做 |
| TX 队列配置 `xrdp_m3_tx_port_setup_one(port)` | `:2085-2151` | `qm_q = drv_qm_get_ds_start()+port`；`rdd_set_queue_enable(qm_q,1)`；`rdd_tx_flow_enable(port+1, rdpa_dir_ds,1)`；读 `0x82241e00` `flow[0x100\|(port+1)]`；`rdd_basic_scheduler_cfg(dir_ds, sched=port, {dwrr_offset=0, bbh_queue_index=port})`（`:2124-2130`）；`rdd_basic_scheduler_queue_cfg(dir_ds, sched=port, {qm_queue_index=qm_q, queue_scheduler_index=0, quantum_number=255})`（`:2133-2141`） |
| `xrdp_m3_tx_setup()` | `:2153-2178` | `netdev_mode==0` 只配 `tx_port`；否则 `mask = nd_lport_mask & lport_ports & 0x0e`（`:2160`），循环 `i=1..3`（`:2166`） |
| RX flow 表映射 `xrdp_m3_flow_maps[]` | `:2543-2554` | 现用 **RDPA emac 口径**：`flow295(256+39)→RDD_LAN0_VPORT(1)`（注释 "port0/XLMAC1_0_RGMII"）、`flow289→LAN1(2)`、`flow291→LAN2(3)`、`flow293→LAN3(4)`、`flow287(256+31)→RDD_LAN4_VPORT(5)`（注释 "port4/XLMAC0_0_10G"）；**与 LPORT 端口号 0↔4 交叉** |
| `xrdp_m3_vports[]` | `:2556-2559` | 含 `RDD_LAN0_VPORT..RDD_LAN4_VPORT`（5 个） |
| `xrdp_m3_init_flow_vport()` | `:3790-3860` | 逐项 `rdd_rx_flow_cfg(m->flow_index, FLOW_DEST_ETH_ID, m->vport, ...)`，会**覆盖 CFE 的 flow 表**；`def_flow` 还需 `g_rx_flow_context_ptr` |
| `xrdp_m3_init_tables()` | `:2501-2535` | vport→cpu_obj 0..39 置 0 |
| netdev 参数 `nd_lport_mask`（默认 0x2）、`port_from_vport` | `xrdp_m3_netdev.c:65`、`:172-175`（只允许 bits1..3）；`:204-210`（`vport 1..4 → lport 0..3`，vport5 直接 `-1`，注释 "vport5 XFI/LAN4 is not exposed"） | `nd_lport_mask` 需允许 bit4；vport5 需映射到 port4 |
| netdev `ulid_map` | `xrdp_m3_netdev.c:487` | `{0,4,3,2}` 仅 4 项；port4 需第 5 项（`[未决] U13`） |
| netdev 收发过滤 | `xrdp_m3_netdev.c:450`（`nd_lport_mask & (1<<port)`）、`:501`（`nd_mac` 只对 lport1）、`:443-448`（`port_from_vport`） | 需扩 port4 |
| 主控校验 | `:10854-10866`（`netdev_mode` 需 `nd_lport_mask & lport_ports & 0x0e`）、`:10848`（`tx_port` ∈ `lport_ports`）、`:10332/10341`（stage3 末调 lport_bringup / netdev_init） | 需允许 bit4 |
| lead 新增 `xfi_probe` | 常量 `:6936-6941`（LPORT_CNTRL `+0x4000`、MDIO CMD/CFG `+0x5400/+0x5404`、XLMAC4 `+0x2000`、XLMAC CONF `+0x5200`）；`xrdp_m3_xfi_c45_rd()` `:6950-7044`；`xrdp_m3_xfi_probe()` `:7057+` | 1) LPORT_CNTRL `:7072-7080`；2) XLMAC4 `:7082-7107`；3) `BBH_TX_ADDRS[4]` `:7109-7228`；4) `BBH_RX_ADDRS[4]` `:7230-7275`；5) schedq + flow 295/287 + QM q160..163 `:7274-7315`；6) 原始 C45 读：`0x1e/dev1 reg2,3,0`、`0x1e/dev30 0x400d/0x4037/0x400e/0x4005`（`:7322-7328`）；恢复 MDIO CFG（`:7040-7042`） |
| `bcm_misc_xfi_port_get()` | 声明 `:1074`，打印 `:1477`、`:7065` | 来自 `bcm_support_probe`；当前只在 diag 打印 |

### 1.3 数据面 port4 的硬编码/假设（最小改动清单）

| # | 项 | 现状（行号） | port4 需要 | 改动量 |
|---|---|---|---|---|
| 1 | 端口数/掩码 | `XRD_LPORT_PORT_NUM 4`:1085、`MASK 0x0f`:1086、校验 `:10690` | 5 / `0x1f` | 小（常量 + 校验） |
| 2 | 数组尺寸 | `lport_devs[4]`:1171、`phys[4]`:1172、`txp[4]`:1319 | `[5]` | 小 |
| 3 | LPORT mux | 全部 `mac_dev_add(..., XRD_LPORT_MUX_GPHY=8)`:5244-5260 | 按端口查表：0..3=`PORT_GPHY(8)`，4=`PORT_XFI(7)` | 小（加 per-port mux 表） |
| 4 | PHY 类型/地址 | `PHY_TYPE_6858_EGPHY` + `addr=port+1`:4955,4965；`phy_driver_init(EGPHY)`:4947 | `PHY_TYPE_EXT3(11)` + `addr=0x1e(30)`；`phy_driver_init(PHY_TYPE_EXT3)`（**在 `phy_dev_add` 之后**） | 中（`phy_bringup`/`phy_drivers_init` 参数化 + 顺序保证） |
| 5 | MII 类型 / meta_id | `PHY_MII_TYPE_GMII(3)`:4979；`meta_id = addr \| XRD_MAC_IF_GMII(3<<23)`:4980,4863 | `PHY_MII_TYPE_XFI(7)`；`meta_id = addr \| (13<<23)`（`MAC_IF_XFI`，`kernel-4.1.45/kernel-include/shared/opensource/include/bcm963xx/boardparms.h:1008`） | 小 |
| 6 | TX 队列号 | `qm_q = qbase + port`:2086（qbase=160） | CFE B0 swap：**q160**（`i=4 → first_level_q = 160 + (4-4) = 160`），而 `qbase+4=164` 是 port0 的 | 小（`q = 160 + (port==0?4:port==4?0:port)` 或 per-port 表） |
| 7 | TX sched / bbh_queue_index | `sched = port`、`bbh_queue_index = port`:2124-2130 | 按 CFE：**sched=4、bbh_queue_index=4**（`i=4`），其中 `bbh_queue_index` 经 `rdd_basic_scheduler_cfg` 映射到 `rdd_sched_queue`/BBH 表（`[未决] U2`：需核对 `BBH_TX` 实例与 `bbh_queue_index` 的语义） | 中 |
| 8 | TX flow | `rdd_tx_flow_enable(port+1)`、`wan_flow_source_port=port+1`:2055,2105 | port4=vport5 → flow source 5（若沿用 M8 vport=port+1 口径） | 小（取决于 #9） |
| 9 | flow/vport 表 | `flow_maps`:2543-2554 以 RDPA emac 口径把 flow295→vport1、flow287→vport5；`init_flow_vport`:3790 会覆盖 CFE 表（CFE 实测：flow295→vport4、287→vport0、289→1、291→2、293→3，`M8-lan1-5g-recon.md` §2） | 二选一：**(a)** 不改 flow 表（`init_flow_vport` 跳过/只写需要的），用 CFE 的 flow295→vport4，并把 netdev `port_from_vport` 特判 vport4→port4（但这与现 LAN3 用 vport4 冲突）；**(b) 推荐**：统一 M8 口径 `vport = port+1`，flow 表改为 `{295→LAN4_VPORT(5), 289→LAN1(2), 291→LAN2(3), 293→LAN3(4), 287→LAN0(1)}`，`port_from_vport` 加 `vport5→4`，`init_flow_vport` 按新表重写 5 条 flow | 中（5 行表 + 2 处映射 + 复核 netdev `w->vport`） |
| 10 | RX/TX 的 BBH 实例 | `xfi_probe` 读 `BBH_TX_ADDRS[4]`/`BBH_RX_ADDRS[4]`；M9 文档推实例4 | 待 P0 只读确认（`bbh_id_e`：XLMAC1_0=**0** → 实例0；XLMAC0_0=4）；若为 0 则 probe 扩 `[0]`，且如需碰 BBH 配置必须用实例0，避开 CFE host-ring 使用的实例 | 中（先测后定） |
| 11 | RX vport→port 过滤 | `xrdp_m3_netdev.c:204-210,443-450` | 加 vport5→4；`nd_lport_mask` 允许 bit4 | 小 |
| 12 | `tx_setup` 掩码/循环 | `:2160` `& 0x0e`、`:2166` `i=1..3`；校验 `:10864` | 允许 bit4：`& 0x1e` 或显式端口表；循环 0..4（按掩码跳过） | 小 |
| 13 | netdev ulid/MAC | `ulid_map[4]={0,4,3,2}`:487；`nd_mac` 仅 lport1:501 | 增第 5 项（port4 对应 5G MAC 的 kerSys ULID，`[未决]`）；如需 MAC 覆写扩展 | 小 |
| 14 | DTS / board.d / 自启 | 见 §3.4 | 只需网络配置：`m3lan4` 加入 LAN bridge；`netdev_mode=1 nd_lport_mask=0x10`；模块自启参数 | 小 |
| 15 | 寄存器窗口 | M8 用 `bcm_io_block_address[LPORT_IDX]`（`xfi_probe:7059`）；读 `+0x2000/+0x4000/+0x5400` | 确认 LPORT 映射 ≥0x6000（M9 DTS 为 `lport 0x80138000 size 0x6000`；M8 由 `bcm_support` 映射，`[未决] U10`） | 只读确认 |

> 不需要改：`bcm_lport_phys.ko`、`bcm_support_probe`、`bdmf_probe`、`rdpa_gpl_probe`、`rdpa_core_probe` 的源码/编译选项；`lport_mux_init`/`msbus_init`/`xlmac_init`/`serdes_init` 已按 `prt_mux_sel[]` 自动处理 port4。
>
> 注意 `mac_drv_lport` 的 `lport_init.prt_mux_sel[]` 是**静态数组**（`mac_drv_lport.c:40`）：
> 需要哪些口存活，就要在这次 load 里对哪些口调 `mac_dev_add`；只调 port4 时其余口为 `PORT_UNAVAIL(0)`，
> `lport_mux_init` 会把 0..3 置 EGPHY(0)、4..7 置 SERDES?—不对：`gport_sel_4..7 = SERDES?1:0`，port4 为 XFI→`1`，
> 其余 5..7 为 `0`（RGMII）；最终 LPORT_CNTRL = `0x210`（bit4 gport_sel_4=1、bit9 p4_mode=1），与 CFE 观测值一致
> （`M8-lan1-5g-recon.md` §2.1：p4 时 CFE 读 0x210）。若同时要 LAN1..3，就按端口给 mux：`port1..3=PORT_GPHY`，其余 UNAVAIL。

---

## 2. EXT3/Blackfin 固件上传的真实触发（必答）

### 2.1 触发链（源码）

1. `phy_drivers_set()`（`phy_drv.c:113-168`）把 `phy_drv_ext3`（`-DPHY_EXT3` 已开）注册进 `phy_drivers[PHY_TYPE_EXT3]`。
   仅注册**不会**上传固件。
2. `phy_dev_add(PHY_TYPE_EXT3, 0x1e, priv)`（`phy_drv.c:341-382`）→ `_phy_dev_add`（`phy_drv_ext3.c:3580`）
   → `enabled_phys |= 1 << 0x1e`（= `0x40000000`）。
3. `phy_driver_init(PHY_TYPE_EXT3)`（`phy_drv.c:102-111`）→ `phy_drv_ext3.drv_init = _phy_drv_init`（`phy_drv_ext3.c:3576-3598`）
   → 打印 `EXT3: clause-45 only ... enabled_phys=0x%08x` → **`_phy_cfg(enabled_phys)`**（`phy_drv_ext3.c:3458-3575`）。
4. `_phy_cfg()`：
   - `if (!enabled_phys) return 0;`（`:3458` 起）；
   - 打印 `Detecting BCM848xx PHYS... (enabled_phys=...)`，用 `_bus_read_all(enabled_phys, devad 0x01, reg 0x0002/0x0003)`
     匹配 `phy_desc[]`（`phy_drv_ext3.c:82-116`，含 `{0x3590, 0x5085, "54991L B0", &blackfin_b0}`）；
   - 打印 `Loading firmware into detected phys...`，对匹配的 0x3590 **无条件**调用 `_firmware_load_blackfin(phy)`（`:2662+`）；
   - **`bgw_lport_phy_init`（默认 0）不是闸门**：只影响 :2722/:3470 的打印文案，`_phy_cfg` 内没有 `if (bgw_lport_phy_init)` 分支
     （全文件 grep 仅在注释 `:270`、打印 `:2722/:3470` 出现）。
     所以 **p65 的 `phy_init=0` 仍 PASS 固件加载**（`board-p65.log:1111` `EXT3-PARAM ... skipreset=0 phy_init=0`，
     紧接 `:1275-1279` `EXT3-CMD 0x8017/0x8001/0x802e/0x8008/0x8009 status=0x0004 polls=0 PASS`）。
5. `_firmware_load_blackfin()` 的参数分支（`phy_drv_ext3.c:2662+`, `:2275`, `:2436`）：
   `if (bgw_bf_seq >= 1) { v_load_5499x(phy); goto Exit; }`
   `if (bgw_bf_order >= 3) { _bf_vendor_seq(phy, phy_addr); goto Exit; }`
   默认 `bgw_bf_order=3`（`:1398` 注释 "2 = old mixed sequence, 3 = vendor load_5499x (@0x46f4f0)"；
   对应 `bgw_bf_local_dev=0x1e`、`bgw_bf_skipreset=0`、`bgw_bf_start=-1`、`bgw_bf_tgt=0`、`bgw_bf_delay_ms=100`、`bgw_bf_upaddr_mode=1`、
   `bgw_bf_release=0x8000`、`bgw_bf_dp_lo/hi=0x4190/0x4192`，`:276-329,1368-1463`）。p65 走的也是默认值。
6. 上传后的 `_phy_init`（`phy_drv_ext3.c:1168-1243`，由 `phy_dev_init()` 调）：
   复位/清中断 → `_phy_set_mode(1)` → `_phy_idle_stuffing_mode_set(mii_type == PHY_MII_TYPE_XFI)` → auto-mdix/wirespeed/pair-swap →
   `switch (mii_type) { SGMII→1000; HSGMII→2500; XFI→10000; }` → `_phy_speed_set(FULL)`。
   因此 **必须先把 `phy->mii_type = PHY_MII_TYPE_XFI`**（值 7，见 `phy_drv.h:79-88`），否则按 GMII 处理 →
   LAN 侧只当 1G/EGPHY 初始化，`_phy_read_status` 也不会给 2.5G/5G 状态。
7. 读状态 `_phy_read_status()`（`phy_drv_ext3.c:865-926`）走 C45 `dev30` 状态寄存器，得到 `phy->link/speed/duplex`；
   这是 M8 `xrdp_m3_lport_link_cfg()` 的前置（`:5066` 要求 `phy->link`）。

### 2.2 C45 访问（MDIO addr 0x1e）

- 框架路径：`bus_drv_6858.c:44-66` 的 C45 回调 → `lport_mdio45_rd/wr(phyid, devid, addr, data)`（`lport_mdio.c:1007-1074/1077-1143`）。
  该文件的 `lport_mdio45_rd` 原型与已用地址见 `lport_mdio.c:364-366`：`lport_mdio45_rd(0x1e, 0x01, 0x0002/0x0003, ...)`（PHY_ID1/2）。
  这是 **clause-45**：`prtad=0x1e`（30）、`devad=0x01`（PHY ID）、`devad=0x1e`（30，厂商/状态寄存器）。
- 当前 M8 里的裸读探针：`xrdp_m3_xfi_c45_rd()`（`xrdp_m3_probe_main.c:6950-7044`）直接操作 `LPORT + 0x5400`（MDIO CMD）/
  `+0x5404`（MDIO CFG）：临时置 `cfg` 的 `free_run_clk_enable`(bit13)=1、`mdio_clk_divider`(bits11:4)=12、`mdio_clause`(bit0)=0(C45)，
  发 C45 地址相（op=0）+ 读相（op=3, `(3u<<26)`），轮询 `START_BUSY`(bit29)，清 sticky FAIL(bit28 W1C)，**退出恢复原 CFG**（`:6965-7042`）。
  已读：`0x1e/dev1 reg 0x0002,0x0003,0x0000`（ID/control）与 `0x1e/dev30 reg 0x400d/0x4037/0x400e/0x4005`
  （link/speed 状态、cmd 接口状态、change/strap、cmd code）（`:7322-7328`）。
- **注意**：`xfi_probe` 的裸 MDIO 写 CFG 与框架 `phy_driver_init(EXT3)` 的 MDIO 访问不能并发；P1 之后不要再调 `xfi_c45_rd`
  （或在调前确认 PHY 框架未在访问）。`xfi_probe` 的 CFG 恢复是字节还原的（`:7040-7042`）。

### 2.3 已实测证据（p65 日志，`port/owrt-test/logs/board-p65.log`）

- `:1020`?（enet 侧）`EXT3 ... enabled_phys=0x40000000` → 地址 30 位被置；
- `:1096` 匹配 `54991L  B0 0x3590:0x5085`；
- `:1099-1102` `Blackfin B0` 固件版本 `v01-00-12-2019-06-06`、`294720` bytes / `73680` words；
- `:1111` `EXT3-PARAM order=3 ... skipreset=0 phy_init=0`（默认参数下的触发）；
- `:1275-1279` `EXT3-CMD 0x8017/0x8001/0x802e/0x8008/0x8009 status=0x0004 polls=0 PASS`；
- `:1248` `port_init ... phy_dev_init rc=0`；最终 `eth1`（port4/XFI）注册成功。
- 对照 CFE 侧的同类流程（`p180d` 日志 `:466-501`）：`MDIO! MSBUS! SERDES! XLMAC! QGPHY! RGMII! LED!` → `Detecting BCM848xx PHYS...` →
  `Loading firmware into detected phys...` → `TIMEOUT 0x8014 / 0x8009`（CFE 无 FW 文件时失败；Linux 侧带固件镜像故 PASS）。

### 2.4 M8 当前缺口 → 最小补齐

- 现状：`xrdp_m3_phy_drivers_init()` 只 `phy_driver_init(PHY_TYPE_6858_EGPHY)`（`:4947`），`xrdp_m3_phy_bringup()` 固定 EGPHY
  `addr=port+1`；`phy_drivers_set()` 虽已把 EXT3 注册进 `phy_drivers[]`，但**无 `phy_dev_add(EXT3, 0x1e)`**，`enabled_phys` bit30 未置，
  即使调 `phy_driver_init(EXT3)` 也会在 `_phy_cfg` 首行 `if (!enabled_phys) return 0` 退出（`phy_drv_ext3.c:3458`）。
- 需要的最小顺序（**顺序不能反**）：
  1. `phy_drivers_set()`（已有，`xrdp_m3_phy_drivers_init` 里）
  2. `phy_dev_add(PHY_TYPE_EXT3, 0x1e, NULL)`（失败则 `phy_dev_get(PHY_TYPE_EXT3, 0x1e)` 兜底）
  3. `phy_driver_init(PHY_TYPE_EXT3)` → `_phy_drv_init` → `_phy_cfg` 扫描+上传固件
  4. `phy->mii_type = PHY_MII_TYPE_XFI; phy->meta_id = 0x1e | (13u<<23);`
  5. `bus = bus_drv_get(BUS_TYPE_6858_LPORT); phy->phy_drv->bus_drv = bus;`
  6. `phy_dev_init(phy)` → `_phy_init`（XFI→10000/FULL）
  7. `phy_poll` / 异步 watcher → `xrdp_m3_link_cfg_retry(4, dev, phy)`
- 注意：`phy_driver_init(PHY_TYPE_EXT3)` 扫描的是 `enabled_phys` 里所有已 `add` 的地址；**切勿重复调用**（会二次上传固件，PHY 只能掉电恢复）。
  建议 `xrdp_m3_phy_drivers_init()` 扩展为：`phy_drivers_set()` → `if (lport_ports & BIT(4)) { phy_dev_add(EXT3,0x1e); phy_driver_init(EXT3); }`；
  `xrdp_m3_phy_bringup()` 按端口分派（port4 走 EXT3/XFI，0..3 保持 EGPHY/GMII），并改为返回后不再重复 `phy_dev_add`。

---

## 3. 分步实施计划（供 P0 只读实测 → P1/P2/P3 改码）

> 写域（全部在 M8 树）：`port/xrdp/xrdp_m3_probe_main.c`、`port/xrdp/xrdp_m3_netdev.c`（+ `.h` 如需）、
> DTS/board.d 仅 P3 动（若 P3 在 immortalwrt 树，写域为 `target/linux/bcmbca/...` 对应 DTS 与 `package/base-files/files/etc/board.d/02_network` 等）。
> **禁止**改 `port/drivers/`、`bcm_lport_phys.ko`、`bcm_support_probe`、`rdpa_*`；**禁止**改 `port/enet`。

### 3.1 P0：只读实测（先做，0 写寄存器，产出决策表）

用当前镜像 `insmod xrdp_m3_probe.ko stage=4 xfi_probe=1`（或 `stage=3` 后再打 `xfi_probe`，见参数约束 `:10854-10866`；
`xfi_probe` 自身只读+MDIO CFG 暂存还原，`:6935-7044`）。若端口上电/时钟未就绪，先按现有 `stage=2` 流程（BPCM）后用 `stage=4`。

| 序 | 读（寄存器/来源） | 期望/判据 | 失败假设 |
|---|---|---|---|
| R1 | `LPORT + 0x4000`（`LPORT_CNTL`） | `gport_sel[4]=1`、`p4_mode=1`（bit9）、`gport_sel[0..3]=0`（EGPHY）；整值预期 `0x210`（CFE 实测） | 不匹配 → mux 被覆盖/未映射；读回 0 → LPORT 窗口/时钟问题 |
| R2 | `LPORT + 0x2000` XLMAC4：CTRL `+0x00`、MODE `+0x08`、TX_CTRL `+0x20`、RX_CTRL `+0x30`、RX_MAX `+0x40`、CONF_HI `+0x5204` | 读得到非 0；MODE speed=10G/XGMII（`lport_speed_to_xlmac(10G)=4` 对应字段）或 CFE 留下的值 | 全 0 → 窗口/时钟未开；MODE 非 10G→ mux 或 `xlmac_init` 未覆盖到 port4 |
| R3 | LPORT MDIO C45：`0x1e/dev1 reg2=0x3590, reg3=0x5085`；`dev30 0x400d` link/speed、`0x4037` cmd if status、`0x400e`、`0x4005` | ID 必须 0x3590/0x5085；`dev30 0x400d` 反映链路/速率（2.5G/5G，具体编码见 `phy_drv_ext3.c:865-926`） | ID 读失败/全 F → C45 时钟/复位/上电、SerDes lane 未点（`serdes_access.c:477-484`）；或 MDIO CFG 被改 |
| R4 | **`BBH_TX0` (`0x82d00000`) 与 `BBH_TX4` (`0x82d10000`)**：`DDRCFG/RNRCFG1/RNRCFG2/DDRTMBASEL/DFIFOCTRL/PDBASE/PDSIZE`；**`BBH_RX0` (`0x82d02000`) 与 `BBH_RX4` (`0x82d12000`)**：`ENABLE`/`normal_viq`/`excl_viq` | 在 `data_path_init`（stage3）之后两者都应有配置（`data_path_init.c:612-626,980-1090` 循环 bbh 0..7）；**重点看 `bbh_rx_cfg` 的 `normal_viq = (bbh==0\|\|4) ? 4-bbh : bbh`（`:482-496`）** 与 `bbh_tx_init` 的 `task = LAN0 + (4-bbh)`（`:1027-1033`）：若 port4 走实例 0 还是 4，按 M9/p65 的 task/RNR 字段（`RNRCFG1/2`、`RRNCID`/`TASKNUM`）对照 `rdd_init.c:223-290` 的线程目标 | 若 `BBH_TX0` 有配置而 `[4]` 全 0（或相反）→ 写错实例会打坏在用的 BBH；**未确认前禁止写 BBH_TX/RX** |
| R5 | DS schedq（`core0+0x1800`，160 项×8B）：q160（`schedq[0]`）与 q164（`schedq[4]`）的 raw 8B、`bbh_q`、`enable`、`quantum` | CFE 期望：q160→被某 `sched` 绑定、`bbh_q=4`、quantum 非 0；q164→`bbh_q=0`；且 **当前 CFE host CPU_TX ring 的 `first_level_q` 不应是 q160**（若是，需先确认） | 若 q160 已被 host ring 占用 → 需改换 q 或先确认 host ring 未用 q160（M8 现用 q161 已验证不冲突，q160 是唯一风险点） |
| R6 | RX flow 表（M9 方法）：`RX_FLOW[287/289/291/293/295]` | 当前 CFE 值：`287=0x0000(vp0), 289=0x0800(vp1), 291=0x1000(vp2), 293=0x1800(vp3), 295=0x2000(vp4)` | 若被 M8 `init_flow_vport` 改过（vport 值不同）→ 记录，P2 统一 |
| R7 | QM 队列 q160..163（`PDFIFO`/`QM` 配置）、`rdd_tx_flow` 表 `0x82241e00` `flow[0x100\|1..5]` | 确认 q160 当前状态、tx flow 5 是否存在/可用 | flow 5 不存在/越界 → 改用其他 tx flow 或只做 RX 方向验证（`[未决] U4`） |
| R8 | 主机侧链路：LAN1(5G) 口接 2.5G/5G 对端（或 1G 对端）；看 `dev30 0x400d` link 位、`XLMAC4` link 状态 | 有 link 时 `phy->link=1`；无 link 时先解决 SerDes/PHY 上电 | 无 link → 检查 `serdes lane` 上电/复位（`bgw_bf_skipreset` 等）与对端能力 |

**上板判定信号（P0 结束）**：R1=`0x210` 形状、R2 非 0、R3 ID=`3590/5085` 且 `dev30` 状态可读、R4 确定 port4 的 BBH 实例号
（0 或 4）与 `normal_viq` 预期、R5/R6/R7 给出 q/vport/txflow 的当前值。任何一项读回 0/超时 → 停在该步排查，不进入写阶段。

### 3.2 P1：只起 link（最小写，先不接 netdev）

改码（只动 `xrdp_m3_probe_main.c`）：
- `:1085-1086`：`XRD_LPORT_PORT_NUM 5`、`XRD_LPORT_PORTS_MASK 0x1f`；`:1171-1172,1319` 数组 `[5]`；
- `:5244-5260`：per-port mux 表（0..3=`PORT_GPHY(8)`、4=`PORT_XFI(7)`），`mac_dev_add(LPORT, i, mux[i])`；
- `:4940-4948`：`xrdp_m3_phy_drivers_init()` 增加 EXT3：当 `lport_ports & BIT(4)` 时
  `phy_dev_add(PHY_TYPE_EXT3, 0x1e, NULL)`（或 `phy_dev_get`）→ `phy_driver_init(PHY_TYPE_EXT3)`；
- `:4951-5015`：`xrdp_m3_phy_bringup()` 分派——port4：`PHY_TYPE_EXT3`、`addr=0x1e`、`mii_type=PHY_MII_TYPE_XFI`、
  `meta_id=0x1e | (13u<<23)`（`MAC_IF_XFI`，`boardparms.h:1008`）；其余口保持 EGPHY/GMII/`port+1`；
  去掉对 `phy_dev_add` 的重复调用（EXT3 已在 `drivers_init` 里 add+init；port4 只需 `phy_dev_get` + 设置 mii/meta/bus + `phy_dev_init`）；
- `:5039-5050`：`xrdp_m3_mac_speed_from_phy()` 已支持 2500/5000/10000，无需改；
- `:5323-5369` `link_cfg` 循环现有逻辑即可跑 port4（`xrdp_m3_lport_link_cfg` 用 `phy->speed` 覆盖 cfg；注意
  `port_lport_cfg_set` 对 `speed=2500/5000` 的行为见 `mac_drv_lport.c:120+`：XFI 口 XLMAC 固定 10G/XGMII，`cfg_set` 是否被
  `lport_set_port_configuration` 再改速率需 P1 日志确认——如果不一致，`link_cfg` 对 port4 跳过 `cfg_set`，仅 `enable`）。

boot 参数（示例）：`stage=3 lport_ports=0x10 phy_init=1 link_cfg=1 phy_poll=1 phy_wait_ms=5000 netdev_mode=0 xfi_probe=1`（外加 M8 既有必需参数）。

**上板判定信号（P1）**：
- dmesg 顺序：`mac_dev_add(... GPHY/XFI ...)` → `lport: mac_driver_init(LPORT) rc=0` 且日志中 `lport_init_driver` 打印的
  `MDIO!/MSBUS!/SERDES!/XLMAC!` 通过 → `EXT3: clause-45 only ... enabled_phys=0x40000000` →
  `Detecting BCM848xx PHYS...` 命中 `3590:5085` → `Loading firmware ... Firmware version ...` → `EXT3-PARAM order=3 ...` →
  `phy_dev_init ... rc=0` → `EXT3` 读状态 → `LINKCFG port=4 ... rc=0`（或 `-EAGAIN` 后 watcher `Link Up`）；
- `xrdp_m3_xlmac_rx_max_size_read(4)` == `mtu_size`（`mac_dev_mtu_set` 对 XLMAC4 生效）；
- `dmesg | grep -i 'xrdp-m3: LINKCFG port=4'` 出现 `done rc=0`。
**失败假设**：① 传 `lport_ports=0x10` 被 `:10690` 校验拒绝（未改码）→ 改码；② `lport_init_driver` 在 `validate` 报
`Port X can't work in XFI`（mux 表错）；③ EXT3 `_phy_cfg` 不命中 0x3590（`enabled_phys` bit30 未置/`addr` 非 0x1e）；
④ 上传超时 `0x8014/0x8009`（MDIO C45 时序/PHY 未复位）；⑤ `dev30 0x400d` 无 link（SerDes lane 未点亮/对端不匹配）；
⑥ `link_cfg` 把 XLMAC4 速率改错（见上）。
**回滚**：`lport_init_driver` 不可逆（驱动自身注明 `lport init NOT reversible (reboot restores)`，`:5372` 注释）；P1 任何状态只需
**断电/重启复位**（`xrdp_m3_probe` 不写 flash/环境）；出现异常时 `rmmod xrdp_m3_probe` 停掉软件侧，仍靠重启恢复 LPORT/XLMAC/SerDes。
**风险**：`lport_mux_init` 会**一次写整个 LPORT_CNTRL**（`lport_drv.c:361-418`），若 mux 表漏掉在用的 LAN1(port1, `PORT_GPHY`)
会把它从 EGPHY 改掉——务必保证 `port1..3` 的 mux 与当前一致（或本次只带 `lport_ports=0x10`，此时 0..3 置 EGPHY 与 CFE 默认 0 一致）。
`mac_drv_lport` 的 `lport_init.prt_mux_sel[]` 为静态数组（`mac_drv_lport.c:40`），同一 load 内不要两次 `mac_driver_init`。

### 3.3 P2：TX/RX + netdev（`m3lan4`）

改码（`xrdp_m3_probe_main.c` + `xrdp_m3_netdev.c`）：
- `xrdp_m3_tx_port_setup_one(port)`（`:2085-2151`）：port4 的 `qm_q = drv_qm_get_ds_start() + (4 - 4)`? 按 CFE B0 swap：
  `q = qbase + ((port==4) ? 0 : (port==0) ? 4 : port)`，即 **port4 → q160**；`rdd_tx_flow_enable(port+1, rdpa_dir_ds, 1)`（port4→tx flow 5，`[未决] U4`）；
  `scfg.bbh_queue_index = port`、`rdd_basic_scheduler_cfg(dir_ds, sched=port, ...)`（P0 确认 sched 索引语义，CFE i=4）；
  `rdd_basic_scheduler_queue_cfg(dir_ds, sched=port, qm_queue_index=q, quantum_number=255)`（需读 schedq[0] 确认 quantum，`[未决] U3`）；
- `xrdp_m3_tx_setup()`（`:2153-2178`）：`mask = nd_lport_mask & lport_ports & 0x1e`（或 `0x1f`），循环遍历 0..4（跳过 0/4 的 `tx_port` 特判
  仍兼容）；
- `xrdp_m3_flow_maps[]`（`:2543-2554`）：采用 §1.3 #9 推荐方案 (b)：`{256+39, RDD_LAN4_VPORT(5), "port4/XLMAC1_0_RGMII(XFI)->LAN4"}`，
  `{256+33, RDD_LAN1_VPORT(2), port1}`、`{256+35, LAN2(3)}`、`{256+37, LAN3(4)}`、`{256+31, LAN0_VPORT(1), port0}`；
  并同步 `xrdp_m3_netdev.c:204-210`：`if (vport >= 1 && vport <= 5) return vport - 1;`（vport5→port4），及 `:443-450` 的
  `nd_lport_mask & (1<<port)` 检查自动生效；
- `xrdp_m3_netdev.c:172-175`：`nd_lport_mask` 校验允许 `bit4`（如 `0x1e` 或 `0x10`）；
- `:10864` 主校验：`if (!(nd_lport_mask & lport_ports & 0x1e))`（允许 port4）；
- `xrdp_m3_netdev.c:487`：`ulid_map` 扩为 5 项（port4 的 ULID，`[未决] U13`）；`:501` `nd_mac` 覆写是否扩到 port4 可选；
- 名称：`m3lan4`（`<nd_name><port>`，`:646`）。

boot 参数：`stage=3 lport_ports=0x10 nd_lport_mask=0x10 netdev_mode=1 phy_init=1 link_cfg=1 phy_poll=1 phy_wait_ms=5000`
（注意 `:10864` 要求 `nd_lport_mask & lport_ports & 0x1e` 非 0——改码后应包含 bit4；如暂不改该行，至少 `& 0x1e` 对 `0x10` 成立后即可）。

**上板判定信号（P2）**：
- `xrdp_m3: tx: ready port=4 vport=5 qm_q=160 bbh_channel=4 sched=4 quantum=255`（或按最终参数），`nd_lport_mask=0x10`；
- `xrdp_m3: netdev: ready ... ports=4`，`ip link` 出现 `m3lan4`，`U` 且 `LOWER_UP`；
- 主机侧 `ip neigh` 学到 `m3lan4` MAC（来自 `m3lan4` TX 的 ARP reply / 或主机 ping 后回显）；`ping -c5 <host>` 5/5；
- `rx_flow[295] dest=... vport=5`（diag dump `:5541-5542` 符合预期），M8 diag 计数器 `rx_pkts/tx_ok` 自增；
- `dmesg` 中无 `soft lockup`/`BUG`/`Unable to handle`/`RX/TX timeout`。
**失败假设**：① 包从 BBH 实例发到串口/别的端口 → BBH 实例假设错（应先按 P0 结果修正 `bbh_queue_index`/写路径）；② 主机
ARP 通但 ICMP 不回 → M8 TX 描述符 `vport/flow`/`wan_flow_source_port=5` 或 `rdd_tx_flow_enable` 没生效；③ RX 有帧但
netdev 丢 → `port_from_vport`/`nd_lport_mask`/`rx_mode` NAPI 路径；④ TX 环用错（host ring 与 port4 BBH TX 冲突）→ 见风险。
**回滚**：同 P1——`rmmod` + 重启恢复（不动 flash）；P2 不再增加写寄存器种类（只写 QM/scheduler/BBH 的软件表项，
且只在 `stage3` 的 `data_path_init` 后、已有 M8 做法之内）。

### 3.4 P3：收尾（DTS/board.d/自启，低风险）

- DTS：M8 使用 `bcm_io_block_address[LPORT_IDX]` 与 `BBH_TX_ADDRS` 软件重映射；若 XLMAC4/LPORT 窗口不够（P0 读 0 已排除），
  才需要扩 LPORT 映射（M9 参考：`lport 0x80138000 size 0x6000`）。先读当前 M8 树 DTS 再决定，**P0/P1 能读通就不动 DTS**。
- board.d `02_network`：目前（M9 树参考）以 `eth2` 是否存在分支设置 `lan=eth0 eth1 eth2` 或 `lan=eth0/wan=eth1`；
  M8 netdev 模式下接口是 `m3lanN`，需增加按 `m3lan1`/`m3lan4` 存在的分支把 `m3lan4` 加入 `lan`（以及 `99-bgw320-lan-ip` 的 `.77/.1` 逻辑），
  或由 `config interface` 手工指定；**先确认 M8 实际使用的 board.d 文件**（M8 树 = `immortalwrt/`，路径 `package/base-files/files/etc/board.d/02_network`，
  具体内容以 M8 树为准，`[未决] U14`）。
- 自启：`/etc/modules.d/` 或 `rc.local` 里 `xrdp_m3_probe` 参数固定为最终值；保持 `bcm_lport_phys` 在 `bcm_support_probe/bdmf_probe/rdpa_gpl_probe/rdpa_core_probe` 之后加载（现有 order 已满足：`port/rdpa-core/rdpa/rdpa_module.c`、`M8-netdev-phy.md` §2）。
- 文档：P0 实测值补进 `M8-lan1-5g-recon.md` / `m9-multiport-recon.md` §5（BBH 实例归属定案）。

### 3.5 各位点风险 / panic 禁区（总结）

1. **BBH 实例未知前禁止写 BBH_TX/RX**：写错实例 = 破坏在用 LAN1(port1) 或 CFE host TX ring 的队列/PD 配置（M8 依赖 `BBH_TX1` 搬运）。
   先按 P0 R4 用只读对比定案；即使确认，也只在 `stage3` 的 `data_path_init` 已配置好的实例上做最小改动。
2. **禁止重跑 `lport_init_driver`/`lport_mux_init`/`lport_serdes_init` 两次**（同一 load 内）：会重写整块 LPORT_CNTRL（8 口），
   可能把已通的 port1 从 EGPHY 改成别的；`mac_dev_add` 的 mux 表必须完整覆盖当前在用端口；不要直接调导出符号绕过 `mac_drv_lport`。
3. **禁止重复 `phy_driver_init(PHY_TYPE_EXT3)` / 重复固件上传**：Blackfin 加载需要 PHY 复位/上电周期，二次加载失败后只能板卡断电恢复；
   在 `xrdp_m3_phy_drivers_init`/`phy_bringup` 中保证只执行一次（可用 `phy_dev_get(EXT3,0x1e)!=NULL` 作为已 add 判据）。
4. **MDIO C45 裸读（`xfi_c45_rd`）不要与 PHY 框架并发**：它会临时改 `LPORT+0x5404`（CFG）；虽然会恢复原值，但若与
   `_phy_cfg`/`_phy_read_status` 交叉会打乱事务。P1 起只在 `stage4` 用 probe，`stage3` 时不要同时开 `xfi_probe`。
5. **QM q160**：写 q160（`rdd_set_queue_enable`/scheduler）前先确认当前 q160 不被 CFE host TX ring 使用（R5）；M8 现有 LAN1
   用 q161 已验证安全，q160 是 B0 swap 后唯一要碰的高风险队列。若冲突，回退到仅做 RX 方向或延后 TX。
6. **`xrdp_m3_lport_link_cfg(4,...)` 的 `mac_dev_cfg_set`**：可能把 XLMAC4 速度字段改写；XFI 口应保持 10G/XGMII
   （`lport_speed_to_xlmac(LPORT_RATE_10G)=4`，`lport_drv.c:153-178,220-300`），若 `cfg_set` 写 2500/5000 造成 XLMAC4 与 SerDes
   不匹配，P1 应跳过 port4 的 `cfg_set`（或先读 `lport_set_port_configuration` 对 SERDES 口的处理，`lport_drv.c:872-921`）。
7. **越界/错地址**：LPORT 窗口只到 `0x6000`（DTS/M9 参考）；`LPORT+0x5400` MDIO 与 `+0x2000` XLMAC4 都在内，切勿用
   未映射的偏移；`BBH_TX_ADDRS[i]` 只在 `>= ctx.xrdp_virt` 时可用（`xfi_probe:7110` 已有守卫）；`rdd_*` 索引必须在
   `XRD_QM_DS_MIN..MAX`(160..255) 与 flow 表范围内（现有 `:10848`/`:10690` 校验保留并扩展到 port4）。
8. **不可逆**：LPORT/XLMAC/SerDes 一旦初始化，`rmmod` 不能还原（驱动注释 `:5372`）；只有重启/断电（2 号机 HA 插座）复位。
   任何 P1/P2 改动后若需回到旧状态，直接重启回旧的 `xrdp_m3_probe.ko`（P1/P2 只改 ko，不改 flash）。

---

## 4. 未决清单（需 P0 只读实测 / 后续确认）

| ID | 未决项 | 影响 | 如何定案 |
|---|---|---|---|
| U1 | port4 的真实 BBH 实例号（0 vs 4） | 决定 TX/RX 读哪组地址、是否要碰 BBH 配置 | P0 R4：读 `BBH_TX0/4`、`BBH_RX0/4` 的 `DDRCFG/RNRCFG/PDBASE/PDSIZE/DFIFOCTRL` 与 `normal_viq`（`4-bbh_id`），对照 `data_path_init.c:482-496,1027-1033` |
| U2 | `rdd_basic_scheduler_cfg(dir_ds, sched=4, bbh_queue_index=4)` 的 sched 索引语义（CFE i=4 ↔ q160 的 sched 表项如何对应） | 决定 `tx_port_setup_one(4)` 传参 | P0 R5 读 schedq raw（q160 项）+ 对照 CFE `rdd_init.c:60-78` 与实测 q161（LAN1）的 schedq 项 |
| U3 | port4 的 quantum 是否为 255（CFE 配置值） | `basic_scheduler_queue_cfg` 参数 | P0 R5 读 q160 schedq 的 quantum 字段 |
| U4 | port4 的 tx flow 号（`rdd_tx_flow_enable(5)`?）与 `TX_FLOW`/`flow[0x100\|5]` 是否有效 | TX 是否通 | P0 R7 读 `0x82241e00` 与 `rdd_tx_flow` 表；M8 `:2085-2105` 对照 |
| U5 | flow/vport 策略选 (a) 沿用 CFE vport=4 还是 (b) M8 vport=5 | 改动面与 LAN3 冲突与否 | 推荐 (b)；P0 R6 记录当前 flow 表，P2 后读回确认 |
| U6 | `XRD_MAC_IF_XFI` 在驱动里没有定义：需新增 `(13u<<23)`（`boardparms.h:1008`） | `meta_id` | 源码确认：`MAC_IF_XFI` 仅见于 `boardparms.h`；M8 只有 `XRD_MAC_IF_GMII` `:4863` |
| U7 | `phy_drivers_set()` 被 M8 已调用一次（EGPHY 初始化）后，再 `phy_dev_add(EXT3)` + `phy_driver_init(EXT3)` 是否影响 EGPHY 状态 | 共存性 | 源码看 `phy_drv.c:113-168` 幂等；P1 日志确认 `PHY phy_drivers_set() rc` 与两次 `phy_driver_init` 无冲突 |
| U8 | EXT3 `_phy_read_status` 对 2.5G/5G 的 `phy->speed` 枚举（`PHY_SPEED_2500/5000/10000`）与 `xrdp_m3_mac_speed_from_phy()` 映射 | link_cfg 速度显示 | P1 日志；`phy_drv.h` 速度枚举 |
| U9 | `xrdp_m3_lport_link_cfg` 对 port4 的 `mac_dev_cfg_set(speed=2500/5000)` 是否会改 XLMAC4 速率字段（XFI 应固定 10G/XGMII） | XLMAC4 与 SerDes 速率匹配 | P1 日志对比 `XLMAC4 MODE` 写前后；必要时 port4 只 `enable` 不 `cfg_set` |
| U10 | M8 里 `bcm_io_block_address[LPORT_IDX]` 的映射窗口是否覆盖 `+0x5400`（0x6000） | 裸 C45 probe / XLMAC4 可读性 | P0：读 `+0x4000/+0x5400` 是否成功（0xffffffff/总线错=未映射）；M9 参考 DTS `size 0x6000` |
| U11 | SerDes lane 锁定/状态读取方法（`lport_get_port_status(4)`/`merlin_get_status`、`lport_get_port_link_status`）及是否需要它 | 诊断（EXT3 自身用 C45 状态） | 只读 dump `lport+0x2000/0x4000`、`lport_get_port_status`（`lport_drv.c:1200-1295`） |
| U12 | 默认 `bgw_bf_order=3` + 默认 skipreset 在 M8 路线（非 enet）是否也能让 54991L 达到 link（p65 是 enet 成功） | EXT3 固件/链路 | P1 `/sys/module/bcm_lport_phys/parameters/` 读 `bgw_bf_*` 实际值 + `EXT3-CMD ... PASS` 日志 |
| U13 | port4（5G LAN1）的 MAC/ULID：`ulid_map[4]` 应填何值、`kerSysGetMacAddress` 对 ULID 5/4 的返回 | `m3lan4` MAC 地址 | 查 `xrdp_m3_nd_get_mac`（`:494-520`）/ `ulid_map={0,4,3,2}`（`:487`）；p65 参考 `base 20:78:52:c9:7d:37 count 10`；P2 直接看 dmesg |
| U14 | M8 实际 DTS 与 board.d 文件路径/内容（本报告按 M9 树对照）；M8 是否已有 `m3lanN` 分支 | P3 工作量 | 列 M8 树 `immortalwrt/target/linux/bcmbca/` DTS 与 `package/base-files/files/etc/board.d/` |
| U15 | `xfi_probe` 未读 `BBH_TX0/RX0`；需补 `[0]` 对比 | P0 决策 | 修改 probe 增加 `[0]` 只读打印（不改语义），或单独读寄存器 |
| U16 | 5G/2.5G 对端能力与协商：外壳 LAN1(5G) 标称 5G，54991L 支持 2.5G/5G；主机网卡是否 2.5G/5G 或可回落到 1G | 实测速率判定标准 | 上板对端能力确认；`dev30` speed 字段 |

---

## 5. 证据索引（文件:行 摘要）

- **M8 驱动** `port/xrdp/xrdp_m3_probe_main.c`：端口常量 `:1085-1088`；数组 `:1171-1172,1319`；TX 帧 `:2030-2077`；
  TX 队列表 `:2085-2151`；`tx_setup` `:2153-2178`；`init_tables` `:2501-2535`；`flow_maps` `:2543-2554`、`vports` `:2556-2559`；
  `init_flow_vport` `:3790-3860`；`mac_dev_init/cfg_set` `:4794/4823`；`XRD_MAC_IF_GMII` `:4863`；
  `phy_drivers_init` `:4940-4948`；`phy_bringup` `:4951-5015`；`xlmac_rx_max_size_read` `:5025-5037`；
  `mac_speed_from_phy` `:5039-5050`；`link_cfg` `:5058-5112`；`link_cfg_retry` `:5115-5132`；`watch_workfn` `:5134+`；
  `watch_start` `:5193+`；`lport_bringup` `:5224-5390`；`lport_ports` 校验 `:10690`；`netdev` 校验 `:10854-10866`；
  `xfi_probe` 常量/helper/主函数 `:6936-6941,6950-7044,7057-7328`；`bcm_misc_xfi_port_get` `:1074,1477`。
- **netdev** `port/xrdp/xrdp_m3_netdev.c`：`nd_lport_mask` `:65`；校验 `:172-175`；`port_from_vport` `:204-210`；
  `start_xmit` `:296`/调用 `xrdp_m3_tx_frame_port` `:340`；RX 映射 `:443-450`；`ulid_map` `:487`；`nd_mac` `:501`；
  名称 `:646`（`<nd_name><port>`）。
- **PHY 框架** `port/drivers/phys/phy_drv.c`：`phy_driver_set:82`、`phy_driver_init:102-111`、`phy_drivers_set:113-168`、
  `phy_drivers_init:170-191`、`phy_dev_get:298-330`、`phy_dev_add:341-382`。
- **EXT3** `port/drivers/phys/phy_drv_ext3.c`：`phy_desc` 表 `:82-116`（`0x3590/0x5085 → blackfin_b0`）；`bgw_bf_*` `:276-329,1368-1463`；
  `_phy_init:1168-1243`；`_firmware_load_blackfin:2662+`；`v_load_5499x:2275`；`_bf_vendor_seq:2436`；
  `_phy_cfg:3458-3575`；`_phy_drv_init:3576-3598`；`_phy_dev_add:3580`；`phy_drv_ext3:3600-3630`；`_phy_read_status:865-926`。
- **总线/C45** `port/drivers/phys/bus_drv_6858.c:44-66`；`port/drivers/lport/lport_mdio.c:364-366,1007-1074,1077-1143`。
- **LPORT/SerDes** `port/drivers/lport/lport_defs.h:49-50,78-90`；`lport_drv.c:100-152,153-178,220-300,303-358,361-412,739-778,780-850,872-921,1200-1295`；
  `serdes_access.c:477-496,498-560`；`merlin_direct_access.c:232+,673,683-692`；`port/drivers/phys/mac_drv_lport.c:40,56-67,82-118,324-331,342-353,389-408`；
  `port/drivers/Makefile:12,22`。
- **头文件** `kernel-4.1.45/kernel-include/shared/opensource/include/drv/phys/phy_drv.h:79-112`；`.../include/bcm963xx/boardparms.h:1004-1008`（`MAC_IF_XFI=(13<<23)`）。
- **CFE/数据面** `CFE-0034-source/sdkroot/rdp/projects/XRDP_CFE/drivers/rdd/rdd_init.c:60-78,82-90,95-100,223-290`；
  `.../XRDP_CFE/drivers/rdp_subsystem/BCM6858/rdp_platform.h:136-152`；`.../rdd_data_structures_auto.h:7222-7243`；
  `port/rdpa-core/rdp_subsystem/data_path_init.c:467-570,612-626,980-1090`（`normal_viq 4-bbh` `:482-496`、thread swap `:1027-1033`）。
- **日志** `port/owrt-test/logs/board-p65.log:1096-1113,1275-1279`（EXT3 链接：ID/FW/EXT3-CMD PASS）；
  `port/owrt-test/logs/board-p180d.log:456-501`（CFE `MDIO!/MSBUS!/SERDES!/XLMAC!` → 固件 TIMEOUT）；
  p180d `:398,467` SERDES 打印；p65 `:1002,1020`（EXT3、enabled_phys）。
- **M8/M9 文档** `docs/plans/M8-lan1-5g-recon.md` §2–§5；`docs/plans/m9-multiport-recon.md` §5（flow/q/vport 表、BB_ID 交叉未决）；
  `docs/plans/M8-WRAPUP.md`；`docs/plans/M8-netdev-phy.md` §2–§5（路线 A/B、T6、EN1）。
