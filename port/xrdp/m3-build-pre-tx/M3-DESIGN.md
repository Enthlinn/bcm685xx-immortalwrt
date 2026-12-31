# XRDP M3 CPU RX / trap 探针设计与上板判据（BCM6858 / BGW320-505）

日期：2026-12-23；版本：m3-2026-12-23-multiport（p72）；范围：port/xrdp 离线设计与构建。本文件只描述离线实现与上板判据；未由本代理执行上板、TFTP 或串口操作。

## 1. 结论先行

- 交付物（multiport 版）：port/xrdp/xrdp_m3_probe.ko，大小 5,820,960 字节，sha256 = fd5b47332d6c1e6acdf808d217496d6cb0da7cdbadc8e0de020372800a9ddbdf；主源码 port/xrdp/xrdp_m3_probe_main.c 1,559 行，47,134 B，sha256 = 4beb91231270ae6577e719f0b32450bb2ce58a4eadb8373ff6f8a0cc9f2596f8。M1 xrdp_poc_probe.ko（57a9efa0...）与 M2 xrdp_m2_probe.ko（c7b994ed...）未改动。上一 PHY 版（5,818,688 B，def8e12b...）备份在 m3-build-pre-p72/ 与 m3-build/xrdp_m3_probe.ko.v4-phy-frozen；更早 LPORT 版（31d73e59...）在 m3-build/xrdp_m3_probe.ko.v3-lport-frozen，v2（4f3c9e38...）和 .prev（91a05967...）保留。
- 默认加载完全只读：stage 默认 0，enable_writes 默认 false，lport_ports 默认 0x1（port0），phy_init 默认 true；phy_addr 参数已移除，EGPHY 地址固定为 port+1。stage 0/1 不写硬件；stage 2/3/5 必须显式 enable_writes=1（xrdp_m3_probe_main.c:88-116, 1476-1534）。
- stage 3 先完整执行 M2 的 BPCM 上电/SR 复位（含 readback 校验，失败即中止）、RU remap、data_path_init()+token credits，再执行 M3 的 RX_FLOW 5 口/VPORT_CFG 1..5 修正、RDD 路由表、ring、IRQ（main.c:1139-1159, 1419-1474），最后调用 xrdp_m3_lport_bringup() 按 lport_ports 位图（bits0..3）拉起物理口，并对每个 enable 成功的口初始化对应 EGPHY（addr=port+1；main.c:1320-1417, 1242-1311, 1467）。必须从全新启动进入 stage 3 一次；不能在同一启动中先跑 M2 stage 3 再跑 M3 stage 3。
- **p69 结论（lead 上板日志）**：stage3 的 RX_FLOW 295→vport1、VPORT_CFG 1/5 sa/da en + miss=ACTION_TRAP、reason→TC0→RXQ0、feed/data ring base、virq36/hwirq160、IER=1 均正确，但宿主 ARP 注入时 IRQ36=0 无帧。根因是 XRDP-only 镜像只加载 bcm_support_probe+bdmf_probe，未初始化 LPORT/XLMAC/PHY；4.1 参考路径为 bcm_enet_init→mac_drivers_set→bp_parse→mac_drivers_init→phy_drivers_init→lport_init_driver（打印 MDIO!/MSBUS!/SERDES!/XLMAC!/QEGPHY!/RGMII!/LED!）拉起 XLMAC RX。
- **p70/p71 结论与 multiport 动机**：p70 加载 bcm_lport_phys 后 LPORT bring-up rc=0 但 port0 link down；根因是 mac_drv_lport.c 只做 lport_init_driver+XLMAC/QEGPHY reset+stats+rxtx enable，不调用 phy_drv 框架。p71 补 EGPHY(port0,addr1) 后 PHY poll[23] link=1 speed=1000 duplex=full，但宿主 if20 仍 Disconnected。复核确认宿主 .100 实际接板 Port1（CFE set_port 1；p65 Linux port_1 注册 eth4，而 br-lan 只含 eth0/eth1），p71 只初始化 port0，port0 partner 非宿主。故本版泛化：lport_ports bits0..3 全部走 MAC_TYPE_LPORT=2、mux PORT_GPHY=8，每个 enable 成功的口各自 phy_dev_add(PHY_TYPE_6858_EGPHY=5, addr=port+1) 并轮询；默认仍 0x1，p72 测试显式传 lport_ports=0xf（确保 port1/addr2 被初始化）。
- **PHY bring-up 实现**：xrdp_m3_phy_drivers_init() 在所有启用口 mac_dev_enable 成功后只调用一次：phy_drivers_set()（rc 非 0 只记录，可能已注册）→ phy_driver_init(PHY_TYPE_6858_EGPHY=5)；随后对每个 enabled_ports[i] 调 xrdp_m3_phy_bringup(i)：addr=i+1，phy_dev_add(PHY_TYPE_6858_EGPHY, addr, NULL) 失败则 phy_dev_get 复用，仍 NULL 返回 -ENODEV；mii_type=PHY_MII_TYPE_GMII(3)、meta_id=addr|MAC_IF_GMII(3<<23)、phy_drv->bus_drv=bus_drv_get(BUS_TYPE_6858_LPORT=7)；打印带 port/addr 的 MDIO reg0/1/9/10 before；phy_dev_init() 后 msleep(100)，每 100ms 轮询 phy_dev_read_status() 最多 30 轮；未 link 再 msleep(200) 后二次 phy_dev_init()+msleep(100)+轮询 30 轮；随后 phy_dev_print_status() 与 MDIO after，最终打印 xrdp-m3: PHY port=... addr=... rc=... rc2=... status_rc=... link=... speed=... duplex=...（main.c:1200-1311, 1242-1251, 1390-1401）。
- **LPORT bring-up 实现**：xrdp_m3_lport_bringup() 按 lead 提供的 ABI 调用 bcm_lport_phys 导出符号：mac_drivers_set() → 对 lport_ports 位图 bits0..3 中每口 mac_dev_add(MAC_TYPE_LPORT=2, port, (void*)PORT_GPHY=8) → mac_driver_init(MAC_TYPE_LPORT) 只调用一次（检查 first->mac_drv->initialized，因无驱动也返回 0）→ 逐设备 mac_dev_init()/mac_dev_enable()，记录 enabled_ports 位图；随后 PHY 驱动全局初始化一次，再仅对 enabled_ports 逐口 PHY bring-up；每一步打印 rc 并输出带 ===== 的分隔标记（main.c:1161-1173, 1320-1417）。mac_drv.h 为 DUAL/GPL 且拉入 os_dep.h，故 main 本地定义 ABI 兼容 struct 并加编译期 sizeof/offsetof 断言（sizeof=24、init offset=24、enable offset=32；main.c:155-178）。
- **LPORT/PHY 失败语义**：LPORT/PHY bring-up 在 RX ring/IRQ 已建立后运行；若 LPORT 返回非 0，stage3 只打印错误并仍返回 0，保持模块加载（否则 init 失败不会执行 module_exit，会让已注册 threaded IRQ 指向已卸载代码）；单口 PHY 失败不回滚 LPORT，逐口日志为 lport: portN PHY bring-up rc=… (non-fatal)，RX 保持 armed（main.c:1390-1401, 1467-1472）。失败后不要同次启动重试 stage3，应 rmmod/重启后再试。
- M3 新增硬件写集：RX_FLOW 295→LAN0、289→LAN1、291→LAN2、293→LAN3、287→LAN4（首次调用同时全表 320 项置 vport40）、VPORT_CFG vport1..5 全部重写、RDD trap 路由表（reason→TC、TC→RXQ、VPORT→CPU_OBJ）、feed ring 16、data ring 0、RNR 中断 IER/ISR 与 GIC IRQ 请求（继承自 v2 冻结版）；BPCM SR 控制新增 readback/重试（sr_release 直接写 0xffffffff，失败 ~1s 后中止于 data_path_init 前）；LPORT/PHY 版新增按 lport_ports 位图（默认 port0；0xf 覆盖 port0..3）的 lport_init_driver→XLMAC/PHY/mux/led 初始化与 RX/TX enable，以及每个启用口 EGPHY（addr=port+1）的 MDIO 初始化/自协商/状态轮询（BMCR reset+AN、caps/speed、RDB shadow AFE、auto-mdix/wirespeed、APD/EEE）。
- 预期接收通路：LAN 物理口→LPORT/XLMAC→EGPHY link→XLIF→BBH_RX→Runner(parser/L2/miss=ACTION_TRAP)→reason_to_tc→TC_TO_CPU_RXQ→CPU RXQ0→data ring 0→RNR ISR bit0→GIC SPI 160→Linux virq 36→threaded ISR→rdp_cpu_ring_get_packet(0)→回收至 feed ring 16。
- 未验证假设（不得当作已证事实）：port1..3 的 EGPHY MDIO 地址 2..4 分别对应 boardparms MAC_IF_GMII/LPORT 拓扑（p72 通过 lport_ports=0xf 首次实测）；flow 289/291/293 对应 port1..3（来自 lead 给定映射）；首轮 mii_init 的 BMCR reset 后需二次 init 才能 link（p71 port0 已见）；p70 rootfs 精简版 bcm_lport_phys.ko（1,703,504 B）的 phy_drv ABI/符号版本与本地 port/drivers/Module.symvers 一致（p71 port0 PHY 已见）；port0/port4 的 BB_ID_RX 39/31 来自 4.1.51 CFE 源码；port4/XFI 不在 lport_ports bits0..3 范围内，本版仅写 RX_FLOW 287→vport5 而未拉 port4。

