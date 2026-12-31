# M8 COEX E1：dhd.ko 与 xrdp_m3_probe 共存 / 启动顺序 / GBPM 占用

日期：2026-12-26 19:42–20:23（Asia/Shanghai）
执行：board-b1（板锁持有者）；板子每轮独立冷启、独立 TAG、postcheck 后 HA off 12 s 核对。
镜像：`port/owrt-test/k618p154.elf`（TAG 别名 p156–p160 均为同一字节）
- ELF SHA-256：`cffe836f4d499fbf8d5c3b6bb41b0bc26b731991e1ac8dc5f6b24179bbd5ac87`
- DTB SHA-256：`621fdcc94c82684f4c4a5bf59a97e72b30a73cd6d732ca8e8219a3e54f63cf15`
- 镜像内容：xrdp_m3_probe 默认 feed=2048；dhd.ko、gbpmdiag.ko 随 ELF；modules.d 仅 `bcm_support_probe` + `bdmf_probe`，`bcm_lport_phys.ko` / `xrdp_m3_probe.ko` / `dhd.ko` / `gbpmdiag.ko` 均为手工 insmod；已删 libcrypto/libssl/hostapd/wpa_supplicant/hostapd_cli/dropbear。

零 eMMC 核对：board-p156..p160.log 中 `mmcblk` / `EXT4-fs` / `root=/dev/mmc` 命中数均为 0；每轮 `uname -r` 均为 `6.18.69`。

## 1. 结论摘要

1. **dhd 与 xrdp 可共存**：p156–p160 均成功加载；p156 只 dhd 即占 3072 个 GBPM buffer（32768→29696），`wl0/wl1/wl2` 均注册，MSI 95/96/97 分别对应 wl0/1/2。
2. **启动顺序不是障碍**：p157/p158 先 xrdp 后 dhd（feed=16384 / 2048）与 p159 先 xrdp 后 dhd（feed=4096，port1 有链路）、p160 先 dhd 后 xrdp（feed=2048）全部成功；GBPM 占用严格可加（见 §3 表）。
3. **GBPM 占用模型**：池总量 32768 buffers；dhd 固定消耗 3072；feed ring 创建消耗 `feed_entries` 个 buffers（2048/4096/16384）；`gbpmdiag` 的 alloc128 仅临时再占 128。xrdp 先建 feed 后 dhd 加载不会互相挤占失败；p157 即便 feed=16384 仍能再容纳 dhd 3072（16256→13312）。
4. **p157 首次崩溃是 diag=1 + lport_ports=0 的软件缺陷，不是 dhd/共存问题**：xrdp init 与 feed(16384) 创建已成功，崩溃发生在末尾只读 DIAG 的 `phy_scan`；根因是 `lport_ports=0` 跳过 LPORT bring-up 后仍扫描 port0–3 的 MDIO，访问未初始化/未映射句柄。详见 §4。
5. **lport_ports 映射**：`0x1` → port0/addr1（板上无 PHY link：async watcher 45 s 超时，无 RX、IRQ36=0）；`0x2` → port1/addr2（Link Up 1000M full，LINKCFG done rc=0，IRQ36 非 0）。p159/p160 按 lead 指示使用 `0x2`，p158 结果保留但注明端口映射差异。
6. **data path / feed 与 E1 无关的计数**：p157/p158 的 `lport_ports=0x1` 无链路，故 lport[0] 无流量、ring0/IRQ36=0；p159/p160 使用 port1 后 lport[1] rx_pkt≈42835–42838（宿主 LAN1 背景流量），IRQ36 110–129，但 GBPM/feed create 与 dhd 均稳定、无 Oops/FATAL/dhd_databuf 失败。

## 2. 轮次配置与关键结果

所有轮次：`stage=3 enable_writes=1 def_flow=0 tx_test=0 recycle_rings=0 diag=1`；`bcm_lport_phys.ko` 在 xrdp 前 insmod；dhd 参数 `iface_name=wl dhd_mac_base=20:78:52:c9:7d:37`。每轮 `sleep 10` 后查状态并做 P1/P2 gbpmdiag。

