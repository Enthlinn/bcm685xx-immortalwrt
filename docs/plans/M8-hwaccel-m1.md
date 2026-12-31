# M8 HW Accel M1 — L2 硬件桥（ARL 软件学习 / 老化 / station move / SFP 学习 / 静态保护）

TAG：**p203**；版本串 `m3-2026-12-31-p203`。
写域内改动：`port/xrdp/xrdp_m3_probe_main.c`、`port/xrdp/xrdp_m3_netdev.c`（`xrdp_m3_sfp_dp.c` 未改）；新增 `port/owrt-test/p203_build.py`、`port/owrt-test/p203_overlay/`。未 commit，未写 eMMC，未上板。

## 1. 总体设计（CPU trap 慢路径学习 + 硬件 ARL 命中直转）

- 数据面不动：硬件继续用 ARL 表做 SA/DA lookup + FWD。首帧未知 SA/DA 被 trap 到 CPU（reason 16/17），驱动从 CPU 帧的以太网源 MAC + VID 学习，写入一条 `da_match_action=FWD`（`ext[1]` bit7=1，即 `0x80`）+ `sa_action=FWD` + `vport` 的 ARL 项（`xrdp_m3_arl_ext_build(vid, vport, 0, 0, ext)`）。对端也学到后，后续单播帧在 XRDP 硬件内 FWD，不再进 CPU。
- 原有 `arl_learn=1`（`xrdp_m3_arl_learn_rx` + ordered workqueue `xrdp_m3_arl_work`）保留“RX 路径只入队、不碰 ARL 表”的分工；p203 把 workfn 的语义从“永久缓存 skip 的 add-only”改成“查表判断 add / skip / station move”。

### 1.1 软件学习修正（main.c）

- 删除永久缓存 `g_arl_learn_cache` 与 `M3_ARL_LEARN_CACHE_MAX`：之前一个 (mac,vid) 第一次 add 后永远 skip，station move 和老化后重学都不可能。
- `xrdp_m3_arl_learn_rx()`（main.c:3925）：保持 RX 上下文仅做防御性检查与入队。
  - 新增包缓冲边界防御：`info->data_offset > 2048` 或 `size > 2048 - data_offset` 或 `size < 14` 直接返回（`M3_ARL_PKTBUF_SIZE=2048U`，对应 BCM_PKTBUF_SIZE，避免 SFP/大包路径越界读源 MAC）。
  - 跳过组播/全零源 MAC（计 `g_arl_learn_skip`）。
  - 入队前在 `g_arl_learn_lock` 下按 `(mac,vid)` 合并 pending，保留最新 `vport`（同一站在 worker 运行前再次迁移时只学最新位置）。
- `xrdp_m3_arl_learn_workfn()`（main.c:4000）：对每个 pending 在 `g_arl_mtx` 下执行：
  1. `drv_hash_find(HASH_TABLE_ARL, key)`；`frc != 0` 记 `learn_fail`；`res.match == HASH_MISS` → 调现有 `xrdp_m3_arl_write(..., sa_action=0, da_action=0, track=true, tag="learn")`（失败记 `learn_fail`，成功 `learned++`）。
  2. 命中：先查 `xrdp_m3_arl_is_pinned(mac,vid)`；pinned 静态项绝不改，`static_kept++` 并打印 `pinned_kept`。
  3. `drv_hash_get_context(res.match_index, HASH_TABLE_ARL, rd, ictx, &skp, &cfg)`（与 `xrdp_m3_arl_read` 同参数）；`cfg==0`/`skp!=0` 或读失败记 fail。取 `cur_vport = rd[2] & 0x3f`（与 `ext[2]` 编码一致）。
  4. `cur_vport == vport` → 计 `skip`，不写表（替代永久缓存；每次 trap 都会重新判断）。
  5. `cur_vport != vport` → station move：`drv_hash_modify_context(HASH_TABLE_ARL, idx, ext, dummy_ictx)` 写新 vport 的完整 ext（SA/DA 仍为 FWD，VID 编码一致），回读校验；`modify_context` 不清 aging，所以再用 `ag_drv_hash_aging_ram_aging_set(abs_idx, 0)` 清 0（绝对索引 = `((base + (idx>>2))<<2) | (idx&3)`）；`track_add`、`moved++` 并打印 old/new vport。
- 不改变 `arl_learn` 默认值 0（旧行为不变）。

### 1.2 静态项保护（pinned）

