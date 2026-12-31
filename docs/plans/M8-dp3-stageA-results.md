# M8 DP3 Stage A 板测结果（p161–p165）

- 日期：2026-12-26 20:31–21:13（Asia/Shanghai）
- 执行：board-b1（串行独占板锁）
- 目标 ELF：`k618p155.elf` / `k618p155.dtb`（DP3 image，含 `tx_port` Stage A 与 `netdev_mode` Stage B；sha256 `532c42c977e1dfb68514638a4c489bb281b61908a64ee99b77d4391d9546f219` / `621fdcc94c82684f4c4a5bf59a97e72b30a73cd6d732ca8e8219a3e54f63cf15`），每轮复制为 `k618p<TAG>.{elf,dtb}` 独立冷启。
- 约束：不写 eMMC、不 rmmod、不碰 if18；只用 HA 唯一实体 `switch.giot_cn_1186852363_v8icm_on_p_2_1`；每轮冷启+postcheck+HA off；全部轮次 serial.log / board-p*.log 中 `mmcblk` / `EXT4-fs` / `root=/dev/mmc` 匹配数均为 0，`uname -r` 均为 `6.18.69`。
- 结论速览：Stage A（TX 测试路径）单口/多口均可用，`lport_ports=0x2/0x4/0xe` 的 LPORT/PHY 行为符合预期；静态/动态 ARL 写入成功并改变数据面 trap reason（`16=unknown_sa` → `17=unknown_da`）；未发现 Oops/panic/WARNING。p165 的 `auto-reply=0` 已定位为 `max_pkts=64` 提前 mask RXQ3（50.73 s < LPORT done 54.29 s，且头 64 包被 SSDP 组播占满），不是 auto-reply 缺陷；需用 `max_pkts=0` 或延迟发包补测确认。

## 1. 参数矩阵

| TAG | 时间 | lport_ports | diag | tx_test / auto_reply | ARL | 目的 |
|---|---|---|---|---|---|---|
| p161 | 20:31–20:34 | `0x2` | 1 | `tx_test=8 tx_delay=10000 tx_auto_reply=1` | 无 | 基线：单口 port1 + 自动回复 + 诊断 |
| p162 | 20:41–20:43 | `0x2` | 1 | `tx_test=8 tx_delay=10000 tx_auto_reply=1` | 静态 `arl_add_mac=00:e0:1a:5c:24:a6 arl_add_vid=0 arl_add_vport=2 arl_add_sa_action=0 arl_add_da_action=0` | 静态 ARL 对 trap reason 的影响 |
| p163 | 20:49–20:51 | `0x2` | 1 | `tx_test=8 tx_delay=10000 tx_auto_reply=1` | `arl_learn=1` | 学习路径对 trap reason 的影响 |
| p164 | 20:57–20:58 | `0x4` | 0 | `tx_test=0 tx_auto_reply=0` | 无 | 仅 port2（LAN2）：只起 port2、不碰 port1/port0；无链路时 PHY/link_cfg 失败路径 |
| p165 | 21:04–21:06 | `0xe` | 1 | `tx_test=8 tx_delay=10000 tx_auto_reply=1` | 无 | 多口 port1+2+3：port1 链路 + TX test，port2/3 无链路异步等待 |

其余公共参数：`stage=3 enable_writes=1 rx_budget=16 dump_limit=32 max_pkts=64 recycle_rings=1 ring34=1 feed_entries=2048 diag_ms=2000 tcam_trap=2 tcam_post_lport=1 context_cfg=1 def_flow=1 def_flow_action=2 tx_port=1 early_trace=1 early_trace_mode=1 early_trace_task=13 early_trace_wakeup_log=1 early_trace_wrap=1 link_cfg=1 phy_init=1 phy_poll=30 phy_wait_ms=45000 phy_poll_interval_ms=100`；P3 `src_mac=20:78:52:c9:7d:3c board_ip=192.168.1.77 host_ip=192.168.1.100`。

## 2. 汇总表（实测）

