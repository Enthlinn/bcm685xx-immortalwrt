# M8 — crysister/bcm685xx 以太网/XRDP 驱动调研（只读）

> 调研时间 2026-12-26，对象 `/tmp/crysister/`（浅克隆；只读，未改动/未构建/未上板）。
> 对照基线：`docs/plans/M8-PLAN.md`、`M8-xrdp-data-plane.md`、`M8-netdev-phy.md`、`M8-nd1-design.md`、`docs/plans/M8-b1-results.md`、`docs/plans/M8-crysister-ecosystem.md`（生态总览，本文只聚焦以太网/XRDP 驱动）、`port/xrdp/xrdp_m3_probe_main.c`（当前 10,671 行；本文引用的旧行号来自 M8 文档快照，**以函数名为准**）、`port/xrdp/xrdp_m3_netdev.c`（754 行）。
> 证据口径：`[高]` = 直接读源码/实测日志；`[中]` = 代码推断；`[低]/UNKNOWN` = 未证实。
> `/tmp` 内相对路径约定：`IW/` = `bcm685xx-immortalwrt/`，`PKG/` = `bcm685xx-packages/`，`UB/` = `bcm685xx-uboot/`。

---

## §0 结论（先看这里）

1. **不能直接编进 BGW320 用**：驱动是 TEWA-1108V（`BCM68560_B1`/6856 家族）板级专用，仅 4 口（3×1G 内部 QEGPHY + 1×2.5G YT8821C）；`of_match` 仅 `brcm,bcm6856-xrdp-enet` / `brcm,bcm6856-xrdp` / `tianyi,tewa-1108v-xrdp`，源码/DT 中 **零处** 提及 6858/96858/Runner 版本判断。整颗芯片的 XRDP/BBH/UNIMAC/SGMII 地址布局与我们的 6858 完全不同（§4）。`[高]`
2. **架构路线差异是最大启示**：它**完全绕开**了我们卡住的 Broadcom stock RDP 栈（RRD ring0/3/4、feed16、QM q268→ring0 copy、vport/TCAM/ARL SA 学习、def_flow）。Runner Core 0 跑作者自写 clean-room 微码 `rnr_host_bridge.S`（RKX/GEN4 v41 汇编），把 **DSPTCHR Ingress PD → 64×16B BBH host ring → Linux 轮询/NAPI**，TX 走 64×16B host TX ring（或 32B legacy `BBH_TX_HDR`），SBPM 128B 块做 RX 缓冲，FPM DDR 2048B 池做 TX 零拷贝自动回收。**所以他们没有“feed ring 填不满/`fill=1/1395`”问题，也没有 SA 学习寄存器配置**——L2 桥接/转发全交 Linux，硬件快路径由独立 NATC 模块（可选）实现。`[高]`
3. **关键强证据（我们刚跑）**：用其 `PKG/bcm6856-rnr-offload/runner/rnr-asm.py disasm` 反汇编我仓 `port/xrdp/gen-src/rdp_subsystem/runner_fw_1.c` 的 8192 words（BE），前 30 行全部合法 `[PROVEN]` 指令（`jmp 0x0006`、`ld.w r1,[0x0ba4]`、`ctx_sleep 0x0000,0`、`rd_sr 0x800082` 等），rc=0。说明 **6858 Runner 与 6856 至少指令编码族一致**；但上下文布局/向量入口/环地址仍需板测。`[中/高]`
4. **真正可借用的东西**：
   - ① **设计范式**：薄 Linux 网卡 + 自写 Core 0 host-bridge 微码 + BBH 64 项 host ring + SBPM 异步回收 + FPM DDR 自动回收（可作为 M8 替代路线评估，省掉 stock fw 的 q268/feed/SA/TCAM 全部表）。
   - ② **小驱动代码可直接改写复用**：`bcm6856_mdio5.c`（Clause 22/45 + master mux，注册标准 `mii_bus`，是我们 PHY/link=0 根因排查的现成工具）、`bcm6856_sbpm.c`（alloc_chain/free_async 寄存器时序参考）、`bcm6856_xrdp_offload.h` 的 `ndo_setup_tc(TC_SETUP_FT/CLSFLOWER)` 接线方法（对应 M9 offload）、`rnr-asm.py`（可反汇编/汇编 6858 stock fw，用于分析）。
   - ③ **不能借**：UNIMAC（6858 无）、SGMIIPLUS2/QEGPHY/YT8821C/SerDes/BPCM 表、整个 `main.c` 寄存器和 XRDP 基址、`bcm6856_natc.c`（4465 行 NATC 引擎按 6856 地址+自写微码）。
