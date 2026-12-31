# M8 DP3b：稳态 DA/FWD 路径 ARL 扩展设计（p179 初版 → p188 解析器修复）

日期：2026-12-26（p179 初版）、2026-12-30（p188 修复，Asia/Shanghai）
基线：p171（`port/xrdp/xrdp_m3_probe_main.c` @ `m3-2026-12-26-p171`）；p188 在 p179 基础上修复
`arl_add_extra`/`arl_del_mac` 两处 CSV 解析器并升级版本串/独立 loaded 摘要行。仅改
`port/xrdp/xrdp_m3_probe_main.c` 与 runner（`p188_run.py`/`p188_arp.ps1`）；
`xrdp_m3_netdev.c/.h`、`Makefile`、`gen-src/` 未改。
产物（当前板测用）：`port/owrt-test/k618p188.elf`（base=`k618p152.elf`，dtb=`k618p152.dtb`），
`port/owrt-test/p188_run.py`、`port/owrt-test/p188_arp.ps1`、`port/owrt-test/p188-build.txt`。
p179 产物（`k618p179.elf`/`p179_run.py`/`p179-build.txt`）保留不覆盖。

## 1. 目标与范围

p162/p163 板测结论（`docs/plans/M8-dp3-stageA-results.md`）：静态写 host MAC
`00:e0:1a:5c:24:a6` → vport2 后，LAN1 收帧 reason 从 16（`unknown_sa`）全部变为
17（`unknown_da`），说明 SA 已命中、DA 未命中仍 trap CPU；组播/广播（`01:00:5e…`、
`33:33…`、`ff:ff:ff:ff:ff:ff`）与发往板卡自身 MAC 的帧都 DA miss。

DP3b 在此基础上扩展 ARL 写入能力，全部为新增参数、默认 OFF，保持 p155/p171 默认行为逐项等价：

1. `arl_add_extra`：CSV 多静态 ARL 条目（1–16 条），复用 `xrdp_m3_arl_write()`。
2. `arl_mcast_fwd`：`=1` 自动写入 `ff:ff:ff:ff:ff:ff`、`01:00:5e:00:00:00`、
   `33:33:00:00:00:00` 三个组播/广播 DA 项（不硬编码网关/主机 MAC）。
3. `arl_del_mac`（可选实现，已实现）：静态写入前按 `find -> remove_index` 删除指定 ARL 项。
4. 护栏：写失败只计数/打印不 panic；DIAG ARL cfg 与 loaded 行追加字段（向后兼容）；
   退出清理 keep 列表只删除本次 load 新增项；`diag=1 + lport_ports=0` 的
   `DIAG phy_scan skipped` 护栏保持（main.c:6541）。

## 2. 参数表（全部 arm64 只读 0444 module_param）

