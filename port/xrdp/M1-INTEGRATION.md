# BGW320-505 XRDP GPL 子集 M1 离线集成记录

- 归属：tree-087fb5057bdb2b9c / task m4-wired-m1；执行：wired-poc-plan；日期：2026-12-22。
- 范围：仅离线生成、编译与只读审计；未构建镜像、未 TFTP/串口/上板、未写 eMMC、未修改 port/rdpa-core、port/support、port/enet、immortalwrt/ 或任何既有源码文件。
- 归属：tree-087fb5057bdb2b9c / task m4-wired-m1；执行：wired-poc-plan；日期：2026-12-22。
- 范围：原任务为离线生成、编译与只读审计（未构建镜像、未 TFTP/串口/上板、未写 eMMC、未修改 port/rdpa-core、port/support、port/enet、immortalwrt/ 或任何既有源码文件）。2026-12-22 21:06 由 pcie-radios 在 tree-df0411882c7b4419 `m5-xrdp-board` 下完成受控上板验证，见 §10。
- 前置文档：port/xrdp/POC-PLAN.md（176 行，保持未改；其闭包计数 107 已被本文 §2 更正为 108）。

## 0. 结论先行

1. **M1 离线目标已完成**：GPL XRDP/RDD 子集（108 个 .c + 110 个本地头 + 10 个专有桩 + 1 个只读 probe）已编成独立模块 `port/xrdp/xrdp_poc_probe.ko`，5,720,000 bytes，sha256 `57a9efa0e8ba7cf71d925abce412c3c87f5a205e4fce5eeafae8be232141c5b2`。
2. **modpost 0 个 undefined**：模块共 55 个未定义符号，全部由内核（32）、`bcm_support_probe.ko`（13）和 `bdmf_probe.ko`（10）提供；无任何 `rdpa_*`/`bgw_*`/`g_rdd_trace` 等闭源未定义符号。构建 `BUILD_EXIT=0`，唯一 modpost 提示是 `CONFIG_MODULE_STRIPPED=y` 下的 `missing MODULE_DESCRIPTION()` 警告（§5.2）。
3. **不依赖闭源 rdpa**：闭包内 10 个专有符号由 `xrdp_poc_stubs.c` 本地实现（§3.2），没有把 port/rdpa-core 的专有 rdpa 或 `rdpa_core_probe.ko` 编入。
4. **probe 只读**：`xrdp_poc_probe_init()`（xrdp_poc_probe_main.c:220）只调用 `ReadBPCMRegister()`、`get_rdp_freq()`、`BcmMemReserveGetByName()`、`symbol_get()` 和经上电门控的 RNR `readl()`；不写寄存器、不申请 IRQ/ring、不调用 `rdd_data_structures_init()` 或 `bcm_pmc_xrdp_init()`。
5. **上板未执行**：受控 6.18 内存启动测试留给后续窗口。当前已安装的 `port/support/bcm_support_probe.ko`（2026-12-21 15:01）无 `bcm_pmc_xrdp_init` 导出，因此默认 auto 会打印原因并跳过 RNR 回读；PLL/PMBM/保留内存/XRDP 映射日志仍会打印。

## 1. 交付物

| 路径 | 说明 |
|---|---|
| `port/xrdp/xrdp_poc_probe.ko` | 可加载模块（ELF64 REL/AArch64；GPL；`depends=bcm_support_probe,bdmf_probe`；`vermagic=6.18.69 SMP mod_unload aarch64`） |
| `port/xrdp/logs/m1-build.log` | 最终 clean 全量构建日志（245,926 bytes；112 个 `CC [M]`；`BUILD_EXIT=0`） |
| `port/xrdp/logs/m1-audit.log` | nm/readelf/modinfo 审计（sha256 `ed4d5d6cdd00e2d4deefccb3660b99b49f71edc0dee50e2680087b25f5891356`） |
| `port/xrdp/Makefile` | out-of-tree Kbuild Makefile（复用 `../rdpa-core/sdk-flags.mk`） |
| `port/xrdp/gen-src.py` | 确定性生成 `gen-src/` 的脚本（仅重建自己的 `gen-src/`） |
| `port/xrdp/gen-src/` | 108 .c + 110 .h；`MANIFEST.txt`（222 行，含 sha256/许可证/patch 注记）与 `objects.mk` |
| `port/xrdp/xrdp_poc_stubs.c` | 10 个专有符号的无硬件副作用桩 |
| `port/xrdp/xrdp_poc_probe_main.c` | 只读硬件状态探测与模块入口/参数 |
| `port/xrdp/M1-INTEGRATION.md` | 本记录 |

