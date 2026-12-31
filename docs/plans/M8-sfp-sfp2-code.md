# M8 SFP-2 实现记录（p195 / p195off：SFP+ 笼 AE_10_10 link bring-up）

> **p199（SFP-3 P1，PON RX 数据面）实现记录见 `docs/plans/M8-sfp-sfp3-p199-code.md`。**

日期：2026-12-31。写域：`port/support/`、`port/xrdp/`、`port/owrt-test/`、`docs/plans/`。未上板、未动 M9/DP4（p194/p194m）产物、未改 eMMC/串口/TFTP。

## 1. 结论与产物

- 按 `M8-sfp-design.md` 路线 C2 的 **SFP-2 最小 AE link bring-up**：只做 SFP 笼（WAN_TOP/EPON_TOP/XPCSRX + PMI + 安全门禁），不碰 LAN lport/XLMAC/BBH/flow/RNR，不建 netdev。
- 默认 `pon_mode=off`（p190/p192 语义等价，AE 路径零寄存器写入）；显式 `pon_mode=ae10 pon_laser=1` 才执行 AE_10_10 序列（10.3125G）。
- 修复 p193 的 init 自动扫描 dmesg 缺失：`bcm_support_probe` 新增 15s 延迟只读重扫（原因见 §5）。

| 产物 | 大小 | sha256 | md5 |
|---|---|---|---|
| `port/owrt-test/k618p195.elf` | 43,425,800 B | `83d4d6578125d2e8ee2dfea16b19767f68c4a514cb1b5335fea91839feda0c21` | `584d558116807ec626e68305778a98c7` |
| `port/owrt-test/k618p195.dtb` | 7,661 B | `910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5` | `3e9ecab17c3cfdecfec12f151f0342bc` |
| `port/owrt-test/k618p195off.elf` | 43,425,800 B | `935a2874086e08fa615894b17b73107e6718e64115c63c8438d9f70f58703fb1` | `486f5caf950afc767b76494916667d3e` |
| `port/owrt-test/k618p195off.dtb` | 7,661 B | `910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5` | `3e9ecab17c3cfdecfec12f151f0342bc` |
| `port/xrdp/xrdp_m3_probe.p195.ko` | 1,683,408 B | `d64e5bf26580b0e716735a060b55f0366040457678cc73fc997b25e46d026ae7` | — |
| `port/support/bcm_support_probe.p195.ko` | 189,688 B | `f988dcf8d1da292c0f2ddef7adbadb187d94a4171b6d762a15216e5feb1e5a40` | — |

- 打包：base `k618p190.elf`（sha `9ebb1735…a66f`，p190 LAN overlay/params 不变），DTB = `k618p190.dtb`（sha `910816d4…29c5`，与 `k618p192.dtb` 相同），嵌入 `xrdp_m3_probe.p195.ko` + `bcm_support_probe.p195.ko`（sha `f988dcf8…e5a40`）+ `bcm_lport_phys.p191.ko`（sha `ab17a5c4…ba4a`），替换 `etc/modules.d/60-xrdp-m3`；archive 801 entries（800 real），raw=28,783,304 / padded=28,783,616，slack=2,786,820；p190-p194 全部原样（脚本 EXPECT 校验通过）；构建/打包日志 `port/owrt-test/p195-build.txt`，编译日志 `port/xrdp/logs/m3-build-p195.log`。
- 编译：`xrdp_m3_probe.ko` 未 strip 6,769,952 B，`BUILD_RC=0`、主文件 warning=0、modpost 无 unresolved（仅既有 `missing MODULE_DESCRIPTION`）；`nm -u` 151 行 vs p192 149 行，新增仅 `sfp_ae_setup` 与 `strcmp`。
- strip：`aarch64-openwrt-linux-musl-strip --strip-debug`。支持模块编译：`MO=port/support/sfp2-build`（`CHMODULES` 源树 `modules.order` 临时移开）；xrdp：`MO=port/xrdp/m3-build-p195 XRDP_BUILD_M3=1`。

## 2. 模块参数与触发（`port/xrdp/xrdp_m3_probe_main.c`）

- 版本串 `XRD_M3_VERSION = "m3-2026-12-31-p195"`（L101）。
- `pon_mode`（charp，0444，默认 `"off"`，L376-378）：
  `off`=零写 no-op；`ae10`=AE_10_10 10.3125G 对称；`ae1`=EPON_1G/AE_1_1；其它字符串 → `sfp_ae: invalid pon_mode` + `-EINVAL`。
- `pon_laser`（int，0444，默认 `0`，L379-381）：仅 `=1` 才授权写 GPIO59 TX enable 与 `WAN_TOP.MISC_3.LASER_OE`；`!=1` 时直接 `-EPERM`（eye-safety 门禁）。
- 触发：`xrdp_m3_sfp_ae_maybe()`（L11196-11209）在 `case 2` 成功（`stage2 power/reset complete`，L11634）与 `case 3` `run_stage3()` 成功之后（`if (netdev_mode) xrdp_m3_debugfs_init();` 之后，L11646）各调用一次；返回码只打印，绝不阻断 LAN/WiFi/stage3 成败。`pon_mode=off` 在 helper 首行即返回（不调用 `sfp_ae_setup`，无任何 AE 访问）。
- 调参：`insmod xrdp_m3_probe.ko ... pon_mode=ae10 pon_laser=1` 或 overlay `60-xrdp-m3`（p195 行尾已加）。

## 3. 安全门禁与序列（`port/support/sfp_ae.c`，879 行，导出 `sfp_ae_setup`）

### 3.1 门禁（顺序执行，任一失败即返回、不写 AE 寄存器）
1. `pon_mode` 非法 → `-EINVAL`（`sfp_ae: invalid pon_mode='…' (expect off|ae10|ae1)`）。
2. `pon_laser != 1` → `-EPERM`（`sfp_ae: pon_mode=… but pon_laser=… (!=1): refusing AE bring-up (eye-safety authorization required)`）。
3. `ae_present()`（L326-341）：`ioremap(0xff800500, 0x80)` 读 GPIO mmio `+0x20+0x20+0x04`（即 `+0x44`）→ word1；**GPIO32 = word1 bit0，raw 1 = 不在位**（active-low MOD_ABS）；GPIO49 = word1 bit17（SigDet，仅打印）。读失败 `-ENOMEM/-EIO`；不在位 `-ENODEV`（`sfp_ae: SFP absent (GPIO32 raw=1); refusing AE bring-up`）。
4. 可选信息性 EEPROM 快照：`sfp_eeprom_snapshot()`（`sfp_i2c_bb.c` 导出，只读）打印 byte0/2/8；失败只打印 `EEPROM snapshot unavailable`，**不阻断**（显式 `pon_mode=ae10` 为权威）。
5. 注意：**不要求** `lport_ports` 含 bit4（SFP 笼不经 lport）；不改 LAN 的 lport/xrdp 数据面。

### 3.2 写序列（`sfp_ae_setup` → `ae_sequence()`，L602 起）
物理块：`WAN_TOP=0x80144000`、`EPON_TOP=0x80140000`、`XPCSRX=0x80143000`；只读 `SERDES_STATUS=WAN_TOP+0x94`、`XPCSRX.RX_STATUS=+0x48`、`INT_STAT=+0x04`、`FRAMER_STATE=+0x5c`。写前快照 13 个 WAN_TOP 寄存器（`RESCAL_CFG/MISC_0..3/PLL_CTL/PRAM_CTL/TOD_0/FORCE_LBE/OSR_CTRL/NGPON_RX_CTL/NGPON_TX_CTL/TEN_G_GBOX`，`ae_wan_snap[]` L282-289）与 `EPON_TOP 0x04/0x10`；写前打印 `sfp_ae: before …`。

