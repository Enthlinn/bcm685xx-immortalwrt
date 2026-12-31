# M8 PH3/T3 多口队列抽象 与 ND1/T4 薄 netdev 接入 br-lan 设计

- 状态：静态设计草案（本轮**不改源码、不构建、不上板/串口/HA/TFTP**；唯一写出文件为本文件）
- 基线快照：`port/xrdp/xrdp_m3_probe_main.c` sha256 `687325b5…`，10067 行（本轮读取/核对时刻）；本文行号均指该快照；若后续 DP3/C4 改动 main.c，行号会漂移，以函数名+符号为准。
- 证据口径：`[高]` = 本轮直接读到的代码/日志/配置；`[中]` = 代码或报告推断，缺少板测闭环；`[低]`/`UNKNOWN`/`TODO` = 未验证或需补测。
- 输入：`docs/plans/M8-PLAN.md` §0/§3/§5；`port/xrdp/analysis/m8-phy-static.md` §2/§4/§5/§6；`port/xrdp/analysis/m8-sa-feed-static.md` §4/§5/§6；`docs/plans/M8-b1-results.md` §3；`port/owrt-test/logs/p152*`、`p153*`；`port/owrt-test/p152-build.txt`、`p155-build.txt`；`immortalwrt` 内核 `.config`/`Module.symvers`；`port/support/bcm_mac.c`、`port/enet/*`、`port/xrdp/gen-src/rdp_subsystem/*`。

---

## 0. 结论速览（给评审先看）

1. **PH3/T3 最小形态**：保留 `xrdp_m3_probe_main.c` 现有的“共享 RX ring”数据面，新增按 lport（0..3）索引的 per-port 状态（TX 状态、link、vport、netdev 指针、统计），把 `xrdp_m3_tx_setup()` / `xrdp_m3_tx_frame()` / `xrdp_m3_tx_rx_reply()` 从单例外改成按 port 参数化；RX 仍走 **共享 ring3（必要时 ring4）**，在 RX 路径按 `info->vport` 分发到 lport/netdev。**M8 不做每口物理独立 ring。** `[高/中]`
2. **RX 分发主键用 `info->vport`，不是 `src_port`、不是 q256/q268**。实测 LAN1：`vport=2(LAN1) src_port=43 reason=16`（p152/p153）；`vport 2..4 → lport 1..3`（`xrdp_m3_flow_maps[]`，main.c:2429-2439）。`q268/q256` 是诊断对象且在 p152/p153 不同阶段翻转（p152 q268=`0x909`/q256=`0x101`；P139 快照 q268=`0x0`；p153 又反向），不能当路由依据。`[高]`
3. **ND1/T4 形态**：**每个启用的 lport 一个单队列 netdev**（不是单一多队列 netdev），名字建议 `m3lan<lport>`（`m3lan1..3`），避免与 stock `eth0/eth4/...` 冲突；br-lan 测试时把 `m3lan1`（后续 2/3）作为 bridge port。**每个 RX ring 一个共享 NAPI**（挂在首个启用的 netdev 上，open 引用计数），IRQ 硬处理只 `napi_schedule`；不启用任何 checksum/GSO/GRO offload。`[高/中]`
4. **已核实的硬约束/坑**：
   - `tx_frame` 当前强制 `len 60..512`（main.c:1983），netdev 需要 1518/1522，**必须放开上限**；p152 日志确认 `fpm_buf_size=2048`（`p152-insmod-console.txt:48,154`），FPM 单 token 可容纳 1522；>512 的 TX 路径尚未实测。`[高/中]`
   - 短帧（ARP 42 字节）必须补齐到 60 再进 `tx_frame`（`tx_frame` 下限 60；现有 auto-reply 自己补 60）。`[高]`
   - `desc.lan` 是 **1-bit 布尔**，不是端口号；LAN 全为 1 正确。真正按口的是 `wan_flow_source_port = lport+1`、`first_level_q = qm_q`（rdd_data_structures_auto.h:10685-10767；main.c:1995-2001）。**修正 m8-phy-static §4.2 中“按 vport 设置 desc.lan”的表述**。`[高]`
   - 共享 ring3 的 feed 重填依赖 `recycle_rings=1` 才创建 feed kthread/IRQ（main.c:4005-4109、4112-4195）；netdev 默认保持 `ring34=1 recycle_rings=1 feed_entries=2048`。`[高]`
   - 内核 `CONFIG_BRIDGE=y`（built-in，非模块；`.config:1153`），initramfs 有 busybox `ip/brctl/ping` 和 `netifd`，但 p152/p153 initramfs 与本树 `immortalwrt/files` 均**没有 `/etc/config/network`**；stock oracle 的 `br-lan` 只含 `eth0`。因此 Stage C 先由 runner 用 `ip` 临时建 br-lan，不依赖 UCI。`[高]`
   - p152 的 multi-port 只证明 `mac_dev_add/enable` 4 个 handle（PHY 关闭），**不能证明 LAN2/3 PHY/link**；p153 只启 `lport_ports=0x2`（仅 LAN1）且 LAN1 的 link up 是异步 watcher 完成的（stage3 complete 早于 link up）。`[高]`
5. **容量**：p152 ELF 余量仅 35,844 B；p155 改嵌 `strip --strip-debug` 后的 ko（1,611,344 B，保留 `.symtab/.strtab`），repack slack 4,880,388 B。**后续以 p155 为构建基线**；未 strip 的 p155 ko 6,522,216 B 会超容量约 30 KB。`[高]`（p155 板测结果不在 `M8-b1-results` 中，p155 同时被 B3 占用；勿把构建成功当板测通过）。

---

## 1. 现状、映射与已证实边界

### 1.1 端口映射表（静态 + 实测）

| lport（`XRDP_LPORT_PORT_NUM=4`，0..3） | 逻辑名/flow | vport | 物理 PHY（boardparms） | stock 标签（`bp_ulPhyId*`） | 证据/状态 |
|---|---|---|---|---|---|
| 0 | LAN0，flow 256+39=295（BB_ID 39） | 1 | EGPHY addr1，GMII | `PhyId0→eth0` | port0 有 WAN/ONT 分歧，M8 **不动**；`[高]`（不做） |
| 1 | LAN1，flow 256+33=289（BB_ID 33） | 2 | EGPHY addr2，GMII | `PhyId1→eth4` | **host LAN1 已证实**：LPORT1/vport2/addr2；p147/p152/p153 `[高]` |
| 2 | LAN2，flow 256+35=291（BB_ID 35） | 3 | EGPHY addr3，GMII | `PhyId2→eth3` | 源码+boardparms 推断，**未逐口板测** `[中]` |
| 3 | LAN3，flow 256+37=293（BB_ID 37） | 4 | EGPHY addr4，GMII | `PhyId3→eth2` | 源码+boardparms 推断，**未逐口板测** `[中]` |
| （4，不在 `XRD_LPORT_PORT_NUM`） | LAN4，flow 256+31=287（BB_ID 31） | 5 | 无内部 EGPHY；XFI 外部 BCM54991L，addr 0x1e | `PhyId4→eth1` | M8 不做；不是 `addr=port+1` 的 EGPHY；`[高]` |

- `xrdp_m3_flow_maps[]` 在 `port/xrdp/xrdp_m3_probe_main.c:2429-2439`；ports 0..3 → vport 1..4，port4 → vport5；`XRDP_LPORT_PORT_NUM=4`（main.c:1041）意味着 `xrdp_m3_lport_bringup()` 只遍历 lport 0..3（main.c:4724-4885），**LAN4/port4 没有 lport bringup**。
- `lport` 的 MAC 并非 `port+1` 简单递增：stock `bcm_mac.c` 的 `eth` 映射为 `eth0→+0, eth1→+1, eth2→+3, eth3→+4, eth4→+5`（`port/support/bcm_mac.c:8-18`，`bcm_mac_eth_slot()` :75-89）；结合 boardparms 得到 **lport1=eth4=base+5=…:3c、lport2=eth3=base+4=…:3b、lport3=eth2=base+3=…:3a、lport0=eth0=base+0=…:37**。p153 `pause_set src=20:78:52:c9:7d:3c`（`M8-b1-results:203-214`）与 `src_mac` 默认值 `…:3c` 一致，侧面支持 lport1=+5。`[高/中]`
- 端口标签/命名：p147 明写“board host LAN1=port1/vport2, boardparms phy1=addr2; bringup assumes addr=port+1”（`m8-phy-static.md:98`）。因此 **Stage A 必须用插线/抓包确认 LAN2/LAN3 的物理口与 boardparms 标签**，不能把 `eth2/eth3/eth4` 的名字当作已验证事实。`[高]`

### 1.2 当前实现（单口假设的位置）

| 项 | 现状 | 证据 |
|---|---|---|
| TX 状态 | 单例 `static struct xrdp_m3_tx_state tx`，含 `ready/auto_reply/port/qm_q/src_mac/board_ip/host_ip/sent/errors/test_sent` | `xrdp_m3_probe_main.c:1249-1266` |
| TX 参数/解析 | `tx_port` 默认 0（:206）；`xrdp_m3_tx_parse_params()` 只接受 0..3（:1924-1945） | main.c:206、1924-1945 |
| TX setup | 单次 `tx_setup()`：`qbase=drv_qm_get_ds_start()`；`tx.qm_q=qbase+tx.port`；`rdd_set_queue_enable`；`rdd_tx_flow_enable(port+1, ds, 1)`；`scfg.bbh_queue_index=port`；`qcfg.qm_queue_index=qm_q`、`queue_scheduler_index=0`、`quantum=255`；`rdd_basic_scheduler_cfg(ds,port,&scfg)`；`rdd_basic_scheduler_queue_cfg(ds,port,&qcfg)` | main.c:2020-2076 |
| TX 发送 | `xrdp_m3_tx_frame()`：`len 60..512`；`drv_fpm_alloc_buffer`；`drv_fpm_copy_from_host_buffer`；`desc.first_level_q=tx.qm_q`；`desc.lan=1`；`desc.wan_flow_source_port=tx.port+1`；`do_not_recycle=0`；`drv_qm_cpu_tx`；失败 `drv_fpm_free_buffer` + `tx.errors++` | main.c:1975-2016 |
| RX 路径 | 全局 `xrdp_m3_irq_hard/thread`（ring0/IRQ36）与 `xrdp_m3_r34_irq_hard/thread`（ring3/4、IRQ39/40）；`rdp_cpu_ring_get_packet()`；`rdp_recycle_buf_to_feed()`；auto-reply/dump | main.c:2240-2298、2300-2364；`rdp_cpu_ring.c:631-675` |
| 队列表 | `init_tables()` 所有 CPU ports p=0..7 写相同 `TC0→ring3, TC1→ring4`（`use34=false` 时全 `TC0→ring0`）；**vport 0..39 全部 `rdd_cpu_vport_cpu_obj_set(i,0)`** | main.c:2387-2420（关键行 2411-2412） |
| RX ring/IRQ | ring0 64 项（IRQ36）；ring3/4 各 256 项（IRQ39/40）；`ring34` 开时两者都建；`irq_setup()` 无论 ring34 都先 request IRQ36；`rec_irq_setup()` 只在 `recycle_rings && stage==3` 调用，创建 feed16/IRQ52、ring17/IRQ53、ring18/IRQ54 | main.c:3653-3800、4005-4109、4112-4195；`rdp_cpu_ring.c:631-675` |
| PHY/link | `lport_bringup()` 已按 `lport_ports` bit 循环 4 个 lport；每口 `mac_dev_add`/`mac_driver_init`/`mac_dev_init`/`eee_set`/`mtu_set`/`enable`；`phy_bringup()` 用 `addr=port+1`；`link_cfg` 失败 `-EAGAIN` 时由 async watcher 等；watcher 成功后只置**全局** `g_phy_link_up=1` 并停掉 watcher | main.c:4454、4637-4688、4724-4885；`g_phy_link_up` 在 :1142 |
| auto-reply | `xrdp_m3_tx_rx_reply()` 使用全局 `tx.auto_reply`/`tx.ready`/`tx_reply_ready` 与 `tx_frame()`（单口） | main.c:2183-2203 |

### 1.3 p152/p153 已证实/未证实边界（设计必须尊重）

- **已证实**：
  - LAN1 收发/auto-reply：p152/p153 `RX# ... ring=3 vport=2(LAN1) src_port=43 reason=16`；`auto-reply 4`；`tx_test 8/8 total_tx=12 errors=0`；`bbh_tx[1] ddrpd=12`（`M8-b1-results:190-202`、`:203-214`）。
  - p152 `lport_ports=0xf`（但 `link_cfg=0 phy_init=0 phy_poll=0`）时 4 个 lport `mac_dev_add/enable` 成功，`DIAG lport` 只有 lport1 有流量（`p152-run` P5 关闭 PHY；`p153` 仅 `0x2`）。**p152 不能作为多口 PHY/link 证据。**
  - p153 LAN1 异步 link 成功：30 次固定 poll 全 `link=0`；`LPORT bring-up done rc=0` 与 `stage3 complete` 在 link up 之前打印；async watcher 在 47.1477 s 报 `EGPHY ... Link Up`，47.2927 s `LINKCFG done rc=0 speed=1000 duplex=full pause rx=1 tx=1 xlmac_rx_max_size=1522`（`M8-b1-results:203-214`；`:253` 明确 stage3 判据不含 link）。
  - p152 feed：`feed_entries=2048`、ring3=256、IRQ39=30、IRQ36/40/52/53/54=0；`full/short=1338` 是 ring-full `-18` 语义（非 GBPM 耗尽）；`gbpm_avail=30556/32768`（`M8-b1-results:190-202`）。
