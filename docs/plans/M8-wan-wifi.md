# M8 计划：WAN/PON 与 WiFi 共存/性能

- 对象：BGW320-505（BCM6858/96858），ImmortalWrt 6.18 主线移植
- 性质：只读调研产出；不含代码修改、构建、板测执行
- 基线：WiFi HND17 到 p65；XRDP 有线探针到 p140/p141；WAN SerDes auto_init 已实装但无数据面
- 调研依据（均在工作区实读）：
  - `SOURCE-PREP.md` §8.14–§8.17（L604–L862，含 M6/M7 记录）
  - `port/wifi/REPORT.md`
  - `port/xrdp/analysis/m7-final-status.md`
  - `port/xrdp/M3-DESIGN.md`（task-14/15/16 诊断、资源/退出/风险章节）
  - `port/support/bcm_gbpm.c`（池实现）
  - `immortalwrt/files/usr/sbin/start-wifi.sh`、`port/owrt-test/wifi-userland/root/usr/sbin/start-wifi.sh`、`immortalwrt/files/etc/wifi/hostapd-*.conf`
  - `immortalwrt/staging_dir/target-aarch64_cortex-a53_musl/root-bcm6858/etc/modules.d/40-bcm6858-drivers`
  - 日志与记录：`port/owrt-test/logs/p65-perf-summary.txt`、`p65perf-dhd-load.txt`、`p140-summary.txt`、`p140-dmesg.txt`、`p141-dmesg.txt`、`p140_run.py`、`p95b-boot-tool.txt`
- 标注约定：**[实读]** = 本次直接读到文件/日志/源码；**[推断]** = 由实读事实推出的风险/结论，需实验确认。

---

## 1. WiFi 侧尚未完成事项清单

现状基线（[实读]）：p65 三 radio dhd 加载、wl0/1/2 注册（MSI 96/97/98），三 AP + 手机实测 wl1(5G ch149) 单流 DL 176.10 Mbps / 4 并发 203.23 Mbps / UL 220.37 Mbps，wl2(2.4G ch6) DL 108.82 / UL 183.35 Mbps，60s ping 60/60 0% loss，dmesg oops/timeout=0。`start-wifi.sh` 明确不加载 `dhd.ko`（需先手工 insmod 并等待 wl0/1/2，见 `immortalwrt/files/usr/sbin/start-wifi.sh:3-4`）；`dhd.ko` 只依赖 `bcm_support_probe`（`port/wifi/REPORT.md:10,24,26`）。open 模板 `hostapd-2g.conf`/`hostapd-5g.conf` 未设置 `ieee80211n/ac/ax`、`ht_capab/vht_capab/he_*`，且 `wmm_enabled=0`（WPA2 模板有 wmm_enabled=1）。

