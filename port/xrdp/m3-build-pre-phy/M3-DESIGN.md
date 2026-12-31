# XRDP M3 CPU RX / trap 探针设计与上板判据（BCM6858 / BGW320-505）

日期：2026-12-22；版本：m3-2026-12-22-lport；范围：port/xrdp 离线设计与构建。本文件只描述离线实现与上板判据；未由本代理执行上板、TFTP 或串口操作。

## 1. 结论先行

- 交付物（LPORT 版）：port/xrdp/xrdp_m3_probe.ko，大小 5,803,488 字节，sha256 = 31d73e59b2ad9a01e3fc78f6bea2db784ec21b371f985f0df596da3f38205960。M1 xrdp_poc_probe.ko（sha256 57a9efa0...）与 M2 xrdp_m2_probe.ko（sha256 c7b994ed...）未改动。上一冻结版 M3（5,796,840 B，sha256 4f3c9e38...）备份在 m3-build/xrdp_m3_probe.ko.v2-frozen，更早版（5,781,744 B，sha256 91a05967...）在 m3-build/xrdp_m3_probe.ko.prev。
- 默认加载完全只读：stage 默认 0，enable_writes 默认 false，lport_ports 默认 0x1；stage 0/1 不写硬件；stage 2/3/5 必须显式 enable_writes=1（xrdp_m3_probe_main.c:82-104, 1260-1280）。
- stage 3 先完整执行 M2 的 BPCM 上电/复位、RU remap、data_path_init()+token credits，再执行 M3 的 RX_FLOW/VPORT_CFG 修正、RDD 路由表、ring、IRQ（main.c:1203-1245），最后调用 xrdp_m3_lport_bringup() 拉起物理口（main.c:1246-1257，1120-1201）。必须从全新启动进入 stage 3 一次；不能在同一启动中先跑 M2 stage 3 再跑 M3 stage 3。
- **p69 结论（lead 上板日志）**：stage3 的 RX_FLOW 295→vport1、VPORT_CFG 1/5 sa/da en + miss=ACTION_TRAP、reason→TC0→RXQ0、feed/data ring base、virq36/hwirq160、IER=1 均正确，但宿主 ARP 注入时 IRQ36=0 无帧。根因是 XRDP-only 镜像只加载 bcm_support_probe+bdmf_probe，未初始化 LPORT/XLMAC/PHY；4.1 参考路径为 bcm_enet_init→mac_drivers_set→bp_parse→mac_drivers_init→phy_drivers_init→lport_init_driver（打印 MDIO!/MSBUS!/SERDES!/XLMAC!/QEGPHY!/RGMII!/LED!）拉起 XLMAC RX。
- **LPORT bring-up 实现**：xrdp_m3_lport_bringup() 按 lead 提供的 ABI 调用 bcm_lport_phys 导出符号：mac_drivers_set() → 对 lport_ports 掩码内每口 mac_dev_add(MAC_TYPE_LPORT=2, port, (void*)LPORT_PORT_MUX_SELECT_PORT_GPHY=8) → mac_driver_init(MAC_TYPE_LPORT)（并检查 dev->mac_drv->initialized，因 mac_driver_init 在无驱动时也返回 0）→ 逐设备 mac_dev_init()/mac_dev_enable()（mac_drv.h:185-199 内联调用 .init/.enable）；每一步打印 rc 并输出带 ===== 的分隔标记（main.c:1099-1111, 1120-1201）。vendor 头 mac_drv.h 为 DUAL/GPL 且拉入 os_dep.h，故 main 本地定义 ABI 兼容 struct 并加编译期 offsetof/sizeof 断言（sizeof(mac_dev_t)=24、init offset=24、enable offset=32；main.c:136-169）。
- **LPORT 失败语义**：LPORT bring-up 在 RX ring/IRQ 已建立后运行；若其返回非 0，stage3 只打印错误并仍返回 0，保持模块加载（否则 init 失败不会执行 module_exit，会让已注册 threaded IRQ 指向已卸载代码）；此时日志为 stage3 finished with LPORT bring-up rc=…，RX 保持 armed（main.c:1246-1257）。LPORT 失败后不要同次启动重试 stage3，应 rmmod/重启后再试。
- M3 新增硬件写集：RX_FLOW 295/287（首次调用同时全表 320 项置 vport40）、vport 1/5 的 VPORT_CFG 重写、RDD trap 路由表（reason→TC、TC→RXQ、VPORT→CPU_OBJ）、feed ring 16、data ring 0、RNR 中断 IER/ISR 与 GIC IRQ 请求（以上继承自 v2 冻结版）；LPORT 版新增 port 0（默认；lport_ports=0xf 可扩至 port0..3，仅 GPHY/EGPHY 映射）的 lport_init_driver→XLMAC/EGPHY/mux/led 初始化与 RX/TX enable。
- 预期接收通路：LAN 物理口→LPORT/XLMAC→XLIF→BBH_RX→Runner(parser/L2/miss=ACTION_TRAP)→reason_to_tc→TC_TO_CPU_RXQ→CPU RXQ0→data ring 0→RNR ISR bit0→GIC SPI 160→Linux virq 36→threaded ISR→rdp_cpu_ring_get_packet(0)→回收至 feed ring 16。
- 未验证假设（不得当作已证事实）：LPORT bring-up 的 GPHY mux=8 与 port0 物理口对应正确、qgphy_init 后宿主链路能重新协商；port0/port4 的 BB_ID_RX 39/31 来自 4.1.51 CFE 源码；rootfs 精简版 bcm_lport_phys.ko（1,703,504 B）与本地 port/drivers/Module.symvers 的 ABI/CRC 一致。

