# M8 WAN port0：OpenWrt overlay 与 p190/p190w/p191 镜像说明

> 状态：**tentative（未上板验证）**。驱动侧 P1a/P1b 由 board-b1 在 p189 上验证（p189a/p189b）；
> 本文件描述基于 p187 rootfs + p189 stripped ko 的 **p190（LAN 角色）** 与 **p190w（WAN 角色）**
> 两个镜像的 overlay、构建记录、firewall 事实、首启链路与测试方法。等 P1b 通过后才算确认。
> 只做了本机构建与只读校验，未触碰开发板、串口、HA、TFTP/CFE。
>
> **更新（2026-12-30）**：p190/p190w 已由 board-b1 上板通过（见 `M8-wan-port0-results.md` P2）；随后的生产收尾修复
> （无 DIAG 刷屏、carrier 一致性、port4 MDIO 降噪、`p125_boot.py`、诊断计数标签）已合入 **p191/p191w**，
> 详见本文件 **§8** 与 `port/owrt-test/logs/p191-build.txt`。§1–§7 保留为 p190/p190w 历史记录。

## 0. 结论摘要

1. **基座用 `k618p187.elf`**（保留 WiFi/overlay/userland：`50-dhd`、`dhd.ko`、`wifi-autostart.sh`、`rc.local`），
   替换其中两份条目：`lib/modules/6.18.69/xrdp_m3_probe.ko`（→ p189 stripped ko，sha `b748df56…`）与
   `etc/modules.d/60-xrdp-m3`（`lport_ports/nd_lport_mask` `0x12`→`0x13`，其余参数不变）。
2. **DTB 用 `k618p187.dtb`**（sha `910816d4…7929c5`，7661 B）。p187 dtb 与 p188/p189 dtb（`621fdcc9…cf15`，7665 B）
   仅 `/chosen/bootargs` 不同（`loglevel=4` vs `ignore_loglevel`）；p187 dtb 是 p187 rootfs 已上板配过的保守选择。
3. **firewall 无需 overlay**：p187 base 的 `/etc/config/firewall` 已含 `wan` zone（`network 'wan' 'wan6'`、
   `masq 1`、`mtu_fix 1`、input REJECT / output ACCEPT / forward DROP）、`forwarding lan→wan`、`Allow-Ping`
   （wan icmp echo-request）与 `Allow-DHCP-Renew`；无 `config flowtable`，所以 `flow_offloading*` 选项是惰性的。
4. **WAN 变体默认 static `192.168.77.1/24`**（`m3lan0`），便于 Windows `if14` 直接设静态 `192.168.77.2/24` 对测；
   DHCP 变体用法见 §5（Windows 不能直接当 DHCP server，故默认不做 DHCP client；真实上游有 DHCP 时按 §5.2 切）。
5. `02_network` 在**首次启动**生效：镜像里没有 `/etc/config/network`、没有 `/etc/board-base.json`，
   `/etc/board.json` 是指向 `/tmp/sysinfo/board.json` 的符号链接；preinit `82_config_generate` 触发
   `board_detect` 跑 `/etc/board.d/*`，随后 `config_generate` 由 board.json 生成网络配置（§4）。

## 1. 产物与文件

| 文件 | 说明 | sha256（前 8）/ 尺寸 |
|---|---|---|
| `port/owrt-test/k618p190.elf` | LAN 角色镜像（默认） | `9ebb1735…` / 43425800 B，md5 `0c6c793501474798b0104ee1990a566f` |
| `port/owrt-test/k618p190.dtb` | DTB（= p187 dtb） | `910816d4…` / 7661 B，md5 `3e9ecab17c3cfdecfec12f151f0342bc` |
| `port/owrt-test/k618p190w.elf` | WAN 角色镜像 | `ead2e6ee…` / 43425800 B，md5 `1b1bb450206e6a7e485a7e4e3432b12c` |
| `port/owrt-test/k618p190w.dtb` | DTB（= p187 dtb） | `910816d4…` / 7661 B，md5 `3e9ecab17c3cfdecfec12f151f0342bc` |
| `port/owrt-test/p190_build.py` | 构建脚本（`--dry-run` 可用；拒绝覆盖、拒绝任何输入 sha 漂移） | `33d28eef…` / 21665 B |
| `port/owrt-test/p190_overlay/etc/modules.d/60-xrdp-m3` | 两变体共用 | `68f9b310…` |
| `port/owrt-test/p190_overlay/etc/board.d/02_network` | LAN 角色（`m3lan0 m3lan1 m3lan4`） | `8f4acca5…` |
| `port/owrt-test/p190w_overlay/etc/board.d/02_network` | WAN 角色（lan `m3lan1 m3lan4` + wan `m3lan0` static） | `af3c9bfd…` |
| `port/owrt-test/p190-build.txt` | 构建/校验记录（sha、尺寸、slack、readback、防火墙检查、未决） | — |
| `/mnt/c/tftproot/k618p190.elf`、`k618p190w.elf`（及两份 `.dtb`） | 供 board-b1 TFTP 启动用（本阶段仅拷贝） | 同上 |