| # | 事项 | 证据位置 | 可执行验收标准 | 代价 | 分类 |
|---|------|----------|----------------|------|------|
| W1 | wl0(ch36) 未单独吞吐测 | `SOURCE-PREP.md` §8.17 p65 段（L842–L847）；`SOURCE-PREP.md` §8.16 | 手机锁 wl0 BSSID 做 DL/UL 单流 + 4 并发各 60s，记录 RCPI/速率/板端 CPU，板端 dmesg 0 oops/timeout；给出 wl0 与 wl1/wl2 的对照表 | 0.5h 板测 + 手机 | 省事高价值 |
| W2 | hostapd 模板带宽/HT/VHT/HE 调优 | `immortalwrt/files/etc/wifi/hostapd-*.conf`（5G 模板缺 `ieee80211ac/vht_capab/ieee80211n/ht_capab`；open 模板 `wmm_enabled=0`） | 5G 模板显式 HT/VHT（`ieee80211n=1`、`ieee80211ac=1`、`ht_capab`、`vht_capab`、`wmm_enabled=1`）；18 位 he 仅当 radio 支持 6G/HE 时加 `ieee80211ax=1` + `he_*`；`wifi-userland/verify.sh` 保持 PASS=243；改写后 wl1 4 并发 DL ≥ p65 基线 203 Mbps 或 wl2 ≥ 108 Mbps，且低速率/重传无恶化 | 1–2d（配置 + 板测 + 手机） | 省事高价值 |
| W3 | msleep(2000) 改为 ready 化 | `SOURCE-PREP.md` §8.15 p55 段（L823–L834）；`port/wifi/REPORT.md` | 把 `dhd_bus_start`/`dhd_prot_init` 后的固定 `msleep(2000)` 改为轮询/事件等待（带超时）；验收：wl0/1/2 首次注册成功且 boot 到三接口就绪时间下降 ≥1.5s，p65 现有 3 AP 回归无失败 | 0.5–1d 重编 dhd（写域 `port/wifi`）+ 板测 | 省事高价值（需代码任务） |
| W4 | boot 自动拉起 WiFi（dhd + start-wifi + hostapd） | `start-wifi.sh:1-16`（不加载 dhd）；`40-bcm6858-drivers`（未含 dhd）；`p140_run.py`（p140 手工 lport + xrdp） | 冷启后 40s 内 `lsmod` 见 dhd、`ip link` 见 wl0/1/2、`iw`/`wl` 见三 AP（hostapd 日志 `AP-ENABLED`）；`/etc/modules.d` 或 init 脚本可复现，不依赖人工 `insmod` | 0.5–1d（需集成任务）+ 板测 | 省事高价值 |
| W5 | 多客户端并发 / WPA2 稳定性 / 长时间吞吐 | p65 60s ping 与短测（`p65-perf-summary.txt`）；`port/wifi/REPORT.md` 已知限制 | 两台手机并发 + 板端 4 并发 curl 连续 30min：0 oops、0% ping loss、吞吐衰减 ≤10%、记录频率/温度；WPA2 重连/切信道可用 | 1d 手机 + 板测 | 深水区（稳定性） |
| W6 | WPA3 / 6G | hostapd 二进制为离线集（verify PASS=243）；未见 SAE/6G 模板或实测记录 | 确认 hostapd 编译含 SAE/OWE 与 6GHz 支持；`hostapd-5g-wpa3.conf` 两手机可连且 5min 无 deauth；6G 需另核 radio 能力、country/信道与 DFS | 1–2d（编译选项未知） | 深水区 |
| W7 | WFD / Runner / BLOG 未启用 | `SOURCE-PREP.md` §8.15 p55 与 `port/wifi/REPORT.md`（DHD_HWA/DHDHDR/IPC_DIAG 已开，WFD/Runner/BLOG 未启用） | 明确目标后逐项验收：如 wl1 作 STA（wpa_supplicant 已 -B）扫到 AP 并接入；三 radio 同启；Runner 需伴随 XRDP flow 映射验证 | 2d+（需 dhd 重编与多模块联调） | 深水区 |
| W8 | 吞吐上限解释与优化（CPU/中断/队列） | 板 CPU 上界约 823 Mbps（`p65-perf-summary.txt`）；p65 MSI 计数 12796/92910/60780 | 在 W1/W2 后，对照中断亲和/NAPI/RPS/队列调优，给出瓶颈归因（CPU vs IRQ vs 空口），而非只报数字 | 1–2d | 深水区 |

> 结论：W1–W4 是低风险、可立即产出数据的收尾项；W5–W8 才是深水区，且 W6/W7 依赖 hostapd/dhd 配置调查，不要与 M8 的共存/数据面主线抢资源。

---

## 2. WiFi 与 XRDP 有线栈共存关键问题

