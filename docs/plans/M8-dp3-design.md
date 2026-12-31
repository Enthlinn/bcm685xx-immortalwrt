# M8 DP3 设计：param-gated ARL 写入 + 可选软件 SA 学习（p155）

日期：2026-12-26；实现/产物记录见 `port/owrt-test/p155-build.txt`。
唯一修改源文件：`port/xrdp/xrdp_m3_probe_main.c`（`gen-src/rdp_subsystem/*` 未改）。
所有新增行为默认关闭（`arl_add_mac=""`、`arl_learn=0`），p155 默认参数行与 p152 基线完全相同。

## 1. 模块参数

| 参数 | 默认 | 说明 |
|---|---|---|
| `arl_add_mac` | `""` | 单个 MAC（`aa:bb:cc:dd:ee:ff`）；非空时在 Stage3 `xrdp_m3_init_flow_vport()` 末尾写/改一项 ARL |
| `arl_add_vid` | `0` | ARL key 的 vid（0..4095；SVL 用 0） |
| `arl_add_vport` | `2` | 目标 vport（0..63；LAN1=2） |
| `arl_add_sa_action` | `0` | SA 命中动作：0=FWD, 1=TRAP, 2=DROP（= `rdd_action` 枚举） |
| `arl_add_da_action` | `0` | DA 命中动作：0=FWD, 1=TRAP, 2=DROP |
| `arl_learn` | `0` | 1=使能软件 SA 学习（仅 CPU trap 到 RX ring 的帧；ordered workqueue 上下文写表） |

参数在 init 时校验（非法值返回 `-EINVAL`，module 加载失败并打印原因）；loaded 行与 init 失败日志均带 `arl_*` 字段。`arl_add_mac` 当前为单 MAC（不支持列表）。

## 2. ARL key / ext 编码（与 `port/xrdp/analysis/m8-sa-feed-static.md` §2.3 一致）

- key `RDD_BRIDGE_ARL_LKP_CMD_DTS`（memset 清零后按字段赋值）：
  `mac_1_2=(mac[0]<<8)|mac[1]`、`mac_3_6=(mac[2]<<24)|(mac[3]<<16)|(mac[4]<<8)|mac[5]`、`vid`。
- ext[3]（`xrdp_m3_arl_ext_build()`，main.c:2738）：
  - `ext[0] = vid & 0xff`
  - `da_action==0`：`ext[1] = 0x80 | ((vid>>8)&0x0f)`；`==1`(TRAP)：`ext[1]=0x01`；`==2`(DROP)：`ext[1]=0x00`
  - `ext[2] = (sa_action & 3) << 6 | (vport & 0x3f)`（例：vport=2,sa=FWD → 0x02；sa=TRAP → 0x42）

## 3. 写入助手与静态入口

- `xrdp_m3_arl_write()`（main.c:2779）：`drv_hash_find(HASH_TABLE_ARL,&key,&res)` →
  - MISS：`drv_hash_rule_add(HASH_TABLE_ARL,&key,ext,dummy_ictx)`，再 `find` 取 `match_index`；
  - HIT：`drv_hash_modify_context(HASH_TABLE_ARL, res.match_index, ext, dummy_ictx)`；
  - 回读：`drv_hash_get_context(idx, HASH_TABLE_ARL, rd, dummy_ictx, &skp, &cfg)`，校验 `cfg && !skp && rd==ext`；
  - 打印（成功/失败同一行，便于脚本 grep）：
    `xrdp_m3: ARL add: tag=static|learn mac=... vid=... vport=... sa_act=... da_act=... op=add|modify|none rc=%d match=%d idx=%u ext=... rd=... rd_ok=%d`。
  - 仅 **新增** 的项进入本模块 keep 列表（`g_arl_track`，最多 256 项）；修改既有项不记入（exit 不删除别人的项）。
- 静态入口：`xrdp_m3_init_flow_vport()` 末尾（main.c:3451，bridge hash/ing_filter 之后，return 0 前）调用 `xrdp_m3_arl_write(..., track=true, log=true, tag="static")`。注意该函数在 init 流程中可能被再次调用（phy poll/重新初始化路径），每次都会幂等 find/modify 并打印一行；p155 默认 `phy_poll=0` 下首次 init 调用一次。

## 4. 软件 SA 学习（`arl_learn=1`）

