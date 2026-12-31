# M8 SFP-3 P3：m3sfp0 US TX 路径（p201 / p201off）

日期：2026-12-31  
范围：**仅离线代码与构建**；未上板、未动 HA/eMMC/AE；p198–p200 既有镜像未改动。

## 1. 目标与结论

p200 已把 RX 全通（`sfp_fix_mask=0x3f`，XIF→BBH_RX[8]→DISP VIQ8→flow0→vport0 1:1）。
p201 在 `m3sfp0` 上补齐 TX（US 方向）：

```
m3sfp0 ndo_start_xmit
  → sfp_dp_tx_frame()  FPM alloc + copy，CPU_TX 描述符(lan=0, wan_flow_source_port=0, first_level_q=US QM queue)
  → drv_qm_cpu_tx() → QM US queue
  → US TM basic scheduler 0 → BBH_TX[8] (BBH_ID_PON)
  → BBH_TX[8] flow2port: flow0 → port0
  → EPN utxen (EPN_CONTROL_0 bit5) → LIF (AE 下 LIF 块读回 0 为已知现象) → XIF → XPCSTX → 10G 光口
```

关键依据（4.1.45/4.19）：
- 4.1.45 `AeDriver.c` `epon_ae_us_tm_ensure()` / `EponAeDriverInit()`：US TM 需要
  (a) `rdd_tc_to_queue_entry_set(flow=0, dir=US, tc=0, us_q)`，
  (b) `rdd_basic_scheduler_cfg(US, 0, {bbh_queue_index=8})`，
  (c) `rdd_basic_scheduler_queue_cfg(US, 0, {qm_queue_index=us_q, queue_scheduler_index=0, quantum_number=255})`，
  (d) `rdd_tx_flow_enable(0, US, 1)`；
  并在 `rdpa_port_ex.c:522`（WAN/EPON AE 端口初始化）调用 `rdd_us_budget_allocation_timer_set()`。
- 4.1.45 `rdpa_gem_ex.c` `_cfg_us_gem_flow_hw()`：`ag_drv_bbh_tx_wan_configurations_flow2port_set(BBH_TX_WAN_ID=8, data=0, gem_flow=0, cmd=1)`（XEPON 端口 0 / gem flow 0）。
- 4.1.45 `rdpa_cpu_ex.c` US egress 路径：描述符 `lan=0`、`wan_flow_source_port`=US flow id、`first_level_q`=US QM queue；无 TT 表。
- 6.18 `data_path_init_fiber(MAC_TYPE_XEPON)` 已完成 `bbh_tx_pon_init`（BBH_TX[8] 的 SDMA/DDR/PD FIFO/RNR core1 等）与 `bbh_tx_wan_configurations_flow2port` 之外的 US 基础配置，但**没有**上面的 US flow/QoS/US TM/flow2port 表项 → p201 补上。
- 6.18 `rdd_init.c:997` 已调用 `rdd_qos_mapper_init()`；`rdd_init.c:1045` 只调用 DS budget timer，未调用 US timer，因此 p201 补 `rdd_us_budget_allocation_timer_set()`。

## 2. 代码改动（`port/xrdp/xrdp_m3_sfp_dp.c`，1301 行）

文件头注释/模块参数（`:1-56`, `:122-128`）：
- 新增参数 `sfp_us_queue=-1`（auto=`drv_qm_get_us_start()`；合法范围 `drv_qm_get_us_start()..drv_qm_get_us_end()`）。
- `sfp_tx_path=1` 才初始化 US TX；`sfp_tx_path=0`（默认）行为与 p200 完全一致（`ndo_start_xmit` 丢弃、无任何寄存器/表写入）。
- 头部新增 include：`rdp_drv_bbh_tx.h`、`rdp_drv_qm.h`、`rdd_basic_scheduler.h`、`rdd_cpu_tx.h`、`rdd_qos_mapper.h`、`rdd_scheduling.h`、`xrdp_drv_bbh_tx_ag.h`。
- 私有结构新增 `tx_errors` 计数；全局 `sfp_tx_ready`、`sfp_us_q`、`sfp_tx_lock`、`SFPD_US_BBH_QUEUE=8`、`SFPD_TX_FRAME_MIN=14`。

