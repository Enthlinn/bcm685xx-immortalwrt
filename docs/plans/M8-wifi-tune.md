# M8-WF1 W1/W2 板测与 hostapd 模板调优报告（2026-12-30）

> 范围：W1 `wl0`(ch36) 吞吐基线；W2 `hostapd` 模板 HT/VHT/WMM 调优与三 radio 对照验证。
> 约束遵守：**未修改** `immortalwrt/files/`、`port/owrt-test/wifi-userland/`、`MD5SUMS` 或任何现有源码/系统文件；板端改动均在 p180d TFTP 内存启动的 tmpfs 上（重启即消失），未写 eMMC。草稿放 `port/wifi/m8-drafts/`，本文只记录证据与结论。
> 关联：`port/xrdp/analysis/m8-wifi-prep.md`（离线能力/字段/GBPM 预研）、`docs/plans/M8-wan-wifi.md:25-26`、`docs/plans/M8-PLAN.md:113`、`docs/plans/M8-coex-e4.md`。

## 1. 结论摘要

| 项 | 结果 | 置信度 |
|---|---|---|
| W1 `wl0` ch36 原始模板基线 | 60s host 侧 **DL1 252.73 / DL4 254.65 / UL1 160.02 / UL4 212.83 Mbps**，Link speed 286 Mbps，0 serial err | 高（实测） |
| W2 5G VHT80（wl0 ch36，`recommended`） | 60s **DL1 564.02 / DL4 893.86 / UL1 374.15 / UL4 727.95 Mbps**，Link speed **1200 Mbps**（phone 报 11ax）；phone 侧 12s 复核 **510.9 Mbps 单流 / 737.3 Mbps 4 并发** | 高（实测，host 与 phone 双侧） |
| W2 2G HT20（wl2 ch6，`recommended`） | AP-ENABLED（`ieee80211n=1`、`ht_caps_info=000c`）；phone 侧 12s **DL 单流 132.7–148.3 Mbps / 4 并发 119.25–202.1 Mbps**（p65 基线 108.82/108.47） | 中高（phone 侧实测；host 侧计数受 wl2 tx_drop 影响，不可直接用） |
| W2 5G `wl1` ch149 | hostapd 可 ENABLED 但 phone 未扫到/未连接；切回后 `wl1` 卡 `RADIO=4`；与 `nvram-unit1` 有关，**无手机吞吐结论** | 中（未达成验收，需冷启重测） |
| `ieee80211ax=1`/HE | **当前 p180d dhd 不支持 5G 40/80MHz HE**，hostapd 报 `40/80 MHz channel width is not supported in 5/6 GHz`；推荐配置不启用 | 高（实测错误） |
| `verify.sh` | 离线模拟替换 4 模板 + `MD5SUMS` 后 **PASS=243 FAIL=0 WARN=0**；不应改变 243 期望值 | 高（实测） |
| P1 风险 | 在 wl0/wl2 同 bridge 且 AP-ENABLED 状态下执行 `start-wifi.sh -i wl2 -b br-lan stop` 期间触发内核 bridge oops/panic：`br_get_link_af_size_filtered+0x148`；板随后 `Reboot failed -- System halted` | 高（串口实录） |

**一句话结论**：W2 的核心目标已达成——5G 模板用 `HT40 + VHT80(ac, 无 HE)` 使 wl0 从 286 Mbps PHY / ~253×2 Mbps 提升到 1200 Mbps PHY / DL4 ~894 Mbps（phone 侧 ~737 Mbps），2.4G 模板在 wl2 上也把 phone 侧 DL 从 ~108 Mbps 提升到 ~119–202 Mbps；但 `wl1` ch149 与 2G open 模板未完成验证，且发现 wl2 bridge stop/start 的内核 panic 需在 W3/W4 自动化前处理。

## 2. 主机/板端前置与环境

