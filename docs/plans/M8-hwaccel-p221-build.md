# M8 hwaccel p221 构建记录（p220 诊断修复 + 单变量测试矩阵）

2027-01-01。base = `k618p220.elf`（未改动），overlay = `p221_overlay`
（= p220_overlay 参数 + `e5_cpu_redirect=0`，默认行为与 p220 相同）。
纯诊断/参数化：**不改数据面逻辑，不 commit，不上板**（board-b1 负责 T1–T6）。

## 1. 产物与校验

| 文件 | 大小 | md5 | sha256 |
|---|---:|---|---|
| `port/owrt-test/k618p221.elf` | 43425800 B | `84d915de5bbaec01afe23f9f21880ab1` | `0159083d43204e872c5129b231801bb0c810fa2b970a7adcf17dced28f763267` |
| `port/owrt-test/k618p221.dtb` | 7661 B | `3e9ecab17c3cfdecfec12f151f0342bc` | `910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5` |
| `port/xrdp/xrdp_m3_probe.p221.ko`（strip） | 1846776 B | `7d5756741e7f3b19e47e5c59f4ba1223` | `3759af29bbb21ea64ef5abee8a635cdaeab9d4ce736c67e61fef9f9fb0576710` |
| `port/xrdp/m3-build/xrdp_m3_probe.ko`（未 strip） | 7267048 B | `bfcbb57e9851727287a68a51a7fc7564` | `d8e4ca52ccd2472f5ac66fa5c703738337ee82162517941e9ab78f7b8c34f195` |
| `port/owrt-test/p221_overlay/etc/modules.d/60-xrdp-m3` | 1486 B | — | `fb5b31ee7a78a19c9230321d1f9c37a7e38c1e98ae6514ff983f1a8db4d39d83` |
| `port/owrt-test/p221_build.py` | — | — | `1146f2355154da02a5fb0d33fb27c1c7a8da7728b876e522555de5548d01cffd` |

- 嵌入回读：`lib/modules/6.18.69/xrdp_m3_probe.ko` 1846776 B
  sha256 `3759af29…5710` = stripped ko；`60-xrdp-m3` 1486 B sha256 匹配 overlay。
- repack：entries 801（real 800）不变；raw/padded/slack =
  `28953688 / 28954112 / 2616324`；base k618p220.elf 未改。
- 构建自检：`logs/p221-m3-build.log`，`BUILD_RC=0`、main.c warning/error=0、
  `nm -u`=154；版本 `m3-2027-01-01-p221`，main.c sha256
  `67354bc38aa17ba74772edb0c7b0ae9c70833fe9ffdd214eb1792f37b55aa003`。
- 拷贝：`/mnt/c/tftproot/` 与 `root@192.168.6.2:/tmp/tftp/` 两端 sha256 核对一致；
  完整记录见 `port/owrt-test/p221-build.txt`、`logs/p221-m3-build.log`、
  `logs/p221-build.log`。

## 2. p221 修复与诊断（port/xrdp/xrdp_m3_probe_main.c）

1. **`scr_hit` 读数修正**（`xrdp_m3_e5_dump_pb_one`，:4908）：
   `scr_hit = (be32_to_cpu(readl(PD + 0x110)) >> 31) & 1;`
   （p220 读 `PD+0x113` bit7 恒 0；hit 字实际为 ``PD+0x110`` 起 4B 的
   `0x80000000`，BE）。旧读数保留为 `scr_hit_old` 并同时打印，便于核对。
   压缩扫描/详情行均显示：`scr_hit(PD+0x110 BE bit31)` 与 `scr_hit_old`。
2. **`forw_mode` 解析修正**（:6226）：`flow|flow_based -> 1`，`pkt|packet -> 0`
   （p220 把 flow 解析成 0、pkt 解析成 1，正好反转）。日志中的
   `forw_mode=%u(flow|pkt)`（:1326/:1422/:1494）与 `ctx_decode` 的
   `flow_based_forward` 可互相核对；`e5_tcam_forw_mode` 参数默认仍为 **1**。
3. **`ctx_decode`**（:1503）：从 last ctx 的 4 个 LE word 解码
   `queue/policer_en/trap_reason/flow_based_forward/no_fwd_action/no_fwd/
   pbit_to_q/tc_to_q/to_lan/flow_or_port/cntr_id`，直接核对 compose 结果。
