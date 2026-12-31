# M9 Stage 3A 上板日志（q257/QM 配置、CPU_TX_EGRESS、BBH_TX、LPORT/XLMAC、LAN1 出帧）

> **读前更正（2026-12-29 22:35 文档收敛 m9w31a；历史原文保留）**：
> 1. **flow 口径**：本文 §9/m9w、§10/m9x 所记 `FLOW295` / `RX_FLOW[295]=0x2000` 属 **port4 的 flow**（vport4），不是 LAN1。按 m9w26 §36 A5 实测定案：`RX_FLOW[n]` @ core1 MEM `0x82220000+2n`，`n=256+BB_ID_RX` → **287/289/291/293/295 = vport 0/1/2/3/4**；物理口序（外壳丝印反序）：**外壳 LAN4=lport1→289、外壳 LAN3=lport2→291、外壳 LAN2=lport3→293、外壳 LAN1(5G)=port4→295**；`m1+0x23e..0x24e` 实测 `0x0000/0x0800/0x1000/0x1800/0x2000`。实际驱动**未写 flow 表**（CFE 已配好 289/291/293=vport1/2/3）。
> 2. **多口进度**：§37/§38 的“LAN2/3 的 vp 未测 / 物理 LAN2/3 留待改线后 m9mp-b2”已由 §39（外壳 LAN3=lport2，m9w29；4/6）与 §40（外壳 LAN2=lport3，m9w30；2/2）完成；m9w29 的 OTHERHOST 修复已提交为 **`587f1bc0`** 并 push（最终 HEAD；交付镜像 `k618m9w28c.elf`，md5 `c1576f23113b6a321cf9339d0a2abf97`）。
> 3. 最终状态与一页汇总见 `M9-WRAPUP.md` §0.1、`m9-multiport-recon.md` §5.5。

- 日期：2026-12-28
- 板：BGW320-505（BCM96858/6858），TAG 序列：m9s → m9t → m9u → **m9v（成功）**
- 驱动：`work/m9-build/owrt-crysister/target/linux/bcmbca/files-6.18/drivers/net/ethernet/broadcom/bcm6856_xrdp/bcm6858_xrdp_main.c`（未 commit）
- 参考文档：`docs/plans/M9-stage3-port-map.md`（s3-research）、`M9-stage3-lport-mac-design.md`、`docs/plans/M9-stage2-board-log.md`（m9f–m9r）、M8 `port/xrdp/xrdp_m3_probe_main.c` 与 `docs/plans/M8-*.md`
- 板日志：`port/owrt-test/logs/board-m9v.log`（`/tmp/m9v_boot.out`、`/tmp/m9v_eth1_cap.log` 同步保存于 `port/owrt-test/logs/m9v-router-eth1-cap.log`）

## 0. 结论（m9v）

**Stage 3A 目标达成：板子从 LAN1 实际发出 8 个 ARP Request 帧，路由器/宿主抓到全部 8 帧并回复 ARP Reply，宿主 ARP 表学习到 `192.168.1.77 -> 20:78:52:c9:7d:3c`。**

实际出包走的是 CFE stock 的 **CPU_TX ring 路径**：host 写 core2 MEM+0x1380 的 16B 描述符（abs 模式、帧数据在 FPM 0x38000000 池）→ core2 旧 fw2（CFE 自带 image2，PC=0x208）消费描述符 → 经 dispatcher VIQ19/内部路径 → **BBH_TX1 SRAM PD FIFO** → XLMAC1(LAN1) 物理出帧。**没有使用 q257/QM runner group 路径**（m9v 特意设 `stage3_tbl=0`，未改 CFE 的 DS 表与 QM g4/g5；m9s/m9t/m9u 的 q257 doorbell 路径始终未出帧，见 §2）。不需要中断/RX 即可完成 TX-only 出包。

## 1. m9v 改动清单（全部在 bcm6858_xrdp_main.c）

1. 新模块参数：`stage3_tbl`（默认 0）、`stage3_reloc`（默认 1）。
   - `stage3_tbl=0`：保留 CFE 的 DS 表（schedq1/basic1/bbhq1/TX_FLOW/阈值向量）与 QM g4/g5，不动它们（只做布局探测与只读打印）。
   - `stage3_tbl=1`：才调用 `stage3_tables()`/`stage3_qm()` 写 DS 表与 QM g4/g5（旧布局或新布局）。
   - `stage3_reloc=1`：执行 FPM 池 0x0f000000→0x38000000 迁移（QM.FPM_BASE/DQM.BUF_BASE/RNR CFG_DDR_CFG/BBH_TX0..7 DDRTMBASE），并**新增**：把 FPM 物理基址写入三个 RNR core 的 `FPM_GLOBAL_CFG` 表（core0 MEM+0x2af0、core1 +0x0d30、core2 +0x1670：lo/hi BE32 + token_size_asr8=2，512B）。`stage3_reloc=0` 时从 `QM.FPM_BASE` 反推 CFE 原池 0x0f000000 并跳过迁移。
2. 旧 CFE ring 发帧（`stage3_send_arp`）：
   - 描述符 16B 内存 BE 字序（与 CFE 残留条目一致）：w0 = `(valid<<31)|(first_q<<22)|abs1`，w1 = `(abs0<<14)|len`，w2 = `0x14001000`（lan=1 + flow 0x100），w3 = `0x20000000`（ABS）。
   - `first_level_q=161`（160+lport1），abs 物理地址 = 0x38000000 + bn*512；帧 60B（ARP request src 20:78:52:c9:7d:3c / 192.168.1.77，target 192.168.1.100）。
   - 环起点按 CFE 留下状态从 slot4 开始，逐帧轮询 60×0.6ms，未消费再 poke `CFG_CPU_WAKEUP=3` 等 120×0.6ms；本次 8 帧全部 `polls=0` 立即消费，无需 poke。
3. 继续保留的 Stage3 初始化：`stage3_qgphy`（已锁定则跳过）、`stage3_lport`（清 LPORT GMII 复位、XLMAC1 TX/RX enable、SA 写 MAC、MAB/MTU 等）、`stage3()` 的 FPM 迁移与 BBH_TX 8 实例 DDRTMBASE、以及 `stage3_arp_work`（1s 后每 1s 发 8 帧）。
4. DTS bootargs 保持 `bcm6858_xrdp.stage2=0 bcm6858_xrdp.stage3=1`（core0 仍是 CFE stock image0，没被 hb 微码覆盖）。

## 2. 三轮失败与根因（m9s → m9t → m9u → m9v）

- **m9s/m9t（q257 doorbell 路径）**：host 写 16B CPU_TX_EGRESS PD（first_level_q=257 或 161）+ q257 doorbell（QM+0x600）→ `DONE=1/ERROR=0`，q257 TXTOTAL/DQMV、DQM push/pop/tok 增长，但 **BBH_TX1 所有计数为 0，宿主无帧**。原因：stock CPU_TX 流水线是 core2(image2) → dispatcher → core0 DS_TM(image0) → BBH_TX，而 QM g4/g5 未配（CFE 为 ring 模式不配 g4/g5，`#ifndef CPU_TX_RING`）+ DS_TM 侧未打通；m9s/m9t 还存在 bpcm 写字节序问题（已修）。
- **m9u（切旧 CFE ring 路径）**：发现 CFE 用旧布局（core2 flow[0x1302]=0x80）+ 旧 fw2（CFE `projects/XRDP_CFE/firmware_bin/runner_fw_2.c`，352 条指令，环形消费逻辑在 0x1a4 起）；CFE 的 `cpu_tx_ring_init` 把 PD ring 放在 core2 MEM+0x1380。m9u 写入 16B 描述符后：前 4 帧写 slot0..3 未被消费（CFE 停机前 ring 指针停在 slot4），后 4 帧 slot4..7 立即被消费，seq8 回绕又消费 slot0..3；DQM push+5/tok+1，但 BBH_TX1 读数仍全 0（seq1 读到 CFE 遗留 `SRAMPD=SRAMPKT=0x6aa4` 被读清）。
  - 关键遗漏：**XLMAC1 TX/RX MAC SA 之前为 0，m9u 才补写 SA**；同时 core2 MEM+0x1670 的 `FPM_GLOBAL_CFG` 表为 0，旧 fw2 用它做 FPM 地址换算。
- **m9v（成功）**：补齐 `FPM_GLOBAL_CFG`（三个 core）+ 从 slot4 起逐帧写 ring + XLMAC1 SA=20:78:52:c9:7d:3c → 8 帧全部被消费，`BBH_TX1 SRAMPKT=1/SRAMBYTE=0x3c`（读清，每帧 1），路由器抓到 8 个 ARP Request。

## 3. m9v 关键 dmesg（board-m9v.log）

初始化（t≈2.0–2.9s）：
```
Stage3 FPM pool: phys=0x38000000 size=0x8000000 dt_rc=0
Stage3 RNR core0/1/2: GLOBAL_CTRL=0x01ffe701 EN=1 PC=0x10cd / 0x01520559 / 0x1de
Stage3 RC_QUAD ready mask=0xf  (QUAD2 sr=0x08c70f59，其余 0xffffffff)
Stage3 QM.FPM_BASE 0x000f0000 -> 0x00380000 rb=0x00380000
Stage3 DQM.BUF_BASE 0x000f0000 -> 0x00380000
Stage3 RNR CFG_DDR_CFG q0c0/1/2: 0x002000f0 -> 0x00200380 rb=0x00200380
Stage3 BBH_TX0..7 DDRTM 0x00000000_0f000000 -> 0x00000000_38000000 rb=OK
Stage3 core0 FPM_GLOBAL_CFG[0x2af0] before lo=0 hi=0 asr8=0 -> after lo=0x38000000 hi=0 asr8=2
Stage3 core1 [0x0d30] / core2 [0x1670] 同上
Stage3 BBH_TX1 pre: RNRCFG_1=0x545 RNRCFG_2=0x503a9 DMACFG=0 PDBASE=0x90000 PDSIZE=0x80008 DFIFO=0x12047c5e DDRCFG=0x20200001 BBROUTE=0
Stage3 DS detect: core2 flow[0x102]@0x1302=0x80 @0x1f02=0x00   (旧布局)
Stage3 DS core0 schedq1: 10 01 01 01 00 01 00 00 basic1: 31 12 ff 00 00 01 00 00 00 00
Stage3: keeping CFE DS tables and QM runner groups untouched (stage3_tbl=0)
Stage3 LPORT_CNTRL before=0x00000210 after=0x00000210
Stage3 QEGPHY: TEST_CNTRL=0x08 CNTRL=0x1080 STATUS=0x522 PLL_LOCK=1；already powered/locked; skip init
Stage3 MAB0 before: CNTRL=0x1010 WRR=0x11111 -> after WRR=0x11131
Stage3 XLMAC1 before: CTRL=0x5003 MODE=0x20 TX_CTRL=0x1100000c813 RX_CTRL=0x2400 RX_MAX=0x5ee SA=0/0 EEE=0
Stage3 XLMAC1 after : CTRL=0x5003 MODE=0x20 TX_CTRL=0x1100000c810 RX_CTRL=0x2400 RX_MAX=0x5f2 SA=0x207852c97d3c/0x207852c97d3c EEE=0
Stage3 RING[pre-ARP] core2: EN=1 PC=0x1de CFG_CPU_WAKEUP=3；条目 e0..e7 word0=0（valid=0）、w1=b020002e..be90002e、w2=14001000、w3=20000000
Stage2 S2-6b pre-ARP q257: TXTOTAL=0 DQMV=0
```

发帧（t≈3.98–11.9s，每 1s 一帧，8/8）：
```
seq1 RING result: consumed=1 slot=4 dv=0x00 polls=0 next_slot=5 core0 PC=0x115 core1 PC=0x0152022b core2 PC=0x208 WAKEUP=3 | DQM tok=+0 push=+3 pop=+3 TXTOTAL=0->0
seq2..seq8 同（slot 5,6,7,0,1,2,3；next_slot 依次 +1；全部 consumed=1 polls=0）
seq1..seq8 BBH_TX1 DBG : SRAMPD=00000001 DDRPD=00000000 PDDROP=0 STSCNT=0 STSDROP=0 MSGCNT=0 MSGDROP=0 ... LENERR=0 AGGRLENERR=0
seq1..seq8 BBH_TX1 DBG2: SRAMPKT=00000001 DDRPKT=00000000 SRAMBYTE=0000003c DDRBYTE=0
```
`SRAMPD/SRAMPKT/SRAMBYTE` 为读清零，每帧读回 1/1/0x3c 即累计 8 包；无 pddrop/msgdrop/lenerr。注意本次走的是 **BBH_TX1 的 SRAM PD ring**（PDBASE=0x90000），不是 M8 的 DDR PD path（DDRPKT=0），故 PDBASE/BBROUTE 保持 CFE 值即可。
```
PHY2 poll #60 t=29500ms: bmsr=0x79ed bmcr=0x1000 stat1000=0x7800 link=1 aneg-done speed=1000/full
```
（`Run /init` 在 t=3.04s；串口后续无 root prompt 输出与 m9u 相同，属串口/init 行为，非 panic；`grep Oops/panic` 均无。）

## 4. 宿主侧观测（路由器 192.168.6.2 eth1，192.168.1.100）

`tcpdump -i eth1 -n -e` 抓包（完整日志：`port/owrt-test/logs/m9v-router-eth1-cap.log`）：
```
23:35:57.155220 20:78:52:c9:7d:3c > ff:ff:ff:ff:ff:ff, ethertype ARP (0x0806), length 60: Request who-has 192.168.1.100 tell 192.168.1.77, length 46
23:35:57.155335 00:0e:c6:c1:88:41 > 20:78:52:c9:7d:3c, ethertype ARP (0x0806), length 42: Reply 192.168.1.100 is-at 00:0e:c6:c1:88:41, length 28
...
23:36:04.995545 20:78:52:c9:7d:3c > ff:ff:ff:ff:ff:ff, ... Request who-has 192.168.1.100 tell 192.168.1.77
```
- 共 **8 个**板源 ARP Request（源 MAC `20:78:52:c9:7d:3c`，sender 192.168.1.77，target 192.168.1.100），间隔约 1.12s（对应驱动 1s 调度 + 轮询），路由器全部回复 ARP Reply（`00:0e:c6:c1:88:41`）。
- 抓包同时可见 CFE 阶段自己发出的 ARP（源 MAC `20:78:52:c9:7d:37`、192.168.1.254），用于区分板 CFE 与 Linux LAN1 MAC。
- 路由器 ARP 表：`192.168.1.77 lladdr 20:78:52:c9:7d:3c STALE` —— 宿主已学习到板 LAN1 MAC/IP。
- 说明：板端无 RX 路径/无 netdev，路由器回的 ARP Reply 被忽略（无法完成 ping echo）。

## 5. 与 M8 对照

| 项目 | M8（vendor 4.1，同款 6858） | M9（crysister 6.18，m9v 成功路径） |
|---|---|---|
| 发包入口 | host 写 QM q257 间接 PD 门铃（`drv_qm_cpu_tx`，new 布局 fw2） | host 写 core2 CPU_TX ring @MEM+0x1380（CFE old 布局 fw2 直接消费 ring） |
| QM runner group | g4=bb2/task0（q257）, g5=bb2/task1（q258），新布局 pdfifo/upd 0x2480/0x23c0 等 | **未使用 q257**；保留 CFE g0/g3/g8；g4/g5 未配（`stage3_tbl=0`） |
| DS/TX_FLOW | 新布局 flow 0x102@0x1f02、阈值向量 0x2340 | 旧布局 flow 0x100..@0x1300（CFE 已 0x80）、阈值向量 0x1340；未改写 |
| BBH_TX1 | `bbh_tx[1]` ddrpd/ddrpkt 增长（DDR PD path，DDRTM 0x38000000） | `bbh_tx[1]` SRAMPD/SRAMPKT 增长（SRAM PD ring，PDBASE=0x90000），DDRPD=0 |
| FPM 池 | 0x38000000（SDK 默认/CFE 预留） | 从 CFE 0x0f000000 迁至 0x38000000；补写 core0/1/2 `FPM_GLOBAL_CFG` |
| XLMAC1 | 通过 lport/netdev 配 MAC、link_cfg | 直接写 XLMAC1 SA=20:78:52:c9:7d:3c、TX/RX en、MODE 等；LPORT 清 GMII rst |
| netdev | xrdp_m3_netdev（ndo_start_xmit/tx ring） | 尚未接 netdev；驱动内 `stage3_arp_work` 直接发 8 帧 ARP |
| 宿主观测 | host pktmon 抓 ARP/ICMP，ping 5/5、tx_test 8/8 | router eth1 tcpdump 抓 8 个 ARP Request + Reply，ARP 表学习 .77 |

## 6. RC_QUAD 冷启动稳定性

- m9v：BPCM QUAD0..3 均 `ON=1 reset_state=0 ready=1`，`ready mask=0xf`（QUAD2 sr=0x08c70f59，其余 0xffffffff），与 m9r/m9u 一致；无 quad 相关 oops/panic。
- 本轮 8 帧 ARP 连续发送期间内核稳定，未出现 panic/Unable to handle。

## 7. 下一步（后续 Stage3B）

1. **netdev TX-only**：注册 netdev（ndo_start_xmit → 写 core2 CPU_TX ring desc + 分配 FPM token），设 IP 192.168.1.77/24、MAC 20:78:52:c9:7d:3c；宿主可 ping/arping 观测发包。
2. **RX 路径**（ping 回包必需）：
   - core1 stock image1 保留（PC=0x152022b）；按 M8/M9 port-map §4 配 BBH_RX（LAN1 实例）→ q256（QM g3 已由 CFE 配，core1 task2）→ host RX ring；以及 q268（g8, core1 task14, RX copy）。
   - 接 ITR/IRQ（GIC_SPI 128）与 NAPI；打通后 ARP Reply/ICMP Echo Reply 才能回给宿主。
3. **q257/QM 路径**（可选）：若要走新/旧 QM CPU_TX_EGRESS 路径，需要 `stage3_tbl=1` + g4/g5 + core2 fw 的 task0/task1 及 dispatcher VIQ19/DS_TM(core0) 协同；当前 ring 路径已满足 LAN1 TX-only，可暂不作为主路径。
4. 注意：`stage3_tbl=1` 分支在 m9v 中未启用/未验证；`stage3_reloc=0` 回退分支亦未上板验证。

## 8. 构建/上板记录

- 构建：`cd work/m9-build/owrt-crysister && FAKEROOTDONTTRYCHOWN=1 make -j24 V=s > ../build-m9v.log 2>&1`（rc=0）
- 打包：`mkelf.py <kernel.bin> work/m9-build/k618m9v.elf 10000000`（md5 83c1372a53ca0b4f62bc72b9b85499f4）；DTB → `k618m9v.dtb`；cp 到 `/mnt/c/tftproot/` 与 `root@192.168.6.2:/tmp/tftp/`
- 上板：`cd port/owrt-test && TAG=m9v DTB=k618m9v.dtb ELF=k618m9v.elf python3 -u p125_boot.py > /tmp/m9v_boot.out 2>&1`（串口板日志 `logs/board-m9v.log`）
- 测完后已执行 `python3 /home/enthlinn/bgw-cfe/work/immortalwrt-port/hap.py off` 并确认插座/板离线。

## 9. m9w：只读 RX 状态探测（DTS cmdline 仍为 stage3=1，保留 m9v TX 路径）

- 镜像：`work/m9-build/k618m9w.elf` md5 `caf486532b91c9df5b6f7558d8f1b5f1`，DTB md5 `e9b7439fc6ad6a69f335898d13a821fc`；cmdline（DTS `/chosen/bootargs`）: `bcm6858_xrdp.stage2=0 bcm6858_xrdp.stage3=1`；日志 `port/owrt-test/logs/board-m9w.log`。
- 驱动新增 `bcm6858_stage3_rx_dump()` + debugfs `rx_state`：只读打印 RNR core0/1/2、BBH_RX0/1、XLMAC1、QM group g0/g3/g8、q256/q268、DQM/UBUS、core1 MEM ring0/feed 描述符、FLOW295/VPORT2CPU/REASON2TC、ring0 desc 内容，并周期 tick 观察 fw 推进；不写任何 RNR/FPM/BBH 寄存器。
- 关键实读：
  - `RNR core0 GCTRL=0x01ffe701 EN=1 PC=0x159e PROF=0x16000 WAKEUP=0`；`core1 GCTRL=0x01ffe701 EN=1 PC=0x01520736 PROF=0x6000 WAKEUP=0`；`core2 PC=0x1de PROF=0xe000 WAKEUP=3` —— core1 stock image1/2 仍在跑。
  - `ring0@m1+0x3000: raw=80200000 000002a2 012da440 02a10000 | size=16 num=32->1024 widx=674 ridx=673 base=0x12da440`；`feed@m1+0x0ce0: raw=40080000 000000a1 01202180 00a20000 | size=8 num=8->512 widx=161 ridx=162 base=0x1202180`。
  - `FLOW295=0x2000`（CFE/默认值，未动），`REASON2TC0=0x3f000000`。
  - `QM g3: RNRC=0x00010201 QCFG=0x01000100 PD=0x00000c00 UPD=0x00000b80`；`QM g8: RNRC=0x00010e01 QCFG=0x010c010b PD=0x00000a00 UPD=0x00000bc0`（与 CFE stock 一致）。
  - ring0 中 673 号 desc 有效（`ptr=0x125cf80 abs=1 plen=60`），payload 为 ARP Reply（`dst=207852c97d3c src=000ec6c18841 0806 oper=2 spa=c0a80164 tpa=c0a8014d`，即路由器回给板 CFE 的 ARP Reply）。
- 结论：**CFE stock 已经把 LAN1 RX 全链路跑起来**（LAN1→BBH_RX0→q256/q268→core1 fw→ring0/feed），驱动只需作为 CPU 消费者收 ring0 并回收 feed；无需改 group/flow 或唤醒 core1。此前 m9r 覆盖 core0 不影响 core1。

## 10. m9x：RX 描述符/feed 语义 walk + TX 回归（stage3=1）

- 镜像：`work/m9-build/k618m9x.elf` md5 `a484c7449d3c737cdfc07929e6d75895`，DTB 同 m9w `e9b7439fc6ad6a69f335898d13a821fc`；cmdline `stage2=0 stage3=1`；日志 `port/owrt-test/logs/board-m9x.log`。
- 改动：新增 `bcm6858_rxprobe_walk()`（按描述符语义解析 ring0/feed 的 raw、base、widx/ridx、desc payload），每 tick 观察；保留 m9v ARP burst 做 TX 回归。
- 关键实测（与 m9w 一致，且确认推进）：ring0 widx 674→682、ridx 673 不动（无消费）；feed ridx 162→170（fw 每收一帧 +1）；`desc[673]→feed[161]`、`desc[674]→feed[162]` … `desc[681]→feed[169]`，即 **feed slot = ring0 desc idx % feed_num(512)**；tick 期间新到帧（m9v ARP Reply 8 帧 + 宿主 ARP）不断增加 desc/widx，fw 持续把 NIC 帧写入 ring0。q256/q268 TOTAL/DQMV 计数仍为 0（该寄存器窗口不反映计数，或 lane 非此 group；BBH_RX0 侧继续出帧即可）。
- TX 回归：`Stage3 TX seq8 RING result: consumed=1 slot=3 dv=0x00 ... core1 PC=0x0152022b core2 EN=1 PC=0x208 WAKEUP=3`，BBH_TX1 `SRAMPD/SRAMPKT=1 SRAMBYTE=0x3c DDRPKT=0`，与 m9v 相同。
- 结论：ring0 是单 FIFO，fw 逐帧消费 feed 槽并把 host buffer 指针写入 ring0 desc；CPU 消费 desc 后需把该 buffer 写回 feed 环（`fwi` 取自 feed WRITE_IDX，写后 +1 并回写），并将 ring0 READ_IDX +1。m9y 按此实现用户态 netdev。

## 11. m9y：netdev（RX ring0 消费 + CFE CPU_TX 发送）+ 首次 ip ping（RX 环因回收逻辑被写崩）

- 镜像：`work/m9-build/k618m9y.elf` md5 `37fa513b64ed5c6fd7500b19f7b3f1e9`；DTB 在 `k618m9y.dtb` 中把 `/chosen/bootargs` 字节级改为 `bcm6858_xrdp.stage3=3`（md5 `05c6fde6da7b3b1d6911c3e57f296b08`）；日志 `logs/board-m9y.log`；router 抓包确认宿主仅发 ARP Request。
- 驱动（`bcm6858_xrdp_main.c`）：
  - `bcm6858_hw_tx()`：复用 m9v 的 core2 MEM+0x1380 CPU_TX 8-slot ring + FPM pool4 token + BBH_TX1 SRAM PD，加 spinlock、slot 轮询（读 desc bit7 回 0 视为消费）、必要时 `RNR_REG_CPU_WAKEUP=(wk&~0xf)|3`。
  - `bcm6858_rx_consume()`：读 core1 MEM+0x3000 ring0（base 0x12da440, 1024 desc）与 +0x0ce0 feed（base 0x1202180, 512 desc）；desc 解码 ptr=w0|b4<<32、abs=b5&1、plen=(be16(b6,b7)>>2)、off=(b10&0x1f)<<2|b11>>6；`netdev_alloc_skb_ip_align`+`eth_type_trans`+`netif_rx`；回收 buffer 写回 feed。
  - `bcm6858_netdev_init()`：`alloc_etherdev` + MAC `20:78:52:c9:7d:3c` + `register_netdev`，poll work 每 3 ms；`ndo_start_xmit` 调 `bcm6858_hw_tx`（限 14..512B）；stage3=3 时跳过 m9v ARP 注入。
- 实读/行为：
  - `m9y netdev registered: eth0 mac=20:78:52:c9:7d:3c`；`RX drain at init: 1 pending descs consumed`（ring0 widx=738 ridx=737→738；feed widx=226 ridx=226）。
  - 预读：`RNR core1 PC=0x0152092a`；`ring0 w=738 r=738 base=0x12da440`；`feed w=226 r=226 base=0x1202180`；`BBH_RX ENABLE=0x3`；`FLOW295=0x2000`；`FEED_TH=8192 IC_TIMER=0 RNR_INT_CTRL=0 INT_MASK=0`。
  - 用户态：`m9y netdev eth0 opened`(3.91s) / preinit 发 6 帧（tx_pkts=6, 516B, tx_drop=2）→ `stopped`(8.02s) → procd/netifd 把 **eth0 加入 br-lan**，`reopened`(11.49s)，br-lan 默认 `192.168.1.1/24`；手工串口 `ip addr add 192.168.1.77/24 dev br-lan` 成功。
  - netdev 发送持续增加（18 frames/2452B），说明 TX ring 路径在 netdev 下工作；tx_drop=4 为 >512B 的 DHCP 等帧（已加日志）。
  - 宿主 `ping -c5 -I eth1 192.168.1.77`：100% loss，`ip neigh` INCOMPLETE；router tcpdump 抓到 3 个 `Request who-has 192.168.1.77 tell 192.168.1.100`，板无应答。
  - 板侧：`rx_pkts=0 polls=10515 events=0`，ring0 widx 始终 738、feed widx/ridx 始终 226/226 —— **RX 完全停摆**。
- 根因（m9y 关键发现）：feed ring 生产者规则写错导致环被“写崩”：
  - 初始（m9y 启动时）`feed w=225, r=226` → valid=(w-r) mod 512=511=N-1（满态，next-to-write slot 225 正是 fw 刚消费的 slot）。
  - m9y drain 时无视满态，把 buffer 写入 slot 225 并 `w++` → `w=r=226`，fw 将 w==r 视为 **empty**，RX 永久停止（之后无任何新 desc）。
  - 正确规则：`(w+1)%N == r` 时不得写 W；应把释放的 buffer 暂存（hold），等 fw 消费推进 r 后再回写；这样 valid 在 N-2/N-1 间摆动。m9z 按此修复。

## 12. m9z：修复 feed 环生产规则 → RX 恢复 → netdev 回 ARP/ICMP，宿主 ping 5/5 通（验收通过）

- 镜像：`work/m9-build/k618m9z.elf` md5 `af2426b025e7b14e19d23a5ed07973fe`；DTB `k618m9z.dtb` md5 `05c6fde6da7b3b1d6911c3e57f296b08`（bootargs `bcm6858_xrdp.stage3=3`）；完整串口日志 `port/owrt-test/logs/board-m9z-full-serial.log`（p125 截断版 `board-m9z.log` 只到 ~145s）；宿主抓包 `port/owrt-test/logs/m9z-router-eth1-cap.log`。
- 改动（相对 m9y）：
  - feed 环生产者规则：新增 `bcm6858_feed_put()` / `bcm6858_feed_flush()`；flush 读 `fd+12` 得 fw 消费读指针 `fri`，仅当 `(fwi+1)%fnum != fri` 才写下一槽并推进 `fd+6` 的 W，否则把释放的 host buffer（5 字节指针）缓存在 `priv->rx_hold[16][5]`，下次 poll 再试；consume 每处理一帧先入 hold 再 flush。修复 m9y “W==R 被 fw 视为空环”导致的 RX 停摆。
  - tick 精简：`stage3>=3` 时每 2 s 只打一行 `m9y TICK core1 PC=.. ring0 w=.. r=.. feed w=.. r=.. hold=.. rx=.. tx=.. drop=.. polls=.. ev=.. err=..`（`pre`/debugfs `ondemand` 仍全量）；`ndo_start_xmit` 前 8 次丢包打印原因。
