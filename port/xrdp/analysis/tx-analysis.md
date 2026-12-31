# BGW320 M7 TX（xrdp_m3_tx_frame / tx_test）离线分析报告

> 任务：task-29（m7-tx-src）；分析者：tx-analyst。只读离线分析：未修改 `port/xrdp` 源码/ko、未占板、未改日志；唯一写入产物为本文件。
> 状态：**final**（2026-12-24 06:53 Asia/Shanghai）。
> 证据等级：**代码/日志确证** > **同源 vendor 对照** > **待上板验证（标 ※）**。

## 0. 结论摘要

1. `drv_qm_cpu_tx(...,257,...)` 返回 `rc=0` **不能证明 QM 收了 PD**：`port/xrdp/gen-src/rdp_subsystem/rdp_drv_qm.h:240-298` 在 BCM6858 下强制 `local_qm_interface=0`，写 3 个 indirect wr_data + 1 个 ctrl 后无条件 `return BDMF_ERR_OK`，无硬件 ack/回读；`p85-m3.txt:693-694` 紧接发送后读回 q257 `total_valid=0/0, dqm_valid=0/0, ne=0`，只能证明“未见 q257 计数”，不能定位是 QM 门铃没生效、还是 PD 从未进入 QM 有效队列。
2. **最高优先级的确定性代码缺陷：probe 的 LPORT bring-up 端口号选错。** 数据面 `port0` 固定映射到 `XLMAC1_0_RGMII`（`rdd_init.c:97-106`、`rx_flow_to_vport[...XLMAC1_0_RGMII]=LAN0` 在 `rdd_init.c:120-136`，实机日志 `p85-m3.txt:152`），而 `XLMAC1_0` 的 LPORT 端口号是 **4**（`xlmac_indirect_access.h:44-52` 与 `BCM6858_A0LPORT_XLMAC_AG.c:8396-8406`：0..3→XLMAC0，4..7→XLMAC1）；但 probe 定义 `XRD_LPORT_PORT_NUM=4`、`XRD_LPORT_PORTS_MASK=0x0f`（`xrdp_m3_probe_main.c:592-593`），只对 LPORT 0..3 执行 `mac_dev_add`/`lport_init_driver`/mtu/enable（`:2842-2965`）。因此 probe 初始化的 `XLMAC0_0..3` 不是 DS `port0` 的出口，`XLMAC1_0` 的 `xlmac_init`（pad/CRC/threshold/soft_reset/模式）与 LPORT 使能从未由 probe 执行；p75 实测 `xlmac[4] rx_max=1518`（未被 probe 的 mtu=1522 改到），`xlmac[0..3]=1522`（`p75-after-cgfix-diag.txt:45-57`）。
3. 其余静态软件链与 vendor 同源且**未发现缺调用**：qm_init 已配置并使能 q257/258 并设 RNR group4/5（`data_path_init.c:2037-2054,2167-2191`）；image_2 thread0/1/2/3/4 上下文与 QM group4/5 的 task=0/1、core2 rnr bb=2 匹配（`rdd_init.c:590-653`）；DS TM q160→basic scheduler0→BBH queue0→`BB_ID_TX_XLMAC1_0_RGMII=40` 表项已写（`rdd_basic_scheduler.c:45-102,130-172`；`rdd_scheduling.c:62-104,231-263`）；dispatcher VIQ19/20 已配（`data_path_init.c:1446-1465`），`rdp_block_enable` 返回 0（`p85-m3.txt` init chain）。
4. **有效 TX 负样本是 p85，不是 p92**：p92 测试时 port0..3 PHY 全 `link=0`（`p92-m3-start.txt:314,388,462,536-544`），pktmon 0 帧无效；p85 在 clkgate 修复后 port0 `link=1 speed=1000 full`（`p85-m3.txt:243,248`），link_cfg rc=0（`:474-479`），`tx_test` 发 3 帧（`:489-490`），而同一时间窗宿主 pktmon 完整捕获到 22 条宿主自己的 ARP 请求、仅见源 MAC `00-E0-1A-5C-24-A6`，**完全无 `02:00:00:00:00:01` 或 board_ip `192.168.1.77`**（`p85-arp-pktmon.txt`，grep `02:00:00:00:00:01`/`Request who-has`；时间窗 15:15:27–15:15:52 覆盖核时间 153.26 的发送）。所以“TX 帧未到达宿主物理口”是实证事实。
5. 最小修复应先用只读诊断确认 `XLMAC1_0/LPORT4` 与宿主 PHY 的对应关系，再改 LPORT 映射；其次补读 QM q257/group4、RNR2 thread0/3、dispatcher task 分配与 DS/BBH 表。不要先改描述符 `abs/sbpm_copy/fpm_fallback`：probe 的 FPM `abs=0` 字段与 vendor `rdd_cpu_tx_set_packet_descriptor` 完全一致（`rdd_cpu_tx.h:84-118`、`rdpa_cpu_ex.c:1476-1610,1666-1696`）。

## 1. QM 257 队列配置与使能（grp4 / CPU_TX_EGRESS）