| 参数 | 类型 | 默认 | 取值/格式 | 说明 |
|---|---|---|---|---|
| `arl_add_mac` | charp | `""` | `aa:bb:cc:dd:ee:ff` | 原有单条静态项（不变）。`arl_add_extra`/`arl_mcast_fwd`/`arl_del_mac` 均未设时，与 p171 行为一致 |
| `arl_add_vid` | int | `0` | `0..4095` | 原参数；也是 extra/mcast 的 vid 缺省值、`arl_del_mac` 的 vid 缺省值 |
| `arl_add_vport` | int | `2` | `0..63` | 原参数；extra/mcast 的 vport 缺省值 |
| `arl_add_sa_action` | int | `0` | `0=FWD,1=TRAP,2=DROP` | 原参数；extra 的 sa_act 缺省值 |
| `arl_add_da_action` | int | `0` | `0=FWD,1=TRAP,2=DROP` | 原参数；extra 的 da_act 缺省值 |
| `arl_learn` | int | `0` | `0/1` | 原参数；软件 SA 学习 |
| `arl_add_extra` | charp | `""` | `mac[:vid[:vport[:sa_act[:da_act]]]][;...]`，1–16 条 | 多静态 ARL 条目。每字段严格校验：MAC 必须 17 字符 `xx:xx:xx:xx:xx:xx`（hex 大小写均可），vid `0..4095`，vport `0..63`，sa/da `0..2`；缺省字段回落到 `arl_add_vid`/`arl_add_vport`/`arl_add_sa_action`/`arl_add_da_action`。空条目、`;` 结尾、MAC 后 >4 个可选字段（总字段 >5）、>16 条、非数字十进制、超范围、MAC 后第 18 字符非 `:` 均返回 `-EINVAL` 并 `pr_err` 原因。p188 修正：MAC 固定取每条目前 17 字符（MAC 自身含 5 个 `:`），仅对第 18 字符之后的余串按 `:` 拆 0–4 个可选字段。组播/广播 MAC 可作为 key（如 `ff:ff:ff:ff:ff:ff`、`01:00:5e:7f:ff:fa`） |
| `arl_mcast_fwd` | int | `0` | `0/1` | `=1` 自动写 3 条：`ff:ff:ff:ff:ff:ff`、`01:00:5e:00:00:00`、`33:33:00:00:00:00`；vid=`arl_add_vid`，vport=`arl_add_vport`，sa=da=0（FWD）；日志 tag=`mcast`/`mcast2`/`mcast3`。其它值 `-EINVAL` |
| `arl_del_mac` | charp | `""` | `mac[:vid][;...]`，1–16 条 | 在静态写入前执行 `drv_hash_find(HASH_TABLE_ARL)` → 命中则 `drv_hash_rule_remove_index()`；p188 修正：每条目前 17 字符为 MAC，若还有余串必须紧接 `:vid`（仅 1 个可选字段；多于一个 `:` 报 `too many fields (max 2)`），vid 缺省=`arl_add_vid`（`0..4095`）。空条目/末尾 `;`/>2 字段/>16 条/非法 MAC/超范围均 `-EINVAL` 并 `pr_err`。不存在时打印 `op=absent`，不算错误 |

注意：ARL 的 `keep`（track）列表只针对“本次 load 写入的条目”；`arl_del_mac` 删除的是
已有/手写条目（一次性），不会在退出时恢复，也不计入 track。

## 3. `main.c` 改动行号清单（已更新为 p188 当前源码行号）

- `98`：`XRD_M3_VERSION "m3-2026-12-30-p188"`。
- `349–357`：新增 3 个参数定义与 `MODULE_PARM_DESC`（`arl_add_extra` 349–351，
  `arl_mcast_fwd` 352–354，`arl_del_mac` 355–357）。
- `751–753`：`M3_ARL_TRACK_MAX 256 -> 512`；新增 `M3_ARL_EXTRA_MAX 16`、`M3_ARL_DEL_MAX 16`。
- `910–920`：`struct xrdp_m3_arl_static_req {mac[6], vid, vport, sa_action, da_action}`、
  `struct xrdp_m3_arl_del_req {mac[6], vid}`。
- `910–920`：`g_arl_static_armed`、`g_arl_extra[16]/g_arl_extra_cnt`、
  `g_arl_del[16]/g_arl_del_cnt`、`g_arl_extra_summary[128]`、`g_arl_del_summary[128]`、
  `g_arl_add_fail`、`g_arl_del_err`。`g_arl_track` 数组随 `M3_ARL_TRACK_MAX` 扩到 512。
- `2769–2809`：`xrdp_m3_diag_arl()`。`DIAG ARL cfg` 格式串（2798）保持原有字段顺序，
  行尾追加：` extra=%u mcast_fwd=%d keep=%u keep_max=%u add_fail=%d del_err=%d`
  （`extra=arl_add_extra` 有效条数，`mcast_fwd=0/1`，`keep=g_arl_track_n` 当前已跟踪数，
  `keep_max=512`，`add_fail`/`del_err` 为新增失败/删除错误计数）。