- 启动/运行实读：
  - `m9y netdev registered: eth0 mac=20:78:52:c9:7d:3c`；`m9y RX drain at init: 2 pending descs consumed (rc/err=0)`。
  - 稳态 ring0 `w=739 r=739`、feed `w=226 r=227 hold=1` → valid=(W-R) mod 512 =511=N-1 满态且未崩（hold=1 等待 fw 消费推进 R）。
  - 串口 `ip addr add 192.168.1.77/24 dev br-lan`（br-lan 已有 192.168.1.1/24，eth0 已被 netifd 加入 br-lan）。
  - 宿主 `ping -c5 -W2 -I eth1 192.168.1.77`：**5 transmitted, 5 received, 0% packet loss**（16.4–77.7 ms）；`ip neigh` 变 `20:78:52:c9:7d:3c REACHABLE`。
  - 宿主 tcpdump：先 `Request who-has 192.168.1.77 tell 192.168.1.100` → 板 `20:78:52:c9:7d:3c > 00:0e:c6:c1:88:41 ARP Reply 192.168.1.77 is-at 20:78:52:c9:7d:3c (60 B)` → 5× ICMP Echo Request/Reply 98 B。
  - 板侧 dmesg：`m9y RX[3]: ridx=741 plen=60 type=0x0806`（ARP Request 入 ring0）`RX[4..8]: ridx=742..746 plen=98 type=0x0800`（ICMP）`RX[9]: ridx=747 plen=60 type=0x0806`；之后 20 包 `ping -c 20 -s 100` 亦 **20/20, 0% loss**（9.9–24.9 ms）。
  - debugfs `bcm6858_rx_state`（ondemand，228 s）：`M9Y netdev=eth0 rx_pkts=31 rx_bytes=3690 tx_pkts=46 tx_bytes=5908 tx_drop=4 rx_drop=0 rx_drained=33 polls=10446 events=31 errs=0`；`WALK ring0 base=0x012da440 num=1024 widx=770 ridx=770 | feed base=0x01202180 num=512 widx=257 ridx=258`；QM g3=`0x00010201/0x01000100/0x00000c00/0x00000b80`、g8=`0x00010e01/0x010c010b/0x00000a00/0x00000bc0`；q256/q268 TOTAL+DCQMV 全 0；`DQM tok=291 push=82200 pop=82200`；UBUS ISR/ISM/IER/ITR 全 0（无中断路径，纯 poll 驱动）。
- 结论：LAN1（XLMAC1/port9 对应 `eth0`→`br-lan`）RX+TX 双向通，宿主 ping 192.168.1.77 验收通过（5/5，0% loss）。剩余限制：TX 帧限制 ≤512 B（tx_drop=4 为 DHCP 等大帧）；无 GIC_SPI 128 中断、纯 poll（3 ms）；br-lan 默认 192.168.1.1 与 .77 并存是手工添加，脚本/overlay 尚未固化。

## 13. m9z2 / m9z2b / m9z2c：重编后 TX 偶发失败（DQM push 增、pop 停，BBH_TX1 不排空）

- m9z2：`cd work/m9-build/owrt-crysister && FAKEROOTDONTTRYCHOWN=1 make -j24 V=s` 仅重编 `init/version.o`、重生成 initramfs cpio、重链接 vmlinux；产物 `work/m9-build/k618m9z2.elf` md5 `4b88b610d3b3d7fb69830d11d93f1864`（banner `Mon Dec 28 17:03:10 2026`），DTB 与 m9z 相同 `k618m9z2.dtb` md5 `05c6fde6da7b3b1d6911c3e57f296b08`。与 m9z.elf 的差异解析：内核代码完全相同，仅 build timestamp 字符串 2 处、GNU build-id、initramfs 835 个文件的 mtime 及 7 个 apk 元数据文件（`etc/apk/world` base-files 版本 `dead9490`→`17251f96`、`etc/openwrt_version`、`etc/openwrt_release`、`banner`、`usr/lib/os-release`、`lib/apk/db/installed`、`scripts.tar.gz`）。
- m9z2 上板（01:09，TAG=m9z2，DTB=k618m9z2.dtb，ELF=k618m9z2.elf）：启动、netdev、RX 均正常；旧 `k618m9z.elf` 此前同配置在本机工作，但本轮 TX 线上无帧。295 s debugfs ondemand：`DQM push=82167 pop=82148`（lag 19，boot pre 时 `push=pop=82092`）；`M9Y netdev=eth0 rx_pkts=19 tx_pkts=37 tx_drop=4 polls=13588 events=19 errs=0`；ring0 `w=r=758`、feed `w=245 r=246`。
- m9z2b（01:16，reboot 同 m9z2）：pre `DQM push=pop=82090`、ring0 `w=r=738`、feed `w=225 r=226`；`m9y TICK` tx=3@5.5 s；TX 仍失败。
- m9z2c（01:27，TAG=m9z2c，ELF 用回旧 `k618m9z.elf`，DTB `k618m9z.dtb`；banner 确认 `Sun Dec 27 19:27:40`）：启动后 `ip addr add 192.168.1.77/24 dev br-lan`，板 `ping -c3 -W1 192.168.1.100` 100% loss、宿主 tcpdump 0 帧；375 s `DQM push=82138 pop=82132`、386 s `push=82147 pop=82138`（lag 在 ping 过程中持续增大）；`rx_pkts=15 tx_pkts=27`。完整失败时会话见 `/mnt/c/temp/serial.old.log`。
- 失败签名（三次一致）：core2 fw 正常消费 TX ring 描述符（`tx_pkts` 增加，无 `m9y TX` 错误日志），DQM push 增加而 pop 停在 boot 值附近 → **BBH_TX1 未从 DQM 取包**，LAN1 线上无任何帧；RX 路径不受影响（`rx_pkts` 随宿主 ARP 增长）。各 boot 的 Stage3 pre/after 打印（BBH_TX1 `RNRCFG_1=0x545 RNRCFG_2=0x503a9 DMACFG=0 PDBASE=0x90000 PDSIZE=0x80008 DFIFO=0x12047c5e DDRCFG=0x20200001 BBROUTE=0`、XLMAC1 `CTRL=0x5003 MODE=0x20 TX_CTRL=0x1100000c810 RX_CTRL=0x2400 RX_MAX=0x5f2 SA=0x207852c97d3c`、LPORT_CNTRL=0x210、MAB0=0x1010/0x11131）完全相同；boot 前的 DQM/ring0 初值（82090/738 与 82092/739）与成败不严格相关（m9z2 为 82092/739 仍失败）。

## 14. m9z3：同镜像重启恢复 → 再次验收通过；确认同 ELF 偶发 boot 态 TX 停摆

- 镜像：`TAG=m9z3 DTB=k618m9z.dtb ELF=k618m9z.elf`（旧 ELF md5 `af2426b025e7b14e19d23a5ed07973fe`，DTB md5 `05c6fde6da7b3b1d6911c3e57f296b08`）；p125 虽返回 booted=False（提示符检测超时），但板实际启动完成、串口可操作。日志：`port/owrt-test/logs/board-m9z3.log`、完整会话 `board-m9z3-full-serial.log`；宿主抓包 `board-m9z3-router-eth1-cap.log`、清洁 ARP 抓包 `board-m9z3-router-eth1-arp-cap.log`。
- 串口 `ip addr add 192.168.1.77/24 dev br-lan` 后：
  - 板 `ping -c3 -W2 -I 192.168.1.77 192.168.1.100` → 3/3，0% loss（11.5/24.9/41.8 ms）。
  - 宿主 `ping -c5 -W2 -I eth1 192.168.1.77` → **5 transmitted, 5 received, 0% packet loss**（9.0–20.1 ms）；再 `ping -c20` → 20/20，0% loss（2.1–14.9 ms）。
  - 宿主 `ip neigh del 192.168.1.77 dev eth1` 后 ping：抓包先 `Request who-has 192.168.1.77 tell 192.168.1.100` → 板 `20:78:52:c9:7d:3c > 00:0e:c6:c1:88:41 ethertype ARP (0x0806), length 60: Reply 192.168.1.77 is-at 20:78:52:c9:7d:3c` → 5× ICMP Echo Request/Reply（98 B）；`ip neigh` 变 `20:78:52:c9:7d:3c REACHABLE`。
  - 板侧 372 s ondemand：`M9Y netdev=eth0 rx_pkts=47 rx_bytes=4150 tx_pkts=59 tx_bytes=6134 tx_drop=4 rx_drop=0 rx_drained=48 polls=18148 events=47 errs=0`；`ring0 widx=786 ridx=786`、`feed w=273 r=274`；`DQM push=82245 pop=82245`（平衡）；`FLOW295=0x2000`（未改）；`QM g3/g8` 与 `q256/q268` 读数较 m9z 无变化（q256/q268 TOTAL 仍读 0，不影响收包）；UBUS ISR/ITR 全 0。
- 结论：同一 `k618m9z.elf` 在 00:56（m9z）、01:48（m9z3）两次 boot 工作，在 01:27（m9z2c）boot 失败 → **TX 失败为 boot 态相关的偶发问题（非 ELF/initramfs 差异、非 RX/netdev 代码）**；本次验收标准已达成。排查建议：在 `bcm6858_hw_tx` 后检测 DQM push/pop 差值，若增长则 dump BBH_TX1 全寄存器（0x0..0x60、0x400..0x50c、0x700 DBG、0xb4 DBGSEL）与 QM q257 计数，或检查 probe 早期 BBH_TX1 时钟/复位（CLKGATE/RC_QUAD）状态并考虑重启后重配 RNRCFG/DMACFG/BBROUTE（当前仅依赖 CFE 设置）。

## 15. m9z4：TX 停摆两型（Type A / Type B）与 DQM/BBH_TX1 对照

- 镜像：`k618m9z4.elf` md5 `07af4ac02c1959290e12c327caba4279`（DTB `05c6fde6da7b3b1d6911c3e57f296b08`，此后所有 TAG 的 DTB 未变）。
- 驱动诊断：2 s 周期 TICK（core2 PC、DQM tok/push/pop/irq/msk、BBH_TX1 DBG 0x700..0x73c、core0/1/2 PC）；`ondemand` 全量 dump；`M9W10` 之前无 watchdog。
- 结论：TX 停摆分两型：
  - **Type A**：boot 时 `Stage3 BPCM QUAD0 read/write failed rc=-16`（PMBM START 位未清）→ `RC_QUAD ready mask=0xe` → `S2-5 RNR_QUAD0 skipped` + `Stage3 RNR CFG_DDR_CFG q0c0/1/2: 0x002000f0->0x00200380` 跳过 → core2 不消费 CPU_TX ring（`TX[skb] consumed=0/skip=8`）。好 boot：mask=0xf、S2-5 与 CFG_DDR_CFG 执行。
  - **Type B**：首个 post-idle TX 后 `BTx1 DBG SRAMPD=1 SRAMPKT=1 SRAMBYTE=0`，BBH_TX1 不再产出；`QMD PDFPTR` 停在 `WR=8 RD=0`；DQM push 继续增长而 pop 冻结（`hd` 110392 不动、`tl` 110408→110464）；TX 描述符均 `consumed=1`（core2 正常）。core2 PC 恒定（0x1b7），未死。
- 定量对照：好 boot DQM push 增量 = **TX 数 + 2×RX 数**（如 37 TX + 23 RX → push 82132→82175 = 43）；坏 boot b1：base `push=pop=82092`，79 s `push=82128 pop=82122`（push 增 36、pop 增 30），261 s `push=82156 pop=82138`（pop 已停，push 青春增 28）。
- 结构核实（CFE 源）：`RDD_PROCESSING_TX_DESCRIPTOR_DTS`（16 B，BE 位域）、`CFE rdd_cpu_tx_ring.c`（8 slot 轮转、memset 清描述符、逐字段写、VALID 最后、等 valid 清、无 CPU_WAKEUP 写）、`rdd_init.c` 仅初始化时 `ag_drv_rnr_regs_cfg_cpu_wakeup_set(core2, 3)`；QM 组配置 `data_path_init.c`：group0（q160–255）`RNRC=0x00010100`（bb0/task1/en）、`QCFG=0x00ff00a0`（160..255）、`PD=0x0`（IMAGE_0_DS_TM_PD_FIFO_TABLE，2→? entries）、`UPD=0x2a40`（IMAGE_0_UPDATE_FIFO_TABLE，8 entries）。

## 16. m9z5：完整诊断 dump + debugfs 写命令；首次复现 Type B 并取到现场

- 镜像：`k618m9z5.elf` md5 `cea3c410647d95686a256a13ef1c0fc7`。
- 驱动改动（仅诊断）：
  - 每 2 s `M9Z5 TICK`（core0/2 PC/WK、DQM push/pop/tok、BTx1 SRAMPD/PKT/BYTE、ka_sent）；`ondemand` 全量 dump：QM 全局寄存器、`M9Z5` 分块、q161/256/257/267/268/269 的 QCTX/PDFPTR/TV/DQMS/HD/TL/SZ/CFGA/CFGB/TOK、FULL/NOTEMPTY/POPRDY 各 8 word、UPD_FIFO_PTR[0..15]、RNR c0..c2 全套、RNR MEM g0 PD@0x0 与 UPD@0x2a40 前 8 word。
  - debugfs 写命令：`qw <off> <val>`（QM 写）、`dw`（DQM）、`bw`（BBH_TX）、`mw <core> <off> <val>`（RNR MEM 写）、`rw`（RNR REG 写）、`wake <core> <task>`（RNR+CPU_WAKEUP）、`btxrst [bits]`（BBH_TX+0xb0 写 `bits|0x7fff` 或指定 bits）。
  - `bcm6858_hw_tx` 加逐帧日志 `m9y TX[skb] len=%u slot=%u consumed=%d ...`。
- 结果：run1 `1/1 OK`（交互式）；run2 `3/3 OK`；run3（m9z5b）`3/4 OK`（t1 FAIL 为 Type B）。→ 共 7/8 OK。
- m9z5 失败首例 t1（03:40）：首个 post-idle TX 为 ARP 请求 60 B @26.15 s → 之后 `SRAMPD=1 SRAMPKT=1 SRAMBYTE=0`、`QMD PDFPTR=0x00000008`（WR=8 RD=0）、`TV=6/474`、`DQMS=0x0003fff0`、`hd=110392`、`tl=110408→110464`、`DQM push=82124 pop=82120`；`wake/qmen/qcfgb/grp0/wk1c2` 全部实验 FAIL。
- 关键新读数：好 boot 的 q161 `PDFPTR` 停在 `0x808`（WR=RD 平衡）、DQM `hd==tl`（好 boot 空闲时 `DQMS=0x00040000`、`TV=0/0`、`NOTEMPTY=0`、`POPRDY=0`）；q161 的 DQM token 队列（`hd/tl`，如 110392/110408）与 QM PDFIFO 指针一致反映“有 PD 排队未消费”。

## 17. m9z5b（m9z5 第 3 轮）：3/4 OK

- 同 ELF `k618m9z5.elf`；4 次冷启：t1 FAIL（Type B，见 §16），t2/t3/t4 OK（各 ping #1/#2/#3 全 OK）。结论：Type B 约 25% 概率。

## 18. m9z6：hw_tx 改为 VALID-last + 逐帧日志；Type A 复现、Type B 未复现

- 镜像：`k618m9z6.elf` md5 `9f734e916c9e01c32c0502cd13b70df9`。
- 驱动改动：`bcm6858_hw_tx` 改写成 CFE 风格“先写 body（w2/w3/w1）+ wmb，再写 w0（VALID）”，仍轮询 consumed（400×5us）+ 超时唤醒 core2（CPU_WAKEUP=3）。加 TX 逐帧日志（`m9y TX[skb]`，正常路径只打印前 48 条）。
- 结果：`1/2 OK`。t1 OK（首个 post-idle TX 为 IPv6 RA 174 B @29.28 s，`SRAMBYTE=174` 正常；45 s ping 5/5）；t2 FAIL 为 **Type A**（BPCM QUAD0 rc=-16、mask=0xe、S2-5 与 CFG_DDR_CFG 跳过、TX `consumed=0/skip=8`）。
- 结论：VALID-last 对 Type B 无直接证据（2 次里 0 次复现）；Type A 仍存在（50%）。

## 19. m9z7：修 Type A（BPCM 重试/强制 ready）+ btxrst；Type B 反而 3/4 失败

- 镜像：`k618m9z7.elf` md5 `81c3bb5eaec64de1a4b39e8ea143b773`（kernel.bin md5 `1334998f0cdcdae4b3e558e8fd5a341d`）。
- 驱动改动：
  - `bcm6858_bpcm_xfer`：等 START 清除 2000×2 us，失败重试 3 次（替代原 `-EBUSY` 立即返回）。
  - `bcm6858_stage3_quad_prepare`：BPCM 失败重试 5 次；之后扫 4 quad×4 core `GLOBAL_CTRL` EN 位，把仍置 EN 的 quad 补进 ready 掩码。
  - `CFG_DDR_CFG` 循环去掉 `quad_ready` 门控：对 EN/ready 的核写 0x00200380 并读回（失败重试一次）。
  - `btx_dump` 加 `[0xb0..] TXRSTCMD/DBGSEL/CLK_GATE`；debugfs 新增 `btxrst [bits]`（默认 0x7fff）。
- 结果：`1/4 OK`。t1/t2/t3 FAIL 全为 **Type B 式停摆**（mask=0xf、S2-5/CFG_DDR_CFG 均执行，无 Type A）；t4 OK。
  - t1 细节：首个 post-idle TX 60 B ARP @26.5 s（slot3）→ tick 26.56 `SRAMPD=1 SRAMPKT=1 SRAMBYTE=0`；`QMD q161 PDFPTR=0x00000008`、`TV=6/474 DV=4/354 DQMS=0x0003fff0 hd=110392 tl=110408`；`push=82108→82203` 增、`pop` 冻在 `82108→82128`；`TX[skb]` 均 `consumed=1`；RX 正常持续收 98 B ICMP echo；所有实验（wake01/qmen/qcfgb/grp0/wk1c2/btxrst）FAIL。
  - t2/t3 同签名（t3 tick 15.83 s 起 push 82156 pop 82144）。
- 结论：Type A 已消（4/4 mask=0xf）；但 Type B 频率升高 → 怀疑某改动使停摆更易出现（或纯随机 1/4 vs 3/4 波动，样本小）。

## 20. m9w8：200 ms keepalive（`ka_work`）→ 0/4 OK

- 镜像：`k618m9w8.elf` md5 `8f420ed5f8c58a269e6a485ba9fb7e03`。
- 驱动改动：新增 `ka_work`（delayed work，200 ms 周期发送 60 B 广播帧：dst `ff:ff:ff:ff:ff:ff`、type 0x88b5、payload "M9KA"），走同一 `hw_tx`；KTICK 日志 `m9w8 KTICK ka_sent=%lu ka_bad=%lu`。
- 结果：`0/4 OK`（4 次 boot 全部在 ping #1 前/时出现 Type B 停摆）。t1：boot 15 帧 early TX（4.4–5.6 s）全 OK，停摆发生在 26.5 s 之后的首个 ping 帧（ka 期间也停摆）。
- 关键：ka 帧连续 200 ms 心跳并未避免停摆 → “首次 post-idle TX”不是唯一触发条件。

## 21. m9w9：发现 FPM pool4 实际 256 B → hw_tx 改用 8×2048 DDR 缓冲

- 镜像：`k618m9w9.elf` md5 `9a7876911d79aebe371038b8dd7f64b1`（kernel.bin md5 `d384e038edf1f5451936633f4c0e548e`）。
- 发现：`Stage2 S2-6b FPM alloc POOL4=0x80d5c100 valid=1 ddr_pool=0 idx=0xd5c size=0x100` → **pool4 token = 256 B**（`FPM_POOL1_CFG1=0x01000000` → `FPM_BUF_SIZE_1=256`，`FPM_BUF_SIZE_0=512`、默认 512）。原驱动 `paddr = fpm_phys + bn*512` 与实际 256 B 不符（flen>256 会写越界）。
- 驱动改动：
  - `struct bcm6858_xrdp` 加 `tx_buf[8]`/`tx_buf_pa[8]`；`bcm6858_netdev_init` 分配 8×2048 kmalloc + `virt_to_phys`（失败则全释放、回退 FPM），打印 `m9w9: tx_buf 8x2048 DDR pa=..`。
  - `bcm6858_hw_tx`：优先用 slot 对应 DDR 缓冲（`abs0=paddr&0x3ffff`、`abs1=paddr>>18`）；FPM 路径仅作回退且步长 256；保留 VALID-last、consumed 轮询、超时唤醒。
  - legacy `bcm6858_stage3_send_arp` / `s2_6b` 的 `bn*512` 步长改 `bn*256`。
- 结果：`2/4 OK`（t1 FAIL @~12.5 s、t2 FAIL、t3 OK、t4 OK）。
- 好/坏 boot 状态对比（m9w9）：好 boot 的 q161 `PDFPTR` 在 rest/active 间取值 `0x808`/`0x909`/`0x101`/`0x000`，总是 WR==RD；坏 boot 在停摆后变 `0x00000008`（WR=8 RD=0）不再恢复；两种 boot 的 QM group0 配置、BBH_TX1 寄存器、FPM_GLOBAL_CFG、RNR c0/c1/c2 全同。

## 22. m9w10：快速锚死检测（watchdog）+ 状态/QM/DSTM 健康 dump；2/4 OK，停摆定位到 DS_TM 侧

- 镜像：`k618m9w10.elf` md5 `c0a16ffe07660f86172f79172e513f2e`（kernel.bin md5 `839c8c06d5e112419bc7a26f37b8acf5`）。
- 驱动改动：`ka_work` 加 wedge watchdog（每 200 ms 采样 DQM push/pop：`push!=prev && pop==prev` 计 stall，≥5 判 frozen → 打 `M9W10 WEDGE` + `stats/qm_health/dstm/m9z5_dump/btx_dump`，冻结期停发 ka；pop 恢复打 `UNWEDGE`）；`stats`、`wdump` 两个 debugfs 命令（`M9W10 STAT`、`QM HEALTH`、`DSTM` 表逐行 dump）。
- 结果：`2/4 OK`（t1 FAIL、t2 OK、t3 FAIL、t4 OK）。停摆检测提前到 200 ms 内；t1 在 14.65 s（netifd 重开 eth0 突发 12.74–14.18 s 9 帧之后），t3 在 15.3/15.8 s。
- **停摆现场（t1，14.65 s）**：
  - `M9W10 WEDGE push=82138 pop=82133 stall=5`；c0 PC=0x1b1（好 boot 空闲 0x115/0x13c）；core0 PC 随 tick 扫 0x310/0x46f/0x66a/0xcb2/0xe11 → **core0 runner 在忙循环而非 halt**；core2 PC=0x1b7 恒定；c1（RX）正常。
  - DQM：`q161 PDFPTR=0x00000901`（WR=9 RD=1？）、`TV=37/2646`、`DQMS=0x0003ff70`、`hd=110484 tl=110628`、`NOTEMPTY=2`、`POPRDY=2`（**QM 认为 q161 可弹但 DQM pop 不增**）；`UPD_FIFO_PTR[0]=0x00020b05`（g0 WR=0x10b=267 RD=5，mod 8 相等）、g3/g8 同样平衡。
  - `M9W10 WEDGE` QM 健康：`GEN=0x02060000 FPMCTL=0x00100100 DDRBYTE=0/0x18000/0x1c000/0x20000 DDRPD=0x00786000 QMPD=0x0000fa00 FPMBASE=0x00380000 DDTSOP=0x00120000`；`ISR=0x00000400 ISM=0 IER=0 ITR=0`；计数器：`l1=40/2894 copy=0 agg=30/1914`；FIFO 状态：`fpm0..3=0x00020040 rmt/ndout/preCM/cmrd/cmwr/cmin/bb0o/bb1o/bb1i/egrD/egrRR=0x00010000`（**空**）；STAT `in=0x00028600 cm=0x88000000 fpf=0x0000001e`，全部 drop 计数 0（**无拥塞/无丢弃**）。
  - DSTM（core0 MEM）：0x0000 PD FIFO 与 0x2a40 UPD 表全 0；0x1800 调度队列：e0..e6=`0x01040410/0x01010130/0x01020210/0x01030310/0x01000010/0x01050510/0x01060610`；0x1d40[2]=0x0000000a；0x2a28 `BBH_TX_QUEUE_ID_TABLE[0]=0x002c0300`（非 0）；0x2af0=0x38/0x2af8=0x2。
  - 实验（qw 改 QM、qcfg、grp dis/en、wake、btxrst）全部 FAIL；qw 写 QM_PDFIFO_PTR 读回不变（只读）；btxrst 后 PDFPTR 0x109→0x008 但仍停摆。
- **好 boot 对照（t4，110 s 与 806 s wdump）**：`push=pop=82649→86044`、`q161 PDFPTR=0x909/0x808`、`TV=0/0`、`DQMS=0x40000`、`hd==tl`（112412/125872）、`NOTEMPTY=POPRDY=0`、`UPD0=0x20703/0xc06`、`c0 PC=0x13c`、`wedge=0 stall=0 frozen=0 ka_sent=…`；DSTM 0x1800：e1=`0x01010110`（本停摆 e1=`0x01010130`，**byte0 bit5=1**）；0x2a28=0（停摆 0x002c0300）；其余（2af0/2af8、0x2ac0、0x1400、0x2a00、0x1d40 计数等）一致。
- 结构核对：`RDD_SCHEDULING_QUEUE_DESCRIPTOR_DTS`（LE：byte0 bit7 rate_limit_enable、bit6 block_type、**bit5 prefetch_pd**、bit4 enable；byte1 bbh_queue_index[5:0]；byte2 scheduler_index；byte3 queue_bit_mask；byte4 rate_limiter_index；byte5 quantum_number；u16@6 deficit_counter）；`RDD_BBH_TX_QUEUE_ID_ENTRY_DTS`（4 B：queue:8 于 byte3，bytes_in_bbh:24 于 bits[31:8]）。CFE host 代码无写 `prefetch_pd` 之处（只有 runner fw 会改），且 live 在好 boot 写 `mw 0 1808 0x01010130` 后 35 s 仍全正常、runner 也未清读 → **该差异不能证明因果**（多为 runner 内部状态痕迹）。
- 现场补测（好 boot 806 s）：宿主 `ping -c5` 5/5；板 10 个并发 ping 突发（push 86329→86440，pop 同步）全部弹出、`wedge=0` → **健康状态下突发 TX 不触发停摆**；停摆只在 boot 后流建立初期（约 12–15 s 或首个 ping 帧）出现，呈 ~50% 随机。
- 统计：m9z5 7/8 OK；m9z6 1/2；m9z7 1/4；m9w8 0/4；m9w9 2/4；m9w10 2/4。

## 23. 结论（m9w10 后）与下一步

- RX/netdev/回包链路稳定：宿主 `ping -c5 -W2 -I eth1 192.168.1.77` 在每次“好 boot”均 5/5、0% loss；好 boot 持续在线 >800 s、多次 ping 与并发突发正常；板侧计数器（`eth0 rx/tx`、ring0/feed、q256/q268、DQM push==pop、PDFPTR WR==RD）全程健康。
- TX 停摆（P0）仍存在：**Type A 已修**（m9z7 起 BPCM 重试+强制 ready，4/4 mask=0xf）；**Type B/DS_TM 停摆** 未修，各版概率约 50%（m9z6~m9z7 与 m9w8/m9w9/m9w10 观测：Type B 在各 TAG 均出现）。最新定位：停摆时 core2 正常消费 ring、DQM push 正常增长，但 **DQM q161 pop 冻结（QM 标 POPRDY 但不弹）、QM PDFIFO 指针不平衡（RD 不跟 WR）、core0（image0 DS_TM/update-fifo 线程）进入忙循环**；QM/BBH_TX1 无拥塞/无丢包/无 FIFO 积压、无寄存器异常；唯一静态差异是 DSTM 0x1800 entry1 的 prefetch_pd 与 0x2a28 队列 ID 表（未证实因果）。
- 已试且无效的复苏手段：`wake`（core0/1/2 各 task）、QM 队列使能重写、QM 组配置重写、QM PDFIFO 指针写（只读）、`btxrst`（0xb0 TXRSTCMD 7fff，只清 BBH_TX 侧状态，PDFPTR 从 0x109→0x008 后仍停摆）。
- 尚需深挖的方向：
  1. runner core0（image0）反汇编/探针：停摆时 PC 采样 0x1b1..0x1fed 忙循环；需要 CFE runner fw bin 的 ISA 解码/跟踪来确认它在等什么（疑似热路径自旋或异常陷阱）；RNR 是否有软复位 core0 而不动 core1/2 的机制（REG 寄存器未找到 restart）。
  2. 排查是否存在硬件竞态（如 DQM 与 QM PDFIFO 的并发更新、update-fifo 写指针同步）：driver 侧无从触发，需在 CFE 侧/参考 Linux SDK 中对照 DS_TM/QM group 初始化（本板 CFE `data_path_init.c` 的 DS_TM group0 参数与 stock 一致）。
  3. 若无法根治：可尝试工程缓解（对 hw_tx 加同步等待 DQM pop/限速、或 boot 后预热策略），但 m9w8 的 200 ms keepalive 并未降低失败率，缓解前景不乐观。
- 最终状态：m9w10 t4 好 boot 上完成验收（宿主 ping 5/5、10 并发突发正常、`push=pop=86440`），随后 `hap.py off` → `off -> OK`（07:28）。残留串口 archiver 进程已停止。驱动未 commit/push。

## 24. m9w11：core0 现场取证（halt+真 CNTXT/MEM dump）+ 逐个 TX 唤醒尝试；0/1

- 镜像：`k618m9w11.elf` md5 `90caad2c98705663f7889a3cbb2c42b9`。
- 驱动改动：新增 `bcm6858_c0_halt/c0_dump/c0_fix1`（wedge 时清 GLOBAL_CTRL.EN 停 core0 → 读真 CNTXT/MEM/DSTM 表 → 回写快照+EN=1；`c0_fix1` 写 CPU_WAKEUP task0..5 并等 50 ms）、debugfs `c0dump`/`c0fix1`；`hw_tx` 每次 TX 后写 core0 CPU_WAKEUP=t（按 slot 轮转 task）尝试驱赶 DS_TM。snapshot 存 boot 后 CNTXT（6×9 words）+ DSTM/BBH 相关 147 words。
- 结果：trial 1 FAIL（0/1）。
- 停摆取证（t1，~16.2 s，早于 ping #1）：
  - wedge 时 `push=82141 pop=82132`、q161 `PDFPTR=0x901`、`c0[WK=0 PC=0x1d8]`。
  - **真 CNTXT**：`t1 r16=054c0000`（=image0 `update_fifo_read`0x54c<<16）、`t2 r16=045c0000`（flush_task 0x45C）、`t5..t10 r16=01780000`（tx_task 0x178）；与 CFE `rdd_init.c` 配置一致 → 说明读取/装载正确。
  - DSTM `0x1808=0x01010130`（prefetch_pd 位置 1）、`0x2a28=0x005a0300`（BBH_TX_QUEUE_ID `bytes_in_bbh=0x5a,queue=0`）、`0x2a40..` UPD 表全 0、`0x1d40[2]=0x0a`。
  - 每个 TX 后唤醒 core0 各 task：**无效**（wedge 继续发生，fix 计数 4 次用尽；t2..t5 连续 wedge）。
  - 54 s 后再次 halt dump：CNTXT 与 wedge 时逐字相同 → **core0 上下文未被破坏**。
