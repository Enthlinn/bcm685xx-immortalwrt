# M8 hwaccel M1 补充：p203a ARL 老化（`arl_age_sec=30`）板测结果

- 日期：2026-12-31 ~11:12–11:23（Asia/Shanghai）
- 板测：board-b1；镜像：`k618p203a.elf`（md5 `deef6167d0632bb7467e7dd65f4955ab`，内含 p204 ko，版本串 `m3-2026-12-31-p204`）+ `k618p203a.dtb`（md5 `3e9ecab17c3cfdecfec12f151f0342bc`）
- 配置：p203 参数行 + `arl_age_sec=30 bridge_iso_map=0 def_flow_mode=0 ffc=0`（无 `arl_add_extra`，`static_n=0`）
- 结论：**M1-E 老化判据通过**；同时澄清 M1 报告 §2.5「冷启 ARL 残留」为日志限频导致的误判，实际 4 项均为冷启后新学习（见 §5）。

## 1. 冷启与 T0（`scripts/p125_boot.py`，IFINDEX=20 SET_PORT=1）

- `TAG=p203a` 冷启成功：`booted True saved 30145`（`logs/p203a-boot.out`、`logs/board-p203a.log`）；`uname -r = 6.18.69`，cmdline 无 mmcblk。
- `mount -t debugfs none /sys/kernel/debug` 成功；debugfs 条目：`arl_dump m2_fc m2_natc m9_tx_fpm m9_tx_test`。
- **loaded 行未保留**：dmesg 保留最早时间 17.745（PMB），`arl_age: armed age_sec=30`（17.810）及后续 `def_flow`/`bridge hash`/`vport_cfg` 均在；`loaded` 行因启动日志量刚好越过 128K 环形缓冲被冲掉。版本由 ELF 内嵌串 `m3-2026-12-31-p204` 证明；配置由 `arl_dump cfg` 的 `arl_age_sec=30`、`bridge` 日志 `iso=0x0`、`def_flow_mode=0` 证明。
- 启动 dmesg 证据：
  - `def_flow flow=295/289/291/293/287 ... def_flow_mode=0 def_flow_sel=295 flow_mode_apply=0 forw_mode=0`
  - `vport_cfg[1..5] ... egress_isolation_en=0 egress_isolation_map=0x0`
  - `bridge hash add vport=1..5 vid=0 iso=0x0 rc=0 ext=000035000000 int=003f00`
  - `arl_age: armed age_sec=30 (scan 1024 ARL entries every 30s; pinned static protected)`
  - `arl_learn: learned total=1 mac=00:e0:4c:68:0d:d4 vid=0 vport=1`（20.986；total=2..4 不打印，见 §5）

### T0 `arl_dump`（board 00:03:17，uptime ~197s，`logs/p203a-t0-arl.txt`）

```
learn(learned=4 fail=0 skip=924 moved=0) static_n=0 static_kept=0 arl_age_sec=30
age(ticks=1 kept=4 removed=0 errors=0) ... valid=4/1024
ARL[0] rel=20  abs=1044 mac=00:e0:4c:68:00:20 vid=0 ext=00/80/05 da_fwd=1 vport=5 aging=0 age_rc=0 static=0
ARL[1] rel=236 abs=1260 mac=00:16:31:f0:79:8d vid=0 ext=00/80/00 da_fwd=1 vport=0 aging=0 age_rc=0 static=0
ARL[2] rel=696 abs=1720 mac=00:e0:1a:5c:24:a6 vid=0 ext=00/80/02 da_fwd=1 vport=2 aging=0 age_rc=0 static=0
ARL[3] rel=776 abs=1800 mac=00:e0:4c:68:0d:d4 vid=0 ext=00/80/01 da_fwd=1 vport=1 aging=0 age_rc=0 static=0
```

- 与 p202 静态表 idx 完全一致（20/236/696/776），`static=0`（动态学习项，非 pinned）；四个 MAC 均为冷启后背景流量触发新学习（`learned=4`）。

## 2. 静置老化（`logs/p203a-age-t=0.txt`、`p203a-age-t1.txt`、`p203a-age-dmesg-all.txt`）

方法：先让 4 个 host 网卡在线（背景流量命中会把硬件 `aging` 刷回 0，tick1–5 均 kept=4），随后用
`Get-NetAdapter -InterfaceIndex 12,14,20,27 | Disable-NetAdapter -Confirm:$false`
全部禁用（Status Disabled），静置 >60 s（覆盖 2 个 30 s tick）。

| 阶段 | board 时间 | `age(ticks/kept/removed/errors)` | `tracked` | `valid` | 说明 |
|---|---|---|---|---|---|
| T0（有流量） | 00:03:17 | 5 / 20 / 0 / 0 | 4 | 4 | 4 项 `aging=0`；背景流量持续命中刷新 |
| 禁用 host 网卡后 | 00:04:56 | 9 / 24 / 4 / 0 | 0 | 0 | 4 项全部老化删除，`removed=4` |
| 重新启用网卡后 | — | 12 / 35 / 4 / 0 | 4 | 4 | 4 项重新学习（`learned=8`），idx/vport 不变 |