- 队列号：`QM_QUEUE_CPU_TX_EGRESS=257`、`QM_QUEUE_CPU_TX_INGRESS=258`（`port/xrdp/gen-src/rdd/rdd_data_structures_auto.h:7759` 附近）。
- `qm_init`（`port/xrdp/gen-src/rdp_subsystem/data_path_init.c:1914-2288`）：
  - DS 动态队列 160..255 用 `fpm_ug=FPM_DS_UG`、`copy_to_ddr=DS_DDR_COPY_ENABLE`、`aggregation_disable=DS_AGG_DISABLE` 并 `drv_qm_queue_config`+`drv_qm_queue_enable`（:2021-2029）。
  - 非 CPU_TX_RING 分支中 DS 256.. 队列用 `FPM_ALL_PASS_UG`、`copy_to_ddr=0`、`aggregation_disable=1`，跳过 DROP/CPU_RX 系（256/267/268）后对其余（含 **257/258**）调用 `drv_qm_queue_config`+`drv_qm_queue_enable`（:2037-2054）。`CONFIG_DHD_RUNNER` 被 `port/xrdp/Makefile:8` filter-out，故 DHD 队列不参与。
- QM RNR group4（当前未定义 `CPU_TX_RING`，见 `port/rdpa-core/sdk-flags.mk:30`、`port/xrdp/Makefile:8`）：`data_path_init.c:2167-2191` 设 `start=end=257`、`pd_fifo_base=IMAGE_2_CPU_TX_EGRESS_PD_FIFO_TABLE_ADDRESS>>3=(0x2480>>3)=0x490`、`pd_fifo_size=qm_pd_fifo_size_2`、`upd_fifo_base=IMAGE_2_CPU_TX_EGRESS_UPDATE_FIFO_TABLE_ADDRESS>>3=(0x23c0>>3)=0x478`、`upd_fifo_size=qm_update_fifo_size_8`、`rnr_task=IMAGE_2_CPU_IF_2_CPU_TX_UPDATE_FIFO_EGRESS_THREAD_NUMBER=0`、`rnr_bb_id=get_runner_idx(cpu_tx_runner_image)=2`、`rnr_enable=1`。group5(258) 同型 task=1。
- 实机 p85 读回：`qm grp4 raw@340 rnr=00010002 qcfg=01010101 pdfifo=00002480 upd=000023c0`，grp5 同型（`p85-m3.txt:685-686`），与源码逐字段一致；q257 ctx `raw@c04=0x00000e00`、`cfg rc=0, fpm_ug=3, agg_dis=1, copy_ddr=0, excl=0`（`p85-m3.txt:694`），说明 q257 queue config 已由 qm_init 生效。
- 阈值 vector：`rdd_set_queue_enable`（`port/xrdp/gen-src/rdd/rdd_scheduling.c:215-229`）读写 core2 `RDD_QUEUE_THRESHOLD_VECTOR`（base+0x2340），word=q>>5、bit=q&31；`rdd_init.c:1014-1017` 只置 256/267/268，qm_init 不置 q257 bit。vendor 初始化同样不置 q257（probe 新增 `rdd_set_queue_enable(160,1)` 只影响 q160 bit0）。是否需对 q257 置 bit ※。
- 门铃：`drv_qm_cpu_tx`（`rdp_drv_qm.h:240-298`）对 BCM6858 强制 `local_qm_interface=0`，写 `ag_drv_qm_cpu_pd_indirect_wr_data_set`（4 word）后写 `ag_drv_qm_cpu_indr_port_cpu_pd_indirect_ctrl_set(queue=257, write=1)`；无回读，故 p85 发送后 q257 `total_valid=0` 可能是门铃/入口问题，也可能只是 PD 未进入有效队列或已被立即消费（但 `dqm popped=15` 且 q268 才在动，q257 无消费证据）。

## 2. CPU TX 描述符字段语义（vendor / CFE 对照）

- 结构布局：`RDD_CPU_TX_DESCRIPTOR_DTS` 见 `port/xrdp/gen-src/rdd/rdd_data_structures_auto.h:10685-10767`（小端分支 4×u32=16B）：w0=`abs_data1:22 | first_level_q:9 | valid:1`；w1=`packet_length:14 | abs_data0:18`；w2=`bn1_or_abs2_or_1588:18 | wan_flow_source_port:8 | lan:1 | reserved:1 | do_not_recycle:1 | color:1 | flag_1588:1 | drop:1`；w3=`buffer_number_0_or_abs_0:18 | payload_offset_or_abs_1:11 | abs:1 | target_mem_0:1 | agg_pd:1`。
- probe 填写（`port/xrdp/xrdp_m3_probe_main.c:1485-1527`）：`first_level_q=tx.qm_q=160`；`packet_length=len`；`buffer_number_0=fpm_bn & 0x3ffff`；`payload_offset=0`；`lan=1`；`wan_flow_source_port=port+1=1`；`abs=0`；`do_not_recycle=0`；`target_mem_0=0`；`agg_pd=0`；`bn1_or_abs2_or_1588=0`（sbpm_copy=0/fpm_fallback=0/ssid=0）；`valid=1`（:1504-1515）。按字段顺序，w0 预期 `0xA8000000`、w2 预期 `0x04040000`。
- 与 vendor 正常 FPM 路径完全一致：`rdd_cpu_tx_set_packet_descriptor`（`port/rdpa-core/rdd/rdd_cpu_tx.h:46-118`）在 `abs_flag==0` 分支设 `payload_offset=pbuf->offset`、`buffer_number_0=pbuf->fpm_bn`、`abs=0`、`valid=1`、`target_mem_0=0`、`agg_pd=0`，并在 `bn1_or_abs2_or_1588` 保留 `sbpm_copy/fpm_fallback`（调用者 `rdpa_cpu_ex.c:1682-1693` 的局部 pbuf 未显式赋二者，但 FPM absent 语义由 abs=0 决定）。vendor LAN 下游 `rdpa_cpu_send_pbuf`（`rdpa_cpu_ex.c:1539-1551`）用 `CPU_MAP_DS_INFO_TO_RDD` 把 port0 队列映射成 q160 写入 `first_level_q`，设 `lan=1`、`wan_flow_source_port=rdpa_port_rdpa_if_to_vport(port)=1`。
- 与 CFE 旧路径差异：`vendor/broadcom-sdk/rdp/firmware/cpu/xrdp/rdd_cpu_tx_ring.c:122-164`（仅 `#ifdef CPU_TX_RING`）使用 **`abs=1` + host 物理地址（abs_data0/1）+ `do_not_recycle=1` + `sbpm_copy=1` + lan=1、source_port=0**，不走 FPM；当前 probe/6.18 驱动不是 CPU_TX_RING 路径，不能要求它照搬 abs=1 字段。
- 结论：描述符字段/位序/FPM 语义与当前构建的 vendor FPM 路径一致，**不是首要嫌疑**；但 `sbpm_copy/fpm_fallback` 仅对 abs=0 路径无需置位，需在 R2/R3 排除后做单一变量对照（见 §5）。

