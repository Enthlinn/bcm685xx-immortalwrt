# M8 DP0 静态调研：SA/ARL、feed ring、TCAM 与 ring/IRQ 映射

- 代理：dp0-static（tree-0e595e7135bff284 / task=dp0-static）
- 日期：2026-12-26
- 范围：仅源码/寄存器级静态分析与既有日志复核；未占板、未构建、未改源码。
- 配套：`docs/plans/M8-xrdp-data-plane.md`、`docs/plans/M8-b1-results.md`、`docs/plans/M8-PLAN.md`、`port/xrdp/analysis/steady-arp-path.md`、`port/xrdp/analysis/trap-result-audit.md`、`port/xrdp/analysis/m8-wifi-prep.md`。
- 证据约定：行号均相对 `/home/enthlinn/BGW320/`；日志为 `port/owrt-test/logs/`。**置信度**按“高/中/低”标注；未实测项明确列为 UNKNOWN。

---

## 0. 先纠正既有报告的四个口径错误（必须回写）

| 编号 | 旧说法 | 本文结论（证据） | 置信度 |
|---|---|---|---|
| X1 | `m7-final-status.md:40` 把 p140 的送 CPU 归因于 `tcam_trap=2 tcam_post_lport=1 context_cfg=1` + unknown-SA/trap 路径 | **归因矛盾**：p140 的 RX#1..64 全部 `reason=16`（`CPU_RX_REASON_UNKNOWN_SA`），而 TCAM/def_flow 规则 context 的 `trap_reason` 是 `rdpa_cpu_rx_reason_flow=2`；A1（p142，`tcam_trap=0 def_flow=0`）仍为 100% reason16；A4（p143，仅 `vport_sa_miss=0`，`da_miss` 仍 TRAP）变为 100% reason17。直接可见配置是 vport `sa_lookup_en=1, sa_lookup_miss_action=ACTION_TRAP`（`xrdp_m3_probe_main.c:2367-2373, 2796-2824`），不是 TCAM。 | 高 |
| X2 | D3/U6 “`feed filled=1` / `rw=0x0`” | p140 实测 `calls=1395 filled=174`（`p140-insmod-console.txt:1553`），不是 1；`filled=1` 是 p137（`p137-insmod-console.txt:1836`）。两者差异与当时 RX 流量/GBPM 可回收量一致。 | 高 |
| X3 | “`feed rw=0x0` 是故障” | **不是故障**：feed ring 无 DDR read/write index，`rdd_cpu_get_read_idx/write_idx` 对 `FEED_RING_ID` 读隐式 runner 索引表；`rw=0x0` 是创建时无 DDR 索引地址的自然结果（`gen-src/rdd/rdd_cpu_rx.h:46-118`，`rdd_cpu_rx.c:69-156`）。真正故障是 GBPM 被预填耗尽后 feed refill 拿不到 buffer。 | 高 |
| X4 | “p141 `tcam_trap=0` 也一样，所以 TCAM 无效” | p141 是 **`skip_ubus_reconfig=1` 控制轮**，power_reset 后 UBUS decode windows 未恢复，DMA 停、仅 2 个 early IPv6、无 ARP/ICMP；它不能作为 TCAM 效果对照。p140 才是 TCAM 安装轮（但仍全 reason16）。 | 高 |

补充：`m7-final-status.md:40` 真正正确的是“当前依赖 vport unknown-SA trap 路径”；“TCAM 把 ARP/IPv4/IPv6 送 ring3”应改为“TCAM 规则存在但未观测到命中效果（待 C2）；送 ring3 的是 vport SA-miss trap”。`M3-DESIGN.md` §29 同类措辞需同步修正。

---

## 1. Q1：为什么全 reason=16、trap_reason=2 从未出现？

### 1.1 结论（高置信度）
1. **直接路径**：`xrdp_m3_init_flow_vport()` 对 vport1..5 写 `sa_lookup_en`/`da_lookup_en` 默认 1，`sa_lookup_miss_action`/`da_lookup_miss_action` 默认 `ACTION_TRAP=1`（`xrdp_m3_probe_main.c:2796-2824`；参数默认在 `:397-411`）。任何报文（包括 ARP/ICMP/IPv6）只要 SA 查表 miss，先按该 miss action 送 CPU，reason 是 **UNKNOWN_SA(16)**，不是 TCAM/def-flow 的 `flow(2)`。
2. **顺序**：SA/DA lookup 在 ingress classification/TCAM/default-flow 结果生效之前；A1/A4 已证：清全部 TCAM+def_flow 仍 reason16；只把 `sa_miss` 改 FORWARD、`da_miss` 仍 TRAP，立即变 reason17。故 `tcam_trap`/`def_flow`/`context_cfg`/`include_mcast` 再正确也轮不到。
3. **ARL 为空**：P140 时 `diag_arl` 扫描 1024 项 `valid=0/1024`；没有 SA 项命中，因此所有源 MAC 都走 SA miss。
4. **ring mapping**：reason16 属 TC0；`ring34=1` 时 TC0→RXQ3/ring3，故 p140 全在 ring3，ring4/TC1 永 0；`ring34=0` 时 reason16→RXQ0/ring0，p144 已验证 ring0 收 64 包。
5. **p140 TCAM 规则是否真的匹配**：静态代码确认规则已 add 并被 `drv_tcam_rule_find/lkup` 回读校验（`xrdp_m3_probe_main.c:529-565`），且 p118 的 `tcampeek` 曾见 `srch256=1538 hit256=202`（`p118-tcampeek-run.txt`），说明 TCAM 硬件可以命中；但 p140 没有在同一轮打印 TCAM hit 计数。仍不能排除“ingress_port/vport 编码不匹配”，但即便命中也不会改变 SA-miss 先截获的事实。C2 需要补命中计数。

### 1.2 TCAM context 编码核对（高）
`xrdp_m3_tcam_add_rule()`（`main.c:468-576`）：
- `ictx.action=rdpa_forward_action_host`（`tcam_trap` 轮）
- `ictx.trap_reason=rdpa_cpu_rx_reason_flow`（=2，`rdpa_cpu_basic.h:46`）
- `policer=-1`, `forw_mode=rdpa_forwarding_mode_pkt`, `is_vlan_action=0`
- `include_mcast=1`（mode2 ARP 规则）、`context_cfg=1` 时 `us_vlan_cmd=XRD_TCAM_US_TRANSPARENT_VLAN_ACTION=128`
- 通过 `rdd_tcam_ic_result_entry_compose(ct_idx,&ictx,entry)` 打包 16B context，字节移位成 `ctx.word[0..3]`，`rdd_tcam_rule_add` + `drv_tcam_rule_add`；`rdd_tcam_rule_lkup/find` 回读并比对。
- mode2 规则：每个启用 lport 一条 ARP `etype=0x0806`，`ingress_port=port+1`，`ct_idx=port`，priority=port；可选 ICMP `etype=0x0800 protocol=1`，`ct_idx=4+port`，priority=4+port（`main.c:595-652`）。
- `tcam_post_lport=1` 只是把安装点推迟到 LPORT bring-up 之后（stock 顺序），避免 LPORT 配置覆盖/清空；它不改变 SA-miss 优先级，也不能让 PA 的 SA lookup 命中。`tcam_post_lport=0` 为旧顺序（`main.c:8534-8560`）。

