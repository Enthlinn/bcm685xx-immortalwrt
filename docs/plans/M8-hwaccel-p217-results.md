# M8-hwaccel p217：force_ic + TCAM IP_FLOW 转发路径（实现/构建/板测判据）

状态：**已构建并拷贝产物，未上板**（板测由 board-b1 执行）。源码只改
`port/xrdp/xrdp_m3_probe_main.c`（版本 `m3-2027-01-01-p217`），未提交、不写 eMMC。

## 1. 目的

p216 六变体确定：NATC 命中后 fw4 只写 `results[2]=0x80000000`，在 gate
`0x2674` 要求 `results[2][15:8]==1` 时失败并释放，无出口帧。owrt §18 给出
另一条入口：host 写 **`force_ic_ip_flow`**（DMEM `0x1b6d` 字节，SYS_CONF byte5
bit0；fw4 `0x18a4` 读该字节非零即跳 `0x2cb8` TCAM/rule-based 路径）。p217 在
p216 基础上加入：

1. `e5_force_ic`：stage3 对 runner cores 4..15 写 `SYS_CONF byte5 |= 1`
   （即 `0x1b6d=1`），保留其他位，逐核打印 before/after/readback；另提供
   debugfs `force_ic` 运行期读写与回读。
2. TCAM rule-based 转发规则：使用现有 `xrdp_m3_tcam_lock` 串行化；新增
   `xrdp_m3_p217_tcam_flow_add/del/format`，用
   `rdd_tcam_rule_add(table, fmask, gen_indexes, &rkey, &key, &mask)` +
   `rdd_tcam_ic_result_entry_compose(ct, &ictx, entry)` +
   `drv_tcam_rule_add(prio, &key, &mask, &ctx)`；再 `drv_tcam_rule_lkup` /
   `drv_tcam_rule_find` 回读 context 校验。支持表 4=`TCAM_IC_MODULE_IP_FLOW_DS`
   与 5=`TCAM_IC_MODULE_IP_FLOW_US`（默认 5=US，对应 LAN 入口规则）。
3. debugfs `tcam_flow`（0644）：`add [key=value ...]` / `del` / 读回；`force_ic`
   （0644）：`0|1` 写、读回 cores 4..15。
4. 原有 `m2_natc addfwd/del/cat`、`e5_dump_pb`、`rnr_dmem` 等全部保留；默认
   全部 p217 新参数关闭（`e5_force_ic=0 e5_tcam_auto=0`），p216 后 L2 行为
   不变。
5. 修正两处只读诊断误读：`m2_fc` 的 `force_ic_ip_flow` 按**整字节非零**显示
   （fw4 是 `ld.b` + `cbnz`，不是 bit 位测试）；p216 的 ffc detail 同样按非零
   显示（与 p209/p216 观测字符串保持一致）。

## 2. 关键源码位置（main.c 最终行号）

- `106`：`XRD_M3_VERSION` = `m3-2027-01-01-p217`
- `492-549`：p217 模块参数声明（全部 `0644`）
- `940-975`：`struct xrdp_m3_p217_cfg` / `xrdp_m3_p217_rule_state`
- `978-1003`：`xrdp_m3_p217_cfg_defaults()`（从模块参数取默认）
- `1005-1040`：`xrdp_m3_p217_cfg_validate()`（范围/值域校验）
- `1042-1073`：`xrdp_m3_p217_field_mask()`（match 模式：0 完整 5 元组+ingress，
  1 IP/proto/etype，2 proto+vport，3 仅 vport）
- `1075-1251`：`xrdp_m3_p217_tcam_flow_add()`（key/ictx 组成、TCAM add、
  lkup/find/context 回读、日志）
- `1253-1279`：`xrdp_m3_p217_tcam_flow_del()`（`drv_tcam_rule_delete` +
  `rdd_tcam_rule_delete`）
- `1281-1420`：`xrdp_m3_p217_tcam_flow_format()`（读回默认参数、最近规则、
  key/mask/ctx、live find 状态）
- `3858-3902`：`xrdp_m3_p217_set_force_ic()`（cores 4..15，`0x1b68+5=0x1b6d`）
- `3904-3935`：`xrdp_m3_p217_force_ic_format()`（只读回读 SYS_CONF byte4/byte5）
- `3977`：`xrdp_m3_rnr_dmem` windows 增加 `0x1aa0:0x60`、`0x2380:0x40`、
  `0x1b68:0x8`（读取 `force_ic` / TCAM 结果区）
