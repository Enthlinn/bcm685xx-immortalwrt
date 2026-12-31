# M8 — crysister/bcm685xx 生态调研（只读）

> 调研时间 2026-12-26，对象为 `/tmp/crysister/` 下 5 个仓库（浅克隆，HEAD 均为 2026-12-26）。
> 只读静态阅读，未构建、未上板；硬件能力均来自其 README 自述，**未实测**。对应任务树 tree-0e595e7135bff284。
> 对照基线：`docs/plans/M8-PLAN.md`、`docs/plans/M8-wan-wifi.md`、`docs/plans/M8-netdev-phy.md`、`SOURCE-PREP.md` §12。

## §0 结论

1. **本质是 TEWA-1108V 单板方案**（BCM68560_B1/BCM6856，仓库自述 2×A53、512 MiB DDR3、256 MiB SLC NAND、1×2.5G YT8821C + 3×1G EPHY、10G PON BOSA GN28L97B、1 路 Si32192 FXS、8 核 Runner GEN4/NATC/CNPL/TCAM）。仓库名与部分模块（`bcm685xx-eth`、`luci-lib-bcm685xx-ui`）以“685xx 通用”命名，但**全部定制代码、DTS、U-Boot board、迁移/工厂工具都只绑定 6856/TEWA**；唯一含 6858 的是上游 U-Boot 2026.07 自带的 `bcm96858_defconfig` 参考板（其新增部分未用）。
2. **对 BGW320（BCM96858/6858）没有可直接落地的驱动**：寄存器地址、IRQ、PHY/SerDes、DTS、UBI/CFE 引导链全部不同；`rnr-offload` 的 `ndo_setup_tc(TC_SETUP_FT)` 卸荷接线可作 M9+ 方法学参考，但需自写 6858 netdev/驱动侧，无法直接搬 `bcm6856_natc.c`。
3. **PON/OMCI 补不上我们的缺口**：`bcm6856-pon` 是 6856 WAN_TOP/BBH/GPON/NGPON/EPON 硬件驱动（`0x82db2000` 等）+ 纯 C OMCI MIB（4151 行）/ OMCI 守护进程（2369 行）/ OAM；我们板无 6858 PON MAC、SFP 未实现、WAN SerDes 未知，且 M8 明确排除 PON，**当前不可用**，仅 OMCI 用户态可作未来参考。
4. **纯源码宣告在其自有代码范围成立**：packages/target/factory/migration 中 0 个提交的二进制（`.bin/.ko/.fw/.elf/...`）；SPDX 全为 GPL-2.0-or-later、LICENSE GPLv2。但 Runner 微码仍是 `.S` 在构建期由 `rnr-asm.py` 汇编出的**运行时固件**（经 `request_firmware()` 加载或用 U-Boot 留下的 Core 0），“clean-room ISA”仅作者自述，无法核实；其 ImmortalWrt fork 继承的上游树中仍有他处二进制（与新增无关）。
5. **可复用优先级**：① nft/TC `TC_SETUP_FT → flow_block_cb(CLSACT_INGRESS → CLSFLOWER)` 集成范式（仅设计参考，M9+）；② ucode/LuCI/RPC/init.d/uci-defaults/keep.d 打包与前端组件（低风险 GPL，仅将来做 LuCI 时）；③ `bcm6856-sys` 的 hwmon/thermal/重启原因暴露思路（寄存器需重写）；④ FIT sysupgrade / 双启动 / Web Recovery / factory NVMEM 流程参考（我们 CFE+eMMC 不兼容）；⑤ U-Boot 2026.07 上游 6858 参考板（M8 不走 U-Boot）。**FXS、TEWA 的 U-Boot、migration/factory 工具代码、PON 驱动均不可用**。

## §1 仓库清单与许可

