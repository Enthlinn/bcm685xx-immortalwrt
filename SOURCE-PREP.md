# BGW320-505 ImmortalWrt 主线内核移植 · 源码准备记录

时间：2026-12-20（Asia/Shanghai）
工作区：`/home/enthlinn/BGW320`
目标：为 ImmortalWrt 主线内核（6.18 LTS）移植 BCM6858/96858 闭源驱动准备自包含的源码与参考材料。

> 2026-12-20 更新：已按用户要求把内核从 6.18.67 切换到最新 **6.18.69**，并开始 M0 构建与厂商驱动编译适配（见 §8）。
> 仍**未接触板子**（串口/TFTP/SSH/插座均未操作），未修改任何参考工作区。

---

## 1. 当前目录结构

| 路径 | 大小 | 文件数 | 说明 |
|---|---:|---:|---|
| `immortalwrt/` | 122M | 11,767 | **ImmortalWrt 最新 master**（depth=1 克隆，GPL） |
| `linux-6.18.69/` | 1.7G | ~91k | **Linux 6.18.69** 官方源码（最新 6.18 LTS；ImmortalWrt 锁定已同步为 .69） |
| `port/` | 1.2G+ | — | 适配工作区：M0 构建脚本/产物、厂商驱动编译探针、lport/phys 6.18 适配树与补丁 |
| `vendor/broadcom-sdk/` | 567M | 5,723 | Broadcom SDK 5.02.04patch2xpon 有线数据面源码（已去 `.o`/构建产物） |
| `vendor/asus-gpl/5.02axhnd.675x/` | 28M | 522 | Asus GPL 5.02axhnd.675x 的 6858 有线/PHY/LPORT 源码子集 |
| `vendor/hnd17-src/` | 9.7M | 304 | Asus GPL HND 17.10.188.6401 WiFi（dhd/wl）原树子集 |
| `docs/reference/` | 1.1M | — | 从 `bgw-cfe` 复制的主线移植调研/方案/脚本/DTS 参考 |
| `dl/` | 149M | — | `linux-6.18.69.tar.xz` + `SHA256SUMS` |
| `kernel-4.1.45/` | 598M | 31,657 | 旧 4.1.45 源码包（已有 AOCI 基线），含 BCM 内核补丁与 HND17 移植树 |
| `bgw320-4.19.183-kernel-5a1b77c36/` | 1.1G | 64,223 | 4.19.183 源码包（已有 AOCI 基线），含 4.19 代厂商驱动参考 |
| `CFE-0034-source/` | 383M | 7,469 | CFE 0034 源码包（已有 AOCI 基线） |

---

## 2. 主线内核与 ImmortalWrt

### 2.1 ImmortalWrt

- 仓库：`https://github.com/immortalwrt/immortalwrt.git`，分支 `master`
- commit：`78eb1c4aeb24ef3f48676a682255beb7fa31bc8b`（2026-12-15）
- 版本锁定：`target/linux/generic/kernel-6.18`
  - `LINUX_VERSION-6.18 = .69`（2026-12-20 已由上游锁定的 .67 升级）
  - `LINUX_KERNEL_HASH-6.18.69 = c69bc4aeda5eb41d8b150b2a019b9fdddffb6286c772ff6631a88c1f42c93a04`
- ImmortalWrt master 目前仍**没有 bcm6858/bcm96858 target**；现有 Broadcom 目标只有 `bcm4908`（NAND/jffs2 参考板）与 `bcm27xx/bcm47xx/bcm53xx` 等，`bcm6858` 需新建 target。
- 通用配置 `target/linux/generic/config-6.18` 示例：`# CONFIG_ARCH_BCMBCA is not set`、`# CONFIG_MMC_SDHCI is not set`（尚无 6858 相关项）。

### 2.2 Linux 内核

- 下载：`https://cdn.kernel.org/pub/linux/kernel/v6.x/linux-6.18.69.tar.xz`
- SHA-256：`c69bc4aeda5eb41d8b150b2a019b9fdddffb6286c772ff6631a88c1f42c93a04`
  （与 kernel.org `sha256sums.asc` 一致；ImmortalWrt `target/linux/generic/kernel-6.18` 已同步为 .69）
- 解压树：`linux-6.18.69/`，`Makefile` 实测 `VERSION=6 PATCHLEVEL=18 SUBLEVEL=69`
- 已迁移 2026-12-04 的 M0 起始板级 DTS：
  - 新增 `arch/arm64/boot/dts/broadcom/bcmbca/bcm96858-bgw320-505.dts`
    （1 GiB 内存、uart0、chosen bootargs；已随 6.18.69 M0 编译通过）
  - `arch/arm64/boot/dts/broadcom/bcmbca/Makefile` 已加入 `bcm96858-bgw320-505.dtb`
- 说明：2026-12-20 kernel.org 状态为 `mainline 7.4-rc7 / stable 7.3.10 / longterm 6.18.69`；
  本次按 ImmortalWrt master 的 6.18 线选最新 longterm **6.18.69**。旧 6.18.67 树与 tar 已删除。

---

## 3. BCM6858 厂商驱动源码

### 3.1 `vendor/broadcom-sdk/`（内部移植用，专有/受限）

来源：`/home/enthlinn/bgw-cfe/work/sdk-build-41/`（SDK 5.02.04patch2xpon）的 `bcmdrivers/`、`rdp/`、`shared/`，
rsync 时排除了 `*.o`、`*.ko`、`*.cmd`、`Module.symvers`、`*.a`、`modules.order` 等构建产物。

| 子目录 | 大小 | 关键内容 |
|---|---:|---|
| `bcmdrivers/` | 449M | `opensource/net/enet/{impl7,shared}`、`opensource/char/{rdpa_mw,rdpa_drv,rdpa_gpl_ext,fpm,...}`、`broadcom/char/{bpm,pktrunner,pktflow,...}`、`broadcom/net/wl/impl30/`（WL 源码） |
| `rdp/` | 96M | `drivers/{rdpa,rdd,bdmf,rdp_subsystem,rdp_drv,rdpa_gpl,rdpa_user}`、`projects/PON_6858/`、`firmware/` |
| `shared/` | 23M | `opensource/drv/{lport,phys,unimac,mdio,xport}`、`opensource/include/`、`broadcom/include/`、`boardparms/` |

统计：2,696 个 `.c`、2,718 个 `.h`（排除构建产物后）。

许可证口径（沿用 `SOURCES-INVENTORY.md`）：
- GPL/DUAL-GPL：`enet/impl7`、`lport`、`phys`、`unimac`、`mdio`、`xport`、`bdmf`、`rdpa_gpl`、`rdpa_mw`、`rdpa_drv`、`rdpa_gpl_ext` 等；
- **proprietary（仅内部改、分发只发二进制 `.ko`）**：`rdpa`、`rdd`、`rdp_subsystem`（autogen）、`pktrunner`、`pktflow`、`bpm`、`gpon`。

> 注意：`kernel-4.1.45/` 是独立 GitHub 源码树，**不含 `rdp/` 工程树**（`scripts/build-kernel.sh` 明确不随包提供），
> 因此这里补齐了 `rdp/` 与完整 `shared/`；`kernel-4.1.45/kernel` 已含 BCM 内核补丁层
> （`net/core/{blog,blog_rule,nbuff,gbpm,iqos,flwstif}.c` 及 `include/linux/` 对应头）。

### 3.2 `vendor/asus-gpl/5.02axhnd.675x/`（公开 GPL 子集）

来源：`SWRT-dev/asuswrt-bcm` commit `2f655d718a110f9b1a45fb1166d701ff2bce850c` 的
`release/src-rt-5.02axhnd.675x/` 稀疏检出（203 个 `.c`，0 个 `.o`）：
- `bcmdrivers/opensource/net/enet/impl7`（6858 完整有线主驱动，含 `enet.c`/`sf2.c`/`runner.c`/`rdp_ring.c` 等）
- `shared/opensource/drv/{lport,phys,unimac,mdio,xport}`
- `rdp/drivers/rdpa_gpl`、`bcmdrivers/opensource/char/{rdpa_mw,rdpa_drv,rdpa_gpl_ext}`
- `kernel/dts/6858/`、`targets/96858GWO/`

### 3.3 `vendor/hnd17-src/`（公开 GPL，WiFi/HND）

Asus GPL HND `17.10.188.6401` 源码子集（dhd_sys/wl_sys/shared/proto/include/glue/wlioctl/dongle_include 等），
用于主线 WiFi 路线（dhd 经典 flowring，不依赖 rdpa）。
注：已移植到 4.1.45 的版本在 `kernel-4.1.45/hnd/`（含 `patches/0001..0009` 与 `vendor-enet-shim/`）。

### 3.4 已有 AOCI 源码树（本工作区原有）

| 目录 | AOCI | 对移植的用途 |
|---|---|---|
| `kernel-4.1.45/` | 基线 31,633 文件 | 4.1 代 BCM KF 内核补丁、DTS（`dts/`）、`hnd/` 移植树、`bcmdrivers/` 源码 |
| `bgw320-4.19.183-kernel-5a1b77c36/` | 基线 62,169 文件 | 4.19 代 `vendor/broadcom`（enet/rdpa_gpl/bdmf/rdpa_mw 等）与板级 DTS 参考，更接近 6.18 API |
| `CFE-0034-source/` | 基线 7,420 文件 | CFE 0034 源码与参考二进制 |

---

## 4. 参考材料（来自 bgw / bgw-cfe）

已复制到 `docs/reference/`（原文件保留在各自工作区）：
- `SURVEY.md`、`EVIDENCE.md`：6.18/7.4 主线对 BCM6858 的支持现状与 kernel.org/LKML 证据
- `PORT-SCOPE.md`：4.1 → 6.18 有线数据面移植施工图（305 个编译错误实测、API 迁移表、工作量评估）
- `ROADMAP.md`：M0–M6 阶段计划
- `SOURCES-INVENTORY.md`、`DOWNLOADS.md`：厂商/公开源码清单与下载校验
- `mainline-port-guide.md`：4.1.45 自制内核经验、ABI 约束、启动链、TFTP 纪律
- `IMMORTALWRT-PORT-PLAN.md`、`README-EXTRACT.md`
- `mainline-port-spike/`：6.18 编译探针脚本、`sdk-flags.mk`、`compat-include/linux/` 19 个头
- `mainline-port-m0/`：M0 构建/initramfs/ELF/TFTP 脚本与暂停记录（`PARKED.md` / `ABORTED.md`）
- `mainline-port-refs/`：主线参考驱动、OpenWrt bcm4908、厂商 96858.dts、社区文章快照
- `mainline-port-tools-inventory.py`

未复制但可按绝对路径查阅的参考工作区：
- `/home/enthlinn/bgw-cfe/HANDOVER.md`、`/home/enthlinn/bgw-cfe/work/hnd17-port/`、`work/hnd17-port-artifacts/`
- `/home/enthlinn/bgw-cfe/work/fw-probe/`（4.19.183 内核/DTB/rootfs 提取物）、`work/k419-183/`
- `/home/enthlinn/bgw/work/u2/`（TFTP/netboot 脚本）、`work/m1-netboot/`（板端部署工具）
- `/home/enthlinn/bgw/work/re-drivers/`（源码↔模块对照、反汇编/API 表）
- `/home/enthlinn/bgw/work/swt-asuswrt/`、`/home/enthlinn/bgw-cfe/work/sdk-build-41/`（完整原始 SDK 树）

---

## 5. 关键事实（准备阶段已确认）

1. **BCM96858 是 BCM6858 的参考板/料号别名**，主线走 `ARCH_BCMBCA`，compatible 链为 `brcm,bcm96858` → `brcm,bcm6858` → `brcm,bcmbca`。
2. **主线 6.18 有 `arch/arm64/boot/dts/broadcom/bcmbca/bcm6858.dtsi` 与 `bcm96858.dts`**（CPU/GIC/timer/watchdog/UART/GPIO/LED/RNG/HSSPI/NAND/DMA）；
   但**没有** eMMC/SDHCI、PCIe、USB、以太网/Runner、WiFi 驱动与节点。
3. **主线没有 `bcm4908_enet` 之外可用的 6858 以太网路径**：`bcm4908_enet`/`bcmgenet`/`bcm_sf2`/`b53` 均不匹配 6858；
   6858 是 `enet/impl7` + Runner/RDPA 数据面。
4. **WiFi**：`brcmfmac` 不支持 BCM43684；主线可行路线是 Asus HND 17.10 的 `dhd` 源码（经典 flowring，生产已验证不依赖 rdpa）。
5. **eMMC**：厂商私有 `brcm,bcm63xx-sdhci` 源码在 `sdk_pristine`/`kernel-4.1.45` 参考中（主线无匹配驱动）。
6. **板级差异**：DDR 1 GiB；UART0 用主线 `bcm6858.dtsi` 的 `periph_clk = 200 MHz`（不要照抄 4.1 厂商 disabled 节点的 29.4912 MHz）；CFE 未熔断安全启动，开发期一律 TFTP 内存启动、零 eMMC 写入。
7. **API 迁移重点**（来自 `PORT-SCOPE.md` 实测 305 错）：BCM 私有 `sk_buff` 字段/辅助 API、`netif_napi_add` 3 参数、`dev->trans_start/last_rx`、`ethtool_ops`、`timer_setup`、`proc_ops`、`prandom_u32`、`do_gettimeofday`、BCM 内核 `nbuff/blog/gbpm/bcmFun_*` 补丁层需重写或 stub。
8. **分发边界**：SDK 源码仅内部工程/移植使用，对外只发预编译二进制；GPL 改动按 GPL-2.0 发布（详见 `ROADMAP.md` §3b）。

---

## 6. 尚未做的部分（下一步）