## 2. 交付物、构建与符号审计

| 项 | 值 |
| --- | --- |
| M3 模块 | port/xrdp/xrdp_m3_probe.ko（5,820,960 B，sha256 fd5b47332d6c1e6acdf808d217496d6cb0da7cdbadc8e0de020372800a9ddbdf） |
| M3 主源码 | port/xrdp/xrdp_m3_probe_main.c（1,559 行，47,134 B，sha256 4beb91231270ae6577e719f0b32450bb2ce58a4eadb8373ff6f8a0cc9f2596f8） |
| 复用源码 | port/xrdp/gen-src（108 个 GPL .c + 110 头）、xrdp_poc_stubs.c（10 个专有符号桩）、M2 逻辑内联到 M3 main |
| Makefile 分支 | port/xrdp/Makefile:12-14（XRDP_BUILD_M3=1 → obj-m=xrdp_m3_probe.o，输出到独立 MO）；:29-31 KBUILD_EXTRA_SYMBOLS 含 support/bdmf/drivers 三个 Module.symvers |
| 构建日志 | port/xrdp/logs/m3-build.log（2,406 行，249,813 B，sha256 eb3ae6c6941014b535c0ec38335181bf8cc1c79489b695ed147e39108994141f；清理 m3-build 后全量重建；112 次 CC，0 error；191 编译器 warning + 1 modpost missing MODULE_DESCRIPTION；main.c 0 warning；末尾 BUILD_RC=0） |
| 符号审计 | port/xrdp/logs/m3-audit.log（本次重生成；新 sha/大小、75 个未定义符号、禁止符号 NONE、23 个 ksymtab、LPORT/PHY 符号/行号；详见文件） |
| 旧版备份 | m3-build-pre-p72/{xrdp_m3_probe.ko,m3-build.log,m3-audit.log,M3-DESIGN.md}（def8e12b.../09ea7378.../2bb9f01b.../2b5fbd78...）；m3-build/xrdp_m3_probe.ko.v4-phy-frozen（def8e12b...，5,818,688 B）、.v3-lport-frozen（31d73e59...，5,803,488 B）、.v2-frozen（4f3c9e38...，5,796,840 B）、.prev（91a05967...，5,781,744 B）；m3-build-pre-phy/ 保留更早（PHY 前）源码/产物；logs/m3-build-v2-frozen.log、logs/m3-audit-v2-frozen.log |
| LPORT/PHY 依赖 | port/drivers/bcm_lport_phys.ko（本地 2,998,616 B；rootfs 精简版 1,703,504 B md5 b58515e7...，无 init_module，depends bcm_support_probe）；必须先加载或由 modules.d 自动加载；PHY 使用同一 ko 导出的 8 个 phy/bus 符号 |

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
- modinfo：license GPL；depends bcm_lport_phys,bcm_support_probe,bdmf_probe；softdep pre: bcm_support_probe bdmf_probe bcm_lport_phys；vermagic 6.18.69 SMP mod_unload aarch64；参数 stage:int、enable_writes:bool、rx_budget:int、dump_limit:int、max_pkts:int、lport_ports:int、phy_init:bool（phy_addr 已移除，main.c:88-116）。
- nm -u 共 75 个：kernel 35、bcm_support_probe 18、bdmf_probe 10、bcm_lport_phys 12；12 个为 mac_dev_add/del、mac_drivers_set、mac_driver_init、phy_drivers_set、phy_driver_init、phy_dev_add、phy_dev_get、phy_dev_print_status、bus_drv_get、apd_enabled、eee_enabled；无 rdpa_*、bgw_*、bcm_pmc_xrdp_init、g_rdd_trace、phy_addr（logs/m3-audit.log）。kernel 端含 of_find_compatible_node、irq_create_of_mapping、request_threaded_irq、free_irq、msleep。编译期 include 新增 vendor 头 bus_drv.h、phy_drv.h（main.c:53-56，仅 -I，不复制进 port/xrdp）。
- 导出符号 23 个（__ksymtab）。gen-src 未改动。

