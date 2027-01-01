# M8 硬件加速深挖：crysister 6856 出口机制 vs. 6858 stock fw4 卡点（只读调研）

> 范围：深挖 `vendor/crysister/bcm685xx-packages/bcm6856-rnr-offload/`（= `vendor/ref/crysister-bcm685xx/bcm6856-rnr-offload/`）的硬件转发出口，对照 M8 6858 stock fw4 p221/M2 卡点（action=forward/drop 命中后无出口帧，仅背景 r41）。
> 只读、未上板、未改代码/未构建。标注：**[已确认]**=源码/文档直接读到；**[推断]**=由多份证据推出；**[未知]**=尚未证实。
> 前置文档：`docs/plans/M8-hwaccel-recon-crysister.md`（M1，6856 全栈）、`M8-hwaccel-recon-l3.md`（M2，NATC/flow cache）、`M8-hwaccel-e5-rootcause.md`、`M8-hwaccel-p221-results.md`。

## 1. 结论摘要

1. **[已确认] crysister 6856 是“全自研微码直接发包”架构**：Core0 fastpath（`runner/rnr_natc_fastpath.S`）查到结果后**直接把包交给 BBH_TX**：`bb_msg ... cmd=0x01`（`fp_tx_emit_direct` 单核路径 `:1479-1520`；2 核路径写 16B descriptor 到 `FP_TXQ_DESC_BUF` 后由 Core1 `rnr_worker.S` Role1 代发 `:560-740`）。**不经过** dispatcher/reorder 的“归队/重排”机制。
2. **[已确认] 6858 stock 是“四段式”架构**，与 6856 完全不同：`BBH_RX → dispatcher → 处理核 fw4 (cores 4..15) → dispatcher/reorder (cmd=9 PD_ACK + cmd=8 RUNNER_REORDER_PD_WRITE) → QM 队列 (first_level_q) → DS_TM 核 fw0 (image 0, core 0) → BBH_TX (cmd=0x01)`。**fw4 里没有一条 `bb_msg cmd=0x01`（BBH_TX）**，全固件 `b14=1` 的 bb_msg 只有 9 条 `cmd=0x08`。[已确认：`/tmp/fw4.dis` 全量统计]
3. **[已确认] 出口真正的发包者是 DS_TM runner（image 0 / core 0，`runner_fw_0`）**：`port/rdpa-core/rdd/rdd_init.c:236-340` 给 `DS_TM_LAN0..7` 线程配 `reg[11]=BB_ID_TX_XLMAC*[n] | (COMPLEX_SCHEDULER_TABLE<<16)`、`reg[10]=DS_TM_PD_FIFO_TABLE | ...`，fw0 `tx_task`（`rdd_runner_0_labels.h` 0x178）读到 PD 后在 0x0300 发 `bb_msg ... cmd=0x01`。
4. **[已确认] M8 自己的 host TX 路径已经打通 DS_TM/QM→BBH_TX**：`port/xrdp/xrdp_m3_probe_main.c:3002-3062` 用 `drv_qm_cpu_tx(desc, QM_QUEUE_CPU_TX_EGRESS, 0, 0)`，`desc.first_level_q = qbase+port`（= QM DS 队列）；`:3064-3180` 为每个 LAN 口配了 QM DS 队列、`rdd_set_queue_enable`、tc/pbit→qm_q 映射、`rdd_tx_flow_enable`（TX_FLOW valid）、`rdd_basic_scheduler_cfg/queue_cfg`。→ **出口链本身（QM→DS_TM→BBH_TX）在 M8 是通的**，p221 “forward 命中无出口帧”的风险点不在这里，而在 **fw4 的 flow-cache 命中结果如何走到“归队/发包”**。
5. **[推断] p221 卡点最可能方向**：(a) fw4 flow-cache 命中后进入了“未定义/异常”分支（原因码 0x38+trap=56，即 `udef_0`），即在把 result 字段翻译成“转发目标”时失败/被拒；或 (b) 转发目标队列推导链（`tx_flow → TX_FLOW[0x100|tx_flow] → QoS→TC_TO_QUEUE → QM 队列号 → first_level_q`）与 E5 结果不匹配/缺字段，导致 fw4 走不到“归队”。这两者都指向 **fw4 对 result 字段的解释**，而不是 host 侧 DS_TM/QM 表。建议 p222 按 §5 的单变量矩阵验证。
6. **[已确认] 6856 host 侧所有初始化（QM/BBH/RNR/ring/SMAC/TCAM）都是 crysister `bcm6856_natc.c` 自己写的**，且 **不使用 stock RDD/stock runner fw**（它自己加载纯源码编译的 Core0/Core1..7 微码；`bcm6856_xrdp_main.c:460-885` 的 `bcm6856_xrdp_load_rnr_fw_name` 负责 core0 SRAM 初始化、PSRAM 配置、写微码、启动 core、SMAC/ENCAP 表、ring 等）。**其 flow offload（TC_SETUP_FT）接入方法可借鉴，但 6856 的寄存器地址/表/微码不能直接搬到 6858**。

## 2. 架构与证据（file:line）

### 2.1 crysister 6856 出口机制（Q1）

源码位置：`vendor/crysister/bcm685xx-packages/bcm6856-rnr-offload/runner/`、`kmod/`。

