# M8-WF2：W3 dhd ready 化 + W4 boot 自动拉起 WiFi（TAG p181 → p182）

> 状态：**Phase 1 离线（p181）+ Phase 2 板上验收（p182，2026-12-30）已完成**；
> p181 已由 **p182** 取代（保留为历史产物，不覆盖）。p182 在 p181 基础上整合 WF1/W2
> hostapd 模板（4 个 recommended）并修订 `wifi-autostart.sh`（wl0 VHT80 ch36、wl2 HT20 ch6、
> wl1 best-effort alt-ch149 HT20）。**p183 护栏补测**（p171 ELF + `lport_ports=0 diag=1`）
> 已通过（§8）。Phase 1 未上板；Phase 2 只做 CFE/TFTP 内存启动，零 eMMC，结束 HA off。
> 相关：`M8-e4-image.md`（p180 manifest）、`M8-coex-e4.md`（p180d E4 压测）、
> `M8-wan-wifi.md`（WiFi 用户态/启动时序）、`M8-WRAPUP.md`、`M8-coex-e1.md`。
> 命名说明：`M8-WRAPUP.md` §3 旧待办“p181 护栏补测”是直接跑 `k618p171.elf` 的计划名，
> 与本次 WF2 产物 TAG `p181`（`k618p181.elf`）不是同一镜像；板测按 ELF 路径区分。

## 1. 目标与产物

- **W3**：把 `dhd_prot_init()` 后固定的 `msleep(2000)` 改成轮询 ctrl ring 排空 + 每 20 ms
  重敲门铃，总超时 2 s；无 ready 判据/异常时保持 2000 ms 固定等待不退化。重编 `dhd.ko`，
  不改变模块名/参数接口/依赖。
- **W4**：在 p180 根文件系统中通过 `/etc/modules.d/50-dhd` 让 kmodloader 开机加载 dhd，
  并在 `S95done → /etc/rc.local` 后台执行 `/usr/sbin/wifi-autostart.sh`，依次拉起 wl0（5G
  ch36）/wl1（5G ch149）/wl2（2.4G ch6）三个 AP，口令 `bgwtest1234`。
- **镜像**：以 `k618p180.elf` 为 base 重打包为 `k618p181.elf`；DTB 用 p180d 的 loglevel=4
  版本（由 `logs/p180d.dts` 重建）另存为 `k618p181.dtb`。不覆盖任何旧 TAG。

产物（均在 `port/owrt-test/`，未写 tftproot）：

| 产物 | 大小 (B) | sha256 | md5 |
|---|---:|---|---|
| `k618p181.elf` | 43,425,800 | `b6f6146eea4554e70d84b6c76df44991742c3770e1a0f9741b53032020add4e8` | `63d6fb7c000d5f9e002136852dbe9d99` |
| `k618p181.dtb` | 7,661 | `910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5` | `3e9ecab17c3cfdecfec12f151f0342bc` |
| `p181_build.py` | 18,980 | `d5cf25f6c07d65d83c2f789d270ff3bcfe63f89c4cf92e48eeb1e5fdc9d8e339` | — |
| `p181_verify.py` | 13,544 | `c50cb4dfc1a680efeeaa59ebfbc265850d9016aef3b9ef0347ea280e750a8d77` | — |
| `logs/p181-repack.txt` | 3,410 | `7704a8afe1fe3440eecf47796053b4ddb1a041e1739e9924ff51ee4618964107` | — |
| `logs/p181-verify.txt` | 4,446 | `b7725994db016639843aa0ea07d1aaa825ffdb2e0352a01ddb197c4fa0e240a7` | — |
| `p181-build.txt` | — | 见文件末尾/下方记录 | — |
| `k618p182.elf`（Phase 2 整合） | 43,425,800 | `9e4b14eea02fd9730d3a7c9e4789a9bf9d1584b23f6b843b720b058c808abccc` | `e73fbd3a9c80b75f7aa3405867184200` |
| `k618p182.dtb`（=p180d/p181 dtb） | 7,661 | `910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5` | `3e9ecab17c3cfdecfec12f151f0342bc` |
| `p182_build.py` / `p182_verify.py` | — | `37a440f3…fea039` / `14ee5639…5a45d4` | — |
| `p182-build.txt`、`logs/p182-*` | — | 见 `p182-build.txt` | — |

`k618p181.dtb` 与 `/mnt/c/tftproot/k618p180d.dtb` 同一内容（sha 相同）：p180d 相比 p180
仅把 bootargs 的 `loglevel=4` 换上、去掉 `ignore_loglevel`；p181 直接复用该内容，避免
串口被 dhd/xrdp pr_info 打满导致吞吐掉到 ~3 Mbps 的已知问题。

## 2. W3：dhd ready 化（机制、改动与构建）

### 2.1 基线问题

- `port/wifi/hnd17-src/dhd_sys/dhd_linux.c` 在 `dhd_prot_init()` 之后、
  `dhd_sync_with_dongle()` 之前固定 `msleep(2000)`。注释说明固件异步启用 HWA/iDMA、
  注册 software doorbell，首次 ctrl-submit doorbell 可能丢失，导致后续 ioctl 超时。