- 结论：停摆并非 core0 上下文丢失；据此设计 m9w12 的「整态快照回写」实验。

## 25. m9w12：runner 全态快照/回写 + prewarm + TX 串行化；0/1

- 镜像：`k618m9w12.elf` md5 `1e5017cd485fc02c5f4a533c0c229788`（kernel.bin md5 `0448417e1827805edd2b9a1de39e8e57`，DTB 不变）。
- 驱动改动：
  - boot 时（netdev_init）`c0_snapshot`：记 6 线程 CNTXT（9 words）+ 147 个 MEM 表字（DSTM 0x1800/0x1d40/0x1e00/0x2a24..0x2a5c/0x2a60..0x2c3c、BBH_TX 相关）；`c0_prewarm`（等 `IDLE=1 && THR=5 && PC==0x115`，最多 20 ms）在 boot/open 时各调一次。
  - watchdog 交替：第 1/3/5 次 `c0_restore`（CNTXT+表回写+EN=1），第 2/4/6 次 `c0_fix1`；最多 6 次。
  - `hw_tx` 串行化：写 ring 前等 DQM push==pop 排空（4000×5 µs）；`consumed` 后等 `pop>=p0+1`（4000×5 µs）；日志加 `ser=`。
- 结果：trial 1 FAIL（0/1）。
- 现象：
  - 快照：`t1 r16=054c0000 t2=045c0000 t5=01780000 1808=01010110`；prewarm 3 次全部 TIMEOUT：`IDLE=1 THR=5` 但 `PC=0x139f/0x117f/0x1fb`（**PC==0x115 判据过严**：好 boot 空闲 PC 也可能在其它值或个人采样相位不同）。
  - 停摆点：eth0 open 15.84 s，TX 15.91–17.58 s（170/86/86/170/90/342/90/190/190）；~18.8 s 检测 `wedge=1`：`push=82136 pop=82131 PDFPTR=0x901 TV=7/680 DQMS=0x0003ffec hd=110484 tl=110504 NOTEMPTY=POPRDY=2 UPD0=0x00020b05 c0[WK=0 PC=0x1d8]`；此前 12.57/14.73 s tick 采样 `c0 PC=0x274/0x3d3`（tx_task 区，接口 down 期间 core0 已在跑 task），好 boot 对照为 0x115。
  - **回写快照无效**：20.08 s `postrestore`: `PDFPTR=0x901 TV=7/680 pop=82131`（与 wedge 相同），随后 6 次 restore/fix 后仍停摆；仅出现慢速 UNWEDGE（40.7/78.9/117.1/144.1/155.2 s，pop +2/+10/+12/+10/+2）。
  - wedge 后 core0 PC 统计：42 个 tick 在 0x177（tx_task 入口 0x178 前一字），而好 boot 76 tick 全为 0x115。
  - runner image0 标签（`XRDP_CFE/drivers/rdd/rdd_runner_0_labels.h`）：`tx_task_wakeup_request=0x178`、`flush_task=0x45C`、`update_fifo_read=0x548`、`scheduling_update_status=0x2C8`、`scheduling_action_not_valid=0x350`、`basic_scheduler_update_dwrr=0x44C`、`initialization_task=0x18` → 停摆时 core0 正循环在 **tx_task（DS_TM 发送调度线程）** 内；楔死点不在"唤醒丢失"，而是 tx_task 循环不出（或反复被唤醒）且 DQM 不 pop。
- 结论：**停摆状态落在 QM/DQM/BBH 硬件或 runner 不随快照恢复的运行流中**（CNTXT+MEM 完美回写都无济于事）；下一步只能反汇编 image0 runner fw / 或找 QM 侧状态位（DQM/QM 内部 FIFO/credit）做硬复位；缓解方案（200 ms keepalive、DDR TX 缓冲、VALID-last、prewarm、串行化）均无效。


## 26. m9w13：Type B 修复实验 Top1a→Top1b（EN 软重启 + wake / 全量快照回写）；冷启 1/4（1 好 3 坏）

- 镜像：`k618m9w13.elf` md5 `08f5fc956a68df357ad3cb6e6c9802e5`（28004360 B）；kernel.bin md5 `dc04ea9a6e3a7759816ad6c67067032f`；DTB `05c6fde6da7b3b1d6911c3e57f296b08`（不变）。
- 驱动改动（files-6.18 与 build_dir 同步）：
  - debugfs 新命令：`fix`（aux → Top1a → 无效再 Top1b → aux）、`top1a`、`top1b`、`en`、`wake`、`aux`（只读快照）。
  - `bcm6858_c0_aux()`：quad0 `+0x50 BKPT_CFG/+0x58 BKPT_STS/+0x70 CFG/+0x570 PWRSAVE/+0x574 PWRSTS`、core0 `SCH_CFG/INT_CTRL/INT_MASK/GCTRL/WAKE/PC/PROF`、MEM `1808/2a24/2a28/2a2c/2a40/2a80/2a84/2a94/2a98/2c00`、`UPD0/PDFPTR161/DQM push/pop/hd/tl/NE2/PRDY2`；`BKPT_CFG` 等读出 `deadbeef`（6858 未实现）。
  - Top1a：c0 `GLOBAL_CTRL=0x01ffe700` → 轮询 `PROFILING_STS.BIT13(IDLE)=1` → `0x01ffe701` → 依次写 `CFG_CPU_WAKEUP`(0x04) task 1/2/4/5（各 udelay 1 ms）→ 5 s `POP WATCH`（判据过宽：pop 变化即 "RECOVERED"）。
  - Top1b：复用 `c0_restore`（halt→6 线程 CNTXT 回写→147 字 MEM 表回写（0x1800/0x1d40/0x1e00/0x2a24..0x2a2c/0x2a40..0x2a7c/0x2c00..0x2c3c）→EN=1→wake 1/2/4/5）。
  - 快照条件日志：`m9w13[%s] snapshot cond: PROF/1808/2a28/2a94 -> PASS|DIFF`（4 次冷启 boot 时全 PASS：PROF=0x16000、1808=0x01010110、2a28=0、2a94=0xa000 → 所拍快照均为好态）。
  - watchdog 改为只 dump（`m9w13[wedge] AUX ...`）不自动 fix；`bcm6858_c0_prewarm` 保持不变（3 次 TIMEOUT，判据 PC==0x115 过严，好 boot PC 也是 0x14d9/0x1f3d/0x1444）。
- 运行：`/tmp/m9w13_run.py m9w13 4` → **t1 OK（好 boot），t2/t3/t4 FAIL（坏 boot），SUMMARY 1/4 ok**；日志 `/tmp/m9w13-t{1..4}_{full,lines,fix,post_aux}.log`、`/tmp/serial_m9w13.log`、`port/owrt-test/logs/board-m9w13-t{1..4}.log`。
- 好 boot（t1）：`fix`（=Top1a）在好 boot 上执行：halt wait=0us（IDLE=1 THR=5），wake 1→PROF=0x6000 PC=0x1ff，wake 2/4/5→PROF=0xa000；post-fix ping OK、late ping OK → **Top1a 在好 boot 上安全**（8.5 ms 内完成，未破坏 TX）。
- 坏 boot 现场（t2 @15.26 s 首楔；t3/t4 同类，楔点 ~13–15 s）：
  - `WEDGE: push=82138 pop=82131 stall=5`；q161 `PDFPTR=0x901`（t4 为 `0x109`）、`TV=7/680 DQMS=0x3ffec hd=110484 tl=110512`、`NE2=0x2 PRDY2=0x2`、`UPD0=0x00020b05`（t4 `0x00020f07`）。好 boot 对应 `1808=01010110`、`2a28=0`、`PDFPTR=0x808/0x909/0x101/0x0`。
  - AUX：c0 `GCTRL=01ffe701 WAKE=0 SCH_CFG=1 INT_CTRL=0 INT_MASK=0 PROF=0x6000(THR=1) PC` 扫 `0x421/0x938/0x1116/0xfb7/0x11f7/0x1356`；quad0 `PWRSAVE=0x00000f20 PWRSTS=0x6/7`。
  - MEM：`1808=01010130`（prefetch_pd 一直置位；好 boot 复位为 `01010110`）、`2a28=0x00260300/0x00780300/0x00fe0300`（t2/t3/t4，好 boot `0`）、`2a40=0`、`2a94=0x0000a000`、`2c00=0x00280000`；`2a24/2a2c/2a80/2a84/2a98=0`。
- **Top1a 结果（t2/t3/t4 共 3 次坏 boot）**：halt `wait=0us`（IDLE 已 1、THR=1）；wake 1 → PROF 仍 `0x6000`、PC=0x1ff；wake 2 → PROF=`0xa000`；wake 4/5 → `0xa000`；`POP WATCH: RECOVERED` 为**误报**（pop 仅慢速滴流 +2~+4 / 3 s，push-pop 差继续增长）；post-fix `PDFPTR` 仍 `0x109`、`NE2/PRDY2` 仍 `2`、`1808=01010130`、`2a28` 非零；`host ping after fix: FAIL` → **Top1a 无效**。
- **Top1b 结果（run 结束后在 t4 坏 boot 现场手动执行，~160 s）**：`TOP1b start` → halt `wait=0us THR=2` → `restore done (#2)` PC=0x1c5 → `POP WATCH: NO POP after 5 s push=82235 pop=82159` → `TOP1b result: NO_RECOVERY`；10 s 后 push=82272 pop=82169（仍只滴流），host ping FAIL → **Top1b 无效**。
- 追加现场 poke（t4）：top1b 后 `1808` 又被 runner 置回 `01010130`；`mw 0 1808 01010110`（读回生效，PROF 0xa000→0x8000）无效果；`mw 0 2a28 0` + `wake` 无效果；pop 停在 82171、`PDFPTR=00000109`、ping FAIL。
- 结论：Type B 停摆**不可由 core0 runner 状态复位解除**（全量 CNTXT+MEM 快照回写、EN 0→1、wake 1/2/4/5、清 prefetch_pd/2a28 均无效）；楔死后 QM 侧 `q161 NE2/POPRDY=2` 但 `PDFPTR` 卡在 `0x109/0x901`、pop 只剩慢速滴流 → 卡点在 QM 侧（q161 的 PDFIFO/DQM/QM 流水），需 QM 级复位（QM SW_RST / q161 队列复位/重配）或反汇编 thread1 prefetch 路径；下一步建议 Top2（QM 软复位 q161）/Top3。
- 收尾：`hap.py off` → `off -> OK`（11:41，192.168.1.254 closed/FAIL）；archiver/runner 进程已清；驱动未 commit。


## 27. m9w14：开箱即用 LAN IP 固化（192.168.1.77/24 自动生效）+ 3 次冷启验收；2/3（IP 3/3 生效）

- 目标：从 TFTP 起完内核后**不需要手工 `ip addr add`**，宿主 `ping -c5 -W2 -I eth1 192.168.1.77` 直接通；br-lan 保留默认 192.168.1.1（双地址，不冲突）。
- 改法（唯一改动，未动 package/base-files、未动驱动）：
  - 新增 `work/m9-build/owrt-crysister/target/linux/bcmbca/base-files/etc/uci-defaults/99-bgw320-lan-ip`（0755，986 B）：由 `/etc/init.d/boot` 的 `uci_apply_defaults`（S10boot，早于 S20network/netifd）执行；若 `network.lan` 存在且 proto=static，则删除 `network.lan.ipaddr` 列表并 `add_list` 两项：`192.168.1.77/24`、`192.168.1.1/24`（幂等判断）。不改 `02_network`/`config_generate`。
  - 链路：preinit `config_generate` 由 `02_network`（eth0→lan、br-lan 强制为 bridge 设备）生成 `/etc/config/network` → S10boot 跑本脚本改 ipaddr → S20network netifd 读入。
- 镜像：kernel.bin md5 `02bac53deec248937df48a8dca6be5aa`；`k618m9w14.elf` md5 `c260894953990d945278b7f0f2538c48`（28004360 B）；DTB `05c6fde6da7b3b1d6911c3e57f296b08`（不变）。构建 ~1.5 min（仅重编 rootfs/kernel initramfs；root.squashfs 已确认含 `etc/uci-defaults/99-bgw320-lan-ip`）。
- 运行：`/tmp/m9w14_run.py m9w14 3`（**不含** `ip addr add`；boot 后读取 `ip -4 addr show`、`ip -o link show`、`uci show network`、`ls /etc/uci-defaults`、`logread`，再宿主 ping）。日志 `/tmp/m9w14-t{1..3}_*_{ip,log}`、`/tmp/serial_m9w14.log`、`port/owrt-test/logs/board-m9w14-t{1..3}.log`、`/tmp/hostping-m9w14-t*.out`。
- 结果（3 次冷启）：**t1 FAIL（坏 boot，Type-B TX 楔死：push=82177 pop=82143 PDFPTR=0x901 NE=2 PRDY=2；跳过追加 TX）**；**t2 OK**（ping#1 5/5 0% loss、+5s late 5/5 0% loss）；**t3 OK**（ping#1、late 均 5/5 0% loss）→ SUMMARY 2/3 ok。
- IP 生效情况（3/3 次 boot 均生效，含坏 boot t1）：
  - `ip -4 addr show`：`inet 192.168.1.77/24 brd 192.168.1.255 scope global br-lan`；`inet 192.168.1.1/24 ... scope global secondary br-lan`；`eth0 ... master br-lan state UP`。
  - `uci show network`：`network.lan.ipaddr='192.168.1.77/24' '192.168.1.1/24'`、`network.lan.device='br-lan'`、`network.@device[0]={name=br-lan, ports=eth0}`、proto=static。
  - boot 后 `ls /etc/uci-defaults` 为空 → uci-defaults 机制在 initramfs 正常执行并删脚本；IP 落在 br-lan（早于 eth0 入桥），eth0 晚注册不影响（t2/t3 均在 eth0 入桥后仍有 .77/.1）。
- 结论：m9w14 完成“开箱即用 192.168.1.77/24”目标（3/3 boot IP 生效；好 boot 2/2 直接 ping 通）；剩余风险仍是 Type-B TX 楔死（t1 即此因，与本改动无关）。
- 收尾：`hap.py off` → `off -> OK`（11:59，254 closed/FAIL）；archiver/runner 已停；工作区改动 = 驱动 m9w13（未回退）+ 新增 uci-defaults 99-bgw320-lan-ip，均未 commit。


## 28. m9w15：TX/RX 大帧（>512 B → 1500/1518 B）打通；3 次冷启全好 boot，-s 1472 → 3/3 0% loss

- 静态判因（结论：512 是驱动自设上限，不是硬件/CFE 限制）：
  - CFE `.../firmware/cpu/xrdp/rdd_cpu_tx_ring.c`：`RDD_CPU_TX_MAX_BUF_SIZE 2048`（`length >= 2048` 才拒绝）；每 slot 一个 `KMALLOC(2048,64)` DDR 缓冲，描述符里放 `abs_data0/1` 物理地址，`packet_length` 14 bit。旧 CPU_TX ring 只有 8×16B 描述符（core2 MEM+0x1380），**没有内联数据、没有 512 B 上限**。`dev_bcm63xx_eth_impl3.c:855-887` 的 `CPU_TX_RING_COPY` 分支即调用 `cpu_tx_ring_copy_and_transmit()`。
  - 现驱动 m9w9 起已把 payload 放进 `tx_buf[8]`（8×2048 kmalloc DDR 缓冲，物理地址走 `abs0/abs1`）；FPM pool4 只作缺缓冲时的 fallback（256 B）。因此 512 上限是 FPM 时代遗留。
  - RX 侧：CFE stock feed ring 的主机缓冲指针步长实测 `0x6c0`=1728 B（0x12778c0/0x1277f80/0x1278640…），足以装 1514 B 帧；原驱动 `plen<=512`/`off+plen<=512` 同样是自设上限。
  - M8 参照 `xrdp_m3_tx_frame_port`（`XRD_TX_FRAME_MAX 1522`）同路径同理。
- 改法（`bcm6858_xrdp_main.c` 6 处，+25/−8，未 commit）：
  - 新增宏 `BCM6858_TX_FRAME_MAX 2047`、`BCM6858_RX_BUF_LIMIT 1728`（附注释）。
  - `bcm6858_hw_tx` 入口 `len > BCM6858_TX_FRAME_MAX`；`bcm6858_net_xmit` skb 上限同步；`bcm6858_rx_consume` 的 `plen/off+plen/ptr+` 边界 512→1728；`m9y xmit drop` 日志文案。
  - FPM fallback 仍限 256；Type A/B 诊断、ka、watchdog 全部保留未动。
- 镜像：kernel.bin md5 `a198a9c20e5717a9471b25991e84cd4f`；`k618m9w15.elf` md5 `cbbdca063e3179a66a29c3f785142cc9`（28004360 B）；DTB `05c6fde6da7b3b1d6911c3e57f296b08`（不变）。
- 运行（`/tmp/m9w15_run.py m9w15 3`，每轮冷启后做 56/200/1200/1472/1400 五档 ping）：
  - **3 次冷启全部好 boot**（default ping 5/5 0% loss，无 wedge）；三档实测：`-s 56` 3/3、`-s 200` 3/3、`-s 1200` 3/3、`-s 1400` 2/2，均 0% loss。
  - 探针脚本的 1472 档首轮因路由器 `ping`=BusyBox（`-p` 只收单个 HEXBYTE，`-p 5a5a5a5a` 报 “number ... not in 0..255 range”，命令未执行）未能出数；改 `-p 5a` 后在 t3 好 boot 现场手测 2 次：`ping -c3 -W2 -s 1472 -p 5a -I eth1 192.168.1.77` → **3/3 0% loss**（两次均 3/3）。
- 证据：
  - 宿主 tcpdump（`-s0 -e -nn -X 'icmp and greater 1500'`）：`length 1514` 共 6 帧 = 3×echo request（00:0e:c6:c1:88:41 → 20:78:52:c9:7d:3c）+ 3×echo reply（反向），id 23791 seq 0..2；hexdump 含 0x5a 填充（552 行 `5a5a` 双字）。
  - 对照抓包：`-s 1200`→1242 B、`-s 1400`→1442 B、`-s 200`→242 B、default→98 B，request/reply 成对。
  - 板侧 dmesg：`m9y RX[20..22]: ridx=757..759 plen=1514 type=0x0800`；`m9y TX[skb] len=1514 slot=7/4/2 consumed=1 woken=0`（第二轮 slot=6/3/1 同样 consumed=1）。
  - 计数：`M9Y netdev=eth0 rx_pkts=24 rx_bytes=12962 tx_pkts=43 tx_bytes=19370 tx_drop=0 rx_drop=0`；`M9W10 STAT push=83020 pop=83020 PDFPTR=0x808 TV=0/0 DQMS=0x40000 NE=0 PRDY=0 wedge=0 stall=0 frozen=0`；`DQM tok=291 push=83021 pop=83021` 平衡；BTx1 DBG `DDRPD=0 DDRPKT=0 LENERR=0`，`SRAMPD/SRAMPKT/SRAMBYTE` 正常增长。
- 结论：**1500 字节 IP（1514 B 帧，MTU 1500）双向收发打通**；未使用 DDRPD / 链式描述符，只放开驱动自设的 512 限制。剩余限制：TX 帧上限 2047 B（CFE 2048 缓冲），RX 单缓冲 1728 B（stock feed ring 槽位），只要 MTU≤1500（含 VLAN 1518 B）即可。
- 收尾：`hap.py off` → `off -> OK`（12:29，254 closed/FAIL）；archiver/runner 已停；工作区仅驱动 m9w15 改动（未 commit）。

## 29. m9w16：LAN1 大帧压测（1 次冷启好 boot）——板 RX/TX 0 丢包；宿主“丢包”是压测工具假象；中断不可行（stock fw0 无 ISR）

- 镜像：沿用 m9w15（`k618m9w15.elf` md5 `cbbdca063e3179a66a29c3f785142cc9`）；1 次冷启（13:05，好 boot，default ping 5/5）。
- 压测工具：路由器（192.168.6.2，x86_64-musl）无 python3/Time::HiRes；BusyBox ping `-i` 只收整数秒、`-i 0` 会死循环（会卡住整条命令，需 pkill）；改用路由器 perl 原始套接字 `/tmp/icmp_flood.pl <dst> <cnt> <size> <iv_ms> [timeout]`（手工 ICMP echo 报文 + 任意 pps；接收 `setsockopt(SO_RCVBUF,16MB)`；注意 `recv()` 返回 sockaddr 而非长度，判据用 `length($buf)`）。
- 压测结果（板 `rx_pkts`/`tx_pkts` 与发送数相等，`rx_drop=tx_drop=0`，`errs=0`；板 CPU busy 3.4–7.4%，`/proc/stat` 1s 差）：

| 测试 | 宿主发送 | 脚本收（默认 rcvbuf → SO_RCVBUF=16MB） | 板 RX Δ / TX Δ | CPU busy |
|---|---|---|---|---|
| t1 500×1472B@2ms | 500 | 216（43.8% 假丢）→ 499（0.2%） | 501 / 500 | 7.4% |
| t2 1000×1472@1ms | 1000 | 393（60.7%）→ 998（0.2%） | 1000 / 1001 | 3.7% |
| t3 2000×1472@0ms（最大速率） | 2000 | 668（66.6%）→ 1996（0.2%） | 2000 / 2000 | 3.4% |
| t4 1000×56@1ms | 1000 | 251（74.9%）→ 998（0.2%） | 1000 / 1000 | — |
| t5 1000×1200@1ms | 1000 | 353（64.7%）→ 999（0.1%） | 1000 / 1000 | 5.0% |

- 丢包归因（决定性证据，t1 并行抓包）：宿主 `tcpdump -i eth1 -nn -e icmp` → 请求 500 / **回复 500**（源 MAC `20:78:52:c9:7d:3c`，reply_frames_on_wire=500）全部上线；`eth1` rx +519 包、rx dropped=0，`/proc/net/softnet_stat` dropped 0，`Icmp InEchoReps` +502 → 路由器内核全收到；丢的只是 perl 脚本处理慢 + raw socket 默认 rcvbuf（208KB）溢出。板侧 `BTx1 SRAMPD` 2s 间隔 508（≈250 pps 连续发出）、`DDRPD/PDDROP/LENERR` 全 0；DQM q161 push/pop 平衡（+1530=500 TX+2×501 RX+28ka）。
- 板→宿主：`ping -A -c 500 -s 1472 192.168.1.100` → 500/500 0% loss（min/avg/max 13.7/23.2/30.0 ms；BusyBox `-A` 受 10 ms select 粒度限速约 45 pps）；双向并行（板 `ping -A` + 宿主 flood 500×1472）：板 500/500 0% loss（0.835/24.9/30.3 ms），宿主 499/500（0.2%）；板 `rx_pkts=13019 tx_pkts=13037 drop=0 rx_drop=0`。
- **中断轻探：不可行，无需改 DTS**：
  - DTS（`target/linux/bcmbca/dts/bcm96858-bgw320-505.dts:322-323`）已含 `interrupts = <GIC_SPI 128 IRQ_TYPE_LEVEL_HIGH>`；boot 日志 `IRQ0: platform_get_irq_optional=15, DT GIC_SPI 128 (printed only, not requested/enabled)`；stage3 路径未 request_irq。
  - 500–2000 pps 压测期间 `m9z4 TICK` 的 `irq=` 始终 `0x00000000`；ondemand 现场 `UBUS ISR=ISM=IER=ITR=0`、`RNR_INT_CTRL=RNR_INT_MASK=0`、`IC_TIMER=0 IC_CNT0=IC_MAX0=0`、ring0/feed `irq=0`；`/proc/interrupts` 无 xrdp 行 → stock fw0 未配置/未使能 RX 中断合并（ring coalescing 线程未开），ISR bit0 不置位。
  - 结论：继续 3 ms poll 方案（压测下 0 丢包、CPU ≤7.4%）；硬中断需新微码使能 coalescing，暂不做。
- 其他观察：压测下 ring0 widx=ridx、feed 平衡；`RXPROBE WALK`：ring0 num=1024、feed num=512（描述符 num 字段）；`R0[446..461]` `raw=012d5340 000117a8 82000014 80000000... plen=1514 lan=1 vp=1 rsn=20 exc=1`；无 dmesg 告警/panic，未楔死。
- 收尾：archiver 停；`hap.py off`；未 commit（工作区 = m9w15 驱动改动 + uci-defaults 99-bgw320-lan-ip）。
## 30. m9w17/m9w17b/m9w17c：S3 boot 预检（precheck + clean_init）实测——`qm 0x04 bit12` 是 RX 杀手，不可用

**起因（lead 指令 m07140 / §7 研究）**：m9w16 已 3/3 好 boot（大帧 ping 通），但 Type B 仍偶发。方向：在 netdev up 前（首包前）自检 core0/QM 状态，异常则 `clean_init`（halt→写 0x1808=0x01010110 / 2a40 / 2a80 / 2a28=0→`qm 0x04=0x1000`→重写 g0→EN=1→wake 1/5）。

**m9w17 / m9w17b（S3 precheck 无条件开启，TAG m9w17b）**
- 镜像：kernel md5 `3bc356dc...`（m9w17 首版 `fee576a0...`，因 `readl(mem+0x2a95)` 越界 oops 改 `readb` 后重建），ELF `k618m9w17b.elf` `b8d65b6d...`（28004360 B），DTB 未变 `05c6fde6da7b3b1d6911c3e57f296b08`。
- **结果：5/5 FAIL**（m9w17b-run trial1..5，run 于 13:20 起；trial6 启动前手动终止）。每轮 boot 模式一致：
  - 第一次 precheck @17.05s：`PRECHECK BAD at boot (state=1)`——state 检查其实 OK，但 **PC 连续 12 次（每次 msleep 1s）都在变**（PC 扫过 0x3xx..0x1fxx）→ PC 稳定判据假阳性 → 触发 clean_init。clean_init 后 6 次复检仍判 PC 不稳 → `PRECHECK FAIL`（~24.0s）。
  - netifd 第二次 open（~33s）再 precheck：此时 TX 已开始（PROF 0x16000→0x6000、1808 0x01010110→0x01010130 属运行态正常）→ `state=0` → 再 clean_init 一次 → `PRECHECK FAIL`。
  - 结果：**每次 boot 都跑了两次 clean_init**：RX 一条都没收到（仅 boot 早期 ring 里那 1 帧 0x88a2），TX `consumed=1`、DQM push/pop 前进但 **BTx1 DBG 的 SRAMPD/SRAMBYTE 等 284 个 tick 全为 0**（BBH_TX1 没处理任何 PD）。host ping 0% 回。
- 结论：precheck 的 PC 稳定判据不可靠（好 boot PC 在每次读取间都在扫），state 判据也会在首包后被正常运行态打破 → 设计上的 S3 在“正常 boot”上也会误触发 clean_init。

**m9w17c（TAG m9w17c：`w17s3` 模块参数默认 0，关掉 net_open 的 precheck；新增 debugfs `qr`/`rr` 读命令）**
- 镜像：kernel md5 `aac7bd2b9c1ec5b4771ca8f2512e8866`（28000264 B），ELF `k618m9w17c.elf` `42d8eb7549eec8e89d9d22c3f3910d0a`（28004360 B），DTB 未变。13:56 patch（module_param w17s3；`if (w17s3) bcm6858_w17_precheck(...)`；`qr`/`rr`）。
- 冷启 1 次（trial 1）：**base 状态 ping 5/5 OK，rx_lines=6**（RX/TX 均正常：core0 PC=0x115、ka_sent=31、push=pop=82142、q161 hd==tl）。→ precheck/clean_init 确实是 RX+TX 死的唯一原因。
- 随后逐步写入各 clean_init 项，每步后 host `ping -c5` + 数 RX 行（/tmp/m9w17c-t1-<step>.dump）：
  | 步骤 | 写操作 | ping | rx_delta | 关键读值 |
  |---|---|---|---|---|
  | base | — | 5/5 | 6 | push=pop、q161 PDFPTR=0、BTx1 正常 |
  | set_bit12 | `qw 4 1000` | **0/5** | **0** | BTx1 DBG 全 0；q161 PDFPTR=0、TV=49/3054、hd==tl=110956；**q267 TV=5/490（5 个 ping 帧已进 QM/DQM）hd==tl=110368** |
  | clr_bit12 | `qw 4 0` | 0/5 | 0 | BTx1 DBG **SRAMPD=5 SRAMBYTE=414**（TX PD 流恢复）、q161 PDFPTR=0x909、push=82315 pop=82312、tx=27；**RX 仍死（rx_pkts=6）** |
  | mw_1808 | `mw 0 1808 1010110` | 0/5 | 0 | q161 PDFPTR=0x901（8 pending）、TV=60/3714、hd=111172 tl=111192 → 又落入 Type B 样停摆 |
  | mw_2a40 / 2a80 / 2a28 / top1a | 其余 clean 项 | 0/5 | 0 | 均无 RX；top1a 后 BTx1 DBG=7 |
