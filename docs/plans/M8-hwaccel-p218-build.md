# M8 hw-m2 E5 p218 构建与诊断说明（2027-01-01）

## 1. 目标与基线

p218 在 **k618p217.elf** 基础上仅改 `port/xrdp/xrdp_m3_probe_main.c`，用于判别 p217
（`force_ic=1` + TCAM IP_FLOW 规则已安装、回读 ctx_match=1 但 780 帧无出口/无 trap）
的失败位置：

- 增强 `e5_dump_pb` 的 detail 模式，查看 fw4 TCAM 查找是否执行、是否命中（PD scratch）。
- 支持 `tcam_flow add action=host|drop|forward` 与 `trap=<reason>`，把命中改为 CPU trap
  验证 TCAM 路径确实命中（r2 / m2_natc 计数）。
- 读取 TCAM 计数器（`drv_cntr_counter_read`）并在 `tcam_cnt` 只读 debugfs 暴露。
- `tcam_flow` 读到 core4 `SYS_CONF` byte5（force_ic）与 `drv_tcam_keysize_get`。
- 默认参数全部与 p217 等价（`e5_force_ic=0`、`e5_tcam_auto=0`、`e5_tcam_action=0`、
  `e5_tcam_trap=flow`）；新增 debugfs 文件均为只读或需显式写命令，回滚安全。

base 选择 `k618p217.elf`（sha256 `debb56c2…62b2`，overlay 已含 p217 参数），DTB 沿用
`910816d4…29c5`。未修改 p216/p217 ELF。

## 2. 参数（新增/变更）

| 参数 | 类型/权限 | 默认 | 取值/说明 |
|---|---|---|---|
| `e5_tcam_trap` | charp/0644 | `flow` | `flow`=2(default), `oam`=0, `omci`=1, `mcast`=3, `bcast`=4, `igmp`=5, `icmpv6`=6, `mac_trap_0`=7，或数字 0..7（3-bit 字段） |
| `e5_tcam_action` | int/0644 | 0 | 0=forward, 1=host(trap), 2=drop（已有；host 用于 TCAM 命中判读） |
| `e5_tcam_match` | int/0644 | 0 | 0=五元组+etype/in；1=IP+proto+etype/in；2=proto+in；3=etype+l3+in；**4=仅 etype（wild=1 回退）**；**5=etype+in** |
| 其余 `e5_tcam_*` | int/charp/0644 | 同 p217 | table=5, to_lan=1, egress=2, tx_flow=2, queue=161, forw_mode=1, qos_method=0, prio=0, ct=0, include_mcast=0, etype=0x800, l3proto=1, src=192.168.1.171, dst=10.0.0.2, sport=12352, dport=54332, proto=17, in_vport=1 |

`wild=1`（或裸 `wild`）映射为 `match=4`（仅 ethertype）。**不能使用 mask=0**：
`rdd_tcam_rule_add()` 对 `!rule_key_mask` 返回 `BDMF_ERR_PARM`（rdd_tcam_ic.c:901 附近）。

## 3. 代码改动（行号按最终 main.c）

- 头文件：`rdp_drv_cntr.h`(98)、`rdp_drv_tcam.h`(99)。
- 版本：`XRD_M3_VERSION` = `m3-2027-01-01-p218`(108)。
- `e5_tcam_trap` 参数(509-511)；`xrdp_m3_p217_cfg.trap_reason`(942)；规则状态扩展
  `tag`、`cntr_id/cntr_alloc/cntr_rd_rc/cntr_vals[6]` 及 del 读回字段(964-987)。
- `xrdp_m3_p217_parse_reason()`/`reason_name()`(992/1007)，默认/校验(1022/1052)；
  `match=4/5` field_mask。
- `xrdp_m3_p217_tcam_flow_add()`(1138)：`ictx.trap_reason=c->trap_reason`；分配 counter 后
  调 `drv_cntr_counter_read(TCAM_IPTV_DEF_CNTR_GROUP_ID, cntr, cvals[MAX_NUM_OF_COUNTERS_PER_READ])`
  读回；失败路径释放 counter；add 日志包含 trap、cntr 及 cntr0..5。
- `xrdp_m3_p217_tcam_flow_del()`(1350)：删除前读 counter、成功删除后 dealloc，并打印。
- `xrdp_m3_p217_tcam_flow_format()`(1382)：打印默认值、`sysconf_core4_base/byte5/force_ic`、
  `drv_tcam_keysize_get` 与 keysize、last rule 的 trap 与 counter 快照。
- 新只读 debugfs `tcam_cnt`(0444)：`xrdp_m3_p218_tcam_cnt_format()`(1456)、read handler(6115)、
  注册(6242)；输出 core4 byte5/force_ic、last rule cntr add/del/live read。