基座 sha 校验（脚本内硬编码并在结束时复核）：`k618p187.elf` sha `4e59a08c…ee64a`（801 entries / 800 real，
未变）；`k618p187.dtb` `910816d4…`；`k618p189.elf` `31c11b29…`、`k618p189.dtb` `621fdcc9…`、
`k618p188.*` 均未被改写。p187/p188/p189 的产物与 `p188_run.py`/`p189_run.py` 保持原样；
**未创建 `p190_run.py`**（按 lead 要求，等 board-b1 的 p189a/p189b 结果后再决定）。

## 2. overlay 逐项差异

两变体只改 3 个条目（1 份 ko + 2 个文本），其余 797 条（含所有 WiFi/userland 条目）**raw 字节完全保留**：

### 2.1 `etc/modules.d/60-xrdp-m3`（LAN/WAN 共用；187 B → 187 B，mode 0644）

```text
bcm_lport_phys
xrdp_m3_probe stage=3 enable_writes=1 lport_ports=0x13 nd_lport_mask=0x13 phy_init=1 phy_poll=60 phy_poll_interval_ms=100 phy_wait_ms=30000 link_cfg=1 netdev_mode=1 diag=0
```

与 p187 唯一差异：`lport_ports=0x12 → 0x13`、`nd_lport_mask=0x12 → 0x13`（加入 lport0/port0）。
p187 的 `stage/enable_writes/phy_init/phy_poll*/phy_wait_ms/link_cfg/netdev_mode/diag` 全部保持。

### 2.2 `etc/board.d/02_network`（LAN 角色，`p190_overlay/…/02_network:17`）

```sh
ucidef_set_interface "lan" device "m3lan0 m3lan1 m3lan4" protocol static ipaddr 192.168.1.77 netmask 255.255.255.0
```

即 WAN RJ45 口（lport0→`m3lan0`）与 LAN4（`m3lan1` 7d:3c）、LAN1-5G（`m3lan4` 7d:3e）一起进 `br-lan`；
注释同步写明角色与“modem/PON 未来当 WAN”。`99-xrdp-m3-br-mac` 不变：br-lan MAC 仍钉 `20:78:52:c9:7d:3c`
（`m3lan1` 在两个角色里都在 br-lan 中，脚本按 `network.@device[i].name=br-lan` 匹配，不依赖端口顺序）。

### 2.3 `etc/board.d/02_network`（WAN 角色，`p190w_overlay/…/02_network:19-20`）

```sh
ucidef_set_interface "lan" device "m3lan1 m3lan4" protocol static ipaddr 192.168.1.77 netmask 255.255.255.0
ucidef_set_interface "wan" device "m3lan0" protocol static ipaddr 192.168.77.1 netmask 255.255.255.0
```

`m3lan0` 不再入桥，成为独立的 `wan` 接口；`br-lan` 只剩 `m3lan1 m3lan4`（192.168.1.77/24 不变）。
文件头注释（第 4–14 行）给出运行时切 DHCP 的 uci 命令与 firewall 说明。

### 2.4 ko 替换

`lib/modules/6.18.69/xrdp_m3_probe.ko`：1663752 B → **1664560 B**，sha
`b748df56d519bfb83de611a16b70d9c572afccb53e699a4adbae750d00a3362b`（p189 stripped，版本串
`m3-2026-12-30-p189 loaded`；vermagic `6.18.69 SMP mod_unload aarch64`）。p187 其余模块
（`bcm_lport_phys.ko`、`dhd.ko` 等）原样保留。

### 2.5 未改的关键条目（raw 保留）