### 2.1 事实基线（[实读]）
- **模块与依赖**
  - `dhd.ko` 6,357,776 B（rootfs；`REPORT.md` 构建版 6,355,592 B），`depends: bcm_support_probe`（`port/wifi/REPORT.md:24,26`；`p55` 加载会失败若缺 `bcm_support_probe.ko`）。
  - `xrdp_m3_probe.ko` 6,422,800 B（p140），依赖 `bcm_support_probe + bdmf_probe + bcm_lport_phys`（`SOURCE-PREP.md` L856–L862；`M3-DESIGN.md` modinfo）。
  - rootfs 自动加载表 `40-bcm6858-drivers` 当前含：`bcm_enet_probe`、`bcm_lport_phys`、`bcm_support_probe`、`bdmf_probe`、`rdpa_core_probe`、`rdpa_gpl_probe`、`sdhci_bcm63xx`（[实读] `immortalwrt/staging_dir/target-aarch64_cortex-a53_musl/root-bcm6858/etc/modules.d/40-bcm6858-drivers`）。`dhd` 不在其中。
  - **p140 镜像未加载 dhd**：`p140_run.py` 只预加载 `bcm_lport_phys` 再 insmod `xrdp_m3_probe`；`p140-dmesg.txt` 无 `dhd` / `PCIE-MSI`。**dhd 与 xrdp 同载从未实测**。
  - 大小（rootfs `lib/modules/6.18.69/`）：`dhd` 6.36 MB、`rdpa_core_probe` 4.47 MB、`bcm_lport_phys` 1.70 MB、`bdmf_probe` 0.34 MB、`bcm_support_probe` 0.15 MB、`bcm_enet_probe` 0.15 MB、`rdpa_gpl_probe` 0.09 MB；`xrdp_m3_probe` 另 6.42 MB（p140 重打包加入）。initramfs 43.4 MB（p140 elf 43,425,800 B；p65 42,115,080 B）。
- **内存 / GBPM（最核心冲突）**
  - `port/support/bcm_gbpm.c:24-26`：`GBPM_MAX_MEMSIZE = 64 KiB`，`GBPM_MAX_BUFFERS = 32768`，`GBPM_MEM_PERCENT = 10`；池大小 `pool_bytes = total_bytes * 10 / 100`，按 `BCM_PKTBUF_SIZE=2368 B` 计算（日志 `p95b-boot-tool.txt:45`：`bcm_gbpm: 32768 buffers x 2368 bytes (1214 chunks)`，约 77.6 MiB，已被 32768 上限截断）。
  - p55 实测记录：升到 10% 后 `gbpmdiag total=32768 avail=16384`（`SOURCE-PREP.md` L823–L834 周边；RATIONALE：5% 时池更小导致 `dhd_databuf_alloc failed`，升 10% 消除）。**[推断] dhd 常驻约占 16384 个 GBPM buffer（约一半）。**
  - xrdp feed ring 16：默认 `feed_entries=16384`，**预填 `entries-1 = 16383` 个 GBPM 线性 buffer**；池不足时依次回退 8192/4096/2048/1024；**模块退出不释放 feed/data/17/18 ring，不释放 GBPM/BPM**；重复加载累积占用（`M3-DESIGN.md:91-93,115,243,253,290-291`；p140/p141 日志均 `chosen_entries=16384`）。
  - **[推断] 直接后果**：若先加载 dhd 再加载 xrdp（默认 16384），32768 中 dhd 占 ~16384、xrdp 拿走 16383，几乎无剩余；dhd 后续 RX 申请（动态 GBPM）或新数据流会失败/回退。若先加载 xrdp 再加载 dhd，dhd 启动时 databuf 分配可能失败（同 p55 故障模式）。**这是 M8 首要加强对照实验，且它决定 xrdp 默认 feed_entries 与 GBPM 池策略。**
  - 其它内存占用（[实读] M3-DESIGN/DT）：XRDP 保留 `fpm_pool 128MB`、`rnr_tbls 8MB`、`cfe_rdp 48MB`；DT `dt_reserved_dhd0/1/2` 各 `0xe00000`（42 MB 总）；xrdp 默认 flow 5120 B coherent、rmmod 泄漏 2×131,088 B coherent（ring17/18）、不释放旧 ring 2–3 MiB BPM。
