# p140 M7 收官记账：q268 全量排空与 UBUS restore 闭环（对照 p137 冻结态）

- 样本：p140（2026-12-26，cold-boot TFTP，stage3，`early_trace=1 early_trace_mode=1 early_trace_task=13 early_trace_wakeup_log=1 early_trace_wrap=1`，`tx_test=8`，`ring34=1 recycle_rings=1`，`max_pkts=64 dump_limit=32`）。
- 构建身份：`port/xrdp/xrdp_m3_probe_main.c` sha256 `8c2374632ad8f3dc2e670a46c1395fc5346b8f0def47db9b24176c117e35059e`（333677B）；`port/xrdp/xrdp_m3_probe.ko` sha256 `6043cb92a2bbbab20e9051be8dfa23c9afb09427472f02154f884fd788688395`（6422800B）；`port/owrt-test/k618p140.elf` sha256 `e7ff4c9101fbfb59fd3f7bf6bdac484f9e69b9b3f8fef0ceb15eb2ca98be16d2`；`port/owrt-test/p140_run.py` sha256 `63e3a37998c0341b3059868a42854fc1269225682122510c708a56f0d7dc9127`。
- 主日志：`port/owrt-test/logs/p140-insmod-console.txt` sha256 `3daf808afaa4bb3a5f54cf4facec7fe5823f6b1e39f20758da3decedbbc5f634`（254708B，2111 个 LF 行）；`p140-dmesg.txt` `5f2e03368eb6c2c8d70c64b5858de41abdddb2c9a9eeb1bc3f912b7410b83240`；`p140-cap-report.txt` `de570a7ebd836a15f16954dd2af0779a2cd114bccb99bcdcdc2f67e1f412f076`；`p140-summary.txt` `20055ee71c34673870dbd1c88b14dbabddd7160f67dc603d26e11d544110cbf8`；`p140-postcheck.txt` `695157e50d0cef3fbdb7e84ae9245bb6b4d287326964f21858bac16dd04f9eab`。
- 一句话：p140 在 `xrdp_power_reset()` 后恢复 UBUS decode windows，q268/group8/t13/t14 全链路恢复消费，DQM 全局始终 `pushed==popped`/`queued=0`，q268 `total/dqm_valid` 始终 0，PDFIFO 指针回到相等态且 copy_pd 槽 `valid=0`；64 个 trap 全走 ring3；early trace 128 槽全有效、32 个完整循环；TX `bbh_tx[1]` 12 帧 = 8 tx_test + 4 auto-reply（2 ARP + 2 ICMP）。

## 1. q268 / q256 / q257 / q267 DQM 与 QM PDFIFO 记账

### 1.1 全局 DQM 与 QM valid