## 2. 交付物、构建与符号审计

| 项 | 值 |
| --- | --- |
| M3 模块 | port/xrdp/xrdp_m3_probe.ko（5,803,488 B，sha256 31d73e59b2ad9a01e3fc78f6bea2db784ec21b371f985f0df596da3f38205960） |
| M3 主源码 | port/xrdp/xrdp_m3_probe_main.c（1,343 行，40,153 B，sha256 f1c37b2b60f1cd039fbe1e60b4d880d68fc8557ec9c9e02ca62c4b010fd2cb03） |
| 复用源码 | port/xrdp/gen-src（108 个 GPL .c + 110 头）、xrdp_poc_stubs.c（10 个专有符号桩）、M2 逻辑内联到 M3 main |
| Makefile 分支 | port/xrdp/Makefile:12-14（XRDP_BUILD_M3=1 → obj-m=xrdp_m3_probe.o，输出到独立 MO）；:29-31 KBUILD_EXTRA_SYMBOLS 含 support/bdmf/drivers 三个 Module.symvers |
| 构建日志 | port/xrdp/logs/m3-build.log（2,406 行，249,813 B，sha256 7a980030dde189e220d6ac0b0d122fc478391ca019e220662cc1f660a3ded0a3；清理 m3-build 后全量重建；112 次 CC，0 error，末尾 BUILD_RC=0） |
| 符号审计 | port/xrdp/logs/m3-audit.log（152 行；新 sha/大小、66 个未定义符号、纸面禁止符号 NONE、23 个 ksymtab、LPORT 符号/行号） |
| 旧版备份 | m3-build/xrdp_m3_probe.ko.v2-frozen（4f3c9e38...，5,796,840 B，不含 LPORT bring-up）；logs/m3-build-v2-frozen.log、logs/m3-audit-v2-frozen.log |
| LPORT 依赖 | port/drivers/bcm_lport_phys.ko（本地 2,998,616 B；rootfs 精简版 1,703,504 B md5 b58515e7...，无 init_module，depends bcm_support_probe）；必须先加载或由 p70 modules.d 自动加载 |

构建命令（离线，只写 port/xrdp/m3-build；与 v2 相同）：
```
KDIR=/home/enthlinn/BGW320/immortalwrt/build_dir/target-aarch64_cortex-a53_musl/linux-bcm6858_generic/linux-6.18.69
CROSS=/home/enthlinn/BGW320/immortalwrt/staging_dir/toolchain-aarch64_cortex-a53_gcc-15.3.0_musl/bin/aarch64-openwrt-linux-musl-
STAGING=/home/enthlinn/BGW320/immortalwrt/staging_dir/target-aarch64_cortex-a53_musl
make -j8 -C $KDIR M=/home/enthlinn/BGW320/port/xrdp \
  MO=/home/enthlinn/BGW320/port/xrdp/m3-build XRDP_BUILD_M3=1 \
  ARCH=arm64 CROSS_COMPILE=$CROSS STAGING_DIR=$STAGING modules \
  > port/xrdp/logs/m3-build.log 2>&1
```
- 源树 port/xrdp/modules.order 是 M1 遗留文件；构建前须临时移开（mv modules.order modules.order.m1-bak，构建后 trap 恢复），否则 kbuild 报 external module source tree 不干净。本次构建后已恢复原 17 字节。
- modinfo：license GPL；depends bcm_support_probe,bdmf_probe,bcm_lport_phys；softdep pre: bcm_support_probe bdmf_probe bcm_lport_phys；vermagic 6.18.69 SMP mod_unload aarch64；参数 stage:int、enable_writes:bool、rx_budget:int、dump_limit:int、max_pkts:int、lport_ports:int（main.c:82-104）。
- nm -u 共 66 个：kernel 34、bcm_support_probe 18、bdmf_probe 10、bcm_lport_phys 4（mac_dev_add、mac_dev_del、mac_driver_init、mac_drivers_set）；无 rdpa_*、bgw_*、bcm_pmc_xrdp_init、g_rdd_trace（logs/m3-audit.log）。kernel 端含 of_find_compatible_node、irq_create_of_mapping、request_threaded_irq、free_irq。
- 导出符号 23 个（__ksymtab）。gen-src 未改动。

