# M8 硬件加速调研：crysister 6856 rnr-offload / NATC 与 6858 参考价值

> 工况：只读调研（未上板、未改代码、未构建、未 commit）。日期：2026-12-31。
> 范围：`vendor/crysister/bcm685xx-packages/bcm6856-rnr-offload/`、`vendor/ref/crysister-bcm685xx/bcm6856_xrdp/`、`port/xrdp/gen-src/`（6858 stock host）、`vendor/broadcom-sdk/`（6858 SDK 头/API）、`docs/plans/M8-*.md`、`docs/plans/M9-*.md`。
> 标记：**[已确认]** = 源码/文档/既有板测日志直接给出；**[推断]** = 由证据推理，未在本轮实测。
> 背景：M8（BCM6858 / Linux 6.18.69，p201 已通）当前所有流量走 CPU host ring（`xrdp_m3_netdev` + `netif_rx`/`netif_receive_skb`），尚无硬件 flow offload；目标评估“做硬件加速”的可行路线。

---

## 0. 结论摘要

1. **crysister 的 6856“硬件加速”= 自研 6856 微码 + GPL-2.0 主机驱动** **[已确认]**。数据面由 Runner Core0 的 `rnr_natc_fastpath` 微码完成：L2/802.1Q/PPPoE 解析 → TCAM 分类 → **NATC 查表** → NAT/TTL/校验和/L2 改写 → 直接推给 Core1 经 `BBH_TX` 发送，**绕过 ARM64 host ring**；主机驱动 `bcm6856_natc.c` 只做 NATC 表/引擎配置、把 Linux nftables flowtable 的 `TC_SETUP_FT` 规则翻译成 NATC 表项、读回计数器/aging。
2. **6858 stock 已具备同一套 NATC 硬件与主机 API，且 M8 现启动链已使能 NATC** **[已确认]**：
   - `data_path_init()` 已调用 `natc_init()`（`data_path_init.c:2517-2518`），设置 `natc_enable=1`、`ddr_enable=1`、chrc32-high、2 张 16B-key / 80B-total 的 32k 项 DDR 表（`tuple_lkp_ds_tbl` / `tuple_lkp_us_tbl`，`data_path_init.c:1673-1772`）；M8 stage3 实测走 `data_path_init(&ctx.dpi)`（`xrdp_m3_probe_main.c:10956`）。
   - 6858 NATC 基址 `0x834A0000`（`6858_map_part.h:172-173`，6856 为 `0x82e50000`）。
   - stock host 已有完整 flow API：`rdpa_ip_class_attr_flow_add/delete`（`rdpa_ip_class_ex.c:377,266`）、`rdd_ip_flow_add/find/counters_get`（`rdd_natc_lkp.c:309,411,510`）、`drv_natc_init`（`rdp_drv_natc.c:700-757`）、`rdd_ip_class_result_entry_compose`（`rdd_ip_class.c:132-235`，64B flow-cache context 含 `nat_ip`/`nat_port`/checksum delta/**L2 header 模板**/`physical_egress_port`/`tx_flow`/`queue`/WLAN metadata）；且 `port/xrdp/gen-src/objects.mk` 已把这些目标编进 M8 内核闭包 **[已确认]**。
   - stock 微码 `fw_4`（加载到 core 4..15）内含 **3× `natc_lkp.sync` + 1× `tcam_lkp.sync`**，指令编码与 crysister `rnr-asm.py` 的 GEN4 编码一致；`fw_0..3`（core 0..3）无 NATC/TCAM lookup 指令 **[已确认：反汇编字节]**。
   - M8 已有 `ffc` 参数在 `data_path_init` 后写 core 4..15 `SYS_CONF` byte4 bit7（`full_flow_cache_mode`，`xrdp_m3_probe_main.c:269-271,10766-10790`），与 stock `rdd_full_flow_cache_cfg(1)` 对应 **[已确认：代码路径；stock 函数实现未在 gen-src]**。
3. **判断（Q3）**：6856→6858 **不必先自研微码**。6858 stock fw + stock host API 已覆盖 NATC 查表、flow cache context（含 L2 改写、NAT、egress port/queue/tx_flow、WiFi metadata）与 host 配表；但是 **stock `fw_4` 的 `natc_lkp` 是否真正驱动“改写后直发 BBH_TX 绕过 CPU”** 在现有源码/日志中**无直接证据**（[推断] 高度可能，依据 `rdd_ip_class_result_entry_compose` 生成完整的 `flow_cache_context` + `fw_4` 含 natc_lkp + `ffc` 在 core4..15）。这决定路线 B 的成本，必须先做只读/单参数实验确认。（**2026-12-31 下午更新**：已通过 `fw_4` 反汇编与 p208 板测定 `ffc`/NATC 查表路径，并证实 stock `fw_4` 能命中 host 写入的 6858 格式表项；但命中后仍以 reason 56 上报 CPU，详见 §5。）
4. **推荐路线（Q4）**：
   - **路线 A（先做，最小闭环）**：**L2 硬件桥接（ARL FWD）+ Linux bridge 慢路径**。M8 已有板测：p179e `arl_learn=1` 从 CPU trap 帧学习 2 条；p188d2 静态 host SA(idx696)+ 精确组播 DA(idx372) → `valid=2/1024`，SSDP 突发 0 条 RX#（**已命中 FWD、不进 CPU**）(`docs/plans/M8-WRAPUP.md:14,30`)。补上“bridge 已知单播/组播的 ARL 安装 + trap 帧学习/回收”即可让已学习 L2 流硬件转发，不需要新微码、不需要新内核配置，风险最低、可先用现有工具板测。
   - **路线 B（中期，推荐并行做离线准备 + 一次只读/开关实验）**：**验证并复用 stock 6858 flow cache/NATC**。先以 `ffc=1`（+ 现有 `natc_init`）观察 NATC 计数器和包路径是否出现“绕过 host ring”；若 stock fw_4 完成 NAT 改写直发，则只需在 M8 写 host 侧桥接（nft flowtable `TC_SETUP_FT` → `rdd_ip_flow`/NATC 表项/`flow_cache_context`），**不写 6858 微码**。
   - **路线 C（不建议在 M8 当期做）**：自研 6858 fastpath/worker 微码（移植 crysister `rnr_natc_fastpath.S`）。差异大（NATC/端口/多核/PON↔AE/RX·TX 描述符/BBH_TX 布局），估算 4–8 周含板测 **[推断]**，且可能与 M8 保留的 stock fw0/1/2 冲突。
5. **接线复用（Q5）**：`bcm6856_natc.c` 的 `TC_SETUP_FT`/`flow_block_cb`/`flow_cls_offload` 接线是内核标准接口，**与 6856 硬件无关**，可直接借鉴到 M8 `xrdp_m3_netdev.c`（当前缺 `.ndo_setup_tc`，`xrdp_m3_netdev.c:368-375`）。M8 现有 `.config` 已满足：`NF_TABLES=m`、`NF_CONNTRACK=m`、`NF_FLOW_TABLE=m`、`NFT_FLOW_OFFLOAD=m`、`NETFILTER_INGRESS=y`、`NET_SWITCHDEV=y`；**不需要** `CONFIG_NET_TC_SKB_EXT`（那属于 OVS/tc recirculation，依赖 `NET_CLS_ACT`，crysister 驱动并未使用 `skb_ext`），也不需要 `NET_CLS_FLOWER`。许可：crysister 全链 **GPL-2.0-or-later**（`bcm6856_natc.c:1`、`:6855`、Makefile `:8-9`），与 M8 `port/xrdp`（GPL-2.0）兼容；复用需保留 SPDX/版权声明并履行源码义务，建议独立 GPL 模块、勿与 Broadcom 专有 blob 混链。

---

## 1. crysister rnr-offload / NATC 架构（Q1）

### 1.1 组件总览 [已确认]

| 层 | 文件 | 作用 |
|---|---|---|
| 用户态运维 | `vendor/crysister/bcm685xx-packages/bcm6856-rnr-offload/files/usr/share/ucode/bcm6856/rnr.uc`（2903 行） | sysfs/debugfs 前端：`apply()`、core role、feature、NATC/TCAM/HASH/CNPL/QoS/tcam 的 status/selftest |
| CLI / init | `files/usr/sbin/bcm6856-rnr-ctl`、`files/etc/init.d/bcm6856-rnr`、`files/etc/config/bcm6856_rnr` | 启动时 `bcm6856-bob-init --boot` + `bcm6856-rnr-ctl apply`；停止时 `core_ctrl role idle` 并关 `offload_enabled` |
| 内核驱动（NATC/offload） | `kmod/bcm6856_natc.c`（6855 行）、`bcm6856_natc.h`（780 行） | NATC/TCAM/HASH/CNPL/QM/FPM/SBPM/RNR 寄存器与表；`TC_SETUP_FT`→NATC 表项；sysfs/debugfs 计数 |
| 内核驱动（netdev + offload ops） | `vendor/ref/crysister-bcm685xx/bcm6856_xrdp/bcm6856_xrdp_main.c` | `bcm6856_xrdp` netdev（`ndo_setup_tc`）、`bcm6856_xrdp_register_offload` 桥 |
| 微码 | `runner/rnr_host_bridge.S`、`rnr_natc_fastpath.S`、`rnr_worker.S` + `rnr-asm.py` | 见 §1.5 |

> 注：本机 `vendor/ref/crysister-bcm685xx/` 仅有 `bcm6856_xrdp/` 8 个文件 + rnr 包的精简镜像；`vendor/crysister/bcm685xx-packages/` 无 `bcm6856-xrdp` 包（xrdp driver 主体在 ref 与 immortalwrt patch 中）。

### 1.2 nftables flowtable offload 链路 [已确认]

```
nft flowtable（首包走 Linux 协议栈）
  └─ nf_flow_table_offload_setup()            linux-6.18.69/net/netfilter/nf_flow_table_offload.c:1256-1262
       └─ nf_flow_table_offload_cmd()         :1232-1243
            └─ dev->netdev_ops->ndo_setup_tc(dev, TC_SETUP_FT, bo)   :1243
                 （bo->binder_type = FLOW_BLOCK_BINDER_TYPE_CLSACT_INGRESS，:1200）
  └─ bcm6856_ndo_setup_tc()                   bcm6856_xrdp_main.c:1802-1838
       │ 仅接受 TC_SETUP_FT / TC_SETUP_CLSFLOWER，经 bcm6856_offload_ops 回调
       │ （bcm6856_xrdp_register_offload :1852-1870，EXPORT_SYMBOL_GPL）
       └─ bcm6856_rnr_setup_tc(ndev, port_id, type, type_data)   bcm6856_natc.c:1948-1968
            ├─ TC_SETUP_CLSFLOWER → bcm6856_rnr_setup_tc_ft()     :1838-1874
            │     f->command: FLOW_CLS_REPLACE → bcm6856_flow_replace()
            │                 FLOW_CLS_DESTROY → bcm6856_flow_destroy()
            │                 FLOW_CLS_STATS   → bcm6856_flow_stats()
            └─ TC_SETUP_FT        → bcm6856_setup_tc_block()      :1888-1946
                  BIND:   flow_block_cb_lookup/alloc, flow_block_cb_incref/add
                  UNBIND: flow_block_cb_decref/remove
```

