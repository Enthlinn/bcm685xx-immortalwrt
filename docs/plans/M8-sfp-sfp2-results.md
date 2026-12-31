# M8 SFP-2 上板结果：p195 AE 10G link（WAN/SFP-2）

日期：2026-12-31 03:30–03:39（UTC+8）

## 1. 产物与配置

- 测试镜像：
  - `port/owrt-test/k618p195.elf`：md5 `584d558116807ec626e68305778a98c7`，sha256 `83d4d6578125d2e8ee2dfea16b19767f68c4a514cb1b5335fea91839feda0c21`
  - `port/owrt-test/k618p195.dtb`：md5 `3e9ecab17c3cfdecfec12f151f0342bc`
  - 对照 `port/owrt-test/k618p195off.elf`：md5 `486f5caf950afc767b76494916667d3e`（off 零写入对照）
- 已复制到 `C:\tftproot\k618p195.{elf,dtb}` 与 `k618p195off.{elf,dtb}`，md5 与 repo 一致。
- 冷启命令：`IFINDEX=20 SET_PORT=1 TAG=p195 python3 port/owrt-test/p125_boot.py`（p195off 同，`TAG=p195off`）。
- 主机：Windows if20 保留 `192.168.1.100/24`；SFP-2 对端为 **if27「以太网 9」Intel X520-2 #2**（MAC `00-16-31-F0-79-8D`），DAC `XP-DG10-1.5m`。
- 约束遵守：未手动写任何寄存器，AE 写入/回滚完全由 p195 代码门禁执行；未写 eMMC；每轮结束 HA off。

## 2. 启动回归（p195 / p195off）

| 项 | p195 | p195off |
|---|---|---|
| CFE→内核 | `set_port 1` + `ldt` 7661 B + `r`，booted True | 同，booted True |
| uname / cmdline | `6.18.69`；`root= rootwait console=ttyS0,115200 earlycon loglevel=4 panic=10 ...`（无 mmcblk） | 同 |
| 模块 marker | `m3-2026-12-31-p195 loaded` ×2；overlay 请求行 `p195 SFP AE request pon_mode=ae10 pon_laser=1` | marker ×2；**无** `sfp_ae` 行 |
| LAN/WiFi | m3lan0/1/4 carrier=1/1/1；hostapd 进程 3 个；host→.77 ping **5/5** | 同；host→.77 ping **5/5** |
| Oops/panic | `dmesg Oops|BUG:|panic|Call Trace = 0` | 0 |
| 结束 HA off | entity off/siblings off/board ping FAIL；**V=234 W=8 mA=34**（见 §5） | entity off/siblings off/board ping FAIL；**V=234 W=0 mA=0** |

## 3. SFP EEPROM 与 `sfp_ae:` 关键输出（p195）

### 3.1 串口与日志位置

- `board-p195.log`（serial）中 `sfp_ae` 行数 **0**（console `loglevel=4` 只输出 `SERDES!` 等低级别行，`pr_info` 级 `sfp/sfp_ae` 不在串口）；**完整 `sfp_ae:` 行可从 dmesg 取到**，已保存到 `logs/p195-sfp2-sfpae.txt`、`logs/p195-sfp2-dmesg.txt`。
- SFP EEPROM（自动扫描，读到 DAC）：`vendor=OEM part=XP-DG10-1.5m serial=L519A26082700021`，`byte0=03 byte2=21 byte8=04`（10GBase-CU），`present=1`；I2C 用 scl=23/sda=24（`pair scl=26 sda=25 unusable`，`pair scl=23 sda=24 gpio-ok`）。

### 3.2 `sfp_ae:` 全文关键行（dmesg 原样）