## 3. 模块分级、参数与失败行为

| stage | 写硬件 | 行为 | 源码 |
| --- | --- | --- | --- |
| 0（默认） | 否 | 只读 precheck（PLL/BPCM/reserve/map/dpi/remap 计划） | main.c:715-723, 1284-1288 |
| 1 | 否 | 只做进程内 RU block 地址 remap | main.c:1288-1295 |
| 2 | 是（需 enable_writes=1） | M2 的 XRDP/QM/RC_QUAD 上电/等待/SR 复位 + UBUS RQ0..3 credits + RNR 只读回读 | main.c:653-713, 1296-1303 |
| 3 | 是（需 enable_writes=1） | 先执行 M2 完整 stage2→remap→data_path_init→两笔 post-init token；成功后 run_m3_rx()（RX_FLOW/VPORT_CFG/RDD 表/ring/IRQ）；末尾 xrdp_m3_lport_bringup() | main.c:1203-1258, 1304-1305 |
| 5 | 是（需 enable_writes=1） | 修复专用：不重跑 power_reset/remap/data_path_init，只做 precheck→软件 remap→RNR 回读→flow/vport 修正→RDD 表→新 ring→IRQ；**不执行 LPORT bring-up** | main.c:1077-1097, 1306-1315 |

- 参数校验：stage 不在 {0,1,2,3,5} 返回 -EINVAL；lport_ports 超出掩码 0x0f 返回 -EINVAL；stage 2/3/5 且 enable_writes=0 返回 -EPERM（main.c:1260-1280）。
- stage 3 中 M2/RX 配置失败直接返回错误；run_m3_rx() 按“flow/vport 修正→表→ring→IRQ”执行（main.c:1077-1097）。若中断请求成功后的 IER 写返回非 0，当前代码未 free_irq 就返回错误（生成的 ier_set 恒返回 BDMF_ERR_OK，风险低）。
- LPORT bring-up 位于 RX 全部成功之后，失败仅告警并返回 0（见 §1，main.c:1246-1257）；若 lport_ports=0 打印 skipped 返回 0。
- **stage 5 不适用于 LPORT**：stage 5 只调用 run_m3_rx()（main.c:1314），不调 xrdp_m3_lport_bringup()；p69 板子已有旧 stage3 但没有 LPORT 初始化，故必须用 p70 全新启动跑 stage 3（默认 lport_ports=0x1），不能在 p69 同启动用 stage5 期待物理口被拉起。
- stage 5 约束：假设 XRDP/QM/RNR/BBH/RDD 已由 data_path_init 初始化，绝不可冷启动使用；旧 ring 的 BPM 缓冲泄漏约 2–3 MiB，新 ring 覆盖 RDD descriptor 表并重新注册 virq 36。
- 模块退出（main.c:1320-1334）：清 IER/ISR bit0、free_irq()；不删除 ring、不释放 BPM、不回滚 data_path_init/LPORT 状态；不 rmmod bcm_lport_phys。卸载后硬件表与 LPORT/XLMAC/PHY 保持配置，重启/断电才恢复 CFE 初态。
- M3 不注册 netdev、不建 TX 路径、不访问 eMMC/MTD/block；包读出后打印并回收，不进入协议栈。

## 4. 硬件写集与关键寄存器/表

### 4.1 stage 3 依赖的既有写集（M2，不重复）
- 完整写集见 port/xrdp/M2-AUDIT.md §4-§6：BPCM 上电/SR、UBUS decode WIN0/WIN1、FPM/QM/RNR/BBH_RX/TX（仅 LAN0..7，不访问 PON）、SBPM/CNPL/SDMA/DISP/NATC/HASH，最后 rdp_block_enable()。
- rdd_data_structures_init()（gen-src/rdd/rdd_init.c:970-1073）先 rdd_cpu_if_init()（写 CPU RX/RECYCLE 中断 DDR 地址，gen-src/rdd/rdd_cpu_rx.c:53-67），再 rdd_bridge_ports_init()（vport 0..39 SA/DA miss=ACTION_TRAP，rdd_bridge.c:91-110），最后使能 QM_QUEUE_CPU_RX/COPY_NORMAL/COPY_EXCLUSIVE（rdd_init.c:1015-1017）。非 CFE 的 rdd_cpu_proj_init() 把 TC_TO_CPU_RXQ/EXC/VPORT_TO_CPU_OBJ 写成 0xff（rdd_init.c:927-941；rdd_cpu_rx.c:182-200），M3 必须重写。

