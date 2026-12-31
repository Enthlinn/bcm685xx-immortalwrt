# M8：PHY/link、多口与生产 netdev/EMAC 接入计划（只读调研）

> 范围：BGW320-505（BCM6858/96858），Linux 6.18.69 + ImmortalWrt 主线移植。
> 输入基线：M7 p140 `xrdp_m3_probe` 单口最小收发闭环（GPL XRDP 探针栈），以及 SOURCE-PREP §8.11–8.17 的历史 `port/enet` 生产候选栈。
> 本文只做计划与证据整理；不改代码、不构建、不上板。行号基于当前工作区文件。

---

## 0. 结论摘要

1. p140 并没有“跳过全部初始化”：它仍然执行了 `mac_drivers_set → mac_driver_init → 每口 mac_dev_init/eee off/mtu 1522/enable`，真正被 `phy_init=0 phy_poll=0 link_cfg=0` 跳过的是 **EGPHY 驱动注册/PHY 设备初始化/链路轮询/MAC speed-duplex 配置**。因此 p140 的 1 Gbps Up 是 PHY 自协商默认态（或 bootloader 遗留态）碰巧可用，不是可控链路。
2. 生产化主路推荐 **A：在 XRDP 探针栈上补齐 PHY/link/multi-port，再以薄 netdev 包装暴露给内核**，而不是现在直接复活 `port/enet` 全栈（路线 B）。B 的符号面在 6.18 下可编译链接，但运行时依赖 `rdpa_core`/`rdpa_gpl` 的 RDPA 全对象模型、runner、DMA 环、RDPA 中断与 `bcmsw/sf2` 交换路径，风险和未知远大于 A；B 应保留为“可选第二目标”，等 A 的 netdev 语义与队列映射稳定后再评估。
3. 多口依赖：5 个物理以太网口映射（`eth0..eth4`，其中 `eth1`=外部 BCM54991L XFI/2.5G–5G，`eth2..eth4` 与 `eth0` 为 GPHY）+ PON 光口（SFP 座无 netdev）。2.5G/SFP/PON 是 M8 之后的阻塞点，M8 只应承诺 **GPHY 多口 + 单口生产 netdev**，2.5G/外部 PHY 固件、SFP/PON 数据面、交换芯片（如存在）单独立项。

---

## 1. p140 实际跳过的初始化、影响与证据

### 1.1 参数与执行路径

参数定义（`port/xrdp/xrdp_m3_probe_main.c`）：

| 参数 | 默认 | 位置 | p140 取值 |
|---|---|---|---|
| `phy_init` | true | `:165-167` | 0 |
| `phy_poll` | 30（0..60） | `:169-171` | 0（校验 `:8843-8846`） |
| `link_cfg` | true | `:177-179` | 0 |
| `mtu_size` | 1522 | `:175` | 默认 |
| `tx_port` | 0（LAN1=1） | `:188-193` 附近 | 1 |
| `lport_ports` | — | — | `0xf`（port0..3） |

stage3 顺序：`data_path_init` → 时钟门 → `tx_setup`（`:8509`）→ `run_m3_rx` → `lport_bringup`（`:8548`）。`lport_bringup`（`:3936-4072`）：

1. `mac_drivers_set()`、`mac_dev_add(XRD_MAC_TYPE_LPORT, i, XRD_LPORT_MUX_GPHY)`、`mac_driver_init()`，检查 initialized（`:3936-3994` 区间）；
2. 对每个口：`mac_dev_init` → `eee_set(0)` → `mtu_set(1522)` → `mac_dev_enable`；
3. `if (phy_init && enabled)` 才调用 `phy_drivers_init()`（`:3759-3768`）和 `phy_bringup(i)`（`:3770-3836`）；
4. 然后逐口 `link_cfg`（`:3877-3927`）：`mac_dev_disable` → `cfg_get`（1000 分支返回 -1，被忽略）→ `cfg_set(speed/duplex)` → `pause_set` → `mac_dev_enable`，打印 `LINKCFG rc=` 与 XLMAC RX_MAX_SIZE（`:3844-3856`）。

所以 p140（`link_cfg=0 phy_init=0 phy_poll=0`）实际跳过：

### 1.2 跳过项清单