- p180 内嵌 `dhd.ko` 为 6,357,776 B，sha256 `d77e25da…f7e8`（与
  `immortalwrt/files/lib/modules/6.18.69/dhd.ko`、p154 内嵌一致），由 `port/wifi/probe.sh`
  STAGE=BC 构建，依赖 `bcm_support_probe`。
- 注意 `port/wifi/dhd.ko` 在本轮构建前是 6,326,688 B 旧版，**不是** p180 用的基线；本轮
  覆盖前已把 p180/immortalwrt 版备份到 `/tmp/wf2-backup/`（临时，不入库）。

### 2.2 改动

文件：`port/wifi/hnd17-src/dhd_sys/dhd_proto.h`、`port/wifi/hnd17-src/dhd_sys/dhd_msgbuf.c`、
`port/wifi/hnd17-src/dhd_sys/dhd_linux.c`（仅工作树改动，未改模块参数/导出接口）。

- 新增 `bool dhd_prot_wait_ready(dhd_pub_t *dhd, uint *elapsed_ms)`（实现位于
  `dhd_msgbuf.c`，原型在 `dhd_proto.h`），在 `dhd_linux.c` 的 `msleep(2000)` 位置调用：
  ```c
  dhd_os_sdunlock(dhd);
  dhd_prot_wait_ready(dhd, &waited_ms);
  DHD_LOCK(dhd);
  ```
- 判据：`prot->h2dring_ctrl_subn` 的 H2D ring 读指针追平写指针（`rd == ring->wr`）。
  - `dma_d2h_ring_upd_support` 置位时用 `dhd_prot_dma_indx_get(dhd, H2D_DMA_INDX_RD_UPD,
    ring->id)` 读 DMA index；否则 `dhd_bus_cmn_readshared(dhd->bus, &rd, RING_RD_UPD,
    ring->id)` 读共享内存。两条路径与现有 `dhd_prot_ring_write_complete` 的读/写口径一致。
  - 就绪后 `ring->rd = rd;`（同步协议层读指针），返回 `TRUE`。
- 轮询/重试：`DHD17_READY_POLL_MS=10`，`DHD17_READY_KICK_MS=20`，
  `DHD17_READY_TIMEOUT_MS=2000`。每 20 ms 若未就绪就重敲 ctrl doorbell：
  `IDMA_ACTIVE(dhd) && prot->mb_2_ring_fn` 时用
  `mb_2_ring_fn(bus, (DMA_TYPE_IDMA<<DMA_TYPE_SHIFT)|ring->idma_index, TRUE)`；
  否则 `mb_ring_fn(bus, ring->wr)`（与协议层 posting 的门铃格式一致）。
- 回退/日志：
  - `dhd/dhd->prot` 或 `dhd->bus` 为空、ring 未 init、`wr==0`、`mb_ring_fn` 为空时，
    回退 `msleep(2000)` 并 `DHD_ERROR("%s: no ctrl ring state ... fixed 2000ms wait")`；
  - 2 s 超时后 `DHD_ERROR("%s: timeout after %u ms (rd=%u wr=%u), continuing")` 并继续启动，
    不新增失败返回路径（行为不劣于基线）；
  - 成功打印 `DHD_ERROR("%s: ctrl ring drained after %u ms (rd=%u wr=%u)")`，Phase 2 用
    dmesg 中该行读取实际耗时。
- 为什么不是“查固件 ready 位”：dhd17 启动期没有统一、无副作用的 dongle ready 寄存器/内联
  状态可读（firmware IPC/HWA 状态在 bus 层与 dongle 共享内存，直接轮询 risk 未映射/副作用）；
  ctrl-submit ring 被 dongle 消费（rd 追平 wr）正是“doorbell 已被收到、doorbell 注册已生效”
  的轻量可观测证据，且无副作用、可直接重敲门铃。若 ring 没有数据（`wr==0`）则明确回退原等待。
- **未改变**：模块名 `dhd`、参数（共 33 个，`iface_name`/`dhd_mac_base` 等与基线完全一致）、
  依赖（`bcm_support_probe`）、vermagic（`6.18.69 SMP mod_unload aarch64`）。
  `insmod dhd.ko iface_name=wl dhd_mac_base=20:78:52:c9:7d:37` 仍可用。

### 2.3 构建记录

- 命令（在 `port/wifi/`）：`./probe.sh -s BC -n w3-ready-round3`
  （仅重编 1 个对象，日志 `port/wifi/logs/w3-ready-round3-round1.log`，rc=0）。
- 产物：`port/wifi/dhd.ko` size **6,362,216 B**，sha256
  `43536b941858f5a63139707efa6e7f4fcbe7f3d9fc4a48bf93b1a99dd022c986`，md5
  `dcc47b2530e32baee9add2d91165dbf2`。
- 相对基线 +4,440 B（新增轮询/日志字符串与代码）。modinfo 检查见
  `logs/p181-verify.txt`：vermagic/depends/参数集合与基线相同；二进制中可见
  `dhd_prot_wait_ready`、`ctrl ring drained after %u ms`、`timeout after %u ms ...`，
  基线中无这些字符串。
