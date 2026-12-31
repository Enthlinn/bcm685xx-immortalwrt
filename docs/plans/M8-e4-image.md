# M8 E4 共存压测镜像（TAG p180）构建记录与上板建议

> 状态：**仅构建与离线校验完成**（未上板、未碰串口/HA/TFTP，未写 `/mnt/c/tftproot`）。
> 本文件记录 `k618p180.elf` 的 manifest、依赖检查、CPIO/ELF 布局，以及 E4 上板加载顺序建议与风险。
> 释放记录：`port/owrt-test/p180-build.txt`；构建脚本：`port/owrt-test/p180_build.py`；
> 日志：`port/owrt-test/logs/p180-repack.txt`、`port/owrt-test/logs/p180-verify.txt`。

## 1. 目标与产物

E4 目标：在同一内核/initramfs 中同时具备 **WiFi 生产用户态 + SSH + dhd.ko/gbpmdiag.ko + p171 版 xrdp_m3_probe.ko（PH3 per-lport TX + ND1 Stage B netdev/ARL/PHY）**，用于在 CFE 内存启动下做 WiFi + xrdp netdev + ARL 共存压测。p154 曾为腾空间删除了 libcrypto/libssl、hostapd/wpa_supplicant/hostapd_cli、dropbear，因此 p154 不能做 WiFi/SSH 测试；p180 以 **p171** 为 base，保留全部 WiFi 用户态和 SSH，只删一个未使用的大内核模块。

| 产物 | 大小 (B) | SHA-256 |
|---|---:|---|
| `port/owrt-test/k618p180.elf` | 43,425,800 | `fa0f2bc372009bbe1938669a596be6e48687568e001ef0f47101a81c9102b30b` |
| `port/owrt-test/k618p180.dtb` | 7,665 | `621fdcc94c82684f4c4a5bf59a97e72b30a73cd6d732ca8e8219a3e54f63cf15` |
| `port/owrt-test/p180_build.py` | 19,851 | `5b7393cdbe7bd7bf5798aaca2f4511e500bcb5d69e232c3b4c6ff505e424b330` |
| `port/owrt-test/logs/p180-repack.txt` | 2,732 | `d514b66e20241dc82281b3f99bd2dc9356aadaccf0ec4268858053e0f723cfae` |
| `port/owrt-test/logs/p180-verify.txt` | 3,255 | `e29c046e3061b7de9e0996254ffd848446c98b6f75da6efaba87655609860783` |

Base（构建前后均校验未变）：
- `port/owrt-test/k618p171.elf`：43,425,800 B，SHA-256 `2f9aff8e887f5b9cbbe97e3fe72d0add19e04cead82ecf44c45ea9de5a8e3dbf`（与 `p171-build.txt` 一致）
- `port/owrt-test/k618p171.dtb` = `k618p152.dtb`：7,665 B，SHA-256 `621fdcc9…f63cf15`（与 `p180.dtb` 字节相同）
- p171 内嵌 `xrdp_m3_probe.ko`：1,636,240 B，SHA-256 `85d7eacad80cac6bb401f7b53fb4fe14105d336e2b82e43587f5b209d99ff255`（= `p171-build.txt` 记录的 stripped ko；磁盘 `port/xrdp/xrdp_m3_probe.ko` 亦同）

## 2. Manifest（删 / 增 / 保留）

### 2.1 删除（1 项，唯一腾空间来源）

| 条目 | 大小 (B) | SHA-256 | 原始记录 |
|---|---:|---|---|
| `lib/modules/6.18.69/rdpa_core_probe.ko` | 4,466,984 | `375bbed7267e0a8bb788b1ede7e721cb8545f013c84bee864ecb89765bd2722d` | ino 1191，raw 4,467,136 B |

腾出空间：4,466,984 B；需求缺口 = dhd 6,357,776 + gbpmdiag 44,640 − p171 slack 4,855,300 = **1,547,116 B**（外加记录头开销约 380 B），删除后新 slack 2,919,940 B，余量约 1.37 MB。