5. **工作量估计**：
   - A. 只借 MDIO5 驱动查清 PHY/link=0（改基址/PHY 地址，1 个文件）：**0.5–1 人日**，价值高、风险低。
   - B. 把他们的 “host-bridge 微码 + BBH host ring + Linux 薄 netdev” 整套重定向到 6858（改写 `rnr_host_bridge.S` 的环/CNTXT/IRQ 地址、把 6856 UNIMAC/BBH 常量换成 6858 LPORT/XLMAC + `0x82d00000` BBH_TX/`0x82d02000` BBH_RX，配 4×EGPHY+1×XFI）：**8–15 人日 / 4–6 文件**，且必须先做 §7 实验 E1–E3 验证；`[中]`
   - C. 继续现有 stock fw 路线（ring3 已通）只借思路：SA 学习/feed 仍需自己解决，约 **3–6 人日**（不含 2.5G/XFI/PON）。`[中]`

---

## §1 仓库与许可

| 项 | 事实 | 证据 |
|---|---|---|
| 驱动位置 | `IW/target/linux/bcmbca/files-6.18/drivers/net/ethernet/broadcom/bcm6856_xrdp/` | `ls` |
| 挂载 patch | `IW/target/linux/bcmbca/patches-6.18/700-net-ethernet-broadcom-add-bcm6856-xrdp.patch`（21 行，仅向 `drivers/net/ethernet/broadcom/{Kconfig,Makefile}` 加 `source`/`obj-$(CONFIG_BCM6856_XRDP)`，**不含代码**） | 文件全文 |
| 许可 | 全部新增文件头 `SPDX-License-Identifier: GPL-2.0-or-later`；`kmod` 为 `MODULE_LICENSE("GPL")`；`PKG/LICENSE` 为 GPLv2 全文 | `head` 各文件 |
| 纯源码声明 | README/Kconfig 自述 zero proprietary binary blobs；Runner 微码是 `.S` 构建期由 `rnr-asm.py` 汇编成 `/lib/firmware/bcm6856/*.bin`（仍是“自写汇编固件”，非 Broadcom 二进制） | `IW/README.bcm685xx.md`、`PKG/bcm6856-rnr-offload/kmod/Makefile` |
| 微码文件 | `PKG/bcm6856-rnr-offload/runner/{rnr-asm.py(1452 行),rnr_worker.S,rnr_natc_fastpath.S,rnr_host_bridge.S(320 行)}` | `wc -l` |
| U-Boot 同源实现 | `UB/drivers/net/bcm685xx_eth.c`(380)+`bcm685xx_eth_hw.c`(1526)+`bcm685xx_eth_hw.h`(235)+`bcm685xx_xrdp_log.h`(297)，轮询 `DM_ETH`，TEWA 专用；U-Boot 只把 XRDP Core 0 留在运行态，**不加载** Runner 微码（host channel 的 DSPTCHR ingress 由 stock/ATF/上电留下？见 §7 E1） | `UB/drivers/net/*` |

---

## §2 驱动总览（文件/行数/入口/probe 流程）

**文件清单（`files-6.18/drivers/net/ethernet/broadcom/bcm6856_xrdp/`，共 9 个文件 5,848 行；无独立 `phy.c`/`offload.c`）**`[高]`

| 文件 | 行数 | 职责 |
|---|---|---|
| `bcm6856_xrdp_main.c` | 3161 | platform probe、UNIMAC 配置、MDIO/PHY、RX/TX、netdev_ops、offload 注册、debug |
| `bcm6856_xrdp.h` | 565 | 全部地址/寄存器常量、`priv`/`port` 结构 |
| `bcm6856_serdes.c` | 690 | BPCM 访问、SGMIIPLUS2 SerDes（0x82db2280）、YT8821C UTP 调优/fixup |
| `bcm6856_debug.c` | 585 | debugfs `/sys/kernel/debug/xrdp/*` + sysfs `/sys/kernel/bcm6856_rnr/*` |
| `bcm6856_sbpm.c` | 349 | SBPM 128B 链分配/异步释放、`bcm6856_bbh_rx_flush` |
| `bcm6856_mdio5.c` | 319 | MDIO5 控制器（C22/C45）+ master mux + `mii_bus` 注册 |
| `DT_BINDINGS.md` / `Kconfig` / `Makefile` | 146 / 20 / 13 | 绑定示例、`CONFIG_BCM6856_XRDP`（select PHYLIB/OF_MDIO/MDIO_DEVICE/FW_LOADER）、编译列表 |

