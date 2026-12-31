# M8 PH3 + ND1 Stage B 实现说明（TAG p171）

日期：2026-12-26
基础：p155（`tx_port=1` 行为、`p155_run.py` P1..P5 参数基线）；设计依据：`port/xrdp/analysis/m8-netdev-design.md`（§2 PH3、§3 ND1、§5 分阶段、§6 风险、§7 红线）。
产物：`port/owrt-test/k618p171.elf`、`k618p171.dtb`、`p171_run.py`、`p171-build.txt`、本文件。
所有新增参数默认值均使 p152/p155 的代码路径逐项不变（见 §5）。本镜像**未上板**，以下"已验证"均指编译/静态检查层面。

## 1. 目标与范围

1. **PH3 / Stage A**：去掉 TX 只认 LAN1（lport0/port0/q186 写死）的限制，改为 per-lport TX 状态（`txp[port]`）；`tx_port=1|2|3` 选择 legacy `tx_test`/`tx_auto_reply` 使用的 lport；`tx_setup` 由 `tx_auto_reply || tx_test>0 || netdev_mode` 门控；`netdev_mode=1` 时为 mask 内所有 LAN lport 建 TX 状态；`first_level_q`/`wan_flow_source_port` 按 port 设置；`diag=1` 且 `lport_ports==0` 时跳过 `phy_scan`（修 p157a Oops）。
2. **ND1 / Stage B**：新增 `xrdp_m3_netdev.c/.h`，每 lport 一个单队列 `m3lanN` netdev（默认 `m3lan1`=LAN1），共享 NAPI（`rx_mode=0` kthread + `netif_rx` 回退；`rx_mode=1` NAPI + `netif_receive_skb`）；`netdev_mode=1` 强制关 `tx_auto_reply`/`tx_test` 测试回环，RX 分发由 main 的 kthread/NAPI 交给 netdev，TX 由 `start_xmit` → `xrdp_m3_tx_frame_port(lport, ...)`。
3. `tx_frame` 缓冲 512→1522（FPM 2K buffer，p152 日志已证）；netdev 侧短帧补 60（`skb_put_padto(ETH_ZLEN)`）。
4. MAC：`kerSysGetMacAddress(buf, ulId)`（lport1 ulId `{0,4,3,2}`），`nd_mac` 可覆盖 lport1，失败时打印并回退为固定本地管理 MAC；`ndo_get_stats64` 映射现有计数；carrier 初始 off，依赖 PHY watcher 异步 `link_update` 回调（p153 中 link up 晚于 stage3 0.58 s，仅在注册时判定不够，故注册时按当前值设置并持续接受 watcher 通知）。
5. 退出顺序：所有 IRQ（rec17/18、feed、ring34、ring0）先 `free_irq`，再 `xrdp_m3_netdev_exit()`（unregister netdev、停 NAPI/销毁、释放私有数据），再 `xrdp_m3_arl_cleanup_tracked()`，最后打印 unloaded 摘要。

## 2. 参数表

| 参数 | 默认 | 取值 | 说明 |
|---|---|---|---|
| `tx_port` | 1 | 0..3（0=旧映射默认；1=LAN1/lport1/vport2，2=LAN2/lport2/vport3，3=LAN3/lport3/vport4） | 由 `tx_parse_params()` 映射；legacy 路径使用该 lport 的 q/flow；启动日志原有 `tx_port=` 字段不变 |
| `netdev_mode` | 0 | 0/1 | 1 时必须 `stage=3` 且 `lport_ports!=0` 且 `nd_lport_mask` 与 `lport_ports & 0x0e` 有交集；强制 `tx_auto_reply=0 tx_test=0` |
| `nd_lport_mask` | 0x2 | 0x2/0x4/0x8/组合（仅 bit1..3） | 暴露为 netdev 的 LAN lport 位图；bit0(SFP/WAN) 不允许 |
| `rx_mode` | 0 | 0/1 | 0=kthread 线程处理 + `netif_rx`（回退）；1=硬中断 `request_irq` + snapshot NAPI `netif_receive_skb` |
| `napi_budget` | 64 | 1..256 | 每个 NAPI poll 最多处理的包数 |
| `nd_mac` | "" | `aa:bb:cc:dd:ee:ff` | 仅覆盖 lport1 的 MAC；空则 `kerSysGetMacAddress`，失败回退 |
| `nd_name` | "m3lan" | 非空且 `nd_name + <lport>` ≤ IFNAMSIZ | 接口名前缀，lport N → `<nd_name>N` |