- 可复现性：源码工作树（`port/wifi/hnd17-src/`）+ `probe.sh -s BC -n w3-ready-round3`；
  `p181_build.py` 会校验 `port/wifi/dhd.ko` sha256/大小，不一致则拒绝打包。

## 3. W4：boot 自动拉起 WiFi

### 3.1 加载链与脚本

1. `/etc/modules.d/40-bcm6858-drivers`（base 原样保留）先加载 `bcm_support_probe`、
   `bdmf_probe`。
2. **新增** `/etc/modules.d/50-dhd`（49 B，mode 0644）唯一一行：
   `dhd iface_name=wl dhd_mac_base=20:78:52:c9:7d:37`
   - `ubox` 的 `kmodloader` 在 boot S10 读取 `/etc/modules.d/*`（按文件名排序）；对每行按
     第一个空格切成模块名+opts，`dhd` 解析到 `/lib/modules/6.18.69/dhd.ko`，选项并入
     模块 opts，最终 `load_modprobe(true)` 顺序加载。40 先于 50，依赖满足。
   - 不依赖 modprobe.d 别名；模块名与文件名一致（`dhd.ko`）。
3. `/etc/rc.local`（替换，内容逻辑等价 + 后台启动）：
   ```sh
   if [ -x /usr/sbin/wifi-autostart.sh ]; then
       /usr/sbin/wifi-autostart.sh </dev/null >/dev/null 2>&1 &
   fi
   ```
   `S95done` 的 `boot()` 会 `sh /etc/rc.local`；放在后台避免阻塞 `set_state done` 和后续
   登录/SSH。`S19dropbear` 在 S95 之前已启动。
4. **新增** `/usr/sbin/wifi-autostart.sh`（1,327 B，mode 0755）：
   - 日志 `/tmp/wifi-autostart.log`，每行带 `/proc/uptime` 秒数（Phase 2 直接算 boot→AP 时间）。
   - 等待 `/sys/class/net/wl0` 最多 10 s（dhd 驱动 probe 失败时明确记 ERROR 并退出；dhd 的
     iface 在 insmod 内同步建立，正常不需要等待）。
   - 顺序调用（保留 `start-wifi.sh` 原脚本和 hostapd wrapper 的 `LD_LIBRARY_PATH` 逻辑）：
     - `start-wifi.sh -i wl0 -m 5g -p bgwtest1234 -C 36 -w 12 -b br-lan start`
     - `start-wifi.sh -i wl1 -m 5g -p bgwtest1234 -C 149 -w 8 -b br-lan start`
     - `start-wifi.sh -i wl2 -m 2g -p bgwtest1234 -C 6 -w 8 -b br-lan start`
   - 5g+口令→`hostapd-5g-wpa2.conf`、2g+口令→`hostapd-wpa2.conf`（模板内建信道分别被 `-C`
     覆盖）；`br-lan` 不存在时 `start-wifi.sh` 只 WARN 跳过 addif，AP 仍可起（数据面桥接需
     操作者建桥）。
   - 每个 AP 的 `start-wifi.sh` rc 与 hostapd PID 写日志；AP-ENABLED 可从
     `/tmp/hostapd-wl0.log`（或 `start-wifi.sh status/sta`）和 `/tmp/wifi-autostart.log` 确认。
5. 未改动：`usr/sbin/start-wifi.sh`、`usr/sbin/hostapd`/`hostapd_cli` wrapper、`/opt/wifi/native`
   （全部 8 个文件/目录条目，含 hostapd/wpa_supplicant/hostapd_cli 及 lib）、
   `usr/lib/libcrypto.so.3`、`usr/lib/libssl.so.3`、`etc/wifi/hostapd-{wpa2,5g-wpa2,5g,2g}.conf`、
   `etc/wlan/dhd/43684b0/{rtecdc.bin,nvram*.txt}`、`usr/sbin/dropbear` 及其 init/config。

### 3.2 预期启动时序（Phase 2 实测见 §7.1；p182 autostart 已按 §7 修订）

假设无失败路径：
`S10 kmodloader`（40 两 ko → 50 dhd，dhd 内 W3 轮询命中，预计约 0.1–0.5 s，较基线固定
2.000 s 节省约 1.5–1.9 s）→ `S19dropbear` → `S95done/rc.local`（后台脚本立即启动 wl0，
hostapd 生产态通常在 1 s 内 AP-ENABLED）。AP-ENABLED 时刻以 `/tmp/wifi-autostart.log`
的 uptime 与 dmesg 的 `ctrl ring drained after X ms` 为准；若轮询超时则底部仍等约 2 s，
等价基线（并有 2 条 timeout 日志）。三路 AP 顺序启动，wl1/wl2 的 `-w 8` 失败也不会阻塞
wl0 验收；最终启动完成时间写 `/tmp/wifi-autostart.log` 的 `done` 行。

## 4. p181 镜像 manifest 与校验

- **base**：`port/owrt-test/k618p180.elf`，构建前/后均核对 sha256
  `fa0f2bc372009bbe1938669a596be6e48687568e001ef0f47101a81c9102b30b`、大小 43,425,800 B
  （构建后 base unchanged True）。
