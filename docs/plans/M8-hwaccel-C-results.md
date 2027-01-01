# M8 路线 C1（p222）实现与构建说明：L2 ARL 硬件桥产品化

状态：**代码/构建/部署完成，待板测**（2027-01-01；未上板、未 commit、未写 eMMC）。
基线：p221（`k618p221.elf` sha256 `0159083d…763267`，p222 ko 基于其源码 + 本轮改动）。
配套板测计划：`docs/plans/M8-hwaccel-p222-board-test-plan.md`（board-b1 已准备 `p222_round.py`、`p222_udp.ps1`、`p222_move.ps1` 等）。

## 0. 结论与目标映射

本轮实现路线 C 的 C1 最小闭环（C2 的 SFP vport0 桥/隔离向量也一并补上；C3 `ndo_setup_tc` 未动）：

| 要求 | 实现 |
|---|---|
| 多口同 bridge 已知 SA/DA 单播走硬件 ARL 直转 | 默认 `arl_learn=1` + 动态 same-bridge 隔离向量 `iso[v]=其他成员位图`（先按 `bridge_iso_map` 过滤）；已知 SA/DA 命中 ARL→XRDP 硬件 FWD，不进 CPU |
| 未知 DA/BC/MC/管理帧上 CPU | 保留 p206 默认流配置 `def_flow=1 def_flow_action=2(host)`；未知单播/BC/MC 继续 trap CPU 由 Linux bridge 泛洪（p223：`bc_mc_to_cpu=1` 在 ingress-filter profile 打开 MCAST/BCAST trap 位，否则 BC/MC 不进 CPU）；起来后的流量学习 SA 写 ARL |
| 动态隔离与防误转 | **p223 默认 `bridge_lan_only=1`**（p222 为 0）：隔离向量由实际 Linux bridge 成员推导并**强制排除 WAN vport1**；p222 行为可设 `bridge_lan_only=0` 恢复 |
| SFP vport0 | **p223 默认 `sfp_bridge_hash=0`**：vport0 的 bridge hash/egress_isolation_map 保持 CFE/stock 原值（不写、不刷新），修复 p222 写 vport0 导致 m3sfp0 RX 全丢；`sfp_bridge_hash=1` 可恢复 p222 动态写入。m3sfp0 仍通过 netdev 成员跟踪参与其他 vport 的隔离向量 |
| ARL 并发/健壮 | 全 ARL 表写/改/删/读/老化/扫描共用 `g_arl_mtx`；RX 路径仅入队，ordered workqueue 写入；已有 track 表、pinned 保护、station move、软老化、退出清理；表满/失败仅在计数器/日志体现，不 panic |
| 双向 bridge 同步 | ARL→bridge：学习/迁移/老化删除时 `call_switchdev_notifiers(SWITCHDEV_FDB_ADD/DEL_TO_BRIDGE)`；bridge→ARL：`register_switchdev_notifier` 收到 `FDB_ADD/DEL_TO_DEVICE` 时入队，用户静态 FDB 作为 pinned ARL 写入（tag `fdb-static`），删除时解除 pin/删除；`CONFIG_NET_SWITCHDEV=y` 已确认。两个方向分别有 `arl_bridge_sync`/`arl_fdb_sync` 回退开关 |
| 观察/断言 | `DIAG ARL cfg ... c1(...) rx(...)`、`arl_dump` 增加 c1 状态/成员/iso/计数/每项 aging/pinned；`loaded` 打印新参数与模式；`bridge sync:` 日志打印成员与 iso 变化 |

## 1. 默认参数与回退

模块参数（全部 `0444`，仅启动/overlay 设定；默认值写在 main.c，netdev.c 的 `netdev_mode` 仍默认 0，由 overlay 开）：

| 参数 | 默认 | 说明 / 取值范围 |
|---|---|---|
| `arl_learn` | **1**（原 0） | 1=CPU trap 帧学习 SA 写 ARL（桥内成员、非本机 MAC、非多播/零 MAC）；0=完全不学习（回退 CPU bridge 必配） |
| `arl_age_sec` | 300 | 老化扫描周期秒，0=关闭，仅接受非负整数（启动校验） |
| `bridge_iso_map` | 0x3f | 静态隔离/允许转发位图；动态模式下作为成员位图掩码（`iso[v]=(members & ~bit(v)) & bridge_iso_map`）；0 在 p206b0 为黑洞，**不建议单独设为 0 做回退** |
| `bridge_hash` | 1 | 写 BRIDGE_AND_VLAN_LKP hash（vport1..5；vport0 仅当 `sfp_bridge_hash=1`）；0=不写 hash |
| `bridge_lan_only` | **1**（p223 起；p222 为 0） | 1=强制把 vport1（M3_WAN_VPORT/lport0）排除在 ARL 学习、动态成员/隔离向量之外（即使它被加入 br-lan）；0=允许实际 bridge 成员（含 vport1）进入硬件直转 |
| `sfp_bridge_hash` | **0**（p223 新增） | 0=保持 vport0 的 CFE/stock bridge hash 与 egress_isolation_map 不写（修复 SFP RX）；1=对 vport0 写 bridge hash/iso（p222 行为，需板测确认） |
| `bc_mc_to_cpu` | **1**（p223 新增） | 1=ingress filter profile mask/action 置 bits 21(MCAST)/22(BCAST)，BC/MC 强制 trap CPU；0=p222 行为（硬件不泛洪） |
| `arl_bridge_sync` | **1** | 启用 netdev 通知（`NETDEV_CHANGEUPPER/CHANGE/REGISTER/UNREGISTER/UP/DOWN/CHANGEADDR`）动态刷新桥成员/iso/hash；0=使用静态 `bridge_iso_map`，且动态模式关闭 |
| `arl_fdb_sync` | **1** | 启用 switchdev FDB 双向同步；0=不注册 switchdev notifier，不写 FDB pinned ARL |
| `def_flow` / `def_flow_action` | 1 / 2(host) | 默认流：未命中/管理流量 trap 到 CPU；保持 p206 行为 |
| `def_flow_mode` / `def_flow_sel` | 0 / 295 | 0=packet mode（p206 硬件 L2 基线）；未被本轮改动，保持 p206 可用性 |
| `ffc` | 0 | 保持关闭（flow-cache 相关为 L3 实验，未在产品默认开启） |
| `tx_qos_map` | 1 | 保留 p206 修复（DS QOS mapper），overlay 明确 =1 |
| `e5_enable` / 其余 e5/tcam/m2 | 0 / 默认 | E1–E5 诊断/实验参数默认全部关闭；p222 overlay 不启用 |

**回退方法**

- 镜像级回退：**p223 回退镜像 `k618p222b.elf/.dtb`**（同 p223 ko，overlay `arl_learn=0 arl_bridge_sync=0 arl_fdb_sync=0 bridge_lan_only=1 sfp_bridge_hash=0 bc_mc_to_cpu=1`；CPU bridge 路径且保留 BC/MC trap 与 SFP 修复）。p222 历史回退镜像 `k618p222c0` 仍保留。不使用 `bridge_iso_map=0`（p206b0 已验证为黑洞）。
- 参数级回退（cold boot，0444 需改 overlay）：
  - `arl_learn=0`：停学习/老化，回到 CPU bridge；建议同时 `arl_bridge_sync=0 arl_fdb_sync=0`。
  - `arl_fdb_sync=0`：只关双向 FDB 同步，保留自学习；
  - `arl_bridge_sync=0`：只关动态成员/隔离刷新（回落到静态 `bridge_iso_map`；`xrdp_m3_arl_bridge_dynamic()` 为 false，学习不再按 bridge 成员过滤，仅 `bridge_lan_only=1` 会挡 vport1）；
  - `bridge_lan_only=0`：恢复 p222 行为（WAN vport1 若实际加入 br-lan 也可参与硬件直转/隔离向量；p223 默认 1 排除 WAN）。
  - `sfp_bridge_hash=1`：恢复 p222 对 vport0 的 bridge hash/iso 写入（仅用于 SFP 动态隔离实验，默认 0 保 SFP RX）。
  - `bc_mc_to_cpu=0`：关闭 BC/MC ingress trap（仅用于 p222 对照，会导致 BC/MC 不进 CPU）。
- 注意事项：`xrdp_m3_arl_bridge_dynamic()` = `arl_learn && arl_bridge_sync && xrdp_m3_netdev_enabled()`；若只关 `arl_bridge_sync`，学习仍在但使用静态 `bridge_iso_map` 且不挡 WAN 以外成员判定（仅 `bridge_lan_only` 挡 WAN）。

## 2. 代码改动清单（未 commit）

修改文件仅：
- `port/xrdp/xrdp_m3_probe_main.c`（sha256 `6ec763053e6813adc55bb24e808caebb8bf1f88ed80f96d9189a90b8b57d166f`，16978 行）
- `port/xrdp/xrdp_m3_netdev.c`（sha256 `a3d8fea4…1d5a21d`，804 行）
- `port/xrdp/xrdp_m3_sfp_dp.c`（sha256 `070a51e5…c96d0`，1313 行）
- 新增构建/overlay：`port/owrt-test/p222_build.py`、`p222_overlay/`、`p222c0_overlay/`、`p222-build.txt`、`logs/p222-build.log`、`logs/p222-m3-build.log`

### 2.1 main.c

