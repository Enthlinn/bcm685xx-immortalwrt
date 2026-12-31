# M8 hwaccel p210（E5 H1/H2 护栏：TX_FLOW fill/dump + three_tuple_enable）板测结果

日期：2026-12-31 19:26–19:35；板卡 BGW320-505（BCM96858），串口/TFTP 冷启，零 eMMC 写入。

## 1. 镜像与冷启

- 产物核验：`k618p210.elf` md5 `ce1305c895b0d4129902b6e6e1f49049`；`k618p210.dtb` md5 `3e9ecab17c3cfdecfec12f151f0342bc`；ko `xrdp_m3_probe.p210.ko` md5 `39d4e18ccdbc4bc61b3185c775c24493`（构建记录 `port/owrt-test/p210-build.txt`，文档 `M8-hwaccel-e5-results.md §12`）。
- 冷启：`IFINDEX=20 SET_PORT=1 TAG=p210 python3 port/owrt-test/p125_boot.py`；CFE `set_port 1`→`ldt k618p210.dtb`（7661 B）→`r k618p210.elf`；`booted True panic False`，`board-p210.log` 30,142 B。
- 校验：`uname -r`=6.18.69；cmdline `root= rootwait console=ttyS0,115200 earlycon loglevel=4 panic=10 clk_ignore_unused pd_ignore_unused`（零 eMMC）；4 个模块在载；`ip link set m3sfp0 up` 后 carrier=1；m3lan0/m3lan1 up；br-lan `192.168.1.77/24`；host if14/if20/if27 均 Up（1G/1G/10G），三方向 ping .77 均通。
- 版本/marker：dmesg 中 `m3-2026-12-31-p210 loaded` 与 `m3-2026-12-31` **均为 0**（环被启动日志覆盖，dmesg head 从 17.895 s `UBUS` 起）；由以下确认：`m2_fc cfg` 含 `e5_3tup=1 three_tuple_enable=1`，dmesg `[17.956966] xrdp_m3: 3tup: rdd_3_tupples_ip_flows_enable(1) called e5_3tup=1; readback three_tuple_enable=1`，`txflow_dump` 存在。
- `txflow_dump` fill 前基线：`valid_count=4`；idx0 raw=0xa0(valid=1,qptr=32)；idx1 raw=0x40(valid=0,qptr=64)；idx0x100 raw=0x40(valid=0,qptr=64)；idx0x101 raw=0x80(valid=1,qptr=0)；idx0x102 raw=0x81(valid=1,qptr=1)；idx0x105 raw=0x82(valid=1,qptr=2)。

## 2. p210-A（不 fill，验证 H2/3tup 单独是否足够）

- 板：`echo 'addfwd ds 192.168.1.101 10.0.0.2 12351 54331 17 0 2' > /sys/kernel/debug/xrdp_m3/m2_natc` → `dir=ds tbl=0 added=1 idx=6145 mode=e5_fwd vport=0 tx_vport=2 add_rc=0`；decoded `fwd_action=0 actions_vector_rdd=0x0 to_lan=1 tx_flow=2 phy_egress_port=0 l2_offset=18 l2_hdr_size_api=14 l2_header=00e01a5c24a6207852c97d3c080000000000`。基线 `m2_reason total=1064 flow(r2)=0 unknown_sa(r16)=0 ip_flow_miss(r41)=1033 r12=31`。
- 主机：if27 加 `10.0.0.2/32 via 192.168.1.77` + Permanent 邻居 `192.168.1.77=20-78-52-C9-7D-3C`；绑定 `192.168.1.101:12351` 发 30×16B UDP 至 `10.0.0.2:54331`（19:29:43）；pktmon 5 s 全接口捕获。
- 抓包：`p210-a.txt` 84,054 行；测试流 **180 行全为原始帧** `00-16-31-F0-79-8D > 20-78-52-C9-7D-3C ... 192.168.1.101.12351 > 10.0.0.2.54331`；**重写帧 0**。（另 10 行 `00-E0-1A-5C-24-A6` 为 if20 背景 IPv6 NS/NA，非本次重写。）
- 计数：host if27 txU 115→145（+30），if20 rxU 562300→562302（+2 背景），if27 rxU 恒 0；板 if20 对应 m3lan1 无 +30 帧。
- 轮询：`19:30:30 read1 hit=0 bytes=0`；`19:31:41 read2 hit=30 bytes=1920 control_raw=0x1e000000`（约 118 s 后命中）。
- 命中后 `m2_reason total=1306 flow(r2)=0 unknown_sa(r16)=0 ip_flow_miss(r41)=1267 r12=31 r42=8`；**`m2_reason[56]` 未出现（0）**。
- 结论（H2）：`three_tuple_enable=1` + 3tup 初始化可使 DS NATC 命中（hit=30）且不触发 udef_0 trap，但**重写/出口帧仍为 0** → H2 单独不足。

