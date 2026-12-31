# M8 DP3b 稳态 DA/FWD 板测结果（p179a–p179e）

日期：2026-12-30（Asia/Shanghai）  
执行：board-b1，唯一板锁；对象板 BGW320-505（BCM96858），TFTP 内存启动 `k618p179.elf`，零 eMMC 写入。  
产物：`port/owrt-test/k618p179.elf` sha256 `0c172864a1fad839da60ad0f331ffcd0632d21468044f276f2266db9a0bec0a6`（slack 4,848,132 B），`k618p179.dtb` sha256 `621fdcc94c82684f4c4a5bf59a97e72b30a73cd6d732ca8e8219a3e54f63cf15`（= p152 dtb）；tftproot 副本 `/mnt/c/tftproot/k618p179.{elf,dtb}` 已核对 sha256。

## 1. 结论摘要

1. **[A] p179a 默认回归通过**：3 轮（p179a/p179c/p179e）全部冷启成功，`uname -r=6.18.69`、`cmdline root= rootwait ...`、`NO_MMCBLK`/dmesg `mmcblk|EXT4|root=/dev/mmcblk=0`、0 Oops/panic/WARN；p179a/p179c 自动应答（ARP+ICMP）、TX 8/8、IRQ39 正常，`DIAG ARL summary valid=0/1024`（默认无 ARL 改动）。
2. **[B] p179b 失败：`arl_add_extra` 解析器物理上不接受任何 MAC 输入**。任何 `xx:xx:xx:xx:xx:xx[:vid[:vport[:sa[:da]]]]` 均在 `:` 拆分时得到 >5 字段，报 `invalid arl_add_extra entry #1: too many fields (max 5)`，insmod 返回 255；模块未加载，无 RX/LPORT。
3. **[D] p179d 失败：`arl_del_mac` 同样无法解析任何 MAC**。`memchr(p, ':', tlen)` 取到 MAC 的第一个 `:`（长度 2）后交给要求 17 字符的 `parse_mac_tok`，报 `invalid arl_del_mac entry #1: bad mac (expect xx:xx:xx:xx:xx:xx[:vid])`。独立以 `stage=0 arl_del_mac=aa:bb:cc:dd:ee:ff` 复现，确认非 `arl_add_extra` 连带错误。
4. **[C] p179c 成功写入 3 条静态组播/广播项**（`DIAG ARL summary valid=3/1024`，`valid=3` 全为 `mcast/mcast2/mcast3`）；但 `tcam_trap=2` 下 vport SA miss 优先，第一包 SA 未命中全部 Trap `reason=16`，**仅凭静态 mcast 项不能直接证明 DA 精确匹配行为**。
5. **[E] p179e 用 `arl_learn=1` 成功闭环（因 B/D parser bug 不可用，按设计允许基于 C 绕过 static extra/del）**：
   - 学习生效：`ARL add: tag=learn mac=00:e0:1a:5c:24:a6 vid=0 vport=2 ... idx=696 rd_ok=1`（LAN1 host）与 `00:e0:4c:68:0d:d4 vid=0 vport=1 ... idx=776 rd_ok=1`（LAN0 设备）；`DIAG ARL summary valid=5/1024`，`learn(learned=2 fail=0 skip=62)`。
   - **reason 由 16 → 17 切换**：首包 SA miss 为 `reason=16`（2 条）；learned SA 生效后，未安装精确 DA 项的组播（`01:00:5e:7f:ff:fa`、`33:33:*`、`01:00:5e:00:00:16` 等）全部 `reason=17`（30 条，dump_limit=32 用尽）；`01:00:5e:7f:ff:fa` 在已装 `01:00:5e:00:00:00` 的情况下仍 DA miss，**证明 ARL DA 是按精确 MAC 匹配，不是前缀/LPM 匹配**。
   - 广播项精确命中：host 首个 ARP 广播（learn 前）被 trap+learn；之后 host 的 ARP 广播不再出现 reason=16 日志（唯一 ff:ff 命中 `mcast` 项 FWD），**证明 `ff:ff:ff:ff:ff:ff` 精确项 FWD 生效**。
   - 退出清理完整：`rmmod` 后 `ARL exit cleanup: tracked=5 removed=5 errors=0`（idx 832/824/380/696/776 全部 `removed`）；随后只读 `insmod stage=4 diag=1` 显示 `DIAG ARL summary valid=0/1024`、`tracked=0`，**无残留，不需要靠冷启复验**。
6. **发现的新缺陷（非本轮修改）**：`xrdp_m3: m3-... loaded (...)` 单行超过 printk 1024B 上限，被截断在 `arl_add_extra_c`，导致末尾 `arl_add_extra_cnt / arl_mcast_fwd / arl_del_mac` 无法从 loaded 行核对（详见 §5.4）。
7. **捕获/自动应答注意**：p179e `board_reply_to_host=0`、`auto-reply sent` 0 并非 ARL 逻辑回归，而是**时序+ring0 已满**：host 首个 ARP 在 47.343 s 到达，早于 LPORT 完成（48.035 s，`tx_reply_ready` 在 LPORT 完成时才置 true），自动应答被跳过；此后 host MAC 已 learn，ARP 广播 DA 精确命中 `ff:ff` 项 FWD 不再 trap；host ICMP 在 capture 最后 18:52:53（kernel ≈ 89 s）才发出，此时 ring0 已在 63.5 s 达到 `pkts=64` 饱和（feed 拥塞），trap 帧未被消费。**原因=17 场景的自动应答仍未被独立验证**（见 §6/§7）。

## 2. 环境、纪律与产物核对

- 宿主：WSL；板侧出口 if20 = 192.168.1.100（MAC `00-E0-1A-5C-24-A6`），板 IP 192.168.1.77/24，board MAC `20:78:52:C9:7D:3C`；if18(.101) 上另有 .254 设备，所有判断以串口为准。
- 五个 TAG 查重：`port/owrt-test/logs/` 与 `/mnt/c/tftproot/k618p*` 均无 p179a–e 旧产物；新 TAG 从 p179a 起。
- 每轮独立：HA off → HA on → `p125_boot.py` 经 CFE 灌 `k618p179.elf/.dtb` → 等 `booted` → 串口 precheck（`uname -r`/`cmdline`/`mmcblk`/dmesg count）→ 运行 runner → dmesg 保存 → final-state → 抓包报告 → postcheck（成功轮）→ HA off 后核对 status。
- **零 eMMC 断言**：p179a/b/c/d/e 五轮 precheck 均为 `uname -r = 6.18.69`、`cmdline = root= rootwait console=ttyS0,115200 earlycon ignore_loglevel panic=10 clk_ignore_unused pd_ignore_unused`、`ls /dev/mmcblk*` 为 `NO_MMCBLK`、dmesg `mmcblk|EXT4|root=/dev/mmcblk` 计数为 `0`。没有发现任何 eMMC/EXT4/root=/dev/mmcblk 痕迹。
- HA：唯一实体 `switch.giot_cn_1186852363_v8icm_on_p_2_1`，每轮结束均为 `off`；板侧 `closed / ping FAIL`。**异常噪声**：执行期间 sibling `switch_p_7_1` 多次被外部置 `on`（非本代理操作，本代理只操作上述实体），导致计量读数出现 `W=5~6 mA=21~25`；当 sibling 为 off 时（如 p179d ha-off）实测 `W=0 mA=0`。最终状态见 `logs/p179-final-ha-state.txt`。
- Runner：`port/owrt-test/p179_run.py` 新增 `P5_OVERRIDE` 环境变量（备份 `port/owrt-test/p179_run.py.bak`）；P1–P4 保持 p171 基线，P5 默认 `link_cfg=0 phy_init=0 phy_poll=0`。P5 以单引号整串赋值，CSV 不能带双引号。