| 位置（最终行号） | 改动 |
|---|---|
| 70–72 | 新增 include：`linux/etherdevice.h`、`linux/rtnetlink.h`、`net/switchdev.h`（其余为原有 include） |
| 112 | `XRD_M3_VERSION "m3-2027-01-01-p222"` |
| 302, 382, 394, 399, 402–408 | 参数默认：`arl_learn=1`；新增 `arl_bridge_sync=1`、`arl_fdb_sync=1`、`bridge_lan_only=0`；`bridge_iso_map`/`bridge_hash`/`def_flow` 等原参数保持 |
| 1816 | `DEFINE_MUTEX(g_arl_mtx)` 继续作为 ARL 唯一串行化锁 |
| 1842–1910 | C1 状态：`M3_BRIDGE_VPORTS=6`、`M3_LOCAL_MAC_MAX`、`M3_FDB_PIN_MAX`、`M3_FDB_EV_MAX`、`M3_FDB_NOTIFY_MAX`；`g_bridge_members/iso/hash_ready/local_macs`、FDB pin 表、event/notify ring、spinlock、ordered workqueue、atomic 统计、notifier blocks；前向声明 |
| 6608 / 6684 / 16213 | RX trap 路径调 `xrdp_m3_arl_learn_rx()`（仅入队，不碰表）；实际 netdev rx 在 `xrdp_m3_netdev_rx_one` 的 `xrdp_m3_netdev_arl_hook()` 调它（SFP demux 之前） |
| 6833 | `xrdp_m3_arl_bridge_dynamic()` 判定（arl_learn && arl_bridge_sync && netdev_enabled） |
| 6837–6910 | 本机 MAC 表（成员端口 dev_addr + bridge master dev_addr，spinlock 保护）、`xrdp_m3_arl_vport_bridged()`（含 `bridge_lan_only` 挡 vport1 与成员位图）、pin 判定（静态项 + FDB pin） |
| 6893–7020 | FDB pin 表 lookup/upsert/del/clear（6893/6910/6943/6965）；`xrdp_m3_bridge_vport_dev()`（7001，vport1..5→lport 0..4，vport0→`xrdp_m3_sfp_netdev_get()`） |
| 7025–7097 | `xrdp_m3_add_vport_bridge_hash(vport, iso)` 改为接收隔离掩码并写入 `result.port_isolation_map_15_0/23_16/31_24`；`xrdp_m3_add_bridge_hashes()` 遍历 g_bridge_iso；日志追加 `iso=%#x` |
| 7099–7126 | `xrdp_m3_bridge_schedule_refresh()`：queue refresh work（防止重入） |
| 7126–7267 | `xrdp_m3_bridge_fdb_apply()`：FDB 事件（ADD 用户静态→pin+静态 ARL；ADD 外部/动态→解除 pin 并允许学习；DEL→删除 ARL/pin）在 `rtnl_lock`+`g_arl_mtx` 下执行；对 bridge 的 FDB 通知 `call_switchdev_notifiers`；`xrdp_m3_fdb_event_workfn` |
| 7272–7302 | ARL→bridge worker：`SWITCHDEV_FDB_ADD/DEL_TO_BRIDGE`，失败/队列满计数 |
| 7304–7326 | netdev notifier：REGISTER/UNREGISTER/CHANGE/UP/DOWN/CHANGEUPPER/CHANGEADDR 触发刷新（只对 M3 vport dev 或 bridge master） |
| 7328–7369 | switchdev atomic notifier：只入队 FDB ADD/DEL_TO_DEVICE；过滤 `is_local`/多播/零 MAC/`added_by_user` 标记；不 sleep |
| 7372–7456 | refresh workfn：`rtnl_lock` 下遍历 6 vport 查 `netdev_master_upper_dev_get`/`netif_is_bridge_master`，算 members、`iso[v]=(members&~bit(v))&bridge_iso_map`、local MAC 表；掩 WAN（lan_only）；持 `g_arl_mtx` 更新 vport egress map、changed 时重写 bridge hash、清除不再成员 vport 的 ARL 项；打印 `bridge sync: members=... iso=...` |
| 7470–7517 | `xrdp_m3_bridge_sync_start()`：仅在 dynamic 时创建 ordered wq、按开关注册 netdev/switchdev notifier、调度首次 refresh |
| 7519–7545 | `xrdp_m3_bridge_sync_stop()`：注销 notifier、`cancel_work_sync`、销毁 wq |
| 7708–7782 | `xrdp_m3_diag_arl()`：保持原字段顺序，追加 `c1(bridge_iso_map= bridge_sync= lan_only= fdb_sync= members= iso=0..5 updates= cleared= fdb_pins= pin_skip= ev=notify= skip_local= skip_unbridged=) rx(mc= bc= unk_da= unk_sa= flow=)`；每项继续打印 aging/age_rc；加锁 |
| 7784–7870 | `xrdp_m3_arl_format()`：`arl_dump` 追加同类 c1/rx 汇总与每项 `static=`/`pinned=`/`age=` 信息；加锁 |
| 8397–8476 | `xrdp_m3_arl_learn_rx()` 增加本机 MAC 跳过计数、未桥接/成员判断、多播/零过滤；仍只入队 |
| 8484–8620 | learn workfn：查表→add/station move（`modify_context`），pinned 跳过，写日志 `arl_learn:`，track_add；写后通知 bridge worker（ADD） |
| 8743–8800 | aging workfn：遍历有效项，跳过 pinned/FDB pin，`drv_hash_set_aging` 判 prev：0→保留并置 1，1→删除+track_del+通知 bridge DEL；统计 ticks/kept/removed/errors；按 `arl_age_sec` 重排 |
| 8782–8860 | cleanup：取消 age/wq、清理学习 pending/queued 状态；`xrdp_m3_arl_cleanup_tracked()` 清本 load 动态/静态 track；新增释放 FDB pin 表 |
| 9098–9320 | `init_flow_vport()`：动态模式 init_iso=0（等待桥成员刷新），静态模式=`bridge_iso_map & ~WAN`（lan_only）；vport1..5 设置 lookup/miss/bridge_method 与 egress map；SFP vport0 设置 egress map（动态或静态）；bridge hash 写 vport1..5 + vport0；末尾启动 age worker 与 `bridge_sync_start()`（动态模式下） |
| 16860 | 退出顺序：`xrdp_m3_bridge_sync_stop()` 在 `netdev_exit` 前，`arl_cleanup_tracked()` 最后 |
| loaded/诊断日志 | loaded 行追加 `bridge_lan_only/arl_bridge_sync/arl_fdb_sync` 等；`xrdp_m3: arl_learn=1: ...` 原日志保留，另打印 bridge sync start 行 |

### 2.2 netdev.c
- 新增导出（声明在 `xrdp_m3_netdev.h`）：
  - `struct net_device *xrdp_m3_netdev_lport_dev(int lport)`（206 行）
  - `int xrdp_m3_netdev_dev_to_vport(const struct net_device *dev)`（218 行）
- 注册顺序（约 729 行）：`nd_ports[i].dev_ready=true` 提前到 `register_netdev()` 之前，使 NETDEV_REGISTER 通知时能识别该 vport；注销前清 `dev_ready` 再 `unregister_netdev`。
- RX：`xrdp_m3_netdev_rx_one()` 保持先 `xrdp_m3_netdev_arl_hook(info)`（第 467 行）再 `xrdp_m3_sfp_rx_demux`，故 SFP trap 帧也学习 SA。

### 2.3 sfp_dp.c
- `sfp_priv` 在 `register_netdev()` 之前赋值（878 行，原来之后），以便 netdev notifier 在 REGISTER 时能解析 vport0。
- 新增 `xrdp_m3_sfp_netdev_get()`（894 行）。
- vport0 的 bridge hash / egress isolation 由 main.c 在 `sfp_dp` 启用时统一设置；m3sfp0 加入 br-lan 后由 refresh work 更新。

## 3. 构建、产物与部署（p222 初始记录；p223 最新产物见 §8.4 与 `port/owrt-test/p223-build.txt`）

详细构建记录：`port/owrt-test/p222-build.txt`；构建日志：`port/owrt-test/logs/p222-m3-build.log`（0 error；目标文件 0 warning；nm -u 162）。

| 产物 | 大小 | md5 | sha256 |
|---|---|---|---|
| `port/owrt-test/k618p222.elf` | 43,425,800 B | `907df8eb63479a5cbc13ecb2c154bdd8` | `c12371d2f6ce373b36abc5b1f0cc557d12c06929617e931eec7a176b3398d050` |
| `port/owrt-test/k618p222.dtb` | 7,661 B | `3e9ecab17c3cfdecfec12f151f0342bc` | `910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5` |
| `port/owrt-test/k618p222c0.elf` | 43,425,800 B | `9506941241efab3e3c1c6ba73578baf0` | `09076eb6bc26d7e7830ef5e040f1f24b6c707c522440473f5a6cfa79f6612787` |
| `port/owrt-test/k618p222c0.dtb` | 7,661 B | `3e9ecab17c3cfdecfec12f151f0342bc` | `910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5` |
| `port/xrdp/xrdp_m3_probe.p222.ko` (stripped) | 1,867,456 B | `f8d2a408cac491a03c8f6ef73db62d93` | `70a9fbb452b3d18dd0984ac68881f67ae9dee9b493ef07cfbcc2d1e36bc155f0` |
| `port/xrdp/m3-build/xrdp_m3_probe.ko` (unstripped) | 7,347,792 B | `31a051fddf30aca82b6997e63962176f` | `a613e9197accc64cdcc297e73c0fb5604ae4cb4501daef266e42be01fe396cca` |

- base `k618p221.elf` sha256 `0159083d…763267` 未修改；p222/p222c0 均以其为 base、DTB 相同；repack 内嵌 ko 回读 sha 均等于 stripped p222 ko `70a9fbb4…bc155f0`；overlay/entries 校验通过。
- raw/padded/slack：p222 raw 28,974,020 / padded 28,974,080 / capacity 31,570,436 / slack 2,596,356；p222c0 raw 28,973,612 / padded 28,974,080 / slack 2,596,356。
- **注意**：`repack_m3` 生成的条目时间戳参与外层镜像，重复 repack 会改变 ELF 的 md5/sha256（内嵌 ko/overlay 内容不变）；以上为最终拷盘版本。
- 已拷 `/mnt/c/tftproot/` 与 `root@192.168.6.2:/tmp/tftp/`，两端 sha256 回读一致。

## 4. 板测判据与观察点（p222 原判据；**p223 判据见 §8.5**）