1. **GPIO59 TX enable**（`BpGetPonTxEnGpio()`，BGW320 BP `0x3b`=GPIO59_AH；仅当 `pon_laser=1` 且 `pon_laser` 门禁已过）：`bcm_gpio_get_dir/get_data` 记录旧值 → `set_dir(1)` + `set_data(1)`（active-low BP 处理），打印 before/after；**GPIO17/63 未触碰**（记录在日志）。BP 获取失败则跳过并告警。
2. WAN_TOP 基本面：`FORCE_LBE(0x9c)=1`；`RESCAL_CFG(0x34)=0x8000` 并轮询 `RESCAL_STATUS0(0x38) bit26`（50ms）；`NGPON_RX_CTL(0xbc)` 读改写清 `RXEN bit1`；`NGPON_TX_CTL(0xcc)` 读改写清 `TXEN bit0`，`ae1` 时清 `TEN_G_GBOX(0xd4) bit4`；随后复位/释能：`MISC_0(0x40)=0`、`MISC_1(0x44)=0`、`MISC_2(0x48)=0`、`MISC_3(0x4c)=mem_reb`（仅保留原位 bit0）、`PLL_CTL(0x50)=0`、`PRAM_CTL(0x58)=0`、`PLL_CTL=0x105`；`MISC_2` 先写 upper（`ae10`：`AE_2P5_CLK bit24`；`ae1`：`bit24 | 7<<RX_OSR(20) | 7<<TX_OSR(12)`），再**逐个释放** active-low 复位 bits 5,4,3,2,1（`rst_order={5,4,3,2,1}`，读改写 `|=`，每步 `usleep_range(100,200)`）；之后 `MISC_0` 清 bit11 `EPON_RX_WIDTH_2G`（已是 0 的读改写）。
3. `MISC_3(0x4c)=MEM_REB|(ae10 ? WAN_IF_SEL_HS(bit5)|LASER_MODE_EPON10G(1)<<2 : LASER_MODE_EPON1G(0)<<2)`（即 `ae10` 0x24、`ae1` 0x01；LASER_OE bit7 直到末尾才置，若失败则从未置）。
4. `OSR_CTRL(0xb0)=0x2`（6858 偏移，非 6856 的 0xb8）。
5. **PMI 表**（Clause-45 bridge：`PMI_LP_0..3`/`0x5c..0x68` 4222 帧，`PMI_LP3_ACK/ERR` bit16/17，轮询 2000×5us）：`ae10_ops` 26 条（对称 10G、单 PLL0、N=10.3125G：`AMS_PLL_CTRL_8=0xcce1/mask 0xfff3`、`OSR_MODE_CTRL=0xc000`、`PLL_SELECT=0`、`TX_PI_LMM=0`、CDR/AFE/TX 尾表）；`ae1_ops` 25 条（6856 1G 表：`AMS_PLL_CTRL_8=0xcc80`、`OSR_MODE_CTRL=0xc077`、`TX_DRIVER=0`）。每条写前读旧值入 undo（`AE_MAX_PMI_UNDO=48`，mask 语义：读写旧值、按 mask 合并、写回；对 PMI 寄存器 mask 1=改）。
6. 等 PLL0 lock：`ae_wait_pll_lock()` 要求 `PMI 0xd128 & 0x300 == 0x100` **且** `SERDES_STATUS bit0=1`（超时 50ms 打印 `PLL0 lock timeout pmi_pll=… SERDES_STATUS=…`）。
7. `ae_finish_lane()`：`PMI 0xd081(LANE_DP_RESET)=0x0002`；`0xd0a0(TX_FED_CTRL_0)=0x0000/mask 0x00c0`；`0xd010(DSC_SM_CTRL_0)=0x0200`；RX PI spacing（`0xd004 RX_PI_CTL` 先 `0x0800` 后按读回相位收敛 `0x4401/0x4001` + `0x0200` + `0x2401/0x2001`，最后清 `0x7800`）；读 `0xd01a(CDR_STATUS)`/`0xd01e(CDR_INTEG)` 打印；`SIGDET_CTRL_1..3`（`0xd0c1..0xd0c3`）按 `sigdet_ops[]` 写（`CDR_CTRL_0/2`、`SIGDET_CTRL_1=1` 等）。
8. 仅 `ae1`：`TOD_0(0x6c)=0x08` 再 `0x00`（6856 1G 表的 T-CONT 步进）；`ae10` 不写（保留 4.19 golden）。
9. `EPON_TOP.RESET(0x04)=0x71`；`EPON_TOP.CONTROL(0x10)=0x3`（`ae10`，CTL_10G_DS|CTL_10G_US）或 `0x0`（`ae1`）。
10. `pon_laser=1` 时：`FORCE_LBE(0x9c)=0`，`MISC_3 |= LASER_OE(bit7)`（读改写）；随后 `usleep_range(1000,1500)`。

### 3.3 判据、回滚、日志
- 成功判据（代码 L850-856）：`ret==0 && (SERDES_STATUS & 0x7d)==0x7d`（PLL0_LOCK|RX_CLK_VLD|TX_CLK_VLD|RX_LOCK|ENERGY_DET|SIG_DET，4.19 观测 0x7d）`&& !PMI_ERR(bit8) && (XPCSRX.RX_STATUS & 0x20 CWLOCK) && !(RX_STATUS & 0x40 CWLOSS)`。
- 任何 `rc!=0`：**回滚**（best effort）PMI undo（逆序）→ WAN_TOP 13 个快照值 → `EPON_TOP 0x04/0x10` → GPIO59 旧 dir/data（若已改），再打印 `sfp_ae: rollback …`；失败的写回不阻止已成功的回滚步骤（逐项检查返回值仅用于日志/继续尝试）。
- 统一前缀 `sfp_ae:` 打印：`mode=… pon_laser=… GPIO32_raw=… GPIO49_sigdet=… present=…`；`before/after/rollback` 行（WAN_TOP 0x40/0x44/0x48/0x4c/0x50/0x6c/0x94/0xb0/0xbc/0xcc/0xd4；EPON_TOP 0x00/0x04/0x10；XPCSRX 0x04/0x48/0x5c）；`after SERDES_STATUS=%08x ok_bits=%u/6(PLL0=… RXCLK=… TXCLK=… RX_LOCK=… ENERGY=… SIGDET=… PMI_ERR=…) PLL0_CAL=%#x XPCSRX_RX_STATUS=%#x CWLOCK=… CWLOSS=… XPCSRX_INT_STAT=%#x`；成功 `sfp_ae: bring-up OK rc=0 …` 或失败 `sfp_ae: bring-up FAILED rc=…; rolling back (best effort)`；外层 `xrdp_m3: p195 SFP AE request …` / `… done rc=%d (LAN/WiFi continue regardless)`。
- 返回值：`0` 成功/off；`-EINVAL` 参数错；`-EPERM` 未授权 laser；`-ENODEV` 无 SFP；`-EIO` PLL/判据失败；`-ENOMEM` ioremap 失败。

## 4. 写域清单

| 文件 | 变更 |
|---|---|
| `port/support/sfp_ae.c`（新增 879 行） | `sfp_ae_setup()` + 上述序列/门禁/回滚/日志；不导出其他符号；`EXPORT_SYMBOL(sfp_ae_setup)`（非 GPL，供 xrdp 模块） |
| `port/support/sfp_i2c_bb.c`（+74 行，656 行） | `unordered include` 增 `workqueue/jiffies/minmax`；新增 `sfp_eeprom_snapshot()`（L582-600，导出 `EXPORT_SYMBOL_GPL`，mutex 内 `sfp_do_scan`，只读）；`sfp_rescan_work_fn()` + `DECLARE_DELAYED_WORK`（L608-618），`sfp_scan_init()` 末尾 `if (sfp_scan) schedule_delayed_work(..., 15000ms)`（L653） |
| `port/support/Makefile` | `bcm_support_probe-y += sfp_ae.o`（1 行） |
| `port/support/Module.symvers` | 由 `sfp2-build/Module.symvers` 同步（78 行，新增 `sfp_ae_setup`、`sfp_eeprom_snapshot` 等；旧 73 行已备份 `/tmp/support_Module.symvers.bak`） |
| `port/xrdp/xrdp_m3_probe_main.c` | 版本 p195；L375-381 参数；L11196-11209 helper；L11634/L11646 两处调用（case2/case3） |
| `port/owrt-test/p195_overlay/etc/modules.d/60-xrdp-m3`（新） | p190 内容 + `pon_mode=ae10 pon_laser=1`（只加在 `xrdp_m3_probe` 行尾；`bcm_lport_phys` 行未加） |
| `port/owrt-test/p195off_overlay/etc/modules.d/60-xrdp-m3`（新） | p190 内容 + `pon_mode=off pon_laser=0` |
| `port/owrt-test/p195_build.py`（新） | 双镜像打包校验（EXPECT 覆盖 p187..p194/p195 源与 ko；KEY_KEEP 逐一断言保留条目 raw 一致；嵌入内容回读） |
| 产物 | `k618p195.elf/.dtb`、`k618p195off.elf/.dtb`、`p195-build.txt`、`xrdp_m3_probe.p195.ko`、`bcm_support_probe.p195.ko`、`m3-build-p195/`、`sfp2-build/` |

未改动：`port/support/bcm_gbpm.c`、`port/support/bcm_support_probe.p193.ko`、`port/support/bcm_support_probe.ko`、`port/xrdp/xrdp_m3_probe.p192/.p194.ko`、`port/owrt-test/k618p190..p194*`、p190/p192m/p194/p194m overlay、`60-xrdp-m3`（base 内）。p195 不包含 DP4 p194 的 `recycle_rings=1 ring34=0 feed_entries=2048`（base 为 p190 参数）。

## 5. p193 `sfp_scan=1` 无 dmesg 输出的原因与修复

- 原因：**`bcm_gbpm_init()` 里确实调用了 `sfp_scan_init()`**（`port/support/bcm_gbpm.c:473`），且 `sfp_scan` 默认 `1`（`sfp_i2c_bb.c`），p193 上 init 扫描在 `bcm_support_probe` 加载时（启动早期、WiFi 用户态/`wifi-autostart` 之前）已执行；但早期打印的 `pr_info("sfp: …")` 在 `CONFIG_LOG_BUF_SHIFT=17`（128 KiB 内核日志环）下被后续大量启动日志挤出，故用户 `dmesg | grep sfp` 在板子起来很久后看不到 `sfp:` 行；`cat /proc/sfp_eeprom` 会现扫（`sfp_scan` 参数未坏，`/proc` 手动扫描的总线/引脚顺序已证实成功：`eeprom_ok=1`，SCL23/SDA24）。
- 修复（p195）：`sfp_scan_init()` 在 `sfp_scan!=0` 时额外排一个 **15s 延迟 work**（`schedule_delayed_work(&sfp_rescan_work, msecs_to_jiffies(15000))`）：到点重跑同一只读 `sfp_do_scan()`，打印 `sfp: delayed 15s auto-scan report follows` + 完整 `sfp_report()`（SFP：present/EEPROM dump/…），从而在用户登录后 `dmesg` 稳定可见。仍为只读（同 `sfp_do_scan`，绝无 EEPROM 写）；`sfp_scan=0` 时不排 work；无模块卸载清理（`bcm_support_probe` 本板不 rmmod）。`sfp_eeprom_snapshot()` 供 `sfp_ae.c` 复用同一扫描（不新建 I2C 路径）。

## 6. 构建/打包步骤（复现）