### 1.3 仍未决
- `p140` 的 TCAM 实际 `hit256` 增量、每条规则命中数（C2）。
- `ingress_port` 编码是否等于 `lport port+1` 或 vport：需 C2 命中计数+对照 `tcampeek`/stock 规则。
- `tcamsrch/hit` 计数器是否会在读后清零或跨 runner 汇总：C2 前必须做前后双读。

---

## 2. Q2：SA/ARL 布局、valid=0 原因与最小写入序列

### 2.1 布局（高，来源代码）
- Hash 表枚举：`HASH_TABLE_IPTV=1, HASH_TABLE_ARL=2, HASH_TABLE_BRIDGE_AND_VLAN_LKP=3`（`gen-src/rdd/rdd_data_structures_auto.h:7886-7893`）。
- `rdp_hash_init()`（`gen-src/rdp_subsystem/data_path_init.c:720-752`）：
  - `tbl_num=3`
  - ARL(`tbl_cfg[1]`): `tbl_size=arl_table_size`（默认 `hash_max_256_entries_per_engine`，4 engine → 1024 项；`rdpa_system_hw_cfg.c:264-273`）
  - `cam_en=0`, `int_ctx_size=0`, `ext_ctx_size=3`, `search_depth_per_engine=4`
  - 60-bit key mask：`maskl=0xFFFFFFFF`, `maskh=0xFFFFFFF`（`rdp_common.h:258-259`）
- ARL table 地址/索引：`xrdp_m3_arl_geom()`/`xrdp_m3_arl_read()`（`main.c:2443-2509`）：
  - `abs_idx = ((base + (rel_idx>>2)) << 2) | (rel_idx & 3)`（4 engine 交错）
  - key 64 位布局：`mac_1_2`（`mac[0]<<8|mac[1]`）在 bit32..47；`mac_3_6`（`mac[2]<<24|mac[3]<<16|mac[4]<<8|mac[5]`）在 bit0..31；`vid` 在 bit48..59（`main.c:2471-2477`；stock `rdpa_bridge_ex.c:170-199`）。
  - ext context 3B（`rdd_bridge.c:273-310`）：
    - `ext[0] = lan_vid_8lsb`
    - `ext[1] = (da_match_action_fwd << 7) | lan_vid_msb_or_da_no_fwd_action`
    - `ext[2] = (sa_match_action << 6) | vport`（vport 6bit）
  - `rdd_action` 枚举（`rdd_data_structures_auto.h:8184-8190`）：`ACTION_FORWARD=0, ACTION_TRAP=1, ACTION_DROP=2, ACTION_MULTICAST=3`。
  - 表项有效位不存 ext_ctx：由 hash engine low word 的 `cfg!=0 && !skp` 决定（`main.c:2465-2471`）；正常 `drv_hash_rule_add()` 写入后会置 cfg/清 skp。
- `xrdp_m3_arl_read()`/`xrdp_m3_arl_geom()`（`main.c:2432-2510`）用于 diag 只读扫描。几何 fallback `tbl_num<=1` 时 `base=GET_TBL_SIZE(iptv_table_size)`（`:2443-2452`）语义可疑，C7 应把 `g_hash_cfg.tbl_num`、`tbl_cfg[1].tbl_size/hash_base_addr` 打进日志；正常启动 `tbl_num=3`，取 `tbl_cfg[1]`，此项不影响“valid=0”的主结论。

### 2.2 valid=0/1024 的原因（高）
- `xrdp_m3_probe_main.c` 中**没有任何 ARL 写入调用**：只有 `drv_hash_find`/`drv_hash_rule_remove_index`（`sa_flush`，`:2642-2699`）、diag 读取（`:2432-2510`）和 `BRIDGE_AND_VLAN_LKP` 表写入（`:2357-2415`）。
- 全仓 `HASH_TABLE_ARL` 的 `drv_hash_rule_add` 仅存在于 stock `vendor/.../rdpa_bridge_ex.c:393`（bridge FDB add），xrdp probe 没有加载/调用该高层对象；runner 不会自动把 trap 的包学进 ARL（SA learning 由 CPU/软件 FDB 写，或由 bridge 高层显式加表项）。
- 因此 1024 项全空是**预期**；不能把 valid=0 当成 ARL 表损坏。

### 2.3 最小 ARL 写入序列（供 C3 / 测试）
以 host MAC `aa:bb:cc:dd:ee:ff`、LAN1（vport=2，来自 p140 `vport=2`）为例：

1. 构造 `RDD_BRIDGE_ARL_LKP_CMD_DTS key = {0}`：
   - 按 stock 映射（`rdpa_bridge_ex.c:170-199`）：
     - `key.mac_1_2 = (aa<<8)|bb`
     - `key.mac_3_6 = (cc<<24)|(dd<<16)|(ee<<8)|ff`
     - `key.vid = 0`（SVL；`_rdpa_find_arl_entry_index` 对 `learn_svl` 强制 vid=0；见 `rdpa_bridge_ex.c:292-305`）
2. 构造 `uint8_t ext[3]`（对应 `rdd_bridge.c:273-300`）：
   - 若 SA 命中要正常转发、DA 命中要正常转发：`ext[0]=0`（LAN VID lsb=0）；`ext[1]=0x80`（`da_match_action_fwd=1`，lan_vid_msb/no_fwd=0）；`ext[2] = vport | (ACTION_FORWARD<<6) = 0x02 | 0 = 0x02`（LAN1 vport=2）。
   - 若需要“匹配后送 CPU trap”：`sa_match_action=ACTION_TRAP(1)` → `ext[2] = 0x42`（vport=2 + 0x40）；DA drop/trap 时 `ext[1]` 的 bit7=0、低 4 位用 `NO_FWD_ACTION_DROP=0` 或 `TRAP=1`。