- **Core0 SRAM 布局（出口相关常量）** [已确认，`rnr_natc_fastpath.S` 头 + `bcm6856_natc.h`]：
  - `TX_SEQ_CTR_OFF 0x0180`（BBH_TX_LAN 硬件完成字节计数，port 0..5）、`HOST_TX_CNT_OFF 0x0188`、`FP_TX_CNT_OFF 0x0190`、`FP_FREE_RING 0x0320`（7 端口 × 8 槽 × 4B；每项 = `bn0 | (done_seq<<16) | (tcont<<24)`）、`FP_FREE_HEAD 0x01b0` / `FP_FREE_TAIL 0x01b8`。
  - `FP_TXQ_DESC_BUF 0x1120`（2 核下的 16B descriptor 暂存），`FP_TXQ_HEAD 0x1110` / `FP_TXQ_TAIL 0x1118`；`FP_BLK0_BUF 0x1000`（112B 包头工作区，入口以太网头位于 `FP_ETH_IN 0x1012`）。
  - `PORT_SMAC_TBL 0x0240`（8×8B 槽）、`FP_SMAC_TMP 0x0280`、`FP_NATC_IN 0x02c0`、`FP_NATC_OUT 0x02f0`、`RX_FLOW_TABLE 0x0400`（512×2B）、`RX_RING 0x0800`（64×16B）、`HOST_TX_RING 0x0c00`（64×16B）、`FP_DISPATCH_MASK 0x0104`（bit1=C1、bit3=C3、bit4..7=C4..C7）、`TX_RING_MODE 0x010c`（=1 表示 64 槽环）、`TX_RING_CONS 0x0110`。
  - WAN：`WAN_TX_SEQ_CTR_OFF 0x1a00`（40B+8pad）、`PON_TX_CFG 0x1a40`、`PON_ENCAP_MAP 0x1a50`、`WAN_HOST_TX_CNT 0x1a80`、`WAN_FP_TX_CNT 0x1ab0`、`WAN_WKUP/ABS_SCRATCH 0x1a30/0x1a38`。
- **入口/命中后**：`natc_lkp.sync` 结果 → `res_flags`（`ext r21,r12,8,24,0`）、`egress_port`（`ext r29,r12,8,16,0`，0..5 + 6=GEM/PON → `fp_resolve_pon_egress`）、`nat_flags`（`ext r30,r12,8,8,0`）；`egress_port==7`/越界 → `fp_miss_slow`；MTU 检查；C1 节奏检查（`tail-head < 56` 否则 `fp_txfull_drop`）。
- **L2/L3 改包（零拷贝写回头）**：`fp_l2_dma_wb`（`rnr_natc_fastpath.S:1401` 附近）`movi r8,FP_BLK0_BUF; dma_wr.imm r8, r25, mode=2, len=88(IPv4)/56(IPv6), flags=0x17`：把改好的 L2/L3 头从 SRAM 工作区写回包所在的 PSRAM 块 0（`r25`=块号/SBPM bn0；`flags=0x17` 含 SOP 语义，[推断]`new_sop` 通过 `fp_l2_set_sop: ins r25, r30, 8, 0, 18` 更新 PSRAM 描述符的 `new_sop<<18`，避免对整包做拷贝）。
- **`fp_tx_emit`（:1422）**：
  - 清 `FP_TCAM_VERDICT_W2/DSCP_DIRTY`；若 `FP_DISPATCH_MASK` bit1（C1）未启用 → `fp_tx_emit_direct`（单核直接发）。
  - 2 核路径：`W2=r12=(r18 位段 18..)+0x40000000`（[已确认] 来自 worker Role1 读取 `W2@+0` 的 `wan_flow<<18`、bit30/26 语义）、`W3=r13=r25|0x40000000`（`new_sop<<18 | bn0_first`）；`W0_meta r14=0`（LAN，表示 tcont_q=0）或 WAN 时取 `[FP_SCRATCH_TCONT]`；`W1 r22 = 0x80000000 | pkt_len`（覆盖旧长度位段）| `nblk/old_len` 位。port==6 时 `W2[25:18]=wan_flow`、bit26=0。
  - 写 16B 到 `FP_TXQ_DESC_BUF+0..15`（顺序 W2,W3,W0_meta,W1）→ 取 `r12 = 0x82c22000 | (port<<10) | ((tail&63)<<4)`（`FP_C1_TXQ_BASE`）、`tail=FP_TXQ_TAIL[port]++` → `dma_wr.imm r8=FP_TXQ_DESC_BUF, r12, mode=1, len=16, flags=0x00`（把 descriptor 拷到 Core1 TX 环）→ 唤醒 Core1：`dma_wr.imm r8=TAP_WAKE_ZERO(0x1080), r12=0x82d01004, mode=1, len=4, flags=0` → 跳 `rx_dsptchr_done`。
  - **`fp_tx_emit_direct`（:1479）**：单核直奔 BBH_TX。`r10 = 0x20 | (port<<6)`（port 0..5）；`bb_msg r12, r10, r14=0, b14=1, b13=0, cmd=0x01`。完成后 `FP_TX_CNT++`、`HOST_TX_CNT++`，把 `(done_seq<<16)|bn0_first` 推入 `FP_FREE_RING[port][tail&7]`。
  - **`fp_tx_direct_wan`（:1525）**：`r21=[FP_SCRATCH_TCONT]`、`r8=[FP_SCRATCH_WFLOW]`；`r12[25:18]=wan_flow`；`r10 = 0x2e | (tcont<<6)`；同 `bb_msg cmd=0x01`；`WAN_FP_TX_CNT/WAN_HOST_TX_CNT++`；`done_seq=r8+r13`；把 `bn0 | (done_seq<<16) | (tcont<<24)` 推入 `FP_FREE_RING[6]`。
- **`bb_msg` 编码与 `cmd=0x01` 语义** [已确认：crysister + 6858 `rdd_data_structures_auto.h:8723-8756` `rdd_bbmsg_type` 同款编号]：`cmd=0x01` = `BBH_TX_PACKET_DESCRIPTOR`/`SBPM_BUFFER_ALLOC`。`bb_msg rA, rB, rC, b14, b13, cmd`：`b14=1` 表示两拍/带 descriptor 的数据消息（rA:rB? 实际两拍为 rA 与 rC 组合，见下）；`rB` = 目标 BB ID 低 6 位 | (队列/索引 << 6)；`rC` = 数据拍之一；`b13` = 写/立即（0=正常消息，1=配置写）。
  - 6856 LAN：`r10 = 0x20 | (port<<6)`，即 dest BB 0x20（6856 的 TX XLMAC 基号），`queue=port`；数据拍 `r12`(W2: 含 `wan_flow<<18`、bit30=1、bit26) 与 `r13`(W3: `0x40000000|new_sop<<18|bn0_first`)。
  - 6856 WAN：`r10 = 0x2e | (tcont<<6)`，dest 0x2e = **BB_ID_TX_PON_ETH_PD**（6858 `BB_ID` 枚举 0x2e=46），队列位 = tcont（0..39）。
  - 6856 `bb_msg` 其它编码 [已确认]：`bb_msg r0, r8=BB_ID_SBPM(0x30), r12=0, b14=0, b13=1, cmd=0x06` = SBPM 释放（带 `r29=(BB_ID_DISPATCHER_REORDER<<14)|bn0` 链式释放）；`cmd=0x09`=DISPATCHER_PD_ACK、`cmd=0x08`=REORDER_PD_WRITE。