**offload 接口**：`IW/target/linux/bcmbca/files-6.18/include/linux/bcm6856_xrdp_offload.h`（约 49 行）定义 `struct bcm6856_rnr_offload_ops{setup_tc,police_tx}`、`bcm6856_xrdp_register_offload/unregister`、`netdev_port_id`、`alloc_smac_idx`、`alloc_encap_idx`、`set_fastpath`、BPCM/pinmux helper、`set_dispatch_mask`、`set_tx_core`、`set_rx_dma_core`、`set_dpi_core`、pktgen、`sync_host_tx_cnt` 等 `EXPORT_SYMBOL_GPL`。`ndo_setup_tc`（`main.c:1802`）只收 `TC_SETUP_FT`/`TC_SETUP_CLSFLOWER`，转发给已注册模块；`TC_SETUP_FT` 的 `flow_block_cb` 实现在 `PKG/bcm6856-rnr-offload/kmod/bcm6856_natc.c`（`rnr_setup_tc_ft` 约 `:1177`，`module_init` `:4356` 注册）。

**probe 顺序（`main.c:2862-3050`）**：`of_parse` 7 个 `reg-names`（xrdp/bbh/sbpm-buf/bpcm/gpio/mdio5/mdio5-aux）→ `bcm6856_pinmux_init`（直接写 GPIO 0xff800500，**不走 pinctrl 框架**）→ 屏蔽 UBUS_SLV RX IRQ → `bcm6856_fpm_init`（可选 memory-region ≥32 MiB DDR FPM 池 + `BBH_TX_LAN` 自动回收）→ 判 Core 0：`RNR_CFG_GLOBAL_CTRL & 1` 则 attach U-Boot 遗留态，否则 `bcm6856_xrdp_load_rnr_fw`（`main.c:678→:434-680` 真正 `request_firmware("bcm6856/rnr_host_bridge.bin")`，写 RNR_INST[0] 并置 PSRAM_CFG=0x826、启动 Core 0；该 `.bin` 由 `PKG/bcm6856-rnr-offload/Makefile:55,87` 用 `rnr-asm.py asm` 汇编并安装到 `/lib/firmware/bcm6856/`；`DT_BINDINGS.md` §4 称“当前返回 -EOPNOTSUPP”已过时，实际 main.c 仅 `:1813/1820`（offload 未注册）与 `:2440` 返回 `-EOPNOTSUPP`）→ 同步 6 口 `BBH_TX_SEQ`/`HOST_TX_CNT` → `bcm6856_qegphy_power_init` → MDIO5 总线 + `of_phy` 探测 → `bcm6856_egphy_init`（MDIO 1..3）→ `bcm6856_sgmii_init`（MDIO 6）→ `alloc_netdev_dummy` + `netif_napi_add`（共享 NAPI）+ 可选 IRQ（GIC_SPI 128，失败回退 hrtimer）→ `bcm6856_register_ports`（为 4 口建独立 netdev）→ debugfs。

**DTS 要点（`IW/target/linux/bcmbca/dts/bcm6856-tianyi-tewa-1108v.dts`）**：`compatible = "tianyi,tewa-1108v", "brcm,bcm96856", "brcm,bcm6856", "brcm,bcmbca"`；`ethernet@82d00000` 7 个 reg 区（xrdp 0x82d00000/1M、bbh 0x82c00000/512K、sbpm 0x82600000/2M、bpcm 0xffb20100、gpio 0xff800500、mdio5 0xff802060、mdio5-aux 0xff85a068）；`mdio` 子节点 `brcm,bcm6856-mdio5` + `brcm,external-phy-mask`；4 个 `port@`：port@0/1/2（`gmii`，EGPHY 1/2/3）、port@5（`sgmii`，YT8821C addr7，`reset-gpios` GPIO23）；`rnr_offload` 节点、`rnr_workers`（排除 Core0）、`pon` 节点等。

---

## §3 关键机制逐项（他们实现 vs 我们现状/缺口）

