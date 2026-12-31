# M8 阶段收尾与续做入口（2026-12-26）

> 状态：**WF1 W1/W2 已完成；WF2 Phase 1（p181）+ Phase 2 板测（p182）已完成；p183 护栏补测已通过；DP3b p179a–e、p188a/b/d 与 p188d2 [D2] 板测已完成（2026-12-30），DP3b 板测闭环；LAN1(5G) p184–p187 打通；WAN0-RJ45（port0）p188→p189→p190/p190w→p191/p191w 已打通并完成 P3 回归（2026-12-30）**。板子最后为 p191w 测试后 HA off（entity=off、ping FAIL；metering V=235 W=12 mA=51，siblings `switch_p_7_1=on` 待台架查）；下一轮须 TFTP 内存冷启。
> 目标树 `tree-0e595e7135bff284`（BGW320 6.18 移植接手 M8）；续做时先读本文件与 `M8-PLAN.md`，再 `timeline_read`。

## 1. 本轮完成的事项（按交付物）

| 交付物 | 路径 | 说明 |
|---|---|---|
| M8 规划与 4 份调研 | `docs/plans/M8-PLAN.md`、`M8-xrdp-data-plane.md`、`M8-netdev-phy.md`、`M8-wan-wifi.md`、`M8-harness.md` | 含 M7 文档纠错 `M8-doc-corrections.md`、`SOURCE-PREP.md` §12 更正 |
| 板测总记录 | `docs/plans/M8-b1-results.md`（§8.1–§8.5） | p142–p178 全部 TAG、命令、日志、结论、失败假设 |
| E1 共存 | `docs/plans/M8-coex-e1.md` | p156–p160：dhd+xrdp GBPM/IRQ/启动顺序 |
| DP3 SA/ARL | `docs/plans/M8-dp3-design.md`、`M8-dp3-stageA-results.md` | p155 代码 + p161–p165 板测 |
| DP3b DA/组播 | `docs/plans/M8-dp3b-design.md`、`M8-dp3b-results.md` | p179 + p188 二轮 + p188d2 [D2] 板测（2026-12-30）：p179 [A] 通过、[C] 3 项、[E] learn+cleanup；p188 修 parser 后 [A] 通过、[B] 静态 host/DA 写入（idx696/288）+ DA 命中不再 trap + reason17 auto-reply 闭环、[D] `arl_del_mac op=absent rc=0` + 精确组播 `01:00:5e:7f:ff:fa` 写入（da_fwd=1）；**p188d2 [D2] 通过**：同轮加 host SA（idx696）+ 精确组播 DA（idx372），valid=2/1024 keep=2，if20 SSDP 对应突发 0 条 RX#（FWD），LAN0 同 dst 仍 reason16，auto-reply 24×v2、tx_test 8/8、postcheck、HA off W=0；§10 附只读 WAN/port0 观察（if14 Up 1Gbps/仅 APIPA、15 条 vport1 reason16、无 m3lan0 netdev、无 WAN auto-reply） |
| ND1/PH3 netdev | `port/xrdp/analysis/m8-netdev-design.md`、`M8-nd1-design.md`、`docs/plans/M8-stageB-netdev-results.md` | p171 代码 + p172–p178 板测 |
| E4 镜像 | `docs/plans/M8-e4-image.md` | p180：WiFi 用户态 + ssh + dhd + gbpmdiag + xrdp（slack 2.92 MB） |
| **WF2 Phase 1（离线，2026-12-30）** | `docs/plans/M8-wifi-boot.md`、`port/owrt-test/p181-build.txt` | W3 dhd ready 化（`dhd_prot_wait_ready` 轮询+重敲门铃，超时回退 2 s）+ W4 boot 自动 WiFi（`etc/modules.d/50-dhd` + rc.local 后台 `wifi-autostart.sh` 起 wl0/wl1/wl2 AP）；TAG p181：`k618p181.elf` sha `b6f6146e…`、dtb=p180d loglevel4；独立校验 67/67 PASS；**未上板**（板归 WF1，等 lead 绿灯做 Phase 2） |
| **WF2 Phase 2（板测，2026-12-30）** | `docs/plans/M8-wifi-boot.md` §7/§8、`port/owrt-test/p182-build.txt` | 整合 W2 模板的 **p182**：`k618p182.elf` sha `9e4b14ee…`（43,425,800 B，slack 2,911,748 B）+ `k618p182.dtb`（loglevel4，sha `910816d4…`）；自动拉起 wl0/wl2/wl1 AP（boot→AP：30.91/37.99/45.08 s；W3 `ctrl ring drained after 20/30/30 ms`，省 ≈1.97 s）、0 oops；手机 wl0 1200M 60 s DL4 手机 760.7/host 797.4 Mbps（LAN4 路径，新 LAN1 5G 拓扑待复测）；p183 护栏 `DIAG phy_scan skipped`、无 Oops；结束 HA off |
| **E4 并发压测（已完成 2026-12-30）** | `docs/plans/M8-coex-e4.md` | p180d：wl0 5G + xrdp 同载 30min，手机 4 并发 **~230 Mbps**、衰减 −1.1%、Windows ping **901/901 0% loss**、板→宿主 160/160、0 oops/WARN/soft lockup、IRQ 增长、MemFree/Slab 稳定 → **PASS** |
| **WF1 W1/W2 板测与模板调优（已完成 2026-12-30）** | `docs/plans/M8-wifi-tune.md`、`port/wifi/m8-drafts/` | p180d：W1 原模板 wl0 ch36 基线 252.73/254.65/160.02/212.83 Mbps（link 286）；W2 推荐 5G VHT80 wl0 **564.02/893.86/374.15/727.95 Mbps**（link 1200，phone 侧 510.9/737.3）；2G wl2 phone 侧 119–202 Mbps（host 受 tx_drop 高估）；wl1 ch149 因 nvram-unit1/扫描问题未测；`verify.sh` 离线模拟 PASS=243；**草稿未集成 host 文件**；发现 wl2 `start-wifi stop` bridge panic（P1） |
| crysister 开源调研 | `docs/plans/M8-crysister-xrdp.md`、`M8-crysister-ecosystem.md`、`vendor/ref/crysister-bcm685xx/` | 见 §4 |
| **DOC1 文档口径纠正（已完成 2026-12-30）** | `docs/plans/M8-doc-corrections.md`、`port/xrdp/analysis/m7-final-status.md`、`port/xrdp/M3-DESIGN.md`、`port/owrt-test/logs/p141-sha256.txt`、`SOURCE-PREP.md` | 按 X1–X4：`m7-final-status.md:40,42`（X1/X2）；`M3-DESIGN.md:767`（§29 顶部复核更正行）、`:802`（X1）、`:804`（X2）、`:814,:816`（X3 p141 哈希/TAG 口径）；`p141-sha256.txt:15-18` 尾部追加注释（原 1–14 行未改）；`SOURCE-PREP.md:857,862`（第 11 条 X1）；只改文档/日志注释，未上板、未改源码、未删 M7 历史产物、未 commit |
| **LAN1(5G) 口打通（已完成 2026-12-30）** | `docs/plans/M8-lan1-5g-recon.md`、`M8-lan1-5g-probe.md`、`M8-lan1-5g-impl.md`、`M8-lan1-5g-a.md`、`M8-lan1-5g-p2.md`、`M8-lan1-5g-p3.md` | 外壳 LAN1(5G)=lport port4/XFI/BCM54991L(EXT3,C45 0x1e)。**p184** C 阶段只读探针（LPORT_CNTRL=0x210、XLMAC4 CTRL=0x5003/MODE=0x40 10G、PHY ID 0x3590:0x5085 但 0x400d=0/0x4037=0/0x4005=0x8009，CFE 固件上传失败、BBH_TX4/RX4 未配）；**p185** P1：驱动改 mux port4=PORT_XFI、`phy_driver_init(EXT3)`+`phy_dev_add(0x1e)`+`mii_type=XFI` → Blackfin B0 固件 294720B CRC PASS、EXT3-CMD 全 PASS、**Link Up 5 Gbps Full duplex**、RX flow287→vport5→core1 ring0 实收；**p186** P2：netdev `m3lan4`（MAC `…7d:3e`）、TX `vport5/qm_q=164/sched4/flow0x105`、`port_from_vport` 扩 vport5 → Windows USB5G(192.168.1.104) ↔ 板(192.168.1.77) ping 5/5 0% loss（<1ms；fw4 需入 lan zone）；**p187** P3：`60-xrdp-m3` 模块参数自启 + `02_network` 入 br-lan（`m3lan1 m3lan4`，IP 192.168.1.77，br MAC 7d:3c）+ uci-defaults 固 br MAC；2 次冷启自动起两口（~31.4s prompt），两口回归 ping 5/5 0% loss；吞吐（板 nc ↔ Windows，boot2 6s）：板→Win 324.1 Mbps（板计数 283.6，CPU 45.5%）、Win→板 649.1 Mbps（板计数 586.1，CPU 52.6%）；60s boot1：TX 320.8/313.8、RX 251.8/258.5 Mbps（长测后 Windows USB5G 网卡掉链，非板端）。0 oops、零 eMMC、结束 HA off。遗留：rmmod/insmod 不可重载（改参数须冷启）、port1–3 回归未做、RX 仍 threaded-IRQ（rx_mode=0/rx_budget=64）、probe 启动阻塞 ~10–17s（EXT3 固件） |
| **WAN0-RJ45（port0）打通（已完成 2026-12-30）** | `docs/plans/M8-wan-port0-design.md`、`M8-wan-port0-impl.md`、`M8-wan-port0-openwrt.md`、`M8-wan-port0-results.md`、`M8-lan1-5g-recon.md` | 外壳 WAN 口=LPORT port0 / EGPHY addr1 / XLMAC0_0 / BBH_TX1 / q161 / flow289 / vport1。**p188** 只读验证（port0 Link Up 1000/full、BBH_RX0 flow289→vport1→ring0 实收、未绑 netdev）；**p189** P1a/P1b（netdev_mode=0 物理/收发/Oops 通过；rebuild netdev_mode=1 则 m3lan0/m3lan1/m3lan4 注册、首 ping 被 fw4 reject 后双向 5/5）；**p190** LAN 默认（`m3lan0` 入 br-lan，与 m3lan1/m3lan4/wl* 桥接、192.168.1.77，DHCP 可发租约）；**p190w** WAN 变体（`m3lan0`=192.168.77.1/24 wan，m3lan1/4+wl* 留 br-lan；wan zone REJECT，Any-Ping 放行）；**p191/p191w** 修复版（`tx_diag` 门控消除每帧 DIAG 刷屏；EXT3 无效模式 link 过滤修复 carrier 矛盾；`lport_mdio.c` 5s 限频；`p125_boot.py` 自动回车；`bbh_tx` 诊断标签补 `lport=`）P3 回归通过：DIAG tx=0/auto-reply=0、LAN/WAN 双向 5/5、ARP/ICMP、DHCP DISCOVER/租约、wan REJECT、WiFi 3×ENABLED、if20 回归 5/5、0 Oops、零 eMMC。`k618p191.elf` md5 `2362d6e85cdb48aba542696b6453bf9a`（LAN 默认）、`k618p191w.elf` md5 `98a233935ad731090fc0a34907107bbb`（WAN 变体），DTB 复用 `k618p190.dtb` md5 `3e9ecab17c3cfdecfec12f151f0342bc`。**port0 netdev 通用**（`m3lan0`，可 OpenWrt 配置为 lan 或 wan；以后 PON/SFP 当 WAN 时该口可当 LAN）。约束：CFE 仍仅能从 port1 引导（port0＝Invalid port）。遗留：p191 两轮 port4 实测 Link Up 5000M（台架 LAN1 5G 口有对端，carrier=1 与日志一致，无模块 carrier=0/限频故障路径未实测）；dhd 既有 WARN 可见（wl0 dev_addr_check/field-spanning，非回归）；HA metering W=12（`switch_p_7_1=on`）待台架查；`tx_diag=1` 路径未单独板测；p191w 最终 postcheck 串口命令截断未重取 |