## 3. 配置矩阵与结果

| TAG | 轮次 | P5（除公共 P1–P4） | 预期/目的 | 结果 |
|---|---|---|---|---|
| p179a | [A] 默认 | `link_cfg=0 phy_init=0 phy_poll=0` | 默认回归，`valid=0`，无 ARL 写入 | **通过**；`valid=0/1024`，RX 32×reason16，auto-reply 2，TX 8/8，IRQ39=18 |
| p179b | [B] 多 static ARL | `link_cfg=0 phy_init=0 phy_poll=0 arl_add_extra=00:e0:1a:5c:24:a6:0:2:0:0;aa:bb:cc:dd:ee:02:0:2:0:0` | 2 条静态 ARL + DA 命中 | **失败（解析器 bug）**；insmod rc=255，`too many fields (max 5)`，模块未加载 |
| p179c | [C] mcast 静态项 | `link_cfg=0 phy_init=0 phy_poll=0 arl_mcast_fwd=1 arl_add_vport=2` | 自动写 3 条组播/广播项 | **部分通过**；`valid=3/1024`，3 条 `ARL add` 成功；因 SA miss 全 reason=16，未单独区分 DA |
| p179d | [D] extra + del | `link_cfg=0 phy_init=0 phy_poll=0 arl_add_extra=01:00:5e:7f:ff:fa:0:2:0:0 arl_del_mac=aa:bb:cc:dd:ee:ff` | 组播项 + 删除不存在项 | **失败（两处解析器 bug）**；insmod rc=255，先报 `arl_add_extra too many fields` |
| p179e | [E] learn + cleanup | `link_cfg=0 phy_init=0 phy_poll=0 arl_mcast_fwd=1 arl_add_vport=2 arl_learn=1` | 在 C 上叠加 SA learn；退出清理校验 | **通过**；learned=2，`valid=5/1024`，reason16×2→reason17×30，exit `tracked=5 removed=5 errors=0`，stage4 `valid=0/1024` |

公共 P1–P4（p179_run.py）：
- P1 `stage=3 enable_writes=1 lport_ports=0xf rx_budget=16 dump_limit=32 max_pkts=64 diag=1 recycle_rings=1`
- P2 `feed_entries=2048 ring34=1 clk_gate_off=1 ic_timeout_us=500 ic_max_pkt=32 diag_ms=2000 tx_port=1 tx_test=8 tx_delay_ms=10000 tx_auto_reply=1`
- P3 `src_mac=20:78:52:c9:7d:3c board_ip=192.168.1.77 host_ip=192.168.1.100 early_trace=1 ...`
- P4 `tcam_trap=2 tcam_post_lport=1 context_cfg=1 def_flow=1 def_flow_action=2`

## 4. 每轮结果

### 4.1 p179a [A] 默认回归（成功）

- 冷启/precheck：`logs/p179a-precheck.txt`：`6.18.69`、`root= rootwait...`、`NO_MMCBLK`、count=0。运行 18:25:35–18:26:39。
- 时序：earlytrace ARMED `+2.67 s`；LPORT bring-up done / stage3 complete `+5.19 s`；tx_test done `+17.21 s`；quiet attempt2；dmesg 104,232 B；console 248,727 B。
- loaded（`logs/p179a-insmod-console.txt`）：`stage=3 ... tx_test=8 tx_auto_reply=1 ... feed_entries=2048 ... tcam_trap=2 tcam_post_lport=1 def_flow=1 def_flow_action=2 ... arl_add_extra=-`（后截断，见 §5.4）。
- ARL 判据：无 `ARL add:`；`DIAG ARL geom ... entries=1024 ... table_id=2`；`DIAG ARL summary valid=0/1024 geom_source=g_hash_cfg`；`DIAG ARL cfg arl_add_mac= arl_add_vid=0 arl_add_vport=2 arl_add_sa_action=0 arl_add_da_action=0 arl_learn=0 tracked=0 learn(learned=0 fail=0 skip=0) extra=0 mcast_fwd=0 keep=0 keep_max=512 add_fail=0 del_err=0`。
- 收包/IRQ：`RX#=32`，全部 `reason=16`（vport1/LAN0 13 条来自 00:e0:4c:68:0d:d4 + vport2/LAN1 19 条来自 host 00:e0:1a:5c:24:a6，src_port=43；dst 覆盖 ff:ff×7、33:33:*、01:00:5e:*，含 host ICMP 以外的多播）；stage3 `RX ring0 pkts=64 irqs=18 errs=0 | ring34 active=1 r3=1(idx 64/63) r4=1(idx 0/0) pkts=64 irqs=18 | feed16 irq_ok=1 irqs=0 idx=320/283 fill calls=707 filled=284 short=707 ier=1`。
- TX/auto-reply：`tx_test: done sent=8/8 total_tx=10 errors=0`（total=8 test + 2 auto-reply）；`DIAG tx_test bbh_tx[1] ddrpd=10`；console 有 2 条 `tx: auto-reply sent etype=0x0800/0x0806`。抓包 `P134_BURST_DONE elapsed_ms=48832`、`P134_SUMMARY host_req_to_board=51 board_reply_to_host=1 host_reply_to_board=8 host_icmp_req=9 board_icmp_reply=1 board_mac_any=27 alt_mac_any=0 board_req_any=8 line_count=92`。
- final-state：`RC=0`，`36:0 39:18 40:0 52:0 53:0 54:0`，uptime `90.61`；postcheck（`logs/p179a-postcheck.txt`）：uptime 2:05、printk `1 4 1 7`、ignore_loglevel `N`、`xrdp_m3_probe 942080`、IRQ39=18，无 Oops/panic/WARNING。
- HA off：`logs/p179a-ha-off.txt`：entity=off，siblings `on_p_2_1=off switch_p_7_1=on`，W=5 mA=21（sibling 噪声），board closed / ping FAIL。

### 4.2 p179b [B] `arl_add_extra`（失败，解析器 bug）