`etc/uci-defaults/99-xrdp-m3-br-mac`（675 B）、`etc/config/firewall`（4096 B）、`etc/config/dhcp`（1325 B）、
`etc/rc.local`（382 B，`wifi-autostart.sh` 后台启动）、`etc/modules.d/50-dhd`、`usr/sbin/wifi-autostart.sh`、
`lib/modules/6.18.69/dhd.ko`（6362216 B）、`lib/modules/6.18.69/bcm_lport_phys.ko`（1703504 B）、
`etc/board.d/99-default_network`、`bin/config_generate`、`bin/board_detect`、`lib/preinit/82_config_generate`。

## 3. firewall 检查结论（按 p187 base 实际内容，非假设）

从 `k618p187.elf` 提取 `etc/config/firewall`（4096 B）核对：

- `zone lan`（11–16 行）：network `'lan'`，input/output/forward 全 ACCEPT；
- `zone wan`（18–26 行）：network `'wan'` + `'wan6'`，**input REJECT / output ACCEPT / forward DROP**，
  `masq 1`、`mtu_fix 1`；
- `forwarding`（28–30 行）：`src lan → dest wan`；
- 规则：`Allow-Ping`（wan，icmp echo-request，ipv4，ACCEPT）、`Allow-DHCP-Renew`（wan，udp 68，ACCEPT）、
  `Allow-IGMP` 与若干 v6 规则；
- `defaults`（1–9 行）：`flow_offloading 1`、`flow_offloading_hw 1`，但全文**没有 `config flowtable`** 段 →
  这两个选项对 fw4 是惰性的（没有 flowtable offload 会绕过 `m3lan0` netdev 路径，测试结果可反映驱动栈真实行为）。

因此 p190w **不需要** firewall overlay：`generate_network` 生成的接口名就是 `wan`，恰好落进既有 `wan` zone。
`wan` zone input REJECT 意味着从 Windows 到板 `192.168.77.1` 只放行 ICMP echo（Allow-Ping）与 DHCP 续租（udp 68），
SSH/DNS/HTTP 等默认被拒——做 ping 测试恰好；若要 ssh 进板，请走 `br-lan`（`192.168.1.77`）或临时加规则。
`p190`（LAN 角色）中 `m3lan0` 属 `br-lan`/`lan` zone，不涉及 wan zone。
（`p190_build.py:396-404` 在构建时对以上 firewall 不变量做了硬校验，缺任一项或出现 flowtable 即拒绝。）

## 4. 首启链路核验：为什么改 `02_network` 会生效

镜像内：**无** `etc/config/network`、**无** `etc/board-base.json`；`etc/board.json` 是 24 B 符号链接
`→ /tmp/sysinfo/board.json`。启动流程（均已从 p187 ELF 内脚本读出）：

1. preinit：`lib/preinit/82_config_generate`（`do_config_generate`）→ 调 `/bin/board_detect`
   （`bin/board_detect`：`BASE_CFG=/etc/board-base.json`；`REAL_CFG` 为空时遍历执行 `/etc/board.d/*`，
   其中 `02_network` 通过 `ucidef_set_interface` 写 board JSON；随后把结果 `cp` 到 `/tmp/sysinfo/board.json`，
   并把 `/etc/board.json` 重新链接过去）。
2. `bin/config_generate`：`[ ! -s /etc/config/network ]` 时生成网络（读 `/etc/board.json`）；
   `lan` 带 `device` 列表 → 建 `device` `br-lan`（type bridge, ports `m3lan0 m3lan1 m3lan4` 或 `m3lan1 m3lan4`）；
   `wan` 单 device → `network.wan.device='m3lan0'`、`proto='static'`、`list ipaddr='192.168.77.1/24'`、`ip6assign 60`。
   （若 `proto=dhcp` 还会生成 `wan6` dhcpv6；测试静态模式下没有 wan6。）
3. `etc/init.d/boot`（S10）`uci_apply_defaults`：执行 `/etc/uci-defaults/*`，其中
   `99-xrdp-m3-br-mac` 给 `network.@device[br-lan].macaddr` 写 `20:78:52:c9:7d:3c`、`uci commit network` 后自删；
4. `etc/init.d/network`（S20）：netifd 起 `br-lan` / `wan`。`xrdp_m3_probe` 由 `60-xrdp-m3` 在 S10 的
   `kmodloader` 阶段加载，早于 S20，因此 `m3lan0/m3lan1/m3lan4` 在 netifd 启动时已存在。

