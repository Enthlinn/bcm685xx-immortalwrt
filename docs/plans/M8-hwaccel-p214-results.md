# M8 hwaccel p214 results / plan — E5 single-variable matrix (TX_FLOW idx & actions)

## 0. 结论/更正（承接 rootcause §13）

- `0x1fc0` 动作表为**大端 u16**（`24 50` → 0x2450 已初始化；`50 24` 小端读为 0x5024 是 NOP 填充）。
  已修正 `docs/plans/M8-hwaccel-p213-results.md` 的端序表述；H7 证伪。
- `TX_FLOW` 真实索引 = `(u16 @ ctx+442) & 0x1ff` =
  `to_lan(bit0) | (tc<<4) | (egress_cpu_vport<<7) | ((tx_flow & 1)<<8)`（byte58/byte59 小端 u16）。
  - p212-b/c（`to_lan=1, tx_flow=2`）→ idx=1；冷启 `TX_FLOW[1]=0x40`（VALID=0）→ `0x25b4`
    跳 `0x23ec→0x23a8` 静默丢（不 trap、不写 BBH、无计数）。
  - p212-d0/d1（`to_lan=0, tx_flow=0`）→ idx=0；`TX_FLOW[0]=0xa0`（VALID=1, qptr=32）
    已过 `0x25b4`，失败点在 `0x25b8–0x2668` 或 `r30[15:8]==1` 状态闸（0x2674）/ `r17` bit23。
  - actions 编码：驱动 `e5_actions` 是 **rdpa_fc_action 位图**，经 `_map_rdpa_to_rdd_actions()`
    转 RDD `ACTION_ID_*`；`8`=rdpa reserved 无映射（→0），`2`=POLICER（0x1de4 快捷分支），
    `4`=TTL→RDD bit2→表项2=0x0b80，`0x20`=NAT→NAT_DS/NAT_US，`0x2000`=SPDSVC→RDD bit3→
    表项3=0x12b0，且 `0x266c` bit3→`0x2944`；`0x200`=dslite，仅在 DS（`e5_dir=0`）映射为
    RDD DEFAULT bit13→表项13=0x1038。
  - 与 lead 提示核对：§13.5 的 P214-F（`0x2000`）走 **entry3=0x12b0 → 0x266c→0x2944**，
    不是 entry13=0x1038；要探 entry13 需 `actions=0x200 + e5_dir=0`，已额外提供可选 F2。

## 1. p214 改动

- 源文件：`port/xrdp/xrdp_m3_probe_main.c`（只改此文件；未 commit）。
  - 版本：`m3-2026-12-31-p214`。
  - 新模块参数 `e5_fill_txf1`（int，默认 0，0644）：非 0 时在 stage3
    `xrdp_m3_apply_3tup()` 之后、netdev/tx 流量前调用 `xrdp_m3_p214_fill_txf1()`，
    只写 `TX_FLOW[1]` qptr=1 + VALID=1，回读打印：
    `xrdp_m3: p214 txflow prefill: e5_fill_txf1=1 idx=1 valid=1 qptr=1 raw=0x81`。
    不改 `0/0x100/0x101/0x102/0x105` 原值。
  - 手动等效命令（已有 debugfs，0200）：`echo "1 1 1" > /sys/kernel/debug/xrdp_m3/txflow_fill`；
    读回：`cat txflow_dump` / `cat rnr_dmem`（p213 只读探针仍在）。
- 构建链：base `k618p213.elf`（sha256 `0de8816b…2feb5`，含 rnr_dmem/bbh_cnt）→
  `p214_build.py` 用同一 `xrdp_m3_probe.p214.ko` 替换 6 个 overlay 的 60-xrdp-m3 生成 6 个 ELF，
  其余 entry 逐 raw 保留；DTB = `k618p213.dtb`（sha256 `910816d4…29c5`，= `3e9ecab1…`）。
