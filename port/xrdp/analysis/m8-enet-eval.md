# M8-EN1 评估：路线 B `bcm_enet_probe`（6.18 immortalwrt 构建）

- 日期：2026-12-30
- 性质：只读静态调研（未上板、未改源码/构建）
- 任务来源：`docs/plans/M8-PLAN.md:107`（M8-EN1，可选；只评估不替换主线）、`docs/plans/M8-netdev-phy.md:85-106`（路线 B 描述）、`:144-150`（T6 写域与判据）、`:140-147`（未决问题 6/9/10）
- 构建树：`/home/enthlinn/BGW320/immortalwrt`（M8 enet 线；`work/m9-build/owrt-crysister` 是 M9 xrdp/crysister 主线，两者独立）

## 0. 结论先行

1. **链接期已无未决符号**：按模块依赖序（support → bdmf → lport_phys → rdpa_gpl → rdpa_core → enet → sdhci）加载，7 个模块 **unresolved 全部为 0**；`bcm_enet_probe.ko` 的 200 个未定义符号分别由内核（78）、`bcm_lport_phys`（69）、`rdpa_gpl_probe`（20）、`bcm_support_probe`（17）、`bdmf_probe`（15）、`rdpa_core_probe`（1，只有 `rdpa_core_ready`）提供，无重复提供者。
2. **旧的“需 4.1 二进制 rdpa.ko、无法加载”结论已过时**：`port/rdpa-core` 已按 GPL 源在 6.18 编出完整 `rdpa_core_probe.ko`（15,560,688 B，含 `rdpa_module_init`/`rdpa_core_ready`），且 `board-p65.log` 证明整套 enet 栈在 6.18 真机跑通到 **bcmsw + eth0..eth4 注册、GPON SerDes、EXT3/BCM54991L 固件加载与 `EXT3-CMD PASS`、port4 2.5G 路径、甚至 WiFi（dhd）**。
3. **历史“首次失败点”是 p50 的 `synchronous external abort`，栈 `ag_drv_qm_fpm_ctrl_get` ← `drv_qm_init` ← `data_path_init` ← `rdpa_init_system` ← `init_module [bcm_enet_probe]`**；p50 缺 `bcm_rdp_dummy` DMA 设备，p51 起 `bcm_rdp_dummy: DMA device ready` 出现后该故障消失（证据 §3）。当前（Dec 22 19:31 构建 = p65 测试版本）**加载与 init 均无失败点**。
4. **是否值得作为 2.5G/多口后备**：
   - **作为 M8/M9 多口主线替代：不推荐。** 与 M9 `bcm6858_xrdp` 主线争用同一套 BBH/XRDP/QM/CPU ring/XRDP core；且 `rdpa_core_probe` 15.5 MB `MODULE_LICENSE("Proprietary")` 与 M9 crysister（全开源、零专有 blob）方向正面冲突；两套栈不能同内核共存（互斥改 `bcmbca` 配置）。
   - **作为 LAN1(5G)/2.5G 后备与参考实现：值得保留**，它目前是**唯一在真机证明过 BCM54991L/EXT3 固件加载 + 2.5G 可用**的代码（`board-p65.log:1002-1279`；`port/enet/enet.c:97-122` 注释含 ping 0%/0 flap 实测）；M9 主线要打通 port4 时，EXT3/serdes/XFI 10G/关 EEE 的结论可直接搬（见 `docs/plans/M8-lan1-5g-recon.md`）。
   - 建议：保留 `immortalwrt` 构建目录与 p65 镜像作 2.5G 应急后备；主线继续 M9 xrdp；若 2.5G 被要求“本周必须出网口”，直接烧 p65 镜像当临时交付，再逐步把其 EXT3 经验移植进 xrdp。

## 1. 6.18 immortalwrt 构建现状（证据）

- 包定义：`immortalwrt/package/kernel/bcm6858-drivers/Makefile`
  - `BCM_MODULE_DIRS := support drivers bdmf rdpa_gpl rdpa-core enet emmc`（Makefile:19-27）
  - `AUTOLOAD` 顺序：`bcm_support_probe bdmf_probe bcm_lport_phys rdpa_gpl_probe rdpa_core_probe bcm_enet_probe sdhci_bcm63xx`（Makefile:29-33）
  - `KBUILD_EXTRA_SYMBOLS` 依赖链：support → bdmf → lport_phys → rdpa_gpl → rdpa-core → enet → emmc（Makefile:53-64）