- 冷启/precheck（`logs/p179b-precheck.txt`）：`6.18.69`、`NO_MMCBLK`、count=0。
- insmod：P5 传入两条 CSV `00:e0:1a:5c:24:a6:0:2:0:0;aa:bb:cc:dd:ee:02:0:2:0:0`。
- 内核报错（`logs/p179b-insmod-console.txt`）：  
  `[   36.483937] xrdp_m3: invalid arl_add_extra entry #1: too many fields (max 5)`  
  `/tmp/p179b_rc=255`，模块未加载；`stage3 complete` 150 s 超时（runner rc=3）。
- 抓包（模块未运行，`logs/p179b-cap-report.txt`）：`host_req_to_board=59 board_reply_to_host=0 host_reply_to_board=0 host_icmp_req=6 board_icmp_reply=0 board_mac_any=6 alt_mac_any=0 board_req_any=0 line_count=66`，属预期无响应。
- 未重试：确定性解析失败（同因最多重试 1 次规则下无需重复；D 已复核）。
- HA off：`logs/p179b-ha-off.txt`：entity=off，板 closed/ping FAIL，W=5 mA=25（sibling on）。

### 4.3 p179c [C] `arl_mcast_fwd=1 arl_add_vport=2`（成功写入）

- 冷启/precheck（`logs/p179c-precheck.txt`）：`6.18.69`、`root=...`、`NO_MMCBLK`、count=0、uptime 0:21。运行 18:37:21–18:38:26。
- ARL 写入（`logs/p179c-insmod-console.txt`）：
  - `ARL add: tag=mcast mac=ff:ff:ff:ff:ff:ff vid=0 vport=2 sa_act=0 da_act=0 op=add rc=0 match=1 idx=832 ext=008002 rd=008002 rd_ok=1`
  - `ARL add: tag=mcast2 mac=01:00:5e:00:00:00 vid=0 vport=2 ... idx=824 ext=008002 rd_ok=1`
  - `ARL add: tag=mcast3 mac=33:33:00:00:00:00 vid=0 vport=2 ... idx=380 ext=008002 rd_ok=1`
  - `DIAG ARL summary valid=3/1024 geom_source=g_hash_cfg`；`DIAG ARL cfg ... arl_add_vport=2 ... tracked=3 learn(learned=0...) extra=0 mcast_fwd=1 keep=3 keep_max=512 add_fail=0 del_err=0`；ARL[0..2] 均为 `cfg=2 skp=0 ... da_fwd=1 da_no_fwd=0 vport=2 sa_act=0`。
- 时序：earlytrace `+2.76 s`；LPORT/stage3 `+5.28 s`；tx_test `+17.50 s`；dmesg 104,193 B；console 249,806 B。
- 收包/IRQ：`RX#=32`，全部 `reason=16`（vport1/LAN0 16 条 + vport2/LAN1 16 条，src_port=43）；dst 分布：`01:00:5e:00:00:16`×8、`01:00:5e:00:00:fc`×2、`01:00:5e:7f:ff:fa`×4、`20:78:52:c9:7d:3c`×1、`33:33:00:00:00:01`×1、`33:33:00:00:00:02`×2、`33:33:00:00:00:16`×1、`33:33:00:01:00:02`×2、`33:33:00:01:00:03`×2、`33:33:ff:4f:0a:99`×1、`33:33:ff:a6:f0:db`×1、`ff:ff:ff:ff:ff:ff`×7。**无 reason=17**。
- stage3 计数：`RX ring0 pkts=66 irqs=31 errs=0 | ring34 active=1 r3=1(idx 66/42) r4=1(idx 0/0) pkts=66 irqs=31 | feed16 irq_ok=1 irqs=0 idx=298/256 fill calls=728 filled=257 short=728 ier=1`。
- TX/auto-reply：`tx_test: done sent=8/8 total_tx=10 errors=0`；bbh_tx[1] ddrpd=10；2 条 auto-reply（ARP+ICMP）。抓包 `P134_BURST_DONE elapsed_ms=49142`、`P134_SUMMARY host_req_to_board=51 board_reply_to_host=1 host_reply_to_board=8 host_icmp_req=9 board_icmp_reply=1 board_mac_any=27 alt_mac_any=0 board_req_any=8 line_count=92`。
- final-state：`RC=0`，IRQ36=0/39=31/40=0/52=0/53=0/54=0，uptime 91.71；postcheck（`logs/p179c-postcheck.txt`）：uptime 8:01、printk `1 4 1 7`、ignore `N`、模块 942080、IRQ39=31，无 Oops/panic。
- HA off：`logs/p179c-ha-off.txt`：entity=off，board closed/ping FAIL，W=6 mA=25（sibling on）。

### 4.4 p179d [D] `arl_add_extra` + `arl_del_mac`（失败，两处解析器 bug）

- 冷启/precheck（`logs/p179d-precheck.txt`）：`6.18.69`、`root=...`、`NO_MMCBLK`、count=0。
- P5：`arl_add_extra=01:00:5e:7f:ff:fa:0:2:0:0 arl_del_mac=aa:bb:cc:dd:ee:ff`。
- 首次报错（`logs/p179d-failure.txt`）：`[   45.718939] xrdp_m3: invalid arl_add_extra entry #1: too many fields (max 5)`（仍由 extra 先失败）。
- 独立验证 del parser（`logs/p179d-failure-2.txt`，不触发 stage3）：  
  `insmod .../xrdp_m3_probe.ko stage=0 arl_del_mac=aa:bb:cc:dd:ee:ff` →  
  `[   87.905527] xrdp_m3: invalid arl_del_mac entry #1: bad mac (expect xx:xx:xx:xx:xx:xx[:vid])`，`RC=255`。
- 抓包（模块未加载，`logs/p179d-cap-report.txt`）：同 p179b（无响应，line_count=66）。
- HA off：`logs/p179d-ha-off.txt`：entity=off，siblings 全 off，**W=0 mA=0**，board closed/ping FAIL。

### 4.5 p179e [E] `arl_learn=1` + rmmod 清理验证（成功）

- 冷启/precheck（`logs/p179e-precheck.txt`）：`6.18.69`、`root=...`、`NO_MMCBLK`、count=0、uptime 0:25。运行 18:51:57–18:53:01。
- P5：`link_cfg=0 phy_init=0 phy_poll=0 arl_mcast_fwd=1 arl_add_vport=2 arl_learn=1`（C 基础 + software SA learn；因 B/D parser bug，static extra/del 本轮不可用）。
- 时序：loaded `+0.72 s`；earlytrace ARMED `+2.76 s`；LPORT/stage3 `+5.29 s`；tx_test done `+17.50 s`；quiet attempt2；dmesg 105,051 B；console 251,363 B。
- ARL 写入/学习（`logs/p179e-insmod-console.txt`）：
  - `arl_learn=1: software SA learn armed (ordered workqueue; learn on CPU-trapped RX; vid from 802.1Q or 0; SA action FWD)`
  - 3 条 `tag=mcast/mcast2/mcast3` 同 p179c（idx 832/824/380，`rd_ok=1`）。
  - `ARL add: tag=learn mac=00:e0:1a:5c:24:a6 vid=0 vport=2 sa_act=0 da_act=0 op=add rc=0 match=1 idx=696 ext=008002 rd=008002 rd_ok=1`
  - `ARL add: tag=learn mac=00:e0:4c:68:0d:d4 vid=0 vport=1 ... idx=776 ext=008001 rd=008001 rd_ok=1`
  - `DIAG ARL summary valid=5/1024 geom_source=g_hash_cfg`；`DIAG ARL cfg ... arl_learn=1 tracked=5 learn(learned=2 fail=0 skip=62) extra=0 mcast_fwd=1 keep=5 keep_max=512 add_fail=0 del_err=0`。