### 4.2 M3 新增写集

| 顺序 | 对象 | 值/尺寸 | 调用与源码 | 幂等性/说明 |
| --- | --- | --- | --- | --- |
| 0 | RDD_RX_FLOW_TABLE（320 项，2B） | 首次调用全表置 vport=40；flow 295→vport1、flow 287→vport5 | rdd_rx_flow_cfg()；main.c:880-899, 922-939；gen-src/rdd/rdd_common.c:127-152 | 唯一 GPL 写者；旧 M3 漏调是 p68 无帧根因；覆盖写幂等 |
| 0b | RDD_VPORT_CFG[1]/[5]（6B） | sa/da lookup en=1、sa/da miss=ACTION_TRAP(1)、bridge_and_vlan_lookup_method=0 | main.c:901-975；gen-src/rdd/rdd_ag_processing.c:55-86 | entry_set 不含 bridge method，单独 get/set bridge method；失败返回错误 |
| 1 | RDD_CPU_REASON_TO_TC[0..63] | 全 0（TC0） | rdd_ag_cpu_rx_cpu_reason_to_tc_set()；main.c:848-858；rdd_ag_cpu_rx.c:37-45 | GPL data_path_init 不写此表；覆盖写，影响所有 reason |
| 2 | RDD_TC_TO_CPU_RXQ[0..63] | 全 0（host RXQ0） | rdd_cpu_tc_to_rxq_set(p,tc,0)，p=0..7,tc=0..7；main.c:859-865；rdd_cpu_rx.c:315-320 | 覆盖写；含 port7 尾 8 项（setter 无边界检查） |
| 3 | RDD_EXC_TC_TO_CPU_RXQ[0..63] | 全 0 | rdd_cpu_exc_tc_to_rxq_set()；main.c:859-865；rdd_cpu_rx.c:322-328 | 清掉 0xff |
| 4 | RDD_VPORT_TO_CPU_OBJ[0..39] | 全 0（CPU_OBJ0） | rdd_cpu_vport_cpu_obj_set()；main.c:866-867；rdd_cpu_rx.c:330-335 | 清掉 0xff |
| 5 | CPU FEED ring 16 描述符表 entry0 | 1024 项，8B/项，base=feed_base，write_idx=1023，interrupt_id=16，threshold=0x2000 | rdp_cpu_ring_create_ring_ex(16,feed,1024,...)；rdd_ring_init(16,CPU_IF_RDD_FEED,...,1024,8,16,1023,feed_rw)；main.c:983-1002；rdd_cpu_rx.c:69-156 | 首次建一次；buffers_init 预填 entries-1 个 GBPM 缓冲 |
| 6 | CPU DATA ring 0 描述符表[0] | 64 项，16B/项，base=data_base，read/write=0，interrupt_id=0 | create_ring_ex(0,data,64,...)；rdd_ring_init(0,CPU_IF_RDD_DATA,...,64,16,0,0,data_rw)；main.c:1004-1023；rdd_cpu_rx.c:69-156 | 创建后打印 ring0 read/write idx（main.c:1028-1034） |
| 7 | RING_INTERRUPT_COUNTER[0]/coalescing timer[0] | timeout_us=10，max_packet_count=1 | rdd_cpu_rx_interrupt_coalescing_config(0,10,1)；main.c:1025-1027；rdd_cpu_rx.c:226-248 | 首次调用含 WMB+rnr wakeup；static 防重复 |
| 8 | UBUS_SLV RNR_INTR_CTRL ISR/IER + GIC | ISR/IER bit0=RXQ0；GIC SPI 128（物理 160） | main.c:725-746, 1038-1075；xrdp_drv_ubus_slv_ag.h:52-58 | ISR 写 1 清；IER RMW；退出清 bit/free_irq |
| 9 | LPORT/XLMAC/PHY（port 0，默认） | mac_drivers_set + mac_dev_add(GPHY=8) + mac_driver_init + mac_dev_init/enable | xrdp_m3_lport_bringup()；main.c:1120-1201；port/drivers/phys/mac_drv.c:64-97,138-178；mac_drv_lport.c:42-67,324-353 | 仅 stage3 末尾；lport_init_driver 不可回滚；qgphy_init 会 reset EGPHY |

