# M8 hwaccel p220 构建记录（M2/E5 TCAM 诊断套件）

2027-01-01。base = `k618p219.elf`（未改动），overlay = `p220_overlay`
（p218f 参数栈 + `e5_tcam_action=1`(host)；`e5_force_ic=1 e5_tcam_table=5
e5_tcam_in_vport=1 e5_tcam_match=0`）。默认参数行为与 p218f/p219 一致，
仅诊断输出/工具增强；未上板。

## 1. 产物

| 文件 | 大小 | md5 | sha256 |
|---|---:|---|---|
| `port/owrt-test/k618p220.elf` | 43425800 B | `9a98b2196cf76545c2417b88ce389894` | `f9785af7437ed978aaacd4605e9d6e8170934db1e1852dd31f23cc5f8942de37` |
| `port/owrt-test/k618p220.dtb` | 7661 B | `3e9ecab17c3cfdecfec12f151f0342bc` | `910816d4de754c6141cf3432364f0b872b4f30d8b1bd9520c38b19ff0b7929c5` |
| `port/xrdp/xrdp_m3_probe.p220.ko`（strip） | 1841816 B | `d974f2cbef17b58069d354c2eb2c1389` | `c4f91dd6e31c8aa6eea76be11cb3c74cd8c0939e7ac48c2599c79db4a12947ac` |
| `port/xrdp/m3-build/xrdp_m3_probe.ko`（未 strip） | 7256080 B | `82f09c6f83ba77a42d46f261c3b96f2e` | `a0e0970a6f4efb9c0e18d03ef60b0eeeb88f4391aee67f1fbfff73d9f4a283f5` |

- overlay：`port/owrt-test/p220_overlay/etc/modules.d/60-xrdp-m3`（1408 B，sha256
  `14f7952fab294b2dbe8225347e5335f87026b63455343c4889af458848c040aa`）。
- 嵌入回读 ko = stripped ko（sha256 `c4f91dd6…47ac`）；raw/padded/slack =
  28948648 / 28948992 / 2621444；entries 801（real 800）不变。
- 已拷 `/mnt/c/tftproot/` 与 `root@192.168.6.2:/tmp/tftp/`，两端 sha256 已核对。

## 2. 构建与自检

- 模块：`logs/p220-m3-build.log`，`BUILD_RC=0`，main.c warning/error=0
  （仅 vendor warning 与既有 modpost `missing MODULE_DESCRIPTION`）；`nm -u` 154。
- repack：`python3 port/owrt-test/p220_build.py`，rc=0（`logs/p220-build.log`）。
- 版本：`m3-2027-01-01-p220`（main.c:109）。

## 3. 源码改动（port/xrdp/xrdp_m3_probe_main.c）

1. **endian 修正**（`xrdp_m3_e5_dump_pb_one` 4749–4849）：`scr_hit =
   readb(PD+0x113) & 0x80`（BE bit31；此前 `readl(PD+0x110)>>31` 把
   0x80000000 误读为 0）；`results[0..7] = be32_to_cpu(readl(PD+0x160+4i))`。
   打印 `res2_be`、`res2_bits15_8`（gate 判据）、`res7_b31`（TCAM hit 判据）。
2. **全 buffer dump**：`echo all > e5_dump_pb`（或 `cat e5_dump_pb` 默认扫描）
   对所有 non-zero buffer（cores 4/5/6 × 8，512 B/PD）打印 BE `res0..7`、
   `scratch_key[192..223]`、`scratch_res[256..277]`、`ctx[384..511]`；`all` 和
   `echo "<core> <buf>"` 额外输出完整 512 B PD hex（8 行 × 64 B）与详情行。
   缓冲 64 KiB→128 KiB。
3. **TCAM 配置回读**（`xrdp_m3_p217_tcam_flow_format` 1393）：`cfg4/5`
   完整 BE 字段 `res@0 ctx@2 cmd@4 scratch@6 ks@8 cls@12`（`classification_result`），
   从 cores 4/5/6 的 `0x1ae0/0x1af0` 读取。
4. **TCAM flow 参数**（6033 起）：`action=fwd|forward|host|trap|drop`，
   `forw_mode=flow|pkt|packet|<num>`，`wild=1→match=4`；其余
   `table/match/in_vport/prio/ct/to_lan/egress/tx_flow/queue/qos_method/mcast` 保留。
5. **del 回读**（`xrdp_m3_p217_tcam_flow_del` 1342）：删除后调用
   `drv_tcam_rule_find` 并打印 `readback_find_rc`/`readback_absent`；
   `cat tcam_flow` 应显示 `no active rule (last.valid=0)`。
6. **全量 reason**（`xrdp_m3_m2_reason_off` 3563）：`m2_reason[0..63]` 全部输出
   （此前仅非零项），`m2_fc` 读缓冲 4 KiB→16 KiB。
7. **RNR dmem 窗口**（`xrdp_m3_rnr_dmem_format` 4201）：`0x1e00..0x23ff`
   （len `0x600`，含 6 槽 cmd 表与 `0x2380` handler 表），读缓冲 16 KiB→32 KiB。

## 4. 建议板测读法

1. 冷启（`p220_overlay` 已含 `e5_force_ic=1`、`e5_tcam_action=1(host)`、table=5、
   in_vport=1、match=0；`e5_tcam_auto=0`）。
2. `echo add > /sys/kernel/debug/xrdp_m3/tcam_flow`（或用 key=value 指定规则），
   记 `cat tcam_flow` 的 `cfg4/5` BE 字段与 last rule。
3. 发测试流后读 `cat /sys/kernel/debug/xrdp_m3/e5_dump_pb`：
   - 看 `scan core=… res0..7_be=…` 中 `res[7]` 的 bit31（TCAM hit 字）；
   - 看 `scratch_res[256..277]`：前 16 B 为 result，`scratch_res[272..275]` 即
     `PD+0x110` 的 hit 字（BE，应含 `0x80000000`）；不再被旧 `readl` 误报为 0；
   - `echo all > e5_dump_pb` 可在被回收前抓到全部 non-zero PD。
4. `cat tcam_cnt` 看 counter 是否随测试流增长；`echo del > tcam_flow` 后
   `cat tcam_flow` 应无 active rule，`dmesg` 中 `del ... readback_absent=1`。
5. `cat m2_fc` 看完整 `m2_reason[0..63]` 前后差值与 `force_ic_ip_flow`；
   `cat rnr_dmem` 可读 `0x1e00..0x2400` 的 cmd/handler 表。

## 5. 风险 / 限制

- `e5_dump_pb` 直接读 runner core DMEM/DDR 窗口，仅诊断快照；`all` 输出较大
  （约 80 KiB），会分多次 `simple_read_from_buffer` 读取，勿高频轮询。
- 若 fw 的 PD 字段本身为 LE 而非 BE，`W0..W3` 仍按原 LE 打印；`res[]/scratch
  hit` 按 rootcause §23 的 BE 事实修正。
- 未上板、未 commit；board-b1 负责矩阵实测。
