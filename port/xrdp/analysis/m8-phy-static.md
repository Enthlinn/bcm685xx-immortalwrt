# M8 PHY/MDIO 静态调研报告（phy-static）

- 范围：BGW320-505 / BCM96858 / 6.18.69 XRDP 栈的 PHY、MDIO、LPORT 映射与 link bring-up 静态分析；不占板、不改源码、不构建。
- 证据基线：`port/xrdp/xrdp_m3_probe_main.c`、`port/drivers/phys/`、`port/drivers/lport/`、`port/boardparms/boardparms.c`、`port/owrt-test/logs/`（p101/p125b/p126/p128/p132/p133/p140/p147）与 `kernel-4.1.45` 原厂参考、`linux-6.18.69`。
- 置信度：**高**=源码/日志直接闭合；**中**=单一来源或需一次读数验证；**低**=推断/待补测。
- 更新时间：2026-12-26（含 B1 `p147` 现场）。

## 0. 结论速览

1. **p117–p138 的 link=0 不是 MDIO 地址错，也不是 PHY 无响应**：`brcm_read_status()` 读 `AUXSTAT(0x19)` bit2（`phy_drv_brcm.c:76-129`），日志的 `poll[] link=0` 是 `phy->link` 缓存；同一时期 `BMSR(0x01)` bit2 为 0（`0x79c9`），且 `p147` 证明约 15 s 后同一地址 `0x02` 读到 `0x79ed`（bit2=1）。**根因是 bring-up 轮询窗口太短（p147 约 7 s，且 pass2 又重跑 `mii_init` 重置 AN）+ `link_cfg` 只在 bring-up 末尾执行一次、link=0 时直接跳过且不重试**。置信度：高。
2. **p140 的 `phy_init=0 phy_poll=0 link_cfg=0`**（`p140-insmod-console.txt:22,25`）等于主动跳过全部 PHY/EGPHY、状态轮询和 link 配置；它仍执行 `mac_drivers_set`→`mac_driver_init`→逐口 `mac_dev_init/eee_set(0)/mtu_set(1522)/enable`，因此 LPORT/XLMAC/数据面能通，但**没有 phy 对象、没有 AN 后 speed/duplex/pause 配置，也没有 `RX_MAX_SIZE` 之外的速率适配**。置信度：高。
3. **p147 新证据的直接解释**：`lport_ports=0x2`（只使能 LPORT1=LAN1）时，`phy_poll=30` 两轮 30 次（`p147:455-515`）全部 `link=0`；`link_cfg` 在 63.27 s 以 `link=0` 跳过并返回 0 non-fatal（`p147:522-526`）；随后 `phy_scan` 在 78.66 s 读 `port=1 addr=2 reg1=0x79ed`（link=1），但 `phy_obj->link` 仍是上次 poll 的 0（`p147:966-987`）。也就是**现象发生在窗口外，不是寄存器/路径错**。
4. **端口映射**：boardparms 5 个 PHY（`PhyId0=0x01`、`PhyId1=0x02`、`PhyId2=0x03`、`PhyId3=0x04`、`PhyId4=0x1e|XFI|EXTERNAL`，`boardparms.c:1617-1664`）；host 实测 LAN1 = **LPORT1 / vport2 / MDIO addr 2**（`p147:966`）。2.5G/BCM54991L（外部 PHY addr `0x1e`，XFI/EXT3 + blackfin 固件）在 XRDP 栈无驱动/固件上传实现，**M8 不承诺**。置信度：高/中（见 §2 的口径冲突）。
5. **多口队列**：当前只有共享 CPU 数据 ring 3（TC0/low）与 ring 4（TC1/high）（`xrdp_m3_probe_main.c:674-682, 730-739, 2247-2280`），不是每口独立 ring；vport 0..39 全绑 CPU_OBJ0；TX 全局单口（`tx.port`、`desc.lan=1` 硬编码、`wan_flow_source_port=port+1`，`:1861-1862, :1881-1937`）。最小多口抽象 = 每口 `tx` 状态 + 每口 DS 队列/BBH 映射 + RX 按 `vport/src_port` 分发（`info` 已在 `:1703,:1711` 解析）。置信度：高。
6. **薄 netdev**：XRDP 已提供 RX ring IRQ/取包/FPM、QM 发送、每口 MAC 基址（`SOURCE-PREP.md:574-580`）：缺的只是 `net_device_ops`/NAPI/vport→netdev 映射/链路状态与 MTU 转发；可用 fixed-link 或简单 carrier 轮询先不引入 phylink。repack slack 仅 **68,612 B**（`p140-repack.txt:10`），新 ko 风险高，建议并入现有 ko 并 strip 后再量。置信度：中。

---

## 1. p117–p138 link=0 与 p140 参数

### 1.1 判据链（源码）