| 检查点（日志行） | 全局 DQM pushed/popped/queued/tokens | q268 total/dqm_valid | q267 total/dqm_valid | q257/q258 total_valid | q268 PDFIFO（WR/RD） | 备注 |
|---|---|---|---|---|---|---|
| pre-enable `:184-193` | 0/0/0/288（`:194`） | 0/0（`:193`） | 0/0（`:193`） | — | 0x00000000（0/0，`:184`） | 初始清零 |
| post-dpi `:278-287` | 12/12/0/289（`:279`） | 0/0（`:287`） | 0/0（`:287`） | 0/0 | 0x00000808（8/8，`:278`） | 无积压；q256 PDFIFO 0 |
| post-rx `:393-403` | 19/19/0/290（`:395`） | 0/0（`:403`） | 0/0（`:403`） | q257/q258 0/0；q256 PDFIFO 0x101（1/1，`:394`） | 0x00000808（8/8，`:394`） | 计数器增量仅全局；q268 无挂起 |
| post-lport `:481-491` | 21/21/0/290（`:483`） | 0/0（`:491`） | 0/0（`:491`） | q256 PDFIFO 0x808（8/8，`:482`） | 0x00000909（9/9，`:482`） | `ptr_delta_words=0 pd_slots_hint=0` |
| tx_test 快照 `:586-601` | 347/347/0/292（`:601`） | —（未单独打印） | — | q257 total/dqm=0/0（`:597`）；q258 total/dqm=0/0（`:599`） | 随 E6 `:811` 为 0x808（8/8） | 8 个 tx_test 均已离开 q257 |
| E6（stage3 前）`:807-820` | — | — | — | q256 PDFIFO 0x101（1/1，`:807`）；q267 PDFIFO 0（`:810`）；q257/q258 0（`:808-809`） | 0x00000808（8/8，`:811`） | UPDATE[3]=5/5（`:815`），UPDATE[8]=6/6（`:820`） |
| stage3 初读 `:835` | 373/373/0/292 | 0/0（`:890`） | 0/0（`:890`） | q256 PDFIFO 0（`:881`） | 0x00000909（9/9，copystate `:482` 之前；`:889` 为 0x101 1/1） | 437.447 tile q268 0x101（1/1，`:889`） |
| stage3 复读 `:880-890` | 393/393/0/292（`:882`） | 0/0（`:890`） | 0/0（`:890`） | q257/q258 0/0（`:831/:833`） | 0x00000101（1/1，`:881`）；upd8 0x201（1/1，`:881`） | VIQ28 credit=368（`:883-884`） |
| early-dump `:1536-1563` | 457/457/0/292（`:1555`；baseline `:1541`） | 0/0（`:1538`、`:1563`） | 0/0（`:1563`） | q256 PDFIFO 0（`:1554`） | 0x00000101（1/1，`:1554`、`:1562`） | upd8 0x201（1/1）；VIQ28 credit=432（`:1542`） |
| 后续 live timer | 443/443/0/292（`:1237`）→457/457（`:1340`）→459/459（`:1634`）→461/461（`:1737`）→471/471（`:1943`、`:2046`） | q268 head/tail=0x0，rc=-8/-8（同各 live 行） | — | — | — | 全窗口零积压 |

- **q268**：所有 post-traffic 快照 `q268 total=0/0 dqm_valid=0/0`（`:403`、`:491`、`:890`、`:1538`、`:1563`），DQM 全局 pushed 与 popped 同步推进（`:279→395→483→601→835→882→1555`），`queued=0` 贯穿。p140 无任何 per-q268 DQM 积压；q268 的 PDFIFO 状态从 0x808(8/8)→0x909(9/9)→0x101(1/1)→0x808(8/8)→0x101(1/1) 变化，均为 WR==RD 的相等指针态，诊断字段 `ptr_delta_words=0 pd_slots_hint=0`（`:394`、`:482`、`:881`、`:1554`）。
- **PDFIFO 槽已清空**：early baseline 读 copy_pd[2] raw `00000000 4a4040a9 14000844 14004840`，`valid=0`（仅旧 payload 残留，`:1547-1548`）；copy_pd[3] raw `00000000 710181a8 1f000844 1b004840`，`valid=0`（`:1549-1550`）。与 p137 冻结时 `[2]/[3] valid=1` 相反，说明 t13 已消费并清 valid。
- **q267**：pre-enable/post-dpi/post-rx/post-lport/stage3/early-dump 的 q267 均 `total=0/0 dqm_valid=0/0`（`:193`、`:287`、`:403`、`:491`、`:890`、`:1563`），PDFIFO 恒 0（`:810`、`:1562`），DQM head=tail=0（`:196`、`:290`、`:406`、`:494`、`:1566`）——**q267 全程未使用**。
- **q256**：仅短时/数量很小的 trap 路径（post-rx PDFIFO 0x101→post-lport 0x808→E6 0x101→stage3/early 0）；q256 `total/dqm_valid` 在 early baseline 为 0（`:1563`），不影响 q268 记账。
- **UPDATE FIFO**：E6 中 group3（q256）UPDATE=0xa05（5/5，`:815`），group8（q267/q268）UPDATE=0xc06（6/6，`:820`）；stage3 后 group8 copystate upd8=0x201（1/1，`:881`），early=0x201（1/1，`:1554`）。post-rx/post-lport 的 upd8 为 0x402（2/2，`:394`）和 0x603（3/3，`:482`）。即流量期间 group8 update 指针始终向前并保持 `WR==RD`，t14 及时读走，无 update 积压。
- **边界说明（原始字段异常）**：post-dpi 的 copystate 打印 `upd8 raw=0x00020904 wr=260 rd=4`（`:278`）及同阶段 E6 前 `diag post-dpi ... upd8 raw=0x00020d06 wr=262 rd=6`（`:286`）与前后的低 3 位项计数形态不一致；同一时刻 q268 PDFIFO=0x808、q268 total/dqm=0，故不据此判断积压。后续 post-rx、post-lport、stage3、early 的 update 值回到 2/2、3/3、1/1、1/1；应把这些 post-dpi 原始读数当作初始化/采样瞬态，而非队列未排空证据。
- **VIQ28 信用动态**：post-dpi 16（`:280`），post-rx 18（`:396`），post-lport 20（`:484`），stage3 368（`:883`），early-dump 432（`:1542`），live 434（`:1677`）、436（`:1780`）、446（`:1986`）等；0x13f4/0x13f8 镜像与 AG credit 差值恒 0（`:397`、`:485`、`:884`、`:1677`、`:1780`、`:1986`）。与 p137 冻结态 credit=20 恒定的对照见 §4。