- [x] 在 `linux-6.18.69/` 上按 M0 计划编译 `Image`/`dtbs`（已完成，见 §8）
- [x] 在 ImmortalWrt 中新增 `target/linux/bcm6858` target 目录、`config-6.18`、镜像骨架（已完成，见 §8.9；完整镜像/rootfs 与包接入待续）
- [ ] 将 `vendor/broadcom-sdk` 与 `vendor/asus-gpl` 源按组件接入内核/外部模块构建（先做 API 兼容层与 `sdk-flags.mk` 路径修正）
- [x] 交叉编译探针复跑（对齐 `docs/reference/mainline-port-spike/`，目标内核 6.18.69；基线 305 错，lport/phys 已清零，enet 待续）
- [ ] 后续如需要，为 `immortalwrt/`、`linux-6.18.69/`、`vendor/`、`port/` 初始化 AOCI 基线（本次未做）
- [ ] 板端测试前先确认串口/TFTP/断电通道与零写盘断言（按历史 runbook，尚未接触板子）

---

## 7. 校验记录

```text
immortalwrt HEAD              = 78eb1c4aeb24ef3f48676a682255beb7fa31bc8b
ImmortalWrt kernel lock       = 6.18.69
linux-6.18.69.tar.xz sha256   = c69bc4aeda5eb41d8b150b2a019b9fdddffb6286c772ff6631a88c1f42c93a04
linux-6.18.69 Makefile        = VERSION 6 / PATCHLEVEL 18 / SUBLEVEL 69
M0 Image                      = 49,547,776 B md5 d3175fc8a51e30368cc8d69cba131950 (含 pktc 字段 + 新 DTS)
M0 DTB                        = 5,738 B md5 ba60e16ff5a82884ed7805ab7fb9be49 (新增 reserved-memory + brcm_legacy)
新增板级 DTS                  = arch/arm64/boot/dts/broadcom/bcmbca/bcm96858-bgw320-505.dts
```


---

## 8. 2026-12-20 更新：6.18.69 M0 构建与驱动适配起步

### 8.1 内核切换与 M0 构建

- `linux-6.18.69/` 已就位；`immortalwrt/target/linux/generic/kernel-6.18` 已更新为 `.69` + 对应 SHA-256。
- `port/m0/build.sh`：使用 `bgw-cfe` 的 gcc 13.3.0 工具链，树外构建目录 `port/build-m0/`；
  修正了上次 M0 的两个 choice 陷阱（`ARM64_VA_BITS=48`、`DEBUG_INFO_NONE=y`）。
- 结果：**Image 49,547,776 B（最新 md5 `d3175fc8a51e30368cc8d69cba131950`（2026-12-21 含 pktc 字段与新 DTS 重编））、
  `bcm96858-bgw320-505.dtb` 5,299 B（md5 `28aa5e850d0fcd973e8bc43e9857b9ab`）编译成功，0 warnings**；
  产物与日志在 `port/m0/out/`，配置校验通过（`ARCH_BCMBCA=y`、`SERIAL_BCM63XX_CONSOLE=y`、`VA_BITS=48`、`DEBUG_INFO_NONE=y`）。

### 8.2 厂商驱动 6.18.69 编译基线（`port/vendor-spike/`）

以 `vendor/broadcom-sdk` 源码（4.1 SDK 5.02.04patch2xpon）为目标，在 6.18.69 arm64 上逐文件编译：

| 组件 | 对象数 | 错误数（基线） |
|---|---:|---:|
| enet impl7（6858 实际编译对象） | 11 | 203 |
| lport + phys（6858 子集） | 22 | 68 |
| unimac（仅记录；6858 无此硬件） | 1 | 34 |
| **合计** | 34 | **305** |

错误类型与 `docs/reference/PORT-SCOPE.md` 一致（skb/net_device 字段、proc/timer API、BCM skb 辅助函数、nbuff/blog 头依赖等）。

### 8.3 lport/phys 首批 6.18 适配（`port/drivers/`）

从 `vendor/broadcom-sdk` 复制出工作副本（不改 vendor 原树），修改记录在
`port/patches/0001-lport-phys-6.18.69-compat.patch`：

- 头文件：补 `<linux/string.h>`（`lport_drv.c`/`mac_drv.c`/`mac_drv_lport.c`）、
  `<linux/init.h>`/`<linux/module.h>`；`proc_cmd.h` 6.18 兼容副本（`PDE_DATA`→`pde_data`、
  `file_operations`→`proc_ops`）。
- include 顺序：`lport/ag` 放到 SDK 项目头之前，使 `lport_intr.c` 使用 lport 自己的
  `ru.h`/`ru_chip.h`/`BCM6858_A0_LPORT_AG.h`（消除 56 个错误）；
  配置宏补 `CONFIG_BCM96858=1`（恢复 `bcm_map_part.h`→`6858_map_part.h`→`LPORT_IDX`）。
- API 迁移：`init_timer`/`del_timer`/`del_timer_sync` → `timer_setup`/`timer_delete_sync`，
  timer 回调改为 `struct timer_list *`；`core_param` 在 `MODULE` 下退回 `module_param`；
  `postcore_initcall` 在模块探针下用 `#ifndef MODULE` 保护（最终目标仍是内核内建 `obj-y`）。
- 结果：**lport + phys 共 23 个手写 `.c` + 24 个 AG 自动生成 `.c` 全部 0 error**，
  合并成 `port/drivers/bcm_lport_phys.ko`（3,068,432 B，`vermagic 6.18.69 SMP preempt mod_unload aarch64`）链接成功（modpost 仅有 missing `Module.symvers` / 未解析符号 warning）。
- 仍有 49 个未解析符号（`port/drivers/logs/undefined-symbols.txt`），其中 BCM 专有符号需要后续 shim：
  `BcmHalMapInterrupt`、`BpGet10GTxDisGpio`、`BpGetEthernetMacInfoArrayPtr`、`BpGetLedsAdvancedInfo`、
  `bcm_gpio_set_data`、`bcm_legacy_irq_map`、`remap_ru_block_addrs`、`mac_drv_unimac` 等。

### 8.4 enet impl7 + BCM 内核框架 6.18 适配（2026-12-20 晚续做）

1. **内核兼容字段补丁**（`port/patches/0002-kernel-6.18.69-bcm-compat-fields.patch`）：
   - `include/linux/skbuff.h`：补 4.1 BCM KF 的 `RecycleFuncP`/`SKB_*`/`wlFlowInf_t`、
     `struct sk_buff` 尾部的 `recycle_flags`/`fkbInSkb`/`blog_p`/`wl`/`queue`/`recycle_hook`/
     `recycle_context|next_free|fpm_num`/`clone_wr_head`/`clone_fc_head`，
     以及 `struct skb_shared_info` 的 `dirty_p`；
   - `include/linux/netdevice.h`：补 `struct netdev_path` 与 `net_device.path`。
   - 这些字段只加在结构尾部（net_device 为 `priv[]` 之前），不移动既有字段偏移；仍需按新内核重编所有驱动/模块。
2. **compat 层**：
   - `port/drivers/compat-include/linux/bcm_6_18_compat.h`：force-include 的 6.18 API 映射
     （`del_timer*`→`timer_delete*`、`prandom_u32`→`get_random_u32`、`PDE_DATA`→`pde_data`、
     `skb_avail_headroom`/`skb_aligned_size`/`skb_bpm_tainted`、`netdev_path_*`、`bridge_*` 空桩、
     缺失 IFF 兼容位等）；
   - `port/drivers/compat-include/linux/` 已从 kernel-4.1.45 的 19 个头拷成实体文件（可编辑）；
   - `port/drivers/compat-include/bcm_skb_compat.c` / `port/enet/bcm_skb_compat.c`：`skb_headerinit()` 等移植；
   - `port/drivers/compat_shims.c`：`bcmFun_reg/dereg/get`、blog 空桩、`kerSysGetMacAddress`、
     `skb_header_alloc`、`fkb_free` 最小实现，以及 boardparms/irq/gpio/remap 临时桩。
3. **enet 源码适配**（`port/patches/0003-enet-6.18.69-compat.patch`，修改 6 个文件）：
   - `enet.c`：`netif_napi_add_weight`、`ndo_get_stats64` 改 void、`dev_set_mac_address` 3 参 + `sockaddr_storage`、
     `needs_free_netdev`、去掉 `last_rx`/`clr_stats`；
   - `port.c`：去掉 6.18 `rtnl_link_stats64` 不存在的 3 个 BCM 扩展统计字段；
   - `bcmenet_proc.c/.h`：`do_gettimeofday`/`timeval` → `ktime_get_real_ts64`/`timespec64`；
   - `enet_ethtool.c`、`shared/bcmenet_ethtool.c`：`get_settings`→`get_link_ksettings`、
     `get_ts_info` 改用 `kernel_ethtool_ts_info`、移除过时的 IFF 编译期断言；
   - 另补 `bp_parsing.c` 的 `drivers/bcm_chip_arch.c` include 路径。
4. **实测结果**：
   - 11 个 6858 enet 对象（`enet/port/bp_parsing/stub/runner/rdp_ring/bcmenet_proc/phy_drv_pon/enet_ethtool/bcmenet_ioctl_compat/shared_bcmenet_ethtool`）
     在 6.18.69 下**全部 0 error**（原 203 错）；
   - `port/enet/bcm_enet_probe.ko`（979,792 B）构建成功；
   - 与 `port/drivers/bcm_lport_phys.o` 做 `ld -r` 合并链接测试：剩余未解析符号 135 个，
     其中除 34 个 `bdmf_*`/`rdpa_*`（需要在下一阶段移植 bdmf/rdpa 或按最小 host-ring 路线替换）外，
     其余均为缺 `Module.symvers` 的普通内核导出符号（完整内核构建时自然解析）；
   - 日志：`port/enet/logs/module-built4.log`、`port/enet/logs/undefined-combined.txt`。

### 8.5 support 层 6.18 适配（boardparms / GPIO / IRQ / RU map，2026-12-20 深夜续做）

已从 `vendor/broadcom-sdk` 拷入 `port/support/` 并在 6.18.69 下逐个编译通过（全部 0 error）：

| 文件 | 来源 | 6.18 修改 | 说明 |
|---|---|---|---:|---|
| `boardparms.c` | `shared/opensource/boardparms/bcm963xx/` | 无 | 已含 `g_bgw320_505[]` 完整板级表（BGW320-505） |
| `bp_funcs.c` | 同上 | 无 | boardparms 查询函数 |
| `bcm_gpio_impl1.c` | `shared/opensource/drivers/` | 无 | 6858 使用 impl1（`GPIO` 寄存器），已导出 `bcm_gpio_set_data` 等 |
| `bcm_arm_irq.c` | `bcmdrivers/.../plat-bcm/impl1/` | 无 | `BcmHalMapInterrupt(Ex)`，`request_irq` 封装 |
| `bcm_legacy_io_map.c` | 同上 | **有** | 6.18 无 `CLOCKSOURCE_OF_DECLARE`，改用 `subsys_initcall` + `of_find_compatible_node("brcm,brcm-legacy")`；补丁 `0004` |
| `bcm_ru_map.c` | 同上 | 无（仅调整 include 顺序到 lport/ag） | `remap_ru_block_addrs`/`bcm_io_block_virt_base_get`/`xrdp_virt2phys` |

- `port/support` 已加入 `lport/ag` 头优先，使 `ru_types.h` 使用 lport 版本，避免 project `ru_config.h` 的 `bdmf_session_handle` 依赖。
- `port/drivers/compat_shims.c` 中原 boardparms / `BcmHalMapInterrupt` / `bcm_legacy_irq_map` / `bcm_gpio_set_data` / `remap_ru_block_addrs` / Bp 系列临时桩**已移除**，保留 bcmFun、blog、MAC 地址、`skb_header_alloc`、`fkb_free`、`bcm_tcp_v4_recv`、`mac_drv_unimac` 空变量，以及新增 `kerSysGetExtIntInfo()`（返回 0；bcm_extirq 尚未移植）。
- 合并链接（lport/phys + enet + support 8 个 `.o`，`ld -r` 成功）：剩余未解析符号 145 个；其中 **仅剩 34 个 BCM 符号**（14 个 `bdmf_*` + 20 个 `rdpa_*`），其余 111 个为缺 `Module.symvers` 的普通内核导出符号。
- 记录：`port/enet/logs/undefined-combined.txt`、`port/support/logs/*.log`。

### 8.6 bdmf 与 rdpa_gpl 6.18 适配（2026-12-20 深夜续做）

- **bdmf（GPL，kernel framework）**：拷贝 `rdp/drivers/bdmf/{framework,system,shell}` 到 `port/bdmf/`，
  按原 SDK `bdmf.o` 的对象集合（framework 10 + system 2 + linux/ce 4 + shell/linenoise 2）在 6.18.69 下构建：
  - 修改 2 个文件（补丁 `0005`）：
    * `system/linux/bdmf_chrdev.c`：`access_ok(VERIFY_WRITE/VERIFY_READ, addr, size)` → 6.18 的 `access_ok(addr, size)`；
    * `system/linux/bdmf_system_common.c`：移除 `mm_segment_t`/`get_fs`/`set_fs(KERNEL_DS)`（6.18 vfs_read/vfs_write 不再需要），
      `fcheck(STDOUT_FILENO)`→`NULL`（改走 vprintk），`setup_timer`→`timer_setup` + `timer_container_of`，
      删除 inline 函数 `bdmf_calloc` 的 `EXPORT_SYMBOL`（6.18 modpost 报 local symbol exported），补回 `int n;`；
  - 构建配置补 `-DBDMF_SYSTEM_LINUX -DBDMF_SHELL -DCONFIG_LINENOISE -DLINENOISE_DISABLE_HIST_SAVE -DBDMF_HISTORY`；
  - **`port/bdmf/bdmf_probe.ko`（1,485,904 B）构建成功，0 error**。
- **rdpa_gpl（GPL 门面，28 个 .c）**：原样复制到 `port/rdpa_gpl/`，配合 compat 头与 `-include rdpa_api.h` 编译：
  - **28 个对象全部 0 error，`port/rdpa_gpl/rdpa_gpl_probe.ko`（1,287,984 B）构建成功**；
  - 其提供 `rdpa_cpu_*`/`rdpa_port_*`/`rdpa_system_get` 等 GPL 包装函数（内部通过 `f_rdpa_*` 函数指针转发，指针由 rdpa 核心模块填充）。