| 层 | 源码 | 行为 |
|---|---|---|
| 参数 | `port/xrdp/xrdp_m3_probe_main.c:161-179` | `lport_ports`(default `0x1`)、`phy_init`(default `true`)、`phy_poll`(default `30`)、`link_cfg`(default `true`) |
| PHY 驱动初始化 | `:3752-3768` | `phy_drivers_set()` + `phy_driver_init(PHY_TYPE_6858_EGPHY)` |
| 每口 PHY 创建/初始化 | `:3770-3836` | `phy_dev_add(EGPHY, addr=port+1)`、`phy->mii_type=GMII`、`bus_drv_get(6858_LPORT)`、`phy_dev_init()`（见 `phy_drv_6858_egphy.c:95-116` → `mii_init()`） |
| 状态读取 | `port/drivers/phys/phy_drv_brcm.c:44,76-129` | `brcm_read_status()` 读 `AUXSTAT(0x19)`；`link=(val>>2)&1`、speed/duplex/pause 从 `mode=(val>>8)&7` |
| 轮询 | `xrdp_m3_probe_main.c:3726-3749, 3814-3827` | 每轮 `phy_dev_read_status`，打印 `PHY port=%d addr=%u poll[%d] rc=%d link=%d ...`；`link=1` 提前返回，否则 `msleep(100)` |
| 两轮逻辑 | `:3814-3831` | 第一轮后若 `!phy->link`：`msleep(200)`、**再次 `phy_dev_init()`（再次 reset/AN）**、`msleep(100)`、第二轮 poll |
| link 配置 | `:3877-3927` | 仅 `phy->link` 为 1 时执行 disable→cfg_get(忽略 rc)→按 PHY speed/duplex 写 cfg→pause_set→enable；link=0 打印 `LINKCFG ... skipped` 并 `return 0` |
| 诊断 | `:5218-5250` | `DIAG phy_scan` 直接读 `regs[0,1,2,3,9,10,17]`，`link=(v[1]>>2)&1`（即 BMSR bit2）；`phy_obj->link` 为对象缓存值 |
| AN reset | `port/drivers/phys/phy_drv_mii.c:269-292` | `mii_init()`：写 BMCR RESET、设置 AN/PAUSE/REPEATER、`mii_speed_set(1000, FULL)`（重新启动 AN） |

**关键点**：日志里 `poll[] link=X` 来自 `brcm_read_status()` 的 **AUXSTAT bit2**；`DIAG phy_scan` 的 `link=X` 来自 **BMSR(reg1) bit2**，两者是不同寄存器，且在 `p147` 中 `phy_scan` 读 `reg1=0x79ed` 时并没有再次调用 `phy_dev_read_status()`，所以 `obj_link` 仍然是旧值 0。置信度：高。

### 1.2 日志证据（p117–p140）

- `p125b-insmod-console.txt`：load t=114.336 s，bring-up start t≈114.34；`:426`（port0 addr1）与 `:502`（port1 addr2）两轮共 30+30 次 `poll link=0`；diag 在 t≈151.8–152.0（`:1016-1035`）读到 port1 addr2 `reg1=0x79ed` link=1，但 `phy_obj=present obj_link=0`。
- `p126-insmod-console.txt`：load t=144.308 s，bringup 146.8–175.66 s；`:409/485/561/637` 四个口最终都 `link=0`；dmesg 的 diag 在 t=182.8–183.4 s 显示 port1..3 addr2 `reg1=0x79ed` link=1、obj_link=0。
- `p128-insmod-console.txt`：load t=158.500 s；`:419/495/571/647` 四口 poll 全 0；diag t≈192.9 见 addr2 `0x79ed` link=1、`phy_obj=present obj_link=0`。
- `p132`/`p133`：显式 `ph_link_cfg=0 phy_init=0 phy_poll=0`（`p132:5`、`p133:5`）——这是后续 p140 方案的预演；load 行 `link_cfg=0 ... phy_poll=0`。
- `p140-insmod-console.txt:22,25`：`P5='link_cfg=0 phy_init=0 phy_poll=0'`，loaded 行 `link_cfg=0 ... phy_poll=0`；无任何 PHY poll/EGPHY 行。
- **p147（B1，最新）**：`p147:11` `P1='stage=3 enable_writes=1 lport_ports=0x2 ...'`；`:22` `P5='link_cfg=1 phy_init=1 phy_poll=30'`；`:25` loaded t=51.654 s；`:448` port1 PHY bring-up start；`:450-453` before `reg0=0x1140, reg1=0x79c9, reg9=0x0e00, reg10=0x0000`；`:454` pass1 rc=0；`:455-484` 第一轮 poll 0..29 全 link=0；`:485` pass2 rc=0；`:486-515` 第二轮 poll 0..29 全 link=0（最后 63.115 s）；`:516-517` `EGPHY:GMII:0x2 - Link Down`；`:518-523` after `reg0=0x1000, reg1=0x79c9, reg9=0x0f00, reg10=0x0800`，`link=0 speed=unknown duplex=unknown`；`:524` bring-up rc=0 non-fatal；`:525` `LINKCFG port=1 skipped: PHY link=0`；`:526` link_cfg rc=0 non-fatal；`:527` stage3 complete；diag 在 `:966-1005`（t=78.66–79.42 s，**距轮询结束约 15.4 s**）：`:968` port0 addr2 `reg1=0x79e9`；`:987` **port1 addr2 `reg1=0x79ed`（bit2=1，link=1）但 `obj_link=0`**；`:985/:1005` addr5 `rc=-3`（不存在）。
- 时间差：`mii_init` pass1 约 56.05 s → 第二轮 `mii_init` 约 59.77 s → link 在 78.66 s 出现；从第二次 AN 起算约 **18.9 s**。`phy_poll=30` 两次轮询窗口合计仅约 **6.6–7 s**。置信度：高。

### 1.3 p140 实际做了什么/漏了什么

p140 日志（`p140-insmod-console.txt:423-463`）与实现（`xrdp_m3_probe_main.c:3931-4083`）：