| 仓库 | 内容 | 许可（新增代码） | HEAD |
|---|---|---|---|
| `bcm685xx-packages` | 11+ 个 OpenWrt 包：rnr-offload/sys/pon/fxs/toys/luci；`README.md`、`feeds.conf.example` | GPL-2.0-or-later（211 个 SPDX；LICENSE GPLv2） | `c1ed57f` |
| `bcm685xx-immortalwrt` | ImmortalWrt fork；新增 `target/linux/bcmbca/`（20 文件）、`configs/bcm685xx.config` 等、`files/`（仅 iptv.m3u8） | 继承 ImmortalWrt（GPL-2.0）；新增 13 个 SPDX GPL-2.0-or-later | `f59e13a` |
| `bcm685xx-uboot` | U-Boot 2026.07 fork；新增 TEWA 板级、轮询 DM_ETH、Web Recovery、双启动 | 上游 GPL-2.0+；新组件 GPL-2.0-or-later | `d4c30785` |
| `bcm685xx-factory` | Rust：TEWA `factory`(64 KiB) 生成/解析/在线备份 | GPL-2.0-or-later（10 SPDX；LICENSE GPLv2） | `f0364b2` |
| `bcm685xx-migration-tools` | Rust：TEWA-1108V loader/FIT/uEnv 迁移工具（含自检/交互） | GPL-2.0-or-later（12 SPDX；LICENSE GPLv2） | `8831b18` |

`feeds.conf.example`：`src-git bcm685xx https://github.com/crysister/bcm685xx-packages.git;main`（或 `src-link`）。

## §2 软件包逐个

### 2.1 `bcm6856-rnr-offload`（重点）
- 组成：`kmod/bcm6856_natc.c`(141 KB)+`bcm6856_natc.h`(25 KB)、`runner/{rnr-asm.py(54 KB), rnr_worker.S(61 KB), rnr_natc_fastpath.S(45 KB), rnr_host_bridge.S(11 KB)}`、`files/usr/share/ucode/bcm6856/rnr.uc`(61 KB)、`bcm6856-rnr-ctl`、`bcm6856-bob-init`、`bcm6856-mihomo-tune`、init.d(oneshot, START=92)、`/etc/config/bcm6856_rnr`、`luci-app-bcm6856-rnr`(dashboard/offload/pipeline/sys 视图)。
- **是否 nft/flow/TC 硬件卸载**：是，走标准内核卸载路径。`kmod` 注册 `ndo_setup_tc`，处理 `TC_SETUP_FT`/`TC_SETUP_CLSFLOWER`（`bcm6856_xrdp_main.c:1802-1835` 分发到 `bcm6856_offload_ops->setup_tc`）；`bcm6856_natc.c:603/1184/1222/1232-1270` 以 `FLOW_BLOCK_BINDER_TYPE_CLSACT_INGRESS` 注册 `flow_block_cb` 并接 `flow_cls_offload`，与 mainline `net/netfilter/nf_flow_table_offload.c` 一致。因此 nftables flowtable 卸载（`kmod-nf-flow` + `kmod-nft-offload`，其 `configs/bcm685xx.config` 已选）与 `tc filter ... flower ingress` 均可落到 NATC。另 `rnr.uc` 支持 L2 FDB hash(Core 4)/L7 DPI/M2U/CNPL QoS。
- 实现方式：纯 C 内核模块直接操作 BCM6856 的 NATC/QM/FPM/CNPL/TCAM/hash/Runner 寄存器并下发 8 核 Runner 微码；无用户态快路径守护进程（`rnr.uc` 只做一次性配置/telemetry，`rnr-ctl apply`）。8 核中 Core 0 保留给以太网/NATC 快路径并受保护，Cores 1–7 为 worker（`rnr.uc:1863`；DTS `rnr_workers` 排除 Core 0）。
- 固件：`bcm6856_xrdp_main.c:434-680` `request_firmware()` 加载 `rnr_natc_fastpath.bin`（`rnr.uc:1655`）；`:2940` 若 Core 0 已由 U-Boot 启动且未设 `load_rnr_fw` 则跳过加载；`:2440` 等路径存在 `-EOPNOTSUPP`（可选项/未来布局）。**依赖**：U-Boot 把 XRDP Core 0 留在运行态，或 `request_firmware` 成功；`kmod` 内 `CONFIG_NET_TC_SKB_EXT=y`。风险：`rnr.uc:287-288` 硬编码 `/lib/modules/6.18.64/nft_tproxy.ko`，换 6.18.69 会断。
- 反向依赖：`luci-app-bcm6856-rnr` 及 qos/multiwan/iptv/pon-bridge 的 NATC 卸载/遥测；`rnr.uc` 模式 `natc_fastpath`/`host_bridge`/`telemetry`。