## 3. p210-B（fill TX_FLOW 1..319 qptr=1，验证 H1）

- `echo 'fill 1 319 1' > /sys/kernel/debug/xrdp_m3/txflow_fill`：dmesg `txflow_fill: start=1 end=319 qptr=1 filled=316 skipped_reserved=3 errors=0 idx0(v=1 q=32) idx101(v=1 q=0) idx102(v=1 q=1) idx105(v=1 q=2)`。
- `txflow_dump`（fill 后）：`valid_count=320`；idx0 raw=0xa0、idx1 raw=0x81、idx2 raw=0x81、idx3 raw=0x81、**idx0x100 raw=0x81(valid=1,qptr=1)**、idx0x101 raw=0x80、idx0x102 raw=0x81、idx0x105 raw=0x82；保留项 0/0x101/0x102/0x105 原值未变。
- 新 key：`addfwd ds 192.168.1.101 10.0.0.2 12352 54332 17 0 2` → `idx=22745 added=1 add_rc=0`；decoded 同 A（`to_lan=1 tx_flow=2 ... l2_header=00e01a5c24a6207852c97d3c080000000000`）；fill 后基线 `m2_reason total=1324 r41=1285 r12=31 r42=8`。
- 主机：绑定 `192.168.1.101:12352` 发 30×16B UDP 至 `10.0.0.2:54332`（19:32:20）；pktmon 5 s 全接口捕获。
- 抓包：`p210-b.txt` 99,720 行；测试流 **180 行全为原始帧** `00-16-31-F0-79-8D > 20-78-52-C9-7D-3C ... 192.168.1.101.12352 > 10.0.0.2.54332`；**重写帧 0**（全文件 `00-E0-1A` 计数=0）。
- 计数：host if27 txU 145→175（+30），if20 rxU 562348→562348（0 增量；postB 562354 为之后背景），if27 rxU 恒 0。
- 轮询：`19:33:30 read1 hit=0`；`19:34:17 read2 hit=30 bytes=1920 control_raw=0x1e000000`（约 117 s 后命中）。
- 命中后：`m2_reason total=1448 flow(r2)=0 unknown_sa(r16)=0 ip_flow_miss(r41)=1409 r12=31 r42=8`；**r56=0**；`txflow_dump` 仍 `valid_count=320`；dmesg 0 Oops。
- 结论（H1）：fill 已把 TX_FLOW 全部 1..319 置 valid/qptr=1（含 0x100），DS 仍能 hit=30 但不 trap、**仍无任何 L2 重写出口帧** → H1（`ctx[342]` 指向默认无效 TX_FLOW idx 被静默丢包）**被证伪/不足以解释**；故障点在 TX_FLOW 有效性之后（NATC result 写回/egress 队列/physics port/actions 组合等）。

## 4. 异常与观察

1. **计数延迟**：A/B 均在发送后约 117–118 s 才读到 hit=30；约 50 s 时仍 hit=0（再次说明必须等待/轮询到 ≥360 s，60 s 读 0 无效）。
2. **加载 marker 不在 dmesg**：p210 的 `m3-2026-12-31-p210 loaded` 未保留（启动日志覆盖）；以 `3tup` 日志、`m2_fc cfg` 的 `e5_3tup=1 three_tuple_enable=1` 与 `txflow_dump` 确认版本。
3. **`del` 限制依旧**：`echo del` 仅删当前 state idx（22745），先前 key idx 6145 无法单独删除，随 HA off 断电清 RAM。
4. **`m2_reason` 位置**：p210 无独立 debugfs `m2_reason`，在 `cat /sys/debug/xrdp_m3/m2_fc | grep m2_reason`（遵循 `m2_fc` 输出）。
5. 抓包中 `00-E0-1A-5C-24-A6` 的 IPv6 NS/NA 为 host if20 背景，非重写帧。