**删除理由与依赖检查**：
1. `rdpa_core_probe.ko` 不在 `etc/modules.d/40-bcm6858-drivers`（该文件仅有 `bcm_support_probe` + `bdmf_probe`），不会自动加载。
2. `modinfo rdpa_core_probe.ko`：`depends=rdpa_gpl_probe,bdmf_probe,bcm_support_probe,bcm_lport_phys`；本 base **没有** `rdpa_gpl_probe.ko`，该模块在此镜像内本就不可加载。
3. 反向依赖仅有 `bcm_enet_probe.ko`（也在 base 内，但同样依赖缺失的 `rdpa_gpl_probe`，且不在 modules.d；E4 不使用 bcm_enet/rdpa 栈）。`xrdp_m3_probe.ko` 依赖 `bcm_lport_phys,bcm_support_probe,bdmf_probe`；`dhd.ko`/`gbpmdiag.ko` 依赖 `bcm_support_probe`，均与 rdpa 无关。
4. rootfs 文本检索：仅 APK 数据库元数据（`lib/apk/db/installed`、`lib/apk/packages/kmod-bcm6858-drivers.list`）提到该模块，无任何 init 脚本/配置/用户态工具引用。
5. 与 E1（p154，同一 p152 根基座）实测一致：p160 只加载 `bcm_lport_phys` + `xrdp_m3_probe` + `dhd` 即可运行（依赖的 `bcm_support_probe`、`bdmf_probe` 为 base 自带），`rdpa_core_probe` 未加载也无影响（见 `M8-coex-e1.md`）。

未删除其他任何文件，未裁剪 WiFi 用户态、固件、配置或 ko。若后续需要 `bcm_enet_probe`/rdpa 栈，p180 不适用（p171 base 也没有 rdpa_gpl_probe）。

### 2.2 新增（2 项，源与 p154 相同）

| 条目 | 大小 (B) | SHA-256 | CPIO 字段 |
|---|---:|---|---|
| `lib/modules/6.18.69/dhd.ko` | 6,357,776 | `d77e25da021e0cb6df14330953082297db88a59e0c867e15d2c34357a235f7e8` | mode 0664，mtime 1797328469，ino 1517 |
| `lib/modules/6.18.69/gbpmdiag.ko` | 44,640 | `590f1104c5cbc71f0c442e2aa495fc9fddab28c8ca7370b6d59a6b65d42dd3dc` | mode 0664，mtime 1797328469，ino 1518 |

- 源：`immortalwrt/files/lib/modules/6.18.69/{dhd,gbpmdiag}.ko`（与 `build_dir` 副本、p154 内嵌副本 SHA 一致）。
- `modinfo`：两者 `vermagic=6.18.69 SMP mod_unload aarch64`，`depends=bcm_support_probe`。
- 顺序：保持 p171 原有 793 条顺序不变，在 `TRAILER!!!` 前按 p154 习惯追加 `dhd.ko`、`gbpmdiag.ko`。

### 2.3 保留（p171 原 794 条中保留 793 条，逐条 raw 字节一致）

必须保留且已校验的项（节选；全部 793 条保留记录在独立校验中逐条比对 raw bytes 一致）：

- xrdp 与依赖：`xrdp_m3_probe.ko`（1,636,240，`85d7eaca…`）、`bcm_support_probe.ko`（146,504，`95132b28…`）、`bdmf_probe.ko`（340,160，`4c64f9b2…`）、`bcm_lport_phys.ko`（1,703,504，`b7256727…`）。
- WiFi 生产用户态：`opt/wifi/native/bin/{hostapd(514,281,7c8c24bd…), wpa_supplicant(473,337,0dc223d5…), hostapd_cli(45,155,eec2454c…)}` 及 `/opt/wifi/native` 其余全部文件（含 `lib/libnl-tiny.so`、`libubox.so.20210516`、`libubus.so.20210630` 等）。
- 动态库与脚本：`usr/lib/libcrypto.so.3`（4,969,440，`e35cb34b…`）、`usr/lib/libssl.so.3`（1,095,460，`83de8499…`）、`usr/sbin/start-wifi.sh`（14,541，`6ff56e40…`）、`usr/sbin/hostapd`/`hostapd_cli` wrapper（314/322 B）。
- 配置与固件：`etc/wifi/hostapd-{2g,5g,5g-wpa2,wpa2}.conf`、`etc/wifi/wpa_supplicant.conf`、`etc/wlan/dhd/43684b0/{rtecdc.bin, nvram.txt, nvram-unit{0,1,2}.txt}`。
- SSH：`usr/sbin/dropbear`（238,787，`c76454fb…`）、`etc/init.d/dropbear`、`etc/rc.d/S19dropbear`、`etc/config/dropbear`、`etc/shadow` 等。
- 自动模块列表：`etc/modules.d/40-bcm6858-drivers` 仍为 `bcm_support_probe` + `bdmf_probe`（29 B，`b0a6239f…`）。