- **未证实**：
  - LAN2/LAN3 的 PHY 初始化（addr3/4）、link up、`LINKCFG`、标签与 `eth2/eth3` 对应关系；p153 只启 port1；`lport[0]/[2]/[3]` 在 p153 无 mac_dev handle（`M8-b1-results:203-214`）。`[中/UNKNOWN]`
  - DS/BBH 队列 2/3 的 `rdd_tx_flow_enable`/`rdd_basic_scheduler_*` 是否可用；实测仅 port1/q161/sched1/BBH1（p152 `tx: ready port=1 vport=2 qm_q=161 bbh_channel=1 sched=1 quantum=255 ds_start=160`）。`[UNKNOWN]`
  - ring4/TC1/IRQ40 从未在有效流量下验证（p140–p153 恒 0）；ring17/18/IRQ53/54 也没有有效回收流量（p152 rec17/18 全 0）。`[高：未验证]`
  - `tx_frame` >512 字节；`ndo_change_mtu` 映射；NAPI 上下文中的 refill/`bdmf_sysb_databuf_alloc` 睡眠属性；`drv_qm_cpu_tx` 并发安全性。`[UNKNOWN/TODO]`

---

## 2. PH3/T3：多口队列/调度抽象设计

### 2.1 目标与差距

目标（`docs/plans/M8-PLAN.md:105`）：把 `qm_q=160+port` 等单口值变成每口表；为 netdev 定义 RX ring→NAPI/分发接口；让 LAN1–3（lport1–3 → vport2–4）各自有 TX 状态与 RX 分发，同时保留 probe 模式回退。

差距：
1. TX：`tx` 单例、`tx_setup` 单次、`tx_test`/auto-reply 固定 `tx.port`（见 §1.2）；`tx_setup` 仅在 `tx_auto_reply || tx_test > 0` 时调用（main.c:9373-9374），netdev 模式必须在无 auto-reply/tx_test 时也按口 setup。
2. RX：所有 vport 都送 CPU_OBJ0；RX 路径只打印/回复，不分发；`vport`/`src_port` 已在 `rdpa_cpu_rx_info_t` 中（`info->vport=params.src_bridge_port`，`rdp_cpu_ring.c:661-663`），但无 vport→设备表。
3. PHY/link：`lport_bringup` 可多口，但 `g_phy_link_up` 是全局，watcher 首次成功后停表；没有 per-port link/carrier。
4. auto-reply：全局 `tx_reply_ready`/`tx`，多口下会从错误口回包（`m8-phy-static.md:142` 已指出）。

### 2.2 最小数据结构改动（建议，不改现有静态数据布局的语义）

在 `port/xrdp/xrdp_m3_probe_main.c`（或后续独立 `xrdp_m3_netdev.c` 通过内部头共享）增加 per-lport 结构；保持现有 `M3_*` 常量不变：

```c
/* 建议命名；数组长度 4 = XRD_LPORT_PORT_NUM，对应 lport0..3 */
#define XRD_PORT_NUM   XRD_LPORT_PORT_NUM
#define XRD_PORT_NONE  0xff
struct xrdp_m3_tx_port {
        struct xrdp_m3_tx_state tx;       /* 现有字段 per-port 化；或直接嵌入 */
        bool    enabled;                  /* lport_ports bit */
        bool    link_up;                  /* per-port carrier */
        bool    netdev_up;                /* ndo_open 计数/状态 */
        u8      port;                     /* 0..3 */
        u8      vport;                    /* 1..4 = port+1 */
        u16     qm_q;                     /* qbase+port */
        u8      bbh_q;                    /* = port（p152 仅 port1 已验证） */
        struct net_device *netdev;        /* 仅 netdev 模式非空 */
        atomic64_t rx_packets, rx_bytes, rx_dropped, rx_errors;
        atomic64_t tx_packets, tx_bytes, tx_dropped, tx_errors;
};
static struct xrdp_m3_tx_port xrdp_m3_ports[XRD_PORT_NUM];
/* 现有全局 tx 仅作为 probe 单口兼容别名，或直接改调用方传 port */
```

- `xrdp_m3_vport_to_port(u16 vport)`：返回 `vport-1`（1..4）并校验 `lport_ports` bit；不直接接受 vport5（LAN4/port4 未纳入 `XRD_LPORT_PORT_NUM`）。更稳妥是按 `xrdp_m3_flow_maps[]` 查 `vport`（main.c:2429-2439），找不到返回 `XRD_PORT_NONE`。`[高]`
- 需要改造的函数（精确行号见 §1.2 当前快照）：
  - `xrdp_m3_tx_parse_params()` main.c:1924-1945：只解析参数；`tx_port` 仅 probe/单口用；netdev 模式由 mask 决定，需保存 `tx_auto_reply`/`tx_test` 并做互斥校验。
  - `xrdp_m3_tx_setup()` main.c:2020-2076 → `xrdp_m3_tx_setup_port(int port)`，再加 `xrdp_m3_tx_setup_ports()` 按 `lport_ports & ~1` 循环（**默认不碰 bit0/port0**）。
  - `xrdp_m3_tx_frame()` main.c:1975-2016 → `xrdp_m3_tx_frame_port(int port, const u8 *frame, unsigned len)`；`desc.first_level_q = port_state->qm_q`；`desc.lan = 1` 保持；`desc.wan_flow_source_port = port+1`；`port` 必须 1..3（或 0..3 且已 ready）。保留旧 `xrdp_m3_tx_frame()` 作为 probe 模式 wrapper（传 `tx_port`）。
  - `xrdp_m3_tx_rx_reply()` main.c:2183-2203：按 `info->vport` 映射 port，使用该 port 的 `auto_reply/ready` 与该 port 的 `tx_frame`；probe 模式行为不变；netdev 模式默认不启用。
  - `xrdp_m3_tx_send_test()` main.c:2205-2237：probe 模式使用 `tx_port`；netdev 模式不运行。
  - `xrdp_m3_lport_bringup()` main.c:4724-4885：仅把结果写入 `xrdp_m3_ports[i].enabled/link_up`，并把 `i` 传给已有每口 PHY 路径；目前已经是 per-port 循环，**不需要新造 PHY API**。
  - `xrdp_m3_phy_watch_workfn()` main.c:4637-4688：link up 时设置 `port` 的 `link_up`，不再只置全局 `g_phy_link_up`；netdev 模式需要保留持续 carrier 监测（见 §3.6）。
  - `xrdp_m3_irq_thread()` main.c:2254-2298 / `xrdp_m3_r34_irq_thread()` main.c:2315-2364：保留 probe 行为；增加 netdev 模式调用 `xrdp_m3_netdev_rx(ring, &info)`（或 NAPI 化，详见 §3.3）。若 `netdev_mode=0`，完全走旧路径。
  - `xrdp_m3_run_stage3()` main.c:9360-9450：在 `lport_bringup()` 之后、`stage3 complete` 之前/之后（建议 `tx_setup_ports()` 与 netdev 注册放在 `tx_reply_ready` 之前）根据 mode 调用；`tx_reply_ready` 在 netdev 模式不再作为总门控。
  - `xrdp_m3_exit()` main.c:9926-10058：netdev 注销（`unregister_netdev`）必须在 `free_irq()`/释放 ring/停止 kthread 之前；现有 exit 不销毁 ring（保留 reboot restore 语义，main.c:9926-10058）。
  - 新增参数（建议，全部 `0444` 只读，保持默认 probe 行为不变）：`netdev_mode`（bool，默认 0）、`nd_lport_mask`（默认 `0xe`，仅 bit1..3；绝不含 bit0）、`rx_mode`（0=napi，1=kthread，默认 0）、`napi_budget`（默认 64）、`nd_name`（默认 `"m3lan"`）等；参数校验拒绝 `nd_lport_mask & ~0xe` 或 `netdev_mode && (tx_auto_reply || tx_test>0)`（或打警告并强制关闭后者，见 §3.9）。

### 2.3 TX 每口 setup 与 DS/BBH 分配建议

- 队列分配：
  - `qbase = drv_qm_get_ds_start()`；p152 实测 `ds_start=160`；`qm_q = qbase + lport`，对 lport1=161、lport2=162、lport3=163（范围检查沿用 `qbase>=160 && qbase+lport<=255`，main.c:2027-2031）。
  - DS scheduler index = `lport`（调用 `rdd_basic_scheduler_cfg(rdpa_dir_ds, lport, &scfg)`，p152 的 `sched=1` 对应 port1）；`scfg.bbh_queue_index = lport`；`qcfg.qm_queue_index = qm_q`、`queue_scheduler_index=0`、`quantum=255`；`rdd_tx_flow_enable(lport+1, rdpa_dir_ds, 1)`，回读地址 `0x82241e00 + 0x100 + (lport+1)`（现有 p152 读法仅作诊断，不替代函数返回值）。`[高：单口路径；中：多口扩展]`
  - **只能在 `tx_auto_reply || tx_test >0` 时 setup 的现有门控需要拆开**：netdev 模式必须为 `nd_lport_mask` 中每个口 setup，即使 `tx_auto_reply=0, tx_test=0`。
- 每口状态与 flow map 对齐：
  - lport1: vport2, flow `256+33=289`, `wan_flow_source_port=2`, `qm_q=161`, `bbh_q=1`, `sched=1`（p152/p153 已证）。
  - lport2: vport3, flow `256+35=291`, `wan_flow_source_port=3`, `qm_q=162`, `bbh_q=2`, `sched=2`（**未验证**；须 Stage A 测 `tx_test=8, tx_port=2` 或 netdev ping）。
  - lport3: vport4, flow `256+37=293`, `wan_flow_source_port=4`, `qm_q=163`, `bbh_q=3`, `sched=3`（**未验证**）。
  - 未纳入：lport0（WAN/LAN0 分歧，bit0 禁止）、port4/XFI（外部 PHY/2.5G）。
- 风险：`tx_setup` 的 `rdd_basic_scheduler_cfg(rdpa_dir_ds, port, ...)` 第二参数在 p152 仅对 `port=1` 实测；源码形参为 `port` 还是 scheduler index 需以 `rdd_init`/`rdd_scheduling` 签名为准；同 DS/BBH 表是否已有 stock 队列表项（`tx-path-audit.md:74` 指出只观察到 `DS161→sched1→BBH q1(34)` 的单口映射，缺逐口回读）未验证。**不要在 Stage A 前宣称 4 口 tx_test 通过**，因为 p152 的 4 口只是 lport bringup、PHY/TX 没测。`[中/UNKNOWN]`
- `desc.lan`：见 §0 第 4 条；`lan:1` 是 1 bit，保持 1。`desc.do_not_recycle=0` 保持；`drv_qm_cpu_tx` 失败时 `drv_fpm_free_buffer`，netdev 仍须释放 skb。
- FPM/TX 长度：`tx_frame` 目前 `XRD_TX_FRAME_MAX=512`（main.c:705, :1983），这是软件限制，不是 FPM 限制；p152 `fpm_buf_size=2048`（`p152-insmod-console.txt:48,154`）可容纳 1522。ndo_start_xmit 需要 `frame_len <= 1522`（或 `mtu_size`）并把 `tx_frame` 上限提到至少 1522；`tx_arp_reply/tx_icmp_reply/tx_send_test` 仍可用 512 栈缓冲。超过 512 的 TX 路径**未实测**（BBH/DQ 对长帧处理、FPM token 分配均需 Stage B/C 的 1514/1522 ping 验证）。`[高：限制存在；中：提升后可工作的推断]`

### 2.4 RX ring / TC / IRQ 策略：对比与结论

**结论：M8 T4 采用共享 ring3 + 按 `vport` 分发；ring0 与 ring4 作为可配置/待验证分支保留；不实现每口独立 ring。**`[高：复杂度/证据；中：性能未知]`

| 方案 | 优点 | 代价/未验证点 | 结论 |
|---|---|---|---|
| 现状/共享 ring3（256 项，IRQ39）+ vport 分发 | p152/p153 已验证；ring3/IRQ39、feed2048 已跑通；只需一个 NAPI/一个消费者；无新硬件映射 | 单 ring 的 HOL/单一 NAPI；同 ring 的包可能来自 3 口；需靠 `vport` 分发；IRQ39 默认亲和性未调优 | **M8 采用** |
| 共享 ring0（64 项，IRQ36）+ 分发 | p144 A2 验证 64 包；IRQ36 已在 `irq_setup` 总是申请；无 ring4 依赖 | 64 项对突发/多口偏小；重包/多口可能丢；仍无每口独立 IRQ | 作为低资源/回退选项；`ring34=0` |
| 每口独立 ring（ring5..?） | 理论上可 per-port IRQ 亲和、隔离 HOL | 需 per-vport→CPU_OBJ 与 per-CPU_OBJ TC→RXQ 映射（stock 语义见 `rdpa_port_ex.c:335-352`、`rdpa_cpu_ex.c:1795-1828`）；需要额外 ring/IRQ ID（未验证 ring5+ 可用，IRQ=36+rxq 的映射只在 0/3/4/16/17/18 观察过）；`init_tables` 当前所有 vport→CPU_OBJ0（main.c:2411-2412）；ring 数/GBPM 成本增加 | **M8 不做**；列为 T4 后优化 |

