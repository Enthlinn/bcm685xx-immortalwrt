# M9-build-recon：crysister 685xx 栈在本机构建并走 CFE TFTP 启动

- 日期：2026-12-28
- 范围：只读调研 + `work/m9-build/` 临时实验；未改 `vendor/crysister/`、既有文档/产物；未上板/串口/TFTP/HA；未执行 >10 min 全量编译。
- 基线：`vendor/crysister/bcm685xx-immortalwrt` @ `dead9490`（ImmortalWrt 6.18，Linux 6.18.64，gcc 默认 14.4.0）；`vendor/crysister/bcm685xx-packages` @ `b6fef76`（本地 feed）；两仓 `git status` 干净。实验拷贝：`work/m9-build/owrt-crysister`。

## 0. 结论（TL;DR）

1. **推荐路径**：在 `work/m9-build/owrt-crysister` 编 **6858 最小 initramfs**（kernel + 基础包 + dropbear/ethtool + `bcm6856-rnr-offload` 包），产出裸 `Image`（内嵌 initramfs），用 M8 的 `mkelf.py` 包成 CFE ELF；DTB 用已验证的 BGW320 6858 DTB 经 CFE `ldt` 单独加载。**不直接全量编 vendor 的 `bcm685xx.config`（224 包 + LuCI/PON/FXS）**。
2. **必须新增 6858 Device 条目**：vendor 的 `Device/Default` 把 `KERNEL_INITRAMFS` 设为 FIT `with-initrd`，只产出 `*-initramfs-recovery.itb` / `*-squashfs-sysupgrade.itb`；CFE 不认 FIT，必须复刻 M8 的 `IMAGES :=` + `KERNEL_INITRAMFS := kernel-bin`，直接产出 `*-initramfs-kernel.bin`。
3. **首启安全**：6856 XRDP 驱动为 built-in，但仅 platform_driver 匹配 6856 兼容串才 probe；`module_init` 只注册 YT8821 fixup，不碰寄存器。首启 DTS 用 M8 6858 DTB（无 `xrdp_enet`/`rnr_offload`/`pon_ctrl` 节点），因此不会误触 6856 地址。6858 驱动/寄存器移植是后续阶段（见 `M9-6856-to-6858-map.md`）。
4. **工具链**：复用 M8 `dl/` 里 hash 一致的 gcc-15.3.0、binutils-2.46.1、musl-1.2.6 tarball；工具链本身在 vendor 树自编（默认 14.4.0，要 GCC15 必须 `DEVEL`+`TOOLCHAINOPTS`+`GCC_USE_VERSION_15`）。不要直接复制 M8 toolchain 目录（内含绝对路径）。
5. **耗时**：首次最小全编译（含自编工具链、host 工具）估计 **30–50 min**（24 核）；增量改包 1–3 min，改内核/DTS 3–8 min；全量 vendor 配置约 1–2 h。以上非实测（本轮只做便宜步骤）。

## 1. 需要改什么（6858 最小板）

| 项 | 改动 | 状态 |
|---|---|---|
| DTS | 新增 `target/linux/bcmbca/dts/bcm96858-bgw320-505.dts`；include 必须写 `"broadcom/bcmbca/bcm96858.dts"`（M8 的裸 `"bcm96858.dts"` 因 `DEVICE_DTS_DIR := ../dts` 会失败）；bootargs 用 M8 的 `console=ttyS0,115200 earlycon ignore_loglevel panic=10 clk_ignore_unused pd_ignore_unused`，**不要** vendor 6856 的 `rootwait ubi.mtd=image` | 已在 work 拷贝完成，DTB 编出且 sha 与 M8 一致 |
| image/Makefile | 新增 `Device/nokia_bgw320_505`（`DEVICE_DTS bcm96858-bgw320-505`、`KERNEL:=kernel-bin`、`KERNEL_INITRAMFS:=kernel-bin`、`KERNEL_INITRAMFS_SUFFIX:=-initramfs-kernel.bin`、`IMAGES:=`），`TARGET_DEVICES +=` | 已在 work 拷贝完成；`DUMP=1` 可见 profile |
| configs | 新增最小 6858 配置（target device、INITRAMFS、压缩 NONE、SQUASHFS、DEVEL/GCC15、包列表） | work 拷贝有 `configs/bcm6858-bgw320-min.config`，defconfig 通过 |
| base-files | `02_network` 加 `nokia,bgw320-505)`（M8 占位 `lan=eth0, wan=eth1`）；`01_leds` 可选（BGW320 DTS 无 LED 节点，M8 也没有）；`platform.sh` 仅 sysupgrade 用，TFTP 首启不需要 | 02_network 已在 work 拷贝修改（`sh -n` 通过） |
| 6858 XRDP/RNR | 6858 DTS 节点（LPORT/XLMAC、8×(BBH_TX/RX)、16 RNR、MDIO）与驱动重写；6856 常量/微码/上下文布局不能直接用于 6858 | **未做，属下一阶段**；见 `M9-6856-to-6858-map.md` |