## 2. 对 POC-PLAN 的两处闭包修正（POC-PLAN 未改）

1. **对象数 107 → 108，补 `xrdp_drv_rnr_inst_ag.c`**：原 `port/rdpa-core/Makefile:192` 已列出 `rdp_subsystem/xrdp_drv_rnr_inst_ag.o`；函数 `ag_drv_rnr_inst_mem_entry_get()` 定义在 `port/rdpa-core/rdp_subsystem/xrdp_drv_rnr_inst_ag.c:57`，被 `port/rdpa-core/rdp_subsystem/data_path_init.c:1187-1188` 调用。POC-PLAN §1.2 的 107 项清单漏了它，导致首次 modpost 报 undefined。`gen-src.py:48` 已补入，`:68` 将计数校验固定为 RDD=24/RDP=84；最终闭包 108 个 .c（24 + 84）。
2. **`rdp_drv_sbpm.c` 生成期最小 patch**：`drv_sbpm_thr_ug1_get()` 在 vendor 源 `port/rdpa-core/rdp_subsystem/rdp_drv_sbpm.c:230`，位于 `:167` 的 `#ifdef USE_BDMF_SHELL` 内；但 `data_path_init.c:781` 在非 shell 路径调用它（原型 `rdp_drv_sbpm.h:54`）。`gen-src.py:135-146` 在复制后把该函数移到 `#ifdef USE_BDMF_SHELL` 之前，仅改生成副本 `gen-src/rdp_subsystem/rdp_drv_sbpm.c`（现函数在 :168），并在 `MANIFEST.txt:222` 标注 `# patched`。源 `port/rdpa-core` 未改。

补充：`gen-src.py:75-76` 校验所有选中 .c 均有 GPL/DUAL 头；108 个 .c 全部为 DUAL/GPL；110 个本地头中 101 个带 DUAL/GPL 头、9 个为无版权头的生成头（`rdd_qos_mapper.h`、`rdd_runner_0..4_labels.h`、`rdd_stubs.h`、`rdp_cpu_ring_defs.h`、`rdp_cpu_sim_if_auto.h`）。

## 3. 编译实现

### 3.1 Makefile 与宏/头

- `port/xrdp/Makefile:5` `include $(src)/../rdpa-core/sdk-flags.mk`（只读复用）。`:8` 用 `filter-out` 去掉 `-DCONFIG_DHD_RUNNER`；未定义 `USE_BDMF_SHELL`。
- `:10-16`：`obj-m := xrdp_poc_probe.o`；`gen-src/objects.mk` 生成的 `XRDP_GPL_OBJS` 加 `gen-src/` 前缀，并加入 `xrdp_poc_stubs.o` 与 `xrdp_poc_probe_main.o`。
- `:18-19`：`KBUILD_EXTRA_SYMBOLS` 指向 `port/support/Module.symvers` 与 `port/bdmf/Module.symvers`。
- `:21-22`：`-I../drivers/compat-include` 且 `-include .../linux/bcm_6_18_compat.h`。
- `:26-28`：**选项 A** 只读解析 `data_path_init.h` / `data_path_init_basic.h`，未复制进 `port/xrdp/`、未分发。`:28` 先加实际文件所在 `vendor/broadcom-sdk/rdp/drivers/rdp_subsystem/BCM6858`，再保留 `target/rdp_subsystem`（后者同名头是指向外部 `bgw-cfe/work/sdk-build-41` 的符号链接）；重新编译依赖中已确认取前者。`PROP_HEADERS`（`gen-src.py:19,93-96`）还包括 `drv_shell.h`；`gen-src.py:107-111` 拒绝其进入闭包。
- `:42-46`：SDK 宏/包含、`-DNO_BDMF_HANDLE`、`--include bl_os_wraper.h` 等。`-DNO_BDMF_HANDLE` 是去 `USE_BDMF_SHELL` 后 `ru_config.h:121` 引用 `bdmf_session_handle` 的必要修正（`ru_config.h:119` 的 guard；与 vendor plat-bcm 的 `-DNO_BDMF_HANDLE` 同法）。
- `:49-52` `audit` target 仅辅助打印 modinfo；真正的构建日志由 `logs/m1-build.log` 保存。
- 模块元数据只在 `xrdp_poc_probe_main.c:246-250` 声明（`MODULE_LICENSE("GPL")`、AUTHOR/DESCRIPTION/VERSION、`MODULE_SOFTDEP("pre: bcm_support_probe bdmf_probe")`）；stubs 不再重复声明，避免 modinfo 重复 license。