1. `mac_drivers_set()`（`mac_drv.c:41-95`）：注册 MAC 驱动集（含 LPORT）→ `rc=0`（p140:424）。
2. 逐口 `mac_dev_add(MAC_TYPE_LPORT, port, GPHY)`（`:425-428`，p140 为 `lport_ports=0xf` 四口）。
3. `mac_driver_init(MAC_TYPE_LPORT)`（`:444`）→ `port_lport_drv_init()`（`mac_drv_lport.c:342-353,406`）→ `lport_init_driver()`（`lport_drv.c:780-849`）：SERDES、中断、MDIO bus、`lport_reinit_driver`、`lport_mdio_cfg_rearm`、XLMAC、QEGPHY、RGMII、LED 初始化。
4. 逐口：`mac_dev_init`（`mac_drv_lport.c:42-77`，取得/初始化 dev、统计与使能状态）→`mac_dev_eee_set(0)`（`lport_set_port_eee` 配置 `xlmac_eee_ctrl` 关闭 EEE，`lport_drv.c:1393-1435`）→`mac_dev_mtu_set(1522)`（`lport_port_mtu_set` 写 `xlmac rx_max_size` 与 MIB gport，`lport_drv.c:1336-1368`；p140 日志 `xlmac_rx_max_size=1518->1522`，`:448,452,456,460`）→`mac_dev_enable`（`mac_dev_enable` 使能 `xlmac rx_en/tx_en` 等，p140:449,453,457,461）。
5. `phy_init=0` 跳过 `phy_drivers_set`/`phy_driver_init(EGPHY)`/`phy_dev_add`/`phy_dev_init`/link 状态轮询（`:4022-4034, 3779`）；`link_cfg=0` 跳过 `link_cfg`（`:4035`）。

**漏掉（相对 PHY 完整路径）**：
- 没有 `phy_drivers_set()`/`phy_driver_init(PHY_TYPE_6858_EGPHY)`（IMPORTANT：`mac_drv_lport.c` 本身不会调用，见 `xrdp_m3_probe_main.c:3752-3758` 注释）→ 没有 EGPHY 寄存器/AN 驱动；`mii_init`/`mii_phyid_get` 未执行，`bcm_lport_phys` 仅处于可调用状态而非 PHY 已初始化。
- 没有 PHY 对象、没有 `phy->link`/`speed`/`duplex`/`pause_rx/tx`，因此 `link_cfg` 的 `set_mac_cfg_by_phy` 等价逻辑（disable→`cfg_get`→`cfg_set(speed,duplex)`→`pause_set`→`enable`，`:3877-3927`）完全没有跑：MAC 的 speed/duplex/pause 保持缺省/旧值，**不是按 PHY 协商结果设置的**。
- 没有 `MAC` 速率映射（`xrdp_m3_mac_speed_from_phy`，`:3858-3869`）；对于 10/100/2.5G 或半双工等场景无保证。
- 注意：`RX_MAX_SIZE` 在 p140 **有**被 `mtu_set(1522)` 更新（日志 1518→1522），这一点不是 p140 的缺陷；缺少的是 PHY 状态/link 配置相关部分。
- `mac_dev_enable` 仍然执行并成功，所以 p140 的 LAN1/数据面可以工作；但属于“不依赖 PHY bring-up 的快速路径”，不等于链路/PHY 配置验证通过。置信度：高。

### 1.4 修正后的结论（更新旧 plan 的 PH1 假设）

- 旧 `M8-PHY/M8-netdev-phy.md` 把 p117–p138 link=0 的根因列为“MDIO 地址/总线/PHY 复位/时钟门未排除”；p147 已排除地址/总线/路径错误（addr2 reg1 读到合法 `0x79e9/0x79ed`、ID `0xae025381`）。
- 直接原因是**窗口不够 + pass2 重置 AN + link_cfg 不重试**：第一轮和第二轮都没等到 AN 完成，link_cfg 在窗口结束瞬间跳过；约 15 s 后物理 link 才 up，但 probe 生命周期中不再 poll/link_cfg。
- 次要待确认：`brcm_read_status()` 的 `AUXSTAT(0x19)` bit2 是否与 `BMSR(0x01)` bit2 在 78.66 s 同时为 1；p147 diag 只打印了 reg1，没打印 reg `0x19`。需要一次加入 `0x19` 的诊断读数确认（置信度：中）。

---

## 2. 端口 → PHY → lport → vport 映射

### 2.1 boardparms（源码证据，`port/boardparms/boardparms.c:1579-1638`）

| 条目 | 值 | 注释/含义 |
|---|---|---|
| `bp_ulPortMap` | `0x1f`（`:1602`） | 5 个 port |
| `bp_ulPhyId0` | `0x01 \| MAC_IF_GMII`（`:1603`） | `eth0`，addr 1，GMII |
| `bp_ulPhyId1` | `0x02 \| MAC_IF_GMII`（`:1617`） | `eth4`，addr 2，GMII |
| `bp_ulPhyId2` | `0x03 \| MAC_IF_GMII`（`:1621`） | `eth3`，addr 3，GMII |
| `bp_ulPhyId3` | `0x04 \| MAC_IF_GMII`（`:1625`） | `eth2`，addr 4，GMII |
| `bp_ulPhyId4` | `0x1e \| MAC_IF_XFI \| PHY_EXTERNAL \| PHY_INTEGRATED_VALID`（`:1607`） | `eth1`，外部 PHY 30（0x1e），XFI，即 BCM54991L/2.5G–5G |

（位号/行号以当前源码为准；`bp_ucPhyDevName` 与上面的映射对应。）

### 2.2 LPORT / XLMAC / vport / flow

- `xrdp_m3_flow_maps[]`（`xrdp_m3_probe_main.c:2284-2299`）：
  - `port0 = XLMAC1_0_RGMII`：BB_ID_RX=39 → RX flow `256+39=295` → `LAN0 vport1`
  - `port1`：BB_ID_RX=33 → flow `289` → `LAN1 vport2`
  - `port2`：BB_ID_RX=35 → flow `291` → `LAN2 vport3`
  - `port3`：BB_ID_RX=37 → flow `293` → `LAN3 vport4`
  - `port4 = XLMAC0_0_10G`（XFI）：BB_ID_RX=31 → flow `287` → `LAN4 vport5`