- 镜像：p180d（p180 + DTB loglevel4），TFTP 内存启动；Linux 6.18.69；板 6.18 已起（`docs/plans/M8-coex-e4.md`）。
- dhd：手工 `insmod /lib/modules/6.18.69/dhd.ko iface_name=wl dhd_mac_base=20:78:52:c9:7d:37`，产生 `wl0`(.39)/`wl1`(.3d)/`wl2`(.41)，三张独立 PCIe radio：
  - `phy0` ↔ `80040000.pcie` / `0000:01:00.0`（wl0，5G）
  - `phy1` ↔ `80050000.pcie` / `0001:01:00.0`（wl1，5G）
  - `phy2` ↔ `80060000.pcie` / `0002:01:00.0`（wl2，2.4G）
- 数据面：E4 拓扑；`xrdp_m3_probe` 已加载，`m3lan1`/`br-lan` 192.168.1.77；板端 `start-wifi.sh` 不加载 dhd（`immortalwrt/files/usr/sbin/start-wifi.sh:3-4`）。
- 宿主：Windows Realtek PCIe GbE 192.168.1.100；HTTP 下载服务 `:8104/big200.bin`（200MB）、上传服务 `:8105`；端口代理已通（E4 建立）。
- 手机：Redmi Note 12 Turbo，adb 序列 `54548837`；BSSID 锁定验证见各测试。
- 隧道/串口：relay `COM9` 写 `/mnt/c/temp/serial.log`；板端 helper `/tmp/wf1_board.py`；测试 runner `port/owrt-test/logs/p180d-wf1-run.py`。
- 注意：本轮曾因工具命令长度超过串口 helper 上限导致 `insmod` 参数被截断、短暂出现 `w0/w1/w2`；已 `rmmod/insmod` 恢复 `wl0/1/2`。后续板上长命令请拆短。

## 3. hostapd 模板与 dhd/radio 能力核对（W2 字段依据）

### 3.1 当前仓库模板现状（只读）

| 模板 | 现状 | 证据 |
|---|---|---|
| 5G WPA2 | 仅 `hw_mode=a`、`channel=36`、`wmm_enabled=1` + WPA2；缺 `ieee80211n/ac`、HT/VHT、中心频点 | `immortalwrt/files/etc/wifi/hostapd-5g-wpa2.conf:6-16` |
| 5G open | 同上且 `wmm_enabled=0`，无 WPA | `immortalwrt/files/etc/wifi/hostapd-5g.conf:6-12` |
| 2G WPA2 | `hw_mode=g`、ch6、`wmm_enabled=1`；缺 `ieee80211n` | `immortalwrt/files/etc/wifi/hostapd-wpa2.conf:6-16` |
| 2G open | 同上且 `wmm_enabled=0`；缺 `ieee80211n` | `immortalwrt/files/etc/wifi/hostapd-2g.conf:6-13` |

因此默认运行只有 802.11a/g 20MHz（hostapd 初始状态 `ieee80211n=0 ac=0 ax=0`，phone 仅 286 Mbps PHY 上限）；open 模板还因 `wmm_enabled=0` 不满足 11n/11ac 的 WMM 条件。

### 3.2 dhd/radio 实测能力

- `hostapd_cli status` 在原始模板下：`ieee80211n=0 ieee80211ac=0 ieee80211ax=0`、无 `ht_caps_info`/`vht_caps_info`。
- 仅加 `ieee80211n=1`：AP 可启动，`secondary_channel=0`、`ht_caps_info=000c`。
- 加 `ieee80211n=1 + ht_capab=[HT40+]`：`secondary_channel=1`、`ht_caps_info=000e`。
- 加 `ieee80211n=1 + ht_capab=[HT40+] + ieee80211ac=1 + vht_oper_chwidth=1 + vht_oper_centr_freq_seg0_idx=42`（**不设 ax**）：AP 启动成功，`secondary_channel=1`、`ieee80211ac=1`、`vht_oper_chwidth=1`、`vht_oper_centr_freq_seg0_idx=42`、`vht_caps_info=00000000`、`rx/tx_vht_mcs_map=ffaa`、`ht_caps_info=000e`；on-air 侧 phone 报告 `Link speed 1200 Mbps`、`Wi-Fi standard 11ax`、`Frequency 5180 MHz`、`RSSI -27~-29`。说明 80MHz 宽度实际生效；`vht_caps_info=00000000` 是 dhd 上报的 VHT cap 字段为空（不等于未启用 VHT）。
- 加 `ieee80211ax=1`（无论是 HE80 全开还是与 VHT80 组合）hostapd 均拒绝启动：`40/80 MHz channel width is not supported in 5/6 GHz` / `Could not set channel`。说明当前 dhd wiphy 的 HE 5G 40/80 宽度集未上报；**HE 字段必须条件化**，不能在当前镜像默认启用。
- 条件化规则（后续 W3/W4 若 dhd 变化）：仅当 `iw phy`/hostapd `status` 证明 `ieee80211ax=1` 可启动且能设置 80MHz（`he_oper_chwidth=1` + `he_oper_centr_freq_seg0_idx`）时再启用；否则保持 `ac + vht_oper_chwidth=1`。
- `country_code`/`channel`：保留原模板 `country_code=US`；ch36 对应 5G 低段。wl1 ch149 需求见 §5.3；`start-wifi.sh -C` 只替换 `channel=`，不替换 `vht_oper_centr_freq_seg0_idx`（`immortalwrt/files/usr/sbin/start-wifi.sh:235-262`）。