| TAG | 顺序 / 配置 | P0（干净） | xrdp create 后 | dhd 后（最终） | lport/链路 | IRQ36 / wl | 结果 |
|---|---|---|---|---|---|---|---|
| p156 | 仅 dhd（基线） | 32768 | — | 29696 | 无 lport | — / wl0–2 注册 | OK；P_dhd=29696，MSI 95/96/97 各 12 |
| p157a | xrdp feed=16384, **lport_ports=0**, diag=1 | 32768 | 16384（create 成功，stage3 OK） | 未执行 | 跳过 bring-up | — | **Oops/panic** 于 DIAG phy_scan；见 §4 |
| p157 | xrdp feed=16384, lport_ports=0x1, diag=1 → dhd | 32768 | 16384 | 13312 | port0/addr1 Link Down，async 45 s 超时 | 0 / wl0–2 注册 | OK；dhd RC=0 |
| p158 | xrdp feed=2048, lport_ports=0x1, diag=1 → dhd | 32768 | 30720 | 27648 | port0/addr1 Link Down，async 45 s 超时 | 0 / wl0–2 注册 | OK；dhd RC=0 |
| p159 | xrdp feed=4096, lport_ports=0x2, diag=1 → dhd | 32768 | 28672 | 25600 | port1/addr2 Link Up 1000/full；LINKCFG done rc=0 | 128→postcheck 129 / wl0–2 注册 | OK；dhd RC=0 |
| p160 | **dhd 先**（P_dhd=29696）→ xrdp feed=2048, lport_ports=0x2, diag=1 | 32768 | 29696→xrdp create 27648 | 27648 | port1/addr2 Link Up 1000/full；LINKCFG done rc=0 | 110→postcheck 119 / wl0–2 + dhd 均在 | OK；DHD_RC=0, XRD_RC=0 |

GBPM 记账核对（`total=32768`）：
- `32768 - 3072(dhd) = 29696`（p156、p160 P_dhd）
- `32768 - 16384(feed p157) = 16384`，再 `-3072 = 13312`
- `32768 - 2048(feed p158) = 30720`，再 `-3072 = 27648`（p158 P2）
- `32768 - 4096(feed p159) = 28672`，再 `-3072 = 25600`
- p160 dhd 先：`32768 - 3072 = 29696`，随后 xrdp feed=2048 → `29696 - 2048 = 27648`（create 日志 `gbpm_avail=27648`；final 仍 27648）

各轮 `gbpmdiag` alloc128 均 `rc=0`，之后 `avail-128`、free 后恢复原值；`rmmod gbpmdiag` 均 `R=0`。
每轮 postcheck 均执行成功并保存（`p156`–`p160`-postcheck.txt）；`printk=7 4 1 7`，`ignore_loglevel=Y`。

## 3. 分轮细节

### p156 — 仅 dhd.ko（基线）
- 冷启：`booted True panic False`；shell 基线仅 `bcm_support_probe`/`bdmf_probe`，wl0–2 尚未存在。
- P0：`total=32768 avail=32768 maxdyn=32768`；alloc128 rc=0（first `ffff0000045a0000` last `ffff0000042aafc0`）；after alloc 32640，after free 32768。
- `insmod dhd.ko iface_name=wl dhd_mac_base=20:78:52:c9:7d:37` → `DHD_RC=0`；`dhd 839680 0`。
- wl0=`20:78:52:c9:7d:39`、wl1=`...7d3d`、wl2=`...7d41`，均 `state DOWN`；MSI 95/96/97 各 12；`dhd_module_init out`；无 `dhd_databuf_alloc` 失败、FATAL、Oops、panic。
- P2：`total=32768 avail=29696 maxdyn=32768`（−3072）；after alloc 29568，after free 29696。
- postcheck：uptime 2 min，load 0.18；`bcm_support_probe 110592 2 dhd,bdmf_probe`、`bdmf_probe` 0；IRQ36 未出现。HA off 12 s 后 entity off / W=0。

