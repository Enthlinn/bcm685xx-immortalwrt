# XRDP M2 写集审计与受控初始化模块（BCM6858 / BGW320-505）

日期：2026-12-22；范围：port/xrdp 离线审计与构建（未上板、未改 immortalwrt/port/support/port/rdpa-core/port/enet）。
目标：在不依赖闭源 rdpa 的前提下，新增一个默认只读、可分级启用的 M2 probe 模块，审计 data_path_init()/rdd_data_structures_init() 的硬件写集、幂等性与上板顺序。

## 1. 结论先行

- M2 模块已离线构建成功：port/xrdp/xrdp_m2_probe.ko 大小 5,757,672 字节，sha256 = c7b994ed8aa04eb441c2af31204b06860f0c9fb930702a90512398a41376dba4。M1 产物 xrdp_poc_probe.ko 未改动（5,720,000 字节，sha256 = 57a9efa0e8ba7cf71d925abce412c3c87f5a205e4fce5eeafae8be232141c5b2）。
- 默认加载完全保持只读：stage 默认 0，enable_writes 默认 false；stage 0 只读 PLL/BPCM/reserve/map/构造 dpi/打印 remap 计划，不发任何寄存器写。stage 1 仅软件 remap 内存地址表。stage 2/3 必须显式 enable_writes=1。
- stage 2/3 不需要闭源 rdpa，也不依赖新 support 的 bcm_pmc_xrdp_init；用旧 port/support/bcm_support_probe.ko 的 18 个导出即可（Read/WriteBPCMRegister、ubus_master_set_token_credits、remap_ru_block_single 等）。
- modpost 通过，无未解析符号；nm -u 共 57 个：kernel 29、support 18、bdmf 10；无 rdpa_* / bgw_* / bcm_pmc_xrdp_init 未定义。
- 写集边界：stage 3 只做 XRDP/QM/Runner-quad/BBH-LAN/XLIF-LAN/DMA/TCAM/HASH/CNPL/NATC 的 data_path_init 与两笔 post-init token 写；不调用 data_path_init_fiber()/bbh_*_pon_init()，不访问 WANBBH 寄存器，不写 eMMC、不建 CPU ring、不申请 IRQ、不注册 netdev。
- 非幂等警告：BPCM soft-reset、FPM init_mem=1、RNR 微码/SRAM 清零、QM/BBH/NATC/TCAM/DISP/SBPM 重配和 rdp_block_enable() 都是破坏性操作，只能在 XRDP 空闲且无人使用的专用测试内核上做一次；模块卸载不回滚硬件，失败/结束后重启或断电恢复 CFE 状态。

## 2. 交付物与构建审计

| 项 | 值 |
| --- | --- |
| M2 模块 | port/xrdp/xrdp_m2_probe.ko（5,757,672 B，sha256 c7b994ed...76dba4） |
| M2 主源码 | port/xrdp/xrdp_m2_probe_main.c（743 行） |
| 复用桩 | port/xrdp/xrdp_poc_stubs.c（10 个专有符号，M1 已有；M2 未新增专有桩） |
| 构建日志 | port/xrdp/logs/m2-build.log（2,405 行；构建命令退出码 0，日志结尾为 LD [M] xrdp_m2_probe.ko） |
| 符号/属性日志 | port/xrdp/logs/m2-audit.log（80 行；导出计数已修正为 23） |
| 构建命令 | make -j8 -C KDIR M=/home/enthlinn/BGW320/port/xrdp MO=/home/enthlinn/BGW320/port/xrdp/m2-build XRDP_BUILD_M2=1 ARCH=arm64 CROSS_COMPILE=... STAGING_DIR=... modules |
| 关键宏 | 不含 -DCONFIG_DHD_RUNNER；不含 -DUSE_BDMF_SHELL；含 -DPHYS_ADDR_64BIT、-DDSLCPE、CONFIG_BCM_UBUS_DECODE_REMAP、CONFIG_BCM_FPM_COHERENCY_EXCLUDE |