## 3. CPIO / ELF 布局（压缩、对齐、容量）

沿用 p171 ELF 布局，完全不改内核/头部：

| 项 | p171 base | p180 | 说明 |
|---|---:|---:|---|
| ELF 大小 | 43,425,800 | 43,425,800 | 布局不变 |
| ELF prefix (0x1000) | — | 与 p171 字节相同 | magic/header 未动 |
| 内核 payload 0..10,576,732 | — | 与 p171 字节相同 | 内核未重编 |
| CPIO_START | 10,576,732 | 10,576,732 | |
| CPIO 条目（total / real） | 795 / 794 | 796 / 795 | 增 1 净条目 |
| CPIO raw（按 4B 对齐） | 26,714,812 | 28,650,376 | |
| `__initramfs_size`（按 512B 对齐） | 26,715,136 | 28,650,496 | 写于 ELF 偏移 42,147,168 |
| capacity | 31,570,436 | 31,570,436 | = SIZE_OFF − CPIO_START |
| slack | 4,855,300 | **2,919,940** | 余量 2.92 MB |
| trailer 后间隙 | 4,855,300 | 2,920,060 | 全 0 填充 |
| post-initramfs bytes | 1,274,528 | 1,274,528 | 与 p171 字节相同 |

压缩：CPIO 为每文件独立 gzip 成员（记录按 p154/repack_m3 方式保留/重建：保留项直接复用 p171 raw 记录，新增 dhd/gbpmdiag 以 `gzip -9 -n` 生成；文件名、字段顺序与 p154 一致）。对齐：文件名后按 4 B 对齐，archive 尾按 512 B 对齐写 `__initramfs_size`。新增记录后 trailer 数据结束至 `SIZE_OFF` 之间全 0（独立校验确认 2,920,060 B 全 0）。

## 4. E4 上板加载顺序建议（串口为主）

> 以下为基于 p160/E1 实测与 `M8-nd1-design.md` 的建议流程，**本次构建未上板验证**。E4 测试时建议由持板方按此执行。

### 4.1 CFE 内存启动与底座确认
1. CFE 用 `k618p180.elf` / `k618p180.dtb` 做内存启动（不写 eMMC；参数同既有 CFE 流程；本次不写 TFTP 目录）。
2. 串口进 root 后先确认基座：`lsmod | grep -E 'bcm_support|bdmf|xrdp|dhd|gbpm'`；期望自动加载 `bcm_support_probe`、`bdmf_probe`。`ls /lib/modules/6.18.69/` 应含 `dhd.ko`、`gbpmdiag.ko`、`xrdp_m3_probe.ko`、`bcm_lport_phys.ko`、`bcm_support_probe.ko`、`bdmf_probe.ko`。
3. 先记录基线 GBPM：`insmod /lib/modules/6.18.69/gbpmdiag.ko; dmesg | grep gbpmdiag; rmmod gbpmdiag`（打印 `total/avail/maxdyn`、alloc128）。

### 4.2 模块加载顺序（建议 dhd → 验证 WiFi 接口 → xrdp）
E1 已验证 dhd 与 xrdp 两种顺序均可切流；E4 建议先 dhd 再 xrdp，便于先确认 WiFi 基线、并让 dhd 的 GBPM 分配先落定：