## 3. DS TM 出向调度 / BBH 表 / 顺序

- `rdd_basic_scheduler_cfg`（`port/xrdp/gen-src/rdd/rdd_basic_scheduler.c:45-102`）：写 scheduler 的 `FULL_BUDGET_VECTOR`（所有队列预算使能）、`DWRR_OFFSET=0`、`IS_POSITIVE_BUDGET=1`；在 `XRDP_BBH_PER_LAN_PORT` 下写 `RDD_BASIC_SCHEDULER_DESCRIPTOR_BBH_QUEUE = rdpa_emac_to_bb_id_tx[cfg->bbh_queue_index]`。probe 传 `sched=0, bbh_queue_index=0`（`xrdp_m3_probe_main.c:1546-1549`），映射值 `rdpa_emac_to_bb_id_tx[0]=BB_ID_TX_XLMAC1_0_RGMII=40`（`rdd_init.c:97-106`；`rdd_data_structures_auto.h:8911-8919`）。随后 `rdd_ag_ds_tm_bbh_queue_descriptor_set(0,{scheduler_index=0,scheduler_type=BASIC})`（`rdd_basic_scheduler.c:86`），并记 `basic_scheduler_to_bbh_queue[ds][0]=0`。
- `rdd_basic_scheduler_queue_cfg`（`rdd_basic_scheduler.c:130-172`）：`first_queue_index=drv_qm_get_ds_start()=160`；`qm_queue_index=160`→slot 0；`queue_scheduler_index=0`；`quantum=255` 写 `SCHEDULING_QUEUE_TABLE[0].quantum_number`；`bbh_queue_index=basic_scheduler_to_bbh_queue[dir][0]=0`；`block_type=0`；`queue_bit_mask=1`；最后 `rdd_scheduling_scheduler_block_cfg(ds,q=160,&queue_cfg,type=0,dwrr=0,enable=1)`。
- `rdd_scheduling_scheduler_block_cfg`（`port/xrdp/gen-src/rdd/rdd_scheduling.c:231-263`）：q=160 时写 `ag_drv_ds_tm_scheduling_queue_descriptor_set(slot=q-160=0)` 与 `scheduling_queue_table_enable_set(0,1)`；生成实现 `rdd_ag_ds_tm.c:50-61,85-93` 写 `block_type/bbh_queue_index/scheduler_index/queue_bit_mask` 与 ENABLE=1，不覆盖 `bb_destination`。
- BBH queue table：`rdd_bbh_queue_init`（`rdd_scheduling.c:42-109`）写 `DS_TM_BBH_QUEUE_TABLE[0..7].bb_destination` 为 `{40,34,36,38,32,42,44,52}`（**bbh queue index 按 bbh_id 0..7 排列，不是 rdpa port 号**）；port0 对应 entry0→40，与 basic scheduler 的 bbh_queue_index=0 一致。`rdd_ag_ds_tm.c:74-83` 只写 BBH queue descriptor 的 scheduler_index/type 保留 bb_destination=40。
- `rdd_set_queue_enable(160,1)` 写 core2 threshold vector bit160（word5 bit0）。vendor `rdpa_egress_tm_ex.c:1374-1419` 创建 queue 的顺序是 `_rdpa_qm_queue_ctx_set`→`rdd_set_queue_enable(q,1)`→bind scheduler→`drv_qm_queue_config`；probe 在 `tx_setup` 的顺序为 `rdd_set_queue_enable(160,1)`→`rdd_basic_scheduler_cfg`→`rdd_basic_scheduler_queue_cfg`（`xrdp_m3_probe_main.c:1544-1560`），最终表状态相同；但若硬件要求「enable 前先有 queue ctx」，probe 的 q160 ctx 已由 qm_init 预置，因此基本等价（vendor 注释 `rdpa_egress_tm_ex.c:837-838` 明确基础 queue profile 已由 data_path_init 预置）。※上板可重排成 vendor 同序验证。
- 是否需要额外 DS TM 端口/通道/BBH destination 表：当前静态视图已完整：DS q160 ctx（qm_init）、threshold vector bit160、queue descriptor slot0、basic scheduler desc0、BBH_QUEUE_TABLE[0].bb_destination=40；**未见缺失的 DS TM 软件调用**。`rdpa_emac_to_bbh_id_e`（`rdd_init.c:108-117`，emac0→XLMAC0_0_10G）与 `rdpa_emac_to_bb_id_tx`（emac0→XLMAC1_0_RGMII）标签相反，但前者用于 RX/source 路径，TX 走后者；需上板用 DS/BBH 实际计数确认。

## 4. BBH_TX / XLMAC 映射与使能

