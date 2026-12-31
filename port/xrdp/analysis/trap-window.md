# q256 reason=16 早窗与 q268 copy 路径分析（task-69）

日期：2026-12-25（p116 / p117 证据；p117 为 insmod 后实时日志切片，非完整启动记录）。
范围：只读分析 `port/xrdp/xrdp_m3_probe_main.c`、GPL RDD/rdp_subsystem 与 stock 4.1.45 源码；未改 main.c/ko。

## 0. 结论先行

1. **probe 在 LPORT bring-up 期间没有任何会改变收包分类的 RDD/VPORT/hash/flow 写。** VPORT 与 bridge hash 的 `sa_lookup_en=1 / da_lookup_en=1 / sa_miss=1 / da_miss=1 / method=0` 在 `data_path_init` 后、LPORT 前就已写好（`p116` 行 239-248；`p117` 行 234-253）；`lport_drv.c` 只写 LPORT/MDIO/XLMAC 寄存器，`mac_drv_lport.c` 只转发 lport_* 调用；p116 的 `link_cfg` 因 PHY link=0 全部跳过（牌日志 330.63-330.66）。
2. **reason=16 是 `CPU_RX_REASON_UNKNOWN_SA`（`port/xrdp/gen-src/rdd/rdd_data_structures_auto.h:8506` 附近），但早窗 trap 只出现在 MAC 使能后的头 1–2 个帧。** 之后同一主机 MAC 的 ARP/IPv6 广播/组播全部进入硬件 CPU copy 路径 `q268`（`COPY_PD_FIFO`），不再产生 ring0/3/4 的 q256 trap：p116 是 2 个 reason=16 后转 copy；p117 只有 1 个 reason=16（`board-p117-insmod.txt:364`），随后约 20 秒内 DQM pushed 到 202、q268 pending=8（行 642-643）。
3. **已知-SA 的广播/组播进入 q268 copy，是硬件 bridge/CPU-copy 路径的选择，不是 probe 的 default-flow trap 规则生效。** probe 已把 `rx_flow[287,289,291,293,295]` 设为 `no_fwd=1, no_fwd_action=1(host), trap_reason=2`（p116 行 214-228；p117 行 219-233），但 L2 bridge/flood 的 CPU copy 不走该 flow trap 判定；同时 `rdd_bridge.c` 的 VPORT/hash 配置与 stock 的 `ACTION_TRAP` 语义一致，p116 ARL 扫描却为 `valid=0/1024`，SA 命中状态在软件 ARL 表里不可见，机制仍未闭环。
4. **不依赖固件、最稳的 q256 trap 触发已经存在于 probe：`tcam_trap=1|2`（US ingress_class TCAM 规则，ARP 匹配，action=host，trap_reason=flow）**。实现在 `xrdp_m3_probe_main.c:250-252,364-505`，在 `stage3` 的 `:6209` 于 `lport_bringup` 前安装。建议 p118 直接 `tcam_trap=2 lport_ports=0xf ring34=1`；reason=2 在 `xrdp_m3_reason_tc()` (`:2008-2026`) 映射为 TC0(low)→RXQ3（`xrdp_m3_init_tables()` `:2027-2061`）。该路径尚未上板验证。
5. **`tx_auto_reply` 同时覆盖 ring0 和 ring3/4 的 q256 帧**：`xrdp_m3_irq_thread` `:1919-1920` 与 `xrdp_m3_r34_irq_thread` `:1984-1985` 都调用 `xrdp_m3_tx_rx_reply()`；只要 ARP 被 trap 到这些 ring，就能进入 `xrdp_m3_tx_arp_reply()` (`:1722-1757`)。但 p117 的 ARP 稳态走 q268，没有到达 ring0，所以 `tx_auto_reply=1` 没机会触发。

## 1. 证据时间线（p116 / p117）

