# M8 hw-m2 p218 force_ic + TCAM IP_FLOW 判别板测结果（2027-01-01）

板测执行：board-b1；板子 p218f / p218 各冷启一次，均用 `IFINDEX=20 SET_PORT=1 TAG=p218f|p218 python3 port/owrt-test/p125_boot.py`，启动后核对 `uname -r=6.18.69`、cmdline `root= rootwait ...`（无 mmcblk）。宿主 if14（192.168.1.171，00-E0-4C-68-0D-D4）绑源、目的 `10.0.0.2:54332` UDP sport 12352，目的 MAC 由邻居 `192.168.1.77` 解析为板 MAC `20:78:52:c9:7d:3c`；每轮 30×16B，PS1 抓包 18s，后读 ≥18s；每项前后均 `del`→`add`，读 `tcam_flow`/`tcam_cnt`/`m2_fc`/`e5_dump_pb`（先 scan 再按 active core/buf 取 detail）与 pktmon 全 NIC。

## 1. 产物与启动核对

| 项目 | p218f（force_ic=1） | p218（force_ic=0 对照） |
|---|---|---|
| ELF md5 | `44e118ebdb6054465b6fa1c9a2bc1236`（k618p218f.elf） | `9e3ca03f5435d329cbe2540946ca0677`（k618p218.elf） |
| DTB md5 | `3e9ecab17c3cfdecfec12f151f0342bc` | 同左 |
| overlay 关键差异 | `e5_force_ic=1 e5_tcam_trap=flow e5_tcam_auto=0`（其余同 p217） | `e5_force_ic=0 e5_tcam_trap=flow e5_tcam_auto=0` |
| booted | True（`logs/p218f-boot.out`；`board-p218f.log` 30339B） | True（`logs/p218-boot.out`；`board-p218.log`） |
| dmesg marker | **未在抓取日志中保留**：启动时 `tail -70` 截掉 17.325 的 `m3-2027-01-01-p218 loaded`；测试后 18min dmesg 已被 `e5_dump_pb` 等日志覆盖（`dmesg \| grep 'm3-2027\|p218 loaded'` 空）。p218f 身份由 debugfs `p218 tcam_flow env: byte5=0x1 force_ic=1 keysize=32` 及 12 核 `force_ic` 写入日志证明 | `[17.325477] xrdp_m3: m3-2027-01-01-p218 loaded`；`p217 loaded force_ic=0 tcam_auto=0 table=5 action=0 ... in_vport=1 version=m3-2027-01-01-p218`（`logs/p218-boot-marker.txt`） |
| force_ic | 启动时 cores4..15 `byte5 0x0->0x1 rb=0x1`（12/12）；`env byte5=0x1 force_ic=1 keysize=32` | cores4..15 `b4=80 b5=00 bit0=0`；`env byte5=0x0 force_ic=0 keysize=32` |
| m2_fc cfg | `ffc_param=1 def_flow_mode=1 def_flow_sel=0 bridge_iso_map=0x3f e5_enable=1 e5_tcam...`；`SYS_CONF core4 byte5=0x1 force_ic_ip_flow=1` | 同 p218f 但 `byte5=0x0 force_ic_ip_flow=0` |

- 启动告警：两轮 dmesg-warn 均仅 6 行（`dev_addr_check`/`dhd` WARN，`OOPSLIKE=14`，无 M3 Oops/BUG/panic）。
- 当前实网 vport（p218f 运行中 `arl_dump`）：if14 `00:e0:4c:68:0d:d4` → **vport1**；if20 `00:e0:1a:5c:24:a6` → **vport2**；if12 `00:e0:4c:68:00:20` → vport5；if27 `00:16:31:f0:79:8d` → vport0；`m1_bridge_hash` 5 项，`m1_vport[0..5]` 均 `egress_en=0 ingress_en=0`。

## 2. P218-1 p218f（force_ic=1）结果

规则命令与 `tcam_flow` 回读（所有规则 `add_rc=0 drv_rc=0 lkup_rc=0 find_rc=0 ctx_match=1`，`cntr_id=6 cntr_alloc=1 add_rd_rc=0`；ctx 见下）：

