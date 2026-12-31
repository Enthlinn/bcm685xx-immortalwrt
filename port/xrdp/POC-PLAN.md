# BGW320-505 XRDP（GPL 数据面子集）最小可行性 POC 计划

- 归属：tree-087fb5057bdb2b9c / task m4-wired-poc；起草：wired-poc-plan；性质：只读分析，本文不含执行结果。
- 依据：port/enet/UNIMAC-FEASIBILITY.md；vendor 4.1.45 源码；port/rdpa-core、port/support、port/bdmf、port/drivers/compat-include 现状；6.18 日志 port/owrt-test/logs/。
- 约定：路径相对 /home/enthlinn/BGW320；行号以当前工作区为准。

## 0. 结论先行

1. **GPL 子集可独立成模块（离线编译高把握）**：现有 149 个 GPL .o（rdd 41 + rdp_subsystem 108，已去专有 ru.o）。以 data_path_init/rdd_init/rdd_cpu_rx/rdd_bridge/rdp_cpu_ring/rdd_ag_cpu_rx 为根求符号闭包得 **107 个 .o**（rdd 24 + rdp_subsystem 83），排除 11 个 DHD/shell/sim/spdsvc 对象，剩 31 个闭包外对象。闭包对外未定义符号共 **66 个**：Linux 内核 26、bdmf 16（bdmf_probe.ko 已导出）、bcm_support_probe/bdmf_probe 已导出 10、专有 rdpa 9、g_rdd_trace 1、DHD/shell 宏保护 4（去宏即消失）。需要自写的专有桩最小为 **10 个符号**（见 §1.3）。
2. **许可证澄清**：rdd.h:36/rdd_defs.h:33 的 rdpa_types.h 解析到 vendor/broadcom-sdk/rdp/projects/PON_6858/target/rdpa_gpl/rdpa_types.h:1-27（DUAL/GPL），不是专有头；FEASIBILITY §0/§3.2 把它列为 proprietary 不准确。仍为专有且被保留闭包引用的是 rdp_subsystem/data_path_init.h（仅 data_path_init.c:51、rdp_drv_fpm.c:40 include）及 data_path_init.h 内嵌的 data_path_init_basic.h（宏/typedef/原型，:60-236）；drv_shell.h 随 drv_shell.c 一起排除。
3. **第一里程碑 2–3 天现实边界**：「6.18 编出零未定义符号的独立 .ko，insmod 后 init/probe 不 panic、不依赖闭源 rdpa，打印 XRDP 可验证硬件状态」**现实**（约 1.5–2.5 人日）。但「打印 XRDP 硬件 revision」**不现实**：GPL 头与 XRDP_*_AG/rdd_data_structures_auto 中无芯片 revision 寄存器宏（rdpa/rdp_version.h 是专有软件版本头）。M1 应以 PMBM 上电状态、get_rdp_freq()、fpm_pool/rnr_tbls 保留内存、PMB/PLL 读回、RNR context 写入后回读作为硬件活证据；真实 chip revision 需 4.1 板端 dump 反推或查 TRM。
4. **完整 data_path_init() 不放进 M1 默认路径**：它会写 UBUS decode 窗口、PMBM/QM/BBH/FPM/RNR 与 Runner 固件，与 CFE/原厂 4.1/现有 rdpa_core_probe 的既初始化状态幂等性未证（§4.3）。M1 用只读探测；完整初始化放 `enable_datapath=1` 模块参数后，作为 M2 在受控内存启动镜像上验证。
5. **测试前提**：POC 模块与现有 port/rdpa-core/rdpa_core_probe.ko（15.5 MB，已内嵌同一批 GPL .o 且含专有 rdpa）存在重复符号/重复初始化，加载 POC 前必须确认 rdpa_core_probe 未加载（p55 当前日志显示仍加载，见 §3.4）。

## 1. 最小 GPL 对象/模块清单

### 1.1 编译宏与头文件基线（复用现有资产，不改源码）

- 宏/包含：复用 port/rdpa-core/sdk-flags.mk（SDK=/home/enthlinn/BGW320/vendor/broadcom-sdk，PROJ=$SDK/rdp/projects/PON_6858；-DBCM6858 -DCONFIG_BCM96858=1 -DXRDP -DEPON -DCONFIG_BCM_UBUS_DECODE_REMAP -DCONFIG_BCM_GLB_COHERENCY -DCONFIG_BCM_FPM_COHERENCY_EXCLUDE -DINGRESS_FILTERS 等）与强制兼容头 port/drivers/compat-include/linux/bcm_6_18_compat.h（SPDX GPL-2.0，-include 注入）。
- POC 相对现有 rdpa-core 构建**去掉** `-DCONFIG_DHD_RUNNER`、`-DUSE_BDMF_SHELL`（wired-only 裁剪，验证见 §1.2/§1.3）；若首轮求稳可先保留全部宏只加桩，再逐步去宏。
- 该组合已由 port/rdpa-core/rdpa_core_probe.ko 与 port/support/bcm_support_probe.ko 在 6.18 编过，说明 SDK 头/AG 生成代码/内联宏在 6.18 下可编译（本轮禁编译，未重新验证裁剪组合）。

### 1.2 保留对象（107 个，全部 DUAL/GPL；裁剪后需重新跑闭包校验）