- BBH 编号（`docs/plans/M8-wan-wifi.md:83`、`tx-analysis.md:45`）：`0=XLMAC1_0_RGMII, 1=XLMAC0_1_2P5G, 2=XLMAC0_2_1G, 3=XLMAC0_3_1G, 4=XLMAC0_0_10G, 5=XLMAC1_1_RGMII, 6=XLMAC1_2_RGMII, 7=XLMAC1_3_RGMII`。
- **host 实测**：`p147:966` 诊断行明确写 `board host LAN1=port1/vport2, boardparms phy1=addr2; bringup assumes addr=port+1; LPORT MDIO bus has no per-port select so rows repeat per port`。`p101-summary.txt` 同样确认 host 线在 **LPORT1/addr2**，且 `RX# ... vport=2(LAN1)`。
- 汇总（实测可确认部分）：
  - **LAN1（host 口）**：LPORT1 / vport2 / MDIO addr2 / GMII / `PhyId1→eth4` 标签。置信度：高。
  - **LAN2/LAN3**：按 flow_map/boardparms 地址应为 LPORT2→vport3→addr3 (`eth3`)、LPORT3→vport4→addr4 (`eth2`)；需要上板逐口插线确认标签对应（源码+boardparms，板测未逐口验证）。置信度：中。
  - **LAN4 / 2.5G/EXT3**：`port4 = XLMAC0_0_10G (XFI)`、`vport5`、flow287；boardparms 外部 `PhyId4=0x1e`（30），`eth1`。这是外部 BCM54991L / 2.5G–5G 路径，**不是内部 EGPHY**；不能按 `addr=port+1` 的 EGPHY 方式初始化（port4+1=5，p147 addr5 `rc=-3` 正说明不存在 EGPHY addr5）。置信度：高（结构）；LAN4 与 eth1 的物理标签待板测。
  - **port0**：`XLMAC1_0_RGMII`、addr1、`PhyId0→eth0`；文档对它是 WAN/ONT 还是 1G LAN 有分歧（`M8-netdev-phy.md:155-156` 引 `IMMORTALWRT-PORT-PLAN.md:44` 与 `SOURCES-INVENTORY.md:246`）。**在 WAN/port0 上不要贸然启用 PHY/link_cfg**，留 M9/WAN 归档。置信度：高（分歧本身）。
- **13D 标签表**：全仓搜索 `13D`/`13d`/标签相关未找到任何 13D 端口标签表；本树没有该表，只有上述 boardparms/vport 命名。置信度：高（本仓内无）。
- MDIO 总线：LPORT MDIO 没有 per-port select（`p147:966` 注释及 diag 实现 `:5218-5250` 对每 port 重复读相同 addr 序列）；PHY 地址 1..4 可读；addr5/0x1e 在无 EXT3/XFI 初始化下不可读。p140 日志中 addr 1..4 的 ID 都返回 `0xae025381`，需要靠 `reg1` 的 link 位区分当前哪个 PHY 真正 link（p147 中只有 addr2 是 `0x79ed`）。置信度：高（日志）。

### 2.3 2.5G/EXT3/blackfin 缺失的影响（只记结论）

- `phy_drv_ext3.c:36-41,70-128` 支持 8488x/84891/54991（含 54991L blackfin），但 `ADDR 0x1e` 走 XFI/SERDES + 固件上传；XRDP 栈没有调用 EXT3 驱动、没有 `blackfin_b0_firmware.bin` 上传、没有 `bgw_ext3_xfi10g/set_mac_cfg_by_phy`（`M8-netdev-phy.md:157,166,186`）。
- 因此 M8 只能对内部 EGPHY 的 LAN1–LAN3/4（addr1..4，具体逐口确认）承诺；LAN4/2.5G/EXT3 与 WAN 留 M9。`boardparms` 与文档的 eth0/eth1 标签口径冲突必须在 T4 前用一次 DTS+板测对拍定稿（`M8-netdev-phy.md:156`）。

---

## 3. `phy_init` / `phy_poll` / `link_cfg` 的行为与安全启用

### 3.1 各参数触发的调用/寄存器/超时（源码）

| 参数 | 源码 | 触发动作/寄存器 | 超时/轮询 |
|---|---|---|---|
| `phy_init`（bool，默认 true，`:165-167`） | `:3752-3768, 3770-3836, 4022-4034` | `phy_drivers_set()`、`phy_driver_init(EGPHY)`；每口 `phy_dev_add` → `phy_dev_init`：`_phy_init`（AFE 寄存器、`CORE_EXPB0`）/`mii_init`（BMCR reset=0x8000、ANAR、CTRL1000、mii_speed_set(1000/FULL)）；`phy_dev_read_status` 经 `brcm_read_status` 读 `AUXSTAT(0x19)`；`phy_dev_print_status` | 每次 bringup 每口固定 `msleep(100)` 起始；`phy_poll` 轮询 |
| `phy_poll`（int，默认 30，0..60 校验，`:169-171, 8843-8846`） | `:3726-3749, 3814-3827` | 每轮 `phy_dev_read_status`；`link=1` 立即返回；否则 `msleep(100)`；第一轮未 link 会再 `msleep(200)` + 第二 `phy_dev_init`（再次 reset AN）+ `msleep(100)` + 第二轮 poll | 最多 `2*phy_poll` 轮，单轮日志上约 109 ms（含 MDIO），`phy_poll=30` 约 6.6–7 s；`phy_poll=0` 仅打印跳过、不做轮询也不做 pass2 |
| `link_cfg`（bool，默认 true，`:177-179`） | `:3877-3927, 4035-4055` | 仅 `phy->link`=1：`mac_dev_disable`→`cfg_get`（返回值忽略）→`cfg_set`（`speed_from_phy`、duplex）→`pause_set(pause_rx,pause_tx)`→`mac_dev_enable`；link=0：打印 `LINKCFG ... skipped` 并返回 0（**不重试**） | 无超时；只在 LPORT bringup 尾部同步调用一次 |

