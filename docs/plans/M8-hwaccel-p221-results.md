# M8 hwaccel p221 板测结果（TCAM table5/table4 命中矩阵、trap reason 映射与 scr_hit 修复验证）

- 日期：2027-01-01 13:02–13:24（board-b1，唯一板锁）
- TAG：`p221`；启动 `TAG=p221 IFINDEX=20 SET_PORT=1 python3 port/owrt-test/p125_boot.py`
- 产物：`k618p221.elf` md5 `84d915de5bbaec01afe23f9f21880ab1`、sha256 `0159083d43204e872c5129b231801bb0c810fa2b970a7adcf17dced28f763267`（43425800 B）；DTB md5 `3e9ecab17c3cfdecfec12f151f0342bc`（7661 B）。
- 启动：HA off→on，CFE `set_port 1`→`ldt 7661`→`r` 成功（booted True / panic False / saved 30125）；串口 `uname -r=6.18.69`；cmdline `root= rootwait console=ttyS0,115200 earlycon loglevel=4 panic=10 clk_ignore_unused pd_ignore_unused`（零 eMMC）；boot overlay 含 `lport_ports=0x13 nd_lport_mask=0x13 ... e5_enable=1 e5_force_ic=1 e5_tcam_trap=flow e5_tcam_auto=0 e5_tcam_table=5 e5_tcam_action=1 e5_tcam_in_vport=1 e5_tcam_match=0 ...`；dmesg 见 `p217 force_ic: core=4..15 ... byte5=0x0->0x1 rb=0x1 force_ic=1`、stage3 force_ic apply rc=0、p221 debugfs `{arl_dump,cpu_redirect,e5_dump_pb,force_ic,m1_bridge,m1_restore,m1_vport,m2_fc,m2_natc,m9_tx_fpm,m9_tx_test,redirect_mode,rnr_dmem,tcam_cnt,tcam_flow,tx_qos}` ready。
- 启动 marker：本次 `dmesg | grep -E 'm3-2027-01-01-p221|p221 loaded|p221'` 无输出（未保留 `p221 loaded` 行）；身份由 overlay、debugfs `ctx_decode`/`cpu_redirect` 与 12 核 force_ic 0→1 证明。
- 测试流：if14（192.168.1.171，00-E0-4C-68-0D-D4）→ 10.0.0.2:54332 UDP sport 12352 proto 17，目的 MAC=192.168.1.77 邻居 `20-78-52-C9-7D-3C`，每项 30 帧（T1 为 10 帧）；PS1 `C:\temp\m8-e3\p221-send.ps1 -Idx 14 -SrcIp 192.168.1.171 -SrcPort 12352 -DstPort 54332 -Count 30 -WaitMs 18000 -Tag p221-<T>`；pktmon 全 NIC（`C:\temp\m8-e3\p221-*.etl/.txt`）。T4a 额外在 if20 临时加 `10.0.0.1/24`，删 `10.0.0.2/32` 路由后从 if20（192.168.1.100，00-E0-1A-5C-24-A6）直发。
- 调试读取注意：BusyBox `cat` 对 debugfs 只读首个 4 KiB，本轮 `e5_dump_pb`/`m2_fc` 统一 `dd if=... bs=32768/131072 count=1 > /tmp/...` 后取回；pktmon `.txt` 为 UTF-16LE；`scr_hit(PD+0x110 BE bit31)` 为 p221 修复后的读数，`scr_hit_old(PD+0x113 readb&0x80)` 为旧读数。
- 日志：`port/owrt-test/logs/p221-run.txt`、`p221-results.json`、`p221-bootcheck.txt`、`p221-{T6,T1-trap0,T1-trap4,T2-flow,T2-pkt,T3-drop,T4a,T4b}-*.txt`、`p221-T5-*.txt`、`p221-T6b-*.txt`、`p221-postcheck-final.txt`、`p221-haoff.txt`、`p221-host-cleanup.txt`、`board-p221.log`。

## 1. 基线（P221-0）