| 机制 | crysister 实现（文件:行/函数） | 我们 6858 现状/缺口 | 可移植性 |
|---|---|---|---|
| XRDP/SBPM/FPM 初始化 | XRDP=0x82d00000；BBH=0x82c00000；SBPM regs 在 XRDP 偏移 0x099000（`bcm6856_xrdp.h:44,168`）；FPM 0x82a00000 Pool1/Pool2 在 `bcm6856_fpm_init`（`main.c:2756-2837`）| XRDP 块=0x82000000 size 0xe51000；BBH_TX=0x82d00000、BBH_RX=0x82d02000（`port/xrdp/analysis/clkgate-ag-addresses.md:18-38`）；FPM=0x82a00000 同址 | 常量全部不同，**不可直接编** |
| XRDP Core 0 / Runner fw | 不加载 Broadcom fw；attach U-Boot 遗留 Core0，或 `request_firmware` 自写 `rnr_host_bridge.bin`（loader `main.c:434-680` 可用；`PKG/.../Makefile:87` 安装）| stock 6858 多核 fw（`runner_fw_0..4.c`）已加载；ISA 反汇编验证族兼容（§0.3） | 思路可借；环/上下文/IRQ 需重写 |
| RX ring / feed | **无 feed ring**。Runner Thread0 `rx_entry`（`rnr_host_bridge.S:0x055`）从 DSPTCHR Ingress PD 取 `len/first_bn/rx_flow_id`，经 SRAM `0x400+flow*2` 查 `src_port`，写 16B BE 描述符到 **BBH RX ring 0x82c00800（64 项，回绕 mod 0x400）**，W1 非零最后写，写 UBUS_SLV_ITR(0x82d9808c) bit0 → GIC_SPI 128；满则 `io_cfg 0x2e02` 重试并归还 DSPTCHR credit（cmd 0x09/0x08）。驱动 `bcm6856_rx_poll`（`main.c:967`）hrtimer+NAPI（或 IRQ `main.c:949`）轮询该环，经 `sbpm_buf` 映射 memcpy 出包，`bcm6856_sbpm_free_async`（`sbpm.c:108`）流水线释放整链 | p152/p153：ring3=64 项、feed16 预填 2047/2048、`full/short=-18` 是 ring-full 语义（非 GBPM 耗尽，avail 30556/32768）；p140 的 `fill=1/1395` 仍未根治；q268→ring0 消费链冻结；无 SA 学习（仅 vport SA-miss trap，`M8-xrdp-data-plane.md` D1–D3） | **核心启示**：把 feed/refill 问题整个删除——由 Core0 微码直接写 64 项 host ring，Linux 只 poll；但需改写微码与环地址 |
| RX 缓冲回收 | SBPM 128B 块链（`sbpm.c`）：`alloc_chain` 逐块 `SBPM_BN_ALLOC_RPLY`，`free_async` 写 `SBPM_BN_FREE_WO_RPLY` + `bcm6856_sbpm_free_wait`；RX 描述符只带 `first_bn+len`，Linux 先读数据再异步释放 | 我们用 stock fw 的 `rdp_cpu_ring_get_packet` + `rdp_recycle_buf_to_feed`，与 GBPM/FPM 缓冲池耦合 | alloc/free 寄存器时序可作 6858 参考（需核对 SBPM 偏移） |
| TX | 双路径：① FPM DDR Pool2 2048B 零拷贝（`fpm_tx_ready`，`main.c:1412-`）写 16B host TX ring slot（0x82c00c00，64 项，W1 LAST 最后写 + doorbell `xrdp+4`，`xmit_more` 批量≤16）；② 回退 `bcm6856_sbpm_alloc_chain` + legacy 32B `BBH_TX_HDR`(BBH+0x50) + `BBH_TX_EGRESS=0x20+(port<<6)`（`main.c:1664-1741`）；hw 完成用每口 1 字节 `BBH_TX_SEQ`，不再分配 tx skb ring（skb 在 xmit 即释放） | 单口 `tx` 单例；`tx_frame` 限 60..512B；`desc.lan=1` 固定、`first_level_q=160+port`、`wan_flow_source_port=lport+1`；多口 TX 需按 port 参数化（`M8-nd1-design.md` §0） | “按 port_id 选 egress/doorbell+无 skb ring 完成模型”可参考；host TX ring 门铃需按 6858 UBUS_SLV 布局重定 |
| SA 学习 / ARL | **不做**：硬件无 L2 学习路径，所有入向帧由 DSPTCHR 交给 Core0→CPU；ARL 仅由独立 `rnr-offload` 模块的 L2 hash 微码在 M9+ 场景使用。未调 `rdd_*` / TCAM / def_flow / vport 表 | 缺 SA 学习；探针 `init_flow_vport` 只设 `sa/da_lookup_miss=TRAP`，ARL `valid=0/1024`；TCAM 规则未证实命中（`M8-xrdp-data-plane.md` D1/D2） | 若走 host-bridge 路线可绕过；若留 stock fw 则仍需自己补 |
| 多口 / vport | 每口独立 `net_device`（4 个），`port_id` 即 UNIMAC/BBH 索引（0,1,2,5），无 DSA/switchdev；DTS `port@` 的 `reg` 直接是 `port_id`；RX `src_port` 仅用于统计，**分发靠 4 口各自 netdev 的 ring/TX 路径**（共享一个 host RX ring 时用 `src_port` 在 NAPI 里分给对应 netdev，或各自 ring；`bcm6856_register_ports` `main.c:2660`） | 我们：`XRDP_LPORT_PORT_NUM=4`（lport0..3/vport1..4）；ND1 设计为每 lport 一个单队列 `m3lanN` netdev + 共享 ring3 NAPI；port4(XFI 2.5G) 未 bringup | 每口 netdev + 共享 NAPI 架构与 ND1 一致，可直接印证 ND1；`port_id` 语义需改 lport/vport |
| TCAM/def_flow/vport | 不使用；Runner Core 1..7 的 NATC/CNPL/hash 由 `bcm6856_natc.c` 通过 `ndo_setup_tc` 驱动，Core0 不碰 QM 分类表 | 探针已有 vport/def_flow/TCAM 写表函数（stage3 写 5 flow + default flow + TCAM trap），这是 stock fw 路线特有 | 两套架构二选一，不可混用 |
| PHY / MDIO5 | `bcm6856_mdio5.c` 标准 `mii_bus`：master0/1 由 `reg 0xff85a068` 选择（`brcm,external-phy-mask`），C22/C45 读写（`:29-176`）；内部 EGPHY 用 `genphy` + `bcm6856_egphy_init` 调 RDB；`bcm6856_serdes.c` 管 SGMIIPLUS2(mdio6) 与 YT8821C(mdio7) fixup；`bcm6856_qegphy_power_init`(`:216`) 写 `QEGPHY_CTRL=0x82db2208` | p153：异步 watcher 0.6s 内 `EGPHY addr2 Link Up`，`LINKCFG rc=0 1000/full/pause`，p117–p138 固定 poll 全 link=0；PHY 驱动注册/`phy_bringup` 仍待修（`M8-netdev-phy.md`） | **MDIO5 驱动最值得试**（需验证 6858 MDIO5 基址/位定义是否同）；EGPHY RDB 调优值/2.5G YT8821C 不可直接用 |
| 2.5G / SFP / PON | 2.5G：SGMIIPLUS2+YT8821C 经 `phy-mode="sgmii"`/`2500base-x`；PON 独立 `bcm6856-pon`（0x82db2000 + BOSA I2C）；无 SFP 框架、无 6858 XFI/BCM54991L | 6858 port4 是外部 BCM54991L XFI(2.5G/5G)，`port/enet` 有 `phy_drv_ext3.c`/`bcm54991_b0_firmware.h`；XRDP 路线无实现；PON 不在 M8 | 不适用 |
| netdev_ops / NAPI / 队列 | `ndo_open/stop/start_xmit/set_mac_address/change_mtu/get_stats64/set_features/do_ioctl/ndo_setup_tc`；共享 `napi_dev` dummy + 单 NAPI；每口单 TX 队列（`classify_tx_queue` 只做 C1 快路径判定）；`NETIF_F_IP_CSUM|RXCSUM`（`CHECKSUM_COMPLETE`）；无 TSO/GSO/SG | `xrdp_m3_netdev.c`（ND1 探针）为每 lport 单队列 + 共享 NAPI + `m3lanN`；p152/p153 数据面在 ring3 已通 | ops 集合与 ND1 基本对齐，可互相对照 |
| CPM/RCU/UTOPIA | 未用（无 CPM/RCU/UTOPIA API） | 6858 侧 `port/xrdp` stock 栈有 RDP 子系统，但无 CPM/RCU 依赖 | — |

