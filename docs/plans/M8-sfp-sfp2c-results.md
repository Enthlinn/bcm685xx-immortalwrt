# M8 SFP-2c 上板结果：p197 分阶段 XIF/XPCSRX/XPCSTX 实验（A–F 全 idle-RAM 超时）

日期：2026-12-31 04:31–04:36（UTC+8），1 轮冷启；未跑 p197off（p196off 已证零写）。

## 1. 产物与配置

- `port/owrt-test/k618p197.elf`：md5 `c4fec7460d82c4599b2002e7baeb6a97`（sha256 记录见 `p197-sfp2c-artifacts.txt`），大小 43,425,800 B；`k618p197.dtb`：md5 `3e9ecab17c3cfdecfec12f151f0342bc`，sha256 `910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5`（同 p190 dtb）。已复制到 tftproot 并校验 md5。
- 冷启：`TAG=p197 python3 port/owrt-test/p125_boot.py`（`IFINDEX=20 SET_PORT=1`）；CFE `set_port 1`（status 0）→ `ldt 192.168.1.100:k618p197.dtb` Finished 7661 B → `r ...k618p197.elf`；`booted True panic False`，串口保存 30330 B（`board-p197.log`）。
- 启动模块参数（dmesg loaded 行）：`stage=3 enable_writes=1 lport_ports=0x13 nd_lport_mask=0x13 phy_init=1 phy_poll=60 phy_poll_interval_ms=100 phy_wait_ms=30000 link_cfg=1 netdev_mode=1 diag=0 pon_mode=ae10 pon_laser=1`（`diag87=0 ring34=-1 tcam_trap=0 early_trace=0`）。
- 时间线：
  - `17.163989` / `17.164012`：`m3-2026-12-31-p197 loaded` ×2。
  - `33.458751`：`xrdp_m3: p197 SFP AE request pon_mode=ae10 pon_laser=1`；`33.458761` `present=1 GPIO32_raw=0 GPIO49_sigdet=0`；`33.474` EEPROM `byte0=03 byte2=21 byte8=04`、before、GPIO59、sequence start、`RESCAL_STATUS_0=06000013 done=1`、`CDR_STATUS=0x1 cdr_lock=1`、`CDR_INTEG=0x4800`、staged 说明。
  - `35.588`（A）→ `36.648`（B）→ `37.708`（C）→ `39.818`（D）→ `40.878`（E）→ `41.938`（F）：每阶段约 1.05–2.11 s，全部 `XPCSRX_IDLERAM_INIT poll timeout off=0x108 val=0x0 mask=0x10 want=0x10`。
  - `41.938` F 继续 tail：`XPCSTX_NOTRDY poll timeout off=0x0 val=0xa mask=0x8 want=0x0`（`42.948`）后出最终 after/verdict；`44.457` `bring-up FAILED rc=-5; rolling back`；rollback 全部回 before；`xrdp_m3: p197 SFP AE done rc=-5 (LAN/WiFi continue regardless)`。

## 2. A–F 阶段实验与首次 idle-RAM DONE

**结论：A–F **没有任何阶段** idle-RAM INIT DONE；六阶段全部在 `XPCSRX_IDLERAM_INIT`（XPCSRX[0x108] bit 0x10）超时。**

| 阶段 | 实验（XIF/XPCS 配置） | idle-RAM | 该阶段回读摘要（RESET/CONTROL/CLKPRG；XIF/XPCSRX/XPCSTX） |
|---|---|---|---|
| A | `RESET=0x71` + 等 1 s | **timeout**（35.588） | `RESET=00000071 CONTROL=00000003 CLKPRG=00000000/00000000`；`XIF[00]=00024083 [154]=02 [158]=00100034 [15c]=4a`；`XPCSRX[00]=1 [0c]=90 [10]=10 [108]=0`；`XPCSTX[00]=00000808 [48]=0` |
| B | `RESET=0x79`（+CLKPRG [0x1000]） | **timeout**（36.648） | `RESET=00000079 CONTROL=00000003 CLKPRG=00000000/00001000`；其余同 A；`XPCSRX[108]=0` |
| C | `RESET=0x7d` | **timeout**（37.708） | `RESET=0000007d CONTROL=00000003 CLKPRG=00000000/00001000`；其余同 A；`XPCSRX[108]=0` |
| D | `XIF[00]=0x240f3` + 等 1 s（RESET 回 0x71） | **timeout**（39.818） | `RESET=00000071 CONTROL=00000003 CLKPRG=00000000/00000000`；`XIF[00]=000240f3 [154]=02 [158]=00100034 [15c]=4a`；`XPCSRX[108]=0` |
| E | CLKPRG `0/0 → 0/0x1000` | **timeout**（40.878） | `p197[E] CLKPRG old=00000000/00000000 new=00000000/00001000`；回读 `RESET=00000071 ... CLKPRG=00000000/00000000`、`XIF[00]=00024083`；`XPCSRX[108]=0` |
| F | 继续 tail（continue-on-timeout，按 4.1.45 XifInitXpcsRx） | **timeout**（41.938，1 s 后继续） | F 再测：`XIF[00]=00024083 [158]=00100034`；`XPCSRX[0c]=90 [10]=10 [108]=0`；`XPCSTX[00]=808 [48]=0` → **`XPCSTX_NOTRDY timeout off=0x0 val=0xa mask=0x8 want=0x0`** → 随后 `XIF[00]=000240f3 [158]=00100035`、`XPCSRX[0c]=00000094 [10]=00000014 [48]=0`、`XPCSTX[00]=0000426b [48]=00000002` |