## 2. 关键结论（已实测）

1. **PHY/link**：`phy_init=0 phy_poll=0` 时无 link；p153 `lport_ports=0x2 phy_init=1 link_cfg=1` 下 EGPHY addr2 在 0.6s 内 Link Up，`LINKCFG port=1 done rc=0` 1000/full/pause/rx_max_size=1522。端口映射：`0x1→port0(GPHY addr1，无链路)`，`0x2→port1(addr2，LAN1 有链路)`，`0x4→port2(addr3，无链路)`，`0xe→port1+2+3`。
2. **SA/ARL**：p162 静态 ARL 写入 + 回读成功（`idx=696 ext=008002 rd_ok=1`，valid=1/1024），RX 帧由 reason=16(unknown_sa) 变为 **reason=17(unknown_da)**；p163 `arl_learn=1` 自动学习（learned=1 fail=0 skip=65）。说明 SA 命中路径已通、缺的是 DA 命中/转发路径。
3. **netdev（ND1/PH3）**：p174（rx_mode=0 kthread+netif_rx）与 p175（rx_mode=1 NAPI）均能收发：board→host ping 3/3、rx_pkts=305/rx_bytes=41445、tx_pkts=55；p174 初次 host ping 失败根因是板 `fw4` 默认 reject（`nft accept` 后 host ping 5/5），非驱动。p176/p177 `tx_port=2/3` 内部 `tx_test 8/8 errors=0`、`bbh_tx[2]/[3]=8`（LAN2/3 无物理链路）。p178 `lport_ports=0xe nd_lport_mask=0xe`：m3lan1/2/3 注册、br-lan 桥接（`brctl addbr br-lan` + m3lan1 + nft accept）host ping 5/5、board ping 3/3、rmmod clean。首启 17.7s 卡死一次（重试成功），原因未定位。
4. **共存（E1）**：GBPM 池 total=32768；dhd 单载占 3072（avail 29696）；xrdp feed=2048/4096/16384 分别占 2048/4096/16384，dhd+xrdp 均正常加载、wl0–2 与 IRQ36/95/96/97 正常、无 Oops/FATAL。启动顺序（dhd→xrdp 或 xrdp→dhd）无影响。**结论：GBPM 够用，feed_entries 可保守取 4096/2048；p180 镜像冻结该配置**。注意 dhd 依赖 `bcm_support_probe.ko`+`bdmf_probe.ko`（p154/p180 的 modules.d）。
5. **缺陷/护栏**：p157a `lport_ports=0 diag=1` 在 `xrdp_m3_diag_phy_scan` 访问未初始化 MDIO 句柄崩溃（`ag_drv_lport_mdio_control_get+0x1c/0x88`）；p171 已有 `DIAG phy_scan skipped` 护栏（`xrdp_m3_probe_main.c:6541`），**p183 板测已真正触发验证（2026-12-30）**：`xrdp_m3: DIAG phy_scan skipped: lport_ports=0 ...`、XRD_RC=0、无 Oops；同轮 p183b 另起冷启确认 `m3lan1 registered`。日志 `logs/p183-guard.log`、`logs/p183b-netdev.log`。
6. **WiFi/WF2**：p65 已有 wl0/wl1/wl2 与 hostapd 生产态（`/opt/wifi/native/bin/...`）；p180 镜像保留全套。`p181`（Phase 1）把 dhd 固定 `msleep(2000)` 改为 ctrl-ring 轮询+doorbell 重敲（2 s 超时回退），并加 50-dhd/rc.local/`wifi-autostart.sh` 自动拉起 AP；**p182（Phase 2）已上板验收**：W3 实测 `ctrl ring drained after 20/30/30 ms`（省 ≈1.97 s/次），boot→wl0 AP-ENABLED **30.91 s**、wl2 **37.99 s**、wl1 best-effort **45.08 s**，0 oops；p182 已整合 W2 模板（verify PASS=243 FAIL=0 WARN=0，独立校验 85/85 PASS）；手机 wl0 1200M 60 s DL4 手机 **760.7** / host **797.4 Mbps**（LAN4 路径，新 LAN1 5G 拓扑下 60 s host 回归延后）；wl2 入桥后 `start-wifi stop` panic 仍为已知限制，脚本只 start 不 stop。
7. **WiFi 模板/W1（WF1，2026-12-30）**：原模板缺 `ieee80211n/ac`、HT/VHT、open 缺 WMM，实测只有 286Mbps PHY/约 253Mbps DL；推荐配置（`port/wifi/m8-drafts/*.recommended.conf`）用 `HT40+ + VHT80(ac)` 达 1200Mbps PHY、wl0 DL4 893.86/UL4 727.95 Mbps（phone 侧 737.3/510.9）；2G 用 `ieee80211n=1` HT20 在 wl2 phone 侧 119–202 Mbps。**当前 dhd 不支持 5G 80MHz HE（ieee80211ax=1 会报 40/80MHz 不支持）**，HE 字段必须条件化；wl1 ch149 需保留原 `nvram-unit1.txt`（`dis_ch_grp=0x07`），勿复制 unit0；`verify.sh` 改模板后应保持 PASS=243（离线模拟通过，未集成）。详细证据/命令/判据/回退见 `docs/plans/M8-wifi-tune.md`。

