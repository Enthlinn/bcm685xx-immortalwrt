# M8 hw-m2 p219 force_ic TCAM cfg/cmd 表核对与 table5-in1 / table4-in2 板测结果（2027-01-01）

板测执行：board-b1；板子冷启一次，`TAG=p219 IFINDEX=20 SET_PORT=1 python3 port/owrt-test/p125_boot.py`；启动后 `uname -r=6.18.69`、cmdline `root= rootwait ...`（零 eMMC）。宿主 if14（192.168.1.171，00-E0-4C-68-0D-D4）发 30×16B UDP 12352→54332 proto17 至 10.0.0.2，目的 MAC 由静态邻居 `192.168.1.77=20:78:52:c9:7d:3c` 解析；PS1 全 NIC pktmon 抓包。每轮读 `tcam_flow`、`tcam_cnt`、`rnr_dmem`、`e5_dump_pb`、m2_reason/m2_natc/设备计数与 BBH。

## 1. 产物、启动与参数

| 项目 | 值 |
|---|---|
| `/mnt/c/tftproot/k618p219.elf` md5 | `817654bd93293705f0ef22e1ef720e7d` |
| ELF sha256 | `dc54c8a6a02d7848e3d8cf0066ddd9ecc0bd22eb28ee3a6c303bcae0d6fcf40c` |
| DTB md5 / sha256 | `3e9ecab17c3cfdecfec12f151f0342bc` / `910816d4…29c5` |
| boot marker | `[18.165456] xrdp_m3: m3-2027-01-01-p219 loaded`；`version=m3-2027-01-01-p219` |
| overlay 关键 | `e5_force_ic=1 e5_tcam_trap=flow e5_tcam_auto=0 e5_tcam_table=5 e5_tcam_action=0 e5_tcam_to_lan=1 e5_tcam_egress=2 e5_tcam_tx_flow=2 e5_tcam_queue=161`；`lport_ports=0x13 netdev_mode=1 diag=0 def_flow=1 m2_flow_sel_mask=0 ffc=1 tx_qos_map=1` |
| tcam_flow env | `byte5=0x1 force_ic=1 drv_tcam_keysize_get_rc=0 keysize=32` |
| postcheck | `xrdp_m3_probe+bcm_*` 已在；IRQ36=820；uptime 3:36；`OOPSLIKE=14` 全为 boot WiFi/dhd WARN，无 M3 Oops/BUG/panic |
| HA off | before on → off OK；ping FAIL/22/23/80 closed；siblings on_p_2_1=off、switch_p_7_1=on；metering **V=237 W=5 mA=25**（W 未归零）；板已下电 |

## 2. rnr_dmem：cfg 指针与 cmd_table 实测

`rnr_dmem` 输出经 `port/owrt-test/p219_variant.py` 抓取并解析，汇总见 `port/owrt-test/logs/p219-dmem-summary.txt`；core4 完整 448B，core5 仅前 368B（串口行截断，但 0x1f40 的 7 个命令字完整），core6 未及捕获；`tcam_flow cfg` 行确认 c4/c5/c6 指针相同。

| 状态 | cfg4 cmd (0x1aa0+64) | cfg5 cmd (0x1aa0+80) | 0x1e80 slot | 0x1f00 slot | 0x1f40 slot(BE u32 words) |
|---|---|---|---|---|---|
| base（无规则） | `0x1e80` | `0x1f00` | `0410009f` | `0510009f` | 空（全 0） |
| Test A add（table5 in=1 fwd） | `0x1e80` | **`0x1f40`** | `0410009f` | `0510009f` | `a84a0000 ac4b0004 a4420008 9a21000c 0018001d a310001e 0510009f` |
| Test A del | `0x1e80` | `0x1f00` | `0410009f` | `0510009f` | 保留旧命令（shadow） |
| Test B add（table4 in=2 fwd） | **`0x1f40`** | `0x1f00` | `0410009f` | `0510009f` | `a84a0000 ac4b0004 a4420008 9a21000c 0018001d a310001e 0410009f` |
| Test B del | `0x1e80` | `0x1f00` | `0410009f` | `0510009f` | 保留旧命令（shadow） |
| C1 add table5 in=2 / C2 add table4 in=1 | cfg5→`0x1f40`(term 05) / cfg4→`0x1f40`(term 04) | 各自 | 正常交换 | 正常交换 | 7 命令字同上，仅终止词 05/04 |