- **boot/默认**：dmesg 含 `m3-2027-01-01-p222 loaded`；`bridge sync: members=... iso=...`（p190 实验 br-lan 含 m3lan0/m3lan1/m3lan4 时 members=0x26 → iso[1]=0x24/iso[2]=0x22/iso[5]=0x06；若 br-lan 只有 m3lan1/m3lan4 则 members=0x24 → iso[2]=0x20/iso[5]=0x04，未入桥的 WAN 自然被排除）；`DIAG ARL cfg ... c1(bridge_sync=1 lan_only=0 fdb_sync=1 members=... iso=...)`；`arl_dump` 可读；`m3lan0/1/4/m3sfp0` 与 br-lan 正常。
- **(a) 多口已知 SA/DA**：先 ping/发流使两端 SA 进入 ARL（`arl_dump` 见 vport2/vport5 项、`arl_learn: add` 日志）；随后 if14↔if20、if14↔if12、if12↔if20 等已知单播测试帧应在目标 NIC 收满，且 `m3lan*/m3sfp0` rx_packets、IRQ36、softirq 不随数据帧增长；`bbh_cnt`/吞吐对照 p206 基线（约 900 Mbps+/idle≥99%）。
- **(b) FDB/ARL 对照、move、aging**：`bridge fdb show` 与 `arl_dump` 的 MAC↔vport 应一致（动态学习的 FDB 不会回写 pin；ARL 学习触发的 FDB 为 external learn）；`p222_move.ps1` 后 `arl_learn: moved` 与 `moved` 计数增加、FDB 目标口更新；`arl_age_sec=300` 静默后 `age(ticks=.. kept=.. removed=..)` 面板增长且条目被删；有流量的项因硬件命中清 aging 应保留。
- **(c) 未知 DA/BC/MC/管理**：首帧未知 DA 仍打入 CPU/泛洪；BC/MC/ARP/ICMP/SSH/DHCP 正常；`r(a)` 中 `c1(... rx(mc=.. bc=.. unk_da=.. unk_sa=.. flow=..))` 与 reason 计数可观察。
- **(d) 回退**：`k618p222c0` 冷启：`arl_learn=0`，流量仍通但走 CPU bridge（m3lan rx/IRQ36 明显增长、idle 约 86–88%、吞吐接近 p206c0）。
- **(e) SFP/WiFi**：m3sfp0 加入 br-lan 后 members 含 bit0、iso 含 vport0 与其余成员；SFP↔LAN 已知单播走硬件直转；WiFi（wl0/wl2）成员仍在桥，管理/未知/组播流量走 CPU，不得因 ARL 隔离向量被误丢；SFP 不 link 时记录降级。
- **(f) 稳定**：无 Oops/BUG/WARN/lockdep；HA off 流程照旧，不写 eMMC。

## 5. 风险与未验证项

1. **未上板验证**：动态多成员隔离向量（如 {vport0,vport2,vport5} 的 3 端口组合）、单向/双向硬件直转、SFP vport0 bridge hash 均需 board-b1 实测确认；当前硬件 mask 语义来自 stock 源码与 p206 静态 0x3f 试验。
2. **bridge FDB 双向同步依赖内核 switchdev 行为**：`CONFIG_NET_SWITCHDEV=y` 已确认、`call_switchdev_notifiers`/`register_switchdev_notifier` 已导出；但本平台 bridge FDB 事件在动态学习/STA/静态项下的实际触发序列需板测验证（计划 b/c）。若 `arl_fdb_sync=1` 出现 FDB 抖动或异常 loop，可先切 `arl_fdb_sync=0` 验证自学习主路径（参数需冷启；0444）。
3. **`bridge_iso_map=0` 已知黑洞**（p206b0）：仅作位图掩码；回退应使用 `k618p222c0` 或 `arl_learn=0` 且保持 0x3f。
4. **aging 语义**：硬件 ARL hit 是否清 aging 位沿用 stock 推断；若实测活跃流量仍被老化，需要检查 hit 更新路径或增大 `arl_age_sec`，并在结果中记录背景活跃流量（WiFi/桥泛洪）影响。
5. **bridge_lan_only 与 Linux bridge 成员关系**：p222 时默认 0 由 Linux bridge 实际成员决定硬件直转/隔离向量（p190 实验 br-lan 含 m3lan0/m3lan1/m3lan4 时 vport1/vport2/vport5 均参与）；**p223 起默认改为 1**（严格排除 WAN vport1，即使误加入 br-lan 也不进入硬件直转/隔离向量，if14/vport1 退回 CPU bridge；用 `bridge_lan_only=0` 可完全恢复 p222 行为，见 §8）。
6. **静态 ARL 项与 FDB 静态项 pin**：pinned 项不被老化/学习覆盖；若用户需要清除 pinned 项需模块卸载/重载（或后续提供显式 `arl_del_mac`，已有 `arl_del_mac` 参数在启动时按 find→remove_index 删除单个手写项；本轮未改语义）。
7. **卸载与清理**：退出时 `bridge_sync_stop` 注销 notifier 并 cancel work；`arl_cleanup_tracked` 删除本 load 所有 tracked（含学习/静态/FDB pinned）并释放 FDB pin 表；如测试热卸载需关注板端是否允许（默认不允许/不 rmmod）。
8. **C2/C3 未完成部分**：本版未实现 `ndo_setup_tc`/TC（C3）；SFP vport0 的桥 hash/隔离图从 p223 起默认不重写（保持 CFE/stock 原条目，`sfp_bridge_hash=0`），只有隔离图/桥 hash 同步需要时才置 `sfp_bridge_hash=1`；多 VLAN bridge（per-VID FDB）本轮未展开（ARL 以 vid=0 为主，学习从 802.1Q tag 取 vid 用于学习项；静态 bridge hash 使用 vid=0）。

## 6. 复现命令

```sh
# 编译 ko (见 port/owrt-test/p222-build.txt)
# 重新打包（输出已存在时会拒绝覆盖）
python3 port/owrt-test/p222_build.py
# 部署
cp port/owrt-test/k618p222*.elf port/owrt-test/k618p222*.dtb /mnt/c/tftproot/
scp port/owrt-test/k618p222*.elf port/owrt-test/k618p222*.dtb root@192.168.6.2:/tmp/tftp/
# 板测按 docs/plans/M8-hwaccel-p222-board-test-plan.md 执行（board-b1）
```

## 7. 文档索引

- `docs/plans/M8-hwaccel-p222-board-test-plan.md`：板测计划与脚本
- `port/owrt-test/p222-build.txt`：完整构建/回读记录
- `docs/plans/M8-hwaccel-C-results.md`：本文档
- 历史基线：`docs/plans/M8-hwaccel-p206-results.md`、`docs/plans/M8-hwaccel-recon-oss-refs.md`

## 8. p223 修复（2027-01-01，基于 p222 板测）

### 8.1 板测暴露的 4 个问题（p222 默认 + m3sfp0 入 br-lan；均为 p222 已复现项，p223 修复尚未上板验证）
- **SFP 完全无 RX**：p222 默认 0x25 成员含 vport0，`xrdp_m3_bridge_refresh_workfn` 把所有 dev（含 m3sfp0/vport0）的 egress_isolation_map 改写为动态 iso，`init_flow_vport` 还写 vport0 bridge-hash 结果；CFE/stock 对 vport0 的原有 hash/隔离配置被覆盖，SFP 入口帧被丢（m3sfp0 rx=0）。
- **BC/MC 不进 CPU**：`rx(mc=0 bc=0)`；p222 默认 ingress_filter_mask=0，没有把 BC/MC 打进 CPU，硬件不泛洪且软件 bridge 看不到广播/组播 → ARP/ICMP/DHCP 失败。
- **ARL 老化/FDB 删除不同步**：ARL 自学习写入后未通知 bridge，bridge FDB 项是普通动态项（非 EXT_LEARN），`br_fdb_external_learn_del` 无法删除；老化/清表后 `brctl showmacs br-lan` 仍留有旧项。
- **WAN vport1 误入 L2 直转**：p222 默认 `bridge_lan_only=0`，p190 测试配置 br-lan 含 m3lan0 时 vport1 也进入隔离向量（为满足 E3b 的 if14↔if20，但产品默认应排除 WAN）。

### 8.2 代码改动（`port/xrdp/xrdp_m3_probe_main.c`，version `m3-2027-01-01-p223`）
| 改动 | 行/函数 | 说明 |
|---|---|---|
| 版本 | `:112` | `m3-2027-01-01-p223` |
| `bridge_lan_only` 默认 | `:404-406` | 默认由 false 改为 **true**（排除 WAN vport1；置 0 恢复 p222） |
| 新参数 `sfp_bridge_hash` | `:407-409` | bool 默认 **0**；0 时完全不改 vport0 的 bridge-hash/egress_isolation_map（保留 CFE/p201 stock 条目），1 时 p222 行为 |
| 新参数 `bc_mc_to_cpu` | `:706-708` | bool 默认 **1**；1 时 ingress-filter mask/action 追加 bits 21(mcast)+22(bcast)=`0x00600000`（trap→CPU），0 时恢复 p222（不做 BC/MC 过滤） |
| BC/MC 解析注入 | `:9018-9024` `xrdp_m3_ing_filter_parse_params` | 在既有 bit31/action⊆mask 校验后 OR 入 `0x00600000`，保持与用户自定义 `ing_filter_*` 兼容 |
| 动态刷新跳过 vport0 | `:7448` `xrdp_m3_bridge_refresh_workfn` | `v==0 && (!sfp_dp || !sfp_bridge_hash)` 跳过写 vport0 egress iso |
| vport0 bridge-hash/iso 门控 | `:9292-9301` `xrdp_m3_init_flow_vport` | 仅 `sfp_dp && sfp_bridge_hash` 时写 vport0 egress map 并纳入 `add_bridge_hashes`；否则打印 `vport_cfg[0] sfp bridge hash/iso left untouched (sfp_bridge_hash=0)` |
| ing_filter profile 映射 | `:9321-9340` | 当 ing_filter 生效时把 vport1..5（+ `sfp_dp` 时 vport0）的 ingress_filter_profile 设为 0；profile0 = 用户 mask | `0x00600000`（BC/MC trap），并回读 rb_enable/rb_action 打印 |
| vport cfg 诊断 | `:6834` `xrdp_m3_dump_vport_cfg` | 新增 `ingress_filter_profile=%u` 打印 |
| ARL learn→FDB notify | `:8571`（add）、`:8674`（move）`xrdp_m3_arl_learn_workfn` | 释放 `g_arl_mtx` 后 `xrdp_m3_fdb_queue_notify(mac,vid,vport,true)`；bridge 通过 `SWITCHDEV_FDB_ADD_TO_BRIDGE` 将其标记为 EXT_LEARN 并更新 dst |
| ARL age→FDB delete | `:7904` `xrdp_m3_arl_age_scan` | 删除项前收集/删除后 `xrdp_m3_fdb_queue_notify(...,false)`，使其在 bridge FDB 也可被删除 |
| `sa_flush_all`/`sa_flush`→FDB delete | `:8742` / `:9106` | 清表/删单条前对每个动态项排队 `FDB_DEL_TO_BRIDGE` |
| `loaded` 行追加 | `:16528-16534` | 追加 `lan_only= fdb_sync= sfp_bridge_hash= bc_mc_to_cpu= version=`（原字段顺序不变） |

未改动 `xrdp_m3_netdev.c` / `xrdp_m3_sfp_dp.c`（p222 的 notifier/工作队列/导出函数已满足）。`bridge` iproute2 工具在 p221 rootfs 上不存在（`/usr/sbin/bridge` 缺失）；p223 不重建 rootfs，测试用 `brctl showmacs br-lan` 或直接读写 `/sys/class/net/br-lan/brif`/debugfs 观察 FDB；如需 `bridge fdb` 命令需另在 rootfs 加 iproute2/bridge 包（不阻塞本次驱动验证）。