## 2. ring0 / ring3 / ring4 与共享计数器别名

- p140 结束快照：stage3 `:880` 与 early-dump `:1553` 打印 `RX ring0 pkts=64 irqs=23 errs=0 | ring34 active=1 r3=1(idx 64/207) r4=1(idx 0/0) pkts=64 irqs=23 errs=0`；early baseline `ring0 r/w=0/0`、`rx_pkts=64 rx_err=0`（`:1537`）。
- **ring0 实际 0 包**：live timer 的 `data0 ridx=0 widx=0` 全程不变（`:1013`、`:1186`、`:1583`、`:1686`、`:1892`、`:1995`），且 dump 中所有 32 条 `RX#N` 都是 `ring=3`（`:441-589`）。打印成 `ring0 pkts=64 irqs=23` 的根因是 **m3_rx_packets/m3_irq_count 为 ring0 与 ring3/4 共享别名**：声明见 `port/xrdp/xrdp_m3_probe_main.c:705,707`，ring0 IRQ 在 `:2111,2131` 自增，ring3/4 IRQ 在 `:2169,2193` 同样自增，copystate 打印点 `:7027-7028` 直接读共享值。因此 **不能用 “ring0 pkts=64” 判断 ring0 有包；真实 ring0 data ring 是空的**。
- **ring3 实收 64 个 trap**：dump_limit=32，打印的 32 条 `RX#1..32` 全部 `ring=3 vport=2(LAN1) src_port=43 reason=16`，etype 分布 `0x0806×8、0x0800×11、0x86dd×13`（`:441-589`）；`rx_pkts=64 irqs=23`（`:1537`）、ring3 `idx 64/207`（`:1553`）说明其余 32 个包也走 ring3，只是 dump 限 32 条。`max_pkts=64 reached, masked RXQ3` 见 `:585`。ring4 `0/0`，未使用。
- 中断核对：`p140-final-state.txt` 与 `p140-postcheck.txt` 显示 `36 xrdp_m3_rx=0`、`39 rx3=23`、`40 rx4=0`、`52 feed16=0`、`53 rec17=0`、`54 rec18=0`；与 ring3 irqs=23 一致（feed/rec 为轮询/kthread 路径，IRQ 计数 0 不是故障）。

## 3. feed16 指针变化