- 编译：BUILD_RC=0，main.c warning=0（仅 2 个 vendor include warning + modpost
  missing MODULE_DESCRIPTION）；nm -u=154；版本串 p214=1 处。
  - unstripped ko `port/xrdp/m3-build/xrdp_m3_probe.ko` 7,144,640 B（见 p214-build.txt），
    md5 `06c06a82…` sha256 `a883eda6…`
  - stripped ko `port/xrdp/xrdp_m3_probe.p214.ko` 1,789,072 B
    md5 `9e92298f0b635832eb7200b58ce23864` sha256
    `a3380389d3c3bbbc5a71227c55f1fcfce370a12c298b31b258787fc949fb679a`
  - overlay 仅 1 个变量不同（F2 额外 `e5_dir=0`）；其余参数同 p210/p213：
    `e5_enable=1 ffc=1 def_flow_mode=1 def_flow_sel=0 def_flow_extra=0 m2_flow_sel_mask=0
    tx_qos_map=1 e5_3tup=1 e5_phy_egress=0 e5_fwd_action=0 e5_qos_method=0 e5_tc=0
    e5_l2_offset=18 e5_l2_hdr_size=14 e5_l2_tags=-1 e5_ttl=0
    e5_l2_dst_mac=00:e0:1a:5c:24:a6 e5_l2_src_mac=20:78:52:c9:7d:3c`。

## 2. 矩阵（每个 variant 独立 ELF+overlay，建议顺序 A→C→D→F→B，F2 可选）

| 变体 | 关键参数（相对 p213 基线） | TX_FLOW idx（公式） | 动作表 handler/路径 | 预期与判定 |
|---|---|---|---|---|
| **p214A** | `e5_to_lan=1 e5_tx_flow=2 e5_actions=0 e5_fill_txf1=1` | `(0x0201)&0x1ff = 1`；boot 预填 `TX_FLOW[1]=0x81` VALID/qptr1 | actions=0 → 0x2450 header_update | 出帧/BBH_TX/重写帧出现→确认仅 `TX_FLOW[1]` VALID 卡住；仍 0 出口→0x25b4 之后或 r30/r17 闸 |
| **p214C** | `e5_to_lan=1 e5_tx_flow=3 e5_actions=0 e5_fill_txf1=0` | `(0x0301)&0x1ff = 0x101`；基线 `0x80` VALID qptr=0（不填） | actions=0 → 0x2450 | 不经 fill 直接走已有 VALID 0x101；出帧→valid 门独立成立；若 A 出/C 不出，查 qptr0 vs 1 或 idx 公式 |
| **p214D** | `e5_to_lan=0 e5_tx_flow=2 e5_actions=4 e5_fill_txf1=0` | `(0x0200)&0x1ff = 0`；`TX_FLOW[0]=0xa0` VALID qptr32 | rdpa TTL→RDD bit2→entry2=0x0b80（绕开 0x2450） | 出现出帧/计数变化→TTL handler 能走到发送，说明 0x2450 路径缺步骤；仍无→失败在分派前/后共同闸 |
| **p214F** | `e5_to_lan=0 e5_tx_flow=2 e5_actions=0x2000 e5_fill_txf1=0` | idx=0 | rdpa SPDSVC→RDD bit3→entry3=0x12b0；`0x266c` bit3→**0x2944** | 出现计数/出口变化→分派到达且 0x2944 路径有动作；无变化→可能未到 0x1df8 或 SPDSVC 路径无出口 |
| **p214F2**（可选） | `e5_to_lan=0 e5_tx_flow=2 e5_actions=0x200 e5_dir=0 e5_fill_txf1=0` | idx=0 | dslite in DS→RDD bit13 DEFAULT→entry13=**0x1038** | 直接探 DEFAULT handler（区别于 F 的 0x12b0/0x2944） |
| **p214B**（负对照） | `e5_to_lan=0 e5_tx_flow=3 e5_actions=0 e5_fill_txf1=0` | `(0x0300)&0x1ff = 0x100`；`TX_FLOW[0x100]=0x40` INVALID | actions=0 → 0x2450 | 预测命中计数增长但静默无出口（0x25b4 丢）；若出现出口则索引公式/语义有误 |