- BBH 编号：`rdp_platform.h:140-154` `bbh_id 0=XLMAC1_0_RGMII,1=XLMAC0_1_2p5G,2=XLMAC0_2_1G,3=XLMAC0_3_1G,4=XLMAC0_0_10G,5=XLMAC1_1_RGMII,6=XLMAC1_2_RGMII,7=XLMAC1_3_RGMII`。所以 `port0` 的 DS 出口 `BB_ID_TX_XLMAC1_0_RGMII=40` 对应 **BBH0/XLMAC1_0**。
- `bbh_tx_init`（`data_path_init.c:982-1107`）对 bbh0..7 调 `drv_bbh_tx_configuration_set`（`rdp_drv_bbh_tx.c:128-193`），写 mac_type/source id/rnr_cfg/dma/sdma/ddr/pd fifo/queue 相关字段；无独立 `enable` 字段。`rdp_block_enable`（`data_path_init.c:2290-2345`）对 bbh0..7 写：`xlif_rx_if_if_dis_set(idx,0)`、`xlif_tx_if_if_enable_set(idx,0,0)`（disable 位=0，即不禁止）、`xlif_tx_if_urun_port_enable_set(idx,0)`（**enable=0，与 vendor `port/rdpa-core/rdp_subsystem/data_path_init.c:2316-2317` 相同**）、`xlif_tx_if_tx_threshold_set(idx,12)`；对 bbh0..7 写 `bbh_rx_general_configuration_enable_set(idx,1,1)`；再 `dsptchr_reordr_cfg_set(1,1)`、`qm_enable_ctrl` 全 1、`RNR 0..RNR_LAST enable=1`。
- `p85` 实测：`clkgate` 修复覆盖 `bbh_rx/bbh_tx/qm/rnr/dis/psram`（`p85-m3.txt:114-141`），`xlif_rx_if[0..7].if_dis=0`（:492-499）；`rx_flow`/`flow` 证实 port0/XLMAC1_0_RGMII→LAN0 vport1（:150-164）。但 **`xlif_tx_if` 的使能/urun_port_enable/credit 及 `bbh_tx` 数据面是否真的出包未见实机读点**；`rdp_block_enable` 无单独 BBH TX general enable，若 `XLIF_TX_IF.URUN_PORT_ENABLE=0` 实际表示禁止（而非反义）会导致所有 BBH TX 不出包，需上板核对寄存器语义和对照 stock 值。※
- `xlmac` 窗口：`BGW20` 的 `LPORT_XLMAC_ADDRS[8]`（`BCM6858_A0LPORT_XLMAC_AG.c:8396-8406`）+ `xlmac_indirect_access.h:44-52` 表明 **LPORT port_id 0..3=XLMAC0_0..3，4..7=XLMAC1_0..3**；`rdp_platform.h:140-154` 的 `bbh_id=0` 只是 XLMAC1_0，并不代表 LPORT port0。

## 5. XLMAC TX / LPORT 配置与端口错位（首要修复候选）

- 驱动：`lport_drv.c:220-301 xlmac_init` 对每个 `prt_mux_sel[i]!=PORT_UNAVAIL` 的 LPORT i 设 `tx_ctrl.crc_mode=XLMAC_CRC_PERPKT`、`pad_en=1`、`tx_threshold`、`rx_ctrl.strip_crc=0`、`xlmac_mode`、`soft_reset=0`；`mac_drv_lport.c:42-77` init 时 `lport_stats_cfg_set(port_id)`，enable→`lport_set_port_rxtx_enable(port_id,1,1)`（`lport_drv.c:983-995` 写 XLMAC CTRL 的 `rx_en/tx_en`）。
- probe bring-up（`xrdp_m3_probe_main.c:2842-2965`）：`XRD_LPORT_PORT_NUM=4`（:592），`XRD_LPORT_PORTS_MASK=0x0f`（:593），`lport_ports` 默认 0x1（:141），只对 `i=0..3` 且 bit(i) 置位的端口 `mac_dev_add(XRD_MAC_TYPE_LPORT, i, XRD_LPORT_MUX_GPHY=8)`（:2862-2875），随后 `mac_driver_init`、`xrdp_m3_mac_dev_init/eee_set/mtu_set/enable`（:2895-2926）；**没有 i=4**。`lport_ports` 校验也限制 `~0x0f`（:4524-4526）。
- p75（`lport_ports=0xf`，即仅 LPORT0..3）实测：`p75-after-cgfix-diag.txt:45-57` `XLMAC[0..3] ctrl=0x5003(rx_en=1 tx_en=1) rx_max=1522`，**`XLMAC[4] ctrl=0x5003 rx_max=1518`**，`XLMAC[5..7] ctrl=0x5040 rx_en=0 tx_en=0 rx_max=1518`。这证明 probe 的 `xlmac_init`/mtu_set 只作用于 XLMAC0_0..3；**LAN0 数据面出口 XLMAC1_0（=LPORT4）的 tx_ctrl（pad/CRC/threshold）、soft_reset、模式、MTU 均未被 probe 初始化**（ctrl 低位 tx_en=1 是上电/stock 遗留值，不能代替 tx_ctrl 配置）。
- 链路：p85 `PHY port0 addr=1 poll[24] link=1 speed=1000 duplex=full`（`p85-m3.txt:243,248`），`LINKCFG port=0 disable/cfg_set(speed=1000 full)/pause_set/enable rc=0, xlmac_rx_max_size=1522`（:474-479）；但该 PHY/link_cfg 绑定的是 LPORT0（`xrdp_m3_phy_bringup(0)` addr=1，`xrdp_m3_probe_main.c:2680-2684`），并非数据面出口 LPORT4。p92 全部 PHY link=0（`:314,388,462,536-544`），故 p92 的 0 pktmon 无诊断价值；p75-after 的 MIB[0]=12231、MIB[1]=43154，而 MIB[4]=0（`p75-after-cgfix-diag.txt:46-59`），且 p85/p92 的 `lport[1]` 计数都异常地≈42k 而 `lport[0]` TX=0（`p85-m3.txt:710-717`、`p92-m3-start.txt:698-709`），提示 LPORT 端口/PHY/MIB 的编号与宿主物理口对应关系需上板重新标定。※
- 结论：**probe 配置的 LPORT/XLMAC 被错误地限定为 0..3，而数据面 LAN0 用 XLMAC1_0（LPORT4）**。这是已由代码与硬件寄存器读回同时证实的错位；它至少能解释“probe 的 TX/XLMAC 配置没有落到真正的出口 MAC 上”。是否单独造成 0 帧，需做 §7 的最小修复实验确认。