| 时点（行） | feed16 idx（读/写） | fill calls / filled / short | 备注 |
|---|---|---|---|
| post-dpi `:277` | 0/0 | 0/0/0 | 尚未启动 |
| post-rx `:393` | 1/0 | 2/1/2 | `irq_ok=1` |
| post-lport `:481` | 2/0 | 36/1/36 | 开始有 recycle |
| stage3 `:880` | 176/141 | 779/142/779 | `feed base=0xbec0000 entries=16384`（`:1558`） |
| early-dump `:1553` | 208/173 | 1395/174/1395 | baseline `feed16 r/w=208/173`（`:1537`） |
| live 440.703 `:1013` | 186/151 | — | 持续前进 |
| live 447.975 `:1186` | 201/166 | — | — |
| live 450.045 `:1289` | 208/173 | — | — |
| live 452.125 `:1583` | 209/174 | — | — |
| live 454.215 `:1686` | 210/175 | — | — |
| live 456.285 `:1789` | 210/175 | — | — |
| live 458.375 `:1892` | 215/180 | — | — |
| live 460.455 `:1995` | 215/180 | — | — |

- `feed16` 创建日志：`DIAG feed chosen_entries=16384 ring=16 host_entries=16384 base_va=... base_phys=0xbec0000 rw=0x0 ridx=164 widx=129 api_rc=0/0`（`:703`），对应 `feed_entries=16384 base=0xbec0000`（`:1537`）。
- 读数呈“读写指针双增、差异稳定在约 35”“filled 持续增加”的健康循环；未出现 p137 那种只停在 `2/0` 的长期不前进。`filled` 在 early-dump 174、live 阶段维持增长，说明主机侧回收/补 feed 工作正常（与 §4 p137 对照）。

## 4. earlytrace 128 槽事件分布

- 启动：`earlytrace ARM start mode=1 task=13 wakeup_log=1 wrap=1 manual_stop=1`（`:212`）；配置 `wrap=1 mode=1 ... task=13`（`:216`）；`ARMED` at `419.444804`（`:219`）。
- dump（`450.126`）：pre-stop `on=1 total_cnt=0 ... counter=2463229207`（`:1392`、`:1393`）；post-stop `on=0 total_cnt=0 counter=2464242804`（`:1395`）；`rnrtrace dump status ... trace_wp=432`（`:1407`）；`dump done examined=128 printed=128 ff=0 zero=0 sentinel=0 all_ff=0`（`:1536`），随后 `earlytrace dump done; armed=false`（`:1581`）。**128 槽全部写入有效事件，无 FF/零槽/哨兵**。
- 逐槽统计（TRACE#0 `:1408` … TRACE#127 `:1535`）四类严格各 32 次：

| 事件类 | ev | task | pc | acc | 次数 | 日志证据 |
|---|---:|---:|---|---|---:|---|
| t13 入口/活跃 | 1 | 13 | 0xd94 | 0x365 | 32 | `:1409` 起每 4 槽循环；`:1411`、`:1535` 等 |
| t13 中段完成 | 1 | 13 | 0xe68 | 0x39a | 32 | `:1409`、`:1413`、`:1533` 等 |
| scheduler DMA RD | 3 | 0 | 0x1000 | 0x400 | 32 | `:1408`、`:1412`、`:1532` 等 |
| scheduler FW | 3 | 0 | 0x8 | 0x2 | 32 | `:1410`、`:1470`、`:1534` 等 |

- 线性顺序从中间相位开始：#0 DMA RD → #1 E68 → #2 FW → #3 D94 → #4 DMA RD → …（`:1408-1411`），按环形回绕对齐后是固定的 4 事件循环：
  `FW pc=0x8 acc=0x2 → t13 pc=0xD94 acc=0x365 → scheduler DMA RD pc=0x1000 acc=0x400 → t13 pc=0xE68 acc=0x39a`；
  128 槽 = **32 个完整循环**，无断点、无 t13 卡死后不再 E68 的尾部。
- 字段语义按既有核验：`ev=1` 为 `TRACE_EVENT_CS_IDLE_ACTIVE`（上下文切换到 task13；`rdp_drv_shell.h:42-47`），`ev=3` 为 `TRACE_EVENT_SCHEDULER`；`acc` 是 scheduler 位图，bit1=FW、bit10=DMA RD（`rdp_drv_shell.c:114-133`，事件名表 `events[]` 在 `:118-121`）。`ev1 task13` 的 D94/E68 是 PC 采样记录，不应当作“完成 PD 的总数”；但 128 槽连续循环足以证明 t13 调度/执行窗口没有像 p137 那样停在第 3 次 D94 后。
- `total_cnt=0` 仍出现在 profiling result（`:1393`、`:1395`），不能据此判“无事件”；判据是 128 槽内容和 `examined=128 printed=128 ff=0`（`:1536`）。