```sh
KDIR=/home/enthlinn/BGW320/immortalwrt/build_dir/target-aarch64_cortex-a53_musl/linux-bcm6858_generic/linux-6.18.69
CROSS=/home/enthlinn/BGW320/immortalwrt/staging_dir/toolchain-aarch64_cortex-a53_gcc-15.3.0_musl/bin/aarch64-openwrt-linux-musl-
STAGING_DIR=/home/enthlinn/BGW320/immortalwrt/staging_dir/target-aarch64_cortex-a53_musl
# 1) support（独立 MO 目录，构建前移开源树 modules.order，完后恢复）
mv port/support/modules.order /tmp/support_modules.order.bak
make -j8 -C $KDIR M=$PWD/port/support ARCH=arm64 CROSS_COMPILE=$CROSS STAGING_DIR=$STAGING_DIR MO=$PWD/port/support/sfp2-build modules
mv /tmp/support_modules.order.bak port/support/modules.order
cp port/support/Module.symvers /tmp/support_Module.symvers.bak
cp port/support/sfp2-build/Module.symvers port/support/Module.symvers
cp port/support/sfp2-build/bcm_support_probe.ko port/support/bcm_support_probe.p195.ko
${CROSS}strip --strip-debug port/support/bcm_support_probe.p195.ko
# 2) xrdp（MO=m3-build-p195；需 support Module.symvers 已含 sfp_ae_setup）
make -j8 -C $KDIR M=$PWD/port/xrdp MO=$PWD/port/xrdp/m3-build-p195 XRDP_BUILD_M3=1 ARCH=arm64 CROSS_COMPILE=$CROSS STAGING_DIR=$STAGING_DIR modules > port/xrdp/logs/m3-build-p195.log 2>&1
cp port/xrdp/m3-build-p195/xrdp_m3_probe.ko port/xrdp/xrdp_m3_probe.p195.ko; $CROSSstrip --strip-debug port/xrdp/xrdp_m3_probe.p195.ko
# 3) 打包
python3 port/owrt-test/p195_build.py > port/owrt-test/p195-build.txt
```

## 7. 板测（由 lead/板测代理执行；本代理未上板）

使用 `k618p195.elf`（或对照 `k618p195off.elf`）与 `k618p195.dtb`（与 p190/p192 同）。冷启 p195（`pon_mode=ae10 pon_laser=1`）后预期：
1. `dmesg | grep -E 'xrdp_m3: p195 SFP AE|sfp_ae:|sfp:'`：
   - 约 15s 出现 `sfp: delayed 15s auto-scan report follows` + `sfp: …` 重扫报告（`present=… eeprom=OK byte8=0x04` 等）；
   - PON 初始化（stage2 后先一次、stage3 后一次）出现 `xrdp_m3: p195 SFP AE request pon_mode=ae10 pon_laser=1`、`sfp_ae: mode=ae10 pon_laser=1 GPIO32_raw=0 GPIO49_sigdet=… present=1`、`sfp_ae: EEPROM byte0=03 byte2=21 byte8=04`、`sfp_ae: GPIO59 TXEN before dir=… data=… -> set dir=1 data=1`、`sfp_ae: sequence start (AE_10_10 … ops=26)`、`after SERDES_STATUS=0000007d … XPCSRX_RX_STATUS=… CWLOCK=1 CWLOSS=0`、`sfp_ae: bring-up OK rc=0 …`、`xrdp_m3: p195 SFP AE done rc=0`；
   - 若失败看 `sfp_ae: bring-up FAILED rc=…` + `rollback` 行（保留全部 before/after/rollback 值供 SFP-2b 排查）。
2. **判据**：`sfp_ae: bring-up OK rc=0` 且 `SERDES_STATUS=0x7d` 6 位全 1、`XPCSRX.RX_STATUS bit5(CWLOCK)=1 & bit6(CWLOSS)=0`；同时 Windows 侧 `if27`（X520-2 #2，10Gbps 设置）应显示链路上升（`Up 10 Gbps`/`Connected`）——对端为 SFP 10GBASE-CU 无源 DAC 1.5m（`XP-DG10-1.5m`，byte0=03/byte1=04/byte2=21/byte8=04，指示 10G DAC），与 X520-2 10G 兼容。
3. p195off 对照：应无 `sfp_ae:` 行（除 off no-op 不打印，仅 `xrdp_m3: p195 SFP AE done rc=0`），`before/after` 均不出现，LAN/WiFi 与 p190 相同；用于排除 AE 写入副作用。
4. 失败回退：本次 SFP-2 不建 netdev、不改 LAN/BBH/RNR；AE 失败或异常不影响 `m3lan*`/WiFi；断电/换 p190 即恢复。

## 8. 风险与已知限制

1. **PMI 表来源**：`ae10_ops` 由 6856 `eagle_epon10g_asym_pre_lock_ops` 去掉 PLL1 步骤推导（6858 与 6856 同 Eagle/同 PMD 家族，但硅版本/BCM6858A0 可能有差异）；`OSR_CTRL` 6858 用 0xb0（6856 为 0xb8，未实际验证 0xb0 写值，取自 4.1.45 RU `WAN_TOP_SERDES_OVERSAMPLE_CTRL`）。若 link 不 up 优先比对 before/after 的 `0xb0`、`MISC_2/MISC_3`、`PMI PLL` 读回与 4.1.45 板端 dump。
2. **`MISC_2` bit 位序**：释放序列（bits1..5 顺序 + `ae10` 的 bit24 / `ae1` 的 0x700000/0x7000 模式位）由 6856 `serdes_init` 反推；若 4.19 日志/4.1.45 源码显示顺序/位不同，仅改 `ae_sequence()` 中对应读改写，不影响门禁/回滚。
3. **XPCSRX 判据**：CWLOCK/CWLOSS 直接读 `0x80143048` bit5/6；4.1.45 成功态 `RX_STATUS=0x20` 与其一致；若 XPCS 未使能（`EPON_TOP.CONTROL` 0x3 足够 4.19 成功），则看 `FRAMER_STATE`/`INT_STAT`。
4. **GPIO59**：`BpGetPonTxEnGpio()` 返回 GPIO59_AH，`bcm_gpio_set_data` 的 active-low 极性由 BP 提供（`BP_ACTIVE_LOW` 0x8000）；若硬件实际为高有效未在 p193 I2C 路径验证（I2C 只用 23/24），失败日志会打印 before/after dir/data，可按实际模块 TX_DISABLE 极性修正 `gpio_data` 或仅动 MISC3.LASER_OE。
5. **DAC 与 X520**：无源 DAC 10G 于 10.3125G 无 FEC，双方应自动协商；若 Windows 强制 1G 或 X520 端口配置 `FEC`/`EEE` 需在 Windows 侧确认 10G 全双工自动；若 SFP+ DAC 模块被 Intel 驱动误判（非 Intel 编码），可能需要在 Windows 侧改 `Advanced EEE`/关闭 FEC 或使用 `ethtool -s if27 advertise 10000baseCR`（Windows 无 ethtool，需网卡属性/注册表），不属板侧。
6. **p195 未含 DP4**：若板测需同时验证 DP4（ring17/18/recycle）用 p194/p194m；p195 与 DP4 可后续合并（p196）。
7. **日志量**：每次 AE 调用 `before/after` + 序列/PMI 不加逐条 PMI 打印（仅错误），约 20 行；两次调用（case2/case3）约 40 行，不挤占 dmesg（128 KiB）。
8. **`sfp_eeprom_snapshot` 在 `sfp_ae` 内调用**会在 `present` 检查后额外做一次完整 I2C 扫描（约 2 条总线 × 256B，约数十 ms），只读；若位时序受 GPIO/中断干扰仅影响信息性日志。

## 9. 下一步（不在本次范围）

- SFP-2 板测（lead/board）→ 若 link up，进入 SFP-3（RX：先只读/环回观察 XPCS/BBH_PON/RNR/BPM，不写 flow）与 SFP-4（TX+netdev，6856 式 FPM→RNR core1 Q7 路径或最小直写 DMA0/SDMA0），需与 `M8-sfp-design.md` §5 的 C2 路线合并；SFP-3 需先确认 6858 BBH_PON 窗口（0x80170000/0x80172000）在 xrdp 映射中隔离且不破坏 LAN core0 的 `wan_map_ok` 逻辑。
- 需要用户确认：Windows `if27` 当前速率设置（10 Gbps 自动/手动）、DAC 是否支持 10G（已读 byte8=0x04 指示 10G，但 EEPROM 非标准编码时仍以链路为准）、是否允许把 `pon_laser=1` 作为默认 p195 参数（当前只写入 overlay `pon_mode=ae10 pon_laser=1`）。

## 10. SFP-2b（p196）：XPCS 全 0 根因、XIF/XPCSRX/XPCSTX 初始化、判定时机、日志与 DIAG 修复

### 10.1 p195 首测结果（`docs/plans/M8-sfp-sfp2-results.md`）与两个根因