- `5644-5697`：debugfs `force_ic` read/write
- `5703-5891`：debugfs `tcam_flow` read/write + key=value parser
- `5980/5985`：debugfs 文件注册；ready 行列出 `force_ic(rw)`、`tcam_flow(rw)`
- `14706-14720`：stage3 在 `e5_redirect_mode` 之后执行 `e5_force_ic` 与
  `e5_tcam_auto`（失败仅打印，不 fatal）
- `15200-15210`：独立 `p217 loaded ...` 短 marker
- `15266-15278`：`e5_force_ic`/`e5_tcam_auto` 0/1 校验、auto 配置预校验
- `15515`：模块 exit 时若存在已添加 TCAM 规则，自动 `del("exit")`，避免 reload
  残留规则/计数器引用。

### 2.1 TCAM key / ictx 映射

- key：`src_ip/dst_ip` 以点分十进制解析为 host-order u32（`rdd_tcam_rule_add`
  内部 `cpu_to_be32`，与 stock 一致）；`sport/dport` 16 bit、`proto` 8 bit、
  `etype` 16 bit、`l3_protocol` 2 bit（1=IPv4）、`ingress_port`=vport（默认 1，
  对应 if14/port0/vport1）。
- ictx：`action` 0=forward(0)/1=host/2=drop；`forw_mode` 1=flow、0=pkt；
  `to_lan` 默认 1；`egress_port` 默认 2（vport2/port1）；`tx_flow` 默认 2；
  `priority(queue)` 默认 161（m3lan1/port1 的 DS qm_q；`u8`，0..255）；
  `qos_method` 0=flow、1=pbit；`trap_reason=flow`；`policer=-1`；
  `cntr_id=drv_cntr_counter_alloc(TCAM_IPTV_DEF_CNTR_GROUP_ID)`（失败则 0）；
  `rdd_tcam_ic_result_entry_compose(ct=0, &ictx, entry)` 生成 16B context。
- 默认动作是 **forward + to_lan=1 + egress_port=2 + forw_mode=flow + qos=flow**；
  若板测显示未命中或误 trap，可用 debugfs `tcam_flow add ...` 逐项覆盖：
  `action=host/drop/forward`、`to_lan=0/1`、`egress=0..63`、`tx_flow=0..255`、
  `queue=0..255`、`forw=0/1`、`qos=0/1`、`prio=0..63`、`ct=0..63`、
  `match=0..3`、`mcast=0/1`、`etype=`、`l3=`、`in=0..63`、`sport/dport/proto`。
- `del` 删除 `xrdp_m3_p217_last` 记录的最近一次规则（`drv_tcam_rule_delete` +
  `rdd_tcam_rule_delete`），不释放已分配的 counter（板测反复 add 时注意，
  建议每变体冷启；exit 自动 del 只删规则）。

## 3. 参数表（默认全部关闭/保守）