关键说明：
- `init_tables()` 当前把 8 个 CPU port（p=0..7）的 TC0 映射到 ring3、TC1 映射到 ring4，所有 vport 的 CPU object 都是 0（main.c:2387-2420）；`rdd_cpu_tc_to_rxq_set` 的端口参数是 **CPU 对象索引**（stock 证据：`rdpa_cpu_ex.c:1795-1811` 使用 `cpu_data->index`；`rdpa_port_ex.c:335-352` 按 `rdd_cpu_vport_cpu_obj_set(vport, cpu_obj_idx)` 设 vport 的 CPU 对象），不是物理 lport。因此“每口独立 ring”不是改循环变量就能得到，要引入多个 CPU object、多个 ring 和 vport→CPU_OBJ 映射；在 M8 不值得冒此风险。`[高]`
- ring4/TC1/IRQ40：p140–p153 恒 0（`m8-sa-feed-static.md:141-156`、`M8-b1-results` 各轮 IRQ 行）；不能依赖 TC1 分流。若 `ring34=1` 则 ring4 仍创建/IRQ40 仍申请（main.c:3741-3760、4112-4195），netdev RX 路径应对 ring3/ring4 都调用同一分发（若未来 TC1 原因出现不会丢包）；但验收不能把 ring4 计数>0 作为通过条件。`[高]`
- ring16/feed：p152 `recycle_rings=1` 时 feed16 kthread/IRQ 才被 `rec_irq_setup()` 建立（main.c:4005-4109；调用点 4193-4194）。netdev 若使用 ring3，**必须保留 `recycle_rings=1`**，否则 feed 没有 kthread/IRQ、ring3 延迟重填会耗尽；若想不带 ring17/18 只保留 feed，需要把 feed 初始化从 `recycle_rings` 门控中拆出（代码改动，未验证）。`[高]`
- IRQ 亲和/COEX：当前代码没有设置 `irq_set_affinity`（main.c 中无该调用；p152 IRQ39=30、IRQ40=36/40=0、feed/rec=0）；共享 ring 方案下所有 LAN RX 由 IRQ39 对应 CPU 的 NAPI/softirq 处理，WiFi `dhd` 的 IRQ/NAPI 由系统默认分配。M8 阶段先不调亲和；E4 若观察到 CPU 争用再考虑 `smp_affinity` 或 RPS。每口独立 ring 只有在同时做 IRQ 亲和时才可能改善 COEX，当前没有证据支持其收益。`[中]`
- q256/q268：p152 `q268=0x909/q256=0x101`、P139 快照 `q268=0x0`、p153 `q268=0x808→0x101, q256=0x909`（`M8-b1-results:190-214`）；它们是诊断计数器/队列观测对象，**不作为路由/队列分配依据**。路由只用 `info->vport` + `flow_maps`。`[高]`

### 2.5 PH3 的最小交付（不含 netdev 也能独立验收）

- 改动：per-port TX 状态与 `tx_setup_port()`；`tx_frame_port()`；`tx_parse_params` 互斥检查；`lport_bringup` 写 per-port `enabled/link_up`；RX 打印/自动回复按 vport 映射 port（probe 模式单口行为不变）；保持 `init_tables` 的共享 ring3。
- 参数：`lport_ports=0x2→0x4/0x8→0xe`（步进）；`tx_port` 仅 probe；`ring34=1 recycle_rings=1 feed_entries=2048`；`netdev_mode=0`。
- 验收：Stage A（见 §5）每口 `mac_dev_add`/PHY addr/`Link Up + LINKCFG done rc=0`/`tx_test 8/8`/`RX# vport` 对账；不要求 netdev。

---

## 3. ND1/T4：薄 netdev 设计

### 3.1 设备模型选择

**推荐：每个启用的 lport 一个 netdev，单 TX/RX queue；共享 RX ring，使用共享 NAPI。** 不用“单一多队列 netdev”。

| 方案 | 优点 | 缺点 | 结论 |
|---|---|---|---|
| 每 lport 一个单队列 netdev（`m3lan1..3`） | 每个物理口独立 carrier/统计/bridge port；`ndo_start_xmit` 直接由 `netdev_priv→lport` 选 TX 口，无 `skb->queue_mapping` 选择；与 stock 每口一 netdev 模型一致；br-lan 可逐口加/摘 | 3 个 netdev、3 份 stats/priv；共享 NAPI 的 open 引用计数要处理；名字需与 stock `eth*` 分开 | **M8 采用** |
| 单一多队列 netdev（4 queue） | 一个设备、一个 carrier | 一个 bridge port 承载 3 个物理口，无法逐口 link/carrier/隔离；`ndo_select_queue` 需按 skb 来源/queue 映射，bridge 场景复杂；仍要 vport 分发 | 不采用（T4 之后若有 10G 吞吐需要再评估） |

- 设备名：默认 `m3lan<lport>`（lport1→`m3lan1`，lport2→`m3lan2`，lport3→`m3lan3`）。理由：`eth0..eth4` 在 stock 有固定语义（`eth0` 是 stock br-lan 成员，`eth4` 才是 LAN1），如果复用 `eth%d` 会与 stock 名称/可能的 `bcm_enet_probe` 冲突，且 `ip`/netifd 配置难以分辨。若后续要与 stock 命名对齐，可在参数/映射表中显式指定（lport1→eth4，lport2→eth3，lport3→eth2，lport0→eth0，lport4→eth1；依据 §1.1），**不要默认使用**。`[高：映射冲突/boardparms；中：命名偏好]`
- 创建：`alloc_etherdev_mqs(sizeof(struct xrdp_m3_netdev_priv), 1, 1)`（Module.symvers:6445 已导出；`alloc_netdev_mqs`:6067），`ether_setup` 由分配宏完成；`dev->netdev_ops`、`dev->ethtool_ops`（可选，先不加）；`SET_NETDEV_DEV` 非必需（本树 DTS 无 ethernet 节点，见 `m8-phy-static.md:168-180`；`platform_device_register/unregister` 已导出但 `platform_device_register_simple` 未在 symvers 查到，先不造 platform device）。`netdev_priv(dev)` 保存 lport、指针、stats、NAPI 引用。
- 初始化顺序建议：
  1. `xrdp_m3_tx_setup_ports()`（对 `nd_lport_mask` 每口）。
  2. `xrdp_m3_lport_bringup()`（PHY/lport）。
  3. 创建 netdev 并 `register_netdev()`（每 lport，失败回滚已注册的）。
  4. 启动 PHY link watcher（或已有）；carrier 通过 per-port link 更新。
  5. 释放 `stage3` 门控；打印 `m3-netdev: ready ...`。
  - 不要在 `ndo_open` 里调用 `lport_bringup()`（lport/PHY init 不可逆，p152 console :468 “lport init NOT reversible”；`m8-phy-static.md:193` 同义）。`ndo_open` 只做 netdev 层面的 up/NAPI/queue/carrier。
- 退出顺序：`ndo_stop`/netdev unregister（先 `rtnl_link_unregister`? 不需要，只用 `unregister_netdev`）→ 等待 NAPI 停止（`napi_disable`）→ 释放 netdev → 再走原 `free_irq`/kthread 停止/ring 清理（main.c:9926-10058 现有顺序需把 netdev 放在最前）。`unregister_netdevice` 未导出（Module.symvers 查无），只能用 `unregister_netdev()`（:6073）。`[高]`

### 3.2 `net_device_ops` 具体设计

| op | 行为 | 关键约束/证据 |
|---|---|---|
| `ndo_open` | 校验 `lport` 在 `lport_ports` 且 `xrdp_m3_lport_devs[lport]` 非空；置 `netdev_up=true`；共享 NAPI 引用计数（首 open `napi_enable`）；`netif_start_queue(dev)`；根据 per-port `link_up` 调用 `netif_carrier_on/off`；返回 0 或 `-ENODEV/-EBUSY` | `netif_start_queue`/`netif_carrier_*` inline/导出（Module.symvers:6463/6464）；不要在此做 PHY/lport 初始化。`[高]` |
| `ndo_stop` | `netif_stop_queue(dev)`；`netdev_up=false`；共享 NAPI 引用计数减到 0 时 `napi_disable`；carrier off；不关闭 PHY/lport（不可逆） | 共享 NAPI 不能让一个 netdev stop 影响其他 up 的口；`napi_disable` 需可睡眠，在 rtnl 上下文可调用。`[中]` |
| `ndo_start_xmit` | 取 `priv->lport`；校验 `tx_ports[lport].ready`；skb 线性化（如非线形）；短帧补到 60；校验长度 ≤ `mtu_size`/1522；拷贝发送（见 §3.4）；成功 `dev_kfree_skb_any(skb)`，返回 `NETDEV_TX_OK`；失败计数并释放 skb，返回 `NETDEV_TX_OK`（本设计无硬件 TX 完成队列，不做 requeue） | 不得在 xmit 睡眠；`tx_frame` 会 FPM alloc/copy/QM doorbell；失败不丢 skb 引用。`[中]` |
| `ndo_get_stats64` | 读取 per-port `atomic64` 到 `rtnl_link_stats64`；字段映射见 §3.7 | 6.18 内核需要 `ndo_get_stats64`（`ndo_get_stats` 旧式可不实现）；不引入 percpu 统计。`[高/中]` |
| `ndo_change_mtu` | 校验 `new_mtu` 68..1500；调用 `sim_port_mtu_set` → `xrdp_m3_mac_dev_mtu_set(devs[lport], hw_mtu)`；成功后 `dev->mtu=new_mtu`；`hw_mtu` 与 `new_mtu` 的映射见 §3.8（UNKNOWN/TODO） | `xrdp_m3_mac_dev_mtu_set()` 在 main.c:4351；`xlmac rx_max_size` 读回在 :4986-4990。`[中]` |
| `ndo_validate_addr` | `eth_validate_addr`（Module.symvers:6443） | 可省略/设默认；若启用则用导出的 `eth_validate_addr`。`[高]` |
| `ndo_set_mac_address` | 先不做（`ether_setup` 默认 `eth_mac_addr`；Module.symvers:6442）；由模块启动时设定 MAC | 避免用户改 MAC 导致与 MAC 表/回复不一致；后续可按需。`[中]` |
| `ndo_set_rx_mode` / `ndo_do_ioctl` / `ndo_tx_timeout` | 不实现或 no-op；本设计无硬过滤/无 TX 完成定时器 | `ndo_set_rx_mode` 若 bridge 需要多播过滤可 no-op；先验证 ARP/ICMP/iperf。`[中]` |
| `ndo_init`/`ndo_uninit` | 可选；初始化/清理 netdev 私有状态 | 若用 `napi_add` 应在 `ndo_init` 或注册前完成；`netif_napi_add` 需要 `dev` 已有 `napi_list`。`[中]` |

- **netdev 特性**：注册前 `dev->features = 0; dev->hw_features = 0; dev->vlan_features = 0; dev->hw_enc_features = 0; dev->mpls_features = 0;`，不设 `NETIF_F_SG/GSO/GRO/TSO/CSUM/RXCSUM`。注意 `netdev_init_features()` 在注册时会把 `NETIF_F_SOFT_FEATURES`（GSO/GRO/GRO_FRAGLIST）并入 `hw_features`（`net/core/dev.c:11436-11445`），因此首次 bring-up 要用 `ip -d link`/`ethtool -k` 核对 `features`；如果出现软 GSO/GRO，先通过 `dev->features &= ~NETIF_F_SOFT_FEATURES`/不启用 GRO 来避免依赖（`napi_gro_receive` 不调用）。`[高：netdev_init_features 源码；中：具体 ethtool 输出]`

### 3.3 RX 交付机制：NAPI（推荐） vs kthread+netif_rx（B0 回退）

**推荐最终实现：每个 RX ring 一个共享 NAPI，IRQ 硬处理只调度 NAPI；不用 threaded IRQ 做数据面。**

- 结构与生命周期：
  ```c
  struct xrdp_m3_rx_napi {
          struct napi_struct napi;
          unsigned int ring_id;
          struct net_device *anchor; /* 首个启用的 netdev，仅用于 netif_napi_add */
          int open_count;            /* 共享 NAPI 的 open 引用 */
  };
  ```
  - 每 ring 只 `netif_napi_add(anchor, &rx_napi->napi, xrdp_m3_napi_poll, NAPI_POLL_WEIGHT)` 一次；`NAPI_POLL_WEIGHT=64`（`include/linux/netdevice.h:2858`）。`netif_napi_add()` 在 6.18 是 inline 包装（`netdevice.h:2883-2889` → 导出的 `netif_napi_add_weight_locked`，Module.symvers:6005）；`netif_napi_add_weight` 亦 inline（:2865-2872）。`netif_napi_del()` 为 inline，最终 `__netif_napi_del_locked`+同步（本轮未查其导出；实现前复核）；或保留 NAPI 直到模块退出再删。`[高：inline 定义；中：del 的导出需复核]`
  - `anchor` 选择：首个启用的 lport netdev（默认 lport1）。为避免 anchor 先 stop 导致 NAPI 被关，`ndo_open`/`ndo_stop` 对所有 netdev 共享一个 `open_count`：0→1 时 `napi_enable`，1→0 时 `napi_disable`。在 netdev 注销顺序上 anchor 最后注销（或先 `napi_disable` 并确保无包）。`[中]`
  - 也可以为共享 ring 分配一个不注册到用户的“dummy netdev”专作 NAPI anchor，但会增加设备/注册复杂度；先用 anchor 方案，若带来 carrier/link 语义问题再改。`[中]`