- **结论 1**：`qm 0x04=0x1000`（QM_SW_RST_CTRL bit12 TM_FIFO_PTR_SW_RST）**不是 self-clearing**（写后读回 0x1000，直到显式写 0；报告 §8 记法需更正）；置位期间 QM 的 PD 推送全停（TX→BBH_TX1 0 个 PD，RX 帧停在 q267：TV=5/490、DQM 空、PDFPTR=0x08 → **核心1 CPU_RX_COPY 消费者不取**），即 RX 与 TX（BBH 侧）同时死。
- **结论 2**：清零 bit12 后 TX 恢复（ka 帧经 BBH_TX1 发出），但 **RX 不恢复**（q267 PDFPTR 仍 WR=8 RD=0，后续帧持续堆入 q267；xd 队列 DQM hd/tl 行进 160）。对 q267 做 CFGB 关→开（`dw 411c 80000000`→0→`80000000`）只把 DQM hd/tl 重置为 0/16，PDFPTR 仍 0x08、RX 仍死 → 需要更完整重初始化（未找到）。
- **结论 3**：Type B 特征（q161 PDFPTR=0x901/0x908、TV 增长、DQM push 前进 pop 冻结/trickle、BTx1 DBG=0）与 bit12 置位后的 QM 停止推送**同形**——Support 假设：Type B 可能是 QM 的 TM/PDFIFO 指针状态错位（而非 core0 runner 状态），但 m9w13 top1a/top1b 与本次 m9w17b 皆未能仅靠 EN/wake/恢复表项复位它。
- 板状态：m9w17c-t1 实测后（q267 CFGB 试验后）已 HA off（`off->OK`）；m9w17b 及更早轮次归档见 §26–§29。日志：`/tmp/serial_m9w17c.log`、`/tmp/m9w17c_run.out`、`/tmp/m9w17c-t1-*.dump`；m9w17b：`/tmp/serial_m9w17b_keep.log`、`/tmp/m9w17b_run.out`。



## 31. m9w18：net_open TX 预热（warm-up）实验——无效（5/12 好）

**任务（lead m07644）**：验证 Type B 是否由“首个 RX/TX 交错”触发：驱动回到 HEAD d9559e98 后，在 `bcm6858_net_open` 里、RX poll 启动前用 `bcm6858_hw_tx` 发 1 帧 60B 广播 dummy（FF×6 + 0x88B5 + "M9WARMUP"），`msleep(200)` 后再启动 RX poll；冷启 10–12 次统计好/坏比例。

- 驱动改动（未提交工作区；改动前备份 `/tmp/bcm6858_xrdp_main.c.m9w18_base`）：新增 `module_param(warmup, int, 0644)`（实验镜像默认 1；最终改回 0）与 `warmup_delay_ms=200`；`bcm6858_warmup_tx(priv,"open")`：`bcm6858_hw_tx(priv, frame, 60, "warm", true)` → `msleep(warmup_delay_ms)` → 打印
  `m9w18[open] WARMUP rc=%d ctrl=%08x PROF=%08x PC=%08x 1808=%08x 2a28=%08x PDFPTR161=%08x PDFPTR267=%08x push=%u pop=%u hd=%u tl=%u delay=%u`；
  `net_open`: `c0_prewarm` →（warmup）warmup_tx + `c0_aux("open")` → netif_carrier_on/start_queue/schedule rx_poll/ka。
- 镜像（实验，warmup 默认 1）：kernel md5 `e3d600ae17d5e27e8df8efcac0155240`（28000264 B）；`k618m9w18.elf` `0721fdb8f1faa49b71997e260204f647`（28004360 B）；DTB 未变 `05c6fde6da7b3b1d6911c3e57f296b08`。
- 脚本：`/tmp/m9w18_run.py`（12 次冷启；每次等两次 `netdev eth0 opened`，抓 WARMUP 行、br-lan IP、宿主→板 `ping -c5`、板→宿主 `ping -c3 192.168.1.100`、late `ping -c5`；坏 boot 存 `/tmp/m9w18-tN-stat.dump`）；archiver `/tmp/serial_arc_m9w18.py`→`/tmp/serial_m9w18.log`，14:21:30 起跑，14:41 完成（`/tmp/m9w18_run.out`）。
- **结果：5/12 good**（t3,t5,t9,t10,t11：host→board 5/5、board→host 3/3、late 5/5；rx_lines=6）；**7 bad**（t1,t2,t4,t6,t7,t8,t12：host→board 0/5、board→host 0/3、late 0/5；rx_lines=5–7 → RX 存活、TX 不出线）。
- **warmup 判据**：24/24 次 warmup TX 均 `consumed=1`、第一次尝试命中（att=1、skip=0，slot 4 为首次 open，slot 0/1/2 为二次 open）；第 1 次 open（~4.75s）后 12/12 健康：`PROF=0x16000 PC=0x163 1808=0x01010130 2a28=0 PDFPTR161=0x0101（t2=0x0000）PDFPTR267=0x0101 push=pop hd=tl`。
- **坏 boot 时间线（7 次同形）**：第 1 次 open ~4.8s 健康 → eth0 阶段 TX 突发（4.85–7.0s，60/70/86/90/170/190/342/1043B 帧）→ **WEDGE 全部在 7.11–7.36s 触发**（`push≈82108–82111 pop≈82100–82102 stall=5`，距首 open ~2.4s）→ 第 2 次 open（12.1–16.1s）时 warmup 行已显示坏态：`PROF=0x6000、PDFPTR161=0x0008/0x0901/0x0109、2a28=0x650300/0x2d0300/0x470300/0x4b0300、push>pop`。好 boot 全程无 WEDGE，第 2 次 open 时健康：`PROF=0x16000 PC=0x163 2a28=0 PDFPTR161=0x0909 push=pop`。全部 12 轮共 45 次 WEDGE / 19 次 UNWEDGE（坏 boot 内 pop trickle 振荡）。
- 结论：**预热无效**（5/12≈42% vs 历史≈50%，无提升）；触发窗口在第一次 open 后 eth0 的 TX/RX 突发（4.85–7.0s），不是“boot 后首帧”本身；预热 TX 本身 24/24 成功。
- 收尾：按 lead 要求“比例不变→恢复默认关”：`static int warmup = 0;` 重建 **m9w18b**：kernel md5 `39d48867a7179d8039fddf6ceb8733e2`，`k618m9w18b.elf` `818feaf5f4b99d968d84253631f5ba21`（28004360 B），DTB 未变；已部署 /mnt/c/tftproot + router /tmp/tftp。驱动改动未 commit（工作区 = HEAD d9559e98 + warmup 代码，默认 0）。
- 日志：`/tmp/serial_m9w18.log`、`/tmp/m9w18_run.out`、`/tmp/hostping-m9w18-t*.out`、`/tmp/m9w18-tN-stat.dump`；备份 `/tmp/bcm6858_xrdp_main.c.m9w18_done`。板状态：已 HA off。


## 32. m9w19：TX pacing 实验（tx_pace_us/tx_pace_window_ms）——A 12/12 好、B 11/12 好，但 pace 等待实际≈0；突发源 = preinit failsafe 广播（192.168.1.255:4919 4×1/s）

**任务（lead m07644→m07767）**：① TX 突发画像；② 加 `tx_pace_us` 参数，测 A=5000us 全时段、B=首 5s 窗口（5700ms?→5s）；③ 窗口后 1472B 2000 包压测 0 丢包；④ 归档、HA off、不 commit。

- 驱动改动（未提交；工作区 = HEAD d9559e98 + m9w18 warmup(默认0) + 本次 pacing，`git diff --stat` = 138+ / 2-）：
  - `module_param(tx_pace_us, int, 0644)`（默认 0）、`module_param(tx_pace_window_ms, int, 0644)`（默认 0）。
  - `bcm6858_tx_pace()`：距上一帧 consumed 时间（`tx_pace_last_ns`，在 consumed 时 `ktime_get_ns()` 记录）不足 `tx_pace_us` 则 `udelay` 补齐（在 tx_lock 内，持锁忙等）；`tx_pace_window_ms>0` 时仅在首次 net_open 起的窗口内生效（窗口外 `tx_pace_skips++`）。
  - TX 日志追加 `pace=%d/%u`；debugfs 命令 `pace <a> <b>` 运行时可改；net_open 打印 `m9w19: tx_pace_us=%d window=%d first_open_ns=%llu`。
- 镜像：kernel.bin md5 `9bdfeee1b0e98c9302a9893c6591f74c`（28000264 B）；`k618m9w19.elf` md5 `adc1f08ddf4595222cdc6cbb97084e93`（28004360 B）；DTB `05c6fde6da7b3b1d6911c3e57f296b08`。
- DTB 变体（dtc 从 /tmp/m9w18b.dts 改 bootargs 后重编译，已拷 tftproot + router /tmp/tftp）：`k618m9w19.dtb`（默认，无参数）、`_p5`（tx_pace_us=5000）、`_p5w`（5000 + window 5000ms）、`_p2`、`_p10`。
- **测试 A**（`k618m9w19_p5`：tx_pace_us=5000 全时段；12 次冷启）：**12/12 好**（host ping 5/5 + late 5/5；wedges=0）。pace waits 只有 4 轮各 1 次（5.37–6.66s 或 12.02s），其余 8 轮 0 次。日志 `/tmp/serial_m9w19a.log`、`/tmp/m9w19a_run.out`。
- **测试 B**（`k618m9w19_p5w`：5000us + 窗口 5s；12 次冷启）：**11/12 好**（t11 FAIL；t1–t10、t12 好）。好 boot 的 burst 内 pace waits **全为 0**。t11：burst TX 4.581–7.816s waits=0，ser=1@5.653、ser=2@5.994，WEDGE@7.081（push=82111 pop=82103）。日志 `/tmp/serial_m9w19b.log`、`/tmp/m9w19b_run.out`。
- **突发画像**（0.4–0.6 秒内 6–8 帧 60–1043B，4.85–7.0s 窗口）：
  - ① **preinit failsafe 广播**：UDP 192.168.1.1:随机 → 192.168.1.255:4919，IP 总长 1043B（Ethernet payload 1001B + 14h + 20 IP + 8 UDP + 1 + "dead" + 165B 文本 "Please press button now to enter failsafe"），4 包、每秒 1 发。来源 `package/base-files/files/lib/preinit/30_failsafe_wait` → `preinit_net_echo` → `netmsg 192.168.1.255`（`10_indicate_preinit:224`），`fs_failsafe_wait_timeout=4`（`/etc/init.d` 下 00_preinit.conf），`pi_broadcast=192.168.1.255`。
  - ② IPv6 RS 70B、DAD NS 86B、MLDv2 report 90B。
  - ③ 板自产 M9KA 60B（0x88B5，ka 每 200ms，wire 上可见）。
- **判读**：m9w18 12 轮里 7 个坏 boot 的 burst `maxser=2`、5 个好 boot `maxser=0`（ser = 单次 TX 等 DQM pop/push 超时次数）；m9w19 A/B 的 23 份好 boot burst ser=0。但 **pace 等待几乎不触发**（A：4 轮各 1 次；B：0 次）→ 23/24 好的改善**不能归因于 pace 睡眠**（可能是 hw_tx 里新增的 ktime_get_ns() 调用改变时序，或 DTB bootargs 差异）。`tx_pace_us` 默认保持 0。
- **窗口后 1472B 压测**（好 boot t12，uptime 300–870s；板计数用 `/proc/net/dev` eth0 与 debugfs；`perl /tmp/icmp_flood.pl <dst> <cnt> <size> <iv_ms>`）：
  | 参数 | flooder 输出 | 板 eth0 rx Δ / tx Δ | 结论 |
  |---|---|---|---|
  | 2000×1472 @0ms（~4800pps，0.4s 发完） | recv=778 loss 61%；第二次 recv=1149 loss 42.6%；第三次 recv=1149 loss 42.6% | 782 / 781；1218 / 1217；1153 / 1153 | **有丢包（40–60%）** |
  | 1000×1472 @1ms（1000pps） | recv=998 loss 0.2% | 1001 / 1000 | 0 丢包 |
  | 500×1472 @2ms（500pps） | recv=499 loss 0.2% | ~514（含 ping）/ — | 0 丢包 |
  | **2000×1472 @1ms（1000pps，2s）** | recv=1996 loss 0.2%（脚本假丢） | **2000 / 2000** | **0 丢包** |
- **丢包归因（0ms 档）**：RX 轮询是 `schedule_delayed_work(3ms)` 但内核 HZ=100 → 实测 ~18–20ms 一次（rx_polls≈43k/871s），每次最多 64 desc（`bcm6858_rx_consume(priv, true, 64)`）→ 排空能力 ≈3.5kpps；0ms 档 ~4.8kpps 超出 → ring0 之前/处溢出丢帧（`rx_drop=0`、softnet dropped 不增 14）。m9w16 的 2000@0ms 实测 0 丢包是因为当时 flooder 收包回环限速（elapsed 6.23s → ~425pps），并非真 4.8kpps。改进方向（未做）：poll 中 `n==cap` 时立即续排/提高 cap；另 hw_tx 的同步 ser 超时等待会拖慢回包。
- 收尾：archiver 已停；`hap.py off` → `off->OK`；驱动改动未 commit（工作区仅 bcm6858_xrdp_main.c，m9w18+m9w19 改动）。日志：`/tmp/serial_m9w19a.log`、`/tmp/serial_m9w19b.log`、`/tmp/m9w19a_run.out`、`/tmp/m9w19b_run.out`、`/tmp/hostping-m9w19-*.out`。

## 33. m9w20–m9w23：A0 对照 + 触发因素定位——pace 无关；`warmup=1`（net_open 多发一帧 60B TX）是 Type B 触发因素

**起因（lead m08206/m08220）**：m9w19 A/B 好转但 pace 等待实测≈0；先做 A0（m9w19 ELF + pace=0 默认 DTB）12 次冷启判断 pace 本身是否有效；若 A0 也 ≥11/12，再试 1–2ms 或去掉 hw_tx 新增 ktime 调用各 6 次，定位哪个改动/是否纯环境；同时确认 DTB 与 m9w18b 相同、记录 TFTP 路径排除旧 ELF 混淆。

- 镜像/DTB 关系（已核对）：`k618m9w19.dtb` == `k618m9w18b.dtb` == `05c6fde6da7b3b1d6911c3e57f296b08`（bootargs 无 pace 参数，`tx_pace_us` 默认 0）；`k618m9w19.elf` = `adc1f08ddf4595222cdc6cbb97084e93`（m9w18b + pace 代码）；`k618m9w18b.elf` = `818feaf5f4b99d968d84253631f5ba21`（m9w18 代码，`warmup` 默认 0，无 pace 代码）；`k618m9w18.elf` = `0721fdb8f1faa49b71997e260204f647`（m9w18 实验镜像，`warmup` 默认 1）。工作区 = HEAD `d9559e98` + 未 commit 的 m9w18 warmup + m9w19 pace 改动（仅 bcm6858_xrdp_main.c）。
- TFTP 路径：根 = 路由器 `192.168.6.2:/tmp/tftp`（CFE `ldt 192.168.1.100:<dtb>` / `r 192.168.1.100:<elf>`）；`/mnt/c/tftproot` 副本与路由器 `/tmp/tftp` md5 一致（k618m9w18b.elf 818feaf5…、k618m9w19.elf adc1f08d…、k618m9w19.dtb 05c6fde6…）。**事故**：16:47 清理路由器 `/tmp`（tmpfs 1.6G 当时被 tftp 旧 ELF 占满 100%）时误用通配 `k618m9[a-z]*.elf`，把路由器上全部 `k618m9w*.elf`（含 m9w18b/m9w18/m9w19）删掉 → m9w23 前两轮 bootfail（CFE 报 `TFTP error 1: file /tmp/tftp/k618m9w18b.elf not found`）；已从 `/mnt/c/tftproot` 重传并核对 md5，重跑 m9w23。以后不要用 `k618m9[a-z]*` 这类通配。
- **m9w20（A0 对照；TAG m9w20）**：`k618m9w19.elf` + `k618m9w19.dtb`（pace=0），12 次冷启（16:04–16:24）→ **12/12 好**（host 5/5 + late 5/5；每轮 opens=2、`m9w19: tx_pace_us=0 tx_pace_window_ms=0 first_open_ns≈4523003340`、tx_lines=19、wedges=0）。好 boot burst（t<15s）相邻 TX 打印间隔 12ms–7s（最小 12ms）；5ms pace 基本不触发。日志 `/tmp/m9w20_run.out`、`/tmp/serial_m9w20.log`。
- **m9w21（真去 pace；TAG m9w21）**：`k618m9w18b.elf`（无 pace 代码）+ `k618m9w19.dtb`，6 次冷启（16:26–16:36）→ **6/6 好**（pace_lines=0、wedges=0）。日志 `/tmp/m9w21_run.out`、`/tmp/serial_m9w21.log`。
- **m9w22（warmup=1 复验；TAG m9w22）**：`k618m9w18.elf`（warmup 默认 1，delay 200）+ `k618m9w19.dtb`，6 次冷启（16:36–16:46）→ **3/6 好**（t2/t3/t4 FAIL；坏 boot `WEDGE push≈82109–82111 pop≈82100–82103`、ser=2、q161 PDFPTR=0x8/0x9，与历史 Type B 同形）。日志 `/tmp/m9w22_run.out`、`/tmp/serial_m9w22.log`。
- **m9w23（warmup=1 且 delay=0；TAG m9w23）**：`k618m9w18b.elf` + `k618m9w23.dtb`（bootargs 追加 `bcm6858_xrdp.warmup=1 bcm6858_xrdp.warmup_delay_ms=0`，DTB md5 `98a773d59eb8abaabbeb44b5e2e14f79`），6 次冷启（16:55–17:06）→ **2/6 好**（t1/t5 OK；t2/t3/t4/t6 FAIL；WARMUP 行正常 `rc=0 … delay=0`，坏 boot wedge @6.94–7.28s、push≈82109–82111/pop≈82100–82103）。日志 `/tmp/m9w23_run.out`、`/tmp/serial_m9w23.log`。
- **结论**：
  1. **pace 不是有效因素**：A0 12/12、无 pace 代码的 m9w18b 6/6；m9w19 A 期仅 5 轮各 1 次 wait、B 期 0 次；burst TX 间隔 ≥12ms。`tx_pace_us` 保持默认 0；pace 代码可留但标注“未证实有效”。
  2. **m9w19 的好转来自 warmup 默认改 0（m9w18b 起），不是 pace**：warmup=1 三次合计 **10/24 好（41.7%）**（m9w18 5/12、m9w22 3/6、m9w23 2/6）；warmup=0 自 m9w15 起 **46/47 好（98%）**（m9w15 3/3、m9w16 1/1、m9w17c 1/1、m9w18b 6/6、m9w19 A/B/A0 35/36）。
  3. warmup=1 的坏 boot 与 `warmup_delay_ms`（200/0）无关 → 嫌疑是 **net_open 里在 rx_poll/ka 启动前多发的那一帧 60B 广播 TX**（warmup_tx；或随之的 c0_aux/ring slot 从 5 起）。
  4. 遗留疑点：m9w9–m9w14（同为 warmup=0 语义，无 warmup 代码）只有 7/17 好（41%），而 m9w15（仅放宽 512B 帧长上限到 TX 2047/RX 1728）之后 warmup=0 变 46/47 好 —— mechanism 未解释（另设假设：m9w15 大帧修改改变了触发条件；或该时段前后有其它差异）。
- **下一步建议**：(a) 验证 warmup 触发机制——把 warmup TX 移到 `schedule_delayed_work(rx_poll_work,0)` 之后（或先让 rx_poll 跑 1 轮再发），看是否仍触发；(b) 若认可现状：保持默认 warmup=0 / pace=0，做 12 次冷启复验确认 ~98% 好率；(c) 清理：warmup 代码标注废弃（默认 0），pace 代码标注未证实。
- 收尾：archiver/runner 已停；`hap.py off` → `off->OK`（17:08，254 down）；驱动改动未 commit。

## 34. m9w24 收尾验证：纯 HEAD `d9559e98`（无 warmup/pace 代码）12 次冷启 12/12 好

**起因（lead m08411）**：确认 46/47 好率不是靠未提交的 warmup/pace 代码在起效；回退未提交改动 → 纯 HEAD，重建并 12 次冷启，目标 ≥11/12 好。

- 回退：`git checkout -- target/linux/bcmbca/files-6.18/drivers/net/ethernet/broadcom/bcm6856_xrdp/bcm6858_xrdp_main.c` → `git diff` 空、`git status` 干净（HEAD `d9559e98`，5445 行驱动；`warmup`/`tx_pace`/`w17s3`/`clean_init` 均不存在，`c0_aux`/`prewarm`/m9w11/m9w12/m9w15 功能保留）。
- 构建（17:11:36–17:17:13，rc=0）：kernel.bin md5 `4dcc49e2aac7206e8c261de8c4fe9c58`；`k618m9w24.elf` md5 `30f25876cb28a397238c9c3194afa34c`（28004360B，payload 28000264B）；构建产物 dtb md5 `05c6fde6da7b3b1d6911c3e57f296b08`（与 `k618m9w17b.dtb`/`k618m9w19.dtb` 相同，按 lead 指示使用 `k618m9w17b.dtb`，未重新生成新 DTB 内容）。
- 部署：`/mnt/c/tftproot/k618m9w24.elf`、`k618m9w24.dtb` 与路由器 `192.168.6.2:/tmp/tftp/` 的 `k618m9w24.elf`、`k618m9w17b.dtb` md5 一致（另删路由器上旧 `m9w17/m9w17b/m9w17c.elf` 释放 tmpfs，/tmp 38% 已用）。
- **插曲**：17:18 首轮启动时路由器 `/tmp/tftp/` 缺 `k618m9w17b.dtb`（我只拷了 `k618m9w24.dtb`）→ t1–t4 连 bootfail（CFE `TFTP error 1: file /tmp/tftp/k618m9w17b.dtb not found`，非系统问题）；scp 补传 `k618m9w17b.dtb`（md5 05c6fde6…）后 17:23:26 重新起 12 轮。
- 结果（17:23:26–17:44:23）：**12/12 好**（`SUMMARY 12/12 good`）；每轮 host ping base 5/5、late 5/5 全过；b2h=3/3 共 9 轮、b2h=-1 3 轮（脚本解析/统计问题，与 m9w20 的 t3/t8/t9 同）；0 坏 boot、0 `WEDGE`；每轮 2 次 `netdev eth0 opened`（24 次）；`m9y TX` 日志 409 行；日志中无 `warmup`/`tx_pace`/`m9w19:` 字样（确认纯 HEAD）；内核 Linux 6.18.64。
- 日志：`/tmp/m9w24_run.out`、`/tmp/serial_m9w24.log`；runner：`TRIAL_ELF=k618m9w24.elf TRIAL_DTB=k618m9w17b.dtb SLOG=/tmp/serial_m9w24.log python3 -u /tmp/m9w19_run.py m9w24 12`。
- **M9 Type B 汇总统计**：warmup=0（默认/纯 HEAD）：自 m9w15 起 **58/59 好（98.3%）**（m9w15 3/3、m9w16 1/1、m9w17c 1/1、m9w18b 6/6、m9w19 A 12/12 + B 11/12、A0 12/12、m9w24 12/12）；warmup=1：**10/24 好（41.7%）**（m9w18 5/12、m9w22 3/6、m9w23 2/6）；pace 无差异（A0 12/12、去 pace 6/6、A/B pace wait 极少）；pre-m9w15（warmup=0，无 warmup 代码）**7/17 好（41%）原因未定**。
- **结论（最终态）**：最终代码 = 已推送 HEAD `d9559e98`；warmup/pace 未合入；warmup=0 为默认；warmup=1 使好率降至 ~42%；`tx_pace` 未证实有效；pre-m9w15 7/17 原因未定；12/12 独立确认 46/47 好率不是 warmup/pace 代码在起效。
- 收尾：archiver/runner 已停；`hap.py off` → `off->OK`（17:45，254 down）；无新 commit（HEAD 已推，工作区干净）。

## 35. m9w25：RX poll 批量续排 + rx_hold 防泄漏（commit `e7a8eb05`，已 push）

**起因（lead m08502）**：m9w19 压测 0ms 档（~4.8kpps）2000×1472 丢 40–60%（板收 782–1218/2000）；RX poll 每 10–20ms 才跑一次、每次最多 64 desc；且 `rx_hold[16]` 满后静默丢 buffer → feed 槽泄漏。

**改动**（`bcm6858_xrdp_main.c`，+88/−17；HEAD `d9559e98` → `e7a8eb05`）：
1. `rx_hold[16][5]` → `rx_hold[512][5]`（`BCM6858_RX_HOLD_MAX=512`，= feed 环 fnum），新增 `rx_hold_full` 计数。
2. `bcm6858_rx_consume` 循环内：先 `bcm6858_feed_flush`；若 `rx_hold_n >= 512` 则 `rx_hold_full++` 并 break（不推进 r0ri、不丢 buffer，留待下轮）；payload 拷贝改 `memcpy_fromio`（替代逐字节 readb）。
3. 新 `bcm6858_rx_pending()`（读 ring0 wi/ri）；`bcm6858_net_rx_poll_work` 改为循环：每次 `rx_consume(...,256)`，单轮预算 ≤1024 desc 或 4 ms（ktime），ring0 未空 → `schedule_delayed_work(...,0)` 续排；hold 满/出错/空 → 3 ms。统计口径保留 `rx_polls/rx_events/rx_drained`，poll 日志加 rounds；`RXPROBE M9Y netdev` 行加 `hold=u/512 hold_full=u`。
4. 保持 warmup=0、无 pace、不改 TX 路径。

**构建**：18:04:22–18:10:00 rc=0；kernel md5 `ec7876808d551a663173c38ac590cc67`；`k618m9w25.elf` md5 `b22b092e0a6d5a98c19e27c06111ba75`（28004360 B）；DTB `05c6fde6da7b3b1d6911c3e57f296b08`（未变，用 `k618m9w17b.dtb`）。部署 `/mnt/c/tftproot/` + 路由器 `/tmp/tftp/`（md5 核对一致）。

**冷启回归**（12 次，18:11:50–18:33:05）：**12/12 好**（base=5/5、late=5/5 全过；b2h=3/3 9 轮、-1 3 轮（t6/t9/t12，脚本统计）；0 WEDGE；`m9y RX poll: ... descs in N rounds` 日志 169 条；M9Y 行 `hold=1/512 hold_full=0`）。日志 `/tmp/serial_m9w25.log`、`/tmp/m9w25_run.out`。→ Type B 不回归（warmup=0 基线 58/59 → 70/71）。

**压测**（第 12 次冷启好 boot 存活期，uptime ~2–7min；路由器 `perl /tmp/icmp_flood.pl 192.168.1.77 <cnt> <size> <iv_ms>`；板计数 `/proc/net/dev` eth0 + debugfs `bcm6858_rx_state`）：
| 测试 | flooder 输出 | 板 eth0 rxΔ / txΔ | rx_drop | debugfs Δ | 结论 |
|---|---|---|---|---|---|
| 基线 | — | rx_pkts=31 tx_pkts=49 | 0 | polls=11739 events=30 hold=1/512 hold_full=0 | — |
| T1 2000×1472 @1ms (1000pps) | sent=2000 recv=1997 loss=0.15% avg 9.09ms elapsed 3.50s | +2000 / +2000 | 0 | polls 12002→12522 (+520), events 31→131 (+100), hold_full 0 | **0 丢包** |
| T2 2000×1472 @0ms (~4.8kpps，发送 ~0.47s) | sent=2000 recv=1996 loss=0.20% avg 11.1ms elapsed 1.97s | +2000 / +2000 | 0 | polls 13989→14433 (+444), events 143→153 (+10), hold_full 0 | **0 丢包**（m9w19 同测试收 782–1218/2000） |
| T3 同 T2 复测 | sent=2000 recv=1996 loss=0.20% | +2000 / +2000 | 0 | polls 16158→16603 (+445), events +10, hold_full 0 | **0 丢包** |
| T4（可选）4000×64 @0ms（短帧 ~13kpps） | sent=4000 recv=1927 loss=51.83% avg 90ms | +1931 / +1931 | 0 | events 187→195, hold_full 0 | 超 ~6kpps 仍丢（ring0/fw 侧；驱动 rx_drop=0） |
- 每次测试后 host ping 5/5（RTT ~0.7–20ms）；路由器 eth1 tx_drop 始终 0；errs=0，hold_full 全程 0。
- 0ms 档 2000 帧发送 ~0.47s（flooder elapsed 1.97s 含 1.5s 收尾 drain）≈ 4.3kpps；T4 短帧 ~13kpps 为短帧高 pps 可选极限（未调优）。
- 剩余上限：短帧 ~6kpps（板收 1931/4000）；长帧 4.8kpps 已 0 丢；更高速率未测。

**收尾**：commit `e7a8eb05`（"bcm6858: batch RX polling and make the feed hold queue leak-free"）已 push `origin/master`；驱动无未提交改动；HA off → `off->OK`。脚本：`/tmp/m9w25_stress.py`。

## 36. m9w26：多口静态只读 A 组 dump（纯只读；2/2 冷启好；未 commit）

