# M8 hwaccel p220 板测结果（M2/E5 TCAM host 命中与 e5_dump_pb BE 判别）

- 日期：2027-01-01 11:52–12:13（board-b1，唯一板锁）
- TAG：`p220`；启动 `TAG=p220 IFINDEX=20 SET_PORT=1 python3 port/owrt-test/p125_boot.py`
- 产物：`k618p220.elf` md5 `9a98b2196cf76545c2417b88ce389894`（43425800 B），DTB `3e9ecab17c3cfdecfec12f151f0342bc`；overlay `p220_overlay`（= p218f 参数栈 + `e5_tcam_action=1(host)`；`e5_force_ic=1 e5_tcam_trap=flow e5_tcam_auto=0 e5_tcam_table=5 e5_tcam_in_vport=1 e5_tcam_match=0`）。
- 启动：HA off→on，CFE `set_port 1`→`ldt 7661`→`r` 成功（booted True/panic False）；串口 `uname -r=6.18.69`、cmdline `root= rootwait console=ttyS0,115200 earlycon loglevel=4 panic=10 clk_ignore_unused pd_ignore_unused`（零 eMMC）；`tcam_flow env` 行 `sysconf_core4_base=0x82301b68 byte5=0x1 force_ic=1 keysize=32`；debugfs 具备 `e5_dump_pb/tcam_flow/tcam_cnt/rnr_dmem/m2_fc/force_ic`。
- 测试流：if14（192.168.1.171，00-E0-4C-68-0D-D4）→ 10.0.0.2:54332 UDP sport 12352 proto 17，目的 MAC=192.168.1.77 邻居 `20-78-52-C9-7D-3C`，每项 30×16B；PS1 `C:\temp\m8-e3\p217-send.ps1 -Idx 14 -SrcIp 192.168.1.171 -SrcPort 12352 -DstPort 54332 -Rounds 1 -WaitMs 18000`；pktmon 全 NIC（ETL `C:\temp\m8-e3\p220-*.etl`）。
- 日志：`port/owrt-test/logs/p220-run.txt`、`p220-results.json`、`p220-bootcheck.txt`、`p220-base-*.txt`、`p220-P220-{1..5}-*.txt`、`p220-postcheck*.txt`、`board-p220.log`。

## 1. 汇总表

| 项 | 规则（table / in / action） | readback 关键字段 | m2_reason Δ（30 帧后） | pktmon 测试流 | E5 测试 buffer | 结论 |
|---|---|---|---|---|---|---|
| P220-1 | table5 in=1 `action=host trap=flow` | `action=1(ictx=2) forw_mode=1(flow)` ctx=`020308a1 01020000 00c0fe00 00000000`；add_rc=0 ctx_match=1 | **r58 +30**；r2=0 r16=0 r56=0；总 1438→1513 | Tx 含测试帧、**Rx=0、test_rewrite=0** | **c4b1 命中**：test key nz=16；`res7_b31=1`、`res2_be=80000000`；scratch_res 尾 `80000000` | **TCAM table5 in=1 host 规则命中确认**（CPU reason 计入 r58），但主机侧/if20 无包 |
| P220-2 | table5 in=1 `action=fwd ... forw_mode=flow`（**解析后实际 forw_mode=0=pkt**） | `action=0(ictx=1) forw_mode=0` ctx=`400000a1 01020000 00c0fe00 00000000`；add_rc=0 ctx_match=1 | 仅背景 `{"41":17}`；r58/r2/r16/r56=0 | Tx 210、**Rx=0、test_rewrite=0** | c4b1 仍为 P220-1 key/W0（**未刷新**） | fwd（实际 pkt 模式）无出口；命中无正向计数证据 |
| P220-3 | table5 in=1 `action=fwd ... forw_mode=pkt`（**解析后实际 forw_mode=1=flow**） | `action=0(ictx=1) forw_mode=1` ctx=`000100a1 01020000 00c0fe00 00000000`；add_rc=0 ctx_match=1 | 仅背景 `{"41":40}`；r58/r2/r16/r56=0 | Tx 210、**Rx=0、test_rewrite=0** | c4b1 仍为 P220-1（未刷新） | fwd（实际 flow 模式）无出口；命中无正向计数证据 |
| P220-4 | table5 in=1 `action=drop` | `action=2(ictx=4) forw_mode=1` ctx=`020100a1 01020000 00c0fe00 00000000`；add_rc=0 ctx_match=1 | 仅背景 `{"41":39}`；r58/r2/r16/r56=0 | Tx 210、Rx=0（drop 预期 0） | c4b1 仍为 P220-1（未刷新） | 无出口符合 drop；但无法区分“命中后丢弃”与“未命中” |
| P220-5 | table4 in=1 `action=host trap=flow` | cfg4 指针 0x1e80→0x1f40，slot 0x1f40 末字 `0410009f`；ctx=`020308a1 01020000 00c0fe00 00000000`；add_rc=0 ctx_match=1 | `{"12":1,"41":64}`，**r58=0** | Tx 210、**Rx=0、test_rewrite=0** | c4b1 仍为 P220-1（未刷新） | table4 in=1 host 未出现 r58 +30（US 入口未走 table4 或 in=1 不匹配） |