| # | 被跳过的初始化 | 正常应做什么（证据） | 影响 | 备注 |
|---|---|---|---|---|
| 1 | **PHY 驱动注册** `phy_drivers_init()` | 按 `PHY_TYPE_6858_EGPHY` 等注册 PHY 驱动表 | 没有 PHY 驱动实例，后续 MDIO/状态读只能绕开 | `main.c:3759-3768`；PHY 类型常量 `PHY_TYPE_6858_EGPHY=5` 与厂商 `port/drivers/phys/phy_drv_6858_egphy.c`、`phy_drv.c:147-184` 对应 |
| 2 | **PHY 设备初始化 + 轮询** `phy_bringup()` | 每口 `addr=port+1`、`mii_type=GMII(3)`、`meta_id=addr|(3<<23)`、`bus_drv_get(BUS_TYPE_6858_LPORT=7)`（`:3770-3836`），最多 `phy_poll` 次 ×100 ms 轮询 `phy_dev_read_status`；未 link 再 `msleep(200)` 二次 `phy_dev_init`+poll | probe 侧 link 永远没有可信状态；p117–p138 观察到 probe 轮询一直 link=0（`M3-DESIGN.md:799-807`、`analysis/m7-final-status.md:44`）；无法检测掉线、无法做 carrier 通知 | PHY 读寄存器工具 `phy_dump_mdio` 仍存在（`:3712-3724`，读 reg 0/1/9/10） |
| 3 | **MAC link 配置** `link_cfg` | `cfg_get/cfg_set(speed,duplex)/pause_set/mac_dev_enable`（`:3877-3927`），并读取 XLMAC `RX_MAX_SIZE`（`:3844-3856`） | MAC 速率/双工/流控仍为复位默认；不打印 `LINKCFG` / `RX_MAX_SIZE`；对端只能依赖自协商碰巧一致 | 历史 p117–p138 缺陷根因未定位 |
| 4 | **port 级 L0/L1 速度映射与 EEE** | `mac_speed_from_phy()`（`:3858-3869`）把 PHY link 速度映射为 XLMAC speed；`eee_set(0)` 在 p140 仍执行 | 因为 2 被跳过，速度映射永远不生效；1G 以上/2500M 无法切换 | `enet.c:97-122` 的 `bgw_ext3_xfi10g` 等补丁都在 link_cfg 分支里 |
| 5 | **多口链路/流量** | `lport_ports=0xf` 只初始化了 port0..3 的 MAC，但 `tx_setup` 仅对 `tx_port=1` 建队列/调度器（`:1881-1937`），且 RX 仅验证 ring3（`m7-final-status.md:31-36`） | 仅 LAN1 单口收发闭环；其它口没有队列、没有收发验证 | `tx_setup` 硬编码 `qm_q=160+port`、`scheduler/bbh=port`、`quantum=255` |
| 6 | **RX 队列映射与稳态路径** | `ring34=1` 把 TC0/TC1 映射到 RXQ3/4；p140 全部 RX 走 ring3/reason=16（`reason` 为 CPU_RX_REASON_UNKNOWN_SA） | 64 包全部走 unknown-SA/trap 路径，SA 学习后的稳态队列（q268→ring0）未验证；`ring0 rx=0` | `analysis/m7-final-status.md:31-40`、`M3-DESIGN.md:780-787` |
| 7 | **FPM/ring feed·recycle 压测** | `feed/recycle` kthread 已建（`recycle_rings=1`）但 p140 无回收/水位触发 | 长期吞吐、queue 水位、OOM/泄漏未知 | `m7-final-status.md:41-43` |
| 8 | **UBUS 窗口恢复与 R01** | `xrdp_power_reset` 清 RQ0..3 UBUS decode window，`bcm_ubus_config()` 在 run_stage3 恢复（`:8458`） | p140 已修；p141 `skip_ubus_reconfig=1` 复现旧 hang | `M3-DESIGN.md:720-757, 808-814` |

### 1.3 证据锚点（文件:行号）

