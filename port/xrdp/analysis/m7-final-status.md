# M7 收尾状态（2026-12-26 15:48 最终；task-113/task-114）

## 结论先行
- 目标：BGW320-505（BCM6858/BCM96858）6.18 主线内核下 GPL XRDP 最小有线收发（CPU ring + trap + TX）。
- **M7 已达成（线上端到端闭环）**：p140 ko 冷启 TFTP（零 eMMC 写入）验证通过——UBUS decode windows 恢复、q268 被 t13/t14 消费至空、early trace 满载连续 32 周期、硬件 RX 经 ring3 trap 到 CPU、ARP Reply×2 + ICMP echo reply×2 上线、tx_test 8/8 且总 TX 12 帧（host 抓到 8 个 board ARP Request 并 8/8 回应）。
- **根因 R01**：`xrdp_power_reset()` 的 SR reset 清零 Runner-quad UBUS master（RQ0..3）decode windows（0x600..0x62f），导致 t13/t14 DMA RD 无法译码 DDR/FPM 而停在第 3 次 D94；p140 在 stage3 `xrdp_power_reset(false)` 后、`remap_ru_blocks_m2()`/`data_path_init()` 前默认调用 `bcm_ubus_config()` 恢复 RQ0..3 WIN0/WIN1，并提供 `skip_ubus_reconfig=1` 对照。
- 板卡状态：p140 运行后 quiet root 在线（uptime 13m，printk=1 4 1 7，ignore_loglevel=N），零 eMMC 写入；无后续破坏性操作。

## p140 板测证据链（2026-12-26 15:32–15:48）
### 1) R01 因果闭合（UBUS decode windows）
- pre-insmod quadpeek（`p140-pre-quad.txt` sha `84b2fb6c…`）：RQ0..3 已配置 stock 值 WIN0=0/0/0x000a1e02、WIN1=0x00380000/0x00380000/0x00021b02。
- `p140-insmod-console.txt:111-114` t=418.209439–418.269313：`P140 pre-ubus-reconfig` 四 RQ 全 0、`stock_match=0`。
- `p140-insmod-console.txt:115` t=418.289446：`stage3: p140 restore: bcm_ubus_config() called after xrdp_power_reset (skip_ubus_reconfig=0)`。
- `p140-insmod-console.txt:116-119` t=418.299596–418.359731：四 RQ WIN0/WIN1 恢复，`stock_match=1`；`:509-510` stage3-complete 仍 `stock_match=1`。
- p139 dump（`p140-dmesg.txt:4-26`）确认 RQ0..3 窗口、QUAD0 DDR_0xa40 与 stock 一致；PSRAM_0xa00 无 stock writer。
### 2) q268/t13/t14 疏通
- post-lport（`p140-insmod-console.txt:482-483`）：q268 pdfifo `0x909` wr=9 rd=9 pending=0；q256 `0x808`；upd8 `0x603` wr=3 rd=3；DQM `pushed=popped=21 queued=0 tokens=290`。
- live/p139 dump（`p140-dmesg.txt:4,41,95,138`）：q268=`0x101` pend=0；AG QUAD FIFO 全空、ddr_data wr=rd=167；live `pushed=popped=443 queued=0`；VIQ28 credit=418/432 持续增长且 RNR1 0x13f4/0x13f8 与 AG 差值 0/match=1。
- 对比旧卡死（p138）：q268 0x901 wr=1 rd=9、DQM pushed=193 popped=7、copy_pd[2]/[3] valid=1、trace 5 D94/2 DMA RD。
### 3) early trace 连续循环
- `p140-insmod-console.txt:219` earlytrace ARMED t=419.444804 core1 task13 mode1 wrap1 wakeup_log1。
- `p140-dmesg.txt:394` `rnrtrace dump done examined=128 printed=128 ff=0 zero=0 sentinel=0 all_ff=0`（128 槽全满回绕）；`:266-393` 共 32 组 `FW pc=0x8 acc=0x2 → t13 pc=0xd94 acc=0x365 → DMA RD ev3 pc=0x1000 acc=0x400 → t13 pc=0xe68 acc=0x39a`。
### 4) RX/trap/ring3
- RX#1 t=421.704299 ARP 60B（`p140-insmod-console.txt:432`）；LPORT bring-up done t=421.893134 rc=0（`:462`）；RX#32 t=427.393004（`:579-580`）。
- 汇总：RX# printed 32 全为 `ring=3 vport=2(LAN1) src_port=43 reason=16 rdata=0`；etype ARP×8、IPv4×11、IPv6×13；live `irqs=23 rx_pkts=64 rx_err=0 printed=32`。
- 收尾 IRQ 表（`p140-final-state.txt`）：IRQ36 xrdp_m3_rx=0、IRQ39 rx3=23、IRQ40 rx4=0；feed16=52=0、rec17=53=0、rec18=54=0。
### 5) ARP/ICMP auto-reply 与 TX
- auto-reply 4 帧：ARP t=426.777513/428.402542（`p140-insmod-console.txt:542,582`），ICMP t=426.811467/428.419302（`:546,584`）。
- `flow[0x102] raw=c0 valid=1` t=419.951723（`:272`）；`tx_test: done sent=8/8 total_tx=12 errors=0` t=433.975059（`:595`）；`bbh_tx[1] ddrpd=12 ddrpkt=12 pddrop=0`（`:624`）。
- host pktmon（`p140-cap-report.txt:2-14,32,34,41,43,58`）：`host_req_to_board=35 board_reply_to_host=2 host_reply_to_board=8 host_icmp_req=10 board_icmp_reply=2 board_mac_any=30 alt_mac_any=0 board_req_any=8`；抓到板端 ARP Reply×2、ICMP echo reply×2（seq 34888/34889）、板端 ARP Request×8 且 host 8/8 应答。