- rdd/（24）：rdd_ag_cpu_rx, rdd_ag_ds_tm, rdd_ag_processing, rdd_ag_us_tm, rdd_basic_scheduler, rdd_bridge, rdd_common, rdd_complex_scheduler, rdd_cpu_rx, rdd_crc, rdd_data_structures_auto, rdd_ghost_reporting, rdd_ic_common, rdd_ingress_filter, rdd_init, rdd_ip_class, rdd_iptv, rdd_iptv_processing, rdd_map_auto, rdd_qos_mapper, rdd_scheduling, rdd_tcam_ic, rdd_tunnels_parsing, rdd_tuple_lkp（均 .o）。
- rdp_subsystem/（83）：data_path_init, rdp_common, rdp_cpu_ring, rdp_platform, fw_binary_auto, runner_fw_0..4, predict_runner_fw_0..4；rdp_drv_{bbh_rx,bbh_tx,bkpt,cnpl,cntr,dis_reor,fpm,hash,natc,proj_cntr,qm,rnr,sbpm,tcam}；XRDP_{BBH_RX,BBH_TX,CNPL,DMA,DQM,DSPTCHR,FPM,HASH,NATC,NATC_CFG,NATC_CTRS,NATC_DDR_CFG,NATC_ENG,NATC_INDIR,NATC_KEY_MASK,PSRAM,QM,RNR_CNTXT,RNR_INST,RNR_MEM,RNR_PRED,RNR_QUAD,RNR_REGS,SBPM,TCAM,UBUS_MSTR,UBUS_SLV,XLIF_RX_IF,XLIF_TX_IF}_AG；xrdp_drv_{bbh_rx,bbh_tx,cnpl,dma,dqm,dsptchr,fpm,hash,natc,natc_cfg,natc_ctrs,natc_ddr_cfg,natc_eng,natc_indir,natc_key_mask,qm,rnr_quad,rnr_regs,sbpm,tcam,ubus_mstr,ubus_slv,xlif_rx_if,xlif_tx_if,drivers_common}_ag。
- 说明：runner_fw_0..4 为 Runner 固件数组（fw_binary_auto.h 声明，fw_binary_auto.c:37-47 映射到 16 segments），是硬件 bring-up 必需；rdp_drv_rnr.c:148/:231-233 将其写入 RNR/RU。
- 根入口对应：data_path_init.c:2526 data_path_init()、:2558 data_path_init_basic()；rdd_init.c:970 rdd_data_structures_init()；rdd_cpu_rx.c:69 rdd_ring_init()、:182 rdd_cpu_tc_to_rqx_init()、:315 rdd_cpu_tc_to_rxq_set()；rdd_ag_cpu_rx.c:37 rdd_ag_cpu_rx_cpu_reason_to_tc_set()；rdp_cpu_ring.c:462 rdp_cpu_ring_create_ring_ex()。

### 1.3 排除清单与理由

- **rdpa/ 全部 81 个 .c（proprietary）必须排除**：包括 rdpa_cpu*.c、rdpa_system*.c、rdpa_port*.c、rdpa_dhd_helper.c、bgw_txhold.c（BGW TX 延迟释放）、misc_shell.c、rdp_version.h；它们是闭源 rdpa 实现的来源，且这些符号就是 POC 要替代的胶水。
- **rdp_subsystem/ 专有文件**：ru.c（proprietary，仅 drv_shell.c 引用）、data_path_init.h、data_path_init_basic.h、drv_shell.h（三者无 GPL 许可头）。drv_shell.h 与 ru.c 随 drv_shell.c 排除；data_path_init.h/basic.h 见 §1.5。
- **排除的 11 个 GPL 对象（DHD/shell/sim/spdsvc）**：drv_shell.o、rdd_dhd_helper.o、rdd_dhd_helper_shell.o、rdd_runner_reg_dump.o、rdd_runner_reg_dump_addrs.o、rdd_shell.o、rdd_simulator.o、rdd_spdsvc.o、rdp_cpu_sim.o、rdp_drv_dhd.o、rdp_drv_shell.o。理由：rdp_drv_dhd.c:37-38 引用专有 flow_ring_format/llcsnap_enable；rdd_shell.c:46 引入 DHD；rdd_shell.c:69 定义 g_rdd_trace（排除后需自备定义）；rdp_drv_shell.c:50-109 调专有 rdpa_cpu_tx_disable；dump/sim/spdsvc 属调试或 PON 业务扩展。
- **闭包外 31 个 GPL 对象（首版不编）**：rdd_ag_bridge, rdd_ag_dhd_tx_post, rdd_basic_rate_limiter, rdd_complex_rate_limiter, rdd_dscp_to_pbit, rdd_mirroring, rdd_overall_rate_limiter, rdd_runner_tasks_auto, rdd_wlan_mcast, rdd_wlan_mcast_common；XRDP_AG, XRDP_BAC_IF_AG, XRDP_DEBUG_BUS_AG, XRDP_XLIF_EEE_AG, XRDP_XLIF_RX_FLOW_CONTROL_AG, XRDP_XLIF_TX_FLOW_CONTROL_AG, rdp_drv_bac_if, rdp_drv_dma, rdp_drv_dqm, rdp_drv_policer, rdp_drv_psram, rdp_drv_system, xrdp_drv_bac_if_ag, xrdp_drv_psram_ag, xrdp_drv_rnr_cntxt_ag, xrdp_drv_rnr_inst_ag, xrdp_drv_rnr_mem_ag, xrdp_drv_rnr_pred_ag, xrdp_drv_xlif_eee_ag, xrdp_drv_xlif_rx_flow_control_ag, xrdp_drv_xlif_tx_flow_control_ag。注意：裁剪宏后部分间接依赖可能变化，M1 编译时用同一闭包脚本复核。