- **2 核路径 Core1 发包（`rnr_worker.S` Role1 = tx_qos_engine）** [已确认]：`fp_c1_emit_loop`（`:560-740`）：读 `FP_C1_TXQ_BASE | port<<10 | (head&63)<<4` 处的 W2(+0)/W3(+4)；清槽；`r10=0x20 | (port<<6)` → `bb_msg r12, r10, r14=0, b14=1, b13=0, cmd=0x01`；提交 `FP_C1_TX_CNT[port]++`、`FP_C1_FREE_RING`；WAN 分支 `W0_meta&0x3f`（tcont<40）→ `r10=0x2e|(tcont<<6)`，提交 `TX_C1_WAN_FPCNT/WAN_FPCNT`；`in_flight = (host_cnt+fp_cnt-hw_seq)&0xff`，bit7 重同步，`<5` 为忙；headroom<6 等待；可选 CNPL policing（`MB_CFG0` per-port 位）。
- **完成/回收**：`fp_drain_port`（`:1569`）遍历 `FP_FREE_RING[port]`，比较 `TX_SEQ_CTR[port]`（port 6 用 `WAN_TX_SEQ_CTR[tcont]`）与 `done_seq`（`sub/andi 0x80` 模 256 有符号比较），完成则释放 SBPM 链并 `FP_STAT_FREED++`。`tx_entry`（`:366`）/`fp_tx_wait` 是 C1 离线时的 legacy 节奏等待。

### 2.2 host 侧必需初始化（crysister 6856，Q2）

- 文件：`kmod/bcm6856_natc.c`（6855 行）、`kmod/bcm6856_natc.h`（780 行）、`kmod/bcm6856_xrdp_main.c`。
- **[已确认] 完全自研微码，不用 stock RDD/stock fw**：`bcm6856_xrdp_load_rnr_fw_name(priv, fw_name, fastpath)`（`bcm6856_xrdp_main.c:460-885`）：`request_firmware` 加载纯源码 Runner 固件（`size ≤ RNR_INST_WORDS*4`）；运行中拒绝改 fastpath；检测 `fp_dispatch_mask`/`rx_c3_active`/`rx_c7_active`/`tx_core1_active`，切回 host-bridge 会 detach C1/C3/C7；`bcm6856_core0_fp_pause/restore`（`bcm6856_natc.c:366-400`）清/置 `CORE0_FP_INIT_DONE/ENABLE`；随后：mask `UBUS_SLV_IER`(Q0/Q1) 与 ISR → 等 host TX 环 drain → 暂停 core0 (`GLOBAL_CTRL &= ~BIT(0)`) → 逐端口 drain `FP_FREE_RING` 并 `bcm6856_sbpm_free` → 写 `PSRAM_CFG 0x826` → 写微码到 `INST0 (0x82c10000)`（NOP=0xfc000000 填充）→ 清 CNTXT 16×96B → 设 Thr0/Thr1 上下文 → `bcm6856_bbh_rx_flush` → 回收 host TX ring 残留 → 同步 `FP_TXQ_TAIL` → 写 `RX_IRQ_ITR_VAL=1`、`RX_IRQ1_ITR_VAL=2`、`FP_DISPATCH_MASK`、`TAP_C3..C7=0`、`RX_IRQ_ENABLE=1`、`TX_RING_MODE=1`、`TX_RING_CONS=0x0c00` → 清计数 → 重填 `PORT_SMAC_TBL` 与 `ENCAP_TBL (0x80)` → 同步 `TX_SEQ`→`HOST_TX_CNT` → 写 `RNR_MEM0_FLAG 0x64=1` → 启动 core (`|BIT(0)`)。
- **Core0 SRAM/上下文** [已确认，`rnr_host_bridge.S` 头]：Thr0 r9=`0x04000000`（`RX_FLOW_TABLE_ADDR<<16`），r10=`0x12`（BB_ID_DISPATCHER_REORDER=18），r16=`0x01540140`，r17=`0x800`（RX ring 基址）；Thr1 r8=`0x50`（BBH_TX_HDR），r9=`0xdc`（BBH_TX_EGRESS 每端口写 `0x20|port<<6` 的 BE32 字），r16=`0x03080000`。`HOST_TX_RING_BASE 0x0c00`、`HOST_TX_RING_MASK 0x03f0`、`TX_RING_MODE_OFF 0x010c`、`TX_RING_CONS_OFF 0x0110`。
- **Host RX Ring（0x0800..0x0bff，64×16B，BE）**：W0 `[31:14]=first_bn`（18b）；W1 `[15:2]=pkt_len`（14b）；W2 `bit31=error`、`[29:25]=src_port`（`rx_slowpath`：`ins r22,r20,5,3,25`）、`[26:18]=rx_flow_id`（9b）；W3 `[17:0]=first_bn`、bit0=exception（LAN 时 W3=0，WAN 时 bit31=1、bit27=ploam、`[25:18]=wan_flow`）。写完后 `dma_wr.imm` 写 `RX_IRQ_ITR_VAL_OFF 0x100`（`0x82d9808c`）触发 GIC_SPI 128；`rx_dsptchr_done`（`:330`）先发 `cmd=0x09`（dest `0x12|(thread<<6)`）再发 `cmd=0x08`（dest `0x12|(reorder_id<<6)`，b14=1）。
- **Host TX Ring（0x0c00..0x0cff，64×16B；`TX_RING_MODE=1`）**：`tx_ring_drain`（`rnr_host_bridge.S`，`rnr_host_bridge.S:273-375` 区间）：等 slot W1 非 0；读 +4 egress（低 6 位 0x2e 判 WAN，tcont=`(egress>>6)&0x3f`；否则 LAN port=`(egress>>6)&7`）；节奏 `in_flight=(host_cnt+fp_cnt-hw_seq)&0xff < 6`（bit7 重同步，最多 0x8000 次再睡）；`W2/W3` 在 +8；`bb_msg r12, r10, r14=0, b14=1, b13=0, cmd=0x01`；清 W1；环步进 16、掩码 0x03f0；写回 `TX_RING_CONS`。slot 布局：W1@+0 = `0x80000000|len`（FPM DDR TX）或 `|nblk<<14`（SBPM 链）；+4 egress `0x20|port<<6` 或 `0x2e|tcont<<6`；+8 W2（0 表示 FPM DDR，否则 `0x40000000|last_bn`）；+0xc W3（FPM DDR 时为 fpm_bn，否则 `0x40000000|first_bn`）。
- **port→BBH/scheduler 映射、egress_port、SMAC** [已确认]：`PORT_SMAC_TBL 0x0240`（8 槽×8B）+ `FP_SMAC_TMP 0x0280` 给 L2 SMAC 改写用（由 `bcm6856_xrdp_load_rnr_fw_name` 重填）；`FP_TX_EGRESS` 寄存器 `BBH_TX_EGRESS 0x00dc` 写 LAN 端口出口；`ENCAP_TBL 0x0080`（16×4B, `vlan<<16|pppoe_sid`）；WAN PON：`PON_TX_CFG 0x1a40`、`PON_ENCAP_MAP 0x1a50`、`tcont` 0..39 → `BB_ID_TX_PON_ETH_PD`。
- **GIC/中断** [已确认]：`RNR_WMB_CFG1=1` 选 UBUS_SLV_ITR BIT(0) → **GIC_SPI 128**（`0x82d9808c`），`=2` → GIC_SPI 129。
- **QM/FPM/SBPM/NATC/TCAM**：crysister 645/6856 自己的寄存器（`bcm6856_natc.h` 已整理表，见 M1 文档；6858 地址不同，不能照搬）。NATC/TCAM/Rnr offload 的 host 表下发与 `rnr.uc` 用法详见 `docs/plans/M8-hwaccel-recon-crysister.md` §架构。