- **删除**：无。
- **替换 2 项**（按原位置、原顺序重建 raw newc record，更新 ino/mtime；其余字段沿用）：
  | 条目 | 旧大小/内容 | 新大小 | 新 ino/mode | 新 sha256 |
  |---|---|---:|---|---|
  | `etc/rc.local` | 132 B | 382 | 1519 / 0664 | `544673ff8d8ee78ad1b84059439ed04bf9dc427199024654ed7d14c86575c305` |
  | `lib/modules/6.18.69/dhd.ko` | 6,357,776 B `d77e25da…f7e8` | 6,362,216 | 1520 / 0664 | `43536b941858f5a63139707efa6e7f4fcbe7f3d9fc4a48bf93b1a99dd022c986` |
- **新增 2 项**（追加在 TRAILER 前）：
  | 条目 | 大小 | ino/mode | sha256 |
  |---|---:|---|---|
  | `etc/modules.d/50-dhd` | 49 | 1521 / 0644 | `a1bc1941d44f8b76732270fe46a0a19175d6327caf6a0317e0589ae83a0e527a` |
  | `usr/sbin/wifi-autostart.sh` | 1,327 | 1522 / 0755 | `758f5cd3a59e384d73d768506107cb04510b653bf5dbed0c8f46886a6d5a324b` |
- **保留**：其余 793 条 base 记录逐字节不变；关键保留项（independent verify 逐条核对）：
  - `xrdp_m3_probe.ko` 1,636,240 B sha `85d7eaca…ff255`（== p171-build 记录）
  - `gbpmdiag.ko` 44,640 B sha `590f1104…dd3dc`；`bcm_support_probe.ko` 146,504 B；
    `bdmf_probe.ko` 340,160 B；`bcm_lport_phys.ko` 1,703,504 B
  - `usr/sbin/dropbear` 238,787 B + `etc/init.d/dropbear`/`etc/rc.d/S19dropbear`/`etc/config/dropbear`
  - `libcrypto.so.3` 4,969,440 B、`libssl.so.3` 1,095,460 B
  - `/opt/wifi/native` 全部条目（`bin/hostapd` 514,281、`wpa_supplicant` 473,337、
    `hostapd_cli` 45,155、其余 native 文件逐条 raw 相同）
  - `start-wifi.sh` 14,541 B、`etc/wifi/hostapd-{2g,5g,5g-wpa2,wpa2}.conf`、
    `etc/wlan/dhd/43684b0/rtecdc.bin` 1,957,473 B + nvram、`40-bcm6858-drivers`
- **归档/ELF 布局**（改用 `p181_build.py` 重建 cpio 区域，其余字节原样）：
  - entries：796（real 795）→ **798（real 797）**；raw 28,650,376 → **28,656,720**；
    padded 28,650,496 → **28,657,152**；capacity 31,570,436，**slack 2,913,284 B**
    （24,787 B 用于新增/替换后的增长，余量充足）。
  - `__initramfs_size`（payload 偏移 42,147,168）：`28,650,496 → 28,657,152`（LE uint64）；
    raw 末尾到 512 对齐的 padding 与 padding 后到 SIZE_OFF 的 gap 全部清零。
  - ELF prefix 0x1000、kernel payload 0..10,576,732、post-initramfs 字节
    （SIZE_OFF+8 到 EOF）与 p180 完全一致；ELF 总大小仍 43,425,800 B。
- **构建/校验**：
  - 构建：`python3 port/owrt-test/p181_build.py`（只读 import `repack_m3` helpers，写
    `k618p181.elf/.dtb`；拒绝覆盖已存在输出；原子写；构建/写后回读校验通过；base sha 核对；
    dtb 由 `logs/p180d.dts` 用 dtc 生成并校验固定 sha）→ `logs/p181-repack.txt`。
  - 独立校验：`python3 port/owrt-test/p181_verify.py`（**不 import repack_m3**，独立 newc
    解析器）→ `logs/p181-verify.txt`：**67/67 PASS，OVERALL PASS**。覆盖 ELF/dtb sha、
    p180 未变、prefix/post-initramfs、size/capacity/slack、entries/唯一名/ino、零 padding/gap、
    793 条保留记录逐字节相同、新增/替换条目内容与 mode/ino、rc.local/autostart 语法与关键
    参数、WiFi/SSH/xrdp/dep 关键 hash、dhd modinfo（vermagic/depends/33 参数与基线一致）
    与 W3 新字符串。
  - `/mnt/c/tftproot` 全程未写；Phase 2 前再由 lead/执行代理复制 p181 产物到 tftproot。

## 5. Phase 2 板上验证计划（Phase 1 时撰写；实际执行/结果见 §7）

> 本节保留为 Phase 1 制定的验收计划。实际冷启使用 **p182**（`k618p182.elf` +
> `k618p182.dtb`）；p181 未上板，已被 p182 取代。结果见 §7，护栏补测见 §8。