## 3. 未完成 / 下一步（优先级顺序）

1. ~~**p181 护栏补测**~~ **已完成（2026-12-30，TAG p183）**：直接冷启 `k618p171.elf` + `lport_ports=0 diag=1`，串口出现 `DIAG phy_scan skipped: lport_ports=0 ...`、无 Oops；另轮验证 `m3lan1 registered`。见 `M8-wifi-boot.md` §8。**注意**：计划名“p181”与 WF2 镜像 TAG p181（`k618p181.elf`）不同，p181 已由 p182 取代。
2. ~~**p179 DP3b 板测**~~ **已做 p179a–e + p188a/b/d + p188d2 [D2]（2026-12-30，见 `M8-dp3b-results.md` §4–§10）**：p179 [A] 默认通过；[C] `arl_mcast_fwd=1` 3 条写入 `valid=3/1024`；[E] `arl_learn=1` 学习 2 条、reason 16→17、非精确组播不前缀匹配、`ff:ff` 精确命中 FWD、rmmod `tracked=5 removed=5 errors=0`、stage4 `valid=0/1024` 无残留。p188 修复 parser 后：[A] 默认通过；[B] `arl_add_extra` 静态 host/DA 两项写入 `valid=2/1024`，手工 DA 命中（`.96/.97`）0 RX#/0 应答，未知 DA（`.77`）reason17 + auto-reply 正常，`GO_AFTER_LPORT` 下 reason17 auto-reply 28 条闭环；[D] `arl_del_mac` absent `rc=0`、精确组播项 `da_fwd=1` 写入；**p188d2 [D2] 通过**：同轮加 host SA `00:e0:1a:5c:24:a6`（idx696）+ 精确组播 `01:00:5e:7f:ff:fa`（idx372），valid=2/1024 keep=2，if20 对应 SSDP 突发 0 条 RX#（FWD），LAN0 同 dst 仍 reason16 对照，auto-reply 24×v2、tx_test 8/8、postcheck IRQ39=304、HA off W=0；§10 附只读 WAN/port0 观察。**DP3b 板测闭环**。残留：loaded 行仍 >1024B 截断；p188b 主轮缺独立 postcheck（p188b3 同镜像补检正常）。
3. ~~**E4 并发压测**（p180 镜像）~~ **已完成 2026-12-30，PASS**：见 `docs/plans/M8-coex-e4.md`（p180d=DTB 去 `ignore_loglevel` 改 `loglevel=4`；手机 4 并发 230 Mbps、−1.1%、901/901 ping 0%、0 WARN/oops；`max_pkts` 必须 0）。剩余未做：多客户端/2.4G 并发、长时间 >30min、WPA2 重连/切信道、`wl0` netdev tx 计数口径需以 `wl` 为准。
4. **ND1 补测**：`rx_mode=0`+nft accept 直测；多口 NAPI（`rx_mode=1` + `nd_lport_mask=0xe`）；LAN2/3 物理链路（需要接线到 LAN2/LAN3 才有线上验证）；p178 首启卡死定位（可能 CFE/TFTP 偶发，非驱动）。
5. **DP4 收尾**：FPM `do_not_recycle=0`/硬件回收验证；TX 线上多口（LAN2/3）。
6. **PHY 正式化（PH2/PH3）**：把 p153 的异步 watcher 路径正式化（或注册 phylib `mii_bus`，见 §4 crysister MDIO5），多口 DX/PHY 配置；2.5G BCM54991L/XFI（M9 级）暂不做。
7. **WiFi 收尾（WF2）**：~~dhd 启动 ready 化 + boot 自动加载~~、~~WF1 W1/W2 模板调优~~、~~W2 模板集成进 p182~~、~~Phase 2 板测~~ **均已完成 2026-12-30（见 `M8-wifi-boot.md` §7/§8、`p182-build.txt`、`M8-wifi-tune.md`）**。p182 自动拉起 wl0/wl2/wl1；W3 省 ≈1.97 s；boot→wl0 AP 30.91 s；手机 DL4 760.7 Mbps（手机）/797.4 Mbps（host，LAN4 路径）；0 oops。**遗留**：① wl2 入桥后 `start-wifi stop` 仍会触发 `br_get_link_af_size_filtered` panic，自动脚本只 start 不 stop；② wl1 ch149 phone 扫不到 5745，best-effort 保留（不改 `nvram-unit1.txt`）；③ 2G/5G open 模板未板测；④ 板 LAN4 网线改接外壳 LAN1(5G)、Windows USB if12 192.168.1.104 新拓扑下，60 s host 吞吐回归延后复测（p125_boot TFTP 也需按 192.168.1.104 调整）；⑤ p183b 首载 LINKCFG 因 LAN4 无链路 rc=-11，但 m3lan1 注册成功、carrier watcher 后拉起。WAN/PON/SFP 只读基线归档 → **已归档（2026-12-30）**：`docs/plans/M8-wan-baseline.md`。
8. **清理/文档**：p171 ko 已 strip --strip-debug（未 strip 原件在 `port/xrdp/m3-build/`）；`postcheck.py` 的 WARN 噪声（缺 postcheck 判定脚本细节见 `M8-stageB-netdev-results.md`）；relay PID 30652 已不可重开，下次需重启 relay。