- `2982–3001`：`xrdp_m3_arl_parse_dec()`（纯十进制、长度 1..9、逐位上界检查）；
  `3002–3033`：`xrdp_m3_arl_parse_mac_tok()`（严格 17 字符 MAC）。
- `3034–3045`：`xrdp_m3_arl_csv_summary()`：空串打印 `-`，<128 字节原样打印，否则
  `<NNB>` 长度摘要（用于 loaded 行/独立摘要行）。
- `3046–3166`：`xrdp_m3_arl_parse_extra()`：分号分隔条目；每条目前 17 字符为 MAC
  （`mac_tok`），第 18 字符必须为 `:`，余串按 `:` 拆 0–4 个可选字段（vid/vport/sa/da）；
  最多 16 条，缺省回落原参数，严格错误信息（p188 修复）。
- `3167–3237`：`xrdp_m3_arl_parse_del()`：同样固定前 17 字符 MAC + 可选 `:vid`，最多 16 条，
  严格校验（p188 修复）。
- `3238–3303`：`xrdp_m3_arl_parse_params()`：新增 `arl_mcast_fwd` ∈ {0,1} 校验，
  调用 `parse_extra`/`parse_del`，生成摘要，计算
  `g_arl_static_armed = g_arl_add_mac_valid || g_arl_extra_cnt || arl_mcast_fwd || g_arl_del_cnt`；
  原 `arl_add_mac`/`arl_*`/`arl_learn` 校验顺序与报错不变。
- `3516–3564`：`xrdp_m3_arl_cleanup_tracked()`：清理逻辑不变；仅把汇总打印条件从
  `n || errs` 扩为 `n || errs || g_arl_static_armed`，使仅静态/extra/mcast/del 的 load
  退出时也打印 `ARL exit cleanup: tracked=.. removed=.. errors=..`。只按 `g_arl_track`
  中本次 load 写入的 (mac,vid) 删除；之前 load 留下的静态项不在列表中，不删除。
- `3578–3806`：新增 `xrdp_m3_arl_apply_static()`，顺序：
  1. `arl_del_mac`：`drv_hash_find` → 命中则 `drv_hash_rule_remove_index`；日志
     `xrdp_m3: ARL del: tag=del mac=%pM vid=%u op=absent|remove|find_err|remove_err rc=%d match=%d idx=%u`；
     失败/不存在只计数打印。
  2. `arl_add_mac`：`xrdp_m3_arl_write(mac, vid, vport, sa, da, true, true, "static")`
     （与 p171 完全相同的调用、日志 `ARL add: tag=static ... op=add|modify rc= match= idx= ext= rd= rd_ok=`）；
     失败时 `atomic_inc(&g_arl_add_fail)` 并打印原 pr_err。
  3. `arl_add_extra`：逐条 `xrdp_m3_arl_write(..., "static1".."static16")`，
     复用 `ARL add:` 日志（tag=staticN）并加入 keep 列表；失败只计数/打印。
  4. `arl_mcast_fwd=1`：依次写 `ff:ff:ff:ff:ff:ff`、`01:00:5e:00:00:00`、
     `33:33:00:00:00:00`，tag=`mcast`/`mcast2`/`mcast3`，vid=`arl_add_vid & 0xfff`，
     vport=`arl_add_vport & 0x3f`，sa=da=0（FWD，ext=008002 当默认 vid0/vport2）；失败只计数/打印。
- `3965–3966`：`xrdp_m3_init_flow_vport()` 尾部，`if (g_arl_static_armed) xrdp_m3_arl_apply_static();`
  （替换 p171 的单条 `g_arl_add_mac_valid` 块，位置仍为 Stage3 LPORT OK 之后）。
