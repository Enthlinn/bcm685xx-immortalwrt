# BGW320-505 (BCM96858 / BCM6858) — Linux 6.18 ImmortalWrt 移植（M8 代码归档）

本仓分支 `m8-xrdp-6.18` 归档 Nokia BGW320-505（Broadcom BCM6858/BCM96858）在 **ImmortalWrt / Linux 6.18.69** 上的自研 XRDP host-ring 数据面移植代码、构建脚本与设计文档。

> 板级操作（CFE + TFTP 内存启动、串口、HA 智能插座、测试台）不在仓库内；全程**零 eMMC 写入**，实验结束 HA off。

## 当前状态（截至 2027-01-01，镜像 p201 基线 + 硬件加速 p203–p216）

- **硬件加速（p203–p216）**：**M1 ARL 学习/老化/station move/SFP vport0 学习已通过**（p203/p203a）；**LAN 跨 vport L2 硬件直转已通过**（p204e2/`ffc=1` 安全；p206 `bridge_iso_map=0x3f` + `tx_qos_map=1` 修复 DS QOS mapper 后，if14↔if20、if12↔if20 四方向各 5/5、入口 CPU 计数不增；**吞吐 909–917 Mbps（线速 ~948–956 Mbps）、CPU idle 99.5%/softirq 0%/IRQ36 仅背景、netdev 0**；CPU 桥接对照 p206c0 839–903 Mbps、~0.5 核、IRQ36 ~3.7k/s）；**M2 NATC flow offload（p207–p216）** 命中已通但硬件出口未通，根因收敛到 fw4 `results[2][15:8]==1` 闸门，暂停。完整报告/板测/镜像 md5 见 `docs/plans/M8-hwaccel-WRAPUP.md` 与 `M8-hwaccel-perf-results.md`；遗留：SFP vport0 L2 直转、未知 DA/FDB 同步、多口/2.5G/10G 量化。

- **LAN/WAN0-RJ45 以太口**：已打通（`m3lan0/1/4` netdev ↔ lport port0/1/4 ↔ XLMAC / BBH_TX/RX ↔ QM/DS 表 ↔ RNR/XRDP host ring ↔ FPM 回收）。
  - bench 端口口径：外壳 LAN4=lport port1、LAN3=port2、LAN2=port3；外壳 LAN1(5G)=port4（XFI/BCM54991L，未做）；WAN0-RJ45=lport port0（`m3lan0`，通用 LAN/WAN 口，可入 `br-lan` 或当 WAN）。
- **SFP+ 光口（10G AE 模式，对端 Intel X520-2）**：**链路 + 收发 + 桥接全部通过**（镜像 p201）
  - SerDes/10G gearbox/EPON_TOP/XIF/XPCSRX/XPCSTX 初始化（`port/support/sfp_ae.c`，`TEN_G_GEARBOX@0x8014402c=0x1f`）；
  - p200 RX：`XIF_LLID[0]=0x15555`、`EPN_CONTROL_0=0x60000173` 等 AE 修正后，Windows if27 发 513 帧 → XIF `pmc_rx` / BBH_RX[8] `inpkt` / dispatcher VIQ8 / `m3sfp0 rx_packets` 全部 +513、0 drop；
  - p201 TX：US flow 0 → QM US queue 0 → US basic scheduler `bbh_queue_index=8` → BBH_TX[8] `flow2port(flow 0)` → EPN/LIF → XIF → XPCSTX；板→Win、Win→板 ping 5/5；
  - `m3sfp0` 加入 `br-lan` 后，Windows if27 可直接 ping 192.168.1.77（当 LAN 用）。AE 口入向若要独立 netdev 通信需在 OpenWrt fw4 加 zone/accept（桥接进 br-lan 不需要）。
- **WiFi（dhd/HND17）**：3 个接口（wl0/wl1/wl2）可起 AP；E4 共存压测通过（4 并发 229 Mbps 均值、0 丢包、0 oops）；WF1 VHT80 模板调优完成；p181/p182 支持 boot 自动起 WiFi。wl2 入桥 stop 的 panic（P1）为既有遗留。
- **WAN/PON 光口**：仅只读基线（`docs/plans/M8-wan-baseline.md`）；PON 数据面不在 M8 范围。
- **M9 线**（另一块板/分支 `master`）：crysister 6858 重构独立仓库，不在本分支范围内。