- **RX# reason 表（dump_limit=32）**：
  - `reason=16` ×2：`RX#1` 47.343 s `vport=2(LAN1) dst=ff:ff:ff:ff:ff:ff src=00:e0:1a:5c:24:a6 etype=0x0806`（host ARP，learn 前）；另一条 vport1 的 `00:e0:4c:68:0d:d4` 广播。
  - `reason=17` ×30：vport1 12 条（`00:e0:4c:68:0d:d4`），vport2 18 条（`00:e0:1a:5c:24:a6`）；均为多播（`01:00:5e:7f:ff:fa`×4、`01:00:5e:00:00:16`×3、`01:00:5e:00:00:fc`×3、`33:33:*`、`ff:ff`×2 等），无 `20:78:52:c9:7d:3c` 出现在前 32 条。
  - 关键对照：`01:00:5e:7f:ff:fa` 在已安装 `01:00:5e:00:00:00` 时仍 `reason=17` → **非前缀匹配，精确 MAC**；learn 后 host 广播 ARP 不再打印 reason=16（`ff:ff` 精确项 FWD），仅 learn 前首包 trap。
- stage3 计数：`RX ring0 pkts=64 irqs=30 errs=0 | ring34 active=1 r3=1(idx 64/249) r4=1(idx 0/0) pkts=64 irqs=30 errs=0 | feed16 irq_ok=1 irqs=0 idx=249/214 fill calls=729 filled=215 short=729 ier=1`。
- TX/auto-reply：`tx_test: done sent=8/8 total_tx=8 errors=0`（少 2 条 auto-reply）；bbh_tx[1] ddrpd=8；无 `auto-reply sent`。抓包 `P134_BURST_DONE elapsed_ms=49766`、`P134_HOLD_DONE=49768`、`P134_SUMMARY host_req_to_board=54 board_reply_to_host=0 host_reply_to_board=8 host_icmp_req=8 board_icmp_reply=0 board_mac_any=24 alt_mac_any=0 board_req_any=8 line_count=89`。抓包中 board MAC 帧仅 8 条 `20-78-52-C9-7D-3C > FF-FF-FF-FF-FF-FF ARP Request who-has 192.168.1.100 tell 192.168.1.77`，无 ARP/ICMP reply。
- 自动应答为 0 的拆解：host 首个 ARP RX 在 47.343 s，而 `tx_reply_ready=true` 在 LPORT bring-up done（48.035 s）之后；该 ARP 因 `tx_reply_ready` 为 false 被跳过。learn 后 ARP 广播精确命中 `ff:ff` 静态项 FWD 不再 trap；host ICMP 在 capture 结束前的 18:52:53.177（kernel≈89 s）才发送，此时 ring0 在 63.5 s 已 `pkts=64` 饱和（`feed filled` 停滞后 `rx_pkts=64` 直到 unload），trap 未被消费。
- **退出清理（rmmod，`logs/p179e-rmmod.txt`）**：
  - `ARL exit cleanup: removed idx=832 mac=ff:ff:ff:ff:ff:ff vid=0`
  - `... removed idx=824 mac=01:00:5e:00:00:00 vid=0`
  - `... removed idx=380 mac=33:33:00:00:00:00 vid=0`
  - `... removed idx=696 mac=00:e0:1a:5c:24:a6 vid=0`
  - `... removed idx=776 mac=00:e0:4c:68:0d:d4 vid=0`
  - `ARL exit cleanup: tracked=5 removed=5 errors=0 (only entries added by this load; pre-existing entries persist until reboot)`
  - `unloaded stage=3 rx_pkts=64 irqs=30 errors=0 tx_sent=8 tx_err=0 arp_rep=0 icmp_rep=0 ... arl_learn(learned=2 fail=0 skip=62) ...`
  - 只读复验（`logs/p179e-stage4.txt`）：`insmod ... stage=4 diag=1` → `DIAG ARL summary valid=0/1024 geom_source=dpi_fallback`；`DIAG ARL cfg ... tracked=0 ...` → **无上次残留**；随后再次 `rmmod`（`logs/p179e-rmmod2.txt`）`RMOD2=0`、`XRDP_UNLOADED`。
- final-state：`RC=0`，IRQ36=0/39=30/40=0/52=0/53=0/54=0，uptime 96.82；postcheck（`logs/p179e-postcheck.txt`，在 stage4 复验后、最终 rmmod 前采集）：uptime 2:23、printk `1 4 1 7`、ignore `N`、模块 942080；`RC=1` 仅因主模块已卸载后 `/proc/interrupts` 无 xrdp IRQ 行。补充检查 `logs/p179e-postcheck-extra.txt`：`uname 6.18.69`、cmdline `root=...`、`NO_MMCBLK`、count=0、Oops/panic/BUG/WARNING=0、uptime 2:21、load 0.33。
- HA off：`logs/p179e-ha-off.txt`：entity=off，板 closed/ping FAIL；siblings `switch_p_7_1=on`，W=6 mA=25（sibling 噪声）。

## 5. 关键判定与证据

### 5.1 `arl_add_extra` 解析器 bug（阻断 [B]/[D]）

代码位置 `port/xrdp/xrdp_m3_probe_main.c` `xrdp_m3_arl_parse_extra()`（约 :3050–3102）：
- 输入按 `;` 分条，每条按 `:` 拆字段，`f[]` 最多 5 个；随后 `xrdp_m3_arl_parse_mac_tok(f[0], fl[0], mac)` 要求 `f[0]` 长度严格等于 17 且形如 `xx:xx:xx:xx:xx:xx`。
- MAC 自身含 5 个 `:`；无论原始字符串是 `aa:bb:cc:dd:ee:ff:0:2:0:0`（拆 10 字段）还是 `aa:bb:cc:dd:ee:ff`（拆 6 字段），均先触发 `too many fields (max 5)`；若去掉 `:` 则 `parse_mac_tok` 因长度≠17/格式错而失败。
- 结论：**该参数没有合法输入**，`[B]/[D]` 的 static add 路径不可用。修复建议（未在本轮改源码）：改用非 `:` 分隔（如 `;` 分条、`,` 分隔字段），或先识别 17 字符 MAC 再从其后解析 `:vid:vport:sa:da`，并加 `arl_add_extra` 单元/insmod 用法规格。