## 2. 本机环境与可复用项

- 主机：Linux x86_64，**24 CPU / 62G RAM / 根分区余 ~531G**；Ubuntu 26.04，host gcc 15.2，make 4.4.1，python3 3.14.4；外网可达 github/kernel.org（HTTP 200）。`make prereq` 10.87 s 通过，不缺 diffstat/libtool（本轮只自动构建了 `mkhash`、`xxd`）。
- M8 既有资产（只读）：
  - `immortalwrt/staging_dir/toolchain-aarch64_cortex-a53_gcc-15.3.0_musl`（382M）、`host`（323M）、`target`（228M）存在；**含 M8 绝对路径，不建议直接拷**，应自编。
  - `immortalwrt/dl -> ../dl`（仓库根 `dl/`），516M / 103 tarball；`gcc-15.3.0.tar.xz`、`binutils-2.46.1.tar.xz`、`musl-1.2.6.tar.gz` 的 **sha256 与 vendor `.hash` 完全一致**，可拷入 vendor `dl/` 复用；`linux-6.18.69.tar.xz` 与 crysister 的 **6.18.64 不匹配**，需另下（已下 149M）；不少基础包/feed 包版本已前移，需部分新下载。
  - `port/owrt-test/mkelf.py` 可直接复用（ELF64 AArch64，单 PT_LOAD，入口默认 `0x10000000`，头 0x1000）。`repack_m3.py` 写死 M8 6.18.69 的 CPIO/SIZE 偏移（10576732/42147168），**不适用**新镜像；`pNNN_build.py` 同理只作参考。`p125_boot.py` 可复用：读环境 `TAG`，用 `k618<TAG>.dtb/.elf`，日志 `port/owrt-test/logs/board-<TAG>.log`。
- 网络/feed：`feeds update -a` 一次 65.97 s、总 312M（luci 232M、packages 62M、video 4.0M、telephony 2.0M、routing 924K、本地 bcm685xx 0）；`feeds install -a` 36.94 s。本地 feed 顶层 17 个包；嵌套的 `luci-app-bcm6856-rnr` 也会被 `scripts/feeds` 索引（其 Makefile include `$(TOPDIR)/feeds/luci/luci.mk`，因此 luci feed 需保留）。

## 3. 便宜步骤实测（2026-12-28）

| 步骤 | 结果 / 耗时 |
|---|---|
| `feeds update -a` / `install -a`（work 拷贝，`bcm685xx` 改为 `src-link` 指向 vendor local feed） | 成功；65.97 s / 36.94 s；312M |
| `configs/bcm685xx.config` + `make defconfig` | 成功；43.75 s；7772 行；224 个包（含 LuCI/PON/FXS）；有 1 条非致命 `video/qt5` 递归依赖告警 |
| GCC15 选择测试 | 无 DEVEL 时被 defconfig 丢弃；加 `CONFIG_DEVEL=y` + `CONFIG_TOOLCHAINOPTS=y` + `CONFIG_GCC_USE_VERSION_15=y` 后 `CONFIG_GCC_VERSION="15.3.0"`、binutils `2.46.1`，defconfig 10.45 s 通过 |
| 最小 6858 配置 `make defconfig` | 成功；8.8–10.5 s；123 个 `CONFIG_PACKAGE_*.=y`（含子选项）；`luci-app-bcm6856-rnr` 未选中 |
| `target/linux/compile`（prepare 阶段） | 29.34 s；下载 linux-6.18.64 149M；解包+打补丁 4.5 s；`build_dir/linux-bcmbca_generic/linux-6.18.64` 1.7G；6856/6858 补丁应用成功 |
| DTB 手工编译（cpp+dtc） | 6858 BGW320 DTB 7665 B，sha256 `621fdcc9…cf15`，与 M8 `k618p140.dtb` **一致**；6856 c 11112 B 也可编；6858 DTS 与 config-6.18 可共存 |
| `rnr-asm.py` 独立运行（系统 python3） | 仅依赖 python stdlib；`rnr_worker.S`→2919 words/11792 B，`host_bridge.S`→230 words/1176 B，`natc_fastpath.S`→1877 words/7748 B，均成功；无需额外 host 工具（只需 python3，构建里是 host python3） |
| `make -C target/linux/bcmbca/image DUMP=1` | 可见 `DEVICE_nokia_bgw320_505`（Name `Nokia BGW320-505`，SupportedDevices `nokia,bgw320-505`） |