所有 5 项：`tcam_cnt live_vals=0,0,0,0,0,0`（恒定 0，命中时也不增）；`m2_natc added=0`（测试未加 NATC）；`del` 后 `readback_absent=True` 且 cfg4/5 指针回滚（P220-1/P220-5）；E5 active 恒 2（c4b0 背景、c4b1 仅 P220-1 后保持）。

## 2. 基线（P220-0）

- `tcam_flow`：`no active rule (last.valid=0)`；cfg4/5（cores 4/5/6）：`cfg4_cmd=0x1e80`、`cfg5_cmd=0x1f00`，`res=0x017c ctx=0x01f0 scratch=0x00c0 ks=32 cls=0`。
- `rnr_dmem`（`dd bs=32768` 完整读，17923 B）：槽 `0x1e80=0410009f`（table4 term）、`0x1ec0=0010009f`、`0x1f00=0510009f`（table5 term）、`0x1f80=0110009f`，`0x1f40` 全 0。
- `m2_fc`：`ffc=1 def_flow_mode=1 def_flow_sel=0 bridge_iso_map=0x3f e5_enable=1 e5_phy_egress=0 e5_tx_flow=2 e5_to_lan=1 e5_l2_dst_mac=00:e0:1a:5c:24:a6 e5_l2_src_mac=20:78:52:c9:7d:3c e5_dir=1 e5_3tup=1`；`SYS_CONF core4 byte4=0x80 full_flow_cache=1 byte5=0x1 force_ic_ip_flow=1`。
- `m2_reason`：total=1435 `r2=0 r16=0 r41=1391 r56=0 r12=36 r42=8`；e5 active=2（c4b0/c4b1 均 `res2_be=80000000`、背景 key）；`m2_natc state added=0`。
- `tcam_flow`/`e5_dump_pb` 在 p220 前存在读长度限制：BusyBox `cat` 只读首个 4 KiB，p220 驱动对 `*ppos!=0` 返回 0；本轮统一用 `dd if=... bs=32768/131072 count=1 > /tmp/...` 后取回，已在报告中按完整数据判读。

## 3. P220-1（table5 in=1 host trap=flow）：唯一正向命中

- add 回显：`p218 tcam_flow: add ... table=5(IP_FLOW_US) action=1(host) trap=2(flow) to_lan=1 egress=2 tx_flow=2 queue=161 forw_mode=1 ... in_vport=1`；`key=c0a801ab0a0000023040d43c0800000000000000000000000000000000011105`，`mask=ffffffffffffffffffffffffffff000000000000000000000000000000ffffff`，`ctx=020308a1 01020000 00c0fe00 00000000`，`add_rc=0 drv_rc=0 lkup_rc=0 ctx_match=1 live_find_rc=0 live_ctx` 一致。
- cfg5 指针 `0x1f00 → 0x1f40`；shadow slot 0x1f40 命令（BE 解码）：`a84a0000`=SOURCE_IP@0 size4 cmdid10、`ac4b0004`=DEST_IP@4、`a4420008`=PARSER_4@8、`9a21000c`=PARSER_2@12、`0018001d`=INGRESS_PORT@29、`a310001e`=PARSER_1/proto@30、`0510009f`=term table5@31（`src_offset` 是固件内部 header 偏移 0xa8/0xac/0xa4/0x9a/0xa3，非 key 偏移；term 字高字节=table id）。cfg4 保持 0x1e80。
- 30 帧后：`m2_reason` total 1438→1513，`DELTA {"12":1,"41":44,"58":30}`；**r58 精确 +30**（`trap=flow` 对应 reason 2；按枚举顺序 `rdpa_cpu_rx_reason_udef_0=56`，故 r58=`udef_2`）。r2/r16/r56 均 0。
- 设备计数：m3lan0 rxP +55、m3lan1/4 各 +4（背景量级），br-lan rxP +63；各 netdev txP 0；BBH[0]/[1]=55/55、[4]=77（背景）；无测试帧 +30 到 if20。
- pktmon 全 NIC：测试 UDP 行存在（Tx 层 211 行总），**Rx=0、rewrite_to_if20=0、test_rewrite=0**；主机侧无 30 个测试回包/重写帧。
- `e5_dump_pb all`：active=2。c4b1 为本测试流：
  - `key_hex=3040d43cc0a801ab0a00000208007d3c00000000000000000000000000011105`（sport/dport 在前，含 src/dst，`is_test=true`，`scr_key_nonzero=16`）；
  - `W0=d8afade4 W1=3c4000d6 W2=8c009c44 W3=8c004840 W0q=347 W2tx=0x0 done=1 f24=0 f58=0x0 f59=0 txidx=0x0`；
  - `res0..7_be = 00000000 00000000 80000000 00000000 00000000 00000000 00000000 80000000` → **res7_b31=1（TCAM hit 字）**；`res2_bits15_8=0`（gate 位未置）；
  - `scratch_res=020308a10102000000c0fe0000000000800000000000`：前 16 B 恰为规则 ctx（`020308a1 01020000 00c0fe00 00000000`），随后 4 B `80000000` 为 hit 字，末尾 `0000`；
  - 当前 p220 源码 `scr_hit=readb(PD+0x113)&0x80`，实测 `scr_hit=0`；而 hit 字 `80000000` 的 byte0=0x80 在 0x110，说明 **p220 的 scr_hit 读数仍存在字节偏移错误（应读 0x110 或在 0x110 做 be32 读）；本轮未改源码**。
  - 对比 p220 build 文档 §3/§4 所述“scratch_res[256..277] 前 16B 为 result、272..275 hit 字”：实测前 16B 与 rule ctx 完全相同，更像 scratch_res 首 16B 是 ctx（或 result 被 ctx 覆盖），需 dp3b 复核驱动偏移；hit 字 `80000000` 和 `res7_b31=1` 两项独立一致，命中事实不变。