- 驱动注册顺序：probe 末尾 `bcm6856_xrdp_register_offload(&bcm6856_natc_offload_ops)`（`bcm6856_natc.c:6699`；ops 定义 `:2353-2357`：`.setup_tc = bcm6856_rnr_setup_tc`）；卸载 `:6777`。`bcm6856_setup_tc_block` 要求 `f->binder_type == FLOW_BLOCK_BINDER_TYPE_CLSACT_INGRESS`（`:1888` 起）；`bcm6856_tc_block_cb` 先 `tc_can_offload(ndev)`（`include/net/pkt_cls.h:705-708`，要求 `NETIF_F_HW_TC`）再分派（`:1876`）[已确认：代码；`NETIF_F_HW_TC` 何时置位未在本轮核实]。
- **flow → 硬件表项编译**（`bcm6856_flow_replace`，`bcm6856_natc.c:1362` 起）：
  - key：`bcm6856_flow_build_key`（`:921`）依次读 `flow_rule_match_*`：BASIC（`:935,1031`）、META（`:939-944`，ingress_ifindex/ingress_port）、TCP（`:966-969`）、VLAN（`:976-979`）、PPPOE（`:999-1002`）、CONTROL（`:1016-1019`，ip_proto）、PORTS（`:1040-1045`）、IPV4_ADDRS（`:1062-1065`）、IPV6_ADDRS（`:1093-1099`）→ 组 16B（IPv4/表0）或 32B（IPv6/表1）key。
  - actions：`flow_action_for_each`（`:1409`）：
    - `FLOW_ACTION_REDIRECT`（`:1413`）→ `bcm6856_resolve_egress_port` 得 `egress_port`；
    - `FLOW_ACTION_VLAN_PUSH`（`:1455`）/`VLAN_POP`（`:1466`）→ res VLAN 标志（需 `FEAT_VLAN_REWRITE`）；
    - `FLOW_ACTION_PPPOE_PUSH`（`:1474`）→ res PPPoE SID（需 `FEAT_PPPOE_OFFLOAD`）；
    - `FLOW_ACTION_MANGLE`（`:1483`）→ ETH src/dst（重写 SMAC/DMAC）、IPv4 saddr/daddr（NAT SNAT/DNAT IP）、TTL set/dec（`NAT_TTL_SET` + `RES_TTL_DEC`）、TCP/UDP sport/dport；`FLOW_ACTION_ADD`（`:1606`）、`PRIORITY`（`:1621`）、`CSUM`（`:1622`）；
    - `FLOW_ACTION_HW_STATS_DELAYED` 统计标记（`:1813,1834`）。
  - 下发：`bcm6856_flow_build_key` 后 `bcm6856_natc_add_cookie`（调用点 `:1722`）→ `bcm6856_natc_add`（`:563` 起）写 NATC 引擎 CMD（lookup/add/del，`bcm6856_natc_submit_cmd` `:149`）；流表在驱动内用 rhashtable（cookie）保存，`flow_destroy`（`:1752`）在删除前先 `bcm6856_natc_lookup_stats` 读回最终 HW 计数并 `bcm6856_flow_account_netdevs`，再 `rhashtable_remove_fast` + `bcm6856_natc_del_cookie`（`:664`）/`bcm6856_natc_del`（`:715`）。
  - 硬件计数：`bcm6856_flow_stats`（`:1794`）；每表计数在 `NATC_CTRS`（`natc.h:217-221`），经 `NATC_ENG_CMD_STATUS.CACHE_FLUSH`（`natc.h:198`）取 28-bit 包/36-bit 字节计数（`bcm6856_natc.c:9-10` 头注）[已确认]。
- 内核侧 `flow_block_cb` 符号：`net/core/flow_offload.c:261,278,337,356,375,541`；声明 `include/net/flow_offload.h:629,671,692,721`；`flow_offload.o` 属 `net/core/Makefile:15` 的 `obj-y`（恒编入，不依赖额外 Kconfig）[已确认]。

### 1.3 硬件表 / 引擎（`bcm6856_natc.h`）[已确认]

| 块 | 基址 / 大小 | 结构/用途 | 头文件证据 |
|---|---|---|---|
| TCAM | `0x82e00000` / `0x5000` | 512×256b 分类（fastpath `fp_tcam_classify`，返回 drop/slow/verdict；DSCP 重写） | `natc.h:111-112`；`rnr.uc:2030-2249`；`rnr_natc_fastpath.S:515-524` |
| HASH | `0x82e20000` / `0x20000` | 2,112 项片上 L2 FDB（2,048 RAM + 64 CAM），worker Role4 学习 | `natc.h:113-114,385`；`rnr_worker.S:2587` |
| CNPL | `0x82e48000` / `0x5000` | 12 KiB SRAM + 96 个双桶 QoS policer；worker Role1 `tx_qos` 用 trTCM | `natc.h:115-116,336`；`rnr_worker.S:1-29,346` |
| NATC | `0x82e50000` / `0x1000` | 4 engines（`0x82e50010/0xb0/0x150/0x1f0`，stride 0xa0）、8 表（`CFG` `0x82e50290` 步长 0x10、`CTRS` `0x82e50310` 步长 0x14）、1024-entry cache；表0=16B key+32B res（8K 项/8 bins），表1=32B key+32B res（8K 项/4 bins） | `natc.h:117-118,123-132,181-233`；`natc.c:114-146,205-443` |
| QM/FPM/SBPM | `0x82100000`/`0x82a00000`/`0x82d99000` | 队列管理/空闲包缓冲/SBPM（`FPM_BASE` 等） | Makefile `:21-25`；`natc.h:110` |
| RNR | `0x82d00000..0x82d07000` | Runner core 0..7 profiling 窗口；Core0 fastpath/host_bridge 在此 | Makefile `:21-25` |
| SRAM 映射（fastpath 自用） | XRDP SRAM | `RX_FLOW_TABLE` 0x400（512×2B：0..255 WAN flow、256..261 LAN）；`ENCAP_TBL` 0x80（16×4B `(vlan_id<<16)|pppoe_sid`）；`FP_NATC_IN` 0x2c0、`FP_NATC_OUT` 0x2f0；`FP_TCAM_KEY` 0x1180/`RES` 0x11c0；`FP_FREE_RING` 0x320；Host RX/TX ring 0x800/0xc00 | `rnr_natc_fastpath.S:16-67,69-140` |

注意：**crysister 没有 6858 意义上的独立 `flow2port` 表**。6856 fastpath 的“flow→端口/封装”由 `RX_FLOW_TABLE`（RX flow id → src_port）与 `ENCAP_TBL`/`PON_ENCAP_MAP` 完成；**TX 出口**由 NATC 表项 `egress_port`（0..5，WAN=6 走 `fp_tx_emit_direct`/`PON_TX`）决定。`flow2port`（与 `store-forward`/`US_TM`/`BBH_TX[8]`）是 6858 stock TX 路径的机制，M8 p201 已实测：`US flow0→tc0→US queue→US basic sched(bbh=8)→BBH_TX[8] flow2port(0)→EPN/LIF/XIF`（`docs/plans/M8-WRAPUP.md:25`）。

### 1.4 `rnr.uc` 与运维层 [已确认]

- `rnr.uc:6-15` 打开 `/sys/kernel/bcm6856_rnr`, `/sys/kernel/bcm6856_xrdp`, `/sys/kernel/bcm6856_sys`, `/sys/kernel/bcm6856_pon`, `/sys/kernel/debug/bcm6856_rnr`, `/sys/kernel/debug/xrdp`。
- `rnr.uc:20-28` 绑定核角色表：`'1':tx_qos_engine,'2':l7_dpi,'3':rx_dma_engine,'4':hash_l2_fdb,'5':dos_shield,'6':m2u_tunnel,'7':rx_dma_rss`；`:42` `CORE0_ROLES=['natc_fastpath','host_bridge','telemetry']`。
- 导出函数（给 CLI）：`apply()` `:2574`、`set_core_role` `:2706`、`sleep_idle_cores` `:2803`、`set_enabled` `:2841`、`set_feature` `:2864`、`flows` `:1103`、`stats` `:1238`、`flush` `:1276`、`tcam_status` `:2030`、`tcam_add_rule` `:2100`、`tcam_set_enabled` `:2087`、`set_qos_policer` `:1165`、`hash_status` `:1204`、`set_fp_policy` `:2681`。
- 启动脚本 `files/etc/init.d/bcm6856-rnr`：`start_service()` 做 `bcm6856-bob-init --boot`（条件）+ `bcm6856-rnr-ctl apply`；`stop_service()` 写 `core_ctrl role idle`、关 `offload_enabled`/`enable`。
- **对 M8 的启示**：`rnr.uc`/`rnr-ctl` 只是 sysfs/debugfs 的运维前端，**不是数据面必需**；M8 只要复用/仿制数据面（主机驱动 + 表编程），运维层可简化（用 debugfs/sysfs 或现有 M8 探针参数）。`rnr.uc` 的 **NATC/TCAM 寄存器偏移不可搬到 6858**（基址与字段均不同）。

### 1.5 微码职责与 fastpath 流程（Q2）[已确认（源码读）]

#### 1.5.1 `rnr_host_bridge.S`（378 行，Core0 host bridge）
- 入口：`vec_boot` 0x000、`vec_trap` 0x003、`rx_entry` 0x055、`tx_entry` 0x0c2（`rnr_host_bridge.S:1-27`）。
- 线程上下文：`RNR_CNTXT = 0x82c18000`，16 线程 ×96B（`thr*0x60 + (reg-8)*4`）；Thr0 用 `RX_FLOW_TABLE`+RX ring（`0x0800`，64×16B），Thr1 用 CPU TX ring（`0x0c00`）（`:1-36`）。
- 职能：`boot_init`（`:63`）初始化 SRAM/ring；`rx_entry`（`:149`）把 RNR RX 描述符转成 16B BE host 描述符、写 `UBUS_SLV_ITR (0x82d9808c)` bit0 → GIC_SPI 128；`tx_entry`（`:251`）排空 CPU TX ring（`tx_ring_drain` `:273`、`tx_ring_loop` `:279`、`tx_ring_wan_start` `:319`、`tx_ring_send` `:355`）发往 BBH_TX/WAN；`sbpm_free_bn`（`:75`）释放缓冲区。
- **不做 L3 解析、不查 NATC/TCAM**；它保证“host ring ↔ RNR 硬件”通路，与 M8 当前 CPU host ring 数据面同层。

#### 1.5.2 `rnr_natc_fastpath.S`（2599 行，Core0 fastpath）
头注（`:1-14`）：双栈 NATC fastpath；zero-copy 802.1Q VLAN / PPPoE encap-decap；Fake-IP proxy-aware；NATC Table0（IPv4 16B key）/ Table1（IPv6 32B key）；FPM 64-slot DDR Host TX Ring（Thr1）+ UBUS_SLV GIC_SPI 128。