### 3.3 W2 推荐配置（canonical 草案，均在 `port/wifi/m8-drafts/`）

**5G WPA2**：`port/wifi/m8-drafts/hostapd-5g-wpa2.recommended.conf:1-25`

```ini
interface=wl0
driver=nl80211
ctrl_interface=/var/run/hostapd
ssid=bgwtest
hw_mode=a
channel=36
country_code=US
ieee80211n=1
ht_capab=[HT40+]
ieee80211ac=1
vht_oper_chwidth=1
vht_oper_centr_freq_seg0_idx=42
wmm_enabled=1
macaddr_acl=0
auth_algs=1
ignore_broadcast_ssid=0
wpa=2
wpa_passphrase=bgwtest1234
wpa_key_mgmt=WPA-PSK
rsn_pairwise=CCMP
```

**5G open**：`port/wifi/m8-drafts/hostapd-5g-open.recommended.conf:1-18`（同上去掉 `wpa*` 段；保留 `wmm_enabled=1`）。

**2G WPA2**：`port/wifi/m8-drafts/hostapd-2g-wpa2.recommended.conf:1-18`

```ini
interface=wl0
driver=nl80211
ctrl_interface=/var/run/hostapd
ssid=bgwtest
hw_mode=g
channel=6
country_code=US
ieee80211n=1
wmm_enabled=1
macaddr_acl=0
auth_algs=1
ignore_broadcast_ssid=0
wpa=2
wpa_passphrase=bgwtest1234
wpa_key_mgmt=WPA-PSK
rsn_pairwise=CCMP
```

**2G open**：`port/wifi/m8-drafts/hostapd-2g-open.recommended.conf:1-14`（同上去掉 `wpa*` 段，保留 `ieee80211n=1 wmm_enabled=1`）。

字段依据小结：
1. `ieee80211n=1`/`ieee80211ac=1`：原模板缺失，且 hostapd binary 支持这两个 key（`verify.sh:198-247` 检查 key 存在）；是进入 HT/VHT 的前提。
2. `ht_capab=[HT40+]`：实测 `secondary_channel=1` 且 phone 1200Mbps 所需；回退为 20MHz 时删除（`variants/5g-ht20-n.conf`）。
3. `vht_oper_chwidth=1` + `vht_oper_centr_freq_seg0_idx=42`：ch36 的 80MHz 中心频率；ch149 必须用中心 155（`alt-ch149/`），不能只改 channel。
4. `wmm_enabled=1`：HT/VHT 必须；原 5G/2G open 为 0（`hostapd-5g.conf:8`、`hostapd-2g.conf:9`）。
5. `ieee80211ax=1`/`he_*`：**不默认启用**，因已实测失败；条件化见 §3.2。
6. 不设 `require_ht/vht`，兼容旧客户端；不新增 6GHz/11be/WPA3（不在当前范围）。

## 4. W1 基线（wl0 ch36 原始模板）

### 4.1 板端步骤（已执行）