### 8.3 参数与回滚
| 参数 | 默认（p223） | 可回退值 | 作用 |
|---|---|---|---|
| `arl_learn` | 1（overlay 同值；源码默认由 0 改 1） | 0 | 关闭 SA 自学习/老化（p222b） |
| `arl_age_sec` | 300 | 0（关闭老化） | 老化周期 |
| `bridge_lan_only` | **1** | 0 | 0=p222 允许 Linux bridge 成员含 vport1/WAN 参与硬件直转 |
| `sfp_bridge_hash` | **0** | 1 | 1=p222 对 vport0 写 bridge hash/iso（仅当确需动态 SFP 隔离向量时；需板测确认不破坏 RX） |
| `bc_mc_to_cpu` | **1** | 0 | 0=p222（BC/MC 不 trap；硬件不泛洪，会丢） |
| `arl_bridge_sync` | 1 | 0 | 0=静态 `bridge_iso_map`，不跟踪 bridge 成员（p221 行为） |
| `arl_fdb_sync` | 1 | 0 | 0=关闭双向 FDB 通知（回归测试用） |
| 回退镜像 | `k618p222b.elf` | — | `arl_learn=0 arl_bridge_sync=0 arl_fdb_sync=0 bridge_lan_only=1 sfp_bridge_hash=0 bc_mc_to_cpu=1`；CPU 桥全兜底且保留 BC/MC trap |

恢复 p222 完整行为：overlay 改 `arl_learn=1 arl_age_sec=300 bridge_lan_only=0 arl_bridge_sync=1 arl_fdb_sync=1 sfp_bridge_hash=1 bc_mc_to_cpu=0`；仅保留 SFP 修复可设 `sfp_bridge_hash=0`。所有参数 0444 冷启生效。

### 8.4 构建与产物（详见 `port/owrt-test/p223-build.txt`）
- base `k618p221.elf`（sha256 `0159083d…f763267`，未改动）；DTB 沿用 `k618p221.dtb`（md5 `3e9ecab17c3cfdecfec12f151f0342bc`，sha256 `910816d4…b7929c5`）。
- `port/xrdp/xrdp_m3_probe.p223.ko`：1,869,904 B，md5 `4e6f23caadfe4b42a388780a380eab18`，sha256 `2208bf39b8caa29e90d8ec21347dbd53513a856bb012a1beb43093db44c98e56`（unstripped `xrdp/m3-build/xrdp_m3_probe.ko` 7,352,224 B sha256 `c615ed63…8828c4`；main.c warning=0，nm -u=162）。
- `port/owrt-test/k618p223.elf`：43,425,800 B，md5 `3ed6cf7ebbe3cd69600b1489962f84ae`，sha256 `c8470105fc1c9bed3332a90c0bcd7e8fadd08081a2679b633f1f05d4a910ffa4`；raw=28,976,852 padded=28,977,152 slack=2,593,284；嵌入 ko 回读 sha256 与 stripped ko 一致。
- `port/owrt-test/k618p223.dtb`：7661 B，md5 `3e9ecab17c3cfdecfec12f151f0342bc`。
- `port/owrt-test/k618p222b.elf`：43,425,800 B，md5 `dffa55c46f881ec70bc1a9b2d583f151`，sha256 `cda521181a48823ec14f613e35368ba9b75eed7a18a73d8f70e11940ce70b028`；raw=28,976,172 padded=28,976,640 slack=2,593,796；嵌入 ko 回读同上；`k618p222b.dtb` md5 同 p223。
- 已拷贝到 `/mnt/c/tftproot/` 与路由器 `/tmp/tftp/`（md5 核对一致）。`p222_build.py`/p222 旧产物未动。

### 8.5 板测判据（p223 默认；对照 p222b）
1. **启动日志**：`dmesg | grep -E "m3-2027-01-01-p223 loaded|dp3b loaded|bridge sync|ing_filter|vport_cfg\[0\]"`：
   - `dp3b loaded ... bridge_sync=1 lan_only=1 fdb_sync=1 sfp_bridge_hash=0 bc_mc_to_cpu=1 version=m3-2027-01-01-p223`
   - `ing_filter profile=0x0 mask=0x00600000 action=0x00600000 vports=1..5+0 ...`（vport0 的 `+0` 在 sfp_dp=1 时出现）
   - `vport_cfg[0] sfp bridge hash/iso left untouched (sfp_bridge_hash=0)`
   - `bridge sync: start bridge_sync=1 lan_only=1 fdb_sync=1 netdev_nb=1 switchdev_nb=1`
2. **默认桥成员/隔离向量**（p190 拓扑 br-lan=m3lan0/m3lan1/m3lan4/m3sfp0）：p223 因 `bridge_lan_only=1`，`bridge sync: members=0x25`（bit1/WAN 已剔除），`iso[0]=0x24 iso[1]=0x0 iso[2]=0x21 iso[5]=0x5`（其余 vport iso=0）；WAN vport1 隔离向量必须为 `0x0` 且不进入任何成员的 iso 位。若 m3sfp0 未加入或未 link，members/iso 随之变化。
3. **SFP RX 回归修复**：m3sfp0 link 且入 br-lan 后，从 SFP 注入单播/BC/MC（或对 SFP 侧主机 ping 本板），`m3sfp0 rx_packets` 必须增长（p222 为 0）；SFP↔LAN 首帧未知 SA/DA 上 CPU 泛洪，学习后 `arl_dump` 出现 `vport=0` SA 项，双方已知单播后续可硬件直转（隔离图含 vport0 与其他成员）。
4. **BC/MC 兜底**：发送广播 ARP 与组播（如 01:00:5e…/33:33…），`diag`/summary `rx(mc=.. bc=..)` 与 reason 计数（3/4）增长；`m3lan*`/`m3sfp0` rx 增长；bridge 端口均收到；不再出现 `rx(mc=0 bc=0)`。
5. **FDB 双向同步**：跑流学习后 `brctl showmacs br-lan` 可见动态 MAC；`arl_dump` 对应项 `static=0`；停流等待 `arl_age_sec`（可临时把 overlay 改 10s 加速）后 `arl_dump` 项删除，同时 `brctl showmacs br-lan` 中该 EXT_LEARN 项消失（p222 会残留）；station move 后两表 dst 一致。
6. **未知 DA/管理流量**：未知单播首帧上 CPU 泛洪，不黑洞；ARP/ICMP/SSH/DHCP 在流量期间正常；固定 pin（`arl_add_mac`/static FDB）不被老化、不被学习覆盖。
7. **WAN 隔离**：把 m3lan0 入 br-lan 时，vport1 iso=0 且不在其他口 iso 位；从 if14(vport1) 入的帧仍上 CPU（不硬件直转到 if20）；如需 p222 的 if14↔if20 直转，置 `bridge_lan_only=0`。
8. **回退 p222b**：冷启 `k618p222b`，ARL 无动态项（`arl_dump` 为空/静态项），所有流量走 CPU 桥（m3lan rx/IRQ 增长），SFP/B C/MC 仍正常（bc_mc_to_cpu=1）。
9. **稳定性**：无 Oops/BUG/WARN/lockdep；WiFi（wl0/wl2）在 br-lan 时管理/数据正常；HA off 流程不变。

### 8.6 未实测/风险
- 以上判据需 board-b1 实测；p223 未上板。特别关注：vport0 保持 stock hash 时 SFP↔LAN 硬件直转是否成立（若隔离图包含 vport0 但 hash 结果来自 CFE，可能 API）；`sfp_bridge_hash=1` 作为备选旋钮待验证。
- FDB delete 依赖 bridge 将 ARL 学习项标记为 EXT_LEARN：`SWITCHDEV_FDB_ADD_TO_BRIDGE` 成功但若 bridge 对 `added_by_user`/locked 项标记失败，`br_fdb_external_learn_del` 仍可能不删（需看 `bridge_fdb_notify` 计数与 brctl 输出）；此时不影响数据面，只影响 FDB 显示。
- BC/MC trap 采用 profile0 全局 mask/action；若 rootfs/驱动其他路径依赖 profile0 原值，可能出现额外 trap（预期仅 BC/MC 位）。
- rootfs 无 `bridge` 命令；`brctl showmacs` 可能不打印 EXT_LEARN 标志，需用 `dmesg` 里 `fdb notify: ... op=ADD/DEL ... rc=` 日志辅助核验。
- `p222b` 的 `bridge_iso_map` 静态值为 0x3f，但 `bridge_lan_only=1` 时 vport1 iso=0，vport2/5 为 0x3d（含 vport0 位，虽然无 vport0 hash）；仅 CPU 桥兜底用途。

## 9. p224 / p224s（2027-01-01：p223 板测修复 + SFP ARL 显式开关）

### 9.1 p223 板测暴露与修复项
board-b1 对 `p223` 的反馈（对照本文件 §8）：
1. **br-lan 成员含 WAN / bridge_lan_only 默认值**：需要 p224 的**代码默认**改回 `0`（与 p222 兼容，bootparam 不传参数时不悄悄改变转发域）；产品 overlay 显式 `bridge_lan_only=1`，仅排除 WAN vport1。p223 板测实际运行的 overlay/镜像里 `lan_only=0`（bridge members=0x27，含 vport1/WAN），导致 SFP 杂项；p224 明确用 overlay 固定 `bridge_lan_only=1`。注意 §8.3 的“默认 1”在 p224 源码中已改回 0（仅 p224_overlay 写 1）。
2. **m3sfp0 无 RX**：p223 改 `sfp_bridge_hash=0` 后 SFP 需要确认 vport0 是否参与 ARL 硬件直转。**源码核对纠正**：`port/xrdp/xrdp_m3_sfp_dp.c:733-788` 的 `sfp_dp_flow_vport_init()` 在 p222/p223 中**已经**对 vport0 设置 `sa_lookup_en=1/da_lookup_en=1/sa_miss=TRAP/da_miss=TRAP/bridge_method=0`，并有日志 `sfp_dp: vport0 cfg ...`（p222/p223 启动日志已有）；因此“vport0 cfg 从未配置”不成立。p224 仍按 lead 要求新增显式参数 `sfp_arl_en`（默认 0）：=1 时在 `init_flow_vport` 中 `vport_cfg[0]` get/set 并回读、dump before/after，用于验证/覆盖 timing；它是幂等重放与可观测确认，不是首次配置。
3. **SFP 双开关**：`p224s_overlay` 在 p224 参数上增加 `sfp_bridge_hash=1 sfp_arl_en=1`（同一 p224 ko/ELF 内容，不同 overlay 构造独立 ELF `k618p224s.elf`）。`sfp_bridge_hash=1` 会按动态成员图写 vport0 的 bridge-hash/egress_isolation_map；若 p222 的 SFP RX 回归确由覆盖 stock vport0 hash 引起，p224s 仍有风险，回退 p224 默认（`sfp_bridge_hash=0`）或 p223。
4. **日志噪声/截断**：p222/p223 中 `arl_learn: skip same_vport` 在 SFP 高频 trap 时逐包打印，刷屏且可能遮蔽 marker/其他日志；p224 改为每条首包打印一次，之后每 `2^20` 次打印（`M3_ARL_LEARN_SKIP_LOG_EVERY`）。PHY poll 打印由 `diag` 改为 `diag || link/speed/duplex/rc 发生变化`；`phy_scan skipped` 等既有护栏不变。
5. **BC/MC**：p223 已加 `bc_mc_to_cpu=1`（ingress-filter profile0 bits 21/22 trap）；本 p224 仅保持，未改配置逻辑，板测需确认实际 BC/MC rx 增长（若 bridge 仍 0，再查 profile 生效路径）。