| 事件 | p116 (`board-p116-load.txt`) | p117 (`board-p117-insmod.txt`) |
|---|---|---|
| 加载参数 | `ring34=1 tcam_trap=0 recycle_rings=1 tx_test=0 tx_port=0` | `ring34=0 tcam_trap=0 recycle_rings=1 tx_test=8 tx_port=1 tx_auto_reply=1` |
| 首个 trap | `:370-375` 305.742 `rx3 seq=1` + 305.883 `rx3 seq=2`；两条均 IPv6 `33:33:00:01:00:02` 源 `00:e0:1a:5c:24:a6`，reason=16（`dump_pkt` 硬编码打印 `ring=0`，见 `main.c:1494-1513`） | `:364` 211.376 仅 1 条 `RX#1 ring=0 ... reason=16 size=120 etype=0x86dd`（ring34=0，只有 ring0 可收 trap） |
| 之后主机流量 | `q268` pending 到 8（`:642`）；p116 live 01:42 `dqm pushed=434 popped=7 queued=427 tokens=293` | `:642-643` post-lport `q268 pdfifo=0x901 pending=8`，DQM `pushed=202 popped=7 queued=195`；live 626s `pushed=303..405 popped=15`，无任何新 RX# |
| LPORT/PHY | `:239-248` VPORT/hash 在 LPORT 前；`:330.63-330.66` link_cfg 全跳过；PHY port1 bring-up 316.325 完成 | `:234-253` VPORT/hash 在 LPORT 前；`:286-638` bring-up 完成；trap 发生在 port0 PHY pass2 后（`:362-364`） |
| 主机侧 | pktmon 见 6 个 ARP，无 reply | `p117-capture-console.txt` pktmon `rc=87`（组件 317 无效），`host_req_to_board=0`，主机抓包不可用 |
| MAC spoof 试验 | 未做 | `board-p117-spoof-serial-n1.txt`（626-647s，同一次 kboot 仍 ring34=0）：`dqm pushed` 303→405，仍 **0 个 RX/trap**；`p117-spoof-console-n1.txt` `SPOOF_SUMMARY distinct_source_macs=0`，主机抓包不可信 |

结论：p117 只有 MAC 使能后最早 1 帧 unknown-SA trap；随后即使软件改了 source MAC（若 spoof 实际写入 L2 源地址成功，则 SA 表应再次 miss），也全部走 q268 copy。SA miss 是否仍是唯一 gate 存疑，但“早窗很短 + 稳态走 q268”已被两次 boot 复现。

## 2. 静态配置与“无 LPORT 写”证据

- VPORT_CFG 位定义：`port/rdpa-core/rdd/rdd_data_structures_auto.h:7520-7625` (da_en bit0, sa_en bit1, bridge_method bit5, byte1 da_miss bits4-5/sa_miss bits6-7, ingress profile byte2)。
- bridge hash 上下文：`rdd_bridge.c:170-310`；p116/p117 打印 `ext=000035000000 int=003f00`，即 `ext_ctx[2]=0x35` → da_en=1, sa_en=1, da_miss=1(TRAP), sa_miss=1(TRAP), arl_method=0, aggregation=0；`int_ctx[1]=0x3f` → ingress profile 0x3f。
- probe 写 VPORT/hash 在 `xrdp_m3_init_flow_vport()` `main.c:2488-2647`，由 `run_m3_rx` 在 `data_path_init` 后、`irq_setup` 前执行；p116 行 239-248、p117 行 234-253 与代码顺序一致。
- LPORT 驱动：`port/vendor-spike/drv-mod/lport/lport_drv.c` 仅 MDIO/LED/XLMAC/RGMII/QEGPHY/LPORT 寄存器；`port/drivers/phys/mac_drv_lport.c` 只调用 lport_*；`xrdp_m3_lport_bringup()` (`main.c:3710`) 调用的 `mac_dev_init/enable/mtu/eee` 与 `xrdp_m3_lport_link_cfg()` (`main.c:3651-3705`) 均不写 RDD/VPORT/hash/flow。p116 link_cfg 跳过；p117 日志亦未见任何 RDD 写。
- 因此“bring-up 某一步把 trap 改成 copy”在 host 代码层找不到写点。

## 3. 为什么已知-SA 帧进 q268 而不是 q256

