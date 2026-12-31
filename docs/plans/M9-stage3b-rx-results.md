# M9 Stage3b RX + netdev 结果（m9w–m9z3，2026-12-29）

> **读前更正（2026-12-29 22:35 文档收敛 m9w31a；历史原文保留）**：
> - §1–§5 为 m9w–m9z 阶段记录；其中 `RX_FLOW[295]=0x2000` 等为当时口径。m9w26 实测定案：**LAN1 flow=289（vport1）**，295 属 port4（vport4）；287/289/291/293/295 = vport 0/1/2/3/4（见 `M9-WRAPUP.md` §0.1、`m9-multiport-recon.md` §5.1/§5.5）。驱动未写 flow 表（CFE 已配好 289/291/293=vport1/2/3）。
> - §4 的遗留多数已由后续推进：大帧 §6.7、IP 固化 §6.6、RX 续排/限速 §6.14、多口/OTHERHOST §6.15–§6.19（LAN1 14/14、LAN3 4/6、LAN2 2/2 物理验证）。最新汇总见 `M9-WRAPUP.md` §0.1。

## 1. 结论
- **LAN1 收包并回复 ARP/ICMP 成功；宿主 `ping -c5 -W2 -I eth1 192.168.1.77` = 5/5 received, 0% loss（验收通过）。**
- 成功镜像：`work/m9-build/k618m9z.elf` md5 `af2426b025e7b14e19d23a5ed07973fe`；`k618m9z.dtb` md5 `05c6fde6da7b3b1d6911c3e57f296b08`（DTB `/chosen/bootargs` 改为 `bcm6858_xrdp.stage3=3`）。
- 完整串口日志：`port/owrt-test/logs/board-m9z-full-serial.log`；宿主抓包：`port/owrt-test/logs/m9z-router-eth1-cap.log`；过程记录：`docs/plans/M9-stage3-board-log.md` §9–§12。

## 2. RX 链路最终状态（CFE stock runner fw，未改写 core1/2 stock）
- CFE 启动时已建好 ring0/feed：core1 MEM ring0 @ `0x12da440`（1024 desc，widx 复查 770/ridx 770）、feed @ `0x01202180`（512 desc，`w=257 r=258`，valid=511）。驱动只需消费 + 稳产。
- QM group（CFE 设置，未改）：g3 `RNRC=0x00010201 QCFG=0x01000100 PD=0x00000c00 UPD=0x00000b80`（q256）；g8 `RNRC=0x00010e01 QCFG=0x010c010b PD=0x00000a00 UPD=0x00000bc0`（q268）。
- `RX_FLOW[295]=0x2000`（实读；未改成 0x4800，CFE 配置已把 port9 flow295 导向 CPU ring0）。（**口径更正（m9w26）**：295 是 port4 的 flow；LAN1 的 flow 是 **289**（vport1）；见 §6.15 与 WRAPUP §0.1）
- 中断：UBUS ISR/ITR 全 0，未走 GIC_SPI 128；驱动用 3 ms delayed work 轮询 ring0，实测足够（触发→回包 ~10–20 ms）。
- 关键协议点（见 board-log §10/§12）：
  - 描述符 slot = `desc_idx % 512`；feed 槽 = `desc_idx % 512` 的低 5 字节指针（`ptr` 即 `base | hi<<32`）+ `abs=1`（第 6/7 字节 `00 01`）。
  - feed 环 valid=(W-R) mod 512；**W 绝不能推进到 R**（fw 视 W==R 为空环）。启动时 valid=511，新 buffer 需在 hold 队列等待 fw 消费推进 R 后再写 W。m9y 因直接 `W++` 造成 W==R，RX 死锁 10 分钟；m9z 修复后持续稳定（累计 31 帧/0 err）。

## 3. netdev 实现（crysister `bcm6858_xrdp_main.c`；已提交并推送 fork：`Enthlinn/bcm685xx-immortalwrt` HEAD `e0fa53b9`（2026-12-29，含 DTS `stage3=3` 默认、m9z4–m9w10 修复）
- stage3=3 时注册 `eth0`（MAC `20:78:52:c9:7d:3c`），netifd 自动将其加入 `br-lan`；`ip addr add 192.168.1.77/24 dev br-lan` 后即验收。
- 收：3 ms poll 读 core1 ring0，解码 ptr/abs/len/off，`netdev_alloc_skb_ip_align`→`eth_type_trans`→`netif_rx`；回收 host buffer 入 hold→flush 写 feed。
- 发：复用 m9v 验证过的 **CFE 旧 CPU_TX ring**（core2 MEM+0x1380，8 slot，从 slot4 起扫；FPM pool4 token `0x82a00218` 取 512B buffer；BBH_TX1 SRAM PD；`RNR_REG_CPU_WAKEUP=(wk&~0xf)|3` 唤醒）。已验证发送 ARP Reply 与 ICMP Echo Reply。
- 统计（228 s ondemand）：`eth0 rx_pkts=31 rx_bytes=3690 tx_pkts=46 tx_bytes=5908 tx_drop=4 rx_drop=0 errs=0`；`br-lan rx=9 tx=19`（首次 5 包 ping 时）。

## 4. 遗留风险 / 未做
1. `ndo_start_xmit` 限制 14..512 B（tx_drop=4 为 DHCP 等 >512 B 帧）；MTU 仍 1500，大包（如 1472 B ping）会被丢弃。后续需用 FPM 多页/多 buffer 或 scatter 支持 1500 B。（**已由 §6.7 m9w15 解决**：TX 14..2047 B / RX ≤1728 B）
2. 纯 poll（3 ms）；未接 GIC_SPI 128 中断/ITR 0x80/0x8c。负载高时有延迟/CPU 占用风险。（后续 §6.14 m9w25 续排/限速；中断调研见 `m9-irq-recon.md`，仍为纯轮询）
3. IP 配置与 `stage3=3` 仍是手工/dtb patch；`files/` 顶层 overlay 不进 initramfs（`image.mk` 仅对磁盘镜像应用），要开箱即用需把 rc.local/配置放进 `staging_dir/.../root-bcmbca` 或改 image 构建。（**已解决**：`stage3=3` 已提交 `450283ae`；默认 IP 由 `99-bgw320-lan-ip` 固化 `1de76e5d`，见 §6.6）
4. RX hold 深度 16：极端高速突发（每 poll >16 帧）会丢缓冲；LAN1 单口测试未触发。
5. 未验证 ARP/ICMP 之外的协议（TCP/UDP、DHCP、IPv6、802.1Q、bridge 转发多口）；br-lan 默认 `192.168.1.1` 与 .77 并存。（**bridge 多口转发已由 §6.18/§6.19 验证**：br-lan 三口，外壳 LAN3/LAN2 口 ARP/ICMP 通）
6. 已提交并推送 fork（HEAD `450283ae`，DTS `stage3=3` 已默认）；驱动依赖 CFE 预留的 ring/feed/FPM/BBH 状态，冷启动 CFE 必须跑 stock fw。
7. **TX 偶发 boot 态停摆（重要）**：同一 `k618m9z.elf` 在 01:09/01:16（k618m9z2.elf，内核代码与 m9z 完全相同）及 01:27（旧 k618m9z.elf）三次 boot 中失败，01:48（m9z3，同旧 k618m9z.elf）恢复成功。失败签名：core2 fw 正常消费 TX ring 描述符（tx_pkts 增）、`DQM push` 增而 `pop` 停在 boot 值（lag 6→9→19 持续增大）→ BBH_TX1 不排空 DQM、线上无帧；RX/netdev 正常。成功 boot 中 `DQM push==pop`（m9z 82200/82200、m9z3 82245/82245）。Boot 前 DQM/ring0 初值与成败不严格相关（82090/738 与 82092/739 均出现过成功和失败）。根因未定位；当前驱动只重定位 BBH_TX1 的 DDRTM，RNRCFG/DMACFG/BBROUTE/PDBASE/PDSIZE 全依赖 CFE 设置，怀疑 probe 早期时序/复位或 BBH_TX1 未真正启动。（后续 §6.7–§6.13：默认 warmup=0 时 58/59 好；多口新增 q162/q163 停摆 2/6 见 §6.18 与 WRAPUP §0.1）

## 5. m9z3 复验（2026-12-29 01:48，TAG=m9z3）
- 镜像：`k618m9z.elf` md5 `af2426b025e7b14e19d23a5ed07973fe` + `k618m9z.dtb` md5 `05c6fde6da7b3b1d6911c3e57f296b08`（stage3=3）。
- 串口 `ip addr add 192.168.1.77/24 dev br-lan` 后：
  - 宿主 `ping -c5 -W2 -I eth1 192.168.1.77` → **5/5 received, 0% loss**（9.0–20.1 ms）；`ping -c20` → 20/20，0% loss。
  - 宿主 `ip neigh del 192.168.1.77 dev eth1` 后 ping，抓包 `board-m9z3-router-eth1-arp-cap.log`：ARP Request → 板 ARP Reply（60 B，`20:78:52:c9:7d:3c`）→ 2× ICMP Request/Reply；`ip neigh` 变 REACHABLE。
  - 板侧 372 s ondemand：`M9Y netdev=eth0 rx_pkts=47 rx_bytes=4150 tx_pkts=59 tx_bytes=6134 tx_drop=4 rx_drop=0 rx_drained=48 polls=18148 events=47 errs=0`；`ring0 w=786 r=786`、`feed w=273 r=274`；`DQM push=82245 pop=82245`；`FLOW295=0x2000`；UBUS ISR/ITR 全 0。