---

## §4 芯片兼容性判断（证据）

1. **命名/匹配**：驱动、Kconfig、DTS 全部只写 `BCM6856`/`BCM68560_B1`、`bcm6856`、`tianyi,tewa-1108v`；全目录检索 `6858|96858|68560` 仅出现在注释/Kconfig/DT 头（`bcm6856_xrdp.h:5`、`Kconfig:10`、`tewa-1108v.dts:3`），**无任何芯片 ID 分支/兼容串**。`[高]`
2. **地址布局（决定性差异）**：

| 块 | 6856（其驱动 `bcm6856_xrdp.h:39-60,136-266`） | 6858（我方文档/实测） |
|---|---|---|
| 总 XRDP 窗口 | `0x82d00000` / 1 MiB | `0x82000000` / `0xe51000`（`clkgate-ag-addresses.md:18-25`，boot log `p100-m3-start.txt:21`） |
| BBH host rings | `0x82c00000`（TX_HDR+0x50、RX_RING+0x800、TX_RING+0xc00、ENCAP+0x80、UBUS_SLV_ITR 隐含 0x82d9808c） | `BBH_TX 0x82d00000`、`BBH_RX 0x82d02000`（`clkgate-ag-addresses.md:37-38`，`XRDP_BBH_TX_AG.c:6421`、`XRDP_BBH_RX_AG.c:6345`） |
| Runner regs / inst / ctx | 0x82d00000（RNR_REGS 偏移 0）/ 0x82c10000 / 0x82c18000 / RNR_MEM 0x82c00000 | RNR_QUAD `0x82288000`（4×1M，`clkgate-ag-addresses.md:40`）；RNR core1 image 在 `0x8224....`（`xrdp_m3_probe_main.c:276` 注释） |
| UNIMAC / QEGPHY / SGMIIPLUS2 | 0x82da0000 / 0x82db2208 / 0x82db2284 | **6858 无 UNIMAC/GMAC**（`port/enet/UNIMAC-FEASIBILITY.md` §0，`compat_shims.c:130`）；数据路为 `LPORT/XLMAC(0x80138000) → XRDP XLIF → BBH → QM → Runner → CPU ring`；无 QEGPHY/SGMIIPLUS2 表 |
| QM / FPM / PSRAM(SBPM buf) | 0x82100000 / 0x82a00000 / 0x82600000 | **同址**（QM `xrdp_m3_probe_main.c:6607`；PSRAM `:8225`；FPM 0x82a00000） |
| BPCM / GPIO / MDIO5 / MDIO5-aux | 0xffb20100 / 0xff800500 / 0xff802060 / 0xff85a068 | 我仓 6858 源码中**未搜到** `0xff802060`/`0xff85a068`（`port/xrdp`、`port/support`、`docs/plans` 无原始证据；`M8-crysister-ecosystem.md:65` 仅转述 crysister 值）；6858 PERF 块=0xff800000，MDIO5 是否同偏移 **UNKNOWN**，需 E2 实测 |