```sh
# 1) dhd（依赖 bcm_support_probe，base 已自动加载）
insmod /lib/modules/6.18.69/dhd.ko iface_name=wl dhd_mac_base=20:78:52:c9:7d:37
# 等 wl0/wl1/wl2 出现（dhd 初始化约需数秒~十余秒；若 wl1 校准异常，可参考 p65
# setup 的做法：cp /etc/wlan/dhd/43684b0/nvram-unit0.txt .../nvram-unit1.txt 后冷启重试）
ls /sys/class/net; insmod /lib/modules/6.18.69/gbpmdiag.ko; dmesg | grep gbpmdiag; rmmod gbpmdiag

# 2) xrdp 的 Link Layer 依赖（insmod 不会自动拉起依赖）
insmod /lib/modules/6.18.69/bcm_lport_phys.ko

# 3) xrdp_m3_probe（p171：Stage B netdev，LAN1/port1/addr2）
#    参考 p171_run.py [C]，把 lport_ports 收到 0x2、diag 关掉以降低串口输出；
#    压测必须 max_pkts=0（64 会在 64 包后 mask RXQ3）、dump_limit=0；DTB 须用 k618p180d.dtb
#    （去 ignore_loglevel 改 loglevel=4，否则每帧 pr_info 打满串口拖到 ~3Mbps，见 M8-coex-e4.md）：
insmod /lib/modules/6.18.69/xrdp_m3_probe.ko \
  stage=3 enable_writes=1 lport_ports=0x2 rx_budget=256 dump_limit=0 \
  max_pkts=0 diag=0 recycle_rings=1 \
  feed_entries=2048 ring34=1 clk_gate_off=1 ic_timeout_us=500 ic_max_pkt=32 \
  tx_port=1 tx_test=0 tx_auto_reply=0 \
  src_mac=20:78:52:c9:7d:3c board_ip=192.168.1.77 host_ip=192.168.1.100 \
  link_cfg=1 phy_init=1 phy_poll=1 phy_wait_ms=30000 \
  netdev_mode=1 nd_lport_mask=0x2 rx_mode=0
```

- 参数含义与校验：`netdev_mode=1` 要求 `stage=3`、`lport_ports!=0`、`nd_lport_mask` 与 `lport_ports & 0x0e` 有交集（0x2 对应 port1/LAN1）；会强制 `tx_auto_reply=0 tx_test=0`。`rx_mode=0` 为 kthread + `netif_rx`（p171 Stage B 默认路径）；后续可改 `rx_mode=1 napi_budget=64` 测 NAPI（`request_irq` 共享中断）。若想跑 PH3 多口可把 `nd_lport_mask` 改 `0x6`/`0xe` 并同步 `lport_ports`（注意 `lport_ports=0` 且 `diag=1` 的旧 Oops 已在 p171 修复，但 E4 建议固定 `lport_ports=0x2`）。
- 期望日志：`feed: create ... gbpm_avail=...`、`tx: netdev setup mask=... ready_mask=...`、`netdev: ready ... ports=1 rx_mode=kthread-netif_rx(0)`、`m3lan1 registered ...`、`netdev: carrier port=1 up=1 dev=m3lan1`（PHY watcher 在 link_cfg/phy_init/phy_poll 后约 0.5 s 更新）；`ip link set m3lan1 up`。
- GBPM 预算（E1 实测口径）：总 32768；dhd 约 3072；xrdp `feed_entries=2048` 时 dhd+xrdp=5120，avail≈27648；`feed_entries=16384` 时 avail≈13312。E4 压测用 2048/4096 起步，不直接上 16384；用 gbpmdiag 前后核对总量。加载前可先 `dmesg -c` 便于过滤。
- 切换提醒：Stage 3/feed 环建立后不能在同一次冷启动内二次 `insmod` xrdp（POSIX 共享内存对象 `test_m3f_*` 需冷启清理）；`rmmod` 不代表 HW 回滚。