### 4.3 Ring/描述符与中断参数细节
- PON_6858 常量：WAN0=0、LAN0..7=1..8、CPU0_VPORT=9..CPU6=15、FLOOD=16、WAN1=37、VIRTUAL=39、VPORT 总数 40；DATA ring id 0..15，FEED_RING_ID=16，FEED_RCYCLE=17，TX_RCYCLE=18（rdd_runner_proj_defs.h:50-76；rdd_cpu_rx.h:44-53）。
- 描述符：CPU_RX_DESCRIPTOR 4×u32=16B（rdp_cpu_ring_defs.h:141-236）；CPU_FEED_DESCRIPTOR 2×u32=8B（:238-253）。rdd_ring_init DATA 的 number_of_entries=(entries+31)>>5，FEED=(entries+31)>>6（rdd_cpu_rx.c:84-155）。
- rdp_cpu_ring_create_ring_ex 分配 descriptor 内存与 feed 预填（entries-1、shadow_write_idx=entries-1），data ring 清零（rdp_cpu_ring.c:462-611；rdp_cpu_ring_inline.h:545-640）。
- 中断：GIC-400 DT 3 cell；物理 XRDP queue0=SPI 160；支持层 bcm_legacy_irq_map 用 phys-SPI_TABLE_OFFSET(32)=128 调 irq_create_of_mapping，p68/p69 实测 virq 36（port/support/bcm_legacy_io_map.c:28-36）。M3 用 of_phandle_args[GIC_SPI,128,IRQ_TYPE_LEVEL_HIGH]（main.c:725-746）。
- RNR ISR bit0 由 data ring interrupt_id=0 触发；vendor 对应 IER bit rdd_rxq_idx、ISR 写 (1<<idx)（vendor rdpa_cpu_ex.c:351-387）。M3 用 IRQF_SHARED|IRQF_ONESHOT threaded IRQ：hard 读 ISR、确认 bit0、写 1 清、唤醒 thread；thread 排空最多 rx_budget 包并再清 ISR（main.c:792-846, 1038-1075）。
- 物理地址：XRDP 0x82000000 size 0xe51000，UBUS_MAPPED_XRDP 0x834d4000；LPORT 0x80138000 size 0x6000；queue0 物理中断 160，LPORT INTR 58/60。

## 5. RX 取帧、包解析与回收
- 取帧：xrdp_m3_irq_thread() 循环 rdp_cpu_ring_get_packet(0,&info)（main.c:806-846；rdp_cpu_ring.c:631-695）。BDMF_ERR_NO_MORE 表示空；其他错误计入 m3_rx_errors。
- 返回字段：info.vport 来自描述符 src_bridge_port；info.src_port=rdpa_port_vport_to_rdpa_if(vport)（M3 桩返回 rdpa_if_none，日志主要看 vport）；info.reason 6-bit；info.reason_data=flow_id；info.size；info.data 是 RDD_RSV_PHYS_TO_VIRT 后 pdata，帧起点 info.data+info.data_offset（ReadPacketFromRing 已 bdmf_dcache_inv；rdp_cpu_ring_inline.h:279-423；rdp_cpu_ring.c:877-892）。
- 打印：xrdp_m3_dump_pkt() 最多 dump_limit 个包（默认 16），含 RX#、ring、vport 名、src_port、reason、rdata、size、dst/src MAC（%pM）、etype；短于 14 字节只打印元数据（main.c:770-790）。
- 回收：每帧调用 rdp_recycle_buf_to_feed(PDATA_TO_PFKBUFF(info.data,BCM_PKT_HEADROOM))（main.c:827-829）；内部 PFKBUFF_TO_PDATA 写回 feed，feed full 经 gbpm_free_buf 释放，累计 128 次才更新硬件 write_idx（rdp_cpu_ring.c:1150-1171）。
- 计数/限速：atomic m3_rx_packets/m3_irq_count/m3_rx_errors；max_pkts>0 达到阈值时 thread 清 IER bit0 并打印 masked（main.c:834-844）。首测建议 rx_budget=16、dump_limit=8、max_pkts=32。
- hard handler 清一次 ISR，thread 结束再清一次；若 thread 期间又置位，ONESHOT 释放后再次进入 hard。

## 6. 上板步骤、判据与风险回滚