统一判据/采集（每轮）：
- 发 5 个匹配 key1/key2 的包（同 p207c）；**命中后等 ≥360 s** 再读 `m2_natc`（hit/bytes 延迟 8–15 s，
  实测可滞后约 300 s），同时收 `m2_natc`/`m2_fc`/`/proc/net/dev`/`bbh_cnt`/`txflow_dump`/`rnr_dmem`、dmesg。
- 命中判据：`m2_natc hit=5 bytes=320`（30 帧→hit=30/1920）。
- 成功出帧判据：目标口 pktmon 抓到 5 个 L2 重写帧
  （DA=`00:e0:1a:5c:24:a6` SA=`20:78:52:c9:7d:3c`，ethertype 0800，内层 src/dst IP 保持），
  且入口 rx/r2/r41/Rx#/various[80/81] 不增、0 Oops。
- A/D/F 注意：`txflow_dump` 冷启 idx1=0x81（A 预填）、idx0=0xa0、idx0x101=0x80、idx0x100=0x40；
  A boot 日志应出现 `p214 txflow prefill ... idx=1 valid=1 qptr=1 raw=0x81`。
- C 备注：0x101 基线为 VALID qptr=0（不是 qptr=1；`txflow_fill` 保留项不写 0x101）。
  如 C 无出口且怀疑 qptr0，建议下一轮单独实验覆盖 0x101 qptr=1，不要与 A 混为一谈。

## 3. 产物（`port/owrt-test/`；已拷 `/mnt/c/tftproot/` 与路由器 `/tmp/tftp/`，sha 已核）

全部 ELF 43,425,800 B；全部 DTB 7,661 B md5 `3e9ecab17c3cfdecfec12f151f0342bc`
sha256 `910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5`。
每个 ELF entries=801 real=800；raw/padded/slack 见 `p214-build.txt`（slack=2,674,180）。

| ELF | md5 | sha256 |
|---|---|---|
| k618p214A.elf | `951a8ff8c626da283cc23452040cf21c` | `b05cdcbf4bb6091f463356c6479bb8dc33b33cf43e66e223525e0ef212d4b3af` |
| k618p214C.elf | `a0098a06228db6acc54f30544cbd34a9` | `65a1ed29ec946d142e4698f0d704c8d6adcf0afddd578f63b9b877ec4e9b2171` |
| k618p214D.elf | `54e243898854962aac890d06d69ef8f7` | `88e725aa93f1c238b6247007088fb349048299878809b3ece37bdcf068be418c` |
| k618p214F.elf | `4ec0bb7c6f8cadc6a0cdfd25a922916f` | `0bac661b6f9ac0aa768c0a353940ce64d98cb22f6b00c3e11f502e78f108176e` |
| k618p214F2.elf | `e2f44eccf8d9a5f9d21f8a673e54c1c3` | `9f5ce75de485dc80713fb1adfc634c9a09865e0241007ecbb61be9a5fbc05d94` |
| k618p214B.elf | `c33d8e43f43caab05403c2f3136753f5` | `424f5f381dd72066032a518e14b067234372253830e59bf97d33e804b8cf2b80` |
| xrdp_m3_probe.p214.ko | `9e92298f0b635832eb7200b58ce23864` | `a3380389d3c3bbbc5a71227c55f1fcfce370a12c298b31b258787fc949fb679a` |

overlay sha256：A `22f381ab…` (1612 B)、C `7f65b7d6…` (1586 B)、D `5df737af…` (1621 B)、
F `c66ef6f8…` (1668 B)、F2 `60b52851…` (1672 B)、B `fbf99881…` (1614 B)。