- 配置：`immortalwrt/.config:2536 CONFIG_PACKAGE_kmod-bcm6858-drivers=y`
- 镜像 manifest：`immortalwrt/bin/targets/bcm6858/generic/immortalwrt-bcm6858-generic-nokia_bgw320-505.manifest` 含 `kmod-bcm6858-drivers - 6.18.69-r1`、`kmod-macvlan` 等（:15）；rootfs 内核模块目录仅 7 个 bcm/sdhci ko（`staging_dir/target-aarch64_cortex-a53_musl/root-bcm6858/lib/modules/6.18.69/`）：
  - `bcm_enet_probe.ko` 922,504 B（2026-12-22 19:31）
  - `bcm_lport_phys.ko` 2,970,512 B；`bcm_support_probe.ko` 1,101,440 B；`bdmf_probe.ko` 1,692,960 B；`rdpa_core_probe.ko` 15,560,688 B；`rdpa_gpl_probe.ko` 1,350,800 B；`sdhci-bcm63xx.ko` 62,288 B
- 镜像生成时间 2026-12-22 20:23；`port/owrt-test/logs/board-p65.log` 时间 20:29 → **p65 测的就是该最新构建**。
- 缺失驱动检查：
  - WiFi `dhd.ko` 不在该 kmod 包，而在 `immortalwrt/files/lib/modules/6.18.69/dhd.ko`（随 files/ 进镜像；p65 日志里 wl0/wl1/wl2 已起，`docs/plans/M8-WRAPUP.md:30`），**不缺**。
  - EXT3 固件无需外部文件：以 `port/drivers/phys/bcm54991_b0_firmware.h` 编进 `bcm_lport_phys.ko`（`phy_drv_ext3.c:78-79`、`port/drivers/Makefile`），rootfs 无单独 blob，**不缺**。
  - `sdhci-bcm63xx.ko` 在包内；`bcm_rdp_dummy` 在 `bcm_support_probe.ko` 内（`port/support/bcm_rdp_dummy.c`）。
  - **确实缺的是 enet 主线之外的东西**：无（就 p65 的 eMMC+WiFi+以太网组合而言）。真正缺的是 6.19+ 兼容性（下条）。

## 2. 链接期核对（nm 方法 + 结果）

方法：`immortalwrt/staging_dir/toolchain-aarch64_cortex-a53_gcc-15.3.0_musl/bin/aarch64-openwrt-linux-nm -g` 读 7 个 ko 的 `U`/`T`/`D` 导出；用 `immortalwrt/build_dir/target-aarch64_cortex-a53_musl/linux-bcm6858_generic/linux-6.18.69/Module.symvers`（7,830 个符号）与各模块 `__ksymtab*` 按依赖序求差。

| 模块 | `U`（未定义）数 | 导出数 | 依赖序求差后 unresolved |
|---|---:|---:|---:|
| `bcm_support_probe` | 53 | 76 | **0** |
| `bdmf_probe` | 66 | 145 | **0** |
| `bcm_lport_phys` | 50 | 94 | **0** |
| `rdpa_gpl_probe` | 22 | 192 | **0** |
| `rdpa_core_probe` | 226 | 26 | **0** |
| `bcm_enet_probe` | 200 | 6 | **0** |
| `sdhci-bcm63xx` | 18 | 0 | **0** |

`modinfo -F depends`：`bcm_enet_probe`=`rdpa_gpl_probe,bcm_support_probe,bcm_lport_phys,bdmf_probe,rdpa_core_probe`；`rdpa_core_probe`=`rdpa_gpl_probe,bdmf_probe,bcm_support_probe,bcm_lport_phys`；`rdpa_gpl_probe`=`bdmf_probe,bcm_support_probe`；`bdmf_probe`=`bcm_support_probe`；`bcm_lport_phys`=`bcm_support_probe`；`sdhci-bcm63xx` 无。

