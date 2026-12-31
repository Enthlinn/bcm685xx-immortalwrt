# SFP-1 实现与 p193 构建（只读 EEPROM 探测）

日期：2026-12-31
写域：`port/support/`、`port/owrt-test/`、`docs/plans/`
状态：代码、构建、打包、回读校验完成；**未上板、未写 eMMC、未改 p190/p191/p192 产物**。

## 1. 改动清单

| 文件 | 类型 | 说明 |
|---|---|---|
| `port/support/sfp_i2c_bb.c` | 新增（约 620 行） | SFP 笼 EEPROM 只读 GPIO bit-bang 探测；`/proc/sfp_eeprom`；`sfp_scan` 模块参数；在 `bcm_gbpm_init()` 末尾调用 |
| `port/support/Makefile` | +1 行 | `bcm_support_probe-y += sfp_i2c_bb.o`（紧随 `bcm_wan_serdes.o`） |
| `port/support/bcm_gbpm.c` | +8 行 | `bcm_gbpm_init()` 中 `gbpm_bind()` 之后调用 `sfp_scan_init()`（此时 `bcm_legacy_io_map_init()` 已完成） |
| `port/support/bcm_support_probe.p193.ko` | 新增产物 | 174,576 B，stripped-debug（与 p190 内嵌 ko 形态一致） |
| `port/owrt-test/p193_build.py` | 新增 | 以 p190 base + p193 support ko + p192 xrdp ko + p191 lport ko 打包 p193 |
| `port/owrt-test/k618p193.elf` | 新增产物 | 43,425,800 B |
| `port/owrt-test/k618p193.dtb` | 新增产物 | 7,661 B（= k618p190.dtb 原样拷贝） |
| `docs/plans/M8-sfp-sfp1-code.md` | 新增 | 本文件 |

未改动：`port/support/bcm_support_probe.ko`（旧 995,944 B 带 debug_info 文件保持原样）、`port/support/bcm_gbpm.o` 等旧 `.o`（本次用 `MO=port/support/sfp1-build` 独立构建目录）、`p190_overlay`、`etc/modules.d/60-xrdp-m3`、`40-bcm6858-drivers`、`k618p190/p191/p192.*`、M9 树。

## 2. 代码行为（`port/support/sfp_i2c_bb.c`）

### 2.1 触发与接口

- 模块参数：`sfp_scan`（int，0644，默认 `1`）。`bcm_support_probe` 加载时（`bcm_gbpm_init` 末尾）若 `sfp_scan != 0` 自动执行一次只读扫描，随后注册 `/proc/sfp_eeprom`（0444，`single_open`）。
- `cat /proc/sfp_eeprom` 会**再扫一次**（只读），结果既打印到 `dmesg`（每次探测日志 `sfp:` 前缀），也输出到读取者（同样 `sfp:` 前缀，格式与 init 一致）。
- 若要禁用自动扫描：在 `40-bcm6858-drivers` 的 `bcm_support_probe` 行尾加 `sfp_scan=0`（本次**未**改该文件）。`/proc/sfp_eeprom` 仍可手动触发扫描。
- 退出/卸载无清理路径（`bcm_support_probe` 无 `module_exit`，本板不 rmmod）。

### 2.2 引脚与门禁（严格只读）

- 先 `ioremap(0xff800500, 0x80)` 只读打印：
  - `GPIODir[0..3]`（+0x00..0x0c）、`GPIOio[0..3]`（+0x20..0x2c）；
  - pinmux shell 寄存器 `TestPortBlockDataMSB`(+0x54)/`DataLSB`(+0x58)/`TestPortCmd`(+0x5c)。
  - 行格式：`sfp: regs dir=...,...,...,... io=...,...,...,...` 与 `sfp: regs mux_msb=... mux_lsb=... mux_cmd=...`。
- 在位判定：直接读 `GPIOio` word1（+0x24）：**bit0 = GPIO32**（4.1/4.19 口径：低=模块在位），**bit17 = GPIO49**（WAN signal detected）。
  - `GPIO32 == 1`：打印 `sfp: absent present_gpio32=1 present_gpio49=%u (SCL/SDA untouched)` 并立刻返回，**不碰 SCL/SDA、不写 pinmux**。
