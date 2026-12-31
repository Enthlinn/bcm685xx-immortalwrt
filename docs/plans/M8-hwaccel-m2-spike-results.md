# M8 硬件加速 M2 spike（p204e2）板测结果

日期：2026-12-31
板测代理：board-b1（唯一板锁）
镜像：`k618p204e2.elf`（md5 `180742d650bca0838e80a964ffd0d00f`，sha256 核对记录见 `logs/`）、DTB `k618p204e2.dtb`（md5 `3e9ecab17c3cfdecfec12f151f0342bc`，与 p204 同）。
配置：p203 基线 + `bridge_iso_map=0x3f ffc=1 def_flow_mode=1 def_flow_sel=295`（overlay `p204e2_overlay`，设计见 [M8-hwaccel-m2-spike.md](M8-hwaccel-m2-spike.md)）。

## 1. 冷启与观测环境

- CFE+TFTP 内存启动：`TAG=p204e2 IFINDEX=20 SET_PORT=1 python3 port/owrt-test/p125_boot.py`，`booted True`（`logs/p204e2-boot.out`、`logs/board-p204e2.log`）。
- 串口：`uname -r=6.18.69`，uptime 0:00:52；`/sys/kernel/debug/xrdp_m3/` 可读（debugfs auto）。
- `m2_fc` 首段：`xrdp_m3: m2_fc cfg: ffc_param=1 def_flow_mode=1 def_flow_sel=295 bridge_iso_map=0x3f`。
- 启动日志中 12 条 `ffc core4..15 ...` 与 `def_flow flow=` 行可见；`m3-2026-12-31-p204 loaded` / `m2 loaded` 短行在冷启后首次 dmesg 查询时已被早期日志挤出 ring（该 ELF 版本串为 p204，与 p204 共用 ko，功能由 `m2_fc`/`ffc` 行确认）。

## 2. E1：ffc=1 读回

`dmesg` 与 `m2_fc` 观测（`logs/p204e2-m2fc.txt`）：

| 项目 | 结果 |
|---|---|
| 调用 | `xrdp_m3: ffc: rdd_full_flow_cache_cfg(1) called (void; read back below)` |
| 12 核读回 | core4..15 全部 `SYS_CONF@0x82301b68..0x82561b68 byte4=0x80 rb=0x80 full_flow_cache=1 fallback=0 grc=1` |
| core4 detail | `byte4=0x80 full_flow_cache=1 byte5=0x0 force_ic_ip_flow=0` |
| DDR 地址 | `RX_FLOW_CONTEXT_DDR_ADDR core4@0x82401a90: hi=0x00e08c05 lo=0x00000000`（hi 非 0，**lo=0**；文档期望 hi/lo 非 0，lo 为 0 需记录） |
| dctx[295] | `raw16=02030800000000000000fe0000000000 byte1_bit0=1 struct_fb=1 (tbl=mapped)` |
| dctx[289/291/293/287] | `byte1_bit0=0 struct_fb=0 (tbl=mapped)` |
| 基线 m2_reason | `total=1572 flow(r2)=0 unknown_sa(r16)=0 ip_flow_miss(r41)=1118`；非零 `reason[12]=454` |

**判定：E1 通过**（12/12 核 `full_flow_cache=1`，无 fallback；`ffc_param=1`；`dctx[295]` 的 `struct_fb=1` 仅目标 flow）。附注：`lo=0x00000000` 与设计文档“hi/lo 非 0”不完全一致，建议核对 `RDD_RX_FLOW_CONTEXT_DDR_ADDR` 低 32 位是否本项目应非零；`byte1_bit0=1` 与 `struct_fb=1` 一致（不同于 p204 默认的 `byte1_bit0=0/struct_fb=0`）。

## 3. E2：def_flow_mode=1（flow295 切 flow 模式）

启动 `def_flow` 行（`logs/p204e2-boot-check.txt`）：

- `def_flow flow=295 (port0/XLMAC1_0_RGMII->LAN0): ctx_index/rule=0 action=host(2) trap_reason=2 cntr=0 alloc_rc=0 def_flow_mode=1 def_flow_sel=295 flow_mode_apply=1 forw_mode=1`
- 其余 flow：`flow=289 flow_mode_apply=0 forw_mode=0`；`291` 同；`293` 同；`287` 同。