- 日志：`port/owrt-test/logs/board-m9z3.log`、`board-m9z3-full-serial.log`、`board-m9z3-router-eth1-cap.log`、`board-m9z3-router-eth1-arp-cap.log`；过程见 `M9-stage3-board-log.md` §13–§14。


---

## 6. 补充（m9z4–m9w10，2026-12-29 02:10–07:30）：RX/netdev 复核 + TX 偶发 boot 态停摆排查

> §4 第 7 条的旧猜测（probe 早期 BBH_TX1/BBH_TX1 时钟、复位等）已被后续数据推翻。以下为最新结论。

### 6.1 结论更新
- **RX / netdev / 回包链路稳定，无需再动**：m9w10 好 boot（t4，806 s uptime）上复核：宿主 `ping -c5 -W2 -I eth1 192.168.1.77` → **5 transmitted, 5 received, 0% loss**（6.4–8.8 ms）；宿主 tcpdump 见 ICMP echo request/reply 98 B 成对（`00:0e:c6:c1:88:41` ↔ `20:78:52:c9:7d:3c`）；板侧 `M9W10 STAT[cmd] push=86044 pop=86044 q161 PDFPTR=00000808 TV=0/0 DQMS=00040000 hd=125872 tl=125872 NOTEMPTY=0 POPRDY=0 UPD0=00000c06 c0 PC=0x3dc wedge=0`；`q256 PDFPTR=0x808`、`q257` 全 0、`q267 hd=tl=110512`、`UPD_FIFO_PTR` g0/g3/g8 平衡；`RNR c1 PC=0x01520c90`（stock fw 正常）。
- **好 boot 健康态下的压力测试**：板上 10 个并发 `ping -c1`（push 86329→86440，pop 同步）全部弹出、`wedge=0`、`PDFPTR=0x101→0x000`（WR==RD）→ 突发 TX 本身不触发停摆。
- **P0 TX 停摆仍存在**（未修复）：失败率约 50%（m9z6 1/2、m9z7 1/4、m9w8 0/4、m9w9 2/4、m9w10 2/4；m9z5 7/8）。
  - **Type A 已修**（boot 时 BPCM QUAD0 `-EBUSY` → `RC_QUAD mask=0xe` → 跳过 `S2-5` 与 `CFG_DDR_CFG` → core2 不消费 ring）：m9z7 起 `bcm6858_bpcm_xfer` 等 START 清除+重试、`quad_prepare` 强制 ready、`CFG_DDR_CFG` 去 quad_ready 门控；此后 4/4 boot 均 `mask=0xf`，Type A 不再出现。
  - **Type B（DS_TM 停摆）未解**：停摆现场 = core2 正常消费 CPU_TX ring（每帧 `consumed=1`；`DQM NUM_PUSHED` 按帧增长），但 **`DQM q161` 的 pop 冻结**（`NUM_POPPED` 停；`HEAD_PTR` 冻结；`NOTEMPTY`/`POPRDY` 对 q161 置位=2）、**`QM q161 PDFIFO` 指针只增不减**（好 boot WR==RD（0x808/0x909/0x101/0x0 循环），停摆固定 `WR=8/9, RD=0`）、**core0 从空闲 PC 0x115/0x13c 变为忙循环**（PC 在 0x1b1..0x1fed 间随采样变化，非 halt）；QM 健康计数无 drop/无拥塞、FIFO 状态全空（0x10000）、BBH_TX1 无事故（`SRAMPD=N SRAMBYTE=0` 说明它读到 0 长度 PD 或未取到）；core1（RX）与 core2 不受影响；`UPDFIFO_PTR` 始终平衡；`UPD/PD` 表（0x2a40/0x0）为空（好 boot 亦如此）。所有静态配置（QM 组、BBH_TX1、FPM_GLOBAL_CFG=0x38000000、RNR 寄存器）在好/坏 boot 完全一致；唯一差异为 DSTM 0x1800 entry1 的 `prefetch_pd=1` 与 0x2a28=`0x002c0300`（好 boot 分别 0x01010110/0），但在好 boot live 写 0x1808=0x30 无副作用（runner 也不改回）→ **未证实因果，更像 runner 内部状态痕迹**。
  - boot 时序特征：带 keepalive 的版本停摆集中在 netifd 重开 eth0 的突发之后（12.7–14.6 s）；不带 keepalive 的版本（m9z5b/m9z7）则出现在首个 post-idle 帧（26 s 左右首 ping ARP）。判断为与 boot 态相关的随机（DS_TM/QM 侧）问题，非驱动描述符格式（已与 CFE `rdd_cpu_tx_ring.c` 逐位对齐并通过好 boot 验证）。
- 尝试且失败的复苏手段（均在停摆现场、debugfs 写入）：core 0/1/2 各 task `CPU_WAKEUP`、QM 队列 enable/disable、QM group 配置重写、QM PDFIFO 指针写（读回不变=只读）、`btxrst 0x7fff`（只清 BBH_TX 侧，PDFPTR 0x109→0x008 后仍停）。停摆不可在线恢复，只能重新冷启。
- 尚未尝试/可继续的方向：① runner core0 image0 忙循环 PC 区（0x1b1..0x1fed）反汇编（需解码 RNR 指令集/CFE 的 runner fw 调试工具），确认是在等何种条件或异常陷阱；② 从 CFE/其他 SDK 找 RNR core 软复位/重启机制（`RNR_REGS` 只有 GLOBAL_CTRL/WAKEUP/INT/STATUS，无 restart）；③ 驱动侧缓解（TX 串行化/等待 DQM pop）——鉴于 m9w8 的 200 ms keepalive 并未降低失败率，前景不乐观。

### 6.2 变更摘要（驱动 `bcm6858_xrdp_main.c`，未 commit）
- m9z5：诊断 tick/dump + debugfs `qw/dw/bw/mw/rw/wake/btxrst`。
- m9z6：`hw_tx` 改 VALID-last（body→w1→w0，CFE 顺序），逐帧 TX 日志。
- m9z7：BPCM 重试 + quad 强制 ready + `CFG_DDR_CFG` 去门控；`btx_dump` 加 [0xb0..]。
- m9w8：200 ms keepalive（`ka_work`，0x88b5 "M9KA" 60 B）。
- m9w9：发现 FPM pool4 实际 256 B（`FPM_BUF_SIZE_1=256`）→ `hw_tx` 改用 8×2048 kmalloc+virt_to_phys DDR 缓冲（`tx_buf[8]/tx_buf_pa[8]`，`abs0/abs1` 绝对地址）；legacy FPM 路径步长改 256。
- m9w10：`ka_work` 加 DQM push/pop 楔死 watchdog（`WEDGE/UNWEDGE` + 自动 dump）；debugfs `stats`/`wdump`（`M9W10 STAT`/`QM HEALTH`/`DSTM`）。

### 6.3 镜像 md5 与日志
| TAG | ELF md5（`work/m9-build/k618*.elf`） | 冷启结果 | 备注 |
|---|---|---|---|
| m9z4 | `07af4ac02c1959290e12c327caba4279` | 多 boot：Type A/B 均见 | 2 s TICK、DQM/BBx1 读数 |
| m9z5 | `cea3c410647d95686a256a13ef1c0fc7` | 1/1 + 3/3 + 3/4 = **7/8** | 完整诊断 dump |
| m9z6 | `9f734e916c9e01c32c0502cd13b70df9` | **1/2** | t2 = Type A |
| m9z7 | `81c3bb5eaec64de1a4b39e8ea143b773` | **1/4** | Type A 修好；3 次 Type B |
| m9w8 | `8f420ed5f8c58a269e6a485ba9fb7e03` | **0/4** | keepalive 无帮助 |
| m9w9 | `9a7876911d79aebe371038b8dd7f64b1` | **2/4** | DDR TX 缓冲（FPM256 修复） |
| m9w10 | `c0a16ffe07660f86172f79172e513f2e` | **2/4** | watchdog + 全量 dump |

- DTB 全程 `05c6fde6da7b3b1d6911c3e57f296b08`（`bcm6858_xrdp.stage3=3`）。
- kernel.bin md5：m9z7 `1334998f0cdcdae4b3e558e8fd5a341d`；m9w9 `d384e038edf1f5451936633f4c0e548e`；m9w10 `839c8c06d5e112419bc7a26f37b8acf5`。
- 关键日志：`/tmp/serial_m9w10.log`（m9w10 4 次 trial 全串口）、`/tmp/m9w10-t{1..4}_full.log`、`/tmp/m9w9-t*.log`、`/tmp/m9z7-t*.log`、`/tmp/serial_m9w9.log`、`/tmp/serial_arc_m9w10.py`（归档脚本，已停）；宿主抓包 `/tmp/bcap-m9z6-t1.txt` 等；最终验收 `/tmp/hostping-final.txt`（07:25:30，5/5、0% loss）。
- 板子最终状态：`hap.py off` → `off -> OK`（07:28），`ping 192.168.1.254` 100% loss（断电）。
- 时间线：m9z4 02:11 → m9z5 03:18 → m9z6 04:06 → m9z7 04:54 → m9w8 05:48 → m9w9 06:15 → m9w10 06:59 构建；m9w10 4 trial 07:01–07:14；复核与停摆 dump 07:15–07:28。

