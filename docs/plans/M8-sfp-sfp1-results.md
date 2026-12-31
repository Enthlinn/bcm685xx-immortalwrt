# M8 SFP-1：上板只读探测 EEPROM（p193）结果

日期：2026-12-31（Asia/Shanghai）；镜像：`k618p193.elf`（md5 `172d71cbd81683e6c5a9073d914496a9`）+ `k618p193.dtb`（md5 `3e9ecab1…`）；日志：`port/owrt-test/logs/board-p193*.log`、`p193-sfp.txt`、`p193-dmesg-sfp*.txt`、`p193-sfp-cat.txt`、`p193-postcheck.txt`、`p193-ha-off.txt`、`p193-if27.txt`。

## 结论

- **present_gpio32=0 / present_gpio49=0**：SFP 模块在位（GPIO32 低），LOS/信号脚为低。
- **eeprom_ok=1**（0x50 读成功，SCL=23/SDA=24）；`byte0=03 byte1=04 byte2=21 byte3=00 byte6=00 byte8=04 byte9=00 byte12=67`，vendor=`OEM`、part=`XP-DG10-1.5m`、serial=`L519A26082700021`（日期码 `260904`）。
- **类型判读**：SFP+ 10GBASE-CU 无源铜缆 DAC（1.5 m，10.3 GBd），非光模块、非 PON BOSA。连接器 `0x21`=Copper cable；`byte8=0x04` 与仓库 4.19 旧观测一致（曾标注 10GBASE-CU）；料号和 `byte12=0x67` 一致指向 10G DAC。
- pinmux：初始 `mux_lsb=0x5018, mux_cmd=0x21`；候选对 26/25 预测试 `not-gpio`，代码写入 pin26（`0x5018→0x501a`）与 pin25（`0x501a→0x5019`）后重测仍 `not-gpio`、放弃该对（日志未打印恢复 pinmux）；23/24 预测试 `gpio-ok`，未写 pinmux。全程未动 GPIO17/59/63 等激光/电源脚，未写 EEPROM。
- 异常：`sfp_scan=1` 但 init 自动扫描无 `sfp:` dmesg；手动 `cat /proc/sfp_eeprom` 触发成功。每次 cat 会重扫并追加日志。
- 回归/收尾：6.18.69，0 Oops/BUG/panic；无 mmcblk/EXT4；Windows 对端 if27（Ethernet 9，Intel X520-2 #2）冷启前后均 Disconnected / 0 bps；HA off W=0 mA=0，board closed/ping FAIL。

## 输出摘要（完整见 p193-sfp.txt）

```
sfp: present_gpio32=0 present_gpio49=0 scl=23 sda=24 eeprom_ok=1 byte0=03 byte1=04 byte2=21 byte3=00 byte8=04 byte9=00 vendor=OEM part=XP-DG10-1.5m serial=L519A26082700021
sfp: bytes0_15=03042100000000000400000067000000
sfp: sff byte0=03 byte1=04 byte2(conn)=21 byte3(compl)=00[...] byte6=00[...] bytes8_10=04,00,00 ext36=00
```

## 下一步建议

- SFP-1 只读判据通过；模块为铜 DAC，不涉及光 BOSA/AE 激光，SFP-2 若做 10GBASE-CU 链路需按 DAC/SerDes 路径设计（仍需 SFP-2 单独授权）。
- 修正自动扫描时序/日志（或确认 init 调用点）；评估 26/25 pinmux 写入未恢复是否需在失败路径回滚到 `0x5018`。