## 6. image_2 线程上下文、QM group4 唤醒与 stock 对照

- 线程号：`rdd_data_structures_auto.h:7821-7840`：thread0=CPU_TX_UPDATE_FIFO_EGRESS、1=CPU_TX_UPDATE_FIFO_INGRESS、2=CPU_RECYCLE、3=CPU_TX_EGRESS、4=CPU_TX_INGRESS。`rdd_init.c:590-653 image_2_context_set` 写入 context[0..4]：thread0 reg12=`(IMAGE_2_CPU_TX_EGRESS_THREAD_NUMBER<<4)+9=0x39`（wake thread3）、reg11=更新 FIFO table、reg10=BB_ID_QM_RNR_GRID、reg9=257；thread3 reg8=PD_FIFO、reg9=`257|((BB_ID_DISPATCHER_REORDER+(DISP_REOR_VIQ_CPU_TX_EGRESS<<6))<<16)`、reg10=`thread3|(credit_table<<16)`，thread1/2/4 为 INGRESS 对应值。函数注释仍写旧线程编号，但宏值正确，不构成 bug。
- dispatcher VIQ：`data_path_init.c:1446-1465` 对 `DISP_REOR_VIQ_CPU_TX_EGRESS`（19）配置 `bb=2`、credit table=`IMAGE_2_CPU_TX_EGRESS_DISPATCHER_CREDIT_TABLE_ADDRESS>>3 | thread3<<12`、`dest_reor`、`delayed`；`DISP_REOR_VIQ_CPU_TX_FORWARD`（20）对应 thread4/ingress 同型。`drv_dis_reor_cfg`（`rdp_drv_dis_reor.c:210-246`）按 `rnr_disp_en_vector` 写地址/池/available tasks；`LEAD_BALANCING_FREE_TASK` 仅 `RDP_SIM && !XRDP_EMULATION` 时 memset 0xFF（:239-243），实机是否需初始化需对照 stock。
- p85 日志：`init chain` 中 `dispatcher_reorder_init`、`runner_init`、`qm_init`、`bbh_tx_init`、`rdp_block_enable` 全部 rc=0；`rnr[2]` post-datapath `global_ctrl=0x01ffe701`（`p85-m3.txt:143-146`），`xrdp_m3` 无 raw RNR2 thread0/3 执行计数日志；p85 结束时同一条 `dqm global pushed=521 popped=15`、q268 `total_valid=508/57286`、`ne/pr=1`，说明 q268 RX 有流量但 popped 极少（p94 另有 popped 冻结在 10 的 RX/DQM pop 阻塞，与 TX 不直接同因）。
- stock 对照（只读 oracle，不等同本 probe 状态）：
  - `p89-stock-qm-trap.txt:7-27`：stock q256/q268 DQM/DQMOL 配置有 ENABLE=1、token 指针前进、QM `en_ctl=0x307`、grp8=`00010e01 010c010b 1480 16c0`，ARP 注入有 eth4 增量；`board-p65oracle2-diag87.txt:95` stock 空闲时 `q257 ctx=0x00000e00 valid=0/0`，与本 probe p85 q257 ctx 值相同（说明 q257 ctx 配置正常，空闲 total_valid=0 不能证明故障）。
  - `board-p36-test.log:1009-1089` stock `bgw-txd` 真实业务：`abs=1`/sysb LAN 帧，`q=192 first=192 lan=1 vport=5`，`doorbell rc=0 done=1`，`dqm257=1(e=0)`、`q257 ne=0 pop=0 full=0`，`submit=286 post_db_bad=0 comp_chg=0`；confirms stock QM257 门铃可被硬件消费，但那是 **abs=1 sysb** 路径，不能直接证明本 probe 的 **abs=0 FPM** 路径。
  - stock 正常 LAN0 也映射 `flow port0/XLMAC1_0_RGMII→LAN0`（p85 日志即来自同一 `rdd_init` 表），但 stock 4.1.45 的 `rdpa_cpu_ex.c:1666-1696 rdpa_cpu_send_raw` 与 probe 一样走 abs=0 FPM，因此字段语义有同源保证；stock 4.1.51 没有“abs=0 FPM 从 q160 发到 XLMAC1_0”的现成成功日志。

## 7. 根因排序（按证据强度）