### 3.2 10 个专有符号桩（`port/xrdp/xrdp_poc_stubs.c`）

| 符号 | 行为 | 位置 |
|---|---|---|
| `bgw_tx_hdelay_us`, `bgw_txd`, `bgw_txs` | 三个 int，初值 0 | `:25-27` |
| `bgw_txhold()` | 立即返回 0 | `:29` |
| `bgw_txd_complete()` | 空实现 | `:34` |
| `rdpa_wan_speed_get()` | 返回 `rdpa_speed_1g` | `:40` |
| `rdpa_is_epon_ae_mode()` | 返回 0（wired POC 不走 EPON AE） | `:45` |
| `rdpa_port_vport_to_rdpa_if()` | 返回 `rdpa_if_none`（M2 再实现真实映射） | `:51` |
| `rdpa_cpu_rx_dump_packet()` | 空实现（原型见 `vendor/broadcom-sdk/rdp/drivers/rdpa_gpl/include/rdpa_cpu.h:534-535`） | `:57` |
| `g_rdd_trace` | `uint32_t = 0`（原定义在被排除的 `rdd_shell.c:69`） | `:64` |

闭包对外 66 个未定义符号经裁剪与 10 桩后降为 55 个（§6）；`USE_BDMF_SHELL`/`CONFIG_DHD_RUNNER` 宏保护分支消失后，不再需要 DHD/shell 相关符号。桩文件包含顺序要求 `<bdmf_interface.h>` 在 `<rdpa_cpu.h>` 之前，否则 `bdmf_sysb` 类型不可见。

## 4. 只读 probe 设计（`xrdp_poc_probe_main.c`）

- 参数：`xrdp_readback`（`:63-65`），默认 `-1` = auto，`0` = 完全不动 XRDP 寄存器，`1` = 强制回读（仍受 mapping 与 BPCM 上电门控保护）。
- `probe_pll_and_freq()`（`:74`）：`ReadBPCMRegister(PMB_ADDR_RDPPLL, 0x0b/0x11/0x12)` 原始值与返回码；`get_rdp_freq(&freq)`（`:87`）并打印 MHz。
- `probe_xrdp_bpcm()`（`:91`）：`PMB_ADDR_XRDP` 的 capabilities（word 1）、sr_control（word 10）、最多 16 个 zone 的 `16 + 4*i` 控制字；记录 `PWR_ON_STATE=BIT(26)`、`PWR_OFF_STATE=BIT(25)`（`:37-43`）。
- `probe_reserves()`（`:147`）：按 `fpm_pool`、`rnr_tbls`、`cfe_rdp` 调用 `BcmMemReserveGetByName()`，只打印 ret/va/size，不解引用。
- `probe_xrdp_map()`（`:154`）：打印 `XRDP_IDX=5`、`XRDP_PHYS_BASE=0x82000000`、`XRDP_SIZE=0xE51000` 与 `bcm_io_block_address[5]`；来源 `vendor/broadcom-sdk/shared/opensource/include/bcm963xx/6858_map_part.h:51,132-133,422-450`。
- `probe_rnr_readback()`（`:199-218`）：仅当 `xrdp_hw_ready_for_readback()`（`:165-197`）为真时，读取 4 组 × 4 core 的 `RNR_REGS +0x0/+0x30`（组 0 偏移 `0x280000`、组步长 `0x100000`、core 步长 `0x1000`；寄存器宏见 `XRDP_AG.h:15723,15735`）。
- 安全门控（`:165-197`）：`xrdp_readback!=0`；auto 还需 `symbol_get(bcm_pmc_xrdp_init)` 成功；`bcm_io_block_address[5]` 非空；XRDP capabilities 读取成功；所有 BPCM zone 均 `PWR_ON_STATE`。任一不满足只打印原因并跳过 RNR，绝不访问未上电的 XRDP。
- 不调用 `rdd_data_structures_init()`、不调用 `bcm_pmc_xrdp_init()`、不调用任何写寄存器辅助函数；`exit`（`:238`）只 `pr_info`。因此本地加载模块不会改变 CFE/原厂已初始化硬件状态。