### 1.4 init/probe 对 rdpa_* 的引用与 6.18 依赖

- data_path_init.c:118-119 声明 `rdpa_wan_speed_get()`/`rdpa_is_epon_ae_mode()`，仅在 :1842/:1870 的 EPON AE 分支调用：wired POC 不启用 EPON AE，桩返回 0/默认速率即可。
- rdp_cpu_ring.c:629 声明、:674 调用 `rdpa_port_vport_to_rdpa_if(rdd_vport_id_t)`；:1184 调 `rdpa_cpu_rx_dump_packet()`（专有 rdp_packet_dump）：仅诊断/取包打印路径，M1 用无操作/简单 printk 桩。
- rdp_cpu_ring.c:971-979 为 BGW 自加 TX hold 路径引用专有 bgw_txhold.c 的 `bgw_tx_hdelay_us`/`bgw_txd`/`bgw_txs`/`bgw_txhold()`/`bgw_txd_complete()`；默认全 0，:1065-1066、:1072 不会进入延时逻辑，置 0 + 空桩即可。
- `rdd_make_shell_commands`（rdd_init.c:1069-1071，`#ifdef USE_BDMF_SHELL`）、`rdd_dhd_helper_fpm_thresholds_set`（data_path_init.c:2638，在 :2571 `#if defined(CONFIG_DHD_RUNNER) && !defined(_CFE_)` 的 set_fpm_budget 内）、`rdd_dhd_hw_cfg`（rdd_init.c:993-995）、`rdp_drv_dhd_skb_fifo_tbl_init`（rdd_init.c:983-985）：去宏后应全部消失，无需桩；M1 编译时以 modpost 为准。
- 依赖分类（闭包 66 个未定义符号）：
  - Linux 内核（26）：dma_alloc_attrs/dma_free_attrs/dma_map_page_attrs（rdp_mm 分配）、kmem_cache_*、__kmalloc_cache_noprof、memcpy_fromio/toio/memset_io、queued_spin_lock_slowpath、kimage_voffset/memstart_addr（arm64 virt/phys 宏）、_printk 等；均由 6.18 内核提供（现有模块已链接通过）。
  - bdmf/bdmfmon（16）：bdmf_alloc/free/print/trace/session_print/session_hexdump/strerror/strhex/global_trace_level、bdmfmon_cmd_add/dir_add/dir_find/enum_bool_table/enum_parm_stringval/find_named_parm/token_destroy；port/bdmf/Module.symvers 与 bdmf_probe.mod.c 显示 bdmf_probe.ko 已全部导出（“bdmf_free/global_trace_level/session_hexdump”见 Module.symvers:76,85,90；bdmfmon_* 见 :130-145）。
  - support/bdmf 导出（10）：BcmMemReserveGetByName（port/support/bcm_misc_compat.c:18-51）、xrdp_virt2phys（bcm_ru_map.c:86-94）、BcmMemReserveGetByName/log2_32/g_board_size_power_of_2（bcm_ubus_credits.c:68,80,200-252）、gbpm_alloc_mult_buf/gbpm_free_buf、rdp_dummy_dev、fkb_free/dev_kfree_skb_thread（compat_shims.c）、sysb_recycle_to_feed_cb（bdmf_probe.mod.c:138）；由 bcm_support_probe.ko + bdmf_probe.ko 提供，或不链接它们时写 GPL 薄桩。
  - 专有 rdpa（9）+ g_rdd_trace（1）：见下表，为 M1 自写桩的全部对象。

| 符号 | 引用点 | M1 最小桩/替代 |
| --- | --- | --- |
| bgw_tx_hdelay_us / bgw_txd / bgw_txs | rdp_cpu_ring.c:971-979,1065-1072 | 定义全局 int = 0 |
| bgw_txhold(void *sysb) | rdp_cpu_ring.c:979,1072 | `return 0;`（不挂起） |
| bgw_txd_complete(void *sysb) | rdp_cpu_ring.c:973,1066 | 空桩 |
| rdpa_wan_speed_get(rdpa_if) | data_path_init.c:118,1842 | 返回 rdpa_speed_1000（wired；EPON AE 不启用） |
| rdpa_is_epon_ae_mode(void) | data_path_init.c:119,1870 | 返回 0（false） |
| rdpa_port_vport_to_rdpa_if(rdd_vport_id_t) | rdp_cpu_ring.c:629,674 | 按 vport 返回 rdpa_if（至少不崩溃；查包路径可先返回 rdpa_if_none） |
| rdpa_cpu_rx_dump_packet(...) | rdp_cpu_ring.c:1184 | 空桩或 6.18 printk 限速 hexdump |
| g_rdd_trace | rdd_defs.h:440；定义原在 rdd_shell.c:69 | 定义 `uint32_t g_rdd_trace = 0;` |

### 1.5 专有头 data_path_init.h 的处理（需主代理决策）