### 4.3 WiFi AP 拉起（start-wifi.sh / hostapd）
- `start-wifi.sh` **不加载 dhd**；dhd 起来且 `wl0/wl1/wl2` 存在后，在接口上 up/radioon 再由脚本渲染配置并启动 hostapd：
  ```sh
  /usr/sbin/start-wifi.sh -i wl0 -m 5g -p bgwtest1234 -b br-lan start   # 5g-wpa2.conf: ch36
  /usr/sbin/start-wifi.sh -i wl1 -m 5g -p bgwtest1234 -C 149 -b br-lan start
  /usr/sbin/start-wifi.sh -i wl2 -m 2g -p bgwtest1234 -b br-lan start
  /usr/sbin/start-wifi.sh -i wl0 status
  ```
  p65 的实测结果是三路 AP 均 `AP-ENABLED`。脚本渲染 `/tmp/wifi-$IFACE-hostapd.conf`（基于 `etc/wifi/hostapd-*-wpa2.conf` 覆盖 interface/channel/ssid/pass），日志 `/tmp/wifi-$IFACE-hostapd.log`，pid `/var/run/hostapd/$IFACE.pid`；`/usr/sbin/hostapd` 与 `/usr/sbin/hostapd_cli` 是 pin 了 `LD_LIBRARY_PATH=/opt/wifi/native/lib` 的 wrapper，不要绕过 wrapper 直接调裸二进制。
- 如需手工启动 hostapd（调试 `start-wifi.sh` 失败时）：先用 `ip link set wlX up; wl -i wlX radioon` 准备接口，再 `/usr/sbin/hostapd -B -P /var/run/hostapd/wlX.pid /tmp/wifi-wlX-hostapd.conf`（配置缺失时可从 `etc/wifi/hostapd-5g-wpa2.conf` 复制并改 `interface=wlX`、`channel=`、`ssid=`、`wpa_passphrase=`）；用 `hostapd_cli -p /var/run/hostapd -i wlX status` 确认。**hostapd 是离线 2020/2.10-devel 二进制，仅验证过 WPA2-PSK（`-m 5g/2g`）路径**，不要指望 WPA3/6G。
- SSH：dropbear 二进制与 `S19dropbear` 均在；但 SSH 可达性取决于网络接口/LAN IP（xrdp m3lan1 或 br-lan 配置），E4 期间**以串口为主控制通道**，不要把 SSH 作为唯一入口，也不要在压测断流时依赖串口回滚以外的手段。

## 5. 超时与回滚

- **超时**：xrdp Stage 3 + PHY 等待按 `phy_wait_ms=30000` 预算，给 45–60 s 观察窗口；`start-wifi.sh` 的 AP-ENABLED 等待有其内置循环（约数十秒），超时查 `/tmp/wifi-$IFACE-hostapd.log`。串口命令若长时间无提示符，不要连打多条；等待/按 Ctrl-C 回到 shell。
- **回滚**：xrdp HW 初始化（stage3/ARL/PHY/LINKCFG/feed）**只有冷重启才能可靠回滚**（`rmmod` 不释放 SHM/不撤销 HW 状态）；dhd 卸载/重装不等于 WiFi 固件完全复位；出现卡死、持续 Oops 或串口无响应时，走既有 CFE 冷启/HA 断电流程（由持板方操作，本次构建不触碰 HA）。失败时保留串口日志，先回退到上一稳定镜像 TAG（p171 不带 WiFi 用户态与 dhd；p160/p154 是 E1 基线）定位。
- **诊断策略**：E4 第一轮建议 `diag=0` 减少串口输出（p154 曾因大量 diag 日志触发 ttyS0 输入溢出、且超大单行命令会被截断）；需要 diag 时 `diag_dump` 通过 sysfs 按需短时开启，避免长时间高密度日志。

## 6. 风险与未验证项