## 4. crysister/bcm685xx 开源项目调研结论（2026-12-26）

仓库：`github.com/crysister/{bcm685xx-immortalwrt,bcm685xx-packages,bcm685xx-uboot,bcm685xx-migration-tools,bcm685xx-factory}`（GPL-2.0-or-later，TEWA-1108V / BCM68560_B1，4 口 2.5G/1G + 10G PON + FXS + 8 核 Runner）。
- **不能直接用于 BGW320（BCM96858/6858）**：全部地址/IRQ/DTS/PHY 绑定 6856（XRDP 0x82d00000 vs 我们 0x82000000；BBH 0x82c00000 vs 我们 BBH_TX 0x82d00000 / BBH_RX 0x82d02000；6858 无 UNIMAC/QEGPHY/SGMIIPLUS2）。PON 驱动补不上（6858 无 PON MAC）；U-Boot/migration/factory 工具为 TEWA 专用（BGW320 CFE+eMMC 不可用）；无 WiFi 代码（对 dhd 闭源无帮助）。
- **架构差异**：它绕开 Broadcom stock RDP 栈（无 ring0/3、feed、q268、SA/TCAM/def_flow）：Core0 跑自写 `rnr_host_bridge.S` 微码，DSPTCHR Ingress PD → 64×16B BBH host ring → Linux 轮询/NAPI；TX 走 host TX ring + FPM 自动回收；L2/卸载由独立 NATC 模块 `ndo_setup_tc(TC_SETUP_FT)` 实现。它们的方案里没有 feed 填不满/SA 学习问题（因为整个 stock 栈不用）。
- **可借**（详见 `M8-crysister-xrdp.md` §5）：① `bcm6856_mdio5.c`（标准 `mii_bus`，C22/C45）对照排查我们 `link=0` 根因（0.5–1 人日，先只读探测 0xff802060/0xff85a068）；② `bcm6856_sbpm.c` 时序、`offload.h` 的 `TC_SETUP_FT` 接线（M9+）；③ `rnr-asm.py` 可反汇编我们 stock `runner_fw_1`（已验证前 30 条全部合法，ISA 族兼容）；④ host-bridge 整套重定到 6858 约 8–15 人日（需先 E1–E3 寄存器验证，高风险）；⑤ 生态文档列出的 rnr-offload nft 接法/ucode/LuCI 参考。
- **已归档**：`vendor/ref/crysister-bcm685xx/`（driver 9 文件、rnr-offload kmod+runner、DTS、patch；584 KB）。完整 5 仓（完整历史，552 MB）已同步到 `vendor/crysister/`（含 `README.md` 清单与 `sync.sh` 刷新脚本）。
- **路线决定（2026-12-26 22:49，用户）**：下周起转向 crysister 全套开源方向，见 `docs/plans/M9-crysister-pivot.md`。