`sfp_dp_tx_frame()`（`:333-380`）：
- 校验 `sfp_tx_ready`、`len` ∈ [14, 10000]（`SFP_DP_MAX_FRAME`）；
- `spin_lock_irqsave(&sfp_tx_lock)` 串行；
- `drv_fpm_alloc_buffer(len,&fpm_bn)` + `drv_fpm_copy_from_host_buffer(frame, fpm_bn&0xffff, len, 0)`；
- 填 `RDD_CPU_TX_DESCRIPTOR_DTS`：`first_level_q=sfp_us_q`、`packet_length=len`、`buffer_number_0_or_abs_0=fpm_bn&0x3ffff`、`payload_offset_or_abs_1=0`、`lan=0`、`wan_flow_source_port=0`、`valid=1`（其余 0）；
- `drv_qm_cpu_tx((uint32_t*)&desc, QM_QUEUE_CPU_TX_EGRESS, 0, 0)`；失败释放 FPM 并返回 `-EIO`；成功返回 0（FPM 由 BBH_TX 发送完成后回收，与 LAN 路径一致）。

`sfp_dp_us_tx_setup()`（`:382-467`），在 `xrdp_m3_sfp_dp_init()` 末尾仅当 `sfp_tx_path=1` 且 netdev 阶段完成后调用：
1. `us_start=drv_qm_get_us_start(); us_end=drv_qm_get_us_end();` 检查 0..255，选 `q=sfp_us_queue>=0 ? sfp_us_queue : us_start`；
2. `rdd_tc_to_queue_entry_set(0, rdpa_dir_us, &size, 0, q)`（flow0/tc0→US q）；
3. `rdd_tx_flow_enable(0, rdpa_dir_us, 1)`；
4. `rdd_basic_scheduler_cfg(rdpa_dir_us, 0, {dwrr_offset=0, bbh_queue_index=8})`；
5. `rdd_basic_scheduler_queue_cfg(rdpa_dir_us, 0, {qm_queue_index=q, queue_scheduler_index=0, quantum_number=255})`；
6. `rdd_set_queue_enable(q, 1)`；
7. `rdd_us_budget_allocation_timer_set()`（4.1.45 `rdpa_port_ex.c:522`）；
8. `ag_drv_bbh_tx_wan_configurations_flow2port_set(BBH_TX_WAN_ID(8), 0, 0, 1)`，随后 getter 读回打印；
9. 置 `sfp_us_q=q; sfp_tx_ready=true`。
失败时打印 rc 并置 `sfp_tx_ready=false`（RX 不受影响，TX 丢弃并计入 tx_dropped/tx_errors）。

`xrdp_m3_sfp_nd_xmit()`（`:507-558`）：
- `!sfp_tx_path || !sfp_tx_ready` → drop（`tx_dropped++`，free skb）；
- 拒绝 `CHECKSUM_PARTIAL`、`skb_linearize()` 失败、`len>10000` → drop；
- `skb_put_padto(skb, ETH_ZLEN)`（ARP 等短帧补到 60B 线速帧）；
- `sfp_dp_tx_frame(skb->data, skb->len)`；成功 `tx_packets++ / tx_bytes+=orig_len`，失败 `tx_errors++`；随后 `dev_kfree_skb_any(skb)`（与 LAN 的 `xrdp_m3_nd_start_xmit` 相同同步语义）。