## 5. 清理与收尾

- 板：`echo del` 删当前 idx=22745；`txflow_fill` 仅运行期生效（重启自动恢复）；HA off → `entity/siblings off`、board ping FAIL、**metering V=233 W=0 mA=0**；postcheck：`6.18.69`、cmdline `root=`、uptime 7:21、4 模块、IRQ36=920、0 Oops、`m3-2026-12-31-p210` count 0。
- 主机：`pktmon stop`/filter remove；删 if27 的 `10.0.0.2/32` 路由与 `192.168.1.77` 永久邻居；四网卡恢复基线（if12=.104、if14=.171、if20=.2.106+.1.100、if27=.101），全部 Up。
- 串口/日志：`port/owrt-test/logs/board-p210.log` 30,142 B；`/tmp/serial_p210.log` 3,778,789 B；pktmon `C:\temp\m8-e3\p210-a.txt`、`p210-a.etl`、`p210-b.txt`、`p210-b.etl`。
- 本轮证据：`p210-boot.txt`、`p210-setup.txt`、`p210-params.txt`、`p210-a-add.txt`、`p210-a-send.txt`、`p210-a-read1/2.txt`、`p210-a-result.txt`、`p210-a-stats.txt`、`p210-b-add.txt`、`p210-b-send.txt`、`p210-b-read1/2.txt`、`p210-b-result.txt`、`p210-b-stats.txt`、`p210-capture-summary.txt`、`p210-cleanup.txt`、`p210-postcheck.txt`、`p210-ha-off.txt`、`p210-host-baseline.txt`、`p210-host-cleanup.txt`、`p210_a.ps1`。

## 6. 结论与下一步

- p210-A：H2（仅 3tup）**不成立**——hit=30、r56=0、无重写帧。
- p210-B：H1（TX_FLOW 默认无效项丢包）**不成立/不足以解释**——fill 后 valid_count=320 且保留 0/0x101/0x102/0x105 原值，新的 DS key 仍 hit=30、r56=0、无重写帧。
- 建议下一步：在 p210 上做单变量对照（新 key）：a) `actions_vector=rdpa_fc_action_forward` / `fwd_action` 同时测 DS 命中与出口帧；b) 在 fill 后抓 `tx_flow_idx=0x102` 在 flow-cache/ctx[342] 的回读与 `processing_header_update`；c) 检查 NATC result 写回后 `tx_flow`/`phy_egress_port` 是否被硬件采用（看 `m3lan1` TX/BBH 计数与 FPM 丢包）。p210 已证明不是“TX_FLOW 无效位”单独造成。

## 11. p211（纯诊断：BBH_TX 计数器快照）

p210 结果说明 NATC 命中后的丢点不在 TX_FLOW valid 位，且现有 `m2_fc` 只有 QM 侧计数、无法区分“包是否从 BBH_TX/出口 DMA 发出”。p211 只增加只读观测，不改任何参数、路径或默认行为（overlay 与 p210 逐字节相同）。

### 11.1 代码改动（`port/xrdp/xrdp_m3_probe_main.c`）

- `XRD_M3_VERSION` → `m3-2026-12-31-p211`。
- 新增 `xrdp_m3_bbh_cnt_format()`：对 AG block id `0..4` 调 `ag_drv_bbh_tx_debug_counters_get((uint8_t)i,&c)`，每行格式：
  `xrdp_m3: bbh_cnt[%u] rc=%d srampd=%u srampkt=%u ddrpd=%u ddrpkt=%u pddrop=%u stscnt=%u stsdrop=%u msgcnt=%u msgdrop=%u getnextnull=%u lenerr=%u aggrlenerr=%u flshpkts=%u`
  （字段与 `xrdp_m3_diag_bbh_tx()` 一致；注意诊断 block label 与物理 lport 对调：block4=lport0、block0=lport4）。
