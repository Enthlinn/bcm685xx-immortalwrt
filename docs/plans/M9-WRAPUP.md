# M9 收尾与续做入口（2026-12-29）

> 状态：**M9-E 多口收尾完成并已推送（LAN1/2/3 三口物理验证全部通过；m9w32 线回 LAN4 回归 6/6 好 boot、0 停摆）；m9w33a 只读诊断命令（txdiag/txmon，未 commit）+ m9w33b 线在 LAN3 8 冷启 7 好/1 坏（t1 q162 停摆 250 ms 级签名，见 §0.1 与 board-log §42）**；最终交付镜像 `k618m9w28c.elf`（md5 `c1576f23113b6a321cf9339d0a2abf97`）+ `k618m9w17b.dtb`（`05c6fde6…`），源码 = **HEAD `587f1bc0`**（已 push origin/master）；默认 `lan_ports=0xe` 三口 netdev eth0/eth1/eth2 + RX vp demux + 每口 PHY link/carrier + br-lan 三口；物理验证 LAN1（外壳 LAN4）14/14 ping、LAN3（外壳 LAN3=lport2）4/6、LAN2（外壳 LAN2=lport3）2/2。**一页汇总见 §0.1**。板子已 HA off 并关机，全程 CFE 内存启动、零 eMMC 写入。
> **2026-12-29 21:56 续记（m9w29）**：物理改线到外壳 LAN3 验证 lport2——发现并修复桥 MAC 帧 `PACKET_OTHERHOST` 丢包（m9w28c；6 多口冷启 4/6 + 1 回退 ping/长 ping/动态 ARP 通过；遗留 q162 DQM 间歇卡滞 2/6）；修复由 lead 提交为 `587f1bc0` 并推送。物理映射：外壳 LAN4=lport1、LAN3=lport2（已验）。细则见 board-log §39、rx-results §6.18、recon §5.3。
> **2026-12-29 22:24 续记（m9w30）**：物理改线到外壳 LAN2 验证 lport3（PHY4/eth2/vp=3/q163/BBH_TX3/flow 293）：复用 `k618m9w28c.elf`+`k618m9w17b.dtb`，2/2 冷启好（PHY4 1000/full、eth2 carrier=1、br-lan 三口、RXVP b8=0x86 vp=3→eth2、`mp_tx 3 1` q163 110528→110532、ping 5/5 + 长 ping 30/30 0% loss、动态 ARP、双向 tcpdump）；本轮未复现 q162/163 停摆。三口物理映射完成：LAN4=lport1、LAN3=lport2、LAN2=lport3（**线缆最终应移回外壳 LAN4**）。详见 board-log §40、rx-results §6.19、recon §5.4。
> **2026-12-29 22:52 续记（m9w32 终态）**：线回外壳 LAN4（lport1）做 LAN1 回归——同一镜像 `k618m9w28c.elf`+`k618m9w17b.dtb`（源码 `587f1bc0`）**6/6 冷启全好（0 停摆）**：PHY2 link=1 1000/full、eth0 carrier=1/up（eth1/2 carrier=0）、br-lan 三口（port1 eth0 forwarding）、host base 5/5 + 长 ping 30/30 + final 5/5 全 0% loss、动态 ARP 3/3 + neigh `REACHABLE`、RXVP 16 条 `b8=0x82` vp=1→eth0（drop=0）、`mp_tx 2 8`/`mp_tx 3 8` 8/8、q161 PDFPTR 平衡；OTHERHOST 修复无回归。**M9-E 多口收尾完成**；线缆在外壳 LAN4，HA off。详见 board-log §41、rx-results §6.20、recon §5.5。
> **2026-12-29 23:50 续记（m9w33a/m9w33b）**：m9w33a 只编不上板：修 schedq 索引（q-160）与 BBH_TX 实例选择（lport→1/2/3 实例，`0x82d04000/8000/c000`），新增只读命令 `txdiag [lport]`、`txmon <secs> <ms>`（环 128×384 B、250 ms 级、不持 tx_lock、不读清寄存器）、`txmonlog <n>`，`tx_att_*/ser` 计数；`k618m9w33.elf`（md5 `5665d56e64aacae214fdf52a32832c3b`）+ `k618m9w17b.dtb`。m9w33b 线在**外壳 LAN3（lport2/eth1）**：8 冷启 **7 好 / 1 坏（t1）**；好 boot base 5/5、长 ping 40/40 0% loss、RXVP vp=2→eth1、mp_tx 2/3 8 8/8、q162 PDFIFO 全程 WR==RD、`ser=0`。t1 停摆高分辨签名：27.05 s q162 PDFIFO 冻结 `0x0901`（WR=1 RD=9）、DQM HEAD 冻结 110372 而 TAIL 增长（≡pend 52@43 s、132@70.6 s）、NE/PR=0x4、BBH_TX2 停摆前 10 PD/820 字节（好 boot 1484）停摆后 1 PD/0 字节、`ser` 0→132→392；q161/BBH_TX1 与 core0/core2 正常。详见 board-log §42、rx-results §6.21、recon §5.6。HA off，线缆在外壳 LAN3，git HEAD `587f1bc0`（工作树含 m9w33a 未提交改动）。
> **2026-12-30 02:43 续记（m9w33b2 坏现场取证）**：m9w33a/m9w33b 之后，m9w33b2 在 LAN3（lport2/eth1）首个冷启再次抓到 q162 停摆坏 boot（uptime ~35 s 首 ping 时刻 q162 冻结、`ser=2`），现场保留做 txb 系只读取证与实验（全程 HA on、不写 eMMC、不 commit；HEAD 仍 `587f1bc0`，工作树 = m9w33a 诊断改动 + 本轮授权白名单写 wake/mp_tx）：① 坏现场基线：q162 `PDFIFO=0x109→…`，DQM HEAD 110380/110400 冻结、TAIL 增长（pend 212–220）、NE=PR=4、TV 50–56；q161 正常（PDFIFO 0x101/0x808、HEAD==TAIL）；BBH_TX2 计数全 0；core0 `WK=6 PC=0x388 PROF=0x16000`；core2 `PC=0x1de PROF=0xe000 WK=3`。② raw 表：q162 两槽 `3c000080 12000000 00000000 8100f0c8 / 8000f0c8`，q160/q163 全 0；schedq[0..7] w0 = 01040410/01010110(后 01010130)/01020230/01030310/01000010/01050510/01060610；0x2a28=0、0x2a34=0x10000000、0x2a64=0x01000000、0x2a94=0x0000a000；BBH_TX2 0x18=0x603aa、0x10=0x545、0x20/24=0x100420。③ T1 实验（wake 6×3）：HEAD +8/+8/+4（110380→110388→110396→110400）、PDFIFO 0x109→0x901→0x109→0x800、BBH_TX2 各处理 2/2/1 个 **0 字节 PD**（SRAMBYTE=0）；schedq[1]/[2] 瞬态 prefetch 位翻转（01010130 / 01020210）、槽内容改写（…8a00f0c8/…8c00b8ca 等）；`mp_tx 2 1` 后 TAIL +4 但槽未重填、BBH_TX2=0。④ txb §12.5 E1–E3：E1 wake=6 → PROF 全 0x1a000（THR6）20/20、PC 0x125→0x6ef 线性 +0x4e（前 4 个在 [0x94,0x230]），但 HEAD 110400 不动、BBH_TX2=0；E2 wake=7 → PROF 全 0x1e000（THR7）5/5、q163 空、BBH_TX3 全 0、无异常；E3 wake=6 紧接 `mp_tx 2 1` → TAIL 110616→110620、HEAD/PDFIFO 不变、BBH_TX2=0、槽未重填。→ 线程号↔PROF 映射确认（6→0x1a000、7→0x1e000、5→0x16000、1→0x6000、3→0xe000）；wake 能让 core0 跑到对应 tx_task 线程，但在 PDFIFO=0x800 态下 QM/BBH_TX2 侧不再出现 pop/PD 处理动作。⑤ 日志：`board-m9w33b2-t1.log`、`board-m9w33b2-t1b-mem0-read.txt`、`board-m9w33b2-t1b-pd-raw.txt`、`board-m9w33b2-t1c-txdiag.txt`、`board-m9w33b2-exp-{baseline,wake1,wake2,wake3,mptx,final}.txt`、`board-m9w33b2-exp2-{e1-pre,e1,e2,e3}.txt`；串口 `/tmp/serial_m9w33b2.log`；文档 board-log §44–§45、rx-results §6.23–§6.24。收尾：`hap.py off` → `off->OK`，板离线；板内 RAM 镜像为 `k618m9w33.elf` + `k618m9w17b.dtb`（坏 boot），线缆在外壳 LAN3（lport2）。未 commit/push。
> **2026-12-29 17:45 续记（m9w10–m9w24，优先于下文 01:07 快照里的 §2/§5 旧状态）**：大帧（TX≤2047/RX≤1728）已提交 `d9559e98`；开机默认 IP `192.168.1.77/24` 固化（`1de76e5d`）；Type B 停摆归因为 **warmup=1 路径**，默认 warmup=0 时 **58/59 冷启好（98%）**，最终 HEAD 无 warmup/pace 代码；`tx_pace_us` 限速经对照证实无关。细则见 §0、board-log §29–§34、rx-results §6.8–§6.13。
> 续做先读本文件；再按需读 `M9-stage3-port-map.md`（硬件/寄存器对照）、`M9-stage2-rnr-bbh-design.md`（RNR/BBH/QM/FPM 设计）、`M9-stage3b-rx-research.md`（RX 路线调研）与 `M9-stage3-board-log.md`（m9w–m9z 过程）。版本 6.18.69 / crysister `bcm685xx-immortalwrt`。

## 0. 续记：m9w10–m9w24（2026-12-29 13:00–17:45）

- **提交**：`b032bfe9`（debugfs Type B 诊断与恢复实验）、`1de76e5d`（默认 LAN 地址 `192.168.1.77/24`，uci-defaults）、`d9559e98`（大帧：TX 14..2047 B、RX ≤1728 B，原 512 B 上限是 FPM pool4 256 B 时代遗留）。均为 origin/master 已推送；最终工作树干净。
- **Type B 停摆收口（m9w17–m9w24）**：
  - 判据修正：所谓 core0 “忙循环 PC 0x1b1..0x1fed” **好 boot 也走**（t12 见 0x115/0x14c/0x1b1/0x2ab/0x40a/0x62b，是正常 idle/执行路径）→ 自动复苏 S3 假阳性、clean_init 使 RX/TX 双死，**弃 S1–S3**。坏 boot 真特征：`0x1808=0x01010130`（好 `0x01010110`，fw 私有 prefetch_pd 半截 ping-pong）、`0x2a28≠0`（BBH_TX1 TCONT 在途字节）、`PROF=0x6000`、q161 `PDFPTR` 失衡。
  - 触发窗口：首 open 后 ~2.4 s，即 preinit **failsafe 广播**（1043 B，192.168.1.1→192.168.1.255:4919，4×1/s，`fs_failsafe_wait_timeout=4`）+ RS/NS/MLD/M9KA 60 B；好/坏 boot 的帧序列几乎一样。
  - 对照统计：**warmup=0（默认，m9w15 起）58/59 好（98%）**；warmup=1 共 10/24 好（~42%，与 delay 200/0 无关，m9w18 5/12、m9w22 3/6、m9w23 2/6）；`tx_pace_us` 5 ms 曾见 12/12 与 11/12，但 burst 内 pace wait≈0，A0（pace=0）12/12、去 pace 的 m9w18b 6/6 → **pace 无关**。嫌疑：`net_open` 中 rx_poll/ka 启动前多发的那帧 60 B TX（及随之 c0_aux 读/slot 变化）。m9w24 纯 HEAD 12/12 好。
  - **遗留**：m9w9–m9w14（warmup=0，无 warmup 代码）仅 7/17 好，而 m9w15 只改帧长上限（diff 已核对无其他改动）后 46/47 好 → 机制未解释，记录在案。
  - 压测（m9w16/m9w19）：1472 B 1000 pps → 板 rx/tx Δ=2000/2000、0 丢包、CPU 3.4–7.4%；@0 ms（~4.8 kpps）板只收 782–1218/2000——HZ=100 下 RX poll ~18–20 ms × 64 desc ≈ **3.5 kpps 上限**（m9w16 的 0 ms 0 丢包实为 flooder 实际 ~425 pps 的假象）；`ping -A 500×1472` 0% loss。>3.5 kpps 需 poll 中 `n==cap` 续排/提 cap（未做）。
  - 中断：DTS `GIC_SPI 128` 在（virq15），但 stock fw0 不使能 UBUS ISR/ITR=0，`/proc/interrupts` 无 xrdp → 现阶段轮询；接中断/NAPI 仍待做。