- **全量合并链接**（lport/phys + enet + support 6 + bdmf + rdpa_gpl）：
  - `ld -r --allow-multiple-definition` 成功（重复的 `init_module/cleanup_module` 是分开的 `.ko` 探针对象各自带 module 入口的测试工件；正式入内核树用内建/模块组织即可）；
  - 剩余未解析符号 **140 个，全部是普通内核导出符号**（缺 `Module.symvers`），**BCM 专有未解析符号已归零**；
  - 记录：`port/enet/logs/undefined-combined2.txt`、`port/bdmf/logs/build.log`、`port/rdpa_gpl/logs/build.log`。
- 新增 `port/drivers/compat-include/stdarg.h`（转发 `linux/stdarg.h`）供 bdmf 等源码的 `#include <stdarg.h>` 使用。

### 8.7 rdpa 核心全量适配与 DTS 补全（2026-12-21 凌晨续做）

1. **rdpa 核心（Proprietary 源码，202 个对象）编译通过**：
   - 从 `rdp/projects/PON_6858/target/{rdpa,rdd,rdp_subsystem}` 复制源码到 `port/rdpa-core/`（含 autogen/rdd 生成代码）；
   - 修改 2 个文件（补丁 `0006`）：
     * `rdp_subsystem/data_path_init.c`：本地 `hash_init()` 与 6.18 `linux/hashtable.h` 宏冲突，重命名 `rdp_hash_init()`；
     * `rdpa/bgw_txhold.c`：`getrawmonotonic64(&ts)` → `ktime_get_raw_ts64(&ts)`；
   - 兼容头新增 `net/lib80211.h`（空转发，供 WL `linuxver.h` 包含）、`linux/slab_def.h`（转发 `linux/slab.h`）；
   - `struct sk_buff` 兼容字段补 `pktc_flags`/`pktc_cb[16]`（补丁 `0002` 已重新生成）；
   - **202 个对象全部 0 error，`port/rdpa-core/rdpa_core_probe.ko`（15,110,928 B）构建成功**。
2. **补齐剩余的 BCM 专有符号**（`port/support/bcm_misc_compat.c` + `compat_shims.c`）：
   - `BcmMemReserveGetByName()`：按主线 `/reserved-memory` 下 `dt_reserved_<name>` 节点解析 `fpm_pool`/`rnr_tbls` 等（`phys_to_virt`，no-map 的 rnr_tbls 映射策略待实机验证）；
   - `bcm_misc_xfi_port_get()`：按 4.1 `bcm_misc_hw_init_impl6.c` 依据 boardparms 找 XFI 端口；
   - `kerSysScratchPadGet()`：暂返回 0（无 scratchpad 条目）。
3. **全量合并链接（全部组件）**：
   - `lport/phys + enet + support(7) + bdmf + rdpa_gpl + rdpa-core` 经 `ld -r --allow-multiple-definition` 成功；
   - 剩余未解析 171 个，**全为普通内核符号**（缺 `Module.symvers`；含 `skb_put`/`skb_trim` 等），**BCM 专有未解析符号 0**；
   - 记录：`port/enet/logs/undefined-combined4.txt`。
4. **板级 DTS 补全**（`linux-6.18.69/.../bcm96858-bgw320-505.dts`，补丁 `0007`）：
   - 恢复 vendor `reserved-memory`：`dt_reserved_fpm_pool`（0x1e000000 + 32 MiB）、`dt_reserved_rnr_tbls`（0x1dc00000 + 8 MiB, no-map）、
     `dt_reserved_dhd0/1/2`（CFE 启动时 patch 的占位）；
   - 新增 `brcm_legacy` 节点（`compatible = "brcm,brcm-legacy"`，`interrupt-parent = <&gic>`）触发
     `bcm_legacy_io_map.c` 的 `bcm_legacy_irq_map`/`bcm_io_block_address` 初始化。
   - 注意：DTS 仅做过编译验证，`dt_reserved_dhd*` 占位 reg 与 no-map 映射的实际行为待板端确认。

### 8.8 下一步（尚未完成）

- [ ] 板端运行期验证（未接触板子）：DTB 启动、reserved-memory/no-map 映射、`brcm,brcm-legacy` 初始化、rdpa/rdpa_gpl/bdmf 加载顺序与 `f_rdpa_*` 绑定；
- [ ] 评估是否移植 `bcm_extirq.c` 的真实 `kerSysGetExtIntInfo`/外部中断配置（当前返回 0）与 `kerSysScratchPadGet` 真实实现；
- [x] uplink 到 ImmortalWrt `target/linux/bcm6858` 骨架与 `config-6.18`（2026-12-21 完成，见 §8.9）；
- [ ] 将 `port/` 下的 BCM 驱动模块接入 ImmortalWrt 包构建，并补齐 bcm_extirq / scratchpad 等运行期实现；
- [ ] WiFi HND17（dhd/wl）与板端 TFTP 验证尚未开始；全程未接触板子。

### 8.9 ImmortalWrt bcm6858 target 骨架（2026-12-21）

在 `immortalwrt/target/linux/bcm6858/` 新建 target（文件名与 bcm4908 对齐）：

- `Makefile`：`ARCH:=aarch64`、`BOARD:=bcm6858`、`BOARDNAME:=Broadcom BCM6858 / BCM96858 (ARMv8A)`、
  `FEATURES:=squashfs`、`SUBTARGETS:=generic`、`CPU_TYPE:=cortex-a53`、`KERNEL_PATCHVER:=6.18`、
  `KERNELNAME:=Image dtbs`、`DEFAULT_PACKAGES +=`（空，沿用目标默认包）。
- `generic/target.mk`：`BOARDNAME:=Generic`。
- `config-6.18`：基于 bcm4908 目标配置改写，275 行；关键项为 `ARCH_BCM=y`、`ARCH_BCMBCA=y`、
  `ARM64_VA_BITS=48` / `ARM64_VA_BITS_48=y`、`PGTABLE_LEVELS=4`（已修正 39 位 VA 遗留的 3）、
  `BLK_DEV_INITRD=y`、`RD_GZIP=y`、`DEVTMPFS=y`/`DEVTMPFS_MOUNT=y`、
  `MMC=y`/`MMC_BLOCK=y`/`MMC_SDHCI=y`/`MMC_SDHCI_PLTFM=y`、`SERIAL_BCM63XX=y`/`SERIAL_BCM63XX_CONSOLE=y`、
  命令行模板 `earlycon=bcm63xx_uart,0xff800640 console=ttyS0,115200`；
  显式关闭 BCM4908 专用驱动（`BCM4908_ENET`、`NET_DSA_BCM_SF2`、`PINCTRL_BCM4908`、
  `MTD_NAND_BRCMNAND`、`MTD_OF_PARTS_BCM4908`），并去掉 NAND/UBI/B53/DSA 旧项。
- `image/Makefile`：`Device/nokia_bgw320-505`（`DEVICE_DTS := broadcom/bcmbca/bcm96858-bgw320-505`、
  `SUPPORTED_DEVICES := nokia,bgw320-505`），`IMAGES` 暂为空（M0 只出内核 Image + DTB，完整镜像脚本待续）。
- `base-files/etc/board.d/02_network`：`lan=eth0`、`wan=eth1` 占位。
- `README`：目标骨架、M0 配置和 `port/` 驱动位置说明。
- `patches-6.18/`：
  - `301-arm64-don-t-issue-HVC-on-boot.patch`（沿用 bcm4908，CFE 不设 `SCR_EL3.HCE`）；
  - `700-arm64-dts-bcmbca-add-bgw320-505.patch`（**已补 DTS Makefile 的 `bcm96858-bgw320-505.dtb` 条目**，
    含完整 `bcm96858-bgw320-505.dts`）；
  - `701-kernel-bcm-compat-fields.patch`（`sk_buff`/`skb_shared_info`/`net_device` 兼容字段，
    由 `port/patches/0002` 路径改为 `include/linux/...`）。

验证记录：

- `make -s DUMP=1` 已生成 `tmp/info/.targetinfo-bcm6858` 与 `tmp/.config-target.in`；
  元数据识别到 `bcm6858` / `bcm6858/generic` / `DEVICE_nokia_bgw320-505`，
  `Target-Arch-Packages=aarch64_cortex-a53`、`Linux-Version=6.18.69`。
- 三个补丁在 6.18.69 原始 tar 解压树上 `patch -p1 --dry-run` 全部通过。
- 用 `scripts/kconfig.pl` 合并 `target/linux/generic/config-6.18` + `target/linux/bcm6858/config-6.18`，
  再在 6.18.69 源码上跑 `make ARCH=arm64 olddefconfig`（M0 工具链）成功且无 warning；
  确认 `PGTABLE_LEVELS=4`、`ARM64_VA_BITS=48`、`ARCH_BCMBCA=y`、`SERIAL_BCM63XX=y`、
  `BLK_DEV_INITRD=y`、`DEVTMPFS=y` 均保留，BCM4908 驱动保持 not set。
- 尚未跑完整 OpenWrt toolchain/kernel 编译（需要下载/构建 OpenWrt 工具链）；驱动包接入与镜像脚本仍待续。

### 8.10 OpenWrt 6.18.69 内核 prepare 与 generic 补丁适配（2026-12-21 续）

1. **target 补丁 prepare 已通过**：
   - 在 `immortalwrt` 生成 `.config`（bcm6858/generic/DEVICE_nokia_bgw320-505）并 `ln -sfn ../dl dl` 后，
     `make -j1 V=s target/linux/prepare` 连续通过 generic 全部补丁和 bcm6858 的 301/700/701，
     最终 touch `.prepared_...`；日志 `port/kcfg-verify/prepare-vs4.log`。
   - 期间新 target 补丁验证：`arch/arm64/boot/dts/broadcom/bcmbca/Makefile` 已加入
     `bcm96858-bgw320-505.dtb`，`701-kernel-bcm-compat-fields.patch` 两个 hunk 分别以 offset 4/13 应用成功。
2. **因 6.18.69 已上游化而移除的 generic 补丁**：
   - 删除 `target/linux/generic/backport-6.18/736-v7.4-net-ethernet-mtk_eth_soc-reset-dma_addr-for-every-RX.patch`
     （6.18.69 的 `mtk_poll_rx` 已声明 `dma_addr_t dma_addr;` 并在循环内置 `DMA_MAPPING_ERROR`）；
   - 删除 `target/linux/generic/backport-6.18/856-02-v7.3-xhci-prevent-endpoint-recovery-after-roothub-disconnect.patch`
     与 `856-03-v7.3-xhci-avoid-xhc-endpoint-changes-after-disconnect-or-link-error.patch`
     （6.18.69 已有 `connected:1`、`EP_DROP_PENDING`、roothub 断开/链路错误保护完整实现）。
3. **重基的 generic 补丁**：
   - `target/linux/generic/backport-6.18/786-01-v7.4-net-phy-add-phy_detach_internal-helper.patch`：
     6.18.69 的 `phy_detach()` 已包含 `rcu_dereference_protected(dev->hwprov, ...)` 安全修复，
     新 helper `phy_detach_internal()` 保留该逻辑，wrapper `phy_detach()` 只调用 helper；
     重基后 patch dry-run 及 prepare 均通过。
4. **内核编译现状**：
   - 首次 `make -j24 target/linux/compile` 失败于工具链未构建（`aarch64-openwrt-linux-musl-gcc` 不存在、
     host 缺 m4/flex/bison）；已在后台启动 `make -j24 tools/install toolchain/install`
     （日志 `port/kcfg-verify/toolchain-build.log`），待完成后再编译内核。

### 8.11 内核成功编译与 BCM 驱动包接入（2026-12-21 凌晨）

1. **工具链与内核**：
   - OpenWrt 自建工具链 `immortalwrt/staging_dir/toolchain-aarch64_cortex-a53_gcc-15.3.0_musl`
     （gcc 15.3.0 + musl）构建完成，host tools 与 toolchain 均成功。
   - 内核 syncconfig 交互/配置覆盖问题：`Kernel/Configure/Default` 会用 `.config.set` 覆盖 `.config`，
     因此必须把 arm64 配置 choice 的完整成员（`ARM64_4K_PAGES`、`ARM64_VA_BITS_48`、
     `# CONFIG_ARM64_VA_BITS_39 is not set`、`# CONFIG_MTD_BRCM_U_BOOT is not set` 等）写入
     `target/linux/bcm6858/config-6.18`，再运行 `yes '' | make kernel_oldconfig` 重写该文件（266 行）。
   - `make -j24 target/linux/compile V=s` **RC=0**（日志 `port/kcfg-verify/kernel-compile4.log`），
     生成 `build_dir/target-aarch64_cortex-a53_musl/linux-bcm6858_generic/linux-6.18.69/arch/arm64/boot/Image`
     （约 11 MiB）、`.../dts/broadcom/bcmbca/bcm96858-bgw320-505.dtb`、`vmlinux` 与 `Module.symvers`。