### 2.3 crysister flow offload 接入（Q3，摘要）

- `bcm6856_natc.c` 实现 `ndo_setup_tc(TC_SETUP_FT)` → `flow_block_cb` → `flow_cls_offload`（`flow_rule` → 提取 5-tuple/egress_port/改写字段 → 写 NATC key14B/result32B 与 TCAM/CNPL/HASH 表；条目删除/统计/aging）。**细节与行号见 `docs/plans/M8-hwaccel-recon-crysister.md`**（M1 已核实）。
- 6856 NATC result 32B：`[0..3]` control（bit30=hit）、`[4]` res_flags（bit0=VALID、bit3=PPPOE_PUSH）、`[6]` egress_port（0..5 物理口，6=GEM/PON 走 `fp_resolve_pon_egress`）、`[9]` nat_flags（NAT/改写标志）；L2 rewrite 由 fastpath 用 `FP_BLK0_BUF` 重写（`DMAC/SMAC/VLAN/PPPoE`），SMAC 来自 `PORT_SMAC_TBL`/`FP_SMAC_TMP`，DMAC 由 `flow` 的改写字段写回。与 L2 FDB（`rnr_worker.S` Role4 `hash_l2_fdb`，内联 hash 表）分工：L2 桥接/未知 DA 走 FDB，L3/flow 走 Core0 NATC+fastpath。
- **6858 的 NATC result 是 64B，字段布局/hit 位/egress_port 位置与 6856 完全不同**（`rdd_ip_class.c:132-247`，见 `M8-hwaccel-recon-l3.md`），6856 的 result 解析代码不可直接复用。

### 2.4 6858 stock 出站体系（对照用，Q4）