3. 调 `drv_hash_find(HASH_TABLE_ARL, (uint8_t*)&key, &res)`：
   - 若未命中：`drv_hash_rule_add(HASH_TABLE_ARL, (uint8_t*)&key, ext, NULL)`（`rdp_drv_hash.c:635`）。
   - 若已命中：`drv_hash_modify_context(HASH_TABLE_ARL, res.match_index, ext, NULL)`（`rdp_drv_hash.c:718`）。
4. 回读校验：`drv_hash_find` 返回 match；`drv_hash_get_context(idx,HASH_TABLE_ARL,got,NULL,&skp,&cfg)` 比较 3 字节 ext；probe 的 `diag_arl` 应显示 `valid=1/1024` 且 MAC/vport/action 正确。
5. 至少为这些地址建项：host MAC→vport=2（验证 SA 命中，消除 reason16）；同网段对端/网关 MAC→相应 vport（DA 命中，消除 reason17）；board MAC 的 DA 项需确定 CPU/上联 vport（见 2.4）。清理用已有 `sa_flush`/`drv_hash_rule_remove_index`（`:2541-2699`），或在模块 exit 删除自己加的项。

可选参数化写入点（DP3）：
- 在 `xrdp_m3_probe_main.c:307-315`（`sa_mac/sa_flush` 附近）新增 module params：`sa_add_mac`、`sa_add_vid=0`、`sa_add_vport=2`、`sa_add_sa_action=0`、`sa_add_da_action=0`；
- 在 `xrdp_m3_init_flow_vport()` 末尾（`:2825` 后、bridge hash 已写）或 stage3 RX 启动前调用 `xrdp_m3_arl_add()`；打印 add rc、find 回读、ext。
- 若要做“CPU 自动学习”，需在 RX 处理路径（`main.c:2100-2220`）根据每个包源 MAC/vport 调上述 `arl_add`；这是软件学习，不会由硬件自动完成。注意不要在 IRQ 硬中断里做慢速 hash 写；放到线程/workqueue，且失败只计数。

### 2.4 C3 稳态最小路径与风险
- **最小验证组合**：C1 修复后，`vport_sa_miss=0` **且** `vport_da_miss=0`（两者都 FORWARD）；A4 只测了 `sa_miss=0`，`da_miss` 仍默认 TRAP，所以出现 reason17，不能据此判断“SA 修复无效”。组合后观察 RX reason 是否从 16/17 变为非 trap（期望进入 bridge/flow/TCAM 分类层，或按 default flow/forward 继续）；同时验证 `ring34=0/1` 下 ring3/4/0 分布。
- **更接近生产的组合**：AP 预置 host/peer ARL 项（SA+DA 都命中 forward），保留未知 MAC 的 SA miss trap 兜底；逐步把 `sa_miss` 改 FORWARD。风险：未知单播可能泛洪/误转发；ARL 错项会黑洞；vport 错配会把包送错 LAN；ARL key endianness/`vid` 错会导致永远 miss（用 diag 回读排除）。
- **阻塞/未知**：目标为“主机侧正常收发”时，board/CPU 自身 MAC 的 ARL DA 项应指向哪个 vport（CPU vport 还是 LAN vport）需从 stock `rdpa_port_rdpa_if_to_vport`/bridge port 关系确认；p140 仅验证 LAN1/vport=2。另 `vport_da_miss=0` 对 unknown DA 的具体硬件行为（forward/flood/丢弃）未板测。

---

## 3. Q3：feed ring 为什么 `filled≪calls`；C1 最小修复

### 3.1 根因（高置信度：机制；中：池数值）
1. **预填占用**：`rdp_cpu_ring_buffers_init()`（`gen-src/rdp_subsystem/rdp_cpu_ring_inline.h:545-636`）对 feed ring 预填 `num_entries-1=16383` 个 descriptor，每个调 `rdp_databuf_alloc()`。`rdp_databuf_alloc()`（`gen-src/rdp_subsystem/rdp_cpu_ring.c:1193-1214`）先弹本地 `buff_cache`，空则 `bdmf_sysb_databuf_alloc(..., MAX_BUFS_IN_CACHE=32, 0)`；32 个一批，所以 16383 次预填实际申请 **512×32=16384** 个 GBPM buffer（最后 1 个留在 cache），而非 16383。此点已由 `analysis/m8-wifi-prep.md:16,268-286` 独立核对。
2. **GBPM 池余量极小**：6.18.69 同配置板启动日志 `board-p14.log:297` 为 `bcm_gbpm: 16977 buffers x 2368 bytes (629 chunks)`；预填 16384 后全局只剩约 **593** 个（p95b 的 32768 是另一配置/内存参数，不能套用 p140；p140 自身无 dmesg GBPM 行，需 C1 补打）。`bdmf_sysb_databuf_alloc` 走 `gbpm_alloc_mult_buf(num_buffs)`，批量**全有或全无**（`port/bdmf/system/linux/ce/bdmf_system.h:169-181`）；池低于 32 或碎片化即整批失败并返回 0。
3. **运行期每个 feed descriptor 都要新 buffer，而回收不直接补 feed**：`rdp_cpu_fill_feed_ring()`（`rdp_cpu_ring_inline.h:1113-1147`）根据 `shadow_write/shadow_read` 只填空闲槽，每个新 descriptor 调一次 `alloc_and_assign_packet_to_feed_ring()`（`:221-273`）；`alloc` 失败返回 `BDMF_ERR_NOMEM`（内部 `stats_buff_err++`），环形满返回 `BDMF_ERR_NO_MORE`（`:257-266`）。因此 `filled` 上限由“当前可分配/已释放的 GBPM buffer 数”决定，不是由 1024 预算、调用次数或 `rw` 决定。
4. **实测吻合**：
   - p137：几乎没有 RX 包（ring3 2 包），预填后剩余 pool 未释放，`calls=1554 filled=1`（`p137-insmod-console.txt:1836`）；p140 有 64 包/ARP/ICMP 流量，部分 buffer 被释放/可分配，`calls=1395 filled=174`（`p140-insmod-console.txt:1553`）；p142/p143/p147 `filled=141/130/102`。`filled` 远小于 `calls` 是 **GBPM 被 16384 预填吃光**的结构性结果。
   - 每次 feed 任务 `rc<1024` 都令 `g_feed_fill_short++`；`queued = rdp_cpu_ring_get_queued(16)` 仍按 shadow idx 计算，且 `rc<budget && queued>low` 时 `ier_modify` 重新 arm 中断（`main.c:3287-3301`）——缺 buffer 时还会反复走“short→arm”的分支，掩盖了 NOMEM 根因。