## 产物与证据文件
- ko：`port/xrdp/xrdp_m3_probe.ko` 6,422,800 B sha256 `6043cb92a2bbbab20e9051be8dfa23c9afb09427472f02154f884fd788688395`
- main.c：`port/xrdp/xrdp_m3_probe_main.c` 9,148 行 333,677 B sha256 `8c2374632ad8f3dc2e670a46c1395fc5346b8f0def47db9b24176c117e35059e`（`m3-2026-12-26-p140`）
- 镜像：`port/owrt-test/k618p140.elf` 43,425,800 B sha256 `e7ff4c9101fbfb59fd3f7bf6bdac484f9e69b9b3f8fef0ceb15eb2ca98be16d2`；dtb sha256 `621fdcc94c82684f4c4a5bf59a97e72b30a73cd6d732ca8e8219a3e54f63cf15`
- 日志（`port/owrt-test/logs/`）：`p140-summary.txt` (sha `a5de4a28…`)、`p140-insmod-console.txt` (`3daf808a…`, 254,708 B)、`p140-dmesg.txt` (`5f2e0336…`, 115,604 B)、`p140-cap-report.txt` (`de570a7e…`)、`p140-run-console.txt` (`7fbd0ef1…`)、`p140-final-state.txt` (`1488df69…`)、`p140-pre-quad.txt` (`84b2fb6c…`)
- 文档：`port/xrdp/M3-DESIGN.md` §28（离线修复）与 §29（p140 板测收官）；`port/xrdp/analysis/quad-dma-stall.md`；`port/xrdp/logs/m3-audit.log` 与 `port/owrt-test/logs/m3-audit.log`。

## 遗留与后续（生产化前）
- **SA 学习 / 稳态路径（M8 复核更正，见 `docs/plans/M8-doc-corrections.md` X1）**：p140 RX 全部打印 `reason=16 (CPU_RX_REASON_UNKNOWN_SA)`；RX 可用性是 vport `sa_lookup_miss=ACTION_TRAP` 的 UNKNOWN_SA(reason=16) trap 兜底，TCAM 命中未被证实（p140/p141 日志均无 `trap_reason=2`/vport TCAM 命中记录；`tcam_trap=2 tcam_post_lport=1 context_cfg=1` 属已安装但未见效果的实验参数，p141 同镜像 `tcam_trap=0` 仍走同一 reason=16 路径）；SA 学习未实现（ARL valid=0/1024）。SA learning / flow-cache / 稳态大流量下是否改走 q268 尚未验证，实验性 TCAM 参数需固化。
- **q268→ring0 未作为默认路径复测**：p140 `ring34=1` 使用 RXQ3/4（实际 64 包全走 RXQ3，ring0=0、ring4=0）；`ring34=0` 的旧 ring0/q256 默认映射在 UBUS 修复后未板测；生产 driver 应统一队列映射并覆盖测试。
- **feed/recycle 路径当前没有工作，不只是未压测（M8 复核更正，见 `docs/plans/M8-doc-corrections.md` X2）**：p140 日志 1395 次 feed 调用仅写入 1 个描述符（`feed rw=0x0`），IRQ52/53/54=0、ring17/18 freed=0；64 包/12 帧 TX 未触发水位与回收压力，需先修复 feed 路径再做吞吐/长稳验证。
- **PHY/link 集成**：p140 用 `phy_init=0 phy_poll=0 link_cfg=0` 跳过 probe PHY init/link_cfg（历史 PHY poll 全 link=0），host 侧链路 Up 1Gbps；生产化需正确 PHY/MAC link 初始化或明确由 bootloader 接管。
- **TX/auto-reply 边界**：tx_setup 硬编码 qm_q=160+port、scheduler/bbh=port、quantum=255（单口 LAN1 验证通过）；auto-reply 仅 ARPv4+ICMPv4（无 IPv6 NDP/VLAN/分片）；正式驱动应走动态队列分配与内核网络栈。
- **p141 A/B（已完成，2026-12-26 15:58）**：`skip_ubus_reconfig=1` 精确复现旧 hang（RQ0..3 全程 stock_match=0、q268 pend=8、DQM popped=8 冻结 queued=197、copy_pd[2]/[3] valid=1、early trace 6 条非 FF = 4×D94+2×E68、host 22 ARP+3 ICMP 0 回复），与 p140 构成单变量闭环，证明恢复 UBUS decode windows 是必要且充分修复；见 M3-DESIGN §29.6、`logs/p141-summary.txt`（sha 待 pcie 更正计数后更新）。
- **历史失败假设（已排除）**：p127 vport_sa_lookup=0、p128 ingress_filter ARP bit12、p130 cpu_redirect_mode=1/2、p131-133 VIQ28/t13/t14 定向实验均不能绕过 q268 卡住；根因在 UBUS decode window 在 power_reset 后被清零。

## 关键经验
- 不要仅比较 boot 后配置与 probe 启动后寄存器；任何 SR reset 都会重置相关 UBUS/decode 窗口，所有 host 侧重配必须放在每次 reset 之后（或确认 reset 范围）。
- t13/t14 的“第 3 包后停摆”属于 DMA 请求未被 UBUS 译码完成，FIFO 残留与 credit 冻结是下游表现，不是首因；p139probe 的 stage2 单步对照是定位此类硬件状态丢失的高效方法。
- 板上验证应保留同一冷启 pre/post 证据（RQ 窗口、q268/DQM、early trace、RX/TX 与 host 抓包）才能把根因与修复闭环到单一变量。