- `10853–10875`：原 loaded 行（`pr_info("xrdp_m3: %s loaded ...")`）字段顺序不变，仅行尾追加：
  ` arl_add_extra=%s arl_add_extra_cnt=%u arl_mcast_fwd=%d arl_del_mac=%s`
  （extra/del 传 128 字节摘要）。
- `10876–10878`（p188 新增）：独立摘要行
  `pr_info("xrdp_m3: dp3b loaded arl_add_extra=%s cnt=%u mcast_fwd=%d arl_del_mac=%s\n", ...)`，
  避免原 loaded 单行超过串口控制台 1024 B 截断导致尾部字段在 console 不可见。
- `11253`：退出顺序不变：`xrdp_m3_netdev_exit();` → `xrdp_m3_arl_cleanup_tracked();`。
- `6639`：`diag=1 + lport_ports=0` 的 `DIAG phy_scan skipped` 护栏保持原样。

## 4. keep 列表上限改动

`M3_ARL_TRACK_MAX` 由 256 提到 512。理由：本次 load 最多新增 1（单条）+ 16（extra）+
3（mcast）+ 256（learned）= 276 条，256 不够；512 给出余量且每个条目仅 8 字节
（mac[6]+vid[2]），静态数组增加 2 KiB BSS。`xrdp_m3_arl_track_add()` 仍按 (mac,vid)
去重；满时仍打印一次 `ARL track table full (512)` 警告，退出不删除溢出后新增条目。
所有 extra/mcast/static 写入都传 `track=true`，与 learned 项共用同一 keep 列表，
退出时统一按 `drv_hash_find` + `drv_hash_rule_remove_index` 清理。

## 5. 与 p171 的默认等价性

当 `arl_add_extra=""`（默认）、`arl_mcast_fwd=0`（默认）、`arl_del_mac=""`（默认）时：

- `g_arl_static_armed == g_arl_add_mac_valid`，`apply_static()` 只执行第 2 步，且该步
  对 `xrdp_m3_arl_write()` 的参数、调用时机（Stage3 尾部）、日志文本、track 行为与 p171
  逐项相同（新增的只有失败时的 `g_arl_add_fail++`，不改变日志/返回值/控制流）。
- `arl_add_mac=""` 且其它新参数默认时，`g_arl_static_armed=false`，完全不走静态写入，
  退出清理条件同 p171 的 `n || errs`（`g_arl_static_armed=false`）。
- `DIAG ARL cfg` 原字段名称与顺序完全保留，仅在行尾新增字段；loaded 行同样只在行尾
  追加（`arl_add_extra=- arl_add_extra_cnt=0 arl_mcast_fwd=0 arl_del_mac=-`）。
- `arl_learn`、`vport_sa/da_lookup/miss`、netdev、PHY、per-lport TX 逻辑未触及。
- `p179_run.py` 仅 TAG 字符串（p171→p179、P171→P179）与头部注释变化，程序体与
  `p171_run.py` 逐行一致（P1..P5 默认参数不变）。

## 6. 构建/产物摘要

详见 `port/owrt-test/p179-build.txt`。要点：

本节更新为当前 p188 构建/产物；详见 `port/owrt-test/p188-build.txt`，p179 历史值见 `p179-build.txt`。

- 构建：`BUILD_RC=0`；`port/xrdp/logs/m3-build-p188.log` sha256
  `ceac3048cae55f9146642adb1b63c9fa6d6c7e7262c337beb7c6f42e5e392942`
  （36 行，与 p171/p179 log 逐字节相同：main.c 编译 0 error/0 warning（仅同源头文件
  `bdmf_system_common.h` 限定符与 `FIELD_GET` redefined 警告）+ modpost 预期
  `missing MODULE_DESCRIPTION()`）；unresolved=0；`nm -u` 140 个
  （`port/xrdp/logs/p188-nm-u.txt`，含 `memchr`、`strchr`）。