- 新增 `xrdp_m3_dbg_bbh_cnt_read()` + `xrdp_m3_dbg_bbh_cnt_fops`，在 debugfs 创建 `bbh_cnt`（0444，只读，`simple_read_from_buffer`，遵循 `xrdp_m3_dbg_removing`）。
- **`lport_cnt` 未实现（已核对 SDK）**：本 ko 未链接任何 `ag_drv_lport_*` 符号（`nm` 计数 0）；XLMAC AG (`bcm6858_lport_xlmac_ag.h`) 只有 fifo/intr/lss/ecc 状态，无 TX 包计数器；`bcm6858_lport_mib_ag.c` 虽有 `ag_drv_lport_mib_gtxpkt_get()` 但未编入模块，新增会改变目标文件集合，本版按“纯诊断、最小改动”跳过。

### 11.2 构建与产物

- main.c sha256 `25e909798e13c151bd36cb0e373a9d21fea4ce9185a21d3ad138e63c26637adf`；build rc=0，main.c 0 warning（日志 3 条均为既有 vendor/modpost）；nm -u=154。
- `xrdp_m3_probe.p211.ko`：1,786,032 B，md5 `8cc55ade231e6394cd1453414284cd90`，sha256 `8fa6098e9bc280aad08d34d279082f9788eae8ca672469178da6b4879d3c9bc9`。
- `k618p211.elf`（base k618p210.elf 未改）：43,425,800 B，md5 `dc31111d6d67870908a8e7ec3329e9c3`，sha256 `fa89d51bcec47308747ddb7028f51a2b1edeee200495089e0b0f616037ca3067`；entries=801，raw=28,892,828，padded=28,893,184，slack=2,677,252；嵌入式 ko 回读 sha256 与 p211 ko 一致。
- `k618p211.dtb`：7,661 B，md5 `3e9ecab17c3cfdecfec12f151f0342bc`，sha256 `910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5`（同 p210）。
- 记录：`port/owrt-test/p211-build.txt`、`p211_build.py`、`p211_overlay`、`logs/p211-m3-build.log`。
- 已拷贝 `/mnt/c/tftproot/k618p211.{elf,dtb}` 与路由器 `root@192.168.6.2:/tmp/tftp/`，两处 sha256 均与上表一致。

### 11.3 板测判据建议（用于定位 NATC 命中后丢点）

1. 启动后确认版本/参数：`cat /sys/kernel/debug/xrdp_m3/bbh_cnt` 应出现 `bbh_cnt[0..4]` 5 行且 `rc=0`。
2. 记录基线 `bbh_cnt` 与 `m3lan0/m3lan1` tx 计数。
3. 按 p210 同参数发 DS/US key 流量，等待 ≥360 s 至 `m2_natc hit/bytes` 增长。
4. 再读 `bbh_cnt`：若 lport4 (block0) 的 `ddrpd/ddrpkt/srampd/srampkt` 有增量而 if20 无帧 → 包已从 BBH_TX 发出但被外部/交换/队列路径丢弃；若 `bbh_cnt` 全无增量且 `m2_reason r56=0` → 丢点在 NATC result 写回/header_update 之后、BBH_TX 之前（继续反汇编 fw4 §11）；同时对照 `m2_fc` 的 QM/flush 计数与 `tx_fpm`。

## 12. MAC 过滤判别实验（p210-maxtest，2026-12-31 19:46–19:58）

目的：区分“fw4/NATC 命中后根本未吐包”与“吐了但未重写 L2，原始帧 dst=20-78-52-C9-7D-3C 被 if20（原 MAC 00-E0-1A-5C-24-A6）过滤”。方法：冷启 p209（复用 p209 T-DS 流程）→ 临时把 host if20 MAC 改为板 MAC `20-78-52-C9-7D-3C` 以接住原始帧；if27 发 30×16B UDP，pktmon 全接口捕获。