### p157a — xrdp feed=16384, lport_ports=0, diag=1（失败现场）
- 冷启正常；P0=32768；`bcm_lport_phys.ko` rc=0。
- xrdp insmod 初始化成功直到 DIAG 之前：
  - `stage3 complete: data_path_init + token credits OK`（347.047）
  - `feed ring id=16 chosen_entries=16384 base=0xbec0000 rw=0x0 ridx=0 widx=16383 rc=0/0`
  - `feed: create feed_entries=16384 ... prefill_est=16383 queued=16383 buff_err=0 gbpm_total=32768 gbpm_avail=16384`
  - `lport bring-up skipped (lport_ports=0)`；`stage3 complete: RX ready + LPORT bring-up OK`（347.482）
- 崩溃（约 350.65 s）：`Unable to handle kernel access to user memory outside uaccess routines at virtual address 000000008013d400`；`Internal error: Oops: 0000000096000004 [#1] SMP`；`pc : ag_drv_lport_mdio_control_get+0x1c/0x88 [bcm_lport_phys]`；`lr : lport_mdio22_rd+0x4c/0x274 [bcm_lport_phys]`；调用栈 `lport_mdio22_rd` → `bus_6858_lport_c22_read` → `xrdp_m3_diag_all+0xfa0/0x11bc [xrdp_m3_probe]` → `xrdp_m3_probe_init+0x2740/0x2c4c`；`Kernel panic - not syncing: Oops: Fatal exception`，`Reboot failed -- System halted`。
- 因崩溃无 P1/P2/postcheck；HA off 12 s 后 W=0（`p157a-ha-off.txt`）。

### p157 — xrdp feed=16384, lport_ports=0x1 → dhd
- 冷启正常；P0=32768；lport_phys rc=0。
- xrdp：`XRD_RC=0`；`feed ring id=16 chosen_entries=16384 base=0xbf40000`；`feed: create ... gbpm_avail=16384`；`LPORT bring-up start (lport_ports=0x1, mux=GPHY)`；port0/addr1 `Link Down`，`LINKCFG port=0 attempt 1/3 failed rc=-11 (PHY link=0)`，`async wait armed wait_ms=45000 interval_ms=100`；`LPORT bring-up done rc=0 (added=1 enabled=1)`；`stage3 complete: RX ready + LPORT bring-up OK`（127.723）；`READ-ONLY DIAG done (stage3)`（131.957）。port0 watcher 45 s 后超时（172.775，`elapsed_ms=45079 polls=361`），无 Oops。
- P1：`total=32768 avail=16384 maxdyn=32768`（−16384）。
- dhd：`DHD_RC=0`；wl0/1/2 DOWN MAC 7d39/7d3d/7d41；MSI 95/96/97 各 12；IRQ36 xrdp_m3_rx=0；无异常。
- P2：`total=32768 avail=13312 maxdyn=32768`（−3072）。
- postcheck：uptime 4 min，load 0.20；`bcm_lport_phys 1318912 1 xrdp_m3_probe`、`bcm_support_probe ... 4 dhd,xrdp_m3_probe,bcm_lport_phys,bdmf_probe`、`xrdp_m3_probe 909312 0`；IRQ36=0。HA off W=0。

### p158 — xrdp feed=2048, lport_ports=0x1 → dhd
- 冷启正常；P0=32768；lport_phys rc=0；xrdp `XRD_RC=0`；`feed ring id=16 chosen_entries=2048 base=0x6908000`；`feed: create feed_entries=2048 ... prefill_est=2047 queued=2047 buff_err=0 gbpm_total=32768 gbpm_avail=30720`；port0/addr1 `Link Down` + async armed 45000；stage3 complete 130.36，DIAG done 134.597；port0 watcher 175.405 s 超时，无异常。
- P1：`avail=30720`（−2048）。
- dhd：`DHD_RC=0`，wl0/1/2 注册（MAC 7d39/7d3d/7d41），MSI 95/96/97 各 12；无 FATAL/Oops/panic。
- P2：`avail=27648`（再 −3072）。
- postcheck：uptime 4 min，IRQ36=0；lsmod 同 p157。HA off 12 s 后 entity off、board ping FAIL/ports closed；本次 off 瞬间 sibling `switch_p_7_1=on` 且 metering W=5/mA=21（见 §5），约 1 分钟后恢复 sibling off、W=0。