- **事故记录**：16:47 清路由器 `/tmp`（tmpfs 曾 100% 满）误删 `k618m9w*.elf`，已从 `/mnt/c/tftproot` 重传并核对 md5 后重跑；`s3b-impl` 每轮结束执行 `hap.py off`。
- **m9w25（commit `e7a8eb05`，已推 origin/master）**：RX poll 循环续排（单次 `rx_consume` 上限 256、单轮 1024 desc 或 4 ms、ring0 未空立即续排）+ `rx_hold[512]` 防泄漏（满则保留 r0ri 不消费）+ `memcpy_fromio`；镜像 `k618m9w25.elf`（md5 `b22b092e0a6d5a98c19e27c06111ba75`）+ `k618m9w17b.dtb`。冷启 12/12 好（0 WEDGE）；1000pps 2000×1472 0 丢；**4.8kpps@0ms 2000×1472 0 丢**（原 782–1218/2000）；短帧 4000×64@0ms（~13kpps）收 1931/4000（~6kpps 上限，fw/ring0 侧，驱动 `rx_drop=0`）。board-log §35 / rx-results §6.14。
- **三条只读侦查（2026-12-29 18:30–19:00，均未占板）**：
  - 中断：[m9-irq-recon.md](m9-irq-recon.md)——stock CFE fw1 无 t3 中断合并线程（labels 无 coalescing、CNTXT t3 全 0、`rdd_cpu_if_init` 被 `_CFE_REDUCED_XRDP_` 裁空、恢复表无 0xb28/0xbf0/0x300）→ 无人写 `UBUS_SLV.ITR`，ISR 永不为 1；GIC 链路（virq15）本身已通。结论：先不做中断，降延迟用 hrtimer/kthread 轮询；真中断须换 PON fw1+core1 表移植。
  - 多口：[m9-multiport-recon.md](m9-multiport-recon.md)——LAN1/2/3 ↔ lport port1/2/3、XLMAC0_1/2/3、BBH_TX `0x82d04000/80/c0`、DS q161/162/163、flow 289/291/293、PHY addr2/3/4；**纠偏：LAN1 RX flow=289（295 属 port4）**，m9w26 已实测定案（§5.1）；TX 单环仅改 `first_level_q`；RX 单 ring0/feed 需按 `vp=(b[8]>>1)&0x1f` demux；驱动硬编码约 14 处；MAB WRR 位公式对 port2/3 有误、QEGPHY 掩码写死仅 port1。
  - 新 fw0：[m9-fw0-recon.md](m9-fw0-recon.md)——三份 CFE fw 均 ACE 8192 word（2.4.0.00000），CFE 走 GPL 恢复表 11745 项；QM 仅 g0/g3/g8（`-DCPU_TX_RING` 剪掉 g4/g5）；旧 fw2 无 t0/t1；路线 B（QM g4/g5）须整套换 new fw2+core2 布局/context/表；路线 A（自研 core0）须重写 DS_TM 全套表契约（以仅换 core0+保留 core1/2 stock 为第一阶段）；短期建议保 stock。
- **m9w26（多口只读 A 组 dump，`k618m9w26.elf` md5 `5880bbdf3f5af76b3716656bb49006e6`，kernel `8afc5c49…`，DTB `05c6fde6…`；基线 HEAD `e7a8eb05` + 未提交只读 +214 行；2/2 冷启好）**：`M9MP[boot]/[cmd] A1..A8` 实读回填 `m9-multiport-recon.md` §5.1。要点：**flow 287/289/291/293/295 = vport 0/1/2/3/4 → LAN1=289、LAN2=291、LAN3=293、port4=295 定案**；`QEGPHY_CNTRL=0x1080`（EXT_PWR_DOWN=0 四口已上电、PLL_LOCK=1）；MDIO addr1..4 全 id `0xae025381`（addr2 link up，addr1/3/4 link down）；BBH_RX0..3 `ENABLE=3 SBPMCFG=0xf`、DISPVIQ `0x4/0x101/0x202/0x303`；XLMAC port2/3 `CTRL=0x5003 MODE=0x20 TX_CTRL=0xc813 RX_MAX=0x5ee SA=0`（CFE 已使能，仅缺 SA）；DQM q162/q163 `CFGB=0x80000000 SZ=0x400003`、QM g0 `QCFG=0x00ff00a0`、DSTM schedq[2]/[3] enable。board-log §36 / rx-results §6.15。收尾 HA off。
- **m9w27（多口参数化 MP-B1，commit `2fd7d56e` 已 push origin/master）**：`lan_ports`（默认 0x2，bit1/2/3=LAN1/2/3）/`tx_lport`（默认 1）模块参数 + 端口表；`stage3_lports()` 对 LAN1 保持原逻辑、LAN2/3 只清本口 MAB GMII reset 并跑同序列 XLMAC init（SA `…7d:3d`/`…7d:3e`、RX_MAX 1522）；PHY2/3/4 轮询；`hw_tx_port()` 按口选 BBH_TX 实例与 first_level_q；RX desc `vp=(b[8]>>1)&0x1f`/`lan=b[8]>>7` 解码 + RXVP 计数；debugfs `mp_tx <lport> <count>` 内部 TX 测试。镜像 `k618m9w27.elf`（md5 `7e1b1fc0a36c390e4484aa804de6b495`）+ 默认 `k618m9w27.dtb`（=05c6fde6…）/多口 `k618m9w27_mp.dtb`（`2b2e515b…`，bootargs `lan_ports=0xe tx_lport=1`）。3 冷启：默认 1/1 好；mp 2/2 好；`mp_tx 2 8`/`mp_tx 3 8` 8/8 consumed、q162/q163 HEAD=TAIL 0→36、BBH_TX2/3 `SRAMPD=8 SRAMPKT=8 SRAMBYTE=480`、LENERR=0；LAN1 ping 全程 5/5 0% loss；RXVP vp=1/lan=1（12 帧）。board-log §37 / rx-results §6.16 / recon §5.2。HA off。

- **m9w28（MP-C1，commit `4efcc284` 已 push origin/master）**：`lan_ports` 默认改 `0xe`，按口注册 netdev（eth0=LAN1/eth1=LAN2/eth2=LAN3，MAC `20:78:52:c9:7d:3c/3d/3e`，`netdev_priv` 记 lport；`lan_ports=0x2` 保持单 eth0 旧行为）；TX 按 netdev lport 选 BBH_TX 实例与 `first_level_q=160+lport`（多口忽略 `tx_lport`）；RX 单 ring0 按 `vp` demux（1→eth0、2→eth1、3→eth2，未使能/越界 drop+`rxvp_drop`，RXVP 日志）；每口 phydev（PHY2/3/4）轮询 link→`netif_carrier_on/off`（初始 off，`net_open` 不再强制 carrier_on，debugfs `link` 命令 + 每口 link 行）；`board.d/02_network`（nokia,bgw320-505）：有 eth2 时 `lan "eth0 eth1 eth2"`（不设 wan），否则旧 lan/wan。镜像 `k618m9w28.elf`（md5 `201317840186fa24a77435a5e45d7bb6`）+ `k618m9w17b.dtb`（未重编）+ 回退 `k618m9w28_l1.dtb`（`7b4bf26d…`）。7 冷启（t1–t6 多口 + t7 回退）hostping 14/14 次 0% loss：3 netdev + MAC 正确、eth0 carrier=1 oper=up / eth1/eth2 carrier=0 oper=down、`br-lan: port 1(eth0)/2(eth1)/3(eth2)`（eth1/2 disabled）、br-lan `.77/24`+`.1/24`、RXVP 11–13 帧 `vp=1 lan=1 dev=eth0`（`rxvp_drop=0`）、`mp_tx 2 8`/`3 8` 均 8/8（`BBH_TX2/3 SRAMPD=8 SRAMPKT=8 SRAMBYTE=480`、LENERR=0）；回退轮单 eth0、`mp_tx 2 2` rc=-22。board-log §38 / rx-results §6.17。**插曲**：首版误改 `99-default_network`（被 bcmbca `02_network` 短路）→ br-lan 仅 eth0（日志 `board-m9w28pre-t*.log`），改到 `02_network` 后修复。物理 LAN2/3（PHY3/4 link + vp=2/3 实收）留待改线后 m9mp-b2（**已由 m9w28c/m9w29 与 m9w30 完成，见 §0.1**）。HA off。

- **m9w29（MP-B2a，物理改线到外壳 LAN3=lport2）**：首轮（`k618m9w28.elf`）发现桥 MAC（eth0 `…3c`）≠ eth1 MAC（`…3d`）→ `eth_type_trans(skb, eth1)` 置 `PACKET_OTHERHOST`，旧 `rx_consume` 丢包导致 ping 0% loss；修复（一律 `netif_rx`）后 `k618m9w28c.elf`（md5 `c1576f23113b6a321cf9339d0a2abf97`）。6 多口冷启 **4/6 PASS**（t1/t4/t5/t6：base 5/5、长 ping 30/30、final 5/5 0% loss；tcpdump 双向 ARP/ICMP；RXVP `vp=2 dev=eth1`；`mp_tx 2 1` q162 110528→110532）+ 1 回退（`lan_ports=0x2`，1 netdev eth0，lport2/3 enabled=0，RXVP drop 计数）。t2/t3 FAIL：q162 DQM 卡滞（push−pop 递增、积压 33 tokens；q161/ka 正常、core0 PC=0x115 idle）与 m9w10 Type B 同族。物理映射：**外壳 LAN3=lport2 已验证**（LAN2=lport3 已由 m9w30 验证，见 §0.1）。HA off；OTHERHOST 修复随后由 lead 提交为 `587f1bc0` 并 push（最终 HEAD）。

- **m9w30（MP-B2b，物理改线到外壳 LAN2=lport3，无代码改动）**：基线 `587f1bc0`；`k618m9w28c.elf`（`c1576f23…`）+ `k618m9w17b.dtb`（`05c6fde6…`）冷启 2 次均好（取得 2 个好 boot 后停止）：PHY4 `link=1/1000full`、`eth2 carrier=1`、eth0/eth1 carrier=0、`br-lan: port 3(eth2) forwarding`、`RXVP 16 条 b8=86 vp=3 dev=eth2`、`mp_tx 3 1` q163 `110528→110532`、base 5/5 + 长 ping 30/30 + final 5/5 全 0% loss、动态 ARP 通、tcpdump 双向；q162 保持 0。结论：**外壳 LAN2 = lport3** 验证通过（三口物理映射完成）；HA off；未写 eMMC。

## 0.1 M9-E 多口收尾（LAN1/2/3，m9w26–m9w30）

### 0.1.1 丝印 ↔ 物理口 ↔ lport（实测定案）

外壳丝印位置为反序（从下往上）：**LAN1(5G) / LAN2 / LAN3 / LAN4**；WAN 口在顶部（PON/SFP 光口）。