| TAG | 模块加载/关键阶段 | LPORT & PHY/link | tx_test | auto-reply | RX# 32 条 reason 分布 | DIAG lport[1]（末次） | feed filled/calls（stage3 → early-dump） | final IRQ 36/39/40/52/53/54 | postcheck | HA off |
|---|---|---|---|---|---|---|---|---|---|---|
| p161 | loaded 58.445 s；stage3 RX+LPORT 66.513；max_pkts mask 70.206 | port1 addr2 Link Up + LINKCFG done rc=0 1000/full；LPORT done rc=0 | 8/8，`total_tx=12 errors=0` | 4 条（2×0x0806+2×0x0800） | 32/32 `reason=16` | rx_pkt=42967 tx_pkt=42606，全 0 错 | 142/958 → 164/1383 | 0/24/0/0/0/0 | 一致（IRQ39=24） | W=0 |
| p162 | loaded 39.020；stage3 47.233；max_pkts mask 50.927 | port1 Link Up + LINKCFG done rc=0 1000/full | 8/8，`total_tx=12 errors=0` | 4 条 | 32/32 `reason=17` | rx_pkt=42958 tx_pkt=42609，全 0 错 | 157/926 → 185/1606 | 0/27/0/0/0/0 | 一致（IRQ39=27） | W=0 |
| p163 | loaded 38.846 s；stage3 47.133；max_pkts mask 50.569 | port1 Link Up + LINKCFG done rc=0 1000/full | 8/8，`total_tx=10 errors=0`（含2自动回复） | **2 条**（49.051 0x0806、49.067 0x0800） | 5×`reason=16`（42.96–43.14）+27×`reason=17`（47.47–） | rx_pkt=42952 tx_pkt=42612，全 0 错 | 127/965 → 155/1605 | 0/21/0/0/0/0 | 一致（IRQ39=21） | W=0 |
| p164 | loaded 37.570；stage3 RX+LPORT 45.693；max_pkts 未触发 | **仅 port2**；addr3 MDIO 全 rc=0（reg0=0x1140）；link=0，LINKCFG attempt failed rc=-11，async wait 45000/100；port1/3 无 mac_dev_add | 未启用（`WARN tx_test done line not seen`，预期） | 0 | 无 RX#（无 host 板流量） | diag=0，无 DIAG | ring0=0，feed 空 | 0/0/0/0/0/0 | 0/0/0/0/0/0 | entity off；见 §5.1 |
| p165 | loaded 38.613；**stage3 RX+LPORT 54.300 (+16.35 s)**；max_pkts mask **50.730**（先于 LPORT）；tx_test 65.985 | **port1/2/3 三 handle**；port1 addr2 Link Up + LINKCFG done 55.142 1000/full/xlmac_rx_max_size=1522；port2/3 link=0 async wait 45000/100；LPORT done rc=0（added=3 enabled=3） | 8/8，`total_tx=8 errors=0` | **0 条**（原因见 §5.2） | 32/32 `reason=16`，全为 SSDP 组播 `01:00:5e:7f:ff:fa` size=142 etype=0x0800，42.627–48.810 | lport[1] rx_pkt=42968 tx_pkt=42599；lport[2]=lport[3]=全 0，均 rc=0 | 172/1293 → 183/1858 | 0/31/0/0/0/0 | 一致（IRQ39=31） | W=0 |

补充：
- 所有轮次 `earlytrace result(pre-stop) total_cnt=0`（`est_total_from_cycles=4294967294` 为未采到计数器，同前序轮次），无 Oops/panic/WARNING；p161–p163/p165 的 `max_pkts=64 reached, masked RXQ3 (rx3) IRQ` 分别出现在 70.206 / 50.927 / 50.569 / 50.730 s。
- `gbpmdiag.ko` 不在 `/lib/modules/6.18.69/`（见 p161-p0.txt），GBPM 仅能从 feed create/detail 日志读取：p161 create `32768/30720`，p162–p165 同为 `total=32768 avail=30720`，回收后 avail 约 30556–30592。
- p161–p163 的 `lpORT bring-up done`/`stage3 complete RX ready` 均早于 port1 Link Up；p165 因 3 口顺序初始化，LPORT done 54.30 s 仍早于 port1 Link Up 55.142 s。
- ARL 基地址 p161 `0xa590000`、p162 `0x4120000`、p163 `0xae60000`、p165 `0xb270000`（每次冷启不同，属正常）。

## 3. 分轮详细观察