2. **厂商驱动适配结果（`port/`）**：
   - 修 `port/drivers/phys/phy_drv_crossbar.c:321`（`return -1;` → `return NULL;`）。
   - 公共兼容 shim 统一进 `port/support/compat_shims.c`：`kerSysGetExtIntInfo`、`mac_drv_unimac`、
     `fkb_free`、`skb_header_alloc`、`dev_kfree_skb_thread`、`skb_headerinit` 等；并补齐
     `BpGet*` 导出（`BpGetEthernetMacInfoArrayPtr`、`BpGet10GTxDisGpio`、`BpGetLedsAdvancedInfo` 等）。
   - 补 BCM6858 内核符号并导出：`BpGetCpuFrequency`、`GetNumMemoryBanks`、`GetMemoryBankInfo`、
     `bcm_arm64_read_reg`、`bcm_arm64_write_reg`、`bcm_sysport_*`、`bcm_ubus_*`、`rdp_dummy_dev` 等；
     bdmf 文件读写改用 `kernel_read`/`kernel_write`（`port/bdmf/bdmf.c`）。
   - 修 enet 无原型 `bcm_enet_exit` 的 section mismatch：改为 `static void bcm_enet_exit(void)`
     并由 `bcm_enet_probe` 的 `bcm_enet_exit` 调用路径保留；所有模块均以 OpenWrt KDIR 重建。
   - `rdpa-core` 原先缺的 9 个符号中，`get_rdp_freq` 已改为 `port/support/bcm_pmc.c` 的
     PMBM direct 实现（读取 RDPPLL）；GBPM 改为 `bcm_gbpm.c` 软件缓冲池，UBUS token credits
     改为 `bcm_ubus_credits.c` 写 MST_PORT_NODE，`rdp_dummy_dev` 改为 `bcm_rdp_dummy.c`
     40-bit coherent DMA 设备（见下文）。仅 `wan_serdes_config/type_get` 与 `wan_prbs_gen/
     status` 仍以 `compat_shims.c` 占位返回 0/NONE/无效。
   - 六个模块均构建成功：support、drivers(lport/phys)、bdmf、rdpa_gpl、enet、rdpa_core；
     support 单独导出 shim，其余通过 `KBUILD_EXTRA_SYMBOLS` 按依赖顺序链接（日志
     `port/owrt-test/logs/{support,drivers,bdmf,rdpa_gpl,enet,rdpa-core}.log`）。
3. **OpenWrt 驱动包**：
   - 新建 `immortalwrt/package/kernel/bcm6858-drivers/Makefile`（`KernelPackage/bcm6858-drivers`），
     `Build/Prepare` 从 `port/` 复制六个模块源码并清理构建产物，`Build/Compile` 按依赖顺序调用
     `$(KERNEL_MAKE) M=... MODULE.symvers`；`FILES` 打包六个 `.ko`（不含辅助 `drv_probe.ko`），
     `AUTOLOAD` 优先级 40。`target/linux/bcm6858/Makefile` 已加入
     `DEFAULT_PACKAGES += kmod-bcm6858-drivers`。
   - `make defconfig` 生成 `CONFIG_PACKAGE_kmod-bcm6858-drivers=y`；
     `make -j8 package/kernel/bcm6858-drivers/compile V=s` **RC=0**，产物
     `bin/targets/bcm6858/generic/packages/kmod-bcm6858-drivers-6.18.69-r1.apk`，
     日志 `port/owrt-test/logs/pkg-bcm6858-drivers.log`；modpost 仅提示各模块缺 `MODULE_DESCRIPTION`。
   - 自动加载文件为 `/etc/modules.d/40-bcm6858-drivers`，rootfs 安装 `bcm_support_probe.ko`、
     `bcm_lport_phys.ko`、`bdmf_probe.ko`、`rdpa_gpl_probe.ko`、`bcm_enet_probe.ko`、
     `rdpa_core_probe.ko`。文件内顺序被 kernel.mk 的 `sort` 排成字母序，但 kmodloader 按每个模块
     modinfo 的 `depends` 递归解析依赖，不依赖文件行顺序。
   - **PMC 实装与缓存坑（2026-12-21）**：新增 `port/support/bcm_pmc.c`（GPL），参考 vendor
     `shared/opensource/pmc/impl1/{clk_rst.c,pmc_direct_access_pmc1.h}` 与 `6858_map_part.h`：
     `ioremap(0x80280000, 0x1000)` 映射 PROCMON，PMBM base `0xc0`、stride `0x20`、bus
     `(devAddr >> 8) & 3` 限 2，ctl `+0x00`/wr_data `+0x04`/rd_data `+0x0c`；控制字为
     `START(bit31) | Read|Write(bit20) | ((devAddr & 0xff) << 12) | (wordOffset & 0xfff)`，
     **不置 bit24**（曾误加 `PMBM_CTL_ENABLE`，对照 vendor pmc1 后已移除）；有界轮询 100000 次，
     超时/PAUSE 错误返回 `-ETIMEDOUT`。实现并 EXPORT `ReadBPCMRegister`、`WriteBPCMRegister`、
     `get_rdp_freq`；RDPPLL `devAddr=0x10b`，寄存器 `ch01_cfg=0x0b`、`decndiv=0x11`、
     `decpdiv=0x12`，`fvco=50*ndiv_int/pdiv`，`mdiv` 优先取 `ch01_cfg` bit15 override 时低 8 位
     否则 `decpdiv>>16`，`fout=fvco/mdiv`；失败 `pr_warn` 后返回 400 MHz 保持 `rdpa-core` probe。
     同时从 `compat_shims.c` 删除旧 `get_rdp_freq` 常数桩，`port/support/Makefile` 加 `bcm_pmc.o`。
   - **GBPM/UBUS/RDPA DMA 实装（2026-12-21）**：`bcm_gbpm.c`（GPL，5% RAM 上限 32768 个
     2368 B 包缓冲、FIFO all-or-nothing `alloc_mult_buf`、`gbpm_bind` hooks 与 `gbpm_g[7]`
     兼容槽）；`bcm_ubus_credits.c` ioremap 各 MST_PORT_NODE（`0x8300C000..0x834AC000`
     每节点 `0x1000`）并写 `base+0x400+token*4` token credits；`bcm_rdp_dummy.c` 提供
     40-bit coherent mask 的 dummy device，由 `bcm_gbpm_init()` 创建、`bcm_pmc_exit()` 释放，
     修复 `rdp_mm.h` 因 NULL 设备导致的所有 coherent 分配失败。support 单独构建日志
     `port/owrt-test/logs/support-gbpm-dummy.log` RC=0。
   - **OpenWrt `.prepared` 缓存坑**：初次 `make package/kernel/bcm6858-drivers/compile` 返回 0，
     但因包目录已有 `.prepared` 未重跑 `Build/Prepare`，构建目录缺 `bcm_pmc.c`、APK 仍打包旧
     `bcm_support_probe.ko`。必须先 `make package/kernel/bcm6858-drivers/clean` 再 compile：
     重编 RC=0（435.86 s，日志 `port/owrt-test/logs/package-pmc2.log`），已核对构建目录
     `support/bcm_pmc.c`、stripped `bcm_support_probe.ko` 内 `ReadBPCMRegister` 与
     `RDPPLL read failed` 字符串、APK 内 6 个模块齐备（support 105864 B）。完整镜像重编
     `FAKEROOTDONTTRYCHOWN=1 make -j24 V=s` RC=0（`port/owrt-test/logs/full-image4.log`），
     `initramfs-kernel.bin` 已含 `bcm_pmc` fallback 字符串；其余镜像大小不变。
     加入 GBPM/UBUS/dummy 后再次 clean+compile RC=0（442.77 s，日志
     `port/owrt-test/logs/package-gbpm-dummy.log`，APK 1,760,655 B）；随后完整镜像
     `full-image5.log` RC=0，initramfs 仍为 32,989,192 B 且含
     `bcm_rdp_dummy: DMA device ready (40-bit coherent mask)`。
   - 完整构建：`FAKEROOTDONTTRYCHOWN=1 make -j24 V=s` **RC=0**（日志
     `port/owrt-test/logs/full-image3.log`；需该变量是因为构建沙箱里 `chown(0:0)` 返回 EINVAL，
     上游 fakeroot 只把 EPERM 当作可忽略错误）。为获得可启动的完整 userspace 并把 `Device/Export`
     的镜像 JSON 写出，给 `target/linux/bcm6858/Makefile` 的 `FEATURES` 加了 `ramdisk`，并在
     `.config` 开启 `CONFIG_TARGET_ROOTFS_INITRAMFS=y`（全新配置下 `ramdisk` 特性会默认开启）。
     产物在 `bin/targets/bcm6858/generic/`：
     - `immortalwrt-bcm6858-generic-nokia_bgw320-505-kernel.bin`（11,165,704 B，raw Image）
     - `immortalwrt-bcm6858-generic-nokia_bgw320-505-initramfs-kernel.bin`（32,989,192 B，
       已核对内嵌 cpio 包含 rootfs、六个 BCM 模块与 `/etc/modules.d/40-bcm6858-drivers`）
     - `profiles.json`、`sha256sums`、`immortalwrt-bcm6858-generic-nokia_bgw320-505.manifest`
   - 如果旧 `.config` 已显式保存 `# CONFIG_TARGET_ROOTFS_INITRAMFS is not set`，`make defconfig`
     会保留旧值，需要手工改成 `y` 后再执行 `make defconfig`。
4. **待办**：
   - 补全 `wan_serdes_*`/`wan_prbs_*` 真实实现，再上板验证（PMBM/RDPPLL、GBPM、UBUS、
     RDPA dummy DMA 设备已实装）；
   - `board-tftp-test` 仍待执行。

### 8.12 板端 TFTP 内存启动成功（2026-12-21 午前）

1. **启动结果**：通过 CFE TFTP 内存启动（`set_port 1` → `ldt host:k618p11.dtb` →
   `r host:k618p13.elf`），6.18.69 成功进入 `ImmortalWrt SNAPSHOT` root shell，
   `Machine model: Nokia BGW320-505 (BCM96858)`，4 CPU 全部上线，`6.18.69 #0 SMP`，
   `free -m` 显示 total 785208 KiB / available 644892 KiB；六个厂商模块全部加载，
   RDPA/GBPM/WAN PMC/lport/MDIO/BCM54991L 固件初始化完成，`eth0..eth4`、`bcmsw`、`br-lan`
   注册成功，无 Kernel panic。完整串口日志保存在 `port/owrt-test/logs/board-p13.log`
   （65,154 B，从 CFE 装载到 shell，含 4 次 shell 提示符）。
2. **本次上板前修复的关键问题**：
   - CFE 通过 `dtb_prepare` 在内存 `0x2000000` 写临时 DTB 并把 Ethernet buffer 地址写进
     DTB，必须把物理内存 `0x1000000..0x3ffffff` 保留给 CFE（新增 `dt_reserved_cfe_rdp`），
     否则内核会复用 CFE 网络 DMA 缓冲区并出现随机内存破坏/SLUB 崩溃；
   - `dt_reserved_rnr_tbls` 去掉 `no-map`（CFE 固件运行期会访问该区域），否则
     `rdpa_core` 的 `memset_io`/NATc 初始化在 `0x37800000` 触发外部同步 abort；
   - 4 CPU 使用设备树 `spin-table`（CFE 在 `0xfff8` 写入 4 个 CPU 的 release 地址），
     不再使用 PSCI；原 4 CPU 的 `inode->i_wb` 随机崩溃在正确原子/保留内存后未再出现；
   - support 的 `bcm_legacy_io_map_init` 原本只在非模块 `subsys_initcall` 执行，模块化后
     IO 块未 ioremap，导致 `0x82d2a000` 被截成 `0xd2a000`；现由 `bcm_gbpm_init()` 显式调用；
   - `bcm_pmc_wan_init()` 实装 WAN PMBM 电源/复位（`WAN capabilities=2237`、
     `Powering on Zone 0..6`、`sr_control=0`），使 WAN/BBH 寄存器可访问；
   - `bcm_rdp_dummy.c` 设置 `dma_coherent=true`，避免 RDPA 在 `bdmf_lock`
     (`get_cpu` + `spin_lock_bh`) 内走 `dma_direct_alloc` 的 vmap 路径触发
     `BUG_ON(in_interrupt())`；`rdp_mm.h` 的 `GFP_DMA` 改为 `GFP_KERNEL`；
   - `port/drivers/lport/lport_drv.c` 显式调用 `lport_serdes_drv_register()`，解决
     `bcm_lport_phys` 作为模块时 `merlin_direct_access` 未注册导致的
     `Merlin driver not registered`；
   - `port/rdpa_gpl/bcm_rdpa_mw_sys_init.c` 导出 `rdpa_init_system`，`enet` 启动时显式
     `rdpa_core_ready`/`rdpa_init_system`；`port/rdpa-core/rdpa/rdpa_module.c` 导出
     `rdpa_core_ready`；
   - 新增 `patches-6.18/702-kernel-bcm-skb-zero-full.patch`，把 `net/core/skbuff.c` 的
     skb 清零范围从 `offsetof(struct sk_buff, tail)` 改为 `sizeof(struct sk_buff)`，
     修复 `blog_p` 未初始化导致 `enet_xmit` 读取 `0x000002000000005c` 崩溃；
   - `port/enet` 的 `system_wq` 使用改为非 GPL-only 导出，避免 proprietary
     `rdpa_core_probe` 加载 GPL-only 符号的错误。
3. **构建产物**：
   - `k618p13.elf`（32,993,288 B，md5 `d8f2d9f48b9b0bd96e2f1a24c0746f75`），由
     `initramfs-kernel.bin`（32,989,192 B，md5 `5ede6e0c79a0ca9bdef3a29232c07982`）加 ELF 头
     生成，入口 `0x10000000`；
   - `k618p11.dtb`（5,927 B，md5 `832a91d0ced8993f033d6c2b1059a83a`，4 CPU spin-table +
     CFE/RNR 保留内存）；
   - 均位于 Windows TFTP 根目录 `C:\tftproot`，串口 COM9 由
     `C:\temp\com7relay.ps1` 转发到 `C:\temp\serial.log` / `serial.in`。
4. **已知待解决**：
   - 板端 shell 网络数据路径尚未验证通过：`eth0`/`br-lan` 已 UP、板端能收到物理层计数，
     但 `br-lan` 未学习到主机 MAC，板端 ping 主机失败，主机 ping `192.168.1.1` 的 ARP 也未解析，
     下一步需排查 RDPA CPU RX/TX ring（队列 3/4/16/17/18）与桥接转发；
   - `dev_addr_check` 警告：`eth0`/`eth1` 的 MAC 均为 `00:90:4c:1b:00:01`，需要正确读取
     boardparms 的 per-port MAC；
   - `wan_serdes_*`/`wan_prbs_*` 仍为最小占位；完整 flash 镜像未写入 eMMC（开发纪律：只做
     TFTP 内存启动，零 eMMC 写入）。