校验入口：`xrdp_m3_netdev_validate_params()`（xrdp_m3_netdev.c:160），在 `init` 参数解析后、`netdev_mode` 强制关回环之前调用（main.c:10033）；不合法时 `return -EINVAL`，加载失败并打印原因。

## 3. main.c 改动（`port/xrdp/xrdp_m3_probe_main.c`）

| 行号 | 改动 |
|---|---|
| 96 | `#include "xrdp_m3_netdev.h"` |
| 98 | `XRD_M3_VERSION "m3-2026-12-26-p171"` |
| 215 附近 | `tx_auto_reply`/`tx_test` 在 netdev_mode=1 时于 9828 被强制清零 |
| 707 | `XRD_TX_FRAME_MAX 512 → 1522`；`XRD_TX_FRAME_MIN` 保持原值 |
| 1277 | `struct xrdp_m3_tx_port txp[XRD_LPORT_PORT_NUM]`（port/qm_q/ready/sent/errors） |
| 1988–2036 | `xrdp_m3_tx_frame_port(port, frame, len)`：检查 `txp[port].ready`，`desc.first_level_q = txp[port].qm_q`，`desc.wan_flow_source_port = (u8)(port + 1)`，逐 port 统计 |
| 2040 | `tx_frame()` 包装为 `xrdp_m3_tx_frame_port(tx.port, ...)`，legacy 日志保持逐字不变 |
| 2043–2109 | `xrdp_m3_tx_port_setup_one(port)`：每 lport DS queue `qbase+port`、flow enable `port+1`、scheduler/queue 配置、回读校验，成功置 `txp[port].ready`；仅当 `port==tx.port` 时同步 legacy `tx.qm_q/tx.ready` |
| 2111–2137 | `xrdp_m3_tx_setup()`：netdev_mode=0 仍只 setup `tx_port` 单口；netdev_mode=1 循环 `nd_lport_mask & lport_ports & 0x0e` 建全部 LAN 口 TX 状态，打印 `tx: netdev setup mask=... ready_mask=...` |
| 2311 / 2378 | 硬中断 handler 先 `xrdp_m3_netdev_napi_schedule(ring)`：成功则 ack 后返回 `IRQ_HANDLED`，否则保持原 `IRQ_WAKE_THREAD` |
| 2337–2341 / 2410–2414 | kthread RX handler：`xrdp_m3_netdev_enabled()` 时调用 `xrdp_m3_netdev_rx_one(ring,&info,false)` 并 `continue`，不再走 legacy dump/auto-reply/ARL/recycle（recycle 由 netdev 负责） |
| 4203–4213 / 4242–4249 | `netdev_mode && rx_mode==1` 时 `request_irq(irq, xrdp_m3_irq_hard, IRQF_SHARED, ...)`；否则维持 `request_threaded_irq` |
| 4747/4753/4768/4947/4949 | PHY watcher/lport_bringup 的 link up/down/fail/timeout → `xrdp_m3_netdev_link_update(port, up)` |
| 6131–6136 | `xrdp_m3_diag_phy_scan()`：`if (!lport_ports) { pr_warn("xrdp_m3: diag: phy_scan skipped (lport_ports=0, no lport handles)\n"); return; }` |
| 9466 | `if (tx_auto_reply || tx_test > 0 || netdev_mode) { rc = xrdp_m3_tx_setup(); ... }` |
| 9524–9530 | Stage3 末（`LPORT OK` 后）`if (netdev_mode) { int nrc = xrdp_m3_netdev_init(); ... }`，失败记录 `stage=3 netdev_init failed rc=...` 并按既有错误路径收敛 |
| 9594–9662 | 供 netdev.c 调用的 main 侧钩子：`ring_active`、`lport_ports_get`、`lport_ready`、`tx_port_ready`、`src_mac_get`、`arl_hook`（复用 `arl_learn`/`xrdp_m3_arl_learn_rx`）、`rx_count`（维护 `m3_rx_packets`/ring34 计数及 dump_limit 打印）、`rx_err`、`isr_ack` |
| 9828–9834 | `netdev_mode=1` 时在 `tx_parse_params()` 前强制 `tx_auto_reply=false; tx_test=0`（打印 was 值） |
| 9835–9854 | loaded 日志追加 `netdev_mode= nd_lport_mask= rx_mode= napi_budget= nd_mac= nd_name=`（原有字段顺序不变） |
| 10033–10050 | `xrdp_m3_netdev_validate_params()`；netdev_mode 要求 stage=3、lport_ports!=0、LAN 交集非空 |
| 10229 | exit 中调用 `xrdp_m3_netdev_exit()`（位于全部 `free_irq` 之后、ARL cleanup 之前） |