- p195 首个 AE10 尝试失败 `rc=-5`（`EPON_TOP.RESET=0x71` 已写、`after WAN_TOP[0x94]=0x7d` 已达成），但 `sfp_ae_setup()` 的判定用的是 `ae_sequence()` 第 6 步（PMI 表后、lane bring-up/EPON reset/LASER_OE 之前）保存的 `sts`（p195 日志 `mid=0x43`）。**根因 A = 判定取中间态**：0x7d 需在步骤 7–10 全部写完后才出现；`ae_wait_pll_lock()` 也不应要求 `SERDES_STATUS` 位，只需 PMI PLL0 锁（`EAGLE_PLL_CAL_STATUS` bits[9:8]=0x100）。
- p195 的 `XPCSRX(0x80143000)` 读 `[0x00]/[0x04]/[0x0c]/[0x10]/[0x48]/[0x5c]` 全 0、`XPCSTX(0x80143800)` 未动、`if27` 仍 Disconnected。**根因 B = 没有做 4.1.45 的 XIF/XPCSRX/XPCSTX 初始化**：
  - 4.1.45 `epon/impl2/Xif.c:1003-1050` `XifInitXpcsRx()` 第一步就是 `ag_drv_xpcsrx_rx_rst_set(1)`，即写 **`XPCSRX_RX_RST(0x80143000+0x00) bit0 = CFGXPCSRXCLK161RSTN = 1`** 释放 XPCS 161 MHz 时钟/复位；随后最多 100×10 ms 轮询 `XPCSRX_RAM_ECC_INT_STAT(0x108) bit4 INTRXIDLERAMINITDONE`，再写 `RX_FRAMER_CTL(+0x0c)=0x94`（`frmren|frmrebdvlden|frmrspulken`）、`RX_FEC_CTL(+0x10)=0x14`（`fecbypas|fecfailblksh0`）并清 `RX_INT_STAT(+0x04)`。p195 从未写 `RX_RST`，read 全 0 与“块仍在复位/未使能”一致；4.19 成功快照里 `RX_STATUS=0x20`（CWLOCK）、`FRAMER_STATE=0x06`、`RX_INT_STAT=0x20` 是初始化后的值。
  - 4.1.45 `Xif.c:1300-1375` `XifInit()`（XIF `0x80142800`）：`XIF_CTL(+0x00)=0x4080`（`xifdtportrstn|cfgpmcrxencrc8chk`）→ 轮询 `XIFNOTRDY`(bit8)=0 → `XIF_MAC_MODE(+0x154)=0x2`（`cfgennogntxmt` bit1）→ `XIF_CTL=0x24083`（`+cfgenp2p|secrxrstn|pmcrxrstn`）→ `XIF_XPN_OVERSIZE_THRESH(+0x68)=0x2710` → `XIF_SEC_CTL(+0x15c) |= bits 3,1` → 清 `XIF_INT_STATUS(+0x04)` bits0..7 → `XifInitXpcsRx()`；10G 时再 `XifInitXpcsTx()`（`Xif.c:1203-1265`）：`XPCSTX_TX_CONTROL(+0x00)=0x2`（只 `dtportrstn`）→ 轮询 `PCSTXNOTRDY`(bit3)=0 → `XPCSTX_TX_CONTROL=0x4263`（`rstn|dtportrstn|entxscrb125|entxout125|enlsralways125|lsrtristateen125`，`lsrenacthi125=0` 即 ActiveLow）→ `XPCSTX_TX_MAC_MODE(+0x48)=0x2`；最后 `XIF_CTL=0x240f3`（再释放 `sectxrstn|pmctxrstn|xpntxrstn`）与 `XIF_PMCTX_CTL(+0x158) |= bit0 cfgennegtimeabort`。
  - 6858 地址/字段核对：`EPON_XIF_AG.c:4587`=0x80142800、`EPON_XPCSRX_AG.c:7871`=0x80143000、`EPON_XPCSTX_AG.c:2177`=0x80143800（`sdk-build-41/.../BCM6858A0/ru_gen/`）；字段偏移取自同目录 `EPON_EPON_AG.h`（`XIF_CTL_REG_OFFSET=0x0`、`XIF_INT_STATUS=0x4`、`XIF_XPN_OVERSIZE_THRESH=0x68`、`XIF_MAC_MODE=0x154`、`XIF_PMCTX_CTL=0x158`、`XIF_SEC_CTL=0x15c`；`XPCSRX_RX_RST=0x0`、`RX_INT_STAT=0x4`、`RX_FRAMER_CTL=0xc`、`RX_FEC_CTL=0x10`、`RX_RAM_ECC_INT_STAT=0x108`；`XPCSTX_TX_CONTROL=0x0`、`TX_MAC_MODE=0x48`）。4.19 成功态（`work/ae19/evidence/patchAB/03-A-lifstat.txt`）：`SERDES_STATUS=0x7d`、`EPON_TOP.RESET=0x71`、`CONTROL=0x3`、`MISC_2=0x0100003e`、`MISC_3=0xa4`、`XPCSRX RX_STATUS=0x20`、`XPCSTX TX_CONTROL=0x4263`、`TX_MAC_MODE=2`、`XIF_CTL=0x24083`（脚本/判据 `work/v22.11/work/base-tree/usr/lib/bgw/ae-tools/ae10-test.sh`）。

### 10.2 p196 改动（写域与行号）

1. `port/support/sfp_ae.c`（p195 879 行 → p196 1148 行）：
   - 新增块地址/偏移/位定义：`AE_XIF_PHYS=0x80142800`/`AE_XPCSTX_PHYS=0x80143800`（L86/L88）、`AE_XIF_*`/`AE_XPCSRX_*`/`AE_XPCSTX_*` offsets+bits；`struct ae_dev` 增 `xif`/`xpcstx`；快照表 `ae_xif_snap[]`/`ae_xpcsrx_snap[]`/`ae_xpcstx_snap[]`（L373 起）；`ae_dump()` 扩为打印 `XPCSRX[0x00..0x108]`、`XPCSTX[0x00]/[0x48]`、`XIF[0x00]/[0x154]/[0x15c]`。
   - 新增 `ae_wait_bits()`（L685）与 `ae_init_xif_xpcs_10g()`（L724，仅 `ae10` 路径调用，L922）：按 10.1 的 4.1.45 序列写 XIF → XPCSRX → XPCSTX → 最终 XIF；每步超时（100×10 ms）返回失败；不写 PMD 私有寄存器。
   - `ae_wait_pll_lock()`（L781）：只要求 PMI PLL0 锁（`EAGLE_PLL_CAL_STATUS` bits[9:8]=0x100），不再用 `SERDES_STATUS` 位提前判负。
   - `sfp_ae_setup()`（L941）：ioremap/快照/回滚均覆盖 XIF/XPCSRX/XPCSTX；`ae_sequence()` 返回后先 `msleep(20)` 轮询最多 50 次 `WAN_TOP[0x94]` 至 `(v & 0x7d)==0x7d && !(v & 0x100)`、再轮询最多 50 次 `XPCSRX_RX_STATUS(0x48)` 至 `CWLOCK=1 & CWLOSS=0`，然后才 `after` dump 与判定（L1052-1105，`verdict(mid=..)` L1083）；失败回滚除 WAN_TOP/EPON_TOP/GPIO59 外同时恢复 XIF/XPCSRX/XPCSTX 快照（L1113-1118）。
   - 日志级别：`before`/`after`/`rollback` dump（`ae_dump`）、mode/门禁、GPIO59 before/after、sequence start、`verdict`、`bring-up OK`、FAILED/restore 均为 `pr_warn`（console `loglevel=4` 可见）；EEPROM `sfp_ae: EEPROM ...` 保留 `pr_info`；序列内部 `RESCAL`/`CDR` 等 `pr_info` 仅在 loglevel≥7 出现。`XIF/XPCSRX/XPCSTX init done`（L771）为 `pr_warn`。
   - `pon_mode=off`（默认）仍在最前面直接 return 0：零 ioremap/零寄存器写/零日志（p192 等价）。`pon_mode=ae1` 保持 p195 最小序列（**不**做 XIF/XPCS 初始化，日志 `sequence start (... no XPCS init (1G not expanded))`，本版本不预期 1G link up）。
2. `port/xrdp/xrdp_m3_probe_main.c`：
   - `XRD_M3_VERSION` → `m3-2026-12-31-p196`（L101）；
   - DIAG tx 刷屏：两处每帧调用改为 `if (tx_diag && diag)`（L2174、L2713），打印点改 `pr_info_ratelimited`（L7032）；`diag=0`（p196 overlay）时任何每帧 TX 都不会打印，显式 `diag=1 diag_tx_path` 仍可输出（限频）；
   - 触发次数：p195 在 case2 与 case3 各调一次 `xrdp_m3_sfp_ae_maybe()`；p196 只在 case3 `run_stage3()` 成功后调用一次（L11645-11648），避免对已 up 的 AE 再跑一遍复位序列；
   - 结果日志 `xrdp_m3: p195/p196 SFP AE request/done`（info）。
3. `port/owrt-test/p196_overlay`、`p196off_overlay`、`p196_build.py`（新文件；不改 p195 产物）：p196 overlay 参数同 p195（`pon_mode=ae10 pon_laser=1`，`diag=0`，p190 LAN 参数，无 DP4 的 `recycle_rings/ring34`）；p196off overlay `pon_mode=off pon_laser=0`。

### 10.3 构建与产物（本代理未上板）

- support：同 p195 命令（`MO=port/support/sfp2-build`，临时移 `modules.order`），`BUILD_RC=0`，仅既有 `sfp_ae_setup` 无原型/`MODULE_DESCRIPTION` 警告；strip 后 `port/support/bcm_support_probe.p196.ko` **192,976 B sha256 `ad410df06d11803201be05b8d0f7d296c83135bd0cf645fdab63a519b604f29b`**；`Module.symvers` 仍 78 行（新增 2 符号不变）。
- xrdp：`MO=port/xrdp/m3-build-p196 XRDP_BUILD_M3=1`，`BUILD_RC=0`，仅既有 SDK/access_macros 警告，无 unresolved；strip 后 `port/xrdp/xrdp_m3_probe.p196.ko` **1,683,512 B sha256 `0c2519a927c81e01fb5c98eaeaffa6d38ad4e4a31be28d44157c82f3cfd7308c`**（`nm -u` 151 行；`parmtype=pon_mode:charp`、`parmtype=pon_laser:int`、版本串 `m3-2026-12-31-p196`）。
- 打包（`python3 port/owrt-test/p196_build.py > port/owrt-test/p196-build.txt`，RC=0，输出见 `port/owrt-test/p196-build.txt`）：
  - `port/owrt-test/k618p196.elf` 43,425,800 B **md5 `42b329f3a10c5d57137d4412c0ee609c` sha256 `39220c5829b9c7dd1fe166b12ecd072259e0a9060d57ef54ef6ded342326c5e6`**；`k618p196.dtb` 7,661 B sha256 `910816d4...29c5`（=p190 dtb）。
  - `port/owrt-test/k618p196off.elf` 43,425,800 B **md5 `adf6ef0a06a39bd6c7670ea7926f2b27` sha256 `8cbef9a6778f2005f660882f6331c46476d9af4c56df91338c76b5e56d8fbab2`**；`k618p196off.dtb` 同上 sha。
  - slack 2,783,236 B；base p190/p191..p195/p194m 均经 EXPECT 校验未变；`KEY_KEEP`（02_network/firewall/dhcp/rc.local/50-dhd/dhd.ko/wifi-autostart.sh 等）raw-identical。