- TAG/镜像：`TAG=m9w26`，`k618m9w26.elf`（md5 `5880bbdf3f5af76b3716656bb49006e6`，28004360 B；kernel.bin `8afc5c49a7f401468cabec2d342548cb`）+ `k618m9w17b.dtb`（md5 `05c6fde6da7b3b1d6911c3e57f296b08`，未重编 DTB）。基线 HEAD `e7a8eb05`，工作树仅 `bcm6858_xrdp_main.c` +214 行（未 commit）。
- 改动（仅只读打印，不改任何写入路径/端口1 行为）：新增 `bcm6858_m9w26_mpa_dump(priv, tag)` 输出 `M9MP[tag] A1..A7`；在 `bcm6858_netdev_init` 的 `c0_aux("boot")` 后调用（tag=boot）；debugfs `bcm6858_rx_state_write` 增 `mpa` 命令（tag=cmd）。A3 MDIO 用 `bcm6858_mdio_c22_read_locked` 只读寄存器；A8 走串口 `ip link/-d link/addr/-s link`。
- 冷启 2 次（t1/t2，均好 boot，无 Oops）：boot 43 行 + cmd 43 行 dump；两轮 boot dump 仅 2 项动态差（q161 `PDFIFO_PTR` t1=0x909/t2=0x0；`schedq[1].prefetch` t1=1/t2=0），静态配置完全一致。host ping `-c5` 5/5 0% loss（t1 RTT 65.5/35.4/14.9/14.6/34.3 ms，t2 43.2/23.9/23.5/23.1/22.8 ms），抓包见 ARP Request/Reply + ICMP 双向。日志 `port/owrt-test/logs/board-m9w26-t{1,2}.log`（/tmp/serial_m9w26.log）。
- A 组实读（t1=t2 除注明）：
  - A1 `LPORT_CNTRL=0x00000210`（P4_MODE=1、GPORT_SEL_4=1，port0..3 均 EGPHY）；`LPORT_REVISION=0x00010100`；`QEGPHY_REVISION=0x0`；`MAB_CNTRL=0x00001010`（GMII_RX_RST/TX_RST=0，bit4/bit12=1）；`MAB_TX_WRR=0x00011131`（P4..P7 权重 1/3/1/1、ARB_MODE=1 ← CFE 原值 0x11111 + 驱动对 P5 OR 2）；`MAB_STATUS=0`。
  - A2 `QEGPHY_TEST_CNTRL=0x8`；`QEGPHY_CNTRL=0x00001080`（PHY_PHYAD=1、**EXT_PWR_DOWN=0x0 四口全上电**、PHY_RESET=0、CK25_EN=1）；`QEGPHY_STATUS=0x00000522`（PLL_LOCK=1、RCLK_LOCK=0x2）。
  - A3 MDIO addr1/2/3/4 **全为 id `0xae025381`**；addr2(LAN1) `bmcr=0x1000 bmsr=0x79ed(LSTATUS=1 ANEG=1) anlpar=0xc5e1 stat1000=0x0e00`；addr1/3/4 `bmcr=0x1000 bmsr=0x79c9(LSTATUS=0 ANEG=0) anlpar=0 stat1000=0x0e00`；errs 全 0。
  - A4 port1 `CTRL=0x5003 MODE=0x20 TX_CTRL=0xc810 RX_CTRL=0x2400 RX_MAX=0x5f2(1522) PAUSE=0xffe1c000 TX/RX_SA=207852c97d3c`；**port2/port3 `CTRL=0x5003 MODE=0x20 TX_CTRL=0xc813 RX_CTRL=0x2400 RX_MAX=0x5ee(1518) PAUSE=0xffe1c000 SA=0`**（CFE 已使能 TX/RX/MODE，仅缺 SA）；XLMAC_CONF 0x00..0x1c=0、0x20=0x45。
  - A5 `flow287=0x0000(vp0) flow289=0x0800(vp1) flow291=0x1000(vp2) flow293=0x1800(vp3) flow295=0x2000(vp4)` → **LAN1=289、LAN2=291、LAN3=293、port4=295 定案**（`be16(m1+0x24e)` 是 port4）。
  - A6 BBH_RX0..3 `ENABLE=0x3`、`SBPMCFG=0x0f`、`BBCFG RX0..2=0x00301216 / RX3=0x00301215`、`DISPVIQ=0x4/0x101/0x202/0x303`；BBH_TX1..3 同配置（`DDRCFG=0x20200001 SBPMCFG=0xc02 PDBASE=0x90000 PDSIZE=0x80008 BBCFG=0`）。
  - A7 QM g0 `RNRC=0x00010100 QCFG=0x00ff00a0 PDFIFO_CFG=0x0 UPDFIFO_CFG=0x2a40`；FULL/NOTEMPTY/POPRDY[5]=0；q161 `PDFIFO_PTR=0x909/0x0` `HEAD=TAIL=0x1aeec/0x1aef0` `SZ=0x400003 CFGA=0x603c60 CFGB=0x80000000`；**q162/q163 `QCTX=0 PDFIFO_PTR=0 HEAD=TAIL=0 SZ=0x400003 CFGA=0x603cc0/0x603d20 CFGB=0x80000000`**；DSTM schedq[0..7] bbq={4,1,2,3,0,5,6,0} sched={4,1,2,3,0,5,6}，[0,2..6] en=1，[1] prefetch=1/0；basicsched[0..3] w0..3=`00ff4231/0/4/0, 00ff1231/0/1/0, 00ff2231/0/2/0, 00ff3231/0/3/0`；bbh_tx_queue_id[0..1]=0,0；`0x2a95=0xa0`；`0x2a26/27=0`；`0x2a00=0x50034c04 0x2a04=0x50035003`；update_fifo_table 0x2a40..0x2a5c=全 0。
  - A8 `eth0` master `br-lan`，br-lan 有 `192.168.1.77/24` + secondary `192.168.1.1/24`，eth0/br-lan MAC `20:78:52:c9:7d:3c`。
- 结论：见 `m9-multiport-recon.md` §5.1（flow 289/291/293 定案；BBH_RX1..3 存在且使能；QEGPHY 四口已上电；XLMAC port2/3 CFE 已开仅缺 SA；DQM q162/q163+DS_TM sched 2/3 已就绪）。LAN2/3 最小改动＝XLMAC port2/3 SA + 驱动 `port_cfg` 化 + TX `first_level_q=162/163` + RX desc `vp` demux。
- 收尾：`hap.py off` → `AFTER: off -> OK`，192.168.1.254/192.168.1.77 ping FAIL（板关）；未写 eMMC。

## 37. m9w27：多口参数化（MP-B1）——LAN2/3 XLMAC/PHY + BBH_TX2/3/q162/q163 内部 TX 验证（3 冷启；commit `2fd7d56e` 已 push）

- TAG/镜像：`TAG=m9w27`，`k618m9w27.elf`（md5 `7e1b1fc0a36c390e4484aa804de6b495`，28004360 B；kernel.bin `7a5b24fc5f728002eeeae21b72d28f9c`）+ 默认 `k618m9w27.dtb`＝`k618m9w17b.dtb`（md5 `05c6fde6da7b3b1d6911c3e57f296b08`，未重编）+ 多口变体 `k618m9w27_mp.dtb`（md5 `2b2e515b846df2ace6fdbc699beffffd`：bootargs 追加 `bcm6858_xrdp.lan_ports=0xe bcm6858_xrdp.tx_lport=1`）。基线 HEAD `e7a8eb05` + 未提交（m9w26 只读 dump + m9w27 改动）。
- 改动（一次一个变量；默认参数保持 LAN1 行为）：
  - 模块参数 `lan_ports`（默认 `0x2`）、`tx_lport`（默认 `1`）；位图 `BIT(lport_idx)`：bit1/2/3=LAN1/2/3。
  - 端口表 `bcm6858_mp_ports[] = {{1,1,1,161,289,2},{2,2,2,162,291,3},{3,3,3,163,293,4}}`（port,lport_idx,bbh_tx_inst,first_q,flow,phy_addr）+ `bcm6858_mp_mac_base={20,78,52,c9,7d,3c}`（第 n 口 MAC 末字节 +n−1；`…7d:3d`/`…7d:3e`）。
  - `stage3_lport` → `stage3_port(priv, mp, mac)` + `stage3_lports()`：port1 原逻辑不变（LPORT_CNTRL 清 BIT1|BIT8、QEGPHY、MAB WRR `|BIT(16)|BIT(4+port)`、MAB 清 BIT(port)|BIT(8+port)）；**port2/3 不写 LPORT_CNTRL/QEGPHY/WRR**，只清本口 GMII reset 位；XLMAC 初始化全口同序列（soft reset 脉冲、TX_CTRL=0xc810、RX_CTRL 清 bit2、PAUSE 清 bit17/18、EEE 清 bit0、RX_MAX 1522、SA=本口 MAC、MODE=0x20、CTRL=0x5003）。`bcm6858_xlmac_base(port)`：port1@lport+0x400（XLMAC1）、port2@+0x800、port3@+0xc00。
  - `netdev_init`：eth0 MAC=tx_lport MAC；新增 `m9w27: lan_ports=0x%x tx_lport=%u (enabled: …)` 与 `m9w27 TBL check`（QM g0 + q161/162/163 DQM CFGB/HEAD/TAIL/PDFIFO_PTR + schedq w0）。
  - link watcher 按 `lan_ports` 轮询 PHY2/3/4（`PHY%d poll` 日志）；`last_link[4]` 按 lport 索引。
  - `bcm6858_hw_tx` → `bcm6858_hw_tx_port(priv, frame, len, tag, verbose, lport)`：`tx=bbh_tx_inst(mp->bbh_tx_inst)`、`first_q=mp->first_q`；`bcm6858_hw_tx()` wrapper 用 `tx_lport`。
  - RX：`rx_consume` 解码 `vp=(b[8]>>1)&0x1f`、`lan=b[8]>>7`；统计 `rxvp_ok/rxvp_unknown`，前 16 帧打印 `m9w27 RXVP[%lu]: b8=.. b9=.. b10=.. b11=.. vp=.. lan=.. flow=.. plen=.. ridx=..`；`M9W10 STAT` 行尾追加 `rxvp=ok/unknown`。
  - debugfs `mp_tx <lport> <count>`：经 `hw_tx_port` 发 count 帧 60 B 测试帧（dst ff:ff:ff:ff:ff:ff、src=本口 MAC、type 0x88b5、"M9MPTX"、frame[20]=lport、frame[21]=seq）；打印 start/done（sent/consumed_ok/last_rc/DQM push-pop 增量/q161..163 HEAD/TAIL/PDFIFO_PTR）与 `BBH_TX%u delta`（0x700..0x73c 13 计数）。
- 冷启结果（3 轮）：
  - t1（默认 `k618m9w27.dtb`）：`lan_ports=0x2 tx_lport=1 (enabled: LAN1)`；host ping 事前/事后 **5/5 0% loss**；`echo "mp_tx 2 2"` → `m9w27 mp_tx: lport 2 not enabled (lan_ports=0x2)`、`rc=-22`；RXVP 12 帧：`b8=82 b9=00 b10=00 b11=14 vp=1 lan=1 flow=0`（plen 60/98，ridx 738…）；PHY3/4 poll=0。
  - t2（`k618m9w27_mp.dtb`）：`lan_ports=0xe tx_lport=1 (enabled: LAN1 LAN2 LAN3)`。port2/3：`LPORT_CNTRL=0x00000210 (untouched)`；QEGPHY untouched（`TEST_CNTRL=0x8 CNTRL=0x1080 STATUS=0x522 PLL_LOCK=1`）；XLMAC2 before→after：`CTRL=0x5003 MODE=0x20 TX_CTRL=0x1100000c813→0x1100000c810 RX_CTRL=0x2400 RX_MAX=0x5ee→0x5f2 SA=0→0x207852c97d3d`；XLMAC3 同，`SA=0→0x207852c97d3e`。PHY3/4 `bmsr=0x79c9 link=0`（PHY2 link=1 1000/full）。host ping 事前/事后 5/5 0% loss。
    - `mp_tx 2 8`：`sent=8/8 consumed_ok=8 last_rc=0`；DQM push=pop 82231→82240（+9，含并发 ka 1 帧）；q162 `HEAD 0→36 TAIL 0→36`、PDFIFO_PTR→0；`BBH_TX2 delta: SRAMPD=8 SRAMPKT=8 SRAMBYTE=480`，DDRPD/PDDROP/STSCNT/STSDROP/MSGCNT/MSGDROP/FLUSHPKTS/LENERR 全 0。
    - `mp_tx 3 8`：`sent=8/8 consumed_ok=8 rc=0`；DQM 82254→82262（+8）；q163 `HEAD 0→36 TAIL 0→36`；`BBH_TX3 delta: SRAMPD=8 SRAMPKT=8 SRAMBYTE=480`、LENERR=0。q161 正常推进（110832→110836→110892）。
  - t3（`k618m9w27_mp.dtb` 复验）：lan_ports=0xe；XLMAC2/3 同值、PHY3/4 link=0；host ping 事前/事后 5/5 0% loss。`mp_tx 2 8`：8/8、DQM 82261→82270（+9）、q162 0→36、`BBH_TX2 SRAMPD=8 SRAMPKT=8 SRAMBYTE=480`；`mp_tx 3 8`：8/8、DQM 82283→82292（+9）、q163 0→36、`BBH_TX3 SRAMPD=8 SRAMPKT=8 SRAMBYTE=480`。
  - 验收：默认 1/1 + mp 2/2 冷启好；内部 TX 8/8 通过且 2 次 mp 冷启可重复；LAN1 ping 无回归。
- 说明/限制：RXVP 的 `flow` 解码公式未定（打印 0；vp/lan 由 `b8=0x82` 解出 vp=1/lan=1）；LAN2/3 的 vp（预期 2/3）未测（PHY3/4 无 link、未插线），待 m9mp-c 分 netdev；BBH_RX1..3 的 RX 未打流。（**补记（m9w31a）**：vp=2/3 已于 m9w29/m9w30 实测；LAN2/3 物理打流已通过，见 §39/§40。）首次构建因 `hw_tx_port` 重复声明失败（脚本残留），删重复块后重编 rc=0。
- 收尾：commit `2fd7d56e`（"bcm6858: parameterize LAN ports; bring up LAN2/3 XLMAC/PHY and observe RX vp"）已 push `origin/master`；HA off → `off->OK`，192.168.1.254/192.168.1.77 不可达；未写 eMMC。

## 38. m9w28：MP-C1 多 netdev + RX vp demux + 每口 PHY link/carrier + br-lan 三口（7 冷启：6 多口 + 1 回退）

- 任务（lead）：`lan_ports` 默认改 `0xe`；为每口注册独立 netdev（eth0=lport1、eth1=lport2、eth2=lport3，MAC `20:78:52:c9:7d:3c/3d/3e`，`netdev_priv` 记 lport；`lan_ports=0x2` 保持单 eth0 旧行为）；TX 按所属 netdev lport 选 BBH_TX 实例与 `first_level_q=160+lport`（多口忽略 `tx_lport`）；RX 仍单 ring0，`rx_consume` 按 desc `vp` 投递 `skb->dev`（vp=1→eth0、2→eth1、3→eth2；未使能/越界 drop+计数）；每口 phydev（PHY2/3/4）轮询 link→`netif_carrier_on/off`（初始 off，`net_open` 不再无条件 carrier_on），debugfs 打印每口 link；`board.d` 让 br-lan 带三口且不设 wan；冷启 ≥6 好 + `lan_ports=0x2` 回退 1 轮；DTB 仍用 `k618m9w17b.dtb`。
- TAG/镜像：基线 HEAD `2fd7d56e`；`build-m9w28b.log` rc=0（~1 min，仅 base-files/02_network 重打包）；`kernel.bin` md5 `8eb65dbacf58d5224aa7f65b3f4c025a`；`k618m9w28b.elf` md5 `201317840186fa24a77435a5e45d7bb6`（28004360 B，交付名 `k618m9w28.elf`，已拷 `/mnt/c/tftproot` 与 router `/tmp/tftp`，md5 核对一致）；DTB `k618m9w17b.dtb`（`05c6fde6…`）；回退 DTB `k618m9w28_l1.dtb`（md5 `7b4bf26df8279e9e6b16b3a7c71bee22`，bootargs 追加 `bcm6858_xrdp.lan_ports=0x2`）。未重编 DTB。
- 改动：
  - `bcm6858_xrdp_main.c`：`lan_ports` 默认 `0x2`→`0xe`；struct 增 `phydev[4]`、`ndev_by_lport[4]`、`primary_lport`、`rxvp_drop`；`netdev_priv` 改为 `struct bcm6858_net_priv { priv, lport }` + `bcm6858_net_lport()`；`bcm6858_mp_first_lport()`（多口时 `tx_lport` 只用于兼容/单口选择）；`net_xmit` 按所属 netdev lport 调 `bcm6858_hw_tx_port()`；`rx_consume` 解 `vp=(b[8]>>1)&0x1f`，`ndev_by_lport[vp]` 投递（未使能/越界 `rxvp_drop++` 并 drop），保留 `m9w28 RXVP[..] dev=%s` 与 `m9y RX[..] dev=%s`、`rxvp_ok/rxvp_drop`；`link_work_fn` 每口：`mdiobus_get_phy` 绑定 phydev（失败回退 `mdiobus_read`），link 变化 → `netif_carrier_on/off`，日志 `m9w28 LINK: lport=%u phy%u enabled=%u dev=%s link=%d carrier=%d phydev=%s`；`m9w28: %u netdev(s) registered, primary=%s (lport=%d)`；`m9y netdev %s opened (lport=%u carrier=%d)`；`net_open` 不无条件 carrier_on、仅 `netif_carrier_on` 由 link 轮询负责，启 link_work；`bcm6858_net_running_any()` 统一决定 rx_poll/ka/link 轮询（全部 netdev 停止才停）；`bcm6858_netdev_init` 按 `lan_ports` 循环注册（失败 `bcm6858_netdev_free_all()` 回滚）；probe 归一化 `lan_ports`；remove 释放全部。
  - `target/linux/bcmbca/base-files/etc/board.d/02_network`（`nokia,bgw320-505`）：`[ -d /sys/class/net/eth2 ]` → `ucidef_set_interface_lan "eth0 eth1 eth2"`（br-lan 三口，不再设 wan）；否则旧 `ucidef_set_interfaces_lan_wan "eth0" "eth1"`。
  - 插曲：首版误改 `package/base-files/files/etc/board.d/99-default_network`；bcmbca `02_network` 先设 network 且 99 顶部 `json_is_a network object && exit 0` → 成为死代码，br-lan 只含 eth0（前缀构建 ELF md5 `31083a5419d31046c9495f58683c44c8`，7/7 ping 通过但 `BRIF=eth0` 仅 eth0，日志 `board-m9w28pre-t{1..7}.log`）。改到 `02_network` 并还原 99-default_network 后修复（`br-lan: port 1(eth0)/2(eth1)/3(eth2)`）。
- 冷启结果（`k618m9w28.elf` 修正版，7 轮；日志 `port/owrt-test/logs/board-m9w28b-t{1..7}.log`，运行输出 `/tmp/m9w28b_run.out`，串口 `/tmp/serial_m9w28b.log`）：t1–t6 默认 DTB（多口），t7 `k618m9w28_l1.dtb`（回退）。**每轮 hostping base + 事后两次均 5/5 0% loss（14/14 文件 0% loss）**。
  - t1–t6（默认 DTB，多口）：`m9y netdev registered: eth0 mac=20:78:52:c9:7d:3c lport=1 / eth1 …7d:3d lport=2 / eth2 …7d:3e lport=3 (lan_ports=0xe)`；`m9w28: 3 netdev(s) registered, primary=eth0 (lport=1)`；PHY2 `bmsr=0x79ed link=1 aneg-done speed=1000/full dev=eth0 phydev=bound carrier=1`，PHY3/4 `bmsr=0x79c9 link=0 speed=- dev=eth1/eth2 phydev=none carrier=0`；内核 `br-lan: port 1(eth0)` 进 blocking→forwarding，`port 2(eth1)`、`port 3(eth2)` 进 blocking→disabled（carrier=0）；sysfs `NETDEV eth0 carrier=1 oper=up`、`eth1/eth2 carrier=0 oper=down`；br-lan `inet 192.168.1.77/24` + secondary `192.168.1.1/24`；RXVP 11–13 帧全 `b8=82 vp=1 lan=1 flow=0 plen=60/98 dev=eth0`（`rxvp_drop=0`）；`mp_tx 2 8`/`mp_tx 3 8` 均 `sent=8/8 consumed_ok=8 last_rc=0`，q162/q163 HEAD=TAIL（+8 帧），`BBH_TX2/3 delta: SRAMPD=8 SRAMPKT=8 SRAMBYTE=480`、LENERR=0。
  - t7（回退 DTB `lan_ports=0x2`）：`m9w27: lan_ports=0x2 tx_lport=1 (enabled: LAN1 )`；仅 1 netdev eth0；br-lan 只含 eth0；`echo "mp_tx 2 2"` → `lport 2 not enabled`、`rc=-22`；ping 5/5×2；inet `.77/.24` + `.1/24`。
- 结论：MP-C1 验收全过（6 多口冷启 + 1 回退）：3 netdev 注册与 MAC、eth0 carrier=1 / eth1/2 carrier=0、br-lan 三口成员、lan_ports=0x2 回退、LAN1 ping 5/5、RXVP vp=1→eth0、mp_tx 2/3 8/8 均可复现。物理 LAN2/3（PHY3/4 link 与 vp=2/3 实收）留待改线后 m9mp-b2（**补记：已由 §39/§40 完成——外壳 LAN3=lport2 4/6、外壳 LAN2=lport3 2/2**）。
- 限制：eth1/eth2 无 carrier 不做转发；RX 仍单 ring0 轮询（无中断/NAPI）；`tx_lport` 仅单口回退时有效。


## 39. m9w29（MP-B2a）：物理改线到外壳 LAN3（lport2）验证；发现并修复桥 MAC 帧 OTHERHOST 丢包（m9w28c：6 多口冷启 4/6 + 1 回退；修复已由 lead 提交为 587f1bc0）

- 任务（lead）：用户改线，网线插外壳 LAN3；冷启验证 lport2（eth1）：PHY3 link=1、eth1 carrier=1、eth0/eth2 carrier=0、br-lan 三口转发、host ping base+长 ping 0% loss、eth1 RX/TX 计数、RXVP vp=2→eth1、TX 走 q162/BBH_TX2、host ARP/MAC；若 ping 不通抓 ETH1 DQM/BBH_RX/RXVP 日志，不大改；不动 lport3。
- 首轮（m9w29，镜像 `k618m9w28.elf` md5 `201317840186fa24a77435a5e45d7bb6` + `k618m9w17b.dtb` `05c6fde6…`）：PHY3 `link=1`、eth1 `carrier=1 oper=up`、eth0/eth2 `carrier=0`、`BRIF=eth0 eth1 eth2`、inet `.77/24`+`.1/24`；RX 正常（`RXVP[1..] vp=2 lan=1 dev=eth1`，ICMP echo request 98 B 逐秒到达，bridge 层正常）——**但 host ping 5/5→0% loss，tcpdump 无任何板→host 帧**；板 `TX[skb] len=60 consumed=1`（ARP reply 已入 TX 环）。定位：桥 MAC=eth0 MAC（`…3c`）而 eth1 MAC=`…3d`，从 eth1 收到的帧 dst=`…3c`，`eth_type_trans(skb, eth1)` 置 `PACKET_OTHERHOST`，驱动 `rx_consume` 在入桥前直接 `dev_kfree_skb_any` 丢包（`br_handle_frame_finish` 会对 FORWARDING 口把 OTHERHOST 改回 HOST，协议栈才收）。
- 改动（`bcm6858_xrdp_main.c` `bcm6858_rx_consume`；**后由 lead 提交为 `587f1bc0`**）：删除 `PACKET_OTHERHOST` 丢包分支，一律 `netif_rx`（保留统计/日志 + 注释）。构建 `build-m9w28c.log` rc=0；`kernel.bin` md5 `7ee97f117d790a7e3233430e3ac76cac`；`k618m9w28c.elf` md5 `c1576f23113b6a321cf9339d0a2abf97`（28004360 B）；DTB 仍 `k618m9w17b.dtb`（`05c6fde6da7b3b1d6911c3e57f296b08`）；部署 `/mnt/c/tftproot` 与 router `/tmp/tftp`（md5 核对一致）。
- 冷启验证（`k618m9w28c.elf`：6 轮多口 + 1 轮回退；多口日志 `port/owrt-test/logs/board-m9w28c-t{2..6}.log`；**原 t1 多口日志被回退轮覆盖**，回退日志 `board-m9w28c-t1.log.l1`，t1 证据在 `/tmp/m9w28c_run.out` 与 `/tmp/serial_m9w28c.log`；运行输出 `/tmp/m9w28c_run.out`、`/tmp/m9w28c_l1.out`）：
  - 多口 6 轮：**t1/t4/t5/t6 PASS（4/6），t2/t3 FAIL**。PASS 判据：hostping base 5/5 + 长 ping 30/30 + final 5/5 全 0% loss；host 抓包 ICMP echo request → 板 ARP request（60 B 广播 "who-has 192.168.1.100 tell 192.168.1.77"）→ 宿主 ARP reply → 板 ICMP reply（98 B）；`NETDEV eth0 mac=…3c carrier=0 / eth1 mac=…3d carrier=1 / eth2 …3e carrier=0`；`m9w28 LINK: lport=2 phy3 enabled=1 dev=eth1 link=1 carrier=1`；`BRIF=eth0 eth1 eth2`；`RXVP vp=2 lan=1 flow=0 plen=98 ridx=739.. dev=eth1`（≥12 帧）；`mp_tx 2 1`：`sent=1/1 consumed_ok=1`、q162 `HEAD/TAIL 110528→110532`、DQM push/pop +1/+1；`br-lan: port 2(eth1) entered forwarding state`。
  - t2/t3 FAIL 现场（同构）：RX 正常（RXVP vp=2→eth1，ICMP request 逐秒到达）、桥正常，但每次回的是 ARP request（`TX[skb] len=60`）且 host 抓不到板发出的帧；板 TX 侧 **q162 DQM 卡滞**：t2 `33.74 ser=0 → 34.78 ser=1 → 36.71 ser=2`；DQM push−pop 从 ~35 s 起递增（`82236/82235 → 82249/82247 → 82260/82256 → … 82437/82411`），`mp_tx start` 时 q162 `HEAD=110372 TAIL=110504`（积压 132 B=33 tokens ≈ ping 数），而 q161/ka 正常（每 2.16 s pop 4–5、BTx1 `SRAMPD≈10 SRAMBYTE≈600`）、core0 `PC=0x115 EN=1`（idle）、core2 `PC=0x1b7 WK=3` → 与 m9w10 Type B（q161）同族的单队列 TX 卡滞；boot 期（13–15 s）q162 曾有 TX（DQM push=pop 均衡到 82220），卡滞发生在 30 s 后 ping 时。t1 同镜像同线 PASS → 非接线/映射问题。
  - 回退轮（`k618m9w28_l1.dtb`，`lan_ports=0x2`）：`m9w27: lan_ports=0x2 tx_lport=1 (enabled: LAN1 )`；仅 1 netdev eth0；`m9w28 LINK: lport=2 phy3 enabled=0 dev=- link=-1`、`lport=3 … enabled=0`；仅 PHY2 poll；`RXVP drop[1]: vp=2 lan=1 b8=84 plen=60 ridx=738 lan_ports=0x2`（线在 LAN3 而 lport2 未使能，按预期丢弃计数）；未 ping（线不在 LAN1）。
- 结论：物理 **外壳 LAN3 = lport2** 验证通过（4/6 好 boot 下 ping/长 ping/动态 ARP/RXVP vp=2 dev=eth1/q162 TX 均成立）；OTHERHOST 丢包 bug 务实修复；遗留 q162 间歇 DQM 卡滞（2/6）待与 Type B 一族一起收口；外壳 LAN2（lport3）已由 §40 验证；LAN1(5G)（port4）未验。
- 收尾：HA off → `off->OK`，192.168.1.254 不可达；驱动修改（OTHERHOST 修复）随后由 lead 提交为 **`587f1bc0`** 并 push origin/master；未写 eMMC。
## 40. m9w30（MP-B2b）：物理改线到外壳 LAN2（lport3）验证——2/2 冷启好（未复现 q162/163 停摆）

- 任务（lead）：网线从外壳 LAN3 移到**外壳 LAN2**（驱动 lport3 / eth2 / PHY4 / vp=3 / q163 / flow 293）；基线 commit `587f1bc0`（OTHERHOST 修复已由 lead 提交 push）；复用镜像 `k618m9w28c.elf`（md5 `c1576f23113b6a321cf9339d0a2abf97`，kernel `7ee97f117d790a7e3233430e3ac76cac`）+ `k618m9w17b.dtb`（`05c6fde6…`；`/mnt/c/tftproot` 与 router `/tmp/tftp` md5 一致）；冷启最多 4–6 次直到取得好 boot；好 boot 验收：PHY4 link=1（speed/duplex）、eth2 carrier=1/up（eth0/eth1 carrier=0）、br-lan 三口（eth2 forwarding）、host ping base+长 ping（30 s ≥30 包 0% loss）、双向 tcpdump、RXVP vp=3→dev=eth2（b8=0x86）、TX 走 q163/BBH_TX3、eth2 MAC `20:78:52:c9:7d:3e`。
- 驱动：本轮无任何改动（纯验证）。
- 冷启结果（`/tmp/m9w30_run.py 6`，日志 `port/owrt-test/logs/board-m9w30-t{1,2}.log`，串口 `/tmp/serial_m9w30.log`，运行输出 `/tmp/m9w30_run.out`；runner 判据中 `BRIF=` 子串因串口交错误判 False，其余检查全 True；取得 2 个连续好 boot 后手动结束 runner，未跑满 6 轮）：**t1 PASS、t2 PASS（2/2；本轮未复现 q162/163 停摆）**。
  - t1：`m9y netdev registered: eth0 …3c lport=1 / eth1 …3d lport=2 / eth2 …3e lport=3`；PHY4 `link=1 aneg-done speed=1000/full bmsr=0x79ed stat1000=0x7800`（5.14 s 即 link up）、PHY2/PHY3 `link=0`；`NETDEV eth0 carrier=0 oper=down / eth1 carrier=0 oper=down / eth2 carrier=1 oper=unknown`（桥口 oper=unknown，与 m9w29 的 eth1 相同）；`m9w28 LINK: lport=3 phy4 enabled=1 dev=eth2 link=1 carrier=1 phydev=none`；`BRIF=eth0 eth1 eth2`（串口交错为 `IF=eth0 eth1 eth`+`2`）；`br-lan: port 3(eth2) entered forwarding state`；`br-lan` `.77/24`+`.1/24`、BRMAC `…3c`；`eth2: entered allmulticast/promiscuous mode`（入桥）。
  - RX：`RXVP[1..16]: b8=86 b9=00 b10=00 b11=14 vp=3 lan=1 flow=0 plen=98/60 ridx=739.. dev=eth2`（16 条；b8=0x86=(3<<1)|0x80 符合预期；`RXVP drop=0`）；`m9y RX[]` dev=eth2 计数 36。
  - TX：`mp_tx 3 1` → `sent=1/1 consumed_ok=1 last_rc=0`；q163 `HEAD/TAIL 110528→110532`、PDFPTR `0→0x101`；DQM `push/pop 82513→82514`（+1/+1）；`BBH_TX3 delta` 行出现（其值因计数器读清语义回绕，无判据意义）；`m9y TX[mptx] len=60 slot=7 consumed=1 ser=0`；q162 两次好 boot 均为 0（`HEAD=0 TAIL=0`，无 lport2 TX）。
  - host：base ping 5/5 0% loss；长 ping `30/30 0% loss`（t1 min/avg/max=6.299/25.177/37.769 ms）；动态 ARP（del neigh→ping -c3 `3/3 0% loss`→neigh `20:78:52:c9:7d:3c REACHABLE`）；final ping 5/5 0% loss；tcpdump：板 ARP request（who-has 192.168.1.100 tell 192.168.1.77）→ 宿主 ARP reply → ICMP echo request/reply（98 B）。
  - t2：同 t1 全项通过（PHY4 link=1/1000full；RXVP 16 条 vp=3 dev=eth2；`mp_tx 3 1` q163 `110528→110532`、DQM +1/+1；base/long 30/30/final 0% loss；动态 ARP 通过）。