### p159 — xrdp feed=4096, lport_ports=0x2 → dhd
- 冷启正常；P0=32768；lport_phys rc=0。
- xrdp：`XRD_RC=0`；`feed ring id=16 chosen_entries=4096 base=0xc220000`；`feed: create feed_entries=4096 ... prefill_est=4095 queued=4095 buff_err=0 gbpm_total=32768 gbpm_avail=28672`；`lport_ports=0x2`；`EGPHY port=1 addr=2 Link Up polls=3 elapsed_ms=369 speed=1000 duplex=full pause rx=1 tx=1`；`LINKCFG port=1 done rc=0`；`Link Up + LINKCFG done rc=0 ... xlmac_rx_max_size=1522`；stage3 complete 98.024；`READ-ONLY DIAG done (stage3)` 102.544；无 Oops。
- `LINKCFG port=1 skipped: PHY link=0 (pending async link wait)` 后约 0.37 s 异步 Link Up；port0 未起（lport[1] 有 mac_dev handle，port0 无）。
- DIAG：`lport[1] rx_pkt=42838 rx_byte=45659414 rx_uc=42594 rx_mc=205 rx_bc=39 rx_fcs=0 ... rx_drop=0`；`tx_pkt=42594 tx_byte=2737850 tx_uc=42593 tx_mc=0 tx_bc=1 tx_fcs=0 ... tx_drop=0`；`copystate[stage3] RX ring0 pkts=45 irqs=21 errs=0 | ring34 active=0 ... | feed16 idx=45/4095 fill calls=0 ...`；`feed16 detail queued=4050 gbpm_total=32768 gbpm_avail=28672`。
- P1：`avail=28672`。
- dhd：`DHD_RC=0`；wl0/1/2 注册；state 中 IRQ36 xrdp_m3_rx=128，MSI 95/96/97 各 12；无 FATAL/Oops/panic。
- P2：`avail=25600`。
- postcheck：uptime 3 min；`bcm_lport_phys ... 1 xrdp_m3_probe`、`bcm_support_probe ... 4 ...`、`xrdp_m3_probe 909312 0`；IRQ36=129。HA off W=0。

### p160 — 先 dhd，再 xrdp feed=2048, lport_ports=0x2（E3）
- 冷启正常；P0=32768。
- **先 dhd**：`DHD_RC=0`；wl0/1/2 DOWN MAC 7d39/7d3d/7d41；MSI 95/96/97 各 12。
- dhd 后 gbpmdiag（P_dhd）：`total=32768 avail=29696`（−3072）；alloc128 rc=0，after alloc 29568，after free 29696。
- `bcm_lport_phys.ko` rc=0。
- **再 xrdp**：`XRD_RC=0`；`stage3 complete: data_path_init + token credits OK`（126.989）；`feed ring id=16 chosen_entries=2048 base=0xf890000`；`feed: create feed_entries=2048 ... prefill_est=2047 queued=2047 buff_err=0 gbpm_total=32768 gbpm_avail=27648`；port1/addr2 Link Up + `LINKCFG port=1 done rc=0`（134.930）；stage3 complete + `READ-ONLY DIAG done (stage3)`（135.922）；DIAG `lport[1] rx_pkt=42835 rx_byte=45660006 ... rx_drop=0`；无 Oops。
- final gbpmdiag：`avail=27648`（dhd 3072 + feed 2048 后余量）；alloc128 rc=0。
- state：`dhd 839680 0`、`xrdp_m3_probe 909312 0`、`bcm_lport_phys ... 1 xrdp_m3_probe`；wl0/1/2 全在且 DOWN；IRQ36=110；无 FATAL/Oops/panic。
- postcheck：uptime 2 min，load 0.37；`bcm_support_probe 110592 4 xrdp_m3_probe,bcm_lport_phys,dhd,bdmf_probe`；IRQ36=119。HA off 后 entity off / 板子 ping FAIL；off 瞬间同样见到 sibling `switch_p_7_1=on` + W=5/mA=21，稍后复查恢复 `switch_p_7_1=off`、W=0。