5. **`feed rw=0x0` 无关**：`rdd_ring_init()` 对 FEED 传 `rw=0`；`rdd_cpu_get_read_idx/write_idx` 对 FEED 从 `RDD_CPU_FEED_RING_DESCRIPTOR_TABLE` 读，不依赖 DDR rw；`rdd_cpu_inc_feed_ring_write_idx()` 用 runner implicit 索引（`rdd_cpu_rx.h:69-118`、`rdd_cpu_rx.c:69-156`）。所以 p137/p140 的 `feed rw=0x0` 不能作为失败判据。
6. **`IRQ52/53/54=0`、`rec17/18 freed=0`**：p137/p140 的 `recycle_rings=1` 创建了 ring17/18 并 arm IRQ53/54（`:3240-3260`），但目前流量全走 trap→CPU RX ring3/ring0，没有走 recycle 生产/消费；ring17/18 只在 `rx_copy/feed` 回收路径使用。0 是未使用，不是已证明损坏（需带压测的 `recycle_rings` 实验）。p140 feed IRQ52=0 也是因为当前靠轮询/未触发水位，不等于 feed 正常。

### 3.2 C1 最小修复设计（DP2 代码清单）
**最小功能修法（先止血）**
1. `port/xrdp/xrdp_m3_probe_main.c:232`：把 `feed_entries` 默认从 `16384` 改为 **2048**（或 `1024`；必须 64 倍数）。这样预填最多占 ~2048 GBPM，留足 ~14929 给 ring3/4、TX、ARP/ICMP 与共用缓冲。`create_feed_ring` 的 fallback 数组（`:2865`）仍保留 `8192/4096/2048/1024`，但默认不再首选 16384。
2. **立即可做的无重建对照**：用现有 p140 ELF 改模块参数 `feed_entries=2048`（或 1024）冷启一轮，预期 `filled` 随 `calls` 上升、`gbpm` 仍有余量；这是验证根因最快的一步，不需 C1 改码。
3. 若不希望改 ring 大小，可在 `create_feed_ring` 后对 `feed_entries` 做上限：优先用 `feed_entries` 候选，但若 `feed_entries > 4096` 打印告警并改选 4096（需 REA/内核侧未提供 GBPM 可用量 API 时用保守阈值）。更严谨是尝试获取 `gbpm_get_total_bufs/avail_bufs`（4.1.45 有 `gbpm.c:285-293`；6.18 是否导出符号需 C1 编译期确认），取 `min(feed_entries, (total/4) rounded down 64)`；拿不到时退回 2048。
4. **不要**尝试写 `feed rw`；不要以 `rw==0` 判失败。C1 验收应改为：`feed_entries=2048` 时 `gbpm` 仍有 ≥ 数千余量、`feed fill calls/filled` 同步增长、ring3 继续收包。

**可观测性（必须与修法同轮，否则下一轮仍“只看到 filled 小”）**
- `xrdp_m3_probe_main.c:3272-3302`（feed task）：在调用前后读 `rdp_cpu_ring_get_queued(M3_FEED_RING)`、`rdp_cpu_ring_get_queue_size(M3_FEED_RING)`、`rdd_cpu_get_read_idx/write_idx(M3_FEED_RING,CPU_IF_RDD_FEED,&r,&w)`；新增原子量：
  - `g_feed_calls`, `g_feed_filled`, `g_feed_short`, `g_feed_nomem`, `g_feed_full`, `g_feed_ok`, `g_feed_first_err`、`g_feed_min_queued`；
  - 首次 N 次失败打印 `rc`、`shadow_read/write`（若可读）、`queued`、`g_feed_buff_err` 快照，避免每 20ms 刷屏。
- `gen-src/rdp_subsystem/rdp_cpu_ring.h`：`RING_DESCTIPTOR` 已有 `stats_buff_err`（`:161`）；增加只读 getter `rdp_cpu_ring_get_buff_err(uint32_t ringId)` 或 `rdp_cpu_ring_get_stats(ringId,&stats)`；在 `rdp_cpu_fill_feed_ring()`（inline `:1113-1147`）区分记录 `NO_MORE`（满）与 `NOMEM`（buffer 耗尽）；可在 `alloc_and_assign_packet_to_feed_ring()`（`:221-273`）分别 `stats_buff_err++`/`stats_full_err++`。若不想改生成层，至少 main 侧通过 `rc` 和 `queued` 变化推断，并明确标注“无法区分 full vs NOMEM”的局限。
- 在 `create_feed_ring()`/`stage3` 打印：`feed_entries、base、rw=0（注：FEED 无 DDR rw，预期）、prefill占用GBPM估算=entries（按32批向上取整）、rdx/wdx、queued`；若 6.18 可读 GBPM，打印 total/avail 前后值（符号名先 `grep` 确认，不要盲调不存在符号；见 §8 TODO）。
- 修正日志语义：`feed fill short` 不再单独等同于“水位/中断问题”；增加 `alloc_fail`/`full` 拆分。`g_feed_ier_armed` 仅在真正 `queued>low` 且无 `NOMEM` 时用于判断中断门控是否有效，避免把 buffer 耗尽误判成 IRQ 门控故障。
- 若后续做 recycle（ring17/18）：在 `xrdp_m3_rec_taskfn`（`main.c:3235-3270`）记录 `rec17/18` 的 `written/read/freed/alloc_fail/queued/IRQ`，以区分“未使用”与“回收失败”。

### 3.3 仍可能的替代/叠加原因（C1 日志确认）
- GBPM 总量/可用量：6.18 的 `bcm_gbpm` 与 stock 4.1.45 实现不同；p140 未打印 GBPM 行。若 C1 实测 16384 预填后仍有大量 avail 却失败，则第二原因可能是 `bdmf_sysb_databuf_alloc` 在 6.18 编译期走了非 GBPM 路径、或 `MAX_BUFS_IN_CACHE` 批量接口失败条件不同；C1 的 `alloc_fail/full/queued` 计数可区分。
- 生产者/消费者索引：`rdp_cpu_fill_feed_ring` 取 `shadow_read_idx` 时是否与硬件写/读方向一致，需 C1 日志的 `queued`、影子 idx 和 `rdd_cpu_get_read/write_idx` 对照；静态看 `rdd_cpu_inc_feed_ring_write_idx` 与 `shadow_write` 同步（inline `:600-630`），暂未发现方向错误。
- 锁/上下文：feed task 是 kthread（`main.c:3272`），`rdp_cpu_fill_feed_ring` 与 RX 回收可能并发写 shadow；若 C1 发现 `queued` 抖动/重复覆盖，需在 `rdp_databuf_alloc`/fill 外层加 ring 锁（本轮静态未见锁，标记 UNKNOWN）。这与“每次只能拿到 0/1 buffer”不同：GBPM 假说是主因。