- **IRQ / MSI**
  - dhd 三 radio：`Using PCIE-MSI irq 96/97/98`（`p65perf-dhd-load.txt:32,196,357`；p65 统计 12796/92910/60780），GIC 是 3-cell DT（`M3-DESIGN.md` 诊断段；`bcm_legacy_irq_map` 用 `phys-32`）。
  - XRDP：RXQ0 virq36/hwirq160、RXQ3 39/163、RXQ4 40/164、feed16 52/176、rec17 53/177、rec18 54/178，`IRQF_SHARED|IRQF_ONESHOT` threaded IRQ（`M3-DESIGN.md` IRQ 表/任务段）。
  - 编号无重叠；但二者均落到同一 GIC、默认 CPU 亲和未区分；p140 `p140-dmesg` live 行 `irqs=23`，IRQ52/53/54 在 p140 为 0（见 `m7-final-status.md`）。
- **CPU 亲和 / PCIe / 启动顺序**
  - xrdp RX/task 与 feed/recycle kthread 未设 CPU 亲和（`M3-DESIGN.md`）；dhd 线程/中断亦未见显式亲和设置。A53 四核，9 个中断 + 两个数据面共享 CPU0 的风险需实测。
  - dhd 走 PCIe core0（14e4:aaa4 x1 5GT/s，3 个 PCIe 补丁 706/707/708 + MSI mask 补丁 709，见 `SOURCE-PREP.md` §8.10–§8.11、p55）；xrdp 的 `xrdp_power_reset` 在 R01 后需重调 `bcm_ubus_config()`（`SOURCE-PREP.md` L860；`m7-final-status.md`）。**[推断/待测] 需确认 power_reset 不会复位/扰动 PCIe 与 MSI mask，从而影响已加载的 dhd**。
  - 启动约束：xrdp `stage3` 必须**全新启动、同次启动只跑一次**，`stage5` 绝不可冷启；rmmod 不回滚硬件表/LPORT/PHY/MTU/EEE，也不释放 GBPM。因此含 xrdp 的任何串联测试应设计成"每次冷启一次"；不可在同一启动内先起 xrdp 再重载 dhd 重跑 xrdp。
  - p65 启动路径：`40-bcm6858-drivers` 自动加载 `bcm_enet_probe`/`rdpa_core_probe` 等 → 手工 insmod dhd → start-wifi。p140 路径：仅 `bcm_lport_phys` → insmod xrdp。**[推断/待测] `bcm_enet_probe` 与 `xrdp_m3_probe` 同载是否会争用 lport/NETC/RDAP 状态**（p140 未加载 `bcm_enet_probe`，p65 未加载 xrdp）。
- **initramfs 体积**：现 43.4 MB 已含 dhd/rdpa/bcm_lport_phys 等 ~13.3 MB 模块 + wifi 用户态；加入 `xrdp_m3_probe.ko` 6.42 MB 后需重新核算压缩后 cpio 体积与 CFE 内存启动余量（p140 43.4 MB 已实测可起；再叠加 wifi 用户态可能逼近阈值，需实算）。
- **并发流量影响**：xrdp p140 仅收 64 包、auto-reply 4 帧、tx_test 8/8，无生产 netdev、无吞吐基线；WiFi 单 radio 实测最高 220 Mbps UL、4 并发 203 Mbps DL；板 CPU 上限约 823 Mbps。**[推断]** xrdp CPU_RX 仅 64 项 ring，若做千兆 WAN 生产流量会很快成为瓶颈，必须扩容 ring/多核/PPE offload；在 M8 共存实验中，xrdp 流量应分档（静态共存 → ARP/ICMP 注入 → 小流量 UDP/iperf 或 netdev 后打流），不要一开始就做满吞吐。