- IRQ → NAPI：
  - ring3 硬中断处理（原 `xrdp_m3_r34_irq_hard`，main.c:2300-2313）中读取/清除 ISR 位后，`if (napi_schedule_prep(&napi)) __napi_schedule(&napi);`（Module.symvers:5996/5995）并返回 `IRQ_HANDLED`；ring0/ring4 同理指向各自 `rx_napi`。不要在硬中断里调用 `rdp_cpu_ring_get_packet()`。`[高：符号可用；中：共享 NAPI 行为需首测]`
  - 如果保留 `request_threaded_irq`，则硬处理返回 `IRQ_WAKE_THREAD` 的旧路径只用于 `rx_mode=kthread`；NAPI 模式用 `request_irq`（`IRQF_SHARED`；不再用 `IRQF_ONESHOT`，因为无 threaded handler）或保留 `request_threaded_irq` 但 thread_fn 返回 `IRQ_HANDLED`（不推荐）。实现时注意 `request_irq`/`request_threaded_irq` 的 IRQ 号（p152 实测 ring0=36、ring3=39、ring4=40、feed16=52、rec17=53、rec18=54；`xrdp_m3_map_irq()` main.c:1789 用 `GIC_SPI 128+rxq`，实测 virq 规律 36+rxq）。`[高：实测；中：request_irq 改法]`
- `napi->poll` 伪代码（关键约束）：
  ```c
  static int xrdp_m3_napi_poll(struct napi_struct *napi, int budget)
  {
          struct xrdp_m3_rx_napi *rn = container_of(napi, ...);
          int done = 0;
          while (done < budget) {
                  rdpa_cpu_rx_info_t info;
                  int rc = rdp_cpu_ring_get_packet(rn->ring_id, &info);
                  if (rc == BDMF_ERR_NO_MORE) break;
                  if (rc) { /* 包含 read_packet_refill 的 rc=1/ENOMEM→BDMF_ERR_INTERNAL */
                          atomic64_inc(&rx_errors); break;
                  }
                  done++;
                  xrdp_m3_rx_one(rn->ring_id, &info); /* 映射 vport、分配/copy skb、recycle */
          }
          if (done < budget) {
                  if (napi_complete_done(napi, done)) {
                          /* 按现有 hard handler 的 ISR 清除顺序处理，确保不丢中断；可参照 main.c:2240-2252 */
                  }
          }
          return done;
  }
  ```
  - **返回码语义**（本轮核对 `rdp_cpu_ring.c:631-675`、`:921-960`）：`rdp_cpu_ring_get_packet()` 在成功时返回 0；环空返回 `BDMF_ERR_NO_MORE`；refill 时 `databuf_alloc` 失败会把旧 buffer 放回 ring、`rxParams->data_ptr=NULL` 并 `ret=1`，`get_packet` 会把非 `NO_MORE` 的 `rc` 转成 `BDMF_ERR_INTERNAL`（不会返回带有效 data 的“半成功”）。因此 poll 遇 `NO_MORE` 结束；遇其他 rc 计数错误并结束，不能把 `info.data` 当有效包。
  - `budget` 用 `napi_budget`（默认 64），**不要复用现有 `rx_budget`**（p152 runner 用 `rx_budget=16` 是 kthread 每次循环上限，NAPI 下会导致频繁调度）；预算耗尽时返回 `budget`（不调用 `napi_complete_done`），由 NAPI 自动重调度；`done==budget` 也可在末尾再查 ISR 防丢。`[中]`
  - 每包处理 `xrdp_m3_rx_one()`：
    1. `info.size` 校验：`info.data != NULL`、`info.data_offset + info.size <= BCM_PKTBUF_SIZE`（2048；`BCM_PKTBUF_SIZE` 定义于 `rdp_cpu_ring.h:99`）、`info.size >= ETH_HLEN && info.size <= 1522`（上限可按 `mtu_size`）；数据从 `info.data + info.data_offset` 开始（现有 `dump_pkt`/`tx_rx_reply` 用法：main.c:1838-1845、:2183-2203）。
    2. 映射：`port = xrdp_m3_vport_to_port(info.vport)`；若无效/端口 disabled/netdev NULL/未 up，则 `rx_dropped++`，**跳到 recycle**。
    3. skb：`skb = netdev_alloc_skb(nd, info.size + NET_IP_ALIGN)`（inline→`__netdev_alloc_skb`，Module.symvers:5701；`NET_IP_ALIGN` 预留）；`skb_reserve(skb, NET_IP_ALIGN)`；`memcpy(skb_put(skb, info.size), data, info.size)`；`skb->dev=nd`；`skb->ip_summed=CHECKSUM_NONE`；`skb->protocol = eth_type_trans(skb, nd)`（Module.symvers:6435）；`skb_record_rx_queue(skb, 0)` 可选；`netif_receive_skb(skb)`（Module.symvers:5993）。失败则 `rx_dropped++` 并释放 skb。
    4. **recycle 的 FPM buffer**：`xrdp_m3_rx_one()` 无论是否交付都必须在拷贝/丢弃后调用现有 `rdp_recycle_buf_to_feed(PDATA_TO_PFKBUFF(info.data, BCM_PKT_HEADROOM))`（main.c:2292 的现有调用方式）；不要 `kfree_skb` 后忘记回收 FPM，也不要把 `info.data` 交给 skb 直接持有（skb 是拷贝，FPM buffer 归硬件回收）。`[高：现有代码；中：失败分支需逐项对账]`
  - `napi_complete_done()` 返回 bool（Module.symvers:5998）；`NAPI_STATE`/`napi_schedule` 的行为按 6.18 头文件，不要混用旧 API。
- 不使用 `napi_gro_receive` 作为首版：它是 inline，调用导出的 `gro_receive_skb(&napi->gro, skb)`（`netdevice.h:4303-4306`；Module.symvers:6334），但共享 NAPI+多 netdev 下 `napi->dev`/GRO 归属语义未验证；首版用 `netif_receive_skb`，GRO 留到单口稳定后评估。`[中]`
- **kthread + netif_rx 备选（只作 Stage B0 调试回退）**：
  - 复用现有 `xrdp_m3_r34_irq_thread()`（main.c:2315-2364）或 feed kthread 的线程上下文，把 auto-reply 之外改成对 kthread 客户端的 `netif_rx(skb)`（Module.symvers:5988）或 `netif_receive_skb`。优点：不改 IRQ/thread 框架，可先验证 netdev 注册、TX 拷贝、vport 映射、ARP 回复；缺点：`netif_rx` 有 backlog 上限/软中断延迟，`netif_receive_skb` 在进程上下文使用的上下文要求需核实；无 NAPI budget/IRQ 合并控制；**不满足 ND1 的 NAPI 验收**，仅用于隔离 NAPI/refill 上下文问题（建议参数 `rx_mode=1`，默认仍 `0=napi`）。`[中]`
  - 若 NAPI poll 中 refill/GBPM 睡眠导致 `BUG: scheduling while atomic`，立即回退 `rx_mode=1` 并保留日志；已读 `rdp_cpu_ring_get_packet()`（`rdp_cpu_ring.c:631-675`）、`read_packet_refill()`（`:921-960`）、`gbpm_alloc_mult_buf`（`port/support/bcm_gbpm.c` 中 spin_lock_irqsave；p152 构建证明 `bcm_support_probe` 携带 `gbpm_*` 导出）未见 mutex/睡眠，但 `bdmf_sysb_databuf_alloc`/`drv_qm_cpu_tx` 的锁/睡眠属性仍需验证。`[中/UNKNOWN]`

### 3.4 TX 从 `ndo_start_xmit` 到现有 QM/BBH 的复用点

- `ndo_start_xmit` 直接复用 `xrdp_m3_tx_frame_port(lport, skb->data, len)`（见 §2.2/§2.3）：
  - 先检查 `skb`：`skb_linearize(skb)`（inline 链最终 `__pskb_pull_tail`，Module.symvers:5742）；若 `skb->len < ETH_ZLEN`（60），用 `skb_put_padto(skb, ETH_ZLEN)`（inline 链 `__skb_pad`，Module.symvers:5733；实现前核对返回值和 headroom）或手动在临时 buffer 补零后发送；ARP 42 字节必须补到 60，否则 `tx_frame` 因 `len<60` 丢包（main.c:1983）。
  - 长度上限：`skb->len <= 1522`（`mtu_size`）；`tx_frame` 的 `XRD_TX_FRAME_MAX` 提高后仍要防止超过 `BCM_PKTBUF_SIZE`/FPM token（p152 FPM=2048）；`len > 2048` 直接丢。
  - 校验 `port->tx.ready`；占用 `port->tx_lock`（spin_lock_bh，首版保守串行化 FPM alloc/copy/QM doorbell；需验证是否影响吞吐与是否必要）；调 `tx_frame_port`。
  - `tx_frame_port` 负责 FPM 分配、从 host 拷贝、填 descriptor（`desc.lan=1`、`first_level_q=port->qm_q`、`wan_flow_source_port=port+1`、`do_not_recycle=0`、`valid=1`、`packet_length=len`）、`drv_qm_cpu_tx(QM_QUEUE_CPU_TX_EGRESS)`；失败时 `drv_fpm_free_buffer` 并返回错误；成功返回 0。
  - `ndo_start_xmit` 无论成功/失败都释放 skb（`dev_kfree_skb_any`；inline，Module.symvers 里 `sk_skb_reason_drop` :5709 为最终导出）；成功 `tx_packets++/tx_bytes+=orig_len`，失败 `tx_errors++/tx_dropped++`；返回 `NETDEV_TX_OK`（无硬件 TX 完成中断，不返回 `NETDEV_TX_BUSY`，避免 qdisc 重试）。若 `port->tx.ready` 未就绪或 queue stopped，丢包计数并返回 `NETDEV_TX_OK`；由 `netif_stop_queue/wake_queue` 控制背压（可在 `tx` 队列无信用时 stop，但当前无完成事件，先不做，靠复制速度）。
- **FPM 回收 / ring18 / rec**：
  - 成功的 TX descriptor `do_not_recycle=0`；p152 的 `rec18`（TX_RCYCLE）读数全 0，仅 8 个 tx_test 包没有触发阈值；现有回收阈值 `M3_RECYCLE_INTERRUPT_THRESHOLD=64`（`m8-sa-feed-static.md:196-204`）。netdev 大量 TX 后必须观察 `rec18 written/read/freed/alloc_fail` 与 `drv_fpm_alloc_buffer` 失败数；若 FPM 不回收/耗尽，需要检查 `tx_frame` 的 `do_not_recycle` 语义、ring18 的 `rdd_ring_init`/`rec` 消费（`xrdp_m3_rec_consume` 附近，main.c:4005-4109）以及 QM 是否把 TX buffer 归还 FPM。`[中/UNKNOWN]`
  - RX 的 FPM buffer 回收与 TX 独立；RX 每包 recycle 到 feed（`rdp_recycle_buf_to_feed`），不要用 `dev_kfree_skb_any` 释放 FPM。
- `netdev` 与 `auto-reply/tx_test`：见 §3.9；netdev 模式不运行 `tx_test`/auto-reply，避免同一 TX 队列被两个生产者/全局 `tx` 竞争。

### 3.5 vport↔netdev 映射、MAC 与命名

- 映射表（静态、由 `lport_ports`/`nd_lport_mask` 初始化）：

| lport | vport | flow | PHY addr | netdev 名（默认） | stock 兼容名（映射参数） | MAC（base `20:78:52:c9:7d:37`） |
|---|---|---|---|---|---|---|
| 0 | 1 | 295 | 1 | `m3lan0`（M8 默认不建） | `eth0` | …:37（id0） |
| 1 | 2 | 289 | 2 | `m3lan1` | `eth4` | …:3c（id4=base+5） |
| 2 | 3 | 291 | 3 | `m3lan2` | `eth3` | …:3b（id3=base+4） |
| 3 | 4 | 293 | 4 | `m3lan3` | `eth2` | …:3a（id2=base+3） |
| — | 5 | 287 | 0x1e/XFI | 不建 | `eth1` | …:38（id1=base+1） |

- **MAC 获取**：调用 `kerSysGetMacAddress(mac, ulId)`（`port/support/bcm_mac.c:228-269`，`EXPORT_SYMBOL(kerSysGetMacAddress)` :269；`bcm_support_probe` Makefile 包含 `bcm_mac.o`，`port/support/Makefile:3`）。`ulId` 0..4 按 `eth` 索引映射（id0→+0、id1→+1、id2→+3、id3→+4、id4→+5，`bcm_mac.c:8-18, 75-89, 164-171`）；因此 lport→ulId = `{0,4,3,2,1}`。将得到的 6 字节用 `eth_hw_addr_set(dev, mac)`（inline，`include/linux/etherdevice.h:352`）在 `register_netdev` 前设置；`dev->addr_assign_type` 可设 `NET_ADDR_SET`（常量存在性实现前复核）或保持默认。若 `kerSysGetMacAddress` 返回 <0（`bcm_support_probe` 未加载/DT `brcm_nvram` 缺失），回退：日志 warning + 使用参数 `src_mac`（仅 lport1）或由 base 生成的固定值；**不要用随机 MAC 后不回显**，现场排障要求可复现。`[高：接口/映射；中：lport2/3 板测；高：p153 port1 MAC .3c 一致]`
- 注意 `src_mac` 参数当前默认 `20:78:52:c9:7d:3c` 正好是 lport1 MAC；它是 probe 的 auto-reply/`tx_test` 用，不应作为多口 netdev 的通用 MAC 源。`[高]`
- `vport` 在 `rdpa_cpu_rx_info_t` 中来自 `params.src_bridge_port`（`rdp_cpu_ring.c:661-663`）；`info->src_port` 是 `rdpa_port_vport_to_rdpa_if()` 的 `rdpa_if`（LAN1 为 43），只用于日志/交叉校验，不用于映射。`[高]`
- `info.reason` 不参与 netdev 路由；`tcam`/`def_flow`/reason 变化不应改变 vport→netdev。`[中]`

