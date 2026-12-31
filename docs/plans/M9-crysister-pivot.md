# M9 路线决定：转向 crysister/bcm685xx 全套开源方案（2026-12-26）

> **2026-12-28 07:54 启动**：用户已 fork 到 `Enthlinn/bcm685xx-immortalwrt`（`origin`=fork 推送目标，`upstream`=crysister）。本地镜像已快进上游：`bcm685xx-immortalwrt` `f59e13a→dead9490`（+21 commits，含 2.5G PHY 自动探测、纯源码 PON WAN、Core3 128-slot RX DMA+融合校验、双 CPU RSS Q1、8 队列 TX/QoS TCAM、cpufreq 等）；`bcm685xx-packages` `c1ed57f→b6fef76`；`bcm685xx-uboot` `d4c30785→dde87642`。fork 与上游当前一致，无待推提交。以后驱动修通后推 `origin`（建议特性分支 `bcm6858-port`，master 保持跟上游）。
>
> 用户决定（2026-12-26 22:49）：**下周起转向 crysister 的「全套可开源」方向**。
> 本条只记录决定、已同步源码与首周入口；M8 的 stock-RDP 路线（xrdp_m3_probe / rdpa probe）暂停为备用，其硬件实测结论（端口/PHY/ARL/GBPM/netdev）继续有效。
> 省额度暂停中。恢复工作时先读本文件 + `M8-WRAPUP.md` + `M8-crysister-xrdp.md` + `M8-crysister-ecosystem.md`；`timeline_tree select tree-0e595e7135bff284`。

## 1. 源码已同步（完整历史，持久化在工作区）

位置：`vendor/crysister/`（552 MB，5 仓 + `README.md` 清单 + `sync.sh` 刷新脚本）。

| 仓库 | 分支 / HEAD | 说明 |
|---|---|---|
| `bcm685xx-immortalwrt` | `master` `f59e13a`（196 commits，至 2026-12-26 21:52） | ImmortalWrt 6.18 树：`target/linux/bcmbca`（DTS `bcm6856-tianyi-tewa-1108v.dts`、`files-6.18/drivers/net/ethernet/broadcom/bcm6856_xrdp/` 7 文件、patch 700/701）、`configs/bcm685xx.config`、`README.bcm685xx.md` |
| `bcm685xx-packages` | `main` `c1ed57f`（4 commits） | `bcm6856-rnr-offload`（Runner 8 核 host-bridge 微码+驱动+LuCI）、`bcm6856-sys`、`bcm6856-pon`、`bcm6856-fxs*`、`bcm685xx-toys`、LuCI 应用 |
| `bcm685xx-uboot` | `main` `d4c3078` | 6856 U-Boot（TEWA NAND/UBI 布局） |
| `bcm685xx-migration-tools` | `main` `8831b18` | 迁移/免拆工具（TEWA 专用） |
| `bcm685xx-factory` | `main` `f0364b2` | 工厂/刷机工具（TEWA 专用） |

- 均为完整历史（`is-shallow=false`）、`origin` 指向 `https://github.com/crysister/<repo>`，许可证 GPL-2.0-or-later。无 submodule、无 tag。
- 构建说明见 `vendor/crysister/bcm685xx-immortalwrt/README.bcm685xx.md`：`feeds.conf.default` 的 `bcm685xx` feed 指向 GitHub；本地开发改为 `src-link bcm685xx /home/enthlinn/BGW320/vendor/crysister/bcm685xx-packages`；`cp configs/bcm685xx.config .config && make defconfig && make`，产物 `bin/targets/bcmbca/generic/*-squashfs-sysupgrade.itb` / `*-initramfs-recovery.itb`。
- 同账号的 `rtl9617c-*`、`airoha-758x-*` 是其他芯片生态，与 BCM6858 无关，未同步；`lyq1996` 的 `rtl9617c-openwrt` 同理。
- 参考副本 `vendor/ref/crysister-bcm685xx/`（584 KB，driver/rnr-offload/DTS/patch 关键文件）仍在。

## 2. 为什么转向（M8 调研结论）

- 开源栈**绕开 stock RDP 栈**（不用 ring0/3、feed、q268、SA/TCAM/def_flow）：Core0 跑自写 `rnr_host_bridge.S` 微码，DSPTCHR Ingress PD → 64×16B BBH host ring → Linux 轮询/NAPI；TX 走 host TX ring + FPM 自动回收；无 feed 填不满/SA 学习/TCAM 归因这些问题。
- M8 的 stock-RDP 路线在 feed/ARL/PHY 上持续踩坑（feed 只填 1/1395、SA 学习缺失、link 依赖异步 watcher），继续硬啃性价比低。
- **但它是 BCM6856（TEWA-1108V）板级专用，不能直接编译即用**，需按 BCM6858/96858 重定：