---

## 4. Q4：队列/ring 映射

### 4.1 实体表
| ring / IRQ | 代码常量 | 数量/类型 | 用途 | 映射条件/实测 |
|---|---|---|---|---|
| ring0（CPU RXQ0 / `M3_DATA_RING=0`） | `main.c:662`、`M3_DATA_ENTRIES=64` | 64 项 data ring | RXQ0 的 CPU 收包环 | `ring34=0`（或 active=0）时所有 reason→RXQ0；p144 A2 收到 64 包、stage3 `ring0 pkts=64 irqs=29`；IRQ36=29 |
| ring3（RXQ3） | `M3_CPU_LOW_RING=3`，256 项 | CPU RX ring | TC0 的 CPU 收包环 | `ring34=1` active 时 TC0→RXQ3；p140/p142/p143/p146/p147 全部 `reason=16` 在 ring3；IRQ39 增长 |
| ring4（RXQ4） | `M3_CPU_HIGH_RING=4`，256 项 | CPU RX ring | TC1 的 CPU 收包环 | `ring34=1` 时 TC1→RXQ4；p140..147 恒 0（reason16 属 TC0；TC1 reason 集 `{32,33,34,37,45,6,5,11,51}` 被更早的 SA/DA miss 截胡） |
| ring16（FEED，`FEED_RING_ID`） | `M3_FEED_RING` | `feed_entries` 项（默认 16384，C1 改 2048） | 硬件把空闲 buffer/描述符还给 CPU，供 RX copy/recycle；不是包交付 ring | IRQ52 初始为 0；feed 无 DDR rw；`filled` 受 GBPM 限制 |
| ring17（FEED_RCYCLE） | `FEED_RCYCLE_RING_ID=17` | `M3_RECYCLE_ENTRIES=16384` | feed/RX 回收环 | 仅 `recycle_rings=1` 创建；IRQ53=0、freed=0（未走流量） |
| ring18（TX_RCYCLE） | `TX_RCYCLE_RING_ID=18` | 同上 | TX 回收环 | 同上，IRQ54=0 |
| q268 | RNR/QM 内部队列 | — | p140/p141 的 QM/PDFIFO 队列观测对象；与 ring0 的 CPU 接收链相关，但不等于 ring0（`q268` 是队列号，`ring0` 是 host RX ring） | p140 `q268` 与 ring/PDFIFO 同时采样；p141 因 UBUS 未恢复，q268/DQM 冻结，不能把二者混同 |

- **ring34 语义**（`main.c:730-738`）：`stage!=3` 强制关；`ring34>=0` 强制开/关；`ring34=-1` 仅在 `recycle_rings!=0` 时开。`xrdp_m3_init_tables()`（`:2244-2278`）：`use34=true` 时 reason high 集→TC1/低→TC0，TC0→RXQ3、TC1→RXQ4；否则所有 reason→TC0→RXQ0。`reason_tc()` 将 `{32,33,34,37,45,6,5,11,51}` 映 TC1，其余 TC0。
- **每 ring 的 lport/TC/IRQ**：p140 实测仅 **LAN1/lport port1/vport2、src_port=43** 路径得到验证；ring3=TC0/IRQ39 验证；ring0=TC0/IRQ36 由 p144 A2 验证；ring4/TC1/IRQ40、ring17/IRQ53、ring18/IRQ54、ring16/IRQ52 尚未在有效流量下验证。LPORT/flow 映射代码 `main.c:2705-2730`（port0..3→vport1..4，port4→vport5），p140 只触发 port1。
- **p140/p141 验证状态**：p140（`skip_ubus_reconfig=0`）验证 ring3/IRQ39、RX64、ARP/ICMP/TX；p141（`skip_ubus_reconfig=1`）是 UBUS/DMA 负对照，不能验证 queue/ring。p142 A1 验证 ring3 reason16 不依赖 TCAM；p143 A4 验证 `sa_miss=0` 只把 reason 变 17；p144 A2 验证 ring34=0→ring0；p145/A3、p146/A5、p147/A6 验证长收包/TX、PHY 部分。

---

## 5. Q5：TCAM `trap_reason=2`、`def_flow_action`、`tcam_post_lport` 与替代路径

- **`def_flow_action`**（`main.c:185-191, 2737-2779`）：仅控制 `RX_DEFAULT_FLOW_CONTEXT` 五个 LAN flow 的默认动作。`2` = `rdpa_forward_action_host`（trap，`trap_reason=rdpa_cpu_rx_reason_flow`=2）；`1` = `rdpa_forward_action_forward`。它不覆盖 vport SA/DA lookup miss；所以 `def_flow=1 def_flow_action=2` 在 ARL 全空、SA miss=TRAP 时不会产生 reason2。`rdd_rx_default_flow_cfg` 的 counter 分配失败回退 cntr=0（`:2757-2766`），仍有效。
- **TCAM `trap_reason=2`**：与 `def_flow` 的 flow reason 同值（`rdpa_cpu_rx_reason_flow=2`）；但实际 RX reason 字段由最先触发的那一级决定。在当前 vport SA/DA miss trap 下，TCAM/def_flow 均未成为最先触发级，因此 reason2 不出现。
- **`tcam_post_lport=1`**：默认在 LPORT bring-up 后安装（`:8534-8560`），避免 LPORT/link init 覆盖 TCAM 配置；`0` 是旧前置安装。它不会改变 SA-miss 优先级。若后续要验证“TCAM 规则是否因 lport 初始化被清”，可做 0/1 对照，但不能解决 SA-miss 主因。
- **`tcam_trap=2` 规则**（`:595-652`）：`lport_ports` 指定端口集合（A6 用 `0x2` 只开 port1，避免 port0）；每端口 ARP `0x0806`，`ingress_port=port+1`、`ct_idx=port`、include_mcast=1；`tcam_icmp=1` 另加 IPv4 ICMP `0x0800/protocol1`、`ct_idx=4+port`。`context_cfg=1` 时 `us_vlan_cmd=128` 透明 VLAN 动作。规则 add 后回读校验；失败有 rc 日志。
- **若 TCAM 方案不可用，替代路径**：
  1. **先解 SA/DA lookup**：设置 `vport_sa_miss=0` + `vport_da_miss=0`（或预置 ARL 命中项），让报文越过 lookup-miss trap，再观察是否进入 default-flow/TCAM/正常转发。这是 C2/C3 的关键对照；A4 只测 `sa_miss=0` 出现 reason17，须做 A4b（两者都 0）。
  2. **用 default-flow host 动作**（`def_flow_action=2`）承接未被 lookup 截获的 LAN flow 报文；其 `trap_reason=flow(2)`，可用于验证“reason2 出现”。
  3. **用 ARL/桥表显式转发**：对已知 MAC 建 ARL 项，按 `vport` 直接转发到目标 LAN/CPU，不依赖 TCAM 分类。
  4. **用 CPU redirect 模式**（`cpu_redirect_mode`）作为实验手段；p127/p128/p130 历史实验曾因 q268/UBUS 卡住失败，但在 UBUS 修复后需重新评估，不能作为已证方案。
  5. 保持 TCAM 仅作为“特定协议例外 trap”而不作为主路径；其存在必须以 C2 命中计数证明，否则视为未验证。