- `tcam_flow`：`no active rule (last.valid=0)`；env 行 `sysconf_core4_base=0x82301b68 byte5=0x1 force_ic=1 drv_tcam_keysize_get_rc=0 keysize=32`；cfg4/5（cores 4/5/6）`cfg4_cmd=0x1e80 cfg5_cmd=0x1f00 res=0x017c ctx=0x01f0 scratch=0x00c0 ks=32 cls=0`。
- `m2_fc cfg`：`ffc_param=1 def_flow_mode=1 def_flow_sel=0 bridge_iso_map=0x3f e5_enable=1 m2_flow_sel_mask=0 e5_ttl=0 e5_l2_dst_mac=00:e0:1a:5c:24:a6 e5_l2_src_mac=20:78:52:c9:7d:3c e5_phy_egress=0 e5_tx_flow=2 e5_to_lan=1 e5_actions=0 e5_fwd_action=0 e5_l2_offset=18 e5_l2_hdr_size=14 e5_dir=1 e5_3tup=1 e5_redirect_mode=-1 e5_ssid=0 three_tuple_enable=1 e5_queue=-1`；core4..15 `byte4=0x80 full_flow_cache=1 byte5=0x1 force_ic_ip_flow=1`。
- `m2_reason`：total=1114 `r2=0 r16=0 r41=1071 r56=0 r58=0 r60=0`；e5 active=2（c4b0/c4b1 背景 IPv6/mDNS，`res2_be=00000129/80000000`、`scr_key_nonzero=18`、`scr_hit=0`）。
- `cpu_redirect`：c4/c5/c6 `b7=00 b8=00 b9=00 ba=00`。
- `tcam_cnt`：`last_valid=0`，驱动 note `live_vals_not_usable_p220_p221(reads_0); use scratch_hit/res7_b31 as TCAM hit evidence`。

## 2. 汇总表

统一：table5 规则 src=192.168.1.171 dst=10.0.0.2 sport=12352 dport=54332 proto=17 in_vport=1 etype=0x800（defaults action=1/trap=flow/to_lan=1/egress=2/tx_flow=2/queue=161/forw_mode=1/qos=0/prio=0/ct=0/match=0/mcast=0；mask=`ffffffffffffffffffffffffffff000000000000000000000000000000ffffff`，key 除 in_vport/table 位外均为 `c0a801ab0a0000023040d43c0800...`）。所有规则 `add_rc=0 drv_rc=0 lkup_rc=0 find_rc=0 ctx_match=1 live_ctx` 一致；`del` 后 `readback_absent=True`、cfg 指针回滚。