3. **芯片家族关系**：QM/FPM/PSRAM/BPCM/GPIO 同址说明二者是同一代 Brahma-B53/685xx 平台演化；但 6856 用 UNIMAC+Cygna 式 XRDP 外设映射（0x82d00000），6858 是 XRDP 集成度更高的 SoC（0x82000000 含 Runner/BBH 在 0x82d0xxxx，LPORT/XLMAC 在 0x8013xxxx），**XRDP 外设布局、MAC、PHY、2.5G SerDes 全不同**。6858 板（BGW320-505）还有 BCM54991L XFI 2.5G 外挂，与 TEWA 的 YT8821C 完全不同。
4. **Runner ISA**：6858 `runner_fw_1` 前 30 条被 `rnr-asm.py` 全部解码为合法 GEN4 指令（§0.3），说明 **至少指令编码/汇编器可通用**；但这只证明解码，不证明 `RNR_CNTXT` 96B 布局、`RNR_REGS` 偏移（6858 在 0x82288000 的 QUAD 结构）、`CFG_PSRAM_CFG=0x44/0x826`、`rnr_host_bridge` 的 `bb_msg/dsp` 指令与 6858 硬件队列一致。`[中]`
5. **结论**：驱动**不能**直接编进 6858 或靠改 compat 串跑起来；要么重写寄存器层（A 路线），要么继续 stock fw 路线并只借代码片段。

---

## §5 可移植清单（具体文件:行号/函数/参数/改法）

**P1（推荐先做，0.5–1 人日）MDIO5 `mii_bus` 驱动移植／对拍**
- 取 `IW/.../bcm6856_mdio5.c:29-176`（`bcm6856_mdio5_configure`、`_wait`、`_cmd`、`read/write_c22/c45`）与 `bcm6856_xrdp.h:46-49`（`MDIO5=0xff802060`, `AUX=0xff85a068`）、`BCM6856_MDIO_*` 位定义（`xrdp.h` 中 MDIO 段）。改法：把基址/aux 作为 module_param 或 DT reg，先对 6858 读 EGPHY addr 2/3/4 的 reg0/1/2/3/9/10，并与 vendor `bus_drv_6858`（p153 异步 watcher 已成功 `EGPHY addr2 Link Up`）对拍，确认是否与 6858 寄存器布局一致、`mdio master select`（aux）是否存在于 0xff85a068。若一致，用它替换/对照 `port/drivers/phys/bus_drv_6858.c`，定位 p117–p138 link=0 根因。
- 风险：若 6858 MDIO5 位定义不同，先读 0xff802060 与 0xff800000 窗口做寄存器探测（只读，见 E2）。