```
[   34.408799] sfp_ae: mode=ae10 pon_laser=1 GPIO32_raw=0 GPIO49_sigdet=0 present=1
[   34.424050] sfp_ae: EEPROM byte0=03 byte2=21 byte8=04 (byte8=0x04=10GBase-CU; informational, pon_mode explicit)
[   34.424075] sfp_ae: before WAN_TOP[0x40]=00000000 [0x44]=00000000 [0x48]=00000000 [0x4c]=00000000 [0x50]=00000000 [0x6c]=00060000 [0x94]=00000002 [0xb0]=00000006 [0xbc]=00000000 [0xcc]=00000000 [0xd4]=00000000
[   34.424087] sfp_ae: before EPON_TOP[0x00]=00000000 [0x04]=00000000 [0x10]=00000000 XPCSRX[0x04]=00000000 [0x48]=00000000 [0x5c]=00000000
[   34.424095] sfp_ae: GPIO59 TXEN before dir=0 data=0 (bp=0x3b) -> set dir=1 data=1
[   34.424101] sfp_ae: GPIO59 TXEN after dir=1 data=1 (GPIO17/63 untouched)
[   34.424106] sfp_ae: sequence start (AE_10_10 symmetric-10G=1, ops=26)
[   34.424210] sfp_ae: RESCAL_STATUS_0=06000013 done=1
[   34.432569] sfp_ae: CDR_STATUS=0x1 cdr_lock=1
[   34.432599] sfp_ae: CDR_INTEG=0x4800
[   34.434222] sfp_ae: after  WAN_TOP[0x40]=00000000 [0x44]=00000000 [0x48]=0100003e [0x4c]=000000a4 [0x50]=00000105 [0x6c]=00060000 [0x94]=0000007d [0xb0]=00000002 [0xbc]=00000000 [0xcc]=00000000 [0xd4]=00000000
[   34.434242] sfp_ae: after  EPON_TOP[0x00]=01baddad [0x04]=00000071 [0x10]=00000003 XPCSRX[0x04]=00000000 [0x48]=00000000 [0x5c]=00000000
[   34.434249] sfp_ae: after SERDES_STATUS=00000043 ok_bits=2/6(PLL0=1 RXCLK=0 TXCLK=0 RX_LOCK=0 ENERGY=0 SIGDET=1 PMI_ERR=0) PLL0_CAL=0x108 XPCSRX_RX_STATUS=0x0 CWLOCK=0 CWLOSS=0 XPCSRX_INT_STAT=0x0
[   34.434259] sfp_ae: bring-up FAILED rc=-5; rolling back (best effort)
[   34.434666] sfp_ae: GPIO59 restored dir=0 data=0
[   34.434673] sfp_ae: rollback WAN_TOP[0x40]=00000000 [0x44]=00000000 [0x48]=00000000 [0x4c]=00000000 [0x50]=00000000 [0x6c]=00060000 [0x94]=00000002 [0xb0]=00000006 [0xbc]=00000000 [0xcc]=00000000 [0xd4]=00000000
[   34.434683] sfp_ae: rollback EPON_TOP[0x00]=00000000 [0x04]=00000000 [0x10]=00000000 XPCSRX[0x04]=00000000 [0x48]=00000000 [0x5c]=00000000
```
（完整行见 `p195-sfp2-sfpae.txt`。）

### 3.3 判据核对

| 判据 | 观测 | 结论 |
|---|---|---|
| `mode=ae10 pon_laser=1 present=1` | ✓（GPIO49_sigdet=0，present 由 EEPROM/IO 检测） | 通过 |
| `RESCAL_STATUS_0 done=1` / CDR lock | `06000013 done=1`；`CDR_STATUS=0x1 cdr_lock=1`；`CDR_INTEG=0x4800` | 通过（CDR 锁定） |
| WAN_TOP 写入生效 | `0x48=0100003e`、`0x4c=000000a4`、`0x50=00000105`、`0x94=0000007d`、`0xb0=00000002` | 有写入 |
| EPON_TOP 写入生效 | `0x00=01baddad`、`0x04=00000071`、`0x10=00000003` | 有写入 |
| `SERDES_STATUS` | **0x00000043**（不是 0000007d）；ok_bits=2/6：PLL0=1、SIGDET=1、**RXCLK=0/TXCLK=0/RX_LOCK=0/ENERGY=0**，PMI_ERR=0 | **未 ready** |
| XPCSRX | `XPCSRX_RX_STATUS=0x0`，`CWLOCK=0`，`CWLOSS=0`，`XPCSRX_INT_STAT=0x0`（0x04/0x48/0x5c 全 0） | **未锁** |
| 结果/回滚 | `bring-up FAILED rc=-5; rolling back`；GPIO59 恢复 `dir=0 data=0`；WAN_TOP/EPON_TOP 全部回到 before 值（`0x94=2`、`0xb0=6`，其余 0） | 回滚干净 |

## 4. Windows if27（SFP-2 Intel X520-2 #2）状态

- 测前（冷启前）：`Status=Disconnected, AdminStatus=Up, LinkSpeed=0 bps, MediaConnectionState=Disconnected`，MAC `00-16-31-F0-79-8D`；`*SpeedDuplex=0`（自动协商）、`*JumboPacket=9014`、`*FlowControl=3`（Rx & Tx）、`*PriorityVLANTag=3`、`VlanId=0`（已保存 `p195-sfp2-if27-before.txt`、`p195-sfp2-if27-advanced-all-before.txt`）。
- p195 冷启后（AE 尝试 + 回滚后）：`Status=Disconnected, AdminStatus=Up, LinkSpeed=0 bps, MediaConnectionState=Disconnected`（`p195-sfp2-if27-after.txt`）——**未 Up 10Gbps**；未修改任何高级属性。
- p195off 对照冷启后：`Status=Disconnected, AdminStatus=Up, LinkSpeed=0 bps, MediaConnectionState=Disconnected`（`p195off-sfp2-if27-after.txt`）；dmesg `SFP_AE_COUNT=0`（无 `sfp_ae:` 行，只有 EEPROM 扫描）；LAN/WiFi/回归正常，host ping 5/5，0 Oops。