| 测试（30 帧/项） | 规则（table4/5） | key 尾/field_mask | 规则 ctx（首 32b） | pktmon Tx/Rx（test UDP） | 重写（test） | m2_reason 增量 r2/r16/r56/r41 | tcam_cnt add/live/del | E5（active core/buf） |
|---|---|---|---|---|---|---|---|---|
| ds4_in0_fwd | `table=4 match=0 in=0 action=forward` | `...00001104` / 0x44c303 | `000100a1 01020000 00c0fe00 00000000` | 211 / 0 | 96 / 0（背景 IPv6） | 0 / 0 / 0 / +130 | 0 / 0 / 0 | c4b0 hit0 nz16；c4b1 hit0 nz15 |
| ds4_in0_host | `table=4 match=0 in=0 action=host trap=flow` | 同上 | `020308a1 01020000 00c0fe00 00000000` | 210 / 0 | 30 / 0（背景） | 0 / 0 / 0 / +76 | 0 / 0 / 0 | c4b1 hit0 nz15 |
| ds4_in1_fwd | `table=4 match=0 in=1 action=forward` | `...00011104` | `000100a1...` | 616 / 0 | 0 / 0 | 0 / 0 / 0 / +133 | 0 / 0 / 0 | c4b1 hit0 nz15 |
| ds4_in1_host | `table=4 match=0 in=1 action=host trap=flow` | 同上 | `020308a1...` | 210 / 0 | 0 / 0 | 0 / 0 / 0 / +63 | 0 / 0 / 0 | c4b1 hit0 nz10 |
| **ds4_in2_host**（按 lead 补测） | `table=4 match=0 in=2 action=host trap=flow` | `...00021104` | `020308a1...` | 211 / 0 | 0 / 0 | 0 / 0 / 0 / +75 | 0 / 0 / 0 | c4b1 hit0 nz17 |
| **ds4_in2_fwd**（按 lead 补测） | `table=4 match=0 in=2 action=forward` | 同上 | `000100a1...` | 210 / 0 | 0 / 0 | 0 / 0 / 0 / +74 | 0 / 0 / 0 | c4b1 hit0 nz17 |
| ds4_in3_host | `table=4 match=0 in=3 action=host trap=flow` | `...00031104` | `020308a1...` | 211 / 0 | 0 / 0 | 0 / 0 / 0 / +74 | 0 / 0 / 0 | c4b1 hit0 nz17 |
| ds4_in3_fwd | `table=4 match=0 in=3 action=forward` | 同上 | `000100a1...` | 210 / 0 | 0 / 0 | 0 / 0 / 0 / +52 | 0 / 0 / 0 | c4b1 hit0 nz19 |
| ds4_in4_host | `table=4 match=0 in=4 action=host trap=flow` | `...00041104` | `020308a1...` | 210 / 0 | 0 / 0 | 0 / 0 / 0 / +50 | 0 / 0 / 0 | c4b1 hit0 nz19 |
| ds4_in4_fwd | `table=4 match=0 in=4 action=forward` | 同上 | `000100a1...` | 210 / 0 | 0 / 0 | 0 / 0 / 0 / +53 | 0 / 0 / 0 | c4b1 hit0 nz19 |
| us5_in1_fwd（补充，table5） | `table=5 match=0 in=1 action=forward` | `...00011105` / 0x44c303 | `000100a1...` | 210 / 0 | 0 / 0 | 0 / 0 / 0 / +53 | 0 / 0 / 0 | c4b1 hit0 nz16 |
| us5_in1_host（补充） | `table=5 match=0 in=1 action=host trap=flow` | 同上 | `020308a1...` | 212 / 0 | 0 / 0 | 0 / 0 / 0 / +18 | 0 / 0 / 0 | c4b1 hit0 nz16 |
| wild4_in0_fwd（补充，etype-only） | `table=4 match=4 in=0 action=forward` | `0800...0004` / 0x4000 | `000100a1...` | 588 / 0 | 0 / 0 | 0 / 0 / 0 / +50 | 0 / 0 / 0 | c4b1 hit0 nz17 |
| wild4_in0_host（补充） | `table=4 match=4 in=0 action=host trap=flow` | 同上 | `020308a1...` | 441 / 0 | 0 / 0 | 0 / 0 / 0 / +61 | 0 / 0 / 0 | c4b1 hit0 nz17 |