**首包 / 未命中 / 慢路径**：
1. `rx_entry`（`:262`）：读 RX 描述符 `rx_flow_id`，查 `RX_FLOW_TABLE[0x400+id*2]`（`:273-276`，第 1 字节 `byte[7:3]=src_port`，bit1=`exception`）；`FP_ENABLE_OFF`（`0x019c`，`:94,273`）=0 → `rx_fp_disabled`（bypass 保 Core3 RX）；WAN PLOAM 或 `exception`（OMCI）→ `rx_wan_bypass`（`bset.0 r15,21` / `r20,1`）直接 slowpath。
2. `rx_slowpath`（`:288-340`）：把**未修改的原包**（`first_bn`、`pkt_len`、`src_port`、`valid`、`wan_flow`/`ploam`/`exception`）构 16B 描述符写入 ARM64 RX ring（`0x82c00800` 起？注释 `:288` 写 `0x82c00800`；`r17` 由 boot 设为 RX ring 指针），写 `RX_IRQ_ITR_VAL_OFF`→`UBUS_SLV_ITR (0x82d9808c)` bit0 → GIC_SPI 128，并 `bb_msg ... BB_ID_DISPATCHER_REORDER` 归还缓冲（`:326-338`）。→ **这就是“慢路径/首包交 Linux 协议栈走 nft flowtable”的出口**。
3. 任何未命中/异常都跳到 `fp_slow_drain`（`:1703`）：按 `FP_DISPATCH_MASK` 可选 tap 到 Core5/Core6（`fp_tap_c5_c6` `:1809`），再用 `fp_drain_port`/`fp_drain_loop` 轮询 7 个端口回收/转发（`:1572-1630`），最后 `fp_c3_rx_handoff`（`:1929`）把慢路径描述符交 Core3（Q0/CPU0）→ host RX ring。计数：`FP_STAT_MISS_OFF`、`FP_STAT_V6_MISS_OFF`、`FP_STAT_FAKEIP_OFF`、`FP_STAT_NONIP_OFF`、`FP_STAT_QUIC_DROP_OFF`（`:1637-1686`）。

**分类/解析/改写/转发（快路径）**：
1. `fp_l2_done`（`:507`）：若 `FP_POLICY_FLAGS`（`0x0114`，`:79`）bit3=1 → `fp_tcam_classify`（`:515-531`，TCAM 512×256b）；返回 1 → `fp_drop_sbpm_done`，返回 2 → `fp_slow_drain`；否则 3-cycle bypass。
2. L2 剥离：VLAN 0x8100（`:461-473` 读 TCI，`FP_SCRATCH_INTCI`）、PPPoE 0x8864（`:481`）→ `fp_ipv4_parse`（`:553`）或 `fp_ipv6_parse`（`:944`）；长度不足 → `fp_nonip_slow`/`fp_short_slow`。
3. Fake-IP/代理守卫（`FP_POLICY_FLAGS` bit0/bit1/bit2，`:609-655`）：198.18.0.0/15 或 DNS/:53 → `fp_fakeip_slow`；可选 QUIC UDP/443 → `fp_quic_hw_drop`（`:1686`）。
4. **NATC 查表（IPv4）**：`fp_v4_build_key`（`:656-676`）在 `FP_NATC_IN (0x2c0)` 组 key（注释：`key[0]=0x80, key[1]=proto, key[2..3]=((src_port&0xf)<<12)|(in_vlan_id&0xfff)`，另有 saddr/daddr、sport/dport）；`natc_lkp.sync r14, r13`（`:681`）；读 `FP_NATC_OUT (0x2f0)` status bit30=1 命中（`:686-689`），否则 `fp_miss_slow`（`:698-702`）；解析 `res_flags`、`egress_port (0..5)`、`nat_flags`（`:690-698`）；`egress_port>=7` → slow。
5. **NATC 查表（IPv6）**：`fp_ipv6_parse` → `natc_lkp32.sync`（`:1103`），miss → `fp_v6_miss_slow`（`:1644`）。
6. 改写：TTL 递减/设定（`:795-811`）；SNAT/DNAT IP 改写（`:830-873`）；IP 校验和（`:875-892`）；UDP/TCP 校验和（`:896-933`）；IPv6 hop_limit 递减（`:1204`，IPv6 无校验和）。
7. Egress L2 构造（共用 `:1216-1383`）：VLAN push/pop/PPPoE push 判定（`:1218-1234`）→ SMAC/DMAC mangle（`:1262,1282`）→ 写 802.1Q tag（`:1318-1336`）→ PPPoE（`:1336,1355`）→ ethertype（`:1376`）；`fp_l2_dma_wb`（`:1401`）写回 PSRAM，`fp_l2_set_sop`（`:1416`）。
8. 发送：`fp_tx_emit`（`:1422`）把新 16B 描述符写入 `FP_TXQ_DESC_BUF` 并推到 Core1 的 TXQ 环 `0x82c22000..0x82c237ff`（`port<<10 + (tail&63)<<4`），写 `0x82d01004` 唤醒 Core1；Core1 校验 3 个非零字后经 `BBH_TX` 发出。**即命中并改写后的包不经 ARM64 host ring，由硬件直发**。若 `FP_DISPATCH_MASK` bit1 置位则 `fp_tx_emit_direct`（`:1525` `fp_tx_direct_wan`）由 Core0 直发 WAN。
9. **回收/aging**：SBPM 释放 `sbpm_free_bn`（`:198`）；BBH_TX 完成后按 `done_seq` 回收（`fp_drain_chk_seq` `:1608`）；FPM 空闲环（`FP_FREE_RING` 7 端口×8 槽）管理 TX 描述符槽；CPU 侧流老化由 Linux flowtable GC 在超时后调 `flow_destroy`（删除 NATC 表项并读回计数）；NATC 引擎自身有硬件 age 字段 `NATC_CONTROL_STATUS2.age_timer/age_timer_tick`（`natc.h:166-174` 默认 21 tick；`natc.c:318-319` 以 `NATC_CS2_ALL_OFF_RUN`/`NATC_CS_ALL_OFF_RUN` 初始化），HASH L2 FDB aging 在 `natc.c:2245-2252,2339`（66 个 bit-packed aging words）。

#### 1.5.3 `rnr_worker.S`（3820 行，Core1..7 协处理）
- 无 250ms 时基循环，纯 packet/邮箱驱动；入口 `vec_boot` `:184`，读 `MB_ROLE` 后 `:196-214` 分发至 role。
- 角色（`:1-29` 头注 + 对应函数）：
  - Role1 `tx_qos_engine`（`:346`）：Host TX ring 排空 + 8 队列 Hybrid SP/WRR + HW CNPL trTCM（`0x82e4c300`）；
  - Role2 `l7_dpi`（`:1232`）：首包 240B L7 DPI（TLS SNI/HTTP Host/DNS QNAME/QUIC v1·v2/SSH/STUN/BT），16 规则 + 16-entry audit ring；
  - Role3 `rx_dma_engine`（`:1905`）：SBPM→DDR zero-poll linearizer，64×2KiB DDR 缓冲，经 `BB_ID_SBPM` 释放 SBPM，GIC_SPI 128；
  - Role4 `hash_l2_fdb`（`:2587`）：HASH `0x82e20800` 2,112 项 L2 FDB 学习/port-move/anti-spoof；
  - Role5 `dos_shield`（`:2989`）：14 项异常包检查（Land/Blat/Xmas/Null/SYN+FIN/RST/bad frag/IHL/Ping-of-Death/Smurf/Fraggle/Bogon/SYN limit）；
  - Role6 `m2u_tunnel`：IPTV IGMP/VXLAN4789/GRE47/MAP-T41；
  - Role7 `pktgen_bench`、Role8 `selftest`、Role9 `rx_dma_rss`（`:2359`）、Role10 `sbpm_reclaim`（`:223`，最多 128 个 first_bn）。
- fastpath 通过 `FP_DISPATCH_MASK` 选择性的 `fp_tap_c4_fdb`（`:1752`）、`fp_tap_c5_c6`（`:1809`）把帧 tap 给这些核；不是 M8 L2/L3 必选项。

#### 1.5.4 `rnr-asm.py`（汇编工具）[已确认]
- 纯 Python 3 汇编/反汇编/自测：`asm`（`-f c` 生成 C 数组或 `-f bin`）、`dis`、`chk`、`test`（ISA round-trip）（`:1444-1490`）。
- 指令编解码：`natc_lkp` 0x48（`(w & 0x00F00000)==0`，s1/s0/size 5-bit）；`natc_lkp32`（32B key）；`tcam_lkp` 0x44（rB=64B 对齐 key 指针、rC=res 指针 16B ctx+4B status、rD=key size 32/64）（`:472-510,898-924`）；silicon-verified 向量 `:1333-1340`（含 `natc_lkp.sync r14,r13 = 0x480761A4`、`tcam_lkp.sync r21,r13,r28 = 0x440AE1BC`）。
- 已在 M8 宿主离线跑通（`docs/plans/M9-build-recon.md:44`）：`rnr_host_bridge.S`→230 words/1176B、`rnr_natc_fastpath.S`→1877 words/7748B、`rnr_worker.S`→2919 words/11792B（±行见该文档）。

---

## 2. 6856 → 6858 差距（Q3）

### 2.1 对照表

| 维度 | 6856 crysister | 6858 M8 stock | 可借鉴性 |
|---|---|---|---|
| NATC 基址/寄存器 | `0x82e50000`，size `0x1000`（`natc.h:117-118`）；4 eng、8 表、1024 cache（`:123-233`，clean-room 定义） | `MST_PORT_NODE_NATC_PHYS_BASE 0x834A0000`，size `0x1000`（`6858_map_part.h:172-173`）；gen-src `XRDP_NATC_AG.c` 等 | **地址宏不可抄**；NATC IP 家族同源 [推断，见 key 对照]；寄存器语义需对照 `XRDP_NATC_*_AG.h` |
| NATC 表 | 表0：16B key+32B res，8K 项/8 bins；表1：32B key+32B res，8K 项/4 bins；`total≈48B`（`natc.c:225-443`） | 2 表（`tuple_lkp_ds_tbl` 表0 / `tuple_lkp_us_tbl` 表1），key 16B、`total_len_80B`（`data_path_init.c:1681,1708,1740`），8 表 × 32k 项/8 bins（`data_path_init.c:1673-1772`），result=64B `flow_cache_context`（`rdd_ip_class.c:132-235`） | **表数/布局不同**；M8 现启动已分配 2×32k 表；不能沿用 crysister 32B res 布局 |
| Key 布局 | fastpath 注释：`key[0]=0x80, key[1]=proto, key[2..3]=src_port/vlan_id`，之后 saddr/daddr/sport/dport（`rnr_natc_fastpath.S:656-676`） | `rdd_ip_class_key_entry_compose`（`rdd_tuple_lkp.c:87-127`）用 `RDD_NAT_CACHE_LKP_ENTRY_DTS`：`dst_ip,src_ip,dst_port,src_port,protocol,key_extend(family),vport,valid`，`SWAPBYTES`；含 **ingress vport**，无 vlan | **不同**（vport vs vlan、字段序、字节序需 diff 实验）；[推断] NATC 引擎只按 16B 字节流匹配，host 侧必须按 6858 自己的 compose 生成 |
| 多核/微码 | Runner 8 核：Core0 `host_bridge`+`natc_fastpath`；Core1..7 worker（`rnr_worker.S:1-29`） | `GROUPED_EN_SEGMENTS_NUM=16`（`fw_binary_auto.h:38`），5 份 fw：`fw_0..3`→core0..3，`fw_4`→core4..15（`fw_binary_auto.c:37-47`）；`drv_rnr_load_microcode`（`rdp_drv_rnr.c:138`）| **布局完全不同**；6858 的 NATC lookup 在 `fw_4`（core4..15），不在 core0 |
| stock fw 内容 | — | `fw_0..3` 无 0x44/0x48 lookup；`fw_4` 含 **3× `natc_lkp.sync`**（byte 0x2a0c `0x480762a4`、0x2a78 `0x480762a4`、0x3610 `0x4809e244`）+ 1× `tcam_lkp.sync`（0x2d04 `0x440a626f`）；5 份版本号均 `2.4.0.168516`（`runner_fw_*:33`） | 编码与 crysister `rnr-asm.py` 同构；说明 6858 stock fw 自带 NATC 查表能力 [已确认：反汇编] |
| 主机 API | `bcm6856_natc.c` clean-room（GPL）直接读写 NATC 寄存器/表 + nft flow 编译 | `rdd_natc_lkp.c`（`rdd_ip_flow_add/find/counters_get`、`rdd_nat_cache_submit_command`）、`rdd_ip_class.c`（result compose）、`port/rdpa-core/rdpa/rdpa_ip_class_ex.c`（`ip_class_attr_flow_add/delete/stat_read`）、`rdp_drv_natc.c`（低层 AG） | **API 已有，直接可用/可仿**；缺的是 nft flowtable → `rdpa_ip_class`/NATC 的桥 |
| 数据面启用 | `rnr.uc apply` 加载 core0 fastpath；host `bcm6856_xrdp` 触发 `TC_SETUP_FT` | M8 `data_path_init` 已调用 `natc_init`（`natc_enable=1, ddr_enable=1`）；`ffc` 参数写 core4..15 `SYS_CONF` byte4 bit7（`xrdp_m3_probe_main.c:269-271,10766-10790`）；默认 `ffc=0` | **NATC 已使能、ffc 未开**；需实验确认 ffc=1 后 stock fw_4 行为 |
| 端口/网络 | UNIMAC/SGMII/2.5G、PON ONT（T-CONT/OMCI、`PON_ENCAP_MAP`/`PON_TX_CFG`）、LAN port0..5；fastpath 硬编码 PON encap（`:16-67`） | M8：WAN0 port0 EGPHY（1000M）、LAN1 5G XFI、SFP+10G AE（port8/XIF/EPN，p200/p201）、WiFi dhd（`M8-WRAPUP.md:25`）；无 PON ONT | 6856 PON/2.5G/UNIMAC 逻辑不可用；6858 是 AE/EGPHY + WLAN |
| L2 学习/转发 | worker Role4 HASH FDB；fastpath/`natc.c` 管理 2112 项 HASH | M8 已板测 stock **ARL** 静态/学习/FWD（p179e、p188d2）；`arl_learn=1` 软件学习；`docs/plans/M8-dp3b-results.md:9-19` | 6858 ARL 已可用，不必 HASH/worker Role4 |
| 许可 | `bcm6856_natc.c:1` SPDX GPL-2.0-or-later，`:6855 MODULE_LICENSE("GPL")`；`rnr.uc`、微码源均为 GPL 源 | stock gen-src 为 Broadcom 源码（内核包内），`port/xrdp` GPL-2.0 | 见 §3.4 |