1. 确认 p180d 已 boot、dhd 已加载：`lsmod | grep '^dhd '`、`ip -o link | grep wl`、`wl -i wl0 status`。
2. 启动原模板 AP（或先备份原 `/etc/wifi/hostapd-5g-wpa2.conf` 为 `/tmp/...orig.conf`）：
   ```sh
   start-wifi.sh -i wl0 -m 5g -s bgwtest -p bgwtest1234 -b br-lan start
   hostapd_cli -i wl0 status | grep -E '^state=|^channel=|^ieee80211|^ht_caps|^vht_oper'
   ```
3. 手机强制连 wl0 BSSID `20:78:52:c9:7d:39`（需先扫到、再 `cmd wifi set-wifi-enabled disabled/enabled` 或保证 BSSID 已锁定；见 §5.2）。
4. 跑 60s 单流/4并发 DL/UL（runner）：
   ```sh
   TAG=p180d-wf1-baseline python3 port/owrt-test/logs/p180d-wf1-run.py
   ```
   观测：host NIC `Get-NetAdapterStatistics` 字节增量（`host_bytes`）、板 `/proc/net/dev` 的 `m3lan1/wl0` 字节与 drop、phone `cmd wifi status`（BSSID/RSSI/Link speed/Frequency/Thermal）、`/mnt/c/temp/serial.log` 的 oops/timeout 行、`hostapd_cli -i wl0 status/all_sta`、`/proc/interrupts`。

### 4.2 结果

日志：`port/owrt-test/logs/p180d-wf1-baseline.log/.json`（60s/项）。

| 测试 | host 侧 Mbps | phone pre/post | 板端观测 |
|---|---:|---|---|
| DL1 | **252.73** | BSSID .39 / 5180 / 286 Mbps / RSSI -19 | wl0 drop 0 |
| DL4 | **254.65** | 同上，RSSI -21 | wl0 tx_drop 少量（吞吐~253） |
| UL1 | **160.02** | 同上 | 0 err |
| UL4 | **212.83** | 同上 | 0 err |

结论：原始模板在 wl0 ch36 只能跑到约 253 Mbps（受 286Mbps PHY 限制，接近 p65 wl1 ch149 的 176/203/220 的三 radio 基线水平）；这也说明 **W1 基线已建立**，无需改 dhd/xrdp 参数。p65 对照基线见 `port/wifi/REPORT.md:95-96`（wl1 176.10/203.23/220.37，wl2 108.82/183.35；对照 `docs/plans/M8-wan-wifi.md:21`）。

## 5. W2 模板调优板测

### 5.1 5G VHT80（wl0 ch36，最终推荐配置）

板端步骤（实际执行）：
```sh
cp /etc/wifi/hostapd-5g-wpa2.conf /tmp/hostapd-5g-wpa2.orig.conf
wget -q -O /etc/wifi/hostapd-5g-wpa2.conf http://192.168.1.100:8104/hostapd-5g-wpa2.recommended.conf
start-wifi.sh -i wl0 -m 5g -s bgwtest -p bgwtest1234 -b br-lan restart  # 或 stop + start
hostapd_cli -i wl0 status
```
实测 hostapd 状态：`state=ENABLED`、`secondary_channel=1`、`ieee80211n=1`、`ieee80211ac=1`、`ieee80211ax=0`、`vht_oper_chwidth=1`、`vht_oper_centr_freq_seg0_idx=42`、`ht_caps_info=000e`、`vht_caps_info=00000000`、`bssid .39`。
手机连到 wl0：`Wi-Fi standard 11ax`、`Link speed 1200 Mbps`、`Frequency 5180 MHz`、`RSSI -27~-29`、`thermal 0`。

runner（`TAG=p180d-wf1-w2vht80`，60s/项，日志 `port/owrt-test/logs/p180d-wf1-w2vht80.log/.json`）：

| 测试 | host 侧 Mbps | host_bytes | 板端 wl0 关键计数 | serial err |
|---|---:|---:|---|---:|
| DL1 | **564.02** | 4,230,178,709 | wl0 tx 与 host 基本一致，drop≈0 | 0 |
| DL4 | **893.86** | 6,703,996,657 | wl0 tx_drop=57,?（<2%，吞吐≈880+） | 0 |
| UL1 | **374.15** | 2,806,140,257 | 0 err | 0 |
| UL4 | **727.95** | 5,459,623,027 | wl0 rx_drop=4,013（少量） | 0 |