### 3.1 p161（基线单口 0x2 + diag=1）
- 模块 loaded line 含 `tx_port=1 tx_test=8 tx_auto_reply=1 tcam_trap=2 tcam_post_lport=1 ... phy_poll=30 recycle_rings=1 ring34=1`。
- `mac_dev_add(LPORT=2, port=1)` rc=0；`EGPHY port=1 addr=2 Link Up + LINKCFG done rc=0 speed=1000 duplex=full pause rx=1 tx=1 xlmac_rx_max_size=1522`。
- RX# 32 条均 `ring=3 vport=2(LAN1) src_port=43 reason=16`，前段含 ARP 广播与 IPv6 组播（同 p140/p142 基线）；`reason=16` = vport SA miss。
- auto-reply 4 条，`tx_test: done sent=8/8 total_tx=12 errors=0`；bbh_tx[1] 8 条 QM_PD_INDIRECT_CTRL 路径日志。
- ARL 未使能：`DIAG ARL summary valid=0/1024`，`tracked=0 learn(learned=0 fail=0 skip=0)`，无 ARL add 行。
- host 抓包：`SUMMARY host_req_to_board=38 board_reply_to_host=2 host_reply_to_board=8 host_icmp_req=10 board_icmp_reply=2 board_mac_any=30 alt_mac_any=0 board_req_any=8 line_count=82`；ARP 20 次/HOLD 46 s。

### 3.2 p162（静态 ARL 写 00:e0:1a:5c:24:a6 → vport2）
- `ARL add: tag=static mac=00:e0:1a:5c:24:a6 vid=0 vport=2 sa_act=0 da_act=0 op=add rc=0 match=1 idx=696 ext=008002 rd=008002 rd_ok=1`（42.529 s）。
- `DIAG ARL[0] idx=696 abs=1720 cfg=2 skp=0 key64=000000e01a5c24a6 ... vid=0 ext=00/80/02 ... da_fwd=1 da_no_fwd=0 vport=2 sa_act=0 rc=0/0/0`；`DIAG ARL summary valid=1/1024`；`tracked=1 learn(learned=0 fail=0 skip=0)`。
- **数据面判据**：32 条 RX# 全部变成 `reason=17`（unknown_da），无 `reason=16`；auto-reply 仍 4 条、host 仍收到 2 ARP+2 ICMP 回包（`board_reply_to_host=2 board_icmp_reply=2`），TX 8/8 正常，说明静态 ARL 写命中，命中后 SA 已知，帧改由 unknown DA 路径 trap 到 CPU，仍可交付/自动回复。
- `DIAG lport[1]` rx_pkt=42958 rx_uc=42605 rx_mc=272 rx_bc=81；feed stage3 157 / early-dump 185；stage3 ring0=64/27。

### 3.3 p163（ARL 学习 arl_learn=1）
- 学习动作在首个主机帧到达时触发：`ARL add: tag=learn mac=00:e0:1a:5c:24:a6 vid=0 vport=2 ... op=add rc=0 match=1 idx=696 ext=008002 rd=008002 rd_ok=1`（43.067 s）；随后 `DIAG ARL[0]` 同上；`DIAG ARL summary valid=1/1024`；`DIAG ARL cfg ... tracked=1 learn(learned=1 fail=0 skip=65)`。
- **reason 迁移时序**：32 条 RX# 中前 5 条（42.96–43.139 s）为 `reason=16`；43.067 s 学习成功后，第 6 条起为 `reason=17`，共 27 条（47.466 s 起）；证明学习路径也走相同 SA-known→unknown_da 语义。`skip=65` 是已存在表项后的学习跳过计数，不是失败（fail=0）。
- **auto-reply 2 条**（49.051 0x0806、49.067 0x0800），`tx_test total_tx=10`（8 test + 2 auto），host `board_reply_to_host=1 board_icmp_reply=1`；少于 p161/p162 的 4 条，与学习/host 请求时序窗口有关，不影响 TX 8/8 与 trap 结论；如需精确量化自动回复覆盖率，建议后续用 max_pkts=0 + 固定 ARP/ICMP 次数复测。
- `DIAG lport[1]` rx_pkt=42952 rx_uc=42610 rx_mc=262 rx_bc=80；feed stage3 127 / early-dump 155。