- `xrdp_m3_arl_is_pinned(mac,vid)`（main.c:3273）比较 key = (MAC, vid) 与：
  - `arl_add_mac`（key 的 vid 使用 `arl_add_vid & 0x0fff`，与 `apply_static` 写入一致）；
  - `arl_add_extra[]`（每条自己的 vid）；
  - `arl_mcast_fwd=1` 时的 3 个组播前缀（vid 使用 `arl_add_vid`）。
- 学习 workfn 命中 pinned → `static_kept++`，不 `modify_context`，不删除；老化扫描跳过 pinned（计 `pinned`）；`arl_del_mac` 显式删除和 exit cleanup 仍保留原有语义（显式 del 可删静态项；exit 清理由本 load 写入的 tracked 项，包括静态项，属现有退出语义）。
- `xrdp_m3_diag_arl()`（main.c:3339）：`DIAG ARL cfg` 行保留原有字段顺序，仅在尾部追加 `static_n=… learn(moved=…) static_kept=… arl_age_sec=… age(ticks=… kept=… removed=… errors=…)`；每项 `DIAG ARL[..]` 行在原有字段后追加 `aging=%u age_rc=%d`（只读 `drv_hash_get_aging`，不改状态）。`static_n` 为去重后的 pinned 项数（`arl_add_mac` + extra + mcast，上限 20）。

### 1.3 并发串行化

- 新增全局 `DEFINE_MUTEX(g_arl_mtx)`（main.c:970），所有对 `HASH_TABLE_ARL` 的写/改/删（以及与之配套的追踪列表变更）在进程上下文持锁串行：
  - `xrdp_m3_arl_write()`（静态 apply 与 learn workfn 共用的 add/modify 通道，caller 必须持锁，已有注释）；
  - `xrdp_m3_arl_apply_static()`（main.c:4381）：整段 lock，包括 del、add_mac、extra、mcast；
  - `xrdp_m3_arl_learn_workfn()`（4000）：每条请求 lock；
  - `xrdp_m3_arl_age_scan()`（4190）：整轮扫描 lock；
  - `xrdp_m3_arl_cleanup_tracked()`（4317）：lock；
  - `xrdp_m3_sa_flush_all_once()`（3393）：lock；
  - `xrdp_m3_sa_flush_once()`（4544）：单条路径 lock（`sa_flush_all>0` 分支本身调用已持锁的 `all_once`，不重复 lock；删除成功后顺带 `xrdp_m3_arl_track_del`）。
- 只读诊断（`xrdp_m3_diag_arl` 读表、get_aging）不加锁，接受瞬时竞态，不用于纠正逻辑。
- RX 路径 `xrdp_m3_arl_learn_rx()` 只拿 spinlock 入队，不拿 mutex，不调用 `drv_hash_*`。

### 1.4 老化 worker（`arl_age_sec`）

- 新模块参数 `arl_age_sec`（main.c:375，int，0444，默认 **300**，范围 **0..86400**；0=关闭；`arl_age_sec>0` 且 `arl_learn=1` 才生效）。`parse_params` 越界返回 `-EINVAL` 并打印；启动日志（长 loaded 行末尾 `arl_age_sec=%d` 与独立 `dp3b loaded ... arl_age_sec=%d arl_learn=%d version=%s`）都会打印。
- 使用独立 `delayed_work g_arl_age_dwork`，在 `xrdp_m3_init_flow_vport()` 末尾静态写入完成后 `xrdp_m3_arl_age_start_worker()`（main.c:4773）arm；`xrdp_m3_arl_learn_cleanup()` 先 `xrdp_m3_arl_age_stop_worker()` 再销毁学习 wq；`INIT_DELAYED_WORK` 在模块 init 早期。
- `xrdp_m3_arl_age_scan()`（4190）每轮遍历全部 ARL 项（`xrdp_m3_arl_geom` 得到 tbl_size/base，范围 = `tbl_size * HASH_NUM_OF_EFFECTIVE_ENGINES`，1024 项时的 rel_idx 为 0..1023）：
  1. 用 `xrdp_m3_arl_read(i, base, &e)` 读有效项；跳过 pinned（计 pinned）。
  2. `drv_hash_set_aging(HASH_TABLE_ARL, (u16)i, &prev)`：读旧 aging 并写 1。`prev==0`（近期被硬件命中清 0，或新 add/modify 清 0）→ 保留（计 kept）；`prev==1`（连续一个扫描周期无命中）→ `drv_hash_rule_remove_index(HASH_TABLE_ARL, (u16)i)` 删除，`track_del`、计 removed。
  3. 每轮打印 `arl_age: tick=… scanned=… pinned=… kept=… removed=… errors=… age_sec=… totals(kept=… removed=… errors=…)`（前 4 轮、有删除、有错或每 16 轮打印；单个删除前 8 个/每 64 个打印）。原子计数：`g_arl_age_ticks/kept/removed/errors`（进入 `DIAG ARL cfg`）。