| 项 | 规则（add 原命令） | ctx / ctx_decode | m2_reason Δ（30 帧；T1 为 10 帧） | tcam_cnt | pktmon 全 NIC | E5 测试 buffer（c4b1） | 结论 |
|---|---|---|---|---|---|---|---|
| T6 | `add table=5 match=0 in_vport=1 action=host trap=flow` | `020308a1 01020000 00c0fe00 00000000`；`action=2(host) trap_reason=2(flow) flow_based_forward=1 no_fwd_action=1 no_fwd=1 to_lan=1 flow_or_port=2 cntr_id=6` | `{"12":1,"41":99,"58":30}`；total 1121→1251；**r58 +30**；r2/r16/r56/r60=0 | 全 0 | udp Tx 210 行、**Rx=0、test_rewrite=0**；背景重写 44/48 | **无测试 key**（见 T6b；c4b0/c4b1 均背景） | **table5 in=1 host trap=flow 命中确认**：r58=udef_2 +30；ctx w0=`020308a1` |
| T1-trap0 | `add table=5 match=0 in_vport=1 proto=17 action=host trap=0` | `020300a1 01020000 00c0fe00 00000000`；`trap_reason=0(oam) ... no_fwd=1` | `{"12":1,"41":41,"42":4,"56":10}`；1288→1344；**r56 +10**；r2/r16/r58/r60=0 | 全 0 | udp Tx 72、**Rx=0、test_rewrite=0** | **测试流命中**：key=`3040d43cc0a801ab0a00000208007d3c...00011105`（nz=16）；`scr_hit=1`、`scr_hit_old=0`、`res7_b31=1`、`res2_bits15_8=0`、`res2_be=80000000`；`scratch_res=020300a10102000000c0fe0000000000800000000000`；W0=`905b3f73` W1=`3c40006a` W0q=126 done=0 | **trap=0 → r56(udef_0) +10**；TCAM 命中 + `scr_hit` 修复生效 |
| T1-trap4 | `... proto=17 action=host trap=4` | `020310a1 01020000 00c0fe00 00000000`；`trap_reason=4(bcast) ... no_fwd=1` | `{"12":1,"41":34,"60":10}`；1362→1407；**r60 +10**；r2/r16/r56/r58=0 | 全 0 | udp Tx 70、**Rx=0、test_rewrite=0** | c4b1 仍为 T1-trap0 测试缓冲（scratch_res=`020300a1...`，未刷新为 trap4） | **trap=4 → r60(udef_4) +10**；E5 buffer 未刷新（异常/时序） |
| T2-flow | `add table=5 match=0 in_vport=1 action=fwd forw_mode=flow` | `000100a1 01020000 00c0fe00 00000000`；`action=0(forward) trap_reason=2 flow_based_forward=1 no_fwd_action=0 no_fwd=0` | 仅 `{"41":20}`；1418→1438；**r2/r16/r56/r58/r60=0** | 全 0 | udp Tx 210、**Rx=0、test_rewrite=0** | 仍为 T1-trap0 缓冲（`020300a1...`，未刷新） | 无 CPU reason 增量、无出口；E5 buffer 未刷新 |
| T2-pkt | `... action=fwd forw_mode=pkt` | `400000a1 01020000 00c0fe00 00000000`；`flow_based_forward=0 tc_to_q=1 trap_reason=0 ...` | 仅 `{"41":38}`；1455→1493；**r2/r16/r56/r58/r60=0** | 全 0 | udp Tx 211、**Rx=0、test_rewrite=0** | **测试流命中**：同 key（nz=16）；`scr_hit=1`、`scr_hit_old=0`、`res7_b31=1`、`res2_bits15_8=0`、`res2_be=80000000`；`scratch_res=400000a10102000000c0fe0000000000800000000000`；W0=`d00c98fb` W1=`3c4080b5` W0q=305 done=1 | TCAM 命中并写 ctx，但无 reason 增量/0 出口 |
| T3-drop | `... action=drop` | `020100a1 01020000 00c0fe00 00000000`；`action=2(drop) flow_based_forward=1 no_fwd=1 ...` | 仅 `{"41":44}`；1498→1542；**r2/r16/r56/r58/r60=0** | 全 0 | udp Tx 420（30×层重复）、**Rx=0、test_rewrite=0** | **测试流命中**：同 key（nz=16）；`scr_hit=1`、`res7_b31=1`、`res2_be=80000000`；`scratch_res=020100a10102000000c0fe0000000000800000000000`；W0=`d057fc7e` W1=`3c40c01c` W0q=504 done=0 | TCAM 命中写 ctx；drop 预期 0 出口，无 reason 增量 |
| T4a | `add table=4 match=0 in_vport=2 src=10.0.0.1 dst=10.0.0.2 sport=12352 dport=54332 proto=17 action=host trap=flow`；if20 直发（键含 `0a0000010a000002...00021104`） | `020308a1 01020000 00c0fe00 00000000`；同 host trap=flow ctx | `{"12":3,"41":427}`；1583→2013；**r58=0** | 全 0 | udp 全 `[Tx] if20(00-E0-1A...)→board` 180 行（30×6）、**Rx=0**；无重写 | 无测试流 buffer（c4b1 背景 `9213a78f...`，scr_hit=0） | **table4 IP_FLOW_DS in_vport=2 未命中**；PS if20 txU +30 证帧已发 |
| T4b | `add table=4 match=0 in_vport=1 action=host trap=flow`（if14 发，键尾 `...00011104`） | `020308a1 01020000 00c0fe00 00000000` | `{"12":1,"41":225}`；2114→2340；**r58=0** | 全 0 | udp Tx 210、**Rx=0、test_rewrite=0** | 无测试流 buffer（c4b1 背景 nz=15 `f38014eb...`、scr_hit=0） | **table4 IP_FLOW_DS in_vport=1 未命中** |
| T5 | `cpu_redirect` debugfs（无帧） | c4/c5/c6 `b7=00 b8=00 b9(redirect_mode)=.. ba=00` | — | — | — | — | `echo 0`→b9=00；`echo 1`→b9=01；**`echo 2`→b9=02**（不是 0）；`echo 0`→b9=00 全部恢复；b7/b8/ba 恒 0 |

