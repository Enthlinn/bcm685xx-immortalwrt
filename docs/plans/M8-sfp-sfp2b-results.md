# M8 SFP-2b 上板结果：p196 AE 10G 调试（XPCSRX idle-RAM 超时）

日期：2026-12-31 04:02–04:11（UTC+8）

## 1. 产物、配置与台架

- 测试镜像（已复制到 `C:\tftproot`）：
  - `k618p196.elf`：md5 `42b329f3a10c5d57137d4412c0ee609c`，sha256 `39220c5829b9c7dd1fe166b12ecd072259e0a9060d57ef54ef6ded342326c5e6`
  - `k618p196.dtb`（同 `k618p190.dtb`）：md5 `3e9ecab17c3cfdecfec12f151f0342bc`
  - 对照 `k618p196off.elf`：md5 `adf6ef0a06a39bd6c7670ea7926f2b27`；`k618p196off.dtb` 同上
- 冷启：`IFINDEX=20 SET_PORT=1 TAG=p196|p196off python3 port/owrt-test/p125_boot.py`（CFE `set_port 1` → `ldt` 7661 B → `r`）。
- 主机：if20 `192.168.1.100/24`（+保留 `.2.106/24`）用于 CFE/板 LAN；if27「以太网 9」X520-2 #2（MAC `00-16-31-F0-79-8D`）测前为静态 `192.168.2.250/24`（`p196-if27-pre.txt`），按任务改为静态 **`192.168.1.101/24`**（`p196-if27-config.txt`）；测前状态 `Disconnected / AdminStatus Up / 0 bps`。
- 约束：未手动写任何寄存器；未写 eMMC；未 rmmod；两轮各自 HA off 并记录 W。

## 2. p196 冷启时间线（UTC+8）

- 04:03 左右开始冷启（HA off 12 s → on）；CFE 抓取并 `ldt 192.168.1.100:k618p196.dtb`（Finished 7661 B）→ `r 192.168.1.100:k618p196.elf`；`booted True panic False`，串口保存 30143 B（`board-p196.log`）。
- 串口可见：`[17.866426] SERDES!`（console `loglevel=4` 下 `p196`/`sfp_ae` 的 pr_info 不上串口，串口 `sfp_ae` 行数=0；完整 `sfp_ae:` 从 dmesg 取，见 §3）。
- dmesg 计数：`m3-2026-12-31-p196 loaded` ×2；`DIAG tx` **0**；`sfp_ae` **18** 行；`Oops|BUG:|panic|Call Trace` **0**（另有 2 条既有 `dhd`/`dev_addr_check` WARN，见 §6）。
- SFP EEPROM 扫描（31.2 s）：`sfp: delayed 15s auto-scan report follows`；`present_gpio32=0 present_gpio49=0 scl=23 sda=24 eeprom_ok=1 byte0=03 byte1=04 byte2=21 byte3=00 byte8=04 byte9=00 vendor=OEM part=XP-DG10-1.5m serial=L519A26082700021`（`p196-sfp2b-sfp-all.txt`）。
- SFP AE 请求：`[32.308604] xrdp_m3: p195/p196 SFP AE request pon_mode=ae10 pon_laser=1`（overlay 参数已生效）。
- **结果：`XPCSRX_IDLERAM_INIT poll timeout` → `bring-up FAILED rc=-110` → rollback**（详见 §3）。
- 网络/LAN 就绪（netifd）：`00:00:35 netifd: Network device 'm3lan1' link is up`、`m3lan4 link is up`、`br-lan link is up`（00:00:39）、`Interface 'lan' has link connectivity`（00:00:39）；`ifstatus lan`：`"up": true, "pending": false, "l3_device": "br-lan", "proto": "static"`；`m3lan1` 读取：`operstate=unknown`、`carrier=1`、MAC `20:78:52:c9:7d:3c`、`UP,LOWER_UP master br-lan`。
- WiFi：`ps` 中 hostapd 进程 3 个；`ubus list` 有 `hostapd`/`hostapd.wl0`/`hostapd.wl1`/`hostapd.wl2`；注意 `logread`/串口中未检出 `AP-ENABLED` 关键字（0），本次 `logread` 主要被 dhd `scan_ver` 报错与 2 条 hostapd 相关 `dev_addr_check` WARN 占据；以 hostapd 进程/ubus 对象与 netifd lan 为运行依据。
- 主机 ping：`ping -n 5 -S 192.168.1.100 192.168.1.77` **5/5（0% 丢包）**；if27 因 link 未起无法做 `.101`→`.77` ping。

## 3. `sfp_ae:` 全部行原文（dmesg，18 行）