---

## 6. Q6：DP2/DP3/DP4 修改清单与板端观测量

> 以下按 M8-PLAN 的 DP2=C1+C2+C7、DP3=C3（SA/ARL 稳态）、DP4=queue/ring 收敛与 C4 前置（如 lead 的编号略有差异，按任务项对应即可）。所有改动需由代码所有者按仓库生成/构建流程执行；本报告不改源码。

### DP2（C1 + C2 + C7）
| 文件/位置 | 具体改法 | 验收观测量 |
|---|---|---|
| `port/xrdp/xrdp_m3_probe_main.c:232` | `feed_entries` 默认 16384→**2048**；`:2865` fallback 保留 `8192/4096/2048/1024`；若 GBPM 可用，按 `total/4` clamp（拿不到则保守 2048）。 | 冷启加载行 `feed_entries=2048`；feed 创建成功；RX/Ring3 正常；无 `NOMEM` 洪泛。与 `feed_entries=16384` 对照 `filled`/GBPM。 |
| `main.c:3272-3302` | feed task 加 `calls/filled/ok/short/full/nomem/first_err` 与 `queued_before/after`、较长间隔的 shadow/rd/dx 打印；`rc<budget` 不再一律视为“只有 short”。 | `calls` 增长时 `filled` 同步增长（预算 1024 下每轮应尽量接近可用槽数）；`full` 与 `nomem` 分开；`queued` 随发包变化。 |
| `gen-src/rdp_subsystem/rdp_cpu_ring.h/.c`、`rdp_cpu_ring_inline.h:221-273,1113-1147` | 暴露只读 `stats_buff_err`（或新增 `stats_full_err`）；在 `alloc_and_assign_packet_to_feed_ring` 失败路径分别计数；`rdp_cpu_fill_feed_ring` 返回/记录失败原因。**不要改 feed rw 语义**。 | 日志能区分 `NO_MORE`（环满）与 `NOMEM`（GBPM 不足）；`feed rw=0x0` 注释为预期，不再作为判据。 |
| `main.c` C2（tcam 段） | 在 `tcam_setup` 后、`live_dump` 每采样调用 `ag_drv_tcam_counters_get(&srch256,&hit256,&srch512,&hit512)`（AG 实现 `gen-src/rdp_subsystem/xrdp_drv_tcam_ag.c:34`；可由 `tcampeek/tcampeek.c:112` 参考）；打印差值；保留 `drv_tcam_rule_find/lkup` 回读；若可用，读每条规则 `cntr_id`（`drv_cntr_counter_get`，先确认 API）。 | 出现 `tcam counters srch256/hit256/...` 前后值；能回答“TCAM 是否命中/srch 是否增加”。计数器全局/清零语义未知，报告差值并注明。 |
| `main.c` C7（诊断） | 修 `DQM per-q -8`；修 `m3_rx_packets` 与 ring0 计数别名（p140 `ring0 pkts=64` 实为共享别名，见 M8 计划 X2）；修 `bbh_tx` 读数/清零说明；在 `diag_arl` 打印 `g_hash_cfg.tbl_num/tbl_cfg[1]` 几何；在 `copystate` 标真实 `rc`/`r/w`。 | `DQM per-q` 不再 `-8` 或解释为越界；`ring0/r3/r4` 计数各自独立且与 RX# 对账；ARL 扫描几何与 `tbl_cfg[1]` 一致；`bbh_tx` 两次采样说明时间点。 |
| 计数公共点 | 增加 `rx_reason_hist[64]`、`rx_tc_hist[2]`、`rx_ring_pkts[0..18]`、`rxq_pkts[0..4]`、`irq_cnt[36/39/40/52/53/54]`、`rx_err`、`drop_stage`。每个 RX# 行附 `ring/idx/reason/tc/vport/src_port/rdata`。 | 能定位“显示收到但无法定位”：从 lport `rx_pkt`→reason→TC→RXQ→ring→idx 每级计数可对账，不再只有总计。 |

### DP3（C3：SA/ARL 学习与稳态）
| 文件/位置 | 具体改法 | 验收观测量 |
|---|---|---|
| `main.c:307-315` 附近 | 新增 `sa_add_mac`、`sa_add_vid`、`sa_add_vport`、`sa_add_sa_action`、`sa_add_da_action` 参数；默认关闭。 | 加载行可见参数；默认行为不变。 |
| `main.c:2541-2699` 附近 | 新增 `xrdp_m3_arl_add()`：按 §2.3 构造 key/ext→`drv_hash_find`→`drv_hash_rule_add`/`modify_context`；回读并打印；失败不 panic；exit 清理本次加的项。 | `diag_arl` 见到 1/1024 valid；MAC/vid/vport/ext 正确；`sa_flush` 可清理。 |
| stage3（`main.c:8439-8617`） | 在 `xrdp_m3_init_flow_vport()` 之后、RX enable/测试发流之前调用 ARL add（如配置 host MAC→vport2、对端 MAC）；先做 C1 修复再测。 | RX# 中 host 源包不再 reason16；SA miss 计数下降；DA miss 计数与 ARL 项对应。 |
| 参数对照 | 运行 A4b：`vport_sa_miss=0 vport_da_miss=0`（均 FORWARD），叠加/不叠加 ARL 项；再测 `tcam_trap=0/2`、`def_flow=0/1`。 | A4b 预期 reason 不再是16/17；若 TCAM/def_flow 命中则出现 reason2；若仍无 reason2，报告 TCAM 未命中/规则不匹配。 |
| 风险控制 | ARL 写仅在无流量窗口或串行；CPU 自动学习不要放在硬 IRQ；错误项/错 vport 可导致泛洪/黑洞；校验 `vport` 映射后再扩大端口。 | 无丢包/无环路；`rx_pkt` 与 host 抓包对账；ring 计数不倒退；错误日志可读。 |