前置：WF1 释放板子/串口；确认 HA 插座位可断（初始 off 状态核对）、零 eMMC 写入、只经
CFE/TFTP 内存启动。**Phase 1 未写 tftproot**，Phase 2 开始前把
`k618p181.{elf,dtb}` 写入 `/mnt/c/tftproot/`（仅这两个新文件，不覆盖旧 TAG）。

1. 冷启：`TAG=p181 DTB=k618p181.dtb ELF=k618p181.elf`（沿用 `p125_boot.py` 的调用方式，
   实际参数名以脚本为准），串口抓全量启动日志；不传 `ignore_loglevel`（已含 `loglevel=4`）。
2. 40 s 验收门：冷启后 40 s 内确认
   - `lsmod | grep dhd` 且 `cat /sys/module/dhd/parameters/iface_name` = `wl`（或 modinfo opts）；
   - `ip link` 显示 `wl0`、`wl1`、`wl2`；
   - `hostapd` 进程在跑（`/var/run/hostapd/wl0.pid`），`/tmp/hostapd-wl0.log` 出现
     `AP-ENABLED` 或 `Setup of interface done`；`/tmp/wifi-autostart.log` 有对应 uptime。
3. 时序对比：记录 dmesg 中 `dhd_prot_wait_ready: ctrl ring drained after X ms`、接口出现
   时刻和 `/tmp/wifi-autostart.log` 的 AP ready uptime；与 p180d 手工 `insmod dhd` +
   `start-wifi.sh` 的 boot→wl0 ready 时间对比（预期节省 ≥1.5 s；若实际未省或 timeout，
   收集 `rd/wr` 与 dongle 日志定位）。同时确认 p181 无 `timeout after`（或记录超时后仍
   成功的行为）。
4. 功能回归：
   - `wlanconfig`/`iw`（板上有哪个用哪个）或 hostapd log 确认 wl0 ch36、wl1 ch149、wl2
     ch6（至少 wl0 ch36）AP-ENABLED；
   - 手机连 `bgwtest1234`，确认 BSSID `20:78:52:c9:7d:39`（防漫游），跑 60 s 小吞吐回归
     （`bgw320-phone-adb` 技能；参考 WF1 p180d 基线 dl1 252.7/dl4 254.7/ul1 160.0/ul4
     212.8 Mbps），确认无 dhd / hostapd oops、无 soft lockup；
   - `dmesg | grep -E 'Oops|BUG:|WARNING|soft lockup'` 为空/0 条。
5. 共存（如需 E4）：按 p180d 参数手工 `insmod xrdp_m3_probe.ko max_pkts=0 dump_limit=0
   rx_budget=256 ring34=1 ...`（见 `M8-nd1-design.md` §9 / `M8-coex-e4.md` / `M8-stageB-netdev-results.md`），
   注意 W4 只自动拉起 WiFi，不自动加载 xrdp；GBPM/IRQ 风险见 §6。
6. 收尾：所有测试结束 HA off（核对 W≈0/closed/ping FAIL）；零 eMMC 写入；若需回滚，卸
   `/etc/rc.local` 的 hook 与 `50-dhd` 或直接回用 p180d 手工流程（p180 ELF 未改）。

预期上板命令（Phase 2 等待 lead 确认端口/参数/脚本名）：
`cd /home/enthlinn/BGW320 && TAG=p181 DTB=k618p181.dtb ELF=k618p181.elf python3 port/owrt-test/p125_boot.py`
（具体 runner 以当前板测代理的 p125_boot.py 用法为准）。

## 6. 风险与注意

- **W3 假设风险**：ctrl ring 被固件消费仅证明 ctrl doorbell/ring 路径通了，未必等价于固件
  HWA/iDMA 全初始化完成（原 2 s 注释还提到异步启 HWA/iDMA/software doorbell）。若板测出现
  “ring 排空很快但首个 ioctl 仍超时”，需把判据加强为多 ring/固件状态或保留最小额外等待；
  当前先按“无退化 + 可计时”验证，超时路径严格回退 2 s 并记录。helper 每 20 ms 重敲门铃
  在 dongle 已经处理但共享内存 rd 更新延迟时可能多发几次 doorbell，需看 dmesg 有无异常
  响应/固件告警。
- **W4 与 init 顺序**：kmodloader S10 与 S95 rc.local 之间无显式等待；`wifi-autostart.sh`
  对 wl0 最多等 10 s。若 dhd 加载失败（缺固件/nvram、参数错、依赖未加载），脚本会记 ERROR
  并退出；此时先看 `/tmp/wifi-autostart.log` 与 dmesg。rc.local 在 boot 完成/SSH 前同步
  执行，脚本已放后台避免阻塞（但仍建议 Phase 2 确认 SSH 在 rc.local 期间可登录）。
- **WiFi+netdev/ARL 同载**：dhd 占 GBPM 3072（E1 实测 total 32768，xrdp feed 2048/4096/16384
  均可共存）；三路 hostapd（仅用户态+驱动接口）与 xrdp 的 GBPM/IRQ 36/95/96/97 需在 E4 测试
  中复核。hostapd 是离线生产二进制（动态依赖 `libcrypto.so.3`/`libssl.so.3` 与
  `/opt/wifi/native/lib`），wrapper 已固定 `LD_LIBRARY_PATH`，不要替换/剥离这些库。
