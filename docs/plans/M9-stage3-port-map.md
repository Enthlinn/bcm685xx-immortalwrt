# M9 Stage 3 移植清单：从 M8 驱动到 crysister 6.18（LAN1 TX→RX→netdev）

> **进展注记（2026-12-29 22:35，m9w31a 文档收敛）**：本文为 Stage3（LAN1）设计清单。LAN1/2/3（lport1/2/3；外壳 LAN4/3/2）多口已由 m9w26–m9w30 完成实现与物理验证，最终状态见 `M9-WRAPUP.md` §0.1 与 `m9-multiport-recon.md` §5.5；文中 `lport_ports=0x2`/“首版仅 LAN1”为当时最小子集设计口径（实现默认 `lan_ports=0xe`）。flow 口径更正：LAN1 flow=289，295 属 port4（见 WRAPUP §0.1）。

BGW320-505 / BCM96858 / BCM6858 / ImmortalWrt 6.18.69（`work/m9-build/owrt-crysister/`）
调研日期 2026-12-28；**只读调研**，不包含本清单外的源码改动。
行号基准：M8 = `port/xrdp/xrdp_m3_probe_main.c` / `xrdp_m3_netdev.c` / `port/rdpa-core` 源码；M9 = m9r 快照的 `bcm6858_xrdp_main.c`（2581 行）；日志 = `port/owrt-test/logs/`。

---

## 0. 结论速览（先看这张表）

| # | 项 | 结论 | 对 crysister 的处理 |
|---|----|------|---------------------|
| 1 | q257 / q268 与 `qm_rnr_group_cfg` | q257 = `QM_QUEUE_CPU_TX_EGRESS` → **QM group 4**（core2=image2，bb=2，task=0，pd_fifo=0x2480，upd_fifo=0x23c0）；q258=CPU_TX_INGRESS→group 5；q256=CPU_RX→group 3；q267/268=CPU_RX_COPY_EXCLUSIVE/NORMAL→group 8。CFE 只配了 g0/g3/g8，**g4/g5 为 0**（仅默认 upd_base=0x10000）。m9r 的 q257 被 QM 接收但无消费/无中断/不出包，**直接原因就是 g4 未配**；但配完 g4 仍不能出包，因为 stock 流水线还要 core0 的 DS_TM（见 #4）。 | **照抄** M8 group4/5 的 16 个字段写（寄存器直接 writel，无需 rdpa-core）；值见 §1.2 |
| 2 | CPU_TX_EGRESS 发包 | `drv_qm_cpu_tx(desc, 257)` → QM 间接 PD 门铃 `QM+0x600`（`0x82100600`）= `257 \| (1<<16)`，`QM+0x610..0x61c` 写 4 个 desc 字；帧数据放 FPM buffer（`drv_fpm_alloc_buffer` + `drv_fpm_copy_from_host_buffer`，bn 低 18 位填 word3）。**LAN1 = lport 1 = BBH_TX 实例 1 = `0x82d04000`（不是 0x82d00000；`bbh_tx[1]`）**，DS bbh_queue=1，`bb_destination=BB_ID_TX_XLMAC0_1_2P5G=34`。BBROUTE 保持 0（M8 出包时 BBROUTE.EN=0）；PDBASE/PDSIZE/DFIFO/RNRCFG 用 CFE 恢复值即可；**LBH_TX 实例1 的 DDRTMBASEL 仍是 0x0f000000，必须迁到 0x38000000**（m9o 只迁了实例0）。 | 照抄 desc/门铃；**改**：BBH_TX 实例1 DDRTM 迁移、DS 队列/调度器/BBH queue 表、TX flow valid 位、clkgate（可选） |
| 3 | LPORT/XLMAC/MAC/link | M8 通过外部 `bcm_lport_phys.ko` API（`xrdp_m3_lport_bringup` main:5213-5375）完成：LPORT mux/MDIO/MAC addr（TX_MAC_SA 0x28 / RX_MAC_SA 0x38）/MTU 1522/EEE off/MAC enable，再 PHY EGPHY addr2 AN + `link_cfg`。`lport_ports` 是 4 位掩码（bit0..3 = lport 0..3）：`0x2` 只开 LAN1(port1)，`0xe` = LAN1+LAN2+LAN3。仅用 LAN1 时最小只初始化 lport 1 + MDIO/PHY addr2 + XLMAC1。 | **不能照抄**（M8 依赖已编译 bcm_lport_phys.ko，crysister 树没有）；按 `docs/plans/M9-stage3-lport-mac-design.md §1.5` 直接写寄存器（最小序列摘要见 §3） |
| 4 | RX 与 RNR 固件 | **两条路**：A) stock fw：M8 自己加载 stock runner `runner_fw_0..4.c`（`data_path_init.c:1184` `drv_rnr_load_microcode`）+ DS/XLMAC 表 + host 环；M9 当前 core0 已被 hb 微码覆盖（stock image0=DS_TM 没了）、core1/2 仍是 CFE stock image1/2（EN=1）。要复用得**恢复 image0 到 core0 并补 DS TM 表**。B) 自研微码：当前 hb fw 只有 137 word，需自行实现 BBH_RX→host 环/描述符（或至少实现 DS_TM 调度→BBH_TX 的 TX 消费端）。**建议 Stage3 先走 A 的“TX 最小子集”**：从 `runner_fw_0.c` 恢复 image0 到 core0（或直接给 core0 加载 stock image0），把 q257 消费→DS TM→BBH_TX 打通；RX 环（q268→ring0）同样用 stock image1 + `rdd_ring_init` 等价写。自研微码只保留做调试/兜底。 | **需改**：M9 无 rdpa-core，需自写等价寄存器/表初始化；可以复用 M8 的 `runner_fw_*.c` 数组与 M8 probe 里的寄存器序列 |
| 5 | netdev 接入 | M8 `xrdp_m3_netdev.c`（754 行）依赖 rdpa-core 的 `rdp_cpu_ring_*`/`rdd_ring_init`/`rdd_cpu_rx`、`bcm6858_rnr` 等；其 netdev 骨架（ndo_start_xmit→`xrdp_m3_tx_frame_port(lport,…)`、NAPI/`napi_ring`、MAC 来源可变）可复用，但不是“直接复制文件就能编译”。crysister 需在 `bcm6858_xrdp_main.c` 加 `register_netdev`、TX 直接走 §2 的 QM doorbell/FPM、RX 轮询/NAPI；dt irq 已 `GIC_SPI 128`（virq 15，已验证）；MAC 地址用 `kerSysGetMacAddress` 或 DTS/module param。 | **部分复用**：netdev 框架按 M8 改；TX 用 §2 直接实现；RX 等 #4 打通后再接 |
| 6 | TX-only 可观测性 | M8 用宿主机 Windows if20（Realtek PCIe GbE，MAC `00-E0-1A-5C-24-A6`，`192.168.1.100`）上的 PowerShell `pktmon` 脚本 `port/owrt-test/p134_arp.ps1`（由 `p172_run.py:115-130` 启动）抓包：p172 抓到 board MAC `20-78-52-C9-7D-3C` 的 ARP reply / ICMP reply（`p172-cap-report.txt` P134_SUMMARY）。**TX-only 时**：让板子主动发 ARP request（`ping 192.168.1.100` 触发 ARP 或 netdev 发 gratuitous ARP / 驱动 `tx_test` 发广播），宿主 pktmon 按 `ARP` 或 MAC 过滤即可看到板子源 MAC 的帧；不需要板子 RX。同时板侧看 `bbh_tx[1] ddrpd/ddrpkt`（M8 p172:666 `ddrpd=10 ddrpkt=10`）。 | 直接照用 pktmon 方案；`arp -a` 仅在 host 侧已学到时可见，pktmon 才是权威 |
| 7 | DTS 内存预留 | boot 日志（`board-m9d.log:537-542`）显示 CFE 启动时已把 `dt_reserved_fpm_pool` 改到 `0x38000000..0x3fffffff`（128 MiB，map non-reusable），另有 `dt_reserved_rnr_tbls 0x37800000`、dhd0-2 `0x34e00000..0x377fffff`、`dt_reserved_cfe_rdp 0x01000000..0x03ffffff`。因此 **0x38000000 处 32 MiB 已天然不在 Linux 可用 RAM 内，无需新增 reserved-memory 节点**；`Memory: 764572K/1048576K available`。**0x0f000000 不在任何保留区**（cfe_rdp 只到 0x04000000），属于 Linux 正常内存：m9o 已把 QM/DQM/BBH_TX0/RNR CFG_DDR_CFG 迁到 0x38000000，剩余风险是 BBH_TX 实例1..7（尤其实例1）和 BBH_RX 等的 DDR 基址仍为 0x0f000000。 | 无需改 DTS；**必须**补齐所有指向 0x0f000000 的寄存器迁移（至少 BBH_TX 1..7 DDRTMBASEL/H） |