### 2.2 `bcm6856-sys`
- 仅 1 个 kmod：`bcm6856_sys.c`(34 KB)，compat `brcm,bcm6856-sys`，`interrupts = <GIC_SPI 29>`，mmio 基址 `0xffb20100`。
- 功能（README/来源）：PMC/PVT 芯片温度+电压轨、CCI-400、BPCM 电源域/复位、硬件 LAN LED、Dying Gasp、SLIC 复位；向 hwmon/thermal 暴露（target `config-6.18` 开 `CONFIG_HWMON/THERMAL/THERMAL_HWMON=y`）。不含独立看门狗驱动：看门狗是上游 `CONFIG_BCM7038_WDT`；sys 只读 `wdt_rst_aux (0xff80044c)` 做重启原因。
- 对我们：**地址/IRQ/公式均按 6856**，不能直接用；思路（sysfs hwmon + reset reason + PM 域）可参考；我们的 6858 PMC 已有 vendor 驱动与 `bcm_pmc_xrdp_init` 探针，优先级低。

### 2.3 `bcm6856-pon`
- 内核：`kmod-bcm6856-pon`（`bcm6856_pon_main.c` 103 KB、`_bob.c` 29 KB、`_serdes.c` 16 KB、`_pon.h` 18 KB），compat `brcm,bcm6856-pon`；DTS 覆盖 `wan_top 0x82db2000`（严格 +0x1ff，不碰 +0x200 的 QEGPHY/SGMII）、`bbh_tx_wan 0x82d92000`、`bbh_rx_wan 0x82d95800`、`gpon_rx 0x82db1000`、`ngpon 0x82db4000`、`epon_top 0x82dac000`；`i2c0` 上 BOSA(BOB) `0x51`、`los/tx-power/lbe/rogue` GPIO；从 `factory` NVMEM 读 `gpon_sn`/`device_sn`/`board_id`/`bob_chiptype`/`bosa_calibration(_backup)`。
- 用户态：`bcm6856-omcid`（`src/`：omcid 91 KB、OMCI MIB 127 KB/4151 行、OAM 37 KB/1274 行、PON crypto 20 KB）、`bcm6856-pon-ctl`、`pon.uc`(57 KB)、init.d/uci-defaults、`luci-app-bcm6856-pon`。README 还宣称 `bcm6856-oamd`，但 `src/Makefile` 实际只构建 `bcm6856-omcid`（`bcm6856_oam.c` 编入其中），未见独立 oamd 目标。
- 纯源码：是（无 `.bin/.fw`、无 `request_firmware`；BOSA 校准来自 factory NVMEM）。但强依赖 6856 PON MAC、TEWA DTS 与 factory 布局；线速/OMCI 互操作仅作者自述。
- 对我们：**不可用**（无 6858 PON MAC 驱动、SFP 未实现、WAN SerDes 未知；M8 排除；工程量大）。将来若做 PON，`bcm6856_omci_mib.c`/`omcid`/`oam.c` 可作为 G.988 协议层模板，但其 `/dev` 接口与内核驱动的耦合需重写。

### 2.4 `bcm6856-fxs` / `bcm6856-fxs-sip` / `bcm6856-fxs-h248`
- `kmod-bcm6856-fxs`：HSSPI CS7 + ISI/PCM + IUDMA `GIC_SPI 114`，Si32192-FM1（经 SPI 加载内部 ROM DSP，无需外部 fw）；`/dev/fxs0`、sysfs、Bell202 CID、LED trigger；`bcm6856-fxs-tools`。
- 用户态纯 C11：`fxs-sipd`（SIP/UDP Digest、100rel/PRACK、RFC4733+Goertzel DTMF、256 抽头 NLMS 回声消除、jitter buffer/PLC、G.711）、`fxs-h248d`（H.248.1、主备 MGC 切换）；`luci-app-bcm6856-fxs`。
- 对 BGW320：**不需要**（任务已注明 FXS 不需要）；其 SIP/H.248 守护进程与硬件解耦部分理论可复用，但无业务需求，不投入。

### 2.5 `bcm685xx-toys` 与 LuCI 系列
- `bcm685xx-toys`（纯 C11）：`iptv-msd`、`iptv-m2u-joiner`、`mwan-tcn`（362 参数 1D-TCN + CBF 选路）、`fault-logd`（JSONL 黑盒）。
- LuCI：`luci-app-bcm6856-rnr`、`luci-app-bcm6856-pon`、`luci-app-bcm6856-fxs`、`luci-app-bcm685xx-iptv`、`-pon-bridge`、`-qos`（12 视图，NATC/CNPL/QM/DPI）、`-multiwan`（7 种池算法、粘滞、mwan-tcn、NATC failover flush）、`-client-stats`、`-status-temp`；共享 `luci-lib-bcm685xx-ui`。
- 依赖模式：几乎所有 `luci-app-*` 均 `@TARGET_bcmbca`；qos/multiwan/iptv 等强依赖 `+bcm6856-rnr-offload`、`+tc-tiny/+kmod-sched-*/+nftables-json`、`rpcd-mod-ucode` + `ucode-mod-*`。**只有 `luci-lib-bcm685xx-ui` 是芯片无关的 JS/CSS**；其余卸载相关 UI 无 6858 数据源。