统计/diag：
- `ndo_get_stats64` 增加 `tx_errors`（`:579` 附近）；unregister 打印 TX 计数（`:891`）。
- `sfp_diag[tag]` 新增 TX 段（`:1157-1182`）：
  - `TX path/ready/us_q/us_range/ds_start`；`txflow0_raw`：直接 `ioremap(0x82241e00)` 读 `RDD_TX_FLOW_ENTRY[flow0]` 字节（bit7=valid，bits0-6=qos table ptr，流0对应 WANBIT=0 的索引 0）；
  - `US_TM`：`us_tm_bbh_queue_descriptor_get(8)`（scheduler_index/type=basic）、`us_tm_first_queue_mapping_get`、`us_tm_bb_destination_table_get`、`us_tm_bbh_tx_fifo_size_get`、`us_tm_scheduling_queue_table_enable_get/quantum_number_get(q-us_start)`、`rdd_tm_debug_bs_get(US,0)`、`rdd_tm_debug_get(US,8)`；
  - `BBH_TX[8]`：`ag_drv_bbh_tx_wan_configurations_flow2port_get`、`pdempty_get`、`ag_drv_bbh_tx_debug_counters_get`（srampkt/ddrpkt/srampd/ddrpd/pddrop/stsdrop/msgdrop/lenerr/aggrlenerr/getnextnull/stscnt/msgcnt/flshpkts）；
  - netdev `tx_pkts/tx_bytes/tx_drop/tx_err`。
- init 结束日志（`:1280`）：`init done mode=ae10 mask=0xf ready=1 tx_path=1 tx_ready=1 us_q=<q>`；`sfp_tx_path=0` 时打印 `US TX disabled, TX drop; p200-equivalent`。

RX 路径与 p200 完全一致（`sfp_fix_mask=0x3f` 默认、`sfp_dp_mask=0xf`、`sfp_rx_path=0` 等全部保留）；`sfp_dp=0` 时 init 立即返回（零副作用）。

## 3. 构建与产物

构建命令（与 p200 相同，`MO=.../m3-build-p201`）：
```sh
KDIR=/home/enthlinn/BGW320/immortalwrt/build_dir/target-aarch64_cortex-a53_musl/linux-bcm6858_generic/linux-6.18.69
CROSS=/home/enthlinn/BGW320/immortalwrt/staging_dir/toolchain-aarch64_cortex-a53_gcc-15.3.0_musl/bin/aarch64-openwrt-linux-musl-
STAGING_DIR=/home/enthlinn/BGW320/immortalwrt/staging_dir/target-aarch64_cortex-a53_musl
make -j8 -C $KDIR M=$PWD/port/xrdp MO=$PWD/port/xrdp/m3-build-p201 XRDP_BUILD_M3=1 ARCH=arm64 CROSS_COMPILE=$CROSS STAGING_DIR=$STAGING_DIR modules
cp port/xrdp/m3-build-p201/xrdp_m3_probe.ko port/xrdp/xrdp_m3_probe.p201.ko
${CROSS}strip --strip-debug port/xrdp/xrdp_m3_probe.p201.ko
python3 port/owrt-test/p201_build.py | tee port/owrt-test/p201-build.txt
```
overlay：
- `p201_overlay/etc/modules.d/60-xrdp-m3` = p200 行 + `sfp_tx_path=1 sfp_us_queue=-1`；
- `p201off_overlay/etc/modules.d/60-xrdp-m3` = `pon_mode=off pon_laser=0 sfp_dp=0`（p200off 等价，模块为 p201 ko）。

| 文件 | 大小 | md5 | sha256 |
|---|---|---|---|
| `port/xrdp/xrdp_m3_probe.p201.ko` | 1,718,368 B | `95a49a69fbd7e0327dfaa8561c915ce0` | `4c83b7794647d05d0d9719ca753cdd2939eaea367566f3f6d926dff0307474dc` |
| `port/owrt-test/k618p201.elf` | 43,425,800 B | `ea28348c57aeaea9a894715b2dc862be` | `b9d32506415ddea8d1130684c825eb8176707680d218ec96f1c93e6de1ff10d3` |
| `port/owrt-test/k618p201.dtb` | 7,661 B | `3e9ecab17c3cfdecfec12f151f0342bc` | `910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5` |
| `port/owrt-test/k618p201off.elf` | 43,425,800 B | `2510afe934985c013869f73a1bc640ba` | `d32b034239a207823a204ed055d7e425e37d3efeadac4a6890409c7d048236d8` |
| `port/owrt-test/k618p201off.dtb` | 7,661 B | `3e9ecab17c3cfdecfec12f151f0342bc` | `910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5` |