> `XPCSTX_NOTRDY`：`off=0x0 val=0xa mask=0x8 want=0x0`，即等待 bit3 清零但读值 0xa 仍带 0x8，超时。

## 3. 最终 after、verdict、tail、回滚（原文）

```text
[   44.457313] sfp_ae: after  WAN_TOP[0x40]=00000000 [0x44]=00000000 [0x48]=0100003e [0x4c]=000000a4 [0x50]=00000105 [0x6c]=00060000 [0x94]=0000007d [0xb0]=00000002 [0xbc]=00000000 [0xcc]=00000000 [0xd4]=00000000
[   44.457325] sfp_ae: after  EPON_TOP[0x00]=01baddad [0x04]=00000071 [0x10]=00000003 XPCSRX[0x00]=00000001 [0x04]=00000000 [0x0c]=00000000 [0x10]=00000094 [0x48]=00000014 [0x5c]=00000000 [0x108]=00000000 XPCSTX[0x00]=0000426b [0x48]=00000002 XIF[0x00]=000240f3 [0x154]=00000002 [0x15c]=0000004a
[   44.457337] sfp_ae: verdict(mid=00000043) SERDES_STATUS=0000007d ok_bits=6/6(PLL0=1 RXCLK=1 TXCLK=1 RX_LOCK=1 ENERGY=1 SIGDET=1 PMI_ERR=0) PLL0_CAL=0x108 XPCSRX_RX_STATUS=0x0 CWLOCK=0 CWLOSS=0 XPCSRX_INT_STAT=0x0
[   44.457347] sfp_ae: bring-up FAILED rc=-5; rolling back (best effort)
[   44.457757] sfp_ae: GPIO59 restored dir=0 data=0
[   44.457765] sfp_ae: rollback WAN_TOP[0x40]=00000000 [0x44]=00000000 [0x48]=00000000 [0x4c]=00000000 [0x50]=00000000 [0x6c]=00060000 [0x94]=00000002 [0xb0]=00000006 [0xbc]=00000000 [0xcc]=00000000 [0xd4]=00000000
[   44.457776] sfp_ae: rollback EPON_TOP[0x00]=00000000 [0x04]=00000000 [0x10]=00000000 XPCSRX[0x00]=00000000 [0x04]=00000000 [0x0c]=00000000 [0x10]=00000000 [0x48]=00000000 [0x5c]=00000000 [0x108]=00000000 XPCSTX[0x00]=00000000 [0x48]=00000000 XIF[0x00]=00000000 [0x154]=00000000 [0x15c]=00000000
[   44.457796] xrdp_m3: p197 SFP AE done rc=-5 (LAN/WiFi continue regardless)
```

- 最终 verdict：`SERDES_STATUS=0x7d`、`ok_bits=6/6`（PLL0/RXCLK/TXCLK/RX_LOCK/ENERGY/SIGDET 全 1，PMI_ERR=0）；但 `XPCSRX_RX_STATUS=0x0`、`CWLOCK=0`、`CWLOSS=0`、`XPCSRX_INT_STAT=0x0`；**result=`FAILED rc=-5`**，回滚干净。
- 与 p196（`rc=-110`）相比：p197 在 F 阶段执行了 tail（XPCSTX 写入 `0x426b`/[0x48]=2，XPCSRX[0x0c]/[0x10]/[0x48] 变化，XIF[0x158] 步进、[0x00] 0x240f3），但 idle-RAM 六种配置均未置位，且 XPCSTX_NOTRDY 也超时；因此最终仍 `rc=-5`。

## 4. 回归 / 系统检查