- 使能：`run_m3_rx()`（main.c:4244）创建 ordered workqueue `xrdp_m3_arl` 与 work，打印 `xrdp_m3: arl_learn=1: software SA learn armed ...`。
- RX 路径（kthread，非硬中断；ring0 路径 main.c:2277、ring3/4 路径 main.c:2344，均位于 auto-reply 之后、recycle 之前）只调用 `xrdp_m3_arl_learn_rx(&info)`：
  - 检查 `arl_learn && !stop && data && size>=14`；取 `src MAC = pkt[6..11]`（`pkt = info->data + info->data_offset`）；
  - 丢弃组播/全零 MAC（计入 `arl_learn_skip`）；
  - vid：帧为 802.1Q（`0x8100`，size>=18）时取 TCI&0x0fff，否则 0；vport = `info->vport & 0x3f`；
  - 先在 cache（64 项）和 pending 队列（16 项）按 `(mac,vid,vport)` 去重；重复直接 skip；用 spinlock 保护，pending 满/已有待处理也 skip；仅入队并 `queue_work`，不做 hash 操作、不睡眠。
- workfn（main.c:3003）：
  - 先 `find`：命中 → 视为已存在，加 cache，`skip++`，**绝不修改**已有项（保护静态项/其他模块的项）；
  - 仅 MISS 时调用 `xrdp_m3_arl_write(mac,vid,vport, sa=FWD, da=FWD, track=true, log=(首个≤8 或每 64 个), tag="learn")`；
  - 成功 `learned++` 并加 cache；失败 `fail++`（失败仅计数/日志，不影响 RX 数据路径）。
- 日志节流：失败/跳过/成功均首个与每 64 条打印（`M3_ARL_LEARN_LOG_EVERY=64`）。
- 退出清理：
  - `xrdp_m3_arl_learn_cleanup()`（main.c:3096，exit 中 `xrdp_m3_cdly_cancel()` 后、free_irq 前调用；stage3 失败路径亦调用）：置 stop、`cancel_work_sync`、`destroy_workqueue`、清 pending/cache；
  - `xrdp_m3_arl_cleanup_tracked()`（main.c:3115，exit 中 free_irq 后调用）：对本 load 新增且仍在表中的项 `drv_hash_rule_remove_index()`，打印 `ARL exit cleanup: removed idx=...` 或 `... remove ... rc=...`；已不存在则跳过。
  - 若 keep 列表溢出（>256 个不同 MAC）或模块被强制卸载/崩溃，超出部分与未清理项在表内**持久**到 reboot/重新 CFE 启动（与现有 ring 持久性相同的说明口径）。
- diag：`DIAG ARL cfg ... tracked=%u learn(learned=.. fail=.. skip=..)`（main.c:2682）；原 `DIAG ARL summary valid=%u/%u` 扫描保持可用，静态/学习项写入成功后 valid 计数应 +1（1024 项容量）。

## 5. p155 产物口径（详见 `port/owrt-test/p155-build.txt`）

- 未 strip ko：`port/xrdp/m3-build/xrdp_m3_probe.ko` 6,522,216 B，sha256 `8560f3fc…f049`（保留完整 DWARF）。
- p152 slack 仅 35,844 B，未 strip 直装超容量约 30 KB；按 lead 批准采用 `aarch64-openwrt-linux-musl-strip --strip-debug`：
  ko 1,611,344 B，sha256 `89c4242e…7262`，只删 13 个 `.debug_*` 段，保留 `.symtab/.strtab`（函数符号/堆栈回溯不受影响，丢源码行号）；embedded/`port/xrdp/xrdp_m3_probe.ko` 均为该 stripped ko。
- p155 ELF：`port/owrt-test/k618p155.elf`（sha256 `f10defae…7532`，43,425,800 B），base `k618p152.elf`，raw 26,689,916 → padded 26,690,048，slack **4,880,388 B**；已复制 `/mnt/c/tftproot/k618p155.elf` + `k618p155.dtb`（取自 p152）。
- 后续构建沿用“build 未 strip → strip --strip-debug → embed”口径；若将来容量允许要恢复与 p152 相同的未 strip 口径，需要先缩减 debug/其他模块。

## 6. 推荐 board-b1 的 p155 参数行（在 p155_run.py P1..P5 基础上追加）

p155_run.py 默认 P1..P5 与 p152 逐字一致（基线回归）。以下为可选追加行（每次只跑一行，单纯归因）：

- **[A] 基线回归**（默认）：不追加 arl 参数。
  - 判据：loaded 行版本 `m3-2026-12-26-p155`、`arl_add_mac= arl_add_vid=0 ... arl_learn=0`；行为与 p152 一致（auto-reply/TX、RX 计数、无新增 ARL 日志）。
- **[B] 静态 ARL 项（host MAC → LAN1 vport2, SA/DA FWD）**：
  `arl_add_mac=20:78:52:c9:7d:3c arl_add_vid=0 arl_add_vport=2 arl_add_sa_action=0 arl_add_da_action=0`
  - 预期：`ARL add: tag=static mac=20:78:52:c9:7d:3c vid=0 vport=2 sa_act=0 da_act=0 op=add rc=0 match=1 idx=<n> ... rd_ok=1`；ext/rd 三字节应为 `00 80 02`（`%*phN` 打印为 3 字节十六进制串，形如 `ext=008002 rd=008002`，以 `rd_ok=1` 与 ext/rd 相等为准）。
  - diag：`DIAG ARL summary valid=` 从 0 变 1（若 base 表为空）；同 MAC 源帧应不再 reason16（SA hit FWD），DA 命中 FWD；RX reason 观察是否退出 16/17。