- 构建日志：CC [M] 112 条、LD [M] 2 条、MODPOST 1 条；唯一 modpost 告警是 missing MODULE_DESCRIPTION()，原因是内核 CONFIG_MODULE_STRIPPED=y（与 M1 相同），不是错误。
- modinfo：license GPL、depends bcm_support_probe,bdmf_probe、softdep pre: bcm_support_probe bdmf_probe、vermagic 6.18.69 SMP mod_unload aarch64、parm stage:int、parm enable_writes:bool。
- 未定义符号 57 个（logs/m2-audit.log:29-63）：kernel 29（含 dma_alloc_attrs/dma_free_attrs/dma_map_page_attrs、usleep_range_state、__fortify_panic、param_ops_* 等）、support 18、bdmf 10。support 18 个均存在于旧 bcm_support_probe.ko；无 bcm_pmc_xrdp_init 也有完整 stage 2/3 能力。
- 导出符号 23 个（nm __ksymtab 计数；logs/m2-audit.log:65-67 中旧的 3001 是误把 data 符号计入的 grep 计数，已注释修正）。
- 生成方式：gen-src.py 对 108 个 GPL .c（24 RDD + 84 rdp_subsystem）和 110 个头生成闭包，M2 构建只读使用 gen-src；专有 data_path_init.h/data_path_init_basic.h 仍按 M1 选项 A 仅编译期 -I 引用 vendor，不复制进 port/xrdp。
- 为兼容 6.18 与安全失败，M2 对生成副本做 4 类逻辑补丁：data_path_init.c:46 把 bdmf_usleep 换成 usleep_range(a,a+100)；:657-664 FPM poll 加超时返回；:2307/:2310/:2315-2316 SBPM ready poll 加 5000 次上限；rdp_block_enable() 返回 int 并由 _data_path_init:2531 传播、data_path_init():2541-2570 返回；另在 _data_path_init 增加各 init chain 的 rc 打印（:2495-2532）。
- 范围核验：xrdp_m2_probe_main.c 无 request_irq、rdp_cpu_ring_create、filp_open/kernel_write/vfs/block/mtd/mmc 调用；nm -u 也无 block/mtd/mmc/irq 符号。闭包中 ring 代码只编入定义，M2 路径未调用。

## 3. M2 模块分级与门禁

参数与检查（xrdp_m2_probe_main.c）：
- params :70-76：stage int 0444 默认 0；enable_writes bool 0444 默认 false。
- init :684-728：stage 非法返回 -EINVAL；stage>=2 且 !enable_writes 返回 -EPERM；最后根据 stage 分发。
- precheck_all :631-639：probe_pll_freq(:159-178，仅 BPCM 读 + get_rdp_freq)、probe_bpcm_all(:227-251，仅读 BPCM)、probe_reserves(:253-274，查 fpm_pool/rnr_tbls 非空)、probe_maps(:276-290，查 XRDP idx=5 size>=0xe51000)、xrdp_build_dpi(:292-352)、dump_remap_plan(:359-379)。
- stage 0：只读 precheck；完全不写寄存器，行为与 M1 只读一致并额外打印 dpi/remap 计划。
- stage 1：调用 remap_ru_blocks_m2(:381-434)；只改模块内 RU block 地址数组，不发寄存器写。
- stage 2：先要求 ctx.bpcm_ok，随后 xrdp_power_reset(:569-629)：对 xrdp_pmb_devs(:130-134) 6 个 PMB 读 capabilities/zones；已 PWR_ON 的 zone 跳过上电；等待所有 zone PWR_ON（wait_powered :524-538，400 次 usleep_range(500,1000)，超时 -ETIMEDOUT）；逐设备写 SR_CONTROL 清低 8 位，再写或 0xff 释放复位；对 UBUS RQ0..RQ3 写 token=20/count=1；读回 BPCM 和 RNR core0/2 寄存器。
- stage 3（run_stage3 :641-682）：dpi_ok 门禁失败返回 -ENODEV；依次 stage2 复位序列(:650)、remap(:656)、data_path_init(&ctx.dpi)(:663) 并检查返回 0、ag_drv_rnr_quad_ext_flowctrl_config_token_val_set(0, DECODE_CFG_PID_MEMC, 8)(:668-669)、ubus_master_set_token_credits(MST_PORT_NODE_RQ0, DECODE_CFG_PID_MEMC, 8)(:671-672)、rnr_readback(:674)；任何非 0 返回 -EIO。
- 硬件不可回滚：exit :730-734 只打印提示；stage2/3 后必须重启或断电让 CFE 重新初始化。

## 4. 写集审计总表