注意：`02_network` 是**首次启动/无 `network` 配置时**生效；若测持久 overlay 里已有 `/etc/config/network`，
则新 `02_network` 会被跳过，需要删掉 `/etc/config/network`（保持工程性做法：仅测试镜像用 initramfs，不写 eMMC）
或直接用 uci 改。

## 5. 两个变体的用法与切换

### 5.1 选择镜像

| 角色 | ELF | 用途 |
|---|---|---|
| LAN（默认，p190） | `k618p190.elf` | 把 WAN RJ45 口当普通 LAN 口：`m3lan0+m3lan1+m3lan4` 同在 `br-lan`（192.168.1.77/24），板侧统一管理；适合先验证 `m3lan0` 入桥/收发与 br-lan MAC 稳定 |
| WAN（p190w） | `k618p190w.elf` | `m3lan0` 独立为 `wan`（默认 static 192.168.77.1/24），`br-lan`=`m3lan1 m3lan4`；适合验证 WAN 口独立接口、fw4 wan zone、后续真实上游 |

两个变体都附带 `.dtb`（相同 `k618p187.dtb`，sha `910816d4…`）。上板仍按既有的内存启动流程（CFE/TFTP），
**不写 eMMC**；这步由 board-b1 安排，本文件只给参数与判据。

### 5.2 WAN 变体从 static 切到 dhcp（真实上游）

Windows `if14` 不能直接做 DHCP server，所以默认用 static（板 192.168.77.1，Windows if14 设 192.168.77.2/24）；
若上游接普通路由器/支持 DHCP server，可在板上执行：

```sh
uci set network.wan.proto=dhcp
uci delete network.wan.ipaddr
uci delete network.wan.netmask
uci commit network
/etc/init.d/network restart
```

（`wan` zone 已有 `Allow-DHCP-Renew`/`masq`/`mtu_fix`；`wan6` 若系统有 IPv6 会按 dhcpv6 起，不影响 IPv4 测试。）
想恢复静态：

```sh
uci set network.wan.proto=static
uci set network.wan.ipaddr='192.168.77.1/24'
uci commit network
/etc/init.d/network restart
```

桥成员如需运行期临时改动（例如把 `m3lan0` 从桥里取出/放回）：

```sh
ip link set m3lan0 master br-lan        # 加入
ip link set m3lan0 nomaster             # 取出
```

这些 ip 命令只影响当前运行态，重启后由 `/etc/config/network` 决定；持久修改用 `uci` + `network restart`。

## 6. 测试矩阵（供 board-b1，等 p189a/p189b 之后）

前置：PC Windows 把 **if14「以太网 2」**（MAC `00-E0-4C-68-0D-D4`）设静态 IP，接在 WAN RJ45 口；
板侧 `m3lan0` 需 link up（EGPHY addr1 1Gbps）；板侧启动日志确认 `m3-2026-12-30-p189 loaded`、
`lport_ports=0x13 nd_lport_mask=0x13`、`m3lan0` 存在、`tx: ready port=0`。

### 6.1 p190（LAN 角色）

Windows if14：`192.168.1.100/24`（网关留空）。判据：

| 检查 | 命令/动作 | 通过标准 |
|---|---|---|
| netdev 存在 | 板：`ip -br link`、`bridge link` | `m3lan0` 在 `br-lan` 中；`br-lan` 有 `m3lan1 m3lan4` 同桥；`m3lan0` 为 UP |
| br-lan MAC 锁定 | 板：`ip link show br-lan` | MAC `20:78:52:c9:7d:3c`（99-xrdp 生效） |
| 二层到达 | Windows `ping 192.168.1.77` | 通；板 `ip neigh show dev br-lan` 可见 `192.168.1.100`/if14 的 `00:e0:4c:…`；板 RX 计数增长 |
| 板侧发帧 | 板 `ping -I m3lan0 192.168.1.100` 或 `ping 192.168.1.100` | 通，Windows 侧收/回 ICMP；`m3lan0` TX 计数增长 |
| 无回归 | 原 LAN4/LAN1-5G 口（`m3lan1`/`m3lan4`）插线 ping 192.168.1.77 | 仍通；`dmesg` 无 xrdp_m3/桥相关 WARN、`br-lan` MAC 不漂 |

### 6.2 p190w（WAN 角色）

Windows if14：`192.168.77.2/24`（网关 `192.168.77.1` 或留空均可；不要保留 APIPA 169.254.*）。