- **16 核分镜** [已确认 `rdd_map_auto.c:38-42`]：cores 0/1/2/3 = `image_0`(DS_TM)/`image_1`(CPU_IF_1)/`image_2`(CPU_IF_2)/`image_3`(US_TM)，cores 4..15 = `image_4`(processing，fw4)。`rdd_runner_tasks_auto.c:38-44` 任务名：image0=DS_TM_*（BUDGET_ALLOCATION/UPDATE_FIFO/FLUSH/LAN0..7）、image1=CPU_IF_1_*（WAN_DIRECT/CPU_RX/REASSEMBLY/DHD_MCAST…）、image2=CPU_IF_2_*（CPU_TX_EGRESS/CPU_TX_INGRESS/CPU_RX_COPY/DHD_RX_COMPLETE_*/SPDSVC_GEN/TX_ABS_RECYCLE…）、image3=US_TM_*、image4=PROCESSING_0..7。
- **fw4 公共尾**（`/tmp/fw4.dis` 0x263c）：`0x2640 movi r14,0x12; 0x2644 ins r14,r9,8,0,6; 0x2648 bb_msg r0,r14,r0,b14=0,b13=1,cmd=0x09`（PD_ACK，dest=0x12|thread<<6）；`0x2640? ctx_sleep 0x17e4,7; 0x2650 bb_msg r12,r14(=0x12|serial<<6),r10,b14=1,b13=0,cmd=0x08`（reorder PD write；`r12:r13`=PD w2:w3，`r10:r11`=PD w0:w1）。**与 crysister `rx_dsptchr_done` 的 cmd=9/cmd=8 形状一致** → 这是“把 PD 还给 dispatcher/reorder 做归队/重排/回收”的机制，而不是出口发包本身。
- **处理结果→目标队列** [已确认 `fw4` 0x12dc–0x14e4]：动作 handler `tc_to_queue_*` 读 `tx_flow`（`ld.h [r16+342]` = resolution_context），用 `0x2200`(TX_FLOW 表)+`tx_flow` 与 `0x1400`(TC_TO_QUEUE 表) 组合查表，最终 `ins r10, r18, 9, 0, 7` 把 **[已确认]QM 队列号写入 processing TX descriptor 的 `first_level_q` 字段**。语义：RDD 每个 DS 队列 = QM 队列 `ds_start+port`，因此 **flow 的 `tx_flow` 经 `TX_FLOW[0x100|tx_flow]`(valid+qos_ptr) → qos mapper → TC_TO_QUEUE → QM queue → first_level_q**。**`RDD_PROCESSING_TX_DESCRIPTOR_FIRST_LEVEL_Q` = 位段 `FIELD_MREAD_16(p+2, 7, 9)`（9 位）**；fw4 其它路径显式设 `first_level_q=0x10c(268=QM_QUEUE_CPU_RX_COPY_NORMAL)`（copy-to-CPU-RX，`0x03a8`）或 `0x10a(266=DHD_MCAST)`（mcast copy，`0x049c`）。
- **fw4 的 PD/包缓冲** [已确认]：`RDD_PACKET_BUFFER_DTS`：`packet_header[128]@0`、`parser_result[56]@128`、`scratch[136]@184`、`pd[16]@320`、`resolution_context[16]@336`、`classification_results[8×u32]@352`、`classification_contexts_list[128]@384`。fw4 `processing_wakeup_request`（0x17e4）从 `r16+320/328` 取 PD，`ext rx_flow_id=PD w2[26:18]`，`st.h [r16+336]`，再 `ld.b [0x1b6c]`(ffc)、`[0x1b6d]`(FORCE_IC_IP_FLOW)→ 0x2cb8 TCAM / 0x29b4 NATC。
- **DS_TM/QM 表** [已确认]：`rdd_init.c:236-340`（见 §1.3 与 `/tmp` 记录）；`rdd_runner_0_labels.h` 0x178=`tx_task_1st_wakeup_request`、0x660=flush、0xCC8=update_fifo、0x764=budget；fw0 0x0300 `bb_msg r20,r11,r18,b14=1,cmd=0x01` 的 `r11` = `BB_ID_TX_XLMAC*|(queue<<6)`。`data_path_init.c:1352-1600` 配 VIQ 0..29（16 EPON us_tm、17 CPU_TX egress、18 CPU_TX forward、19/20 US/DS flush、21 tx mirror、24-27 G9991 reassembly、28 CPU_RX copy、29 SPDSVC）与 8 个 runner group（group0=processing cores 4..15 任务 0xFF；group1=wan_direct；G9991 另加）；`rdp_drv_dis_reor.c` 的 `drv_dis_reor_viq_cfg/runner_group_cfg` → `ag_drv_dsptchr_*`（`VQ_EN 0x4`、`Q_LIMITS 0x300`、`Q_COHRENCY 0x380`、`CRDT_CFG 0x400`、`Q_DEST 0x4c0`、`QDES_* 0x2000+`、`MASK_* 0x600/0x620/0x624`、`BDRAM_NEXT 0x3000`；基址 0x82d80000）。
- **QM/QoS mapper** [已确认]：`rdd_qos_mapper.c:51-135`（`QM_QUEUE_TO_BYTE_QUEUE`；`rdd_qos_mapper_init` 把 320 个 TX_FLOW 全设 `RDD_QOS_MAPPER_INDEX_UNASSIGNED=64`，TC/PBIT 表先铺 drop）；`rdd_tc_to_queue_entry_set(port_or_wan_flow, dir, size, tc, qm_queue)` 写 `TC_TO_QUEUE[...]=byte_queue` 并把 `TX_FLOW[PORT_OR_WAN_FLOW_TO_TX_FLOW]` 的 qos_ptr 指向分配的表；`QM_QUEUE_*` 枚举（256 CPU_RX、257 CPU_TX_EGRESS、258 CPU_TX_INGRESS、259 DROP、260..266 DHD、267/268 CPU_RX_COPY、269 TX_ABS_RECYCLE；0..255 动态 DS/US 队列，`drv_qm_get_ds_start()` 开始）；`qm_q_context`（`xrdp_drv_qm_ag.h:666-702`）只有 wred/copy/aggregation 等参数，**无 runner/目标字段**；`drv_qm_queue_enable` 用 `ag_drv_dqm_dqmol_cfgb_set(q_idx, 1/0)`。
- **M8 现状** [已确认 `port/xrdp/xrdp_m3_probe_main.c`]：`:725-727` 启 `QM_QUEUE_CPU_RX/CPU_RX_COPY_EXCLUSIVE/CPU_RX_COPY_NORMAL`；`xrdp_m3_tx_port_setup_one`（`:3064-3180`）每 LAN 口 `qm_q=ds_start+port`、`rdd_set_queue_enable`、tc/pbit 0..7→qm_q、`rdd_tx_flow_enable(port+1, ds, 1)`、`rdd_basic_scheduler_cfg(ds, port, {bbh_queue_index=port})`、`rdd_basic_scheduler_queue_cfg(ds, port, {qm_queue_index=qm_q, queue_scheduler_index=0, quantum_number=255})`；host TX `xrdp_m3_tx_frame_port`（`:3002-3062`）用 CPU TX desc（`first_level_q=qm_q`、`lan=1`、`wan_flow_source_port=port+1`）→ `drv_qm_cpu_tx(..., QM_QUEUE_CPU_TX_EGRESS, 0, 0)`。**M8 的 `data_path_init.c` 与 stock 仅差 56 行（usleep_range、pre/post hook、有界轮询、打印、返回码）**，故 `dispatcher_reorder_init`/VIQ/group 等与 stock 一致。
- **p221/M2 事实** [已确认 `M8-hwaccel-p221-results.md`、`M8-hwaccel-e5-results.md:402-424`]：TCAM/NATC 命中、ctx 写回、host trap r56/58/60 正常；forward/drop 命中后无出口帧（pktmon Rx=0、BBH_TX 计数+0、仅背景 r41）；e5 结果 `first_level_q` 等字段由 E5 直接构造（`rdd_ip_class_result_entry_compose`），**未走 stock `rdpa_ip_class` 的 `_rdpa_egress_tm_*` 校验/映射**。

## 3. 6856→6858 差距（Q5 的迁移视角）