```text
[   32.308604] xrdp_m3: p195/p196 SFP AE request pon_mode=ae10 pon_laser=1
[   32.308613] sfp_ae: mode=ae10 pon_laser=1 GPIO32_raw=0 GPIO49_sigdet=0 present=1
[   32.323842] sfp_ae: EEPROM byte0=03 byte2=21 byte8=04 (byte8=0x04=10GBase-CU; informational, pon_mode explicit)
[   32.323874] sfp_ae: before WAN_TOP[0x40]=00000000 [0x44]=00000000 [0x48]=00000000 [0x4c]=00000000 [0x50]=00000000 [0x6c]=00060000 [0x94]=00000002 [0xb0]=00000006 [0xbc]=00000000 [0xcc]=00000000 [0xd4]=00000000
[   32.323888] sfp_ae: before EPON_TOP[0x00]=00000000 [0x04]=00000000 [0x10]=00000000 XPCSRX[0x00]=00000000 [0x04]=00000000 [0x0c]=00000000 [0x10]=00000000 [0x48]=00000000 [0x5c]=00000000 [0x108]=00000000 XPCSTX[0x00]=00000000 [0x48]=00000000 XIF[0x00]=00000000 [0x154]=00000000 [0x15c]=00000000
[   32.323900] sfp_ae: GPIO59 TXEN before dir=0 data=0 (bp=0x3b) -> set dir=1 data=1
[   32.323907] sfp_ae: GPIO59 TXEN after dir=1 data=1 (GPIO17/63 untouched)
[   32.323912] sfp_ae: sequence start (AE_10_10 symmetric-10G=1, ops=26, +XIF/XPCSRX/XPCSTX)
[   32.324018] sfp_ae: RESCAL_STATUS_0=06000013 done=1
[   32.332999] sfp_ae: CDR_STATUS=0x1 cdr_lock=1
[   32.333029] sfp_ae: CDR_INTEG=0x4800
[   33.374620] sfp_ae: XPCSRX_IDLERAM_INIT poll timeout off=0x108 val=0x0 mask=0x10 want=0x10
[   33.374658] sfp_ae: after  WAN_TOP[0x40]=00000000 [0x44]=00000000 [0x48]=0100003e [0x4c]=00000024 [0x50]=00000105 [0x6c]=00060000 [0x94]=0000007d [0xb0]=00000002 [0xbc]=00000000 [0xcc]=00000000 [0xd4]=00000000
[   33.374670] sfp_ae: after  EPON_TOP[0x00]=01baddad [0x04]=00000071 [0x10]=00000003 XPCSRX[0x00]=00000001 [0x04]=00000000 [0x0c]=00000000 [0x10]=00000090 [0x48]=00000010 [0x5c]=00000000 [0x108]=00000000 XPCSTX[0x00]=00000808 [0x48]=00000000 XIF[0x00]=00024083 [0x154]=00000002 [0x15c]=0000004a
[   33.374681] sfp_ae: verdict(mid=00000043) SERDES_STATUS=0000007d ok_bits=6/6(PLL0=1 RXCLK=1 TXCLK=1 RX_LOCK=1 ENERGY=1 SIGDET=1 PMI_ERR=0) PLL0_CAL=0x108 XPCSRX_RX_STATUS=0x0 CWLOCK=0 CWLOSS=0 XPCSRX_INT_STAT=0x0
[   33.374691] sfp_ae: bring-up FAILED rc=-110; rolling back (best effort)
[   33.375101] sfp_ae: GPIO59 restored dir=0 data=0
[   33.375109] sfp_ae: rollback WAN_TOP[0x40]=00000000 [0x44]=00000000 [0x48]=00000000 [0x4c]=00000000 [0x50]=00000000 [0x6c]=00060000 [0x94]=00000002 [0xb0]=00000006 [0xbc]=00000000 [0xcc]=00000000 [0xd4]=00000000
[   33.375120] sfp_ae: rollback EPON_TOP[0x00]=00000000 [0x04]=00000000 [0x10]=00000000 XPCSRX[0x00]=00000000 [0x04]=00000000 [0x0c]=00000000 [0x10]=00000000 [0x48]=00000000 [0x5c]=00000000 [0x108]=00000000 XPCSTX[0x00]=00000000 [0x48]=00000000 XIF[0x00]=00000000 [0x154]=00000000 [0x15c]=00000000
[   33.375139] xrdp_m3: p195/p196 SFP AE done rc=-110 (LAN/WiFi continue regardless)
```

### 3.1 与 p195 对照与判据