## 5. 构建复现与日志审计

### 5.1 命令

```sh
# 仅首次或闭包/补丁变动后需要重新生成 gen-src/
python3 /home/enthlinn/BGW320/port/xrdp/gen-src.py
KDIR=/home/enthlinn/BGW320/immortalwrt/build_dir/target-aarch64_cortex-a53_musl/linux-bcm6858_generic/linux-6.18.69
CC=/home/enthlinn/BGW320/immortalwrt/staging_dir/toolchain-aarch64_cortex-a53_gcc-15.3.0_musl/bin/aarch64-openwrt-linux-musl-
STAGING=/home/enthlinn/BGW320/immortalwrt/staging_dir/target-aarch64_cortex-a53_musl
make -j8 -C $KDIR M=/home/enthlinn/BGW320/port/xrdp ARCH=arm64 \
  CROSS_COMPILE=$CC STAGING_DIR=$STAGING modules
```

- 最终日志：`port/xrdp/logs/m1-build.log:2373` `MODPOST Module.symvers`、`:2374` 唯一警告 `missing MODULE_DESCRIPTION()`、`:2380` `BUILD_EXIT=0`；`CC [M]` 共 112 条，`warning:` 共 189 行。
- 使用 `aarch64-openwrt-linux-musl-` 前缀与 `STAGING_DIR` 是为与内核实际构建编译器一致；若改用 `aarch64-openwrt-linux-` 且不设 `STAGING_DIR`，会出现 `compiler differs` 与 112 条环境变量警告（同版本工具链，产物 hash 相同）。
### 5.2 警告说明

- 189 条均为 vendor 源码/头的告警，不含编译错误：`FIELD_GET` 重定义 96、`type qualifiers ignored` 67、函数指针类型 cast 8、enum conversion 4，以及 missing-prototypes/unused-function 等。
- `missing MODULE_DESCRIPTION()` 是内核配置 `CONFIG_MODULE_STRIPPED=y`（`$KDIR/.config:717`）造成：`include/linux/moduleparam.h:32` 的 `MODULE_INFO_STRIP` 将 `MODULE_DESCRIPTION`/`AUTHOR`/`VERSION` 置空（`module.h:245`），modpost 仍发出提示。因此 `modinfo` 只显示 `license`、`depends`、`softdep`、`name`、`vermagic`、`parm`，不显示 description/author/version；这不是源码漏宏，也不影响加载。

## 6. nm / readelf 审计（详见 `port/xrdp/logs/m1-audit.log`）