- 嵌入：p201/p201off 均嵌入 `xrdp_m3_probe.p201.ko`(4c83b7…) + `bcm_support_probe.p198.ko`(ff01d1…) + `bcm_lport_phys.p191.ko`(ab17a5…)；
  60-xrdp-m3 p201=734 B sha256 `3a7c42ba87d7fa1d77161ff269c4ab628fce1b97e8616ec63dc6ff7dcc38d2b7`，p201off=380 B sha256 `ce1434f8daabca5f919cbf485e248694ea9134cfea56f1ed559dac3bd5957691`。
- slack：p201 = 2,745,860 B（real=800, raw=28,824,528, padded=28,824,576）；p201off = 2,745,860 B（real=800, raw=28,824,172, padded=28,824,576）。
- 已复制到 `/mnt/c/tftproot/`（`k618p201.elf/.dtb`、`k618p201off.elf/.dtb`）。
- 构建脚本 `port/owrt-test/p201_build.py` 运行前后校验 p190/p198/p199/p199off/p200/p200off/p200x 镜像 sha256 未变（通过）。

## 4. 预期 dmesg（冷启）

```
xrdp_m3: sfp_dp: US TX setup begin us_q=<q> (us=<start>..<end> ds_start=<ds>)
xrdp_m3: sfp_dp: US tc_to_queue_set(flow0,tc0,q=<q>) rc=0 size=0
xrdp_m3: sfp_dp: US basic_scheduler_cfg(us,0,bbh=8) rc=0
xrdp_m3: sfp_dp: US basic_scheduler_queue_cfg(us,0,q=<q>,quantum=255) rc=0
xrdp_m3: sfp_dp: US budget_allocation_timer_set rc=0
xrdp_m3: sfp_dp: US TX setup done flow0/tc0->q<q>->US BS0->BBH_TX[8] flow2port(wdata=0x0 a=0 cmd=0) ready=1
xrdp_m3: sfp_dp: init done mode=ae10 mask=0xf ready=1 tx_path=1 tx_ready=1 us_q=<q>
xrdp_m3: sfp_diag[init] TX path=1 ready=1 us_q=<q> us_range=<start>..<end> ds_start=<ds> txflow0_raw=0x80(valid=1 qos_ptr=0)
xrdp_m3: sfp_diag[init] US_TM q_en=1 quantum=255 first_q_map=<start> bbdest=<...> fifo_sz=<...> bbhq[8]:sched=0 type=1 bs0(enable=1 exist=1 sched_idx=0 dwrr=0) tmd(enable=1 bs_exist=1)
xrdp_m3: sfp_diag[init] BBH_TX[8] flow2port(wdata=0x0 a=0 cmd=0) pdempty=... cnt(...)
```
判据（冷启）：
- `txflow0_raw` bit7=1（valid=1, qos_ptr=0）；
- `US_TM q_en=1, quantum=255`；`bbhq[8]:sched=0 type=1`（basic）；`bs0 enable=1 exist=1`；
- `BBH_TX[8] flow2port wdata=0`（flow0→port0）；`tmd enable=1`；
- `us_q` 在 `us_range` 内（auto 应为 `queue_us_start`，如日志读出具体值）。

若 setup 失败：dmesg 出现 `US ... rc=<err>` 或 `US TX setup failed rc=<err>`，此时 `tx_ready=0`，RX 仍正常。

## 5. 板测步骤（给 board-b1）

> 仅内存启动，不写 eMMC；不 rmmod AE；HA 不存在时跳过断电（p200 板测同流程）。