| 项 | p195 | p196（本次） |
|---|---|---|
| AE 请求 | `pon_mode=ae10 pon_laser=1` | `pon_mode=ae10 pon_laser=1`（`p195/p196 SFP AE request`） |
| 序列 | `AE_10_10 symmetric-10G=1 ops=26` | 同 + `+XIF/XPCSRX/XPCSTX`（ops 含 XIF/XPCSRX/XPCSTX） |
| CDR | `CDR_STATUS=0x1 cdr_lock=1`, `CDR_INTEG=0x4800` | 同 |
| SERDES_STATUS | `0x00000043 ok_bits=2/6`（RXCLK=TXCLK=RX_LOCK=ENERGY=0） | **`0x0000007d ok_bits=6/6`**（PLL0/RXCLK/TXCLK/RX_LOCK/ENERGY/SIGDET 全 1，PMI_ERR=0）；`verdict(mid=00000043)` |
| WAN_TOP after | `0x48=0100003e 0x4c=000000a4 0x50=00000105 0x94=0000007d 0xb0=00000002` | `0x48=0100003e 0x4c=00000024 0x50=00000105 0x94=0000007d 0xb0=00000002` |
| EPON_TOP | `0x00=01baddad 0x04=00000071 0x10=00000003`；XPCSRX 全 0 | 同 + `XPCSRX[0x00]=1 [0x10]=0x90 [0x48]=0x10`、`XPCSTX[0x00]=0x808`、`XIF[0x00]=0x24083 [0x154]=2 [0x15c]=0x4a` |
| XPCSRX_RX_STATUS / CWLOCK | `0x0` / `0` / CWLOSS=0 | 仍 `0x0` / `0` / CWLOSS=0；`XPCSRX_IDLERAM_INIT off=0x108 val=0x0 mask=0x10 want=0x10` 轮询超时 |
| 结果 | FAILED `rc=-5` | **FAILED `rc=-110`**（idle-RAM init poll timeout） |
| 回滚 | GPIO59 + WAN/EPON 回 before | GPIO59 `dir=0 data=0`；WAN_TOP/EPON_TOP/XPCSRX/XPCSTX/XIF 全部回 before 值 |

**结论**：p196 修复了 p195 的 `SERDES_STATUS=0x43` 问题（现 `0x7d`、6/6 bit 全绿，且 XIF/XPCSRX/XPCSTX 写入生效），但新增的 `XPCSRX_IDLERAM_INIT` 轮询在 `0x108` 等 `0x10` 位超时（val=0x0），导致 `rc=-110` 并回滚；XPCSRX_RX_STATUS 仍 0、CWLOCK=0，if27 未 Up。

## 4. SFP 延迟重扫与其它观测

- `dmesg | grep 'sfp:'` 共 81 行；初始 15 s auto-scan 在 31.2 s 打印 `delayed 15s auto-scan report follows` 与 EEPROM 厂商/字节；32.3 s AE 请求前再次读 EEPROM（`pair scl=23 sda=24 eeprom read ok`）。
- 后续周期重扫：`[81.107..81.137]` 再次出现 `sfp: pair ... eeprom read ok byte0=03 byte2=21`（及 2 组 not-gpio 探测），**未再次打印 `vendor=...` 报告行，也未再次触发 `sfp_ae`**；在已捕获 dmesg 中未见 15 s 之外的额外 `present_gpio...vendor` 报告（`p196-sfp2b-sfp-all.txt`、`p196-sfp2b-rescan.txt`）。
- `cat /proc/sfp_eeprom | head -2`：`sfp: present_gpio32=0 present_gpio49=0 scl=23 sda=24 eeprom_ok=1 byte0=03 ... vendor=OEM part=XP-DG10-1.5m serial=L519A26082700021`；`bytes0_15=03042100000000000400000067000000`。
- `DIAG tx` 计数 = **0**（p196 与 p196off 均为 0，修复生效，dmesg 未被 DIAG 刷屏）。
- `dmesg` 无 `Oops/BUG:/panic/Call Trace`；WiFi/hostapd 启动有 2 条既有 `dhd/dev_addr_check` WARNING（`CPU 0 PID 2562 @42.748`、`CPU 1 PID 2603 @49.832`，与 p190/p191/p194m 同源，非本次回归）。
- netifd：仅见 `m3lan1/m3lan4/lo/br-lan link is up`、`Interface 'lan' has link connectivity`，**无** `Interface 'lan' is now down`；最终 `ifstatus lan` up/pending=false。

## 5. Windows if27 与 ping