| 检查 | 命令/动作 | 通过标准 |
|---|---|---|
| 接口角色 | 板：`uci show network` / `ip -br addr` / `bridge link` | `wan` device=`m3lan0`，`m3lan0` 静态 `192.168.77.1/24`；`br-lan` 仅 `m3lan1 m3lan4`（不 .77）；`m3lan0` 不在桥里 |
| L3 入向（新路径） | Windows `ping 192.168.77.1` | 通（wan zone Allow-Ping 放行 ICMP echo；若不通先查 `logread` 里 fw4/ICMP 与 m3lan0 RX） |
| L3 出向 | 板 `ping -I m3lan0 192.168.77.2` | 通；ARP `ip neigh show dev m3lan0` 解析到 if14 MAC |
| 隔离 | Windows 访问 `192.168.1.77`（br-lan） | 默认不通（wan zone input REJECT、forward DROP；除非从 LAN 侧入口回包） |
| 回归 | LAN4/LAN1-5G 口接 PC ping `192.168.1.77` | 通；br-lan MAC 仍 `7d:3c` |
| 可选 NAT | 板 `nft list ruleset \| grep -c masq`；`fw4 print` | wan masq 生效（为接真上游做准备，不影响直连测试） |

若 Windows 迟迟不通，抓包侧（board-b1 既有测试脚本/filters）确认 Windows 是否真的发出 ARP/ICMP，
以及板 `dmesg` 里 `m3lan0` RX/TX 计数与 `xrdp_m3: netdev:`/`tx: ready port=0` 行；本阶段不写 `p190_run.py`，
待 board-b1 给 P1b 结果后再定 runner 形式。

## 7. 风险、未决与重建

- **TENTATIVE**：p190/p190w 未上板；`p189` ko 在 netdev_mode=1 下 `m3lan0` 的收发包、`0x13` 上电下的 EGPHY addr1 link
  等仍以 board-b1 的 p189a/p189b 为准。若 p189 驱动需修复：重跑 `p190_build.py` 前删除 `k618p190*.elf/.dtb`
  并更新脚本内 `KO_SHA`/`KO_SIZE`（脚本拒绝覆盖已存在输出，也拒绝任何 sha 漂移）。
- **WAN 变体 dhcp 默认 vs static**：本镜像默认 static（实验友好）；接真实上游时按 §5.2 切 dhcp（可能生成 wan6，
  不影响 IPv4）。若 lead 希望另有“出厂即 dhcp”的第三变体，需再出一版 overlay/镜像（当前未做）。
- **`02_network` 首启一次性**：见 §4；带持久 overlay 的板子改角色不能只换 ELF，需删 `/etc/config/network`
  （或只做 initramfs 内存启动、不写 eMMC）。
- **firewall 依赖 base**：脚本已对 p187 firewall 的 zone/forwarding/rule 不变量做硬校验；若换 base，校验会拦截。
  未新增 fw4 rule；SSH 到 `192.168.77.1` 在 wan zone 默认被拒（测试用 br-lan 侧或临时加 rule）。
- **DTB 差异**：用 p187 dtb（`loglevel=4`）而非 p189 dtb（`ignore_loglevel`），故 p190 的启动日志不会像 p189
  那样把 `ignore_loglevel` 当 cmdline（内核日志级别更安静）；这不影响功能，但抓 board 日志时注意；
  若需要 p189 的详细日志，可用 `k618p189.dtb` 配 p190 ELF（DTB 兼容，仅 bootargs 不同）——默认仍保守用 p187 dtb。
- **未做**：`p190_run.py`、上板/TFTP 写入、`60-xrdp-m3` 的其它参数调整（如 `tx_auto_reply`、`diag=1`）均未动；
  p190 仅把 `0x12→0x13` 两处与 board.d 改角色。

重建命令（确认无 p190 产物或先删除后）：

```sh
cd /home/enthlinn/BGW320/port/owrt-test
python3 p190_build.py --dry-run   # 校验与预检
python3 p190_build.py             # 生成 p190/p190w，写日志并回读
```

关联：[M8-wan-port0-design.md](M8-wan-port0-design.md)（驱动映射/改法/§11 p189 实现记录）、
`port/owrt-test/p190-build.txt`（本次构建记录、sha、readback）。

## 8. p191 / p191w：生产收尾修复镜像（2026-12-30）

