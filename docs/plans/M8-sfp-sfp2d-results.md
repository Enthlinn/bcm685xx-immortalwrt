# M8 SFP-2d 上板结果：p198 SFP+ cage AE 10G 链路 **bring-up OK**，if27 Up 10 Gbps

日期：2026-12-31 04:56–05:01（UTC+8），1 轮冷启；p198 成功，按任务要求未跑 p198off 对照。

## 1. 产物与环境核对

- `port/owrt-test/k618p198.elf`：md5 `12b9c37df1f3aa46998358bb810a4c0c`，sha256 `9eb78b16f404d64d7358943089c451e995b8cecbf28219ec2f75e22844d9a0e8`；`k618p198.dtb` md5 `3e9ecab17c3cfdecfec12f151f0342bc`（sha256 `910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5`，同 p190 dtb）。
- 对照 `k618p198off.elf`：md5 `a358e12eafdf74521c91f6fae89300c2`（sha256 `71bf86c6e8bcc042e992789f328043ee519d7ef8ff35ac8a7ecffcc829bf2404`）；`k618p198off.dtb` 同 p190 dtb。均已复制到 TFTP 根并校验 md5（`p198-artifacts-sha.txt`）。
- 台架说明：本 WSL 实例无 `/dev/ttyUSB0`（串口走 Windows 侧桥接，`/mnt/c/temp/serial.log`）；TFTP 根为 Windows `C:\tftproot`（未使用路由器 `/tmp/tftp/`）；WSL `tsrv.py`（PID 658996）在运行。沿用已验证的 `port/owrt-test/p125_boot.py`（HA off→on + CFE `set_port 1`→`ldt`→`r`）冷启。
- HA 冷启前：`entity=off / siblings on_p_2_1=off switch_p_7_1=off / V=238 W=0 mA=0`。

## 2. 冷启时间线（UTC+8）

- 04:56 复制并校验产物；04:57–04:58 `TAG=p198 python3 port/owrt-test/p125_boot.py`：CFE `set_port 1`（status 0）→ `ldt 192.168.1.100:k618p198.dtb` Finished 7661 B → `r 192.168.1.100:k618p198.elf`；`booted True panic False`，串口保存 30125 B（`board-p198.log`）。
- `17.353962` / `17.353985`：`xrdp_m3: m3-2026-12-31-p198 loaded` ×2；参数 `stage=3 enable_writes=1 lport_ports=0x13 nd_lport_mask=0x13 phy_init=1 phy_poll=60 phy_wait_ms=30000 link_cfg=1 netdev_mode=1 diag=0 pon_mode=ae10 pon_laser=1`（`p198-loaded-lines.txt`）。
- `31.197–31.212`：SFP 扫描：mux/引脚探测 scl=26/sda=25 `not-gpio` → scl=23/sda=24 `gpio-ok`；`eeprom read ok byte0=03 byte2=21`；延迟 15s 报告 `vendor=OEM part=XP-DG10-1.5m serial=L519A26082700021 byte8=04`。
- `31.858673`：`xrdp_m3: p198 SFP AE request pon_mode=ae10 pon_laser=1`；`present=1`；`before` 读回 `WAN_TOP[0x2c]=00000000`（GBX[2c] 初始）；GPIO59 TXEN 置 `dir=1 data=1`；`RESCAL_STATUS_0=06000013 done=1`；`CDR_STATUS=0x1 cdr_lock=1`；`CDR_INTEG=0x4800`。
- `31.927513`：**p198 direct 4.1.45 XifInit 后 `GBX[2c]=0000001f`、`XPCSRX[0x108]=00000018` → `p198[X] idle-RAM INIT DONE; running tail`**（`31.927543`）。
- `31.937660`：tail 后 `XIF[00]=000240f3 [158]=00100035`、`XPCSRX[04]=0x60 [0c]=94 [10]=14`、`[48]=0x20 [5c]=0x6 [108]=0x18`、`XPCSTX[00]=0x4263 [48]=2`。
- `31.939221` verdict：`SERDES_STATUS=0x7d ok_bits=6/6`；`XPCSRX_RX_STATUS=0x20 CWLOCK=1 CWLOSS=0 XPCSRX_INT_STAT=0x60`；`31.939232` **`bring-up OK rc=0 mode=ae10 laser_oe=1 gpio59=1`**；`done rc=0`。
- Windows if27 在该时刻起 `Up / 10 Gbps / Connected`。

## 3. `dmesg | grep -E 'sfp_ae'` 全部 18 行原文