### 8.13 网络数据路径打通（2026-12-22 凌晨）

1. **新增关键修复（8.12 之后）**：
   - `port/support/bcm_pmc.c` 增加 `bcm_pmc_xrdp_init()`：依次对 XRDP、QM、RC_QUAD0..3
     做 SR 复位释放并写 RQ0..3 token credits（与厂商 `pmc_xrdp.c` 一致），随后再做
     WAN 上电（`bcm_pmc_wan_init`）与 `bcm_ubus_config()`；
   - `port/support/bcm_ubus_credits.c` 按厂商 `bcm_ubus_impl1.c` 实现 UBUS master
     窗口/BIU 解码配置、DDR/FPM 解码窗口和 token credits，保证 RDPA CPU 侧访问
     QM/RNR/FPM 的地址映射与生产固件一致；
   - `port/support/compat_shims.c` 增加真实 PSP scratchpad 存取（`kerSysScratchPadGet/Set`），
     `port/rdpa_gpl/bcm_rdpa_mw_sys_init.c` 导出并调用 `rdpa_init_system()` 创建 system
     对象；`enet` 启动时确保 `rdpa_core_ready()` 与 `rdpa_init_system()` 先于
     `bp_parse`/`mac_drivers_set`；
   - `port/rdpa-core/rdp_subsystem/rdp_cpu_ring_inline.h` 补齐 ring 缓存维护：CPU 写入的
     descriptor/index 用 `dc cvac` clean，硬件写入的 `write_idx`/RX descriptor 用
     `dc ivac` invalidate，并拒绝物理地址为 0 的无效 RX descriptor；解决缓存一致导致
     描述符读到 0 / `free_large_kmalloc` 崩溃；
   - `port/rdpa-core/rdp_subsystem/rdp_mm.h` 的 `GFP_DMA` 改为 `GFP_KERNEL`，避免在
     `bdmf_lock()`（`spin_lock_bh`）中触发 `DMA_DIRECT_REMAP` 的 `vmap` BUG；
   - 内核补丁更新：`703-kernel-bcm-skb-recycle.patch`（BGW 回收字段与 `skb_clone` 兼容）、
     `704-kernel-bcm-skb-clone-zero.patch`（`skb_clone` 初始化/继承 recycle 字段，禁止克隆
     继承 `SKB_RECYCLE`，修复克隆 skb 释放 GBPM 内部指针导致的 page dump）；
   - `port/drivers/lport/lport_drv.c` 显式 `lport_serdes_drv_register()`，`port/enet` 使用
     非 GPL-only 的 `system_wq`。
2. **p36 验证结果**：
   - 镜像/ELF：`initramfs-kernel.bin` 32,989,192 B（md5 `54397335cdb693730c295fa0d26ca49e`），
     `k618p36.elf` 32,993,288 B（md5 `674d62c00e5738c72f1a72f8acf80544`）；串口日志
     `port/owrt-test/logs/board-p36.log`（启动）与 `board-p36-test.log`（完整网络测试）。
   - 4 CPU、759,616 KiB 可用内存启动到 `root@ImmortalWrt`，6 个厂商模块全部加载；无 panic、
     无 page dump/free_large 警告。
   - 桥接：`ip link set eth1 master br-lan`，`br-lan=192.168.2.2/24`（主机 USB5G 网卡
     `192.168.2.104/24`）。`br-lan` 成功学习主机 MAC，ARP 完整；TX 描述符进入 QM 队列 257
     并通过 RNR 完成（`late_clean` 递增、`brcm_39` 中断计数增长）；`/proc/net/tcp` 记录到
     `192.168.2.104 -> 192.168.2.2:22` 的已建立/`TIME_WAIT` 连接，主机
     `Test-NetConnection 192.168.2.2 -Port 22` 返回成功，证明 RDPA CPU RX/TX 与桥接双向转发正常。
   - ICMP 说明：主机 ping 板卡 100% 丢包并非数据面故障——pktmon 只抓到主机发出的 echo request，
     板端 `InEchos/OutEchoReps` 同步增长，且主机 ping 网关 `192.168.2.1` 同样“无法访问目标主机”；
     为 Windows 防火墙拦截入站 ICMP。ARP reply 与 TCP 22 均已到达主机。
   - 上板复现脚本保存在 `port/owrt-test/boot_mem.py`（HA 断电+并发 CR flood 抓 CFE，
     `set_port 1` → `ldt` → `r`，等待 shell 并保存串口日志）。
3. **仍遗留的问题**：
   - `dev_addr_check` WARN：`eth0`/`eth1` 仍共用 fallback MAC `00:90:4c:1b:00:01`，需要按
     boardparms 为每个端口分配正确 MAC；
   - `wan_serdes_*`/`wan_prbs_*` 仍是最小占位，SFP/WAN SerDes 初始化与 PRBS 诊断尚未移植；
   - 调试输出：ring 初始化保留前 8 个 RX/2 个 feed 描述符的 `bgw-rdd` 日志，
     `bgw-txd` 诊断参数默认关闭；正式收敛前可清理；
   - 完整 flash 镜像仍未写入 eMMC（全程仅 TFTP 内存启动）。

### 8.14 per-port MAC、eMMC 与 WAN SerDes/PRBS 实装（2026-12-22 上午）

1. **per-port MAC（`port/support/bcm_mac.c` + `port/enet/enet.c`）**：
   - 新增 `bcm_mac.c`：从设备树根节点 `brcm_nvram` 读取 NVRAM 头（`ulNumMacAddrs` 偏移
     284、`ucaBaseMacAddr` 偏移 288），按端口槽位分配：eth0=base+0、eth1=base+1、
     eth2=base+3、eth3=base+4、eth4=base+5（跳过 WiFi 槽 2/6，wl0=base+2、wl1=base+6），
     24 位回绕；缺失时退回 `00:90:4c:1b:00:01` 并打印 `bcm_mac: base ... (source)`。
   - 导出 `kerSysGetMacAddress`/`kerSysReleaseMacAddress`，删除 `compat_shims.c` 中的旧硬编码；
     `enet_set_mac_addr()` 改用 `dev_addr_set()` 同步 `dev_addr_shadow`，
     `enet_dev_mac_set()` 通过 `enet_mac_id()`（ethN→N）取 per-port 槽位。
   - 板端实测（p37/p38/p39/p40）：`bcm_mac: base 20:78:52:c9:7d:37, count 10 (DT brcm_nvram)`，
     eth0=`20:78:52:c9:7d:37`、eth1=`...38`、eth2=`...3a`、eth3=`...3b`、eth4=`...3c`、
     bcmsw=`...40`、br-lan=`...37`；`dmesg | grep -c WARNING` 为 0，`dev_addr_check` 警告消失。

2. **eMMC SDHCI（`port/emmc/`）**：
   - 新增 `port/emmc/sdhci-bcm63xx.c`：按 6.18 `sdhci-pltfM` API 实现，寄存器
     `0xff858000/0xff858100/0xff858200/0xff858300`，GIC_SPI 95 level-high；
     quirk `BROKEN_ADMA|BROKEN_DMA` + `QUIRK2_STOP_WITH_TC`；strap 写 topcfg+0x54=1、
     ahbss+0|=1、轮询清除 boot `main_ctl` bit0；无 PMC 改频，使用 CAPS base clock
     （`periph_clk 200MHz` 可选）。
   - DTS 补丁：`immortalwrt/target/linux/bcm6858/patches-6.18/705-arm64-dts-bcmbca-bgw320-emmc.patch`
     在 `bcm96858-bgw320-505.dts` 追加 `sdhci@58000`（compatible `brcm,bcm63xx-sdhci`，
     reg-names `sdhci-base/topcfg/boot/ahbss-ctrl`，bus-width 8，non-removable，no-1-8-v）。
   - `bcm6858-drivers/Makefile` 的 `BCM_MODULE_DIRS` 追加 `emmc`，FILES 增加
     `emmc/sdhci-bcm63xx.ko`，AUTOLOAD 追加 `sdhci_bcm63xx`，Build/Compile 增加
     `$(KERNEL_MAKE) M=$(PKG_BUILD_DIR)/emmc modules`。
   - 板端实测：`mmc0: SDHCI controller on ff858000.sdhci [ff858000.sdhci] using PIO`、
     `sdhci-bcm63xx ff858000.sdhci: BCM63xx eMMC host ready (max_clk=100000000 Hz, core_clk=200000000 Hz)`、
     `mmc0: new high speed MMC card at address 0001`、`mmcblk0: mmc0:0001 4FTE4R 3.64 GiB`，
     14 个分区（p1..p14）+ boot0/boot1（4 MiB）+ rpmb（512 KiB）；只读读取第一扇区成功
     （MBR 有 `0x55aa`、分区类型 `0xee`），全程未写入 eMMC。

3. **WAN SerDes / PRBS（`port/support/bcm_wan_serdes.c`）**：
   - 新增 clean-room 实现（约 800 行）：BCM6858 GPON Eagle ONU10G，WAN RU MMIO
     `0x80144000` + PMI 间接访问（LP_1 地址 `(lane_word<<16)|reg`，lane_word
     `0x0800/0x0900`；LP_2 mask、LP_0 op、LP_3 ACK/ERR；`pmi_timeout_us` 默认 500us，
     clamp 5..5000）；实现 RESCAL/GEARBOX/TOP_OSR/MISC_2/LCREF PLL/复位/MISC_0..3、
     SerDes 初始化、LASER_OE、PON TXEN GPIO59、TOD 写入；PRBS 支持 Eagle PMD 寄存器
     `0xd0d9/d0da/d0db/d0e1/d0d1/d07c` 及 7/15/23/31 和关闭；非 GPON 返回 `-EOPNOTSUPP`。
   - 导出 `wan_serdes_config`、`wan_serdes_type_get`、`wan_prbs_gen`、`wan_prbs_status`、
     `wan_register_pmd_prbs_callback`；`port/support/Makefile` 追加
     `bcm_support_probe-y += bcm_wan_serdes.o`；删除 `compat_shims.c` 中的 4 个旧桩及导出。
   - 当前 `rdpa_init_system_fiber()` 是唯一调用 `wan_serdes_config()` 的路径，但启动流程
     尚未调用它；为无 userspace bdmf shell 的板端验证，新增显式 opt-in 模块参数
     `/sys/module/bcm_support_probe/parameters/selftest`：
     `echo config > .../selftest`（执行 GPON 配置）、`echo prbs7|15|23|31 > .../selftest`、
     `echo off > .../selftest`、`echo status > .../selftest`，`cat .../selftest` 显示
     `valid=N errors=N`；默认启动不触发任何 WAN 操作。
   - 板端实测（p39/p40）：`config` 返回 `rc=0 type=1`，日志为 `mapped WAN_TOP phys
     0x80144000 size 0x1000`、`PON TXEN GPIO59 out=1 (bp 0x3b)`、`PLL0_LOCK=1
     (0xd128=0x108)`、`RX_DSC_LOCK=0x1`、`DSC_STATE=9 (0xd01e=0x4800)`、`GPON SerDes
     configured (optics type 0)`。PRBS7/15/23/31 写入和状态读取全部成功、无内核错误；
     测试台未接光纤/环回，checker 未锁定时 `valid=0`、`errors≈1.24e9` 属预期。完整记录见
     `port/owrt-test/logs/board-p39-selftest.txt`、`board-p40-selftest.txt` 与
     `board-p40-selftest.log`。

4. **WiFi HND17 6.18 编译探针（仅 `port/wifi/`，尚未集成到镜像）**：
   - 报告 `port/wifi/REPORT.md`，探针 `port/wifi/probe.sh`；`port/wifi/compat-include/linux/wifi_6_18_compat.h`
     提供 `from_timer`、`netif_rx`、`kthread_complete_and_exit`、`mm_segment_t`/`set_fs/get_fs/KERNEL_DS`、
     旧 PCI DMA、`pci_is_enabled`、`strlcpy` 等 shim，另加 `compat-include/asm/unaligned.h`；
     `dhd_pcie_linux.c`、`dhd_linux_platdev.c`、`wl_cfg80211.c` 按 6.18 API 条件适配
     （cfg80211_ops 包装 radio_idx/link_id、change_beacon、links[0]、新 cac_event/ch_switch_notify）。
   - 结果：Stage A 39 个 CC 0 error（97 warning），Stage C 47 个 CC 0 error（108 warning），
     产出 `port/wifi/dhd.ko`（约 5.7 MiB）；modpost 未解析符号 Stage A 6 个
     （gbpm_free_buf、vfs_fstatat、wlcsm_nvram_k_set/get/getall、irq_to_desc）、
     Stage C 40 个（34 个 cfg80211 家族）。当前 `CONFIG_CFG80211` 未启用、`CONFIG_PCI` 未启用、
     DTS 无 PCIe 节点；主线 `pcie-brcmstb` 无 6858/963xx compatible，需厂商 `pcie-bcm963xx`
     + PMC/PHY；`set_fs/vfs_stat` 为 no-op 会落到未导出的 `vfs_fstatat`，须改 `kern_path`；
     Stage B（NBUFF/WMF/BLOG/WFD/Runner）未探测；固件路径 `/etc/wlan/dhd/43684b0/rtecdc.bin`
     与 `nvram.txt` 尚未加入仓库。首版最小 bring-up 估计 6–12 人日（PCIe 3–6 人日）。

### 8.15 p37–p40 构建与板端验证（2026-12-22 上午）