> 状态：**已构建并回读校验，待 board-b1 回归**。p191 基于 p190（LAN 角色）、p191w 基于 p190w（WAN 角色）；
> 仅替换两份模块 ko（`xrdp_m3_probe.ko`、`bcm_lport_phys.ko`），全部 overlay 与 DTB 保持与 p190/p190w 完全一致
> （raw-identical，脚本硬校验）。构建/校验记录见 `port/owrt-test/logs/p191-build.txt`，打包脚本 `port/owrt-test/p191_build.py`。
> 本轮响应 `M8-wan-port0-results.md` P2.3/P2.4 的阻断项与降噪项，未改数据面时序/寄存器序列、未改 netdev 命名/角色。

### 8.1 产物

| 文件 | 说明 | sha256（前 8）/ 尺寸 |
|---|---|---|
| `port/owrt-test/k618p191.elf` | LAN 角色（base `k618p190.elf`） | `057d3c52…` / 43425800 B，md5 `2362d6e85cdb48aba542696b6453bf9a` |
| `port/owrt-test/k618p191w.elf` | WAN 角色（base `k618p190w.elf`） | `d5a469ab…` / 43425800 B，md5 `98a233935ad731090fc0a34907107bbb` |
| `port/owrt-test/k618p191.dtb`、`k618p191w.dtb` | DTB（与 `k618p190.dtb` 同内容，无 bootargs 变更） | `910816d4…` / 7661 B，md5 `3e9ecab17c3cfdecfec12f151f0342bc` |
| `port/xrdp/xrdp_m3_probe.p191.ko` | p191 模块（未 strip 6706704 → strip 1665368 B） | `b5775850aa7065de2b5e0f45df219e87d750bc1be66aa75b4f7cca0ce29a2014` |
| `port/owrt-test/bcm_lport_phys.p191.ko` | 重建的 lport 模块（strip 1735840 B） | `ab17a5c4b8701a276072c271fda3a61b740975ba6512d23928f67cb21c55ba4a` |
| `port/owrt-test/p191_build.sh` / `p191_build.py` | 模块编译 / 打包校验脚本 | — |
| `port/owrt-test/logs/p191-build.txt` | 构建与回读记录 | — |
| `/mnt/c/tftproot/k618p191.elf`、`k618p191w.elf`、`k618p191.dtb`、`k618p191w.dtb` | 已拷入（sha 同上） | — |

### 8.2 与 p190/p190w 的差异（仅 2 个内嵌模块）

| 内嵌条目 | p190/p190w | p191/p191w | 说明 |
|---|---|---|---|
| `lib/modules/6.18.69/xrdp_m3_probe.ko` | 1664560 B（p189 ko） | 1665368 B（`b5775850…`） | 新增 `tx_diag` 参数；PHY link 有效性过滤；诊断降噪；版本串 `m3-2026-12-30-p191` |
| `lib/modules/6.18.69/bcm_lport_phys.ko` | 1703504 B（`b7256727…`） | 1735840 B（`ab17a5c4…`） | MDIO 失败打印 5s/1 条限频（`lport_mdio.c`） |

overlay 未变：`60-xrdp-m3` 仍为 `lport_ports=0x13 nd_lport_mask=0x13 phy_init=1 phy_poll=60 phy_poll_interval_ms=100
phy_wait_ms=30000 link_cfg=1 netdev_mode=1 diag=0`（未加 `tx_diag`：新参数默认 0，修复默认生效）；
`02_network` LAN（`m3lan0 m3lan1 m3lan4`）/ WAN（lan `m3lan1 m3lan4` + wan `m3lan0` static）与 p190/p190w 逐字节相同；
`99-xrdp-m3-br-mac`、`firewall`、`dhcp`、`rc.local`、`50-dhd`、`dhd.ko`、wifi 脚本同样未动。

### 8.3 修复项与根因

1. **无条件 `DIAG tx` 每帧打印（阻断项）**：`xrdp_m3_tx_frame_port()` 原在 `xrdp_m3_probe_main.c:2075` 无条件调用
   `xrdp_m3_diag_qm_indir_ctrl("tx", false)`。改为 module param `tx_diag`（bool，默认 0）门控；热路径审计同时给
   `auto-reply sent` 行加 `&& diag`。`diag=0` 下 TX/RX 每帧零日志；`diag=1` 仍保留原调试视图（`diag_tx_path`），
   `tx_diag=1` 可单独打该行。数据面/队列/寄存器序列未改。