| 项 | p196 | p196off |
|---|---|---|
| if27 Status / LinkSpeed / Media | `Disconnected / 0 bps / Disconnected`（AdminStatus Up） | `Disconnected / 0 bps / Disconnected`（AdminStatus Up） |
| if27 IPv4 | `192.168.1.101/24 Manual`（另有 APIPA `169.254.187.85/16`） | 同 |
| if27→`.77` ping | 未执行（link down） | 未执行（link down） |
| if20→`.77` ping（`-S .1.100`） | **5/5（0% 丢包）** | **5/5（0% 丢包）** |
| LAN m3lan1 | carrier=1、MAC 7d:3c、UP,LOWER_UP master br-lan；`ifstatus lan` up=true pending=false | carrier=1、MAC 7d:3c；hostapd×3 |

## 6. p196off 对照（1 轮冷启）

- 冷启：`TAG=p196off`，CFE `set_port 1`→`ldt` 7661 B→`r`；`booted True`，串口 30112 B（`board-p196off.log`）。
- 计数：`dmesg | grep -c 'sfp_ae'` = **0**（无 `sfp_ae:`/`SFP AE` 行）；`DIAG tx` = **0**；`m3-2026-12-31-p196 loaded` ×2；`Oops|BUG:|panic|Call Trace` = **0**。
- EEPROM：`vendor=OEM part=XP-DG10-1.5m serial=L519A26082700021`、`byte8=04`、`scl=23/sda=24` 正常；dmesg 有 `sfp:` 扫描/81 s 前后周期重扫 EEPROM，无 `sfp_ae`。
- LAN/WiFi：m3lan1 carrier=1、MAC `20:78:52:c9:7d:3c`；hostapd 进程 3 个；host ping if20→.77 **5/5**。
- if27：仍 `Disconnected / AdminStatus Up / 0 bps`，IP `192.168.1.101/24` + APIPA。
- 结束 HA off：`V=234 W=12 mA=51`（p196 为 `V=233 W=5 mA=21`；p196 HA off 时 `switch_p_7_1=on`，p196off 时 `switch_p_7_1=on`；两次均 `entity off / siblings on_p_2_1=off / board ping FAIL`）。

## 7. 日志与文件索引

- 串口/启动：`logs/board-p196.log`、`logs/board-p196-console.txt`、`logs/board-p196off.log`、`logs/board-p196off-console.txt`
- p196 SFP/台架：`logs/p196-sfp2b-sfpae-full.txt`、`p196-sfp2b-dmesg-sfpae.txt`（同源）、`p196-sfp2b-counts.txt`、`p196-sfp2b-sfp-all.txt`、`p196-sfp2b-rescan.txt`、`p196-sfp2b-scan.txt`、`p196-sfp2b-dmesg-tail.txt`、`p196-sfp2b-lan.txt`、`p196-sfp2b-m3lan1.txt`、`p196-sfp2b-hostapd-status.txt`、`p196-sfp2b-wifi.txt`、`p196-sfp2b-wifi2.txt`、`p196-sfp2b-wifi-ubus.txt`
- p196 主机：`logs/p196-sfp2b-if27-after.txt`、`logs/p196-if27-pre.txt`、`logs/p196-if27-config.txt`、`logs/p196-sfp2b-if20-ping.txt`、`logs/p196-ha-pre.txt`、`logs/p196-sfp2b-ha-off.txt`
- p196off：`logs/p196off-sfp2b-counts.txt`、`p196off-sfp2b-lan.txt`、`p196off-sfp2b-dmesg.txt`、`p196off-sfp2b-if27-after.txt`、`p196off-sfp2b-if20-ping.txt`、`p196off-sfp2b-ha-off.txt`
- 哈希：`logs/p196-sfp2b-artifacts.txt`

## 8. 下一步建议

1. **定位 `XPCSRX_IDLERAM_INIT` 轮询超时**：`off=0x108` 位 0x10（`val=0x0`）未置位；核对写入地址/位定义、等待延时（p196 从 32.324 到 33.374 约 1.05 s 超时）以及是否需要先释放/复位 XPCS RX 后再初始化 idle RAM。
2. 该步成功后再看 `XPCSRX_RX_STATUS=0x0`、`CWLOCK=0`、`CWLOSS=0`；当前即使 SERDES_STATUS 已 `0x7d`（6/6），XPCS 未 lock，if27 仍 `Disconnected 0 bps`。
3. 保持回滚路径验证：p196 失败后 AAPCS/GPIO59 与 WAN_TOP/EPON_TOP/XPCSRX/XPCSTX/XIF 全部回 before，p196off 零 `sfp_ae` 写入，可继续作为安全基线。