### 6.1 前置条件（由 pcie-radios/lead 执行，不在本代理范围）
- 专用 TFTP 内存启动 6.18 镜像；零 eMMC，断电仅用 hap.py，TFTP/串口单执行者。
- 镜像必须加载 bcm_lport_phys.ko（p70 modules.d 自动加载，或手动 `insmod /lib/modules/.../bcm_lport_phys.ko`），再加载 xrdp_m3_probe.ko；模块自身 modinfo 有 softdep pre，depmod/modprobe 路径可按依赖加载，但 insmod 不会自动拉依赖，p70 的加载脚本必须显式保证顺序。启动后 `lsmod | grep -E 'bcm_lport_phys|bcm_support_probe|bdmf_probe'` 确认三者在列。
- 不得加载 rdpa_core_probe/bcm_enet/dhd；不得手动 rmmod bcm_lport_phys/bdmf_probe/bcm_support_probe。
- 已有证据：M2 stage3 在 p67xrdp2 Boot2 成功；M3 stage3 在 p68/p69 成功到 IRQ armed（lead 反馈）；p69 无帧根因已定位为未初始化 LPORT/XLMAC/PHY，由本版 LPORT bring-up 修复。

### 6.2 建议执行顺序
1. 全新内存启动（p70）；确认 bcm_support_probe、bdmf_probe、bcm_lport_phys 已加载；先 `insmod xrdp_m3_probe.ko`（默认 stage=0）看只读 precheck、dpi/reserve/map 日志，然后 `rmmod xrdp_m3_probe`。
2. 重新启动后（或同一次启动确认只做一次写硬件）执行：`insmod xrdp_m3_probe.ko stage=3 enable_writes=1 rx_budget=16 dump_limit=8 max_pkts=32`（默认 lport_ports=0x1=port0；需要 port0..3 时显式 lport_ports=0xf，0 跳过）。不要先跑 stage=2 再跑 stage=3，不要同次启动重复 stage 3（含 LPORT）。
3. 检查 dmesg 顺序：xrdp_m3 版本/stage → M2 power/reset/remap → stage3: calling data_path_init → data_path_init returned 0 → rx_flow[295] before vport=40 / after vport=1 → vport_cfg[1]/[5] before/after sa/da en=1 miss=1 bridge_method=0 → rx_flow[287] after vport=5 → tables programmed → feed ring id=16 base=... entries=1024 → data ring id=0 base=... entries=64 → data ring0 idx after init: read=0 write=0 → xrdp-rx0: virq=36 hwirq=160 → requested irq=... RNR ier set rc=0 ier=... → CPU RX ready → `===== LPORT bring-up start (lport_ports=0x1, mux=GPHY) =====` → `lport: mac_drivers_set() rc=0` → `lport: mac_dev_add(LPORT=2, port=0, GPHY=8) -> ok rc=0` → `lport: mac_driver_init(LPORT) rc=0 ...`（bcm_lport_phys 内部应出现 MDIO!/MSBUS!/SERDES!/XLMAC!/QEGPHY!/RGMII!/LED!）→ `lport: LPORT mac_drv initialized=1 (XLMAC/PHY init done)` → `lport: mac_dev_init(port=0) rc=0` → `lport: mac_dev_enable(port=0, rx/tx=1/1) rc=0` → `===== LPORT bring-up done rc=0 (added=1 enabled=1; lport init NOT reversible) =====` → `stage3 complete: RX ready + LPORT bring-up OK`。
4. 注入最小帧：从宿主向板目标 MAC 发 ARP/ICMP，观察 `/proc/interrupts` 中 virq 36 增长、`dmesg | grep xrdp_m3` 出现 `RX#`、rx_pkts/irqs 变化。宿主若因 qgphy_init reset EGPHY 出现短暂 link down，等协商恢复（1Gbps）后再发。
5. 首帧判据：`RX#1 ring=0 vport=... src_port=... reason=... size>=14 dst=.. src=.. etype=..`，无 Oops/BUG/Call trace，rx_errors 不增长；达到 max_pkts 时出现 masked RXQ0 IRQ。
6. 清理：`rmmod xrdp_m3_probe`（清 IER/ISR bit0、free_irq；不撤销 LPORT/data_path_init/ring）；测试结束用既有 HAP 断电确认 ping FAIL，零 eMMC 写入。不要在卸载 xrdp_m3_probe 后 rmmod bcm_lport_phys。