- `port/xrdp/xrdp_m3_probe_main.c`: 参数 `:165-179`；`tx_setup` `:1881-1937`；`mac_dev` 包装 `:3619-3685`；`XRD_MAC_IF_GMII` `:3688`；`phy_dump_mdio` `:3712-3724`；`phy_drivers_init` `:3759-3768`；`phy_bringup` `:3770-3836`；`xlmac_rx_max_size_read` `:3844-3856`；`mac_speed_from_phy` `:3858-3869`；`link_cfg` `:3877-3927`；`lport_bringup` `:3936-4072`；`run_stage3` 调用点 `:8509, :8548`；运行日志 `:8770`；参数校验 `:8843-8846`。
- `port/xrdp/M3-DESIGN.md`: §0–§3 `:5-91`；§28 `:720-757`；§29 `:765-814`；§29.5 遗留 `:799-807`；§29.6 p141 A/B `:808-814`。
- `port/xrdp/analysis/m7-final-status.md:39-46`（遗留清单）。
- `port/owrt-test/logs/p140-summary.txt:18`（完整参数行，`phy_init=0 phy_poll=0 link_cfg=0`、`lport_ports=0xf`、`tx_port=1`、`ring34=1`）。
- `port/xrdp/analysis/tx-path-audit.md`（TX 队列/调度硬编码审计，现目录已存在）。

---

## 2. 两条路线对比

### 路线 A：在 XRDP 探针栈上补 PHY/link/多口，再薄 netdev 包装（推荐）

**做什么**
1. 先让 `phy_bringup` 真正工作：复用/接入 `port/drivers/phys/` 的 EGPHY 驱动（`phy_drv_6858_egphy.c`、`phy_bp_parsing_6858.c`），确认 MDIO 总线 `bus_drv_6858.c` 在 6.18 下可读 reg0/1/9/10 并给出稳定 link 状态（先用 `phy_dump_mdio` 对拍 p117–p138 的 link=0）。
2. 打开 `link_cfg`，验证 `cfg_set(speed/duplex)+pause_set` 对单口 1 Gbps 生效并可切换。
3. 把 `tx_setup` 从“硬编码 `qm_q=160+port`/`scheduler/bbh=port`/`quantum=255`”抽象成 per-port 队列分配表（与 `rdp_ring.c`、RXQ 映射一致），支持 `lport_ports` 多口；补 `ring0/q268` 稳态路径与 `ring34` 对照。
4. 在 XRDP probe 上增加一个**薄 netdev**（`net_device_ops`：`ndo_open/stop/start_xmit/change_mtu/get_stats64`），把 XRDP RX ring 收到的帧（当前由 probe 的 auto-reply 直接吃掉）改为 `netif_rx`/NAPI 交付内核协议栈；TX 走 `ndo_start_xmit` → 复用现有 FPM + RDD_CPU_TX 路径；`phy_link_change` 接 `netif_carrier_on/off`。标准接口（ARP/ICMP/IPv6/VLAN/offload）交给内核栈，替代 probe 的 v4 auto-reply。
5. 在 ImmortalWrt 侧把该 netdev 接入 `br-lan`/netifd（DTS/设备树与 `bcm6858` target 现有 patch 约定一致）。

**优点**
- 继承 p140 已闭环的 UBUS/ring/IRQ/TX 队列验证，改动脉络清晰、可增量上板验证；
- 不引入 `port/enet` 的 RDPA 对象模型（`rdpa_*`/`bdmf_*`/runner/交换）大依赖，符号面与失败模式小；
- 已有 probe 参数化（`phy_init/phy_poll/link_cfg/tx_port/lport_ports/mtu_size`）天然支持 A/B 回滚。

**风险/代价**
- PHY/link 根因（p117–p138 link=0）必须先解决，否则路线 A 无法闭环；
- 需要自写 netdev/NAPI/carrier 代码，工作量大于“参数打开”；
- 多口队列/调度与 FPM recycling 仍需压测；2.5G/EXT3/XFI 复杂路径可能仍需参考 enet 的 `ext3` 补丁。

### 路线 B：复用 `port/enet` 生产驱动（`bcm_enet_probe.ko`）