1. **CPU copy 通路**：q268（QM group8 / `COPY_PD_FIFO` / VIQ28 / thread13+14）是硬件把 L2 广播/组播/主机重定向流量**复制**到 CPU DDR 的通路，不是 trap 队列；p116/p117 的 `cpu_rx_copy_pd_fifo[2..3]` 已出现 2 个 VALID PD，DQM popped 不增（t13/t14 当前卡在 q268，见 `rx-stall-rootcause.md`）。
2. **reason=16 的 miss-trp 只在早窗生效**：VPORT/hash 的 `sa_miss=TRAP` 确实会把 SA 未命中帧送入 CPU trap 队列（reason16），但硬件在首帧后即不再把同源流量判为 SA miss（可能由硬件 SA 学习/flow-cache 状态改变；软件 ARL 扫描 `valid=0` 只能说明 ARL hash 未读到有效项，不能证明 SA 未命中）。p117 spoof 试验因主机 pktmon 失败且 `distinct_source_macs=0`，不能作为反证，也不能作为成功证据。
3. **default flow 的 host/trap 规则不决定 L2 flood copy**：p116/p117 的 `rx_flow[289]` 等已设为 `no_fwd=1, no_fwd_action=1, trap_reason=2`，但主机 ARP 仍走 q268，说明该表只在 IP flow 判定分支使用；L2 bridge 的 flood/CPU copy 分支优先。`rdd_ip_class.c:141-181` 只负责 `flow_cache_context` 的 action 编码；`rdd_bridge.c:257-310` 的 ARL 结果编码包含 `sa_match_action/da_match_action_fwd`，也没有 SA learn 配置位。
4. **`ffc` 不是本次的已证原因**：stock 默认 `ip_class_method=FC` 调用 `rdd_full_flow_cache_cfg(1)`（`rdpa_system_ex.c:276-277`），p116/p117 参数未给 `ffc=1`，但 probe 不写该位不等于硬件该位为 0（CFE/复位默认未知）；可作为 p118 之后的对照实验，不应先归因。

## 4. 最小稳定 q256 trap 触发（不改固件）

### 4.1 首选：复用现有 `tcam_trap`（ARP ethertype + ingress vport）
- 代码：`xrdp_m3_probe_main.c:250-252` 模块参数；`:370-456` 规则安装/读回校验；`:458-505` `xrdp_m3_tcam_setup()`；`:6209-6215` stage3 调用（在 LPORT 前）。
- 规则：`TCAM_IC_MODULE_FLOW_US`，`etype=0x0806`；`tcam_trap=1` 只匹配 ethertype，`tcam_trap=2` 额外匹配 `ingress_port=(port+1)` 对每个 `lport_ports` 位；`ictx.action=rdpa_forward_action_host`，`ictx.trap_reason=rdpa_cpu_rx_reason_flow(2)`，`policer=-1`，`forw_mode=flow`。
- 队列：reason=2 在 `xrdp_m3_reason_tc()` (`:2008-2026`) 返回 TC0；`ring34=1` 时 `xrdp_m3_init_tables()` (`:2027-2061`) 将 TC0 映到 RXQ3（ring3），`ring34=0` 时映到 RXQ0。
- **建议 p118 参数**：在 p116 命令基础上只加 `tcam_trap=2`，即 `stage=3 enable_writes=1 lport_ports=0xf rx_budget=16 dump_limit=16 max_pkts=64 diag=1 recycle_rings=1 feed_entries=16384 ring34=1 clk_gate_off=1 ic_timeout_us=500 ic_max_pkt=32 diag_ms=2000 tx_port=1 tx_auto_reply=1 board_ip=192.168.1.77 tcam_trap=2`（可保留/去掉 `tx_test`）。
- 预期日志：`xrdp_m3: tcam_trap: arp-vport pri=... ctx_match=1` 4 条；主机 ARP 触发 `xrdp_m3: rx3 packet seq=... ring=3` 与 `RX#... reason=2 ... etype=0x0806`（若 `ring34=0` 则为 `RX#` ring0）；随后 `xrdp_m3_tx_arp_reply` 成功计数增加。
- 风险/注意：`tcam_trap` 代码此前未上板；若 IC TCAM key 期望字段与 `ingress_port`/vport 语义不一致，先试 `tcam_trap=1`（仅 ethertype，无 vport 过滤）验证；如规则安装失败会打印 `tcam_trap setup failed` 并继续。