### 2.2 必须先做的对照实验（只读/板测，不改主代码）
1. **E1（GBPM 水位）**：冷启 p65 同源镜像，分三组：(a) 只 `insmod dhd` → `gbpmdiag` 记 total/avail；(b) `insmod xrdp_m3_probe feed_entries=16384` 然后 `insmod dhd`；(c) 反向 `dhd` → `xrdp`（16384/8192/4096 各一次冷启）。每组记录 `feed ring id=16 chosen_entries=`、`FATAL: dhd_databuf_alloc`、`bcm_gbpm:`、`/proc/interrupts`、`dmesg | grep -i 'xrdp\|dhd\|gbpm'`。判据：dhd 无 alloc 失败、三 wl 注册、xrdp `chosen_entries` 符合预期、GBPM avail 不低于安全水位（建议 ≥4096）。
2. **E2（IRQ/亲和）**：同载后 `/proc/interrupts` 验证 MSI 96/97/98 与 virq 36/39/40/52/53/54 均增长；`echo <mask> > /proc/irq/N/smp_affinity` 把 dhd 与 xrdp 分核，比较 WiFi 4 并发 DL 与 xrdp rx_pkts/延迟。
3. **E3（启动顺序）**：对照"模块自动加载表保留 `bcm_enet_probe`/`rdpa_core_probe`"与"仅加载 `bcm_support_probe+bdmf_probe+bcm_lport_phys`"两种镜像，确认 xrdp stage3 rc=0 且 dhd/三 wl 正常；这也决定 W4 的 boot 集成方式。
4. **E4（并发压测）**：在 E1–E3 通过后再做手机 4 并发 + xrdp 小流量 10–30min，观察 GBPM avail、oops、ping loss、吞吐衰减、温度/降频。

---

## 3. WAN/PON/SFP 现状与前置依赖，以及 M8 定位

### 3.1 现状（[实读] `SOURCE-PREP.md` §8.14–§8.15、L856–L862）
- SerDes：`port/support/bcm_wan_serdes.c`（约 800 行）面向 **BCM6858 板载 GPON Eagle ONU10G**（WAN RU 0x80144000 + PMI、PON TXEN GPIO59、PRBS 7/15/23/31、`selftest` 参数）；非 GPON 返回 `-EOPNOTSUPP`。
- auto_init：`bcm_wan_serdes_auto_init()` 默认 `auto_init=1`，仅在 scratchpad `RdpaWanType == GPON` 时配置；调用点是 `enet.c` 的 `bcm_enet_init()`（`rdpa_init_system()` 之后）。p42 日志已出现 `PLL0_LOCK=1`、`RX_DSC_LOCK=0x1`、`DSC_STATE=9`（GPON SerDes ready）。
- 数据面：**无** BBH_PON / GPON MAC / OMCI / veip / WAN lport/flow/PHY 配置；`rdpa_init_system_fiber()` 是 GPL 中 `wan_serdes_config` 的唯一调用者但未被调用（M6 集成决策，见 SOURCE-PREP §8.15）；`rdpa_core_probe` 的 `rdpa_init_system()` 已完成，PON BBH=8 在 p140 时钟门控/诊断中被跳过。
- SFP：本次检索 SOURCE-PREP、`port/xrdp`、`port/owrt-test`、immortalwrt 未见 SFP 实现或实验记录；vendor SDK 5.02.04patch2xpon 中有 `rdp/projects/PON_6858` 与 proprietary gpon 源码，但未编译成内核模块。板载 WAN SerDes 面向 GPON BOSA，不是 SFP cage 驱动。

### 3.2 前置依赖链
```
lport/port（lport_ports 现默认 0x1=LAN1；tx_setup 硬编码 q=160+port/bb_id/quantum=255；port0=XLMAC1_0_RGMII，port1=XLMAC0_1_2P5G，port2/3=XLMAC0_2/3_1G）
  → PHY/link_cfg（phy_init/link_cfg 尚未验证；宿主 if20 仍 Disconnected，见 m7-final-status）
  → BPCM/BBH_PON（BBH8 未配置；时钟门控只覆盖 BBH_RX/TX 0..7）
  → GPON/PON MAC + OMCI + veip/flow 分类
  → PON WAN 数据面（无）
```
SFP 另有硬件槽位/I2C/GPIO/光模块/模式选择前置（未查实），**需先由硬件/用户确认目标形态是板载 GPON 还是 SFP WAN**。