| 项 | 6856 crysister | 6858 stock | 可否复用 |
|---|---|---|---|
| 微码 | 自有 C/汇编（Core0 fastpath + Cores1..7 worker），可改 | 仅二进制 fw_0..fw_4（无源码） | 6856 代码只能做**参考/模板**；ISA 同族（`rnr-asm.py` 反汇编 6858 fw 成功）但表地址/寄存器/任务号不同 |
| 出口 | Core0 直发 `bb_msg cmd=0x01`（或 Core1 TX ring） | fw4 不直发；经 dispatcher/reorder (`cmd=8`) → QM 队列 → DS_TM (fw0) 发 `cmd=0x01` | 6858 无“fw4 直发”入口；除非自研 fw4 补发，否则必须走 stock 链路 |
| NATC 表/result | 8 tables，result 32B（control bit30 hit，[6]=egress_port） | 2 tables（DS/US），result 64B（control[0:4]+flow_cache_context[4:64]），key 16B | **result 解析/组包不可复用**；NATC 引擎概念相近 |
| 地址/寄存器 | BBH=0x82c00000/SRAM 布局自定；TCAM 2 引擎/512 表；flow2port | QM/BBH_TX/BBH_RX/DISPATCHER 0x82d80000/0x82d90000/… ；RNR core 0x82300000+；NATC 0x834A0000 | 地址全不同 |
| 多核/任务 | Core0+Core1..7 固定角色；host 直接用 Core0 寄存器（`UBUS_SLV_ITR` bit0 → GIC_SPI 128） | 16 核 image0..4；任务表 96 项；core0 的寄存器语义（GIC/ITR）与中断分发可参考 M9 经验 | 中断/ITR/UBUS_SLV 机制可借用；核布局不能 |
| 多核/端口 | UNIMAC/2.5G/PON 的 egress 细节 | 6858 的 `BB_ID_TX_XLMAC*`/PON 已在 BB_ID 枚举 | 端口号→BB_ID 映射不同（6856 LAN 0x20+port；6858 LAN 口为偶数 BB_ID 32/34/36/38/40/42/44/52） |
| QM/FPM/SBPM | crysister 自有写表 | stock `drv_qm/drv_fpm/drv_sbpm` + `data_path_init` | 6856 寄存器级代码不可用 |

**结论**：6856 代码的**可复用资产是“方法”**（flow→NATC key/result 组包、fastpath 改包/出口的零拷贝 `dma_wr` 思路、host 对 `TC_SETUP_FT` 的接线、SBPM 回收/节奏），**不是地址/微码本体**。6858 若“保留 stock 微码”，必须顺着 stock 链路（fw4 → reorder → QM → DS_TM）把缺的 host 侧配置/字段补齐；若“自研 6858 微码”，则要重写 6858 的 fw4 动作处理（因为 fw4 是二进制的），风险与工作量见下。

## 4. 对照 stock fw4 卡点：可能性排序与 p222 实验建议（Q4）

### 4.1 关键对位
- crysister 的 `cmd=0x01` 是 **BBH TX 发包**；stock fw4 的 `cmd=0x08` 是 **PD 还给 dispatcher/reorder（重排队/归队）** —— 二者**不是同一层**。因此“fw4 forward 落入 0x263c 公共尾（cmd=7/9/8）却没出口帧”本身不矛盾：**出口要靠后续 QM→DS_TM（fw0）**。p221 的静态判断“faul into 0x263c 公共尾”需要再区分：公共尾是**每条不丢弃的包（含 trap/copy/reprocess）都会走的收尾**，还是**forward 专属出口**。
- [已确认] fw4 `0x0398`（reprocess）与 `0x049c`（mcast）构造了带 `first_level_q=QM queue` 的 processing TX desc 并发 cmd=8；而**普通 forward** 在 `0x2380` 处读 `classification_results[2]`（`ld.h [r16+364]`? `r16+368`），`0x2674 ext r8,r30,8,8; cmpi 1` → `0x278c`（“send”路径）vs `0x2380`；`0x278c` 分支才是转发/发送相关，需 p222 用 trace（p100/p214 已有 `task_pc` 异步采样法）确认 E5 forward 包实际落在哪个分支。
- **最可能缺失（按可能性）**：
  1. **[推断] fw4 的 hit/forward 分支判定失败**：E5 的 result 在 `actions_vector=0/fwd_action=0` 下被 stock 语义视为 forward，但 fw4 可能要求 `actions_vector` 里有有效 action bit 或 `service_queue_mode_miss_union`/`cpu_reason` 等字段与 host 写的 `trap_reason` 语义不匹配 → 落到“未定义（udef_0）”异常并送入 CPU trap（r56 = 0x38+0）。p221 里 forward/drop 命中后**没有任何出口帧也没有 r2/r16 计数**，与“命中后走了异常分支”一致。
  2. **[推断] forward 目标队列推导链缺失/不匹配**：`tx_flow` → `TX_FLOW[0x100|tx_flow]` → qos table ptr → `TC_TO_QUEUE[tc]` → QM 队列 → `first_level_q`。M8 在 `tx_qos_map=1` 时确实配了这些，但 E5 的 `qos_method=0`/`traffic_class=0` 走的是 **pbit 或 tc 查表**路径；`ridd` 端 `TC_TO_QUEUE` 的字节值 = `byte_queue = qm_q - ds_start`。若 fw4 用 `tc`/pbit 选择表项时发现 `qos_table_ptr=64(未分配)` 或 `qm_q` 无效，则可能走陷阱。E5 的 `tx_flow` 在 knob 试验里被改过，但**那些 knob 试验重加后 hit=0**（p208-knob-*-post 日志全部 hit=0），所以**knob 矩阵实际上未验证过 forward 路径**（重要修正，见 `M8-hwaccel-e5-results.md` §10.5）。
  3. **[推断] dispatcher/reorder 的 QM 归队链路/credit** 缺失：若 fw4 在 forward 分支确实发了 `cmd=8` 且带着 `first_level_q=qm_q`，但 reorder 的 `Q_DEST/VQ_EN/CRDT_CFG/MASK_*` 与 `QM_RNR_GRID` 交互没配好（M8 走的是自研 `data_path_init`，与 stock 一致但未验证 `rnr_group`/VIQ 在 M8 的生效情况），包会在 reorder/QM 侧静默丢弃。
  4. **[推断] BBH_TX LAN 口未配置/未启**：M8 host TX 只走了 `QM_QUEUE_CPU_TX_EGRESS` 队列路径，并不证明 DS_TM 的 8 个 LAN 线程（`tx_task`）与 BBH_TX 正常；但 `rdd_basic_scheduler_cfg/queue_cfg` 已配 port 0..4。