| 参数 | 类型/范围 | 默认 | 说明 |
|---|---|---|---|
| `e5_force_ic` | int 0/1 | 0 | stage3 对 cores4..15 写 SYS_CONF byte5 bit0 (0x1b6d)；0=不动（回滚安全） |
| `e5_tcam_auto` | int 0/1 | 0 | stage3 按下面 `e5_tcam_*` 默认值自动 add 一条 TCAM 规则（需 `e5_enable=1`） |
| `e5_tcam_table` | int 4/5 | 5 | 4=IP_FLOW_DS，5=IP_FLOW_US（LAN 入口默认 US） |
| `e5_tcam_action` | int 0..2 | 0 | 0=forward，1=host(trap)，2=drop |
| `e5_tcam_to_lan` | int 0/1 | 1 | ictx.to_lan |
| `e5_tcam_egress` | int 0..63 | 2 | egress_port (vport2=port1) |
| `e5_tcam_tx_flow` | int 0..255 | 2 | ictx.tx_flow（to_lan=0 时作为 flow_or_port） |
| `e5_tcam_queue` | int 0..255 | 161 | ictx.priority（=context queue；u8，**不能表达 0x10c**） |
| `e5_tcam_forw_mode` | int 0/1 | 1 | 1=flow，0=pkt（决定 ictx.flow_based_forward 与 tc_to_q） |
| `e5_tcam_qos_method` | int 0/1 | 0 | 0=flow，1=pbit（ictx.pbit_to_q） |
| `e5_tcam_prio` | int 0..63 | 0 | TCAM priority（drv_tcam_rule_add 参数） |
| `e5_tcam_ct` | int 0..63 | 0 | context index |
| `e5_tcam_match` | int 0..3 | 0 | 0=5tup+etype+l3+in；1=IP/proto/etype；2=proto+etype+in；3=etype+vport |
| `e5_tcam_include_mcast` | int 0/1 | 0 | ictx.include_mcast |
| `e5_tcam_etype` | int 0..0xffff | 0x800 | IPv4 ethertype |
| `e5_tcam_l3proto` | int 0..2 | 1 | 1=IPv4 |
| `e5_tcam_src` | charp IPv4 | 192.168.1.171 | 源 IP（if14） |
| `e5_tcam_dst` | charp IPv4 | 10.0.0.2 | 目的 IP |
| `e5_tcam_sport` | int 0..65535 | 12352 | UDP 源端口 |
| `e5_tcam_dport` | int 0..65535 | 54332 | UDP 目的端口 |
| `e5_tcam_proto` | int 0..255 | 17 | IP proto（UDP；ICMP=1 可改） |
| `e5_tcam_in_vport` | int 0..63 | 1 | key ingress_port（vport1=if14/port0；if27/SFP 用 0） |

## 4. 构建与产物

- 源码：`port/xrdp/xrdp_m3_probe_main.c` sha256
  `3d2a1fb811fd9d0ba7f6cd18f08ab3b8a2477b27cdb64926b56e58b43cf3f1a5`，
  version `m3-2027-01-01-p217`。
- ko 编译：RC=0，main.c warning=0/error=0（仅 bdmf/access_macros vendor 警告 +
  modpost MODULE_DESCRIPTION）；nm -u=154；日志 `logs/p217-m3-build.log`。
- unstripped ko：`port/xrdp/m3-build/xrdp_m3_probe.ko` 7,227,200 B
  md5 `e83d92b02805f4d275d5a73fd01a184c`
  sha256 `1134143e1c49ad853450ce41bd6057020975a42b0da76de44aa256ec078d9652`
- stripped ko：`port/xrdp/xrdp_m3_probe.p217.ko` 1,829,144 B
  md5 `23dfd27ec2d188d7609b386394acd1d3`
  sha256 `abc3913d3a1aef1eda9286daee7b9c8dba871d072d28e3b6560c34da7dbbdab3`
- 构建脚本：`port/owrt-test/p217_build.py`（sha256
  `af617bd49c0285b131469de7f8fc6d8a8b37c93b19f1b75ef014b66ded13550c`），
  base = `k618p216A.elf` sha256 `e6b4a2c669bce23d5135f99ac52afdf69b4292c0b9d4fb50f22cdd399b67ea16`；
  DTB 全部同一 `k618p216A.dtb`（sha256
  `910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5`，
  md5 `3e9ecab17c3cfdecfec12f151f0342bc`）。
- 所有 ELF 43,425,800 B；嵌入 ko 回读均 1,829,144 B sha256
  `abc3913d...dbbdab3`；其余 cpio 项与 base 逐项保持不变；slack 2,634,244
  （base p216A raw=28,906,144 padded=28,906,496 slack=2,663,940）。

