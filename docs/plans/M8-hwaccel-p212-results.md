# M8 p212 E5 overlay A/B 实验（纯参数）

日期：2026-12-31（骨架；板测结果待补）
基线与 p211 相同（`k618p211.elf`，ko sha256 `8fa6098e…c9bc9`，DTB sha256 `910816d4…29c5`），**无驱动代码改动**，4 个变体只替换 `etc/modules.d/60-xrdp-m3` 的参数行。

## 1. 变体与单变量

| 镜像 | 参数差异（vs p210/p211） | 目的 |
|---|---|---|
| `k618p212d0.elf` | `e5_to_lan=0 e5_tx_flow=0` | 令 result 写回 ctx[342]=0 → 查 `TX_FLOW[0]`（原始 valid=1/qptr=32） |
| `k618p212d1.elf` | `e5_to_lan=0 e5_tx_flow=2` | `0x0200` 清 bits9..30 → 0，与 D0 对照 |
| `k618p212b.elf` | `e5_actions=2` | 动作分派 POLICER 路径（0x173c） |
| `k618p212c.elf` | `e5_actions=8` | 动作分派 SPDSVC 路径（0x2944） |

其余参数与 p210 overlay 完全一致（`e5_enable=1 ffc=1 def_flow_mode=1 def_flow_sel=0 def_flow_extra=0 m2_flow_sel_mask=0 tx_qos_map=1 e5_dir=1 e5_3tup=1 e5_3tup...` 等）；每份 DTB 均同 `910816d4…29c5`。构建记录与 md5/sha 见 `port/owrt-test/p212-build.txt`。

## 2. 未做项

- `ctx[342]/ctx[344]` / `classification_results[0..7]` debugfs 记录：未加（需改驱动且 ctx 在 FPM 包内，非低成本；本版为纯 overlay 套件）。

## 3. 板测流程与判据（每轮）

1. 记录基线：`m2_fc`、`bbh_cnt`、`m2_reason`、if20/if27/板侧 rx/tx 计数、pktmon 全 NIC 过滤。
2. 按既有 E5 key 添加（`addfwd ds ...`）并发送匹配流；轮询 NATC `hit` 直到 `hit=30`（注意计数可能延迟 ≥120 s，等 ≥120 s 再判）。
3. 等待后再读：`bbh_cnt` 5 实例增量、pktmon 全 NIC Rx 中 L2 重写帧（DA=`00:e0:1a:5c:24:a6` / SA=`20:78:52:c9:7d:3c`）数量、if20/if27/板侧计数、`m2_reason[56]`、`m2_fc`/`txflow_dump`。
4. 判读：
   - 某变体出现重写帧且 `bbh_cnt` 有增量 → 该路径可出包；比较 D0/D1/B/C 找最小修复旋钮。
   - 仍 0 帧且 `bbh_cnt` 无增量 → 丢点仍在 fw4 0x2674 闸门之前/该 r30[15:8] 条件未满足；结合 §12 反汇编继续缩小。
   - 注意 `m2_natc` 的 `del`/同 key 重加限制；换 key 测试时使用新 key。

## 4. 产物位置

`/mnt/c/tftproot/k618p212{d0,d1,b,c}.{elf,dtb}` 与 `root@192.168.6.2:/tmp/tftp/`，sha256 已核验与 `port/owrt-test/` 一致。

## 5. 板测结果（2026-12-31 20:38–21:10）

套件按 `d0 → b → c → d1` 顺序各一轮冷启（`IFINDEX=20 SET_PORT=1`，HA off 结束）。首轮 d0 误用 `in_vport=1`/if14（命中 0 帧、hit=0，作废，日志 `p212-d0-run.txt`/`p212d0-d0-*`）；按 lead 更正改用 p210 原 key（`addfwd ds 192.168.1.101 10.0.0.2 12352 54332 17 0 2`，if27 发 30×16B UDP）重测 d0，随后 b/c/d1 同法。

### 5.1 各变体实际 overlay 参数与解码结果

| 变体 | 实际 overlay 参数（60-xrdp-m3） | `m2_natc decoded`（idx=22745 同 key） | pktmon test 帧 | 重写帧 |
|---|---|---|---|---|
| d0 | `e5_tx_flow=0 e5_to_lan=0 e5_actions=0` | `actions_vector_rdd=0x0 to_lan=0 tx_flow=0` | Tx 180 行(30 唯一帧×6 层) / **Rx=0** | **0** |
| b | `e5_tx_flow=-1 e5_to_lan=1 e5_actions=2` | `actions_vector_rdd=0x2 to_lan=1 tx_flow=2` | Tx 180 / **Rx=0** | **0** |
| c | `e5_tx_flow=-1 e5_to_lan=1 e5_actions=8` | `actions_vector_rdd=0x0 to_lan=1 tx_flow=2`（注意：不是 0x8） | Tx 180 / **Rx=0** | **0** |
| d1 | `e5_tx_flow=2 e5_to_lan=0 e5_actions=0` | `actions_vector_rdd=0x0 to_lan=0 tx_flow=2` | Tx 180 / **Rx=0** | **0** |