```text
[   31.858683] sfp_ae: mode=ae10 pon_laser=1 GPIO32_raw=0 GPIO49_sigdet=0 present=1
[   31.873941] sfp_ae: EEPROM byte0=03 byte2=21 byte8=04 (byte8=0x04=10GBase-CU; informational, pon_mode explicit)
[   31.873978] sfp_ae: before WAN_TOP[0x40]=00000000 [0x44]=00000000 [0x48]=00000000 [0x4c]=00000000 [0x50]=00000000 [0x6c]=00060000 [0x94]=00000002 [0xb0]=00000006 [0x14]=0053c080 [0x24]=00080060 [0x2c]=00000000
[   31.873992] sfp_ae: before EPON_TOP[0x00]=00000000 [0x04]=00000000 [0x10]=00000000 XPCSRX[0x00]=00000000 [0x04]=00000000 [0x0c]=00000000 [0x10]=00000000 [0x48]=00000000 [0x5c]=00000000 [0x108]=00000000 XPCSTX[0x00]=00000000 [0x48]=00000000 XIF[0x00]=00000000 [0x154]=00000000 [0x15c]=00000000
[   31.874004] sfp_ae: GPIO59 TXEN before dir=0 data=0 (bp=0x3b) -> set dir=1 data=1
[   31.874011] sfp_ae: GPIO59 TXEN after dir=1 data=1 (GPIO17/63 untouched)
[   31.874015] sfp_ae: sequence start (AE_10_10 symmetric-10G=1, ops=26, +XIF/XPCSRX/XPCSTX)
[   31.874120] sfp_ae: RESCAL_STATUS_0=06000013 done=1
[   31.882706] sfp_ae: CDR_STATUS=0x1 cdr_lock=1
[   31.882741] sfp_ae: CDR_INTEG=0x4800
[   31.882837] sfp_ae: p198 direct 4.1.45 XifInit (idle-RAM/NOTRDY timeouts warn+continue); base RESET=00000071 CONTROL=00000003 CLKPRG=00000000/00000000
[   31.927513] sfp_ae: p198[X] RESET=00000071 CONTROL=00000003 GBX[2c]=0000001f NGPON[14]=0053c080 [24]=00080060 CLKPRG=00000000/00000000 XIF[00]=00024083 [154]=00000002 [158]=00100034 [15c]=0000004a XPCSRX[00]=00000001 [04]=00000040 [08]=00000000 [0c]=00000090 [10]=00000010 [48]=00000040 [5c]=00000000 [108]=00000018 XPCSTX[00]=00000808 [48]=00000000
[   31.927543] sfp_ae: p198[X] idle-RAM INIT DONE; running tail
[   31.937660] sfp_ae: p198[X] RESET=00000071 CONTROL=00000003 GBX[2c]=0000001f NGPON[14]=0053c080 [24]=00080060 CLKPRG=00000000/00000000 XIF[00]=000240f3 [154]=00000002 [158]=00100035 [15c]=0000004a XPCSRX[00]=00000001 [04]=00000060 [08]=00000000 [0c]=00000094 [10]=00000014 [48]=00000020 [5c]=00000006 [108]=00000018 XPCSTX[00]=00004263 [48]=00000002
[   31.939197] sfp_ae: after  WAN_TOP[0x40]=00000000 [0x44]=00000000 [0x48]=0100003e [0x4c]=000000a4 [0x50]=00000105 [0x6c]=00060000 [0x94]=0000007d [0xb0]=00000002 [0x14]=0053c080 [0x24]=00080060 [0x2c]=0000001f
[   31.939210] sfp_ae: after  EPON_TOP[0x00]=01baddad [0x04]=00000071 [0x10]=00000003 XPCSRX[0x00]=00000001 [0x04]=00000060 [0x0c]=00000020 [0x10]=00000094 [0x48]=00000014 [0x5c]=00000006 [0x108]=00000018 XPCSTX[0x00]=00004263 [0x48]=00000002 XIF[0x00]=000240f3 [0x154]=00000002 [0x15c]=0000004a
[   31.939221] sfp_ae: verdict(mid=00000043) SERDES_STATUS=0000007d ok_bits=6/6(PLL0=1 RXCLK=1 TXCLK=1 RX_LOCK=1 ENERGY=1 SIGDET=1 PMI_ERR=0) PLL0_CAL=0x108 XPCSRX_RX_STATUS=0x20 CWLOCK=1 CWLOSS=0 XPCSRX_INT_STAT=0x60
[   31.939232] sfp_ae: bring-up OK rc=0 mode=ae10 laser_oe=1 gpio59=1 SERDES_STATUS=0000007d XPCSRX_RX_STATUS=0x20
```

另 `dmesg | grep -E 'sfp|XPCS|XIF|SFP'` 共 51 行（`p198-sfp-all.txt`）；其中 SFP 周期重扫在 `90.538/90.553` 再次 `scl=23/sda=24 ... gpio-ok / eeprom read ok byte0=03 byte2=21`；`sfp_ae` 总数保持 18（未再次触发 AE）。