## §3 引导与工厂工具

- **`bcm685xx-uboot`**（U-Boot 2026.07 fork）：新增 `drivers/net/bcm685xx_eth*.c`（轮询 DM_ETH，XRDP/SBPM/BBH，YT8821C + 3×EGPHY、热插拔、SBPM 交还 `GL_BAC=0x60`）、`board/broadcom/bcmbca/bcm685xx_{boot,httpd}.c` + `recovery.h/factory.h`（Reset 键早期锁存、192.168.1.1 lwIP Web Recovery + DHCP、6 LED 跑马灯、`owrt` FIT 与 `bootfs1/2` 库存双启动、核心卷写保护、64 KiB factory 校验/MAC 供给）、`dts/upstream/.../bcm685xx-eth.dtsi`、`tewa-1108v.dts`、`configs/tewa_1108v_defconfig`（NAND/UBI 启动，`CONFIG_ENV_IS_IN_UBI`、BCM6856/TARGET_BCM96856）。**是 TEWA 专用**：板名、LED GPIO、NAND/UBI 布局、环境变量（`tewa_chain/tewa_go/tewa_once`、`tewa_boot_default=recovery`）全为 TEWA；与 BGW320 的 Broadcom CFE + eMMC + `bootfs` 槽位（`slot1/2`、`set_port/ldt/r`）**完全无关**，不可用。唯一相关点：U-Boot 2026.07 上游已含 `configs/bcm96858_defconfig`、`arch/arm/mach-bcmbca/bcm6858/mmu_table.c`、`bcm6858.dtsi`、`led_bcm6858.c`（参考板，非 BGW320），若未来做 6858 U-Boot 可当起点；M8 不做。
- **`bcm685xx-migration-tools`**（Rust 静态 musl）：TEWA-1108V 专用迁移：校验 loader NAND 几何、UBI 卷 `tewa_uboot=20/tewa_mode=21/tewa_env=22/tewa_env_r=23`、写 PEB5/PEB2 + 128 KiB 回读、uEnv CRC32、同级 MCB/SPL 卷、FIT FDT 必须匹配 `brcm,bcm96856`/`brcm,bcm6856`、备份 `/tmp/tewa1108v-loader-backup.bin`。**无 6858 兼容性**；可借鉴“先备份、几何校验、写后回读、CRC/FDT 校验”的工程纪律，代码不可用。
- **`bcm685xx-factory`**（Rust）：TEWA `factory` 64 KiB 静态 UBI 卷格式（magic `TEWA1108VFAC\0\0\0\0`、v1、256 B 头、payload `0x1000`、CRC、MAC/SN/BOB 校准等），支持在线 UBI 卷读/写/备份/提取/生成/校验；依赖 `flate2`、`lzokay-native`。**TEWA 专用**；BGW320 为 eMMC 分区且无 64 KiB UBI factory 布局，工具不可直接用；其“固定布局 + CRC + 在线备份”的解析思路可参考（须先确认我们板 factory 实际布局）。

## §4 芯片/板绑定与 6858 兼容性