### DP4（ring/queue 收敛与 TCAM 生产化前置）
| 文件/位置 | 具体改法 | 验收观测量 |
|---|---|---|
| `main.c:730-738,2244-2278` | 固化生产映射（建议默认 `ring34=0` 走 ring0，或明确 `ring34=1` 并保留 TC1→ring4）；在文档/日志写明 `M3_RXQ/M3_CPU_LOW/HIGH` 与 HW TC 关系；修正 `copystate` 标签。 | ring34=0 时 RX 全在 ring0/IRQ36；ring34=1 时 reason16 在 ring3/IRQ39，TC1 reason 可达时在 ring4/IRQ40；两种模式各自验收。 |
| `main.c` ring/recycle 段（`:3045-3260`） | 增加 ring17/18 rec 任务的 `written/read/freed/queued/alloc_fail` 计数；用 `recycle_rings=1` 压测；确认 IRQ52/53/54 和水位阈值（`M3_RECYCLE_INTERRUPT_THRESHOLD=64`、`M3_FEED_RING_LOW_WATERMARK`）。 | ring17/18 在回收流量下非 0；IRQ52/53/54 与 `freed` 增长一致；无风暴/无 `alloc_fail`。 |
| Lport/多口（后续 DP4/C4） | 先验证 LAN1/port1/vport2；再按 `lport_ports=0x2→0xf` 逐口加；每口单独 ARL/flow/TCAM 测试；避免一次开 port0 影响物理链路。 | lport[1..4] `rx_pkt` 分别对账；ring/irq 分布符合映射；无 PHY link 干扰。 |
| TCAM | 仅保留为“需要特定协议 trap”的增强项；若 soundness 要求，先用 C2 命中计数与 A4b 证明其可达，再开启 `tcam_trap=2/tcam_icmp=1`；`tcam_post_lport=1` 保持 stock 顺序。 | 同一轮 `tcam counters` 的 hit 增量与 RX reason2 同时出现；否则不宣称 TCAM 生效。 |

---

## 7. C2 / C7 / WP1 / WP2 计数与“收到但无法定位”的诊断修复建议

### 7.1 统一计数模型
建议在 `xrdp_m3_probe_main.c` 增加一个全局 `struct xrdp_m3_counts`（原子/锁），按流水线级记录：
1. **入口/端口级**：`lport_rx_pkt[port]`（硬件/lport stats）、host pktmon 抓包数。
2. **分类级**：`rx_reason_hist[64]`（尤其 16=UNKNOWN_SA、17=UNKNOWN_DA、2=FLOW、34/45/11 等）；`rx_tc_hist[2]`；`rx_vport_hist[6]`。
3. **队列/Ring 级**：`rxq_pkts[0..4]`、`ring_pkts[0..18]`、IRQ 计数 `irq_cnt[36/39/40/52/53/54]`、ring read/write shadow idx、`queued`。
4. **缓冲/分配级**：`feed_calls/filled/ok/full/nomem`、`stats_buff_err`、`rec17/18 freed`、GBPM avail（若可用）。
5. **输出级**：TX 队列 `bbh_tx` 的两次采样、`total_tx/auto_reply`，并注明采样时刻（当前 `bbh_tx 12→0` 不可跨时间比较）。

### 7.2 定位“显示收到但无法定位”的关键点
- 目前 `m3_rx_packets` 在 p140 被 `copystate` 的 `ring0 pkts=64` 当成 ring0 计数引用，实际是共享别名（M8 计划 X2；`p140-accounting.md:110`）；**必须拆成 per-ring 计数**，否则“收到 64”无法落到 ring3/ring0。
- RX# 行应固定打印 `seq、ring、idx、reason、tc、vport、src_port、rdata、shadow_idx`；同时在 `diag` 打印每个 RXQ 的 `TC→RXQ` 配置读回和每个 ring 的 `rd/wr/queued`。
- 增加**丢包/未交付阶段计数**：`lport_rx` 与 `rx_reason_hist` 差、reason→TC→RXQ 配置错误、ring 满、`alloc` 失败、DQM popped、ring3/0 `idx` 差；哪一级差就是定位点，不必依赖 `q268` 单一数字。
- p141 类“UBUS 未恢复”场景：`DMA early trace`、`q268 total_valid_cnt`、`qm queue not empty`、`DQM popped` 应同时打印时间戳与前后差；区分“收到(reason/lport)但未 DMA 到 ring”与“DMA 到 ring 但未消费”。

### 7.3 WP1（A1/A4 归因）与 WP2（A2/A3 映射/压力）
- **WP1**：A1/A4 已证 `reason16` 不依赖 TCAM/def_flow；A4 仅 `sa_miss=0` 变 reason17。下一轮需补 **A4b（`sa_miss=0` 且 `da_miss=0`）**，并加 `sa_lookup_en/da_lookup_en/miss_action` 读回日志；WP1 计数应输出 `rx_reason_hist[64]` 与每次参数读回，而不只看首 32 行。
- **WP2**：A2 已证 `ring34=0`→ring0；A3 无 mask 压力可长期收包。WP2 的计数应加 `ring0/3/4` 独立 `pkts/irq/idx`、`ring34_active`、`recycle_rings`、`feed_entries`；避免把 ring0 的共享计数当成 ring3 的交付，也避免把 IRQ52/53/54=0 误报为 feed/recycle 故障（当前未使用）。
- **C7 与 C2 顺序**：C7（诊断标签/DQM/ARL 几何/bbh_tx 说明、per-ring 拆分）应与 C1 同轮先落，否则 C1 的 `filled` 和 C2 的 TCAM 命中都无法被可信判读。

---

## 8. 未决问题、TODO 与建议补测（按优先级）