### 9.2 p224 代码改动（`port/xrdp/xrdp_m3_probe_main.c`）
| 项 | 行号（p224） | 改动 |
|---|---|---|
| 版本 | `:112` | `m3-2027-01-01-p224`（加载行 `xrdp_m3: m3-2027-01-01-p224 loaded` 打印在 stage3） |
| `bridge_lan_only` 源码默认 | `:404-406` | `bool` 默认 **false（0，p222 兼容）**；`0`=按实际 bridge 成员（含 WAN vport1）；`1`=严格排除 WAN vport1（产品 overlay 配 1） |
| `sfp_arl_en` 参数 | `:410-412` | 新增 bool 默认 false（0444）；=1 时在 `init_flow_vport` 显式重放 vport0 lookup/miss/bridge_method 并 dump before/after |
| learn skip 日志限频 | `:1643`, `:8616-8619` | `M3_ARL_LEARN_SKIP_LOG_EVERY=(1u<<20)`；首包 + 每 1048576 次打印 |
| PHY poll 日志降噪 | `:10382-10410` | 仅 `diag` 或 link/speed/duplex/rc 变化时打印 poll 行；`phy_poll=0` 时 `phy_scan skipped` 保留 |
| vport0 显式配置 | `:9307-9346` | `sfp_dp && sfp_arl_en`：`xrdp_m3_dump_vport_cfg(0,"before-sfp-arl")` → `vport_cfg_entry_get/set`（sa/da enable=1、miss=TRAP，可由 `vport_sa/da_*` 覆盖）→ `bridge_and_vlan_lookup_method_set(0, bridge_method)` → 日志 `sfp_arl_en: vport0 ... rc=` → dump after |
| loaded 行 | `:16587-16589` | 追加 `sfp_arl_en=%d`（原字段顺序不变；仍为长行，dmesg 完整） |

未改 `xrdp_m3_netdev.c` / `xrdp_m3_sfp_dp.c`（p223 导出/notifier/流初始化已满足）。`p224_build.py` 以 `k618p223.elf` 为 base；`p224_overlay` 显式写 `bridge_lan_only=1`，`p224s_overlay` 另加 `sfp_bridge_hash=1 sfp_arl_en=1`。

### 9.3 构建产物（详见 `port/owrt-test/p224-build.txt`）
- 源码 `main.c` sha256 `c26e1be9a30d2af8adaedaece2c03ece50a79366a443dc8fc9110300b1297cb9`。
- `xrdp_m3_probe.p224.ko`：1,871,584 B，md5 `859c1502aa7e3212fa4bb82c21674606`，sha256 `9ff6aae48e6c1ae71e7d0b2a65bc39fe96c94981b3cda03d1328c7de20436b49`（未 strip 7,355,328 B sha256 `8654e155…eb37`；BUILD_RC=0，main.c warning=0，modpost 无 undefined）。
- `k618p224.elf`：43,425,800 B，md5 `7a0efe6bff879077e9b6e90b978640e5`，sha256 `d8d8384ded3101f831409e77322927a93c2e1a022e0a0c46bda10b3718642e8d`；raw=28,977,880 padded=28,978,176 slack=2,592,260；嵌入 ko 回读 sha 同上。
- `k618p224s.elf`：43,425,800 B，md5 `6819bca941cadb64ced82f86e67f6278`，sha256 `1156a13f6e4667e7fcea7409e435da0292dbac684d1df21f7bcf00e82cbd8f57`；raw/padded/slack 同上；嵌入 ko 回读 sha 同上。
- `k618p224.dtb`/`k618p224s.dtb`：7661 B，md5 `3e9ecab17c3cfdecfec12f151f0342bc`，sha256 `910816d4…b7929c5`（= p190/p223 DTB）。
- 已拷贝 `/mnt/c/tftproot/` 与路由器 `root@192.168.6.2:/tmp/tftp/`：`k618p224.elf`、`k618p224s.elf`、`k618p224.dtb`、`k618p224s.dtb`（sha256 核对一致）。

### 9.4 板测判据（p224 默认 / p224s）
- **p224 默认**（`bridge_lan_only=1 sfp_bridge_hash=0 sfp_arl_en=0`）：
  1. 启动：`dp3b loaded ... bridge_sync=1 lan_only=1 fdb_sync=1 sfp_bridge_hash=0 sfp_arl_en=0 bc_mc_to_cpu=1 version=m3-2027-01-01-p224`；`vport_cfg[0] sfp bridge hash/iso left untouched`；`bridge sync: members=0x25`（vport1 不含）；PHY poll 行不再每 100ms 刷屏；SFP 高频 trap 时 skip 日志仅首包+每 2^20 次。
  2. 多口（m3lan1/m3lan4）双向 ping/iPerf：首帧后 `arl_dump` 学到 SA；后续 `m3lan* rx`/IRQ36 不随流增长；若 BR-lan 内端口互转硬件直通正常。
  3. BC/MC/未知 DA：`rx(mc/bc)` 计数增长、端口均收到；ARP/ICMP/SSH/DHCP 正常。
  4. SFP（若 m3sfp0 插入且入 br-lan，默认 `sfp_bridge_hash=0`）：m3sfp0 RX 应恢复（相对 p222/p223）；注意 `bridge sync` 成员图不含 vport0 的 hash 覆盖，vport0 学习/转发行为与 p223 一致。
- **p224s**（`sfp_bridge_hash=1 sfp_arl_en=1`）：
  1. 启动：`sfp_arl_en: vport0 sa_en=1 da_en=1 sa_miss=1 da_miss=1(TRAP) bridge_method=0 rc=0`（或与 `vport_sa/da_*` 值一致）；`vport_cfg[0] after-sfp-arl` dump；`bridge hash add vport=0 iso=0x25`（具体依成员图，SFP 在 br-lan 时包含 vport0 与其他成员）；`bridge sync: members=0x25`（若 bridge_lan_only=1）或 `0x27`（若 0）且 `iso[0]` 非 0。
  2. 验证 vport0 bridge hash 是否令 **m3sfp0 RX 变 0**（p222 回归现象）：若是 → `sfp_bridge_hash=1` 与 SFP RX 相关，保持默认 0；若否且 SFP 双向单播经 ARL 直转（入口/出口 rx 不随流增长）→ 可开启产品 SFP 硬件直转。
  3. 对 SFP 侧发 5 帧已知单播后：`sfp_arl_en` 日志/`arl_dump` 与 `bridge hash` 回读一致，无 Oops。
- **回退**：p224 默认（`sfp_bridge_hash=0`）失败时回退到 `k618p223.elf`；需要完全 CPU 桥时用 `k618p222b.elf`（或 p224 overlay 设 `arl_learn=0 bridge_iso_map=0x3f`）。

### 9.5 未验证/风险
- p224/p224s 未上板（本轮只构建）；`sfp_arl_en` 块在 `init_flow_vport` 中执行，而 `sfp_dp_init` 在 stage3 随后仍会写同一组 vport0 字段（值相同），因此 p224s 的判据主要验证 `sfp_bridge_hash=1` 的 hash/iso 影响，而不是 vport0 cfg 缺失；若需要 vport0 cfg 的最终写者控制，需后续把 `sfp_dp_flow_vport_init` 改为 honor `sfp_arl_en`/开关。
- p224 源码 `bridge_lan_only` 默认 0 与 §8.3 文档及板测假设不同（overlay 仍为 1）；以 p224 overlay 为准。
- `bc_mc_to_cpu`、FDB 双向同步、station move/aging 均沿用 p223 逻辑，尚未见 p223 板测通过结论；p224 需随板测一并验证（本文件 §8.5 判据仍适用）。

### 9.6 p224l（产品默认，overlay=bridge_lan_only=0；仅 repack，无重编 ko）
Lead 裁定：**产品默认 `bridge_lan_only=0`**（WAN-RJ45 port0/m3lan0/vport1 在 PON 作 WAN 时当 LAN 用，台架 if14 即接在 port0/vport1；按实际 Linux bridge 成员向量转发）；`bridge_lan_only=1` 保留为严格隔离 WAN 的可选模式。因此：
- **p224**：严格测试模式（overlay `bridge_lan_only=1`）；
- **p224s**：严格模式 + `sfp_bridge_hash=1 sfp_arl_en=1`（SFP ARL 测试）；
- **p224l**：**产品默认**（overlay `bridge_lan_only=0`，其余同 p224；同一 p224 ko）。

`p224l_overlay/etc/modules.d/60-xrdp-m3` 936 B sha256 `0cbf6f11e5c59142f185c21d902fa88976e3dad91785005aac24385c7a2faf78`。用 `python3 port/owrt-test/p224_build.py p224l` 基于 `k618p223.elf` + p224 ko 生成（不重编 ko、不改 p224/p224s ELF）：
- `k618p224l.elf`：43,425,800 B，md5 `90c124f6045d2ad080fe5115baf77bd3`，sha256 `ed8135ceb09d2faeb7f46433d6e0aef76227d71d1347dfafe2be86b50a56dd07`；raw=28,977,944 padded=28,978,176 slack=2,592,260；嵌入 ko 回读 sha256 `9ff6aae4…436b49`（与 p224 ko 一致）。
- `k618p224l.dtb`：7661 B，md5 `3e9ecab17c3cfdecfec12f151f0342bc`，sha256 `910816d4…b7929c5`。
- 已拷 `/mnt/c/tftproot/` 与路由器 `root@192.168.6.2:/tmp/tftp/`（sha 核对一致）；构建记录 `port/owrt-test/p224l-build.txt`。