**R1 — 高：LPORT/XLMAC 端口错位（probe 只初始化 LPORT0..3，而 LAN0 出口是 LPORT4/XLMAC1_0）**
- 证据：`rdd_init.c:97-106`（TX BB 表 port0→XLMAC1_0）、`:120-136`（RX flow→LAN0）、`p85-m3.txt:152`（flow port0/XLMAC1_0→LAN0）；`xlmac_indirect_access.h:44-52` + `BCM6858_A0LPORT_XLMAC_AG.c:8396-8406`（LPORT4 = XLMAC1_0）；`xrdp_m3_probe_main.c:592-593,2842-2965`（仅 0..3）；`p75-after-cgfix-diag.txt:45-57`（xlmac[4] 未获 probe mtu/tx_ctrl 配置）；`p85-arp-pktmon.txt`（link=1 下仍无帧）。
- 说明：该错位足以让 probe 的 TX MAC 初始化落到错误的 MAC；但 XLMAC1_0 的 tx_en 因上电/stock 已为 1，因此仍需实验确认是否单单这一项导致 0 帧。

**R2 — 高：QM q257/RNR2 处理链未消费 PD（门铃写入或 dispatcher/RNR 任务分配未生效）**
- 证据：`rdp_drv_qm.h:240-298`（软件写后无条件 OK，无 ack）；`p85-m3.txt:693-694`（发送后 q257 total_valid/dqm_valid=0、ne=0）；q257 的 threshold vector bit 未置（`rdd_scheduling.c:215-229`、`rdd_init.c:1014-1017`）；`rdp_drv_dis_reor.c:239-243` free_task 仅 RDP_SIM 初始化；目前缺少 RNR2 thread0/thread3 唤醒计数、PD FIFO 0x2480/update FIFO 0x23c0 内容与 dispatcher VIQ19 credit 的实机读点。

**R3 — 中：BBH/XLMAC 使能或 `XLIF_TX_IF` 语义未验证（`urun_port_enable=0`、无独立 BBH_TX enable）**
- 证据：`data_path_init.c:2316-2323`（与 vendor 同，但 `ag_drv_xlif_tx_if_urun_port_enable_set(idx,0)` 把 URUN_PORT_ENABLE 字段写 0；见 `xrdp_drv_xlif_tx_if_ag.c:208-229`）；无独立 BBH TX general enable 调用；DS/BBH 静态表已齐（§3），但缺实机 `xlif_tx_if[0]`、BBH0 TX 计数、XLMAC1_0 TX 计数读数。

**R4 — 中低：宿主物理口/PHY/LPORT 索引映射不清（可能加剧 R1）**
- p85 的 PHY addr1 绑定在 LPORT0，而数据面出口是 LPORT4；p75-after MIB[0]/[1] 有流量而 MIB[4]=0，lport[1] 计数约 42k 但 PHY1 link=0；需确认物理 host 网线插在哪个 XLMAC lane 上，以及 probe 应使用哪个 `rdpa` port/`tx_port`（可能需改 `rdpa_emac_to_bb_id_tx`/flow 选择或换正确物理口）。

**R5 — 低：描述符 abs=0 的细节语义（sbpm_copy/fpm_fallback/FPM pool 位）**
- 字段与 vendor FPM 路径一致（§2），目前无证据要求修改；仅当 R1–R3 排除后再做单变量实验。

## 8. 最小 probe 修改清单（按顺序）

### 8.1 先做只读诊断（不改代码行为；若允许一次最小改 probe 日志，加在 `xrdp_m3_tx_test` 前后）
1. 在 `tx_test` 发送前/后打印：
   - LPORT/XLMAC：`ag_drv_lport_xlmac_ctrl_get(4)`、`ag_drv_lport_xlmac_tx_ctrl_get(4)`、`ag_drv_lport_xlmac_rx_max_size_get(4)`、LPORT4 MIB `lport_stats_get_rx/tx(4)`；与 0..3 对照；`xlmac_rx_max_size_read(4)` 读硬件窗口验证。
   - QM：`ag_drv_qm_q_context_get(257)`（raw@0xc04）、`ag_drv_dqm_dqmol_cfgb_get(257)`、`ag_drv_qm_rnr_group_cfg_get(4)`（raw@0x340）、`ag_drv_qm_total_valid_cnt_get(257*2)`、`ag_drv_qm_is_queue_not_empty_get(257)`/pop_ready/full、`ag_drv_qm_enable_ctrl_get()`。
   - RNR2：`pc_sts`/`wakeup`/`rnr_enable[2]`，context thread0/3 的 reg8/9/10/12/16；PD FIFO 0x2480 和 update FIFO 0x23c0 的 8 word（发送前/后各一次）。
   - dispatcher：VIQ19/20 credit/enable/dest、`dsptchr` 的 `tsk_to_rg`/free_task/rg_available_tasks、RNR2 core 相关位。
   - DS TM/BBH：core2 threshold vector word5（q160 bit0、q257 bit1）、`DS_TM_SCHEDULING_QUEUE_TABLE[0]` 的 enable/descriptor、basic scheduler desc0、`DS_TM_BBH_QUEUE_TABLE[0]=0x...`、BBH0 TX 计数、`xlif_tx_if[0]` 的 IF_ENABLE/URUN_PORT_ENABLE/TX_THRESHOLD 与 out_ctrl。
2. 用 p85/p75 同一物理接线，在 host 端 `pktmon` 抓宿主 Realtek 口（192.168.1.100，ifIndex20），同时确认 host 口链路 UP 与板上 port0 link=1；不要再用 p92（link=0）做判断。