## 4. p157a 崩溃分析（待修）

- 触发条件：`xrdp_m3_probe.ko ... lport_ports=0 diag=1`。`lport_ports=0` 使 `LPORT bring-up skipped`，`bcm_lport_phys` 虽已加载但 LPORT/MDIO 句柄未按本 probe 初始化；`diag=1` 末尾仍执行 `xrdp_m3_diag_phy_scan()`（源码 `port/xrdp/xrdp_m3_probe_main.c:6042` 附近），遍历 port0–3 × addr1–5 调 `bus->c22_read` 最终到 `lport_mdio22_rd → ag_drv_lport_mdio_control_get`，访问虚拟地址 `0x8013d400` 触发 Oops/panic。
- 对照：p153（`lport_ports=0x2, diag=1`）与 p157/p158（`0x1, diag=1`）都在 bring-up 后正常完成 DIAG，无崩溃；p157a 仅 `lport_ports=0 + diag=1` 触发。
- 建议修复（仅报告，未改源码）：`xrdp_m3_diag_phy_scan()` / `xrdp_m3_diag_all()` 在 `lport_ports==0` 或对应 `lport_mdio` handle 未初始化时跳过 port 扫描并打印 `phy_scan skipped`；或在 `phy_scan` 前检查 `bus`/handle 有效性，避免对未注册 port 发起 MDIO 读。生产默认 diag=0 不触发，但任何只读诊断脚本在无 lport 场景都应被护栏保护。
- 证据：`port/owrt-test/logs/board-p157a-crash.log`、`p157a-crash-console.txt`（227,943 B）、`p157a-crash-xrdp-insmod.txt`（66,521 B）、`p157a-ha-off.txt`。

## 5. 异常与风险

1. **HA sibling 瞬态**：p158 与 p160 的 `hap.py off` 后 12 s 状态曾出现 `entity ... = off`、`on_p_2_1=off`、board ping FAIL/端口关闭，但 `switch_p_7_1=on` 且 metering `V=238 W=5 mA=21`；随后复查（约 1–2 分钟后或下一轮前）恢复 `switch_p_7_1=off, W=0`。全程未操作 sibling、只用唯一实体 `switch.giot_cn_1186852363_v8icm_on_p_2_1`；已保留 `p158-ha-status2/3.txt`、`p160-ha-status2.txt`。需台架确认 sibling 是否被其他流程/HA 联动；板子本身在 entity off 后串口即停、不可达。
2. **p154 镜像串口登录交互**：启动后出现 login 提示（“Please press Enter to activate this console”），首次 Enter 后仍可能未到 shell；若在 PS2 `>` 状态误发长命令会造成命令被拆/卡住，需 Ctrl‑C + Enter 复位后用短命令并等待 `root@ImmortalWrt:~#`。p154 无密码。
3. **ttyS0 输入 overrun**：`diag=1` 且 dmesg 打印量大（p157a 65 KB、p159/p160 80–100 KB）时，ttyS0 出现 `input overrun` 与 marker 偶发丢失/单个字符残留（例如 `o`、`E`），需要清输入后重发或拆短命令；dmesg 输出本身未丢关键 stage3/DIAG 行。
4. **端口映射**：p157/p158 按 lead 指示用 `lport_ports=0x1`（port0/addr1）无链路，45 s async watcher 超时；p159/p160 改用 `0x2`（port1/addr2）正常 Link Up。分析 E1 的 feed/GBPM 计数时勿把 0x1 的无链路归因于 xrdp/dhd；后续 LAN 测试应固定 `0x2`。
5. **p156 仅 dhd 时无 `dhd_databuf_alloc` 相关打印**（也没有失败），与 lead 备注一致；dhd 占 3072 buffers 通过 gbpmdiag 直接量到。