- 现状：保留闭包中仅 data_path_init.c:51 与 rdp_drv_fpm.c:40 include 专有 data_path_init.h；该头 :60-236 全是宏常量（FPM/DISPL/BBH 阈值/UBUS_SLV_VPB_BASE_ADDR 0x82d00000、UBUS_SLV_APB_BASE_ADDR 0x82e00000、XRDP_UBUS_SLAVE_IDX 0x14、QM 常量等）、5 个 typedef 与 3 个函数原型（data_path_init_fiber/data_path_init_gbe/set_fpm_budget），不含实现。
- 选项 A（最快）：POC 构建时把 vendor/rdpa-core 的专有头路径仅作 -I 引用、不复制进 port/xrdp、不随模块/仓库分发（模块产物仍按 DUAL/GPL 提供）；风险最小但依赖本地 vendor 树。
- 选项 B（可分发）：在 port/xrdp/include 写 clean-room 兼容头，只声明用到的宏/typedef/原型，不复制 Broadcom 注释与原文；需核对这些宏是否为接口事实。推荐 A 用于 M1，B 作为清理项并请 lead/许可口径确认。

## 2. CPU ring / trap 参数：静态可得 vs 必须 4.1 dump

### 2.1 可静态得出（GPL 源码/现有 6.18 资产）

- **dpi_params 默认值来源**：专有参考 rdpa/rdpa_system.c:98-124、rdpa_system_ex.c:263-266、rdpa_system_hw_cfg.c:180-330；GPL 结构体 dpi_params_t 定义 port/rdpa-core/rdp_subsystem/rdp_common.h:119-142（字段 mtu_size、headroom_size、bcmsw_tag、rdp_ddr_rnr_tables_base、rdp_ddr_pkt_base_virt、enabled_port_map、runner_freq、fpm_buf_size、xfi_port、bbh_id_gbe_wan、qm 队列数、iptv/arl_table_size）。
- **FPM**：port/patches/0007-dts-reserved-memory-legacy-6.18.69.patch:54-63 给出 DT 节点 dt_reserved_fpm_pool（0x38000000 起 128 MiB，见 FEASIBILITY）；按 rdpa_system_hw_cfg.c:180-240 逻辑，pool≥128 MiB 时若 MTU 先选 256B 则提升为 2 KiB token（fpm_buf_size）；实际 value 必须与 4.1 dump/DT 对齐。fpm_buf_size 受 RDPA_MTU 约束，M1 直接读 DT 节点并打印。
- **xfi_port**：bcm_misc_xfi_port_get()（6.18 port/support/bcm_misc_compat.c:54-70，already exported），静态可调用；返回值（rdpa_emac0..）仍需板端确认。
- **QM 队列数**：rdd_data_structures_auto.h:7755-7760 给默认值 DS=96、US=128、service 队列、CPU_RX=256、CPU_TX_EGRESS=257、CPU_TX_INGRESS=258；6858 的 iptv/arl 表固定 hash_max_256_entries_per_engine（rdpa_system_hw_cfg.c:242-330）。
- **表写入原语（GPL 均有）**：reason→TC：rdd_ag_cpu_rx.c:37 rdd_ag_cpu_rx_cpu_reason_to_tc_set(entry, tc)，表大小 RDD_CPU_REASON_TO_TC_SIZE=64（rdd_data_structures_auto.h:3923），地址表见 rdd_runner_defs_auto.h:477-481（RDD_CPU_REASON_TO_TC_ADDRESS_ARR 0x1840，64B）；TC→RXQ：rdd_cpu_rx.c:182 rdd_cpu_tc_to_rqx_init()、:315 rdd_cpu_tc_to_rxq_set(port,tc,rxq)（按 port*RDPA_CPU_TC_NUM+tc 写，TC_NUM=8，rdpa_cpu_basic.h:145）；异常表 :322；vport→cpu_obj：:195 init、:330 set（RDD_VPORT_TO_CPU_OBJ_SIZE=40，rdd_data_structures_auto.h:3971）。
- **DA/SA miss→trap**：rdd_bridge.c:91-107 rdd_bridge_ports_init() 对 RDD_VPORT_CFG_TABLE_SIZE 个 vport 全设 SA/DA miss action=ACTION_TRAP、lookup enable=1、ingress_filter_profile=0x3f；作为默认 CPU trap 通路静态可用。
- **Ring 数量/大小/描述符**：RDD ring 共 19 个：DATA ring 0..15（RDD_CPU_RING_DESCRIPTORS_TABLE_SIZE=16，rdd_data_structures_auto.h:4092；rdd_cpu_rx.h:47-56），FEED=16、FEED_RECYCLE=17、TX_RECYCLE=18。描述符大小：CPU_RX_DESCRIPTOR=4 words=16B、CPU_FEED_DESCRIPTOR=2 words=8B、CPU_RECYCLE_DESCRIPTOR=2 words=8B（rdp_cpu_ring_defs.h）；默认数据 ring 深度 DEF_DATA_RING_SIZE=1024（rdp_cpu_ring.h:77-86），上限 RDPA_CPU_QUEUE_MAX_SIZE=1024（vendor/.../rdpa_gpl/include/rdpa_cpu.h:222，rdp_cpu_ring.c:402 shell 范围），队列 size 须 32 的倍数（rdpa_cpu_ex.c:2214 附近）；每 host port 最多 RDPA_CPU_MAX_QUEUES=8（rdpa_cpu_basic.h:138）。
- **h2d/d2h 方向语义**：CPU_FEED ring=host→Runner（h2d，喂 buffer 给 RNR）；CPU_RX(DATA) ring=Runner→host（d2h，trap 上送包），配套 FEED_RECYCLE 回收 buffer 回 feed、TX_RECYCLE 回收 TX buffer。ring 寄存器写入序列：rdd_cpu_rx.c:69 rdd_ring_init()（DATA: READ/WRITE_IDX=0、SIZE_OF_ENTRY、NUMBER_OF_ENTRIES=(n+31)>>5、IRQ、BASE_ADDR low/high；FEED: read=0、write_idx_init、entries=(n+31)>>6、irq、threshold；RECYCLE: 额外 index_addr 表与 coalescing=256/500）；host 侧创建：rdp_cpu_ring.c:462-610（non-cached 分配、RW_INDEX_SIZE*2、databuf_alloc/free=rdp_databuf_alloc/free 与 rdp_packet_dump）。
- **vport/EMAC/BBH 静态映射（GPL rdd_init.c）**：:90-96 RX XLMAC 顺序、:97-105 rdpa_emac_to_bb_id_tx[8]、:107-116 rdpa_emac_to_bbh_id_e[8]、:120-135 rx_flow_to_vport（WAN flows→RDD_WAN0_VPORT；LAN0..6→RDD_LAN0..6_VPORT；CPU0..2→RDD_CPU0..2_VPORT）、:171-181 bbh_id_to_rdpa_emac[9] = {emac4, emac1, emac2, emac3, emac0, emac5, emac6, emac7, none}；vport 枚举 rdd/rdd_runner_proj_defs.h:50-63（WAN0=RDD_VPORT_ID_0，LAN0=RDD_VPORT_ID_1，CPU0=(RDD_LAN_VPORT_LAST+1)）。注意：数组序号到 BGW320 物理口（WAN/XFI、LAN 2.5G/1G）的对应仍要板端确认。
- **寄存器基址与 AG 映射**：LPORT `0x80138000`/size `0x6000`、XRDP `0x82000000`/size `0xE51000`、UBUS_MAPPED_XRDP `0x834d4000`，中断 queue0..31 = phys 160..191、LPORT INTR 0/1 = 60/58（port/enet/UNIMAC-FEASIBILITY.md:34,38-39,57）；XRDP 内部寄存器偏移/域定义在 GPL 的 port/rdpa-core/rdp_subsystem/XRDP_*_AG.h、xrdp_drv_*_ag.h 与 rdd/rdd_data_structures_auto.h、rdd/rdd_runner_defs_auto.h，可静态得出；4.1 实测 virq==phys（p55 日志）到 6.18 中断域映射仍需板端核验。
- **冗余/复位相关**：port/support/bcm_pmc.c:251-288 bcm_pmc_xrdp_init()（PMBM 寄存器 XRDP_PMB_ADDR=0x10c、XRDP_QM=0x10d、RC_QUAD0..3=0x10e..0x111，上电/软复位/token credits 20）与 :364-411 get_rdp_freq()；由 bcm_gbpm_init()（bcm_gbpm.c:420-422）在 support 模块加载时已调用。POC 不得重复 toggle 软复位。
- **UBUS 窗口**：data_path_init.c:2534-2548 在 CONFIG_BCM_UBUS_DECODE_REMAP/CONFIG_BCM_FPM_COHERENCY_EXCLUDE 下配置 DECODE_WIN0（g_board_size_power_of_2, PID_B53, IS_DDR_COHERENT）与 WIN1（fpm_pool phys, log2 size, CACHE_BIT_OFF）；6.18 port/support/bcm_ubus_credits.c:200-252 也有 masters_remap_fpm_pool；两处窗口配置的幂等性必须核对后再跑 data_path_init。