### 10.4 板测判据（p196）

1. 冷启 p196（`pon_mode=ae10 pon_laser=1`）后 `dmesg | grep -E 'sfp_ae|sfp:|SFP AE'`（全部 `pr_warn` 行 `loglevel=4` 可见）：
   - `xrdp_m3: p195/p196 SFP AE request pon_mode=ae10 pon_laser=1` → `sfp_ae: mode=ae10 ... present=1` → `sfp_ae: before ...` → `xrdp_m3: p196` 版本 → `sequence start (AE_10_10 symmetric-10G=1, ops=26, +XIF/XPCSRX/XPCSTX)`；
   - 期望 `sfp_ae: XIF/XPCSRX/XPCSTX init done XIF[0x00]=000240f3 XIF[0x154]=00000002 XPCSRX[0x00]=00000001 [0x0c]=00000094 [0x108]=00000010 XPCSTX[0x00]=00004263 [0x48]=00000002`（`XIF[0x00]` 最终 0x240f3；`[0x108]` 含 bit4；`XPCSTX[0x00]` 0x4263）；
   - `after` dump 应见 `WAN_TOP[0x94]=0000007d`、`XPCSRX[0x48]=00000020`（或 CWLOCK=1/CWLOSS=0 的等价位组合）、`XPCSTX[0x00]=00004263 [0x48]=00000002`、`XIF[0x00]=000240f3`；
   - `sfp_ae: verdict(mid=00000043) SERDES_STATUS=0000007d ok_bits=6/6 ... PLL0_CAL=00000100 ... CWLOCK=1 CWLOSS=0` → `sfp_ae: bring-up OK rc=0 mode=ae10 laser_oe=1 ...` → `xrdp_m3: p195/p196 SFP AE done rc=0`；
   - 若失败：`sfp_ae: bring-up FAILED rc=...; rolling back` + `after`/`rollback` dump 保留全部 raw 值；`XIF_NOTRDY poll timeout`/`XPCSRX_IDLERAM_INIT poll timeout`/`XPCSTX_NOTRDY poll timeout` 直接指出 4.1.45 序列中哪一步超时。
2. Windows 侧 `if27`（X520-2 10G 口，已确认 SFP 为 `XP-DG10-1.5m` 10GBASE-CU DAC）应为 `Up 10Gbps`（`Get-NetAdapter`/`ipconfig`）；`if27` 仍 Disconnected 时记录 `verdict(mid)`、`SERDES_STATUS`、`XPCSRX[0x48]`、`XIF[0x00]`、`XPCSTX[0x00]/[0x48]`、`EPON_TOP[0x04]/[0x10]`、`WAN_TOP[0x48]/[0x4c]` 供下一步（极性/OSR/PI/MISC_2 顺序）。
3. 回归：p196off（`pon_mode=off`）应**无任何 `sfp_ae:` 行**（含 `before/after`），`xrdp_m3: p195/p196 SFP AE request ... done` 可出现；`dmesg | grep 'DIAG tx'` 应为空（`diag=0`，验证 tx_diag 修复）；`m3lan*`/`wl*` 与 p190 相同（p196 只多一次 stage3 后的 AE 写序列）。

### 10.5 风险与限制

1. XIF/XPCSRX/XPCSTX 写序列按 4.1.45 `Xif.c` + 4.19 黄金值为准；若 6858 实际字段/时序不同，`after`/超时行会保留 raw 值，避免盲目重试。
2. `XIF_CTL` 最终值取 `0x240f3`（4.1.45 `XifInit` 在 10G 释放 `sectxrstn|pmctxrstn|xpntxrstn`）；4.19 快照记录的 0x24083 可能是同序列中间值（写于 `XifInitXpcsTx` 之前），若 link 不 up 可对比两值。
3. `XPCSTX_TX_CONTROL` `lsrenacthi125=0`（ActiveLow）取自 4.1.45 10G 初始化默认；若对端 X520 需要不同极性，保留 raw 值供对照。
4. `RX_INT_STAT` 清全 1 写 `0x7fffffff`（6858 bits0..30，bit31 reserved）；`XIF_INT_STATUS` 清 `0xff`（bits0..7）。`XIF_MAC_MODE`/`XPCSTX_TX_MAC_MODE` 按 4.1.45 setter 写单字段 `0x2`（无读改写副作用）。
5. 1G AE 路径未扩展 XIF/XPCS 初始化（lead 指示保守处理）；本次只针对 AE10 + 10GBASE-CU DAC；1G 若后续需要按 `XifInitXpcsRx` + 4.19 1G 成功对照另开。
6. 判定轮询最长各 1 s（`50×20 ms`），AE 成功时通常立即返回；只在 `ret==0` 时轮询；失败仍 rollback（含新快照）。
7. 序列只在 stage3 成功后调用一次（p195 调两次）；若 `stage=2` 或 stage3 失败，AE 不会初始化（LAN 已失败，优先看 LAN 错误）。
8. `pon_mode=ae1`：`ae_init_xif_xpcs_10g` 不调用；`XPCSRX/XIF` 仍 ioremap 并在 dump 中打印读值（只读），不改写。
9. 本次未合并 DP4（`recycle_rings=1 ring34=0 feed_entries=2048`）；p196 base 仍 p190（`ring34` 默认），与 p194m 独立。

## 11. SFP-2c（p197）：XPCSRX idle-RAM 超时根因与分阶段可逆实验

### 11.1 p196 `XPCSRX_IDLERAM_INIT` 超时根因（口径修订）

- **4.1.45 源码其实不把该超时当致命错误**：`bgw-cfe/work/sdk-build-41/bcmdrivers/broadcom/char/epon/impl2/Xif.c:1003-1050` `XifInitXpcsRx()` 在写 `XPCSRX_RX_RST(0x80143000+0x00) bit0=1` 后，最多 `100×10 ms` 轮询 `RX_RAM_ECC_INT_STAT(0x80143000+0x108) bit4 INTRXIDLERAMINITDONE`；超时只 `__logInfo("xpcs not ready yet after %d times check")` 然后**继续**写 `RX_FRAMER_CTL(+0x0c)=0x94`、`RX_FEC_CTL(+0x10)=0x14`、清 `RX_INT_STAT(+0x04)`，随后仍执行 `XifInitXpcsTx()`（`Xif.c:1203-1265`，ActiveLow 时 `TX_CONTROL=0x4263`、`TX_MAC_MODE=0x2`）与 `XIF_CTL=0x240f3`、`XIF_PMCTX_CTL |= cfgennegtimeabort`。
- **p196 的失误**：p196 的 `ae_init_xif_xpcs_10g()` 在 `ae_wait_bits(..., "XPCSRX_IDLERAM_INIT")` 返回 `-ETIMEDOUT` 时直接 `return ret`，跳过了 framer/FEC/清中断/XPCSTX 初始化/最终 `XIF_CTL=0x240f3`/PMCTX abort 全部后续。p196 板测 `XPCSRX[0x00]=1, [0x10]=0x90, [0x48]=0x10, XPCSTX[0x00]=0x808 (默认)` 与“只跑到 `RX_RST=1` 就早退”完全一致（`docs/plans/M8-sfp-sfp2-results.md`）。
- **4.19 `RESET=0x71` 口径修订**：4.1.45 4.19 内核 `kernel/linux-4.1/.config.old:2977` 未设 `CONFIG_EPON_CLOCK_TRANSPORT`，因此 4.1.45 序列从不配置 `CLK_PRG_SWCH`（`EPON_CLK_PRG_SWCH_ADDR_AG.c:232` base `0x80140800`，CFG `0x0` 的 `CFGPRGCLKSEL [31:29]` 默认 0=`epnClk125`、`DIVIDE [27:0]`，CFG2 `0x4` 的 `CFGPRGCLKDENOM [12:0]` 默认 `0x1000`；`NCO` base `0x80142000`）。所以 4.19 的 `EPON_TOP.RESET=0x71` 是 4.1.45 在 `CLOCK_TRANSPORT=n` 下的**自然结果**，但“0x71 对 6858+6.18 是否充分”没有被单独验证；p197 的 A–F 实验直接验证它。若 B/C/E 任一相位才使 idle-RAM done，则结论改为“时钟准备不足（CLKPRG/NCO/CLK_PRG_SWCH）”，最终序列必须保留该成功相位设置的复位释放位，并在文档中记录实测依据（见 11.4）。
- p196 板测 `XPCSRX[0x0c]`（framer）未写、`[0x10]=0x90`（硬件默认）、`[0x48]=0x10`；`XIF[0x00]=0x24083`（只到 `XifInit` 的 RX 阶段）、`[0x154]=2`、`[0x15c]=0x4a` 都说明 XIF 前半正常，没到 tail。

### 11.2 p197 分阶段可逆实验（`port/support/sfp_ae.c`）