- **E5 detail 关键字段（全部 `scr_hit(PD+0x110 bit31)=0`）**：p218f 所有 active buffer 的 `scratch_res[256..277]` 恒为非零常量 `9213a78fdd5eefffde98d941c4cd72e37fe000000000`（us5_in1_host 例外为 `020308a10102000000c0fe0000000000800000000000`）；`res0..7` 多为 `00000000 00000000 00000080 00000000...`（ds4_in0_fwd c4b0/c4b1 为 `00000000 00000000 0c010000 ...`）。`scratch_key[192..223]` 多次出现测试流字段（如 c4b1 `3040d43cc0a801ab0a00000252c97d3c...` = 12352/54332、192.168.1.171、10.0.0.2；`scr_key_nonzero=10..19`）。
- **设备/BBH**：各轮 `bbh_cnt[0..4]` 随背景缓慢增长，无 30 帧对应的固定 +30；`m3lan0 rxP` 增量约 +45..+73/18s（背景+测试），`m3lan1`/`m3lan4` 仅背景波动；`m2_reason` 中 r2/r16/r56 全程 0，r41（ip_flow_miss）仅背景上升（+18..+133）；`r12` 稳步 +1/轮。
- **异常（首轮 m3lan1+30）**：`ds4_in0_fwd` POST_DEV 为 `m3lan0+73 m3lan1+30 m3lan4+10 br-lan+113`；但后续 `ds4_in0_host` m3lan1+8、`ds4_in1_fwd` m3lan1+24/m3lan4+18、`ds4_in1_host` +0、`in=2..4` 各项 m3lan1 仅 +0/+4；**p218 对照（force_ic=0、规则未命中）也出现 m3lan1+40/m3lan4+22**，说明这是桥/背景突发而非 if14 测试帧到达 m3lan1 的证据。按 lead 指示补测的 in=2/3/4 均无命中（见上表）。
- **dmesg 关键行**：`p218 tcam_flow: add tag=dbg table=4(IP_FLOW_DS) ... in_vport=0 ... action=1(forward) trap=2(flow) ... cntr=6 cntr_alloc=1 cntr_rd_rc=0 cntr0..5=0,0,0,0,0,0`；`del tag=dbg ... drv_rc=0 rdd_rc=0 cntr=6 ... cntr0..5=0,0,0,0,0,0 cntr_dealloc_rc=0`。p218f 未在 dmesg 保留 loaded marker（见 §1）。

## 3. P218-2 p218（force_ic=0 对照）结果

- 规则：`table=4 match=0 in=0 action=forward`，`add_rc=0 drv_rc=0 lkup_rc=0 find_rc=0 ctx_match=1`，key 尾 `...00001104`，ctx `000100a1 01020000 00c0fe00 00000000`。
- 30 帧 pktmon：**Tx=210 / Rx=0 / rewrites=6（背景）/ test_rewrite=0**；host if14 rxU+35 txU+64、if20 rxU+7 txU+7；板 `m3lan0 rxP+106 m3lan1+40 m3lan4+22 br-lan+168`（全部视为背景/桥流量，无测试出口）。
- `m2_reason`：base `total=792 r2=0 r12=40 r16=0 r41=752 r42=0 r56=0`；post `total=1082 r2=0 r12=44 r41=1038 r42=0 r56=0`（Δ total+249 r41+248，**r2/r16/r56=0**）。
- `tcam_cnt`：add/live/del 均 `0,0,0,0,0,0`；del dmesg `cntr=6 cntr_alloc=1 cntr_rd_rc=0 cntr0..5=0,...`。
- `e5_dump_pb`（base active 3，post active c4b0/c4b2/c4b1）：`scr_hit=0`；**`scratch_res[256..277]` 全 `00`**；`scratch_key_nonzero` 8–12，key 仅背景（c4b0 `14e914e9c0a80168e00000fb...`，c4b2 `00000000c0a80168e0000016...`，c4b1 `00000000c0a8026a0000207852c97d3c...`），**无测试流 key**。
- 与 p218f 对照：force_ic=1 时 `scratch_res` 非零（固定残值/写入）且 active buffer 出现测试流 key；force_ic=0 时 `scratch_res=0` 且无测试流 key；但两者 `scr_hit=0`、counter 0、r2/r16/r56=0、pktmon Rx=0，均无测试帧出口或 CPU trap。

## 4. 结论与判读