## 3. 模块分级、参数与失败行为

| stage | 写硬件 | 行为 | 源码 |
| --- | --- | --- | --- |
| 0（默认） | 否 | 只读 precheck（PLL/BPCM/reserve/map/dpi/remap 计划） | main.c:764-772, 1500-1503 |
| 1 | 否 | 只做进程内 RU block 地址 remap | main.c:1504-1511 |
| 2 | 是（需 enable_writes=1） | M2 的 XRDP/QM/RC_QUAD 上电/等待/SR 复位 + UBUS RQ0..3 credits + RNR 只读回读 | main.c:702-762, 1512-1519 |
| 3 | 是（需 enable_writes=1） | 先执行 M2 完整 stage2（BPCM SR readback 校验）→remap→data_path_init→两笔 post-init token；成功后 run_m3_rx()（RX_FLOW 5 口/VPORT_CFG 1..5/RDD 表/ring/IRQ）；末尾 xrdp_m3_lport_bringup() 按 lport_ports 位图启用口，再对每个启用口调 PHY bring-up | main.c:1419-1474, 1521, 1320-1415, 1242-1317 |
| 5 | 是（需 enable_writes=1） | 修复专用：不重跑 power_reset/data_path_init，只做 precheck→软件 remap→RNR 回读→flow/vport 修正→RDD 表→新 ring→IRQ；**不执行 LPORT/PHY bring-up** | main.c:1522-1530, 1139-1158 |

- 参数校验：stage 不在 {0,1,2,3,5} 返回 -EINVAL；lport_ports 超出掩码 0x0f 返回 -EINVAL；stage 2/3/5 且 enable_writes=0 返回 -EPERM（main.c:1483-1496）。phy_addr 参数已移除。
- stage 3 中 M2/RX 配置失败直接返回错误；run_m3_rx() 按“flow/vport 修正→表→ring→IRQ”执行（main.c:1139-1159）。若中断请求成功后的 IER 写返回非 0，当前代码未 free_irq 就返回错误（生成的 ier_set 恒返回 BDMF_ERR_OK，风险低）。
- LPORT bring-up 位于 RX 全部成功之后，失败仅告警并返回 0（见 §1，main.c:1467-1472）；若 lport_ports=0 打印 skipped 返回 0。PHY bring-up 仅对 enabled_ports 中 mac_dev_enable 成功的口调用（main.c:1390-1401），phy_init=0 跳过；单口 PHY 失败同样非致命且不改 LPORT 返回值。
- **stage 5 不适用于 LPORT/PHY**：stage 5 只调用 run_m3_rx()（main.c:1530），不调 xrdp_m3_lport_bringup()/xrdp_m3_phy_bringup()；p71 板子已有旧 port0 LPORT/PHY 初始化，故必须用 p72 全新启动跑 stage 3（lport_ports=0xf、phy_init=1），不能在同启动用 stage5 期待物理口被拉起。
- stage 5 约束：假设 XRDP/QM/RNR/BBH/RDD 已由 data_path_init 初始化，绝不可冷启动使用；旧 ring 的 BPM 缓冲泄漏约 2–3 MiB，新 ring 覆盖 RDD descriptor 表并重新注册 virq 36。
- 模块退出（main.c:1536-1550）：清 IER/ISR bit0、free_irq()；不删除 ring、不释放 BPM、不回滚 data_path_init/LPORT/PHY 状态；不 rmmod bcm_lport_phys。卸载后硬件表与 LPORT/XLMAC/EGPHY 保持配置，重启/断电才恢复 CFE 初态。
- M3 不注册 netdev、不建 TX 路径、不访问 eMMC/MTD/block；包读出后打印并回收，不进入协议栈。

## 4. 硬件写集与关键寄存器/表