- **多 AP 信道/监管域**：wl1 5G ch149、wl2 2.4G ch6 依赖固件/监管域允许；若某一路失败，脚本
  日志会记录 rc，验收至少要求 wl0 ch36 AP-ENABLED；三路 AP 同时起可能增加 dhd 初始化时间，
  以实测为准。
- **桥接**：W4 不自动创建 `br-lan`；不建桥时 AP 可广播/关联，但无 LAN 数据面。E4 测试前由
  操作者建桥并 `addif`（或让脚本 `-b br-lan` 在桥已存在时自动加入；若桥在启动后才建，需手
  工 `brctl addif br-lan wl0` 或重跑 `start-wifi.sh ... -b br-lan`）。
- **p154 曾遇 login/PS2 风险与 p178 首启偶发卡死**：p181 沿用 p180 根文件系统（与 p180d 相同
  的 SSH/init 配置），仅改 rc.local/modules.d/autostart/脚本；如遇 login 异常或首启卡死，
  按 `M8-b1-results.md` 的 p178 经验重试冷启并记录，不误判为 W3/W4 回归。
- **DTB**：必须用 `k618p181.dtb`（loglevel=4）；误用 p180 原 dtb（`ignore_loglevel`）会让
  xrdp 每帧 pr_info 打满串口、吞吐掉到 ~3 Mbps（E4 已实证）。p180d.dtb 与 p181.dtb 字节相同。
- **未做/边界**：p182 已整合 WF1/W2 的 4 个 recommended 模板与 wl1 alt-ch149 配置；
  2G/5G **open** 两模板仍未板测（字段沿用 wpa2 模板，后续随 AP 启动验证）；wl1 ch149
  为 best-effort（phone 扫描不到 5745，见 §7.4）；未做 AP 自动重连/多客户端/信道切换、
  未自动加载 xrdp、未改 `/etc/modules.d/40-bcm6858-drivers`。

## 7. Phase 2 板级验收结果（TAG p182，2026-12-30）

### 7.1 构建与 W2 模板整合

- **W2 canonical 模板**（`immortalwrt/files/etc/wifi/` 与
  `port/owrt-test/wifi-userland/root/etc/wifi/` 两处一致，`MD5SUMS` 更新）：
  `hostapd-5g-wpa2.conf`（wl0：`HT40+`、`VHT80` center 42、`ieee80211n/ac=1`、wmm，
  sha `6e7b1714…c4a32d`）、`hostapd-wpa2.conf`（wl2：`ieee80211n=1`、wmm，HT20，sha
  `b715c2b8…6b585`）、`hostapd-5g.conf`（open，sha `add08dc2…f42ff0`）、
  `hostapd-2g.conf`（open，sha `8dae3095…0977fd2`）。**未加 `ieee80211ax=1`**（现 dhd
  不支持）。`wifi-userland/verify.sh`：**PASS=243 FAIL=0 WARN=0**
  （`logs/p182-verify-w2.log`）。
- **p182_build.py** 基于 `k618p181.elf`（sha `b6f6146e…`）仅替换/追加以下条目，base 未变：
  - 替换：4 个 hostapd 模板、`usr/sbin/wifi-autostart.sh`（1,327→1,871 B，sha
    `10a1197d…d7fa`）。
  - 新增：`etc/wifi/hostapd-5g-ch149-ht20.conf`（513 B，sha `fa4521d6…fb733d`），供 wl1
    best-effort 使用；不改 `nvram-unit1.txt`。
  - 保留 p181 全部关键项：W3 `dhd.ko` 6,362,216 B sha `43536b94…c986`、`50-dhd`、`rc.local`、
    `xrdp_m3_probe.ko` 1,636,240 B sha `85d7eaca…ff255`（==p171-build 记录）、`gbpmdiag.ko`
    sha `590f1104…dd3dc`、`bcm_support_probe.ko`/`bdmf_probe.ko`/`bcm_lport_phys.ko`、
    dropbear、libcrypto/libssl、`/opt/wifi/native/*`、`start-wifi.sh`、firmware+nvram。
  - 归档：entries 798→**799**（real 797→798），raw 28,656,720→**28,658,552**，
    padded 28,657,152→**28,658,688**，capacity 31,570,436，**slack 2,911,748 B**；
    `__initramfs_size` 同步；ELF prefix/kernel/post-initramfs 与 p181 一致；总大小 43,425,800 B。
  - 独立校验 `p182_verify.py`：**85/85 PASS，OVERALL PASS**（`logs/p182-verify.txt`）。