### 3.6 carrier/link 由 PHY watcher 驱动（需要补的缺口）

- 现状：`lport_bringup()` 对每口 `phy_bringup()`/`link_cfg`；如果 link not up，`xrdp_m3_lport_link_cfg()` 返回 `-EAGAIN`，启动 per-port watcher（main.c:4637-4688、4724-4885）。watcher 成功后设置**全局** `g_phy_link_up=1`（main.c:4667/4860）并 `active=false`；timeout 后 `g_phy_linkcfg_rc=-ETIMEDOUT`。p153 已证实：watcher 在 0.63 s 后报 `Link Up`，47.2927 s `LINKCFG done rc=0`；`stage3 complete`（46.5739 s）早于 link up。`[高]`
- netdev 需要的改动：
  1. `struct xrdp_m3_port` 增加 per-port `link_up`/`link_cfg_done`；`phy_watch_workfn()` 在 link 成功时写 `ports[w->port].link_up=1`、调用 `xrdp_m3_netdev_link_update(port, true)`（`netif_carrier_on`），失败/超时写 0（仅当之前 up 时 carrier off）。
  2. 持续 carrier：当前 watcher 成功后停止（`active=false`），无法感知掉线。建议 netdev 模式在首次成功 `LINKCFG` 后改为 **周期性单向 link 检查**（`phy_dev_read_status`/`0x19`，参考 `DIAG phy_scan` main.c:4986 附近的只读检查；周期参数新加 `link_mon_ms`，默认 1000，先只做状态更新，不做重复 disable/enable）；如果 link 恢复且 `link_cfg_done==false` 再走 `xrdp_m3_lport_link_cfg()`。超时失败（45 s）路径 p153 未触发，需单独测试；在 carrier 逻辑中不要把 timeout 当成进程错误（仅日志 + carrier off）。`[中/UNKNOWN：持续 watcher/超时未实测]`
  3. `ndo_open()` 时用一次只读 PHY status 初始化 carrier（避免 netdev 长时间无 carrier），但不要阻塞等待 link；真实恢复由 watcher/周期检查驱动。
  4. 不要在 `ndo_stop` 关闭 PHY/lport；只在最后卸载时停止 watcher。
- 观测：`ip -d link show m3lan1` / `/sys/class/net/m3lan1/carrier` / `/sys/class/net/m3lan1/operstate`；p153 的 `xrdp_m3_xlmac_rx_max_size_read()` 仍为 1522（main.c:4986-4990）。`[高：p153]`

### 3.7 统计映射（`/proc/net/dev` 与 M3PROBE 计数）

- netdev 每口用 `atomic64_t`（或 per-cpu 之后再优化）记：
  - `rx_packets`：成功交付 `netif_receive_skb(skb)` 的包数（不含被 drop 的）。
  - `rx_bytes`：交付 skb 的 `info.size` 总和（是否含 FCS 需实测确认；现有 `info.size` 被 demo 当 L2 长度用，p152 `info.size` 未单独核对 FCS，标 TODO）。
  - `rx_errors`：`get_packet` 非 `NO_MORE`/非 0、校验失败、`skb` 分配/core 路径错误；`rx_dropped`：vport 无 netdev/端口 down/长度非法/skb 分配失败；`rx_fifo_errors`/`rx_length_errors` 可映射 drop 子类。
  - `tx_packets`/`tx_bytes`：`ndo_start_xmit` 成功调用 `tx_frame_port` 的包数/原始 `skb->len`（或补齐后长度，需统一并在文档写明；建议原始 L2 长度）；`tx_errors`：`tx_frame_port` 返回错误/FPM alloc 失败；`tx_dropped`：非 ready/长度非法/短帧补齐失败；`tx_aborted_errors`/`tx_carrier_errors` 先 0。
  - `collisions`/`multicast`：可选；`multicast` 可在 RX 交付时按 `skb->pkt_type==PACKET_MULTICAST` 计数（`eth_type_trans` 设置），首版可 0。`[中]`
- `ndo_get_stats64` 直接填 `struct rtnl_link_stats64`（避免 `net_device_stats` 过时）；`/proc/net/dev` 自动显示 `m3lanX`。
- M3PROBE 诊断：保留现有 `m3_rx_packets`/`m3_rx_errors`/`m3_tx_sent`/`m3_tx_errors`（或汇总 per-port）供现有日志/diag 使用；新增汇总打印（如 `diag: netdev lport=%d rx_pkt=... tx_pkt=...`）。**不要把 netdev `rx_packets` 与 probe 的 `m3_rx_packets` 简单等同**：probe 计数器在 `get_packet` 成功即加，netdev 只统计交付；要保留两者差值（`drop_no_netdev` 等）才能对账。`[高：现有代码位置；中：字段语义需在实现时对齐]`
- RX/TX 对账：Stage B/C 中 `lport stats rx_pkt`（`xrdp_m3_diag_lport_stats()` main.c:4894-4940）应 ≥ netdev `rx_packets` + drop（差值来自 ring 空/无 vport/filter）；host 抓包与 netdev 计数、`/proc/net/dev` 应一致（允许小量环差，记录窗口）。`[中]`

### 3.8 MTU / checksum / GSO 限制

- 首版：`dev->mtu = 1500`，`min_mtu=68`，`max_mtu=1500`；`dev->features=0`、`hw_features=0`（见 §3.2）；RX `CHECKSUM_NONE`；TX 不声明任何 checksum offload；不启用 GSO/GRO/SG。这样协议栈会在进入 `ndo_start_xmit` 前完成分段/校验和，bridge 的转发包若带 `CHECKSUM_PARTIAL` 需在首版加防御性检查（若出现则丢包计数并记录；后续再验证 `skb_checksum_help` 是否可用，`Module.symvers` 本轮未查到该符号，**不要假设存在**）。`[高/中]`
- MTU 与硬件 `mtu_size`：
  - 当前 probe `mtu_size=1522`，`xrdp_m3_mac_dev_mtu_set(dev, mtu_size)` → `xlmac rx_max_size=1522`（p153；p153 结果 `xlmac_rx_max_size=1522`，`M8-b1-results:203-214`）；默认 frame 1522 可覆盖 1500 payload + L2 header/tag。
  - `ndo_change_mtu(new_mtu)` 的映射方案 **待定/需实测**：`new_mtu=1500` 时应保证 `xlmac_rx_max_size=1522`（即 `hw_mtu = new_mtu + 22`）还是 `new_mtu` 直传？stock enet 的 `enet_change_mtu()` 把 `new_mtu` 直传 `port_mtu_set()`，而 `port_generic_mtu_set()` 传 `mac_dev_mtu_set(self->p.mac, mtu)`；`runner.c:1485` 在 RDPA `port_runner_generic_mtu_set` 中才 `mtu += ENET_MAX_MTU_EXTRA_SIZE`（`ENET_MAX_MTU_EXTRA_SIZE` 常量在本树未找到，需在 vendor 头确认）。因此首版建议：**保持 `hw mtu_size=1522` 不变，`ndo_change_mtu` 仅允许 68..1500，更新 `dev->mtu`；若需要非 1500 MTU，再按实测决定 `hw_mtu = new_mtu + 22` 还是直传**（TODO/UNKNOWN；Stage B 用 `ping -s 1472` 验证 1500 帧，`ping -s 1500` 验证上限行为）。`[中/UNKNOWN]`
  - `ndo_change_mtu` 不应修改 `dev->features`；`dev->max_mtu=1500` 首版不放开 1522（避免 1522 payload + 头超出 XLMAC `rx_max_size`）。
- 短帧/MTU：`ndo_start_xmit` 补到 60；`tx_frame` 最小 60。RX 短 ARP（42 字节）正常交付（`eth_type_trans` 支持）；`rx_length_errors` 只对超 `mtu_size`/非法长度计数。
- FCS：`info.size` 是否包含 4 字节 FCS 未直接证实；RX skb 长度用 `info.size`，若 host ping 大包出现长度多 4/校验错误，再核对 FCS 剥离（`info.size`/`data_offset`）；首版标记 TODO，不用自行 `size-4`。`[中/UNKNOWN]`

### 3.9 与 `auto-reply` / `tx_test` 模式共存

- 默认 `netdev_mode=0`（probe 模式，保持 p152/p153 行为）；`netdev_mode=1` 时：
  - 强制 `tx_auto_reply=0`、`tx_test=0`（若用户在 netdev 模式显式置 1，模块应打印错误并拒绝加载或强制关闭并警告；建议**拒绝**以免两个生产者共用 `tx`/造成隐性端口错误）。
  - `tx_send_test()` 不运行；`xrdp_m3_tx_rx_reply()` 不调用；`xrdp_m3_tx_setup_ports()` 仍为 `nd_lport_mask` 每口 setup；`tx_reply_ready` 不再作为门控。
  - probe 模式保留单口 `tx_port`、auto-reply、tx_test 原逻辑（用 `tx_ports[tx_port]` 做兼容）；回归用 p152/p153 参数确认不退化。
- 若确需保留 auto-reply 调试网口：建议单独参数 `reply_port`/`probe_test_port`，并且只能在一个未加入 br-lan 的口上启用；M8 首版不做，列为 TODO。`[中]`
- `tx_test`/auto-reply 的 512 字节栈缓冲与 netdev 的 1522 不共用；修改 `XRD_TX_FRAME_MAX` 不会破坏 `tx_send_test` 的栈数组，但 `tx_arp_reply/tx_icmp_reply` 仍限制自己的 `flen <= XRD_TX_FRAME_MAX`，若要测试大包 auto-reply 需单独调。

### 3.10 br-lan / netifd / 内核配置（查证结果）

- **内核配置**（`immortalwrt/build_dir/target-aarch64_cortex-a53_musl/linux-bcm6858_generic/linux-6.18.69/.config`）：
  - `CONFIG_BRIDGE=y`（:1153，**built-in**，不是 module）；`CONFIG_BRIDGE_VLAN_FILTERING=y`（:1155）；`CONFIG_NET_NS=y`（:197）；`CONFIG_VLAN_8021Q=y`（早前读取 :1159）；`CONFIG_BRIDGE_NETFILTER` 未设置（M8 不需要）；`CONFIG_NETDEVICES/CONFIG_ETHERNET` 已开；`CONFIG_PHYLIB/SWPHY/FIXED_PHY` 已开（`m8-phy-static.md:168-180` 汇总）。`[高]`
  - 因此 **不存在“内核缺 bridge 模块”风险**；不需要向 initramfs 加 `bridge.ko`，也不需要 `CONFIG_BRIDGE=m`。`[高]`
- **用户态/initramfs**（p152 build 的 cpio，从 `repack` 内容统计；也见早前解包）：
  - `sbin/ip`、`usr/sbin/brctl` 是 busybox symlink（busybox 启用 `CONFIG_BRCTL=y`、`CONFIG_IP=y`、`CONFIG_PING=y`、`CONFIG_IFCONFIG=y`）；`sbin/netifd` 存在；`etc/init.d/network`（约 3 KB）启动 netifd；`etc/board.d/02_network` 默认 `eth0` LAN、`eth1` WAN；`etc/board.d/99-default_network` 默认 `eth0`。`[高：文件存在/内容；中：具体行号随构建]`
  - **没有 `etc/config/network`**：p152 cpio 的 `etc/config/` 只有 `dhcp`/`dropbear`/`firewall`；本树 `immortalwrt/files/etc/config` 目录不存在，`port/owrt-test` 也无 `etc/config/network`；stock rootfs 的 `br-lan`（含 `eth0`）来自 stock 配置/oracle，不是当前 initramfs。`[高]`
  - 因此 Stage C 不能依赖 netifd 自动生成 `br-lan`；需在 runner 中用 `ip`/`brctl` 手工建桥，或在测试 rootfs 中新增 `/etc/config/network`（需改镜像/overlay，不在本轮范围，且不能写 eMMC）。`[高]`
- **Stage C 临时桥接命令（busybox ip/brctl 可用；不写磁盘）**：
  ```
  ip link add name br-lan type bridge            # 或 busybox brctl addbr br-lan
  ip link set m3lan1 up                          # 先 up 成员（carrier 由 PHY watcher 置）
  ip link set m3lan1 master br-lan               # 等价 brctl addif br-lan m3lan1
  ip addr add 192.168.1.77/24 dev br-lan
  ip link set br-lan up
  cat /proc/net/dev; ip -s link show; bridge link # 或 brctl show
  ```
  注意：`ip link set master` 由 netifd 使用 `PF_BRIDGE` netlink（`RTM_SETLINK`，netifd system_bridge_addif；早前读 netifd 源码），在 6.18 内核上等价 `brctl addif`；如果 busybox ip 不支持 `master`，回退 `brctl addif br-lan m3lan1`。`[高：命令/配置；中：busybox ip 版本能力需现场确认]`