### 5.2 `arl_del_mac` 解析器 bug（阻断 [D]）

代码位置 `xrdp_m3_arl_parse_del()`（约 :3155–3200）：
- `col = memchr(p, ':', tlen); ml = col ? col - p : tlen;` 取到 MAC 的第一个 `:`（下标 2），`ml=2`；`parse_mac_tok(p, ml, mac)` 因 `ml != 17` 必然 `-EINVAL` → `bad mac`。
- 结论：**同样没有合法输入**。修复建议：先尝试 17 字符 MAC 前缀（`tlen>=17 && p[2]==':'`），再解析可选 `:vid`；或者用 `,`/空格 分隔 MAC 与 vid。

### 5.3 [C]/[E]：组播/广播精确匹配与 SA learn 判定

- [C] 证明：`arl_mcast_fwd=1` 3 条表项写入硬件成功（`valid=3/1024`、`ARL add ... rd_ok=1`、`cfg=2 da_fwd=1`）。
- [C] 局限：`tcam_trap=2` 下 SA lookup miss 先产生 `reason=16`，dump 前 32 条全部为 reason16，因此 [C] 单独不能测出 DA 命中/前缀行为。
- [E] 证明：
  1. `arl_learn=1` 从 CPU-trapped RX 学习 SA，workqueue 成功写入两条（host `00:e0:1a:5c:24:a6` idx696 vport2；LAN0 `00:e0:4c:68:0d:d4` idx776 vport1），`learned=2`；`skip=62` 为无需学习/非 trap 等计数（按 trace 判定）。
  2. 首包 reason=16，learn 后同源帧变为 reason=17（SA 命中、DA 未命中），验证 reason 语义与 SA 学习生效。
  3. `01:00:5e:7f:ff:fa` 未能命中已存在的 `01:00:5e:00:00:00`，仍 reason=17 → **ARL DA 精确匹配，无组播前缀匹配**。
  4. `ff:ff:ff:ff:ff:ff` 精确项在 learn 后接收 host 广播（DA hit）不再上报 reason16 → **精确项 FWD 生效**。
  5. 退出清理：`tracked=5 removed=5 errors=0`，只读 stage4 `valid=0/1024` → 本 load 增加的条目全部清除、无残留。

### 5.4 其它缺陷与观测限制

1. **loaded 行截断**：所有轮次的 `xrdp_m3: m3-2026-12-26-p179 loaded (...)` 在 `arl_add_extra=- arl_add_extra_c` 处被 1024B printk 截断；`arl_add_extra_cnt / arl_mcast_fwd / arl_del_mac` 无法从 loaded 行读到。建议把新增 ARL 参数单独打印一行或缩短已有字段。
2. **capture 的 ICMP reply 统计受窗口限制**：`p134_arp.ps1` 在 ICMP 循环结束后立即停 pktmon（`p134icmp` 筛选器），p179a 抓包只有早期的一条 ICMP reply，末尾 5 条 ping 的 reply 不在抓包窗口内；因此 `board_icmp_reply` 只能作辅助，需结合模块 `auto-reply sent`/`arp_rep/icmp_rep` 计数判断。
3. **p179e 自动应答 0**：见 4.5，原因为首个 ARP 早于 LPORT ready、后续 ARP 广播被 exact mcast 项 FWD、ICMP 晚于 ring0 饱和；不能据此判定 reason17 的 auto-reply 功能回归。建议后续在 `lport_ports=0xf + arl_mcast_fwd=1 + arl_learn=1` 下等 LPORT 完成后延迟注入单条 ICMP/ARP（或在 host 侧降低多播/拥塞），再做 reason17 自动应答基线。
4. **p179b/d 抓包空响应**：模块未加载导致 host ARP/ICMP 无回复；`line_count=66` 仅记录未响应环境，不能作为功能基线。
5. **Sibling 电源噪声**：`switch_p_7_1` 在执行窗口内切换 on（非本 agent），出现 W=5~6；不能把该 W 值当成板子功耗；p179d 的 off 窗口 W=0 已验证本实体 off 后板子完全断电。

## 6. 遗留与下一步建议

1. **修 `arl_add_extra` 与 `arl_del_mac` 解析器**（必须先修才能覆盖原设计 [B]/[D]）：
   - `arl_add_extra` 建议格式改为 `;` 分条、`,` 分字段，或解析器识别 17 字符 MAC 前缀后再读 `:vid:vport:sa:da`；`arl_del_mac` 同理。
   - 修正后补 build + 跑 p179b/p179d（可复用 p179_run.py 的 `P5_OVERRIDE`），验证 static add 的 DA 命中（expected reason=16 only if SA missing? 静态 add 后需先 SA learn 或同时加 SA action 才能绕过 reason16；设计 [B] 需明确 `sa_act` 字段语义）与 `op=absent/remove` 删除日志。
2. **补测 reason17 自动应答**：固定 `arl_mcast_fwd=1 arl_learn=1`，LPORT 完成后延迟发 host ARP/ICMP，避开 ring0 饱和与 `tx_reply_ready` 竞态，核对 `arp_rep/icmp_rep` 与抓包。
3. **loaded 行可观测性**：把 ARL 新参数单独打印，避免超过 1024B。
4. **p179e cleanup 已闭环**，无需冷启复验；后续若改动 ARL cleanup 代码，复用 `stage=4 diag=1`（只读）作为无残留检查。
5. **安全/板状态**：p179 五轮零 eMMC 痕迹、无 Oops/panic；全部已 HA off（entity=off、板 closed/ping FAIL）。当前 sibling `switch_p_7_1=on` 导致 W=6，若需要严格 W=0 读数，需操作 sibling 的负责人将其 off 后再 status 核对（本代理未触碰 sibling）。

## 7. 日志与产物索引

- 结果文档：`docs/plans/M8-dp3b-results.md`（本文件）；设计：`docs/plans/M8-dp3b-design.md`；runner：`port/owrt-test/p179_run.py`（备份 `p179_run.py.bak`）。
- 每轮板级证据（`port/owrt-test/logs/`）：
  - p179a：`board-p179a.log`、`p179a-precheck.txt`、`p179a-insmod-console.txt`、`p179a-dmesg.txt`、`p179a-final-state.txt`、`p179a-postcheck.txt`、`p179a-run-console.txt`、`p179a-capture-console.txt`、`p179a-cap-report.txt`、`p179a-ha-off.txt`。
  - p179b：`p179b-precheck.txt`、`p179b-insmod-console.txt`、`p179b-run-console.txt`、`p179b-failure.txt`、`p179b-capture-console.txt`、`p179b-cap-report.txt`、`p179b-ha-off.txt`。
  - p179c：`p179c-precheck.txt`、`p179c-insmod-console.txt`、`p179c-dmesg.txt`、`p179c-final-state.txt`、`p179c-postcheck.txt`、`p179c-run-console.txt`、`p179c-capture-console.txt`、`p179c-cap-report.txt`、`p179c-ha-off.txt`。
  - p179d：`p179d-precheck.txt`、`p179d-insmod-console.txt`、`p179d-run-console.txt`、`p179d-failure.txt`、`p179d-failure-2.txt`、`p179d-capture-console.txt`、`p179d-cap-report.txt`、`p179d-ha-off.txt`。
  - p179e：`p179e-precheck.txt`、`p179e-insmod-console.txt`、`p179e-dmesg.txt`、`p179e-final-state.txt`、`p179e-rmmod.txt`、`p179e-stage4.txt`、`p179e-rmmod2.txt`、`p179e-postcheck.txt`、`p179e-postcheck-extra.txt`、`p179e-run-console.txt`、`p179e-capture-console.txt`、`p179e-cap-report.txt`、`p179e-ha-off.txt`。