### 8.2 若 §8.1 证实 LPORT 映射错位（R1，首选代码修复）
- 改 `port/xrdp/xrdp_m3_probe_main.c`：
  1. `:592` `XRD_LPORT_PORT_NUM` 4→8（数组 `xrdp_m3_lport_devs`/`xrdp_m3_phys` 同步）；`:593` `XRD_LPORT_PORTS_MASK` 0x0f→0xff；`:141-143` 参数说明 bits 0..7。
  2. 在 `xrdp_m3_lport_bringup()` 对数据面 port0 对应的硬件 LPORT 端口（当前推断 LPORT4=XLMAC1_0）执行 `mac_dev_add(XRD_MAC_TYPE_LPORT, 4, GPHY)`；为保持 PHY addr 关联正确，新增一个显式映射表（逻辑 port→lport 硬件 port；逻辑 0→4），**不要**让 `xrdp_m3_phy_bringup(4)` 盲目用 addr=5：优先保留 `addr=port+1=1` 的 PHY（host 网口 PHY addr1）并通过 `xrdp_m3_lport_link_cfg(逻辑port, dev[4], phy[0])` 把该 PHY 的 speed/duplex 配置到 LPORT4。
  3. 在 `mac_driver_init` 前确保 `lport_init.prt_mux_sel[4]=XRD_LPORT_MUX_GPHY`，使 `xlmac_init` 对 LPORT4 执行 tx_ctrl(pad_en=1/crc_mode=PERPKT/threshold)、soft_reset=0、XLMAC mode 1000M 设置；随后 `mac_dev_init/eee_set/mtu_set(1522)/enable(dev4)`。
  4. 其他端口可按同一映射扩展到 8；`lport_ports` 默认至少包含 bit4（0x10），或新增 `tx_port`→lport 映射，避免把“逻辑 port0”当作“LPORT0”。
  5. 若上板证明宿主实际插在其它 lane（例如 LPORT1/XLMAC0_1），则把映射表改为对应 lane，并同步检查 `tx.qm_q` / DS `bbh_queue_index` 是否仍对应 LAN0 的 DS 表；必须保证「数据面 `rdpa port0`→BBH0→XLMAC1_0」与「被初始化的 LPORT 硬件口=4」一致。

### 8.3 若 §8.1 证实 q257 已收 PD 但 RNR2/dispatcher 不消费（R2）
- 对照 stock 4.1.51 正常业务时读回 `dsptchr` 的 `tsk_to_rg`/free_task 与 RNR2 的 task/credit 值；若 probe 缺 free task list，按 stock 补齐 `tsk_to_rg[0..4]` 与 dispatcher free task 初始化（不要盲写 0xFF）。
- 若 q257 的 `total_valid` 在 doorbell 后仍 0，先试补 `rdd_set_queue_enable(257,1)`（core2 threshold vector word8? 按 `q=(257)` 计算 word=8 bit1，确认 `rdd_scheduling.c` 与 `drv_qm_get_ds_start`；若 vendor 不置则仅作 A/B 实验）并回读 `dqmol_cfgb/qm_enable_ctrl`；仍 0 则核对 4-word descriptor 的字节序（当前 `rddp_drv_qm.h` 的 indirect wr 是否在 BCM6858 需 swab32—见上板读 QM 观察 FIFO 是否变化）。

### 8.4 若 §8.1 显示 q257 正常、RNR2 正常，但 BBH/XLMAC 无 TX（R3）
- 读 `xlif_tx_if[0]` 的 `IF_ENABLE`/`URUN_PORT_ENABLE`/`TX_THRESHOLD`/`OUT_CTRL` 并与 stock 正常值比对；若 `URUN_PORT_ENABLE=0` 实际为禁止，仅把 `rdp_block_enable` 的 `idx=0`（和需要端口）改为 `ag_drv_xlif_tx_if_urun_port_enable_set(idx,1)` 做单点 A/B。
- 读 DS q160 queue descriptor/BBH queue table 0 与 XLMAC1_0 TX 计数；若 `xlmac[4].tx_en=0` 或 `tx_ctrl.pad_en=0/crc_mode!=PERPKT`，即对应 §8.2 的 LPORT4 init 缺失。

### 8.5 仅在 R1–R4 均排除后再试 R5
- 保持 `abs=0` 的前提下，单独尝试 `bn1_or_abs2_or_1588` 的 `sbpm_copy=1` 或 `fpm_fallback=1`（一次一项），或按 CFE abs=1 路径做对照；不要同时改多个字段。

## 9. 上板诊断读点（按 TX 数据流顺序）

| 顺序 | 层 | 读点（函数/宏或地址） | 判据 |
|---|---|---|---|
| 1 | 宿主/PHY | 宿主 Realtek 口 link/ifIndex、pktmon；板 PHY addr1 poll、板上 `LINKCFG port0` | p85 已 link=1；确保抓包覆盖 tx_test 窗口 |
| 2 | LPORT/XLMAC | `ag_drv_lport_xlmac_ctrl_get(4)`、`tx_ctrl_get(4)`、`rx_max_size_get(4)`、MIB[4]、`ag_drv_lport_xlmac_ctrl_get(0)` | LPORT4 是否由 probe 初始化；tx_en/tx_ctrl(pad/CRC/threshold) 是否正确 |
| 3 | QM 入口 | `ag_drv_qm_q_context_get(257)` raw@0xc04、`ag_drv_dqm_dqmol_cfgb_get(257)`、`ag_drv_qm_total_valid_cnt_get(257*2)`、ne/pr/full、`qm_enable_ctrl` | 门铃后 total_valid/ne 是否变化；ctx 是否仍 `0x00000e00` |
| 4 | QM group4 | `ag_drv_qm_rnr_group_cfg_get(4)` raw@0x340、group5 | p85 已知 `rnr=0x00010002`（bb=2,task0,en1）、qcfg `0x01010101` |
| 5 | RNR2 | `rnr[2]` pc/wakeup/enable，context thread0/3 reg8/9/10/12/16，PD FIFO 0x2480/update FIFO 0x23c0 words | 发送后是否出现 PD/更新；thread3 是否被唤醒并消费 |
| 6 | Dispatcher | VIQ19/20 credit/enable/dest、`tsk_to_rg`/free_task、rg 计数 | QM group4 的 rnr bb=2/task0 是否有任务与 credit |
| 7 | DS TM | core2 threshold vector word5 bit0(q160)/bit1(q257)、`DS_TM_SCHEDULING_QUEUE_TABLE[0]` enable/desc、basic sched desc0、`DS_TM_BBH_QUEUE_TABLE[0]` | q160→sched0→BBH queue0(destination 40) 是否一致 |
| 8 | BBH/XLMAC | BBH0 TX 计数、`xlif_tx_if[0]` IF_ENABLE/URUN_PORT_ENABLE/TX_THRESHOLD/OUT_CTRL、XLMAC1_0 TX 计数 | 帧是否到 BBH 并通过 XLIF 到 XLMAC1_0 |
| 9 | LPORT/统计 | `lport_stats_get_rx/tx(4)`（LPORT4）、`(0..3)` 对照 | TX 计数是否增长；核对 MIB 索引与物理口 |