- **p222 最小单变量实验建议**（只读观察+单参数）：
  1. **trace 确认分支**：沿用 p100/p214 的 `task_pc` 异步 trace，或 fw4 无侵入方式：对 E5 单条 flow 命中前后采样各 core4..15 的 `task_pc`（看是否停在 `0x263c/0x278c/0x2380`），并对 `r16+368`(classification_results[2])、`r16+336/342/343`(resolution ctx) 做读取（通过 p201 的 `xrdp_m3_diag_*` 或新增只读 debugfs，不改代码则用现成 `m2_diag` 的 dump）。
  2. **检查 `PROCESSING` 的 `classification_results[2]`/`resolution_context` 实际值**：比较 E5（host 手工 compose）与 stock `rdpa_ip_class`（通过 `rdpa` 路径下发一条 flow，若 M8 目前没调 stock flow API，至少用只读 `bdmfmon` 查看 `rdd_shell` 的 flow 配置与 qos 表）。
  3. **看 TX_FLOW/TC_TO_QUEUE 实际内容**：读 `IMAGE_4 TX_FLOW 0x2200+tx_flow`（tx_flow=2 → 0x2202 及 0x102 两处）、`TC_TO_QUEUE 0x1400` 表项、`qos_table_ptr` 值；确认 E5 的 `tx_flow=2`（不是 `0x100|vport`）在 fw4 的 `0x2200+tx_flow` 索引下是否命中有效项。**特别检查**：M8 `tx_port setup` 用 `tx_flow=0x100|(port+1)`（0x101/0x102/0x105）enable TX_FLOW；而 fw4 `resolution_context.tx_flow` 是 8 位（E5 写 2），所以 `fw4` 读 `TX_FLOW[2]`（=0x2202，不是 0x102 项！）。若 stock 也这么写，则 `TX_FLOW` 的索引约定在 6858 是 **0..255 低 8 位**（高低两半可能一回事：`RDD_TX_FLOW_TABLE_SIZE 0x140=320`，索引 0x100|vport 与 vport 可能是同一逻辑项的不同表达？需核对 `PORT_OR_WAN_FLOW_TO_TX_FLOW`）。**这是 p222 的首要核验点**：E5/p221 的 `tx_flow=2` 与 M8 host 配的 `TX_FLOW[0x102]` 是否对应同一项（fw4 用 8 位 tx_flow 索引 0x2200 表 → 读 0x2202）。
  4. **命中后 `bb_msg cmd=8` 观测**：用石厂已有 p213 的 `bb_msg` 监控/`DSPTCHR QDES` 计数，确认 E5 forward 命中后 reorder 是否收到 cmd=8、`serial_num` 与 `first_level_q` 值；再对照 DS_TM PD FIFO 状态。
  5. **DS_TM (fw0) 侧**：对 core0 采 `task_pc`，看 `tx_task`(0x178) 是否被唤醒；读 `DS_TM_PD_FIFO_TABLE` 与 `DS_TM_BBH_QUEUE_TABLE` 是否有该 qm_q 的入队。

### 4.2 收藏结论（给 p222 的优先级）
优先验证 **`tx_flow` 索引宽度/映射**（若 fw4 读 `TX_FLOW[2]` 而 M8 配 `TX_FLOW[0x102]`，则 forward 必然查不到有效表 → 走异常/丢弃），其次验证 **`actions_vector`/`fwd_action` 在 fw4 的判定语义**，再次才是 reorder/QM/DS_TM 链路。

## 5. 对 M8 的可行路线与未知点

### 5.1 两条路线

- **路线 A（推荐，风险可控）：保留 stock fw，补齐 host 侧“forward 出站”所需配置/字段**
  - 目标：让 E5/p221 的单条 NATC flow 从 fw4 forward 分支正确进入 reorder→QM(DS 队列)→DS_TM(fw0)→BBH_TX。
  - 步骤（只读+小改 host 配置）：
    1. 按 §4 验证 `tx_flow` 索引（8-bit vs `0x100|vport`）与 `TX_FLOW`/`TC_TO_QUEUE` 实际表项；必要时把 host 配表改成 fw4 期望的 8-bit tx_flow（或在 E5 里用 `tx_flow=port+1` 而非 `0x100|…` 做对照——注意 `xrdp_m3_m2_e5_compose` 用 `tx_flow=(u8)eff`，host TX setup 用 `0x100|vport`，二者可能先天不一致）。
    2. 核对 `actions_vector`/`fwd_action`/`trap_reason`/`service_queue` 与 stock `rdpa_ip_class.c` 的语义（`rdpa_fc_action_forward` 表示“禁用 forward”），确保 host 构造的 result 与 stock 读回逻辑一致。
    3. 核对 reorder → QM 的表（`VQ_EN/Q_DEST/CRDT_CFG/MASK_*`、`rnr_group0` 与 `QM_RNR_GRID`），以及 `dispatcher_reorder_queues_init/tasks_to_rg_init/free_linked_list_init` 是否在 M8 的 `data_path_init` 中被调用（`port/xrdp/gen-src/rdp_subsystem/data_path_init.c` 已含 `dispatcher_reorder_init`）。
    4. 检查 `rx_dsptchr_done`-类路径（fw4 的 cmd=8）与 `dsptchr_rnr_dsptch_addr`（`PDADD=BASE_ADD + OFFSET_ADDRESS*TASK`）base/offset 是否与 M8 的 runner 内存映射匹配。
  - 优点：不改微码，风险只在 host 表配置；可逐步验证。
  - 未知：fw4 的 forward 判定细节（二进制）、reorder 归队到 QM 的具体硬件路径未从静态完全证实（[未知]）。

- **路线 B（备选，风险高）：自研 6858 Core0/处理核微码，快速路径直发 BBH_TX**
  - 可借鉴 crysister：Core0 直接 `natc_lkp` + 改包 + `bb_msg cmd=0x01`；或为自己写 fw4 等价物在 Core4..15 上直接 `cmd=0x01`。
  - 需要新增的 6858 信息：① 6858 runner ISA 全指令语义（`rnr-asm.py` 尚不完整，op 0x04/0xeb/0x13/0x50/0xa0/0x40 等未验证）；② 6858 的 RNR 寄存器/任务/中断（M9 已有 Core0..15/QM/BBH_TX/SBPM/ITR 经验，可复用）；③ 6858 `BBH_TX` LAN/WAN 的 `RNRCFG_1/2`、`FLOW2PORT`、`Q2RNR` 等表；④ PON 出口表（若是 WAN）；⑤ 内存分配/回收（FPM/SBPM 的 6858 寄存器与带宽，6856 代码属于 6856 芯片地址）。
  - 风险：ISA 不完整、无 6858 微码源码可对照、BBH_TX/DS_TM 与 stock 固件的表共享冲突（自研微码与 stock image0/1/2/3 混用会破坏 QM/调度）、GIC/ITR 归属、调试困难（不能板上迭代很快）；工作量估计 **周~月级**，不建议作为第一步。
  - 折中：保留 stock 所有固件，仅在 **Core4..15 的处理核** 打一个“补丁固件”（若可行），但那仍需 ISA 完整重建与 stock fw4 的替换/共存（stock 固件是整镜像搬运，非可补丁符号），风险仍高。