## 4. 风险与未决项

- `e5_fill_txf1=1` 仅写 TX_FLOW[1] qptr=1＋VALID=1；未验证 qptr=1 对应的 queue 配置是否与 vport1
  一致（p210 fill 曾用 qptr=1 并成功读写；如 A 出帧则证明该 qptr 可用）。
- 命中计数延迟较大（8–15 s 起、实测可到 ~300 s），板测若早读 hit=0 不可下结论；请等 ≥360 s。
- `r30` 状态闸（0x2674）/`r17` bit23、`0x1e00 op=0x04/0xa0` 语义仍 U；若 A/C/D/F 均无出口，
  应转向超时/动作 handler 或 `r30/r17` 动态观测。
- p214 只改构建参数/新增 1 个默认 0 的参数；E5 默认仍关闭，L2/ARL/E3b 行为不变。
- 板测由 board-b1 执行；本代理未上板、未 commit、未写 eMMC。

## 5. 板测结果（board-b1，2026-12-31 21:47–22:48，6/6 变体完成）

**执行方法**：每个变体独立冷启（HA off 12 s → p125_boot TAG=`p214<V>` → 等 booted → 串口确认），
boot 后从 `/etc/modules.d/60-xrdp-m3` 读取实际参数并核对；`ip link set m3sfp0 up`；
读 `bbh_cnt`（read-clear）/`txflow_dump`/`m2_fc`/`rnr_dmem` 基线；写入
`addfwd ds 192.168.1.101 10.0.0.2 12352 54332 17 0 2`（in_vport=0）；
host if27（.101/10G）用 `p210-maxtest.ps1` 发 30×16 B UDP（12352→54332），pktmon 全 NIC 抓包；
每轮均在发送后 ~17 s 轮询到 `hit=30 bytes=1920`，随后**等待 365 s** 再读 post；
每轮结束 `echo del`、清 host 临时路由/邻居、postcheck、HA off。全部 6 轮 boot dmesg 均见
`xrdp_m3: m3-2026-12-31-p214 loaded`；A 的 `p214 txflow prefill: e5_fill_txf1=1 idx=1 valid=1 qptr=1 raw=0x81`
实测出现（其余 5 个变体无此行）；DTB 均为 `3e9ecab1…`。