## 4. 产物路径与 CFE 启动链

- 首编产物（预期）：
  `bin/targets/bcmbca/generic/immortalwrt-bcmbca-generic-nokia_bgw320_505-initramfs-kernel.bin`
  （`KERNEL_INITRAMFS := kernel-bin` + `INITRAMFS_COMPRESSION_NONE` → 裸 ARM64 `Image` 内嵌未压缩 initramfs，形式同 M8 的 43.4 MB 文件）。
- 编码：`python3 port/owrt-test/mkelf.py <bin> <out.elf> 10000000`。验证 `readelf -h` 为 AArch64 EXEC、Entry `0x10000000`，`readelf -l` 单个 LOAD。
- DTB：直接用 `/home/enthlinn/BGW320/port/owrt-test/k618p140.dtb`（与 work 拷贝 DTS 编出的 7665 B 同 hash），命名 `k618<TAG>.dtb` 与 ELF 配套；**不要**受 CFE 认可的 FIT；CFE 必须 `set_port 1` → `ldt …k618<TAG>.dtb` → `r …k618<TAG>.elf`（M8 实测；槽位/流程见 `bgw320-tftp-boot` 与 `M8-harness.md`）。
- 启动参数：DTB 自带 `console=ttyS0,115200 earlycon ignore_loglevel panic=10 clk_ignore_unused pd_ignore_unused`，无 `root=`、无 `ubi.mtd`。initramfs 不挂 eMMC，符合零写入。
- 若改用 vendor 原 `Device/Default`：产出 FIT `*-initramfs-recovery.itb` 与 `*-squashfs-sysupgrade.itb`，不是 CFE `ldt/r` 可直灌的形式；自定义 6858 Device 后不产此类 FIT（`IMAGES :=` 空）。

## 5. 耗时、依赖与风险

- **首次构建**（未实测）：`make download` 2–10 min（新增 tarball 若干，M8 dl 可复用一部分）；host 工具 + 自编 GCC15 工具链 15–30 min；内核 6.18.64 3–6 min；最小包（含 `bcm6856-rnr-offload`、`kmod-bcm6856-rnr-offload`、dropbear 等）5–10 min；镜像打包 <1 min。总计约 **30–50 min**。
- **增量**：只改 base-files/包 1–3 min；改 DTS → 重编 DTB+镜像，通常 <1 min（仍建议 `make -j24` 让依赖判定）；改内核/驱动 3–8 min。**严禁 `make -n`**（会破坏 OpenWrt 状态）；不要在共享 build_dir 并发构建。
- **风险/坑**：
  1. 工具链版本：不设 `DEVEL` 会编出 GCC 14.4 而不是 M8 的 15.3（tarball 复用失效、行为有差异）；设了则重新编译工具链。
  2. 绝对路径：M8 toolchain 内部搜索路径指向 M8 树，复制/软链会出诡异错误；只复用 `dl/` tarball。
  3. `bcm6856-rnr-offload` 包的 kmod 需 kernel Module.symvers/headers；其 `bcm6856_natc.ko` 无 6858 DT 节点不会 probe（init 脚本可能告警），属正常；`luci-app-bcm6856-rnr` 依赖 luci feed，首编不选。
  4. 当前最小配置继承了 `CONFIG_PACKAGE_dnsmasq-full=y`（vendor config 为 `dnsmasq`）；不影响构建，若想减包/对齐 vendor 可改回 `dnsmasq`。
  5. `uhttpd-mod-ucode` 有已知死锁，vendor 默认关闭，保持关闭；首编配置未选 uhttpd/LuCI。
  6. `target/linux/bcmbca/config-6.18` 自带 `CONFIG_BCM6856_XRDP=y` + `CONFIG_NET_TC_SKB_EXT=y`；首编驱动可编入但不 probe（安全），6858 硬件适配切勿直接套 6856 地址。
  7. 6856 DTS 的 `pon_ctrl`、`bcm6856_sys`、特殊 bootargs 不适用于 6858；6858 无 UNIMAC/QEGPHY，需 LPORT/XLMAC（M9 map）。
  8. 磁盘：work 拷贝已 ~2.4G（feeds 318M + dl + build_dir 1.7G），首编后预计 8–15G；根余 531G 足够，/mnt/c 下 TFTP 目录仅占 43MB 级文件。
  9. 打包脚本：`repack_m3.py`/`p154_build.py`/`p180_build.py` 绑定 M8 镜像布局，不能用于新构建；仅 `mkelf.py` 与 `p125_boot.py` 可直接复用。