| 外壳丝印 | LPORT port | netdev | MAC | PHY addr | BBH_TX / BBH_RX | first_level_q | RX flow | desc vp (b8) | 物理验证 |
|---|---|---|---|---|---|---|---|---|---|
| **LAN4** | 1（XLMAC0_1_2P5G） | eth0 | 20:78:52:c9:7d:**3c** | 2 | 1（`0x82d04000` / `0x82d06000`） | 161 | **289** | 1（`0x82`） | ✅ m9w28（14/14 ping） |
| **LAN3** | 2（XLMAC0_2_1G） | eth1 | 20:78:52:c9:7d:**3d** | 3 | 2（`0x82d08000` / `0x82d0a000`） | 162 | **291** | 2（`0x84`） | ✅ m9w29（4/6） |
| **LAN2** | 3（XLMAC0_3_1G） | eth2 | 20:78:52:c9:7d:**3e** | 4 | 3（`0x82d0c000` / `0x82d0e000`） | 163 | **293** | 3（`0x86`） | ✅ m9w30（2/2） |
| LAN1(5G) | 4（XLMAC1_0_RGMII，2.5G BCM54991L XFI） | — | — | 0x1e | 4（`0x82d10000`） | 160（B0 swap） | **295** | 4（预期） | ❌ 未验 |
| WAN（顶部） | 8（PON） | — | — | — | PON `0x80170000` | — | — | — | ❌ 未做 |
| （port0，管理候选） | 0（XLMAC0_0_10G） | — | — | 1 | 0（`0x82d00000`） | 164（B0 swap） | **287** | 0 | 未动 |

> 命名坑：驱动/文档中的“lport1/2/3”= LPORT port 1/2/3 = 外壳 LAN4/LAN3/LAN2；**不要按“LAN1=port1”理解**。

### 0.1.2 flow 口径（m9w26 实测定案；早期“LAN1=flow 295”已作废）

- **公式**：`RX_FLOW[n]` 位于 **core1 MEM 基址 `0x82220000` + 2*n**（每项 2 字节 BE）；`n = 256 + BB_ID_RX`，`BB_ID_RX`：port1/2/3 = 33/35/37 → **289/291/293**，port0 = 31 → **287**，port4 = 39 → **295**。
- **实测**（m9w26 A5，`m1 = 0x82220000`）：`m1+0x23e`(287)=`0x0000`(vport0)、`m1+0x242`(289)=`0x0800`(vport1)、`m1+0x246`(291)=`0x1000`(vport2)、`m1+0x24a`(293)=`0x1800`(vport3)、`m1+0x24e`(295)=`0x2000`(vport4) → **287/289/291/293/295 = vport 0/1/2/3/4**。
- **映射**：外壳 LAN4=lport1→flow **289**/vport1；LAN3=lport2→**291**/vport2；LAN2=lport3→**293**/vport3；port4→**295**/vport4。
- **desc vp 编码**（m9w27/29/30 实测）：`vp=(b[8]>>1)&0x1f`、`lan=b[8]>>7`；`b[8] = 0x80 | (vp<<1)` → vp1=`0x82`、vp2=`0x84`、vp3=`0x86`。`flow` 字段仍解出 0（未做，仅计数）。
- 驱动**没有写 flow 表**：CFE 已把 289/291/293 配成 vport 1/2/3、`VPORT_TO_CPU_OBJ[0..39]=0`，三口共用 ring0。

### 0.1.3 软件结构（M9-E，HEAD `587f1bc0`）

- 参数：`lan_ports`（默认 `0xe`，bit1/2/3 = lport1/2/3）/ `tx_lport`（仅单口回退用）；`lan_ports=0x2` 保持单 eth0 旧行为。
- netdev：每使能口注册 `eth0/eth1/eth2`（`netdev_priv` 记 lport；MAC `20:78:52:c9:7d:3c/3d/3e`），eth0 为主 netdev。
- TX：共享 CFE 旧 CPU_TX ring（core2 MEM+0x1380，8 slot，`slot=(tx_next_slot+attempt)&7`），`hw_tx_port(priv, …, lport)` 按 netdev 的 lport 选 BBH_TX 实例与 `first_level_q=160+lport`（多口忽略 `tx_lport`）；`tx_lock` 串行化；DQM 等空（pre-wait，4000×5 µs）+ pop 确认（post-wait，20 ms）；描述符 VALID-last。
- RX：单 ring0（core1 MEM+0x3000，1024 desc）+ feed（+0x0ce0，512 desc）；`rx_consume` 按 `vp` 投递 `skb->dev`（1→eth0、2→eth1、3→eth2；未使能/越界 drop+`rxvp_drop`）；**一律 `netif_rx`**（不丢 `PACKET_OTHERHOST`，修复 `587f1bc0`）；保留 RXVP 日志/计数。
- link/carrier：`link_work` 轮询每个使能口 PHY（addr 2/3/4），变化时 `netif_carrier_on/off`，初始 carrier off；`net_open` 不再无条件 carrier_on；debugfs `link` 打印每口。
- 板级网络：`package/base-files/files/etc/board.d/02_network`（`nokia,bgw320-505`）有 `/sys/class/net/eth2` 时 `ucidef_set_interface_lan "eth0 eth1 eth2"`（不设 wan），否则旧 `lan eth0 / wan eth1`；`99-bgw320-lan-ip` 仍给 br-lan 加 `.77/24` + `.1/24`。br-lan = `eth0 eth1 eth2`，开机即通（无需手工 `ip addr`）。
- debugfs（`/sys/kernel/debug/bcm6858_rx_state`）：只读 `cat` 出 RX/TX 计数与前缀状态；可写命令 `mp_tx <lport> <count>`（内部 TX 测试）、`link`、`stats`/`wdump`/`mpa`、`qw/dw/bw/mw/rw`（需 4 参数）等诊断命令。

### 0.1.4 物理验证结果（线缆只插一个口；宿主 192.168.1.100/24 ↔ 板 192.168.1.77/24）

| 线插外壳 | 轮次 / 镜像 | 冷启结果 | host ping | 关键证据 |
|---|---|---|---|---|
| **LAN4**（lport1=eth0） | m9w28/m9w28b（6 多口 + 1 回退 `lan_ports=0x2`）+ **m9w32 回归 6/6**（同镜像） | **13/13 好（0 停摆）** | **14/14 次 5/5 0% loss**（base + 事后）+ m9w32 6 轮 base 5/5/长 ping 30/30/final 5/5 全 0% loss | eth0 carrier=1/up，eth1/2 carrier=0/down；`br-lan: port 1(eth0)/2(eth1)/3(eth2)`；RXVP vp=1→eth0（drop=0）；`mp_tx 2 8`/`3 8` 8/8（BBH_TX2/3 `SRAMPD=8 SRAMPKT=8 SRAMBYTE=480`）；回退轮单 eth0、`mp_tx 2 2` rc=-22 |
| **LAN3**（lport2=eth1） | m9w28c（6 多口 + 1 回退） | **4/6**（t1/t4/t5/t6 好；t2/t3 遇 q162 DQM 卡滞） | 好 boot：base 5/5、长 ping 30/30、动态 ARP、final 5/5 0% loss | PHY3 link=1 1000/full；eth1 carrier=1（eth0/2 carrier=0）；`br-lan: port 2(eth1) forwarding`；RXVP vp=2→eth1；`mp_tx 2 1` q162 `110528→110532`；tcpdump 双向 ARP/ICMP（板 ARP request `who-has .100 tell .77` → 宿主 reply → ICMP reply 98 B）；回退轮 lport2/3 enabled=0、RXVP drop 计数 |
| **LAN2**（lport3=eth2） | m9w30（2/2，取得 2 连续好 boot 后停止） | **2/2 好** | base 5/5、长 ping 30/30、动态 ARP 3/3、final 5/5，均 0% loss | PHY4 link=1 aneg-done 1000/full（`bmsr=0x79ed stat1000=0x7800`）；eth2 carrier=1 oper=unknown（桥口）；`br-lan: port 3(eth2) forwarding`；RXVP 16 条 `b8=0x86` vp=3→eth2；`mp_tx 3 1` q163 `110528→110532`、PDFPTR `0→0x101`、BBH_TX3 delta 行；q162 保持 0 |

- 回退 `lan_ports=0x2`（`k618m9w28_l1.dtb`，md5 `7b4bf26df8279e9e6b16b3a7c71bee22`）：只注册 eth0、br-lan 仅 eth0、lport2/3 `enabled=0`、`mp_tx 2 <n>` 返回 rc=-22（m9w28 t7 与 m9w28c 回退轮均验证）。
- 镜像/提交：`k618m9w28c.elf`（md5 `c1576f23113b6a321cf9339d0a2abf97`，kernel `7ee97f117d790a7e3233430e3ac76cac`）+ `k618m9w17b.dtb`（`05c6fde6da7b3b1d6911c3e57f296b08`）；源码 = **HEAD `587f1bc0`**（`bcm6858: deliver all RX frames to the stack so the bridge sees non-primary-port unicast`，已 push origin/master）。

### 0.1.5 遗留与下一步建议

1. **q162/q163 TX 间歇 DQM 停摆（未解，最重要遗留）**：仅 LAN3/lport2 线位 2/6 冷启遇到（m9w28c t2/t3；m9w30 2/2 未复现；LAN1 14/14 未遇；m9w32 LAN1 回归 6/6 未遇）。现象：RX 正常、TX ring 描述符被消费（consumed=1）、DQM push 增长，但 **q162 的 DQM `NUM_POPPED` 停住**（token 积压 ~33、`HEAD/TAIL` 失衡），q161/ka 与 BBH_TX1 正常、core0 `PC=0x115` idle、core2 存活；与 m9w10 Type B（q161 停摆）同族；同 ELF/DTB/线位好/坏 boot 都出现、trace 与 `mp_tx` 内部 TX 正常，非 PHY/线缆原因。详见 `M9-tx-stall-typeb-research.md`、board-log §39、recon §5.3。**m9w33a/m9w33b 追加（2026-12-29 23:50）**：只读诊断命令 `txdiag`/`txmon`（未提交）在 LAN3 线位 8 冷启 7 好 / 1 坏（t1）：t1 250 ms 轨迹显示 27.05 s 起 q162 `PDFIFO_PTR` 冻结 `0x0901`（WR=1 RD=9）、DQM HEAD 冻结 110372 而 TAIL 增长（pend 52@43 s、132@70.6 s）、q162 NE/PR=0x4、BBH_TX2 停摆前 10 PD/820 B（好 boot 1484）停摆后 1 PD/0 B、`ser`（驱动预等待超时）0→132→392，core0 idle / core2 存活 / q161 正常 → 停摆点在 DQM→QM pop / QM→BBH_TX2 PD FIFO 侧。详见 board-log §42、rx-results §6.21、recon §5.6。**下一步**：按 TXW2 方向分析（队列/CM 管线状态、core0 DS_TM idle 状态），或降低 open 早期突发/串行化 TX 以压低触发概率；停摆现场保留并 `txdiag 2` 补拍。
2. **LAN1 回归（m9mp-b2 收尾）——已完成（m9w32，2026-12-29 22:52）**：线回外壳 LAN4，同一镜像 `k618m9w28c.elf`+`k618m9w17b.dtb` **6/6 冷启全好、0 停摆**；每轮 PHY2 1000/full、eth0 carrier=1/up（eth1/2 carrier=0）、br-lan 三口、base 5/5 + 长 ping 30/30 + final 5/5 0% loss、动态 ARP 3/3 + neigh REACHABLE、RXVP 16 条 `b8=0x82` vp=1→eth0（drop=0）、`mp_tx 2 8`/`3 8` 8/8；OTHERHOST 修复无回归。_m9w32 runner 的 `brif` 字符串判据因串口交错误报 False，日志复核通过（见 board-log §41）。_ 详见 board-log §41、rx-results §6.20、recon §5.5。
3. **未验口/速率**：LAN1(5G)=port4（2.5G BCM54991L XFI，`lport+0x2000`、flow 295、q160）未做；WAN/PON、SFP 未做；10/100M 未验（`XLMAC MODE` speed 硬编码 1000M，缺 `mac_speed_from_phy`）。
4. **中断/NAPI 未做**（纯 3 ms poll；HZ=100 下 RX ~3.5 kpps 上限，m9w25 续排后短帧 ~6 kpps 上限；UBUS ISR/ITR=0 因 stock fw1 无 coalescing 线程）。
5. **多口并发/压测未做**（三口同时流量、`rx_hold` 共用深度、共享 TX ring 并发、`tx_lock` 延迟、per-port 统计、TCP/UDP/DHCP/IPv6/802.1Q）；DTS 未加 `ports port@2/3`、`phy@3/4`（驱动用 `mdiobus_get_phy`，未改 DTS）。
6. **M8 剩余项**：见 §5 P1-9（与 M9 并行，不动 M8 树/镜像）。
7. **m9w33 诊断准备——已完成（m9w33a，2026-12-29 23:20；未 commit）**：① `m9w27 TBL` 读 q162/q163 schedq 改为 `0x1800+(q-160)*8`（已验 sched_idx=1/2/3）；② `btxrst`/m9w27 的 BBH_TX 计数按 lport 选实例 1/2/3（`0x82d04000`/`0x82d08000`/`0x82d0c000`，已验）；③ `mp_tx`/`m9z4` 同类已修；④ 新增只读 `txdiag [lport]`、`txmon <secs> <ms>`（环 128×384 B，250 ms 级，不持 tx_lock）、`txmonlog <n>`；m9w33b 已用其实测（见上条）。历史：③ `mp_tx`/`m9z4` 同类；④ 新增 `treg` 式诊断命令（12–20s、30–40s 窗口抓 0x1808、q162 schedq、BBH_TX2/BTx、逐帧 q162 DQM HEAD/PDFIFO_PTR）；⑤ txb 建议的单变量试验（QM SW 复位 bit12 + q162 flush + DQM CFGB[q162] 关/开、pdfifo 相位）留到诊断轮再议（`M9-tx-stall-typeb-research.md` §9）。