| 变体 | 实际 overlay 关键参数（boot 读取） | decoded（actions_rdd / to_lan / tx_flow） | 基线 TX_FLOW 关键项 | hit/bytes（~17s，365s 后不变） | 测试帧 pktmon（全 NIC） | BBH[1] base→hit→post（read-clear） | m2_reason 总量/r41/r2/r16/r56 | postcheck（OOPSLIKE/IRQ36/uptime） | HA off metering |
|---|---|---|---|---|---|---|---|---|---|
| **A** | `e5_to_lan=1 e5_tx_flow=2 e5_actions=0 e5_fill_txf1=1` | `0x0 / 1 / 2` | valid_count=5；idx1=**0x81**（valid=1 qptr=1）；idx0=0xa0 idx100=0x40 idx101=0x80 | **30 / 1920** | Tx 180 行；**Rx=0**；test 重写=**0**（总重写 42 为 IPv6 NA 背景） | 99→28→507（[0] 94→29→455；[4] 103→38→685） | 1505 / 1452 / 0 / 0 / 0 | 16 / 947 / 7min | V=238 **W=0** mA=0 |
| **C** | `e5_to_lan=1 e5_tx_flow=3 e5_actions=0 e5_fill_txf1=0` | `0x0 / 1 / 3` | valid_count=4；idx1=0x40（valid=0）；idx101=**0x80**（valid=1 qptr=0）；idx0=0xa0 idx100=0x40 | **30 / 1920** | Tx 180；**Rx=0**；test 重写=**0**（总重写 0） | 112→28→479（[0] 106→31→433；[4] 117→45→685） | 1500 / 1453 / 0 / 0 / 0 | 16 / 972 / 7min | V=238 **W=0** mA=0 |
| **D** | `e5_to_lan=0 e5_tx_flow=2 e5_actions=4 e5_fill_txf1=0` | `0x4 / 0 / 2`（TTL） | valid_count=4；idx0=0xa0；idx1=0x40 idx100=0x40 idx101=0x80 | **30 / 1920** | Tx 180；**Rx=0**；test 重写=**0**（总重写 0） | 78→28→488（[0] 80→29→448；[4] 80→40→670） | 1547 / 1495 / 0 / 0 / 0 | 16 / 970 / 7min | V=237 **W=12** mA=50 |
| **F** | `e5_to_lan=0 e5_tx_flow=2 e5_actions=0x2000 e5_fill_txf1=0` | `0x2000 / 0 / 2`（SPDSVC） | valid_count=4；idx0=0xa0；idx1=0x40 idx100=0x40 idx101=0x80 | **30 / 1920** | Tx 180；**Rx=0**；test 重写=**0**（总重写 6 为 IPv6 NA 背景） | 111→27→504（[0] 114→29→464；[4] 117→40→698） | 1571 / 1525 / 0 / 0 / 0 | 16 / 955 / 7min | V=238 **W=0** mA=0 |
| **F2** | `e5_to_lan=0 e5_tx_flow=2 e5_actions=0x200 e5_dir=0 e5_fill_txf1=0` | **`0x800 / 0 / 2`**（dslite/DEFAULT） | valid_count=4；idx0=0xa0；idx1=0x40 idx100=0x40 idx101=0x80 | **30 / 1920** | Tx 180；**Rx=0**；test 重写=**0**（总重写 12 为 IPv6 NA 背景） | 120→31→505（[0] 121→35→465；[4] 122→52→693） | 1551 / 1502 / 0 / 0 / 0 | 16 / 937 / 7min | V=239 **W=12** mA=50 |
| **B** | `e5_to_lan=0 e5_tx_flow=3 e5_actions=0 e5_fill_txf1=0` | `0x0 / 0 / 3` | valid_count=4；idx1=0x40；idx100=**0x40**（valid=0）；idx0=0xa0 idx101=0x80 | **30 / 1920** | Tx 180；**Rx=0**；test 重写=**0**（总重写 18 为 IPv6 DNS 背景） | 91→27→476（[0] 87→33→431；[4] 96→42→702） | 1479 / 1432 / 0 / 0 / 0 | 14 / 915 / 7min | V=238 **W=12** mA=50 |

说明：
- 所有轮次 `m2_natc read` 均为 `idx=22745 key_get_rc=0 valid=1 res_get_rc=0 counters_rc=0 hit=30 bytes=1920 control_raw=0x1e000000`；
  decoded 的 `l2_header=00e01a5c24a6207852c97d3c080000000000`、`l2_offset=18 l2_hdr_size_api=14 l2_tags=0` 六轮一致。
- pktmon 的 `Tx=180` 是 30 帧×6 层命中；`rewritten L2 frames` 中的非 0 总数均为 host 自身 IPv6 NA/DNS 等背景帧
  （DA=`00-E0-1A-5C-24-A6`/SA=`20-78-52-C9-7D-3C`，ethertype 0x86dd），`test_udp=0` 六轮全部为 0。
- `bbh_cnt` 为 read-clear：表中 hit 值是发送后 ~17 s 读到的窗口（含背景），post 值是 365 s 后背景累计；
  六轮 `[2]=[3]=0`，所有 drop/err 计数（pddrop/stsdrop/msgdrop/lenerr/getnextnull/aggrlenerr）均为 0；
  无任何一轮在 hit 后出现 +30 的 BBH_TX 增量。