- `xrdp_m3_p217_force_ic_core4_get()`(4068)。
- `e5_dump_pb` detail 增强(4691)：
  - `PD 512B` 全量，分 4 行每行 64B（`%*phN`）：0x000..0x0ff、0x100..0x1ff 等；
  - 单独打印 `scratch_key[192..223]`(32B)、`scratch_res[256..277]`(22B)、`res0..7`、
    `ctx[0..127]`(PD+384..511)、`scr_hit = (PD+0x110 word>>31)&1`、`scr_key_nonzero`；
  - scan 的 `any` 纳入 PD scratch(184..319) 非零；仍先按 `core buf` 选择 detail。
- `tcam_flow` parser(5949)：`trap=`/`trap_reason=`、`wild=1`/裸 `wild`、`action=forward|host|drop`；
  `rdd_tcam_ic_result_entry_compose()` 使用 `trap_reason`。

## 4. 判读方法（board-b1）

1. 启动 p218f（overlay `e5_force_ic=1`）或 p218 后手动 `echo 1 > force_ic`；
   `cat tcam_flow` 查 `env: ... byte5=0x01 force_ic=1 keysize=..`。
2. 规则测试：
   - 正向：`echo "add action=forward table=5 match=0" > tcam_flow`（默认 key 见上），
     发流后 `cat tcam_flow`、`cat tcam_cnt`；若命中，`hit/bytes` 与 counter 增长，
     且 `cat e5_dump_pb`（先 `echo "4 0" > e5_dump_pb` 选择核心/缓冲）中
     `scr_hit(PD+0x110 bit31)` 与 `scr_key_nonzero/key[192..223]` 提供直接证据。
   - host/trap 判据：`echo "add action=host trap=flow table=5" > tcam_flow` 后发 5 帧；
     预期 TCAM 命中 → CPU trap，`r2`/trap 计数增长、`tcam_cnt` 增长；这能区分
     “未命中/路径未走”与“命中后出向失败”。
   - drop：`action=drop` 预期无出口且无 trap。
3. `scratch` 全 0：fw4 未走 TCAM 路径或未写 PD scratch；`scr_key_nonzero>0` 但
   `PD+0x110 bit31=0`：走到了 TCAM 查找但未命中/结果未写；`scr_hit=1` 而无出口：
   命中后转发/提交阶段问题（参见 p216/p217 报告与 §19）。
4. 注意 `m2_natc hit/bytes` 计数存在 8–15s 延迟（此前板测结论）；`tcam_cnt` 的
   `drv_cntr_counter_read` 为同步寄存器读，但具体更新时序仍需板测确认。

## 5. 构建与产物

- 模块：p218 编译 0 error/0 main.c warning，`nm -u` 154；未 strip ko 7245720 B
  sha256 `03b60525…5bea`；strip 后 `xrdp_m3_probe.p218.ko` 1838376 B
  sha256 `f607bd7a…19bf`（md5 `d2d5f4a8…9c0d`）。
- 镜像（`p218_build.py`，base `k618p217.elf`，DTB `k618p217.dtb`）：

| 变体 | overlay 关键差异 | ELF md5 | ELF sha256 |
|---|---|---|---|
| `p218` | 默认 `e5_force_ic=0 e5_tcam_trap=flow e5_tcam_auto=0` | `9e3ca03f5435d329cbe2540946ca0677` | `c42cf54ed0356bdfd7dcdf8053352ea129ae2bfabc4a62a0b5bf668e1275aefd` |
| `p218f` | `e5_force_ic=1`（其余同 p218） | `44e118ebdb6054465b6fa1c9a2bc1236` | `b1b6e10535bc957ce9128cf1dd806a367a9bb66597ec731f769ab2a0e9eb96a6` |

- 两者 ELF 43425800 B，DTB 7661 B sha256 `910816d4…29c5`；raw/padded/slack
  `28945148 / 28945408 / 2625028`；嵌入 ko 回读 sha256 `f607bd7a…19bf`。
- 已拷 `/mnt/c/tftproot/` 与路由器 `/tmp/tftp/` 并核对 sha256。

## 6. 风险与未验证项

- 未做板测：`drv_cntr_counter_read` 返回值/索引语义（`cvals[0]` 是否 packet count 等）
  需板测确认；counter alloc 失败时 `cntr_alloc=0`。
- `e5_dump_pb` detail 读取 512B PD/128B ctx 为 MMIO 逐字节读，只在显式选择
  `echo "core buf" > e5_dump_pb` 时执行；与 fw4 并发读写可能得到撕裂快照（诊断用）。
- `PD+0x110` 命中位来自 §19/fw4 0x2d1c 解码推断，实际偏移/位需板测校准。
- `wild=1` 不能做到 mask=0（SDK 拒绝）；只提供 etype-only 或 etype+in_vport 近似。
- 不改 p217 默认行为；`force_ic` 仍为全局 SYS_CONF 写，测试后可用 `echo 0 > force_ic` 回滚。