### 2.2 关键判断

1. **6858 stock 的 NATC/flow-cache 能力是“真存在”的，旧文档需要纠正**：`M9-6856-to-6858-map.md:85` 写“6858 头/AG 中无对应块证据……是否存在未知”，已被以下证据推翻 [已确认]：
   - `port/xrdp/gen-src/rdp_subsystem/rdp_drv_natc.c`（950 行）、`rdd_natc_lkp.c`、`rdd_ip_class.c`、`rdd_tuple_lkp.c`、`XRDP_NATC_*_AG.c` 均在 M8 内核源码闭包中（`port/xrdp/gen-src/objects.mk` 编入 `rdd/rdd_ip_class.o`、`rdd/rdd_tuple_lkp.o`、`rdp_subsystem/rdp_drv_natc.o`、`XRDP_NATC_*_AG.o`）；
   - `data_path_init.c:2517` 在实际 M8 stage3 路径中被执行（`xrdp_m3_probe_main.c:10956`）；
   - `6858_map_part.h:172-173` 明确 NATC 基址 `0x834A0000`；
   - `fw_4` 含 `natc_lkp.sync`/`tcam_lkp.sync`，且 `rdd_ip_class_result_entry_compose`（`rdd_ip_class.c:132-235`）生成完整的改写/转发上下文。
   - 因此 `M9-6856-to-6858-map.md:311` 的“首阶段不启用 NATC”可保留为范围决策，但**不再是硬件不存在**。

2. **是否必须自研 6858 微码？不必先自研 [推断，基于强证据]**。
   - `rdd_ip_class_result_entry_compose`（`rdd_ip_class.c:132-235`）的 `flow_cache_context` 已包含：`to_lan`、`actions_vector`（含 trap/NAT/PPPoE/VLAN 动作）、`fwd_action`、`cpu_reason`、`service_queue`、`dscp/ecn`、`nat_port`、`ip_checksum_delta`、`l4_checksum_delta`、`nat_ip`、`physical_egress_port`、`ip_version`、`ssid`、`qos_mapping_mode`、`outer_vid_offset/pbit_remap`、`policer_id`、`l2_offset/l2_size/l2_tags`、`queue`、`tx_flow`、`l2_header[0..]`（L2 头模板字节，`rdd_ip_class.c:203-235`）。
   - 如此宽的结果上下文只能由执行数据面的微码消费；`fw_4`（core4..15）正好带 `natc_lkp.sync`，且 `ffc` 写的 `full_flow_cache_mode` 正好在 core4..15（`xrdp_m3_probe_main.c:10766-10790`）。
   - → 6858 stock fw_4 极可能就是一个做“查 NATC → 用 flow cache context 改写 L2/L3、选 egress/tx_flow/queue → 转发”的 flow cache 数据面。**待验证点**：它是否真的绕过 host ring 直发；`tcam_lkp` 是否用于分类旁路；是否依赖 dhd/Gbpm/CCM 等 M8 已有组件。
   - 反证/限制：M8 目前 `ffc=0`，stock fw_4 即使加载也可能未进入 flow-cache 模式；gen-src 中没有 `rdd_full_flow_cache_cfg` 实现（仅文档 `port/xrdp/analysis/host-init-diff.md:14` 提到 stock `rdpa_system_ex.c:270-318`），所以 `ffc` 语义需实验/查 SDK 源确认。

3. **若 stock fw_4 不完整，才考虑自研**：此时两条选择——(i) 接受现状 CPU host ring + 软件 nft 快转 + 路线 A 的 L2 ARL 加速（最稳）；(ii) 自研 6858 微码（以 `M9-stage2-rnr-hb.S` 137-word host-bridge PoC 和 `rnr_natc_fastpath.S` 为参考，但 RX/TX 描述符、BBH_TX/BBH_RX、SBPM/FPM、端口/核心布局、NATC/TCAM 偏移全部要按 6858 重写；`docs/plans/M9-build-recon.md:44` 显示工具链可复用）。估算 4–8 周含板测与调试风险 **[推断]**，不推荐在 M8 当期做。

---

## 3. 对 M8 的建议与未知点（Q4/Q5）

### 3.1 路线 A：L2 硬件桥接（ARL FWD）——**推荐先做（最小闭环）**

**已有证据**：
- p179e：`arl_learn=1` 从 CPU trap 帧学习 2 条（`learned=2 fail=0`），reason 16→17，`rmmod` 后 tracked/removed 清零（`docs/plans/M8-dp3b-results.md:9-19`；`M8-WRAPUP.md:14,30`）。
- p188d2：同轮写静态 host SA（idx696）+ 精确组播 DA（idx372）→ `valid=2/1024`，若相应 SSDP 突发**0 条 RX#（命中 FWD 不进 CPU）**（`M8-WRAPUP.md:30`）。
- 现有 `xrdp_m3_netdev` 已在 br-lan 中工作（p187/p190/p201；`M8-WRAPUP.md:25`），RX 注入栈 `netif_receive_skb`/`netif_rx`（`port/xrdp/xrdp_m3_netdev.c:463-483`），网桥软件转发本身是通的。

**做法**（不改微码、不需要新内核配置）：
1. Linux bridge（或 tc/自定义 netdev）继续做慢路径：未知单播/组播、学习、泛洪由 CPU 处理（CPU trap 帧 → 驱动解析 SA/VLAN → 写 ARL）。
2. 驱动扩展 trap 处理：从 CPU 收到的 trap 帧学习 `(SA, vport/port)` 到 stock ARL（`arl_add_extra`/`arl_add_mac` 既有接口，`xrdp_m3_probe_main.c:348-366`），并周期性过期/回收（`arl_del_mac`/`arl_learn` 已有 p179e/p188 闭环）。
3. 已知单播/组播转发项由 bridge 的 FDB/静态多播表同步到 ARL `da_fwd=1`（p188d2 已验证），让已学 L2 流在硬件 FWD，绕过 CPU。
4. 先导板测：p188d2 基础上加“动态学习→安装→命中 FWD→老化删除”单流长测与多端口（LAN1 5G/SFP+ 10G/WiFi）泛洪/未知 DA 回归，并核对 `m3lan*`/`m3sfp0` 计数与 CPU 占用下降。

**风险/边界**：ARL FWD 是 6858 stock L2 表的路由语义（已由 p179e/p188d2 实证有效）；需要确认 ARL 表项 vport 与物理端口（含 WiFi dhd 帧）的映射、与 dhd 的关系、桥接未知 DA 时的 trap 理由（reason 16/17）与 `auto-reply` 交互；仅解决 L2 转发，不解决 L3 NAT/路由加速。

### 3.2 路线 B：L3 flowtable offload 到 stock 6858 flow cache/NATC——**推荐并行验证**

分两段，B1 只读/单开关先证伪或证实，再决定 B2 编码：

- **B1（先导，只读取证）**：在 p201 镜像上加 `ffc=1`（参数已存在，`xrdp_m3_probe_main.c:269-271,10966-10967`；注意它是写寄存器，须在 lead 批准下做单次对照实验）：
  - 读回 `NATC_CONTROL_STATUS`（基址 `0x834A0000`，`6858_map_part.h:172`）确认 `natc_en=1`、`ddr_en=1`、表0/1 基址与 `data_path_init` 日志 `init chain natc_init rc=0`；
  - 在 nft flowtable 建立（例如 `nft add flowtable inet f { hook ingress priority 0; devices = { m3lan1, m3sfp0 }; }` + `nft ... flow add @f`）后，读 `NATC_CTRS`/`NATC_ENG_CMD_STATUS` 或调用 stock `rdd_ip_flow_counters_get`（`rdd_natc_lkp.c:510`）观察 cache hit/miss/DDR req 是否变化；
  - 抓包/计数确认命中帧是否不再出现在 host RX ring（若 stock fw_4 直发）。
- **B2（仅在 B1 证实 stock fw_4 具备完整 NAT fastpath 时）**：写 host 桥接（独立 GPL 模块，例如 `xrdp_m3_flow.c`）：
  1. 在 `xrdp_m3_netdev.c:368-375` 加 `.ndo_setup_tc = xrdp_m3_ndo_setup_tc`（仿 `bcm6856_xrdp_main.c:1802-1838`）；
  2. 实现 `TC_SETUP_FT` block 绑定（仿 `bcm6856_natc.c:1888-1946`）与 `TC_SETUP_CLSFLOWER` 的 `flow_replace`/`flow_destroy`/`flow_stats`（仿 `:1838-1874`）；
  3. 把 `flow_cls_offload` 的 match/action 翻译成 6858 的 `rdpa_ip_flow_key_t`/`rdd_fc_context_t`，用 `rdd_ip_class_key_entry_compose`（`rdd_tuple_lkp.c:87`）+ `rdd_ip_class_result_entry_compose`（`rdd_ip_class.c:132`）生成 16B key + 64B result，经 `drv_natc_key_result_entry_add`（`rdpa_ip_class_ex.c:424` 同路径）写入表；删除用 `drv_natc_entry_delete`（`rdpa_ip_class_ex.c:266`）；统计用 `drv_natc_entry_counters_get`（`:458`）；
  4. 前提约束（来自 `rdd_ip_class.c:132-235` 与 `rdpa_ip_class_ex.c:361-371`）：IPv6 无 NAT 动作（仅 IPv4 支持 `nat`）、`flow` 需 `rdpa_port_rdpa_if_to_vport` 的 ingress vport、action 集受 `_map_rdpa_to_rdd_actions` 支持范围限制。