### 6.4 m9w11–m9w12（TX 停摆深挖；未修复）
| TAG | ELF md5 | 冷启结果 | 备注 |
|---|---|---|---|
| m9w11 | `90caad2c98705663f7889a3cbb2c42b9` | **0/1** | halt core0 取真 CNTXT/DSTM；wedge 时 t1=0x54c(update_fifo_read)/t2=0x45c(flush)/t5-t10=0x178(tx_task) |
| m9w12 | `1e5017cd485fc02c5f4a533c0c229788` | **0/1** | 147-word 表快照回写 + CNTXT 回写 + prewarm + TX 串行化：**全部无效** |

- 停摆性质（目前最确定的结论）：停摆发生在 boot 后 12–18 s 的 netifd/br-lan 阶段（或首个 post-idle TX 后），~50% 随机；发生时 core2 正常消费 ring、DQM push 正常增长，但 QM 不再 pop DQM q161（`NOTEMPTY=2/POPRDY=2` 仍在），`PDFIFO_PTR` WR 领先 RD；BBH_TX1 无 PD（SRAMBYTE=0）；**core0 停留在 tx_task(0x178) 循环（PC=0x177/0x19e/0x1d8…）**，好 boot 为 0x115 空闲。
- 已排除/无效：VALID-last、FPM→DDR 缓冲、keepalive、prewarm、`hw_tx` 串行化、CNTXT+DSTM 表快照回写、QM/qcfg/组/唤醒/`btxrst` 等寄存器 poke。
- 剩余风险/建议：需要反汇编 CFE `runner_fw_0`（工具/ISA 未现成）或用 QM debug capture 看清 tx_task 等什么；或对照原厂 Linux `bcm6858_xrdp` 的 DS_TM/QM 初始化（CFE 表值已核对一致）。在未定位前，接受 ~50% boot 需重试；建议 lead 评估是否以"多次冷启直到好 boot"作为临时验收标准。


### 6.5 m9w13（Top1a/Top1b 修复实验）
| TAG | ELF md5 | 冷启结果 | 备注 |
|---|---|---|---|
| m9w13 | `08f5fc956a68df357ad3cb6e6c9802e5` | **1/4**（1 好 3 坏） | Top1a（EN 0→1+wake1/2/4/5）与 Top1b（全量快照回写）均无效 |

- 好 boot 上 `fix`（Top1a）安全：ping 后仍 OK；坏 boot（t2/t3/t4 共 3 次）Top1a 无效（PROF 从 `0x6000(THR=1)` 变 `0xa000(THR=2)` 但 pop 仅滴流、PDFPTR 仍 `0x109/0x901`、ping FAIL）。
- Top1b（t4 现场）：restore 成功（halt wait=0us、PC=0x1c5）但 5 s 无 pop、10 s 后仅滴流、ping FAIL → 无效。
- 坏 boot 现场：`1808=01010130`（prefetch_pd 置位不落）、`2a28=0x260300/0x780300/0xfe0300`（好 boot `0`）、`UPD0` 平衡、`c0 WAKE=0 PROF=0x6000(THR=1)`、c0 PC 在 `0x1xx–0x1xxx` 扫、`PWRSAVE=0xf20`；`BKPT_*`/`CFG0x70` 读 `deadbeef`。
- 结论与建议：停摆卡点在 QM 侧（q161 PDFIFO/DQM 流水），core0 复位无效；下一步做 QM 级复位实验（QM SW_RST / 重配 q161）并配合反汇编 thread1 prefetch 路径。


### 6.6 m9w14（LAN IP 开箱即用固化）
| TAG | ELF md5 | 冷启结果 | 备注 |
|---|---|---|---|
| m9w14 | `c260894953990d945278b7f0f2538c48` | **2/3**（t1 坏 boot、t2/t3 好 boot） | 新增 `etc/uci-defaults/99-bgw320-lan-ip`；IP 3/3 boot 自动生效；好 boot 免手工 `ip addr add` 直接 ping 5/5 |

- 改动：`target/linux/bcmbca/base-files/etc/uci-defaults/99-bgw320-lan-ip`（S10boot 阶段把 `network.lan.ipaddr` 设为 `192.168.1.77/24` + `192.168.1.1/24`，netifd 在 S20network 首载即生效）。
- 验收：t2/t3 `ping -c5 -W2 -I eth1 192.168.1.77` → 5/5 0% loss（含 +5s late ping）；t1 因 Type-B TX 楔死 100% loss，但 IP 已自动配置在 br-lan（`inet 192.168.1.77/24` + secondary `192.168.1.1/24`）。


### 6.7 m9w15（大帧 >512 B → 1500 B）
| TAG | ELF md5 | 冷启结果 | 备注 |
|---|---|---|---|
| m9w15 | `cbbdca063e3179a66a29c3f785142cc9` | 3/3 好 boot（大帧全过） | 放开自设 512 B 限制：`TX_FRAME_MAX=2047`、`RX_BUF_LIMIT=1728` |

- 根因：512 B 是驱动遗留（FPM pool4 时代），CFE CPU_TX ring 本身支持 <2048 B（`RDD_CPU_TX_MAX_BUF_SIZE 2048`，每 slot 2048 DDR 缓冲 + abs 物理地址）；RX feed 主机缓冲槽位实测 1728 B。
- 结果：`ping -s 1472 -p 5a` → 3/3 0% loss，宿主抓包 6×`length 1514`（3 req + 3 reply，0x5a 填充）；对照 `-s 1200`(1242B)/`-s 1400`(1442B)/`-s 200`(242B) 均通；板日志 `RX plen=1514`、`TX len=1514 consumed=1`；`tx_drop=0`、`DQM push=pop`、`DDRPD=0`、`LENERR=0`。
- 限制：TX ≤2047 B，RX 单缓冲 ≤1728 B（MTU 1500 + VLAN 1518 足够）；Type B 楔死问题仍在（本轮 3 次均未命中）。

### 6.8 m9w16（LAN1 大帧压测 / 中断轻探）
| TAG | ELF md5 | 冷启 | 结果 |
|---|---|---|---|
| m9w16（=m9w15 镜像） | `cbbdca063e3179a66a29c3f785142cc9` | 1/1 好 boot | 板侧 0 丢包；中断不可行 |

- 汇总：host→board 1472B 500/1000/2000 包（2ms/1ms/0ms 间隔）与 56B/1200B 对照：板 `rx_pkts==sent`、`tx_pkts==sent(±1)`、`rx_drop=tx_drop=0`、errs=0，CPU busy 3.4–7.4%，poll 未饱和；宿主脚本默认 rcvbuf 下报 43–75% 丢包是**压测脚本假象**（tcpdump 500/500 回复上线、eth1 rx drop 0、softnet dropped 0、Icmp InEchoReps +502；脚本改 SO_RCVBUF=16MB 后仅 0.1–0.2%，即 1–4 包计时边界）。
- 板→宿主 `ping -A -c 500 -s 1472`：0% loss（13.7/23.2/30.0 ms，`-A` 粒度限速 ~45pps）；双向并行：板 0% loss、宿主 0.2%。
- 中断：DTS `interrupts=<GIC_SPI 128 IRQ_TYPE_LEVEL_HIGH>` 已有（virq 15）但 stock fw0 未使能：压测期间 `UBUS ISR/ITR=0`、`RNR_INT_CTRL/MASK=0`、`/proc/interrupts` 无 xrdp → 结论**轮询为准，硬中断需新微码**。
- 限制/风险：①脚本 RTT（avg 58–98ms）为 perl 慢收假象（min 1.0–1.3ms 接近真值）；②BusyBox ping -A 仅 ~45pps，板 TX 压力由 host flood 的回复流量覆盖（500 回复/1s 窗口）；③TCP 吞吐未测（板侧无 iperf3/nc）；④Type B 楔死仍是主风险（本轮未命中）。
### 6.9 m9w17/m9w17b/m9w17c（S3 boot precheck/clean_init 实测：QM 0x04 bit12 必杀 RX）

- **根因（m9w17b 5/5 失败）**：net_open 的 S3 precheck `bcm6858_w17_precheck` 在**每次** boot 都误判：
  - 第一次 @17.05s `PRECHECK BAD (state=1)`——state 其实 OK，但 PC 12 次 msleep(1s) 间持续在变（好 boot 也如此）→ PC 稳定判据假阳性；
  - clean_init 写 `qm 0x04=0x1000`（QM_SW_RST_CTRL bit12 `TM_FIFO_PTR_SW_RST`）**粘滞且不清除**（读回 0x1000）→ 该位一置位，QM 停止向 runner/BBH 推送 PD：TX `consumed=1` 但 BBH_TX1 DBG 恒 0（284 ticks 全 0），RX 帧停在 q267（TV=5/490、DQM 空、PDFPTR=0x08）不再进 ring0；
  - 第二次 open（~33s）state 因 PROF 0x16000→0x6000（THR1）、1808 0x1010110→0x1010130（prefetch_pd=1，首包后正常态）又被判 BAD 再 clean_init 一次；两次 PRECHECK FAIL 后照常放行 → RX/TX 双死。