其它固定槽：0x1e00=`0210009f`、0x1e40=`0310009f`、0x1ec0=`0010009f`、0x1f80=`0110009f`（base 与各轮一致；cfg4/5 scratch=`0xc0`、keysize=32）。

### 2.1 cmd 命令字解码（RDD_TCAM_IC_CMD_DTS）

- 定义：`rdd_data_structures_auto.h:7099` 位域 `src_offset:8 | size:4 | cmdid:4 | zero:1 | reserved1:7 | terminator:1 | reserved2:1 | dst_offset:6`。
- `cmdid`：`rdd_data_structures_auto.h:8600`：0=PARSER_1、1=PARSER_2、2=PARSER_4、3=PARSER_6、4=PARSER_8、5=PACKET、6=L3、7=L4、8=INGRESS_PORT、9=GEM_FLOW、10=SOURCE_IP、11=DESTINATION_IP。
- `rdd_tcam_ic.c:287 _rdd_tcam_fw_cmd_table_update`：host 写 shadow 后交换 `active_cmd_table` 并更新 cfg5/4 指针（Test A/B 实测交换与回滚成功）。
- Test A 解码：

| word (BE 字节) | src_offset | size | cmdid | dst_offset(key) | term |
|---|---|---|---|---|---|
| `a8 4a 00 00` | 0xa8 | 4 | 10 SOURCE_IP | 0 | 0 |
| `ac 4b 00 04` | 0xac | 4 | 11 DESTINATION_IP | 4 | 0 |
| `a4 42 00 08` | 0xa4 | 4 | 2 PARSER_4 (sport/dport) | 8 | 0 |
| `9a 21 00 0c` | 0x9a | 2 | 1 PARSER_2 (etype) | 12 | 0 |
| `00 18 00 1d` | 0 | 1 | 8 INGRESS_PORT | 29 | 0 |
| `a3 10 00 1e` | 0xa3 | 1 | 1 PARSER_2 (proto) | 30 | 0 |
| `05 10 00 9f` | 5（table id） | 1 | 0（don't care） | 31 | 1 (table5) |

说明：`src_offset` 是固件在内部 packet/header 缓冲中取字段的偏移（0xa8/0xac/0xa4/0x9a/0xa3 为 parser 元数据偏移，INGRESS_PORT src=0）；`dst_offset` 才是写入 TCAM key 的偏移。上表 `dst_offset` 依次为 0,4,8,12,29,30,31，**与 p217/p218 host 规则的 key 布局（`c0a801ab 0a000002 3040d43c 0800 … 00 01 11 05`）一致**；终止命令按 `rdd_tcam_ic.c:301` 语义 `src_offset=table_id`、`size=1`、`cmdid=0`、`terminator=1`、`dst=31`。Test B 仅把终止词改为 `04 10 00 9f`（table4）。

## 3. Test A/B/C 结果