- 说明：p188 构建时 `port/xrdp/modules.order` 缺失且 `m3-build` 目标文件被并发清理，
  首次 make 做了完整重编（109 个 gen-src 对象）；最终增量重编日志覆盖为 36 行。
  当前 `port/xrdp/m3-build/modules.order` sha256 `82ad96ec…34293`（16 B）。
- unstripped：`port/xrdp/m3-build/xrdp_m3_probe.ko` 6705008 B，
  sha256 `76ffd813b5e20434bf4f7a7f0c654182ff4cbc97be6e7b0e32f7e813f92f0b0c`。
- stripped：`port/xrdp/xrdp_m3_probe.ko` 1664576 B，
  sha256 `8904217009a9557650c0b71419fd79b511da156a10b13c5ce599601001ec23e0`
  （`--strip-debug`）。
- `k618p188.elf`：43425800 B，sha256 `27951f4519244cc13eda06015bb6ac79609bc071ab115b1f2cc01abdba6ed63e`，
  md5 `41a6349b6469925eada66251c26edb2b`（base `k618p152.elf`，
  base sha256 `0e374758…faed`；entries 795 不变，raw=26743148，padded=26743296，
  capacity=31570436，**slack=4827140**；post-initramfs preserved 1274528 B）。
- `k618p188.dtb`：7665 B，sha256 `621fdcc94c82684f4c4a5bf59a97e72b30a73cd6d732ca8e8219a3e54f63cf15`
  （= `k618p152.dtb`）。
- 嵌入 ko 回读：1664576 B，sha256 `89042170…1ec23e0` == stripped ko；ELF prefix/cpio/
  post-initramfs 校验全部 OK；`/mnt/c/tftproot/k618p188.elf` 与 `.dtb` 已就位且 sha256 一致。

## 7. 风险与未验证项

- 未上板（按任务要求不碰串口/TFTP/HA/板卡）：所有运行期行为（ARL 写入是否匹配、
  dsvp 命中、FWD 路径、组播 key 语义、keep 清理）**未实机验证**。
- ARL hash 表是否对组播前缀（`01:00:5e:00:00:00`、`33:33:00:00:00:00`）做前缀/掩码
  匹配未知；最可能是按 `(mac,vid)` 精确 key。若只精确匹配，`arl_mcast_fwd=1` 仅对
  DA 恰为这三个 MAC 的帧生效，`01:00:5e:7f:ff:fa` 等普通组播仍会 DA miss（reason=17）。
  需板测用精确项对照确认（见 §8）。
- `arl_add_extra` 写入的是 `(mac,vid)` key + `(vport,sa_act,da_act)` ext；若同 MAC 多 vid
  或与已有项冲突，`xrdp_m3_arl_write()` 的 `op=add|modify` 路径沿用 p171 行为。
- 组播/广播项 `sa=da=FWD` 时是否会被硬件当作“静态主机项”覆盖其他端口/未知行为未知；
  keep 清理在退出时删除本次新增项，若退出前其他模块也用了同 key，可能被一并删除
  （与 p171 静态项清理同一限制，仅在本次 load track 列表内）。
- `arl_del_mac` 会删除已有 ARL 项（包括之前 load 留下的）；该删除不记入 track，退出
  不恢复。若误删静态关键项可能导致丢帧/回退，仅建议板测显式使用。
- `M3_ARL_TRACK_MAX` 256→512 只扩大 BSS 2 KiB，不影响 ABI/模块布局；但需要板测确认
  512 项配置下 ARL 表容量/资源无问题（p171 表容量参数量级远大于 512）。
- 计数 `add_fail`/`del_err` 为本次 load 累计，重置于每次 load；不会自动清 ARL 表。
- 与原 `arl_add_mac` 单条路径唯一差别：失败时也累加 `add_fail`（DIAG 可见），
  以及 loaded/DIAG 行尾追加字段；对按旧格式 grep 的脚本，需按行尾新增项解析
  （旧字段前缀不变，`awk` 固定列脚本若取全行会多出末尾字段）。