## 目录结构

```
port/xrdp/             M8 主线 XRDP 驱动（构建为 xrdp_m3_probe.ko）
  xrdp_m3_probe_main.c   核心：stage2/3、BBH/QM/RNR host ring、TX/RX、ARP/ICMP、sfp hook
  xrdp_m3_netdev.c/.h    m3lan0..4 / m3sfp0 netdev、RX 分发、TX
  xrdp_m3_sfp_dp.c/.h    SFP AE10 数据面（p199 RX → p200 修正 → p201 US TX）
  xrdp_poc_stubs.c       RDPS stub（含 rdpa_is_epon_ae_mode/rdpa_wan_speed_get）
  gen-src/               XRDP/RDD 生成源码（gyern/objects.mk）
port/support/          bcm_support_probe（bcm_pmc/ubus/gbpm/lport_phys/sfp_ae/…）
port/drivers/          bcm_lport_phys（LPORT/PHY/SERDES）
port/bdmf/ rdpa_gpl/ rdpa-core/ enet/ emmc/   其余厂商栈适配
immortalwrt/package/kernel/bcm6858-drivers/   OpenWrt 内核包 Makefile
immortalwrt/target/linux/bcm6858/             目标板 DTS/配置
port/owrt-test/        p*_build.py、overlay、测试脚本（不含镜像/日志）
docs/plans/            设计与验证文档（M8-*.md 等）
SOURCE-PREP.md          项目准备/审计/事件总记录
```

## 构建方式

- 驱动为外部内核模块，构建依靠 ImmortalWrt 6.18 构建树（`KDIR=immortalwrt/build_dir/target-aarch64_cortex-a53_musl/linux-bcm6858_generic/linux-6.18.69`）与 `vendor/broadcom-sdk`（未随本仓归档）。
- 镜像打包：p201 基线用 `port/owrt-test/p201_build.py`（base `k618p190.elf`）；硬件加速线用 `p203_build.py`…`p216_build.py` + 各自 `pNNN_overlay/`（p216 以 `k618p213.elf` 为 base，复用 `repack_m3.py`，替换 `xrdp_m3_probe.ko` 与 `etc/modules.d/60-xrdp-m3`，不改 DTB）。ELF 镜像体积较大，不随本仓存放。
- 各阶段命令与参数见 `docs/plans/M8-sfp-sfp3-p201-code.md`、`docs/plans/M8-WRAPUP.md`、`docs/plans/M8-harness.md`。

## 关键文档

- `docs/plans/M8-WRAPUP.md` — M8 总览与镜像/状态表
- `docs/plans/M8-hwaccel-WRAPUP.md` — 硬件加速 p203–p216 收口报告（M1/L2 bridge/M2 NATC、板测证据、镜像 md5、遗留风险）
- `docs/plans/M8-hwaccel-perf-results.md` — p206 / p206c0 L2 硬件桥吞吐与 CPU 绕过量化（方法、全表、未知 DA、局限）
- `docs/plans/M8-hwaccel-e5-rootcause.md` — M2/E5 NATC 命中无出口的固件级根因分析（fw4 结果闸门）
- `docs/plans/M8-sfp-sfp2d-results.md` — p198 SFP AE10 link 打通
- `docs/plans/M8-sfp-sfp3-p200-code.md` / `M8-sfp-sfp3-p200-results.md` — p200 RX 打通（XIF LLID/EPN 修正）
- `docs/plans/M8-sfp-sfp3-p201-code.md` / `M8-sfp-sfp3-p201-results.md` — p201 TX US 路径 + 双向 ping + br-lan 桥接
- `docs/plans/M8-sfp-datapath-recon.md` — AE10 数据面静态调研与链路/寄存器对照
- `docs/plans/M8-dp3b-design.md` / `M8-dp4-results.md` — DP3/DP4 数据面
- `docs/plans/M8-wan-port0-design.md` / `M8-wan-port0-results.md` — WAN0-RJ45/m3lan0
- `docs/plans/m9-multiport-recon.md` / `M8-lan1-5g-recon.md` — 多口/LAN1-5G 口径
- `docs/plans/M8-harness.md` — 测试台 runbook