dmesg tick（可见部分；部分 tick 行被多核 printk 交错打断，总计数以 `age()` 为准）：
```
tick=1 47.847 scanned=4 kept=4 removed=0 totals(kept=4 removed=0 errors=0)
tick=2 77.927 scanned=4 kept=4 removed=0 totals(kept=8 removed=0 errors=0)
tick=3 108.007 scanned=4 kept=4 removed=0 totals(kept=12 removed=0 errors=0)
tick=4 138.077 scanned=4 kept=4 removed=0 totals(kept=16 removed=0 errors=0)
tick=7 228.327 scanned=4 kept=0 removed=4 totals(kept=24 removed=4 errors=0)
```
- 结论：硬件命中/查找会清 `aging`（有背景流量时永远 `aging=0`、不老化）；流量停止后，1 个 tick 置 `aging=1` 并 kept，下一 tick `removed` 增 4、项 `valid=0`（表清空）；`errors=0`。

## 3. 重新学习

重新启用 if12/if14/if20/if27 后（`logs/p203a-relink.txt`、`p203a-relearn-if20.txt`、`p203a-relearn-others.txt`、`p203a-ping-if*.txt`）：
- board `ip link set m3sfp0 up`：`m3sfp0 <UP,LOWER_UP> state UP`，MAC `1e:5b:46:e1:a5:d2`（随机）；m3lan0/br-lan 正常。
- 自动/显式流量重新学习 4 项：`learn(learned=8 fail=0 skip=2626 moved=0)`，`valid=4/1024`，idx/vport 仍为 20/5、236/0、696/2、776/1，全部 `aging=0 static=0`；`skip same_vport` 继续命中 idx696/236/20/776（dmesg 可见，A6 vport2 idx696 等）。
- 主机侧 ping：if20→.77 5/5、if14→.77 5/5、if12→.77 5/5；if27→.77 5 发 5 收但本机 ICMP 返回「无法访问目标主机」（m3sfp0 无 IP，属预期），其 ARP 广播帧仍进入 vport0 并被 ARL 命中（`skip idx=236 vport=0`）。
- `moved=0`（未做 station move）。

## 4. 活跃项保持与静态保护

- **活跃保持通过**：禁用 if12/if14/if27，仅保留 if20，每 ~4–5 s `ping -n 2 192.168.1.77` 共 17 轮（90 s，`iterations=17 ping_ok=17`）。`logs/p203a-keep-after.txt`（board 00:08:33）：
  ```
  learned=8 skip=2929 moved=0 static_n=0 arl_age_sec=30
  age(ticks=16 kept=44 removed=7 errors=0) tracked=1 valid=1/1024
  ARL[0] rel=696 abs=1720 mac=00:e0:1a:5c:24:a6 vport=2 aging=0 age_rc=0 static=0
  ```
  tick14 438.9s `scanned=4 kept=3 removed=1`、tick15 468.9s `scanned=3 kept=1 removed=2`、tick16 499.0s `scanned=1 kept=1 removed=0`：3 个不活跃项被删（removed 4→7），活跃 if20 项保留且 `aging=0`。
- **静态保护未测**：`static_n=0`（p203a overlay 未加 `arl_add_extra`，无 pinned 项），按要求注明「未测」。
- 跨口转发: `bridge_iso_map=0`，按约定未重复 E3 跨口测试。

## 5. 对 M1 §2.5「冷启 ARL 残留」的更正（重要）

- p203 的 §2.5 误判源于 `arl_learn` 日志限频：
  - 代码 `port/xrdp/xrdp_m3_probe_main.c:4663-4678`：`learn` 时 `log = (est <= 8 || est % M3_ARL_LEARN_LOG_EVERY == 0)` 用于 `xrdp_m3_arl_write(..., log, "learn")`，但写入成功后的 `learned total=%d` 打印条件是 **`n == 1 || n % M3_ARL_LEARN_LOG_EVERY == 0`**（第 4671–4676 行），因此 `total=2,3,4` **不会打印**。
  - p203a 的 `arl_dump` 直接读回 `learned=4`，且 4 项均 `static=0 aging=0`；老化删除后再次学习使 `learned` 从 4 增到 8（+4）。说明 p203 的四项同样是冷启后背景流量新学习，只是 total=2..4 未打印；索引 20/236/696/776 由 MAC+VID hash 确定性决定，与 p202 静态表相同只是哈希位置一致。
- 因此：**未发现 ARL 跨 HA 断电/重启残留**；不需要在驱动清表。p203a 老化功能正常，陈旧项会被 2 tick（约 30–60 s）删除；有流量时项保持（硬件命中清 aging）。
- 风险/注意：
  1. 老化窗口内若静默 30–60 s（无任何同网段帧），动态项会被删；依赖流量的项需及时刷新。
  2. 活跃保持阈值 ≈ 2 个 tick（`arl_age_sec*2`）；生产 p203 默认 `arl_age_sec=300`，即静默约 10 min 删除，需评估长连接中断/安全需求。
  3. dmesg 多核 printk 会交错导致部分 `arl_age: tick` 行 `grep` 不到；以 `arl_dump` 的 `age()` 汇总为准；dmesg ring 128K 在启动 + skip 刷屏下会冲掉 `loaded` 行。

## 6. 日志索引

- `port/owrt-test/logs/board-p203a.log`、`p203a-boot.out`
- `p203a-t0-arl.txt`、`p203a-dmesg-known.txt`、`p203a-dmesg-head.txt`
- `p203a-age-t=0.txt`、`p203a-age-t1.txt`、`p203a-age-dmesg-all.txt`
- `p203a-relink.txt`、`p203a-relearn-if20.txt`、`p203a-relearn-others.txt`、`p203a-ping-if12/14/27.txt`
- `p203a-keep-after.txt`
- HA off / postcheck 另行保存于 p203a 轮收尾日志（见主报告/终端记录）