## 5. 异常与观察

1. **AE 10G link 未成功**：寄存器写入与 CDR lock 均发生，但 SERDES_STATUS=0x43（RXCLK/TXCLK/RX_LOCK/ENERGY=0，仅 PLL0/SIGDET=1），XPCS CWLOCK=0；`rc=-5`，回滚干净。SFP-2 物理链路仍 Disconnected。
2. **串口无 `sfp_ae` 行**：console `loglevel=4` 使 `sfp`/`sfp_ae` 的 `pr_info` 不实时上串口（仅 `SERDES!`）；dmesg 可取到全部 `sfp_ae:` 行（`p195-sfp2-sfpae.txt`）。需注意后续高 TX 流量时 DIAG tx 会刷满 dmesg ring，应在冷启后尽早取 dmesg。
3. **p195 结束 HA 计量 `W=8 mA=34`**（p195off 为 `V=234 W=0 mA=0`；两轮均 `entity off/siblings off/board ping FAIL` 但有瞬时 W 余量），与 p194 `W=0` 不同，记录在案。
4. **boot/回归正常**：LAN m3lan0/1/4 carrier=1；hostapd×3；host→board ping 5/5；无 Oops/WARN/panic；无 eMMC 写入（cmdline `root=`）。
5. `m3lan4` carrier=1 与 p191/p190 现象一致（phy_init=1 时 m3lan4 carrier=1）；不属本次 SFP-2 回归。

## 6. 日志与文件索引

- 文档/设计：`docs/plans/M8-sfp-sfp2-code.md`、`docs/plans/M8-sfp-design.md`、`docs/plans/M8-sfp-recon.md`
- 串口/启动：`logs/board-p195.log`、`logs/board-p195-console.txt`、`logs/board-p195off.log`、`logs/board-p195off-console.txt`
- SFP：`logs/p195-sfp2-sfpae.txt`、`logs/p195-sfp2-dmesg.txt`、`logs/p195-sfp2-serial-grep.txt`、`logs/p195off-sfp2-dmesg.txt`
- 主机：`logs/p195-sfp2-if27-before.txt`、`logs/p195-sfp2-if27-adv-before.txt`、`logs/p195-sfp2-if27-advanced-all-before.txt`、`logs/p195-sfp2-if27-after.txt`、`logs/p195off-sfp2-if27-after.txt`、`logs/p195-sfp2-adapters-before.txt`
- 回归/ping/HA：`logs/p195-sfp2-host-ping.txt`、`logs/p195-sfp2-boot-regress.txt`、`logs/p195-sfp2-board-ping.txt`、`logs/p195-sfp2-ha-off.txt`、`logs/p195-ha-pre.txt`、`logs/p195off-sfp2-host-ping.txt`、`logs/p195off-sfp2-boot-regress.txt`、`logs/p195off-sfp2-ha-off.txt`
- 产物哈希：`md5sum`/`sha256sum` 见 `logs/p195-sfp2-artifacts.txt`。

## 7. 下一步建议

1. **定位 AE 10G 失败点**：CDR lock 已成功，但 SERDES RXCLK/TXCLK/RX_LOCK 仍 0、XPCS CWLOCK=0；建议核对 AE_10_10 序列的 26 个 ops 在 p195 代码中是否覆盖 XPCS reset/rate/CWLOCK 轮询，以及 `WAN_TOP[0x94]=0x7d` 与期望 `SERDES_STATUS=0x7d` 的语义差异。
2. **核对 GPIO49 sigdet**：`GPIO49_sigdet=0` 而 EEPROM/present=1；确认 DAC 的 LOS/SIGDET 极性与板级 IO 配置，及 TXEN(GPIO59)/激光偏置是否需顺序调整。
3. **增加 bring-up 失败诊断输出**：记录 XPCS 状态轮询序列（0x04/0x48/0x5c）与 SERDES PMA/PMD 状态、rate 配置；保留当前回滚结果作为零副作用的基线（p195off 证明 off 零写入）。
4. **if27 链路检查**：在 AE 未 up 时保持默认自动协商；后续 AE 修复后再核对 `LinkSpeed=10 Gbps`。