**现状**
- 6 个模块已按 6.18 编译打包（`immortalwrt/package/kernel/bcm6858-drivers/Makefile`：`support`、`drivers`、`bdmf`、`rdpa_gpl`、`rdpa-core`、`enet`、`emmc`；AUTOLOAD 顺序 `bcm_support_probe → bdmf_probe → bcm_lport_phys → rdpa_gpl_probe → rdpa_core_probe → bcm_enet_probe → sdhci_bcm63xx`）。
- `port/enet` 包含完整 impl7 栈：`enet.c`、`port.c`、`runner.c`、`rdp_ring.c`、`bp_parsing.c`、`phy_drv_pon.c`、`sf2.c`、`g9991.c` 等；`enet.c:1764` 的 `bcm_enet_init` 依次调 `rdpa_core_ready → rdpa_init_system → wan_serdes_auto_init → mac_drivers_init → phy_drivers_init → bgw_lport_phy_probe → sw_init → enetxapi_queues_init → enetxapi_post_config`；netdev ops 在 `enet.c:993-1008`、设 netdev 在 `enet.c:1555+`；link 状态注册在 `port.c:609-640`；per-port MAC 已接 NVRAM（`SOURCE-PREP.md:572-600`）。
- 历史障碍：`port/enet/UNIMAC-FEASIBILITY.md` §3.1 记录旧观察“enet 未定义 21 个 `rdpa_*`、17 个 `bdmf_*`”；根因 `rdpa_gpl` 只提供函数指针表占位，需要 RDPA 核心（原厂 4.1 的 `rdpa.ko` 不可加载），因此历史转向 GPL XRDP。当前 `nm -u` 核对显示 `bcm_enet_probe.ko` 的 197 个未定义符号中，`rdpa_*/bdmf_*/bgw_*/drv_*/sysb_*/mac_*/phy_*/lport_*` 等已由 `rdpa_core_probe/rdpa_gpl_probe/bdmf_probe/bcm_lport_phys/bcm_support_probe` 覆盖（仅余内核导出），说明 **6.18 编译链接已通**；但 `rdpa_core_probe.ko` 仍有 224 个未定义、`rdpa_gpl_probe.ko` 22 个未定义待与内核/模块导出逐项核对，且 p45–p55 日志显示当时一起加载曾 Oops。
- `port/wifi/REPORT.md` 提示：DHD 侧 `Runner=1` 剩 27 个 `rdpa_*/bdmf_*/sysb_recycle_to_feed_cb` 未解析，无线与有线若共享 RDPA 内核侧会互相牵连；6.18 需 `ndo_siocdevprivate`（`enet.c:993-1008` 附近注释标注“!6.18 需 siocdevprivate”，是否已改有待确认）。

**可行性判断**
- 编译/链接层面：B 已具备，可作为“全功能目标”继续推进（交换/多口/2.5G/runner 加速都依赖它）。
- 运行时层面：B 需要 RDPA 完整对象模型在 6.18 下初始化成功（`rdpa_init_system`、runner、DMA 环、中断、SF2/`bcmsw`），这与 M3–M7 揭示的 RDPA/XRDP 初始化顺序、UBUS/RQ 窗口、DMA 环问题高度重叠；直接把 M8 押在 B 上会在“能否起来”与“起来了是否稳”两处同时引入大未知。
- 建议：**M8 主线=A**，B 作为并行/后续评估；若 A 的 PHY/link 根因在限定步数内无法解决，再切换 B 做 bring-up（先只加 `bcm_enet_probe` + 依赖模块，压 `enet.c:1764` 初始化顺序并记录首错）。

### 必须回答的未决问题（M8 决策门）