## 4. 新增文件

### 4.1 `port/xrdp/xrdp_m3_netdev.h`
导出：`xrdp_m3_netdev_validate_params`、`enabled`、`napi_mode`、`link_update`、`napi_schedule`、`rx_one`、`init`、`exit`；模块参数 extern 声明。

### 4.2 `port/xrdp/xrdp_m3_netdev.c`
| 行号 | 函数/对象 | 说明 |
|---|---|---|
| 62–82 | `module_param` | 见 §2 参数表 |
| 160 | `xrdp_m3_netdev_validate_params` | `nd_lport_mask` 仅允许 0x0e 非空子集；`rx_mode∈{0,1}`；`napi_budget∈[1,256]`；`nd_name` 非空且长度合法；`nd_mac` 格式校验（空允许） |
| 194/199 | `enabled`/`napi_mode` | `enabled = netdev_mode && nd_init_done`；`napi_mode = netdev_mode && rx_mode==1` |
| 204 | `port_from_vport` | vport → lport：`vport 2/4/6/8 ↔ port 1/2/3/4`（按设计 §3 与 p153 日志）；只接受 LAN lport1..3 |
| 212 | `link_update` | 记录 `nd_link_up[port]`；若对应 netdev 已 open，则 `netif_carrier_on/off`（对 watcher 早/晚到均安全） |
| 247/279 | `nd_open`/`nd_stop` | 校验 lport ready；首个 open 时 enable 全部共享 NAPI，末个 stop 时 disable；carrier 按当前 `link_up`；打印 `netdev: open/stop` |
| 296–351 | `nd_start_xmit` | 拒绝 `CHECKSUM_PARTIAL`（drop）；TX lport 未 ready → drop；`skb_linearize`；len>1522 drop；`skb_put_padto(skb, 60)` 补短帧（失败时 skb 已由 kernel 释放，不再 free）；`spin_lock_bh` 后调 `xrdp_m3_tx_frame_port(lport, skb->data, skb->len)`；统计 tx_packets/bytes/errors/dropped；始终返回 `NETDEV_TX_OK` |
| 353 | `nd_change_mtu` | 允许 68..1500（硬件 `mtu_size` 不动，MTU 只约束协议栈交给 start_xmit 的长度） |
| 366–373 | `net_device_ops` | `ndo_open/stop/start_xmit/get_stats64/change_mtu/validate_addr` |
| 375 | `nd_napi_poll` | 每 poll 调用 `xrdp_m3_netdev_rx_one(ring,&info,true)`，最多 `napi_budget` 个；完成按既有 ring 语义 `isr_ack` 并 `napi_complete_done` |
| 403 | `napi_schedule` | `napi_mode && nd_napi_ready` 时按 ring_id 找共享 NAPI，`napi_schedule_prep` + `__napi_schedule`；返回是否接管中断 |
| 421 | `rx_one` | 读取 ring 描述符；vport→lport；仅分发到 `nd_lport_mask` 内已注册 netdev；`__netdev_alloc_skb(2048)`、拷贝、`eth_type_trans`、更新 rx 统计；`napi_mode` 用 `netif_receive_skb`，否则 `netif_rx`；**所有路径（含无端口/坏包/丢包）均调用既有 `rdp_recycle_buf_to_feed` 回收 buffer**；成功后 ack ISR |
| 494 | `nd_get_mac` | lport==1：`nd_mac` 优先，否则 `kerSysGetMacAddress(ulId {0,4,3,2})`；失败打印并回退；lport2/3 目前从 `xrdp_m3_netdev_src_mac_get` 派生/回退并打印 |
| 524 | `nd_get_stats` | 原子计数映射 `rx_packets/bytes/errors/dropped/multicast`、`tx_packets/bytes/errors/dropped`，并合并 legacy `m3_rx_packets` 计数（只读） |
| 549 | `nd_ring_add` | 共享 NAPI 以首个已创建 netdev 为 anchor（`netif_napi_add_weight`），ring0 必加，ring3/ring4 按 `ring_active` 添加 |
| 574 | `xrdp_m3_netdev_init` | 计算 mask/ports；创建 netdev（`alloc_etherdev_mqs(priv_size,1,1)`，单 TX 队列）、设 MTU/名字/MAC；注册 NAPI；`register_netdev`；失败路径 unregister+全释放 |
| 720 | `xrdp_m3_netdev_exit` | 清 `nd_napi_ready`；unregister 全部 netdev（触发 ndo_stop）；逐口打印 rx/tx 统计摘要；释放全部私有数据/NAPI 计数清零 |