### 2.2 必须从 4.1.51 板端 dump 反推（GPL 源码无常量）

1. **实际 dpi 配置**：4.1 启动后 rdpa_core 使用的 mtu_size/headroom_size/bcmsw_tag/enabled_port_map/xfi_port/bbh_id_gbe_wan/runner_freq/fpm_buf_size/iptv_table_size/arl_table_size，以及实际各 XLMAC 与 WAN/LAN 的绑定（rdpa_system_hw_cfg.c:242-330 在板端配置下算出的结果）。
2. **reason→TC 与 TC→RXQ、vport→cpu_obj 默认表**：GPL 静态默认并不给可用通路——rdpa_system_ex.c:263-266 把 reason→TC 全置 0；rdpa_cpu.c:205-213 把 tc_to_rxq 全置 BDMF_INDEX_UNASSIGNED，需由上层（bcmdhd/bcm_enet/用户态/默认配置）实际写；POC 要确认 4.1 最终生效值（特别是 host rxq 与 RDD ring 映射 rxq_to_rdd_rxq）。
3. **rxq_cfg 实际 ring 大小/数量/中断绑定**：专有 rdpa_cpu_ex.c:87-98,159-179,2158-2214 动态选择 FEED ring 大小（8K/16K/32K，按 gbpm_get_avail_bufs）、最大队列、feeder/WLAN 预留 9 个队列、RDD ring 实际 size_of_entry/irq/write_idx。
4. **XRDP chip/block revision 寄存器**、AG 回读期望值、Runner/RU 固件版本（rdp_version.h 软件版本 2.4.0 不能替代硬件 revision）；PLL/PMBM 实际时钟、每个 quad 的 token/arb/powersave 值。
5. **端口侧参数**：RDD vport cfg 的 SA/DA miss 实际值、LPORT/INTR 路由（FEASIBILITY 的 queue0..31 phys 160..191、LPORT INTR 60/58 只是实测线索，需 dump 确认映射到 POC 的 IRQ 申请）、BBH/XLMAC 队列使能状态、QM 队列基址、FPM pool 起始与大小实际分配。
6. **4.1 模块加载顺序与 initcall**：dhd/bcm_enet/rdpa_core 的依赖关系、rdpa_init 之后哪些表会被 bcm_enet 覆盖（未来 6.18 胶水需按同序接管）。