### 4.1 stage 3 依赖的既有写集（M2，不重复）
- 完整写集见 port/xrdp/M2-AUDIT.md §4-§6：BPCM 上电/SR、UBUS decode WIN0/WIN1、FPM/QM/RNR/BBH_RX/TX（仅 LAN0..7，不访问 PON）、SBPM/CNPL/SDMA/DISP/NATC/HASH，最后 rdp_block_enable()。
- rdd_data_structures_init()（gen-src/rdd/rdd_init.c:970-1073）先 rdd_cpu_if_init()（写 CPU RX/RECYCLE 中断 DDR 地址，gen-src/rdd/rdd_cpu_rx.c:53-67），再 rdd_bridge_ports_init()（vport 0..39 SA/DA miss=ACTION_TRAP，rdd_bridge.c:91-110），最后使能 QM_QUEUE_CPU_RX/COPY_NORMAL/COPY_EXCLUSIVE（rdd_init.c:1015-1017）。非 CFE 的 rdd_cpu_proj_init() 把 TC_TO_CPU_RXQ/EXC/VPORT_TO_CPU_OBJ 写成 0xff（rdd_init.c:927-941；rdd_cpu_rx.c:182-200），M3 必须重写。
- **BPCM SR 控制更新（p72）**：xrdp_power_reset() 先对 6 个 PMB 口 power_on + wait_powered，再 sr_clear（写 reg&0xffffff00，readback 至多 10 次×10ms，不匹配返回 -EIO），再 sr_release（每轮直接写 0xffffffff，readback 必须等于 0xffffffff，至多 100 次×10ms≈1s，失败返回 -EIO）；任一步失败 run_stage3() 不调用 data_path_init（main.c:636-700, 702-762, 1428-1433）。p71 实测 0x10d 初始 sr_control=0xff，其余为 0xffffffff。

### 4.2 M3 新增写集

| 顺序 | 对象 | 值/尺寸 | 调用与源码 | 幂等性/说明 |
| --- | --- | --- | --- | --- |
| 0 | RDD_RX_FLOW_TABLE（320 项，2B） | 首次调用全表置 vport=40；flow 295→vport1、289→vport2、291→vport3、293→vport4、287→vport5 | rdd_rx_flow_cfg()；main.c:929-940, 982-1003；gen-src/rdd/rdd_common.c:127-152 | 唯一 GPL 写者；旧 M3 漏调是 p68 无帧根因；覆盖写幂等 |
| 0b | RDD_VPORT_CFG[1..5]（6B） | sa/da lookup en=1、sa/da miss=ACTION_TRAP(1)、bridge_and_vlan_lookup_method=0 | main.c:942-945, 1005-1037；gen-src/rdd/rdd_ag_processing.c:55-86 | entry_set 不含 bridge method，单独 get/set bridge method；失败返回错误 |
| 1 | RDD_CPU_REASON_TO_TC[0..63] | 全 0（TC0） | rdd_ag_cpu_rx_cpu_reason_to_tc_set()；main.c:897-921；rdd_ag_cpu_rx.c:37-45 | GPL data_path_init 不写此表；覆盖写，影响所有 reason |
| 2 | RDD_TC_TO_CPU_RXQ[0..63] | 全 0（host RXQ0） | rdd_cpu_tc_to_rxq_set(p,tc,0)，p=0..7,tc=0..7；main.c:897-921；rdd_cpu_rx.c:315-320 | 覆盖写；含 port7 尾 8 项（setter 无边界检查） |
| 3 | RDD_EXC_TC_TO_CPU_RXQ[0..63] | 全 0 | rdd_cpu_exc_tc_to_rxq_set()；main.c:897-921；rdd_cpu_rx.c:322-328 | 清掉 0xff |
| 4 | RDD_VPORT_TO_CPU_OBJ[0..39] | 全 0（CPU_OBJ0） | rdd_cpu_vport_cpu_obj_set()；main.c:897-921；rdd_cpu_rx.c:330-335 | 清掉 0xff |
| 5 | CPU FEED ring 16 描述符表 entry0 | 1024 项，8B/项，base=feed_base，write_idx=1023，interrupt_id=16，threshold=0x2000 | rdp_cpu_ring_create_ring_ex(16,feed,1024,...)；rdd_ring_init(16,CPU_IF_RDD_FEED,...,1024,8,16,1023,feed_rw)；main.c:1039-1064；rdd_cpu_rx.c:69-156 | 首次建一次；buffers_init 预填 entries-1 个 GBPM 缓冲 |
| 6 | CPU DATA ring 0 描述符表[0] | 64 项，16B/项，base=data_base，read/write=0，interrupt_id=0 | create_ring_ex(0,data,64,...)；rdd_ring_init(0,CPU_IF_RDD_DATA,...,64,16,0,0,data_rw)；main.c:1066-1088；rdd_cpu_rx.c:69-156 | 创建后打印 ring0 read/write idx（main.c:1091-1096） |
| 7 | RING_INTERRUPT_COUNTER[0]/coalescing timer[0] | timeout_us=10，max_packet_count=1 | rdd_cpu_rx_interrupt_coalescing_config(0,10,1)；main.c:1087-1089；rdd_cpu_rx.c:226-248 | 首次调用含 WMB+rnr wakeup；static 防重复 |
| 8 | UBUS_SLV RNR_INTR_CTRL ISR/IER + GIC | ISR/IER bit0=RXQ0；GIC SPI 128（物理 160） | main.c:774-795, 1100-1138；xrdp_drv_ubus_slv_ag.h:52-58 | ISR 写 1 清；IER RMW；退出清 bit/free_irq |
| 9 | LPORT/XLMAC（lport_ports bits0..3，默认 0x1） | mac_drivers_set + 每选中口 mac_dev_add(LPORT=2,port,GPHY=8) + mac_driver_init 一次 + 逐口 mac_dev_init/enable | xrdp_m3_lport_bringup()；main.c:1161-1173, 1320-1417；port/drivers/phys/mac_drv.c:64-97,138-178；mac_drv_lport.c:42-67,324-353 | 仅 stage3 末尾；lport_init_driver 不可回滚；qgphy_init 会 reset EGPHY；p72 用 lport_ports=0xf 覆盖 port0..3 |
| 10 | EGPHY port0..3（每个启用口，addr=port+1） | MDIO 写：BMCR reset/AN、ADVERTISE/CTRL1000、RDB shadow AFE 校准、auto-mdix/wirespeed、APD/EEE；读 reg0/1/9/10；轮询 link/speed/duplex | xrdp_m3_phy_drivers_init()/xrdp_m3_phy_bringup()；main.c:1200-1311, 1242-1251；port/drivers/phys/phy_drv.c:102,113,288,341；phy_drv_6858_egphy.c；phy_drv_mii.c:269；phy_drv_brcm.c:76-132；bus_drv.c:83；bus_drv_6858.c | 仅 stage3；phy_drivers_set/phy_driver_init 全局一次；每口 mac_dev_enable 成功后；失败非致命；phy_init=0 可关；首轮未 link 时二次 init |