- del：`del ... readback_find_rc=-5(readback_absent=1)`；cfg5 回 0x1f00；slot 0x1f40 内容保留（shadow），0x1e80/0x1f00 不变。

## 4. P220-2/3/4（fwd / fwd / drop）

- **解析器映射坑**：p220 源码 `forw_mode` 解析将 `flow` 映射为 0、`pkt` 映射为 1（参数文档与 `ictx.forw_mode ? rdpa_forwarding_mode_flow : pkt` 的语义是 0=pkt、1=flow）。因此：
  - P220-2 命令写 `forw_mode=flow`，readback `forw_mode=0`，实际执行 **pkt 模式**，ctx=`400000a1 01020000 00c0fe00 00000000`；
  - P220-3 命令写 `forw_mode=pkt`，readback `forw_mode=1`，实际执行 **flow 模式**，ctx=`000100a1 01020000 00c0fe00 00000000`。
  - 两种模式本轮都测到了，但标签与文档相反，需在驱动 parser 修正并记录到结论。
- P220-2：reason delta 仅背景 r41+17；P220-3 仅背景 r41+40；P220-4 仅背景 r41+39；三者 **r2/r16/r56/r58=0**，pktmon 测试 UDP **Rx=0、test_rewrite=0**，E5 c4b1 均保持 P220-1 数据未刷新（只有背景下 c4b0 在变）。
- P220-4 drop：无出口符合 drop 语义，但因为没有可用 counter/CPU reason/scratch 刷新，不能区分“规则命中后 drop”还是“规则根本未命中”；与 p218/p219 一样，正向命中只能靠 host action 的 r58/buffer 校准。
- 备注：`tcam_flow` P220-2/3/4 的规则 `add_rc=0 ctx_match=1`，cfg5 均切到 0x1f40，slot 0x1f40 命令相同（仅 ctx 不同）；key/mask 与 P220-1 完全一致。因此 fwd 两种模式 0 出口是在“表项可安装且 shadow 命令正确”的前提下观察到的。

## 5. P220-5（table4 in=1 host trap=flow）

- add 后：cfg4 指针 0x1e80→0x1f40；cfg5 保持 0x1f00；slot 0x1f40 命令与 P220-1 相同但 term 为 `0410009f`（table4）；`add_rc=0 ctx_match=1`，ctx=`020308a1 01020000 00c0fe00 00000000`。
- 30 帧后：reason delta `{"12":1,"41":64}`，**r58=0**；pktmon Rx=0；E5 c4b1 仍为 P220-1；无 NATC/BBH 测试增量；del 后 cfg4 回 0x1e80、readback_absent=1。
- 结论：US 入口流量没有触发 table4 in=1 host 的 r58（与 p219 table4 in=2 forward 0 命中一致）；table4（DS）在本环境 US 入口路径未命中，或 in_vport=1 与 table4 的实际 ingress 映射不符。下一步应做 **table4 in=2 带流量**（p219 仅做了 C 类 add/del 无流量）并核对 fw 选用 module4/module5 与 `rdpa_if` 编码。