- `m2_reason` 实际随 `m2_fc` 输出（无独立 `m2_reason` 文件，脚本中的 `cat m2_reason` 报 ENOENT 属预期）；
  六轮均 `r2=0 r16=0 r56=0`，r41 为背景 ip_flow_miss（1432–1525）。
- postcheck：6 轮均 uname 6.18.69、cmdline `root=`、4 个模块在载、uptime ~7 min；
  OOPSLIKE=16（B=14）与 p212/p213 相同，为 boot 期 WiFi/网络既有 WARN；**无 M3 Oops/BUG/panic**。
  HA off：6 轮均 entity=off、siblings 中 `switch_p_7_1=on`、board ping FAIL；metering W=0（A/C/F）或 W=12（D/F2/B），
  `switch_p_7_1=on` 与 W 未归零为已知 HA 计量/联动问题，非板端异常。
- **F2 映射观察**：lead 预期 `actions=0x200`→DEFAULT→表项13=0x1038，但板端 decoded 为
  `actions_vector_rdd=0x800`（RDD bit11），与 `M8-hwaccel-p214-results.md` §0 的动作编码说明不一致；
  该轮仍 0 出口，建议 dp3b 复核 `0x200`→RDD 动作位的映射及 entry 选择。

### 5.1 判定（按 lead m06835 判据）

1. **A 未出帧**：`TX_FLOW[1]` 预填成功（`raw=0x81 valid=1 qptr=1`）但 pktmon 无重写测试帧、BBH_TX 无 +30
   → **`TX_FLOW[1]` VALID/qptr 不是唯一卡点**；失败点在 `0x25b4` 之后。
2. **C 未出帧**：`TX_FLOW[0x101]` 冷启已 VALID（qptr=0）仍 0 出口；结合 A（qptr=1）也 0 出口
   → **qptr=0/1 差异不解释故障**，索引公式与 VALID 门已由 A/C 共同排除。
3. **D/F/F2 均未出帧**：TTL（RDD 0x4）、SPDSVC（RDD 0x2000）、dslite/DEFAULT（RDD 0x800）三个不同
   action handler 路径全部 hit=30 但 0 出口 → 按判据“D/F 仍 0→丢点在 `0x25b8–0x2668` 或 r30 闸（`0x2674`）”，
   即**分派前/公共闸**；且 r56=0（未 trap 到 CPU）。
4. **B 负对照符合预期**：`TX_FLOW[0x100]=0x40` INVALID，hit=30 但静默无出口，验证索引/INVALID 语义与
   “命中计数与出口解耦”的预期一致。
5. 结论：A/C/D/F/F2/B 六个单变量均未突破 hit=30 后 0 出口；下一步应针对 `0x25b8–0x2668` 与
   `r30[15:8]==1` / `r17 bit23` 闸做动态观测（或增加绕开该闸的 handler），并复核 F2 的 `0x200→0x800` 映射。

### 5.2 日志

- 执行脚本：`port/owrt-test/p214_round.sh`、`port/owrt-test/p214_variant.py`。
- 板日志：`port/owrt-test/logs/p214-<V>-{boot.out,bootcheck,baseline,hostbase,add,send,bbh-send,natc-wait,bbh-hit,post,rnr-post,txflow-post,natc-read-post,capture-summary,cleanup,host-cleanup,postcheck,haoff,summary}.txt`（V=A/C/D/F/F2/B），
  `logs/board-p214<V>.log`、`logs/board-p214<V>-serial-tail.log`；串口副本 `/tmp/serial_p214<V>.log`。
- pktmon：`C:\temp\m8-e3\p214-<V>.{etl,txt}`、`p214-<V>-send.txt`。
- 全部轮次冷启前均 HA off 12 s；结束时板已 HA off（entity off / board ping FAIL），Windows if12/14/20/27
  IP 与链路基线保持原状（if27 .101、if14 .171、if20 .100/.2.106、if12 .104），无临时 `10.0.0.2/32` 路由残留。