## 10. 关键代码/日志证据索引

- probe TX：`port/xrdp/xrdp_m3_probe_main.c:1485-1527`（tx_frame）、`:1529-1570`（tx_setup）、`:1716-1729`（tx_test 循环/日志）、`:4420-4435`（tx_setup 触发点，约）、`:141-143,592-593`（lport 参数/掩码）、`:2842-2965`（LPORT bring-up）、`:2680-2684`（PHY addr=port+1）、`:4524-4526`（lport_ports 校验）。
- QM：`port/xrdp/gen-src/rdp_subsystem/rdp_drv_qm.h:240-298`（drv_qm_cpu_tx）、`rdp_drv_qm.c:49-120`（queue alloc）、`data_path_init.c:1914-2288`（qm_init，q160/q257 配置与 group4/5）、`rdd_scheduling.c:215-229`（threshold vector）。
- DS TM：`port/xrdp/gen-src/rdd/rdd_basic_scheduler.c:45-102,130-172`；`rdd_scheduling.c:42-109,231-263`；`rdd_ag_ds_tm.c:39-110`；`rdd_data_structures_auto.h:1903-1948,8911-8919,10685-10767`。
- BBH/XLIF：`data_path_init.c:982-1107`（bbh_tx_init）、`:2290-2345`（rdp_block_enable）、`rdp_drv_bbh_tx.c:128-193`、`xrdp_drv_xlif_tx_if_ag.c:208-229`、`rdp_platform.h:140-154`。
- LPORT/XLMAC：`port/drivers/lport/lport_drv.c:220-301,983-995`；`port/drivers/phys/mac_drv_lport.c:42-77`；`port/drivers/lport/lport_stats.c:41-81`；`port/drivers/lport/ag/xlmac_indirect_access.h:44-52`；`port/drivers/lport/ag/BCM6858_A0LPORT_XLMAC_AG.c:8396-8406`；`BCM6858_A0LPORT_MIB_AG.c:47693-47703`。
- 线程/派发：`rdd_init.c:590-653`；`rdd_data_structures_auto.h:7821-7840`；`data_path_init.c:1446-1465`；`rdp_drv_dis_reor.c:39-144,210-246`。
- 描述符：`port/rdpa-core/rdd/rdd_cpu_tx.h:46-118`；`port/rdpa-core/rdpa/rdpa_cpu_ex.c:1476-1610,1666-1696`；`vendor/broadcom-sdk/rdp/firmware/cpu/xrdp/rdd_cpu_tx_ring.c:122-164`。
- 实机日志：
  - `port/owrt-test/logs/p85-m3.txt:3,147,150-164,243,248,474-479,489-490,685-694,710-717`（clkgate 修复+link=1+tx_test+QM/XMAC 诊断）。
  - `port/owrt-test/logs/p85-arp-pktmon.txt`（22 条 host ARP，MAC 00-E0-1A-5C-24-A6，无 02:00:...、无 board_ip；时间覆盖 tx_test）。
  - `port/owrt-test/logs/p75-m3-start.txt:266`（link=1）；`p75-def-flow-logs.txt:58-59`（sent=3/3）；`p75-after-cgfix-diag.txt:45-57`（XLMAC0..3 rx_max=1522、XLMAC4=1518、XLMAC4 tx_en=1）。
  - `port/owrt-test/logs/p92-m3-start.txt:149,314,388,462,536-544,548-549,698-709`（link=0，TX 样本无效；lport 统计异常）；`p92-m3-window.txt:72-85`（旧 timer 数据，仅参考）。
  - `port/owrt-test/m7-host-prep.md:8-16`（物理口/宿主 ifIndex20 Realtek 192.168.1.100）。

## 11. 结论与下一步

- 当前可下结论：**TX 软件配置大部分已与 vendor 同源；但 probe 的 LPORT bring-up 端口范围（0..3）与 LAN0 实际出口 XLMAC1_0（LPORT4）不一致，且 q257/RNR2 消费链与 XLIF TX 使能尚缺实测读点。** p85 证明在 port0 PHY link=1 下 tx_test 仍 0 帧，故问题在数据面而非抓包缺失；p92 的负结果因 link=0 作废。
- 下一步最小动作：按 §8.1 加一次性只读诊断 → 若确认 LPORT4/XLMAC1_0 未初始化，按 §8.2 做最小端口映射修复并复测 p85 同条件；随后按 §8.3/§8.4 依次查 q257 doorbell/RNR2 与 XLIF TX 使能。
- 本报告未改动任何源码/ko/日志，仅写入 `port/xrdp/analysis/tx-analysis.md`。