- **m9w17c（`w17s3=0` 默认关 precheck）对照**：冷启 1 次 base ping 5/5、rx_lines=6，core0 PC=0x115、q161 PDFPTR=0；随后逐步注入 clean_init 写入：
  - `qw 4 1000` → ping 0/5、rx_delta=0、BTx1 DBG 全 0、q161 PDFPTR=0/TV=49、q267 TV=5/490 hd==tl（ping 帧到达 QM/DQM 但被停住）→ **bit12 置位即 RX 死**；
  - `qw 4 0` → BTx1 DBG SRAMPD=5/SRAMBYTE=414、q161 PDFPTR=0x909（TX 恢复），**RX 不恢复**（rx_pkts 仍 6，q267 PDFPTR=0x08 WR=8 RD=0）；对 q267 CFGB 关→开仅重置 DQM hd/tl 0/16，不恢复 RX；
  - `mw 0 1808 1010110` 后 q161 PDFPTR=0x901、hd/tl 行进（Type B 样停摆）；2a40/2a80/2a28/top1a 均无 RX。
- **结论/建议**：
  1. 删除/禁用 S3 的 `qm 0x04 bit12`（报告 §8 S1 的 self-clearing 判断错误：bit12 不自动清除，必须写 0 清；置位期间 RX/TX 全停，未找到恢复 RX 的方法）。`w17s3` 保持默认 0（当前驱动树）。
  2. precheck 的 PC 稳定性判据不可用（正常 boot PC 每读必变）；PROF/0x1808 的运行态基线也不应作为“异常”判据（0x6000+0x1010130 是首包后的正常值）。
  3. Type B 的停摆形态与 bit12 置位后的 QM 停推同形（q161 PDFPTR=WR=8 RD=0、TV 增、BTx1=0），支持“QM TM/PDFIFO 指针/上传队列错位”方向；但 top1a/top1b 与 clean_init 均未能复位。
- **风险/未解**：RX 一旦被 bit12 杀死无法在运行中恢复（需更完整重初始化 core1/QM）；Type B 未修（m9w13/m9w17 实验皆未复现可用的 recovery）。
- 产物：`/tmp/serial_m9w17c.log`、`/tmp/m9w17c_run.out`、`/tmp/m9w17c-t1-*.dump`、`/tmp/m9w17b_run.out`、`/tmp/serial_m9w17b_keep.log`。

### 6.10 m9w18（net_open TX 预热实验：无效）

- 假设：Type B 由“首个 RX/TX 交错”触发；在 `bcm6858_net_open` 的 RX poll 启动前用 `bcm6858_hw_tx` 发 1 帧 60B 广播 0x88B5 dummy（"M9WARMUP"）并 `msleep(200)`。
- 结果：12 次冷启 **5 good / 7 bad**（t3,t5,t9,t10,t11 好；好 boot host→board 5/5、board→host 3/3、late 5/5）；24/24 预热 TX `consumed=1`（att=1）；首次 open 后 12/12 状态健康（PROF=0x16000、2a28=0、PDFPTR161=0x0101、push=pop、hd=tl）。
- 坏 boot 的楔死全部发生在首次 open（~4.8s）后 ~2.4s（7.11–7.36s）的 eth0 TX/RX 突发期间（第二次 open 之前）；第二次 open 时 warmup 行已见坏态（PROF=0x6000、PDFPTR161=0x0008/0x0901/0x0109、2a28 非 0、push>pop）。好 boot 全程无 WEDGE。
- 结论：预热不改变 Type B 发生率（≈50% → 42%），触发窗口不是“首帧”，而是 eth0 阶段（4.85–7.0s）的 TX/RX 突发；`warmup` 默认恢复为 0（参数保留），m9w18b 已重建/部署。
- 限制：坏 boot 后 RX 仍正常（rx_lines=5–7，ping echo 请求均进 ring0、进 netdev），仅 TX 停；坏 boot 的 board→host ping 报 0/3（或解析失败 -1）。

### 6.11 m9w19（TX pacing 实验：A 12/12、B 11/12；pace 未实际触发；1472B 压测 1000pps 0 丢包、4.8kpps 上限丢包）

- 改动：`tx_pace_us`（默认 0）/`tx_pace_window_ms`（默认 0）module param；`bcm6858_tx_pace()` 在 `tx_lock` 内 `udelay` 补足与上一帧 consumed 的间隔；窗口模式只在首次 net_open 后 `tx_pace_window_ms` 内生效；TX 日志追加 `pace=%d/%u`；debugfs `pace` 命令；net_open 打印 `m9w19:`。
- 镜像：kernel `9bdfeee1b0e98c9302a9893c6591f74c`，ELF `adc1f08ddf4595222cdc6cbb97084e93`；DTB 变体 `_p5`/`_p5w`/`_p2`/`_p10`。
- 结果：A（5000us 全时段）**12/12 好**；B（5000us + 5s 窗口）**11/12 好**（t11 FAIL 于 7.081s，burst waits=0、ser=2）。好 boot 的 burst 内 pace waits 几乎为 0（A 4 轮各 1 次、B 0 次）→ pace 睡眠本身不是改善原因。
- 突发画像：1043B 帧 = preinit failsafe 广播（192.168.1.1→192.168.1.255:4919 UDP，1001B payload，"Please press button now to enter failsafe"，`30_failsafe_wait`/`fs_failsafe_wait_timeout=4`，4 包每秒 1 发）；另有 RS 70B/NS 86B/MLD 90B；M9KA 60B 0x88B5 每 200ms（wire 可见）。
- 压测（好 boot）：2000×1472@1ms（1000pps）→ 板 rx/tx Δ=**2000/2000（0 丢包）**；500@2ms、1000@1ms 亦 0 丢包；2000@0ms（~4.8kpps）→ 板只收到 782–1218/2000（丢 40–60%）。根因：RX poll 在 HZ=100 下实测 ~18–20ms 一次 × 64 desc/次 ≈ 3.5kpps 排空上限；0ms 档超出。m9w16 的 0ms 档 0 丢包实为 flooder 回环限速到 ~425pps（elapsed 6.23s）所致。
- 风险/后续：如需支持 >3.5kpps 线速 1472B，可 (a) poll 内 `n==cap` 续排/提高 cap；(b) hw_tx 的同步 ser/pop 等待改为异步或缩短。

### 6.12 m9w20–m9w23（A0 对照 + 触发因素定位：pace 无关；warmup=1 触发 Type B）

- 对照实验数据：
  | 镜像/配置 | warmup | pace | 冷启好/总 | 日志 |
  |---|---|---|---|---|
  | m9w18 ELF + m9w19.dtb（m9w18 run） | 1 (delay 200) | 0 | 5/12 | serial_m9w18.log |
  | m9w19 ELF + p5 dtb（A） | 0 | 5000 | 12/12 | serial_m9w19a.log |
  | m9w19 ELF + p5w dtb（B） | 0 | 5000+5s 窗 | 11/12 | serial_m9w19b.log |
  | **m9w20：m9w19 ELF + 默认 dtb（A0）** | 0 | 0 | **12/12** | serial_m9w20.log |
  | **m9w21：m9w18b ELF（无 pace 代码）** | 0 | — | **6/6** | serial_m9w21.log |
  | **m9w22：m9w18 ELF（warmup=1, delay 200）** | 1 | — | **3/6** | serial_m9w22.log |
  | **m9w23：m9w18b ELF + dtb(warmup=1, delay=0)** | 1 | — | **2/6** | serial_m9w23.log |
- 结论：`tx_pace_us` 不参与 m9w19 的好转（A0 12/12、无 pace 6/6；A/B 期 pace wait 极少）；warmup=1 与坏 boot 强相关（10/24 好 vs m9w15 后 warmup=0 46/47 好），且与 delay 无关；嫌疑为 net_open 里 rx_poll 启动前的 60B warmup TX；遗留：m9w15 前 warmup=0 仅 7/17 好，未解释。
- 风险/建议：保持 warmup=0、pace=0 默认；warmup 触发机制待做“移到 rx_poll 启动后”实验；路由器 /tmp/tftp 需防 tmpfs 满（16:47 误删已恢复）。

### 6.13 m9w24 收尾验证（纯 HEAD `d9559e98`，无 warmup/pace 代码）：12/12 好