- **最小 UCI 配置样例（仅给未来 rootfs/ImageBuilder；不在本轮写盘）**：
  ```
  config device
      option name 'br-lan'
      option type 'bridge'
      list ports 'm3lan1'
      list ports 'm3lan2'
      list ports 'm3lan3'
  config interface 'lan'
      option device 'br-lan'
      option proto 'static'
      option ipaddr '192.168.1.77'
      option netmask '255.255.255.0'
  ```
  使用 UCI 时须确保 `netifd` 启动前 netdev 已注册（模块自动加载/stage3 完成）或在 bridge 配置中加入 `option bridge_empty`/等设备出现；stock `etc/board.d/02_network` 会把 `eth0` 设为 LAN，可能与 `m3lan*` 规则无关，需在集成阶段调整，不属 T4 首版。`[中]`
- **DTS/平台设备**：本树 `bcm96858-bgw320-505.dts` 无 ethernet 节点（`m8-phy-static.md:168-180`），因此不依赖 DT 节点；netdev 在模块内创建，无 DT 变更、无 `platform_device` 新增；如果注册 netdev 需要 parent device，可由模块用 `root_device_register`/自建 platform device 解决，但本轮未验证这些符号，先不引入。`[中/UNKNOWN]`

### 3.11 建议的文件拆分与接口

- 遵循 `M8-PLAN.md:106,160`：新增 `port/xrdp/xrdp_m3_netdev.c/.h`（未来命名以基线为准），尽量不把 netdev 逻辑堆进 main.c；main.c 保持数据面/PHY/ring/setup，netdev 文件只做 `net_device_ops`、NAPI、skb、stats、br-lan 所需的状态。
- 内部接口建议（最小、无类型暴露）：
  - `int xrdp_m3_netdev_init(unsigned int lport_mask, unsigned int rx_ring, const char *name_prefix);`
  - `void xrdp_m3_netdev_exit(void);`
  - `void xrdp_m3_netdev_rx(unsigned int ring, const rdpa_cpu_rx_info_t *info);`（kthread 模式从 main.c 调用；NAPI 模式由 netdev 文件的 poll 调用 main.c 的 `rdp_cpu_ring_get_packet` + 共享 recycle 封装，避免 netdev 直接依赖 main.c 内部静态状态）
  - `int xrdp_m3_netdev_tx(unsigned int lport, const u8 *frame, unsigned int len);`（或 netdev 文件直接调用 main.c 导出的 `xrdp_m3_tx_frame_port`，接口头在 netdev.h）
  - `void xrdp_m3_netdev_link_update(unsigned int lport, bool up);`
  - `int xrdp_m3_netdev_port_status(unsigned int lport);`
  - 若 netdev 文件需要 ring/recycle：由 main.c 提供 `xrdp_m3_rx_get_packet()`/`xrdp_m3_rx_recycle()` 小 wrapper，避免 netdev 文件包含过多 gen-src 头；wrapper 的实现方（main.c 或公共文件）由 lead 在合并前定。
- 这样 probe 模式（`netdev_mode=0`）完全不调用 netdev 文件导出，回归风险最小（p152/p153 行为不变）。`[中]`

### 3.12 内存/资源粗算

- 每包 RX skb 复制一份；FPM buffer 在 recycle 后归还 feed。GBPM 池 32768 token，p152 可用 30556（feed 2048 等占用后）；netdev 的 skb 走内核 kmalloc，不直接消耗 GBPM；但 **RX ring 重填 FPM 仍依赖 GBPM**，若 netdev 处理慢，ring 会满、feed `filled` 下降，需要 NAPI 及时消费 + feed kthread。`[中]`
- 新代码/数据：4 个端口状态 + 3 netdev（每个私有结构 + netdev 对象） + NAPI 结构 + 统计原子变量，量级 < 数 KB 到十几 KB；最终以 p155 构建的 `.ko` 大小与 repack slack 为准（§4）。`[低：需要构建实测]`

---

## 4. 容量与构建约束

| 项 | 数据 | 证据/结论 |
|---|---|---|
| p152 未 strip ko / ELF | ko 6,456,016 B；ELF 余量 **35,844 B**；容量 31,570,436、used 31,534,592 | `port/owrt-test/p152-build.txt:19-28`；`M8-b1-results.md:190-202`。p152 已接近极限（余量比 p140 的 68,612 少 32,768）。`[高]` |
| p155 未 strip ko | 6,522,216 B（比 p152 +66,200）；若仍嵌未 strip 会**超容量约 30 KB** | `port/owrt-test/p155-build.txt:40-43`。`[高]` |
| p155 strip 后 ko | `strip --strip-debug` 后 **1,611,344 B**（p152 预览 1,596,344）；保留 `.symtab/.strtab`，去掉 13 个 `.debug_*` DWARF 段；模块 metadata 不变 | `p155-build.txt:44-53`。`[高]` |
| p155 repack slack | **4,880,388 B**；base p152 ELF，entries 795，used 26,690,048 | `p155-build.txt:55-62`。`[高]` |
| p155 板测 | `M8-b1-results` 只到 p153；p155 同时被 `M8-PLAN.md:137` B3 使用，`p155_run.py` 存在但不在 §3 结果里 | 不能把 p155 构建/repack 当板测通过；需 B3/lead 确认 p155 运行归属。`[高：报告范围]` |

建议：
1. **后续所有 ND1/T4 构建以 p155 的“未 strip 构建 → `strip --strip-debug` → repack”流程为基线**（`p155-build.txt:52`）；保留未 strip ko 在 `port/xrdp/m3-build/xrdp_m3_probe.ko` 供调试，嵌入用 stripped 版；`--strip-debug` 丢失源码级 DWARF（行号/变量），但保留函数符号（Kallsyms/栈回溯仍可读）；不要用 `strip --strip-all`（会丢 `.symtab`，模块加载/符号解析风险；p155 明确保留 `.symtab/.strtab`）。`[高]`
2. **不新增独立 ko**：薄 netdev 并入现有 `xrdp_m3_probe.ko`（同一个模块），理由：独立 ko 会多一份 `.modinfo`/符号/initramfs entries + modules.dep/module.symvers 管理，且需把 main.c 内部状态导出为跨模块符号（main.c 目前大量 static），改动面更大；同模块可直接共享 `tx_frame`/ring/recycle/port 状态，且 p155 余量足够。代价是 main.c 与 netdev 文件必须同构建并保持接口头一致。`[高：容量/构建；中：工程取舍]`
3. `modules.order` / initramfs：p155 entries 仍为 795，ko 在 cpio 的 `lib/modules/6.18.69/xrdp_m3_probe.ko` 原位替换；不新增模块就不改 `modules.order`、不加 `modules.dep` 项；若未来放独立 ko，需更新 initramfs cpio、`modules.dep`、`modules.order` 与加载顺序（bcm_support_probe/bdmf_probe/bcm_lport_phys 先于 xrdp；现有 `MODULE_SOFTDEP pre` main.c:10067 只覆盖模块自动加载）。`[高：现有嵌入方式；中：未来独立 ko]`
4. 每次构建后跑 `repack_m3.py` 并记录 slack；`docs/plans/M8-harness.md:213` 的超限拒绝策略继续适用；若某轮功能改动使 stripped ko 增量吃光 4.88 MB（极高概率不会，但需实测），按 `--remove-entry`/基座扩展处理，不强行上板（`M8-PLAN.md:184` 中止/切换门）。`[中]`

---

## 5. 分阶段实施与板端验证计划（兼容 p125_boot.py + runner；不写 eMMC）

通用约定：
- 冷启/上板沿用 `port/owrt-test/p125_boot.py`（HA 断电/上电 → CFE `set_port 1`/`ldt`/`r` → TFTP 内存启动），并在 runner 中继续 `mmcblk/EXT4` 断言为 0；新 ELF 放 `/mnt/c/tftproot/k618pXXX.elf`（host/TFTP 192.168.1.100），不写 eMMC。`[高：p125/p152/p153 流程]`
- runner 参考 `p152_run.py`/`p153_run.py`：预加载 `bcm_lport_phys.ko`，模块加载用后台串口命令、按 marker 等待；host 侧用既有 `p134_arp.ps1`/抓包工具发 ARP/ICMP。新阶段需增加等待 marker（见各阶段），**不能再用 `stage3 complete` 判断 link up**（p153 证明其早于 Link Up，`M8-b1-results.md:253`）。
- 断电回滚只用 HA + TFTP/内存启动；`lport init NOT reversible`（p152 console :468；`m8-phy-static.md:193`），因此每轮从冷启开始，不做热重载 lport；模块卸载仅在 netdev 已 down、无流量时尝试（exit 目前不销毁 ring，retain 供 reboot 恢复）。
- 所有新 ELF 构建后先跑 repack slack 检查（p155 基线 4,880,388 B），记录 ko 大小/sha。

### 阶段 A：LAN2/LAN3 的 PHY/lport 映射与每口 TX（PH3 最小验收，无 netdev）

**目标**：确认 lport2/3（LAN2/LAN3）PHY addr3/4、MAC/标签、link up、LINKCFG、RX vport3/4 与 TX q162/163、BBH2/3 的映射；只做单口/逐口，不同时开 `0xf`。

| 项 | 内容 |
|---|---|
| 代码改动点 | ① §2.2 的 per-port TX 状态/`tx_setup_port`/`tx_frame_port`/`tx_rx_reply` 按 vport；`tx_setup` 调用门控解除为 `netdev_mode` 或 probe 测试；② `lport_bringup` 写 per-port `enabled/link_up`，日志带 port；③ 新增 `tx_port=2/3` 下的 `tx_test` 支持（现有 520/60 长度不改）；④ `lport_ports` 校验禁止 bit0（或在 M8 runner 只传 `0x2/0x4/0x8/0x6/0xe`）；⑤ 若需要，`link_cfg` 超时/失败日志明确 `port`；⑥ probe 模式保持 `netdev_mode=0`。**不做**每口 ring，不改 `init_tables` 的 CPU_OBJ 映射。 |
| 参数开关 | 基线 PHY：`phy_init=1 phy_poll=30 phy_wait_ms=45000 phy_poll_interval_ms=100 link_cfg=1`；`ring34=1 recycle_rings=1 feed_entries=2048`；`netdev_mode=0`；`tx_auto_reply=0 tx_test=0`（仅映射/link/RX 观察）或 `tx_auto_reply=0 tx_test=8 tx_port=2/3`（TX 验证）；`lport_ports` 分步 `0x2`→`0x4`（仅 LAN2）→`0x8`（仅 LAN3）→`0x6`/`0xe`（组合）。**禁止 `lport_ports=0xf`/bit0、禁止 port4/XFI**。 |
| 板测判据 | 1) 每口日志：`mac_dev_add(LPORT=2, port=N, GPHY=8) ok rc=0`、`mac_dev_init/eee/mtu/enable rc=0`、`phy_bringup port=2 addr=3`/`port=3 addr=4`、`EGPHY ... Link Up + LINKCFG done rc=0 ... xlmac_rx_max_size=1522`（同步或 async watcher；等待 marker 应为 per-port Link Up/LINKCFG done，不是 stage3 complete）。2) 物理标签：host 插 LAN2 时只有 lport2（vport3）`rx_pkt` 增长；插 LAN3 时只有 lport3（vport4）增长；LAN1 不动；记录 `MAC`/`pause_set src` 与 boardparms 的对应。3) RX：host 发 ARP/ICMP，串口出现 `RX# ... ring=3 vport=3(LAN2)/vport=4(LAN3) src_port=... reason=...`；`lport[2]/[3]` stats `rx_pkt/rx_uc` 增长、错误 0。4) TX：`tx_port=2 tx_test=8` 时 `tx: ready port=2 qm_q=162 bbh_channel=2 sched=2 ...`、`tx_test done sent=8/8 errors=0`，host 抓包看到 8 帧；`tx_port=3` 同理 q163/BBH3；`bbh_tx[N]` 对应变化；`IRQ39` 增长、IRQ40=0（TC1 未触发）。5) 无 oops/WARN/panic；`mmcblk` 0 写；slack≥0。 |
| 失败假设 | ① LAN2/3 标签与 boardparms 不一致/物理口插错（用 `dmesg` 的 port/link 与实际拔插定位）；② MDIO 无 per-port select 导致 addr3/4 读到同一 PHY 或 link 判断错误（p147:966 已说明）；③ 30 次固定 poll 在 link 前结束、async watcher 未启动/超时（p153 只验证 port1，45 s 超时路径未跑）；④ `lport_ports=0x4/0x8` 时 lport 初始化失败/返回非 0（注意 p152 `0xf` 仅 mac_dev add 成功不能替代 PHY）；⑤ `tx_setup` 对 q162/163 的 DS scheduler/flow enable 返回错误（DS 表项/UBUS/BBH 未配置）；⑥ `tx_test` 帧未从 port2/3 出（flow/BBH 映射错，或 `wan_flow_source_port`/`desc.lan` 语义错）；⑦ auto-reply 仍走 `tx_port` 导致跨口回包（本阶段不开 auto-reply 或固定 `tx_port` 与唯一口一致）。 |
| 回滚 | 任何失败：HA 断电/重启，回到已验证的 p152/p153 参数（`lport_ports=0x2 tx_port=1 phy_init=1...` 或 `netdev_mode=0`）；不热重载 lport；不写 eMMC；保留日志/dmesg/console 供静态分析。若 `tx_setup` q162/163 失败，保持 `netdev_mode=0`、仅 LAN1 单口，PH3 标为“代码就绪、多口未闭环”；不得宣称多口通过。 |