补充：`phy_dev_link_change_notify` 等通用回调存在于 `phy_drv.c:390-424`，但 `xrdp_m3_probe_main.c` 没有注册/调用，也没有 delayed work 在 bring-up 后重新 poll/触发 link_cfg。

### 3.2 如果下一版设为 1（PH2/T2）

**必须加的前置修改（静态建议，不直接改源码）**：
1. **推迟/异步 link 确认**：不要在 `phy_dev_init` 后只等 `2*30` 轮。建议把 `link_cfg` 触发改成可重入的 delayed work（或至少允许 `phy_poll` 增加到 >60，并**去掉 pass2 的第二次 `mii_init`**，因为 p147 中 pass2 的 reset 会把刚起步的 AN 再次清零；从 pass1 的 56.05 s 到 link 出现 78.66 s 估计约 22 s，而且这是包含 pass2 重置后的再等 19 s）。
2. **link_cfg 重试语义**：当前 `!phy->link` 时 return 0，使调用者误以为成功。建议返回 `-EAGAIN`（日志明确 non-fatal 但不计入 success，或调度下一次尝试），并记录 `link_cfg skipped` 的真实原因；在 link=1 后仅执行一次，避免重复 disable/enable 抖动。
3. **status 源验证**：在 `DIAG phy_scan` 的 `regs[]` 加入 `0x19`（AUXSTAT），并在 diag 中额外调用一次 `phy_dev_read_status`/打印 `obj_link` 更新前后的值，确认 0x19 bit2 与 BMSR bit2 在 link up 时一致；目前只有 BMSR bit2=1、obj_link 旧值 0。
4. **不启用 WAN/port0 与 EXT3/XFI**：保持 `lport_ports=0x2`（LPORT1=LAN1/addr2）作为最小验证；不要用 `0x1`（port0）、不要 `0x11`（port4 XFI/2.5G）；LAN2–4 等 PH2 稳定后逐个加 bit（先 `0x2` 再 `0x6`/`0x6+...`，而不是一次 `0xf`）。

**最小参数组合（下一轮板测）**：
```
lport_ports=0x2 phy_init=1 phy_poll=30 link_cfg=1   (保留 p147 其余参数)
```
在代码尚未异步化之前，可先试 `phy_poll=60`（上限，受 `:8843` 校验）作为“不改代码”的探测；但按 p147 时间推算，60 轮仍不够（约 13–14 s vs 需要 19–22 s），**因此 PH2 不能只靠调大 phy_poll，必须加异步/延长或去掉 pass2 reset**。置信度：中高。

**预期日志/计数信号**：
- poll 过程中出现 `PHY port=1 addr=2 poll[N] ... link=1`，之后出现 `LINKCFG port=1 disable/cfg_get/cfg_set/pause_set/enable ... done rc=0`（`xrdp_m3_probe_main.c:3888-3925` 的各个 `LINKCFG` 行）。
- `phy_dev_print_status` 从 `Link Down` 变为 `Link Up`；`phy_scan` 的 `reg1=0x79ed`（bit2=1）且 `obj_link=1`；`EGPHY:GMII:0x2` 状态一致。
- host 侧 `if20`/对应接口 link up 1Gbps；LPORT1 的 TX/RX 仍正常（p140 已证明数据路径）。
- 失败模式：poll 全 link=0 直至超时；`LINKCFG skipped: PHY link=0`；`reg1=0x79c9` 长期不变；`0x19` bit2 与 BMSR bit2 不一致；`link_cfg` 某步 rc≠0（disable/cfg_set/pause/enable）；或 link=1 后 host 无流量/无 ARP。回滚：`lport_init_driver` 不可逆（p140:462 日志与注释 `:3936-3940`），**只能重启/断电**；在模块未加载前用 p140 参数即可回退。

---

## 4. 多口队列与调度抽象（PH3/T3）

### 4.1 现状

- 常量与结构（`xrdp_m3_probe_main.c:661-739`）：`M3_CPU_LOW_RING 3`、`M3_CPU_HIGH_RING 4`、`M3_CPU_RING_ENTRIES 256`、`M3_VPORT_NUM 40`；`xrdp_m3_r34_args[2]` 固定 ring3/4，各带 `ring_id/rxq/bit/name/irq/irq_ok/masked`；`xrdp_m3_ring34_active()`（`:730-736`）取决于 `stage=3` 与 `ring34/recycle_rings`。
- 表编程（`:2247-2280`）：`init_tables` 把 `reason_to_tc`、TC->RXQ 映射到 `ring 4`（TC1/high）或 `ring 3`（TC0/low）；`vport[0..39]` 全部 `rdd_cpu_vport_cpu_obj_set(i, 0)`（CPU_OBJ0）。**没有按端口/vport 分流到不同 CPU ring 或 CPU obj**。
- RX 路径（`:1680-1720`）：CPU RX 描述符里已有 `info->vport`、`info->src_port`、`info->reason`；打印在 `:1703/:1711`（如 `vport=2(LAN1) src_port=43`）。目前所有口共享 ring3/4 排队，靠这些字段区分来源。
- TX 路径（`:1839-1937`）：`xrdp_m3_tx_setup()` 用单一全局 `tx.port`/`tx.qm_q`（`qbase+tx.port`）、`rdd_set_queue_enable`、`rdd_tx_flow_enable(tx.port+1, ds,1)`；`xrdp_m3_tx_frame()` 填 `desc.lan=1`（硬编码）、`desc.wan_flow_source_port = tx.port+1`（`:1861-1862`）。`tx` 状态/发送只有一个口，**多口必须改为每口状态**。
- 调度/BBH：`tx-path-audit.md:74` 指出目前只看到 DS queue 161→sched1→BBH q1(34) 的单口映射，缺 `RDD_DS_TM_SCHEDULING_QUEUE_TABLE`/`RDD_BASIC_SCHEDULER_DESCRIPTOR`/`RDD_DS_TM_BBH_QUEUE_TABLE` 的逐口回读与配置；`tx-analysis.md:45` 给出 BBH id 表（port1=BB_ID 33/34 附近、port2/3 为 1G、port4 为 10G/XFI）。