- 回退未提交改动后重建：kernel `4dcc49e2…`，`k618m9w24.elf` `30f25876cb28a397238c9c3194afa34c`，DTB `05c6fde6…`（=`k618m9w17b.dtb`，内容未变，无新 dtb）。
- 12 次冷启 **12/12 好**（host base 5/5、late 5/5 全过；0 WEDGE；日志无 warmup/pace 字样；b2h 3/3×9、-1×3 为脚本统计）；日志 `/tmp/m9w24_run.out`、`/tmp/serial_m9w24.log`。
- 首轮 17:18 曾因路由器 `/tmp/tftp/` 缺 `k618m9w17b.dtb` 连续 4 轮 bootfail（CFE TFTP error），补传后重跑 12 轮（不计入）。
- 汇总：warmup=0（默认）自 m9w15 起 58/59 好（98.3%）；warmup=1 10/24 好（41.7%）；pace 未证实有效；pre-m9w15 7/17 原因未定。
- 建议：保持纯 HEAD 默认（warmup/pace 不合并）；如需彻底消除 Type B，可继续验证“warmup TX 位于 rx_poll 启动前”的机制（把 warmup TX 移到 `schedule_delayed_work(rx_poll_work,0)` 之后重试）。

### 6.14 m9w25：RX poll 续排/提 cap + rx_hold 防泄漏（commit `e7a8eb05`，已 push）

- 改动：`rx_hold` 512 项（原 16，满即静默丢 buffer 泄漏 feed 槽）+ 满时 break 不推进 r0ri；`memcpy_fromio` 拷贝；`bcm6858_rx_poll_work` 循环消费（单次 cap 256、单轮 ≤1024 desc 或 4ms）、ring0 未空立即续排、hold 满/错退 3ms；保持 warmup=0、无 pace、TX 不变。
- 镜像：kernel `ec7876808d551a663173c38ac590cc67`，`k618m9w25.elf` `b22b092e0a6d5a98c19e27c06111ba75`，DTB `05c6fde6da7b3b1d6911c3e57f296b08`。
- 冷启回归：12/12 好（0 WEDGE；hold_full=0；RX poll 日志 169 条，`descs in N rounds`）。
- 压测（第 12 轮好 boot）：1000pps 2000×1472 → 板 rx +2000 / tx +2000、0 丢包；**~4.8kpps@0ms 2000×1472 → 板 +2000/+2000、0 丢包**（两次复测均 0；m9w19 同测试仅 782–1218/2000）；短帧 4000×64@0ms(~13kpps) 板收 1931/4000（~6kpps 上限，ring0/fw 侧丢，驱动 rx_drop=0）。
- 剩余风险/上限：短帧高 pps >~6kpps 仍丢；`rx_hold` 满时依赖下轮 poll（当前 hold_full 恒 0）；未启用 NAPI/中断，纯 workqueue 轮询；更高速率未测。

### 6.15 m9w26：多口只读 A 组 dump（`k618m9w26.elf`，2/2 冷启好）

- 目的：为 LAN2/LAN3 多口 bring-up 定案 flow/vport、BBH_RX 实例、QEGPHY 上电、XLMAC port2/3 状态、Q162/163 配置；只读（不改写入路径、不动端口1 行为）。
- 镜像：`k618m9w26.elf` md5 `5880bbdf3f5af76b3716656bb49006e6`，kernel `8afc5c49a7f401468cabec2d342548cb`，`k618m9w17b.dtb`（05c6fde6…）；基线 HEAD `e7a8eb05` + 未提交 +214 行只读打印（boot 调 `M9MP[boot] A1..A7`，debugfs `echo mpa` 出 `M9MP[cmd]`）。
- 结果：2/2 冷启好（base ping 5/5 0% loss，ARP+ICMP 双向抓包），boot dump 43 行 ×2 轮仅 2 项动态差（q161 PDFIFO_PTR、schedq[1].prefetch）。
- 关键读值：**flow 表 287/289/291/293/295 = 0x0000/0x0800/0x1000/0x1800/0x2000（vport 0/1/2/3/4）→ LAN1=289、LAN2=291、LAN3=293、port4=295 定案**；`QEGPHY_CNTRL=0x1080`（EXT_PWR_DOWN=0 全上电、PLL_LOCK=1、RCLK_LOCK=2）；MDIO addr1..4 全 id `0xae025381`（addr2 link up，addr1/3/4 link down 无 AN）；BBH_RX0..3 `ENABLE=0x3 SBPMCFG=0x0f DISPVIQ=0x4/0x101/0x202/0x303`；XLMAC port2/3 `CTRL=0x5003 MODE=0x20 TX_CTRL=0xc813 RX_MAX=0x5ee SA=0`（CFE 已使能，仅缺 SA）；q162/q163 `DQM CFGB=0x80000000 SZ=0x400003 HEAD=TAIL=0`、QM g0 `QCFG=0x00ff00a0` 覆盖 160..255、DSTM schedq[2]/[3] enable（bbq/sched 2/3、quantum 1）。
- 完整 A1..A8 实读行见 `M9-stage3-board-log.md` §36 与 `port/owrt-test/logs/board-m9w26-t{1,2}.log`；结论回填 `m9-multiport-recon.md` §5.1。HA off 确认；未 commit。

### 6.16 m9w27：多口参数化（MP-B1）——LAN2/3 XLMAC/PHY + 内部 TX 验证（`k618m9w27.elf`，默认 1/1 + mp 2/2 冷启好；commit `2fd7d56e`）

- 目的：按 `m9-multiport-recon.md` 将驱动端口参数化（`lan_ports`/`tx_lport` + 端口表），bring-up LAN2/3 XLMAC/PHY，并用 debugfs `mp_tx <lport> <count>` 验证 LAN2/3 走 q162/q163 → BBH_TX2/3 的内部 TX；默认参数保持 LAN1 行为不变。
- 镜像：`k618m9w27.elf` md5 `7e1b1fc0a36c390e4484aa804de6b495`，kernel `7a5b24fc5f728002eeeae21b72d28f9c`，DTB 默认 `k618m9w27.dtb`＝`k618m9w17b.dtb`（`05c6fde6…`），多口变体 `k618m9w27_mp.dtb`（`2b2e515b…`，bootargs `lan_ports=0xe tx_lport=1`）。
- 结果（3 冷启，日志 `port/owrt-test/logs/board-m9w27-t{1,2,3}.log`）：
  - t1 默认（lan_ports=0x2）：仅 LAN1；`mp_tx 2 2` 被拒 `lport 2 not enabled` rc=-22；ping 5/5×2；RXVP 12 帧 `vp=1 lan=1`。
  - t2/t3 mp（lan_ports=0xe）：LAN1/2/3 全部 enable；`LPORT_CNTRL=0x210`、QEGPHY（0x1080/0x522）未写；XLMAC2 `TX_CTRL=0x1100000c810 RX_MAX=0x5f2 SA=0x207852c97d3d`、XLMAC3 `SA=0x207852c97d3e`；PHY3/4 link=0（PHY2 link=1 1000/full）；ping 5/5×2。
  - `mp_tx 2 8`：sent=8/8 consumed_ok=8，DQM push=pop（+9），q162 HEAD=TAIL 0→36，PDFIFO_PTR→0；`BBH_TX2 SRAMPD=8 SRAMPKT=8 SRAMBYTE=480`（LENERR=0）。
  - `mp_tx 3 8`：sent=8/8 consumed_ok=8，DQM（+8/+9），q163 HEAD=TAIL 0→36；`BBH_TX3 SRAMPD=8 SRAMPKT=8 SRAMBYTE=480`（LENERR=0）。
- 结论：LAN2/3 的 TX 路径（q162/q163 → BBH_TX2/3 → XLMAC2/3）在默认 boot 初始化后可用；RX desc `vp/lan` 解码成立（LAN1 实测 vp=1/lan=1）；LAN2/3 RX（vp=2/3、PHY3/4 link）与分 netdev 留待 m9mp-c。
- 未决/限制：RXVP `flow` 字段解码未定（0）；BBH_RX1..3 RX 未打流；未启用中断/NAPI。

### 6.17 m9w28：MP-C1 多 netdev + RX vp demux + 每口 link/carrier + br-lan 三口（`k618m9w28.elf`；7 冷启 7/7 hostping 0% loss）

- 目的：按 `m9-multiport-recon.md` §3 C 组实现多 netdev（eth0/eth1/eth2 ↔ LAN1/2/3）、TX 按 lport 路由、RX 单 ring0 按 desc `vp` demux、每口 PHY link/carrier，并让 br-lan 带三口；LAN2/3 物理验证不在本轮（仍插 LAN1）。
- 镜像：`k618m9w28.elf`（= `k618m9w28b.elf`）md5 `201317840186fa24a77435a5e45d7bb6`，kernel `8eb65dbacf58d5224aa7f65b3f4c025a`，DTB `k618m9w17b.dtb`（`05c6fde6…`）；回退 DTB `k618m9w28_l1.dtb`（`7b4bf26d…`，`lan_ports=0x2`）。构建日志 `work/m9-build/build-m9w28b.log`。
- 冷启（7 轮，`board-m9w28b-t{1..7}.log`；t1–t6 多口，t7 回退）：14/14 hostping（base + mp_tx 后）**5/5 0% loss**；ARP/ICMP 双向抓包正常。
  - 多口（t1–t6）：3 netdev `eth0/eth1/eth2` MAC `20:78:52:c9:7d:3c/3d/3e` lport 1/2/3；`m9w28: 3 netdev(s) registered, primary=eth0 (lport=1)`；`m9w28 LINK: lport=1 phy2 link=1 carrier=1 phydev=bound`、`lport=2 phy3 link=0 carrier=0 phydev=none`、`lport=3 phy4 link=0 carrier=0 phydev=none`；sysfs `eth0 carrier=1 oper=up`、`eth1/eth2 carrier=0 oper=down`（初始 carrier off 并等 link 轮询置位）；`br-lan: port 1(eth0)` forwarding、`port 2(eth1)/3(eth2)` disabled（成员在：`BRIF=eth0 eth1 eth2`）；br-lan `.77/24` + `.1/24`；RXVP 11–13 帧 `vp=1 lan=1 flow=0 dev=eth0`，**`rxvp_drop=0`**；`mp_tx 2 8`/`3 8`：`sent=8/8 consumed_ok=8`、q162/q163 HEAD=TAIL、`BBH_TX2/3 SRAMPD=8 SRAMPKT=8 SRAMBYTE=480`、LENERR=0。
  - 回退（t7，`lan_ports=0x2`）：1 netdev eth0；br-lan 仅 eth0；`mp_tx 2 2` rc=-22；ping 5/5×2。