`bcm_enet_probe` 的 200 个 `U` 按提供者拆分：kernel 78 / `bcm_lport_phys` 69 / `rdpa_gpl_probe` 20 / `bcm_support_probe` 17 / `bdmf_probe` 15 / `rdpa_core_probe` 1（`rdpa_core_ready`）。

- `rdpa_core_probe.ko` 不是 4.1 二进制：由 `port/rdpa-core/Makefile` 编 `port/rdpa-core/rdpa/*.c` + `rdd/*.c`，`rdpa_module.c:146-150` 定义 `rdpa_core_ready()` 并导出，`:120-143 rdpa_module_init()` 注册 bdmf aggregate/plugins + `bgw_txhold_init()`（失败仅禁用 delay 特性），`:171 module_init`，`:173 MODULE_LICENSE("Proprietary")`。
- `rdpa_gpl` 的 `rdpa_*` 是对 `f_rdpa_*` 函数指针的包装（如 `port/rdpa_gpl/rdpa_gpl_cpu.c:51-67`，指针空则返回 `BDMF_ERR_STATE`），指针由 `rdpa_core` 的 `rdpa_cpu.c:1896-1920`、`rdpa_bridge.c:1033-1043` 在 init 时填充；`rdpa_init_system()` 在 `port/rdpa_gpl/bcm_rdpa_mw_sys_init.c:655`。
- 旧文档 `port/enet/UNIMAC-FEASIBILITY.md` §3.1“enet 21 个 rdpa + 17 bdmf 无提供者”已被上述结果覆盖（那是 4.1 二进制 `rdpa.ko` 不可用时代的观察）。

## 3. 首次失败点（历史）与当前状态

### 3.1 历史首次失败点 = `board-p50.log`（2026-12-22 12:56）

`port/owrt-test/logs/board-p50.log`（`grep -an 'Oops\|BUG:\|Internal error\|stack'`）：
```
Internal error: synchronous external abort: 0000000096000210
pc : ag_drv_qm_fpm_ctrl_get+0x30/0xa0 [rdpa_core_probe]
lr : drv_qm_init+0x1b8/0x400 [rdpa_core_probe]
```
调用栈（摘要）：`init_module [bcm_enet_probe]` → `rdpa_init_system [rdpa_gpl_probe]` → `bdmf_new_and_set [bdmf_probe]` → `system_post_init` → `system_data_path_init` → `data_path_init` → `rdd_wlan_mcast_init_common` → `drv_qm_init` → `ag_drv_qm_fpm_ctrl_get`。

诊断：p50 已加载 `bcm_gbpm`（:872）但日志中**没有** `bcm_rdp_dummy` 行；p51 起出现 `bcm_rdp_dummy: DMA device ready (40-bit coherent mask, coherent)`（`board-p51.log:870`），随后 enet 一路跑到注册 netdev、无 Oops（`board-p51.log:1184-1234`）。`port/support/bcm_rdp_dummy.c` + `bcm_gbpm.c:453 bcm_rdp_dummy_dev_init()` + `bcm_pmc.c:423` 对应。
→ 第一次能观察到的“失败”是 p50 QM/FPM 寄存器访问的外部 abort（DMA 设备/coherent 初始化缺失或顺序不对）；p51 已修复。`M8-netdev-phy.md:90` 写“p45–p55 一起加载曾 Oops”实际只有 p50 这一例。

### 3.2 当前终局证据 = `board-p65.log`（2026-12-22 20:29，最新构建）