4. **`cpu_redirect` 只读/可写**（T5，:4792–4845，创建 :6411）：
   - 新增 `e5_cpu_redirect` int 参数 **默认 0**（0=不写；1=stage3 写
     CPU_REDIRECT_MODE `0x1bf9=1`；2=写 `0x1bf9=0` 回滚）。仅在非 0 时在
     stage3 调现有 `xrdp_m3_p215_set_redirect_mode()`（cores 4/5/6）。
   - debugfs `cpu_redirect`（0644）：`cat` 读回 cores 4/5/6 的
     `0x1bf7..0x1bfa`（含 `b9(redirect_mode)`）；写 `0|1|2` 即写 `0x1bf9` 并回读。
   - 既有 `redirect_mode`（0200 wo）与 `rnr_dmem` 保留。
5. **`tcam_cnt` 标注**（:1545）：`live_vals` 在 p220/p221 读数恒 0，标注
   `live_vals_not_usable`；命中判据改用 `scratch_hit` / `res7_b31`。
6. 其余保留：p220 的 BE `res0..7`、`res2_bits15_8`、`res7_b31`、PD 全量
   hex dump（`echo all > e5_dump_pb`）、`tcam_flow` `add/del/read`、
   `tcam_flow` 日志 `action=…(ictx=…)`（forward 源码枚举=1、host=2、drop=0）、
   `tcam_cnt`、`rnr_dmem 0x1e00..0x23ff`、`m2_reason[0..63]`。

## 3. 参数与命令

- 模块默认：`e5_force_ic=0`、`e5_tcam_auto=0`、`e5_cpu_redirect=0`
  （全部新增行为默认 off）。`p221_overlay` 沿用 p220/p218f 测试栈：
  `e5_enable=1 ffc=1 def_flow_mode=1 def_flow_sel=0 m2_flow_sel_mask=0
  tx_qos_map=1 e5_dir=1 e5_force_ic=1 e5_tcam_auto=0 e5_tcam_table=5
  e5_tcam_action=1(host) e5_tcam_trap=flow e5_tcam_to_lan=1 e5_tcam_egress=2
  e5_tcam_tx_flow=2 e5_tcam_queue=161 e5_tcam_forw_mode=1(flow)
  e5_tcam_qos_method=0 e5_tcam_prio=0 e5_tcam_ct=0 e5_tcam_match=0
  e5_tcam_include_mcast=0 e5_tcam_etype=0x800 e5_tcam_l3proto=1
  e5_tcam_src=192.168.1.171 e5_tcam_dst=10.0.0.2 e5_tcam_sport=12352
  e5_tcam_dport=54332 e5_tcam_proto=17 e5_tcam_in_vport=1 e5_cpu_redirect=0`
- `tcam_flow` 写命令（先 `del` 清旧规则，再加）：
  `echo "add [k=v ...]" > /sys/kernel/debug/xrdp_m3/tcam_flow`
  `echo "del" > /sys/kernel/debug/xrdp_m3/tcam_flow`
  支持：`table=4|5`、`match=0..5`、`in_vport=0..63`、`proto=0..255`、
  `src=IP`、`dst=IP`、`sport/dport=0..65535`、`etype=0x..`、`l3=0..2`、
  `action=fwd|forward|host|drop`、`trap=0..7|flow|oam|omci|mcast|bcast|igmp|icmpv6|mac_trap_0`、
  `forw_mode=flow|pkt|packet|0|1`（**flow=1, pkt=0**）、`to_lan=0|1`、
  `egress=0..63`、`tx_flow=0..255`、`queue=0..255`（ictx.priority u8）、
  `qos_method=0|1`、`prio=0..63`、`ct=0..63`、`mcast=0|1`、`wild=1`(=>match=4)。
- 读回：`cat tcam_flow`（cfg4/5 完整 BE 字段 + last key/mask/ctx + ctx_decode +
  live_find）、`cat e5_dump_pb`（扫描）、`echo all > e5_dump_pb`（全量 PD hex，
  dmesg）、`cat m2_reason`、`cat m2_fc`、`cat rnr_dmem`、`cat cpu_redirect`。

## 4. 板测操作序列与判据（T1–T6；每次改规则前先 `del`，等待/记录 reason 前后差）