- 全轮 HA 末态：`port/owrt-test/logs/p179-final-ha-state.txt`。
- 原始抓包：`/mnt/c/temp/m7-arp/p179{a,b,c,d,e}cap-*-report.txt`（p179b/d 已复制到 logs）。

## 8. 零 eMMC / 安全声明

- 五轮 precheck 均 `uname -r=6.18.69`、`root=` 内存启动 cmdline、`NO_MMCBLK`、dmesg `mmcblk|EXT4|root=/dev/mmcblk` 计数 0；三轮回读 `insmod`/运行/卸载全程无 EXT4、mmcblk、root=/dev/mmcblk 痕迹，无 Oops/panic/WARNING。
- 未写 eMMC、未 rmmod 非目标模块（仅 [E] 按任务要求 rmmod `xrdp_m3_probe` 并只读 stage4 复验）、未修改驱动源码、未触碰 if18/.254 设备、未并行占板。

## 9. p188 二轮板测（2026-12-30，DP3b parser 修复后）

- 产物：`k618p188.elf` sha256 `27951f4519244cc13eda06015bb6ac79609bc071ab115b1f2cc01abdba6ed63e`（md5 `41a6349b6469925eada66251c26edb2b`，版本 `m3-2026-12-30-p188`）；DTB sha256 `621fdcc94c82684f4c4a5bf59a97e72b30a73cd6d732ca8e8219a3e54f63cf15`。`p188_run.py` 在 p179 runner 基础上改 marker、新增 `GO_AFTER_LPORT=1`（等 LPORT done 后再写 GO）、`P2_EXTRA=max_pkts=0`（关闭早期 RXQ3 mask，以便观测 reason17 auto-reply）、保留 `P5_OVERRIDE`。3 轮均独立冷启 6.18.69、`root=` 内存 cmdline、`MMCBLK=0`，零 eMMC 痕迹。
- 公共结果（三款均为 `lport_ports=0xf feed_entries=2048 ring34=1 tx_port=1 tx_test=8 tx_auto_reply=1 tcam_trap=2 tcam_post_lport=1 def_flow=1 def_flow_action=2`）：

| 轮次 | P5/ARL | loaded/dp3b | ARL add/del 与 summary | RX# (32 cap) | auto-reply | tx_test | 最终态/后检 |
|---|---|---|---|---|---|---|---|
| p188a [A] 默认 | `link_cfg=0 phy_init=0 phy_poll=0`（无 ARL 参数） | `dp3b loaded arl_add_extra=- cnt=0 mcast_fwd=0 arl_del_mac=-` | 无 add/del；`valid=0/1024` | 32×reason16 | 30（17×ARP +13×ICMP） | `sent=8/8 total_tx=14 errors=0` | `RC=0` IRQ39=207；postcheck uptime 4min IRQ39=218；无 Oops/mmcblk |
| p188b [B] 静态 host+DA | `arl_add_extra=00:e0:1a:5c:24:a6:0:2:0:0;aa:bb:cc:dd:ee:02:0:2:0:0`；`GO_AFTER_LPORT=1` | `dp3b loaded ... cnt=2 mcast_fwd=0 arl_del_mac=-` | static1 host `idx=696`、static2 `aa:bb:cc:dd:ee:02 idx=288`，均 `rc=0 match=1 ext=008002 rd=008002 rd_ok=1`；`valid=2/1024`、`tracked=2 keep=2` | 13×reason16 +19×reason17 | 28（14×ARP +14×ICMP） | `sent=8/8 total_tx=14 errors=0` | `RC=0` IRQ39=259；主轮无 postcheck（p188b3 同镜像补检 IRQ39=77、无 Oops/mmcblk） |
| p188d [D] 精确组播+del | `arl_add_extra=01:00:5e:7f:ff:fa:0:2:0:0 arl_del_mac=aa:bb:cc:dd:ee:ff`；`GO_AFTER_LPORT=1` | `dp3b loaded ... cnt=1 arl_del_mac=aa:bb:cc:dd:ee:ff` | `ARL del: tag=del ... op=absent rc=0 match=0 idx=0`；`ARL add: static1 01:00:5e:7f:ff:fa idx=372 ... rd_ok=1`；`valid=1/1024`，`DIAG ARL[0] da_fwd=1 vport=2 ext=008002` | 32×reason16 | 26（14×ARP +12×ICMP） | `sent=8/8 total_tx=14 errors=0` | `RC=0` IRQ39=220；postcheck uptime 2:30 IRQ39=225；无 Oops/mmcblk |

### 9.1 p188b DA 命中与 reason17 auto-reply 验证