### 4.3 Ring/描述符与中断参数细节
- PON_6858 常量：WAN0=0、LAN0..7=1..8、CPU0_VPORT=9..CPU6=15、FLOOD=16、WAN1=37、VIRTUAL=39、VPORT 总数 40；DATA ring id 0..15，FEED_RING_ID=16，FEED_RCYCLE=17，TX_RCYCLE=18（rdd_runner_proj_defs.h:50-76；rdd_cpu_rx.h:44-53）。
- 描述符：CPU_RX_DESCRIPTOR 4×u32=16B（rdp_cpu_ring_defs.h:141-236）；CPU_FEED_DESCRIPTOR 2×u32=8B（:238-253）。rdd_ring_init DATA 的 number_of_entries=(entries+31)>>5，FEED=(entries+31)>>6（rdd_cpu_rx.c:84-155）。
- rdp_cpu_ring_create_ring_ex 分配 descriptor 内存与 feed 预填（entries-1、shadow_write_idx=entries-1），data ring 清零（rdp_cpu_ring.c:462-611；rdp_cpu_ring_inline.h:545-640）。
- 中断：GIC-400 DT 3 cell；物理 XRDP queue0=SPI 160；支持层 bcm_legacy_irq_map 用 phys-SPI_TABLE_OFFSET(32)=128 调 irq_create_of_mapping，p68/p69 实测 virq 36（port/support/bcm_legacy_io_map.c:28-36）。M3 用 of_phandle_args[GIC_SPI,128,IRQ_TYPE_LEVEL_HIGH]（main.c:774-795）。
- RNR ISR bit0 由 data ring interrupt_id=0 触发；vendor 对应 IER bit rdd_rxq_idx、ISR 写 (1<<idx)（vendor rdpa_cpu_ex.c:351-387）。M3 用 IRQF_SHARED|IRQF_ONESHOT threaded IRQ：hard 读 ISR、确认 bit0、写 1 清、唤醒 thread；thread 排空最多 rx_budget 包并再清 ISR（main.c:841-895, 1100-1137）。
- 物理地址：XRDP 0x82000000 size 0xe51000，UBUS_MAPPED_XRDP 0x834d4000；LPORT 0x80138000 size 0x6000；queue0 物理中断 160，LPORT INTR 58/60。

## 5. RX 取帧、包解析与回收
- 取帧：xrdp_m3_irq_thread() 循环 rdp_cpu_ring_get_packet(0,&info)（main.c:855-895；rdp_cpu_ring.c:631-695）。BDMF_ERR_NO_MORE 表示空；其他错误计入 m3_rx_errors。
- 返回字段：info.vport 来自描述符 src_bridge_port；info.src_port=rdpa_port_vport_to_rdpa_if(vport)（M3 桩返回 rdpa_if_none，日志主要看 vport）；info.reason 6-bit；info.reason_data=flow_id；info.size；info.data 是 RDD_RSV_PHYS_TO_VIRT 后 pdata，帧起点 info.data+info.data_offset（ReadPacketFromRing 已 bdmf_dcache_inv；rdp_cpu_ring_inline.h:279-423；rdp_cpu_ring.c:877-892）。
- 打印：xrdp_m3_dump_pkt() 最多 dump_limit 个包（默认 16），含 RX#、ring、vport 名、src_port、reason、rdata、size、dst/src MAC（%pM）、etype；短于 14 字节只打印元数据（main.c:819-839）。
- 回收：每帧调用 rdp_recycle_buf_to_feed(PDATA_TO_PFKBUFF(info.data,BCM_PKT_HEADROOM))（main.c:876-877）；内部 PFKBUFF_TO_PDATA 写回 feed，feed full 经 gbpm_free_buf 释放，累计 128 次才更新硬件 write_idx（rdp_cpu_ring.c:1150-1171）。
- 计数/限速：atomic m3_rx_packets/m3_irq_count/m3_rx_errors；max_pkts>0 达到阈值时 thread 清 IER bit0 并打印 masked（main.c:883-893）。首测建议 rx_budget=16、dump_limit=8、max_pkts=32。
- hard handler 清一次 ISR，thread 结束再清一次；若 thread 期间又置位，ONESHOT 释放后再次进入 hard。

## 6. 上板步骤、判据与风险回滚

### 6.1 前置条件（由 pcie-radios/lead 执行，不在本代理范围）
- 专用 TFTP 内存启动 6.18 镜像；零 eMMC，断电仅用 hap.py，TFTP/串口单执行者。
- 镜像必须加载 bcm_lport_phys.ko（p70/p71 已由 modules.d 自动加载，或手动 `insmod /lib/modules/.../bcm_lport_phys.ko`），再加载 xrdp_m3_probe.ko；模块自身 modinfo 有 softdep pre，depmod/modprobe 路径可按依赖加载，但 insmod 不会自动拉依赖，本次启动的加载脚本必须显式保证顺序。启动后 `lsmod | grep -E 'bcm_lport_phys|bcm_support_probe|bdmf_probe'` 确认三者在列。
- 不得加载 rdpa_core_probe/bcm_enet/dhd；不得手动 rmmod bcm_lport_phys/bdmf_probe/bcm_support_probe。
- 已有证据：M2 stage3 在 p67xrdp2 Boot2 成功；M3 stage3 在 p68/p69 成功到 IRQ armed；p69 无帧根因是未初始化 LPORT/XLMAC；p70 LPORT bring-up rc=0 但 port0 link down；p71 补 port0 EGPHY(addr=1) 后 PHY poll[23] link=1 speed=1000 duplex=full，但宿主 if20 Disconnected，复核确认宿主 .100 实际接板 Port1（CFE set_port 1；p65 Linux port_1=eth4，br-lan 只含 eth0/eth1），p71 未初始化 port1；本版泛化多口 PHY 并补 port1→flow 289/LAN1 vport2，待 p72 验证。