未知目的 IP 单播测试：主机 if14 临时设静态 192.168.1.171/24，令 192.168.99.99/32 经 if14、Permanent 邻居 192.168.99.99→20:78:52:C9:7D:37（目的为板 LAN0/port0）；`ping -n 5 -S 192.168.1.171 192.168.99.99`（见 `logs/p204e2-e2b-*`、`logs/p204e2-e2-14-99-*report.txt`）。

- 主机 ping：5 发 4 收（1 丢）；抓包显示 **板 br-lan（192.168.1.77，MAC 20-78-52-C9-7D-3C）回 `ICMP net 192.168.99.99 unreachable`**（源发 `echo request` 到 20-78-52-C9-7D-37）。
- 板端 m2_fc（测试前→后，`p204e2-e2b-before.txt` → `after.txt`）：
  - `total=3281→3299`；`flow(r2)=0→0`；`unknown_sa(r16)=0→0`；`ip_flow_miss(r41)=2586→2597`；`reason[42]=9→9`。
    （测试期间后台流量也会增加 r41；增量约 +11，量级与 5 帧 + 背景一致。）
- 结论：`def_flow_mode=1` 已令 flow295 `forw_mode=1/struct_fb=1`，但未知目的单播仍以 **`ip_flow_miss(r41)`** 上 CPU（并触发板侧 ICMP net unreachable），**未观察到 `flow(r2)` trap**（r2 始终 0）。E2 的“配置读回”成立；硬件未因此切到 flow-based trap reason 2，后续需结合 r41/r12/r42 分类与 flow-based 上下文排查。

附加：该测试同时证明 p204e2 下 if14→port0 帧能上 CPU（与 p204 E3b if14→if20 的“无入口 trap”形成对照）。

## 4. E3：NATC 单条写/读/查/删

基线（`logs/p204e2-natc-base.txt`，只读）：

- `state: g_natc_tbls_num=2 added=0 idx=0 ... add_rc=0`
- `tbl[1]: tbl_ctrl_get rc=0 key_len=0 non_cacheable=0 var_ctx_en=0`
- `ctrl_status: get_rc=0 natc_enable=1 natc_reset=0 natc_smem_disable=0 ddr_hash_mode=3 cache_algo=0 eviction_disable=0`
- `read: not added (key_idx_get rc=-1 hash_idx=0 entry_idx=0)`。

### 4.1 add / get

`echo add > /sys/kernel/debug/xrdp_m3/m2_natc`（`logs/p204e2-natc-add.txt`）：

- dmesg：`m2_natc add: vport=2 src=0a000001 dst=0a000002 sport=12345 dport=54321 rc=0 idx=10045 key16=800200113039d4310a0000010a000002 res16=00000000000000000000000000000000`
- state：`g_natc_tbls_num=2 added=1 idx=10045 vport=2 ...`
- read：`idx=10045 key_get_rc=0 valid=1 res_get_rc=0 counters_rc=0 hit=0 bytes=0 control_raw=0x00000000`
- raw：`key16=800200113039d4310a0000010a000002 result64=00000000000000000000000000000000000000000000000000000001000000000000000000000000000000000000000000000000000000000000000000000000`

### 4.2 counters/命中

主机 if20 临时加 `10.0.0.1/24`、邻居 `10.0.0.2→20:78:52:C9:7D:3C`，绑定 `10.0.0.1:12345` 发送 5×8 字节 UDP 到 `10.0.0.2:54321`（`sent=40`）。

- 板端读回（`logs/p204e2-natc-hit2.txt`）：`hit=5 bytes=320 control_raw=0x05000000`，`valid=1`，`counters_rc=0`。`hit=5` 精确对应 5 个探测包；`bytes=320` 与发出 40 B 载荷不一致（可能为硬件字节计数单位/含填充或报文开销，记录待核）。
- `m2_fc` 同期变化：`m2_reason[42]=6`（基线未见 r42；UDP 后出现 6）、`r41 1118→2119`、`r12 454→593`、`flow(r2)=0`、`r16=0`。