- **若 B1 否证**（stock fw_4 不直发/无 NAT 改写）：退回路线 A + 纯软件 nft 快转；或评估自研 6858 微码（路线 C），不要先写桥接代码。

### 3.3 路线 C：自研 6858 微码（不推荐当期）

- 工作量大：`rnr_natc_fastpath.S` 2599 行中 PON/2.5G/CM/多端口是 6856 专属；6858 要改 RX/TX 描述符、BBH_TX/BBH_RX、SBPM/FPM/DDR ring、端口映射（EGPHY/XFI/AE/EPN）、core 布局（core4..15 flow cache 或 core0 自研 fastpath）、NATC/TCAM 偏移（`0x834A0000` vs `0x82e50000`）。
- 可复用资产：`rnr-asm.py` GEN4 编码（`natc_lkp`/`tcam_lkp` 已验证）、`M9-stage2-rnr-hb.S` 的 6858 host-bridge 137-word PoC、crysister 的源结构（`rnr-asm.py:1333-1340`）。
- 主要风险：与 M8 保留的 stock fw0/1/2 共存、dhd/WiFi 路径、BBH/端口寄存器细节、调试周期；估算 4–8 周 **[推断]**。

### 3.4 Q5：`TC_SETUP_FT`/`flow_block_cb` 复用、内核配置与许可

**代码可复用性** [已确认]：
- `xrdp_m3_netdev.c:368-375` 的 `xrdp_m3_netdev_ops` 现无 `ndo_setup_tc`（仅 open/stop/start_xmit/get_stats64/change_mtu/validate_addr）；`dev->netdev_ops=&xrdp_m3_netdev_ops` 在 `:662`，`features/hw_features=0` 在 `:666-671`。加 `ndo_setup_tc` 是接入 nft flowtable offload 的唯一内核入口。
- 可操参考：`bcm6856_xrdp_main.c:1802-1849`（netdev `ndo_setup_tc` 分派 `TC_SETUP_FT`/`TC_SETUP_CLSFLOWER` 到 per-driver `offload_ops`）；`bcm6856_natc.c:1876-1968`（`flow_block_cb` 绑定/解绑、`setup_tc_ft` 分派）；`bcm6856_natc.c:1362-1794`（flow 规则翻译/流转/计数）。这些都不依赖 6856 硬件，属于 Linux flow offload 通用协议；但 `bcm6856_natc.c` 的 NATC 表编程部分是 6856 专属，**不可直接照搬**（见 §2）。
- `tc_can_offload` 要求 `NETIF_F_HW_TC`（`include/net/pkt_cls.h:705-708`）；M8 `xrdp_m3_netdev.c:666` 目前 `features=0`。须在 `netdev` 注册/打开时设置 `NETIF_F_HW_TC`（以及视需要 `NETIF_F_HW_CSUM` 等），否则 nft flowtable 不会下发 offload，只会留软件路径 [推断：根因由 `tc_can_offload` 源码直接推出]。
- `nft` 侧需加载 `kmod-nft-offload`（`nft_flow_offload.ko`）与 `nf_flow_table`；用户态 nft 命令 `flow add` 仍由 `nf_flow_offload` 自动调用 `ndo_setup_tc(TC_SETUP_FT)`（`nf_flow_table_offload.c:1256-1262`）。

**内核配置（M8 现有 6.18.69 `.config`）** [已确认]：
- 已有：`CONFIG_NF_TABLES=m`（`.config:1071`）、`CONFIG_NFT_FLOW_OFFLOAD=m`（`:1077`）、`CONFIG_NF_FLOW_TABLE_INET=m`（`:1100`）、`CONFIG_NF_FLOW_TABLE=m`（`:1101`）、`CONFIG_NF_CONNTRACK=m`（`:1044`）、`CONFIG_NETFILTER_INGRESS=y`（`:1033`）、`CONFIG_NET_SCHED=y`（`:1170`）、`CONFIG_NET_SWITCHDEV=y`（`:1232`）；
- 未开且**不需要**：`CONFIG_NET_CLS_ACT`（`.config:1221`）、`CONFIG_NET_CLS_FLOWER`（`:1218`）、`CONFIG_NET_TC_SKB_EXT`（未出现在 `.config`；Kconfig `net/sched/Kconfig:954-957` 依赖 `NET_CLS_ACT` 并 select `SKB_EXTENSIONS`，当前仅 `CONFIG_SKB_EXTENSIONS=y` `.config:938`）。
- `nf_flow_table_offload.c` 随 `CONFIG_NF_FLOW_TABLE` 编入（`net/netfilter/Makefile:142-145`），`nft_flow_offload.o` 随 `CONFIG_NFT_FLOW_OFFLOAD`（`net/netfilter/Makefile:113`），`net/core/flow_offload.o` 属 obj-y（`net/core/Makefile:15`）。→ **M8 无需改内核配置即可接 `ndo_setup_tc(TC_SETUP_FT)`**。
- crysister 的 `kmod/Makefile:19` `KCONFIG:=CONFIG_NET_TC_SKB_EXT=y` 疑似为 OVS/tc 兼容而设；`bcm6856_natc.c` 全文未引用 `skb_ext`/`NET_TC_SKB_EXT` [已确认：grep 无命中]。若照抄，会因 `NET_TC_SKB_EXT` 依赖 `NET_CLS_ACT` 而被动开启 `NET_CLS_ACT`（增加内核模块/ABI 面），**不建议**为 flowtable offload 打开它。

**许可注意事项** [已确认]：
- `bcm6856_natc.c:1` `SPDX-License-Identifier: GPL-2.0-or-later`，`:6855 MODULE_LICENSE("GPL")`；`kmod/Makefile:1,8-9` 同为 GPL-2.0-or-later；`rnr.uc`/`rnr-*.S`/`rnr-asm.py` 亦在 GPL 包内（`bcm6856-rnr-offload/Makefile:1` GPL-2.0-or-later）。
- M8 `port/xrdp/Makefile` 为 `SPDX-License-Identifier: GPL-2.0`；两者兼容（GPL-2.0 代码可与 GPL-2.0-or-later 组合，整体按 GPL-2.0 发布）。复用/派生时保留 SPDX、版权与作者注释，随内核/模块发布对应源码；不引入 Broadcom 专有 blob 混链接。建议把复用的 offload 接线放独立 GPL 模块（只通过 `EXPORT_SYMBOL_GPL` 接口与 M8 驱动交互），并在文件头注明来源（crysister 仓 + 文件 + 许可）。
- 6858 stock gen-src/`rdpa` 是内核包内置 Broadcom 源码（GPLv2 + 例外条款）；直接调用其 API 属于内核内部使用；不要把 crysister 的 GPL 代码与 stock 私有头/闭源库做不可分发混合。

### 3.5 先导只读实验（3–5 个）

1. **[离线，已可做]** 反汇编 `fw_4` 中 `natc_lkp.sync`（byte 0x2a0c/0x2a78/0x3610）与 `tcam_lkp.sync`（0x2d04）的上下文（`runner_fw_4.c` 已是 C 数组；可用 `rnr-asm.py dis` 或竖线工具），判断其查询前是否检查 `SYS_CONF`/`ffc` 位、结果后是否走 BBH_TX/queue；对照 `rnr_natc_fastpath.S:656-720` 的结构差异。
2. **[离线，已可做]** diff 6858 vs 6856 的 NATC key/result ABI：`rdd_tuple_lkp.c:87-127`（`RDD_NAT_CACHE_LKP_ENTRY_DTS`，含 `vport`、`key_extend`）与 `rnr_natc_fastpath.S:656-676`（含 `vlan_id`）；`rdd_ip_class.c:132-235`（64B `flow_cache_context`，`l2_header` 模板、`nat_ip/port`、checksum delta、`egress_port`、`tx_flow`、`queue`、WLAN metadata）与 `bcm6856_natc.c:114-146`（32B res 寄存器布局）——产出字段对照表，确认哪些 6856 语义可由 6858 `flow_cache_context` 直接表达（NAT/TTL/VLAN/PPPoE/egress/queue），哪些不能。
3. **[离线，已可做]** 查 `data_path_init.c:1565-1772,2517`、`rdp_drv_rnr.c:50,138,833`、`fw_binary_auto.c:37-47`、`xrdp_m3_probe_main.c:10766-10790`：确认 M8 stage3 后 core 4..15 是否 clock-on / fw_4 已载入、`SYS_CONF` byte4 bit7 默认值、`ffc=1` 写入的 12 个 core base（`0x82300000..0x82560000 + 0x1b68`）与 stock `rdd_full_flow_cache_cfg`（在 `vendor/broadcom-sdk/rdp/` 里 grep `full_flow_cache`）是否一致。
4. **[上板只读，需 lead 排期]** 用 p201 镜像（`k618p201.elf`），在 `stage=3` 下读回 `NATC_CONTROL_STATUS`（`0x834A0000`）的 `natc_en/ddr_en`、`NATC_CFG` 表0/1 key/res 基址（应落在 `RNR_TBLS` 8MB 区，`board-p201.log:442`）、`NATC_CTRS` 是否全 0；并查 dmesg 中 `init chain natc_init rc=0`（p201 CFE log 无 stage3 dmesg，需新增只读打印/调试）。
5. **[上板只读/单开关对照，需 lead 批准]** `ffc=1` vs `ffc=0` 对照：启动后读 `NATC_CTRS`/`NATC_ENG_CMD_STATUS`、观察 `fw_4` 是否发出 lookup（可加 host 只读计数器）；不做任何表项写入前应无 hit，仅验证核心/时钟/加载与寄存器可读。之后（分阶段工作）再做 nft flowtable + `ndo_setup_tc` 桩验证握手与表项下发。

### 3.6 未知点（按影响排序）

1. **stock `fw_4` 的 `natc_lkp` 是否驱动 NAT 改写 + 绕 CPU 直发**（决定路线 B 是否只需 host 桥接）。[推断：是；未证实]
2. `ffc` 参数（core4..15 `SYS_CONF` byte4 bit7）在 stock 数据面的确切语义；`rdd_full_flow_cache_cfg` 实现未在 gen-src（仅 `port/xrdp/analysis/host-init-diff.md:14` 引用 `rdpa_system_ex.c:270-318`），需查 SDK 源。
3. 6858 `rdd_ip_class_key_entry_compose`（16B）与 `rnr_natc_fastpath` key 的字节级差异，以及 `vlan_id` vs `vport` 语义对 L3 offload 规则匹配的影响。
4. M8 中 stock flow cache 是否依赖 dhd/WLAN flowring（`rdd_ip_class.c:163-201` 对 `tx_flow` 在 CPU vport 范围时填 WLAN metadata）、Gbpm/CCM 等；与 WiFi 路径共存待测。
5. 6858 `fw_0..3` 在 M8 上 2.4.0.168516（gen-src）vs CFE 2.4.0.00000（`m9-fw0-recon.md`）版本差异对 flow cache 的影响；M8 运行的是 `data_path_init` 加载的 gen-src 版本还是 CFE 恢复的版本（需确认实际加载路径）。
6. `xrdp_m3_netdev` 当前 RX 注入（`netif_rx`/`netif_receive_skb`）与未来硬件 fastpath 的统计/NAPI/慢路径协调模型；`NETIF_F_HW_TC` 何时置位。
7. `rnr_worker.S` 的 Role4（HASH L2 FDB）是否与 6858 stock ARL 表重叠/冲突（M8 已用 ARL，不需要 worker Role4）。
8. 许可边界：stock gen-src 头与 crysister GPL 源混合编译/分发方式；建议独立 GPL 模块并保留声明。