### 6.2 建议执行顺序
1. 全新内存启动（p72，由 pcie-radios/lead 执行，不在本代理范围）；确认 bcm_support_probe、bdmf_probe、bcm_lport_phys 已加载；先 `insmod xrdp_m3_probe.ko`（默认 stage=0）看只读 precheck、dpi/reserve/map 日志，然后 `rmmod xrdp_m3_probe`。
2. 重新启动后（或同一次启动确认只做一次写硬件）执行：`insmod xrdp_m3_probe.ko stage=3 enable_writes=1 lport_ports=0xf rx_budget=16 dump_limit=8 max_pkts=32`（默认 lport_ports=0x1、phy_init=1；0xf 覆盖 port0..3 并确保宿主所接 port1/addr=2 被初始化，0 跳过；调试可 phy_init=0 关闭 PHY）。不要先跑 stage=2 再跑 stage=3，不要同次启动重复 stage 3（含 LPORT/PHY）。
3. 检查 dmesg 顺序：xrdp_m3 版本/stage → M2 power/reset/remap → stage3: calling data_path_init → data_path_init returned 0 → rx_flow[295]/[289]/[291]/[293]/[287] before vport=40 / after vport=1..5 → vport_cfg[1]/[2]/[3]/[4]/[5] before/after sa/da en=1 miss=1 bridge_method=0 → tables programmed → feed ring id=16 base=... entries=1024 → data ring id=0 base=... entries=64 → data ring0 idx after init: read=0 write=0 → xrdp-rx0: virq=36 hwirq=160 → requested irq=... RNR ier set rc=0 ier=... → CPU RX ready → `===== LPORT bring-up start (lport_ports=0xf, mux=GPHY) =====` → `lport: mac_drivers_set() rc=0` → `lport: mac_dev_add(LPORT=2, port=0..3, GPHY=8) -> ok rc=0`（4 行）→ `lport: mac_driver_init(LPORT) rc=0 ...`（bcm_lport_phys 内部应出现 MDIO!/MSBUS!/SERDES!/XLMAC!/QEGPHY!/RGMII!/LED!）→ `lport: LPORT mac_drv initialized=1` → `lport: mac_dev_init(port=0..3) rc=0` / `lport: mac_dev_enable(port=0..3, rx/tx=1/1) rc=0` → `PHY phy_drivers_set() rc=...` → `PHY phy_driver_init(EGPHY) rc=0` → 每个启用口依次 `xrdp-m3: PHY bring-up start port=N addr=N+1 type=EGPHY(5) mii=GMII(3)` → `PHY dev=... addr=N+1 mii=GMII meta_id=0x0180000|(N+1) bus=6858_LPORT`（port0..3 分别 0x01800001..0x01800004）→ `PHY MDIO before reg0/1/9/10 ...` → `PHY phy_dev_init pass1 rc=0` → `PHY poll[i] rc=0 link=...`（未 link 则 pass2）→ `PHY port=N addr=N+1 rc=0 ... link=...` → `PHY MDIO after ...` → `lport: portN PHY bring-up rc=... (non-fatal)` → `===== LPORT bring-up done rc=0 ... =====` → `stage3 complete: RX ready + LPORT bring-up OK`。预期仅 port1/addr2 对宿主 link=1 speed=1000 duplex=full；port0/2/3 无对端时 link=0 属正常。
4. 注入最小帧：确认 `xrdp-m3: PHY port=1 addr=2 ... link=1 speed=1000 duplex=full` 且宿主 Port1 链路 UP（1Gbps）后，从宿主向板 port1 对应目标 MAC（p65 eth4/port_1）发 ARP/ICMP，观察 `/proc/interrupts` 中 virq 36 增长、`dmesg | grep xrdp_m3` 出现 `RX#`、rx_pkts/irqs 变化。若 BMCR reset/二次 init 后仍短暂 link down，等协商恢复后再发。
5. 首帧判据：`xrdp-m3: PHY port=1 addr=2 ... link=1` 且 `RX#1 ring=0 vport=2(LAN1) src_port=... reason=... size>=14 dst=.. src=.. etype=..`（port1 应映射 vport2；若 vport 非 2 则 flow 289 映射需复核），无 Oops/BUG/Call trace，rx_errors 不增长；达到 max_pkts 时出现 masked RXQ0 IRQ。
6. 清理：`rmmod xrdp_m3_probe`（清 IER/ISR bit0、free_irq；不撤销 LPORT/PHY/data_path_init/ring）；测试结束用既有 HAP 断电确认 ping FAIL，零 eMMC 写入。不要在卸载 xrdp_m3_probe 后 rmmod bcm_lport_phys。