## 6. 下一步可直接执行的命令序列

> 下面在 work 拷贝执行（当前已含 DTS/image/Makefile/02_network/最小 config 修改）；不修改 `vendor/crysister/`。上板步骤由 lead 在获得台架时段后执行。

```bash
# 0) 确认工作树与配置（~1 s）
cd /home/enthlinn/BGW320/work/m9-build/owrt-crysister
grep -E '^CONFIG_(TARGET_bcmbca_generic_DEVICE_nokia_bgw320_505|TARGET_ROOTFS_INITRAMFS|TARGET_INITRAMFS_COMPRESSION_NONE|GCC_VERSION|GCC_USE_VERSION_15|PACKAGE_bcm6856-rnr-offload|PACKAGE_kmod-bcm6856-rnr-offload|PACKAGE_dropbear)=' .config

# 1) 复用 M8 dl 中 hash 一致的源码（~1 s）
for f in gcc-15.3.0.tar.xz binutils-2.46.1.tar.xz musl-1.2.6.tar.gz; do
  [ -e dl/$f ] || cp -v /home/enthlinn/BGW320/dl/$f dl/
done

# 2) 如改过配置，重放（实测 9–11 s）
# cp configs/bcm6858-bgw320-min.config .config && make defconfig

# 3) 预取未缓存源码（推荐；预计 2–10 min，视新增 tarball 数）
make download -j8 V=s > ../download-m9a.log 2>&1; echo rc=$?

# 4) 首次最小全编（本轮未执行；预计 30–50 min，24 核）
FAKEROOTDONTTRYCHOWN=1 make -j24 V=s > ../build-m9a.log 2>&1; echo rc=$?
# 失败时看 ../build-m9a.log 末尾；不要用 make -n，不要与其他构建并发

# 5) 产物与 ELF 包装（~10 s）
BIN=bin/targets/bcmbca/generic/immortalwrt-bcmbca-generic-nokia_bgw320_505-initramfs-kernel.bin
ls -lh "$BIN"
python3 /home/enthlinn/BGW320/port/owrt-test/mkelf.py "$BIN" ../k618m9a.elf 10000000
readelf -h ../k618m9a.elf | grep -E 'Class|Machine|Type|Entry'
readelf -l ../k618m9a.elf | grep -A1 LOAD
cp /home/enthlinn/BGW320/port/owrt-test/k618p140.dtb ../k618m9a.dtb
sha256sum ../k618m9a.dtb /home/enthlinn/BGW320/port/owrt-test/k618p140.dtb

# 6) 上板（lead 执行；本子代理未执行）：确认 /mnt/c 余量后拷 k618m9a.elf/.dtb 到 /mnt/c/tftproot
#    TAG=m9a python3 /home/enthlinn/BGW320/port/owrt-test/p125_boot.py
#    CFE: set_port 1 → ldt 192.168.1.100:k618m9a.dtb → r 192.168.1.100:k618m9a.elf
```

## 7. 验收检查点与未决项