**一句话最短路径（给 s3-impl）**：先把 **BBH_TX 实例1 DDRTM→0x38000000 + QM group4 + TX flow/DS/BBH queue 表** 配上，**同时把 stock image0（`runner_fw_0.c`）恢复到 RNR core0 并配 DS TM 上下文/表**；然后发 q257 包看 `bbh_tx[1]` 计数；MAC/LPORT 同步按 §3 做，最后接 TX-only 抓包。

---

## 1. q257 / q268 与 `qm_rnr_group_cfg`

### 1.1 队列号、group 号、核心映射

- QM 队列号常量（`port/rdpa-core/rdd/rdd_defs.h` / `rdp_drv_qm.h`）：
  - `QM_QUEUE_CPU_RX = 256` → **group 3**（core1 = `image_1_runner_image`，bb=1，task=2，`IMAGE_1_PD_FIFO_TABLE_ADDRESS=0xc00`，`IMAGE_1_UPDATE_FIFO_TABLE_ADDRESS=0xb80`）
  - `QM_QUEUE_CPU_TX_EGRESS = 257` → **group 4**（core2 = `image_2_runner_image`，bb=2，task=0 = `CPU_TX_UPDATE_FIFO_EGRESS`）
  - `QM_QUEUE_CPU_TX_INGRESS = 258` → **group 5**（core2，bb=2，task=1 = `CPU_TX_UPDATE_FIFO_INGRESS`）
  - `QM_QUEUE_CPU_RX_COPY_EXCLUSIVE = 267`、`QM_QUEUE_CPU_RX_COPY_NORMAL = 268` → **group 8**（core1，bb=1，task=14 = `CPU_RX_COPY`）——**q268 不是“RX ring 队列”，是 RX copy 队列**；M8 主 RX 是 q256（group3），q268 用于 copy 路径。M9 任务里说的“q268（RX ring）”按此更正。
- CFE 启动后实读（`board-m9o.log:878` / `board-m9r.log:879`）：
  `g0=0x00010100/0x00ff00a0/0x00002a40 g3=0x00010201/0x01000100 g4[q257]=0x00000000/0x00000000/0x00000000/0x00010000 g5[q258]=0x00000000/0x00000000/0x00000000/0x00010000`
  → g0/g3 是 CFE 配的；**g4/g5 的 rnr/qcfg/pdfifo 全 0，upd=0x10000 只是默认值**（`0x10000` 解码为 base=0、size=0，无意义）。
- CFE restore 表（`vendor/broadcom-sdk/rdp/projects/XRDP_CFE/drivers/rdp_subsystem/BCM6858/data_path_init_basic_data.h:2978-2989`）里只有 group0 (0x82100300)、group3 (0x82100330)、group8 (0x82100380)，**没有 group4/5/6/7**。
  - CFE g0 raw：`0x300=0x00010100`（rnr bb=0,task=1,en=1），`0x304=0x00ff00a0`（start=160,end=255），`0x308=0`（pdfifo=0!），`0x30c=0x00002a40`（upd base=0x548，即 core0 偏移 0x2a40）。
  - CFE g3 raw：`0x330=0x00010201`（bb=1,task=2,en=1），`0x334=0x01000100`（start=end=256），`0x338=0x00000c00`（pdfifo base 0x180），`0x33c=0x00000b80`（upd base 0x170）。
  - CFE g8 raw：`0x380=0x00010e01`（bb=1,task=14,en=1），`0x384=0x010c010b`（start=267,end=268），`0x388=0x00000a00`，`0x38c=0x00000bc0`。

### 1.2 group 寄存器布局与写入序列（C 片段）

- 寄存器地址：QM 块基址 `0x82100000`（crysister DTS `xrdp` 窗口起点），每个 group `base = 0x300 + g * 0x10`；每组 4 个 32-bit 寄存器（`XRDP_AG.h:14945-14960`，`port/xrdp/gen-src/rdp_subsystem/XRDP_AG.h`）：
  - `+0x00 RUNNER_GRP_RNR_CONFIG`：`RNR_BB_ID[5:0]`（shift0）、`RNR_TASK[11:8]`（shift8）、`RNR_ENABLE` bit16
  - `+0x04 RUNNER_GRP_QUEUE_CONFIG`：`START_QUEUE[8:0]`、`END_QUEUE[24:16]`
  - `+0x08 RUNNER_GRP_PDFIFO_CONFIG`：`BASE_ADDR[13:3]`（写入前右移 3，实际值=偏移>>3）、`SIZE[17:16]`（0 = 2 entries）
  - `+0x0c RUNNER_GRP_UPDATE_FIFO_CONFIG`：`BASE_ADDR[13:3]`、`SIZE[18:16]`（0 = 8 entries）