| Test | 规则 | tcam_flow last 关键 | tcam_cnt add/live/del | pktmon 全 NIC | m2_reason 增量 | BBH/设备 | E5 c4b0 |
|---|---|---|---|---|---|---|---|
| A（table5 in=1 fwd，30 帧） | `table=5 match=0 in=1 action=forward` | key=`c0a801ab0a0000023040d43c0800000000000000000000000000000000011105`，mask=`ffffffffffffffffffffffffffff000000000000000000000000000000ffffff`，ctx=`000100a1 01020000 00c0fe00 00000000`，add_rc=0 ctx_match=1 | `0,0,0,0,0,0` / 同 / 同 | lines=161583 blocks=81778 **Tx=210 Rx=0 rewrites=0 test_rewrite=0** | total 851→1180 (+120)，r41 812→1138，r12 39→42，**r2=0 r16=0 r56=0** | m3lan0 rx+53 / m3lan1+33 / m3lan4+15 / br-lan+101（全背景）；BBH[0] 155→191 背景；BBH[1] 160→172 背景 | `scr_hit=0 nz=15` key=背景 IPv6 mDNS (`14e914e9…00021105`，res2=`00000080`) |
| B（table4 in=2 fwd，30 帧，复刻 p218f 原 key） | `table=4 match=0 in=2 action=forward` | key=`c0a801ab0a0000023040d43c0800000000000000000000000000000000021104`，同 mask/ctx | `0,…` / 同 / 同 | lines=144165 **Tx=211 Rx=0 rewrites=18(背景) test_rewrite=0** | total 1201→1369 (+168)，r41 1159→1322，r42=4，r2/r16/r56=0 | m3lan0+96 / m3lan1+44 / m3lan4+10 / br-lan+150；BBH 仅背景 | `scr_hit=0 nz=17` key=背景 mDNS (`f669560b…00001104`，res2=`00000080`) |
| C1 `table=5 match=0 in=2` | add→dmem→del（未发包） | key 尾 `…00021105`，add_rc=0 ctx_match=1；cfg5 `0x1f00→0x1f40` | 全 0 | 未发包 | — | — | — |
| C2 `table=4 match=0 in=1` | add→dmem→del（未发包） | key 尾 `…00011104`，add_rc=0 ctx_match=1；cfg4 `0x1e80→0x1f40` | 全 0 | 未发包 | — | — | — |

- Test A/B 的 `tcam_cnt` 每个字段（add_vals/live_vals/del_vals）均 0；`last_valid` 随 add/del 1→0 变化正常；`e5_dump_pb` 的 active buffer（c4b0）**只看到背景 mDNS/IPv6 帧**（scr_hit=0、res2=0x00000080），未抓到测试流的 scratch_key/scratch_res；关键限制：测试帧未留在可扫描 active buffer。
- C1/C2 无流量对照：add_rc=0、ctx_match=1、live_find_rc=0，证明 rule 添加/删除、cfg 指针交换与回滚本身工作；del 后 0x1f40 保留最后一次 shadow 命令是正常实现。

## 4. 结论（回答 lead 的问题）

1. **`force_ic=1` 时 fw4 读到的 cfg/cmd 表内容与 host 规则 key 布局一致，未发现 cmd 顺序错位**：Test A 中 cfg5 指向含 7 条命令的 0x1f40，解码为 `SOURCE_IP@0 → DEST_IP@4 → PARSER_4(sport/dport)@8 → PARSER_2(etype)@12 → INGRESS_PORT@29 → PARSER_2(proto)@30 → term table5@31`；Test B 同样只把终止词换成 table4。p218f 曾用 `e5_dump_pb` 背景 key（`sport/dport@0, src@4, dst@8, etype@12`）怀疑“host key 布局与 cmd 不一致”，**该怀疑被 cfg/cmd 实测否定**；p218f 的 scratch_key 布局更可能是残留/不同流/旧表时刻被捕获（背景帧，scr_hit=0），不能据此判定 cmd 表错位。
2. **但 Test A/B 仍 0 命中**：pktmon `Rx=0`、`test_rewrite=0`；m2_reason 只有背景 r41/r12 增长，**r2=0、r16=0、r56=0**；`tcam_cnt` 全 0；BBH/设备无测试帧增量。说明问题不在 host 规则 key 布局→cmd 表写入这一段（至少当前火焰图所示一致），而在 TCAM 查找/查表键源、force_ic 模块选择或流量未真正进入对应 table/context：
   - 反推 p218f/p217：`r12[26]` 若为 0 表示 fw 用 module4（cfg4 base cmd=0x1e80，仅 table4 终止词 `0410009f`）；**Test A 改的是 cfg5/table5，若 fw 实际走 cfg4/module4 则不会执行任何 0x1f40 命令，0 命中符合预期**；
   - Test B 虽改 cfg4→0x1f40，但规则为 `in=2`（p218f 原 key）；本次发包从 if14 进入板 vport1，若 in_vport 必须为 1 则 table4/in=2 必然查不中；**`table=4, in=1`（C2）尚未发包**，是下一轮最有价值的验证；
   - 若 p219 后续确证 module4 与 module5 选择，应检查 `force_ic` 对 `r12[26]`/module4↔module5 的切换，以及 ingress_port/key 源是否取 `in_vport` 还是物理 `rdpa_if`。