- **构建验收**：`build-m9a.log` rc=0；上面 `$BIN` 存在；`readelf -h` AArch64/EXEC/Entry `0x10000000`；单 LOAD 且 filesz 与 bin 等大；`k618m9a.dtb` sha256 = `621fdcc9…cf15`；DTB 文本含 `console=ttyS0,115200` 且不含 `root=`/`ubi.mtd`。
- **上板验收**：CFE `ldt` 与 `r` 均成功；串口到 initramfs shell；`cat /proc/device-tree/model` 为 `Nokia BGW320-505`；无 Oops/panic；`dmesg` 中无 `bcm6856_xrdp` 绑定到 6856 地址的记录（无 DT 节点本应静默）。参考耗时：43 MB ELF TFTP 20–60 s，整轮 2–3 min（M8 实测）。
- **未决/缺口**：首次工具链+全量编译未跑，耗时是估算；6858 专用配置尚未固化为 `configs/bcm6858.config`；`bcm6856-rnr-offload` 与 built-in XRDP 仅验证可编入/不 probe，**未验证在 6858 上加载运行**；6858 DTS 的 XRDP/RNR/LPORT/MDIO 节点与驱动、微码上下文端口（Phase B）未做；`bcm6856-sys`/PON/FXS/LuCI 未纳入首编；`dnsmasq-full` 与 vendor `dnsmasq` 差异待定；若首启失败，优先减掉 `bcm6856-rnr-offload` 包并保留纯最小 base 以隔离变量。

## 8. Lead 进展（2026-12-28 09:10）

- **m9a 首编与上板**：首编 rc=0（08:12:31→08:52:47，40 min）。`k618m9a.elf`（27,938,824 B，sha b4d533f90aba4e71…）上板：HA 上电后 CFE 正常到达，输出 `Port 1: EGPHY:GMII:0x2 - Link Up 1000 Mbps Full duplex / Setting as Active / BGW rescue DHCP server ready on 192.168.1.254`；`ldt 192.168.1.100:k618m9a.dtb` 连续 3 次 `CFE error -21`，`C:\tftproot\tftpd.log` 无请求。
- **根因（host 侧）**：Windows if20（以太网 Realtek，192.168.1.100/24）Disconnected（0 bps；重启网卡后仍断）；if18（旧 192.168.1.0/24 链路）已不存在；新增 X520 if21（10Gbps，无 IPv4，绑定 vEthernet(lan) 192.168.6.180）；192.168.1.254 不可达。板子 LAN1 有 1G link → 网线当前接在别的网络（Dec 27 用户在 192.168.2.234 上跑 stock 4.19.183 RDPA stub 时的接线），不在 if20 上。**待用户把板子 LAN1 网线插回 host Realtek 口（if20）后才能继续上板。**
- **m9b（Stage1 驱动进内核）**：把 `work/m9-port/stage1.patch` 应用到构建树并修正 Makefile（补 `bcm6858_xrdp-y := bcm6858_xrdp_main.o`），增量 make rc=0（09:03→09:08，5 min）；`bcm6858_xrdp_main.o` 已链入 vmlinux（符号 bcm6858_xrdp_driver_init6 / bcm6858_mdio_scan / bcm6858_link_work_fn 等），无新增 warning；DTB `image-bcm96858-bgw320-505.dtb` 8255 B，与 k618m9a.dtb 的 diff 仅新增 `ethernet@82000000` 节点（compatible brcm,bcm6858-xrdp-enet；reg 7 项；GIC_SPI 160；mdio phy@2；port@1 lan1）；新镜像 27,934,728 B 含 bcm6858_xrdp 字符串。
- **产物**：`work/m9-build/k618m9b.elf`（27,938,824 B，sha256 ef4db9a886ab019785cb09fb179d0acd8f77fc541c93f4c9536500032e751548）+ `k618m9b.dtb`（8255 B，sha256 61254611e8992d2a9975104ce3f35458e7936874efae67a57f1eb1cbe023b9e0），已拷 `/mnt/c/tftproot/`；`/mnt/c` 余 42G。
- **下步**：接回 if20 → `TAG=m9b python3 port/owrt-test/p125_boot.py` 起内核：期望 initramfs 到 shell、`Nokia BGW320-505`、dmesg 出现 `bcm6858_xrdp 82000000.ethernet:` probe/SNAP/MDIO scan/PHY2 poll 行、无 Oops。若 probe 崩溃，优先怀疑 QM/FPM/BBH 读（门控域）与 lport-mdio 写。