## 5. 默认值回归等价性

- `netdev_mode=0`（默认）：`validate_params` 不改变参数；`netdev_init/exit`、`netdev_enabled`、`napi_schedule` 全部直接返回；`tx_setup` 只调用 `setup_one(tx_port)`（默认 1→port1/qbase+1），`first_level_q`/`wan_flow_source_port` 与 p155 相同；kthread/threaded IRQ 路径与 p155 相同（仅多一次空函数调用与 link_update 记录）；legacy `tx_frame` 日志逐字恢复（flow 回读日志已去掉 `port=`）。
- `p171_run.py` 的 P1..P5 变量与 `p155_run.py` 逐字一致（仅 TAG/文件名/主标记改为 P171/p171）。
- 唯一可见差异：loaded 日志尾部新增 6 个 netdev 字段；diag=1 且 lport_ports==0 时从 Oops 变为打印跳过（即 p157a 修复）。

## 6. 构建/产物摘要

详见 `port/owrt-test/p171-build.txt`。

- ko：未 strip 6,646,536 B（`port/xrdp/m3-build/xrdp_m3_probe.ko`，sha256 `ec189028...`）；`aarch64-openwrt-linux-musl-strip --strip-debug` 后 1,636,240 B（`port/xrdp/xrdp_m3_probe.ko`，sha256 `85d7eaca...`），保留 `.symtab/.strtab`；unresolved=0（`nm -u` 138 项，p155 为 112，新增 26 项全部来自 netdev/NAPI/skb/eth 内核接口）；main/netdev 编译 warning=0；modpost 仅既有 `missing MODULE_DESCRIPTION()`。
- ELF：`k618p171.elf` 43,425,800 B，sha256 `2f9aff8e...`，base=`k618p152.elf`（sha256 `0e374758...`），995 项不变，raw 26,714,812 / padded 26,715,136 / capacity 31,570,436 / slack 4,855,300 B；嵌入回读 ko sha256 == stripped ko；dtb=`k618p152.dtb` 拷贝（sha256 `621fdcc9...`）。

## 7. 与 `m8-netdev-design.md` 的偏差

1. **短帧 padding 位置**：放在 `start_xmit` 用 `skb_put_padto(60)`（发送路径），而不是 `tx_frame_port` 内改 frame 数组；原因是 `tx_frame_port` 可能被非 netdev 调用且 `tx_test` 长度语义需保持 p155 行为。网口发出的帧满足 60 B 最小帧。
2. **netdev_mode=1 的 TX 建链**：`tx_setup` 为 mask 内全部 LAN lport 建 TX 状态（而非仅 `tx_port`）；`tx_port` 在 netdev 模式下不再决定实际发送口（由 skb 所属 netdev 决定），仅保留参数兼容与 legacy 路径使用。
3. **NAPI 为每 ring 一个共享 NAPI**（ring0/3/4），anchor 在首个 netdev 上，open/stop 计数控制 enable/disable；未做每 netdev 独立 NAPI。`nd_lport_mask=0x2` 时 anchor 正确落在 `m3lan1`（修复了初版 `nd_ports[0]` 为 NULL 的问题）。
4. **MAC 获取**：`kerSysGetMacAddress` 的 ulId 取 `{0,4,3,2}` 是依据 p153/既有代码的映射假设；未上板验证 LAN2/3 的 ulId，lport2/3 暂用 src_mac/固定回退并打印告警。
5. **stats 映射**：netdev 私有原子计数 + 只读合并 `m3_rx_packets`/ring34 计数；未把 `txp[].sent/errors` 直接映射到 `tx_packets`，而是 netdev 侧统计（start_xmit 调用结果）。
6. **RX buffer 回收**：netdev 接管后由 `rx_one` 在所有路径调用既有 `rdp_recycle_buf_to_feed`，未改动 `rdp_cpu_ring.c`（p152 计数修复保持不变）。
7. **`tx_frame` 上限提升到 1522** 也会影响 legacy `tx_test` 允许长度（原先 >512 被拒绝）；默认 p1..p5 用短测试帧，行为无变化。这是本任务明确要求（FPM 2K buffer）。