### 2.3 4.1.51 板端 dump 方法清单（仅列方法，不执行；全部只读、禁止写寄存器/eMMC）

- **A. 基础只读快照（串口/SSH 到 4.1）**：`uname -a`；`dmesg`（rdpa/xrdp/runner/fpm/pmc 关键字）；`lsmod`；`cat /proc/devices`；`cat /proc/iomem`；`cat /proc/device-tree/reserved-memory/*`（或 dtc 反编译 /sys/firmware/devicetree 若存在）；`cat /proc/meminfo`。输出落盘到 port/owrt-test/logs/（仅在主机侧保存；不在板上写 eMMC，可重定向到 tmpfs /tmp）。
- **B. BDMF shell 只读命令（4.1 模块已编入 USE_BDMF_SHELL）**：4.1 bdmf char dev 注册名见 port/bdmf/system/linux/bdmf_chrdev.c:555（register_chrdev_region 名称 bdmf_shell；用户态壳端口见 port/bdmf/shell/）。在 /proc/devices 找主设备号、在 /tmp 建节点，用板端已有 bdmf shell 客户端（若固件自带；不可写 eMMC）连接，**仅执行读命令**：`driver/cpur sar [ring_id]`（列出 ring，rdp_cpu_ring.c:392-408，命令名 sar/vrpd/cras）；`driver/rdd ptl`、`ptal`、`ptil`、`pte`/`ptae`（Runner SRAM 表项，rdd_shell.c:97-135）；`misc mr <addr> <words>`（读 XRDP/PMBM/UBUS/BBL 寄存器与内存，misc_shell.c:1191）；`misc rmd`、`misc rsmd`（Runner 内存/段 dump，misc_shell.c:1209-1210）；如有 rdpa CPU/system 对象 shell 属性，读 cpu 对象 tc_to_rxq/rxq_cfg 与 system 配置。**禁用**：`misc mw`（写内存）、`cras`、`sft/srt`、`sem`、`connect`、`mw` 及任何写操作。
- **C. 若 bdmf shell 不可用**：在 4.1 板上用只读内核接口（/dev/mem + devmem 仅在 CONFIG_STRICT_DEVMEM 允许时，或既有 port/owrt-test/rp4.c、rawprobe.c 的只读变体；先确认工具源码只做读并只映射已确认地址）读取 XRDP 基址 0x82000000..+0xE51000 内关键 AG 寄存器、PMBM 0x80280000+0xc0 步长、UBUS decode 窗口寄存器；优先用 GPL AG 头里的寄存器偏移（port/rdpa-core/rdp_subsystem/xrdp_drv_*_ag.h 与 rdd_*_auto.h），不要盲扫未映射区域（会 abort / 触发总线异常）。
- **D. 对照方法**：把 4.1 dump 与 GPL 静态值逐项列表比对（dpi 字段/表项/ring 配置），确认哪些与静态推导一致；重点验证 FPM 2 KiB、队列 96/128、hash 256、reason→TC 全 0、tc_to_rxq 实际值、interrupt 映射。

## 3. 第一里程碑（2–3 人日）：范围、现实性与编译方案

### 3.1 现实性判断

- 「6.18 下把 GPL 子集编成可加载 .ko、modpost 零未定义、insmod 后 init/probe 不 panic、无闭源 rdpa 依赖、打印 XRDP 可验证硬件日志」：**现实，约 1.5–2.5 人日**（源码已在 port/rdpa-core 编过 6.18、support/bdmf 模块已存在，主要工作是裁剪宏、10 个桩、独立 Makefile、只读 probe）。
- 若要求 M1 就完整执行 data_path_init() 并见到 Runner/数据面初始化成功日志：**2–3 天不现实**；需要 4.1 dump 对照、PMBM/UBUS 幂等性方案与受控启动镜像，属于 M2。
- 因此 M1 验收建议拆成：(a) 离线：`.ko` 产出且 modpost 0 undefined；(b) 板端（受控内存启动镜像）：insmod 成功、dmesg 打印 XRDP 硬件状态、rmmod 干净；(c) 可选 stretch：`enable_datapath=1` 受控尝试。

### 3.2 编译方式（out-of-tree）

- 采用与现有 6.18 板端模块一致的 ImmortalWrt 构建目录/工具链（port/wifi/probe.sh:19-25,86；port/owrt-test/logs/p58-dhd-build.log:1）：
  `KDIR=/home/enthlinn/BGW320/immortalwrt/build_dir/target-aarch64_cortex-a53_musl/linux-bcm6858_generic/linux-6.18.69`
  `STAGING_DIR=/home/enthlinn/BGW320/immortalwrt/staging_dir/target-aarch64_cortex-a53_musl`
  `CROSS_COMPILE=/home/enthlinn/BGW320/immortalwrt/staging_dir/toolchain-aarch64_cortex-a53_gcc-15.3.0_musl/bin/aarch64-openwrt-linux-`
  `make -C $KDIR M=/home/enthlinn/BGW320/port/xrdp STAGING_DIR=$STAGING_DIR ARCH=arm64 CROSS_COMPILE=$CROSS_COMPILE modules -j$(nproc)`。