## 0.2 Type B（TX 偶发停摆）现状与兜底（2026-12-30，m9w37 后）

**结论：Type B 根因未解；`tx_lock` 自旋死锁已修（commit `b42e0a67`）；单次停摆无软件恢复手段，兜底=整机复位/看门狗。**

### 现象
- 坏 boot：多口/LAN3 线位累计约 30 次冷启 9 坏（≈1/3，如 m9w28c 4/6、m9w33b 7/8、m9w34 2/4、m9w37 4/6 好、m9w37b 1/1 坏）；默认 `lan_ports=0x2` 仅 LAN1 历史 ~2%（14/14+6/6 未遇）。现象：首个 ping 起 q162（LAN3/lport2）TX 停摆（q163、LAN3 同构）；RX/ARP 收包正常，TX ring 描述符被消费（`consumed=1`）、DQM push 增长，但 DQM→BBH_TX2 的 PDFIFO 传递停滞（等价 m9z 时代 q161 现象）。
- 坏态判读特征（m9w33b/m9w33b2/m9w34/m9w37/m9w37b 只读采样）：
  - QM `PDFIFO_PTR` **`WR−RD ≡ 8 (mod 16)`**（0x901 = WR1/RD9；0x800 = WR0/RD8），好 boot `WR==RD`。
  - DQM `HEAD_PTR` 冻结在 `0x1af24`/`110372`、`TAIL_PTR` 持续增长（TV 12→36、pend 40→136）、NE/PR=4。
  - **BBH_TX2 先取后停**：坏态 `SRAMPD=11 (SRAMBYTE 820/772)`、`14 (1124)` 非零，之后清读再读=0（完全停取），并非“零消费”。
  - `BBH_TX_QUEUE_TABLE` 0x2c04/0x2c08 递增；**`BBH_TX_EGRESS_COUNTER` 0x1d50 恒 0xee（m9w37b 0xf1）**，`0x1d48` 递增；`0x2a28=0`；`TXRSTCMD=0x0`；0 字节 PD（`SRAMBYTE=0`）仅在 m9w36 诱导态出现，自然坏 boot 无。
  - `q161-old ser` 超时递增；c0 `WK=0 PC=0x388 PROF=0x16000`；`schedq[1]=0x01010130`（好/坏均出现）；q160/q163 空。
  - **XLMAC port2 寄存器、`XLIF_TX_IF[2] @0x82d2b440=0`、`BTX2[0x740..0x75c]`（0,0,deadbeef,deadbeef,0,0x7001,0,0x107c16）好/坏一致**。
- 恢复实验全部失败（m9w35/m9w36 诱导态 + 坏现场）：`btxrst`/`btxrstw` 写/清 TXRSTCMD（0x7fff→0）、完整静态重写（全部 old==new，写 0xb0 也不变）、`wake 0 6`、静态重写+`mp_tx`。**不要写 0x1d50/0x2c08**（0x1d50 是 BBH_TX2→runner 读指针，清零会让 thread6 静止）。
- 唯一整块复位路径 = BPCM `SR_CONTROL` 清/置低 8 位全 XRDP 后重新 `data_path_init`+重载 runner fw；M9 驱动无此路径（会丢 CFE 数据面），host 无路。**坏 boot 兜底=整机复位/看门狗**。
- 死锁已修：`b42e0a67`（`tx_lock`→`spin_lock_bh`、锁内轮询 ≤2ms、`ka_work_fn`/`mp_tx` 锁外可 sleep 重试、`net_xmit` 单次）；m9w37 6 冷启 4 好 2 坏 0 RCU stall，诱导停摆现场多轮 ping/mp_tx/wake 不再卡死。
- 策略：默认 `lan_ports=0x2` 仅 LAN1；LAN2/3 需显式 `lan_ports=0xe`（DTB/bootargs）并标注**偶发停摆（约 1/3 冷启需整机复位）**。
- 已定性（txb §18，`M9-tx-stall-typeb-research.md` L1306–1338，2026-12-30）：**非 credit/watermark**——fw0 gate=`ingress−egress` 仅 1~3（<8 门开）、PD FIFO 8 格仅占 1~3、drop/err 全 0、SRAMPD 11/11/14 不固定 → **BBH_TX2 取 PD/发送状态机停住**（上游 runner/QM 仍活：wake 后 ingress+2、PDFIFO 满/DQM 冻结=背压）；`0x1d40` 表是各实例 PD egress 计数（8-bit），`0x1d48`/`0x1d50` 独立计数差无意义；**无可写 re-arm**（BBH_TX 全静态配置，TXRSTCMD 已试无效）；全 SR 块复位+重走 `data_path_init` 原理可行（M8 probe 验证）但需引入 vendor 初始化+GPL、gen-src 新布局与 CFE 旧布局不兼容、会连带打死 RX → **数周级高风险，不做；保持整机复位兜底**。
- 交叉引用：`M9-stage3-board-log.md` §47–§51、`M9-stage3b-rx-results.md` §6.25–§6.27、`m9-multiport-recon.md` 末行。

## 1. 一句话结论

**crysister ImmortalWrt 6.18 在 BGW320-505 上完成了：构建 → CFE 内存启动 → `bcm6858_xrdp` 驱动 probe → LPORT MDIO/PHY link（1000/full）→ BBH_TX1 / LPORT / XLMAC1 LAN1 实发 → RX ring0 / netdev → 宿主 `ping 192.168.1.77` 5/5（0% loss，m9z）。**

- **已验证最佳路径（后续沿用）**：CFE 内存启动 + 保留 CFE 已初始化的 stock 数据面（core0/image0 DS_TM、core1/image1 CPU_RX/COPY、core2/image2 CPU_TX，`stage3=3`），驱动只做 LPORT/MDIO/PHY、FPM 池迁移、XLMAC1、消费者式 RX（ring0/feed 回收）、复用 CFE 旧 CPU_TX ring 做 TX、netdev/3 ms poll。
- **探索中未采用路径**：① q257/QM CPU_TX_EGRESS doorbell + QM group4/g5（DONE=1 但 BBH_TX 无包，见 §4）；② core0 自研 hb 微码 / `dma_wr` 注入用于数据面（仅 Stage2 调试与 `dma_rd` 验证使用；最终 m9z 的 core0 仍为 CFE stock image0）；③ 重配 stock RX 的 QM group/flow/ring/feed（实测 CFE 已配好，驱动只消费）；④ M8 vendor 4.1 的 xrdp_m3/rdpa-core 路径（保持独立不动）。
- **边界**：LAN1/2/3 三口 ARP/ICMP（含长 ping 30 包、动态 ARP）已物理验证（见 §0.1）；大帧压测仅 LAN1 做过（1472 B 1000 pps 0 丢）；TX 14..2047 B / RX ≤1728 B；纯轮询无中断；默认 IP 已固化 `192.168.1.77/24`、`stage3=3` 已提交；**LAN1(5G)=port4（2.5G BCM54991L XFI）、WAN/PON、WiFi、10/100M 未做**。

## 2. 最终验证状态与镜像/日志锚点

### 2.1 验收镜像（m9z，2026-12-29 00:59）

| 产物 | 路径 | 标识 |
|---|---|---|
| 内核 ELF | `work/m9-build/k618m9z.elf`（28,004,360 B） | md5 `af2426b025e7b14e19d23a5ed07973fe` |
| DTB | `work/m9-build/k618m9z.dtb`（8,299 B） | md5 `05c6fde6da7b3b1d6911c3e57f296b08`；`/chosen/bootargs` 含 `bcm6858_xrdp.stage3=3` |
| 构建日志 | `work/m9-build/build-m9z.log` | rc=0 |
| 完整串口日志 | `port/owrt-test/logs/board-m9z-full-serial.log`（3,908,474 B） | 验收主证据（`p125_boot.py` 截断版为 `board-m9z.log`，只到 ~145 s） |
| 宿主抓包 | `port/owrt-test/logs/m9z-router-eth1-cap.log`（2,183 B） | ARP/ICMP 抓包 |

**验收实测（m9z）**：

**最终交付镜像（m9w24，2026-12-29 17:17，源码=纯 HEAD `d9559e98`）**：`work/m9-build/k618m9w24.elf`（28,004,360 B，md5 `30f25876cb28a397238c9c3194afa34c`）+ `work/m9-build/k618m9w17b.dtb`（8,299 B，md5 `05c6fde6da7b3b1d6911c3e57f296b08`）；12/12 冷启好（0 WEDGE、ping 5/5 全过）。m9w24 的 DTB 未变（复用 m9w17b）。

**最新镜像（m9w27，2026-12-29 20:09，源码=HEAD `2fd7d56e`）**：`work/m9-build/k618m9w27.elf`（md5 `7e1b1fc0a36c390e4484aa804de6b495`）+ `k618m9w17b.dtb`（= `k618m9w27.dtb`，`05c6fde6…`）；多口变体 `k618m9w27_mp.dtb`（`2b2e515b…`，bootargs `lan_ports=0xe tx_lport=1`）。3 冷启（默认 1/1 + mp 2/2）好；LAN2/3 内部 TX 8/8、LAN1 无回归。