- AG setter（正常路径）`ag_drv_qm_rnr_group_cfg_set` 在 `port/rdpa-core/rdp_subsystem/xrdp_drv_qm_ag.c:241-286`：先 `RU_FIELD_SET` 4 个变量，再 `RU_REG_RAM_WRITE(0, rnr_idx, QM, RUNNER_GRP_QUEUE_CONFIG/PDFIFO_CONFIG/UPDATE_FIFO_CONFIG/RNR_CONFIG, ...)`；参数校验：`rnr_idx<16`、start/end<512、pd_base<2048（11 bit）、pd_size<4、upd_base<2048、upd_size<8、bb_id<64、task<16、en<2`。
- Linux `data_path_init.c` 的 group4/5 字段来源（`port/rdpa-core/rdp_subsystem/data_path_init.c:2166-2188`）：
  ```c
  /* cpu - group 4 (cpu_tx egress fifo task) */
  rnr_group_cfg.start_queue = QM_QUEUE_CPU_TX_EGRESS;       /* 257 */
  rnr_group_cfg.end_queue   = QM_QUEUE_CPU_TX_EGRESS;
  rnr_group_cfg.pd_fifo_base  = IMAGE_2_CPU_TX_EGRESS_PD_FIFO_TABLE_ADDRESS >> 3;     /* 0x2480>>3 = 0x490 */
  rnr_group_cfg.rnr_task      = IMAGE_2_CPU_IF_2_CPU_TX_UPDATE_FIFO_EGRESS_THREAD_NUMBER; /* 0 */
  rnr_group_cfg.upd_fifo_base = IMAGE_2_CPU_TX_EGRESS_UPDATE_FIFO_TABLE_ADDRESS >> 3; /* 0x23c0>>3 = 0x478 */
  rnr_group_cfg.pd_fifo_size  = qm_pd_fifo_size_2;   /* 0 */
  rnr_group_cfg.upd_fifo_size = qm_update_fifo_size_8; /* 0 */
  rnr_group_cfg.rnr_bb_id     = get_runner_idx(cpu_tx_runner_image); /* 2 */
  rnr_group_cfg.rnr_enable    = 1;
  ag_drv_qm_rnr_group_cfg_set(qm_rnr_group_4, &rnr_group_cfg);
  /* group 5: queue 258, pd 0x24c0>>3=0x498, upd 0x2400>>3=0x480, task 1, bb 2, en 1 */
  ```
- M8 实际写入并回读（`port/owrt-test/logs/p172-insmod-console.txt:867-868`）：
  ```
  E6 QM rnr_grp4 raw@340 rnr=00010002 qcfg=01010101 pdfifo=00002480 upd=000023c0 | ag rc=0
      start=257 end=257 pd_base=0x490 pd_sz=0(2 ent) upd_base=0x478 upd_sz=0(8 ent) bb=2 task=0 en=1
  E6 QM rnr_grp5 raw@350 rnr=00010102 qcfg=01020102 pdfifo=000024c0 upd=00002400 | ag rc=0
      start=258 end=258 pd_base=0x498 pd_sz=0(2 ent) upd_base=0x480 upd_sz=0(8 ent) bb=2 task=1 en=1
  ```
- **crysister 直接写**（不依赖 rdpa-core，寄存器基址 `qm = 0x82100000`）：
  ```c
  /* group4: queue 257 -> RNR core2 (bb=2) task0, pd_fifo core2+0x2480, upd_fifo core2+0x23c0 */
  writel(0x00010002u, qm + 0x340); /* RNR_CONFIG: bb=2, task=0, en=1 */
  writel(0x01010101u, qm + 0x344); /* QUEUE_CONFIG: start=257, end=257 */
  writel(0x00002480u, qm + 0x348); /* PDFIFO: 0x2480>>3<<3, size=0 */
  writel(0x000023c0u, qm + 0x34c); /* UPDATE_FIFO: 0x23c0>>3<<3, size=0 */
  /* group5: queue 258 -> core2 task1 */
  writel(0x00010102u, qm + 0x350);
  writel(0x01020102u, qm + 0x354);
  writel(0x000024c0u, qm + 0x358);
  writel(0x00002400u, qm + 0x35c);
  ```
  写前可读回 g0/g3 对照；写入顺序按 QUEUE→PDFIFO→UPDATE→RNR（与 AG setter 一致），每字后 `wmb()`。
- **为什么 m9r 的 q257 无中断/不出包**：① g4 未配 → QM 把 PD 放入 q257（TXTOTAL/DQMV/DQM PUSHED/TOK_USED 增长，`board-m9o.log:905-907` 实测），但没有 runner 线程处理；② 即使配了 g4，**stock CPU_TX 流水线是 core2(image2) t0/t3 → dispatcher → core0(image0) DS_TM → BBH_TX**，而 m9r 把自研 hb 微码载入 core0 覆盖了 stock image0（`board-m9r.log:726` 的 PC 0xf32 是 CFE stock image0，之后 h 微码上传时 `EN=0→载 INST→写 CNTXT r16→EN=1`，见 `M9-stage2-board-log.md §7/§9`、`M9-stage2-board-log.md:347-349`）。所以 **配 g4 是必要不充分**；要真正出包必须同时处理 core0 DS_TM（恢复 stock image0 或自写微码实现 DS_TM）。
- `rdd_set_queue_enable(qm_q,1)`（`port/rdpa-core/rdd/rdd_scheduling.c:215-229`）：把 `RDD_QUEUE_THRESHOLD_VECTOR`（core2 表，`0x82242340` = core2 + 0x2340）中 bit `(qm_q>>5)` 字的 bit `(qm_q&0x1f)` 置 1；M8 对 q257 也依赖它（`tx_port_setup_one` main:2074-2140）。q257 对应 word 5（`0x82242340+5*4=0x82242354`）bit 1。M9 需确认该表是否已初始化（stock DS 表/阈值向量）。

### 1.3 CFE g0 与 M8 g4 的推导核对

- `drv_qm_get_ds_start()`/`drv_qm_get_ds_end()` 在 6858 上为 **160..255**（96 个 DS 队列；CFE g0 `qcfg=0x00ff00a0` start=0xa0=160、end=0xff=255；M8 p175 日志 `ds_start=160`，`tx: ready port=1 qm_q=161`）。注意 M9 `M9-stage2c-research-notes.md` 里旧说法“ds_start=128”是错的，以 160 为准。
- 因此 LAN1 的 DS 队列 `qm_q = 160 + lport = 161`（M8 `tx: ready port=1 vport=2 qm_q=161 bbh_channel=1`，`p175-insmod-console.txt:276`）。M9 g0 的 CFE 值已经覆盖 160..255，**不用重写 g0**（除非恢复 stock image0 需要重写 PDFIFO/UPDATE 表地址，见 §4）。

---

## 2. CPU_TX_EGRESS 发包与 BBH_TX 配套

### 2.1 M8 发包函数（照抄目标）

M8 `xrdp_m3_tx_frame_port`（`port/xrdp/xrdp_m3_probe_main.c:2019-2067`）：

```c
if (port < 0 || port >= XRD_LPORT_PORT_NUM || !txp[port].ready) return -ENODEV;
if (len < 60 || len > 1522) return -EINVAL;
rc = drv_fpm_alloc_buffer(len, &fpm_bn);                       /* FPM 分配 token */
drv_fpm_copy_from_host_buffer((void *)frame, fpm_bn & 0xffff, len, 0); /* 帧拷入 FPM buffer（DDR=0x38000000+bn*512） */
memset(&desc, 0, sizeof(desc));
desc.first_level_q = txp[port].qm_q;        /* 161 for LAN1 */
desc.packet_length = len;                   /* 60..1522 */
desc.buffer_number_0_or_abs_0 = fpm_bn & 0x3ffff;
desc.payload_offset_or_abs_1 = 0;
desc.bn1_or_abs2_or_1588 = 0;
desc.lan = 1;
desc.wan_flow_source_port = (u8)(port + 1); /* LAN1 -> 2 */
desc.do_not_recycle = 0;
desc.color = 0;
desc.abs = 0;
desc.valid = 1;
rc = drv_qm_cpu_tx((uint32_t *)&desc, QM_QUEUE_CPU_TX_EGRESS, 0, 0); /* 257 */
if (rc) { drv_fpm_free_buffer(len, fpm_bn); ... }
```

- `drv_qm_cpu_tx`（`port/rdpa-core/rdp_subsystem/rdp_drv_qm.h:240-298`）：
  - BCM6858 下 `local_qm_interface = 0`；检测计数器阈值（`QM_PD_CPU_INTERFACE_LOW/SPECIFIC/HIGH_THRESHOLD`）后执行：
  ```c
  ag_drv_qm_cpu_pd_indirect_wr_data_set(0, desc[0], desc[1], desc[2], desc[3]); /* QM+0x610..0x61c */
  ag_drv_qm_cpu_indr_port_cpu_pd_indirect_ctrl_set(0, qm_queue_num, qm_cpu_indr_cmd_write, 0, 0); /* QM+0x600 */
  ```
  - 寄存器：`QM_CPU_PD_INDIRECT_WR_DATA_0..3` = `QM+0x610..0x61c`；`QM_CPU_INDR_PORT_CPU_PD_INDIRECT_CTRL` = `QM+0x600`，M9 已实测写 `0x01010101`（queue_num=257, CMD=1, DONE bit24 读回 1，ERROR bit25=0）可行（`board-m9o.log:905-907`；`M9-stage2-board-log.md §10`）。
- 描述符 16B 字段布局（小端内存字，`port/rdpa-core/rdd/rdd_data_structures_auto.h:10612-10690`）：
  - word0：`valid` bit31、`first_level_q` bits[30:22]
  - word1：`packet_length` bits[13:0]
  - word2：`drop` bit31、`flag_1588` bit30、`color` bit29、`do_not_recycle` bit28、`lan` bit26、`wan_flow_source_port` bits[25:18]、`bn1_or_abs2_or_1588` bits[17:0]
  - word3：`agg_pd` bit31、`target_mem_0` bit30、`abs` bit29、`payload_offset_or_abs_1` bits[28:18]、`buffer_number_0_or_abs_0` bits[17:0]
  - 对应 M9 m9o 实测：`W0=0xa8000000`（valid=1, q=160）、`W1=0x0000003c`（len 60）、`W2=0x04040000`（lan=1, source_port=1）、`W3=0x00000d5c`（bn=0xd5c）。

### 2.2 FPM buffer（帧数据放哪里）

- M8 用 FPM（`drv_fpm_alloc_buffer(len,&bn)` → `drv_fpm_copy_from_host_buffer(frame, bn & 0xffff, len, 0)`）：物理地址 = `FPM_BASE(0x38000000) + bn * 0x200`（512B/token）；m9o 实测 `POOL4=0x80d5c100 valid=1 ddr_pool=0 idx=0xd5c size=0x100 → bn=0xd5c → 0x381ab800`（`M9-stage2-board-log.md §10`）。
- M9 已把 `QM.FPM_BASE_ADDR`（`QM+0x30`）从 `0x000f0000`（表示 0x0f000000，>>4? 编码以实测为准）写到 `0x00380000`，`DQM.BUF_BASE`（`DQM+0x10`）和 `RNR CFG_DDR_CFG`（每核 `+0x40` 低 20 位）也指向 `0x38000000`（`bcm6858_xrdp_main.c:1527-1589`，`board-m9o.log:884-888`）。
- crysister 若暂不接 `drv_fpm_alloc_buffer`，可先直接用一个已知空闲 bn（如 m9o 的 0xd5c）验证；正式实现需用 FPM POOL4 alloc/free 寄存器（`FPM + POOL4_ALLOC_OFF`；M9 代码 `bcm6858_xrdp_main.c:1595-1600` 有读法；`raw>>12 & 0x1ffff` = idx，`bn = ((raw>>29&1)<<16) | idx`）。

### 2.3 BBH_TX 配套与实例映射（关键纠偏）

- **端口号映射**（`rdp_platform.c:36-43`、`rdd_scheduling.c:42-115`、`XRDP_BBH_TX_AG.c:6421-6430`）：
  - `xp->bbh_tx` 基址表 `BBH_TX_ADDRS = {0x82d00000,0x82d04000,0x82d08000,0x82d0c000,0x82d10000,0x82d14000,0x82d18000,0x82d1c000,0x80170000}`；实例号 = `bbh_id`（`rdp_platform.h:140-154`）：`0=XLMAC1_0_RGMII`、`1=XLMAC0_1_2P5G`、`2=XLMAC0_2_1G`、`3=XLMAC0_3_1G`、`4=XLMAC0_0_10G`、`5..7=XLMAC1_1..3_RGMII`、`8=PON`（0x80170000 不在 M9 的 xrdp 映射窗口内，别碰）。
  - **LAN1 = lport 1 = `bbh_id 1` = BBH_TX 实例 1 @ `0x82d04000`**（不是 `0x82d00000`，后者是 `0=XLMAC1_0_RGMII`）。M8 实测 `tx_port=1` → `bbh_tx[1] ddrpd/ddrpkt`（`p172-insmod-console.txt:666`）；`tx_port=2` → `bbh_tx[2]`（`M8-stageB-netdev-results.md:21` p176）；`tx_port=3` → `bbh_tx[3]`（p177）。
  - DS BBH queue 表项（core0 `RDD_DS_TM_BBH_QUEUE_TABLE_ADDRESS` 偏移 `0x2c00`，8 项×4B；`rdd_bbh_queue_init` `rdd_scheduling.c:73-110`）：`entry[0]=BB_ID_TX_XLMAC1_0_RGMII(40)`、`entry[1]=BB_ID_TX_XLMAC0_1_2P5G(34)`、`entry[2]=XLMAC0_2_1G(36)`、`entry[3]=XLMAC0_3_1G(38)`、`entry[4]=XLMAC0_0_10G(32)`、`entry[5..7]=XLMAC1_1..3_RGMII(42,44,52)`。即 `bbh_queue_index = bbh_id`，LAN1 用 queue 1 → `bb_destination=34`。
  - `BB_ID` 枚举值见 `port/rdpa-core/rdd/rdd_data_structures_auto.h:8910-8931`。
- **CFE 恢复的 BBH_TX 实例1 值**（`data_path_init_basic_data.h:8462-8492`）：`+0x04=0x17301614`、`+0x0c DDRCFG=0x20200001`、`+0x10 RNRCFG_1=0x545`、`+0x18 RNRCFG_2=0x503a9`、`+0x2c DDRTMBASEL=0x0f000000`、`+0x34 DDRTMBASEH=0`、`+0x3c DFIFOCTRL=0x12047c5e`、`+0x48/0x4c Q2RNR=0`、`+0x400 PDBASE=0x90000`（base0=0,base1=9）、`+0x450 PDSIZE=0x80008`（size0=size1=8）、`+0x550 PD_BYTE_TH=0`、`+0x600 PD_BYTE_TH_EN=0`、`+0x604 PDEMPTY=1`、`+0x608 TXTHRESH=0x00490100`、`+0x60c EEE=1`。
  - RNRCFG 解码（`XRDP_AG.h:12859-12876`）：`RNRCFG_1`: `TCONTADDR[15:0]`、`SKBADDR[31:16]`；`RNRCFG_2`: `PTRADDR[15:0]`、`TASK[19:16]`。CFE `0x503a9` → task=5（`IMAGE_0_DS_TM_LAN0_THREAD_NUMBER=4`+1 ✓），ptr=0x3a9（`(0x1d40+8)>>3` 与 `IMAGE_0_DS_TM_BBH_TX_EGRESS_COUNTER_TABLE_ADDRESS=0x1d40` 一致 ✓）。CFE `0x545` 解码 tcont=0x545 → 0x2a28，而 Linux 头文件 `rdd_runner_defs_auto.h:122` 是 `0x2aa8>>3=0x555`；差 1 个表偏移，说明 CFE image 的表布局与 Linux 生成头略有差异——**恢复 stock image0 时应按 Linux 表布局一起写 core0 的 BBH_TX_QUEUE_ID 表/计数器表并设置 RNRCFG**，或保持 CFE 的 RNRCFG 但同步表地址（详见 §4）。
- **BBROUTE（实例偏移 `+0x44`，`XRDP_AG.h:17745-17746`，字段 ROUTE[9:0]、DEST[15:10]、EN bit16）**：全 rdpa-core 驱动无任何调用者设置它（grep 仅 AG/CLI），CFE 恢复值=0，M8 出包时 BBROUTE.EN=0。**m9n 实读 BBROUTE.EN=0 不是 TX blocker，保持 0 即可。**
- **必须做的最小 BBH_TX 动作（LAN1）**：
  1. 迁移 DDRTM：向 `0x82d04000 + 0x2c` 写 `0x38000000`、`+0x34` 写 `0`（m9o 只迁了 `priv->bbh_tx` 即实例0，实例1..7 还是 0x0f000000；最好 8 个实例循环写）。
  2. 核对 PDBASE/PDSIZE/DFIFO/RNFCFG 与 CFE 一致（每实例 `+0x00..0x60`、`+0x400/0x450`）——CFE 已配好，可直接读回确认，无需重写。
  3. 可选：M8 把 `BBH_TX+0xb8 CLK_GATE_CNTRL` 从 `0xf200f01` 改为 `0xf20c801`（`p172-insmod-console.txt:243-250` 对实例0..7 全部写；`bcm6858_xrdp_main.c:898` 有只读解码）；M8 日志证明写后工作。若 BBH_TX 计数器不动可补写（`0x82d000b8+0x4000*i` = `0xf20c801`）。
- **DS TM 表（主机直接写 core0 SRAM）**（若走 stock image0 路线）：
  - 表基址 = core0 SRAM `0x82200000` + `rdd_data_structures_auto.c` 数组偏移（core0）：
    - `RDD_DS_TM_SCHEDULING_QUEUE_TABLE_ADDRESS` = `0x1800`（160 项 × 8B）
    - `RDD_BASIC_SCHEDULER_TABLE_DS` = `0x1e00`（32 项 × 16B）
    - `RDD_DS_TM_BBH_QUEUE_TABLE` = `0x2c00`（8 项 × 4B）
    - `RDD_TX_FLOW_TABLE`（core2 `0x82240000`+`0x1e00`? 以 `rdd_data_structures_auto.c` 为准；M8 实测 flow 索引 `0x100 | (port+1)` = 0x102，位于 core2 `0x82241e00+0x102`）
    - `RDD_QUEUE_THRESHOLD_VECTOR`（core2 `0x82240000+0x2340`）
    - core2 表：`CPU_TX_EGRESS_PD_FIFO=0x2480`、`UPDATE_FIFO=0x23c0`、`CPU_TX_INGRESS_PD_FIFO=0x24c0`、`UPDATE=0x2400`、`DISPATCHER_CREDIT=0x21f0`（`M9-stage2c-research-notes.md` / `tx-qm-group4.md` §2）。
  - 结构位域（`rdd_data_structures_auto.h`）：
    - `RDD_SCHEDULING_QUEUE_DESCRIPTOR_DTS`（8B，`:690-762`）：`byte1 = block_type(bit7)|enable(bit6)|bbh_queue_index[5:0]`；`byte2 = rate_limit_enable(bit7)|scheduler_index[6:0]`；`byte3 = queue_bit_mask`；`byte4 = rate_limiter_index`；`byte5 = quantum_number`；`bytes6-7 = deficit_counter`。→ q161（table index 1）：`enable=1, bbh_queue_index=1, rate_limit_enable=0, scheduler_index=0, queue_bit_mask=1, quantum_number=255`（对应 M8 `tx: ready ... sched=1 quantum=255` 语义；实际 M8 `rdd_basic_scheduler_queue_cfg` 里 `quantum=255`、`queue_scheduler_index=0`）。
    - `RDD_BASIC_SCHEDULER_DESCRIPTOR_DTS`（16B，`:890-1003`）：对应的 M8 `scfg.dwrr_offset=0, bbh_queue_index=1` 写入；`RDD_BASIC_SCHEDULER_FULL_BUDGET_VECTOR=0xff`（`rdd_basic_scheduler.h:38`）；`is_positive_budget` 在 `byte1 bit1`。`rdd_basic_scheduler_cfg` 实现见 `port/rdpa-core/rdd/rdd_basic_scheduler.c:48-98`（写 budget vector、dwrr_offset、is_positive_budget、bbh_queue_index，并调 `rdd_ag_ds_tm_bbh_queue_descriptor_set(bbh_queue_index,{scheduler_index=basic_idx, scheduler_type=RDD_SCHED_TYPE_BASIC=0})`（`rdd_defs.h:276`）。
    - `RDD_BBH_QUEUE_DESCRIPTOR_DTS`（4B，`:1901-1957`）：`byte0=priority|mirroring_en<<1`；`byte1=scheduler_type(bit0)|scheduler_index[7:1]`；`byte2=bb_destination`；`byte3=ingress_counter`。→ entry1：`byte1=0`（type=basic, scheduler_index=0），`byte2=34`。
    - 上述细节与 M8 的 `rdd_basic_scheduler_cfg/queue_cfg` 调用对应 `tx-path-audit.md`（`port/xrdp/analysis/tx-path-audit.md`）：`rdd_tx_flow_enable(port+1, rdpa_dir_ds, 1)`、`rdd_basic_scheduler_cfg(ds, port, {dwrr=0,bbh_queue_index=port})`、`rdd_basic_scheduler_queue_cfg(ds, port, {qm_queue_index=161, queue_scheduler_index=0, quantum=255})`、`rdd_set_queue_enable(161,1)`。
  - **注意**：这些表由 stock core0 image0（DS_TM fw）读取；如果 core0 仍是 hb 微码，写表也不会被消费。所以表要等 stock image0 恢复后再写/校验。

---

## 3. LPORT / XLMAC / MAC / link_cfg

### 3.1 M8 做法（函数与行号）

- `xrdp_m3_lport_bringup()` `port/xrdp/xrdp_m3_probe_main.c:5213-5375`：`lport_ports` 掩码遍历（`0x2` 只 LAN1/port1；`0xe` = port1+2+3）；顺序：`mac_drivers_set()` → 每端口 `mac_dev_add(XRD_MAC_TYPE_LPORT, port, XRD_LPORT_MUX_GPHY)` → `mac_driver_init(XRD_MAC_TYPE_LPORT)`（内部 `lport_init_driver`：MDIO/MSBUS/SERDES/XLMAC/QEGPHY/RGMII/LED）→ 每端口 `mac_dev_init` → `xrdp_m3_xlmac_rx_max_size_read(i)`（读 `port*0x400+0x40` bits[13:0]）→ `mac_dev_eee_set(dev,0)` → `mac_dev_mtu_set(1522)` → `mac_dev_enable(dev)`（RX/TX=1）→（`phy_init=1` 时）`phy_drivers_init()`、每端口 `phy_bringup(i,&phys[i])`、`link_cfg_retry(i,dev,phy)`（异步 `phy_watch_workfn`，0.6s 内 EGPHY addr2 Link Up）→ 打印 `EGPHY port=%d addr=%u Link Up speed=...`；日志明说 **`lport init NOT reversible`**。
- 子函数行号：`mac_dev_add/init/enable/mtu/eee` 包装 `4783-4844`；`phy_drivers_init` `4929-4938`；`phy_bringup` `4940-5011`（`phy_dev_add(PHY_TYPE_6858_EGPHY, addr, NULL)`，fallback `phy_dev_get`；`mii_type=GMII`；`meta_id = addr | XRD_MAC_IF_GMII`（`3u<<23`）；`bus = bus_drv_get(BUS_TYPE_6858_LPORT)`；`phy_dev_init`）；`xrdp_m3_xlmac_rx_max_size_read` `5014-5028`；`xrdp_m3_lport_link_cfg` `5047-5102`（disable→cfg_get→cfg_set→pause_set→enable）；`link_cfg_retry` `5104-5121`；`phy_watch_workfn` `5123`。`XRD_MAC_TYPE_LPORT=2`、`XRD_LPORT_PORT_NUM=4`。
- M8 日志：`LINKCFG port=%d enable rc=%d xlmac_rx_max_size=%u`、`EGPHY port=%d addr=%u Link Up speed=...`（`p153` 实测 EGPHY addr2 = 0xae025381，reg0=0x1140、reg1=0x79c9、reg9=0x0e00；`M8-WRAPUP.md:21`、`M8-stageB-netdev-results.md`）。

### 3.2 crysister 为何不能照抄 + 最小寄存器序列

- M8 使用的 `mac_drv_lport`/`bcm_lport_phys.ko` 是 4.1 SDK 里编出来的外部模块（`p172_run.py` 里 `insmod /lib/modules/6.18.69/bcm_lport_phys.ko`）。crysister 6.18 树只有 `bcm6858_xrdp_main.c`（Makefile 仅 `bcm6858_xrdp_main.o`），**没有 lport/PHY 驱动**。所以需按 `docs/plans/M9-stage3-lport-mac-design.md` §1.5（已含寄存器偏移/位域/证据）直接写：
  1. DTS 已映射 `lport` 窗口 `0x80138000` 长 `0x6000`（`bcm96858-bgw320-505.dts:316-330`），含 `LPORT_CTRL 0x8013c000`、XLMAC 8×0x400 @ `0x80138000/8400/8800/8c00/0x8013a000..`、MIB、`LPORT_MDIO 0x8013d400`、`LPORT_MAB 0x8013d700`。**Lport MDIO = 0x8013d400（不是 0x8013d000）**，`CFG` divider=12、free_run_clk_en=1。
  2. QEGPHY 上电（4 个 GPHY 共享，`LP/lport_drv.c:533-620`）：`QEGPHY_TEST_CNTRL`（0x40）pll_refclk_sel/div5/clk125_250_sel/test_en，udelay(900)；`QEGPHY_CNTRL`（0x44）清零 `IDDQ_GLOBAL_PWR(b6)/IDDQ_BIAS(b0)`，udelay(900)；`PHY_RESET(b8)=1`，udelay(900)；`EXT_PWR_DOWN(b1)=~(enabled_ports)&0xf`，udelay(900)；`test_en=0`；`PHY_RESET=0`，udelay(900)；读 `QEGPHY_STATUS(0x48)` 等 `PLL_LOCK(bit8)==1`。
  3. `LPORT_CNTRL`（0x8013c000+0x00）：`GPORT_SEL_1=0`（EGPHY，1=SERDES）、`P0_MODE=0`（GMII/XGMII）。
  4. `LPORT_MAB` group0：清 `GMII_TX_RST/GMII_RX_RST` 的 port1 位（`GMII_TX_RST[11:8]`、`GMII_RX_RST[3:0]`），`P1_WEIGHT=1`、`ARB_MODE=1`。
  5. XLMAC1（`0x80138400`）：`RX_MAX_SIZE(0x40)=1522`；`TX_CTRL(0x20)`：`CRC_MODE=0(CRC_PERPKT)`、`PAD_EN=1`、`TX_THRESHOLD=4`；`RX_CTRL(0x30)`：`STRIP_CRC=0`；`EEE_CTRL(0xd0)`：`EEE_EN=0`；`PAUSE_CTRL(0x68)` 按 link 配；`MODE(0x08)` speed：1000M=`2`（按 PHY AN 结果）；`TX_MAC_SA(0x28)`/`RX_MAC_SA(0x38)` 写 6B MAC（反序进 8B 槽，参考 `mac_drv_lport.c:174-205`）；最后清 `XLMAC_CTRL.SOFT_RESET(bit6)` 并读回校验。
  6. **先别置 `XLMAC_CTRL.TX_EN(b0)/RX_EN(b1)`**；Stage3b 再做 enable + `LOCAL_LPBK(b2)` 测试。
- **最小到 LAN1**：只初始化 lport 1（XLMAC1）+ MDIO + QEGPHY（共享电源）。`lport_ports=0x2` 语义就是只开 lport1（LAN1）；`0xe` 是 lport1/2/3（LAN1/LAN2/LAN3）。LAN1 的 MAC 来源可用 `kerSysGetMacAddress`（M8 `xrdp_m3_nd_get_mac` netdev:494）或 module param `xrdp_mac`/`nd_mac`。
- **PHY/link 与 TX 的关系**：M8 p176/p177 LAN2/LAN3 **无链路**时，`tx_test 8/8`、`bbh_tx[2]/[3]=8` 仍成立——说明 **BBH_TX 计数/内部消费不需要 PHY link，但物理出线（宿主 pktmon 能抓到）需要 XLMAC TX_EN + PHY link 或至少 MAC 使能**。若不接 PHY（没法 link），仍可用 `bbh_tx[1] ddrpd/ddrpkt` 做内部 TX 验证；要做宿主抓包必须先打通 EGPHY addr2 AN + `link_cfg`（M8 p153 实测 0.6s Link Up）。M9 设计文档建议 Stage3 接入 phylib/异步 watcher（`M9-stage3-lport-mac-design.md §4.2`），因为不接 PHY 时 `link=0` 会让 ping 无回包（M8 p117/p118 的教训：`lport_ports=0xf` 但 PHY timeout 全 Down，8 帧进 DQM 却 BBH_TX 全 0；见 `tx-qm-group4.md`）。

---

## 4. RX 路径与 RNR 固件（stock fw vs 自研微码）

### 4.1 M8 的 RX 环是怎么做的

- 主机环由 **Linux 驱动自己分配并初始化**（不是 CFE/RNR 写 DDR）：`xrdp_m3_create_rings()`（`port/xrdp/xrdp_m3_probe_main.c:4176-4225`）：
  - `rdp_cpu_ring_create_ring_ex(M3_DATA_RING=0, rdpa_ring_data, M3_DATA_ENTRIES=64, &base, &rw, BCM_PKTBUF_SIZE, NULL)` → 在 Linux DMA 内存中创建 ring0 内存；
  - `rdd_ring_init(ring0, CPU_IF_RDD_DATA, base, 64, sizeof(RDD_CPU_RX_DESCRIPTOR_DTS), ring0, 0, rw)` → 把 ring 描述符/读写指针地址写入 RDD CPU RX ring 表（host 侧描述符内存由 Linux 分配）；
  - `rdd_cpu_rx_interrupt_coalescing_config(ring0, ic_timeout_us=500, ic_max_pkt=32)`；
  - `rdd_set_queue_enable(QM_QUEUE_CPU_RX(256),1)`、`QM_QUEUE_CPU_RX_COPY_EXCLUSIVE(267)`、`QM_QUEUE_CPU_RX_COPY_NORMAL(268)`（`probe main:490-493`）；
  - 另有 `FEED_RING_ID`、`FEED_RCYCLE_RING_ID`、`TX_RCYCLE_RING_ID`（`rdd_cpu_rx.h:46-51`；probe `703-725`：`M3_DATA_RING=0`，`M3_FEED_RING=FEED_RING_ID`，recycle 17/18，ring34/35 由 `ring34=1` 开启 CPU low/high ring 3/4）。
- **M8 用的 RNR 固件是 M8 自己从树内加载的 stock runner fw**，不是 CFE 的：`data_path_init.c:1184` 调 `drv_rnr_load_microcode()`（`port/rdpa-core/rdp_subsystem/rdp_drv_rnr.c:138-205`）：对每个 core `MEMSET_32(RNR_INST, RNOP)` 后把 `fw_inst_binaries[rnr_idx]` 非 NOP 字写入 RNR_INST；`fw_inst_binaries[]` 在 `fw_binary_auto.c:43-50` 映射 core0→`fw_binary_0`、core1→`fw_binary_1`、core2→`fw_binary_2`、core3→`fw_binary_3`、core4..15→`fw_binary_4`；`runner_fw_0..4.c` 即 stock fw（版本 2.4.0.168516，`port/rdpa-core/rdp_subsystem/runner_fw_0.c:38-40`）；`drv_rnr_load_prediction()` 加载预测表。M8 还运行完整 `data_path_init`（rdd 表、dispatcher、QM group0-8、lport 等）。
- **RNR core→image 映射**：`rdd_map_auto.c:38-40`：core0=image0（`ds_tm_runner_image`）、core1=image1（`cpu_rx_runner_image`/`wan_direct`）、core2=image2（`cpu_tx_runner_image`/`reporting`/`spdsvc_gen`）、core3=image3（`us_tm`）、core4+=image4（`processing`）。

### 4.2 M9 现状（m9r）

- CFE 启动时加载了 stock image 到 core0/1/2 并使能：`board-m9r.log:726-728`（**在 M9 hb 上传前 1.24s 的快照**）：
  - q0c0 `GCTRL=0x01ffe701 EN=1 PC_STS=0x00000f32 PROF=0x16000 IDLE=1 THR=5`
  - q0c1 `EN=1 PC_STS=0x015203be PC=0x3be PROF=0x6000 IDLE=1 THR=1`
  - q0c2 `EN=1 PC_STS=0x0000027a PC=0x27a PROF=0xe000 IDLE=1 THR=3`
  - 其余 core EN=0。这证明 CFE 确实加载并 enable 了 core0/1/2 stock fw（image0/1/2）。
- 但 m9l–m9r 的 hb 固件加载流程会 **清 EN 停 Core0、把 137-word hb 写入 core0 INST、写 CNTXT r16=entry、EN=1、wake thread1**（`M9-stage2-board-log.md §7`、`§9`；`bcm6858_xrdp_main.c:1564-1675` 一带）。**core0 的 stock image0（DS_TM）已被覆盖/破坏**；core1、core2 未被触碰，仍是 CFE stock image1/image2（但 m9 文档未排除后续 s2 重跑把 core1/2 也停掉，需要读回当前 EN/PC 确认）。
- 结果：q257 → QM 接收 → 等待 core2 t0 消费；core2 t0 把 PD 发到 dispatcher → VIQ19 → **core0 DS_TM** 调度 → BBH_TX queue1 → BBH_TX 实例1。core0 没了 stock image0，流水线断在 DS_TM。

### 4.3 两条路线对比与建议

| 路线 | 做法 | 工作量/可行性 |
|------|------|---------------|
| **A. stock fw（推荐）** | 把 `runner_fw_0.c`（image0）恢复到 core0：停 core0 → 按 `drv_rnr_load_microcode` 方式写 RNR_INST（NOP 填充 + 写非 NOP 字，`0x82210000`；CFE restore 表 `data_path_init_basic_data.h:2999-3443` 有 445 条 core0 INST 写可对照）→ 写 CNTXT（R16=entry 等，参考 M8 `rdd_init.c` 的 `image_0_context_set`）→ 写 DS TM 表（§2.3）→ EN=1。保留 core1/2 的 CFE stock image1/2；在 core1/2 上配好 host RX ring（需用 `rdd_ring_init` 等价写 ring 描述符表 + `rdd_cpu_rx_interrupt_coalescing_config` 等，参考 §4.1）。 | 中等：需要把 M8 的 fw 写入 + DS 表/上下文初始化移植为寄存器直写；无外部 BDMF/内核模块。TX 最小子集只需恢复 image0 + DS 表，不用先碰 RX/ring。**最先做**。 |
| **B. 自研微码** | M9 现有 hb 微码（`docs/plans/M9-stage2-rnr-hb.S`，137 word）跑在 core0 thread1；扩展它消费 q257/DQM → 解析 16B desc → 取 FPM bn → 直接写 BBH_TX PD FIFO（`0x82d04000+0x400`? 需实测 PD FIFO 格式）或实现 DS 队列/调度；RX 还需自行解析 BBH_RX → 写 host ring（16B BE 描述符）→ 更新 host write idx → 触发 ITR/中断。 | 高：需理解并重写 DS_TM 调度、DQM、BBH_TX/RX PD 队列、宿主环索引协议；M8 已验证 host↔RNR_MEM 共享内存/16B desc 闭环（S2-6a PASS，`board-m9r.log:866`），说明自研微码通信基础已有，但完整数据面工作量远大于 A。适合作为 A 的兜底/局部实验（例如只验证 q257 描述符被消费）。 |
| 结论 | **Stage3 先 A 的 TX 子集**：恢复 image0 + 配 group4 + DS 表 + BBH_TX1 DDRTM + LPORT/XLMAC；再扩展 A 的 RX（image1 保持不动，写 host ring 表，q256/268 使能）；自研微码暂只保留 hb 用于调试通路（注意加载 hb 会破坏 core0 image0，切忌在 A 路线中再次把 hb 写进 core0；如需共享内存调试，放到未用的 core3 或单独阶段）。 | |

---

## 5. netdev 接入（crysister `bcm6858_xrdp_main.c` → netdev）

现状：`bcm6858_xrdp_main.c` 是 `platform_driver` probe（`:2469-2578`，`platform_get_irq_optional` `:2457`，`devm_ioremap` `:286`），DTS 已配 `GIC_SPI 128`（virq 15，M9 m9l 验证 `irq_count=1`，`M9-stage2-board-log.md §7`），无 `net_device`。M8 的 `xrdp_m3_netdev.c`（754 行）可复用部分与需改部分：

- **M8 netdev 骨架（可参考/部分照抄）**：
  - `module_param`：`nd_lport_mask=0x2`、`rx_mode`、`napi_budget=64`（`:65-75`），`tx_port` 在 probe main:208；`lport_ports` main:166（默认 0x1）。
  - `xrdp_m3_nd_start_xmit`（`:296-351`）：拒绝 `CHECKSUM_PARTIAL`、`xrdp_m3_netdev_tx_port_ready(lport)` 检查、linearize、pad 到 60、锁 `priv->tx_lock` 后调 `xrdp_m3_tx_frame_port(priv->lport, skb->data, skb->len)`，释放 skb；**M9 只需把 `xrdp_m3_tx_frame_port` 换成 crysister 的 FPM + QM doorbell 版本**（§2.1）。
  - `net_device_ops`（`:366-374`）：`ndo_start_xmit`、`ndo_change_mtu`、`ndo_get_stats64`、`ndo_open/stop`；`priv` 里 lport/MAC/tx lock/计数。
  - `xrdp_m3_netdev_init`（`:574+`）：`alloc_netdev`/`register_netdev`，按 `nd_lport_mask` 每口建 netdev，MAC 来源 `kerSysGetMacAddress(ulid)`（`:494`）或 module param `nd_mac`；`nd_ring_add`（`:549`）`netif_napi_add_weight`；`xrdp_m3_nd_napi_poll`（`:375-400`）调 `rdp_cpu_ring_get_packet(ring_id,&info)`；`rx_mode==1` 用 NAPI，`rx_mode==0` 用 kthread+`netif_rx`。
- **需改/新增**：
  1. 在 `bcm6858_xrdp_main.c` 的 probe 末尾（或 platform_driver probe 内）初始化 lport/PHY/TX 通路后 `register_netdev`；DTS 属性解析（`ports/port@1`、`mdio/phy1@2`、`reg-names`）用 `of_*`。
  2. TX 路径直接用 §2 的 FPM+QM 代码（不依赖 `rdp_cpu_ring.h`/`drv_qm_cpu_tx` 头文件）；`hard_start_xmit` 在 `skb->len<60` 时 pad。
  3. RX：M9 若复用 stock image1，需要自己分配 host RX ring（`dma_alloc_coherent` 等）、初始化 RDD CPU RX ring 表（对应 `rdd_ring_init` 的寄存器/内存写）、`rdd_set_queue_enable`、GIC_SPI 128 的 IRQ 处理（M9 已有 `request_irq` 例子 `:2031-2035`/`bcm6858_s2_irq`，但那是 UBUS ITR；host RX 中断是 XRDP queue 中断，需要按 `M9-stage3-lport-mac-design.md §3` 配置 XRDP INTR + GIC SPI 160+n 或轮询）。初版可用 NAPI 轮询 ring 读指针 + 直接 `netif_rx`/`napi_gro_receive`；RX 描述符解析可参考 `rdp_cpu_ring_get_packet` 逻辑（M8 `xrdp_m3_netdev_rx_one` `:421-480`）搬进 crysister 或写简化版。
  4. MAC 地址：`xrdp_mac`（已有 module param，`:237`）+ `nd_mac`；DTS 可用 `mac-address`/local-mac-address。
  5. module params：`tx_port`、`lport_ports`、`nd_lport_mask`、`nd_name`、`rx_mode`；DTS 属性：已有 `ethernet@82000000`、`phy1@2`、`port@1`（`dts:316-356`）；需确认 `ports/port@1` 的 `reg=1`/`label=lan1` 与 `nd_lport_mask=0x2` 对应。
  6. IRQ：`GIC_SPI 128` 已验证；LPORT PHY link 中断（GIC 58/60）与主机 XRDP queue 中断按 M9 设计文档配置（PHY link 可先用 100ms 轮询/工作队列，参考 M8 `phy_watch_workfn` 5123）。
- M8 的 `xrdp_m3_netdev.c` 与 `xrdp_m3_probe_main.c` 强耦合（`xrdp_m3_tx_frame_port`、`txp[]`、`raw` 统计、`xrdp_m3_diag_*`），**不能整文件直接复用**；建议在 crysister 内新建小型 `bcm6858_xrdp_netdev.c`（或并入 main.c）并借用 M8 的 netdev ops/NAPI 结构。

---

## 6. 出包可观测性（TX-only 验证）

- **M8 的物理连接与宿主采集**：
  - 宿主 Windows 网卡 **if20 = Realtek PCIe GbE Family Controller，MAC `00-E0-1A-5C-24-A6`，1 Gbps**，IP `192.168.1.100`（`port/owrt-test/logs/p172-cap-report.txt`：`P134_ADAPTER ifIndex=20 ...`；`M8-WRAPUP.md:64`；`M8-stageB-netdev-results.md:12`）。板子 LAN1 接该口，板 IP `192.168.1.77/24`（netdev 测试时 `ip addr add`）。
  - 抓包使用 Windows PowerShell `pktmon` 脚本 **`port/owrt-test/p134_arp.ps1`**（`p172_run.py:115-130` 复制到 `/mnt/c/temp/m7-arp/p134_arp.ps1` 并执行，参数 `-CompId 0 -ArpCount ... -BurstMs ... -IcmpCount ... -HoldMs ... -Tag ...`），输出 `pXXX-cap-pktmon-utf8.txt` / `pXXX-cap-report.txt`。p172 抓包帧含：`00-E0-1A-5C-24-A6 > FF:FF... ARP Request who-has 192.168.1.77 tell 192.168.1.100`（宿主发出）；`20-78-52-C9-7D-3C > ... ARP reply / ICMP reply`（**板子 LAN1 物理出包**，`p172-cap-report.txt` P134_SUMMARY line_count=88）。
  - 板子侧同时看 BBH_TX 计数：M8 p172 `DIAG tx_test bbh_tx[1] rc=0 ... ddrpd=10 ddrpkt=10`（`p172-insmod-console.txt:666`；其他通道 0），p176/p177 `bbh_tx[2]/[3]=8`。M8 p172 还用了 `tx_test`（8 帧广播 ARP，源 MAC 可 param `src_mac`，`p172_run.py` P2/P3 参数）做到“不需要 RX 的纯出包”。
- **M9 TX-only 验证建议**：
  1. 板侧先看 `bbh_tx[1]` 计数器（实例基址 `0x82d04000`，`diag_bbh_tx` 读法见 M8 probe:6447；寄存器 `+0x700..0x728`）；若 ddrpd/ddrpkt 增长说明 DS→BBH 消费成功。
  2. 物理出包：在板侧 `ip link set m3lan1 up`（或 netdev 注册后）执行 `ping -c1 -W1 192.168.1.100`（即使没有 RX，内核会先发 ARP request from board MAC）；或 `arping -U -I m3lan1 192.168.1.77`/直接 `tx_test`。宿主侧用 pktmon 按 `ARP` 或 `MAC 20:78:52:c9:7d:3c` 过滤，看到 `who-has 192.168.1.100 tell 192.168.1.77` 即 TX 物理出包。**`arp -a` 只反映宿主 ARP 缓存，可作为辅助（宿主收到板 ARP request 后可能更新），权威是 pktmon**；ping 回包需要 RX 通路（M9 Stage3 后半段）。
  3. 宿主侧当前连接是否仍需 `work/winbridge`/PowerShell：M8 方案是 WSL 调 Windows PowerShell + pktmon（`p172_run.py` 路径 `/mnt/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe`）；沿用即可，不需要额外桥接脚本。
  4. 注意 M8 p172 抓包里也看到宿主自己的 ARP request（`who-has 192.168.1.77`），过滤时要区分源 MAC：`00-E0-1A-5C-24-A6`=宿主，`20-78-52-C9-7D-3C`=板 LAN1。

---

## 7. DTS 内存预留核对

- **memory 节点**：`work/m9-build/owrt-crysister/target/linux/bcmbca/dts/bcm96858-bgw320-505.dts:122-124` `&{/memory@0} { reg = <0x0 0x0 0x0 0x40000000>; }` → 1 GiB DDR 0x0..0x3fffffff。DTS 源里 `dt_reserved_fpm_pool` 节点写 `0x1e000000 32MiB`（`:79-81`）只是 vendor 占位，注释明确 “CFE patches these regs at boot”（`:85`）。
- **实际 boot 日志**（`port/owrt-test/logs/board-m9d.log:537-542`，m9q/m9r 相同）：
  ```
  OF: reserved mem: 0x0000000038000000..0x000000003fffffff (131072 KiB) map non-reusable dt_reserved_fpm_pool
  OF: reserved mem: 0x0000000037800000..0x0000000037ffffff (8192 KiB) map non-reusable dt_reserved_rnr_tbls
  OF: reserved mem: 0x0000000036a00000..0x00000000377fffff (14336 KiB) map non-reusable dt_reserved_dhd0
  OF: reserved mem: 0x0000000035c00000..0x00000000369fffff (14336 KiB) map non-reusable dt_reserved_dhd1
  OF: reserved mem: 0x0000000034e00000..0x0000000035bfffff (14336 KiB) map non-reusable dt_reserved_dhd2
  OF: reserved mem: 0x0000000001000000..0x0000000003ffffff (49152 KiB) nomap non-reusable dt_reserved_cfe_rdp
  Memory: 764572K/1048576K available ... 280524K reserved
  ```
  → CFE 把 fpm_pool 改到了 `0x38000000..0x3fffffff`（128 MiB），**0x38000000 的 32 MiB 已天然在 reserved 内，无需新增 reserved-memory 节点**；m9o 把 FPM 池迁到 0x38000000 是安全且正确的。注意整个 128 MiB 都不可用（Linux 可用 RAM 只剩 ~746 MiB）。
- **0x0f000000 的处置**：CFE 原 FPM 池 `0x0f000000..0x10ffffff` **不在任何 reserved-memory 节点内**（cfe_rdp 只到 0x03ffffff），属于 Linux 正常内存，buddy 可分配并可能已被使用。风险与措施：
  - 已做：m9o 将 `QM.FPM_BASE_ADDR`（`QM+0x30`）、`QM.FPM_COHERENT_BASE_ADDR`（`+0x34`，仅非零时）、`DQM.BUF_BASE`（`+0x10`）、`BBH_TX0 DDRTMBASEL/H`（`+0x2c/+0x34`）、所有已就绪 RNR core 的 `CFG_DDR_CFG`（`+0x40` 低 20 位）改到 0x38000000（`bcm6858_xrdp_main.c:1527-1589`；`board-m9o.log:884-888`）。
  - **仍缺**：BBH_TX 实例 1..7（`0x82d04000 + i*0x4000`，尤其实例1=LAN1）的 `DDRTMBASEL/H`（CFE 恢复值仍是 `0x0f000000`/0，见 `data_path_init_basic_data.h:8462-8492` 的 `+0x2c`）；BBH_RX 实例 DDR 基址（若 stock RX/CFE 配了 0x0f000000，接 RX 前必须迁）；以及确认没有其他 RDD 表/描述符仍引用 0x0f000000。建议 s3-impl 先循环写 8 个 BBH_TX 的 `+0x2c/+0x34` 为 `0x38000000/0`，再全量读回扫描是否还有 `0x0f000000` 残留；若无法穷尽，可在 DTS 加 `reserved-memory` 保底（但更推荐迁寄存器，因为旧池内容已废弃）。
  - CFE 恢复表里的 11745 条 op 只覆盖寄存器窗口（`0x82100000` QM/DQM、`0x82200000` RNR core/INST、`0x82d00000` BBH），**没有 DDR 大表初始化**；这些表需按 §2.3/§4 由主机写入或由 stock fw 读取（CFE 运行时表在 DDR，已随 CFE 结束丢弃）。

---

## 8. 给 s3-impl 的最小步骤建议（Stage3A，按优先级）

1. **安全化 0x0f000000（必做，先于任何 DMA）**：循环 BBH_TX 实例0..7 写 `+0x2c=0x38000000`、`+0x34=0`（m9o 已覆盖实例0，补齐 1..7；实例1 为 LAN1 必须）；读回校验；若接 BBH_RX 前先查其 DDR base（下一步再定）。
2. **确认 core1/core2 是否仍跑 CFE stock image**：只读 RNR q0c1/q0c2 `GCTRL/PC_STS`（参考 `board-m9r.log:727-728`）；**不要再用 hb 覆盖 core0**。
3. **配 QM group4（q257）与 group5（q258）**：§1.2 的 8 个 `writel`（`0x82100340..35c`），读回与 M8 期望 `0x00010002/0x01010101/0x00002480/0x000023c0`、`0x00010102/0x01020102/0x000024c0/0x00002400` 比对。
4. **恢复 stock image0 到 core0**（TX 最小子集）：停 core0 → 按 `fw_binary_0`/`runner_fw_0.c` 写 INST（NOP 填充，`0x82210000`）→ 写 core0 CNTXT（对照 M8 `rdd_init.c` `image_0_context_set` / CFE restore core0 CNTXT）→ 写 DS TM 表（§2.3：BBH queue entry1 dest=34、basic scheduler、scheduling queue q161 enable/bbh=1/quantum=255/budget）→ 配 core0 的 BBH_TX_QUEUE_ID/EGRESS_COUNTER 表与 `BBH_TX1 RNRCFG_2`（task=5、ptr=0x3a9）→ EN=1。先读回 INST/表校验，再观察 q257 doorbell 后 `bbh_tx[1]` 计数。
   - 若 `runner_fw_0.c` 过大不便移植：可先用 CFE restore 表 `data_path_init_basic_data.h:2999-3443` 的 core0 INST 445 条恢复（若其与 `runner_fw_0.c` 一致，优先用后者，注明版本差异风险）。
5. **BBH_TX 实例1 配套**：核对 `0x82d04000` 的 PDBASE=0x90000/PDSIZE=0x80008/DFIFO=0x12047c5e/RNRCFG；可选写 `+0xb8=0xf20c801`；BBROUTE 保持 0。
6. **LPORT/XLMAC 最小序列**（§3.2）：先 QEGPHY 上电 + XLMAC1 MAC/MTU/speed，置 TX_EN，接 PHY AN/link_cfg；用 `M9-stage3-lport-mac-design.md §1.5` 的寄存器清单；先 `lport_ports=0x2` 只开 LAN1。
7. **TX-only 验证**：netdev 或直接 tx_test 发 8 帧广播 ARP（src MAC=板 LAN1 MAC），宿主 if20 pktmon 过滤 `20-78-52-C9-7D-3C`；同时板侧打印 `bbh_tx[1] ddrpd/ddrpkt`。
8. **再审 RX/netdev**：stock image1 保留，写 host ring（§4.1 的 ring 表/描述符），q256/268 使能，接 NAPI/IRQ；最后把 m3lan1 的 MAC/ARP/ICMP 回包打通（M8 ping 5/5 需 nft accept ICMP）。

### 参考证据索引（关键文件:行）
- M8 发包/netdev：`port/xrdp/xrdp_m3_probe_main.c:2019-2067`（tx_frame_port）、`:2074-2140`（tx_port_setup_one）、`:2142`（tx_setup）、`:4176-4225`（create_rings）、`:490-493`（queue enable）、`port/xrdp/xrdp_m3_netdev.c:296-351/366-374/375-400/494/549/574`
- M8 结果：`docs/plans/M8-stageB-netdev-results.md:18-39,48-58,63,84,97`；`docs/plans/M8-WRAPUP.md:21,23,43-44,64`；`port/owrt-test/logs/p172-insmod-console.txt:243-250,665-672,787,867-868`；`port/owrt-test/logs/p175-insmod-console.txt:276`
- RDD/QM 源码：`port/rdpa-core/rdp_subsystem/xrdp_drv_qm_ag.c:241-286`；`port/rdpa-core/rdp_subsystem/rdp_drv_qm.h:240-298`；`port/rdpa-core/rdp_subsystem/data_path_init.c:2100-2188`（group0/3/4/5）、`:976-1090`（bbh_tx_init）、`:1184/1193`（load fw/prediction）；`port/rdpa-core/rdp_subsystem/rdp_drv_rnr.c:138-205`；`port/rdpa-core/rdp_subsystem/fw_binary_auto.c:43-50`；`port/rdpa-core/rdp_subsystem/runner_fw_0..4.c`
- 表/结构：`port/rdpa-core/rdd/rdd_scheduling.c:42-115,205-235`；`port/rdpa-core/rdd/rdd_basic_scheduler.c:48-98,125-170`；`port/rdpa-core/rdd/rdd_common.h:37-57`；`port/rdpa-core/rdd/rdd_common.c:378-384`；`port/rdpa-core/rdd/rdd_data_structures_auto.h:690-762,890-1003,10612-10690,1901-1957,8910-8931`；`port/rdpa-core/rdd/rdd_defs.h:51,276`；`port/rdpa-core/rdd/rdd_runner_defs_auto.h:75-79,122`
- AG/寄存器：`port/xrdp/gen-src/rdp_subsystem/XRDP_AG.h:703-751,14945-14960,17745-17746,12859-12876,2089-2106`；`port/xrdp/gen-src/rdp_subsystem/XRDP_BBH_TX_AG.c:6421-6430`；`port/rdpa-core/rdp_subsystem/rdp_platform.h:140-154`、`rdp_platform.c:36-43`
- CFE restore：`vendor/broadcom-sdk/rdp/projects/XRDP_CFE/drivers/rdp_subsystem/BCM6858/data_path_init_basic_data.h:2978-3030`（QM g0/g3/g8、core 选择）、`:2999-3443`（core0 INST）、`:8462-8492`（BBH_TX1）；boot 保留区 `port/owrt-test/logs/board-m9d.log:537-542`
- M9 现状：`port/owrt-test/logs/board-m9r.log:722-741,866-868,879-908`；`port/owrt-test/logs/board-m9o.log:878,884-888,905-907`；`docs/plans/M9-stage2-board-log.md:241-287,290-315,341-351`；`docs/plans/M9-stage2c-research-notes.md`；`docs/plans/M9-stage3-lport-mac-design.md:118-146`；`work/m9-build/owrt-crysister/target/linux/bcmbca/files-6.18/drivers/net/ethernet/broadcom/bcm6856_xrdp/bcm6858_xrdp_main.c:143,1527-1589,2031-2035,2457,2469-2578`；`work/m9-build/owrt-crysister/target/linux/bcmbca/dts/bcm96858-bgw320-505.dts:69-117,122-124,316-356`
- 宿主抓包：`port/owrt-test/p172_run.py:104,115-130`；`port/owrt-test/p134_arp.ps1`；`port/owrt-test/logs/p172-cap-report.txt`