### 4.2 最小抽象改动点（建议）

1. **每口 TX 状态**：把 `struct xrdp_m3_tx` 从单例拆成 `tx_ports[XRD_LPORT_PORT_NUM]`（至少含 `port/vport/qm_q/ready/sent/errors`）；`tx_setup` 按 `lport_ports` 逐口：`q=drv_qm_get_ds_start()+port`、`rdd_set_queue_enable`、`rdd_tx_flow_enable(vport, ds, 1)`、更新 DS/BBH 队列表（补齐 sched/BBH 每口项，防止所有口都挤到 q1/BBH34）；`tx_frame(port, frame)` 填 `desc.lan`（按 vport/端口语义，不再固定 1；需对照 stock `RDD_CPU_TX_DESCRIPTOR` 的定义/参考 enet）、`wan_flow_source_port = port+1`、`first_level_q = q_port`。
2. **每口 TX flow**：`rdd_tx_flow_enable` 目前用 `port+1` 作为 vport；LAN1=2、LAN2=3… 与 `xrdp_m3_flow_maps` 的 `vport` 对齐；补 `rdd_cpu_vport_cpu_obj_set`（如果需要每口 CPU 对象/队列）或保持 CPU_OBJ0 的共享方案但至少记录回读。
3. **RX 分发抽象**：最省改动是保留共享 ring3/4，在 `xrdp_m3_rx_packet` 用 `info->vport`（或 `src_port`）查 `vport→netdev index` 表分发到不同 `net_device`/队列；若要每口独立 ring，需抽象 ring 表（现在 `xrdp_m3_r34_args[2]` 硬编码）并改 `init_tables` 的 `rdd_cpu_tc_to_rxq_set`/vport cpu_obj 分配为按口表驱动；M8 可先不做到物理每 ring，避免改动面过大。
4. **描述符字段**：确认 `rdd_cpu_rx_descriptor` 的 `vport/src_port` 在所有端口均被填充（目前 p140/p147 的 RX 行有 `vport=2(LAN1) src_port=43`）。若 `src_port` 是 XLMAC/BBH port 而不是用户 port，映射表以 `xrdp_m3_flow_maps` + `vport` 为准。
5. **不硬编码 `lport_ports`/`tx_port`**：`tx_test` 自动回复目前用 `tx.port`；多口自动回复/转发需按收到的 `vport` 选择回发口，避免跨口泄漏。

---

## 5. 薄 netdev（ND1/T4）可行性

### 5.1 br-lan 所需与现状对照

| 需求 | 现状与证据 | 结论 |
|---|---|---|
| `net_device_ops`（open/stop/start_xmit） | `port/xrdp` 无 netdev；需新写薄层或并入 probe 模块 | 需新增 |
| RX 收包接口 | ring3/4 创建/IRQ/`rdp_cpu_ring_get_packet`/recycle 已有（`xrdp_m3_probe_main.c:730-739, 3100+` 任务63b；`rdp_recycle_buf_to_feed` 使用 `bdmf_fastlock`，softirq/NAPI 可用，**但 NAPI 上下文不可睡眠**需复核 `read_packet_refill` 是否可睡眠） | 可行，需复核 refill 上下文（中） |
| TX 发包 | `drv_fpm_alloc_buffer`/`drv_fpm_copy_from_host_buffer`/`drv_qm_cpu_tx` 已有（`:1839-1877`）；当前单口/固定 `lan=1` | 可复用，需多口/每 SKB 状态 |
| 链路状态 | EGPHY `phy_dev_read_status` 可用，但无 phylink；内核有 `PHYLIB/FIXED_PHY`（6.18 config） | 先 fixed-link 或简单 carrier 轮询；phylink 非必需 |
| MTU | `lport_port_mtu_set`/`xlmac rx_max_size` 已实测 1518→1522（p140:448） | 可支持 1522；netdev `ndo_change_mtu` 映射到 `mac_dev_mtu_set` |
| MAC 地址 | `bcm_mac.c` NVRAM base `20:78:52:c9:7d:37` + per-port 偏移（`SOURCE-PREP.md:574-580`：eth0=base+0, eth1=+1, eth2=+3, eth3=+4, eth4=+5）；probe 用 `src_mac=20:78:52:c9:7d:3c`（+5? 或自定） | 可从 NVRAM/平台数据取，按口分配；netdev 设 `addr_assign_type`/随机 MAC 策略需定 |
| 多口/br-lan | `init_tables` 把全部 vport 归 CPU_OBJ0、共享 ring3/4；bridge/br-lan 内核支持已有（6.18 config 含 `BRIDGE`/`VLAN`） | 单口 netdev 可先跑；多口需 §4 分发 |
| DTS/平台 | `bcm96858-bgw320-505.dts` 无 ethernet 节点（本树） | 需新增平台设备或模块参数创建 netdev |

**结论**：薄 netdev 对 **单口 LAN1（LPORT1/vport2）** 在当前 XRDP 上可行；核心是把 `netdev` 的 `ndo_start_xmit` 接到 `xrdp_m3_tx_frame`（改成每口/每 skb），RX ring 接到 `netif_rx`/NAPI；多口和 br-lan 需要先完成 §4 的 vport→端口分发。置信度：中（缺 NAPI/refill 上下文与 DTS 实测）。

### 5.2 repack 余量约束