| 变体 | overlay 配置差异 | ELF md5 | ELF sha256 | raw/padded/slack |
|---|---|---|---|---|
| p217 | p217 默认 (`e5_force_ic=0 e5_tcam_auto=0`) | `5e80228c0f5f241c36f6c3e72c9babe4` | `debb56c2a36a5244cb9bfc8f178f179850ab1cc08366b946aa9567b44bed62b2` | 28935908/28936192/2634244 |
| p217o | 同 p217 参数（独立 overlay 文件） | `db59358a6efd7a87b47a925ba8ea97bb` | `453f46c3b0094bdb79a33f9f96798ef456ac5ade8a9b9f0e9e222050ab8eb2b3` | 28935892/28936192/2634244 |
| p217f | `e5_force_ic=1 e5_tcam_auto=0` | `fd402008c646a6738387dae3fe5d8e5e` | `7e682503c2c5657ebd66e4a30761e398ee7cd35485f0a3ad3c23b9d82885f2e1` | 28935876/28936192/2634244 |
| p217u | `e5_force_ic=1 e5_tcam_auto=1 table=5(US) action=0 to_lan=1 egress=2 queue=161 forw=1` | `e11336b6e0c2a947a7d56341d4f8df42` | `3ec5d881c58d09b69f0523afbc38e4d03d7ba12a9aed2dfed128839fc9bdeb2f` | 28935932/28936192/2634244 |
| p217d | 同上但 `table=4(DS)` | `e9954bfeee627485e74acb0c4e6f42c5` | `b2ddd4d85053a00293489abfa3ff260acd85b2334157b52072c6d2f1bfb1018d` | 28935932/28936192/2634244 |
| p217p | `e5_force_ic=1 auto=1 table=5 forw_mode=0(pkt)` | `63f7dde538867bdbbf009bcf3af5e865` | `4ab18390a8a770fc30d949b6b7e0cbdbcbc5fb3b1a2483805fa8c2be659ae4d4` | 28935892/28936192/2634244 |

## 5. 板测计划与判据

准备：冷启对应 ELF（含 `.dtb`），挂载 debugfs（`mount -t debugfs none /sys/kernel/debug`），
串口/`dmesg` 检查 `m3-2027-01-01-p217 loaded` 与 `p217 loaded ...`、`p217 tcam_flow: add ...`
`add_rc=0 drv_rc=0 lkup_rc=0 ctx_match=1`。NATC hit/bytes 更新有 8–15s 延迟，
如查 `m2_natc` 需等 ≥15s。

1. **P217-0（p217o，全部 off）**：确认 p216 行为不变；boot 无 Oops；`force_ic`
   只读显示 cores4..15 `b4=0x80`、`b5=0x01`（原始值）或按实际；`tcam_flow`
   读回默认参数且 `state=none`。
2. **P217-1（p217f，force_ic=1，不加 TCAM 规则）**：检查
   `p217 force_ic: core=4..15 ... byte5=..->.. rb` 与 `m2_fc`/`force_ic` 读回
   byte5 bit0=1；用于确认仅打开 force_ic 不会破坏原有 L2（或确认无 TCAM 规则时
   报文走向/丢包）。
3. **P217-2（p217u，US 表，stage3 自动 add；p217d 对照 DS；p217p pkt 模式）**：
   - 从 if14（192.168.1.171，vport1）发 5 个匹配 UDP
     192.168.1.171:12352 → 10.0.0.2:54332（DA=板 br-lan MAC 或按 L3 路由场景），
     目标 if20/if20 pktmon 期望看到 5 个 L2 重写帧（若 TCAM 规则 action=forward
     + to_lan/egress 生效），或至少 `tcam_flow` 的 live find/context 与计数器变化。
   - 同步采集 `m2_natc`/`e5_dump_pb` 对比 NATC 路径；观察入口 if14 m3lan0 rx
     是否不增（硬件直转成功）或仍增（trap）；`m2_reason`/`various[80/81]` 不增。
   - `tcam_flow` 读回应显示 `match=find=1`、`ctx_match=1`、`idx` 有效；
     `rnr_dmem` 读 `0x1b68` 确认 `force_ic` byte5 bit0=1。
   - 未命中流量（不同 dst_ip 或不同端口）仍按 p206 L2/CPU 路径行为，不误转发。
   - 若无出口帧：用 debugfs `tcam_flow add ...` 做单变量覆盖（action=host 测试
     trap 是否进 CPU；to_lan=0 tx_flow=2；egress=1/5；forw=0/1；table=4/5；
     match=2/3；queue=0x10c 被 u8 截断为 0x0c 的对照），每轮 `del` 再 `add`。
   - 若 TCAM 命中仍无出口，结合 `e5_dump_pb`/`rnr_dmem` 记录并继续 U-A 结论
     （fw4 只握手、出帧在 dispatcher/BBH 或 ictx 字段需另配）。
4. **回滚**：p217o/p216A 或 `e5_force_ic=0 e5_tcam_auto=0`；debugfs 写入后运行期
   可 `tcam_flow del`，或 `force_ic 0` 恢复 byte5 bit0。

## 6. 风险/未验证项

- 未上板；TCAM key 的 `ingress_port` 直接填 vport（默认 1，对应 if14/port0），若
  实际匹配字段是 `rdpa_if`/其他编号，需用 `e5_tcam_in_vport` 或 debugfs `in=` 调整。