1. CFE/TFTP 起 `k618p201.elf` + `k618p201.dtb`（同 p200 配方；Windows TFTP root `C:\tftproot` 已有两文件）。冷启后串口/SSH：
   ```sh
   dmesg | grep -E 'sfp_dp|sfp_ae|sfp_diag\[init\]|US TX' | tail -40
   ```
   核对 §4 所有判据；并确认 RX 仍就绪：`dmesg | grep -E 'XIF llid0|EPN ctl0|BBH_RX\[8\]'`（同 p200）。
2. Windows if27（192.168.1.101/24）发广播确认 RX 1:1（同 p200）：
   在 Windows 管理 PowerShell 执行（示例）：
   ```powershell
   # 3 ARP + 500 UDP 广播，强制源 .101
   for ($i=0; $i -lt 3; $i++) { arp -s 192.168.1.60 02-00-00-00-00-01 192.168.1.101; arp -d 192.168.1.60 }
   # 或复用 p200 的 ping/udp 脚本；关键看板侧计数增加
   ```
   板侧：`ip link set m3sfp0 up; ip -s link show m3sfp0`（或 `cat /sys/class/net/m3sfp0/statistics/rx_packets`）。
   期望：`XIF pmc_rx`、`BBH_RX[8] inpkt`、`DISP VIQ8`、`m3sfp0 rx_packets` 同增；`rx_dropped=0`。
3. TX diag 基线（发帧前）：
   ```sh
   echo 1 > /sys/module/xrdp_m3_probe/parameters/diag_dump
   dmesg | grep 'sfp_diag\[diag_dump\]' | tail -14
   ```
4. 配置 m3sfp0 IP 并做本机发帧：
   ```sh
   ip addr add 192.168.1.60/24 dev m3sfp0
   ip link set m3sfp0 up
   arping -I m3sfp0 -c 3 192.168.1.101   # 或 ping -I m3sfp0 -c 3 192.168.1.101
   ```
   Windows 侧（if27 192.168.1.101/24）：
   ```powershell
   ping -S 192.168.1.101 -c 3 192.168.1.60   # Windows: ping -S 192.168.1.101 192.168.1.60
   ```
   板侧抓包（若有 tcpdump）或看计数：
   ```sh
   ip -s link show m3sfp0          # tx_packets/tx_bytes 增长, tx_errors=0
   echo 1 > /sys/module/xrdp_m3_probe/parameters/diag_dump
   dmesg | grep 'sfp_diag\[diag_dump\]' | tail -14
   ```
   期望：
   - 板 `ip -s link show m3sfp0`：TX packets/bytes 随 ARP/ICMP 增长，tx_errors=0；
   - `sfp_diag`：`TX netdev tx_pkts/tx_bytes` 增长、`tx_drop/tx_err=0`；`BBH_TX[8]` 计数 `srampkt/ddrpkt`（或 `flshpkts/stscnt/msgcnt`）增长、`pddrop/lenerr/aggrlenerr=0`；`pdempty` 变化；
   - Windows if27 抓包（Wireshark 过滤 `arp or icmp`）能看到板发来的 ARP/ICMP Echo Request（源 MAC=m3sfp0 MAC，源 IP=192.168.1.60）；
   - Windows `ping -S 192.168.1.101 192.168.1.60` 有回包（双向通）；板 `ping -I m3sfp0 192.168.1.101` 有回包。
5. 桥接到 br-lan（“当 LAN 用”）：
   ```sh
   ip link set m3sfp0 up
   ip link set m3sfp0 master br-lan
   # 若 Windows if27 与 LAN 同网段（例如都 192.168.1.0/24），Windows 直接 ping 192.168.1.77（BGW LAN IP）
   ```
   期望：Windows if27 → `m3sfp0` → flow0/vport0 → bridge → LAN/WiFi 互通（先确认网桥 MAC 学习与 IP 地址不冲突；若 Windows if27 仍为 .101/24，则板 br-lan 的 IP 为 192.168.1.77 时直接 ping .77，或给 if27 配与 br-lan 同网段 IP）。
   抓包写清：Windows 侧（if27 Npcap）看 ARP/ICMP 请求与应答；板侧 `brctl showmacs br-lan` / `ip -s link show m3sfp0` / `ip -s link show br-lan`。
   注意：`m3sfp0` 注册 MAC 为 p201 随机 `22:10:83:d9:ac:b1`（p200 结果）或板上实际 `dev_addr`；桥表学习正常即可。