## 3. 关键发现

### 3.1 TCAM table5 in=1 命中与 trap reason 映射
1. **trap=0/2/4 → CPU reason 固定映射得到一一确认**：trap=0 `r56(udef_0)+10`；trap=2(flow) `r58(udef_2)+30`；trap=4 `r60(udef_4)+10`；三者均 `action=host`、同一 5-tuple、同一 table5 in=1 规则，仅 trap 字段变化。T6 的 `r58+30` 与 p220 P220-1 一致且可重复。
2. **`scr_hit` BE 修复生效**：p221 以 `read_be32(PD+0x110)>>31` 读取；T1-trap0/T2-pkt/T3 的测试 buffer（c4b1）均得到 `scr_hit=1`、`scr_hit_old(0x113&0x80)=0`、`res7_b31=1`、`res2_be=80000000`，`scratch_res[256..277]` 首 16B 精确等于规则 ctx（`020300a1...`/`400000a1...`/`020100a1...`），随后 4B `80000000`。证明 `scratch_res` 前 16B 仍为 ctx/结果混合布局（与 p220 观察一致），hit 字 `80000000` 与 `res7_b31=1` 独立一致。
3. **action=forward/drop 无 CPU reason 增量**：T2-flow/T2-pkt/T3 的 r2/r16/r56/r58/r60 全 0，仅背景 r41 增加；T2-pkt/T3 的 E5 测试缓冲仍证明规则已查表并写 ctx（res7_b31=1），T2-flow 缓冲未刷新。所有三项 pktmon 均 `Rx=0/test_rewrite=0`；对应 netdev tx 增量 0，BBH 仅背景。
4. **T6 flow-trap 未在 E5 active buffer 留下测试帧**：T6 首次 dump（18s 后）与 T6b 复测（规则重加，发包后 1.5s/3.0s 立即 `echo all` + dd）均只见背景 c4b0/c4b1（`scr_hit=0`；T6b c4b1 背景 `f38014eb...`）。T6 命中由 `r58+30` 与 ctx w0=`020308a1` 证明；`scr_hit` 修复的正证据来自 T1-trap0/T2-pkt/T3 测试 buffer。T1-trap4 与 T2-flow 的 c4b1 同样未刷新（仍为 T1-trap0 缓冲）。

### 3.2 table4 IP_FLOW_DS 未命中
- **T4a（table4 in_vport=2，if20 直发）**：规则 key 正确写入（`...00021104`），宿主 `10.0.0.1/24` + 直连邻居 + if20 txU +30 确认 30 帧已发出；pktmon 180 条 UDP 全为 if20 `[Tx]`（30×6 层重复），**Rx=0/重写=0**；r58=0；E5 无测试流 buffer。脚本 `pktmon_general` 将 T4a 的 Tx 层误标为 `rewrite_to_if14/test_rewrite=180`，本报告按原始 pktmon 方向更正。
- **T4b（table4 in_vport=1，if14 发）**：key 末尾 `...00011104`，`add_rc=0 ctx_match=1`；r58=0；pktmon Rx=0；E5 c4b1 仅背景。结合 p220 P220-5（table4 in=1 无 r58），**table4 DS 的 in=1/in=2 带流量均未命中**；当前测试流（if14→10.0.0.2:54332）走 table5 US 路径，不走 table4 DS 查找（或 table4 需要其他入口/方向条件）。