- `rdd_tcam_ic_result_entry_compose` 的 `ictx.priority` 为 `u8`，**无法表达
  0x10c(268)**；context queue 最大 255。若 fw4 0x27d4 硬编码 0x10c 是必要路径，
  TCAM 路径可能仍需其他字段（或 U-A）。
- TCAM 规则 `e5_tcam_prio`/`ct` 默认 0；可能与已有 tcam_trap/ARP 规则优先级
  冲突；调试时用 `tcam_trap=0`（p217 overlay 未启用 tcam_trap）或调 prio。
- `e5_tcam_auto` 需 `e5_enable=1`；`e5_force_ic` 不依赖 `enable_writes`（调试
  写 SYS_CONF），但 stage3 调用受 `stage=3` 控制，且 debugfs 可在运行期写。
- 每次 `tcam_flow add` 分配一个 counter；`del` 只删规则、未 free counter；
  exit 自动删除规则（`del("exit")`）；多次热重载可能残留 counter，板测建议冷启。
- 同一 key 重复 add 未实现自动去重/替换（与 p209 `m2_natc del` 限制一致）；
  先 `del` 再 `add`。
- `m2_fc` 的 `force_ic_ip_flow` 显示整字节非零（`b5 != 0`），不是 `b5 & 1`；
  与 fw4 `ld.b` + `cbnz` 语义一致。p215 ffc detail 同样按整字节非零显示。
- 未改 `work/m9-build`、未写 eMMC、未 commit；p216 及更早 ELF 未动
  （p217_build.py 对 base/DTB/ko 做 sha 前后校验）。

## 7. 板测结果（2027-01-01，board-b1）

状态：**已上板完成 P217-0/1/2 全部轮次**；P217-0 **Go**；P217-1/P217-2 均**无出口帧**（fixture 全部 780 帧 0 重写/0 目标 Rx，无 CPU trap reason 增量），force_ic/TCAM 路径在本版未产生可观测转发。日志 `port/owrt-test/logs/p217*`、`logs/p217-{f,u,d,p}-*`；脚本 `port/owrt-test/p217_variant.py`、`p217_round.sh`；Windows 发送脚本 `/mnt/c/temp/m8-e3/p217-send.ps1`。

### 7.1 产物与冷启

- tftproot/板内核对 md5：p217o `db59358a6efd7a87b47a925ba8ea97bb`、p217f `fd402008c646a6738387dae3fe5d8e5e`、p217u `e11336b6e0c2a947a7d56341d4f8df42`、p217d `e9954bfeee627485e74acb0c4e6f42c5`、p217p `63f7dde538867bdbbf009bcf3af5e865`；DTB 全部 `3e9ecab17c3cfdecfec12f151f0342bc`。
- 冷启统一 `IFINDEX=20 SET_PORT=1 TAG=p217<v> python3 port/owrt-test/p125_boot.py`（HA off 12 s→on→CFE `set_port 1`→`ldt`→`r`），p217o/f/u/d/p 均 `booted True panic False`；串口/`dmesg` `uname -r=6.18.69`、cmdline `root= rootwait ...`（零 eMMC）、`m3lan0/1/4 carrier=1`、`br-lan 192.168.1.77/24`。
- p217f/u/d/p 的 `dmesg` 均见 `m3-2027-01-01-p217 loaded`、`p217 loaded force_ic=1 tcam_auto=...` 与（u/d/p）`p217 tcam_flow: add tag=auto ...` / `stage3: p217 tcam_flow auto add rc=0`。p217o 的 `p217o-loaded.txt` 在 ~3.5 min 后抓取时 `dmesg | grep -E 'p217 loaded|p217 tcam|force_ic apply'` 为空（早期 klog 行未保留；`p217o-xrdp-dmesg.txt` 只截到 head -25 的 reserve 行），但 debugfs 独有文件 `force_ic`/`tcam_flow`、p217 参数与 `m2_fc core4 byte5=0x0` 证明运行的是 p217 ko；后续四轮 marker 均直接可见。

### 7.2 P217-0（p217o，全部 off）— **Pass / Go**