1. **p37（MAC + eMMC 验证）**：用恢复 705 补丁前的临时构建启动（日志
   `port/owrt-test/logs/board-p37.log`）。per-port MAC 正确、无 `dev_addr_check` 警告；
   eMMC 枚举和只读读第一扇区成功。p37 上尝试把 eth1 加入 br-lan 并改
   `192.168.2.2/24` 后 TCP 22 失败：主机可将 SYN 送到板端（`/proc/net/tcp` 为
   `SYN_RECV`），但主机侧未回 ACK；pktmon 抓包到板端 SYN-ACK 已到达 Windows NIC，
   Windows TCP 未响应。用 p36 ELF 在相同配置下复测同样失败（`board-p36-retest.log`），
   结合主机 HIPS 进程（`HipsDaemon/HipsTray`，火绒）判断为 Windows HIPS 拦截入站
   SYN-ACK/ICMP，而非 per-port MAC 回归；未修改主机 HIPS/防火墙。需要真正复测网络时请
   关闭主机 HIPS 或换 1 号机/其他主机。

2. **p38（完整重建，加入 bcm_wan_serdes 与 eMMC）**：把
   `705-arm64-dts-bcmbca-bgw320-emmc.patch` 移回 `patches-6.18/` 后
   `make package/kernel/bcm6858-drivers/clean` + `FAKEROOTDONTTRYCHOWN=1 make -j24 V=s`
   成功（`port/owrt-test/logs/p38-build.log`，`BUILD_RC=0`）；initramfs 32,989,192 B，
   含 `bcm_support_probe.ko`（含 `bcm_wan_serdes.o`）、`sdhci-bcm63xx.ko` 与 modules.d；
   启动日志 `board-p38.log`，MAC/eMMC 均正常。

3. **p39/p40（SerDes selftest 参数与去换行修复）**：
   - p39：`port/owrt-test/logs/p39-build.log`（`BUILD_RC=0`），initramfs md5
     `127c070390b7451fdab2441f55080e93`，`k618p39.elf` md5
     `9f396d348fe4f02d94272436ad02ac58`；启动 `board-p39.log`。`printf config` 验证成功，
     发现 `echo` 因 sysfs 传入尾部换行返回 `-EINVAL`。
   - p40：在 selftest 回调中用 `strim()` 裁剪换行，重新 clean 构建（`p40-build.log`，
     `BUILD_RC=0`），initramfs md5 `51bd35de51631657abebc4489f51b44a`，`k618p40.elf` md5
     `77a6c454050990c9f545bd5e9c6335d0`，DTB md5 `61d6d00910f572d75be3a7a494d337bf`；
     启动 `board-p40.log`。`echo config` 返回 `RC=0`，`echo prbs7/status/off` 成功，
     与 p39 结果一致。

4. **仍遗留 / 下一步**：
   - WAN SerDes 自动初始化路径尚未接入启动/WAN 配置流程（已在 §8.16 通过
     `bcm_wan_serdes` 的 `auto_init` + `enet` hook 接入）；
   - WiFi HND17 需完成 M2/M3：PCIe 控制器/PHY（厂商 `pcie-bcm963xx`）、`CONFIG_PCI` +
     DTS 节点、`CONFIG_CFG80211` 与 34 个 cfg80211 符号、`vfs_stat`→`kern_path`/
     `kernel_read`、Stage B WMF/BLOG/NBUFF 及固件/配置导入；
   - 网络端到端复测需在主机关闭 HIPS 或换测试机；
   - ring 初始化/队列分层仍有少量 `bgw-cpu`/`bgw-txh`/`bgw-rnr` 等调试日志，可在后续收敛；
   - 完整 flash/eMMC 镜像与写入尚未进行（继续保持只做 TFTP 内存启动、零 eMMC 写入）。

### 8.16 M2 第一轮：PCI/CFG80211 内核配置与 WAN SerDes 自动初始化（p41/p42，2026-12-22）

1. **内核配置（cfg-enable）**：
   - `immortalwrt/target/linux/bcm6858/config-6.18` 增加 `CONFIG_CFG80211=y`、
     `CONFIG_PCI=y`、`CONFIG_PCI_MSI=y`、`CONFIG_PCIE_BRCMSTB=y`。首次构建在
     syncconfig 阶段因 NEW 符号 `NL80211_TESTMODE` 失败（BUILD_RC=2）；执行
     `cd immortalwrt && yes '' | FAKEROOTDONTTRYCHOWN=1 make kernel_oldconfig` 生成并回写
     target 配置（日志 `port/owrt-test/logs/p41-oldconfig.log`，RC=0）。
   - p41 完整构建 `make -j24 V=s`（`p41-build.log`，BUILD_RC=0，0 error）：
     initramfs 33,722,376 B，md5 `3147ca9791a86c39c69bbd4b6972393a`；DTB md5
     `61d6d00910f572d75be3a7a494d337bf`；kernel `.config` 中四项均为 `=y`；
     `vmlinux` 含 `T wiphy_register`、`T cfg80211_scan_done`、`t brcm_pcie_probe`，
     `Module.symvers` 有 153 个 cfg80211 相关导出。p41 仅验证配置（build_dir 中
     `bcm_wan_serdes.c`/`enet.c` 仍是旧版）。

2. **WAN SerDes 自动初始化（wan-auto，port/support + port/enet）**：
   - `port/support/bcm_wan_serdes.c` 新增 `module_param(auto_init, uint, 0644)`（默认 1，
     sysfs 路径 `/sys/module/bcm_support_probe/parameters/auto_init`）、
     `wan_serdes_scratchpad_get()`、`wan_serdes_auto_init_once()` 与导出函数
     `wan_serdes_auto_init()`：仅当 scratchpad `RdpaWanType==GPON` 时调用
     `wan_serdes_config(SERDES_WAN_TYPE_GPON)`；GBE/AE/EPON/XGPON/NGPON2/XGS/AUTO 等类型打印
     skip 并返回 0；带独立锁和 `auto_done`，幂等、失败可重试；`selftest` 参数新增 `auto`
     命令（再次调用返回 already completed）。
   - lead 在 `port/enet/enet.c` `bcm_enet_init()` 中 `rdpa_init_system()` 成功之后插入
     `wan_serdes_auto_init()` 调用（失败只打印 `WAN SerDes auto init failed` 并继续，
     不调用 `rdpa_init_system_fiber()`）。`make package/kernel/bcm6858-drivers/clean` +
     `compile V=s`（`p42-driver.log`，DRIVER_RC=0），support ko 导出
     `T wan_serdes_auto_init`、enet ko 引用 `U wan_serdes_auto_init`。
   - p42 顶层构建（`p42-build.log`，BUILD_RC=0）：initramfs 33,722,376 B，md5
     `a68488fc255d0ff90f5fef7342f65c9a`；`k618p42.elf` md5
     `e7cf3d4ee14b4ea217d73183267629ca`；DTB md5 同上；rootfs 重装 kmod-bcm6858-drivers
     并重新生成 initramfs。

3. **p42 板端冒烟（零 eMMC 写入）**：日志 `board-p42.log`、`board-p42-diag.txt`、
   `board-p42-selftest.txt`。
   - 启动到 root shell，eMMC 仍枚举为 `mmcblk0`（4FTE4R 3.64 GiB + 14 分区 +
     boot0/boot1/rpmb）；MAC 仍为 base `20:78:52:c9:7d:37`，eth0 `...37`、eth1 `...38`；
     `dmesg | grep -c WARNING` = 0，无 BUG/Oops/dev_addr 警告。
   - WAN 自动初始化成功：`bcm_wan_serdes: auto init: scratchpad RdpaWanType=GPON
     WanRate=0101` → `mapped WAN_TOP phys 0x80144000 size 0x1000` → `PON TXEN GPIO59 out=1
     (bp 0x3b)` → `PLL0_LOCK=1 (0xd128=0x108)` → `RX_DSC_LOCK=0x1` → `DSC_STATE=9
     (0xd01e=0x4800)` → `GPON SerDes configured (optics type 0)` → `auto init: GPON SerDes
     ready`；`auto_init` 读回 1；`echo auto > selftest` 输出 `auto init already completed`、
     `selftest auto rc=0 type=1`。
   - `CONFIG_CFG80211` 生效（启动打印 `cfg80211: Loading compiled-in X.509 certificates`）；
     PCI 子系统初始化但当前 DTS 尚无 PCIe 节点，仅见 `PCI: CLS 0 bytes, default 64`。
   - 主机（火绒 HIPS 拦截入站）TCP 22 仍不可达，与 §8.15 结论一致，不作回归判据。

4. **下一步**：等待 pcie-6858（vendor `pcie-bcm963xx` / 主线 `pcie-brcmstb` 与 DTS 节点）与
   wifi-hnd17（Stage B、vfs_stat→kern_path、modpost 符号清理）结果后集成；网络端到端需在
   关闭 HIPS 或另一台主机复测；完整 flash/eMMC 镜像继续暂缓（零 eMMC 写入）。

### 8.17 M2 第二轮：BCM6858 PCIe 6858 控制器移植与 BCM43684 枚举（p43/p44，2026-12-22）

1. **PCIe 集成**：新增三个 target 补丁并在 clean 构建树中全部应用（BUILD_RC=0）：
   - `706-pci-brcmstb-bcm6858.patch`（490 行）：主线 `pcie-brcmstb.c` 增加
     `brcm,bcm6858-pcie`/`brcm,bcm96858-pcie` 匹配与 `bcm6858_cfg`；6858 复位用
     `MISC_PCIE_CTRL 0x4064` PERSTB（assert 清 bit2、deassert 置 bit2），core1 复位期间
     应用 `HARD_DEBUG` refclk override + MDIO block `0x1000` reg1 `|=3<<12` 的 bifp1sysclk
     WAR；inbound 使用 BAR1 `0x402c` + UBUS BAR1 remap；MISC_CTRL/UBUS_CTRL 按 vendor
     core_config 配 128B burst/写合并/RCB；配置 `brcm,clkreq-mode="safe"`。
   - `707-pci-brcmstb-binding-6858.patch`：binding compatible 枚举补 6858/96858。
   - `708-arm64-dts-bgw320-pcie.patch`：DTS 追加 `pcie0@80040000`、`pcie1@80050000`
     （`status="okay"`）与 `pcie2@80060000`（disabled），ranges `0xC0000000`/
     `0xD0000000`/`0xE0000000`、dma-ranges 1 GiB、GIC_SPI 60/61/62、msi-controller。

2. **p43 首次上板失败与 DQM 根因**（`board-p43.log`、`board-p43-pcie-panic.txt`）：
   - CFE 初始化日志明确 `pmc_init:PMC using DQM mode`（PMC 固件在运行，PMBM 直连不适用）。
   - 首版驱动走 PROCMON `0x80280000` PMBM 直连，且把 BPCM 字节偏移 `0x40/0x28` 当 word
     偏移，PMBM 读返回成功但 PCIe core 实际未上电；随后首读 `base+0x4064`
     （MISC_PCIE_CTRL）触发 `synchronous external abort`，`pc` 为
     `brcm_pcie_bridge_sw_init_set_6858+0x28`、`lr` 为 `brcm_pcie_probe+0x12c`。
   - 修正为 vendor impl1 DQM mailbox 上电：PMC 物理基址 `0x80200000`（size 0x5000）；
     REQ `0x1c00`/RPL `0x1c10`；`notEmptySts 0x1820` bit1；`gpTmr2Ctl 0x10b4 =
     0xE0001388|5000`；命令码 ReadBpcmReg=11、WriteBpcmReg=13、PowerZoneOnOff=23；
     zone 0 state 在 word2 byte3（`1<<24`）；devAddr PMB 编码 PCIE0=`0x112`、
     PCIE1=`0x113`、PCIE_UBUS=`0x115`；BPCM word offset：zones[0]=16、sr_control=10。
     流程 `PowerZoneOnOff(on)` → mdelay(10) → `WriteBPCM(sr_control,0)` → 回读 zone0；
     PMBM 仅在 DQM 超时回退，且偏移已修正。

3. **p44 构建与上板验证（成功，零 eMMC 写入）**：
   - 构建日志 `p44-build.log`（BUILD_RC=0）：initramfs 33,722,376 B，md5
     `a0b2b8483facaad55cd9c8dd90039980`；`k618p44.elf` md5
     `014d1c40f5460c8efb46018a045ff469`；DTB md5 `ecd5d6247433eab6b9889db44f2481f9`
     （7669 B，pcie0/1/2 节点齐全）。
   - 板端日志 `board-p44.log`、`board-p44-diag.txt`、`board-p44-diag2.txt`：
     - core0：`PCIe core 0 (dev 0x112) powered via PMC DQM, zone0=0x2c001004 (pwr_on=1)`；
       `link up, 5.0 GT/s PCIe x1 (!SSC)`；枚举 root port `0000:00:00.0 [14e4:6858]`
       (`0x060400`) 与 endpoint `0000:01:00.0 [14e4:aaa4] rev 0x03 class 0x028000`
       （BCM43684 WiFi，BAR0 `0xc0800000-0xc080ffff`、BAR2 `0xc0000000-0xc07fffff`、
       BAR4 `0xc0900000-0xc09fffff`）。GICv2 IRQ 60 (`brcm_76`) 计数活跃（约 149k）。
     - core1：`PCIe core 1 (dev 0x113) powered via PMC DQM, zone0=0x2c001004 (pwr_on=1)`，
       应用 bifp1sysclk WAR 后 `link down`（无端点，probe 返回 -ENODEV 并再次复位）。
     - pcie2 按 DTS disabled 未探测。dmesg 无 WARNING/BUG/Oops/abort/dev_addr 告警
       （grep 仅命中 `ignoring loglevel setting`）；eMMC 4FTE4R 3.64 GiB + 14 分区仍正常；
       eth0..eth4/bcmsw/br-lan MAC 与 p42 一致。测试后已 HA 断电。