- **[C] 软件 SA 学习**：`arl_learn=1`（建议先不设 `arl_add_mac`，验证动态路径；也可与 [B] 组合）。
  - 预期：Stage3 见 `arl_learn=1: software SA learn armed ...`；trap 帧源 MAC 首次出现后见 `ARL add: tag=learn ... op=add rc=0 match=1 ... rd_ok=1` 和 `arl_learn: learned total=1 ...`；重复帧 `skip++`（日志首个/每 64）；`DIAG ARL cfg ... learn(learned>=1 fail=0 skip=...)`、`DIAG ARL summary valid=` +N。
  - 注意：不要同时设 `sa_mac`/`sa_flush_ms`（p152 已有软件 SA flush 路径），避免归因混淆；`arl_learn` 只对 trap 上 CPU 的帧生效（若 `vport_sa_miss=0` 且无 TCAM/def_flow trap，则不会有学习机会）。
- **[D] SA trap 变体（可选）**：`arl_add_mac=20:78:52:c9:7d:3c arl_add_vport=3 arl_add_sa_action=1 arl_add_da_action=0`
  - 预期日志 `sa_act=1`、`ext` ext[2]=0x43（vport3 + TRAP）；用于验证 SA 命中后是否被送 CPU（reason 可能为 UNKNOWN_SA 类或 trap 原因）与队列变化。vport=3 对应 LAN2（p140 只确认 LAN1/vport2，若目标口不确定先只用 vport=2）。
- **[E] 叠加 DA miss/TCAM 对照（可选）**：在 [B] 上追加现有参数 `vport_da_miss=1` 或 `tcam_trap=2 tcam_post_lport=1`；或在 [B] 上加 `vport_sa_miss=0 vport_da_miss=0` 比值仅 ARL 命中 vs lookup-miss FORWARD 的差异。
- **[F] 退出清理验证**（不占板即可在 rmmod 轮次看）：卸载时若 [B]/[C] 加过项且仍在表内，应见 `ARL exit cleanup: removed idx=...` 与无 `remove ... rc=` 错误；unloaded 行带 `arl_learn(learned=.. fail=.. skip=..)`。

## 7. 风险 / 未知

1. **DA/CPU MAC 的 vport 归属未板测**：host MAC → vport2（LAN1）来自 p140 观测；board 自身 MAC 的 DA 项应指 CPU/上联 vport 还是 LAN vport 未确认，错误 vport 可能导致丢包/错口转发；建议先只写 host MAC 或用 [C] 从 trap 帧自动学习（学习用 rx vport，若 trap 帧 vport 不是入口 vport 则学错，需用 diag/日志核对 `vport=2`）。
2. **VLAN/SVL**：学习默认 vid=0（SVL）；若硬件在送 CPU 前已剥离/改写 VLAN tag，或 vport 启用了 VLAN 转换，`pkt[12..15]` 解析的 vid 可能与 ARL lookup 的 vid 不一致 → 表项存在但查找 miss；[D]/diag + reason 可验证。`arl_add_vid` 可手工指定 vid 做对照。
3. **静态项时机**：`xrdp_m3_init_flow_vport()` 尾部调用发生在 bridge hash 之后；若 RX 在这之前已开始（Stage3 顺序应保证未开 RX），或 `phy_poll` 触发二次 init_flow_vport，会看到 `op=modify` 重复行；功能幂等但注意日志判读。
4. **学习只加不改**：若 ARL 中已有同 `(mac,vid)` 但 vport/action 不同（例如 stock 或静态项），learn 只 skip 不更新；符合“不覆盖既有项”的安全取舍。
5. **workqueue 上下文**：hash add/modify 在 `xrdp_m3_arl` ordered workqueue 进程上下文执行；RX 路径仅入队，不阻塞 kthread（pending 16 项满时 drop+skip 计数，不反压 RX）。
6. **strip 取舍**：p155 起嵌入 `strip --strip-debug` ko（保留 symtab、丢 DWARF 行号），与 p152 未 strip 不同；若 board 侧 oops 需要源码行号，用 `port/xrdp/m3-build/xrdp_m3_probe.ko`（未 strip 原件）配合解析，或用未 strip 的临时构建。
7. **容量**：p155 后 slack 约 4.88 MB，足够后续 DP4/ND1；若再改回未 strip，每轮需先确认 capacity。
8. **未做**：未实现硬件 SA learning 回调/中断学习（仅软件学习可选路径）；`arl_add_mac` 不支持多 MAC 列表；未改 TCAM/def_flow 语义。