### 6.3 无帧/失败排查顺序（写入前先读，不盲写）
1. 先看 LPORT 段：是否有 LPORT bring-up FAILED/done with errors，mac_drivers_set rc 非 0（可能已初始化过；若驱动已存在可继续）、mac_dev_add NULL、mac_driver_init rc 非 0 或 initialized=0；失败时常伴随 stage3 finished with LPORT bring-up rc=...；检查 lsmod 与 bcm_lport_phys 的 MDIO!/XLMAC!/QEGPHY! 日志是否出现。lport_ports=0xf 时 mac_dev_add 应打印 port=0..3 四行；任一失败会在 err_devs 清理已 add 的 dev 并整段失败。若 bcm_lport_phys 缺失，不要同次继续写硬件，记录后重启并修正依赖。
2. 看 PHY 段（`dmesg | grep 'xrdp-m3: PHY'`）：每口应有 bring-up start/declaration；若 "not created" → bcm_lport_phys 未导出/rootfs ko 与本构建 ABI 不一致；若 MDIO 读回 0xffff/rc 非 0 → bus_drv/lport_init 未就绪或该口地址/拓扑错（portN 应为 addr=N+1、mii=GMII、bus=6858_LPORT）；若 MDIO 正常但 poll 一直 link=0 → 该口无 link partner/自协商、BMCR reset 后二次 init 已自动尝试，检查宿主强制速率/双工与线；若 phy_drivers_set rc 非 0 但 phy_driver_init rc=0 且 MDIO 可读，通常只是已注册，不影响。
3. 确认宿主 Port1 链路 UP（PHY port=1 link=1 后重新协商）、arp -a、对端抓包；排除防火墙/ICMP 入站拦截，改用 ARP 或发包工具。
4. 读 /proc/interrupts：IRQ 无增长 → 未到 GIC（物理口/XLIF/BBH 仍不通）；增长但无 RX# → 进入 ISR 但 ring 空/读指针问题。
5. 读 RNR ISR/IER/ISM（0x80/0x88/0x8c 相对 UBUS_SLV）：IER bit0=1、ISR 其他 bit、GIC mask。
6. 读 RDD RING_DESCRIPTOR_TABLE[0]、FEED_RING_DESCRIPTOR[0] 的 read/write idx、data ring write_idx 是否递增。
7. 确认 rx_flow[295]=vport1、[289]=vport2、[291]=vport3、[293]=vport4、[287]=vport5；vport1..5 VPORT_CFG da/sa en=1、miss=ACTION_TRAP、bridge_method=0；reason→TC、TC→RXQ 为 0；VPORT_TO_CPU_OBJ=0；port0→BB_ID_RX 39→flow 295（4.1 基准），port1→33→flow 289（lead 给定，待 p72 首帧验证）；若 port1 收帧但 vport≠2，优先核对 RX_FLOW 289 的映射，而不是重试 stage3。
8. 仍无帧再按 lead 决策做 4.1.51 只读 dump（LPORT/XLMAC/EMAC/BBH/vport/runner 与 dmesg）反推，不盲写未知寄存器。

### 6.4 风险与不可回滚点
- LPORT/PHY bring-up 不可回滚：lport_init_driver() 会初始化 MDIO/MSBUS/SERDES/XLMAC/QEGPHY/RGMII/LED 并置 initialized=1；phy_dev_init() 会对每个启用口 EGPHY（port0..3, addr=port+1）写 BMCR reset/自协商/速率、caps、RDB shadow AFE、auto-mdix/wirespeed、APD/EEE（`_phy_init`），可能 reset 端口并造成短暂 link down/宿主连接闪断；首轮未 link 还会二次 init（每口最多约 6 秒轮询）。MAC/PHY 均无 deinit/remove 回滚；重启/断电才恢复 CFE 初态。rmmod xrdp_m3_probe 只清 IRQ，不撤销 LPORT/PHY。
- mac_drivers_set() 只在本次启动首次成功；若 bcm_lport_phys 或其它路径已注册过，重复调用可能返回非 0（本实现仍继续，由 initialized 判错）。mac_driver_init 对未注册驱动也返回 0，本实现用 initialized 字段判错。phy_drivers_set() 在已注册时也可能返回非 0，本实现只记录并继续 phy_driver_init/phy_dev_add/get。
- 依赖 rootfs 精简版 bcm_lport_phys.ko：本构建用本地 port/drivers/Module.symvers 解析 12 个符号（4 mac + 8 phy/bus）；若精简版 ko 的符号版本/ABI 与本地构建不一致，insmod 可能出现 disagrees about version of symbol 或运行时异常；上板前由 pcie-radios 核对 rootfs ko 的 modinfo/vermagic 与导出符号。已加载但模块 init 报未知符号时不要反复重试写入。
- M3 stage3 复用 M2 破坏性初始化：BPCM SR 复位、RNR SRAM/微码重写、FPM init_mem、QM/BBH/DISP/NATC/TCAM 重配均非幂等；同次启动重复执行会破坏运行态。唯一安全恢复是重启/断电。
- M3 不写 eMMC、不访问 block/MTD、不建 netdev；但硬件表/ring 在 rmmod 后保留，feed 1024 项约 2 MiB 级 BPM 缓冲不释放，重复加载会耗尽 BPM/内存；每启动周期只加载一次 stage3。LPORT/PHY 失败后亦不可同次重试 stage3。
- 已知边界：若 xrdp_m3_irq_setup() 在 request_threaded_irq 成功后因 ier_set 非 0 返回错误，init 失败路径不会 free_irq（accessor 恒返回 0，风险低）；feed ring 缓冲不足则 create ring 失败返回 -EIO，已建 ring 不清理。
- stage 5 冷启动使用会读写未初始化 XRDP，属禁止用法；且 stage5 不做 LPORT/PHY，不应作为物理口 bring-up 手段。
- lport_ports 仅支持 bits0..3（port0..3，全部按 GPHY/EGPHY mux=8 处理；每个启用口 PHY addr=port+1，无单独 phy_addr 参数）。port4 是 XFI 且不在掩码内，本版只写 flow 287→LAN4 vport5，不拉 port4 MAC/PHY；宿主如接 port4 需新任务，不能靠 lport_ports=0x10。port1..3 的 addr=2..4 与 mux=GPHY 是按 boardparms/4.1 拓扑的假设，p72 用 lport_ports=0xf 首次实测。

## 7. 待 lead/板测决策项
1. p72 镜像的模块加载顺序：确认 modules.d 在 xrdp_m3_probe 之前自动加载 bcm_lport_phys.ko（p71 已证实 port0 可用，仍需保证 p72 依赖在列）；加载失败时是否允许手动 insmod 该依赖（由 pcie-radios 执行）。
2. port1..3 的 flow/BB_ID_RX 映射：lead 给定 289/291/293→LAN1..3 vport2..4；本版已硬编码并同时写 vport1..5，需 p72 首帧确认 port1 收帧 vport=2。若实测不符，需 4.1.51 dump 反推或调整 flow。
3. LPORT/PHY bring-up 失败（尤其 mac_drivers_set/mac_dev_add 非 0、initialized=0、EGPHY not created 或 link 轮询约 6 秒仍为 0）时，是否按当前非致命策略保留 RX armed 供抓日志，还是要求下次改回致命错误并在 init 失败前不建 IRQ；本版按 lead 指示采用非致命 + 日志。
4. 是否接受 qgphy_init/phy_dev_init（含每个启用口 BMCR reset、首轮失败二次 init）导致的短暂断链与 port0..3 全量 bring-up；测试完成后不 rmmod bcm_lport_phys、靠重启/断电恢复。
5. 是否接受 M3 退出不清 ring/BPM/LPORT/PHY、每启动只加载一次 stage3 的测试模型（当前实现）。
6. port4/XFI（LAN4 vport5，flow 287）仅写表、不拉 MAC/PHY；若最终需覆盖 port4，是否另立任务（需 XFI/SERDES 初始化与 BB_ID_RX 31 校验）。