写域：`port/support/sfp_ae.c`（新增 `AE_CLKPRG_PHYS 0x80140800/0x10`、`AE_CLKPRG_CFG/CFG2` 掩码、`AE_EPON_RESET_CLKPRG=0x08`/`NCO=0x04`、`AE_XPCSRX_INT_MSK=0x08`、`struct ae_dev.clkprg`；重写 `ae_init_xif_xpcs_10g()`）；`port/xrdp/xrdp_m3_probe_main.c` 仅版本串 `m3-2026-12-31-p197` 与 `xrdp_m3: p197 SFP AE ...` 两行；`port/owrt-test/p197_overlay`、`p197off_overlay`、`p197_build.py`、`p197-build.txt`（新增）；不改 `pon_mode/pon_laser` 语义、不改 LAN 数据面、不碰 XLMAC/BBH/flow、不写 PMD 私有寄存器。

实验表（`exps[]`；每相位先恢复基准：`XIF` 5 项、`XPCSRX` 4 项、`XPCSTX` 2 项、`CLKPRG` 2 项、`EPON_TOP.RESET/CONTROL`，再写 `CONTROL=3`、`RESET=<phase>`，等 settle，走 `ae_xif_pre_init`（`XIF_CTL 0x4080→poll→XIF_MAC_MODE 0x2→0x24083→OVERSIZE 0x2710→SEC_CTL bits3,1→清 INT 0xff`），再写 `RX_RST=1` 并 `100×10 ms` 轮询 `0x108 bit4`，每相位都打印 `sfp_ae: p197[<tag>] RESET=... CONTROL=... CLKPRG=.../... XIF[00,154,158,15c] XPCSRX[00,04,08,0c,10,48,5c,108] XPCSTX[00,48]`）：

| 相位 | RESET 写入 | 额外步骤 | 预期/判读 |
|---|---|---|---|
| A | `0x71`（bit6 XPCSRXRST_N/bit5 XPCSTX/bit4 XIF/bit1 LIF/bit0 EPN 释放；bit3 CLKPRG、bit2 NCO 仍 0） | **等 1 s** 后 XIF 前置 + RX_RST + 轮询 | 验证 4.1.45/4.19 成功态 `0x71` 是否只是时序问题 |
| B | `0x79`（+bit3 `CLKPRGRST_N`） | 20 ms | 验证 CLKPRG 块复位是否拦住 161 M 时钟 |
| C | `0x7d`（+bit2 `NCORST_N`） | 20 ms | 验证 NCO 复位 |
| D | `0x71` | 前置后先写 `XIF_CTL=0x240f3`，等 1 s，再 RX_RST+轮询 | 验证 XIF 全释放（`sectxrstn/pmctxrstn/xpntxrstn`）是否影响 XPCS 启动 |
| E | `0x71` | 先写 `CLK_PRG_SWCH.CFG`/`CFG2` 到 AG 默认（`CLKSEL=0,DIVIDE=0`；`DENOM=0x1000`），打印 old/new | 验证 `CLK_PRG_SWCH` 默认是否必要 |
| F | `0x71` | 前置 + RX_RST + 轮询 1 s；**超时也继续** tail（照 4.1.45 `XifInitXpcsRx` 语义） | 即使 idle-RAM 不置位，也完整跑 `XifInit` tail（framer/FEC/清 INT/XPCSTX `0x2→poll→0x4263`、`TX_MAC_MODE=2`、`XIF_CTL=0x240f3`、PMCTX abort） |