- 结论：物理 **外壳 LAN2 = lport3**（PHY4 / eth2 / vp=3 / q163 / BBH_TX3 / flow 293）验证通过；至此外壳 **LAN4=lport1、LAN3=lport2、LAN2=lport3** 三口物理全部验证；m9w29 的 q162/q163 DQM 间歇停摆本轮 2 次冷启未复现。
- 收尾：HA off → `off->OK`，192.168.1.254 不可达；未写 eMMC；驱动无改动（HEAD `587f1bc0` 干净）。**提醒 lead：线缆最终应移回外壳 LAN4（= lport1 / eth0 / PHY2 / vp=1 / q161 / flow 289）做 LAN1 回归。**


## 41. m9w32（MP-B2 收尾）：线回外壳 LAN4 做 LAN1 回归——6/6 冷启好、0 停摆（`k618m9w28c.elf`，基线 `587f1bc0`）

- TAG/镜像：`TAG=m9w32`（纯回归，驱动/DTB 无改动）；`k618m9w28c.elf`（md5 `c1576f23113b6a321cf9339d0a2abf97`，28004360 B；kernel `7ee97f117d790a7e3233430e3ac76cac`）+ `k618m9w17b.dtb`（md5 `05c6fde6da7b3b1d6911c3e57f296b08`）；已部署 `/mnt/c/tftproot` + router `/tmp/tftp`（md5 一致）；基线 HEAD `587f1bc0`（工作树干净）。
- 线位：网线已由用户移回 **外壳 LAN4（= lport1 / eth0 / PHY2 / vp=1 / q161 / BBH_TX1 / flow 289）**。
- 流程（`/tmp/m9w32_run.py` 6 轮不早停；`/tmp/serial_arc_m9w32.py` → `/tmp/serial_m9w32.log`；`/tmp/m9w32_run.out`）：每轮 `boottag2` 冷启 → 板侧 NETDEV/BRIF/BRMAC/ip/`link`+`stats` → host base ping（`/tmp/hostping-m9w32.sh`：静态 neigh `.3c`、tcpdump 14 包、`ping -c5`）→ 长 ping 30 包 → 动态 ARP（删 neigh→`ping -c3`→neigh→恢复静态）→ 板侧 `ip -s link` eth0/1/2 + `mp_tx 2 8` + `mp_tx 3 8` + `stats` + `link` → host final ping（`_t{n}c`）→ 存 `port/owrt-test/logs/board-m9w32-t{n}.log`。
- 结果：**6/6 冷启全好（t1–t6，0 WEDGE/0 停摆）**：

| 轮 | 冷启 | PHY2 | eth0/1/2 carrier | br-lan 三口 | base/长/final（0% loss） | 动态 ARP | RXVP vp=1→eth0 | `mp_tx 2 8` / `3 8` | q161（`stats` cmd 后） |
|---|---|---|---|---|---|---|---|---|---|
| t1 | 好 | link=1 1000/full | 1/0/0 | eth0 forwarding | 5/5、30/30、5/5 | 3/3 0%、REACHABLE | 16 条（drop=0） | 8/8、8/8 | push=pop=82538，PDFPTR=0，hd=tl=111724 |
| t2 | 好 | link=1 1000/full | 1/0/0 | eth0 forwarding | 5/5、30/30、5/5 | 3/3 0%、REACHABLE | 16 条（drop=0） | 8/8、8/8 | push=pop=82550，PDFPTR=0，hd=tl=111772 |
| t3 | 好 | link=1 1000/full | 1/0/0 | eth0 forwarding | 5/5、30/30、5/5 | 3/3 0%、REACHABLE | 16 条（drop=0） | 8/8、8/8 | push=pop=82552，PDFPTR=0x808，hd=tl=111780 |
| t4 | 好 | link=1 1000/full | 1/0/0 | eth0 forwarding | 5/5、30/30、5/5 | 3/3 0%、REACHABLE | 16 条（drop=0） | 8/8、8/8 | push=pop=82536，PDFPTR=0x808，hd=tl=111716 |
| t5 | 好 | link=1 1000/full | 1/0/0 | eth0 forwarding | 5/5、30/30、5/5 | 3/3 0%、REACHABLE | 16 条（drop=0） | 8/8、8/8 | push=pop=82535，PDFPTR=0x909，hd=tl=111704 |
| t6 | 好 | link=1 1000/full | 1/0/0 | eth0 forwarding | 5/5、30/30、5/5 | 3/3 0%、REACHABLE | 16 条（drop=0） | 8/8、8/8 | push=pop=82544，PDFPTR=0x808，hd=tl=111748 |

- 每轮共同点：`PHY2 poll #1/#60: bmsr=0x79ed bmcr=0x1000 stat1000=0x7800 link=1 aneg-done speed=1000/full ... carrier=1`；PHY3/4 `link=0 speed=-`；`NETDEV eth0 carrier=1 oper=up / eth1 carrier=0 oper=down / eth2 carrier=0 oper=down`；`m9w28 LINK: lport=1 phy2 enabled=1 dev=eth0 link=1 carrier=1`、lport2/3 `link=0 carrier=0`；`br-lan: port 1(eth0) forwarding`、port 2(eth1)/3(eth2) disabled；`m9y netdev eth0 opened (lport=1 carrier=1)`；`m9w28 RXVP[1..16]: b8=0x82 vp=1 lan=1 flow=0 plen=98/60 ridx=738/739.. dev=eth0`（16 条，drop=0）；`mp_tx 2 8` → q162 HEAD/TAIL 平衡（+36）、`sent=8/8 consumed_ok=8`；`mp_tx 3 8` → q163 平衡；动态 ARP 3/3 0% loss 且 neigh `20:78:52:c9:7d:3c REACHABLE`；tcpdump 双向 ARP/ICMP（板 ARP reply / ICMP echo reply 可见）。
- 说明/限制：① 本轮纯回归，驱动/DTB 无改动；② runner 自带判据在 t1–t5 报 `brif` False 是串口打日志与 shell 回显交错（`BRIF=e[...]` / `NETDEV $[...]`）造成的字符串比较伪失败；日志复核（去 kernel 行后 `BRIF=eth0 eth1 eth2`，t2 的 echo 回显被串口打断但 `br-lan: port 2/3` 行、`m9w28 LINK` 行与三口 ping/ARP 证据齐全）确认 **6/6 实质通过**；③ OTHERHOST 修复（`587f1bc0`）对 LAN1 无回归（RXVP 16 条 vp=1 全投 eth0、ping/ARP 正常）；④ 6 轮均未遇 q161/q162/q163 TX 停摆（WEDGE=0）；⑤ 未写 eMMC，未改代码。
- 收尾：HA off → `off->OK`，192.168.1.254 不可达（板关机）；archiver/runner 进程已清；git 树干净在 `587f1bc0`；线缆在外壳 LAN4（lport1）。
- 下一步（lead 指示 m9w33，只读打印 bug 修复+诊断准备）：m9w27 TBL 读 q162/q163 schedq 用 `0x1800+162*8` 应为 `0x1800+2*8`；`btxrst`/m9w27 的 BBH_TX2 计数只打/写实例 1（`0x82d04000`），应按 lport 选实例 2/3（`0x82d08000`/`0x82d0c000`）；`mp_tx`/`m9z4` 同类；新增 `treg` 式诊断命令（12–20s、30–40s 窗口抓 0x1808、q162 schedq、BBH_TX2/BTx、q162 DQM HEAD/PDFIFO_PTR）；txb 单变量试验留到诊断轮。

## 42. m9w33a（只读诊断命令，不上板）+ m9w33b（线在 LAN3/lport2，8 次冷启诊 q162 停摆）（2026-12-29 23:00–23:50）

- **m9w33a（只编镜像，不上板）**：基线 HEAD `587f1bc0`，工作树含未 commit 的 m9w33a 诊断改动（仅 `bcm6858_xrdp_main.c`）。
  - 修两处只读打印 bug：① `m9w27 TBL` 的 schedq 索引改为 `q-160`（原按 q 越界错位）；② `btx_dump`/`btxrst`（及 m9w27 `mp_tx`/`m9z4` 同类）按 lport 选 BBH_TX 实例 1/2/3（`0x82d04000/0x82d08000/0x82d0c000`）。
  - 新增只读命令（debugfs `bcm6858_rx_state` 写入）：`txdiag [lport]`（一次快照：QM SW_RST/EGRESS_FLUSH、core0 M0 schedq[1..3] 按 q-160、0x2a28/0x2a2c、0x2a40..4c、0x2a80、c0/c2 PC/PROF/WK、lport1–3 q161–163 PDFIFO/HEAD/TAIL/pend/TV/DV/NE/PR/FULL/QCTX/CFGB/DQM push/pop、BBH_TX1–3 清读计数、BBH_RX0–3、q161-old 汇总含 `tx_att`/`ser`/`ka_sent`/`rxvp`）；`txmon <secs> <ms>`（定时采样，环形 128×384B，**不持 tx_lock**、不读清/ack 寄存器）；`txmonlog <n>`；`txmonstop`。`tx_att_total/ok/fail/ser` 在 `hw_tx_port` 出口累计（`ser` = 预等待 DQM 清空 4 ms 超时次数）。
  - 构建 rc=0：kernel `984e671df98e8d48ef0d553bceedc586`；`k618m9w33.elf` md5 `5665d56e64aacae214fdf52a32832c3b`（28,004,360 B）+ `k618m9w17b.dtb`（`05c6fde6da7b3b1d6911c3e57f296b08`，未重编）；已部署 `/mnt/c/tftproot` 与 router `/tmp/tftp`（md5 一致）。
- **m9w33b（线在 外壳 LAN3 = lport2/eth1/PHY3/vp=2/q162/flow 291）**：镜像 = `k618m9w33.elf` + `k618m9w17b.dtb`；每轮：`hostping base`（5×ICMP）+ `长 ping 40 包`（t≈9–49 s），后台 `txmon 12 250`（t=10 起）+ `txdiag`（t=23）+ `txmon 14 250`（t=28 起）+ `txdiag`（t=43），收尾 `txmonlog 999; txdiag; link; mp_tx 2 8; mp_tx 3 8; stats; ip -s link eth1/eth2`。runner 用 BusyBox `/proc/uptime` 轮询，但 `sleep 0.2` 在 BusyBox sh 报 `invalid number` → 循环空转（`cut` fork + 串口 `sleep: invalid` 刷屏；t1 txmon 实际 ~18.5 s 起；t2/t5/t7 收尾命令输入被挤丢未执行完）。结果 **8 次冷启：7 好 / 1 坏（t1）**。
  | # | 结果 | 说明 |
  |---|---|---|
  | t1 | ✗ | 坏 boot（q162 停摆，见下）；base 5/0、long 40/0（100% loss） |
  | t2 | ✓ | base 5/5、long 40/40（0% loss） |
  | t3 | ✓ | base 5/5、long 40/40 |
  | t4 | ✓ | base 5/5、long 40/40；`mp_tx 2 8` 8/8、`mp_tx 3 8` 8/8 |
  | t5 | ✓ | base 5/5、long 40/40 |
  | t6 | ✓ | base 5/5、long 40/40；`mp_tx 2 8`/`3 8` 8/8 |
  | t7 | ✓ | base 5/5、long 40/40 |
  | t8 | ✓ | base 5/5、long 40/40；`mp_tx 2 8` 8/8 |
  - 好 boot 特征（t2/t4/t6/t8 等）：`m9w28 LINK: lport=1 phy2 link=0 carrier=0 / lport=2 phy3 link=1 carrier=1 / lport=3 phy4 link=0 carrier=0`；`br-lan: port 2(eth1) entered forwarding`；RXVP[1..16] `b8=84 vp=2 lan=1 dev=eth1`（drop=0）；`BBH_TX2: SRAMPD=10 SRAMBYTE=1484`（= 早期 10 帧长度和 130+170+110+86+86+342+190+90+90+190，23 s 时；43 s 时 26/2586）；q162 `PDFIFO_PTR` 全程 WR==RD（0808/0000/0101/0909 循环）、DQM HEAD==TAIL、TV/DV=0、NE/PR=0；`tx_att ser=0`；`mp_tx 2 8` 8/8（BBH_TX2 delta `SRAMPD=8 SRAMPKT=8 SRAMBYTE=480`、q162 HEAD 110560→110592、DQM push/pop +8）。m9w33a 两处修正已验证：schedq 打印为 `01010130/01020210/01030310`（sched_idx=1/2/3 正确）；`BBH_TX2` 实例计数随 q162 流量变化。
  - **t1 坏 boot 停摆签名（250 ms 级轨迹）**：
    - 18 s 前正常：15.17–17.51 s 有 10 条早期 TX[skb] len=130/170/110/86/86/342/190/90/90/190 consumed=1 ser=0；24.70 s 起 host ping 抵达（RXVP vp=2 dev=eth1、plen=98）；24.744 s 起 board 发 4 条 ARP 请求（TX[skb] len=60，consumed=1，但 host tcpdump 只见 14 条 ICMP echo request、无任何板→host 帧）；28.555 s 第 4 条起 `ser=1`→`ser=2`（预等待超时；43 s `tx_att total=162 ok=162 ser=132`，70.6 s `total=292 ser=392`）。
    - q162 `txmon` 轨迹：23.57–24.45 `hd=tl=110360`、`pp=0909`；24.75 `110364`、`0909`；25.94 `110368`、`0900`；27.05 `110372`、`0901`（WR=1 RD=9）→ **此后 `hd` 冻结 110372、`pp` 冻结 0901，`tl` 持续增长**：28.75 110376（pend 1）→ 43.06 110424（**pend 52**）→ 70.6 110504（**pend 132**）；q162 NE/PR 由 0→`0x4`；TV 15/1014、DV 13/858（43 s）→ 35/2442、33/2322（70.6 s）。
    - `BBH_TX2`：23.06 `SRAMPD=10 SRAMBYTE=820`（**异常**：好 boot 同刻 1484；10 帧总长 1484，坏 boot 10 个 PD 只计 820 字节）；43.06 清读后 `SRAMPD=1 SRAMBYTE=0`；70.6 `0/0` → 停摆后在 BBH_TX2 侧只处理 1 个 0 字节 PD（与 m9w10-t1 `SRAMBYTE=0` 同型）。
    - 其余：q161（ka）全程正常（HEAD/TAIL 推进、`ka_sent=137`、PDFIFO 平衡、BBH_TX1 每 2 s 3–8 帧）；core0 `PC=0x523 PROF=0x16000`（早期 0x388，idle 线程轮转）、core2 `PC=0x1de WK=3 PROF=0xe000`（存活）；`qm SW_RST=0 EGRESS_FLUSH=0`、0x2a28/0x2a40/0x2a80 全 0；停摆后 `m9y TX[skb]` 仍 `consumed=1 ser=1/2`（core2 继续消费 ring→DQM push）。
  - 结论：t1 停摆点位于 **DQM→QM pop / QM→BBH_TX2 PD FIFO** 侧（DQM hd 冻结且 NE/PR=0x4、PDFIFO WR≠RD、BBH_TX2 0 字节 PD）；驱动新增 `ser` 计数可作停摆指示（好 boot 恒 0）；m9w33a 诊断命令工作正常、无卡死。
- 收尾：HA off `off->OK`（192.168.1.254 不可达、ping FAIL）；archiver/runner 进程已清；git HEAD `587f1bc0`，工作树仅 `bcm6858_xrdp_main.c`（m9w33a 诊断改动，未 commit，按要求保留）；日志 `port/owrt-test/logs/board-m9w33b-t{1..8}.log`（t1 435,594 B；t2 445,916 B；t3 423,115 B；t4 428,985 B；t5 454,479 B；t6 431,142 B；t7 422,214 B；t8 431,068 B）、`/tmp/serial_m9w33b.log`、`/tmp/m9w33b_run.out`。

## 43. m9w33b2（read-only 取证，线在 LAN3/lport2）：首个坏 boot 保留现场 + 停摆后快照（2026-12-30 00:00–00:05）

- 工具：`k618m9w33.elf`（md5 `5665d56e64aacae214fdf52a32832c3b`，即 m9w33a 诊断版）+ `k618m9w17b.dtb`（`05c6fde6…`）。脚本 `/tmp/m9w33b2_run.py`、`/tmp/serial_arc_m9w33b2.py`。
- **trial 1 = 坏 boot（首包即卡，q162 停摆）**：host base 5/0（100% loss）、long 40/0。线在 LAN3 确认：`lport=1 phy2 dev=eth0 link=0 carrier=0 / lport=2 phy3 dev=eth1 link=1 carrier=1 / lport=3 phy4 dev=eth2 link=0 carrier=0`；`PHY3: bmsr=0x79ed stat1000=0x7800 link=1 aneg-done 1000/full`。
- 停摆前时间线（kernel 时间，来自串口）- 13.31–13.46 s 三口 br-lan 加入（eth1 forwarding，eth0/eth2 disabled）；13.4–15.1 s 10 条早期 TX[skb]（130/170/86/86/110/90/342/190/90/190，slot 轮转，consumed=1 **ser=0**）；15.1–26.5 s 无 TX。
- 首包：26.58 s host ping #1 抵达 → `RXVP[1] vp=2 dev=eth1 plen=98` → 26.60 s `TX[skb] len=60 slot=0 consumed=1 ser=0`（ARP 请求，未上线）→ 27.57/28.57/29.57 s 继续 RXVP vp=2 → 27.66/28.70/29.83 s 继续 TX len=60 consumed=1；**29.83 s 起 ser=1 → 30.53 s ser=2**（预等待超时）；之后 TX len=60/174 持续 consumed=1 ser=2（33.63、34.66、35.70、…、270.58 len=174）。host tcpdump 只见 host 发 ICMP echo request，无任何板→host 帧。
- **脚本缺陷（已定位）**：本批 plan 单行 > 512 B，串口 tty 行缓冲截断在 ~510 字符（`echo "txdiag 2" > /sys/kernel/debug/bcm685`），shell 停在 PS2 续行提示 `>`，**计划中的 txmon/txdiag 全部未执行**（故本坏 boot 无首包时刻 MON 轨迹）；用 `;` 串 60 个 echo 的 598 B 测试复现截断点（T01..T51 执行、T52.. 丢失）。修复：改为**主机侧按 uptime 定时逐条发送短命令**（每条 < 200 B，见下）。
- 坏 boot 现场快照（保留现场、只读，uptime≈358 s；sched 等前期），`/tmp/m9w33b2-t1-snap.txt`：
  - `txdiag 2` / `txdiag`：`QM SW_RST_CTRL=0 EGRESS_FLUSH_QUEUE=0`；c0 `PC=0x13c PROF=0x16000 WK=0`（第一次 c0 PC=0x3b，同一 tick 内 PC 在变：0x3b↔0x388 交替，**不是稳定 idle**）；c2 `PC=0x1de WK=3 PROF=0xe000`；schedq[1..3] w0 = `01010110 / 01020230 / 01030310`（**schedq[2] byte3: 0x10→0x30**（较 m9w33b t1 `01020210`，位 0x20 置位，疑 prefetch/qbm 位）；schedq[2] w1=`00000100`）；`0x2a28=0 0x2a2c=0 0x2a40..4c=0 0x2a80=0`；
  - `q162`: `PDFIFO_PTR=0x00000901 (WR=1 RD=9)`、`DQM HEAD=110372 TAIL=110508 pend=136`、`SZ=0x00400003 CFGA=0x00603cc0 CFGB=0x80000000 ST=0x0003ff78`、`TV=36/2616 DV=34/2496 NE=0x4 PR=0x4 FULL=0`、`QCTX=0 DQM_push=83636 pop=83602`；
  - `q161`: 正常 `PDFIFO=0x0101 hd=tl=5632 ST=0x40000 TV/DV=0 NE/PR=0x4`；`q163` 未用（0/0）；
  - `BBH_TX2`: **SRAMPD=11 SRAMPKT=11 SRAMBYTE=782**（好 boot 10 帧=1484；本 boot 11 PD 仅 782 字节 → 早期 10 帧就已丢字节；随后清读 0/0/0）；`BBH_TX1: 880/880/52800`；`BBH_TX3: 0`；`BBH_RX0..3` ENABLE=0x3、BBCFG=0x00301216、正常；
  - `q161-old`: `tx_att total=1453 ok=1453 fail=0 **ser=2685**`、`ka_sent=1406 ka_bad=0`、`rxvp=50/0`；
  - 网口统计：eth1 `rx 51 包 / 4770 B`、`tx 47 包 / 3566 B`；eth0 全 0；`/proc/net/arp` 空、`ip neigh show dev br-lan` 空（无表项）；`ip -s link show` 不支持（BusyBox 精简 ip；用 `/sys/class/net/*/statistics/`）。
  - 停摆态 `txmon 4 250` 16 个样本（dt 0.12–3.88 s）：q162 `hd=110372 tl=110508` 恒定、`pp=0901`、`tv=36/2616`、`dv=34/2496`、`ne/pr=4`；q161 `hd=tl` 每样本 +4（ka 4 帧/s 持续），push/pop 同步 +1（lag 34 恒定：83687/83653 → 83690/83656）。
- RX 对照（lead 要求只读对照）：**eth1 link/carrier 正常、RX 正常** —— PHY3 link=1 1000/full、eth1 carrier=1；host 的 50 个 ICMP echo request 全部经 RXVP(vp=2) 交到 eth1（eth1 rx=51 包、RXVP=50、drop=0）；内核侧**未能回 ICMP reply**：ARP 表空（host 用静态 neigh 未发 ARP request；板侧需 ARP 解析 .100 → 其 ARP 请求（len=60）都卡在 q162 TX 里），故内核只产生 ARP 请求（60B）与 IPv6 NS（174B）TX，无 len=98 ICMP reply。→ 问题纯在 TX 路径 q162/DQM→QM→BBH_TX2。
- 与 m9w33b t1 异同：相同——均为**首包（host 首 ping 触发 ARP 请求）即卡**、q162 PDFIFO `0801`→`0901` 型（WR=1 RD=9）、DQM hd 冻结 110372、NE/PR=0x4、BBH_TX2 早期计数偏低（820 vs 1484）、停摆后 0 字节 PD；不同——本次停摆发生在**首个 ping 帧**（26.58 s；m9w33b t1 在 24.70 s 同样首 ping），且 schedq[2]=`01020230`（m9w33b t1 停车时 `01020210`）、本次 `ser=2685`（m9w33b t1 70.6 s 时 392）、本次停摆前 `txmon` 未跑成（脚本截断）。
- 现场保留：**板子保持运行在坏 boot（HA on，未重启、未 HA off、未写任何寄存器）**，shell 提示符可用；runner 已退出（不再拉起新 trial）。串口捕获曾出现 134.8 s → 270.5 s 断档（Windows COM 中继停顿 ~2.3 min 后恢复），注意后续 100 ms 级采样时串口写入可能丢失。
- 待办：修改脚本为逐条短命令后重跑 m9w33b2（需要重启 → 会丢失当前坏 boot，等待 lead/txb-research 指示）；目标 ≥2 坏 boot 带完整 txmon/txdiag 轨迹。

## 44. m9w33b2 事故与恢复（只读 LKM 误读 QM 空洞 0x82100660 → panic；恢复轮仍是坏 boot；白名单只读快照 + 持续观察）（2026-12-30 00:10–00:45）

- 器材：`k618m9w33.elf`（md5 `5665d56e64aacae214fdf52a32832c3b`；即 587f1bc0 + 未提交 m9w33a 诊断）+ `k618m9w17b.dtb`（`05c6fde6…`）；线在 LAN3（lport2/eth1）。只读 LKM `/tmp/ro_mod/bcm6858_ro.ko`（md5 `7064c34737724712dd732784f7324d12`，`/proc/bcmro`，仅 ioremap+readl，无写）。
- **事故（00:22–00:24）**：为做坏 boot BBH_TX/QM 全量只读对比，首版命令把 QM 整段 `0x82100400 len 0x400` 一次扫到 `0x82100660`（QM 0x630..0x7ff 是空洞）→ `Internal error: synchronous external abort: 0000000096000210 [#1] SMP`、`pc: bcmro_read+0x164/0x25c [bcm6858_ro]`、`Kernel panic - not syncing: synchronous external abort: Fatal exception`、`Reboot failed -- System halted`。板子 halt，原坏现场与 `/tmp/rodump.txt`（RAM）一并丢失。已向 lead 报告，获准恢复并定下**只读硬规则**：一切寄存器只读只能按 AG 白名单逐偏移访问（QM 合法仅到 0x62c；BBH_TX 仅 txdiag/txmon 已验证偏移；宁少勿多；每段读前列出偏移表与来源；单个偏移 abort 无法捕获）。
- **恢复（00:29–00:30）**：HA 断电 12 s → 上电 → CFE → TFTP `k618m9w33.elf` + `k618m9w17b.dtb` 启动成功（`booted True panic False`；`/tmp/serial_m9w33b2.log`）。恢复轮命令补发：`INSMOD` /proc/bcmro 需重启后重传（hex+awk 串口法，33 行×190 字符 → awk 解码 → gunzip → insmod，md5 一致）。
- **恢复轮又是坏 boot**：3 netdev 注册正常（eth0/1/2 MAC …3c/3d/3e lport1/2/3）；`m9w28 LINK: lport=2 phy3 link=1 carrier=1`（eth0/eth2 link=0）；eth1 opened 14.99 s；uptime≈35 s host ping（5 包）→ **5 transmitted 0 received 100% loss**；RX 正常（`RXVP[1..16] b8=84 vp=2 lan=1 dev=eth1`，plen 98/60）；TX `m9y TX[skb] len=60 ... consumed=1 ser=2`（首 ping 起即 ser=2）；`m9z4 TICK` DQM push-pop 差 6–8、BBH_TX1 SRAMPD 8–9/2s（只 60 B ka 帧）。
- **停摆后只读 txdiag（188–190 s，无写）**：q162 `PDFIFO_PTR=0x00000901(WR=1 RD=9)` `DQM HEAD=110372 TAIL=110396→110428(pend 24→56)` `SZ=0x00400003 CFGA=0x00603cc0 CFGB=0x80000000 ST=0x0003ffe8→0x0003ffd8 TV=8/708→12/1062 DV=6/474→10/828 NE=0x4 PR=0x4` `QCTX=0` `DQM_push=82854→… pop=82848…`；q161 正常（`PDFIFO 0x101/0 hd=tl=2952→5632 pend=0 ST=0x40000 TV=DV=0`）；q163 空闲；`tx_att total=751→755 ok=fail=0 ser=1093→1101`、`ka_sent=732→736 ka_bad=0 rxvp=8/0`、wedge=0 stall=0 frozen=0；`c0[WK=0 PC=0x388 PROF=0x16000]` `c2[WK=3 PC=0x1de PROF=0xe000]`；**core0 M0 schedq[1..3] w0/w1 = `01010110/00000100` `01020230/00000100` `01030310/00000100`；两次 txdiag 之间 schedq[1] w0 由 0x01010110 变为 0x01010130（prefetch bit5 动态）**；`0x2a28=0 0x2a2c=0 0x2a40..4c=0 0x2a80=0`；`QM SW_RST_CTRL=0 EGRESS_FLUSH_QUEUE=0`；BBH_TX1 SRAMPD=3 SRAMBYTE=180/次，BBH_TX2/3 全 0；BBH_RX0..2 BBCFG=0x00301216、RX3=0x00301215、ENABLE=3、SBPMCFG=0x8f。
- **本轮缺首包 MON 轨迹**：首包时刻（≈35 s）LKM 尚未装（00:35 才 insmod），故无 t=10–30 s 100 ms 级 txmon。现场保留（HA on、无写寄存器）。
- **AG 白名单只读快照（00:35，88 条命令，3 批，`/proc/bcmro`）**：归档 `port/owrt-test/logs/board-m9w33b2-recovery-snap.txt`（原始 `/tmp/snap-bad2-raw.txt`、`/tmp/snap-m9w33b2-recovery.txt`；注：q268 一项输出丢失后补读：CFGA=0x00606480）。要点：
  - QM：`0x00 ENABLE_CTRL=0x307`、`0x04 SW_RST=0`、`0x08=0x02060000`、FPM_CONTROL=0x00100100、FPM_BASE=0x380000 → 与好 boot 一致；16 组 `g0=00010100/00ff00a0/00000000/00002a40`、`g3=00010201/01000100/00000c00/00000b80`、`g8=00010e01/010c010b/00000a00/00000bc0`，其余 0；`INTR ISR=0x400`，CLK_GATE=0x0f200f01；`DQM_NOT_EMPTY/POP_READY word5=0x4`（q162 位）；q161/q162/q163 `QCTX=0`，q256=0x0e0d、q267=0x0e1d、q268=0x0f1d；`TV q162=12/1062`、`DV q162=10/828`；`PDFIFO q161=0x101 q162=0x901 q163=0`、q267=0x808；`UPDATE_FIFO_PTR g0=0x0c06 g3=0x0804`（g0 0xc06=WR 6 RD 6 平衡；g3 0x804=WR 4 RD 4 平衡）；`QM STAT 0x16010..`：l1=0x149aa/0x392a491?（即 good_lvl1_pkts=844? 不细列）… 以文件为准；`FIFO_STATUS fpm0..3=0x00020040`；`STAT in=0x28600 egr=0 cm=0x88000000 fpf=0x1e`。
  - DQM：`TOKENS_USED=0x124 PUSH=0x149c3 POP=0x149b9`（差 10）；`HD/TL q161=0x23c0/0x23c0`、**q162=0x1af24/0x1af4c（pend 0x28=40）**、q163=0/0；`ST q161=0x40000`、**q162=0x3ffd8**、q163=0x40000；`q161 OL SZ/CFGA/CFGB=00400003/00603c60/80000000`，tokens=80a08800/80f38800；`q162 OL=00400003/00603cc0/80000000`，tokens=80e68800/80e80800；q163 OL tokens=`00000800/805f8800/00000800/00000800`；q256 CFGA=0x00606000；q267=0x00606420；q268=0x00606480。
  - RNR：c0 `GCTRL=0x01ffe701 WK=0 IC=0 IM=0`、PC=0x1ff、PROF=0x16000（THR5+IDLE）、c0 0xc0..0xcc=0；c1 PC=0x0152039d、PROF=0x6000（THR1+IDLE）；c2 WK=3、PC=0x2a1、PROF=0xe000（THR3+IDLE）。quad0：`0x00=0x000400ff`、`0x10/0x18=0xffffffff`、`0x400=0x00018008`、`0x404=0x20073c8f`、`0x440=0x00570021`、`0x500=0x20`、**`0x570 PWRSAVE=0x00000f20`、`0x574 PWRSTS=7`**；**`0x50/0x58/0x70 读到 0xdeadbeef`（6858 未实现）**；`0x800=0`。
  - core0 MEM：`schedq[0..3] w0/w1 = 01040410/01010130/01020230/01030310 各 00000100`；`0x1d40..`：0,0,0xf5,0,0xee,0,0,0；`basic_sched 0x1e00` = 00ff4231/0/4/0、00ff1231/0/1/0、01ff2231/0/2/0、00ff3231/0/3/0；`0x2a24..2a2c=0`；`0x2a40..4c=0`；`0x2a60..7c`: 0,01000000,0,0,0,0,0,0；`0x2a80..84=0`；`0x2a94=0x0000a000`；`0x2af0=0x38`；`0x2c00..1c`: 00280000 f5220200 ef240400 00260600 00200800 002a0a00 002c0c00 00340000；CNTXT c0 全 6 线程同模式 `042c101e b4020818 20000020 042c101e`。