## 8. 精确源码引用索引
- M3 主实现：port/xrdp/xrdp_m3_probe_main.c:53-56（DUAL/GPL PHY 头 include）、:58（版本串）、:72-76（BPCM 常量）、:88-116（参数/宏）、:150-178（LPORT ABI 结构/断言/extern）、:388（xrdp_build_dpi）、:477（remap_ru_blocks_m2）、:541（rnr_readback）、:636-700（bpcm_sr_clear/release）、:702-762（xrdp_power_reset）、:764-772（precheck_all）、:774-795（GIC 映射）、:819-839（包打印）、:841-853（hard IRQ）、:855-895（thread/回收/max_pkts）、:897-921（reason/TC/vport 表）、:923-1037（RX_FLOW 5 口/VPORT_CFG 1..5 修正与打印）、:1039-1098（ring/coalescing/ring idx 打印）、:1100-1138（request IRQ/IER/ISR）、:1139-1159（run_m3_rx）、:1161-1173（mac_dev init/enable 包装）、:1175-1236（PHY 字符串/MDIO/poll）、:1242-1251（phy_drivers_init）、:1253-1311（per-port phy_bringup）、:1320-1417（lport_bringup）、:1419-1474（run_stage3 + LPORT/PHY 调用/非致命语义）、:1476-1534（init/参数校验/stage 分发）、:1536-1550（exit）、:1552-1559（模块元数据/softdep）。
- LPORT 相关：port/drivers/Module.symvers（导出 mac_drivers_set/mac_driver_init/mac_dev_add/mac_dev_del 及 phy/bus 符号）；port/drivers/phys/mac_drv.c:64-97（mac_driver_init/mac_drivers_set）、:138-178（mac_dev_add）；port/drivers/phys/mac_drv_lport.c:42-67（init/enable）、:324-353（dev_add/drv_init 调 lport_init_driver 并置 initialized=1）、:389-408（mac_drv_lport 定义）；port/drivers/lport/lport_drv.c:780（lport_init_driver，不可回滚）；port/drivers/lport/lport_defs.h:88-90（PORT_GPHY=8）、:159-167（状态结构）；vendor/broadcom-sdk/shared/opensource/include/drv/phys/mac_drv.h:122-175（ABI 结构）、:185-199（mac_dev_init/enable）、:284-315（dev_add/init helper）；port/support/compat_shims.c:123-124（空的 mac_drv_unimac）。
- PHY/EGPHY 相关：port/drivers/phys/phy_drv.c:102（phy_driver_init）、:113（phy_drivers_set）、:269（phy_dev_print_status）、:288（phy_dev_get）、:341（phy_dev_add）；phy_drv_6858_egphy.c（phy_drv_6858_egphy 与 _phy_init）；phy_drv_mii.c:269（mii_init 先 BMCR reset）；phy_drv_brcm.c:76-132（brcm_read_status AUXSTAT）；bus_drv.c:83（BUS_TYPE_6858_LPORT→bus_6858_lport_drv）；bus_drv_6858.c（c22_read/write→lport_mdio22_rd/wr）；phy_bp_parsing.c:95-123（bp_parse_phy_dev）；phy_bp_parsing_6858.c（GMII→EGPHY/LPORT）；port/boardparms/boardparms.c:279-282（bp_ulPhyId0=0x01|MAC_IF_GMII）；vendor/broadcom-sdk/shared/opensource/include/drv/phys/phy_drv.h:118-183（struct phy_dev/phy_drv）、:218-233（phy_bus_read/write）、:309（phy_dev_read_status）、:380（phy_dev_init）、:450（phy_drv_init）；vendor/broadcom-sdk/shared/opensource/include/drv/phys/bus_drv.h（bus_type_t/BUS_TYPE_6858_LPORT）。
- Ring/取帧/回收：port/xrdp/gen-src/rdp_subsystem/rdp_cpu_ring.c:462-611（create_ring_ex）、:631-695（get_packet）、:877-892（read_packet_refill）、:1150-1171（rdp_recycle_buf_to_feed）；rdp_cpu_ring_inline.h:279-423（ReadPacketFromRing）、:545-640（buffers_init）；rdp_cpu_ring_defs.h:141-253（描述符）。
- RDD：port/xrdp/gen-src/rdd/rdd_common.c:127-152（rdd_rx_flow_cfg 与 first_time 全表置 vport40）；rdd_ag_processing.c:55-86（vport_cfg get/set）；rdd_ag_processing.h:44-61；rdd_cpu_rx.c:53-67（interrupt DDR）、:69-156（rdd_ring_init）、:182-200（默认 0xff）、:226-248（coalescing）、:315-335（表 setter）；rdd_init.c:970-1073（data_structures_init，含 :1015-1017 队列使能、:1066 cpu_proj_init）；rdd_bridge.c:91-110（ACTION_TRAP）；rdd_ag_cpu_rx.c:37-45（reason→TC）；rdp_subsystem/data_path_init.c:2290-2349（rdp_block_enable）。
- 生成来源与历史证据：port/xrdp/gen-src.py（108 个 GPL .c+110 头）；port/xrdp/gen-src/objects.mk；port/xrdp/M1-INTEGRATION.md §10（M1 板测）；port/xrdp/M2-AUDIT.md §4-§6（M2 写集与幂等性）；port/enet/UNIMAC-FEASIBILITY.md §2.4/§2.5（LPORT/XLMAC/PHY 与 XRDP 通路）；lead p68/p69 上板日志（port/owrt-test/logs/ 下）。