- 绝不写：GPIO32 方向、GPIO49/17/59/63 方向与数据、任何 WAN_TOP/EPON/LIF/PMD/SerDes 寄存器。SCL/SDA 只通过 `bcm_gpio_set_data/set_dir/get_data` 做开漏位敲（`data=0;dir=1` 拉低，`dir=0;data=1` 释放），半周期 `udelay(5)`，时钟等待超时 2000 次×5us=10ms。
- 总线配对顺序：先 `(SCL=26, SDA=25)`（对应 4.19 i2c bus1 的 DTS pinmux：pins 26/25 func 1），失败（不可用或 0x50 NAK/超时）再 `(SCL=23, SDA=24)`（对应 4.19 boardparms 的 `I2c2Scl/Sda=GPIO23/24`）。
- pinmux 处理：仅当该对引脚在预测试中未通过（要求 idle_sda=1、low=0、high=1，idle_scl=1、low=0、high=1）时，才对这两脚按 4.1.45 `bcm_set_pinmux` 等价序列写 GPIO 功能 5，并打印前后值：
  ```
  sfp: pinmux-pre pin=26 msb=........ lsb=........ cmd=........
  sfp: pinmux-post pin=26 msb=........ lsb=........ cmd=........
  ```
  写法：`writel(0, +0x54); writel(pin | (5<<12), +0x58); writel(0x21, +0x5c); wmb(); udelay(5);`。
  写后重测，仍不可用则 `sfp: pair ... unusable; released` 并放弃该对，绝不影响其他引脚。若预测试已通过（引脚已是 GPIO 且可拉高拉低），**完全不写 pinmux**。
- EEPROM 读取：`START → 0xA0(W) → 0x00 → RESTART → 0xA1(R) → 128 字节（前 127 字节 ACK，最后 1 字节 NAK）→ STOP`；读 0x00..0x7F 共 128 B（不超过 256 B 约束）。任何阶段 NAK/超时都 `STOP` 释放总线，再试下一对。无任何写 EEPROM 字节路径。

### 2.3 解码（只打印原始值 + 谨慎位表）

主行（必出）：
```
sfp: present_gpio32=<0|1> present_gpio49=<0|1> scl=<pin|-1> sda=<pin|-1> eeprom_ok=<0|1> byte0=.. byte1=.. byte2=.. byte3=.. byte8=.. byte9=.. vendor=<...> part=<...> serial=<...>
```
`eeprom_ok=1` 时追加：
- `sfp: bytes0_15=<32 hex>`、`sfp: bytes16_31=<hex>`、`sfp: bytes32_63=<hex>`、`sfp: bytes64_95=<hex>`（覆盖 0..95，96 B 原始 hex）；
- `sfp: ascii20_35=...`（16 字节 vendor 区可打印字符，非打印变 `.`）；
- `sfp: sff byte0=.. byte1=.. byte2(conn)=.. byte3(compl)=..[b0..b7] byte6=..[b0..b5] bytes8_10=..,..,.. ext36=..`。

位含义（来自 6.18 `include/linux/sfp.h`，仅作原始位标注，不过度解读）：
- `byte0=0x03` 表示 SFP（byte1 通常 0x04）；`byte2` 是 SFF-8024 连接器类型（如 0x07 LC、0x21 copper pigtail、0x22 RJ45）；
- `byte3`：bit0/1 1G copper 无源/有源、bit2 1x_lx、bit3 1x_sx、bit4 10G-SR、bit5 10G-LR、bit6 10G-LRM、bit7 10G-ER；
- `byte6`：bit0 1000BASE-SX、bit1 1000BASE-LX、bit2 1000BASE-CX、bit3 1000BASE-T、bit4 100BASE-LX、bit5 100BASE-FX；
- 2.5G/5G/10GBASE-T 在扩展合规码 `byte36`（Linux 表：0x16=10GBASE-T_SFI、0x1c=10GBASE-T_SR、0x1d=5GBASE-T、0x1e=2.5GBASE-T）；
- `byte8` bit2 对应 SFP+ 无源铜缆（`sfp_ct_passive`；4.19 铜缆实测 `byte8=0x04`）。
- `vendor` 取 byte20..35，`part` 取 byte40..55，`serial` 取 byte68..83（去尾部空格/NUL/0xff，不可打印变 `.`）。

## 3. 构建记录