- **持续只读观察（00:40，host 连续 ping 12 包期间，10 次读 ~1 s 间隔）**：**q162 `schedq[2]` 10/10 恒为 `0x01020230`**（bit5 prefetch 置位不落）；q161 `schedq[1]` 继续在 `0x01010130`/`0x01010110` 间翻转（序列 30,30,10,10,30,10,10,10,10,30）；`qm+0x00=0x307`、`qm+0x04=0`。**BBH_TX2 白名单配置（与 BBH_TX1 对照）**：`0x00..0x4c`：0、`0x17301614`、0、`0x20200001`、`0x545`、0、`0x603aa`(RNRCFG_2)、0、`0x00100420`(DMACFG)、`0x00100420`、`0xc02`、`0x38000000`、…、`0x12047c5e`；`0xb0..b8=0,0,0x0f200f01`；`0x400 PDBASE=0x00090000`、`0x450 PDSIZE=0x00080008`；`0x500=0`；`0x550=0`；`0x600=0, 0x604=1, 0x608=0x00490100, 0x60c=1, 0x610=1`；其余读为 `0xdeadbeef`（未实现偏移）。**BBH_TX1 同偏移：仅 0x18=0x000503a9、0x20/24=0x00100410 不同（预期 per-instance），其余完全一致（含 PDBASE/PDSIZE/0x600 段/0xb8）**。→ BBH_TX2 静态配置正常。
- 归档：`port/owrt-test/logs/board-m9w33b2-recovery-snap.txt`（结构化快照）、`port/owrt-test/logs/board-m9w33b2-serial.log`（449 KB）、`/tmp/snap-bad2-raw.txt`、`/tmp/snap-bad2-monitor.txt`、`/tmp/ro_mod/bcm6858_ro.c`、`/tmp/ro_cmds.py`。
- 状态：**板子保持在坏 boot 现场运行（HA on，未重启、未写寄存器、未 flush/reset/mp_tx 试探）**；git HEAD `587f1bc0`，仅 `bcm6858_xrdp_main.c` 有未提交 m9w33a 诊断改动（按要求不 commit）。等待 txb-research 试验序列。

## 45. m9w33b2 T1（坏现场单次写 `CPU_WAKEUP=6`）：有一次性踢动（BBH_TX2 2 个 0 字节 PD）但未恢复服务（2026-12-30 01:33–01:38）

- 现场（写前，uptime 4065.6s，host ping 5 = **0/5 100% loss**）：q162 `PDFIFO_PTR=0x901 (WR=1 RD=9)`、DQM `HEAD=110372 TAIL=110540 pend=168`、`NE=4 PR=4`、`TV=44/4008 DV=42/3774`；`schedq[1..3]=0x01010110/0x01020230/0x01030310`；`c0 WK=0 PC=0x388 PROF=0x16000`、`c2 WK=3 PC=0x1de PROF=0xe000`；`BBH_TX1 SRAMPD=15463 SRAMBYTE=927780`、`BBH_TX2=0/0/0`、`BBH_TX3=0`；`tx_att=16254 ok=16254 fail=0 ser=32099`、`ka_sent=16199 ka_bad=0 rxvp=100/0`；`QM SW_RST_CTRL=0 EGRESS_FLUSH_QUEUE=0`。（原始：`port/owrt-test/logs/board-m9w33b2-t1-prewrite-diag.txt`）
- 最小写 LKM：`/tmp/rw_mod/bcm6858_rw.c` → `bcm6858_rw.ko` md5 `95ef179b932c343a2f541a164eb1179f`（10368B，gz `56ef60d734121b9fb28346f066bbaccc` 3212B）；`/proc/bcmrw`，**只** `ioremap(0x82280000, 0x1000)`，只接受一次 `wake 0 <thr>` → `writel((old&~0xf)|thr, base+0x04)`，写前 printk 旧值、写后回读 printk，二次写返回 -EPERM。
  - 地址核对：lead 消息把页写成 0x82288000 系口误；驱动 `bcm6858_rnr_reg_base(0,0)+RNR_REG_CPU_WAKEUP(0x04)` = **0x82280004**（写前 0x82280000 读到 `0x01ffe701`=RNR GLOBAL_CTRL）。
  - 串口 hex→awk→gunzip 传输（7 批 md5 校验，第 4 批重传一次），insmod OK：`bcmrw: ready (only page 0x82280000, cpu_wakeup +0x4), one-shot`。
- 写（01:36:22，kernel t=4213.066447）：`bcmrw: T1 WAKE core=0 thr=6 pre=0x00000000`；`wrote=0x00000006 readback=0x00000006`；`/proc/bcmrw` → `done=1 old=0 wrote=0x6 rb=0x6`。
- 写后 2.3s：**`c0 WK=0x00000006 PC=0x388 PROF=0x16000`（仍 THR5，未见 THR6）**，c2 不变；q162 `PDFIFO_PTR=0x109 (WR=9 RD=1)`（两相各 +2，占用仍 2/满）、DQM `HEAD=110380 TAIL=110548 pend=168`（各 +8）、`NE=4 PR=4`、`TV=44/3894 DV=42/3774`；**`BBH_TX2: SRAMPD=2 SRAMPKT=2 SRAMBYTE=0`**（2 个 PD、0 字节）；host ping 5 仍 **0/5 100% loss**；`schedq[1..3]` 同前；RX 正常（`rxvp=103/0 → 108/0`）。
- 后续（t+35s / +42s / +85s）：q162 `PDFIFO=0x109`、`HEAD=110380` 冻结（`TAIL→110572`、`pend→192`、`TV=50/4368 DV=48/4248`）；`BBH_TX2` 计数回 0/0/0（读清后无新 PD）；`schedq[1]` 继续 `0x110↔0x130` 翻转、`schedq[2]` 恒 `0x30`；`tx_att=17029 ok=17029 fail=0 ser=33649`、`ka_sent=16966 ka_bad=0 rxvp=108/0`。
- 结论：单次写 `CPU_WAKEUP=6` 产生一次性踢动（q162 pop 1 token：HEAD+8、PDFIFO 相各 +2、BBH_TX2 处理 2 个 **0 字节** PD），但未恢复服务：c0 未切到 THR6（PROF 仍 0x16000）、HEAD 随即再冻结、ping 仍 0/5。BBH_TX2 拿到的是 0 字节 PD（SRAMBYTE=0），与 H10-A（PD 字节数错/为 0）一致；H10-B 不能单独解释（唤醒落地后只产生 0 字节 PD 即停）。`WK=6` 读回保持 6（非自清）。按 lead 要求未重试、未做其他写。
- 现场保持：板子仍为坏 boot 运行（HA on）；未 commit（HEAD `587f1bc0`，仅 `bcm6858_xrdp_main.c` 未提交诊断改动）。证据：`port/owrt-test/logs/board-m9w33b2-t1-prewrite-diag.txt`、`board-m9w33b2-t1-ping-postwrite.txt`、`/tmp/rw_mod/`、`/tmp/serial_m9w33b2.log`。

### §45 附件：T1 后安全只读 — core0 MEM 0x82200000..0x8220007f（`/proc/bcmro`，01:40–01:47；原样）
> 文件：`port/owrt-test/logs/board-m9w33b2-t1b-mem0-read.txt`
- ATPT: `DS_TM_PD_FIFO_TABLE` @ `0x82200000`，每 entry 16B：entry0..1 = q160（0x00–0x1f 全 0）；entry2..3 = q161（0x20–0x3f）；entry4..5 = q162（0x40–0x5f）；entry6..7 = q163（0x60–0x7f 全 0）。
```
0x82200000: 0x00000000 0x00000000 0x00000000 0x00000000 0x00000000 0x00000000 0x00000000 0x00000000
0x82200020: 0x00000000 0x12000000 0x00000000 0x9900f0c8 0x00000000 0x12000000 0x00000000 0x9900f0c8
0x82200040: 0x3c000080 0x12000000 0x00000000 0x8100f0c8 0x3c000080 0x12000000 0x00000000 0x8000f0c8
0x82200060: 0x00000000 0x00000000 0x00000000 0x00000000 0x00000000 0x00000000 0x00000000 0x00000000
```
- 字节序（LE readl → 内存字节）：0x40 = `80 00 00 3c | 00 00 00 12 | 00 00 00 00 | c8 f0 00 81`；0x50 = `80 00 00 3c | 00 00 00 12 | 00 00 00 00 | c8 f0 00 80`；0x20/0x30 = `00 00 00 00 | 00 00 00 12 | 00 00 00 00 | c8 f0 00 99`。
- 按 CFE `RDD_PROCESSING_TX_DESCRIPTOR_DTS` 布局（`XRDP_CFE/drivers/rdd/rdd_runner_reg_dump.c:42`，FIELD_MGET 为 BE）解出（存疑）：q162 两槽 valid=1、coherent=1、hn=0x1c、first/second_level_q=0、packet_length=0x12(18)、agg_pd=1、target_mem_0=1、abs=0、payload_offset=0x23c、bufnum0=0x81/0x80；q161 两槽 valid=0、其余同上（bufnum0=0x99）。**未符合预期 TX 帧长（18 vs 60/98），raw 原样供 txb 判读**。
- 对照：0x82201800 schedq0..7 w0/w1 = `01040410/01000100?` 见下：schedq0=01040410/00000100；schedq1=01010110/00000100；schedq2=01020230/00000100；schedq3=01030310/00000100；schedq4=01000010/00000100；schedq5=01050510/00000100；schedq6=01060610/00000100；schedq7=0。0x2a28=0、0x2a2c=0、0x2a30=0、0x2a34=10000000、0x2a38..2a60=0、0x2a64=01000000、0x2a68..2a90=0、0x2a94=0000a000。
- BBH_TX2 白名单段：0x18=**0x000603aa**（RNRCFG_2 确认）；0x04=17301614、0x0c=20200001、0x10=00000545、0x20=00100420、0x24=00100420、0x28=00000c02、0x2c=38000000、0x3c=12047c5e、0x400=00090000、0x450=00080008、0x600=0、0x604=1、0x608=00490100、0x60c=1、0x610=1；其余读 deadbeef。
- 同刻 `txdiag 2`（01:48）：q162 `PDFIFO_PTR=0x109 HEAD=110380 TAIL=110580 pend=200 TV=52/4716 DV=50/4596 NE=4 PR=4`；c0 `WK=6 PC=0x388 PROF=0x16000`；`BBH_TX2=0`；`q161-old PDFIFO=0x101 hd=tl=78960`；`tx_att=19650 ok=19650 fail=0 ser=38891 ka_sent=19585 ka_bad=0 rxvp=118/0`。

### §45 附件二：PD raw（16B 整行 hex，二次只读 01:53–01:54）
> 文件：`port/owrt-test/logs/board-m9w33b2-t1b-pd-raw.txt`、`board-m9w33b2-t1c-txdiag.txt`
```
0x82200000: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
0x82200010: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
0x82200020: 00 00 00 00 00 00 00 12 00 00 00 00 c8 f0 00 c5
0x82200030: 00 00 00 00 00 00 00 12 00 00 00 00 c8 f0 00 c5
0x82200040: 80 00 00 3c 00 00 00 12 00 00 00 00 c8 f0 00 81
0x82200050: 80 00 00 3c 00 00 00 12 00 00 00 00 c8 f0 00 80
0x82200060: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
0x82200070: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
0x82200080: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
0x82200090: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
```
- 对照：q160（0x00–0x1f）全 0；q163（0x60–0x7f）全 0；0x80–0x9f 全 0（无后续表项）。q161 两槽（0x20/0x30）valid=0、尾字 c8 f0 00 c5（上次 01:40 为 c8 f0 00 99，随 ka 帧流动变化）；q162 两槽（0x40/0x50）valid=1、`80 00 00 3c 00 00 00 12 00 00 00 00 c8 f0 00 81` / `... 80`，两次读取完全一致。
- 同刻 txdiag 2（01:54）：q162 `PDFIFO_PTR=0x109(WR=9 RD=1) DQM HEAD=110380 TAIL=110580 pend=200 SZ=0x00400003 CFGA=0x00603cc0 CFGB=0x80000000 ST=0x0003ff38 TV=52/4716 DV=50/4596 NE=4 PR=4 FULL=0 QCTX=0 DQM_push=103470 DQM_pop=103420`；`schedq[1..3]=01010130/01020230/01030310`；`c0[WK=00000006 PC=0x388 PROF=0x16000] c2[WK=3 PC=0x1de PROF=0xe000]`；`BBH_TX1=1482/88920`、`BBH_TX2/3=0`；`q161-old PDFIFO=0 hd=tl=84936`；`tx_att=21132 ok=21132 fail=0 ser=41855 ka_sent=21068 ka_bad=0 rxvp=124/0`。

### §45 续：TxB 实验序列（3× wake=6 + mp_tx 2 1；2026-12-30 02:21–02:24，坏现场内，单变量写）
> 日志：`port/owrt-test/logs/board-m9w33b2-exp-{baseline,wake1,wake2,wake3,mptx,final}.txt`；只写 core0 `0x82280004`（debugfs `wake 0 6`）与 `mp_tx 2 1`；其余 `/proc/bcmro` 只读。

**基线（02:21:59，uptime 6952s）**：q162 `PDFIFO=0x109(WR=9 RD=1) HEAD=110380 TAIL=110600 pend=220 TV=56/5412 DV=54/5292 NE=4 PR=4 DQM_push=110167 pop=110113`；`schedq[1..3]=01010110/01020230/01030310`；`c0 WK=6 PC=0x388 PROF=0x16000`；`BBH_TX2=全0`；槽 `0x40=3c000080 12000000 00000000 8100f0c8` / `0x50=3c000080 12000000 00000000 8000f0c8`。

| 步骤 | 写入时刻 | +220ms 采样关键值 | +1.2–1.4s 采样 |
|---|---|---|---|
| wake#1 | 7008.728（was 6→6） | `schedq[1]=01010130`（瞬态）; `HEAD=110388(+8)`; `PDFIFO=0x901(WR=1 RD=9)`; `pend 212 TV 54/5292 DV 52/5172`; `BBH_TX2 SRAMPD=2 PKT=2 BYTE=0`; 槽 `0x40=…8a00f0c8` / `0x50=…2100f0c8`; PROF=0x16000 PC=0x388 | schedq[1] 回 0x110；HEAD 不再动 |
| wake#2 | 7049.226 | **`c0[WK=6 PC=0x424 PROF=0x00006000]`（THR1+IDLE，thread1 实际跑了）**; `HEAD=110396(+8)`; `PDFIFO=0x109(WR=9 RD=1)`; `pend 204 TV 52/5172 DV 50/4938`; `BBH_TX2 SRAMPD=2 BYTE=0`; 槽 `0x40=ae000080 … 8c00b8ca` / `0x50=3c000080 … 8b00f0c8` | PROF 回 0x16000 PC=0x388；HEAD 停在 110396；BBH_TX2 0 |
| wake#3 | 7051.945 | `PROF=0x16000 PC=0x388`（已跑完）; `schedq[1]=01010130`、**`schedq[2]=01020210`（byte3 0x30→0x10，保持）**; `HEAD=110400(+4)`; `PDFIFO=0x800(WR=0 RD=8)`; `pend 200 TV 51/5112 DV 49/4764`; `BBH_TX2 SRAMPD=1 BYTE=0`; 槽 `0x40=ae000080 … 8c00b8ca` / `0x50=ae000080 … 2500b8ca` | schedq[1] 回 0x110；schedq[2] 保持 0x10；HEAD 110400 不动 |
| `mp_tx 2 1` | 7080.44 | `mp_tx done: sent=1/1 consumed_ok=1; DQM push 110696(+1) pop 110646(+0); q162 HEAD=110400 TAIL=110604(+4) PDFIFO=0x800`; TX[mptx] len=60 slot=5 consumed=1 att=1 | +2.5s 同值（+上浮 DQM push/pop 增量仅来自 ka/rx）；BBH_TX2=0；槽不变；NE=PR=4；pend=204 |

- **判读**：(1) 每次写 `CPU_WAKEUP`（即便值 6→6 不变）都触发一次瞬时 thread1 运行（wake#2 抓到 `PROF=0x6000` = THR1+IDLE、PC 0x424），各推进 q162 HEAD 一小步（+8/+8/+4）、令 BBH_TX2 处理 1–2 个 PD 且 **SRAMBYTE 恒 0**——与 txb §11「PD 有效长度字段为 0（w1[13:0]=0x12=18 不是帧长，fw0 agg 分支取 w3 的 60+4=64 但 BBH_TX2 SRAMBYTE 只计 SRAM 出字节）」一致。(2) wake 是"单步踢"，踢完立即回 THR5（PROF=0x16000），队列再次冻住（HEAD 不再动，TV/DV 继续涨）。(3) wake#3 时 `schedq[2]` byte3 0x30→0x10（bit5=prefetch/AFM 位清零）并保持；`schedq[1]` 在 0x110↔0x130 间瞬态翻转；PD 槽 0x40/0x50 每次被重写为新描述符（w1 仍 `12000000`）。(4) `mp_tx 2 1` 只把 1 个 token 压入 DQM q162（TAIL 110600→110604），HEAD 不动、PDFIFO 不变、BBH_TX2 不消费（无 pop），槽数未增多、无新错误；仅 pend +4。(5) BBH_TX2 0x10/0x18/0x20/0x24 复核：`00000545 / 000603aa / 00100420 / 00100420`（与基线一致）。现场保持（未重启、未做复位/重 init、未 commit；HA on）。

### §45 续二：txb §12.5 实验 E1–E3（2026-12-30 02:38–02:41，坏现场，只读 + 白名单写 wake / mp_tx）
> 日志：`port/owrt-test/logs/board-m9w33b2-exp2-{e1-pre,e1,e2,e3}.txt`；寄存器读走 `/proc/bcmro`（RNR core0 `PC_STS=0x8228005c`、`PROF=0x822800b0`；`DS_TM_PD_FIFO_TABLE 0x82200040`；DQM q162/q163 HEAD/TAIL `0x82181510/0x82181518`）。
> PROF 解码：CURR_THREAD_NUM=bits[17:14]，IDLE=bit13（所有观测中含空闲状态该位均=1）。PC=PC_STS.CURRENT_PC_ADDR bits[12:0]。

**E1（wake 6 后紧循环 20 次读 PC/PROF）**
- 基线（uptime ~7934s）：q162 `PDFIFO=0x800(WR=0 RD=8) HEAD=110400 TAIL=110612 pend=212 TV=54/5520 DV=52/5172`；schedq[1..3]=`01010130/01020210/01030310`；c0 `WK=6 PC=0x388 PROF=0x16000`；BBH_TX2/TX3=0。
- `wake 0 6`（was 6→6）@7948.2545；随后 20 次紧循环（每轮 ~145ms，共 ~2.9s）：
  - **PROF 全部 = `0x0001a000` → CURR_THREAD_NUM=6（thread6）**（20/20 一致，含 IDLE 位=1）；
  - **PC 序列（CURRENT_PC_ADDR）**：`0x125,0x173,0x1c1,0x20f,0x25d,0x2ab,0x2f9,0x347,0x395,0x3e3,0x431,0x47f,0x4cd,0x51b,0x569,0x5b7,0x605,0x653,0x6a1,0x6ef`（每样本 +0x4e；前 4 个样本在 [0x94,0x230] 窗内，之后线性增大越界）。
- 循环后（7951.26）：c0 `PC=0x388 PROF=0x16000`；q162 `PDFIFO=0x800 HEAD=110400(未动) TAIL=110616(+4) pend=216 TV=55/5694 DV=53/5346`；**BBH_TX2=0、BBH_TX3=0**；schedq 不变。

**E2（wake 7 → 看 BBH_TX3 / TX2）**
- 基线：q163 DQM HEAD/TAIL=`0/0`；其余同上。
- `wake 0 7`（was 6→7）@8093.4791；5 次采样：**PROF=`0x0001e000`（THR=7）5/5**；PC=`0x128,0x176,0x1c4,0x212,0x260`（同样 +0x4e 步进）。~1.2s 后回 `PC=0x115 PROF=0x16000`。
- 之后：c0 `WK=7`（保持）；q163 DQM HEAD/TAIL 仍 `0/0`；**BBH_TX3 计数全 0（SRAMPD 未增）**、BBH_TX2=0；q162 不变；无 panic/Oops。→ wake=7 确实把 core0 切到 thread7（PROF THR7），但 q163 无 token/PD，BBH_TX3 无动作；线程号↔PROF 字段映射确认（6→THR6、7→THR7、5→空闲态、1→0x6000）。

**E3（wake 6 后立刻 mp_tx 2 1）**
- 基线：q162 `PDFIFO=0x800 HEAD=110400 TAIL=110616`；槽 0x40=`ae000080 12000000 00000000 8c00b8ca`、0x50=`ae000080 12000000 00000000 2500b8ca`；schedq[1]=01010110、[2]=01020210、[3]=01030310；c0 `WK=7 PC=0x388 PROF=0x16000`。
- `wake 0 6`（was 7→6）@8113.5496 紧接 `mp_tx 2 1`：
  - `mp_tx start: q162 HEAD=110400 TAIL=110616 PDFIFO=0x800`；`TX[mptx] len=60 slot=0 consumed=1`；`mp_tx done: TAIL=110620(+4) HEAD=110400 PDFIFO=0x800 DQM push+1 pop+0 BBH_TX2 delta=0`。
  - +0.4s：c0 `WK=6 PC=0x388 PROF=0x16000`；q162 `PDFIFO=0x800 HEAD=110400 TAIL=110620 pend=220 TV=56/5754 DV=54/5406`；**BBH_TX2=0**；槽未变（0x40/0x50 未重填）；q162 DQM hd/tl = `0x1af40/0x1b01c`。
  - +1.8s：同上，无进一步前进。

**小结**：(1) E1 证明 wake=6 后 core0 持续处于 thread6（PROF=0x1a000，2.9s 采样全覆盖），PC 在 [0x94,0x230] 起始后线性扫至 0x6ef；E2 证明 wake=7 → thread7（PROF=0x1e000）、但 q163 空、BBH_TX3 无动作。(2) 与上一轮 wake#1..#3（当时各推进 HEAD +8/+8/+4 并让 BBH_TX2 处理 1–2 个 0 字节 PD）不同：在 `mp_tx 2 1` 之后（PDFIFO 处于 0x800 态、q162 有较深积压）**E1 与 E3 的 wake=6 均未再推进 HEAD、BBH_TX2 SRAMPD 均=0**（E1 中 thread6 确实在跑 2.9s）。E3 的 mp_tx 只让 TAIL +4，槽未重填。现场保持（HA on，未重启/未复位，未 commit）。

### §46 m9w34：Type B 门控表只读取样（BBH_QUEUE_TABLE / BBH_TX_EGRESS_COUNTER，4 冷启 2 坏 2 好）
> 镜像 `k618m9w33.elf`（5665d56e…）+ `k618m9w17b.dtb`（05c6fde6…），线在**外壳 LAN3（lport2/eth1）**，未改代码/未 commit（HEAD `587f1bc0`）。每轮首 ping（k≈26 s）后 ~30 s（S1）与 ~70 s（S2）各拍一次只读快照（`txdiag` + `wdump` + `txdiag 2`，均为 debugfs 只读命令，无任何写寄存器）；坏 boot 另外补拍 S3（不写 wake）与 S4（写一次 `wake 0 6` 后）。
> 文件：`port/owrt-test/logs/board-m9w34-t{1..4}.log`、`board-m9w34-t{1..4}-snaps.txt`（精简表）、`board-m9w34-tables-summary.txt`（汇总表）、`hostping-m9w34-t*[-long].out`；串口 `/tmp/serial_m9w34.log`、runner `/tmp/m9w34_run.py`、`/tmp/m9w34_run.out`。

**结果表**（0x2c08 = BBH_QUEUE_TABLE[i=2] 原始 32b LE，byte3=ingress；0x1d50 = BBH_TX_EGRESS_COUNTER[i=2] 原始 32b LE，byte0=counter；diff=(ingress-counter)&0x7f）：

```
m9w34 只读门控表采样汇总（k618m9w33.elf + k618m9w17b.dtb，线在 LAN3/lport2，HA on，4 冷启：t1/t2 BAD，t3/t4 GOOD）
字段：0x2c08=BBH_QUEUE_TABLE[i=2] raw (LE，byte3=ingress)；0x1d50=BBH_TX_EGRESS_COUNTER[i=2] raw (LE，byte0=counter)；diff=(ingress-counter)&0x7f

bt  res  snap             2c08raw      ing  1d50raw      cnt  diff PDFIFO WR   RD   HEAD    TAIL   pend / ser / c0
t1  BAD  S1_30s           0xef240400   239  0x000000ee   238  1    0x00000901 1    9    110372  110464 pend=92 ser=279
t1  BAD  S2_70s           0xef240400   239  0x000000ee   238  1    0x00000901 1    9    110372  110468 pend=96 ser=595
t1  BAD  S3_bad_nowake    0xef240400   239  0x000000ee   238  1    0x00000901 1    9    110372  110468 pend=96 ser=635
t1  BAD  S4_after_wake6   0xf1240400   241  0x000000ee   238  3    0x00000109 9    1    110380  110468 pend=88 ser=685
t2  BAD  S1_30s           0xef240400   239  0x000000ee   238  1    0x00000901 1    9    110372  110464 pend=92 ser=279
t2  BAD  S2_70s           0xef240400   239  0x000000ee   238  1    0x00000901 1    9    110372  110468 pend=96 ser=595
t2  BAD  S3_bad_nowake    0xef240400   239  0x000000ee   238  1    0x00000901 1    9    110372  110468 pend=96 ser=633
t2  BAD  S4_after_wake6   0xf1240400   241  0x000000ee   238  3    0x00000109 9    1    110380  110468 pend=88 ser=683
t3  GOOD S1_30s           0x14240400   20   0x00000014   20   0    0x00000000 0    0    110512  110512 pend=0 ser=0
t3  GOOD S2_70s           0x15240400   21   0x00000015   21   0    0x00000101 1    1    110516  110516 pend=0 ser=0
t4  GOOD S1_30s           0x14240400   20   0x00000014   20   0    0x00000000 0    0    110512  110512 pend=0 ser=0
t4  GOOD S2_70s           0x15240400   21   0x00000015   21   0    0x00000101 1    1    110516  110516 pend=0 ser=0
```

**逐条结论**
1. **t1/t2 = 坏 boot**（host base 5/5→0% loss FAIL；long 30/30 FAIL）：q162 在首 ping 时刻起停摆——`PDFIFO_PTR=0x901`（WR=1 RD=9）、`DQM HEAD=110372` 冻结而 TAIL 仍随 RX→TX 尝试增长（pend 92→96）、`NE=PR=0x00000004`（=q162 bit2）、`ser=279→595`（驱动 pre-wait 超时计数）。两坏 boot 数值完全相同（确定性）。
   - `0x2c08=0xef240400` → ingress=0xef=239；`0x1d50=0x000000ee`（0x1d54=0）→ counter=0xee=238；**diff=1（<8，门关闭）**。S1/S2/S3 均不变。
   - 写一次 `wake 0 6` 后（S4）：`0x2c08=0xf1240400`（ingress 241，+2）、counter 仍 238 → **diff=3**；q162 PDFIFO 由 `0x901`→`0x109`（WR=9 RD=1）、HEAD 110372→110380（+8）、pend 96→88；`schedq[1]` 0x1808 `01010110→01010130`（瞬态 prefetch）；BBH_TX2 SRAMPD 仍 0。即 wake 只让 thread6 多塞了 2 个 PD/挪了 ring，BBH_TX2 不消费（egress counter 不动）。