## 4. Windows if27（以太网 9，X520-2 #2）

| 项 | 测前 | p198 后 |
|---|---|---|
| Status | Disconnected | **Up** |
| LinkSpeed | 0 bps | **10 Gbps** |
| MediaConnectionState | Disconnected | **Connected** |
| IPv4 | `192.168.1.101/24` + APIPA `169.254.187.85/16` | `192.168.1.101/24` |
| if27→`.77` ping（5 次） | 未执行（link down） | 5 发 5 失（`Reply from 192.168.1.101: Destination host unreachable`；无 ARP 响应，数据面 RX/TX 未实现，符合预期） |
| if20→`.77` ping（5 次，`-S 192.168.1.100`） | — | **5/5 成功（<1 ms，TTL=64）** |

`Get-NetAdapterStatistics`（p198 后，`p198-host-tests.txt`）：`ReceivedBytes=1775636`、`SentBytes=211214305`、`ReceivedUnicastPackets=13841`、`ReceivedMulticastPackets=1507`、`ReceivedBroadcastPackets=1347`、`SentUnicastPackets=149766`、`SentMulticastPackets=3145`、`SentBroadcastPackets=349`、各类错误/丢包=0。注：测前未成功抓到统计（`Get-NetAdapterStatistics -InterfaceIndex` 参数不存在），仅记录测前 Disconnected/0 bps；以上计数包含链路 Up 后已有流量/重传，不能单独作为数据面验证。

## 5. 板端回归

- `cat /proc/sfp_eeprom | head -2`：`present_gpio32=0 present_gpio49=0 scl=23 sda=24 eeprom_ok=1 ... vendor=OEM part=XP-DG10-1.5m serial=L519A26082700021`；`bytes0_15=03042100000000000400000067000000`。
- `ps | grep hostapd`：3 个 hostapd 进程（PID 2541/2593/2634）；`iwinfo` 命令不存在（`-ash: iwinfo: not found`）；WiFi `AP-ENABLED` 日志串仍为 0（与 p196/p197 同；进程在跑）。
- `ip link show m3lan1`：`<BROADCAST,MULTICAST,UP,LOWER_UP> ... master br-lan state UNKNOWN`，MAC `20:78:52:c9:7d:3c`；`ifstatus lan`：`up=true pending=false l3_device=br-lan proto=static`，`192.168.1.77/24`。
- `dmesg | grep -c 'DIAG tx'` = **0**；`dmesg | grep -cE 'Oops|BUG:|panic|Call Trace'` = **0**；`dmesg | grep -c 'p198 loaded'` = 2。
- 无 `rmmod`、无 eMMC 写入。

## 6. HA off

- off 前：`entity=on / siblings on_p_2_1=on switch_p_7_1=on / V=237 W=5 mA=21`；`hap.py off` → `AFTER: off -> OK`；13 s 后 `entity=off / siblings on_p_2_1=off switch_p_7_1=on / V=237 W=5 mA=21`；`board ping=FAIL`；host ping `.77`：0/3（`From 192.168.1.2 Destination Host Unreachable`，100% 丢失）。
- 注：与 p196/p197 相同，HA 计量 W 在 off 前后未变化且 sibling `switch_p_7_1` 仍为 on（既有 HA 异常，建议复核）。

## 7. 日志索引

- `port/owrt-test/logs/board-p198.log`、`p198-boot.out`
- `p198-sfpae-all.txt`（18 行）、`p198-sfp-all.txt`（51 行）、`p198-loaded-lines.txt`、`p198-counts.txt`、`p198-board-checks.txt`
- `p198-artifacts-sha.txt`、`p198-host-pre.txt`、`p198-if27-after.txt`、`p198-host-tests.txt`、`p198-if14-ping.txt`、`p198-ha-off.txt`

## 8. 结论与下一步

- **p198 通过**：`GBX[2c]=0x1f` + direct 4.1.45 XifInit 使 `XPCSRX[0x108]=0x18`，首次 idle-RAM INIT **DONE**；`SERDES_STATUS=0x7d`（6/6）、`XPCSRX_RX_STATUS=0x20`、`CWLOCK=1`、`bring-up OK rc=0`；Windows if27 `Up / 10 Gbps / Connected`；LAN/if20、EEPROM、3×hostapd、DIAG tx=0、0 Oops 均正常；失败对照 p198off 无需执行。
- 下一步：SFP 数据面（RX/TX、ARP/ICMP）验证；if27→.77 ping 当前 100% 丢包（预期，数据面未实现），if27 计数器异常高（149k 发送/13k 接收）需结合链路/抓包确认来源；HA 计量 W 不变与 sibling `switch_p_7_1=on` 异常继续跟踪。