- 静态项：`ARL add: tag=static1 mac=00:e0:1a:5c:24:a6 vid=0 vport=2 sa_act=0 da_act=0 op=add rc=0 match=1 idx=696 ext=008002 rd=008002 rd_ok=1`；`tag=static2 mac=aa:bb:cc:dd:ee:02 ... idx=288 ... rd_ok=1`；`DIAG ARL[0] idx=288 key64=0000aabbccddee02 da_fwd=1`、`DIAG ARL[1] idx=696 key64=000000e01a5c24a6 da_fwd=1`；`DIAG ARL summary valid=2/1024`、`cfg ... tracked=2 learn(learned=0 fail=0 skip=0) extra=2 mcast_fwd=0 keep=2 add_fail=0 del_err=0`。
- reason17 auto-reply：`GO_AFTER_LPORT=1` + `max_pkts=0` 下 RX# 有 19×reason17（其余 13×reason16 为 learn 前/广播等），`auto-reply sent` 28 条（14×ARP 0x0806 +14×ICMP 0x0800）；抓包 `P134_SUMMARY host_req_to_board=19 board_reply_to_host=19 host_reply_to_board=8 host_icmp_req=24 board_icmp_reply=24 board_mac_any=83 line_count=116`。**reason17 auto-reply 已闭环**（修复了 p179e 因 LPORT 晚于 ARP、ring0 饱和导致的 0 计数）。
- 手工 DA 命中验证（p188b3 冷启 + 手工加载同镜像参数：`dump_limit=4000 max_pkts=0 early_trace=0 diag_ms=60000 tx_test=0 tx_auto_reply=1`，另预载 `bcm_lport_phys`；`p188b3-manual-load.txt`）：
  - Host 静态邻居：`192.168.1.96 -> AA-BB-CC-DD-EE-02`（p188b static2）、`192.168.1.97 -> 00-E0-1A-5C-24-A6`（static1）、`192.168.1.77 -> 20-78-52-C9-7D-3C`（板 MAC，对照）。
  - ping 5×-w200：`.96` 0/5（100% loss，无应答）；`.97` 0/5（100% loss，无应答）；`.77` 5/5（0% loss）。
  - 抓包（仅 ICMP filter，ETL 58,816B）：`P134_SUMMARY kept=113 icmp_req96=30 icmp_req97=30 icmp_req77=30 icmp_rep77=20 icmp_rep_any=20`；`DST96 AA-BB-CC-DD-EE-02=30`、`DST97 00-E0-1A-5C-24-A6=30`、`DST77 20-78-52-C9-7D-3C=30`；所有 ICMP 帧均带目标 DA。
  - 串口 `RX#`：`dst=aa:bb:cc:dd:ee:02` **0 条**、`dst=00:e0:1a:5c:24:a6` **0 条**（两个静态 DA 命中 condition 不再 trap/上报）；`dst=20:78:52:c9:7d:3c` 仅 5 条且全为 `reason=17`，同步 5 条 `auto-reply sent etype=0x0800`（ICMP echo reply）。结论：**静态 DA 命中后 FWD 到 vport2（不 trap）；未知 DA（板 MAC）reason17 + auto-reply 正常**。
  - 手工测试教训：同一 boot 内 `rmmod` 后不能直接重新 `insmod`（不重新 `insmod bcm_lport_phys.ko`/lport 状态残留会导致 `LPORT MDIO interface is not ready ... lport_mdio22_rd failed` 死循环，需 HA off 冷启恢复）；`lsmod | grep -q bcm_lport_phys` 会被 `bcm_support_probe` 依赖串误判，应匹配 `^bcm_lport_phys`；PowerShell 函数名 `R` 会被 alias `Invoke-History` 覆盖并导致全量抓包 52MB 缓慢，改名 `AddRep` 且仅过滤 ICMP 后正常。

### 9.2 p188d [D] 判定与限制

- `arl_del_mac` 修复验证成功：`ARL del: tag=del mac=aa:bb:cc:dd:ee:ff vid=0 op=absent rc=0 match=0 idx=0`（不存在项不算错误，`del_err=0`）。
- 精确组播写入成功：`ARL add: tag=static1 mac=01:00:5e:7f:ff:fa vid=0 vport=2 ... idx=372 ... rd_ok=1`；`DIAG ARL[0] key64=000001005e7ffffa mac=01:00:5e:7f:ff:fa ... da_fwd=1 da_no_fwd=0 vport=2`；`valid=1/1024`，`tracked=1 extra=1 keep=1`。
- **精确组播 FWD 观测受限**：32 条 RX# 全为 `reason=16`，其中 4 条（RX#18–21，90.03–90.08s）为 SSDP `dst=01:00:5e:7f:ff:fa src=00:e0:1a:5c:24:a6`；ARL add 已完成于 84.64s，说明在 **SA 未命中**（host SA 未静态添加/未 learn）时，SA lookup miss 先于 DA 精确匹配触发 reason16 trap，故仅加 DA 精确项不能抑制该流 trap；本次 [D] 未同时加 host SA/arl_learn，无法从 RX# 单独观测「精确 DA 命中→FWD」→ 该子项需补测（建议 [D2]：同时加 host SA 静态项 + `01:00:5e:7f:ff:fa` 精确 DA，或 `arl_learn=1`，再观察 SSDP 是否 0 RX# 及 ARL 计数）。
- p188d capture `host_req_to_board=20 board_reply_to_host=20 host_reply_to_board=8 host_icmp_req=23 board_icmp_reply=23 board_mac_any=82 line_count=116`；auto-reply 26 条（14 ARP +12 ICMP）为目标板 MAC 广播/ICMP 触发，与 reason16 相符。

### 9.3 后检、电源与结论

- 后检：p188a `logs/p188a-postcheck.txt`（uptime 4min、IRQ36=0/39=218/40=52=53=54=0）；p188b 主轮 `logs/p188b-final-state.txt`（`RC=0`、IRQ39=259）无 postcheck 文件，p188b3 同 ELF 补检 `logs/p188b3-postcheck.txt`（uptime 3min、IRQ39=77、其余 0、无 Oops/mmcblk）；p188d `logs/p188d-postcheck.txt`（uptime 2:30、IRQ39=225、其余 0）。三轮 final-state 与 insmod-console 均无 Oops/panic/Call Trace/BUG、mmcblk=0，precheck `uname -r=6.18.69`、`root= rootwait...`。
- 电源：每轮结束 `hap.py off`，entity off、board closed/ping FAIL；p188b3 额外 HA off（`logs/p188b3-ha-off.txt`）。sibling `switch_p_7_1` 被外部置 on，`hap.py status` 显示 W=6 mA=25（非本板实体；本代理未触碰 sibling）。
- 结论：[A] 默认回归通过；[B] `arl_add_extra` parser 修复后静态 host/DA 写入成功，DA 命中不再 trap（手工 ping 0 trap、0 应答属 FWD 同口预期），reason17 auto-reply 闭环；[D] `arl_del_mac` absent 路径通过，精确组播项写入成功，但 SA miss 优先导致无法在无 host SA 条件下观测 DA 精确 FWD，建议补 [D2]；all 零 eMMC/无 Oops、HA off。
- 日志索引（`port/owrt-test/logs/`）：`p188a-{precheck,insmod-console,dmesg,final-state,postcheck,run-console,capture-console,cap-report,cap.etl,ha-off}.txt`；`p188b-{precheck,insmod-console,dmesg,final-state,run-console,capture-console,cap-report,cap.etl,rmmod,ha-off}.txt`；`p188b3-{precheck,manual-load,postcheck,ha-off}.txt`；`p188d-{precheck,insmod-console,dmesg,final-state,postcheck,run-console,capture-console,cap-report,cap.etl,ha-off}.txt`。

## 10. p188d2 [D2]：精确组播 + host SA 同轮命中验证（2026-12-30）

### 10.1 配置与静态项