- 首次 add（`drv_hash_rule_add`）与 `modify_context` 写后清 aging=0；假设硬件 ARL lookup 命中会把 ARL aging 清 0（见风险）。

### 1.5 SFP RX 学习

- `port/xrdp/xrdp_m3_netdev.c:440`：`xrdp_m3_netdev_rx_one()` 中把 `xrdp_m3_netdev_arl_hook(info)` 移到 `xrdp_m3_sfp_rx_demux()` **之前**（dmesg/逻辑确认 `info->data/data_offset/size/vport` 在 demux 前已由 ring 解析填充，demux 只按 ring/vport/LIF 分流；hook 内部对 data/size 做 2048 边界检查）。这样 vport0/SFP 帧也能学到 SA=vport0；如果板测发现 LIF 帧的源 MAC/偏移不符合以太网头，再在 demux 后按 LIF 解析补充（当前按“demux 前 info 有效”实现并作为风险列出）。

## 2. 诊断与日志

- 短 marker：`xrdp_m3: dp3b loaded ... arl_age_sec=… arl_learn=… version=m3-2026-12-31-p203`；长 loaded 行保持字段顺序，仅末尾加 `arl_age_sec=%d`。
- 学习/迁移日志（限频）：
  - `xrdp_m3: arl_learn: learned total=… mac=… vid=… vport=…`
  - `xrdp_m3: arl_learn: skip same_vport mac=… vid=… vport=… idx=… skips=…`
  - `xrdp_m3: arl_learn: moved total=… mac=… vid=… old_vport=… new_vport=… idx=…`
  - `xrdp_m3: arl_learn: pinned_kept static entry mac=… vid=… want_vport=… idx=… static_kept=…`
  - 失败：`find rc=…` / `add failed` / `get_context failed` / `move modify failed` / `move verify failed`。
- `xrdp_m3: arl_age: armed age_sec=300 (scan 1024 ARL entries every 300s; pinned static protected)`（tbl_size 按几何，1024 项时）；`disabled` 当未启用。
- `DIAG ARL cfg` / `DIAG ARL[..]` 字段见 §1.2；`DIAG bbh_tx` 仍保留。

## 3. 构建与产物

工具链/内核：`aarch64-openwrt-linux-musl-`（gcc 15.3.0）、`immortalwrt/build_dir/target-aarch64_cortex-a53_musl/linux-bcm6858_generic/linux-6.18.69`。先 `make -C $KDIR M=port/xrdp MO=port/xrdp/m3-build-p203 XRDP_BUILD_M3=1 ARCH=arm64 CROSS_COMPILE=… STAGING_DIR=… modules`（`modules.order` 若在源码树内则临时移出后恢复），再 `strip --strip-debug`，最后 `python3 p203_build.py`（base `k618p190.elf` + `p203_overlay` + `p203 xrdp ko` + `p198 support ko` + `p191 lport ko`，DTB `k618p190.dtb`→`k618p203.dtb`）。

| 产物 | 大小 | md5 | sha256 |
|---|---:|---|---|
| `port/xrdp/xrdp_m3_probe.p203.ko`（stripped） | 1726600 | `ac3e67c23d68c36a1916e7d146b72baa` | `4c4a30090d6e491c32e4eeb30519489273d09c536874edb997dece5ff1af7ad4` |
| `port/xrdp/m3-build-p203/xrdp_m3_probe.ko`（未 strip） | 6994136 | — | `2ae244ea0ed2286204751011ffc83dd6408e914886581a1bb82a3ef878a1a22a` |
| `port/owrt-test/k618p203.elf` | 43425800 | `2e1c9674f4d4533158b6017234dfc129` | `cdc3f61cb8b80e25a9f7b1e80fd8298a28a1c55e775c86be5e4a7f059dd29223` |
| `port/owrt-test/k618p203.dtb` | 7661 | `3e9ecab17c3cfdecfec12f151f0342bc` | `910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5` |
| `p203_overlay/etc/modules.d/60-xrdp-m3` | 755 | — | `18a0a448c5990eae1392b70f501aa3d995ea5932b70fa47957e2d21eb9d96696` |