- **wifi-autostart.sh 修订**：
  - wl0：`start-wifi.sh -i wl0 -m 5g -p bgwtest1234 -C 36 -w 12 -b br-lan start`（新
    `hostapd-5g-wpa2.conf`）；
  - wl2：先于 wl1 启动，`-i wl2 -m 2g -p bgwtest1234 -C 6 -w 8 -b br-lan start`（新
    `hostapd-wpa2.conf`，HT20）；
  - wl1：best-effort 放最后，`-c /etc/wifi/hostapd-5g-ch149-ht20.conf -C 149 -w 8 ...`，失败
    只记 rc 不阻塞；不改 `nvram-unit1.txt`；
  - **只 start、不 stop**：脚本不调用 `start-wifi ... stop`，规避 WF1 复现的 wl2 入桥后
    `br_get_link_af_size_filtered` panic（`logs/p180d-wf1-panic-2084.txt`）。
  - `br-lan` 不存在时 `-b br-lan` 只 WARN（`skip addif`），AP 仍起；xrdp 不自动加载。

### 7.2 冷启自动拉起与时间（p182，`logs/p182-serial-boot.log`、`p182-board-state.txt`）

- 冷启 `TAG=p182`（`k618p182.elf` + `k618p182.dtb`，loglevel=4）：串口 0 oops/panic/BUG；
  `lsmod` 见 `dhd`（839,680 B），`ip link` 见 `wl0`/`wl1`/`wl2`。
- **W3 实测**：dmesg 三次 `dhd_prot_wait_ready: ctrl ring drained after 20 ms`（wl0，
  16.657 s）与两次 `30 ms`（17.187/17.707 s）→ 相对基线固定 `msleep(2000)` **每次节省
  ≈1.97 s**；无 `timeout after`、无 no-ctrl-ring 回退。
- **W4 实测**（`/tmp/wifi-autostart.log` 行首为 `/proc/uptime` 秒）：
  | 事件 | uptime (s) | 证据 |
  |---|---:|---|
  | `wl0 present` / start wl0 | 23.81 | autostart log |
  | wl0 hostapd ready（`/tmp/wifi-wl0-hostapd.log` 有 `AP-ENABLED`；`state=ENABLED`，freq 5180，ch36，VHT80 center 42） | **30.91** | `start-wifi wl0 rc=0`、pid 1849 |
  | wl2 hostapd ready（`AP-ENABLED`，2.4G ch6 HT20） | **37.99** | pid 1887，rc=0 |
  | wl1 hostapd ready（`AP-ENABLED`，ch149，best-effort） | **45.08** | pid 1926，rc=0；autostart `done` |
  | 三 AP 全部 ready | 45.08 | 晚于 40 s，但 wl0/wl2 均在 40 s 内；单独 wl0 在 31 s 内 |
- 对比 p180d 手工流程：p180d 需 boot 后人工 `insmod dhd`（固定 2 s）+ 手工 `start-wifi`；
  W3 单次 dhd 初始化已实证省 ~1.97 s（≥1.5 s 目标），W4 另外消除人工介入。p180d 同等
  自动口径的 boot→AP 秒表未重测（Phase 2 期间 LAN 口调整前仅跑吞吐，不留 boot 秒表）。
- start-wifi.sh 自身每个 AP 约 7 s（`prep_iface`/hostapd 启动等待），因此三路顺序启动
  合计约 21 s；如需三路都在 40 s 内可在后续并行启动 wl0/wl2（本轮未改，风险低）。
- autostart 期间 `br-lan` 尚未由 netifd 建好，日志出现 `WARN: bridge br-lan not found;
  skip addif` 属预期；随后 netifd 建立 `br-lan` 并把 `wl0`/`wl1`/`eth4` 加入（dmesg
  27.9 s 见 `br-lan: port 2(wl0) ... forwarding`），AP 关联/数据面正常。

### 7.3 xrdp 共存与手机吞吐回归

- 手工加载 `bcm_lport_phys.ko` + `xrdp_m3_probe.ko`（E4 参数：`stage=3 enable_writes=1
  lport_ports=0x2 rx_budget=256 dump_limit=0 max_pkts=0 diag=0 recycle_rings=1
  feed_entries=2048 ring34=1 clk_gate_off=1 ic_timeout_us=500 ic_max_pkt=32 tx_port=1
  tx_test=0 tx_auto_reply=0 src_mac=20:78:52:c9:7d:3c board_ip=192.168.1.77
  host_ip=192.168.1.100 link_cfg=1 phy_init=1 phy_poll=1 phy_wait_ms=30000
  netdev_mode=1 nd_lport_mask=0x2 rx_mode=0`）→ rc=0，`m3lan1` 注册 + carrier up，
  LINKCFG 1000/full；`gbpmdiag.ko` 可选加载/卸载正常；无 oops（`logs/p182-xrdp-setup.txt`）。
- 手工建 `br-lan`（`m3lan1` + `wl0`，192.168.1.77/24），并按 WF1 经验通过 uci 给 netifd
  配 `m3lan1`/`dhcp.lan`（start 120, limit 30）后 `network reload` + `dnsmasq reload`，
  手机（wl0，BSSID `20:78:52:c9:7d:39`，RSSI -27，Link 1200 Mbps，5180 MHz，11ax）拿到
  `192.168.1.145`，ping .77 0% loss。