| 阶段/函数 | 写对象 | 源码位置 | 幂等性判断 |
| --- | --- | --- | --- |
| stage0 全部 | 无（仅 BPCM/寄存器读、reserve 查询、内存建 dpi） | main.c:159-379 | 只读，幂等 |
| stage1 remap | 仅进程内 RU_BLOCK addr[] 与 BBH_RX/TX_ADDRS[] 指针值 | main.c:381-434；BBH 数组定义 XRDP_BBH_RX_AG.c:6343-6354 / XRDP_BBH_TX_AG.c:6419-6430 | 模块重装即恢复初值；block_is_mapped(:354-357) 只挡已映射首地址，重复运行同次装载时跳过；无寄存器写 |
| stage2 BPCM 上电/wait | PMB dev XRDP、XRDP_QM、XRDP_RC_QUAD0..3：CAP(0x1) 只读，ZONE(i)=0x10+4i 读改写 | main.c:466-504；support/bcm_pmc.c:188-241,251-288 | 已 PWR_ON 时跳过写，因此上电部分可重复；等待本身只读 |
| stage2 soft-reset | 上述 6 设备 SR_CONTROL(0x0a)：先写 reg&0xffffff00，再写 reg|0xff | main.c:540-566, 589-609 | 非幂等/破坏性：每次都会改变/翻转 SR 复位状态；会复位 XRDP/QM/Runner，不能与在用数据面共存 |
| stage2 UBUS credits | MST_PORT_NODE_RQ0..RQ3 token=20, count=1 | main.c:611-618；vendor rdpa_system_hw_cfg.c:329-339 同类写 | 覆盖写相同值，静态参数本身幂等；但归属 XRDP UBUS，重复写仍会扰动运行态 |
| stage2/3 RNR 只读回读 | RNR_REGS core0/2 +0x00/+0x30 | main.c:436-464 | 只读，幂等 |
| stage3 UBUS decode WIN0/WIN1 | 4 个 RNR_QUAD 的 ddr_ubus_decode：win*3+4、+5 写 phys>>8，+6 写 attr | data_path_init.c:2541-2570；rdp_drv_rnr.c:624-650 | 相同输入下覆盖写幂等；但会改变 CFE 遗留解码窗口配置，运行中不可重配 |

## 5. data_path_init 写集明细（stage 3 调用链）

入口与顺序：data_path_init():2541-2570（UBUS decode WIN0 :2548，WIN1 :2562 后调用 _data_path_init():2473-2535）；_data_path_init 按 :2483-2531 顺序执行：ubus_bridge_init -> bbh_profiles_init -> fpm_init -> qm_init -> runner_init -> bbh_rx_init -> bbh_tx_init -> sbpm_init -> cnpl_init -> dma_sdma_init -> dispatcher_reorder_init -> natc_init -> rdp_hash_init -> 打印 core2 ctx -> rdp_block_enable。

### 5.1 UBUS / BBH / FPM / QM

- UBUS bridge（data_path_init.c:632-641）：写 UBUS_SLV 的 VPB base/mask、APB base/mask，以及 UBUS_MSTR_ID_0/1 的 hyst_ctrl；均为静态配置覆盖写。
- bbh_profiles_init（:388-469）：用 bdmf_alloc 分配 g_bbh_rx_sdma_profile/g_bbh_tx_dma_profile/g_bbh_tx_sdma_profile/g_bbh_tx_ddr_profile 四个内存 profile，无寄存器写；但无 NULL 检查（:396-399，:438 起直接解引用），分配失败会崩溃。按 bbh_id 0..BBH_ID_NUM-1 填充 profile 表，含 PON 的 profile 数据但不访问 PON 寄存器。
- fpm_init（:643-680）：drv_fpm_init(:651) 只记软件基址/buf size，无寄存器写；随后写 FPM xon/xoff cfg(:653)、init_mem=1(:654)、轮询 init_mem_get(:657-662，M2 加超时)、pool1_en=1(:667)、intr_sts/intr_msk(:672-673)。写 FPM 块基址 0x82a00000；重跑 init_mem=1/pool1_en 会重置池状态，非幂等。
- qm_init（:1914-1987）与 dqm_init（:1898）：调用 drv_qm_init/drv_qm_system_init(:1964-1965)、写 QM WRED/copy decision profile、重配 drop queue/queue tables 等；qm_write 与 dqm 寄存器在 XRDP QM/DQM 块（0x82100000/0x8218004c）。运行中重写 queue 配置会破坏队列状态。

### 5.2 Runner / RNR（写密集，破坏性最强）