- 说明：b/c 相对 p210 基线保留 `e5_to_lan=1 e5_tx_flow=-1`，只改 `e5_actions`；d0/d1 把 `to_lan=0` 并分别设 `tx_flow=0/2`，与骨架表一致。
- 每个变体 `addfwd` 均返回 `added=1 idx=22745 rc=0`，`decoded l2_header=00e01a5c24a6207852c97d3c0800...`（dst=00-E0-1A、src=20-78）；但**实际线上无任何重写帧**（全 NIC，任何方向）。
- pktmon 抓包文件（全 NIC）：`C:\temp\m8-e3\p212-{d0,b,c,d1}.{etl,txt}`；测试帧均仅 30 唯一 Tx 帧（IPv4/UDP 12352→54332），**Rx 测试帧=0**，重写 L2 帧=0；if20 rxU 无增长、if27 txU 各 +30；无任何 UDP 54332 出口包。

### 5.2 NATC / reason / bbh_cnt

- `m2_natc`：四轮均 `hit=30 bytes=1920 control_raw=0x1e000000`（脚本每 15 s 轮询，均在发送后 ~18 s 轮询点首次读到 30）；离群检查等待 ≥120 s 后复读仍为 30。
- `m2_reason`（post，120 s 后）：d0 `total=1870 r2=0 r16=0 r41=1821`；b `total=1371 r2=0 r16=0 r41=1325`；c `total=1373 r2=0 r16=0 r41=1325`；d1 `total=1374 r2=0 r16=0 r41=1331`（r12/r42 为 4–8 级背景）；**四轮 `m2_reason[56]` 均未出现（0）**。
- `bbh_cnt`（read-clear；`[4]=lport0、[1]=lport1、[0]=lport4`；每行 `srampd=srampkt=0`，`pddrop/stscnt/stsdrop/msgcnt/msgdrop/getnextnull/lenerr/aggrlenerr/flshpkts` 全 0，`ddrpd=ddrpkt`）：

| 变体 | 基线首读 [0..4] | 发送后紧邻读 [0..4] | hit=30 后读 [0..4]（~18s 后） | 等待 120s 后读 [0..4] |
|---|---|---|---|---|
| d0 | 105 / 105 / 0 / 0 / 162 | 28 / 28 / 0 / 0 / 44 | 19 / 19 / 0 / 0 / 30 | 134 / 134 / 0 / 0 / 193 |
| b | 223 / 200 / 0 / 0 / 236 | 39 / 47 / 0 / 0 / 71 | 49 / 49 / 0 / 0 / 58 | 162 / 199 / 0 / 0 / 265 |
| c | 246 / 225 / 0 / 0 / 268 | 43 / 44 / 0 / 0 / 67 | 27 / 32 / 0 / 0 / 56 | 160 / 186 / 0 / 0 / 262 |
| d1 | 115 / 101 / 0 / 0 / 117 | 54 / 59 / 0 / 0 / 84 | 32 / 32 / 0 / 0 / 63 | 198 / 225 / 0 / 0 / 315 |

  - 所有窗口均无 +30；紧邻发送窗口与后续 120 s 窗口的计数增量均为背景流量（约 1–2.5 pkt/s/实例，p211 已测得 1.8–3.0/s 基线），`[2]/[3]=0`，无 `pddrop/stsdrop/msgdrop` 等 BBH 拒绝计数。
- 结论：**d0/b/c/d1 四变体均未打破 hit=30 → 0 出口、0 trap、r56=0、bbh 无 +30** 的闸门；`e5_to_lan`、`e5_tx_flow`（ctx[342]/TX_FLOW[0]）、`e5_actions`（POLICER/SPDSVC 分派）在本次设置下都不改变丢点位置；结合 p211 的 bbh 全 0 与 p213 动作表已正确写入，丢点落在结果写回 ctx 之后、`r30`/0x2380 判定/执行路径（H7 内部）。
- 注意：c 的 `e5_actions=8` 在 `m2_natc decoded` 中呈现 `actions_vector_rdd=0x0`，而 b 的 `e5_actions=2` 呈 `0x2`；若需确认 SPDSVC 路径是否真正生效，需核对 `e5_actions`→`actions_vector_rdd` 的枚举映射（计入后续）。
- 启动/收尾：四轮 `uname 6.18.69`、`root=`、lport_ports=0x13；dmesg 中 b 轮可见 `m3-2026-12-31-p211 loaded` 1 次，d0/c/d1 因启动日志覆盖未见（base 均为 p211）；四轮 postcheck `OOPSLIKE=14/14/14/16` 均为 boot 期 WiFi/网络既有 WARNING（同 p211 §13 说明），无 Oops/panic；HA off 计量：d0/b/c `V=239 W=12 mA=50`（siblings switch_p_7_1 在 d0/b 为 on），d1 `V=239 W=6 mA=0`；board 均 closed、ping FAIL。