1. **GBPM/内存压力**：dhd 约 3072 buffers 与 xrdp feed（最小 2048，最大可用 16384 压测）共享 32768 GBPM；E4 同时开 WiFi+netdev+ARL 时，GBPM 耗尽会触发 feed 回退（8192/4096/2048/1024）或分配失败，甚至 xrdp 加载失败。先用 gbpmdiag 记录 `avail` 基线，再逐步升 feed；dhd 加载失败/只出 1–2 个 wl 接口也先查 GBPM。
2. **IRQ/共享中断**：E1 实测 wl0/1/2 走 MSI 95/96/97，xrdp 走 IRQ 36/39/40/52/53/54，未见冲突；但 E4 并发压测下（尤其 `rx_mode=1` 的共享 IRQ + NAPI + WiFi 中断风暴）需看 `/proc/interrupts` 与串口是否出现 irq 相关告警。未设置 CPU affinity，默认 all CPUs。
3. **ARL/PHY/LPORT 与 WiFi 共存**：p171 xrdp 会拿 LAN1 port1/q186 的 ARL/PHY/LINKCFG 并建 `m3lan1`；WiFi 的 wlX 走独立 PCIe/固件，不共享 ARL 表项，但同板并发时 PCIe/MSI 竞态、缓存/内存带宽、CPU 占用会互相影响——这是 E4 要测的核心，不代表离线校验能覆盖。不要同时 `insmod bcm_enet_probe`/rdpa（p180 无 rdpa_gpl_probe，且与 xrdp 冲突）。
4. **p154 的 login/PS2 风险**：p154/E1 上曾出现串口提示符错乱（`Please press Enter to activate this console`、PS2 `>` 状态、长命令被截断）与高密度 diag 下 ttyS0 输入溢出，需要按 Enter/短命令等待提示符再执行；E4 仍有同样内核/控制台环境，建议分段发命令、避免一次粘贴超长参数行。
5. **WiFi 生产用户态为离线二进制**：hostapd/wpa_supplicant/hostapd_cli 与 `/opt/wifi/native/lib` 是固定搭配，依赖 `libcrypto/libssl`（3.0.x）与 musl 动态链接；不要替换库，也不要期待未验证的 6GHz/WPA3 特性。`nvram-unit1.txt` 与 unit0 内容大小不同（7389 vs 7414）；如 wl1 校准异常，按 p65 的 `nvram-unit0 → nvram-unit1` 检查再冷启。
6. **p180 无 `rdpa_core_probe` / `rdpa_gpl_probe`**：只影响 rdpa/bcm_enet 路径；xrdp 已用 `bcm_lport_phys` 直连，E1 已验证。若 E4 期间试图加载 `bcm_enet_probe.ko`，会因依赖缺失失败，属预期。
7. **未在板上验证**：本镜像只做了构建器断言与独立 CPIO/ELF 解析校验（46 项全过），没有真实启动/加载/AP 关联测试；E4 测试前建议先上 E1 风格短 smoke（dhd → gbpmdiag → bcm_lport_phys → xrdp stage3 + netdev_mode=1 短 diag → start-wifi.sh），再进入高负载并发与 ARL 压测。

## 7. 校验证据

- `p180_build.py` 内建校验（构建前对 base、构建后对输出）：ELF prefix OK；kernel prefix OK；CPIO entries OK；post-initramfs bytes OK；retained WiFi/SSH/xrdp/dependency entries OK；无重名/shadow 条目 OK；内嵌 xrdp ko SHA OK；base 未被修改 OK。
- 独立校验器（不 import repack_m3，自行按 CPIO newc 解析；见 `logs/p180-verify.txt`，`OVERALL: PASS`，46 项）覆盖：ELF 大小/SHA、DTB SHA、p171 未变、ELF prefix 与 kernel prefix、post-initramfs 字节一致、`__initramfs_size`=28,650,496 且 = padded、capacity/slack、条目数 796/real 795 唯一、trailer 后 2,920,060 B 全 0、删除项不存在、新增 dhd/gbpmdiag 与源文件 SHA 一致且为 ELF、内嵌 xrdp sha `85d7eaca…ff255`（1,636,240 B）与 p171 副本逐字节一致、793 条保留记录逐条 raw 字节一致、WiFi/SSH/依赖关键条目 SHA 逐项列出并一致。
- 未修改任何既有 TAG 产物；未写 `/mnt/c/tftproot`；未上板/串口/HA/TFTP。