## 5. TX：bbh_tx[1] = 12 的分解

- TX 链路配置成功：`tx: flow[0x102] raw=c0 valid=1 after rdd_tx_flow_enable`（`:272`）；`tx: ready port=1 vport=2 qm_q=161 bbh_channel=1 sched=1 quantum=255 ds_start=160`（`:273`）。
- **tx_test 8 帧**：start `433.175363` count=8 gap_ms=100（`:586`）；随后 8 次 `DIAG tx QM_PD_INDIRECT_CTRL[0] queue_num=257 cmd=1 done=1 error=0 raw@600=01010101`（`:587-594`）；`tx_test: done sent=8/8 total_tx=12 errors=0`（`:595`）。`q257 total_valid/dqm_valid=0`（`:597`）、`q258 0`（`:599`），8 帧均离开 q257。
- **auto-reply 4 帧**：ARP 2 帧（etype=0x0806，`:542` at 426.777513、`:582` at 428.402542）+ IPv4/ICMP 2 帧（etype=0x0800，`:546` at 426.811467、`:584` at 428.419302）；`total_tx=12` = 8 + 4。
- **bbh_tx[1] 计数**：`DIAG tx_test bbh_tx[1] ... ddrpd=12 ... ddrpkt=12 pddrop=0 stscnt=0 stsdrop=0 ...`（`:624`，434.412596）；其余 bbh_tx[0,2..7] 全 0（`:623`、`:625-630`）。因此 `12 = 8 个 tx_test + 2 个 ARP reply + 2 个 ICMP echo reply`，且全部经 BBH TX1/port1 发送，无 pddrop/stsdrop。
- **旁证（主机侧 pktmon）**：`p140-cap-report.txt:14` `P134_SUMMARY host_req_to_board=35 board_reply_to_host=2 host_reply_to_board=8 host_icmp_req=10 board_icmp_reply=2 board_mac_any=30 alt_mac_any=0 board_req_any=8 line_count=84`；`:33-43` 可见板卡 2 个 ARP Reply（20:78:52:C9:7D:3C is-at 192.168.1.77）及 2 个 ICMP echo reply（seq 34888/34889），主机也回复了 8 个 board ARP Request（8/8）。物理链路与 XRDP TX 均打通。
- 备注：`DIAG stage3 bbh_tx[1]` at 436.968 再读为 0（`:858`，晚于 tx_test 约 2.5s）；本记账以 tx_test 时刻的直接读数 `:624`（12）为准，并保留 stage3 的后续读数差异，避免把两次不同时点的快照混为同一状态。

## 6. 与 p137 冻结态对照