## 8. 风险与未验证项

1. **未上板**：netdev 注册、open/stop、carrier 时序、NAPI 与 kthread 两模式收包、短帧补 60、ARP/ICMP/ping 往返、`tx_port=2/3` 多口 PHY/tx 实测均未验证。
2. **`kerSysGetMacAddress` 导出/ulId 语义**：编译通过（符号已导出），但 lport1 的 ulId 及返回值语义需上板看日志 `netdev: ... mac=`。
3. **RX 描述符 vport 映射**：`vport 2/4/6/8 → lport 1/2/3/4` 依据 p153 日志与设计，若实测 p153/p158 日志不同需调整 `port_from_vport`。
4. **NAPI 并发/唤醒**：rx_mode=1 使用 `request_irq`（无 threaded handler），硬中断只 ack ISR + 调 `napi_schedule`；若硬件要求“UR 清中断必须在线程”或 IRQ 共享拉起，可能需回退；`napis` 与 `rx_one` 的 ack/`napi_complete_done` 竞态需压测。
5. **`skb_put_padto` 失败释放语义**：按 6.18 内核语义失败即释放 skb，代码未再 free；若内核版本差异需复核（本树 6.18.69 已验证编译，运行需上板）。
6. **kthread + netif_rx 模式**：在 kthread 上下文调用 `netif_rx`（软中断排队）应安全，但中断/softirq 负载与延迟未测。
7. **`ndo_change_mtu`**：仅允许 68..1500，不改硬件 `mtu_size`；上层改大 MTU 会被拒绝（设计允许 1500 内）。
8. **模块卸载顺序**：netdev_exit 在全部 `free_irq` 之后、ARL cleanup 之前；若存在 netdev 正在 xmit 与 exit 并发，`unregister_netdev` 会同步等待，但 RX 侧 ring 已被 IRQ 停止，理论上无 UAF；需上板 `rmmod` 压测。
9. **`p171_run.py` 建议行**：P5 头部已注释 A..E 推荐参数（Stage A 多口 PHY：`tx_port=2/3` + `tx_test`；Stage B：`netdev_mode=1`、`nd_lport_mask=0x2/0xe`、`rx_mode=0/1`、`napi_budget=64`、`diag=1`），默认 P1..P5 仍与 p155 基线一致，未实跑。

## 9. 建议的上板验证顺序（供下一环节）

1. 默认参数 p171 复跑 P1..P5，与 p155 逐项对比（行为/计数一致，仅 loaded 日志多字段、`tx_setup` 日志尾部一致）。
2. Stage A：`tx_port=2 tx_test=...`、`tx_port=3 tx_test=...`（配合 `diag=1`/`lport_ports`）看 `tx: port=N ready=1` 与多口 flow 回读；`tx_port=1` 回归。
3. p157a 回归：`diag=1 lport_ports=0`，确认打印 `diag: phy_scan skipped` 且无 Oops。
4. Stage B：`netdev_mode=1 nd_lport_mask=0x2 rx_mode=0`，确认 `m3lan1` 注册、carrier 随 PHY watcher 0.5s 后 up、`ip link`/`ip addr`/ARP/ping 通、dmesg `netdev:` 日志、`rmmod` 清理；再测 `rx_mode=1`；再测 `nd_lport_mask=0xe`（LAN1..3）与 `tx_port=2/3` 组合。
5. 记录并回报：netdev 计数、link_update 日志时序、是否有丢包/坏包、是否出现 soft lockup/RCU stall、卸载是否干净。