- `:916` `bcm_rdp_dummy: DMA device ready` → `:917` `bcm_gbpm` 32768×2368 → `:918` `rdpa_core_probe`（Proprietary taint）→ `:922` `bcm_enet_probe` 加载 → `:923-930` RDPA_MW scratchpad WanRate/WanType=GPON → `:933` `_data_path_init Start` → `:936-943` fpm/qm/runner 初始化 rc=0 → `:947-961` CPU ring 16/17/18 与 irq 52/53/54 → `:962-967` `bcm_wan_serdes auto init ... GPON SerDes ready` → `:968` `bp_parse BGW320-505` → `:1002` `bp_parse_phy_dev: phyId=1e (EXT3)` → `:1096-1113` 54991L 固件加载 → `:1230` `enet_create_netdevice:L1640 registered netdev bcmsw`、`:1237-1280` eth0/eth4/eth3/eth2/eth1（对应 port0..4）→ `:1281` `sw_init:L733 initialized sw0` → `:1283-1292` `enetxapi_queues_init:L474` + ring3/4 → `:1275-1279` `EXT3-CMD ... PASS`；日志无 Oops/WARNING/BUG。
- 因此当前构建：**首次失败点 = 不存在**；若强行找“第一处会出问题的地方”：
  1. 6.19+ 内核：`port/enet/enet.c:995-1001`（及 `:1006` 第二组）仍为 `.ndo_do_ioctl = enet_ioctl`，6.19 移除后编译/运行断（需改 `ndo_siocdevprivate`）。6.18.69 下可编译（已编过）。
  2. 依赖加载顺序：`modinfo depends` 已自动排序；手工只 `insmod bcm_enet_probe` 会因 5 个依赖缺失失败（非缺陷）。
  3. `bcm_enet_init` 返回错误时 `exit:` 调 `bcm_enet_exit()` 后 `return rc`，不 panic；`enet.c:1764-1842` 的 `rdpa_core_ready()` 只是 `(void)` 调用，不检查返回值。
  4. `enet.c:1764-1842` 顺序：`rdpa_core_ready → rdpa_init_system → wan_serdes_auto_init → mac_drivers_set → phy_drivers_set → bp_parse → crossbar_finalize → mac_drivers_init → phy_drivers_init → bgw_lport_phy_probe → port_traverse_ports(POWER_DOWN/PORT_DETECT) → sw_init → enetxapi_queues_init → enetxapi_post_config`（`enet.c:1764+`，`port/enet` 文件清单见 `ls`）。

## 4. 与 XRDP/M9 主线的耦合（为何不能“并存”）

- 资源争用：enet 栈的 `rdpa_core_probe` + `bcm_enet_probe` 自己初始化/占用 BBH_TX/RX、QM/DQM/DS、XRDP core0/2、CPU TX ring、RDD/RX ring（`board-p65.log:933-961,1230-1292`）；M9 `bcm6858_xrdp` 同样操作 BBH/QM/DS/XRDP/ring（`bcm6858_xrdp_main.c` `stage3_qm`、`bcm6858_mp_ports`、ring0/feed 等）。两者同内核会重复初始化并把寄存器互改。
- netdev/网络面：enet 注册 `bcmsw` + `eth0..eth4`（`board-p65.log:1230-1280`），M9 注册 3 个 netdev（`lan_ports=0xe`）且 board.d 按 `eth0..eth2` 组 `br-lan`（`work/m9-build/.../base-files/etc/board.d/02_network:12-22`）——互斥。
- 内核配置：M9 是 `bcm6858_xrdp` in-tree 模块（`target/linux/bcmbca/files-6.18/drivers/net/ethernet/broadcom/bcm6856_xrdp/Makefile:12-16`），enet 是外部 kmod 7 件套；切换是整包/整镜像级（`work/m9-build/owrt-crysister` 无 bcm6858-drivers 包，`immortalwrt/package/kernel/bcm6858-drivers/Makefile` 独立）。
- WiFi：M9 线 WiFi 用 `immortalwrt/files/lib/modules/6.18.69/dhd.ko`（同一文件）；`port/wifi/REPORT.md` 提的 DHD 27 个 `rdpa_*/bdmf_*/sysb_recycle_to_feed_cb` 未解析是旧 4.1 观察，p65 已证 enet+rdpa 线下 WiFi 可起（`M8-WRAPUP.md:30`）。
- GPL/license：`rdpa_core_probe` 标 `Proprietary`（`rdpa_module.c:173`），及 15.5 MB 体量；M9 的 crysister 目标是纯开源主线（`docs/plans/M9-crysister-pivot.md`）。

## 5. 后备路线定量判断