2. **t3/t4 = 好 boot**（base 5/5 0%、long 30/30 0%）：q162 平衡——`PDFIFO 0x000/0x101`（WR==RD）、`HEAD==TAIL`（110512→110516）、pend=0、NE=PR=0、`ser=0`。
   - S1：`0x2c08=0x14240400` ingress=0x14=20；`0x1d50=0x00000014` counter=20；**diff=0**。
   - S2：`0x2c08=0x15240400` ingress=0x15=21；`0x1d50=0x00000015` counter=21；**diff=0**。
3. 对照（同样两表 i=1=q161/LAN1）：坏 boot S1 `0x2c04=0xd3220200`/0x1d44=0xd3（211/211 diff 0）；好 boot S1 `0xed/0xec`（237/236 diff 1）、`0x14240400 0x1d50 0x14`……即 q161 侧 diff 在好/坏 boot 里都在 0–1 之间波动且工作正常（ka 帧正常发出、q161 BBH_TX1 SRAMPD 正常增长），**只有 q162 在坏 boot 里 diff 卡在 1 且永不恢复**。
4. 采样规则重复性：t1/t2 坏 boot 从首 ping 起状态冻结（S1→S2→S3 全同）；t3/t4 好 boot 的 0x2c08/0x1d50 在 30 s/70 s 仅随实际 TX 帧数各 +1（20→21）。


### §47 m9w35（线在 LAN3/lport2）：4 冷启全好（未复现坏 boot）；好 boot 对照——`btxrst 2 0x7fff` 写 TXRSTCMD 位不自清并把 BBH_TX2 打入停摆（2026-12-30 03:42–03:56）

> 文件：`port/owrt-test/logs/board-m9w35-t{1..4}.log`（4 冷启）、`board-m9w35-good-ctl.log`（好 boot 对照：基线/wake 6/btxrst）、`board-m9w35-good-stuck-mptx.txt`（btxrst 后 mp_tx 2 4 + txdiag 2）、`board-m9w35-good-wdump-stuck.txt`；串口 `/tmp/serial_m9w35.log`、runner `/tmp/m9w35_run.py`、`/tmp/m9w35_run.out`、`/tmp/m9w35_goodctl.py`。镜像 `k618m9w33.elf`（5665d56e…）+ `k618m9w17b.dtb`（05c6fde6…），HEAD `587f1bc0`，线在外壳 LAN3。

**1) m9w35 冷启 4 轮（03:42–03:48）**：t1/t2/t3/t4 **全部 GOOD**（`hostping base 5/5 0%`，`eth1 carrier=1`，`RXVP b8=84 vp=2 → dev=eth1`，PHY3 link=1）。4 次上限内**未出现坏 boot**，lead 指定的坏 boot E-B/E-A 序列未能在坏现场执行。

**2) 好 boot 对照实验（t4，03:49–03:56，同白名单写 wake/btxrst/mp_tx）**：
- 基线：BBH_TX2 `SRAMPD=19 SRAMPTK=19 SRAMBYTE=2556`（此前 ping 流量），ping 5/5；`schedq[1] w0=01010130`。
- **E-B 对照** `wake 0 6`（好 boot）：无害——后续 ping 5/5，TX2 正常；`schedq[1]` `01010130→01010110`；无停摆。
- **E-A 对照** `btxrst 2 0x7fff`：
  - 写日志：`M9Z7 WR btxrst: BBH_TX2 txrstcmd 0x00000000 -> 0x00007fff (bits=0x7fff)`；**+2.5s 与 +205s 读回均为 `0x00007fff`（位不自清；与 CFE 注释“self-clearing”不符）**。
  - 之后主机 ping：`5 transmitted, 0 received, 100% loss`；板侧内核仍在回包（`m9y TX[skb] len=98` ×5 `consumed=1 ser=0`；RX 正常 `RXVP[16] plen=60 vp=2 dev=eth1`）。
  - +87s `txdiag 2`：`q162 PDFIFO_PTR=0x101 (WR=1 RD=1) DQM HEAD=110452 TAIL=110452 pend=0 NE=0 PR=0 DQM_push=pop`；`BBH_TX2 SRAMPD=8 SRAMPKT=8 SRAMBYTE=0 LENERR=0`（8 个 PD 以 0 字节处理）。
  - `mp_tx 2 4`（330.9s）：`TX[mptx]×4 consumed=1`，`ser 0→2`；`DQM push+5 pop+3`；q162 `HEAD 110452→110460(+8) TAIL 110452→110468(+16) pend=8 PDFIFO_PTR 0x101→0x109(WR=9 RD=1) NE=PR=4 ST=0x3fff8 TV=4/240 DV=2/120`；**BBH_TX2 计数全 0（SRAMPD=0，不再取 PD）**；`c0 WK=6 PC=0x10a PROF=0x1a000(THR6)`；`0x2a28=0x009e0200`。
  - +365s `wdump`：`BTX2[0xb0] txrstcmd=0x00007fff`，`BTX2[0x700..]` 全 0，`NOTEMPTY=4 POPRDY=4`，`push=83827 pop=83825`（lag 2 残留）。
- **判读**：写 `TXRSTCMD=0x7fff` 后 BBH_TX2 从“正常工作”变为“先以 0 字节处理少量 PD（SRAMBYTE=0，同 Type B 的 0 字节 PD 特征）→ 完全停止取 PD（SRAMPD=0，DQM pop 停滞，PDFIFO 待取 8 个）”，主机 100% 丢包；与坏 boot 现场（BBH_TX2 egress 冻结、PDFIFO gap=8、HEAD 冻结、ser 增、host 0%）**高度同构**，但坏 boot 的 TXRSTCMD 读回是 `0x00000000`——**坏 boot 锁死不是 TXRSTCMD 置位所致**。另外 `btxrst` debugfs 只 `writel(v|bits)` 不能写 0 清复位位，故该诱导态无法用现有命令清除（需重启）。如要验证“复位后清位能否恢复”，需驱动加 `btxrst ... clear`（写 0）能力。

**状态**：无坏 boot 可做 E-A 恢复验证；板子（t4 诱导停摆态）已收尾，HA off（`off->OK`，192.168.1.254/77 不可达），archiver/runner 已停；驱动未 commit（HEAD 587f1bc0）。


### §48 m9w36：`btxrstw` 精确写 TXRSTCMD——好 boot 诱导停摆后清位/静态重写/wake 均不能恢复（2026-12-30 03:57–04:08）

> 文件：`port/owrt-test/logs/board-m9w36-m9w36-t1.txt`（= `board-m9w36-t1.log`，串口全文 253 KB）、`board-hostping-m9w36-t1-{a-base,b-induce,c-clear,d-rewrite,d-wake6}.out`、`board-m9w36-run.out`、`board-m9w36-t1_boot.out`；脚本 `/tmp/m9w36_run.py`、`/tmp/serial_arc_m9w36.py`。镜像 `k618m9w36.elf`（md5 `406c3ed9d30db48a300d8eb50e83df47`，kernel.bin `698d6623bc612fe33b4b027be3dbfed9`）+ `k618m9w17b.dtb`（`05c6fde6da7b3b1d6911c3e57f296b08`），HEAD `587f1bc0`（驱动 debugfs 改动未 commit），线在外壳 LAN3（lport2），HA on。

**1) 驱动 debugfs 新增（m9w36）**：`btxrstw <lport> <value>`（精确 `writel(value, BBH_TX<lport>+0xb0)`，打印 `M9W36 WR btxrstw: BBH_TX%u txrstcmd 0x%08x -> 0x%08x (val=0x%x)`；`n==2` 默认 lport=2）、`btx2 <off> <val>`（写 BBH_TX2 偏移）、`btxw <lport> <off> <val>`；保留 `btxrst`（OR 位，不可清位）。默认行为不变（`lan_ports` 默认 0xe，`bcm6858_mp_mask()`）。

**2) m9w36-t1（好 boot）实验序列与关键值**：
- **a 基线（36–39s）**：host ping `5/5 0%`；`q162 PDFIFO_PTR=0x808(8/8) HEAD=TAIL=110408 pend=0 NE=PR=0`；`BBH_TX2 SRAMPD=22 SRAMPKT=22 SRAMBYTE=2698 LENERR=0`；STAT `push=pop=82270`；`BTX2[0xb0] txrstcmd=0x00000000 clkgate=0f200f01`。
- **b 诱导** `btxrst 2 0x7fff`（42.83s）：`M9Z7 WR btxrst: BBH_TX2 txrstcmd 0x00000000 -> 0x00007fff (bits=0x7fff)`；2s 后 host ping **`5/0 100%`**；+9s `BBH_TX2 SRAMPD=6 SRAMPKT=6 SRAMBYTE=0`、q162 `PDFIFO_PTR=0x000 HEAD=TAIL=110432`；+12s wdump `BTX2[0xb0]=0x00007fff`（位不自清）。
- **c 清位** `btxrstw 2 0x0`（58.68s）：`M9W36 WR btxrstw: BBH_TX2 txrstcmd 0x00007fff -> 0x00000000 (val=0x0)` ✓；+3s wdump `txrstcmd=0x00000000`；+5.6s `BBH_TX2 SRAMPD=1 SRAMPKT=1 SRAMBYTE=174`（清位瞬间有 1 个 174B 帧被处理）、q162 `PDFIFO=0x101 HEAD=TAIL=110436`。
  - `mp_tx 2 4`（66.27s）：start `DQM push=pop=82409`、q162 `HEAD=TAIL=110436 PDFPTR=0x101`；done `push+4 pop+4`、`HEAD=TAIL=110452`、`PDFPTR=0x901`；**`BBH_TX2 delta: SRAMPD=2 SRAMPKT=2 SRAMBYTE=0`**；+2.3s `q162 PDFIFO=0x901 HEAD=TAIL=110452 BBH_TX2=0 q161-old ser=0`；+10s STAT `push=82475 pop=82468`、`NOTEMPTY=4 POPRDY=4`；**c 后 host ping `5/0 100%`**（未恢复）。
- **d 静态重写**（83.1–85.7s）：`btx2[0x10] 0x545→0x545`、`btx2[0x18] 0x603aa→0x603aa`、`btx2[0x20] 0x100420→0x100420`、`btx2[0x24] 0x100420→0x100420`（读回原值）。
  - `mp_tx 2 4`（86.52s）：start `push=82514 pop=82506`、`HEAD=110452 TAIL=110484 PDFPTR=0x901`；done `push+5 pop+1`、**`HEAD=110452` 冻结**、`TAIL=110500`、`PDFPTR=0x901`；`BBH_TX2 delta=0`；+2.4s `HEAD=110452 TAIL=110500 pend=48 NE=PR=4 TV=14/1030 DV=12/910`、**`q161-old ser=171`**（超时骤增）；host ping `5/0`。
- **d 补 `wake 0 6` + `mp_tx 2 4`**（97.95s）：start `push=82580 pop=82563`、`HEAD=110456 TAIL=110524 PDFPTR=0x008`；done `push+5 pop+1`、`HEAD=110456`、`TAIL=110540`、`PDFPTR=0x101`；`BBH_TX2 delta=4294967295`(0)；host ping `5/0`。
- runner 判定：`a_base_ping PASS`；`b_induce / c_clear / d_rewrite / d_wake6` 全 **FAIL** → `NOT_RECOVERED`（按脚本停止，不追坏 boot）。

**3) 判读**：
- `btxrstw 2 0x0` 精确写 0 成功且 `0xb0` 读回 0x00000000；但 **清位后 BBH_TX2 未恢复**：它先以 0 字节处理 2 个 PD，随后 DQM q162 再次停滞（HEAD 冻结 110452、TAIL 增至 110540、PDFIFO `0x901`、pend 48、NE=PR=4、ser 增）。
- 静态寄存器（0x10/0x18/0x20/0x24）写入后读回不变；`wake 0 6` 无效；两者后 ping 仍 0%。
- 清位后的状态与**自然坏 boot 同构**（HEAD 冻结 / PDFIFO `0x901` / ser 增加 / BBH_TX2 不取 PD）；但自然坏 boot 的 TXRSTCMD 读回为 0，**坏 boot 不是 TXRSTCMD 位残留所致**；用 TXRSTCMD 清位也不能把 BBH_TX2 恢复到可用状态。
- 好 boot 诱导→清位→未恢复；未做坏 boot 追捕（按 lead 分支：仅恢复成功才追坏 boot）。

**状态**：板子停 t1 诱导停摆态，HA 已 off（`off->OK`）；archiver/runner 已停。

**§48 续：同一次 t1（诱导停摆态）现场继续做 txb §15 ③ 完整静态重写 → 仍不恢复；随后 `mp_tx` 与 ARP softirq 在 `tx_lock` 上**硬死锁**（RCU stall，板子卡死）（2026-12-30 04:17–04:23）

> 证据：`port/owrt-test/logs/board-m9w36-t1-recovery.log`（串口全文 297 KB，含 860s RCU stall 回溯）、`board-hostping-m9w36-recovery-now.out`、`board-m9w36-rec36.py`；HA `off->OK`（board 192.168.1.254 ping FAIL）。

- **04:17 读现场（uptime 659s）**：`q162 PDFIFO_PTR=0x00000008(WR=0 RD=8) HEAD=110456 TAIL=110572 pend=116 NE=PR=4 TV=31/2278 DV=29/2120 ST=0x0003ff8c`；`BBH_TX2=0`；`q161-old tx_att total=2696 ok=2696 fail=0 ser=4777 ka_sent=2633 ka_bad=0`；`c0 WK=6 PC=0x388 PROF=0x16000`；`BBH_RX0..3 ENABLE=3`；DSTM 一致（schedq[1..3]=01010110/01020210/01030310）。
- **04:18–04:19 完整静态重写（CFE `bbh_tx_init` 顺序，`btx2` 逐个）**：0x00/0x04/0x08/0x0c/0x10/0x14/0x18/0x1c/0x20/0x24/0x28/0x2c/0x30/0x34/0x38/0x3c/0x400/0x450/0x500/0x550/0x600/0x604/0x608/0x60c/0x610 = `0, 0x17301614, 0, 0x20200001, 0x545, 0, 0x603aa, 0, 0x100420, 0x100420, 0xc02, 0x38000000, 0, 0, 0, 0x12047c5e, 0x90000, 0x80008, 0, 0, 0, 1, 0x490100, 1, 1`；**每一条 old==new（写入前后读回完全一致）**。写后状态未变（`q162 HEAD=110456` 冻结、`TAIL=110604`、`PDFPTR=0x008`）。
- **04:19 `mp_tx 2 4`**：start 行后（`DQM push=85459 pop=85423`）写 debugfs 的 shell 卡住不再返回；随后 860s **`rcu: INFO: rcu_sched self-detected stall on CPU`（6000 jiffies）**：
  - 栈：`kworker/0:2` → `bcm6858_ka_work_fn` → `bcm6858_hw_tx_port+0x224`（`__const_udelay` 里持有 `priv->tx_lock`）被 **softirq** 打断（`irq_exit_rcu` → `call_timer_fn` → `neigh_timer_handler` → `arp_solicit` → `arp_xmit` → `__dev_queue_xmit` → `br_dev_xmit` → `br_flood` → `bcm6858_net_xmit+0x60` → `queued_spin_lock_slowpath`）**同一 CPU 上自旋等同一把 `tx_lock`** → 死锁；`mp_tx` 进程也卡在 `tx_lock`。
  - **根因（驱动既有缺陷）**：`bcm6858_ka_work_fn`（进程上下文 kworker）持 `spin_lock(&priv->tx_lock)` 后做长 `udelay` 轮询（DQM drained 4000×5µs + valid 400×5µs + wake + 400×5µs，最坏 ~200 ms），未用 `spin_lock_bh()`；而主机 ARP/ICMP 触发的 softirq 路径 `bcm6858_net_xmit` 用 `spin_lock(&priv->tx_lock)` 抢锁 → 同 CPU 自旋死锁。正常 boot 时轮询几乎瞬时（窗口 ~µs），停摆时窗口 20–40 ms/200 ms 也未必命中；完整静态重写后窗口变大（疑 ring valid 不再快速清，未证实）才必中。
  - 该缺陷自 m9w12 fix-3 起存在；属**独立于 Type B 的新发现**：停摆（坏 boot）现场一旦收到主机 ARP/ICMP，就有概率把板子整体卡死。修法（待 lead 裁决后实施）：`hw_tx_port`/`net_xmit`/`mp_tx` 统一 `spin_lock_bh`（或把 `tx_lock` 改 mutex / 去掉 spinlock 下长轮询）。
- **结论**：① §15 ③ 完整静态重写（全部 old==new）+ `mp_tx` 无法恢复诱导态 BBH_TX2（HEAD 仍冻结；重写未改变任何寄存器值）；② 之后发生的 RCU stall 是 `tx_lock` 与 softirq 的自旋死锁，不是 BBH_TX 状态本身；③ 板子已通过 HA 断电收尾（`off->OK`）。
- **提交**：驱动 debugfs/只读诊断改动已 commit 到 master：`11a4d326`（"bcm6858: read-only TX diagnostics (txdiag/txmon/txmonlog) and exact-write BBH_TX debugfs helpers (btxrstw/btx2/btxw)"，基于 `587f1bc0`，已 push origin/master）。

### §49 m9w37：tx_lock 死锁修复（spin_lock_bh + 有界轮询）——6 冷启 4 好 2 坏、0 RCU stall；坏 boot 新观察（BBH_TX2 先取 11 PD 后停取；PDFIFO WR−RD≡8）（2026-12-30 04:25–04:57）

- **代码/提交**：commit `b42e0a67`（基于 `11a4d326`，已 push origin/master）：`bcm6858_hw_tx_port(...bool sleepable)`/`bcm6858_hw_tx(...,sleepable)`；`tx_lock` 改 `spin_lock_bh/unlock_bh`；锁内 4 处轮询由 4000/400×5µs → **100×5µs**（每外循环 ≤~2ms）；`sleepable`（`ka_work_fn`、debugfs `mp_tx`）锁外 `usleep_range(1000,1500)` 最多 8 轮重试；`net_xmit`（BH/softirq）单次尝试不睡眠；`!consumed` 直接 break。同时 `btx_dump` 增只读 `XLIF_TX_IF[2] @0x82d2b440` 打印（m9w37b 起生效）。
- **镜像**：`k618m9w37.elf` md5 `12e653c2f10a1e25f8841375464bec07`（28004360B；构建时不带 XLIF 行）；`k618m9w37b.elf` md5 `a17e4603d120987f9e5afec447c396ea`（=commit `b42e0a67` 构建；kernel.bin md5 `f5060adf9446c930a6a4e8b94edb6819`）；DTB 均 `k618m9w17b.dtb` md5 `05c6fde6da7b3b1d6911c3e57f296b08`；双 TFTP md5 一致。
- **6 冷启（LAN3/lport2，`/tmp/m9w37_run.py`，`board-m9w37-run.out`、`board-m9w37-t{1..6}.log`）**：
  | trial | base ping | 结果 | stall |
  |---|---|---|---|
  | t1 | 5/5 | GOOD | 无 |
  | t2 | 5/0 | BAD | 无 |
  | t3 | 5/5 | GOOD | 无 |
  | t4 | 5/5 | GOOD | 无 |
  | t5 | 5/0 | BAD | 无 |
  | t6 | 5/5 | GOOD | 无 |

  合计 **4 好 2 坏，6 轮全部 `stalls=[]`**；坏 boot 下 `alive=True`（shell/串口正常；stuck ping×3 + `mp_tx 2 4` + `wake 0 6` + `mp_tx 2 4` + wdump 均完成，无卡死）。
- **t1 诱导死锁压测（复现 m9w36 场景）**：好 boot → `btxrst 2 0x7fff`（ping 5/0）→ `btxrstw 2 0x0`+`mp_tx 2 4`（ping 5/0）→ 3×ping（各 5/0）+`mp_tx 2 6`/`mp_tx 2 2` 正常返回、`shell alive=True` → `wake 0 6`+`mp_tx 2 4`+ping 5/0 → wdump 正常；**全程无 RCU stall**（m9w36 同场景 860s stall + 整机卡死）→ **死锁修复生效**。
- **坏 boot 只读补拍（t2/t5；txdiag 2 + wdump + mpa + stats）**：
  - **t2**（40.05s txdiag）：
    - `lport2 q162: PDFIFO_PTR=0x00000901(WR=1 RD=9) DQM HEAD=110372 TAIL=110412 pend=40 ST=0x0003ffd8 TV=12/834 DV=10/714 NE=00000004 PR=00000004`
    - `BBH_TX2: SRAMPD=11 SRAMPKT=11 SRAMBYTE=820`；`BBH_TX1: SRAMPD=2 SRAMPKT=2 SRAMBYTE=120`；`BBH_TX3=0`
    - `c0[WK=0 PC=0x388 PROF=0x16000] c2[WK=3 PC=0x1de PROF=0xe000]`；`schedq[1..3]=01010130/01020230/01030310`
    - `q161-old: PDFIFO_PTR=0x909 HEAD=TAIL=448 tx_att total=134 ok=134 fail=0 ser=117 ka_sent=111 rxvp=11/0`
    - 42.2s wdump：`push=82256 pop=82246 q161 PDFPTR=0101 hd=488 tl=488 NOTEMPTY=4 POPRDY=4 UPD0=00020502`；`DSTM 1d48=0x7a 1d50=0xee`；`2c04=7a220200 2c08=ef240400`；BTX2 `[0x72c]=2`、`[0x740..0x75c]=0 0 deadbeef deadbeef 0 0x7001 0 0x00107c16`
    - 46.7s mpa：XLMAC port2 `CTRL=0x5003 MODE=0x20 TX_CTRL=0xc810 RX_CTRL=0x2400 RX_MAX=0x5f2 PAUSE=0xffe1c000 EEE=0 TX_SA=RX_SA=207852c97d3d`（=boot 值）；q162 `PDFIFO=0x901(WR=1 RD=9) TV=0xc DV=0xa HEAD=0x1af24 TAIL=0x1af4c`
  - **t5**（41.4s txdiag）：`q162 PDFIFO=0x901(WR=1 RD=9) HEAD=110372 TAIL=110412 pend=40 ST=0x3ffd8 TV=12/834 DV=10/714 NE=4 PR=4`；`BBH_TX2 SRAMPD=11 SRAMBYTE=772`；`q161-old PDFIFO=0x101 HEAD=TAIL=588 tx_att 168/168 ser=115 ka_sent=145`；43.65s wdump：`push=82289 pop=82279`、`1d48=0x9b 1d50=0xee`、`2c04=9c220200 2c08=ef240400`、`BTX2[0x740..0x75c]` 同上（`... 0x00107c16`）
    - 持续（76.8s）：`q162 PDFIFO=0x901 HEAD=110372 TAIL=110508 pend=136 ST=0x3ff78 TV=36/2502 DV=34/2382`；`BBH_TX2 SRAMPD=0`（清读后未再消费）；`q161-old tx_att 355/353 fail=2 ser=496`；90.1s：`push=82601 pop=82558`、`1d48=0x88 1d50=0xee`、`2c04=89220200 2c08=f1240400`
- **判读（m9w37）**：
  - 坏 boot 停摆点：**PDFIFO_PTR 的 WR−RD ≡ 8 (mod 16)**（t2/t5 0x901：1−9；m9w37b 0x800：0−8；段内冻结）；好 boot 恒 `WR==RD`（0x909/0x808/0x101/0x000）。停摆后 DQM TAIL 继续增长（TV 12→36 项，pend 40→136）、HEAD 冻结 110372、NE/PR 恒 4、`0x1d50` 恒 0xee、`0x2c04/0x2c08` 递增。
  - **BBH_TX2 并非“零消费”**：t2/t5 首次读 `SRAMPD=11`（820/772 B）非零 → 停摆前它取走了 11 个 PD，之后**完全停取**（清读后再无消费，0）；早前 m9w34 记 `BBH_TX2=0` 应为读清/采样时机差异。`q161-old ser` 递增、`tx_att ok` 正常（lport1 通路未受影响）。
  - XLMAC port2 寄存器与 boot/好 boot 相同；坏 boot 仍无 RCU stall。

### §50 m9w37b：坏 boot 补拍 `XLIF_TX_IF[2]`（好/坏均 0）（2026-12-30 04:57–05:04）

- `/tmp/m9w37b_run.py`（最多 5 尝试，抓到坏即停；好/坏都只读：mpa+wdump[+txdiag]）：**t1 即 BAD**（`board-m9w37b-t1-capture.log`，stalls=[]，`board-m9w37b-run.out`）。
  - `M9W37[pre] XLIF_TX_IF[2] @0x82d2b440 = 0x00000000`；`M9W37[wdump] ... = 0x00000000`（坏态同值 0）。
  - 35.3s txdiag：`q162 PDFIFO=0x800(WR=0 RD=8) HEAD=110384 TAIL=110388 pend=4 ST=0x3fffc TV=3/180 DV=1/60 NE=4 PR=4`；`BBH_TX2 SRAMPD=14 SRAMPKT=14 SRAMBYTE=1124`；`BBH_TX1 SRAMPD=12 SRAMBYTE=720`；`c0[WK=0 PC=0x388 PROF=0x16000] c2[WK=3 PC=0x1de PROF=0xe000]`；`q161-old PDFIFO=0 HEAD=TAIL=536 tx_att 140/136 fail=4 ser=9 ka_sent=123`。
  - 41.2s wdump：`push=82287 pop=82286 q161 PDFPTR=0 hd=680 tl=680`；`1d48=0xa9 1d50=0xf1`；`2c04=aa220200 2c08=f2240400`；38.1s mpa：q162 `PDFIFO=0x800 TV=3 DV=1 HEAD=0x1af30 TAIL=0x1af34`；XLMAC port2 同上（`TX_SA=RX_SA=207852c97d3d`）。
  - 再次符合 `WR−RD ≡ 8 (mod 16)`（0x800）。
- **好 boot 对照**（`TAG_BASE=m9w37b-g` 单轮，`board-m9w37b-g-t1-capture.log`，base ping 5/5，stalls=[]）：`M9W37[pre] XLIF_TX_IF[2] = 0x00000000`；mpa 32.0s q162 `PDFIFO=0x101(WR=1 RD=1) TV=0 DV=0 HEAD=TAIL=0x1af34`；XLMAC port2 同上 → **XLIF_TX_IF[2] 好/坏均 0，无差异**（与 txb §17 判断一致）。
- **状态**：HA off `off->OK`（192.168.1.254/.77 不可达）；archiver/runner 已停；提交 `b42e0a67` 已 push。


---

## §51 交叉引用与 m9w36/m9w37 临时脚本/日志归档清单（2026-12-30，离线收尾，不占板）

- **Type B 现状与兜底**：`M9-WRAPUP.md` §0.2（TXRST 清位/静态重写均不能恢复；唯一整块复位=BPCM `SR_CONTROL` 全 XRDP 需 data_path_init+fw 重载；坏 boot BBH_TX 先取 11~14 PD 后停取、`PDFIFO WR−RD≡8`、`0x1d50` 恒 0xee；XLIF/XLMAC 无差异；死锁已修 `b42e0a67`；兜底=整机复位/看门狗；默认 `lan_ports=0x2` 仅 LAN1 ~2%，LAN2/3 需显式 DTB 且标注偶发停摆）；`m9-multiport-recon.md` 末行交叉引用。
- **提交/HEAD**：`work/m9-build/owrt-crysister` HEAD=origin=`b42e0a67`（`m9w37 fix tx_lock deadlock; dump XLIF_TX_IF[2]`），working tree clean；前序 `11a4d326`（只读 TX 诊断 + btxrstw/btx2/btxw debugfs）。文档未 commit。
- **归档清单（`port/owrt-test/logs/`）**：
  - m9w36：`board-m9w36-t1.log`（诱导→清位→静态重写→wake6）；`board-m9w36-m9w36-t1.txt`（捕获副本）；`board-m9w36-run.out`、`board-m9w36_run.out`、`board-m9w36_run.py`（runner）、`board-serial_arc_m9w36.py`、`board-m9w36-t1_boot.out`、`board-m9w36-rec36.py`、`board-m9w36-t1-recovery.log`；hostping `board-hostping-m9w36-*.out`（7 个：base/a-base/b-induce/c-clear/d-rewrite/d-wake6/recovery-now）；镜像 `k618m9w36.elf` md5 `406c3ed9d30db48a300d8eb50e83df47`。
  - m9w37：`board-m9w37-t1..t6.log`、`board-m9w37-run.out`/`board-m9w37_run.out`/`board-m9w37_run.py`、`board-serial_arc_m9w37.py`、`board-m9w37-t{2,5}-capture.log`、`hostping-m9w37-t*.out`（24 个）+ `hostping-m9w37b-*.out`（2 个）；镜像 `k618m9w37.elf` md5 `12e653c2f10a1e25f8841375464bec07`。
  - m9w37b：`board-m9w37b-t1.log`/`board-m9w37b-t1-capture.log`、`board-m9w37b-g-t1.log`/`board-m9w37b-g-t1-capture.log`、`board-m9w37b-m9w37b-t1.txt`、`board-m9w37b-m9w37b-g-t1.txt`、`board-m9w37b-run.out`/`board-m9w37b_run.out`/`board-m9w37b_run.py`、`board-m9w37b-g-run.out`/`board-m9w37b_g_run.out`、`board-serial_arc_m9w37b.py`；镜像 `k618m9w37b.elf` md5 `a17e4603d120987f9e5afec447c396ea`。
  - 通用：`board-boottag2.py`（冷启包装）；DTB 均 `k618m9w17b.dtb`（md5 `05c6fde6da7b3b1d6911c3e57f296b08`）。
- **验证状态**：m9w37 6 冷启 4 好 2 坏、0 RCU stall（死锁修复通过）；Type B 未修；软件恢复实验全部无效 → 兜底整机复位。