**最新镜像（m9w28，2026-12-29 21:05，源码=HEAD `4efcc284`）**：`work/m9-build/k618m9w28.elf`（md5 `201317840186fa24a77435a5e45d7bb6`，28004360 B；= `k618m9w28b.elf`，kernel `8eb65dbacf58d5224aa7f65b3f4c025a`）+ `k618m9w17b.dtb`（`05c6fde6…`）；回退变体 `k618m9w28_l1.dtb`（`7b4bf26df8279e9e6b16b3a7c71bee22`，bootargs `lan_ports=0x2`）。7 冷启（t1–t6 多口 + t7 回退）全部 hostping 5/5 0% loss：3 netdev（eth0/1/2 MAC `…7d:3c/3d/3e`，PHY2 link=1 carrier=1 / PHY3/4 link=0 carrier=0）、br-lan 三口成员、RXVP vp=1→eth0（drop=0）、`mp_tx 2 8`/`3 8` 8/8；回退轮单 eth0 + `mp_tx 2 2` rc=-22。
**最终交付镜像（M9-E 多口收尾，2026-12-29 22:24；m9w29c / m9w28c / m9w30 用同一镜像）**：`work/m9-build/k618m9w28c.elf`（md5 `c1576f23113b6a321cf9339d0a2abf97`，28004360 B；kernel `7ee97f117d790a7e3233430e3ac76cac`）+ `k618m9w17b.dtb`（`05c6fde6…`）；**源码=HEAD `587f1bc0`**（= `4efcc284` + OTHERHOST 修复，已 push origin/master）；回退 DTB `k618m9w28_l1.dtb`；三口物理验证：LAN1（外壳 LAN4）14/14 + m9w32 回归 6/6、LAN3（外壳 LAN3=lport2）4/6、LAN2（外壳 LAN2=lport3）2/2（见 §0.1）；m9w32 日志 `board-m9w32-t{1..6}.log`、`/tmp/serial_m9w32.log`；日志 `port/owrt-test/logs/board-m9w28c-*.log`、`board-m9w28c-t1.log.l1`、`board-m9w30-t{1,2}.log`、`/tmp/serial_m9w28c.log`、`/tmp/serial_m9w30.log`。

- 宿主/路由器侧 `ping -c5 -W2 -I eth1 192.168.1.77`：**5 transmitted, 5 received, 0% loss**（RTT 16.4–77.7 ms）；`ping -c 20 -s 100`：**20/20, 0% loss**（9.9–24.9 ms）。
- `ip neigh` 学到 `192.168.1.77 lladdr 20:78:52:c9:7d:3c REACHABLE`；抓包见 ARP Reply + 5× ICMP Echo Request/Reply。
- 板侧 dmesg：`RX[3] ARP (ridx=741)`、`RX[4..8] ICMP 98B (ridx=742..746)`、`RX[9] ARP (ridx=747)`；`m9y netdev registered: eth0 mac=20:78:52:c9:7d:3c`，netifd 将 `eth0` 自动加入 `br-lan`。
- debugfs `bcm6858_rx_state`（228 s ondemand）：`M9Y netdev=eth0 rx_pkts=31 rx_bytes=3690 tx_pkts=46 tx_bytes=5908 tx_drop=4 rx_drop=0 rx_drained=33 polls=10446 events=31 errs=0`；`ring0 w=r=770`、`feed w=257 r=258`、`valid=511`；UBUS ISR/ISM/IER/ITR 全 0（无中断，3 ms poll）。`tx_drop=4` 为 >512 B 帧（DHCP 等）。
- 测后已执行 `python3 /home/enthlinn/bgw-cfe/work/immortalwrt-port/hap.py off` 并确认板离线；全程内存启动未写 eMMC。

**m9z3 源码默认可复现复验（2026-12-29 01:48）**：把 DTS `bootargs` 的 `stage3=1` 改为 `stage3=3` 后重构建，DTB md5 仍为 `05c6fde6da7b3b1d6911c3e57f296b08`（与 m9z 字节一致）；同 ELF 上板：`ping -c5` 5/5、`ping -c20` 20/20、0% loss；清邻居后抓包见 ARP Request → 板 ARP Reply（60 B，`20:78:52:c9:7d:3c`）→ ICMP 双向；`DQM push=82245 pop=82245`、`rx_pkts=47 tx_pkts=59 tx_drop=4`。日志 `port/owrt-test/logs/board-m9z3*.log`，详见 `M9-stage3b-rx-results.md` §5 与 `M9-stage3-board-log.md` §13–§14。**但该轮也暴露 TX 偶发 boot 态停摆，见 §5 P0-0。**

### 2.2 当前代码树与 git 状态（2026-12-29 22:25 实测；01:07 快照保留）

- 树：`work/m9-build/owrt-crysister`（branch `master`，origin=`https://github.com/Enthlinn/bcm685xx-immortalwrt`，upstream=`https://github.com/crysister/bcm685xx-immortalwrt`）。
- **HEAD `e0fa53b9`（2026-12-29 07:30，FlowerKnows-coder）**，本地 6 个 commit（均已推送 origin/master）：
  - `23f72974` `bcm6858: add XRDP/RNR/BBH driver for BGW320-505`（`bcm6858_xrdp_main.c` 4203 行 + `bcm6858_rnr_hb_fw.h`/`bcm6858_rnr_probe_fw.h` + Makefile）
  - `df1e6ade` `bcm6858: add Nokia BGW320-505 device tree, image and network support`（DTS、image/Makefile、02_network）
  - `065c5d51` `arm64: don't issue HVC on boot`（301 补丁）
  - `17251f96` `bcm6858: add minimal BGW320-505 build config`
  - `450283ae` `bcm6858: default XRDP stage3=3 so LAN1 netdev ping works out of the box`（DTS `bootargs` `stage3=1`→`stage3=3`；m9z3 复验）
  - `e0fa53b9` `bcm6858: fix BPCM quad0 boot race and TX buffering; add TX wedge diagnostics`（m9z4–m9w10：Type A 修复、TX 缓冲改 8×2048 DDR、VALID-last、debugfs 诊断/watchdog）
  - 9 个 commit **已存在于 origin/master**（`git ls-remote origin refs/heads/master` = `d9559e98`）；工作树干净（m9w18/m9w19 的 warmup/pacing 实验代码已回退、未合入）。新增：`b032bfe9`（debugfs Type B 诊断/恢复实验）、`1de76e5d`（默认 `192.168.1.77/24`）、`d9559e98`（大帧 14..2047 TX / ≤1728 RX）、`e7a8eb05`（m9w25 RX poll 续排 + rx_hold 512，已推 origin/master）。
  - **最终 HEAD `587f1bc0`**（2026-12-29 22:0x，`bcm6858: deliver all RX frames to the stack so the bridge sees non-primary-port unicast`，m9w28c 的 OTHERHOST 修复；已 push origin/master）；提交链：`2fd7d56e`（m9w27 多口参数化）→ `4efcc284`（m9w28 多 netdev + RX vp demux + 每口 PHY carrier + br-lan 三口）→ `587f1bc0`（m9w28c OTHERHOST）；工作树干净；最终交付镜像 `k618m9w28c.elf`（见 §2.1）。
- 驱动路径：`work/m9-build/owrt-crysister/target/linux/bcmbca/files-6.18/drivers/net/ethernet/broadcom/bcm6856_xrdp/bcm6858_xrdp_main.c`（Makefile 同目录，模块名沿用 `bcm6856_xrdp`）。

### 2.3 构建/上板固定命令

```bash
# 1) 构建（约 3–8 min 增量；首次 ~40 min；不要 make -n、不要并发构建）
cd /home/enthlinn/BGW320/work/m9-build/owrt-crysister
FAKEROOTDONTTRYCHOWN=1 make -j24 V=s > ../build-m9z.log 2>&1
# 产物:
BIN=bin/targets/bcmbca/generic/immortalwrt-bcmbca-generic-nokia_bgw320_505-initramfs-kernel.bin

# 2) 包装 CFE ELF（入口 0x10000000；DTB 用本树编出的 DTB，重命名 k618<TAG>.dtb）
cd /home/enthlinn/BGW320
python3 port/owrt-test/mkelf.py \
  work/m9-build/owrt-crysister/$BIN work/m9-build/k618m9z.elf 10000000
# 将 k618m9z.elf 与 k618m9z.dtb 放到 /mnt/c/tftproot/ 和 root@192.168.6.2:/tmp/tftp/

# 3) 上板（p125_boot 自带 HA 冷启、CFE set_port 1 / ldt / r；串口 relay）
cd port/owrt-test && TAG=m9z DTB=k618m9z.dtb ELF=k618m9z.elf \
  python3 -u p125_boot.py > /tmp/m9z_boot.out 2>&1

# 4) 收尾断电
python3 /home/enthlinn/bgw-cfe/work/immortalwrt-port/hap.py off
```

## 3. 6858 与 6856/crysister 的硬件/驱动差异（已核实项）

crysister 的 `bcm6856_xrdp`/`bcm6856-rnr-offload` 全部硬编码 6856 地址、中断与固件入口，**不能直接用在 6858**；下表为 M9 实测/核对后的差异。