- **芯片绑定（6856 专用）**：XRDP `0x82d00000`、BBH `0x82c00000`、SBPM `0x82600000`、BPCM `0xffb20100`、MDIO5 `0xff802060`/`0xff85a068`、NATC `0x82e50000`、QM `0x82100000`、FPM `0x82a00000`、CNPL `0x82e48000`、TCAM `0x82e00000`、hash `0x82e20000`、Runner regs `0x82d00000`/workers `0x82c20000`；PON `0x82db2000` 等；UART `0xff800640`；IRQ GIC_SPI 128/29/114；Runner GEN4 v41 微码。**6858 的这些基址、IRQ、Runner 版本/队列与 BMC 布局不同**（SOURCE-PREP 记录 6858 XRDP/UBUS/PMC 均不同），寄存器级全部不可直接搬。
- **板绑定（TEWA）**：DTS `model/compatible`、LED GPIO0 16/17/13/15/14/2、Reset GPIO2_18、port 映射 `5/2/1/0`、YT8821C@7、EGPHY 1–3、BOSA@0x51、NVMEM sound cells、FXS GPIO/CS7、NAND/UBI 布局、U-Boot env/卷。均不适用于 BGW320。
- **6858/96858 可用性判定**：
  - 直接可用（无需 6856 硬件）：仅 `luci-lib-bcm685xx-ui` 这类纯前端样式/组件，以及纯算法/文档参考（`mwan-tcn`、`fault-logd`、migration/factory 的校验流程、`rnr.uc` 的 CLI/telemetry 结构）。无任何可直接给 BGW320 提功能的代码。
  - 需改造：`nft/TC` 卸载接线（要 6858 netdev + 寄存器驱动）、hwmon/thermal 思路（全换 PMC 寄存器）、init.d/uci-defaults/keep.d 模板（改 target 依赖）。
  - 不可用：xrdp 驱动、`bcm6856_natc.c` 及 Runner `.S`/`rnr-asm.py`、`bcm6856-pon`、`bcm6856-sys`、`bcm6856-fxs`、全部 DTS/U-Boot TEWA board/migration/factory 工具。
- **架构差异与引入可行性**：他们用 `target/linux/bcmbca`（最小新增 20 文件、2 个 kernel patch：`700-...bcm6856-xrdp.patch`、`701-...hsspi-no-clk-gate.patch`），驱动放 `files-6.18/`，纯源码自研 XRDP netdev；我们用 `target/linux/bcm6858` + `port/` vendor GPL RDPA 栈 + `package/kernel/bcm6858-drivers`。两者都是 6.18 线的自定义 target，可并存为新 target，但把其 `bcmbca/xrdp` 移植到 6858 等于重写寄存器/PHY/SerDes/时钟/端口映射，工作量远大于 M8 范围且与 vendor 栈重复；其 `target/linux/bcmbca` 不含 CPM/RCU/UTOPIA 代码（上游 6.18 bcmbca + 上述 2 patch；PMC/PVT/BPCM 在 `bcm6856-sys`），故也带不来 CPM/RCU 方案。WiFi：其 target 与 U-Boot 均无 WiFi 文件/配置（TEWA 未涉及），对 BGW320 的 dhd 闭源问题零帮助。**结论：M8 不引入其 target/驱动；仅记录方法学。**

## §5 对 BGW320 可复用清单（按优先级）

| 优先 | 可复用点 | 证据路径 | 对 M8 的作用 |
|---|---|---|---|
| P1（M9+ 参考） | nftables flowtable / TC flower ingress 硬件卸载接入范式：`ndo_setup_tc(TC_SETUP_FT)` → `flow_block_cb`（`CLSACT_INGRESS` → `TC_SETUP_CLSFLOWER`） | `/tmp/crysister/bcm685xx-immortalwrt/target/linux/bcmbca/files-6.18/drivers/net/ethernet/broadcom/bcm6856_xrdp/bcm6856_xrdp_main.c:1802-1835`；`/tmp/crysister/bcm685xx-packages/bcm6856-rnr-offload/kmod/bcm6856_natc.c` | 仅设计参考；我们 `xrdp_m3_probe` 目前无 netdev/flow offload，M8 不做 |
| P2（低风险） | LuCI/RPC/ucode/init 打包模板：`rpcd-mod-ucode`、`luci-lib-bcm685xx-ui`、`files/etc/init.d`、`uci-defaults`、`keep.d`、`/usr/share/ucode` | `/tmp/crysister/bcm685xx-packages/luci-lib-bcm685xx-ui`、`bcm6856-rnr-offload/files/` | 将来若做 LuCI 可借样式/结构；当前无需求 |
| P3（M9+） | 6858 `bcm6858-sys` 类 hwmon/thermal + reset reason + PM 域暴露思路 | `/tmp/crysister/bcm685xx-packages/bcm6856-sys/kmod/bcm6856_sys.c` | 仅思路；我们的 PMC 在 vendor 栈中 |
| P4（参考） | FIT sysupgrade / 双启动 / Web Recovery / factory NVMEM 校验流程 | `/tmp/crysister/bcm685xx-immortalwrt/target/linux/bcmbca/image/Makefile`、`/tmp/crysister/bcm685xx-uboot/board/broadcom/bcmbca/bcm685xx_boot.c`、`/tmp/crysister/bcm685xx-factory/src/` | 与 CFE+eMMC 不兼容；仅补 sysupgrade/备份设计知识 |
| P5（远期） | OMCI MIB/omcid/OAM 用户态参考 | `/tmp/crysister/bcm685xx-packages/bcm6856-pon/src/` | 无 PON MAC/SFP，M8 明确不做；仅存档 |
| — | FXS、U-Boot TEWA、migration 工具、PON 驱动、Runner 微码 | 上述各节 | 不采用 |