- repack：entries=801、real=800、raw=28832780、padded=28833280、slack=**2737156**；嵌入 ko 回读 sha256 = `4c4a3009…7ad4`；support `ff01d109…`、lport `ab17a5c4…` 与 p201 一致；base `02_network` 与 KEY_KEEP 全 raw-identical；`k618p203.elf/.dtb` 已复制到 `/mnt/c/tftproot/`（sha 与仓库一致：ELF `cdc3f61c…29223`，DTB `910816d4…29c5`）。
- p203 overlay 模块参数：`bcm_lport_phys`；`xrdp_m3_probe stage=3 enable_writes=1 lport_ports=0x13 nd_lport_mask=0x13 phy_init=1 phy_poll=60 phy_poll_interval_ms=100 phy_wait_ms=30000 link_cfg=1 netdev_mode=1 diag=0 pon_mode=ae10 pon_laser=1 sfp_dp=1 sfp_dp_mask=0xf sfp_rx_path=0 sfp_tx_path=1 sfp_us_queue=-1 sfp_fix_mask=0x3f sfp_dp_diag=1 arl_learn=1 arl_age_sec=300`。
- 编译自检：`BUILD_RC=0`；`xrdp_m3_probe_main.c` / `xrdp_m3_netdev.c` / `xrdp_m3_sfp_dp.c` 0 warning/0 error；整份 build.log 仅 2 条 vendor 头文件既有 warning（`bdmf_system_common.h:254 ignored-qualifiers`、`FIELD_GET` 宏重定义），无新增。`nm -u xrdp_m3_probe.p203.ko` 153 个未定义符号，均为内核/外部模块正常导出（`__kmalloc_cache_noprof`、`__netif_napi_del_locked` 等），无模块内未解析本地符号。

## 4. 板测计划（p203；board-b1 执行，本代理不上板）

1. 冷启加载 p203：串口/dmesg 确认 `m3-2026-12-31-p203 ... loaded`、`dp3b loaded ... arl_learn=1 version=m3-2026-12-31-p203`、`arl_age: armed age_sec=300`；`dmesg | grep -E "arl_learn|arl_age|DIAG ARL"`。
2. 学习/直转验证：if20（lport?）↔ if27 互发 ARP/ping；期望 `arl_learn: learned` 出现 A/B 两个 MAC；再次 ping 同流时 `m3lan*` CPU RX 计数与 `DIAG ARL` 不增、硬件转发。可 `ip neigh` 验证；抓串口/dmesg 看是否仍 reason16/17。
3. 老化验证：等待 `arl_age_sec`（300s）观察 `arl_age: tick=1 ... kept=...`，再等一轮应看到 `removed`（若硬件要求更长可把参数调小，如 20s，但需重编/命令行 module param 0444 只读，需重打包或 sysfs? 0444 不可写，板测建议用独立小间隔 overlay 或在 p203 测试完 300s×2）。验证删除后同 MAC 首帧重新 trapping→`learned`。
4. station move：同一主机 MAC 从 if20 所在口换到 if27 所在口发帧；期望 `moved total=... old_vport=... new_vport=...`；DA 回程继续 FWD。注意若硬件对 SA vport 不匹配不 trap 到 CPU，则软件学不到新位置，需要确认是否要额外的 SA-move trap/配置（风险）。
5. 静态保护：overlay 加 `arl_add_mac`/`arl_add_extra`/`arl_mcast_fwd=1` 后重复学习/老化，确认 `static_kept` 增加、pinned 项不被 modify/delete，退出时打印 `ARL exit cleanup`。
6. SFP 学习：m3sfp0/vport0 发帧（透传/LIF）确认 `learned ... vport=0`，并确认 dmux 前后数据都正常（SFP RX/TX 回归）。
7. 清理：`rmmod`/重启确认 `ARL exit cleanup` 删除本 load tracked 项（含 learn 动态项、extra/mcast/pinned 静态项），无残留；重载后 ARL 回归初始。

## 5. 改动位置清单（当前 main.c 行号；行号随后续提交可能漂移）