6. p201off 对照：起 `k618p201off.elf`，确认 `pon_mode=off`/`sfp_dp=0` 无 `sfp_diag`、无 SFP AE 寄存器写入，LAN/WiFi 正常、无 Oops；`m3sfp0` 不存在（p198-off 等价）。

失败检查清单（TX 无计数/无出包时二分）：
1) 启动日志：`US TX setup begin` 是否出现；`us_q`、`us_range` 是否合法；`rc` 是否全 0；`tx_ready=1`。
2) `txflow0_raw` valid=1 且 qos_ptr 指向的 QoS 表项 tc0 是否 = us_q（`sfp_diag` 可加读 QoS 表；当前有效位与 ptr 已打印）。
3) `US_TM`：`q_en=1`、`bbhq[8] sched=0 type=1`、`bs0 enable=1 exist=1`、`tmd enable=1`、`first_q_map=us_start`、`bbdest=BB_ID_TX_PON_ETH_PD`（若 bbdest 非 PON 说明 data_path_init_fiber 的 US bb_destination 未设，检查 `rdd_ag_us_tm_bb_destination_table_set`）。
4) `BBH_TX[8] flow2port wdata=0`（flow0→port0）。
5) netdev 层：`tx_pkts` 增而 `tx_err=0`，但 `BBH_TX[8]` 计数不增 → 查 `drv_qm_cpu_tx`/CPU_TX ring 是否使能/descriptor first_level_q 是否为 US queue；若 `BBH_TX` 计数增而光口无包 → 查 EPN `ENABLE_UPSTREAM`(0x50 只读为1)、`EPN_CONTROL_0 utxen`(bit5)、LIF AE 模式（p200 已知 LIF 回读 0 时仍能 RX；TX 若经 LIF 被丢，可临时开启 `sfp_fix_mask` 不含 bit1/bit4 对比，或读 LIF TX 计数）、`XIF`/`XPCSTX` 状态与 TX 计数。
6) `rdd_us_budget_allocation_timer_set` rc 非 0：US TM budget 线程未启动，检查 runner image 是否加载（M8 XRDP 配置）。
7) 若 `sfp_us_queue` 自动值 >255 或范围异常：手动传 `sfp_us_queue=<us_start>` 重试（p201 参数可运行时通过 /sys/module 写？当前 0444，只读；需改 overlay 或用 p201 同 ko 不同 overlay）。
8) RX 仍 1:1 但 TX 失败，可先用 p200 对照排除 RX 修复回归（p201 与 p200 唯一差异为 US setup + xmit）。

## 6. 风险与回退

- 风险：US descriptor 字段/`first_level_q` 编码若与 6.18 CPU_TX 固件预期不一致 → TX 静默丢弃（不会崩溃，无 Oops 预期；diag 可定位）；`rdd_us_budget_allocation_timer_set()` 若 6.18 US TM runner 未按 4.1.45 加载会返回非 0（此时 tx_ready=0，RX 不受影响）；
- `sfp_tx_path=0`（默认）与 p200 完全一致，可随时用 p200 镜像或 p201 覆盖层去掉 `sfp_tx_path=1` 进 RX-only 模式；
- `p201off` 用于验证 `pon_mode=off/sfp_dp=0` 零副作用；p198–p200 镜像 sha256 校验未变，可随时回退 `k618p200.elf/.dtb`；
- 不写 eMMC、不 rmmod AE、不碰 HA；仅 TFTP 内存启动。