- ELF 头：`ELF64`、`REL (Relocatable file)`、`AArch64`；含正常 `.text/.rodata/.data/.bss/.modinfo`；未生成 `__versions`（内核 `CONFIG_MODVERSIONS=n`）。
- `modinfo`：`license: GPL`；`depends: bcm_support_probe,bdmf_probe`；`softdep: pre: bcm_support_probe bdmf_probe`；`vermagic: 6.18.69 SMP mod_unload aarch64`；`parm: xrdp_readback:int`。
- 未定义符号 55 个，提供者分类：**kernel 32 / support 13 / bdmf 10 / UNKNOWN 0**。
  - support 13：`BcmMemReserveGetByName`, `ReadBPCMRegister`, `bcm_io_block_address`, `bcm_io_blocks`, `dev_kfree_skb_thread`, `fkb_free`, `g_board_size_power_of_2`, `gbpm_alloc_mult_buf`, `gbpm_free_buf`, `get_rdp_freq`, `log2_32`, `rdp_dummy_dev`, `xrdp_virt2phys`。
  - bdmf 10：`bdmf_alloc`, `bdmf_global_trace_level`, `bdmf_print`, `bdmf_session_print`, `bdmf_strerror`, `bdmf_trace`, `bdmfmon_cmd_add`, `bdmfmon_dir_add`, `bdmfmon_dir_find`, `sysb_recycle_to_feed_cb`。
  - kernel 32：常规内核导出（如 `_printk`、`dma_alloc_attrs`、`dma_map_page_attrs`、`kmalloc_caches`、`memcpy`、`readl` 相关等）。
- 专有/闭源未定义检查：`nm -u | grep -E '^(rdpa_|bgw_|g_rdd_trace|rdp_drv_|ag_drv_|drv_)'` 返回 `NONE`。
- 本地桩定义 10 个均在模块中可见（§3.2）；模块导出 23 个 `EXPORT_SYMBOL`（`port/xrdp/Module.symvers`，均为 GPL 闭包自带导出：`rdp_cpu_ring_*`、`rdp_databuf_*`、`drv_fpm_*`、`rdp_packet_dump`、`xrdp_rnr_profiling_*` 等）。
- provider 真实导出校验：从已存在的 `port/support/bcm_support_probe.ko` 与 `port/bdmf/bdmf_probe.ko` 的 `nm -g --defined-only` 核对全部 23 个导入，结果 `PROVIDER_MISSING=NONE`。

## 7. 受控上板验证（2026-12-22 已执行，结果见 §10）

前置条件（lead m00179 决策）：等待 p64 相关板测结束；使用专用 6.18 内存启动镜像，默认不加载 `rdpa_core_probe`、`bcm_enet`、`dhd`，保留 `bcm_support_probe`/`bdmf_probe` 与内核基础；仅 2 号机、零 eMMC 写入。步骤：

1. 确认当前 6.18 内核未加载 `rdpa_core_probe.ko`（避免重复符号/初始化）。
2. `insmod bcm_support_probe.ko`、`insmod bdmf_probe.ko`（或确认已加载）；再 `insmod xrdp_poc_probe.ko`（`softdep` 只对 modprobe 生效，insmod 必须手动按序）。
3. 采集 `dmesg | grep xrdp_poc`，预期至少看到 `xrdp_poc: m1-... loaded`、`RDPPLL ... ch01_cfg/decndiv/decpdiv`、`get_rdp_freq ... MHz`、XRDP BPCM capabilities/sr_control/zone 状态、三个 reserve 的 ret/va/size、`XRDP idx=5 ... phys=0x82000000 ... size=0xe51000`。
4. 若需 RNR 回读：当前老 `bcm_support_probe.ko` 无 `bcm_pmc_xrdp_init`，auto 会打印 `auto: bcm_pmc_xrdp_init not exported ... skipping`；须先重建 support 使 XRDP BPCM 上电并导出该符号（另行批准），或确认 CFE/前级已使所有 zone `PWR_ON` 后用 `xrdp_readback=1`；否则不会触发 RNR `readl()`。
5. 验收：insmod 返回 0、无 panic/oops、日志符合预期、`rmmod xrdp_poc_probe` 干净；不要求本次 M1 写任何 XRDP/PMBM 配置寄存器。

## 8. 只读 dump 清单（后续 4.1.51/6.18 板端参考，未执行）

完整方法见 `port/xrdp/POC-PLAN.md:92-97`；所有命令只在板上输出到 `/tmp` 或回传主机保存，严禁 eMMC 写入、严禁写寄存器。