## 5. 构建/产物清单（本日新）

| TAG | 内容 | 产物 | sha256（前 16）/slack |
|---|---|---|---|
| p152 | feed 修复+诊断+PHY/link_cfg | `port/owrt-test/k618p152.elf` | 见 `p152-build.txt`；slack 35,844 B |
| p154 | p152+dhd+gbpmdiag（删 6 项做共存） | `k618p154.elf` | cffe836f…5ac87；slack 970,244 B（不可做 WiFi 测试） |
| p155 | ARL 静态+学习 | `k618p155.elf` | f10defae…7532；slack 4,880,388 B |
| p171 | netdev(ND1)+PHY 护栏+多点 | `k618p171.elf` | 2f9aff8e…；slack 4,855,300 B |
| p179 | DP3b 多 ARL/组播/删除 | `k618p179.elf` | 0c172864…c0bec0a6；slack 4,848,132 B |
| p180 | WiFi+ssh+dhd+gbpmdiag+xrdp 全功能 | `k618p180.elf` | fa0f2bc3…2b30b；slack 2,919,940 B |
| p181 | p180 + W3 ready 化 dhd + W4 boot 自动 WiFi（rc.local/脚本/50-dhd） | `k618p181.elf` / `k618p181.dtb` | b6f6146e…dd4e8；dtb 910816d4…b7929c5（=p180d）；slack 2,913,284 B；**板测未做** |
| p182 | p181 + W2 recommended 模板（4 个）+ wl1 alt-ch149 HT20 + 修订 autostart | `k618p182.elf` / `k618p182.dtb` | 9e4b14ee…abccc；dtb 910816d4…b7929c5；slack 2,911,748 B；**Phase 2 板测通过（2026-12-30）** |
| p183 | 护栏补测 TAG（p171 ELF + loglevel4 DTB；无新 ELF） | `k618p171.elf` + `k618p183.dtb` | p183 日志 `logs/p183-*`；护栏 skipped + m3lan1 注册通过 |