1. p117–p138 `phy_poll` 一直 link=0 的根因是什么？（MDIO 地址/XPON 配置/PHY 复位/时钟门/`phy_bp_parsing_6858` 映射/`lport` 共享 MDIO 冲突）
2. `port0..3` 的真实 PHY 型号与 MDIO 地址（`addr=port+1`，`0x01/0x02/0x03/0x04`）是否与 `boardparms.c:1579-1638`（`PhyId0=0x01|GMII`、`PhyId1=0x02`、`PhyId2=0x03`、`PhyId3=0x04`）一致？`eth0` 是否占用 port0 还是 WAN？
3. p140 的 1 Gbps 链路到底是谁建立的（bootloader 自协商？XRDP `mac_dev_enable` 默认态？对端交换机）？`cfg_get(1000)` 返回 -1 在该路径下意味着什么？
4. XRDP 栈下多口队列如何分配：`qm_q=160+port`、`scheduler/bbh=port`、RXQ 映射（`ring34` vs `q268→ring0`）是否对 port0..3 都成立？`quantum=255` 是否足够？
5. 5 个口里是否存在 `bcmsw`/交换芯片（`docs/reference/IMMORTALWRT-PORT-PLAN.md:44` 称“5 口交换 + 1 XFI”），还是 4 GPHY + 1 外部 PHY 直连 MAC？`sf2.c` 是否在 M8 范围？
6. B 路线 `rdpa_core_probe`（224 未定义）/ `rdpa_gpl_probe`（22）剩余未定义是否全部有模块/内核导出？`ndo_siocdevprivate` 是否已适配？
7. `port/enet` 的 DMA 环（`enet_ring.c`）与 RX 回收在 6.18 下是否需要重写（FPM `do_not_recycle`、ring17/18）？

---

## 3. 子任务包、上板判定、失败假设与回滚

> 写域均限定在各自子任务内；上板动作由 lead 统一调度（本调研不接触板子）。

### T1（PHY/MDIO 根因）——写域：`port/xrdp/analysis/m8-phy-mdio.md`（仅记录）+ 若需代码：`port/xrdp/xrdp_m3_probe_main.c`（参数/诊断打印）
- 目标：用 `phy_dump_mdio` 读 port0..3 的 reg0/1/9/10，与 boardparms PHY 地址对拍；定位 link=0 根因。
- 上板判定信号：dmesg 出现每口 `PHY ... reg0=...`、link 位稳定为 1/0 与对端端口状态一致；`phy_poll` 轮询打印 `link=1`。
- 失败假设：MDIO 时钟/复位未开；`BUS_TYPE_6858_LPORT` 在 6.18 下 bus 映射错误；PHY 地址不是 `port+1`；PHY 需要 bootloader 已初始化而 6.18 复位后未配置。
- 回滚：仅加诊断参数/打印，保持 `phy_init=0` 默认回退到 p140 行为。

### T2（link_cfg 打开与速度/双工/流控）——写域：`port/xrdp/xrdp_m3_probe_main.c`（`link_cfg` 路径）+ `port/owrt-test/`（测试脚本/日志）
- 目标：基于 T1 结果打开 `link_cfg=1`，验证 `cfg_set(speed/duplex)`、`pause_set`、`XLMAC RX_MAX_SIZE` 正确，1 Gbps 收发不回退。
- 上板判定信号：日志 `LINKCFG rc=0`、`RX_MAX_SIZE=...`、host 侧 `ethtool` 显示 1000Mb/s Full、ARP/ICMP/ping 正常；`phy_init=0 link_cfg=1` 与 `phy_init=1 link_cfg=1` 对比。
- 失败假设：`cfg_get(1000)` 返回 -1 导致 speed 未设置；`pause_set` 入参 `src_mac` 类型/端序在 6.18 错；XLMAC 速度枚举与 6858 不匹配。
- 回滚：保留参数开关，`link_cfg=0` 即 p140 基线。

### T3（多口队列与 `tx_setup` 抽象）——写域：`port/xrdp/xrdp_m3_probe_main.c`（`tx_setup`/`lport_bringup`）+ 分析 `port/xrdp/analysis/m8-multiport-queues.md`
- 目标：把 `qm_q=160+port`、`scheduler/bbh=port`、`quantum=255` 变成可参数/可查询表；让 `lport_ports=0xf` 下 4 口都能建队列并跑 `tx_test`。
- 上板判定信号：每口 `tx_test` 发 N/收 N；`rdd`/QM 状态每口 `tot_pkts` 增长；IRQ 计数与 ring 对应；host 侧逐口抓到回包。
- 失败假设：QM 队列基址不是每口 160 步进；bbh/scheduler 索引需按 runner 分配而非 port 号；`rdd_set_queue_enable` 对部分口返回错误；`quantum=255` 在多口下饥饿。
- 回滚：默认保持单口 `tx_port` 逻辑，多口为 opt-in 参数。