- runner_init（data_path_init.c:1162-1302）：
  - drv_rnr_cores_addr_init(:1183 -> rdp_drv_rnr.c:73-82)：只设置 rdp_runner_core_addr[] 指针到各 core RNR_MEM.addr[i]+HIGH。
  - drv_rnr_mem_init(:1184 -> rdp_drv_rnr.c:118-136)：对 16 个 core 清零 RNR_MEM 的 HIGH 段和 RNR_CNTXT.MEM_ENTRY 的 SRAM；非幂等。
  - drv_qm_update_queue_tables(:1185)：重写 QM queue table。
  - drv_rnr_load_microcode(:1186 -> rdp_drv_rnr.c:138-197)：当前编译定义 PHYS_ADDR_64BIT 且未定义 CONFIG_GPL_RDP_GEN，走 :161-166 的 MWRITE_I_64 分支，向 16 个 RNR_INST 写 64-bit 微码；非幂等。
  - :1189-1193 仅读 core2 前两条指令做日志。
  - drv_rnr_load_prediction(:1195 -> rdp_drv_rnr.c:223-235)：向 16 个 RNR_PRED 写预测表（16-bit 扩展为 32-bit 写）。
  - drv_rnr_set_sch_cfg(:1198 -> rdp_drv_rnr.c:199-211)：processing core 写 16RR；:1200 写 us_tm 8SP8RR；:1202-1204 写 DS_TM core 4SP12RR。
  - drv_rnr_dma_cfg(:1226 -> rdp_drv_rnr.c:55-70)：对每 core 写 RNR_REGS ddr_cfg/psram_cfg，基址取自 fpm_pool 物理地址与 PSRAM 物理地址。
  - rdd_data_structures_init(:1267) 和 rnr_frequency_set(:1272 -> data_path_init.c:1148-1158，写每 core rnr_freq=freq-1)、parser_init(:1273，见 5.3)。
  - 每 quad（:1282-1298）：drv_rnr_quad_profiling_quad_init(:1284 -> rdp_drv_rnr.c:107-116 写 trace_config/profiling_cfg_0 并清零 trace buffer)；powersave_config set；dma_arb_cfg set；ext_flowctrl token：XRDP_UBUS_SLAVE_IDX=1 写 1，PSRAM slave 16..19 各写 8。
  - rdp_drv_bkpt_init(:1299 -> rdp_drv_bkpt.c:41-54)：对每 quad 写 bkpt_gen_cfg handler 地址。
- 幂等结论：runner_init 不是可在运行态重复调用的初始化；必须先在 stage2 做 SR 复位，且仅可一次。

### 5.3 parser / BBH / DMA / 其它寄存器块

- parser_init（data_path_init.c:694-715）：对 4 个 RNR_QUAD 写 tcp_flags、profile_us、exception_bits、ppp_ip_prot_code、parser_core eng；运行中重写会改变解析器行为，非幂等。
- bbh_rx_cfg/bbh_rx_init（:471-573, :614-630）：只遍历 BBH_ID_FIRST..BBH_ID_LAST_XLMAC 即 LAN 0..7（BBH_ID_PON 不在内）；对每个 BBH 调 drv_bbh_rx_configuration_set，写 flows 0..31 min/max pkt_sel、pkt_sel_group_0/1。PON 版本 bbh_rx_pon_init(:576-611) 只在 data_path_init_fiber() 路径调用，M2 不调用。
- bbh_tx_init（:982-1100）：同样只 LAN 0..7；写 drv_bbh_tx_configuration_set、eee=1、dma/sdma max_otf、dfifoctrl、txthresh、ts=1、rnrcfg_1（bbh_tx_abs_address_count_sram_set :799-829 读改写）；bbh_tx_pon_init(:830-980) 不被 M2 路径调用。
- sbpm_init（:763-796）：写 SBPM init_free_list、读改写 thr_ug0、写 ug0 excl_low_trsh、读改写 thr_ug1（M1 修复的 drv_sbpm_thr_ug1_get 已编辑到生成副本）。
- cnpl_init(:682)、rdp_hash_init(:718)：初始化 CNPL/HASH 模块（0x82e48000/0x82e20000）寄存器/表；不是只在软件初始化，重跑会重置模块。
- dma_sdma_init（:1102-1146）：对 DMA0/1、SDMA0/1 四个实例（0x82d2c800 起）写 max_otf/num_writes/num_reads/u_thresh/pri/weight/periph_source；循环 bbh_id=0..BBH_ID_NUM-1（含 PON）但只写 XRDP DMA/SDMA 寄存器，不直接写 PON BBH 块。
- dispatcher_reorder_init（:1363）：写 DSPTCHR（0x82d20000）credit reset、load balancing、VIQ 等配置；非幂等。
- natc_init（:1669-1768）：写 NATC 块（0x82e50000）及 NATC_ENG/CFG/CTRS/KEY_MASK/DDR_CFG/INDIR，含 DDR bin/长度配置和 key mask；非幂等。

### 5.4 rdd_data_structures_init 写集（rdd_init.c:970-1073）