### 3.4 p164（lport_ports=0x4，仅 port2，无链路）
- `LPORT bring-up start (lport_ports=0x4, mux=GPHY)`；仅有 `mac_dev_add(LPORT=2, port=2, GPHY=8) -> ok rc=0`，无 port1/port3 的 mac_dev_add；`mac_dev_enable(port=2, rx/tx=1/1) rc=0`。
- PHY port2 addr3：MDIO 读 rc=0（reg0=0x1140/reg1=0x79c9/reg9=0x0e00/reg10=0x0/AUXSTAT reg19=0x0000）；poll 均 `link=0`；45.59 s Link Down → `LINKCFG port=2 skipped: PHY link=0 (pending async link wait)` → `attempt 1/3 failed rc=-11` → `EGPHY port=2 addr=3 Link Down: async wait armed wait_ms=45000 interval_ms=100`；`LPORT bring-up done rc=0 (added=1 enabled=1)`、`stage3 complete: RX ready + LPORT bring-up OK`；至约 82 s 均为 Link Down（AUXSTAT19=0x1000），无 Link Up，符合 LAN2 未插线预期。
- **异常/注意**：host 侧 `if20 status=Up speed=1Gbps`（pktmon comp=460）即使 port1 完全未初始化也显示 Up；但 host 抓包 `SUMMARY host_req_to_board=5 board_reply_to_host=0 host_reply_to_board=0 board_icmp_reply=0 board_icmp_req=0 board_mac_any=0 board_req_any=0`（2 次 ARP/0 ICMP、HOLD 10 s），说明 **host carrier 不能作为板端 port1 已工作的判据**（PHY 自协商链路可独立于 XLMAC/LPORT bring-up）。
- 因 tx_test=0/tx_auto_reply=0，console 无 `tx_test done` 行，runner 打 `WARN tx_test done line not seen` 属预期；无 tx_port not enabled 警告，无 Oops/WARN。
- 最终状态：`RC=0`，IRQ 36/39/40/52/53/54 全 0；postcheck 全 0；dmesg 92,395 B（含完整 early-trace dump），earlytrace total_cnt=0。

### 3.5 p165（lport_ports=0xe：port1+2+3）
- **LPORT 三 handle**：43.057/43.064/43.071 依次 `mac_dev_add(LPORT=2, port=1/2/3, GPHY=8) -> ok rc=0`；`mac_driver_init(LPORT) rc=0`；`mac_dev_enable(port=1/2/3, rx/tx=1/1) rc=0`；`LPORT bring-up done rc=0 (added=3 enabled=3)` 54.290 s；期间有 2 次 `bgw_mdio_set_and_wait(569):LPORT MDIO interface is not ready`、`lport_mdio22_rd(955):LPORT MDIO transaction failed`（43.08 s），随后 PHY port1/2/3 MDIO 读（reg0=0x1140）均 rc=0，无错误传播。
- **PHY/link**：port1 addr2、port2 addr3、port3 addr4 依次探测；54.19 三口均因 PHY link=0 进入 async wait（45000 ms/100 ms）；**55.138 `LINKCFG port=1 done rc=0`，55.142 `EGPHY port=1 addr=2 Link Up + LINKCFG done rc=0 speed=1000 duplex=full pause rx=1 tx=1 xlmac_rx_max_size=1522`**；port2/3 保持 Link Down。`tcam_trap: mode=2 (ARP + ingress vport) rules=3 lport_ports=0xe rc=0` 于 54.500 s 安装完成（3 条 vport2/3/4 ARP trap 规则）。
- **TX**：`tx: ready port=1 vport=2 qm_q=161 bbh_channel=1`（41.16 s）；`tx_test: port=1 vport=2 qm_q=161 src=20:78:52:c9:7d:3c board_ip=192.168.1.77 host_ip=192.168.1.100 count=8 gap_ms=100`（65.165 s）；`tx_test: done sent=8/8 total_tx=8 errors=0`（65.985 s）；8 条 QM_PD_INDIRECT_CTRL（queue 257 done=1 error=0）与 8 条 bbh_tx[1] 日志；DIAG bbh_tx[1] 8 包。host 抓包恰好看到 board 发出的 **8 个 ARP Request**（`20-78-52-C9-7D-3C > FF:FF... who-has 192.168.1.100 tell 192.168.1.77`），host 回 8 个 ARP Reply 且随后发 8 个 ICMP Echo Request 至 board MAC，验证 port1 TX 通路与 `src_mac/board_ip/host_ip` 参数正确。
- **DIAG lport[1..3]**（66.58/69.16/69.81 s）：lport[1] `rx_pkt=42968 rx_byte=45672414 rx_uc=42603 rx_mc=267 rx_bc=98`、`tx_pkt=42599 tx_byte=2738170`，fcs/ovfl/under/over/jabber/fifo/drop 全 0，之后 rx_pkt 42980→42982（+14）；lport[2]、lport[3] 所有计数均为 0 且 rc=0；`DIAG ARL summary valid=0/1024`、`tracked=0 learn(0/0/0)`。
- **feed/DQM**：feed create 42.163 `feed_entries=2048 base=0xb270000 prefill_est=2047 queued=2047 buff_err=0 gbpm_total=32768 avail=30720`；stage3 69.260 `ring0=64/31; ring3 idx=64/209; ring4 r4=1(idx0/0); feed16 idx=209/171 calls=1293 filled=172 short=1293 ier=1`；early-dump 82.291 `ring0=64/31; ring3 idx=64/220; feed16 idx=220/182 calls=1858 filled=183 short=1858`；rec17/18 全 0；DQM 由 post-rx tokens 290/pushed 10 → post-lport tokens 290/pushed 248 → tx_test tokens 292/pushed 412 → early-dump tokens 292/pushed 458/popped 458/queued 0，assured 无失衡。
- 最终 `RC=0`，IRQ 36=0 / 39=31 / 40=0 / 52=0 / 53=0 / 54=0，uptime 104.16；postcheck（3 min 30 s）IRQ39=31，其余同；dmesg 117,612 B，console 276,044 B；无 Oops/panic/WARNING。

