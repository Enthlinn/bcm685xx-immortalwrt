# M8 文档更正与证据口径（DOC1，2026-12-26）

本文件记录 M8 接手复核时发现的 M7 文档/日志口径问题，供后续引用时以本文件为准。
证据取自 `port/owrt-test/logs/` 与 `port/xrdp/analysis/`，未改动任何 M7 历史产物。

## 1. TCAM 归因被过度陈述（重要）

- **错误表述**：
  - `port/xrdp/analysis/m7-final-status.md:40`：「p140 RX 全部打印 reason=16 … 当前依赖 `tcam_trap=2 tcam_post_lport=1 context_cfg=1` + unknown-SA/trap 路径把 ARP/IPv4/IPv6 送 ring3」
  - `port/xrdp/M3-DESIGN.md:800`：同上表述。
  - `SOURCE-PREP.md` 第 11 条 M7 段：「安装 ARP vport TCAM（`tcam_trap=2`、`tcam_post_lport=1`、`context_cfg=1`），并支持 ARP/ICMP auto-reply…」
- **日志事实**：
  - p140：RX# 全部为 `ring=3 vport=2(LAN1) reason=16 rdata=0`（reason=16 = `CPU_RX_REASON_UNKNOWN_SA`），没有任何 `trap_reason=2` / vport TCAM 命中记录。
  - p141（同镜像 p140 ELF，参数 `tcam_trap=0`、`def_flow=1`、`def_flow_action=2`、`skip_ubus_reconfig=1`）：RX 仍走同一 reason=16 trap 路径（`tcam_trap` 在 p141-insmod-console 中出现 4 次；p140 18 次）。
  - 结论：M7 的 RX 可用性是 **vport `sa_lookup_miss=ACTION_TRAP` 的 UNKNOWN_SA trap 兜底**，不是 TCAM 规则命中；TCAM 路径（`trap_reason=2`）至今未被任何日志证实。`tcam_trap=2 tcam_post_lport=1 context_cfg=1` 是「已安装但未见效果」的实验参数。
  - 详见 `docs/plans/M8-xrdp-data-plane.md` D1/D2 与 A1 隔离实验（B1，p142）。
- **正确口径**：引用 p140 时应写「依赖 UNKNOWN_SA trap + ring3 兜底；TCAM 命中未验证；SA 学习未实现（ARL valid=0/1024）」。

## 2. feed ring 填充失败

- p140 日志：1395 次 feed 调用中仅 1 个描述符写入（`feed rw=0x0`），ring17/18 与 IRQ52/53/54 全 0。
- 因此 M7「feed/recycle 未压测」的说法过轻：不是未压测，而是 **feed 路径当前没有工作**（见 DP0 静态与 DP2 C1 修复）。
- 早期文档中「IRQ52/53/54=0、ring17/18 freed=0」与日志一致，可保留。

## 3. p141 哈希自洽性

- `port/owrt-test/logs/p141-sha256.txt` 中记录 `p141-sha256.txt` 自身哈希为 `8a82d5ef…`，现文件实际哈希为 `8f179087…`（文件被重写/追加哈希后自哈希必然变化，属日志工具链缺陷）。
- 同一文件 `p141-summary.txt` 行出现两次（同哈希 `e9c13050…`，为重复追加）。
- 复核时不要用 `p141-sha256.txt` 校验它自身；`p141-summary.txt` 哈希 `e9c13050…` 与现文件一致。
- 另：p141 复用 `k618p140.elf`/`k618p140.dtb`（没有 `k618p141.elf`），TAG 与镜像版本不是一一对应关系。

## 4. p140 复述中容易混淆的点

- `tcam_trap=0` 出现在 p141；p140 是 `tcam_trap=2`。二者 RX 计数几乎相同（同样 reason=16），这正是「TCAM 未生效」的对照证据。
- p140 `ring34=1` 下实际只用 RXQ3/ring3（64 包全走 ring3；ring0=0、ring4=0、IRQ36=0）。
- p140 参数 `phy_init=0 phy_poll=0 link_cfg=0`：跳过 PHY 初始化与 link 配置，链路 1 Gbps 是自协商默认态，不是 XRDP 配出来的。
- `bbh_tx[1]` 计数从 12 变为 0（p140 收尾读数）原因未解释，见 DP0/DP4。

## 5. 后续文档纪律（M8）

- 每个结论至少引一处 `logs/<TAG>-*` 或 `file:line`，并注明 TAG 与参数。
- 实验参数（`tcam_trap`、`tcam_post_lport`、`context_cfg`、`ring34`、`skip_ubus_reconfig`、`early_trace*`、`diag` 等）在报告中必须与对应 TAG 的参数串一并记录。
- 新 TAG 从 p142 起；每行独立冷启 + 独立 TAG + 独立 postcheck；不自哈希日志文件。