## 8. 推荐 board-b1 验证顺序（`p179_run.py` P5 行）

P1..P5 默认与 p155/p171 一致，先做 [A]，再按需替换 P5：

- **[A] 默认回归**：`P5='link_cfg=0 phy_init=0 phy_poll=0'`
  确认 p171/p155 行为不变；loaded 行尾应有
  `arl_add_extra=- arl_add_extra_cnt=0 arl_mcast_fwd=0 arl_del_mac=-`；
  `DIAG ARL cfg ... extra=0 mcast_fwd=0 keep=N keep_max=512 add_fail=0 del_err=0`
  （原字段顺序不变）。
- **[B] 多静态项 + DA 命中测试**：
  `P5='link_cfg=0 phy_init=0 phy_poll=0 arl_add_extra="00:e0:1a:5c:24:a6:0:2:0:0;aa:bb:cc:dd:ee:02:0:2:0:0"'`
  预期两条 `ARL add: tag=static1 ... mac=00:e0:1a:5c:24:a6 ... ext=008002 rd=008002 rd_ok=1`
  与 `tag=static2 ...`；`DIAG ARL summary valid` 增加 2；`keep=2`；LAN1 注入目的 MAC
  `00:e0:1a:5c:24:a6` 的帧应从 reason=17 变为 **不再 trap CPU / reason 命中 DA FWD**
  （若仍 17，记录 CPU trap 计数与 `DIAG ARL[..]` 行）。
- **[C] 组播/广播自动项测试**：
  `P5='link_cfg=0 phy_init=0 phy_poll=0 arl_mcast_fwd=1 arl_add_vport=2'`
  预期 `ARL add: tag=mcast mac=ff:ff:ff:ff:ff:ff ext=008002 rd_ok=1`、
  `tag=mcast2 mac=01:00:5e:00:00:00`、`tag=mcast3 mac=33:33:00:00:00:00`；
  观察项：
  1) 发广播/ARP（DA=`ff:ff:ff:ff:ff:ff`）：若 ARL 按精确 MAC，应 DA 命中 FWD（不再 reason=17）。
  2) 发 DA 恰为 `01:00:5e:00:00:00` / `33:33:00:00:00:00` 的构造帧（若板测工具可造）：
     观察是否命中。
  3) 发普通组播（DA=`01:00:5e:7f:ff:fa`）：若仍为 reason=17/17 类 DA miss，说明前缀项
     不覆盖普通组播，ARL 为精确匹配 → 需要用 [D] 精确项或 `def_flow_action` 方案处理。
  4) 对照 `DIAG ARL summary valid` 与 CPU trap reason 分布；`DIAG ARL cfg` 中
     `mcast_fwd=1 keep=3`。
- **[D] 精确组播 CSV + 删除清理**：
  `P5='link_cfg=0 phy_init=0 phy_poll=0 arl_add_extra="01:00:5e:7f:ff:fa:0:2:0:0" arl_del_mac="aa:bb:cc:dd:ee:ff"'`
  预期先打印 `ARL del: tag=del ... op=remove|absent ...`，再打印 `tag=static1 ...
  mac=01:00:5e:7f:ff:fa`；若 `op=find_err` 记录 rc；成功写入后对 DA=`01:00:5e:7f:ff:fa`
  的帧应 DA 命中（若硬件桥接允许）。
- **[E] 与 `arl_learn=1` 组合 + 退出清理**：
  在 [B]/[C] 基础上加 `arl_learn=1`，卸载模块后检查 `ARL exit cleanup: tracked=..
  removed=.. errors=0`（含本次 static/extra/mcast/learned），再次加载默认测试时
  `DIAG ARL summary valid` 应不残留上次 load 的 ARL 项（之前 load 留下的既有静态项保留）。

所有测试若出现写失败（`rc!=0` / `rd_ok=0`）只应看到 `pr_err` 与 `add_fail`/`del_err`
递增，模块不得 Oops/panic；若有异常立即回传 `dmesg` 中 `xrdp_m3:` 行与 `DIAG ARL` 行。