---

## 4. 证据索引

### 4.1 crysister 6856 侧
- `vendor/crysister/bcm685xx-packages/bcm6856-rnr-offload/kmod/bcm6856_natc.c`：`:1` SPDX；`:7` NATC 说明；`:62` `alloc_tables` 参数；`:114-146` 18-word key/result 写寄存器；`:149` `submit_cmd`；`:205` `clear_cache_slot`；`:225` `init_table0`；`:407/:426/:506` `drv_natc_key_idx_get`/lookup/counterget；`:551` `add_cookie`；`:664` `del_cookie`；`:715` `del`；`:921-1130` `build_key`（match BASIC/META/TCP/VLAN/PPPOE/CONTROL/PORTS/IPV4/IPV6）；`:1362` `flow_replace`；`:1409-1622` action 遍历（REDIRECT/VLAN/PPPOE/MANGLE/ADD/PRIORITY/CSUM）；`:1722` add_cookie 调用；`:1752` `flow_destroy`；`:1794` `flow_stats`；`:1813,1834` HW_STATS_DELAYED；`:1838-1874` `setup_tc_ft`；`:1876` `tc_block_cb`；`:1888-1946` `setup_tc_block`；`:1948-1968` `rnr_setup_tc`；`:2245-2252,:2339` HASH aging；`:2353-2357` `natc_offload_ops`；`:6566` probe；`:6593-6595` features；`:6606` map_block；`:6699` register_offload；`:6745/:6777` remove/unregister；`:6855` `MODULE_LICENSE("GPL")`。
- `kmod/bcm6856_natc.h`：`:110-118` 基址；`:123-132` NATC 常量/bins；`:139-177` CONTROL_STATUS/CONTROL_STATUS2/AGE/CACHE；`:181-206` ENG[0..3]；`:208-221` CFG/CTRS；`:224-233` DDR_CFG/INDIR/CACHE_ENTRIES=1024；`:336` CNPL；`:385` HASH。
- `kmod/Makefile`：`:1` SPDX；`:8-9` PKG 版本/许可；`:14-19` KernelPackage + `KCONFIG:=CONFIG_NET_TC_SKB_EXT=y`；`:21-25` description；`:51-58` rnr-asm 编译与内核模块构建；`:87-88` 安装固件。
- `files/etc/init.d/bcm6856-rnr`：`start_service`/`stop_service`（sysfs 写入与 `bcm6856-rnr-ctl apply`）。
- `files/usr/share/ucode/bcm6856/rnr.uc`：`:6-15` sysfs/debugfs 路径；`:20-28` core 角色；`:42` `CORE0_ROLES`；`:333/:385/:448/:752/:1103/:1113/:1165/:1196/:1204/:1230/:1238/:1262/:1276/:1283/:1375/:2030/:2087/:2100/:2190/:2203/:2219/:2242/:2249/:2284/:2397/:2574/:2681/:2706/:2754/:2803/:2820/:2841/:2864` 各导出函数。
- `vendor/ref/crysister-bcm685xx/bcm6856_xrdp/bcm6856_xrdp_main.c`：`:45` `load_host_bridge_fw` 参数；`:53` `bcm6856_offload_ops`；`:444` `request_firmware`；`:1802-1838` `ndo_setup_tc`；`:1839-1849` netdev_ops；`:1852-1870` register_offload（EXPORT_SYMBOL_GPL）；`:1872-1894` unregister。
- 微码：`runner/rnr_host_bridge.S`（`:1-27` 头注/入口/CNTXT；`:49/:54/:63/:75/:149/:165-213/:226/:251/:273/:279/:319/:355/:376`）；`runner/rnr_natc_fastpath.S`（`:1-14` 头注；`:16-67` SRAM 图；`:69-140` 常量；`:177/:182/:198/:218` boot/trap/sbpm；`:262-340` `rx_entry`/`rx_slowpath`；`:366` `tx_entry`；`:384` `rx_wan_bypass`；`:397` `rx_fp_start`；`:423` `fp_io_ready`；`:461-507` L2/VLAN/PPPoE；`:507-531` `fp_l2_done` + TCAM gate；`:553` `fp_ipv4_parse`；`:609-655` Fake-IP/DNS/QUIC；`:656-681` `fp_v4_build_key` + `natc_lkp.sync`；`:686-698` hit/miss/egress；`:795-811` TTL；`:830-873` NAT；`:875-933` csum；`:944-1212` IPv6（`:1103` `natc_lkp32.sync`，`:1204` hop_limit）；`:1216-1383` egress L2 builder；`:1401-1420` `fp_l2_dma_wb`/`fp_l2_set_sop`；`:1422-1478` `fp_tx_emit`；`:1525` `fp_tx_direct_wan`；`:1572-1630` drain/回收；`:1637-1715` slow/drop；`:1703` `fp_slow_drain`；`:1752` `fp_tap_c4_fdb`；`:1809` `fp_tap_c5_c6`；`:1929` `fp_c3_rx_handoff`）；`runner/rnr_worker.S`（`:1-29` role 表；`:184-214` boot/dispatch；`:346` tx_qos；`:1232` l7_dpi；`:1905` rx_dma；`:2359` rx_rss；`:2587` hash_fdb；`:2989` dos_shield）；`runner/rnr-asm.py`（`:15` argparse；`:472-510` natc/tcam 解码；`:898-924` 编码；`:1333-1340` 已验证向量；`:1444-1490` CLI 子命令）。
- 构建/工具证据：`docs/plans/M9-build-recon.md:44`；`docs/plans/M9-tx-stall-typeb-research.md:15,33,202`；`docs/plans/m9-fw0-recon.md`；`docs/plans/M9-stage2-rnr-hb.S`。

### 4.2 Linux 6.18.69 内核
- `linux-6.18.69/net/netfilter/nf_flow_table_offload.c`：`:1190-1206` `block_offload_init`（`:1200` binder type）；`:1219-1228` indr；`:1232-1243` `offload_cmd`（`:1243` `ndo_setup_tc(..., TC_SETUP_FT, ...)`）；`:1256-1262` `offload_setup`。
- `linux-6.18.69/net/core/Makefile:15`（`flow_offload.o` 属 obj-y）；`include/net/flow_offload.h:629,671,692,721`；`include/net/pkt_cls.h:705-708`（`tc_can_offload`）；`net/netfilter/Kconfig:515-517`（`NFT_FLOW_OFFLOAD` 依赖）、`:725-729`（`NF_FLOW_TABLE` 依赖）；`net/netfilter/Makefile:113,142-145`；`net/sched/Kconfig:954-957`（`NET_TC_SKB_EXT` 依赖 `NET_CLS_ACT`）。
- M8 `.config`（`immortalwrt/build_dir/target-aarch64_cortex-a53_musl/linux-bcm6858_generic/linux-6.18.69/.config`）：`:938` `SKB_EXTENSIONS=y`；`:1033` `NETFILTER_INGRESS=y`；`:1044` `NF_CONNTRACK=m`；`:1071` `NF_TABLES=m`；`:1077` `NFT_FLOW_OFFLOAD=m`；`:1100` `NF_FLOW_TABLE_INET=m`；`:1101` `NF_FLOW_TABLE=m`；`:1170` `NET_SCHED=y`；`:1218` `NET_CLS_FLOWER` 未设；`:1221` `NET_CLS_ACT` 未设；`:1232` `NET_SWITCHDEV=y`。

### 4.3 6858 stock host / 微码 / 板测现状
- `vendor/broadcom-sdk/shared/opensource/include/bcm963xx/6858_map_part.h:172-173`（`MST_PORT_NODE_NATC_PHYS_BASE 0x834A0000`，size `0x1000`）。
- `port/xrdp/gen-src/rdp_subsystem/data_path_init.c`：`:1673-1772` `natc_init`（`natc_enable=1, ddr_enable=1`，2 表、16B key、`total_len_80B`、32k×8 表）；`:2517-2518` 调用与日志；`:1565-1772` 表配置；`:1190` `drv_rnr_load_microcode()`。
- `port/xrdp/gen-src/rdp_subsystem/rdp_drv_natc.c`：`:700-757` `drv_natc_init`（表/key_mask 设置、1024 cache 初始化、`drv_natc_tbl_ctrl_set`、`rdd_crc_init`）；`rdp_drv_natc_defs.h:89,97` `total_len_80B` 枚举。
- `port/xrdp/gen-src/rdp_subsystem/rdd_tuple_lkp.c:87-127` `rdd_ip_class_key_entry_compose`（16B，含 `vport`/`key_extend`）；`rdd_ip_class.c:132-235` `rdd_ip_class_result_entry_compose`（`flow_cache_context` 64B：actions/fwd_action/nat_ip/nat_port/csum delta/l2_header/egress_port/tx_flow/queue/WLAN metadata）。
- `port/xrdp/gen-src/rdp_subsystem/fw_binary_auto.c:37-47`（fw 映射）；`fw_binary_auto.h:38`（`GROUPED_EN_SEGMENTS_NUM 16`）；`rdp_drv_rnr.c:50,138,833`；`runner_fw_0..4.c:33`（version 2.4.0.168516）；`runner_fw_4.c` 字节 0x2a0c `0x480762a4`、0x2a78 `0x480762a4`、0x3610 `0x4809e244`（`natc_lkp.sync`）、0x2d04 `0x440a626f`（`tcam_lkp.sync`）；`fw_0..3` 无 0x44/0x48 lookup。
- `port/xrdp/gen-src/rdp_subsystem/runner_fw_*.c` 与 `port/xrdp/gen-src/objects.mk`（`rdd/rdd_ip_class.o`、`rdd/rdd_tuple_lkp.o`、`rdp_subsystem/rdp_drv_natc.o`、`XRDP_NATC_*_AG.o` 等编入 M8 内核）。
- `vendor/broadcom-sdk/rdp/drivers/rdd/rdp/rdd_natc_lkp.c`：`:47` `rdd_nat_cache_init`；`:218-299` `rdd_connection_key_compose`；`:309` `rdd_ip_flow_add`；`:411` `rdd_ip_flow_find`；`:489` `rdd_nat_cache_submit_command`；`:510` `rdd_ip_flow_counters_get`；`:580` 结束。
- `port/rdpa-core/rdpa/rdpa_ip_class_ex.c`：`:266` `drv_natc_entry_delete`；`:338,423` `rdd_ip_class_result_entry_compose`；`:377` `ip_class_attr_flow_add_ex`；`:398/:440` `rdd_ip_class_key_entry_compose` 调用；`:424` `drv_natc_key_result_entry_add`；`:458` `drv_natc_entry_counters_get`；`rdpa_ip_class.c:448,476,515,624,657,686,1019,1043`。
- `port/xrdp/xrdp_m3_probe_main.c`：`:269-271` `ffc` 参数/说明；`:348-366` ARL 参数；`:537-700` TCAM US trap 规则（`:546-548,650` 说明无 HW/NATC add）；`:10956` `data_path_init(&ctx.dpi)`；`:10966-10967` `if (ffc) xrdp_m3_apply_ffc()`；`:10766-10790` `xrdp_m3_apply_ffc`（写 core4..15 `SYS_CONF@+0x1b68` byte4 bit7）；`:11675-11695` core VA 数组。
- `port/xrdp/xrdp_m3_netdev.c`：`:10-11,73` rx_mode；`:233` stats；`:298-352` `start_xmit`；`:368-375` `xrdp_m3_netdev_ops`（无 `ndo_setup_tc`）；`:463-483` `netif_receive_skb`/`netif_rx`；`:662` `dev->netdev_ops=`；`:666-671` features=0。
- `port/xrdp/analysis/host-init-diff.md:14,27,45,104,111,123`（`rdd_full_flow_cache_cfg` 引用；ffc 对照）；`port/xrdp/analysis/bypass-analysis.md:11,60,64,91-93,120`；`port/owrt-test/logs/board-p201.log:405,442,458-462`（CFE `RNR_TBLS` 8MB、restore HW configuration）。
- 既有板测结论（`docs/plans/M8-WRAPUP.md`）：`:3` 状态；`:14` 关键结论（`arl_learn=1` 学习、reason 16→17）；`:25` p201 TX 路径（`flow2port`）/p193–p201；`:30` p188d2 FWD 与 ARL 闭环；`docs/plans/M8-dp3b-results.md:9-19` 学习/清理；`docs/plans/M8-xrdp-data-plane.md:13,60-62,190-198,285,311`（p140 初始 ARL 未通与 flow vport 逻辑）。
- 需纠正的旧结论：`docs/plans/M9-6856-to-6858-map.md:85`（“6858 无 NATC/TCAM/HASH/CNPL”已证伪）；`:311`（首阶段不启用 rnr-offload 仍可作为范围决策）。