- 相位选择逻辑：A–E 任一相位 `RX_RAM_ECC_INT_STAT bit4=0x10` 即视为成功（打印 `p197[X] idle-RAM INIT DONE; running tail`），立即执行 4.1.45 tail（`RX_FRAMER_CTL=0x94`、`RX_FEC_CTL=0x14`、清 `XPCSRX_INT_STAT 0x7fffffff`、`XPCSTX 0x2→poll(超时继续)→0x4263`、`TX_MAC_MODE=2`、`XIF_CTL=0x240f3`、`PMCTX_CTL|=bit0`），再打印一次 `[tag]` after 快照并 `return 0`；A–E 全部超时则恢复基准、打印 `p197 all idle-RAM phases failed` 并返回 `-EIO`，**不执行 tail、不置 `AE_SERDES_STS_OK_MASK` 成功**。
- F 成功/提前完成：与 A–E 相同执行 tail；若 idle-RAM 仍超时，则 log 说明“继续 tail per 4.1.45”，执行 tail 后仍返回 0，由 `sfp_ae_setup()` 的 `settle/verdict`（`SERDES_STATUS(0x7d)&0x7d==0x7d && !PMI_ERR && XPCSRX.RX_STATUS bit5 CWLOCK && !bit6 CWLOSS`）决定最终 `bring-up OK` 或 rollback（rollback 恢复 `clkprg_snap[2]` + 原有 `WAN_TOP`/XIF/XPCS/XPCSTX/EPON/GPIO59` 完整回滚，包含 `XIF_PMCTX_CTL`/`XIF_SEC_CTL`/`CLKPRG`）。
- 除 F 外的 A–E 相位在成功时**保留该相位的 RESET/CONTROL/CLKPRG/XIF/XPCS/XPCSTX 状态**（不恢复）——p197 的最终“保留哪个复位位”由板测日志的 `[X] idle-RAM INIT DONE` 行决定；若 11.4 要求回到 `0x71`，需把 A–E 成功相位改为在保存记录后重新按 `0x71` 复跑，当前版本故意保留成功相位写入值以便在同一 boot 看 verdict/link。

### 11.3 构建与产物（本代理未上板）

- 构建环境：`KDIR=immortalwrt/build_dir/target-aarch64_cortex-a53_musl/linux-bcm6858_generic/linux-6.18.69`，`CROSS_COMPILE=/home/enthlinn/BGW320/immortalwrt/staging_dir/toolchain-aarch64_cortex-a53_gcc-15.3.0_musl/bin/aarch64-openwrt-linux-musl-`（相对路径在此 make 下找不到编译器，必须绝对路径）；support 在 `MO=port/support/sfp2-build` 构建，`BUILD_RC=0`（仅既有 `sfp_scan_init`/`sfp_ae_setup` 无原型与 `MODULE_DESCRIPTION` 警告）；xrdp 在 `MO=port/xrdp/m3-build-p197 XRDP_BUILD_M3=1` 构建，`XRDP_BUILD_RC=0`（`sfp_ae_setup` 由 `port/support/Module.symvers` 78 行解析）。
- **`port/support/bcm_support_probe.p197.ko`**：196,400 B，md5 `c8266ab18cd7dba8861eaa695c45ae2c`，sha256 `bc1533a2bd38b83f9c649079734354c195c61d8f6da98360563854127a14632a`。
- **`port/xrdp/xrdp_m3_probe.p197.ko`**：1,683,512 B，md5 `330e96e83871bf6fd9fe47d45dba53fa`，sha256 `cfd7e4b598e348054daf60db8c58af823ccbd88439d7946cfe9e27269458e9dc`（`nm -u` 151 行；`parmtype=pon_mode:charp`、`parmtype=pon_laser:int`；字符串含 `m3-2026-12-31-p197`、`xrdp_m3: p197 SFP AE request/done`）。
- 打包（`python3 port/owrt-test/p197_build.py > port/owrt-test/p197-build.txt`，RC=0）：base `k618p190.elf`（sha `9ebb1735…a66f`）+ DTB `k618p190.dtb`（sha `910816d4…29c5`）+ p197 两个 ko + `bcm_lport_phys.p191.ko`（sha `ab17a5c4…ba4a`）+ `p197_overlay`/`p197off_overlay` 的 `etc/modules.d/60-xrdp-m3`（p190 LAN 参数 + `pon_mode=ae10 pon_laser=1` / `pon_mode=off pon_laser=0`，`diag=0`，无 DP4 参数）。p190–p196/p194m 均经 EXPECT 校验未变（`p196_build.py` 已删去不存在的 p196 ko 期待，其他历史产物未动；仓库无 git）。
  - **`port/owrt-test/k618p197.elf`**：43,425,800 B，md5 `c4fec7460d82c4599b2002e7baeb6a97`，sha256 `98dd67478e623edc4330b34360679b81021977f6dfe82f0812211edab0e2d983`；overlay sha256 `c82fbf29…5a1`；slack 2,780,164 B。
  - **`port/owrt-test/k618p197off.elf`**：43,425,800 B，md5 `a1080f82b211809104f499255d30c8a1`，sha256 `379d33409c05334132f96f4998dee28336267cd4c73a1361db58f1fbd0df3fdd`；overlay sha256 `852e74a1…6df`。
  - `k618p197.dtb`/`k618p197off.dtb`：7,661 B，md5 `3e9ecab17c3cfdecfec12f151f0342bc`，sha256 `910816d4…29c5`（=p190 dtb）。
  - p197 相对 p196 仅改 `sfp_ae.c`（分阶段实验）与 `xrdp_m3_probe_main.c` 版本串 2 行；LAN/BBH/XLMAC/flow 未改。

### 11.4 板测预期与判据（p197）

1. 冷启 `k618p197.elf`（`pon_mode=ae10 pon_laser=1`），`dmesg | grep -E 'sfp_ae|p197|SFP AE'`（loglevel=4 均可见）应看到：
   - `xrdp_m3: p197 SFP AE request pon_mode=ae10 pon_laser=1` → `sfp_ae: mode=ae10 ... present=1`；
   - `sfp_ae: p197 staged XIF/XPCS experiments: A=0x71+1s B=0x79 C=0x7d D=0x240f3+1s E=CLKPRG F=continue-on-timeout; base RESET=... CONTROL=... CLKPRG=.../...`；
   - 前 5 个相位逐行 `sfp_ae: p197[A..E] ...`（每行含 `RESET/CONTROL/CLKPRG/ XIF[00,154,158,15c] XPCSRX[00,04,08,0c,10,48,5c,108] XPCSTX[00,48]`）；成功相位紧跟 `sfp_ae: p197[X] idle-RAM INIT DONE; running tail` 与该相位 tail 后第二行 `p197[X] ...`（`XPCSRX[0c]=0x94, [10]=0x14, [48]` 应见 CWLOCK 位 `0x20`；`XPCSTX[00]=0x4263, [48]=2`；`XIF[00]=0x240f3`）；若都超时则 `p197[F] idle-RAM timeout after 1s; continuing tail per 4.1.45 XifInitXpcsRx` → tail 行 → `sfp_ae: verdict ...`；
   - 最终 `verdict(mid=... ) SERDES_STATUS=...`、`bring-up OK rc=0 mode=ae10 laser_oe=1`（或 `FAILED` + rollback；
   - 判读要点：**哪个相位首次出现 idle-RAM done**、该相位 `CLKPRG` 值、`XIF[00]`/`[158]`/`XPCSTX` 是否达到 4.19 成功态；若 A 成功→4.1.45 序列 + 1 s settle 足够；B 成功→需保留 `RESET bit3`（`CLKPRGRST_N`）并说明 4.1.45 的 `0x71` 依赖了 CLK_PRG 已预释放/时序；C 成功→需 bit3+bit2；E 成功→需 `CLK_PRG_SWCH` 默认；F 成功→idle-RAM 位本身非必要，XIF/XPCS tail 与 XPCSTX 才是关键。
2. 对端 Windows `if27`（Intel X520-2 #2，10G DAC `XP-DG10-1.5m`）应 `Up 10Gbps`。若仍 Disconnected：保存 `dmesg` 的 `p197[...]` 全行（尤其 `XIF[00]`、`XIF[158]`、`XPCSTX[00]`、`XPCSRX[48]`）与 `verdict`，区分“idle-RAM 未 done 且 F tail 后仍无 CWLOCK”vs“CWLOCK 有但 X520 不 up（极性/编码/PI）”。
3. 对照 `k618p197off.elf`（`pon_mode=off`）：应无任何 `sfp_ae:` 行、`p197 SFP AE request/done` 为 `off` 直接返回；LAN/WiFi 行为与 p190/p196off 一致。
4. 安全性：p197 仍不写 PMD 私有寄存器（Eagle PMI 表沿用 4.1.45 已知值）；`pon_laser=1` 才写 GPIO59/`MISC_3` 激光位；任何失败由 `sfp_ae_setup()` 统一 rollback（本次新增 `clkprg_snap[2]`；实验相位内失败 restore baseline）；不碰 `lport/BBH/XLMAC`。

### 11.5 风险/限制

1. A–E 各相位分别在 1 s/20 ms settle 与 1 s idle-RAM 轮询，最坏 6+ 个 1 s 级等待（≈7–8 s）后才判定，仍在模块 init 可接受范围；`msleep` 在进程上下文（module init）调用安全。
2. B/C 相位会短暂修改 `EPON_TOP.RESET` bit3/bit2（CLKPRG/NCO 复位释放）；若该位在 6858 上还控制其它未映射子块，可能产生非预期副作用——已加 20 ms settle + 全过程可回滚，但属新增写操作，若板测出现总线异常/挂死，应回退到只跑 A/D/E/F 并记录（`exps[]` 删除 B/C 行即可）。
3. E 相位写 `CLK_PRG_SWCH`（`0x80140800`）；即使 4.1.45 未写，此处按 AG 默认值 `CLKSEL=0/DIVIDE=0` + `DENOM=0x1000` 是保守恢复默认而非切频；若 6858 上 CFG 复位值已非 0，打印的 old/new 会揭示，回滚会恢复 old。
4. `XIF_CTL=0x240f3`（tail）与 4.19 快照的 `0x24083` 差异仍保留：若 X520 不 up，需在后续版本对比只写 0x24083 的变体（当前先按 4.1.45 `XifInit` 全量 tail）。
5. `sfp_ae_setup()` 现有成功判据 `SERDES_STATUS==0x7d && RX_STATUS CWLOCK` 对 F 相位“tail 后 CWLOCK 仍未置位”会返回失败并回滚；若板测显示 F 的 `XPCSTX[00]=0x4263`/`XIF=0x240f3` 已达成但 CWLOCK 因 4.1.45 不同步进需更久，则下一步把 settle 从 50×20 ms 增大或在 verdict 前增加只读重试（不改写序列）。
6. p197 的 `support` 构建目录是临时 `port/support/sfp2-build`；原 `port/support/modules.order` 已备份为 `modules.order.bak`（p197 构建未依赖它）。`Module.symvers` 更新为 78 行（含 `sfp_eeprom_snapshot`/`sfp_ae_setup`），与 p195/p196 相同符号集。

## 12. SFP-2d（p198）：6858 10G gearbox 偏移/复位修复 + 4.1.45 XifInit 直跑

p197 板测结论是 `XIF_NOTRDY` 卡在 `0x24083`、`XPCSRX[0]=1`/`idle-RAM` 不 done。p198 的改动与设计依据如下（均只涉及 `port/support/sfp_ae.c` 与 `port/xrdp/xrdp_m3_probe_main.c` 版本串）。

### 12.1 根因一：6858 `TEN_G_GEARBOX` 是 `0x8014402c`，不是 6856 的 `0xd4`

- 6858 WAN_TOP 子块物理基址：`NGPON_GEARBOX=0x14..0x28`、`TEN_G_GEARBOX=0x2c`、`RESCAL=0x34`、`MISC=0x40`、`WAN_SERDES=0x50`、`PMI=0x5c`、`TOD=0x6c`、`SERDES_STATUS=0x94`、`FORCE_LBE=0x9c`、`TOP_OSR=0xb0`（`~bgw-cfe/work/sdk-build-41/bcmdrivers/broadcom/char/pon_drv/impl1/wan_top/impl2/ru_gen/10G_GEARBOX_AG.c:274-276` 与 `WAN_TOP_AG.h`；这些块基址均为 `0x80144000+offset`）。p195–p197 使用的 `AE_WAN_TEN_G_GBOX=0xd4`、`NGPON_RX_CTL=0xbc`、`NGPON_TX_CTL=0xcc` 都是 6856 偏移，在 6858 上是空地址（日志 `WAN_TOP ... [0xd4]` 恒 0），所以 10G gearbox 从未被释放。
- 4.1.45 `pon_drv_epon_init.c:490-505`（`#if defined(CONFIG_BCM96858)`）对 `EPON_10_10/AE_10_10/AE_10_1`：`TX_FIFO_OFF(bits[10:8])=0`、`TX_FIFO_OFF_LD(bit7)=0`、`TX2RX_LOOP_EN(bit6)=0`、`RX_DATA_END(bit5)=0`、`CLK_EN(bit4)=1`、`TX_GBOX_RSTN(bit3)=1`、`RX_GBOX_RSTN(bit2)=1`、`TX_CGEN_RSTN(bit1)=1`、`RX_CGEN_RSTN(bit0)=1` → 字段 `0x1f`。字段位来自 `WAN_TOP_AG.h:463-486`（`TX_FIFO_OFF` mask `0x700` shift 8 等）。
- p198 实现：`AE_WAN_TEN_G_GBOX=0x2c`、`AE_WAN_NGPON_GBX_0=0x14`、`AE_WAN_NGPON_GBX_1=0x24`（后两者只读诊断）；新增 `ae_gearbox_cfg()` 在 MISC_3 之后、OSR_CTRL 之前执行：AE10 先把 `bits[10:5]` 清零、再依次置 `CLK_EN`→`TX_GBOX_RSTN`→`RX_GBOX_RSTN`→`TX_CGEN_RSTN`→`RX_CGEN_RSTN`（最终 `& 0x7ff == 0x01f`，不改 `bits[31:11]`）；AE1 清 `0x7ff`。`ae_wan_snap`/`ae_dump`/`ae_xpcs_log` 同步打印 `[0x2c]`/`GBX[2c]`/`NGPON[14][24]`。删除对 `0xbc/0xcc/0xd4` 的所有写入；NGPON 只读观测、不写。

### 12.2 根因二：4.1.45 的 XifInit 对 NOTRDY/idle-RAM 超时是“告警继续”

- `epon/impl2/Xif.c:1270-1390`：`XifInit` 的 `XIF_NOTRDY` 超时仅打印 `XIF is not ready yet after %d times check`，继续写 `XIF_MAC_MODE`/`SEC_CTL`/清中断；`XifInitXpcsRx` 的 idle-RAM 位轮询 100×10 ms 超时同样只打印 `xpcs not ready yet after %d times check`，继续写 `RX_FRAMER_CTL(0x94)`/`RX_FEC_CTL(0x14)`/清 `RX_INT_STAT`；`XifInitXpcsTx` 的 `PCSTXNOTRDY` 超时也继续置 `pcstxrstn` 等。
- p196/p197 的 `ae_xif_pre_init()`/`ae_init_xif_xpcs_10g()` 把这两处超时当作致命错误直接 return/-ETIMEDOUT，因此从来看不到后面的 framer/FEC/TX 写入。p198 改为：`XIF_NOTRDY` 超时 `pr_warn` 后继续；`ae_init_xif_xpcs_10g()` 去掉 A–F 六相位，改为单相位 `X`：恢复 base → 写 `EPON CONTROL=0x3`/`RESET=0x71` → `msleep(20)` → XIF 前半 → 写 `XPCSRX_RX_RST=1` → 轮询 idle-RAM 1 s（超时告警继续）→ 写 tail；日志仍打前后 `sfp_ae: p198[X] ...`。
- `EPON_TOP.RESET=0x71`（bit0 EPN + bit4 XIF + bit5 XPCSTX + bit6 XPCSRX）保持与 4.19 成功快照一致，**未**释放 bit1 LIF / bit2 NCO / bit3 CLKPRG；依据：4.1.45 `CONFIG_EPON_CLOCK_TRANSPORT` 在调试构建配置中未启用（`busybox_2.30.1_bcm96858_hm4.1.45/kernel/linux-4.1/.config.old:2977-2981` 为注释 unspecified），此时 `EponTopInit` 不清零 `CLK_PRG_SWCH` 频分字段，复位后默认释放态即 `0x71`（见 `M8-sfp-sfp2b-results.md` §2.3 与 `M8-sfp-sfp2c-results.md` §1）。