## §6 “100% 纯源码、零闭源二进制”核实

- **仓库提交物**：`bcm685xx-packages`、`bcm685xx-factory`、`bcm685xx-migration-tools` 的 `git ls-files` 中 `.bin/.ko/.fw/.elf/.img/.itb/.dtb/.o/.a/.so/.dat` 计数均为 **0**；`bcm685xx-immortalwrt` 的 `target/linux/bcmbca` + `files` + `configs` 为 **0**（整个 ImmortalWrt fork 作为继承树包含别处二进制，如 `package/boot/arm-trusted-firmware-mediatek/files/st7789p3_splash.bin`，非 crysister 新增）；`bcm685xx-uboot` 仅 8 个上游 `.dat`（Chromebook/Edison/binman 测试数据），无 BCM 二进制。
- **许可**：SPDX 计数 packages 211、target 13、factory 10、migration 12，均为 `GPL-2.0-or-later`；LICENSE 为 GPLv2；U-Boot 最新提交 `d4c30785` 将 BCM685xx 组件切换为 GPL-2.0-or-later。上游 U-Boot/ImmortalWrt 保留各自许可。
- **运行时固件**：Runner 微码非提交二进制，而是 `bcm6856-rnr-offload/runner/*.S` 由 `rnr-asm.py` 在构建期汇编成 `rnr_host_bridge.bin`/`rnr_natc_fastpath.bin`/worker blob；驱动 `request_firmware()` 仅在 Core 0 未运行或 `load_rnr_fw=1` 时加载，否则依赖 U-Boot 留下的 Core 0。**所以“仓库无 blob”成立，但运行时仍有自研微码镜像；其 ISA/微码“clean-room”声明无法从仓库证据验证。**
- **PON/SYS/FXS**：无外部 `.fw`、无 `request_firmware`；PON 校准/SN 来自 factory NVMEM；FXS 使用 Si32192 片内 ROM DSP，无外部固件文件。**无 WiFi 相关代码/固件**。

## §7 风险与未知

1. **未能实测**：所有“live 2.5G/8 核卸载/FXS 回环/OMCI 互通”均为 README 自述；本调研只读源码与元数据，未构建、未上板（合规要求）。
2. **非常年轻**：5 仓库 HEAD 均为 2026-12-26 当天提交，API/包名/固件布局可能频繁变动；`rnr.uc` 硬编码 6.18.64 模块路径、`-EOPNOTSUPP` 路径说明部分功能仍在收尾。
3. **硬件验证面窄**：仅 BCM68560_B1/TEWA-1108V；6858/96858 无任何实测或兼容代码（仅 factory README 宣称支持 6858/6855，但源码未体现）。
4. **与 BGW320 差异大**：6858 的 XRDP/NATC/CNPL/TCAM/SA 地址与语义、WAN SerDes/PON 状态均未探明（SOURCE-PREP 记录 GIC 冲突未解、PON/SFP 未知）；任何借鉴都需 2 号机独立实验。
5. **合规**：GPL-2.0-or-later 若复用代码/前端组件需保留版权与源码；只读参考无义务，落地采用须走 license 审核。
6. **文档不一致**：`bcm6856-pon` README 提及的 `bcm6856-oamd` 未在 `src/Makefile` 构建；`bcm6856-sys` 的看门狗实际依赖上游 `bcm7038_wdt` 而非自带驱动；`configs/bcm685xx.config` 默认只启用 rnr 相关包，sys/pon/fxs 需另装，因此“默认镜像即含全部”不成立。
7. **BGW320 不可碰的部分**：CFE 槽位/分区、eMMC、板级 factory 布局未知；**不要运行 TEWA migration/factory 工具**（虽有几何检查，但目标硬件不符）。
8. **未读/未验证项**：未逐一编译 `luci-*` 与 `.S` 微码，未检查运行时内存/寄存器；未核对 TEWA 实际 WiFi 硬件（仓库无 WiFi 支持），也未核对其 U-Boot 是否含未提交的微码 blob；`bcm685xx-packages/README.md` 的“验证亮点”表格仅作自述引用。