### 4.3 del

`echo del > ...`（`logs/p204e2-natc-del.txt`）：

- 首删：dmesg `m2_natc del: idx=10045 rc=0 (0=deleted, BDMF_ERR_PARM means already absent)`；state `added=0`；read `not added (state.key_idx_get rc=0 hash_idx=10045 entry_idx=10045)`。
- 次删：dmesg `m2_natc del: nothing added (last_add_rc=0)`；state 保持 `added=0`。**与设计文档预期不同**：驱动在已 `added=0` 时直接返回“nothing added”，未调用删除 API 触发 `BDMF_ERR_PARM`；功能上安全，但接口语义与文档需对齐。

**判定：E3 通过**（表 1 存在、add/get/counters/del 均 rc=0，命中计数 5 精确对上；未出现 panic/ENODEV）。

## 5. 收尾检查

- p204e2 postcheck（`logs/p204e2-postcheck.txt`）：`uname -r=6.18.69`；uptime 5:18；`xrdp_m3_probe` 1007616 等模块在；IRQ36=2195、IRQ39/52/53/54=0；`Oops|BUG:|kernel panic|Call Trace=0`；m2_fc 末次 `total=3338 flow(r2)=0 r16=0 r41=2630`。
- host 清理：删除 10.0.0.1/24、10.0.0.0/24 路由、10.0.0.2 邻居、192.168.99.99/32 路由与邻居；if14 恢复 DHCP；if12/if20/if27 保留基线 IP/MAC（if20=.2.106+.1.100、if27=.1.101、if12=.1.104）；pktmon filters 已清。
- p204e2 HA off：entity/siblings off，board ping FAIL，metering `V=235 W=0 mA=0`（`logs/p204e2-ha-after.txt`）。

## 6. 结论与下一步

1. E1 通过：12 核 `full_flow_cache=1` 全部读回成功（`byte4=0x80 rb=0x80 fallback=0`）；`RX_FLOW_CONTEXT_DDR_ADDR` hi 非 0、lo=0，需确认 lo 期望。
2. E2 配置生效但 flow trap 未出现：`def_flow flow=295 flow_mode_apply=1 forw_mode=1`、`dctx[295] struct_fb=1`、`byte1_bit0=1`；测试流仍计入 `r41 ip_flow_miss`（并回 ICMP net unreachable），`flow(r2)=0`。下一步需检查 `def_flow`/`forw_mode` 在硬件上下文里的实际编码（`raw16` byte 布局）及 r41/r12/r42 的分类含义。
3. E3 通过：NATC table1 可用（`g_natc_tbls_num=2 natc_enable=1`），add 返回 idx=10045，key16 呈现 IPv4/UDP 五元组（`0a000001/0a000002/12345/54321`）与 vport2；5 个 UDP 探测命中 `hit=5`；del rc=0。需确认 bytes=320 计量口径、`result64` 低字节 `0x01` 的 action 位语义、以及二次 del 的返回语义。
4. 与 E3b 合并发现：p204e2 的 if14→未知网段流能上 CPU（r41），而 p204 同子网 if14→if20 无 trap 无 FWD；进一步支持“已学习 DA 的跨口流量在硬件 bridge FWD 路径被静默丢弃/未使能 egress”的假设，建议在 M2/E3b 下一轮打开/核对 egress forwarding matrix 与 bridge hash 配置后复测。

## 7. 日志索引

`port/owrt-test/logs/`：`board-p204e2.log`、`p204e2-boot.out`、`p204e2-boot-check.txt`、`p204e2-m2fc.txt`、`p204e2-natc-base.txt`、`p204e2-natc-add.txt`、`p204e2-natc-hit2.txt`、`p204e2-natc-del.txt`、`p204e2-e2-before.txt`、`p204e2-e2-after.txt`、`p204e2-e2b-before.txt`、`p204e2-e2b-after.txt`、`p204e2-e2-14-99-*report.txt`、`p204e2-postcheck.txt`、`p204e2-ha-before.txt`、`p204e2-ha-after.txt`。