- 说明：首版误改 `99-default_network`（被 bcmbca `02_network` 的 network 对象短路）导致 br-lan 仅 eth0，已改为 `02_network` 条件（`[ -d /sys/class/net/eth2 ]` → lan `eth0 eth1 eth2`，否则旧 lan/wan）；前缀轮日志保留 `board-m9w28pre-t{1..7}.log`。
- 未决：LAN2/3 物理 link（PHY3/4）与 vp=2/3 实收需改线验证（m9mp-b2）；eth1/eth2 无 carrier 时不转发；中断/NAPI 未做。


### 6.18 m9w29（MP-B2a）：物理改线到外壳 LAN3（lport2）验证；OTHERHOST 丢包修复（`k618m9w28c.elf`，6 多口冷启 4/6 + 1 回退；后提交为 `587f1bc0`）

- 任务：网线改插外壳 LAN3（推断反序：LAN4=lport1、LAN3=lport2、LAN2=lport3、LAN1(5G)=port4）→ 验证 lport2/eth1/PHY3 收发包。
- 首轮（`k618m9w28.elf`）：PHY3 link=1、eth1 carrier=1/up、eth0/2 carrier=0、BRIF=eth0 eth1 eth2、RXVP `vp=2 dev=eth1`（RX 正常），但 host ping 0% loss、tcpdump 无板帧 → 根因：桥 MAC（eth0 `…3c`）≠ eth1 MAC（`…3d`）→ `eth_type_trans(skb, eth1)` 置 `PACKET_OTHERHOST`，驱动 `rx_consume` 丢包。
- 修复（`bcm6858_rx_consume`）：删除 OTHERHOST 丢包，一律 `netif_rx`。镜像：`k618m9w28c.elf` md5 `c1576f23113b6a321cf9339d0a2abf97`，kernel `7ee97f117d790a7e3233430e3ac76cac`，DTB `k618m9w17b.dtb`（`05c6fde6…`）；回退 DTB `k618m9w28_l1.dtb`。
- 冷启（6 多口 + 1 回退，日志 `board-m9w28c-t{2..6}.log`、回退 `board-m9w28c-t1.log.l1`（原 t1 多口日志被覆盖，见 `/tmp/serial_m9w28c.log`）；`/tmp/m9w28c_run.out`、`/tmp/m9w28c_l1.out`）：**t1/t4/t5/t6 PASS（4/6）**，t2/t3 FAIL。PASS：base 5/5 + 长 ping 30/30 + final 5/5 全 0% loss；tcpdump 双向（ARP request/reply、ICMP echo request/reply 98 B）；RXVP vp=2→eth1；`mp_tx 2 1` q162 HEAD/TAIL 110528→110532、consumed_ok=1。FAIL：RX/桥正常但 q162 DQM 卡滞（TX consumed=1 不入线，DQM push−pop 递增、q162 积压 33 tokens；q161/ka 正常、core0 PC=0x115 idle、core2 WK=3）——与 m9w10 q161 Type B 同族，boot 13–15 s 曾有 q162 TX，卡滞在 30 s 后 ping。
- 回退（l1 DTB，`lan_ports=0x2`）：1 netdev eth0；lport2/3 `enabled=0 dev=-`；`RXVP drop[1]` 计数（vp=2 未使能）。
- 结论：物理 **外壳 LAN3 = lport2** 已验；OTHERHOST 修复有效；遗留 q162 间歇 DQM 卡滞（2/6）待查；修复随后由 lead 提交为 **`587f1bc0`** 并 push origin/master、HA off。

### 6.19 m9w30（MP-B2b）：物理改线到外壳 LAN2（lport3）验证（`k618m9w28c.elf`，2/2 冷启好）

- 任务：网线移到外壳 LAN2（lport3/eth2/PHY4/vp=3/q163/flow 293）；基线 `587f1bc0`；镜像复用 `k618m9w28c.elf`（`c1576f23…`）+ `k618m9w17b.dtb`（`05c6fde6…`）。
- 冷启（2 轮后手动停止，未跑满 6 轮；`board-m9w30-t{1,2}.log`、`/tmp/serial_m9w30.log`、`/tmp/m9w30_run.out`）：**t1/t2 均好**。
  - PHY4 `link=1 aneg-done speed=1000/full bmsr=0x79ed stat1000=0x7800`（5.14 s）；PHY2/3 link=0；`NETDEV eth0 carrier=0 oper=down / eth1 carrier=0 oper=down / eth2 carrier=1 oper=unknown`（桥口 oper=unknown 同 m9w29 eth1）；`m9w28 LINK: lport=3 phy4 enabled=1 dev=eth2 link=1 carrier=1`；`BRIF=eth0 eth1 eth2`；`br-lan: port 3(eth2) entered forwarding state`。
  - RX：`RXVP[1..16] b8=86 vp=3 lan=1 plen=98/60 dev=eth2`（16 条，`RXVP drop=0`）；`m9y RX[]` dev=eth2 36 条。
  - TX：`mp_tx 3 1` → `sent=1/1 consumed_ok=1`；q163 `HEAD/TAIL 110528→110532`、PDFPTR `0→0x101`、DQM push/pop +1/+1；`BBH_TX3 delta` 行出现；q162 保持 0。
  - host：base 5/5 0% loss、长 ping 30/30 0% loss（t1 min/avg/max 6.299/25.177/37.769 ms）、动态 ARP 3/3 0% loss + neigh REACHABLE、final 5/5 0% loss；tcpdump 双向 ARP/ICMP（板 ARP request→host ARP reply→ICMP echo reply 98 B）。
- 结论：**外壳 LAN2 = lport3** 验证通过；三口（LAN4/LAN3/LAN2 → lport1/2/3）物理全部完成；本轮 2/2 未复现 q162/q163 停摆。收尾 HA off → `off->OK`；未 commit（驱动无改动）。


### 6.20 m9w32（MP-B2 收尾）：线回外壳 LAN4 做 LAN1 回归（`k618m9w28c.elf` + `k618m9w17b.dtb`；基线 `587f1bc0`；6/6 好、0 停摆）

- 任务：网线移回外壳 LAN4（lport1/eth0/PHY2/vp=1/q161/BBH_TX1/flow 289），纯回归（不改代码/DTB），验证 OTHERHOST 修复对 LAN1 无回归。
- 镜像：`k618m9w28c.elf`（md5 `c1576f23113b6a321cf9339d0a2abf97`，kernel `7ee97f117d790a7e3233430e3ac76cac`）+ `k618m9w17b.dtb`（`05c6fde6da7b3b1d6911c3e57f296b08`）；`/mnt/c/tftproot` 与 router `/tmp/tftp` md5 一致。
- 冷启（6 轮不早停；日志 `port/owrt-test/logs/board-m9w32-t{1..6}.log`、`/tmp/m9w32_run.out`、`/tmp/serial_m9w32.log`、`/tmp/hostping-m9w32-t{1..6}.out`/`-long.out`/`-arp.out`/`-t{n}c.out`）：**6/6 全好（0 WEDGE）**。
  - 每轮一致：PHY2 `link=1 aneg-done speed=1000/full bmsr=0x79ed stat1000=0x7800`；PHY3/4 `link=0`；`NETDEV eth0 carrier=1 oper=up / eth1 carrier=0 oper=down / eth2 carrier=0 oper=down`；`m9w28 LINK: lport=1 phy2 enabled=1 dev=eth0 link=1 carrier=1`、lport2/3 `link=0 carrier=0`；`br-lan: port 1(eth0) forwarding`、port 2(eth1)/3(eth2) disabled；`m9y netdev eth0 opened (lport=1 carrier=1)`。
  - RX：`RXVP[1..16] b8=0x82 vp=1 lan=1 flow=0 plen=98/60 dev=eth0`（16 条，`RXVP drop=0`）。
  - TX：`mp_tx 2 8`/`mp_tx 3 8` 均 `sent=8/8 consumed_ok=8`（q162/q163 HEAD/TAIL 平衡 +36，PDFPTR 0/0）；`M9W10 STAT[cmd]` push=pop（82535–82552），q161 PDFPTR 0/0x808/0x909 平衡，DQMS=0x40000，hd==tl。
  - host：base 5/5、长 ping 30/30、final 5/5 **全 0% loss**；动态 ARP（删 neigh→ping -c3→neigh）3/3 0% loss 且 `20:78:52:c9:7d:3c REACHABLE`；tcpdump 双向 ARP/ICMP（板 ARP reply / ICMP echo reply 上线）。