1. **P218-1（force_ic=1 + TCAM）**：`tcam_flow` 规则可安装、可 `del`、`ctx_match=1`、counter 可分配可回读；**但在 table4 in=0/1/2/3/4、table5、etype-only wild（match=4）全部 14 项测试中均未命中**：`scr_hit=0`、TCAM counter add/live/del 全 0、`r2/r16/r56=0`、pktmon Rx/重写 0、无 BBH test 增量。共 420 测试帧（p218f）+30（p218 对照）=450 帧，无出口、无 trap、无 counter。
2. **in_vport 假说**：实网 ARL 显示 if14→vport1；lead 指出的首轮 `m3lan1 rxP+30` 未在 in=2/3/4 复现，且 p218 对照也见 `m3lan1+40` 背景，故不能据此认定 ingress=2；in=2/3/4 实测亦全无命中。etype-only wild 规则（应忽略五元组/ingress）同样不命中，说明问题不止 ingress_port 匹配。
3. **force_ic 路径确有动作但未命中/未产出**：force_ic=1 时 `scratch_res` 从全 0 变为非零常量（背景 buffer 亦然），且 c4b1 出现测试流 `scratch_key` 字段；force_ic=0 时无。这支持“force_ic=1 改了 fw4 路径/PD scratch 写入”，但 `scr_hit(PD+0x110 bit31)` 始终 0、counter 0、无 trap/forward。可能原因：(a) 规则实际未落到 fw4 查找的 table/key 布局（`rkey.ingress_port=(rdpa_if)in_vport` 与硬件 ingress 编码/表项不匹配；table4 vs 实际查找表；或 driver/`ctx_match` 仅软件缓存命中）；(b) `scr_hit` 偏移/bit 来自 §19 推断，需已知命中规则校准；(c) TCAM counter 读取语义或规则 counter 未绑定到该表项（所有测试均为 0，需正向校准）；(d) 查找后 action/result 未被使用。
4. **建议下一步**：
   - 用已知会命中的规则/流量（如对 board MAC ARP 的 tcam_trap 既有路径或直接 `action=drop` + wild）做正向校准，确认 `scr_hit` 位、TCAM counter、`tcam_cnt` live 读与硬件命中是否一致；
   - 对照 fw4 实际 key 布局与 `xrdp_m3_p217_tcam_flow_add` 构造的 key/mask（尤其 `ingress_port`/`rdpa_if` 编码、etype 位置、vport vs port 编号）；
   - 在 force_ic r23=0x1ae0/table4 路径上加硬件命中计数/查找返回码打印，区分“未执行查找”“查找 miss”“命中但 results/action 未生效”；
   - 先不要继续扫参数；解决正向校准后再回测 table4 in0/1/2 forward/host。

## 5. 收尾与交付

- 规则均已 `del`；host `10.0.0.2/32` 路由、`192.168.1.77` 邻居已清；if12/14/20/27 恢复基线；两轮 HA off：p218f 测试后 off `W=0 mA=0 V=237`（`logs/p218-haoff-pre.txt`），p218 测试后 off `W=0 mA=0 V=237`（`logs/p218-haoff.txt`），板 ping FAIL，当前板子 off。
- 零 eMMC：cmdline `root=` 无 mmcblk、无 EXT4 痕迹；无 M3 Oops（OOPSLIKE=14/14 仅为 WiFi/dhd `dev_addr_check` WARN）。
- 日志：
  - p218f 首轮：`port/owrt-test/logs/p218f-*`（`p218f-run.txt`、`p218f-results.json`、每项 `tcam-*`/`e5detail-*`/`e5scan-*`/`capture-summary.txt`/`host.txt`/`dev-*`/`m2fc-*`/`bbh-*`，boot/postcheck/haoff）
  - in=2/3/4 补测：`port/owrt-test/logs/p218-ds4_in{2,3,4}_{host,fwd}-*`、`p218f-run-in.txt`（脚本 variant `i` 当时 prefix 固定为 `p218`，已修正为 `p218f`）；pktmon `C:\temp\m8-e3\p218-ds4_in*`
  - p218 对照：`port/owrt-test/logs/p218-*`（`p218-run.txt`、`p218-results.json`、`p218-boot-marker.txt`、`p218-postcheck.txt`、`p218-haoff.txt`）
  - 脚本：`port/owrt-test/p218_variant.py`、`port/owrt-test/p218_round.sh`；宿主机 `C:\temp\m8-e3\p217-send.ps1`（复用）
- 备注：`tcam_cnt` 的 `add_vals`/`live_vals`/`del_vals` 在全部 p218f 测试中均为 `0,0,0,0,0,0`；p218f 启动 marker 未保留（ring wrap/tail 截断），p218 对照完整捕获。