**p224l 判据**：冷启 `dp3b loaded ... lan_only=0 ...`，`br-lan` 含 m3lan0/m3lan1/m3lan4（+m3sfp0 若入桥）时 `bridge sync: members=0x27`（0x20=port4/vport5, 0x04=port1/vport2, 0x02=port0/vport1, 0x01=vport0），`iso[1]=0x25`、`iso[2]=0x25`、`iso[5]=0x25`、`iso[0]=0x26`（SFP 入桥后）等，WAN vport1 不再被剔除；if14(vport1)↔if20(vport2) 首帧 CPU 学习后应走硬件 ARL 直转（`m3lan0`/`m3lan1` rx 与 IRQ36 不随流增长）；需与 p224（严格 lan_only=1、vport1 iso=0）对照。


## 10. SFP vport0 经 CPU 而非硬件 ARL（C2 静态分析，2027-01-01）

对 p222s/p224 日志与源码的静态核对（未上板）：

1. **现象量化（p222s 手工 up+入桥，br-lan 含 m3sfp0）**
   - 双向 8s 压测：27→20 `m3sfp0 rx=724,770`、20→27 `m3lan1 rx=675,475`；`m2_reason full` 的 `total=1,402,956`（约等于双向 CPU RX 总数），但 `flow(r2)=0`、`unknown_sa(r16)=321`、`unknown_da=5`、`ip_flow_miss(r41)=0`：**1.4M 帧全部落入未打印的其它 reason**（`m2_fc` 实际逐行输出 `m2_reason[i]`，板测 grep 只保留了首行；最可能为 `udef_2/ic_trap2=58`，见下）。
   - `arl_dump` 已学到 `if27→vport0 (rel=236)`、`if20→vport2 (rel=696)`，`vport0 cfg sa_en=1 da_en=1 sa_miss=1 da_miss=1`（`sfp_dp_flow_vport_init` p222 起即写入），`vport0 bridge hash idx=4 iso=0x26`，`iso[2]=0x25` 已含 bit0(vport0)；**不是 SA/DA 未学习、不是 vport0 cfg 未配、不是隔离位缺失**。
   - 两方向都走 CPU，说明 **入口 vport0 不做 L2 查表、出口 vport0 也不能由 ARL 直转**；若仅 SA/DA miss，reason 应为 16/17，而 16/17 仅 326 帧。

2. **源码结论**
   - `port/xrdp/xrdp_m3_sfp_dp.c:741-780`：flow0→vport0，`rdd_rx_default_flow_cfg(0,16,&dctx)` 设 `action=host`；`trap_reason=rdpa_cpu_rx_reason_flow(2)` 写入 3-bit `RULE_BASED_CONTEXT_ENTRY.trap_reason`，在硬件/`rdpa_common.c:60-68` 中该字段对应 `ic_trapN`（2→`ic_trap2`→`rdpa_cpu_rx_reason_udef_2=58`），与“1.4M 帧不在 r2/16/17/41”吻合——即 **vport0 帧走的是 default-flow host trap，而不是 bridge L2 查表 miss trap**。
   - `rdd_rx_flow_cfg(0, FLOW_DEST_ETH_ID, 0, ...)` 与 LAN 五条流写法一致（`rdd_common.c:135`），flow0 确实把帧送入 CPU/vport0；问题不在 flow0 RX 映射。
   - stock 桥的成员/转发域是 LAN ports：`rdpa_port.c:362-363` 用 `RDPA_PORT_ALL_LAN` 生成 `fw_elig`，`rdpa_ports_to_rdd_egress_port_vector()`（`rdpa_rdd_map.c:81`）把 LAN `rdpa_if` 映到 vport1..5；PON/WAN0（vport0）不在这个 LAN DS bridge 域内。`rdd_rx_default_flow_cfg` 与 `RDD_VPORT_CFG[0]` 的 lookup 配置对 WAN0/PON 入口并不触发 DS bridge 的 ARL 查询；LAN→vport0 的 ARL DA 命中也没有可用的 DS→WAN0 出口（WAN0 出口是 US 侧 flow0→BBH_TX_WAN/US，M8 sfp_dp 的 US TX setup），因此退回 CPU。
   - 这与 `docs/plans/M8-hwaccel-recon-stock.md §7.4` 的提示一致：**vport0 是 EPON/WAN US 路径，不是 M1 的 LAN 硬件桥 DS 路径**；仅补 `vport0 bridge hash/iso`/`sfp_arl_en` 不能使它成为 LAN hardware-bridge 成员。

3. **建议**
   - **不要把“SFP 与 LAN 硬件 L2 直转”当作 p224/p222s 的阻塞项**；p222s 经 CPU 桥可正常通信，但 10G 下 CPU 开销高。
   - 板测验证（最小）：`cat /sys/kernel/debug/xrdp_m3/m2_fc | grep 'm2_reason\['` 确认是否 `m2_reason[58]=1.4M`；并在 SFP 注流时读 `vport_cfg[0]`/`bridge hash vport0` 回读。若确认 58，即可定论为 default-flow host trap。
   - C2 真正可行方向为 **US 侧硬件转发**（把 SFP/PON 当 WAN，用 NATC/IP-flow `e5` 路径做 L3/US 到 LAN，或改 SFP 走 XLMAC/某 LAN vport 的 DS 路径），需单独立项；不要把 vport0 当作 LAN bridge 成员继续调 iso/ARL。


## 11. p224 / p224s / p224l 板测结果（2027-01-01）

板测执行：board-b1；详表、日志与原始命令见 [M8-hwaccel-p224-results.md](M8-hwaccel-p224-results.md) 与 `M8-b1-results.md` §8.26。三组均 `uname 6.18.69`、cmdline `root=` 无 mmcblk、0 M3 Oops、零 eMMC、HA off W=0。

### 11.1 产品默认 `p224l`（`bridge_lan_only=0`）——LAN 硬件转发 PASS

| 流量 | 结果 | 路径 |
|---|---|---|
| if12→if20 | 1026.66 Mbps / 1,099,997 帧，host20 rx 976,576（88.8%，1G 出口限），idle 99.97%，IRQ36 +18，板 netdev≈0 | 硬件 |
| if20→if12 | 717.44 Mbps / 768,687 帧，host12 rx 768,691（100%），idle 99.97%，IRQ36 +9 | 硬件 |
| if12↔if20 双向 | 902.83 / 658.40 Mbps（1,612,196 / 1,175,716 帧），host 接收 1,433,976 / 1,175,732，idle 99.98% | 硬件 |
| **if14→if20** | **952.35 Mbps / 1,020,378 帧，host20 rx 1,020,382（100%），板 m3lan0 rx 仅 1,226 B/13 p（背景），idle 99.94%，IRQ36 +14** | **硬件（vport1 纳入成员）** |
| if14↔if20 双向 | 946.54 / 665.11 Mbps（1,690,245 / 1,187,695 帧），host20 rx 1,690,254、host14 rx 1,187,714，idle 100%，IRQ36 +22 | 硬件 |

- 对比 p224 严格模式（`lan_only=1`，vport1 被剔除）同对 if14→if20：935.34 Mbps、idle 93.5%、IRQ36 +46,635、板 netdev rx 288k 量级；双向 host 接收仅 6–8%。→ **`lan_only=0` 使 port0/vport1 成为真正的硬件桥成员，是产品默认必须**。
- `bridge sync members=0x27 iso=0x26/0x25/0x23/0/0/0x7`（SFP 入桥后；§9.6 文中 `iso[2]=0x25/iso[5]=0x25` 与公式不符，实测 0x23/0x7 正确）。
- FDB `sync_ok=True`、ARL 4 项与 `brctl showmacs` 一致；station move 完整通过（`move_rc=0`、ARL mid A7 vport2 / A6 vport5、`restore_rc=0/restored_verified=True`、host MAC/IP 恢复）；未知 DA 2 帧 `unk_da+2` 后 known 5 帧硬件直转；BC/MC 4 组（if12/if20 各发广播/组播 10 帧）对端均收到、ARL mc/bc/unk 增量、IRQ36 +16~30，硬件泛洪路径成立；mgmt host↔board 四 NIC + SSH 全通。
- SFP：`lan_only=0, flags=0` **可通但经 CPU 桥**：27→20 996.63 Mbps/711,876 帧，host20 rx 655,931（92.1%，1G 限），m3sfp0 rx 711,887、m3lan1 tx 711,901，idle 90.46%，IRQ36 +27,470；20→27 945.58 Mbps/675,415 帧，host27 rx 675,426（100%），idle 89.25%，IRQ36 +27,273。与 §10 的 vport0=default-flow host trap 结论一致（未读 `m2_reason[58]`，但 8 s 即 IRQ+27k 的 CPU 拷贝特征明确）。

### 11.2 p224 严格模式（`lan_only=1, flags=0`）与 p224s（`+sfp_bridge_hash=1 sfp_arl_en=1`）

- p224：if12↔if20 硬件（989.67/604.74 Mbps、双向 839.81/699.62），if14↔if20 为 CPU（935.34 Mbps、idle 93.5%、双向 host 接收 6–8%）；**SFP 失败**：27→20 / 20→27 发送 799,725 / 678,826 帧，host 接收 0，m3sfp0 rx 测试增量 0；host ping 板 27 丢 66%、板→host if27/if20 100% loss。
- p224s：**SFP 可通（经 CPU）**：27→20 1068.40 Mbps/763,145 帧，host20 rx 681,200（89.3%，1G 限），m3sfp0 rx 763,149、m3lan1 tx 763,170，idle 89.16%，IRQ36 +27,712；20→27 949.66 Mbps/678,329 帧，host27 rx 678,329（100%），idle 88.22%，IRQ36 +27,682；mgmt/FDB sync 通过。
- **SFP 与两开关存在交互**：p224(1,0) 失败、p224s(1,1) 通、p224l(0,0) 通；`bridge_lan_only=0 + sfp flags=1` 的组合未测。建议 dp3b 单旋钮 A/B，并在 p224 默认失败态读 `m2_reason[58]` / 全 64 reason，定论是否 `lan_only=1` 阻断 SFP 入桥/default-flow。**C 路线下 SFP 只能承诺 CPU 桥可通，10G CPU 开销（~89% idle、IRQ+27k/8s）不可产品化；硬件直转不要继续在 vport0 上调 iso/ARL，需另立 US 侧方案。**

### 11.3 严格模式 FDB 事件风暴（新发现，需修）