phone 侧复核（12s，`curl -w '%{speed_download} %{size_download} %{time_total}'`）：
- 单流：`63,858,827 B/s` = **510.9 Mbps**（200MB 文件 3.284s 完成）。
- 4 并发：`26,301,091 + 22,162,553 + 21,894,246 + 21,804,787 = 92,162,677 B/s` = **737.3 Mbps**。

结论：VHT80 生效，相对 W1 基线（253/255 Mbps）提升 >2×；host 与 phone 双侧均远超 203 Mbps 门槛。host 侧略高于 phone 侧是因为 host 计数含 TCP/重传与文件切换开销，但两端口径均足够。

### 5.2 wl2 2.4G HT20（ch6，最终推荐配置）

板端步骤：
```sh
wget -q -O /etc/wifi/t2g-wpa2-w2.conf http://192.168.1.100:8104/hostapd-2g-wpa2.recommended.conf
start-wifi.sh -i wl2 -m 2g -s bgwtest -p bgwtest1234 -b br-lan \
  -c /etc/wifi/t2g-wpa2-w2.conf start
hostapd_cli -i wl2 status
```
实测：`state=ENABLED`、`freq=2437`、`channel=6`、`secondary_channel=0`、`ieee80211n=1`、`ieee80211ac=0`、`ht_caps_info=000c`、`bssid .41`。手机连接 .41（需 Wi-Fi 开关切换后 `connect-network ... -b`，因为 `cmd wifi disconnect` 不可用；`connect-network -b` 在本机不能直接从另一个 BSSID 切过去）：`SSID bgwtest`、`BSSID .41`、`RSSI -12`、`2437MHz`、`Link speed 286Mbps`。

runner（`TAG=p180d-wf1-w2vht80-wl2`，日志 `port/owrt-test/logs/p180d-wf1-w2vht80-wl2.log/.json`）：
- host 侧 DL1 203.24 Mbps / DL4 212.23 Mbps（60s）；**但 wl2 tx_drop 达 475,897 / 912,303，wl2 tx 字节仅 804MB/219MB，而 m3lan1 rx 为 1.52GB/1.59GB**，说明 host 侧计数严重高估转发成功量，不能作为验收依据。
- phone 侧实测（12s）：
  - DL 单流 1：`16,586,972 B/s` = **132.7 Mbps**（199,028,574 B）；
  - DL 4 并发 1：`14,906,298 B/s` = **119.25 Mbps**；
  - 复测：单流 `18,535,483 B/s` = **148.3 Mbps**；4 并发 `25,266,151 B/s` = **202.1 Mbps**。
  均高于 p65 wl2 基线 108.82/108.47 Mbps；但 4 并发波动较大（119–202），且 wl2 tx_drop 高，属“带宽改善但 2.4G 空口/队列有丢包压力”。

### 5.3 wl1 ch149 与 nvram 发现（未完成）

- p65 三 AP 基线中 wl1 ch149 BSSID .3d 实测 176.10/203.23/220.37 Mbps，link 286 Mbps（`port/owrt-test/logs/p65-perf-wl1.txt`）。
- p180d 上首次以原始 `/etc/wifi/t5g-d-149.conf`（channel=149、center=155）启动 wl1：hostapd `ENABLED / freq 5745 / channel 149 / bssid .3d`；但 phone 扫描结果无 5745 项，强制 `connect-network -b .3d` 仍停在 wl0；之后 `start-wifi -i wl1 stop` 再启动 ch36 失败，hostapd 报 `Could not determine operating frequency`，`wl -i wl1 status` 卡 `RADIO=4 UP=0 AP=1`，dmesg `SET_RADIO with wrong bits 0x1`。
- 查 nvram：`immortalwrt/files/etc/wlan/dhd/43684b0/nvram-unit0.txt` md5 `1b445c11…`（`dis_ch_grp=0x018`），`nvram-unit1.txt` md5 `c5233403…`（`dis_ch_grp=0x07`）；前者供 wl0、后者供 wl1。将 unit0 复制到 unit1 后，wl1 ch149 直接 `Could not determine operating frequency`（推断 `dis_ch_grp=0x018` 禁止了 ch149 所在组），而原始 unit1 可让 ch149 hostapd ENABLED。**结论：不要随意覆盖 `nvram-unit1.txt`；wl1 ch149 应使用原始 unit1，并排查 phone 扫描/beacon 未显示问题。**
- 本轮因为时间与后续 panic，**wl1 W2 吞吐未取得**，不能声称 wl1≥203；W2 验收由 wl0 VHT80（564/894 Mbps，phone 510/737）与 wl2 phone 侧 119–202 Mbps 支撑。