### 3.3 M8 定位建议
- **不把 PON 数据面作为 M8 交付**（记录阻塞）：理由：(a) 生产 netdev/多口/PHY 尚未成立（M7 仅 LAN1 最小收发）；(b) GPON MAC/OMCI/BBH_PON/lport 配置均为空白，工作量独立成项目；(c) 缺少可用上游 GPL 的 PON 数据面集成路径，风险高。
- **M8 可做的低风险动作（只读/证据归档）**：
  1. 从 p65/p140 boot 日志确认 `wan_serdes`/`auto init` 行是否实际出现（p65 自动加载 `bcm_enet_probe` 时 `bcm_enet_init()` 是否走到 `wan_serdes_auto_init()`，以及 scratchpad `RdpaWanType` 是否通过）；若日志被裁/缺失，补一次冷启日志采集（不改代码）。
  2. 记录 WAN port 预留、PHY 地址、DTS/时钟/GPIO 清单，形成 WAN/PON 阻塞清单与后续里程碑（M9+）。
  3. 明确 SFP 需求需硬件确认，另立任务评估；在 SFP 需求澄清前不承诺任何 SFP 代码。

---

## 4. 与数据面/多口任务的先后顺序建议

推荐顺序与理由：

1. **WiFi 收尾快项（W1–W3、W4）**：不改 xrdp 即可独立完成，产出稳定 WiFi 基线（wl0 数据、模板调优、ready 化），后续共存压测才有可比基准；避免在 xrdp 加载后 rmmod/重载的不确定性上浪费时间。
2. **共存静态对照（E1–E3，先只读/板测）**：**必须紧接 WiFi 快项并早于数据面扩容**。核心原因：GBPM 是 dhd 与 xrdp 共享的 32768 上限池，xrdp feed ring 默认占用 16383 个且不释放；`feed_entries` 默认值、GBPM 水位策略、启动顺序、`bcm_enet_probe` 是否同载，都会直接影响后面 xrdp production netdev 的 ring/queue 规模设计。先定策略，避免数据面做完后返工。
3. **xrdp 生产 netdev + 多口/PHY link（M7 遗留）**：在 E1–E3 给出可行的共存资源方案后再扩：production `bcm_enet`/EMAC/netdev、多口 LAN1–LAN3（或 `lport_ports=0xf`）、`link_cfg`/PHY、q268→ring0 稳态、ring34=0 回归、TX 通用化（去硬编码 `qm_q=160+port`）。多口本身需要先验证 `bcm_enet_probe` 与 xrdp 的共存（E3），否则会出现两套 lport 初始化互相覆盖。
4. **WiFi + xrdp 并发性能/稳定性（E4）**：在 2、3 之后做手机 + xrdp 同跑，评分/调优 IRQ 亲和、GBPM 水位、吞吐衰减；这也是 M8 的最终性能结论点。
5. **WAN/PON/SFP**：仅做证据归档与阻塞登记，最后作为并行只读任务；不阻塞 1–4。若用户明确要求 PON 数据面，再单独立项。

理由归纳：**共享资源（GBPM/IRQ/CPU/lport）策略先于吞吐扩容**；**WiFi 稳定基线与 xrdp 可实现性先于共存调优**；**WAN/PON 依赖链最长且无数据面基础，M8 只记录阻塞**。

---

## 5. 子任务包（写域=文件路径）、板测/手机测判定信号、风险

> 写域均为报告/分析文件或测试记录；本计划不修改已有源码/配置。若子任务需改代码，写入对应域并在独立任务中评审。