| 项目 | BGW320-505 / BCM96858（6858） | 6856 / crysister 参考 | 说明 |
|---|---|---|---|
| LPORT 窗口 | `0x80138000` 长 `0x6000`；XLMAC 8×`0x400`（`0x80138000,8400,8800,8c00, a000..ac00`）；MIB 8×`0x400` @`0x80139000` | 6856 用 UNIMAC，无此 LPORT/EGPHY 布局 | 端口位 `LPORT_CNTRL(0x8013c000).GPORT_SEL_0..7`（1=SERDES，0=EGPHY） |
| LPORT_MDIO / CFG | **`0x8013d400`**（CMD `+0x00`、CFG `+0x04`；CFG 写 `0x120c0`/`0x120c1`，free_run=1、div=12）；不是 `0x8013c000` | `bcm6856_mdio5` 走 6856 MDIO 块 | Stage1 误把 MDIO 基址设为 `0x8013c000`（=LPORT_CTRL），写 CMD 清了端口 mux；m9d 恢复 CNTRL=0x210 |
| LPORT_CNTRL 偏移 | 从 lport 基址 `0x80138000` 起 **`+0x4000`**（=`0x8013c000`） | — | 旧笔记写 `+0x8000` 越界到 `0x80140000`（未映射），m9d 触发 level-3 translation fault |
| LPORT 中断/PHY | LPORT INTR `0x8013d500`；PHY EGPHY addr2 `phy_id=0xae025381`（LAN1）；link 1000/full、`link=1 aneg-done` | 6856 无 EGPHY | 现阶段 PHY 轮询，不注册 INTB |
| RNR 地址 | `MEM=0x82200000+q*0x100000+c*0x20000`、`INST=+0x10000`（size 0x8000）、`CNTXT=+0x18000`（size 0x800）、`REGS=0x82280000+q*0x100000+c*0x1000`、`QUAD=0x82288000+q*0x100000`；q=quad 0..3，c=core 0..3 | `MEM=0x82c00000`、`INST=0x82c10000`、`CNTXT=0x82c18000`、`REGS=0x82d00000`；8 核 | 驱动曾错把 RNR_REGS 偏移写 `0x228000`（读到 `0x82228000`），正确 `0x280000` |
| RNR CNTXT 布局 | 16 线程，**stride `0x80`**，每 4 word 第 4 word 为 hole；`R16` 在 `thread*0x80+0x28`（thread1 `+0xa8`），`+0x20` 是 R14；BE32 写 | 6856 stride `0x60` 无 hole，R16 在 `thread*0x60+0x20` | m9j 曾写 `+0x20`（实为 R14）；`PC_STS` 是 word 地址，`R16` 是 `bytePC<<16` |
| RNR 唤醒 | `GLOBAL_CTRL=0x01ffe701`（EN bit0）；**仅 EN=1 不取指**；需写 `CNTXT[thread].r16` + `RNR_REGS.CFG_CPU_WAKEUP(+0x04)=thread`；线程自旋后无 reset/abort，清 EN 不能抢占 | 6856 host-bridge 契约 | m9j 写 `WAKEUP=1` 成功；m9p 因 core0 thread1 自旋无法换固件（失败教训） |
| BPCM / PMB | 6.18 可直接 MMIO：`PMBM=0x80280000 + 0xc0 + bus*0x20`（CTRL+0/WR+4/RD+0xc）；dev：XRDP `0x10c`、XRDP_QM `0x10d`、RC_QUAD0..3 `0x10e..0x111`；zone bits：PWR_UP bit26/PWR_OFF 25/BLK_RESET 12/MEM_PWR_CTL 11/PWR_UP 10/PWR_DN 9/DPG_EN 8；`SR_CONTROL`=reg10 | 6856 驱动未做 6858 BPCM；vendor `pmc_xrdp.c` 是蓝本 | 实读 `XRDP caps=0xb03 sr=0xffffffff`、`XM_QM caps=0x8c70f60`、QUAD caps=0x201 |
| BPCM 复位协议 | RC_QUAD0..3 zone0 若 `reset_state=1`，需 `SR_CONTROL`：`sr&=~0xff→write；sr|=0xff→write` 并轮询；仍为 1 则不访问该 quad（ready mask） | vendor `pmc_xrdp_init()` 对 6 dev 无条件做 | `RNR_QUAD+0x570` 是 `POWERSAVE_CONFIG`（+0x574 status），**不是复位寄存器**；访问 reset_state=1 的 quad 会挂总线（m9m） |
| BBH_TX 实例 | `0x82d00000 + 0x4000*i`（i=0..7，8 组 per-core）；**LAN1 = 实例1 = `0x82d04000`**；BBH_RX `0x82d02000 + 0x4000*i` | 6856 单个 BBH 窗口 `0x82c00000`，host ring `+0x800/+0xc00`；BBH_TX `0x82d90000` | 6856 包无 6858 适配（grep `6858` 无命中） |
| BBH_TX PDBASE/PDSIZE | `PDBASE +0x400`、`PDSIZE +0x448`（**修正自旧值 +0x450**）；字段 `FIFOBASE0/1`、`FIFOSIZE0/1` 各 9 bit；语义为 **PD FIFO 槽位基址号 / 槽数-1**（不是 DDR 环地址）；LAN1 的 CFE 恢复值 `PDBASE=0x00090000`(base0=0,base1=9)、`PDSIZE=0x00080008`(size0=size1=8)；WAN 在 `+0x100/+0x150` | 6856 是 host ring + `TX_HDR/EGRESS/TX_SEQ` 语义 | BBROUTE(`+0x44`) 全驱动无写入，CFE 值 0（EN=0），保持 0 即可 |
| BBH_TX 数据路径 | 本次成功走 **SRAM PD ring**（`SRAMPD/SRAMPKT` 增长，`SRAMBYTE=0x3c`，`DDRPD/DDRPKT=0`）；8 实例 `DDRTMBASEL(+0x2c)=0x38000000`、`DDRTMBASEH(+0x34)=0` | M8 走 DDR PD（`DDRPKT` 增长，DDRTM 0x38000000） | 实例1 的 DDRTM 原为 `0x0f000000`，m9o 只迁了实例0，m9v 迁了全部 8 实例 |
| FPM 池 | 物理池 `0x0f000000`（512 B/buf，CFE 硬编码 `QM.FPM_BASE_ADDR=0x0f0000`）落在 Linux 可用 RAM（764 MB）；**必须迁移到 `0x38000000`**：`QM.FPM_BASE_ADDR(0x82100030)=0x380000`、`DQM.BUF_BASE(0x8218005c)=0x380000`（寄存器值均为 `addr>>8`）、`BBH_TX0..7 DDRTMBASEL/H`、RNR `CFG_DDR_CFG`；并写三核 `FPM_GLOBAL_CFG`（`core0 MEM+0x2af0`、`core1 +0x0d30`、`core2 +0x1670`，lo/hi BE + `asr8=2`，512 B） | 6856 驱动不迁移；0x38000000..0x3fffffff 已被 CFE DTB 保留（128 MiB，`dt_reserved_fpm_pool`） | `0x0f000000` 不在 `dt_reserved_*` 内（cfe_rdp 保留只到 0x04000000）；另有 `dt_reserved_rnr_tbls 0x37800000`、dhd0-2 `0x34e00000..0x377fffff` |
| QM / 队列 | `QM=0x82100000`、`DQM=0x82180000`（DQM block 0x8218004c）、UBUS_SLV `0x82d2a000`、DSPTCHR `0x82d20000`、SBPM `0x82d2c000`、SBPM buffer `0x82600000`/2 MiB、FPM `0x82a00000` | 宏名相同、数值巧合一致（6856 亦为 0x82100000/0x82a00000），但内部布局/固件不同 | 16 核 RNR；`QM.FPM_BASE_ADDR` 用 `addr>>8` |
| QM groups | **CFE stock 已配**：g3(q256 RX)：`RNRC=0x00010201 QCFG=0x01000100 PD=0x00000c00 UPD=0x00000b80`；g8(q268 RX copy)：`RNRC=0x00010e01 QCFG=0x010c010b PD=0x00000a00 UPD=0x00000bc0`；g0：`0x00010100/0x00ff00a0/0x00002a40`。**g4(q257 TX)/g5(q258) CFE 未配**（全 0，仅 upd 默认 `0x10000`） | M8/PON 方案中 g4=q257（core2/image2、bb=2、task0、pd_fifo `0x2480`、upd `0x23c0`）、g5=q258（task1、`0x24c0/0x2400`）；**CFE stock 布局下这组地址是 `0x1640/0x15c0`、`0x1680/0x1600`**（不同布局，勿照抄 PON 值） | m9v 用 `stage3_tbl=0` 保留 CFE 表与门组，未启用 `stage3_tbl=1` |
| RC_QUAD3 冷启动 | 偶发 zone0 OFF；m9n 起 `ready mask=0xf`，每轮实读 `reset_state=0`；m9v 中 QUAD2 `sr=0x08c70f59`，其余 `0xffffffff` | — | m9m 为无 ready mask 的挂死轮；m9n–m9z 连续多次冷启 4/4 quad 正常（toggle 恢复分支未真实触发，仅代码审阅） |
| UBUS_SLV / ITR / GIC | `UBUS_SLV=0x82d2a000`；`ISR +0x80`（写 1 清）、`ISM +0x84`、`IER +0x88`、`ITR +0x8c`（=`0x82d2a08c`，写即自清并把同位映射到 ISR）；硬件 GIC **SPI 160+ring**；DTS cell 写 **`GIC_SPI 128`**（=160-32，`platform_get_irq=15`，m9l 实测 `irq_count=1`）；DTS 写 `GIC_SPI 160` 会映射错（SPI192） | 6856 ITR `0x82d9808c`、SPI128；relay/riogic 各异 | m9z 未使用中断（ISR/ITR 全 0），3 ms delayed work 轮询 |
| UBUS 描述符/dma_wr | RNR `dma_wr`/`dma_rd`：64-bit 源/目标必须用**偶寄存器对**（如 `r12:r13` 且 `r13=0`）；`dma_wr` flags `0x00`/`0x17`、`dma_rd` flags `0x07`；写 UBUS 为**原样字节序（无 swap）**；写 ITR bit 生效后自清并置 ISR 同位；RNR_QUAD UBUS decode `win0` 必须先放行（m9l 配置；`win0 base=0 mask=0 attr=0x000a1e02`，`win1=0x001e0000` FPM） | m9j 用奇数 `r13` 未清零 → dma_wr 不生效；6856 微码源地址 `0x82d9808c` | 这是 Stage2 调试通路；m9z 数据面不依赖 `dma_wr` |
| RNR 固件 | CFE 用 `XRDP_CFE` 精简 stock：`runner_fw_0.c`（DS_TM，444 非 NOP）→ core0、`runner_fw_1.c`（CPU_RX/COPY，627）→ core1、`runner_fw_2.c`（CPU_TX，352，0x1a4 起环形消费）→ core2；`stage3=3` 不覆盖 | M8 用 PON stock fw 2.4.0.168516（913 非 NOP）+ PON RDD，表布局与 CFE 不同（STOCK g4/g5 地址等），不可混用 | 若走 stock core0 image0，自研 hb TX 失效；自研微码仅作兜底 |

## 4. 关键路径“为什么这样走”（决策与依据）

1. **HVC 补丁（301，commit `065c5d51`）**：6.18 启动路径（kexec/KVM/hyp init）会发 `hvc #0`；CFE 未把 `SCR_EL3.HCE` 置 1，导致 6.18 在 hyp-stub 初始化阶段 UNDEF/panic。采用上游 Rafał Miłecki 的 `arm64: don't issue HVC on boot` 补丁，注释掉 `HVC_FINALISE_EL2` 相关 `hvc #0`（`-hvc #0` / `mov x0,#HVC_FINALISE_EL2`），启动通过。
2. **m9d 崩 `lport+0x8000` → 改 `0x4000`**：LPORT 窗口是 `0x80138000/0x6000`；`LPORT_CTRL`（含 `CNTRL`）实际在 `0x8013c000`，即基址 `+0x4000`。旧文档/代码写 `+0x8000` 落到未映射的 `0x80140000`，m9d 触发 level-3 translation fault；同时把 MDIO 节点从误用的 `0x8013c000` 改为 `0x8013d400`，m9d 恢复 `LPORT_CNTRL=0x210`。
3. **m9m RC_QUAD3 冷启动 OFF → m9n toggle+mask**：m9m 偶发 RC_QUAD3 zone0 OFF，驱动按之前理解只写了 zone 上电位（pwr_up/blk_reset 等），`reset_state` 仍为 1，随后访问 `RNR_QUAD3+0x570` 挂死总线。根因：vendor `pmc_xrdp.c` 还要写 `SR_CONTROL`（reg10）清低 8 位再置 `0xff` 释放 logic reset，并轮询 `reset_state`；`+0x570` 实际是 `POWERSAVE_CONFIG` 而非复位寄存器。m9n 新增：读 RC_QUAD0..3，若 `reset_state=1` 做 SR_CONTROL toggle 并轮询；仍非 0 则从 `bcm6858_quad_ready` 剔除并跳过所有该 quad 寄存器访问（`+0x570`、S2-5 `RNR_QUAD` 等）。
4. **TX 为什么最终走 CFE 旧 CPU_TX ring + BBH_TX1 SRAM PD**：
   - **q257/QM doorbell 路径未采用**：m9s/m9t 用 host 写 16B `CPU_TX_EGRESS` PD + q257 doorbell（`QM+0x600`），`DONE=1/ERROR=0`、TXTOTAL/DQMV 与 DQM push/pop/tok 都增长，但 BBH_TX1 全计数 0、宿主无帧。原因：stock CPU_TX 流水线是 core2(image2) → dispatcher → core0(image0) DS_TM → BBH_TX；而 CFE 为 ring 模式未配 QM g4/g5，且 m9r 曾用自研 hb 覆盖 core0（失去 DS_TM），只配 g4 也不充分；另 m9s/m9t 有 BPCM 写字节序问题（已修）。故不把 g4/g5/DS_TM 作为主路径（`stage3_tbl=0` 保留 CFE 表）。
   - **m9u 切旧 ring**：发现 CFE 用旧布局（core2 `flow[0x1302]=0x80`）和旧 fw2（`runner_fw_2.c`，352 指令，环形消费从 `0x1a4` 起）；`cpu_tx_ring_init` 把 PD ring 放在 **core2 MEM+0x1380**（8 × 16 B，从 slot4 起）。写 ring 后前 4 帧（slot0..3）未被消费（CFE 停机时指针停在 slot4），后 4 帧（slot4..7）立即消费；但 BBH_TX1 仍 0。
   - **m9v 成功**：补齐两处遗漏——① 三个 RNR core 的 `FPM_GLOBAL_CFG` 表（m9u 时 core2 `MEM+0x1670` 为 0，旧 fw2 靠它做 FPM 地址换算，写 `0x38000000/asr8=2`）；② XLMAC1 `TX_MAC_SA/RX_MAC_SA=20:78:52:c9:7d:3c`（此前为 0）。描述符 16 B BE（w0 valid+first_q+abs1，w1 abs0+len，w2 `0x14001000`(lan=1,flow 0x100)，w3 `0x20000000` ABS，`first_level_q=161`，帧 60 B，物理地址 `0x38000000+bn*512`），逐帧轮询 60×0.6 ms，失败再 poke `CFG_CPU_WAKEUP=3`；8/8 立即消费，BBH_TX1 `SRAMPD=SRAMPKT=1/SRAMBYTE=0x3c`（每帧读清），宿主抓到 8 个 ARP Request。注意：走的是 **SRAM PD ring**（PDBASE=0x90000），DDRPD/DDRPKT=0，保持 PDBASE/PDSIZE/BBROUTE=CFE 值即可。