- **A. 基础只读快照**：`uname -a`；`dmesg`（grep rdpa/xrdp/runner/fpm/pmc）；`lsmod`；`cat /proc/devices`；`cat /proc/iomem`；`cat /proc/device-tree/reserved-memory/*`（或反编译 DTB）；`cat /proc/meminfo`。
- **B. BDMF shell 只读命令**（若 4.1 固件有 bdmf shell 客户端）：从 `/proc/devices` 找 `bdmf_shell` 主设备号，在 `/tmp` 建节点，仅执行读：`driver/cpur sar [ring_id]`、`driver/rdd ptl`/`ptal`/`ptil`/`pte`/`ptae`、`misc mr <addr> <words>`、`misc rmd`/`rsmd`；读 cpu 对象 `tc_to_rxq`/`rxq_cfg` 与 system 配置。**禁用** `misc mw`、`cras`、`sft/srt`、`sem`、`connect`、`mw` 等任何写/改状态命令。
- **C. 无 shell 时**：仅在确认 `CONFIG_STRICT_DEVMEM` 允许时，用只读 `/dev/mem` 或只读 probe 映射已知地址（XRDP 基址 `0x82000000..+0xE51000`、PMBM `0x80280000+0xc0` 步长、UBUS decode 窗口）；只用 GPL AG 头偏移，禁止盲扫未映射区域。
- **D. 对照重点**：4.1 最终 dpi_params（mtu/headroom/bcmsw_tag/port map/xfi/bbh_id_gbe_wan/runner_freq/fpm_buf_size/IPTV/ARL）、reason→TC、TC→RXQ、`rxq_cfg` ring 大小/数量/中断、XRDP 硬件 revision（GPL 头无此寄存器宏）、PLL/PMBM 实际值、LPORT/INTR 路由（queue0..31 phys 160..191、LPORT INTR 60/58 需确认）、端口 SA/DA miss 与 BBH/XLMAC/QM/FPM 实际状态、4.1 模块加载顺序。

## 9. 风险与待 lead 决策

- **support 重建**：若要看到 RNR 回读，需要在允许的窗口重建 `port/support/bcm_support_probe.ko`（当前 `bcm_gbpm.c:418-422` 会调用 `bcm_pmc_xrdp_init()`，但已安装 .ko 无该导出）。本任务未改 support、未重建、未在板上加载。
- **M2 数据面初始化**：`rdd_data_structures_init()`/`data_path_init()` 会写 UBUS/PMBM/QM/BBH/FPM/RNR/Runner 固件，与 CFE/4.1 已有状态幂等性未验证，仍留作 M2 并在受控内存启动镜像上验证。
- **许可证**：108 个 GPL/DUAL 源码与 10 个桩均以 `MODULE_LICENSE("GPL")` 分发；`data_path_init.h` 仍只在编译期从 vendor 树引用（选项 A），未复制进交付目录，后续分发需保留该边界。
- **板测窗口**：需 lead 确认 p64 结束后、专用 6.18 镜像（不加载 `rdpa_core_probe`/`bcm_enet`/`dhd`）与 2 号机零 eMMC 流程；当前仅完成离线产物与审计，未进行任何板端执行。

## 10. 2026-12-22 受控上板结果（M5 m5-xrdp-board，PASS）