### 5.2 关键未知点
- [未知] fw4 forward 路径的具体代码位置与判定条件（op 0x04/0xeb 未解码；0x2380/0x263c/0x278c/0x2eec 的语义需 p222 trace）。
- [未知] `TX_FLOW` 的 8-bit (`tx_flow`) 与 `0x100|vport` 索引是否同一项；`RDD_TX_FLOW_TABLE_SIZE=320` 与 `PORT_OR_WAN_FLOW_TO_TX_FLOW` 的高低半边约定。
- [未知] reorder 把 PD 交给 QM 的物理路径（`cmd=8` serial 与 `first_level_q` 如何到 DS_TM）。
- [未知] M8 的 `dispatcher_reorder_init` 是否真正执行成功（有返回值检查/日志）、以及 `rnr_group` 的 base/offset 是否与 M8 自研 `data_path_init` 的 runner 内存基址一致。
- [未知] 6856 `ld.b.alt` 等指令语义（不影响 M8 主路线）。

## 6. 证据索引

| 主题 | 文件:行 | 说明 |
|---|---|---|
| crysister fastpath 出口 | `vendor/crysister/bcm685xx-packages/bcm6856-rnr-offload/runner/rnr_natc_fastpath.S:1401-1640` | `fp_l2_dma_wb`(1401)、`fp_tx_emit`(1422)、`fp_tx_emit_direct`(1479)、`fp_tx_direct_wan`(1525)、`fp_drain_port`(1569)；`dma_wr.imm ... len=88/56 flags=0x17`；`bb_msg cmd=0x01` |
| crysister worker Role1 | `.../runner/rnr_worker.S:560-740` | `fp_c1_emit_loop` W2/W3/W0_meta/W1、`cmd=0x01`、`0x20|port<<6`、`0x2e|tcont<<6`、free ring、CNPL |
| crysister host_bridge | `.../runner/rnr_host_bridge.S`（头部、`:273-375` tx_ring_drain、`:330-360` rx_dsptchr_done） | host RX/TX ring 0x0800/0x0c00 64×16B、cmd=9/cmd=8、Thr0/Thr1 上下文 |
| crysister load/init | `kmod/bcm6856_xrdp_main.c:460-885` | `bcm6856_xrdp_load_rnr_fw_name` 全流程；`kmod/bcm6856_natc.c:366-400` core0 pause/restore |
| crysister offload 接入 | `kmod/bcm6856_natc.c`（TC_SETUP_FT/flow_cls_offload/NATC/TCAM） | 细节见 `M8-hwaccel-recon-crysister.md` |
| 6858 核→image | `port/rdpa-core/rdd/rdd_map_auto.c:38-42`；`rdd_runner_tasks_auto.c:38-44` | 16 核布局、image0..4 任务名 |
| 6858 DS_TM 线程寄存器 | `port/rdpa-core/rdd/rdd_init.c:236-340`；`rdd_runner_0_labels.h` | LAN0..7→BB_ID_TX_XLMAC*；DS_TM_PD_FIFO/sched/BBH_TABLE |
| 6858 qos mapper | `port/rdpa-core/rdd/rdd_qos_mapper.c:51-135,179+`；`rdd_common.h:38-39` | TX_FLOW[320]、qos ptr、TC/PBIT→QM queue |
| 6858 QM 队列/上下文 | `port/xrdp/gen-src/rdp_subsystem/xrdp_drv_qm_ag.h:666-702`；`rdd_data_structures_auto.h:7749-7775` | QM_QUEUE_* 枚举、`qm_q_context` 无目标字段 |
| 6858 dispatcher/reorder | `port/xrdp/gen-src/rdp_subsystem/rdp_drv_dis_reor.c:39,106,146,210,247`；`xrdp_drv_dsptchr_ag.h`；`data_path_init.c:1309-1600` | VIQ 16..29/group 0..7；`PDADD=BASE+OFFSET*TASK`；无需补表的 API |
| 6858 fw0 (DS_TM) | `/tmp/fw0.dis`（0x0018、0x178-0x394、0x0518）；`rnr_runner_0_labels.h` | 0x0300 `bb_msg cmd=0x01`；cmd 0/2/3/0x0a/0x0d 清单 |
| 6858 fw4 (processing) | `/tmp/fw4.dis`（0x0398-0x04b8、0x12dc-0x14e4、0x17e4-0x18c0、0x2380-0x26f0、0x278c、0x29b4-0x2b18、0x2eec） | `first_level_q=0x10c/0x10a`、`tc_to_queue`、`cmd=9/cmd=8` 公共尾；无 cmd=0x01 |
| 6858 表布局 | `rdd_data_structures_auto.h:5860-5924`(PACKET_BUFFER)、388-425(PROCESSING_TX_DESCRIPTOR)、4432-4453(TX_FLOW)、8723-8756(BBMSG)、8875-8934(BB_ID) | PD/表项/枚举 |
| M8 host 侧 | `port/xrdp/xrdp_m3_probe_main.c:725-727,3002-3062,3064-3180,417-440,2862-2990` | 队列使能、CPU TX、TX 端口 setup、E5 组包 |
| M8 实测 | `docs/plans/M8-hwaccel-p221-results.md`、`M8-hwaccel-e5-results.md:402-424` | TCAM/NATC 命中、trap r56/58/60、无出口帧、knob hit=0 |

> 备注：`/tmp/fw0.dis`、`/tmp/fw4.dis` 是只读反汇编产物（由 `vendor/crysister/.../runner/rnr-asm.py disasm` 生成），非交付物；行号引用以文档中标注的十六进制地址为准。