- 不要把 O=/home/enthlinn/BGW320/port/build-m0（port/m0/build.sh:17-24，glibc 工具链）与 ImmortalWrt 构建混用；若目标板运行的是 m0 内核，则应以实际启动内核的构建目录/工具链为准，确保 vermagic 与已加载模块 ABI 一致。
- 源码组织建议（不改动 port/rdpa-core）：port/xrdp/Makefile 定义 `obj-m := xrdp_poc_probe.o` 与 107 个对象清单；用 prepare 脚本把选定 .c 复制（或生成 hardlink 到构建目录）到 port/xrdp/gen-src/，保留 DUAL/GPL 头；ccflags-y 引用 port/rdpa-core/sdk-flags.mk（去掉 -DCONFIG_DHD_RUNNER/-DUSE_BDMF_SHELL）并加 `-include /home/enthlinn/BGW320/port/drivers/compat-include/linux/bcm_6_18_compat.h`、`-I port/drivers/compat-include`；避免把 kbuild 输出写回 vendor/port/rdpa-core 目录。
- 建议模块名 `xrdp_poc_probe.ko`；导出符号尽量少（仅测试辅助），M1 不声明 `MODULE_LICENSE` 为非 GPL（源码为 DUAL/GPL，模块用 `MODULE_LICENSE("GPL")` 并保留版权头）。

### 3.3 M1 最小桩函数列表（合计 10 个符号 + 可选 bdmf/support 桩）

- 必需（专有 rdpa 符号，见 §1.4 表）：`int bgw_tx_hdelay_us = 0; int bgw_txd = 0; int bgw_txs = 0; int bgw_txhold(void *s){return 0;} void bgw_txd_complete(void *s){}`；`rdpa_speed_type rdpa_wan_speed_get(rdpa_if i){return rdpa_speed_1000;}`；`bdmf_boolean rdpa_is_epon_ae_mode(void){return 0;}`；`rdpa_if rdpa_port_vport_to_rdpa_if(rdd_vport_id_t v)`；`void rdpa_cpu_rx_dump_packet(...)`；`uint32_t g_rdd_trace = 0;`。
- 条件项：去宏后若 modpost 仍报 `rdd_make_shell_commands`/`rdd_dhd_*`/`rdp_drv_dhd_skb_fifo_tbl_init`，分别用返回 0 的 no-op 桩补上；不要反过来保留 DHD/shell 源文件。
- 连接策略：M1a 复用已加载的 bcm_support_probe.ko + bdmf_probe.ko（10+16 符号已导出，零业务风险；注意 p55 日志中 bcmdhd/bcm_enet/rdpa_core_probe 也在用 support，需确认模块依赖与卸载顺序）；M1b 若要单模块自包含，则补 bdmf 16 个打印/分配桩与 support 10 个桩（其中 BcmMemReserveGetByName/xrdp_virt2phys/gbpm 需真实逻辑，工作量约 +1 人日）。
- M1 probe 只读动作建议：打印模块版本/编译器；调用 get_rdp_freq()（bcm_pmc.c:364）并打印；调 BcmMemReserveGetByName("fpm_pool")/rnr_tbls 打印 pa/va/size；读 PMBM PMB/PLL 寄存器与 XRDP 少量只读寄存器确认总线可访问；不注册 IRQ、不申请/使能 ring、不写任何 XRDP/PMBM/UBUS 配置寄存器（除 support 模块已做过的上电）。

### 3.4 M1 三天排程与验收

- D1：生成源清单 + 裁剪宏 + 写 10 个桩 + Makefile；离线 `make modules` 让 modpost 零未定义（先不修功能）。验收：`port/xrdp/xrdp_poc_probe.ko` 存在，`modinfo` 显示 license 与依赖；`nm` 列出桩与关键入口。
- D2：写只读 init/probe 与日志（xrdp-poc: freq/reserved/PMBM/RNR 回读）；本地静态检查无写寄存器路径（grep iowrite/ag_drv_*_set 调用不在 probe 路径）；确认 `rdpa_core_probe` 不在测试镜像中加载（当前 p55 日志 board-p55-dhd-success.txt:14-20 仍加载 rdpa_core_probe）。
- D3：在受控内存启动 6.18 镜像上 insmod/rmmod 验证（需 lead 批准且零 eMMC 写）；记录 dmesg、/proc/iomem、模块引用计数；对比 4.1 待 dump 项清单，产出 M2 输入。
- 验收汇总：modpost 无 undefined；无闭源 rdpa 符号依赖（nm/Module.symvers 审计）；insmod 不 panic、无 oops；rmmod 成功；日志含频率/保留内存/硬件读回；未修改 eMMC/网络/串口配置。

## 4. 风险与 14–25 人日拆分

### 4.1 许可证边界

- DUAL/GPL 头（如 rdd_init.c、rdd_cpu_rx.c、rdp_cpu_ring.c 等）带 Broadcom DUAL/GPL 条款（GPLv2 + 链接例外 + 限制与非 GPL Broadcom 软件合并）；POC 模块保留所有原始版权/许可头、以 GPL 模块发布，不与专有 rdpa_core_probe.ko 链接或合并。
- 不得把 proprietary 的 ru.c、data_path_init.h、data_path_init_basic.h、drv_shell.h 复制进 port/xrdp 分发；data_path_init.h 的本地编译期引用与 clean-room 替代（§1.5）需 lead/法务定调。
- 现有 port/rdpa-core/rdpa_core_probe.ko 已把 GPL 对象与 proprietary rdpa 编进同一 .ko，这是既有资产的合规风险，不应作为 POC 依赖或复制模板；POC 交付独立 GPL 模块。