5. **RX 为什么走 CFE stock ring0/feed + 3 ms poll**：
   - m9w/m9x 只读探测发现 CFE 已把 LAN1 RX 全链路跑起来：LAN1 → BBH_RX0 → q256/q268 → core1(image1) → ring0/feed。**m9w26 定案：LAN1 的 RX flow 是 289（`m1+0x242`=`0x0800`→vport1；`0x24e` 的 `0x2000`→vport4 是 port4 的 flow 295）**；QM g3/g8 均为 CFE stock 值；ring0 @ `core1 MEM+0x3000`（base `0x12da440`，1024 desc，`size=16 num=32`），feed @ `core1 MEM+0x0ce0`（base `0x1202180`，512 desc，`size=8 num=8`）；`feed slot = desc_idx % 512`，fw 逐帧消费 feed 槽并把 host buffer 写进 ring0。驱动只需作为 CPU 消费者收 ring0 并回收 feed，无需改 group/flow 或唤醒 core1。
   - **m9y 死锁（W=R）**：初始 feed `w=225, r=226` → `valid=(W-R) mod 512=511=N-1`（满态，下一写槽正是 fw 刚消费的槽）。m9y drain 时无视满态，直接写 slot 225 并 `w++` → `w=r=226`；fw 把 `W==R` 视为空环，RX 永久停止（宿主 ping 100% loss，`rx_pkts=0`）。
   - **m9z 修复**：新增 `bcm6858_feed_put()/feed_flush()`：先读 `fd+12` 得 fw 消费读指针 `fri`，仅当 `(fwi+1)%N != fri` 才写下一槽并推进 `fd+6` 的 W；否则把释放的 host buffer（5 字节指针）暂存 `rx_hold[16][5]`，下次 poll 再试。每处理一帧先入 hold 再 flush。修复后稳态 `feed w=257 r=258 hold=1`、`ring0 w=r=770`，RX 恢复，ping 5/5。3 ms delayed work poll 已足够（触发→回包约 10–20 ms，RTT 16–77 ms）；未接 GIC_SPI 128/UBUS 中断。
6. **core0/1/2 FPM_GLOBAL_CFG + XLMAC1 SA + ring 起点**：见 §4.4/§4.5；这也是 m9v 从“描述符被消费但 BBH 无包”到“8/8 出帧”的决定性补齐。另：`stage3=3` 启动时跳过 m9v 的 ARP 注入 work，改由 netdev 回包。

## 5. M9 未完成 / 后续清单（按优先级）

**P0（让 LAN1 可用可复现）**

0. **TX 偶发 boot 态停摆（Type B）——已收口（见 §0）**：m9z4–m9w10 共 20 次冷启（m9z5 7/8、m9z6 1/2、m9z7 1/4、m9w8 0/4、m9w9 2/4、m9w10 2/4）。**结论：warmup=0 默认时 58/59 好（98%）；warmup=1 10/24；pace 无关；最终 HEAD 无 warmup/pace 代码。** 遗留 pre-m9w15 7/17 未解释。以下为历史过程记录：
   - **Type A 已修**（m9z7 起）：boot 时 BPCM QUAD0 `-EBUSY` 导致 `RC_QUAD mask=0xe`、跳过 CFG_DDR_CFG、core2 不消费 ring；修法＝BPCM 等 START 清除+重试、`quad_prepare` 强制 ready、`CFG_DDR_CFG` 去门控；此后 4/4 `mask=0xf`。
   - **Type B 未解**：core2 正常消费 ring、`DQM NUM_PUSHED` 增，但 `DQM q161` pop 冻结（`NOTEMPTY/POPRDY` 对 q161=2）、`QM q161 PDFIFO` WR≠RD（固定 8/9 vs 0）、core0 由空闲 PC 0x115/0x13c 转忙循环（0x1b1..0x1fed）；QM 无 drop/拥塞、BBH_TX1 `SRAMPD/BYTE=0`；RX(core1)/core2 正常。好/坏 boot 静态配置全同，唯一 diff＝DSTM 0x1800 entry1 `prefetch_pd=1`、0x2a28=`0x002c0300`（好 boot live 写无副作用，未证因果）。现场复苏（wake/qmen/qcfgb/grp0/btxrst/PDFIFO 写）全部失败；好 boot 上 10 并发突发不触发，200 ms keepalive 无效。判为 runner core0 DS_TM 内部状态/boot 态随机问题。下一步（需另开任务深挖）：反汇编 runner core0 image0 忙循环（0x1b1..0x1fed，需解码 RNR 指令集）或找 RNR core 软复位/重启机制（RNR_REGS 仅 GLOBAL_CTRL/WAKEUP/INT/STATUS）；详见 `M9-stage3b-rx-results.md` §6。
1. **TX >512 B / MTU 1500——已完成（`d9559e98`）**：TX 限 14..2047 B、RX ≤1728 B；ping -s 1200/1400/1472 0% loss，1514 B 帧宿主可见；1472 B 1000 pps 压测 0 丢包。iperf3/TCP 吞吐未测。
2. **RX 中断 / 高 pps**：当前 3 ms poll；接 DTS `GIC_SPI 128`（virq15）+ `UBUS_SLV` ISR/IER/ITR（`0x82d2a000` +0x80/0x88/0x8c，ITR bit0），评估 NAPI/延迟/CPU 占用。HZ=100 下 RX poll 上限 ~3.5 kpps（4.8 kpps 丢包 40–60%），>3.5 kpps 需 poll `n==cap` 续排或提 cap。
3. **固化开机 IP 配置——基本完成（`1de76e5d`）**：`192.168.1.77/24` 通过 uci-defaults 默认下发（TFTP 启动即生效）；br-lan 默认 `192.168.1.1/24` 仍并存，正式 network 配置见下条。
4. **netifd/br-lan 稳定配置**：eth0 由 netifd 自动加入 br-lan；需正式 board.d/network 配置、MAC 一致性、避免默认 192.168.1.1 冲突、开机即通而不依赖手工命令。

**P1**

5. **LAN2/3 与多口——已完成（m9w26–m9w30，见 §0.1）**：三口 netdev（eth0/1/2）+ RX vp demux + 每口 PHY link/carrier + br-lan 三口 + 物理验证（LAN1 14/14、LAN3 4/6、LAN2 2/2）。**剩余**：q162/q163 TX 间歇 DQM 停摆（2/6，仅 LAN3 线位，机制未明）；LAN1(5G)=port4（2.5G BCM54991L XFI）/WAN/PON 未做；10/100M 未验（MODE speed 硬编码 1000M）；多口并发压测（`rx_hold` 共用、共享 TX ring、per-port 统计）未做；DTS `ports port@2/3`、`phy@3/4` 未加（驱动用 `mdiobus_get_phy`）。
6. **2.5G/WAN**：BCM54991L/XFI/2.5G、WAN0/PON 未做（M8 遗留边界）；M9 尚未触及。
7. **fork 同步**：已完成——5 个 commit 在 origin/master（`450283ae`，上游 dead9490 + 5，0 behind）；`.config.bcm685xx` 仅在 `.git/info/exclude`，未纳入版本库。
8. **自研微码替代 CFE 固件（仅兜底）**：现有 core0 hb 微码 137 word + inj 实验、`dma_wr`（偶对+清零）已验证，但 stock CFE 路线更短且已通；只有 CFE 不可控/需多口新特性时再考虑，风险高。
9. **M8 遗留任务（与 M9 并行，不动 M8 树/镜像）**：dp3b 板测、dp4-tx/FPM 回收、E4 WiFi 并发、WF1/WF2、WAN0、DOC1、H1/EN1 等（见 `M8-WRAPUP.md` §3）。M8 资产（`port/xrdp/`、`port/owrt-test/k618p18x`、vendor 4.1）保持原样，勿与 M9 6.18/crysister 混用。
10. **已知风险/限制**：Type B 冷启停摆默认 warmup=0 时 58/59 好（见 P0-0）；多口期新见 **q162/q163 DQM 间歇停摆（m9w28c 2/6，仅 LAN3 线位，m9w30 2/2 未复现，机制未明，见 §0.1）**；驱动依赖 CFE 预留的 ring/feed/FPM/BBH/PHY 状态，冷启动 CFE 必须跑 stock fw；`rx_hold` 深度 16（多口共用，未压测）；仅验证 ARP/ICMP 与长 ping，未验证 TCP/UDP、DHCP、IPv6、802.1Q、多口并发转发；`RC_QUAD3` SR toggle 分支自 m9n 后冷启动未真实触发（只走 `already ON`），仍保留兜底逻辑。

## 6. 文档索引与数字更正

### 6.1 M9 文档一句话说明

| 文档 | 内容 |
|---|---|
| `docs/plans/M9-crysister-pivot.md` | 2026-12-26 路线决定：转 crysister/bcm685xx 开源栈；源码镜像 `vendor/crysister/`、6856→6858 差异、首周清单（§3；**无独立 `M9-first-week.md`**） |
| `docs/plans/M9-6856-to-6858-map.md` | 6856→6858 重定映射报告：地址/中断/内存保留/缺失块/首阶段最小子集 |
| `docs/plans/M9-build-recon.md` | 本机构建与 CFE TFTP 启动 recon：Device 条目、mkelf/DTB、首编 m9a 环境与命令 |
| `docs/plans/M9-lport-mdio-static.md` | Stage1/2 静态与快照核对：LPORT/MDIO 基址、RNR_REGS 0x82280000、ITR 0x82d2a08c 实读、`0xa740a740` 假值 |
| `docs/plans/M9-stage2-research-notes.md` | Stage2 调研：BPCM/PMB、RNR Core0 启动与唤醒、BBH PDBASE、FPM 迁池、fork 推送准备；§8 为 m9j 后修订 |
| `docs/plans/M9-stage2b-research-notes.md` | Stage2b 调研：UBUS_SLV/ITR 真实基址与 dma_wr 生效条件、RNR ISA dma 语义、6856 host-bridge 适配蓝本、GIC SPI 映射 |
| `docs/plans/M9-stage2-rnr-bbh-design.md` | RNR/BBH/QM/FPM 寄存器与数据面设计、自研 hb 微码方案（最终只作调试/兜底） |
| `docs/plans/M9-stage2-board-log.md` | m9f–m9r 上板记录；§10–§14 为 m9o（q257 doorbell 注入）、m9p（自旋失败）、m9q/m9r（`dma_rd/dma_wr` 注入 PASS）、当前缺口 |
| `docs/plans/M9-stage2c-research-notes.md` | m9n 后修订：CFE `data_path_init_basic` 11745 条对照、BBH_RX/SBPM/QM 已 stock、FPM 0x0f000000 迁池、PDSIZE `+0x448`、RC_QUAD3 复位、stock 注入口 |
| `docs/plans/M9-stage3-lport-mac-design.md` | Stage3 设计：LPORT/XLMAC寄存器与初始化、MDIO/mii_bus、TX/RX 路径、多口、中断、PHY/link |
| `docs/plans/M9-stage3-port-map.md` | Stage3 硬件/端口映射与 M8→M9 对照：LPORT/MDIO、BBH_TX/RX、QM g4/g5、FPM/SBPM、DTS、IRQ；含 M8/TX 路径取舍 |
| `docs/plans/M9-stage3b-rx-research.md` | Stage3b RX 只读调研：CFE stock fw 路线（runner_fw_0/1/2）、DS/RDD 表差异、FPM 分配、中断/netdev、最小 RX 实验 |
| `docs/plans/M9-stage3-board-log.md` | m9s–m9z 上板日志：§0–§8 m9v TX 成功与 q257 失败根因、§9–§12 m9w–m9z RX/netdev/ping 验收、构建/上板命令 |
| `docs/plans/M9-stage3b-rx-results.md` | RX+netdev 结果速览：§1–§5 为 m9w–m9z；§6.1–§6.19 为 m9z4–m9w30（含多口 m9w26–m9w30）逐轮结果（**注意：§1–§5 中“未 commit/尚未 commit”与早期 flow 口径已过时，见 §2.2/§6.2**） |
| `docs/plans/m9-multiport-recon.md` | M9-E 多口静态侦查 + 实测回填 §5.1–§5.5：端口/资源映射、flow 口径、驱动硬编码清单、最小改动步骤与最终状态 |
| `docs/plans/M9-tx-stall-typeb-research.md` | Type B（q161/q162 停摆）静态研究：CM/DS_TM/QM 流水分析、旧/新 fw 对照、修复实验 Top1a/Top1b 设计（§7） |
| `docs/plans/m9-irq-recon.md` | 中断只读调研：stock fw1 无 coalescing 线程、UBUS ISR/ITR=0、GIC virq15 链路；结论：现阶段轮询 |
| `docs/plans/m9-fw0-recon.md` | 新 fw0 只读调研：CFE fw 2.4.0.00000 布局、QM 仅 g0/g3/g8、路线 A/B 评估 |
| `docs/plans/M9-WRAPUP.md` | 本文件：M9 收尾与续做入口 |
| `docs/plans/M9-stage2-rnr-*.S`（`hb`/`inj`/`probe`） | Stage2 微码源：hb host-bridge（137 word）、inj 探针、probe 探针（仅调试/兜底，非最终数据面） |