调用时序与写点（按 rdd_init.c 行号）：
- rdd_local_registers_init(:977 -> :881-914)：按 16 个 core 的 image 调 image_*_context_set，写每 core 的 image context。
- rdd_cpu_if_init(:979 -> rdd_cpu_rx.c:53-67)：把 UBUS_SLV 的 RNR_INTR_CTRL_ITR 物理地址分别写入 RDD_CPU_RX/RECYCLE_INTERRUPT_ID_DDR_ADDR 表。
- rdd_fpm_pool_number_mapping_cfg(:981 -> rdd_common.c:388-420)：写 FPM pool number mapping 表与 CPU_TX 映射表。
- rdd_bridge_ports_init(:986 -> rdd_bridge.c:91-110)：对 RDD_VPORT_CFG_TABLE_SIZE 项写 VPORT_CFG 表，SA/DA lookup miss action 设为 ACTION_TRAP（:97-100）、DA/SA lookup en=1、其余隔离/过滤=0；这是默认 DA miss trap 到 CPU 的静态表来源。
- !is_basic 分支（M2 走 is_basic=0）：写 FPM_GLOBAL_CFG base_low/high/token_size_asr_8（:990-992）；rdd_iptv_processing_cfg(:996 -> rdd_iptv_processing.c:33-40) 写 IPTV_CONFIGURATION 表的 ddr_sop_offset0/1、fpm_token_size、hn_size0/1；rdd_qos_mapper_init(:997 -> rdd_qos_mapper.c:49-74) 把 DS TC_TO_QUEUE/PBIT_TO_QUEUE 表初始化为 drop queue，并把 TX_FLOW 表 QoS 指针置无效。
- rdd_ag_us_tm_first_queue_mapping_set(:1008)、rdd_ag_ds_tm_first_queue_mapping_set(:1009)；rdd_bbh_queue_init(:1012 -> rdd_scheduling.c:42-105) 写 US/DS TM BBH_QUEUE 表（PON 目标只在表中，不访问 PON 寄存器）。
- rdd_set_queue_enable(QM_QUEUE_CPU_RX/COPY_NORMAL/COPY_EXCLUSIVE,1)（:1015-1017 -> rdd_scheduling.c:215-229）：读改写 RDD_QUEUE_THRESHOLD_VECTOR 表；:1023-1028 只读打印其余 threshold。
- rdd_scheduling_flush_timer_set(:1042 -> rdd_scheduling.c:123-161)：写 DS/US TM 的 FLUSH_TASK_TIMER_INTERVAL 条目 + WMB + 写 RNR_REGS cfg_cpu_wakeup（不是内核 timer）。
- rdd_ds_budget_allocation_timer_set(:1045 -> rdd_scheduling.c:187-212)：写 DS budget allocation timer 条目 + 写 RNR_REGS cfg_cpu_wakeup；us 版本 rdd_us_budget_allocation_timer_set(:164-185) 没有被 data_structures_init 调用。
- rdd_rx_default_flow_init(:1047 -> rdd_common.c:206-232)：调用 rdp_mm_aligned_alloc(sizeof(rx_def_flow_context_t)*RX_FLOW_CONTEXTS_NUMBER(320), &phys)（:217）；内部用 rdp_dummy_dev 做 dma_alloc_coherent（rdp_mm.h:60-77，需要 support/bdmf 的 rdp_dummy_dev 就绪）；把物理地址高低位写入 RDD_DEF_FLOW_CONTEXT_DDR_ADDR(:224-225)，再写 320 项默认 flow context（:227-230）。分配失败时只打印 :219-220 但 :255 仍会解引用 NULL，且无释放路径。
- rdd_ingress_qos_drop_miss_ratio_set(2)(:1049)；rdd_layer2_header_copy_mapping_init(:1058 -> rdd_common.c:95-104) 与 ptr_init(:1059 -> rdd_init.c:916-925) 写 LAYER2_HEADER_COPY_MAPPING 表；rdd_proj_init(:1061)、rdd_actions_proj_init(:1062)、rdd_tm_actions_proj_init(:1063)、rdd_tcam_cmd_init(:1064) 写各 projection/action/TCAM 命令指针表（函数体见 :1315-1435 起）。
- rdd_cpu_proj_init(:1066 -> :927-944)：写 TC->RXQ 表、VPORT->CPU_OBJ 表、RX meter 表（rdd_cpu_rx.c:182-230），最后写 RNR_REGS cfg_cpu_wakeup 唤醒 CPU_RX_METER_BUDGET_ALLOCATOR_THREAD。
- #ifdef USE_BDMF_SHELL 的 rdd_make_shell_commands(:1068-1071) 未编译。
- 未调用的分配：rdd_iptv.c:86-88 的 IPTV_DDR_CTX_TBL dma_alloc_coherent 仅在 rdd_iptv init 路径，M2 的 data_path_init 不调用；因此 stage3 路径的动态分配只有 bbh_profiles_init 的 4 个 bdmf_alloc + rdd_rx_default_flow_init 的 1 个 dma_alloc_coherent，均无释放（重复 stage3 会泄漏）。