- 结论：**LAN1 回归 6/6 通过，OTHERHOST 修复无回归；外壳 LAN4=lport1 复验成立；M9-E 多口收尾完成（LAN4/LAN3/LAN2 三口全验）**。收尾：HA off → `off->OK`、板关机、git 干净 `587f1bc0`、线缆在外壳 LAN4。
- 备注：runner 的 `brif` 字符串判据因串口交错在 t1–t5 报 False（伪失败）；日志复核 `BRIF=eth0 eth1 eth2`（去 kernel 行后）确认通过，t2 echo 回显被串口打断但有 `br-lan: port 2/3` 行与三口证据。t1–t6 均无 TX 停摆（与 m9w28c LAN3 2/6 对比，提示 q162 停摆与线位/端口相关，机制待 m9w33 诊断）。

### 6.21 m9w33a/m9w33b：q162 停摆高分辨诊断（2026-12-29 23:50）

- 镜像：`k618m9w33.elf`（md5 `5665d56e64aacae214fdf52a32832c3b`，kernel `984e671d…`，源码 `587f1bc0` + 未提交 m9w33a 诊断改动）+ `k618m9w17b.dtb`（`05c6fde6…`）。线缆在**外壳 LAN3（lport2/eth1）**。
- 8 次冷启：**7 好 / 1 坏（t1）**。好 boot 全 base 5/5、长 ping 40/40 0% loss；t1 base 5/0、long 40/0。
- **t1 停摆时间线**（kernel 时间）：18 s 前正常（10 条早期 TX 15.17–17.51 s）→ 24.70 s 首个 ping 帧（RXVP vp=2）→ 24.744 s 首条 ARP 请求 TX（len=60，consumed=1，未上线）→ 27.05 s q162 PDFIFO 冻结在 `0x0901`（WR=1 RD=9）、DQM HEAD 冻结 110372 → 28.75 s 起 HEAD/TAIL 失配并增长（43 s pend=52、70.6 s pend=132）→ 每次 TX 预等待清空超时（43 s `ser=132`、70.6 s `ser=392`）。BBH_TX2：停摆前 10 PD/820 字节（好 boot 同刻 10/1484）；停摆后 1 PD/0 字节。q161（ka）/BBH_TX1 正常，core0 idle、core2 存活；q162 NE/PR 置位（0x4）但 QM 不 pop。
- 与 m9w28c/m9w29 对比：同为 **q162 DQM pop 冻结 + PDFIFO WR≠RD + BBH_TX2 SRAMBYTE=0**，这次有 250 ms 级轨迹与 `ser`/`BBH_TX2` 精确计数；说明不是 TX ring 消费问题（core2 照常 consumed=1）。m9w33a 修正已验证：schedq 打印 sched_idx=1/2/3（q-160 修复）；`BBH_TX2` 实例计数正确（好 boot 1484 = 10 帧总长）。
- 工具：debugfs 只读命令 `txdiag [lport]`、`txmon <secs> <ms>`（环 128×384 B，不持 tx_lock、不读清寄存器）、`txmonlog <n>`；建议下次停摆时保留现场执行 `txdiag 2` / `mp_tx 2 8`（本次因 runner 收尾命令未执行完，t1 未补拍）。
- 风险/遗留：q162/q163 停摆机制仍未定位（QM/DQM 侧）；LAN1（lport1/q161）在 m9w32 6/6 与 m9w28b 13/13 未复现，仍待统一解释；LAN1(5G)/WAN/10-100M 未验；中断/NAPI 未做。

### 6.22 m9w33b2（read-only）：首个坏 boot（首包即卡 q162）保留现场 + 快照（2026-12-30 00:00–00:05）

- 镜像同上（k618m9w33.elf `5665d56e…` + k618m9w17b.dtb `05c6fde6…`）；线在 LAN3（lport2/eth1）。
- trial 1 即坏 boot：host base 5/0、long 40/0；**13.4–15.1 s 10 条早期 TX 正常（ser=0），26.58 s host 首 ping 抵达 → RXVP vp=2 → 26.60 s 首条 ARP 请求 TX(len=60) consumed=1 → 未上线；29.83 s 起 ser=1/2**。停摆特征与 m9w33b t1 同型（q162 PDFIFO 0x901 WR=1 RD=9、DQM hd 冻结 110372、NE/PR=4、BBH_TX2 少字节）。
- 现场快照（~358 s）：`q162 PDFIFO=0x901 hd=110372 tl=110508 pend=136 ST=0x3ff78 TV=36/2616 DV=34/2496 CFGA=0x00603cc0`；`q161 正常(0x101 hd=tl=5632)`；`BBH_TX2 SRAMPD=11 SRAMBYTE=782`（好 boot 1484）；`tx_att total=1453 ok=1453 ser=2685`；`ka_sent=1406`；`rxvp=50/0`；c0 PC=0x13c/0x388 变化 PROF=0x16000，c2 PC=0x1de WK=3 PROF=0xe000；schedq[2] w0=`01020230`（m9w33b t1 为 `01020210`，位 0x20 置位）；0x2a28/0x2a40..4c/0x2a80 均 0；`qm SW_RST=0 EGRESS_FLUSH=0`。停摆后 txmon 16 样本：q162 全冻结、q161/push/pop 正常增长（lag 34）。
- RX 对照：eth1 link=1 carrier=1（PHY3 1000/full）；RXVP vp=2 共 50 帧均 dev=eth1（eth1 rx 51 包 4770 B）；但 `/proc/net/arp` 空、neigh 空——host 用静态 neigh 不发 ARP，板侧 ARP 请求卡在 q162，故无 ICMP reply TX（只有 60 B ARP 请求与 174 B NS）。
- 缺陷：runner 单行 plan > 512 B 被 tty 截断 → shell 卡 PS2，txmon/txdiag 未执行（本坏 boot 无首包 MON）；脚本已改逐条短命令（主机侧按 uptime 定时）。串口捕获出现 134.8→270.5 s 断档（COM 中继停顿 ~2.3 min）。
- 板子保留在坏 boot 现场运行（HA on、未重启、未写寄存器、未 commit）。日志：`port/owrt-test/logs/board-m9w33b2-t1.log`、`board-m9w33b2-t1-snap.txt`、`/tmp/serial_m9w33b2.log`、`/tmp/m9w33b2_run.out`。

### 6.23 m9w33b2 事故与恢复轮：白名单只读快照 + q162 prefetch 位持续观察（2026-12-30 00:10–00:45）

- 镜像 `k618m9w33.elf`（`5665d56e…`）+ `k618m9w17b.dtb`（`05c6fde6…`）；线在 LAN3（lport2/eth1）。详细时间线与偏移见 board-log §44。
- **事故**：只读 LKM 扫 QM `0x82100400 len 0x400` 命中空洞 `0x82100660` → `synchronous external abort` panic + halt（原坏现场丢失）。恢复后硬规则：寄存器只读一律 AG 白名单逐偏移（QM ≤0x62c；BBH_TX 仅 txdiag/txmon 已验证偏移）。
- **恢复轮 = 坏 boot**：uptime≈35 s host ping 5/5 100% loss；RX 正常（RXVP vp=2 dev=eth1）；TX consumed=1 但 `ser=2`（首 ping 起）。q162 `PDFIFO=0x901(WR1 RD9)`、DQM HEAD=110372（冻结）/TAIL→110428（pend 56）、TV=12/1062 DV=10/828、NE/PR=0x4；q161 正常；c0 PC=0x388 PROF=0x16000；c2 PC=0x1de WK=3 PROF=0xe000；BBH_TX2 静态配置与 BBH_TX1 完全一致（PDBASE/PDSIZE/0x600 段/0xb8），仅 per-instance RNRCFG_2/DMACFG 不同。
- **新观察**：`core0 M0 schedq[1] w0` 在 q161 活跃期间**动态翻转** `0x01010110 ↔ 0x01010130`（prefetch bit5 置/清）；**坏 boot q162 `schedq[2] w0` 10/10 次（host 连续 ping，1 s 间隔）恒 `0x01020230`（bit5 卡在置位）**；`qm+0x00=0x307`、`qm+0x04=0`。→ 与“QM 侧 q162 未完成（prefetch 未回清）”一致，非 runner 时钟门控（PWRSAVE=0xf20 正常、BKPT/CFG_SCH 未实现读 deadbeef）。
- 白名单快照（88 条）与原始串口归档：`port/owrt-test/logs/board-m9w33b2-recovery-snap.txt`、`board-m9w33b2-serial.log`；`/tmp/snap-bad2-raw.txt`、`/tmp/snap-bad2-monitor.txt`。
- 板子保持坏 boot 现场运行（HA on、未写寄存器）；未 commit；等待 txb 试验序列。