| 包 | 内容 | 写域（可交付文件） | 判定信号（板测/手机测） | 主要风险 / 前置 |
|----|------|--------------------|--------------------------|------------------|
| M8-A | WiFi 收尾：W1 wl0 ch36 吞吐 + W2 hostapd 模板调优 | `port/wifi/REPORT.md`、`immortalwrt/files/etc/wifi/hostapd-*.conf`（如需改模板则另开代码任务） | 手机：锁 BSSID、MTU1500、4 并发 curl，wl0/wl1/wl2 DL/UL 与 p65 基线对照；板：`dmesg` 0 oops、`wl` 关联/速率、`ip link`/`iw`；`wifi-userland/verify.sh` PASS=243 | 6G/HE/DFS 配置；WPA3 需要 hostapd 支持；手机热降频/省电需锁频；hostapd 模板改动影响 verify |
| M8-B | WiFi 启动/ready 化：W3 msleep ready、W4 boot 自动起 dhd+wifi | `port/wifi/`（dhd 补丁/构建）、`immortalwrt/files/usr/sbin/start-wifi.sh`、`etc/init.d` 或 `modules.d`（代码任务）；报告 `port/wifi/REPORT.md` | 冷启后 40s 内 `lsmod` 含 dhd、`ip link` 见 wl0/1/2、hostapd 日志 `AP-ENABLED`；boot 到就绪时间下降 ≥1.5s；p65 三 AP 回归 | 与 `40-bcm6858-drivers` 自动加载顺序耦合（E3 先定）；dhd 异步 init 时序风险；必须重编 dhd（board 验证） |
| M8-C | 共存资源静态对照（E1 GBPM / E2 IRQ 亲和 / E3 启动顺序） | 分析报告 `port/xrdp/analysis/m8-coexistence.md`（仅报告；日志引用 `port/owrt-test/logs/`） | 板测：`gbpmdiag` total/avail、`feed ring id=16 chosen_entries=...`、`dmesg | grep -E 'bcm_gbpm|dhd_databuf_alloc|Using PCIE-MSI|feed entries'`、`/proc/interrupts`、`xrdp_m3: live[...]`；判据：dhd/wl0/1/2 正常、xrdp `stage=3 remapped=1`、无 `dhd_databuf_alloc failed`、GBPM avail ≥4096；E2：分核前后 WiFi 4 并发吞吐回退 <5% 且 xrdp RX 正常 | **最高风险**：xrdp feed ring 默认 16383 几乎吃光 dhd 后的 16384 剩余；rmmod 不释放 GBPM/BPM/ring、stage3 每启动只能一次，失败=冷启；p140 未含 dhd，无历史共存数据；p140 `xrdp_power_reset` 对 PCIe/MSI 的影响需先确认 |
| M8-D | xrdp 生产数据面/多口（M7 遗留，按 E1–E3 结论定 ring/queue 规模）：production netdev/EMAC、多口 LAN1–3、PHY `link_cfg`、q268→ring0、ring34=0、TX 去硬编码 | `port/xrdp/` 分析/设计（`port/xrdp/analysis/`）、`port/xrdp/m3-build-*/`（后续代码任务）；报告 `port/xrdp/analysis/` | 板测：`ip link` 见生产 netdev/多口 UP、ping/ARP 通、q268 消费与 ring0 收帧持续、宿主 if20 UP；xrdp `live` qm/ring 统计增长；`irqs` 增长 | 依赖 M8-C 的 GBPM/启动策略；`bcm_enet_probe` 与 xrdp 同载冲突未验证；`link_cfg` PHY 地址/XLMAC/EGPHY 映射待首帧；rmmod 不回滚、仅冷启可重置 |
| M8-E | WiFi + xrdp 并发压测与调优（E4） | 报告 `port/xrdp/analysis/m8-coexist-perf.md` + `port/owrt-test/logs/` 记录 | 手机：4 并发 curl + 板端 ping 60s 0% loss；板：xrdp `rx_pkts` 增长、`/proc/interrupts` MSI+virq 计数、GBPM avail 无耗尽、30min 0 oops/超时、吞吐衰减 ≤10%、记录频率/温度 | 依赖 M8-A/B/C/D；手机走 WiFi 时 USB 宿主 L2/L3 需先确认（p65 已知宿主到板 L2/L3 未通，Windows 防火墙/portproxy 未改）；xrdp 仅 64 项 ring 需先扩容才可做高吞吐 |
| M8-F | WAN/PON/SFP 只读基线归档（不推进数据面） | 报告 `port/xrdp/analysis/m8-wan-baseline.md`（或并入本计划附录） | 只读判据：boot 日志出现 `wan_serdes`/`auto init`/`PLL0_LOCK=1`/`RX_DSC_LOCK=0x1`；无写寄存器、无新模块加载；形成依赖清单与阻塞表 | 无数据面；若 p65 自动加载路径未触发 auto_init，需补一次冷启日志；SFP 形态需硬件确认；vendor gpon 为封闭实现，不要据此承诺时间表 |