- 实测：`p140-repack.txt:10`: `capacity: 31570436 used: 31501824 slack: 68612`（仅 67 KB，`docs/plans/M8-harness.md:213` 也标注 `~67 KB 余量`、超限脚本拒绝）。当前 probe ko 6,422,800 B，大块为 debug/symbol；新 netdev 代码如果作为独立 ko 或带调试信息，压缩后很可能吃光余量。
- 估算：薄 netdev 逻辑（netdev_ops + NAPI + 分发 + 少数字符串）新增文本大约数 KB 到十几 KB；最坏含调试信息可 >67 KB。**建议**：把 netdev 并入已有 ko/复用导出符号并 strip，先离线构建测 `.ko` 体积与 repack 后字节增量；若超过 68,612 B，按 `M8-harness.md:213` 用 `--remove-entry` 或加基座，不强行上板。置信度：低–中（需实测）。

---

## 6. PH2/T2、PH3/T3 修改清单与板端验证

### 6.1 PH2/T2（单口 LAN1 link 可控）

1. **代码修改点（静态定位）**：
   - `xrdp_m3_probe_main.c:3814-3831`：移除/条件化 pass2 的第二次 `phy_dev_init`（避免 reset AN）；或把“等待 link”改为 delayed work/定时器，持续到 `link=1`（建议 ≥30 s）再调用 `xrdp_m3_lport_link_cfg`；不要把 `link_cfg` 绑死在一次同步 bringup 末尾。
   - `:3877-3927` / `:4035-4055`：`link_cfg` 在 `!phy->link` 时返回 `-EAGAIN` 并记录待重试，或由 link watch 触发；成功后置位防止重复 disable/enable。
   - `:3877-3927` 之前增加 link watcher 的取消/清理路径（模块卸载/错误回滚），避免定时器引用已释放 `phy`。
   - `xrdp_m3_phy_dump_mdio()`（`:3711-3724`）：`regs[]` 加入 `0x19`；`xrdp_m3_diag_phy_scan()`（`:5218-5250`）补打印 `0x19` 与一次 `phy_dev_read_status` 前后的 `obj_link`，把“BMSR bit2 / AUXSTAT bit2 / 对象缓存”三者在同一时间点对齐。
   - 参数校验 `:8843-8846` 若允许更长轮询可放宽 60 上限，或保留 `phy_poll` 而由异步 watcher 负责长时间等待。
2. **安全顺序**：先用 `lport_ports=0x2 phy_init=1 phy_poll=30 link_cfg=1`（或 `phy_poll=60` 仅作只读探测）；确认 LAN1 稳定后再逐口加 `0x6`/`0xe`/`0xf`；**禁止先 `0xf` 或 `0x1`/port0/WAN/port4 XFI**。
3. **板端观测（B1/p147 之后）**：
   - 记录 load 到 bringup start/finish 的时间戳；期望在等待窗口内看到 poll 的 `link=1`，随后 `LINKCFG ... done rc=0` 与 `EGPHY:GMII:0x2` Link Up。
   - 监控：`phy_scan reg1` 从 `0x79c9`→`0x79ed` 的时间；`reg0x19` bit2；`obj_link` 是否同步 1；`xlmac_rx_max_size` 保持 1522；`LINKCFG ... enable rc=0`；host `if20`/ping 1Gbps 通；无重复 reset/无 link flap。
   - 失败判定：30–60 s 内 poll 仍全 link=0；reg1 长期 `0x79c9`；`0x19` 与 BMSR 不一致；`LINKCFG skipped` 且无后续重试；link=1 但无流量或 host 无 carrier；`mac_dev_*` rc≠0。失败时记录 `phy_scan` 全表与 host 侧 `ethtool`/link 时间，重启回滚（lport init 不可逆）。
4. **回滚**：断电/重启；或恢复 p140 参数 `phy_init=0 phy_poll=0 link_cfg=0`（p140 已验证数据面可用）。注意模块加载后 `lport_init_driver` 不可逆（`:3936-3940` 注释，p140:462）。

### 6.2 PH3/T3（多口队列/调度抽象）

1. 定义每口 `tx_ports[]` 状态与队列：`q=drv_qm_get_ds_start()+port`（或按 H/W 实际 DS start/port map）、`rdd_set_queue_enable(q,1)`、`rdd_tx_flow_enable(vport,ds,1)`；补齐 DS scheduling queue/BBH queue 表逐口条目（当前只有 q1→BBH34 的单口假设，`tx-path-audit.md:74`）。
2. `xrdp_m3_tx_frame` 接收 port/vport 参数；`desc.lan` 不再硬编码 1，按 `vport`/端口方向设置（需对照 `RDD_CPU_TX_DESCRIPTOR_DTS` 与 stock enet 的 `set_mac_cfg_by_phy`/TX flow 语义）；`wan_flow_source_port=port+1`；`first_level_q=tx_ports[port].qm_q`。
3. RX 分发：以 `info->vport`（更稳）或 `src_port` 选择目标；建 `vport→netdev/queue` 表；若要做每口 ring，抽象 `xrdp_m3_r34_args[]` 与 `init_tables` 的 rxq/cpu_obj 分配，不要继续全局 `CPU_OBJ0`。
4. 自动回复/`tx_test` 按 RX 所在口回发，避免 `tx.port` 串口；`lport_ports` 逐口使能/错误统计。 
5. 验证：两端口同时打流（LAN1+LAN2）；检查每口 `RX# vport=...`、每口 q 的 `drv_qm_cpu_tx`/`DQM` 计数、`rdd_tx_flow` 回读、BBH 队列表、无跨口串流/无丢包；`br-lan` 桥接场景逐口 ping/tcpdump。

### 6.3 板测安全顺序（建议）