---

## 5. 后续证据更新（2026-12-31 下午：stock `fw_4` 反汇编、SDK 补齐、p208 实测）

> 本节写于 §0–§4 之后。来源：`docs/plans/M8-hwaccel-recon-l3.md`、`docs/plans/M8-hwaccel-e5-results.md`、`docs/plans/M8-hwaccel-m1-results.md`、`port/owrt-test/logs/p208-*.txt` 与 `port/rdpa-core/rdd`、`port/xrdp/gen-src` 源码。与上文冲突时以本节为准。

### 5.1 解决了哪些未知点（对应 §3.6）

1. **`ffc` 语义（原未知点 2）——[已确认，源码]**：
   - `RDD_SYSTEM_CONFIGURATION_ENTRY_FULL_FLOW_CACHE_MODE` 在 `RDD_SYSTEM_CONFIGURATION_ENTRY_DTS` 的 offset 4 bit7（`port/rdpa-core/rdd/rdd_data_structures_auto.h:6549-6552`）；对应 runner 本地 `SYS_CONF` 表 0x1b68 的 byte4（即 0x1b6c）。
   - stock `rdd_full_flow_cache_cfg(control)` 实现在 `port/xrdp/gen-src/rdd/rdd_common.c:107-111`（写各核 `SYS_CONF` byte4 bit7，范围 core 4..15），与 `xrdp_m3_apply_ffc`（`xrdp_m3_probe_main.c:10766-10790`）语义一致。
   - stock 默认 `ip_class_method = rdpa_method_fc`（`vendor/broadcom-sdk/rdp/drivers/rdpa/rdpa_system.c:105`），`rdpa_system_ex.c:277` 在 fc 模式下调用 `rdd_full_flow_cache_cfg(1)` → **stock 6858 默认即进入 flow-cache 模式**；M8 因为走 `data_path_init` 裸链且参数 `ffc` 默认 0，才未进入。
   - 反汇编佐证：`fw_4` `action_dei_flow_based (0x17c4)` 读 `ld.b r3,[0x1b6c]`（ffc）与 `ld.b r8,[0x1b6d]`（`FORCE_IC_IP_FLOW`）；非 0 → `0x2cb8` TCAM 路径（`tcam_lkp.sync` @0x2d04），为 0 → `0x29b4` NATC 路径（`natc_lkp.sync r14,r21` @0x2a0c，miss 时 @0x2a78）。
2. **stock `fw_4` 是否真查 NATC 且能命中 host 写入项（原未知点 1 前半）——[已确认，板测]**：
   - p208 上 `ffc=1` + `def_flow_mode=1`，host 用 `drv_natc_key_result_entry_add(1,key,res,&idx)`（`xrdp_m3_probe_main.c:2991-3080`）写单条 NATC US 表项（key `800100113039d431c0a801ab0a000002`、idx=23897）；发 5 个匹配 UDP 包后 `NATC` 计数 `hit=5 bytes=320 control_raw=0x05000000`；再发 5 个后 `hit=10 bytes=640`（`port/owrt-test/logs/p208-natc-k2-late.txt`、`p208-natc-after-if14.txt`、`p208-if14-verify-post2.txt`）。
   - 结论：`fw_4` 在 `ffc=1` 下确实按 host 写入的 16B key 查到了 NATC 表并命中（硬件计数器递增是直接证据）。
   - **未确认部分**：命中后是否完成 L2/L3 改写并绕 CPU 直发。同一轮 `m2_reason[56]`（`rdpa_cpu_rx_reason_udef_0 = 56`，`vendor/broadcom-sdk/rdp/drivers/rdpa_gpl/include/rdpa_cpu_basic.h:100`）由 0→5，host RX pktmon 0 条改写帧（`docs/plans/M8-hwaccel-e5-results.md` §10.5）。→ §0.3 的 Q3 判断修订为：**“stock fw_4 具备 NATC 查表能力”已由板测证实；剩余问题收窄为“命中结果的字段/主机侧表配置为何未驱动转发（trap 56）”**。
   - 现场注意（[已确认] 日志）：`del`（`xrdp_m3_m2_natc_do_del`，`xrdp_m3_probe_main.c:3210-3226`，调 `drv_natc_entry_delete(1,idx,1)`）后再 `addfwd`，同 idx 重加的所有日志 `hit=0`（`p208-knob-*-post.txt` 全为 hit=0 bytes=0，`p208-fwdact1-post.txt` hit=0）；即“删表后重加”在当前流程下不再命中，**基于 del+重加的旋钮矩阵（actions/fwd_action/to_lan/tx_flow/qos/tc/ttl）目前不构成有效证据**（原因待查，[推断] 可能与 NATC cache/负项或重加路径有关）。
3. **6858 NATC 结果/动作布局（[已确认，源码 + 板测互证]）**：
   - 结果 64B：`typedef struct { uint32_t natc_control; RDD_FLOW_CACHE_CONTEXT_ENTRY_DTS flow_cache_context; } natc_result_entry_t;`（`port/rdpa-core/rdd/rdd_ip_class.c:32-36`）。前 8B 是硬件计数区（`RDD_NATC_COUNTERS_ENTRY_DTS`：hit 28-bit @0、bytes 36-bit @4，`rdd_data_structures_auto.h:13202-13207`；读取函数 `drv_natc_entry_counters_get`，`port/xrdp/gen-src/rdp_subsystem/rdp_drv_natc.c:439-480`），与 `natc_control`/`flow_cache_context.natc_control` 重叠——热项前 4 字节会被硬件写成计数（p208 `control_raw=0x05000000` 即字节 `00 00 00 05`）。
   - `flow_cache_context`（60B 结构，`rdd_data_structures_auto.h:9834-10000`）字段偏移（相对 64B 结果起点，宏偏移+4）：byte8 `fwd_action` b7 / `service_queue_mode_miss_union` b6 / `cpu_reason` b5:3 / `service_queue` b2:0；byte9 `dscp` b7:2 / `ecn` b1:0；10-11 `nat_port`；12-13 `ip_checksum_delta`；14-15 `l4_checksum_delta`；16-19 `nat_ip`；byte20 `phy_egress` b7:4；byte21 `ip_version` b7 / `ssid` b6:3 / `qos_mapping_mode` b2 / `cpu_queue` b0；byte22 `outer_vid_offset` b7:5；byte23 `overflow` b7 / `pbit_remap` b4:3 / `is_wfd` b2 / `l2_tags` b1:0；byte24 `l2_offset`；byte25 `l2_size`；26-27 `actions_vector`；byte28 `queue`；byte29 `policer_id` b6:0；30-59 `l2_header[30]`；60-61 `drop_eligibility_en` b7 / `drop_eligibility` b6；byte62 `egress_cpu_vport` b7 / `tc` b6:4 / `to_lan` b0；byte63 `tx_flow`。与 6856 的 32B 结果（control bit30 hit、+4 `res_flags/egress_port/nat_flags`，见 §1.5.2）完全不兼容，印证 §2.1。
   - `actions_vector` 是 16-bit `ACTION_ID` 枚举位（`rdd_data_structures_auto.h:7934-7956`）：TRAP=0、POLICER=1、TTL=2、SPDSVC=3、DSCP=4、NAT_DS=5、GRE=6、OPBITS_DS=7、IPBITS_DS=8、PPPOE=9、NAT_US=10、OPBITS_US=11、IPBITS_US=12、DS_LITE=13、DEFAULT=14、GRE_TUNNEL=14、LLC_SNAP_SET_LEN=15；`_map_rdpa_to_rdd_actions`（`rdd_ip_class.c:40-130`）把 `rdpa_fc_act_*` 映射到这些位，其中 `rdpa_fc_act_forward(bit0)`→`ACTION_ID_TRAP(bit0)`——**命名反直觉**：`rdpa_ip_class_basic.h:43-95` 注释为 “Disables forwarding action if set”，`rdpa_ip_class_ex.c:142` 回读逻辑 `actions_vector & rdpa_fc_action_forward ? (fwd_action==CPU? host:drop) : forward`（旧模型同：`projects/PON_6838/drivers/rdd/rdd_router.c:584`）。
   - `rdd_ip_class_result_entry_compose`（`rdd_ip_class.c:132-247`）细节：`cpu_reason = ctx->trap_reason - rdpa_cpu_rx_reason_udef_0(56)`；`fwd_action` 仅 host/drop 写（forward 保持 0，`rdpa_ip_class.c:287-440`）；`l2_size = l2_hdr_size - 14`；`to_lan && tx_flow ∈ CPU vport 范围` 时填 `egress_cpu_vport=1` 与 WFD/tc；写 `l2_header[30]`；`memcpy` 64B；`SWAPBYTES` 仅 `#ifdef FIRMWARE_LITTLE_ENDIAN`。
   - stock 新流参数：`ip_class_prepare_new_rdd_ip_flow_params_ex` 设 `tx_flow = (dir==ds) ? vport(port) : (is_lan_or_wifi? vport(port) : wan_flow)`、`to_lan = (vport(port)==wan0)?0:1`、`l2_offset = l2_header_offset + 18`（`rdpa_ip_class_ex.c:594-608`）；`ip_class_attr_flow_add_ex`（`:377-425`）顺序：compose key →（IPv6 取 `nat_ip`）→ `rdd_connection_checksum_delta_calc`（:422）→ compose result → `drv_natc_key_result_entry_add`；`ip_flow_key_validate`（`:346-379`）要求 TCP/UDP 端口非 0。