3. `e5_dump_pb` 仅扫描到背景 c4b0，未捕获测试帧 active buffer；因此**不能**用本次 dump 证明或否定测试帧的 scratch_key 写入，需要专用测试流缓冲捕获（或增大/延长抓取、命中即时 dump）。

## 5. 异常与限制

- `rnr_dmem` 串口捕获被行截断：core4 完整 448B，core5 仅 368B，core6 缺失；但 cfg 指针由 `tcam_flow` 行（c4/c5/c6 相同）交叉确认，0x1f40 内容 core4/5 均一致。
- `e5_dump_pb` 无测试帧 active buffer（仅背景 c4b0）；测试流是否写到其他 core/buf 或瞬时释放未知。
- `tcam_cnt` 6 项计数器恒 0；它没有被本次测试触发，故无正向命中校准。
- p219 后 HA off **W=5 mA=25 V=237**，W 未归零（已知现象）；板子已下电，host if14 临时路由/邻居已清（if20 上预存静态 .77 邻居仍在），未写 eMMC、无 M3 Oops。
- 本轮未执行 `table=4 in=1`、`table=5 in=2` 的**带流量**测试（仅 C1/C2 add/del+dmem）。

## 6. 下一步建议

1. 用 p219（f 参数）补测 **`table=4 match=0 in=1 action=forward`** 30 帧（C2 已证明可安装，注意前后读取 tcam_cnt、r56/r2、pktmon Rx/rewrite）；如仍 0 命中，再测 **`table=5 match=0 in=1` + `in=2`** 与 `match=4` 仅 etype wild，配合混合测试流。
2. 源码/调试确认 `force_ic=1` 时模块编号选择（module4 vs module5，`r12[26]` 置位逻辑）与 `ingress_port` 源（vport vs rdpa_if），并在模块5路径上安装唯一可区分 key 的规则（如特定 dport）做正向命中校准（先让 tcam_cnt/scr_hit 任一非零）。
3. 扩展 `e5_dump_pb` 抓取：命中后立即 dump 全部 core4/5/6 的所有 active buffer，或增加按流 key 匹配的 dump，确认测试帧是否进入 TCAM 路径及其 scratch_key 布局。

## 7. 日志与脚本

- 运行/结果：`port/owrt-test/logs/p219-run.txt`、`p219-results.json`、`port/owrt-test/logs/board-p219.log`、`p219-bootcheck.txt`、`p219-postcheck.txt`、`p219-dmesg-warn.txt`
- dmem 快照：`port/owrt-test/logs/p219-dmem-{base,A_us5_in1_fwd-a1/a2/a3,B_ds4_in2_fwd-a1/a2/a3,C1_us5_in2_fwd-after-add/del,C2_ds4_in1_fwd-after-add/del}.txt`；解析汇总 `port/owrt-test/logs/p219-dmem-summary.txt`
- 脚本：`port/owrt-test/p219_variant.py`、`port/owrt-test/p219_round.sh`；host 抓包 `C:\temp\m8-e3\p219-A_us5_in1_fwd.*`、`p219-B_ds4_in2_fwd.*`
- HA/清理：`port/owrt-test/logs/p219-ha*.txt`、`p219-host-cleanup.txt`