## 9. 产物位置

- 当前（p188）：`port/owrt-test/k618p188.elf` / `k618p188.dtb`（另已拷到
  `/mnt/c/tftproot/k618p188.elf` / `.dtb`）
- `port/owrt-test/p188_run.py`、`port/owrt-test/p188_arp.ps1`、`port/owrt-test/p188-build.txt`
- 历史 p179：`port/owrt-test/k618p179.elf` / `k618p179.dtb`、`p179_run.py`、`p179-build.txt`
- `docs/plans/M8-dp3b-design.md`（本文件，含 p188 修复）
- 未 strip：`port/xrdp/m3-build/xrdp_m3_probe.ko`；strip 后：`port/xrdp/xrdp_m3_probe.ko`
- 日志：`port/xrdp/logs/m3-build-p188.log`、`port/xrdp/logs/p188-nm-u.txt`、
  `port/owrt-test/logs/p188-parser-test.log`
- 本地解析器单测：`port/owrt-test/p188_parser_test.py`（从 main.c 抽取真实解析函数编译运行）

## 10. p188 解析器修复与回归说明

### 10.1 板测失败根因（p179）

- `arl_add_extra`：旧实现把整条 `mac:vid:vport:sa:da` 按 `:` 拆，MAC 自身含 5 个 `:` →
  任意合法 MAC 都会得到 >5 字段，报 `invalid arl_add_extra entry #1: too many fields
  (max 5)` / `-EINVAL`（p179b）。
- `arl_del_mac`：旧实现用 `memchr(p, ':', tlen)` 找第一个 `:` 截 MAC，得到长度 2 →
  必报 `bad mac (expect xx:xx:xx:xx:xx:xx[:vid])`（p179d）。
- 串口旁证：原 loaded 单行 >1024 B，console 截断在 `arl_add_extra_c` 后，尾部字段看不到（p179e）。

### 10.2 修复实现

1. `xrdp_m3_arl_parse_extra()`（main.c:3046–3166）：
   - 分号切分条目；空串/空条目/末尾 `;`/空中间条目错误信息保持。
   - 每条目前 17 字符固定调用 `xrdp_m3_arl_parse_mac_tok(p, 17, mac)`；
     `tlen > 17` 时要求 `p[17] == ':'`，否则 `bad separator after MAC (expect ':')`。
   - 仅对 `p+18 .. p+tlen` 余串按 `:` 切最多 4 个字段（f[4]）；第 5 个可选字段报
     `too many fields (max 4 optional fields after mac)`。
   - 依次解析 f[0]=vid(0..0x0fff)、f[1]=vport(0..63)、f[2]=sa(0..2)、f[3]=da(0..2)，
     缺省回落 `arl_add_vid/vport/sa_action/da_action`；错误信息沿用原风格。
   - `mac:`（空 vid）→ `vid range 0..4095`；空字段同样报对应范围错误；上限 16 条保持。
2. `xrdp_m3_arl_parse_del()`（main.c:3167–3237）：
   - 同样固定前 17 字符 MAC + `tlen>17` 要求 `p[17]==':'`；
   - 余串仅允许 `:vid`（若余串再含 `:` 报 `too many fields (max 2)`）；
   - vid 0..0x0fff，缺省 `arl_add_vid`；上限 16 条保持。
3. 版本与日志：
   - `XRD_M3_VERSION` 升为 `m3-2026-12-30-p188`（main.c:98）。
   - 原 loaded 行字段顺序/内容不变（仅尾部追加字段仍在），p188 另加独立行
     `xrdp_m3: dp3b loaded arl_add_extra=%s cnt=%u mcast_fwd=%d arl_del_mac=%s`（main.c:10876），
     便于 console/dmesg 核对；长 extra 在摘要中显示 `<NNB>`。