4. **WiFi HND17 编译探针（wifi-hnd17，port/wifi）**：Stage A/C 0 error、0 modpost 未解析；
   默认 Stage BC（NBUFF/WMF/skb_xlate/fkb/emf_igs/WFD 兼容）47-53 CC、0 error、0 未解析；
   产出 `port/wifi/dhd.ko` 6,324,640 B，vermagic `6.18.69 SMP mod_unload aarch64`，
   `depends: bcm_support_probe`。VFS 已改 `kern_path`+`vfs_getattr`，新增
   `dhd17_nvram_compat.c`（内存 nvram override）、`skb_xlate_compat.c`、`fkb_compat.c`、
   `emf_igs_compat.c`（inert stub，WMF 组播暂不生效）、`wfd41_compat.c`。WFD=1 剩 5 个
   `wfd_*` 符号、Runner=1 剩 27 个 `rdpa_@`/`bdmf_` 符号、BLOG=1 仍有 24 errors（深水区）；
   REPORT 见 `port/wifi/REPORT.md`。

5. **下一步（M3）**：将 `dhd.ko` 打包进镜像/rootfs，准备 BCM43684 固件与 nvram 配置
   （仓库中未找到 `/etc/wlan/dhd/43684b0/rtecdc.bin`、`nvram.txt`；`/home/enthlinn/bgw-cfe/
   work/m1-netboot/` 有早期厂商 WiFi netboot 日志与 vendor ko 可参考），加载 `bcm_support_probe`
  后 modprobe dhd 验证 probe/DMA/中断；如 DHD DMA 异常需补 UBUS token credits（vendor
   `pmc_pcie_ubus_init`：MST_PORT_NODE_PCIE0/PCIE1 的 quad 32..35 置 1）与 PHY rescal；验证
   MSI/INTx 复用 SPI60 的中断行为。pcie1 无端点，后续可考虑在 DTS 中禁用或保留探测。

6. **M3 完成：p55 上板 dhd 成功加载（2026-12-22 15:03，零 eMMC 写入）**：
   - **结果**：p55（`k618p55.elf` 42,115,080 B md5 `2dc6ed92147350391bdb7c22d1091c9f`，DTB 7669 B md5
     `ecd5d6247433eab6b9889db44f2481f9`，initramfs 42,110,984 B md5 `7a235cc201c2bd74ab7463e9b2abfd68`）
     TFTP 内存启动；`insmod /lib/modules/6.18.69/dhd.ko iface_name=wl dhd_mac_base=20:78:52:c9:7d:37`
     返回 0（`/tmp/dhd_rc=0`）；日志 `GET_REVINFO device 0x4429 vendor 0x14e4 chipnum 0xaaa4 corerev 129`、
     `Register interface [wl0] MAC: 20:78:52:c9:7d:39`、`dhd_module_init out`；`wl0` netdev 出现（DOWN），
     eth0/br-lan 正常（eth0 1000M，eth1 XFI 5G）。`wl` 用户态工具未进 initramfs。
   - **关键修复（4 处）**：
     a. `709-pci-brcmstb-6858-msi-intr-unmask.patch`：BCM6858 PCIe 核心 `CPU_INTR1` MSI mask（BIT9；legacy BIT5）
        清 `0x940c`，修复 MSI 不触发；
     b. `port/support/bcm_gbpm.c`：`GBPM_MEM_PERCENT` 5→10（`gbpmdiag` total=32768 avail=16384），消除
        `dhd_databuf_alloc failed`；
     c. `port/wifi/Kbuild`：默认 `DHD_HWA=1`（`-DBCMHWA`）、`DHD_DHDHDR=1`（`-DBCM_DHDHDR`）、`DHD17_IPC_DIAG=1`，
        与 4.1.45 成功组合一致；保留 `DHD_IOCTL_TIMEOUT_MS ?= 30000`；
     d. **最终根因**：删除 `Kbuild` 中 `-DCONFIG_BCM_GLB_COHERENCY=1`（曾使 `OSL_CACHE_COHERENT=1`、
        aarch64 `osl_cache_flush/inv` 编译为空，而 DHD ring 用 cached kmalloc），恢复 `dma_sync_single_for_device/cpu`
        真实 cache flush（`shared/linux_osl.c` 加 6.18 `arch_setup_dma_ops` 条件编译保护）；同时
        `dhd_sys/dhd_linux.c:dhd_bus_start()` 在 `dhd_prot_init()` 后、`DHD_LOCK` 前加 `msleep(2000)`，等 dongle
        完成 `wlc_attach`/注册 IDMA+HWA 软件门铃，避免首笔 ioctl 门铃丢失。
   - **构建/复现**：`cd port/wifi && MAKEFLAGS=-j24 ./probe.sh -s BC --fresh -n cache-stageBC`（55 CC / 0 error /
     0 modpost 未解析，`dhd.ko` 6,355,592 B md5 `104f8b9ceebda5be61e3fcf42ff7117b`）→ 复制到
     `immortalwrt/files/lib/modules/6.18.69/dhd.ko` → `FAKEROOTDONTTRYCHOWN=1 make -j24 V=s` →
     `port/owrt-test/mkelf.py` → `/mnt/c/tftproot` → `boot_mem.py`。详见 `port/wifi/REPORT.md` §0.1.5。
   - **下一步（M4 候选）**：打包含 `wl` 工具/`hostapd`/`wpa_supplicant` 的 initramfs，验证 `wl0 up`、扫描/关联、
     HWA/iDMA 数据面与吞吐；补全 nvram（`kernel_nvram.setting`）与 MAC 配置；用 ready 标志替代固定 `msleep(2000)`；
     评估 WFD/Runner/BLOG 与 DTS 禁用空 pcie1。

7. **M4 完成：三 radio + WiFi 用户态/AP/手机实测（p56–p65，2026-12-22 20:38）**：
   - **三 radio 链路（p56）**：删除 `706` 补丁对 core1 无条件施加的 `bifp1sysclk` WAR（本板 BCM68580X_B1，vendor 仅在 68360 A0/6858 B0 才启用）；`708` 使能 pcie2。三个 controller 均 5GT/s link up，`0000/0001/0002:01:00.0` 全部枚举 14e4:aaa4，`dhd` 自动注册 wl0/1/2（MAC `...39/...3d/...41`，MSI 96/97/98），`dhd_rc=0`。
   - **per-radio 校准与 MAC**：出厂校准按物理 domain 分开（wl0=低 5G ch36、wl1=高 5G ch149、wl2=2.4G ch6）；`dhd17_port_boardmac.c` 按 unit 选择 `/etc/wlan/dhd/43684b0/nvram-unit{0,1,2}.txt`；生产 `dhd.ko` md5 `b9388e550bf2d1c15ad9e0f063ab8466`（6,357,776 B）。
   - **用户态离线集**：6.18 未开 CONFIG_COMPAT，vendor 32 位 wl/hostapd 不可用。`port/owrt-test/wifi-userland/` 交付静态 `wltool`/`wpa_cli`、原生 64 位 hostapd 2.10-devel/wpa_supplicant、libnl-tiny/libubox/libubus 与 `start-wifi.sh` wrapper，`verify.sh` `PASS=243 FAIL=0 WARN=0`；已集成 `immortalwrt/files/`。
   - **数据面修复（p63）**：`710-net-fix-sk-filter-trim-cap-reason.patch` 在 `sk_filter_trim_cap()` 开头置 `*reason = SKB_NOT_DROPPED_YET`，修复 6.18 raw socket/ICMP 100% 丢包（根因 drop_reason 未初始化）。
   - **wl ioctl 恢复（p64）**：6.18 只派发 `ndo_siocdevprivate`，`dhd_linux.c` 增加 `dhd_siocdevprivate`/`dhd_monitor_siocdevprivate`（转 `ifr->ifr_data`），三处 netdev_ops 切换；`wl -i wl0 status` 恢复（MAGIC 0x14e46c77 OK、PHYTYPE 11）。
   - **生产三 AP 与手机实测（p64）**：wl0 ch36/5180、wl1 ch149/5745、wl2 ch6/2437 全部 `AP-ENABLED`/`state=ENABLED` 并加入 br-lan；Redmi-Note-12-Turbo 连 `bgwtest`（WPA2-PSK `bgwtest1234`）到 wl1（5745 MHz、11ax 20MHz 2SS 286Mbps、RSSI -28），DHCP 192.168.1.245，BR-LAN ARP REACHABLE，ping 192.168.1.1 4/4 0% loss（~32 ms）。
   - **STA/wpa_cli 收尾（p65）**：`start-wifi.sh` 的 wpa_supplicant 加 `-B`（修 pidfile 缺失导致 STA_RC=1）；`wpa_cli_min.c` 去尾部换行并将首词大写（wpa_supplicant ctrl iface 大小写敏感），p65 `STA_RC=0`、`wpa_cli status` 返回 `COMPLETED`。证据：`port/owrt-test/logs/board-p64-ap.txt`、`board-p65-ap.txt`、`p64-phone*.txt`。
   - **产物**：p64 `k618p64.elf` 43,425,800 B sha256 `25311c29...`；p65 `k618p65.elf` 43,425,800 B sha256 `ab7bdef3...`；DTB 7,665 B sha256 `621fdcc9...`；均在 `/mnt/c/tftproot`。完整清单 `port/owrt-test/logs/p64-p65-artifacts.sha256`。
   - **M4 已知限制**：仅验证 2.4G/5G（无 6G）；hostapd 为 2.10-devel 精简配置，未验证 802.11k/v/r、WPA3、多 BSSID；`wl` 个别查询（BSSID/ANTDIV/SCAN_VER）仍不支持；wpa_cli 为最小非交互客户端；性能/吞吐未测；`msleep(2000)` 仍为固定延迟；WFD/Runner/BLOG 未启用。
   - **有线 XRDP M1（离线；受控上板结果见第 8 条）**：`wired-poc-plan` 生成 `port/xrdp/xrdp_poc_probe.ko`（5,720,000 B sha256 `57a9efa0...`），GPL 闭包 108 .c（24 RDD + 84 rdp_subsystem）+ 110 头 + 10 桩 + 只读 probe；55 个未定义符号全部由内核（32）/`bcm_support_probe`（13）/`bdmf_probe`（10）提供，无闭源 rdpa 符号；`BUILD_EXIT=0`。probe 只读 BPCM/频率/保留内存/XRDP 映射，RNR 回读受上电门控；当前 `bcm_support_probe.ko` 无 `bcm_pmc_xrdp_init` 导出，auto 跳过 RNR 回读。文档 `port/xrdp/POC-PLAN.md`、`M1-INTEGRATION.md`；受控 6.18 上板与 M2 数据面初始化留待后续。
   - **M5 候选**：WiFi 吞吐/稳定性/多客户端与 WPA3/6G 支持；用 ready 标志替代 `msleep(2000)`；评估 WFD/Runner/BLOG；有线 XRDP M1 受控上板（专用镜像、默认不加载 rdpa_core_probe/bcm_enet/dhd）与 M2 `data_path_init()` 验证。

8. **M5（一）：XRDP M1 受控上板通过（p66xrdp2，2026-12-22 21:06，零 eMMC 写入）**：
   - **镜像与隔离**：`k618p66xrdp2.elf`（43,425,800 B sha256 `0ffe81cd...`）由 `port/owrt-test/repack_p66xrdp.py` 基于 p65 ELF 重打包，仅将 cpio 内 `dhd.ko` 换为 `xrdp_poc_probe.ko` 并把 `etc/modules.d/40-bcm6858-drivers` 缩为 `bcm_support_probe`+`bdmf_probe`；DTB 同 p65（sha256 `621fdcc9...`）。TFTP 内存启动至 root shell，`uname -r=6.18.69`，自动模块仅 support+bdmf（无 dhd/bcm_enet/rdpa）。
   - **探针结果**：`insmod xrdp_poc_probe.ko` rc=0，dmesg：`RDPPLL dev=0x3 ch01_cfg=0x80018002 decndiv=0x28 decpdiv=0x02010001`；`rdp_freq=1000 MHz`；`XRDP(0x10c) BPCM capabilities=0x00000b03 zones=3 sr_control=0xffffffff`；`zone0/1/2 ctrl=0x2c001000 pwr_on=1 pwr_off=0`；保留内存 `fpm_pool` 128MB/`rnr_tbls` 8MB/`cfe_rdp` 48MB 均 ret=0；`XRDP idx=5 phys=0x82000000 size=0xe51000 virt=0xffff800084000000`；`bcm_pmc_xrdp_init` 未导出故按门控跳过 RNR 回读。`rmmod` rc=0，无 Oops/BUG/WARNING/Call trace，`/proc/interrupts` 仅 timer/serial/IPIs、Err=0；板已 HAP off。证据：`port/owrt-test/logs/board-p66xrdp2{,-m1,-m1-rmmod}.txt`、`board-p66xrdp2.log`；详见 `port/xrdp/M1-INTEGRATION.md` §10。
   - **关键重打包教训**：6.18 ELF payload 中 initramfs cpio 之后的 `.init.data` 还包含 `__initramfs_size`（payload offset 42,147,168）及后续 `.data..percpu`/`.data` 约 98KB 非零初始化数据；任何重打包必须仅替换 cpio 区、更新 `__initramfs_size`（新 cpio + 512 对齐），并保留该字段之后全部 kernel 字节，否则内核在 earlycon 前静默挂死（见 §8 根因）。
   - **M5 下一步**：(a) 有线 XRDP M2：在受控镜像上实现最小数据面初始化，先做写集审计与幂等性/回滚方案；(b) WiFi 吞吐/稳定性/多客户端、WPA3/6G 与 `msleep(2000)` ready 化；(c) RNR 回读需在 `bcm_support_probe` 导出 `bcm_pmc_xrdp_init` 后补测。