### 5.4 各候选模板启动矩阵（wl0 ch36 / p180d）

| 变体 | 关键字段 | 启动结果 | hostapd 状态要点 |
|---|---|---|---|
| A 全开 VHT80+HE | n/ac/ax + HT40+ + VHT80 + HE80 | **失败** | `40/80 MHz channel width is not supported in 5/6 GHz`；`Could not set channel` |
| B n-only | `ieee80211n=1` | 可启动 | `secondary_channel=0`、`ht_caps_info=000c` |
| C HT40 n-only | n=1 + `ht_capab=[HT40+]` | 可启动 | `secondary_channel=1`、`ht_caps_info=000e` |
| D VHT80 ac-only（推荐） | n + HT40 + ac + VHT80 | **可启动** | `ac=1 ax=0`、`vht_oper_chwidth=1`、center=42、phone 1200Mbps |
| E VHT80+HE | 加 `ieee80211ax=1 he_oper_chwidth=1` | **失败** | 同 A（HE 宽度不支持） |

### 5.5 失败/风险：wl2 bridge stop 引发内核 panic（P1）

在 wl0、wl2 均 ENABLED 并同 bridge `br-lan` 的状态下，执行（串口实录：`stop` 命令发出后同一命令行周期内即 panic，尚未执行到其后的 `wget` 与 open 模板启动；触发点是 `stop_ap()` 里 `stop_pidfile hostapd` 与 `brctl delif $BRIDGE $IFACE` 的组合，`immortalwrt/files/usr/sbin/start-wifi.sh:331-337`）：
```sh
start-wifi.sh -i wl2 -b br-lan stop
```
串口出现（uptime 2084s，摘自 `/mnt/c/temp/serial.old.log` 42132 行起，已存 `port/owrt-test/logs/p180d-wf1-panic-2084.txt`）：
- `Unable to handle kernel paging request at virtual address fffffffffffffdba`
- `Internal error: Oops: 0000000096000006 [#1] SMP`
- `PC : br_get_link_af_size_filtered+0x148/0x280`
- 调用链：`br_get_link_af_size_filtered → br_info_notify → br_ifinfo_notify → br_stp_disable_port → br_device_event → raw_notifier_call_chain → ... → dev_change_flags → devinet_ioctl → inet_ioctl → sock_ioctl → __arm64_sys_ioctl`
- `Comm: hostapd`；`Kernel panic - not syncing: Oops: Fatal exception in interrupt`；`Reboot failed -- System halted`。
- 板随后经 HA 断电重启，恢复 stock 4.19（串口见 4.19 boot 日志），再次 HA off；**零 eMMC 写入**。因此 2G open/5G open 的板端起 AP 验证在本轮未完成；该 panic 是 W3/W4 自动启停 AP 的 blocker，需定位（`stop_ap()` 先 `stop_pidfile hostapd` 随即 `brctl delif`，而 hostapd 退出路径对 wl2 调 `dev_change_flags`（`Comm: hostapd`、`devinet_ioctl`）与桥端口移除并发进入 `br_stp_disable_port`；也可能是 wl2 netdev 事件下的 bridge notifier bug）。串口摘录备份：`port/owrt-test/logs/p180d-wf1-panic-2084.txt`。

## 6. verify.sh 语义与集成（W2 后 PASS 应为 243）