## 4. 判定与结论

1. **Stage A TX 单口可用（p161–p163）**：`tx_test=8` 在 port1/vport2 上稳定 `sent=8/8 errors=0`，三种 ARL 状态（off/static/learn）均不影响 TX；bbh_tx[1]/QM_PD_INDIRECT_CTRL 日志一致。
2. **静态与学习 ARL 均可写入且 hit**：p162 `rc=0 match=1 rd_ok=1 idx=696`，p163 `learned=1 fail=0` 同一 idx=696；SA 已知后数据面 trap reason 从 16(unknown_sa) 变为 17(unknown_da)，auto-reply 仍可交付（p162 4 条、p163 2 条）。p163 的 `skip=65` 是后续学习跳过，不是失败。
3. **多口 LPORT/PHY 行为正确（p164/p165）**：`0x4` 只起 port2、port1/3 无 handle；`0xe` 起 port1/2/3 三 handle；有链路的 port1 Link Up + LINKCFG done，无链路的 port2/3 进入 async wait 且保持 Link Down；无崩溃/超时。
4. **p164 的无链路异步等待路径验证**：port2 MAC/PHY/MDIO 均成功、LINKCFG rc=-11 被记录并延后重试，`LPORT bring-up done rc=0`；host carrier Up 不是板端 port1 已工作的证据（0 板回包）。
5. **p165 auto-reply=0**：由 `max_pkts=64` 在 50.730 s 触发 `masked RXQ3 (rx3) IRQ` 解释——此时 LPORT 尚未完成（54.290 s），且 32 条 RX# 显示前 64 包被 SSDP 组播占满；LPORT 完成后 host 回给 board 的 8 ARP Reply + 8 ICMP Echo Request 未被 RX 线程取走（`board_reply_to_host=0 board_icmp_reply=0`，与抓包一致）。**不是 auto-reply 逻辑失效**；待用 `max_pkts=0`（或把 host 流量推迟到 LPORT done 后）复测 auto-reply。

## 5. 异常与风险

### 5.1 HA metering 滞后（p164 off 后 W=5）
- p164 结束后 `hap.py off`：entity=`off`、sibling=`off`、端口 closed/ping FAIL，但 20:58–21:02 多次查询 metering 均为 `W=5 mA=20`（约 3.5 min 未降到 0）。p165 结束后 21:13:17 查询回到 `W=0 mA=0`。判断为 HA 插座计量滞后/缓存，不是板子未断电（端口 closed + 无 ping + sibling off）。记录在 `port/owrt-test/logs/p164-ha-off.txt`（含 W=5 记录）与 `p165-ha-off.txt`（W=0）。**建议**：以后 `hap.py off` 后以 entity off + ping FAIL + 端口 closed 作为断电生效判据，metering W=0 作为辅助；若 W 持续非 0 需在台架记录并在下一次上电前复核。