9. **M6（一）：WiFi 吞吐与稳定性实测（p65 生产三 AP，2026-12-22 21:56）**：
   - **测量方法**：宿主到板的有线 HTTP/ICMP 链路被 Windows 防火墙阻断，改用板端静态 HTTP 服务器 `port/owrt-test/p65perf-srv`（每连接 fork、64KB 零缓冲、512MiB 响应、运行于 `/tmp` 内存），手机 Redmi Note 12 Turbo（adb root）锁定 BSSID 后用 `/system/bin/curl` 测试；上传走 9090 sink。板端 CPU 基线约 823 Mbps，结果主要受 PHY 限制。
   - **wl1（5G ch149，5745 MHz，BSSID `20:78:52:c9:7d:3d`，11ax 286 Mbps，RSSI -24~-26）**：单流下载 176.10 Mbps（22,012,572 B/s）；4 并发合计 203.23 Mbps；上传 220.37 Mbps；60s ping 60/60 0% loss（avg 6.500 ms）+ 并发 512 MiB 下载 24.26s（177.05 Mbps），无断连。
   - **wl2（2.4G ch6，2437 MHz，BSSID `20:78:52:c9:7d:41`，11ax 286 Mbps，RSSI -13~-15）**：单流下载 108.82 Mbps（13,602,667 B/s）；4 并发 108.47 Mbps；上传 183.35 Mbps。
   - **状态**：MSI 96/97/98 最终 12796/92910/60780；dmesg oops/panic/dhd fail/timeout=0；3 个 hostapd 存活；Thermal 0。wl0（ch36）本轮未单独吞吐测（p63/p64 已确认 AP-ENABLED 与 MSI/数据面）。完成后已 `hap.py off`。证据 `port/owrt-test/logs/p65-perf-*.txt`；详见 `port/wifi/REPORT.md` §0.1.7。
   - **M6 WiFi 候选**：hostapd 模板带宽/HT/VHT/HE 调优、多客户端与 WPA3/6G、`msleep(2000)` ready 化、WFD/Runner/BLOG。

10. **M6（二）：XRDP M2 `data_path_init()` 受控上板通过（p67xrdp2，2026-12-22 22:13，零 eMMC 写入）**：
   - **镜像**：`port/owrt-test/k618p67xrdp2.elf`（43,425,800 B sha256 `35c682e7cc84a3d8fe1c679208dfdf1aa2564d67036067785566cb522174ada0`；DTB 7,665 B sha256 `621fdcc9...`）由 M1 p66xrdp2 重打包，仅把 cpio 内 `xrdp_poc_probe.ko` 换为 `xrdp_m2_probe.ko`（5,757,672 B sha256 `c7b994ed8aa04eb441c2af31204b06860f0c9fb930702a90512398a41376dba4`），modules.d 自动加载仅 `bcm_support_probe`+`bdmf_probe`（无 dhd/bcm_enet/rdpa）。
   - **Boot1**：stage0 只读预检 rc=0（PLL 1000 MHz、BPCM 3 zones、128 MB fpm/8 MB rnr、XRDP idx5/WANBBH idx4、27 块 remap 计划）；stage1 软 remap rc=0；stage2 `enable_writes=1` rc=0（6 PMB 已上电跳过、SR clear/release 全部 ret=0、UBUS RQ0..3 token20 credits=1、RNR[00]/[02] post-reset `global_ctrl=0x01fd5e00`），随后 TFTP 重启。
   - **Boot2**：stage3 `enable_writes=1` rc=0；`data_path_init()` 返回 0，12 个 init chain（fpm/qm/runner/bbh_rx/tx/sbpm/cnpl/dma_sdma/dispatcher_reorder/natc/rdp_hash/rdp_block_enable）全部 rc=0；两笔 token 写 rc=0；RNR[00]/[02] post-datapath `global_ctrl=0x01ffe701 gen_cfg=0`。所有日志无 Oops/BUG/WARNING/Call trace/panic；Boot2 启动期有一条 `bcm_pmc: reset toggle dev 0x10e failed: -110`（加载 probe 前，原因未定位，不影响 stage3）。
   - **结论与边界**：GPL XRDP 数据面初始化在 6.18.69 + 现有 support/bdmf 上完整跑通；仍无 CPU ring/IRQ/RXQ/EMAC/netdev，不代表网络可用。stage2/3 不可回滚，已断电。证据 `port/owrt-test/logs/p67xrdp2-*.txt`、`board-p67xrdp2*.log`；详见 `port/xrdp/M2-AUDIT.md` §10。
   - **下一步（M7 候选）**：XRDP CPU ring/IRQ/RXQ 与 EMAC/UNIMAC 接入、最小收发路径（单口有线）；WAN BPCM/BBH_PON 与 PON/SFP；WiFi 调优；失败路径 NULL 检查与 ready 化。
+
11. **M7：XRDP 最小有线收发打通（p140/p141，2026-12-26 15:42/15:59，零 eMMC 写入）**：
    - **探针栈**：`port/xrdp/xrdp_m3_probe.ko`（6,422,800 B sha256 `6043cb92a2bbbab20e9051be8dfa23c9afb09427472f02154f884fd788688395`；`main.c` 9,148 行 sha256 `8c2374632ad8f3dc2e670a46c1395fc5346b8f0def47db9b24176c117e35059e`，GPL，无闭源 rdpa 符号）加载在 `bcm_support_probe`+`bdmf_probe`+`bcm_lport_phys` 上；`stage=3` 完成 remap/`data_path_init()`/LPORT 后创建 CPU data ring0(64)+ring3/4(256)+feed16(16384)+recycle17/18，映射 TC0→RXQ3/TC1→RXQ4；安装 ARP vport TCAM 规则与 UNKNOWN_SA trap 路径（实验参数 `tcam_trap=2`、`tcam_post_lport=1`、`context_cfg=1`；**M8 复核更正（X1）**：p140/p141 RX 可用性是 vport `sa_lookup_miss=ACTION_TRAP` 的 UNKNOWN_SA(reason=16) trap 兜底，TCAM 命中未被证实（日志无 `trap_reason=2`，此三参数属已安装但未见效果的实验参数），SA 学习未实现（ARL valid=0/1024）；见 `docs/plans/M8-doc-corrections.md`），并支持 ARP/ICMP auto-reply 与 `tx_test`（q161/q257/FPM，`tx_delay_ms` 须等 host link-up）。
    - **关键修复（R01，t13/q268 冻结根因）**：`xrdp_power_reset()` 的 SR clear/release 会清零 UBUS master RQ0..RQ3（0x83480000/0x83488000/0x83490000/0x83498000）DECODE_CFG 窗口 0x610..0x62f（WIN0 0..1GB coherent、WIN1 FPM），RNR core1 t13 读取 q268 PD 的 DMA RD 在 0xE5C 阻塞，PDFIFO 0x1480 两槽填满后不再消费（DQM pushed 增、popped 冻结、copy_pd[2]/[3] valid=1）；此前 `bcm_ubus_config()` 仅在 `bcm_support_probe` 加载时执行。修复：`run_stage3` 在 `xrdp_power_reset(false)` 后、`remap_ru_blocks_m2`/`data_path_init` 前重调 `bcm_ubus_config()`（新增 `skip_ubus_reconfig=1` 仅作 A/B）。
    - **p140 验收**：`k618p140.elf` sha256 `e7ff4c9101fbfb59fd3f7bf6bdac484f9e69b9b3f8fef0ceb15eb2ca98be16d2` + dtb `621fdcc9...` + p140 ko TFTP 内存启动；日志 `pre-ubus-reconfig RQ0..3 stock_match=0` → `bcm_ubus_config()` → `post-ubus-reconfig stock_match=1`；early trace 128 槽 wrap 全有效，呈 32 个连续 `FW(ev3 acc=0x2)→t13 D94→DMA RD(ev3 pc=0x1000 acc=0x400)→t13 E68` 周期；q268 排空（DQM 全局 pushed=popped 12→21→347→457、queued=0，PDFIFO 0x909→0x101 WR==RD，QM valid=0，copy_pd valid=0，q267=0 未用）；RX 64 包/23 IRQ 全经 ring3（reason=16 UNKNOWN_SA，vport2/LAN1；etype 0x0806×8/0x0800×11/0x86dd×13），auto-reply 4 条（2 ARP+2 ICMP）；TX `bbh_tx[1] ddrpd=ddrpkt=12`、`tx_test done sent=8/8 total_tx=12 errors=0`；host pktmon 见 board ARP Reply×2、ICMP echo reply×2、8/8 board ARP Request 及 host Reply。
    - **p141 A/B 因果闭合（`skip_ubus_reconfig=1`）**：同镜像冷启，`stage3-entry stock_match=1`→`post-power-reset stock_match=0`→全程不复位，行为退回旧 hang：仅 bring-up 2 条 IPv6 trap，host 22 ARP+3 ICMP 无 RX/auto-reply，q268 PDFIFO=0x8 满、DQM pushed 205/popped 8/queued 197、copy_pd valid=1，early trace（`wakeup_log=0` 抑制 scheduler ev3，故无 DMA RD 事件不可单独作证，主证为 q268/PDFIFO/DQM/copy_pd 冻结）仅 4×D94+2×E68。证明恢复 RQ 窗口是必要且充分的因果修复。
    - **产物/文档**：`port/xrdp/M3-DESIGN.md` §28–§29（含 §29.6 p141 A/B）814 行 sha256 `aec7b96427be349b807d911eb53daa35fed756c880edf93500d514996f756949`；`analysis/m7-final-status.md` sha256 `c921da6cfbd95427fed9600a88890c017ffba3c6118fb8c181fe64691f230183`；`analysis/quad-dma-stall.md` sha256 `38ecc6c0...`；`analysis/p140-accounting.md` sha256 `2e46a235...`；`logs/p140-summary.txt` sha256 `a5de4a283b2af08a408dc5a790d3b36eb1ac713dc8d305c695468d9959bbf3a5`、`logs/p141-summary.txt` sha256 `e9c130504c6bdc97e0fea7dc5f794cefff87b074ea18087e3cff0a8e7df1cd0b`；板日志 `port/owrt-test/logs/p140-*.txt`、`p141-*.txt`。
    - **M7 已知限制 / 下一步（M8 候选）**：p140 下所有 RX 帧仍为 reason=16 trap（经 ring3），当时 SA 学习未实现（ARL valid=0/1024），学习后稳态广播/未知 DA→L2 flood→q268→ring0 的真实转发未在本轮验收；production `bcm_enet`/netdev/EMAC 接入、WAN/PON、PHY link_cfg 与多口流量、q268→ring0 数据面压测、FPM `do_not_recycle=0` 硬件回收验证仍未做；性能与 WiFi 共存留待后续里程碑。

12. **M8 规划与执行入口（2026-12-26）**：
    - 计划与硬约束：`docs/plans/M8-PLAN.md`；四份专项调研：`docs/plans/M8-xrdp-data-plane.md`、`M8-netdev-phy.md`、`M8-wan-wifi.md`、`M8-harness.md`；M7 口径更正：`docs/plans/M8-doc-corrections.md`。
    - 正确口径提示：p140 RX 走的是 vport `sa_lookup_miss=ACTION_TRAP` 的 UNKNOWN_SA trap 兜底（reason=16），TCAM 命中（trap_reason=2）从未在日志中出现；本项及以上第 11 条中「依赖 TCAM」的表述以 `M8-doc-corrections.md` 为准。feed ring 实际填充失败（1/1395），SA 学习未实现（ARL valid=0/1024）。
    - M8 结论与板测结果分别归档于 `docs/plans/M8-b1-results.md` 与 `port/xrdp/analysis/m8-*.md`。

13. **M8 执行进展（2026-12-26 17:40–22:35，暂停于 token 额度；板子已 HA off）**：详见 `docs/plans/M8-WRAPUP.md`。
    - 已完成代码/产物：p152（feed 修复+诊断+PHY/link_cfg+护栏）、p154（+dhd+gbpmdiag）、p155（ARL 静态+学习）、p171（netdev ND1：m3lanN + NAPI/kthread + PHY 护栏）、p179（多 ARL/组播/删除）、p180（WiFi+ssh+dhd+xrdp 全功能，slack 2.92 MB）。板测 p142–p178 完成，关键结果：p153 link_cfg 1000/full/pause rc=0（EGPHY addr2，0x2→port1）；p162/p163 ARL 静态/学习成功（reason 16→17）；p174/p175 netdev 收发通过（rx_pkts=305，host/board ping 通，fw4 需 `nft accept`）；p176/p177 TX port2/3 内部 8/8；p178 m3lan1–3 + br-lan 最小桥接通过；p156–p160 dhd+xrdp GBPM 32768 可共存（dhd 占 3072，feed 2048/4096/16384 均可，启动顺序无关）；p157a 证实 `lport_ports=0 diag=1` phy_scan 旧版崩溃（p171 已加护栏，待补测触发）。
    - 待做（优先级）：p181 护栏补测；p179 DP3b 板测（DA 命中/组播/hairpin）；E4 并发压测（p180）；ND1 补测（rx_mode=0+nft、多口 NAPI、LAN2/3 线上）；DP4 FPM 回收；PHY 正式化；WF2 dhd ready 化+boot 自启。
    - 开源调研（crysister/bcm685xx，5 仓 GPL-2.0-or-later，TEWA-1108V/BCM6856 专用）：不能直接用于 6858（XRDP/BBH/PHY/DTS 全不同、无 6858 PON MAC/无 WiFi）；其路线绕开 stock RDP 栈（自写 Runner Core0 host-bridge 微码 + 64 项 BBH host ring + 独立 NATC `ndo_setup_tc`）。可借：`bcm6856_mdio5.c` 对照查我们 link=0 根因、SBPM 时序、offload 接线、`rnr-asm.py` 反汇编我们 stock fw（已验证 ISA 兼容）、host-bridge 重定（8–15 人日）。详见 `docs/plans/M8-crysister-xrdp.md`、`M8-crysister-ecosystem.md`；参考源码已存 `vendor/ref/crysister-bcm685xx/`。
    - **路线转向（2026-12-26 22:49 用户决定）**：下周起转向 crysister 全套开源方向（open XRDP + rnr-offload + 6.18）。5 仓完整历史已同步到 `vendor/crysister/`（552 MB，含 `README.md` 清单与 `sync.sh`）；首周计划与 6856→6858 差异见 `docs/plans/M9-crysister-pivot.md`。