4. 同次构建还移除了共享源码 XFI probe 中两个未用局部变量（`psrampkt`、`ddrdrop`，仅消
   `-Wunused-variable`），不改变行为。注意：p188 源码包含并发其他代理在共享 main.c 中
   合入的 XFI/per-lport 改动（非本任务引入），已原样保留。

### 10.3 本地解析器单测

`port/owrt-test/p188_parser_test.py` 从 main.c 抽取真实 `parse_dec`/`parse_mac_tok`/
`pure_hexval`/`parse_extra`/`parse_del` 编译为 host 程序（gcc），结果日志
`port/owrt-test/logs/p188-parser-test.log`：37 用例，39 PASS / 0 FAIL。覆盖必测：

- `00:e0:1a:5c:24:a6:0:2:0:0;aa:bb:cc:dd:ee:02:0:2:0:0` → 2 条，vid0/vport2/sa0/da0，ext=008002；
- `01:00:5e:7f:ff:fa:0:2:0:0` → 1 条组播精确 key；
- `aa:bb:cc:dd:ee:ff` → 1 条，缺省 vid0/vport2/sa0/da0；
- `aa:bb:cc:dd:ee:ff:0` → 1 条 vid0；
- 边界 vport63/sa=2/da=2/vid=4095 通过；vport64/sa3/da3/vid4096 拒绝；
- 16 条通过、17 条拒绝；空串/空条目/末尾 `;`/中间空条目/5 个可选字段/MAC 后非 `:`/短 MAC/
  非 hex/空 vid 全部 `-EINVAL`；`arl_del_mac` 同样覆盖合法 `mac`、`mac:vid` 与坏输入。

### 10.4 Runner 变更（`p188_run.py` / `p188_arp.ps1`）

- 复制 `p179_run.py`，TAG 默认 `p188`，sentinel 改 `P188*`；loaded marker 匹配独立常量
  `LOADED_MARKER`（默认 `m3-2026-12-30-p188 loaded`）。
- `P2_EXTRA`：默认 `max_pkts=0`，追加到 P2 末尾（覆盖 P1 的 `max_pkts=64`），避免 p165
  已知 RXQ3 早屏蔽/ring0 饱和影响 auto-reply 观察；设 `P2_EXTRA=''` 可完全复现 p179 P2。
- `GO_AFTER_LPORT=1`：GO 文件不在 insmod 前写，而是等 console 出现
  `RX ready + LPORT bring-up OK`（stage3 complete）后立即写；若 stage3 超时也会写 GO
  再退出以防 PowerShell 挂等。
- `p188_arp.ps1`：由 `p134_arp.ps1` 复制，仅新增 `-GoWaitMs`（默认 15000 ms，兼容旧行为；
  GO_AFTER_LPORT=1 时 runner 传 `(STAGE3_TIMEOUT+10)*1000`），避免 LPORT 慢时 PS 15s
  超时提前发 ARP。
- `P5_OVERRIDE` 保留；P1/P5 默认与 p155/p171 一致；头部注释给出 [A]–[F] 推荐参数行。

### 10.5 风险/未验证项（p188 增补）

- 未上板：p188 仅完成 host 侧解析单测与构建/repack/回读校验；需 board-b1 复跑
  p188a（A 默认回归）、p188b（B 多静态 + DA 命中 + reason17 auto-reply）、
  p188d（D 精确组播 + del remove/absent）。
- p188 源码包含共享工作区 XFI p2 改动（其他代理），虽然 A 回归应仍通过，但若 p188a
  出现与 p179a 不同的 XFI/PHY 行，需对照 p179 与当前 HEAD 差异分辨。
- `GO_AFTER_LPORT=1` 时 GO 后置，capture HoldMs 从 GO 起计 46s；若 LPORT 就绪耗时超过
  STAGE3_TIMEOUT 或 capture 脚本启动异常，仍以 runner/console 日志判读。