工具链/内核树：
```
KDIR=/home/enthlinn/BGW320/immortalwrt/build_dir/target-aarch64_cortex-a53_musl/linux-bcm6858_generic/linux-6.18.69
CROSS=/home/enthlinn/BGW320/immortalwrt/staging_dir/toolchain-aarch64_cortex-a53_gcc-15.3.0_musl/bin/aarch64-openwrt-linux-musl-
STAGING_DIR=/home/enthlinn/BGW320/immortalwrt/staging_dir/target-aarch64_cortex-a53_musl
```
为不污染 `port/support` 现有 `.o`/`.ko`，使用独立输出目录 `MO=port/support/sfp1-build`；因 6.18 kbuild 在外部模块检查中要求源码树无 `modules.order`，构建时临时移走 `port/support/modules.order`（构建后已恢复）：
```
mv port/support/modules.order /tmp/support_modules.order.bak
make -j8 -C $KDIR M=$PWD/port/support ARCH=arm64 CROSS_COMPILE=$CROSS \
     STAGING_DIR=$STAGING_DIR MO=$PWD/port/support/sfp1-build modules
mv /tmp/support_modules.order.bak port/support/modules.order
cp port/support/sfp1-build/bcm_support_probe.ko /tmp/support.p193.ko
${CROSS}strip --strip-debug /tmp/support.p193.ko
cp /tmp/support.p193.ko port/support/bcm_support_probe.p193.ko
```
结果：`EXIT=0`；唯一新告警为 `sfp_i2c_bb.c:590: warning: no previous prototype for 'sfp_scan_init'`（与现有代码风格一致，无错误）。`modinfo` 检查：vermagic `6.18.69 SMP mod_unload aarch64`，参数 `sfp_scan:int`、`pmi_timeout_us:uint`、`auto_init:uint`、`gbpm_bufs:uint`；新增未定义符号仅内核已导出的 `param_ops_int`、`proc_create`、`seq_lseek/seq_printf/seq_read`、`single_open/single_release`。

模块产物：
- `port/support/bcm_support_probe.p193.ko`：174,576 B（strip --strip-debug，0 个 debug 段）
  - sha256 `a65e27df2e1f73608c71437e6aabba372a059c5bc575b6c1301958e1ce409c81`
  - md5 `dfd71ba93136334a9be1599e9ed48381`

### 3.1 镜像打包（`port/owrt-test/p193_build.py`）

沿用 `p192_build.py` 结构，替换三个模块（base `k618p190.elf`）：
- `lib/modules/6.18.69/bcm_support_probe.ko`: 146,504 → 174,576 B（新 ko）
- `lib/modules/6.18.69/xrdp_m3_probe.ko`: 1,664,560 → 1,679,416 B（sha `d02b4467…`，= p192 ko）
- `lib/modules/6.18.69/bcm_lport_phys.ko`: 1,703,504 → 1,735,840 B（sha `ab17a5c4…`，= p191 ko）

校验通过：
- entries=801（real=800），raw=28,763,948，padded=28,764,160，slack=2,806,276 B；
- 全部 KEY_KEEP（含 `etc/modules.d/60-xrdp-m3` sha256 `68f9b310a46ef7706a473964d25601a8e36979a8865c6767fdf597d9d6fa4f6e`、`40-bcm6858-drivers`、`50-dhd`、`dhd.ko`、overlay 脚本等）与 base 逐字节一致；`60-xrdp-m3` 参数原样（`stage=3 enable_writes=1 lport_ports=0x13 nd_lport_mask=0x13 ... netdev_mode=1 diag=0`，无新参数）；
- 嵌入的 3 个 ko 从新 ELF 解出后与输入 byte 级一致；p187–p192 与 p190 dtb 后置复核未变。

镜像产物：
| 文件 | 大小 | sha256 | md5 |
|---|---|---|---|
| `port/owrt-test/k618p193.elf` | 43,425,800 B | `b79e02bc361f9ce049d0a0eb2dd58743fc8139c1dede19ed802a0f8a7feeff4a` | `172d71cbd81683e6c5a9073d914496a9` |
| `port/owrt-test/k618p193.dtb` | 7,661 B | `910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5` | `3e9ecab17c3cfdecfec12f151f0342bc` |

## 4. 上板预期输出与判读（仅冷启 `dmesg | grep sfp`）

冷启加载 `bcm_support_probe`（`40-bcm6858-drivers`）时，dmesg 预期出现（顺序）：