### 5.1 判定信号补充（手机测与环境）
- 手机测须按既有铁律：锁 BSSID 防漫游、宿主 WSL 服务端 + portproxy + MTU 1500、4 并发 curl、关注热降频/省电；板端 `/proc/interrupts`、`dmesg`、`wl`、`gbpmdiag`；xrdp 侧 `xrdp_m3: live[diag_dump]` / `stage=3` / `feed chosen_entries` / `irqs` / `rx_pkts`。
- p65 串口/性能摘要指出宿主经 USB 5GbE/1GbE 到板 L2/L3 当前不通（board→host 100% loss，Windows 防火墙/portproxy 未改）——这会影响任何需要"宿主↔板"打流的测试，应作为 M8-E 的前置环境项先解决（配置宿主防火墙/portproxy 或改用板端服务 + 手机直连）。**不得**为绕过它而改板代码。
- WAN/PON 只读判据中，若日志出现 `auto init: RdpaWanType=GPON ...` 即证明 auto_init 路径在当前镜像仍生效；反之需要定位 `bcm_enet_probe` 未触发/参数/scratchpad gate，并登记为阻塞而非静默跳过。

### 5.2 总体风险
1. **GBPM 池双吃（高）**：dhd ~16384 + xrdp feed 16383 vs 32768 上限。需在 E1 定 `feed_entries` 默认策略与 GBPM 水位；若两模块同载不可行，需明确"xrdp 用较小 feed（如 4096/2048）"或"分时冷启"决策并记录取舍。
2. **泄漏/不可回滚（高）**：xrdp 不释放 GBPM/BPM/ring、rmmod 不回滚硬件；dhd 与 xrdp 同次启动重载不可行。M8 所有板测必须是冷启一次一测；测试脚本需显式冷启。
3. **未验证组合（高）**：`bcm_enet_probe`（p65 自动加载）+ `xrdp_m3_probe` 同载、`xrdp_power_reset` 对 PCIe/MSI 的影响、`bcm_lport_phys` 被两模块共用，均无实测。
4. **initramfs 体积/加载余量（中）**：再加 xrdp 6.42 MB 及 wifi 用户态后需重算（当前 43.4 MB）。若超预算，优先裁非必需模块/固件，不要删 dhd 或 xrdp 依赖。
5. **测试环境（中）**：宿主↔板 L2/L3 未通、手机热降频、hostapd 离线二进制可能缺 SAE/6GHz 支持；这些会误判吞吐/连接失败，需先排除。
6. **范围蔓延（中）**：WAN/PON 依赖链长、无数据面，M8 只做只读归档；SFP 需硬件确认，不纳入 M8 承诺。

---

## 6. 一页式结论

- **WiFi 待办**：先做 W1（wl0 ch36 吞吐）→ W2（hostapd 模板 HT/VHT/HE）→ W3（msleep ready）→ W4（boot 自动起 WiFi）；W5–W8（多客户端/WPA3/6G/WFD/BLOG/上限归因）为深水区。
- **共存最优先**：E1 GBPM 水位（dhd ~16384 + xrdp feed 16383 / 32768 上限；xrdp 不释放）→ E2 IRQ/亲和（MSI 96/97/98 vs virq 36/39/40/52-54）→ E3 启动顺序（`bcm_enet_probe` 是否同载）→ E4 并发压测。这些必须先于 xrdp 生产 netdev/多口扩容，否则共享资源策略返工。
- **WAN/PON**：SerDes auto_init 已有（p42 日志成功），但无 BBH_PON/OMCI/lport/PHY/数据面；SFP 无实现。M8 只做只读证据归档与阻塞登记，不推进；建议 M9+ 单独立项。
- **先后**：WiFi 快项 → 共存静态实验 → xrdp netdev/多口/PHY → WiFi+xrdp 并发性能 → WAN/PON 只读归档。
- **首要风险**：GBPM 双吃与不可卸载回滚；所有板测按"冷启一次一测"执行。