- p224（lan_only=1）虽然 ARL `members=0x25` 排除了 vport1，但 Linux br-lan 仍包含 `m3lan0`（port0/vport1）。桥 FDB 事件反复触发：
  - `bridge_fdb: skip add nonmember mac=... vport=1`（p224 日志 77 次；p224s 3 次；p224l 0 次）；
  - `ARL add: tag=fdb ... op=modify/add` 刷屏（p224 477 次；p224s 6 次；p224l 25 次）。
- 后果：128KB dmesg 环被刷满（淹没 boot marker/诊断）；ARL 条目被不断刷新，p224 aging 480 s `kept=3 removed=0`（`removed_seen=False`）很可能由此+背景流量造成；p224 if14↔if20 只能走 CPU。
- 建议：若保留严格模式，严格模式不应把 `m3lan0` 留在 br-lan（改用独立 WAN netdev），或驱动对非成员 vport 的 FDB 事件去重/限速且不刷新 ARL；产品默认用 p224l（`lan_only=0`）无此风暴。

### 11.4 结论与下一步

1. **建议产品默认 p224l（`bridge_lan_only=0`）**：LAN 三对+双向硬件直转、WAN-RJ45 port0 纳入、FDB/move/未知 DA/BC/MC/mgmt 通过；aging 已在 p224l 干净环境复测通过（tick2 622.57s `removed idx=236 aged_removed=1`、tick4 1226.72s `removed idx=572 aged_removed=2`，重学正常；详见 §13.3）。
2. **SFP**：p224l 可通但 CPU 路径；SFP 失败原因在 p224(1,0) 与 p224s(1,1)/p224l(0,0) 间未定论，补 `lan_only=0+flags=1` 与 `m2_reason[58]` 实测；硬件直转另立项。
3. **严格模式 FDB 风暴**需修复/加开关；否则严格模式仅作调试隔离用。
4. 仪表/脚本注意：板端无 `bridge` 命令（仅 `brctl showmacs` 可对照）；`p222_move.ps1` 变量冲突已修；p224 默认首测 mcbc/unknown 全 0 为旧脚本口径（p224l 已用修正脚本）。


## 12. p225：SFP 单旋钮 A/B repack 与严格模式 FDB 非成员风暴修复（2027-01-01）

### 12.1 SFP 单旋钮 A/B（复用 p224 ko，不重编 ko）

以 p224l overlay（`bridge_lan_only=0`）为基准，只改 `sfp_bridge_hash` / `sfp_arl_en` 两个参数，用 `p225_build.py` 的 repack 路径（base `k618p223.elf` + p224 stripped ko `9ff6aae4…436b49`）输出：

| 镜像 | overlay 与 p224l 差异 | overlay sha256 | ELF md5 / sha256 |
|---|---|---|---|
| `k618p225h.elf` | `sfp_bridge_hash=1`, `sfp_arl_en=0`, `lan_only=0` | `e0420709…822399a0` | `33c5ba2aa92a2e9847969aec477b796b` / `422cf1b1…842ab5cda` |
| `k618p225a.elf` | `sfp_bridge_hash=0`, `sfp_arl_en=1`, `lan_only=0` | `aaeb1408…351778d6` | `d52ac7a136db2e03082a47b953067c80` / `28e78f01…ae8c0cdeb8` |

- 回读证明：`p225h_overlay` 仅把 p224l overlay 的 `sfp_bridge_hash=0` 改为 `1`；`p225a_overlay` 仅把 `sfp_arl_en=0` 改为 `1`；其余 936 B 内容逐字节一致（`p225_build.py` 强制校验）。
- 两个 ELF 嵌入的均仍是 p224 ko（sha256 `9ff6aae48e6c1ae71e7d0b2a65bc39fe96c94981b3cda03d1328c7de20436b49`，回读一致）。

### 12.2 严格模式 FDB 非成员风暴修复（p225 ko，版本 `m3-2027-01-01-p225`）

**根因（p224 源码 + 板测日志 `p224-aging-dmesg-*.txt`）**
- `bridge_fdb_apply()` 只在 **add** 分支判 `member`；**delete** 分支不判成员，`vport=1`（strict `lan_only=1` 时非 ARL 成员）的 `del vport=1` 仍调用 `remove_key`，把 vport2 刚建的 ARL 项删掉；随后 vport2 的 add 再重加，形成 `del vport2 / skip add vport1 / del vport1 / add vport2` 循环（p224 日志 `ARL add tag=fdb` 477 次、`skip add nonmember` 77 次）。
- switchdev 原子 notifier 对所有属于本驱动的 netdev 事件无成员过滤地入队，队满/重复加重 worker 压力；`xrdp_m3_arl_write()` 在 FDB 路径每事件打 `ARL add tag=fdb`；FDB add/del 汇总日志按 `n<=16 || 0==n%64` 打印。

**修复（仅 `port/xrdp/xrdp_m3_probe_main.c`）**
1. 新增原子计数 `g_fdb_skip_nonmember`（`main.c:1904` 附近），在 `arl_dump` 与 `DIAG ARL cfg` 的 `c1(...)` 内追加 `fdb_skip_nonmember=%d`（位于 `skip_unbridged=%d` 之后，原有字段顺序不变）。
2. `xrdp_m3_bridge_switchdev_event()`：解析出 `vport` 后先 `xrdp_m3_arl_vport_bridged(vport)` 判定（融合 `bridge_lan_only` 与动态 `g_bridge_members`）；非成员直接 `atomic_inc(&g_fdb_skip_nonmember)` 返回，不入队。
3. `xrdp_m3_bridge_fdb_apply()` 重写：`member = xrdp_m3_arl_vport_bridged(ev->vport)`；add/del 统一计数 `g_fdb_ev_add/del`；**非成员 add 与 del 均在进入 `g_arl_mtx` 前直接跳过并累加 `fdb_skip_nonmember`**，不再打印每条 skip 日志、不再触碰 ARL/pin。
4. FDB 同步路径的 `xrdp_m3_arl_write(..., log=false, ...)`，避免每事件 `ARL add tag=fdb` 刷屏（保留 tag 供其他路径/文档）；`bridge_fdb: add` 日志限为 `n<=8 || n%1024==0`；`bridge_fdb: del` 仅记录错误（成功删除/ENOENT 不再逐条打印，删除数见 `ev_del`）；pin 满/kernel 侧告警仍保留。
5. 沿用已有 `xrdp_m3_arl_vport_bridged`、`g_arl_mtx`、pinned/FDB 队列与老化逻辑；严格模式仍可回退：`bridge_lan_only=0`（默认），或关闭 `arl_fdb_sync=0` / `arl_learn=0`。

**参数语义（p225 未改默认值，overlay 显式设置）**
- `arl_learn=1`、`arl_age_sec=300`、`bridge_iso_map=0x3f`、`arl_bridge_sync=1`、`arl_fdb_sync=1`、`bc_mc_to_cpu=1` 同 p224。
- `bridge_lan_only=0`（产品默认）：桥成员=实际加入同一 bridge 的所有 m3 vport（含 WAN-RJ45 port0/vport1；`iso` 为该 bridge 其它成员位图）。
- `bridge_lan_only=1`（严格可选）：强制从桥成员/隔离图中剔除 vport1；此刻 br-lan 若仍含 m3lan0，其 FDB 事件按上项被计数跳过，不再刷 ARL/日志。

### 12.3 构建产物（新增 p225 ko）

- 源码：`port/xrdp/xrdp_m3_probe_main.c` sha256 `a2b77d3857b5b8bd55f0949aeb331f3cfdfdb41bf663d6a0f853184a73a1b545`（`m3-2027-01-01-p225`）。
- 编译：`BUILD_RC=0`、`main.c warning=0`、`modpost undefined=0`（`port/owrt-test/logs/p225-m3-build.log`）；`nm -u` 162（与 p224 同类）。
- 未 strip：`port/xrdp/m3-build/xrdp_m3_probe.ko` 7,355,424 B md5 `332ca1545f5a4cc6060f385e7303b335` sha256 `1e452ef3…960de145`。
- stripped：`port/xrdp/xrdp_m3_probe.p225.ko` 1,871,296 B md5 `31f88272…4094ce0` sha256 `89366d7b77ba9c05311201420cbab8c8135c6b3e95e997aadaa8c07036d582de`。

| 镜像（base `k618p223.elf`） | overlay | ELF 大小 | ELF md5 | ELF sha256 | raw/padded/slack | 嵌入 ko |
|---|---|---|---|---|---|---|
| `k618p225.elf`（默认，新 ko） | `p225_overlay`（=p224l，字节一致） | 43,425,800 | `36c38392fa8b678a6176d15fbb1e5ed1` | `2cd10262cddb2592f3575987e5272c9805935db46216fc6d78446e92b678c9b1` | 28,977,656 / 28,977,664 / 2,592,772 | p225 `89366d7b…` 回读一致 |
| `k618p225s.elf`（严格，新 ko） | `p225s_overlay`（=p224s，字节一致） | 43,425,800 | `ef25b0094953fe2c9be576e4be22521a` | `98abb47f0201c10738a34f1c1146c3cc31c40ec255140dfea1f4366a14236fb6` | 28,977,592 / 28,977,664 / 2,592,772 | p225 `89366d7b…` 回读一致 |
| `k618p225h.elf`（SFP A/B，p224 ko） | `p225h_overlay`（p224l 仅 `sfp_bridge_hash=1`） | 43,425,800 | `33c5ba2aa92a2e9847969aec477b796b` | `422cf1b1d81593571c53603f46455934462a77f7edd27f96d2b1489842ab5cda` | 28,977,944 / 28,978,176 / 2,592,260 | p224 `9ff6aae4…` 回读一致 |
| `k618p225a.elf`（SFP A/B，p224 ko） | `p225a_overlay`（p224l 仅 `sfp_arl_en=1`） | 43,425,800 | `d52ac7a136db2e03082a47b953067c80` | `28e78f01f41f4fc4686a54b94ff570c796ce8319def44c0400c1a0ae8c0cdeb8` | 28,977,944 / 28,978,176 / 2,592,260 | p224 `9ff6aae4…` 回读一致 |

- DTB（四镜像共用）：`k618p225*.dtb` 7661 B md5 `3e9ecab17c3cfdecfec12f151f0342bc` sha256 `910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5`（= k618p223/p190 dtb）。
- 构建脚本：`port/owrt-test/p225_build.py`（log `port/owrt-test/logs/p225-build.log`，RC=0）；构建记录 `port/owrt-test/p225-build.txt`；产物已拷 `/mnt/c/tftproot/` 与 `root@192.168.6.2:/tmp/tftp/`，sha256 核对一致。
- 未改动 p224/p224s/p224l ELF 与 p224 ko；未 commit。