- 冷启 **p188d2**（同 `k618p188.elf`，uname `6.18.69`、`root= rootwait...`、`MMCBLK=0`、uptime 59.43s），`GO_AFTER_LPORT=1`、`P2_EXTRA` 默认 `max_pkts=0`；`P5_OVERRIDE='link_cfg=0 phy_init=0 phy_poll=0 arl_add_extra=01:00:5e:7f:ff:fa:0:2:0:0;00:e0:1a:5c:24:a6:0:2:0:0' TAG=p188d2 p188_run.py`。runner：module loaded +0.72s、LPORT bring-up +5.17s、`GO written post-LPORT` at 19:57:43、tx_test +17.58s；dmesg 106,948 B、console 255,679 B；无 Oops/panic/Call Trace/BUG、无 mmcblk。
- `dp3b loaded arl_add_extra=... cnt=2 ... arl_del_mac=-`；`ARL add: tag=static1 mac=01:00:5e:7f:ff:fa ... idx=372 ... rd_ok=1`、`tag=static2 mac=00:e0:1a:5c:24:a6 ... idx=696 ... rd_ok=1`；`DIAG ARL[0] key64=000001005e7ffffa da_fwd=1 da_no_fwd=0 vport=2`、`DIAG ARL[1] key64=000000e01a5c24a6 da_fwd=1 da_no_fwd=0 vport=2`；`DIAG ARL summary valid=2/1024`、`cfg ... tracked=2 extra=2 keep=2 add_fail=0 del_err=0`。

### 10.2 RX# 观察（SA+DA 均命中）

- 先在 GO 后从 Windows 触发两次 `ping -n 3 -w 500 239.255.255.250`（3 sent/0 received 属预期），随后读取串口。
- 32 条 `RX#` 窗口 124.97–126.81s（`dump_limit=32` 已满）：
  - **15×reason=16 全为 `vport=1(LAN0)`、`src=00:e0:4c:68:0d:d4`**（if14/WAN 侧主机，`src_port=43`）：2×ARP 广播（0x0806）、**2×SSDP `dst=01:00:5e:7f:ff:fa`（0x0800）**、5×`01:00:5e:00:00:16`、1×`01:00:5e:00:00:fc`、IPv6 多播 33:33 等。LAN0 无静态项，故仍 reason16，证明该 dst 在无匹配时仍 trap。
  - **17×reason=17 全为 `vport=2(LAN1)`、`src=00:e0:1a:5c:24:a6`**：dst 为 33:33:*、ff:ff、`01:00:5e:00:00:16`、`01:00:5e:00:00:fc` 等；**无 dst=`01:00:5e:7f:ff:fa` 条目**。
- 与 p188d 对照：p188d（无 host SA/仅精确 DA）在同一 host if20 周期突发（90.03–90.08s）出现 4 条 `dst=01:00:5e:7f:ff:fa src=00:e0:1a` 的 reason16；p188d2 对应突发（126.15–126.81s，加载后同相对时刻）含同批其他多播但 SSDP 0 条 → **SA 命中 + 精确组播 DA 命中后 FWD、不再 trap，[D2] 观察目标达成**。LAN0 的 2 条 SSDP 为同 dst 的反面对照。

### 10.3 其他计数、后检与电源

- auto-reply 24 条全 `rx_vport=2`（12×ARP 0x0806 + 12×ICMP 0x0800）；`tx_test: done sent=8/8 total_tx=14 errors=0`、`bbh_tx[1] ddrpd=14 rc=0`；`final RC=0, IRQ39=251`（36/40/52/53/54=0）、uptime 171.13s。抓包摘要 `host_req_to_board=19 board_reply_to_host=19 host_icmp_req=24 board_icmp_reply=24 board_mac_any=83 line_count=128`。
- postcheck（`logs/p188d2-postcheck.txt`）：uptime 5:52、printk `1 4 1 7`/N、`xrdp_m3_probe 954368`、IRQ36=0 / 39=304 / 40=0 / 52=0 / 53=0 / 54=0、`RC=0`、无 Oops/mmcblk。
- HA off（`logs/p188d2-ha-off.txt`）：entity off、siblings `on_p_2_1=off switch_p_7_1=off`、**V=237 W=0 mA=0**、board closed/ping FAIL。

### 10.4 附带只读 WAN 口（port0/if14）观察（不改配置）

- if14「以太网 2」= Realtek USB 2.5GbE，MAC `00-E0-4C-68-0D-D4`，接板 WAN（p188 flow295→vport1/LAN0）。冷启前 Disconnected/169.254.240.42 Deprecated；冷启后 **Up 1 Gbps、MediaConnectionState Connected**，IPv4 仍仅 **APIPA 169.254.240.42/16 Preferred**（无 DHCP 应答；未改 IP/网关/路由/驱动）。
- 板 dmesg：15 条 `RX# vport=1(LAN0) src_port=43 reason=16 src=00:e0:4c:68:0d:d4`（ARP/SSDP/IPv6 多播等），无 `rx_vport=1` auto-reply，board 不响应 WAN 侧 ARP/ICMP；`ip link show` 仅 `lo`，无 `m3lan0/m3lan1` netdev（`netdev_mode=0` 符合预期）；`p139_dump` 未打印 lport[0] 统计，但 RX# 证明 port0 XLMAC/LPORT 收包路径可进 CPU trap。
- `Find-NetRoute 192.168.1.77` → if20/192.168.1.100（192.168.1.0/24）；`ping -n 3 192.168.1.77` 3/3 成功仅走 if20（if20 stats +3、if14 txU 0）；`Get-NetNeighbor -InterfaceIndex 14` 无 192.168.1.77 条目。**独立 pktmon 验证**（`logs/p188d2-mcast-verify.txt`）：Windows `ping 239.255.255.250` 实际从 **if14/WAN** 发出（`00-E0-4C-68-0D-D4 > 01-00-5E-7F-FF-FA`，`169.254.240.42 > 239.255.255.250`）；故本轮的泛播 ping 落在 vport1（即 RX# 中 vport1 的 2 条 SSDP 来源），D2 的 LAN1 结论依据为 host SA+精确 DA 静态项与 if20 周期突发对比。

### 10.5 结论与日志

- **[D2] 通过**：`arl_add_extra` 同轮写入精确组播 DA + host SA（valid=2/1024 keep=2），LAN1 SSDP 在对应突发中 0 条 RX#（不再 trap），其他多播按 reason17、未知/未配置 LAN0 仍 reason16；ARP/ICMP reason17 auto-reply、tx_test、postcheck、零 eMMC/无 Oops、HA off/W=0 全绿。**DP3b 的 [A][B][C][D][E][D2] 板测闭环**。
- WAN 观察：port0 冷启后链路可 Up 1Gbps 并收到 LAN0 广播/多播进 reason16，但无 DHCP/IP、无 netdev、无 auto-reply（符合当前驱动未把 port0 作为 L3/WAN 接口）；未做任何配置修改。
- 日志索引（`port/owrt-test/logs/`）：`p188d2-{precheck,insmod-console,dmesg,final-state,postcheck,run-console,capture-console,cap-report,cap.etl,ha-off}.txt`、`p188d2-if14-adapter.txt`、`p188d2-if14-postboot.txt`、`p188d2-ip-link.txt`、`p188d2-wan-probe.txt`、`p188d2-mcast-verify.txt`；原始抓包 `C:\temp\m7-arp\p188d2cap-20261230-195731-report.txt`、`p188d2-mcast.etl/.txt`。