| 项目 | p137（冻结，`p137-insmod-console.txt`） | p140（恢复/排空，本日志） |
|---|---|---|
| UBUS decode windows | 未恢复（p140 之前的故障条件；p140 pre 为 `stock_match=0`） | pre `stock_match=0`（`:111-114`）→ `bcm_ubus_config()`（`:115`）→ post `stock_match=1`（`:116-119`），后全程保持 |
| DQM global pushed/popped/queued | `197/23/174`（`:1824`，早于后续 188/23/165、`:772`）；`pushed≫popped` | 全程 `pushed==popped`，`queued=0`；末次 `457/457/0`（`:1555`），live 到 `471/471`（`:1943`、`:2046`） |
| q268 total/dqm_valid | `176/174`（`:1821`） | `0/0`（`:403`、`:491`、`:890`、`:1538`、`:1563`） |
| q268 PDFIFO | `0x901`，WR=1/RD=9，`ptr_delta_words=8 pd_slots_hint=2`（`:1837`） | `0x808/0x909/0x101`，均 WR==RD，delta=0（`:394`、`:482`、`:881`、`:1554`） |
| copy_pd[2]/[3] | valid=1、serial=37/36、plen=60（`:1830`、`:1832`） | valid=0（旧 payload 残留，`:1547-1550`） |
| q267 | 0/0 未用 | 全程 0/0 未用（`:491`、`:890`、`:1563`） |
| ring3 包数 | 2 个 trap（`:1820` `rx_pkts=2`；`early-post ring0 r/w=0/0`） | 64 个（`:1537`、`:1553`），其中 32 条 dump 全为 ring3（`:441-589`） |
| ring0 实际数据环 | r/w=0/0（`:1820`），仅共享别名显示 pkts | r/w=0/0 全程（`:1537`、`:1013`、`:1583` 等） |
| feed16 idx | 早停 `2/0`（`:1820`） | `2/0→176/141→208/173→209/174→215/180`，持续前进（`:481`、`:880`、`:1553`、`:1583`、`:1892`） |
| VIQ28 credit | 恒 20（`:1825`） | 16/18/20→368→432→434→436/446 动态（`:280`、`:396`、`:484`、`:883`、`:1542`、`:1677`、`:1780`、`:1986`） |
| early trace | 12 non-FF：5 条 task13 D94/E68 与 DMA/FW 交替，第 3 次 D94 后无 E68（`:1807-1818`） | 128 槽全有效：D94×32、E68×32、DMA RD×32、FW×32 = 32 个完整循环（`:1408-1535`、`:1536`） |
| TX | p137 TX 8 帧 8/8、q257/258 total 0；当时因果链仍卡在 RX 交付/UBUS | 12 帧经 bbh_tx[1]（8 tx_test + 4 auto-reply），host 抓到 2 ARP Reply +2 ICMP Reply（`:624`、`p140-cap-report.txt:14,33-43`） |

## 7. 结论与边界

1. **p140 的核心差异是 UBUS restore**：`xrdp_power_reset()` 后没有恢复 RQ0..RQ3 decode windows 时 `stock_match=0`（`:111-114`）；在 stage3 调 `bcm_ubus_config()` 后 windows 立即恢复为 stock 值、`stock_match=1`（`:115-119`），并保持到 stage3-complete（`p140-summary.txt:20-24`，对应日志 `:149`、`:223`、`:265`、`:509`）。随后 q268 从 DQM 持续被消费、PDFIFO 不积压、t13/t14 trace 连续、ring3 收到 64 个 trap，形成从修复到数据面的闭环。
2. **q268 记账**：p140 没有任何 q268 积压；q268 total/dqm=0，PDFIFO WR==RD，copy_pd valid 已清；q267 全程空闲。DQM 全局计数在所有取样点 pushed==popped 且 queued=0，故不能把 post-dpi 的全局 12/12 或任意全局增量误归到 q268 积压。
3. **ring0/ring3**：展示的 `ring0 pkts=64` 是 `m3_rx_packets` 共享计数别名；真实 ring0 data ring r/w=0/0，64 个包全在 ring3（reason=16，vport=2）。p137 的 ring3 只有 2 个，p140 为 64 个。
4. **feed16**：p140 指针持续前进且 filled 增长；与 p137 的静态 `2/0` 形成对照，说明主机侧 feed/recycle 恢复。
5. **trace 与 TX**：128 槽无 FF 且 32 个完整循环；`bbh_tx[1] ddrpd=ddrpkt=12` 分解为 tx_test 8 + auto-reply 4（2 ARP +2 ICMP），与主机抓包的 2 ARP Reply、2 ICMP Reply、8/8 主机应答一致。
6. 限制：p140 日志没有 per-q268 `DQM pushed/popped` 独立计数器，只有全局 DQM 计数和 q268 total/dqm_valid；本报告的 q268 无积压结论由“全局 pushed==popped/queued=0 + q268 total/dqm=0 + PDFIFO WR==RD + copy_pd valid=0”共同支持，未虚构未打印的 per-q268 计数。另 `DIAG tx_test DQM q...` 的 `ag rc=-8/-8` 为既有诊断 getter 越界读错误，不影响 DQM 全局与队列配置读数。