### 12.4 建议 board-b1 判据

1. **SFP A/B（`p225h` vs `p225a`，p224 ko、lan_only=0）**
   - 先确认 `dp3b loaded ...` 含 `bridge_lan_only=0`、`sfp_bridge_hash`/`sfp_arl_en` 对应值；`bridge sync members=0x27`（br-lan 含 m3lan0/1/4+sfp0 时），`iso[0]` 应随 `sfp_bridge_hash` 变化：h 时 vport0 参与 hash/iso；a 时仅 `sfp_arl_en`。
   - SFP 注流期间看 `m3sfp0 rx` vs `m3lan1 tx`：若某单旋钮使 SFP 帧不再上 CPU/改由硬件路径，记录 `m2_reason` 直方图（`m2_reason[58]` 是否变化）、`m3sfp0 rx` 与 `IRQ36` 增量；两镜像互相对照可判定 `sfp_bridge_hash` 与 `sfp_arl_en` 各自作用。若均仍走 CPU，与 §10 结论一致（vport0 属 PON/US 路径，非 LAN DS bridge）。
2. **严格模式风暴（`p225s`，新 ko、`bridge_lan_only=1`）**
   - 冷启后跑 p224 同款 if14↔if20/if12↔if20 流量并保持 br-lan 含 `m3lan0`；检查 `dmesg | grep -c 'skip add nonmember'` 应 **0**（该日志已移除）；`grep -c 'ARL add:.*tag=fdb'` 应 **0**（FDB 路径不再逐条打印）；`grep -c 'bridge_fdb:'` 应显著低于 p224（仅前 8 条/每 1024 条及错误）。
   - `cat /sys/kernel/debug/xrdp_m3/arl_dump` 的 cfg 行 `c1(...)` 应出现 `fdb_skip_nonmember=<N>` 且 N 随 if14 流量增长；`pin_skip` 不再把非成员计入（现仅 pinned/表满跳过）。
   - 观察 480s 老化：dmesg 应能正常出现 `arl_age`/`aged` 日志且未被 FDB 刷屏淹没，`age(ticks=.. removed=..)` 推进；`dmesg` 环保持 boot marker 可见。
   - 回退验证：以 `p225_overlay`（`bridge_lan_only=0`）跑同镜像，确认 restore LAN 直转与 p224l 行为一致（`members=0x27`、iso 含 vport1、`fdb_skip_nonmember` 不增长）。
3. **回归**：p225（默认）应等价 p224l 的功能行为，且 `fdb_skip_nonmember=0`；0 Oops，HA off 流程不变。


## 13. p225 板测结论、p225s 异常根因与 p226 修复（2027-01-01）

### 13.1 p225 板测摘要（详见 `M8-hwaccel-p225-results.md`）
- **p225h/p225a（SFP 单旋钮 A/B，lan_only=0，p224 ko）**：SFP 仍全程走 CPU（`r58 +30~36`、`m3sfp0 rx/tx` 增长、IRQ36 +33~50），两旋钮均未使 SFP 走硬件直转；与 §10 vport0 属 EPON/US 路径结论一致。
- **p225 默认（=p224l 功能，p225 ko）**：LAN 硬件直转正常（eq-14-20/eq-12-20 CPU idle 99.93–100%，IRQ36 +20/+28），SFP 走 CPU；`fdb_skip_nonmember=0`；FDB/ARL `sync_ok=True`；0 Oops。
- **p225s 严格模式（lan_only=1, hash=1, arl=1）**：FDB 非成员风暴修复生效（`fdb_skip_nonmember` 1→2482，dmesg 仅 9 条 bridge_fdb，无按帧刷屏）；if14↔if20 因 vport1 非成员按设计走 CPU 桥；但 **perf（if14 CPU 桥）后再测 SFP 27↔20 时，发送 779,191/677,507 帧，host dstRx=0、m3sfp0 无增量、IRQ36=0，随后 host/板 ping 全失败**。
- **p225s2（同镜像干净冷启直接跑 sfp-ab）**：SFP 小流量正常上 CPU（`r58 +37/+41`），确认不是镜像/SFP 链路静态故障。

### 13.2 p225s 异常根因：C overlay 未启用 `recycle_rings=1`
- 核对 `p225`/`p225s`/`p225h`/`p225a` overlay 与板端参数：**全部 `recycle_rings=0 ring34=-1(active=0)`**；`p225s` dmesg 同样 `recycle_rings=0 ring34=-1(active=0)`。
- p225s 先跑 perf：if14 CPU 桥 ~1.7M 帧（`m3lan0 rx 959,680`、双向 ~1.7M CPU RX），随后 CPU 侧投递完全停止（所有 m3 口/SFP 计数 0、IRQ36 不再增长、host/board ping 失败），无 Oops；这是 **p192/p194 同类现象**：`recycle_rings=0` 时未创建 ring17/18 与 feed/recycle kthread，持续大流量 CPU RX 最终耗尽/卡死 feed 回收路径；`p194` 已实证 `recycle_rings=1 ring34=0` 连续 10 分钟稳定（`M8-hwaccel-p194-results.md` §7）。
- 影响面：**不是 `bridge_lan_only=1` 专属**。所有 C overlay（含 p225 产品默认、p222/p224）都遗漏了 `recycle_rings=1`。轻量管理/短流不触发；一旦出现**持续 CPU-path 流量**（SFP CPU 桥、未知 DA/BC-MC 风暴、WAN 回退、管理洪泛）均有同样 RX 停摆风险。p225 默认因 LAN 直转把 CPU RX 降到近零，测试中未暴露；不能据此认为安全。
- 次生现象：p225s storm 中仍有成员 vport2 的 FDB add/ARL 反复重建（`learned=1143`）与 `bridge_fdb add` 1024 边界日志，属严格模式+台架 host MAC 迁移/FDB flapping 的控制面抖动，不是本次 RX 停摆根因；产品默认 `lan_only=0` 下 `fdb_skip_nonmember=0`、`sync_ok=True`。建议后续在严格/故障场景增加 FDB 事件去重与速率限制（非 p226 阻塞项）。

### 13.3 aging 结果核对
- **p224l 300s aging 通过**（`logs/p224l-aging-postcheck-dmesg_tail.txt` / `p224l-aging-post-client.out`）：tick1（320.48s）`scanned=5 kept=5 removed=0`；tick2（622.57s）`removed idx=236 mac=00:16:31:f0:79:8d aged_removed=1`、`kept=4 removed=1`；tick4（1226.72s）`removed idx=572 aged_removed=2`。删除后重学（752.9s `bridge_fdb add`）正常，0 错误。
- **p225 / p225s**：aging worker 正常运行（tick1/2/3/4，kept=3/4，removed=0），因条目持续被命中/学习或非干净静默窗未产生删除；p224 严格模式 aging `removed=0` 受 FDB 风暴刷新污染，不能作为 aging 失效证据。结论：aging 机制正常，p224l 已证明 300s 两轮过期删除。

### 13.4 p226 修复镜像（不重编 ko，仅 overlay 增加 `recycle_rings=1 ring34=0`）
- 沿用 p225 stripped ko（sha256 `89366d7b77ba9c05311201420cbab8c8135c6b3e95e997aadaa8c07036d582de`，无代码变更）；base `k618p223.elf`（sha256 `c8470105…a910ffa4`）、DTB sha256 `910816d4…0b7929c5`。
- `p226_overlay` = `p225_overlay` 仅在 `sfp_dp_diag=1` 后增加 `recycle_rings=1 ring34=0`（产品默认 `bridge_lan_only=0`）。
- `p226s_overlay` = `p225s_overlay` 仅同样增加 `recycle_rings=1 ring34=0`（严格 `bridge_lan_only=1` + `sfp_bridge_hash=1 sfp_arl_en=1`）。
- 构建脚本 `port/owrt-test/p226_build.py`；构建记录 `port/owrt-test/p226-build.txt`；日志 `port/owrt-test/p226-build.log`。

| 镜像 | overlay sha256 | ELF md5 | ELF sha256 | raw/padded/slack |
|---|---|---|---|---|
| `k618p226.elf` | `0b21e78f…d7fa6f` | `8a8b390082b49012fead98a1ab2ae122` | `f06e3ccca9d08d4698f80a9702c0c09061c894b0dc3540eade4bfc343ee7af0c` | 28,977,684 / 28,978,176 / 2,592,260 |
| `k618p226s.elf` | `4824bdac…ee60b7` | `91b3f9974a94f78e5b19bb3ec9f8c2f3` | `22277a8f5b206bac60eec1a2e3f8520c4d6d47a2b9bc3339b18ada71fcdc7d9f` | 28,977,616 / 28,977,664 / 2,592,772 |

- 两镜像 ELF 均 43,425,800 B；DTB `k618p226*.dtb` 7661 B md5 `3e9ecab17c3cfdecfec12f151f0342bc` sha256 `910816d4…0b7929c5`；嵌入 p225 ko 回读 sha 一致；所有其它 cptio 条目逐字节未变。已拷 `/mnt/c/tftproot/` 与 `root@192.168.6.2:/tmp/tftp/` 并核对 sha256。

### 13.5 建议板测判据（p226 / p226s）
1. **配置生效**：冷启 `dp3b loaded ...` 与 `/sys/module/xrdp_m3_probe/parameters/recycle_rings=1`、`ring34=0`；`dmesg | grep -E "recycle|feed"` 出现 ring17/18、feed/recycle kthread 启动与 `tx: ring34 ... active=0`；`DIAG recycle summary` 可见 rec17/rec18 created=1。
2. **p225s 复现与修复**：p226s 冷启 → 先跑同样 perf（if14 CPU 桥 → if12/if20 硬桥）~1.7M 帧 → 继续 SFP 27↔20 30 帧/再高流量：修复判据为 SFP 帧重新出现在 `m3sfp0` rx / IRQ36 增长 / host dstRx>0，且 host/板 ping 仍通；最好加跑 ≥10 min CPU 桥持续流量并确认 RX 不停。
3. **产品回归 p226**：LAN 硬件直转 / 未知 DA / BC-MC / 管理 SSH-ICMP / aging / FDB sync 与 p225 默认等价；SFP 仍走 CPU 但持续流量下不再 RX 停摆。
4. **回退**：`p226` 与 p225 仅差 overlay 两参数；如需对照回退到 `p225.elf`/`p225s.elf`（但无 recycle kthread），或 `recycle_rings=0` 覆盖。
5. 0 Oops；HA off；无 eMMC 写入。