- **镜像**：`/mnt/c/tftproot/k618p66xrdp2.elf`（43,425,800 B，sha256 `0ffe81cd04bb972a830d7c68bb9755efc64ad6bedf4e3616ec87b97cbff683ef`），DTB `k618p66xrdp2.dtb`（7,665 B，sha256 `621fdcc94c82684f4c4a5bf59a97e72b30a73cd6d732ca8e8219a3e54f63cf15`，与 p65 同），由 `port/owrt-test/repack_p66xrdp.py` 基于 p65 ELF 重打包；已复制到 `port/owrt-test/k618p66xrdp2.{elf,dtb}`。TFTP 内存启动，零 eMMC 写入，未加载 `dhd`/`bcm_enet`/`rdpa_core_probe`，自动加载相关驱动仅 `bcm_support_probe`+`bdmf_probe`；启动至 `root@ImmortalWrt:~#`，`uname -r=6.18.69`。
- **模块**：板端 `/lib/modules/6.18.69/xrdp_poc_probe.ko` 5,720,000 B，sha256 `57a9efa0e8ba7cf71d925abce412c3c87f5a205e4fce5eeafae8be232141c5b2`（与离线产物一致）。`insmod` 返回 `INSMOD_RC=0`。
- **dmesg 探针输出**：`xrdp_poc: m1-2026-12-22 loaded (kernel 6.18.69, gcc 15.3.0)`；`RDPPLL dev=0x3 ch01_cfg=0x80018002(ret=0) decndiv=0x00000028(ret=0) decpdiv=0x02010001(ret=0)`；`get_rdp_freq ret=0 rdp_freq=1000 MHz`；`XRDP(0x10c) BPCM capabilities=0x00000b03 zones=3`、`sr_control=0xffffffff(ret=0)`；`zone0/1/2 ctrl=0x2c001000 pwr_on=1 pwr_off=0`；`reserve fpm_pool ret=0 va=ffff000038000000 size=134217728 (0x8000000)`、`rnr_tbls ret=0 va=ffff000037800000 size=8388608 (0x800000)`、`cfe_rdp ret=0 va=ffff000001000000 size=50331648 (0x3000000)`；`XRDP idx=5 phys=0x82000000(map=0x82000000) size=0xe51000 virt=0xffff800084000000 expect_phys=0x82000000`；`failing symbol_get of non-GPLONLY symbol bcm_pmc_xrdp_init.` → `auto: bcm_pmc_xrdp_init not exported by loaded support; skipping XRDP RNR readback`；`read-only probe complete (RNR readback skipped)`。
- **卸载与健康**：`rmmod xrdp_poc_probe` 返回 `RMMOD_RC=0`，dmesg 打印 `xrdp_poc: unloaded (no hardware state was changed)`；`lsmod` 恢复只剩 `bcm_support_probe`/`bdmf_probe`；`/proc/interrupts` 仅 `arch_timer`、`serial` 与 IPIs，`Err: 0`；dmesg 无 Oops/BUG/WARNING/Call trace（唯一 `panic` 字样来自 boot cmdline `panic=10`）。板已 `hap.py off`（AFTER off OK，192.168.1.254 closed，ping FAIL）。
- **关键排障记录（重打包踩坑）**：最初 `k618p66xrdp.elf` 在 CFE `Resetting eMMC to idle state NOW` 后无任何 kernel 输出；p65 控制启动正常。根因是重打包脚本把新 cpio 结尾（payload offset 41,509,244）至 payload 末尾（43,421,704）全部清零，抹掉了 payload offset 42,147,168 的 `__initramfs_size` 以及其后的 `.data..percpu`/`.data`（约 98KB 非零初始化数据），内核在 earlycon 前挂死。修正：只替换 `[10576732, new_cpio_end)`，新 cpio 30,932,440 B + 512 对齐 pad = 30,932,480 B，写 `__initramfs_size=30,932,480`（offset 42147168），**保留该字段之后全部 kernel 字节**。该教训适用于后续任何 initramfs 重打包/隔离镜像。
- **证据文件**（`port/owrt-test/logs/`）：`board-p66xrdp2.log`（67,573 B，sha256 `9b5f64e7...`）、`board-p66xrdp2-m1.txt`（sha256 `f089b872...`）、`board-p66xrdp2-m1-rmmod.txt`（sha256 `a4b712fd...`）、`p66xrdp2-evidence.sha256`。
- **结论与遗留**：M1 只读探测通过，CFE/前级已把 XRDP 三 zone 上电（`pwr_on=1`），无需 `bcm_pmc_xrdp_init` 即可确认映射与保留内存；RNR 回读仍需 `bcm_pmc_xrdp_init` 导出（当前 `bcm_support_probe.ko` 未导出，属预期）。下一步 M2：基于该受控镜像环境实现并验证最小 XRDP 数据面初始化（`rdd_data_structures_init()`/`data_path_init()` 的幂等性与硬件写入范围需逐项审查）。