ko：`port/xrdp/xrdp_m3_probe.ko`（p179 源码状态，当前 main.c 含 p179 改动）；`p171` 的 ko 为 `85d7eaca…`（1,636,240 B，stripped）。所有 ELF 由 `pNNN_build.py` + `repack_m3.py` 生成，不写 tftproot（上板前由 runner 复制到 `/mnt/c/tftproot/k618pNNN.{elf,dtb}`）。

## 6. 续做提示

- 板测唯一锁：board-b1 不在了，续做时需新起一个板测代理（先加载 `bgw320-board`、`bgw320-tftp-boot` 技能，核对 HA、出口=if20、`uname -r`、TAG 查重、`pNNN_run.py` 的 P1–P5、零 eMMC 写入、每轮 HA off 幂等判定）。
- 宿主侧：if20=192.168.1.100，board=192.168.1.77/24（netdev 测试时 `ip addr add`）；if18(.101) 连着另一台占 .254 的设备，勿用 `Find-NetRoute` 默认结果。
- **2026-12-30 末拓扑变更**：用户把板 LAN4 网线改接外壳 LAN1(5G) 口、Windows USB 5G 网卡（if12，192.168.1.104）为主路径；旧 p125_boot/p180 脚本硬编码 192.168.1.100/if20，下次上板须按 lead 指示改 TFTP/route（实际执行 p182/p183 时 if20 仍短暂可用，p183b 时 LAN4 已 link down）。
- 跨轮 `nft`：netdev ping 测试前须在板 `nft insert rule inet fw4 input ip protocol icmp accept`（fw4 默认 reject）。
- 重启桥后板端会 `closed`（SSH 丢失）；测试结束务必 HA off 并核对 W=0。
- 2026-12-30 末板已 HA off/W=0（最后为 p188d2）；下轮须 CFE/TFTP 重起（动态 `/etc/wifi` 改动不会保留在 eMMC）；p181 已被 p182 取代。
- 待放进 `SOURCE-PREP.md` §12 的条目见下（本轮已追加摘要）。