### 3.3 tcam_cnt / CPU redirect / 仪表
- **tcam_cnt 仍不可用**：全部 8 项 `add_vals=0,0,0,0,0,0`、`live_vals=0,...`、`del_vals=0,...`；命中（T6 r58+30）时仍全 0。命中证据改用 `m2_reason` 增量 + E5 `scr_hit`/`res7_b31`/`scratch_res`。
- **cpu_redirect（T5）**：`echo 1`→b9=01，`echo 2`→b9=02（驱动注释“写 0|1|2 即写 0x1bf9”，并非把 2 映射回 0）；`echo 0`→00；c4/c5/c6 一致，b7/b8/ba 恒 0。
- **调试接口异常**：(a) 启动 dmesg 未保留 `p221 loaded` marker；(b) `cat` 截断 4 KiB（已用 dd 规避）；(c) p221_round 的 e5 解析 regex 未匹配 `scr_hit(PD+0x110 BE bit31)=` 导致 JSON 中 `scr_hit=None`，原始日志正确，本报告从 raw 重解析；(d) `tcam_flow` 的 `in=` 参数被解析为 `in_vport=`（结果正确）；(e) pktmon 每帧捕获 ~6–7 条分层重复，Tx 行不可当发送帧数（PS 统计为准）。

## 4. 收尾与零 eMMC

- **规则清理**：T6b 后 `tcam_flow` 为 `no active rule (last.valid=0)`，cfg4/5 回 `0x1e80/0x1f00`；`cpu_redirect` c4/c5/c6 全 `b7=00 b8=00 b9=00 ba=00`。
- **postcheck（`p221-postcheck-final.txt`）**：`uname 6.18.69`、uptime 16:58、lsmod 含 `xrdp_m3_probe`/`bcm_lport_phys`/`bcm_support_probe`/`bdmf_probe`、IRQ36=1647（xrdp_m3_rx）、cmdline `root= rootwait ...` 无 mmcblk；`dmesg` Oops/BUG/panic/Call trace 匹配 0 行（另 `p221-results.json postcheck_oops_count=0`）。
- **HA off 12s**：entity/siblings 全 off、board ping FAIL；metering **V=232 W=0 mA=0**（`p221-haoff.txt`）。
- **宿主机恢复**（`p221-host-cleanup.txt`）：`10.0.0.1/24`（if20）与 `10.0.0.2/32` 路由、`.77`/`10.0.0.2` 邻居已删；pktmon stop/filter clean（PKTMON=0）；NIC 基线：if12=192.168.1.104/24、if14=192.168.1.171/24、if20=192.168.1.100/24+192.168.2.106/24、if27=192.168.1.101/24；board 断电后 ping 192.168.1.77=100% loss。

## 5. 结论与下一步建议

1. **结论**：table5 US in_vport=1 规则对测试流可命中且结果稳定：`trap=0/2/4` 分别产生 r56/r58/r60 +N；`scr_hit` BE 修复正确（测试 buffer `scr_hit=1`、`res7_b31=1`、`scratch_res` 含 ctx + hit 字 `80000000`）。但 `action=forward`/`drop` 无 CPU reason 增量；全部方向/规则 pktmon **Rx=0、无重写帧**，E5 仍未产生硬件出口帧。table4 DS in=1/in=2 带流量均未命中，当前流只走 table5 US。
2. **下一步**：
   - 针对已确认命中的 T1-trap0/T2-pkt/T3 测试 buffer，对比 `res0..7` 与 ctx：三者均 `res7_b31=1`、`res2_be=80000000`、`res2_bits15_8=0`；继续单变量设置 `res2_bits15_8`（gate）与 `res7/actions`，观察是否出现 if20/if14 重写帧或 netdev/BBH 增量（p222 方向）。
   - T6 flow-trap 的 E5 缓冲未刷新原因需排查（是 flow trap 路径未走 E5 debug 写，还是缓冲在 1.5s 内被背景覆盖/位于未扫描 core/buf）；T6 命中判据可固定用 r58 增量 + ctx。
   - table4 DS 若要命中，需查清入口方向（DS 可能只在 WAN→LAN/downstream 路径查找）与 4-tuple/方向键字段；当前从 LAN 口进入的 UDP 流不命中 table4 in=1/in=2。
   - 仪表侧：`tcam_cnt` live/read 仍全 0；`scr_hit` 脚本解析需匹配新格式；`e5_dump_pb` 的 `scratch_res` 前 16B=ctx 与文档不符，需 dp3b 更正；启动 marker 需确认保留。