### T4（薄 netdev 接入）——写域：新增 `port/xrdp/` 内 netdev 胶水文件 + ImmortalWrt target 设备树/包配置（具体路径由 lead 确认后再定）
- 目标：`ndo_open/stop/start_xmit/change_mtu/get_stats64` + NAPI RX + carrier 联动；把 RX ring 帧交给内核，TX 走现有 FPM/RDD_CPU_TX；桥入 `br-lan`。
- 上板判定信号：`ip link` 出现 `ethX`，`ip addr add` 后 ping 通；`brctl`/`bridge link` 正常；`dmesg` 无 WARNING；`ip -s link` 计数与 ring 一致。
- 失败假设：probe 的 auto-reply 路径与 netdev 抢包需关闭；FPM 分配/recycle 在 NAPI 上下文不安全；netdev 启停时 ISR 与 `ndo_stop` 竞态；6.18 `net_device_ops` 签名（`ndo_siocdevprivate`）需适配。
- 回滚：保留 `mode=probe` 参数，默认仍走原 auto-reply 探针；netdev 未启用时不影响 p140 验证。

### T5（steady-state：SA/flow/ring0/q268 + recycle 压测）——写域：`port/xrdp/`（`ring34`/默认路径参数、recycle 逻辑）+ `port/owrt-test/` 压测脚本
- 目标：验证 `ring34=0` 默认路径 q268→ring0；SA 学习后流量不再全 reason=16；feed/recycle 水位在 >10k 包下正常。
- 上板判定信号：`IRQ 40/52` 等按预期计数；`ring0 rx>0`；`freed>0`；长跑无 `queued` 堆积/OOM。
- 失败假设：SA 学习依赖 host 配置未下发；`q268` 仍需 `ring34` 手工疏通；recycle 阈值/credit 参数未调；DMA 环回绕。
- 回滚：参数化默认仍走 `ring34=1` 的已验证单口路径。

### T6（路线 B 评估，可选并行）——写域：`port/enet/` 与 `immortalwrt/package/kernel/bcm6858-drivers/`（仅当 lead 批准）
- 目标：逐项核对 `rdpa_core_probe`/`rdpa_gpl_probe` 剩余未定义；单独加载 `bcm_enet_probe.ko` 记录首个失败点（若允许上板）。
- 判定信号：`bcm_enet_init` 打印到哪一步；`ethX` 注册与首包。
- 回滚：卸载/不 AUTOLOAD enet 及 rdpa-core，保持 XRDP 现网。

---

## 4. 多口 / 2.5G / SFP / WAN 的阻塞点与建议顺序

### 4.1 硬件与当前驱动事实