- 环境/操作：`k618p209` 冷启，`uname -r=6.18.69`、cmdline `root=`、m3sfp0 `UP,LOWER_UP` carrier=1、br-lan `192.168.1.77/24`、if27 Up 10Gbps。Windows `Set-NetAdapter -InterfaceIndex 20 -MacAddress 20-78-52-C9-7D-3C` 成功（注意：**Set-NetAdapter 不接受 -InterfaceIndex，需 `Get-NetAdapter -InterfaceIndex 20 | Set-NetAdapter`；本机 if20 名称为“以太网”，`以太网 2` 是 if14，不可按 lead 示例名操作**），if20 仍 `Status Up / 1 Gbps`、.1.100/.2.106 Preferred。if27 加 `10.0.0.2/32 via 192.168.1.77` + 永久邻居 .77。
- 板表项：`addfwd ds 192.168.1.101 10.0.0.2 12352 54332 17 0 2` → idx=22745，`mode=e5_fwd vport=0 tx_vport=2 add_rc=0`；解码 `l2_header=00e01a5c24a6207852c97d3c080000000000`（dst=00-E0-1A-5C-24-A6、src=20-78-52-C9-7D-3C）。
- 发送/抓包：if27 绑定 192.168.1.101:12352 发 30×16B → 10.0.0.2:54332（19:51:46.69）；pktmon 全接口 `C:\temp\m8-e3\p210-maxtest.etl/.txt`（37.4 MB、UTF-16、104,323 行/53,138 块）。
- 结果：**测试帧只在 Tx 出现**——30 唯一帧×6 NDIS 层（组件 1295/1297/1298/1299，共 180 行 `00-16-31-F0-79-8D > 20-78-52-C9-7D-3C ... 192.168.1.101.12352 > 10.0.0.2.54332`）；**Rx 测试帧 = 0**（if20/if27/if14/if12 均无 UDP 54332）；全抓包 IP `192.168.1.77` 出现 0 次，MAC `00-E0-1A-5C-24-A6` 0 块。if20 rxU 289→333（+44 均背景：其他接口发往 20-78 的 IPv6/SSDP 泛洪）；if27 txU 175→205（+30）。
- 计数：发送后 ~152s `hit=0`；~233s（19:55:39）`hit=30 bytes=1920 control_raw=0x1e000000`；`m2_reason total=1984 flow(r2)=0 unknown_sa(r16)=0 ip_flow_miss(r41)=1494`，r12=486、r42=4，**r56 未出现（0）**（再次验证 NATC 计数延迟 137–281 s，读 0 是假阴性）。
- 判读：if20 MAC=20-78 时能接住**未重写原始帧**（dst=20-78），0 帧；此前 p210-A/B 在 if20 MAC=00-E0-1A 时能接住**按 NATC l2_header 重写后的帧**（dst=00-E0-1A），同样 0 帧。两种可能 dst 均已覆盖 → **测试帧没有从 m3lan1 发出到主机**，不是 Windows MAC 过滤；结合 hit=30/r56=0，结论为 **fw4/NATC 命中后出口未吐包**（或包在 m3lan1 前/出口 FIFO 中丢弃）。注：lead 推测“重写后 dst 也是 20-78”与解码结果（dst=00-E0-1A）不符，但本实验+前轮共同排除了两种 dst。
- 旁证：host if20 采用板 MAC 后，板 dmesg 出现 `br-lan: received packet on m3lan1 with own address as source address (addr:20:78:52:c9:7d:3c, vlan:0)` 与 `arl_learn: skip same_vport mac=20:78... vport=2 idx=268 skips=...`（预期副作用，无 Oops/BUG）。
- 清理/收尾：host if20 MAC 已恢复 `00-E0-1A-5C-24-A6`（Up 1Gbps、.1.100/.2.106 Preferred）；if27 删除临时路由 10.0.0.2/32 与 .77 邻居；四网卡 .104/.171/.100+.2.106/.101 基线不变。板 `echo del` → `added=0 idx=22745`、`read: not added`；postcheck：`6.18.69`、cmdline `root=`、4 模块、IRQ36=1623、**0 Oops**、uptime 10min；HA off → `V=238 W=0 mA=0`，siblings off，board closed/ping FAIL。
- 日志：`port/owrt-test/logs/p210-maxtest-*`（`boot.txt`、`bootcheck.txt`、`host-before.txt`、`mac-set.txt`、`mac-restore.txt`、`add.txt`、`send.txt`、`read-result.txt`、`read2.txt`、`capture-summary.txt`、`cleanup.txt`、`host-cleanup.txt`、`postcheck.txt`、`ha-off.txt`、`p210-maxtest.ps1`）；pktmon `C:\temp\m8-e3\p210-maxtest.txt/.etl/.ps1`；串口 `/mnt/c/temp/serial.log`（副本 `/tmp/serial_p210_maxtest.log`）。