### 5.5 最后使能 rdp_block_enable（data_path_init.c:2290-2349）

- :2310-2316 轮询 SBPM init_free_list（M2 加 5000 次上限，超时返回 BDMF_ERR_INTERNAL）。
- :2318-2324 对 LAN 0..7 写 XLIF_RX_IF if_dis=0、XLIF_TX_IF enable/urun_port_enable=0、tx_threshold=12；:2325-2328 对 LAN 0..7 写 BBH_RX general enable=1（不含 PON）。
- :2331 DSPTCHR reorder cfg；:2334 QM enable_ctrl；:2335-2336 UBUS_MSTR en 0/1=1；:2340 TCAM invalidate；:2344-2345 对 0..RNR_LAST 写 RNR_REGS rnr_enable=1。
- 这是把数据面使能的最后一步；之后 RNR/BBH/XLIF 处于使能态，但 M2 没有 CPU ring/IRQ/EMAC netdev，陷阱包无 CPU 接收路径；仍可能影响 CFE 已有配置。

## 6. 幂等性与风险清单

1. 整段 data_path_init 不是幂等的：它假设 XRDP/QM/Runner 处于复位后状态并重新装载 SRAM/微码/队列/表。仅在 stage2 soft-reset 之后执行一次；重复 stage3 会重置硬件、覆盖全局指针并泄漏内存。
2. stage2 也会破坏已有状态：即使 zone 已 PWR_ON 而跳过上电，SR_CONTROL 清零/置 0xff 的 toggle 仍会复位 XRDP/QM/Runner；若此时 rdpa_core_probe、bcm_enet 或任何驱动在用 XRDP，会出现 DMA/队列异常。专用测试镜像不加载它们。
3. 无回滚：module_exit 不写硬件；若 stage2/3 中途失败（例如某个 init 返回 rc 或等待超时），已写部分留在芯片内，重启/断电恢复。stage3 里 data_path_init 失败会停在部分初始化状态，后续不要继续 rmmod/insmod 重试，直接重启。
4. 分配失败可导致 panic：bbh_profiles_init 未检查 4 个 bdmf_alloc 是否为 NULL；rdd_rx_default_flow_init 分配失败仅告警但后续仍 memcpy 解引用。虽然 M1 板测证明 bcm_rdp_dummy DMA 就绪且 fpm/rnr reserve 存在，但 stage3 前没有检查 rdp_dummy_dev 非空或内存压力；建议上板前/后续 M3 在 M2 main 增加前置检查或让生成补丁对这些分配显式失败返回（本轮未改，以免改变已审计产物 hash）。
5. 前置校验不足：probe_reserves 仅检查 fpm_pool/rnr_tbls 非空，不校验 rnr_tbls 最小 8MB 或 fpm_pool 最小容量（fpm token 检查在 xrdp_build_dpi :346-349 只针对 fpm）；probe_maps 只校验 XRDP 大小 >=0xe51000；remap 只做下界校验，无上界校验，BBH LAN 校对在 :413-426，PON 未做上界检查。
6. UBUS decode WIN0/WIN1 与 BPCM/UBUS token 都是对全局硬件的配置写；WIN1 使用 fpm_pool 物理地址和 pool size 的对数，要求 fpm_pool 对齐；若对齐不满足，data_path_init 会在 drv_rnr_quad_ubus_decode_wnd_cfg:630 返回 -1，而此前已完成 stage2 复位，需重启。
7. WANBBH/PON 边界：M2 只 remap（当 WANBBH map 存在时）并配置 PON 的静态地址/表项，不写 PON BBH 寄存器；data_path_init_fiber/bbh_rx_pon_init/bbh_tx_pon_init 未调用，也没有 bcm_pmc_wan_init。由于 stage3 不访问 WANBBH，未做 WAN PMB 上电不会触发 WANBBH external abort；后续做 WAN 时必须补 WAN BPCM 上电。
8. 5 个未编入 M2 的 RU 块：XLIF_RX_FLOW_CONTROL、XLIF_TX_FLOW_CONTROL、DEBUG_BUS、XLIF_EEE、BAC_IF（未在 108 对象闭包中引用，故未列入 main.c:120-128 的 27 块）。当前 data_path_init 不触碰；后续做流控/EEE/debug 时必须补编译并 remap。
9. 与 CFE 初始化状态冲突：M1 板测显示 CFE 已把 XRDP zones 上电、SR=0xffffffff、PLL=1000MHz；M2 stage2 跳过上电但会清/释放 SR 并重配 token；stage3 会重写 CFE 配置。BGW320 运行时若由 CFE 或原厂 4.1.51 继续管理 XRDP，不应加载 M2。
10. 安全边界：M2 无文件系统/块设备/eMMC/网络设备驱动调用；stage 3 不调用 request_irq 或 ring 创建，因此不会写 eMMC、不会向用户态送包。但 rdp_block_enable 使能 BBH/RNR 后，如果板上有残余 LAN MAC 活动，可能有包进入 XRDP；建议上板测试时断开 LAN 网线/不启动 bcm_enet，且只用 TFTP 内存启动的专用测试内核。
11. M2 的 stage 2 与 support/bcm_pmc.c 的微小差异：support/vendor 对每个设备是 clear->release 成对紧邻执行且无 PWR_ON 等待；M2 先 power 全部设备 -> wait_powered -> 全部 clear -> 全部 release -> token。M2 的等待更稳妥，但如果 clear 阶段部分设备失败，会提前返回而把已 clear 的设备留在 reset；重启恢复。