- `force_ic` 只读：`c4..c15[b4=80 b5=00 bit0=0 nz=0]`；`m2_fc` `force_ic_ip_flow=0`（core4..15 SYS_CONF byte5=0x0）。
- `tcam_flow`：`defaults table=5 action=0 to_lan=1 egress=2 tx_flow=2 queue=161 forw_mode=1 ... src=192.168.1.171 dst=10.0.0.2 sport=12352 dport=54332 proto=17 in_vport=1`；`no active rule (last.valid=0)`。
- `rnr_dmem` core4 0x1aa0 len96，实例 4@0x1ae0=`01 7c 01 f0 1e 80 00 c0 00 20 00 ...`、实例 5@0x1af0=`01 7c 01 f0 1f 00 00 c0 00 20 00 ...`：两实例均含 `res_offset=0x017c`、`context_offset=0x01f0`、`cmd_table!=0`、`key_size=0x20`；0x2380 区 0x40 字节非 0（`2d 44 2d 50 ...`）；0x1b68=`00 00 00 00 80 00 00 04`（byte5=0）。**结构前置满足 → Go**。
- 基线 `m2_reason total=1058 r2=0 r16=0 r41=1017 r12=41`；postcheck 0 M3 Oops；HA off **W=0 mA=0 V=236**、board ping FAIL。

### 7.3 P217-1（p217f，force_ic=1，无 TCAM 规则）

- force_ic 写入：cores 4..15 全部 `byte4=0x80/0x80 byte5=0x0->0x1 rb=0x1 force_ic=1`，`stage3: p217 force_ic apply value=1 rc=0`；readback `c4..c15[b4=80 b5=01 bit0=1 nz=1]`；m2_fc core4 `byte5=0x1 force_ic_ip_flow=1`。`tcam_flow` `no active rule`。
- 发 30 帧（`p217f-r1`）+60 帧（`p217f-r23`），源 192.168.1.171:12352 → 10.0.0.2:54332，DA=板 br-lan MAC；pktmon 全 NIC：**测试 UDP Tx layer hits=210 / 480，Rx=0 / 0；测试重写帧 test_udp=0**（r1 背景 IPv6 重写 48 条，r23 背景 0 条）；host if20 无 test Rx（rxU 增量 +10/+26 均为背景）。
- `m2_reason`：base `total=732 r2=0 r12=39 r16=0 r41=693 r42=0 r56=0`；r1 post `total=1020 r41=980`（Δ+217）；r23 post `total=1343 r12=41 r41=1298 r42=4 r56=0`（Δ+272）。**r2/r16/r56 全程=0（无 CPU trap 增量）**，仅 r41 背景 ip_flow_miss 增长；`m2_natc` 无项，bbh 无 test +30，postcheck 0 M3 Oops；HA off **W=0 mA=0 V=237**。
- 结论：force_ic=1 + 空 TCAM 表时 90 帧无出口、无 CPU trap 可见 reason；帧不是被 udef 类 trap 到 CPU，而是在该路径静默消失/回落 miss，与 p216 force_ic=0 相比没有新增可观测行为。

### 7.4 P217-2（p217u / p217d / p217p）

| 轮 | overlay | auto TCAM 规则 | 测试 | 自动规则发送/抓包 | matrix | HA off |
|---|---|---|---|---|---|---|
| p217u | force_ic=1 auto=1 table=5(US) forw_mode=1 | add rc=0；key `...0000011105` ctx `000100a1 01020000 0000fe00 00000000`；`ctx_match=1 live_find_rc=0 live_ctx` 同值 | 30 帧 + 手动矩阵 10×30 帧 | Tx layer 210, Rx=0, test_udp=0 | 10/10 全部 Rx=0 | W=0 |
| p217d | force_ic=1 auto=1 table=4(DS) forw_mode=1 | add rc=0；key `...0000011104` ctx `000100a1 01020000 0000fe00`；`ctx_match=1 live_ctx` 同值 | 30 帧 + 手动矩阵 10×30 帧 | Tx layer 211, Rx=0, test_udp=0 | 10/10 全部 Rx=0 | **W=12 mA=50**（sibling switch_p_7_1=on） |
| p217p | force_ic=1 auto=1 table=5(US) forw_mode=0(pkt) | add rc=0；key `...0000011105` ctx `400000a1 01020000 0000fe00`；`ctx_match=1 live_ctx` 同值 | 30 帧 | Tx layer 210, Rx=0, test_udp=0 | 未执行（按判据先 u/d） | W=0 |