## 13. p211 bbh_cnt 判别实验（2026-12-31 20:07–20:14）

目的：区分“丢在 fw4 header_update 与 BBH_TX 之间”还是“已从 BBH_TX 发出但外部/主机侧丢”。p211 仅新增只读 debugfs `bbh_cnt`，overlay/参数同 p210。

- 镜像/冷启：`/mnt/c/tftproot/k618p211.elf` md5 `dc31111d6d67870908a8e7ec3329e9c3`、dtb md5 `3e9ecab17c3cfdecfec12f151f0342bc`；冷启 booted True；`uname -r=6.18.69`、cmdline `root=`；`m3sfp0` carrier=1、br-lan `192.168.1.77/24`、if27 Up 10Gbps；`lport_ports=19`(0x13)、`nd_lport_mask=19`。dmesg 无 `p211 loaded` 字样（环被启动日志覆盖，仅见 `Verify that the firmware has been loaded with good CRC`）；`/sys/kernel/debug/xrdp_m3/bbh_cnt` 存在（p211 独有），`m2_fc cfg`：`ffc_param=1 def_flow_mode=1 def_flow_sel=0 e5_enable=1 e5_3tup=1`、`m2_natc read: not added`。
- 关键发现（计数器语义）：**`bbh_cnt` 每次读取后清零（read-clear）**——基线读后 2 分钟再读 [0]/[1]/[4] 为 212/230/322，低于首次 248/233/274；随后 POST2 读 74/74/108，仅 12.75 s 后再读为 11/11/17（新增背景流量）。因此不能直接比较两次原始读数，本实验用紧邻窗口测量增量。
- 映射：`bbh_cnt[i]` = `ag_drv_bbh_tx_debug_counters_get(i)`，block 编号与物理 lport 交叉（p194/p188d2 实测：`bbh_tx[4]=lport0`、`bbh_tx[1]=lport1`、`bbh_tx[0]=lport4`）。本流 `tx_vport=2` → `m3lan1/lport1` → 关注 **`bbh_cnt[1]`**（不是 block0/lport4）；全部 5 行均记录如下（全部 `rc=0`，`srampd/srampkt/pddrop/stscnt/stsdrop/msgcnt/msgdrop/getnextnull/lenerr/aggrlenerr/flshpkts` 全为 0，`ddrpd=ddrpkt`）：

| 读取时机 | uptime / 窗口 | bbh_cnt[0] | [1] | [2] | [3] | [4] |
|---|---|---|---|---|---|---|
| 基线（首读，累计自 boot） | ~100 s | 248 | 233 | 0 | 0 | 274 |
| hit=30 后（首读清零后累计 ~122 s） | 20:10:01 | 212 | 230 | 0 | 0 | 322 |
| 纯背景窗口（pre2→bg2） | 227.38→243.51（16.13 s） | 29 | 38 | 0 | 0 | 48 |
| **第二批 30 帧窗口**（bg2→post2-imm，发送 20:10:53） | 243.51→265.53（22.02 s） | **22** | **22** | 0 | 0 | **33** |
| hit=60 后（post2-imm→post2） | 265.53→331.25（65.72 s） | 74 | 74 | 0 | 0 | 108 |
| 清零验证（post2→clearcheck） | 331.25→344.00（12.75 s） | 11 | 11 | 0 | 0 | 17 |