### 6.2 已被后续修正的数字/结论（读旧文档时以新版为准）

- **RNR_REGS 偏移**：驱动/早期读数用的 `0x228000` 错（实读 `0x82228000` 落在 RNR_MEM core1），正确 `0x280000`（`0x82280000`，RNR_REGS core0）；见 `M9-lport-mdio-static.md` §4.1、`work` 驱动 `XRDP_OFF_RNR_REGS`。旧值 `0xa740a740` 是 RNR_MEM 填充值。
- **Stage1 三个错误偏移**：旧 `ITR=0x12a08c`、`SBPM_REGS=0x12c000`、`UBUS_SLV=0x12a000` → 实为 `0xd2a08c`、`0xd2c000`、`0xd2a000`（相对 XRDP `0x82000000`）；物理 `0x82d2a08c/0x82d2c000/0x82d2a000`。见 `M9-stage2-board-log.md` §0/§1/§9。
- **ITR `0xc49c67c9`**：m9d 读到的非零值来源未知（测试寄存器常态 0 或 0x200），**不能作为 RNR/BBH 健康判据**；只记录。
- **BBH_TX PDSIZE 偏移**：旧 `+0x450` → **`+0x448`**（m9n 读 `0x00080008`）；`M9-stage2c-research-notes.md` 已更正。
- **BBH_TX 实例**：LAN1 是实例1 `0x82d04000`（不是基址 `0x82d00000`）；`DDRTMBASEL` 在 `+0x2c`/`+0x34`（旧 `M9-stage3-port-map` 曾有 `+0x400/+0x450` 等混用描述，以 `+0x400/+0x448` 为准；BBROUTE=`+0x44`）。
- **QM g4/g5 参数（PON vs CFE stock）**：`M9-6856-to-6858-map.md` / `M9-stage3-port-map.md` 中 `pd_fifo 0x2480/upd 0x23c0`、`0x24c0/0x2400` 是 M8/PON 布局；**CFE stock 布局是 `0x1640/0x15c0`、`0x1680/0x1600`**，且 m9v/m9z 的 g4/g5 保持未配（`stage3_tbl=0`），不要直接照抄 PON 值。
- **IRQ/DTS**：DTS 应写 `GIC_SPI 128`（=硬件 SPI 160 减 32，对应 virq15，m9l 实测），不是 `GIC_SPI 160`；`UBUS_SLV` 中断寄存器基址是 `0x82d2a000+0x80..0x8c`，不是旧偏移。
- **m9y 死锁**：不是“feed 环容量”而是满态写规则错误（`w==r` 被 fw 当空环）；m9z 用 `rx_hold` 修复。
- **当前状态**：`M9-stage3b-rx-results.md` §3/§4 写“未 commit/尚未 commit”，截至 2026-12-29 01:07 已有 4 个 commit 并在 origin/master（`17251f96`），仅 DTS `stage3=3` 1 行未提交。
- **补充（本次核对发现）**：`M9-stage3-board-log.md` §12 的 m9z 验收统计与 `M9-stage3b-rx-results.md` 一致；`rx-results` 的 feed 地址写作 `0x01202180`（与 `0x1202180` 等值，无错）；`rx-results` 称 `tx_drop=4` 是“DHCP 等 >512 B 帧”是推断（实际只知帧长超 512 B，未见抓包证实是 DHCP）。
- **补充（m9w10–m9w24，§0）**：① core0 “忙循环 PC 0x1b1..0x1fed” **不是逃逸**，好 boot 同样经过（0x115/0x14c/0x1b1/0x2ab/0x40a/0x62b），S3 判据因此假阳性；② 坏 boot 实为 `0x1808=0x01010130`、`0x2a28≠0`、`PROF=0x6000`、q161 PDFPTR 失衡；③ 突发 1043 B 帧 = preinit failsafe 广播（4919 端口，`fs_failsafe_wait_timeout=4`），不是 DHCP；④ “Type B ~50%” 是 warmup=1 路径的统计；默认 warmup=0 后 58/59 好；⑤ m9w16 “0 ms 0 丢包”是 flooder 实际 ~425 pps 的假象，真实 4.8 kpps 时板只收 782–1218/2000（RX poll ~3.5 kpps 上限）；⑥ `M9-stage3b-rx-results.md` §6.8–§6.13 与 `M9-stage3-board-log.md` §29–§34 为 m9w15–m9w24 的逐轮结果，以那些为准。

- **补充（M9-E 多口，m9w26–m9w30；m9w32 回归）**：
  - **flow 口径（m9w26 定案）**：`RX_FLOW[n]` @ core1 MEM `0x82220000 + 2*n`；`n = 256 + BB_ID_RX` → **287/289/291/293/295 = vport 0/1/2/3/4**（port0=287、**LAN4=lport1=289**、**LAN3=lport2=291**、**LAN2=lport3=293**、port4=295）。m9w26 实测 `m1+0x242..0x24e` = `0x0800/0x1000/0x1800/0x2000`（vport 1/2/3/4），`m1+0x23e`(287)=`0x0000`。旧稿 `M9-stage3b-rx-research.md` 的“LAN1 flow=295 / RX_FLOW[295]”与 `M9-stage3b-rx-results.md` §2 的 `RX_FLOW[295]=0x2000` 均按此更正（文中已加更正注）；驱动未写 flow 表（CFE 已配好）。
  - **物理口序与丝印**：**外壳 LAN4=lport1（已验）、LAN3=lport2（已验）、LAN2=lport3（已验）**、LAN1(5G)=port4（未验）、WAN 顶部=PON（未做）；丝印为反序，勿按“LAN1=port1”理解。
  - **desc vp 实测**：`vp=(b[8]>>1)&0x1f`、`lan=b[8]>>7`；`b8=0x82/0x84/0x86` → vport 1/2/3（m9w27/m9w29/m9w30）；`RXVP flow` 字段仍打印 0（未解）。
  - **状态更正**：m9w28c（OTHERHOST 修复）已提交为 **`587f1bc0`**（非“未 commit”）；LAN2/3“未插线/待验”已由 m9w29/m9w30 完成；“物理 LAN2/3 留待改线”已完成。
  - **m9w32 终态回归（线回 LAN4，2026-12-29 22:52）**：同一镜像 6/6 冷启好（0 停摆），三口物理验证至此全部收官（LAN1 14/14 + 回归 6/6、LAN3 4/6、LAN2 2/2）；线缆在外壳 LAN4、HA off；详见 board-log §41、rx-results §6.20。

## 7. 当前测试台状态（收尾时）

- **板子**：BGW320-505（BCM96858/6858），**HA off、已关机**；插入/断电由 `hap.py` 控制（`/home/enthlinn/bgw-cfe/work/immortalwrt-port/hap.py`）。
- **启动方式**：仅 CFE 内存启动（`ldt` DTB + `r` ELF），不写 eMMC；`192.168.1.77/24`（+ 默认 `192.168.1.1/24`）已由 `base-files/etc/uci-defaults/99-bgw320-lan-ip` 开机固化在 `br-lan`（m9w14 `1de76e5d`），断电后即消失（内存启动）。
- **CFE**：串口 `CFE>`，板 CFE 地址 `192.168.1.254`（DHCP/rescue），从 TFTP `192.168.1.100` 取 `k618<TAG>.{dtb,elf}`；`p125_boot.py` 自动 `set_port 1 → ldt → r` 并先 HA off 12 s 冷启。
- **宿主/网络入口**：Windows 侧 TFTP 目录 `/mnt/c/tftproot`（`C:\tftproot`），串口 relay `/mnt/c/temp/serial.log` 与 `/mnt/c/temp/serial.in`；路由器 `192.168.6.2`（`ssh root@192.168.6.2`，eth1 抓包，TFTP root `/tmp/tftp`，当前台面 `192.168.1.100`）；WSL 侧经 ssh 路由器/Windows relay 操作。
- **收尾核对（m9w33b2 后，2026-12-30 02:44）**：`hap.py off` → `AFTER: off -> OK`，板离线（192.168.1.254 / 192.168.1.77 ping FAIL）；板内 RAM 镜像 `k618m9w33.elf` + `k618m9w17b.dtb`（坏 boot 现场已 HA off，不写 eMMC）；**线缆在外壳 LAN3（lport2/eth1）**。工作树 HEAD `587f1bc0`（未 commit/未改动），`bcm6858_xrdp_main.c` 含 m9w33a 未 commit 诊断改动（txdiag/txmon/txmonlog + schedq/BBH_TX 实例修正）；m9w33b2 取证与 E1–E3 见 §0 续记与 board-log §44–§45、rx-results §6.23–§6.24。
- **m9w32 收尾核对（历史）**：测完 m9w32 后已 `hap.py off`（AFTER: off -> OK），板离线（192.168.1.254/192.168.1.77 ping FAIL）；**线缆在外壳 LAN4（lport1）**。下一步上板前先确认 HA 状态与 `uname -r`/TAG 查重，勿并发启动。日志：`board-m9w28b-t{1..7}.log`（LAN1 14/14）、`board-m9w28c-t{2..6}.log` + `board-m9w28c-t1.log.l1`（LAN3 4/6 + 回退）、`board-m9w30-t{1,2}.log`（LAN2 2/2）、`board-m9w32-t{1..6}.log`（LAN1 回归 6/6）、`/tmp/serial_m9w28c.log`、`/tmp/serial_m9w30.log`、`/tmp/serial_m9w32.log`、`/tmp/m9w32_run.out`。注意路由器 `/tmp/tftp` 为 tmpfs，`/tmp` 满或清理会丢已传 ELF（从 `/mnt/c/tftproot` 重传并核对 md5 即可）；当前 router `/tmp/tftp`（= `/mnt/c/tftproot`）含 `k618m9w33.elf`（5665d56e…，m9w33a 诊断版）、`k618m9w28c.elf`（c1576f23…）、`k618m9w28.elf`（20131784…）、`k618m9w17b.dtb`（05c6fde6…）、`k618m9w28_l1.dtb`（7b4bf26d…）、`k618m9w27.elf`、`k618m9w24..26.elf` 等旧镜像。