- **自动规则**：u/d/p 均 `add_rc=0 drv_rc=0 lkup_rc=0 idx=0 find_rc=0 fidx=0 ctx_match=1`，`tcam_flow` 读回 `last:` 与 `live_ctx` 均为安装的 context；规则 key/mask/fields 与 cfg 一致，`force_ic` 12 核 `b5=01`。
- **自动规则结果**：三路 `AUTO_SUCCESS=0`；各 30 帧测试 pktmon Rx=0、test_udp=0；`m2_reason` 仅背景 `r41` 增长（u 自动 Δtotal=+254/r41+254、d Δ+378/r41+373、p Δ+268/r41+268），**r2/r16/r56 全程=0**；`m2_natc` not added，bbh 无 test 计数，postcheck 0 M3 Oops。
- **手动矩阵**（p217u 与 p217d 各 10 项，每次 del→add→cat→30 帧）：`ds_m0_v1`、`ds_m1_v1`、`ds_m2_v1`、`ds_m3_v1`、`ds_m0_v0`、`ds_m0_v2`、`ds_txflow`(to_lan=0 tx_flow=2)、`ds_eg1`(egress=1)、`ds_q0`(queue=0)、`us_m0_v1`。两轮全部：**pktmon 测试 UDP Tx layer hits 210–212、Rx=0、test_rewrite(test_udp)=0**；`r2/r16/r56=0`；`m2_natc not added`；bbh 无 +30；仅背景 r41 增长（例：u `ds_m0_v1` Δtotal+86；d `ds_m0_v1` Δtotal+97）。部分轮背景 IPv6 重写 6 条（`test_udp=0`，非测试帧）。
- **测试帧总量**：p217f 90 + u (30+300) + d (30+300) + p 30 = **780 帧**（pktmon 每 30 帧 layer hits≈210），全部 Rx=0。

### 7.5 结论与建议

1. **P217-0 通过**：rnr_dmem 实例 4/5 的 cmd_table/context 区非 0，TCAM 旧表结构前置成立，p217o 可复用做控制轮。
2. **P217-1 证伪“空 TCAM 会进 CPU trap”**：force_ic=1 且无规则时 90 帧 0 出口，**r56/r2/r16 全 0**；不是 `rdpa_cpu_rx_reason_udef_0`/flow trap 路径，表现为静默丢弃或回落 ip_flow_miss（r41 仅背景）。与 p216（NATC 命中后静默释放）相比，p217 空表未改善。
3. **P217-2 未形成硬件转发**：auto rule 与手动矩阵（table DS/US、match 0/1/2/3、in_vport 0/1/2、to_lan 0/1、tx_flow 0/2、egress 1/2、forw_mode 0/1、queue 0/161）全部安装了 `ctx_match=1` 的规则，但 test 帧 0 出口、**r56 仍 0（未 trap 到 CPU）**、无 NATC/BBH 计数；即“规则可装可回读，但在这条流量上未被使用/未命中，或命中后未到达可观测出口”。与 §6 风险一致，下一步建议：
   - 优先核对 `force_ic` 是否真正引导本路径（fw4 `0x18a4` 读 SYS_CONF byte5 的核/偏移是否与 runner cores 4..15 一致），及 `rkey.ingress_port=(rdpa_if)in_vport` 的字段语义（vport vs physical port）；
   - 读取每条规则分配的 TCAM counter（当前无 debugfs 接口）或增加 action=host 规则看是否出现 r56 trap，区分“未命中”与“命中后无出口”；
   - 核对 `rdd_tcam_ic_result_entry_compose` 的 ictx.action/to_lan/tx_flow/egress 与 `0x2cb8` 路径消耗字段是否匹配；必要时展开 `TCAM_IP_FLOW_US/DS` 表方向与 VLAN/DA 条件。
4. **零 eMMC/无 Oops**：所有轮 `root=` 无 mmcblk、无 EXT4；`dmesg-warn` 仅 11 行/轮 WiFi/dhd `dev_addr_check` WARN（非 M3）；无 M3 Oops/BUG/panic。
5. **HA 状态**：f/u/p 与 o 均 W=0/mA=0；d 轮 off 后 **W=12 mA=50、sibling switch_p_7_1=on**（board ping FAIL、entity off，与 §7.3 同类的未归零），已记录未重复重试；所有轮末板子为 off。
