# docs/plans 索引（M8，2026-12-26）

| 文件 | 内容 |
|---|---|
| [M8-PLAN.md](M8-PLAN.md) | M8 总计划：硬约束、里程碑、工作包、批次与 TAG、角色写域、风险与中止门、第一周顺序 |
| [M8-xrdp-data-plane.md](M8-xrdp-data-plane.md) | XRDP 数据面调研：UNKNOWN_SA trap、ARL/SA、feed ring 填充失败、ring/IRQ 映射、TX/FPM；A/C/WP 子任务 |
| [M8-netdev-phy.md](M8-netdev-phy.md) | netdev/PHY 调研：EGPHY/phy_init/phy_poll/link_cfg、端口映射、多口队列与薄 netdev、2.5G/SFP/PON 边界 |
| [M8-wan-wifi.md](M8-wan-wifi.md) | WiFi/WAN 调研：W1/W2/W3/W4、GBPM 共用池风险、COEX E1–E4、WAN/PON 只读边界 |
| [M8-harness.md](M8-harness.md) | 上板 runbook：环境检查、构建、repack（68,612 B 余量）、冷启/TAG/日志、零 eMMC 三重核对、失败表与恢复 |
| [M8-doc-corrections.md](M8-doc-corrections.md) | M7 文档口径更正：TCAM 未生效、feed 未工作、p141 哈希自洽性 |
| M8-b1-results.md | （待）B1 参数矩阵 p142–p147 板测结果 |
| [M9-crysister-pivot.md](M9-crysister-pivot.md) | **路线决定（2026-12-26）**：下周起转向 crysister/bcm685xx 全套开源方案；源码镜像 `vendor/crysister/`、6856→6858 差异表、首周清单 |
| [M8-WRAPUP.md](M8-WRAPUP.md) | M8 收尾与续做入口（暂停状态、完成清单、待办、crysister 调研结论） |
| ../ 上一级 `port/xrdp/analysis/` | `m8-sa-feed-static.md`、`m8-phy-static.md`、`m8-wifi-prep.md` 等静态/离线结论 |

**当前状态（2026-12-26 22:54）**：M8 执行暂停（额度收尾），板子 HA off；已决定下周转向 crysister 开源路线（见 `M9-crysister-pivot.md`），恢复时先读 `M8-WRAPUP.md` + `M9-crysister-pivot.md`。