### 4.2 6.18 API 变化点

- 已证可过：port/drivers/compat-include/linux/bcm_6_18_compat.h 提供 PDE_DATA、timer、prandom、IFF_WANDEV、skb helpers 等 shim；support/rdpa-core 模块已在 6.18.69 编过（rdpa_core_probe.ko 15.5 MB，modpost 0 undefined；support Makefile 使用相同 compat 头）。
- 需留意的点：rdp_subsystem/rdp_mm.h 的 DMA 分配（dma_alloc_attrs/dma_map_page_attrs）与 40-bit DMA mask（port/support/bcm_rdp_dummy.c rdp_dummy_dev）；kmem_cache_alloc_noprof/__kmalloc_cache_noprof 等 6.18 符号；memcpy_fromio/toio 在 arm64 的导出；skb 释放走 fkb_free/dev_kfree_skb_thread shim；后续网络胶水涉及 netdev/phylink/NAPI API 时为 6.18 重写而非搬 4.1 代码。
- 若裁剪 -DEPON 会改变 EPON 分支和 rdd_ghost_reporting 闭包；M1 建议保留现有宏集减少变量，仅去 DHD/shell。

### 4.3 硬件初始化幂等性与 CFE/4.1 状态冲突

- CFE 与 4.1 rdpa_core 已在板上初始化过 XRDP/UBUS/PMBM/QM/FPM/RNR（p55 日志确认 rdpa_core_probe 加载）。重复调用 data_path_init() 会重写 UBUS decode 窗口（data_path_init.c:2534-2548）与 Runner 固件/表，可能与正在运行的 bcm_enet/dhd/rdpa 状态冲突，表现为总线异常、包丢失或网络中断。
- bcm_pmc_xrdp_init() 的软复位 toggle 在 support 模块 init 时已执行（bcm_gbpm.c:420-422）；POC 重调会使 XRDP 复位，必须先卸载依赖模块且确认无并发访问。
- 因此：M1 默认只读；M2 的完整初始化仅在「纯 6.18 内存启动镜像（无 rdpa_core_probe/bcm_enet/dhd，无 eMMC 依赖）」上、且与 4.1 dump 对照后，带 module param 开关验证；不宣称可回滚到 4.1 运行时状态（需重启恢复）。

### 4.4 避免破坏 eMMC/网络（测试纪律）

- 零 eMMC 写入铁律：不操作 /dev/mmcblk*、不 mtd write/erase、不刷分区；启动用 CFE+TFTP 内存启动 + initramfs（参考 bgw320-tftp-boot 技能）；dump/日志落 tmpfs /tmp 或主机侧，不在板上落盘。
- 不卸载/不重绑定 eMMC/mmc 控制器与在用网卡驱动；M1 不注册 IRQ、不做 DMA、不写 XRDP 寄存器；不从 4.1 BDMF shell 执行任何写命令。
- 先离线验证（make/modpost/nm 审计），再经 lead 批准后用 2 号机/插座做单次内存启动测试；测试前后记录 lsmod、dmesg、/proc/iomem，异常时断电恢复。

### 4.5 14–25 人日拆分（延续 FEASIBILITY §6）

| 工作包 | 内容 | 人日 |
| --- | --- | --- |
| W1 GPL 子集构建/桩（M1） | 107 对象裁剪、10 桩、独立 Makefile、只读 probe 与板端加载 | 2–3 |
| W2 4.1 dump 与静态值对齐 | BDMF shell/寄存器只读 dump、dpi/表项/ring/中断对照 | 2–3 |
| W3 dpi glue + 初始化幂等性（M2） | XRDP 非复位初始化、UBUS/FPM/PMBM/QM/BBH/RNR 固件加载、回读校验、eMMC/网络隔离 | 3–5 |
| W4 CPU ring + trap 数据面（M3） | FEED/RX/RECYCLE ring、IRQ 映射、reason→TC→RXQ/vport 表、RX 收包与回收 | 4–7 |
| W5 以太网胶水 | netdev/phylink、TX 入队、stats、与 bcm_enet 边界 | 2–4 |
| W6 验证/性能/文档 | 吞吐/稳定性/泄漏、回滚手册、许可与交付文档 | 1–3 |
| 合计 | 乐观 14，含反复与调试 25 | **14–25** |

### 4.6 需主代理决策的问题

1. POC 模块是否允许临时依赖现有已加载的 bcm_support_probe.ko + bdmf_probe.ko（M1a），还是首版必须单模块自包含（M1b，+1 人日）？
2. data_path_init.h 许可策略：本地仅编译期 -I 引用 vendor 专有头（不提交/不分发），还是在 port/xrdp 写 clean-room 常量头？
3. M1 验收是否接受以「PMBM/PLL/频率/保留内存/RNR 回读」作为 XRDP 硬件日志，替代不可静态获得的芯片 revision？谁负责执行 §2.3 的 4.1 板端只读 dump？
4. 是否批准为 M1 做一次受控 6.18 内存启动加载测试（零 eMMC 写、需停掉 rdpa_core_probe/bcm_enet/dhd），还是 M1 只交付离线 .ko + modpost 证据？
5. 若现有 rdpa_core_probe.ko 仍在测试镜像中加载，是否确认 M1 测试镜像默认不加载它（避免双份 GPL 符号与二次初始化）？