2. **`m3lan4` carrier 矛盾**：根因是 EXT3 `_phy_read_status` 在模式字段非法（无模块/XFI 未就绪，如 `0xffff`）时
   仍置 `phy->link=1`、`speed/duplex=UNKNOWN`、`rc=0`，而 `xrdp_m3_phy_poll`/`xrdp_m3_lport_link_cfg`/link watcher
   仅看 `phy->link`，导致早启时误判 link_cfg 成功 → `link_update(true)` → carrier=1 并撤销 watcher。
   新增 `xrdp_m3_phy_link_valid()`（`link && speed!=UNKNOWN && duplex!=UNKNOWN`），三处使用；无效 link 时
   `link_cfg` 返回 `-EAGAIN` 进入 async watcher，carrier 保持 off。netdev carrier_on/off 语义未改。
3. **port4 无模块 30s 刷屏**：`xrdp_m3_link_watch` 每 5s 重试 `link_cfg`，其内部对 addr30 反复
   `bgw_mdio_set_and_wait`/`lport_mdio22_rd` 并各打一行 `pr_err`（~110ms 一次）。在 `lport_mdio.c` 新增
   `DEFINE_RATELIMIT_STATE(bgw_mdio_fail_rl, 5*HZ, 1)` + `BGW_MDIO_ERR` 宏，18 处失败路径 `pr_err` 改为 5s 最多 1 条；
   读写协议/返回码不变。`lport_drv.c` 未改（已确认无每 poll 打印）。需重建 `bcm_lport_phys.ko`（已重建并嵌入）。
   p187 LAN1-5G 路径共用同一 lport ko：有模块/有链路后的行为不变，但需 board-b1 回归确认（见 §8.4）。
4. **`p125_boot.py` 假阴性**：在 145s 探测循环内每 3s 检查串口尾是否含 `Please press Enter`，命中则自动发 `'\r'`；
   `root@ImmortalWrt`/`cfg80211` 探测逻辑保留；CFE 引导流程未改。`py_compile` 通过。
5. **`tx_port=0` TX 计数落在 `bbh_tx[4]`（诊断映射）**：核实为 AG 块编号与 LPORT 端口号反向
   （块 0 ↔ LPORT port4，块 4 ↔ LPORT port0），非数据面错误；`xrdp_m3_diag_bbh_tx` 输出新增 `lport=%d` 标签
   （块 0→lport4、4→lport0、1..3→自身），AG 块索引与硬件读地址未改。

### 8.4 回归建议（board-b1）

- **无刷屏**：`diag=0` 下运行 2–3 分钟，`dmesg | grep -c "DIAG tx"` = 0、`auto-reply sent` 计数 = 0；klog 不再
  被单行占满；`tx_diag=1`（可选）时仅该行出现。
- **carrier 一致**：p191 无 5G 模块时 `m3lan4` 应 `carrier=0` 且无 `LOWER_UP`，不再与 `carrier port=4 up=0` 矛盾；
  `m3lan0/m3lan1` 仍 `carrier=1`。
- **port4 静默**：无模块 30s 内 `LPORT MDIO interface is not ready` 约 ≤6 行；若插 5G 模块应能恢复 link up
  并使 `m3lan4` carrier=1（若条件允许）。
- **基础回归不变**：p191（LAN）m3lan0/1 入 `br-lan`、`.1.77` 双向 ping、DHCP 可选、3×hostapd、m3lan1 回归；
  p191w（WAN）`m3lan0` = `.77.1` 独立 wan、`.77.2` 双向 ping、wan REJECT、DHCP DISCOVER；无 Oops、零 eMMC；
  `p125_boot.py` 自动回车后正常 `booted True`。

### 8.5 未改动项与风险

- 未改 p187..p190w 镜像、overlay 文本、DTS/DTB、netdev 命名/数量/角色、xrdp 数据面寄存器序列；未上板。
- `lport_mdio.c` 限频为全局：错误日志可能被合并/延迟（最多 5s 1 条），其它 `pr_err` 保留；如排障需全量日志可回退
  p190 内嵌 lport ko（数据面不依赖日志）。
- EXT3 驱动自身仍可能在无模块时上报 `link=1`/`speed=UNKNOWN`；p191 只在 xrdp 侧过滤，未改 EXT3/lport 状态机。
- `M8-wan-port0-results.md` P2.3/P2.4 中“DIAG tx / carrier / port4 30s”三项状态均标注为“修复见 p191”。