1. **离线**：仅静态改码、编译、量 ko 体积；禁止在板端直接改/加载未审查的 lport 不可逆路径。
2. **PH1**：用 p147-style 只读诊断，每 1 s 读一次 `reg1/0x19`，测出 link 完成时间与 `0x19` 一致性（不改 link_cfg，不写 PHY）。
3. **PH2**：`lport_ports=0x2 phy_init=1 phy_poll=30/60 link_cfg=1`（加异步 watcher 后），单口 LAN1；确认 `LINKCFG done rc=0` + 1G 流量；失败即重启回退 p140。
4. **PH3**：LAN1+LAN2 双口（先不动 port4/0x1e/EXT3），再逐口扩展；最后 **T4 薄 netdev + br-lan**，上线前跑 repack 余量检查（slack ≥0，超限即停）。
5. **绝不**在初期启用 port0/WAN/SerDes、port4/XFI/2.5G/EXT3、`lport_ports=0xf` 全口一次放开、或把 `link_cfg` 当作“已成功”的门禁（当前 skipped 仍返回 0）。

---

## 7. 未决问题与建议补测（TODO）

| # | 问题 | 现状 | 建议补测 | 置信度 |
|---|---|---|---|---|
| 1 | `AUXSTAT(0x19)` bit2 是否与 BMSR reg1 bit2 同步 | 无 0x19 日志；`brcm_read_status` 用 0x19，p147 仅 reg1 | 在 `phy_dump_mdio`/`phy_scan` 加 0x19，同刻打印 `phy_dev_read_status` 前后 `obj_link` | 中 |
| 2 | AN 完成为何需 ~19–22 s（mii_init 后）；pass2 二次 reset 的影响 | p147 时序 | 只读每秒采样 reg1/0x19 30–60 s；对比不跑 pass2 vs 跑 pass2 | 中 |
| 3 | 物理 LAN1–LAN4 标签与 eth0..eth4 / LPORT0..4 的最终对应 | boardparms 与文档有 WAN/eth0 分歧；仅 LAN1 实测 | 逐口插线 + `phy_scan` + host `ethtool`/ifname 对拍；DTS 节点核对 | 低–中 |
| 4 | 13D 标签表 | 本仓无 | 向平台/DTS/CFE/原厂分区确认 | 高（无） |
| 5 | EXT3/BCM54991L/blackfin 固件与 XFI 链路 | XRDP 未接 | 留 M9；先只做 `0x1e` 检测/不承诺 2.5G | 高 |
| 6 | NAPI 中调用 `rdp` refill 是否可睡眠/锁上下文 | 未细读 `read_packet_refill`/recycle 全路径 | 代码审查 + 小流量 softirq 压测；必要时用 threaded NAPI | 低–中 |
| 7 | 薄 netdev ko 实际增量/repack 余量 | 仅 68,612 B slack 事实 | 离线构建测体积、strip、合并进现有 ko 再 repack | 中 |
| 8 | 多口 DS TM/BBH queue 表逐口编程语义 | 只有单口 q1→BBH34 现状 | 回读表 + 对照 stock enet TX 队列初始化；先在双口实验 | 中 |

---

## 8. 建议的最小验证参数与判据（B1 后下一轮）

- **下一轮（T2）**：`P1` 保留 `stage=3 enable_writes=1 lport_ports=0x2 ...`，`P5='link_cfg=1 phy_init=1 phy_poll=60'`（若代码先加异步 watcher，则 `phy_poll=30` 即可）；`tx_port=1`、`tx_test=0` 先只验证 link/配置，不叠加测速干扰。
- **成功判据**：`poll` 至少出现一次 `link=1`；`LINKCFG port=1 ... done rc=0`；`EGPHY:GMII:0x2` 显示 Link Up；`phy_scan` 中 `reg1` 与 `0x19` 均 link=1 且 `obj_link=1`；host 接口 1Gbps、ARP/ping 通。
- **失败判据**：两轮/超时全 `link=0`、`LINKCFG skipped` 且无重试、reg1 长期 `0x79c9`、`0x19` 不跟随、link=1 后无流量；记录 `diag phy_scan` 完整行与 host 侧时间线后重启回滚 p140。

---

## 9. 证据行号索引（速查）

- 参数/校验：`port/xrdp/xrdp_m3_probe_main.c:161-179, 8843-8846`
- PHY 驱动/轮询/link_cfg/diag：`:3726-3749, 3752-3768, 3770-3836, 3858-3869, 3877-3927, 3936-4083, 5218-5250`
- 寄存器状态：`port/drivers/phys/phy_drv_brcm.c:44, 76-129`；`phy_drv_6858_egphy.c:33-36, 95-137`；`phy_drv_mii.c:269-292`
- boardparms：`port/boardparms/boardparms.c:1579-1638`（含 1602–1638 的 PhyId/PortMap）
- 日志：`p140-insmod-console.txt:22,25,423-463`；`p147-insmod-console.txt:11,22,25,446-526,966-1005`；`p125b-insmod-console.txt:426,502,1016-1035`；`p126-insmod-console.txt:409,485,561,637`；`p128-insmod-console.txt:419,495,571,647`；`p101-summary.txt`（host LAN1/addr2、AN 窗口）
- 文档：`docs/plans/M8-PLAN.md:103-106,135,176-177,181,184`；`docs/plans/M8-netdev-phy.md:10-12,15-27,83,94,151-175,200`；`docs/plans/M8-wan-wifi.md:83`；`port/xrdp/analysis/tx-path-audit.md:74,81`、`tx-analysis.md:45`；`port/owrt-test/logs/p140-repack.txt:10`；`docs/plans/M8-harness.md:213`
- 参考/固件：`port/drivers/phys/phy_drv_ext3.c:36-41,70-128`；`port/enet`（EXT3/XFI 补丁）；`kernel-4.1.45/kernel-include/shared/opensource/drv/phys/phy_drv_brcm.c`（与移植树一致，diff 空）

（完）