### 阶段 B：RX 分发 + 单一 netdev bring-up（LAN1；无 bridge）

**目标**：先只让 LAN1 的 `m3lan1` 出现，验证 netdev 注册、RX NAPI/kthread、TX `ndo_start_xmit`、ARP/ICMP、stats、carrier；然后按需加 LAN2/3 但先不加 bridge。

| 项 | 内容 |
|---|---|
| 代码改动点 | 新增 `xrdp_m3_netdev.c/.h`（§3.11）；实现 `ndo_open/stop/start_xmit/get_stats64/change_mtu/validate_addr`、共享 NAPI（或先用 kthread fallback）、RX 分发/skb/recycle、TX 短帧补齐/长帧上限（`tx_frame` max 512→1522，main.c:705/1983）、per-port carrier/link 更新、netdev 注册/注销顺序、`kerSysGetMacAddress` MAC、`netdev_mode` 参数与 `tx_auto_reply/tx_test` 互斥；在 stage3 尾部创建 netdev。默认 `nd_lport_mask=0x2`（Stage B 只 LAN1），`rx_mode=napi`（失败可切 `1=kthread`）。 |
| 参数开关 | `netdev_mode=1`、`nd_lport_mask=0x2`、`lport_ports=0x2`、`rx_mode=0`（NAPI）或 `1`（kthread fallback）、`napi_budget=64`、`phy_init=1 phy_poll=30 phy_wait_ms=45000 link_cfg=1`、`ring34=1 recycle_rings=1 feed_entries=2048`、`tx_auto_reply=0 tx_test=0`、`mtu_size=1522`、`netdev_ring=3`（或复用 `ring34` 选择 ring0/3）；`tx_port` 忽略。Stage B2 可 `nd_lport_mask=0xe`/`lport_ports=0xe`，但先不开 bridge，单独逐口 ping。 |
| 板测判据 | 1) `ip link`/`ip -d link`：`m3lan1` 存在，`UP` 后 `LOWER_UP`/carrier=1（等 per-port Link Up marker；如用默认 1s 监测需等待）；MAC 为 `20:78:52:c9:7d:3c`（若 bcm_support_probe/DT NVRAM 可用；失败时日志明确 fallback）；`txqueuelen`/MTU=1500。2) board：`ip addr add 192.168.1.77/24 dev m3lan1; ip link set m3lan1 up`；host（192.168.1.100）`ping 192.168.1.77` 通和 board `ping 192.168.1.100` 通；ARP 表项正确；重复 100 个 ping 0% loss。3) `/proc/net/dev`：`m3lan1` RX/TX packets/bytes 增长；`ip -s link` 的 errors/dropped 为 0；`lport[1] rx_pkt` 与 `m3lan1 rx_packets`+drops 可对账（允许窗口差）。4) TX 大包：`ping -s 1472` 通（1500 IP 包），记录 1514/1522 帧；短 ARP 42 字节成功回复（验证补 60）；`tx_frame` 不再因 512 拒绝。5) NAPI vs kthread：NAPI 模式无 `scheduling while atomic`/soft lockup；`IRQ39`/`g_m3_irq_count` 与 RX 计数增长；若 NAPI 失败，`rx_mode=1` 是否工作（仅 debug）。6) 无 WARN/oops；`rec18`/FPM 在 TX 数千包后无 alloc_fail（或记录未回收限制）；`mmcblk` 0 写；slack≥0。 |
| 失败假设 | ① NAPI poll 中 `rdp_cpu_ring_get_packet/read_packet_refill/gbpm` 调用睡眠（`scheduling while atomic`）→ 切 `rx_mode=1`，回退；② refill alloc 失败 `rc=1` 被当错误/继续污染：按 §3.3 处理并计数；③ RX buffer 偏移/FCS/长度错（`info.data + data_offset`、`info.size`；ARP 长度 42）；④ `eth_type_trans`/`netif_receive_skb` 使用上下文不对（共享 NAPI 的 `skb->dev` 与 `napi->dev` 不同；先不 GRO）；⑤ TX 短帧未补齐（ARP 42 被 `tx_frame` 拒绝）、FPM 2048/BBH 对 >512 帧异常、`drv_fpm_alloc_buffer` 失败；⑥ `ndo_start_xmit` 并发/FPM lock/QM doorbell 重入；⑦ `kerSysGetMacAddress` 不可用或 MAC 冲突；⑧ carrier 不置位（watcher 只置全局/只成功一次；`ndo_open` 未读 link；netdev 未等到 Link Up）；⑨ netdev 注册失败（特性/父设备/sysfs 名称冲突）；⑩ `tx_setup` 未在 netdev 模式运行（仍只在 auto_reply/tx_test 门控）；⑪ TX/RX 统计对账差未解释。 |
| 回滚 | `netdev_mode=0` 回到 probe/p153；若 netdev 失败但 probe 仍工作，保留 probe 代码路径；失败即 HA 断电重启（lport 不可逆）；不写 eMMC；不删除现有 probe ring。若 NAPI 问题，Stage B 可临时 `rx_mode=1` 仅验证功能，不宣称 NAPI 通过。 |

### 阶段 C：多口 + br-lan（LAN1–3 接入 br-lan，192.168.1.77）

**目标**：`m3lan1..3` 都可用，至少 LAN1 接入 `br-lan` 并以 192.168.1.77 与 host 192.168.1.100 互 ping；另两口逐口移线验证；`/proc/net/dev`、bridge FDB、TX/RX 对账；错误为 0。

| 项 | 内容 |
|---|---|
| 代码改动点 | 仅按阶段 A/B 结果启用多口：`nd_lport_mask=0xe`、`lport_ports=0xe`（必须先完成 Stage A 的 LAN2/3 link/P HY 验证）；`tx_setup_ports()` 对 1..3 全部；共享 RX 分发按 vport 2/3/4；如 Stage C 使用 UCI，需新增 `/etc/config/network`（非必须，建议先用 runner `ip` 命令；不写 eMMC）。若 `tx_frame`/stats/NAPI 有 per-port 修正一并合入。**不改 stock `bcm_enet`/`dhd`/DTS**。 |
| 参数开关 | `netdev_mode=1`、`nd_lport_mask=0xe`、`lport_ports=0xe`、`rx_mode=0`、`ring34=1 recycle_rings=1 feed_entries=2048`、`phy_init=1 phy_poll=30 link_cfg=1`、`tx_auto_reply=0 tx_test=0`、`mtu_size=1522`；默认 probe 回归再用 `netdev_mode=0`（p152/p153 参数）跑一轮确认不退化。 |
| 板测步骤（runner/串口） | 模块加载等待 `m3-netdev: ready count=3` + 每口 Link Up/LINKCFG done；然后串口执行：`ip link add name br-lan type bridge`（或 `brctl addbr br-lan`）→ `ip link set m3lan1 up` → `ip link set m3lan1 master br-lan`（或 `brctl addif br-lan m3lan1`）→ `ip addr add 192.168.1.77/24 dev br-lan` → `ip link set br-lan up`；host NIC 设 192.168.1.100/24；host `ping 192.168.1.77`、board `ping 192.168.1.100`；`cat /proc/net/dev`、`ip -s link`、`bridge link`/`brctl show`、`ip neigh`；可选 host `arp -a`/`tcpdump` 同步抓包；再依次把网线移到 LAN2/LAN3 重复（必要时用 `ip link set m3lan2 master br-lan` 等测试多成员；物理口标签在 Stage A 已定稿）。 |
| 判据 | 1) `br-lan` 存在，成员 `m3lan1`（以及测试时的 2/3）`state forwarding`；成员 carrier=1；`br-lan` 有 MAC。2) host ping 192.168.1.77 100% 通，board ping 192.168.1.100 100% 通；ARP 请求/应答出现在正确 netdev 计数；bridge FDB 学到 host MAC 在对应端口（`bridge fdb show`或`brctl showmacs br-lan`）。3) `/proc/net/dev` 各 `m3lanX` 的 RX/TX packets/bytes 增长；`ip -s link` errors/dropped/fifo 全 0（允许启动窗口内个别 drop 但需解释并记录）；`lport[N]` stats 与 netdev 逐口对账（TX 出包口正确，无交叉口泄漏）。4) LAN2/LAN3 移线后分别只有对应 vport 的 netdev RX 增长，ping 通；两口同时启用时跨口转发/bridge 学习无环路、无重复包（可用 host 抓包/`bridge` 计数看）。5) 60–120 s ping（如 `ping -c 1000 -i 0.01`/可选 hping/iperf 有则加）0 丢包/0 错误；无 WARN/oops/soft lockup；IRQ39 计数增长，IRQ40=0（除非 TC1 原因出现，若出现需单列分析并回退）；FPM/feed/gbpm 无 alloc_fail；slack≥0；`mmcblk` 0 写。 |
| 失败假设 | ① LAN2/3 PHY link 或标签问题（Stage A 应已关闭；若失败不进入 C）；② `ip link set master` 在 busybox/内核报错（回退 `brctl addif`；检查 `CONFIG_BRIDGE=y` 已 built-in）；③ **无 `/etc/config/network`**，netifd 未自动建桥/未等 netdev（本阶段用 runner 命令规避；若改用 netifd 需另测启动顺序）；④ bridge 不转发/ARP 无响应（carrier 未置位、RX 未交付到 bridge、TX 短帧/校验和/端口错）；⑤ 多口映射错导致跨口泄漏（vport→lport 表/CPU_OBJ/flow map；用逐口抓包排除）；⑥ 多口同时 TX 的队列冲突（DS q162/163/BBH2/3；需逐口 `tx_test` 与 host 抓包）；⑦ `br-lan` IP 与 host/环境冲突（192.168.1.77 vs 192.168.1.1 stock br-lan、host 192.168.1.100；确认 host 侧当前网卡没被其他网段占用）；⑧ 命名混淆：不要把 stock `eth4` 当 `m3lan1`；⑨ 统计差异（bridge 丢弃/未知单播）需用 `ip -s link`/`brctl` 计数定位。 |
| 回滚 | 去掉 bridge：`ip link set m3lan1 nomaster`/`brctl delif`，或直接 HA 断电冷启回 p155/p153 参数；netdev 错误时 `netdev_mode=0`；不写 eMMC；保留日志与抓包。失败不得通过“写 eMMC/改 stock rootfs”绕过。 |

### 阶段 D：与 WiFi/COEX、E4 压测衔接

| 项 | 内容 |
|---|---|
| 代码改动点 | 预期无需新数据面改动；仅按 E4 观测调整参数/NAPI 预算/IRQ 亲和（如有明确证据），并保留 `netdev_mode=0` 回退。若 Stage C 暴露 NAPI 延迟/GBPM 问题，可在此阶段评估 `rx_mode`、`napi_budget`、`feed_entries`、RPS/IRQ affinity；**每口独立 ring 仍不在此阶段默认引入**。 |
| 参数开关 | `netdev_mode=1`、`nd_lport_mask=0x2`（或已验收的 `0xe`）、`rx_mode=napi`、`ring34=1 recycle_rings=1 feed_entries=2048`、`phy...link_cfg=1`；E4 的 WiFi 参数由 WiFi/COEX 负责人按既有 p155 流程；建议先 LAN1/br-lan（单口）做 E4，再扩 LAN2/3。 |
| 判据 | 按 `M8-PLAN.md:116`（M8-COEX2）：手机 4 并发 + xrdp 小流量 30 min：0 oops/WARN，0% ping loss，WiFi 吞吐衰减 ≤10%，GBPM 不耗尽（`gbpm_avail` >0 或按 p152 计法监控，无 NOMEM/alloc_fail），IRQ 计数（WiFi dhd、IRQ39）增长且无饥饿；`/proc/net/dev` 的 m3lan 计数持续增长且 errors=0；执行 p125/p155 零 eMMC 检查。`[中：具体 E4 判据以 M8-COEX2 为准]` |
| 失败假设 | ① GBPM 竞争：dhd 与 xrdp feed/ring 同时分配，`feed_entries=2048` 下仍 NOMEM（E1–E3 策略需配合）；② NAPI/softirq 与 WiFi 共享 CPU/IRQ 造成延迟/丢包（当前无亲和调优；IRQ39 可能落在 dhd 所在 CPU）；③ 多口 netdev 增加 softirq 负载；④ feed 重填不足导致 RX ring 满、ping 抖动；⑤ `strip --strip-debug` ko 的符号/调试限制影响现场定位（保留未 strip 构建）。 |
| 回滚 | 降低为 `netdev_mode=0`/单口、重新 HA 冷启；不写 eMMC；E4 需与 lead/WiFi 负责人协调，不单独改 dhd/WiFi 参数。 |

---

## 6. 未知与风险清单（按阻塞程度）