### 12.3 Eagle PMI 表按 4.1.45 AE_10_10/6858 补齐

对照 `pon_drv_epon_init.c:600-745`（`CONFIG_BCM96858` 分支）核对 `ae10_ops[]` 与 `ae_finish_lane()`（p197 已含 `0xd081/0xd092/0xd0a0/0xd0a1/0xd010`，p198 按 4.1.45 补齐/修正如下）。注：源码中 `EAGLE_TX_FIR_CTRL` 宏名对应地址 `0xd0a1`（4.1.45 名 `AMS_TX_TX_CONTROL_1`）、`EAGLE_TX_FED_CTRL_0` 对应 `0xd0a0`，名称沿用历史不具语义，以下按寄存器地址列：

| 寄存器（代码常量） | p198 值/掩码 | 4.1.45 依据 |
|---|---|---|
| `0xd127` `EAGLE_PLL_CAL_CTL_7`（ae10_ops） | `0x0002/0x000f`（AE10 `tx_pll_mode=2`；AE1 表仍 `0x0005`） | `:657-662` |
| `0xd002` `EAGLE_CDR_CTRL_1`（ae10/ae1_ops） | `0x0690/0xffff`（掩码由 `0xff` 放宽到全 16 位） | `:650-652` |
| `0xd080` `EAGLE_OSR_MODE_CTRL`（ae10_ops） | `0xc000/0xffff`（AE10 TX/RX OSR=0） | `:635-641` |
| `0xd070` `EAGLE_TX_PI_CTRL_0`（ae10_ops） | `0x2003/0xffff` | `:644` |
| `0xd001` `EAGLE_CDR_CTRL_0` | `0x0005/0x7ff7` | `:647` |
| `0xd003` `EAGLE_CDR_CTRL_2` | `0x0030/0x1ff3` | `:652-657` |
| `0xd017` `EAGLE_DSC_SM_CTRL_7` / `0xd018` `_8` | `0x0000/0xffff` / `0x0010/0xcfff` | `:660-666` |
| `0xd0a1`（`EAGLE_TX_FIR_CTRL` 宏名）AMS_TX_TX_CONTROL_1（ae10_ops） | `0x007e/0x007e`（`tx_pon_mac_ctrl=7<<4 \| tx_sync_e_ctrl=7<<1`） | `:683-687` |
| `0xd092` `EAGLE_TX_DRIVER` AMS_RX_RX_CONTROL_2（ae10_ops） | `0x0007/0x0007`（`rx_pon_mac_ctrl=7`） | `:688-690` |
| `0xd0f4` `EAGLE_DIG_COM_TOP_USER_CTRL_0`（`ae_finish_lane`） | `0x2000/0x2000`（lane 复位释放前） | `:696` |
| `0xd081` `EAGLE_LANE_DP_RESET`（`ae_finish_lane`） | `0x0002/0x0002`（`ln_dp_s_rstb`） | `:700` |
| `0xd0a0`（`EAGLE_TX_FED_CTRL_0` 宏名）AMS_TX_TX_CONTROL_0（`ae_finish_lane`） | `0x0000/0x00c0` | `:720` |
| `0xd010`（`EAGLE_DSC_SM_CTRL_0` 宏名）`ignore_sigdet`（`ae_finish_lane`） | `0x0200/0x0200` | `:724` |

p198 以 4.1.45 读改写值/掩码为准，未新增 4.1.45 之外的 PMI 寄存器；`ae_finish_lane()` 在 `0xd010` 之后继续执行 `ae_rx_pi_spacing()`（`pon_drv_epon_init.c:727`）、CDR 状态读取与 sigdet 3 写（`pon_drv_serdes_util.c:366-376`，顺序沿用 p195–p197 实现）。

### 12.4 产物

- `port/support/bcm_support_probe.p198.ko`：195,656 B，md5 `476381c13ccbee99df76f0d7ab962796`，sha256 `ff01d1094b7bf98931fefb77ebbd2381f7a9adf04eb602ecf42320f2dbba50db`。
- `port/xrdp/xrdp_m3_probe.p198.ko`：1,683,512 B，md5 `d4ca5be051c803f973ec01fb362e1249`，sha256 `ae381c8c1b47ef29ace09405a12964cb2d92a37db931e4d69308cbe6540cb816`（版本 `m3-2026-12-31-p198`；参数 `pon_mode`/`pon_laser` 同 p195–p197；`nm -u` 151 行含 `sfp_ae_setup`/`strcmp`）。
- 打包（`python3 port/owrt-test/p198_build.py > port/owrt-test/p198-build.txt`，RC=0；base `k618p190.elf`，DTB `k618p190.dtb` sha `910816d4…29c5`，内嵌 p198 support/xrdp ko + `bcm_lport_phys.p191.ko`，overlay 参数同 p196：`stage=3 enable_writes=1 lport_ports=0x13 nd_lport_mask=0x13 phy_init=1 phy_poll=60 phy_poll_interval_ms=100 phy_wait_ms=30000 link_cfg=1 netdev_mode=1 diag=0 pon_mode=ae10 pon_laser=1`）：
  - `port/owrt-test/k618p198.elf`：43,425,800 B，md5 `12b9c37df1f3aa46998358bb810a4c0c`，sha256 `9eb78b16f404d64d7358943089c451e995b8cecbf28219ec2f75e22844d9a0e8`；slack 2,780,676 B。
  - `port/owrt-test/k618p198off.elf`：43,425,800 B，md5 `a358e12eafdf74521c91f6fae89300c2`，sha256 `71bf86c6e8bcc042e992789f328043ee519d7ef8ff35ac8a7ecffcc829bf2404`（`pon_mode=off pon_laser=0`，零寄存器写入/回退对照）。
  - `k618p198.dtb`/`k618p198off.dtb`：7,661 B，md5 `3e9ecab17c3cfdecfec12f151f0342bc`，sha256 `910816d4…29c5`。

### 12.5 板测预期（p198）

1. 冷启 `k618p198.elf`，`dmesg | grep -E 'sfp_ae|p198|SFP AE'`：
   - `xrdp_m3: p198 SFP AE request pon_mode=ae10 pon_laser=1` → `sfp_ae: mode=ae10 ... present=1`；
   - `sfp_ae: p198 direct 4.1.45 XifInit (idle-RAM/NOTRDY timeouts warn+continue); base RESET=... CONTROL=... CLKPRG=.../...`；
   - `WAN_TOP[...]` 行的 `[0x2c]` 应由旧值变为 `0x1f`（日志 `[0x2c]=0000001f`），`[0x14]/[0x24]` 只读保留原值；
   - `sfp_ae: p198[X] ...` 前后两行：`RESET=00000071 CONTROL=00000003 GBX[2c]=0000001f ... XIF[00]=000240f3 [154]=00000002 [15c]=0000004a ... XPCSRX[108]` 应出现 idle-RAM done 位（bit4=`0x10`）或至少 `XPCSTX[00]=0x4263`、`[48]=2`；若 idle-RAM 未 done，仍应继续看到 `p198[X] idle-RAM timeout after 1s; continuing tail per 4.1.45 XifInitXpcsRx` 与 tail 后的 `XPCSRX[0c]=0x94 [10]=0x14`；
   - 最终 `verdict ... SERDES_STATUS=...` 判据不变：`SERDES_STATUS & 0x7d == 0x7d` 且 `XPCSRX.RX_STATUS(0x48) bit5 (CWLOCK)` 置位且 `!CWLOSS`；成功 `bring-up OK rc=0 mode=ae10 laser_oe=1`，失败 `FAILED` 并 best-effort 回滚。
2. 对端 X520-2 `if27` 期望 `Up 10Gbps`；若仍 Disconnected，抓取 `sfp_ae:` 全段（尤其 `GBX[2c]`、`XIF[00]`、`XPCSRX[108]`、`[0c]`、`[48]`、`XPCSTX[00]`）判断下一层（XPCS PCS 未出 CWLOCK / 极性 / 编码 / PI / 对端速率）。
3. 对照 `k618p198off.elf`：无 `sfp_ae:` 行、`p198 SFP AE request ... off` 后直接 return；LAN/WiFi 与 p190 等价。

### 12.6 风险/回滚

- 新增写操作：`0x8014402c`（`0x1f`）、`0xd0f4`（`0x2000`），均在 `ae_undo[]`/WAN 快照覆盖内；失败时 `sfp_ae_setup()` rollback 恢复全部原值（含 EPON RESET/CONTROL、CLKPRG、WAN_TOP 以及 undo 表）。
- gearbox 释放后若 4.1.45 表仍有遗漏，可能表现为 PLL lock 成功但 XPCS idle-RAM/`XPCSTX_NOTRDY` 仍不 done——p198 日志会保留 `GBX[2c]=0x1f` 与全部 XPCS 快照，下一步按 4.1.45 `serdes_init` 逐段 diff（尤其 `0xd080/0xd081/0xd092/0xd0a0/0xd0a1` 与 `RESET bit2/bit3`）。
- 仍不触碰 PMD 私有寄存器、不写 `0xbc/0xcc/0xd4`（空地址）、不改 LAN/BBH/XLMAC/lport/流表；`pon_laser=1` 才写 GPIO59/激光相关位。