- `port/owrt-test/wifi-userland/verify.sh:198-247` 检查模板语法/必需 key/二进制 strings key；`:330-343` 校验 `MD5SUMS` 并打印 `PASS=… FAIL=… WARN=…`；`:61-77` 要求 `hostapd-{2g,5g,wpa2,5g-wpa2}.conf` 在 `immortalwrt/files` 与 userland root 中一致；`:290-291` 检查 hostapd binary 含 `AP-ENABLED`/`2.10-devel`。
- 当前基线 `PASS=243 FAIL=0 WARN=0`。W2 新增字段（`ieee80211n/ac`、`ht_capab`、`vht_oper_*`、`wmm_enabled=1`）均为 hostapd binary 已有字符串且每模板的“所有 key 存在”只计 1 个 PASS，因此**模板字段增加不应改变 243**。
- 离线模拟（`/tmp/wifi-userland-w2` + `/tmp/fake_iw_files`，不在仓库）：将 4 个 recommended 文件替换进 userland root、重算 `MD5SUMS`，执行 verify 得到 `PASS=243 FAIL=0 WARN=0`，日志 `port/owrt-test/logs/p180d-wf1-verify-w2.log`。
- 正式集成时（W3/W4）需：
  1. `immortalwrt/files/etc/wifi/hostapd-{2g,wpa2,5g,5g-wpa2}.conf` ← 4 个 `.recommended.conf`（不要在 canonical 中用 `alt-ch149/`）；
  2. `port/owrt-test/wifi-userland/root/etc/wifi/` 同名四文件同步为 byte-identical；
  3. 重新计算并替换 `port/owrt-test/wifi-userland/MD5SUMS` 中这四行；
  4. 再跑 `verify.sh`，期望仍 `PASS=243 FAIL=0 WARN=0`；不要为通过而删 key。
- 注意：`verify.sh` 的 243 是当前测试项计数，不要在集成时手工改 `EXPECTED`（若脚本未来新增检查项才可能变化，应看变更后的期望值）。

## 7. W1/W2 可复现命令与判据（交接给 WF2/lead）

### 7.1 板端前置检查

```sh
uname -r                              # 应为 6.18.69
lsmod | grep -E '^dhd |^xrdp_m3_probe|^bcm_lport_phys'  # dhd 已加载
ip -o link | grep -E 'wl[012]'        # wl0/1/2 存在
hostapd_cli -i wl0 status | grep -E '^state=|^channel=|^bssid'
# 网络/服务：br-lan 192.168.1.77；m3lan1 在 br-lan；宿主 192.168.1.100:8104/8105 可达
wget -q -O /dev/null http://192.168.1.100:8104/big200.bin && echo HTTP_OK
```
W1/W2 依赖：p180d dhd/xrdp 已起、start-wifi/hostapd 未占用、wl0 处于 br-lan、宿主服务器存活、手机 adb 可见并锁定 BSSID；W1 不依赖 W2 模板；W2 测 wl0/wl2 需要重新 `start-wifi`。

### 7.2 判据

- **W1**（`docs/plans/M8-wan-wifi.md:25`）：记录 wl0 与 wl1/wl2 对照表（本报告 §4/§5）；基线预期原模板 ≤ 约 286Mbps PHY、DL4 约 250Mbps；若远低（<100）先查 hostapd 状态/手机 link/干扰，不改模板。
- **W2**（`docs/plans/M8-wan-wifi.md:26`、`M8-PLAN.md:113`）：`ieee80211n/ac`、HT/VHT、`wmm_enabled=1` 生效；`wl1` 4 并发 DL ≥203 Mbps 或 `wl2` 4 并发 DL ≥108 Mbps；verify PASS 保持 243。本轮：wl0 5G DL4 894（phone 737）通过整体性能目标；wl2 phone 侧 4 并发 119.25–202.1 Mbps ≥108；wl1 未测（nvram/扫描问题）。
- 低速率/重传不恶化：以 hostapd/link speed、dmesg 0 oops/timeout、serial 无错误为准；wl2 有明显 tx_drop，需后续调优并纳入回归。

### 7.3 回退

- p180d 为 TFTP 内存启动，**整机断电重启即回原镜像/原模板**；不要写 eMMC。
- 板内回退：停止新 hostapd，恢复 `/tmp/hostapd-5g-wpa2.orig.conf` 并重启原模板；或直接 HA 断电重启。
- 模板回退阶梯：VHT80 → n-only HT40 → HT20 → 原模板；不要删除 `wmm_enabled=1`。
- 任何自动化 AP 启停脚本避开本轮 panic 路径（wl2 在 bridge 内 stop），改为整轮冷启或先停 hostapd/删桥后重启；该问题处理前不要把 `start-wifi -i wl2 -b br-lan stop` 纳入 W4 自动脚本。