**P2（可选，0.5 人日）SBPM 时序参考**
- 读 `IW/.../bcm6856_sbpm.c:21-135`（`alloc_single`/`alloc_chain`/`free_wait`/`free_async`）与我们 `port/xrdp/gen-src/rdp_subsystem/rdp_cpu_ring.c` 的 feed/GBPM 分配对比，核对 SBPM 在 6858 的寄存器偏移（6856 在 XRDP+0x99000；6858 需先用 E2 验证）。用于排查 `fill=1/1395` 的“首次 alloc 失败即 break”是否同因（GBPM pool 初始化 vs SBPM 寄存器/BAC）。

**P3（M9+，设计参考）`ndo_setup_tc(TC_SETUP_FT)` offload 接线**
- 读 `IW/.../bcm6856_xrdp_main.c:1802-1882`（`ndo_setup_tc` + `register/unregister_offload`）、`PKG/bcm6856-rnr-offload/kmod/bcm6856_natc.c:1177-1300,4356` 的 `TC_SETUP_FT`/`flow_block_cb` 写法，以及 `include/linux/bcm6856_xrdp_offload.h`。可直接套到我们的 `xrdp_m3_netdev.c`（`ndo_setup_tc` 占位）与未来 `m3lanN` 上；但 NATC 引擎/微码（0x82e50000 等）不可搬。

**P4（替代架构，8–15 人日）重写 host-bridge 到 6858**
需要改的点（均 `[中]`，以 E1–E3 为前提）：
1. `rnr_host_bridge.S`：向量表重启址（按 6858 RNR core0 镜像/入口，确认是 `0x8224....` 还是 `0x82c1....`）、`RNR_CNTXT` 基址/步长（6856=0x82c18000/0x60）、`RNR_MEM0` 基址 0x82c00000、RX/TX ring 改到 6858 BBH host 地址（或继续用 0x82c00xxx 若 6858 该地址是 SRAM）、`RX_IRQ_ENABLE`/`ITR` 改 UBUS_SLV ITR 地址、`src_port` 语义改 lport（0..3），`rx_flow` 固定 0x400 可保留；L2 分发给 4×netdev。
2. `bcm6856_xrdp_main.c` 的 XRDP/BBH 基址与 `bcm6856_xrdp.h`：全换 6858 地址；UNIMAC 段（`main.c:314-410` 等）**整段删除**，改 `mac_dev_add/mac_driver_init/mac_dev_init/eee_set/mtu_set/enable` 的 LPORT/XLMAC（我方 p153 已通的 `xrdp_m3_lport_bringup` 调用）；TX `BBH_TX_Egress`/`BBH_TX_LAN`/`BBH_TX_DDR` 改 6858 BBH_TX 寄存器（须先 dump `0x82d00000` 布局）。
3. PHY/2.5G：`bcm6856_qegphy_power_init`/`bcm6856_egphy_init`/`bcm6856_sgmii_*`/YT8821C 全删；EGPHY 用 6858 的 `phy_drv_6858_egphy.c`/`phy_bp_parsing_6858.c`（若走标准 phylib 则需补 PHY driver，见 `M8-netdev-phy.md`）；port4 XFI 不做。
4. 设备树：照 `IW/.../bcm6856-tianyi-tewa-1108v.dts` 模板写 BGW320 DTS 节点（XRDP 7 reg 改 6858 值、mdio5 待 E2、ports=4 lport）。
5. 若采用，则**不需要** stock RRD 栈、ring3、feed16、q268、SA/TCAM/def_flow；`xrdp_m3_probe_main.c` 保留做对照/回退。

**P5（小工具）**：`rnr-asm.py`（1452 行，clean-room GEN4 v41 汇编/反汇编）可拿来做 6858 stock fw 反汇编分析（本次已成功）；`debug.c` 的 debugfs 字段布局可参考做 6858 运行时观测。

---

## §6 风险与许可证