- 板参（`port/support/boardparms.c:1579-1638`，`g_bgw320_505`）：`portMap=0x1f`；`PhyId0=0x01|BP_GMII`（→eth0）、`PhyId1=0x02`（→eth4）、`PhyId2=0x03`（→eth3）、`PhyId3=0x04`（→eth2）、`PhyId4=0x1e|BP_XFI|BP_PHY_EXTERNAL`（→eth1，外部 PHY 30=BCM54991L）。per-port MAC 已按 `eth0=base+0, eth1=+1, eth2=+3, eth3=+4, eth4=+5` 分配（`SOURCE-PREP.md:574-580`）。
- 文档口径（`docs/reference/IMMORTALWRT-PORT-PLAN.md:44`）：“5 口交换 + 1 XFI；netdev eth0(GMII 1G)/eth1(XFI 2.5G)/eth4(GMII 1G)；SFP 座是 PON 光口无 netdev”；`SOURCES-INVENTORY.md:246` 则称 eth0=ONT(WAN)、eth1=BCM54991L 5GbE、eth2-4=1GbE GPHY（4.1 厂商固件视角）。两种口径需在 M8 用 DTS/boardparms 与实测对拍定稿。
- 外部 PHY / 2.5G：`port/enet` 有 `phy_drv_ext3.c`/`phy_bp_parsing_6858.c:138,152-155`（EXT3）、`phy_drv.c:147-184`（`PHY_EXT3` 注册）、`bcm54991_b0_firmware.h`（BCM54991L firmware；参考 `SOURCES-INVENTORY.md:246` 提到 4.1 启动时上传 `blackfin_b0_firmware.bin`）；`enet.c:97-122` 的 `bgw_ext3_xfi10g`、`bgw_ext3_eee`、`enet.c:181` 的 `set_mac_cfg_by_phy`（EXT3 2500M→MAC_SPEED_10000）都是 enet 路线专用补丁，**XRDP 路线没有对应实现**。
- SFP/PON：SFP 座是 PON 光口，无独立 netdev；`port/support/boardparms.c:1591`（`bp_usGpio_Intr=GPIO_32`，光模块存在检测）、`:1550-1557`（SFP SerDes SIGDET/MODDEF GPIO 57-60/24-27 仅部分板型）、`:1402`（`968481PSFP`）、`GPON`/`PON_TXEN=GPIO59`。WAN SerDes 初始化已自写：`port/support/bcm_wan_serdes.c`（`auto_init=1` 默认，`wan_serdes_auto_init()` 由 enet 路径调度，`SOURCE-PREP.md:609-642`）。但 **PON 数据面（BPCM/BBH_PON/OMCI/GPON MAC）未打通**，`SURVEY.md:152-158,244-255` 与 `EVIDENCE.md:63` 说明“phylink/sfp 框架在，但缺 6858 PON MAC；社区做法是外接 SFP ONT 绕过”。
- 交换：若确为 5 口交换，`port/enet/sf2.c`（含 `REG_WAN_PORT_MAP` 等）与 `bcmsw` 驱动目前不在 6.18 加载清单；`UNIMAC-FEASIBILITY.md` 说明 6858 无 UNIMAC，数据路是 `XLMAC→XRDP XLIF→BBH→QM→Runner→CPU ring`，所以“多口”在 XRDP 栈下是多个 XLMAC/LPORT 直出，是否需交换芯片要等问题 5 定论。

### 4.2 阻塞点

| 依赖 | 阻塞点 | 建议归属 |
|---|---|---|
| 多口 GPHY | 端口↔PHY 地址映射、MDIO 总线共享、每口队列/调度器分配、NAPI/netdev 多实例 | M8（T1–T4） |
| 2.5G / 外部 BCM54991L | EXT3 PHY 驱动在 XRDP 栈下无实例；XFI/SerDes lane、`blackfin_b0_firmware` 加载；`ext3_xfi10g` 选择；2500M→XLMAC 10G 映射 | M9（先只做检测/不承诺 2.5G） |
| SFP/PON | 无 6858 PON MAC 驱动；SFP cage 仅光纤 PON；GPIO_32 模块检测、I2C2 (23/24) EEPROM（`GponOpticsType=LEGACY`）；BPCM/BBH_PON 数据面 | M9+（或外接 SFP ONT 绕过） |
| WAN | `wan_serdes_auto_init` 目前挂在 enet 路径；XRDP 栈需自行调用或独立初始化；WAN 口（若 eth0=ONT）数据路需单独确定 | M9 |

### 4.3 建议顺序

1. T1 → T2（先把单口 PHY/link 做成可控，1 Gbps 稳定）；
2. T3（多口队列/调度抽象）→ T4（薄 netdev 接入 br-lan，LAN 多口可用）；
3. T5（steady-state + recycle 压测）；
4. M9：EXT3/2.5G（BLACKFIN 固件、XFI link）→ SFP/PON 检测与 WAN；交换芯片若确认存在再评估 `sf2/bcmsw` 或路线 B。

---

## 5. 现存未知清单