### 6.3 无帧/失败排查顺序（写入前先读，不盲写）
1. 先看 LPORT 段：是否有 LPORT bring-up FAILED/done with errors，mac_drivers_set rc 非 0（可能 bcm_lport_phys 未加载或已初始化过）、mac_dev_add NULL、mac_driver_init rc 非 0 或 initialized=0；失败时常伴随 stage3 finished with LPORT bring-up rc=...；检查 lsmod 与 bcm_lport_phys 的 MDIO!/XLMAC!/QEGPHY! 日志是否出现。若 bcm_lport_phys 缺失，不要同次继续写硬件，记录后重启并在 p70 修正依赖。
2. 确认宿主链路 UP（qgphy reset 后重新协商）、arp -a、对端抓包；排除防火墙/ICMP 入站拦截，改用 ARP 或发包工具。
3. 读 /proc/interrupts：IRQ 无增长 → 未到 GIC（物理口/XLIF/BBH 仍不通）；增长但无 RX# → 进入 ISR 但 ring 空/读指针问题。
4. 读 RNR ISR/IER/ISM（0x80/0x88/0x8c 相对 UBUS_SLV）：IER bit0=1、ISR 其他 bit、GIC mask。
5. 读 RDD RING_DESCRIPTOR_TABLE[0]、FEED_RING_DESCRIPTOR[0] 的 read/write idx、data ring write_idx 是否递增。
6. 确认 rx_flow[295]=vport1、rx_flow[287]=vport5；vport 1/5 VPORT_CFG da/sa miss=ACTION_TRAP；reason→TC、TC→RXQ 为 0；VPORT_TO_CPU_OBJ=0；port0→BB_ID_RX 39→flow 295 与 4.1 一致。
7. 仍无帧再按 lead 决策做 4.1.51 只读 dump（LPORT/XLMAC/EMAC/BBH/vport/runner 与 dmesg）反推，不盲写未知寄存器。

### 6.4 风险与不可回滚点
- LPORT bring-up 不可回滚：lport_init_driver() 会初始化 MDIO/MSBUS/SERDES/XLMAC/QEGPHY/RGMII/LED 并置 initialized=1；qgphy_init 会 reset EGPHY（port0 链路可能短暂 down，需重新协商，可能影响宿主测试连接）。MAC 驱动未提供 deinit/remove 回滚；重启/断电才恢复 CFE 初态。rmmod xrdp_m3_probe 只清 IRQ，不撤销 LPORT。
- mac_drivers_set() 只在本次启动首次成功；若 bcm_lport_phys 或其它路径已注册过，重复调用可能返回非 0，本模块会报 FAILED 并跳过后续。mac_driver_init 对未注册驱动也返回 0，本实现用 initialized 字段判错。
- 依赖 rootfs 精简版 bcm_lport_phys.ko：本构建用本地 port/drivers/Module.symvers 解析 4 个符号；若精简版 ko 的符号版本/ABI 与本地构建不一致，insmod 可能出现 disagrees about version of symbol 或运行时异常；上板前由 pcie-radios 核对 rootfs ko 的 modinfo/vermagic 与导出符号。已加载但模块 init 报未知符号时不要反复重试写入。
- M3 stage3 复用 M2 破坏性初始化：BPCM SR 复位、RNR SRAM/微码重写、FPM init_mem、QM/BBH/DISP/NATC/TCAM 重配均非幂等；同次启动重复执行会破坏运行态。唯一安全恢复是重启/断电。
- M3 不写 eMMC、不访问 block/MTD、不建 netdev；但硬件表/ring 在 rmmod 后保留，feed 1024 项约 2 MiB 级 BPM 缓冲不释放，重复加载会耗尽 BPM/内存；每启动周期只加载一次 stage3。LPORT 失败后亦不可同次重试 stage3。
- 已知边界：若 xrdp_m3_irq_setup() 在 request_threaded_irq 成功后因 ier_set 非 0 返回错误，init 失败路径不会 free_irq（accessor 恒返回 0，风险低）；feed ring 缓冲不足则 create ring 失败返回 -EIO，已建 ring 不清理。
- stage 5 冷启动使用会读写未初始化 XRDP，属禁止用法；且 stage5 不做 LPORT，不应作为物理口 bring-up 手段。
- lport_ports 仅支持 bits0..3（port0..3，全部按 GPHY/EGPHY mux=8 处理）；port4 是 XFI 且不在掩码内，本版不拉 port4。若宿主实际接 port4，需要另行设计 XFI mux/端口号再上板，不能靠 lport_ports=0x10。