```
sfp: regs dir=........,........,........,........ io=........,........,........,........
sfp: regs mux_msb=........ mux_lsb=........ mux_cmd=........
sfp: present_gpio32=0 present_gpio49=1 scl=26 sda=25 eeprom_ok=1 byte0=03 byte1=04 byte2=21 byte3=00 byte8=04 byte9=00 vendor=OEM part=... serial=...
sfp: bytes0_15=...
sfp: bytes16_31=...
sfp: bytes32_63=...
sfp: bytes64_95=...
sfp: ascii20_35=OEM ...
sfp: sff byte0=03 byte1=04 byte2(conn)=21 byte3(compl)=00[...] byte6=00[...] bytes8_10=04,00,00 ext36=00
```
（上面仅示意格式；实际字节由模块 EEPROM 决定。）

### 判读表

| 观测 | 含义 | 下一步 |
|---|---|---|
| `sfp: absent present_gpio32=1 ...` | 光口无模块（GPIO32 高）；未碰 SCL/SDA | 确认模块是否插好/到位；SFP-2/3 全部禁止（不启 AE/激光） |
| `present_gpio32=0`，但 `pair scl=26 sda=25 ... test ... -> not-gpio`，重配 pinmux 后仍 `not-gpio`，且 `23/24` 同样失败 | 引脚不可作 GPIO 或总线无上拉/被占用 | 记录 `regs` 与 pinmux 日志；检查 4.19 vs 6.18 pinmux 默认状态；禁止进入 AE |
| `present_gpio32=0`，两对引脚均 `eeprom read failed rc=-6`(ENXIO，地址 NAK) 或 `rc=-110`(ETIMEDOUT) | 模块在位但 0x50 EEPROM 不应答（可能非 SFP EEPROM 模块、模块未上电、或 SCL/SDA 不是这两对） | 打印 `regs` 与 pinmux 日志；**不要**自行写 GPIO17 电源/GPIO59 激光；下一步需用户确认模块料号/是否需要使能电源（SFP-2 设计另议） |
| `eeprom_ok=1`、`byte0=03 byte1=04`，`byte2=07`(LC)/`21`(铜)/`22`(RJ45) | 读到 SFP/SFP+ EEPROM | 按 byte3/byte6/ext36/byte8 判速率与类型，决定 SFP-2 走 10G 还是 1G；注意 byte2=0x21/0x22 可能是 DAC/RJ45，不能直接接 EPON 激光时序 |
| `eeprom_ok=1` 但 `byte0=0xff` 或非 `03/04` | 0x50 读到非 SFP 数据（总线噪声/其他器件） | 不做任何 AE 初始化；记录原始 96B 供分析 |
| 完全无 `sfp:` 行 | `bcm_support_probe` 未加载/未跑到 `bcm_gbpm_init` 末尾/内核崩溃前 | 检查 `dmesg | grep bcm_gbpm`、`lsmod`；回退 p192 |

补充：`cat /proc/sfp_eeprom` 会再扫一次并把同样内容写到读取者与 dmesg；若 init 时 `sfp_scan=1` 已经扫过，通常**只跑 `dmesg | grep -i sfp` 即可**（无需 `cat`）。dmesg 中还会出现 `sfp: pair scl=26 sda=25 test idle=.. sda=.. scl=.. -> gpio-ok` 等测试行（是否出现 `pinmux-pre/post` 取决于预测试是否通过）。

## 5. 风险与回退

- **引脚副作用**：仅当预测试失败时才把 `(26,25)` 或 `(23,24)` 写为 GPIO func 5；若这些脚在 6.18 板级有其他用途（如 23/24 被某外设占用），写后该功能会失效，恢复需重启（`GPIODir` 复位由 bootloader/CFE 重新配置）。本次只读任务未在板上执行任何写操作。
- **EEPROM 读取不会写**：无 `0xA0` 数据阶段、无写字节序列；只做 `0xA0+offset 0` 随机读与 `0xA1` 顺序读。
- **不改电源/激光/信号脚**：GPIO17/59/63/49 与 GPIO32 方向寄存器从不写；因此若模块需要 GPIO17 供电使能，本步不会替用户上电（符合“模块不在位/未确认前禁止 AE”的安全要求）。
- **构建污染**：使用独立 `MO` 目录并临时移走 `modules.order`（已恢复）；旧 `port/support/bcm_support_probe.ko` 未被覆盖。
- **回退**：板测若 p193 异常，重新用 `k618p192.elf`（或 p190/p191）即可；p193 仅替换 support ko，其他镜像与 p192 其余项一致。
- 已知小告警：`sfp_scan_init` 无前置原型（与 port/support 其他函数一致）；如需消除可在文件头部加原型声明（不影响功能，本次未改）。