- 板表项：`addfwd ds 192.168.1.101 10.0.0.2 12352 54332 17 0 2` → idx=22745 `mode=e5_fwd vport=0 tx_vport=2 add_rc=0`；decoded `to_lan=1 tx_flow=2 fwd_action=0 actions_vector_rdd=0x0 l2_header=00e01a5c24a6207852c97d3c...`。
- 主机两批发送（同 p210-maxtest 脚本，if27 绑定 192.168.1.101:12352 → 10.0.0.2:54332，30×16B UDP，pktmon 全 NIC）：
  - 第 1 批 20:08:32.899：pktmon `C:\temp\m8-e3\p211-batch1.{etl,txt}`，测试帧仅 Tx 30 唯一×6 层（180 行），**Rx=0**；if20 rxU 42452→42452（0）、if27 txU 205→235（+30）、if14 +7/+7 背景。
  - 第 2 批 20:10:53.189：pktmon `p211-batch2.{etl,txt}`（另存 `p211-maxtest.*`），仍 Tx 180 行、**Rx=0**；if20 rxU 42497→42497（0）、if27 txU 235→265（+30）、if14 +5/+5 背景、if12 0。全抓包无 `192.168.1.77` 帧、无任何 UDP 54332 的 Rx。
- NATC 计数（延迟本 boot 较短）：第 1 批发送后 **73 s**（20:09:45）读到 `hit=30 bytes=1920 control_raw=0x1e000000`；第 2 批发送后 **62 s**（20:11:55）读到 `hit=60 bytes=3840 control_raw=0x3c000000`；`m2_reason`（hit=60 时）`total=1512 flow(r2)=0 unknown_sa(r16)=0 ip_flow_miss(r41)=1465`、r12=39、r42=8，**r56 未出现（0）**。
- 判读：第二批 30 帧窗口内 `bbh_cnt[1]=22`，低于前一个 16 s 纯背景窗口的 38；若 30 帧经 lport1/BBH_TX 发出，[1] 应为背景（~30–50）+30≈60–80。全 5 个 inst 均无 +30 级增量（[0]=22、[4]=33 同处背景波动；[2]/[3]=0），且 `pddrop/stsdrop/msgdrop/lenerr/getnextnull/aggrlenerr/flshpkts` 全 0（无 BBH_TX 拒绝迹象）；结合 hit=60、pktmon Rx=0、r56=0 → **30 帧未进入 BBH_TX，丢点在 fw4 header_update 之后、BBH_TX 之前**（不是“已从 BBH_TX 发出但外部丢”）。
- 旁注：本 boot dmesg 有 14 条 `Oops|BUG:|WARNING:|Call Trace|panic` 命中，但均为 **boot 期 WiFi/网络接口既有警告**：`wl0: Incorrect netdev->dev_addr` `dev_addr_check` @36.018/43.14/50.23 s、`dhd wl_cfg80211_event`@36.05、`wl_inform_single_bss`@42.18、`wl_set_wsec_info`@42.41 及 2 条 `MALLOC warning`；时间全在 36–50 s（测试前），无 Oops/panic、50 s 后无新警告，与 p211/bbh_cnt 无关（记录于 `p211-warn-context.txt`）。
- 清理/收尾：`echo del` → `added=0 idx=22745`、`read: not added`；host if27 临时路由/邻居删除，if20 MAC 保持 `00-E0-1A-5C-24-A6`、if12=.104/if14=.171/if20=.100+.2.106/if27=.101 全部 Preferred；postcheck：`6.18.69`、cmdline `root=`、4 模块、IRQ36=944（其余 39/40/52/53/54 无计数行/0）、0 Oops（6 条 boot WARN 见上）、uptime 6:44；HA off → `V=239 W=0 mA=0`，siblings off，board closed/ping FAIL。
- 日志：`port/owrt-test/logs/p211-*`（`boot.txt`、`bootcheck.txt`、`bbh-base.txt`、`add.txt`、`host-before.txt`、`send.txt`、`send2.txt`、`capture-summary.txt`、`capture-summary2.txt`、`natc-wait.txt`、`bbh-post.txt`、`bbh-pre2.txt`、`bbh-bg2.txt`、`bbh-post2-imm.txt`、`bbh-post2.txt`、`bbh-clearcheck.txt`、`natc-decoded2.txt`、`cleanup.txt`、`postcheck.txt`、`ha-off.txt`、`host-cleanup.txt`、`oops-inspect.txt`、`warn-context.txt`、`p211-maxtest.ps1`）；pktmon `C:\temp\m8-e3\p211-batch1/2.{etl,txt}`；串口副本 `/tmp/serial_p211.log`。