## 7. 上板顺序建议（仅为建议，本轮未执行）

前置：使用 6.18 测试镜像（不含 rdpa_core_probe/bcm_enet/dhd），加载同 vermagic 的 bdmf_probe.ko + 旧 bcm_support_probe.ko（或含 18 个导出的 support 构建），确保 rdp_dummy_dev/DMA ready；串口/控制台完整日志；零 eMMC 写入；建议断开 LAN 业务口，避免 stage3 后残余 MAC 流量。

1. 默认只读验证：insmod xrdp_m2_probe.ko（stage=0，enable_writes 默认 0）。确认日志包含 PLL 1000MHz、BPCM zones、fpm_pool 128MB/rnr_tbls 8MB、XRDP map、dpi 打印和 27 块 remap plan；确认无 Oops/WARN；rmmod。
2. 纯软件 remap 验证：insmod xrdp_m2_probe.ko stage=1（无需 enable_writes）。确认只出现 software remap 日志且无寄存器写/abort；可与 stage0 一样 rmmod；此阶段无需重启。
3. 复位/上电序列验证：insmod xrdp_m2_probe.ko stage=2 enable_writes=1。观察 BPCM zone 状态、wait_powered 次数、SR clear/release、RQ0..3 token 写结果、post-reset RNR core0/2 回读；初始化同步最多等待约 0.2-0.4s（400 次 500-1000us）。失败即记录 rc 并重启，不要在同一启动内反复重试。
4. 完整 data_path_init 验证：重启后 insmod xrdp_m2_probe.ko stage=3 enable_writes=1。要求 precheck freq/reserve/map 全部通过；观察 init chain 每一步 rc（fpm/qm/runner/bbh_rx/bbh_tx/sbpm/cnpl/dma/dispatcher/natc/hash/rdp_block_enable）、data_path_init 返回 0、两笔 token 写 rc=0、post-datapath RNR core0/2 回读；成功也只说明 GPL 数据面初始化完成，不代表网络可用（无 ring/IRQ/EMAC）。
5. 收尾：无论成功失败，不依赖 module_exit 回滚；记录 dmesg 与寄存器/RNR 回读后重启/断电，恢复 CFE 初始状态。

## 8. 仍需主代理决策

- 上板窗口与专用镜像：M2 stage2/3 是有写入且不可回滚的验证；需要确认与 p64 测试错峰、使用无 rdpa_core_probe/bcm_enet/dhd 的专用 6.18 内存启动镜像，以及是否允许 stage3 在不插 LAN 线条件下执行。
- 用旧 support 还是重建 support：当前 M2 不依赖 bcm_pmc_xrdp_init，旧 bcm_support_probe.ko 即可加载；若希望统一由 support 提供 BPCM/UBUS 复位或后续需要 bcm_pmc_wan_init，请决定是否重建 support。
- 是否在 stage3 上板前先补强失败路径：包括 bbh_profiles_init/rdd_rx_default_flow_init 分配 NULL 检查、rdd_rx_default_flow_init 分配失败返回、rnr_tbls 最小容量/UBUS WIN1 对齐检查、remap 上界检查；这些改动会改变 M2 产物 hash，需重新编译并更新审计。
- WAN/BBH_PON 是否作为下一里程碑：需要额外 WAN BPCM 上电序列（bcm_pmc_wan_init 或等价实现）和 fiber/PON 初始化路径；M2 明确不覆盖。
- CPU ring/IRQ/RXQ 与 EMAC/UNIMAC 接入属于后续阶段；M2 仅验证 XRDP 硬件初始化，不提供 netdev/数据包收发。

## 9. 精确引用索引