- `dmesg | grep -E 'sfp_ae|p197'` 全量 40 行：`p197-sfp2c-sfpae-all.txt`（另 `p197-sfp2c-sfpae-full.txt`、`p197-sfp2c-tail-cmds.txt`）。
- `dmesg | grep -c 'DIAG tx'`：**0**（`p197-sfp2c-checks.txt`）。
- `dmesg | grep -c 'p197 loaded'`：**2**；`dmesg | grep -cE 'Oops|BUG:|panic|Call Trace'`：**0**。
- `m3lan1`：`6: m3lan1: <BROADCAST,MULTICAST,UP,LOWER_UP> ... master br-lan state UNKNOWN`，MAC `20:78:52:c9:7d:3c`；`ifstatus lan`：`up=true pending=false available=true l3_device=br-lan proto=static device=br-lan`，`192.168.1.77/24`。
- WiFi：`ps` hostapd 3 个（PID 2538/2580/2626）；`ubus list | grep hostapd`：`hostapd`、`hostapd.wl0`、`hostapd.wl1`、`hostapd.wl2`（`ubus call ... status` 返回 Method not found）；`/var/log/messages` 与 dmesg 中 `AP-ENABLED` 关键字计数 **0**（与 p196 相同：无该日志字符串，但 3 进程/3 ubus 对象在）。
- `/proc/sfp_eeprom | head -2`：`present_gpio32=0 present_gpio49=0 scl=23 sda=24 eeprom_ok=1 ... vendor=OEM part=XP-DG10-1.5m serial=L519A26082700021`；`bytes0_15=03042100000000000400000067000000`。
- SFP 周期重扫：dmesg `tail` 显示 `89.090` 再次 mux/pinmux 探测（scl=26/sda=25 not-gpio → scl=23/sda=24 gpio-ok、`eeprom read ok byte0=03 byte2=21`），**未见新的 vendor 报告行、未再次触发 `sfp_ae`**。
- Windows if27（以太网 9）：`Status=Disconnected / LinkSpeed=0 bps / MediaConnectionState=Disconnected`；IPv4 `192.168.1.101/24`（Tentative，另有 APIPA `169.254.187.85/16`），未 Up；因 link down 未执行 if27→.77 ping。
- if20→`.77`：`ping -n 5 -S 192.168.1.100 192.168.1.77` **5/5（0% 丢失，<1ms，TTL=64）**（`p197-sfp2c-host.txt`）。
- HA：off 前 `entity on / siblings on_p_2_1=on switch_p_7_1=on / V=237 W=11 mA=46`；HA off 后 13 s `entity off / siblings on_p_2_1=off switch_p_7_1=on / V=237 W=11 mA=46`；host ping after off 100% 丢包（`From 192.168.1.2 Destination Host Unreachable`）。**计量 W 在 off 前后同为 11、sibling `switch_p_7_1` 仍 on**，既有 HA 异常持续（`p197-sfp2c-ha-off.txt`）。

## 5. 日志索引

- `port/owrt-test/logs/board-p197.log`、`p197-boot.out`
- `p197-sfp2c-sfpae-all.txt`（40 行全量）、`p197-sfp2c-sfpae-full.txt`、`p197-sfp2c-tail-cmds.txt`
- `p197-sfp2c-checks.txt`、`p197-sfp2c-wifi-ubus.txt`、`p197-sfp2c-host.txt`、`p197-sfp2c-ha-off.txt`、`p197-sfp2c-artifacts.txt`

## 6. 下一步建议

1. 六种 XIF/XPCS 写入组合都不影响 `XPCSRX[0x108]` bit0x10（始终读到 0x0），说明问题不在 RESET 值/XIF 0x24083 vs 0x240f3/CLKPRG 0x1000；需核对 XPCSRX 基址/寄存器偏移（`0x108` 是否真是 IDLERAM_INIT）或初始化前置条件（例如 XPCS RX 复位释放、PCS 时钟/数据路径使能、XPCSRX[0x00]/[0x0c]/[0x10] 的写序/自清除位）。
2. 若 `XPCSTX_NOTRDY` 的 `off=0x0 mask=0x8 want=0x0` 位定义无误，其值 0xa 恒含 bit3 也提示 XPCSTX 侧时钟/复位依赖未满足；建议把 `XPCSTX[0x00]`/`XPCSRX[0x0c]` 的位定义与寄存器手册对照。
3. 已验证失败回滚干净、DIAG tx=0、LAN/WiFi/DIAG 回归正常；确认 idle-RAM 置位后可再用 p197 继续 F tail 之后的验证与数据面。