## 7. 待 lead/板测决策项
1. p70 镜像的模块加载顺序：确认 modules.d 在 xrdp_m3_probe 之前自动加载 bcm_lport_phys.ko，并确认 rootfs 精简版 bcm_lport_phys 与本地 Module.symvers ABI 兼容；加载失败时是否允许手动 insmod 该依赖（由 pcie-radios 执行）。
2. 首测 port 拓扑：默认 lport_ports=0x1（port0，XLMAC1_0_RGMII，flow 295→LAN0 vport1）。若宿主实际接在 port1..3，使用 lport_ports=0xf 前需确认对应 BB_ID_RX/flow 映射；若接 port4/XFI，本版不覆盖，需新任务。
3. LPORT bring-up 失败（尤其 mac_drivers_set/mac_dev_add 非 0 或 initialized=0）时，是否按当前非致命策略保留 RX armed 供抓日志，还是要求下次改回致命错误并在 init 失败前不建 IRQ；本版按 lead 指示采用非致命 + 日志。
4. 是否接受 qgphy_init reset EGPHY 导致的短暂断链与 port0 单口 bring-up；测试完成后不 rmmod bcm_lport_phys、靠重启/断电恢复。
5. 是否接受 M3 退出不清 ring/BPM/LPORT、每启动只加载一次 stage3 的测试模型（当前实现）。

## 8. 精确源码引用索引
- M3 主实现：port/xrdp/xrdp_m3_probe_main.c:82-104（参数/宏）、:136-169（LPORT ABI 结构/断言/extern）、:376-436（dpi）、:465-518（remap）、:529-548（RNR 回读）、:653-713（M2 power/reset）、:715-723（precheck）、:725-746（GIC 映射）、:770-790（包打印）、:792-804（hard IRQ）、:806-846（thread/回收/max_pkts）、:848-872（reason/TC/vport 表）、:880-975（RX_FLOW/VPORT_CFG 修正与打印）、:977-1036（ring/coalescing/ring idx 打印）、:1038-1075（request IRQ/IER/ISR）、:1077-1097（run_m3_rx）、:1099-1111（mac_dev init/enable 包装）、:1120-1201（xrdp_m3_lport_bringup）、:1203-1258（run_stage3 + LPORT 调用/非致命语义）、:1260-1318（init/参数校验/stage 分发）、:1320-1334（exit）、:1336-1343（模块元数据/softdep）。
- LPORT 相关：port/drivers/Module.symvers（仅导出 mac_drivers_set/mac_driver_init/mac_dev_add/mac_dev_del）；port/drivers/phys/mac_drv.c:64-97（mac_driver_init/mac_drivers_set）、:138-178（mac_dev_add）；port/drivers/phys/mac_drv_lport.c:42-67（init/enable）、:324-353（dev_add/drv_init 调 lport_init_driver 并置 initialized=1）、:389-408（mac_drv_lport 定义）；port/drivers/lport/lport_drv.c:780（lport_init_driver，不可回滚）；port/drivers/lport/lport_defs.h:88-90（PORT_GPHY=8）、:159-167（状态结构）；vendor/broadcom-sdk/shared/opensource/include/drv/phys/mac_drv.h:122-175（ABI 结构）、:185-199（mac_dev_init/enable）、:284-315（dev_add/init helper）；port/support/compat_shims.c:123-124（空的 mac_drv_unimac）。
- Ring/取帧/回收：port/xrdp/gen-src/rdp_subsystem/rdp_cpu_ring.c:462-611（create_ring_ex）、:631-695（get_packet）、:877-892（read_packet_refill）、:1150-1171（rdp_recycle_buf_to_feed）；rdp_cpu_ring_inline.h:279-423（ReadPacketFromRing）、:545-640（buffers_init）；rdp_cpu_ring_defs.h:141-253（描述符）。
- RDD：port/xrdp/gen-src/rdd/rdd_common.c:127-152（rdd_rx_flow_cfg 与 first_time 全表置 vport40）；rdd_ag_processing.c:55-86（vport_cfg get/set）；rdd_ag_processing.h:44-61；rdd_cpu_rx.c:53-67（interrupt DDR）、:69-156（rdd_ring_init）、:182-200（默认 0xff）、:226-248（coalescing）、:315-335（表 setter）；rdd_init.c:970-1073（data_structures_init，含 :1015-1017 队列使能、:1066 cpu_proj_init）；rdd_bridge.c:91-110（ACTION_TRAP）；rdd_ag_cpu_rx.c:37-45（reason→TC）；rdp_subsystem/data_path_init.c:2290-2349（rdp_block_enable）。
- 生成来源与历史证据：port/xrdp/gen-src.py（108 个 GPL .c+110 头）；port/xrdp/gen-src/objects.mk；port/xrdp/M1-INTEGRATION.md §10（M1 板测）；port/xrdp/M2-AUDIT.md §4-§6（M2 写集与幂等性）；port/enet/UNIMAC-FEASIBILITY.md §2.4/§2.5（LPORT/XLMAC/PHY 与 XRDP 通路）；lead p68/p69 上板日志（port/owrt-test/logs/ 下）。