4. **fw_4 转发路径显式依赖 TX_FLOW / qos_mapper（新增，[已确认，代码]）**：
   - `fw_4 processing_header_update (0x2450)` 在 `0x259c`：`movi r15,0x2200; ld.h r18,[r16+342]; ... ld.b r15,[r15+r18]; bclr r15,7,...` → 读 `TX_FLOW[tx_flow]`（runner 本地 0x2200）并检查 bit7 `VALID`；随后 `0x25f8 dma_wr` 把改写后的 L2 头写回包。
   - `TX_FLOW` = 320×1B，`RDD_TX_FLOW_TABLE_ADDRESS_ARR` cores 4..15 = 0x2200（`rdd_data_structures_auto.c:2285-2303`），项格式 `VALID bit7 | QOS_TABLE_PTR bits0..6`（`rdd_data_structures_auto.h:4432-4453`）。`rdd_qos_mapper_init()`（`rdd_qos_mapper.c:49-74`）在 `rdd_data_structures_init()`（`rdd_init.c:997`）把 320 项全写 `QOS_TABLE_PTR=64 (RDD_QOS_MAPPER_INDEX_UNASSIGNED)` 且 **VALID=0**；只有 rdpa egress_tm 配置触发 `rdd_tc_to_queue_entry_set()`（`rdd_qos_mapper.c:179+` → `_rdd_alloc_tc_to_queue_table():99-135` 写 `TX_FLOW[(LANBIT<<8)|port]` 或 `(WANBIT<<8)|wan_flow`）才置 VALID；`WANBIT=0, LANBIT=1`、`RDD_LOG2_NUM_OF_WAN_FLOWS=8`（`rdd_common.h:55-57`）。
   - M8 已有 `tx_qos_map` 参数：`xrdp_m3_tx_port_setup_one()`（`xrdp_m3_probe_main.c:2317-2430`）调 `rdd_tc_to_queue_entry_set(port+1, ds, ...)`/`rdd_pbit_to_queue_entry_set`、再 `rdd_tx_flow_enable(port+1, ds, 1)`；p206 日志 `qos_map port=0/1/4 vport=1/2/5 qos_table_ptr=0/1/2`。即 M8 已会填 DS 方向 TX_FLOW（vport1/2/5 ↔ 0x101/0x102/0x105）。p208 的 trap 56 表明仅 TX_FLOW 不是全部答案（还需核对 US 方向、`cpu_reason`/`fwd_action` 语义、`actions_vector` 与其它表）。
5. **SDK/CFE 对照（[已确认，源码]）**：`kernel-4.1.45` 的 `rdd_data_structures_auto.h` 与 `port/rdpa-core/rdd/rdd_data_structures_auto.h` 完全一致（diff rc=0）；6858 的 rdd 源码在 `port/rdpa-core/rdd`（`projects/PON_6858/drivers/rdd/` 仅子集：auto/ic_common/init/qos_mapper/tuple_lkp/runner_*，**无** `rdd_ip_class.c`）；`projects/XRDP_CFE/drivers/rdp_subsystem/BCM6858/data_path_init.c:1260-1346 natc_init()` 与 stock 相同（2 表、16B key、64B res、32k×8），唯独 hash 模式：**CFE 用 `hash_mode_crc32_low`，stock/M8 host 用 `hash_mode_crc32_high`**（`port/rdpa-core/rdp_subsystem/data_path_init.c:1679-1680`、`port/xrdp/gen-src/rdp_subsystem/data_path_init.c:1685-1686`）；M8 `port/xrdp/gen-src/.../data_path_init.c` 相对 `port/rdpa-core/...` 仅约 56 行差异（usleep_range/pre-post hook/超时上限/打印/`rdp_block_enable` 返回值）。p208 能命中 host 写入项，说明当前生效的 host 链 hash 模式与 key 摆放一致。
6. **crysister 树无 6858 答案（[已确认]）**：`work/m9-build/owrt-crysister` 只有 6856 产物（`bcm6856_natc.ko`、`rnr.uc`、`bcm6856-rnr-ctl`），无 6858 NATC/flow-cache 实现；6858 侧只有 `port/xrdp/ffc/ffc.c` 调试模块（`ffc_set`：每核 ioremap `base+0x1000` 后对 `0x1b68` byte4 `|= 0x80`；并 dump runner 表 0x1840/0x1880/0x18c0/0x1900/0x15e0/0x3000 等）——印证“`ffc=1` 即 stock 6858 进入 flow-cache 的开关”，与 crysister 代码无关。

### 5.2 对 Q3/Q4 结论的修订

- **Q3 维持“不必自研微码”**，证据从“推断”升级为“部分已确认”：`fw_4` 的 flow-cache 入口、key/result ABI、`ffc` 开关均已定位；p208 板测证实 stock `fw_4` 会查 host 写入的 6858 格式 NATC 项并递增硬件命中计数。**未确认的只剩“命中→改写 L2/L3→不经 CPU 转发”这一段**；trap reason 56（udef_0）指向结果消费/后续表依赖上的 host 侧缺项（US/DS 表选择、TX_FLOW 有效性、`cpu_reason`/`service_queue` 同字节编码、`actions_vector`/`fwd_action` 极性等，[推断]），不是微码缺失。
- **Q4 路线 A（ARL FWD）不变，仍是首选最小闭环**。**路线 B 的判定门槛更具体**：先做 §5.3 的只读/单变量实验（**不删表、原位改 result**）确认 trap 56 成因并把 hit 变成改写转发；在此之前 §3.2 B2 的 nft `TC_SETUP_FT` 桥接仍只做离线准备。路线 C（自研微码）判断不变（不推荐当期做）。
- **Q5 结论不变**：`TC_SETUP_FT` 经 `ndo_setup_tc` 直调，不需要 `CONFIG_NET_TC_SKB_EXT`；M8 `.config` 已含 `NF_TABLES/NF_FLOW_TABLE/NFT_FLOW_OFFLOAD/NF_CONNTRACK/NET_SWITCHDEV`；crysister GPL-2.0-or-later 与 M8 GPL-2.0 兼容。接入 `ndo_setup_tc` 时须置 `NETIF_F_HW_TC`（`tc_can_offload` 要求；`xrdp_m3_netdev` 当前 `features=0`）。

### 5.3 更新后的先导实验（只读 / 最小单变量）

1. **原位改 result（禁止 del+重加）**：对 p208 已命中项（idx=23897）用 `drv_natc_result_entry_add` 或直接重写 64B 结果（保留前 8B 计数区语义），逐项改 `fwd_action`(0/1)、`actions_vector`、`to_lan`、`tx_flow`、`l2_offset`、`l2_header`，每次发 5 包观察 `m2_reason[56]` 是否变化、pktmon 是否出现改写帧。理由：p208 `del` 后重加 hit 恒 0（见 §5.1-2）。
2. **离线复算 compose**：host 侧用 stock `rdd_ip_class_result_entry_compose` 复算同一输入，与 M8 `m2_e5_compose` 输出逐字节 diff（重点：`cpu_reason`/`service_queue` 同字节、`actions_vector` 端序、`fwd_action` 位、`action_trap` 极性、`l2_size=l2_hdr_size-14`）。
3. **核对 p208 的 TX_FLOW / qos mapper 实况**：从 dmesg 找 `tx: qos_map port=...` 与 `flow[0x102] raw=.. valid=1`；离线列出 `rdd_tc_to_queue_entry_set` 写入的 TX_FLOW 项（DS 0x101/0x102/0x105），确认 `fw_4` 读取的 `[r16+342]`(tx_flow) 与 `to_lan` 组合是否指向 VALID 项。
4. **补全 `fw_4` 反汇编**：给 `rnr-asm.py` 补 opcode 0x04/0xeb/0x50/0x13/0xa0/0x40/0x0e/0xe2 等的解码，读完整 hit 分支（0x2a24-0x2a60）与 `processing_header_update`（0x2450-0x25b4），回答：命中后 `0x2a60 jmp 0x29c0` 是循环还是继续派发；`0x25f8 dma_wr` 的目标地址来自哪个字段；`0x2a90` miss 回写路径（64B+16B `dma_wr`）与 hit 路径的差别。
5. **US/DS 与表选择**：确认 p208 写的是表 1（US），if14 入向查哪张表、`NATC_TBL_CFG`（0x1b00，2×24B）两项与 `0x2a90` `ext r19,r20,18,0,0` / `0x2ac4 ld.b r22,[r23+16]`（miss_cache_enable bit0）的对应关系；对照 `rdd_ip_class.c:343-360 natc_cfg` 的字段顺序。

### 5.4 证据索引（新增）

- `fw_4`：`port/rdpa-core/rdd/rdd_runner_4_labels.h`（0x17C4 `action_dei_flow_based`、0x2450 `processing_header_update`、0x259C `processing_header_update_length_calc`、0x2A0C/0x2A78 `natc_lkp`、0x29B4 arena、0x2CB8 TCAM、0x2D04 `tcam_lkp`、0x12B0 `action_default`、0x12DC/0x1320/0x1364 `tc_to_queue`、0x1570 `no_fwd`）；`port/xrdp/gen-src/rdp_subsystem/runner_fw_4.c`；反汇编工具 `vendor/crysister/bcm685xx-packages/bcm6856-rnr-offload/.../rnr-asm.py`；本机缓存 `/tmp/fw4.dis`（`rnr-asm.py disasm`，225,750 B）。
- stock key/result/表 ABI：`port/rdpa-core/rdd/rdd_data_structures_auto.h:6549-6552`（ffc）、`:7934-7956`（ACTION_ID）、`:9834-10000`（`RDD_FLOW_CACHE_CONTEXT_ENTRY_DTS`）、`:13202-13207`（NATC counters）、`:4432-4453`（TX_FLOW）；`port/rdpa-core/rdd/rdd_ip_class.c:32-36,39-130,132-247,250-340,350-360`；`rdd_tuple_lkp.c:82-125`；`rdd_ic_common.c:34-127`；`rdd_qos_mapper.c:49-74,99-135,179+`；`rdd_init.c:997,1073-1086,1355-1480`；`rdd_common.h:55-57`；`rdd_defs.h:170-172`；`rdd_common.c:107-111`；`rdd_data_structures_auto.c:2285-2303`。
- 出口/动作：`port/rdpa-core/rdpa/rdpa_ip_class.c:287-440`；`rdpa_ip_class_ex.c:142,346-379,384-425,582-608`；`rdpa_ip_class_basic.h:43-95`；`rdpa_system.c:105`、`rdpa_system_ex.c:277`；`rdpa_tc_to_queue_ex.c:91,115,158,193,241`；`projects/PON_6838/drivers/rdd/rdd_router.c:482-620`（旧模型读/写 context 参考）。
- M8 代码：`port/xrdp/xrdp_m3_probe_main.c:2317-2430`（`xrdp_m3_tx_port_setup_one`）、`:3210-3226`（`m2_natc_do_del`）、`:3271-3430`（debugfs `m2_natc`）、`:2928-2990`（`m2_e5_compose`）、`:2991-3080`（`do_add_fwd`）、`:10766-10790`（`apply_ffc`）；`port/xrdp/xrdp_m3_netdev.c:368-375,662,666-671`。
- 板测/E5：`docs/plans/M8-hwaccel-e5-results.md` §10.5；`port/owrt-test/logs/p208-natc-k2-late.txt`、`p208-natc-after-if14.txt`、`p208-if14-verify-post2.txt`、`p208-knob-*-post.txt`。
- SDK/CFE：`vendor/broadcom-sdk/rdp/projects/XRDP_CFE/drivers/rdp_subsystem/BCM6858/data_path_init.c:1260-1346`；`vendor/broadcom-sdk/rdp/projects/PON_6858/BCM6858_B0_sources.list`；`port/rdpa-core/rdp_subsystem/data_path_init.c:1679-1680,2477-2550`；`port/xrdp/gen-src/rdp_subsystem/data_path_init.c:1685-1686`。
- crysister 6858 核查：`work/m9-build/owrt-crysister/`（仅 6856 产物）；`port/xrdp/ffc/ffc.c`。