- 模块与构建：port/xrdp/xrdp_m2_probe_main.c；port/xrdp/Makefile:10-24；port/xrdp/logs/m2-build.log；port/xrdp/logs/m2-audit.log:1-80；port/xrdp/gen-src.py:148-218。
- 生成副本源码：port/xrdp/gen-src/rdp_subsystem/data_path_init.c、rdp_drv_rnr.c、rdp_drv_bkpt.c；port/xrdp/gen-src/rdd/rdd_init.c、rdd_common.c、rdd_bridge.c、rdd_cpu_rx.c、rdd_scheduling.c、rdd_iptv_processing.c、rdd_qos_mapper.c。
- vendor 对照：vendor/broadcom-sdk/rdp/drivers/rdpa/BCM6858/rdpa_system_hw_cfg.c:175-341；port/support/bcm_pmc.c:188-355；port/support/bcm_ru_map.c:42-94；vendor .../BCM6858/data_path_init_basic.h:73。

## 10. 上板验证结果（p67xrdp2，2026-12-22 22:13）

专用 6.18.69 TFTP 内存启动镜像 `port/owrt-test/k618p67xrdp2.elf`（43,425,800 B，sha256 `35c682e7cc84a3d8fe1c679208dfdf1aa2564d67036067785566cb522174ada0`；DTB 7,665 B sha256 `621fdcc94c82684f4c4a5bf59a97e72b30a73cd6d732ca8e8219a3e54f63cf15`；cpio 内仅将 `xrdp_poc_probe.ko` 换为 `xrdp_m2_probe.ko`，sha256 `c7b994ed8aa04eb441c2af31204b06860f0c9fb930702a90512398a41376dba4`，modules.d 自动加载仅 `bcm_support_probe`、`bdmf_probe`）。过程零 eMMC 写入，两次 TFTP 启动：

- **Boot1/stage0（默认只读）**：`INSMOD_STAGE0_RC=0`；PLL 1000 MHz、BPCM 3 zones、128 MB `fpm_pool`/8 MB `rnr_tbls` reserve、XRDP idx5/WANBBH idx4、dpi 参数、27 块 remap 计划；无寄存器写；`RMMOD_STAGE0_RC=0`。
- **Boot1/stage1（软 remap）**：`INSMOD_STAGE1_RC=0`，27 块 remap 日志，无寄存器写；`RMMOD_STAGE1_RC=0`。
- **Boot1/stage2（`enable_writes=1`）**：`INSMOD_STAGE2_RC=0`；6 个 PMB 设备均已 `pwr_on`（0 polls）；SR clear/release 全部 ret=0（`0x10d` 0x0→0xff）；`bpcm_ok=1 all_zones_on=1`；UBUS RQ0..3 token20 credits=1 ret=0；RNR[00]/[02] post-reset `global_ctrl=0x01fd5e00 gen_cfg=0`；不 rmmod，直接 TFTP 重启。
- **Boot2/stage3（`enable_writes=1`）**：`INSMOD_STAGE3_RC=0`；precheck/remap 通过；`data_path_init()` 返回 0，全部 init chain rc=0（fpm/qm/runner/bbh_rx/bbh_tx/sbpm/cnpl/dma_sdma/dispatcher_reorder/natc/rdp_hash/rdp_block_enable），`bgw-rnr core2 addr=ffff800084250000 rc=0/0`；两笔 post-init token 写 rc=0（rnr_quad ext token cfg、UBUS RQ0 MEMC token8）；RNR[00]/[02] post-datapath `global_ctrl=0x01ffe701 gen_cfg=0`；模块保持加载。
- **故障扫描**：所有阶段 dmesg/启动日志无 Oops/BUG/WARNING/Call trace/Kernel panic。Boot2 启动期出现一条 `bcm_pmc: reset toggle dev 0x10e failed: -110`（在加载任何 probe 之前，Boot1 无）；Boot2 从 kmodloader done(17.8 s) 到 root shell 较慢（boot_mem 90 s 误判，CR 后确认 shell），原因未定位，推测与 stage2 改动后的启动复位的设备状态或启动期等待有关，不影响 stage3 结果。
- **收尾**：`hap.py off` 后 ping FAIL；证据 `port/owrt-test/logs/p67xrdp2-evidence-summary.txt`（含 19 个证据文件哈希）、`board-p67xrdp2.log`、`board-p67xrdp2-boot2.log`、`p67xrdp2-stage{0..3}-*.txt`。
- **结论**：GPL XRDP 数据面初始化在 6.18.69 + 旧 support/bdmf 上完整跑通（无 Oops），验证了 M2-AUDIT §4–§6 的写集判断；仍无 ring/IRQ/RXQ/EMAC/netdev，不代表网络可用。下一步需实现 CPU ring/IRQ + EMAC 接入与最小收发包路径；M2 代码暂不回溯合并失败路径 NULL 检查（记录于 §8 第 3 条）。