1. **PHY link=0 根因**（p117–p138）：MDIO 地址/总线/PHY 复位/时钟门/`phy_bp_parsing_6858` 映射皆未排除；`phy_dump_mdio` 是否已拿到过非零/合理 reg 值待查日志。
2. **6858 EGPHY 型号与 MDIO 地址**：`addr=port+1` 与 boardparms `PhyId0..4`、`PHY_TYPE_6858_EGPHY=5` 的对应关系未实测确认。
3. **p140 真实链路建立者**：bootloader 遗留态 vs `mac_dev_enable` 默认；`cfg_get(1000)` 返回 -1 的来源与后果。
4. **多口队列模型**：`qm_q=160+port`、`scheduler/bbh=port`、`quantum=255` 是否对 port0..3 通用于所有口；`rdd*` 返回值与 QM 分配表。
5. **5 口交换 vs 4 GPHY+1 XFI**：`bcmsw`/`sf2` 是否存在于 BGW320-505 实际数据路；DTS 与 boardparms 口径不一致需定稿。
6. **EXT3/BCM54991L**：6.18 XRDP 栈下 EXT3 PHY 驱动、firmware 上传（`blackfin_b0_firmware`）、XFI/2500M 配置均未实现；`phy_drv_ext3.c` 与 `bcm54991_b0_firmware.h` 未接入编译/初始化。
7. **SFP/PON**：GPIO_32 光模块检测、I2C2 EEPROM（GPIO 23/24，`GponOpticsType=LEGACY`）、PON TXEN GPIO59 与 BPCM/BBH_PON 数据面未打通；SFP 无 netdev。
8. **WAN 初始化归属**：`wan_serdes_auto_init()` 仅 enet 调用，XRDP 路线需决定显式调用点；WAN 是 eth0 还是专用路径未知。
9. **路线 B 未定义符号**：`rdpa_core_probe.ko` 224 未定义、`rdpa_gpl_probe.ko` 22 未定义中，除内核导出外是否还有缺口；`bcm_enet_probe.ko` 在 `port/enet/Makefile` 的 `bgw_ext3_xfi10g` 等 BGW 补丁下运行时行为未知。
10. **6.18 API 适配**：`enet.c:993-1008` 的 `ndo_siocdevprivate` 是否已改；`enet_ring.c` DMA 环在 6.18 下的兼容性；`runner.c` 约 200 个 `rdpa_*` 引用与 `RDPA100/RNR` 未解析符号。
11. **SA/flow 稳态配置**：主机侧 ARL/flow-cache 初始化顺序与 `tcam_trap=2 tcam_post_lport=1 context_cfg=1 def_flow=1` 的生产化固化。
12. **p140 日志细节**：`p140-dmesg.txt`/`p140-cap-report.txt` 中 `LINKCFG rc=`、`LPORT bring-up done rc=`、`RX_MAX_SIZE` 具体值未逐行核对（若 `link_cfg=0` 则可能无该行，需确认）。
13. **WiFi/有线共存**：`port/wifi/REPORT.md` 显示 DHD 侧仍依赖 RDPA/Runner 符号（27 个未解析），有线 XRDP 栈与 WiFi/DHD 共享中断/内存/时钟域的影响未评估。

---

### 附：关键路径速查

- XRDP 探针：`port/xrdp/xrdp_m3_probe_main.c`（PHY `:3759-3927`、lport `:3936-4072`、tx `:1881-1937`）；`port/xrdp/M3-DESIGN.md`；`port/xrdp/analysis/m7-final-status.md`；`port/xrdp/analysis/tx-path-audit.md`。
- lport/PHY 驱动：`port/drivers/lport/`（`lport_drv.c`、`lport_mdio.c`、`lport_intr.c`、`serdes_access.c`）、`port/drivers/phys/`（`bus_drv_6858.c`、`phy_drv_6858_egphy.c`、`phy_bp_parsing_6858.c`、`phy_drv_ext3.c`、`bcm54991_b0_firmware.h`、`phy_drv.c`）。
- 生产候选：`port/enet/`（`enet.c`、`port.c`、`runner.c`、`rdp_ring.c`、`bp_parsing.c`、`sf2.c`、`bgw_lport_phy_parse.h`、`UNIMAC-FEASIBILITY.md`）；`port/enet/enet.c:1764` 初始化链、`:993-1008` netdev ops、`:181/:257` link/PHY 回调、`:97-122` BGW 补丁。
- support：`port/support/boardparms.c:1579-1638`、`bcm_mac.c`、`bcm_wan_serdes.c`。
- 打包：`immortalwrt/package/kernel/bcm6858-drivers/Makefile`。
- 参考文档：`docs/reference/IMMORTALWRT-PORT-PLAN.md:44`、`SURVEY.md:152-158,244-255`、`SOURCES-INVENTORY.md:246`、`EVIDENCE.md:63`、`PORT-SCOPE.md:475-489`、`ROADMAP.md:6,28-29`。