## 6. 关键结论与异常

1. **正向命中共识**：p220 BE 修正后的 `e5_dump_pb` + 全量 `m2_reason` 首次抓到“测试流命中”三件套：`scratch_key` 精确含测试 5-tuple、`res7_b31=1`、`scratch_res[272..275]=0x80000000`，并伴随 `m2_reason[58]`（udef_2，trap=flow）+30；table5 in=1 + key/mask 布局正确，TCAM 规则确实被数据面匹配。
2. **仍未打通**：命中的 30 帧没有出现于 if20/主机 Rx（pktmon Rx=0），本机 netdev 也无 30 帧对应接收；仅 CPU reason r58 计数（host trap 路径），说明源/结果处理仍缺门（与 p216 U-A/H-A 方向一致：TCAM 命中后仍未走通公共尾/结果 gate）。`res2_bits15_8=0`（gate 判据未置）与 host 命中并存，提示 result 的 gate/fwd 字段仍需核对。
3. **仪表 bug（需 dp3b 修）**：
   - `scr_hit=readb(PD+0x113)&0x80` 实测恒 0（hit 字 80000000 在 0x110）；本轮以 `res7_b31`/`scratch_res` 判读命中。**下版应改为读 0x110（或 be32 readl(0x110)>>31）**。
   - `tcam_cnt` 的 `live_vals` 在 P220-1 命中时仍全 0（add/del 也全 0），无法作为命中证据；需检查 counter 更新/读取路径。
   - `forw_mode` parser 字符串映射反了：`flow→0(pkt)`、`pkt→1(flow)`；需修正为 `flow→1, pkt→0`。
   - `scratch_res` 前 16B 实测等于 rule ctx，而非文档所称 result；需复核 `e5_dump_pb` 中 result/ctx 偏移说明。
4. **P220-2/3 fwd 与 P220-4 drop**：由于命中证据不可见（counter=0、E5 buffer 不刷新、无 r58），只能确认“无出口/无重写”；fwd 两种模式在规则可安装前提下均 0 出口，drop 0 输出符合语义但未证明命中。
5. **P220-5 table4 in=1 host**：r58=0，US 入口未命中 table4 in=1；后续优先做 table4 in=2 带流量。
6. **无 Oops/零 eMMC**：postcheck uname 6.18.69、4 模块在、IRQ36=1112、cmdline `root= rootwait ...` 无 mmcblk、`dmesg` Oops/BUG/panic 计数=0；所有规则已 del 并回读 absent。
7. **收尾**：HA off 12s 后 entity/siblings off、metering **V=233 W=0 mA=0**、board ping FAIL；host if14 的 `10.0.0.2/32` 路由与 .77 临时邻居已删除（ping 清理后 100% loss）；无残留测试规则/临时配置。

## 7. 下一步建议

- 先修 p220 仪表：`scr_hit` 偏移、`tcam_cnt` 递增/读取、`forw_mode` 字符串映射，并复核 `scratch_res` result/ctx 布局。
- 用 P220-1 的命中配置做最小变量：保持 table5 in=1 host action 不动，仅改 result 的 gate/action（`res2` bits15:8、`res7`、`action`），观察 if20/本机 netdev 是否出现 30 帧；同步在命中瞬间抓 `e5_dump_pb` 全 512B（当前 r58 已证明 trap 路径激活）。
- table4 带流量测试（in=2 / in=1）、以及 `e5_tcam_trap=0`/其他 trap_reason 的 r58 映射确认；确认 fw 实际加载 module4 还是 module5 以及 `ingress_port` 的 `rdpa_if` 编码。
- 若需确认 fwd 是否命中：优先修好 `tcam_cnt` 或使用 host action 衍生法（如 fwd+actions/counter）做正向对照。

## 8. 产物与日志清单

- 脚本：`port/owrt-test/p220_variant.py`
- 运行日志：`port/owrt-test/logs/p220-run.txt`、`p220-results.json`、`p220-bootcheck.txt`、`board-p220.log`
- 基线/明细：`p220-base-*.txt`、`p220-P220-{1..5}-{add-cmd,del-cmd,tcam-add,tcam-del,tcamcnt-add,tcamcnt-post,tcamcnt-del,dmem-add,dmem-del,e5all,m2fc-pre,m2fc-post,dev-pre,dev-post,bbh-pre,bbh-post,natc-post,dmesg,ps1,e5all-scanreset,e5all-cmd}.txt`、`p220-postcheck*.txt`、`p220-haoff.txt`（reason delta/pktmon 汇总在 `p220-run.txt` 与 `p220-results.json`）
- pktmon：`C:\temp\m8-e3\p220-*.etl`（Windows）