- **GPL**：驱动与 rnr-offload 全为 GPL-2.0-or-later（`MODULE_LICENSE("GPL")`）。我们若直接复制、改写其源码进 `port/xrdp`/ImmortalWrt，**衍生文件必须保持 GPL-2.0-or-later 并随二进制提供源码**；当前仓库若存在非 GPL 分发计划需先确认（用户侧自用固件通常无碍，对外再分发需履行 GPL）。只借“思路/算法描述”重写可降低风险，但 `mii_bus` 时序/寄存器表这类事实性常量仍需重写注释与结构。另其 `rnr-natc` 的 `rnr.uc` 硬编码 `/lib/modules/6.18.64/nft_tproxy.ko`（生态文档 §2.1），版本不同会断，不要带过来。
- **芯片差异**：6856↔6858 XRDP/BBH/UNIMAC/SGMII/RNR 基址完全不同（§4 表），盲改常量会写坏未映射 MMIO（可能锁死 UBUS/XRDP，需冷启恢复）；所有写操作必须在确认基址后再做。
- **微码风险**：`rnr_host_bridge.S` 的 `bb_msg/io_cfg` 突发指令、DSPTCHR credit 协议（cmd 0x09/0x08）、`ctx_sleep`、`AGU 2-cycle hazard` 是对 6856 GEN4 的精确假设；6858 Runner 版本/上下文/调度器可能不同（我们只证明了指令解码，不证语义）。
- **2.5G / SerDes / PON**：TEWA 的 SGMIIPLUS2+YT8821C 与 BGW320 的 BCM54991L XFI（port4, phy 0x1e）不同；TEWA 无 SFP/PON 框架（PON 是独立 `bcm6856-pon`，强依赖 6856 PON MAC，M8 排除）。
- **版权/署名**：其代码为社区作者所写（仓库无 `Signed-off-by` 声明，LICENSE GPLv2）；复制片段需保留版权/SPDX 与出处（`docs/plans/M8-crysister-xrdp.md` 记录源目录）。
- **他们未验证 6858**：所有 2.5G/3×1G “live verified” 均为 68560_B1 自述，未在 6858 上跑过。

---

## §7 未知与验证实验（建议顺序，均不改板级持久状态）

- **E1（静态，0 分钟）**：确认 6858 `RNR_QUAD`/core0 镜像布局与 `rnr_host_bridge.S` 的 `RNR_*` 常量是否可映射：读 `port/xrdp/gen-src/rdp_subsystem/XRDP_RNR_QUAD_AG.c`、`rdp_drv_rnr.c` 的 core 寄存器基址/context 偏移，对照 `main.c:120-133`、`rnr_host_bridge.S:29-40`。产出：一张 6858↔6856 地址对照表。
- **E2（板端只读，1 次冷启）**：用现成 `port/xrdp` 探针或最小只读模块 dump 6858 `0xff802060`(+0x10)、`0xff85a068`、`0xff800500`、`0x82d00000`(BBH_TX) 0x800 字节、`0x82d02000`(BBH_RX) 0x800 字节、`0x82288000`(RNR_QUAD) 0x600，与 crysister 6856 寄存器复位值/字段比对；**只读**，不写。验证 §4 表与 MDIO5 兼容性。
- **E3（板端，1 次冷启，高风险）**：若 E1/E2 显示 6858 Runner regs/BBH host ring 与 6856 同构，先在现有 stock fw 已运行的状态下只读检查 `BBH_RX` 环是否可被 Core0 写入（不加载自写 fw）；再评估用 `request_firmware` 加载改写版 `rnr_host_bridge.bin` 的最小实验（需能回滚，记住不写 flash 只内存加载）。若 E2 显示寄存器不同构，A 路线降级为“只借设计，不借微码”，转回 stock fw 路线（B 路线）补 SA/feed。
- **E4（板端，1 次冷启）**：MDIO5 驱动对拍：加载移植后的 `mii_bus` 只读，读 EGPHY addr2/3/4 reg0/1/2/3/9/10，与 p153 的 vendor async watcher 结果（addr2 link up, 1000/full/pause）比对，确认 6858 MDIO5 控制器是否与 6856 相同。
- **E5（静态/后续）**：对比 `xrdp_m3_netdev.c`（ND1）与 crysister `main.c:1802-1882,` netdev_ops、`register_ports`（`:2660`）的 ops/NAPI/每口 netdev 结构，输出 ND1 的修正清单（如 `ndo_setup_tc`、`NETIF_F_*`、MTU 上限 1522 vs 6856 2047）。