## 8. 未决问题与交接

1. **P1 kernel panic**：`br_get_link_af_size_filtered` 在 `start-wifi.sh -i wl2 -b br-lan stop` 路径崩溃（堆栈 `Comm: hostapd` → `devinet_ioctl` → `br_device_event` → `br_stp_disable_port`）；需 W3/W4 前定位。建议最小复现：wl2 入桥并起 hostapd → `start-wifi.sh -i wl2 -b br-lan stop`；再分别验证“先 `brctl delif` 后杀 hostapd / 等待 hostapd 退出 / 用 `iw` 或 netlink 停 iface”的顺序，或检查 wl2 驱动 netdev notifier 的 bridge 交互。处理前自动化只做整轮冷启，不在 wl2 上执行桥内 stop。
2. **wl1 ch149**：phone 扫描不到 5745 且 `nvram-unit1` 覆盖会破坏 ch149；需冷启后只用原始 unit1、先 `start-wifi -i wl1 ... -c alt-ch149` 再扫；并确认 p180d 的 wl1 是否被 dhd 正确标定/是否有射频校准差异。p65 已验证三 AP 可同时工作，p180d 应可复用。
3. **2G open / 5G open 模板**未完成板端起 AP 验证（被 panic 中断）；5G open 仅需在 wl0 上换无 WPA 模板即可验证（与推荐 5G PHY 字段一致），2G open 需修 panic 后验证。
4. **HE**：当前 dhd 不支持 5G 80MHz HE；若后续 dhd 更新支持，才加 `ieee80211ax=1` 并回归 `ht/vht` 兼容。
5. **2.4G 丢包**：wl2 tx_drop 高，建议 W8 做队列/聚合/天线/IRQ 调优；手机侧验收口径固定用 `curl -w speed_download`，不要用 host NIC 计数。
6. **文档/集成**：本文与 `port/wifi/m8-drafts/README.md` 已记录推荐配置与证据；W3/W4 集成时把 `.recommended.conf` 落 canonical 并更新 `MD5SUMS`，同时跑 verify 保持 243。

## 9. 证据索引

| 证据 | 路径/行 |
|---|---|
| W1 原始基线 | `port/owrt-test/logs/p180d-wf1-baseline.log`, `.json` |
| W2 5G VHT80 60s | `port/owrt-test/logs/p180d-wf1-w2vht80.log`, `.json` |
| W2 wl2 2.4G | `port/owrt-test/logs/p180d-wf1-w2vht80-wl2.log`, `.json` |
| W2 verify 模拟 | `port/owrt-test/logs/p180d-wf1-verify-w2.log` |
| 内核 panic 串口 | `port/owrt-test/logs/p180d-wf1-panic-2084.txt`；原 `/mnt/c/temp/serial.log` |
| 推荐模板/变体 | `port/wifi/m8-drafts/hostapd-*.recommended.conf`、`variants/*.conf`、`README.md` |
| 原模板 | `immortalwrt/files/etc/wifi/hostapd-5g-wpa2.conf:1-16`、`hostapd-5g.conf:1-12`、`hostapd-2g.conf:1-13`、`hostapd-wpa2.conf:1-16` |
| start-wifi | `immortalwrt/files/usr/sbin/start-wifi.sh:118-120`（pid/log）、`:235-262`（render）、`:265-303`（start）、`:330-350`（stop/status） |
| verify | `port/owrt-test/wifi-userland/verify.sh:61-77,198-247,290-291,330-343` |
| p65 基线 | `port/owrt-test/logs/p65-perf-wl1.txt:1-38`、`p65-perf-wl2.txt:1-34`、`p65-perf-summary.txt`、`port/wifi/REPORT.md:95-96` |
| E4/数据面前置 | `docs/plans/M8-coex-e4.md`、`docs/plans/M8-PLAN.md:113`、`docs/plans/M8-wan-wifi.md:21,25-26` |