## 6. p213 rnr_dmem 只读判别（2026-12-31 21:11–21:14）

- 镜像：`k618p213.elf` md5 `b48c64ace415346f9cea6aad607c5a20`、`k618p213.dtb` md5 `3e9ecab17c3cfdecfec12f151f0342bc`；冷启 booted；`uname 6.18.69`、`root=`；m3sfp0 `ip link set up` 后 carrier=1；br-lan `20:78:52:c9:7d:3c` / 192.168.1.77/24；IRQ36=633；OH 无；config 同 p210 overlay（`def_flow_mode=1 def_flow_sel=0 ffc=1 tx_qos_map=1 e5_enable=1 e5_tx_flow=-1 e5_to_lan=1 e5_actions=0 ...`），`sfp_dp: flow0 -> vport0 ... forw_mode=flow`、`init done ready=1 tx_ready=1 us_q=0`。`dmesg | grep 'xrdp_m3: dmem'` 为空（`rnr_dmem` 文件内容自带 `xrdp_m3: dmem` 前缀，不是 kmsg 行）。
- `cat /sys/kernel/debug/xrdp_m3/rnr_dmem > /tmp/dmem.txt`：板内 `/tmp/dmem.txt` 2138 B、md5 `9e0d90ea7d00a75d50dbc6c856942670`，与拷回的 `port/owrt-test/logs/p213-dmem.txt` 完全一致；cores 4/5/6 三段数据逐字节相同：

| 窗口 | cores 4/5/6 读出（三者相同） |
|---|---|
| `0x1fc0..0x1fe1` (34B) | `0c 00 17 c4 0b 80 12 b0 0c c4 0a 30 0b fc 0d 3c 0e c4 0f fc 0a d8 0d d8 0f 60 10 38 12 ac 16 74 **24 50**` |
| `0x1e00..0x1e21` (34B) | `02 10 00 9f` + 30×`00` |
| `0x1bf8..0x1bfa` (3B) | `00 00 00`（0x1bf9=0） |
| `0x1280..0x129f` (32B) | `25 00 00 10 25 60 00 08 24 f8 00 08 25 54 00 00 24 f0 00 00 25 34 00 10 25 84 00 10 25 24 00 08` |
| `0x2200..0x221f` (32B) | `a0` + 31×`40` |
| `0x1be8..0x1bef` (8B) | `01 68 01 80 00 b8 04 00` |

- 判读：`0x1fc0` 的 entry16（第 32–33 字节）为 `24 50` = **大端 u16** 的 `0x2450`（entry16 期望 `24 50`；若按小端读成 `0x5024` 是 NOP 填充），且 core4/5/6 均非零/一致 → **`rdd_actions_proj_init` 已把 FLOW_BASED_ACTION_PTR_TABLE 正确写入数据核**，H7“DMEM 动作表未写”被证伪；`0x1bf9=0`，故 0x1bf9 指针假设也不成立。后续应查 ctx[342] 写回之后 `r30`/`0x2380`（动作表执行/entry 选择）路径。（2026-12-31 更正：原写“小端 0x2450”有误，0x1fc0 动作表为大端 u16，见 `M8-hwaccel-p213-results.md` §1 与 `M8-hwaccel-p214-results.md` §0。）
- 收尾：p213 postcheck 6.18.69 / 4 模块 / IRQ36=633 / OOPSLIKE=14（boot WiFi 既有）；HA off **V=239 W=0 mA=0**、siblings off、board closed/ping FAIL。
- 日志：`port/owrt-test/logs/p212-{d0,b,c,d1}-*`（boot/bootcheck/baseline/add/send/bbh-send/natc-wait/bbh-hit/post/cleanup/postcheck/ha-off/capture-summary/hostbase）+ `p212-{d0,b,c,d1}-{boot,run}.txt`；pktmon `C:\temp\m8-e3\p212-{d0,b,c,d1}.{etl,txt}`；p213：`p213-boot.txt`、`p213-bootcheck.txt`、`p213-dmem.txt`、`p213-dmesg.txt`、`p213-postcheck.txt`、`p213-ha-off.txt`；串口副本 `/tmp/serial_p212{d0,b,c,d1}.log`、`/tmp/serial_p213.log`。