**通用准备**（cold boot p221_overlay）：
```sh
D=/sys/kernel/debug/xrdp_m3
cat $D/m2_reason > /tmp/r0            # 每次发包前取基线
cat $D/tcam_cnt                       # 确认 force_ic=1、table 状态
cat $D/cpu_redirect                   # 确认 b9(redirect_mode) 起始值
```
发包用既有 if14 流（key：`192.168.1.171:12352 -> 10.0.0.2:54332 UDP`,
目的 MAC=`20:78:52:c9:7d:3c`，if14 为 vport1）。**注意：T1–T3/T6 的默认 key
匹配 if14（vport1）；若从 if27（vport0, 192.168.1.101）发，必须加
`in_vport=0 src=192.168.1.101`，否则不会命中。** 可用
`p217-send.ps1 -Idx 14 -SrcIp 192.168.1.171 -SrcPort 12352 -DstPort 54332 -Rounds 1 -WaitMs 18000`
（一轮 30 包）；T1 若需 10 包，按 N=10 核对（脚本发 30 则按 +30 计）。

**T6（host trap 基准，含 `scr_hit` 验证）**
```sh
echo del > $D/tcam_flow
echo "add table=5 match=0 in_vport=1 action=host trap=flow" > $D/tcam_flow
cat $D/tcam_flow
# 发 30 帧；cat e5_dump_pb；echo all > e5_dump_pb；cat m2_reason
echo del > $D/tcam_flow
```
- 预期：`ctx_decode queue=161 trap_reason=2 flow_based_forward=1
  no_fwd_action=1 no_fwd=1 to_lan=1 flow_or_port=2`；ctx `w0=020308a1
  w1=01020000`（w2 含 policer_id=0x7f 与分配到的 cntr_id，p220 为 `00c0fe00`）；
  `m2_reason[58]` +30（=56+trap_reason 2），`r2/r16/r41` 不增；
  **新 `scr_hit=1`**、`scr_hit_old` 仍可为 0、`res7_b31=1`、`res2_be=0x80000000`。
  （若 `scr_hit` 仍 0 而旧读数/`res7_b31` 也 0，记录 PD 0x110..0x113 原始字节。）

**T1（host trap 编码验证）**
```sh
echo "add table=5 match=0 in_vport=1 proto=17 action=host trap=0" > $D/tcam_flow
cat $D/tcam_flow
# 发 10 包；记录 m2_reason 前后差；然后：
echo del > $D/tcam_flow
echo "add table=5 match=0 in_vport=1 proto=17 action=host trap=4" > $D/tcam_flow
# 再发 10 包；记录 m2_reason 前后差
echo del > $D/tcam_flow
```
- 预期：`trap=0` 时 `ctx_decode trap_reason=0`、`w0=020300a1`，
  **`r56` +10**；`trap=4` 时 `ctx_decode trap_reason=4`、`w0=020310a1`，
  **`r60` +10**；两次 `r2/r16/r41/various[80/81]` 均不增。

**T2（forward + forw_mode=flow / pkt）**
```sh
echo "add table=5 match=0 in_vport=1 action=fwd forw_mode=flow" > $D/tcam_flow
cat $D/tcam_flow    # 期望 forw_mode=1(flow), ctx_decode flow_based_forward=1, tc_to_q=0
# 发 30 帧；cat m2_reason；cat e5_dump_pb；echo all > e5_dump_pb；
# cat tcam_flow；pktmon(if20)；cat bbh_cnt；netdev 计数（m3lan0/1/sfp0）
echo del > $D/tcam_flow
echo "add table=5 match=0 in_vport=1 action=fwd forw_mode=pkt" > $D/tcam_flow
cat $D/tcam_flow    # 期望 forw_mode=0(pkt), ctx_decode flow_based_forward=0, tc_to_q=1
# 再发 30 帧，同上采集
echo del > $D/tcam_flow
```
- 预期 ctx：flow `w0=000100a1`（flow_based_forward=1, tc_to_q=0），
  pkt `w0=400100a1`（tc_to_q=1, flow_based_forward=0）；两者
  `w1=01020000`（to_lan=1, flow_or_port=2）、`no_fwd=0 no_fwd_action=0 trap_reason=0`。
  记录 `res7_b31/scr_hit/res2_bits15_8`、`m2_reason`（TCP/pkt 差异）、
  pktmon 重写帧（DA=`00:e0:1a:5c:24:a6`、SA=`20:78:52:c9:7d:3c`）、
  `bbh_cnt` 与 netdev rx 增量；若全 0 记录 `e5_dump_pb` 中 `res*` 与 `scratch_res`。