- **60 s 4 并发 DL（整文件循环，`logs/p182-tput-dl4.txt`）**：6000.0 MiB 完成，wall 66.2 s；
  手机完成 **760.7 Mbps**，host_tx_delta 6,595,023,572 B = **797.4 Mbps**；BSSID .39 前后
  一致；wl0 rx 1,049,451→3,975,045 pkts；m3lan1 rx 60,000,000→6,804,042,160 B；0 oops；
  xrdp IRQ 36/52/54=0、53=24，wl0 MSI 77,699；hostapd wl0 `num_sta[0]=1`。处于 WF1 W1/W2
  894M/737M 档位；**注意**：本次测于 LAN4/192.168.1.100 路径，随后用户把板 LAN4 网线改接
  外壳 LAN1(5G) 口（Windows if12 USB 5G），新拓扑下 60 s host 回归按 lead 要求延后。
- wl2 关联：`cmd wifi connect-network bgwtest wpa2 bgwtest1234 -b
  20:78:52:c9:7d:41` → wl2 关联（RSSI -11，286 Mbps，2437 MHz）；`brctl addif br-lan wl2`
  后 `dhcp.leases` 出现手机 IP（.145）且 ping .77 0%。未调用 wl2 stop，无 panic。
- p182 收尾（`logs/p182-final-state.txt`）：停 curl、关手机 WiFi、HA off、零 eMMC。

### 7.4 wl1 取舍与遗留

- wl1 ch149：用独立 `hostapd-5g-ch149-ht20.conf` best-effort 启动，p182 上 hostapd 报
  `AP-ENABLED`（autostart 45.08 s rc=0）；但 WF1 已实测 phone 扫描不到 5745、且 ch149
  center 需 155（DFC 依赖），并且 `nvram-unit1.txt` 覆盖会破坏 ch149。因此 p182 不改
  nvram-unit1、不阻塞 wl0/wl2；wl1 待后续单独定位（是否需保留原始 unit1 标定或换信道）。
- **禁止**在自动化/板测收尾对已入桥的 wl2 调 `start-wifi ... stop`（WF1 `br_get_link_af_size_filtered`
  panic → system halted）；只 start，不 stop。测试后直接 HA off/冷启。
- 2G/5G **open** 两模板（`hostapd-2g.conf`/`hostapd-5g.conf`）字段沿用 wpa2 模板，p182
  未用 open 启动 AP，需后续验证；`ieee80211ax=1` 不可加。
- `p125_boot.py` 对 p171/p182 的 shell 提示检测不稳（`booted False` 但实际已到
  `Please press Enter to activate this console`），需串口发 Enter 激活后再跑命令；新 LAN1(5G)
  拓扑下 TFTP 需按 lead 后续指示改到 `192.168.1.104`。

## 8. p183 护栏补测（p171 ELF，2026-12-30）

> p183 是 TAG 名（不作为新镜像发布），对应 `k618p171.elf` 冷启；DTB 复用 p182 的
> `loglevel=4`（tftproot 名 `k618p183.dtb`，sha `910816d4…b7929c5`）。

1. **冷启 A（护栏）**：`insmod bcm_lport_phys.ko` rc=0；`insmod xrdp_m3_probe.ko stage=3
   enable_writes=1 lport_ports=0 rx_budget=16 dump_limit=32 max_pkts=64 diag=1
   recycle_rings=1 feed_entries=2048 ring34=1 clk_gate_off=1 ic_timeout_us=500
   ic_max_pkt=32 tx_port=1 tx_test=0 tx_auto_reply=0 link_cfg=0 phy_init=0 phy_poll=0` →
   **XRD_RC=0**；串口/dmesg 出现：
   `[  105.263458] xrdp_m3: DIAG phy_scan skipped: lport_ports=0 (no lport initialized;
   avoiding uninitialized MDIO handle dereference)`；无 Oops/BUG/Call trace/panic
   （`logs/p183-guard.log`、`logs/p183-serial.log`、`logs/p183-boot-console.log`）。
   → p157a 的 `ag_drv_lport_mdio_control_get+0x1c/0x88` 崩溃路径已由 p171 护栏完全拦截。
2. **冷启 B（m3lan1）**：同一 `k618p171.elf`，加载 `bcm_lport_phys.ko` +
   `xrdp_m3_probe.ko` E4 netdev 参数（`lport_ports=0x2 ... link_cfg=1 phy_init=1
   phy_poll=1 phy_wait_ms=30000 netdev_mode=1 nd_lport_mask=0x2 rx_mode=0`）→
   `xrdp_m3: netdev: m3lan1 registered lport=1 carrier=off`、
   `netdev: ready mode=1 mask=0x2 ports=1 rx_mode=kthread-netif_rx(0) ... nd_name=m3lan`；
   随后 `netdev: carrier port=1 up=1 dev=m3lan1`；无 Oops
   （`logs/p183b-netdev.log`、`logs/p183b-serial.log`、`logs/p183b-check.log`）。
   注：该次 PHY `LINKCFG port=1 attempt 1/3 failed rc=-11 (PHY link=0)`（LAN4 网线已改接
   LAN1 5G），但 netdev 注册成功且 watcher 后续把 carrier 拉起。
3. 结束 HA off（`hap.py off` → entity off，W=0，板端 closed/ping FAIL）；零 eMMC 写入。