| 项 | crysister（6856） | 我们（6858 / BGW320-505） |
|---|---|---|
| XRDP base | `0x82d00000` | `0x82000000` |
| BBH | `0x82c00000` | `BBH_TX 0x82d00000` / `BBH_RX 0x82d02000` |
| RNR / Runner | `0x82c10000`（8 核） | `RNR_QUAD 0x82288000` |
| UNIMAC / QEGPHY / SGMIIPLUS2 | 有（`0x82da0000` 等） | 6858 **无**（见 `M8-crysister-xrdp.md` §3） |
| PHY / MDIO | `bcm6856_mdio5.c`（标准 mii_bus，C22/C45） | M8 实测 EGPHY addr1/2/3，`lport_ports` 映射 `0x1→port0, 0x2→port1, 0x4→port2`；p153 `link_cfg=1` 下 addr2 0.6s Link Up 1000/full/pause |
| IRQ | GIC_SPI 128 等 | 需按 6858 实机核对 |
| 启动 | U-Boot + NAND/UBI | CFE + eMMC（继续 CFE + TFTP 内存启动，不写 eMMC） |
| PON | 6856 PON（`0x82db2000` 等） | 归属未验证，6856 驱动不可移植 |
| WiFi | 无代码 | 仍用既有闭源 dhd 4.1.45/4.1.51（p65/p180 方案） |

## 3. 首周工作清单（建议顺序，开工时按此拆子代理）

1. **熟悉源码**（只读，不占板）：`README.bcm685xx.md`、`target/linux/bcmbca/*`、`bcm6856_xrdp_main.c`（~5.8k 行 driver）、`bcm6856-rnr-offload` 的 `runner/` 与微码、`bcm685xx.config`；产出 `analysis/m9-6856-to-6858-map.md`（寄存器/IRQ/PHY/DTS 差异表，逐项标注 6858 证据来源）。
2. **建 6858 构建**：新工作目录或分支（不破坏 `port/owrt-test` 现有产物）；用 `vendor/crysister/bcm685xx-immortalwrt` + 本地 feed（`src-link`），新增/改 `bcm6858-bgw320.dts`、config；先编出内核 + initramfs（含 XRDP/rnr-offload），产物包装成 CFE TFTP 可用的 ELF。
3. **启动与驱动 probe**：CFE TFTP 冷启，确认进 init、看 XRDP probe / MDIO5 / BBH host ring / rnr 微码装载（需要时用 `rnr-asm.py` 反汇编我们 stock fw 对照）；零 eMMC 写入。
4. **PHY/link**：先以 `bcm6856_mdio5.c` 思路扫 MDIO，对照 M8 实测 EGPHY addr2；目标是 lan1 起链路，验证 `ndo` 收发（板 `nft accept` 后再 ping）。
5. **网络栈接入**：`rnr-offload` 的 host ring → netdev/NAPI/NATF（nft flowtable 或 tc flower，取决于其支持），先 LAN1 单口，再多口。
6. **可选/后续**：U-Boot 移植（CFE 限制下优先级低）、PON 归属调研、WiFi 开源替代调研、`nf_flow_table`/QoS。
7. **验收门槛（首阶段）**：编出 6858 ELF；TFTP 起动进 init；XRDP probe 成功无 Oops；MDIO 识别 PHY 且 lan1 link up；板↔宿主 ping（nft accept）；rmmod/重启干净；记录 sha/日志到 `docs/plans/M9-*.md`。

## 4. 风险与注意

- 6856 驱动含大量 6856 常量（基址、SerDes、PHY 型号、IRQ、DMA 布局）；**不要假设与 6858 相同**，逐项用 6858 的 DTS/实测验证；M8 已确认 6858 的 XRDP/BBH/RNR 基址差异很大。
- 我们的 BGW320 是 CFE 启动、eMMC 分区、无 U-Boot 环境：crysister 的 uboot/migration/factory 三仓不具备直接可用性；镜像格式需与 CFE/TFTP 兼容。
- WiFi 仍依赖闭源 dhd；`dhd` 与 `rnr-offload` 共存时 GBPM 池已由 M8 E1 证明够用（32768；dhd 占 3072，xrdp feed 2048–16384 均可），但开源方案不占 GBPM，需重新量测。
- 许可证 GPL-2.0-or-later，可自由改写移植；保留 SPDX 头。
- 当前目标已 pause，板子 HA off；恢复工作前先核对板子状态与 `M8-harness.md` 的环境检查（出口=if20、`.254` 另有设备、relay/TFTP 可能已停）。