| # | 级别/置信 | 风险/未知 | 证据（本轮读取） | 建议/关闭条件 |
|---|---|---|---|---|
| 1 | 高 / `[UNKNOWN]`（阻塞 C） | LAN2/LAN3 的 PHY addr3/4、link、LINKCFG、物理标签与 MAC 未验证；p152 PHY 关闭、p153 仅 port1 | `M8-b1-results.md:203-214`；p153 `lport_ports=0x2`；p152_run P5 `link_cfg=0`；p152 `lport_ports=0xf` 仅 mac_dev add | 先做 Stage A `0x4`/`0x8`/`0xe`，记录 per-port Link Up/LINKCFG done；未过不进入 C |
| 2 | 高 / `[UNKNOWN]` | `tx_setup`/`tx_frame` 端口 2/3 的 DS/BBH/scheduler 映射未验证（q162/163、BBH2/3、sched2/3）；`qbase+port` 仅在 port1 实测 | main.c:2020-2076；p152 `tx: ready port=1 ... qm_q=161 ... ds_start=160`；`m8-sa-feed-static.md:141-156`；`tx-path-audit.md:74`（缺逐口回读） | Stage A 逐口 `tx_test=8 tx_port=2/3` + host 抓包 + `tx: ready`/`bbh_tx[N]`；失败则保持 LAN1 |
| 3 | 高 / `[UNKNOWN]` | `tx_frame` 上限 512 字节；netdev 需 1514/1522；>512 的 FPM/BBH 路径未实测 | main.c:705, :1983；p152 FPM=2048（`p152-insmod-console.txt:48,154`）；`XRD_TX_FRAME_MAX=512` | 提高到 ≥1522；Stage B 用 `ping -s 1472`、大包/iperf 验证；确认 FPM 分配/pool、BBH 队列行为 |
| 4 | 高 / `[中]` | 共享 ring 的 NAPI 上下文是否可睡眠/可重入：`get_packet`/refill/`gbpm_alloc_mult_buf` 使用 spinlock，但 `bdmf_sysb_databuf_alloc`/`drv_qm_cpu_tx` 未完整核对 | `rdp_cpu_ring.c:631-675,921-960`；`port/support/bcm_gbpm.c`（`gbpm_alloc_mult_buf` spin_lock_irqsave；`p152-build.txt:14` 导出）；`main.c:2240-2364` | NAPI 首测注意 atomic 警告；先 `rx_mode=kthread` 对照；核对 bdmf 分配是否 GFP_ATOMIC/无 mutex |
| 5 | 高 / `[高]` | feed 重填依赖 `recycle_rings=1`：`rec_irq_setup` 只在 `recycle_rings && stage3` 调用；netdev 若不想开 ring17/18 就没有 feed kthread/IRQ52 | main.c:4005-4109、4112-4195；p152 `recycle_rings=1 ring34=1` 验证 | netdev 默认 `recycle_rings=1`；如需关 ring17/18，另拆 feed 初始化并复测 |
| 6 | 中 / `[UNKNOWN]` | ring4/TC1/IRQ40 未验证；若未来有 TC1 原因，包可能去 ring4；当前 `init_tables` 把所有 CPU port 的 TC1→ring4，all vport→CPU_OBJ0 | main.c:2387-2420；`m8-sa-feed-static.md:141-156`；各轮 IRQ40=0 | netdev RX 同时给 ring3/ring4 注册 NAPI；验收不要求 ring4>0；E4 观察 |
| 7 | 中 / `[高]` | `q256/q268` 语义易误判，p152/P139/p153 快照翻转；不能用于路由/验收判据 | `M8-b1-results.md:190-202`（p152 `q268=0x909/q256=0x101`、P139 `q268=0x0`）；`:203-214`（p153 `q268=0x808→0x101, q256=0x909`） | 路由只用 `info->vport` + flow map；DP4 再固化诊断口径 |
| 8 | 中 / `[高]` | `tx_path` FPM 回收/ring18 长期行为未知：p152 rec18 全 0、仅 8 个 tx_test 包；阈值 64；netdev 持续 TX 可能暴露 FPM 泄漏/耗尽 | `M8-b1-results.md:190-202`；`m8-sa-feed-static.md:196-204`；`rdp_drv_fpm.c:93-139` | Stage B/C 持续 TX（数千包）监控 `rec18 written/read/freed/alloc_fail`、FPM alloc 失败与 `tx.errors`；未知前不做吞吐承诺 |
| 9 | 高 / `[高]` | br-lan 无 `/etc/config/network`：内核 `CONFIG_BRIDGE=y` 已 built-in，initramfs 有 `ip/brctl/netifd`，但无网络配置；stock oracle 的 br-lan 仅 `eth0` | `.config:1153`；`ls immortalwrt/files/etc/config` 不存在；p152 initramfs 只有 dhcp/dropbear/firewall；`m8-phy-static.md:168-180`；oracle | Stage C 用 runner 的 `ip`/`brctl` 临时建桥；若走 UCI 需另加配置并验证 netifd 启动顺序；不写 eMMC |
| 10 | 中 / `[中]` | MAC 获取：`kerSysGetMacAddress()` 由 `bcm_support_probe` 导出，但依赖 `bcm_support_probe` 先加载/DT `brcm_nvram`；lport2/3 的 `ulId=3/2` 映射未板测；`src_mac` 默认仅 lport1 | `port/support/bcm_mac.c:8-18,75-89,164-171,228-269`；`port/support/Makefile:3`；p153 `pause_set ...:3c`；main.c:10067 `MODULE_SOFTDEP pre` | netdev 用 `kerSysGetMacAddress(mac, {0,4,3,2,1}[lport])`，失败回退并打印；Stage C 用 `ip link` 核对每个 MAC 唯一 |
| 11 | 高 / `[高]` | `net_device` 所需内核符号：已核 `alloc_netdev_mqs`(:6067)、`alloc_etherdev_mqs`(:6445)、`register_netdev`(:6058)、`unregister_netdev`(:6073)、`free_netdev`(:6068)、`ether_setup`(:6444)、`napi_schedule_prep`(:5996)、`__napi_schedule`(:5995)、`napi_complete_done`(:5998)、`napi_enable`(:6009)/`napi_disable`(:6007)、`netif_napi_add_weight_locked`(:6005)、`napi_alloc_skb`(:5702)、`__netdev_alloc_skb`(:5701)、`netif_rx`(:5988)、`netif_receive_skb`(:5993)、`eth_type_trans`(:6435)、`netif_carrier_on/off`(:6463/6464)、`eth_validate_addr`(:6443)、`eth_mac_addr`(:6442)、`dev_addr_mod`(:6107)、`__skb_pad`(:5733)、`__pskb_pull_tail`(:5742)、`sk_skb_reason_drop`(:5709)、`gro_receive_skb`(:6334)、`napi_gro_frags`(:6336)；**未导出** `unregister_netdevice`；`netif_napi_add`/`napi_gro_receive` 是 inline；未找到 `platform_device_register_simple`/`skb_checksum_help`（后者未查，别假设） | `immortalwrt/build_dir/target-aarch64_cortex-a53_musl/linux-bcm6858_generic/linux-6.18.69/Module.symvers` 上述行；`include/linux/netdevice.h:2865-2889,4303-4306`；`port/xrdp/analysis/m8-phy-static.md` §5.1 | 实现只用上表已核符号；`netdev` 不依赖 `unregister_netdevice`；`napi_gro_receive`/GRO 暂不用；每条新增 kernel API 在构建前 grep Module.symvers |
| 12 | 高 / `[高]` | repack 余量：p152 35,844 B；未 strip p155 6,522,216 B 超限；strip 后 1,611,344 B、slack 4,880,388 B；p155 板测归属需确认 | `p152-build.txt:19-28`；`p155-build.txt:40-62`；`M8-PLAN.md:137`（p155 也在 B3）；`M8-b1-results` 只到 p153 | 以 p155 stripped 为基线；每次构建后 `repack_m3.py` 量 slack；保留 unstripped 构建；未过不板测 |
| 13 | 中 / `[UNKNOWN]` | `ndo_change_mtu` 与 `mtu_size=1522` 的映射未知（stock `enet_change_mtu` 直传；`runner.c:1485` 在 RDPA 侧 `+= EXTRA_SIZE`；`ENET_MAX_MTU_EXTRA_SIZE` 常量未在本树找到） | `port/enet/enet.c:949-964`；`port/enet/port.c:883-889`；`port/enet/runner.c:1485`；main.c:184-186；`M8-b1-results.md:203-214`（`xlmac=1522`） | 首版保持 hw mtu=1522、`dev->mtu=1500`；`ndo_change_mtu` 先允许 68..1500，并实测 >1500/小于 1500；再决定加 22 或直传 |
| 14 | 中 / `[UNKNOWN]` | PHY link 持续监测/掉线重连/45 s 超时路径未验证；p153 只成功一次且 watcher 成功后停掉；当前无 per-port link 状态 | main.c:4637-4688；`g_phy_link_up` main.c:1142；`M8-b1-results.md:203-214,253` | Stage B/C 加 per-port link 状态与周期性只读检查（先不做重复 disable/enable）；单独测超时/拔线；失败只置 carrier off，不崩 |
| 15 | 中 / `[中]` | auto-reply/`tx_test` 与 netdev 共用 TX/全局 `tx` 会串口/抢队列；`tx_send_test` 栈 512；`tx_rx_reply` 以全局 `tx` 回包 | main.c:2183-2237, :1249-1266, :9373-9374 | `netdev_mode=1` 强制关闭 `tx_auto_reply/tx_test`（或拒绝加载）；probe 模式回归保留；不实现 per-port auto-reply（TODO） |
| 16 | 中 / `[中]` | NAPI/共享 ring 与 WiFi/COEX/dhd 的 CPU/IRQ 竞争；当前无 IRQ 亲和设置；per-port ring 未做 | main.c:2240-2364（无 affinity 调用）；p152 IRQ 统计；`M8-PLAN.md:116` | Stage D 以 E4 实测为准；先共享 ring，必要时再评估 RPS/affinity；不默认引入 per-port ring |
| 17 | 中 / `[UNKNOWN]` | `drv_qm_cpu_tx`/FPM alloc 的并发/重入安全与 `tx_frame` 长度>512 的 QM/BBH 行为；`desc.lan`/`wan_flow_source_port` 语义仅经 p152 单口验证 | main.c:1975-2016、:2020-2076；`rdd_data_structures_auto.h:10685-10767`；`M8-b1-results.md:190-214` | `ndo_start_xmit` 首版 spin_lock 串行化；Stage B/C 大包/并发验证；不要假设未读的 QM 行为 |
| 18 | 高 / `[高]` | 旧 `exit` 不删除 ring（ring17/18 retain；reboot restore），lport init 不可逆；netdev 注销/NAPI disable 顺序若错会 use-after-free/panic | main.c:9926-10058；p152 console :468 “lport init NOT reversible”；`m8-phy-static.md:193` | 新 exit 严格：netdev down/unregister → napi_disable → free netdev → free_irq → 停 kthread → 原 ring 保留/cleanup；Stage B/C 卸载测试仅在无流量、可冷启回滚时做 |
| 19 | 低/中 / `[UNKNOWN]` | `info.size` 是否含 FCS、`info.data_offset` 边界、RX skb 对齐/最大帧；现有 `dump_pkt`/auto-reply 仅用 `data+data_offset` 与 `size` | `rdp_cpu_ring.c:631-675`；main.c:1838-1845, :2183-2203；p152 RX 行 | Stage B 抓包/长度比对（ARP 42、ICMP、ping -s 1472）；实现前加边界校验；不要自行 `size-4` |
| 20 | 低 / `[高]` | 2.5G/LAN4/XFI、WAN/PON/SFP、port0 不在 M8 范围；不要为了“4 口”启用 `lport_ports=0xf` 或 port4 | `M8-PLAN.md:28,105-106`；`m8-phy-static.md:105-108`；main.c:1041 | M8 netdev 仅 `nd_lport_mask=0x2/0xe`（lport1–3）；Stage A 不碰 bit0/port4；E4 不扩 LAN4 |

---

## 7. 给 lead 的优先行动建议（≤10 行）

1. **先冻结 PH3 最小接口**：在 main.c 落 per-port tx 状态 + `tx_setup_port`/`tx_frame_port` + vport→lport 映射；RX 保持共享 ring3，显式固定 `ring34=1 recycle_rings=1 feed_entries=2048`；不要做每口独立 ring。
2. **立刻安排 Stage A 板测**（成本最低、解锁后续）：`lport_ports=0x2→0x4/0x8→0xe` 逐口验证 LAN2/LAN3 的 PHY addr3/4/Link Up/LINKCFG；`tx_port=2/3 tx_test=8` 逐口验证 q162/163 + BBH2/3 + host 抓包；在此之前不要宣称多口可用。
3. **ND1 首版按“每 lport 一个 `m3lanN` 单队列 netdev + 共享 NAPI”实现**；先只开 LAN1（`nd_lport_mask=0x2`），并先修 `tx_frame` 512→1522、短帧补 60、MAC=`kerSysGetMacAddress` 映射 `{0,4,3,2,1}`（失败回退并打日志）；`netdev_mode=1` 强制关闭 `tx_auto_reply/tx_test`。
4. **把 `ndo_change_mtu`/carrier/统计作为 Stage B 的验收项**：carrier 由 per-port PHY watcher 在 Link Up 后置位（不要用 stage3 complete 作为 link 判据；p153 已证明其早于 link 0.58 s），并补持续 link 检查；统计以 `/proc/net/dev` + lport stats 对账，首版不启任何 offload。
5. **容量/安全红线**：所有新构建以 p155 `strip --strip-debug` 流程为基线（slack 4,880,388 B，保留未 strip 构建），每次 repack 记录 slack；不新增独立 ko；不写 eMMC；Stage C 先用 `ip/brctl` 临时建 `br-lan`（`CONFIG_BRIDGE=y` 已内置，但无 `/etc/config/network`），`br-lan 192.168.1.77`/host `192.168.1.100`，随后再做 E4/COEX。