## 6. 后续建议

- 回归验证 `lport_ports=0 + diag=0`（生产/默认场景）应无崩溃；若需 `diag=1` 覆盖无 lport，先加 §4 护栏。
- E1 后续如需最大化 GBPM 余量：dhd 固定 3072；feed_entries 按实际需要选（2048 行为已复现且余 27648/32768=84.4%；4096 余 25600=78.1%；16384 余 13312=40.6%）。
- 做 WiFi 发射前：先确认 wl0/1/2 由 dhd 正常注册后，xrdp 与 dhd 的顺序可根据模块加载脚本固定（dhd→xrdp 已验证无回归）；建议固定 `lport_ports=0x2` 以持有 LAN1 链路并保持 IRQ36/数据面可观测。
- 若后续需在 E1 镜像上重复 dhd→xrdp 组合，注意 rmmod 顺序（先 xrdp/lport 再 dhd 可能不可回退；xrdp stage3 不可重入），继续每轮冷启。

## 7. 证据索引

- 控制台/启动：`port/owrt-test/logs/board-p156.log` … `board-p160.log`、`board-p157a-crash.log`；全量串口切片 `p157-console.txt`、`p158-console.txt`、`p159-console.txt`、`p160-console.txt`、`p157a-crash-console.txt`。
- 逐轮命令日志：`p156-{shell,p0,dhd-load,dhd-session,irq,gbpm-p2,postcheck,ha-off}.txt`；`p157-lport-load.txt`、`p157-xrdp-insmod.txt`、`p157-xrdp16384.txt`、`p157b-{shell,p0,lport,xrdp,p1,dhd-load,state,p2}.txt`、`p157-postcheck.txt`、`p157-ha-off.txt`；`p158-{shell,p0,lport,xrdp,p1,dhd-load,state,p2}.txt`、`p158-postcheck.txt`、`p158-ha-off.txt`/`p158-ha-status2/3.txt`；`p159-{shell,p0,lport,xrdp,p1,dhd-load,state,p2}.txt`、`p159-postcheck.txt`、`p159-ha-off.txt`；`p160-{shell,p0,dhd-load,p-dhd,lport,xrdp,p-final,state}.txt`、`p160-postcheck.txt`、`p160-ha-off.txt`/`p160-ha-status2.txt`。
- 相关前序：`docs/plans/M8-b1-results.md`（DP2/PH2 p152–p153，含 LINKCFG async 逻辑）；`port/owrt-test/p154_note.md`；`port/xrdp/analysis/m8-wifi-prep.md §4.4`。

## 8. 建议的 Timeline note

“M8 COEX E1（p156–p160，板锁已归还，板子 HA off、W=0）完成：p154 镜像中 dhd 与 xrdp 可共存，GBPM 32768 严格可加（dhd=3072、feed_entries=2048/4096/16384）；p156 仅 dhd wl0–2+MSI95/96/97 正常、余 29696；p157 首次 lport_ports=0+diag=1 在 DIAG phy_scan 触发 bcm_lport_phys Oops/panic（lport 未初始化，见 §4），改 0x1 后 feed=16384→dhd 成功（16384→13312）、p158 feed=2048→dhd 成功（30720→27648），0x1=port0 无链路 45s 超时、IRQ36=0；p159 0x2/feed4096 成功 port1 Link Up+LINKCFG rc=0（28672→25600，IRQ36=129）；p160 E3 先 dhd 后 xrdp(0x2/2048) 成功（29696→27648，wl0–2+IRQ36=119，无 FATAL/Oops），证启动顺序无关；ttyS0 大 diag 输出偶发 input overrun；p158/p160 off 瞬间 HA sibling switch_p_7_1 偶现 on（W=5）后自恢复。报告：docs/plans/M8-coex-e1.md。”