| 维度 | 路线 B（enet） | 路线 A（M9 xrdp） |
|---|---|---|
| 编译链接 | 已通（0 unresolved） | 已通（M9 HEAD `587f1bc0` 实机） |
| 真机多口 1G | ✅ p65：eth0..eth4 注册；M8 早期 p42–p65 | ✅ LAN2/3（m9w28–w32） |
| 2.5G/LAN1(5G) EXT3 | ✅ p65 EXT3-CMD PASS + `enet.c:97-122` 实测 2.5G ping 0%、0 flap | ❌ 未做（驱动无 C45/EXT3/serdes，`bcm6858_xrdp_main.c:78-108`） |
| PON/WAN | 能起 GPON SerDes（p65:962-967）；WAN 数据面未验（M8-wan-baseline §5） | ❌ 未做 |
| 许可/方向 | `Proprietary` 15.5 MB rdpa_core；与 crysister 冲突 | 纯开源 in-tree |
| 长期维护 | 6.19 `ndo_do_ioctl`、RDPA 对象模型适配 | 已自研，活跃 |
| 与 M9 共存 | 不可（资源互斥） | 本体 |

**推荐**：主线 A 不变；B 锁定为“2.5G 后备镜像（p65）+ EXT3/serdes 参考代码”。仅当 M9 xrdp 的 port4 bring-up 在同一里程碑内两次失败且交付要求 2.5G 时，切 p65 镜像临时交付。

## 6. 未决问题（EN1 需 lead/后续回答）

1. p65 镜像中 LAN1(5G)=eth1 是否**实际完成 2.5G link-up + ping**？日志只证明 EXT3 固件加载与 `EXT3-CMD PASS` + netdev 注册；`enet.c:97-122` 注释的 2.5G 实测来自作者早前轮次（未定位到对应 board-*.log）。→ 需查 `port/owrt-test/logs/` 之前轮次或补一次只读 ethtool/`/proc/driver/lport/`。
2. enet 线 board.d/接口命名与 M9 `eth0..eth2` 冲突：若切包需同步 `02_network`。
3. `bcm_enet_probe` 的 `rdpa_core_probe` 在 6.18.69 下 Tainted Proprietary 是否可接受（镜像发布/合规口径）。
4. `ndo_do_ioctl` 改名（6.19）工作量和是否存在隐藏依赖（`/proc/driver/lport/cmd` 用 sysfs/proc 还是 ioctl）。
5. `port/wifi/REPORT.md` 与 p65 的 WiFi 结果如何对齐（是否 DHD 已通过 shim 解析全部 27 个符号）。
6. M8 未决问题 6（`rdpa_core_probe` 224 个未定义）与 10（DMA 环是否需重写）在本报告已部分回答（224 已全部有提供者；DMA 环 p65 运行正常），但长跑稳定性（XFER/回收/泄漏）未验证。
7. p65 中 `bgw-txh: skip-list[0]=eth5`（`:920`）含义（txhold skip eth5 是否影响 WAN/PON 口）。

## 7. 证据索引（关键行）

- `docs/plans/M8-PLAN.md:105-107`（M8-EN1 定义）
- `docs/plans/M8-netdev-phy.md:85-106,140-150`（路线 B 与 T6）
- `immortalwrt/package/kernel/bcm6858-drivers/Makefile:19-33,53-64`
- `immortalwrt/.config:2536`；`immortalwrt/bin/targets/bcm6858/generic/immortalwrt-bcm6858-generic-nokia_bgw320-505.manifest:15`
- `port/enet/enet.c:97-122,181-222,227-250,995-1006,1764-1842`
- `port/enet/bp_parsing.c:196-330`
- `port/rdpa-core/rdpa/rdpa_module.c:120-150,171-173`；`port/rdpa_gpl/rdpa_gpl_cpu.c:51-67`；`port/rdpa_gpl/bcm_rdpa_mw_sys_init.c:655`
- `port/owrt-test/logs/board-p50.log`（Oops 栈）；`board-p51.log:870,1184-1234`；`board-p65.log:916-968,1002,1096-1113,1230-1292`
- `port/drivers/phys/phy_drv_ext3.c:78-79,103-116,225-305,865-926,1168-1243,3400-3625`
- `docs/plans/M8-WRAPUP.md:30,66-70`；`docs/plans/M9-WRAPUP.md:246`
- `immortalwrt/staging_dir/target-aarch64_cortex-a53_musl/root-bcm6858/lib/modules/6.18.69/*.ko`（2026-12-22 19:31 构建）