### 6.24 m9w33b2 T1：坏现场单次写 RNR core0 `CPU_WAKEUP=6`（`/proc/bcmrw`，仅映射 0x82280000）→ 一次性踢动、未恢复（2026-12-30 01:33–01:38）

- 写前（uptime 4065.6s，host ping 5 = 0/5）：q162 `PDFIFO=0x901`、DQM `HEAD=110372 TAIL=110540 pend=168`、`NE/PR=4`、`TV/DV=44/42`；`schedq[1..3]=0x110/0x30/0x10`；`c0 WK=0 PC=0x388 PROF=0x16000`；`BBH_TX2=0`；`tx_att=16254 ser=32099`。
- 写（t=4213.066）：`pre=0x00000000 → wrote/readback=0x00000006`；`WK=6` 读回保持。
- 写后 2.3s：`c0 WK=6 PC=0x388 PROF=0x16000`（无 THR6）；q162 `PDFIFO=0x109`（两相 +2，仍满）、`HEAD=110380`（+8）、`TAIL=110548`、`TV=44/3894`；**`BBH_TX2 SRAMPD=2 SRAMPKT=2 SRAMBYTE=0`**；host ping 5 = 0/5；`rxvp=103/0→108/0`（RX 正常）。
- 后 35–85s：`PDFIFO=0x109`、`HEAD=110380` 冻结（`TAIL=110572 pend=192 TV=50`）、`BBH_TX2=0`、`schedq[1]` 翻转 `0x110/0x130`、`schedq[2]=0x30`；`tx_att=17029 ser=33649 ka_bad=0`。
- 结论：一次 wake(0,6) 仅带来一次 0 字节 PD 处理与 1 个 token pop，随后再冻结；未恢复 TX。支持“PD 字节数=0（H10-A）”为主因，H10-B 非充分解释。未重试、未做其他写；板子保持坏现场（HA on）；模块 md5 `95ef179b932c343a2f541a164eb1179f`，日志 `board-m9w33b2-t1-*.txt`。

### 6.25 m9w36：`btxrstw` 精确写 TXRSTCMD——好 boot 诱导停摆后清位、静态重写、wake 均不恢复（2026-12-30 04:04–04:08）

- 镜像 `k618m9w36.elf`（406c3ed9…）+ `k618m9w17b.dtb`（05c6fde6…）；驱动新增 debugfs `btxrstw <lport> <value>` / `btx2 <off> <val>` / `btxw`。
- 好 boot 基线：`q162 PDFIFO=0x808(8/8) HEAD=TAIL=110408`；`BBH_TX2 SRAMPD=22 SRAMPKT=22 SRAMBYTE=2698`；`txrstcmd=0`；ping 5/5 0%。
- `btxrst 2 0x7fff` → 读回 `0x00007fff`（不自清）；随后 ping 5/0 100%，`BBH_TX2 SRAMPD=6 SRAMBYTE=0`，q162 `PDFIFO=0x000`。
- `btxrstw 2 0x0` → 读回 `0x00000000` ✓；清位瞬间 `BBH_TX2 SRAMPD=1 SRAMBYTE=174`；`mp_tx 2 4` → `BBH_TX2 SRAMPD=2 SRAMBYTE=0`、`HEAD 110436→110452`、`PDFIFO 0x101→0x901`，之后 ping 5/0。
- 静态重写 `btx2 0x10/0x18/0x20/0x24`（值=读回原值）+ `mp_tx 2 4` → HEAD 冻结 110452、TAIL 110500、pend=48、NE=PR=4、`q161-old ser=171`、`BBH_TX2=0`；`wake 0 6`+`mp_tx` → HEAD 110456 冻结、`PDFIFO 0x008→0x101`、`BBH_TX2 delta=0`；ping 均 5/0。
- 结论：`TXRSTCMD` 清位不能恢复 BBH_TX2（清位后 0 字节 PD + DQM 停滞，同自然坏 boot 形态）；自然坏 boot TXRSTCMD=0，根因不在该位；静态寄存器重写与 wake6 均无效。详见 board-log §48，日志 `board-m9w36-*`。

### 6.26 m9w36 续：诱导停摆态下完整静态重写不恢复；`tx_lock` 自旋锁 vs softirq ARP 路径死锁（RCU stall）（2026-12-30 04:17–04:23）

- 现场（uptime 659 s）：q162 `PDFIFO=0x008(WR=0 RD=8)` HEAD=110456 TAIL=110572 pend=116 NE=PR=4；BBH_TX2=0；`tx_att=2696 ok=2696 ser=4777`。
- 按 CFE `bbh_tx_init` 顺序用 `btx2` 重写 BBH_TX2 全部静态寄存器（0x00/04/08/0c/10/14/18/1c/20/24/28/2c/30/34/38/3c/400/450/500/550/600/604/608/60c/610）：**全部 old==new**，写后状态不变（HEAD 仍 110456 冻结）。`mp_tx 2 4` 调用后卡住。
- 860 s：`rcu: INFO: rcu_sched self-detected stall on CPU`；`kworker` 在 `bcm6858_ka_work_fn → bcm6858_hw_tx_port`（持 `tx_lock`、`__const_udelay`）被 softirq 打断：`arp_solicit → __dev_queue_xmit → br_dev_xmit → bcm6858_net_xmit → queued_spin_lock_slowpath` 同 CPU 等同一 `tx_lock` → 死锁；shell/debugfs `mp_tx` 同时卡死。
- **驱动既有缺陷（m9w12 fix-3 起）**：进程上下文持 `spin_lock(&priv->tx_lock)` 做最长 ~200 ms 的 `udelay` 轮询且未禁 BH，而 softirq 发包路径 `bcm6858_net_xmit` 用同一 `spin_lock` → 停摆时（窗口大）主机 ARP/ICMP 可把板子整体卡死。建议改 `spin_lock_bh` 或改 mutex / 不在锁内轮询。
- 收尾：HA off `off->OK`；驱动改动 commit `11a4d326` 并 push；串口证据 `board-m9w36-t1-recovery.log`。

### 6.27 m9w37 / m9w37b：tx_lock 死锁修复验证 + 坏 boot 只读补拍（2026-12-30 04:25–05:04）

- 详见 `M9-stage3-board-log.md` §49–§50。日志 `port/owrt-test/logs/board-m9w37-run.out`、`board-m9w37-t{1..6}.log`、`board-m9w37-t{2,5}-capture.log`、`board-m9w37b-run.out`、`board-m9w37b-t1-capture.log`、`board-m9w37b-g-run.out`/`board-m9w37b-g-t1-capture.log`。
- **死锁修复（commit `b42e0a67`：`spin_lock_bh` + 锁内轮询 100×5µs + sleepable 锁外 `usleep_range` 重试；`net_xmit` 单次尝试）已验证**：
  - 6 冷启（LAN3）：**4 好 2 坏，0 RCU stall**；坏 boot 现场 hammer（ping×3 + `mp_tx`×2 + `wake 0 6` + wdump）`shell alive=True`；
  - t1 好 boot 复现 m9w36 诱导停摆场景（`btxrst 2 0x7fff`→`btxrstw 2 0x0`→`mp_tx`→多轮 ping/`mp_tx`/`wake 0 6`）**无 stall、不卡死**（m9w36 同场景 860s stall）。
- **坏 boot(read-only) 观察**：
  - 不变量：**q162 PDFIFO_PTR `WR−RD ≡ 8 (mod 16)`**（0x901 → WR=1 RD=9；0x800 → WR=0 RD=8），好 boot `WR==RD`；停摆后 DQM HEAD 冻结 110372、TAIL 持续增长（TV 12→36，pend 40→136）、NE/PR=4、`0x2c04/0x2c08` 递增、`0x1d50=0xee` 恒定（m9w37b 坏 boot 0x1d50=0xf1）；
  - **BBH_TX2 先消费后停取**：坏 boot 首次读 `SRAMPD=11 (820/772 B)`、`SRAMPD=14 (1124 B)` 非零，清读后不再消费（0）；早前 m9w34 记 0 属读清/时机差异；
  - XLMAC port2 寄存器（CTRL=0x5003 MODE=0x20 TX_CTRL=0xc810 RX_CTRL=0x2400 RX_MAX=0x5f2 PAUSE=0xffe1c000 TX_SA=207852c97d3d）好/坏一致；`XLIF_TX_IF[2]@0x82d2b440` **好/坏均 0**（boot pre 与坏态 wdump 均 0）；`BTX2[0x740..0x75c]` 好/坏相同（`0 0 deadbeef deadbeef 0 0x7001 0`；坏态 `0x75c=0x107c16`）。
  - `q161-old`：坏 boot `tx_att` ok 正常但 `ser` 增（t2 117→t5 115→496；m9w37b 坏 boot `fail=4 ser=9`）；`q161` 主通路 `PDFIFO/HEAD==TAIL/NE=0` 正常。
- **剩余/风险**：① Type B 根因仍未定（BBH_TX2 停取 PD 发生在 DQM→PDFIFO 环节，WR−RD=8 待解）；② 坏 boot 概率仍 ~1/3，坏 boot 需整机复位（无 host 块复位路径）；③ 坏 boot 兜底策略未自动实现。