**T3（forward + drop 对照）**
```sh
echo del > $D/tcam_flow
echo "add table=5 match=0 in_vport=1 action=drop" > $D/tcam_flow
cat $D/tcam_flow    # 期望 no_fwd=1, no_fwd_action=0, trap_reason=0
# 发 30 帧；cat e5_dump_pb；echo all > e5_dump_pb；cat m2_reason；pktmon
echo del > $D/tcam_flow
```
- 预期：ctx `w0=020000a1`（no_fwd=1, no_fwd_action=0, trap=0），
  `r2/r16/r41/r56/r58/r60` 均不因测试帧增长；记录 `res7_b31`/`scr_hit`
  是否仍置位（判断 drop 是否在 0x1e30→0x2380 前被看到）。

**T4（table 4 / IP_FLOW_DS + in_vport=2）**
```sh
echo del > $D/tcam_flow
echo "add table=4 match=0 in_vport=2 src=10.0.0.1 dst=10.0.0.2 sport=12352 dport=54332 proto=17 action=host trap=flow" > $D/tcam_flow
cat $D/tcam_flow    # table=4(IP_FLOW_DS), in_vport=2
# 从 vport2/if20（10.0.0.1）方向发 30 帧；cat m2_reason 前后差
echo del > $D/tcam_flow
```
- 预期：`m2_reason[58]` +30（r58 增量）；若 30 帧全 0 且 `res7_b31`=0，
  说明 table4/in_vport=2 方向不查（记录 key/ctx 与 `tcam_cnt`）。
- **T4b（补 p219 未测的 table4/in=1，从 if14 发）**：
  `echo "add table=4 match=0 in_vport=1 action=host trap=flow" > $D/tcam_flow`，
  发 30 帧（默认 key if14），期望 `r58` +30；随后 `del`。
- T4 发包若从 if14 发须把 `in_vport=2` 改 `1` 并去掉 `src=10.0.0.1`
  （用默认 `src=192.168.1.171`）；**in_vport 是 vport 编号，不是 port 号**：
  port0->vport1(if14), port1->vport2(if20), port2->vport3, port3->vport4, port4->vport5(SFP/5G)。

**T5（cpu_redirect 读回与写）**
```sh
cat $D/cpu_redirect          # cores 4/5/6 的 b7 b8 b9(redirect_mode) ba
echo 1 > $D/cpu_redirect     # 写 0x1bf9=1（核心 4/5/6）
cat $D/cpu_redirect          # 期望 b9=01
echo 2 > $D/cpu_redirect     # 回滚写 0x1bf9=0
cat $D/cpu_redirect          # 期望 b9=00
```
- 默认 `e5_cpu_redirect=0` 启动时不写；若 `echo 0 > cpu_redirect` 也会写 0
  （与 2 等价）。写操作走现有 `xrdp_m3_p215_set_redirect_mode`（仅 cores 4/5/6，
  与 p215/p217 redirect_mode 行为一致），打印 before/after。

## 5. 判读重点与风险

- **hit 判据**：`e5_dump_pb` 的 `scr_hit=1` 来自 `PD+0x110` BE bit31；
  `res7_b31=1` 是独立结果位；`res2_bits15_8==1` 是 p216 U-A 的 gate 观察项。
  若 T6 中 `scr_hit=1` 但 `m2_reason[58]` 不增，说明 host/trap 分发未走通；
  若两者均成立，p221 修复有效、p220 的 hit 读数错误被确认。
- **forw_mode 对照**：p220 命令 `forw_mode=flow` 实际写 0（pkt），p221 修正后
  flow→1、pkt→0；T2 用 `ctx_decode` 与 `cat tcam_flow` 的 `flow_based_forward`/`tc_to_q`
  验证，不再只看 `forw_mode` 参数名。
- `tcam_cnt` 的 live 计数接口在 p220/p221 恒 0（已标注不可用），**不要**
  用它判命中；以 `scr_hit`/`res7_b31`/`m2_reason` 为准；`tcam_cnt` 仍显示
  `force_ic` 与上次规则状态。
- 每次 `add` 前先 `del` 清旧规则；若 `del` 失败看 `dmesg` 的
  `readback_find_rc/readback_absent`；“命中后 counter 更新滞后 8–15s”已知，
  读取等待 ≥15s。
- 不 commit、不上板；T4 的 if20 源 IP/发送脚本由 board-b1 按现场接口调整，
  确保 `src`/`in_vport` 与实际入口 vport 一致。