### 4.2 次选：known-SA + 未知 DA → reason=17（验证 DA miss trap）
- 在主机给 192.168.1.77 加静态 ARP 到一个不存在的 MAC（例如 `02:00:00:00:00:99`），然后 ping；帧的 SA 仍是主机已知 MAC，DA 是未被学习的单播 MAC，预期走 `da_lookup_miss_action=TRAP` → `CPU_RX_REASON_UNKNOWN_DA(17)` → 同样 reason_tc(17)=0 → ring3/ring0。
- 这不需要任何模块改动；可用来区分“SA miss trap 是否还在”与“DA miss trap 是否生效”。若 reason=17 也不 trap，说明 VPORT/hash 的 TRAP action 在硬件被 bridge copy 逻辑覆盖，需转向 TCAM/reg 方案。

### 4.3 不推荐：仅靠改主机 source MAC 触发 SA miss
- p117 spoof 试验没有得到可用主机抓包（`pktmon rc=87`，`distinct_source_macs=0`），且板端 DQM pushed 仍增、trap=0；不能证明 spoof 改变了 L2 源 MAC。若要验证需用 WSL/Windows raw socket/scapy 发多源 MAC ARP，并在板端同时看 RX#；成本高于 4.1。

## 5. tx_auto_reply 对 q256 帧的适用性

| 检查项 | 结论/代码 |
|---|---|
| ring0 是否调用 | 是，`xrdp_m3_irq_thread()` `:1919-1920`：`if (tx.auto_reply && tx.ready) xrdp_m3_tx_rx_reply(&info)` |
| ring3/4 是否调用 | 是，`xrdp_m3_r34_irq_thread()` `:1984-1985` 同一调用 |
| tx 初始化时机 | `xrdp_m3_tx_setup()` `:1679-1720`，在 `run_stage3` `:6184` 于 RX/LPORT 前执行，条件 `tx_auto_reply || tx_test` |
| ARP 匹配条件 | `xrdp_m3_tx_arp_reply()` `:1722-1757`：`len>=42`、etype 0x0806、htype=1、ptype=0x0800、hlen=6、plen=4、op=1、`pkt+38` 目标 IP==`tx.board_ip`；无 VLAN 处理 |
| 回包 | 60 字节，dst=pkt+22(源 MAC)，src=`tx.src_mac`，op=2，spa=board_ip，tha=host MAC，tpa=host IP；经 `xrdp_m3_tx_frame()` `:1634-1677` 入 QM q=`tx.port+1` |
| 限制 | IPv4 echo 由 `xrdp_m3_tx_icmp_reply()` `:1759-1825` 单独处理；IPv6/LLDP 等非 ARP/非 IPv4 帧直接忽略；TX 线缆发送仍未证实（`tx_test` 8 帧无独立抓包证据） |

p117 中 `tx_auto_reply=1` 未生效的原因不是代码没接 ring：而是 host ARP 稳态不走 ring0（只走 q268），首个 IPv6 帧又非 ARP。加上 4.1 的 TCAM ARP trap 后，ARP 才会进入 ring3/ring0 并走到 `xrdp_m3_tx_arp_reply()`。

## 6. 仍需确认/决策

1. p118 是否批准用 `tcam_trap=2 ring34=1` 做一次短时受控测试（不改 ko/固件，仅 insmod 参数；零 eMMC 写入）。
2. 若 TCAM trap 后 TX 仍不出线，需单独验证 `tx_port=1` 的 QM q161/BBH/LPORT 出向路径（tx-analysis 未确认），或接受只验证 RX trap + auto_reply 入队计数。
3. SA 命中/早窗机制是否值得再花时间：若目标只是“有稳定 trap 帧喂给 CPU ring”，TCAM 规则已足够；若要求理解 stock 对 ARP 广播的默认 copy 通路并让 q268 恢复，则需回到 t13/t14/q268 根因（PSRAM/credit），与本 trap-window 解耦。
4. `ffc=1` 对照（stock 默认）建议在 p118 之后做，避免与 TCAM 变量混淆；当前 p116/p117 均未开。