1. **[P0] C1 根因实测确认**：用已有 p140 ELF 以 `feed_entries=2048`（及 `1024`）冷启，观察 `filled`、`stats_buff_err`、ring3/0 收包、`feed task short`；再与 `16384` 对照。若 `2048` 下仍 `filled` 远小于 calls，则转向 `bdmf_sysb_databuf_alloc` 在 6.18 的实际实现/编译路径（GBPM 是否被编译、`gbpm_get_total/avail` 符号是否存在）——**这是当前唯一会推翻 §3.1 的替代假设**。
2. **[P0] A4b**：`vport_sa_miss=0 vport_da_miss=0`（必要时 `sa_lookup=0` 对照），叠加 `tcam_trap=0/2, def_flow=0/1`，观察 reason 是否非16/17、是否出现 reason2；不加 ARL 项与加 ARL 项各一轮。
3. **[P0] C2 命中计数**：在 p140 配置上补 `ag_drv_tcam_counters_get` 前后差与规则回读；判定 mode2 规则是否真正匹配 `ingress_port/vport`；若 hit=0 检查 key/`ct_idx`/priority/ingress_port 编码。
4. **[P1] C3 ARL 写入**：按 §2.3 写 LAN1/host MAC 项，diag 确认 valid=1；测 SA hit 后 reason16 消失、DA 行为；再决定 CPU/对端 MAC 的 DA vport 与是否做软件学习。
5. **[P1] C7 诊断修复 + per-ring/per-reason 计数**：DQM per-q、ARL 几何日志、`bbh_tx` 说明、`m3_rx_packets` 去别名；这是后续所有判据的基础。
6. **[P1] ring17/18 压测**：带 `recycle_rings=1` 与持续 RX/TX，确认 IRQ53/54、freed、watermark、`alloc_fail`；当前 0 不能说明回收路径健康。
7. **[P2] GBPM 符号/API 核对（6.18）**：确认 `gbpm_get_total_bufs/avail_bufs`、`gbpm_alloc_mult_buf` 是否可在 xrdp 模块链接/调用；若不可，用试分配失败计数代替，不影响 16384 预填的静态结论。
8. **[P2] 多口局部化**：A6 已指出 port0/`lport_ports=0xf` 风险；先 LAN1/port1，再逐口 `0x2/0x4/0x8`；每口配合 PHY/link 与 ARL 测试。
9. **[P2] `p140` GBPM 日志补齐**：p140 自身无 `bcm_gbpm` 行；后续启动保留完整 dmesg，避免再用 board-p14 的 16977 作为唯一数值（本报告按同配置同源板标注中置信度）。

---

## 9. 证据索引（精确路径/行号）

- 计划：`docs/plans/M8-PLAN.md:91-93,124,178`；`docs/plans/M8-xrdp-data-plane.md:17,23,65,85-87,103,143,173-181,221-245,269,284-295,306-311`；`docs/plans/M8-b1-results.md:1-60`。
- p140 参数/实测：`port/owrt-test/logs/p140-summary.txt:18`；`p140-insmod-console.txt:183,393,481,880,1553`；`p140-postcheck`/`p140-final-state`。
- p137：`port/owrt-test/logs/p137-insmod-console.txt:770,1836`；`p137-summary.txt:4`。
- p141：`port/owrt-test/logs/p141-summary.txt`（`skip_ubus_reconfig=1` control；UBUS decode 清零、DMA 停、无 ARP/ICMP）。
- B1：`port/owrt-test/logs/board-p142.log..board-p147.log`；`M8-b1-results.md` 各表（p142 A1、p143 A4、p144 A2、p145 A3、p146 A5、p147 A6）。
- GBPM 池：`port/owrt-test/logs/board-p14.log:297`（16977 buffers）；`port/owrt-test/logs/p95b-boot-tool.txt:45`（32768，另一配置）；`port/bdmf/system/linux/ce/bdmf_system.h:169-181`（批量全有或全无）；`port/bdmf/system/linux/cm/bdmf_system.h:95-98`（CM 空实现，注意 6.18 可能走 CE 或其它实现）。
- feed/ring 代码：`port/xrdp/xrdp_m3_probe_main.c:232,661-691,720-738,2244-2278,2357-2415,2705-2864,2865-2950,3045-3260,3272-3302,8439-8617,8534-8560`；`port/xrdp/gen-src/rdp_subsystem/rdp_cpu_ring.c:1193-1214`；`port/xrdp/gen-src/rdp_subsystem/rdp_cpu_ring_inline.h:221-273,545-636,1113-1147`；`port/xrdp/gen-src/rdp_subsystem/rdp_cpu_ring.h:154-161,225-227`。
- ring/IRQ 代码：`port/xrdp/gen-src/rdd/rdd_cpu_rx.h:46-118`；`port/xrdp/gen-src/rdd/rdd_cpu_rx.c:69-156`；`port/xrdp/xrdp_m3_probe_main.c:661-691,2100-2220,3045-3260`。
- TCAM：`port/xrdp/xrdp_m3_probe_main.c:185-191,269-277,468-655,2737-2779,8534-8560`；`port/xrdp/gen-src/rdp_subsystem/xrdp_drv_tcam_ag.c:34`；`port/xrdp/tcampeek/tcampeek.c:112`；`port/owrt-test/logs/p118-tcampeek-run.txt`（srch256=1538 hit256=202）。
- SA/ARL：`port/xrdp/xrdp_m3_probe_main.c:2432-2510,2541-2699,2796-2824`；`port/xrdp/gen-src/rdp_subsystem/data_path_init.c:720-752`；`port/xrdp/gen-src/rdp_subsystem/rdp_drv_hash.c:593-760,761-820`；`port/xrdp/gen-src/rdp_subsystem/rdp_drv_hash.h:58-84,141-145`；`port/xrdp/gen-src/rdd/rdd_bridge.c:273-310`；`port/xrdp/gen-src/rdd/rdd_data_structures_auto.h:8184-8190`；stock 参考：`vendor/broadcom-sdk/rdp/drivers/rdpa/xrdp/rdpa_bridge_ex.c:170-199,231-411`。
- 既有分析：`port/xrdp/analysis/m8-wifi-prep.md:16,268-286`；`m7-final-status.md:30-50`（含 X1 错误）；`steady-arp-path.md`、`trap-result-audit.md`、`p140-accounting.md:110`。

---

## 10. 一句话给 lead
- feed 的 `filled≪calls` 不是 `rw=0` 或 IRQ 故障：16383 项预填按 32 批量实际吃掉 **16384** 个 GBPM buffer，占总池约 16977 的 96.5%，后续 refill 只能等 buffer 归还；最小修法先把 `feed_entries` 降到 2048（或先用现有 ELF 以 `feed_entries=2048` 做一轮无重建验证），并补 `NOMEM/full/queued/stats_buff_err` 计数，不要写 feed rw。
- p140 全部 reason16 是 vport `sa_lookup_miss=ACTION_TRAP` 先于 TCAM/def_flow 截获；ARL 全空且 probe 从未写 ARL（valid=0/1024）；C3 先做 A4b（`sa_miss=0+da_miss=0`）或按 §2.3 写 ARL 项，再让 TCAM/def_flow 有机会产生 reason2。
- `m7-final-status.md:40` 的 TCAM 归因必须纠正；`tcam_post_lport=1` 只是 stock 安装顺序；p141 是 UBUS 负对照，不能当作 TCAM 对照。