- `XRD_M3_VERSION` main.c:102 → `m3-2026-12-31-p203`
- `arl_age_sec` 参数/main.c:375-377
- `M3_ARL_TRACK_MAX=512`、`M3_ARL_EXTRA_MAX=16`、`M3_ARL_PKTBUF_SIZE=2048U`、`M3_ARL_AGE_MAX_SEC=86400`（main.c:782-788）
- 宏/全局：`g_arl_mcast_macs` 956、`g_arl_mtx` 969、计数 atomics/`g_arl_age_dwork`/`g_arl_age_stop` 970-993
- `xrdp_m3_arl_is_pinned` 3273、`xrdp_m3_arl_static_count` 3296、`xrdp_m3_diag_arl` 3339、`xrdp_m3_sa_flush_all_once` 3394、`xrdp_m3_arl_track_del` 3485、`xrdp_m3_arl_write` 3506（caller-lock 注释）
- `xrdp_m3_arl_parse_params` 中的 `arl_age_sec` 校验/清零（`invalid arl_age_sec` 在 main.c:3899）
- `xrdp_m3_arl_learn_rx` 3926、`xrdp_m3_arl_learn_workfn` 4001、`xrdp_m3_arl_age_scan` 4191、`xrdp_m3_arl_age_workfn` 4260、`xrdp_m3_arl_age_stop_worker` 4272、`xrdp_m3_arl_age_start_worker` 4278、`xrdp_m3_arl_learn_cleanup` 4299、`xrdp_m3_arl_cleanup_tracked` 4318、`xrdp_m3_arl_apply_static` 4382、`xrdp_m3_sa_flush_once` 4545、`xrdp_m3_init_flow_vport` 4614（末尾 `xrdp_m3_arl_age_start_worker` 在 4774）
- `xrdp_m3_run_m3_rx` wq 初始化 5563-5572；loaded/marker 约 11728-11754；模块 init `INIT_DELAYED_WORK` 11565；`xrdp_m3_netdev_arl_hook` 11479
- `port/xrdp/xrdp_m3_netdev.c:440`：arl_hook 提前到 demux 前

## 6. 未决风险 / 待验证

- **老化依赖硬件清 aging**：SDK 语义为“硬件 ARL lookup 命中清 0（推断，未在 B0 硬件上单独验证）”。若硬件不清 0，则活跃项在第二轮扫描会被误删（应通过板测 `arl_age: tick=1 kept` / `tick=2 removed` 与转发持续性确认）。若发现不清 0，可在后续 M2 用 CPU 可见的 trap/计数或硬件寄存器读回校准。
- **Station move 触发条件**：只有当新口上的帧因 SA vport 不匹配/未知被 trap 到 CPU，workfn 才能看到新 vport；若硬件 SA lookup 命中但直接用旧 vport 转发而不 trap，需要调整 vport SA lookup 策略或加 SA-move trap（本 M1 未改硬件 vport 行为）。
- **SFP vport0 帧格式**：假设 demux 前 `info->data + data_offset` 为完整以太网头（用于读源 MAC 和 0x8100 VID）；若 LIF/SFP 帧是特殊封装，需在 `xrdp_m3_sfp_dp.c` 的 demux 里补充精确解析（当前需求允许仅当需要时改；未改）。
- **Track 上限 512**：`M3_ARL_TRACK_MAX=512`，超过 512 个不同 MAC/VID 时新学习项不在 track 列表（老化仍能扫表删除，但 rmmod cleanup 不会删除 512 之后的项）；学习条目总数受硬件 ARL 容量 1024 限制。
- **Aging 扫描持锁时间**：每 300s 一次 1024 项 `read + set_aging`（删除时额外 remove），在进程上下文持 `g_arl_mtx`；可能短暂阻塞 learn/静态写入（毫秒级），板测留意是否有明显延迟；若需可改为分段锁/批量扫描。
- **p203 基于 p201 SFP 栈**：p203 在 p201 overlay（SFP-3 P3，`pon_mode=ae10`）上叠加学习，p201 的 SFP 数据面回归由 board-b1 在 p203 上复测确认；本代理未上板。
- **其他细节**：`xrdp_m3_diag_arl` 只读未加锁，属于诊断快照；`arl_age_sec` 参数权限 0444（只读），运行时无法在线修改，调小老化间隔需重打包。
- **`xrdp_m3_arl_modify_context` 不清 aging** 已用绝对索引 `ag_drv_hash_aging_ram_aging_set(abs_idx,0)` 显式清 0 并校验；如该寄存器写影响其他 entry，需板测确认。