### 5.2 p165 auto-reply 观测被 max_pkts mask（已解释）
- 见 §4.5。`max_pkts=64` 是全局 RX 包数阈值，初始阶段 SSDP/ARP/ICMP 风暴会先耗尽预算；多口 bring-up 耗时 16.35 s 时尤其容易在 link up 前触发 mask。后续多口/自动回复轮应设 `max_pkts=0`（或 ≥512）并把 host 发包推迟到 `LPORT bring-up done` 之后，或使用 `tx_test` 之后再启动 p134 抓包。

### 5.3 host if20 carrier Up 假象
- p164 port1 未初始化，但 host `if20 Up 1Gbps`；只有结合串口 `LPORT/mac_dev_enable/Link Up` 与抓包/板端计数才能判链路。不可用 if20 ping/Up 判定板端状态（与既有“不要用 ping/SSH 判板子”结论一致）。

### 5.4 p161–p163 auto-reply 条数波动（4/4/2）
- p163 只看到 2 条（1 ARP + 1 ICMP）回包，而 p161/p162 为 4 条；TX test 与 trap 行为正常。可能由 host 发包时段、grant/queue 时序或 ARL 学习中短暂丢包导致；在未做 `max_pkts=0` 延迟流量复测前，不能下“p163 自动回复减半”的功能结论。记录为待复测。

## 6. 下一步建议

1. **p171 镜像（nd-impl：Stage A tx_port + Stage B netdev m3lan1）**：待 lead 下发后在板空闲时冷启验证；建议先确认 `/lib/modules/6.18.69/` 是否有 gbpmdiag/dhd 依赖（本批已确认全固件缺 gbpmdiag.ko）。
2. **补测多口 auto-reply**：`lport_ports=0xe` 参数改用 `max_pkts=0`（或 512）+ host 发包延后至 LPORT done 后（或脚本在 `LPORT bring-up done` 后再引 host 流量），验证 port1 的 ARP/ICMP 自动回复与 p161–p163 一致。
3. **p164 可选复测**：在 LAN2 插入对端/回环后验证 port2 Link Up + LINKCFG done；若保持无链路，则当前 async wait 行为（45000 ms 超时后重试/记录）已满足不崩溃预期。
4. **自动回复观测**：后续轮把 `max_pkts=0`/延时流量作为标准，避免 SSDP 组播占用预算导致误判。

## 7. 证据文件与复现

- runner：`port/owrt-test/p161_run.py` … `p165_run.py`；`postcheck.py`；`p125_boot.py`。
- 日志：`port/owrt-test/logs/board-p161.log` … `board-p165.log`；`p161/p162/p163/p164/p165-insmod-console.txt`（即 `*-xrdp.txt`）；`p161–p165-dmesg.txt`；`p161–p165-final-state.txt`（即 `*-state.txt`）；`p161–p165-postcheck.txt`；`p161–p165-run-console.txt`（若有）；`p164-ha-off.txt`、`p165-ha-off.txt`；p161 `p161-p0.txt`（无 gbpmdiag 证据）；p161 `p161-modlist.txt`。
- host 抓包：`/mnt/c/temp/m7-arp/p161cap-…-report.txt` … `p165cap-20261226-210432-report.txt`；`p161–p165` 分别有 `.etl`/`.utf8.txt`。
- 复现命令：
  - 冷启：`cd /home/enthlinn/BGW320 && TAG=p16N python3 port/owrt-test/p125_boot.py`
  - 运行：`cd /home/enthlinn/BGW320 && TAG=p16N timeout 260 python3 port/owrt-test/p16N_run.py`（p164 加 `HOLD_MS=10000 ARP_COUNT=2 ARP_GAP_MS=500 ICMP_COUNT=0 CAP_WAIT=40`）
  - postcheck：`TAG=p16N timeout 30 python3 port/owrt-test/postcheck.py`
  - 断电：`python3 /home/enthlinn/bgw-cfe/work/immortalwrt-port/hap.py off`，轮询 `hap.py` 至 entity off/siblings off/W=0。
- 零 eMMC 核对：各轮 `board-p16*.log` 中 `mmcblk` 匹配数为 0；`uname -r` 均为 6.18.69。
